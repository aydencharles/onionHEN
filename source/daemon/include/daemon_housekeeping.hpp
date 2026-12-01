/* Copyright (C) 2026 OnionHEN
 *
 * Unified kqueue-backed housekeeping service for the crit daemon.
 * Consolidates power/resume coordination, runtime dependency supervision,
 * event-driven fan threshold maintenance, TCP :9048 control listener, config
 * directory auto-reload, and plugin directory vnode watching onto one joinable
 * KqueueReactor thread.
 */
#pragma once

#include <cstdint>
#include <onion/kqueue_reactor.hpp>

namespace onion::daemon::housekeeping {

enum TimerId : uintptr_t {
  kTimerPowerResume = 1,
  kTimerRuntimeSupervisor = 2,
  kTimerFanMaintenance = 3,
  kTimerControlTcpRetry = 4,
  kTimerPluginDirDebounce = 10,
  kTimerPluginDirFallback = 11,
  kTimerConfigDirDebounce = 12,
};

enum VnodeWatchId : uintptr_t {
  kVnodePluginDir = 1,
  kVnodeConfigDir = 2,
};

/** Start the shared housekeeping KqueueReactor and attach all subsystems. */
bool start() noexcept;

/** Detach all subsystems and join the housekeeping KqueueReactor thread. */
void stop() noexcept;

/** Shared reactor instance (valid before/during/after start for registration). */
onion::lifecycle::KqueueReactor &reactor() noexcept;

} // namespace onion::daemon::housekeeping

void resume_recovery_attach(onion::lifecycle::KqueueReactor &reactor) noexcept;
void resume_recovery_detach(onion::lifecycle::KqueueReactor &reactor) noexcept;
void resume_recovery_notify_deferred() noexcept;

void runtime_supervisor_attach(
    onion::lifecycle::KqueueReactor &reactor) noexcept;
void runtime_supervisor_detach(
    onion::lifecycle::KqueueReactor &reactor) noexcept;

void fan_maintenance_attach(onion::lifecycle::KqueueReactor &reactor) noexcept;
void fan_maintenance_detach(onion::lifecycle::KqueueReactor &reactor) noexcept;
void fan_maintenance_notify_config_changed() noexcept;

void control_tcp_attach(onion::lifecycle::KqueueReactor &reactor) noexcept;
void control_tcp_detach(onion::lifecycle::KqueueReactor &reactor) noexcept;
