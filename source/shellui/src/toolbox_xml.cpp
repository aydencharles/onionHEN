/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Extracted from mono_utils.cpp for module locality.
 * Dynamic settings pages are built via ps5ui::Page (fluent XML builder).
 */

#include "hooked_funcs.hpp"
#include "account_activator.h"
#include "defs.h"
#include "external_symbols.hpp"
#include "ipc.hpp"
#include "plugins_registry.hpp"
#include "ps5_settings_ui.hpp"
#include "settings_page_refresh.hpp"
#include "toolbox_i18n.hpp"
#include "toolbox_values.hpp"
#include "dynamic_ui_runtime.hpp"
#include "external_plugin_ui.hpp"
#include "external_sprx_ui.hpp"
#include "onion_cjson.hpp"

#include <dirent.h>
#include <algorithm>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>

#include "shellui_state.hpp"
#include "shellui_payload_state.hpp"
#include "toolbox_helpers.hpp"
#include "overlay_metrics.hpp"
#include "toolbox_route.hpp"

#include <onion/net.h>
#include <onion/payload_identity.h>

bool get_running_app_tid(std::string& title_id, int& big_app_id);

namespace {

constexpr const char* kIconPlugins =
    "/user/data/OnionHEN/assets/icon_xml_plugins.png";

/* Defined with the other dynamic control helpers below. */
std::string toolbox_val(const char* id, const char* fallback);

/** Payload .elf only (OnionHEN no longer supports .plugin packages). */
std::string payload_list_status(const PayloadEntry& entry) {
  const bool running = shellui_payload_is_running(entry.tid.c_str());
  const bool auto_start = if_exists((entry.shellui_path + ".auto_start").c_str());
  if (running && auto_start)
    return toolbox_i18n::tr("payload.status.running_autostart");
  if (running)
    return toolbox_i18n::tr("payload.status.running");
  if (auto_start)
    return toolbox_i18n::tr("payload.status.stopped_autostart");
  return toolbox_i18n::tr("payload.status.stopped");
}

void append_payload_entry(const std::string& directory,
                          const char* filename) {
  if (!toolbox::is_payload_elf_name(filename))
    return;
  if (toolbox::display_path_for_ui(directory) == "/data/OnionHEN/payloads" &&
      toolbox::is_legacy_payload_staging_name(filename))
    return;

  const std::string path = directory + "/" + filename;
  char identity[ONION_PAYLOAD_IDENTITY_SIZE] = {};
  if (!onion_payload_identity_from_path(path.c_str(), identity,
                                        sizeof(identity))) {
    LOG_ERROR("Skipping payload with invalid path: %s", path.c_str());
    return;
  }
  /* Confirm file is readable (ELF magic checked at launch). */
  const int fd = open(path.c_str(), O_RDONLY, 0);
  if (fd < 0) {
    LOG_ERROR("Failed to open payload: %s", path.c_str());
    return;
  }
  close(fd);

  LOG_DEBUG("Found payload: %s key=%s", path.c_str(), identity);

  char canonical[ONION_PAYLOAD_PATH_SIZE];
  if (!onion_payload_canonical_path(path.c_str(), canonical, sizeof(canonical)))
    return;

  PayloadEntry entry;
  entry.shellui_path = path;
  entry.tid = identity;
  entry.path = canonical;
  entry.name = filename;
  entry.version = "";
  entry.id = identity;
  const auto existing = std::find_if(
      g_ui.payloads_list.begin(), g_ui.payloads_list.end(),
      [&](const PayloadEntry& item) { return item.id == entry.id; });
  if (existing != g_ui.payloads_list.end()) {
    LOG_ERROR("Skipping Payload with colliding identity: %s", path.c_str());
    return;
  }

  if (!onion_payload_config_load(path.c_str(), &entry.config))
    LOG_WARN("Invalid payload config, using defaults: %s", path.c_str());
  g_ui.payloads_list.push_back(std::move(entry));
}

std::string join_authors(cJSON* root) {
  std::unordered_set<std::string> seen;
  std::string joined;
  bool first = true;
  cJSON* authors = onion_cjson::item(root, "authors");
  if (!cJSON_IsArray(authors))
    return joined;

  cJSON* author = nullptr;
  cJSON_ArrayForEach(author, authors) {
    const char* value = onion_cjson::string_value(author);
    if (!value || !seen.insert(value).second)
      continue;
    if (!first)
      joined += ", ";
    joined += value;
    first = false;
  }
  return joined;
}

template <typename G>
void append_cheat_array(G& page, cJSON* cheats,
                        const std::string& game_name, bool can_toggle,
                        const std::string& session_id) {
  if (!cJSON_IsArray(cheats))
    return;

  cJSON* entry = nullptr;
  cJSON_ArrayForEach(entry, cheats) {
    const std::string name = onion_cjson::string_item(entry, "name", "");
    std::string desc =
        onion_cjson::string_item(entry, "description", "");
    if (desc.empty())
      desc = toolbox_i18n::tr("cheats.on_off");
    const bool enabled = onion_cjson::bool_item(entry, "enabled");
    const std::string key = onion_cjson::string_item(entry, "key", "");
    if (can_toggle) {
      const std::string id_attr = "id_cheat_" + session_id + "|" + key;
      g_ui.set_cheat_toggle(id_attr, enabled);
      page.toggle(id_attr, name, enabled, std::nullopt, desc);
    } else {
      /* Browse entries are informational. They must never enter the runtime
       * toggle route, even if a stale page event arrives after navigation. */
      page.button("id_cheat_view_" + key, name,
                  toolbox_i18n::format("cheats.enable_fmt", game_name.c_str(),
                            name.c_str()),
                  desc);
    }
  }
}

template <typename G>
void append_cheat_entries(G& page, cJSON* root,
                          const std::string& game_name, bool can_toggle,
                          const std::string& session_id) {
  cJSON* groups = onion_cjson::item(root, "groups");
  if (!cJSON_IsArray(groups) || cJSON_GetArraySize(groups) == 0) {
    append_cheat_array(page, onion_cjson::item(root, "cheats"), game_name,
                       can_toggle, session_id);
    return;
  }

  int group_index = 0;
  cJSON* group = nullptr;
  cJSON_ArrayForEach(group, groups) {
    const std::string format = onion_cjson::string_item(group, "format", "");
    const std::string source_id =
        onion_cjson::string_item(group, "sourceId", "");
    const std::string authors = join_authors(group);
    std::string heading =
        format.empty() ? toolbox_i18n::tr("cheats.group.unnamed") : format;
    if (!source_id.empty())
      heading += " / " + source_id;
    if (!authors.empty())
      heading += " / " + authors;
    /* U+3000: Settings needs a title to keep the row. Skip before the first source. */
    if (group_index > 0)
      page.label("id_cheat_group_spacer_" + std::to_string(group_index), "　",
                 ps5ui::Style::Center);
    page.label("id_cheat_group_" + std::to_string(group_index++), heading,
               ps5ui::Style::Center);
    append_cheat_array(page, onion_cjson::item(group, "cheats"), game_name,
                       can_toggle, session_id);
  }
}

} // namespace

void generate_account_xml(std::string& xml_buffer) {
  Activator activator(true);
  ps5ui::Page page("id_account_activation", toolbox_i18n::tr("account.title"));
  page.root_style(ps5ui::Style::Center);

  if (!activator.Valid()) {
    page.label("id_account_error", toolbox_i18n::tr("account.error.read"),
               ps5ui::Style::Center);
    xml_buffer = page.build();
    return;
  }

  const char* username = activator.currentUser.Username.empty()
                             ? "-"
                             : activator.currentUser.Username.c_str();
  page.label("id_account_user",
             toolbox_i18n::format("account.user_fmt", username),
             ps5ui::Style::Center);

  if (!activator.IsNotActivated()) {
    char id_hex[17] = {};
    std::snprintf(id_hex, sizeof(id_hex), "%016llX",
                  static_cast<unsigned long long>(activator.currentUser.accountID));
    page.label("id_account_status", toolbox_i18n::tr("account.status.activated"),
               ps5ui::Style::Center)
        .label("id_account_id", toolbox_i18n::format("account.id_fmt", id_hex),
               ps5ui::Style::Center);
  } else {
    page.label("id_account_status",
               toolbox_i18n::tr("account.status.not_activated"),
               ps5ui::Style::Center)
        .label("id_account_warning", toolbox_i18n::tr("account.warning"),
               ps5ui::Style::Center)
        .button("id_activate_account", toolbox_i18n::tr("account.activate"),
                toolbox_i18n::tr("account.activate.sub"), std::nullopt,
                std::nullopt, ps5ui::Style::Center,
                toolbox_i18n::tr("account.activate.confirm"),
                toolbox_i18n::tr("account.activate.confirm_phrase"));
  }

  xml_buffer = page.build();
}

