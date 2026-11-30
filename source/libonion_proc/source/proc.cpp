/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

extern "C" {
#include <onion/proc.h>
#include <ps5/kernel.h>
}

#include <cstdint>

extern "C" int get_module_handle(pid_t pid, const char *module_name) {
  if (pid <= 0 || !module_name || !*module_name)
    return 0;

  uint32_t handle = 0;
  if (kernel_dynlib_handle(pid, module_name, &handle) != 0)
    return 0;
  return static_cast<int>(handle);
}
