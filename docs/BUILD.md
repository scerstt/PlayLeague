# Build Play League from source on Windows

[← Back to the front page](../README.md)

macOS and Linux: the scripts in the [Mac](INSTALL-MAC.md) and [Linux](INSTALL-LINUX.md) guides build from source for you.

In an [MSYS2](https://www.msys2.org) **UCRT64** shell:

```bash
git clone https://github.com/scerstt/PlayLeague.git && cd PlayLeague
bash scripts/get-kepyur.sh        # kepyur, plus our changes to it (patches/README.md)
scripts/setup-msys2.sh            # GCC, CMake, Ninja, libusb, webview, SQLite, NSIS and a MIPS assembler (once)
scripts/build-libusb.sh           # libusb with WinUSB RAW_IO, needed for 40 MS/s (once; optional at 20 MS/s)
export KEPYUR_MIPS_PREFIX=/opt/mipsel/bin/mipsel-linux-gnu-
cmake -S . -B build/win -G Ninja
cmake --build build/win
```

That gives `build/win/PlayLeague.exe`, `build/win/PlayLeagueCam.dll` (the virtual cameras) and
`build/win/PlayLeague_sim.exe`. Each release also has `playleague-source-<version>.tar.gz`: the same source with the
submodules and patches already in place, so it builds without git or `git apply` (this is also what the macOS
and Linux guides use).

- **Without hardware:** `PlayLeague_sim.exe` runs the whole app with simulated adapters and transmitters. Make test
  transmitters first, e.g. `mkdir rec && build/win/gen_testsignal.exe rec/sim_R1 --mhz 5658 --label R1` (and
  `rec/sim_R3 --mhz 5732 --label R3` …); the simulator uses every `rec/sim_*.cs16` (with its `.json`).
- **The installer:** `scripts/build-libwdi.sh` (the driver step, optional), then `scripts/package.sh` →
  `dist/PlayLeague-Setup-<version>.exe`. `scripts/make-source.sh` → `dist/playleague-source-<version>.tar.gz`.
- **The adapter's on-chip programs** (small MIPS programs that run on the adapter's own CPU) are assembled from source on
  Windows; macOS and Linux use the same programs prebuilt, in `mac/prebuilt-fw`.
- **How it works inside:** [docs/TECHNICAL.md](TECHNICAL.md).
