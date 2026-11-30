#pragma once

#include <cstdint>
#include <string_view>
#include <sys/types.h>
#include <vector>

#include <onion/sprx_catalog.hpp>
#include <onion/target_coordinator.hpp>

namespace onion::daemon::sprx_plugins {

inline constexpr const char *kSprxDir = "/data/OnionHEN/sprx";
inline constexpr const char *kCatalogPath =
    "/data/OnionHEN/sprx/catalog.ini";

void start();
void reconcile();
std::vector<onion::sprx::SprxInventoryEntry> inventory();
onion::sprx::SprxOperationResult reload_catalog();
onion::sprx::SprxOperationResult load_now(std::string_view id);
onion::sprx::SprxOperationResult set_enabled(std::string_view id,
                                             bool enabled);
onion::sprx::SprxOperationResult set_auto_start(std::string_view id,
                                                bool auto_start);
onion::sprx::SprxOperationResult bind_target(std::string_view id,
                                             onion::sprx::SprxTargetScope scope);
/** Removes only the manifest entry; it never deletes the module file. */
onion::sprx::SprxOperationResult remove(std::string_view id);
bool has_auto_start_for(pid_t pid, std::string_view title_id);
bool are_nids_ready(pid_t pid);
void reconcile_for_session(pid_t pid, std::string_view title_id,
                           const onion::target::SessionCancelToken &token);
void on_big_app_exited(pid_t pid, uint32_t app_id,
                       std::string_view title_id);
void stop();

} // namespace onion::daemon::sprx_plugins
