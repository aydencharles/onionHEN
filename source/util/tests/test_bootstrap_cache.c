/* Host tests for the unpacker bootstrapper cache (source/unpacker).
 *
 * Locks the contract that keeps boot independent of the external elfldr
 * version: a cache hit returns the verified ELF bytes in RAM, and every
 * failure mode (missing / truncated / tampered / not a file) returns false
 * without touching the caller's pointer, so the unpacker falls back to the
 * embedded LZMA blob.
 *
 * Also covers the two boot-path wrappers bootstrap_acquire() uses: a miss is
 * a NULL return rather than an error, and the refresh path refuses to cache a
 * decompressed size that disagrees with pack time.
 */
#include "test_harness.h"

#include "bootstrap_cache.h"
#include "sha1.h"

#include <onion/fs.h>
#include <onion/runtime_bins.h>
#include <onion/tree.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int make_temp_dir(char *buf, size_t buflen) {
  char tmpl[] = "/tmp/onion-cache-XXXXXX";
  if (!mkdtemp(tmpl)) {
    return -1;
  }
  if (strlen(tmpl) + 1 > buflen) {
    return -1;
  }
  memcpy(buf, tmpl, strlen(tmpl) + 1);
  return 0;
}

static const uint8_t kPayload[] = "not-a-real-elf-but-the-bytes-matter";

static int test_load_rejects_bad_args(void) {
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = (uint8_t *)0x1;

  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);

  TEST_ASSERT_TRUE(!bootstrap_cache_load(NULL, sizeof(kPayload) - 1, digest,
                                         &out));
  TEST_ASSERT_TRUE(!bootstrap_cache_load("relative/path", sizeof(kPayload) - 1,
                                         digest, &out));
  TEST_ASSERT_TRUE(
      !bootstrap_cache_load("/tmp/onion-cache-x", 0, digest, &out));
  TEST_ASSERT_TRUE(!bootstrap_cache_load("/tmp/onion-cache-x",
                                         sizeof(kPayload) - 1, NULL, &out));
  TEST_ASSERT_TRUE(!bootstrap_cache_load("/tmp/onion-cache-x",
                                         sizeof(kPayload) - 1, digest, NULL));
  /* Every rejection above must leave the caller's pointer alone. */
  TEST_ASSERT_TRUE(out == (uint8_t *)0x1);
  return 0;
}

