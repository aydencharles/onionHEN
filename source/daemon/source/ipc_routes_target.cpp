/* Copyright (C) 2026 OnionHEN
 *
 * Crit daemon IPC routes: TargetPatchEngine live memory patch execution.
 */
#include "daemon_ipc_routes.hpp"

#include "onion_cjson.hpp"
#include "target_patch_runtime.hpp"

#include <string>

namespace onion::daemon::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

Reply handle_target_patch_sync(const RequestContext &ctx) {
  bool err = true;
  std::string resp = onion::daemon::target_runtime::handle_patch_sync_rpc(
      const_cast<cJSON *>(ctx.json), err);
  return err ? Reply::failed(std::move(resp)) : Reply::ok(std::move(resp));
}

Reply handle_target_patch_toggle(const RequestContext &ctx) {
  bool err = true;
  std::string resp = onion::daemon::target_runtime::handle_patch_toggle_rpc(
      const_cast<cJSON *>(ctx.json), err);
  return err ? Reply::failed(std::move(resp)) : Reply::ok(std::move(resp));
}

Reply handle_target_patch_clear(const RequestContext &ctx) {
  const int pid = onion_cjson::int_item(ctx.json, "pid", -1);
  const char *tid = onion_cjson::string_item(ctx.json, "tid", "");
  onion::daemon::target_runtime::handle_patch_clear(pid, tid ? tid : "");
  return Reply::ok("ok");
}

constexpr RouteEntry kTargetRoutes[] = {
    {BREW_TARGET_PATCH_SYNC, PayloadKind::Json, handle_target_patch_sync,
     "BREW_TARGET_PATCH_SYNC"},
    {BREW_TARGET_PATCH_TOGGLE, PayloadKind::Json, handle_target_patch_toggle,
     "BREW_TARGET_PATCH_TOGGLE"},
    {BREW_TARGET_PATCH_CLEAR, PayloadKind::Json, handle_target_patch_clear,
     "BREW_TARGET_PATCH_CLEAR"},
};

} // namespace

void register_target_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kTargetRoutes);
}

} // namespace onion::daemon::ipc_routes
