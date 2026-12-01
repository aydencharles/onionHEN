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

#pragma once
#include <string>
#include <msg.hpp>
#include <onion/ipc_server.hpp>
// clientArgs = onion::IpcClientArgs (see ipc_server.hpp)
extern bool show_notification;
bool start_util_ipc_server();
void restart_util_ipc_server();
void stop_util_ipc_server();
bool util_ipc_is_listening();
#ifdef __cplusplus
#define restrict // Define restrict as empty for C++
#endif