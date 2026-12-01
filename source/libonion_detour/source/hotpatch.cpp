/* Copyright (C) 2026 OnionHEN */

#include <onion/hotpatch.h>

#include <cstring>

bool onion_x64_build_atomic_patch(
    uintptr_t target_address,
    const uint8_t current[ONION_X64_ATOMIC_PATCH_SIZE],
    uintptr_t destination,
    struct onion_x64_atomic_patch *patch) {
  if (!current || !destination || !patch ||
      (target_address % ONION_X64_ATOMIC_PATCH_SIZE) != 0) {
    return false;
  }

  std::memcpy(patch->expected, current, ONION_X64_ATOMIC_PATCH_SIZE);
  std::memcpy(patch->desired, current, ONION_X64_ATOMIC_PATCH_SIZE);

  static constexpr uint8_t prefix[] = {0xff, 0x25, 0, 0, 0, 0};
  std::memcpy(patch->desired, prefix, sizeof(prefix));
  const uint64_t hook_address = destination;
  std::memcpy(patch->desired + sizeof(prefix), &hook_address,
              sizeof(hook_address));
  return true;
}

bool onion_x64_build_restore_patch(
    uintptr_t target_address,
    const struct onion_x64_atomic_patch *installed,
    struct onion_x64_atomic_patch *restore) {
  if (!installed || !restore ||
      (target_address % ONION_X64_ATOMIC_PATCH_SIZE) != 0) {
    return false;
  }

  struct onion_x64_atomic_patch inverse{};
  std::memcpy(inverse.expected, installed->desired,
              ONION_X64_ATOMIC_PATCH_SIZE);
  std::memcpy(inverse.desired, installed->expected,
              ONION_X64_ATOMIC_PATCH_SIZE);
  *restore = inverse;
  return true;
}
