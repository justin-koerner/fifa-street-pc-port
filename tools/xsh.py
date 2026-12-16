#!/usr/bin/env python3
"""List and export entries of an EA SHPX image sheet (.xsh) as PNG.

Usage:
  xsh.py list FILE
  xsh.py export FILE OUTDIR [NAME]    (all entries, or just NAME)

Entry code -> D3D format (engine table xsh_entry_d3d_format 0x194750, swizzled / linear): 0x60 DXT1, 0x61 DXT3,
0x62 DXT5, 0x64 A8, 0x65 A8L8, 0x68 YUY2, 0x6d A4R4G4B4, 0x78 R5G6B5, 0x7b P8, 0x7d A8R8G8B8, 0x7e A1R5G5B5.
Decoded: the five the disc uses: 0x7b 8-bit indexed with a BGRA palette, 0x7d A8R8G8B8, 0x60 DXT1, 0x61 DXT3
(sheets) and 0x64 A8 (font atlases, white with the byte as alpha). Byte 13 bit 0x20 = swizzled (Morton order, square tiles
along the long side).
ponytail: needs Pillow; swizzled entries with a non-power-of-two short side are skipped.
"""
import os
import re
import struct
import sys

from PIL import Image, ImageChops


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
    swizzled = d[off + 13] & 0x20  # the engine's bit 0x2000 of the word at +12 (xsh_entry_d3d_format)
    if code in (0x60, 0x61):  # DXT1 / DXT3: 4x4 blocks of 8 / 16 bytes, never swizzled
        n = (w + 3) // 4 * ((h + 3) // 4) * (8 if code == 0x60 else 16)
        return w, h, Image.frombuffer("RGBA", (w, h), d[off + 16:off + 16 + n], "bcn", 1 if code == 0x60 else 2)
    if swizzled and m & (m - 1):
        return w, h, None
    bits = m.bit_length() - 1
    if code in (0x7d, 0x64):  # A8R8G8B8 stored B, G, R, A; A8 one alpha byte
        bpp = 4 if code == 0x7d else 1
        px, im = d[off + 16:off + 16 + bpp * w * h], Image.new("RGBA", (w, h))
        for y in range(h):
            for x in range(w):
                i = morton(x % m, y % m, bits) + (x // m if w >= h else y // m) * m * m if swizzled else y * w + x
                b, g, r, a = px[4 * i:4 * i + 4] if bpp == 4 else (255, 255, 255, px[i])
                im.putpixel((x, y), (r, g, b, a))
        return w, h, im
    if code != 0x7b or d[pal_at] != 0x2a:
        return w, h, None
    px, pal = d[off + 16:off + 16 + w * h], d[pal_at + 16:pal_at + 16 + 1024]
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


def encode(d, off, im):
    """d with the 8-bit entry at off replaced by the RGBA image im (same size, palette of its own colours)."""
    w, h = struct.unpack("<HH", d[off + 4:off + 8])
    pal_at = off + int.from_bytes(d[off + 1:off + 4], "little")
    m = min(w, h)
    swizzled = d[off + 13] & 0x20
    if d[off] != 0x7b or d[pal_at] != 0x2a or im.size != (w, h) or (swizzled and m & (m - 1)):
        raise SystemExit(f"entry at {off}: cannot write a {im.size} image there")
    q = im.convert("RGBA").quantize(256, method=Image.Quantize.FASTOCTREE)
    rgba = q.getpalette("RGBA") + [0] * 1024
    pal = bytes(c for i in range(256) for c in (rgba[4 * i + 2], rgba[4 * i + 1], rgba[4 * i], rgba[4 * i + 3]))
    px = bytearray(w * h)
    bits = m.bit_length() - 1
    for y in range(h):
        for x in range(w):
            tile = x // m if w >= h else y // m
            px[morton(x % m, y % m, bits) + tile * m * m if swizzled else y * w + x] = q.getpixel((x, y))
    out = bytearray(d)
    out[off + 16:off + 16 + w * h] = px
    out[pal_at + 16:pal_at + 16 + 1024] = pal
    return bytes(out)


def paste_opaque(d, off, left, top, patch):
    """Insert a rectangular RGB drawing into an opaque swizzled sheet without changing its palette."""
    w, h = struct.unpack_from("<HH", d, off + 4)
    pal = off + int.from_bytes(d[off + 1:off + 4], "little")
    colours = d[pal + 16:pal + 1040]
    if (d[off] != 0x7b or d[pal] != 0x2a or not d[off + 13] & 0x20 or h & (h - 1)
            or w < h or w % h or colours[3::4] != b"\xff" * 256 or patch.mode != "RGB"
            or left < 0 or top < 0 or left + patch.width > w or top + patch.height > h):
        raise SystemExit(f"entry at {off}: cannot insert opaque drawing")
    palette = Image.new("P", (1, 1))
    palette.putpalette(bytes(colours[i + c] for i in range(0, 1024, 4) for c in (2, 1, 0)))
    pixels = patch.quantize(palette=palette, dither=Image.Dither.NONE).load()
    bits = h.bit_length() - 1
    columns = [morton(x % h, 0, bits) + (x // h) * h * h for x in range(left, left + patch.width)]
    out = bytearray(d)
    for y in range(patch.height):
        row = off + 16 + morton(0, top + y, bits)
        for x, column in enumerate(columns):
            out[row + column] = pixels[x, y]
    return bytes(out)


def repaint(d, off, im):
    """d with the pixels where im differs from the entry's current picture set to the nearest palette colour;
    the palette and every other pixel stay as they are."""
    w, h, old = decode(d, off)
    if old is None or im.size != (w, h):
        raise SystemExit(f"entry at {off}: cannot repaint it with a {im.size} image")
    pal_at = off + int.from_bytes(d[off + 1:off + 4], "little")
    pal = d[pal_at + 16:pal_at + 16 + 1024]
    colours = [(pal[4 * i + 2], pal[4 * i + 1], pal[4 * i], pal[4 * i + 3]) for i in range(256)]
    m = min(w, h)
    bits, swizzled = m.bit_length() - 1, d[off + 13] & 0x20
    out = bytearray(d)
    boxes = [b.getbbox() for b in ImageChops.difference(old, im.convert("RGBA")).split()]  # RGBA getbbox looks at alpha only
    boxes = [b for b in boxes if b] or [(0, 0, 0, 0)]
    box = (min(b[0] for b in boxes), min(b[1] for b in boxes), max(b[2] for b in boxes), max(b[3] for b in boxes))
    for y in range(box[1], box[3]):
        for x in range(box[0], box[2]):
            c = im.getpixel((x, y))
            if c != old.getpixel((x, y)):
                tile = x // m if w >= h else y // m
                i = morton(x % m, y % m, bits) + tile * m * m if swizzled else y * w + x
                out[off + 16 + i] = min(range(256), key=lambda k: sum((a - b) ** 2 for a, b in zip(colours[k], c)))
    return bytes(out)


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
