#!/usr/bin/env bash
# Release installer: dist/PlayLeague-Setup-<version>.exe (Play RX is released from its own repository)
# Run in an MSYS2 UCRT64 shell after scripts/build.sh (needs mingw-w64-ucrt-x86_64-nsis).
# The version comes from the VERSION file. With build/wdi/wdi-simple.exe present (scripts/build-libwdi.sh), the
# installer also sets up the WinUSB driver for the adapters.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build/win"
VERSION=$(tr -d ' \r\n' < "$ROOT/VERSION")
WDI="$ROOT/build/wdi/wdi-simple.exe"
command -v makensis >/dev/null || { echo "makensis not found: pacman -S mingw-w64-ucrt-x86_64-nsis" >&2; exit 1; }

SRC="${ARX_EXES:-$BUILD}"  # where the programs come from (ARX_EXES: a folder where they are already built)
if [ -n "${ARX_EXES:-}" ]; then
  [ -f "$SRC/PlayLeague.exe" ] || { echo "no PlayLeague.exe in $SRC" >&2; exit 1; }
elif ! cmake --build "$BUILD" --target PlayLeague PlayLeagueCam; then
  # Windows Application Control may refuse ninja: build with make in build/win-make and use those exes
  echo "ninja build failed: building in build/win-make instead" >&2
  cmake --build "$ROOT/build/win-make" --target PlayLeague PlayLeagueCam -j 12
  SRC="$ROOT/build/win-make"
fi
mkdir -p "$ROOT/dist"
for app in "PlayLeague|Play League"; do
  exe=${app%%|*}
  product=${app#*|}
  stage="$ROOT/dist/stage/$exe"
  rm -rf "$stage"
  mkdir -p "$stage/web" "$stage/licenses"
  # installed as PlayLeague.exe (shortcuts and updates keep working); the installer file carries the version
  cp "$SRC/$exe.exe" "$SRC/PlayLeagueCam.dll" "$stage/"
  cp "$BUILD/libusb-1.0.dll" "$BUILD/libwinpthread-1.dll" "$BUILD/libsqlite3-0.dll" "$stage/"
  cp "$ROOT"/web/*.html "$ROOT"/web/*.js "$ROOT"/web/*.css "$stage/web/"
  cp "$ROOT/NOTICE.txt" "$stage/"
  cp "$ROOT/LICENSE" "$stage/licenses/GPL-2.0.txt"
  cp "$ROOT/third_party/kepyur/third_party/libusb/COPYING" "$stage/licenses/LGPL-2.1-libusb.txt"
  # MSYS2 shell: /ucrt64; another bash (Git Bash) with MSYS2 on PATH: /c/msys64/ucrt64
  for lic in /ucrt64 /c/msys64/ucrt64; do
    for d in winpthreads libwinpthread; do
      [ -f "$lic/share/licenses/$d/COPYING" ] && cp "$lic/share/licenses/$d/COPYING" "$stage/licenses/winpthreads.txt" && break 2
    done
  done
  [ -f "$stage/licenses/winpthreads.txt" ] || { echo "winpthreads licence not found" >&2; exit 1; }
  # built into the program: libjpeg-turbo and webview (their licences ask for the text to come along)
  for lic in /ucrt64 /c/msys64/ucrt64; do
    [ -f "$lic/share/licenses/libjpeg-turbo/LICENSE.md" ] || continue
    cp "$lic/share/licenses/libjpeg-turbo/LICENSE.md" "$stage/licenses/libjpeg-turbo.txt"
    cp "$lic/share/licenses/libjpeg-turbo/README.ijg" "$stage/licenses/libjpeg-turbo-ijg.txt"
    [ -f "$lic/share/licenses/webview/LICENSE" ] && cp "$lic/share/licenses/webview/LICENSE" "$stage/licenses/webview.txt"
    break
  done
  [ -f "$stage/licenses/libjpeg-turbo.txt" ] || { echo "libjpeg-turbo licence not found" >&2; exit 1; }
  extra=()
  if [ -f "$WDI" ]; then
    mkdir -p "$stage/driver"
    cp "$WDI" "$ROOT/installer/setup-adapters.cmd" "$ROOT/installer/find-adapters.ps1" "$stage/driver/"
    cp "$ROOT/build/libwdi-src/COPYING-LGPL" "$stage/licenses/LGPL-3.0-libwdi.txt"
    cp "$ROOT/build/libwdi-src/COPYING" "$stage/licenses/GPL-3.0.txt"  # (LGPL-3.0 adds to GPL-3.0)
    extra+=(-DDRIVER)
  fi
  out="$ROOT/dist/$exe-Setup-$VERSION.exe"
  makensis -V2 -DPRODUCT="$product" -DEXE="$exe.exe" -DKEY="$exe" -DVERSION="$VERSION" \
    -DSTAGE="$(cygpath -w "$stage")" -DOUTFILE="$(cygpath -w "$out")" "${extra[@]}" "$(cygpath -w "$ROOT/installer/app.nsi")"
  echo "built $out ($(du -h "$out" | cut -f1))"
done
