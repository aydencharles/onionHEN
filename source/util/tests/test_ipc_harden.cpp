/* Host tests: IPC wire helpers (single-layer frames, binary RPC, recovery). */
#include "test_harness.h"

#include <cJSON.hpp>
#include <msg.hpp>
#include <onion/ipc_client.hpp>
#include <onion/ipc_router.hpp>
#include <onion/ipc_server.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

static int test_json_escape_quotes_and_slash(void) {
  std::string e = onion::ipc_json_escape(R"(a"b\c)");
  TEST_ASSERT_STREQ(R"(a\"b\\c)", e.c_str());
  std::string nl = onion::ipc_json_escape("x\ny");
  TEST_ASSERT_STREQ(R"(x\ny)", nl.c_str());
  return 0;
}

static int test_null_path_policy(void) {
  /* Mirror daemon handle_ipc guards: missing path is hard fail. */
  auto missing = [](const char *p) -> bool { return !p || !*p; };
  TEST_ASSERT_TRUE(missing(nullptr));
  TEST_ASSERT_TRUE(missing(""));
  TEST_ASSERT_TRUE(!missing("/data/OnionHEN"));
  return 0;
}

static std::atomic<int> g_echo_seq{0};

static void echo_ipc_handler(onion::IpcClientArgs *client, std::string &msg,
                             DaemonCommands cmd) {
  (void)msg;
  if (cmd == BREW_UTIL_TEST_CONNECTION) {
    const int seq = g_echo_seq.fetch_add(1) + 1;
    onion::ipc_reply(client->socket, BREW_UTIL_RETURN_VALUE, false,
                     "pong:" + std::to_string(seq));
    return;
  }
  if (cmd == BREW_UTIL_GET_GAME_CHEAT) {
    /* 200 KiB JSON payload (>48x old 4 KB frame cap) returned directly on wire. */
    std::string large_json = "{\"mode\":\"browse\",\"items\":\"";
    large_json.append(200 * 1024, 'C');
    large_json.append("\"}");
    onion::ipc_reply(client->socket, BREW_UTIL_RETURN_VALUE, false, large_json);
    return;
  }
  onion::ipc_reply(client->socket, BREW_UTIL_RETURN_VALUE, true, "unsupported");
}

static int test_ipc_large_variable_payload_and_reconnect(void) {
  g_echo_seq.store(0);
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_ipc_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  std::atomic_bool running{true};
  std::atomic<int> server_fd{-1};
  onion::IpcServerOptions opts{};
  opts.socket_path = sock_path;
  opts.handler = echo_ipc_handler;
  opts.reply_cmd = BREW_UTIL_RETURN_VALUE;
  opts.detach_clients = true;
  opts.tag = "test-util-ipc";
  opts.running = &running;
  opts.server_fd = &server_fd;

  struct ServerStop {
    pthread_t thread{};
    onion::IpcServerOptions *opts = nullptr;
    bool armed = false;
    void finish() {
      if (!armed)
        return;
      armed = false;
      onion::ipc_server_stop(opts);
      (void)pthread_join(thread, nullptr);
    }
    ~ServerStop() { finish(); }
  } server_stop;

  TEST_ASSERT_EQ_INT(0, pthread_create(&server_stop.thread, nullptr,
                                       onion::ipc_server_loop, &opts));
  server_stop.opts = &opts;
  server_stop.armed = true;

  for (int i = 0; i < 100 && server_fd.load(std::memory_order_acquire) < 0; ++i) {
    usleep(10 * 1000);
  }
  TEST_ASSERT_TRUE(server_fd.load(std::memory_order_acquire) >= 0);

  IPC_Client client(sock_path, /*util_daemon=*/true, /*recv_timeout_ms=*/2000);
  std::string reply;
  TEST_ASSERT_TRUE(client.ipc_send_command(BREW_UTIL_TEST_CONNECTION, reply));
  TEST_ASSERT_STREQ("pong:1", reply.c_str());

  /* Large >200 KiB response round-trips intact over the same stream without temp files. */
  std::string large_reply;
  TEST_ASSERT_TRUE(
      client.ipc_send_command(BREW_UTIL_GET_GAME_CHEAT, large_reply, "{}"));
  TEST_ASSERT_TRUE(large_reply.size() > 200u * 1024u);
  TEST_ASSERT_TRUE(large_reply.find("\"mode\":\"browse\"") != std::string::npos);

  /* Simulate Rest Mode resume rebind: shuts down active client FDs and re-listens. */
  onion::ipc_server_restart(&opts);
  for (int i = 0; i < 100; ++i) {
    struct stat st {};
    if (server_fd.load(std::memory_order_acquire) >= 0 &&
        stat(sock_path, &st) == 0) {
      break;
    }
    usleep(10 * 1000);
  }
  /* Give peer FIN a moment to land so idle-socket health check + reconnect run. */
  usleep(20 * 1000);

  reply.clear();
  TEST_ASSERT_TRUE(client.ipc_send_command(BREW_UTIL_TEST_CONNECTION, reply));
  TEST_ASSERT_STREQ("pong:2", reply.c_str());

  server_stop.finish();

  struct stat st {};
  TEST_ASSERT_TRUE(stat(sock_path, &st) != 0);
  return 0;
}

