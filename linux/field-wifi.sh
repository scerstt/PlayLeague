#!/usr/bin/env bash
# Play League's field Wi-Fi (installed to /opt/play-league/field-wifi.sh by linux/install.sh, run as root).
# At home the Pi joins your normal Wi-Fi as usual (NetworkManager). Outside, where none of its known networks is in
# range, it makes its own Wi-Fi network (a hotspot) that phones join, then open  http://10.42.0.1  (or play.lan).
#
# The hotspot is run by hostapd + dnsmasq directly, not by NetworkManager: NetworkManager's hotspot also offers
# WPA2-PSK-SHA256 next to plain WPA2 while protected management frames are off, an invalid mix that iPhones refuse
# ("Unable to join the network"). hostapd offers plain WPA2-PSK (AES) only, which every phone joins.
#
#   field-wifi.sh watch      the service (play-league-wifi.service), all the time:
#                              at start: a known Wi-Fi (or a cable) within 30 s, else the hotspot;
#                              hotspot on but nobody joined for 3 min: try the known Wi-Fi again (back to the
#                              hotspot if it is not there) - so the Pi can never lock you out at home;
#                              no Wi-Fi for a minute (driven away from home): a known Wi-Fi, else the hotspot
#   field-wifi.sh hotspot    switch to the hotspot now
#   field-wifi.sh home       leave the hotspot and join a known Wi-Fi again
#   field-wifi.sh status     one line of JSON for the app: mode, names, the hotspot's password and address
#   field-wifi.sh log        what happened (kept across restarts): hotspot starts, phones joining, addresses
#   field-wifi.sh setup SSID PASSWORD   create / change the hotspot (linux/install.sh does this)
#
# The hotspot is 2.4 GHz only, on purpose: the upper 5 GHz Wi-Fi channels (5745-5825 MHz) sit right on top of
# Raceband, and would disturb both the timing adapters and the pilots' video.
set -u
ADDR=10.42.0.1
CONF=/etc/play-league/field-wifi.conf        # SSID= and PASS= (root only)
OLDCON=PlayLeague-Field                      # the NetworkManager hotspot of 0.9.2.25-31 (removed by setup)
HAPD_CONF=/run/play-league-hostapd.conf
HAPD_PID=/run/play-league-hostapd.pid
DNS_PID=/run/play-league-dnsmasq.pid
PLOG=/var/log/play-league-wifi.log           # what was tried (kept across restarts)
HLOG=/var/log/play-league-hostapd.log        # the hotspot itself: phones joining, refused, ...
DLOG=/var/log/play-league-dnsmasq.log        # addresses handed out
ILOG=/var/log/play-league-wifi-events.log    # every connection attempt the kernel saw (iw event)
BT_MARK=/run/play-league-bt-off              # the hotspot turned Bluetooth off (on again when it stops)
WAIT=${FIELD_WIFI_WAIT:-30}          # s to look for a known Wi-Fi at start before the hotspot
LONELY=${FIELD_WIFI_LONELY:-180}     # s of hotspot with nobody joined before trying the known Wi-Fi again
LOST=${FIELD_WIFI_LOST:-60}          # s without any Wi-Fi before trying again
export LC_ALL=C

