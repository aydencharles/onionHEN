/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Shared POD types describing a target game process and its loaded modules.
 * Used across libonion_patch, daemon's TargetProcessCoordinator, and util's
 * userland cheat/patch compilers without pulling kernel or NineS headers.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int pid;
  int appid;
  char title_id[16];
  char version[32];
  char platform[16]; /* "ps4" / "ps5" / "unknown" */
  char process_name[64];
} game_context_t;

#define UTIL_MODULE_INFO_NAME_LENGTH 128
#define UTIL_MODULE_INFO_SANDBOXED_PATH_LENGTH 1024
#define UTIL_MODULE_INFO_MAX_SECTIONS 4
#define UTIL_FINGERPRINT_LENGTH 20

typedef struct {
  uint64_t vaddr;
  uint64_t size;
  uint32_t prot;
} util_module_section_t;

/* Layout matches Orbis SYS_dl_get_info_2. */
typedef struct {
  char filename[UTIL_MODULE_INFO_NAME_LENGTH];
  uint64_t handle;
  uint8_t unknown0[32];
  uint64_t init;
  uint64_t fini;
  uint64_t eh_frame_hdr;
  uint64_t eh_frame_hdr_sz;
  uint64_t eh_frame;
  uint64_t eh_frame_sz;
  util_module_section_t sections[UTIL_MODULE_INFO_MAX_SECTIONS];
  uint8_t unknown7[1176];
  uint8_t fingerprint[UTIL_FINGERPRINT_LENGTH];
  uint32_t unknown8;
  char libname[UTIL_MODULE_INFO_NAME_LENGTH];
  uint32_t unknown9;
  char sandboxed_path[UTIL_MODULE_INFO_SANDBOXED_PATH_LENGTH];
  uint64_t sdk_version;
} util_module_info_t;

#ifdef __cplusplus
}
#endif
