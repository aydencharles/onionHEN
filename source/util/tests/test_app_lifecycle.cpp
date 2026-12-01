#include "test_harness.h"

#include "plugin_directory_watcher.hpp"
#include <onion/app_lifecycle.hpp>
#include <onion/kqueue_reactor.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

struct FakeRuntime {
  onion::lifecycle::RuntimeStartupGate startup;
};

void *fake_runtime_ready(void *context) {
  auto *runtime = static_cast<FakeRuntime *>(context);
  runtime->startup.signal(onion::lifecycle::RuntimeStartupStatus::Ready);
  return nullptr;
}

void *fake_runtime_slow_ready(void *context) {
  auto *runtime = static_cast<FakeRuntime *>(context);
  usleep(20 * 1000);
  runtime->startup.signal(onion::lifecycle::RuntimeStartupStatus::Ready);
  return nullptr;
}

int test_fake_runtime_startup_handshake() {
  FakeRuntime runtime;
  pthread_t worker {};
  TEST_ASSERT_EQ_INT(0, pthread_create(&worker, nullptr, fake_runtime_ready,
                                       &runtime));
  TEST_ASSERT_TRUE(runtime.startup.wait_for(std::chrono::milliseconds(100)) ==
                   onion::lifecycle::RuntimeStartupStatus::Ready);
  TEST_ASSERT_EQ_INT(0, pthread_join(worker, nullptr));
  return 0;
}

int test_fake_runtime_timeout_cannot_be_revived() {
  FakeRuntime runtime;
  pthread_t worker {};
  TEST_ASSERT_EQ_INT(0, pthread_create(&worker, nullptr,
                                       fake_runtime_slow_ready, &runtime));
  TEST_ASSERT_TRUE(runtime.startup.wait_for(std::chrono::milliseconds(1)) ==
                   onion::lifecycle::RuntimeStartupStatus::Timeout);
  TEST_ASSERT_EQ_INT(0, pthread_join(worker, nullptr));
  TEST_ASSERT_TRUE(runtime.startup.status() ==
                   onion::lifecycle::RuntimeStartupStatus::Timeout);
  return 0;
}

int test_runtime_startup_gate_ready_failed_and_timeout() {
  onion::lifecycle::RuntimeStartupGate gate;
  TEST_ASSERT_TRUE(gate.status() ==
                   onion::lifecycle::RuntimeStartupStatus::Pending);
  gate.signal(onion::lifecycle::RuntimeStartupStatus::Ready);
  TEST_ASSERT_TRUE(gate.wait_for(std::chrono::milliseconds(1)) ==
                   onion::lifecycle::RuntimeStartupStatus::Ready);

  gate.reset();
  gate.signal(onion::lifecycle::RuntimeStartupStatus::Failed);
  TEST_ASSERT_TRUE(gate.wait_for(std::chrono::milliseconds(1)) ==
                   onion::lifecycle::RuntimeStartupStatus::Failed);

  gate.reset();
  TEST_ASSERT_TRUE(gate.wait_for(std::chrono::milliseconds(1)) ==
                   onion::lifecycle::RuntimeStartupStatus::Timeout);
  gate.signal(onion::lifecycle::RuntimeStartupStatus::Ready);
  TEST_ASSERT_TRUE(gate.status() ==
                   onion::lifecycle::RuntimeStartupStatus::Timeout);
  return 0;
}

int test_fake_syscore_listener_stops_on_owner_exit_only() {
  struct FakeListener {
    pid_t owner_pid = 100;
    bool running = true;

    void on_exit(pid_t event_pid) {
      if (onion::lifecycle::ProcessExitPolicy::should_stop_listener(
              owner_pid, event_pid))
        running = false;
    }
  } listener;

  listener.on_exit(101);
  TEST_ASSERT_TRUE(listener.running);
  listener.on_exit(100);
  TEST_ASSERT_TRUE(!listener.running);
  TEST_ASSERT_TRUE(!onion::lifecycle::ProcessExitPolicy::should_stop_listener(
      -1, 100));
  return 0;
}

struct Invocation {
  int subscriber_priority = 0;
  onion::lifecycle::EventType type;
  uint64_t sequence = 0;
};

