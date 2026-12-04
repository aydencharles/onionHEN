/* Copyright (C) 2026 OnionHEN / LightningMods */

#include <onion/target_coordinator.hpp>
#include <onion/log.h>

namespace onion::target {

bool SessionCancelToken::sleep_ms(uint32_t ms) const {
  if (cancelled())
    return false;
  std::unique_lock<std::mutex> lock(mu_);
  return !cv_.wait_for(lock, std::chrono::milliseconds(ms),
                       [this] { return cancelled(); });
}

void SessionCancelToken::cancel() noexcept {
  cancelled_.store(true, std::memory_order_release);
  std::lock_guard<std::mutex> lock(mu_);
  cv_.notify_all();
}

TargetCredManager::TargetCredManager(const ITargetKernelOps &kernel)
    : kernel_(kernel) {}

std::shared_ptr<TargetCredManager::Entry>
TargetCredManager::ensure_entry(pid_t pid, uint64_t generation_hint) {
  const uint64_t live_gen =
      generation_hint != 0 ? generation_hint : kernel_.proc_generation(pid);
  std::lock_guard<std::mutex> lock(table_mutex_);
  auto &slot = entries_[pid];
  if (!slot || (live_gen != 0 && slot->generation != 0 &&
                slot->generation != live_gen)) {
    slot = std::make_shared<Entry>();
    slot->generation = live_gen;
  } else if (slot->generation == 0 && live_gen != 0) {
    slot->generation = live_gen;
  }
  return slot;
}

std::shared_ptr<TargetCredManager::Entry>
TargetCredManager::find_entry(pid_t pid) const {
  std::lock_guard<std::mutex> lock(table_mutex_);
  const auto it = entries_.find(pid);
  return it == entries_.end() ? nullptr : it->second;
}

void TargetCredManager::track_target(pid_t pid, uint64_t generation) {
  if (pid <= 1)
    return;
  (void)ensure_entry(pid, generation);
}

void TargetCredManager::untrack_target(pid_t pid) {
  std::shared_ptr<Entry> removed;
  {
    std::lock_guard<std::mutex> lock(table_mutex_);
    auto it = entries_.find(pid);
    if (it != entries_.end()) {
      removed = std::move(it->second);
      entries_.erase(it);
    }
  }
  if (removed) {
    std::lock_guard<std::mutex> lock(removed->state_mutex);
    removed->jb_cv.notify_all();
  }
}

TargetCredManager::ExclusiveTargetGuard
TargetCredManager::acquire_exclusive_target(pid_t pid,
                                            uint64_t expected_generation) {
  if (pid <= 1)
    return {};
  auto entry = ensure_entry(pid, expected_generation);
  std::unique_lock<std::mutex> invasive_lock(entry->invasive_mutex);
  if (!kernel_.is_alive(pid))
    return {};
  const uint64_t current_gen = kernel_.proc_generation(pid);
  if (expected_generation != 0 && current_gen != 0 &&
      current_gen != expected_generation) {
    return {};
  }
  {
    std::lock_guard<std::mutex> state_lock(entry->state_mutex);
    if (current_gen != 0 && entry->generation != 0 &&
        entry->generation != current_gen) {
      entry->generation = current_gen;
      entry->permanently_jailbroken = false;
      entry->transient_depth = 0;
      entry->baseline = {};
    } else if (entry->generation == 0 && current_gen != 0) {
      entry->generation = current_gen;
    }
  }
  return ExclusiveTargetGuard(std::move(entry), std::move(invasive_lock));
}

bool TargetCredManager::with_exclusive_target(
    pid_t pid, uint64_t expected_generation, const std::function<void()> &fn) {
  if (!fn)
    return false;
  auto guard = acquire_exclusive_target(pid, expected_generation);
  if (!guard)
    return false;
  fn();
  return true;
}

bool TargetCredManager::apply_permanent_jailbreak(pid_t pid,
                                                  bool escape_sandbox) {
  bool ok = false;
  const bool ran = with_exclusive_target(pid, 0, [&] {
    if (!kernel_.apply_elevated_ucred(pid, /*clear_ngroups=*/true))
      return;
    if (escape_sandbox && !kernel_.escape_sandbox_root(pid))
      return;
    auto entry = ensure_entry(pid, 0);
    {
      std::lock_guard<std::mutex> state_lock(entry->state_mutex);
      entry->permanently_jailbroken = true;
      entry->baseline = {};
      entry->jb_cv.notify_all();
    }
    ok = true;
  });
  return ran && ok;
}

bool TargetCredManager::is_permanently_jailbroken(pid_t pid) const {
  const auto entry = find_entry(pid);
  if (!entry)
    return false;
  std::lock_guard<std::mutex> lock(entry->state_mutex);
  return entry->permanently_jailbroken;
}

bool TargetCredManager::wait_for_permanent_jailbreak(
    pid_t pid, uint32_t timeout_ms, const std::function<bool()> &cancelled) {
  auto entry = ensure_entry(pid, 0);
  std::unique_lock<std::mutex> lock(entry->state_mutex);
  if (entry->permanently_jailbroken)
    return true;
  const auto pred = [&] {
    return entry->permanently_jailbroken || (cancelled && cancelled()) ||
           !kernel_.is_alive(pid);
  };
  (void)entry->jb_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), pred);
  return entry->permanently_jailbroken;
}

