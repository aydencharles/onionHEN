#!/usr/bin/env bash
# Rebuild third_party/keystone/lib/libkeystone.a against PS5_PAYLOAD_SDK.
# Normal builds use the checked-in static archive directly; run this only when
# upgrading the PS5 SDK or host LLVM major version.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/lib/toolchain.sh
source "${ROOT}/scripts/lib/toolchain.sh"
VERSION="${KEYSTONE_VERSION:-0.9.2}"
ARCHIVE=""
OUTPUT="${ROOT}/third_party/keystone/lib/libkeystone.a"
JOBS="$(onion_detect_jobs)"

usage() {
  cat <<EOF
Rebuild prebuilt PS5 libkeystone.a from upstream Keystone source

Usage: $(basename "$0") [options]

Options:
  --version <ver>   Upstream Keystone tag (default: ${VERSION})
  --archive <path>  Use a local Keystone source tarball instead of downloading
  --output <path>   Destination archive path
                    (default: ${OUTPUT})
  --jobs <n>        Parallel build jobs (default: ${JOBS})
  -h, --help        Show this help
EOF
}

die() { printf '[error] %s\n' "$*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version) VERSION="$2"; shift 2 ;;
    --archive) ARCHIVE="$2"; shift 2 ;;
    --output) OUTPUT="$2"; shift 2 ;;
    --jobs) JOBS="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) die "Unknown option: $1 (see --help)" ;;
  esac
done

PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-${PS5SDK:-}}"
[[ -n "${PS5_PAYLOAD_SDK}" ]] || die "PS5_PAYLOAD_SDK is not set"
[[ -x "${PS5_PAYLOAD_SDK}/bin/prospero-cmake" ]] || die "prospero-cmake not found under ${PS5_PAYLOAD_SDK}"
command -v cmake >/dev/null 2>&1 || die "missing command: cmake"
command -v ninja >/dev/null 2>&1 || die "missing command: ninja"

rc=0
detected_llvm_config="$(onion_resolve_llvm_config)" || rc=$?
if [[ "${rc}" -eq 0 ]]; then
  export LLVM_CONFIG="${detected_llvm_config}"
elif [[ "${rc}" -eq 2 ]]; then
  exit 1
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/onion-keystone-ps5.XXXXXX")"
trap 'rm -rf "${tmp}"' EXIT

if [[ -n "${ARCHIVE}" ]]; then
  [[ -f "${ARCHIVE}" ]] || die "archive not found: ${ARCHIVE}"
  tar -xzf "${ARCHIVE}" -C "${tmp}"
else
  command -v curl >/dev/null 2>&1 || die "missing command: curl"
  url="https://github.com/keystone-engine/keystone/archive/refs/tags/${VERSION}.tar.gz"
  curl -fsSL --retry 3 "${url}" | tar -xz -C "${tmp}"
fi

ksrc="${tmp}/keystone-${VERSION}"
[[ -d "${ksrc}" ]] || die "expected source directory missing: ${ksrc}"

python3 - "${ksrc}" <<'PY'
import pathlib, sys

ksrc = pathlib.Path(sys.argv[1])

stlextras = ksrc / "llvm/include/llvm/ADT/STLExtras.h"
text = stlextras.read_text()
if "#include <cstdint>" not in text:
    text = text.replace("#include <cstddef>\n", "#include <cstddef>\n#include <cstdint>\n", 1)
    stlextras.write_text(text)

for rel in ("CMakeLists.txt", "llvm/CMakeLists.txt"):
    cm = ksrc / rel
    cm.write_text(cm.read_text().replace("CMP0051 OLD", "CMP0051 NEW"))
PY

build_dir="${tmp}/build"
"${PS5_PAYLOAD_SDK}/bin/prospero-cmake" \
  -S "${ksrc}" \
  -B "${build_dir}" \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DBUILD_SHARED_LIBS=OFF \
  -DBUILD_LIBS_ONLY=ON \
  -DLLVM_TARGETS_TO_BUILD=X86 \
  -DCMAKE_C_FLAGS="-Wno-error" \
  -DCMAKE_CXX_FLAGS="-Wno-error"

cmake --build "${build_dir}" -j"${JOBS}" --target keystone

built_lib="$(find "${build_dir}" -name 'libkeystone.a' | head -n 1)"
[[ -f "${built_lib}" ]] || die "libkeystone.a was not produced under ${build_dir}"

mkdir -p "$(dirname "${OUTPUT}")"
cp -f "${built_lib}" "${OUTPUT}"

if command -v sha256sum >/dev/null 2>&1; then
  sha256="$(sha256sum "${OUTPUT}" | awk '{print $1}')"
elif command -v shasum >/dev/null 2>&1; then
  sha256="$(shasum -a 256 "${OUTPUT}" | awk '{print $1}')"
else
  sha256="<unavailable>"
fi

printf '[ok] wrote %s (sha256: %s)\n' "${OUTPUT}" "${sha256}"
