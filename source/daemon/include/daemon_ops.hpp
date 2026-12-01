/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Daemon domain ops — settings, FS, inject. msg.cpp only owns ipc_loop.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <msg.hpp>
#include <onion/ipc_server.hpp>
#include <onion/settings.hpp>
#include <onion/target_coordinator.hpp>
#include <vector>

// clientArgs alias
using clientArgs = onion::IpcClientArgs;

/** IPC accept/handle loops & crash-handler gate — atomic across threads. */
extern std::atomic_bool is_handler_enabled;

/**
 * Full stack teardown in progress (BREW_SHUTDOWN_STACK / TCP SHUTDOWN).
 * Runtime supervisor must not relaunch :9020 or util once this is true.
 * One-way: set true, never cleared (process exits).
 */
extern std::atomic_bool g_stack_shutting_down;

/**
 * Refresh g_settings from /data/OnionHEN/config.ini when file stamp changed
 * and publish the live seqlock snapshot under /system_tmp/onionhen.
 */
bool load_settings(bool force = false);

/**
 * Transactionally merge external disk edits + incremental key-value changes,
 * atomically persist /data/OnionHEN/config.ini, publish SHM, and apply effects.
 */
bool update_settings_kv(const std::vector<onion::SettingsKeyValue> &changes);

/** Persist validated fan control state atomically and publish SHM. */
bool commit_fan_settings(bool enabled, int speed);

void reply(int sender_socket, bool error, std::string out_var = {});
/** Record last IPC reply error for BREW_LAST_RET (0 = success, -1 = error). */
void daemon_record_ipc_error(bool error);
/** Last reply error for BREW_LAST_RET (0 = success, -1 = error). */
int daemon_last_ipc_error();
bool remount(const char *dev, const char *path, int mnt_flag);
int change_permissions_recursive(const char *path);
bool test_sb_file(const char *filename);
int get_shellui_pid();
int get_game_pid();
void force_kill_proc(int pid);
bool set_fan_threshold(int temp);
/** Write the stock 77 C threshold used when manual control is turned off. */
bool restore_automatic_fan();
/** Periodic /dev/icc_fan rewrite while manual threshold is enabled. */
void *fan_maintenance_thread(void *args) noexcept;
/** Render/skip-hook FPS sampler: DMAP counters, publishes the FPS sample. */
void *fps_sampler_thread(void *args) noexcept;
/** V-sync FPS sampler: feeds the FPS sampler when render counters are invalid. */
void *vsync_fps_sampler_thread(void *args) noexcept;

/* Target kernel adapters backing TargetCredManager. */
bool target_kernel_is_alive(pid_t pid) noexcept;
bool target_kernel_read_ucred(pid_t pid,
                              onion::target::TargetCredSnapshot &out) noexcept;
bool target_kernel_write_ucred(
    pid_t pid, const onion::target::TargetCredSnapshot &in) noexcept;
bool target_kernel_apply_elevated(pid_t pid, bool clear_ngroups) noexcept;
bool target_kernel_escape_root(pid_t pid) noexcept;
bool app_jailbreak_expects_target(std::string_view title_id) noexcept;

/**
 * Tear down OnionHEN userland (does not return). Caller should reply to IPC first.
 *
 * Sets g_stack_shutting_down, then: stop util → restart SceShellUI → exit.
 * The private loader is left available as the runtime recovery endpoint.
 * Does NOT kill kstuff — hard-unloading kernel patches panics the console.
 */
[[noreturn]] void cmd_shutdown_onion_stack(void);

bool cmd_enable_toolbox();
/** Schedule injection for an identified SceShellUI EXEC without blocking kevent. */
void toolbox_on_new_shellui(pid_t pid);
/** Reconcile the current ShellUI after the WORKING power-state transition. */
void toolbox_on_resume();
/** Poll power-state transition + deferred NOTE_EXEC flag for resume recovery. */
bool toolbox_poll_resume_recovery(bool is_sleeping, bool is_working) noexcept;

void *ipc_loop(void *args);
/** LAN TCP :9048 — PC can trigger BREW_SHUTDOWN_STACK without Unix socket. */
void *control_tcp_loop(void *args);
/** Re-bind the TCP :9048 listener after resume or accept failure. */
void control_tcp_restart();
/** True while the :9048 accept loop holds a live listen fd. */
bool control_tcp_is_listening();
/** Re-bind the crit Unix IPC listener after resume or accept failure. */
void restart_crit_ipc_server();
/** Permanently stop and unlink the crit Unix IPC listener during teardown. */
void stop_crit_ipc_server();
/** True while the crit Unix IPC accept loop holds a live listen fd. */
bool crit_ipc_is_listening();
void handle_ipc(clientArgs *client, std::string &input_str, DaemonCommands command);

/* ---- shared helpers (daemon_utils.cpp) ---- */
/* Console IP: onion_net_get_ip_address() from <onion/net.h>. */
bool get_running_app_tid(std::string &title_id, int &big_app_id);
bool open_utility_elf(const char *path, uint8_t **buffer);

/* ---- background threads ---- */
/** Update the app-jailbreak gate and wake its runtime to rebuild. */
void app_jailbreak_set_enabled(bool enabled);
/**
 * Run Big App lifecycle work on the SceSysCore kqueue owner thread.
 * These calls synchronously wait for the listener to acknowledge the work.
 */
bool app_jailbreak_on_big_app_started(pid_t pid, uint32_t app_id,
                                      const char *title_id);
bool app_jailbreak_on_big_app_exited(pid_t pid, uint32_t app_id,
                                     const char *title_id);
/** Start the AppJailbreak runtime and wait until its control watch is ready. */
bool app_jailbreak_runtime_start(pthread_t *thread);
/** Dedicated SceSysCore listener; publishes Big App lifecycle events only. */
void *app_lifecycle_listener_thread(void *args) noexcept;
/** AppJailbreak runtime; owns PID and sandbox vnode monitoring. */
void *fifo_and_dumper_thread(void *args) noexcept; // daemon_jailbreak.cpp
/** Wake the lifecycle listener so it can stop before daemon teardown. */
void app_lifecycle_listener_stop();
void *runtime_supervisor_thread(void *args) noexcept;
/** PID owned by the current util readiness marker, or -1. */
pid_t runtime_owned_util_pid();
/** PID owned by the private-loader state marker, or -1. */
pid_t runtime_owned_private_loader_pid();
void *resume_recovery_thread(void *args) noexcept;