bool TargetCredManager::acquire_transient_elevation_locked(pid_t pid) {
  auto entry = ensure_entry(pid, 0);
  std::lock_guard<std::mutex> state_lock(entry->state_mutex);
  if (entry->permanently_jailbroken) {
    return true;
  }
  if (entry->transient_depth > 0) {
    ++entry->transient_depth;
    return true;
  }

  TargetCredSnapshot current{};
  if (!kernel_.read_ucred(pid, current))
    return false;
  if (current.uid == 0) {
    /* Process already runs as uid 0; never snapshot or downgrade it later. */
    entry->permanently_jailbroken = true;
    entry->baseline = {};
    return true;
  }

  if (!kernel_.apply_elevated_ucred(pid, /*clear_ngroups=*/false)) {
    if (kernel_.is_alive(pid))
      (void)kernel_.write_ucred(pid, current);
    return false;
  }
  entry->baseline = current;
  entry->transient_depth = 1;
  return true;
}

bool TargetCredManager::release_transient_elevation_locked(pid_t pid) {
  auto entry = find_entry(pid);
  if (!entry)
    return true;
  TargetCredSnapshot to_restore{};
  bool should_restore = false;
  uint64_t expected_gen = 0;
  {
    std::lock_guard<std::mutex> state_lock(entry->state_mutex);
    if (entry->permanently_jailbroken || entry->transient_depth == 0) {
      entry->transient_depth = 0;
      entry->baseline = {};
      return true;
    }
    --entry->transient_depth;
    if (entry->transient_depth == 0) {
      to_restore = entry->baseline;
      entry->baseline = {};
      expected_gen = entry->generation;
      should_restore = true;
    }
  }
  if (!should_restore)
    return true;
  if (!kernel_.is_alive(pid))
    return true;
  const uint64_t now_gen = kernel_.proc_generation(pid);
  if (expected_gen != 0 && now_gen != 0 && now_gen != expected_gen)
    return true;
  return kernel_.write_ucred(pid, to_restore);
}

BigAppSessionCoordinator::BigAppSessionCoordinator(
    TargetCredManager &creds, BigAppPipelineCallbacks callbacks,
    PipelineTimings timings)
    : creds_(creds), callbacks_(std::move(callbacks)), timings_(timings) {}

BigAppSessionCoordinator::~BigAppSessionCoordinator() { stop(); }

void BigAppSessionCoordinator::cancel_and_join_active_locked(
    std::unique_lock<std::mutex> &lock) {
  auto token = active_token_;
  std::thread to_join;
  if (token)
    token->cancel();
  if (worker_.joinable())
    to_join = std::move(worker_);
  active_token_.reset();
  active_identity_ = {};
  if (to_join.joinable()) {
    lock.unlock();
    to_join.join();
    lock.lock();
  }
}