namespace {
struct MismatchServerCtx {
  int listen_fd = -1;
};

void *mismatch_server_main(void *arg) {
  auto *ctx = static_cast<MismatchServerCtx *>(arg);
  /* 1st connection: reply with wrong request_id to simulate late/desynced frame. */
  const int c1 = onion::ipc_network_accept(ctx->listen_fd);
  if (c1 >= 0) {
    onion::wire::FrameHeader req{};
    std::vector<uint8_t> payload;
    if (onion::ipc_recv_frame(c1, onion::wire::Channel::DaemonRpc,
                              onion::wire::kMaxDaemonPayloadSize, req,
                              payload)) {
      const std::string body = "stale_reply";
      onion::wire::FrameHeader bad_resp{};
      bad_resp.channel = onion::wire::Channel::DaemonRpc;
      bad_resp.command = static_cast<uint32_t>(BREW_UTIL_RETURN_VALUE);
      bad_resp.request_id = req.request_id + 99u;
      bad_resp.status = static_cast<int32_t>(IPC_Ret::NO_ERROR);
      bad_resp.payload_size = static_cast<uint32_t>(body.size());
      (void)onion::ipc_send_frame(
          c1, bad_resp,
          std::span<const uint8_t>(
              reinterpret_cast<const uint8_t *>(body.data()), body.size()));
    }
    onion::ipc_network_close(c1);
  }

  /* 2nd connection: echo matching request_id cleanly. */
  const int c2 = onion::ipc_network_accept(ctx->listen_fd);
  if (c2 >= 0) {
    onion::wire::FrameHeader req{};
    std::vector<uint8_t> payload;
    if (onion::ipc_recv_frame(c2, onion::wire::Channel::DaemonRpc,
                              onion::wire::kMaxDaemonPayloadSize, req,
                              payload)) {
      const std::string body = "recovered_after_mismatch";
      onion::wire::FrameHeader ok_resp{};
      ok_resp.channel = onion::wire::Channel::DaemonRpc;
      ok_resp.command = static_cast<uint32_t>(BREW_UTIL_RETURN_VALUE);
      ok_resp.request_id = req.request_id;
      ok_resp.status = static_cast<int32_t>(IPC_Ret::NO_ERROR);
      ok_resp.payload_size = static_cast<uint32_t>(body.size());
      (void)onion::ipc_send_frame(
          c2, ok_resp,
          std::span<const uint8_t>(
              reinterpret_cast<const uint8_t *>(body.data()), body.size()));
    }
    onion::ipc_network_close(c2);
  }
  return nullptr;
}
} // namespace

static int test_ipc_request_id_mismatch_drops_socket_and_recovers(void) {
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_reqid_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  MismatchServerCtx ctx{};
  ctx.listen_fd = onion::ipc_network_listen(sock_path);
  TEST_ASSERT_TRUE(ctx.listen_fd >= 0);

  pthread_t server_thread{};
  TEST_ASSERT_EQ_INT(
      0, pthread_create(&server_thread, nullptr, mismatch_server_main, &ctx));

  IPC_Client client(sock_path, /*util_daemon=*/true, /*recv_timeout_ms=*/2000);
  std::string reply = "initial";
  TEST_ASSERT_TRUE(!client.ipc_send_command(BREW_UTIL_TEST_CONNECTION, reply));
  TEST_ASSERT_STREQ("initial", reply.c_str());

  TEST_ASSERT_TRUE(client.ipc_send_command(BREW_UTIL_TEST_CONNECTION, reply));
  TEST_ASSERT_STREQ("recovered_after_mismatch", reply.c_str());

  TEST_ASSERT_EQ_INT(0, pthread_join(server_thread, nullptr));
  onion::ipc_network_close(ctx.listen_fd);
  (void)unlink(sock_path);
  return 0;
}

