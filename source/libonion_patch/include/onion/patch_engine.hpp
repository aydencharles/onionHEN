/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Stateful target memory patch engine hosted exclusively inside daemon, plus
 * compact wire serialization for transferring parsed cheat/XML patch definitions
 * from the unprivileged util compiler process.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

#include "cheats/cheat_applier.hpp"
#include "cheats/cheat_engine.h"
#include "cheats/i_cheat_runtime.hpp"

namespace onion::patch {

struct SourceSignature {
  int64_t mtime_sec = 0;
  int64_t mtime_nsec = 0;
  uint64_t size = 0;

  bool operator==(const SourceSignature &other) const noexcept {
    return mtime_sec == other.mtime_sec && mtime_nsec == other.mtime_nsec &&
           size == other.size;
  }
  bool operator!=(const SourceSignature &other) const noexcept {
    return !(*this == other);
  }
};

struct TargetProcessDesc {
  pid_t pid = -1;
  int32_t app_id = -1;
  uint64_t generation = 0;
  std::string title_id;
  std::string version;
  std::string platform;
  std::string process_name;

  bool valid() const noexcept {
    return pid > 0 && generation != 0 && !process_name.empty();
  }

  bool same_instance(const TargetProcessDesc &other) const noexcept {
    return pid > 0 && pid == other.pid && generation != 0 &&
           generation == other.generation && process_name == other.process_name;
  }
};

struct OwnedCheatFile {
  onion_cheat_file_t file{};

  OwnedCheatFile() noexcept { file.master_code_id = -1; }
  ~OwnedCheatFile() noexcept { onion_cheat_file_clear(&file); }
  OwnedCheatFile(const OwnedCheatFile &) = delete;
  OwnedCheatFile &operator=(const OwnedCheatFile &) = delete;
  OwnedCheatFile(OwnedCheatFile &&other) noexcept : file(other.file) {
    other.file = {};
    other.file.master_code_id = -1;
  }
  OwnedCheatFile &operator=(OwnedCheatFile &&other) noexcept {
    if (this != &other) {
      onion_cheat_file_clear(&file);
      file = other.file;
      other.file = {};
      other.file.master_code_id = -1;
    }
    return *this;
  }
};

/** Compact binary + hex wire codec for onion_cheat_file_t. */
bool encode_cheat_file_binary(const onion_cheat_file_t &file,
                              std::vector<uint8_t> &out);
bool decode_cheat_file_binary(std::span<const uint8_t> encoded,
                              onion_cheat_file_t &out);
std::string encode_cheat_file_hex(const onion_cheat_file_t &file);
bool decode_cheat_file_hex(std::string_view hex, onion_cheat_file_t &out);

/**
 * Single-process target patch executor. Caller serializes external access via
 * TargetProcessCoordinator::with_exclusive_target so all target mutations
 * (Force120Hz, AppJailbreak, SPRX, XML Patches, Cheats) are strictly ordered.
 */
class TargetPatchEngine {
public:
  using PidAliveFn = std::function<bool(pid_t)>;

  explicit TargetPatchEngine(const cheats::ICheatRuntime *runtime = nullptr,
                             PidAliveFn pid_alive = nullptr);

  /**
   * Register or refresh a parsed cheat/patch source for @p target.
   * - If @p target switched to a different (pid, generation, process_name),
   *   drops prior ownership without writing to the old PID.
   * - If @p source_key already exists on the same live target with an identical
   *   signature, keeps existing live enabled states.
   * - If @p source_key's signature changed on the same live target, restores
   *   original bytes for any enabled entries in that source before replacing it.
   */
  bool upsert_source(const TargetProcessDesc &target,
                     const std::string &source_key,
                     const SourceSignature &signature,
                     OwnedCheatFile &&parsed_file,
                     std::vector<bool> *enabled_out = nullptr);

  bool query_enabled(const TargetProcessDesc &target,
                     const std::string &source_key,
                     std::vector<bool> &enabled_out) const;

  bool has_source(const TargetProcessDesc &target,
                  const std::string &source_key,
                  const SourceSignature &signature) const;

  int toggle_entry(const TargetProcessDesc &target,
                   const std::string &source_key, int index, bool enabled,
                   std::string &status,
                   std::vector<bool> *enabled_out = nullptr);

  void on_target_exited(pid_t pid, std::string_view title_id);
  void reset();

private:
  struct SourceState {
    SourceSignature signature{};
    OwnedCheatFile loaded;
  };

  bool is_pid_alive(pid_t pid) const;
  game_context_t make_game_context(const TargetProcessDesc &target) const;
  void collect_enabled(const onion_cheat_file_t &file,
                       std::vector<bool> &out) const;
  void disable_source_entries(const TargetProcessDesc &target,
                              const std::string &source_key,
                              SourceState &state);

  PidAliveFn pid_alive_;
  TargetProcessDesc active_target_{};
  cheats::CheatApplier applier_;
  std::map<std::string, SourceState> sources_;
};

} // namespace onion::patch
