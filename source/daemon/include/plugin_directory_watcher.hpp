#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <onion/kqueue_reactor.hpp>
#include <string>

namespace onion::daemon {

class PluginDirectoryWatcher {
public:
  using Callback = void (*)(void *context);

  PluginDirectoryWatcher(
      std::string path, Callback callback, void *context,
      onion::lifecycle::KqueueReactor *shared_reactor = nullptr,
      uintptr_t vnode_id = 1, uintptr_t debounce_timer_id = 10,
      uintptr_t fallback_timer_id = 11);
  ~PluginDirectoryWatcher();

  PluginDirectoryWatcher(const PluginDirectoryWatcher &) = delete;
  PluginDirectoryWatcher &operator=(const PluginDirectoryWatcher &) = delete;

  bool start();
  void stop();
  bool running() const { return running_.load(std::memory_order_acquire); }

private:
  static void on_vnode_event(uintptr_t watch_id, uint32_t fflags,
                             void *context);
  static void on_debounce_timer(uintptr_t timer_id, void *context);
  static void on_fallback_timer(uintptr_t timer_id, void *context);

  onion::lifecycle::KqueueReactor &active_reactor() noexcept {
    return shared_reactor_ ? *shared_reactor_ : owned_reactor_;
  }

  std::string path_;
  Callback callback_ = nullptr;
  void *context_ = nullptr;
  onion::lifecycle::KqueueReactor *shared_reactor_ = nullptr;
  onion::lifecycle::KqueueReactor owned_reactor_;
  uintptr_t vnode_id_ = 1;
  uintptr_t debounce_timer_id_ = 10;
  uintptr_t fallback_timer_id_ = 11;
  std::atomic_bool running_{false};
  mutable std::mutex control_mutex_;
};

} // namespace onion::daemon
