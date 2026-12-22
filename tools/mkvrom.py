#!/usr/bin/env python3
"""Build the DSi "native VROM" image.

N64 semantics, ARM byte order: every asset segment the 3DS port serves natively
(port/src_gen/vrom_map.c) is compiled for ARM9 and linked at its N64 segment
address, so its internal pointers stay segmented. The binary goes to the
segment's VROM offset in a copy of the decompressed N64 ROM; everything else
(code, audio sequences, sample banks) keeps the ROM bytes.

Segment addresses are tagged with 0xF in the top nibble (0x06001234 ->
0xF6001234). The game only reads bits 24-27 (segment) and 0-23 (offset), so it
behaves as on N64, while the DSi can tell a segment reference from a RAM
pointer (0x02xxxxxx main RAM, 0x0Bxxxxxx DTCM) without guessing.

Each linked segment is checked against the N64 ELF: same size, and every
symbol at the same (tagged) address.

Usage: tools/mkvrom.py [-j N]   (run from anywhere; needs `make setup` + N64 build)
"""
import argparse
import concurrent.futures as cf
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = os.path.join(ROOT, "game")
VERSION = "ntsc-1.0"
N64_BUILD = os.path.join(GAME, "build", VERSION)
OUT = os.path.join(GAME, "build", "dsi")
OBJ_DIR = os.path.join(OUT, "assets_obj")
SEG_DIR = os.path.join(OUT, "segments")
IMAGE = os.path.join(OUT, "oot_dsi.vrom")

DKA = os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM")
CC = os.path.join(DKA, "bin", "arm-none-eabi-gcc")
LD = os.path.join(DKA, "bin", "arm-none-eabi-ld")
NM = os.path.join(DKA, "bin", "arm-none-eabi-nm")
OBJCOPY = os.path.join(DKA, "bin", "arm-none-eabi-objcopy")
N64_NM = shutil.which("mips-linux-gnu-nm") or "mips-linux-gnu-nm"

ARCH = ["-march=armv5te", "-mtune=arm946e-s", "-mthumb"]
# Mirrors GAME_DEFS/GAME_INC of game/Makefile.3ds plus its asset-object flags.
DEFS = ("-D__3DS__ -DCOMPILER_GCC -DNON_MATCHING -DAVOID_UB -DPLATFORM_N64=1 -DPLATFORM_GC=0 -DPLATFORM_IQUE=0 "
        "-DOOT_VERSION=NTSC_1_0 -DOOT_REVISION=0 -DOOT_REGION=REGION_US -DLIBULTRA_VERSION=LIBULTRA_VERSION_I "
        "-DLIBULTRA_PATCH=1 -DDEBUG_FEATURES=0 -DNDEBUG -DF3DEX_GBI_2 -D_LANGUAGE_C -DMML_VERSION=MML_VERSION_OOT "
        "-D_MIPS_SZINT=32 -D_MIPS_SZLONG=32 -D_MIPS_SZPTR=32").split()
ASSET_FLAGS = ["-std=gnu90", "-O2", "-fno-strict-aliasing", "-funsigned-char", "-Wno-implicit-function-declaration",
               "-Wno-builtin-declaration-mismatch", "-Wno-multichar", "-fno-toplevel-reorder",
               "-fno-zero-initialized-in-bss", "-Dconst=", "-fno-common"]


SEG_TAG = 0xF0000000


def tag(addr):
    """N64 segment address -> DSi tagged form; other addresses unchanged."""
    return addr | SEG_TAG if 0x01000000 <= addr < 0x10000000 else addr


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(" ".join(cmd[:3]) + " ...\n" + r.stderr[-2000:])
    return r.stdout


def includes():
    gcc_inc = run([CC] + ARCH + ["-print-file-name=include"]).strip()
    inc = ["-nostdinc", "-isystem", gcc_inc]
    for d in ["port/include", "port/src", "port/src/gfx", "port/src/gfx/PR", "include", "include/libc",
              "include/audio", "src", f"build/{VERSION}", ".", f"extracted/{VERSION}"]:
        inc.append("-I" + os.path.join(GAME, d))
    return inc


