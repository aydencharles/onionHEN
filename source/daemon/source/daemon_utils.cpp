/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Shared daemon helpers (file/net/app query) — extracted from commands.cpp.
 */

#include "daemon_ops.hpp"

#include <string.h>

extern "C" {
  int sceSystemServiceGetAppIdOfRunningBigApp();
  int sceSystemServiceGetAppTitleId(int app_id, char *title_id);
}

bool get_running_app_tid(std::string &title_id, int &big_app_id) {
  char tid[255];
  big_app_id = sceSystemServiceGetAppIdOfRunningBigApp();
  if (big_app_id < 0)
    return false;

  (void)memset(tid, 0, sizeof tid);
  if (sceSystemServiceGetAppTitleId(big_app_id, &tid[0]) != 0)
    return false;

  title_id = std::string(tid);
  return true;
}
