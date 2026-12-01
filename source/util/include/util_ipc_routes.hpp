/* Copyright (C) 2026 OnionHEN
 *
 * Domain route-table registration entrypoints and shared request helpers for
 * the util daemon RPC server.
 */
#pragma once

#include "cheats/cheat_types.hpp"

#include <onion/ipc_router.hpp>

#include <optional>

struct cJSON;

namespace onion::util::ipc_routes {

void register_system_routes(onion::ipc::CommandRouter &router);
void register_cheat_routes(onion::ipc::CommandRouter &router);
void register_patch_routes(onion::ipc::CommandRouter &router);

/**
 * Decode `{pid, appid, process, generation}` from an RPC JSON object and fill
 * missing process_name / session_generation from the live kernel table.
 */
std::optional<onion::cheats::ProcessIdentity>
resolve_runtime_process_identity(const cJSON *json, bool fallback_gen_one);

} // namespace onion::util::ipc_routes
