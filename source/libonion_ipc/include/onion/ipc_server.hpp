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

#pragma once

#include <msg.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// ---------------------------------------------------------------------------
// Shared daemon-side Unix IPC transport.
//
// Architecture:
//   wire protocol  →  onion/ipc_wire.hpp (FrameHeader) + msg.hpp (paths, commands)
//   transport      →  this module (listen / accept / recv / send / loop)
//   business       →  process handle_ipc (daemon vs util command tables)
//
// Clients live in ipc_client.hpp (injectees). Servers must not #include the
// client implementation.
// ---------------------------------------------------------------------------

namespace onion {

struct IpcClientArgs {
  std::string ip;
  int socket = -1;
  int cl_nmb = 0;
  uint32_t request_id = 0;
  int last_error = 0;
};

using IpcCommandHandler = void (*)(IpcClientArgs *client, std::string &msg,
                                   DaemonCommands cmd);


// --- transport primitives ---
int ipc_network_listen(const char *soc_path);
int ipc_network_accept(int socket_fd);

/** Connect to an AF_UNIX socket at @path. Returns fd >= 0, or -1. */
int ipc_unix_connect(const char *path);

/** Single recv (may be short). Prefer ipc_network_recv_full for frames. */
int ipc_network_recv(int socket_fd, void *buffer, int32_t size);

/**
 * Read exactly `size` bytes (loop on short reads / EINTR).
 * Returns size on success, 0 on clean EOF before any data, 0 < n < size on
 * short EOF, -1 on error.
 */
int ipc_network_recv_full(int socket_fd, void *buffer, int32_t size);

/** Send exactly `size` bytes (loop on short writes / EINTR). */
int ipc_network_send_full(int socket_fd, const void *buffer, int32_t size);

int ipc_network_send(int socket_fd, void *buffer, int32_t size);
int ipc_network_close(int socket_fd);

/** Send a 24-byte unified wire header followed by `payload` bytes. */
bool ipc_send_frame(int socket_fd, const wire::FrameHeader &header,
                    std::span<const uint8_t> payload,
                    uint32_t max_payload_size = wire::kMaxDaemonPayloadSize);

/** Receive a 24-byte unified wire header and its exact `payload_size` bytes. */
bool ipc_recv_frame(int socket_fd, wire::Channel expected_channel,
                    uint32_t max_payload_size, wire::FrameHeader &header_out,
                    std::vector<uint8_t> &payload_out);

// --- pure wire helpers (host-testable) ---

/** Escape one JSON string value using cJSON, without surrounding quotes. */
std::string ipc_json_escape(const std::string &in);

/**
 * Send a DaemonRpc reply frame carrying `status` directly in FrameHeader::status
 * and `payload` verbatim (single-layer JSON, UTF-8 text, raw binary, or empty).
 */
void ipc_reply_status(int sender_socket, DaemonCommands reply_cmd,
                      IPC_Ret status, std::span<const uint8_t> payload = {},
                      uint32_t explicit_request_id = 0);

void ipc_reply_status(int sender_socket, DaemonCommands reply_cmd,
                      IPC_Ret status, std::string_view payload,
                      uint32_t explicit_request_id = 0);

/** Convenience wrapper mapping `error` to NO_ERROR / OPERATION_FAILED. */
void ipc_reply(int sender_socket, DaemonCommands reply_cmd, bool error,
               std::string_view payload = {});

// Server loop options (passed by pointer into pthread entry).
struct IpcServerOptions {
  const char *socket_path = nullptr;
  IpcCommandHandler handler = nullptr;
  DaemonCommands reply_cmd = BREW_RETURN_VALUE;
  bool detach_clients = true; // util always did; daemon should too (no leak)
  const char *tag = "ipc";
  // Optional lifecycle control (nullptr = run forever, existing behaviour):
  //  * running  — the accept loop exits once this goes false.
  //  * server_fd — holds the current listening fd so a restart can shut it
  //    down; accept() then returns and the loop re-listens on a fresh socket.
  std::atomic_bool *running = nullptr;
  std::atomic<int> *server_fd = nullptr;
  // Bounded joinable worker pool size for executing assembled RPC frames while
  // kqueue multiplexes listener + idle/reading client sockets (0 = inline).
  size_t worker_threads = 2;
};

// pthread-compatible entry: arg must be IpcServerOptions* with static lifetime.
void *ipc_server_loop(void *options_ptr);

/** Request a permanent shutdown: clear *running and shut the listener down. */
void ipc_server_stop(IpcServerOptions *opts);

/** Take ownership of *fd (store -1), then shutdown+close it. */
void ipc_release_fd(std::atomic<int> *fd);

/**
 * Take ownership of *fd (store -1), then shutdown+close it. Safe to call
 * concurrently with the accept loop: only one side closes the descriptor.
 */
void ipc_release_listen_fd(std::atomic<int> *fd);

/**
 * Re-create the listening socket (restore service). Shuts the current
 * listener down so the accept loop closes it and re-listens; the loop keeps
 * running. Used after a rest-mode resume, when the old socket may be dead.
 */
void ipc_server_restart(IpcServerOptions *opts);

/**
 * Managed Unix IPC server with symmetric start() / stop() (pthread_join)
 * contract backed by kqueue multiplexing + bounded joinable workers.
 */
class IpcServer final {
public:
  IpcServer(const char *socket_path, IpcCommandHandler handler,
            DaemonCommands reply_cmd, const char *tag = "ipc",
            size_t worker_threads = 2) noexcept;
  ~IpcServer();

  IpcServer(const IpcServer &) = delete;
  IpcServer &operator=(const IpcServer &) = delete;

  bool start() noexcept;
  void stop() noexcept;
  void restart() noexcept;

  bool is_running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }
  bool is_listening() const noexcept {
    return server_fd_.load(std::memory_order_acquire) >= 0;
  }

private:
  mutable std::mutex lifecycle_mutex_;
  std::atomic_bool running_{false};
  std::atomic<int> server_fd_{-1};
  IpcServerOptions opts_{};
  pthread_t thread_{};
  bool started_ = false;
};

} // namespace onion

// Historical name used by daemon/util sources.
using clientArgs = onion::IpcClientArgs;