static bool payloads_model(ps5ui::Node& model) {
  static const std::vector<std::string> kPayloadDirs = {
      "/user/data/OnionHEN/payloads",
      "/user/data/onionhen/payloads",
      "/data/OnionHEN/payloads",
      "/data/onionhen/payloads",
      "/usb0/OnionHEN/payloads",
      "/usb0/onionhen/payloads",
      "/usb1/OnionHEN/payloads",
      "/usb1/onionhen/payloads",
      "/usb2/OnionHEN/payloads",
      "/usb2/onionhen/payloads",
      "/usb3/OnionHEN/payloads",
      "/usb3/onionhen/payloads",
  };

  g_ui.payloads_list.clear();
  ps5ui::Page page("id_payload", toolbox_i18n::tr("payload.title"));

  for (const auto& directory : kPayloadDirs) {
    DIR* dir = opendir(directory.c_str());
    if (!dir) {
      LOG_ERROR("Failed to open directory: %s", directory.c_str());
      continue;
    }
    while (struct dirent* entry = readdir(dir))
      append_payload_entry(directory, entry->d_name);
    closedir(dir);
  }

  std::sort(g_ui.payloads_list.begin(), g_ui.payloads_list.end(),
            [](const PayloadEntry& a, const PayloadEntry& b) {
              return onion_payload_compare(a.config.priority, a.path.c_str(),
                                           b.config.priority, b.path.c_str()) < 0;
            });
  for (const auto& entry : g_ui.payloads_list) {
    const std::string status = payload_list_status(entry);
    page.link("id_payload_item_" + entry.id, entry.name,
              toolbox::payload_config_xml(entry.id),
              toolbox_i18n::format("payload.status.schedule_fmt", status.c_str(),
                                   entry.config.priority, entry.config.delay_seconds),
              kIconPlugins);
  }
  model = page.root();
  return true;
}

void generate_payload_xml(std::string& xml_buffer) {
  ps5ui::Node model;
  payloads_model(model);
  xml_buffer = onion::shellui::settings::publish(model, payloads_model);
}

void generate_payload_config_xml(std::string& xml_buffer,
                                 const std::string& payload_id) {
  const auto found = std::find_if(
      g_ui.payloads_list.begin(), g_ui.payloads_list.end(),
      [&](const PayloadEntry& entry) { return entry.id == payload_id; });
  if (found == g_ui.payloads_list.end()) {
    ps5ui::Page page("id_payload_config", toolbox_i18n::tr("payload.title"));
    page.label("id_payload_missing", toolbox_i18n::tr("payload.missing"));
    xml_buffer = page.build();
  } else {
    const bool running = shellui_payload_is_running(found->tid.c_str());
    const std::string auto_path = found->shellui_path + ".auto_start";
    const bool auto_start = if_exists(auto_path.c_str());
    onion_payload_config_load(found->shellui_path.c_str(), &found->config);
    ps5ui::Page page("id_payload_config", found->name);
    page.label("id_payload_path", found->path)
        .toggle("id_payload_run_" + found->id,
                toolbox_i18n::tr("payload.current_session"), running,
                toolbox_i18n::tr("payload.current_session.sub"))
        .toggle("id_payload_autostart_" + found->id,
                toolbox_i18n::tr("payload.next_autostart"), auto_start,
                toolbox_i18n::tr("payload.next_autostart.sub"))
        .text_field("id_payload_priority_" + found->id,
                    toolbox_i18n::tr("payload.priority"),
                    toolbox_i18n::tr("payload.priority.sub"), "number", "1", "3",
                    std::nullopt, std::nullopt, std::nullopt,
                    std::to_string(found->config.priority))
        .text_field("id_payload_delay_" + found->id,
                    toolbox_i18n::tr("payload.delay"),
                    toolbox_i18n::tr("payload.delay.sub"), "number", "1", "3",
                    std::nullopt, std::nullopt, std::nullopt,
                    std::to_string(found->config.delay_seconds));
    struct stat installed {};
    if (toolbox::is_installed_payload_path(found->shellui_path) &&
        toolbox::has_real_payload_directory(found->shellui_path) &&
        lstat(found->shellui_path.c_str(), &installed) == 0 &&
        S_ISREG(installed.st_mode)) {
      page.button("id_payload_delete_" + found->id,
                  toolbox_i18n::tr("payload.delete"),
                  toolbox_i18n::tr("payload.delete_running"),
                  std::nullopt, std::nullopt, ps5ui::Style::None,
                  toolbox_i18n::tr("payload.delete.confirm"),
                  toolbox_i18n::tr("account.activate.confirm_phrase"));
    }
    xml_buffer = page.build();
  }
}

void generate_overlay_metric_xml(std::string& xml_buffer,
                                 const std::string& metric_id) {
  const auto *row = onion::overlay::metric_ui_by_name(metric_id);
  if (!row) {
    ps5ui::Page page("id_overlay_metric", toolbox_i18n::tr("overlay.group"));
    page.label("id_overlay_metric_missing",
               toolbox_i18n::tr("overlay.group.sub"));
    xml_buffer = page.build();
    return;
  }

  const onion::Settings cfg = shellui_settings();
  ps5ui::Page page("id_overlay_metric", toolbox_i18n::tr(row->title_key));
  page.toggle(row->enable_id, toolbox_i18n::tr(row->title_key),
              onion::overlay::metric_toggle_on(cfg, row->metric),
              toolbox_i18n::tr(row->desc_key))
      .list(
          row->order_id, toolbox_i18n::tr("overlay.item.order"),
          [](ps5ui::ListBuilder& L) {
            L.item("id_overlay_order_1", "1", "1")
                .item("id_overlay_order_2", "2", "2")
                .item("id_overlay_order_3", "3", "3")
                .item("id_overlay_order_4", "4", "4")
                .item("id_overlay_order_5", "5", "5")
                .item("id_overlay_order_6", "6", "6");
          },
          toolbox_i18n::tr("overlay.item.order.sub"),
          std::to_string(
              onion::overlay_metric_position(cfg.overlay_order, row->metric)));
  if (row->metric == onion::kOverlayMetricCpu) {
    page.toggle("id_all_cpu_usage", toolbox_i18n::tr("overlay.cpu_all"),
                cfg.all_cpu_usage,
                toolbox_i18n::tr("overlay.cpu_all.desc"));
  }
  xml_buffer = page.build();
}

static bool overlay_metrics_model(ps5ui::Node &model) {
  constexpr const char *kIcon =
      "/user/data/OnionHEN/assets/icon_xml_overlay.png";
  const onion::Settings cfg = shellui_settings();
  ps5ui::Page page("id_overlay_metrics", toolbox_i18n::tr("overlay.items"));
  auto order = cfg.overlay_order;
  onion::overlay_normalize_order(order);
  for (int metric : order) {
    const auto *row = onion::overlay::metric_ui_by_metric(metric);
    if (!row)
      continue;
    const int pos = onion::overlay_metric_position(cfg.overlay_order, metric);
    const bool on = onion::overlay::metric_toggle_on(cfg, metric);
    page.link(std::string("id_overlay_item_") + row->name,
              toolbox_i18n::tr(row->title_key),
              toolbox::overlay_metric_xml(row->name),
              toolbox_i18n::format(on ? "overlay.item.status_on_fmt"
                                      : "overlay.item.status_off_fmt",
                                   pos),
              kIcon);
  }
  model = page.root();
  return true;
}

