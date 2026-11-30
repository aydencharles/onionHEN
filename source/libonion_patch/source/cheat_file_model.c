#include "cheats/cheat_engine.h"

#include <stdlib.h>
#include <string.h>

static size_t utf8_sequence_length(const unsigned char *s, size_t remaining) {
  const unsigned char c = s[0];
  size_t length;

  if (c <= 0x7f) {
    return 1;
  }
  if (c >= 0xc2 && c <= 0xdf) {
    length = 2;
  } else if (c >= 0xe0 && c <= 0xef) {
    length = 3;
  } else if (c >= 0xf0 && c <= 0xf4) {
    length = 4;
  } else {
    return 0;
  }
  if (remaining < length) {
    return 0;
  }
  for (size_t i = 1; i < length; ++i) {
    if ((s[i] & 0xc0) != 0x80) {
      return 0;
    }
  }
  if ((length == 3 && ((c == 0xe0 && s[1] < 0xa0) ||
                       (c == 0xed && s[1] >= 0xa0))) ||
      (length == 4 && ((c == 0xf0 && s[1] < 0x90) ||
                       (c == 0xf4 && s[1] > 0x8f)))) {
    return 0;
  }
  return length;
}

size_t onion_cheat_copy_utf8(char *out, size_t out_size, const char *value) {
  const unsigned char *src = (const unsigned char *)(value ? value : "");
  const size_t source_len = strlen((const char *)src);
  size_t copied = 0;

  if (out == NULL || out_size == 0) {
    return 0;
  }
  while (copied < source_len && copied + 1 < out_size) {
    const size_t length =
        utf8_sequence_length(src + copied, source_len - copied);
    if (length == 0 || copied + length >= out_size) {
      break;
    }
    copied += length;
  }
  if (out != value) {
    memcpy(out, src, copied);
  }
  out[copied] = '\0';
  return copied;
}

void onion_cheat_secure_zero(void *ptr, size_t len) {
  volatile unsigned char *p = (volatile unsigned char *)ptr;
  if (p == NULL) {
    return;
  }
  while (len-- > 0) {
    *p++ = 0;
  }
}

void onion_cheat_file_clear(onion_cheat_file_t *f) {
  if (f == NULL) return;
  for (size_t i = 0; i < f->cheat_count; i++) {
    if (f->cheats[i].patches != NULL) {
      onion_cheat_secure_zero(f->cheats[i].patches,
                              f->cheats[i].patch_capacity *
                                  sizeof(onion_patch_t));
    }
    free(f->cheats[i].patches);
  }
  if (f->cheats != NULL) {
    onion_cheat_secure_zero(f->cheats,
                            f->cheat_capacity * sizeof(onion_cheat_entry_t));
  }
  free(f->cheats);
  memset(f, 0, sizeof(*f));
  f->master_code_id = -1;
}

int onion_cheat_file_add_author(onion_cheat_file_t *f, const char *author) {
  if (f == NULL || author == NULL || author[0] == '\0') {
    return -1;
  }
  for (size_t i = 0; i < f->author_count; ++i) {
    if (strcmp(f->authors[i], author) == 0) {
      return 0;
    }
  }
  if (f->author_count >= ONION_MAX_AUTHORS) {
    return -1;
  }
  onion_cheat_copy_utf8(f->authors[f->author_count], ONION_AUTHOR_NAME_LEN,
                        author);
  ++f->author_count;
  return 0;
}

int onion_cheat_file_ensure_cheat(onion_cheat_file_t *f) {
  if (f == NULL) return -1;
  if (f->cheat_count < f->cheat_capacity) return 0;
  size_t new_cap = f->cheat_capacity == 0 ? 4 : f->cheat_capacity * 2;
  onion_cheat_entry_t *new_arr =
      (onion_cheat_entry_t *)realloc(f->cheats, new_cap * sizeof(onion_cheat_entry_t));
  if (new_arr == NULL) return -1;
  memset(&new_arr[f->cheat_capacity], 0,
         (new_cap - f->cheat_capacity) * sizeof(onion_cheat_entry_t));
  f->cheats = new_arr;
  f->cheat_capacity = new_cap;
  return 0;
}

int onion_cheat_entry_ensure_patch(onion_cheat_entry_t *e) {
  if (e == NULL) return -1;
  if (e->patch_count < e->patch_capacity) return 0;
  size_t new_cap = e->patch_capacity == 0 ? 4 : e->patch_capacity * 2;
  onion_patch_t *new_arr =
      (onion_patch_t *)realloc(e->patches, new_cap * sizeof(onion_patch_t));
  if (new_arr == NULL) return -1;
  memset(&new_arr[e->patch_capacity], 0,
         (new_cap - e->patch_capacity) * sizeof(onion_patch_t));
  e->patches = new_arr;
  e->patch_capacity = new_cap;
  return 0;
}
