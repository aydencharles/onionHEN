/* Copyright (C) 2026 OnionHEN / LightningMods */

#include "launch_pipeline.h"

#include "bootstrap_notify.h"
#include "kstuff_probe.h"

#include <elfldr_remote.h>
#include <onion/log.h>
#include <onion/notify.h>
#include <onion/proc_query.h>
#include <onion/ready.h>
#include <onion/runtime_bins.h>

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

extern uint8_t daemon_start[];
extern const unsigned int daemon_size;
extern uint8_t util_start[];
extern const unsigned int util_size;
extern uint8_t onion_elfldr_start[];
extern const unsigned int onion_elfldr_size;
extern uint8_t shellui_start[];
extern const unsigned int shellui_size;
extern uint8_t kstuff_start[];
extern const unsigned int kstuff_size;

int sceKernelGetProcessName(int pid, char *name);

typedef struct LaunchContext {
  uint16_t loader_port;
} LaunchContext;

static void stop_owned_service(const char *ready_name,
                               const char *expected_process_name) {
  pid_t pid = -1;
  if (!onion_ready_read_pid(ready_name, &pid) || pid <= 1) {
    onion_ready_clear(ready_name);
    return;
  }

  char process_name[32] = {0};
  if (!onion_proc_is_alive(pid) ||
      sceKernelGetProcessName(pid, process_name) != 0 ||
      strcmp(process_name, expected_process_name) != 0) {
    LOG_WARN("Ignoring stale %s ownership marker pid=%d", ready_name,
             (int)pid);
    onion_ready_clear(ready_name);
    return;
  }

  LOG_INFO("Stopping owned %s pid=%d", ready_name, (int)pid);
  if (kill(pid, SIGKILL) != 0 && errno != ESRCH) {
    LOG_ERROR("Failed to stop owned %s pid=%d: %s", ready_name, (int)pid,
              strerror(errno));
  } else {
    for (int waited = 0; waited < 3000 && onion_proc_is_alive(pid);
         waited += 100) {
      usleep(100 * 1000);
    }
    if (onion_proc_is_alive(pid)) {
      LOG_WARN("Owned %s pid=%d still alive after 3s SIGKILL wait", ready_name,
               (int)pid);
    }
  }
  onion_ready_clear(ready_name);
}

static bool loader_available(uint16_t port) {
  return port == ONION_ELFLDR_PORT ? elfldr_remote_onion_available()
                                   : elfldr_remote_available_on(port);
}

static bool wait_onion_loader(int timeout_ms) {
  const int poll_ms = 200;
  for (int waited = 0; waited < timeout_ms; waited += poll_ms) {
    if (elfldr_remote_onion_available())
      return true;
    usleep((useconds_t)poll_ms * 1000);
  }
  return false;
}

static bool ensure_private_loader(void) {
  if (elfldr_remote_onion_available()) {
    LOG_WARN("embedded elfldr :9020 already available");
    return true;
  }

  LOG_DEBUG("Starting embedded elfldr on %u via external %u ...",
            ONION_ELFLDR_PORT, ELFLDR_REMOTE_PORT);
  if (!elfldr_remote_send_bytes_to(ELFLDR_REMOTE_PORT, onion_elfldr_start,
                                   onion_elfldr_size)) {
    LOG_ERROR("  embedded elfldr launch send failed");
    return false;
  }

  if (wait_onion_loader(10000)) {
    LOG_DEBUG("  embedded elfldr :9020 ready");
    return true;
  }

  LOG_DEBUG("  embedded elfldr :9020 did not become ready");
  return false;
}

static bool stage_runtime_binaries(void) {
  const onion_runtime_bin_spec_t specs[] = {
      {ONION_RUNTIME_BIN_ELFLDR, onion_elfldr_start, onion_elfldr_size},
      {ONION_RUNTIME_BIN_UTIL, util_start, util_size},
      {ONION_RUNTIME_BIN_DAEMON, daemon_start, daemon_size},
      {ONION_RUNTIME_BIN_SHELLUI, shellui_start, shellui_size},
  };
  size_t written = 0;
  if (!onion_runtime_bins_stage(specs, sizeof(specs) / sizeof(specs[0]),
                                &written)) {
    LOG_ERROR("Failed to stage runtime binaries under %s",
              ONION_RUNTIME_BIN_DIR);
    return false;
  }
  LOG_INFO("Runtime binaries staged in %s (updated %zu/%zu files)",
           ONION_RUNTIME_BIN_DIR, written, sizeof(specs) / sizeof(specs[0]));
  return true;
}

