#include "plugin_ui_bridge_server.hpp"

#include <onion/ipc_server.hpp>
#include <onion/log.h>
#include <onion/plugin_ui_bridge.hpp>
#include <onion/system_tmp.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <pthread.h>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace onion::daemon::plugin_ui_bridge {
namespace {

constexpr size_t kMaxQueuedEventsPerOwner = 64;

class EventQueue final : public plugin_session::EventSource {
public:
  void push(const plugin_ui::ActionEvent &event) {
    std::vector<uint8_t> encoded;
    if (!plugin_bridge::encode_ui_event(event, encoded)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto &queue = by_owner_[event.owner];
    if (queue.size() >= kMaxQueuedEventsPerOwner) queue.pop_front();
    queue.push_back(std::move(encoded));
  }

  plugin_ui::WireResponse poll(std::string_view owner) override {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = by_owner_.find(std::string(owner));
    if (found == by_owner_.end() || found->second.empty())
      return {plugin_ui::Status::NotFound, {}};
    std::vector<uint8_t> event = std::move(found->second.front());
    found->second.pop_front();
    if (found->second.empty()) by_owner_.erase(found);
    return {plugin_ui::Status::Ok, std::move(event)};
  }

  void disconnect(std::string_view owner) override {
    std::lock_guard<std::mutex> lock(mutex_);
    by_owner_.erase(std::string(owner));
  }

private:
  std::mutex mutex_;
  std::map<std::string, std::deque<std::vector<uint8_t>>> by_owner_;
};

std::mutex g_lifecycle_mutex;
std::atomic_bool g_running{false};
std::atomic_bool g_restart_requested{false};
bool g_started = false;
pthread_t g_server_thread{};
std::mutex g_wake_mutex;
int g_wake_write = -1;
std::atomic<int> g_listener{-1};
std::mutex g_listen_wait_mutex;
std::condition_variable g_listen_cv;
std::atomic_bool g_server_exited{true};

void notify_listen_wait() noexcept {
  std::lock_guard<std::mutex> lock(g_listen_wait_mutex);
  g_listen_cv.notify_all();
}
std::atomic<int> g_client{-1};
std::mutex g_publish_mutex;
std::mutex g_send_mutex;
std::mutex g_client_lifecycle_mutex;
std::mutex g_snapshot_mutex;
std::vector<uint8_t> g_snapshot;
uint64_t g_snapshot_generation = 0;
plugin_ui::ProtocolBroker *g_broker = nullptr;
EventQueue g_events;

bool send_message_locked(int socket, plugin_bridge::MessageType type,
                         std::span<const uint8_t> payload) {
  if (socket < 0 || payload.size() > plugin_bridge::kMaxPayloadSize) return false;
  uint8_t header_bytes[plugin_bridge::kFrameHeaderSize];
  if (!plugin_bridge::encode_frame_header(
          {type, static_cast<uint32_t>(payload.size())}, header_bytes))
    return false;
  return ipc_network_send_full(socket, header_bytes, sizeof(header_bytes)) ==
             static_cast<int>(sizeof(header_bytes)) &&
         (payload.empty() ||
          ipc_network_send_full(socket, payload.data(),
                                static_cast<int32_t>(payload.size())) ==
              static_cast<int>(payload.size()));
}

void publish_snapshot(const plugin_ui::RegistrySnapshot &snapshot, void *) {
  std::vector<uint8_t> encoded;
  std::string error;
  if (!plugin_bridge::encode_snapshot(snapshot, encoded, &error)) {
    LOG_ERROR("[plugin-bridge] snapshot encode failed: %s", error.c_str());
    return;
  }
  std::lock_guard<std::mutex> publish_lock(g_publish_mutex);
  {
    std::lock_guard<std::mutex> lock(g_snapshot_mutex);
    if (snapshot.generation < g_snapshot_generation) return;
    g_snapshot = encoded;
    g_snapshot_generation = snapshot.generation;
  }
  /* Hold g_send_mutex across reading g_client, sending, and error shutdown so
   * close_client() cannot close and allow OS FD reuse mid-publish. */
  std::lock_guard<std::mutex> send_lock(g_send_mutex);
  const int client = g_client.load(std::memory_order_acquire);
  if (client >= 0 &&
      !send_message_locked(client, plugin_bridge::MessageType::Snapshot,
                           encoded))
    (void)shutdown(client, SHUT_RDWR);
}

bool attach_client(int client) {
  /* Bound blocking snapshot writes so a stalled/suspended ShellUI cannot pin
   * g_send_mutex or g_publish_mutex indefinitely. */
  struct timeval snd_tv {};
  snd_tv.tv_sec = 0;
  snd_tv.tv_usec = 500 * 1000;
  (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));

