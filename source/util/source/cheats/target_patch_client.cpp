/* Copyright (C) 2026 OnionHEN / LightningMods */

#include "cheats/target_patch_client.hpp"

#include "onion_cjson.hpp"

#include <onion/ipc_client.hpp>
#include <onion/log.h>

#include <mutex>

namespace onion::cheats {
namespace {

void write_target_fields(cJSON *obj,
                         const onion::patch::TargetProcessDesc &target) {
  cJSON_AddNumberToObject(obj, "pid", target.pid);
  cJSON_AddNumberToObject(obj, "appid", target.app_id);
  cJSON_AddStringToObject(obj, "tid", target.title_id.c_str());
  cJSON_AddStringToObject(obj, "version", target.version.c_str());
  cJSON_AddStringToObject(obj, "process", target.process_name.c_str());
  cJSON_AddStringToObject(obj, "generation",
                          std::to_string(target.generation).c_str());
}

void write_sig_fields(cJSON *obj, const onion::patch::SourceSignature &sig) {
  cJSON_AddStringToObject(obj, "mtime_sec",
                          std::to_string(sig.mtime_sec).c_str());
  cJSON_AddStringToObject(obj, "mtime_nsec",
                          std::to_string(sig.mtime_nsec).c_str());
  cJSON_AddStringToObject(obj, "size", std::to_string(sig.size).c_str());
}

std::vector<bool> read_enabled_array(const cJSON *arr) {
  std::vector<bool> out;
  if (!cJSON_IsArray(arr))
    return out;
  const int n = cJSON_GetArraySize(arr);
  out.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) {
    out.push_back(cJSON_IsTrue(cJSON_GetArrayItem(arr, i)));
  }
  return out;
}

class DaemonIpcPatchClient final : public ITargetPatchClient {
public:
  bool sync_sources(
      const onion::patch::TargetProcessDesc &target,
      const std::vector<PatchSyncSource> &sources,
      std::map<std::string, std::vector<bool>> &enabled_by_key) override {
    enabled_by_key.clear();
    if (!target.valid())
      return false;

    auto send_once = [&](bool force_hex) -> bool {
      cJSON *req = cJSON_CreateObject();
      cJSON *arr = cJSON_AddArrayToObject(req, "sources");
      if (!req || !arr) {
        cJSON_Delete(req);
        return false;
      }
      write_target_fields(req, target);
      for (const PatchSyncSource &src : sources) {
        if (!src.file || src.key.empty()) {
          cJSON_Delete(req);
          return false;
        }
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "key", src.key.c_str());
        write_sig_fields(item, src.signature);
        bool need_hex = force_hex;
        if (!need_hex) {
          std::lock_guard<std::mutex> lock(cache_mu_);
          if (!cached_target_.same_instance(target)) {
            need_hex = true;
          } else {
            const auto it = cached_sigs_.find(src.key);
            need_hex =
                (it == cached_sigs_.end() || it->second != src.signature);
          }
        }
        if (need_hex) {
          const std::string hex =
              onion::patch::encode_cheat_file_hex(*src.file);
          if (hex.empty()) {
            cJSON_Delete(item);
            cJSON_Delete(req);
            return false;
          }
          cJSON_AddStringToObject(item, "hex", hex.c_str());
        }
        cJSON_AddItemToArray(arr, item);
      }

      const std::string req_str = onion_cjson::print_owned(req);
      std::string resp_str;
      if (req_str.empty() ||
          !IPC_Client::get_instance(false).sync_target_patches(req_str,
                                                               resp_str)) {
        return false;
      }
      onion_cjson::Root resp(resp_str);
      const cJSON *resp_sources =
          resp ? cJSON_GetObjectItemCaseSensitive(resp.get(), "sources")
               : nullptr;
      if (!cJSON_IsArray(resp_sources))
        return false;

      const int n = cJSON_GetArraySize(resp_sources);
      for (int i = 0; i < n; ++i) {
        const cJSON *entry = cJSON_GetArrayItem(resp_sources, i);
        const std::string key = onion_cjson::string_item(entry, "key", "");
        if (!key.empty()) {
          enabled_by_key[key] = read_enabled_array(
              cJSON_GetObjectItemCaseSensitive(entry, "enabled"));
        }
      }

      std::lock_guard<std::mutex> lock(cache_mu_);
      if (!cached_target_.same_instance(target)) {
        cached_target_ = target;
        cached_sigs_.clear();
      }
      for (const PatchSyncSource &src : sources) {
        cached_sigs_[src.key] = src.signature;
      }
      return true;
    };

    if (send_once(/*force_hex=*/false))
      return true;
    return send_once(/*force_hex=*/true);
  }