namespace {
struct BinaryProbeFrame {
  uint32_t magic;
  uint16_t zero_pad;
  uint16_t flags;
  uint64_t address;
};

onion::ipc::Reply routed_json_handler(const onion::ipc::RequestContext &ctx) {
  const cJSON *mode = cJSON_GetObjectItemCaseSensitive(ctx.json, "mode");
  if (!cJSON_IsString(mode) || !mode->valuestring)
    return onion::ipc::Reply::invalid("missing_mode");
  if (std::strcmp(mode->valuestring, "fail") == 0)
    return onion::ipc::Reply::failed("engine_busy");
  return onion::ipc::Reply::ok("{\"ok\":true,\"title\":\"PPSA01234\"}");
}

onion::ipc::Reply routed_binary_handler(const onion::ipc::RequestContext &ctx) {
  if (ctx.raw_payload.size() != sizeof(BinaryProbeFrame))
    return onion::ipc::Reply::invalid("bad_binary_size");
  BinaryProbeFrame frame{};
  std::memcpy(&frame, ctx.raw_payload.data(), sizeof(frame));
  frame.flags = static_cast<uint16_t>(frame.flags | 0x8000u);
  frame.address ^= 0x00FF00FF00FF00FFull;
  return onion::ipc::Reply::ok_binary(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t *>(&frame), sizeof(frame)));
}

void routed_ipc_server_handler(onion::IpcClientArgs *client, std::string &msg,
                               DaemonCommands cmd) {
  using onion::ipc::CommandRouter;
  using onion::ipc::PayloadKind;
  using onion::ipc::RouteEntry;

  static const CommandRouter router = [] {
    CommandRouter r(BREW_RETURN_VALUE);
    static constexpr RouteEntry kEntries[] = {
        {BREW_STAT_CMD, PayloadKind::Json, routed_json_handler, "stat"},
        {BREW_TARGET_PATCH_SYNC, PayloadKind::Binary, routed_binary_handler,
         "bin_sync"},
    };
    (void)r.register_routes(kEntries);
    return r;
  }();

  router.dispatch(client, cmd,
                  std::span<const uint8_t>(
                      reinterpret_cast<const uint8_t *>(msg.data()),
                      msg.size()));
}
} // namespace

