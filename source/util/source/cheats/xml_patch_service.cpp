/* Copyright (C) 2026 OnionHEN */

#include "cheats/xml_patch_service.hpp"

#include "cheats/i_cheat_parser.hpp"
#include "cheats/runtime.h"
#include "onion_cjson.hpp"

#include <onion/fs.h>
#include <onion/log.h>
#include <onion/platform.h>
#include <onion/tree.h>
#ifndef ONION_HOST_TEST
#include <onion/proc_query.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <map>
#include <set>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

namespace onion::cheats {
namespace {

constexpr size_t kMaxXmlFileBytes = 4 * 1024 * 1024;
constexpr size_t kMaxStateFileBytes = 512 * 1024;

std::string upper_ascii(std::string value) {
  for (char &c : value) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return value;
}

bool valid_title_id(const std::string &title_id) {
  if (title_id.size() < 8 || title_id.size() >= ONION_CHEAT_TITLE_ID_LEN) {
    return false;
  }
  for (char c : title_id) {
    if (!std::isalnum(static_cast<unsigned char>(c))) {
      return false;
    }
  }
  return true;
}

bool ends_with_xml(const char *name) {
  if (!name) {
    return false;
  }
  const size_t len = std::strlen(name);
  return len > 4 && strcasecmp(name + len - 4, ".xml") == 0;
}

bool is_regular_file(const std::string &path, struct stat *st_out = nullptr) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return false;
  }
  if (st_out) {
    *st_out = st;
  }
  return true;
}

bool read_file_bytes(const std::string &path, size_t max_bytes,
                   std::vector<uint8_t> &out) {
  out.clear();
  uint8_t *buf = nullptr;
  size_t size = 0;
  if (!read_file_alloc(path.c_str(), max_bytes, &buf, &size) || !buf) {
    return false;
  }
  out.assign(buf, buf + size);
  std::free(buf);
  return true;
}

bool process_matches_module(const std::string &process_name,
                          const char *module_name) {
  if (!module_name || module_name[0] == '\0') {
    return true;
  }
  if (process_name.empty()) {
    return true;
  }
  if (strcasecmp(process_name.c_str(), module_name) == 0) {
    return true;
  }
  if (onion_cheat_is_eboot_process(process_name.c_str()) &&
      onion_cheat_is_eboot_process(module_name)) {
    return true;
  }
  return false;
}

std::string build_patch_key(const onion_cheat_entry_t &entry,
                          std::map<std::string, size_t> &counts) {
  std::string base = std::string(entry.module_name[0] ? entry.module_name
                                                      : "eboot.bin") +
                     "|" + entry.name;
  const size_t seen = ++counts[base];
  if (seen == 1) {
    return base;
  }
  return base + "#" + std::to_string(seen);
}

void apply_enabled_vec(onion_cheat_file_t &file,
                       const std::vector<bool> &enabled) {
  for (size_t i = 0; i < file.cheat_count; ++i) {
    file.cheats[i].enabled = (i < enabled.size()) ? enabled[i] : false;
  }
}

} // namespace

// ---------------------------------------------------------------------------
// PatchStateStore
// ---------------------------------------------------------------------------

PatchStateStore::PatchStateStore(std::string state_dir)
    : state_dir_(state_dir.empty() ? std::string(ONION_PATCHES_STATE_DIR)
                                   : std::move(state_dir)) {}

std::string PatchStateStore::path_for(const std::string &title_id) const {
  return state_dir_ + "/" + upper_ascii(title_id) + ".json";
}

bool PatchStateStore::load(const std::string &title_id,
                           PatchStateMap &out) const {
  out.enabled.clear();
  const std::string tid = upper_ascii(title_id);
  if (!valid_title_id(tid)) {
    return false;
  }
  std::vector<uint8_t> bytes;
  if (!read_file_bytes(path_for(tid), kMaxStateFileBytes, bytes)) {
    return false;
  }
  std::string text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  onion_cjson::Root root(text);
  if (!root || !cJSON_IsObject(root.get())) {
    return false;
  }
  cJSON *enabled_obj = cJSON_GetObjectItemCaseSensitive(root.get(), "enabled");
  if (!cJSON_IsObject(enabled_obj)) {
    return true;
  }
  for (cJSON *item = enabled_obj->child; item != nullptr; item = item->next) {
    if (item->string && item->string[0] && cJSON_IsTrue(item)) {
      out.enabled[item->string] = true;
    }
  }
  return true;
}

