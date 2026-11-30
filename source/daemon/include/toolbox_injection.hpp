/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Serialized Toolbox ELF inject into one SceShellUI PID.
 * When to inject (immediate vs rest) lives in daemon_inject.cpp.
 */
#pragma once

#include <atomic>
#include <mutex>
#include <sys/types.h>

#include <onion/ready.h>

namespace onion {

enum class ToolboxInjectionResult {
  AlreadyReady,
  Injected,
  TargetNotFound,
  InjectFailed,
  ReadyTimeout,
  TargetChanged,
};

struct ToolboxInjectionOutcome {
  ToolboxInjectionResult result;
  pid_t pid;

  bool ready() const noexcept {
    return result == ToolboxInjectionResult::AlreadyReady ||
           result == ToolboxInjectionResult::Injected;
  }
};

class ToolboxInject final {
public:
  bool is_ready_for(pid_t pid) const noexcept {
    return onion_ready_matches_pid(ONION_READY_TOOLBOX, pid);
  }

  template <typename ResolvePid, typename InjectFn>
  ToolboxInjectionOutcome inject(ResolvePid resolve_pid, InjectFn inject_fn,
                                 int timeout_ms, int poll_ms,
                                 pid_t expected_pid = 0) {
    std::lock_guard<std::mutex> lock(mutex_);

    const pid_t resolved_before = resolve_pid();
    if (expected_pid > 1) {
      /* An event PID is authoritative; reject only an observed replacement. */
      if (resolved_before > 1 && resolved_before != expected_pid) {
        return {ToolboxInjectionResult::TargetChanged, expected_pid};
      }
    }
    const pid_t pid = expected_pid > 1 ? expected_pid : resolved_before;
    if (pid <= 0) {
      return {ToolboxInjectionResult::TargetNotFound, pid};
    }
    if (is_ready_for(pid)) {
      return {ToolboxInjectionResult::AlreadyReady, pid};
    }

    /* Stale marker is another PID; ready file is not the rest-resume signal. */
    onion_ready_clear(ONION_READY_TOOLBOX);
    if (!inject_fn(pid)) {
      onion_ready_clear(ONION_READY_TOOLBOX);
      return {ToolboxInjectionResult::InjectFailed, pid};
    }
    if (!onion_ready_wait_pid(ONION_READY_TOOLBOX, pid, timeout_ms, poll_ms)) {
      onion_ready_clear(ONION_READY_TOOLBOX);
      return {ToolboxInjectionResult::ReadyTimeout, pid};
    }

    const pid_t resolved_after = resolve_pid();
    if (resolved_after > 1 && resolved_after != pid) {
      onion_ready_clear(ONION_READY_TOOLBOX);
      return {ToolboxInjectionResult::TargetChanged, pid};
    }
    return {ToolboxInjectionResult::Injected, pid};
  }

private:
  mutable std::mutex mutex_;
};

/**
 * Tracks standby transitions and ShellUI NOTE_EXEC injections deferred while
 * sleeping so resume_recovery_thread cannot miss a sub-100ms sleep->Working
 * transition.
 */
class ToolboxResumeTracker final {
public:
  void note_deferred() noexcept {
    deferred_while_sleeping_.store(true, std::memory_order_release);
  }

  void clear_deferred() noexcept {
    deferred_while_sleeping_.store(false, std::memory_order_release);
  }

  bool has_deferred() const noexcept {
    return deferred_while_sleeping_.load(std::memory_order_acquire);
  }

  bool poll_should_recover(bool is_sleeping, bool is_working) noexcept {
    if (is_sleeping) {
      was_sleeping_ = true;
      return false;
    }
    if (!is_working) {
      return false;
    }
    const bool had_deferred =
        deferred_while_sleeping_.exchange(false, std::memory_order_acq_rel);
    if (!was_sleeping_ && !had_deferred) {
      return false;
    }
    was_sleeping_ = false;
    return true;
  }

private:
  bool was_sleeping_ = false;
  std::atomic_bool deferred_while_sleeping_{false};
};

} // namespace onion
