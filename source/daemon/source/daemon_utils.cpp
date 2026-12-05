/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Shared daemon helpers (file/net/app query) — extracted from commands.cpp.
 */

#include "daemon_ops.hpp"

#include <chrono>
#include <mutex>
#include <string.h>

extern "C" {
  int sceSystemServiceGetAppIdOfRunningBigApp();
  int sceSystemServiceGetAppTitleId(int app_id, char *title_id);
}

bool get_running_app_tid(std::string &title_id, int &big_app_id) {
  static std::mutex s_mtx;
  static std::chrono::steady_clock::time_point s_last{};
  static bool s_cached_ok = false;
  static int s_cached_appid = -1;
  static std::string s_cached_tid;

  std::lock_guard<std::mutex> lk(s_mtx);
  const auto now = std::chrono::steady_clock::now();
  if (s_last.time_since_epoch().count() != 0 &&
      (now - s_last) < std::chrono::milliseconds(750)) {
    big_app_id = s_cached_appid;
    title_id = s_cached_tid;
    return s_cached_ok;
  }

  char tid[255];
  big_app_id = sceSystemServiceGetAppIdOfRunningBigApp();
  if (big_app_id < 0) {
    s_last = now;
    s_cached_ok = false;
    s_cached_appid = big_app_id;
    s_cached_tid.clear();
    return false;
  }

  (void)memset(tid, 0, sizeof tid);
  if (sceSystemServiceGetAppTitleId(big_app_id, &tid[0]) != 0) {
    s_last = now;
    s_cached_ok = false;
    s_cached_appid = -1;
    s_cached_tid.clear();
    return false;
  }

  title_id = std::string(tid);
  s_last = now;
  s_cached_ok = true;
  s_cached_appid = big_app_id;
  s_cached_tid = title_id;
  return true;
}
