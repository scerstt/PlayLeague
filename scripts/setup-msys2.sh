#!/usr/bin/env bash
# One-time toolchain setup, run in an MSYS2 UCRT64 shell (winget install MSYS2.MSYS2).
#   - GCC, CMake, Ninja, pkg-config, libusb, webview (WebView2 window), xxd (vim)
#   - mipsel binutils built from GNU source into /opt/mipsel: wifi-sdr assembles the small program that runs
#     on the adapter's own CPU with them (MSYS2 has no package for this cross assembler)
set -euo pipefail
pacman -S --needed --noconfirm git make bison flex texinfo vim diffutils \
  mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-libusb mingw-w64-ucrt-x86_64-webview \
  mingw-w64-ucrt-x86_64-sqlite3 mingw-w64-ucrt-x86_64-libjpeg-turbo mingw-w64-ucrt-x86_64-nsis

if [ ! -x /opt/mipsel/bin/mipsel-linux-gnu-as ]; then
  V=2.45
  W=$(mktemp -d)
  cd "$W"
  curl -sSLO "https://ftp.gnu.org/gnu/binutils/binutils-$V.tar.xz"
  tar xf "binutils-$V.tar.xz"
  mkdir build && cd build
  "../binutils-$V/configure" --target=mipsel-linux-gnu --prefix=/opt/mipsel --disable-nls --disable-werror \
    --disable-gdb --disable-gprof --disable-gold --disable-sim --disable-libctf --disable-gprofng >/dev/null
  make -j"$(nproc)" >/dev/null
  make install >/dev/null
  cd / && rm -rf "$W"
fi
/opt/mipsel/bin/mipsel-linux-gnu-as --version | head -1
