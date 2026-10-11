#!/bin/bash
# Builds Prism's 32-bit Wine bridges (for a 32-bit game running under Wine/Proton).
# Run as root inside WSL Ubuntu 24.04:  bash build-winelibs.sh /mnt/c/Users/<you>/tools/prism
set -euo pipefail
SRC="$1"
export DEBIAN_FRONTEND=noninteractive
dpkg --add-architecture i386
apt-get update -q
apt-get install -y -q cmake make pkg-config gcc-multilib g++-multilib \
  wine32-tools:i386 libwine-dev:i386 \
  libglib2.0-dev:i386 libspeechd-dev:i386
mkdir -p /root/prism-wl
cp -r "$SRC/winelibs" "$SRC/source" "$SRC/cmake" /root/prism-wl/
cd /root/prism-wl
export PKG_CONFIG_LIBDIR=/usr/lib/i386-linux-gnu/pkgconfig:/usr/share/pkgconfig
cmake -S winelibs -B build32 -DCMAKE_TOOLCHAIN_FILE=/root/prism-wl/cmake/winelib-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS=-m32 -DCMAKE_CXX_FLAGS=-m32 \
  -DCMAKE_SHARED_LINKER_FLAGS=-m32 -DCMAKE_INSTALL_PREFIX=/root/prism-wl/out32
cmake --build build32 -j"$(nproc)"
cmake --install build32
find /root/prism-wl/out32 -type f
mkdir -p "$SRC/winelibs-out32"
cp -r /root/prism-wl/out32/. "$SRC/winelibs-out32/"