def native_segments(spec):
    """The 3DS port's native segments, plus every asset segment of the spec it left out (object_spot15_obj,
    object_syokudai, object_zo, ...: their data stayed big-endian, and the game crashed reading it)."""
    text = open(os.path.join(GAME, "port/src_gen/vrom_map.c")).read()
    segs = set(re.findall(r"\{ _(\w+?)SegmentRomStart,", text))
    for name in spec:
        if name.startswith(("object_", "gameplay_")) or name.endswith("_scene") or re.search(r"_room_\d+$", name):
            segs.add(name)
    return segs


def spec_segments():
    segs, cur = {}, None
    for line in open(os.path.join(N64_BUILD, "spec")):
        line = line.strip()
        if line.startswith("name "):
            cur = line.split('"')[1]
            segs[cur] = []
        elif line.startswith("include ") and cur:
            segs[cur].append(line.split('"')[1])
        elif line == "endseg":
            cur = None
    return segs


def n64_symbols():
    syms = {}
    for line in run([N64_NM, os.path.join(N64_BUILD, f"oot-{VERSION}.elf")]).splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    return syms


def source_for(obj):
    rel = obj[len(f"build/{VERSION}/"):-2]  # assets/.../x
    for base in (GAME, os.path.join(GAME, "extracted", VERSION), N64_BUILD):
        p = os.path.join(base, rel + ".c")
        if os.path.isfile(p):
            return p
    return None


def compile_one(src, obj, inc):
    if os.path.isfile(obj) and os.path.getmtime(obj) >= os.path.getmtime(src):
        return
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    run([CC] + ARCH + ASSET_FLAGS + DEFS + inc + ["-c", "-o", obj, src], cwd=GAME)


def defined_in(objs):
    out = set()
    for line in run([NM, "--defined-only"] + objs).splitlines():
        p = line.split()
        if len(p) == 3:
            out.add(p[2])
    return out


def link_segment(name, objs, syms):
    vram = tag(syms[f"_{name}SegmentStart"])
    size = syms[f"_{name}SegmentRomEnd"] - syms[f"_{name}SegmentRomStart"]
    undef = set()
    for line in run([NM, "-u"] + objs).splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "U":  # skips the "file.o:" headers nm prints for several files
            undef.add(p[1])
    undef -= defined_in(objs)
    missing = sorted(u for u in undef if u not in syms)
    if missing:
        return f"{name}: undefined {missing[:5]}"
    ld_path = os.path.join(SEG_DIR, name + ".ld")
    with open(ld_path, "w") as f:
        f.write("SECTIONS {\n  . = 0x%08X;\n  .seg : {\n" % vram)
        for kind in (".text*", ".data*", ".rodata*"):
            for o in objs:  # MIPS objects carry 16-byte section alignment: each file starts aligned
                f.write(f"    . = ALIGN(0x10);\n    \"{o}\" ({kind})\n")
            f.write("    . = ALIGN(0x10);\n")
        f.write("  }\n  /DISCARD/ : { *(.bss*) *(COMMON) *(.comment) *(.ARM*) *(.note*) }\n}\n")
        for u in sorted(undef):
            f.write("%s = 0x%08X;\n" % (u, tag(syms[u])))
    elf = os.path.join(SEG_DIR, name + ".elf")
    binf = os.path.join(SEG_DIR, name + ".bin")
    run([LD, "-T", ld_path, "--no-warn-rwx-segments", "-o", elf] + objs)
    run([OBJCOPY, "-O", "binary", "-j", ".seg", elf, binf])
    got = os.path.getsize(binf)
    # the N64 segment may end with alignment padding the ARM link does not emit
    if got > size or (size - got) >= 0x10:
        return f"{name}: size 0x{got:X} != N64 0x{size:X}"
    bad = 0
    for line in run([NM, "--defined-only", elf]).splitlines():
        p = line.split()
        if len(p) == 3 and p[2] in syms and p[1] in "dDtTrRbB" and int(p[0], 16) != tag(syms[p[2]]):
            bad += 1
    if bad:
        return f"{name}: {bad} symbols at a different address"
    return None


