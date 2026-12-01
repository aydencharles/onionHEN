/* Copyright (C) 2025 OnionHEN / LightningMods — OnPress cheats domain */
#include "onpress.hpp"
#include "plugin_progress.hpp"
#include "shellui_state.hpp"
#include "toolbox_i18n.hpp"
#include "toolbox_route.hpp"
#include <cstring>

static OnPressResult prefix_id_cheat(OnPressContext &ctx) {
  if (ctx.id.rfind("id_cheat_", 0) != 0) {
    return OnPressResult::NotMine;
  }
  // Dynamic cheats are not stock Settings entries: never SaveSettings / oOnPress.
  ctx.dirty = false;

  if (!g_ui.is_current_game_open) {
    notify("notify.cheats.game_not_running");
    LOG_ERROR("Failed to activate %s, game is not running", ctx.id.c_str());
    return OnPressResult::Consumed;
  }
  const std::string payload = ctx.id.substr(std::strlen("id_cheat_"));
  const size_t separator = payload.find('|');
  if (separator == std::string::npos) {
    return OnPressResult::Consumed;
  }
  const std::string session_id = payload.substr(0, separator);
  if (session_id.empty()) {
    return OnPressResult::Consumed;
  }
  const std::string cheat_key = payload.substr(separator + 1);
  const bool enabled = ctx.value == "1";
  const std::string ctrl_id = ctx.id;
  const std::string ctrl_title = ctx.title.empty() ? cheat_key : ctx.title;
  g_ui.set_cheat_toggle(ctrl_id, enabled);

  /* Cheat toggles may scan full game executable segments (AOB) + allocate code
   * caves via ptrace/DMAP; run off the UI thread behind ProgressAutoReturn. */
  const bool launched = async_progress_run(
      ctrl_title, toolbox_i18n::tr("cheats.game_menu"),
      [session_id, cheat_key, enabled](const AsyncProgressCallbacks &cb,
                                       uint64_t gen,
                                       std::string &detail) -> bool {
        cb.set_progress(gen, 35, {});
        return IPC_Client::get_instance(true).toggle_game_cheat(
            session_id, cheat_key, enabled, detail);
      },
      [ctrl_id, ctrl_title, cheat_key, enabled](bool ok,
                                                const std::string &reply) {
        if (ok) {
          g_ui.set_cheat_toggle(ctrl_id, enabled);
          const char *name =
              !ctrl_title.empty() ? ctrl_title.c_str() : reply.c_str();
          notify("notify.cheats.toggle_banner", name,
                 onion_notify_tr(enabled ? "notify.common.on"
                                         : "notify.common.off"));
        } else {
          g_ui.set_cheat_toggle(ctrl_id, !enabled);
          plugin_progress_queue_element_reset(ctrl_id);
          LOG_ERROR("Failed to activate cheat key %s: %s", cheat_key.c_str(),
                    reply.empty() ? "no detail" : reply.c_str());
          if (!reply.empty())
            notify("notify.cheats.engine_status", reply.c_str());
          else
            notify("notify.cheats.activate_failed", ctrl_title.c_str());
        }
      });

  if (!launched) {
    g_ui.set_cheat_toggle(ctrl_id, !enabled);
    notify("notify.cheats.activate_failed", ctrl_title.c_str());
  }
  return OnPressResult::Consumed;
}

static OnPressResult prefix_id_cheat_view(OnPressContext &ctx) {
  if (ctx.id.rfind("id_cheat_view_", 0) != 0) {
    return OnPressResult::NotMine;
  }
  ctx.dirty = false;
  return OnPressResult::Consumed;
}

static const OnPressPrefixEntry kPrefix[] = {
    {"id_cheat_view_", prefix_id_cheat_view},
    {"id_cheat_", prefix_id_cheat},
};

const OnPressPrefixEntry *onpress_cheats_prefix(size_t *count) {
  *count = sizeof(kPrefix) / sizeof(kPrefix[0]);
  return kPrefix;
}