class Recorder final : public onion::lifecycle::ISubscriber {
public:
  explicit Recorder(int value, std::vector<Invocation> &out,
                    std::mutex &out_mutex, bool should_succeed = true)
      : value_(value), out_(out), out_mutex_(out_mutex),
        should_succeed_(should_succeed) {}

  int priority() const noexcept override { return value_; }

  bool on_event(const onion::lifecycle::Event &event) noexcept override {
    std::lock_guard<std::mutex> lock(out_mutex_);
    out_.push_back({value_, event.type, event.sequence});
    return should_succeed_;
  }

private:
  int value_;
  std::vector<Invocation> &out_;
  std::mutex &out_mutex_;
  bool should_succeed_;
};

bool wait_for_count(const std::vector<Invocation> &events, std::mutex &mutex,
                    size_t count) {
  for (int attempt = 0; attempt < 1000; ++attempt) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (events.size() == count)
        return true;
    }
    usleep(1000);
  }
  return false;
}

int test_dispatches_fifo_by_priority() {
  std::vector<Invocation> events;
  std::mutex events_mutex;
  Recorder later(20, events, events_mutex);
  Recorder earlier(10, events, events_mutex);
  onion::lifecycle::Dispatcher dispatcher;
  TEST_ASSERT_TRUE(dispatcher.subscribe(later));
  TEST_ASSERT_TRUE(dispatcher.subscribe(earlier));
  TEST_ASSERT_TRUE(!dispatcher.subscribe(earlier));
  TEST_ASSERT_TRUE(dispatcher.start());
  TEST_ASSERT_TRUE(!dispatcher.subscribe(earlier));

  onion::lifecycle::Event started;
  started.type = onion::lifecycle::EventType::BigAppStarted;
  started.app = {123, 7, "CUSA12345"};
  onion::lifecycle::Event exited;
  exited.type = onion::lifecycle::EventType::BigAppExited;
  exited.app = {123, 7, "CUSA12345"};
  TEST_ASSERT_TRUE(dispatcher.publish(std::move(started)));
  TEST_ASSERT_TRUE(dispatcher.publish(std::move(exited)));
  TEST_ASSERT_TRUE(wait_for_count(events, events_mutex, 4));
  dispatcher.stop();

  std::lock_guard<std::mutex> lock(events_mutex);
  TEST_ASSERT_EQ_INT(4, static_cast<int>(events.size()));
  TEST_ASSERT_EQ_INT(10, events[0].subscriber_priority);
  TEST_ASSERT_EQ_INT(20, events[1].subscriber_priority);
  TEST_ASSERT_EQ_INT(10, events[2].subscriber_priority);
  TEST_ASSERT_EQ_INT(20, events[3].subscriber_priority);
  TEST_ASSERT_TRUE(events[0].type == onion::lifecycle::EventType::BigAppStarted);
  TEST_ASSERT_TRUE(events[2].type == onion::lifecycle::EventType::BigAppExited);
  TEST_ASSERT_EQ_U64(1, events[0].sequence);
  TEST_ASSERT_EQ_U64(1, events[1].sequence);
  TEST_ASSERT_EQ_U64(2, events[2].sequence);
  TEST_ASSERT_EQ_U64(2, events[3].sequence);
  return 0;
}

int test_stops_lower_priority_subscribers_after_failure() {
  std::vector<Invocation> events;
  std::mutex events_mutex;
  Recorder failing(10, events, events_mutex, false);
  Recorder blocked(100, events, events_mutex);
  onion::lifecycle::Dispatcher dispatcher;
  TEST_ASSERT_TRUE(dispatcher.subscribe(blocked));
  TEST_ASSERT_TRUE(dispatcher.subscribe(failing));
  TEST_ASSERT_TRUE(dispatcher.start());

  onion::lifecycle::Event event;
  event.type = onion::lifecycle::EventType::BigAppStarted;
  event.app = {123, 7, "CUSA12345"};
  TEST_ASSERT_TRUE(dispatcher.publish(std::move(event)));
  TEST_ASSERT_TRUE(wait_for_count(events, events_mutex, 1));
  dispatcher.stop();

  std::lock_guard<std::mutex> lock(events_mutex);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(events.size()));
  TEST_ASSERT_EQ_INT(10, events[0].subscriber_priority);
  return 0;
}