static int test_ipc_single_layer_wire_and_binary_roundtrip(void) {
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_wire_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  std::atomic_bool running{true};
  std::atomic<int> server_fd{-1};
  onion::IpcServerOptions opts{};
  opts.socket_path = sock_path;
  opts.handler = routed_ipc_server_handler;
  opts.reply_cmd = BREW_RETURN_VALUE;
  opts.detach_clients = true;
  opts.tag = "test-wire-ipc";
  opts.running = &running;
  opts.server_fd = &server_fd;

  pthread_t server_thread{};
  TEST_ASSERT_EQ_INT(0, pthread_create(&server_thread, nullptr,
                                       onion::ipc_server_loop, &opts));
  for (int i = 0; i < 100 && server_fd.load(std::memory_order_acquire) < 0; ++i)
    usleep(10 * 1000);
  TEST_ASSERT_TRUE(server_fd.load(std::memory_order_acquire) >= 0);

  /* 1. Verify raw wire frame has NO outer {"res":..,"var":..} wrapper. */
  const int raw_fd = onion::ipc_unix_connect(sock_path);
  TEST_ASSERT_TRUE(raw_fd >= 0);
  const std::string req_json = "{\"mode\":\"ok\"}";
  onion::wire::FrameHeader raw_req{};
  raw_req.channel = onion::wire::Channel::DaemonRpc;
  raw_req.command = static_cast<uint32_t>(BREW_STAT_CMD);
  raw_req.request_id = 77u;
  raw_req.status = 0;
  raw_req.payload_size = static_cast<uint32_t>(req_json.size());
  TEST_ASSERT_TRUE(onion::ipc_send_frame(
      raw_fd, raw_req,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(req_json.data()), req_json.size())));

  onion::wire::FrameHeader raw_resp{};
  std::vector<uint8_t> raw_payload;
  TEST_ASSERT_TRUE(onion::ipc_recv_frame(
      raw_fd, onion::wire::Channel::DaemonRpc,
      onion::wire::kMaxDaemonPayloadSize, raw_resp, raw_payload));
  onion::ipc_network_close(raw_fd);
  TEST_ASSERT_EQ_U64(77u, raw_resp.request_id);
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::NO_ERROR), raw_resp.status);
  const std::string wire_text(
      reinterpret_cast<const char *>(raw_payload.data()), raw_payload.size());
  TEST_ASSERT_STREQ("{\"ok\":true,\"title\":\"PPSA01234\"}", wire_text.c_str());
  TEST_ASSERT_TRUE(wire_text.find("\"var\"") == std::string::npos);

  /* 2. Verify IPC_Client status propagation + error body preservation. */
  IPC_Client client(sock_path, /*util_daemon=*/false, /*recv_timeout_ms=*/2000);
  std::string err_reply;
  TEST_ASSERT_TRUE(!client.ipc_send_command(BREW_STAT_CMD, err_reply, "{}"));
  TEST_ASSERT_STREQ("missing_mode", err_reply.c_str());

  std::vector<uint8_t> fail_bytes;
  IPC_Ret status = IPC_Ret::NO_ERROR;
  const std::string fail_req = "{\"mode\":\"fail\"}";
  TEST_ASSERT_TRUE(!client.ipc_call_raw(
      BREW_STAT_CMD,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(fail_req.data()), fail_req.size()),
      fail_bytes, &status));
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::OPERATION_FAILED),
                     static_cast<int>(status));
  const std::string fail_msg(reinterpret_cast<const char *>(fail_bytes.data()),
                             fail_bytes.size());
  TEST_ASSERT_STREQ("engine_busy", fail_msg.c_str());

  /* 3. Verify raw binary struct with embedded NUL bytes round-trips intact. */
  BinaryProbeFrame in_bin{};
  in_bin.magic = 0x004E494Fu; /* contains 0x00 MSB */
  in_bin.zero_pad = 0u;       /* two embedded NUL bytes */
  in_bin.flags = 0x0007u;
  in_bin.address = 0x1100220033004400ull;

  std::vector<uint8_t> out_bytes;
  status = IPC_Ret::INVALID;
  TEST_ASSERT_TRUE(client.ipc_call_raw(
      BREW_TARGET_PATCH_SYNC,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(&in_bin),
                               sizeof(in_bin)),
      out_bytes, &status));
  TEST_ASSERT_EQ_INT(static_cast<int>(IPC_Ret::NO_ERROR),
                     static_cast<int>(status));
  TEST_ASSERT_EQ_U64(sizeof(BinaryProbeFrame), out_bytes.size());
  BinaryProbeFrame out_bin{};
  std::memcpy(&out_bin, out_bytes.data(), sizeof(out_bin));
  TEST_ASSERT_EQ_U64(in_bin.magic, out_bin.magic);
  TEST_ASSERT_EQ_INT(0, out_bin.zero_pad);
  TEST_ASSERT_EQ_INT(0x8007, out_bin.flags);
  TEST_ASSERT_EQ_U64(in_bin.address ^ 0x00FF00FF00FF00FFull, out_bin.address);

  onion::ipc_server_stop(&opts);
  TEST_ASSERT_EQ_INT(0, pthread_join(server_thread, nullptr));
  return 0;
}

