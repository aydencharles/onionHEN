/* Copyright (C) 2026 OnionHEN
 *
 * Forced 120Hz output controller (SceShellCore kHFR/kVRR + VideoOut/Videodec2
 * hooks). Mechanism based on ps-patch-system by illusionyy
 * (https://github.com/illusionyy/ps-patch-system).
 */
#pragma once

#include <cstdint>
#include <string>
#include <sys/types.h>

namespace onion::daemon::force_120hz {

void init(uint32_t fw_major, bool enabled);
void sync_settings(bool enabled);
void on_big_app_started(pid_t pid, const std::string &title_id);
void on_big_app_exited(pid_t pid);

} // namespace onion::daemon::force_120hz
