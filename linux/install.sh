#!/usr/bin/env bash
# Play League on Linux: build and install to /opt/play-league.
#   A PC with a desktop: an app like on Windows (its own window, in the applications menu as "Play League"), started
#   when you want it. A Raspberry Pi: headless, a service that starts at every boot; the UI is a web page.
# Full instructions and troubleshooting: docs/INSTALL-LINUX.md
#
# Run as your normal user (not with sudo; it asks for your password for the system parts):
#   bash linux/install.sh               install / update Play League (a Pi: and start it, then at every boot)
#   bash linux/install.sh --service     a PC too: run it as a service, started at every boot (headless)
#   bash linux/install.sh --no-service  a Pi too: no service; start it yourself with /opt/play-league/play-league
#   bash linux/install.sh --sim         also build the simulated version (no adapters needed: build/linux/play-league-sim)
#   bash linux/install.sh --build-only  only build it (build/linux/play-league): nothing is installed or changed
# The UI: the app window, or http://localhost:8090/ on this computer, or http://<this-computer>:8090/ from another one.
#
# A Raspberry Pi's field Wi-Fi: where none of its known Wi-Fi networks is in range (outside), it makes its own network
# "PlayLeague" for phones. Its name and password are printed at the end; to choose them:
#   FIELD_SSID=MyTrack FIELD_PASS=secret123 bash linux/install.sh
#
# Works on Debian 12+, Ubuntu 22.04+, Raspberry Pi OS (64-bit) and their relatives (apt); Fedora (dnf) and
# Arch / CachyOS / Manjaro (pacman) too.
set -uo pipefail
cd "$(dirname "$0")/.."
SRC=$(pwd)
VERSION=$(tr -d ' \r\n' < VERSION)
SIM=0
BUILD_ONLY=0
SERVICE=""   # empty: a Pi yes, a PC no
for a in "$@"; do
  case $a in
    --sim) SIM=1 ;;
    --service) SERVICE=1 ;;
    --no-service) SERVICE=0 ;;
    --build-only) BUILD_ONLY=1 ;;
    *) echo "unknown option: $a (use --sim, --service, --no-service and/or --build-only)"; exit 2 ;;
  esac
done
ME=$(id -un)
if [ "$ME" = root ]; then
  echo "Run this as your normal user (not with sudo): it asks for your password when it needs it."
  exit 1
fi
LOG="$SRC/install.log"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
fail() {
  say ""
  say "INSTALL FAILED: $*"
  say "The last lines of install.log:"
  tail -40 "$LOG"
  echo
  echo "See docs/INSTALL-LINUX.md > Troubleshooting. When asking for help, attach install.log."
  exit 1
}
DEST=/opt/play-league
[ -f third_party/kepyur/native/CMakeLists.txt ] || fail "third_party/kepyur is missing: use the playleague-source-<version>.tar.gz from Releases, or in a git checkout run: bash scripts/get-kepyur.sh (docs/INSTALL-LINUX.md)"

# a Raspberry Pi (headless service, its exact processor) or a PC (the app window)
MODEL=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null || echo "")
CPU=""
case "$MODEL" in
  *"Raspberry Pi 5"* | *"Compute Module 5"* | *"Raspberry Pi 500"*) CPU="cortex-a76" ;;
  *"Raspberry Pi 4"* | *"Compute Module 4"* | *"Raspberry Pi 400"*) CPU="cortex-a72" ;;
esac
PI=0
case "$MODEL" in *"Raspberry Pi"* | *"Compute Module"*) PI=1 ;; esac
[ -n "$SERVICE" ] || SERVICE=$PI
WINDOW=$((1 - PI))   # a PC: the app window (WebKitGTK)

say "== Play League $VERSION for Linux ($(uname -m))"
# Play RX as a service has the adapters and the same port (8090): say so before anything is changed
if [ "$BUILD_ONLY" = 0 ] && systemctl is-active --quiet play-rx 2>/dev/null; then
  fail "Play RX is running as a service here, and only one of the two can use the adapters. Stop it, then run this again:   sudo systemctl disable --now play-rx"
