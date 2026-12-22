#!/usr/bin/env python3
"""mkovlstatics.py ELF MAP ROM_SYMBOLS OUT: initial .data and the .bss range of every overlay, for dsi/src/dsi_ovl.c.

The DSi version of game/tools/gen_overlay_statics.py: on the N64 loading an overlay copies its .data from ROM and
zeroes its .bss. The linker keeps an overlay's objects together, so the ranges come from the link map and the data
from the ELF; the file goes into NitroFS, so it costs no RAM. Little-endian u32: count, then per overlay (sorted by
ROM start) ROM start, data address, data size, bss address, bss size, file offset; then the data."""
import re, struct, sys

elf_path, map_path, rom_path, out_path = sys.argv[1:5]
rom = {n: int(a, 16) for n, a in re.findall(r"^_(ovl_\w+)SegmentRomStart = (0x[0-9a-fA-F]+);", open(rom_path).read(), re.M)}
elf = open(elf_path, "rb").read()
phoff, phsize, phnum = struct.unpack_from("<I", elf, 28)[0], *struct.unpack_from("<HH", elf, 42)
loads = [struct.unpack_from("<8I", elf, phoff + i * phsize) for i in range(phnum)]


def read(addr, size):
    for typ, off, vaddr, _, filesz, _, _, _ in loads:
        if typ == 1 and vaddr <= addr and addr + size <= vaddr + filesz:
            return elf[off + addr - vaddr:off + addr - vaddr + size]
    sys.exit("mkovlstatics: %08x+%x is not in the ELF" % (addr, size))


text = open(map_path).read()
text = text[text.index("Linker script and memory map"):]
found = {}
for sec, addr, size, ovl in re.findall(
        r"^ \.(data|bss)\S*\s+0x([0-9a-f]+)\s+0x([0-9a-f]+) \S+/src/overlays/\w+/(ovl_\w+)/\S+\.o$", text, re.M):
    if int(size, 16) and int(addr, 16):
        found.setdefault(ovl, {"data": [], "bss": []})[sec].append((int(addr, 16), int(size, 16)))
table, used = [], []
for ovl, secs in found.items():
    if ovl not in rom:
        continue
    row = [rom[ovl]]
    for sec in ("data", "bss"):
        parts = secs[sec]
        lo = min((a for a, _ in parts), default=0)
        hi = max((a + n for a, n in parts), default=0)
        row += [lo, hi - lo]
        if parts:
            used.append((lo, hi, ovl))
    table.append(row)
used.sort()
for a, b in zip(used, used[1:]):
    if b[0] < a[1]:
        sys.exit("mkovlstatics: %s and %s overlap" % (a[2], b[2]))
table.sort()
off, blob = 4 + 24 * len(table), b""
out = struct.pack("<I", len(table))
for row in table:
    out += struct.pack("<6I", *row, off + len(blob))
    blob += read(row[1], row[2]) if row[2] else b""
open(out_path, "wb").write(out + blob)
