#!/usr/bin/env bash
# Copy the freshly built programs from build/win-make into build/win with the version in their names
# (PlayLeague-0.9.2.02.exe ...), so it is always clear which build is which. Older copies of each program in
# build/win (versioned or not) are removed; a copy that is still running is left and reported.
# Run after: cmake --build build/win-make --target PlayLeague PlayLeague_sim PlayRX PlayRX_sim PlayLeagueCam
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC="$ROOT/build/win-make"
DST="$ROOT/build/win"
VERSION=$(tr -d ' \r\n' < "$ROOT/VERSION")
node "$ROOT/scripts/check-changelog.js" || exit 1  # every version is in the app's What's new
node "$ROOT/scripts/check-fw.js" || exit 1  # the prebuilt on-chip programs (Mac, Linux, public Play RX) are current
mkdir -p "$DST"
for exe in PlayLeague PlayLeague_sim PlayRX PlayRX_sim; do
  [ -f "$SRC/$exe.exe" ] || { echo "missing $SRC/$exe.exe (build it first)" >&2; continue; }
  for old in "$DST/$exe.exe" "$DST/$exe"-[0-9]*.exe; do
    [ -e "$old" ] || continue
    [ "$old" = "$DST/$exe-$VERSION.exe" ] && continue
    rm -f "$old" 2>/dev/null || echo "kept $(basename "$old"): it is running (close it, then run this again)" >&2
  done
  cp "$SRC/$exe.exe" "$DST/$exe-$VERSION.exe" && echo "build/win/$exe-$VERSION.exe"
done
# the camera DLL and the runtime DLLs sit next to the programs
for dll in PlayLeagueCam.dll libusb-1.0.dll libwinpthread-1.dll libsqlite3-0.dll; do
  [ -f "$SRC/$dll" ] && { cp "$SRC/$dll" "$DST/" 2>/dev/null || echo "kept $dll: in use" >&2; }
done
