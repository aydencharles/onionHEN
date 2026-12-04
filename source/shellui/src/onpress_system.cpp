/* Copyright (C) 2025 OnionHEN / LightningMods — OnPress system settings domain */
#include "onpress.hpp"
#include "plugin_progress.hpp"
#include "toolbox_i18n.hpp"
#include <onion/notify_i18n.h>
#include <cstdlib>
#include <utility>
#include <vector>

static OnPressResult id_start_opt(OnPressContext &ctx) {
  char *end = nullptr;
  const long selected = std::strtol(ctx.value.c_str(), &end, 10);
  if (end == ctx.value.c_str() || *end != '\0' ||
      (selected != onion::kStartupOpenNone &&
       selected != onion::kStartupOpenHomeMenu)) {
    LOG_WARN("Rejected unsupported startup destination: %s",
             ctx.value.c_str());
    return OnPressResult::EarlyReturn;
  }

  const int destination = static_cast<int>(selected);
  if (destination == ctx.pending.startup_open_after_load) {
    return OnPressResult::EarlyReturn;
  }

  ctx.pending.startup_open_after_load = destination;
  LOG_INFO("Startup destination: %s",
           destination == onion::kStartupOpenHomeMenu ? "home_menu" : "none");
  return OnPressResult::Handled;
}

static OnPressResult id_log_level(OnPressContext &ctx) {
  char *end = nullptr;
  const long selected = std::strtol(ctx.value.c_str(), &end, 10);
  if (end == ctx.value.c_str() || *end != '\0' ||
      selected < onion::kLogLevelOff ||
      selected > static_cast<long>(ONION_LOG_COMPILE_LEVEL)) {
    LOG_WARN("Rejected unsupported log level: %s", ctx.value.c_str());
    return OnPressResult::EarlyReturn;
  }

  const int level = static_cast<int>(selected);
  if (level == ctx.pending.log_level) {
    return OnPressResult::EarlyReturn;
  }

  LOG_INFO("Changing log level from %s to %s",
           onion_log_level_name(
               static_cast<onion_log_level>(ctx.pending.log_level)),
           onion_log_level_name(static_cast<onion_log_level>(level)));
  ctx.pending.log_level = level;
  return OnPressResult::Handled;
}

static OnPressResult id_log_max_bytes(OnPressContext &ctx) {
  char *end = nullptr;
  const long long selected = std::strtoll(ctx.value.c_str(), &end, 10);
  if (end == ctx.value.c_str() || *end != '\0') {
    LOG_WARN("Rejected log file cap: %s", ctx.value.c_str());
    return OnPressResult::EarlyReturn;
  }

  const int bytes = onion::clamp_log_max_bytes(selected);
  if (bytes == ctx.pending.log_max_bytes) {
    return OnPressResult::EarlyReturn;
  }

  LOG_INFO("Log file cap: %d bytes (%d KiB per file, %d KiB retained)", bytes,
           bytes / 1024, bytes / 1024 * 4);
  ctx.pending.log_max_bytes = bytes;
  return OnPressResult::Handled;
}

static OnPressResult id_boot_thanks(OnPressContext &ctx) {
  const bool enabled = value_as_int(ctx);
  if (enabled == ctx.pending.show_boot_thanks) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.show_boot_thanks = enabled;
  return OnPressResult::Handled;
}

