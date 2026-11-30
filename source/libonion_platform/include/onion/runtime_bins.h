/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Staged runtime ELF store (/data/OnionHEN/bin) + boot-authoritative manifest
 * (/system_tmp/onionhen/runtime_bins.manifest).
 *
 * Bootstrapper embeds each runtime ELF once, stages unchanged-skipping copies
 * to /data/OnionHEN/bin, and publishes their SHA-1 + byte size manifest under
 * /system_tmp. Daemon then launches util via private :9020 `file:` URI and
 * loads shellui/onion_elfldr on demand without keeping 14.5 MB of duplicate
 * .incbin blobs wired in RAM.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ONION_RUNTIME_BIN_DIR
#if defined(ONION_HOST_TEST) && defined(ONION_DATA_ROOT)
#define ONION_RUNTIME_BIN_DIR ONION_DATA_ROOT "/bin"
#else
#define ONION_RUNTIME_BIN_DIR "/data/OnionHEN/bin"
#endif
#endif

#define ONION_RUNTIME_BIN_ELFLDR "onion_elfldr.elf"
#define ONION_RUNTIME_BIN_UTIL "util.elf"
#define ONION_RUNTIME_BIN_DAEMON "daemon.elf"
#define ONION_RUNTIME_BIN_SHELLUI "shellui.elf"

typedef struct onion_runtime_bin_spec {
  const char *name;
  const uint8_t *data;
  size_t size;
} onion_runtime_bin_spec_t;

/**
 * Stage embedded ELF binaries into `bin_dir` (skipping writes when size + SHA-1
 * already match on disk) and publish an atomic manifest at `manifest_path`.
 */
bool onion_runtime_bins_stage_ex(const char *bin_dir, const char *manifest_path,
                                 const onion_runtime_bin_spec_t *specs,
                                 size_t count, size_t *written_count_out);

bool onion_runtime_bins_stage(const onion_runtime_bin_spec_t *specs,
                              size_t count, size_t *written_count_out);

/**
 * Verify that `<bin_dir>/<name>` matches the size, ELF magic, and SHA-1 digest
 * recorded in `manifest_path`, writing its absolute path to `resolved_path_out`.
 */
bool onion_runtime_bin_verify_ex(const char *bin_dir, const char *manifest_path,
                                 const char *name, char *resolved_path_out,
                                 size_t resolved_path_size);

bool onion_runtime_bin_verify(const char *name, char *resolved_path_out,
                              size_t resolved_path_size);

/**
 * Load `<bin_dir>/<name>` into a newly malloc'd buffer after verifying its size,
 * ELF magic, and SHA-1 digest against `manifest_path`. Caller owns `*buf_out`.
 */
bool onion_runtime_bin_load_ex(const char *bin_dir, const char *manifest_path,
                               const char *name, uint8_t **buf_out,
                               size_t *size_out);

bool onion_runtime_bin_load(const char *name, uint8_t **buf_out,
                            size_t *size_out);

#ifdef __cplusplus
}
#endif
