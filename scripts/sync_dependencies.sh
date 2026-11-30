#!/usr/bin/env bash
# Sync external dependencies for OnionHEN.
#
# kstuff is not bundled. Users load their own kstuff before OnionHEN.
# onion_elfldr.elf is built from this tree (private 9020 runtime loader).
# Removed: external elfldr.elf (9021 service), ps5debug, ps5-app-dumper,
# Byepervisor/hen.bin, embedded kstuff.elf, the kstuff-lite submodule
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TP="${ROOT}/third_party"
CACHE="${ONIONHEN_CACHE_DIR:-${ROOT}/.cache/dependencies}"

FROM_SOURCE=0
STUB_MISSING=0
FORCE_DOWNLOAD=0

log()  { printf '\n\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[ok]\033[0m %s\n' "$*"; }
die()  { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<EOF
Sync OnionHEN external dependencies.

kstuff is not downloaded or embedded. Load it with the exploit host
before sending OnionHEN.elf. This repository has no git submodules.

Runtime-only external dependency:
  elfldr @ 9021    https://github.com/ps5-payload-dev/elfldr
                  Required only for initial bootstrap; OnionHEN starts
                  onion_elfldr.elf @ 9020 for runtime launches.

Removed from OnionHEN (not synced):
  kstuff.elf, kstuff-lite submodule, external elfldr.elf (9021 service),
  ps5debug, ps5-app-dumper, Byepervisor/hen.bin

Options:
  --from-source       Accepted for compatibility; no payload is built
  --stub-missing      Accepted for compatibility; no placeholder is written
  --force             Accepted for compatibility; nothing is re-downloaded
  -h, --help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --from-source) FROM_SOURCE=1; shift ;;
    --stub-missing) STUB_MISSING=1; shift ;;
    --force) FORCE_DOWNLOAD=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown option: $1" ;;
  esac
done

main() {
  log "OnionHEN dependency sync"
  echo "  third_party = ${TP}"
  echo "  cache       = ${CACHE}"

  mkdir -p "${CACHE}"

  if [[ "${FORCE_DOWNLOAD}" -eq 1 || "${FROM_SOURCE}" -eq 1 || "${STUB_MISSING}" -eq 1 ]]; then
    ok "kstuff is not bundled; download and stub options have no payload to stage"
  fi

  ok "no embedded payload blobs to stage (kstuff is user-supplied)"
}

main