fi

if [ "$BUILD_ONLY" = 0 ]; then
say "== 1/7 packages (compiler, CMake, libusb, libjpeg-turbo, SQLite, ffmpeg for recording, espeak-ng for the voice$([ "$WINDOW" = 1 ] && echo ", WebKitGTK for the window"))"
if command -v apt-get >/dev/null 2>&1; then
  sudo apt-get update -qq >>"$LOG" 2>&1 || fail "apt-get update"
  sudo apt-get install -y -qq build-essential cmake ninja-build pkg-config libusb-1.0-0-dev libturbojpeg0-dev \
    libsqlite3-dev xxd ffmpeg espeak-ng alsa-utils ccache qrencode >>"$LOG" 2>&1 || fail "apt-get install"
  if [ "$PI" = 1 ]; then   # the field hotspot
    sudo apt-get install -y -qq nftables dnsmasq-base iw hostapd rfkill >>"$LOG" 2>&1 || fail "apt-get install (field Wi-Fi)"
  fi
  # the radio code needs GCC 12 or newer; Ubuntu 22.04's own is 11, with 12 next to it in its packages
  if [ "$(g++ -dumpversion | cut -d. -f1)" -lt 12 ] && ! command -v g++-12 >/dev/null 2>&1; then
    sudo apt-get install -y -qq gcc-12 g++-12 >>"$LOG" 2>&1 || fail "installing GCC 12"
  fi
  [ "$WINDOW" = 1 ] && { sudo apt-get install -y -qq libwebkit2gtk-4.1-dev >>"$LOG" 2>&1 || WINDOW=0; }
elif command -v dnf >/dev/null 2>&1; then
  sudo dnf install -y gcc-c++ make cmake ninja-build pkgconf-pkg-config libusb1-devel turbojpeg-devel sqlite-devel vim-common \
    >>"$LOG" 2>&1 || fail "dnf install"
  command -v ffmpeg >/dev/null 2>&1 || sudo dnf install -y ffmpeg-free >>"$LOG" 2>&1 || true   # recording
  sudo dnf install -y espeak-ng alsa-utils qrencode ccache >>"$LOG" 2>&1 || true                # the voice; QR codes
  [ "$WINDOW" = 1 ] && { sudo dnf install -y webkit2gtk4.1-devel >>"$LOG" 2>&1 || WINDOW=0; }
elif command -v pacman >/dev/null 2>&1; then
  sudo pacman -S --needed --noconfirm base-devel cmake ninja pkgconf libusb libjpeg-turbo sqlite xxd >>"$LOG" 2>&1 ||
    sudo pacman -S --needed --noconfirm base-devel cmake ninja pkgconf libusb libjpeg-turbo sqlite tinyxxd >>"$LOG" 2>&1 ||
    sudo pacman -S --needed --noconfirm base-devel cmake ninja pkgconf libusb libjpeg-turbo sqlite vim >>"$LOG" 2>&1 ||
    fail "pacman -S"
  sudo pacman -S --needed --noconfirm ffmpeg >>"$LOG" 2>&1 || true                              # recording
  sudo pacman -S --needed --noconfirm espeak-ng alsa-utils qrencode ccache >>"$LOG" 2>&1 || true   # the voice; QR codes
  [ "$WINDOW" = 1 ] && { sudo pacman -S --needed --noconfirm webkit2gtk-4.1 >>"$LOG" 2>&1 || WINDOW=0; }
else
  fail "no apt-get, dnf or pacman: install a C++20 compiler, cmake, ninja, pkg-config, libusb-1.0 (dev), libturbojpeg (dev), sqlite3 (dev), xxd, ffmpeg, espeak-ng, alsa-utils and (for the window) webkit2gtk-4.1 (dev) yourself, then run this again"
