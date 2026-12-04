/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * kqueue-multiplexed Unix IPC server with a bounded joinable worker pool
 * (zero per-connection pthread_create/pthread_detach).
 */

#include <onion/ipc_server.hpp>
#include <onion/log.h>
#include <onion/system_tmp.h>

#include "onion_cjson.hpp"

#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <errno.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>

#ifndef MSG_NOSIGNAL
#if defined(__APPLE__)
#define MSG_NOSIGNAL 0
#else
#define MSG_NOSIGNAL 0x20000
#endif
#endif

namespace onion {
namespace {

constexpr size_t kMaxIpcClients = 64;
constexpr uintptr_t kRelistenTimerIdent = 1u;
constexpr intptr_t kRelistenRetryMs = 250;
constexpr int kSendPollTimeoutMs = 5000;

std::mutex g_active_request_mutex;
std::unordered_map<int, uint32_t> g_active_request_ids;
thread_local const IpcServerOptions *g_current_worker_opts = nullptr;

void set_active_request_id(int socket_fd, uint32_t request_id) {
  std::lock_guard<std::mutex> lock(g_active_request_mutex);
  g_active_request_ids[socket_fd] = request_id;
}

void clear_active_request_id(int socket_fd) {
  std::lock_guard<std::mutex> lock(g_active_request_mutex);
  g_active_request_ids.erase(socket_fd);
}

uint32_t current_active_request_id(int socket_fd) {
  std::lock_guard<std::mutex> lock(g_active_request_mutex);
  const auto it = g_active_request_ids.find(socket_fd);
  return it == g_active_request_ids.end() ? 0u : it->second;
}

bool set_fd_cloexec(int fd) noexcept {
  const int fdfl = fcntl(fd, F_GETFD, 0);
  return fdfl >= 0 && fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) == 0;
}

bool set_fd_nonblocking(int fd, bool nonblocking) noexcept {
  const int fl = fcntl(fd, F_GETFL, 0);
  if (fl < 0)
    return false;
  const int next = nonblocking ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK);
  return fcntl(fd, F_SETFL, next) == 0;
}

void configure_accepted_client_socket(int fd) noexcept {
  (void)set_fd_cloexec(fd);
  /* FreeBSD/macOS inherit O_NONBLOCK from listener; keep send() blocking with
   * a bounded timeout while kqueue reads use MSG_DONTWAIT. */
  (void)set_fd_nonblocking(fd, false);
#ifdef SO_NOSIGPIPE
  const int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  struct timeval snd_tv {};
  snd_tv.tv_sec = kSendPollTimeoutMs / 1000;
  snd_tv.tv_usec = (kSendPollTimeoutMs % 1000) * 1000;
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
}

struct ServerControl {
  std::mutex mutex;
  int wake_write_fd = -1;
  std::atomic_bool stop_requested{false};
  std::atomic_bool restart_requested{false};
  std::unordered_map<int, bool> live_client_fds;

  void wake_locked() noexcept {
    if (wake_write_fd >= 0) {
      const uint8_t b = 1;
      const ssize_t ignored = write(wake_write_fd, &b, sizeof(b));
      (void)ignored;
    }
  }

  void shutdown_clients_locked() noexcept {
    for (const auto &[fd, unused] : live_client_fds) {
      (void)unused;
      (void)shutdown(fd, SHUT_RDWR);
    }
  }
};

std::mutex g_controls_mutex;
std::map<const IpcServerOptions *, std::shared_ptr<ServerControl>> g_controls;

std::shared_ptr<ServerControl> register_control(const IpcServerOptions *opts,
                                                int wake_write_fd) {
  auto ctrl = std::shared_ptr<ServerControl>(new (std::nothrow) ServerControl());
  if (!ctrl)
    return nullptr;
  ctrl->wake_write_fd = wake_write_fd;
  std::lock_guard<std::mutex> lock(g_controls_mutex);
  g_controls[opts] = ctrl;
  return ctrl;
}

void unregister_control(const IpcServerOptions *opts,
                        const std::shared_ptr<ServerControl> &ctrl) {
  std::lock_guard<std::mutex> lock(g_controls_mutex);
  const auto it = g_controls.find(opts);
  if (it != g_controls.end() && it->second == ctrl) {
    g_controls.erase(it);
  }
}

