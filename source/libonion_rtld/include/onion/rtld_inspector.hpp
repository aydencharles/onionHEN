/* Copyright (C) 2026 OnionHEN
 *
 * Bounds-checked runtime dynamic-linker (RTLD) and process metadata inspector.
 * Uses only runtime-resolved SDK symbols via IRuntimeMetaReader, with explicit
 * std::optional / bool error reporting and bounded list traversal.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace onion::rtld {

enum class SectionKind : uint32_t {
  Unknown = 0,
  Text = 1,
  XoText = 2,
  RoData = 4,
  RelRo = 8,
  Data = 16,
};

struct ModuleSection {
  SectionKind kind = SectionKind::Unknown;
  uintptr_t start = 0;
  size_t length = 0;

  uintptr_t end() const noexcept { return start + length; }
  bool is_text() const noexcept {
    return kind == SectionKind::Text || kind == SectionKind::XoText;
  }
  bool is_data() const noexcept { return kind == SectionKind::Data; }
  bool is_writable_got_candidate() const noexcept {
    return kind == SectionKind::Data || kind == SectionKind::RelRo;
  }
};

struct EhFrameRange {
  uintptr_t hdr = 0;
  size_t hdr_size = 0;
  uintptr_t frame = 0;
  size_t frame_size = 0;
};

struct LoadedModule {
  uint32_t handle = 0;
  uintptr_t obj_addr = 0;
  uintptr_t image_base = 0;
  uintptr_t meta_addr = 0;
  std::string path;
  EhFrameRange eh_frame{};
  std::vector<ModuleSection> sections;

  std::string_view basename() const noexcept;
  const ModuleSection *find_text_section() const noexcept;
  const ModuleSection *find_data_section() const noexcept;
};

/** Safe backward bump allocator inside an existing module section tail. */
class SectionTailAllocator {
public:
  SectionTailAllocator() noexcept = default;
  SectionTailAllocator(uintptr_t start, size_t length) noexcept
      : start_(start), length_(length) {}
  explicit SectionTailAllocator(const ModuleSection *sec) noexcept {
    if (sec != nullptr) {
      start_ = sec->start;
      length_ = sec->length;
    }
  }

  bool valid() const noexcept { return start_ != 0 && length_ > 0; }
  void reset_cursor() noexcept { allocated_ = 0; }

  std::optional<uintptr_t> allocate(size_t bytes) noexcept {
    if (!valid() || bytes == 0)
      return std::nullopt;
    const size_t aligned = (bytes + 15u) & ~size_t{15u};
    if (aligned < bytes || aligned > length_ || allocated_ > length_ - aligned)
      return std::nullopt;
    allocated_ += aligned;
    return (start_ + length_) - allocated_;
  }

private:
  uintptr_t start_ = 0;
  size_t length_ = 0;
  size_t allocated_ = 0;
};

/** Abstract metadata reader so traversal & bounds checks run in host tests. */
class IRuntimeMetaReader {
public:
  virtual ~IRuntimeMetaReader() = default;

  virtual std::optional<uintptr_t> lookup_proc(pid_t pid) const = 0;
  virtual std::optional<uintptr_t> allproc_list_head() const = 0;
  virtual std::optional<size_t> proc_pid_field_offset() const = 0;
  virtual bool read_meta(uintptr_t addr, void *dst, size_t len) const = 0;
};

const IRuntimeMetaReader &default_meta_reader();

bool enumerate_pids(std::vector<pid_t> &out,
                    const IRuntimeMetaReader *reader = nullptr);

bool enumerate_modules(pid_t pid, std::vector<LoadedModule> &out,
                       const IRuntimeMetaReader *reader = nullptr);

std::optional<LoadedModule>
find_eboot_module(pid_t pid, const IRuntimeMetaReader *reader = nullptr);

std::optional<LoadedModule>
find_module_by_handle(pid_t pid, uint32_t handle,
                      const IRuntimeMetaReader *reader = nullptr);

std::optional<LoadedModule>
find_module_by_name(pid_t pid, std::string_view needle,
                    bool case_insensitive_substr = false,
                    const IRuntimeMetaReader *reader = nullptr);

std::optional<uintptr_t>
resolve_export_by_nid(const LoadedModule &mod, std::string_view nid,
                      const IRuntimeMetaReader *reader = nullptr);

void log_module_exports_sample(const LoadedModule &mod, std::string_view tag,
                               const IRuntimeMetaReader *reader = nullptr);

} // namespace onion::rtld
