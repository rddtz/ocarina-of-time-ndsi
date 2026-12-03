#!/bin/sh
# Run dsi/oot.nds in melonDS for N seconds, then capture only the melonDS window
# (never the whole desktop) and crop the bottom screen. Usage: melon_shot.sh SECONDS OUT.png
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WAIT=${1:-20}; OUT=${2:-/tmp/melon_shot.png}
BIN="$ROOT/dsi/build/melon_winid"
[ -x "$BIN" ] || swiftc -O -o "$BIN" "$ROOT/tools/melon_winid.swift" || exit 1
pkill -9 -f melonDS 2>/dev/null; sleep 1
open -g -n -a /Applications/melonDS.app --stdout "$ROOT/dsi/build/melon.log" --stderr "$ROOT/dsi/build/melon.log" --args "$ROOT/dsi/oot.nds"
sleep "$WAIT"
ID=$("$BIN"); [ -n "$ID" ] || { echo "no melonDS window"; exit 1; }
gtimeout 20 screencapture -x -o -l "$ID" "$OUT" || exit 1
H=$(sips -g pixelHeight "$OUT" | awk '/pixelHeight/{print $2}')
sips -c $((H / 2)) 1400 --cropOffset $((H / 2)) 750 "$OUT" >/dev/null 2>&1
sips -Z 900 "$OUT" >/dev/null 2>&1
echo "$OUT"
