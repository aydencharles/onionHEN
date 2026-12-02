#include <onion/base64.h>

#include <stdint.h>

bool onion_base64_encode(const void *src, size_t len, char *out,
                         size_t out_cap) {
  static const char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

  if (!out || out_cap == 0 || (len > 0 && !src))
    return false;

  if (len > (SIZE_MAX - 2) / 4)
    return false;

  const size_t needed = ((len + 2) / 3) * 4 + 1;
  if (out_cap < needed)
    return false;

  const uint8_t *bytes = (const uint8_t *)src;
  size_t pos = 0;
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t a = bytes[i];
    const uint32_t b = (i + 1 < len) ? bytes[i + 1] : 0;
    const uint32_t c = (i + 2 < len) ? bytes[i + 2] : 0;
    const uint32_t triple = (a << 16) | (b << 8) | c;

    out[pos++] = kTable[(triple >> 18) & 0x3F];
    out[pos++] = kTable[(triple >> 12) & 0x3F];
    out[pos++] = (i + 1 < len) ? kTable[(triple >> 6) & 0x3F] : '=';
    out[pos++] = (i + 2 < len) ? kTable[triple & 0x3F] : '=';
  }
  out[pos] = '\0';
  return true;
}
