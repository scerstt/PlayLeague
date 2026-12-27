# Play League

**Run FPV races from a PC, a Mac or a Raspberry Pi**, with cheap **RTL8812BU USB Wi-Fi adapters** as video receivers and lap
timers in one. Play League receives each pilot's analog or HDZero video, times the laps from the same signal, runs the race
with a voice and start tones, and puts it all on screen for OBS. No separate timer is needed (a RotorHazard timer works too).

**[Download for Windows](../../releases/latest)** · [Mac guide](docs/INSTALL-MAC.md) ·
[Linux and Raspberry Pi guide](docs/INSTALL-LINUX.md) · [Discord](https://discord.gg/CyraVUs38j) (help, news, ideas)

> **Status: experimental.** It works on the hardware it was developed with (TP-Link Archer T4U v3 and Cudy AC1300 adapters
> on USB 3); other PCs and adapters may behave differently. Do a few practice races before you rely on it for an event.
> Not affiliated with Realtek, TP-Link, Cudy, Apple, HDZero, OBS, FPV Trackside, RotorHazard or MultiGP.

Only want the video? [Play RX](https://github.com/scerstt/PlayRX) is the same receiver without the racing.

## At a glance

- Up to **8 pilots**, each with their own adapter for video and timing
- **Timing only:** no video, and one adapter times several pilots at once (up to 4 on F1 to F4)
- **Race control:** video check, gate check, start tone, lap callouts and results, from the PC or a phone
- **Events:** qualifying, brackets, round robin, 1v1 duels and league tables, with channels planned for you
- **Quick races** and games: Elimination, King of the hill, Team relay, Gauntlet and more
- **Replay:** every pilot's footage in step with the race clock, to check a pass
- **OBS overlays** for the whole race day, and an editor to design your own
- **Raspberry Pi:** a lap timer for the field, with its own Wi-Fi and a phone page

[Install](#install) · [Your first race](#your-first-race) · [Features](#features) · [Hardware](#hardware) ·
[Troubleshooting](#troubleshooting) · [Build from source](#build-from-source-windows)

## Install

| System | How | Guide |
|---|---|---|
| **Windows** 10 / 11 (64-bit) | Installer from [Releases](../../releases/latest) | [below](#windows) |
| **macOS** 13 or newer, Apple silicon (M1 or newer) | One build script (installs everything it needs with Homebrew) | **[docs/INSTALL-MAC.md](docs/INSTALL-MAC.md)** |
| **Linux** (Debian 12+, Ubuntu 22.04+, Raspberry Pi OS 64-bit) | One install script. An app with its own window on a desktop PC; a service you open in a browser on a Raspberry Pi | **[docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md)** |

What works where:

| | Windows | macOS | Linux |
|---|---|---|---|
| Lap timing, race control, events, OBS pages | ✓ | ✓ | ✓ |
| Race voice and tones | ✓ | ✓ | ✓ (`espeak-ng`) |
| Live video, HDZero, feed node | ✓ | ✓ | ✓ |
| Recording and Replay | ✓ | ✓ (little tested) | ✓ (little tested) |
| FPV Trackside (RTMP) | ✓ | ✓ (little tested) | ✓ (little tested) |
| Low latency mode | ✓ | – | – |
| Pilots as webcams for other programs | ✓ | – | – |
| USB video receivers / capture cards | ✓ | – | – |
| Its own Wi-Fi at the field | – | – | Raspberry Pi |

## Your first race

1. **Pilots:** add your pilots, then put them in the slots, each on the channel their quad uses.
2. **Timing:** put the adapters near the start gate and use a **fixed gain**. Fly each quad through the gate a few times and
   check that every pass is one clear peak. **Auto-tune** sets the levels for you.
3. **Race → Quick race:** pick the format, such as first to 3 laps, and press **Start race**.
4. The voice takes everyone through the video check, the gate check and the start. **Skip** goes straight on.
5. When everyone has finished, check the laps and press **Confirm result**.

No adapters yet? Take a look with simulated ones: see [Build from source](#build-from-source-windows).

## Features

### Lap timing

- A lap is the moment the quad's signal peaks as it passes the gate. The **Timing** page shows the live signal with the enter
  and exit levels to drag, a spectrum and an auto-tune.
- **Timing only** (Settings → Receivers) turns the video off. One adapter then times 2 or 3 pilots on neighbouring channels,
  or up to 4 with **Everyone on one adapter**, on F1, F2, F3 and F4. Four on one adapter is new: try it before race day.
- Missed or extra passes can be fixed during the race and in review: strike a pass, add a lap, DNF, DQ or a penalty. The
  near misses at the gate are kept, so a missed lap is one click.
- **RotorHazard:** Play League can take the laps from a RotorHazard timer on your network instead, and sets its nodes to the
  pilots' channels.

### Races and events

- **Race formats:** first to N laps, fastest 3 laps in a row, most laps in a time, and practice.
- **More ways to race:** Unlimited, Elimination, King of the hill, Target time, Consistency, Team relay, Team pursuit, Streak,
  Mirror, Gauntlet, Pit stop and Beat the clock.
- **Events:** qualifying then a bracket (MultiGP-style double elimination, or single), round robin with points, or 1v1 duels.
  Heats and channels are planned for you.
- **Leagues:** a season of events with a points table you can edit.
- Pilot profiles, CSV import and export, printed reports, and a **Backup** of everything in one file.

### Video

- **Live:** every pilot's picture at once, analog or HDZero, 4:3 or 16:9, with both antennas of each adapter combined
  (**Diversity**, **Fusion** or **fpvDROID**).
- **Recording and Replay:** every pilot as an MP4. **Replay** plays them in step with the race clock, in slow motion too, and
  can go on air in OBS.
- **Feed node:** a second computer can receive some of the pilots and send their pictures over the network.
- **Low latency mode** (Windows): one pilot in a window of its own, each line drawn the moment it arrives.

### On screen

- **OBS:** the OBS page has an address for every pilot and overlay, with copy buttons and previews. **Race day** is one source for
  the whole day: up next, countdown, live positions, then the result. There are also a video grid of all pilots, a bracket
  and a leaderboard.
- **Layout editor:** design your own overlays, with your fonts and sponsors.
- Play League can switch your **OBS scenes** by itself as the race goes on.
- **FPV Trackside:** each pilot as an RTMP stream. **Webcams** (Windows): each pilot as a camera for other programs.
- Phones, tablets and other computers can open the same pages with **Settings → Network** on. Anyone on that network can
  then use them, so do this on a network you trust.

### Finding your way

- **Guided setup** checks the adapter and helps you get a first picture. **Settings → Guided setup** opens it again.
- **Analyser** listens for what else is on the air and says which channels are clear.
- **What's new** lists what changed in each version, and **Log** shows what the receivers are doing.

## Hardware

- **Adapters:** RTL8812BU dongles. Known to work: **TP-Link Archer T4U v3** (USB id `2357:0115`), **Cudy AC1300**
  ([Amazon UK](https://www.amazon.co.uk/dp/B084DNWSXK), not an affiliate link), and others with Realtek's own id (`0bda:b812`). **TP-Link Archer T3U Plus** (`2357:0138`) is reported working by a
  user; the T3U (`2357:012d`) and the T5U Plus (`2357:0116`) have the same chip and are set up too, but nobody has reported on them yet. The
  RTL8812AU (T4U v1/v2, many AC1200 sticks), Wi-Fi 6/7 dongles and combo Wi-Fi/Bluetooth dongles do **not** work.
- **USB 3**, one port per adapter. At USB 2 an adapter cannot stream fast enough for video. Each needs up to about
  160 MB/s, so plan on at most about two adapters per USB 3 controller. On a Mac or with a hub, use a good
  USB 3 hub: a marginal one drops the adapter back to USB 2 (a black picture).
- **Antennas:** fit a 5.8 GHz antenna to both connectors of each adapter, as Diversity, Fusion and fpvDROID use both.

## Troubleshooting

Find what you see, then do the steps in order. Stop as soon as it works.

- [No adapter is listed](#no-adapter-is-listed)
- [USB 2 · too slow, or a black picture](#usb-2--too-slow-or-a-black-picture)
- [Wrong driver, or it stopped working after a Windows update](#adapter-stopped-working-after-a-windows-update)
- [No signal, but the quad is on](#no-signal-but-the-quad-is-on)
- [The picture stutters or breaks up](#the-picture-stutters-or-breaks-up)
- [Laps are missed, or counted twice](#laps-are-missed-or-counted-twice)
- [Windows or an antivirus program warns about the installer](#windows-or-an-antivirus-program-warns-about-the-installer)

These are for Windows. The [Linux](docs/INSTALL-LINUX.md#troubleshooting) and [macOS](docs/INSTALL-MAC.md#troubleshooting)
guides have their own.

### No adapter is listed

1. Plug the adapter straight into a **USB 3** port (usually blue), not through a hub.
2. Close Play League.
3. Open the **Start** menu, type **Set up adapters** and open **Play League - Set up adapters**. Click **Yes** when Windows
   asks.
4. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
5. When it says **Done**, unplug the adapter, plug it back in and start Play League.
6. If the tool found **none**, try another USB port. Still none: the adapter probably has another chip. Only **RTL8812BU**
   works, see [Hardware](#hardware).

### USB 2 · too slow, or a black picture

1. Plug the adapter straight into a **USB 3** port (usually blue): no hub, no long cable.
2. Open **Adapters & scan**, press **Rescan USB** and look at the **Link** column.
3. Still **USB 2**? Try every other USB 3 port, one at a time, and rescan after each.
4. **USB 2** in every port? Windows may have changed the driver: do
   [these steps](#adapter-stopped-working-after-a-windows-update).

### No signal, but the quad is on

1. Check that the quad's video transmitter is on, with its antenna fitted, and not in pit mode.
2. Check that both antennas on the adapter are screwed on, and are for 5.8 GHz.
3. Check that the pilot is on the same channel as the quad. Not sure? With a spare adapter, open **Adapters & scan** and
   press **Scan the bands** to find it.
4. On the **Slots** page, check the pilot's **System**: analog or HDZero.
5. Bring the quad within a few metres, but not closer than 2 m. A picture now means the signal was too weak.

### The picture stutters or breaks up

1. Bring the quad closer. If the picture is clean now, it was the signal, not the PC.
2. On a laptop, plug in the charger and set Windows **Power mode** to **Best performance**.
3. In **Settings → Receivers**, turn on **Spread decoding over more cores** and turn off **HD**.
4. With several adapters, spread them over more USB ports: at most two per USB controller.
5. Still not good: see [Slower PCs](#slower-pcs-intel-n100-celeron-older-laptops).

### Laps are missed, or counted twice

1. On the **Timing** page, give the slot a **fixed gain**. With automatic gain the peaks are flattened.
2. Fly through the gate and look at the graph. Each pass should rise well above the **enter** line and drop below **exit** in
   between. Run **Auto-tune**, or drag the lines.
3. Peaks cut off flat at the top: lower the gain, or move the adapter further from the gate.
4. Laps counted away from the gate: raise **enter**, or move the adapter so the track passes near it only once.
5. Another pilot's pass counted: put those two pilots on channels further apart.

### Windows or an antivirus program warns about the installer

1. Check that you downloaded it from this page's [Releases](../../releases). If not, delete it and download it there.
2. The installer isn't code-signed, so a warning is possible. In the blue **Windows protected your PC** window, click
   **More info → Run anyway**.
3. Don't want to run it? You can [build it yourself](#build-from-source-windows).

Still stuck? Ask on the [Discord](https://discord.gg/CyraVUs38j) or open an [issue](../../issues), with the text of the
**Log** page and your Play League version.

## Slower PCs (Intel N100, Celeron, older laptops)

Each feed's video is decoded live, and that takes a good share of a processor core. If the picture stutters, breaks
up or the log shows `decode` near 100%:

- **Settings → Receivers → Spread decoding over more cores:** each feed's work shared across more of the
  processor's cores instead of one doing most of it. The same picture.
- A laptop: keep it on its **charger**, and set Windows **Power mode** to **Best performance**.
- Turn off **HD**, then change **Fusion** to **fpvDROID** (the lightest for analog) or **Diversity**, if it still struggles (each takes processor time). HDZero feeds take the most: about
  a core each.
- **The processor's power limit.** Many small PCs and laptops let the processor boost for the first half minute
  or so, then hold it to a low long-term power limit: an Intel N100 mini PC, for example, drops from 15 W to 9 W
  and its cores to well under half speed. If the picture is fine at first and **breaks up after about 30 seconds**,
  this is the likely cause. Consider raising the long-term limit in the PC's **BIOS / UEFI setup** (look for
  *PL1*, *Power Limit 1* or *Long Duration Power Limit*), for example to the short-term limit (*PL2*). Only if the
  PC's cooling can take it: it runs warmer. Play League doesn't change this itself. On Linux it can also be raised
  until the next restart without the BIOS: see [docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md#the-picture-breaks-up-after-about-30-seconds-a-small-intel-pc).

## Windows

Windows 10 or 11, 64-bit, with the Microsoft Edge WebView2 Runtime (part of Windows 11 and most Windows 10 PCs).

1. Download `PlayLeague-Setup-<version>.exe` from [Releases](../../releases/latest).
2. Run it. The installer isn't code-signed, so Windows SmartScreen may say *Windows protected your PC*: click
   **More info → Run anyway**.
3. Plug the adapters in **before** installing and leave **Set up the USB adapters now** ticked. Play League drives
   the adapters itself through libusb, so they need Windows' generic **WinUSB** driver instead of their Wi-Fi
   driver. The installer lists every RTL8812BU plugged in and asks before it changes them; it warns when one looks
   like the PC's own Wi-Fi (then choose No). A new adapter later: Start menu → **Play League - Set up adapters**. An
   adapter set to WinUSB no longer works as a Wi-Fi card until its Wi-Fi driver is reinstalled. Don't use Zadig for
   this: with every device listed, one wrong pick replaces the driver of the PC's own Wi-Fi, Bluetooth or keyboard. If an adapter stops working after a Windows update, see
   [below](#adapter-stopped-working-after-a-windows-update).
4. Start Play League. The first time, a short guided setup checks the adapter and helps you get a picture (Settings →
   **Guided setup** opens it again). Then add your **Pilots** and put them in the slots: the pictures appear on **Live**.

**Updating:** run the new installer over the old version. Your pilots, results and settings stay.

Pilots, events, results and settings are kept in `%APPDATA%\Play League`. Uninstalling leaves them.

## Adapter stopped working after a Windows update

Windows Update sometimes puts a normal Wi-Fi driver on a receiver adapter. The adapter then shows **Wrong driver** or
**USB 2 · too slow** and gives no picture. These steps remove that driver and put the receiver driver back. They take
about 5 minutes.

**Easier in the app:** open **Adapters & scan** → **Adapter not working?** → **Wrong driver**. It has the same steps, with
a box for your driver file that fills in the commands for you.

### Step 1: Open Terminal as administrator

1. Right-click the **Start** button.
2. Click **Terminal (Admin)**. On Windows 10 it is called **Windows PowerShell (Admin)**.
3. Click **Yes** when Windows asks. Keep this window open: every command below goes into it.

### Step 2: Check which driver the adapter has

1. Plug in all your receiver adapters.
2. Copy this, paste it into Terminal and press **Enter**:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -match 'VID_0BDA&PID_B812|VID_2357&PID_(0115|0116|012D|0138)' | Format-List DeviceName, DriverProviderName, DriverVersion, InfName
   ```

3. Look at **DriverProviderName** for each adapter:

   | You see | What to do |
   |---|---|
   | `libwdi` | This adapter has the right driver. If they all say libwdi, the driver is not the problem: stop here and try another USB 3 port |
   | Anything else, usually `Realtek` | This adapter has the wrong driver. Find its **InfName**, for example `oem106.inf`, and go to step 3 |
   | Nothing at all | Windows does not see an RTL8812BU adapter. Plug it into another USB port and run the command again |

### Step 3: Write down the driver file

Write down the **InfName** of the adapter with the wrong driver. The number is different on every PC, so don't use one
from a video or from someone else. In steps 4 and 5, put yours in place of `oemNN.inf`.

- **Never** use the InfName of an adapter that says `libwdi`: that is the receiver driver.
- If the InfName does not start with `oem`, it is Windows' own copy and can't be removed: go to step 6.

### Step 4: Check that nothing else uses it

**Don't skip this on a laptop.** A few laptops have Wi-Fi inside that uses the same driver.

1. **Unplug every receiver adapter.** Leave everything else plugged in.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object InfName -eq 'oemNN.inf' | Format-List DeviceName, DeviceID
   ```

   | You see | What to do |
   |---|---|
   | Nothing at all | Only your receivers use this driver. **Plug them back in** and go to step 5 |
   | Any device | **Stop. Don't do step 5.** That device needs this driver: it is this PC's own Wi-Fi or another Wi-Fi adapter. Plug the receivers back in and go to step 6 |

### Step 5: Remove the wrong driver

1. Close Play League.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   pnputil /delete-driver oemNN.inf /uninstall /force
   ```

   | You see | What to do |
   |---|---|
   | Driver package deleted | Go to step 6 |
   | Access is denied | Terminal was not opened as administrator. Do step 1 again, then this step |
   | The file can't be found | The number is wrong or has changed. Do steps 2 and 3 again |

### Step 6: Put the receiver driver back

1. Check that Play League is closed and your receiver adapters are plugged in.
2. Open the **Start** menu, type **Set up adapters** and open **Play League - Set up adapters**. Click **Yes** when Windows
   asks.
3. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
4. When it says **Done**, unplug the adapters and plug them back in.

### Step 7: Check that it worked

1. Start Play League and open **Adapters & scan**.
2. Look at the **Link** column:

   | You see | What to do |
   |---|---|
   | USB 3 | Fixed |
   | Wrong driver | Windows had a second copy of the Wi-Fi driver. Do the steps again from step 2: the InfName will be a different one |
   | USB 2 · too slow | The driver is right now, but the port is too slow. Plug the adapter straight into another USB 3 port |

### If it keeps coming back

Windows Update may install the driver again. On **Windows Pro** you can stop that. It also stops all other driver updates
from Windows Update, so it is your choice. Windows Home has no such setting: do the steps again if it happens.

1. Open the **Start** menu, type **gpedit.msc** and press **Enter**.
2. Open **Computer Configuration → Administrative Templates → Windows Components → Windows Update → Manage updates offered
   from Windows Update**.
3. Open **Do not include drivers with Windows Updates**, choose **Enabled** and click **OK**.

### If this PC's own Wi-Fi stopped working

Nothing is broken: it only needs its driver back.

1. Get online another way: a network cable, or a phone on a USB cable with **USB tethering** on.
2. Unplug the receiver adapters.
3. Right-click the **Start** button and open **Device Manager**.
4. Look under **Universal Serial Bus devices**. If the Wi-Fi card is there, right-click it, choose **Uninstall device**,
   tick the box that also removes its driver, and click **Uninstall**.
5. Click **Action → Scan for hardware changes**. Windows often finds the Wi-Fi driver by itself.
6. Still no Wi-Fi? Open **Settings → Windows Update → Advanced options → Optional updates → Driver updates**, or get the
   Wi-Fi driver from the laptop maker's support page.

## Build from source (Windows)

macOS and Linux: the scripts in the guides above build from source for you.

In an [MSYS2](https://www.msys2.org) **UCRT64** shell:

```bash
git clone --recursive https://github.com/scerstt/PlayLeague.git && cd PlayLeague
scripts/setup-msys2.sh            # GCC, CMake, Ninja, libusb, webview, SQLite, NSIS and a MIPS assembler (once)
scripts/build-libusb.sh           # libusb with WinUSB RAW_IO, needed for 40 MS/s (once; optional at 20 MS/s)
# kepyur is used unchanged upstream plus the patches in patches/ (see patches/README.md):
(cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch)
(cd third_party/kepyur/third_party/wifi-sdr && git fetch -q origin 9433c1fcd2052e2ec57e22eac63f133aed3b8262 && git checkout -q FETCH_HEAD && git apply ../../../../patches/wifi-sdr-000*.patch)
(cd third_party/kepyur/third_party/wifi-sdr/external/devourer && git apply ../../../../../../patches/devourer-000*.patch)
(cd third_party/kepyur/third_party/libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch)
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
- **How it works inside:** [docs/TECHNICAL.md](docs/TECHNICAL.md).

## Credits and licence

Play League is built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and the video decoding through
[wifi-sdr](https://github.com/gilankpam/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer). Its HDZero decoder and
much of its USB 3 recovery come from [fpvDROID](https://github.com/Auburn/fpvDROID) by Auburn.

Thank you to [gilankpam](https://github.com/gilankpam) (kepyur), [snokvist](https://github.com/snokvist) (most of wifi-sdr,
the adapter's raw signal), [OpenIPC](https://github.com/OpenIPC) (devourer), [Auburn](https://github.com/Auburn) (fpvDROID) and
[Uncle-Wade](https://github.com/Uncle-Wade), who brought fpvDROID's steady fields in a weak signal to Play RX.
The fast adapter start, the quicker reconnects and the fewer stream restarts come from Uncle-Wade's own fork, and the macOS build
fixes in 0.9.3.84 from [endymuhardin](https://github.com/endymuhardin).

Play League is free software under the **GNU General Public License, version 2** ([LICENSE](LICENSE)), as required by
wifi-sdr and devourer, which it is built on. It comes with no warranty. Built with:

| Component | Licence |
|---|---|
| [kepyur](https://github.com/gilankpam/kepyur) (decoder, radio) | GPL-2.0 |
| [wifi-sdr](https://github.com/gilankpam/wifi-sdr) (raw samples from the adapter) | GPL-2.0-only |
| [fpvDROID](https://github.com/Auburn/fpvDROID) (the analog decoder behind the fpvDROID choice, HDZero decoder, USB 3 recovery, antenna alignment, steady fields in a weak signal) | GPL-2.0 |
| [devourer](https://github.com/OpenIPC/devourer) (userspace Realtek USB driver) | GPL-2.0 |
| [libusb](https://libusb.info) | LGPL-2.1 |
| [libwdi](https://github.com/pbatard/libwdi) (driver setup in the Windows installer) | LGPL-3.0 |
| [webview](https://github.com/webview/webview) (the window: Microsoft Edge WebView2 on Windows, WKWebView on macOS) | MIT |
| [SQLite](https://sqlite.org) (pilots, events, results) | Public domain |
| [libjpeg-turbo](https://libjpeg-turbo.org) | IJG / BSD-style |
| winpthreads (MinGW-w64 runtime, Windows) | MIT-style |

devourer contains Realtek's firmware for the RTL8822B chip (as a C array), which ends up inside the Play League
program. That firmware is Realtek's, not covered by the GPL; it is distributed as devourer distributes it. See
[NOTICE.txt](NOTICE.txt).
