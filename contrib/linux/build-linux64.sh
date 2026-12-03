#!/usr/bin/env bash
# Builds fully static x86_64 musl binaries (q512d, q512-miner, q512-wallet)
# and packages them as <outdir>/q512-linux64-<shortsha>.tar.gz.
# Usage: Q512_LINUX_DEPS=/path/to/prefix Q512_MUSL_TC=/path/to/musl-native \
#        contrib/linux/build-linux64.sh <builddir> <outdir> [extra cmake args]
set -euo pipefail
: "${Q512_LINUX_DEPS:?set Q512_LINUX_DEPS (musl prefix with liboqs, LMDB, OpenSSL)}"
: "${Q512_MUSL_TC:?set Q512_MUSL_TC to the musl.cc x86_64-linux-musl-native tree}"
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${1:?build dir}"; OUT="${2:?output dir}"; shift 2
P="$Q512_LINUX_DEPS"
TC="$Q512_MUSL_TC"
export PATH="$TC/bin:$PATH"
cmake -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$SRC/contrib/linux/toolchain-musl.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$P" \
  -DOPENSSL_ROOT_DIR="$P" -DOPENSSL_USE_STATIC_LIBS=ON -DOQS_LIBRARY="$P/lib/liboqs.a" \
  -DQ512_BUILD_TESTS=OFF \
  "-DCMAKE_EXE_LINKER_FLAGS=-static -no-pie" "$@"
ninja -C "$BUILD" q512d q512-miner q512-wallet
SHA="$(git -C "$SRC" rev-parse --short HEAD)"
NAME="q512-linux64-$SHA"
STAGE="$(mktemp -d)/$NAME"
mkdir -p "$STAGE" "$OUT"
for bin in q512d q512-miner q512-wallet; do
  "$TC/bin/x86_64-linux-musl-strip" -o "$STAGE/$bin" "$BUILD/$bin"
  chmod +x "$STAGE/$bin"
done
cp "$SRC"/contrib/linux/package/* "$STAGE/"
chmod +x "$STAGE"/start-node.sh "$STAGE"/start-miner.sh
(cd "$STAGE" && sha256sum q512d q512-miner q512-wallet > SHA256SUMS.txt)
(cd "$(dirname "$STAGE")" && tar -czf "$OUT/$NAME.tar.gz" "$NAME")
echo "$OUT/$NAME.tar.gz"