def fix_cut_lists(name, data, rom):
    """Lists the asset extraction cut short: the entries it missed are raw big-endian bytes in the segment.
    Paths, with their points: a boulder's in the Gerudo Training Ground (and an unused header of the castle
    courtyard). Cameras: those of the water in Gerudo Valley, the Desert Colossus, Hyrule Castle, Morpha's room."""
    data, paths, cams = bytearray(data), 0, 0
    for line in run([NM, "-S", "--defined-only", os.path.join(SEG_DIR, name + ".elf")]).splitlines():
        p = line.split()
        if len(p) != 4:
            continue
        at = (int(p[0], 16) & 0xFFFFFF) + int(p[1], 16)
        while p[3].endswith("_BgCamList") and at + 8 <= len(data):
            setting, rest = struct.unpack_from(">H6s", rom, at)
            if not 0 < setting < 0x42 or any(rest):
                break
            struct.pack_into("<H", data, at, setting)
            at, cams = at + 8, cams + 1
        while p[3].endswith("_PathList") and at + 8 <= len(data):
            count, pad, points = struct.unpack_from(">B3sI", rom, at)
            seg, off = points >> 24, points & 0xFFFFFF
            if not count or any(pad) or seg != 2 or off + 6 * count > len(data):
                break
            struct.pack_into("<B3xI", data, at, count, tag(points))
            struct.pack_into("<%dh" % (3 * count), data, off, *struct.unpack_from(">%dh" % (3 * count), rom, off))
            at, paths = at + 8, paths + 1
    if paths or cams:
        print(f"{name}: {paths} paths, {cams} cameras past the extracted lists")
    return bytes(data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=os.cpu_count())
    args = ap.parse_args()

    base_rom = os.path.join(N64_BUILD, f"oot-{VERSION}.z64")
    if not os.path.isfile(base_rom):
        sys.exit(f"missing {base_rom}: run make setup and the N64 build first")
    os.makedirs(SEG_DIR, exist_ok=True)

    syms = n64_symbols()
    spec = spec_segments()
    wanted = native_segments(spec)
    plan, kept = {}, []
    for name in sorted(wanted):
        objs = spec.get(name) or []
        srcs = [source_for(o) for o in objs] if objs else [None]
        if None in srcs:
            kept.append(name)
            continue
        plan[name] = [(s, os.path.join(OBJ_DIR, o[len(f"build/{VERSION}/"):])) for s, o in zip(srcs, objs)]
    print(f"segments: {len(plan)} native, {len(kept)} kept as ROM bytes {kept[:8]}")

    inc = includes()
    jobs = [(s, o) for pairs in plan.values() for s, o in pairs]
    with cf.ThreadPoolExecutor(args.j) as ex:
        errs = [f.exception() for f in [ex.submit(compile_one, s, o, inc) for s, o in jobs]]
    errs = [e for e in errs if e]
    if errs:
        sys.exit(f"{len(errs)} compile errors, first:\n{errs[0]}")
    print(f"compiled {len(jobs)} asset files")

    with cf.ThreadPoolExecutor(args.j) as ex:
        futs = {name: ex.submit(link_segment, name, [o for _, o in pairs], syms) for name, pairs in plan.items()}
    problems = [r for r in (f.result() for f in futs.values()) if r]
    for p in problems[:20]:
        print("FAIL", p)
    if problems:
        sys.exit(f"{len(problems)} segments failed")

    shutil.copyfile(base_rom, IMAGE + ".tmp")
    with open(IMAGE + ".tmp", "r+b") as img:
        rom = img.read()
        img.seek(0)
        # cartridge header (country code at 0x3E) from the user's own ROM: the N64 build defaults to region J
        with open(os.path.join(GAME, "baseroms", VERSION, "baserom.z64"), "rb") as orig:
            img.write(orig.read(0x40))
        for name in plan:
            data = open(os.path.join(SEG_DIR, name + ".bin"), "rb").read()
            start = syms[f"_{name}SegmentRomStart"]
            if name.endswith("_scene"):
                data = fix_cut_lists(name, data, rom[start:syms[f"_{name}SegmentRomEnd"]])
            img.seek(start)
            img.write(data)
    os.replace(IMAGE + ".tmp", IMAGE)
    print(f"wrote {IMAGE} ({os.path.getsize(IMAGE)} bytes), {len(plan)} segments native")


if __name__ == "__main__":
    main()