fi
command -v xxd >/dev/null 2>&1 || fail "xxd is missing (Debian/Ubuntu: sudo apt install xxd; older: vim-common; Arch: tinyxxd)"
command -v ffmpeg >/dev/null 2>&1 || say "   ffmpeg could not be installed: everything works except recording"
command -v espeak-ng >/dev/null 2>&1 || say "   espeak-ng could not be installed: no race voice on this computer"
[ "$PI" = 0 ] && [ "$WINDOW" = 0 ] && say "   WebKitGTK could not be installed: no app window, Play League runs in the browser only"

say "== 2/7 the adapters: USB access, and Linux's own Wi-Fi driver kept off them"
sudo install -m 644 linux/60-play-league-rtl8812bu.rules /etc/udev/rules.d/ || fail "udev rule"
sudo install -m 644 linux/play-league-blacklist.conf /etc/modprobe.d/ || fail "driver blacklist"
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=usb
# if a Wi-Fi driver already holds a plugged-in adapter, let go of it now (the blacklist covers the next boot)
sudo modprobe -r rtw88_8822bu 2>/dev/null || true
sudo modprobe -r rtw_8822bu 2>/dev/null || true
sudo modprobe -r 88x2bu 2>/dev/null || true
# the service runs with these groups, and systemd refuses to start it when one is missing (Arch, CachyOS and others
# have no plugdev). audio, video: the voice, the Pi's hardware video encoder
for g in audio video plugdev; do
  getent group "$g" >/dev/null 2>&1 || sudo groupadd -r "$g" >>"$LOG" 2>&1 || fail "creating the $g group"
done
sudo usermod -aG audio,video,plugdev "$ME" >>"$LOG" 2>&1 || true
# the app (not the service, which has its own permission): the radio threads may raise their priority, so USB never
# misses the adapter's tiny buffer (takes effect at the next login)
if [ "$PI" = 0 ]; then
  sudo mkdir -p /etc/security/limits.d
  echo "@plugdev - nice -10" | sudo tee /etc/security/limits.d/90-play-league.conf >/dev/null
fi
fi   # (not --build-only)

say "== 3/7 build (3-6 minutes on a PC, 10-20 minutes on a Raspberry Pi the first time; updates reuse what did not change)"
# ccache keeps every compiled file (~/.cache/ccache, at most 1 GB, oldest dropped first): an update recompiles only
# the files that changed, although each version unpacks into a folder of its own. CCACHE_BASEDIR makes the paths
# relative to that folder, so the same file in the next version's folder still counts as the same.
CCACHE=""
if command -v ccache >/dev/null 2>&1; then
  ccache --max-size=1G >/dev/null 2>&1
  ccache --zero-stats >/dev/null 2>&1
  export CCACHE_BASEDIR="$SRC" CCACHE_NOHASHDIR=1
  CCACHE="-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
fi
MEM=$(awk '/MemTotal/ {print int($2 / 1024)}' /proc/meminfo)
JOBS=$(nproc 2>/dev/null || echo 2)
[ "$JOBS" -gt 8 ] && JOBS=8
[ "$MEM" -lt 3000 ] && [ "$JOBS" -gt 2 ] && JOBS=2   # 1-2 GB: fewer compilers at once, or it runs out of memory
[ "$MEM" -lt 1500 ] && JOBS=1
TARGETS="PlayLeague"
[ "$SIM" = 1 ] && TARGETS="$TARGETS PlayLeague_sim gen_testsignal"
# a Raspberry Pi: compile for its exact processor (the decoder runs noticeably faster than a generic ARM build); the
# result then only runs on that kind of board
FLAGS=""
[ -n "$CPU" ] && FLAGS="-mcpu=$CPU"
say "   ${MODEL:-$(uname -m)}; compiling for ${CPU:-this kind of processor} with $JOBS job(s)"
COMPILER=""
if [ -z "${CXX:-}" ] && [ "$(g++ -dumpversion 2>/dev/null | cut -d. -f1)" -lt 12 ] 2>/dev/null; then
  for v in 14 13 12; do
    command -v "g++-$v" >/dev/null 2>&1 && command -v "gcc-$v" >/dev/null 2>&1 || continue
    COMPILER="-DCMAKE_C_COMPILER=gcc-$v -DCMAKE_CXX_COMPILER=g++-$v"
    say "   with GCC $v (this system's own is older than 12)"
    break
  done
  [ -n "$COMPILER" ] || fail "this needs GCC 12 or newer: install g++-12 (or newer), then run this again"
