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

#include "ipc.hpp"
#include "cheats/cheat_service.hpp"
#include "util_language.h"
#include "util_toolbox.h"
#include <onion/settings.hpp>
#include <onion/log_settings.hpp>
#include <onion/platform.h>
#include <onion/proc_query.h>
#include <onion/ready.h>
#include <cstdint>
#include <csignal>
#include <cstring>
#include <sys/types.h>
#include <sys/event.h>
#include <sys/_pthreadtypes.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char     title_id[10];
    char     unknown2[0x3c];
} app_info_t;

extern "C" {
  #include "faulthandler.h"
  #include "common_utils.h"

  int sceKernelGetAppInfo(pid_t pid, app_info_t * info);
  int sceKernelGetProcessName(int pid, char * out);
  int _sceApplicationGetAppId(int pid, uint32_t * appId);
}

onion::SettingsStore g_settings;
void poll_network_ip_change(void);
bool shellui_patch(void);

void* __stack_chk_guard = (void*)0xdeadbeef;

namespace {
volatile sig_atomic_t g_ipc_rebind_requested = 0;

void sigusr1_rebind_handler(int signo) {
    (void)signo;
    g_ipc_rebind_requested = 1;
}

void install_ipc_rebind_signal(void) {
    struct sigaction action {};
    action.sa_handler = sigusr1_rebind_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    (void)sigaction(SIGUSR1, &action, nullptr);
}
} // namespace

static void cleanup(void) {
    /* Clear readiness marker and emit lock-free toast so runtime_supervisor
     * immediately restarts util without deadlocking on logger/static locks. */
    onion_ready_clear(ONION_READY_UTIL);
    onion_notify_emergency(1, "notify.util.crash_recovering");
    _exit(1);
}

void __stack_chk_fail(void) {
    onion_log_emergency("Stack smashing detected.");
    onion_ready_clear(ONION_READY_UTIL);
    _exit(134);
}

namespace {
std::atomic<uint64_t> g_util_applied_settings_gen{0};
} // namespace

bool load_settings() {
    onion::Settings s{};
    uint64_t shm_gen = 0;
    if (onion::settings_shm_read(&s, &shm_gen)) {
        g_util_applied_settings_gen.store(shm_gen, std::memory_order_release);
        LOG_INFO("Loaded live settings snapshot (gen=%llu)",
                 static_cast<unsigned long long>(shm_gen));
    } else if (!onion::settings_load(&s)) {
        LOG_ERROR("config.ini missing; using defaults (path=%s)",
                     onion::kConfigPathPrimary);
    } else {
        LOG_INFO("Loaded settings from %s", onion::settings_last_loaded_path());
    }

    const onion_log_level effective = onion::apply_log_settings(s);
    if (effective != static_cast<onion_log_level>(s.log_level)) {
        LOG_WARN("log level '%s' unavailable in this build; using '%s'",
                     onion_log_level_name(static_cast<onion_log_level>(s.log_level)),
                     onion_log_level_name(effective));
    }

    g_settings.store(s);
    (void)util_refresh_system_language();
    util_apply_ui_language(s.ui_lang);

    /* Missing file is not an error — defaults were applied. */
    return true;
}

void sync_settings_from_shm() {
    onion::Settings s{};
    uint64_t shm_gen = 0;
    if (!onion::settings_shm_read(&s, &shm_gen))
        return;
    if (shm_gen == g_util_applied_settings_gen.load(std::memory_order_acquire))
        return;
    (void)load_settings();
}

