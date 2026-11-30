/* Copyright (C) 2026 OnionHEN — OnPress standalone XML Game Patch domain */
#include "onpress.hpp"
#include "shellui_state.hpp"
#include "toolbox_route.hpp"

#include <cstring>
#include <string>

static OnPressResult prefix_id_patch(OnPressContext &ctx) {
  constexpr const char *kPrefix = "id_patch_";
  if (ctx.id.rfind(kPrefix, 0) != 0) {
    return OnPressResult::NotMine;
  }
  ctx.dirty = false;

  const std::string payload = ctx.id.substr(std::strlen(kPrefix));
  const size_t sep = payload.find('|');
  if (sep == std::string::npos || sep == 0 || sep + 1 >= payload.size()) {
    return OnPressResult::Consumed;
  }
  const std::string tid = payload.substr(0, sep);
  const std::string patch_key = payload.substr(sep + 1);
  const bool enabled = ctx.value == "1";

  int running_appid = -1;
  std::string running_tid;
  const bool game_open = get_running_app_tid(running_tid, running_appid);
  const bool is_running_target = game_open && running_tid == tid;

  int pid = 0;
  int appid = 0;
  std::string process_name;
  uint64_t generation = 0;
  if (is_running_target) {
    onion_bigapp_process_t proc{};
    const int rc = onion_resolve_running_bigapp(&proc);
    if ((rc == 0 || rc == -2) && proc.pid > 0 && proc.process_name[0] != '\0') {
      pid = proc.pid;
      appid = proc.appid;
      process_name = proc.process_name;
      generation = proc.session_generation;
    }
  }

  std::string reply;
  if (IPC_Client::get_instance(true).set_game_patch(tid, patch_key, enabled, reply,
                                                 pid, appid, process_name,
                                                 generation)) {
    g_ui.set_patch_toggle(ctx.id, enabled);
    const char *name =
        !ctx.title.empty() ? ctx.title.c_str() : patch_key.c_str();
    if (is_running_target && pid > 0) {
      notify("notify.patches.toggle_live", name,
             onion_notify_tr(enabled ? "notify.common.on" : "notify.common.off"));
    } else if (enabled) {
      notify("notify.patches.toggle_next_launch", name);
    } else {
      notify("notify.patches.toggle_disabled", name);
    }
  } else {
    LOG_ERROR("Failed to toggle XML patch %s for %s: %s", patch_key.c_str(),
              tid.c_str(), reply.empty() ? "no detail" : reply.c_str());
    if (!reply.empty()) {
      notify("notify.cheats.engine_status", reply.c_str());
    } else {
      notify("notify.patches.toggle_failed", ctx.title.c_str());
    }
  }
  return OnPressResult::Consumed;
}

static const OnPressPrefixEntry kPrefix[] = {
    {"id_patch_", prefix_id_patch},
};

const OnPressPrefixEntry *onpress_patches_prefix(size_t *count) {
  *count = sizeof(kPrefix) / sizeof(kPrefix[0]);
  return kPrefix;
}
