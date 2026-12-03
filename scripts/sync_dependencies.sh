#!/usr/bin/env bash
# Initialize pinned external source dependencies for OnionHEN-NG.
#
# Both payloads are built from the exact gitlink revisions recorded in this
# repository. Kstuff-ng is embedded in OnionHEN.elf and auto-loaded during
# bootstrap; a standalone kstuff.elf is also staged. The external elfldr supplies
# the first-hop listener on port 9021; OnionHEN builds its private :9020 loader.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TP="${ROOT}/third_party"
CACHE="${ONIONHEN_CACHE_DIR:-${ROOT}/.cache/dependencies}"

FROM_SOURCE=0
STUB_MISSING=0
FORCE_UPDATE=0
SUBMODULES=(third_party/kstuff-ng third_party/elfldr)

log()  { printf '\n\033[1;34m==>\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[ok]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[warn]\033[0m %s\n' "$*"; }
die()  { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<EOF
Initialize OnionHEN's pinned external payload source repositories.

Submodules:
  third_party/kstuff-ng  kadorna1/kstuff-ng (embedded bootstrap payload)
  third_party/elfldr     kadorna1/elfldr (external first-hop loader, port 9021)

The gitlink commits in this repository are authoritative. Nested kstuff
submodules (BearSSL and isa-l_crypto) are initialized recursively. A small
compatibility patch script ports the previous SDK v0.45 build fixes and
the verified firmware 2.50 anchor correction onto upstream kstuff-ng v1.02.

Options:
  --from-source       Accepted for compatibility; sources are always built
  --stub-missing      Accepted for compatibility; no placeholder ELFs are made
  --force             Force checkout of the pinned submodule revisions
  -h, --help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --from-source) FROM_SOURCE=1; shift ;;
    --stub-missing) STUB_MISSING=1; shift ;;
    --force) FORCE_UPDATE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown option: $1" ;;
  esac
done

main() {
  log "Syncing pinned OnionHEN payload sources"
  echo "  third_party = ${TP}"
  echo "  cache       = ${CACHE} (reserved for host build dependencies)"

  command -v git >/dev/null 2>&1 || die "git is required to initialize payload submodules"
  git -C "${ROOT}" rev-parse --is-inside-work-tree >/dev/null 2>&1 ||
    die "run this script from a Git checkout; source archives do not contain pinned submodules"
  [[ -f "${ROOT}/.gitmodules" ]] || die ".gitmodules is missing"

  mkdir -p "${CACHE}"
  git -C "${ROOT}" submodule sync --recursive
  local update_args=(--init --recursive --depth 1)
  [[ "${FORCE_UPDATE}" -eq 1 ]] && update_args+=(--force)
  git -C "${ROOT}" submodule update "${update_args[@]}" -- "${SUBMODULES[@]}"

  [[ -f "${TP}/kstuff-ng/Makefile" ]] ||
    die "kstuff-ng submodule was not initialized"
  [[ -f "${TP}/elfldr/Makefile" ]] ||
    die "elfldr submodule was not initialized"
  [[ -f "${TP}/kstuff-ng/module/BearSSL/src/ssl/ssl_engine.c" ]] ||
    warn "BearSSL submodule not populated yet; kstuff-ng make will initialize/check it"
  [[ -f "${TP}/kstuff-ng/module/isa-l_crypto/include/isa-l_crypto/aes_xts.h" ]] ||
    warn "isa-l_crypto submodule not populated yet; kstuff-ng make will initialize/check it"

  # Port the SDK v0.45 link paths and verified firmware 2.50 anchor fix.
  python3 "${ROOT}/scripts/patch_kstuff_ng.py"
  ok "Kstuff v1.02 compatibility patch applied"

  [[ "${FROM_SOURCE}" -eq 0 ]] || ok "source build mode selected"
  [[ "${STUB_MISSING}" -eq 0 ]] || warn "--stub-missing never creates fake payload binaries"
  ok "pinned kstuff-ng and elfldr sources are ready"
}

main
