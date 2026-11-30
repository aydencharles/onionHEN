/* Copyright (C) 2026 OnionHEN / LightningMods */

#include <onion/runtime_bins.h>

#include <onion/fs.h>
#include <onion/log.h>
#include <onion/sha1.h>
#include <onion/system_tmp.h>
#include <onion/tree.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Cap individual staged runtime ELFs at 64 MiB to reject corrupt manifests. */
#define ONION_RUNTIME_BIN_MAX_BYTES (64u * 1024u * 1024u)
#define ONION_RUNTIME_MANIFEST_MAX_BYTES (16u * 1024u)

static bool valid_bin_name(const char *name) {
  if (!name || !name[0])
    return false;
  size_t len = 0;
  for (const char *p = name; *p; ++p, ++len) {
    if (len >= 64)
      return false;
    const unsigned char c = (unsigned char)*p;
    const bool ok = isalnum(c) || c == '_' || c == '-' || c == '.';
    if (!ok)
      return false;
  }
  if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
      strstr(name, "..") != NULL)
    return false;
  return len > 4 && strcmp(name + len - 4, ".elf") == 0;
}

static bool has_elf_magic(const uint8_t *data, size_t size) {
  return data != NULL && size >= 64 && data[0] == 0x7f && data[1] == 'E' &&
         data[2] == 'L' && data[3] == 'F';
}

static bool ensure_parent_dir(const char *file_path) {
  char dir[512];
  if (!file_path || file_path[0] != '/')
    return false;
  const int n = snprintf(dir, sizeof(dir), "%s", file_path);
  if (n <= 0 || (size_t)n >= sizeof(dir))
    return false;
  char *slash = strrchr(dir, '/');
  if (!slash)
    return false;
  if (slash == dir)
    return true;
  *slash = '\0';
  return mkdir_tree(dir);
}

static bool build_bin_path(const char *bin_dir, const char *name, char *out,
                           size_t out_size) {
  if (!bin_dir || bin_dir[0] != '/' || !valid_bin_name(name) || !out ||
      out_size == 0)
    return false;
  const int n = snprintf(out, out_size, "%s/%s", bin_dir, name);
  return n > 0 && (size_t)n < out_size;
}

static bool disk_file_matches(const char *path, size_t expected_size,
                              const uint8_t expected_sha1[SHA1_DIGEST_SIZE]) {
  struct stat st;
  if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
      (size_t)st.st_size != expected_size)
    return false;

  uint8_t *buf = NULL;
  size_t actual_size = 0;
  if (!read_file_alloc(path, expected_size, &buf, &actual_size))
    return false;
  if (actual_size != expected_size || !has_elf_magic(buf, actual_size)) {
    free(buf);
    return false;
  }

  uint8_t digest[SHA1_DIGEST_SIZE];
  sha1_hash(buf, actual_size, digest);
  free(buf);
  return memcmp(digest, expected_sha1, SHA1_DIGEST_SIZE) == 0;
}

static bool lookup_manifest_entry(const char *manifest_path, const char *name,
                                  size_t *size_out,
                                  uint8_t sha1_out[SHA1_DIGEST_SIZE]) {
  char *text = NULL;
  size_t text_len = 0;
  if (!manifest_path || !valid_bin_name(name) || !size_out || !sha1_out)
    return false;
  if (!read_file_alloc_str(manifest_path, ONION_RUNTIME_MANIFEST_MAX_BYTES,
                           &text, &text_len))
    return false;

  bool found = false;
  char *cursor = text;
  while (*cursor != '\0') {
    char *line = cursor;
    char *nl = strchr(cursor, '\n');
    if (nl) {
      *nl = '\0';
      cursor = nl + 1;
    } else {
      cursor += strlen(cursor);
    }

    while (*line == ' ' || *line == '\t')
      ++line;
    if (*line == '\0' || *line == '#')
      continue;

    char *sp1 = strchr(line, ' ');
    if (!sp1)
      continue;
    *sp1 = '\0';
    char *size_tok = sp1 + 1;
    while (*size_tok == ' ')
      ++size_tok;
    char *sp2 = strchr(size_tok, ' ');
    if (!sp2)
      continue;
    *sp2 = '\0';
    char *hex_tok = sp2 + 1;
    while (*hex_tok == ' ')
      ++hex_tok;

    if (strcmp(line, name) != 0)
      continue;

    char *end = NULL;
    errno = 0;
    const unsigned long long parsed_size = strtoull(size_tok, &end, 10);
    if (errno != 0 || end == size_tok || *end != '\0' || parsed_size < 64 ||
        parsed_size > ONION_RUNTIME_BIN_MAX_BYTES)
      break;

    size_t hex_len = strlen(hex_tok);
    while (hex_len > 0 &&
           (hex_tok[hex_len - 1] == '\r' || hex_tok[hex_len - 1] == ' ' ||
            hex_tok[hex_len - 1] == '\t')) {
      hex_tok[--hex_len] = '\0';
    }
    if (hex_len != SHA1_HEX_SIZE || !sha1_parse_hex(hex_tok, sha1_out))
      break;

    *size_out = (size_t)parsed_size;
    found = true;
    break;
  }

  free(text);
  return found;
}

