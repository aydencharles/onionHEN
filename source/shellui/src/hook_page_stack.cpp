/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Legacy Settings' normal back-button path pops through SettingPageStack
 * directly. UIManager.Pop is only a public wrapper and does not observe that
 * path, so page-owned cleanup belongs in OnPopping(outgoing, incoming).
 *
 * Existing page elements are refreshed after the incoming page is activated.
 */

#include "hooked_funcs.hpp"

#include "onpress_policy.hpp"
#include "progress_dialog.hpp"
#include "plugin_progress.hpp"
#include "remote_play.hpp"
#include "shellui_state.hpp"
#include "dynamic_ui_runtime.hpp"
#include "file_browser_ui.hpp"
#include "settings_page_refresh.hpp"
#include "toolbox_route.hpp"

#include <onion/ipc_client.hpp>
#include <onion/platform.h>

void SettingPageStackOnPopping_Hook(MonoObject *instance,
                                    MonoObject *outgoing,
                                    MonoObject *incoming) {
  if (shellui_hooks_are_ready() && outgoing) {
    onion::shellui::settings::release(outgoing);
    if (cheat_progress_handle_popping(outgoing)) {
      g_ui.leave_page(toolbox::Page::CheatProgress);
      LOG_DEBUG("cheat_progress_xml: progress page popped and state cleared");
    } else if (plugin_progress_handle_popping(outgoing)) {
      g_ui.leave_page(toolbox::Page::PluginProgress);
      LOG_DEBUG("plugin_progress_xml: progress page popped and state cleared");
    } else if (remote_play_handle_popping(outgoing)) {
      g_ui.leave_page(toolbox::Page::RemotePlay);
      LOG_DEBUG("remote_play_xml: page popped and parent route restored");
    } else if (g_ui.active_page == toolbox::Page::DynamicPlugin) {
      const bool dynamic_parent =
          onion::shellui::dynamic_ui::leave_active_page();
      if (!dynamic_parent)
        g_ui.leave_page(toolbox::Page::DynamicPlugin);
      LOG_DEBUG("dynamic_plugin_xml: page popped; dynamic_parent=%d",
                dynamic_parent ? 1 : 0);
    } else if (g_ui.active_page == toolbox::Page::FileBrowser) {
      const bool browser_parent =
          onion::shellui::file_browser::leave_active_page();
      if (!browser_parent)
        g_ui.leave_page(toolbox::Page::FileBrowser);
      LOG_DEBUG("file_browser_xml: page popped; browser_parent=%d",
                browser_parent ? 1 : 0);
    } else if (toolbox::restores_parent_on_pop(g_ui.active_page)) {
      const toolbox::Page child = g_ui.active_page;
      g_ui.leave_page(child);
      LOG_DEBUG("child page %u popped", static_cast<unsigned>(child));
    }
  }

  const auto &hooks = onion::shellui::runtime().hooks;
  if (hooks.setting_page_stack_on_popping)
    hooks.setting_page_stack_on_popping(instance, outgoing, incoming);
}

void SettingPageOnActivated_Hook(MonoObject *page, int transition) {
  const auto &hooks = onion::shellui::runtime().hooks;
  if (hooks.setting_page_on_activated)
    hooks.setting_page_on_activated(page, transition);
  // Firmware TransitionType.Pop = 2. This is reached after stack transition completion.
  if (shellui_hooks_are_ready() && page && transition == 2) {
    const onion::UiThreadRpcScope ui_rpc_scope;
    onion::shellui::settings::refresh(page);
    const std::string reset_id = plugin_progress_take_element_reset();
    if (!reset_id.empty()) {
      (void)onion::shellui::settings::reset_element(page, reset_id);
    }
  }
}

void SettingListCleanup_Hook(MonoObject *page) {
  onion::shellui::settings::release(page);
  const auto &hooks = onion::shellui::runtime().hooks;
  if (hooks.setting_list_cleanup)
    hooks.setting_list_cleanup(page);
}
