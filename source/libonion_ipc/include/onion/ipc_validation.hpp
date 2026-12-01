/* Copyright (C) 2026 OnionHEN
 *
 * Pure input and filesystem-path security validators for DaemonRpc commands.
 */
#pragma once

#include <cstddef>
#include <cstring>
#include <limits.h>
#include <string_view>

namespace onion::ipc {

inline constexpr std::size_t kMaxSafePathLen =
#ifdef PATH_MAX
    PATH_MAX
#else
    1024u
#endif
    ;

inline constexpr bool has_path_traversal_segment(std::string_view path) noexcept {
  std::size_t pos = 0;
  while (pos < path.size()) {
    while (pos < path.size() && path[pos] == '/')
      ++pos;
    if (pos >= path.size())
      break;
    std::size_t end = pos;
    while (end < path.size() && path[end] != '/')
      ++end;
    if (path.substr(pos, end - pos) == "..")
      return true;
    pos = end;
  }
  return false;
}

/** Non-empty normalized absolute path without NUL bytes or `..` segments. */
inline bool is_safe_abs_path(std::string_view path) noexcept {
  if (path.empty() || path.size() >= kMaxSafePathLen || path.front() != '/')
    return false;
  if (path.find('\0') != std::string_view::npos)
    return false;
  return !has_path_traversal_segment(path);
}

/**
 * Guard for recursive destructive operations (e.g. rmtree): requires a safe
 * absolute path with depth >= 2 so "/" or top-level mount roots ("/user",
 * "/data", "/system_ex", "/system_tmp") can never be wiped by an RPC call.
 */
inline bool is_safe_mutable_tree_path(std::string_view path) noexcept {
  if (!is_safe_abs_path(path))
    return false;
  std::string_view trimmed = path;
  while (trimmed.size() > 1 && trimmed.back() == '/')
    trimmed.remove_suffix(1);
  if (trimmed.size() <= 1)
    return false;
  const std::size_t second_slash = trimmed.find('/', 1);
  return second_slash != std::string_view::npos &&
         second_slash + 1 < trimmed.size();
}

/** Policy for BREW_REMOUNT_FOLDER: safe absolute src/dest + allowed dest root. */
inline bool validate_remount_paths(std::string_view src,
                                   std::string_view dest) noexcept {
  if (!is_safe_abs_path(src) || !is_safe_abs_path(dest))
    return false;
  constexpr std::string_view kSystemExAppPrefix = "/system_ex/app/";
  if (dest.find("/user") != std::string_view::npos)
    return true;
  return dest.size() > kSystemExAppPrefix.size() &&
         dest.substr(0, kSystemExAppPrefix.size()) == kSystemExAppPrefix;
}

inline constexpr bool is_safe_title_id(std::string_view tid) noexcept {
  if (tid.empty() || tid.size() > 16)
    return false;
  for (const char c : tid) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') || c == '_';
    if (!ok)
      return false;
  }
  return true;
}

inline constexpr bool is_payload_identity_key(std::string_view id,
                                              std::size_t expected_len) noexcept {
  if (id.size() != expected_len || expected_len < 2 || id[0] != 'p')
    return false;
  for (std::size_t i = 1; i < id.size(); ++i) {
    const char c = id[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  }
  return true;
}

inline constexpr bool is_valid_cheat_view_mode(std::string_view mode) noexcept {
  return mode == "browse" || mode == "runtime";
}

/** Never allow killing init/kernel PIDs <= 1. */
inline constexpr bool is_valid_user_target_pid(int pid) noexcept {
  return pid > 1;
}

} // namespace onion::ipc
