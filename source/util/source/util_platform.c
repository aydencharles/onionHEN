#include <onion/fs.h>
#include <onion/log.h>
#include "util_platform.h"

#include "cJSON.hpp"

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---- file --------------------------------------------------------------- */

int util_file_read_alloc(const char *path, char **buf_out, size_t *size_out,
                         size_t max_size) {
  size_t size = 0;
  char *buf = NULL;

  if (path == NULL || buf_out == NULL) {
    return -1;
  }
  *buf_out = NULL;
  if (size_out != NULL) {
    *size_out = 0;
  }

  /* This helper's cap convention predates onion/fs.h: 0 means "1 MiB default"
   * and (size_t)-1 means unlimited, whereas read_file_alloc() uses 0 for
   * unlimited. Translate at the boundary so callers keep their meaning. */
  if (max_size == 0) {
    max_size = 1024u * 1024u;
  } else if (max_size == (size_t)-1) {
    max_size = 0;
  }

  if (!read_file_alloc_str(path, max_size, &buf, &size)) {
    return -1;
  }

  *buf_out = buf;
  if (size_out != NULL) {
    *size_out = size;
  }
  return 0;
}

/* ---- game meta ---------------------------------------------------------- */

void util_game_platform_from_title_id(const char *title_id, char *out,
                                      size_t out_size) {
  if (out == NULL || out_size == 0) {
    return;
  }
  out[0] = '\0';
  if (title_id == NULL) {
    return;
  }
  if (strncmp(title_id, "PPSA", 4) == 0 || strncmp(title_id, "PCSA", 4) == 0) {
    snprintf(out, out_size, "ps5");
  } else if (strncmp(title_id, "CUSA", 4) == 0 ||
             strncmp(title_id, "CUSB", 4) == 0 ||
             strncmp(title_id, "CUSC", 4) == 0 ||
             strncmp(title_id, "PCAS", 4) == 0) {
    snprintf(out, out_size, "ps4");
  } else {
    snprintf(out, out_size, "unknown");
  }
}

static int extract_version_from_json(const char *json, size_t json_size,
                                     const char *const *keys,
                                     size_t key_count, char *out,
                                     size_t out_size) {
  const char *parse_end = NULL;
  cJSON *root;
  size_t i;
  if (json == NULL || out == NULL || out_size == 0) {
    return -1;
  }
  out[0] = '\0';
  root = cJSON_ParseWithLengthOpts(json, json_size, &parse_end, 0);
  while (root != NULL && parse_end < json + json_size &&
         isspace((unsigned char)*parse_end)) {
    ++parse_end;
  }
  if (root != NULL && parse_end != json + json_size) {
    cJSON_Delete(root);
    return -1;
  }
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    return -1;
  }
  for (i = 0; i < key_count; ++i) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, keys[i]);
    if (cJSON_IsString(item) && item->valuestring != NULL &&
        item->valuestring[0] != '\0') {
      snprintf(out, out_size, "%s", item->valuestring);
      cJSON_Delete(root);
      return 0;
    }
  }
  cJSON_Delete(root);
  return -1;
}

/* Minimal SFO string reader for APP_VER / VERSION (same need as GET_GAME_VER). */
static int extract_sfo_string(const unsigned char *buffer, size_t buffer_size,
                              const char *key, char *out, size_t out_size) {
  uint32_t key_offset, data_offset, entry_count;
  uint32_t i;

  if (buffer_size < 20 || out_size == 0) {
    return -1;
  }
  if (buffer[0] != 0x00 || buffer[1] != 0x50 || buffer[2] != 0x53 ||
      buffer[3] != 0x46) {
    return -1;
  }
  memcpy(&key_offset, buffer + 8, 4);
  memcpy(&data_offset, buffer + 12, 4);
  memcpy(&entry_count, buffer + 16, 4);
  if (key_offset >= buffer_size || data_offset >= buffer_size) {
    return -1;
  }

  for (i = 0; i < entry_count; i++) {
    uint32_t index_offset = 20 + i * 16;
    uint16_t key_name_offset;
    uint32_t param_length;
    uint32_t data_entry_offset;
    const char *current_key;
    size_t copy_len;

    if (index_offset + 16 > key_offset) {
      break;
    }
    memcpy(&key_name_offset, buffer + index_offset, 2);
    memcpy(&param_length, buffer + index_offset + 4, 4);
    memcpy(&data_entry_offset, buffer + index_offset + 12, 4);
    if (key_offset + key_name_offset >= buffer_size) {
      continue;
    }
    current_key = (const char *)(buffer + key_offset + key_name_offset);
    if (strcmp(current_key, key) != 0) {
      continue;
    }
    if (data_offset + data_entry_offset + param_length > buffer_size) {
      return -1;
    }
    copy_len = param_length;
    if (copy_len >= out_size) {
      copy_len = out_size - 1;
    }
    memcpy(out, buffer + data_offset + data_entry_offset, copy_len);
    out[copy_len] = '\0';
    /* trim trailing NULs already in SFO */
    return out[0] != '\0' ? 0 : -1;
  }
  return -1;
}

