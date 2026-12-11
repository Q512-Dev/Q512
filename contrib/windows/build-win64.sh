#!/usr/bin/env bash
# Cross-builds q512d, q512-miner, q512-wallet and q512-gui for Windows x64 (static)
# and packages them as <outdir>/q512-win64-<shortsha>.zip.
# Usage: Q512_WIN_DEPS=/path/to/prefix Q512_GUI_DEPS=/path/to/gui-prefix contrib/windows/build-win64.sh <builddir> <outdir> [extra cmake args]
# Pass -DQ512_ENABLE_PROVISIONAL_MAINNET=ON to produce a *-devtest.zip
# with --development-allow-provisional-mainnet baked into start-node.bat.
set -euo pipefail
: "${Q512_WIN_DEPS:?set Q512_WIN_DEPS (see build-deps.sh)}"
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${1:?build dir}"; OUT="${2:?output dir}"; shift 2
P="$Q512_WIN_DEPS"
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
cmake -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$SRC/contrib/windows/toolchain-mingw64.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$P" \
  -DOPENSSL_ROOT_DIR="$Q512_WIN_DEPS" -DOPENSSL_USE_STATIC_LIBS=ON -DOQS_LIBRARY="$Q512_WIN_DEPS/lib/liboqs.a" \
  -DQ512_BUILD_TESTS=OFF "${GUI_ARGS[@]}" \
  "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++" "$@"
ninja -C "$BUILD" q512d q512-miner q512-wallet q512-wallet-agent "${GUI_BINS[@]}"
SHA="$(git -C "$SRC" rev-parse --short HEAD)"
NAME="q512-win64-$SHA"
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
for exe in q512d q512-miner q512-wallet q512-wallet-agent "${GUI_BINS[@]}"; do
  x86_64-w64-mingw32-strip -o "$STAGE/$exe.exe" "$BUILD/$exe.exe"
done
cp "$SRC"/contrib/windows/package/* "$STAGE/"
if [[ "$DEVTEST" -eq 1 ]]; then
  "$SRC/contrib/package-devtest-overlay.sh" "$STAGE" windows
fi
(cd "$STAGE" && sha256sum *.exe > SHA256SUMS.txt)
(cd "$(dirname "$STAGE")" && rm -f "$OUT/$ARCHIVE.zip" && zip -qr -X "$OUT/$ARCHIVE.zip" "$NAME")
echo "$OUT/$ARCHIVE.zip"
