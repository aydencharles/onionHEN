/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Extracted from mono_utils.cpp for module locality.
 */

#include "hooked_funcs.hpp"
#include "external_symbols.hpp"
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>

extern "C" {
int sceShellCoreUtilIsUsbMassStorageMounted(int num);
}

int usbpath()
{
    int usb_index = -1;
    for (int i = 0; i < 8; i++) {
        if (sceShellCoreUtilIsUsbMassStorageMounted((unsigned int)i)) {
            usb_index = i;
            break;
        }
    }
    return usb_index;
}

bool get_running_app_tid(std::string &title_id, int &BigAppid)
{
  static std::mutex s_mtx;
  static std::chrono::steady_clock::time_point s_last{};
  static bool s_cached_ok = false;
  static int s_cached_appid = -1;
  static std::string s_cached_tid;

  std::lock_guard<std::mutex> lk(s_mtx);
  const auto now = std::chrono::steady_clock::now();
  if (s_last.time_since_epoch().count() != 0 &&
      (now - s_last) < std::chrono::milliseconds(500)) {
    BigAppid = s_cached_appid;
    title_id = s_cached_tid;
    return s_cached_ok;
  }

  char tid[255];
  BigAppid = sceSystemServiceGetAppIdOfRunningBigApp();
  if (BigAppid < 0)
  {
    s_last = now;
    s_cached_ok = false;
    s_cached_appid = BigAppid;
    s_cached_tid.clear();
    return false;
  }
  (void)memset(tid, 0, sizeof tid);

  if (sceSystemServiceGetAppTitleId(BigAppid, &tid[0]) != 0)
  {
    s_last = now;
    s_cached_ok = false;
    s_cached_appid = -1;
    s_cached_tid.clear();
    return false;
  }

  title_id = std::string(tid);
  s_last = now;
  s_cached_ok = true;
  s_cached_appid = BigAppid;
  s_cached_tid = title_id;
  return true;
}