bool wait_atomic_at_least(const std::atomic<int> &counter, int target,
                          int max_ms = 1500) {
  for (int i = 0; i < max_ms; ++i) {
    if (counter.load(std::memory_order_acquire) >= target)
      return true;
    usleep(1000);
  }
  return counter.load(std::memory_order_acquire) >= target;
}

int test_kqueue_reactor_timers_read_vnode_and_fast_stop() {
  using onion::lifecycle::KqueueReactor;
  KqueueReactor reactor;
  TEST_ASSERT_TRUE(reactor.start("test_reactor"));
  TEST_ASSERT_TRUE(reactor.is_running());

  /* 1. Cross-thread post() + EVFILT_TIMER (periodic & self-rearming oneshot). */
  std::atomic<int> post_hits{0};
  TEST_ASSERT_TRUE(reactor.post(
      [](void *ctx) {
        static_cast<std::atomic<int> *>(ctx)->fetch_add(1);
      },
      &post_hits));
  TEST_ASSERT_TRUE(wait_atomic_at_least(post_hits, 1));

  std::atomic<int> periodic_hits{0};
  TEST_ASSERT_TRUE(reactor.set_periodic_timer(
      1u, 15,
      [](uintptr_t, void *ctx) {
        static_cast<std::atomic<int> *>(ctx)->fetch_add(1);
      },
      &periodic_hits));
  TEST_ASSERT_TRUE(wait_atomic_at_least(periodic_hits, 3));
  reactor.cancel_timer(1u);

  struct RearmCtx {
    KqueueReactor *r;
    std::atomic<int> hits{0};
  } rearm{&reactor};
  auto oneshot_cb = +[](uintptr_t id, void *ctx) {
    auto *rc = static_cast<RearmCtx *>(ctx);
    if (rc->hits.fetch_add(1) == 0) {
      (void)rc->r->set_oneshot_timer(id, 10,
                                     +[](uintptr_t, void *c2) {
                                       static_cast<RearmCtx *>(c2)->hits.fetch_add(1);
                                     },
                                     rc);
    }
  };
  TEST_ASSERT_TRUE(reactor.set_oneshot_timer(2u, 10, oneshot_cb, &rearm));
  TEST_ASSERT_TRUE(wait_atomic_at_least(rearm.hits, 2));

  /* 2. EVFILT_READ on a pipe. */
  int pipe_fds[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, pipe(pipe_fds));
  std::atomic<int> read_bytes{0};
  TEST_ASSERT_TRUE(reactor.set_read_watch(
      pipe_fds[0],
      [](int fd, int64_t, uint16_t, void *ctx) {
        char buf[16];
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0)
          static_cast<std::atomic<int> *>(ctx)->fetch_add(static_cast<int>(n));
      },
      &read_bytes));
  TEST_ASSERT_EQ_INT(4, static_cast<int>(write(pipe_fds[1], "ping", 4)));
  TEST_ASSERT_TRUE(wait_atomic_at_least(read_bytes, 4));
  reactor.remove_read_watch(pipe_fds[0]);
  close(pipe_fds[0]);
  close(pipe_fds[1]);

  /* 3. EVFILT_VNODE on a directory. */
  char dir_path[128]{};
  std::snprintf(dir_path, sizeof(dir_path), "/tmp/oh_kq_vnode_%d",
                static_cast<int>(getpid()));
  (void)mkdir(dir_path, 0777);
  std::atomic<int> vnode_hits{0};
  TEST_ASSERT_TRUE(reactor.set_vnode_watch(
      7u, dir_path, /*is_directory=*/true, KqueueReactor::kDefaultVnodeFlags,
      [](uintptr_t, uint32_t, void *ctx) {
        static_cast<std::atomic<int> *>(ctx)->fetch_add(1);
      },
      &vnode_hits, /*ensure_dir=*/true, /*auto_reopen_ms=*/200));

  const std::string probe_file = std::string(dir_path) + "/item.tmp";
  const int ffd = open(probe_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  TEST_ASSERT_TRUE(ffd >= 0);
  close(ffd);
  TEST_ASSERT_TRUE(wait_atomic_at_least(vnode_hits, 1));
  (void)unlink(probe_file.c_str());
  (void)rmdir(dir_path);
  reactor.remove_vnode_watch(7u);

  /* 4. Arm a long 30s timer and verify stop() wakes + joins immediately. */
  TEST_ASSERT_TRUE(reactor.set_oneshot_timer(
      99u, 30000, [](uintptr_t, void *) {}, nullptr));
  const auto t0 = std::chrono::steady_clock::now();
  reactor.stop();
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
  TEST_ASSERT_TRUE(!reactor.is_running());
  TEST_ASSERT_TRUE(elapsed_ms < 500);

  /* 5. Symmetric restartability after stop(). */
  TEST_ASSERT_TRUE(reactor.start("test_reactor_restarted"));
  post_hits.store(0);
  TEST_ASSERT_TRUE(reactor.post(
      [](void *ctx) {
        static_cast<std::atomic<int> *>(ctx)->fetch_add(1);
      },
      &post_hits));
  TEST_ASSERT_TRUE(wait_atomic_at_least(post_hits, 1));
  reactor.stop();
  return 0;
}