have_nm() { command -v nmcli >/dev/null 2>&1 && nmcli -t general status >/dev/null 2>&1; }
wifi_dev() {
  local d
  d=$(nmcli -t -f DEVICE,TYPE device 2>/dev/null | awk -F: '$2 == "wifi" {print $1; exit}')
  [ -n "$d" ] || d=$(iw dev 2>/dev/null | awk '/Interface/ {print $2; exit}')   # unmanaged while the hotspot runs
  echo "$d"
}
active_con() { nmcli -t -f GENERAL.CONNECTION device show "$1" 2>/dev/null | cut -d: -f2-; }
connected() { [ "$(nmcli -t -f GENERAL.STATE device show "$1" 2>/dev/null | cut -d: -f2 | cut -d' ' -f1)" = 100 ]; }
cabled() { nmcli -t -f TYPE,STATE device 2>/dev/null | grep -q '^ethernet:connected$'; }
alive() { [ -f "$1" ] && kill -0 "$(cat "$1" 2>/dev/null)" 2>/dev/null; }
on_hotspot() { alive "$HAPD_PID" || [ "$(active_con "$(wifi_dev)")" = "$OLDCON" ]; }
jesc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }
conf_get() { [ -f "$CONF" ] && sed -n "s/^$1=//p" "$CONF" | head -1; }
trim() { local f=$1 n=$2; [ -f "$f" ] && [ "$(wc -l < "$f")" -gt $((n * 2)) ] && tail -n "$n" "$f" > "$f.tmp" && mv "$f.tmp" "$f"; return 0; }
say() {
  echo "field-wifi: $*"   # the service's output also goes to the journal
  { printf '%s  %s\n' "$(date '+%F %T')" "$*" >> "$PLOG"; } 2>/dev/null
  trim "$PLOG" 2000
}
country() {
  local c
  c=$(raspi-config nonint get_wifi_country 2>/dev/null)
  [ -n "$c" ] || c=$(iw reg get 2>/dev/null | awk '/^country/ {print $2; exit}' | tr -d ':')
  [ "$c" = 00 ] && c=""
  echo "$c"
}
radio() {
  say "radio: $(iw dev "$1" info 2>/dev/null | grep -E 'type|channel|txpower' | tr -s ' \t\n' ' ')$(iw dev "$1" get power_save 2>/dev/null | tr -s ' \t\n' ' ')"
  say "bluetooth: $(rfkill list bluetooth 2>/dev/null | grep -q 'Soft blocked: yes' && echo off || echo on)"
  say "country: $(iw reg get 2>/dev/null | awk '/^country/ {print $2; exit}' | tr -d ':') (Pi setting: $(raspi-config nonint get_wifi_country 2>/dev/null || echo '?'))"
}
# the buzzer (an active buzzer: + on a GPIO pin, - on GND), so a Pi with no screen says what it is doing:
#   1 short = Play League started   2 short = on a known Wi-Fi   3 short = hotspot on   1 long = a phone joined
#   3 long = a problem (the hotspot did not start).  1 blip (very short) = a gate pass, when "Buzz on each pass" is on.
#   BUZZ_PIN= in the settings file: the GPIO number (BCM, default
#   18 = physical pin 12, with GND on pin 14), or off.  Patterns queue up (flock), so they never run into each other.
buzz_pin() { local p; p=$(conf_get BUZZ_PIN); echo "${p:-18}"; }
buzz() {
  local n=${1:-1} kind=${2:-short} pin on off i
  pin=$(buzz_pin)
  [ "$pin" = off ] && return 0
  case "$pin" in [0-9] | [12][0-9]) ;; *) return 0 ;; esac
  on=0.12 off=0.18 gap=0.6
  [ "$kind" = long ] && on=0.7 off=0.3
  [ "$kind" = blip ] && on=0.05 off=0 gap=0.05   # a gate pass: quick, so passes close together stay apart
  (
    flock -w 20 9 || exit 0
    for i in $(seq "$n"); do
      gpio_set "$pin" h; sleep "$on"; gpio_set "$pin" l; sleep "$off"
    done
    sleep "$gap"   # a gap before the next pattern, so 2 + 3 never sound like 5
  ) 9>/run/lock/play-league-buzz.lock &
}
gpio_set() {
  if command -v pinctrl >/dev/null 2>&1; then pinctrl set "$1" op "d$2" 2>/dev/null
  elif command -v raspi-gpio >/dev/null 2>&1; then raspi-gpio set "$1" op "d$2" 2>/dev/null
  fi
}
# devices joined to the hotspot
clients() {
  local n
  n=$(iw dev "$1" station dump 2>/dev/null | grep -c '^Station')
  echo "${n:-0}"
}

# port 80 -> 8090 so phones need no port number
redirect() {
  command -v nft >/dev/null 2>&1 || return 0
  nft delete table ip playleague 2>/dev/null
  nft -f - <<'EOF'
table ip playleague {
  chain pre {
    type nat hook prerouting priority dstnat; policy accept;
    tcp dport 80 redirect to :8090
  }
}
EOF
}

