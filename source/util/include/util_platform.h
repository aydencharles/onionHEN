#pragma once

/*
 * Shared util-platform helpers used by cheats and other daemons.
 * Prefer these over duplicating sysctl/dynlib/file logic per feature.
 */

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <onion/target_module_info.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- firmware (Prospero SW version; not kern.sdk_version) --------------- */

/**
 * Firmware major from sceKernelGetProsperoSystemSwVersion (value >> 16).
 */
uint32_t util_system_fw_major(void);

/* ---- file I/O ----------------------------------------------------------- */

/** Read entire file into malloc'd buffer (+NUL). Caller frees *buf_out. */
int util_file_read_alloc(const char *path, char **buf_out, size_t *size_out,
                         size_t max_size);

/* ---- game / process context for cheats --------------------------------- */

void util_game_platform_from_title_id(const char *title_id, char *out,
                                      size_t out_size);

/**
 * Resolve installed app version for title_id (param.json / param.sfo).
 * Same discovery paths as BREW_UTIL_GET_GAME_VER.
 */
int util_resolve_game_version(const char *title_id, char *out, size_t out_size);

/**
 * Fill context for the current BigApp (pid/appid/title/process).
 * version is resolved when possible; otherwise "unknown".
 */
int util_get_running_bigapp(game_context_t *out);

#ifdef __cplusplus
}
#endif