static bool launch_staged_service(LaunchContext *context, const char *bin_name,
                                  const uint8_t *fallback_elf,
                                  size_t fallback_size, const char *label,
                                  const char *wait_name, pid_t *pid_out) {
  if (pid_out)
    *pid_out = -1;

  if (context->loader_port == ONION_ELFLDR_PORT &&
      loader_available(ONION_ELFLDR_PORT)) {
    char staged_path[256] = {0};
    if (onion_runtime_bin_verify(bin_name, staged_path, sizeof(staged_path))) {
      LOG_DEBUG("%u file URI: %s (%s)", ONION_ELFLDR_PORT, staged_path, label);
      const pid_t pid =
          elfldr_remote_onion_launch_file_get_pid(staged_path, NULL);
      if (pid > 1) {
        LOG_DEBUG("  spawned %s pid=%d via :9020 file URI", label, (int)pid);
        if (pid_out)
          *pid_out = pid;
        return true;
      }
      LOG_WARN("  file URI launch via :9020 failed for %s; falling back to :9021 raw bytes",
               label);
    }
    context->loader_port = ELFLDR_REMOTE_PORT;
  } else if (context->loader_port != ELFLDR_REMOTE_PORT &&
             !loader_available(context->loader_port)) {
    context->loader_port = ELFLDR_REMOTE_PORT;
  }

  /* External :9021 may predate elfldr v0.22 (no file:// URI support): always
   * send raw ELF bytes when using :9021. */
  LOG_DEBUG("%u memory ELF: %s (%zu bytes)", context->loader_port, label,
            fallback_size);
  if (!elfldr_remote_send_bytes_to(context->loader_port, fallback_elf,
                                   fallback_size)) {
    if (context->loader_port != ELFLDR_REMOTE_PORT &&
        elfldr_remote_send_bytes_to(ELFLDR_REMOTE_PORT, fallback_elf,
                                    fallback_size)) {
      LOG_ERROR("  send via %u failed; fallback %u accepted %s",
                context->loader_port, ELFLDR_REMOTE_PORT, label);
      context->loader_port = ELFLDR_REMOTE_PORT;
    } else {
      LOG_ERROR("  send FAILED %s", label);
      return false;
    }
  }

  for (int i = 0; i < 30; ++i) {
    const pid_t pid = wait_name ? onion_find_pid_substr(wait_name) : -1;
    if (pid > 1) {
      LOG_DEBUG("  running: %s pid=%d", wait_name, (int)pid);
      if (pid_out)
        *pid_out = pid;
      return true;
    }
    sleep(1);
  }
  LOG_DEBUG("  sent %s (process name not seen yet, continuing)", label);
  return true;
}

static void prepare_service_markers(void) {
  stop_owned_service(ONION_READY_DAEMON, "onion_daemon.elf");
  stop_owned_service(ONION_READY_UTIL, "onion_util.elf");
  onion_ready_clear(ONION_READY_KSTUFF);
  onion_ready_clear(ONION_FLAG_UTIL_BOOTED);
  onion_ready_clear(ONION_FLAG_FPS_OVERLAY);
}

static bool launch_util(LaunchContext *context) {
  pid_t pid = -1;
  LOG_DEBUG("Starting util via %u ...", context->loader_port);
  if (!launch_staged_service(context, ONION_RUNTIME_BIN_UTIL, util_start,
                             util_size, "util", "onion_util.elf", &pid)) {
    bootstrap_notify("notify.elfldr.launch_util");
    return false;
  }
  const bool ready = pid > 1 ? onion_ready_wait_pid(ONION_READY_UTIL, pid, 15000, 200)
                             : onion_ready_wait(ONION_READY_UTIL, 15000, 200);
  if (!ready)
    LOG_WARN("util ready timeout -- continuing (process may still be starting)");
  return true;
}