stop_hotspot() {
  local dev=$1
  for p in "$HAPD_PID" "$DNS_PID"; do
    if alive "$p"; then kill "$(cat "$p")" 2>/dev/null; fi
    rm -f "$p"
  done
  sleep 1
  pkill -f "hostapd.*$HAPD_CONF" 2>/dev/null
  nmcli connection down "$OLDCON" >/dev/null 2>&1
  nmcli connection delete "$OLDCON" >/dev/null 2>&1
  pkill -f "iw event -t -f" 2>/dev/null
  # Bluetooth back on if the hotspot turned it off
  if [ -f "$BT_MARK" ]; then rfkill unblock bluetooth 2>/dev/null; rm -f "$BT_MARK"; fi
  # what the Wi-Fi driver said meanwhile (errors from the chip show here)
  { echo "---- driver messages"; dmesg 2>/dev/null | grep -i brcmf | tail -n 25; } >> "$ILOG" 2>/dev/null
  if [ -n "$dev" ]; then
    ip addr flush dev "$dev" 2>/dev/null
    nmcli device set "$dev" managed yes >/dev/null 2>&1   # NetworkManager takes the Wi-Fi back
  fi
}

# every connection attempt as the kernel sees it (auth, assoc, new station ...), for the hotspot session
watch_events() {
  pkill -f "iw event -t -f" 2>/dev/null
  { echo; echo "==== $(date '+%F %T') hotspot start"; } >> "$ILOG"
  trim "$ILOG" 3000
  (iw event -t -f >> "$ILOG" 2>&1 &)
}
# take the Wi-Fi away from the Pi's own Wi-Fi software (wpa_supplicant) as well, not only NetworkManager
supplicant_release() {
  local i p
  for i in "$1" "p2p-dev-$1"; do
    p=$(busctl call fi.w1.wpa_supplicant1 /fi/w1/wpa_supplicant1 fi.w1.wpa_supplicant1 GetInterface s "$i" 2>/dev/null | awk '{print $2}' | tr -d '"')
    [ -n "$p" ] && busctl call fi.w1.wpa_supplicant1 /fi/w1/wpa_supplicant1 fi.w1.wpa_supplicant1 RemoveInterface o "$p" >/dev/null 2>&1 &&
      say "wpa_supplicant let go of $i"
  done
}
# the hotspot through NetworkManager (as in 0.9.2.25-31), made fresh each time from the settings file
nm_hotspot() {
  local dev=$1 ssid=$2 pass=$3 ch=${4:-6} out rc
  nmcli connection delete "$OLDCON" >/dev/null 2>&1
  nmcli connection add type wifi ifname "$dev" con-name "$OLDCON" ssid "$ssid" connection.autoconnect no \
    802-11-wireless.mode ap 802-11-wireless.band bg 802-11-wireless.channel "$ch" 802-11-wireless.powersave 2 \
    wifi-sec.key-mgmt wpa-psk wifi-sec.psk "$pass" wifi-sec.pmf disable \
    ipv4.method shared ipv4.addresses "$ADDR/24" ipv6.method disabled >/dev/null 2>&1 || { say "could not make the NetworkManager hotspot"; return 1; }
  out=$(nmcli connection up "$OLDCON" ifname "$dev" 2>&1)
  rc=$?
  say "nmcli: ${out//$'\n'/ } (result $rc)"
  return $rc
}

