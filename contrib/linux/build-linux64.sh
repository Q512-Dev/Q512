#!/usr/bin/env bash
# Builds fully static x86_64 musl binaries (q512d, q512-miner, q512-wallet,
# and the q512-gui wallet window)
# and packages them as <outdir>/q512-linux64-<shortsha>.tar.gz.
# Usage: Q512_LINUX_DEPS=/path/to/prefix Q512_MUSL_TC=/path/to/musl-native \
#        Q512_GUI_DEPS=/path/to/gui-prefix (static SDL2 + X11, see contrib/gui/build-gui-deps.sh) \
#        contrib/linux/build-linux64.sh <builddir> <outdir> [extra cmake args]
# Pass -DQ512_ENABLE_PROVISIONAL_MAINNET=ON to produce a *-devtest.tar.gz
# with --development-allow-provisional-mainnet baked into start-node.sh.
set -euo pipefail
: "${Q512_LINUX_DEPS:?set Q512_LINUX_DEPS (musl prefix with liboqs, LMDB, OpenSSL)}"
: "${Q512_MUSL_TC:?set Q512_MUSL_TC to the musl.cc x86_64-linux-musl-native tree}"
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${1:?build dir}"; OUT="${2:?output dir}"; shift 2
P="$Q512_LINUX_DEPS"
# The wallet window needs static SDL2 (and on Linux static X11) from
# contrib/gui/build-gui-deps.sh. Set Q512_SKIP_GUI=1 to build without it.
GUI_ARGS=(-DQ512_BUILD_WALLET_GUI=OFF)
GUI_BINS=()
if [[ "${Q512_SKIP_GUI:-0}" != 1 ]]; then
  : "${Q512_GUI_DEPS:?set Q512_GUI_DEPS (contrib/gui/build-gui-deps.sh), or Q512_SKIP_GUI=1}"
  GUI_ARGS=(-DQ512_BUILD_WALLET_GUI=ON)
  GUI_BINS=(q512-gui)
  export Q512_GUI_DEPS
  P="$P;$Q512_GUI_DEPS"
fi
TC="$Q512_MUSL_TC"
export PATH="$TC/bin:$PATH"
cmake -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$SRC/contrib/linux/toolchain-musl.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$P" \
  -DOPENSSL_ROOT_DIR="$Q512_LINUX_DEPS" -DOPENSSL_USE_STATIC_LIBS=ON -DOQS_LIBRARY="$Q512_LINUX_DEPS/lib/liboqs.a" \
  -DQ512_BUILD_TESTS=OFF "${GUI_ARGS[@]}" \
  "-DCMAKE_EXE_LINKER_FLAGS=-static -no-pie" "$@"
ninja -C "$BUILD" q512d q512-miner q512-wallet q512-wallet-agent "${GUI_BINS[@]}"
SHA="$(git -C "$SRC" rev-parse --short HEAD)"
NAME="q512-linux64-$SHA"
DEVTEST=0
ARCHIVE="$NAME"
for arg in "$@"; do
  if [[ "$arg" == *Q512_ENABLE_PROVISIONAL_MAINNET=ON* ]]; then
    DEVTEST=1
    ARCHIVE="$NAME-devtest"
  fi
done
STAGE="$(mktemp -d)/$NAME"
mkdir -p "$STAGE" "$OUT"
for bin in q512d q512-miner q512-wallet q512-wallet-agent "${GUI_BINS[@]}"; do
  "$TC/bin/x86_64-linux-musl-strip" -o "$STAGE/$bin" "$BUILD/$bin"
  chmod +x "$STAGE/$bin"
done
cp "$SRC"/contrib/linux/package/* "$STAGE/"
chmod +x "$STAGE"/start-node.sh "$STAGE"/start-miner.sh
if [[ "$DEVTEST" -eq 1 ]]; then
  "$SRC/contrib/package-devtest-overlay.sh" "$STAGE" linux
fi
(cd "$STAGE" && sha256sum q512d q512-miner q512-wallet q512-wallet-agent "${GUI_BINS[@]}" > SHA256SUMS.txt)
(cd "$(dirname "$STAGE")" && tar -czf "$OUT/$ARCHIVE.tar.gz" "$NAME")
echo "$OUT/$ARCHIVE.tar.gz"