bool onion_runtime_bins_stage_ex(const char *bin_dir, const char *manifest_path,
                                 const onion_runtime_bin_spec_t *specs,
                                 size_t count, size_t *written_count_out) {
  if (written_count_out)
    *written_count_out = 0;
  if (!bin_dir || bin_dir[0] != '/' || !manifest_path ||
      manifest_path[0] != '/' || !specs || count == 0 || count > 16)
    return false;

  if (!mkdir_tree(bin_dir) || !ensure_parent_dir(manifest_path)) {
    LOG_ERROR("runtime_bins: cannot prepare directories %s / %s", bin_dir,
              manifest_path);
    return false;
  }

  char manifest_buf[2048];
  size_t manifest_used = 0;
  size_t written_count = 0;

  for (size_t i = 0; i < count; ++i) {
    const onion_runtime_bin_spec_t *spec = &specs[i];
    if (!valid_bin_name(spec->name) ||
        !has_elf_magic(spec->data, spec->size) ||
        spec->size > ONION_RUNTIME_BIN_MAX_BYTES) {
      LOG_ERROR("runtime_bins: invalid spec[%zu] name='%s' size=%zu", i,
                spec->name ? spec->name : "(null)", spec->size);
      return false;
    }

    char dst_path[512];
    if (!build_bin_path(bin_dir, spec->name, dst_path, sizeof(dst_path)))
      return false;

    uint8_t digest[SHA1_DIGEST_SIZE];
    char hex[SHA1_HEX_SIZE + 1];
    sha1_hash(spec->data, spec->size, digest);
    sha1_format_hex(digest, hex);

    if (!disk_file_matches(dst_path, spec->size, digest)) {
      if (!write_file_atomic(dst_path, spec->data, spec->size)) {
        LOG_ERROR("runtime_bins: failed staging %s (%zu bytes)", dst_path,
                  spec->size);
        return false;
      }
      ++written_count;
    }
    (void)chmod(dst_path, 0755);

    const int n = snprintf(manifest_buf + manifest_used,
                           sizeof(manifest_buf) - manifest_used,
                           "%s %zu %s\n", spec->name, spec->size, hex);
    if (n <= 0 || (size_t)n >= sizeof(manifest_buf) - manifest_used)
      return false;
    manifest_used += (size_t)n;
  }

  if (!write_file_atomic(manifest_path, manifest_buf, manifest_used)) {
    LOG_ERROR("runtime_bins: failed writing manifest %s", manifest_path);
    return false;
  }

  if (written_count_out)
    *written_count_out = written_count;
  return true;
}

bool onion_runtime_bins_stage(const onion_runtime_bin_spec_t *specs,
                              size_t count, size_t *written_count_out) {
  return onion_runtime_bins_stage_ex(
      ONION_RUNTIME_BIN_DIR, ONION_SYSTEM_TMP_RUNTIME_BIN_MANIFEST, specs,
      count, written_count_out);
}

bool onion_runtime_bin_load_ex(const char *bin_dir, const char *manifest_path,
                               const char *name, uint8_t **buf_out,
                               size_t *size_out) {
  if (buf_out)
    *buf_out = NULL;
  if (size_out)
    *size_out = 0;
  if (!buf_out || !size_out)
    return false;

  char path[512];
  if (!build_bin_path(bin_dir, name, path, sizeof(path)))
    return false;

  size_t expected_size = 0;
  uint8_t expected_sha1[SHA1_DIGEST_SIZE];
  if (!lookup_manifest_entry(manifest_path, name, &expected_size,
                             expected_sha1)) {
    LOG_ERROR("runtime_bins: manifest entry missing for %s (%s)", name,
              manifest_path ? manifest_path : "");
    return false;
  }

  uint8_t *buf = NULL;
  size_t actual_size = 0;
  if (!read_file_alloc(path, expected_size, &buf, &actual_size)) {
    LOG_ERROR("runtime_bins: cannot read %s", path);
    return false;
  }
  if (actual_size != expected_size || !has_elf_magic(buf, actual_size)) {
    LOG_ERROR("runtime_bins: size/magic mismatch for %s (%zu != %zu)", path,
              actual_size, expected_size);
    free(buf);
    return false;
  }

  uint8_t actual_sha1[SHA1_DIGEST_SIZE];
  sha1_hash(buf, actual_size, actual_sha1);
  if (memcmp(actual_sha1, expected_sha1, SHA1_DIGEST_SIZE) != 0) {
    LOG_ERROR("runtime_bins: SHA-1 mismatch for %s", path);
    free(buf);
    return false;
  }

  *buf_out = buf;
  *size_out = actual_size;
  return true;
}

bool onion_runtime_bin_load(const char *name, uint8_t **buf_out,
                            size_t *size_out) {
  return onion_runtime_bin_load_ex(ONION_RUNTIME_BIN_DIR,
                                   ONION_SYSTEM_TMP_RUNTIME_BIN_MANIFEST, name,
                                   buf_out, size_out);
}

bool onion_runtime_bin_verify_ex(const char *bin_dir, const char *manifest_path,
                                 const char *name, char *resolved_path_out,
                                 size_t resolved_path_size) {
  if (resolved_path_out && resolved_path_size > 0)
    resolved_path_out[0] = '\0';

  uint8_t *buf = NULL;
  size_t size = 0;
  if (!onion_runtime_bin_load_ex(bin_dir, manifest_path, name, &buf, &size))
    return false;
  free(buf);

  if (!resolved_path_out)
    return true;
  return build_bin_path(bin_dir, name, resolved_path_out, resolved_path_size);
}

bool onion_runtime_bin_verify(const char *name, char *resolved_path_out,
                              size_t resolved_path_size) {
  return onion_runtime_bin_verify_ex(
      ONION_RUNTIME_BIN_DIR, ONION_SYSTEM_TMP_RUNTIME_BIN_MANIFEST, name,
      resolved_path_out, resolved_path_size);
}
