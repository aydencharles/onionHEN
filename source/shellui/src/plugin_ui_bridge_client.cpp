#include "plugin_ui_bridge_client.hpp"

#include "dynamic_ui_runtime.hpp"
#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "pkg_installer.hpp"

#include <onion/ipc_server.hpp>
#include <onion/log.h>
#include <onion/plugin_ui_bridge.hpp>
#include <onion/system_tmp.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace onion::shellui::plugin_ui_bridge {
namespace {

constexpr auto kReconnectBackoff = std::chrono::seconds(1);

std::atomic_bool g_started{false};
std::atomic_bool g_running{false};
std::atomic<int> g_socket{-1};

/* Serializes start()/stop() and pthread_join(). */
std::mutex g_join_mutex;
pthread_t g_thread{};
bool g_thread_joinable = false;

/* Held across send() and close() so the socket FD cannot be reused mid-send. */
std::mutex g_send_mutex;

/* Never held across blocking send()/recv(); serializes socket publish/shutdown. */
std::mutex g_lifecycle_mutex;

/* Wakes reconnect sleep immediately on stop(). */
std::mutex g_wait_mutex;
std::condition_variable g_wait_cv;

bool send_action(plugin_ui::Handle handle, const plugin_ui::Node &node,
                 std::string_view value, void *) {
  if (!g_running.load(std::memory_order_acquire))
    return false;

  std::vector<uint8_t> payload;
  if (!onion::plugin_bridge::encode_action({handle, node.id, std::string(value)},
                                           payload))
    return false;

  uint8_t header[onion::plugin_bridge::kFrameHeaderSize];
  if (!onion::plugin_bridge::encode_frame_header(
          {onion::plugin_bridge::MessageType::Action,
           static_cast<uint32_t>(payload.size())},
          header))
    return false;

  std::lock_guard<std::mutex> lock(g_send_mutex);
  const int socket = g_socket.load(std::memory_order_acquire);
  if (socket < 0)
    return false;
  const bool sent =
      ipc_network_send_full(socket, header, sizeof(header)) ==
          static_cast<int>(sizeof(header)) &&
      ipc_network_send_full(socket, payload.data(),
                            static_cast<int32_t>(payload.size())) ==
          static_cast<int>(payload.size());
  if (!sent)
    (void)shutdown(socket, SHUT_RDWR);
  return sent;
}

void shutdown_active_socket() {
  std::lock_guard<std::mutex> life_lock(g_lifecycle_mutex);
  const int socket = g_socket.load(std::memory_order_acquire);
  if (socket >= 0)
    (void)shutdown(socket, SHUT_RDWR);
}

void close_socket(int expected) {
  shutdown_active_socket();
  std::lock_guard<std::mutex> send_lock(g_send_mutex);
  std::lock_guard<std::mutex> life_lock(g_lifecycle_mutex);
  if (g_socket.compare_exchange_strong(expected, -1)) {
    (void)shutdown(expected, SHUT_RDWR);
    ipc_network_close(expected);
  }
}

void wait_before_retry() {
  std::unique_lock<std::mutex> lock(g_wait_mutex);
  g_wait_cv.wait_for(lock, kReconnectBackoff, [] {
    return !g_running.load(std::memory_order_acquire);
  });
}

bool receive_snapshots(int socket) {
  while (g_running.load(std::memory_order_acquire)) {
    uint8_t header_bytes[onion::plugin_bridge::kFrameHeaderSize];
    if (ipc_network_recv_full(socket, header_bytes, sizeof(header_bytes)) !=
        static_cast<int>(sizeof(header_bytes)))
      return false;

    if (!g_running.load(std::memory_order_acquire))
      return false;

    onion::plugin_bridge::FrameHeader header;
    if (!onion::plugin_bridge::decode_frame_header(header_bytes, header) ||
        (header.type != onion::plugin_bridge::MessageType::Snapshot &&
         header.type != onion::plugin_bridge::MessageType::InstallPkg))
      return false;

    std::vector<uint8_t> payload(header.payload_size);
    if (!payload.empty() &&
        ipc_network_recv_full(socket, payload.data(),
                              static_cast<int32_t>(payload.size())) !=
            static_cast<int>(payload.size()))
      return false;

    if (!g_running.load(std::memory_order_acquire))
      return false;

    if (header.type == onion::plugin_bridge::MessageType::InstallPkg) {
      std::string sys_path(payload.begin(), payload.end());
      const std::string sh_path = pkg_search_path_shellui_view(sys_path);
      const std::size_t slash = sys_path.find_last_of('/');
      const std::string name =
          slash == std::string::npos ? sys_path : sys_path.substr(slash + 1);
      const PkgInstallerResult res = install_pkg_file(sys_path, sh_path, name);
      if (res.started) {
        notify("notify.file_browser.pkg_install_started_fmt", name.c_str());
      } else {
        LOG_WARN("[plugin-bridge] remote PKG install failed path=%s rc=%d",
                 sys_path.c_str(), res.error_code);
        notify("notify.file_browser.import_failed_fmt", name.c_str());
      }
      continue;
    }

    plugin_ui::RegistrySnapshot snapshot;
    std::string error;
    if (!onion::plugin_bridge::decode_snapshot(payload, snapshot, &error)) {
      LOG_WARN("[plugin-bridge] rejected daemon snapshot: %s", error.c_str());
      return false;
    }
    dynamic_ui::replace_snapshot(std::move(snapshot));
  }
  return true;
}

void *reader_thread(void *) {
  while (g_running.load(std::memory_order_acquire)) {
    const int socket = ipc_unix_connect(ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);
    if (socket < 0) {
      wait_before_retry();
      continue;
    }

    {
      std::lock_guard<std::mutex> life_lock(g_lifecycle_mutex);
      if (!g_running.load(std::memory_order_acquire)) {
        ipc_network_close(socket);
        break;
      }
      g_socket.store(socket, std::memory_order_release);
    }

    LOG_INFO("[plugin-bridge] connected to daemon");
    (void)receive_snapshots(socket);
    close_socket(socket);
    dynamic_ui::replace_snapshot({});
    if (!g_running.load(std::memory_order_acquire))
      break;
    LOG_WARN("[plugin-bridge] daemon disconnected; reconnecting");
    wait_before_retry();
  }
  return nullptr;
}

} // namespace