  int toggle_entry(const onion::patch::TargetProcessDesc &target,
                   const std::string &key,
                   const onion::patch::SourceSignature &signature,
                   const onion_cheat_file_t &file, int index, bool enabled,
                   std::string &status,
                   std::vector<bool> *enabled_out) override {
    if (!target.valid() || key.empty() || index < 0) {
      status = "invalid target toggle request";
      return -1;
    }

    const std::string hex = onion::patch::encode_cheat_file_hex(file);
    if (hex.empty()) {
      status = "failed to serialize patch definition";
      return -1;
    }

    cJSON *req = cJSON_CreateObject();
    write_target_fields(req, target);
    cJSON_AddStringToObject(req, "key", key.c_str());
    write_sig_fields(req, signature);
    cJSON_AddNumberToObject(req, "index", index);
    cJSON_AddBoolToObject(req, "enabled", enabled);
    cJSON_AddStringToObject(req, "hex", hex.c_str());

    const std::string req_str = onion_cjson::print_owned(req);
    std::string resp_str;
    const bool ok =
        !req_str.empty() &&
        IPC_Client::get_instance(false).toggle_target_patch(req_str, resp_str);

    if (!resp_str.empty()) {
      onion_cjson::Root resp(resp_str);
      if (resp) {
        status = onion_cjson::string_item(resp.get(), "status", status.c_str());
        if (enabled_out) {
          *enabled_out = read_enabled_array(
              cJSON_GetObjectItemCaseSensitive(resp.get(), "enabled"));
        }
      } else if (status.empty()) {
        status = resp_str;
      }
    } else if (!ok && status.empty()) {
      status = "daemon patch toggle failed";
    }

    if (ok) {
      std::lock_guard<std::mutex> lock(cache_mu_);
      if (!cached_target_.same_instance(target)) {
        cached_target_ = target;
        cached_sigs_.clear();
      }
      cached_sigs_[key] = signature;
    }
    return ok ? 0 : -1;
  }

  void clear_target(pid_t pid, std::string_view title_id) override {
    {
      std::lock_guard<std::mutex> lock(cache_mu_);
      if (cached_target_.pid == pid ||
          (!title_id.empty() && cached_target_.title_id == title_id)) {
        cached_target_ = {};
        cached_sigs_.clear();
      }
    }
    (void)IPC_Client::get_instance(false).clear_target_patches(
        static_cast<int>(pid), std::string(title_id));
  }

private:
  std::mutex cache_mu_;
  onion::patch::TargetProcessDesc cached_target_{};
  std::map<std::string, onion::patch::SourceSignature> cached_sigs_;
};

class LocalEnginePatchClient final : public ITargetPatchClient {
public:
  LocalEnginePatchClient(const ICheatRuntime *runtime,
                         std::function<bool(pid_t)> pid_alive)
      : engine_(runtime, std::move(pid_alive)) {}

  bool sync_sources(
      const onion::patch::TargetProcessDesc &target,
      const std::vector<PatchSyncSource> &sources,
      std::map<std::string, std::vector<bool>> &enabled_by_key) override {
    std::lock_guard<std::mutex> lock(mu_);
    enabled_by_key.clear();
    if (!target.valid())
      return false;
    for (const PatchSyncSource &src : sources) {
      if (!src.file || src.key.empty())
        return false;
      std::vector<bool> enabled;
      if (engine_.has_source(target, src.key, src.signature)) {
        if (!engine_.query_enabled(target, src.key, enabled))
          return false;
      } else {
        const std::string hex = onion::patch::encode_cheat_file_hex(*src.file);
        onion::patch::OwnedCheatFile decoded;
        if (hex.empty() ||
            !onion::patch::decode_cheat_file_hex(hex, decoded.file) ||
            !engine_.upsert_source(target, src.key, src.signature,
                                   std::move(decoded), &enabled)) {
          return false;
        }
      }
      enabled_by_key[src.key] = std::move(enabled);
    }
    return true;
  }

  int toggle_entry(const onion::patch::TargetProcessDesc &target,
                   const std::string &key,
                   const onion::patch::SourceSignature &signature,
                   const onion_cheat_file_t &file, int index, bool enabled,
                   std::string &status,
                   std::vector<bool> *enabled_out) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (!engine_.has_source(target, key, signature)) {
      const std::string hex = onion::patch::encode_cheat_file_hex(file);
      onion::patch::OwnedCheatFile decoded;
      if (hex.empty() ||
          !onion::patch::decode_cheat_file_hex(hex, decoded.file) ||
          !engine_.upsert_source(target, key, signature, std::move(decoded))) {
        status = "failed to load patch source";
        return -1;
      }
    }
    return engine_.toggle_entry(target, key, index, enabled, status,
                                enabled_out);
  }

  void clear_target(pid_t pid, std::string_view title_id) override {
    std::lock_guard<std::mutex> lock(mu_);
    engine_.on_target_exited(pid, title_id);
  }

private:
  std::mutex mu_;
  onion::patch::TargetPatchEngine engine_;
};

} // namespace

std::unique_ptr<ITargetPatchClient> make_daemon_ipc_patch_client() {
  return std::make_unique<DaemonIpcPatchClient>();
}

std::unique_ptr<ITargetPatchClient>
make_local_engine_patch_client(const ICheatRuntime *runtime,
                               std::function<bool(pid_t)> pid_alive) {
  return std::make_unique<LocalEnginePatchClient>(runtime,
                                                  std::move(pid_alive));
}

} // namespace onion::cheats
