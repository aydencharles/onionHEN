/* Copyright (C) 2026 OnionHEN
 *
 * Modular DaemonRpc command router separating wire framing & JSON decoding from
 * per-domain command tables and business logic.
 */
#pragma once

#include <msg.hpp>
#include <onion/ipc_server.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

struct cJSON;

namespace onion::ipc {

enum class PayloadKind : uint8_t {
  None = 0,
  Json = 1,
  Binary = 2,
};

struct Reply {
  IPC_Ret status = IPC_Ret::NO_ERROR;
  std::string body;
  bool already_sent = false;

  static Reply ok(std::string payload = {}) {
    return {IPC_Ret::NO_ERROR, std::move(payload), false};
  }

  static Reply ok_binary(std::span<const uint8_t> bytes) {
    return {IPC_Ret::NO_ERROR,
            std::string(reinterpret_cast<const char *>(bytes.data()),
                        bytes.size()),
            false};
  }

  static Reply invalid(std::string message = {}) {
    return {IPC_Ret::INVALID, std::move(message), false};
  }

  static Reply failed(std::string message = {}) {
    return {IPC_Ret::OPERATION_FAILED, std::move(message), false};
  }

  static Reply pre_sent(IPC_Ret status = IPC_Ret::NO_ERROR) {
    return {status, {}, true};
  }
};

struct RequestContext {
  IpcClientArgs *client = nullptr;
  DaemonCommands command{};
  DaemonCommands reply_cmd = BREW_RETURN_VALUE;
  std::span<const uint8_t> raw_payload{};
  const cJSON *json = nullptr;
  void (*on_reply)(IpcClientArgs *client, DaemonCommands cmd,
                   const Reply &reply) = nullptr;

  std::string_view text_payload() const noexcept {
    return std::string_view(
        reinterpret_cast<const char *>(raw_payload.data()),
        raw_payload.size());
  }

  /**
   * Flush a reply frame immediately on the client socket (used only by process
   * exit commands such as BREW_KILL_DAEMON / BREW_SHUTDOWN_STACK before _exit).
   */
  void flush_reply(const Reply &reply) const;
};

using RouteHandler = Reply (*)(const RequestContext &ctx);

struct RouteEntry {
  DaemonCommands command{};
  PayloadKind payload_kind = PayloadKind::None;
  RouteHandler handler = nullptr;
  const char *name = nullptr;
};

struct RouterHooks {
  void (*on_malformed_json)(DaemonCommands cmd) = nullptr;
  void (*on_unknown_command)(DaemonCommands cmd) = nullptr;
  void (*on_reply)(IpcClientArgs *client, DaemonCommands cmd,
                   const Reply &reply) = nullptr;
};

class CommandRouter {
public:
  explicit CommandRouter(DaemonCommands reply_cmd, RouterHooks hooks = {});

  bool register_route(const RouteEntry &entry);
  bool register_routes(std::span<const RouteEntry> entries);

  bool contains(DaemonCommands cmd) const;
  std::size_t size() const noexcept { return routes_.size(); }

  /** Pure evaluation without socket I/O (used by dispatch and host unit tests). */
  Reply evaluate(IpcClientArgs *client, DaemonCommands cmd,
                 std::span<const uint8_t> raw_payload) const;

  /** Evaluate and transmit the reply frame on `client->socket`. */
  void dispatch(IpcClientArgs *client, DaemonCommands cmd,
                std::span<const uint8_t> raw_payload) const;

private:
  DaemonCommands reply_cmd_;
  RouterHooks hooks_;
  std::unordered_map<uint32_t, RouteEntry> routes_;
};

} // namespace onion::ipc