bool PatchStateStore::save(const std::string &title_id,
                           const PatchStateMap &state) const {
  const std::string tid = upper_ascii(title_id);
  if (!valid_title_id(tid)) {
    return false;
  }
  if (!mkdir_tree(state_dir_.c_str())) {
    return false;
  }
  cJSON *root = cJSON_CreateObject();
  cJSON *enabled_obj = nullptr;
  if (!root || !cJSON_AddNumberToObject(root, "version", 1) ||
      !cJSON_AddStringToObject(root, "title_id", tid.c_str()) ||
      !(enabled_obj = cJSON_AddObjectToObject(root, "enabled"))) {
    cJSON_Delete(root);
    return false;
  }
  for (const auto &[key, is_enabled] : state.enabled) {
    if (!is_enabled || key.empty()) {
      continue;
    }
    if (!cJSON_AddBoolToObject(enabled_obj, key.c_str(), true)) {
      cJSON_Delete(root);
      return false;
    }
  }
  const std::string body = onion_cjson::print_owned(root);
  if (body.empty()) {
    return false;
  }
  return write_file_atomic(path_for(tid).c_str(), body.data(), body.size());
}

size_t PatchStateStore::count_enabled(const std::string &title_id) const {
  PatchStateMap state;
  if (!load(title_id, state)) {
    return 0;
  }
  size_t count = 0;
  for (const auto &[key, is_enabled] : state.enabled) {
    if (is_enabled && !key.empty()) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// XmlPatchRepository
// ---------------------------------------------------------------------------

XmlPatchRepository::XmlPatchRepository(std::string xml_dir,
                                       std::string state_dir)
    : xml_dir_(xml_dir.empty() ? std::string(ONION_PATCHES_XML_DIR)
                               : std::move(xml_dir)),
      state_dir_(state_dir.empty() ? std::string(ONION_PATCHES_STATE_DIR)
                                   : std::move(state_dir)) {}

std::vector<std::string> XmlPatchRepository::resolve_files_for_title(
    const std::string &title_id, const std::string &version) const {
  std::vector<std::string> matches;
  const std::string tid = upper_ascii(title_id);
  if (!valid_title_id(tid)) {
    return matches;
  }

  DIR *dir = ::opendir(xml_dir_.c_str());
  if (!dir) {
    return matches;
  }

  char norm_ver[64] = {};
  if (!version.empty()) {
    onion_cheat_normalize_filename_token(version.c_str(), norm_ver,
                                         sizeof(norm_ver));
  }

  while (const struct dirent *ent = ::readdir(dir)) {
    if (ent->d_name[0] == '.' || !ends_with_xml(ent->d_name)) {
      continue;
    }
    const std::string full = xml_dir_ + "/" + ent->d_name;
    if (!is_regular_file(full)) {
      continue;
    }

    /* Fast path: <TITLE_ID>.xml or <TITLE_ID>_<VERSION>.xml matches filename. */
    onion_cheat_filename_t parts{};
    if (onion_cheat_parse_filename(ent->d_name, &parts) == 0) {
      if (strcasecmp(parts.title_id, tid.c_str()) != 0) {
        continue;
      }
      if (parts.version[0] != '\0' && norm_ver[0] != '\0' &&
          std::strcmp(parts.version, norm_ver) != 0) {
        continue;
      }
      matches.push_back(full);
      continue;
    }

    /* Upstream game-named XMLs (e.g. DemonSouls.xml): inspect <TitleID><ID>. */
    std::vector<uint8_t> bytes;
    PsGamePatchXmlSummary summary;
    if (read_file_bytes(full, kMaxXmlFileBytes, bytes) &&
        inspect_ps_game_patch_xml_summary(bytes.data(), bytes.size(), summary)) {
      for (const std::string &id : summary.title_ids) {
        if (id == tid) {
          matches.push_back(full);
          break;
        }
      }
    }
  }
  ::closedir(dir);

  std::sort(matches.begin(), matches.end());
  return matches;
}

std::vector<InstalledPatchGame> XmlPatchRepository::list_installed_games() const {
  std::map<std::string, std::string> games; // title_id -> game_title

  DIR *dir = ::opendir(xml_dir_.c_str());
  if (!dir) {
    return {};
  }

  while (const struct dirent *ent = ::readdir(dir)) {
    if (ent->d_name[0] == '.' || !ends_with_xml(ent->d_name)) {
      continue;
    }
    const std::string full = xml_dir_ + "/" + ent->d_name;
    if (!is_regular_file(full)) {
      continue;
    }
    std::vector<uint8_t> bytes;
    PsGamePatchXmlSummary summary;
    if (!read_file_bytes(full, kMaxXmlFileBytes, bytes) ||
        !inspect_ps_game_patch_xml_summary(bytes.data(), bytes.size(), summary)) {
      continue;
    }
    for (const std::string &tid : summary.title_ids) {
      if (!valid_title_id(tid)) {
        continue;
      }
      auto it = games.find(tid);
      if (it == games.end()) {
        games.emplace(tid, summary.game_title);
      } else if (it->second.empty() && !summary.game_title.empty()) {
        it->second = summary.game_title;
      }
    }
  }
  ::closedir(dir);

  PatchStateStore store(state_dir_);
  std::vector<InstalledPatchGame> out;
  out.reserve(games.size());
  for (auto &[tid, title] : games) {
    InstalledPatchGame item;
    item.title_id = tid;
    item.game_title = title.empty() ? tid : title;
    item.enabled_count = store.count_enabled(tid);
    out.push_back(std::move(item));
  }
  std::sort(out.begin(), out.end(),
            [](const InstalledPatchGame &a, const InstalledPatchGame &b) {
              if (a.enabled_count != b.enabled_count) {
                return a.enabled_count > b.enabled_count;
              }
              return a.title_id < b.title_id;
            });
  return out;
}

// ---------------------------------------------------------------------------
// XmlPatchService
// ---------------------------------------------------------------------------

XmlPatchService &XmlPatchService::instance() {
  static XmlPatchService service;
  return service;
}

XmlPatchService::XmlPatchService(std::string xml_dir, std::string state_dir,
                                 const ICheatRuntime *runtime,
                                 PidAliveFn pid_alive,
                                 int module_wait_timeout_ms,
                                 int module_wait_poll_ms)
    : xml_dir_(xml_dir.empty() ? std::string(ONION_PATCHES_XML_DIR)
                               : std::move(xml_dir)),
      state_dir_(state_dir.empty() ? std::string(ONION_PATCHES_STATE_DIR)
                                   : std::move(state_dir)),
      runtime_backend_(runtime),
      pid_alive_(std::move(pid_alive)),
      module_wait_timeout_ms_(module_wait_timeout_ms),
      module_wait_poll_ms_(module_wait_poll_ms > 0 ? module_wait_poll_ms : 10) {
  if (runtime != nullptr) {
    patch_client_ = make_local_engine_patch_client(
        runtime, [this](pid_t p) { return is_pid_alive(p); });
  } else {
    patch_client_ = make_daemon_ipc_patch_client();
  }
}

XmlPatchService::~XmlPatchService() = default;

void XmlPatchService::ensure_dirs() const {
  (void)mkdir_tree(xml_dir_.c_str());
  (void)mkdir_tree(state_dir_.c_str());
}

bool XmlPatchService::is_pid_alive(pid_t pid) const {
  if (pid <= 0) {
    return false;
  }
  if (pid_alive_) {
    return pid_alive_(pid);
  }
#ifndef ONION_HOST_TEST
  return onion_proc_is_alive(pid);
#else
  return true;
#endif
}

int XmlPatchService::load_matching_xml_locked(
    const GameKey &game,
    std::vector<std::unique_ptr<LoadedXmlFile>> &out) const {
  out.clear();
  XmlPatchRepository repo(xml_dir_, state_dir_);
  const std::vector<std::string> paths =
      repo.resolve_files_for_title(game.title_id, game.version);
  if (paths.empty()) {
    return -1;
  }

  std::map<std::string, size_t> key_counts;
  const std::string tid = upper_ascii(game.title_id);
  for (const std::string &path : paths) {
    auto loaded = std::make_unique<LoadedXmlFile>();
    loaded->path = path;
    if (!CheatRepository::stat_signature(path, loaded->signature)) {
      continue;
    }
    if (CheatParserFactory::load_file(path, loaded->file, tid.c_str(),
                                     game.version.c_str()) < 0) {
      continue;
    }
    loaded->patch_keys.reserve(loaded->file.cheat_count);
    for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
      loaded->patch_keys.push_back(
          build_patch_key(loaded->file.cheats[i], key_counts));
    }
    out.push_back(std::move(loaded));
  }
  return out.empty() ? -1 : 0;
}

bool XmlPatchService::ensure_runtime_locked(const GameKey &game,
                                          const ProcessIdentity &process) {
  if (!process.valid() || !is_pid_alive(process.pid)) {
    return false;
  }
  const std::string tid = upper_ascii(game.title_id);
  const bool same_gen = runtime_ &&
                        (runtime_->process.session_generation == 0 ||
                         process.session_generation == 0 ||
                         runtime_->process.session_generation ==
                             process.session_generation);
  const bool same_elf = runtime_ &&
                        (runtime_->process.process_name.empty() ||
                         process.process_name.empty() ||
                         runtime_->process.process_name ==
                             process.process_name);
  if (runtime_ && upper_ascii(runtime_->game.title_id) == tid &&
      runtime_->game.version == game.version &&
      runtime_->process.pid == process.pid && same_gen && same_elf &&
      is_pid_alive(runtime_->process.pid)) {
    /* Refresh context if process name or generation became available. */
    if (!process.process_name.empty()) {
      runtime_->process.process_name = process.process_name;
    }
    if (runtime_->process.session_generation == 0 &&
        process.session_generation != 0) {
      runtime_->process.session_generation = process.session_generation;
    }
    (void)sync_runtime_files_locked(*runtime_);
    return true;
  }

  std::vector<std::unique_ptr<LoadedXmlFile>> files;
  if (load_matching_xml_locked({tid, game.version}, files) < 0) {
    return false;
  }
  auto session = std::make_unique<RuntimeSession>();
  session->game = {tid, game.version};
  session->process = process;
  session->files = std::move(files);
  (void)sync_runtime_files_locked(*session);
  runtime_ = std::move(session);
  return true;
}

bool XmlPatchService::sync_runtime_files_locked(RuntimeSession &session) {
  if (!patch_client_)
    return false;
  const auto target = to_target_desc(session.game, session.process);
  std::vector<PatchSyncSource> specs;
  specs.reserve(session.files.size());
  for (const auto &loaded : session.files) {
    specs.push_back(
        {loaded->path, to_patch_signature(loaded->signature), &loaded->file});
  }
  std::map<std::string, std::vector<bool>> enabled_by_key;
  if (!patch_client_->sync_sources(target, specs, enabled_by_key))
    return false;
  for (auto &loaded : session.files) {
    const auto it = enabled_by_key.find(loaded->path);
    if (it != enabled_by_key.end()) {
      apply_enabled_vec(loaded->file, it->second);
    }
  }
  return true;
}

bool XmlPatchService::wait_for_module(pid_t pid, int32_t appid,
                                    const char *module_name) const {
  if (!module_name || module_name[0] == '\0') {
    return true;
  }
  const ICheatRuntime *rt = runtime_backend_;
  if (!rt) {
    return true;
  }

  util_module_info_t mod{};
  int elapsed = 0;
  for (;;) {
    if (!is_pid_alive(pid)) {
      return false;
    }
    if (rt->find_module(pid, module_name, &mod) == 0) {
      return true;
    }
    pid_t fallback_pid = 0;
    if (appid > 0 &&
        rt->find_module_in_app(appid, module_name, &fallback_pid, &mod) == 0) {
      return true;
    }
    if (elapsed >= module_wait_timeout_ms_) {
      return false;
    }
    ::usleep(static_cast<useconds_t>(module_wait_poll_ms_) * 1000u);
    elapsed += module_wait_poll_ms_;
  }
}

int XmlPatchService::serialize_installed_games(std::string &out_json) const {
  out_json.clear();
  std::lock_guard<std::mutex> lock(mu_);
  XmlPatchRepository repo(xml_dir_, state_dir_);
  const std::vector<InstalledPatchGame> games = repo.list_installed_games();

  cJSON *root = cJSON_CreateObject();
  cJSON *arr = nullptr;
  if (!root || !(arr = cJSON_AddArrayToObject(root, "games"))) {
    cJSON_Delete(root);
    return -1;
  }
  for (const auto &g : games) {
    cJSON *item = cJSON_CreateObject();
    if (!item ||
        !cJSON_AddStringToObject(item, "titleId", g.title_id.c_str()) ||
        !cJSON_AddStringToObject(item, "name", g.game_title.c_str()) ||
        !cJSON_AddNumberToObject(item, "enabledCount",
                                 static_cast<double>(g.enabled_count)) ||
        !cJSON_AddItemToArray(arr, item)) {
      cJSON_Delete(item);
      cJSON_Delete(root);
      return -1;
    }
  }
  out_json = onion_cjson::print_owned(root);
  return out_json.empty() ? -1 : 0;
}

int XmlPatchService::export_installed_games(const std::string &out_path) const {
  std::string body;
  if (serialize_installed_games(body) < 0) {
    return -1;
  }
  return write_file_atomic(out_path.c_str(), body.data(), body.size()) ? 0 : -1;
}

int XmlPatchService::serialize_game_patches(const CheatRequest &request,
                                            std::string &out_json) {
  out_json.clear();
  std::lock_guard<std::mutex> lock(mu_);
  if (runtime_ && !is_pid_alive(runtime_->process.pid)) {
    runtime_.reset();
  }
  const std::string tid = upper_ascii(request.game.title_id);
  if (!valid_title_id(tid) || request.game.version.empty() ||
      request.game.version == "unknown") {
    return -1;
  }

  const bool is_running =
      request.mode == CheatViewMode::Runtime && request.process &&
      request.process->valid() && is_pid_alive(request.process->pid);

  std::vector<std::unique_ptr<LoadedXmlFile>> browse_files;
  const std::vector<std::unique_ptr<LoadedXmlFile>> *files_ptr = nullptr;
  if (is_running && ensure_runtime_locked({tid, request.game.version}, *request.process)) {
    files_ptr = &runtime_->files;
  } else {
    if (load_matching_xml_locked({tid, request.game.version}, browse_files) < 0) {
      return -1;
    }
    files_ptr = &browse_files;
  }

  PatchStateStore store(state_dir_);
  PatchStateMap persisted;
  (void)store.load(tid, persisted);

  cJSON *root = cJSON_CreateObject();
  cJSON *authors = nullptr;
  cJSON *patches = nullptr;
  if (!root ||
      !cJSON_AddStringToObject(root, "titleId", tid.c_str()) ||
      !cJSON_AddStringToObject(root, "version", request.game.version.c_str()) ||
      !cJSON_AddBoolToObject(root, "running", is_running) ||
      !cJSON_AddBoolToObject(root, "canToggle", true) ||
      !cJSON_AddStringToObject(
          root, "name",
          files_ptr->empty() ? tid.c_str() : files_ptr->front()->file.name) ||
      !(authors = cJSON_AddArrayToObject(root, "authors")) ||
      !(patches = cJSON_AddArrayToObject(root, "patches"))) {
    cJSON_Delete(root);
    return -1;
  }

  std::set<std::string> seen_authors;
  for (const auto &loaded : *files_ptr) {
    for (size_t i = 0; i < loaded->file.author_count; ++i) {
      if (!seen_authors.insert(loaded->file.authors[i]).second) {
        continue;
      }
      cJSON *a = cJSON_CreateString(loaded->file.authors[i]);
      if (!a || !cJSON_AddItemToArray(authors, a)) {
        cJSON_Delete(a);
        cJSON_Delete(root);
        return -1;
      }
    }
  }

  for (const auto &loaded : *files_ptr) {
    for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
      const onion_cheat_entry_t &entry = loaded->file.cheats[i];
      const std::string &key = loaded->patch_keys[i];
      const bool persisted_on =
          persisted.enabled.find(key) != persisted.enabled.end() &&
          persisted.enabled.at(key);
      const bool applied = is_running && entry.enabled;
      const bool effective_enabled = is_running ? (applied || persisted_on) : persisted_on;

      cJSON *item = cJSON_CreateObject();
      if (!item ||
          !cJSON_AddStringToObject(item, "key", key.c_str()) ||
          !cJSON_AddStringToObject(item, "name", entry.name) ||
          !cJSON_AddStringToObject(item, "description", entry.description) ||
          !cJSON_AddStringToObject(item, "module", entry.module_name) ||
          !cJSON_AddBoolToObject(item, "enabled", effective_enabled) ||
          !cJSON_AddBoolToObject(item, "applied", applied) ||
          !cJSON_AddItemToArray(patches, item)) {
        cJSON_Delete(item);
        cJSON_Delete(root);
        return -1;
      }
    }
  }

  out_json = onion_cjson::print_owned(root);
  return out_json.empty() ? -1 : 0;
}

