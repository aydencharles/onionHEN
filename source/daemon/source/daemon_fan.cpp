/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Event-driven fan-threshold maintainer on the shared kqueue reactor.
 * Disarms EVFILT_TIMER completely when fan_control is automatic (0 wakeups) and
 * arms the 2s /dev/icc_fan hold timer only while manual control is enabled.
 */

#include "daemon_housekeeping.hpp"
#include "daemon_ops.hpp"
#include "globalconf.hpp"

#include <onion/log.h>
#include <onion/notify.h>
#include <onion/settings.hpp>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

constexpr int kFanIoctl = 0xC01C8F07;
constexpr uint32_t kFanRewriteIntervalMs = 2000;

enum class FanWriteResult {
  Ok,
  OpenFailed,
  IoctlFailed,
};

FanWriteResult write_icc_fan_threshold(int temp) {
  temp = onion::clamp_fan_threshold(temp);

  const int fd = open("/dev/icc_fan", O_RDONLY, 0);
  if (fd < 0)
    return FanWriteResult::OpenFailed;

  char data[10] = {};
  data[5] = static_cast<char>(temp);
  const int rc = ioctl(fd, kFanIoctl, data);
  const int ioctl_err = errno;
  close(fd);
  if (rc < 0) {
    errno = ioctl_err;
    return FanWriteResult::IoctlFailed;
  }
  return FanWriteResult::Ok;
}

struct FanMaintainer {
  onion::lifecycle::KqueueReactor *reactor = nullptr;
  bool holding = false;
  bool timer_armed = false;
  bool logged_write_error = false;
  int held_threshold = -1;
};

FanMaintainer g_fan;

void on_fan_timer(uintptr_t, void *opaque);

void sync_fan_state(FanMaintainer *self) {
  if (!self || !self->reactor ||
      g_stack_shutting_down.load(std::memory_order_acquire)) {
    return;
  }

  const onion::Settings cfg = g_settings.snapshot();
  if (!cfg.enable_fan_speed) {
    if (self->holding) {
      LOG_DEBUG("fan maintenance: idle (automatic; timer disarmed)");
      self->holding = false;
      self->held_threshold = -1;
      self->logged_write_error = false;
    }
    if (self->timer_armed) {
      self->reactor->cancel_timer(
          onion::daemon::housekeeping::kTimerFanMaintenance);
      self->timer_armed = false;
    }
    return;
  }

  if (!self->holding || self->held_threshold != cfg.fan_threshold) {
    LOG_DEBUG("fan maintenance: holding threshold %d C", cfg.fan_threshold);
    self->holding = true;
    self->held_threshold = cfg.fan_threshold;
    self->logged_write_error = false;
  }

  if (write_icc_fan_threshold(cfg.fan_threshold) == FanWriteResult::Ok) {
    self->logged_write_error = false;
  } else if (!self->logged_write_error) {
    LOG_ERROR("fan maintenance: rewrite failed: %s", strerror(errno));
    self->logged_write_error = true;
  }

  if (!self->timer_armed) {
    if (self->reactor->set_periodic_timer(
            onion::daemon::housekeeping::kTimerFanMaintenance,
            kFanRewriteIntervalMs, on_fan_timer, self)) {
      self->timer_armed = true;
    }
  }
}

void on_fan_timer(uintptr_t, void *opaque) {
  sync_fan_state(static_cast<FanMaintainer *>(opaque));
}

void on_fan_config_changed_task(void *opaque) {
  sync_fan_state(static_cast<FanMaintainer *>(opaque));
}

} // namespace

bool set_fan_threshold(int temp) {
  switch (write_icc_fan_threshold(temp)) {
  case FanWriteResult::Ok:
    return true;
  case FanWriteResult::OpenFailed:
    LOG_ERROR("fan: open /dev/icc_fan failed: %s", strerror(errno));
    onion_notify(true, "notify.fan.open_failed");
    return false;
  case FanWriteResult::IoctlFailed:
    LOG_ERROR("fan: ioctl failed: %s", strerror(errno));
    onion_notify(true, "notify.fan.set_failed");
    return false;
  }
  return false;
}

bool restore_automatic_fan() {
  return set_fan_threshold(onion::kFanAutomaticThresholdCelsius);
}

void fan_maintenance_attach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  g_fan = {};
  g_fan.reactor = &reactor;
  LOG_INFO("fan maintenance attached (event-driven kqueue timer)");
  (void)reactor.post(on_fan_config_changed_task, &g_fan);
}

void fan_maintenance_detach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  reactor.cancel_timer(onion::daemon::housekeeping::kTimerFanMaintenance);
  if (g_fan.reactor == &reactor) {
    g_fan.reactor = nullptr;
    g_fan.timer_armed = false;
  }
}

void fan_maintenance_notify_config_changed() noexcept {
  if (g_fan.reactor && g_fan.reactor->is_running()) {
    (void)g_fan.reactor->post(on_fan_config_changed_task, &g_fan);
  }
}
