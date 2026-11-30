#pragma once

#include <cstdint>
#include <memory>
#include <sys/types.h>

#include "cheats/i_memory_backend.hpp"
#include <onion/target_module_info.h>

namespace onion::cheats {

/**
 * Runtime seam for process/module lookup and memory backend creation.
 * Production PS5 builds bind default_cheat_runtime() in daemon; host tests inject a fake.
 */
class ICheatRuntime {
public:
  virtual ~ICheatRuntime() = default;

  virtual uint32_t firmware_major() const = 0;
  virtual std::unique_ptr<IMemoryBackend> create_backend(
      uint32_t fw_major) const = 0;
  virtual int find_module(pid_t pid, const char *name,
                          util_module_info_t *out) const = 0;
  virtual int find_module_in_app(int32_t appid, const char *name,
                                 pid_t *pid_out,
                                 util_module_info_t *out) const = 0;
};

/** Default PS5 runtime (defined in daemon's target_patch_runtime.cpp; stubbed in host tests). */
const ICheatRuntime &default_cheat_runtime();

} // namespace onion::cheats
