#!/usr/bin/env python3
"""PNG (RGB/RGBA, 8-bit, non-interlaced) -> 32x32 4bpp BMP for ndstool -b (palette entry 0 = transparent).
Usage: mkicon.py in.png out.bmp   (stdlib only)"""
import struct, sys, zlib

def read_png(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n'
    pos, idat, w = 8, b'', 0
    while pos < len(d):
        n, t = struct.unpack('>I4s', d[pos:pos + 8])
        c = d[pos + 8:pos + 8 + n]
        if t == b'IHDR':
            w, h, bd, ct, _, _, il = struct.unpack('>IIBBBBB', c)
            assert bd == 8 and ct in (2, 6) and il == 0, 'only 8-bit RGB/RGBA non-interlaced'
            bpp = 4 if ct == 6 else 3
        elif t == b'IDAT':
            idat += c
        pos += 12 + n
    raw, stride = zlib.decompress(idat), w * bpp
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[i], bytearray(raw[i + 1:i + 1 + stride]); i += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b, c = prev[x], prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([tuple(line[x * bpp:x * bpp + 3]) + ((line[x * bpp + 3],) if bpp == 4 else (255,)) for x in range(w)])
        prev = line
    return w, h, rows

def resize(w, h, rows, n=32):  # area average
    out = []
    for y in range(n):
        r = []
        for x in range(n):
            x0, x1, y0, y1 = x * w // n, (x + 1) * w // n, y * h // n, (y + 1) * h // n
            px = [rows[j][i] for j in range(y0, max(y1, y0 + 1)) for i in range(x0, max(x1, x0 + 1))]
            r.append(tuple(sum(p[k] for p in px) // len(px) for k in range(4)))
        out.append(r)
    return out

def quantize(px, k=15):  # median cut over opaque pixels
    boxes = [[p[:3] for row in px for p in row if p[3] >= 128]]
    while len(boxes) < k:
        boxes.sort(key=lambda b: max(max(c[i] for c in b) - min(c[i] for c in b) for i in range(3)) if len(b) > 1 else -1)
        b = boxes.pop()
        if len(b) < 2: boxes.append(b); break
        ch = max(range(3), key=lambda i: max(c[i] for c in b) - min(c[i] for c in b))
        b.sort(key=lambda c: c[ch]); boxes += [b[:len(b) // 2], b[len(b) // 2:]]
    return [tuple(sum(c[i] for c in b) // len(b) for i in range(3)) for b in boxes if b]

def main():
    w, h, rows = read_png(sys.argv[1])
    px = resize(w, h, rows)
    pal = [(255, 0, 255)] + quantize(px)  # 0: transparent key
    pal += [(0, 0, 0)] * (16 - len(pal))
    def idx(p):
        if p[3] < 128: return 0
        return 1 + min(range(len(pal) - 1), key=lambda i: sum((p[c] - pal[i + 1][c]) ** 2 for c in range(3)))
    data = bytearray()
    for y in range(31, -1, -1):  # BMP rows bottom-up
        for x in range(0, 32, 2):
            data.append(idx(px[y][x]) << 4 | idx(px[y][x + 1]))
    paldata = b''.join(bytes((b, g, r, 0)) for r, g, b in pal)
    off = 14 + 40 + len(paldata)
    hdr = b'BM' + struct.pack('<IHHI', off + len(data), 0, 0, off)
    info = struct.pack('<IiiHHIIiiII', 40, 32, 32, 1, 4, 0, len(data), 2835, 2835, 16, 16)
    open(sys.argv[2], 'wb').write(hdr + info + paldata + data)

main()
