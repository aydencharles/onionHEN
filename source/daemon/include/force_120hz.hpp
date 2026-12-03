/* Copyright (C) 2026 OnionHEN
 *
 * Forced 120Hz output controller (SceShellCore kHFR/kVRR + VideoOut/Videodec2
 * hooks). Mechanism based on ps-patch-system by illusionyy
 * (https://github.com/illusionyy/ps-patch-system).
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <sys/types.h>

#include <onion/target_coordinator.hpp>

namespace onion::daemon::force_120hz {

void init(uint32_t fw_major, bool unlock_hfr_vrr);
void sync_settings(bool unlock_hfr_vrr);
bool want_game_hooks(std::string_view title_id);
bool is_videoout_mapped(pid_t pid);
onion::target::Force120HzStageResult
apply_game_hooks_locked(pid_t pid, const std::string &title_id,
                        uint64_t generation = 0);
void on_big_app_exited(pid_t pid);

} // namespace onion::daemon::force_120hz
