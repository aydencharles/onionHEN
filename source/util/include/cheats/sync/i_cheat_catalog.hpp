#pragma once

#include "cheats/sync/types.hpp"

#include <cstddef>

namespace onion::cheats::sync {

/**
 * Strategy: one cheat *source* (which repo), not which host.
 *
 * Implementations may mention owner/repo slugs and layout. Callers outside
 * the catalog .cpp must not hard-code those details.
 */
class ICheatCatalog {
public:
  virtual ~ICheatCatalog() = default;

  /** Stable filesystem-safe id, e.g. "hen-cheats-collection". */
  virtual const char *id() const = 0;

  virtual const char *default_branch() const = 0;

  /**
   * owner/repo slug used by ICheatMirror to build an archive URL.
   * Override per mirror when a host uses a different path.
   */
  virtual const char *slug_for(CheatMirrorId mirror) const = 0;

  /** Relative archive directories handed to the existing flatten installer. */
  virtual const char *const *flatten_roots(size_t *count) const = 0;

  /** True when the catalog installs XML game patches instead of cheat files. */
  virtual bool is_xml_patch_catalog() const { return false; }
};

} // namespace onion::cheats::sync
