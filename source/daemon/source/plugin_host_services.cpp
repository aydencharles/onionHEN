#include "plugin_host_services.hpp"

#include <onion/log.h>
#include <onion/notify.h>
#include <onion/plugin_manager.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace onion::daemon::plugin_host {
namespace {

constexpr size_t kMaxConfigFile = 64u * 1024u;

bool valid_owner(std::string_view owner) {
  if (owner.empty() || owner == "." || owner == ".." || owner.size() >= 64)
    return false;
  return std::all_of(owner.begin(), owner.end(), [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
  });
}

bool valid_key(std::string_view key) {
  if (key.empty() || key.size() >= 64) return false;
  return std::all_of(key.begin(), key.end(), [](unsigned char c) {
    return c >= 0x21 && c <= 0x7e && c != '=';
  });
}

bool valid_value(std::string_view value) {
  if (value.size() >= 4096) return false;
  return value.find('\n') == std::string_view::npos &&
         value.find('\r') == std::string_view::npos;
}

bool read_file(const std::string &path, std::string &out) {
  out.clear();
  const int fd = open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  char buffer[4096];
  ssize_t count = 0;
  while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
    if (out.size() + static_cast<size_t>(count) > kMaxConfigFile) {
      close(fd);
      out.clear();
      return false;
    }
    out.append(buffer, static_cast<size_t>(count));
  }
  close(fd);
  return count == 0;
}

