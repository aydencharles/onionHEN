/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Resolve loaded module handle for `pid` via SDK runtime dynlib lookup (0 on failure). */
int get_module_handle(pid_t pid, const char *module_name);

#ifdef __cplusplus
}
#endif
