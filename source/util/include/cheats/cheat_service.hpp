#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "cheats/cheat_repository.hpp"
#include "cheats/cheat_types.hpp"
#include "cheats/target_patch_client.hpp"

namespace onion::cheats {

struct LoadedCheatFile {
  std::string path;
  FileSignature signature;
  onion_cheat_filename_t filename{};
  onion_cheat_file_t file{};

  LoadedCheatFile() { file.master_code_id = -1; }
  ~LoadedCheatFile() { onion_cheat_file_clear(&file); }
  LoadedCheatFile(const LoadedCheatFile &) = delete;
  LoadedCheatFile &operator=(const LoadedCheatFile &) = delete;
};

/** Routes explicit read-only browse requests and one writable runtime session. */
class CheatService {
public:
  using PidAliveFn = std::function<bool(pid_t)>;

  explicit CheatService(const ICheatRuntime *runtime = nullptr,
                        PidAliveFn pid_alive = nullptr);
  ~CheatService();

  static CheatService &instance();

  void ensure_dir();
  int serialize_list(const CheatRequest &request, std::string &out_json);
  int export_list(const CheatRequest &request, const std::string &out_path);

  int toggle(const std::string &session_id, const std::string &cheat_key,
             bool enabled, std::string &status);
  void on_app_exited(pid_t pid, const std::string &title_id);

  CheatService(const CheatService &) = delete;
  CheatService &operator=(const CheatService &) = delete;

private:
  struct RuntimeState {
    GameKey game;
    ProcessIdentity process;
    std::string session_id;
    std::vector<std::unique_ptr<LoadedCheatFile>> files;
  };

  bool is_pid_alive(pid_t pid) const;
  bool sync_runtime_files_locked(RuntimeState &state);
  int format_list_json(
      const CheatListMetadata &metadata,
      const std::vector<std::unique_ptr<LoadedCheatFile>> &files,
      std::string &out_json) const;
  int ensure_runtime_locked(const CheatRequest &request);
  bool disable_files_locked(
      const GameKey &game, const ProcessIdentity &process,
      std::vector<std::unique_ptr<LoadedCheatFile>> &files,
      const std::set<std::string> *keep_paths, const char *reason);
  void clear_runtime_locked(bool restore_memory);

  PidAliveFn pid_alive_;
  std::unique_ptr<ITargetPatchClient> patch_client_;
  mutable std::mutex mu_;
  std::unique_ptr<RuntimeState> runtime_;
  uint64_t next_session_id_ = 1;
};

} // namespace onion::cheats
