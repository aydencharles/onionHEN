/* Copyright (C) 2025-2026 OnionHEN / LightningMods */

#include <onion/platform.h>
/* C++ headers before common_utils.h: the latter pulls stdatomic.h, which
 * breaks libc++ <atomic> (pulled transitively via onion/settings.hpp) if
 * included first. */
#include <onion/settings.hpp>
#include "common_utils.h"

#include <mutex>
#include <string.h>

namespace {

std::mutex g_ip_mutex;
char g_ip_address[ONION_NET_IP_ADDRESS_SIZE]{};
bool g_ip_seeded = false;

} // namespace

void poll_network_ip_change(void) {
  std::lock_guard<std::mutex> lock(g_ip_mutex);
  char current[ONION_NET_IP_ADDRESS_SIZE]{};
  if (get_ip_address(current, sizeof(current)) < 0) {
    return;
  }
  if (!g_ip_seeded) {
    strncpy(g_ip_address, current, sizeof(g_ip_address) - 1);
    g_ip_address[sizeof(g_ip_address) - 1] = '\0';
    g_ip_seeded = true;
    return;
  }
  if (strcmp(g_ip_address, current) != 0) {
    onion_notify(true, "notify.net.ip_changed", current);
    strncpy(g_ip_address, current, sizeof(g_ip_address) - 1);
    g_ip_address[sizeof(g_ip_address) - 1] = '\0';
  }
}
