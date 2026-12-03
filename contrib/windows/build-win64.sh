#!/usr/bin/env bash
# Cross-builds q512d, q512-miner and q512-wallet for Windows x64 (static)
# and packages them as <outdir>/q512-win64-<shortsha>.zip.
# Usage: Q512_WIN_DEPS=/path/to/prefix contrib/windows/build-win64.sh <builddir> <outdir> [extra cmake args]
set -euo pipefail
: "${Q512_WIN_DEPS:?set Q512_WIN_DEPS (see build-deps.sh)}"
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${1:?build dir}"; OUT="${2:?output dir}"; shift 2
P="$Q512_WIN_DEPS"
cmake -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$SRC/contrib/windows/toolchain-mingw64.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$P" \
  -DOPENSSL_ROOT_DIR="$P" -DOPENSSL_USE_STATIC_LIBS=ON -DOQS_LIBRARY="$P/lib/liboqs.a" \
  -DQ512_BUILD_TESTS=OFF \
  "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++" "$@"
ninja -C "$BUILD" q512d q512-miner q512-wallet
SHA="$(git -C "$SRC" rev-parse --short HEAD)"
NAME="q512-win64-$SHA"
STAGE="$(mktemp -d)/$NAME"
mkdir -p "$STAGE" "$OUT"
for exe in q512d q512-miner q512-wallet; do
  x86_64-w64-mingw32-strip -o "$STAGE/$exe.exe" "$BUILD/$exe.exe"
done
cp "$SRC"/contrib/windows/package/* "$STAGE/"
(cd "$STAGE" && sha256sum *.exe > SHA256SUMS.txt)
(cd "$(dirname "$STAGE")" && rm -f "$OUT/$NAME.zip" && zip -qr -X "$OUT/$NAME.zip" "$NAME")
echo "$OUT/$NAME.zip"