int XmlPatchService::export_game_patches(const CheatRequest &request,
                                       const std::string &out_path) {
  std::string body;
  if (serialize_game_patches(request, body) < 0) {
    return -1;
  }
  return write_file_atomic(out_path.c_str(), body.data(), body.size()) ? 0 : -1;
}

int XmlPatchService::set_patch_enabled(
    const GameKey &game, const std::string &patch_key, bool enabled,
    const std::optional<ProcessIdentity> &process, std::string &status) {
  std::lock_guard<std::mutex> lock(mu_);
  status.clear();
  if (runtime_ && !is_pid_alive(runtime_->process.pid)) {
    runtime_.reset();
  }

  const std::string tid = upper_ascii(game.title_id);
  if (!valid_title_id(tid) || game.version.empty() || patch_key.empty()) {
    status = "invalid patch request";
    return -1;
  }

  /* Verify patch_key exists in matching XMLs for this title + version. */
  std::optional<ProcessIdentity> live_proc;
  if (process && process->valid() && is_pid_alive(process->pid)) {
    live_proc = process;
  } else if (runtime_ && upper_ascii(runtime_->game.title_id) == tid &&
             is_pid_alive(runtime_->process.pid)) {
    live_proc = runtime_->process;
  }

  PatchStateStore store(state_dir_);
  PatchStateMap persisted;
  (void)store.load(tid, persisted);

  if (live_proc && ensure_runtime_locked({tid, game.version}, *live_proc)) {
    for (auto &loaded : runtime_->files) {
      for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
        if (loaded->patch_keys[i] != patch_key) {
          continue;
        }
        auto &entry = loaded->file.cheats[i];
        if (entry.enabled != enabled) {
          std::vector<bool> enabled_vec;
          const int rc = patch_client_->toggle_entry(
              to_target_desc(runtime_->game, runtime_->process), loaded->path,
              to_patch_signature(loaded->signature), loaded->file,
              static_cast<int>(i), enabled, status, &enabled_vec);
          if (!enabled_vec.empty()) {
            apply_enabled_vec(loaded->file, enabled_vec);
          } else if (rc == 0) {
            entry.enabled = enabled;
          }
          if (rc < 0) {
            /*
             * If the target sub-ELF isn't loaded yet (e.g. multi-ELF collection),
             * still persist the user's choice so it applies when that ELF boots.
             */
            const bool module_absent =
                !process_matches_module(runtime_->process.process_name,
                                      entry.module_name);
            if (!module_absent) {
              return -1;
            }
          }
        } else {
          status = std::string(entry.name) +
                   (enabled ? " -> enabled" : " -> disabled");
        }
        if (enabled) {
          persisted.enabled[patch_key] = true;
        } else {
          persisted.enabled.erase(patch_key);
        }
        if (!store.save(tid, persisted)) {
          status = "failed to save patch state";
          return -1;
        }
        return 0;
      }
    }
    status = "patch key not found";
    return -1;
  }

  /* Game not running: validate against XML files and persist for next launch. */
  std::vector<std::unique_ptr<LoadedXmlFile>> files;
  if (load_matching_xml_locked({tid, game.version}, files) < 0) {
    status = "patch file not found";
    return -1;
  }
  for (const auto &loaded : files) {
    for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
      if (loaded->patch_keys[i] != patch_key) {
        continue;
      }
      if (enabled) {
        persisted.enabled[patch_key] = true;
      } else {
        persisted.enabled.erase(patch_key);
      }
      if (!store.save(tid, persisted)) {
        status = "failed to save patch state";
        return -1;
      }
      status = std::string(loaded->file.cheats[i].name) +
               (enabled ? " -> enabled (next launch)" : " -> disabled");
      return 0;
    }
  }
  status = "patch key not found";
  return -1;
}

