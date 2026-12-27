# Play League on Linux

On a **Linux PC with a desktop**, Play League is an app like on Windows: its own window, **Play League** in the applications
menu, started when you want it. On a **Raspberry Pi** it runs **headless**: no window, a system service that starts
at every boot, and you use it from a web browser on any computer, tablet or phone on the network
(`http://<the-pi>:8090/`). One script, `linux/install.sh`, installs the packages it needs, builds Play League and
installs it to `/opt/play-league`. (A PC can run it as the headless service too: `bash linux/install.sh --service`.)

Reckon on 10 minutes on a PC (20–30 on a Raspberry Pi) the first time.

## What you need

- **64-bit Linux** with `apt`: **Debian 12** or newer, **Ubuntu 22.04** or newer (and Linux Mint, Pop!_OS …),
  or **Raspberry Pi OS 64-bit** (Bookworm or newer). Fedora (`dnf`) and Arch (`pacman`) are tried by the script
  but less tested. Older systems (Ubuntu 20.04, Debian 11) have a compiler and CMake that are too old.
- `sudo` rights (the script asks for your password for the system parts).
- About 2 GB of free disk space, and an internet connection for the packages.
- **RTL8812BU adapters** (TP-Link Archer T4U v3, Cudy AC1300, …) on **USB 3** ports (usually blue). At USB 2 the
  picture stays black.
- **Raspberry Pi:** a Pi 4 or Pi 5 is a good **lap timer** (timing only, no video: one adapter times up to 4 pilots).
  For video a **Pi 5** is recommended; a Pi 4 manages one adapter at best and needs good cooling. Use the blue USB 3 ports.

On Linux, Play League has everything for racing (timing, race control and voice, events, replays, OBS pages), the live
video, the band scan and feed nodes. FPV Trackside streams use `ffmpeg` and are little tested.
Low latency mode, webcams and USB capture cards are not available on Linux yet. A Linux
box makes a good **feed node**: its adapters' pictures go over the network to Play League on a Windows PC or Mac.

## 1. Open a terminal

Desktop: open **Terminal** from the applications menu (often **Ctrl+Alt+T**). A Raspberry Pi without a screen:
connect with SSH from another computer, e.g. `ssh you@raspberrypi.local`.

Type or paste each command and press **Enter**. Run them as **your normal user**, not as root and not with
`sudo` in front (the script uses `sudo` itself when needed).

## 2. Get the source

