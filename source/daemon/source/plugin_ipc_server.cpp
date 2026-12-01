#include "plugin_ipc_server.hpp"
#include "plugin_host_services.hpp"
#include "plugin_ui_bridge_server.hpp"

#include <onion/ipc_server.hpp>
#include <onion/log.h>
#include <onion/system_tmp.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace onion::daemon::plugin_ipc {
namespace {

constexpr size_t kMaxClients = 32;
constexpr uintptr_t kRelistenTimerIdent = 1u;
constexpr intptr_t kRelistenRetryMs = 250;

struct ActiveSessionEntry {
  int socket = -1;
  plugin_session::ConnectionSession *session = nullptr;
};

std::mutex g_lifecycle_mutex;
std::atomic_bool g_running{false};
std::atomic_bool g_restart_requested{false};
bool g_started = false;
pthread_t g_server_thread{};
std::atomic<int> g_listener{-1};
std::mutex g_wake_mutex;
int g_wake_write = -1;

std::mutex g_active_sessions_mutex;
std::vector<ActiveSessionEntry> g_active_sessions;
plugin_ui::Registry g_registry;
plugin_ui::ProtocolBroker g_ui_broker(g_registry);
plugin_session::SessionDirectory g_sessions;

bool set_fd_cloexec(int fd) noexcept {
  const int fdfl = fcntl(fd, F_GETFD, 0);
  return fdfl >= 0 && fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) == 0;
}

bool set_fd_nonblocking(int fd, bool nb) noexcept {
  const int fl = fcntl(fd, F_GETFL, 0);
  if (fl < 0)
    return false;
  return fcntl(fd, F_SETFL, nb ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) == 0;
}

void configure_plugin_client_socket(int fd) noexcept {
  (void)set_fd_cloexec(fd);
  (void)set_fd_nonblocking(fd, false);
#ifdef SO_NOSIGPIPE
  const int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  struct timeval snd_tv {};
  snd_tv.tv_sec = 2;
  snd_tv.tv_usec = 0;
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
}

void wake_server() noexcept {
  std::lock_guard<std::mutex> lock(g_wake_mutex);
  if (g_wake_write >= 0) {
    const uint8_t b = 1;
    const ssize_t ignored = write(g_wake_write, &b, sizeof(b));
    (void)ignored;
  }
}

void drain_pipe(int fd) noexcept {
  uint8_t buf[64];
  while (read(fd, buf, sizeof(buf)) > 0) {
  }
}

class ActiveSessionGuard final {
public:
  ActiveSessionGuard(int socket,
                     plugin_session::ConnectionSession *session) noexcept
      : socket_(socket), session_(session) {
    std::lock_guard<std::mutex> lock(g_active_sessions_mutex);
    g_active_sessions.push_back({socket_, session_});
  }

  ~ActiveSessionGuard() {
    std::lock_guard<std::mutex> lock(g_active_sessions_mutex);
    const auto it = std::remove_if(
        g_active_sessions.begin(), g_active_sessions.end(),
        [this](const ActiveSessionEntry &entry) {
          return entry.socket == socket_ && entry.session == session_;
        });
    g_active_sessions.erase(it, g_active_sessions.end());
  }

  ActiveSessionGuard(const ActiveSessionGuard &) = delete;
  ActiveSessionGuard &operator=(const ActiveSessionGuard &) = delete;

private:
  int socket_;
  plugin_session::ConnectionSession *session_;
};

void shutdown_active_session_sockets() {
  std::lock_guard<std::mutex> lock(g_active_sessions_mutex);
  for (const ActiveSessionEntry &entry : g_active_sessions) {
    if (entry.socket >= 0) {
      (void)shutdown(entry.socket, SHUT_RDWR);
    }
  }
}

struct MultiplexedPluginClient {
  int socket = -1;
  unsigned number = 0;
  plugin_session::ConnectionProtocol protocol;
  ActiveSessionGuard guard;
  uint8_t header_buf[wire::kHeaderSize]{};
  size_t header_got = 0;
  wire::FrameHeader req_header{};
  bool header_decoded = false;
  std::vector<uint8_t> payload;
  size_t payload_got = 0;

  MultiplexedPluginClient(int fd, unsigned num)
      : socket(fd), number(num),
        protocol(g_sessions, g_ui_broker, &plugin_ui_bridge::event_source(),
                 &plugin_host::host_services()),
        guard(fd, &protocol.session()) {}
};

