/* Copyright (C) 2026 OnionHEN
 *
 * Standalone PS-Game-Patch (XML Patch) subsystem:
 *   - Independent storage: /data/OnionHEN/patches/xml/ (XML files)
 *                          /data/OnionHEN/patches/state/ (per-TitleID JSON toggles)
 *   - Distinct lifecycle from runtime cheats:
 *       * Pre-configurable while the game is not running (Browse mode canToggle=true)
 *       * Automatically applied on game launch (BigAppStarted -> apply_on_launch)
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

#include "cheats/cheat_engine.h"
#include "cheats/cheat_repository.hpp"
#include "cheats/cheat_types.hpp"
#include "cheats/i_cheat_runtime.hpp"
#include "cheats/target_patch_client.hpp"

namespace onion::cheats {

struct PsGamePatchXmlSummary {
  std::vector<std::string> title_ids;
  std::string game_title;
};

/** Parse <TitleID><ID>...</ID></TitleID> and first <Metadata Title="..."> from a PS-Game-Patch XML buffer. */
bool inspect_ps_game_patch_xml_summary(const uint8_t *data, size_t size,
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
  size_t count_enabled(const std::string &title_id) const;

  const std::string &state_dir() const { return state_dir_; }

private:
  std::string path_for(const std::string &title_id) const;
  std::string state_dir_;
};

class XmlPatchRepository {
public:
  explicit XmlPatchRepository(std::string xml_dir = {},
                              std::string state_dir = {});

  std::vector<std::string> resolve_files_for_title(
      const std::string &title_id, const std::string &version) const;
  std::vector<InstalledPatchGame> list_installed_games() const;

  const std::string &xml_dir() const { return xml_dir_; }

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

  void ensure_dirs() const;

  /** Serialize all games that have installed XML patches under patches/xml/. */
  int serialize_installed_games(std::string &out_json) const;
  int export_installed_games(const std::string &out_path) const;

  /**
   * Serialize/export matching XML patches for request.game (both Browse and Runtime
   * produce canToggle=true because XML patches have persistent pre-launch state).
   */
  int serialize_game_patches(const CheatRequest &request,
                             std::string &out_json);
  int export_game_patches(const CheatRequest &request,
                        const std::string &out_path);

  /**
   * Persist enabled state for patch_key; if a matching game process is running,
   * also apply or restore live memory via CheatApplier.
   */
  int set_patch_enabled(const GameKey &game, const std::string &patch_key,
                      bool enabled,
                      const std::optional<ProcessIdentity> &process,
                      std::string &status);

  /**
   * Compile all persistently enabled XML patches for @p game + @p process_name
   * into a compact JSON+hex payload consumed by daemon's BigAppSessionCoordinator.
   * Pure userland disk/XML parse — never touches target memory or kernel state.
   */
  int compile_launch_patches(const GameKey &game,
                             const std::string &process_name,
                             std::string &out_json) const;

  /**
   * Auto-apply all persistently enabled XML patches when a Big App starts.
   * Returns 0 on fast no-op or completion, negative only on invalid arguments.
   */
  int apply_on_launch(const GameKey &game, const ProcessIdentity &process,
                    XmlPatchApplySummary &summary);

  /** Clear runtime tracking when a game process exits. */
  void on_app_exited(pid_t pid, const std::string &title_id);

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
    std::vector<std::unique_ptr<LoadedXmlFile>> files;
  };

  bool is_pid_alive(pid_t pid) const;
  int load_matching_xml_locked(const GameKey &game,
                            std::vector<std::unique_ptr<LoadedXmlFile>> &out) const;
  bool ensure_runtime_locked(const GameKey &game, const ProcessIdentity &process);
  bool sync_runtime_files_locked(RuntimeSession &session);
  bool wait_for_module(pid_t pid, int32_t appid, const char *module_name) const;

  std::string xml_dir_;
  std::string state_dir_;
  const ICheatRuntime *runtime_backend_ = nullptr;
  PidAliveFn pid_alive_;
  std::unique_ptr<ITargetPatchClient> patch_client_;
  int module_wait_timeout_ms_ = 2500;
  int module_wait_poll_ms_ = 50;

  mutable std::mutex mu_;
  std::unique_ptr<RuntimeSession> runtime_;
};

} // namespace onion::cheats
