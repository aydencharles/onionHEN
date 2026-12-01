/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Toolbox injection for explicit commands and SceShellUI lifecycle recovery.
 */

#include "daemon_housekeeping.hpp"
#include "daemon_ops.hpp"
#include "daemon_power_state.hpp"
#include "globalconf.hpp"
#include "toolbox_injection.hpp"
#include <onion/elfldr.h>
#include <onion/platform.h>
#include <onion/proc_query.h>
#include <onion/ready.h>
#include <onion/runtime_bins.h>
#include <onion/settings.hpp>
#include <ps5/kernel.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <pthread.h>
#include <unistd.h>

extern "C" {
bool inject_toolbox(int pid, uint8_t *elf);
}

namespace {

onion::ToolboxInject g_toolbox_inject;
onion::ToolboxResumeTracker g_toolbox_resume_tracker;
std::atomic<pid_t> g_last_shellui{0};
std::atomic<uint32_t> g_rest_gen{0};
std::mutex g_rest_wait_mutex;
std::condition_variable g_rest_wait_cv;
std::mutex g_rest_worker_mutex;
pthread_t g_rest_worker_thread{};
bool g_rest_worker_joinable = false;

bool rest_job_cancelled(uint32_t gen) noexcept {
  return g_stack_shutting_down.load(std::memory_order_acquire) ||
         g_rest_gen.load(std::memory_order_acquire) != gen;
}

bool rest_wait_ms(uint32_t gen, uint32_t delay_ms) noexcept {
  if (rest_job_cancelled(gen))
    return false;
  std::unique_lock<std::mutex> lock(g_rest_wait_mutex);
  g_rest_wait_cv.wait_for(lock, std::chrono::milliseconds(delay_ms),
                          [gen] { return rest_job_cancelled(gen); });
  return !rest_job_cancelled(gen);
}

struct RestInjectJob {
  pid_t exec_pid;
  pid_t previous_pid;
  uint32_t gen;
};

pid_t toolbox_live_pid() {
  return static_cast<pid_t>(get_shellui_pid());
}

bool toolbox_already_ready(pid_t pid) {
  return pid > 0 && g_toolbox_inject.is_ready_for(pid);
}

void toolbox_remember_pid(pid_t pid) {
  if (pid > 1) {
    g_last_shellui.store(pid, std::memory_order_release);
  }
}

/*
 * Same gate kstuff uses before touching a just-exec'd NPXS40087: userland
 * libs are mapped.  Each name is 60 x 500ms (ps5-kstuff-ldr/src/shellui_patch.c).
 * Poll is on a known pid inside the rest worker, not a process scanner.
 */
constexpr const char *kShellUiReadySprx[] = {
    "libSceNpTrophy.sprx",
    "libSceNpTrophy2.sprx",
};
constexpr useconds_t kSprxPollUs = 500 * 1000;
constexpr int kSprxPollMax = 60;
constexpr int kRestRetryMax = 4;
constexpr useconds_t kRestRetryDelayUs[] = {
    500 * 1000,
    1000 * 1000,
    2000 * 1000,
};

bool toolbox_sprx_loaded(pid_t pid, const char *name) {
  uint32_t handle = static_cast<uint32_t>(-1);
  return kernel_dynlib_handle(pid, name, &handle) == 0 &&
         handle != static_cast<uint32_t>(-1);
}

bool toolbox_wait_one_sprx(pid_t pid, uint32_t gen, const char *name) {
  for (int i = 0; i < kSprxPollMax; ++i) {
    if (rest_job_cancelled(gen)) {
      LOG_DEBUG("rest: sprx wait superseded gen=%u pid=%d name=%s", gen,
                static_cast<int>(pid), name);
      return false;
    }
    if (!isProcessAlive(pid)) {
      LOG_DEBUG("rest: sprx wait pid=%d died at try=%d name=%s",
                static_cast<int>(pid), i, name);
      return false;
    }
    if (toolbox_sprx_loaded(pid, name)) {
      LOG_DEBUG("rest: %s loaded pid=%d after %d ms", name,
                static_cast<int>(pid), i * 500);
      return true;
    }
    if (!rest_wait_ms(gen, kSprxPollUs / 1000))
      return false;
  }
  LOG_DEBUG("rest: %s still missing pid=%d after %d ms", name,
            static_cast<int>(pid), kSprxPollMax * 500);
  return false;
}

bool toolbox_wait_shellui_sprx(pid_t pid, uint32_t gen) {
  for (const char *name : kShellUiReadySprx) {
    if (!toolbox_wait_one_sprx(pid, gen, name)) {
      return false;
    }
  }
  return true;
}

bool toolbox_wait_resume_delay(pid_t pid, uint32_t gen) {
  uint64_t delay = g_settings.snapshot().rest_mode_delay_seconds;
  if (delay > static_cast<uint64_t>(onion::kRestModeDelayMaxSeconds))
    delay = onion::kRestModeDelayMaxSeconds;
  LOG_INFO("rest: resume delay %llu s after trophy sprx pid=%d",
           static_cast<unsigned long long>(delay), static_cast<int>(pid));
  if (delay == 0)
    return true;

  for (uint64_t i = 0; i < delay; ++i) {
    if (rest_job_cancelled(gen)) {
      LOG_DEBUG("rest: resume delay superseded gen=%u pid=%d", gen,
                static_cast<int>(pid));
      return false;
    }
    if (!isProcessAlive(pid)) {
      LOG_DEBUG("rest: resume delay pid=%d died at %llu/%llu s",
                static_cast<int>(pid), static_cast<unsigned long long>(i),
                static_cast<unsigned long long>(delay));
      return false;
    }
    if (!rest_wait_ms(gen, 1000))
      return false;
  }
  return !rest_job_cancelled(gen) && isProcessAlive(pid);
}

void toolbox_wait_kstuff() {
  /* Bootstrapper signals this without launching kstuff. The user's kstuff
   * is already loaded, and a second copy panics the kernel. */
  if (!onion_ready_wait(ONION_READY_KSTUFF, /*timeout_ms=*/5000,
                        /*poll_ms=*/200))
    sleep(1);
}

void toolbox_notify_outcome(const onion::ToolboxInjectionOutcome &outcome) {
  switch (outcome.result) {
  case onion::ToolboxInjectionResult::AlreadyReady:
    LOG_WARN("Toolbox already active in SceShellUI pid=%d",
             static_cast<int>(outcome.pid));
    LOG_DEBUG("rest: skip inject, ready marker matches pid=%d",
              static_cast<int>(outcome.pid));
    break;
  case onion::ToolboxInjectionResult::Injected:
    LOG_INFO("Toolbox online for SceShellUI pid=%d (ready protocol)",
             static_cast<int>(outcome.pid));
    LOG_DEBUG("rest: ensure Injected pid=%d", static_cast<int>(outcome.pid));
    break;
  case onion::ToolboxInjectionResult::TargetNotFound:
    LOG_DEBUG("rest: ensure TargetNotFound");
    onion_notify(true, "notify.toolbox.no_shellui_pid");
    break;
  case onion::ToolboxInjectionResult::InjectFailed:
    LOG_DEBUG("rest: ensure InjectFailed pid=%d",
              static_cast<int>(outcome.pid));
    onion_notify(true, "notify.toolbox.inject_failed");
    break;
  case onion::ToolboxInjectionResult::ReadyTimeout:
    LOG_DEBUG("rest: ensure ReadyTimeout pid=%d",
              static_cast<int>(outcome.pid));
    onion_notify(true, "notify.toolbox.load_timeout");
    break;
  case onion::ToolboxInjectionResult::TargetChanged:
    LOG_DEBUG("rest: ensure TargetChanged pid=%d",
              static_cast<int>(outcome.pid));
    onion_notify(true, "notify.toolbox.shellui_restarted");
    break;
  }
}

bool toolbox_inject_immediate(pid_t expected_pid = 0) {
  const pid_t observed_pid = expected_pid > 1 ? expected_pid : toolbox_live_pid();
  LOG_DEBUG("rest: cmd_enable_toolbox shellui_pid=%d",
            static_cast<int>(observed_pid));
  if (toolbox_already_ready(observed_pid)) {
    toolbox_remember_pid(observed_pid);
    toolbox_notify_outcome({onion::ToolboxInjectionResult::AlreadyReady,
                            observed_pid});
    return true;
  }

  toolbox_wait_kstuff();
  LOG_INFO("Activating toolbox...");

  const onion::ToolboxInjectionOutcome outcome = g_toolbox_inject.inject(
      []() -> pid_t { return toolbox_live_pid(); },
      [](pid_t pid) -> bool {
        uint8_t *shellui_elf = nullptr;
        size_t shellui_size = 0;
        if (!onion_runtime_bin_load(ONION_RUNTIME_BIN_SHELLUI, &shellui_elf,
                                    &shellui_size)) {
          LOG_ERROR("Failed to load verified %s from %s",
                    ONION_RUNTIME_BIN_SHELLUI, ONION_RUNTIME_BIN_DIR);
          return false;
        }
        if (elfldr_sanity_check(shellui_elf, shellui_size) != 0) {
          LOG_ERROR("Staged %s failed ELF sanity check (%zu bytes)",
                    ONION_RUNTIME_BIN_SHELLUI, shellui_size);
          std::free(shellui_elf);
          return false;
        }
        LOG_DEBUG("Injecting toolbox (%zu bytes) into SceShellUI pid=%d",
                  shellui_size, static_cast<int>(pid));
        const bool ok = inject_toolbox(static_cast<int>(pid), shellui_elf);
        std::free(shellui_elf);
        return ok;
      },
      /*timeout_ms=*/45 * 1000, /*poll_ms=*/250, expected_pid);

  toolbox_remember_pid(outcome.pid);
  toolbox_notify_outcome(outcome);
  return outcome.ready();
}

bool toolbox_inject_rest(pid_t exec_pid, pid_t previous_pid, uint32_t gen,
                         bool &resume_delay_applied) {
  LOG_DEBUG("rest: SysCore EXEC shellui pid=%d previous=%d gen=%u",
            static_cast<int>(exec_pid), static_cast<int>(previous_pid), gen);
  const bool replacement = previous_pid > 1 && previous_pid != exec_pid;
  LOG_DEBUG("rest: shellui pid %d -> %d, wait trophy sprx",
            static_cast<int>(previous_pid), static_cast<int>(exec_pid));
  if (!toolbox_wait_shellui_sprx(exec_pid, gen)) {
    LOG_DEBUG("rest: skip inject, pid=%d not ready for ELF load",
              static_cast<int>(exec_pid));
    return false;
  }
  if (!resume_delay_applied) {
    if (!toolbox_wait_resume_delay(exec_pid, gen)) {
      LOG_DEBUG("rest: skip inject after resume delay pid=%d",
                static_cast<int>(exec_pid));
      return false;
    }
    resume_delay_applied = true;
  }
  if (g_rest_gen.load(std::memory_order_acquire) != gen) {
    LOG_DEBUG("rest: inject superseded after sprx wait gen=%u pid=%d", gen,
              static_cast<int>(exec_pid));
    return false;
  }
  if (replacement) {
    onion_notify(true, "notify.rest.reactivating");
  }
  return toolbox_inject_immediate(exec_pid);
}

void *toolbox_rest_worker(void *arg) {
  RestInjectJob job = *static_cast<RestInjectJob *>(arg);
  delete static_cast<RestInjectJob *>(arg);
  bool resume_delay_applied = false;
  for (int attempt = 0; attempt < kRestRetryMax; ++attempt) {
    if (rest_job_cancelled(job.gen)) {
      LOG_DEBUG("rest: inject retry superseded gen=%u", job.gen);
      break;
    }
    pid_t target = job.exec_pid;
    if (target <= 1) {
      for (int resolve_try = 0; resolve_try < 30 && target <= 1;
           ++resolve_try) {
        if (rest_job_cancelled(job.gen))
          return nullptr;
        target = toolbox_live_pid();
        if (target <= 1 && !rest_wait_ms(job.gen, 1000)) {
          return nullptr;
        }
      }
    }
    if (target > 1 &&
        toolbox_inject_rest(target, job.previous_pid, job.gen,
                            resume_delay_applied)) {
      toolbox_remember_pid(target);
      return nullptr;
    }
    if (attempt + 1 < kRestRetryMax) {
      LOG_DEBUG("rest: inject retry=%d/%d target=%d", attempt + 1,
                kRestRetryMax - 1, static_cast<int>(target));
      if (!rest_wait_ms(job.gen, kRestRetryDelayUs[attempt] / 1000))
        return nullptr;
    }
  }
  LOG_WARN("rest: toolbox recovery exhausted gen=%u requested_pid=%d", job.gen,
           static_cast<int>(job.exec_pid));
  return nullptr;
}

void start_rest_inject(pid_t exec_pid) {
  if (g_stack_shutting_down.load(std::memory_order_acquire))
    return;
  if (exec_pid > 1 && daemon_power_state_is_sleeping()) {
    toolbox_remember_pid(exec_pid);
    g_toolbox_resume_tracker.note_deferred();
    resume_recovery_notify_deferred();
    LOG_INFO("rest: defer ShellUI injection during standby pid=%d",
             static_cast<int>(exec_pid));
    return;
  }
  if (exec_pid <= 1 && toolbox_live_pid() <= 1) {
    LOG_DEBUG("rest: no SceShellUI pid yet; compensation worker will retry");
  }
  const pid_t previous = exec_pid > 1
                             ? g_last_shellui.exchange(exec_pid,
                                                       std::memory_order_acq_rel)
                             : g_last_shellui.load(std::memory_order_acquire);

  std::lock_guard<std::mutex> worker_lock(g_rest_worker_mutex);
  const uint32_t gen =
      g_rest_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
  g_rest_wait_cv.notify_all();
  if (g_rest_worker_joinable) {
    (void)pthread_join(g_rest_worker_thread, nullptr);
    g_rest_worker_joinable = false;
  }

  auto *job = new RestInjectJob{exec_pid, previous, gen};
  if (pthread_create(&g_rest_worker_thread, nullptr, toolbox_rest_worker,
                     job) != 0) {
    LOG_ERROR("rest: pthread_create for shellui exec pid=%d failed",
              static_cast<int>(exec_pid));
    delete job;
    bool resume_delay_applied = false;
    (void)toolbox_inject_rest(exec_pid, previous, gen, resume_delay_applied);
    return;
  }
  g_rest_worker_joinable = true;
}

} // namespace

