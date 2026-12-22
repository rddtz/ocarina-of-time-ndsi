#!/usr/bin/env python3
"""Build the DS sound file (AUDIO_HW=1): every sample of the N64 sound banks as DS hardware IMA-ADPCM.

The soundfonts of the N64 build's ROM name the samples; tools/dssnd.c converts them. The ROM is only read.
The game looks a sample up by its ROM address (dsi/src/dsi_audio_hw.c).

File (little endian): "DSND", count, then per sample, sorted by ROM address and end:
  u32 rom address, u32 end (N64 samples), 2 x { u32 file offset, u32 bytes, u32 loop word (0 = one shot), u32 rate ratio 16.16 }
(copy 0 = full rate, copy 1 = half rate), then the data, 32-byte aligned (the ARM9's cache line).

Usage: tools/mksnd.py DSSND OUT [-j N]
"""
import argparse
import concurrent.futures as cf
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkvrom import N64_BUILD, VERSION, n64_symbols  # noqa: E402

ROM = os.path.join(N64_BUILD, f"oot-{VERSION}.z64")
CODEC_ADPCM, CODEC_SMALL_ADPCM = 0, 3


def samples(rom, syms):
    """(ROM address, end) -> (codec, loop start, loop end, looped, book address), from all soundfonts. The end is in
    the key because one address has two headers: font 37 reads the first bytes of bank 0 as a longer sample."""
    def u32(o):
        return struct.unpack_from(">I", rom, o)[0]

    def table(name):
        o = syms[name] - syms["_codeSegmentStart"] + syms["_codeSegmentRomStart"]
        n = struct.unpack_from(">h", rom, o)[0]
        return [struct.unpack_from(">IIbbhhh", rom, o + 16 + 16 * i) for i in range(n)]

    fonts, banks = table("gSoundFontTable"), table("gSampleBankTable")
    font_base, bank_base = syms["_AudiobankSegmentRomStart"], syms["_AudiotableSegmentRomStart"]
    out = {}

    def add(font, off, bank_ids):
        if off == 0:
            return
        word, addr, loop, book = struct.unpack_from(">IIII", rom, font + off)
        codec, medium = word >> 28, word >> 26 & 3
        if word & 0xFFFFFF == 0:
            return
        bank = banks[bank_ids[medium]]
        if bank[1] == 0:  # an alias: its address field is the real bank's index
            bank = banks[bank[0]]
        start, end, count = struct.unpack_from(">IIi", rom, font + loop)
        if codec not in (CODEC_ADPCM, CODEC_SMALL_ADPCM):
            sys.exit(f"mksnd: sample at {addr:#x}: codec {codec} not supported")
        val = (codec, start, end, int(count != 0), font + book)
        key = (bank_base + bank[0] + addr, end)
        if out.setdefault(key, val)[:4] != val[:4]:
            sys.exit(f"mksnd: sample {key} has two different headers")

    for rom_off, _size, _medium, _policy, bank_ids, counts, nsfx in fonts:
        font = font_base + rom_off
        ids = (bank_ids >> 8 & 0xFF, bank_ids & 0xFF)
        ninst, ndrum = min(counts >> 8 & 0xFF, 126), counts & 0xFF
        drums, sfx = u32(font), u32(font + 4)
        for i in range(ndrum if drums else 0):
            d = u32(font + drums + 4 * i)
            if d:
                add(font, u32(font + d + 4), ids)
        for i in range((nsfx & 0xFFFF) if sfx else 0):
            add(font, u32(font + sfx + 8 * i), ids)
        for i in range(ninst):
            p = u32(font + 8 + 4 * i)
            if p:
                lo, hi = rom[font + p + 1], rom[font + p + 2]
                for k, used in enumerate((lo != 0, True, hi != 0x7F)):
                    if used:
                        add(font, u32(font + p + 8 + 8 * k), ids)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tool")
    ap.add_argument("out")
    ap.add_argument("-j", type=int, default=os.cpu_count())
    args = ap.parse_args()
    rom = open(ROM, "rb").read()
    smp = sorted(samples(rom, n64_symbols()).items())
    # longest first over the workers, results back in address order
    order = sorted(range(len(smp)), key=lambda i: -smp[i][1][2])

    def convert(i):
        (addr, _), (codec, start, end, looped, book) = smp[i]
        r = subprocess.run([args.tool, ROM], input=f"{codec} {addr} {start} {end} {looped} {book}\n".encode(),
                           capture_output=True)
        if r.returncode:
            raise RuntimeError(r.stderr.decode())
        copies, p = [], 0
        for _ in range(2):
            n, loop, ratio = struct.unpack_from("<III", r.stdout, p)
            copies.append((r.stdout[p + 12:p + 12 + n], loop, ratio))
            p += 12 + n
        return copies, [float(x) for x in r.stderr.decode().split()[1::2]]

    with cf.ThreadPoolExecutor(args.j) as ex:
        done = dict(zip(order, ex.map(convert, order)))
    pos = 8 + 40 * len(smp)
    index, data = b"", []
    for i, (key, _) in enumerate(smp):
        index += struct.pack("<II", *key)
        for blob, loop, ratio in done[i][0]:
            pad = -pos % 32
            data.append(b"\0" * pad + blob)
            pos += pad
            index += struct.pack("<IIII", pos, len(blob), loop, ratio)
            pos += len(blob)
    tmp = args.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(b"DSND" + struct.pack("<I", len(smp)) + index + b"".join(data))
    os.replace(tmp, args.out)
    snr = sorted(done[i][1][0] for i in done)
    size = [sum(len(done[i][0][k][0]) for i in done) for k in range(2)]
    print(f"wrote {args.out}: {len(smp)} samples, {size[0]} + {size[1]} (half rate) bytes; "
          f"IMA SNR dB: worst {snr[0]}, median {snr[len(snr) // 2]}")


if __name__ == "__main__":
    main()
