/* Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

// Include files
#include <cstdint>
#include <onion/ucred.h>
#include <onion/net.h>
#include <onion/proc_query.h>
#include <onion/platform.h>
#include "daemon_ops.hpp"
#include "remote_pkg_http.hpp"
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <string>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <poll.h>

// System includes
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/sysctl.h>
#include <sys/syscall.h>
#include <sys/_pthreadtypes.h>
#include <sys/signal.h>
#include <netinet/in.h>
#include <ps5/klog.h>

// Project includes
#include "daemon_housekeeping.hpp"
#include "globalconf.hpp"
#include "force_120hz.hpp"
#include "ipc.hpp"
#include "plugin_ipc_server.hpp"
#include "plugin_manager_runtime.hpp"
#include "app_lifecycle_runtime.hpp"
#include "sprx_plugin_manager_runtime.hpp"
#include "startup_navigation.hpp"
#include "welcome_toast.hpp"
#include <onion/net.h>
#include <onion/debug_settings_route_policy.hpp>
#include <onion/fault_frame.h>
#include <onion/fault_policy.h>
#include <onion/notify.h>
#include <onion/ready.h>

// Structure definitions
typedef struct {
    int32_t type;             // 0x00
    int32_t req_id;           // 0x04
    int32_t priority;         // 0x08
    int32_t msg_id;           // 0x0C
    int32_t target_id;        // 0x10
    int32_t user_id;          // 0x14
    int32_t unk1;             // 0x18
    int32_t unk2;             // 0x1C
    int32_t app_id;           // 0x20
    int32_t error_num;        // 0x24
    int32_t unk3;             // 0x28
    char use_icon_image_uri;  // 0x2C
    char message[1024];       // 0x2D
    char uri[1024];           // 0x42D
    char unkstr[1024];        // 0x82D
  } OrbisNotificationRequest; // Size = 0xC30

typedef struct app_info {
  uint32_t app_id;
  uint64_t unknown1;
  uint32_t app_type;
  char title_id[10];
  char unknown2[0x3c];
} app_info_t;

// External C declarations
extern "C" {
    int sceKernelSendNotificationRequest(int32_t device,
        OrbisNotificationRequest *req,
        size_t size, int32_t blocking);
    int sceSystemServiceGetAppIdOfRunningBigApp(void);
    int sceNetCtlInit();
    int sceUserServiceInitialize(const int *);
    int sceKernelMprotect(void *addr, size_t len, int prot);
    int sceKernelGetProcessName(int pid, char *name);
    int sceKernelGetAppInfo(int pid, app_info_t *info);

    // PayloadAPI definitions
    #include <ps5/payload.h>

    int sceNotificationSend(int userId, bool isLogged, const char* payload);
}

static constexpr auto DEFAULT_PRIORITY = 256;

static void sig_handler(int signo);

namespace {

void install_crash_handlers() {
  struct sigaction action {};
  action.sa_handler = sig_handler;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;
  int signals[16] = {};
  const size_t count =
      onion_fault_fatal_signals(signals, sizeof(signals) / sizeof(signals[0]));
  for (size_t i = 0; i < count; ++i)
    sigaction(signals[i], &action, nullptr);
}

/**
 * Starts all managed daemon services with symmetric start()/stop() (join)
 * lifecycles and zero detached wild threads.
 */
bool start_daemon_services() {
  if (app_jailbreak_runtime_start()) {
    if (!app_lifecycle_listener_start()) {
      onion::daemon::app_lifecycle::stop();
    }
  } else {
    LOG_WARN("[lifecycle] Big App listener disabled: AppJailbreak runtime is "
             "not ready");
  }

  if (!start_crit_ipc_server()) {
    LOG_ERROR("[daemon] required crit IPC server startup failed");
    app_lifecycle_listener_stop();
    app_jailbreak_runtime_stop();
    return false;
  }

  if (!onion::daemon::plugin_ipc::start())
    LOG_WARN("[daemon] plugin IPC server failed to start");

  if (!onion::daemon::housekeeping::start())
    LOG_WARN("[daemon] unified housekeeping reactor failed to start");

  if (!fps_sampler_start())
    LOG_WARN("[daemon] FPS sampler service failed to start");

  if (!onion::daemon::remote_pkg_http::start())
    LOG_WARN("[daemon] Remote PKG Web UI failed to start");

  return true;
}

} // namespace

static void sig_handler(int signo) {
    /* Disarm immediately so disabled or re-entrant faults never return to the
     * faulting instruction (which would spin forever on SIGSEGV/SIGBUS/SIGILL). */
    if (!is_handler_enabled.exchange(false, std::memory_order_acq_rel)) {
        onion_log_emergency("signal handler disabled, exiting on signal %d", signo);
        _exit(onion_fault_exit_code(signo));
    }
    onion_log_emergency("signal %d received; main OnionHEN has crashed", signo);
    onion_print_backtrace(onion_log_emergency);
    (void)onion_ready_clear(ONION_READY_DAEMON);
    onion_notify_emergency(1, "notify.crash.main");
    _exit(onion_fault_exit_code(signo));
}