std::shared_ptr<ServerControl> lookup_control(const IpcServerOptions *opts) {
  std::lock_guard<std::mutex> lock(g_controls_mutex);
  const auto it = g_controls.find(opts);
  return it == g_controls.end() ? nullptr : it->second;
}

struct ClientSession {
  IpcClientArgs args{};
  uint8_t header_buf[wire::kHeaderSize]{};
  size_t header_got = 0;
  wire::FrameHeader req_header{};
  bool header_decoded = false;
  std::string payload;
  size_t payload_got = 0;
  bool in_flight = false;
  bool closing = false;
};

struct FrameJob {
  std::shared_ptr<ClientSession> session;
  uint32_t command = 0;
  uint32_t request_id = 0;
  std::string payload;
};

class WorkerPool final {
public:
  WorkerPool(const IpcServerOptions *opts, IpcCommandHandler handler,
             int wake_write_fd) noexcept
      : opts_(opts), handler_(handler), wake_write_fd_(wake_write_fd) {}

  ~WorkerPool() { stop(); }

  bool start(size_t count) noexcept {
    if (count == 0)
      return true;
    threads_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      pthread_t thr{};
      if (pthread_create(&thr, nullptr, worker_entry, this) != 0) {
        stop();
        return false;
      }
      threads_.push_back(thr);
    }
    return true;
  }

  void enqueue(FrameJob job) {
    if (threads_.empty()) {
      const IpcServerOptions *prev_opts = g_current_worker_opts;
      g_current_worker_opts = opts_;
      execute_job(job);
      g_current_worker_opts = prev_opts;
      std::lock_guard<std::mutex> lock(mutex_);
      completed_.push_back(std::move(job.session));
      notify_reactor();
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
  }

  void drain_completed(std::vector<std::shared_ptr<ClientSession>> &out) {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    while (!completed_.empty()) {
      out.push_back(std::move(completed_.front()));
      completed_.pop_front();
    }
  }

  void stop() noexcept {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    cv_.notify_all();
    for (pthread_t thr : threads_) {
      if (!pthread_equal(pthread_self(), thr)) {
        (void)pthread_join(thr, nullptr);
      }
    }
    threads_.clear();
  }

private:
  static void *worker_entry(void *opaque) noexcept {
    static_cast<WorkerPool *>(opaque)->worker_loop();
    return nullptr;
  }

  void execute_job(FrameJob &job) noexcept {
    if (!job.session)
      return;
    job.session->args.request_id = job.request_id;
    set_active_request_id(job.session->args.socket, job.request_id);
    if (handler_) {
      handler_(&job.session->args, job.payload,
               static_cast<DaemonCommands>(job.command));
    }
  }

  void notify_reactor() noexcept {
    if (wake_write_fd_ >= 0) {
      const uint8_t b = 1;
      const ssize_t ignored = write(wake_write_fd_, &b, sizeof(b));
      (void)ignored;
    }
  }

  void worker_loop() noexcept {
    struct WorkerScope {
      explicit WorkerScope(const IpcServerOptions *opts) noexcept {
        g_current_worker_opts = opts;
      }
      ~WorkerScope() { g_current_worker_opts = nullptr; }
    } scope(opts_);

    while (true) {
      FrameJob job{};
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
        if (jobs_.empty()) {
          if (stopping_)
            return;
          continue;
        }
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      execute_job(job);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        completed_.push_back(std::move(job.session));
      }
      notify_reactor();
    }
  }

  const IpcServerOptions *opts_ = nullptr;
  IpcCommandHandler handler_ = nullptr;
  int wake_write_fd_ = -1;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<FrameJob> jobs_;
  std::deque<std::shared_ptr<ClientSession>> completed_;
  std::vector<pthread_t> threads_;
  bool stopping_ = false;
};

void drain_pipe(int fd) noexcept {
  uint8_t buf[64];
  while (read(fd, buf, sizeof(buf)) > 0) {
  }
}

