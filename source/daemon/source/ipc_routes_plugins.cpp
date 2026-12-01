/* Copyright (C) 2026 OnionHEN
 *
 * Crit daemon IPC routes: external ELF plugins and SPRX catalog management.
 */
#include "daemon_ipc_routes.hpp"

#include "onion_cjson.hpp"
#include "plugin_manager_runtime.hpp"
#include "sprx_plugin_manager_runtime.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace onion::daemon::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

std::string serialize_plugin_inventory() {
  const std::vector<onion::plugin::InventoryEntry> inventory =
      onion::daemon::plugins::inventory();

  cJSON *root = cJSON_CreateObject();
  cJSON *items = cJSON_CreateArray();
  cJSON_AddItemToObject(root, "plugins", items);
  for (const onion::plugin::InventoryEntry &entry : inventory) {
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "id", entry.descriptor.plugin_id.c_str());
    cJSON_AddStringToObject(item, "version", entry.descriptor.version.c_str());
    cJSON_AddStringToObject(item, "name", entry.descriptor.name.c_str());
    cJSON_AddBoolToObject(item, "running", entry.running());
    cJSON_AddBoolToObject(item, "auto_start", entry.auto_start());
    cJSON_AddItemToArray(items, item);
  }
  return onion_cjson::print_owned(root);
}

std::string serialize_sprx_inventory() {
  const std::vector<onion::sprx::SprxInventoryEntry> inventory =
      onion::daemon::sprx_plugins::inventory();
  cJSON *root = cJSON_CreateObject();
  cJSON *items = cJSON_CreateArray();
  cJSON_AddItemToObject(root, "sprx", items);
  for (const onion::sprx::SprxInventoryEntry &entry : inventory) {
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "id", entry.id.c_str());
    cJSON_AddStringToObject(item, "path", entry.path.c_str());
    cJSON_AddBoolToObject(item, "enabled", entry.enabled);
    cJSON_AddBoolToObject(item, "auto_start", entry.auto_start);
    cJSON_AddNumberToObject(item, "priority", entry.priority);
    cJSON_AddBoolToObject(item, "matches_current_target",
                          entry.matches_current_target);
    cJSON_AddBoolToObject(item, "loaded_for_current_target",
                          entry.loaded_for_current_target);
    cJSON_AddBoolToObject(item, "configured", entry.configured);
    cJSON_AddStringToObject(item, "target_summary",
                            entry.target_summary.c_str());
    cJSON_AddStringToObject(item, "current_target_title_id",
                            entry.current_target_title_id.c_str());
    cJSON *deps = cJSON_CreateArray();
    for (const std::string &dep : entry.dependencies)
      cJSON_AddItemToArray(deps, cJSON_CreateString(dep.c_str()));
    cJSON_AddItemToObject(item, "dependencies", deps);
    cJSON_AddItemToArray(items, item);
  }
  return onion_cjson::print_owned(root);
}

onion::plugin::OperationResult dispatch_plugin_op(DaemonCommands command,
                                                  std::string_view plugin_id,
                                                  bool enabled = false) {
  switch (command) {
  case BREW_PLUGIN_START:
    return onion::daemon::plugins::start_plugin(plugin_id);
  case BREW_PLUGIN_STOP:
    return onion::daemon::plugins::stop_plugin(plugin_id);
  case BREW_PLUGIN_RELOAD:
    return onion::daemon::plugins::reload_plugin(plugin_id);
  case BREW_PLUGIN_DELETE:
    return onion::daemon::plugins::remove_plugin(plugin_id);
  case BREW_PLUGIN_SET_AUTO_START:
    return onion::daemon::plugins::set_auto_start(plugin_id, enabled);
  default:
    return {false, "unsupported plugin operation"};
  }
}

Reply handle_plugin_list(const RequestContext &) {
  return Reply::ok(serialize_plugin_inventory());
}

Reply handle_plugin_lifecycle(const RequestContext &ctx) {
  const char *plugin_id = onion_cjson::string_item(ctx.json, "plugin_id");
  if (!plugin_id || !*plugin_id)
    return Reply::invalid("missing plugin_id");

  const bool enabled = (ctx.command == BREW_PLUGIN_SET_AUTO_START)
                           ? onion_cjson::bool_item(ctx.json, "enabled")
                           : false;
  const onion::plugin::OperationResult res =
      dispatch_plugin_op(ctx.command, plugin_id, enabled);
  return res.success ? Reply::ok("ok") : Reply::failed(res.error);
}

