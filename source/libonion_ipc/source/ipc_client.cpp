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

#include <onion/ipc_client.hpp>
#include <onion/ipc_server.hpp>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "onion_cjson.hpp"

namespace {

OnionIpcNotifyFn g_notify = nullptr;
thread_local int g_ui_thread_max_timeout_ms = -1;


std::string json_object_str(cJSON *j) {
  return onion_cjson::print_owned(j);
}

std::string json_kv_string(const char *k1, const char *v1) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, k1, v1 ? v1 : "");
  return json_object_str(j);
}

std::string json_kv_string2(const char *k1, const char *v1, const char *k2,
                            const char *v2) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, k1, v1 ? v1 : "");
  cJSON_AddStringToObject(j, k2, v2 ? v2 : "");
  return json_object_str(j);
}

std::string json_kv_number(const char *key, double value) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, key, value);
  return json_object_str(j);
}

void maybe_notify(const char *text) {
  if (g_notify && text) {
    g_notify(text);
  }
}

} // namespace

void onion_ipc_set_notify(OnionIpcNotifyFn fn) { g_notify = fn; }

namespace onion {

UiThreadRpcScope::UiThreadRpcScope(int max_timeout_ms) noexcept
    : previous_max_timeout_ms_(g_ui_thread_max_timeout_ms) {
  if (max_timeout_ms > 0 &&
      (g_ui_thread_max_timeout_ms <= 0 ||
       max_timeout_ms < g_ui_thread_max_timeout_ms)) {
    g_ui_thread_max_timeout_ms = max_timeout_ms;
  }
}

UiThreadRpcScope::~UiThreadRpcScope() noexcept {
  g_ui_thread_max_timeout_ms = previous_max_timeout_ms_;
}

int UiThreadRpcScope::current_max_timeout_ms() noexcept {
  return g_ui_thread_max_timeout_ms;
}

} // namespace onion

IPC_Client::IPC_Client(bool util_daemon, int recv_timeout_ms)
    : util_daemon(util_daemon), util_daemon_(util_daemon),
      recv_timeout_ms_(recv_timeout_ms) {}

IPC_Client::IPC_Client(const char *custom_socket_path, bool util_daemon,
                       int recv_timeout_ms)
    : util_daemon(util_daemon), util_daemon_(util_daemon),
      socket_path_override_(custom_socket_path ? custom_socket_path : ""),
      recv_timeout_ms_(recv_timeout_ms) {}

IPC_Client::~IPC_Client() { ipc_close_connection(); }

IPC_Client &IPC_Client::get_instance(bool is_util_daemon) {
  // Independent lifetimes and connection pools — zero single-socket HOL lock.
  static IPC_Client crit(/*util=*/false, /*timeout_ms=*/25 * 1000);
  static IPC_Client util(/*util=*/true, /*timeout_ms=*/25 * 1000);
  return is_util_daemon ? util : crit;
}

const char *IPC_Client::socket_path() const {
  if (!socket_path_override_.empty()) {
    return socket_path_override_.c_str();
  }
  return util_daemon_ ? UTIL_IPC_SOC : CRIT_IPC_SOC;
}

bool IPC_Client::idle_socket_healthy(int socket_fd) noexcept {
  if (socket_fd < 0) {
    return false;
  }
  struct pollfd pfd {};
  pfd.fd = socket_fd;
  pfd.events = POLLIN;
  for (;;) {
    const int rc = poll(&pfd, 1, 0);
    if (rc < 0 && errno == EINTR) {
      continue;
    }
    /* On an idle request-response lane, any pending POLLIN, POLLHUP, POLLERR,
     * or POLLNVAL means peer EOF/disconnect or desynchronized leftover bytes. */
    return rc == 0 &&
           (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0;
  }
}

int IPC_Client::checkout_socket(bool &reused_from_pool) {
  reused_from_pool = false;
  for (;;) {
    int candidate = -1;
    {
      std::lock_guard<std::mutex> lock(pool_mu_);
      if (!idle_sockets_.empty()) {
        candidate = idle_sockets_.back();
        idle_sockets_.pop_back();
      }
    }
    if (candidate < 0) {
      break;
    }
    if (idle_socket_healthy(candidate)) {
      reused_from_pool = true;
      return candidate;
    }
    LOG_DEBUG("Dropping stale/desynchronized %s pooled IPC socket fd=%d",
              util_daemon_ ? "util" : "crit", candidate);
    close(candidate);
  }
  return open_connection(socket_path());
}

void IPC_Client::checkin_socket(int socket_fd) noexcept {
  if (socket_fd < 0) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(pool_mu_);
    if (idle_sockets_.size() < kMaxIdlePooledSockets) {
      idle_sockets_.push_back(socket_fd);
      return;
    }
  }
  close(socket_fd);
}

