#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Base64-encode @p len bytes from @p src into caller buffer @p out (NUL-terminated).
 * Requires @p out_cap >= ((len + 2) / 3) * 4 + 1.
 */
bool onion_base64_encode(const void *src, size_t len, char *out,
                         size_t out_cap);

#ifdef __cplusplus
}
#endif
