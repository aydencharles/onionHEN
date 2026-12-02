#!/usr/bin/env bash
# Shared host toolchain helpers for OnionHEN build scripts.

onion_detect_jobs() {
  if command -v nproc >/dev/null 2>&1; then
    nproc
  elif command -v sysctl >/dev/null 2>&1; then
    sysctl -n hw.ncpu 2>/dev/null || echo 4
  else
    echo 4
  fi
}

onion_resolve_llvm_config() {
  if [[ -n "${LLVM_CONFIG:-}" ]]; then
    if [[ -x "${LLVM_CONFIG}" ]]; then
      printf '%s' "${LLVM_CONFIG}"
      return 0
    fi
    if command -v "${LLVM_CONFIG}" >/dev/null 2>&1; then
      command -v "${LLVM_CONFIG}"
      return 0
    fi
    printf '[error] LLVM_CONFIG is not executable: %s\n' "${LLVM_CONFIG}" >&2
    return 2
  fi

  local found=""
  if found="$(command -v llvm-config 2>/dev/null)"; then
    printf '%s' "${found}"
    return 0
  fi
  if found="$(command -v llvm-config-18 2>/dev/null)"; then
    printf '%s' "${found}"
    return 0
  fi

  local candidate
  for candidate in \
    /usr/lib/llvm-18/bin/llvm-config \
    /opt/homebrew/opt/llvm@18/bin/llvm-config \
    /usr/local/opt/llvm@18/bin/llvm-config; do
    if [[ -x "${candidate}" ]]; then
      printf '%s' "${candidate}"
      return 0
    fi
  done
  return 1
}
