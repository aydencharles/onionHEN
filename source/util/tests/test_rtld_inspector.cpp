/* Host unit tests for onion::rtld bounds-checked metadata inspector. */
#include "test_harness.h"

#include <onion/rtld_inspector.hpp>

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {

using onion::rtld::IRuntimeMetaReader;
using onion::rtld::LoadedModule;
using onion::rtld::ModuleSection;
using onion::rtld::SectionKind;
using onion::rtld::SectionTailAllocator;

class FakeMetaReader final : public IRuntimeMetaReader {
public:
  std::optional<uintptr_t> allproc_head;
  std::optional<size_t> pid_offset = 0xbc;
  std::map<pid_t, uintptr_t> procs;
  std::map<uintptr_t, uint8_t> mem;
  mutable size_t invalid_reads = 0;

  void write_bytes(uintptr_t addr, const void *src, size_t len) {
    const auto *p = static_cast<const uint8_t *>(src);
    for (size_t i = 0; i < len; ++i)
      mem[addr + i] = p[i];
  }

  template <typename T> void write_val(uintptr_t addr, T val) {
    write_bytes(addr, &val, sizeof(T));
  }

  void write_cstr(uintptr_t addr, const char *s) {
    write_bytes(addr, s, std::strlen(s) + 1);
  }

  void ensure_zero_range(uintptr_t addr, size_t len) {
    for (size_t i = 0; i < len; ++i) {
      if (mem.find(addr + i) == mem.end())
        mem[addr + i] = 0;
    }
  }

  std::optional<uintptr_t> lookup_proc(pid_t pid) const override {
    auto it = procs.find(pid);
    if (it == procs.end())
      return std::nullopt;
    if (it->second == 0 || it->second == static_cast<uintptr_t>(-1))
      return std::nullopt;
    return it->second;
  }

  std::optional<uintptr_t> allproc_list_head() const override {
    if (!allproc_head || *allproc_head == 0 ||
        *allproc_head == static_cast<uintptr_t>(-1)) {
      return std::nullopt;
    }
    return allproc_head;
  }

  std::optional<size_t> proc_pid_field_offset() const override {
    return pid_offset;
  }

  bool read_meta(uintptr_t addr, void *dst, size_t len) const override {
    if (addr == 0 || addr == static_cast<uintptr_t>(-1) || dst == nullptr ||
        len == 0) {
      ++invalid_reads;
      return false;
    }
    auto *out = static_cast<uint8_t *>(dst);
    for (size_t i = 0; i < len; ++i) {
      auto it = mem.find(addr + i);
      if (it == mem.end())
        return false;
      out[i] = it->second;
    }
    return true;
  }
};

struct RawElf64Sym {
  uint32_t st_name;
  uint8_t st_info;
  uint8_t st_other;
  uint16_t st_shndx;
  uint64_t st_value;
  uint64_t st_size;
};

int test_rejects_null_and_minus_one_sentinels(void) {
  FakeMetaReader reader;
  std::vector<pid_t> pids;

  /* Unresolved / sentinel -1 allproc must fail cleanly without reading -1. */
  reader.allproc_head = static_cast<uintptr_t>(-1);
  TEST_ASSERT_TRUE(!onion::rtld::enumerate_pids(pids, &reader));
  TEST_ASSERT_EQ_U64(0, reader.invalid_reads);

  /* Proc lookup returning sentinel -1 or p_dynlib == -1 must return nullopt. */
  reader.procs[100] = static_cast<uintptr_t>(-1);
  TEST_ASSERT_TRUE(!onion::rtld::find_eboot_module(100, &reader).has_value());

  constexpr uintptr_t kProcAddr = 0xFFFF800000100000ULL;
  reader.procs[101] = kProcAddr;
  reader.write_val<uintptr_t>(kProcAddr + 0x3e8, static_cast<uintptr_t>(-1));
  TEST_ASSERT_TRUE(!onion::rtld::find_eboot_module(101, &reader).has_value());
  TEST_ASSERT_EQ_U64(0, reader.invalid_reads);
  return 0;
}

int test_breaks_cycles_in_proc_and_module_lists(void) {
  FakeMetaReader reader;
  constexpr uintptr_t kAllproc = 0x1000;
  constexpr uintptr_t kProcA = 0x2000;
  constexpr uintptr_t kProcB = 0x3000;

  reader.allproc_head = kAllproc;
  reader.write_val<uintptr_t>(kAllproc, kProcA);
  /* Cycle: kProcA -> kProcB -> kProcA */
  reader.write_val<uintptr_t>(kProcA, kProcB);
  reader.write_val<int32_t>(kProcA + *reader.pid_offset, 42);
  reader.write_val<uintptr_t>(kProcB, kProcA);
  reader.write_val<int32_t>(kProcB + *reader.pid_offset, 77);

  std::vector<pid_t> pids;
  TEST_ASSERT_TRUE(onion::rtld::enumerate_pids(pids, &reader));
  TEST_ASSERT_EQ_U64(2, pids.size());
  TEST_ASSERT_EQ_INT(42, pids[0]);
  TEST_ASSERT_EQ_INT(77, pids[1]);

  /* Cyclic module list: mod0 -> mod1 -> mod0 */
  constexpr uintptr_t kDynlibTbl = 0x4000;
  constexpr uintptr_t kMod0 = 0x5000;
  constexpr uintptr_t kMod1 = 0x6000;
  constexpr uintptr_t kPath0 = 0x7000;
  constexpr uintptr_t kPath1 = 0x7100;

  reader.procs[42] = kProcA;
  reader.write_val<uintptr_t>(kProcA + 0x3e8, kDynlibTbl);
  reader.write_val<uintptr_t>(kDynlibTbl, kMod0);

  reader.ensure_zero_range(kMod0, 0x180);
  reader.write_val<uintptr_t>(kMod0 + 0x00, kMod1);
  reader.write_val<uintptr_t>(kMod0 + 0x08, kPath0);
  reader.write_val<uint32_t>(kMod0 + 0x28, 0u);
  reader.write_val<uintptr_t>(kMod0 + 0x30, 0x400000ULL);
  reader.write_cstr(kPath0, "/app0/eboot.bin");

  reader.ensure_zero_range(kMod1, 0x180);
  reader.write_val<uintptr_t>(kMod1 + 0x00, kMod0); /* cycle back to head */
  reader.write_val<uintptr_t>(kMod1 + 0x08, kPath1);
  reader.write_val<uint32_t>(kMod1 + 0x28, 9u);
  reader.write_val<uintptr_t>(kMod1 + 0x30, 0x800000ULL);
  reader.write_cstr(kPath1, "/system_ex/common_ex/lib/libSceVideoOut.sprx");

  std::vector<LoadedModule> mods;
  TEST_ASSERT_TRUE(onion::rtld::enumerate_modules(42, mods, &reader));
  TEST_ASSERT_EQ_U64(2, mods.size());
  TEST_ASSERT_TRUE(!onion::rtld::find_module_by_handle(42, 999, &reader).has_value());
  const auto by_handle = onion::rtld::find_module_by_handle(42, 9, &reader);
  TEST_ASSERT_TRUE(by_handle.has_value());
  /* Keep the basename alive across TEST_ASSERT_STREQ. libstdc++ SSO is 15
   * bytes, so this 19-byte name is freed before strcmp on Linux. */
  const std::string base(by_handle->basename());
  TEST_ASSERT_STREQ("libSceVideoOut.sprx", base.c_str());
  return 0;
}

int test_sections_ehframe_and_tail_allocator(void) {
  FakeMetaReader reader;
  constexpr uintptr_t kProc = 0x10000;
  constexpr uintptr_t kDynlibTbl = 0x11000;
  constexpr uintptr_t kMod = 0x12000;
  constexpr uintptr_t kPath = 0x13000;
  constexpr uintptr_t kSecArr = 0x14000;
  constexpr uintptr_t kTypeText = 0x15000;
  constexpr uintptr_t kTypeRelRo = 0x15020;
  constexpr uintptr_t kTypeData = 0x15040;

  reader.procs[55] = kProc;
  reader.write_val<uintptr_t>(kProc + 0x3e8, kDynlibTbl);
  reader.write_val<uintptr_t>(kDynlibTbl, kMod);

  reader.ensure_zero_range(kMod, 0x180);
  reader.write_val<uintptr_t>(kMod + 0x08, kPath);
  reader.write_val<uint32_t>(kMod + 0x28, 3u);
  reader.write_val<uintptr_t>(kMod + 0x30, 0x2000000ULL);
  reader.write_val<uintptr_t>(kMod + 0x40, kSecArr);
  reader.write_val<size_t>(kMod + 0x48, 3u);
  reader.write_val<uintptr_t>(kMod + 0x108, 0x2005000ULL);
  reader.write_val<size_t>(kMod + 0x110, 0x400u);
  reader.write_cstr(kPath, "/system/common/lib/libSceGnmDriver.sprx");

  reader.write_val<uint32_t>(kTypeText + 0x08,
                             static_cast<uint32_t>(SectionKind::XoText));
  reader.write_val<uint32_t>(kTypeRelRo + 0x08,
                             static_cast<uint32_t>(SectionKind::RelRo));
  reader.write_val<uint32_t>(kTypeData + 0x08,
                             static_cast<uint32_t>(SectionKind::Data));

  /* 3 section entries x 0x18 bytes */
  reader.write_val<uintptr_t>(kSecArr + 0x00, kTypeText);
  reader.write_val<uintptr_t>(kSecArr + 0x08, 0x2000000ULL);
  reader.write_val<size_t>(kSecArr + 0x10, 0x30u);

  reader.write_val<uintptr_t>(kSecArr + 0x18, kTypeRelRo);
  reader.write_val<uintptr_t>(kSecArr + 0x20, 0x2010000ULL);
  reader.write_val<size_t>(kSecArr + 0x28, 0x100u);

  reader.write_val<uintptr_t>(kSecArr + 0x30, kTypeData);
  reader.write_val<uintptr_t>(kSecArr + 0x38, 0x2020000ULL);
  reader.write_val<size_t>(kSecArr + 0x40, 0x20u);

  const auto by_short =
      onion::rtld::find_module_by_name(55, "libSceGnmDriver", false, &reader);
  TEST_ASSERT_TRUE(by_short.has_value());
  const auto by_substr =
      onion::rtld::find_module_by_name(55, "gnmdriver", true, &reader);
  TEST_ASSERT_TRUE(by_substr.has_value());

  TEST_ASSERT_EQ_U64(0x2005000ULL, by_substr->eh_frame.frame);
  TEST_ASSERT_EQ_U64(0x400u, by_substr->eh_frame.frame_size);
  TEST_ASSERT_EQ_U64(3u, by_substr->sections.size());
  TEST_ASSERT_TRUE(!by_substr->sections[0].is_writable_got_candidate());
  TEST_ASSERT_TRUE(by_substr->sections[1].is_writable_got_candidate());
  TEST_ASSERT_TRUE(by_substr->sections[2].is_writable_got_candidate());

  const ModuleSection *text = by_substr->find_text_section();
  TEST_ASSERT_TRUE(text != nullptr);
  SectionTailAllocator alloc(text); /* start=0x2000000, len=0x30 (48 bytes) */
  const auto a1 = alloc.allocate(20); /* aligns up to 32 -> 0x2000010 */
  TEST_ASSERT_TRUE(a1.has_value());
  TEST_ASSERT_EQ_U64(0x2000010ULL, *a1);

  /* Remaining is 16 bytes; requesting 17 bytes must return nullopt, not underflow! */
  TEST_ASSERT_TRUE(!alloc.allocate(17).has_value());

  /* Requesting <= 16 bytes succeeds and consumes the remaining tail. */
  const auto a2 = alloc.allocate(8);
  TEST_ASSERT_TRUE(a2.has_value());
  TEST_ASSERT_EQ_U64(0x2000000ULL, *a2);
  TEST_ASSERT_TRUE(!alloc.allocate(1).has_value());
  return 0;
}

int test_resolves_nid_and_bounds_checks_strtab(void) {
  FakeMetaReader reader;
  LoadedModule mod;
  mod.image_base = 0x5000000ULL;
  mod.meta_addr = 0x30000ULL;

  constexpr uintptr_t kSymtab = 0x31000ULL;
  constexpr uintptr_t kStrtab = 0x32000ULL;

  /* Build string table WITHOUT trailing NUL on last entry to verify bounds guard. */
  const char raw_strtab[] =
      "\0Up36PTk687E_extra\0Up36PTk687E\0Ga6r7H6Y0RI#F#A\0unterminated";
  /* Exclude the implicit C-string NUL so the final token is intentionally unterminated. */
  const size_t strtab_len = sizeof(raw_strtab) - 1;
  reader.write_bytes(kStrtab, raw_strtab, strtab_len);

  const RawElf64Sym syms[5] = {
      /* [0] prefix trap: must NOT match Up36PTk687E */
      {1u, 0x12u, 0, 1, 0x1110ULL, 16},
      /* [1] undefined import (st_shndx == 0): must be ignored */
      {19u, 0x12u, 0, 0, 0x2220ULL, 16},
      /* [2] out-of-bounds st_name: must be ignored safely */
      {9999u, 0x12u, 0, 1, 0x3330ULL, 16},
      /* [3] exact NID export */
      {19u, 0x12u, 0, 1, 0x4440ULL, 16},
      /* [4] BC tagged NID export (<nid>#F#A) */
      {31u, 0x22u, 0, 1, 0x5550ULL, 16},
  };
  reader.write_bytes(kSymtab, syms, sizeof(syms));

  reader.ensure_zero_range(mod.meta_addr, 0x48);
  reader.write_val<uintptr_t>(mod.meta_addr + 0x28, kSymtab);
  reader.write_val<size_t>(mod.meta_addr + 0x30, sizeof(syms));
  reader.write_val<uintptr_t>(mod.meta_addr + 0x38, kStrtab);
  reader.write_val<size_t>(mod.meta_addr + 0x40, strtab_len);

  const auto exact = onion::rtld::resolve_export_by_nid(mod, "Up36PTk687E", &reader);
  TEST_ASSERT_TRUE(exact.has_value());
  TEST_ASSERT_EQ_U64(0x5004440ULL, *exact);

  const auto bc_tagged =
      onion::rtld::resolve_export_by_nid(mod, "Ga6r7H6Y0RI", &reader);
  TEST_ASSERT_TRUE(bc_tagged.has_value());
  TEST_ASSERT_EQ_U64(0x5005550ULL, *bc_tagged);

  TEST_ASSERT_TRUE(
      !onion::rtld::resolve_export_by_nid(mod, "MissingNid0", &reader).has_value());
  return 0;
}

} // namespace

extern "C" int test_rtld_inspector_suite(void) {
  int failures = 0;
  failures += onion_test_run("rtld_inspector.rejects_null_and_minus_one_sentinels",
                             test_rejects_null_and_minus_one_sentinels);
  failures += onion_test_run("rtld_inspector.breaks_cycles_in_proc_and_module_lists",
                             test_breaks_cycles_in_proc_and_module_lists);
  failures += onion_test_run("rtld_inspector.sections_ehframe_and_tail_allocator",
                             test_sections_ehframe_and_tail_allocator);
  failures += onion_test_run("rtld_inspector.resolves_nid_and_bounds_checks_strtab",
                             test_resolves_nid_and_bounds_checks_strtab);
  return failures;
}
