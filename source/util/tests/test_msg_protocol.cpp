/* Host tests for shared IPC protocol surface (msg.hpp, router, validators). */
#include "test_harness.h"

#include <cJSON.hpp>
#include <msg.hpp>
#include <onion/ipc_router.hpp>
#include <onion/ipc_server.hpp>
#include <onion/ipc_validation.hpp>

#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

static int test_ipc_paths_and_magic(void) {
  TEST_ASSERT_STREQ("/tmp/onionhen/ipc/crit_service", CRIT_IPC_SOC);
  TEST_ASSERT_STREQ("/tmp/onionhen/ipc/util_service", UTIL_IPC_SOC);
  TEST_ASSERT_STREQ("/tmp/onionhen/ipc/plugin_service",
                    ONION_SYSTEM_TMP_PLUGIN_SOCKET);
  TEST_ASSERT_STREQ("/tmp/onionhen/ipc/shellui_plugin_bridge",
                    ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);

  TEST_ASSERT_EQ_U64(0x50494E4Fu, onion::wire::kMagic);
  TEST_ASSERT_EQ_INT(1, onion::wire::kVersion);
  TEST_ASSERT_EQ_U64(24u, onion::wire::kHeaderSize);
  TEST_ASSERT_EQ_U64(16u * 1024u * 1024u, onion::wire::kMaxDaemonPayloadSize);
  TEST_ASSERT_EQ_U64(512u * 1024u, onion::wire::kMaxPluginPayloadSize);
  TEST_ASSERT_EQ_U64(16u * 1024u * 1024u, onion::wire::kMaxBridgePayloadSize);
  return 0;
}

static int test_crit_command_base_and_order(void) {
  TEST_ASSERT_EQ_U64(0x9000000u, static_cast<unsigned>(BREW_TEST_CONNECTION));
  TEST_ASSERT_EQ_U64(0x9000002u, static_cast<unsigned>(BREW_RETURN_VALUE));
  /* Original etaHEN ABI used by released Itemzflow binaries. */
  TEST_ASSERT_EQ_U64(0x9000003u, static_cast<unsigned>(BREW_REMOUNT_FOLDER));
  TEST_ASSERT_EQ_U64(0x9000004u,
                     static_cast<unsigned>(BREW_UNUSED_ACTIVATE_DUMPER));
  TEST_ASSERT_EQ_U64(0x9000005u, static_cast<unsigned>(BREW_STAT_CMD));
  TEST_ASSERT_EQ_U64(0x9000006u, static_cast<unsigned>(BREW_CALC_DIR_SIZE));
  TEST_ASSERT_EQ_U64(0x9000007u, static_cast<unsigned>(BREW_COPY_FILE));
  TEST_ASSERT_EQ_U64(0x9000008u, static_cast<unsigned>(BREW_COPY_DIR));
  TEST_ASSERT_EQ_U64(0x9000009u, static_cast<unsigned>(BREW_DELETE_DIR));
  TEST_ASSERT_EQ_U64(0x900000au, static_cast<unsigned>(BREW_UNUSED_1));
  TEST_ASSERT_EQ_U64(0x900000bu, static_cast<unsigned>(BREW_TEST_SB_FILE));
  TEST_ASSERT_EQ_U64(0x900000cu, static_cast<unsigned>(BREW_DAEMON_PID));
  TEST_ASSERT_EQ_U64(0x900000du,
                     static_cast<unsigned>(BREW_UNUSED_STORE_INSTALLER));
  TEST_ASSERT_EQ_U64(0x900000eu,
                     static_cast<unsigned>(BREW_UNUSED_DECRYPT_DIR));
  TEST_ASSERT_EQ_U64(0x900000fu, static_cast<unsigned>(BREW_LAST_RET));
  TEST_ASSERT_EQ_U64(0x9000010u,
                     static_cast<unsigned>(BREW_UNUSED_TESTKIT_CHECK));
  TEST_ASSERT_EQ_U64(0x9000011u, static_cast<unsigned>(BREW_ENABLE_TOOLBOX));
  TEST_ASSERT_EQ_U64(0x9000012u, static_cast<unsigned>(BREW_CHMOD_DIR));
  TEST_ASSERT_EQ_U64(0x9000013u,
                     static_cast<unsigned>(BREW_ADJUST_FAN_SPEED));
  return 0;
}