void BigAppSessionCoordinator::on_big_app_started(TargetIdentity identity) {
  if (identity.pid <= 1 || identity.title_id.empty())
    return;

  std::shared_ptr<SessionCancelToken> token =
      std::make_shared<SessionCancelToken>();
  {
    std::unique_lock<std::mutex> lock(worker_mutex_);
    cancel_and_join_active_locked(lock);
    creds_.track_target(identity.pid, identity.generation);
    active_identity_ = identity;
    active_token_ = token;
    if (callbacks_.on_session_begin)
      callbacks_.on_session_begin(identity);
    worker_ = std::thread(&BigAppSessionCoordinator::run_pipeline, this,
                          identity, token);
  }
}

void BigAppSessionCoordinator::on_big_app_exited(pid_t pid, uint32_t app_id,
                                                 std::string_view title_id) {
  {
    std::unique_lock<std::mutex> lock(worker_mutex_);
    if (active_identity_.pid == pid ||
        (active_identity_.pid > 1 && !title_id.empty() &&
         active_identity_.title_id == title_id)) {
      cancel_and_join_active_locked(lock);
    }
  }
  if (callbacks_.on_session_exited)
    callbacks_.on_session_exited(pid, app_id, title_id);
  creds_.untrack_target(pid);
}

void BigAppSessionCoordinator::stop() {
  std::unique_lock<std::mutex> lock(worker_mutex_);
  cancel_and_join_active_locked(lock);
}

