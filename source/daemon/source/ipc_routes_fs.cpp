/* Copyright (C) 2026 OnionHEN
 *
 * Crit daemon IPC routes: filesystem queries, copies, permissions, and remount.
 * Path normalization and root-safety validation run before any OS syscall.
 */
#include "daemon_ipc_routes.hpp"

#include "daemon_ops.hpp"
#include "onion_cjson.hpp"

#include <onion/ipc_validation.hpp>
#include <onion/platform.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>

bool copy_recursive(const char *source, const char *destination);
bool copy_file(const char *source, const char *destination);
uint64_t calculate_total_size(const char *path);
extern "C" int unmount(const char *path, int flags);

namespace onion::daemon::ipc_routes {
namespace {

using onion::ipc::PayloadKind;
using onion::ipc::Reply;
using onion::ipc::RequestContext;
using onion::ipc::RouteEntry;

Reply handle_remount_folder(const RequestContext &ctx) {
  const std::string dest =
      onion_cjson::string_item(ctx.json, "mount_dest", "");
  const std::string src = onion_cjson::string_item(ctx.json, "mount_src", "");
  LOG_DEBUG("remount source selected: %s -> %s", src.c_str(), dest.c_str());

  if (!onion::ipc::validate_remount_paths(src, dest)) {
    onion_notify(true, "notify.ipc.invalid_path", dest.length());
    return Reply::invalid("invalid remount path");
  }

  mkdir(dest.c_str(), 0777);

  const std::string json_path = dest + "/sce_sys/param.json";
  if (if_exists(json_path.c_str())) {
    LOG_DEBUG("param.json exists, trying to unmount");
    int retries = 0;
    do {
      if (retries == 0) {
        LOG_DEBUG("unmounting before remount");
      } else {
        LOG_ERROR("retrying attempt unmounting %d | prev. error %s", retries,
                  strerror(errno));
      }
      if (retries >= 20) {
        onion_notify(true, "notify.fs.unmount", strerror(errno));
        return Reply::failed("unmount retry limit exceeded");
      }
      ++retries;
    } while (unmount(dest.c_str(), MNT_FORCE) < 0);
  }

  if (!remount(src.c_str(), dest.c_str(), MNT_FORCE)) {
    if (errno == EBADF || errno == EPERM || errno == EIO) {
      LOG_DEBUG("remount failed, trying to unmount first");
      unmount(dest.c_str(), MNT_FORCE);
    }
    if (!remount(src.c_str(), dest.c_str(), MNT_UPDATE)) {
      onion_notify(true, "notify.fs.remount", strerror(errno), src.c_str());
      LOG_ERROR("remount error: %s Path: %s", strerror(errno), src.c_str());
      return Reply::failed("remount failed");
    }
  }

  return Reply::ok();
}

Reply handle_stat_cmd(const RequestContext &ctx) {
  const char *path = onion_cjson::string_item(ctx.json, "path");
  if (!path || !onion::ipc::is_safe_abs_path(path)) {
    LOG_ERROR("BREW_STAT_CMD: missing or unsafe path");
    return Reply::invalid("invalid path");
  }

  struct stat st {};
  if (stat(path, &st) != 0) {
    LOG_ERROR("error for %s | %s", path, strerror(errno));
    return Reply::failed("stat failed");
  }

  const std::string size_str = std::to_string(static_cast<long long>(st.st_size));
  LOG_DEBUG("%s exists | size %s", path, size_str.c_str());
  return Reply::ok(size_str);
}

Reply handle_calc_dir_size(const RequestContext &ctx) {
  const char *path = onion_cjson::string_item(ctx.json, "path");
  if (!path || !onion::ipc::is_safe_abs_path(path)) {
    LOG_ERROR("BREW_CALC_DIR_SIZE: missing or unsafe path");
    return Reply::invalid("invalid path");
  }

  const uint64_t size = calculate_total_size(path);
  const std::string size_str = std::to_string(static_cast<unsigned long long>(size));
  LOG_DEBUG("calculated directory size %s", size_str.c_str());
  return Reply::ok(size_str);
}

Reply handle_copy_file(const RequestContext &ctx) {
  const char *src = onion_cjson::string_item(ctx.json, "path");
  const char *dest = onion_cjson::string_item(ctx.json, "dest");
  if (!src || !dest || !onion::ipc::is_safe_abs_path(src) ||
      !onion::ipc::is_safe_abs_path(dest)) {
    LOG_ERROR("BREW_COPY_FILE: missing or unsafe path/dest");
    return Reply::invalid("invalid path");
  }

  if (!copy_file(src, dest)) {
    LOG_ERROR("error for %s | %s", src, strerror(errno));
    return Reply::failed("copy_file failed");
  }
  return Reply::ok();
}

Reply handle_copy_dir(const RequestContext &ctx) {
  const char *src = onion_cjson::string_item(ctx.json, "path");
  const char *dest = onion_cjson::string_item(ctx.json, "dest");
  if (!src || !dest || !onion::ipc::is_safe_abs_path(src) ||
      !onion::ipc::is_safe_abs_path(dest)) {
    LOG_ERROR("BREW_COPY_DIR: missing or unsafe path/dest");
    return Reply::invalid("invalid path");
  }

  const uint64_t total = calculate_total_size(src);
  if (!copy_recursive(src, dest)) {
    LOG_ERROR("error for %s | %s", src, strerror(errno));
    return Reply::failed("copy_recursive failed");
  }
  return Reply::ok(std::to_string(static_cast<unsigned long long>(total)));
}

Reply handle_delete_dir(const RequestContext &ctx) {
  const char *path = onion_cjson::string_item(ctx.json, "path");
  if (!path || !onion::ipc::is_safe_mutable_tree_path(path)) {
    LOG_ERROR("BREW_DELETE_DIR: missing or protected path");
    return Reply::invalid("invalid or protected path");
  }

  return rmtree(path) ? Reply::ok() : Reply::failed("rmtree failed");
}

Reply handle_test_sb_file(const RequestContext &ctx) {
  const char *path = onion_cjson::string_item(ctx.json, "path");
  if (!path || !onion::ipc::is_safe_abs_path(path)) {
    LOG_ERROR("BREW_TEST_SB_FILE: missing or unsafe path");
    return Reply::invalid("invalid path");
  }
  return test_sb_file(path) ? Reply::ok() : Reply::failed("test_sb_file failed");
}

Reply handle_chmod_dir(const RequestContext &ctx) {
  LOG_DEBUG("BREW_CHMOD_DIR called");
  const char *path = onion_cjson::string_item(ctx.json, "path");
  if (!path || !onion::ipc::is_safe_mutable_tree_path(path)) {
    LOG_ERROR("BREW_CHMOD_DIR: missing or protected path");
    return Reply::invalid("invalid path");
  }
  change_permissions_recursive(path);
  return Reply::ok();
}

constexpr RouteEntry kFsRoutes[] = {
    {BREW_REMOUNT_FOLDER, PayloadKind::Json, handle_remount_folder,
     "BREW_REMOUNT_FOLDER"},
    {BREW_STAT_CMD, PayloadKind::Json, handle_stat_cmd, "BREW_STAT_CMD"},
    {BREW_CALC_DIR_SIZE, PayloadKind::Json, handle_calc_dir_size,
     "BREW_CALC_DIR_SIZE"},
    {BREW_COPY_FILE, PayloadKind::Json, handle_copy_file, "BREW_COPY_FILE"},
    {BREW_COPY_DIR, PayloadKind::Json, handle_copy_dir, "BREW_COPY_DIR"},
    {BREW_DELETE_DIR, PayloadKind::Json, handle_delete_dir, "BREW_DELETE_DIR"},
    {BREW_TEST_SB_FILE, PayloadKind::Json, handle_test_sb_file,
     "BREW_TEST_SB_FILE"},
    {BREW_CHMOD_DIR, PayloadKind::Json, handle_chmod_dir, "BREW_CHMOD_DIR"},
};

} // namespace

void register_fs_routes(onion::ipc::CommandRouter &router) {
  (void)router.register_routes(kFsRoutes);
}

} // namespace onion::daemon::ipc_routes