namespace {
void record_per_client_last_ret(onion::IpcClientArgs *client, DaemonCommands cmd,
                                const onion::ipc::Reply &reply) {
  if (client && cmd != BREW_LAST_RET) {
    client->last_error = (reply.status != IPC_Ret::NO_ERROR) ? -1 : 0;
  }
}

onion::ipc::Reply last_ret_probe_ping(const onion::ipc::RequestContext &) {
  return onion::ipc::Reply::ok("pong");
}

onion::ipc::Reply last_ret_probe_op(const onion::ipc::RequestContext &ctx) {
  const cJSON *fail = cJSON_GetObjectItemCaseSensitive(ctx.json, "fail");
  if (cJSON_IsTrue(fail))
    return onion::ipc::Reply::failed("op_failed");
  const cJSON *sleep_ms = cJSON_GetObjectItemCaseSensitive(ctx.json, "sleep_ms");
  if (cJSON_IsNumber(sleep_ms) && sleep_ms->valueint > 0)
    usleep(static_cast<useconds_t>(sleep_ms->valueint) * 1000u);
  return onion::ipc::Reply::ok("op_ok");
}

onion::ipc::Reply last_ret_probe_query(const onion::ipc::RequestContext &ctx) {
  const int last = ctx.client ? ctx.client->last_error : 0;
  return last != 0 ? onion::ipc::Reply::failed("1")
                   : onion::ipc::Reply::ok("0");
}

void isolated_last_ret_handler(onion::IpcClientArgs *client, std::string &msg,
                               DaemonCommands cmd) {
  using onion::ipc::CommandRouter;
  using onion::ipc::PayloadKind;
  using onion::ipc::RouteEntry;

  static const CommandRouter router = [] {
    CommandRouter r(BREW_RETURN_VALUE,
                    {.on_malformed_json = nullptr,
                     .on_unknown_command = nullptr,
                     .on_reply = record_per_client_last_ret});
    static constexpr RouteEntry kRoutes[] = {
        {BREW_TEST_CONNECTION, PayloadKind::None, last_ret_probe_ping, "ping"},
        {BREW_STAT_CMD, PayloadKind::Json, last_ret_probe_op, "op"},
        {BREW_LAST_RET, PayloadKind::None, last_ret_probe_query, "last_ret"},
    };
    (void)r.register_routes(kRoutes);
    return r;
  }();

  router.dispatch(client, cmd,
                  std::span<const uint8_t>(
                      reinterpret_cast<const uint8_t *>(msg.data()),
                      msg.size()));
}
} // namespace

static int test_ipc_per_connection_last_ret_and_worker_concurrency(void) {
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_lastret_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  onion::IpcServer server(sock_path, isolated_last_ret_handler,
                          BREW_RETURN_VALUE, "test-crit-kq",
                          /*worker_threads=*/2);
  TEST_ASSERT_TRUE(server.start());
  for (int i = 0; i < 100 && !server.is_listening(); ++i)
    usleep(5 * 1000);
  TEST_ASSERT_TRUE(server.is_listening());

  IPC_Client client_a(sock_path, /*util_daemon=*/false, /*recv_timeout_ms=*/2000);
  IPC_Client client_b(sock_path, /*util_daemon=*/false, /*recv_timeout_ms=*/2000);

  /* Client A fails an operation -> last_error = -1 on Client A's socket. */
  std::string out_a;
  TEST_ASSERT_TRUE(
      !client_a.ipc_send_command(BREW_STAT_CMD, out_a, "{\"fail\":true}"));
  TEST_ASSERT_STREQ("op_failed", out_a.c_str());

  /* Client B succeeds multiple operations -> must NOT clobber Client A! */
  for (int i = 0; i < 5; ++i) {
    std::string out_b;
    TEST_ASSERT_TRUE(
        client_b.ipc_send_command(BREW_STAT_CMD, out_b, "{\"fail\":false}"));
    TEST_ASSERT_STREQ("op_ok", out_b.c_str());
  }

  /* Verify per-connection BREW_LAST_RET isolation. */
  std::string ret_a;
  TEST_ASSERT_TRUE(!client_a.ipc_send_command(BREW_LAST_RET, ret_a));
  TEST_ASSERT_STREQ("1", ret_a.c_str());

  std::string ret_b;
  TEST_ASSERT_TRUE(client_b.ipc_send_command(BREW_LAST_RET, ret_b));
  TEST_ASSERT_STREQ("0", ret_b.c_str());

  /* Verify worker-pool concurrency: slow command on A doesn't block probe on B. */
  struct SlowCallCtx {
    IPC_Client *client;
    bool ok = false;
  } slow_ctx{&client_a, false};
  pthread_t slow_thr{};
  TEST_ASSERT_EQ_INT(
      0, pthread_create(
             &slow_thr, nullptr,
             +[](void *p) -> void * {
               auto *c = static_cast<SlowCallCtx *>(p);
               std::string s;
               c->ok = c->client->ipc_send_command(BREW_STAT_CMD, s,
                                                   "{\"sleep_ms\":120}");
               return nullptr;
             },
             &slow_ctx));
  usleep(20 * 1000);
  std::string fast_probe;
  TEST_ASSERT_TRUE(
      client_b.ipc_send_command(BREW_TEST_CONNECTION, fast_probe));
  TEST_ASSERT_STREQ("pong", fast_probe.c_str());
  TEST_ASSERT_EQ_INT(0, pthread_join(slow_thr, nullptr));
  TEST_ASSERT_TRUE(slow_ctx.ok);

  server.stop();
  TEST_ASSERT_TRUE(!server.is_running());
  return 0;
}

