/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Decide when a SysCore process event should publish BigAppStarted.
 *
 * NOTE_TRACK does deliver the game child's NOTE_EXEC. GetAppInfo is often
 * already filled from SysCore appParam at that instant, but
 * sceSystemServiceGetAppIdOfRunningBigApp is not: ResArbitrator registers
 * the Big App after EXEC. Prefer a usable running-Big-App query when it is
 * ready (Cdlg EXEC, SysCore FORK). Otherwise publish from a non-system EXEC
 * identity instead of waiting for the reconcile timer.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace onion::lifecycle {

enum class BigAppCollectAction {
  Ignore,
  PublishStarted,
};

enum class BigAppCollectReason {
  AlreadyTracked,
  ExecNotReady,
  ExecNotRunningBigApp,
  RunningQueryNotReady,
  RunningPidInvalid,
  PublishFromExec,
  PublishFromRunning,
};

struct ExecSnapshot {
  pid_t pid = -1;
  int app_info_rc = -1;
  uint32_t app_id = 0;
  std::string_view title_id;
  bool already_tracked = false;
};

struct RunningBigAppSnapshot {
  bool query_ok = false;
  pid_t pid = -1;
  int app_id = -1;
  std::string_view title_id;
};

struct BigAppCollectDecision {
  BigAppCollectAction action = BigAppCollectAction::Ignore;
  BigAppCollectReason reason = BigAppCollectReason::RunningQueryNotReady;
  pid_t pid = -1;
  uint32_t app_id = 0;
  std::string_view title_id;
};

inline constexpr int kBigAppReconcileBurstMs[] = {100, 300, 1000};
inline constexpr int kBigAppReconcileBurstCount =
    static_cast<int>(sizeof(kBigAppReconcileBurstMs) /
                     sizeof(kBigAppReconcileBurstMs[0]));
inline constexpr int kBigAppReconcileFallbackMs = 2000;

/**
 * Flags required on SceSysCore's EVFILT_PROC knote so NOTE_TRACK children
 * inherit NOTE_EXIT and deliver exit notifications in event.fflags.
 */
inline constexpr uint32_t syscore_proc_watch_fflags(
    uint32_t note_fork, uint32_t note_exec, uint32_t note_exit,
    uint32_t note_track) noexcept {
  return note_fork | note_exec | note_exit | note_track;
}

/**
 * FreeBSD/PS5 EVFILT_PROC reports process termination via NOTE_EXIT in fflags
 * (when requested) and EV_EOF in flags. Treat either as process exit.
 */
inline constexpr bool proc_event_indicates_exit(uint32_t fflags,
                                                uint32_t note_exit_bit,
                                                uint16_t flags,
                                                uint16_t ev_eof_bit) noexcept {
  return (fflags & note_exit_bit) != 0 || (flags & ev_eof_bit) != 0;
}

struct TrackedBigApp {
  uint32_t app_id = 0;
  std::string title_id;
};

/** Tracks active Big App PIDs and prunes dead entries if an exit event was missed. */
class BigAppTracker final {
public:
  bool empty() const noexcept { return big_apps_.empty(); }

  bool contains(pid_t pid) const { return pid > 1 && big_apps_.count(pid) != 0; }

  void track(pid_t pid, uint32_t app_id, std::string title_id) {
    if (pid <= 1 || title_id.empty())
      return;
    big_apps_[pid] = {app_id, std::move(title_id)};
  }

  bool take_exited(pid_t pid, TrackedBigApp *out) {
    const auto found = big_apps_.find(pid);
    if (found == big_apps_.end())
      return false;
    if (out != nullptr)
      *out = found->second;
    big_apps_.erase(found);
    return true;
  }

  template <typename IsAliveFn>
  std::vector<std::pair<pid_t, TrackedBigApp>> prune_dead(IsAliveFn &&is_alive) {
    std::vector<std::pair<pid_t, TrackedBigApp>> exited;
    for (auto it = big_apps_.begin(); it != big_apps_.end();) {
      if (!is_alive(it->first)) {
        exited.emplace_back(it->first, std::move(it->second));
        it = big_apps_.erase(it);
      } else {
        ++it;
      }
    }
    return exited;
  }

private:
  std::map<pid_t, TrackedBigApp> big_apps_;
};

inline bool running_snapshot_usable(const RunningBigAppSnapshot &running) {
  return running.query_ok && running.pid > 1 && running.app_id >= 0 &&
         !running.title_id.empty();
}

inline bool exec_snapshot_usable(const ExecSnapshot &exec) {
  return exec.pid > 1 && exec.app_info_rc == 0 && !exec.title_id.empty() &&
         !exec.already_tracked;
}

inline bool is_system_app_title(std::string_view title_id) {
  return title_id.size() >= 4 && title_id.compare(0, 4, "NPXS") == 0;
}

inline const char *big_app_collect_reason_name(BigAppCollectReason reason) {
  switch (reason) {
  case BigAppCollectReason::AlreadyTracked:
    return "already-tracked";
  case BigAppCollectReason::ExecNotReady:
    return "exec-not-ready";
  case BigAppCollectReason::ExecNotRunningBigApp:
    return "exec-not-running-big-app";
  case BigAppCollectReason::RunningQueryNotReady:
    return "running-query-not-ready";
  case BigAppCollectReason::RunningPidInvalid:
    return "running-pid-invalid";
  case BigAppCollectReason::PublishFromExec:
    return "exec";
  case BigAppCollectReason::PublishFromRunning:
    return "running";
  }
  return "unknown";
}

inline BigAppCollectDecision
decide_big_app_started(const ExecSnapshot &exec,
                       const RunningBigAppSnapshot &running,
                       bool running_pid_already_tracked) {
  BigAppCollectDecision decision;

  if (running_snapshot_usable(running)) {
    decision.pid = running.pid;
    decision.app_id = static_cast<uint32_t>(running.app_id);
    decision.title_id = running.title_id;
    if (running_pid_already_tracked) {
      decision.action = BigAppCollectAction::Ignore;
      decision.reason = BigAppCollectReason::AlreadyTracked;
      return decision;
    }
    decision.action = BigAppCollectAction::PublishStarted;
    const bool exec_matches =
        exec.pid == running.pid && exec.app_info_rc == 0 &&
        !exec.title_id.empty() && exec.title_id == running.title_id &&
        exec.app_id == static_cast<uint32_t>(running.app_id);
    decision.reason = exec_matches ? BigAppCollectReason::PublishFromExec
                                   : BigAppCollectReason::PublishFromRunning;
    return decision;
  }

  if (exec_snapshot_usable(exec) && !is_system_app_title(exec.title_id)) {
    decision.action = BigAppCollectAction::PublishStarted;
    decision.reason = BigAppCollectReason::PublishFromExec;
    decision.pid = exec.pid;
    decision.app_id = exec.app_id;
    decision.title_id = exec.title_id;
    return decision;
  }

  decision.pid = exec.pid;
  decision.app_id = exec.app_id;
  decision.title_id = exec.title_id;
  decision.action = BigAppCollectAction::Ignore;
  if (exec.already_tracked) {
    decision.reason = BigAppCollectReason::AlreadyTracked;
  } else if (exec_snapshot_usable(exec) &&
             is_system_app_title(exec.title_id)) {
    decision.reason = BigAppCollectReason::ExecNotRunningBigApp;
  } else if (!running.query_ok) {
    decision.reason = BigAppCollectReason::RunningQueryNotReady;
  } else if (running.pid <= 1) {
    decision.reason = BigAppCollectReason::RunningPidInvalid;
  } else {
    decision.reason = BigAppCollectReason::ExecNotReady;
  }
  return decision;
}

} // namespace onion::lifecycle
