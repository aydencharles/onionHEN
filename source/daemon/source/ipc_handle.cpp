/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Crit daemon IPC command router coordinator.
 * Individual domain route tables live in ipc_routes_*.cpp.
 */
#include "daemon_ipc_routes.hpp"
#include "daemon_ops.hpp"

#include <onion/ipc_router.hpp>
#include <onion/platform.h>

#include <span>
#include <string>

namespace {

void on_crit_malformed_json(DaemonCommands) {
  onion_notify(true, "notify.ipc.json_parse");
}

void on_crit_unknown_command(DaemonCommands cmd) {
  onion_notify(true, "notify.ipc.unknown_command", cmd);
}

void on_crit_reply(onion::IpcClientArgs *client, DaemonCommands cmd,
                   const onion::ipc::Reply &reply) {
  if (client && cmd != BREW_LAST_RET) {
    client->last_error = (reply.status != IPC_Ret::NO_ERROR) ? -1 : 0;
  }
}

const onion::ipc::CommandRouter &crit_router() {
  static const onion::ipc::CommandRouter router = [] {
    onion::ipc::CommandRouter r(
        BREW_RETURN_VALUE,
        {
            .on_malformed_json = on_crit_malformed_json,
            .on_unknown_command = on_crit_unknown_command,
            .on_reply = on_crit_reply,
        });
    onion::daemon::ipc_routes::register_system_routes(r);
    onion::daemon::ipc_routes::register_fs_routes(r);
    onion::daemon::ipc_routes::register_plugin_routes(r);
    onion::daemon::ipc_routes::register_target_routes(r);
    return r;
  }();
  return router;
}

} // namespace

void handle_ipc(clientArgs *client, std::string &input_str,
                DaemonCommands command) {
  LOG_DEBUG("Received crit IPC command 0x%X (%zu bytes)",
            static_cast<unsigned>(command), input_str.size());
  crit_router().dispatch(
      client, command,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(input_str.data()),
          input_str.size()));
}