void toolbox_on_new_shellui(pid_t pid) {
  /* NOTE_EXEC denotes a new image, even when the kernel reuses the PID. */
  onion_ready_clear(ONION_READY_TOOLBOX);
  if (daemon_power_state_is_sleeping()) {
    toolbox_remember_pid(pid);
    g_toolbox_resume_tracker.note_deferred();
    resume_recovery_notify_deferred();
    LOG_INFO("rest: NOTE_EXEC during standby; defer ShellUI injection pid=%d",
             static_cast<int>(pid));
    return;
  }
  start_rest_inject(pid);
}

void toolbox_on_resume() {
  if (daemon_power_state_is_sleeping()) {
    g_toolbox_resume_tracker.note_deferred();
    resume_recovery_notify_deferred();
    LOG_DEBUG("rest: resume compensation still in standby; defer");
    return;
  }
  const pid_t pid = toolbox_live_pid();
  if (pid <= 1) {
    start_rest_inject(0);
    return;
  }
  if (toolbox_already_ready(pid)) {
    toolbox_remember_pid(pid);
    LOG_DEBUG("rest: resume compensation sees ready toolbox pid=%d",
              static_cast<int>(pid));
    return;
  }
  LOG_INFO("rest: resume compensation scheduling ShellUI pid=%d",
           static_cast<int>(pid));
  start_rest_inject(pid);
}

void toolbox_inject_stop() noexcept {
  std::lock_guard<std::mutex> worker_lock(g_rest_worker_mutex);
  (void)g_rest_gen.fetch_add(1, std::memory_order_acq_rel);
  g_rest_wait_cv.notify_all();
  if (g_rest_worker_joinable) {
    if (!pthread_equal(pthread_self(), g_rest_worker_thread)) {
      (void)pthread_join(g_rest_worker_thread, nullptr);
    }
    g_rest_worker_joinable = false;
  }
}

bool toolbox_poll_resume_recovery(bool is_sleeping, bool is_working) noexcept {
  return g_toolbox_resume_tracker.poll_should_recover(is_sleeping, is_working);
}

bool cmd_enable_toolbox() {
  return toolbox_inject_immediate();
}