void send_invalid_header_reply(int fd, const IpcServerOptions *opts,
                               uint32_t request_id) noexcept {
  static constexpr std::string_view kErrMsg = "invalid frame";
  wire::FrameHeader err_hdr{};
  err_hdr.channel = wire::Channel::DaemonRpc;
  err_hdr.command = opts ? static_cast<uint32_t>(opts->reply_cmd) : 0u;
  err_hdr.request_id = request_id;
  err_hdr.status = static_cast<int32_t>(IPC_Ret::INVALID);
  err_hdr.payload_size = static_cast<uint32_t>(kErrMsg.size());
  (void)ipc_send_frame(fd, err_hdr,
                       std::span<const uint8_t>(
                           reinterpret_cast<const uint8_t *>(kErrMsg.data()),
                           kErrMsg.size()));
}

} // namespace

int ipc_network_listen(const char *soc_path) {
  if (!soc_path) {
    return INVAIL;
  }
  mkdir(ONION_SYSTEM_TMP_ROOT, 0777);
  mkdir(ONION_SYSTEM_TMP_IPC_ROOT, 0777);
  unlink(soc_path);
  LOG_DEBUG("[ipc] Deleted Socket %s", soc_path);

  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  if (s < 0) {
    LOG_ERROR("[ipc] Socket failed! %s", strerror(errno));
    return INVAIL;
  }
  (void)set_fd_cloexec(s);

  sockaddr_un server{};
  server.sun_family = AF_UNIX;
  strncpy(server.sun_path, soc_path, sizeof(server.sun_path) - 1);

  if (bind(s, reinterpret_cast<struct sockaddr *>(&server), SUN_LEN(&server)) <
      0) {
    LOG_ERROR("[ipc] Bind failed! %s", strerror(errno));
    close(s);
    return INVAIL;
  }

  if (listen(s, 100) < 0) {
    LOG_ERROR("[ipc] listen failed! %s", strerror(errno));
    close(s);
    return INVAIL;
  }
  return s;
}

int ipc_network_accept(int socket_fd) {
  return accept(socket_fd, nullptr, nullptr);
}

int ipc_unix_connect(const char *path) {
  if (!path || !path[0])
    return -1;

  const int soc = socket(AF_UNIX, SOCK_STREAM, 0);
  if (soc < 0)
    return -1;
  (void)set_fd_cloexec(soc);
#ifdef SO_NOSIGPIPE
  const int one = 1;
  (void)setsockopt(soc, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

  sockaddr_un server{};
  server.sun_family = AF_UNIX;
  strncpy(server.sun_path, path, sizeof(server.sun_path) - 1);
  if (connect(soc, reinterpret_cast<struct sockaddr *>(&server),
              SUN_LEN(&server)) == -1) {
    close(soc);
    return -1;
  }
  return soc;
}

int ipc_network_recv(int socket_fd, void *buffer, int32_t size) {
  int n = static_cast<int>(recv(socket_fd, buffer, static_cast<size_t>(size), 0));
  LOG_DEBUG("got %i bytes", n);
  return n;
}

int ipc_network_recv_full(int socket_fd, void *buffer, int32_t size) {
  if (!buffer || size <= 0) {
    return -1;
  }
  auto *p = static_cast<char *>(buffer);
  int32_t got = 0;
  while (got < size) {
    const int n = static_cast<int>(
        recv(socket_fd, p + got, static_cast<size_t>(size - got), 0));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      LOG_ERROR("recv_full error: %s", strerror(errno));
      return -1;
    }
    if (n == 0) {
      LOG_DEBUG("recv_full EOF after %d / %d", got, size);
      return got;
    }
    got += n;
  }
  LOG_TRACE("got %i bytes (full frame)", got);
  return got;
}

int ipc_network_send(int socket_fd, void *buffer, int32_t size) {
  return static_cast<int>(
      send(socket_fd, buffer, static_cast<size_t>(size), MSG_NOSIGNAL));
}

int ipc_network_send_full(int socket_fd, const void *buffer, int32_t size) {
  if (!buffer || size <= 0) {
    return -1;
  }
  const auto *p = static_cast<const char *>(buffer);
  int32_t sent = 0;
  while (sent < size) {
    const int n = static_cast<int>(send(
        socket_fd, p + sent, static_cast<size_t>(size - sent), MSG_NOSIGNAL));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct pollfd pfd {};
        pfd.fd = socket_fd;
        pfd.events = POLLOUT;
        const int prc = poll(&pfd, 1, kSendPollTimeoutMs);
        if (prc > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0) {
          continue;
        }
      }
      return -1;
    }
    if (n == 0) {
      return sent;
    }
    sent += n;
  }
  return sent;
}