bool ensure_directory_recursive(const std::string &dir) {
  if (dir.empty()) return false;
  struct stat st {};
  if (stat(dir.c_str(), &st) == 0) return S_ISDIR(st.st_mode);

  std::string cur;
  cur.reserve(dir.size());
  for (size_t i = 0; i < dir.size(); ++i) {
    if (dir[i] == '/' && !cur.empty()) {
      struct stat parent_st {};
      if (stat(cur.c_str(), &parent_st) == 0) {
        if (!S_ISDIR(parent_st.st_mode)) return false;
      } else if (mkdir(cur.c_str(), 0777) != 0 && errno != EEXIST) {
        return false;
      }
    }
    cur.push_back(dir[i]);
  }
  if (stat(cur.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
  if (mkdir(cur.c_str(), 0777) != 0 && errno != EEXIST) return false;
  return stat(cur.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool write_file_atomic(const std::string &dir, const std::string &path,
                       const std::string &body) {
  if (!ensure_directory_recursive(dir)) return false;
  std::string temp_path = path + ".tmp.XXXXXX";
  const int fd = mkstemp(temp_path.data());
  if (fd < 0) return false;
  const int fdfl = fcntl(fd, F_GETFD, 0);
  if (fdfl >= 0) (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
  (void)fchmod(fd, 0666);

  size_t offset = 0;
  while (offset < body.size()) {
    const ssize_t count =
        write(fd, body.data() + offset, body.size() - offset);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) {
      const int err = count < 0 ? errno : EIO;
      close(fd);
      (void)unlink(temp_path.c_str());
      errno = err;
      return false;
    }
    offset += static_cast<size_t>(count);
  }
  if (close(fd) != 0) {
    const int err = errno;
    (void)unlink(temp_path.c_str());
    errno = err;
    return false;
  }
  if (std::rename(temp_path.c_str(), path.c_str()) != 0) {
    const int err = errno;
    (void)unlink(temp_path.c_str());
    errno = err;
    return false;
  }
  return true;
}

} // namespace

ConfigStore::ConfigStore(std::string root) : root_(std::move(root)) {}

std::string ConfigStore::path_for(std::string_view owner) const {
  return root_ + "/" + std::string(owner) + ".cfg";
}

bool ConfigStore::load(std::string_view owner) {
  const std::string owner_str(owner);
  std::map<std::string, std::string> values;
  std::string body;
  if (read_file(path_for(owner), body)) {
    size_t line_start = 0;
    while (line_start <= body.size()) {
      const size_t line_end = body.find('\n', line_start);
      const std::string_view line(
          body.data() + line_start,
          (line_end == std::string::npos ? body.size() : line_end) -
              line_start);
      const size_t eq = line.find('=');
      if (eq != std::string_view::npos) {
        const std::string key(line.substr(0, eq));
        if (!key.empty())
          values.emplace(key, std::string(line.substr(eq + 1)));
      }
      if (line_end == std::string::npos) break;
      line_start = line_end + 1;
    }
  }
  cache_[owner_str] = std::move(values);
  return true;
}

bool ConfigStore::save(std::string_view owner) {
  const auto found = cache_.find(std::string(owner));
  if (found == cache_.end()) return false;
  std::string body;
  for (const auto &[key, value] : found->second) {
    body += key;
    body += '=';
    body += value;
    body += '\n';
  }
  return write_file_atomic(root_, path_for(owner), body);
}

plugin_ui::Status ConfigStore::get(std::string_view owner,
                                   std::string_view key,
                                   std::vector<uint8_t> &value) {
  value.clear();
  if (!valid_owner(owner) || !valid_key(key))
    return plugin_ui::Status::InvalidArgument;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string owner_str(owner);
  if (!cache_.contains(owner_str)) (void)load(owner);
  const auto found = cache_.find(owner_str);
  if (found == cache_.end()) return plugin_ui::Status::NotFound;
  const auto kv = found->second.find(std::string(key));
  if (kv == found->second.end()) return plugin_ui::Status::NotFound;
  value.assign(kv->second.begin(), kv->second.end());
  return plugin_ui::Status::Ok;
}

plugin_ui::Status ConfigStore::set(std::string_view owner,
                                   std::string_view key,
                                   std::string_view value) {
  if (!valid_owner(owner) || !valid_key(key) || !valid_value(value))
    return plugin_ui::Status::InvalidArgument;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string owner_str(owner);
  if (!cache_.contains(owner_str)) (void)load(owner);
  auto &owner_map = cache_[owner_str];
  const std::string key_str(key);
  const auto prev_it = owner_map.find(key_str);
  const bool had_prev = (prev_it != owner_map.end());
  std::string prev_val = had_prev ? prev_it->second : std::string{};

  owner_map[key_str] = std::string(value);
  if (!save(owner)) {
    const int err = errno;
    if (had_prev)
      owner_map[key_str] = std::move(prev_val);
    else
      owner_map.erase(key_str);
    LOG_ERROR("[plugins] config persist failed for %s: %s", owner_str.c_str(),
              std::strerror(err));
    return plugin_ui::Status::IoError;
  }
  return plugin_ui::Status::Ok;
}

PluginHostServices::PluginHostServices(ConfigStore &store) : store_(store) {}

plugin_ui::Status PluginHostServices::log(std::string_view owner,
                                          uint32_t level,
                                          std::string_view message) {
  std::string line;
  line.reserve(owner.size() + message.size() + 4);
  line += '[';
  line.append(owner);
  line += "] ";
  line.append(message);
  switch (level) {
  case 0:
    LOG_DEBUG("%s", line.c_str());
    break;
  case 1:
    LOG_INFO("%s", line.c_str());
    break;
  case 2:
    LOG_WARN("%s", line.c_str());
    break;
  default:
    LOG_ERROR("%s", line.c_str());
    break;
  }
  return plugin_ui::Status::Ok;
}

plugin_ui::Status PluginHostServices::notify(std::string_view owner,
                                             std::string_view message) {
  (void)owner;
  onion_notify(false, "%.*s", static_cast<int>(message.size()),
               message.data());
  return plugin_ui::Status::Ok;
}

plugin_ui::Status PluginHostServices::config_get(std::string_view owner,
                                                 std::string_view key,
                                                 std::vector<uint8_t> &value) {
  return store_.get(owner, key, value);
}

plugin_ui::Status PluginHostServices::config_set(std::string_view owner,
                                                 std::string_view key,
                                                 std::string_view value) {
  return store_.set(owner, key, value);
}

PluginHostServices &host_services() {
  static ConfigStore store(plugin::kInstallRoot + std::string("/config"));
  static PluginHostServices services(store);
  return services;
}

} // namespace onion::daemon::plugin_host