int IPC_Client::resolve_timeout_ms(int requested_timeout_ms) const noexcept {
  int ms = requested_timeout_ms >= 0
               ? requested_timeout_ms
               : recv_timeout_ms_.load(std::memory_order_relaxed);
  const int ui_cap = onion::UiThreadRpcScope::current_max_timeout_ms();
  if (ui_cap > 0 && (ms <= 0 || ms > ui_cap)) {
    ms = ui_cap;
  }
  return ms;
}

bool IPC_Client::require_util(const char *what) const {
  if (util_daemon_) {
    return true;
  }
  LOG_DEBUG("%s: command is util-only", what);
  return false;
}

bool IPC_Client::require_crit(const char *what) const {
  if (!util_daemon_) {
    return true;
  }
  LOG_DEBUG("%s: command is crit-only", what);
  return false;
}

int IPC_Client::open_connection(const char *path) {
  const int soc = onion::ipc_unix_connect(path);
  if (soc < 0) {
    LOG_ERROR("Failed to connect to %s: %s", path, strerror(errno));
    return -1;
  }
  return soc;
}

bool IPC_Client::ipc_open_connection() {
  (void)ipc_close_connection();
  const int fd = open_connection(socket_path());
  if (fd < 0) {
    return false;
  }
  checkin_socket(fd);
  return true;
}

bool IPC_Client::ipc_open_if_not_connected() {
  bool reused = false;
  const int fd = checkout_socket(reused);
  if (fd < 0) {
    return false;
  }
  checkin_socket(fd);
  return true;
}

uint32_t IPC_Client::next_request_id() noexcept {
  uint32_t id = next_request_id_.fetch_add(1, std::memory_order_relaxed);
  if (id == 0) {
    id = next_request_id_.fetch_add(1, std::memory_order_relaxed);
  }
  return id;
}

bool IPC_Client::send_request_on_socket(int socket_fd, DaemonCommands cmd,
                                        uint32_t request_id,
                                        std::span<const uint8_t> payload,
                                        int send_timeout_ms) {
  if (socket_fd < 0 || payload.size() > onion::wire::kMaxDaemonPayloadSize) {
    return false;
  }
  if (send_timeout_ms > 0) {
    struct timeval tv {};
    tv.tv_sec = send_timeout_ms / 1000;
    tv.tv_usec = (send_timeout_ms % 1000) * 1000;
    (void)setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }
  onion::wire::FrameHeader header{};
  header.channel = onion::wire::Channel::DaemonRpc;
  header.command = static_cast<uint32_t>(cmd);
  header.request_id = request_id;
  header.status = 0;
  header.payload_size = static_cast<uint32_t>(payload.size());
  const bool ok = onion::ipc_send_frame(socket_fd, header, payload);
  if (!ok) {
    LOG_ERROR("IPCSendData failed: %s", strerror(errno));
  } else {
    LOG_DEBUG("IPCSendData sent cmd=0x%X req=%u bytes=%zu fd=%d",
              static_cast<unsigned>(cmd), request_id, payload.size(),
              socket_fd);
  }
  return ok;
}

