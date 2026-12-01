/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * kqueue EVFILT_TIMER power-state & resume coordinator (zero 100ms usleep
 * polling thread). Uses 1000ms cadence while awake, 250ms while in standby, and
 * a non-blocking EVFILT_TIMER state machine for post-resume listener recovery.
 */

#include "daemon_housekeeping.hpp"
#include "daemon_ops.hpp"
#include "daemon_power_state.hpp"
#include "plugin_ipc_server.hpp"
#include "plugin_manager_runtime.hpp"
#include "sprx_plugin_manager_runtime.hpp"

#include <onion/platform.h>

#include <atomic>
#include <csignal>
#include <unistd.h>

namespace {

constexpr uint32_t kAwakeCheckMs = 1000;
constexpr uint32_t kStandbyCheckMs = 250;
constexpr uint32_t kSettleDelayMs = 1000;
constexpr uint32_t kListenerPollMs = 100;
constexpr int kMaxListenerWaitTicks = 30;

enum class ResumePhase : uint8_t {
  Monitoring = 0,
  Settling = 1,
  WaitingListeners = 2,
};

struct ResumeCoordinator {
  onion::lifecycle::KqueueReactor *reactor = nullptr;
  ResumePhase phase = ResumePhase::Monitoring;
  int listener_wait_ticks = 0;
};

ResumeCoordinator g_resume;

bool listeners_ready() {
  return control_tcp_is_listening() && crit_ipc_is_listening() &&
         onion::daemon::plugin_ipc::is_listening();
}

void finish_listener_recovery(bool ready) {
  LOG_INFO("rest: listener recovery %s (tcp9048=%d crit_ipc=%d plugin_ipc=%d)",
           ready ? "ready" : "pending", control_tcp_is_listening() ? 1 : 0,
           crit_ipc_is_listening() ? 1 : 0,
           onion::daemon::plugin_ipc::is_listening() ? 1 : 0);

  if (onion::daemon::plugin_ipc::is_listening()) {
    /* plugin_ipc restart closes every stream; restart managed processes so
     * their SDK clients perform HELLO again on a fresh connection. */
    onion::daemon::plugins::stop();
    onion::daemon::plugins::start();
    onion::daemon::sprx_plugins::reconcile();
  }

  /* NOTE_EXEC remains authoritative; this is only compensation. */
  toolbox_on_resume();
}

void on_resume_timer(uintptr_t, void *opaque) {
  auto *self = static_cast<ResumeCoordinator *>(opaque);
  if (!self || !self->reactor ||
      g_stack_shutting_down.load(std::memory_order_acquire)) {
    return;
  }

  switch (self->phase) {
  case ResumePhase::Monitoring: {
    const DaemonPowerState power_state = daemon_power_state_get();
    const bool sleeping = daemon_power_state_is_sleeping(power_state);
    if (toolbox_poll_resume_recovery(
            sleeping, power_state == DaemonPowerState::Working)) {
      LOG_INFO("rest: WORKING transition; starting recovery transaction");
      self->phase = ResumePhase::Settling;
      (void)self->reactor->set_oneshot_timer(
          onion::daemon::housekeeping::kTimerPowerResume, kSettleDelayMs,
          on_resume_timer, self);
      return;
    }
    const uint32_t next_ms = sleeping ? kStandbyCheckMs : kAwakeCheckMs;
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerPowerResume, next_ms,
        on_resume_timer, self);
    return;
  }

  case ResumePhase::Settling: {
    restart_crit_ipc_server();
    control_tcp_restart();
    onion::daemon::plugin_ipc::restart();
    const pid_t util_pid = runtime_owned_util_pid();
    if (util_pid > 1) {
      LOG_INFO("rest: signaling util pid=%d (SIGUSR1) to rebind IPC socket",
               static_cast<int>(util_pid));
      (void)kill(util_pid, SIGUSR1);
    }
    if (listeners_ready()) {
      finish_listener_recovery(true);
      self->phase = ResumePhase::Monitoring;
      (void)self->reactor->set_oneshot_timer(
          onion::daemon::housekeeping::kTimerPowerResume, kAwakeCheckMs,
          on_resume_timer, self);
      return;
    }
    self->phase = ResumePhase::WaitingListeners;
    self->listener_wait_ticks = 0;
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerPowerResume, kListenerPollMs,
        on_resume_timer, self);
    return;
  }

  case ResumePhase::WaitingListeners: {
    const bool ready = listeners_ready();
    if (!ready && ++self->listener_wait_ticks < kMaxListenerWaitTicks) {
      (void)self->reactor->set_oneshot_timer(
          onion::daemon::housekeeping::kTimerPowerResume, kListenerPollMs,
          on_resume_timer, self);
      return;
    }
    finish_listener_recovery(ready);
    self->phase = ResumePhase::Monitoring;
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerPowerResume, kAwakeCheckMs,
        on_resume_timer, self);
    return;
  }
  }
}

void on_notify_deferred_task(void *opaque) {
  auto *self = static_cast<ResumeCoordinator *>(opaque);
  if (!self || !self->reactor || self->phase != ResumePhase::Monitoring ||
      g_stack_shutting_down.load(std::memory_order_acquire)) {
    return;
  }
  (void)self->reactor->set_oneshot_timer(
      onion::daemon::housekeeping::kTimerPowerResume, kStandbyCheckMs,
      on_resume_timer, self);
}

} // namespace

void resume_recovery_attach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  g_resume.reactor = &reactor;
  g_resume.phase = ResumePhase::Monitoring;
  g_resume.listener_wait_ticks = 0;
  (void)reactor.set_oneshot_timer(
      onion::daemon::housekeeping::kTimerPowerResume, kAwakeCheckMs,
      on_resume_timer, &g_resume);
}

void resume_recovery_detach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  reactor.cancel_timer(onion::daemon::housekeeping::kTimerPowerResume);
  if (g_resume.reactor == &reactor) {
    g_resume.reactor = nullptr;
  }
}

void resume_recovery_notify_deferred() noexcept {
  if (g_resume.reactor && g_resume.reactor->is_running()) {
    (void)g_resume.reactor->post(on_notify_deferred_task, &g_resume);
  }
}
