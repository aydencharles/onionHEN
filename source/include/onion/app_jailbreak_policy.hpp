/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Title-ID policy for the sandbox-file app-jailbreak protocol.
 */
#pragma once

#include <onion/settings.hpp>

#include <string_view>

namespace onion::app_jailbreak {

enum class AllowlistMatch {
  None,
  Exact,
  Prefix,
};

inline AllowlistMatch match(std::string_view tid,
                            const AppJailbreakAllowlist &allowlist) {
  const std::size_t exact_count =
      allowlist.exact_title_id_count < allowlist.exact_title_ids.size()
          ? allowlist.exact_title_id_count
          : allowlist.exact_title_ids.size();
  for (std::size_t i = 0; i < exact_count; ++i) {
    if (tid == allowlist.exact_title_ids[i]) {
      return AllowlistMatch::Exact;
    }
  }

  const std::size_t prefix_count =
      allowlist.title_id_prefix_count < allowlist.title_id_prefixes.size()
          ? allowlist.title_id_prefix_count
          : allowlist.title_id_prefixes.size();
  for (std::size_t i = 0; i < prefix_count; ++i) {
    const std::string_view prefix = allowlist.title_id_prefixes[i];
    if (!prefix.empty() && tid.size() >= prefix.size() &&
        tid.compare(0, prefix.size(), prefix) == 0) {
      return AllowlistMatch::Prefix;
    }
  }
  return AllowlistMatch::None;
}

inline bool is_whitelisted(std::string_view tid,
                           const AppJailbreakAllowlist &allowlist) {
  return match(tid, allowlist) != AllowlistMatch::None;
}

inline const char *whitelist_reason(std::string_view tid,
                                    const AppJailbreakAllowlist &allowlist) {
  switch (match(tid, allowlist)) {
  case AllowlistMatch::Exact:
    return "exact";
  case AllowlistMatch::Prefix:
    return "prefix";
  case AllowlistMatch::None:
  default:
    return "none";
  }
}

inline bool allowlist_equals(const AppJailbreakAllowlist &lhs,
                             const AppJailbreakAllowlist &rhs) {
  const std::size_t lhs_exact =
      lhs.exact_title_id_count < lhs.exact_title_ids.size()
          ? lhs.exact_title_id_count
          : lhs.exact_title_ids.size();
  const std::size_t rhs_exact =
      rhs.exact_title_id_count < rhs.exact_title_ids.size()
          ? rhs.exact_title_id_count
          : rhs.exact_title_ids.size();
  if (lhs_exact != rhs_exact) {
    return false;
  }
  for (std::size_t i = 0; i < lhs_exact; ++i) {
    if (lhs.exact_title_ids[i] != rhs.exact_title_ids[i]) {
      return false;
    }
  }

  const std::size_t lhs_prefix =
      lhs.title_id_prefix_count < lhs.title_id_prefixes.size()
          ? lhs.title_id_prefix_count
          : lhs.title_id_prefixes.size();
  const std::size_t rhs_prefix =
      rhs.title_id_prefix_count < rhs.title_id_prefixes.size()
          ? rhs.title_id_prefix_count
          : rhs.title_id_prefixes.size();
  if (lhs_prefix != rhs_prefix) {
    return false;
  }
  for (std::size_t i = 0; i < lhs_prefix; ++i) {
    if (lhs.title_id_prefixes[i] != rhs.title_id_prefixes[i]) {
      return false;
    }
  }
  return true;
}

enum class SettingsSyncAction {
  None,
  UpdateInPlace,
  ClearAll,
};

/**
 * Decide how AppJailbreakRuntime should react to a settings reload without
 * discarding active watches for still-whitelisted apps.
 */
inline SettingsSyncAction decide_settings_sync(
    bool was_enabled, const AppJailbreakAllowlist &old_allowlist,
    bool now_enabled, const AppJailbreakAllowlist &new_allowlist) {
  if (!now_enabled) {
    return was_enabled ? SettingsSyncAction::ClearAll
                       : SettingsSyncAction::None;
  }
  if (!was_enabled || !allowlist_equals(old_allowlist, new_allowlist)) {
    return SettingsSyncAction::UpdateInPlace;
  }
  return SettingsSyncAction::None;
}

} // namespace onion::app_jailbreak