static int test_ipc_client_pooled_lanes_eliminate_head_of_line_blocking(void) {
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_hol_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  onion::IpcServer server(sock_path, isolated_last_ret_handler,
                          BREW_RETURN_VALUE, "test-hol-kq",
                          /*worker_threads=*/4);
  TEST_ASSERT_TRUE(server.start());
  for (int i = 0; i < 100 && !server.is_listening(); ++i)
    usleep(5 * 1000);
  TEST_ASSERT_TRUE(server.is_listening());

  /* ONE shared IPC_Client instance (same as IPC_Client::get_instance). */
  IPC_Client shared_client(sock_path, /*util_daemon=*/false,
                           /*recv_timeout_ms=*/25000);

  struct BgSlowCtx {
    IPC_Client *client;
    bool ok = false;
    std::string reply{};
  } bg{&shared_client, false, {}};

  pthread_t bg_thread{};
  TEST_ASSERT_EQ_INT(
      0, pthread_create(
             &bg_thread, nullptr,
             +[](void *opaque) -> void * {
               auto *ctx = static_cast<BgSlowCtx *>(opaque);
               ctx->ok = ctx->client->ipc_send_command(
                   BREW_STAT_CMD, ctx->reply, "{\"sleep_ms\":550}");
               return nullptr;
             },
             &bg));

  /* Wait 30ms so background slow RPC is mid-flight on lane 0. */
  usleep(30 * 1000);

  /* Simulated UI thread with 250ms hard ceiling must NOT block behind bg! */
  const auto ui_t0 = std::chrono::steady_clock::now();
  {
    const onion::UiThreadRpcScope ui_guard(250);
    for (int i = 0; i < 5; ++i) {
      std::string pong;
      TEST_ASSERT_TRUE(
          shared_client.ipc_send_command(BREW_TEST_CONNECTION, pong));
      TEST_ASSERT_STREQ("pong", pong.c_str());
    }
  }
  const auto ui_elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - ui_t0)
          .count();
  /* 5 UI fast queries finished in << 300ms while 550ms bg RPC is still running. */
  TEST_ASSERT_TRUE(ui_elapsed_ms < 300);

  TEST_ASSERT_EQ_INT(0, pthread_join(bg_thread, nullptr));
  TEST_ASSERT_TRUE(bg.ok);
  TEST_ASSERT_STREQ("op_ok", bg.reply.c_str());

  server.stop();
  return 0;
}

static int test_ui_thread_rpc_scope_enforces_hard_timeout_ceiling(void) {
  TEST_ASSERT_EQ_INT(-1, onion::UiThreadRpcScope::current_max_timeout_ms());
  {
    const onion::UiThreadRpcScope outer(800);
    TEST_ASSERT_EQ_INT(800, onion::UiThreadRpcScope::current_max_timeout_ms());
    {
      const onion::UiThreadRpcScope inner_tighter(150);
      TEST_ASSERT_EQ_INT(150, onion::UiThreadRpcScope::current_max_timeout_ms());
      const onion::UiThreadRpcScope inner_looser(1200);
      /* Nested scope never loosens an outer tighter UI timeout cap. */
      TEST_ASSERT_EQ_INT(150, onion::UiThreadRpcScope::current_max_timeout_ms());
    }
    TEST_ASSERT_EQ_INT(800, onion::UiThreadRpcScope::current_max_timeout_ms());
  }
  TEST_ASSERT_EQ_INT(-1, onion::UiThreadRpcScope::current_max_timeout_ms());

  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_uicap_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  onion::IpcServer server(sock_path, isolated_last_ret_handler,
                          BREW_RETURN_VALUE, "test-uicap-kq",
                          /*worker_threads=*/4);
  TEST_ASSERT_TRUE(server.start());
  for (int i = 0; i < 100 && !server.is_listening(); ++i)
    usleep(5 * 1000);
  TEST_ASSERT_TRUE(server.is_listening());

  IPC_Client client(sock_path, /*util_daemon=*/false, /*recv_timeout_ms=*/25000);

  const auto t0 = std::chrono::steady_clock::now();
  {
    const onion::UiThreadRpcScope ui_guard(120);
    std::string slow_out = "unchanged";
    TEST_ASSERT_TRUE(!client.ipc_send_command(BREW_STAT_CMD, slow_out,
                                              "{\"sleep_ms\":700}"));
    TEST_ASSERT_STREQ("unchanged", slow_out.c_str());
  }
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
  TEST_ASSERT_TRUE(elapsed_ms < 500);

  /* Timed-out lane was discarded; immediate fast call succeeds on a clean lane. */
  std::string pong;
  TEST_ASSERT_TRUE(client.ipc_send_command(BREW_TEST_CONNECTION, pong));
  TEST_ASSERT_STREQ("pong", pong.c_str());

  server.stop();
  return 0;
}