int XmlPatchService::compile_launch_patches(const GameKey &game,
                                            const std::string &process_name,
                                            std::string &out_json) const {
  out_json.clear();
  const std::string tid = upper_ascii(game.title_id);
  if (!valid_title_id(tid) || game.version.empty()) {
    return -1;
  }

  PatchStateStore store(state_dir_);
  PatchStateMap persisted;
  if (!store.load(tid, persisted) || persisted.enabled.empty()) {
    out_json = "{\"sources\":[]}";
    return 0;
  }

  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::unique_ptr<LoadedXmlFile>> files;
  if (load_matching_xml_locked({tid, game.version}, files) < 0 ||
      files.empty()) {
    out_json = "{\"sources\":[]}";
    return 0;
  }

  const std::string proc_filter =
      process_name.empty() ? std::string("eboot.bin") : process_name;
  cJSON *root = cJSON_CreateObject();
  cJSON *sources = nullptr;
  if (!root ||
      !cJSON_AddStringToObject(root, "version", game.version.c_str()) ||
      !cJSON_AddStringToObject(root, "name", files.front()->file.name) ||
      !(sources = cJSON_AddArrayToObject(root, "sources"))) {
    cJSON_Delete(root);
    return -1;
  }

  for (const auto &loaded : files) {
    std::vector<int> enabled_indices;
    for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
      const std::string &key = loaded->patch_keys[i];
      if (persisted.enabled.find(key) == persisted.enabled.end() ||
          !persisted.enabled.at(key)) {
        continue;
      }
      if (!process_matches_module(proc_filter,
                                  loaded->file.cheats[i].module_name)) {
        continue;
      }
      enabled_indices.push_back(static_cast<int>(i));
    }
    if (enabled_indices.empty())
      continue;

    const std::string hex = onion::patch::encode_cheat_file_hex(loaded->file);
    if (hex.empty())
      continue;

    const auto patch_sig = to_patch_signature(loaded->signature);
    cJSON *src = cJSON_CreateObject();
    cJSON *idx_arr = nullptr;
    if (!src || !cJSON_AddStringToObject(src, "key", loaded->path.c_str()) ||
        !cJSON_AddStringToObject(
            src, "mtime_sec",
            std::to_string(patch_sig.mtime_sec).c_str()) ||
        !cJSON_AddStringToObject(
            src, "mtime_nsec",
            std::to_string(patch_sig.mtime_nsec).c_str()) ||
        !cJSON_AddStringToObject(
            src, "size", std::to_string(patch_sig.size).c_str()) ||
        !cJSON_AddStringToObject(src, "hex", hex.c_str()) ||
        !(idx_arr = cJSON_AddArrayToObject(src, "indices"))) {
      cJSON_Delete(src);
      continue;
    }
    for (int idx : enabled_indices) {
      cJSON_AddItemToArray(idx_arr, cJSON_CreateNumber(idx));
    }
    cJSON_AddItemToArray(sources, src);
  }

  out_json = onion_cjson::print_owned(root);
  return out_json.empty() ? -1 : 0;
}

