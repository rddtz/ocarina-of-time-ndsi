#!/bin/sh
# Check the DSi build environment. Prints OK <item> per item, or
# MISSING <item> for the first missing one and exits 1.

fail() { echo "MISSING $1"; exit 1; }
ok() { echo "OK $1"; }

[ -n "$DEVKITPRO" ] && [ -d "$DEVKITPRO" ] || fail DEVKITPRO
ok DEVKITPRO
[ -n "$DEVKITARM" ] && [ -d "$DEVKITARM" ] || fail DEVKITARM
ok DEVKITARM
[ -x "$DEVKITARM/bin/arm-none-eabi-gcc" ] || fail arm-none-eabi-gcc
ok "arm-none-eabi-gcc $("$DEVKITARM/bin/arm-none-eabi-gcc" -dumpversion)"
[ -x "$DEVKITPRO/tools/bin/ndstool" ] || command -v ndstool >/dev/null || fail ndstool
ok ndstool
[ -f "$DEVKITPRO/libnds/include/nds.h" ] || fail libnds
ok libnds
[ -f "$DEVKITPRO/libnds/include/fat.h" ] || fail libfat
ok libfat
if command -v melonDS >/dev/null || [ -d /Applications/melonDS.app ]; then
    ok melonDS
else
    fail melonDS
fi
exit 0
