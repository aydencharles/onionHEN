/* Copyright (C) 2026 OnionHEN
 *
 * Forced 120Hz output runtime:
 *   1. SceShellCore getAppInfoFromDB hook enabling ATTRIBUTE3.kHFR and
 *      ATTRIBUTE3.kVRR so non-HFR games pass sceVideoOutIsOutputSupported(15).
 *   2. Per-game inline prologue hooks on libSceVideoOut.sprx
 *      (sceVideoOutOpen / sceVideoOutRegisterBuffers) and Uncharted Nathan Drake
 *      Collection cutscene frame-rate fix on libSceVideodec2.sprx.
 *
 * Mechanism and signatures based on ps-patch-system by illusionyy
 * (https://github.com/illusionyy/ps-patch-system).
 */

#include "force_120hz.hpp"
#include "globalconf.hpp"

#include <onion/hde64.h>
#include <onion/log.h>
#include <onion/proc_dmap.h>
#include <onion/proc_query.h>
#include <onion/x64_relocator.h>

#include <hijacker.hpp>

extern "C" {
#include <ps5/kernel.h>
#include <ps5/mdbg.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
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
#include <unordered_set>
#include <vector>

namespace onion::daemon::force_120hz {
namespace {

constexpr int kProtRx = PROT_READ | PROT_EXEC;
constexpr int kProtRwx = PROT_READ | PROT_WRITE | PROT_EXEC;
constexpr uintptr_t kPageMask = 0xFFFull;
constexpr size_t kPageSize = 0x1000u;
constexpr size_t kMinInlineHookBytes = 14;
constexpr size_t kPrologueReadBytes = 32;
constexpr size_t kScanChunkBytes = 8192;

constexpr uint32_t kShellCoreMagic = 0x3032314Fu; // "O120"
constexpr size_t kShellCoreOrigFnOffset = 0x50;
constexpr size_t kShellCoreEnabledOffset = 0x58;
constexpr size_t kShellCoreAttr3Offset = 0x5C;
constexpr size_t kShellCoreIs4ArgOffset = 0x60;
constexpr size_t kShellCoreMagicOffset = 0x64;

constexpr uint32_t kVideoOutMagic = 0x30323156u; // "V120"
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
constexpr size_t kVoMagicOffset = 0x1B0;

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

constexpr uint8_t kVideoOutStubTemplate[436] = {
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

bool va_mapped(pid_t pid, uintptr_t va) {
  if (va == 0)
    return false;
  struct onion_proc_dmap_ctx ctx {};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;
  uint64_t phys = 0;
  return onion_proc_translate(&ctx, va, &phys, nullptr) == 0;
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

uintptr_t scan_proc_pattern(pid_t pid, uintptr_t start, size_t size,
                            const char *pattern_str, size_t hit_offset) {
  std::vector<PatternByte> pattern;
  if (!parse_pattern(pattern_str, pattern) || size < pattern.size())
    return 0;

  const size_t pat_len = pattern.size();
  const size_t step = kScanChunkBytes;
  std::vector<uint8_t> buf(step + pat_len - 1);

  for (size_t off = 0; off + pat_len <= size; off += step) {
    const size_t chunk = std::min(buf.size(), size - off);
    if (chunk < pat_len)
      break;
    if (!read_proc_mem(pid, start + off, buf.data(), chunk))
      continue;
    for (size_t i = 0; i + pat_len <= chunk; ++i) {
      bool matched = true;
      for (size_t j = 0; j < pat_len; ++j) {
        if (!pattern[j].wildcard && buf[i + j] != pattern[j].value) {
          matched = false;
          break;
        }
      }
      if (matched)
        return start + off + i + hit_offset;
    }
  }
  return 0;
}

bool nid_matches(const StringView &name, const char *nid) {
  const size_t want = std::strlen(nid);
  if (name.length() < want)
    return false;
  if (std::memcmp(name.c_str(), nid, want) != 0)
    return false;
  return name.length() == want || name[want] == '#';
}

uintptr_t resolve_module_export(pid_t pid, uint32_t handle,
                                const SharedLib *lib, const char *sym_name,
                                const char *nid) {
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
  if (lib != nullptr && nid != nullptr) {
    RtldMeta *meta = lib->getMetaData();
    if (meta != nullptr) {
      const auto &syms = meta->getSymbolTable();
      const size_t count = syms.length();
      for (size_t i = 0; i < count; ++i) {
        const auto sym = syms[i];
        if (!sym.exported())
          continue;
        if (nid_matches(sym.name(), nid))
          return sym.vaddr();
      }
    }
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

size_t measure_usable_prologue(const uint8_t *code, size_t max_bytes) {
  size_t off = 0;
  while (off < max_bytes) {
    if (code[off] == 0xC3u || code[off] == 0xC2u || code[off] == 0xCCu)
      break;
    hde64s hs{};
    const uint32_t n = hde64_disasm(code + off, &hs);
    if (n == 0 || (hs.flags & F_ERROR))
      break;
    off += n;
  }
  return off;
}

std::string format_hex_bytes(const uint8_t *buf, size_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(n * 3);
  for (size_t i = 0; i < n; ++i) {
    if (i > 0)
      out.push_back(' ');
    out.push_back(kHex[(buf[i] >> 4) & 0xFu]);
    out.push_back(kHex[buf[i] & 0xFu]);
  }
  return out;
}

enum class HookMode {
  None,
  Jmp5,
  Jmp14,
  GotPtr,
};

const char *hook_mode_name(HookMode mode) {
  switch (mode) {
  case HookMode::Jmp5:
    return "jmp5";
  case HookMode::Jmp14:
    return "jmp14";
  case HookMode::GotPtr:
    return "got";
  case HookMode::None:
  default:
    return "none";
  }
}

struct InlineHookSpec {
  const char *name = "";
  uintptr_t fn_va = 0;
  uintptr_t hook_va = 0;
  uintptr_t tramp_va = 0;
  size_t orig_slot_offset = 0;
  HookMode mode = HookMode::None;
  std::array<uint8_t, ONION_X64_TRAMPOLINE_CAPACITY> tramp_bytes{};
  size_t tramp_size = 0;
};

size_t patch_got_pointers_for_symbol(pid_t pid, Hijacker &hijacker,
                                     uint32_t exclude_handle,
                                     uintptr_t symbol_va, uintptr_t hook_va) {
  if (symbol_va == 0 || hook_va == 0)
    return 0;
  size_t patched = 0;
  std::vector<uint8_t> buf(kScanChunkBytes);
  const uint64_t needle = symbol_va;
  const uint64_t replacement = hook_va;

  for (auto lib : hijacker.getLibs()) {
    if (static_cast<uint32_t>(lib->handle()) == exclude_handle)
      continue;
    for (const auto &sec : lib->getSections()) {
      const SectionType t = sec.type();
      if (t != SectionType::DATA && t != SectionType::RELRO)
        continue;
      const uintptr_t sec_start = sec.start();
      const size_t sec_len = sec.sectionLength();
      if (sec_start == 0 || sec_len < sizeof(needle))
        continue;

      for (size_t off = 0; off + sizeof(needle) <= sec_len;
           off += kScanChunkBytes) {
        const size_t chunk = std::min(kScanChunkBytes, sec_len - off);
        if (chunk < sizeof(needle))
          break;
        if (!read_proc_mem(pid, sec_start + off, buf.data(), chunk))
          continue;
        for (size_t i = 0; i + sizeof(needle) <= chunk; i += sizeof(needle)) {
          uint64_t cur = 0;
          std::memcpy(&cur, buf.data() + i, sizeof(cur));
          if (cur != needle)
            continue;
          const uintptr_t slot_va = sec_start + off + i;
          (void)mprotect_range(pid, slot_va, sizeof(replacement), kProtRwx);
          if (write_proc_mem(pid, slot_va, &replacement, sizeof(replacement)))
            ++patched;
        }
      }
    }
  }
  return patched;
}

bool prepare_hook_spec(pid_t pid, Hijacker &hijacker, uint32_t sym_handle,
                       InlineHookSpec &spec) {
  if (spec.fn_va == 0 || spec.hook_va == 0)
    return false;

  if (mprotect_range(pid, spec.fn_va, kPrologueReadBytes, kProtRwx) != 0) {
    LOG_WARN("[120hz] mprotect(RWX) failed for %s @0x%llx errno=%d",
             spec.name, static_cast<unsigned long long>(spec.fn_va), errno);
    return false;
  }

  uint8_t prologue[kPrologueReadBytes]{};
  if (!read_proc_mem(pid, spec.fn_va, prologue, sizeof(prologue))) {
    LOG_WARN("[120hz] failed reading prologue for %s @0x%llx", spec.name,
             static_cast<unsigned long long>(spec.fn_va));
    return false;
  }

  // Already hooked with ff 25 00000000.
  static constexpr uint8_t kAbsJmpPrefix[6] = {0xFF, 0x25, 0, 0, 0, 0};
  if (std::memcmp(prologue, kAbsJmpPrefix, sizeof(kAbsJmpPrefix)) == 0) {
    LOG_WARN("[120hz] %s already appears hooked @0x%llx", spec.name,
             static_cast<unsigned long long>(spec.fn_va));
    return false;
  }

  const size_t usable = measure_usable_prologue(prologue, sizeof(prologue));
  const int64_t rel5 =
      static_cast<int64_t>(spec.hook_va) - static_cast<int64_t>(spec.fn_va + 5);
  const bool rel5_fits = (rel5 >= INT32_MIN && rel5 <= INT32_MAX);

  size_t min_patch = 0;
  if (spec.tramp_va != 0 && usable >= 5 && rel5_fits) {
    min_patch = 5;
    spec.mode = HookMode::Jmp5;
  } else if (spec.tramp_va != 0 && usable >= kMinInlineHookBytes) {
    min_patch = kMinInlineHookBytes;
    spec.mode = HookMode::Jmp14;
  }

  if (min_patch != 0) {
    onion_x64_relocate_result res{};
    if (onion_x64_relocate(prologue, spec.fn_va, spec.tramp_bytes.data(),
                           spec.tramp_va, min_patch, spec.tramp_bytes.size(),
                           &res)) {
      spec.tramp_size = res.trampoline_size;
      return true;
    }
    LOG_WARN("[120hz] relocate failed for %s (%s) err=%s off=%zu bytes=[%s]",
             spec.name, hook_mode_name(spec.mode),
             onion_x64_relocate_error_string(res.error), res.error_offset,
             format_hex_bytes(prologue, 16).c_str());
    spec.mode = HookMode::None;
  } else {
    LOG_WARN("[120hz] %s prologue usable=%zu (<%zu) bytes=[%s]; trying GOT",
             spec.name, usable, rel5_fits ? size_t{5} : kMinInlineHookBytes,
             format_hex_bytes(prologue, 16).c_str());
  }

  const size_t got_hits = patch_got_pointers_for_symbol(
      pid, hijacker, sym_handle, spec.fn_va, spec.hook_va);
  if (got_hits > 0) {
    spec.mode = HookMode::GotPtr;
    spec.tramp_va = spec.fn_va;
    LOG_INFO("[120hz] patched %zu GOT slot(s) for %s", got_hits, spec.name);
    return true;
  }
  return false;
}

class ModuleSpace {
public:
  ModuleSpace(pid_t pid, SharedLib *lib) : pid_(pid), lib_(lib) {
    if (!lib_)
      return;
    const EhFrameInfo eh = lib_->getEhFrameInfo();
    if (eh.frame != 0 && eh.frameSize >= 256) {
      eh_base_ = (eh.frame + 15u) & ~15ull;
      const uintptr_t eh_end = eh.frame + eh.frameSize;
      if (eh_end > eh_base_)
        eh_avail_ = static_cast<size_t>(eh_end - eh_base_);
      eh_cursor_ = eh_base_;
    }
    const SharedLibSection *text = lib_->getTextSection();
    if (text != nullptr)
      text_alloc_ = ProcessMemoryAllocator(text);
  }

  uintptr_t eh_base() const { return eh_base_; }

  uintptr_t allocate(size_t bytes) {
    const size_t aligned = (bytes + 15u) & ~15u;
    if (eh_avail_ >= aligned) {
      const uintptr_t addr = eh_cursor_;
      if (va_mapped(pid_, addr)) {
        eh_cursor_ += aligned;
        eh_avail_ -= aligned;
        mark_allocated_range(addr, aligned);
        return addr;
      }
      eh_avail_ = 0;
    }
    if (text_alloc_ != nullptr) {
      const uintptr_t addr = text_alloc_.allocate(aligned);
      if (va_mapped(pid_, addr)) {
        mark_allocated_range(addr, aligned);
        return addr;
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
  SharedLib *lib_ = nullptr;
  uintptr_t eh_base_ = 0;
  uintptr_t eh_cursor_ = 0;
  size_t eh_avail_ = 0;
  ProcessMemoryAllocator text_alloc_{nullptr};
  std::vector<std::pair<uintptr_t, size_t>> ranges_;
};

std::mutex g_state_mutex;
uint32_t g_fw_major = 0;
bool g_initialized = false;
pid_t g_shellcore_pid = -1;
uintptr_t g_shellcore_stub_va = 0;
std::unordered_set<pid_t> g_hooked_pids;

bool ensure_shellcore_patch_locked(bool enabled) {
  const uint32_t attr3_off = shellcore_attr3_offset_for_fw(g_fw_major);
  if (attr3_off == 0) {
    LOG_WARN("[120hz] unknown fw_major=0x%X; skipping SceShellCore patch",
             g_fw_major);
    return false;
  }

  const pid_t pid = find_shellcore_pid();
  if (pid <= 1) {
    LOG_WARN("[120hz] SceShellCore PID not found");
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
        return true;
      }
    }
    g_shellcore_stub_va = 0;
  }

  auto hijacker = Hijacker::getHijacker(pid);
  if (hijacker == nullptr) {
    LOG_WARN("[120hz] failed to hijack SceShellCore pid=%d",
             static_cast<int>(pid));
    return false;
  }
  SharedLib *eboot = hijacker->getEboot();
  if (eboot == nullptr) {
    LOG_WARN("[120hz] SceShellCore eboot missing");
    return false;
  }

  // Check if an earlier OnionHEN instance already placed the stub in eh_frame.
  const EhFrameInfo eh = eboot->getEhFrameInfo();
  const uintptr_t aligned_eh = eh.frame != 0 ? ((eh.frame + 15u) & ~15ull) : 0;
  if (aligned_eh != 0 && eh.frameSize >= sizeof(kShellCoreStubTemplate) + 16) {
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
        return true;
      }
      return false;
    }
  }

  // Never alter SceShellCore code unless Force 120Hz is actually turned on.
  if (!enabled)
    return true;

  const SharedLibSection *text = eboot->getTextSection();
  if (text == nullptr || text->start() == 0 || text->sectionLength() == 0) {
    LOG_WARN("[120hz] SceShellCore text section unavailable");
    return false;
  }

  const uintptr_t text_start = text->start();
  const size_t text_len = text->sectionLength();
  if (mprotect_range(pid, text_start, text_len, kProtRwx) != 0) {
    LOG_WARN("[120hz] SceShellCore mprotect(RWX) failed errno=%d", errno);
    return false;
  }

  uintptr_t call_site = 0;
  bool is_4arg = false;
  for (const auto &entry : kPs5ShellCorePatterns) {
    call_site = scan_proc_pattern(pid, text_start, text_len, entry.pattern,
                                  entry.offset);
    if (call_site != 0) {
      is_4arg = entry.is_4arg;
      break;
    }
  }
  if (call_site == 0) {
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
    LOG_WARN("[120hz] SceShellCore getAppInfoFromDB pattern not found (fw=0x%X)",
             g_fw_major);
    return false;
  }

  uint8_t call_insn[5]{};
  if (!read_proc_mem(pid, call_site, call_insn, sizeof(call_insn)) ||
      call_insn[0] != 0xE8u) {
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
    LOG_WARN("[120hz] unexpected opcode at SceShellCore call site 0x%llx",
             static_cast<unsigned long long>(call_site));
    return false;
  }
  int32_t orig_rel32 = 0;
  std::memcpy(&orig_rel32, call_insn + 1, sizeof(orig_rel32));
  const uintptr_t orig_fn =
      static_cast<uintptr_t>(static_cast<int64_t>(call_site + 5) + orig_rel32);

  ModuleSpace space(pid, eboot);
  const uintptr_t stub_va = space.allocate(sizeof(kShellCoreStubTemplate));
  if (stub_va == 0) {
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
    LOG_WARN("[120hz] no executable cave available in SceShellCore");
    return false;
  }

  const int64_t hook_rel64 =
      static_cast<int64_t>(stub_va) - static_cast<int64_t>(call_site + 5);
  if (hook_rel64 < INT32_MIN || hook_rel64 > INT32_MAX) {
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
    LOG_WARN("[120hz] SceShellCore stub VA out of rel32 range");
    return false;
  }
  if (!space.ensure_rwx_all()) {
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
    LOG_WARN("[120hz] SceShellCore cave mprotect failed");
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
  if (!space.overlaps_allocated_pages(text_start, text_len))
    (void)mprotect_range(pid, text_start, text_len, kProtRx);
  (void)mprotect_range(pid, stub_va, stub.size(), kProtRx);
  (void)kill(pid, SIGCONT);

  if (!wrote_call) {
    LOG_WARN("[120hz] failed writing SceShellCore patch");
    return false;
  }

  g_shellcore_pid = pid;
  g_shellcore_stub_va = stub_va;
  LOG_INFO("[120hz] patched SceShellCore HFR/VRR pid=%d call=0x%llx stub=0x%llx "
           "attr3=0x%x 4arg=%d",
           static_cast<int>(pid), static_cast<unsigned long long>(call_site),
           static_cast<unsigned long long>(stub_va), attr3_off,
           is_4arg ? 1 : 0);
  return true;
}

enum class GamePatchAttemptResult {
  Done,
  WaitingForModules,
  Failed,
};

GamePatchAttemptResult try_hook_game_process(pid_t pid,
                                             const std::string &title_id) {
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

  auto hijacker = Hijacker::getHijacker(pid);
  if (hijacker == nullptr)
    return GamePatchAttemptResult::WaitingForModules;

  UniquePtr<SharedLib> vo_lib = hijacker->getLib(static_cast<int>(vo_handle));
  if (vo_lib == nullptr)
    vo_lib = hijacker->getLib("libSceVideoOut.sprx");
  if (vo_lib == nullptr)
    return GamePatchAttemptResult::WaitingForModules;

  // Guard against double-patching VideoOut; if UCC Videodec2 appears later,
  // still attach Videodec2 hooks to the already-placed stub.
  uintptr_t existing_stub_va = 0;
  const EhFrameInfo vo_eh = vo_lib->getEhFrameInfo();
  const uintptr_t aligned_vo_eh =
      vo_eh.frame != 0 ? ((vo_eh.frame + 15u) & ~15ull) : 0;
  if (aligned_vo_eh != 0 && vo_eh.frameSize >= sizeof(kVideoOutStubTemplate)) {
    uint32_t magic = 0;
    if (read_proc_mem(pid, aligned_vo_eh + kVoMagicOffset, &magic,
                      sizeof(magic)) &&
        magic == kVideoOutMagic) {
      existing_stub_va = aligned_vo_eh;
    }
  }
  if (existing_stub_va != 0 && (!ucc || vdec2_handle == 0))
    return ucc ? GamePatchAttemptResult::WaitingForModules
               : GamePatchAttemptResult::Done;

  const uintptr_t open_va = resolve_module_export(
      pid, vo_handle, vo_lib.get(), "sceVideoOutOpen", "Up36PTk687E");
  const uintptr_t regbuf_va =
      resolve_module_export(pid, vo_handle, vo_lib.get(),
                            "sceVideoOutRegisterBuffers", "w3BY+tAEiQY");
  const uintptr_t supported_va =
      resolve_module_export(pid, vo_handle, vo_lib.get(),
                            "sceVideoOutIsOutputSupported", "Nv8c-Kb+DUM");
  const uintptr_t configure_va =
      resolve_module_export(pid, vo_handle, vo_lib.get(),
                            "sceVideoOutConfigureOutput", "w0hLuNarQxY");
  const uintptr_t fliprate_va =
      resolve_module_export(pid, vo_handle, vo_lib.get(),
                            "sceVideoOutSetFlipRate", "CBiu4mCE1DA");

  if (open_va == 0 || regbuf_va == 0 || supported_va == 0 ||
      configure_va == 0) {
    LOG_WARN("[120hz] missing libSceVideoOut exports in pid=%d tid=%s",
             static_cast<int>(pid), title_id.c_str());
    return GamePatchAttemptResult::Failed;
  }

  ModuleSpace vo_space(pid, vo_lib.get());
  const uintptr_t stub_va =
      existing_stub_va != 0 ? existing_stub_va
                            : vo_space.allocate(sizeof(kVideoOutStubTemplate));
  if (stub_va == 0) {
    LOG_WARN("[120hz] failed allocating VideoOut stub space in pid=%d",
             static_cast<int>(pid));
    return GamePatchAttemptResult::Failed;
  }

  std::vector<InlineHookSpec> vo_hooks;
  HookMode open_mode = HookMode::None;
  HookMode regbuf_mode = HookMode::None;
  if (existing_stub_va == 0) {
    InlineHookSpec open_hook{};
    open_hook.name = "sceVideoOutOpen";
    open_hook.fn_va = open_va;
    open_hook.hook_va = stub_va + kVoHookOpenOffset;
    open_hook.tramp_va = vo_space.allocate(ONION_X64_TRAMPOLINE_CAPACITY);
    open_hook.orig_slot_offset = kVoOrigOpenOffset;
    if (prepare_hook_spec(pid, *hijacker, vo_handle, open_hook)) {
      open_mode = open_hook.mode;
      vo_hooks.push_back(open_hook);
    }

    InlineHookSpec regbuf_hook{};
    regbuf_hook.name = "sceVideoOutRegisterBuffers";
    regbuf_hook.fn_va = regbuf_va;
    regbuf_hook.hook_va = stub_va + kVoHookRegBufOffset;
    regbuf_hook.tramp_va = vo_space.allocate(ONION_X64_TRAMPOLINE_CAPACITY);
    regbuf_hook.orig_slot_offset = kVoOrigRegBufOffset;
    if (prepare_hook_spec(pid, *hijacker, vo_handle, regbuf_hook)) {
      regbuf_mode = regbuf_hook.mode;
      vo_hooks.push_back(regbuf_hook);
    }

    if (vo_hooks.empty()) {
      LOG_WARN("[120hz] no VideoOut hooks could be prepared in pid=%d tid=%s",
               static_cast<int>(pid), title_id.c_str());
      return GamePatchAttemptResult::Failed;
    }

    if (!vo_space.ensure_rwx_all()) {
      LOG_WARN("[120hz] VideoOut cave mprotect failed in pid=%d",
               static_cast<int>(pid));
      return GamePatchAttemptResult::Failed;
    }
  }

  UniquePtr<SharedLib> vdec2_lib = nullptr;
  std::unique_ptr<ModuleSpace> vdec2_space;
  std::vector<InlineHookSpec> vdec2_hooks;
  if (ucc && vdec2_handle != 0 && fliprate_va != 0) {
    vdec2_lib = hijacker->getLib(static_cast<int>(vdec2_handle));
    if (vdec2_lib == nullptr)
      vdec2_lib = hijacker->getLib("libSceVideodec2.sprx");
    if (vdec2_lib != nullptr) {
      const uintptr_t create_va = resolve_module_export(
          pid, vdec2_handle, vdec2_lib.get(), "sceVideodec2CreateDecoder",
          "CNNRoRYd8XI");
      const uintptr_t delete_va = resolve_module_export(
          pid, vdec2_handle, vdec2_lib.get(), "sceVideodec2DeleteDecoder",
          "jwImxXRGSKA");
      if (create_va != 0 && delete_va != 0) {
        vdec2_space = std::make_unique<ModuleSpace>(pid, vdec2_lib.get());
        InlineHookSpec create_hook{};
        create_hook.name = "sceVideodec2CreateDecoder";
        create_hook.fn_va = create_va;
        create_hook.hook_va = stub_va + kVoHookVdecCreateOffset;
        create_hook.tramp_va =
            vdec2_space->allocate(ONION_X64_TRAMPOLINE_CAPACITY);
        create_hook.orig_slot_offset = kVoOrigVdecCreateOffset;

        InlineHookSpec delete_hook{};
        delete_hook.name = "sceVideodec2DeleteDecoder";
        delete_hook.fn_va = delete_va;
        delete_hook.hook_va = stub_va + kVoHookVdecDeleteOffset;
        delete_hook.tramp_va =
            vdec2_space->allocate(ONION_X64_TRAMPOLINE_CAPACITY);
        delete_hook.orig_slot_offset = kVoOrigVdecDeleteOffset;

        if (prepare_hook_spec(pid, *hijacker, vdec2_handle, create_hook) &&
            prepare_hook_spec(pid, *hijacker, vdec2_handle, delete_hook) &&
            vdec2_space->ensure_rwx_all()) {
          vdec2_hooks.push_back(create_hook);
          vdec2_hooks.push_back(delete_hook);
        }
      }
    }
  }

  std::array<uint8_t, sizeof(kVideoOutStubTemplate)> stub{};
  std::memcpy(stub.data(), kVideoOutStubTemplate,
              sizeof(kVideoOutStubTemplate));
  auto write_slot64 = [&stub](size_t offset, uint64_t val) {
    std::memcpy(stub.data() + offset, &val, sizeof(val));
  };
  write_slot64(kVoIsOutputSupportedOffset, supported_va);
  write_slot64(kVoConfigureOutputOffset, configure_va);
  write_slot64(kVoSetFlipRateOffset, fliprate_va);
  for (const auto &h : vo_hooks)
    write_slot64(h.orig_slot_offset, h.tramp_va);
  for (const auto &h : vdec2_hooks)
    write_slot64(h.orig_slot_offset, h.tramp_va);

  auto emit_trampolines_and_detours =
      [pid](const std::vector<InlineHookSpec> &hooks,
            const ModuleSpace &space) -> bool {
    for (const auto &h : hooks) {
      if (h.mode != HookMode::GotPtr &&
          !write_proc_mem(pid, h.tramp_va, h.tramp_bytes.data(), h.tramp_size))
        return false;
    }
    for (const auto &h : hooks) {
      if (h.mode == HookMode::Jmp5) {
        const int32_t rel32 = static_cast<int32_t>(
            static_cast<int64_t>(h.hook_va) -
            static_cast<int64_t>(h.fn_va + 5));
        uint8_t patch[5] = {0xE9u, 0, 0, 0, 0};
        std::memcpy(patch + 1, &rel32, sizeof(rel32));
        if (!write_proc_mem(pid, h.fn_va, patch, sizeof(patch)))
          return false;
        if (!space.overlaps_allocated_pages(h.fn_va, sizeof(patch)))
          (void)mprotect_range(pid, h.fn_va, sizeof(patch), kProtRx);
      } else if (h.mode == HookMode::Jmp14) {
        uint8_t patch[kMinInlineHookBytes] = {0xFF, 0x25, 0, 0, 0, 0};
        const uint64_t target = h.hook_va;
        std::memcpy(patch + 6, &target, sizeof(target));
        if (!write_proc_mem(pid, h.fn_va, patch, sizeof(patch)))
          return false;
        if (!space.overlaps_allocated_pages(h.fn_va, sizeof(patch)))
          (void)mprotect_range(pid, h.fn_va, sizeof(patch), kProtRx);
      }
    }
    return true;
  };

  (void)kill(pid, SIGSTOP);
  bool ok = true;
  if (existing_stub_va == 0) {
    ok = write_proc_mem(pid, stub_va, stub.data(), stub.size()) &&
         emit_trampolines_and_detours(vo_hooks, vo_space);
  } else {
    for (const auto &h : vdec2_hooks) {
      const uint64_t val = h.tramp_va;
      ok = ok && write_proc_mem(pid, stub_va + h.orig_slot_offset, &val,
                                sizeof(val));
    }
  }
  if (ok && vdec2_space != nullptr && !vdec2_hooks.empty())
    ok = emit_trampolines_and_detours(vdec2_hooks, *vdec2_space);
  (void)kill(pid, SIGCONT);

  if (!ok) {
    LOG_WARN("[120hz] failed installing VideoOut hooks in pid=%d tid=%s",
             static_cast<int>(pid), title_id.c_str());
    return GamePatchAttemptResult::Failed;
  }

  LOG_INFO("[120hz] installed 120Hz VideoOut hooks pid=%d tid=%s stub=0x%llx "
           "open=%s regbuf=%s vdec2=%zu",
           static_cast<int>(pid), title_id.c_str(),
           static_cast<unsigned long long>(stub_va), hook_mode_name(open_mode),
           hook_mode_name(regbuf_mode), vdec2_hooks.size());
  if (ucc && vdec2_hooks.empty())
    return GamePatchAttemptResult::WaitingForModules;
  return GamePatchAttemptResult::Done;
}

struct RetryHookJob {
  pid_t pid;
  std::string title_id;
};

void *retry_hook_worker(void *arg) {
  std::unique_ptr<RetryHookJob> job(static_cast<RetryHookJob *>(arg));
  constexpr int kMaxAttempts = 60;
  constexpr useconds_t kIntervalUs = 25 * 1000;
  for (int i = 0; i < kMaxAttempts; ++i) {
    if (!g_settings.snapshot().force_120hz || !onion_proc_is_alive(job->pid))
      return nullptr;
    const GamePatchAttemptResult res =
        try_hook_game_process(job->pid, job->title_id);
    if (res != GamePatchAttemptResult::WaitingForModules)
      return nullptr;
    usleep(kIntervalUs);
  }
  LOG_WARN("[120hz] timed out waiting for libSceVideoOut.sprx pid=%d tid=%s",
           static_cast<int>(job->pid), job->title_id.c_str());
  return nullptr;
}

} // namespace

void init(uint32_t fw_major, bool enabled) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  g_fw_major = fw_major;
  g_initialized = true;
  if (enabled)
    (void)ensure_shellcore_patch_locked(true);
}

void sync_settings(bool enabled) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  if (!g_initialized)
    return;
  if (!enabled && g_shellcore_stub_va == 0)
    return;
  (void)ensure_shellcore_patch_locked(enabled);
}

void on_big_app_started(pid_t pid, const std::string &title_id) {
  if (pid <= 1 || title_id.empty())
    return;
  if (title_id.rfind("NPXS", 0) == 0)
    return;
  if (!g_settings.snapshot().force_120hz)
    return;

  {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (!g_hooked_pids.insert(pid).second)
      return;
    if (g_initialized)
      (void)ensure_shellcore_patch_locked(true);
  }

  const GamePatchAttemptResult res = try_hook_game_process(pid, title_id);
  if (res == GamePatchAttemptResult::WaitingForModules) {
    auto *job = new RetryHookJob{pid, title_id};
    pthread_t thr{};
    if (pthread_create(&thr, nullptr, retry_hook_worker, job) == 0) {
      (void)pthread_detach(thr);
    } else {
      delete job;
    }
  }
}

void on_big_app_exited(pid_t pid) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  g_hooked_pids.erase(pid);
}

} // namespace onion::daemon::force_120hz