fi
WIN_OPT=OFF
[ "$WINDOW" = 1 ] && WIN_OPT=ON
# shellcheck disable=SC2086
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" \
  -DARX_LINUX_WINDOW=$WIN_OPT $COMPILER $CCACHE >>"$LOG" 2>&1 || fail "cmake"
START=$(date +%s)
# shellcheck disable=SC2086
ninja -C build/linux -j "$JOBS" $TARGETS 2>&1 | tee -a "$LOG" | grep -E "^\[[0-9]+/[0-9]+\]" | awk 'NR % 10 == 0 {print "   " $1}'
[ "${PIPESTATUS[0]}" = 0 ] || fail "compile"
SECS=$(( $(date +%s) - START ))
HITS=""
# e.g. "Hits: 98 / 104 (94.23 %)": files reused from earlier builds
[ -n "$CCACHE" ] && HITS=$(ccache --show-stats 2>/dev/null | awk '/^ *Hits:/ {print $2 " of " $4 " files reused"; exit}')
say "   built in $((SECS / 60)) min $((SECS % 60)) s${HITS:+ ($HITS from earlier builds)}"
if [ "$BUILD_ONLY" = 1 ]; then
  say "Done (--build-only): $SRC/build/linux/play-league. Nothing was installed."
  exit 0
fi

say "== 4/7 install to $DEST"
if systemctl is-active --quiet play-league 2>/dev/null; then sudo systemctl stop play-league; fi
pkill -x play-league 2>/dev/null && sleep 2   # the app, if it is open: the new version replaces it
sudo mkdir -p "$DEST"
sudo install -m 755 build/linux/play-league "$DEST/play-league" || fail "copying to $DEST"
# (the simulator stays in build/linux: it keeps its data next to itself. Earlier versions also put Play RX and the
# simulators here: old copies go, Play RX has its own download)
sudo rm -f "$DEST/play-rx" "$DEST/play-league-sim" "$DEST/play-rx-sim"
sudo rm -rf "$DEST/web.new"
sudo cp -r web "$DEST/web.new" || fail "copying the pages to $DEST"
sudo rm -rf "$DEST/web.old"
[ -d "$DEST/web" ] && sudo mv "$DEST/web" "$DEST/web.old"
sudo mv "$DEST/web.new" "$DEST/web"
sudo rm -rf "$DEST/web.old"
sudo install -m 644 VERSION "$DEST/VERSION"
sudo install -m 644 NOTICE.txt "$DEST/NOTICE.txt" 2>/dev/null || true
sudo install -m 644 LICENSE "$DEST/LICENSE" 2>/dev/null || true
sudo install -m 755 linux/uninstall.sh "$DEST/uninstall.sh"
if [ "$PI" = 0 ]; then
  # the applications menu: "Play League" (the window; without a desktop session it runs headless)
  sudo mkdir -p /usr/share/applications
  sudo install -m 644 linux/play-league.desktop /usr/share/applications/play-league.desktop
  command -v update-desktop-database >/dev/null 2>&1 && sudo update-desktop-database -q /usr/share/applications 2>/dev/null
fi

FIELD_NOTE=""
if [ "$PI" = 0 ]; then
  say "== 5/7 field Wi-Fi: only on a Raspberry Pi"
  # an earlier version set the hotspot up on PCs with Wi-Fi too: switch it off, a PC keeps its own Wi-Fi
  if [ -f /etc/systemd/system/play-league-wifi.service ]; then
    sudo systemctl disable --now play-league-wifi >>"$LOG" 2>&1 || true
    sudo rm -f /etc/systemd/system/play-league-wifi.service /etc/sudoers.d/play-league "$DEST/field-wifi.sh"
    sudo systemctl daemon-reload
    say "   the hotspot an earlier version set up here: switched off"
  fi
