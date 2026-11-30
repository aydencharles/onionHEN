/* Copyright (C) 2025-2026 OnionHEN / LightningMods
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

extern "C" {
#include <onion/ucred.h>
#include <ps5/kernel.h>
}

#include <mutex>

namespace {
std::mutex g_ptrace_auth_mutex;
uint32_t g_ptrace_auth_depth = 0;
uintptr_t g_saved_authid = 0;
} // namespace

extern "C" uintptr_t set_ucred_to_ptrace(void) {
  return set_proc_authid(getpid(), PTRACE_AUTHID);
}

extern "C" bool onion_ptrace_auth_acquire(void) {
  std::lock_guard<std::mutex> lock(g_ptrace_auth_mutex);
  if (g_ptrace_auth_depth == 0) {
    const uintptr_t prev = set_ucred_to_ptrace();
    if (prev == 0)
      return false;
    g_saved_authid = prev;
    g_ptrace_auth_depth = 1;
    return true;
  }
  ++g_ptrace_auth_depth;
  return true;
}

extern "C" void onion_ptrace_auth_release(void) {
  std::lock_guard<std::mutex> lock(g_ptrace_auth_mutex);
  if (g_ptrace_auth_depth == 0)
    return;
  --g_ptrace_auth_depth;
  if (g_ptrace_auth_depth == 0 && g_saved_authid != 0) {
    (void)set_proc_authid(getpid(), g_saved_authid);
    g_saved_authid = 0;
  }
}

extern "C" uintptr_t set_proc_authid(pid_t pid, uintptr_t new_authid) {
  if (pid <= 0)
    return 0;
  const uint64_t prev = kernel_get_ucred_authid(pid);
  if (prev == 0)
    return 0;
  if (kernel_set_ucred_authid(pid, static_cast<uint64_t>(new_authid)) != 0)
    return 0;
  return static_cast<uintptr_t>(prev);
}
