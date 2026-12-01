/* Copyright (C) 2025 OnionHEN / LightningMods
 * Extracted from hook_functions.cpp — hook_capture
 */
#include "hooked_funcs.hpp"
#include "debug_settings_route_runtime.hpp"
#include "detour.h"
#include "ipc.hpp"
#include "startup_guard.hpp"
#include <msg.hpp>
#include <pthread.h>
#include <sys/stat.h>
#include <fstream>
#include <unistd.h>
#include <vector>
#include <atomic>
#include <cstring>
#include <algorithm>


bool CaptureScreen();

bool CaptureScreen(){
  const onion::Settings cfg = shellui_settings();
  if(cfg.cheats_shortcut_opt == CHEATS_LONG_SHARE){
    //LOG_DEBUG("CaptureScreen: Long Share Shortcut activated");
    GoToURI("OnionHEN?Cheats");
    return true;
  }
  else if (cfg.toolbox_shortcut_opt == TOOLBOX_LONG_SHARE){
    //LOG_DEBUG("CaptureScreen: Long Share Shortcut activated");
    GoToURI(shellui_debug_settings_toolbox_uri());
    return true;
  }

  return false;
}
void CaptureScreen_old(MonoObject *inst, int userId, long deviceId, int capType, MonoObject* capInfo){
  const auto orig = onion::shellui::runtime().hooks.capture_screen_old;
  if (!shellui_hooks_are_ready()) {
    if (orig)
      orig(inst, userId, deviceId, capType, capInfo);
    return;
  }

  LOG_DEBUG("CaptureScreen: userId: %d, deviceId: %ld, capType: %d", userId, deviceId, capType);

  if(CaptureScreen()){
    LOG_DEBUG("CaptureScreen: Shortcut activated, redirecting");
    return;
  }
  if (orig)
    orig(inst, userId, deviceId, capType, capInfo);

}

void CaptureScreen_new(MonoObject * inst, int userId, long deviceId, int capType, MonoString* format, MonoObject* capInfo) {
  const auto orig = onion::shellui::runtime().hooks.capture_screen_new;
  if (!shellui_hooks_are_ready()) {
    if (orig)
      orig(inst, userId, deviceId, capType, format, capInfo);
    return;
  }

  LOG_DEBUG("CaptureScreen_new: userId: %d, deviceId: %ld, capType: %d", userId, deviceId, capType);
  if(CaptureScreen()){
    LOG_DEBUG("CaptureScreen_new: Shortcut activated, redirecting");
    return;
  }
  if (orig)
    orig(inst, userId, deviceId, capType, format, capInfo);
}

void OnShareButton(MonoObject * data) {
  if (onion::shellui::shellui_startup_should_suppress_input()) {
    return;
  }

  const auto orig = onion::shellui::runtime().hooks.on_share_button;
  if (!shellui_hooks_are_ready()) {
    if (orig)
      orig(data);
    return;
  }

  LOG_DEBUG("OnShareButton: data: %p", static_cast<void *>(data));

  const onion::Settings cfg = shellui_settings();
  if( cfg.cheats_shortcut_opt == CHEATS_SINGLE_SHARE) {
    // LOG_DEBUG("Share Shortcut: Redirecting to Cheats");
    GoToURI("OnionHEN?Cheats");
    return;
  }
  else if (cfg.toolbox_shortcut_opt == TOOLBOX_SINGLE_SHARE) {
    // LOG_DEBUG("Share Shortcut: Redirecting to Toolbox");
    GoToURI(shellui_debug_settings_toolbox_uri());
    return;
  }

  if (orig)
    orig(data);
}
