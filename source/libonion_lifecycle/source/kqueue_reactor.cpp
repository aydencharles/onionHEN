/* Copyright (C) 2026 OnionHEN */

#include <onion/kqueue_reactor.hpp>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace onion::lifecycle {
namespace {

bool set_nonblocking_cloexec(int fd) noexcept {
  const int fl = fcntl(fd, F_GETFL, 0);
  const int fdfl = fcntl(fd, F_GETFD, 0);
  return fl >= 0 && fdfl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0 &&
         fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) == 0;
}

bool set_cloexec_only(int fd) noexcept {
  const int fdfl = fcntl(fd, F_GETFD, 0);
  return fdfl >= 0 && fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) == 0;
}

void ensure_directory_tree_2(const std::string &path) noexcept {
  const std::size_t slash = path.find_last_of('/');
  if (slash != std::string::npos && slash != 0) {
    (void)mkdir(path.substr(0, slash).c_str(), 0777);
  }
  (void)mkdir(path.c_str(), 0777);
}

} // namespace

KqueueReactor::~KqueueReactor() { stop(); }

bool KqueueReactor::start(const char *thread_name) noexcept {
  std::lock_guard<std::mutex> life_lock(lifecycle_mutex_);
  if (started_) {
    return true;
  }

  const int kq = kqueue();
  if (kq < 0) {
    return false;
  }
  (void)set_cloexec_only(kq);

  int pipe_fds[2] = {-1, -1};
  if (pipe(pipe_fds) != 0 || !set_nonblocking_cloexec(pipe_fds[0]) ||
      !set_nonblocking_cloexec(pipe_fds[1])) {
    if (pipe_fds[0] >= 0)
      close(pipe_fds[0]);
    if (pipe_fds[1] >= 0)
      close(pipe_fds[1]);
    close(kq);
    return false;
  }

  struct kevent wake_ev {};
  EV_SET(&wake_ev, static_cast<uintptr_t>(pipe_fds[0]), EVFILT_READ,
         EV_ADD | EV_ENABLE, 0, 0, nullptr);
  if (kevent(kq, &wake_ev, 1, nullptr, 0, nullptr) != 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    close(kq);
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    kq_ = kq;
    wake_read_ = pipe_fds[0];
    wake_write_ = pipe_fds[1];
    vnode_retry_armed_ = false;
    thread_name_ = thread_name ? thread_name : "";
  }

  running_.store(true, std::memory_order_release);
  if (pthread_create(&thread_, nullptr, thread_entry, this) != 0) {
    running_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(state_mutex_);
    close(wake_read_);
    close(wake_write_);
    close(kq_);
    wake_read_ = -1;
    wake_write_ = -1;
    kq_ = -1;
    timers_.clear();
    reads_.clear();
    vnodes_.clear();
    fd_to_vnode_.clear();
    tasks_.clear();
    return false;
  }

  thread_id_valid_.store(true, std::memory_order_release);
  started_ = true;
  return true;
}

void KqueueReactor::stop() noexcept {
  std::lock_guard<std::mutex> life_lock(lifecycle_mutex_);
  if (!started_) {
    return;
  }

  running_.store(false, std::memory_order_release);
  wake();

  if (!thread_id_valid_.load(std::memory_order_acquire) ||
      !pthread_equal(pthread_self(), thread_)) {
    (void)pthread_join(thread_, nullptr);
  }
  thread_id_valid_.store(false, std::memory_order_release);

  std::lock_guard<std::mutex> lock(state_mutex_);
  for (auto &[id, entry] : vnodes_) {
    (void)id;
    if (entry.fd >= 0) {
      close(entry.fd);
      entry.fd = -1;
    }
  }
  vnodes_.clear();
  fd_to_vnode_.clear();
  timers_.clear();
  reads_.clear();
  tasks_.clear();
  vnode_retry_armed_ = false;

  if (wake_read_ >= 0) {
    close(wake_read_);
    wake_read_ = -1;
  }
  if (wake_write_ >= 0) {
    close(wake_write_);
    wake_write_ = -1;
  }
  if (kq_ >= 0) {
    close(kq_);
    kq_ = -1;
  }
  started_ = false;
}

bool KqueueReactor::on_reactor_thread() const noexcept {
  return thread_id_valid_.load(std::memory_order_acquire) &&
         pthread_equal(pthread_self(), thread_);
}

