/* Copyright (C) 2026 OnionHEN
 *
 * Forced 120Hz output runtime:
 *   1. SceShellCore getAppInfoFromDB hook enabling ATTRIBUTE3.kHFR and
 *      ATTRIBUTE3.kVRR so non-HFR games pass sceVideoOutIsOutputSupported(15).
 *   2. Per-game GOT/import-pointer hooks on modules calling
 *      libSceVideoOut.sprx (sceVideoOutOpen / sceVideoOutRegisterBuffers) and
 *      Uncharted Nathan Drake Collection cutscene frame-rate fix on
 *      libSceVideodec2.sprx, leaving shared system .sprx .text untouched.
 *
 * Mechanism and signatures based on ps-patch-system by illusionyy
 * (https://github.com/illusionyy/ps-patch-system).
 */

#include "force_120hz.hpp"
#include "globalconf.hpp"

#include <onion/log.h>
#include <onion/notify.h>
#include <onion/proc_dmap.h>
#include <onion/proc_query.h>

#include <onion/rtld_inspector.hpp>

extern "C" {
#include <ps5/kernel.h>
#include <ps5/mdbg.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace onion::daemon::force_120hz {
namespace {

constexpr int kProtRx = PROT_READ | PROT_EXEC;
constexpr int kProtRwx = PROT_READ | PROT_WRITE | PROT_EXEC;
constexpr uintptr_t kPageMask = 0xFFFull;
constexpr size_t kPageSize = 0x1000u;
constexpr size_t kScanChunkBytes = 65536;

constexpr uint32_t kShellCoreMagic = 0x3032314Fu; // "O120"
constexpr size_t kShellCoreOrigFnOffset = 0x50;
constexpr size_t kShellCoreEnabledOffset = 0x58;
constexpr size_t kShellCoreAttr3Offset = 0x5C;
constexpr size_t kShellCoreIs4ArgOffset = 0x60;
constexpr size_t kShellCoreMagicOffset = 0x64;

constexpr size_t kVoHookOpenOffset = 0x00;
constexpr size_t kVoHookRegBufOffset = 0x6A;
constexpr size_t kVoHookVdecCreateOffset = 0xB7;
constexpr size_t kVoHookVdecDeleteOffset = 0x115;
constexpr size_t kVoOrigOpenOffset = 0x170;
constexpr size_t kVoOrigRegBufOffset = 0x178;
constexpr size_t kVoIsOutputSupportedOffset = 0x180;
constexpr size_t kVoConfigureOutputOffset = 0x188;
constexpr size_t kVoSetFlipRateOffset = 0x190;
constexpr size_t kVoOrigVdecCreateOffset = 0x198;
constexpr size_t kVoOrigVdecDeleteOffset = 0x1A0;
constexpr size_t kVoHookRegBuf2Offset = 0x1B4;
constexpr size_t kVoOrigRegBuf2Offset = 0x208;

// clang-format off
constexpr uint8_t kShellCoreStubTemplate[104] = {
  0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xd4, 0x49, 0x89, 0xcd, 0xff, 0x15,
  0x3c, 0x00, 0x00, 0x00, 0x85, 0xc0, 0x78, 0x2c, 0x83, 0x3d, 0x39, 0x00, 0x00, 0x00, 0x00, 0x74,
  0x23, 0x48, 0x85, 0xdb, 0x74, 0x1e, 0x83, 0x3d, 0x33, 0x00, 0x00, 0x00, 0x00, 0x4d, 0x0f, 0x45,
  0xe5, 0x4d, 0x85, 0xe4, 0x74, 0x0e, 0x8b, 0x0d, 0x20, 0x00, 0x00, 0x00, 0x41, 0x81, 0x0c, 0x0c,
  0x40, 0x00, 0x04, 0x00, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x4f, 0x31, 0x32, 0x30,
};

constexpr uint8_t kVideoOutStubTemplate[528] = {
  0x53, 0xff, 0x15, 0x69, 0x01, 0x00, 0x00, 0x89, 0xc3, 0x85, 0xdb, 0x78, 0x07, 0x89, 0xdf, 0xe8,
  0x04, 0x00, 0x00, 0x00, 0x89, 0xd8, 0x5b, 0xc3, 0x53, 0x89, 0xfb, 0x83, 0x3d, 0x8a, 0x01, 0x00,
  0x00, 0x00, 0x74, 0x08, 0x39, 0x1d, 0x7e, 0x01, 0x00, 0x00, 0x74, 0x3c, 0x89, 0x1d, 0x76, 0x01,
  0x00, 0x00, 0x89, 0xdf, 0xbe, 0x0f, 0x00, 0x00, 0x00, 0x31, 0xd2, 0x31, 0xc9, 0x45, 0x31, 0xc0,
  0xff, 0x15, 0x3a, 0x01, 0x00, 0x00, 0x85, 0xc0, 0x7e, 0x1e, 0x89, 0xdf, 0xbe, 0x0f, 0x00, 0x00,
  0x00, 0x31, 0xd2, 0x31, 0xc9, 0x45, 0x31, 0xc0, 0xff, 0x15, 0x2a, 0x01, 0x00, 0x00, 0xc7, 0x05,
  0x44, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x48, 0x83, 0xec, 0x38, 0x48, 0x89,
  0x3c, 0x24, 0x48, 0x89, 0x74, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24,
  0x18, 0x4c, 0x89, 0x44, 0x24, 0x20, 0x4c, 0x89, 0x4c, 0x24, 0x28, 0xe8, 0x88, 0xff, 0xff, 0xff,
  0x48, 0x8b, 0x3c, 0x24, 0x48, 0x8b, 0x74, 0x24, 0x08, 0x48, 0x8b, 0x54, 0x24, 0x10, 0x48, 0x8b,
  0x4c, 0x24, 0x18, 0x4c, 0x8b, 0x44, 0x24, 0x20, 0x4c, 0x8b, 0x4c, 0x24, 0x28, 0x48, 0x83, 0xc4,
  0x38, 0xff, 0x25, 0xc1, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x38, 0x48, 0x89, 0x3c, 0x24, 0x48,
  0x89, 0x74, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x18, 0x4c, 0x89,
  0x44, 0x24, 0x20, 0x4c, 0x89, 0x4c, 0x24, 0x28, 0x8b, 0x3d, 0xca, 0x00, 0x00, 0x00, 0x83, 0xff,
  0xff, 0x74, 0x0b, 0xbe, 0x01, 0x00, 0x00, 0x00, 0xff, 0x15, 0xa2, 0x00, 0x00, 0x00, 0x48, 0x8b,
  0x3c, 0x24, 0x48, 0x8b, 0x74, 0x24, 0x08, 0x48, 0x8b, 0x54, 0x24, 0x10, 0x48, 0x8b, 0x4c, 0x24,
  0x18, 0x4c, 0x8b, 0x44, 0x24, 0x20, 0x4c, 0x8b, 0x4c, 0x24, 0x28, 0x48, 0x83, 0xc4, 0x38, 0xff,
  0x25, 0x83, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x38, 0x48, 0x89, 0x3c, 0x24, 0x48, 0x89, 0x74,
  0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x18, 0x4c, 0x89, 0x44, 0x24,
  0x20, 0x4c, 0x89, 0x4c, 0x24, 0x28, 0x8b, 0x3d, 0x6c, 0x00, 0x00, 0x00, 0x83, 0xff, 0xff, 0x74,
  0x08, 0x31, 0xf6, 0xff, 0x15, 0x47, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x3c, 0x24, 0x48, 0x8b, 0x74,
  0x24, 0x08, 0x48, 0x8b, 0x54, 0x24, 0x10, 0x48, 0x8b, 0x4c, 0x24, 0x18, 0x4c, 0x8b, 0x44, 0x24,
  0x20, 0x4c, 0x8b, 0x4c, 0x24, 0x28, 0x48, 0x83, 0xc4, 0x38, 0xff, 0x25, 0x30, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
  0x56, 0x31, 0x32, 0x30,
  // 0x1b4: hook_regbuf2 (calls set120hz(rdi) then jumps to [0x208])
  0x48, 0x83, 0xec, 0x38, 0x48, 0x89, 0x3c, 0x24, 0x48, 0x89, 0x74, 0x24, 0x08, 0x48, 0x89, 0x54,
  0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x18, 0x4c, 0x89, 0x44, 0x24, 0x20, 0x4c, 0x89, 0x4c, 0x24,
  0x28, 0xe8, 0x3e, 0xfe, 0xff, 0xff, 0x48, 0x8b, 0x3c, 0x24, 0x48, 0x8b, 0x74, 0x24, 0x08, 0x48,
  0x8b, 0x54, 0x24, 0x10, 0x48, 0x8b, 0x4c, 0x24, 0x18, 0x4c, 0x8b, 0x44, 0x24, 0x20, 0x4c, 0x8b,
  0x4c, 0x24, 0x28, 0x48, 0x83, 0xc4, 0x38, 0xff, 0x25, 0x07, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90,
  0x90, 0x90, 0x90, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
// clang-format on

struct ShellCorePattern {
  const char *pattern;
  size_t offset;
  bool is_4arg;
};

constexpr ShellCorePattern kPs5ShellCorePatterns[] = {
    // 4.00 - 6.00 & 8.00
    {"e8 ? ? ? ? 48 8b 85 ? ? ? ? 4c 89 ? ? 89 ? 48 8b 70 10 e8 ? ? ? ?", 22,
     false},
    // 7.00
    {"49 8b 76 10 4c 89 ef 4c 89 e2 e8 ? ? ? ? 85 c0 0f 89", 10, false},
    // 9.00+ - 10.00+
    {"48 8b 85 ? ? ? ? 48 8d 75 ? 4c 89 ef 4c 89 ? 48 8b 50 10 e8 ? ? ? ? 41 "
     "89 ?",
     21, true},
    // 11.00+
    {"49 8b 55 10 48 8b bd ? ? ? ? 48 8d 75 ? 4c 89 e1 e8 ? ? ? ? 41 89 c6",
     18, true},
    // 12.00+
    {"49 8b 55 10 48 8b bd ? ? ? ? 48 8b 8d ? ? ? ? 48 8d 75 ? e8 ? ? ? ? 41 "
     "89 c6",
     22, true},
};

struct PatternByte {
  uint8_t value;
  bool wildcard;
};

bool parse_pattern(const char *pattern, std::vector<PatternByte> &out) {
  out.clear();
  if (!pattern)
    return false;
  const char *p = pattern;
  while (*p) {
    while (*p == ' ' || *p == '\t')
      ++p;
    if (!*p)
      break;
    if (*p == '?') {
      ++p;
      if (*p == '?')
        ++p;
      out.push_back({0, true});
      continue;
    }
    if (!std::isxdigit(static_cast<unsigned char>(p[0])) ||
        !std::isxdigit(static_cast<unsigned char>(p[1]))) {
      return false;
    }
    auto hex_val = [](char c) -> uint8_t {
      if (c >= '0' && c <= '9')
        return static_cast<uint8_t>(c - '0');
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return static_cast<uint8_t>(10 + (c - 'a'));
    };
    const uint8_t byte =
        static_cast<uint8_t>((hex_val(p[0]) << 4) | hex_val(p[1]));
    out.push_back({byte, false});
    p += 2;
  }
  return !out.empty();
}

uintptr_t page_align_down(uintptr_t va) { return va & ~kPageMask; }

size_t page_span_bytes(uintptr_t start_va, size_t len) {
  if (len == 0)
    return 0;
  const uintptr_t aligned_start = page_align_down(start_va);
  const uintptr_t aligned_end =
      page_align_down(start_va + len - 1) + kPageSize;
  return static_cast<size_t>(aligned_end - aligned_start);
}

bool ranges_overlap(uintptr_t a_start, size_t a_len, uintptr_t b_start,
                    size_t b_len) {
  if (a_len == 0 || b_len == 0)
    return false;
  const uintptr_t a_end = a_start + a_len;
  const uintptr_t b_end = b_start + b_len;
  return a_start < b_end && b_start < a_end;
}

bool va_mapped_range(pid_t pid, uintptr_t va, size_t len) {
  if (va == 0 || len == 0)
    return false;
  struct onion_proc_dmap_ctx ctx {};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;
  const uintptr_t first_page = page_align_down(va);
  const uintptr_t last_page = page_align_down(va + len - 1);
  for (uintptr_t page = first_page;; page += kPageSize) {
    uint64_t phys = 0;
    if (onion_proc_translate(&ctx, page, &phys, nullptr) != 0)
      return false;
    if (page >= last_page)
      break;
  }
  return true;
}

bool read_proc_mem(pid_t pid, uintptr_t va, void *dst, size_t len) {
  if (len == 0)
    return true;
  if (onion_proc_copyout(pid, va, dst, len) == 0)
    return true;
  return mdbg_copyout(pid, static_cast<intptr_t>(va), dst, len) == 0;
}

bool write_proc_mem(pid_t pid, uintptr_t va, const void *src, size_t len) {
  if (len == 0)
    return true;
  if (onion_proc_copyin(pid, va, src, len) == 0)
    return true;
  return mdbg_copyin(pid, src, static_cast<intptr_t>(va), len) == 0;
}

int mprotect_range(pid_t pid, uintptr_t va, size_t len, int prot) {
  const uintptr_t base = page_align_down(va);
  const size_t span = page_span_bytes(va, len);
  if (span == 0)
    return -1;
  return kernel_mprotect(pid, base, span, prot);
}

class CachedDmapReader {
public:
  explicit CachedDmapReader(pid_t pid) : pid_(pid) {
    dmap_ok_ = (onion_proc_dmap_init(pid, &ctx_) == 0);
  }

  bool read_contiguous(uintptr_t va, void *dst, size_t max_len,
                       size_t &read_out, size_t &skip_out) const {
    read_out = 0;
    const size_t to_page_end = kPageSize - static_cast<size_t>(va & kPageMask);
    skip_out = std::min(to_page_end, max_len);
    if (max_len == 0)
      return true;
    if (dmap_ok_) {
      uint64_t phys = 0;
      uint64_t phys_limit = 0;
      if (onion_proc_translate(&ctx_, va, &phys, &phys_limit) != 0)
        return false;
      const uint64_t avail = phys_limit > phys ? (phys_limit - phys) : 0;
      const size_t chunk = std::min(max_len, static_cast<size_t>(avail));
      if (chunk == 0 ||
          onion_proc_copyout_phys(&ctx_, phys, dst, chunk) != 0) {
        return false;
      }
      read_out = chunk;
      return true;
    }
    const size_t chunk = std::min(to_page_end, max_len);
    if (mdbg_copyout(pid_, static_cast<intptr_t>(va), dst, chunk) != 0)
      return false;
    read_out = chunk;
    return true;
  }

private:
  pid_t pid_ = -1;
  onion_proc_dmap_ctx ctx_{};
  bool dmap_ok_ = false;
};

struct CompiledPattern {
  std::vector<PatternByte> bytes;
  size_t hit_offset = 0;
  bool is_4arg = false;
};

bool scan_shellcore_patterns(pid_t pid, uintptr_t start, size_t size,
                             uint32_t fw_major, uintptr_t &call_site_out,
                             bool &is_4arg_out) {
  call_site_out = 0;
  is_4arg_out = false;

  // Check the current firmware's expected pattern first, but scan memory once.
  std::array<size_t, 5> order = {0, 1, 2, 3, 4};
  if (fw_major >= 0x1200u)
    order = {4, 3, 2, 0, 1};
  else if (fw_major >= 0x1100u)
    order = {3, 4, 2, 0, 1};
  else if (fw_major >= 0x900u)
    order = {2, 3, 4, 0, 1};
  else if (fw_major == 0x700u)
    order = {1, 0, 2, 3, 4};

  std::vector<CompiledPattern> compiled;
  compiled.reserve(order.size());
  size_t max_pat_len = 0;
  for (size_t idx : order) {
    CompiledPattern cp;
    if (!parse_pattern(kPs5ShellCorePatterns[idx].pattern, cp.bytes))
      continue;
    cp.hit_offset = kPs5ShellCorePatterns[idx].offset;
    cp.is_4arg = kPs5ShellCorePatterns[idx].is_4arg;
    max_pat_len = std::max(max_pat_len, cp.bytes.size());
    compiled.push_back(std::move(cp));
  }
  if (compiled.empty() || size < max_pat_len)
    return false;

  const size_t overlap = max_pat_len > 1 ? max_pat_len - 1 : 0;
  std::vector<uint8_t> buf(kScanChunkBytes + overlap);
  CachedDmapReader reader(pid);

  size_t off = 0;
  size_t carry = 0;
  while (off < size) {
    const size_t to_read = std::min(kScanChunkBytes, size - off);
    size_t got = 0;
    size_t skip = 0;
    if (!reader.read_contiguous(start + off, buf.data() + carry, to_read, got,
                                skip)) {
      carry = 0;
      off += skip > 0 ? skip : kPageSize;
      continue;
    }

    const size_t total = carry + got;
    const uintptr_t window_base = start + off - carry;
    for (const auto &cp : compiled) {
      const size_t pat_len = cp.bytes.size();
      if (total < pat_len)
        continue;
      const size_t limit = total - pat_len;
      for (size_t i = 0; i <= limit; ++i) {
        if (!cp.bytes[0].wildcard && buf[i] != cp.bytes[0].value)
          continue;
        bool matched = true;
        for (size_t j = 1; j < pat_len; ++j) {
          if (!cp.bytes[j].wildcard && buf[i + j] != cp.bytes[j].value) {
            matched = false;
            break;
          }
        }
        if (matched) {
          call_site_out = window_base + i + cp.hit_offset;
          is_4arg_out = cp.is_4arg;
          return true;
        }
      }
    }

    if (overlap > 0 && total >= overlap) {
      std::memmove(buf.data(), buf.data() + total - overlap, overlap);
      carry = overlap;
    } else {
      carry = 0;
    }
    off += got;
  }
  return false;
}

uintptr_t resolve_module_export(pid_t pid, uint32_t handle,
                                const onion::rtld::LoadedModule *mod,
                                const char *sym_name, const char *nid) {
  if (handle != 0 && sym_name != nullptr) {
    const intptr_t resolved = kernel_dynlib_dlsym(pid, handle, sym_name);
    if (resolved > 0)
      return static_cast<uintptr_t>(resolved);
  }
  if (handle != 0 && nid != nullptr) {
    const intptr_t resolved = kernel_dynlib_resolve(pid, handle, nid);
    if (resolved > 0)
      return static_cast<uintptr_t>(resolved);
  }
  if (mod != nullptr && nid != nullptr) {
    if (const auto addr = onion::rtld::resolve_export_by_nid(*mod, nid))
      return *addr;
  }
  return 0;
}

bool is_nathan_drake_collection(std::string_view title_id) {
  static constexpr std::array<const char *, 8> kUccTitleIds = {
      "CUSA01399", "CUSA02320", "CUSA02343", "CUSA02344",
      "CUSA02826", "CUSA03280", "CUSA03281", "CUSA03282",
  };
  for (const char *id : kUccTitleIds) {
    if (title_id == id)
      return true;
  }
  return false;
}

uint32_t shellcore_attr3_offset_for_fw(uint32_t fw_major) {
  if (fw_major == 0)
    return 0;
  // PS5 ATTRIBUTE3 offset (+8 past struct attr base) from ps-patch-system.
  if (fw_major <= 0x1060u)
    return 0x26Cu + 8u;
  if (fw_major <= 0x1300u)
    return 0x1F4u + 8u;
  return 0x214u + 8u;
}

pid_t find_shellcore_pid() {
  pid_t pid = onion_find_pid("SceShellCore");
  if (pid <= 1)
    pid = onion_find_pid("SceShellCore.elf");
  return pid;
}

struct GotSlotTarget {
  uintptr_t symbol_va = 0;
  uintptr_t hook_va = 0;
  size_t *hits_out = nullptr;
};

struct GotSlotPatch {
  uintptr_t slot_va = 0;
  uintptr_t hook_va = 0;
};

constexpr size_t kDataHeadScanLimit = 512u * 1024u;

size_t scan_section_range_for_targets(
    const CachedDmapReader &reader, uintptr_t range_start, size_t range_len,
    const std::vector<GotSlotTarget> &targets, std::vector<uint8_t> &buf,
    bool stop_on_bss_hole, std::vector<GotSlotPatch> &slots_out) {
  constexpr size_t kPtrSize = sizeof(uint64_t);
  if (range_start == 0 || range_len < kPtrSize)
    return 0;

  size_t found = 0;
  size_t off = 0;
  size_t unmapped_pages = 0;
  while (off + kPtrSize <= range_len) {
    const uintptr_t addr = range_start + off;
    const size_t to_read = std::min(kScanChunkBytes, range_len - off);
    size_t got = 0;
    size_t skip = 0;
    if (!reader.read_contiguous(addr, buf.data(), to_read, got, skip)) {
      off += skip > 0 ? skip : kPageSize;
      ++unmapped_pages;
      if (stop_on_bss_hole && off >= 64u * 1024u && unmapped_pages >= 8u)
        break;
      continue;
    }
    unmapped_pages = 0;
    const size_t aligned_got =
        ((addr & (kPtrSize - 1)) == 0) ? (got & ~(kPtrSize - 1)) : got;
    const size_t step = ((addr & (kPtrSize - 1)) == 0) ? kPtrSize : 1;
    for (size_t i = 0; i + kPtrSize <= aligned_got; i += step) {
      uint64_t cur = 0;
      std::memcpy(&cur, buf.data() + i, sizeof(cur));
      for (const auto &t : targets) {
        if (cur == t.symbol_va) {
          slots_out.push_back({addr + i, t.hook_va});
          if (t.hits_out != nullptr)
            ++(*t.hits_out);
          ++found;
        }
      }
    }
    off += (aligned_got > 0) ? aligned_got : got;
  }
  return found;
}

size_t collect_got_slots_batch(
    pid_t pid, std::vector<onion::rtld::LoadedModule> &all_modules,
    bool &modules_loaded, uint32_t exclude_handle,
    const std::vector<GotSlotTarget> &targets,
    std::vector<GotSlotPatch> &slots_out, int64_t *enum_ms_out = nullptr) {
  std::vector<GotSlotTarget> active;
  active.reserve(targets.size());
  for (const auto &t : targets) {
    if (t.symbol_va != 0 && t.hook_va != 0)
      active.push_back(t);
  }
  if (active.empty())
    return 0;
  if (!modules_loaded) {
    const auto enum_t0 = std::chrono::steady_clock::now();
    (void)onion::rtld::enumerate_modules(pid, all_modules);
    if (enum_ms_out != nullptr) {
      *enum_ms_out = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - enum_t0)
                         .count();
    }
    modules_loaded = true;
  }

  const CachedDmapReader reader(pid);
  std::vector<uint8_t> buf(kScanChunkBytes);
  size_t hits = 0;

  // Tier 1: RelRo sections (no .bss) + first 512KB of Data sections (.got.plt).
  for (const auto &mod : all_modules) {
    if (mod.handle == exclude_handle)
      continue;
    for (const auto &sec : mod.sections) {
      if (sec.kind == onion::rtld::SectionKind::RelRo) {
        hits += scan_section_range_for_targets(reader, sec.start, sec.length,
                                               active, buf, false, slots_out);
      } else if (sec.kind == onion::rtld::SectionKind::Data) {
        const size_t head_len = std::min(sec.length, kDataHeadScanLimit);
        hits += scan_section_range_for_targets(reader, sec.start, head_len,
                                               active, buf, true, slots_out);
      }
    }
  }
  if (hits > 0)
    return hits;

  // Tier 2: Remainder of Data sections beyond 512KB.
  for (const auto &mod : all_modules) {
    if (mod.handle == exclude_handle)
      continue;
    for (const auto &sec : mod.sections) {
      if (sec.kind == onion::rtld::SectionKind::Data &&
          sec.length > kDataHeadScanLimit) {
        hits += scan_section_range_for_targets(
            reader, sec.start + kDataHeadScanLimit,
            sec.length - kDataHeadScanLimit, active, buf, false, slots_out);
      }
    }
  }
  if (hits > 0)
    return hits;

  // Tier 3: Other non-text sections.
  for (const auto &mod : all_modules) {
    if (mod.handle == exclude_handle)
      continue;
    for (const auto &sec : mod.sections) {
      if (sec.is_text() || sec.is_writable_got_candidate())
        continue;
      hits += scan_section_range_for_targets(reader, sec.start, sec.length,
                                             active, buf, false, slots_out);
    }
  }
  return hits;
}

class ModuleSpace {
public:
  ModuleSpace(pid_t pid, const onion::rtld::LoadedModule &mod) : pid_(pid) {
    const onion::rtld::EhFrameRange &eh = mod.eh_frame;
    if (eh.frame != 0 && eh.frame_size >= 256) {
      eh_base_ = (eh.frame + 15u) & ~15ull;
      const uintptr_t eh_end = eh.frame + eh.frame_size;
      if (eh_end > eh_base_)
        eh_avail_ = static_cast<size_t>(eh_end - eh_base_);
      eh_cursor_ = eh_base_;
    }
    text_alloc_ = onion::rtld::SectionTailAllocator(mod.find_text_section());
  }

  uintptr_t eh_base() const { return eh_base_; }

  uintptr_t allocate(size_t bytes) {
    const size_t aligned = (bytes + 15u) & ~15u;
    if (eh_avail_ >= aligned) {
      const uintptr_t addr = eh_cursor_;
      if (va_mapped_range(pid_, addr, aligned)) {
        eh_cursor_ += aligned;
        eh_avail_ -= aligned;
        mark_allocated_range(addr, aligned);
        return addr;
      }
      eh_avail_ = 0;
    }
    if (text_alloc_.valid()) {
      if (const auto addr = text_alloc_.allocate(aligned);
          addr && va_mapped_range(pid_, *addr, aligned)) {
        mark_allocated_range(*addr, aligned);
        return *addr;
      }
    }
    return 0;
  }

  bool ensure_rwx_all() const {
    for (const auto &r : ranges_) {
      if (mprotect_range(pid_, r.first, r.second, kProtRwx) != 0)
        return false;
    }
    return true;
  }

  bool overlaps_allocated_pages(uintptr_t va, size_t len) const {
    const uintptr_t p_start = page_align_down(va);
    const size_t p_len = page_span_bytes(va, len);
    for (const auto &r : ranges_) {
      const uintptr_t r_start = page_align_down(r.first);
      const size_t r_len = page_span_bytes(r.first, r.second);
      if (ranges_overlap(p_start, p_len, r_start, r_len))
        return true;
    }
    return false;
  }

private:
  void mark_allocated_range(uintptr_t addr, size_t len) {
    ranges_.emplace_back(addr, len);
  }

  pid_t pid_ = -1;
  uintptr_t eh_base_ = 0;
  uintptr_t eh_cursor_ = 0;
  size_t eh_avail_ = 0;
  onion::rtld::SectionTailAllocator text_alloc_{};
  std::vector<std::pair<uintptr_t, size_t>> ranges_;
};

struct GameHookState {
  uint64_t generation = 0;
  uintptr_t stub_va = 0;
  bool vo_hooked = false;
  bool vdec2_hooked = false;
  bool notified_searching = false;
  bool done = false;
};

std::mutex g_state_mutex;
uint32_t g_fw_major = 0;
bool g_initialized = false;
pid_t g_shellcore_pid = -1;
uintptr_t g_shellcore_stub_va = 0;
bool g_shellcore_has_state = false;
bool g_shellcore_enabled = false;
bool g_shellcore_fail_notified = false;
std::unordered_map<pid_t, GameHookState> g_game_hooks;

void notify_shellcore_failure_once(const char *reason) {
  if (g_shellcore_fail_notified)
    return;
  g_shellcore_fail_notified = true;
  onion_notify_debug(/*show_watermark=*/1,
                     "[120hz] SceShellCore patch failed (%s)", reason);
}

bool ensure_shellcore_patch_locked(bool enabled) {
  const uint32_t attr3_off = shellcore_attr3_offset_for_fw(g_fw_major);
  if (attr3_off == 0) {
    LOG_WARN("[120hz] unknown fw_major=0x%X; skipping SceShellCore patch",
             g_fw_major);
    if (enabled)
      notify_shellcore_failure_once("unsupported firmware");
    return false;
  }

  const pid_t pid = find_shellcore_pid();
  if (pid <= 1) {
    LOG_WARN("[120hz] SceShellCore PID not found");
    if (enabled)
      notify_shellcore_failure_once("SceShellCore PID not found");
    return false;
  }

  // Fast path: if already installed in this SceShellCore process, just flip flag.
  if (g_shellcore_pid == pid && g_shellcore_stub_va != 0) {
    uint32_t magic = 0;
    if (read_proc_mem(pid, g_shellcore_stub_va + kShellCoreMagicOffset, &magic,
                      sizeof(magic)) &&
        magic == kShellCoreMagic) {
      const uint32_t flag = enabled ? 1u : 0u;
      if (write_proc_mem(pid, g_shellcore_stub_va + kShellCoreEnabledOffset,
                         &flag, sizeof(flag))) {
        LOG_INFO("[120hz] SceShellCore HFR/VRR %s",
                 enabled ? "enabled" : "disabled");
        if (!g_shellcore_has_state || g_shellcore_enabled != enabled) {
          onion_notify_debug(/*show_watermark=*/1,
                             "[120hz] SceShellCore HFR/VRR %s",
                             enabled ? "enabled" : "disabled");
        }
        g_shellcore_has_state = true;
        g_shellcore_enabled = enabled;
        g_shellcore_fail_notified = false;
        return true;
      }
    }
    g_shellcore_stub_va = 0;
  }

  const auto eboot = onion::rtld::find_eboot_module(pid);
  if (!eboot) {
    LOG_WARN("[120hz] SceShellCore eboot missing for pid=%d",
             static_cast<int>(pid));
    if (enabled)
      notify_shellcore_failure_once("eboot missing");
    return false;
  }

  // Check if an earlier OnionHEN instance already placed the stub in eh_frame.
  const onion::rtld::EhFrameRange &eh = eboot->eh_frame;
  const uintptr_t aligned_eh = eh.frame != 0 ? ((eh.frame + 15u) & ~15ull) : 0;
  if (aligned_eh != 0 && eh.frame_size >= sizeof(kShellCoreStubTemplate) + 16) {
    uint32_t existing_magic = 0;
    if (read_proc_mem(pid, aligned_eh + kShellCoreMagicOffset, &existing_magic,
                      sizeof(existing_magic)) &&
        existing_magic == kShellCoreMagic) {
      g_shellcore_pid = pid;
      g_shellcore_stub_va = aligned_eh;
      const uint32_t flag = enabled ? 1u : 0u;
      if (write_proc_mem(pid, aligned_eh + kShellCoreEnabledOffset, &flag,
                         sizeof(flag))) {
        LOG_INFO("[120hz] reused SceShellCore HFR/VRR hook (%s)",
                 enabled ? "enabled" : "disabled");
        if (!g_shellcore_has_state || g_shellcore_enabled != enabled) {
          onion_notify_debug(/*show_watermark=*/1,
                             "[120hz] SceShellCore HFR/VRR %s (reused)",
                             enabled ? "enabled" : "disabled");
        }
        g_shellcore_has_state = true;
        g_shellcore_enabled = enabled;
        g_shellcore_fail_notified = false;
        return true;
      }
      if (enabled)
        notify_shellcore_failure_once("reused stub write failed");
      return false;
    }
  }

  // Never alter SceShellCore code unless Force 120Hz is actually turned on.
  if (!enabled)
    return true;

  const onion::rtld::ModuleSection *text = eboot->find_text_section();
  if (text == nullptr || text->start == 0 || text->length == 0) {
    LOG_WARN("[120hz] SceShellCore text section unavailable");
    notify_shellcore_failure_once("text unavailable");
    return false;
  }

  const uintptr_t text_start = text->start;
  const size_t text_len = text->length;
  const auto scan_t0 = std::chrono::steady_clock::now();
  uintptr_t call_site = 0;
  bool is_4arg = false;
  const bool found = scan_shellcore_patterns(pid, text_start, text_len,
                                             g_fw_major, call_site, is_4arg);
  const auto scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - scan_t0)
                           .count();
  if (!found || call_site == 0) {
    LOG_WARN("[120hz] SceShellCore getAppInfoFromDB pattern not found "
             "(fw=0x%X scan=%lldms)",
             g_fw_major, static_cast<long long>(scan_ms));
    notify_shellcore_failure_once("getAppInfoFromDB not found");
    return false;
  }

  uint8_t call_insn[5]{};
  if (!read_proc_mem(pid, call_site, call_insn, sizeof(call_insn)) ||
      call_insn[0] != 0xE8u) {
    LOG_WARN("[120hz] unexpected opcode at SceShellCore call site 0x%llx",
             static_cast<unsigned long long>(call_site));
    notify_shellcore_failure_once("unexpected call opcode");
    return false;
  }
  int32_t orig_rel32 = 0;
  std::memcpy(&orig_rel32, call_insn + 1, sizeof(orig_rel32));
  const uintptr_t orig_fn =
      static_cast<uintptr_t>(static_cast<int64_t>(call_site + 5) + orig_rel32);

  ModuleSpace space(pid, *eboot);
  const uintptr_t stub_va = space.allocate(sizeof(kShellCoreStubTemplate));
  if (stub_va == 0) {
    LOG_WARN("[120hz] no executable cave available in SceShellCore");
    notify_shellcore_failure_once("no executable cave");
    return false;
  }

  const int64_t hook_rel64 =
      static_cast<int64_t>(stub_va) - static_cast<int64_t>(call_site + 5);
  if (hook_rel64 < INT32_MIN || hook_rel64 > INT32_MAX) {
    LOG_WARN("[120hz] SceShellCore stub VA out of rel32 range");
    notify_shellcore_failure_once("stub out of rel32 range");
    return false;
  }
  if (!space.ensure_rwx_all() ||
      mprotect_range(pid, call_site, sizeof(call_insn), kProtRwx) != 0) {
    LOG_WARN("[120hz] SceShellCore cave mprotect failed");
    notify_shellcore_failure_once("cave mprotect failed");
    return false;
  }

  std::array<uint8_t, sizeof(kShellCoreStubTemplate)> stub{};
  std::memcpy(stub.data(), kShellCoreStubTemplate, sizeof(kShellCoreStubTemplate));
  const uint64_t orig_fn64 = orig_fn;
  const uint32_t flag_on = 1u;
  const uint32_t is_4arg_u32 = is_4arg ? 1u : 0u;
  std::memcpy(stub.data() + kShellCoreOrigFnOffset, &orig_fn64,
              sizeof(orig_fn64));
  std::memcpy(stub.data() + kShellCoreEnabledOffset, &flag_on, sizeof(flag_on));
  std::memcpy(stub.data() + kShellCoreAttr3Offset, &attr3_off,
              sizeof(attr3_off));
  std::memcpy(stub.data() + kShellCoreIs4ArgOffset, &is_4arg_u32,
              sizeof(is_4arg_u32));

  const int32_t hook_rel32 = static_cast<int32_t>(hook_rel64);
  uint8_t new_call[5] = {0xE8u, 0, 0, 0, 0};
  std::memcpy(new_call + 1, &hook_rel32, sizeof(hook_rel32));

  (void)kill(pid, SIGSTOP);
  const bool wrote_stub = write_proc_mem(pid, stub_va, stub.data(), stub.size());
  const bool wrote_call =
      wrote_stub && write_proc_mem(pid, call_site, new_call, sizeof(new_call));
  if (!space.overlaps_allocated_pages(call_site, sizeof(new_call)))
    (void)mprotect_range(pid, call_site, sizeof(new_call), kProtRx);
  (void)mprotect_range(pid, stub_va, stub.size(), kProtRx);
  (void)kill(pid, SIGCONT);

  if (!wrote_call) {
    LOG_WARN("[120hz] failed writing SceShellCore patch");
    notify_shellcore_failure_once("memory write failed");
    return false;
  }

  g_shellcore_pid = pid;
  g_shellcore_stub_va = stub_va;
  g_shellcore_has_state = true;
  g_shellcore_enabled = true;
  g_shellcore_fail_notified = false;
  LOG_INFO("[120hz] patched SceShellCore HFR/VRR pid=%d call=0x%llx stub=0x%llx "
           "attr3=0x%x 4arg=%d scan=%lldms",
           static_cast<int>(pid), static_cast<unsigned long long>(call_site),
           static_cast<unsigned long long>(stub_va), attr3_off,
           is_4arg ? 1 : 0, static_cast<long long>(scan_ms));
  onion_notify_debug(/*show_watermark=*/1,
                     "[120hz] SceShellCore patched attr3=0x%x 4arg=%d (%lldms)",
                     attr3_off, is_4arg ? 1 : 0,
                     static_cast<long long>(scan_ms));
  return true;
}

enum class GamePatchAttemptResult {
  Done,
  WaitingForModules,
  Failed,
};

GamePatchAttemptResult try_hook_game_process(pid_t pid,
                                             const std::string &title_id,
                                             GameHookState &state) {
  if (pid <= 1 || !onion_proc_is_alive(pid))
    return GamePatchAttemptResult::Failed;

  uint32_t vo_handle = 0;
  if (kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &vo_handle) != 0 ||
      vo_handle == 0) {
    return GamePatchAttemptResult::WaitingForModules;
  }

  const bool ucc = is_nathan_drake_collection(title_id);
  uint32_t vdec2_handle = 0;
  if (ucc)
    (void)kernel_dynlib_handle(pid, "libSceVideodec2.sprx", &vdec2_handle);

  const bool was_vo_hooked = state.vo_hooked;
  if (state.vo_hooked && (!ucc || vdec2_handle == 0))
    return ucc ? GamePatchAttemptResult::WaitingForModules
               : GamePatchAttemptResult::Done;

  auto vo_mod = onion::rtld::find_module_by_handle(pid, vo_handle);
  if (!vo_mod)
    vo_mod = onion::rtld::find_module_by_name(pid, "libSceVideoOut.sprx");
  if (!vo_mod)
    return GamePatchAttemptResult::WaitingForModules;

  const uintptr_t open_va = resolve_module_export(
      pid, vo_handle, &(*vo_mod), "sceVideoOutOpen", "Up36PTk687E");
  const uintptr_t regbuf_va =
      resolve_module_export(pid, vo_handle, &(*vo_mod),
                            "sceVideoOutRegisterBuffers", "w3BY+tAEiQY");
  const uintptr_t regbuf2_va =
      resolve_module_export(pid, vo_handle, &(*vo_mod),
                            "sceVideoOutRegisterBuffers2", "rKBUtgRrtbk");
  const uintptr_t supported_va =
      resolve_module_export(pid, vo_handle, &(*vo_mod),
                            "sceVideoOutIsOutputSupported", "Nv8c-Kb+DUM");
  const uintptr_t configure_va =
      resolve_module_export(pid, vo_handle, &(*vo_mod),
                            "sceVideoOutConfigureOutput", "w0hLuNarQxY");
  const uintptr_t fliprate_va =
      resolve_module_export(pid, vo_handle, &(*vo_mod),
                            "sceVideoOutSetFlipRate", "CBiu4mCE1DA");

  if (open_va == 0 || (regbuf_va == 0 && regbuf2_va == 0) ||
      supported_va == 0 || configure_va == 0) {
    LOG_WARN("[120hz] missing libSceVideoOut exports in pid=%d tid=%s",
             static_cast<int>(pid), title_id.c_str());
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: missing libSceVideoOut exports (pid=%d)",
                       title_id.c_str(), static_cast<int>(pid));
    return GamePatchAttemptResult::Failed;
  }

  ModuleSpace vo_space(pid, *vo_mod);
  const uintptr_t stub_va =
      state.vo_hooked ? state.stub_va
                      : vo_space.allocate(sizeof(kVideoOutStubTemplate));
  if (stub_va == 0) {
    LOG_WARN("[120hz] failed allocating VideoOut stub space in pid=%d",
             static_cast<int>(pid));
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: VideoOut stub alloc failed (pid=%d)",
                       title_id.c_str(), static_cast<int>(pid));
    return GamePatchAttemptResult::Failed;
  }

  if (!state.vo_hooked && !state.notified_searching) {
    state.notified_searching = true;
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: searching VideoOut GOT (pid=%d)...",
                       title_id.c_str(), static_cast<int>(pid));
  }

  const auto got_t0 = std::chrono::steady_clock::now();
  std::vector<onion::rtld::LoadedModule> all_modules;
  bool modules_loaded = false;
  int64_t enum_ms = 0;
  std::vector<GotSlotPatch> vo_got_patches;
  size_t open_hits = 0;
  size_t regbuf_hits = 0;
  size_t regbuf2_hits = 0;
  if (!state.vo_hooked) {
    const std::vector<GotSlotTarget> vo_targets = {
        {open_va, stub_va + kVoHookOpenOffset, &open_hits},
        {regbuf_va, stub_va + kVoHookRegBufOffset, &regbuf_hits},
        {regbuf2_va, stub_va + kVoHookRegBuf2Offset, &regbuf2_hits},
    };
    (void)collect_got_slots_batch(pid, all_modules, modules_loaded, vo_handle,
                                  vo_targets, vo_got_patches, &enum_ms);
    if (vo_got_patches.empty()) {
      LOG_DEBUG("[120hz] no VideoOut GOT slots ready yet in pid=%d tid=%s",
                static_cast<int>(pid), title_id.c_str());
      return GamePatchAttemptResult::WaitingForModules;
    }
    if (!vo_space.ensure_rwx_all()) {
      LOG_WARN("[120hz] VideoOut cave mprotect failed in pid=%d",
               static_cast<int>(pid));
      onion_notify_debug(/*show_watermark=*/1,
                         "[120hz] %s: VideoOut cave mprotect failed (pid=%d)",
                         title_id.c_str(), static_cast<int>(pid));
      return GamePatchAttemptResult::Failed;
    }
  } else if (mprotect_range(pid, stub_va, sizeof(kVideoOutStubTemplate),
                            kProtRwx) != 0) {
    LOG_WARN("[120hz] VideoOut existing stub mprotect failed in pid=%d",
             static_cast<int>(pid));
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: VideoOut stub mprotect failed (pid=%d)",
                       title_id.c_str(), static_cast<int>(pid));
    return GamePatchAttemptResult::Failed;
  }

  std::vector<GotSlotPatch> vdec2_got_patches;
  uintptr_t create_va = 0;
  uintptr_t delete_va = 0;
  if (ucc && vdec2_handle != 0 && fliprate_va != 0 && !state.vdec2_hooked) {
    auto vdec2_mod = onion::rtld::find_module_by_handle(pid, vdec2_handle);
    if (!vdec2_mod)
      vdec2_mod = onion::rtld::find_module_by_name(pid, "libSceVideodec2.sprx");
    if (vdec2_mod) {
      create_va = resolve_module_export(
          pid, vdec2_handle, &(*vdec2_mod), "sceVideodec2CreateDecoder",
          "CNNRoRYd8XI");
      delete_va = resolve_module_export(
          pid, vdec2_handle, &(*vdec2_mod), "sceVideodec2DeleteDecoder",
          "jwImxXRGSKA");
      if (create_va != 0 && delete_va != 0) {
        const std::vector<GotSlotTarget> vdec2_targets = {
            {create_va, stub_va + kVoHookVdecCreateOffset, nullptr},
            {delete_va, stub_va + kVoHookVdecDeleteOffset, nullptr},
        };
        (void)collect_got_slots_batch(pid, all_modules, modules_loaded,
                                      vdec2_handle, vdec2_targets,
                                      vdec2_got_patches);
      }
    }
  }
  const auto got_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - got_t0)
                          .count();

  std::array<uint8_t, sizeof(kVideoOutStubTemplate)> stub{};
  std::memcpy(stub.data(), kVideoOutStubTemplate,
              sizeof(kVideoOutStubTemplate));
  auto write_slot64 = [&stub](size_t offset, uint64_t val) {
    std::memcpy(stub.data() + offset, &val, sizeof(val));
  };
  write_slot64(kVoIsOutputSupportedOffset, supported_va);
  write_slot64(kVoConfigureOutputOffset, configure_va);
  write_slot64(kVoSetFlipRateOffset, fliprate_va);
  write_slot64(kVoOrigOpenOffset, open_va);
  write_slot64(kVoOrigRegBufOffset, regbuf_va);
  write_slot64(kVoOrigRegBuf2Offset, regbuf2_va);
  if (create_va != 0)
    write_slot64(kVoOrigVdecCreateOffset, create_va);
  if (delete_va != 0)
    write_slot64(kVoOrigVdecDeleteOffset, delete_va);

  auto apply_got_patches =
      [pid](const std::vector<GotSlotPatch> &patches) -> bool {
    for (const auto &p : patches) {
      const uint64_t val = p.hook_va;
      (void)mprotect_range(pid, p.slot_va, sizeof(val), kProtRwx);
      if (!write_proc_mem(pid, p.slot_va, &val, sizeof(val)))
        return false;
    }
    return true;
  };

  (void)kill(pid, SIGSTOP);
  bool ok = true;
  if (!state.vo_hooked) {
    ok = write_proc_mem(pid, stub_va, stub.data(), stub.size()) &&
         apply_got_patches(vo_got_patches);
    if (ok) {
      state.stub_va = stub_va;
      state.vo_hooked = true;
    }
  } else if (!vdec2_got_patches.empty()) {
    const uint64_t create64 = create_va;
    const uint64_t delete64 = delete_va;
    ok = write_proc_mem(pid, stub_va + kVoOrigVdecCreateOffset, &create64,
                        sizeof(create64)) &&
         write_proc_mem(pid, stub_va + kVoOrigVdecDeleteOffset, &delete64,
                        sizeof(delete64));
  }
  if (ok && !vdec2_got_patches.empty()) {
    ok = apply_got_patches(vdec2_got_patches);
    if (ok)
      state.vdec2_hooked = true;
  }
  (void)kill(pid, SIGCONT);

  if (!ok) {
    LOG_WARN("[120hz] failed installing VideoOut GOT hooks in pid=%d tid=%s",
             static_cast<int>(pid), title_id.c_str());
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: failed writing GOT hooks (pid=%d)",
                       title_id.c_str(), static_cast<int>(pid));
    return GamePatchAttemptResult::Failed;
  }

  LOG_INFO("[120hz] installed 120Hz VideoOut GOT hooks pid=%d tid=%s "
           "stub=0x%llx open_got=%zu regbuf_got=%zu regbuf2_got=%zu "
           "vdec2_got=%zu enum=%lldms scan=%lldms",
           static_cast<int>(pid), title_id.c_str(),
           static_cast<unsigned long long>(stub_va), open_hits, regbuf_hits,
           regbuf2_hits, vdec2_got_patches.size(),
           static_cast<long long>(enum_ms), static_cast<long long>(got_ms));
  if (!was_vo_hooked) {
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: installed open=%zu regbuf=%zu regbuf2=%zu "
                       "vdec2=%zu (enum=%lldms scan=%lldms)",
                       title_id.c_str(), open_hits, regbuf_hits, regbuf2_hits,
                       vdec2_got_patches.size(),
                       static_cast<long long>(enum_ms),
                       static_cast<long long>(got_ms));
  } else if (!vdec2_got_patches.empty()) {
    onion_notify_debug(/*show_watermark=*/1,
                       "[120hz] %s: installed videodec2=%zu (%lldms)",
                       title_id.c_str(), vdec2_got_patches.size(),
                       static_cast<long long>(got_ms));
  }
  if (ucc && !state.vdec2_hooked)
    return GamePatchAttemptResult::WaitingForModules;
  return GamePatchAttemptResult::Done;
}

} // namespace

