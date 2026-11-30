/* Copyright (C) 2026 OnionHEN / LightningMods */

#include <onion/patch_engine.hpp>
#include <onion/log.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace onion::patch {
namespace {

constexpr uint32_t kBinaryMagic = 0x4643504Fu; /* 'OPCF' */
constexpr uint16_t kBinaryVersion = 1;
constexpr uint32_t kMaxSerializedEntries = 4096;
constexpr uint32_t kMaxSerializedPatchesPerEntry = 1024;

void put_u8(std::vector<uint8_t> &out, uint8_t v) { out.push_back(v); }

void put_u16(std::vector<uint8_t> &out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v));
  out.push_back(static_cast<uint8_t>(v >> 8));
}

void put_u32(std::vector<uint8_t> &out, uint32_t v) {
  for (unsigned i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}

void put_u64(std::vector<uint8_t> &out, uint64_t v) {
  for (unsigned i = 0; i < 8; ++i)
    out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}

void put_bytes(std::vector<uint8_t> &out, const void *data, size_t len) {
  const auto *p = static_cast<const uint8_t *>(data);
  out.insert(out.end(), p, p + len);
}

void put_cstr(std::vector<uint8_t> &out, const char *s, size_t max_cap) {
  const size_t len = s ? strnlen(s, max_cap - 1) : 0;
  put_u16(out, static_cast<uint16_t>(len));
  if (len > 0)
    put_bytes(out, s, len);
}

struct Reader {
  std::span<const uint8_t> buf;
  size_t off = 0;

  bool take(size_t n, std::span<const uint8_t> &out) {
    if (n > buf.size() - off)
      return false;
    out = buf.subspan(off, n);
    off += n;
    return true;
  }
  bool u8(uint8_t &v) {
    std::span<const uint8_t> s;
    if (!take(1, s))
      return false;
    v = s[0];
    return true;
  }
  bool u16(uint16_t &v) {
    std::span<const uint8_t> s;
    if (!take(2, s))
      return false;
    v = static_cast<uint16_t>(s[0]) | (static_cast<uint16_t>(s[1]) << 8);
    return true;
  }
  bool u32(uint32_t &v) {
    std::span<const uint8_t> s;
    if (!take(4, s))
      return false;
    v = static_cast<uint32_t>(s[0]) | (static_cast<uint32_t>(s[1]) << 8) |
        (static_cast<uint32_t>(s[2]) << 16) |
        (static_cast<uint32_t>(s[3]) << 24);
    return true;
  }
  bool u64(uint64_t &v) {
    std::span<const uint8_t> s;
    if (!take(8, s))
      return false;
    v = 0;
    for (unsigned i = 0; i < 8; ++i)
      v |= static_cast<uint64_t>(s[i]) << (i * 8);
    return true;
  }
  bool cstr(char *dst, size_t dst_cap) {
    uint16_t len = 0;
    if (!u16(len) || len >= dst_cap)
      return false;
    std::span<const uint8_t> s;
    if (!take(len, s))
      return false;
    if (len > 0)
      std::memcpy(dst, s.data(), len);
    dst[len] = '\0';
    return true;
  }
};

int hex_nibble(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

std::string deduce_platform(std::string_view tid) {
  if (tid.rfind("PPSA", 0) == 0 || tid.rfind("PCSA", 0) == 0)
    return "ps5";
  if (tid.rfind("CUSA", 0) == 0 || tid.rfind("CUSB", 0) == 0 ||
      tid.rfind("CUSC", 0) == 0 || tid.rfind("PCAS", 0) == 0)
    return "ps4";
  return "unknown";
}

} // namespace

bool encode_cheat_file_binary(const onion_cheat_file_t &file,
                              std::vector<uint8_t> &out) {
  out.clear();
  if (file.cheat_count > kMaxSerializedEntries ||
      file.author_count > ONION_MAX_AUTHORS) {
    return false;
  }

  out.reserve(128 + file.cheat_count * 128);
  put_u32(out, kBinaryMagic);
  put_u16(out, kBinaryVersion);
  put_u16(out, static_cast<uint16_t>(file.author_count));
  put_u32(out, static_cast<uint32_t>(file.cheat_count));
  put_u32(out, static_cast<uint32_t>(file.master_code_id));
  put_cstr(out, file.name, sizeof(file.name));
  put_cstr(out, file.process, sizeof(file.process));
  for (size_t i = 0; i < file.author_count; ++i) {
    put_cstr(out, file.authors[i], sizeof(file.authors[i]));
  }

  for (size_t i = 0; i < file.cheat_count; ++i) {
    const onion_cheat_entry_t &entry = file.cheats[i];
    if (entry.patch_count > kMaxSerializedPatchesPerEntry)
      return false;
    put_cstr(out, entry.name, sizeof(entry.name));
    put_cstr(out, entry.description, sizeof(entry.description));
    put_cstr(out, entry.module_name, sizeof(entry.module_name));
    put_u8(out, entry.enabled ? 1u : 0u);
    put_u32(out, static_cast<uint32_t>(entry.patch_count));

    for (size_t p = 0; p < entry.patch_count; ++p) {
      const onion_patch_t &patch = entry.patches[p];
      if (patch.on_len > ONION_MAX_PATCH_BYTES ||
          patch.off_len > ONION_MAX_PATCH_BYTES ||
          patch.pattern_len > ONION_MAX_PATTERN_BYTES ||
          patch.target_len > ONION_MAX_PATTERN_BYTES) {
        return false;
      }
      put_u8(out, static_cast<uint8_t>(patch.kind));
      uint8_t flags = 0;
      if (patch.code_cave_reloc) flags |= 1u << 0;
      if (patch.absolute)        flags |= 1u << 1;
      if (patch.is_asm)          flags |= 1u << 2;
      if (patch.restore_original) flags |= 1u << 3;
      put_u8(out, flags);
      put_u32(out, static_cast<uint32_t>(patch.section));
      put_u64(out, patch.offset);
      put_u16(out, static_cast<uint16_t>(patch.on_len));
      if (patch.on_len > 0)
        put_bytes(out, patch.on, patch.on_len);
      put_u16(out, static_cast<uint16_t>(patch.off_len));
      if (patch.off_len > 0)
        put_bytes(out, patch.off, patch.off_len);
      put_u16(out, patch.pattern_len);
      put_u64(out, static_cast<uint64_t>(patch.pattern_offset));
      if (patch.pattern_len > 0) {
        put_bytes(out, patch.pattern, patch.pattern_len);
        put_bytes(out, patch.pattern_mask, patch.pattern_len);
      }
      put_u16(out, patch.target_len);
      if (patch.target_len > 0)
        put_bytes(out, patch.target, patch.target_len);
      put_u16(out, patch.jump_size);
    }
  }
  return true;
}

bool decode_cheat_file_binary(std::span<const uint8_t> encoded,
                              onion_cheat_file_t &out) {
  onion_cheat_file_clear(&out);
  Reader r{encoded, 0};
  uint32_t magic = 0;
  uint16_t version = 0;
  uint16_t author_count = 0;
  uint32_t cheat_count = 0;
  uint32_t master_id = 0;
  if (!r.u32(magic) || !r.u16(version) || !r.u16(author_count) ||
      !r.u32(cheat_count) || !r.u32(master_id) || magic != kBinaryMagic ||
      version != kBinaryVersion || author_count > ONION_MAX_AUTHORS ||
      cheat_count > kMaxSerializedEntries) {
    return false;
  }
  out.master_code_id = static_cast<int>(static_cast<int32_t>(master_id));
  if (!r.cstr(out.name, sizeof(out.name)) ||
      !r.cstr(out.process, sizeof(out.process))) {
    onion_cheat_file_clear(&out);
    return false;
  }
  for (uint16_t i = 0; i < author_count; ++i) {
    char author[ONION_AUTHOR_NAME_LEN]{};
    if (!r.cstr(author, sizeof(author)) ||
        onion_cheat_file_add_author(&out, author) != 0) {
      onion_cheat_file_clear(&out);
      return false;
    }
  }

  for (uint32_t i = 0; i < cheat_count; ++i) {
    if (onion_cheat_file_ensure_cheat(&out) != 0) {
      onion_cheat_file_clear(&out);
      return false;
    }
    onion_cheat_entry_t &entry = out.cheats[out.cheat_count++];
    uint8_t enabled = 0;
    uint32_t patch_count = 0;
    if (!r.cstr(entry.name, sizeof(entry.name)) ||
        !r.cstr(entry.description, sizeof(entry.description)) ||
        !r.cstr(entry.module_name, sizeof(entry.module_name)) ||
        !r.u8(enabled) || !r.u32(patch_count) ||
        patch_count > kMaxSerializedPatchesPerEntry) {
      onion_cheat_file_clear(&out);
      return false;
    }
    entry.enabled = (enabled != 0);

    for (uint32_t p = 0; p < patch_count; ++p) {
      if (onion_cheat_entry_ensure_patch(&entry) != 0) {
        onion_cheat_file_clear(&out);
        return false;
      }
      onion_patch_t &patch = entry.patches[entry.patch_count++];
      uint8_t kind = 0;
      uint8_t flags = 0;
      uint32_t section = 0;
      uint16_t on_len = 0;
      uint16_t off_len = 0;
      uint64_t pat_off = 0;
      if (!r.u8(kind) || !r.u8(flags) || !r.u32(section) ||
          !r.u64(patch.offset) || !r.u16(on_len) ||
          on_len > ONION_MAX_PATCH_BYTES || kind > ONION_PATCH_MASK_JUMP32) {
        onion_cheat_file_clear(&out);
        return false;
      }
      patch.kind = static_cast<onion_patch_kind_t>(kind);
      patch.code_cave_reloc = (flags & (1u << 0)) != 0;
      patch.absolute = (flags & (1u << 1)) != 0;
      patch.is_asm = (flags & (1u << 2)) != 0;
      patch.restore_original = (flags & (1u << 3)) != 0;
      patch.section = static_cast<int>(static_cast<int32_t>(section));
      patch.on_len = on_len;

      std::span<const uint8_t> bytes;
      if (on_len > 0) {
        if (!r.take(on_len, bytes)) {
          onion_cheat_file_clear(&out);
          return false;
        }
        std::memcpy(patch.on, bytes.data(), on_len);
      }
      if (!r.u16(off_len) || off_len > ONION_MAX_PATCH_BYTES) {
        onion_cheat_file_clear(&out);
        return false;
      }
      patch.off_len = off_len;
      if (off_len > 0) {
        if (!r.take(off_len, bytes)) {
          onion_cheat_file_clear(&out);
          return false;
        }
        std::memcpy(patch.off, bytes.data(), off_len);
      }
      if (!r.u16(patch.pattern_len) ||
          patch.pattern_len > ONION_MAX_PATTERN_BYTES || !r.u64(pat_off)) {
        onion_cheat_file_clear(&out);
        return false;
      }
      patch.pattern_offset = static_cast<int64_t>(pat_off);
      if (patch.pattern_len > 0) {
        std::span<const uint8_t> pat_bytes;
        std::span<const uint8_t> mask_bytes;
        if (!r.take(patch.pattern_len, pat_bytes) ||
            !r.take(patch.pattern_len, mask_bytes)) {
          onion_cheat_file_clear(&out);
          return false;
        }
        std::memcpy(patch.pattern, pat_bytes.data(), patch.pattern_len);
        std::memcpy(patch.pattern_mask, mask_bytes.data(), patch.pattern_len);
      }
      if (!r.u16(patch.target_len) ||
          patch.target_len > ONION_MAX_PATTERN_BYTES) {
        onion_cheat_file_clear(&out);
        return false;
      }
      if (patch.target_len > 0) {
        if (!r.take(patch.target_len, bytes)) {
          onion_cheat_file_clear(&out);
          return false;
        }
        std::memcpy(patch.target, bytes.data(), patch.target_len);
      }
      if (!r.u16(patch.jump_size)) {
        onion_cheat_file_clear(&out);
        return false;
      }
    }
  }

  if (r.off != encoded.size()) {
    onion_cheat_file_clear(&out);
    return false;
  }
  return true;
}

std::string encode_cheat_file_hex(const onion_cheat_file_t &file) {
  std::vector<uint8_t> bin;
  if (!encode_cheat_file_binary(file, bin))
    return {};
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.resize(bin.size() * 2);
  for (size_t i = 0; i < bin.size(); ++i) {
    out[i * 2] = kHex[bin[i] >> 4];
    out[i * 2 + 1] = kHex[bin[i] & 0x0Fu];
  }
  return out;
}

bool decode_cheat_file_hex(std::string_view hex, onion_cheat_file_t &out) {
  if (hex.empty() || (hex.size() % 2) != 0)
    return false;
  std::vector<uint8_t> bin(hex.size() / 2);
  for (size_t i = 0; i < bin.size(); ++i) {
    const int hi = hex_nibble(hex[i * 2]);
    const int lo = hex_nibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0)
      return false;
    bin[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return decode_cheat_file_binary(bin, out);
}

TargetPatchEngine::TargetPatchEngine(const cheats::ICheatRuntime *runtime,
                                     PidAliveFn pid_alive)
    : pid_alive_(std::move(pid_alive)), applier_(runtime) {}

bool TargetPatchEngine::is_pid_alive(pid_t pid) const {
  if (pid <= 0)
    return false;
  if (pid_alive_)
    return pid_alive_(pid);
  return true;
}

game_context_t
TargetPatchEngine::make_game_context(const TargetProcessDesc &target) const {
  game_context_t ctx{};
  ctx.pid = target.pid;
  ctx.appid = target.app_id;
  std::snprintf(ctx.title_id, sizeof(ctx.title_id), "%s",
                target.title_id.c_str());
  std::snprintf(ctx.version, sizeof(ctx.version), "%s",
                target.version.c_str());
  const std::string plat = target.platform.empty()
                               ? deduce_platform(target.title_id)
                               : target.platform;
  std::snprintf(ctx.platform, sizeof(ctx.platform), "%s", plat.c_str());
  std::snprintf(ctx.process_name, sizeof(ctx.process_name), "%s",
                target.process_name.c_str());
  return ctx;
}

void TargetPatchEngine::collect_enabled(const onion_cheat_file_t &file,
                                        std::vector<bool> &out) const {
  out.assign(file.cheat_count, false);
  for (size_t i = 0; i < file.cheat_count; ++i) {
    out[i] = file.cheats[i].enabled;
  }
}

void TargetPatchEngine::disable_source_entries(const TargetProcessDesc &target,
                                               const std::string &source_key,
                                               SourceState &state) {
  const game_context_t ctx = make_game_context(target);
  for (size_t i = 0; i < state.loaded.file.cheat_count; ++i) {
    if (!state.loaded.file.cheats[i].enabled)
      continue;
    std::string status;
    if (applier_.toggle(ctx, state.loaded.file, static_cast<int>(i), status,
                        source_key) < 0) {
      LOG_WARN("[patch-engine] failed to restore '%s' index=%zu on hot-reload: %s",
               source_key.c_str(), i, status.c_str());
    }
  }
  applier_.clear_source_ownership(source_key);
}

bool TargetPatchEngine::upsert_source(const TargetProcessDesc &target,
                                      const std::string &source_key,
                                      const SourceSignature &signature,
                                      OwnedCheatFile &&parsed_file,
                                      std::vector<bool> *enabled_out) {
  if (!target.valid() || source_key.empty() || !is_pid_alive(target.pid)) {
    return false;
  }

  /* Sub-ELF switch or new process instance: drop prior ownership without
   * writing restore bytes into the old/superseded PID. */
  if (!active_target_.same_instance(target)) {
    sources_.clear();
    applier_.clear_ownership();
    active_target_ = target;
  } else {
    active_target_.title_id = target.title_id;
    active_target_.version = target.version;
    active_target_.app_id = target.app_id;
  }

  /* Ensure parsed file starts with clean disabled runtime flags. */
  for (size_t i = 0; i < parsed_file.file.cheat_count; ++i) {
    parsed_file.file.cheats[i].enabled = false;
    for (size_t p = 0; p < parsed_file.file.cheats[i].patch_count; ++p)
      parsed_file.file.cheats[i].patches[p].code_cave_reloc = false;
  }
  parsed_file.file.last_applied_pid = 0;

  auto it = sources_.find(source_key);
  if (it != sources_.end()) {
    if (it->second.signature == signature) {
      if (enabled_out)
        collect_enabled(it->second.loaded.file, *enabled_out);
      return true;
    }
    /* Modified file for the exact same live process instance: restore bytes! */
    disable_source_entries(active_target_, source_key, it->second);
    it->second.signature = signature;
    it->second.loaded = std::move(parsed_file);
    if (enabled_out)
      collect_enabled(it->second.loaded.file, *enabled_out);
    return true;
  }

  SourceState state;
  state.signature = signature;
  state.loaded = std::move(parsed_file);
  auto [inserted, _] = sources_.emplace(source_key, std::move(state));
  if (enabled_out)
    collect_enabled(inserted->second.loaded.file, *enabled_out);
  return true;
}

bool TargetPatchEngine::query_enabled(const TargetProcessDesc &target,
                                      const std::string &source_key,
                                      std::vector<bool> &enabled_out) const {
  enabled_out.clear();
  if (!active_target_.same_instance(target) || !is_pid_alive(target.pid))
    return false;
  const auto it = sources_.find(source_key);
  if (it == sources_.end())
    return false;
  collect_enabled(it->second.loaded.file, enabled_out);
  return true;
}

bool TargetPatchEngine::has_source(const TargetProcessDesc &target,
                                   const std::string &source_key,
                                   const SourceSignature &signature) const {
  if (!active_target_.same_instance(target) || !is_pid_alive(target.pid))
    return false;
  const auto it = sources_.find(source_key);
  return it != sources_.end() && it->second.signature == signature;
}

int TargetPatchEngine::toggle_entry(const TargetProcessDesc &target,
                                    const std::string &source_key, int index,
                                    bool enabled, std::string &status,
                                    std::vector<bool> *enabled_out) {
  status.clear();
  if (!active_target_.same_instance(target) || !is_pid_alive(target.pid)) {
    status = "target session unavailable";
    return -1;
  }
  auto it = sources_.find(source_key);
  if (it == sources_.end()) {
    status = "patch source not loaded";
    return -1;
  }
  onion_cheat_file_t &file = it->second.loaded.file;
  if (index < 0 || static_cast<size_t>(index) >= file.cheat_count) {
    status = "invalid patch index";
    return -1;
  }

  onion_cheat_entry_t &entry = file.cheats[index];
  int rc = 0;
  if (entry.enabled == enabled) {
    status = std::string(entry.name) + (enabled ? " -> enabled" : " -> disabled");
  } else {
    const game_context_t ctx = make_game_context(active_target_);
    rc = applier_.toggle(ctx, file, index, status, source_key);
  }
  if (enabled_out)
    collect_enabled(file, *enabled_out);
  return rc;
}

void TargetPatchEngine::on_target_exited(pid_t pid, std::string_view title_id) {
  if (active_target_.pid <= 0)
    return;
  if (active_target_.pid == pid ||
      (!title_id.empty() && active_target_.title_id == title_id &&
       !is_pid_alive(active_target_.pid))) {
    reset();
  }
}

void TargetPatchEngine::reset() {
  sources_.clear();
  applier_.clear_ownership();
  active_target_ = {};
}

} // namespace onion::patch