static int test_util_command_base(void) {
  TEST_ASSERT_EQ_U64(0x8000000u, static_cast<unsigned>(BREW_UTIL_TEST_CONNECTION));
  TEST_ASSERT_EQ_U64(0x8000002u, static_cast<unsigned>(BREW_UTIL_RETURN_VALUE));
  TEST_ASSERT_EQ_U64(0x8000004u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_FTP_TOGGLE));
  TEST_ASSERT_TRUE(static_cast<unsigned>(BREW_UTIL_UNUSED_DPI_TOGGLE) >
                   static_cast<unsigned>(BREW_UTIL_RETURN_VALUE));
  /* Retains the former DirectPKGInstaller toggle ordinal. */
  TEST_ASSERT_EQ_U64(0x8000006u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_DPI_TOGGLE));
  TEST_ASSERT_EQ_U64(0x8000010u,
                     static_cast<unsigned>(BREW_UTIL_CHEAT_SYNC_STATUS));
  TEST_ASSERT_EQ_U64(0x8000011u,
                     static_cast<unsigned>(BREW_UTIL_CANCEL_CHEAT_SYNC));
  TEST_ASSERT_EQ_U64(0x8000014u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_FTP_STATUS));
  TEST_ASSERT_EQ_U64(0x8000015u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_FTP_RECOVER));
  TEST_ASSERT_EQ_U64(0x8000016u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_SHADOWMOUNT_TOGGLE));
  TEST_ASSERT_EQ_U64(0x8000017u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_SHADOWMOUNT_STATUS));
  TEST_ASSERT_EQ_U64(0x8000018u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_DPI_STATUS));
  TEST_ASSERT_EQ_U64(0x8000019u,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_SET_SYSTEM_LANG));
  TEST_ASSERT_EQ_U64(0x800001Du,
                     static_cast<unsigned>(BREW_UTIL_COMPILE_LAUNCH_PATCHES));
  TEST_ASSERT_EQ_U64(0x800001Eu,
                     static_cast<unsigned>(BREW_UTIL_UNUSED_CLEAR_GAME_PATCHES));
  return 0;
}

static int test_special_commands_stable(void) {
  /* Compatibility ordinals — do not renumber casually. */
  TEST_ASSERT_EQ_U64(0xE1F1D8u, static_cast<unsigned>(BREW_UTIL_LAUNCH_ELFLDR));
  TEST_ASSERT_EQ_U64(0xC0FFEEu, static_cast<unsigned>(BREW_RELOAD_SETTINGS));
  TEST_ASSERT_EQ_U64(0xC0FFEFu, static_cast<unsigned>(BREW_UPDATE_SETTINGS));
  TEST_ASSERT_EQ_U64(0xDEAD0001u, static_cast<unsigned>(BREW_KILL_DAEMON));
  TEST_ASSERT_EQ_U64(0xDEAD0002u, static_cast<unsigned>(BREW_SHUTDOWN_STACK));
  TEST_ASSERT_EQ_U64(0xDEADCAFEu, static_cast<unsigned>(BREW_FORCE_KILL_PID));
  TEST_ASSERT_EQ_INT(9048, ONION_CTRL_TCP_PORT);
  TEST_ASSERT_EQ_U64(0x4F4E494Fu, static_cast<unsigned>(ONION_CTRL_TCP_MAGIC));
  return 0;
}

static int test_plugin_commands_stable(void) {
  TEST_ASSERT_EQ_U64(0x9000100u, static_cast<unsigned>(BREW_PLUGIN_LIST));
  TEST_ASSERT_EQ_U64(0x9000101u, static_cast<unsigned>(BREW_PLUGIN_START));
  TEST_ASSERT_EQ_U64(0x9000102u, static_cast<unsigned>(BREW_PLUGIN_STOP));
  TEST_ASSERT_EQ_U64(0x9000103u, static_cast<unsigned>(BREW_PLUGIN_RELOAD));
  TEST_ASSERT_EQ_U64(0x9000104u, static_cast<unsigned>(BREW_PLUGIN_DELETE));
  TEST_ASSERT_EQ_U64(0x9000105u,
                     static_cast<unsigned>(BREW_PLUGIN_SET_AUTO_START));
  TEST_ASSERT_EQ_U64(0x9000110u, static_cast<unsigned>(BREW_SPRX_LIST));
  TEST_ASSERT_EQ_U64(0x9000111u,
                     static_cast<unsigned>(BREW_SPRX_SET_ENABLED));
  TEST_ASSERT_EQ_U64(0x9000112u, static_cast<unsigned>(BREW_SPRX_DELETE));
  TEST_ASSERT_EQ_U64(0x9000113u, static_cast<unsigned>(BREW_SPRX_LOAD));
  TEST_ASSERT_EQ_U64(0x9000114u, static_cast<unsigned>(BREW_SPRX_RELOAD));
  TEST_ASSERT_EQ_U64(0x9000115u, static_cast<unsigned>(BREW_SPRX_BIND_TARGET));
  TEST_ASSERT_EQ_U64(0x9000116u,
                     static_cast<unsigned>(BREW_SPRX_SET_AUTO_START));
  TEST_ASSERT_EQ_U64(0x9000120u,
                     static_cast<unsigned>(BREW_TARGET_PATCH_SYNC));
  TEST_ASSERT_EQ_U64(0x9000121u,
                     static_cast<unsigned>(BREW_TARGET_PATCH_TOGGLE));
  TEST_ASSERT_EQ_U64(0x9000122u,
                     static_cast<unsigned>(BREW_TARGET_PATCH_CLEAR));
  return 0;
}

