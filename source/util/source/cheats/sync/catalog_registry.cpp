#include "cheats/sync/cheat_catalog_registry.hpp"

#include <cstring>

namespace onion::cheats::sync {

const ICheatCatalog &hen_cheats_collection();
const ICheatCatalog &ps_game_patch_catalog();

const ICheatCatalog &CheatCatalogRegistry::primary() {
  return hen_cheats_collection();
}

const ICheatCatalog *CheatCatalogRegistry::find(const char *id) {
  if (!id || !id[0]) {
    return &primary();
  }
  const ICheatCatalog &primary_cat = primary();
  if (std::strcmp(id, primary_cat.id()) == 0) {
    return &primary_cat;
  }
  const ICheatCatalog &patch_cat = ps_game_patch_catalog();
  if (std::strcmp(id, patch_cat.id()) == 0) {
    return &patch_cat;
  }
  return nullptr;
}

} // namespace onion::cheats::sync
