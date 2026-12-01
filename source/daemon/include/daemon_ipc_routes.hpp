/* Copyright (C) 2026 OnionHEN
 *
 * Domain route-table registration entrypoints for the crit daemon RPC server.
 */
#pragma once

#include <onion/ipc_router.hpp>

namespace onion::daemon::ipc_routes {

void register_system_routes(onion::ipc::CommandRouter &router);
void register_fs_routes(onion::ipc::CommandRouter &router);
void register_plugin_routes(onion::ipc::CommandRouter &router);
void register_target_routes(onion::ipc::CommandRouter &router);

} // namespace onion::daemon::ipc_routes