static int test_ipc_ret_distinct(void) {
  TEST_ASSERT_EQ_INT(0, static_cast<int>(IPC_Ret::NO_ERROR));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(IPC_Ret::INVALID));
  TEST_ASSERT_EQ_INT(-2, static_cast<int>(IPC_Ret::OPERATION_FAILED));
  TEST_ASSERT_TRUE(static_cast<int>(IPC_Ret::INVALID) !=
                   static_cast<int>(IPC_Ret::OPERATION_FAILED));
  return 0;
}

static int test_unified_wire_header_roundtrip(void) {
  using onion::wire::Channel;
  using onion::wire::FrameHeader;

  uint8_t raw[onion::wire::kHeaderSize]{};
  FrameHeader in{};
  in.channel = Channel::DaemonRpc;
  in.command = static_cast<uint32_t>(BREW_ENABLE_TOOLBOX);
  in.request_id = 0x12345678u;
  in.status = -12;
  in.payload_size = 262144u;
  TEST_ASSERT_TRUE(onion::wire::encode_header(in, raw));

  FrameHeader out{};
  TEST_ASSERT_TRUE(onion::wire::decode_header(
      raw, Channel::DaemonRpc, onion::wire::kMaxDaemonPayloadSize, out));
  TEST_ASSERT_EQ_U64(in.command, out.command);
  TEST_ASSERT_EQ_U64(in.request_id, out.request_id);
  TEST_ASSERT_EQ_INT(-12, out.status);
  TEST_ASSERT_EQ_U64(262144u, out.payload_size);

  /* Cross-channel confusion is rejected. */
  TEST_ASSERT_TRUE(!onion::wire::decode_header(
      raw, Channel::PluginSession, onion::wire::kMaxPluginPayloadSize, out));
  TEST_ASSERT_TRUE(!onion::wire::decode_header(
      raw, Channel::PluginBridge, onion::wire::kMaxBridgePayloadSize, out));

  /* Oversize payload_size is rejected on both encode and decode. */
  FrameHeader huge = in;
  huge.payload_size = onion::wire::kMaxDaemonPayloadSize + 1u;
  TEST_ASSERT_TRUE(!onion::wire::encode_header(huge, raw));
  TEST_ASSERT_TRUE(!onion::wire::decode_header(
      raw, Channel::DaemonRpc, 65536u, out));

  /* Corrupted magic / version / channel fail closed. */
  raw[0] ^= 0xFFu;
  TEST_ASSERT_TRUE(!onion::wire::decode_header(
      raw, Channel::DaemonRpc, onion::wire::kMaxDaemonPayloadSize, out));
  raw[0] ^= 0xFFu;
  raw[4] = 99u;
  TEST_ASSERT_TRUE(!onion::wire::decode_header(
      raw, Channel::DaemonRpc, onion::wire::kMaxDaemonPayloadSize, out));
  return 0;
}

