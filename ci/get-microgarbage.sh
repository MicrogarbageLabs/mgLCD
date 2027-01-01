#!/usr/bin/env bash
# ci/get-microgarbage.sh [DIR] -- Microgarbage OS's pinned release packages,
# for Linux and Windows, into DIR (default: deps): DIR/microgarbage-linux-x86_64/
# and DIR/microgarbage-windows-x86_64/, checked against the SHA-256s below. mgLCD takes the link's protocol from
# them, gfx/display_link.h, and the display it draws on: the same code that
# the board runs.
#
# MICROGARBAGE_VERSION picks another release, whose checksums aren't known here.
# MICROGARBAGE_DIR takes it from a checkout instead, built first with
#   hxide build release -t linux && hxide build release -t windows
# for a change to the protocol that no release has yet.
set -euo pipefail

pinned=v0.8.0
sums='0e2e826a99f608e6defe97e7e52db768239a6afe9a8180b4c4229392cb40e045  microgarbage-linux-x86_64.tar.gz
3526f2f4109817064491c79af952bd471fdebed062ff06dc2cdb55de0989319b  microgarbage-windows-x86_64.zip'

ver=${MICROGARBAGE_VERSION:-$pinned}
dir=${1:-deps}

if [ -n "${MICROGARBAGE_DIR:-}" ]; then
    for p in linux windows; do
        to=$dir/microgarbage-$p-x86_64
        rm -rf "$to" && mkdir -p "$to"
        cp -r "$MICROGARBAGE_DIR/include" "$to/"
        cp "$MICROGARBAGE_DIR/dist/$p/release/libmicrogarbage.a" "$to/"
    done
    ver="from $MICROGARBAGE_DIR"
else
    url=https://github.com/MicrogarbageLabs/MicrogarbageOS/releases/download/$ver
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    for name in microgarbage-linux-x86_64.tar.gz microgarbage-windows-x86_64.zip; do
        curl -sSfL --retry 3 -o "$tmp/$name" "$url/$name"
    done
    if [ "$ver" = "$pinned" ]; then (cd "$tmp" && echo "$sums" | sha256sum -c --quiet -); fi
    mkdir -p "$dir"
    tar xzf "$tmp/microgarbage-linux-x86_64.tar.gz" -C "$dir" --overwrite
    unzip -qo "$tmp/microgarbage-windows-x86_64.zip" -d "$dir"
fi
grep -q LINK_TEXT_WELCOME "$dir/microgarbage-linux-x86_64/include/gfx/display_link.h" 2>/dev/null ||
    { echo "Microgarbage OS $ver is too old for mgLCD: it has no character LCDs" >&2; exit 1; }
echo "Microgarbage OS $ver in $dir"