int XmlPatchService::apply_on_launch(const GameKey &game,
                                   const ProcessIdentity &process,
                                   XmlPatchApplySummary &summary) {
  summary = {};
  const std::string tid = upper_ascii(game.title_id);
  if (!valid_title_id(tid) || game.version.empty() || !process.valid()) {
    return -1;
  }

  /* Fast lock-free-friendly check: if nothing is enabled for this title, exit immediately. */
  PatchStateStore store(state_dir_);
  PatchStateMap persisted;
  if (!store.load(tid, persisted) || persisted.enabled.empty()) {
    return 0;
  }

  std::lock_guard<std::mutex> lock(mu_);
  if (!ensure_runtime_locked({tid, game.version}, process)) {
    return 0;
  }

  if (!runtime_->files.empty()) {
    summary.game_name = runtime_->files.front()->file.name;
  }

  for (auto &loaded : runtime_->files) {
    for (size_t i = 0; i < loaded->file.cheat_count; ++i) {
      const std::string &key = loaded->patch_keys[i];
      if (persisted.enabled.find(key) == persisted.enabled.end() ||
          !persisted.enabled.at(key)) {
        continue;
      }
      auto &entry = loaded->file.cheats[i];
      if (!process_matches_module(process.process_name, entry.module_name)) {
        continue;
      }
      ++summary.enabled_total;
      if (entry.enabled) {
        ++summary.applied;
        continue;
      }
      if (!wait_for_module(process.pid, process.appid, entry.module_name)) {
        LOG_WARN("[patches] auto-apply timed out waiting for module '%s' pid=%d tid=%s",
                 entry.module_name, static_cast<int>(process.pid), tid.c_str());
        ++summary.failed;
        continue;
      }
      std::string status;
      std::vector<bool> enabled_vec;
      if (patch_client_->toggle_entry(
              to_target_desc(runtime_->game, runtime_->process), loaded->path,
              to_patch_signature(loaded->signature), loaded->file,
              static_cast<int>(i), true, status, &enabled_vec) == 0) {
        if (!enabled_vec.empty()) {
          apply_enabled_vec(loaded->file, enabled_vec);
        } else {
          entry.enabled = true;
        }
        ++summary.applied;
        LOG_INFO("[patches] auto-applied '%s' to %s (pid=%d)", entry.name,
                 tid.c_str(), static_cast<int>(process.pid));
      } else {
        ++summary.failed;
        LOG_WARN("[patches] auto-apply failed for '%s' on %s (pid=%d): %s",
                 entry.name, tid.c_str(), static_cast<int>(process.pid),
                 status.c_str());
      }
    }
  }
  return 0;
}

void XmlPatchService::on_app_exited(pid_t pid, const std::string &title_id) {
  std::lock_guard<std::mutex> lock(mu_);
  if (runtime_backend_ != nullptr && patch_client_) {
    patch_client_->clear_target(pid, title_id);
  }
  if (!runtime_) {
    return;
  }
  const std::string tid = upper_ascii(title_id);
  if (runtime_->process.pid == pid ||
      (!tid.empty() && upper_ascii(runtime_->game.title_id) == tid &&
       !is_pid_alive(runtime_->process.pid))) {
    LOG_DEBUG("[patches] cleared runtime session tid=%s pid=%d",
              runtime_->game.title_id.c_str(),
              static_cast<int>(runtime_->process.pid));
    runtime_.reset();
  }
}

} // namespace onion::cheats