IPC_Ret IPC_Client::recv_response_on_socket(int socket_fd,
                                            uint32_t expected_request_id,
                                            std::vector<uint8_t> &payload_out,
                                            bool *matched_request_out,
                                            int effective_timeout_ms) {
  payload_out.clear();
  if (matched_request_out) {
    *matched_request_out = false;
  }
  if (socket_fd < 0) {
    return IPC_Ret::INVALID;
  }

  struct timeval tv {};
  tv.tv_sec = effective_timeout_ms / 1000;
  tv.tv_usec = (effective_timeout_ms % 1000) * 1000;
  if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
    return IPC_Ret::INVALID;
  }

  LOG_DEBUG("Waiting for daemon response (%s, req=%u, fd=%d, timeout=%dms)...",
            util_daemon_ ? "util" : "crit", expected_request_id, socket_fd,
            effective_timeout_ms);
  onion::wire::FrameHeader header{};
  if (!onion::ipc_recv_frame(socket_fd, onion::wire::Channel::DaemonRpc,
                             onion::wire::kMaxDaemonPayloadSize, header,
                             payload_out)) {
    LOG_ERROR("recv failed or invalid frame (req=%u fd=%d): %s",
              expected_request_id, socket_fd, strerror(errno));
    payload_out.clear();
    return IPC_Ret::INVALID;
  }
  if (header.request_id != expected_request_id) {
    LOG_ERROR("IPC request_id mismatch: got %u expected %u (fd=%d)",
              header.request_id, expected_request_id, socket_fd);
    payload_out.clear();
    return IPC_Ret::INVALID;
  }

  if (matched_request_out) {
    *matched_request_out = true;
  }
  const auto status = static_cast<IPC_Ret>(header.status);
  if (status != IPC_Ret::NO_ERROR) {
    LOG_ERROR("Daemon returned an error: %d (%zu bytes)", header.status,
              payload_out.size());
  } else {
    LOG_DEBUG("Daemon IPC reply ok (%zu bytes)", payload_out.size());
  }
  return status;
}

int IPC_Client::ipc_close_connection() {
  std::vector<int> to_close;
  {
    std::lock_guard<std::mutex> lock(pool_mu_);
    to_close.swap(idle_sockets_);
  }
  if (to_close.empty()) {
    return -1;
  }
  for (int fd : to_close) {
    if (fd >= 0) {
      close(fd);
    }
  }
  return 0;
}

bool IPC_Client::ipc_call_raw(DaemonCommands cmd,
                              std::span<const uint8_t> request,
                              std::vector<uint8_t> &response,
                              IPC_Ret *status_out, int recv_timeout_ms) {
  response.clear();
  if (status_out) {
    *status_out = IPC_Ret::INVALID;
  }

  const int effective_timeout_ms = resolve_timeout_ms(recv_timeout_ms);
  LOG_DEBUG("Sending command to %s daemon: 0x%X (%zu bytes, timeout=%dms)",
            util_daemon_ ? "util" : "crit", static_cast<unsigned>(cmd),
            request.size(), effective_timeout_ms);

  bool reused_from_pool = false;
  int lane_fd = checkout_socket(reused_from_pool);
  if (lane_fd < 0) {
    LOG_ERROR("Failed to open connection to daemon");
    return false;
  }

  const uint32_t request_id = next_request_id();
  if (!send_request_on_socket(lane_fd, cmd, request_id, request,
                              effective_timeout_ms)) {
    close(lane_fd);
    lane_fd = -1;
    if (!reused_from_pool) {
      LOG_ERROR("Failed to send message to daemon");
      maybe_notify("Failed to send message to daemon");
      return false;
    }
    lane_fd = open_connection(socket_path());
    if (lane_fd < 0 ||
        !send_request_on_socket(lane_fd, cmd, request_id, request,
                                effective_timeout_ms)) {
      if (lane_fd >= 0) {
        close(lane_fd);
      }
      LOG_ERROR("Failed to send message to daemon after reconnect");
      maybe_notify("Failed to send message to daemon");
      return false;
    }
    LOG_DEBUG("Reconnected %s IPC lane after stale send failure",
              util_daemon_ ? "util" : "crit");
  }

  if (cmd == BREW_KILL_DAEMON || cmd == BREW_SHUTDOWN_STACK) {
    LOG_DEBUG("Daemon teardown cmd 0x%X sent", static_cast<unsigned>(cmd));
    close(lane_fd);
    if (status_out) {
      *status_out = IPC_Ret::NO_ERROR;
    }
    return true;
  }

  bool matched_request = false;
  const IPC_Ret status = recv_response_on_socket(
      lane_fd, request_id, response, &matched_request, effective_timeout_ms);
  if (status_out) {
    *status_out = status;
  }
  if (!matched_request) {
    /* Never return a timed-out or desynced socket to the idle pool. */
    close(lane_fd);
    response.clear();
    return false;
  }

  checkin_socket(lane_fd);

  if (status == IPC_Ret::NO_ERROR) {
    LOG_DEBUG("Daemon reply status for command 0x%X: NO_ERROR",
              static_cast<unsigned>(cmd));
    return true;
  }
  LOG_ERROR("[Daemon] Daemon returned status=%d for cmd=0x%X",
            static_cast<int>(status), static_cast<unsigned>(cmd));
  return false;
}

