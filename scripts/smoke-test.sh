#!/usr/bin/env bash
# Starts a built Play League, checks that it answers and its pages load, and that it stops cleanly. For the test builds.
#   scripts/smoke-test.sh <program> [options for it...]
#   PICTURE=1        a simulated transmitter on R1 (--sim file): also check that pilot 1's video is decoded
#   SHOT=file.png    a picture of the screen while it runs (the app window)
#   QUIT="command"   how to close it (else SIGTERM, and it must end by itself with exit code 0)
set -uo pipefail
PORT=${PORT:-8190}
U="http://localhost:$PORT"
OUT=$(mktemp)
FAILED=0
bad() { echo "FAILED: $*"; FAILED=1; }
"$@" --port "$PORT" >"$OUT" 2>&1 &
P=$!
for _ in $(seq 60); do curl -sf -m 2 "$U/api/state" >/dev/null && break; kill -0 $P 2>/dev/null || break; sleep 0.5; done
STATE=$(curl -sf -m 5 "$U/api/state") || bad "it does not answer on $U"
WANT=$(tr -d ' \r\n' < "$(dirname "$0")/../VERSION")
case "$STATE" in *"\"version\":\"$WANT\""*) echo "ok: version $WANT" ;; *) bad "not version $WANT" ;; esac
for page in / /field /overlay/auto /overlay/grid /overlay/race /api/settings /api/race; do
  curl -sf -m 5 -o /dev/null "$U$page" && echo "ok: $page" || bad "$page"
done
if [ "${PICTURE:-0}" = 1 ]; then
  curl -s -m 5 -o /dev/null -d '{"timing_only":false,"one_adapter":false,"portable":false,"guided":false}' "$U/api/settings"
  curl -s -m 5 -o /dev/null -d '{}' "$U/api/result/discard"   # (a race left in review by an earlier run)
  curl -s -m 5 -d '{"mode":"race","fmt":"laps","laps":3,"n1":"Ann","c1":"R1","n2":"Bob","c2":"R8","count":2}' "$U/api/casual" | grep '"error"'
  GOT=""
  for _ in $(seq 40); do
    STATE=$(curl -s -m 5 "$U/api/state")
    # pictures per second of slot 1's video (any: a shared test machine may be too slow for all of them)
    FPS=$(echo "$STATE" | grep -oE '"slot":1,"used":true.*' | grep -oE '"fps":[0-9]+' | head -1 | cut -d: -f2)
    [ "${FPS:-0}" -ge 1 ] && { GOT=1; break; }
    sleep 0.5
  done
  echo "slot 1: $(echo "$STATE" | grep -oE '"slot":1,"used":true.*' | cut -c1-520)"
  SIZE=$(curl -s -m 5 -o "$OUT.jpg" -w '%{size_download}' "$U/snapshot/1.jpg")
  if [ -n "$GOT" ] && [ "$SIZE" -gt 15000 ]; then echo "ok: video decoded ($FPS a second, picture $SIZE bytes)"; else bad "no video (picture $SIZE bytes)"; fi
  [ -n "${SHOT:-}" ] && cp "$OUT.jpg" "${SHOT%.png}-video.jpg"
fi
if [ -n "${SHOT:-}" ]; then
  sleep 6   # the window has drawn its page
  if [ "$(uname -s)" = Darwin ]; then screencapture -x "$SHOT"; else import -window root "$SHOT"; fi
fi
kill -0 $P 2>/dev/null || bad "it stopped by itself"
if [ -n "${QUIT:-}" ]; then eval "$QUIT" || bad "the quit command"; else kill -TERM $P 2>/dev/null; fi
for _ in $(seq 40); do kill -0 $P 2>/dev/null || break; sleep 0.5; done
if kill -0 $P 2>/dev/null; then bad "it did not stop"; kill -KILL $P; fi
wait $P
RC=$?
if [ "${PICTURE:-0}" = 1 ]; then grep -q "radio: closed" "$OUT" || bad "it ended without closing the adapters"; fi
[ "$RC" = 0 ] && echo "ok: stopped cleanly" || bad "exit code $RC"
[ "$FAILED" = 1 ] && { echo "---- its log"; tail -60 "$OUT"; }
exit $FAILED