namespace {
onion::IpcServer *g_worker_self_stop_server = nullptr;

void worker_self_stop_handler(onion::IpcClientArgs *client, std::string &,
                              DaemonCommands cmd) {
  if (cmd == BREW_KILL_DAEMON) {
    onion::ipc_reply(client->socket, BREW_RETURN_VALUE, false, "stopping");
    if (g_worker_self_stop_server) {
      g_worker_self_stop_server->stop();
    }
    return;
  }
  onion::ipc_reply(client->socket, BREW_RETURN_VALUE, false, "pong");
}
} // namespace

static int test_ipc_server_stop_from_worker_handler_does_not_deadlock(void) {
  char sock_path[96] = {};
  std::snprintf(sock_path, sizeof(sock_path), "/tmp/oh_wstop_%d.sock",
                static_cast<int>(getpid()));
  (void)unlink(sock_path);

  onion::IpcServer server(sock_path, worker_self_stop_handler,
                          BREW_RETURN_VALUE, "test-wstop-kq",
                          /*worker_threads=*/4);
  g_worker_self_stop_server = &server;
  TEST_ASSERT_TRUE(server.start());
  for (int i = 0; i < 100 && !server.is_listening(); ++i)
    usleep(5 * 1000);
  TEST_ASSERT_TRUE(server.is_listening());

  IPC_Client client(sock_path, /*util_daemon=*/false, /*recv_timeout_ms=*/2000);
  const auto t0 = std::chrono::steady_clock::now();
  client.kill_daemon();
  for (int i = 0; i < 100 && server.is_running(); ++i)
    usleep(5 * 1000);
  TEST_ASSERT_TRUE(!server.is_running());

  /* External stop() reaps thread_ cleanly without hanging. */
  server.stop();
  g_worker_self_stop_server = nullptr;

  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
  TEST_ASSERT_TRUE(elapsed_ms < 1000);
  return 0;
}

extern "C" int test_ipc_harden_suite(void) {
  int failures = 0;
  failures += onion_test_run("ipc_json_escape", test_json_escape_quotes_and_slash);
  failures += onion_test_run("ipc_null_path_policy", test_null_path_policy);
  failures += onion_test_run("ipc_large_variable_payload_and_reconnect",
                             test_ipc_large_variable_payload_and_reconnect);
  failures += onion_test_run("ipc_request_id_mismatch_recovery",
                             test_ipc_request_id_mismatch_drops_socket_and_recovers);
  failures += onion_test_run("ipc_single_layer_wire_and_binary_roundtrip",
                             test_ipc_single_layer_wire_and_binary_roundtrip);
  failures += onion_test_run(
      "ipc_per_connection_last_ret_and_worker_concurrency",
      test_ipc_per_connection_last_ret_and_worker_concurrency);
  failures += onion_test_run(
      "ipc_client_pooled_lanes_no_hol_blocking",
      test_ipc_client_pooled_lanes_eliminate_head_of_line_blocking);
  failures += onion_test_run(
      "ipc_ui_thread_rpc_scope_timeout_ceiling",
      test_ui_thread_rpc_scope_enforces_hard_timeout_ceiling);
  failures += onion_test_run(
      "ipc_server_stop_from_worker_no_deadlock",
      test_ipc_server_stop_from_worker_handler_does_not_deadlock);
  return failures;
}