bool IPC_Client::ipc_send_command(DaemonCommands cmd, std::string &ipc_msg1,
                                  std::string ipc_msg2, int recv_timeout_ms) {
  std::string payload;
  if (cmd == BREW_REMOUNT_FOLDER) {
    payload = json_kv_string2("mount_src", ipc_msg1.c_str(), "mount_dest",
                              ipc_msg2.c_str());
  } else {
    payload = std::move(ipc_msg2);
  }

  std::vector<uint8_t> raw_reply;
  IPC_Ret status = IPC_Ret::INVALID;
  const bool ok = ipc_call_raw(
      cmd,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(payload.data()), payload.size()),
      raw_reply, &status, recv_timeout_ms);
  if (ok) {
    ipc_msg1.assign(reinterpret_cast<const char *>(raw_reply.data()),
                    raw_reply.size());
    return true;
  }
  if (!raw_reply.empty()) {
    ipc_msg1.assign(reinterpret_cast<const char *>(raw_reply.data()),
                    raw_reply.size());
  }
  return false;
}

int IPC_Client::get_daemon_pid() {
  std::string ipc_msg;
  if (!ipc_send_command(util_daemon_ ? BREW_UTIL_DAEMON_PID : BREW_DAEMON_PID,
                        ipc_msg)) {
    LOG_ERROR("Failed to get daemon pid");
    return -1;
  }
  LOG_DEBUG("Daemon pid: %s", ipc_msg.c_str());
  return atoi(ipc_msg.c_str());
}

IPC_Ret IPC_Client::toggle_setting(DaemonCommands cmd, bool turn_on) {
  std::string ipc_msg;
  std::string json = json_kv_number("toggle", turn_on ? 1 : 0);
  if (!ipc_send_command(cmd, ipc_msg, json)) {
    LOG_ERROR("Failed to toggle setting 0x%X (%d)", cmd, cmd);
    return IPC_Ret::OPERATION_FAILED;
  }
  LOG_DEBUG("Setting 0x%X (%d) toggled", cmd, cmd);
  return IPC_Ret::NO_ERROR;
}

void IPC_Client::kill_daemon() {
  std::string ipc_msg;
  ipc_send_command(BREW_KILL_DAEMON, ipc_msg);
}

void IPC_Client::shutdown_stack() {
  if (!require_crit("shutdown_stack")) {
    return;
  }
  std::string ipc_msg;
  ipc_send_command(BREW_SHUTDOWN_STACK, ipc_msg);
}

void IPC_Client::force_kill_pid(int pid) {
  if (!require_crit("force_kill_pid")) {
    return;
  }
  /* Never ask daemon to kill 0/1 — TerminateProcess(1) stalls ShellUI ~25s. */
  if (pid <= 1) {
    LOG_ERROR("force_kill_pid: refusing invalid/system pid=%d", pid);
    return;
  }
  std::string ipc_msg;
  cJSON *j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "pid", pid);
  std::string json = json_object_str(j);
  ipc_send_command(BREW_FORCE_KILL_PID, ipc_msg, json);
}

IPC_Ret IPC_Client::copy_file(std::string src, std::string dest) {
  if (!require_crit("copy_file")) {
    return IPC_Ret::INVALID;
  }
  std::string ipc_msg;
  std::string json =
      json_kv_string2("path", src.c_str(), "dest", dest.c_str());
  if (!ipc_send_command(BREW_COPY_FILE, ipc_msg, json)) {
    LOG_ERROR("Failed to copy file");
    return IPC_Ret::OPERATION_FAILED;
  }
  return IPC_Ret::NO_ERROR;
}

IPC_Ret IPC_Client::launch_payload(std::string payload_path, std::string tid) {
  if (!require_util("launch_payload")) {
    return IPC_Ret::INVALID;
  }
  std::string ipc_msg;
  std::string json = json_kv_string2("payload_path", payload_path.c_str(),
                                     "title_id", tid.c_str());
  if (!ipc_send_command(BREW_UTIL_LAUNCH_PAYLOAD, ipc_msg, json)) {
    LOG_ERROR("Failed to launch payload");
    return IPC_Ret::OPERATION_FAILED;
  }
  return IPC_Ret::NO_ERROR;
}

