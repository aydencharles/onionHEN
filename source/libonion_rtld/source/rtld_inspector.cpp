/* Copyright (C) 2026 OnionHEN */

#include <onion/rtld_inspector.hpp>
#include <onion/log.h>

#ifndef ONION_HOST_TEST
#include <ps5/kernel.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

namespace onion::rtld {
namespace {

constexpr size_t kMaxProcs = 2048;
constexpr size_t kMaxModules = 512;
constexpr size_t kMaxSections = 32;
constexpr size_t kMaxPathBytes = 1024;
constexpr size_t kMaxTableBytes = 4u * 1024u * 1024u;

constexpr size_t kProcDynlibPtrOffset = 0x3e8;
constexpr size_t kDynlibObjReadSize = 0x180;
constexpr size_t kObjNextOffset = 0x00;
constexpr size_t kObjPathPtrOffset = 0x08;
constexpr size_t kObjHandleOffset = 0x28;
constexpr size_t kObjImageBaseOffset = 0x30;
constexpr size_t kObjAltBaseOffset = 0x38;
constexpr size_t kObjSectionsPtrOffset = 0x40;
constexpr size_t kObjNumSectionsOffset = 0x48;
constexpr size_t kObjEhFrameHdrOffset = 0xf8;
constexpr size_t kObjEhFrameHdrSizeOffset = 0x100;
constexpr size_t kObjEhFrameOffset = 0x108;
constexpr size_t kObjEhFrameSizeOffset = 0x110;
constexpr size_t kObjMetaPtrOffset = 0x148;

constexpr size_t kSectionEntrySize = 0x18;
constexpr size_t kSectionTypeFieldOffset = 0x08;

constexpr size_t kMetaHeaderReadSize = 0x48;
constexpr size_t kMetaSymtabOffset = 0x28;
constexpr size_t kMetaSymtabSizeOffset = 0x30;
constexpr size_t kMetaStrtabOffset = 0x38;
constexpr size_t kMetaStrtabSizeOffset = 0x40;

struct Elf64SymRecord {
  uint32_t st_name;
  uint8_t st_info;
  uint8_t st_other;
  uint16_t st_shndx;
  uint64_t st_value;
  uint64_t st_size;
};
static_assert(sizeof(Elf64SymRecord) == 24, "unexpected Elf64SymRecord size");

constexpr uint8_t kElfExportBindingMask = 0x30u;

bool valid_ptr(uintptr_t addr) noexcept {
  return addr != 0 && addr != static_cast<uintptr_t>(-1);
}

template <typename T> T load_le(const uint8_t *buf, size_t offset) noexcept {
  T val{};
  std::memcpy(&val, buf + offset, sizeof(T));
  return val;
}

bool read_bounded_cstring(const IRuntimeMetaReader &reader, uintptr_t addr,
                          std::string &out) {
  out.clear();
  if (!valid_ptr(addr))
    return false;
  char chunk[128]{};
  uintptr_t cur = addr;
  while (out.size() < kMaxPathBytes) {
    const size_t to_page_end = 0x1000u - static_cast<size_t>(cur & 0xFFFu);
    const size_t remain = kMaxPathBytes - out.size();
    const size_t req = std::min(sizeof(chunk), std::min(to_page_end, remain));
    if (reader.read_meta(cur, chunk, req)) {
      const void *nul = std::memchr(chunk, '\0', req);
      if (nul != nullptr) {
        const auto len =
            static_cast<size_t>(static_cast<const char *>(nul) - chunk);
        out.append(chunk, len);
        return true;
      }
      out.append(chunk, req);
      cur += req;
      continue;
    }

    char ch = '\0';
    if (!reader.read_meta(cur, &ch, 1))
      break;
    if (ch == '\0')
      return true;
    out.push_back(ch);
    ++cur;
  }
  return !out.empty();
}

bool parse_module_node(const IRuntimeMetaReader &reader, uintptr_t obj_addr,
                       LoadedModule &out, uintptr_t &next_out) {
  next_out = 0;
  if (!valid_ptr(obj_addr))
    return false;

  uint8_t raw[kDynlibObjReadSize]{};
  if (!reader.read_meta(obj_addr, raw, sizeof(raw)))
    return false;

  next_out = load_le<uintptr_t>(raw, kObjNextOffset);
  out = {};
  out.obj_addr = obj_addr;
  out.handle = load_le<uint32_t>(raw, kObjHandleOffset);
  out.image_base = load_le<uintptr_t>(raw, kObjImageBaseOffset);
  if (out.image_base == 0)
    out.image_base = load_le<uintptr_t>(raw, kObjAltBaseOffset);
  out.meta_addr = load_le<uintptr_t>(raw, kObjMetaPtrOffset);

  out.eh_frame.hdr = load_le<uintptr_t>(raw, kObjEhFrameHdrOffset);
  out.eh_frame.hdr_size = load_le<size_t>(raw, kObjEhFrameHdrSizeOffset);
  out.eh_frame.frame = load_le<uintptr_t>(raw, kObjEhFrameOffset);
  out.eh_frame.frame_size = load_le<size_t>(raw, kObjEhFrameSizeOffset);

  const uintptr_t path_ptr = load_le<uintptr_t>(raw, kObjPathPtrOffset);
  if (valid_ptr(path_ptr))
    (void)read_bounded_cstring(reader, path_ptr, out.path);

  const uintptr_t sec_ptr = load_le<uintptr_t>(raw, kObjSectionsPtrOffset);
  const size_t num_sec = load_le<size_t>(raw, kObjNumSectionsOffset);
  if (valid_ptr(sec_ptr) && num_sec > 0 && num_sec <= kMaxSections) {
    std::vector<uint8_t> sec_raw(num_sec * kSectionEntrySize, 0);
    if (reader.read_meta(sec_ptr, sec_raw.data(), sec_raw.size())) {
      out.sections.reserve(num_sec);
      for (size_t i = 0; i < num_sec; ++i) {
        const uint8_t *entry = sec_raw.data() + i * kSectionEntrySize;
        ModuleSection sec{};
        const uintptr_t type_desc = load_le<uintptr_t>(entry, 0x00);
        sec.start = load_le<uintptr_t>(entry, 0x08);
        sec.length = load_le<size_t>(entry, 0x10);
        uint32_t raw_kind = 0;
        if (valid_ptr(type_desc) &&
            reader.read_meta(type_desc + kSectionTypeFieldOffset, &raw_kind,
                             sizeof(raw_kind))) {
          sec.kind = static_cast<SectionKind>(raw_kind);
        }
        out.sections.push_back(sec);
      }
    }
  }
  return true;
}

std::optional<uintptr_t> first_module_node(const IRuntimeMetaReader &reader,
                                           pid_t pid) {
  if (pid <= 0)
    return std::nullopt;
  const auto proc = reader.lookup_proc(pid);
  if (!proc || !valid_ptr(*proc))
    return std::nullopt;
  uintptr_t dynlib_table = 0;
  if (!reader.read_meta(*proc + kProcDynlibPtrOffset, &dynlib_table,
                        sizeof(dynlib_table)) ||
      !valid_ptr(dynlib_table)) {
    return std::nullopt;
  }
  uintptr_t head = 0;
  if (!reader.read_meta(dynlib_table, &head, sizeof(head)) || !valid_ptr(head))
    return std::nullopt;
  return head;
}

bool contains_ascii_ci(std::string_view hay, std::string_view needle) noexcept {
  if (needle.empty() || needle.size() > hay.size())
    return false;
  for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    bool ok = true;
    for (size_t j = 0; j < needle.size(); ++j) {
      const auto a = static_cast<unsigned char>(hay[i + j]);
      const auto b = static_cast<unsigned char>(needle[j]);
      if (std::tolower(a) != std::tolower(b)) {
        ok = false;
        break;
      }
    }
    if (ok)
      return true;
  }
  return false;
}

bool equals_ascii_ci(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

bool load_rtld_tables(const IRuntimeMetaReader &reader, const LoadedModule &mod,
                      std::vector<Elf64SymRecord> &syms_out,
                      std::vector<char> &strtab_out) {
  syms_out.clear();
  strtab_out.clear();
  if (!valid_ptr(mod.meta_addr))
    return false;

  uint8_t hdr[kMetaHeaderReadSize]{};
  if (!reader.read_meta(mod.meta_addr, hdr, sizeof(hdr)))
    return false;

  const uintptr_t symtab_addr = load_le<uintptr_t>(hdr, kMetaSymtabOffset);
  const size_t symtab_bytes = load_le<size_t>(hdr, kMetaSymtabSizeOffset);
  const uintptr_t strtab_addr = load_le<uintptr_t>(hdr, kMetaStrtabOffset);
  const size_t strtab_bytes = load_le<size_t>(hdr, kMetaStrtabSizeOffset);

  if (!valid_ptr(symtab_addr) || !valid_ptr(strtab_addr) ||
      symtab_bytes < sizeof(Elf64SymRecord) || symtab_bytes > kMaxTableBytes ||
      strtab_bytes == 0 || strtab_bytes > kMaxTableBytes) {
    return false;
  }

  const size_t count = symtab_bytes / sizeof(Elf64SymRecord);
  syms_out.resize(count);
  if (!reader.read_meta(symtab_addr, syms_out.data(),
                        count * sizeof(Elf64SymRecord))) {
    syms_out.clear();
    return false;
  }

  strtab_out.resize(strtab_bytes + 1, '\0');
  if (!reader.read_meta(strtab_addr, strtab_out.data(), strtab_bytes)) {
    syms_out.clear();
    strtab_out.clear();
    return false;
  }
  strtab_out[strtab_bytes] = '\0';
  return true;
}

bool symbol_matches_nid(std::string_view sym_name, std::string_view nid) noexcept {
  if (nid.empty() || sym_name.size() < nid.size())
    return false;
  if (sym_name.substr(0, nid.size()) != nid)
    return false;
  return sym_name.size() == nid.size() || sym_name[nid.size()] == '#';
}

#ifndef ONION_HOST_TEST
class SdkRuntimeMetaReader final : public IRuntimeMetaReader {
public:
  std::optional<uintptr_t> lookup_proc(pid_t pid) const override {
    if (pid <= 0)
      return std::nullopt;
    const intptr_t p = kernel_get_proc(pid);
    if (p == 0 || p == -1)
      return std::nullopt;
    return static_cast<uintptr_t>(p);
  }

  std::optional<uintptr_t> allproc_list_head() const override {
    if (KERNEL_ADDRESS_ALLPROC == 0 || KERNEL_ADDRESS_ALLPROC == -1)
      return std::nullopt;
    return static_cast<uintptr_t>(KERNEL_ADDRESS_ALLPROC);
  }

  std::optional<size_t> proc_pid_field_offset() const override {
    if (KERNEL_OFFSET_PROC_P_PID <= 0)
      return std::nullopt;
    return static_cast<size_t>(KERNEL_OFFSET_PROC_P_PID);
  }

  bool read_meta(uintptr_t addr, void *dst, size_t len) const override {
    if (!valid_ptr(addr) || dst == nullptr || len == 0)
      return false;
    return kernel_copyout(static_cast<intptr_t>(addr), dst, len) == 0;
  }
};
#else
class HostNullMetaReader final : public IRuntimeMetaReader {
public:
  std::optional<uintptr_t> lookup_proc(pid_t) const override {
    return std::nullopt;
  }
  std::optional<uintptr_t> allproc_list_head() const override {
    return std::nullopt;
  }
  std::optional<size_t> proc_pid_field_offset() const override {
    return std::nullopt;
  }
  bool read_meta(uintptr_t, void *, size_t) const override { return false; }
};
#endif

} // namespace

std::string_view LoadedModule::basename() const noexcept {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string_view(path)
                                    : std::string_view(path).substr(slash + 1);
}

const ModuleSection *LoadedModule::find_text_section() const noexcept {
  for (const ModuleSection &sec : sections) {
    if (sec.is_text() && sec.start != 0 && sec.length > 0)
      return &sec;
  }
  return nullptr;
}

const ModuleSection *LoadedModule::find_data_section() const noexcept {
  for (const ModuleSection &sec : sections) {
    if (sec.is_data() && sec.start != 0 && sec.length > 0)
      return &sec;
  }
  return nullptr;
}

const IRuntimeMetaReader &default_meta_reader() {
#ifndef ONION_HOST_TEST
  static const SdkRuntimeMetaReader kReader;
#else
  static const HostNullMetaReader kReader;
#endif
  return kReader;
}

bool enumerate_pids(std::vector<pid_t> &out, const IRuntimeMetaReader *reader) {
  out.clear();
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  const auto head_addr = r.allproc_list_head();
  const auto pid_off = r.proc_pid_field_offset();
  if (!head_addr || !pid_off)
    return false;

  uintptr_t cur = 0;
  if (!r.read_meta(*head_addr, &cur, sizeof(cur)))
    return false;

  std::unordered_set<uintptr_t> visited;
  visited.reserve(128);
  while (valid_ptr(cur) && visited.size() < kMaxProcs) {
    if (!visited.insert(cur).second)
      break;
    int32_t pid_val = -1;
    uintptr_t next = 0;
    if (!r.read_meta(cur + *pid_off, &pid_val, sizeof(pid_val)) ||
        !r.read_meta(cur, &next, sizeof(next))) {
      break;
    }
    if (pid_val > 0)
      out.push_back(static_cast<pid_t>(pid_val));
    cur = next;
  }
  return true;
}

bool enumerate_modules(pid_t pid, std::vector<LoadedModule> &out,
                       const IRuntimeMetaReader *reader) {
  out.clear();
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  const auto head = first_module_node(r, pid);
  if (!head)
    return false;

  std::unordered_set<uintptr_t> visited;
  visited.reserve(64);
  uintptr_t cur = *head;
  while (valid_ptr(cur) && visited.size() < kMaxModules) {
    if (!visited.insert(cur).second)
      break;
    LoadedModule mod;
    uintptr_t next = 0;
    if (!parse_module_node(r, cur, mod, next))
      break;
    out.push_back(std::move(mod));
    cur = next;
  }
  return !out.empty();
}

std::optional<LoadedModule>
find_eboot_module(pid_t pid, const IRuntimeMetaReader *reader) {
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  const auto head = first_module_node(r, pid);
  if (!head)
    return std::nullopt;
  LoadedModule mod;
  uintptr_t next = 0;
  if (!parse_module_node(r, *head, mod, next))
    return std::nullopt;
  return mod;
}

std::optional<LoadedModule>
find_module_by_handle(pid_t pid, uint32_t handle,
                      const IRuntimeMetaReader *reader) {
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  const auto head = first_module_node(r, pid);
  if (!head)
    return std::nullopt;

  std::unordered_set<uintptr_t> visited;
  visited.reserve(64);
  uintptr_t cur = *head;
  while (valid_ptr(cur) && visited.size() < kMaxModules) {
    if (!visited.insert(cur).second)
      break;
    LoadedModule mod;
    uintptr_t next = 0;
    if (!parse_module_node(r, cur, mod, next))
      break;
    if (mod.handle == handle)
      return mod;
    cur = next;
  }
  return std::nullopt;
}

std::optional<LoadedModule>
find_module_by_name(pid_t pid, std::string_view needle,
                    bool case_insensitive_substr,
                    const IRuntimeMetaReader *reader) {
  if (needle.empty())
    return std::nullopt;
  std::vector<LoadedModule> mods;
  if (!enumerate_modules(pid, mods, reader))
    return std::nullopt;

  std::string alt_sprx;
  if (!case_insensitive_substr && !needle.ends_with(".sprx") &&
      !needle.ends_with(".prx")) {
    alt_sprx = std::string(needle) + ".sprx";
  }

  for (LoadedModule &mod : mods) {
    if (case_insensitive_substr) {
      if (contains_ascii_ci(mod.path, needle))
        return std::move(mod);
    } else {
      const std::string_view base = mod.basename();
      if (equals_ascii_ci(base, needle) ||
          (!alt_sprx.empty() && equals_ascii_ci(base, alt_sprx))) {
        return std::move(mod);
      }
    }
  }
  return std::nullopt;
}

std::optional<uintptr_t>
resolve_export_by_nid(const LoadedModule &mod, std::string_view nid,
                      const IRuntimeMetaReader *reader) {
  if (nid.empty() || mod.image_base == 0)
    return std::nullopt;
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  std::vector<Elf64SymRecord> syms;
  std::vector<char> strtab;
  if (!load_rtld_tables(r, mod, syms, strtab))
    return std::nullopt;

  const size_t str_limit = strtab.size() - 1;
  for (const Elf64SymRecord &sym : syms) {
    if ((sym.st_info & kElfExportBindingMask) == 0 || sym.st_shndx == 0)
      continue;
    if (sym.st_name >= str_limit)
      continue;
    const std::string_view name(strtab.data() + sym.st_name);
    if (symbol_matches_nid(name, nid))
      return mod.image_base + sym.st_value;
  }
  return std::nullopt;
}

void log_module_exports_sample(const LoadedModule &mod, std::string_view tag,
                               const IRuntimeMetaReader *reader) {
  const IRuntimeMetaReader &r = reader ? *reader : default_meta_reader();
  std::vector<Elf64SymRecord> syms;
  std::vector<char> strtab;
  if (!load_rtld_tables(r, mod, syms, strtab))
    return;

  const size_t str_limit = strtab.size() - 1;
  size_t exported = 0;
  size_t logged = 0;
  constexpr size_t kMaxDump = 40;
  for (size_t i = 0; i < syms.size(); ++i) {
    const Elf64SymRecord &sym = syms[i];
    if ((sym.st_info & kElfExportBindingMask) == 0 || sym.st_shndx == 0 ||
        sym.st_name >= str_limit) {
      continue;
    }
    ++exported;
    const std::string_view name(strtab.data() + sym.st_name);
    if (contains_ascii_ci(name, "submit") || contains_ascii_ci(name, "flip") ||
        contains_ascii_ci(name, "gnm") || logged < 10) {
      const size_t n = std::min<size_t>(name.size(), 160);
      LOG_INFO("%.*s: sym[%zu] %.*s vaddr=0x%llx", static_cast<int>(tag.size()),
               tag.data(), i, static_cast<int>(n), name.data(),
               static_cast<unsigned long long>(mod.image_base + sym.st_value));
      if (++logged >= kMaxDump)
        break;
    }
  }
  LOG_INFO("%.*s: exported symbols total=%zu (dumped %zu)",
           static_cast<int>(tag.size()), tag.data(), exported, logged);
}

} // namespace onion::rtld