int ipc_network_close(int socket_fd) { return close(socket_fd); }

bool ipc_send_frame(int socket_fd, const wire::FrameHeader &header,
                    std::span<const uint8_t> payload,
                    uint32_t max_payload_size) {
  if (socket_fd < 0 || payload.size() != header.payload_size ||
      header.payload_size > max_payload_size) {
    return false;
  }
  uint8_t header_bytes[wire::kHeaderSize]{};
  if (!wire::encode_header(header, header_bytes, max_payload_size)) {
    return false;
  }
  if (ipc_network_send_full(socket_fd, header_bytes,
                            static_cast<int32_t>(sizeof(header_bytes))) !=
      static_cast<int>(sizeof(header_bytes))) {
    return false;
  }
  if (payload.empty()) {
    return true;
  }
  return ipc_network_send_full(socket_fd, payload.data(),
                               static_cast<int32_t>(payload.size())) ==
         static_cast<int>(payload.size());
}

bool ipc_recv_frame(int socket_fd, wire::Channel expected_channel,
                    uint32_t max_payload_size, wire::FrameHeader &header_out,
                    std::vector<uint8_t> &payload_out) {
  payload_out.clear();
  if (socket_fd < 0) {
    return false;
  }
  uint8_t header_bytes[wire::kHeaderSize]{};
  if (ipc_network_recv_full(socket_fd, header_bytes,
                            static_cast<int32_t>(sizeof(header_bytes))) !=
      static_cast<int>(sizeof(header_bytes))) {
    return false;
  }
  if (!wire::decode_header(header_bytes, expected_channel, max_payload_size,
                           header_out)) {
    return false;
  }
  if (header_out.payload_size == 0) {
    return true;
  }
  payload_out.resize(header_out.payload_size);
  if (ipc_network_recv_full(socket_fd, payload_out.data(),
                            static_cast<int32_t>(payload_out.size())) !=
      static_cast<int>(payload_out.size())) {
    payload_out.clear();
    return false;
  }
  return true;
}

std::string ipc_json_escape(const std::string &in) {
  const std::string quoted =
      onion_cjson::print_owned(cJSON_CreateString(in.c_str()));
  if (quoted.size() < 2 || quoted.front() != '"' || quoted.back() != '"') {
    return {};
  }
  return quoted.substr(1, quoted.size() - 2);
}

void ipc_reply_status(int sender_socket, DaemonCommands reply_cmd,
                      IPC_Ret status, std::span<const uint8_t> payload,
                      uint32_t explicit_request_id) {
  static constexpr std::string_view kOversizeMsg =
      "IPC response exceeds max payload";
  if (payload.size() > wire::kMaxDaemonPayloadSize) {
    status = IPC_Ret::INVALID;
    payload = std::span<const uint8_t>(
        reinterpret_cast<const uint8_t *>(kOversizeMsg.data()),
        kOversizeMsg.size());
  }

  wire::FrameHeader header{};
  header.channel = wire::Channel::DaemonRpc;
  header.command = static_cast<uint32_t>(reply_cmd);
  header.request_id = explicit_request_id != 0
                          ? explicit_request_id
                          : current_active_request_id(sender_socket);
  header.status = static_cast<int32_t>(status);
  header.payload_size = static_cast<uint32_t>(payload.size());

  if (header.status != 0) {
    LOG_ERROR("IPC reply error: %d (%u bytes, req=%u)", header.status,
              header.payload_size, header.request_id);
  } else {
    LOG_DEBUG("IPC reply ok (%u bytes, req=%u)", header.payload_size,
              header.request_id);
  }
  (void)ipc_send_frame(sender_socket, header, payload);
}

void ipc_reply_status(int sender_socket, DaemonCommands reply_cmd,
                      IPC_Ret status, std::string_view payload,
                      uint32_t explicit_request_id) {
  ipc_reply_status(
      sender_socket, reply_cmd, status,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(payload.data()), payload.size()),
      explicit_request_id);
}

void ipc_reply(int sender_socket, DaemonCommands reply_cmd, bool error,
               std::string_view payload) {
  ipc_reply_status(sender_socket, reply_cmd,
                   error ? IPC_Ret::OPERATION_FAILED : IPC_Ret::NO_ERROR,
                   payload, 0);
}

