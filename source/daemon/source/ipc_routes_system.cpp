/* Copyright (C) 2026 OnionHEN
 *
 * Crit daemon IPC routes: system probes, settings, fan control, toolbox
 * injection, process teardown, and legacy compatibility ordinals.
 */
#include "daemon_ipc_routes.hpp"

#include "daemon_ops.hpp"
#include "onion_cjson.hpp"

#include <onion/ipc_validation.hpp>
#include <onion/platform.h>
#include <onion/ready.h>
#include <onion/settings.hpp>

#include <atomic>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

namespace onion::daemon::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

Reply handle_test_connection(const RequestContext &) { return Reply::ok(); }

Reply handle_daemon_pid(const RequestContext &) {
  return Reply::ok(std::to_string(static_cast<int>(getpid())));
}

Reply handle_last_ret(const RequestContext &ctx) {
  const int last = ctx.client ? ctx.client->last_error : 0;
  return last != 0 ? Reply::failed("1") : Reply::ok("0");
}

Reply handle_enable_toolbox(const RequestContext &) {
  LOG_DEBUG("rest: IPC BREW_ENABLE_TOOLBOX");
  if (cmd_enable_toolbox()) {
    LOG_DEBUG("rest: BREW_ENABLE_TOOLBOX ok");
    return Reply::ok();
  }
  LOG_DEBUG("rest: BREW_ENABLE_TOOLBOX failed");
  return Reply::failed("toolbox injection failed");
}

Reply handle_reload_settings(const RequestContext &) {
  const bool ok = load_settings(/*force=*/true);
  onion_notify(true, "notify.settings.reloaded");
  return ok ? Reply::ok() : Reply::failed("reload settings failed");
}

Reply handle_update_settings(const RequestContext &ctx) {
  const cJSON *ch = cJSON_GetObjectItemCaseSensitive(ctx.json, "changes");
  if (!cJSON_IsObject(ch)) {
    LOG_ERROR("BREW_UPDATE_SETTINGS: missing changes object");
    return Reply::invalid("missing changes object");
  }

  std::vector<onion::SettingsKeyValue> changes;
  const cJSON *item = nullptr;
  cJSON_ArrayForEach(item, ch) {
    if (!cJSON_IsString(item) || !item->string || !item->valuestring) {
      changes.clear();
      break;
    }
    changes.push_back(
        onion::SettingsKeyValue{item->string, item->valuestring});
  }
  if (changes.empty()) {
    LOG_ERROR("BREW_UPDATE_SETTINGS: invalid or empty changes payload");
    return Reply::invalid("empty or invalid changes");
  }

  return update_settings_kv(changes) ? Reply::ok()
                                     : Reply::failed("update settings failed");
}

Reply handle_adjust_fan_speed(const RequestContext &ctx) {
  const int speed = onion_cjson::int_item(ctx.json, "speed");
  const int enabled = onion_cjson::int_item(ctx.json, "enabled");
  LOG_DEBUG("Adjusting Fan Speed to: %d (enabled=%d)", speed, enabled);

  if (speed < onion::kFanThresholdMinCelsius ||
      speed > onion::kFanThresholdMaxCelsius) {
    onion_notify(true, "notify.fan.invalid_speed", speed);
    return Reply::invalid("invalid fan threshold");
  }

  if (!enabled) {
    onion_notify(true, "notify.fan.disabled");
    restore_automatic_fan();
    (void)commit_fan_settings(false, speed);
    return Reply::ok();
  }

  if (set_fan_threshold(speed)) {
    onion_notify(true, "notify.fan.adjusted", speed);
    (void)commit_fan_settings(true, speed);
    return Reply::ok();
  }

  onion_notify(true, "notify.fan.adjust_failed");
  return Reply::failed("fan threshold update failed");
}

Reply handle_force_kill_pid(const RequestContext &ctx) {
  const int pid = onion_cjson::int_item(ctx.json, "pid");
  if (!onion::ipc::is_valid_user_target_pid(pid)) {
    LOG_ERROR("Invalid/system PID for FORCE_KILL: %d", pid);
    return Reply::invalid("invalid target pid");
  }
  force_kill_proc(pid);
  return Reply::ok();
}

Reply handle_kill_daemon(const RequestContext &ctx) {
  g_stack_shutting_down.store(true, std::memory_order_release);
  is_handler_enabled.store(false, std::memory_order_release);
  onion_ready_clear(ONION_READY_DAEMON);
  ctx.flush_reply(Reply::ok());
  usleep(50 * 1000);
  _exit(1337);
}

Reply handle_shutdown_stack(const RequestContext &ctx) {
  LOG_INFO("BREW_SHUTDOWN_STACK from client");
  ctx.flush_reply(Reply::ok("shutting down"));
  daemon_request_stack_shutdown();
  return Reply::pre_sent();
}

Reply handle_retired_command(const RequestContext &ctx) {
  if (ctx.command == BREW_UNUSED_1) {
    onion_notify(true, "notify.ipc.unused");
  } else {
    LOG_WARN("Crit IPC retired command 0x%X: unsupported",
             static_cast<unsigned>(ctx.command));
  }
  return Reply::invalid("unsupported legacy command");
}

constexpr RouteEntry kSystemRoutes[] = {
    {BREW_TEST_CONNECTION, PayloadKind::None, handle_test_connection,
     "BREW_TEST_CONNECTION"},
    {BREW_DAEMON_PID, PayloadKind::None, handle_daemon_pid, "BREW_DAEMON_PID"},
    {BREW_LAST_RET, PayloadKind::None, handle_last_ret, "BREW_LAST_RET"},
    {BREW_ENABLE_TOOLBOX, PayloadKind::None, handle_enable_toolbox,
     "BREW_ENABLE_TOOLBOX"},
    {BREW_RELOAD_SETTINGS, PayloadKind::None, handle_reload_settings,
     "BREW_RELOAD_SETTINGS"},
    {BREW_UPDATE_SETTINGS, PayloadKind::Json, handle_update_settings,
     "BREW_UPDATE_SETTINGS"},
    {BREW_ADJUST_FAN_SPEED, PayloadKind::Json, handle_adjust_fan_speed,
     "BREW_ADJUST_FAN_SPEED"},
    {BREW_FORCE_KILL_PID, PayloadKind::Json, handle_force_kill_pid,
     "BREW_FORCE_KILL_PID"},
    {BREW_KILL_DAEMON, PayloadKind::None, handle_kill_daemon,
     "BREW_KILL_DAEMON"},
    {BREW_SHUTDOWN_STACK, PayloadKind::None, handle_shutdown_stack,
     "BREW_SHUTDOWN_STACK"},
    {BREW_UNUSED_ACTIVATE_DUMPER, PayloadKind::None, handle_retired_command,
     "BREW_UNUSED_ACTIVATE_DUMPER"},
    {BREW_UNUSED_DECRYPT_DIR, PayloadKind::None, handle_retired_command,
     "BREW_UNUSED_DECRYPT_DIR"},
    {BREW_UNUSED_TESTKIT_CHECK, PayloadKind::None, handle_retired_command,
     "BREW_UNUSED_TESTKIT_CHECK"},
    {BREW_UNUSED_STORE_INSTALLER, PayloadKind::None, handle_retired_command,
     "BREW_UNUSED_STORE_INSTALLER"},
    {BREW_UNUSED_1, PayloadKind::None, handle_retired_command, "BREW_UNUSED_1"},
};

} // namespace

void register_system_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kSystemRoutes);
}

} // namespace onion::daemon::ipc_routes
