/* Copyright (C) 2026 OnionHEN — OnPress standalone XML Game Patch domain */
#include "onpress.hpp"
#include "plugin_progress.hpp"
#include "shellui_state.hpp"
#include "toolbox_i18n.hpp"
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

  /* Live patching of a running game compiles asm + scans memory; run async.
   * Offline toggles only update settings.json (<1ms) so they stay immediate. */
  if (is_running_target && pid > 0) {
    const std::string ctrl_id = ctx.id;
    const std::string ctrl_title = ctx.title.empty() ? patch_key : ctx.title;
    g_ui.set_patch_toggle(ctrl_id, enabled);

    const bool launched = async_progress_run(
        ctrl_title, toolbox_i18n::tr("patches.link"),
        [tid, patch_key, enabled, pid, appid, process_name,
         generation](const AsyncProgressCallbacks &cb, uint64_t gen,
                     std::string &detail) -> bool {
          cb.set_progress(gen, 35, {});
          return IPC_Client::get_instance(true).set_game_patch(
              tid, patch_key, enabled, detail, pid, appid, process_name,
              generation);
        },
        [ctrl_id, ctrl_title, patch_key, tid,
         enabled](bool ok, const std::string &reply) {
          if (ok) {
            g_ui.set_patch_toggle(ctrl_id, enabled);
            notify("notify.patches.toggle_live", ctrl_title.c_str(),
                   onion_notify_tr(enabled ? "notify.common.on"
                                           : "notify.common.off"));
          } else {
            g_ui.set_patch_toggle(ctrl_id, !enabled);
            plugin_progress_queue_element_reset(ctrl_id);
            LOG_ERROR("Failed to toggle XML patch %s for %s: %s",
                      patch_key.c_str(), tid.c_str(),
                      reply.empty() ? "no detail" : reply.c_str());
            if (!reply.empty()) {
              notify("notify.cheats.engine_status", reply.c_str());
            } else {
              notify("notify.patches.toggle_failed", ctrl_title.c_str());
            }
          }
        });
    if (!launched) {
      g_ui.set_patch_toggle(ctrl_id, !enabled);
      notify("notify.patches.toggle_failed", ctrl_title.c_str());
    }
    return OnPressResult::Consumed;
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