void generate_overlay_metrics_xml(std::string &xml_buffer) {
  ps5ui::Node model;
  overlay_metrics_model(model);
  xml_buffer = onion::shellui::settings::publish(model, overlay_metrics_model);
}

static bool plugins_model(ps5ui::Node &model) {
  using namespace onion::plugins;

  ps5ui::Page page("id_plugins", toolbox_i18n::tr("plugins.title"));

  /* The same model supplies initial XML and updates to existing elements. */
  for (const auto &d : kRegistry) {
    page.link(d.toggle_id, toolbox_i18n::tr(d.title_key), d.config_xml,
              toolbox_i18n::tr(d.sub_key));
  }

  const auto settings = onion::shellui::dynamic_ui::plugin_settings_links();
  const auto inventory = onion::shellui::external_plugins::append_inventory(
      page, settings);
  onion::shellui::dynamic_ui::append_plugin_links(page, settings, inventory.matched_settings);

  model = page.root();
  return inventory.available;
}

static bool sprx_model(ps5ui::Node &model) {
  ps5ui::Page page("id_sprx", toolbox_i18n::tr("sprx.title"));
  const bool available = onion::shellui::external_sprx::append_inventory(page);
  model = page.root();
  return available;
}

void generate_plugins_xml(std::string &xml_buffer) {
  ps5ui::Node model;
  plugins_model(model);
  xml_buffer = onion::shellui::settings::publish(model, plugins_model);
}

void generate_sprx_xml(std::string &xml_buffer) {
  ps5ui::Node model;
  sprx_model(model);
  xml_buffer = onion::shellui::settings::publish(model, sprx_model);
}

static bool builtin_plugin_model(ps5ui::Node &model) {
  ps5ui::Page page("id_plugin_config", toolbox_i18n::tr("plugins.title"));
  model = page.root();
  return true;
}

void generate_plugin_config_xml(std::string &xml_buffer) {
  ps5ui::Node model;
  builtin_plugin_model(model);
  xml_buffer = onion::shellui::settings::publish(model, builtin_plugin_model);
}

void generate_cheats_xml(std::string& new_xml, std::string& not_open_tid,
                         bool running_as_debug_settings, bool show_while_not_open) {
  const std::string list_id =
      running_as_debug_settings ? "id_debug_settings" : "id_cheat_title";

  int appid = -1;
  std::string running_tid;
  g_ui.is_game_open = get_running_app_tid(running_tid, appid);
  g_ui.is_current_game_open =
      g_ui.is_game_open &&
      running_tid == (show_while_not_open ? not_open_tid : running_tid);

  if (!g_ui.is_game_open && !show_while_not_open) {
    ps5ui::Page page(list_id, toolbox_i18n::tr("cheats.none"));
    page.label("id_cheat_no_game", toolbox_i18n::tr("cheats.none.hint"),
               ps5ui::Style::Center);
    new_xml = page.build();
    return;
  }

  const std::string target_tid =
      show_while_not_open ? not_open_tid : running_tid;
  IPC_Client& client = IPC_Client::get_instance(true);

  onion_bigapp_process_t process{};
  int process_result = -1;
  if (g_ui.is_current_game_open) {
    process_result = onion_resolve_running_bigapp(&process);
    if (process_result == -2 && process.pid > 0) {
      LOG_WARN("[cheats] runtime process identity is ambiguous result=%d; "
               "using best match pid=%d process='%s'",
               process_result, static_cast<int>(process.pid),
               process.process_name);
    } else if (process_result != 0) {
      LOG_WARN("[cheats] runtime process identity unavailable result=%d; "
               "falling back to read-only browse",
               process_result);
    }
  }
  const bool have_process = process.pid > 0 &&
                            process.session_generation != 0 &&
                            process.process_name[0] != '\0';
  const bool runtime_request =
      g_ui.is_game_open && g_ui.is_current_game_open && have_process &&
      (process_result == 0 || process_result == -2);
  const std::string mode = runtime_request ? "runtime" : "browse";
  const int cheat_pid = runtime_request ? process.pid : 0;
  std::string json_string;
  if (!client.get_game_cheats(target_tid, json_string, mode, cheat_pid,
                              runtime_request ? process.appid : 0,
                              runtime_request ? process.process_name : "",
                              runtime_request ? process.session_generation : 0)) {
    json_string.clear();
  }

  onion_cjson::Root res_json(json_string);
  std::string display_ver = toolbox_i18n::tr("cheats.ver_unknown");
  if (res_json) {
    const std::string version =
        onion_cjson::string_item(res_json.get(), "version", "");
    if (!version.empty()) {
      display_ver = version;
    }
  } else if (!json_string.empty()) {
    LOG_ERROR("Failed to parse json from cheat response!");
  }

  ps5ui::Page page(list_id, toolbox_i18n::format("cheats.title_fmt",
                                                 target_tid.c_str(),
                                                 display_ver.c_str()));
  if (!g_ui.is_game_open && show_while_not_open) {
    page.label("id_cheat_disclaimer",
               toolbox_i18n::format("cheats.not_running_fmt", target_tid.c_str()),
               ps5ui::Style::Center);
  }
  if (!res_json) {
    page.label("id_cheat_missing", toolbox_i18n::tr("cheats.missing"),
               ps5ui::Style::Center);
    new_xml = page.build();
    return;
  }

  const std::string game_name =
      onion_cjson::string_item(res_json.get(), "name", "");
  page.label("id_cheat_title", "★ " + game_name + " ★", ps5ui::Style::Center);

  const std::string authors = join_authors(res_json.get());
  page.label("credits", toolbox_i18n::format("cheats.authors_fmt", authors.c_str()),
             ps5ui::Style::Center);

  append_cheat_entries(
      page, res_json.get(), game_name,
      onion_cjson::bool_item(res_json.get(), "canToggle"),
      onion_cjson::string_item(res_json.get(), "sessionId", ""));
  new_xml = page.build();
}