void *ipc_server_loop(void *options_ptr) {
  auto *opts = static_cast<IpcServerOptions *>(options_ptr);
  if (!opts || !opts->socket_path || !opts->handler) {
    LOG_ERROR("[ipc] invalid server options");
    return nullptr;
  }

  const char *tag = opts->tag ? opts->tag : "ipc";
  const int kq = kqueue();
  if (kq < 0) {
    LOG_ERROR("[%s] kqueue failed: %s", tag, strerror(errno));
    return nullptr;
  }
  (void)set_fd_cloexec(kq);

  int wake_pipe[2] = {-1, -1};
  if (pipe(wake_pipe) != 0 || !set_fd_cloexec(wake_pipe[0]) ||
      !set_fd_cloexec(wake_pipe[1]) || !set_fd_nonblocking(wake_pipe[0], true) ||
      !set_fd_nonblocking(wake_pipe[1], true)) {
    LOG_ERROR("[%s] wake pipe failed: %s", tag, strerror(errno));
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

  auto ctrl = register_control(opts, wake_pipe[1]);
  if (!ctrl) {
    close(wake_pipe[0]);
    close(wake_pipe[1]);
    close(kq);
    return nullptr;
  }

  WorkerPool workers(opts, opts->handler, wake_pipe[1]);
  if (!workers.start(opts->worker_threads)) {
    LOG_ERROR("[%s] worker pool startup failed; falling back to inline", tag);
  }

  int listener_fd = -1;
  bool relisten_timer_armed = false;
  int next_client_num = 0;
  std::unordered_map<int, std::shared_ptr<ClientSession>> sessions;
  std::vector<std::shared_ptr<ClientSession>> completed_batch;

  auto should_stop = [&]() -> bool {
    if (ctrl->stop_requested.load(std::memory_order_acquire))
      return true;
    return opts->running && !opts->running->load(std::memory_order_acquire);
  };

  auto arm_relisten_timer = [&]() {
    if (relisten_timer_armed)
      return;
    struct kevent tev {};
    EV_SET(&tev, kRelistenTimerIdent, EVFILT_TIMER,
           EV_ADD | EV_ENABLE | EV_ONESHOT, 0, kRelistenRetryMs, nullptr);
    if (kevent(kq, &tev, 1, nullptr, 0, nullptr) == 0) {
      relisten_timer_armed = true;
    }
  };

  /*
   * libkqueue keeps the userspace knote after close(). Native kqueue drops
   * it and treats a later EV_ADD as an update. A restarted listener reuses
   * the fd number, EV_ADD hits the stale socket knote, and libkqueue's
   * read-filter modify fails (errno is often a leftover EEXIST from mkdir).
   */
  auto drop_read_watch = [&](int fd) {
    if (fd < 0)
      return;
    struct kevent del {};
    EV_SET(&del, static_cast<uintptr_t>(fd), EVFILT_READ, EV_DELETE, 0, 0,
           nullptr);
    (void)kevent(kq, &del, 1, nullptr, 0, nullptr);
  };

  auto add_read_watch = [&](int fd) -> bool {
    struct kevent ev {};
    EV_SET(&ev, static_cast<uintptr_t>(fd), EVFILT_READ, EV_ADD | EV_ENABLE, 0,
           0, nullptr);
    if (kevent(kq, &ev, 1, nullptr, 0, nullptr) == 0)
      return true;
    drop_read_watch(fd);
    return kevent(kq, &ev, 1, nullptr, 0, nullptr) == 0;
  };

  auto close_listener = [&]() {
    if (listener_fd < 0)
      return;
    const int old_fd = listener_fd;
    listener_fd = -1;
    /* Drop the knote even when ipc_release_listen_fd already closed old_fd. */
    drop_read_watch(old_fd);
    if (opts->server_fd) {
      int expected = old_fd;
      if (opts->server_fd->compare_exchange_strong(expected, -1)) {
        (void)shutdown(old_fd, SHUT_RDWR);
        ipc_network_close(old_fd);
      }
    } else {
      (void)shutdown(old_fd, SHUT_RDWR);
      ipc_network_close(old_fd);
    }
  };

  auto finalize_session_close = [&](int fd) {
    const auto it = sessions.find(fd);
    if (it == sessions.end())
      return;
    const int cl_nmb = it->second->args.cl_nmb;
    sessions.erase(it);
    {
      std::lock_guard<std::mutex> lock(ctrl->mutex);
      ctrl->live_client_fds.erase(fd);
    }
    clear_active_request_id(fd);
    drop_read_watch(fd);
    (void)shutdown(fd, SHUT_RDWR);
    ipc_network_close(fd);
    LOG_DEBUG("[%s][client %i] IPC Connection disconnected", tag, cl_nmb);
  };

  auto request_session_close = [&](const std::shared_ptr<ClientSession> &s) {
    if (!s)
      return;
    s->closing = true;
    (void)shutdown(s->args.socket, SHUT_RDWR);
    if (!s->in_flight) {
      finalize_session_close(s->args.socket);
    } else {
      struct kevent dev {};
      EV_SET(&dev, static_cast<uintptr_t>(s->args.socket), EVFILT_READ,
             EV_DISABLE, 0, 0, nullptr);
      (void)kevent(kq, &dev, 1, nullptr, 0, nullptr);
    }
  };

  auto close_all_sessions = [&]() {
    std::vector<std::shared_ptr<ClientSession>> snapshot;
    snapshot.reserve(sessions.size());
    for (const auto &[fd, s] : sessions) {
      (void)fd;
      snapshot.push_back(s);
    }
    for (const auto &s : snapshot) {
      request_session_close(s);
    }
  };

  auto try_bind_listener = [&]() {
    if (listener_fd >= 0 || should_stop())
      return;
    const int s = ipc_network_listen(opts->socket_path);
    if (s < 0) {
      LOG_ERROR("[%s] networkListen error %s", tag, strerror(errno));
      arm_relisten_timer();
      return;
    }
    (void)set_fd_nonblocking(s, true);
    if (!add_read_watch(s)) {
      LOG_ERROR("[%s] kevent listener add failed: %s", tag, strerror(errno));
      ipc_network_close(s);
      arm_relisten_timer();
      return;
    }
    listener_fd = s;
    if (opts->server_fd) {
      opts->server_fd->store(s, std::memory_order_release);
    }
    LOG_DEBUG("rest: [%s] listening path=%s fd=%d", tag, opts->socket_path, s);
  };

  auto pump_client_readable = [&](const std::shared_ptr<ClientSession> &s) {
    if (!s || s->closing || s->in_flight)
      return;
    const int fd = s->args.socket;

    while (!s->closing && !s->in_flight) {
      if (s->header_got < wire::kHeaderSize) {
        const ssize_t n =
            recv(fd, s->header_buf + s->header_got,
                 wire::kHeaderSize - s->header_got, MSG_DONTWAIT);
        if (n < 0) {
          if (errno == EINTR)
            continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK)
            return;
          request_session_close(s);
          return;
        }
        if (n == 0) {
          if (s->header_got > 0) {
            LOG_DEBUG("[%s][client %i] short header %zu (want %zu)", tag,
                      s->args.cl_nmb, s->header_got, wire::kHeaderSize);
          }
          request_session_close(s);
          return;
        }
        s->header_got += static_cast<size_t>(n);
        if (s->header_got < wire::kHeaderSize)
          continue;
      }

      if (!s->header_decoded) {
        if (!wire::decode_header(s->header_buf, wire::Channel::DaemonRpc,
                                 wire::kMaxDaemonPayloadSize, s->req_header) ||
            s->req_header.request_id == 0) {
          LOG_ERROR("[%s][client %i] invalid IPC wire header", tag,
                    s->args.cl_nmb);
          send_invalid_header_reply(fd, opts, s->req_header.request_id);
          request_session_close(s);
          return;
        }
        s->header_decoded = true;
        s->payload.assign(s->req_header.payload_size, '\0');
        s->payload_got = 0;
      }

      if (s->payload_got < s->req_header.payload_size) {
        const ssize_t n = recv(fd, s->payload.data() + s->payload_got,
                               s->req_header.payload_size - s->payload_got,
                               MSG_DONTWAIT);
        if (n < 0) {
          if (errno == EINTR)
            continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK)
            return;
          request_session_close(s);
          return;
        }
        if (n == 0) {
          LOG_DEBUG("[%s][client %i] short payload %zu (want %u)", tag,
                    s->args.cl_nmb, s->payload_got, s->req_header.payload_size);
          request_session_close(s);
          return;
        }
        s->payload_got += static_cast<size_t>(n);
        if (s->payload_got < s->req_header.payload_size)
          continue;
      }

      /* Complete frame assembled — pause EVFILT_READ until handler finishes. */
      s->in_flight = true;
      struct kevent pause_ev {};
      EV_SET(&pause_ev, static_cast<uintptr_t>(fd), EVFILT_READ, EV_DISABLE, 0,
             0, nullptr);
      (void)kevent(kq, &pause_ev, 1, nullptr, 0, nullptr);

      FrameJob job{};
      job.session = s;
      job.command = s->req_header.command;
      job.request_id = s->req_header.request_id;
      job.payload = std::move(s->payload);

      s->header_got = 0;
      s->header_decoded = false;
      s->payload.clear();
      s->payload_got = 0;

      workers.enqueue(std::move(job));
      return;
    }
  };

  auto accept_pending_clients = [&]() {
    while (listener_fd >= 0 && !should_stop()) {
      const int client_fd = accept(listener_fd, nullptr, nullptr);
      if (client_fd < 0) {
        if (errno == EINTR)
          continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
          return;
        LOG_WARN("[%s] accept error %s; re-listening", tag, strerror(errno));
        close_listener();
        arm_relisten_timer();
        return;
      }

      if (sessions.size() >= kMaxIpcClients) {
        LOG_WARN("[%s] IPC client limit (%zu) reached; dropping connection",
                 tag, kMaxIpcClients);
        ipc_network_close(client_fd);
        continue;
      }

      configure_accepted_client_socket(client_fd);
      auto session =
          std::shared_ptr<ClientSession>(new (std::nothrow) ClientSession());
      if (!session) {
        ipc_network_close(client_fd);
        continue;
      }
      session->args.ip = "localhost";
      session->args.socket = client_fd;
      session->args.cl_nmb = next_client_num++;

      if (!add_read_watch(client_fd)) {
        ipc_network_close(client_fd);
        continue;
      }

      {
        std::lock_guard<std::mutex> lock(ctrl->mutex);
        ctrl->live_client_fds[client_fd] = true;
      }
      sessions.emplace(client_fd, std::move(session));
      LOG_DEBUG("[%s] Connection Accepted fd=%d", tag, client_fd);
    }
  };

  try_bind_listener();

  struct kevent events[32]{};
  while (!should_stop()) {
    const int n_events = kevent(
        kq, nullptr, 0, events,
        static_cast<int>(sizeof(events) / sizeof(events[0])), nullptr);
    if (n_events < 0) {
      if (errno == EINTR)
        continue;
      LOG_ERROR("[%s] kevent wait failed: %s", tag, strerror(errno));
      break;
    }

    for (int i = 0; i < n_events; ++i) {
      const struct kevent &ev = events[i];

      if (ev.filter == EVFILT_TIMER && ev.ident == kRelistenTimerIdent) {
        relisten_timer_armed = false;
        try_bind_listener();
        continue;
      }

      if (ev.filter != EVFILT_READ)
        continue;

      const int fd = static_cast<int>(ev.ident);
      if (fd == wake_pipe[0]) {
        drain_pipe(wake_pipe[0]);
        workers.drain_completed(completed_batch);
        for (const auto &done : completed_batch) {
          if (!done)
            continue;
          done->in_flight = false;
          if (done->closing || should_stop()) {
            finalize_session_close(done->args.socket);
          } else {
            struct kevent resume_ev {};
            EV_SET(&resume_ev, static_cast<uintptr_t>(done->args.socket),
                   EVFILT_READ, EV_ENABLE, 0, 0, nullptr);
            if (kevent(kq, &resume_ev, 1, nullptr, 0, nullptr) != 0) {
              finalize_session_close(done->args.socket);
            } else {
              pump_client_readable(done);
            }
          }
        }
        if (ctrl->restart_requested.exchange(false,
                                             std::memory_order_acq_rel) &&
            !should_stop()) {
          close_listener();
          close_all_sessions();
          try_bind_listener();
        }
        continue;
      }

      if (fd == listener_fd) {
        if (ev.flags & (EV_EOF | EV_ERROR)) {
          close_listener();
          if (!should_stop())
            arm_relisten_timer();
        } else {
          accept_pending_clients();
        }
        continue;
      }

      const auto it = sessions.find(fd);
      if (it != sessions.end()) {
        const auto session = it->second;
        pump_client_readable(session);
      }
    }

    /* Handle external ipc_release_listen_fd(opts->server_fd) seamlessly. */
    if (opts->server_fd && listener_fd >= 0 &&
        opts->server_fd->load(std::memory_order_acquire) < 0 &&
        !should_stop()) {
      close_listener();
      close_all_sessions();
      try_bind_listener();
    }
  }

  close_listener();
  {
    std::lock_guard<std::mutex> lock(ctrl->mutex);
    ctrl->wake_write_fd = -1;
    ctrl->shutdown_clients_locked();
  }
  workers.stop();
  workers.drain_completed(completed_batch);
  for (const auto &done : completed_batch) {
    if (done)
      done->in_flight = false;
  }
  close_all_sessions();

  unregister_control(opts, ctrl);
  close(wake_pipe[0]);
  close(wake_pipe[1]);
  close(kq);
  return nullptr;
}

