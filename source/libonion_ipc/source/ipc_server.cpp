/* Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

#include <onion/ipc_server.hpp>
#include <onion/log.h>
#include <onion/system_tmp.h>

#include "onion_cjson.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <map>
#include <mutex>
#include <pthread.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace onion {
namespace {

constexpr size_t kMaxIpcClients = 64;

std::mutex g_active_clients_mutex;
std::map<const IpcServerOptions *, std::unordered_set<int>> g_active_clients;
std::unordered_map<int, uint32_t> g_active_request_ids;

void set_active_request_id(int socket_fd, uint32_t request_id) {
  std::lock_guard<std::mutex> lock(g_active_clients_mutex);
  g_active_request_ids[socket_fd] = request_id;
}

uint32_t current_active_request_id(int socket_fd) {
  std::lock_guard<std::mutex> lock(g_active_clients_mutex);
  const auto it = g_active_request_ids.find(socket_fd);
  return it == g_active_request_ids.end() ? 0u : it->second;
}

bool register_active_client(const IpcServerOptions *opts, int socket_fd) {
  std::lock_guard<std::mutex> lock(g_active_clients_mutex);
  auto &set = g_active_clients[opts];
  if (set.size() >= kMaxIpcClients) {
    return false;
  }
  set.insert(socket_fd);
  return true;
}

void unregister_active_client(const IpcServerOptions *opts, int socket_fd) {
  std::lock_guard<std::mutex> lock(g_active_clients_mutex);
  g_active_request_ids.erase(socket_fd);
  auto it = g_active_clients.find(opts);
  if (it == g_active_clients.end()) {
    return;
  }
  it->second.erase(socket_fd);
  if (it->second.empty()) {
    g_active_clients.erase(it);
  }
}

void shutdown_active_clients(const IpcServerOptions *opts) {
  std::lock_guard<std::mutex> lock(g_active_clients_mutex);
  const auto it = g_active_clients.find(opts);
  if (it == g_active_clients.end()) {
    return;
  }
  /* Shutdown only; client_thread remains the sole owner of close() so FD reuse
   * cannot race with an in-flight recv()/send(). */
  for (int fd : it->second) {
    (void)shutdown(fd, SHUT_RDWR);
  }
}

struct ClientThreadArgs {
  const IpcServerOptions *opts;
  IpcClientArgs *client;
  IpcCommandHandler handler;
  const char *tag;
};

void *client_thread(void *arg) {
  auto *pack = static_cast<ClientThreadArgs *>(arg);
  const IpcServerOptions *opts = pack->opts;
  IpcClientArgs *client = pack->client;
  IpcCommandHandler handler = pack->handler;
  const char *tag = pack->tag ? pack->tag : "ipc";
  delete pack;

  LOG_DEBUG("[%s] Thread created for Socket %i", tag, client->socket);

  while (true) {
    uint8_t header_bytes[wire::kHeaderSize]{};
    const int hdr_read = ipc_network_recv_full(
        client->socket, header_bytes, static_cast<int32_t>(sizeof(header_bytes)));
    if (hdr_read <= 0) {
      break;
    }
    if (hdr_read != static_cast<int>(sizeof(header_bytes))) {
      LOG_DEBUG("[%s][client %i] short header %d (want %zu)", tag,
                client->cl_nmb, hdr_read, sizeof(header_bytes));
      break;
    }

    wire::FrameHeader req_header{};
    if (!wire::decode_header(header_bytes, wire::Channel::DaemonRpc,
                             wire::kMaxDaemonPayloadSize, req_header) ||
        req_header.request_id == 0) {
      LOG_ERROR("[%s][client %i] invalid IPC wire header", tag, client->cl_nmb);
      static constexpr std::string_view kErrMsg = "invalid frame";
      wire::FrameHeader err_hdr{};
      err_hdr.channel = wire::Channel::DaemonRpc;
      err_hdr.command = opts ? static_cast<uint32_t>(opts->reply_cmd) : 0u;
      err_hdr.request_id = req_header.request_id;
      err_hdr.status = static_cast<int32_t>(IPC_Ret::INVALID);
      err_hdr.payload_size = static_cast<uint32_t>(kErrMsg.size());
      (void)ipc_send_frame(
          client->socket, err_hdr,
          std::span<const uint8_t>(
              reinterpret_cast<const uint8_t *>(kErrMsg.data()),
              kErrMsg.size()));
      break;
    }

    std::string message(req_header.payload_size, '\0');
    if (req_header.payload_size > 0) {
      const int body_read = ipc_network_recv_full(
          client->socket, message.data(),
          static_cast<int32_t>(req_header.payload_size));
      if (body_read != static_cast<int>(req_header.payload_size)) {
        LOG_DEBUG("[%s][client %i] short payload %d (want %u)", tag,
                  client->cl_nmb, body_read, req_header.payload_size);
        break;
      }
    }

    client->request_id = req_header.request_id;
    set_active_request_id(client->socket, req_header.request_id);
    if (handler) {
      handler(client, message, static_cast<DaemonCommands>(req_header.command));
    }
  }

  LOG_DEBUG("[%s][client %i] IPC Connection disconnected, Shutting down ...", tag,
       client->cl_nmb);
  unregister_active_client(opts, client->socket);
  ipc_network_close(client->socket);
  delete client;
  return nullptr;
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
  int n = recv(socket_fd, buffer, size, 0);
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
    const int n = recv(socket_fd, p + got, static_cast<size_t>(size - got), 0);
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
  return send(socket_fd, buffer, size, MSG_NOSIGNAL);
}

