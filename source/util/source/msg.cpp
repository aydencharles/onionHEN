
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
#include <sfo.hpp>
#include <sstream>
#include <onion/platform.h>

// pop -Winfinite-recursion error for this func for clang
#define MB(x) ((size_t)(x) << 20)
#define READ_SIZE 0x1024

extern int shellui_pid_for_comp;
extern uintptr_t code_addr;


extern "C" int launch_app(const char *title_id);

void reply(int sender_socket, bool error, std::string out_var = "Nothing") {
  onion::ipc_reply(sender_socket, BREW_UTIL_RETURN_VALUE, error, out_var);
}

// Callback function to write received data
size_t write_callback(void *contents, size_t size, size_t nmemb, void *userp) {
  FILE *fp = (FILE *)userp;
  return fwrite(contents, size, nmemb, fp);
}

/* handle_ipc → ipc_handle.cpp */
void handle_ipc(clientArgs *client, std::string &inputStr,
                DaemonCommands command);

static void handle_ipc_adapt(onion::IpcClientArgs *client, std::string &msg,
                             DaemonCommands cmd) {
  handle_ipc(client, msg, cmd);
}

static std::atomic_bool g_util_ipc_running{true};
static std::atomic<int> g_util_ipc_server_fd{-1};

static onion::IpcServerOptions g_util_ipc_opts = {
    UTIL_IPC_SOC,
    handle_ipc_adapt,
    BREW_UTIL_RETURN_VALUE,
    true,
    "util",
    &g_util_ipc_running,
    &g_util_ipc_server_fd,
};

void *ipc_loop(void *args) {
  (void)args;
  return onion::ipc_server_loop(&g_util_ipc_opts);
}

void restart_util_ipc_server() {
  onion::ipc_server_restart(&g_util_ipc_opts);
}

void stop_util_ipc_server() {
  onion::ipc_server_stop(&g_util_ipc_opts);
}

bool util_ipc_is_listening() {
  return g_util_ipc_server_fd.load(std::memory_order_acquire) >= 0;
}
