#!/usr/bin/env bash
# The complete source of a release, as one file: dist/playleague-source-<version>.tar.gz. It is this repository with
# the kepyur submodule (and its own submodules) checked out and patches/ already applied, so it builds without git: the
# Mac and Linux installs start from it, and it is the source the release's PlayLeague.exe was built from.
#   scripts/make-source.sh              also leaves the public tree in build/public-tree (without the submodule)
# Run from a checkout where `git submodule update --init --recursive` and the patches (docs/BUILD.md) are done.
# Files that are only for developing here (see PRIVATE) are left out, and it stops if anything personal is found.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(tr -d ' \r\n' < "$ROOT/VERSION")
NAME="playleague-source-$VERSION"
[ -f "$ROOT/third_party/kepyur/native/CMakeLists.txt" ] || { echo "kepyur missing: git submodule update --init --recursive" >&2; exit 1; }
# the Play RX export, early feasibility tests and working notes: not part of Play League
PRIVATE='^(public-rx/|pi/|tools/hdz90/|tools/(mac|pi)_feasibility\.cpp$|mac/(CMakeLists\.txt|README\.txt|run\.sh)$|mac/.*\.command$|scripts/(export-rx|check-rx-export)\.js$|scripts/(test-rx-export|make-mac-bundle|make-pi-bundle)\.sh$)'
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
B="$W/$NAME"
mkdir -p "$B"
# the files git knows (or would add) as they are on disk now, so nothing ignored or left lying about gets in
(cd "$ROOT" && git ls-files -z --cached --others --exclude-standard | grep -zvE "$PRIVATE" | grep -zvx 'third_party/kepyur' |
  while IFS= read -r -d '' f; do if [ -e "$f" ]; then printf '%s\0' "$f"; fi; done | tar --null -T - -cf -) | tar -C "$B" -xf -
# Unix line endings for scripts and what Linux and macOS read; Windows' own scripts keep CRLF
find "$B" -type f \( -name '*.sh' -o -name '*.in' -o -name '*.rules' -o -name '*.conf' -o -name '*.service' -o -name '*.desktop' -o -name '*.md' -o -name '*.txt' -o -name VERSION -o -name LICENSE \) -exec sed -i 's/\r$//' {} +
find "$B" -name '*.sh' -exec chmod +x {} +

# nothing personal: home folders, mail addresses, addresses of a home network, keys
BAD=$(grep -rnIE 'C:[\\/]+Users[\\/]|/(home|Users)/[a-z]+/|[A-Za-z0-9._-]+@(gmail|outlook|hotmail|icloud|yahoo)\.|192\.168\.50\.|BEGIN [A-Z ]*PRIVATE KEY|gh[pousr]_[A-Za-z0-9]{20}' "$B" \
  --exclude-dir=patches | grep -vE '/Users/you/|/home/you/' || true)
WHO=$(git -C "$ROOT" config user.email 2>/dev/null || true)
[ -n "${PERSONAL:-}" ] && BAD="$BAD$(grep -rnIiwE "$PERSONAL" "$B" || true)"   # e.g. PERSONAL='firstname|surname'
[ -n "$WHO" ] && BAD="$BAD$(grep -rnIF "$WHO" "$B" || true)"
if [ -n "$BAD" ]; then
  echo "personal data in the source (nothing was packed):" >&2
  echo "$BAD" | sed "s#^$B/##" | cut -c1-200 >&2
  exit 1
fi
rm -rf "$ROOT/build/public-tree"
mkdir -p "$ROOT/build"
cp -R "$B" "$ROOT/build/public-tree"

# kepyur as checked out (patched), without git data, the Android app, builds, recordings or its lab pictures
mkdir -p "$B/third_party"
tar -C "$ROOT/third_party" --exclude=.git --exclude='kepyur/android' --exclude='*/build' --exclude='*.cs16' \
  --exclude='autom4te.cache' --exclude='wifi-sdr/evidence' -cf - kepyur | tar -C "$B/third_party" -xf -
mkdir -p "$ROOT/dist"
tar -C "$W" --owner=0 --group=0 --numeric-owner -czf "$ROOT/dist/$NAME.tar.gz" "$NAME"
echo "built $ROOT/dist/$NAME.tar.gz ($(du -h "$ROOT/dist/$NAME.tar.gz" | cut -f1))"