void ipc_server_stop(IpcServerOptions *opts) {
  if (!opts)
    return;
  if (opts->running)
    opts->running->store(false, std::memory_order_release);
  if (auto ctrl = lookup_control(opts)) {
    std::lock_guard<std::mutex> lock(ctrl->mutex);
    ctrl->stop_requested.store(true, std::memory_order_release);
    ctrl->shutdown_clients_locked();
    ctrl->wake_locked();
  }
  ipc_release_listen_fd(opts->server_fd);
  if (opts->socket_path)
    (void)unlink(opts->socket_path);
}

void ipc_release_fd(std::atomic<int> *fd) {
  if (!fd)
    return;
  const int s = fd->exchange(-1, std::memory_order_acq_rel);
  if (s >= 0) {
    LOG_DEBUG("rest: release listen fd=%d", s);
    (void)shutdown(s, SHUT_RDWR);
    ipc_network_close(s);
  }
}

void ipc_release_listen_fd(std::atomic<int> *fd) { ipc_release_fd(fd); }

void ipc_server_restart(IpcServerOptions *opts) {
  if (!opts)
    return;
  const char *tag = opts->tag ? opts->tag : "ipc";
  LOG_DEBUG("rest: [%s] ipc_server_restart", tag);
  ipc_release_listen_fd(opts->server_fd);
  if (auto ctrl = lookup_control(opts)) {
    std::lock_guard<std::mutex> lock(ctrl->mutex);
    ctrl->restart_requested.store(true, std::memory_order_release);
    ctrl->shutdown_clients_locked();
    ctrl->wake_locked();
  }
}