void KqueueReactor::wake() noexcept {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (wake_write_ >= 0) {
    const uint8_t byte = 1;
    const ssize_t ignored = write(wake_write_, &byte, sizeof(byte));
    (void)ignored;
  }
}

bool KqueueReactor::post(TaskCallback callback, void *context) noexcept {
  if (!callback) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0 || !running_.load(std::memory_order_acquire)) {
    return false;
  }
  tasks_.push_back({callback, context});
  if (wake_write_ >= 0) {
    const uint8_t byte = 1;
    const ssize_t ignored = write(wake_write_, &byte, sizeof(byte));
    (void)ignored;
  }
  return true;
}

bool KqueueReactor::set_periodic_timer(uintptr_t timer_id, uint32_t interval_ms,
                                       TimerCallback callback,
                                       void *context) noexcept {
  if (!callback || interval_ms == 0 || timer_id == kReservedInternalTimerId) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0) {
    return false;
  }
  struct kevent ev {};
  EV_SET(&ev, timer_id, EVFILT_TIMER, EV_ADD | EV_ENABLE, 0,
         static_cast<intptr_t>(interval_ms), nullptr);
  if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
    return false;
  }
  timers_[timer_id] = TimerEntry{callback, context, interval_ms, false};
  return true;
}

bool KqueueReactor::set_oneshot_timer(uintptr_t timer_id, uint32_t delay_ms,
                                      TimerCallback callback,
                                      void *context) noexcept {
  if (!callback || timer_id == kReservedInternalTimerId) {
    return false;
  }
  const uint32_t effective_ms = delay_ms == 0 ? 1u : delay_ms;
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0) {
    return false;
  }
  struct kevent ev {};
  EV_SET(&ev, timer_id, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, 0,
         static_cast<intptr_t>(effective_ms), nullptr);
  if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
    return false;
  }
  timers_[timer_id] = TimerEntry{callback, context, effective_ms, true};
  return true;
}

void KqueueReactor::cancel_timer(uintptr_t timer_id) noexcept {
  if (timer_id == kReservedInternalTimerId) {
    return;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  const auto it = timers_.find(timer_id);
  if (it == timers_.end()) {
    return;
  }
  const bool was_oneshot = it->second.oneshot;
  timers_.erase(it);
  if (kq_ >= 0 && !was_oneshot) {
    struct kevent ev {};
    EV_SET(&ev, timer_id, EVFILT_TIMER, EV_DELETE, 0, 0, nullptr);
    (void)kevent(kq_, &ev, 1, nullptr, 0, nullptr);
  } else if (kq_ >= 0) {
    struct kevent ev {};
    EV_SET(&ev, timer_id, EVFILT_TIMER, EV_DELETE, 0, 0, nullptr);
    (void)kevent(kq_, &ev, 1, nullptr, 0, nullptr);
  }
}

bool KqueueReactor::set_read_watch(int fd, ReadCallback callback,
                                   void *context) noexcept {
  if (fd < 0 || !callback) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0 || fd == wake_read_) {
    return false;
  }
  struct kevent ev {};
  EV_SET(&ev, static_cast<uintptr_t>(fd), EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0,
         nullptr);
  if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
    return false;
  }
  reads_[fd] = ReadEntry{callback, context, true};
  return true;
}

bool KqueueReactor::set_read_watch_enabled(int fd, bool enabled) noexcept {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0) {
    return false;
  }
  const auto it = reads_.find(fd);
  if (it == reads_.end()) {
    return false;
  }
  struct kevent ev {};
  EV_SET(&ev, static_cast<uintptr_t>(fd), EVFILT_READ,
         enabled ? EV_ENABLE : EV_DISABLE, 0, 0, nullptr);
  if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
    return false;
  }
  it->second.enabled = enabled;
  return true;
}

