/* Copyright (C) 2026 OnionHEN
 *
 * Util daemon IPC routes: connection probes, PID, game version lookup, payload
 * launch, settings sync, daemon teardown, and retired compatibility ordinals.
 */
#include "util_ipc_routes.hpp"

#include "common_utils.h"
#include "faulthandler.h"
#include "ipc.hpp"
#include "onion_cjson.hpp"
#include "util_language.h"
#include "util_platform.h"

#include <onion/ipc_validation.hpp>
#include <onion/payload.h>
#include <onion/platform.h>
#include <onion/ready.h>

#include <string>
#include <unistd.h>

namespace onion::util::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

Reply handle_test_connection(const RequestContext &) { return Reply::ok(); }

Reply handle_daemon_pid(const RequestContext &) {
  return Reply::ok(std::to_string(static_cast<int>(getpid())));
}

Reply handle_get_game_ver(const RequestContext &ctx) {
  const std::string tid = onion_cjson::string_item(ctx.json, "tid", "");
  if (!onion::ipc::is_safe_title_id(tid)) {
    onion_notify(true, "notify.game.tid_failed");
    return Reply::invalid("invalid tid");
  }

  char game_version[32] = {};
  if (util_resolve_game_version(tid.c_str(), game_version,
                                sizeof(game_version)) < 0 ||
      game_version[0] == '\0') {
    onion_notify(true, "notify.game.version_failed");
    LOG_ERROR("Failed to get game version for %s", tid.c_str());
    return Reply::failed("version unavailable");
  }

  LOG_DEBUG("Resolved %s version: %s", tid.c_str(), game_version);
  return Reply::ok(game_version);
}

Reply handle_launch_payload(const RequestContext &ctx) {
  const std::string payload_path =
      onion_cjson::string_item(ctx.json, "payload_path", "");
  const std::string title_id =
      onion_cjson::string_item(ctx.json, "title_id", "");

  if (!onion::ipc::is_safe_abs_path(payload_path)) {
    LOG_ERROR("BREW_UTIL_LAUNCH_PAYLOAD: invalid payload_path");
    return Reply::invalid("invalid payload_path");
  }

  LOG_INFO("Launching payload %s (key: %s)", payload_path.c_str(),
           title_id.c_str());
  const bool has_path_identity = onion::ipc::is_payload_identity_key(
      title_id, ONION_PAYLOAD_IDENTITY_SIZE - 1);
  const bool launched =
      has_path_identity
          ? load_payload_with_key(payload_path.c_str(), title_id.c_str())
          : load_payload(payload_path.c_str());
  if (!launched) {
    onion_notify(true, "notify.payload.load_failed", payload_path.c_str(),
                 title_id.c_str());
    return Reply::failed("payload launch failed");
  }

  onion_notify(true, "notify.payload.launched", payload_path.c_str(),
               title_id.c_str());
  return Reply::ok();
}

Reply handle_reload_settings(const RequestContext &) {
  load_settings();
  return Reply::ok();
}

Reply handle_kill_daemon(const RequestContext &ctx) {
  /* Reply before exiting — use _exit() so detached workers (CheatSyncService,
   * IPC clients) cannot race with C++ static destructors, and never call
   * stop_util_ipc_server() from inside an IpcServer worker thread (which would
   * mutually pthread_join with ipc_server_loop). */
  fault_handler_set_enabled(false);
  onion_ready_clear(ONION_READY_UTIL);
  ctx.flush_reply(Reply::ok());
  usleep(50 * 1000);
  (void)unlink(UTIL_IPC_SOC);
  _exit(1337);
}

Reply handle_retired_util_command(const RequestContext &ctx) {
  LOG_WARN("Util IPC retired command 0x%X: unsupported",
           static_cast<unsigned>(ctx.command));
  return Reply::invalid("unsupported legacy command");
}

constexpr RouteEntry kSystemRoutes[] = {
    {BREW_UTIL_TEST_CONNECTION, PayloadKind::None, handle_test_connection,
     "BREW_UTIL_TEST_CONNECTION"},
    {BREW_UTIL_DAEMON_PID, PayloadKind::None, handle_daemon_pid,
     "BREW_UTIL_DAEMON_PID"},
    {BREW_UTIL_GET_GAME_VER, PayloadKind::Json, handle_get_game_ver,
     "BREW_UTIL_GET_GAME_VER"},
    {BREW_UTIL_LAUNCH_PAYLOAD, PayloadKind::Json, handle_launch_payload,
     "BREW_UTIL_LAUNCH_PAYLOAD"},
    {BREW_RELOAD_SETTINGS, PayloadKind::None, handle_reload_settings,
     "BREW_RELOAD_SETTINGS"},
    {BREW_KILL_DAEMON, PayloadKind::None, handle_kill_daemon,
     "BREW_KILL_DAEMON"},
    {BREW_UTIL_LAUNCH_ELFLDR, PayloadKind::None, handle_retired_util_command,
     "BREW_UTIL_LAUNCH_ELFLDR"},
    {BREW_UTIL_UNUSED_FTP_TOGGLE, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_FTP_TOGGLE"},
    {BREW_UTIL_UNUSED_KLOG, PayloadKind::None, handle_retired_util_command,
     "BREW_UTIL_UNUSED_KLOG"},
    {BREW_UTIL_UNUSED_DPI_TOGGLE, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_DPI_TOGGLE"},
    {BREW_UTIL_UNUSED_SHELLUI_ON_STANDBY, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_SHELLUI_ON_STANDBY"},
    {BREW_UTIL_UNUSED_RELOAD_CHEATS, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_RELOAD_CHEATS"},
    {BREW_UTIL_UNUSED_DOWNLOAD_KSTUFF, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_DOWNLOAD_KSTUFF"},
    {BREW_UTIL_UNUSED_LEGACY_CMD_SERVER, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_LEGACY_CMD_SERVER"},
    {BREW_UTIL_UNUSED_LEGACY_SERVICE_SCAN, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_LEGACY_SERVICE_SCAN"},
    {BREW_UTIL_UNUSED_LEGACY_SERVICE_TOGGLE, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_LEGACY_SERVICE_TOGGLE"},
    {BREW_UTIL_UNUSED_FTP_STATUS, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_FTP_STATUS"},
    {BREW_UTIL_UNUSED_FTP_RECOVER, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_FTP_RECOVER"},
    {BREW_UTIL_UNUSED_SHADOWMOUNT_TOGGLE, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_SHADOWMOUNT_TOGGLE"},
    {BREW_UTIL_UNUSED_SHADOWMOUNT_STATUS, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_SHADOWMOUNT_STATUS"},
    {BREW_UTIL_UNUSED_DPI_STATUS, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_DPI_STATUS"},
    {BREW_UTIL_UNUSED_SET_SYSTEM_LANG, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_SET_SYSTEM_LANG"},
    {BREW_UTIL_UNUSED_CLEAR_GAME_PATCHES, PayloadKind::None,
     handle_retired_util_command, "BREW_UTIL_UNUSED_CLEAR_GAME_PATCHES"},
};

} // namespace

void register_system_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kSystemRoutes);
}

} // namespace onion::util::ipc_routes