void *server_thread(void *) {
  const int kq = kqueue();
  if (kq < 0) {
    LOG_ERROR("[plugin-ipc] kqueue failed: %s", strerror(errno));
    return nullptr;
  }
  (void)set_fd_cloexec(kq);

  int wake_pipe[2] = {-1, -1};
  if (pipe(wake_pipe) != 0 || !set_fd_cloexec(wake_pipe[0]) ||
      !set_fd_cloexec(wake_pipe[1]) || !set_fd_nonblocking(wake_pipe[0], true) ||
      !set_fd_nonblocking(wake_pipe[1], true)) {
    if (wake_pipe[0] >= 0)
      close(wake_pipe[0]);
    if (wake_pipe[1] >= 0)
      close(wake_pipe[1]);
    close(kq);
    return nullptr;
  }

  struct kevent wake_ev {};
  EV_SET(&wake_ev, static_cast<uintptr_t>(wake_pipe[0]), EVFILT_READ,
         EV_ADD | EV_ENABLE, 0, 0, nullptr);
  if (kevent(kq, &wake_ev, 1, nullptr, 0, nullptr) != 0) {
    close(wake_pipe[0]);
    close(wake_pipe[1]);
    close(kq);
    return nullptr;
  }

  {
    std::lock_guard<std::mutex> lock(g_wake_mutex);
    g_wake_write = wake_pipe[1];
  }

  int listener_fd = -1;
  bool relisten_armed = false;
  unsigned next_client_num = 0;
  std::unordered_map<int, std::unique_ptr<MultiplexedPluginClient>> clients;

  auto arm_relisten = [&]() {
    if (relisten_armed)
      return;
    struct kevent tev {};
    EV_SET(&tev, kRelistenTimerIdent, EVFILT_TIMER,
           EV_ADD | EV_ENABLE | EV_ONESHOT, 0, kRelistenRetryMs, nullptr);
    if (kevent(kq, &tev, 1, nullptr, 0, nullptr) == 0) {
      relisten_armed = true;
    }
  };

  auto close_listener = [&]() {
    if (listener_fd < 0)
      return;
    const int old_fd = listener_fd;
    listener_fd = -1;
    int expected = old_fd;
    if (g_listener.compare_exchange_strong(expected, -1)) {
      (void)shutdown(old_fd, SHUT_RDWR);
      ipc_network_close(old_fd);
    }
  };

  auto close_client = [&](int fd) {
    const auto it = clients.find(fd);
    if (it == clients.end())
      return;
    const unsigned num = it->second->number;
    clients.erase(it);
    struct kevent dev {};
    EV_SET(&dev, static_cast<uintptr_t>(fd), EVFILT_READ, EV_DELETE, 0, 0,
           nullptr);
    (void)kevent(kq, &dev, 1, nullptr, 0, nullptr);
    (void)shutdown(fd, SHUT_RDWR);
    ipc_network_close(fd);
    LOG_DEBUG("[plugin-ipc][client %u] disconnected", num);
  };

  auto close_all_clients = [&]() {
    std::vector<int> fds;
    fds.reserve(clients.size());
    for (const auto &[fd, ptr] : clients) {
      (void)ptr;
      fds.push_back(fd);
    }
    for (int fd : fds) {
      close_client(fd);
    }
  };

  auto try_bind = [&]() {
    if (listener_fd >= 0 || !g_running.load(std::memory_order_acquire))
      return;
    const int s = ipc_network_listen(ONION_SYSTEM_TMP_PLUGIN_SOCKET);
    if (s < 0) {
      LOG_ERROR("[plugin-ipc] listen failed: %s", strerror(errno));
      arm_relisten();
      return;
    }
    (void)set_fd_nonblocking(s, true);
    struct kevent lev {};
    EV_SET(&lev, static_cast<uintptr_t>(s), EVFILT_READ, EV_ADD | EV_ENABLE, 0,
           0, nullptr);
    if (kevent(kq, &lev, 1, nullptr, 0, nullptr) != 0) {
      ipc_network_close(s);
      arm_relisten();
      return;
    }
    listener_fd = s;
    g_listener.store(s, std::memory_order_release);
    LOG_INFO("[plugin-ipc] listening on %s", ONION_SYSTEM_TMP_PLUGIN_SOCKET);
  };

  auto pump_client = [&](int fd) {
    const auto it = clients.find(fd);
    if (it == clients.end())
      return;
    MultiplexedPluginClient &c = *it->second;

    while (true) {
      if (c.header_got < wire::kHeaderSize) {
        const ssize_t n =
            recv(fd, c.header_buf + c.header_got,
                 wire::kHeaderSize - c.header_got, MSG_DONTWAIT);
        if (n < 0) {
          if (errno == EINTR)
            continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK)
            return;
          close_client(fd);
          return;
        }
        if (n == 0) {
          close_client(fd);
          return;
        }
        c.header_got += static_cast<size_t>(n);
        if (c.header_got < wire::kHeaderSize)
          continue;
      }

      if (!c.header_decoded) {
        if (!wire::decode_header(c.header_buf, wire::Channel::PluginSession,
                                 plugin_session::kMaxPayloadSize,
                                 c.req_header) ||
            c.req_header.command > 0xFFFFu) {
          close_client(fd);
          return;
        }
        c.header_decoded = true;
        c.payload.assign(c.req_header.payload_size, 0u);
        c.payload_got = 0;
      }

      if (c.payload_got < c.req_header.payload_size) {
        const ssize_t n = recv(fd, c.payload.data() + c.payload_got,
                               c.req_header.payload_size - c.payload_got,
                               MSG_DONTWAIT);
        if (n < 0) {
          if (errno == EINTR)
            continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK)
            return;
          close_client(fd);
          return;
        }
        if (n == 0) {
          close_client(fd);
          return;
        }
        c.payload_got += static_cast<size_t>(n);
        if (c.payload_got < c.req_header.payload_size)
          continue;
      }

      plugin_session::Frame request{
          static_cast<uint16_t>(c.req_header.command), c.req_header.request_id,
          c.req_header.status, std::move(c.payload)};
      c.header_got = 0;
      c.header_decoded = false;
      c.payload.clear();
      c.payload_got = 0;

      const plugin_session::FrameResult result = c.protocol.handle(request);
      wire::FrameHeader resp_header{};
      resp_header.channel = wire::Channel::PluginSession;
      resp_header.command = result.response.command;
      resp_header.request_id = result.response.request_id;
      resp_header.status = result.response.status;
      resp_header.payload_size =
          static_cast<uint32_t>(result.response.payload.size());
      if (!ipc_send_frame(fd, resp_header, result.response.payload,
                          plugin_session::kMaxPayloadSize) ||
          result.close_connection) {
        close_client(fd);
        return;
      }
    }
  };

  try_bind();

  struct kevent events[32]{};
  while (g_running.load(std::memory_order_acquire)) {
    const int count = kevent(
        kq, nullptr, 0, events,
        static_cast<int>(sizeof(events) / sizeof(events[0])), nullptr);
    if (count < 0) {
      if (errno == EINTR)
        continue;
      break;
    }

    for (int i = 0; i < count && g_running.load(std::memory_order_acquire);
         ++i) {
      const struct kevent &ev = events[i];
      if (ev.filter == EVFILT_TIMER && ev.ident == kRelistenTimerIdent) {
        relisten_armed = false;
        try_bind();
        continue;
      }
      if (ev.filter != EVFILT_READ)
        continue;

      const int fd = static_cast<int>(ev.ident);
      if (fd == wake_pipe[0]) {
        drain_pipe(wake_pipe[0]);
        if (g_restart_requested.exchange(false, std::memory_order_acq_rel) &&
            g_running.load(std::memory_order_acquire)) {
          close_listener();
          close_all_clients();
          try_bind();
        }
        continue;
      }

      if (fd == listener_fd) {
        if (ev.flags & (EV_EOF | EV_ERROR)) {
          close_listener();
          if (g_running.load(std::memory_order_acquire))
            arm_relisten();
          continue;
        }
        while (listener_fd >= 0 && g_running.load(std::memory_order_acquire)) {
          const int cfd = accept(listener_fd, nullptr, nullptr);
          if (cfd < 0) {
            if (errno == EINTR)
              continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
              break;
            close_listener();
            arm_relisten();
            break;
          }
          if (clients.size() >= kMaxClients) {
            LOG_WARN("[plugin-ipc] connection limit reached");
            ipc_network_close(cfd);
            continue;
          }
          configure_plugin_client_socket(cfd);
          const unsigned num = next_client_num++;
          auto session_ptr = std::unique_ptr<MultiplexedPluginClient>(
              new (std::nothrow) MultiplexedPluginClient(cfd, num));
          if (!session_ptr) {
            ipc_network_close(cfd);
            continue;
          }
          struct kevent cev {};
          EV_SET(&cev, static_cast<uintptr_t>(cfd), EVFILT_READ,
                 EV_ADD | EV_ENABLE, 0, 0, nullptr);
          if (kevent(kq, &cev, 1, nullptr, 0, nullptr) != 0) {
            ipc_network_close(cfd);
            continue;
          }
          clients.emplace(cfd, std::move(session_ptr));
          LOG_DEBUG("[plugin-ipc][client %u] connected fd=%d", num, cfd);
        }
        continue;
      }

      pump_client(fd);
    }

    if (listener_fd >= 0 &&
        g_listener.load(std::memory_order_acquire) < 0 &&
        g_running.load(std::memory_order_acquire)) {
      listener_fd = -1;
      close_all_clients();
      try_bind();
    }
  }

  close_listener();
  close_all_clients();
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