bool start() {
  std::lock_guard<std::mutex> join_lock(g_join_mutex);
  if (g_started.load(std::memory_order_acquire))
    return true;

  g_running.store(true, std::memory_order_release);
  dynamic_ui::set_action_sink(send_action, nullptr);
  if (pthread_create(&g_thread, nullptr, reader_thread, nullptr) != 0) {
    dynamic_ui::set_action_sink(nullptr, nullptr);
    g_running.store(false, std::memory_order_release);
    return false;
  }
  g_thread_joinable = true;
  g_started.store(true, std::memory_order_release);
  return true;
}

void stop() {
  std::lock_guard<std::mutex> join_lock(g_join_mutex);
  if (!g_started.load(std::memory_order_acquire) && !g_thread_joinable)
    return;

  g_running.store(false, std::memory_order_release);
  dynamic_ui::set_action_sink(nullptr, nullptr);
  shutdown_active_socket();
  {
    std::lock_guard<std::mutex> wait_lock(g_wait_mutex);
    g_wait_cv.notify_all();
  }

  if (g_thread_joinable) {
    if (!pthread_equal(pthread_self(), g_thread))
      (void)pthread_join(g_thread, nullptr);
    g_thread_joinable = false;
    g_thread = pthread_t{};
  }

  g_started.store(false, std::memory_order_release);
  dynamic_ui::replace_snapshot({});
}

bool is_running() { return g_running.load(std::memory_order_acquire); }

} // namespace onion::shellui::plugin_ui_bridge