static int read_regular_capped(const char *path, char **buf, size_t *buf_size,
                               size_t max_size) {
  struct stat st;

  if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      (max_size > 0 && (size_t)st.st_size > max_size)) {
    return -1;
  }
  return util_file_read_alloc(path, buf, buf_size, max_size);
}

static int resolve_game_version_body(const char *title_id, char *out,
                                    size_t out_size) {
  char path[256];
  char *buf = NULL;
  size_t buf_size = 0;
  int is_ps5;
  static const char *ps5_json_paths[] = {
      "/system_data/priv/appmeta/%s/param.json",
      "/system_data/priv/appmeta/external/%s/param.json",
      "/system_ex/app/%s/sce_sys/param.json",
      "/user/appmeta/%s/param.json",
  };
  static const char *ps4_sfo_paths[] = {
      "/system_data/priv/appmeta/%s/param.sfo",
      "/system_data/priv/appmeta/external/%s/param.sfo",
      "/user/appmeta/%s/param.sfo",
  };
  size_t i;

  if (title_id == NULL || out == NULL || out_size == 0) {
    return -1;
  }
  out[0] = '\0';
  is_ps5 = strncmp(title_id, "PPSA", 4) == 0 ||
           strncmp(title_id, "PCSA", 4) == 0;

  if (is_ps5) {
    static const char *keys[] = {"contentVersion", "content_version",
                                 "titleVersion", "version", "APP_VER"};
    for (i = 0; i < sizeof(ps5_json_paths) / sizeof(ps5_json_paths[0]); ++i) {
      snprintf(path, sizeof(path), ps5_json_paths[i], title_id);
      if (read_regular_capped(path, &buf, &buf_size, 256 * 1024) < 0) {
        continue;
      }
      if (extract_version_from_json(buf, buf_size, keys,
                                    sizeof(keys) / sizeof(keys[0]), out,
                                    out_size) == 0) {
        free(buf);
        return 0;
      }
      free(buf);
      buf = NULL;
    }
  } else {
    for (i = 0; i < sizeof(ps4_sfo_paths) / sizeof(ps4_sfo_paths[0]); ++i) {
      char ver[32] = {0};
      char app_ver[32] = {0};
      snprintf(path, sizeof(path), ps4_sfo_paths[i], title_id);
      if (read_regular_capped(path, &buf, &buf_size, 256 * 1024) < 0) {
        continue;
      }
      extract_sfo_string((const unsigned char *)buf, buf_size, "VERSION", ver,
                         sizeof(ver));
      extract_sfo_string((const unsigned char *)buf, buf_size, "APP_VER",
                         app_ver, sizeof(app_ver));
      free(buf);
      buf = NULL;
      if (ver[0] != '\0' && app_ver[0] != '\0') {
        /* Prefer higher of VERSION / APP_VER like GET_GAME_VER */
        double a = atof(ver);
        double b = atof(app_ver);
        snprintf(out, out_size, "%s", a > b ? ver : app_ver);
        return 0;
      }
      if (app_ver[0] != '\0') {
        snprintf(out, out_size, "%s", app_ver);
        return 0;
      }
      if (ver[0] != '\0') {
        snprintf(out, out_size, "%s", ver);
        return 0;
      }
    }
  }
  return -1;
}

int util_resolve_game_version(const char *title_id, char *out, size_t out_size) {
  /* Serialize lookups with a bounded 1.5s wait and a 2s result cache so
   * concurrent BigAppStarted auto-apply and ShellUI GET_GAME_VER / CHEAT calls
   * do not spuriously fail, while a wedged kernel open() still fails fast
   * without stacking blocked worker threads indefinitely. */
  static atomic_int busy = 0;
  static char cached_tid[32] = {0};
  static char cached_ver[32] = {0};
  static int64_t cached_ms = 0;
  struct timespec ts;
  int64_t now_ms = 0;
  int waited_ms = 0;
  int expected;
  int rc;

  if (title_id == NULL || title_id[0] == '\0' || out == NULL || out_size == 0) {
    return -1;
  }
  out[0] = '\0';

  for (;;) {
    expected = 0;
    if (atomic_compare_exchange_strong(&busy, &expected, 1)) {
      break;
    }
    if (waited_ms >= 1500) {
      LOG_WARN("[cheats] version lookup still busy after %dms; skipping %s",
               waited_ms, title_id);
      return -1;
    }
    usleep(10 * 1000);
    waited_ms += 10;
  }

  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    now_ms = (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
  }
  if (now_ms > 0 && cached_ms > 0 && (now_ms - cached_ms) >= 0 &&
      (now_ms - cached_ms) <= 2000 && strcmp(cached_tid, title_id) == 0 &&
      cached_ver[0] != '\0') {
    snprintf(out, out_size, "%s", cached_ver);
    atomic_store(&busy, 0);
    return 0;
  }

  rc = resolve_game_version_body(title_id, out, out_size);
  if (rc == 0 && out[0] != '\0' && now_ms > 0) {
    snprintf(cached_tid, sizeof(cached_tid), "%s", title_id);
    snprintf(cached_ver, sizeof(cached_ver), "%s", out);
    cached_ms = now_ms;
  }
  atomic_store(&busy, 0);
  return rc;
}
