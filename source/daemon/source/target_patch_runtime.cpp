/* Copyright (C) 2026 OnionHEN / LightningMods */

#include "target_patch_runtime.hpp"

#include "daemon_ops.hpp"
#include "onion_cjson.hpp"

#include <onion/ipc_client.hpp>
#include <onion/log.h>
#include <onion/notify.h>
#include <onion/patch_engine.hpp>
#include <onion/proc_query.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace onion::daemon::target_runtime {
namespace {

class DaemonTargetKernelOps final : public onion::target::ITargetKernelOps {
public:
  bool is_alive(pid_t pid) const override {
    return target_kernel_is_alive(pid);
  }
  uint64_t proc_generation(pid_t pid) const override {
    return onion_proc_generation(pid);
  }
  bool read_ucred(pid_t pid,
                  onion::target::TargetCredSnapshot &out) const override {
    return target_kernel_read_ucred(pid, out);
  }
  bool write_ucred(pid_t pid,
                   const onion::target::TargetCredSnapshot &in) const override {
    return target_kernel_write_ucred(pid, in);
  }
  bool apply_elevated_ucred(pid_t pid, bool clear_ngroups) const override {
    return target_kernel_apply_elevated(pid, clear_ngroups);
  }
  bool escape_sandbox_root(pid_t pid) const override {
    return target_kernel_escape_root(pid);
  }
};

struct PendingLaunchSource {
  std::string source_key;
  onion::patch::SourceSignature signature{};
  onion::patch::OwnedCheatFile parsed;
  std::vector<int> enabled_indices;
  std::vector<bool> finished;
};

struct LaunchPatchSession {
  pid_t pid = -1;
  uint64_t generation = 0;
  std::string game_version;
  std::string game_name;
  std::vector<PendingLaunchSource> sources;
};

DaemonTargetKernelOps &kernel_ops() {
  static DaemonTargetKernelOps ops;
  return ops;
}

std::mutex &patch_state_mutex() {
  static std::mutex mu;
  return mu;
}

onion::patch::TargetPatchEngine &patch_engine() {
  static onion::patch::TargetPatchEngine engine(
      &onion::cheats::default_cheat_runtime(),
      [](pid_t pid) { return onion_proc_is_alive(pid); });
  return engine;
}

LaunchPatchSession &launch_session() {
  static LaunchPatchSession session;
  return session;
}

uint64_t parse_u64_str(const char *s) {
  if (!s || !s[0])
    return 0;
  char *end = nullptr;
  errno = 0;
  const unsigned long long val = std::strtoull(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0')
    return 0;
  return static_cast<uint64_t>(val);
}

onion::patch::TargetProcessDesc parse_target_desc(const cJSON *json) {
  onion::patch::TargetProcessDesc desc{};
  desc.pid = onion_cjson::int_item(json, "pid", -1);
  desc.app_id = onion_cjson::int_item(json, "appid", -1);
  desc.title_id = onion_cjson::string_item(json, "tid", "");
  desc.version = onion_cjson::string_item(json, "version", "");
  desc.process_name = onion_cjson::string_item(json, "process", "");
  desc.generation =
      parse_u64_str(onion_cjson::string_item(json, "generation", ""));
  if (desc.generation == 0 && desc.pid > 0)
    desc.generation = onion_proc_generation(desc.pid);
  return desc;
}

onion::patch::SourceSignature parse_signature(const cJSON *json) {
  onion::patch::SourceSignature sig{};
  sig.mtime_sec = static_cast<int64_t>(
      parse_u64_str(onion_cjson::string_item(json, "mtime_sec", "0")));
  sig.mtime_nsec = static_cast<int64_t>(
      parse_u64_str(onion_cjson::string_item(json, "mtime_nsec", "0")));
  sig.size = parse_u64_str(onion_cjson::string_item(json, "size", "0"));
  return sig;
}

void add_enabled_array(cJSON *obj, const char *field,
                       const std::vector<bool> &enabled) {
  cJSON *arr = cJSON_AddArrayToObject(obj, field);
  if (!arr)
    return;
  for (bool on : enabled) {
    cJSON_AddItemToArray(arr, cJSON_CreateBool(on));
  }
}

} // namespace

onion::target::TargetCredManager &cred_manager() {
  static onion::target::TargetCredManager mgr(kernel_ops());
  return mgr;
}

bool is_module_mapped(pid_t pid, int32_t app_id, const char *module_name) {
  if (!module_name || !module_name[0])
    return true;
  const auto &rt = onion::cheats::default_cheat_runtime();
  util_module_info_t info{};
  if (rt.find_module(pid, module_name, &info) == 0)
    return true;
  pid_t resolved_pid = -1;
  return app_id > 0 &&
         rt.find_module_in_app(app_id, module_name, &resolved_pid, &info) == 0;
}

std::string handle_patch_sync_rpc(const cJSON *req_json, bool &error_out) {
  error_out = true;
  const onion::patch::TargetProcessDesc target = parse_target_desc(req_json);
  const cJSON *sources = cJSON_GetObjectItemCaseSensitive(req_json, "sources");
  if (!target.valid() || !cJSON_IsArray(sources)) {
    return "invalid target sync request";
  }

  cJSON *resp = cJSON_CreateObject();
  cJSON *out_sources = cJSON_AddArrayToObject(resp, "sources");
  bool ok = (resp != nullptr && out_sources != nullptr);

  const bool locked = cred_manager().with_exclusive_target(
      target.pid, target.generation, [&] {
        std::lock_guard<std::mutex> lock(patch_state_mutex());
        auto &engine = patch_engine();
        const int count = cJSON_GetArraySize(sources);
        for (int i = 0; i < count && ok; ++i) {
          const cJSON *src = cJSON_GetArrayItem(sources, i);
          const std::string key = onion_cjson::string_item(src, "key", "");
          const onion::patch::SourceSignature sig = parse_signature(src);
          const char *hex = onion_cjson::string_item(src, "hex", "");
          if (key.empty()) {
            ok = false;
            break;
          }

          std::vector<bool> enabled;
          if (engine.has_source(target, key, sig) && (!hex || !hex[0])) {
            ok = engine.query_enabled(target, key, enabled);
          } else {
            onion::patch::OwnedCheatFile decoded;
            if (!hex || !hex[0] ||
                !onion::patch::decode_cheat_file_hex(hex, decoded.file)) {
              ok = false;
              break;
            }
            ok = engine.upsert_source(target, key, sig, std::move(decoded),
                                      &enabled);
          }
          if (!ok)
            break;

          cJSON *entry_obj = cJSON_CreateObject();
          cJSON_AddStringToObject(entry_obj, "key", key.c_str());
          add_enabled_array(entry_obj, "enabled", enabled);
          cJSON_AddItemToArray(out_sources, entry_obj);
        }
      });

  if (!locked || !ok) {
    cJSON_Delete(resp);
    return "target unavailable or invalid patch payload";
  }
  error_out = false;
  return onion_cjson::print_owned(resp);
}

std::string handle_patch_toggle_rpc(const cJSON *req_json, bool &error_out) {
  error_out = true;
  const onion::patch::TargetProcessDesc target = parse_target_desc(req_json);
  const std::string key = onion_cjson::string_item(req_json, "key", "");
  const onion::patch::SourceSignature sig = parse_signature(req_json);
  const int index = onion_cjson::int_item(req_json, "index", -1);
  const bool want_enabled = onion_cjson::bool_item(req_json, "enabled");
  const char *hex = onion_cjson::string_item(req_json, "hex", "");
  if (!target.valid() || key.empty() || index < 0) {
    return "invalid target toggle request";
  }

  int toggle_rc = -1;
  std::string status = "target unavailable";
  std::vector<bool> enabled;

  const bool locked = cred_manager().with_exclusive_target(
      target.pid, target.generation, [&] {
        std::lock_guard<std::mutex> lock(patch_state_mutex());
        auto &engine = patch_engine();
        if (!engine.has_source(target, key, sig)) {
          onion::patch::OwnedCheatFile decoded;
          if (!hex || !hex[0] ||
              !onion::patch::decode_cheat_file_hex(hex, decoded.file) ||
              !engine.upsert_source(target, key, sig, std::move(decoded))) {
            status = "failed to load patch source";
            return;
          }
        }
        toggle_rc = engine.toggle_entry(target, key, index, want_enabled,
                                        status, &enabled);
      });

  cJSON *resp = cJSON_CreateObject();
  cJSON_AddStringToObject(resp, "status", status.c_str());
  add_enabled_array(resp, "enabled", enabled);
  error_out = (!locked || toggle_rc != 0);
  return onion_cjson::print_owned(resp);
}

void handle_patch_clear(pid_t pid, std::string_view title_id) {
  std::lock_guard<std::mutex> lock(patch_state_mutex());
  patch_engine().on_target_exited(pid, title_id);
  if (launch_session().pid == pid)
    launch_session() = {};
}

void prepare_launch_patches(const onion::target::TargetIdentity &identity) {
  {
    std::lock_guard<std::mutex> lock(patch_state_mutex());
    launch_session() = {};
  }

  std::string json_str;
  if (!IPC_Client::get_instance(true).compile_launch_patches(
          identity.title_id, identity.process_name, json_str) ||
      json_str.empty()) {
    return;
  }

  onion_cjson::Root root(json_str);
  if (!root)
    return;
  const cJSON *sources = cJSON_GetObjectItemCaseSensitive(root.get(), "sources");
  if (!cJSON_IsArray(sources) || cJSON_GetArraySize(sources) == 0)
    return;

  LaunchPatchSession next;
  next.pid = identity.pid;
  next.generation = identity.generation;
  next.game_version = onion_cjson::string_item(root.get(), "version", "");
  next.game_name = onion_cjson::string_item(root.get(), "name", "");

  const int count = cJSON_GetArraySize(sources);
  for (int i = 0; i < count; ++i) {
    const cJSON *src = cJSON_GetArrayItem(sources, i);
    PendingLaunchSource item;
    item.source_key = onion_cjson::string_item(src, "key", "");
    item.signature = parse_signature(src);
    const char *hex = onion_cjson::string_item(src, "hex", "");
    const cJSON *indices = cJSON_GetObjectItemCaseSensitive(src, "indices");
    if (item.source_key.empty() || !hex || !hex[0] || !cJSON_IsArray(indices) ||
        !onion::patch::decode_cheat_file_hex(hex, item.parsed.file)) {
      continue;
    }
    const int idx_count = cJSON_GetArraySize(indices);
    for (int k = 0; k < idx_count; ++k) {
      const cJSON *idx_item = cJSON_GetArrayItem(indices, k);
      if (cJSON_IsNumber(idx_item) && idx_item->valueint >= 0 &&
          static_cast<size_t>(idx_item->valueint) <
              item.parsed.file.cheat_count) {
        item.enabled_indices.push_back(idx_item->valueint);
      }
    }
    if (!item.enabled_indices.empty()) {
      item.finished.assign(item.enabled_indices.size(), false);
      next.sources.push_back(std::move(item));
    }
  }

  std::lock_guard<std::mutex> lock(patch_state_mutex());
  launch_session() = std::move(next);
}

onion::target::LaunchPatchProgress
step_launch_patches(const onion::target::TargetIdentity &identity,
                    const onion::target::SessionCancelToken &token) {
  onion::target::LaunchPatchProgress progress{};
  std::unique_lock<std::mutex> state_lock(patch_state_mutex());
  LaunchPatchSession &sess = launch_session();
  if (sess.pid != identity.pid || sess.sources.empty())
    return progress;

  for (auto &src : sess.sources) {
    for (size_t i = 0; i < src.enabled_indices.size(); ++i) {
      ++progress.total_enabled;
      if (src.finished[i]) {
        ++progress.applied;
        continue;
      }
      if (token.cancelled())
        return progress;

      const int entry_idx = src.enabled_indices[i];
      const char *mod_name = src.parsed.file.cheats[entry_idx].module_name[0]
                                 ? src.parsed.file.cheats[entry_idx].module_name
                                 : identity.process_name.c_str();
      state_lock.unlock();
      const bool mapped = is_module_mapped(
          identity.pid, static_cast<int32_t>(identity.app_id), mod_name);
      if (!mapped) {
        ++progress.pending_modules;
        state_lock.lock();
        if (sess.pid != identity.pid)
          return progress;
        continue;
      }

      bool applied_ok = false;
      (void)cred_manager().with_exclusive_target(
          identity.pid, identity.generation, [&] {
            std::lock_guard<std::mutex> inner_lock(patch_state_mutex());
            if (sess.pid != identity.pid)
              return;
            onion::patch::TargetProcessDesc desc;
            desc.pid = identity.pid;
            desc.app_id = static_cast<int32_t>(identity.app_id);
            desc.generation = identity.generation;
            desc.title_id = identity.title_id;
            desc.version = sess.game_version;
            desc.process_name = identity.process_name.empty()
                                    ? std::string("eboot.bin")
                                    : identity.process_name;

            auto &engine = patch_engine();
            if (!engine.has_source(desc, src.source_key, src.signature)) {
              onion::patch::OwnedCheatFile copy;
              const std::string hex =
                  onion::patch::encode_cheat_file_hex(src.parsed.file);
              if (hex.empty() ||
                  !onion::patch::decode_cheat_file_hex(hex, copy.file) ||
                  !engine.upsert_source(desc, src.source_key, src.signature,
                                        std::move(copy))) {
                return;
              }
            }
            std::string status;
            applied_ok =
                (engine.toggle_entry(desc, src.source_key, entry_idx, true,
                                     status) == 0);
            if (!applied_ok) {
              LOG_WARN("[patches] auto-apply failed for '%s' on %s (pid=%d): %s",
                       src.parsed.file.cheats[entry_idx].name,
                       identity.title_id.c_str(),
                       static_cast<int>(identity.pid), status.c_str());
            } else {
              LOG_INFO("[patches] auto-applied '%s' to %s (pid=%d)",
                       src.parsed.file.cheats[entry_idx].name,
                       identity.title_id.c_str(),
                       static_cast<int>(identity.pid));
            }
          });

      state_lock.lock();
      if (sess.pid != identity.pid)
        return progress;
      src.finished[i] = true;
      if (applied_ok)
        ++progress.applied;
      else
        ++progress.failed;
    }
  }
  return progress;
}

void finalize_launch_patches(
    const onion::target::TargetIdentity &identity,
    const onion::target::LaunchPatchProgress &progress) {
  std::string game_label = identity.title_id;
  {
    std::lock_guard<std::mutex> lock(patch_state_mutex());
    if (launch_session().pid == identity.pid &&
        !launch_session().game_name.empty()) {
      game_label = launch_session().game_name;
    }
  }
  if (progress.applied > 0) {
    onion_notify(true, "notify.patches.auto_applied",
                 static_cast<int>(progress.applied), game_label.c_str());
  } else if (progress.failed > 0 || progress.pending_modules > 0) {
    onion_notify(true, "notify.patches.auto_failed",
                 static_cast<int>(progress.failed + progress.pending_modules),
                 game_label.c_str());
  }
}

} // namespace onion::daemon::target_runtime
