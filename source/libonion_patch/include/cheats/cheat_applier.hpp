#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cheats/cheat_engine.h"
#include "cheats/i_cheat_runtime.hpp"
#include <onion/target_module_info.h>

namespace onion::cheats {

/**
 * Applies / restores cheat and XML patches against a live target process.
 * Owns master-code dependency fixups, address conflict detection, and write verification.
 */
class CheatApplier {
public:
  explicit CheatApplier(const ICheatRuntime *runtime = nullptr);

  /**
   * Toggle cheat at index. Returns 0 on success; status holds human message.
   */
  int toggle(const game_context_t &game, onion_cheat_file_t &file, int index,
             std::string &status, const std::string &source_key = {});

  /** Drop ownership records that cannot be associated with a live source. */
  void clear_ownership();

  /** Drop ownership records belonging only to one source_key. */
  void clear_source_ownership(const std::string &source_key);

private:
  struct ActiveRange {
    pid_t pid = 0;
    uint64_t start = 0;
    size_t length = 0;
    std::string owner;
    std::string source_key;
    int cheat_index = -1;
    size_t patch_index = 0;
    size_t segment_index = 0;
    std::string cheat_name;
    std::vector<uint8_t> original;
    std::vector<uint8_t> applied;
  };

  const ICheatRuntime *runtime_ = nullptr;
  std::vector<ActiveRange> active_ranges_;
};

} // namespace onion::cheats
