#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "cheats/cheat_engine.h"
#include "cheats/cheat_types.hpp"
#include "cheats/runtime.h"

namespace onion::cheats {

struct FileSignature {
  std::string path;
  uint64_t size = 0;
  uint64_t inode = 0;
  int64_t mtime = 0;
  int64_t mtime_nsec = 0;
  int64_t ctime = 0;
  int64_t ctime_nsec = 0;

  bool same_identity(const FileSignature &o) const {
    return size == o.size && inode == o.inode && mtime == o.mtime &&
           mtime_nsec == o.mtime_nsec && ctime == o.ctime &&
           ctime_nsec == o.ctime_nsec;
  }
  bool operator==(const FileSignature &o) const {
    return path == o.path && same_identity(o);
  }
  bool operator!=(const FileSignature &o) const { return !(*this == o); }
};

struct CheatSourceDescriptor {
  std::string path;
  std::string source_id;
  std::string process;
  int extension_rank = -1;
};

/**
 * Resolves flat cheat paths and loads format-specific files
 * via CheatParserFactory (Strategy: json / shn / mc4 / ShnExt / Illusion XML).
 */
class CheatRepository {
public:
  static std::vector<CheatSourceDescriptor>
  resolve_browse(const GameKey &game);

  static std::vector<CheatSourceDescriptor>
  resolve_runtime(const GameKey &game, const ProcessIdentity &process);

  static bool file_exists(const std::string &path);
  static bool stat_signature(const std::string &path, FileSignature &out);

  /** Load path for the active game into out (clears out first). 0 = ok. */
  static int load_file(const std::string &path, onion_cheat_file_t &out,
                      const GameKey &game);

  static void ensure_cheats_dir();
  /** Copy HENCC json/shn/mc4 files into ONION_CHEATS_DIR, keeping names. */
  static int flatten_install_tree(const std::string &root,
                                onion_cheat_progress_fn progress,
                                void *progress_user,
                                onion_cheat_cancel_fn should_cancel,
                                void *cancel_user);
};

} // namespace onion::cheats
