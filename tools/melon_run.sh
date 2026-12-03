#!/bin/sh
# Run dsi/oot.nds in melonDS (DSi mode, GDB stub on 3333) and print the game's
# RAM log (g_dsi_log) plus where the ARM9 is. Usage: tools/melon_run.sh [seconds]
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WAIT=${1:-30}
GDB=/opt/devkitpro/devkitARM/bin/arm-none-eabi-gdb
pkill -9 -f melonDS 2>/dev/null
sleep 1
open -g -n -a /Applications/melonDS.app --stdout "$ROOT/dsi/build/melon.log" --stderr "$ROOT/dsi/build/melon.log" --args "$ROOT/dsi/oot.nds"
sleep "$WAIT"
gtimeout 60 "$GDB" -q -batch -ex "set remotetimeout 20" -ex "target remote localhost:3333" \
  -ex 'printf "%s", (char*)&g_dsi_log' -ex "info registers pc lr" -ex "bt 8" -ex "detach" \
  "$ROOT/dsi/oot.elf" 2>&1 | grep -v "^warning"