void BigAppSessionCoordinator::run_pipeline(
    TargetIdentity identity, std::shared_ptr<SessionCancelToken> token) {
  const auto boot_start = std::chrono::steady_clock::now();
  const auto elapsed_ms = [&]() -> uint32_t {
    const auto delta = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - boot_start);
    return delta.count() > 0 ? static_cast<uint32_t>(delta.count()) : 0u;
  };

  if (token->cancelled())
    return;

  bool need_videoout = callbacks_.want_force_120hz &&
                       callbacks_.want_force_120hz(identity);
  bool need_late_120hz = false;

  /* Preempt VideoOut before IPC to util (~300ms) if already mapped. */
  if (need_videoout &&
      (!callbacks_.is_videoout_mapped ||
       callbacks_.is_videoout_mapped(identity.pid))) {
    Force120HzStageResult stage_rc = Force120HzStageResult::Failed;
    const bool locked_ok = creds_.with_exclusive_target(
        identity.pid, identity.generation, [&] {
          if (callbacks_.apply_force_120hz_locked)
            stage_rc = callbacks_.apply_force_120hz_locked(identity);
        });
    if (!locked_ok || stage_rc == Force120HzStageResult::Failed) {
      need_videoout = false;
    } else if (stage_rc == Force120HzStageResult::Done) {
      need_videoout = false;
    } else if (stage_rc == Force120HzStageResult::WaitingForLateModule) {
      need_videoout = false;
      need_late_120hz = true;
    }
  }

  if (token->cancelled())
    return;

  if (callbacks_.prepare_launch_patches)
    callbacks_.prepare_launch_patches(identity);

  bool patches_done = !callbacks_.step_launch_patches;
  LaunchPatchProgress patch_progress{};

  /* Stage 1: Fast non-blocking early preemption window (120Hz + XML Patches). */
  while (!token->cancelled()) {
    if (need_videoout &&
        (!callbacks_.is_videoout_mapped ||
         callbacks_.is_videoout_mapped(identity.pid))) {
      Force120HzStageResult stage_rc = Force120HzStageResult::Failed;
      const bool locked_ok = creds_.with_exclusive_target(
          identity.pid, identity.generation, [&] {
            if (callbacks_.apply_force_120hz_locked)
              stage_rc = callbacks_.apply_force_120hz_locked(identity);
          });
      if (!locked_ok || stage_rc == Force120HzStageResult::Failed) {
        need_videoout = false;
      } else if (stage_rc == Force120HzStageResult::Done) {
        need_videoout = false;
      } else if (stage_rc == Force120HzStageResult::WaitingForLateModule) {
        need_videoout = false;
        need_late_120hz = true;
      }
    }

    if (!patches_done && callbacks_.step_launch_patches) {
      patch_progress = callbacks_.step_launch_patches(identity, *token);
      if (patch_progress.pending_modules == 0)
        patches_done = true;
    }

    if (!need_videoout && patches_done)
      break;
    if (elapsed_ms() >= timings_.early_window_ms)
      break;
    if (!token->sleep_ms(timings_.early_poll_ms))
      return;
  }

  if (token->cancelled())
    return;

  bool finalized_patches = false;
  if (patches_done && callbacks_.finalize_launch_patches) {
    callbacks_.finalize_launch_patches(identity, patch_progress);
    finalized_patches = true;
  }

  /* Stage 2: Conditional barrier for whitelisted homebrew apps so SPRX never
   * flips temporary uid=0 before AppJailbreak escapes fd_rdir to '/'. */
  if (callbacks_.expects_app_jailbreak &&
      callbacks_.expects_app_jailbreak(identity)) {
    const uint32_t now_ms = elapsed_ms();
    if (now_ms < timings_.jailbreak_barrier_ms) {
      (void)creds_.wait_for_permanent_jailbreak(
          identity.pid, timings_.jailbreak_barrier_ms - now_ms,
          [&] { return token->cancelled(); });
    }
  }

  if (token->cancelled())
    return;

  /* Stage 3: Settled runtime SPRX injection after early patches & JB settle. */
  if (callbacks_.has_auto_start_sprx &&
      callbacks_.has_auto_start_sprx(identity)) {
    const uint32_t nid_start = elapsed_ms();
    while (!token->cancelled()) {
      if (!callbacks_.are_sprx_nids_ready ||
          callbacks_.are_sprx_nids_ready(identity.pid)) {
        break;
      }
      if (elapsed_ms() - nid_start >= timings_.sprx_nid_timeout_ms)
        break;
      if (!token->sleep_ms(timings_.sprx_nid_poll_ms))
        return;
    }

    while (!token->cancelled() && elapsed_ms() < timings_.sprx_settle_ms) {
      const uint32_t rem = timings_.sprx_settle_ms - elapsed_ms();
      const uint32_t step =
          rem < timings_.sprx_nid_poll_ms ? rem : timings_.sprx_nid_poll_ms;
      if (!token->sleep_ms(step))
        return;
    }

    if (!token->cancelled() && callbacks_.reconcile_auto_start_sprx) {
      callbacks_.reconcile_auto_start_sprx(identity, *token);
    }
  }

  /* Stage 4: Optional late module follow-up (e.g., Uncharted Videodec2 or late PRX). */
  const uint32_t late_start = elapsed_ms();
  while (!token->cancelled() && (need_late_120hz || !patches_done)) {
    if (need_late_120hz) {
      Force120HzStageResult stage_rc = Force120HzStageResult::WaitingForLateModule;
      const bool locked_ok = creds_.with_exclusive_target(
          identity.pid, identity.generation, [&] {
            if (callbacks_.apply_force_120hz_locked)
              stage_rc = callbacks_.apply_force_120hz_locked(identity);
          });
      if (!locked_ok || stage_rc == Force120HzStageResult::Done ||
          stage_rc == Force120HzStageResult::Failed) {
        need_late_120hz = false;
      }
    }
    if (!patches_done && callbacks_.step_launch_patches) {
      patch_progress = callbacks_.step_launch_patches(identity, *token);
      if (patch_progress.pending_modules == 0)
        patches_done = true;
    }
    if (!need_late_120hz && patches_done)
      break;
    if (elapsed_ms() - late_start >= timings_.late_window_ms)
      break;
    if (!token->sleep_ms(timings_.late_poll_ms))
      return;
  }

  if (!token->cancelled() && !finalized_patches &&
      callbacks_.finalize_launch_patches) {
    callbacks_.finalize_launch_patches(identity, patch_progress);
  }
}

} // namespace onion::target