namespace {
int g_malformed_json_hits = 0;
int g_unknown_cmd_hits = 0;
int g_reply_error_hits = 0;

void on_test_malformed_json(DaemonCommands) { ++g_malformed_json_hits; }
void on_test_unknown_cmd(DaemonCommands) { ++g_unknown_cmd_hits; }
void on_test_reply(onion::IpcClientArgs *, DaemonCommands,
                   const onion::ipc::Reply &r) {
  if (r.status != IPC_Ret::NO_ERROR)
    ++g_reply_error_hits;
}

onion::ipc::Reply route_ping(const onion::ipc::RequestContext &) {
  return onion::ipc::Reply::ok("pong");
}

onion::ipc::Reply route_json_echo(const onion::ipc::RequestContext &ctx) {
  const cJSON *tid = cJSON_GetObjectItemCaseSensitive(ctx.json, "tid");
  if (!cJSON_IsString(tid) || !tid->valuestring)
    return onion::ipc::Reply::invalid("missing tid");
  return onion::ipc::Reply::ok(std::string("{\"tid\":\"") + tid->valuestring +
                               "\"}");
}

onion::ipc::Reply route_binary_xor(const onion::ipc::RequestContext &ctx) {
  std::array<uint8_t, 4> out{};
  if (ctx.raw_payload.size() != out.size())
    return onion::ipc::Reply::invalid("bad len");
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = static_cast<uint8_t>(ctx.raw_payload[i] ^ 0x5Au);
  return onion::ipc::Reply::ok_binary(out);
}
} // namespace

static int test_ipc_command_router_evaluation(void) {
  using onion::ipc::CommandRouter;
  using onion::ipc::PayloadKind;
  using onion::ipc::RouteEntry;
  using onion::ipc::RouterHooks;

  g_malformed_json_hits = 0;
  g_unknown_cmd_hits = 0;
  g_reply_error_hits = 0;

  CommandRouter router(BREW_RETURN_VALUE,
                       RouterHooks{
                           .on_malformed_json = on_test_malformed_json,
                           .on_unknown_command = on_test_unknown_cmd,
                           .on_reply = on_test_reply,
                       });

  static constexpr RouteEntry kRoutes[] = {
      {BREW_TEST_CONNECTION, PayloadKind::None, route_ping, "ping"},
      {BREW_STAT_CMD, PayloadKind::Json, route_json_echo, "json_echo"},
      {BREW_TARGET_PATCH_SYNC, PayloadKind::Binary, route_binary_xor, "bin"},
  };
  TEST_ASSERT_TRUE(router.register_routes(kRoutes));
  TEST_ASSERT_EQ_U64(3u, router.size());
  /* Duplicate command registration must fail closed. */
  TEST_ASSERT_TRUE(!router.register_route(
      {BREW_TEST_CONNECTION, PayloadKind::None, route_ping, "dup"}));

  const auto ping = router.evaluate(nullptr, BREW_TEST_CONNECTION, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::NO_ERROR),
                     static_cast<int>(ping.status));
  TEST_ASSERT_STREQ("pong", ping.body.c_str());

  const std::string valid_json = "{\"tid\":\"PPSA01234\"}";
  const auto ok_json = router.evaluate(
      nullptr, BREW_STAT_CMD,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(valid_json.data()),
          valid_json.size()));
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::NO_ERROR),
                     static_cast<int>(ok_json.status));
  TEST_ASSERT_STREQ("{\"tid\":\"PPSA01234\"}", ok_json.body.c_str());

  const std::string broken_json = "{broken";
  const auto bad_json = router.evaluate(
      nullptr, BREW_STAT_CMD,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(broken_json.data()),
          broken_json.size()));
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::INVALID),
                     static_cast<int>(bad_json.status));
  TEST_ASSERT_EQ_INT(1, g_malformed_json_hits);

  const uint8_t raw_in[4] = {0x00u, 0x5Au, 0xA5u, 0xFFu};
  const auto bin_out = router.evaluate(nullptr, BREW_TARGET_PATCH_SYNC, raw_in);
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::NO_ERROR),
                     static_cast<int>(bin_out.status));
  TEST_ASSERT_EQ_U64(4u, bin_out.body.size());
  TEST_ASSERT_EQ_INT(0x5A, static_cast<uint8_t>(bin_out.body[0]));
  TEST_ASSERT_EQ_INT(0x00, static_cast<uint8_t>(bin_out.body[1]));
  TEST_ASSERT_EQ_INT(0xFF, static_cast<uint8_t>(bin_out.body[2]));
  TEST_ASSERT_EQ_INT(0xA5, static_cast<uint8_t>(bin_out.body[3]));

  const auto unknown = router.evaluate(nullptr, BREW_UTIL_DAEMON_PID, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::INVALID),
                     static_cast<int>(unknown.status));
  TEST_ASSERT_EQ_INT(1, g_unknown_cmd_hits);
  /* evaluate() is pure; on_reply fires once per dispatch() / flush_reply(). */
  TEST_ASSERT_EQ_INT(0, g_reply_error_hits);
  router.dispatch(nullptr, BREW_TEST_CONNECTION, {});
  router.dispatch(nullptr, BREW_UTIL_DAEMON_PID, {});
  TEST_ASSERT_EQ_INT(1, g_reply_error_hits);
  return 0;
}