/** Initializes the daemon, starts its workers, and publishes readiness. */
int main() {
  /* Raw elfldr uploads default to "payload.elf"; publish our stable name. */
  (void)syscall(SYS_thr_set_name, -1, "onion_daemon.elf");
  (void)signal(SIGPIPE, SIG_IGN);

  onion_log_configure("OnionHEN", "/data/OnionHEN/OnionHEN.log");
  onion_log_configure_crash("/data/OnionHEN/OnionHEN_crash.log");
  /* Real linked kernel export (not a dlsym function-pointer variable). */
  onion_notify_set_send(reinterpret_cast<onion_notify_send_fn>(
      sceKernelSendNotificationRequest));
  onion_notify_set_rich_send(reinterpret_cast<onion_notify_rich_send_fn>(
      sceNotificationSend));

  char buz[255];

  sceNetCtlInit();
  sceUserServiceInitialize(&DEFAULT_PRIORITY);
  LOG_DEBUG("daemon entered");

  const int instance_lock_fd = onion_instance_lock_acquire(ONION_READY_DAEMON);
  if (instance_lock_fd < 0) {
    LOG_WARN("[daemon] instance lock already held; exiting duplicate pid=%d",
             (int)getpid());
    return 0;
  }

  /* Settings (incl. notify i18n language) before any user-facing toast. */
  load_settings();

  OrbisKernelSwVersion sys_ver;
  sceKernelGetProsperoSystemSwVersion(&sys_ver);
  const int fw_ver = (sys_ver.version >> 16);
  const auto debug_settings_route =
      onion::debug_settings_route::DebugSettingsRoutePolicy::for_system_version(
          sys_ver.version);

  install_crash_handlers();

  LOG_INFO("=========== starting OnionHEN (0x%X) ... ===========", fw_ver);
  (void)sceKernelMprotect(&buz[0], 100, 0x7); // probe mprotect / kstuff state
  const bool toolbox_only = (fw_ver >= 0x10000);
  onion::daemon::force_120hz::init(static_cast<uint32_t>(fw_ver),
                                   g_settings.snapshot().unlock_hfr_vrr);

  /* Drop any stale FPS-overlay ready flag from older builds/configs. */
  onion_ready_clear(ONION_FLAG_FPS_OVERLAY);

  /* libonion_proc big-app / name lookups used by get_game_pid / inject paths. */
  onion_proc_set_sce_hooks(
      [](int pid, char *name) -> int {
        return sceKernelGetProcessName(pid, name);
      },
      [](pid_t pid, void *info) -> int {
        return sceKernelGetAppInfo(pid, static_cast<app_info_t *>(info));
      },
      []() -> int { return sceSystemServiceGetAppIdOfRunningBigApp(); });

  (void)onion_net_get_ip_address(&buz[0], sizeof(buz));
  if (!onion::daemon::app_lifecycle::start())
    LOG_ERROR("[lifecycle] startup failed; Big App SPRX events disabled");
  // Load the catalog before the SceSysCore listener can publish an event.
  // Big App lifecycle events then use reconcile() against this initialized
  // catalog, rather than racing a second initial start().
  onion::daemon::sprx_plugins::start();
  if (!start_daemon_services()) {
    (void)onion_ready_clear(ONION_READY_DAEMON);
    return 1;
  }
  for (int attempt = 0;
       attempt < 40 && !crit_ipc_is_listening(); ++attempt)
    usleep(50 * 1000);
  for (int attempt = 0;
       attempt < 100 && !onion::daemon::plugin_ipc::is_listening(); ++attempt)
    usleep(50 * 1000);
  if (onion::daemon::plugin_ipc::is_listening())
    onion::daemon::plugins::start();
  else
    LOG_ERROR("[plugins] startup skipped because plugin IPC is not listening");
  if (!onion_ready_signal_pid(ONION_READY_DAEMON, getpid())) {
    LOG_ERROR("[daemon] failed to publish readiness marker");
    (void)onion_ready_clear(ONION_READY_DAEMON);
    return 1;
  }

  LOG_DEBUG("is toolbox only: %s | ver: %x", toolbox_only ? "Yes" : "No",
            sys_ver.version);

  /* Toolbox injection is independent from the optional post-load navigation. */
  cmd_enable_toolbox();

  const onion::Settings boot_settings = g_settings.snapshot();

  const std::string welcome_toast_json = onion::daemon::make_welcome_toast_json(
      debug_settings_route.toolbox_uri(
          onion::debug_settings_route::UriKind::Simple));
  onion_notify_try_rich(welcome_toast_json.c_str(), "notify.boot.welcome");
  if (boot_settings.show_boot_thanks) {
    onion_notify_debug(/*show_watermark=*/1, "notify.boot.thanks");
  }
  {
    char ip_buf[ONION_NET_IP_ADDRESS_SIZE] = {};
    if (onion_net_get_ip_address(ip_buf, sizeof(ip_buf)) == ONION_NET_IP_OK) {
      onion_notify(1, "Web UI & Remote PKG: http://%s:9080/", ip_buf);
    }
  }
  LOG_INFO("StartUp thread created!! - welcome to OnionHEN");

  onion::daemon::apply_startup_destination(boot_settings);

  daemon_wait_for_stack_shutdown();
  cmd_shutdown_onion_stack();
  return 0;
}
