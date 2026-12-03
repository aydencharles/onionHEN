/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * Crit Unix IPC server lifecycle (joinable IpcServer) + kqueue EVFILT_READ LAN
 * control TCP :9048 listener + stack shutdown wakeup latch.
 */

#include "daemon_housekeeping.hpp"
#include "daemon_ops.hpp"

#include <msg.hpp>
#include <onion/ipc_server.hpp>
#include <onion/platform.h>

#include <arpa/inet.h>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#if defined(__APPLE__)
#define MSG_NOSIGNAL 0
#else
#define MSG_NOSIGNAL 0x20000
#endif
#endif

std::atomic_bool is_handler_enabled{true};
std::atomic_bool g_stack_shutting_down{false};

namespace {

void handle_ipc_adapt(onion::IpcClientArgs *client, std::string &msg,
                      DaemonCommands cmd) {
  handle_ipc(client, msg, cmd);
}

onion::IpcServer g_crit_ipc_server(CRIT_IPC_SOC, handle_ipc_adapt,
                                   BREW_RETURN_VALUE, "crit",
                                   /*worker_threads=*/4);

std::mutex g_shutdown_mutex;
std::condition_variable g_shutdown_cv;
bool g_shutdown_requested = false;

constexpr uint32_t kControlTcpRetryMs = 500;
constexpr int kControlTcpRecvTimeoutMs = 500;

struct ControlTcpState {
  onion::lifecycle::KqueueReactor *reactor = nullptr;
  std::atomic<int> listen_fd{-1};
};

ControlTcpState g_ctrl_tcp;

void set_nonblocking_cloexec(int fd) noexcept {
  const int fl = fcntl(fd, F_GETFL, 0);
  const int fdfl = fcntl(fd, F_GETFD, 0);
  if (fl >= 0)
    (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  if (fdfl >= 0)
    (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
}

bool read_exact_bounded(int fd, void *buf, size_t len, int timeout_ms) {
  auto *out = static_cast<uint8_t *>(buf);
  size_t got = 0;
  while (got < len) {
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int prc = poll(&pfd, 1, timeout_ms);
    if (prc <= 0)
      return false;
    const ssize_t n = recv(fd, out + got, len - got, MSG_DONTWAIT);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

void close_control_listener_on_reactor(ControlTcpState *self) {
  if (!self)
    return;
  const int old_fd = self->listen_fd.exchange(-1, std::memory_order_acq_rel);
  if (old_fd >= 0) {
    if (self->reactor) {
      self->reactor->remove_read_watch(old_fd);
    }
    (void)shutdown(old_fd, SHUT_RDWR);
    onion::ipc_network_close(old_fd);
  }
}

void on_control_tcp_readable(int fd, int64_t, uint16_t flags, void *opaque);
void on_control_tcp_retry_timer(uintptr_t, void *opaque);

void try_bind_control_tcp(ControlTcpState *self) {
  if (!self || !self->reactor ||
      !is_handler_enabled.load(std::memory_order_acquire) ||
      g_stack_shutting_down.load(std::memory_order_acquire)) {
    return;
  }
  if (self->listen_fd.load(std::memory_order_acquire) >= 0) {
    return;
  }

  const int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) {
    LOG_ERROR("control_tcp: socket failed: %s", strerror(errno));
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerControlTcpRetry, kControlTcpRetryMs,
        on_control_tcp_retry_timer, self);
    return;
  }
  set_nonblocking_cloexec(s);
  const int yes = 1;
  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(ONION_CTRL_TCP_PORT);
  if (bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 ||
      listen(s, 2) < 0) {
    LOG_ERROR("control_tcp: bind/listen :%d failed: %s", ONION_CTRL_TCP_PORT,
              strerror(errno));
    close(s);
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerControlTcpRetry, kControlTcpRetryMs,
        on_control_tcp_retry_timer, self);
    return;
  }

  if (!self->reactor->set_read_watch(s, on_control_tcp_readable, self)) {
    close(s);
    (void)self->reactor->set_oneshot_timer(
        onion::daemon::housekeeping::kTimerControlTcpRetry, kControlTcpRetryMs,
        on_control_tcp_retry_timer, self);
    return;
  }

  self->listen_fd.store(s, std::memory_order_release);
  LOG_INFO("control_tcp: listening on 0.0.0.0:%d (PC shutdown)",
           ONION_CTRL_TCP_PORT);
}

void on_control_tcp_retry_timer(uintptr_t, void *opaque) {
  try_bind_control_tcp(static_cast<ControlTcpState *>(opaque));
}

void on_control_tcp_readable(int fd, int64_t, uint16_t flags, void *opaque) {
  auto *self = static_cast<ControlTcpState *>(opaque);
  if (!self || fd != self->listen_fd.load(std::memory_order_acquire))
    return;

  if (flags & (EV_EOF | EV_ERROR)) {
    close_control_listener_on_reactor(self);
    if (self->reactor && is_handler_enabled.load(std::memory_order_acquire)) {
      (void)self->reactor->set_oneshot_timer(
          onion::daemon::housekeeping::kTimerControlTcpRetry,
          kControlTcpRetryMs, on_control_tcp_retry_timer, self);
    }
    return;
  }

  while (true) {
    const int client = accept(fd, nullptr, nullptr);
    if (client < 0) {
      if (errno == EINTR)
        continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        return;
      LOG_WARN("control_tcp: accept failed (%s); re-listening", strerror(errno));
      close_control_listener_on_reactor(self);
      if (self->reactor && is_handler_enabled.load(std::memory_order_acquire)) {
        (void)self->reactor->set_oneshot_timer(
            onion::daemon::housekeeping::kTimerControlTcpRetry,
            kControlTcpRetryMs, on_control_tcp_retry_timer, self);
      }
      return;
    }

    set_nonblocking_cloexec(client);
#ifdef SO_NOSIGPIPE
    const int one = 1;
    (void)setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    uint32_t frame[2] = {0, 0};
    if (read_exact_bounded(client, frame, sizeof(frame),
                           kControlTcpRecvTimeoutMs) &&
        frame[0] == ONION_CTRL_TCP_MAGIC &&
        frame[1] == ONION_CTRL_TCP_CMD_SHUTDOWN) {
      const uint8_t ok = 0;
      (void)send(client, &ok, 1, MSG_NOSIGNAL);
      (void)shutdown(client, SHUT_RDWR);
      onion::ipc_network_close(client);
      close_control_listener_on_reactor(self);
      LOG_INFO("control_tcp: SHUTDOWN from LAN client");
      daemon_request_stack_shutdown();
      return;
    }

    const uint8_t err = 1;
    (void)send(client, &err, 1, MSG_NOSIGNAL);
    (void)shutdown(client, SHUT_RDWR);
    onion::ipc_network_close(client);
  }
}

void on_control_tcp_restart_task(void *opaque) {
  auto *self = static_cast<ControlTcpState *>(opaque);
  if (!self)
    return;
  close_control_listener_on_reactor(self);
  try_bind_control_tcp(self);
}

} // namespace

bool start_crit_ipc_server() { return g_crit_ipc_server.start(); }

void restart_crit_ipc_server() { g_crit_ipc_server.restart(); }

void stop_crit_ipc_server() { g_crit_ipc_server.stop(); }

bool crit_ipc_is_listening() { return g_crit_ipc_server.is_listening(); }

void control_tcp_attach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  g_ctrl_tcp.reactor = &reactor;
  (void)reactor.post(on_control_tcp_restart_task, &g_ctrl_tcp);
}

