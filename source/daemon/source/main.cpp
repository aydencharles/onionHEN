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
#include "globalconf.hpp"
#include "force_120hz.hpp"
#include "launcher.hpp"
#include "ipc.hpp"
#include "plugin_ipc_server.hpp"
#include "plugin_manager_runtime.hpp"
#include "app_lifecycle_runtime.hpp"
#include "sprx_plugin_manager_runtime.hpp"
#include "startup_navigation.hpp"
#include "welcome_toast.hpp"
#include <onion/debug_settings_route_policy.hpp>
#include <onion/fault_frame.h>
#include <onion/fault_policy.h>
#include <onion/notify.h>
#include <onion/ready.h>

#define MSG_NOSIGNAL 0x20000 /* do not generate SIGPIPE on EOF. */
pthread_t cheat_thr = nullptr;

#define PAD_BUTTON_OPTIONS	0x00000008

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
    int sceUserServiceGetUserName(const int userId, char *userName, const size_t size);
    uint64_t sceKernelGetProcessTime();
    int sceSystemServiceGetAppId(const char *title_id);
    int sceSystemServiceGetAppIdOfRunningBigApp(void);
    int scePadSetProcessPrivilege(int priv);

    int sceUserServiceGetForegroundUser(int *userId);
    int sceLncUtilLaunchApp(const char *tid, const char *argv[], LncAppParam *param);
    uint32_t _sceApplicationGetAppId(int pid, uint32_t *appId);
    uint32_t sceLncUtilKillApp(uint32_t appId);
    int sceSysmoduleLoadModuleInternal(int id);
    int sceNetCtlInit();
    int sceUserServiceInitialize(const int *);
    int sceKernelDlsym(uint32_t lib, const char *name, void **fun);
    int scePadClose(int handle);
    int sceSystemStateMgrEnterStandby(void);
    int sceKernelMprotect(void *addr, size_t len, int prot);
    ssize_t _read(int, void *, size_t);
    int sceKernelGetProcessName(int pid, char *name);
    int sceKernelGetAppInfo(int pid, app_info_t *info);
    void free(void *);


    // PayloadAPI definitions
    #include <ps5/payload.h>
    
    int sceNotificationSend(int userId, bool isLogged, const char* payload);

}

// Global variables
uint64_t p_syscall = 0;
char _end[1] = {};
int fd = -1;
static constexpr auto DEFAULT_PRIORITY = 256;
uintptr_t kernel_base = 0;

// Function declarations
int launch_app(const char *title_id);
void sig_handler(int signo);
int elfldr_raise_privileges(pid_t pid);
extern void makenewapp();
// fifo_and_dumper_thread / get_ip_address / ipc_loop / is_handler_enabled: daemon_ops.hpp

namespace {

using WorkerEntry = void *(*)(void *);

/** Starts an optional worker and reports creation or detach failures.
 * @param name Human-readable worker name included in diagnostics.
 * @param entry Worker routine to start.
 */
void start_optional_worker(const char *name, WorkerEntry entry) {
  pthread_t thread{};
  const int create_error = pthread_create(&thread, nullptr, entry, nullptr);
  if (create_error != 0) {
    LOG_WARN("[daemon] %s worker unavailable: pthread_create rc=%d", name,
             create_error);
    return;
  }

  const int detach_error = pthread_detach(thread);
  if (detach_error != 0)
    LOG_WARN("[daemon] %s worker pthread_detach failed: rc=%d", name,
             detach_error);
}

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

/** Starts daemon workers and requires the IPC worker to be created.
 * @param app_jailbreak_thr Receives the application-jailbreak worker handle.
 * @param msg_thr Receives the required IPC worker handle.
 * @return true when required IPC startup succeeds; false otherwise.
 */
bool start_worker_threads(pthread_t *app_jailbreak_thr, pthread_t *msg_thr) {
  if (app_jailbreak_runtime_start(app_jailbreak_thr)) {
    pthread_t lifecycle_thr = nullptr;
    const int lifecycle_error = pthread_create(
        &lifecycle_thr, nullptr, app_lifecycle_listener_thread, nullptr);
    if (lifecycle_error == 0) {
      const int detach_error = pthread_detach(lifecycle_thr);
      if (detach_error != 0)
        LOG_WARN("[lifecycle] SceSysCore listener detach failed: rc=%d",
                 detach_error);
    } else {
      LOG_WARN("[lifecycle] SceSysCore listener unavailable: "
               "pthread_create rc=%d",
               lifecycle_error);
      onion::daemon::app_lifecycle::stop();
    }
  } else {
    LOG_WARN("[lifecycle] Big App listener disabled: AppJailbreak runtime is "
              "not ready");
  }

  const int ipc_error = pthread_create(msg_thr, nullptr, ipc_loop, nullptr);
  if (ipc_error != 0) {
    LOG_ERROR("[daemon] required IPC worker creation failed: rc=%d", ipc_error);
    return false;
  }
  if (!onion::daemon::plugin_ipc::start())
    LOG_WARN("[daemon] plugin IPC server failed to start");

  start_optional_worker("control TCP", control_tcp_loop);
  start_optional_worker("runtime supervisor", runtime_supervisor_thread);
  start_optional_worker("fan maintenance", fan_maintenance_thread);
  start_optional_worker("FPS sampler", fps_sampler_thread);
  start_optional_worker("vsync FPS sampler", vsync_fps_sampler_thread);
  start_optional_worker("system language poll", system_language_poll_thread);
  start_optional_worker("resume recovery", resume_recovery_thread);
  return true;
}

/** Keeps ipc_loop alive by rejoining and restarting it after exit.
 * @param msg_thr Receives the current IPC worker handle.
 */
[[noreturn]] void ipc_supervisor_loop(pthread_t* msg_thr) {
  while (true) {
    const int join_error = pthread_join(*msg_thr, nullptr);
    if (g_stack_shutting_down.load(std::memory_order_acquire)) {
      sleep(1);
      continue;
    }
    if (join_error != 0) {
      LOG_ERROR("[daemon] IPC worker join failed: rc=%d; retrying", join_error);
      sleep(1);
      continue;
    }

    int create_error = 0;
    do {
      create_error = pthread_create(msg_thr, nullptr, ipc_loop, nullptr);
      if (create_error != 0) {
        LOG_ERROR("[daemon] IPC worker restart failed: rc=%d; retrying",
                  create_error);
        sleep(1);
      }
    } while (create_error != 0);
  }
}

} // namespace