else
say "== 5/7 field Wi-Fi: the Pi's own hotspot (2.4 GHz) when no known Wi-Fi is in range"
sudo install -m 755 linux/field-wifi.sh "$DEST/field-wifi.sh"
if command -v nmcli >/dev/null 2>&1 && nmcli -t general status >/dev/null 2>&1 && nmcli -t -f TYPE device | grep -qx wifi; then
  # keep the hotspot's password across updates; a new one (random) the first time, or the one given
  # keep the name and password: from the hotspot settings file
  OLD_PASS=$(sudo sed -n "s/^PASS=//p" /etc/play-league/field-wifi.conf 2>/dev/null || true)
  OLD_SSID=$(sudo sed -n "s/^SSID=//p" /etc/play-league/field-wifi.conf 2>/dev/null || true)
  SSID=${FIELD_SSID:-${OLD_SSID:-PlayLeague}}
  PASS=${FIELD_PASS:-$OLD_PASS}
  [ -n "$PASS" ] || PASS=$(tr -dc 'abcdefghjkmnpqrstuvwxyz23456789' < /dev/urandom | head -c 10)
  sudo "$DEST/field-wifi.sh" setup "$SSID" "$PASS" >>"$LOG" 2>&1 || fail "setting up the field hotspot"
  # a hotspot needs the Pi's Wi-Fi country set (Raspberry Pi Imager or raspi-config): without it, the Pi's Wi-Fi
  # may not send out a network of its own at all
  WCC=$(sudo raspi-config nonint get_wifi_country 2>/dev/null || true)
  if [ -z "$WCC" ]; then
    say "   WARNING: the Pi's Wi-Fi country is not set, so its hotspot may not appear. Set it (your country's"
    say "   two-letter code, e.g. GB, DE, US):   sudo raspi-config nonint do_wifi_country GB   then restart the Pi"
  else
    say "   Wi-Fi country: $WCC"
  fi
  # The Pi 4 / 3B+ / 400 / CM4 Wi-Fi chip (CYW43455): since Raspberry Pi OS Bookworm its standard firmware does not
  # answer a phone's connection request while it is a hotspot (the network shows, joining fails; RPi-Distro/
  # firmware-nonfree#49). Raspberry Pi ships a "minimal" firmware next to it, made for hotspot use: switch to it.
  # It lacks DFS, so 5 GHz radar channels (52-144) are not used: a dual-band home Wi-Fi is joined on 2.4 GHz.
  # Back:  sudo update-alternatives --auto cyfmac43455-sdio.bin   then restart
  REBOOT=""
  MINFW=$(update-alternatives --list cyfmac43455-sdio.bin 2>/dev/null | grep -- '-minimal' | head -1)
  if [ -n "$MINFW" ]; then
    CURFW=$(update-alternatives --query cyfmac43455-sdio.bin 2>/dev/null | awk '/^Value:/ {print $2}')
    if [ "$CURFW" != "$MINFW" ]; then
      sudo update-alternatives --set cyfmac43455-sdio.bin "$MINFW" >>"$LOG" 2>&1 || fail "switching the Wi-Fi firmware"
      REBOOT="yes"
      say "   Wi-Fi chip: switched to Raspberry Pi's hotspot firmware ($(basename "$MINFW")); takes effect after a restart"
    else
      say "   Wi-Fi chip: hotspot firmware in use ($(basename "$MINFW"))"
    fi
  fi
  # the app may switch between the hotspot and home Wi-Fi (Settings > Portable), and read the hotspot's password
  echo "$ME ALL=(root) NOPASSWD: $DEST/field-wifi.sh" | sudo tee /etc/sudoers.d/play-league >/dev/null
  sudo chmod 440 /etc/sudoers.d/play-league
  sudo visudo -cf /etc/sudoers.d/play-league >>"$LOG" 2>&1 || { sudo rm -f /etc/sudoers.d/play-league; fail "sudoers rule"; }
  sudo install -m 644 linux/play-league-wifi.service /etc/systemd/system/play-league-wifi.service
  sudo systemctl daemon-reload
  sudo systemctl enable play-league-wifi >>"$LOG" 2>&1
  sudo systemctl restart play-league-wifi >>"$LOG" 2>&1   # the watch: the port 80 shortcut now, the hotspot only without Wi-Fi
  FIELD_NOTE="yes"
