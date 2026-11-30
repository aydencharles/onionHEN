#include <onion/log.h>
#include <onion/proc_dmap.h>
#include "cheats/cheat_code_cave.hpp"
#include "cheats/i_cheat_runtime.hpp"
#include "cheats/i_memory_backend.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include <onion/pt.h>
#include <onion/proc_query.h>
#include <onion/target_module_info.h>
#include <onion/ucred.h>

#include <hijacker/hijacker.hpp>

#include <cstdlib>
#include <sys/syscall.h>

#ifndef SYS_dl_get_list
#define SYS_dl_get_list 0x217
#endif
#ifndef SYS_dl_get_info_2
#define SYS_dl_get_info_2 0x2cd
#endif

extern "C" {
typedef struct {
  uint64_t pad0;
  char version_str[0x1C];
  uint32_t version;
  uint64_t pad1;
} OrbisSwVer;
typedef struct {
  uint32_t app_id;
  uint64_t unknown1;
  char title_id[14];
  char unknown2[0x3c];
} OrbisAppInfo;
int sceKernelGetProsperoSystemSwVersion(OrbisSwVer *version);
int sceKernelGetProcessName(int pid, char *name);
int sceKernelGetAppInfo(int pid, OrbisAppInfo *info);
}

namespace onion::cheats {
namespace {

uint32_t query_fw_major() {
  OrbisSwVer ver{};
  if (sceKernelGetProsperoSystemSwVersion(&ver) != 0)
    return 0;
  return ver.version >> 16;
}

const char *base_name_of(const char *path) {
  if (!path || !path[0])
    return "";
  const char *s = std::strrchr(path, '/');
  return s ? s + 1 : path;
}

bool mod_matches(const util_module_info_t &m, const char *name) {
  return name && (std::strcmp(m.filename, name) == 0 ||
                  std::strcmp(m.libname, name) == 0 ||
                  std::strcmp(base_name_of(m.sandboxed_path), name) == 0);
}

int lookup_module_in_pid(pid_t pid, const char *module_name,
                         util_module_info_t *out) {
  if (!module_name || !out || pid <= 1)
    return -1;
  std::memset(out, 0, sizeof(*out));

  size_t count = 0;
  syscall(SYS_dl_get_list, pid, nullptr, 0, &count);
  if (count > 0) {
    auto *handles = static_cast<uintptr_t *>(std::calloc(count, sizeof(uintptr_t)));
    if (handles) {
      syscall(SYS_dl_get_list, pid, handles, count, &count);
      for (size_t i = 0; i < count; ++i) {
        util_module_info_t tmp{};
        syscall(SYS_dl_get_info_2, pid, 1, handles[i], &tmp);
        if (mod_matches(tmp, module_name)) {
          *out = tmp;
          std::free(handles);
          return 0;
        }
      }
      std::free(handles);
    }
  }

  /* Fallback for main executable (eboot.bin / process_name) via firmware-aware SharedObject. */
  char proc_name[64]{};
  (void)sceKernelGetProcessName(pid, proc_name);
  if (std::strcmp(module_name, "eboot") != 0 &&
      std::strcmp(module_name, "eboot.bin") != 0 &&
      std::strcmp(module_name, proc_name) != 0) {
    return -1;
  }
  auto kproc = ::getProc(pid);
  if (kproc == nullptr)
    return -1;
  auto shobj = kproc->getSharedObject();
  if (shobj == nullptr)
    return -1;
  SharedLib *eboot = shobj->getEboot();
  if (eboot == nullptr || eboot->imagebase() == 0)
    return -1;

  std::snprintf(out->filename, sizeof(out->filename), "%s", module_name);
  std::snprintf(out->libname, sizeof(out->libname), "%s", module_name);
  out->handle = static_cast<uint64_t>(eboot->handle());
  out->sections[0].vaddr = eboot->imagebase();
  out->sections[0].prot = PROT_READ | PROT_EXEC;
  return 0;
}

int lookup_module_in_app(int32_t appid, const char *module_name,
                         pid_t *pid_out, util_module_info_t *out) {
  if (!module_name || !out || appid <= 0)
    return -1;
  for (auto proc : ::getAllProcs()) {
    if (proc == nullptr)
      continue;
    const pid_t cand_pid = static_cast<pid_t>(proc->pid());
    if (cand_pid <= 1)
      continue;
    OrbisAppInfo info{};
    if (sceKernelGetAppInfo(cand_pid, &info) < 0 ||
        static_cast<int32_t>(info.app_id) != appid) {
      continue;
    }
    if (lookup_module_in_pid(cand_pid, module_name, out) == 0) {
      if (pid_out)
        *pid_out = cand_pid;
      return 0;
    }
  }
  return -1;
}

int ps5_attach(pid_t pid, void *) {
  if (!onion_ptrace_auth_acquire())
    return -1;
  if (pt_attach(pid) < 0) {
    onion_ptrace_auth_release();
    return -1;
  }
  return 0;
}

intptr_t ps5_mmap(pid_t pid, intptr_t addr, size_t len, void *) {
  return pt_mmap(pid, addr, len, PROT_READ | PROT_WRITE,
                 MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
}

int ps5_copyin(pid_t pid, const void *buf, intptr_t addr, size_t len, void *) {
  return pt_copyin(pid, buf, addr, len);
}

int ps5_mprotect_rwx(pid_t pid, uint64_t addr, size_t len, void *) {
  return kernel_mprotect(pid, addr, len, PROT_READ | PROT_WRITE | PROT_EXEC);
}

int ps5_munmap(pid_t pid, intptr_t addr, size_t len, void *) {
  return pt_munmap(pid, addr, len);
}

int ps5_detach(pid_t pid, void *) {
  const int rc = pt_detach(pid, 0);
  onion_ptrace_auth_release();
  return rc;
}

int map_code_cave_common(pid_t pid, uint64_t addr, size_t len) {
  CodeCaveMapOps ops{};
  ops.attach = ps5_attach;
  ops.mmap = ps5_mmap;
  ops.copyin = ps5_copyin;
  ops.mprotect_rwx = ps5_mprotect_rwx;
  ops.munmap = ps5_munmap;
  ops.detach = ps5_detach;

  uint64_t mapped_page = 0;
  intptr_t mmap_ret = 0;
  const CodeCaveMapStatus rc =
      map_code_cave_with_ops(pid, addr, len, ops, &mapped_page, &mmap_ret);
  switch (rc) {
  case CodeCaveMapStatus::Ok:
    return 0;
  case CodeCaveMapStatus::InvalidRange:
    LOG_ERROR("[Cheat] code cave invalid range addr=0x%llx len=%zu",
              static_cast<unsigned long long>(addr), len);
    return -1;
  case CodeCaveMapStatus::AttachFailed:
    LOG_ERROR("[Cheat] code cave attach failed pid=%d errno=%d", pid, errno);
    return -1;
  case CodeCaveMapStatus::MmapFailed:
    LOG_ERROR("[Cheat] code cave mmap failed page=0x%llx ret=0x%llx",
              static_cast<unsigned long long>(mapped_page),
              static_cast<unsigned long long>(mmap_ret));
    return -1;
  case CodeCaveMapStatus::FaultInFailed:
    LOG_ERROR("[Cheat] code cave fault-in failed page=0x%llx errno=%d",
              static_cast<unsigned long long>(mapped_page), errno);
    return -1;
  case CodeCaveMapStatus::MprotectFailed:
    LOG_ERROR("[Cheat] code cave mprotect failed page=0x%llx",
              static_cast<unsigned long long>(mapped_page));
    return -1;
  }
  return -1;
}

class MdbgBackend final : public IMemoryBackend {
public:
  int read(pid_t pid, uint64_t addr, void *buf, size_t len) override {
    return mdbg_copyout(pid, static_cast<intptr_t>(addr), buf, len);
  }
  int write(pid_t pid, uint64_t addr, const void *buf, size_t len) override {
    return mdbg_copyin(pid, buf, static_cast<intptr_t>(addr), len);
  }
  int map_code_cave(pid_t pid, uint64_t addr, size_t len) override {
    return map_code_cave_common(pid, addr, len);
  }
};

class KdirectBackend final : public IMemoryBackend {
public:
  int read(pid_t pid, uint64_t addr, void *buf, size_t len) override {
    return onion_proc_copyout(pid, addr, buf, len);
  }
  int write(pid_t pid, uint64_t addr, const void *buf, size_t len) override {
    return onion_proc_copyin(pid, addr, buf, len);
  }
  int map_code_cave(pid_t pid, uint64_t addr, size_t len) override {
    return map_code_cave_common(pid, addr, len);
  }
};

class Ps5CheatRuntime final : public ICheatRuntime {
public:
  uint32_t firmware_major() const override { return query_fw_major(); }
  std::unique_ptr<IMemoryBackend> create_backend(
      uint32_t fw_major) const override {
    return MemoryBackendFactory::create(fw_major);
  }
  int find_module(pid_t pid, const char *name,
                  util_module_info_t *out) const override {
    return lookup_module_in_pid(pid, name, out);
  }
  int find_module_in_app(int32_t appid, const char *name, pid_t *pid_out,
                         util_module_info_t *out) const override {
    return lookup_module_in_app(appid, name, pid_out, out);
  }
};

} // namespace

std::unique_ptr<IMemoryBackend> MemoryBackendFactory::create(uint32_t fw_major) {
  if (fw_major >= 0x840) {
    return std::make_unique<KdirectBackend>();
  }
  return std::make_unique<MdbgBackend>();
}

const ICheatRuntime &default_cheat_runtime() {
  static const Ps5CheatRuntime kRuntime;
  return kRuntime;
}

} // namespace onion::cheats