static int test_ipc_security_validators(void) {
  using namespace onion::ipc;
  TEST_ASSERT_TRUE(has_path_traversal_segment("/data/../etc/passwd"));
  TEST_ASSERT_TRUE(has_path_traversal_segment("/data/sub/.."));
  TEST_ASSERT_TRUE(!has_path_traversal_segment("/data/..cache/item"));
  TEST_ASSERT_TRUE(!has_path_traversal_segment("/data/OnionHEN/config.ini"));

  TEST_ASSERT_TRUE(!is_safe_abs_path(""));
  TEST_ASSERT_TRUE(!is_safe_abs_path("relative/path"));
  TEST_ASSERT_TRUE(!is_safe_abs_path("/data/../escape"));
  TEST_ASSERT_TRUE(!is_safe_abs_path(std::string_view("/data/\0bad", 10)));
  TEST_ASSERT_TRUE(is_safe_abs_path("/data/OnionHEN/config.ini"));

  TEST_ASSERT_TRUE(!is_safe_mutable_tree_path("/"));
  TEST_ASSERT_TRUE(!is_safe_mutable_tree_path("/user"));
  TEST_ASSERT_TRUE(!is_safe_mutable_tree_path("/user/"));
  TEST_ASSERT_TRUE(!is_safe_mutable_tree_path("/data"));
  TEST_ASSERT_TRUE(is_safe_mutable_tree_path("/user/temp/pkg"));
  TEST_ASSERT_TRUE(is_safe_mutable_tree_path("/data/OnionHEN/cache"));

  TEST_ASSERT_TRUE(
      validate_remount_paths("/data/mods/CUSA00001", "/system_ex/app/CUSA00001"));
  TEST_ASSERT_TRUE(
      validate_remount_paths("/data/mods/CUSA00001", "/user/app/CUSA00001"));
  TEST_ASSERT_TRUE(
      !validate_remount_paths("/data/mods/CUSA00001", "/system_ex/app/"));
  TEST_ASSERT_TRUE(
      !validate_remount_paths("/data/../mods", "/system_ex/app/CUSA00001"));
  TEST_ASSERT_TRUE(!validate_remount_paths("/data/mods", "/etc"));

  TEST_ASSERT_TRUE(is_safe_title_id("PPSA01234"));
  TEST_ASSERT_TRUE(is_safe_title_id("CUSA_99999"));
  TEST_ASSERT_TRUE(!is_safe_title_id(""));
  TEST_ASSERT_TRUE(!is_safe_title_id("../CUSA00001"));

  TEST_ASSERT_TRUE(is_payload_identity_key("p0123456789abcdef", 17));
  TEST_ASSERT_TRUE(!is_payload_identity_key("x0123456789abcdef", 17));
  TEST_ASSERT_TRUE(!is_payload_identity_key("p0123456789ABCDEF", 17));

  TEST_ASSERT_TRUE(is_valid_cheat_view_mode("browse"));
  TEST_ASSERT_TRUE(is_valid_cheat_view_mode("runtime"));
  TEST_ASSERT_TRUE(!is_valid_cheat_view_mode("admin"));

  TEST_ASSERT_TRUE(!is_valid_user_target_pid(0));
  TEST_ASSERT_TRUE(!is_valid_user_target_pid(1));
  TEST_ASSERT_TRUE(is_valid_user_target_pid(42));
  return 0;
}

extern "C" int test_msg_protocol_suite(void) {
  int failures = 0;
  failures += onion_test_run("ipc_paths_magic", test_ipc_paths_and_magic);
  failures += onion_test_run("crit_cmd_base_order", test_crit_command_base_and_order);
  failures += onion_test_run("util_cmd_base", test_util_command_base);
  failures += onion_test_run("special_cmds_stable", test_special_commands_stable);
  failures += onion_test_run("plugin_cmds_stable", test_plugin_commands_stable);
  failures += onion_test_run("ipc_ret_distinct", test_ipc_ret_distinct);
  failures += onion_test_run("unified_wire_header_roundtrip",
                             test_unified_wire_header_roundtrip);
  failures += onion_test_run("ipc_command_router_evaluation",
                             test_ipc_command_router_evaluation);
  failures +=
      onion_test_run("ipc_security_validators", test_ipc_security_validators);
  return failures;
}
