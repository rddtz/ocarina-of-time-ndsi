#!/bin/sh
# Run this tree's dsi/oot.nds in melonDS, capture the window after each delay, then quit.
# Usage: melon_cap.sh OUTPREFIX DELAY [DELAY...]   -> OUTPREFIX-1-top.png, OUTPREFIX-1-full.png, ...
# Serialized with a lock: several worktrees/agents may share the one melonDS window. Captures only the
# melonDS window (never the desktop); delete the PNGs after reading them.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOCK=${MELON_LOCK:-/tmp/oot-ndsi-melon.lock}
OUT=$1; shift
BIN="$ROOT/dsi/build/melon_winid"
[ -x "$BIN" ] || swiftc -O -o "$BIN" "$ROOT/tools/melon_winid.swift" || exit 1
n=0
until mkdir "$LOCK" 2>/dev/null; do
  n=$((n + 1)); [ $n -gt 600 ] && { echo "melon lock busy for 10 min"; exit 1; }; sleep 1
done
trap 'pkill -9 -f "MacOS/melonDS" 2>/dev/null; rmdir "$LOCK"' EXIT
pkill -9 -f "MacOS/melonDS" 2>/dev/null; sleep 1
open -g -n -a /Applications/melonDS.app --stdout "$ROOT/dsi/build/melon.log" --stderr "$ROOT/dsi/build/melon.log" --args "$ROOT/dsi/oot.nds"
i=0; prev=0
for d in "$@"; do
  i=$((i + 1)); sleep $((d - prev)); prev=$d
  ID=$("$BIN"); [ -n "$ID" ] || { echo "no melonDS window"; exit 1; }
  F="$OUT-$i-full.png"; T="$OUT-$i-top.png"
  gtimeout 20 screencapture -x -o -l "$ID" "$F" || exit 1
  H=$(sips -g pixelHeight "$F" | awk '/pixelHeight/{print $2}'); W=$(sips -g pixelWidth "$F" | awk '/pixelWidth/{print $2}')
  SH=$(( (H - 56) / 2 )); SW=$(( SH * 4 / 3 ))
  cp "$F" "$T"; sips -c $SH $SW --cropOffset 56 $(( (W - SW) / 2 )) "$T" >/dev/null && sips -Z 768 "$T" >/dev/null
  sips -Z 800 "$F" >/dev/null
  echo "$T $F"
done