int test_plugin_directory_watcher_shared_reactor_debounce() {
  onion::lifecycle::KqueueReactor shared_reactor;
  TEST_ASSERT_TRUE(shared_reactor.start("shared_housekeep"));

  char dir_path[128]{};
  std::snprintf(dir_path, sizeof(dir_path), "/tmp/oh_plug_watch_%d",
                static_cast<int>(getpid()));
  (void)rmdir(dir_path);

  std::atomic<int> reconcile_calls{0};
  onion::daemon::PluginDirectoryWatcher watcher(
      dir_path,
      [](void *ctx) {
        static_cast<std::atomic<int> *>(ctx)->fetch_add(1);
      },
      &reconcile_calls, &shared_reactor, 1u, 10u, 11u);
  TEST_ASSERT_TRUE(watcher.start());
  TEST_ASSERT_TRUE(watcher.running());

  /* Burst 3 file writes within <20ms -> 150ms EVFILT_TIMER coalesces them. */
  for (int i = 0; i < 3; ++i) {
    const std::string p =
        std::string(dir_path) + "/p" + std::to_string(i) + ".elf";
    const int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    TEST_ASSERT_TRUE(fd >= 0);
    close(fd);
  }
  TEST_ASSERT_TRUE(wait_atomic_at_least(reconcile_calls, 1, 1500));
  TEST_ASSERT_EQ_INT(1, reconcile_calls.load());

  watcher.stop();
  TEST_ASSERT_TRUE(!watcher.running());
  /* Shared reactor must remain alive after watcher detaches. */
  TEST_ASSERT_TRUE(shared_reactor.is_running());
  shared_reactor.stop();

  for (int i = 0; i < 3; ++i) {
    const std::string p =
        std::string(dir_path) + "/p" + std::to_string(i) + ".elf";
    (void)unlink(p.c_str());
  }
  (void)rmdir(dir_path);
  return 0;
}

} // namespace

extern "C" int test_app_lifecycle_suite(void) {
  int failures = 0;
  failures += onion_test_run("app_lifecycle.fake_runtime_handshake",
                             test_fake_runtime_startup_handshake);
  failures += onion_test_run("app_lifecycle.fake_runtime_timeout_cleanup",
                             test_fake_runtime_timeout_cannot_be_revived);
  failures += onion_test_run("app_lifecycle.runtime_startup_gate",
                             test_runtime_startup_gate_ready_failed_and_timeout);
  failures += onion_test_run("app_lifecycle.fake_syscore_owner_exit",
                             test_fake_syscore_listener_stops_on_owner_exit_only);
  failures += onion_test_run("app_lifecycle.serial_priority",
                             test_dispatches_fifo_by_priority);
  failures += onion_test_run("app_lifecycle.failure_stops_chain",
                             test_stops_lower_priority_subscribers_after_failure);
  failures += onion_test_run("kqueue_reactor.timers_read_vnode_and_stop",
                             test_kqueue_reactor_timers_read_vnode_and_fast_stop);
  failures += onion_test_run("plugin_watcher.shared_reactor_debounce",
                             test_plugin_directory_watcher_shared_reactor_debounce);
  return failures;
}
