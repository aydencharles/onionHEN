/* Copyright (C) 2026 OnionHEN
 *
 * Standalone PS-Game-Patch (XML Patch) subsystem:
 *   - Independent storage: /data/OnionHEN/patches/xml/ (XML files)
 *                          /data/OnionHEN/patches/state/ (per-TitleID JSON toggles)
 *   - Distinct lifecycle from runtime cheats:
 *       * Pre-configurable while the game is not running (Browse mode canToggle=true)
 *       * Automatically applied on game launch (BigAppStarted -> applyOnLaunch)
 *       * Live toggleable + original-byte reversible while the game is running
 *       * Never mutates upstream XML files so updates preserve user choices
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "cheats/cheat_applier.hpp"
#include "cheats/cheat_engine.h"
#include "cheats/cheat_repository.hpp"
#include "cheats/cheat_types.hpp"
#include "cheats/i_cheat_runtime.hpp"

namespace onion::cheats {

struct PsGamePatchXmlSummary {
  std::vector<std::string> title_ids;
  std::string game_title;
};

/** Parse <TitleID><ID>...</ID></TitleID> and first <Metadata Title="..."> from a PS-Game-Patch XML buffer. */
bool inspectPsGamePatchXmlSummary(const uint8_t *data, size_t size,
                                  PsGamePatchXmlSummary &out);

struct InstalledPatchGame {
  std::string title_id;
  std::string game_title;
  size_t enabled_count = 0;
};

struct PatchStateMap {
  std::map<std::string, bool> enabled;
};

class PatchStateStore {
public:
  explicit PatchStateStore(std::string state_dir = {});

  bool load(const std::string &title_id, PatchStateMap &out) const;
  bool save(const std::string &title_id, const PatchStateMap &state) const;
  size_t countEnabled(const std::string &title_id) const;

  const std::string &stateDir() const { return state_dir_; }

private:
  std::string pathFor(const std::string &title_id) const;
  std::string state_dir_;
};

class XmlPatchRepository {
public:
  explicit XmlPatchRepository(std::string xml_dir = {},
                              std::string state_dir = {});

  std::vector<std::string> resolveFilesForTitle(
      const std::string &title_id, const std::string &version) const;
  std::vector<InstalledPatchGame> listInstalledGames() const;

  const std::string &xmlDir() const { return xml_dir_; }

private:
  std::string xml_dir_;
  std::string state_dir_;
};

struct XmlPatchApplySummary {
  size_t enabled_total = 0;
  size_t applied = 0;
  size_t failed = 0;
  std::string game_name;
};

class XmlPatchService {
public:
  using PidAliveFn = std::function<bool(pid_t)>;

  static XmlPatchService &instance();

  XmlPatchService(std::string xml_dir = {}, std::string state_dir = {},
                  const ICheatRuntime *runtime = nullptr,
                  PidAliveFn pid_alive = nullptr,
                  int module_wait_timeout_ms = 2500,
                  int module_wait_poll_ms = 50);
  ~XmlPatchService();

  XmlPatchService(const XmlPatchService &) = delete;
  XmlPatchService &operator=(const XmlPatchService &) = delete;

  void ensureDirs() const;

  /** Export all games that have installed XML patches under patches/xml/. */
  int exportInstalledGames(const std::string &out_path) const;

  /**
   * Export matching XML patches for request.game (both Browse and Runtime
   * produce canToggle=true because XML patches have persistent pre-launch state).
   */
  int exportGamePatches(const CheatRequest &request,
                        const std::string &out_path);

  /**
   * Persist enabled state for patch_key; if a matching game process is running,
   * also apply or restore live memory via CheatApplier.
   */
  int setPatchEnabled(const GameKey &game, const std::string &patch_key,
                      bool enabled,
                      const std::optional<ProcessIdentity> &process,
                      std::string &status);

  /**
   * Auto-apply all persistently enabled XML patches when a Big App starts.
   * Returns 0 on fast no-op or completion, negative only on invalid arguments.
   */
  int applyOnLaunch(const GameKey &game, const ProcessIdentity &process,
                    XmlPatchApplySummary &summary);

  /** Clear runtime tracking when a game process exits. */
  void onAppExited(pid_t pid, const std::string &title_id);

private:
  struct LoadedXmlFile {
    std::string path;
    FileSignature signature;
    onion_cheat_file_t file{};
    std::vector<std::string> patch_keys;

    LoadedXmlFile() = default;
    ~LoadedXmlFile() { onion_cheat_file_clear(&file); }
    LoadedXmlFile(const LoadedXmlFile &) = delete;
    LoadedXmlFile &operator=(const LoadedXmlFile &) = delete;
  };

  struct RuntimeSession {
    GameKey game;
    ProcessIdentity process;
    game_context_t context{};
    std::vector<std::unique_ptr<LoadedXmlFile>> files;
    CheatApplier applier;

    explicit RuntimeSession(const ICheatRuntime *rt) : applier(rt) {}
  };

  bool isPidAlive(pid_t pid) const;
  int loadMatchingXmlLocked(const GameKey &game,
                            std::vector<std::unique_ptr<LoadedXmlFile>> &out) const;
  bool ensureRuntimeLocked(const GameKey &game, const ProcessIdentity &process);
  void syncRuntimeEnabledFromStateLocked(const PatchStateMap &state);
  bool waitForModule(pid_t pid, int32_t appid, const char *module_name) const;

  std::string xml_dir_;
  std::string state_dir_;
  const ICheatRuntime *runtime_backend_ = nullptr;
  PidAliveFn pid_alive_;
  int module_wait_timeout_ms_ = 2500;
  int module_wait_poll_ms_ = 50;

  mutable std::mutex mu_;
  std::unique_ptr<RuntimeSession> runtime_;
};

} // namespace onion::cheats