/*
 * Kstuff is embedded in the bootstrapper. Keep an already active instance;
 * otherwise load the pinned kstuff-ng ELF through the external :9021 loader.
 */
static bool wait_kstuff_ready(int timeout_ms) {
  const int poll_ms = 250;
  for(int waited = 0; waited < timeout_ms; waited += poll_ms) {
    if(kstuff_mprotect_available()) return true;
    usleep((useconds_t)poll_ms * 1000);
  }
  return kstuff_mprotect_available();
}

static bool ensure_kstuff_loaded(void) {
  static const uint8_t elf_magic[4] = {0x7f, 'E', 'L', 'F'};
  if(kstuff_mprotect_available()) {
    LOG_INFO("kstuff capability is already active; keeping existing instance");
    return true;
  }
  if(kstuff_size < sizeof(elf_magic) ||
     memcmp(kstuff_start, elf_magic, sizeof(elf_magic)) != 0) {
    LOG_ERROR("embedded kstuff payload is missing or is not a valid ELF");
    return false;
  }
  LOG_INFO("loading embedded kstuff-ng (%u bytes) via :%u",
           kstuff_size, ELFLDR_REMOTE_PORT);
  if(!elfldr_remote_send_bytes_to(ELFLDR_REMOTE_PORT, kstuff_start, kstuff_size)) {
    LOG_ERROR("failed to send embedded kstuff to external elfldr :%u",
              ELFLDR_REMOTE_PORT);
    return false;
  }
  if(!wait_kstuff_ready(30000)) {
    LOG_ERROR("embedded kstuff was sent, but mprotect capability did not become active");
    return false;
  }
  LOG_INFO("embedded kstuff-ng is active");
  return true;
}

static void note_kstuff_ready(void) {
  LOG_INFO("kstuff capability is active");
  onion_ready_signal(ONION_READY_KSTUFF);
}

static bool launch_daemon(LaunchContext *context) {
  pid_t pid = -1;
  LOG_DEBUG("Starting daemon via %u (toolbox inject) ...",
            context->loader_port);
  if (!launch_staged_service(context, ONION_RUNTIME_BIN_DAEMON, daemon_start,
                             daemon_size, "daemon", "onion_daemon.elf", &pid)) {
    bootstrap_notify("notify.elfldr.launch_daemon");
    return false;
  }
  const bool ready = pid > 1 ? onion_ready_wait_pid(ONION_READY_DAEMON, pid, 20000, 200)
                             : onion_ready_wait(ONION_READY_DAEMON, 20000, 200);
  if (!ready)
    LOG_WARN("daemon ready timeout -- continuing");
  return true;
}

int bootstrap_launch_services(void) {
  /* The external first-hop loader is required for embedded Kstuff and the
   * bootstrapper to start the private :9020 runtime loader. */
  if (!elfldr_remote_available()) {
    LOG_DEBUG("FATAL: no elfldr on 127.0.0.1:9021");
    bootstrap_notify("notify.elfldr.need_9021");
    return -2;
  }
  if(!ensure_kstuff_loaded()) {
    LOG_ERROR("Kstuff initialization failed; refusing to start OnionHEN services");
    onion_notify_debug(/*show_watermark=*/0, "notify.kstuff.load_failed");
    return -2;
  }

  prepare_service_markers();
  if (!stage_runtime_binaries()) {
    bootstrap_notify("notify.elfldr.launch_daemon");
    return -2;
  }

  LaunchContext context = {
      .loader_port = ensure_private_loader() ? ONION_ELFLDR_PORT
                                             : ELFLDR_REMOTE_PORT,
  };
  LOG_DEBUG("payload loader port: %u", context.loader_port);
  LOG_DEBUG("launching staged ELFs (serialized)");
  sleep(3);

  if (!launch_util(&context))
    return -2;
  note_kstuff_ready();
  return launch_daemon(&context) ? 0 : -2;
}