/** Initializes the utility service and publishes readiness after IPC startup. */
int main(void) {
    /* Raw elfldr uploads default to "payload.elf"; publish our stable name. */
    (void)syscall(SYS_thr_set_name, -1, "onion_util.elf");
    (void)signal(SIGPIPE, SIG_IGN);

    sceNetCtlInit();
    sceUserServiceInitialize(NULL);
    onion_log_configure(
        "OnionHEN utils", "/data/OnionHEN/OnionHEN_util_daemon.log");
    /* The faulthandler path writes here; without it a util crash would only
     * reach klog and the util log, never the file users are asked to attach. */
    onion_log_configure_crash("/data/OnionHEN/OnionHEN_crash.log");
    /* Real linked kernel export (not a dlsym function-pointer variable). */
    onion_notify_set_send(reinterpret_cast<onion_notify_send_fn>(
        sceKernelSendNotificationRequest));
    LOG_INFO("util daemon entered");

    const int instance_lock_fd = onion_instance_lock_acquire(ONION_READY_UTIL);
    if (instance_lock_fd < 0) {
        LOG_WARN("util instance lock already held; exiting duplicate pid=%d",
                 (int)getpid());
        return 0;
    }
    install_ipc_rebind_signal();

    LOG_DEBUG("Registering signal handler...");
    fault_handler_init(cleanup);
    LOG_DEBUG("   Success!");

    /* util runs purely unprivileged without PTRACE_AUTHID, so SystemService
     * language queries remain available for its entire lifetime. */
    (void)util_refresh_system_language();

    unlink("/data/OnionHEN/OnionHEN_util_crash.log");

    LOG_INFO("=========== starting OnionHEN Utilities... ===========");

    load_settings();
    poll_network_ip_change();

    if (!start_util_ipc_server()) {
        LOG_ERROR("failed to start utility IPC server");
        onion_ready_clear(ONION_READY_UTIL);
        return 1;
    }
    for (int attempt = 0; attempt < 40 && !util_ipc_is_listening(); ++attempt) {
        usleep(50 * 1000);
    }
    /* Publish readiness only after the Unix IPC listener is bound (or retry loop active). */
    if (!onion_ready_signal_pid(ONION_READY_UTIL, getpid())) {
        LOG_ERROR("failed to publish utility readiness pid=%d", (int)getpid());
        onion_ready_clear(ONION_READY_UTIL);
        return 1;
    }

    if (onion_ready_is_set(ONION_FLAG_UTIL_BOOTED)) {
        /* onion_util.elf restarted mid-session (crash recover / re-launch) — not rest. */
        LOG_WARN("util already booted once — toolbox reinject (not rest)");
        toolbox_reinject();
    }
    /* Mark that util completed cold start (typed flag; replaces util_first_boot file). */
    onion_ready_signal(ONION_FLAG_UTIL_BOOTED);

    LOG_INFO("Initializing cheat engine...");
    onion::cheats::CheatService::instance().ensure_dir();

    const int kq = kqueue();
    if (kq >= 0) {
        constexpr uintptr_t kIpTimerIdent = 1u;
        constexpr uintptr_t kLangTimerIdent = 2u;
        struct kevent changes[3]{};
        EV_SET(&changes[0], SIGUSR1, EVFILT_SIGNAL, EV_ADD | EV_ENABLE, 0, 0,
               nullptr);
        EV_SET(&changes[1], kIpTimerIdent, EVFILT_TIMER, EV_ADD | EV_ENABLE, 0,
               2000, nullptr);
        EV_SET(&changes[2], kLangTimerIdent, EVFILT_TIMER, EV_ADD | EV_ENABLE,
               0, 5000, nullptr);
        (void)kevent(kq, changes, 3, nullptr, 0, nullptr);

        struct kevent events[8]{};
        for (;;) {
            if (g_ipc_rebind_requested != 0) {
                g_ipc_rebind_requested = 0;
                LOG_INFO("rest: rebinding utility IPC listener on SIGUSR1");
                restart_util_ipc_server();
            }
            const int n = kevent(kq, nullptr, 0, events, 8, nullptr);
            if (n < 0) {
                continue;
            }
            for (int i = 0; i < n; ++i) {
                if (events[i].filter == EVFILT_SIGNAL &&
                    events[i].ident == SIGUSR1) {
                    g_ipc_rebind_requested = 0;
                    LOG_INFO("rest: rebinding utility IPC listener on SIGUSR1");
                    restart_util_ipc_server();
                } else if (events[i].filter == EVFILT_TIMER &&
                           events[i].ident == kIpTimerIdent) {
                    poll_network_ip_change();
                } else if (events[i].filter == EVFILT_TIMER &&
                           events[i].ident == kLangTimerIdent) {
                    const int ui_lang = g_settings.snapshot().ui_lang;
                    if (ui_lang == 0 && util_refresh_system_language()) {
                        util_apply_ui_language(0);
                    }
                }
            }
        }
    }

    return 0;
}