Reply handle_sprx_list(const RequestContext &) {
  return Reply::ok(serialize_sprx_inventory());
}

Reply handle_sprx_reload(const RequestContext &) {
  const onion::sprx::SprxOperationResult res =
      onion::daemon::sprx_plugins::reload_catalog();
  return res.success ? Reply::ok("ok") : Reply::failed(res.error);
}

Reply handle_sprx_mutation(const RequestContext &ctx) {
  const char *id = onion_cjson::string_item(ctx.json, "id");
  if (!id || !*id)
    return Reply::invalid("missing SPRX id");

  onion::sprx::SprxOperationResult result{};
  switch (ctx.command) {
  case BREW_SPRX_SET_ENABLED:
    result = onion::daemon::sprx_plugins::set_enabled(
        id, onion_cjson::bool_item(ctx.json, "enabled"));
    break;
  case BREW_SPRX_SET_AUTO_START:
    result = onion::daemon::sprx_plugins::set_auto_start(
        id, onion_cjson::bool_item(ctx.json, "enabled"));
    break;
  case BREW_SPRX_LOAD:
    result = onion::daemon::sprx_plugins::load_now(id);
    break;
  case BREW_SPRX_BIND_TARGET: {
    const char *scope = onion_cjson::string_item(ctx.json, "scope");
    if (scope && std::string_view(scope) == "current") {
      result = onion::daemon::sprx_plugins::bind_target(
          id, onion::sprx::SprxTargetScope::CurrentGame);
    } else if (scope && std::string_view(scope) == "all") {
      result = onion::daemon::sprx_plugins::bind_target(
          id, onion::sprx::SprxTargetScope::AllGames);
    } else {
      return Reply::invalid("invalid SPRX target scope");
    }
    break;
  }
  case BREW_SPRX_DELETE:
    result = onion::daemon::sprx_plugins::remove(id);
    break;
  default:
    return Reply::invalid("unsupported SPRX operation");
  }

  return result.success ? Reply::ok("ok") : Reply::failed(result.error);
}

constexpr RouteEntry kPluginRoutes[] = {
    {BREW_PLUGIN_LIST, PayloadKind::None, handle_plugin_list,
     "BREW_PLUGIN_LIST"},
    {BREW_PLUGIN_START, PayloadKind::Json, handle_plugin_lifecycle,
     "BREW_PLUGIN_START"},
    {BREW_PLUGIN_STOP, PayloadKind::Json, handle_plugin_lifecycle,
     "BREW_PLUGIN_STOP"},
    {BREW_PLUGIN_RELOAD, PayloadKind::Json, handle_plugin_lifecycle,
     "BREW_PLUGIN_RELOAD"},
    {BREW_PLUGIN_DELETE, PayloadKind::Json, handle_plugin_lifecycle,
     "BREW_PLUGIN_DELETE"},
    {BREW_PLUGIN_SET_AUTO_START, PayloadKind::Json, handle_plugin_lifecycle,
     "BREW_PLUGIN_SET_AUTO_START"},
    {BREW_SPRX_LIST, PayloadKind::None, handle_sprx_list, "BREW_SPRX_LIST"},
    {BREW_SPRX_RELOAD, PayloadKind::None, handle_sprx_reload,
     "BREW_SPRX_RELOAD"},
    {BREW_SPRX_SET_ENABLED, PayloadKind::Json, handle_sprx_mutation,
     "BREW_SPRX_SET_ENABLED"},
    {BREW_SPRX_SET_AUTO_START, PayloadKind::Json, handle_sprx_mutation,
     "BREW_SPRX_SET_AUTO_START"},
    {BREW_SPRX_LOAD, PayloadKind::Json, handle_sprx_mutation, "BREW_SPRX_LOAD"},
    {BREW_SPRX_BIND_TARGET, PayloadKind::Json, handle_sprx_mutation,
     "BREW_SPRX_BIND_TARGET"},
    {BREW_SPRX_DELETE, PayloadKind::Json, handle_sprx_mutation,
     "BREW_SPRX_DELETE"},
};

} // namespace

void register_plugin_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kPluginRoutes);
}

} // namespace onion::daemon::ipc_routes
