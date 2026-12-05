/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Shared daemon helpers (file/net/app query) — pure kernel PID/AppInfo lookup
 * (avoids blocking SceSystemService IPC that can hang during game launch/exit).
 */

#include "daemon_ops.hpp"

#include <onion/proc.h>
#include <onion/rtld_inspector.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

typedef struct daemon_app_info {
  uint32_t app_id;
  uint64_t unknown1;
  uint32_t app_type;
  char title_id[10];
  char unknown2[0x3c];
} daemon_app_info_t;

extern "C" int sceKernelGetAppInfo(pid_t pid, daemon_app_info_t *info);

namespace {

bool is_game_tid(const char *tid) {
  if (!tid || std::strlen(tid) < 9)
    return false;
  return std::strncmp(tid, "PPSA", 4) == 0 ||
         std::strncmp(tid, "CUSA", 4) == 0;
}

} // namespace

bool get_running_app_tid(std::string &title_id, int &big_app_id) {
  static std::mutex s_mtx;
  static std::chrono::steady_clock::time_point s_last{};
  static bool s_cached_ok = false;
  static int s_cached_appid = -1;
  static std::string s_cached_tid;

  std::lock_guard<std::mutex> lk(s_mtx);
  const auto now = std::chrono::steady_clock::now();
  if (s_last.time_since_epoch().count() != 0 &&
      (now - s_last) < std::chrono::milliseconds(500)) {
    big_app_id = s_cached_appid;
    title_id = s_cached_tid;
    return s_cached_ok;
  }

  std::vector<pid_t> pids;
  bool found = false;
  int found_appid = -1;
  std::string found_tid;

  if (onion::rtld::enumerate_pids(pids)) {
    for (const pid_t pid : pids) {
      if (pid <= 1)
        continue;
      daemon_app_info_t info{};
      if (sceKernelGetAppInfo(pid, &info) != 0)
        continue;
      char tid_buf[sizeof(info.title_id) + 1] = {};
      std::memcpy(tid_buf, info.title_id, sizeof(info.title_id));
      if (info.app_id > 0 && is_game_tid(tid_buf)) {
        found = true;
        found_appid = static_cast<int>(info.app_id);
        found_tid = tid_buf;
        break;
      }
    }
  }

  s_last = now;
  s_cached_ok = found;
  s_cached_appid = found_appid;
  s_cached_tid = found_tid;
  big_app_id = found_appid;
  title_id = found_tid;
  return found;
}

int get_running_bigapp_id_fast() {
  std::string tid;
  int app_id = -1;
  return get_running_app_tid(tid, app_id) ? app_id : -1;
}