bool IPC_Client::game_ver_from_tid(std::string tid, std::string &out_ver) {
  if (!require_util("game_ver_from_tid")) {
    return false;
  }
  std::string json = json_kv_string("tid", tid.c_str());
  if (!ipc_send_command(BREW_UTIL_GET_GAME_VER, out_ver, json)) {
    LOG_ERROR("Failed to get game name from tid");
    return false;
  }
  return true;
}

bool IPC_Client::remount(const char *src, const char *dest) {
  if (!require_crit("remount")) {
    return false;
  }
  std::string in = src ? src : "";
  if (!ipc_send_command(BREW_REMOUNT_FOLDER, in, dest ? dest : "")) {
    LOG_ERROR("Failed to remount %s to %s", src, dest);
    return false;
  }
  return true;
}

bool IPC_Client::get_game_cheats(const std::string &tid, std::string &cheats,
                                 const std::string &mode, int pid, int appid,
                                 const std::string &process,
                                 uint64_t generation) {
  if (!require_util("get_game_cheats")) {
    return false;
  }
  cJSON *request = cJSON_CreateObject();
  cJSON_AddStringToObject(request, "tid", tid.c_str());
  cJSON_AddStringToObject(request, "mode", mode.c_str());
  if (pid > 0) {
    cJSON_AddNumberToObject(request, "pid", pid);
  }
  if (appid > 0) {
    cJSON_AddNumberToObject(request, "appid", appid);
  }
  if (!process.empty()) {
    cJSON_AddStringToObject(request, "process", process.c_str());
  }
  if (generation != 0) {
    cJSON_AddStringToObject(request, "generation",
                            std::to_string(generation).c_str());
  }
  std::string json = json_object_str(request);
  /* This runs on the ShellUI manifest thread. Two 25 s waits there get
   * SceShellUI killed on 4.03. One short exchange is enough for a directory
   * scan; a stuck param.json read must not hold the UI thread. */
  constexpr int kCheatListTimeoutMs = 5000;
  if (!ipc_send_command(BREW_UTIL_GET_GAME_CHEAT, cheats, json,
                        kCheatListTimeoutMs)) {
    LOG_ERROR("Failed to get cheats for %s", tid.c_str());
    return false;
  }
  return true;
}

bool IPC_Client::toggle_game_cheat(const std::string &session_id,
                                   const std::string &cheat_key, bool enabled,
                                   std::string &cheat_status) {
  if (!require_util("toggle_game_cheat")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "session_id", session_id.c_str());
  cJSON_AddStringToObject(j, "cheat_key", cheat_key.c_str());
  cJSON_AddBoolToObject(j, "enabled", enabled);
  std::string json = json_object_str(j);
  if (!ipc_send_command(BREW_UTIL_TOGGLE_CHEAT, cheat_status, json)) {
    LOG_ERROR("Failed to toggle cheat key %s", cheat_key.c_str());
    return false;
  }
  return true;
}

bool IPC_Client::list_patch_games(std::string &out_path) {
  if (!require_util("list_patch_games")) {
    return false;
  }
  constexpr int kPatchListTimeoutMs = 5000;
  if (!ipc_send_command(BREW_UTIL_LIST_PATCH_GAMES, out_path, {},
                        kPatchListTimeoutMs)) {
    LOG_ERROR("Failed to list installed XML patch games");
    return false;
  }
  return true;
}

bool IPC_Client::get_game_patches(const std::string &tid, std::string &out_path,
                                  const std::string &mode, int pid, int appid,
                                  const std::string &process,
                                  uint64_t generation) {
  if (!require_util("get_game_patches")) {
    return false;
  }
  cJSON *request = cJSON_CreateObject();
  cJSON_AddStringToObject(request, "tid", tid.c_str());
  cJSON_AddStringToObject(request, "mode", mode.c_str());
  if (pid > 0) {
    cJSON_AddNumberToObject(request, "pid", pid);
  }
  if (appid > 0) {
    cJSON_AddNumberToObject(request, "appid", appid);
  }
  if (!process.empty()) {
    cJSON_AddStringToObject(request, "process", process.c_str());
  }
  if (generation != 0) {
    cJSON_AddStringToObject(request, "generation",
                            std::to_string(generation).c_str());
  }
  std::string json = json_object_str(request);
  constexpr int kPatchListTimeoutMs = 5000;
  if (!ipc_send_command(BREW_UTIL_GET_GAME_PATCHES, out_path, json,
                        kPatchListTimeoutMs)) {
    LOG_ERROR("Failed to get XML patches for %s", tid.c_str());
    return false;
  }
  return true;
}