void KqueueReactor::remove_read_watch(int fd) noexcept {
  if (fd < 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (reads_.erase(fd) == 0) {
    return;
  }
  if (kq_ >= 0) {
    struct kevent ev {};
    EV_SET(&ev, static_cast<uintptr_t>(fd), EVFILT_READ, EV_DELETE, 0, 0,
           nullptr);
    (void)kevent(kq_, &ev, 1, nullptr, 0, nullptr);
  }
}

bool KqueueReactor::try_open_vnode_locked(VnodeEntry &entry) noexcept {
  if (entry.fd >= 0) {
    return true;
  }
  if (entry.ensure_dir && entry.is_directory) {
    ensure_directory_tree_2(entry.path);
  }
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  if (entry.is_directory) {
    flags |= O_DIRECTORY;
  }
#endif
  const int fd = open(entry.path.c_str(), flags);
  if (fd < 0) {
    return false;
  }
  (void)set_cloexec_only(fd);
  struct kevent ev {};
  EV_SET(&ev, static_cast<uintptr_t>(fd), EVFILT_VNODE,
         EV_ADD | EV_ENABLE | EV_CLEAR, entry.fflags, 0, nullptr);
  if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
    close(fd);
    return false;
  }
  entry.fd = fd;
  fd_to_vnode_[fd] = entry.watch_id;
  return true;
}

void KqueueReactor::update_vnode_retry_timer_locked() noexcept {
  if (kq_ < 0) {
    return;
  }
  uint32_t min_retry_ms = 0;
  for (const auto &[id, entry] : vnodes_) {
    (void)id;
    if (entry.fd < 0 && entry.auto_reopen_ms > 0) {
      if (min_retry_ms == 0 || entry.auto_reopen_ms < min_retry_ms) {
        min_retry_ms = entry.auto_reopen_ms;
      }
    }
  }

  if (min_retry_ms > 0 && !vnode_retry_armed_) {
    struct kevent ev {};
    EV_SET(&ev, kReservedInternalTimerId, EVFILT_TIMER, EV_ADD | EV_ENABLE, 0,
           static_cast<intptr_t>(min_retry_ms), nullptr);
    if (kevent(kq_, &ev, 1, nullptr, 0, nullptr) == 0) {
      vnode_retry_armed_ = true;
    }
  } else if (min_retry_ms == 0 && vnode_retry_armed_) {
    struct kevent ev {};
    EV_SET(&ev, kReservedInternalTimerId, EVFILT_TIMER, EV_DELETE, 0, 0,
           nullptr);
    (void)kevent(kq_, &ev, 1, nullptr, 0, nullptr);
    vnode_retry_armed_ = false;
  }
}

bool KqueueReactor::set_vnode_watch(uintptr_t watch_id, std::string path,
                                    bool is_directory, uint32_t fflags,
                                    VnodeCallback callback, void *context,
                                    bool ensure_dir,
                                    uint32_t auto_reopen_ms) noexcept {
  if (path.empty() || !callback) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (kq_ < 0) {
    return false;
  }

  const auto prev = vnodes_.find(watch_id);
  if (prev != vnodes_.end()) {
    if (prev->second.fd >= 0) {
      fd_to_vnode_.erase(prev->second.fd);
      close(prev->second.fd);
    }
    vnodes_.erase(prev);
  }

  VnodeEntry entry{};
  entry.watch_id = watch_id;
  entry.path = std::move(path);
  entry.callback = callback;
  entry.context = context;
  entry.fflags = fflags != 0 ? fflags : kDefaultVnodeFlags;
  entry.auto_reopen_ms = auto_reopen_ms;
  entry.fd = -1;
  entry.is_directory = is_directory;
  entry.ensure_dir = ensure_dir;

  const bool opened = try_open_vnode_locked(entry);
  if (!opened && auto_reopen_ms == 0) {
    update_vnode_retry_timer_locked();
    return false;
  }
  vnodes_.emplace(watch_id, std::move(entry));
  update_vnode_retry_timer_locked();
  return true;
}

void KqueueReactor::remove_vnode_watch(uintptr_t watch_id) noexcept {
  std::lock_guard<std::mutex> lock(state_mutex_);
  const auto it = vnodes_.find(watch_id);
  if (it == vnodes_.end()) {
    return;
  }
  if (it->second.fd >= 0) {
    fd_to_vnode_.erase(it->second.fd);
    close(it->second.fd);
  }
  vnodes_.erase(it);
  update_vnode_retry_timer_locked();
}