else
  say "   NetworkManager or a Wi-Fi device not found: no field hotspot (Raspberry Pi OS Bookworm or newer has both)"
fi
fi   # (a Raspberry Pi)

if [ "$SERVICE" = 1 ]; then
  say "== 6/7 start at boot (systemd service play-league, running as $ME)"
  command -v systemctl >/dev/null 2>&1 || fail "systemd not found: run with --no-service and start $DEST/play-league yourself"
  sed "s/@USER@/$ME/" linux/play-league.service.in | sudo tee /etc/systemd/system/play-league.service >/dev/null
  sudo systemctl daemon-reload
  sudo systemctl enable play-league >>"$LOG" 2>&1
  sudo systemctl restart play-league || fail "starting the service (see: journalctl -u play-league -n 50)"
  sleep 3
  systemctl is-active --quiet play-league || fail "the service stopped (see: journalctl -u play-league -n 50)"
else
  # no service; an earlier install's is switched off (the app and the service would both want the adapters)
  if [ -f /etc/systemd/system/play-league.service ]; then
    sudo systemctl disable --now play-league >>"$LOG" 2>&1 || true
    say "== 6/7 the play-league service from an earlier install: switched off (no start at boot; --service keeps it)"
  else
    say "== 6/7 no service: Play League runs when you start it"
  fi
fi

say "== 7/7 done: Play League $VERSION is installed"
say ""
if [ "$PI" = 0 ] && [ "$SERVICE" = 0 ]; then
  say "Start it from the applications menu: Play League (or in a terminal: $DEST/play-league)."
  [ "$WINDOW" = 0 ] && say "No window on this computer (WebKitGTK missing): open http://localhost:8090/ in a browser once it runs."
  say "Closing the window quits it. Other devices: http://<this-computer>:8090/ with Settings > Network on."
else
  say "Open it in a browser:"
  say "   on this computer:   http://localhost:8090/"
  say "   from another one:   http://$(uname -n).local:8090/"
  for ip in $(hostname -I 2>/dev/null || ip -4 -o addr show scope global 2>/dev/null | awk '{sub("/.*", "", $4); print $4}'); do
    case $ip in *:*) ;; *) say "                       http://$ip:8090/" ;; esac
  done
fi
if [ -n "$FIELD_NOTE" ]; then
  say ""
  say "Outside (no known Wi-Fi in range) the Pi makes its own Wi-Fi about 30 s after it starts:"
  say "   network  $SSID"
  say "   password $PASS"
  say "   then open  http://10.42.0.1  on the phone (the field page; Settings > Portable shows a QR code)"
fi
say ""
say "Plug the adapters into USB 3 ports (blue). If one was plugged in before this install, unplug it and plug it back in once."
if [ -n "${REBOOT:-}" ]; then
  say ""
  say "RESTART THE PI NOW so the Wi-Fi chip loads its hotspot firmware:   sudo reboot"
fi
say ""
if [ "$SERVICE" = 1 ]; then
  say "Useful:  journalctl -u play-league -f        (its log)"
  say "         sudo systemctl restart play-league   sudo systemctl stop play-league   sudo systemctl disable play-league"
fi
say "Data and log: ~/.local/share/play-league (log.txt)   Recordings: ~/Videos/play-league   Uninstall:  bash $DEST/uninstall.sh"
if [ "$SIM" = 1 ]; then
  say ""
  say "Simulator (no adapters), from this folder ($SRC):"
  say "   mkdir -p rec && build/linux/gen_testsignal rec/sim_R1 --mhz 5658 --label R1"
  [ "$SERVICE" = 1 ] && say "   sudo systemctl stop play-league      (both use port 8090)"
  say "   build/linux/play-league-sim          then http://localhost:8090/  (Ctrl+C to stop)"
fi
