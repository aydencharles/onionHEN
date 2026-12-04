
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

#include "ipc.hpp"
#include <onion/ipc_server.hpp>
#include <msg.hpp>
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <atomic>
extern "C" {
#include "common_utils.h"
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>

int sceKernelMprotect(void *addr, size_t len, int prot);


int sceSystemServiceLoadExec(const char *path, const char *arg);
}
#include "onion_cjson.hpp"
#include "cheats/cheat_service.hpp"
#include "cheats/runtime.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <fstream>
#include <memory>
#include <sstream>
#include <onion/platform.h>

void reply(int sender_socket, bool error, std::string out_var = {}) {
  onion::ipc_reply(sender_socket, BREW_UTIL_RETURN_VALUE, error, out_var);
}

/* handle_ipc → ipc_handle.cpp */
void handle_ipc(clientArgs *client, std::string &inputStr,
                DaemonCommands command);

static void handle_ipc_adapt(onion::IpcClientArgs *client, std::string &msg,
                             DaemonCommands cmd) {
  handle_ipc(client, msg, cmd);
}

static onion::IpcServer g_util_ipc_server(UTIL_IPC_SOC, handle_ipc_adapt,
                                          BREW_UTIL_RETURN_VALUE, "util",
                                          /*worker_threads=*/4);

bool start_util_ipc_server() { return g_util_ipc_server.start(); }

void restart_util_ipc_server() { g_util_ipc_server.restart(); }

bool util_ipc_is_listening() { return g_util_ipc_server.is_listening(); }