static int test_load_missing_and_not_a_file(void) {
  char dir[64];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);
  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));

  TEST_ASSERT_TRUE(!bootstrap_cache_load("/tmp/onion-cache-missing-xyz-91c",
                                         sizeof(kPayload) - 1, digest, &out));
  TEST_ASSERT_TRUE(out == NULL);

  /* A directory is not a cache hit, even when the size argument matches. */
  TEST_ASSERT_TRUE(!bootstrap_cache_load(dir, sizeof(kPayload) - 1, digest,
                                         &out));
  TEST_ASSERT_TRUE(out == NULL);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static int test_load_size_mismatch(void) {
  char dir[64];
  char path[128];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(path, sizeof(path), "%s/onionhen.elf", dir);
  TEST_ASSERT_TRUE(write_file_atomic(path, kPayload, sizeof(kPayload) - 1));
  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);

  /* One byte short, one byte long, and empty. */
  TEST_ASSERT_TRUE(
      !bootstrap_cache_load(path, sizeof(kPayload) - 2, digest, &out));
  TEST_ASSERT_TRUE(
      !bootstrap_cache_load(path, sizeof(kPayload), digest, &out));
  TEST_ASSERT_TRUE(!bootstrap_cache_load(path, 1, digest, &out));
  TEST_ASSERT_TRUE(out == NULL);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static int test_load_sha1_mismatch(void) {
  char dir[64];
  char path[128];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(path, sizeof(path), "%s/onionhen.elf", dir);
  TEST_ASSERT_TRUE(write_file_atomic(path, kPayload, sizeof(kPayload) - 1));
  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);

  /* Right size, flipped digest bit: a stale cache for a newer build. */
  digest[0] ^= 0x01;
  TEST_ASSERT_TRUE(!bootstrap_cache_load(path, sizeof(kPayload) - 1, digest,
                                         &out));
  TEST_ASSERT_TRUE(out == NULL);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static int test_commit_then_load_round_trip(void) {
  char dir[64];
  char path[128];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(path, sizeof(path), "%s/onionhen.elf", dir);

  TEST_ASSERT_TRUE(!bootstrap_cache_commit(NULL, kPayload, sizeof(kPayload)));
  TEST_ASSERT_TRUE(!bootstrap_cache_commit(path, NULL, sizeof(kPayload)));
  TEST_ASSERT_TRUE(!bootstrap_cache_commit(path, kPayload, 0));

  TEST_ASSERT_TRUE(
      bootstrap_cache_commit(path, kPayload, sizeof(kPayload) - 1));
  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);

  TEST_ASSERT_TRUE(bootstrap_cache_load(path, sizeof(kPayload) - 1, digest,
                                        &out));
  TEST_ASSERT_TRUE(out != NULL);
  TEST_ASSERT_MEMEQ(kPayload, out, sizeof(kPayload) - 1);
  /* A hit hands back an owned copy, not a view into the cache file. */
  TEST_ASSERT_TRUE(out != (uint8_t *)kPayload);
  free(out);
  out = NULL;

  /* Re-committing replaces the previous cache in place. */
  const uint8_t kReplacement[] = "second";
  TEST_ASSERT_TRUE(
      bootstrap_cache_commit(path, kReplacement, sizeof(kReplacement) - 1));
  sha1_hash(kReplacement, sizeof(kReplacement) - 1, digest);
  TEST_ASSERT_TRUE(bootstrap_cache_load(path, sizeof(kReplacement) - 1, digest,
                                        &out));
  TEST_ASSERT_MEMEQ(kReplacement, out, sizeof(kReplacement) - 1);
  free(out);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static int test_try_load_hit_and_miss(void) {
  char dir[64];
  char path[128];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(path, sizeof(path), "%s/onionhen.elf", dir);
  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);

  /* No cache yet: a miss is a NULL return, not an error. */
  TEST_ASSERT_TRUE(bootstrap_cache_try_load(path, sizeof(kPayload) - 1,
                                            digest) == NULL);

  TEST_ASSERT_TRUE(
      bootstrap_cache_commit(path, kPayload, sizeof(kPayload) - 1));
  out = bootstrap_cache_try_load(path, sizeof(kPayload) - 1, digest);
  TEST_ASSERT_TRUE(out != NULL);
  TEST_ASSERT_MEMEQ(kPayload, out, sizeof(kPayload) - 1);
  free(out);

  /* A stale digest is still a miss. */
  digest[0] ^= 0x01;
  TEST_ASSERT_TRUE(bootstrap_cache_try_load(path, sizeof(kPayload) - 1,
                                            digest) == NULL);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static int test_store_if_valid_size_gate(void) {
  char dir[64];
  char path[128];
  uint8_t digest[SHA1_DIGEST_SIZE];
  uint8_t *out = NULL;

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(path, sizeof(path), "%s/onionhen.elf", dir);

  /* A decompressed size that disagrees with pack time must not be cached. */
  bootstrap_cache_store_if_valid(path, kPayload, sizeof(kPayload), 999);
  TEST_ASSERT_TRUE(!if_exists(path));

  /* Matching size writes it, and it loads back. */
  bootstrap_cache_store_if_valid(path, kPayload, sizeof(kPayload) - 1,
                                 sizeof(kPayload) - 1);
  TEST_ASSERT_TRUE(if_exists(path));

  sha1_hash(kPayload, sizeof(kPayload) - 1, digest);
  out = bootstrap_cache_try_load(path, sizeof(kPayload) - 1, digest);
  TEST_ASSERT_TRUE(out != NULL);
  TEST_ASSERT_MEMEQ(kPayload, out, sizeof(kPayload) - 1);
  free(out);

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

static void make_fake_elf(uint8_t *buf, size_t size, uint8_t tag) {
  memset(buf, tag, size);
  buf[0] = 0x7f;
  buf[1] = 'E';
  buf[2] = 'L';
  buf[3] = 'F';
}

static int test_runtime_bins_stage_dedup_and_verify(void) {
  char dir[64];
  char bin_dir[128];
  char manifest_path[128];
  uint8_t elfldr_img[128];
  uint8_t util_img[256];
  uint8_t shellui_img[192];

  TEST_ASSERT_EQ_INT(0, make_temp_dir(dir, sizeof(dir)));
  snprintf(bin_dir, sizeof(bin_dir), "%s/bin", dir);
  snprintf(manifest_path, sizeof(manifest_path), "%s/tmp/runtime_bins.manifest",
           dir);

  make_fake_elf(elfldr_img, sizeof(elfldr_img), 0x11);
  make_fake_elf(util_img, sizeof(util_img), 0x22);
  make_fake_elf(shellui_img, sizeof(shellui_img), 0x33);

  const onion_runtime_bin_spec_t specs[] = {
      {ONION_RUNTIME_BIN_ELFLDR, elfldr_img, sizeof(elfldr_img)},
      {ONION_RUNTIME_BIN_UTIL, util_img, sizeof(util_img)},
      {ONION_RUNTIME_BIN_SHELLUI, shellui_img, sizeof(shellui_img)},
  };

  /* Initial boot stages all 3 binaries and writes manifest. */
  size_t written = 99;
  TEST_ASSERT_TRUE(onion_runtime_bins_stage_ex(bin_dir, manifest_path, specs, 3,
                                               &written));
  TEST_ASSERT_EQ_INT(3, (int)written);

  /* Second boot with identical binaries skips SSD rewrites (written == 0). */
  written = 99;
  TEST_ASSERT_TRUE(onion_runtime_bins_stage_ex(bin_dir, manifest_path, specs, 3,
                                               &written));
  TEST_ASSERT_EQ_INT(0, (int)written);

  /* Updating one binary rewrites only that changed binary (written == 1). */
  util_img[80] ^= 0xff;
  TEST_ASSERT_TRUE(onion_runtime_bins_stage_ex(bin_dir, manifest_path, specs, 3,
                                               &written));
  TEST_ASSERT_EQ_INT(1, (int)written);

  /* Verify path resolution for :9020 file: URI launch and heap load for 9021/ShellUI. */
  char util_path[256] = {0};
  TEST_ASSERT_TRUE(onion_runtime_bin_verify_ex(
      bin_dir, manifest_path, ONION_RUNTIME_BIN_UTIL, util_path,
      sizeof(util_path)));
  TEST_ASSERT_TRUE(strstr(util_path, "/bin/util.elf") != NULL);

  uint8_t *loaded = NULL;
  size_t loaded_size = 0;
  TEST_ASSERT_TRUE(onion_runtime_bin_load_ex(
      bin_dir, manifest_path, ONION_RUNTIME_BIN_SHELLUI, &loaded, &loaded_size));
  TEST_ASSERT_EQ_INT((int)sizeof(shellui_img), (int)loaded_size);
  TEST_ASSERT_MEMEQ(shellui_img, loaded, sizeof(shellui_img));
  free(loaded);

  /* On-disk tampering (1-byte flip) must fail closed on both verify and load. */
  util_img[80] ^= 0x55;
  TEST_ASSERT_TRUE(write_file_atomic(util_path, util_img, sizeof(util_img)));
  TEST_ASSERT_TRUE(!onion_runtime_bin_verify_ex(
      bin_dir, manifest_path, ONION_RUNTIME_BIN_UTIL, util_path,
      sizeof(util_path)));
  TEST_ASSERT_TRUE(!onion_runtime_bin_load_ex(
      bin_dir, manifest_path, ONION_RUNTIME_BIN_UTIL, &loaded, &loaded_size));
  TEST_ASSERT_TRUE(loaded == NULL);

  /* Reject path traversal, non-ELF payloads, and missing manifests. */
  TEST_ASSERT_TRUE(!onion_runtime_bin_verify_ex(
      bin_dir, manifest_path, "../evil.elf", util_path, sizeof(util_path)));
  uint8_t bad_magic[128] = {0};
  const onion_runtime_bin_spec_t bad_spec[] = {
      {"bad.elf", bad_magic, sizeof(bad_magic)},
  };
  TEST_ASSERT_TRUE(!onion_runtime_bins_stage_ex(bin_dir, manifest_path,
                                                bad_spec, 1, &written));

  unlink(manifest_path);
  TEST_ASSERT_TRUE(!onion_runtime_bin_load_ex(
      bin_dir, manifest_path, ONION_RUNTIME_BIN_ELFLDR, &loaded, &loaded_size));

  TEST_ASSERT_TRUE(rmtree(dir));
  return 0;
}

int test_bootstrap_cache_suite(void) {
  int failures = 0;
  failures += onion_test_run("bootstrap_cache_load_bad_args",
                             test_load_rejects_bad_args);
  failures += onion_test_run("bootstrap_cache_load_missing_and_dir",
                             test_load_missing_and_not_a_file);
  failures += onion_test_run("bootstrap_cache_load_size_mismatch",
                             test_load_size_mismatch);
  failures += onion_test_run("bootstrap_cache_load_sha1_mismatch",
                             test_load_sha1_mismatch);
  failures += onion_test_run("bootstrap_cache_commit_round_trip",
                             test_commit_then_load_round_trip);
  failures += onion_test_run("bootstrap_cache_try_load_hit_and_miss",
                             test_try_load_hit_and_miss);
  failures += onion_test_run("bootstrap_cache_store_if_valid_size_gate",
                             test_store_if_valid_size_gate);
  failures += onion_test_run("runtime_bins_stage_dedup_and_verify",
                             test_runtime_bins_stage_dedup_and_verify);
  return failures;
}