  std::lock_guard<std::mutex> publish_lock(g_publish_mutex);
  std::vector<uint8_t> snapshot;
  {
    std::lock_guard<std::mutex> lock(g_snapshot_mutex);
    snapshot = g_snapshot;
  }
  std::lock_guard<std::mutex> send_lock(g_send_mutex);
  if (!send_message_locked(client, plugin_bridge::MessageType::Snapshot,
                           snapshot))
    return false;
  std::lock_guard<std::mutex> life_lock(g_client_lifecycle_mutex);
  g_client.store(client, std::memory_order_release);
  return true;
}

void handle_action(std::span<const uint8_t> payload) {
  plugin_bridge::ActionRequest action;
  if (!plugin_bridge::decode_action(payload, action) || !g_broker) {
    LOG_WARN("[plugin-bridge] rejected malformed ShellUI action");
    return;
  }
  plugin_ui::ActionEvent event;
  const plugin_ui::Status status = g_broker->dispatch_action(
      action.handle, action.node_id, action.value, event);
  if (status != plugin_ui::Status::Ok) {
    LOG_WARN("[plugin-bridge] action rejected handle=%llu node=%s status=%d",
             static_cast<unsigned long long>(action.handle),
             action.node_id.c_str(), static_cast<int>(status));
    return;
  }
  g_events.push(event);
}

void serve_client(int client) {
  while (g_running.load(std::memory_order_acquire)) {
    uint8_t header_bytes[plugin_bridge::kFrameHeaderSize];
    if (ipc_network_recv_full(client, header_bytes, sizeof(header_bytes)) !=
        static_cast<int>(sizeof(header_bytes)))
      break;
    plugin_bridge::FrameHeader header;
    if (!plugin_bridge::decode_frame_header(header_bytes, header) ||
        header.type != plugin_bridge::MessageType::Action)
      break;
    std::vector<uint8_t> payload(header.payload_size);
    if (!payload.empty() &&
        ipc_network_recv_full(client, payload.data(),
                              static_cast<int32_t>(payload.size())) !=
            static_cast<int>(payload.size()))
      break;
    handle_action(payload);
  }
}

void shutdown_client() {
  /* Shutdown under g_client_lifecycle_mutex (never held across blocking send/recv)
   * so restart()/stop() can immediately wake a stalled send() or recv(), while
   * close_client() still serializes close() against both lifecycle and send locks. */
  std::lock_guard<std::mutex> life_lock(g_client_lifecycle_mutex);
  const int client = g_client.load(std::memory_order_acquire);
  if (client >= 0) (void)shutdown(client, SHUT_RDWR);
}

void close_client(int expected) {
  shutdown_client();
  std::lock_guard<std::mutex> send_lock(g_send_mutex);
  std::lock_guard<std::mutex> life_lock(g_client_lifecycle_mutex);
  if (g_client.compare_exchange_strong(expected, -1)) {
    (void)shutdown(expected, SHUT_RDWR);
    ipc_network_close(expected);
  }
}

bool set_bridge_fd_nonblocking_cloexec(int fd) noexcept {
  const int fl = fcntl(fd, F_GETFL, 0);
  const int fdfl = fcntl(fd, F_GETFD, 0);
  return fl >= 0 && fdfl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0 &&
         fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) == 0;
}

void wake_bridge_server() noexcept {
  std::lock_guard<std::mutex> lock(g_wake_mutex);
  if (g_wake_write >= 0) {
    const uint8_t b = 1;
    const ssize_t ignored = write(g_wake_write, &b, sizeof(b));
    (void)ignored;
  }
}

