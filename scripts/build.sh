#!/usr/bin/env bash
# Build everything (MSYS2 UCRT64 shell, after scripts/setup-msys2.sh): build/win/PlayLeague.exe, PlayLeague_sim.exe,
# gen_testsignal.exe and kepyur's tools (build/win/kepyur/kp_replay, kp_live, kp_sim).
set -euo pipefail
cd "$(dirname "$0")/.."
git submodule update --init third_party/kepyur
git -C third_party/kepyur submodule update --init third_party/wifi-sdr
git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer
export KEPYUR_MIPS_PREFIX=/opt/mipsel/bin/mipsel-linux-gnu-
cmake -S . -B build/win -G Ninja
ninja -C build/win
# test transmitters for the simulated version: four pilots on Raceband R1 R3 R5 R7 (0.5 s loops, ~80 MB each)
mkdir -p rec
for ch in R1:5658 R3:5732 R5:5806 R7:5880; do
  name=${ch%%:*}; mhz=${ch##*:}
  [ -f "rec/sim_$name.cs16" ] || build/win/gen_testsignal.exe "rec/sim_$name" --mhz "$mhz" --label "$name" --frames 15
done
[ -f rec/ntsc_r4.cs16 ] || build/win/gen_testsignal.exe rec/ntsc_r4