IpcServer::IpcServer(const char *socket_path, IpcCommandHandler handler,
                     DaemonCommands reply_cmd, const char *tag,
                     size_t worker_threads) noexcept {
  opts_.socket_path = socket_path;
  opts_.handler = handler;
  opts_.reply_cmd = reply_cmd;
  opts_.detach_clients = false;
  opts_.tag = tag;
  opts_.running = &running_;
  opts_.server_fd = &server_fd_;
  opts_.worker_threads = worker_threads;
}

IpcServer::~IpcServer() { stop(); }

bool IpcServer::start() noexcept {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  if (started_)
    return true;
  running_.store(true, std::memory_order_release);
  server_fd_.store(-1, std::memory_order_release);
  if (pthread_create(&thread_, nullptr, ipc_server_loop, &opts_) != 0) {
    running_.store(false, std::memory_order_release);
    return false;
  }
  started_ = true;
  return true;
}

void IpcServer::stop() noexcept {
  std::lock_guard<std::mutex> lock(lifecycle_mutex_);
  if (!started_)
    return;
  ipc_server_stop(&opts_);
  if (pthread_equal(pthread_self(), thread_) ||
      g_current_worker_opts == &opts_) {
    /* Never join thread_ from itself or from its own WorkerPool (which thread_
     * joins during teardown). Keep started_ true so an external caller or
     * ~IpcServer() still reaps thread_ cleanly. */
    return;
  }
  (void)pthread_join(thread_, nullptr);
  started_ = false;
}

void IpcServer::restart() noexcept { ipc_server_restart(&opts_); }

} // namespace onion
