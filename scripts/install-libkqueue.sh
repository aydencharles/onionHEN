#!/bin/sh
# Install the Linux kqueue/kevent compatibility library used by host tests.
#
# Ubuntu's libkqueue-dev 2.3.1 (and upstream through 2.6.3) compiles, but a
# directory watch does not report a new file as NOTE_WRITE. Host tests need
# that. This pin is upstream master after that mapping landed.
set -eu

PIN=46a3e130f88b0b0742575dcb01d77e336538024b
PREFIX="${LIBKQUEUE_PREFIX:-/usr/local}"

needs_root_for_prefix() {
  if [ "$(id -u)" -eq 0 ]; then
    return 1
  fi
  dir="$PREFIX"
  while [ ! -e "$dir" ]; do
    parent=$(dirname "$dir")
    [ "$parent" = "$dir" ] && break
    dir="$parent"
  done
  [ ! -w "$dir" ]
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 3 "https://github.com/mheily/libkqueue/archive/${PIN}.tar.gz" |
  tar -xz -C "$tmp"
src="$tmp/libkqueue-${PIN}"

cmake -S "$src" -B "$tmp/build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DCMAKE_INSTALL_LIBDIR=lib \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build "$tmp/build" --parallel
if needs_root_for_prefix; then
  sudo cmake --install "$tmp/build"
  sudo ldconfig || true
else
  cmake --install "$tmp/build"
  if [ "$(id -u)" -eq 0 ]; then
    ldconfig || true
  fi
fi