void serve_connection(int socket, plugin_session::SessionDirectory &directory,
                      plugin_ui::ProtocolBroker &ui_broker,
                      plugin_session::EventSource *events,
                      plugin_session::HostServices *host) {
  plugin_session::ConnectionProtocol protocol(directory, ui_broker, events,
                                              host);
  ActiveSessionGuard active_guard(socket, &protocol.session());
  while (true) {
    wire::FrameHeader req_header{};
    std::vector<uint8_t> req_payload;
    if (!ipc_recv_frame(socket, wire::Channel::PluginSession,
                        plugin_session::kMaxPayloadSize, req_header,
                        req_payload)) {
      break;
    }
    if (req_header.command > 0xFFFFu) {
      break;
    }

    plugin_session::Frame request{static_cast<uint16_t>(req_header.command),
                                  req_header.request_id, req_header.status,
                                  std::move(req_payload)};
    const plugin_session::FrameResult result = protocol.handle(request);

    wire::FrameHeader resp_header{};
    resp_header.channel = wire::Channel::PluginSession;
    resp_header.command = result.response.command;
    resp_header.request_id = result.response.request_id;
    resp_header.status = result.response.status;
    resp_header.payload_size =
        static_cast<uint32_t>(result.response.payload.size());
    if (!ipc_send_frame(socket, resp_header, result.response.payload,
                        plugin_session::kMaxPayloadSize)) {
      break;
    }
    if (result.close_connection)
      break;
  }
}

