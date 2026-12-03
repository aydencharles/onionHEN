/* Copyright (C) 2026 OnionHEN
 *
 * Unified BSD kqueue event reactor managing EVFILT_TIMER, EVFILT_VNODE,
 * EVFILT_READ, and cross-thread wake tasks under a symmetric start()/stop()
 * (pthread_join) lifecycle.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <string>
#include <sys/types.h>
#include <sys/event.h>

// NOTE_REVOKE is not implemented by every kqueue provider (for example,
// libkqueue on Linux). Treat it as unsupported when the platform omits it.
#ifndef NOTE_REVOKE
#define NOTE_REVOKE 0
#endif
#include <unordered_map>

// libkqueue's event.h defines NOTE_REVOKE and then undefines it.
// The watch mask still names the bit. Linux does not report it.
#ifndef NOTE_REVOKE
#define NOTE_REVOKE 0x0040
#endif

namespace onion::lifecycle {

class KqueueReactor final {
public:
  using TimerCallback = void (*)(uintptr_t timer_id, void *context);
  using ReadCallback = void (*)(int fd, int64_t bytes_available, uint16_t flags,
                                void *context);
  using VnodeCallback = void (*)(uintptr_t watch_id, uint32_t fflags,
                                 void *context);
  using TaskCallback = void (*)(void *context);

  static constexpr uint32_t kDefaultVnodeFlags =
      NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_DELETE | NOTE_RENAME |
      NOTE_REVOKE;

  static constexpr uintptr_t kReservedInternalTimerId = ~uintptr_t{0};

  KqueueReactor() noexcept = default;
  ~KqueueReactor();

  KqueueReactor(const KqueueReactor &) = delete;
  KqueueReactor &operator=(const KqueueReactor &) = delete;

  /** Create kqueue + wake pipe and start the joinable reactor worker thread. */
  bool start(const char *thread_name = nullptr) noexcept;

  /** Wake kevent() immediately, join the worker thread, and close owned FDs. */
  void stop() noexcept;

  bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  bool on_reactor_thread() const noexcept;

  /** Enqueue an async callback to run on the reactor thread and wake kevent. */
  bool post(TaskCallback callback, void *context = nullptr) noexcept;

  /** Arm or update a repeating EVFILT_TIMER (interval_ms >= 1). */
  bool set_periodic_timer(uintptr_t timer_id, uint32_t interval_ms,
                          TimerCallback callback,
                          void *context = nullptr) noexcept;

  /** Arm or re-arm a one-shot EVFILT_TIMER (delay_ms == 0 posts immediately). */
  bool set_oneshot_timer(uintptr_t timer_id, uint32_t delay_ms,
                         TimerCallback callback,
                         void *context = nullptr) noexcept;

  /** Cancel an armed timer. Safe to call from inside or outside callbacks. */
  void cancel_timer(uintptr_t timer_id) noexcept;

  /** Register or update an EVFILT_READ watch on an open descriptor. */
  bool set_read_watch(int fd, ReadCallback callback,
                      void *context = nullptr) noexcept;

  /** Enable or disable an existing EVFILT_READ watch without removing it. */
  bool set_read_watch_enabled(int fd, bool enabled) noexcept;

  /** Remove an EVFILT_READ watch (caller retains ownership of `fd`). */
  void remove_read_watch(int fd) noexcept;

  /**
   * Watch a filesystem directory or file via EVFILT_VNODE.
   * If `ensure_dir` is true, creates missing leaf/parent directories before
   * opening. If the target cannot be opened yet or is invalidated by
   * NOTE_DELETE/NOTE_RENAME/NOTE_REVOKE, retries automatically every
   * `auto_reopen_ms` when > 0.
   */
  bool set_vnode_watch(uintptr_t watch_id, std::string path, bool is_directory,
                       uint32_t fflags, VnodeCallback callback,
                       void *context = nullptr, bool ensure_dir = false,
                       uint32_t auto_reopen_ms = 1000) noexcept;

  void remove_vnode_watch(uintptr_t watch_id) noexcept;

private:
  struct TimerEntry {
    TimerCallback callback = nullptr;
    void *context = nullptr;
    uint32_t interval_ms = 0;
    bool oneshot = false;
  };

  struct ReadEntry {
    ReadCallback callback = nullptr;
    void *context = nullptr;
    bool enabled = true;
  };

  struct VnodeEntry {
    uintptr_t watch_id = 0;
    std::string path;
    VnodeCallback callback = nullptr;
    void *context = nullptr;
    uint32_t fflags = 0;
    uint32_t auto_reopen_ms = 1000;
    int fd = -1;
    bool is_directory = true;
    bool ensure_dir = false;
  };

  struct TaskItem {
    TaskCallback callback = nullptr;
    void *context = nullptr;
  };

  static void *thread_entry(void *opaque) noexcept;
  void run() noexcept;
  void wake() noexcept;
  void drain_wake_pipe() noexcept;
  void run_pending_tasks() noexcept;
  bool try_open_vnode_locked(VnodeEntry &entry) noexcept;
  void update_vnode_retry_timer_locked() noexcept;
  void retry_pending_vnodes() noexcept;

  mutable std::mutex lifecycle_mutex_;
  mutable std::mutex state_mutex_;
  int kq_ = -1;
  int wake_read_ = -1;
  int wake_write_ = -1;
  pthread_t thread_{};
  std::atomic_bool running_{false};
  std::atomic_bool thread_id_valid_{false};
  bool started_ = false;
  bool vnode_retry_armed_ = false;
  std::string thread_name_;

  std::unordered_map<uintptr_t, TimerEntry> timers_;
  std::unordered_map<int, ReadEntry> reads_;
  std::unordered_map<uintptr_t, VnodeEntry> vnodes_;
  std::unordered_map<int, uintptr_t> fd_to_vnode_;
  std::deque<TaskItem> tasks_;
};

} // namespace onion::lifecycle
