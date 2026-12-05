/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Extracted from mono_utils.cpp for module locality.
 * Uses pure-kernel sysctl(KERN_PROC_PROC) + sceKernelGetAppInfo so SceShellUI
 * never blocks on SceSystemService IPC.
 */

#include "hooked_funcs.hpp"
#include "external_symbols.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/sysctl.h>
#include <sys/user.h>

extern "C" {
int sceShellCoreUtilIsUsbMassStorageMounted(int num);
}

int usbpath() {
  int usb_index = -1;
  for (int i = 0; i < 8; i++) {
    if (sceShellCoreUtilIsUsbMassStorageMounted((unsigned int)i)) {
      usb_index = i;
      break;
    }
  }
  return usb_index;
}

namespace {

bool is_game_tid(const char *tid) {
  if (!tid || std::strlen(tid) < 9)
    return false;
  return std::strncmp(tid, "PPSA", 4) == 0 ||
         std::strncmp(tid, "CUSA", 4) == 0;
}

} // namespace

bool get_running_app_tid(std::string &title_id, int &BigAppid) {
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

  bool found = false;
  int found_appid = -1;
  std::string found_tid;

  if (sceKernelGetAppInfo) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t buf_size = 0;
    if (sysctl(mib, 4, nullptr, &buf_size, nullptr, 0) == 0 && buf_size > 0) {
      void *buf = std::malloc(buf_size);
      if (buf) {
        if (sysctl(mib, 4, buf, &buf_size, nullptr, 0) == 0) {
          const char *ptr = static_cast<const char *>(buf);
          const char *end = ptr + buf_size;
          while (ptr < end) {
            const auto *kp = reinterpret_cast<const struct kinfo_proc *>(ptr);
            if (kp->ki_structsize <= 0)
              break;
            if (kp->ki_pid > 1) {
              app_info_t info{};
              if (sceKernelGetAppInfo(kp->ki_pid, &info) == 0 &&
                  info.app_id > 0) {
                char tid_buf[sizeof(info.title_id) + 1] = {};
                std::memcpy(tid_buf, info.title_id, sizeof(info.title_id));
                if (is_game_tid(tid_buf)) {
                  found = true;
                  found_appid = static_cast<int>(info.app_id);
                  found_tid = tid_buf;
                  break;
                }
              }
            }
            ptr += kp->ki_structsize;
          }
        }
        std::free(buf);
      }
    }
  }

  s_last = now;
  s_cached_ok = found;
  s_cached_appid = found_appid;
  s_cached_tid = found_tid;
  BigAppid = found_appid;
  title_id = found_tid;
  return found;
}
