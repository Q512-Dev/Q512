#!/usr/bin/env bash
# Builds the static libraries the q512-gui wallet window links against:
#   musl (Linux):    xorgproto, xtrans, libXau, xcb-proto, libxcb, libX11,
#                    libXext and SDL2, all static, into $Q512_GUI_WORK/musl-prefix
#   MinGW (Windows): SDL2 static, into $Q512_GUI_WORK/win-prefix
# Dear ImGui is vendored in third_party/imgui and needs no build step.
#
# Usage: Q512_GUI_WORK=/path/to/workdir Q512_MUSL_TC=/path/to/x86_64-linux-musl-native \
#        contrib/gui/build-gui-deps.sh [all|musl|win]
# Then build packages with Q512_GUI_DEPS=$Q512_GUI_WORK/musl-prefix (Linux) or
# Q512_GUI_DEPS=$Q512_GUI_WORK/win-prefix (Windows).
# Source tarballs are downloaded into $Q512_GUI_WORK/src and checked against
# the SHA-256 values below before use.
set -euo pipefail
: "${Q512_GUI_WORK:?set Q512_GUI_WORK to a work directory}"
D="$Q512_GUI_WORK"
SRC_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
MP=$D/musl-prefix; WP=$D/win-prefix
J="${J:-$(nproc)}"
XORG=https://xorg.freedesktop.org/archive/individual
SOURCES=(
  "$XORG/proto/xorgproto-2024.1.tar.xz 372225fd40815b8423547f5d890c5debc72e88b91088fbfb13158c20495ccb59"
  "$XORG/lib/xtrans-1.5.2.tar.xz 5c5cbfe34764a9131d048f03c31c19e57fb4c682d67713eab6a65541b4dff86c"
  "$XORG/lib/libXau-1.0.12.tar.xz 74d0e4dfa3d39ad8939e99bda37f5967aba528211076828464d2777d477fc0fb"
  "$XORG/proto/xcb-proto-1.17.0.tar.xz 2c1bacd2110f4799f74de6ebb714b94cf6f80fb112316b1219480fd22562148c"
  "$XORG/lib/libxcb-1.17.0.tar.xz 599ebf9996710fea71622e6e184f3a8ad5b43d0e5fa8c4e407123c88a59a6d55"
  "$XORG/lib/libX11-1.8.10.tar.xz 2b3b3dad9347db41dca56beb7db5878f283bde1142f04d9f8e478af435dfdc53"
  "$XORG/lib/libXext-1.3.6.tar.xz edb59fa23994e405fdc5b400afdf5820ae6160b94f35e3dc3da4457a16e89753"
  "https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz 24b574f71c87a763f50704bbb630cbe38298d544a1f890f099a4696b1d6beba4"
)
mkdir -p "$D/src" "$D/b"
for entry in "${SOURCES[@]}"; do
  url="${entry% *}"; sum="${entry##* }"; file="$D/src/$(basename "$url")"
  [[ -f "$file" ]] || curl -fL --retry 3 -o "$file" "$url"
  echo "$sum  $file" | sha256sum -c --quiet - || { echo "checksum mismatch: $file" >&2; exit 1; }
