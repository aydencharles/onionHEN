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
#include <onion/log.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Shared injectee-side IPC client (crit + util daemons).
//
// Design rules:
//   - One connection object per target (crit vs util). Never flip a flag on a
//     shared singleton — that races MainDaemonSocket / UtilDaemonSocket.
//   - ipc_send_command is serialized with a per-instance mutex (shellui hooks +
//     background threads may share the same singleton).
//   - Implementation lives in the .cpp (not header-only).
//   - JSON string fields are built with cJSON (escape-safe).
// ---------------------------------------------------------------------------

// Logging: the shared LOG_* macros from <onion/log.h>, included above.

// Optional: host may install a notify sink (e.g. shellui bubble). Default: none.
using OnionIpcNotifyFn = void (*)(const char *text);
void onion_ipc_set_notify(OnionIpcNotifyFn fn);

namespace onion {

/** Hard upper bound for any synchronous RPC issued from the ShellUI UI thread. */
inline constexpr int kUiThreadMaxRpcTimeoutMs = 800;

/**
 * Thread-local RAII guard clamping synchronous IPC_Client timeouts on UI/render
 * threads so slow or wedged peers can never trigger SceSysCore watchdog kills.
 */
class UiThreadRpcScope final {
public:
  explicit UiThreadRpcScope(
      int max_timeout_ms = kUiThreadMaxRpcTimeoutMs) noexcept;
  ~UiThreadRpcScope() noexcept;

  UiThreadRpcScope(const UiThreadRpcScope &) = delete;
  UiThreadRpcScope &operator=(const UiThreadRpcScope &) = delete;

  static int current_max_timeout_ms() noexcept;

private:
  int previous_max_timeout_ms_ = -1;
};

} // namespace onion

struct PluginInventoryItem {
  std::string plugin_id;
  std::string version;
  std::string name;
  bool running = false;
  bool auto_start = false;
};

struct SprxInventoryItem {
  std::string id;
  std::string path;
  bool enabled = true;
  bool auto_start = false;
  int priority = 0;
  bool matches_current_target = false;
  bool loaded_for_current_target = false;
  bool configured = true;
  std::string target_summary;
  std::string current_target_title_id;
  std::vector<std::string> dependencies;
};

class IPC_Client {
public:
  /** Dedicated client targeting an explicit socket path (used by tests/probes). */
  IPC_Client(const char *custom_socket_path, bool util_daemon,
             int recv_timeout_ms = 25 * 1000);
  ~IPC_Client();

  IPC_Client(const IPC_Client &) = delete;
  IPC_Client &operator=(const IPC_Client &) = delete;

  // Two true singletons: crit (false) and util (true). Safe to call from
  // concurrent contexts against different targets.
  static IPC_Client &get_instance(bool is_util_daemon);

  bool is_util() const { return util_daemon_; }

  void set_recv_timeout_ms(int ms) {
    recv_timeout_ms_.store(ms, std::memory_order_relaxed);
  }
  int recv_timeout_ms() const {
    return recv_timeout_ms_.load(std::memory_order_relaxed);
  }

  // Low-level transport
  int open_connection(const char *path);
  bool ipc_open_connection();
  bool ipc_open_if_not_connected();
  int ipc_close_connection();
  // recv_timeout_ms < 0 keeps the connection default. A non-negative value
  // applies only to this exchange.
  bool ipc_call_raw(DaemonCommands cmd, std::span<const uint8_t> request,
                    std::vector<uint8_t> &response,
                    IPC_Ret *status_out = nullptr, int recv_timeout_ms = -1);
  bool ipc_send_command(DaemonCommands cmd, std::string &ipc_msg1,
                        std::string ipc_msg2 = "", int recv_timeout_ms = -1);

