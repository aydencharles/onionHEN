/* Copyright (C) 2026 OnionHEN
 *
 * Util daemon IPC routes: standalone XML Game Patch listing, runtime/offline
 * toggling, and launch-time compilation.
 */
#include "util_ipc_routes.hpp"

#include "cheats/runtime.h"
#include "cheats/xml_patch_service.hpp"
#include "onion_cjson.hpp"

#include <onion/ipc_validation.hpp>
#include <onion/platform.h>

#include <string>

namespace onion::util::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

Reply handle_list_patch_games(const RequestContext &) {
  auto &patches = onion::cheats::XmlPatchService::instance();
  patches.ensure_dirs();
  std::string json_out;
  return patches.serialize_installed_games(json_out) == 0
             ? Reply::ok(std::move(json_out))
             : Reply::failed("serialize_installed_games failed");
}

Reply handle_get_game_patches(const RequestContext &ctx) {
  const std::string title_id = onion_cjson::string_item(ctx.json, "tid", "");
  const int pid = onion_cjson::int_item(ctx.json, "pid");
  const char *mode = onion_cjson::string_item(ctx.json, "mode", "browse");
  if (!onion::ipc::is_safe_title_id(title_id) ||
      !onion::ipc::is_valid_cheat_view_mode(mode)) {
    LOG_ERROR("[patches] invalid request tid='%s' mode='%s'", title_id.c_str(),
              mode);
    return Reply::invalid("invalid patch request");
  }

  char resolved_version[32] = {};
  if (util_resolve_game_version(title_id.c_str(), resolved_version,
                                sizeof(resolved_version)) < 0 ||
      resolved_version[0] == '\0') {
    LOG_WARN("[patches] version unavailable for %s", title_id.c_str());
    return Reply::failed("version unavailable");
  }

  onion::cheats::CheatRequest request;
  request.mode = std::string_view(mode) == "runtime"
                     ? onion::cheats::CheatViewMode::Runtime
                     : onion::cheats::CheatViewMode::Browse;
  request.game = {title_id, resolved_version};
  if (request.mode == onion::cheats::CheatViewMode::Runtime && pid > 0) {
    request.process =
        resolve_runtime_process_identity(ctx.json, /*fallback_gen_one=*/true);
  }

  auto &patches = onion::cheats::XmlPatchService::instance();
  patches.ensure_dirs();
  std::string json_out;
  return patches.serialize_game_patches(request, json_out) == 0
             ? Reply::ok(std::move(json_out))
             : Reply::failed("serialize_game_patches failed");
}

Reply handle_set_game_patch(const RequestContext &ctx) {
  const std::string title_id = onion_cjson::string_item(ctx.json, "tid", "");
  const std::string patch_key =
      onion_cjson::string_item(ctx.json, "patch_key", "");
  const bool enabled = onion_cjson::bool_item(ctx.json, "enabled");
  const int pid = onion_cjson::int_item(ctx.json, "pid");
  if (!onion::ipc::is_safe_title_id(title_id))
    return Reply::invalid("invalid tid");

  char resolved_version[32] = {};
  if (util_resolve_game_version(title_id.c_str(), resolved_version,
                                sizeof(resolved_version)) < 0 ||
      resolved_version[0] == '\0') {
    return Reply::failed("version unavailable");
  }

  std::optional<onion::cheats::ProcessIdentity> proc;
  if (pid > 0) {
    proc =
        resolve_runtime_process_identity(ctx.json, /*fallback_gen_one=*/true);
  }

  std::string status;
  auto &patches = onion::cheats::XmlPatchService::instance();
  patches.ensure_dirs();
  return patches.set_patch_enabled({title_id, resolved_version}, patch_key,
                                   enabled, proc, status) == 0
             ? Reply::ok(std::move(status))
             : Reply::failed(std::move(status));
}

Reply handle_compile_launch_patches(const RequestContext &ctx) {
  const std::string title_id = onion_cjson::string_item(ctx.json, "tid", "");
  std::string proc_name = onion_cjson::string_item(ctx.json, "process", "");
  if (!onion::ipc::is_safe_title_id(title_id))
    return Reply::invalid("invalid_tid");

  onion::cheats::PatchStateStore store;
  if (store.count_enabled(title_id) == 0)
    return Reply::ok("{\"sources\":[]}");

  char resolved_version[32] = {};
  if (util_resolve_game_version(title_id.c_str(), resolved_version,
                                sizeof(resolved_version)) < 0 ||
      resolved_version[0] == '\0') {
    LOG_WARN("[patches] launch compile skipped: version unavailable for %s",
             title_id.c_str());
    return Reply::ok("{\"sources\":[]}");
  }

  if (proc_name.empty())
    proc_name = "eboot.bin";

  std::string out_json;
  auto &patches = onion::cheats::XmlPatchService::instance();
  patches.ensure_dirs();
  if (patches.compile_launch_patches({title_id, resolved_version}, proc_name,
                                     out_json) == 0) {
    return Reply::ok(std::move(out_json));
  }
  return Reply::ok("{\"sources\":[]}");
}

constexpr RouteEntry kPatchRoutes[] = {
    {BREW_UTIL_LIST_PATCH_GAMES, PayloadKind::None, handle_list_patch_games,
     "BREW_UTIL_LIST_PATCH_GAMES"},
    {BREW_UTIL_GET_GAME_PATCHES, PayloadKind::Json, handle_get_game_patches,
     "BREW_UTIL_GET_GAME_PATCHES"},
    {BREW_UTIL_SET_GAME_PATCH, PayloadKind::Json, handle_set_game_patch,
     "BREW_UTIL_SET_GAME_PATCH"},
    {BREW_UTIL_COMPILE_LAUNCH_PATCHES, PayloadKind::Json,
     handle_compile_launch_patches, "BREW_UTIL_COMPILE_LAUNCH_PATCHES"},
};

} // namespace

void register_patch_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kPatchRoutes);
}

} // namespace onion::util::ipc_routes