static void render_game_patches_page(std::string& new_xml,
                                     const std::string& list_id,
                                     const std::string& target_tid,
                                     bool show_back_hint) {
  (void)show_back_hint;
  int appid = -1;
  std::string running_tid;
  const bool game_open = get_running_app_tid(running_tid, appid);
  const bool is_running_target = game_open && running_tid == target_tid;

  onion_bigapp_process_t process{};
  int process_result = -1;
  if (is_running_target) {
    process_result = onion_resolve_running_bigapp(&process);
  }
  const bool have_process = process.pid > 0 &&
                            process.session_generation != 0 &&
                            process.process_name[0] != '\0';
  const bool runtime_request =
      is_running_target && have_process &&
      (process_result == 0 || process_result == -2);

  IPC_Client& client = IPC_Client::get_instance(true);
  std::string json_string;
  if (!client.get_game_patches(
          target_tid, json_string, runtime_request ? "runtime" : "browse",
          runtime_request ? process.pid : 0,
          runtime_request ? process.appid : 0,
          runtime_request ? process.process_name : "",
          runtime_request ? process.session_generation : 0)) {
    json_string.clear();
  }

  onion_cjson::Root res_json(json_string);
  std::string display_ver = toolbox_i18n::tr("cheats.ver_unknown");
  if (res_json) {
    const std::string version =
        onion_cjson::string_item(res_json.get(), "version", "");
    if (!version.empty()) {
      display_ver = version;
    }
  }

  ps5ui::Page page(list_id, toolbox_i18n::format("patches.title_fmt",
                                                 target_tid.c_str(),
                                                 display_ver.c_str()));
  if (!res_json) {
    page.label("id_patch_missing", toolbox_i18n::tr("patches.missing"),
               ps5ui::Style::Center);
    new_xml = page.build();
    return;
  }

  const std::string game_name =
      onion_cjson::string_item(res_json.get(), "name", target_tid.c_str());
  page.label("id_patch_game_title", "★ " + game_name + " ★",
             ps5ui::Style::Center);

  const std::string authors = join_authors(res_json.get());
  page.label("id_patch_credits",
             toolbox_i18n::format("cheats.authors_fmt", authors.c_str()),
             ps5ui::Style::Center);

  if (!is_running_target) {
    page.label("id_patch_hint_next_launch",
               toolbox_i18n::tr("patches.next_launch_hint"),
               ps5ui::Style::Center);
  }

  cJSON* patches = cJSON_GetObjectItem(res_json.get(), "patches");
  if (!cJSON_IsArray(patches) || cJSON_GetArraySize(patches) == 0) {
    page.label("id_patch_none", toolbox_i18n::tr("patches.missing"),
               ps5ui::Style::Center);
    new_xml = page.build();
    return;
  }

  const int count = cJSON_GetArraySize(patches);
  for (int i = 0; i < count; ++i) {
    cJSON* item = cJSON_GetArrayItem(patches, i);
    if (!cJSON_IsObject(item))
      continue;
    const std::string key = onion_cjson::string_item(item, "key", "");
    const std::string name = onion_cjson::string_item(item, "name", "");
    if (key.empty() || name.empty())
      continue;
    const std::string desc = onion_cjson::string_item(item, "description", "");
    const std::string module = onion_cjson::string_item(item, "module", "");
    const bool enabled = onion_cjson::bool_item(item, "enabled");
    const bool applied = onion_cjson::bool_item(item, "applied");

    std::string sub;
    if (is_running_target && applied) {
      sub = toolbox_i18n::tr("patches.status.applied");
    } else if (enabled) {
      sub = toolbox_i18n::tr("patches.status.enabled_next");
    }
    if (!module.empty() && module != "eboot.bin") {
      if (!sub.empty())
        sub += " · ";
      sub += module;
    }
    if (!desc.empty()) {
      if (!sub.empty())
        sub += " · ";
      sub += desc;
    }

    const std::string ctrl_id = "id_patch_" + target_tid + "|" + key;
    g_ui.set_patch_toggle(ctrl_id, enabled);
    page.toggle(ctrl_id, name, enabled,
                sub.empty() ? std::nullopt : std::optional<std::string>(sub));
  }

  new_xml = page.build();
}

void generate_patches_xml(std::string& new_xml, std::string& not_open_tid,
                          bool running_as_debug_settings,
                          bool show_while_not_open) {
  const std::string list_id =
      running_as_debug_settings ? "id_debug_settings" : "id_patches_list";

  if (show_while_not_open && !not_open_tid.empty()) {
    render_game_patches_page(new_xml, list_id, not_open_tid, false);
    return;
  }

  int appid = -1;
  std::string running_tid;
  if (get_running_app_tid(running_tid, appid) && !running_tid.empty()) {
    render_game_patches_page(new_xml, list_id, running_tid, false);
    return;
  }

  /* No game running: list every game that has XML patches in /data/OnionHEN/patches/xml/. */
  IPC_Client& client = IPC_Client::get_instance(true);
  std::string json_string;
  if (!client.list_patch_games(json_string)) {
    json_string.clear();
  }

  ps5ui::Page page(list_id, toolbox_i18n::tr("patches.link"));
  onion_cjson::Root res_json(json_string);
  cJSON* games = res_json ? cJSON_GetObjectItem(res_json.get(), "games") : nullptr;
  if (!cJSON_IsArray(games) || cJSON_GetArraySize(games) == 0) {
    page.label("id_patches_empty", toolbox_i18n::tr("patches.empty_dir"),
               ps5ui::Style::Center);
    new_xml = page.build();
    return;
  }

  const int count = cJSON_GetArraySize(games);
  for (int i = 0; i < count; ++i) {
    cJSON* g = cJSON_GetArrayItem(games, i);
    if (!cJSON_IsObject(g))
      continue;
    const std::string tid = onion_cjson::string_item(g, "titleId", "");
    const std::string title = onion_cjson::string_item(g, "name", tid.c_str());
    const int enabled_count = onion_cjson::int_item(g, "enabledCount");
    if (tid.empty())
      continue;
    std::string sub = tid;
    if (enabled_count > 0) {
      sub += " · ";
      sub += toolbox_i18n::format("patches.enabled_count_fmt", enabled_count);
    }
    page.link("id_patch_game_" + tid, title, toolbox::patch_game_xml(tid), sub);
  }
  new_xml = page.build();
}

void generate_patch_game_xml(std::string& new_xml, const std::string& tid) {
  render_game_patches_page(new_xml, "id_patch_game_page", tid, true);
}

