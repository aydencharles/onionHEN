/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Sony debug-style authid (kernel R/W helpers). Not sufficient for PT_*. */
#define DEBUG_AUTHID 0x4800000000000006ULL
/** SceTracer-style authid — only value the kernel accepts for ptrace PT_*. */
#define PTRACE_AUTHID 0x4800000000010003ULL

/**
 * Set this process ucred authid to PTRACE_AUTHID for ptrace attach/load.
 * Returns previous authid (0 on failure). Caller restores with set_proc_authid.
 */
uintptr_t set_ucred_to_ptrace(void);
uintptr_t set_proc_authid(pid_t pid, uintptr_t new_authid);

/** Thread-safe, reference-counted process PTRACE_AUTHID guard for short PT_* windows. */
bool onion_ptrace_auth_acquire(void);
void onion_ptrace_auth_release(void);

#ifdef __cplusplus
}
#endif
