/* Copyright (C) 2026 OnionHEN */

#include <onion/ipc_router.hpp>
#include <onion/log.h>

#include "onion_cjson.hpp"

#include <string>

namespace onion::ipc {

void RequestContext::flush_reply(const Reply &reply) const {
  if (on_reply) {
    on_reply(client, command, reply);
  }
  if (client && client->socket >= 0) {
    ipc_reply_status(client->socket, reply_cmd, reply.status, reply.body,
                     client->request_id);
  }
}

CommandRouter::CommandRouter(DaemonCommands reply_cmd, RouterHooks hooks)
    : reply_cmd_(reply_cmd), hooks_(hooks) {}

bool CommandRouter::register_route(const RouteEntry &entry) {
  if (!entry.handler) {
    LOG_ERROR("[ipc-router] refusing null handler for cmd=0x%X",
              static_cast<unsigned>(entry.command));
    return false;
  }
  const uint32_t key = static_cast<uint32_t>(entry.command);
  const auto [it, inserted] = routes_.emplace(key, entry);
  if (!inserted) {
    LOG_ERROR("[ipc-router] duplicate route registration for cmd=0x%X (%s)",
              key, entry.name ? entry.name : "unnamed");
    return false;
  }
  return true;
}

bool CommandRouter::register_routes(std::span<const RouteEntry> entries) {
  bool all_ok = true;
  for (const RouteEntry &entry : entries) {
    if (!register_route(entry)) {
      all_ok = false;
    }
  }
  return all_ok;
}

bool CommandRouter::contains(DaemonCommands cmd) const {
  return routes_.find(static_cast<uint32_t>(cmd)) != routes_.end();
}

Reply CommandRouter::evaluate(IpcClientArgs *client, DaemonCommands cmd,
                              std::span<const uint8_t> raw_payload) const {
  const auto it = routes_.find(static_cast<uint32_t>(cmd));
  if (it == routes_.end()) {
    LOG_WARN("[ipc-router] unknown command 0x%X", static_cast<unsigned>(cmd));
    if (hooks_.on_unknown_command) {
      hooks_.on_unknown_command(cmd);
    }
    return Reply::invalid("unknown command");
  }

  const RouteEntry &route = it->second;
  RequestContext ctx{};
  ctx.client = client;
  ctx.command = cmd;
  ctx.reply_cmd = reply_cmd_;
  ctx.raw_payload = raw_payload;
  ctx.on_reply = hooks_.on_reply;

  if (route.payload_kind == PayloadKind::Json) {
    if (raw_payload.empty()) {
      LOG_ERROR("[ipc-router] empty JSON payload for cmd=0x%X (%s)",
                static_cast<unsigned>(cmd), route.name ? route.name : "?");
      if (hooks_.on_malformed_json) {
        hooks_.on_malformed_json(cmd);
      }
      return Reply::invalid("invalid json");
    }
    const std::string json_text(
        reinterpret_cast<const char *>(raw_payload.data()), raw_payload.size());
    onion_cjson::Root parsed(json_text);
    if (!parsed || !cJSON_IsObject(parsed.get())) {
      LOG_ERROR("[ipc-router] malformed JSON payload for cmd=0x%X (%s)",
                static_cast<unsigned>(cmd), route.name ? route.name : "?");
      if (hooks_.on_malformed_json) {
        hooks_.on_malformed_json(cmd);
      }
      return Reply::invalid("invalid json");
    }
    ctx.json = parsed.get();
    return route.handler(ctx);
  }

  return route.handler(ctx);
}

void CommandRouter::dispatch(IpcClientArgs *client, DaemonCommands cmd,
                             std::span<const uint8_t> raw_payload) const {
  const Reply reply = evaluate(client, cmd, raw_payload);
  if (reply.already_sent) {
    return;
  }
  if (hooks_.on_reply) {
    hooks_.on_reply(client, cmd, reply);
  }
  if (client && client->socket >= 0) {
    ipc_reply_status(client->socket, reply_cmd_, reply.status, reply.body,
                     client->request_id);
  }
}

} // namespace onion::ipc