namespace {

constexpr const char* kIconPkg =
    "/user/data/OnionHEN/assets/icon_xml_package.png";
constexpr const char* kIconGame = "/user/data/OnionHEN/assets/icon_xml_game.png";
constexpr const char* kIconCheats =
    "/user/data/OnionHEN/assets/icon_xml_cheats.png";
constexpr const char* kIconDownload =
    "/user/data/OnionHEN/assets/icon_xml_download.png";
constexpr const char* kIconMonitor =
    "/user/data/OnionHEN/assets/icon_xml_monitor.png";
constexpr const char* kIconAccount =
    "/user/data/OnionHEN/assets/icon_xml_account.png";
constexpr const char* kIconSettings =
    "/user/data/OnionHEN/assets/icon_xml_settings.png";
constexpr const char* kIconShortcuts =
    "/user/data/OnionHEN/assets/icon_xml_shortcuts.png";
constexpr const char* kIconDebug =
    "/user/data/OnionHEN/assets/icon_xml_debug.png";
constexpr const char* kIconAbout =
    "/user/data/OnionHEN/assets/icon_xml_about.png";
constexpr const char* kIconOverlay =
    "/user/data/OnionHEN/assets/icon_xml_overlay.png";
constexpr const char* kIconTitleId =
    "/user/data/OnionHEN/assets/icon_xml_title_id.png";
constexpr const char* kIconMenuOption =
    "/user/data/OnionHEN/assets/icon_xml_menu_option.png";
constexpr const char* kIconFan =
    "/user/data/OnionHEN/assets/icon_xml_fan.png";
constexpr const char* kIconRestMode =
    "/user/data/OnionHEN/assets/icon_xml_restmode.png";
constexpr const char* kIconHardDrive =
    "/user/data/OnionHEN/assets/icon_xml_hardrive.png";
constexpr const char* kIconDiscLicense =
    "/user/data/OnionHEN/assets/icon_xml_disc_license.png";
constexpr const char* kIconNetwork =
    "/user/data/OnionHEN/assets/icon_xml_network.png";
constexpr const char* kIconSave =
    "/user/data/OnionHEN/assets/icon_xml_save.png";
constexpr const char* kIconFolder =
    "/user/data/OnionHEN/assets/icon_xml_folder.png";
constexpr const char* kIconDonations =
    "/user/data/OnionHEN/assets/icon_xml_donations.png";
constexpr const char* kIconThanks =
    "/user/data/OnionHEN/assets/icon_xml_thanks.png";
constexpr const char* kIconProject =
    "/user/data/OnionHEN/assets/icon_xml_project.png";
constexpr const char* kIconAuthorAvatar =
    "/user/data/OnionHEN/assets/icon_xml_author_avatar.png";
constexpr const char* kIconDonatorLjf =
    "/user/data/OnionHEN/assets/icon_xml_donator_ljf.png";
constexpr const char* kIconDonatorSzx =
    "/user/data/OnionHEN/assets/icon_xml_donator_szx.png";
constexpr const char* kIconDonatorAglx =
    "/user/data/OnionHEN/assets/icon_xml_donator_aglx.png";
constexpr const char* kIconDonatorXiaomao =
    "/user/data/OnionHEN/assets/icon_xml_donator_xiaomao.png";
constexpr const char* kIconDonatorXie =
    "/user/data/OnionHEN/assets/icon_xml_donator_xie.png";

bool toolbox_on(const char* id) {
  return resolve_toolbox_control_value(id) == "1";
}

std::string toolbox_val(const char* id, const char* fallback = "0") {
  std::string v = resolve_toolbox_control_value(id);
  return v.empty() ? fallback : v;
}

std::string fmt_toolbox_fs(const char* path, const char* label) {
  if (std::strcmp(path, "/mnt/usb0") == 0) {
    struct stat st_usb {}, st_mnt {};
    if (::stat(path, &st_usb) != 0 || ::stat("/mnt", &st_mnt) != 0 ||
        st_usb.st_dev == st_mnt.st_dev) {
      return std::string(label) + ": Not mounted";
    }
  }
  struct statvfs sv {};
  if (::statvfs(path, &sv) != 0 || sv.f_blocks == 0)
    return std::string(label) + ": Not mounted";
  const double free_gb = (static_cast<double>(sv.f_bavail) * sv.f_frsize) / (1024.0 * 1024.0 * 1024.0);
  const double tot_gb = (static_cast<double>(sv.f_blocks) * sv.f_frsize) / (1024.0 * 1024.0 * 1024.0);
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%s: %.1f GB free / %.1f GB", label, free_gb, tot_gb);
  return std::string(buf);
}

void append_toolbox_pkg_group(ps5ui::Group& g) {
  char ip_buf[ONION_NET_IP_ADDRESS_SIZE] = {};
  const bool ip_ok =
      (onion_net_get_ip_address(ip_buf, sizeof(ip_buf)) == ONION_NET_IP_OK);
  const std::string webui_url =
      std::string("http://") + (ip_ok ? ip_buf : "<PS5-IP>") + ":9080/";

  g.group(
       "id_pkg_installer_menu", toolbox_i18n::tr("pkg.installer"),
       [](ps5ui::Group& p) {
         p.link("id_game_package_installer",
                toolbox_i18n::tr("pkg.installer.native"),
                "PkgInstaller/data/pkginstaller.xml",
                toolbox_i18n::tr("pkg.installer.native.sub"), kIconPkg)
             .link("id_custom_pkg_installer",
                   toolbox_i18n::tr("pkg.installer.custom"),
                   "file_browser_pkg.xml",
                   toolbox_i18n::tr("pkg.installer.custom.sub"), kIconPkg);
       },
       toolbox_i18n::tr("pkg.installer.sub"), kIconPkg,
       "id_game_package_installer")
      .group(
          "id_remote_pkg_webui", toolbox_i18n::tr("pkg.remote_webui"),
          [&webui_url](ps5ui::Group& r) {
            r.label("id_remote_pkg_url",
                    toolbox_i18n::format("pkg.remote_webui.url_fmt",
                                         webui_url.c_str()),
                    ps5ui::Style::Center)
                .label("id_remote_pkg_step1",
                       toolbox_i18n::tr("pkg.remote_webui.step1"))
                .label("id_remote_pkg_step2",
                       toolbox_i18n::tr("pkg.remote_webui.step2"))
                .label("id_remote_pkg_step3",
                       toolbox_i18n::tr("pkg.remote_webui.step3"))
                .label("id_remote_pkg_cli",
                       toolbox_i18n::format("pkg.remote_webui.cli_fmt",
                                            webui_url.c_str()));
          },
          toolbox_i18n::format("pkg.remote_webui.sub_fmt", webui_url.c_str()),
          kIconNetwork)
      .group(
          "id_toolbox_storage", "Storage & Backups",
          [&webui_url](ps5ui::Group& s) {
            s.label("id_storage_data", fmt_toolbox_fs("/data", "/data"))
                .label("id_storage_user", fmt_toolbox_fs("/user", "/user"))
                .label("id_storage_usb0", fmt_toolbox_fs("/mnt/usb0", "USB (/mnt/usb0)"))
                .label("id_storage_webui_hint",
                       "Save Backup/Restore, DB Backup & Diag .zip: " + webui_url);
          },
          "View /data, /user, and USB0 free space", kIconSave)
      .link("id_game_add_content_manager", toolbox_i18n::tr("pkg.add_content"),
            "Addcontent/data/addcontent.xml",
            toolbox_i18n::tr("pkg.add_content.sub"), kIconPkg);
}

void append_toolbox_payloads_group(ps5ui::Group& g) {
  g.link("id_payloads", toolbox_i18n::tr("payloads.link"), "payloads.xml",
         toolbox_i18n::tr("payloads.link.sub"), kIconPlugins)
      .link("id_plugins", toolbox_i18n::tr("plugins.link"), "plugins.xml",
            toolbox_i18n::tr("plugins.link.sub"), kIconPlugins)
      .link("id_sprx", toolbox_i18n::tr("sprx.link"), "sprx.xml",
            toolbox_i18n::tr("sprx.link.sub"), kIconPlugins);
}

void append_toolbox_game_group(ps5ui::Group& g) {
  g.link("id_patches", toolbox_i18n::tr("patches.link"), "patches.xml",
         toolbox_i18n::tr("patches.link.sub"), kIconCheats)
      .link("id_cheats", toolbox_i18n::tr("cheats.link"), "cheats.xml",
            toolbox_i18n::tr("cheats.link.sub"), kIconCheats)
      .button("id_download_cheats", toolbox_i18n::tr("cheats.repo.download"),
              toolbox_i18n::tr("cheats.repo.download.desc"), std::nullopt,
              kIconDownload, ps5ui::Style::None,
              toolbox_i18n::tr("cheats.repo.download.confirm"),
              toolbox_i18n::tr("cheats.repo.download.confirm_phrase"))
      .button("id_download_patches", toolbox_i18n::tr("patches.repo.download"),
              toolbox_i18n::tr("patches.repo.download.desc"), std::nullopt,
              kIconDownload, ps5ui::Style::None,
              toolbox_i18n::tr("patches.repo.download.confirm"),
              toolbox_i18n::tr("patches.repo.download.confirm_phrase"))
      .toggle("id_unlock_hfr_vrr", toolbox_i18n::tr("display.unlock_hfr_vrr"),
              toolbox_on("id_unlock_hfr_vrr"),
              toolbox_i18n::tr("display.unlock_hfr_vrr.sub"), std::nullopt,
              kIconGame)
      .toggle("id_force_120hz", toolbox_i18n::tr("display.force_120hz"),
              toolbox_on("id_force_120hz"),
              toolbox_i18n::tr("display.force_120hz.sub"), std::nullopt,
              kIconGame);
}

void append_toolbox_network_group(ps5ui::Group& g) {
  Activator activator(true);
  std::optional<std::string> remote_play_alert;
  if (!activator.Valid()) {
    remote_play_alert = toolbox_i18n::tr("account.error.read");
  } else if (activator.IsNotActivated()) {
    remote_play_alert =
        std::string(toolbox_i18n::tr("account.status.not_activated")) + "\n" +
        toolbox_i18n::tr("group.network") + " > " +
        toolbox_i18n::tr("account.link") + "\n" +
        toolbox_i18n::tr("account.link.sub");
  }

  if (remote_play_alert) {
    // Legacy Settings only drives its confirm Alert flow for button elements.
    // The handler consumes this non-navigating entry after confirmation.
    g.button("id_remote_play", toolbox_i18n::tr("remote_play.title"),
             toolbox_i18n::tr("remote_play.sub"), std::nullopt, kIconNetwork,
             ps5ui::Style::None, std::move(remote_play_alert),
             toolbox_i18n::tr("account.activate.confirm_phrase"));
  } else {
    g.link("id_remote_play", toolbox_i18n::tr("remote_play.title"),
           "remote_play.xml", toolbox_i18n::tr("remote_play.sub"),
           kIconNetwork);
  }
}

void append_toolbox_display_group(ps5ui::Group& g) {
  g.group(
       "id_overlay_opts", toolbox_i18n::tr("overlay.group"),
       [](ps5ui::Group& o) {
         o.toggle("id_overlay_enabled", toolbox_i18n::tr("overlay.enabled"),
                  toolbox_on("id_overlay_enabled"), std::nullopt,
                  toolbox_i18n::tr("overlay.enabled.desc"))
             .toggle("id_overlay_background",
                     toolbox_i18n::tr("overlay.background"),
                     toolbox_on("id_overlay_background"), std::nullopt,
                     toolbox_i18n::tr("overlay.background.desc"))
             .list("id_overlay_change_pos", toolbox_i18n::tr("overlay.pos"),
                   [](ps5ui::ListBuilder& L) {
                     L.item("id_overlay_pos_1",
                            toolbox_i18n::tr("overlay.pos.top"), "0")
                         .item("id_overlay_pos_3",
                               toolbox_i18n::tr("overlay.pos.bottom"), "2");
                   },
                   toolbox_i18n::tr("overlay.pos.sub"),
                   toolbox_val("id_overlay_change_pos"))
             .list("id_overlay_align", toolbox_i18n::tr("overlay.align"),
                   [](ps5ui::ListBuilder& L) {
                     L.item("id_overlay_align_left",
                            toolbox_i18n::tr("overlay.align.left"), "0")
                         .item("id_overlay_align_center",
                               toolbox_i18n::tr("overlay.align.center"), "1")
                         .item("id_overlay_align_right",
                               toolbox_i18n::tr("overlay.align.right"), "2");
                   },
                   toolbox_i18n::tr("overlay.align.sub"),
                   toolbox_val("id_overlay_align"))
             .list("id_overlay_font_size", toolbox_i18n::tr("overlay.font"),
                   [](ps5ui::ListBuilder& L) {
                     L.item("id_overlay_font_small",
                            toolbox_i18n::tr("overlay.font.small"), "0")
                         .item("id_overlay_font_medium",
                               toolbox_i18n::tr("overlay.font.medium"), "1")
                         .item("id_overlay_font_large",
                               toolbox_i18n::tr("overlay.font.large"), "2");
                   },
                   toolbox_i18n::tr("overlay.font.sub"),
                   toolbox_val("id_overlay_font_size"))
             .list("id_overlay_offset_x", toolbox_i18n::tr("overlay.offset_x"),
                   [](ps5ui::ListBuilder& L) {
                     L.item("id_ovx_m150", "-150 px", "-150")
                         .item("id_ovx_m100", "-100 px", "-100")
                         .item("id_ovx_m50", "-50 px", "-50")
                         .item("id_ovx_m20", "-20 px", "-20")
                         .item("id_ovx_0", "0 px", "0")
                         .item("id_ovx_p20", "+20 px", "20")
                         .item("id_ovx_p50", "+50 px", "50")
                         .item("id_ovx_p100", "+100 px", "100")
                         .item("id_ovx_p150", "+150 px", "150");
                   },
                   toolbox_i18n::tr("overlay.offset_x.sub"),
                   toolbox_val("id_overlay_offset_x"))
             .list("id_overlay_offset_y", toolbox_i18n::tr("overlay.offset_y"),
                   [](ps5ui::ListBuilder& L) {
                     L.item("id_ovy_m100", "-100 px", "-100")
                         .item("id_ovy_m50", "-50 px", "-50")
                         .item("id_ovy_m20", "-20 px", "-20")
                         .item("id_ovy_0", "0 px", "0")
                         .item("id_ovy_p20", "+20 px", "20")
                         .item("id_ovy_p50", "+50 px", "50")
                         .item("id_ovy_p100", "+100 px", "100");
                   },
                   toolbox_i18n::tr("overlay.offset_y.sub"),
                   toolbox_val("id_overlay_offset_y"))
             .link("id_overlay_items", toolbox_i18n::tr("overlay.items"),
                   "overlay_metrics.xml",
                   toolbox_i18n::tr("overlay.items.sub"), kIconOverlay);
       },
       toolbox_i18n::tr("overlay.group.sub"), kIconOverlay,
       "id_overlay_enabled")
      .toggle("id_disp_titleids", toolbox_i18n::tr("disp_tids"),
              toolbox_on("id_disp_titleids"), toolbox_i18n::tr("disp_tids.sub"),
              std::nullopt, kIconTitleId)
      .toggle("id_custom_game_opts", toolbox_i18n::tr("game_opts.toggle"),
              toolbox_on("id_custom_game_opts"),
              toolbox_i18n::tr("game_opts.toggle.sub"), std::nullopt,
              kIconMenuOption);
}

void append_toolbox_account_group(ps5ui::Group& g) {
  g.link("id_account_activation", toolbox_i18n::tr("account.link"),
         "account.xml", toolbox_i18n::tr("account.link.sub"), kIconAccount);
}

void append_toolbox_system_group(ps5ui::Group& g) {
  g.group(
       "id_group_fan", toolbox_i18n::tr("fan.group"),
       [](ps5ui::Group& f) {
         f.toggle("id_enable_fan_speed", toolbox_i18n::tr("fan.enable"),
                  toolbox_on("id_enable_fan_speed"),
                  toolbox_i18n::tr("fan.enable.sub"))
             .text_field("id_fan_speed", toolbox_i18n::tr("fan.threshold"),
                         toolbox_i18n::tr("fan.threshold.sub"), "number", "2",
                         "2", std::nullopt, std::nullopt, std::nullopt,
                         toolbox_val("id_fan_speed", ""));
       },
       toolbox_i18n::tr("fan.group.sub"), kIconFan, "id_enable_fan_speed")
      .group(
          "id_rest_mode", toolbox_i18n::tr("rest.group"),
          [](ps5ui::Group& r) {
            r.text_field("id_rest_1", toolbox_i18n::tr("rest.delay"),
                         toolbox_i18n::tr("rest.delay.sub"), "number", "1",
                         "3", std::nullopt, std::nullopt, std::nullopt,
                         toolbox_val("id_rest_1", ""));
          },
          toolbox_i18n::tr("rest.group.sub"), kIconRestMode, "id_rest_1")
      .link("id_external_hdd", toolbox_i18n::tr("hdd.external"),
            "DebugSettings/data/debug_settings_external_hdd.xml",
            toolbox_i18n::tr("hdd.external.sub"), kIconHardDrive)
      .link("id_licenseactivation", toolbox_i18n::tr("license.bd"),
            "DebugSettings/data/debug_settings_licenseactivation.xml",
            toolbox_i18n::tr("license.bd.sub"), kIconDiscLicense);
}

void append_toolbox_preferences_group(ps5ui::Group& g) {
  g.list("id_start_opt", toolbox_i18n::tr("startup.open_after_load"),
         [](ps5ui::ListBuilder& L) {
           L.item("id_start_opt_none", toolbox_i18n::tr("startup.none"), "0")
               .item("id_start_opt_home_menu",
                     toolbox_i18n::tr("startup.home_menu"), "1");
         },
         toolbox_i18n::tr("startup.open_after_load.sub"),
         toolbox_val("id_start_opt", "0"),
         toolbox_i18n::tr("startup.open_after_load.confirm"),
         toolbox_i18n::tr("startup.open_after_load.confirm_phrase"))
      .toggle("id_boot_thanks", toolbox_i18n::tr("boot.thanks"),
              toolbox_on("id_boot_thanks"), toolbox_i18n::tr("boot.thanks.sub"))
      .list("id_ui_lang", toolbox_i18n::tr("lang.list"),
         [](ps5ui::ListBuilder& L) {
           L.item("id_ui_lang_system", toolbox_i18n::tr("lang.system"), "0")
               .item("id_ui_lang_zh", toolbox_i18n::tr("lang.zh"), "1")
               .item("id_ui_lang_zh_hant", toolbox_i18n::tr("lang.zh_hant"), "4")
               .item("id_ui_lang_en", toolbox_i18n::tr("lang.en"), "2")
               .item("id_ui_lang_ja", toolbox_i18n::tr("lang.ja"), "5")
               .item("id_ui_lang_ko", toolbox_i18n::tr("lang.ko"), "8")
               .item("id_ui_lang_fr", toolbox_i18n::tr("lang.fr"), "6")
               .item("id_ui_lang_de", toolbox_i18n::tr("lang.de"), "7")
               .item("id_ui_lang_it", toolbox_i18n::tr("lang.it"), "11")
               .item("id_ui_lang_es", toolbox_i18n::tr("lang.es"), "9")
               .item("id_ui_lang_pt_br", toolbox_i18n::tr("lang.pt_br"), "10")
               .item("id_ui_lang_pl", toolbox_i18n::tr("lang.pl"), "13")
               .item("id_ui_lang_ru", toolbox_i18n::tr("lang.ru"), "12")
               .item("id_ui_lang_ar", toolbox_i18n::tr("lang.ar"), "3")
               .item("id_ui_lang_th", toolbox_i18n::tr("lang.th"), "14")
               .item("id_ui_lang_nl", toolbox_i18n::tr("lang.nl"), "15")
               .item("id_ui_lang_fi", toolbox_i18n::tr("lang.fi"), "16")
               .item("id_ui_lang_sv", toolbox_i18n::tr("lang.sv"), "17")
               .item("id_ui_lang_da", toolbox_i18n::tr("lang.da"), "18")
               .item("id_ui_lang_no", toolbox_i18n::tr("lang.no"), "19")
               .item("id_ui_lang_tr", toolbox_i18n::tr("lang.tr"), "20")
               .item("id_ui_lang_cs", toolbox_i18n::tr("lang.cs"), "21")
               .item("id_ui_lang_hu", toolbox_i18n::tr("lang.hu"), "22")
               .item("id_ui_lang_el", toolbox_i18n::tr("lang.el"), "23")
               .item("id_ui_lang_ro", toolbox_i18n::tr("lang.ro"), "24")
               .item("id_ui_lang_vi", toolbox_i18n::tr("lang.vi"), "25")
               .item("id_ui_lang_id", toolbox_i18n::tr("lang.id"), "26")
               .item("id_ui_lang_uk", toolbox_i18n::tr("lang.uk"), "27")
               .item("id_ui_lang_pt", toolbox_i18n::tr("lang.pt"), "28");
         },
         toolbox_i18n::tr("lang.list.sub"), toolbox_val("id_ui_lang", "0"))
      .list("id_toolbox_shortcut", toolbox_i18n::tr("sc.toolbox"),
            [](ps5ui::ListBuilder& L) {
              L.item("id_toolbox_shortcut_0", toolbox_i18n::tr("sc.off"), "0")
                  .item("id_toolbox_shortcut_1", toolbox_i18n::tr("sc.l2_r3"),
                        "1")
                  .item("id_toolbox_shortcut_2",
                        toolbox_i18n::tr("sc.long_share"), "2")
                  .item("id_toolbox_shortcut_3", toolbox_i18n::tr("sc.share"),
                        "3");
            },
            toolbox_i18n::tr("sc.toolbox.sub"),
            toolbox_val("id_toolbox_shortcut"))
      .list("id_cheats_shortcut", toolbox_i18n::tr("sc.cheats"),
            [](ps5ui::ListBuilder& L) {
              L.item("id_cheats_shortcut_0", toolbox_i18n::tr("sc.off"), "0")
                  .item("id_cheats_shortcut_1", toolbox_i18n::tr("sc.r3_l3"),
                        "1")
                  .item("id_cheats_shortcut_2", toolbox_i18n::tr("sc.l2_tri"),
                        "2")
                  .item("id_cheats_shortcut_3",
                        toolbox_i18n::tr("sc.long_options"), "3")
                  .item("id_cheats_shortcut_4",
                        toolbox_i18n::tr("sc.long_share"), "4")
                  .item("id_cheats_shortcut_5", toolbox_i18n::tr("sc.share"),
                        "5");
            },
            toolbox_i18n::tr("sc.cheats.sub"), toolbox_val("id_cheats_shortcut"))
      .list("id_cheats_mirror", toolbox_i18n::tr("cheats.repo.mirror"),
            [](ps5ui::ListBuilder& L) {
              L.item("id_cheats_mirror_auto",
                     toolbox_i18n::tr("cheats.repo.mirror.auto"), "0")
                  .item("id_cheats_mirror_github",
                        toolbox_i18n::tr("cheats.repo.mirror.github"), "1")
                  .item("id_cheats_mirror_cnb",
                        toolbox_i18n::tr("cheats.repo.mirror.cnb"), "2");
            },
            toolbox_i18n::tr("cheats.repo.mirror.sub"),
            toolbox_val("id_cheats_mirror"));
}

void append_toolbox_debug_group(ps5ui::Group& g) {
  g.list("id_log_level", toolbox_i18n::tr("log.level"),
         [](ps5ui::ListBuilder& L) {
           L.item("id_log_level_off", toolbox_i18n::tr("log.off"), "0")
               .item("id_log_level_error", toolbox_i18n::tr("log.error"), "1")
               .item("id_log_level_warn", toolbox_i18n::tr("log.warn"), "2")
               .item("id_log_level_info", toolbox_i18n::tr("log.info"), "3");
           if constexpr (ONION_LOG_COMPILE_LEVEL >= ONION_LOG_DEBUG) {
             L.item("id_log_level_debug", toolbox_i18n::tr("log.debug"), "4");
           }
           if constexpr (ONION_LOG_COMPILE_LEVEL >= ONION_LOG_TRACE) {
             L.item("id_log_level_trace", toolbox_i18n::tr("log.trace"), "5");
           }
         },
         toolbox_i18n::tr("log.level.sub"), toolbox_val("id_log_level", "3"))
      .list("id_log_max_bytes", toolbox_i18n::tr("log.max_bytes"),
            [](ps5ui::ListBuilder& L) {
              /* Sizes are unit-only on purpose: no locale needs them
                 translated, so the list stays identical in every language. */
              L.item("id_log_max_bytes_256k", "256 KiB", "262144")
                  .item("id_log_max_bytes_768k", "768 KiB", "786432")
                  .item("id_log_max_bytes_2m", "2 MiB", "2097152")
                  .item("id_log_max_bytes_8m", "8 MiB", "8388608");
            },
            toolbox_i18n::tr("log.max_bytes.sub"),
            toolbox_val("id_log_max_bytes", "786432"))
      .toggle("id_app_jailbreak_enabled",
              toolbox_i18n::tr("app_jailbreak.enabled"),
              toolbox_on("id_app_jailbreak_enabled"),
              toolbox_i18n::tr("app_jailbreak.enabled.sub"))
      .toggle("id_debug_jb", toolbox_i18n::tr("debug.jb"),
              toolbox_on("id_debug_jb"), toolbox_i18n::tr("debug.jb.sub"))
      .text_field("id_np_env", toolbox_i18n::tr("debug.np_env"),
                  toolbox_i18n::tr("debug.np_env.sub"), "basic_latin", "1",
                  "16", "/NP/env", toolbox_i18n::tr("debug.np_env.confirm"),
                  toolbox_i18n::tr("debug.np_env.confirm_phrase"));
}

void append_toolbox_about_group(ps5ui::Group& g) {
  /* About page top: same ONIONHEN_VERSION as welcome toast / beta banner. */
  const std::string build_line =
      toolbox_i18n::format("about.build", ONIONHEN_VERSION);

  g.label("id_about_build", build_line, ps5ui::Style::Center)
      .group(
       "id_donation_methods", toolbox_i18n::tr("about.donate"),
       [](ps5ui::Group& d) {
         d.label("id_method_info", toolbox_i18n::tr("about.donate.methods"),
                    ps5ui::Style::Center)
             .label("id_method_1",
                    "- Ko-fi  | https://ko-fi.com/0xp0co",
                    ps5ui::Style::Center)
             .label("id_method_2", toolbox_i18n::tr("about.wechat"),
                    ps5ui::Style::Center)
             .button("id_author_0xp0co", "麒麟/0xp0co", std::nullopt, "@0xp0co",
                     kIconAuthorAvatar)
             .label("id_author_donor_spacer", "　", ps5ui::Style::Center)
             .label("id_donor_info", toolbox_i18n::tr("about.donors"),
                    ps5ui::Style::Center)
             .button("id_donator_aglx", "爱过流星", std::nullopt,
                     std::nullopt, kIconDonatorAglx)
             .button("id_donator_ljf", "狂爱龙卷風", std::nullopt,
                     std::nullopt, kIconDonatorLjf)
             .button("id_donator_szx", "石之心", std::nullopt,
                     std::nullopt, kIconDonatorSzx)
             .button("id_donator_xiaomao", "小猫小子", std::nullopt,
                     std::nullopt, kIconDonatorXiaomao)
             .button("id_donator_xie", "B站谢锡榆", std::nullopt,
                     std::nullopt, kIconDonatorXie);
       },
       toolbox_i18n::tr("about.donate.sub"), kIconDonations)
      .group(
          "id_onionhen_credits", toolbox_i18n::tr("about.credits"),
          [](ps5ui::Group& c) {
            const std::string ver =
                std::string("★ OnionHEN ") + ONIONHEN_VERSION;
            c.label("id_about_version", ver, ps5ui::Style::Center)
                .label("id_about_lineage", toolbox_i18n::tr("about.lineage"),
                       ps5ui::Style::Center)
                .label("id_about_lineage_1",
                       toolbox_i18n::tr("about.lineage.etahen"),
                       ps5ui::Style::Center)
                .label("id_about_lineage_2",
                       toolbox_i18n::tr("about.lineage.goldhen"),
                       ps5ui::Style::Center)
                .label("id_about_contributor", toolbox_i18n::tr("about.contributor"),
                       ps5ui::Style::Center)
                .label("id_about_contributor_bobrass",
                       "bobrass — github.com/bobrass", ps5ui::Style::Center)
                .label("id_about_contributor_eskiell",
                       "Eskiell — github.com/Eskiell", ps5ui::Style::Center)
                .label("id_about_contributor_kvnhrt",
                       "kvnhrt — github.com/kvnhrt", ps5ui::Style::Center)
                .label("id_about_contributor_firat",
                       "Firat17aze — github.com/Firat17aze",
                       ps5ui::Style::Center)
                .label("id_about_contributor_modmycon",
                       "Modmycon — github.com/Modmycon", ps5ui::Style::Center)
                .label("id_about_testers", toolbox_i18n::tr("about.testers"),
                       ps5ui::Style::Center)
                .label("id_about_testers_intro",
                       toolbox_i18n::tr("about.testers.intro"),
                       ps5ui::Style::Center)
                .label("id_about_tester_1",
                       "即食面 · 雨之声 · 大饼电玩",
                       ps5ui::Style::Center)
                .label("id_about_tester_2",
                       "安定区 · 随风 · 麒麟",
                       ps5ui::Style::Center)
                .label("id_about_tester_3",
                       "尼克库尔曼 · 云 · 啊烦",
                       ps5ui::Style::Center)
                .label("id_about_tester_4",
                       "小小蔡 · B站谢锡榆 · 荆枫",
                       ps5ui::Style::Center)
                .label("id_about_tester_5",
                       "苏打先森 · 噢 · 天天向上",
                       ps5ui::Style::Center)
                .label("id_about_more", toolbox_i18n::tr("about.more"),
                       ps5ui::Style::Center);
          },
          toolbox_i18n::tr("about.credits.sub"), kIconThanks)
      .group(
          "id_inc_project", toolbox_i18n::tr("about.projects"),
          [](ps5ui::Group& p) {
            p.label("id_project_info", toolbox_i18n::tr("about.projects.info"),
                    ps5ui::Style::Center)
                .label("id_project_1",
                       "etaHEN — https://github.com/LightningMods/etaHEN",
                       ps5ui::Style::Center)
                .label("id_project_2",
                       "PS5 Payload Dev SDK — "
                       "https://github.com/ps5-payload-dev/sdk",
                       ps5ui::Style::Center)
                .label("id_project_3",
                       "PS5 Payload Dev elfldr — "
                       "https://github.com/ps5-payload-dev/elfldr",
                       ps5ui::Style::Center)
                .label("id_project_4",
                       "libhijacker (astrelsky) — "
                       "https://github.com/astrelsky/libhijacker",
                       ps5ui::Style::Center)
                .label("id_project_5",
                       "NineS (buzzer-re) — "
                       "https://github.com/buzzer-re/NineS",
                       ps5ui::Style::Center)
                .label("id_project_6",
                       "kstuff (sleirsgoevy / EchoStretch)",
                       ps5ui::Style::Center)
                .label("id_project_7",
                       "cJSON — https://github.com/DaveGamble/cJSON",
                       ps5ui::Style::Center)
                .label("id_project_8",
                       "7-Zip LZMA SDK — https://www.7-zip.org/sdk.html",
                       ps5ui::Style::Center)
                .label("id_project_9",
                       "miniz / Keystone (cheats engine)",
                       ps5ui::Style::Center)
                .label("id_project_10",
                       toolbox_i18n::tr("about.project.ps_patch_system"),
                       ps5ui::Style::Center);
          },
          toolbox_i18n::tr("about.projects.sub"), kIconProject);
}

} // namespace

