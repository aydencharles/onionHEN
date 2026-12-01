/* Copyright (C) 2026 OnionHEN
 *
 * Non-blocking EVFILT_VNODE + EVFILT_TIMER plugin directory watcher backed by
 * KqueueReactor (shares the daemon's central housekeeping reactor in prod).
 */
#include "plugin_directory_watcher.hpp"

#include <onion/log.h>

namespace onion::daemon {
namespace {

constexpr uint32_t kDebounceMs = 150;
constexpr uint32_t kFallbackMs = 30 * 1000;

} // namespace

PluginDirectoryWatcher::PluginDirectoryWatcher(
    std::string path, Callback callback, void *context,
    onion::lifecycle::KqueueReactor *shared_reactor, uintptr_t vnode_id,
    uintptr_t debounce_timer_id, uintptr_t fallback_timer_id)
    : path_(std::move(path)), callback_(callback), context_(context),
      shared_reactor_(shared_reactor), vnode_id_(vnode_id),
      debounce_timer_id_(debounce_timer_id),
      fallback_timer_id_(fallback_timer_id) {}

PluginDirectoryWatcher::~PluginDirectoryWatcher() { stop(); }

bool PluginDirectoryWatcher::start() {
  std::lock_guard<std::mutex> lock(control_mutex_);
  if (running_.load(std::memory_order_acquire))
    return true;

  auto &reactor = active_reactor();
  if (!shared_reactor_ && !reactor.start("onion_plug_watch")) {
    LOG_ERROR("[plugins] watcher reactor start failed");
    return false;
  }
  if (shared_reactor_ && !reactor.is_running()) {
    LOG_ERROR("[plugins] shared housekeeping reactor is not running");
    return false;
  }

  if (!reactor.set_vnode_watch(
          vnode_id_, path_, /*is_directory=*/true,
          onion::lifecycle::KqueueReactor::kDefaultVnodeFlags, on_vnode_event,
          this, /*ensure_dir=*/true, /*auto_reopen_ms=*/1000)) {
    LOG_ERROR("[plugins] cannot register EVFILT_VNODE watch on %s",
              path_.c_str());
    if (!shared_reactor_)
      reactor.stop();
    return false;
  }

  (void)reactor.set_periodic_timer(fallback_timer_id_, kFallbackMs,
                                   on_fallback_timer, this);
  running_.store(true, std::memory_order_release);
  LOG_INFO("[plugins] watching %s", path_.c_str());
  return true;
}

void PluginDirectoryWatcher::stop() {
  std::lock_guard<std::mutex> lock(control_mutex_);
  if (!running_.exchange(false, std::memory_order_acq_rel))
    return;

  auto &reactor = active_reactor();
  reactor.cancel_timer(debounce_timer_id_);
  reactor.cancel_timer(fallback_timer_id_);
  reactor.remove_vnode_watch(vnode_id_);
  if (!shared_reactor_) {
    reactor.stop();
  }
}

void PluginDirectoryWatcher::on_vnode_event(uintptr_t, uint32_t,
                                            void *context) {
  auto *self = static_cast<PluginDirectoryWatcher *>(context);
  if (!self || !self->running_.load(std::memory_order_acquire))
    return;
  /* Coalesce burst file writes via EVFILT_TIMER without blocking kevent. */
  (void)self->active_reactor().set_oneshot_timer(
      self->debounce_timer_id_, kDebounceMs, on_debounce_timer, self);
}

void PluginDirectoryWatcher::on_debounce_timer(uintptr_t, void *context) {
  auto *self = static_cast<PluginDirectoryWatcher *>(context);
  if (!self || !self->running_.load(std::memory_order_acquire))
    return;
  if (self->callback_) {
    self->callback_(self->context_);
  }
}

void PluginDirectoryWatcher::on_fallback_timer(uintptr_t, void *context) {
  auto *self = static_cast<PluginDirectoryWatcher *>(context);
  if (!self || !self->running_.load(std::memory_order_acquire))
    return;
  if (self->callback_) {
    self->callback_(self->context_);
  }
}

} // namespace onion::daemon