void *server_thread(void *) {
  struct ServerExit {
    ~ServerExit() {
      g_server_exited.store(true, std::memory_order_release);
      notify_listen_wait();
    }
  } server_exit;

  constexpr uintptr_t kRetryTimerIdent = 1u;
  constexpr intptr_t kRetryMs = 250;

  const int kq = kqueue();
  if (kq < 0)
    return nullptr;
  int wake_pipe[2] = {-1, -1};
  if (pipe(wake_pipe) != 0 || !set_bridge_fd_nonblocking_cloexec(wake_pipe[0]) ||
      !set_bridge_fd_nonblocking_cloexec(wake_pipe[1])) {
    if (wake_pipe[0] >= 0)
      close(wake_pipe[0]);
    if (wake_pipe[1] >= 0)
      close(wake_pipe[1]);
    close(kq);
    return nullptr;
  }
  struct kevent wev {};
  EV_SET(&wev, static_cast<uintptr_t>(wake_pipe[0]), EVFILT_READ,
         EV_ADD | EV_ENABLE, 0, 0, nullptr);
  if (kevent(kq, &wev, 1, nullptr, 0, nullptr) != 0) {
    close(wake_pipe[0]);
    close(wake_pipe[1]);
    close(kq);
    return nullptr;
  }
  {
    std::lock_guard<std::mutex> lock(g_wake_mutex);
    g_wake_write = wake_pipe[1];
  }

  int listener = -1;
  bool retry_armed = false;

  auto close_listener_local = [&]() {
    if (listener < 0)
      return;
    const int old_fd = listener;
    listener = -1;
    int expected = old_fd;
    if (g_listener.compare_exchange_strong(expected, -1)) {
      (void)shutdown(old_fd, SHUT_RDWR);
      ipc_network_close(old_fd);
    }
  };

  auto arm_retry = [&]() {
    if (retry_armed)
      return;
    struct kevent tev {};
    EV_SET(&tev, kRetryTimerIdent, EVFILT_TIMER,
           EV_ADD | EV_ENABLE | EV_ONESHOT, 0, kRetryMs, nullptr);
    if (kevent(kq, &tev, 1, nullptr, 0, nullptr) == 0)
      retry_armed = true;
  };

  auto try_bind = [&]() {
    if (listener >= 0 || !g_running.load(std::memory_order_acquire))
      return;
    const int s = ipc_network_listen(ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);
    if (s < 0) {
      LOG_ERROR("[plugin-bridge] listen failed: %s", std::strerror(errno));
      arm_retry();
      return;
    }
    (void)set_bridge_fd_nonblocking_cloexec(s);
    struct kevent lev {};
    EV_SET(&lev, static_cast<uintptr_t>(s), EVFILT_READ, EV_ADD | EV_ENABLE, 0,
           0, nullptr);
    if (kevent(kq, &lev, 1, nullptr, 0, nullptr) != 0) {
      ipc_network_close(s);
      arm_retry();
      return;
    }
    listener = s;
    g_listener.store(s, std::memory_order_release);
    notify_listen_wait();
    LOG_INFO("[plugin-bridge] listening on %s",
             ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);
  };

  try_bind();

  struct kevent events[8]{};
  while (g_running.load(std::memory_order_acquire)) {
    const int n = kevent(kq, nullptr, 0, events, 8, nullptr);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    for (int i = 0; i < n && g_running.load(std::memory_order_acquire); ++i) {
      const struct kevent &ev = events[i];
      if (ev.filter == EVFILT_TIMER && ev.ident == kRetryTimerIdent) {
        retry_armed = false;
        try_bind();
        continue;
      }
      if (ev.filter != EVFILT_READ)
        continue;
      const int fd = static_cast<int>(ev.ident);
      if (fd == wake_pipe[0]) {
        uint8_t scratch[32];
        while (read(wake_pipe[0], scratch, sizeof(scratch)) > 0) {
        }
        if (g_restart_requested.exchange(false, std::memory_order_acq_rel) &&
            g_running.load(std::memory_order_acquire)) {
          close_listener_local();
          try_bind();
        }
        continue;
      }
      if (fd == listener) {
        if (ev.flags & (EV_EOF | EV_ERROR)) {
          close_listener_local();
          if (g_running.load(std::memory_order_acquire))
            arm_retry();
          continue;
        }
        const int client = accept(listener, nullptr, nullptr);
        if (client < 0)
          continue;
        /* Clear inherited O_NONBLOCK for framed ShellUI stream. */
        const int fl = fcntl(client, F_GETFL, 0);
        if (fl >= 0)
          (void)fcntl(client, F_SETFL, fl & ~O_NONBLOCK);
        if (!attach_client(client)) {
          ipc_network_close(client);
          continue;
        }
        LOG_INFO("[plugin-bridge] ShellUI connected");
        serve_client(client);
        close_client(client);
        LOG_INFO("[plugin-bridge] ShellUI disconnected");
      }
    }

    if (listener >= 0 && g_listener.load(std::memory_order_acquire) < 0 &&
        g_running.load(std::memory_order_acquire)) {
      listener = -1;
      try_bind();
    }
  }

  close_listener_local();
  {
    std::lock_guard<std::mutex> lock(g_wake_mutex);
    g_wake_write = -1;
  }
  close(wake_pipe[0]);
  close(wake_pipe[1]);
  close(kq);
  return nullptr;
}

} // namespace

