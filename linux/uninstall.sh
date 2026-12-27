#!/usr/bin/env bash
# Removes Play League from Linux: the service or menu entry, /opt/play-league, the udev rule and the driver blacklist.
# Your pilots, events, results and settings stay in ~/.local/share/play-league, recordings in ~/Videos/play-league.
#   bash /opt/play-league/uninstall.sh      (or: bash linux/uninstall.sh from the source folder)
set -u
if [ "$(id -un)" = root ]; then
  echo "Run this as your normal user (not with sudo): it asks for your password when it needs it."
  exit 1
fi
echo "Removing Play League..."
if systemctl list-unit-files play-league.service >/dev/null 2>&1; then
  sudo systemctl disable --now play-league 2>/dev/null || true
  sudo rm -f /etc/systemd/system/play-league.service
  sudo systemctl daemon-reload
fi
pkill -x play-league 2>/dev/null && sleep 2   # the app, if it is open
sudo rm -f /etc/udev/rules.d/60-play-league-rtl8812bu.rules /etc/modprobe.d/play-league-blacklist.conf
sudo rm -f /usr/share/applications/play-league.desktop /etc/security/limits.d/90-play-league.conf
# a Raspberry Pi's own hotspot (its known Wi-Fi networks stay)
if [ -f /etc/systemd/system/play-league-wifi.service ]; then
  [ -x /opt/play-league/field-wifi.sh ] && sudo /opt/play-league/field-wifi.sh home >/dev/null 2>&1
  sudo systemctl disable --now play-league-wifi 2>/dev/null || true
  sudo rm -f /etc/systemd/system/play-league-wifi.service
  sudo systemctl daemon-reload
fi
sudo rm -f /etc/sudoers.d/play-league
sudo rm -rf /etc/play-league
sudo udevadm control --reload-rules 2>/dev/null || true
sudo rm -rf /opt/play-league
echo "Done. Pilots, events, results and settings kept in ~/.local/share/play-league, recordings in ~/Videos/play-league."
echo "The adapters work as Wi-Fi cards again after they are unplugged and plugged back in (or after a restart)."
