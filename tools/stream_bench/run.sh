#!/bin/bash
# The 8812BU stream's bank loop (wifi-sdr src/stream88xx.cpp with our patches) fed by a fake chip: late banks, lost
# trailers, short and overwritten banks, the chip's skips, refused and timed-out gain transfers. Each case checks how
# many banks reach the caller and whether the run ends. No adapter needed. By Uncle-Wade (github.com/Uncle-Wade/PlayRX,
# GPL-2.0). From the project folder, in MSYS2: bash tools/stream_bench/run.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(cd "${1:-$HERE/../../third_party/kepyur/third_party/wifi-sdr}" && pwd)
USB=${LIBUSB:-/c/msys64/opt/arx-libusb}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
cp "$HERE"/*.h "$HERE"/*.cpp "$T/"
cp "$W"/src/stream88xx.{cpp,h} "$T/"
mkdir "$T/i" && cp "$W"/src/{c2h88xx,cpu88xx,la88xx,rtlreg}.h "$T/i/"
cd "$T"
export TMP=$(cygpath -m "$T") TEMP=$(cygpath -m "$T")
g++ -std=c++20 -O1 -I. -Ii -isystem "$USB/include/libusb-1.0" *.cpp "$USB/lib/libusb-1.0.dll.a" -o stream_bench.exe
cp "$USB/bin/libusb-1.0.dll" .
./stream_bench.exe 2>/dev/null