bool start(plugin_ui::ProtocolBroker &broker, plugin_ui::Registry &registry) {
  std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
  if (g_started)
    return true;
  {
    std::lock_guard<std::mutex> publish_lock(g_publish_mutex);
    std::lock_guard<std::mutex> snap_lock(g_snapshot_mutex);
    g_snapshot.clear();
    g_snapshot_generation = 0;
  }
  g_broker = &broker;
  broker.set_snapshot_sink(publish_snapshot, nullptr);
  publish_snapshot(registry.snapshot(), nullptr);
  g_restart_requested.store(false, std::memory_order_release);
  g_running.store(true, std::memory_order_release);
  g_server_exited.store(false, std::memory_order_release);
  if (pthread_create(&g_server_thread, nullptr, server_thread, nullptr) != 0) {
    g_running.store(false, std::memory_order_release);
    g_server_exited.store(true, std::memory_order_release);
    broker.set_snapshot_sink(nullptr, nullptr);
    return false;
  }
  /*
   * The ShellUI client sleeps a full second after a refused connect. Do not
   * return until this process is accepting, or the server thread has exited.
   * A still-retrying thread keeps the old "started, bind later" behavior.
   */
  {
    std::unique_lock<std::mutex> wait_lock(g_listen_wait_mutex);
    (void)g_listen_cv.wait_for(wait_lock, std::chrono::seconds(2), [] {
      return g_listener.load(std::memory_order_acquire) >= 0 ||
             g_server_exited.load(std::memory_order_acquire);
    });
  }
  if (g_listener.load(std::memory_order_acquire) < 0 &&
      g_server_exited.load(std::memory_order_acquire)) {
    g_running.store(false, std::memory_order_release);
    (void)pthread_join(g_server_thread, nullptr);
    broker.set_snapshot_sink(nullptr, nullptr);
    return false;
  }
  g_started = true;
  return true;
}

void stop() {
  std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
  if (!g_started)
    return;
  g_running.store(false, std::memory_order_release);
  if (g_broker)
    g_broker->set_snapshot_sink(nullptr, nullptr);
  ipc_release_listen_fd(&g_listener);
  shutdown_client();
  wake_bridge_server();
  if (!pthread_equal(pthread_self(), g_server_thread)) {
    (void)pthread_join(g_server_thread, nullptr);
  }
  unlink(ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);
  g_started = false;
}

void restart() {
  if (!g_running.load(std::memory_order_acquire))
    return;
  ipc_release_listen_fd(&g_listener);
  shutdown_client();
  g_restart_requested.store(true, std::memory_order_release);
  wake_bridge_server();
}

void serve_connected_client(int client, plugin_ui::ProtocolBroker &broker,
                            plugin_ui::Registry &registry) {
  {
    std::lock_guard<std::mutex> publish_lock(g_publish_mutex);
    std::lock_guard<std::mutex> snap_lock(g_snapshot_mutex);
    g_snapshot.clear();
    g_snapshot_generation = 0;
  }
  g_broker = &broker;
  broker.set_snapshot_sink(publish_snapshot, nullptr);
  publish_snapshot(registry.snapshot(), nullptr);
  g_running.store(true, std::memory_order_release);
  if (!attach_client(client)) {
    ipc_network_close(client);
  } else {
    serve_client(client);
    close_client(client);
  }
  g_running.store(false, std::memory_order_release);
  broker.set_snapshot_sink(nullptr, nullptr);
  g_broker = nullptr;
}

bool is_listening() {
  return g_listener.load(std::memory_order_acquire) >= 0;
}

bool is_client_connected() {
  return g_client.load(std::memory_order_acquire) >= 0;
}

bool install_pkg(const std::string &system_pkg_path) {
  if (system_pkg_path.empty())
    return false;
  std::lock_guard<std::mutex> send_lock(g_send_mutex);
  const int client = g_client.load(std::memory_order_acquire);
  if (client < 0)
    return false;
  std::vector<uint8_t> payload(system_pkg_path.begin(), system_pkg_path.end());
  if (!send_message_locked(client, plugin_bridge::MessageType::InstallPkg,
                           payload)) {
    (void)shutdown(client, SHUT_RDWR);
    return false;
  }
  return true;
}

plugin_session::EventSource &event_source() { return g_events; }

} // namespace onion::daemon::plugin_ui_bridge
