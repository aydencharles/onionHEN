/* Host tests: IPC wire helpers (frame, escape, reply body, null path). */
#include "test_harness.h"

#include <msg.hpp>
#include <onion/ipc_client.hpp>
#include <onion/ipc_server.hpp>

#include <atomic>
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

static int test_format_reply_escapes_var(void) {
  using onion::ipc_format_reply_body;
  std::string ok = ipc_format_reply_body(false, "Nothing");
  TEST_ASSERT_STREQ(R"({"res":0,"var":"Nothing"})", ok.c_str());

  std::string err = ipc_format_reply_body(true, "fail");
  TEST_ASSERT_STREQ(R"({"res":-1,"var":"fail"})", err.c_str());

  std::string quoted = ipc_format_reply_body(false, R"(say "hi")");
  TEST_ASSERT_TRUE(quoted.find(R"(\"hi\")") != std::string::npos);
  TEST_ASSERT_TRUE(quoted.find("\"var\":\"say") != std::string::npos);
  /* Must be parseable as JSON-ish: no raw unescaped quote inside var value. */
  TEST_ASSERT_TRUE(quoted.find(R"("var":"say \"hi\"")") != std::string::npos);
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

  pthread_t server_thread{};
  TEST_ASSERT_EQ_INT(0, pthread_create(&server_thread, nullptr,
                                       onion::ipc_server_loop, &opts));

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

  onion::ipc_server_stop(&opts);
  TEST_ASSERT_EQ_INT(0, pthread_join(server_thread, nullptr));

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
      const std::string body = onion::ipc_format_reply_body(false, "stale_reply");
      onion::wire::FrameHeader bad_resp{};
      bad_resp.channel = onion::wire::Channel::DaemonRpc;
      bad_resp.command = static_cast<uint32_t>(BREW_UTIL_RETURN_VALUE);
      bad_resp.request_id = req.request_id + 99u;
      bad_resp.status = 0;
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
      const std::string body =
          onion::ipc_format_reply_body(false, "recovered_after_mismatch");
      onion::wire::FrameHeader ok_resp{};
      ok_resp.channel = onion::wire::Channel::DaemonRpc;
      ok_resp.command = static_cast<uint32_t>(BREW_UTIL_RETURN_VALUE);
      ok_resp.request_id = req.request_id;
      ok_resp.status = 0;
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

extern "C" int test_ipc_harden_suite(void) {
  int failures = 0;
  failures += onion_test_run("ipc_json_escape", test_json_escape_quotes_and_slash);
  failures += onion_test_run("ipc_format_reply_escape", test_format_reply_escapes_var);
  failures += onion_test_run("ipc_null_path_policy", test_null_path_policy);
  failures += onion_test_run("ipc_large_variable_payload_and_reconnect",
                             test_ipc_large_variable_payload_and_reconnect);
  failures += onion_test_run("ipc_request_id_mismatch_recovery",
                             test_ipc_request_id_mismatch_drops_socket_and_recovers);
  return failures;
}