int ipc_network_send_full(int socket_fd, const void *buffer, int32_t size) {
  if (!buffer || size <= 0) {
    return -1;
  }
  const auto *p = static_cast<const char *>(buffer);
  int32_t sent = 0;
  while (sent < size) {
    const int n =
        send(socket_fd, p + sent, static_cast<size_t>(size - sent), MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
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
  const bool stoppable = (opts->running != nullptr);
  int cli_new = 0;

  while (!stoppable || opts->running->load()) {
    int serverSocket = ipc_network_listen(opts->socket_path);
    if (serverSocket < 0) {
      LOG_ERROR("[%s] networkListen error %s", tag, strerror(errno));
      LOG_DEBUG("rest: [%s] listen failed path=%s errno=%d", tag,
                opts->socket_path, errno);
      if (stoppable && !opts->running->load())
        break;
      sleep(1);
      continue;
    }
    if (opts->server_fd)
      opts->server_fd->store(serverSocket);
    LOG_DEBUG("rest: [%s] listening path=%s fd=%d", tag, opts->socket_path,
              serverSocket);

    int clientSocket;
    while ((clientSocket = ipc_network_accept(serverSocket)) >= 0) {
      if (stoppable && !opts->running->load()) {
        ipc_network_close(clientSocket);
        break;
      }
      if (!register_active_client(opts, clientSocket)) {
        LOG_WARN("[%s] IPC client limit (%zu) reached; dropping connection",
                 tag, kMaxIpcClients);
        ipc_network_close(clientSocket);
        continue;
      }
      LOG_DEBUG("[%s] Connection Accepted cl_nmb %i", tag, cli_new);

      auto *client = new IpcClientArgs();
      client->ip = "localhost";
      client->socket = clientSocket;
      client->cl_nmb = cli_new;

      auto *pack = new ClientThreadArgs{opts, client, opts->handler, tag};
      pthread_t thr{};
      if (pthread_create(&thr, nullptr, client_thread, pack) != 0) {
        LOG_ERROR("[%s] pthread_create failed", tag);
        unregister_active_client(opts, clientSocket);
        ipc_network_close(clientSocket);
        delete client;
        delete pack;
        continue;
      }
      if (opts->detach_clients) {
        pthread_detach(thr);
      }
      cli_new++;
    }

    // accept() failed: the listener is gone (e.g. after a standby resume the
    // socket may be dead). Re-listen to restore service unless a permanent
    // stop was requested. ipc_release_listen_fd owns the close so a concurrent
    // restart cannot double-close.
    LOG_DEBUG("rest: [%s] accept failed errno=%d (%s); re-listening", tag,
              errno, strerror(errno));
    if (opts->server_fd)
      ipc_release_listen_fd(opts->server_fd);
    else
      ipc_network_close(serverSocket);
    if (stoppable && !opts->running->load())
      break;
    LOG_WARN("[%s] networkAccept error %s; re-listening", tag, strerror(errno));
    sleep(1);
  }

  return nullptr;
}

void ipc_server_stop(IpcServerOptions *opts) {
  if (!opts)
    return;
  if (opts->running)
    opts->running->store(false);
  ipc_server_restart(opts);
  if (opts->socket_path)
    (void)unlink(opts->socket_path);
}

void ipc_release_fd(std::atomic<int> *fd) {
  if (!fd)
    return;
  const int s = fd->exchange(-1);
  if (s >= 0) {
    LOG_DEBUG("rest: release listen fd=%d", s);
    shutdown(s, SHUT_RDWR);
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
  shutdown_active_clients(opts);
}

} // namespace onion
