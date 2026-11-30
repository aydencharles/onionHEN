/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Detect whether the kstuff capability is already active.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * True when userland mprotect accepts RWX. The user loads kstuff before
 * OnionHEN; this is how startup tells that load is already in place.
 */
bool kstuff_mprotect_available(void);

#ifdef __cplusplus
}
#endif
