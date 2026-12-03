#!/usr/bin/env bash
# Builds static Windows x64 dependencies for Q512 into $Q512_WIN_DEPS:
# liboqs 0.15.0 (ML-DSA-87 + ML-KEM-1024), LMDB 0.9.31, OpenSSL 3.5.4,
# plus a header-only Boost shim pointing at the host's Boost headers.
# Needs: mingw-w64 (posix), cmake, ninja, git, curl, perl, make.
set -euo pipefail
: "${Q512_WIN_DEPS:?set Q512_WIN_DEPS to an install prefix}"
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${Q512_WIN_DEPS_WORK:-$Q512_WIN_DEPS-src}"
P="$Q512_WIN_DEPS"
mkdir -p "$WORK" "$P/lib" "$P/include"
cd "$WORK"

[ -d liboqs ] || git clone --depth 1 -b 0.15.0 https://github.com/open-quantum-safe/liboqs.git
cmake -S liboqs -B oqs-build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$HERE/toolchain-mingw64.cmake" \
  -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
  -DOQS_BUILD_ONLY_LIB=ON -DOQS_USE_OPENSSL=OFF -DOQS_DIST_BUILD=ON \
  -DOQS_MINIMAL_BUILD="KEM_ml_kem_1024;SIG_ml_dsa_87"
ninja -C oqs-build install

[ -d lmdb ] || git clone --depth 1 -b LMDB_0.9.31 https://github.com/LMDB/lmdb.git
make -C lmdb/libraries/liblmdb clean >/dev/null || true
make -C lmdb/libraries/liblmdb CC=x86_64-w64-mingw32-gcc-posix AR=x86_64-w64-mingw32-ar XCFLAGS=-O2 liblmdb.a
cp lmdb/libraries/liblmdb/liblmdb.a "$P/lib/"
cp lmdb/libraries/liblmdb/lmdb.h "$P/include/"

V=3.5.4
[ -f openssl-$V.tar.gz ] || curl -fsSLO https://github.com/openssl/openssl/releases/download/openssl-$V/openssl-$V.tar.gz
rm -rf openssl-$V && tar xf openssl-$V.tar.gz
(cd openssl-$V && ./Configure mingw64 --cross-compile-prefix=x86_64-w64-mingw32- \
   no-shared no-tests no-docs no-apps --prefix="$P" --libdir=lib CC=gcc-posix CXX=g++-posix &&
 make -j"$(nproc)" build_libs >/dev/null && make install_dev >/dev/null)

# Q512 only uses Boost.Multiprecision headers.
ln -sfn /usr/include/boost "$P/include/boost"
mkdir -p "$P/lib/cmake/Boost"
cat > "$P/lib/cmake/Boost/BoostConfig.cmake" <<CFG
set(Boost_FOUND TRUE)
set(Boost_VERSION 1.83.0)
if(NOT TARGET Boost::headers)
  add_library(Boost::headers INTERFACE IMPORTED)
  set_target_properties(Boost::headers PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "$P/include")
endif()
CFG
echo "Windows dependencies installed in $P"