void init(uint32_t fw_major, bool unlock_hfr_vrr) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  g_fw_major = fw_major;
  g_initialized = true;
  g_shellcore_fail_notified = false;
  if (unlock_hfr_vrr)
    (void)ensure_shellcore_patch_locked(true);
}

bool sync_settings(bool unlock_hfr_vrr) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  if (!g_initialized)
    return !unlock_hfr_vrr;
  g_shellcore_fail_notified = false;
  if (!unlock_hfr_vrr && g_shellcore_stub_va == 0)
    return true;
  return ensure_shellcore_patch_locked(unlock_hfr_vrr);
}

bool want_game_hooks(std::string_view title_id) {
  if (title_id.empty() || title_id.rfind("NPXS", 0) == 0)
    return false;
  return g_settings.snapshot().force_120hz;
}

bool is_videoout_mapped(pid_t pid) {
  if (pid <= 1)
    return false;
  uint32_t vo_handle = 0;
  return kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &vo_handle) == 0 &&
         vo_handle != 0;
}

onion::target::Force120HzStageResult
apply_game_hooks_locked(pid_t pid, const std::string &title_id,
                        uint64_t generation) {
  if (pid <= 1 || !want_game_hooks(title_id))
    return onion::target::Force120HzStageResult::Done;

  const uint64_t live_gen =
      generation != 0 ? generation : onion_proc_generation(pid);
  GameHookState state{};
  {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    for (auto it = g_game_hooks.begin(); it != g_game_hooks.end();) {
      if (it->first != pid && !onion_proc_is_alive(it->first)) {
        it = g_game_hooks.erase(it);
      } else {
        ++it;
      }
    }
    if (const auto it = g_game_hooks.find(pid); it != g_game_hooks.end()) {
      if (live_gen != 0 && it->second.generation != 0 &&
          it->second.generation != live_gen) {
        g_game_hooks.erase(it);
      } else if (it->second.done) {
        return onion::target::Force120HzStageResult::Done;
      } else {
        state = it->second;
      }
    }
    state.generation = live_gen;
    if (g_initialized && g_settings.snapshot().unlock_hfr_vrr)
      (void)ensure_shellcore_patch_locked(true);
  }

  const GamePatchAttemptResult res =
      try_hook_game_process(pid, title_id, state);
  {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (res == GamePatchAttemptResult::Done ||
        res == GamePatchAttemptResult::Failed) {
      state.done = true;
    }
    if (state.vo_hooked || state.done || state.notified_searching) {
      g_game_hooks[pid] = state;
    }
  }
  if (res == GamePatchAttemptResult::Done)
    return onion::target::Force120HzStageResult::Done;
  if (res == GamePatchAttemptResult::Failed)
    return onion::target::Force120HzStageResult::Failed;
  if (state.vo_hooked && is_nathan_drake_collection(title_id))
    return onion::target::Force120HzStageResult::WaitingForLateModule;
  return onion::target::Force120HzStageResult::WaitingForVideoOut;
}

void on_big_app_exited(pid_t pid) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  g_game_hooks.erase(pid);
}

} // namespace onion::daemon::force_120hz
