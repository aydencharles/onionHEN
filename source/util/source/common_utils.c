/* Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

#include "common_utils.h"
#include <onion/payload.h>

/*
 * Thin wrapper over the shared helper; returns 0 when the console has a
 * usable IPv4 address, -1 otherwise.
 */
int get_ip_address(char *ip_address, size_t size)
{
	const onion_net_ip_status status = onion_net_get_ip_address(ip_address, size);
	return status == ONION_NET_IP_OK ? 0 : -1;
}

bool load_payload(const char *path) {
  /* Payload .elf only — .plugin packages removed. */
  return onion_payload_load(path, /*filename=*/NULL);
}

bool load_payload_with_key(const char *path, const char *key) {
  return onion_payload_load_with_key(path, /*filename=*/NULL, key);
}