bool IPC_Client::set_game_patch(const std::string &tid,
                                const std::string &patch_key, bool enabled,
                                std::string &patch_status, int pid, int appid,
                                const std::string &process, uint64_t generation) {
  if (!require_util("set_game_patch")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "tid", tid.c_str());
  cJSON_AddStringToObject(j, "patch_key", patch_key.c_str());
  cJSON_AddBoolToObject(j, "enabled", enabled);
  if (pid > 0) {
    cJSON_AddNumberToObject(j, "pid", pid);
  }
  if (appid > 0) {
    cJSON_AddNumberToObject(j, "appid", appid);
  }
  if (!process.empty()) {
    cJSON_AddStringToObject(j, "process", process.c_str());
  }
  if (generation != 0) {
    cJSON_AddStringToObject(j, "generation",
                            std::to_string(generation).c_str());
  }
  std::string json = json_object_str(j);
  if (!ipc_send_command(BREW_UTIL_SET_GAME_PATCH, patch_status, json)) {
    LOG_ERROR("Failed to set XML patch '%s' for %s", patch_key.c_str(),
              tid.c_str());
    return false;
  }
  return true;
}

bool IPC_Client::compile_launch_patches(const std::string &tid,
                                        const std::string &process,
                                        std::string &out_json) {
  if (!require_util("compile_launch_patches")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "tid", tid.c_str());
  if (!process.empty()) {
    cJSON_AddStringToObject(j, "process", process.c_str());
  }
  std::string json = json_object_str(j);
  constexpr int kCompileTimeoutMs = 2000;
  if (!ipc_send_command(BREW_UTIL_COMPILE_LAUNCH_PATCHES, out_json, json,
                        kCompileTimeoutMs)) {
    LOG_WARN("compile_launch_patches IPC failed for %s", tid.c_str());
    return false;
  }
  return true;
}

bool IPC_Client::sync_target_patches(const std::string &request_json,
                                     std::string &out_json) {
  if (!require_crit("sync_target_patches")) {
    return false;
  }
  constexpr int kSyncTimeoutMs = 5000;
  return ipc_send_command(BREW_TARGET_PATCH_SYNC, out_json, request_json,
                          kSyncTimeoutMs);
}

bool IPC_Client::toggle_target_patch(const std::string &request_json,
                                     std::string &out_json) {
  if (!require_crit("toggle_target_patch")) {
    return false;
  }
  constexpr int kToggleTimeoutMs = 6000;
  return ipc_send_command(BREW_TARGET_PATCH_TOGGLE, out_json, request_json,
                          kToggleTimeoutMs);
}

bool IPC_Client::clear_target_patches(int pid, const std::string &tid) {
  if (!require_crit("clear_target_patches")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "pid", pid);
  cJSON_AddStringToObject(j, "tid", tid.c_str());
  std::string json = json_object_str(j);
  std::string out;
  constexpr int kClearTimeoutMs = 2000;
  return ipc_send_command(BREW_TARGET_PATCH_CLEAR, out, json, kClearTimeoutMs);
}