done
cd "$D/b"
musl_env() {
  : "${Q512_MUSL_TC:?set Q512_MUSL_TC to the musl.cc x86_64-linux-musl-native tree}"
  TC="$Q512_MUSL_TC"
  export CC=$TC/bin/gcc CXX=$TC/bin/g++ AR=$TC/bin/ar RANLIB=$TC/bin/ranlib
  export PKG_CONFIG_LIBDIR=$MP/lib/pkgconfig:$MP/share/pkgconfig PKG_CONFIG_PATH=
  export CFLAGS="-O2 -fPIC" CPPFLAGS="-I$MP/include" LDFLAGS="-L$MP/lib"
  export ACLOCAL_PATH=$MP/share/aclocal PYTHONPATH=$(echo $MP/lib/python3*/site-packages 2>/dev/null || true)
}
at() { # name tarball extra-args
  local t=$1; shift; rm -rf ${t%.tar.*}; tar xf $D/src/$t; cd ${t%.tar.*}
  ./configure --prefix=$MP --host=x86_64-linux-musl --build=x86_64-pc-linux-gnu --enable-static --disable-shared "$@"
  make -j$J; make install; cd ..
}
if [[ "${1:-all}" == all || "$1" == musl ]]; then
musl_env
if [[ ! -f $MP/lib/libXext.a ]]; then
at xorgproto-2024.1.tar.xz
at xtrans-1.5.2.tar.xz
at libXau-1.0.12.tar.xz
rm -rf xcb-proto-1.17.0; tar xf $D/src/xcb-proto-1.17.0.tar.xz; (cd xcb-proto-1.17.0 && ./configure --prefix=$MP && make install)
export PYTHONPATH=$(echo $MP/lib/python3*/site-packages)
at libxcb-1.17.0.tar.xz --disable-devel-docs --without-doxygen
at libX11-1.8.10.tar.xz --disable-loadable-i18n --disable-loadable-xcursor --disable-xf86bigfont --disable-malloc0returnsnull --disable-specs --without-xmlto --without-fop
at libXext-1.3.6.tar.xz --disable-malloc0returnsnull --disable-specs --without-xmlto --without-fop
fi
rm -rf SDL2-musl; mkdir SDL2-musl; tar xf $D/src/SDL2-2.30.9.tar.gz -C SDL2-musl --strip-components=1
cmake -S SDL2-musl -B SDL2-musl/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=$TC/bin/gcc -DCMAKE_INSTALL_PREFIX=$MP -DCMAKE_PREFIX_PATH=$MP -DCMAKE_FIND_ROOT_PATH="$MP;$TC" \
  -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DSDL_X11=ON -DSDL_X11_SHARED=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF \
  -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_VULKAN=OFF -DSDL_OFFSCREEN=OFF -DSDL_DUMMYVIDEO=ON \
  -DSDL_AUDIO=OFF -DSDL_HAPTIC=OFF -DSDL_JOYSTICK=OFF -DSDL_HIDAPI=OFF -DSDL_SENSOR=OFF -DSDL_POWER=OFF \
  -DSDL_LOADSO=OFF -DSDL_X11_XCURSOR=OFF -DSDL_X11_XINPUT=OFF -DSDL_X11_XRANDR=OFF -DSDL_X11_XSCRNSAVER=OFF \
  -DSDL_X11_XSHAPE=OFF -DSDL_X11_XFIXES=OFF -DSDL_X11_XDBE=OFF -DSDL_IBUS=OFF -DSDL_DBUS=OFF -DSDL_LIBUDEV=OFF \
  -DSDL_PTHREADS=ON -DSDL_LIBC=ON -DSDL_STATIC_PIC=ON -DHAVE_XGENERICEVENT=1 -DSDL_VIDEO_DRIVER_X11_HAS_XKBKEYCODETOKEYSYM=1 "-DCMAKE_C_STANDARD_LIBRARIES=-L$MP/lib -lXext -lX11 -lxcb -lXau"
ninja -C SDL2-musl/build install
fi
if [[ "${1:-all}" == all || "$1" == win ]]; then
rm -rf SDL2-win; mkdir SDL2-win; tar xf $D/src/SDL2-2.30.9.tar.gz -C SDL2-win --strip-components=1
cmake -S SDL2-win -B SDL2-win/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$SRC_ROOT/contrib/windows/toolchain-mingw64.cmake -DCMAKE_INSTALL_PREFIX=$WP \
  -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DSDL_AUDIO=OFF -DSDL_HAPTIC=OFF -DSDL_JOYSTICK=OFF -DSDL_HIDAPI=OFF \
  -DSDL_SENSOR=OFF -DSDL_POWER=OFF -DSDL_VULKAN=OFF
ninja -C SDL2-win/build install
fi
echo GUI-DEPS-DONE