bool start() {
  std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
  if (g_started)
    return true;
  if (!plugin_ui_bridge::start(g_ui_broker, g_registry)) {
    return false;
  }
  g_restart_requested.store(false, std::memory_order_release);
  g_running.store(true, std::memory_order_release);
  if (pthread_create(&g_server_thread, nullptr, server_thread, nullptr) != 0) {
    g_running.store(false, std::memory_order_release);
    plugin_ui_bridge::stop();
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
  plugin_ui_bridge::stop();
  ipc_release_listen_fd(&g_listener);
  shutdown_active_session_sockets();
  wake_server();
  if (!pthread_equal(pthread_self(), g_server_thread)) {
    (void)pthread_join(g_server_thread, nullptr);
  }
  unlink(ONION_SYSTEM_TMP_PLUGIN_SOCKET);
  g_started = false;
}

void restart() {
  if (!g_running.load(std::memory_order_acquire))
    return;
  plugin_ui_bridge::restart();
  ipc_release_listen_fd(&g_listener);
  shutdown_active_session_sockets();
  g_restart_requested.store(true, std::memory_order_release);
  wake_server();
}

bool is_listening() {
  return g_listener.load(std::memory_order_acquire) >= 0 &&
         plugin_ui_bridge::is_listening();
}

size_t disconnect_owner(std::string_view owner) {
  if (owner.empty())
    return 0;
  size_t disconnected = 0;
  std::lock_guard<std::mutex> lock(g_active_sessions_mutex);
  for (const ActiveSessionEntry &entry : g_active_sessions) {
    if (entry.session && entry.session->owner() == owner) {
      entry.session->disconnect();
      if (entry.socket >= 0)
        (void)shutdown(entry.socket, SHUT_RDWR);
      ++disconnected;
    }
  }
  return disconnected;
}

} // namespace onion::daemon::plugin_ipc