bool IPC_Client::download_cheats(const char *catalog, const char *mirror,
                                 std::string &out) {
  if (!require_util("download_cheats")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  if (catalog && catalog[0]) {
    cJSON_AddStringToObject(j, "catalog", catalog);
  }
  if (mirror && mirror[0]) {
    cJSON_AddStringToObject(j, "mirror", mirror);
  }
  std::string json = json_object_str(j);
  if (!ipc_send_command(BREW_UTIL_DOWNLOAD_CHEATS, out, json)) {
    LOG_ERROR("Failed to start cheat catalog download");
    return false;
  }
  return true;
}

bool IPC_Client::cheat_sync_status(std::string &out) {
  if (!require_util("cheat_sync_status")) {
    return false;
  }
  if (!ipc_send_command(BREW_UTIL_CHEAT_SYNC_STATUS, out)) {
    LOG_ERROR("Failed to query cheat sync status");
    return false;
  }
  return true;
}

bool IPC_Client::cancel_cheat_sync(uint32_t task_id, std::string &out) {
  if (!require_util("cancel_cheat_sync")) {
    return false;
  }
  if (!ipc_send_command(BREW_UTIL_CANCEL_CHEAT_SYNC, out,
                        json_kv_number("task_id", task_id))) {
    LOG_ERROR("Failed to cancel cheat sync");
    return false;
  }
  return true;
}

void IPC_Client::reload_daemon_settings() {
  std::string ipc_msg;
  if (!ipc_send_command(BREW_RELOAD_SETTINGS, ipc_msg)) {
    LOG_ERROR("Failed to reload daemon settings");
  } else {
    LOG_DEBUG("Daemon settings reloaded successfully");
  }
}

bool IPC_Client::update_settings(
    const std::vector<std::pair<std::string, std::string>> &changes) {
  if (!require_crit("update_settings")) {
    return false;
  }
  if (changes.empty()) {
    return true;
  }
  cJSON *root = cJSON_CreateObject();
  cJSON *ch = cJSON_AddObjectToObject(root, "changes");
  for (const auto &kv : changes) {
    cJSON_AddStringToObject(ch, kv.first.c_str(), kv.second.c_str());
  }
  std::string json = json_object_str(root);
  std::string ipc_msg;
  if (!ipc_send_command(BREW_UPDATE_SETTINGS, ipc_msg, json)) {
    LOG_ERROR("Failed to commit settings update via daemon");
    return false;
  }
  return true;
}

bool IPC_Client::launch_elfldr() {
  LOG_WARN("launch_elfldr: unsupported "
              "(embedded 9020 is bootstrapper-managed)");
  return false;
}

bool IPC_Client::set_fan_threshold(int temp, bool enabled) {
  if (!require_crit("set_fan_threshold")) {
    return false;
  }
  cJSON *j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "speed", temp);
  cJSON_AddNumberToObject(j, "enabled", enabled ? 1 : 0);
  std::string json = json_object_str(j);
  std::string ipc_msg;
  if (!ipc_send_command(BREW_ADJUST_FAN_SPEED, ipc_msg, json)) {
    LOG_ERROR("Failed to adjust fan speed");
    return false;
  }
  return true;
}


bool IPC_Client::enable_toolbox() {
  if (!require_crit("enable_toolbox")) {
    return false;
  }
  std::string ipc_msg;
  if (!ipc_send_command(BREW_ENABLE_TOOLBOX, ipc_msg)) {
    LOG_ERROR("enable_toolbox failed");
    return false;
  }
  return true;
}

bool IPC_Client::list_plugins(std::vector<PluginInventoryItem> &plugins) {
  if (!require_crit("list_plugins")) return false;
  plugins.clear();
  std::string response;
  if (!ipc_send_command(BREW_PLUGIN_LIST, response))
    return false;

  onion_cjson::Root root(response);
  cJSON *items = root ? onion_cjson::item(root.get(), "plugins") : nullptr;
  if (!cJSON_IsArray(items)) return false;
  cJSON *item = nullptr;
  cJSON_ArrayForEach(item, items) {
    const char *plugin_id = onion_cjson::string_item(item, "id");
    const char *version = onion_cjson::string_item(item, "version");
    const char *name = onion_cjson::string_item(item, "name");
    if (!plugin_id || !version || !name) return false;
    plugins.push_back({plugin_id, version, name,
                       onion_cjson::bool_item(item, "running"),
                       onion_cjson::bool_item(item, "auto_start")});
  }
  return true;
}

bool IPC_Client::plugin_operation(DaemonCommands command,
                                  const std::string &plugin_id) {
  if (!require_crit("plugin_operation")) return false;
  std::string response;
  return ipc_send_command(command, response,
                          json_kv_string("plugin_id", plugin_id.c_str()));
}

bool IPC_Client::start_plugin(const std::string &plugin_id) {
  return plugin_operation(BREW_PLUGIN_START, plugin_id);
}

bool IPC_Client::stop_plugin(const std::string &plugin_id) {
  return plugin_operation(BREW_PLUGIN_STOP, plugin_id);
}

bool IPC_Client::reload_plugin(const std::string &plugin_id) {
  return plugin_operation(BREW_PLUGIN_RELOAD, plugin_id);
}

bool IPC_Client::delete_plugin(const std::string &plugin_id) {
  return plugin_operation(BREW_PLUGIN_DELETE, plugin_id);
}