void KqueueReactor::retry_pending_vnodes() noexcept {
  struct ReopenedNotification {
    uintptr_t watch_id;
    VnodeCallback callback;
    void *context;
  };
  std::vector<ReopenedNotification> reopened;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    for (auto &[id, entry] : vnodes_) {
      if (entry.fd < 0 && try_open_vnode_locked(entry)) {
        reopened.push_back({id, entry.callback, entry.context});
      }
    }
    update_vnode_retry_timer_locked();
  }
  for (const auto &item : reopened) {
    if (item.callback) {
      item.callback(item.watch_id, NOTE_WRITE, item.context);
    }
  }
}

void KqueueReactor::drain_wake_pipe() noexcept {
  int wake_fd = -1;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    wake_fd = wake_read_;
  }
  if (wake_fd < 0) {
    return;
  }
  uint8_t scratch[64];
  while (read(wake_fd, scratch, sizeof(scratch)) > 0) {
  }
}

void KqueueReactor::run_pending_tasks() noexcept {
  while (running_.load(std::memory_order_acquire)) {
    TaskItem item{};
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (tasks_.empty()) {
        break;
      }
      item = tasks_.front();
      tasks_.pop_front();
    }
    if (item.callback) {
      item.callback(item.context);
    }
  }
}

void *KqueueReactor::thread_entry(void *opaque) noexcept {
  auto *self = static_cast<KqueueReactor *>(opaque);
#if defined(__APPLE__)
  if (!self->thread_name_.empty()) {
    (void)pthread_setname_np(self->thread_name_.c_str());
  }
#endif
  self->run();
  return nullptr;
}

void KqueueReactor::run() noexcept {
  struct kevent events[32]{};
  while (running_.load(std::memory_order_acquire)) {
    int kq = -1;
    int wake_fd = -1;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      kq = kq_;
      wake_fd = wake_read_;
    }
    if (kq < 0) {
      break;
    }

    run_pending_tasks();
    if (!running_.load(std::memory_order_acquire)) {
      break;
    }

    const int count = kevent(kq, nullptr, 0, events,
                             static_cast<int>(sizeof(events) / sizeof(events[0])),
                             nullptr);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }

    for (int i = 0; i < count && running_.load(std::memory_order_acquire); ++i) {
      const struct kevent &ev = events[i];
      if (ev.flags & EV_ERROR) {
        continue;
      }

      if (ev.filter == EVFILT_READ) {
        const int fd = static_cast<int>(ev.ident);
        if (fd == wake_fd) {
          drain_wake_pipe();
          run_pending_tasks();
          continue;
        }
        ReadCallback cb = nullptr;
        void *ctx = nullptr;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          const auto it = reads_.find(fd);
          if (it != reads_.end() && it->second.enabled) {
            cb = it->second.callback;
            ctx = it->second.context;
          }
        }
        if (cb) {
          cb(fd, static_cast<int64_t>(ev.data), ev.flags, ctx);
        }
        continue;
      }

      if (ev.filter == EVFILT_TIMER) {
        const uintptr_t timer_id = ev.ident;
        if (timer_id == kReservedInternalTimerId) {
          retry_pending_vnodes();
          continue;
        }
        TimerCallback cb = nullptr;
        void *ctx = nullptr;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          const auto it = timers_.find(timer_id);
          if (it != timers_.end()) {
            cb = it->second.callback;
            ctx = it->second.context;
            if (it->second.oneshot) {
              timers_.erase(it);
            }
          }
        }
        if (cb) {
          cb(timer_id, ctx);
        }
        continue;
      }

      if (ev.filter == EVFILT_VNODE) {
        const int fd = static_cast<int>(ev.ident);
        const uint32_t fflags = ev.fflags;
        const bool invalidated =
            (fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)) != 0;
        uintptr_t watch_id = 0;
        VnodeCallback cb = nullptr;
        void *ctx = nullptr;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          const auto map_it = fd_to_vnode_.find(fd);
          if (map_it != fd_to_vnode_.end()) {
            watch_id = map_it->second;
            const auto v_it = vnodes_.find(watch_id);
            if (v_it != vnodes_.end()) {
              cb = v_it->second.callback;
              ctx = v_it->second.context;
              if (invalidated) {
                fd_to_vnode_.erase(map_it);
                close(v_it->second.fd);
                v_it->second.fd = -1;
                (void)try_open_vnode_locked(v_it->second);
                update_vnode_retry_timer_locked();
              }
            }
          }
        }
        if (cb) {
          cb(watch_id, fflags, ctx);
        }
      }
    }
  }
}

} // namespace onion::lifecycle
