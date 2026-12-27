#!/usr/bin/env bash
# A git checkout: fetch kepyur and the parts of it Play League builds with, and apply patches/. (The release's source
# archive has all this in it already.) Smaller than clone --recursive, which also downloads ten reference Wi-Fi drivers.
set -euo pipefail
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.autocrlf GIT_CONFIG_VALUE_0=false   # Unix line endings, on Windows too: the patches need them
cd "$(dirname "$0")/.."
P="$PWD/patches"
sub() { git -C "$1" submodule update --init --quiet "${@:2}"; }
K=third_party/kepyur
[ -e "$K/native/dsp/hdz" ] && { echo "$K has the patches already"; exit 0; }
sub . "$K"
sub "$K" third_party/libusb third_party/wifi-sdr
W="$K/third_party/wifi-sdr"
git -C "$W" fetch -q origin 9433c1fcd2052e2ec57e22eac63f133aed3b8262   # see patches/README.md
git -C "$W" checkout -q FETCH_HEAD
sub "$W" external/devourer
git -C "$K" apply --whitespace=nowarn "$P"/kepyur-00*.patch
git -C "$W" apply --whitespace=nowarn "$P"/wifi-sdr-00*.patch
git -C "$W/external/devourer" apply --whitespace=nowarn "$P"/devourer-00*.patch
git -C "$K/third_party/libusb" apply --whitespace=nowarn "$P"/libusb-0001-winusb-raw-io.patch
echo "kepyur ready"
