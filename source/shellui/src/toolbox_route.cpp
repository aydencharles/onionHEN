/* Copyright (C) 2025 OnionHEN / LightningMods */

#include "toolbox_route.hpp"
#include "plugins_registry.hpp"

namespace toolbox {

RouteResult resolve_resource(const RouteInput &in) {
  RouteResult out{};

  if (in.resource == kOgDebugXml) {
    out.page = Page::RedirectOgDebug;
    return out;
  }

  out.flags.is_payloads = (in.resource == in.names.payloads_xml);
  out.flags.is_debug_settings = (in.resource == in.names.debug_settings_xml);
  out.flags.is_cheats = (in.resource == in.names.cheats_xml);
  out.flags.is_patches = (in.resource == kPatchesXml);
  out.flags.is_patch_game = parse_patch_game_resource(in.resource, nullptr);
  out.flags.is_auto_payload = (in.resource == kAutoPayloadsXml);
  out.flags.is_plugins = (in.resource == kPluginsXml);
  const bool is_file_browser =
      parse_file_browser_resource(in.resource, nullptr);
  out.flags.is_sprx = (in.resource == kSprxXml);
  out.flags.is_sprx_config = parse_sprx_config_resource(in.resource, nullptr);
  out.flags.is_payload_config =
      parse_payload_config_resource(in.resource, nullptr);
  out.flags.is_overlay_metrics = (in.resource == kOverlayMetricsXml);
  out.flags.is_overlay_metric =
      parse_overlay_metric_resource(in.resource, nullptr);
  out.flags.is_plugin_config =
      (onion::plugins::find_by_config_xml_resource(in.resource) != nullptr) ||
      parse_external_plugin_config_resource(in.resource, nullptr);
  out.flags.is_account = (in.resource == kAccountXml);
  out.flags.is_cheat_progress = (in.resource == kCheatProgressXml);
  out.flags.is_plugin_progress = (in.resource == kPluginProgressXml);
  out.flags.is_remote_play = (in.resource == kRemotePlayXml);
  out.flags.is_su_menu = (in.resource == kSuperuserXml);

  if (in.patches_shortcut_not_open) {
    out.flags.is_debug_settings = false;
    out.flags.is_patches = true;
    out.shortcut_forced_patches = true;
  } else if (in.cheats_shortcut || in.cheats_shortcut_not_open) {
    out.flags.is_debug_settings = false;
    out.flags.is_cheats = true;
    out.shortcut_forced_cheats = true;
  }

  if (out.flags.is_debug_settings) {
    out.page = Page::DebugSettings;
  } else if (out.flags.is_payloads) {
    out.page = Page::Payloads;
  } else if (out.flags.is_payload_config) {
    out.page = Page::PayloadConfig;
  } else if (out.flags.is_overlay_metrics) {
    out.page = Page::OverlayMetrics;
  } else if (out.flags.is_overlay_metric) {
    out.page = Page::OverlayMetricConfig;
  } else if (out.flags.is_plugins) {
    out.page = Page::Plugins;
  } else if (is_file_browser) {
    out.page = Page::FileBrowser;
  } else if (out.flags.is_sprx) {
    out.page = Page::Sprx;
  } else if (out.flags.is_sprx_config) {
    out.page = Page::SprxConfig;
  } else if (out.flags.is_plugin_config) {
    out.page = Page::PluginConfig;
  } else if (out.flags.is_patches) {
    out.page = Page::Patches;
    out.clear_patch_shortcuts_after = true;
  } else if (out.flags.is_patch_game) {
    out.page = Page::PatchGame;
  } else if (out.flags.is_cheats) {
    out.page = Page::Cheats;
    out.clear_cheat_shortcuts_after = true;
  } else if (out.flags.is_auto_payload) {
    out.page = Page::AutoPayloads;
  } else if (out.flags.is_account) {
    out.page = Page::Account;
  } else if (out.flags.is_cheat_progress) {
    out.page = Page::CheatProgress;
  } else if (out.flags.is_plugin_progress) {
    out.page = Page::PluginProgress;
  } else if (out.flags.is_remote_play) {
    out.page = Page::RemotePlay;
  } else if (out.flags.is_su_menu) {
    out.page = Page::SuperuserPass;
  } else {
    out.page = Page::None;
  }

  return out;
}

} // namespace toolbox