static OnPressResult id_debug_jb(OnPressContext &ctx) {
  if (atoi(ctx.value.c_str()) == ctx.pending.debug_app_jb_msg) {
    LOG_WARN("Debug JB already %s",
             ctx.pending.debug_app_jb_msg ? "Enabled" : "Disabled");
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.debug_app_jb_msg = !ctx.pending.debug_app_jb_msg;
  return OnPressResult::Handled;
}

static OnPressResult id_app_jailbreak_enabled(OnPressContext &ctx) {
  const bool enabled = value_as_int(ctx);
  if (enabled == ctx.pending.app_jailbreak_enabled) {
    LOG_WARN("App jailbreak listener already %s",
             enabled ? "Enabled" : "Disabled");
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.app_jailbreak_enabled = enabled;
  return OnPressResult::Handled;
}

static OnPressResult id_custom_game_opts(OnPressContext &ctx) {
  if (atoi(ctx.value.c_str()) == ctx.pending.onionhen_game_opts) {
    LOG_WARN("OnionHEN Game Options already %s",
             ctx.pending.onionhen_game_opts ? "Enabled" : "Disabled");
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.onionhen_game_opts = !ctx.pending.onionhen_game_opts;
  LOG_DEBUG("OnionHEN Game Options: %s",
            ctx.pending.onionhen_game_opts ? "Enabled" : "Disabled");
  return OnPressResult::Handled;
}

static OnPressResult id_unlock_hfr_vrr(OnPressContext &ctx) {
  const bool enabled = value_as_int(ctx);
  if (enabled == ctx.pending.unlock_hfr_vrr) {
    return OnPressResult::EarlyReturn;
  }
  ctx.dirty = false;
  ctx.pending.unlock_hfr_vrr = enabled;

  const auto diff = onion::settings_diff_kv(ctx.baseline, ctx.pending);
  if (diff.empty()) {
    return OnPressResult::Consumed;
  }

  std::vector<std::pair<std::string, std::string>> pairs;
  pairs.reserve(diff.size());
  for (const auto &kv : diff) {
    pairs.emplace_back(kv.key, kv.value);
  }

  const std::string ctrl_id = ctx.id;
  const std::string ctrl_title =
      ctx.title.empty() ? toolbox_i18n::tr("display.unlock_hfr_vrr")
                        : ctx.title;
  const bool launched = async_progress_run(
      ctrl_title, toolbox_i18n::tr("pkg.msg.wait"),
      [pairs = std::move(pairs)](const AsyncProgressCallbacks &cb, uint64_t gen,
                                 std::string &detail) -> bool {
        cb.set_progress(gen, 35, {});
        if (!IPC_Client::get_instance(false).update_settings(pairs)) {
          detail = toolbox_i18n::tr("plugins.external.progress_failed");
          return false;
        }
        return true;
      },
      [ctrl_id, enabled](bool ok, const std::string &) {
        if (ok) {
          apply_overlay_layout();
          shellui_sync_runtime_settings(shellui_settings());
          LOG_INFO("Unlock HFR/VRR attributes: %s",
                   enabled ? "enabled" : "disabled");
        } else {
          LOG_ERROR("Failed to toggle Unlock HFR/VRR attributes (%s)",
                    enabled ? "enabled" : "disabled");
        }
        plugin_progress_queue_element_reset(ctrl_id);
      });
  if (!launched) {
    notify("%s", toolbox_i18n::tr("plugins.external.progress_failed"));
    return OnPressResult::Consumed;
  }
  return OnPressResult::Consumed;
}

static OnPressResult id_force_120hz(OnPressContext &ctx) {
  const bool enabled = value_as_int(ctx);
  if (enabled == ctx.pending.force_120hz) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.force_120hz = enabled;
  LOG_INFO("Force 120Hz output: %s", enabled ? "enabled" : "disabled");
  return OnPressResult::Handled;
}

static OnPressResult id_ui_lang(OnPressContext &ctx) {
  int v = atoi(ctx.value.c_str());
  if (v < onion::kUiLanguageSystem || v > onion::kUiLanguageMax)
    v = onion::kUiLanguageSystem;
  if (v == ctx.pending.ui_lang)
    return OnPressResult::EarlyReturn;
  ctx.pending.ui_lang = v;
  LOG_DEBUG("UI language: %s", onion::language_name(v));
  toolbox_i18n::apply_system_or_ui_lang(v);
  notify("notify.lang.saved");
  return OnPressResult::Handled;
}

static OnPressResult id_rest_1(OnPressContext &ctx) {
  char *end = nullptr;
  const long selected = std::strtol(ctx.value.c_str(), &end, 10);
  if (end == ctx.value.c_str() || *end != '\0' ||
      selected < onion::kRestModeDelayMinSeconds ||
      selected > onion::kRestModeDelayMaxSeconds) {
    LOG_WARN("Rejected Rest Mode delay: %s", ctx.value.c_str());
    return OnPressResult::EarlyReturn;
  }
  const uint64_t delay = static_cast<uint64_t>(selected);
  if (delay == ctx.pending.rest_mode_delay_seconds) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.rest_mode_delay_seconds = delay;
  LOG_INFO("Rest Mode toolbox delay: %llu s",
           static_cast<unsigned long long>(delay));
  return OnPressResult::Handled;
}

static OnPressResult id_enable_fan_speed(OnPressContext &ctx) {
  if (atol(ctx.value.c_str()) == ctx.pending.enable_fan_speed) {
    LOG_WARN("Fan speed control already %s",
             ctx.pending.enable_fan_speed ? "Enabled" : "Disabled");
    return OnPressResult::EarlyReturn;
  }
  ctx.dirty = false;
  const bool next_enabled = !ctx.pending.enable_fan_speed;
  IPC_Client::get_instance(false).set_fan_threshold(ctx.pending.fan_threshold,
                                                    next_enabled);
  return OnPressResult::Handled;
}

static OnPressResult id_fan_speed(OnPressContext &ctx) {
  const int fan_speed = atoi(ctx.value.c_str());
  if (!ctx.pending.enable_fan_speed) {
    notify("notify.fan.not_enabled");
    return OnPressResult::EarlyReturn;
  }
  ctx.dirty = false;
  LOG_DEBUG("Setting fan speed to %d%%", fan_speed);
  IPC_Client::get_instance(false).set_fan_threshold(
      fan_speed, ctx.pending.enable_fan_speed);
  return OnPressResult::Handled;
}

static OnPressResult id_cheats_mirror(OnPressContext &ctx) {
  char *end = nullptr;
  const long selected = std::strtol(ctx.value.c_str(), &end, 10);
  if (end == ctx.value.c_str() || *end != '\0' ||
      (selected != onion::kCheatsMirrorAuto &&
       selected != onion::kCheatsMirrorGithub &&
       selected != onion::kCheatsMirrorCnb)) {
    LOG_WARN("Rejected unsupported cheats mirror: %s", ctx.value.c_str());
    return OnPressResult::EarlyReturn;
  }
  const int mirror = static_cast<int>(selected);
  if (mirror == ctx.pending.cheats_mirror) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.cheats_mirror = mirror;
  LOG_INFO("Cheats mirror: %d", mirror);
  return OnPressResult::Handled;
}

static OnPressResult id_cheats_shortcut(OnPressContext &ctx) {
  if (atoi(ctx.value.c_str()) == ctx.pending.cheats_shortcut_opt) {
    LOG_WARN("Cheats_shortcut already %i", ctx.pending.cheats_shortcut_opt);
    return OnPressResult::EarlyReturn;
  }
  Cheats_Shortcut opt = (Cheats_Shortcut)atoi(ctx.value.c_str());
  if (opt == CHEATS_SINGLE_SHARE) {
    if (ctx.pending.toolbox_shortcut_opt == TOOLBOX_SINGLE_SHARE) {
      notify("notify.shortcut.toolbox_cheats");
      return OnPressResult::EarlyReturn;
    }
  } else if (opt == CHEATS_LONG_SHARE) {
    if (ctx.pending.toolbox_shortcut_opt == TOOLBOX_LONG_SHARE) {
      notify("notify.shortcut.toolbox_cheats_long");
      return OnPressResult::EarlyReturn;
    }
  }
  ctx.pending.cheats_shortcut_opt = static_cast<int>(opt);
  return OnPressResult::Handled;
}

static OnPressResult id_toolbox_shortcut(OnPressContext &ctx) {
  if (atoi(ctx.value.c_str()) == ctx.pending.toolbox_shortcut_opt) {
    LOG_WARN("toolbox_shortcut_opt already %i",
             ctx.pending.toolbox_shortcut_opt);
    return OnPressResult::EarlyReturn;
  }
  Toolbox_Shortcut opt = (Toolbox_Shortcut)atoi(ctx.value.c_str());
  if (opt == TOOLBOX_SINGLE_SHARE) {
    if (ctx.pending.cheats_shortcut_opt == CHEATS_SINGLE_SHARE) {
      notify("notify.shortcut.cheats_toolbox");
      return OnPressResult::EarlyReturn;
    }
  } else if (opt == TOOLBOX_LONG_SHARE) {
    if (ctx.pending.cheats_shortcut_opt == CHEATS_LONG_SHARE) {
      notify("notify.shortcut.cheats_toolbox_long");
      return OnPressResult::EarlyReturn;
    }
  }
  ctx.pending.toolbox_shortcut_opt = static_cast<int>(opt);
  return OnPressResult::Handled;
}

static const OnPressExactEntry kExact[] = {
    {"id_start_opt", id_start_opt},
    {"id_log_level", id_log_level},
    {"id_log_max_bytes", id_log_max_bytes},
    {"id_boot_thanks", id_boot_thanks},
    {"id_app_jailbreak_enabled", id_app_jailbreak_enabled},
    {"id_debug_jb", id_debug_jb},
    {"id_custom_game_opts", id_custom_game_opts},
    {"id_unlock_hfr_vrr", id_unlock_hfr_vrr},
    {"id_force_120hz", id_force_120hz},
    {"id_ui_lang", id_ui_lang},
    {"id_rest_1", id_rest_1},
    {"id_enable_fan_speed", id_enable_fan_speed},
    {"id_fan_speed", id_fan_speed},
    {"id_cheats_mirror", id_cheats_mirror},
    {"id_cheats_shortcut", id_cheats_shortcut},
    {"id_toolbox_shortcut", id_toolbox_shortcut},
};

const OnPressExactEntry *onpress_system_exact(size_t *count) {
  *count = sizeof(kExact) / sizeof(kExact[0]);
  return kExact;
}