void generate_toolbox_xml(std::string& new_xml) {
  ps5ui::Page page("id_debug_settings", toolbox_i18n::tr("root.title"));
  page.root_focus("id_group_pkg");

  page.group(
          "id_group_pkg", toolbox_i18n::tr("group.pkg"),
          [](ps5ui::Group& g) { append_toolbox_pkg_group(g); },
          toolbox_i18n::tr("group.pkg.sub"), kIconPkg,
          "id_pkg_installer_menu")
      .link("id_file_browser", toolbox_i18n::tr("file_browser.title"),
            "file_browser.xml",
            "Browse, Copy, Move, Delete, Zip & Backup Saves",
            kIconFolder)
      .group(
          "id_group_payloads", toolbox_i18n::tr("group.payloads"),
          [](ps5ui::Group& g) { append_toolbox_payloads_group(g); },
          toolbox_i18n::tr("group.payloads.sub"), kIconPlugins, "id_payloads")
      .group(
          "id_group_game", toolbox_i18n::tr("group.game"),
          [](ps5ui::Group& g) { append_toolbox_game_group(g); },
          toolbox_i18n::tr("group.game.sub"), kIconGame, "id_cheats")
        .group(
          "id_group_network", toolbox_i18n::tr("group.network"),
          [](ps5ui::Group& g) {
            append_toolbox_network_group(g);
            append_toolbox_account_group(g);
          },
          toolbox_i18n::tr("group.network.sub"), kIconNetwork,
          "id_remote_play")
      .group(
          "id_group_display", toolbox_i18n::tr("group.display"),
          [](ps5ui::Group& g) { append_toolbox_display_group(g); },
          toolbox_i18n::tr("group.display.sub"), kIconMonitor,
          "id_overlay_opts")
      .group(
          "id_group_system", toolbox_i18n::tr("group.system"),
          [](ps5ui::Group& g) { append_toolbox_system_group(g); },
          toolbox_i18n::tr("group.system.sub"), kIconSettings,
          "id_group_fan")
      .group(
          "id_group_preferences", toolbox_i18n::tr("group.preferences"),
          [](ps5ui::Group& g) { append_toolbox_preferences_group(g); },
          toolbox_i18n::tr("group.preferences.sub"), kIconShortcuts,
          "id_start_opt")
      .group(
          "id_group_debug", toolbox_i18n::tr("group.debug"),
          [](ps5ui::Group& g) { append_toolbox_debug_group(g); },
          toolbox_i18n::tr("group.debug.sub"), kIconDebug,
          "id_app_jailbreak_enabled")
      .group(
          "id_onionhen_credit_options", toolbox_i18n::tr("group.about"),
          [](ps5ui::Group& g) { append_toolbox_about_group(g); },
          toolbox_i18n::tr("group.about.sub"), kIconAbout, std::nullopt,
          ps5ui::Style::Center);

  new_xml = page.build();
}
