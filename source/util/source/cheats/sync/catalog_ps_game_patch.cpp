#include "cheats/sync/i_cheat_catalog.hpp"

#include <cstddef>

namespace onion::cheats::sync {
namespace {

/**
 * Official XML Game Patch catalog (illusionyy/PS-Game-Patch).
 */
class PsGamePatchCatalog final : public ICheatCatalog {
public:
  const char *id() const override { return "ps-game-patch"; }
  const char *default_branch() const override { return "main"; }

  const char *slug_for(CheatMirrorId mirror) const override {
    (void)mirror;
    return "illusionyy/PS-Game-Patch";
  }

  const char *const *flatten_roots(size_t *count) const override {
    static const char *const kRoots[] = {"patches"};
    if (count) {
      *count = 1;
    }
    return kRoots;
  }

  bool is_xml_patch_catalog() const override { return true; }
};

} // namespace

const ICheatCatalog &ps_game_patch_catalog() {
  static const PsGamePatchCatalog kInstance;
  return kInstance;
}

} // namespace onion::cheats::sync