void control_tcp_detach(onion::lifecycle::KqueueReactor &reactor) noexcept {
  reactor.cancel_timer(onion::daemon::housekeeping::kTimerControlTcpRetry);
  close_control_listener_on_reactor(&g_ctrl_tcp);
  if (g_ctrl_tcp.reactor == &reactor) {
    g_ctrl_tcp.reactor = nullptr;
  }
}

void control_tcp_restart() {
  LOG_DEBUG("rest: control_tcp_restart fd=%d",
            g_ctrl_tcp.listen_fd.load(std::memory_order_acquire));
  if (g_ctrl_tcp.reactor && g_ctrl_tcp.reactor->is_running()) {
    (void)g_ctrl_tcp.reactor->post(on_control_tcp_restart_task, &g_ctrl_tcp);
  } else {
    close_control_listener_on_reactor(&g_ctrl_tcp);
  }
}

bool control_tcp_is_listening() {
  return g_ctrl_tcp.listen_fd.load(std::memory_order_acquire) >= 0;
}

void daemon_request_stack_shutdown() noexcept {
  g_stack_shutting_down.store(true, std::memory_order_release);
  is_handler_enabled.store(false, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lock(g_shutdown_mutex);
    g_shutdown_requested = true;
  }
  g_shutdown_cv.notify_all();
}

void daemon_wait_for_stack_shutdown() noexcept {
  std::unique_lock<std::mutex> lock(g_shutdown_mutex);
  g_shutdown_cv.wait(lock, [] {
    return g_shutdown_requested ||
           g_stack_shutting_down.load(std::memory_order_acquire);
  });
}