int launch_app(const char *titleId) {
    int id = 0;

    uint32_t res = sceUserServiceGetForegroundUser(&id);
    if (res != 0) {
        LOG_ERROR("sceUserServiceGetForegroundUser failed: 0x%x", res);
        return res;
    }
    LOG_DEBUG("[LA] user id %u", id);

    // the thread will clean this up
    Flag flag = Flag_None;
    LncAppParam param{sizeof(LncAppParam), id, 0, 0, flag};

    LOG_DEBUG("calling sceLncUtilLaunchApp");
    int err = sceLncUtilLaunchApp(titleId, nullptr, &param);
    LOG_DEBUG("sceLncUtilLaunchApp returned 0x%x", (uint32_t)err);
    if (err >= 0) {
        return err;
    }
    
    switch ((uint32_t)err) {
    case SCE_LNC_UTIL_ERROR_ALREADY_RUNNING:
        LOG_WARN("app %s is already running", titleId);
        break;
    case SCE_LNC_ERROR_APP_NOT_FOUND:
        LOG_ERROR("app %s not found", titleId);
        onion_notify(true, "notify.app.not_found", titleId);
        break;
    default:
        LOG_ERROR("[LA] unknown error 0x%x", (uint32_t)err);
        // onion_notify(true, "unknown error 0x%llx", (uint32_t)err);
        break;
    }
    return err;
}

void sig_handler(int signo) {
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

bool is_800 = false;

/** Initializes the daemon, starts its workers, and publishes readiness. */
int main() {
  /* Raw elfldr uploads default to "payload.elf"; publish our stable name. */
  (void)syscall(SYS_thr_set_name, -1, "onion_daemon.elf");

  onion_log_configure("OnionHEN", "/data/OnionHEN/OnionHEN.log");
  onion_log_configure_crash("/data/OnionHEN/OnionHEN_crash.log");
  /* Real linked kernel export (not a dlsym function-pointer variable). */
  onion_notify_set_send(reinterpret_cast<onion_notify_send_fn>(
      sceKernelSendNotificationRequest));
  onion_notify_set_rich_send(reinterpret_cast<onion_notify_rich_send_fn>(
      sceNotificationSend));

  char buz[255];
  pthread_t app_jailbreak_thr = nullptr;
  pthread_t msg_thr = nullptr;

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

  payload_args_t* args = payload_get_args();
  kernel_base = args->kdata_base_addr;

  LOG_INFO("=========== starting OnionHEN (0x%X) ... ===========", fw_ver);
  (void)sceKernelMprotect(&buz[0], 100, 0x7); // probe mprotect / kstuff state
  const bool toolbox_only = (fw_ver >= 0x10000);
  is_800 = (fw_ver >= 0x800);
  onion::daemon::force_120hz::init(static_cast<uint32_t>(fw_ver),
                                   g_settings.snapshot().force_120hz);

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
  if (!start_worker_threads(&app_jailbreak_thr, &msg_thr)) {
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
  LOG_INFO("StartUp thread created!! - welcome to OnionHEN");

  onion::daemon::apply_startup_destination(boot_settings);

  ipc_supervisor_loop(&msg_thr);
  // unreachable
  return 0;
}
