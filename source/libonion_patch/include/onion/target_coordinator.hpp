/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Unified single-process Target Process Coordinator:
 *   1. TargetCredManager: sole authority for target game ucred transitions
 *      (prevents SPRX restore() from ever rolling back AppJailbreak, and
 *      prevents premature temporary uid=0 before homebrew sandbox escape).
 *   2. Per-target exclusive invasive mutex: serializes Force120Hz, AppJailbreak,
 *      TargetPatchEngine (XML patches + runtime cheats + code caves), and SPRX.
 *   3. BigAppSessionCoordinator: cancellable, joinable 4-stage launch pipeline
 *      replacing detached retry threads and blocking lifecycle subscribers.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <thread>

namespace onion::target {

struct TargetIdentity {
  pid_t pid = -1;
  uint32_t app_id = 0;
  uint64_t generation = 0;
  std::string title_id;
  std::string process_name;
};

struct TargetCredSnapshot {
  uid_t uid = 0;
  uid_t ruid = 0;
  uid_t svuid = 0;
  gid_t rgid = 0;
  gid_t svgid = 0;
  uint64_t authid = 0;
  uint8_t caps[16]{};
  uint8_t attrs[32]{};
};

class ITargetKernelOps {
public:
  virtual ~ITargetKernelOps() = default;

  virtual bool is_alive(pid_t pid) const = 0;
  virtual uint64_t proc_generation(pid_t pid) const = 0;
  virtual bool read_ucred(pid_t pid, TargetCredSnapshot &out) const = 0;
  virtual bool write_ucred(pid_t pid, const TargetCredSnapshot &in) const = 0;
  virtual bool apply_elevated_ucred(pid_t pid, bool clear_ngroups) const = 0;
  virtual bool escape_sandbox_root(pid_t pid) const = 0;
};

class TargetCredManager {
public:
  class ExclusiveTargetGuard {
  public:
    ExclusiveTargetGuard() = default;
    ExclusiveTargetGuard(std::shared_ptr<void> owner,
                         std::unique_lock<std::mutex> lock) noexcept
        : owner_(std::move(owner)), lock_(std::move(lock)) {}

    ExclusiveTargetGuard(const ExclusiveTargetGuard &) = delete;
    ExclusiveTargetGuard &operator=(const ExclusiveTargetGuard &) = delete;
    ExclusiveTargetGuard(ExclusiveTargetGuard &&) noexcept = default;
    ExclusiveTargetGuard &operator=(ExclusiveTargetGuard &&) noexcept = default;

    explicit operator bool() const noexcept { return lock_.owns_lock(); }
    void reset() noexcept {
      if (lock_.owns_lock())
        lock_.unlock();
      owner_.reset();
    }

  private:
    std::shared_ptr<void> owner_;
    std::unique_lock<std::mutex> lock_;
  };

  explicit TargetCredManager(const ITargetKernelOps &kernel);

  void track_target(pid_t pid, uint64_t generation);
  void untrack_target(pid_t pid);

  ExclusiveTargetGuard acquire_exclusive_target(pid_t pid,
                                                uint64_t expected_generation = 0);

  /**
   * Execute @p fn while holding the exclusive invasive-operation lock for @p pid,
   * after verifying @p pid is alive and matches @p expected_generation (if non-zero).
   */
  bool with_exclusive_target(pid_t pid, uint64_t expected_generation,
                             const std::function<void()> &fn);

  /**
   * Permanently jailbreak @p pid under its exclusive invasive lock.
   * Marks the (pid, generation) sticky-jailbroken so no transient SPRX lease
   * can ever overwrite its credentials back to a sandboxed snapshot.
   */
  bool apply_permanent_jailbreak(pid_t pid, bool escape_sandbox);

  bool is_permanently_jailbroken(pid_t pid) const;

  bool wait_for_permanent_jailbreak(pid_t pid, uint32_t timeout_ms,
                                    const std::function<bool()> &cancelled);