bool IPC_Client::set_plugin_auto_start(const std::string &plugin_id, bool enabled) {
  if (!require_crit("set_plugin_auto_start")) return false;
  cJSON *request = cJSON_CreateObject();
  cJSON_AddStringToObject(request, "plugin_id", plugin_id.c_str());
  cJSON_AddBoolToObject(request, "enabled", enabled);
  std::string response;
  return ipc_send_command(BREW_PLUGIN_SET_AUTO_START, response,
                          json_object_str(request));
}

bool IPC_Client::list_sprx(std::vector<SprxInventoryItem> &sprx) {
  if (!require_crit("list_sprx")) return false;
  sprx.clear();
  std::string response;
  if (!ipc_send_command(BREW_SPRX_LIST, response))
    return false;
  onion_cjson::Root root(response);
  cJSON *items = root ? onion_cjson::item(root.get(), "sprx") : nullptr;
  if (!cJSON_IsArray(items)) return false;
  cJSON *item = nullptr;
  cJSON_ArrayForEach(item, items) {
    const char *id = onion_cjson::string_item(item, "id");
    const char *path = onion_cjson::string_item(item, "path");
    if (!id || !path) return false;
    SprxInventoryItem entry;
    entry.id = id;
    entry.path = path;
    entry.enabled = onion_cjson::bool_item(item, "enabled");
    entry.auto_start = onion_cjson::bool_item(item, "auto_start");
    entry.priority = onion_cjson::int_item(item, "priority", 0);
    entry.matches_current_target =
        onion_cjson::bool_item(item, "matches_current_target");
    entry.loaded_for_current_target =
        onion_cjson::bool_item(item, "loaded_for_current_target");
    entry.configured = onion_cjson::bool_item(item, "configured", true);
    if (const char *summary = onion_cjson::string_item(item, "target_summary"))
      entry.target_summary = summary;
    if (const char *current =
            onion_cjson::string_item(item, "current_target_title_id"))
      entry.current_target_title_id = current;
    if (cJSON *deps = onion_cjson::item(item, "dependencies");
        cJSON_IsArray(deps)) {
      cJSON *dep = nullptr;
      cJSON_ArrayForEach(dep, deps) {
        if (const char *dep_id = onion_cjson::string_value(dep);
            dep_id && *dep_id)
          entry.dependencies.emplace_back(dep_id);
      }
    }
    sprx.push_back(std::move(entry));
  }
  return true;
}

bool IPC_Client::sprx_operation(DaemonCommands command, const std::string &id,
                                bool enabled, const std::string &scope,
                                std::string *error_out) {
  if (!require_crit("sprx_operation")) return false;
  if (command == BREW_SPRX_RELOAD) {
    std::string response;
    const bool ok = ipc_send_command(command, response);
    if (!ok && error_out)
      *error_out = response;
    return ok;
  }
  cJSON *request = cJSON_CreateObject();
  if (!id.empty())
    cJSON_AddStringToObject(request, "id", id.c_str());
  if (command == BREW_SPRX_SET_ENABLED || command == BREW_SPRX_SET_AUTO_START)
    cJSON_AddBoolToObject(request, "enabled", enabled);
  if (command == BREW_SPRX_BIND_TARGET)
    cJSON_AddStringToObject(request, "scope", scope.c_str());
  std::string response;
  const bool ok = ipc_send_command(command, response, json_object_str(request));
  if (!ok && error_out)
    *error_out = response;
  return ok;
}

bool IPC_Client::load_sprx(const std::string &id, std::string *error_out) {
  return sprx_operation(BREW_SPRX_LOAD, id, false, {}, error_out);
}

bool IPC_Client::reload_sprx(std::string *error_out) {
  return sprx_operation(BREW_SPRX_RELOAD, {}, false, {}, error_out);
}

bool IPC_Client::set_sprx_enabled(const std::string &id, bool enabled) {
  return sprx_operation(BREW_SPRX_SET_ENABLED, id, enabled);
}

bool IPC_Client::set_sprx_auto_start(const std::string &id, bool auto_start) {
  return sprx_operation(BREW_SPRX_SET_AUTO_START, id, auto_start);
}

bool IPC_Client::bind_sprx_target(const std::string &id, const std::string &scope,
                                  std::string *error_out) {
  return sprx_operation(BREW_SPRX_BIND_TARGET, id, false, scope, error_out);
}

bool IPC_Client::delete_sprx(const std::string &id, std::string *error_out) {
  return sprx_operation(BREW_SPRX_DELETE, id, false, {}, error_out);
}
