/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Util daemon IPC command router coordinator.
 * Individual domain route tables live in ipc_routes_*.cpp.
 */
#include "util_ipc_routes.hpp"

#include "common_utils.h"
#include "onion_cjson.hpp"

#include <onion/ipc_router.hpp>
#include <onion/platform.h>
#include <onion/proc_query.h>

#include <cerrno>
#include <cstdlib>
#include <span>
#include <string>

extern "C" int sceKernelGetProcessName(int pid, char *name);

namespace onion::util::ipc_routes {

std::optional<onion::cheats::ProcessIdentity>
resolve_runtime_process_identity(const cJSON *json, bool fallback_gen_one) {
  const int pid = onion_cjson::int_item(json, "pid");
  const int appid = onion_cjson::int_item(json, "appid");
  if (pid <= 0)
    return std::nullopt;

  onion::cheats::ProcessIdentity proc;
  proc.pid = pid;
  proc.appid = appid;
  proc.process_name = onion_cjson::string_item(json, "process", "");
  if (proc.process_name.empty()) {
    char name[ONION_PROC_PROCESS_NAME_LEN] = {};
    if (sceKernelGetProcessName(proc.pid, name) == 0)
      proc.process_name = name;
  }

  uint64_t resolved_gen = 0;
  bool explicit_bad_gen = false;
  const char *generation = onion_cjson::string_item(json, "generation", "");
  if (generation[0] != '\0') {
    char *end = nullptr;
    errno = 0;
    const uint64_t parsed = std::strtoull(generation, &end, 10);
    if (errno == ERANGE || end == generation || *end != '\0') {
      explicit_bad_gen = true;
    } else if (parsed != 0) {
      resolved_gen = parsed;
    }
  }
  if (!explicit_bad_gen && resolved_gen == 0) {
    resolved_gen = onion_proc_generation(proc.pid);
    if (resolved_gen == 0 && fallback_gen_one)
      resolved_gen = 1;
  }
  proc.session_generation = resolved_gen;

  if (!proc.valid())
    return std::nullopt;
  return proc;
}

} // namespace onion::util::ipc_routes

namespace {

void on_util_malformed_json(DaemonCommands) {
  onion_notify(true, "notify.ipc.json_parse");
}

void on_util_unknown_command(DaemonCommands cmd) {
  onion_notify(true, "notify.ipc.unknown_command", cmd);
}

const onion::ipc::CommandRouter &util_router() {
  static const onion::ipc::CommandRouter router = [] {
    onion::ipc::CommandRouter r(
        BREW_UTIL_RETURN_VALUE,
        {
            .on_malformed_json = on_util_malformed_json,
            .on_unknown_command = on_util_unknown_command,
            .on_reply = nullptr,
        });
    onion::util::ipc_routes::register_system_routes(r);
    onion::util::ipc_routes::register_cheat_routes(r);
    onion::util::ipc_routes::register_patch_routes(r);
    return r;
  }();
  return router;
}

} // namespace

void handle_ipc(clientArgs *client, std::string &input_str,
                DaemonCommands command) {
  sync_settings_from_shm();
  LOG_DEBUG("Received util IPC command 0x%X (%zu bytes)",
            static_cast<unsigned>(command), input_str.size());
  util_router().dispatch(
      client, command,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(input_str.data()),
          input_str.size()));
}