  // High-level commands
  int get_daemon_pid();
  IPC_Ret toggle_setting(DaemonCommands cmd, bool turn_on);
  void kill_daemon();
  /** Crit Unix IPC: util → restart ShellUI → daemon exit (BREW_SHUTDOWN_STACK). */
  void shutdown_stack();
  void force_kill_pid(int pid);
  IPC_Ret copy_file(std::string src, std::string dest);
  IPC_Ret launch_payload(std::string payload_path, std::string tid);
  bool game_ver_from_tid(std::string tid, std::string &out_ver);
  bool remount(const char *src, const char *dest);
  bool get_game_cheats(const std::string &tid, std::string &out_json,
                       const std::string &mode, int pid = 0, int appid = 0,
                       const std::string &process = {}, uint64_t generation = 0);
  bool toggle_game_cheat(const std::string &session_id,
                         const std::string &cheat_key, bool enabled,
                         std::string &cheat_status);
  bool list_patch_games(std::string &out_json);
  bool get_game_patches(const std::string &tid, std::string &out_json,
                        const std::string &mode, int pid = 0, int appid = 0,
                        const std::string &process = {}, uint64_t generation = 0);
  bool set_game_patch(const std::string &tid, const std::string &patch_key,
                      bool enabled, std::string &patch_status, int pid = 0,
                      int appid = 0, const std::string &process = {},
                      uint64_t generation = 0);
  bool compile_launch_patches(const std::string &tid,
                              const std::string &process,
                              std::string &out_json);
  bool sync_target_patches(const std::string &request_json,
                           std::string &out_json);
  bool toggle_target_patch(const std::string &request_json,
                           std::string &out_json);
  bool clear_target_patches(int pid, const std::string &tid);
  bool download_cheats(const char *catalog, const char *mirror,
                       std::string &out);
  bool cheat_sync_status(std::string &out);
  bool cancel_cheat_sync(uint32_t task_id, std::string &out);
  void reload_daemon_settings();
  bool update_settings(
      const std::vector<std::pair<std::string, std::string>> &changes);
  bool launch_elfldr();
  bool set_fan_threshold(int temp, bool enabled);
  /** Crit: inject ShellUI toolbox (BREW_ENABLE_TOOLBOX). */
  bool enable_toolbox();
  bool list_plugins(std::vector<PluginInventoryItem> &plugins);
  bool start_plugin(const std::string &plugin_id);
  bool stop_plugin(const std::string &plugin_id);
  bool reload_plugin(const std::string &plugin_id);
  bool delete_plugin(const std::string &plugin_id);
  bool set_plugin_auto_start(const std::string &plugin_id, bool enabled);
  bool list_sprx(std::vector<SprxInventoryItem> &sprx);
  bool load_sprx(const std::string &id, std::string *error_out = nullptr);
  bool reload_sprx(std::string *error_out = nullptr);
  bool set_sprx_enabled(const std::string &id, bool enabled);
  bool set_sprx_auto_start(const std::string &id, bool auto_start);
  bool bind_sprx_target(const std::string &id, const std::string &scope,
                        std::string *error_out = nullptr);
  /** Removes the catalog entry; it does not delete or unload the SPRX file. */
  bool delete_sprx(const std::string &id, std::string *error_out = nullptr);

  // Kept for call-site readability (matches historical public field).
  // Prefer is_util(); do not reassign after construction.
  const bool util_daemon;

private:
  static constexpr size_t kMaxIdlePooledSockets = 4;

  explicit IPC_Client(bool util_daemon, int recv_timeout_ms);

  bool util_daemon_;
  std::string socket_path_override_;
  std::atomic<int> recv_timeout_ms_;
  std::atomic<uint32_t> next_request_id_{1};
  mutable std::mutex pool_mu_;
  std::vector<int> idle_sockets_;

  const char *socket_path() const;
  static bool idle_socket_healthy(int socket_fd) noexcept;
  int checkout_socket(bool &reused_from_pool);
  void checkin_socket(int socket_fd) noexcept;
  int resolve_timeout_ms(int requested_timeout_ms) const noexcept;
  bool require_util(const char *what) const;
  bool require_crit(const char *what) const;
  bool plugin_operation(DaemonCommands command,
                        const std::string &plugin_id);
  bool sprx_operation(DaemonCommands command, const std::string &id,
                      bool enabled = false, const std::string &scope = {},
                      std::string *error_out = nullptr);

  uint32_t next_request_id() noexcept;
  static bool send_request_on_socket(int socket_fd, DaemonCommands cmd,
                                     uint32_t request_id,
                                     std::span<const uint8_t> payload,
                                     int send_timeout_ms);
  IPC_Ret recv_response_on_socket(int socket_fd, uint32_t expected_request_id,
                                  std::vector<uint8_t> &payload_out,
                                  bool *matched_request_out,
                                  int effective_timeout_ms);
};