  /** Must be called from inside with_exclusive_target(pid, ...). */
  bool acquire_transient_elevation_locked(pid_t pid);
  /** Must be called from inside with_exclusive_target(pid, ...). */
  bool release_transient_elevation_locked(pid_t pid);

private:
  struct Entry {
    uint64_t generation = 0;
    std::mutex invasive_mutex;
    mutable std::mutex state_mutex;
    std::condition_variable jb_cv;
    bool permanently_jailbroken = false;
    uint32_t transient_depth = 0;
    TargetCredSnapshot baseline{};
  };

  std::shared_ptr<Entry> ensure_entry(pid_t pid, uint64_t generation_hint);
  std::shared_ptr<Entry> find_entry(pid_t pid) const;

  const ITargetKernelOps &kernel_;
  mutable std::mutex table_mutex_;
  std::map<pid_t, std::shared_ptr<Entry>> entries_;
};

enum class Force120HzStageResult {
  Done,
  WaitingForVideoOut,
  WaitingForLateModule,
  Failed,
};

struct LaunchPatchProgress {
  size_t total_enabled = 0;
  size_t applied = 0;
  size_t pending_modules = 0;
  size_t failed = 0;
};

class SessionCancelToken {
public:
  bool cancelled() const noexcept {
    return cancelled_.load(std::memory_order_acquire);
  }
  bool sleep_ms(uint32_t ms) const;
  void cancel() noexcept;

private:
  mutable std::mutex mu_;
  mutable std::condition_variable cv_;
  std::atomic_bool cancelled_{false};
};

struct PipelineTimings {
  uint32_t early_poll_ms = 25;
  uint32_t early_window_ms = 2500;
  uint32_t jailbreak_barrier_ms = 2500;
  uint32_t sprx_nid_timeout_ms = 5000;
  uint32_t sprx_nid_poll_ms = 100;
  uint32_t sprx_settle_ms = 3000;
  uint32_t late_poll_ms = 100;
  uint32_t late_window_ms = 8000;
};

struct BigAppPipelineCallbacks {
  std::function<void(const TargetIdentity &)> on_session_begin;
  std::function<void(const TargetIdentity &)> prepare_launch_patches;
  std::function<bool(const TargetIdentity &)> want_force_120hz;
  std::function<bool(pid_t)> is_videoout_mapped;
  /** Invoked INSIDE TargetCredManager::with_exclusive_target. */
  std::function<Force120HzStageResult(const TargetIdentity &)>
      apply_force_120hz_locked;
  /** Probes mapped modules and applies ready patches via with_exclusive_target. */
  std::function<LaunchPatchProgress(const TargetIdentity &,
                                    const SessionCancelToken &)>
      step_launch_patches;
  std::function<void(const TargetIdentity &, const LaunchPatchProgress &)>
      finalize_launch_patches;
  std::function<bool(const TargetIdentity &)> expects_app_jailbreak;
  std::function<bool(const TargetIdentity &)> has_auto_start_sprx;
  std::function<bool(pid_t)> are_sprx_nids_ready;
  std::function<void(const TargetIdentity &, const SessionCancelToken &)>
      reconcile_auto_start_sprx;
  std::function<void(pid_t, uint32_t, std::string_view)> on_session_exited;
};

class BigAppSessionCoordinator {
public:
  BigAppSessionCoordinator(TargetCredManager &creds,
                           BigAppPipelineCallbacks callbacks,
                           PipelineTimings timings = {});
  ~BigAppSessionCoordinator();

  BigAppSessionCoordinator(const BigAppSessionCoordinator &) = delete;
  BigAppSessionCoordinator &operator=(const BigAppSessionCoordinator &) = delete;

  void on_big_app_started(TargetIdentity identity);
  void on_big_app_exited(pid_t pid, uint32_t app_id, std::string_view title_id);
  void stop();

private:
  void cancel_and_join_active_locked(std::unique_lock<std::mutex> &lock);
  void run_pipeline(TargetIdentity identity,
                    std::shared_ptr<SessionCancelToken> token);

  TargetCredManager &creds_;
  BigAppPipelineCallbacks callbacks_;
  PipelineTimings timings_;
  std::mutex worker_mutex_;
  TargetIdentity active_identity_{};
  std::shared_ptr<SessionCancelToken> active_token_;
  std::thread worker_;
};

} // namespace onion::target