# the chip keeps the power saving it had as a normal Wi-Fi client; as a hotspot that makes it miss most of its
# beacons (the hotspot then shows up on phones only now and then). ps=on keeps it, for comparing.
power_save() {
  [ "$2" = on ] && return 0
  iw dev "$1" set power_save off 2>/dev/null || say "could not turn Wi-Fi power saving off"
}
hotspot_up() {
  local why=$1 dev ssid pass cc out how ps bt ch a
  shift
  dev=$(wifi_dev)
  [ -n "$dev" ] || { say "no Wi-Fi device"; return 1; }
  ssid=$(conf_get SSID) pass=$(conf_get PASS)
  [ -n "$ssid" ] && [ ${#pass} -ge 8 ] || { say "no hotspot set up (run linux/install.sh)"; return 1; }
  # how: hostapd (default) | hostapd-clean (also takes the Wi-Fi from wpa_supplicant) | hostapd-plain (fewest
  # options) | nm (NetworkManager's own hotspot). Settings file HOW=..., or a word after "hotspot".
  # ps=on|off  Wi-Fi power saving (off by default);  bt=on|off  Bluetooth meanwhile (off by default: it shares
  # the 2.4 GHz radio);  ch=1..13  the channel (6 by default). Settings file PS= BT= CH=, or words after "hotspot".
  how=$(conf_get HOW) ps=$(conf_get PS) bt=$(conf_get BT) ch=$(conf_get CH)
  for a in "$@"; do
    case "$a" in
      hostapd | hostapd-clean | hostapd-plain | nm) how=$a ;;
      ps=on | ps=off) ps=${a#ps=} ;;
      bt=on | bt=off) bt=${a#bt=} ;;
      ch=[1-9] | ch=1[0-3]) ch=${a#ch=} ;;
    esac
  done
  how=${how:-hostapd} ps=${ps:-off} bt=${bt:-off} ch=${ch:-6}
  cc=$(country)
  say "starting the hotspot${why:+ ($why)}: $ssid on channel $ch, country ${cc:-not set}, using $how, power saving $ps, bluetooth $bt"
  watch_events
  if [ "$bt" = off ] && ! rfkill list bluetooth 2>/dev/null | grep -q 'Soft blocked: yes'; then
    rfkill block bluetooth 2>/dev/null && touch "$BT_MARK"
  fi
  power_save "$dev" "$ps"   # before the switch too, so the chip goes into hotspot mode with it off
  if [ "$how" = nm ]; then
    redirect
    nm_hotspot "$dev" "$ssid" "$pass" "$ch" || { stop_hotspot "$dev"; buzz 3 long; return 1; }
    power_save "$dev" "$ps"
    sleep 4
    radio "$dev"
    say "hotspot on: join \"$ssid\", then open http://$ADDR"
    buzz 3
    return 0
  fi
  command -v hostapd >/dev/null 2>&1 || { say "hostapd is not installed (run linux/install.sh)"; return 1; }
  # NetworkManager lets go of the Wi-Fi; the hotspot takes it
  nmcli device disconnect "$dev" >/dev/null 2>&1
  nmcli device set "$dev" managed no >/dev/null 2>&1
  [ "$how" = hostapd-clean ] && supplicant_release "$dev"
  sleep 2
  ip link set "$dev" down 2>/dev/null
  ip addr flush dev "$dev" 2>/dev/null
  ip link set "$dev" up 2>/dev/null
  ip addr add "$ADDR/24" dev "$dev" 2>/dev/null
  umask 077
  {
    echo "interface=$dev"
    echo "driver=nl80211"
    echo "ssid=$ssid"
    if [ "$how" != hostapd-plain ]; then
      [ -n "$cc" ] && { echo "country_code=$cc"; echo "ieee80211d=1"; }
      echo "ieee80211n=1"
      echo "wmm_enabled=1"
    fi
    echo "hw_mode=g"
    echo "channel=$ch"
    echo "auth_algs=1"
    echo "wpa=2"
    echo "wpa_key_mgmt=WPA-PSK"     # plain WPA2-PSK only (see the top of this file)
    echo "rsn_pairwise=CCMP"
    echo "ieee80211w=0"
    echo "wpa_passphrase=$pass"
    echo "logger_stdout=-1"
    echo "logger_stdout_level=1"
    echo "ctrl_interface=/run/play-league-hostapd"
  } > "$HAPD_CONF"
  { echo; echo "==== $(date '+%F %T') hotspot start"; } >> "$HLOG"
  trim "$HLOG" 3000
  out=$(hostapd -B -t -dd -f "$HLOG" -P "$HAPD_PID" "$HAPD_CONF" 2>&1)   # -dd: every frame it handles, for fixing problems
  sleep 2
  power_save "$dev" "$ps"
  if ! on_hotspot; then
    say "the hotspot did not start: ${out//$'\n'/ } $(tail -n 5 "$HLOG" | tr '\n' ' ')"
    buzz 3 long
    stop_hotspot "$dev"
    return 1
  fi
  # addresses for the phones (and the name play.lan); no internet here, so no DNS servers beyond itself
  { echo; echo "==== $(date '+%F %T') hotspot start"; } >> "$DLOG"
  trim "$DLOG" 2000
  dnsmasq --conf-file=/dev/null --interface="$dev" --bind-interfaces --except-interface=lo --listen-address="$ADDR" \
    --dhcp-range=10.42.0.10,10.42.0.200,255.255.255.0,12h --dhcp-option=option:router,"$ADDR" --dhcp-authoritative \
    --address=/play.lan/"$ADDR" --no-resolv --no-hosts --log-dhcp --log-facility="$DLOG" \
    --dhcp-leasefile=/run/play-league-dnsmasq.leases --pid-file="$DNS_PID" --user=root 2>>"$DLOG" ||
    say "dnsmasq did not start: phones may join but get no address"
  redirect
  sleep 2
  radio "$dev"
  say "hotspot on: join \"$ssid\", then open http://$ADDR"
  buzz 3
  return 0
}

# leave the hotspot for a known Wi-Fi that is in range now (0), or none found (1)
home_up() {
  local dev name ssid visible
  dev=$(wifi_dev)
  [ -n "$dev" ] || return 1
  say "back to a known Wi-Fi${1:+ ($1)}"
  stop_hotspot "$dev"
  sleep 3
  for _ in $(seq 10); do connected "$dev" && break; sleep 1; done   # NetworkManager may rejoin by itself
  if connected "$dev"; then say "on $(active_con "$dev")"; buzz 2; return 0; fi
  nmcli device wifi rescan ifname "$dev" >/dev/null 2>&1
  sleep 4
  visible=$(nmcli -t -f SSID device wifi list ifname "$dev" --rescan no 2>/dev/null)
  while IFS= read -r name; do
    [ -n "$name" ] && [ "$name" != "$OLDCON" ] || continue
    ssid=$(nmcli -g 802-11-wireless.ssid connection show "$name" 2>/dev/null)
    [ -n "$ssid" ] && printf '%s\n' "$visible" | grep -qxF "$ssid" || continue
    if nmcli connection up "$name" ifname "$dev" >/dev/null 2>&1; then say "on $name ($ssid)"; buzz 2; return 0; fi
    say "could not join $ssid"
  done < <(nmcli -g NAME,TYPE connection show 2>/dev/null | awk -F: '$NF == "802-11-wireless" {sub(/:[^:]*$/, ""); print}')
  say "no known Wi-Fi in range"
  return 1
}

case "${1:-status}" in
  setup)
    ssid=${2:-PlayLeague}
    pass=${3:-}
    [ ${#pass} -ge 8 ] && [ ${#pass} -le 63 ] || { echo "the password needs 8 to 63 characters" >&2; exit 1; }
    case "$ssid$pass" in *$'\n'*) echo "no line breaks in the name or password" >&2; exit 1 ;; esac
    mkdir -p "$(dirname "$CONF")"
    umask 077
    keep=$(grep -E '^(HOW|PS|BT|CH|BUZZ_PIN)=' "$CONF" 2>/dev/null)   # keep the chosen hotspot defaults across updates
    printf 'SSID=%s\nPASS=%s\n' "$ssid" "$pass" > "$CONF"
    [ -n "$keep" ] && printf '%s\n' "$keep" >> "$CONF"
    chmod 600 "$CONF"
    rm -f /etc/NetworkManager/dnsmasq-shared.d/play-league.conf
    ;;
  watch)
    have_nm || { say "NetworkManager not running: no field Wi-Fi"; exec sleep infinity; }
    dev=$(wifi_dev)
    [ -n "$dev" ] || { say "no Wi-Fi device"; exec sleep infinity; }
    say "watch started on $dev"
    stop_hotspot "" >/dev/null 2>&1   # a hotspot left from before a restart of this service
    nmcli device set "$dev" managed yes >/dev/null 2>&1
    redirect
    radio "$dev"
    # at start: a known Wi-Fi (or a cable) within WAIT seconds, else the hotspot
    started=0
    for _ in $(seq "$WAIT"); do
      if cabled || connected "$dev"; then started=1; break; fi
      sleep 1
    done
    if [ "$started" = 1 ]; then say "on $(active_con "$dev")"; buzz 2
    else hotspot_up "no known Wi-Fi in ${WAIT} s" || say "the hotspot did not start"
    fi
    lonely=0 lost=0 seen=0
    while sleep 10; do
      if on_hotspot; then
        lost=0
        n=$(clients "$dev")
        if [ "$n" != "$seen" ]; then say "devices joined to the hotspot: $n"; [ "$seen" = 0 ] && [ "$n" -gt 0 ] && buzz 1 long; seen=$n; fi
        if [ "$n" -gt 0 ]; then lonely=0; continue; fi
        lonely=$((lonely + 10))
        [ "$lonely" -lt "$LONELY" ] && continue
        lonely=0 seen=0
        home_up "nobody joined the hotspot in $((LONELY / 60)) min" || hotspot_up "no known Wi-Fi found" || say "the hotspot did not start"
      elif connected "$dev" || cabled; then
        lonely=0 lost=0 seen=0
      else
        lost=$((lost + 10))
        [ "$lost" -lt "$LOST" ] && continue
        lost=0
        # no Wi-Fi at all (driven away from home, or the hotspot stopped): a known Wi-Fi first, then the hotspot
        home_up "no Wi-Fi for ${LOST} s" || hotspot_up "no known Wi-Fi found" || say "the hotspot did not start"
      fi
    done
    ;;
  boot)   # older service file: the watch does it all now
    exec "$0" watch
    ;;
  hotspot)
    have_nm || exit 1
    on_hotspot && exit 0
    shift
    hotspot_up "asked for" "$@"
    ;;
  set)   # the hotspot's defaults: ps=on|off bt=on|off ch=1..13 (see hotspot_up)
    [ -f "$CONF" ] || exit 1
    shift
    for a in "$@"; do
      case "$a" in
        ps=on | ps=off | bt=on | bt=off | ch=[1-9] | ch=1[0-3])
          k=$(echo "${a%%=*}" | tr a-z A-Z)
          sed -i "/^$k=/d" "$CONF" && echo "$k=${a#*=}" >> "$CONF"
          say "hotspot default: $a" ;;
        buzz=off | buzz=[0-9] | buzz=[12][0-9])   # the buzzer's GPIO pin (BCM number), or off
          sed -i '/^BUZZ_PIN=/d' "$CONF" && echo "BUZZ_PIN=${a#buzz=}" >> "$CONF"
          say "buzzer: ${a#buzz=}" ;;
        *) echo "set: ps=on|off bt=on|off ch=1..13 buzz=off|GPIO" >&2; exit 2 ;;
      esac
    done
    ;;
  buzz)   # buzz N [short|long|blip]: the app's start signal, gate passes, and for testing the buzzer
    n=${2:-1}
    case "$n" in [1-9]) ;; *) n=1 ;; esac
    k=${3:-short}
    case "$k" in short | long | blip) ;; *) k=short ;; esac
    buzz "$n" "$k"
    wait
    ;;
  reboot)   # restart the Pi (remote diagnostics: a new Wi-Fi chip firmware loads at start)
    say "restarting the Pi (asked for)"
    on_hotspot && stop_hotspot "$(wifi_dev)"
    sync
    systemctl reboot
    ;;
  how)   # the default way to run the hotspot: hostapd | hostapd-clean | hostapd-plain | nm
    case "${2:-}" in hostapd | hostapd-clean | hostapd-plain | nm) ;; *) echo "how: hostapd|hostapd-clean|hostapd-plain|nm" >&2; exit 2 ;; esac
    [ -f "$CONF" ] || exit 1
    sed -i '/^HOW=/d' "$CONF" && echo "HOW=$2" >> "$CONF"
    say "the hotspot now runs with $2"
    ;;
  firmware)   # minimal | standard: the Wi-Fi chip firmware, loaded straight away (the Wi-Fi drops for ~15 s)
    want=$(update-alternatives --list cyfmac43455-sdio.bin 2>/dev/null | grep -- "-${2:-minimal}" | head -1)
    [ -n "$want" ] || { say "no ${2:-minimal} Wi-Fi firmware here"; exit 1; }
    on_hotspot && stop_hotspot "$(wifi_dev)"
    update-alternatives --set cyfmac43455-sdio.bin "$want" >/dev/null 2>&1
    say "Wi-Fi firmware: $want, reloading the driver"
    out=$(modprobe -r brcmfmac_wcc 2>&1; modprobe -r brcmfmac 2>&1)
    lsmod | grep -q '^brcmfmac ' && say "the Wi-Fi driver would not unload (${out//$'\n'/ }): the new firmware loads at the next restart"
    sleep 2
    modprobe brcmfmac 2>/dev/null
    sleep 8
    say "loaded: $(dmesg 2>/dev/null | grep -i 'Firmware: BCM4345' | tail -1 | sed 's/^\[[^]]*\] //')"
    ;;
  home)
    have_nm || exit 1
    home_up "asked for"
    ;;
  status)
    dev=$(wifi_dev)
    if [ -z "$dev" ]; then
      echo '{"supported":false}'
      exit 0
    fi
    mode=off
    if on_hotspot; then mode=hotspot
    elif connected "$dev"; then mode=home
    fi
    ssid=$(conf_get SSID) pass=$(conf_get PASS)
    home=""
    [ "$mode" = home ] && home=$(nmcli -t -f ACTIVE,SSID device wifi list ifname "$dev" --rescan no 2>/dev/null | awk -F: '$1 == "yes" {print $2; exit}')
    [ -z "$home" ] && [ "$mode" = home ] && home=$(active_con "$dev")
    ip4=$(ip -4 -o addr show dev "$dev" 2>/dev/null | awk '{print $4; exit}' | cut -d/ -f1)
    n=0
    [ "$mode" = hotspot ] && n=$(clients "$dev")
    printf '{"supported":true,"set_up":%s,"mode":"%s","ssid":"%s","password":"%s","home":"%s","address":"%s","hotspot_address":"%s","clients":%s}\n' \
      "$([ -n "$ssid" ] && echo true || echo false)" "$mode" "$(jesc "$ssid")" "$(jesc "$pass")" "$(jesc "$home")" "$(jesc "$ip4")" "$ADDR" "${n:-0}"
    ;;
  log)
    dev=$(wifi_dev)
    echo "== now"
    echo "hotspot: $(on_hotspot && echo on || echo off)   name: $(conf_get SSID)   hostapd: $(command -v hostapd || echo 'not installed')"
    nmcli device status 2>&1
    echo "== Wi-Fi country"
    echo "in use: $(iw reg get 2>/dev/null | awk '/^country/ {print $2; exit}' | tr -d :)   Pi setting: $(raspi-config nonint get_wifi_country 2>/dev/null || echo '?')"
    echo "== radio"
    [ -n "$dev" ] && iw dev "$dev" info 2>/dev/null | grep -E 'type|channel|txpower'
    echo "== Wi-Fi chip firmware (the minimal one answers phones in hotspot mode)"
    echo "selected: $(update-alternatives --query cyfmac43455-sdio.bin 2>/dev/null | awk '/^Value:/ {print $2}')"
    model=$(tr '\0' '\n' < /proc/device-tree/compatible 2>/dev/null | head -1)
    for f in /lib/firmware/brcm/brcmfmac43455-sdio.bin /lib/firmware/brcm/brcmfmac43455-sdio."$model".bin; do
      [ -e "$f" ] && echo "$f -> $(readlink -f "$f") (md5 $(md5sum < "$f" | cut -c1-12))"
    done
    for f in /lib/firmware/cypress/cyfmac43455-sdio-minimal.bin /lib/firmware/cypress/cyfmac43455-sdio-standard.bin; do
      [ -e "$f" ] && echo "$f (md5 $(md5sum < "$f" | cut -c1-12))"
    done
    echo "loaded: $(dmesg 2>/dev/null | grep -i 'Firmware: BCM4345' | tail -1 | sed 's/^\[[^]]*\] //')"
    echo "hotspot defaults: how=$(conf_get HOW) ps=$(conf_get PS) bt=$(conf_get BT) ch=$(conf_get CH) (empty = hostapd, off, off, 6)"
    echo "== joined to the hotspot now"
    on_hotspot && { iw dev "$dev" station dump 2>/dev/null | grep -E '^Station|signal:|authorized|associated' || echo "(none)"; }
    echo "== field Wi-Fi log (kept across restarts; newest last)"
    tail -n 150 "$PLOG" 2>/dev/null || echo "(empty)"
    echo "== the hotspot: phones joining or refused (last session)"
    awk '/^==== /{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' "$HLOG" 2>/dev/null | tail -n 250
    echo "== connection attempts the kernel saw (last session; iw event)"
    awk '/^==== /{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' "$ILOG" 2>/dev/null | tail -n 120
    echo "== addresses handed out (last session)"
    awk '/^==== /{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' "$DLOG" 2>/dev/null | tail -n 80
    ;;
  *)
    echo "usage: $0 watch|hotspot [how] [ps=] [bt=] [ch=]|home|status|log|set ps= bt= ch=|how X|firmware X|reboot|setup SSID PASSWORD" >&2
    exit 2
    ;;
esac
