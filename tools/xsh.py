#!/usr/bin/env python3
"""List and export entries of an EA SHPX image sheet (.xsh) as PNG.

Usage:
  xsh.py list FILE
  xsh.py export FILE OUTDIR [NAME]    (all entries, or just NAME)

Only 8-bit indexed entries (code 0x7b) are decoded.
ponytail: needs Pillow; swizzled entries with a non-power-of-two short side are skipped.
"""
import os
import re
import struct
import sys

from PIL import Image


NAME_RE = re.compile(rb"\0*p\0\0\0([\x21-\x7e]+)\0")


def entries(d):
    if d[:4] != b"SHPX":
        raise SystemExit("not an SHPX file")
    size, count = struct.unpack("<II", d[4:12])
    if size != len(d):
        raise SystemExit("size field does not match the file length")
    out = []
    for i in range(count):
        short, off = d[16 + 8 * i:20 + 8 * i].decode("latin-1"), struct.unpack("<I", d[20 + 8 * i:24 + 8 * i])[0]
        out.append([short, off])
    # each entry's data is followed by an attachment text, NULs, 0x70 as u32 and the full name
    marker = b"runtime texture management"
    for e in out:
        i = d.find(marker, e[1])
        m = NAME_RE.match(d, i + len(marker)) if i >= 0 else None
        if m:
            e[0] = m.group(1).decode("latin-1")
    return [(n, o) for n, o in out]


def morton(x, y, bits):
    r = 0
    for i in range(bits):
        r |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1)
    return r


def decode(d, off):
    """Return (w, h, RGBA Image) for the entry at off, or (w, h, None) if unsupported."""
    code = d[off]
    block = int.from_bytes(d[off + 1:off + 4], "little")
    w, h = struct.unpack("<HH", d[off + 4:off + 8])
    pal_at = off + block
    m = min(w, h)
    swizzled = d[off + 13] & 0x20  # inferred: set in shared.xsh, clear in the HUD sheets
    if code != 0x7b or d[pal_at] != 0x2a or (swizzled and m & (m - 1)):
        return w, h, None
    px, pal = d[off + 16:off + 16 + w * h], d[pal_at + 16:pal_at + 16 + 1024]
    bits = m.bit_length() - 1
    im = Image.new("RGBA", (w, h))
    for y in range(h):
        for x in range(w):
            if swizzled:
                tile = x // m if w >= h else y // m
                p = px[morton(x % m, y % m, bits) + tile * m * m]
            else:
                p = px[y * w + x]
            b, g, r, a = pal[p * 4:p * 4 + 4]  # palette is B,G,R,A (the Australian flag is blue only this way)
            im.putpixel((x, y), (r, g, b, a))
    return w, h, im


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("list", "export"):
        raise SystemExit(__doc__)
    d = open(sys.argv[2], "rb").read()
    for name, off in entries(d):
        if sys.argv[1] == "list":
            w, h = struct.unpack("<HH", d[off + 4:off + 8])
            print(f"{name}\t{off}\t{w}x{h}\tcode 0x{d[off]:02x}")
            continue
        if len(sys.argv) > 4 and name != sys.argv[4]:
            continue
        w, h, im = decode(d, off)
        if im is None:
            print("skipped", name, f"{w}x{h}")
            continue
        path = os.path.join(sys.argv[3], name + ".png")
        os.makedirs(sys.argv[3], exist_ok=True)
        im.save(path)
        print("wrote", path)


if __name__ == "__main__":
    main()
