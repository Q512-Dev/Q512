#!/bin/bash
# Builds the static miniupnpc used for the optional UPnP port mapping
# (q512d --upnp / upnp=1). Usage:
#   contrib/deps/build-miniupnpc.sh <install-prefix> [extra cmake args]
# e.g. for the release builds:
#   ... $Q512_LINUX_DEPS -DCMAKE_TOOLCHAIN_FILE=contrib/linux/toolchain-musl.cmake
#   ... $Q512_WIN_DEPS   -DCMAKE_TOOLCHAIN_FILE=contrib/windows/toolchain-mingw64.cmake
# If miniupnpc is not found at configure time, Q512 builds without UPnP
# (the option then reports "unavailable (built without UPnP)").
set -euo pipefail
PREFIX=${1:?install prefix}; shift
VER=2.3.3
SHA=8cf2c833b3e76fc4893ff29c2a376e3394962449e5970e373c0a91421724d222
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
curl -fsSL -o "$WORK/m.tar.gz" "https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_${VER//./_}.tar.gz"
echo "$SHA  $WORK/m.tar.gz" | sha256sum -c -
tar -xzf "$WORK/m.tar.gz" -C "$WORK"
cmake -S "$WORK/miniupnp-miniupnpc_${VER//./_}/miniupnpc" -B "$WORK/build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" -DUPNPC_BUILD_STATIC=ON -DUPNPC_BUILD_SHARED=OFF \
  -DUPNPC_BUILD_TESTS=OFF -DUPNPC_BUILD_SAMPLE=OFF "$@"
cmake --build "$WORK/build" -j"$(nproc)"
cmake --install "$WORK/build"