**Recommended: the release's source archive.** It already contains everything (kepyur, its submodules and the
patches applied), so no git is needed. The second line looks up the newest version on the
[Releases](https://github.com/scerstt/PlayLeague/releases) page:

```bash
cd ~
V=$(wget -qO- https://api.github.com/repos/scerstt/PlayLeague/releases/latest | sed -n 's/.*"tag_name": *"v\([^"]*\)".*/\1/p'); echo "Play League $V"
wget https://github.com/scerstt/PlayLeague/releases/download/v$V/playleague-source-$V.tar.gz
tar xzf playleague-source-$V.tar.gz
cd playleague-source-$V
```

(No `wget`? `sudo apt install wget`. If the second line prints no version, type it yourself, for example `V=0.9.3.84`. Or
download the file in a browser and unpack it from your Downloads folder.)

**Or with git** (for developers):

```bash
sudo apt install git
cd ~
git clone --recursive https://github.com/scerstt/PlayLeague.git
cd PlayLeague
(cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch)
(cd third_party/kepyur/third_party/wifi-sdr && git fetch -q origin 9433c1fcd2052e2ec57e22eac63f133aed3b8262 && git checkout -q FETCH_HEAD && git apply ../../../../patches/wifi-sdr-000*.patch)
(cd third_party/kepyur/third_party/wifi-sdr/external/devourer && git apply ../../../../../../patches/devourer-000*.patch)
(cd third_party/kepyur/third_party/libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch)
```

## 3. Install

In that folder:

```bash
bash linux/install.sh
```

It shows 7 steps, and everything also goes into `install.log` in that folder:

1. **packages:** compiler, CMake, Ninja, pkg-config, libusb, libjpeg-turbo, SQLite, xxd, ffmpeg (recording), espeak-ng (the race
   voice), and on a PC WebKitGTK, for the window;
2. **the adapters:** a udev rule so Play League can use them without root, and Linux's own RTL8812BU Wi-Fi drivers
   (`rtw88_8822bu`, `88x2bu`) blocked so they don't take the adapters (other Wi-Fi cards are not affected);
3. **build;**
4. **install** to `/opt/play-league`;
5. **a Raspberry Pi:** its own Wi-Fi for when you are out flying (see [Out at the field](#out-at-the-field-raspberry-pi));
6. **a PC:** **Play League** in the applications menu (a service from an earlier install is switched off); **a Raspberry
   Pi:** the `play-league` service, started now and at every boot, running as you;
7. the addresses to open.

Options: `--build-only` builds it without installing or changing anything; `--service` runs it as the headless service on a PC too; `--no-service` installs a Pi without the service
(start it yourself with `/opt/play-league/play-league`, stop it with Ctrl+C); `--sim` also builds the simulator (see [Trying it without adapters](#trying-it-without-adapters)).

## 4. Open it

- A PC: **Play League** in the applications menu (or `/opt/play-league/play-league` in a terminal). Closing the window quits it.
- In a browser on the same computer: **http://localhost:8090/**
- From another computer, tablet or phone on the same network: **http://&lt;address&gt;:8090/**, using one of the
  addresses the script printed (e.g. `http://192.168.1.50:8090/`), or `http://<hostname>.local:8090/` where
  `.local` names work.

Then plug the adapters into USB 3 ports (if one was already plugged in during the install, unplug it and plug it
back in once). The first time, a short guided setup helps you get a picture (**Settings → Guided setup** opens it again).
Then open **Pilots**, add your pilots and put them in the slots.

> Headless (a Pi, or the service) the web page is always open to the network: there is no window to use instead.
> Anyone on your network can open it, so use it on a network you trust. In the app window, other devices reach it
> only with Settings > Network on, as on Windows.

Pilots, events, results and settings are kept in `~/.local/share/play-league`, with its log in `log.txt` there.
Recordings go to `~/Videos/play-league`.

## Day to day

The app (a PC): start it from the menu, close the window to quit. The service (a Pi, or `--service`):

```bash
systemctl status play-league            # running?
journalctl -u play-league -f            # its log, live (Ctrl+C to stop watching)
sudo systemctl restart play-league      # restart
sudo systemctl stop play-league         # stop until the next boot
sudo systemctl disable --now play-league   # stop and don't start at boot any more (enable --now: back on)
```

The **Log** page in the web UI shows the same log.

## Out at the field (Raspberry Pi)

A Pi starts in **portable mode**: it only times laps, with no video, and you run the races from your phone. (Turn it off
in **Settings → Portable**, or on the phone under **More**.)

1. At home the Pi joins your Wi-Fi as usual. Where none of its known networks is in range, it makes its own about 30
   seconds after it starts. The installer prints the network's name and password, and **Settings → Portable** shows them
   with a QR code. **Save them before you go.**
2. Join that network on your phone and open **http://10.42.0.1**. If the phone says the network has no internet, choose to
   stay connected.
3. The page has big buttons for the race, the pilots and the gate, and the phone itself speaks the race voice.

- **One adapter for up to 4 pilots:** turn on **Everyone on one adapter** under **More**. The pilots then fly on F1, F2,
  F3 and F4 (5740, 5760, 5780 and 5800 MHz).
- **Keep the adapter away from the Pi.** A busy USB 3 port drowns out a Pi 4's own Wi-Fi, and phones then hardly see the
  network. Use a short USB 3 extension cable that leads away from the board.
- Your own name and password: `FIELD_SSID=MyTrack FIELD_PASS=secret123 bash linux/install.sh`
- The hotspot needs the Pi's Wi-Fi country to be set: `sudo raspi-config nonint do_wifi_country GB` (your country's code),
  then restart.
- By hand: `sudo /opt/play-league/field-wifi.sh hotspot` (or `home`, `status`, `log`).
- Pi 4, 3B+ and 400: the installer changes the Wi-Fi chip to Raspberry Pi's *minimal* firmware, because the standard one
  ignores phones that try to join. Back to the standard one:
  `sudo update-alternatives --auto cyfmac43455-sdio.bin`, then restart.

## Updating

Get the new source archive (step 2) and run `bash linux/install.sh` in the new folder. It stops the service,
installs the new version and starts it again. Your settings stay. The old source folder can be deleted.

## Uninstalling

```bash
bash /opt/play-league/uninstall.sh
```

It removes the service, the Pi's own Wi-Fi, `/opt/play-league`, the udev rule and the driver block (unplug and replug an adapter, or
restart, and it works as a Wi-Fi card again). Your pilots, results and settings stay in `~/.local/share/play-league`; delete that folder
too for a clean slate. The packages from step 1 stay installed (they are common development packages).

## Trying it without adapters

```bash
bash linux/install.sh --sim
mkdir -p rec
build/linux/gen_testsignal rec/sim_R1 --mhz 5658 --label R1
build/linux/gen_testsignal rec/sim_R3 --mhz 5732 --label R3
sudo systemctl stop play-league         # the simulator uses the same port, 8090
build/linux/play-league-sim
```

Run it from the source folder (it finds the test transmitters in `rec/`), open http://localhost:8090/ and put
pilots on R1 and R3. Ctrl+C stops it; `sudo systemctl start play-league` brings the real one back.

## Troubleshooting

First look at the log: `journalctl -u play-league -n 100` (or the **Log** page). For install problems, the end of
`install.log` names the step that failed. When asking for help, attach `install.log` and the output of
`journalctl -u play-league -n 200`, and say which computer and Linux version you have (`cat /etc/os-release`).

### `INSTALL FAILED: apt-get update` / `apt-get install`
Check the internet connection and that `sudo apt update` works on its own; fix what it complains about (a broken
third-party repository in `/etc/apt/sources.list.d/` is the usual cause), then run the script again.
"Unable to locate package xxd": on older Ubuntu/Debian it is in `vim-common` (`sudo apt install vim-common`).

### `INSTALL FAILED: cmake` (`CMake 3.22 or higher is required`) or `compile` with C++20 errors
The system is too old (Ubuntu 20.04, Debian 11). Use Ubuntu 22.04+, Debian 12+ or Raspberry Pi OS Bookworm.

### `INSTALL FAILED: compile` on a Raspberry Pi, or it freezes while building
Usually out of memory. The script already builds with fewer jobs on a small Pi. Close other programs, make sure
the Pi isn't overheating (`vcgencmd measure_temp`), and run the script again: it continues where it stopped.
On a 1–2 GB Pi, more swap helps: `sudo dphys-swapfile swapoff`, set `CONF_SWAPSIZE=2048` in
`/etc/dphys-swapfile`, then `sudo dphys-swapfile setup && sudo dphys-swapfile swapon`.

### `BUILD FAILED`/`INSTALL FAILED: third_party/kepyur is missing`
You downloaded GitHub's green **Code → Download ZIP** (or the automatic "Source code" archives). Those leave out
kepyur. Use **`playleague-source-<version>.tar.gz`** from the release, or `git clone --recursive` (step 2).

### `INSTALL FAILED: the service stopped`
`journalctl -u play-league -n 50` says why. Common ones:
- *address already in use* / port 8090: something else uses it (Play RX, another Play League, or the simulator):
  `sudo ss -ltnp | grep 8090` shows what.
- Start it by hand to see everything: `sudo systemctl stop play-league; /opt/play-league/play-league` (Ctrl+C to stop).

### No adapter listed
1. Is it on the USB bus?
   ```bash
   lsusb | grep -iE "0bda:b812|2357:(0115|0116|012d|0138)"
   ```
   Nothing: cable, hub or port, or it is not an RTL8812BU (an RTL8812AU shows `0bda:8812` and doesn't work).
2. Has a Wi-Fi driver taken it?
   ```bash
   lsmod | grep -iE "8822bu|88x2bu"
   ```
   If that lists a driver: `sudo modprobe -r rtw88_8822bu 88x2bu`, unplug and replug the adapter. The blacklist
   file from the install (`/etc/modprobe.d/play-league-blacklist.conf`) keeps it off after a restart. A driver
   installed with DKMS under another name: `lsusb -t` shows `Driver=` for the adapter; add a
   `blacklist <that name>` line to the file.
3. Permission ("LIBUSB_ERROR_ACCESS" in the log): the udev rule only applies to adapters plugged in after it was
   installed: unplug and replug, or restart. Check it is there: `cat /etc/udev/rules.d/60-play-league-rtl8812bu.rules`.

### Black picture, or "no packet within timeout" in the log
The adapter is at **USB 2**. Check:
```bash
lsusb -t
```
The adapter's line must end in **5000M** (USB 3), not **480M**. Use a blue USB 3 port (on a Raspberry Pi the two
blue ones in the middle), avoid unpowered hubs and long extension cables, unplug and replug. Two adapters on one
USB 3 controller is about the limit.

### The picture breaks up, or the Pi gets slow
The CPU can't keep up: on a Pi 4 use one adapter, turn off Diversity and Sparkle repair in Settings, and make sure
it isn't throttling (`vcgencmd get_throttled` should say `0x0`; add a fan/heatsink, use the official power
supply). A Pi 5 or a PC does much better. A slower PC: **Settings → Receivers → Spread decoding over more cores**.

### The picture breaks up after about 30 seconds (a small Intel PC)
Many small PCs and laptops let the processor boost for the first half minute or so, then hold it to a low
long-term power limit: an Intel N100 mini PC drops from 15 W to 9 W, and its cores from ~3 GHz to ~1.4 GHz. Check
while Play League shows a picture:
```bash
grep MHz /proc/cpuinfo                                                     # the cores' speed now
cat /sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw            # long-term limit (µW): 9000000 = 9 W
cat /sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw            # short-term limit
```
If the long-term limit is well below the short-term one and the cores sit far below their top speed, consider
raising it, if the PC's cooling can take it (it runs warmer; watch `sensors` or the temperatures in your desktop's
system monitor). Until the next restart, to the short-term limit:
```bash
cat /sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw | sudo tee /sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw
```
For good: in the PC's **BIOS / UEFI setup** (*PL1*, *Power Limit 1* or *Long Duration Power Limit*). Some firmware
locks the limit: then the cores stay slow after the command, and only the BIOS can change it. Play League doesn't
change this itself.

### Other computers can't open the page
- Use the address from `hostname -I` (`http://<that address>:8090/`); `.local` names don't work on every network.
- A firewall: Ubuntu `sudo ufw allow 8090/tcp`; Fedora `sudo firewall-cmd --permanent --add-port=8090/tcp && sudo firewall-cmd --reload`.

### I want the adapter back as a Wi-Fi card
Uninstall (above), or delete `/etc/modprobe.d/play-league-blacklist.conf`, then replug the adapter or restart.

### Start again from scratch
This deletes your pilots, events and results: **Settings → Backup** makes a copy first.
```bash
bash /opt/play-league/uninstall.sh
rm -rf ~/.local/share/play-league
rm -rf build/linux
bash linux/install.sh
```
