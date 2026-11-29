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
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Shared injectee-side IPC client (crit + util daemons).
//
// Design rules:
//   - One connection object per target (crit vs util). Never flip a flag on a
//     shared singleton — that races MainDaemonSocket / UtilDaemonSocket.
//   - IPCSendCommand is serialized with a per-instance mutex (shellui hooks +
//     background threads may share the same singleton).
//   - Implementation lives in the .cpp (not header-only).
//   - JSON string fields are built with cJSON (escape-safe).
// ---------------------------------------------------------------------------

// Logging: the shared LOG_* macros from <onion/log.h>, included above.

// Optional: host may install a notify sink (e.g. shellui bubble). Default: none.
using OnionIpcNotifyFn = void (*)(const char *text);
void onion_ipc_set_notify(OnionIpcNotifyFn fn);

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
  IPC_Client(const IPC_Client &) = delete;
  IPC_Client &operator=(const IPC_Client &) = delete;

  // Two true singletons: crit (false) and util (true). Safe to call from
  // concurrent contexts against different targets.
  static IPC_Client &getInstance(bool is_util_daemon);

  bool is_util() const { return util_daemon_; }

  void set_recv_timeout_ms(int ms) {
    recv_timeout_ms_.store(ms, std::memory_order_relaxed);
  }
  int recv_timeout_ms() const {
    return recv_timeout_ms_.load(std::memory_order_relaxed);
  }

  // Low-level transport
  int OpenConnection(const char *path);
  bool IPCOpenConnection();
  bool IPCOpenIfNotConnected();
  int IPCReceiveData(IPCMessage &msg, std::string &ipc_msg,
                     int recv_timeout_ms = -1);
  int IPCSendData(const IPCMessage &msg);
  int IPCCloseConnection();
  // recv_timeout_ms < 0 keeps the connection default. A non-negative value
  // applies only to this exchange.
  bool IPCSendCommand(DaemonCommands cmd, std::string &ipc_msg1,
                      std::string ipc_msg2 = "", int recv_timeout_ms = -1);

  // High-level commands
  int GetDaemonPid();
  IPC_Ret ToggleSetting(DaemonCommands cmd, bool turn_on);
  /** Push a fresh console system language to util for live re-apply. */
  bool SetSystemLanguage(int language);
  void KillDaemon();
  /** Crit Unix IPC: util → restart ShellUI → daemon exit (BREW_SHUTDOWN_STACK). */
  void ShutdownStack();
  void ForceKillPID(int pid);
  IPC_Ret CopyFile(std::string src, std::string dest);
  IPC_Ret LaunchPayload(std::string payload_path, std::string tid);
  bool GameVerFromTid(std::string tid, std::string &out_ver);
  bool Remount(const char *src, const char *dest);
  bool GetGameCheats(const std::string &tid, std::string &cheats,
                     const std::string &mode, int pid = 0, int appid = 0,
                     const std::string &process = {}, uint64_t generation = 0);
  bool ToggleGameCheat(const std::string &session_id,
                       const std::string &cheat_key, bool enabled,
                       std::string &cheat_status);
  bool ListPatchGames(std::string &out_path);
  bool GetGamePatches(const std::string &tid, std::string &out_path,
                      const std::string &mode, int pid = 0, int appid = 0,
                      const std::string &process = {}, uint64_t generation = 0);
  bool SetGamePatch(const std::string &tid, const std::string &patch_key,
                    bool enabled, std::string &patch_status, int pid = 0,
                    int appid = 0, const std::string &process = {},
                    uint64_t generation = 0);
  bool ApplyGamePatches(int pid, uint32_t appid, const std::string &tid,
                        const std::string &process, std::string &status);
  bool ClearGamePatches(int pid, const std::string &tid);
  bool DownloadCheats(const char *catalog, const char *mirror,
                      std::string &out);
  bool CheatSyncStatus(std::string &out);
  bool CancelCheatSync(uint32_t task_id, std::string &out);
  void Reload_Daemon_Settings();
  bool Launch_Elfldr();
  bool Set_Fan_Threshold(int temp, bool enabled);
  /** Crit: inject ShellUI toolbox (BREW_ENABLE_TOOLBOX). */
  bool EnableToolbox();
  bool ListPlugins(std::vector<PluginInventoryItem> &plugins);
  bool StartPlugin(const std::string &plugin_id);
  bool StopPlugin(const std::string &plugin_id);
  bool ReloadPlugin(const std::string &plugin_id);
  bool DeletePlugin(const std::string &plugin_id);
  bool SetPluginAutoStart(const std::string &plugin_id, bool enabled);
  bool ListSprx(std::vector<SprxInventoryItem> &sprx);
  bool LoadSprx(const std::string &id, std::string *error_out = nullptr);
  bool ReloadSprx(std::string *error_out = nullptr);
  bool SetSprxEnabled(const std::string &id, bool enabled);
  bool SetSprxAutoStart(const std::string &id, bool auto_start);
  bool BindSprxTarget(const std::string &id, const std::string &scope,
                      std::string *error_out = nullptr);
  /** Removes the catalog entry; it does not delete or unload the SPRX file. */
  bool DeleteSprx(const std::string &id, std::string *error_out = nullptr);

  // Kept for call-site readability (matches historical public field).
  // Prefer is_util(); do not reassign after construction.
  const bool util_daemon;

private:
  explicit IPC_Client(bool util_daemon, int recv_timeout_ms);

  bool util_daemon_;
  int socket_fd_;
  std::atomic<int> recv_timeout_ms_;
  mutable std::mutex mu_;

  const char *socket_path() const;
  bool require_util(const char *what) const;
  bool require_crit(const char *what) const;
  bool PluginOperation(DaemonCommands command,
                       const std::string &plugin_id);
  bool SprxOperation(DaemonCommands command, const std::string &id,
                     bool enabled = false, const std::string &scope = {},
                     std::string *error_out = nullptr);

  /** Unlocked: full-frame send of IPCMessage. */
  int send_frame_unlocked(const IPCMessage &msg);
  /** Unlocked: full-frame recv into msg; forces NUL on payload.
   *  recv_timeout_ms < 0 uses recv_timeout_ms_. Transport failure closes the
   *  socket so a late frame cannot be read as the next command's reply. */
  int recv_frame_unlocked(IPCMessage &msg, int recv_timeout_ms = -1);
};
