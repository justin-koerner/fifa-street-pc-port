#!/usr/bin/env python3
"""Replace the Xbox button icons in the front-end and in-game movie archives with keyboard keys (ADR 0005).

Usage:
  pc_assets.py DATA_DIR      (rewrites DATA_DIR/aptanims/fe.viv and ig.viv in place; a second run changes nothing)

The keys are drawn here (own artwork, Windows Arial Bold) for the host keyboard mapping in src/runtime/input.c:
A = Space, B = E, X = Q, Y = R, Back = Esc, left trigger = Left Shift, right trigger = Left Ctrl,
left stick = W A S D, right stick = I J K L. The Xbox pad drawn into the loading banners and the
pick-sides screen becomes a neutral pad:
its logo is covered and the coloured face buttons are turned grey (maintainer's choice, 2026-12-15).
The trigger and stick icons come in language frames (L/G/S/I/V = left, R/D/H = right); German shares the
English frame, so every frame gets the same key and German shows Ctrl, not Strg.
"""
import os
import struct
import sys
import zlib

from PIL import Image, ImageDraw, ImageFont, ImageOps

import bigtool
import xsh

FONT = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts", "arialbd.ttf")
# menu icon movies: every image, the key in the top-left 22x22 of 32x32 like the originals
MENU = {"xbox_A": "space", "xbox_B": "E", "xbox_X": "Q", "xbox_Y": "R", "xbox_L1": "shift", "xbox_R1": "Ctrl"}
# loading-tip movies: (movie, image) -> key, the original's opaque box, CRC-32 of its pixels and palette (guard)
LOADING = {
    ("f_LOADING_i_0001", "9"): ("Q", (2, 1, 63, 63), 0x8d4c4b0c),
    ("f_LOADING_i_0002", "9"): ("Esc", (1, 1, 62, 63), 0x8cc65a72),
    ("f_LOADING_i_0003", "9"): ("shift", (2, 2, 54, 52), 0x168b9f35),
    ("f_LOADING_i_0003", "11"): ("shift", (2, 2, 54, 52), 0xefe7acb1),
    ("f_LOADING_i_0003", "13"): ("shift", (2, 2, 54, 52), 0xb68f51af),
    ("f_LOADING_i_0003", "15"): ("shift", (2, 2, 54, 52), 0xde826255),
    ("f_LOADING_i_0003", "17"): ("shift", (2, 2, 54, 52), 0x1012f973),
    ("f_LOADING_i_0004", "9"): ("E", (2, 1, 63, 63), 0x5a34f93d),
    ("f_LOADING_i_0005", "9"): ("IJKL", (0, 0, 64, 64), 0x45424fd6),
    ("f_LOADING_i_0005", "11"): ("IJKL", (0, 0, 64, 64), 0xa4b0b998),
    ("f_LOADING_i_0005", "13"): ("IJKL", (0, 0, 64, 64), 0xd12aafb9),
    ("f_LOADING_i_0008", "9"): ("WASD", (0, 0, 64, 64), 0x2a7064d9),
    ("f_LOADING_i_0008", "11"): ("WASD", (0, 0, 64, 64), 0x8baefea4),
    ("f_LOADING_i_0008", "13"): ("WASD", (0, 0, 64, 64), 0x2920c6ca),
    ("f_LOADING_i_0008", "15"): ("WASD", (0, 0, 64, 64), 0xd1a7bb3f),
    ("f_LOADING_i_0008", "17"): ("WASD", (0, 0, 64, 64), 0x5b9eba11),
    ("f_LOADING_i_0009", "9"): ("R", (2, 1, 63, 63), 0xe1a6c09a),
}

# pictures with the Xbox pad: (movie, image) -> pad, CRC-32 guard. Logo (x, y, r), face buttons X, Y, B, A (x, y)
# and their radius, measured in the pictures; the small pad sits at the same place in all seven tip banners
PADS = {"small": ((199.5, 135, 17), ((240.75, 138.25), (255.75, 124.25), (269.5, 138.75), (255.75, 153)), 8),
        "large": ((317.5, 177.5, 20), ((367.5, 178), (388.75, 165), (405, 182), (383.75, 195)), 10),
        "pick sides": ((38.3, 15.8, 6.5), ((53.3, 17), (58.8, 11.3), (64.5, 17), (58.8, 22.5)), 3.5)}
BANNERS = {("f_LOADING_i_0001", "1"): ("small", 0x0f45c57b), ("f_LOADING_i_0002", "1"): ("small", 0xf7f053d2),
           ("f_LOADING_i_0003", "1"): ("small", 0x57e8fc91), ("f_LOADING_i_0004", "1"): ("small", 0x367c4b7d),
           ("f_LOADING_i_0005", "1"): ("small", 0x3c7630e2), ("f_LOADING_i_0006", "1"): ("large", 0xc5e00200),
           ("f_LOADING_i_0007", "1"): ("large", 0xc5e00200), ("f_LOADING_i_0008", "1"): ("small", 0xfdb84741),
           ("f_LOADING_i_0009", "1"): ("small", 0x89b5ef44), ("f_GAME_i_0100", "19"): ("pick sides", 0xe1d90564)}


def neutral_pad(im, pad, s=4):
    """im with the pad's logo covered by a dark disc and its face buttons in grey."""
    (lx, ly, lr), buttons, br = PADS[pad]
    im = im.convert("RGBA")
    mask = Image.new("L", (im.width * s, im.height * s), 0)
    ImageDraw.Draw(mask).ellipse(((lx - lr) * s, (ly - lr) * s, (lx + lr) * s, (ly + lr) * s), fill=255)
    im.paste((30, 31, 32, 255), (0, 0), mask.resize(im.size, Image.LANCZOS))
    grey = ImageOps.grayscale(im.convert("RGB")).convert("RGBA")
    mask = Image.new("L", (im.width * s, im.height * s), 0)
    for x, y in buttons:
        ImageDraw.Draw(mask).ellipse(((x - br) * s, (y - br) * s, (x + br) * s, (y + br) * s), fill=255)
    im.paste(grey, (0, 0), mask.resize(im.size, Image.LANCZOS))
    return im


def key(g, box, label):
    """One key in box: light rim, dark top face, white label."""
    x0, y0, x1, y1 = box
    u = (x1 - x0) / 22  # the shapes are designed for a 22-pixel key
    g.rounded_rectangle((x0 + u, y0 + 2 * u, x1, y1), 4 * u, fill=(0, 0, 0, 140))                    # shadow
    g.rounded_rectangle((x0, y0, x1 - u, y1 - 2 * u), 4 * u, fill=(175, 175, 175, 255))              # key body
    g.rounded_rectangle((x0 + 2 * u, y0 + u, x1 - 3 * u, y1 - 4 * u), 3 * u, fill=(28, 28, 28, 255))  # top face
    cx, cy, white, w = (x0 + x1 - u) / 2, (y0 + y1 - 3 * u) / 2, (255, 255, 255, 255), max(1, round(1.5 * u))
    if label == "space":  # the space-bar sign: an open bracket lying on its back
        g.line([(cx - 5 * u, cy - u), (cx - 5 * u, cy + 2 * u), (cx + 5 * u, cy + 2 * u), (cx + 5 * u, cy - u)],
               fill=white, width=w, joint="curve")
    elif label == "shift":  # the shift sign: an outlined arrow pointing up
        g.polygon([(cx, cy - 5 * u), (cx + 5 * u, cy), (cx + 2 * u, cy), (cx + 2 * u, cy + 4 * u),
                   (cx - 2 * u, cy + 4 * u), (cx - 2 * u, cy), (cx - 5 * u, cy)], outline=white, width=w)
    else:
        font = ImageFont.truetype(FONT, round((13 if len(label) == 1 else 7) * u))
        g.text((cx, cy), label, font=font, fill=white, anchor="mm")


def icon(label, size, box, s=4):
    """A size (w, h) image with the key inside box, or for WASD/IJKL four keys in an inverted T."""
    im = Image.new("RGBA", (size[0] * s, size[1] * s), (0, 0, 0, 0))
    g = ImageDraw.Draw(im)
    x0, y0, x1, y1 = (v * s for v in box)
    if label in ("WASD", "IJKL"):
        k = min(x1 - x0, y1 - y0) / 3  # three keys across
        left, top = x0 + (x1 - x0 - 3 * k) / 2, y0 + (y1 - y0 - 2 * k) / 2
        for c, (i, j) in zip(label, ((1, 0), (0, 1), (1, 1), (2, 1))):
            key(g, (left + i * k, top + j * k, left + (i + 0.95) * k, top + (j + 0.95) * k), c)
    else:
        key(g, (x0, y0, x1, y1), label)
    return im.resize(size, Image.LANCZOS)


def convert(path):
    d = open(path, "rb").read()
    if bigtool.rebuild(d, {}) != d:
        raise SystemExit(f"{path}: layout not understood, nothing changed")
    movies = set(MENU) | {m for m, _ in LOADING} | {m for m, _ in BANNERS}
    new = {}
    for name, offset, size in bigtool.entries(d):
        stem = name[:-4]
        if stem not in movies or d[offset + 1] != 0xFB:  # not an icon movie, or stored raw = converted already
            continue
        inner = bigtool.refpack(d[offset:offset + size])
        if bigtool.rebuild(inner, {}) != inner:
            raise SystemExit(f"{path} {name}: layout not understood, nothing changed")
        sheet, at, length = next(e for e in bigtool.entries(inner) if e[0].endswith(".xsh"))
        img = inner[at:at + length]
        for entry, off in xsh.entries(img):
            w, h = struct.unpack("<HH", img[off + 4:off + 8])
            if stem in MENU:
                img = xsh.encode(img, off, icon(MENU[stem], (w, h), (1, 1, 23, 23)))
            elif (stem, entry.strip()) in BANNERS:
                pad, crc = BANNERS[stem, entry.strip()]
                pal = off + int.from_bytes(img[off + 1:off + 4], "little")
                if zlib.crc32(img[off + 16:off + 16 + w * h] + img[pal + 16:pal + 16 + 1024]) != crc:
                    raise SystemExit(f"{path} {name} image {entry}: not the expected image, nothing changed")
                img = xsh.repaint(img, off, neutral_pad(xsh.decode(img, off)[2], pad))
            elif (stem, entry.strip()) in LOADING:
                label, box, crc = LOADING[stem, entry.strip()]
                pal = off + int.from_bytes(img[off + 1:off + 4], "little")
                if zlib.crc32(img[off + 16:off + 16 + w * h] + img[pal + 16:pal + 16 + 1024]) != crc:
                    raise SystemExit(f"{path} {name} image {entry}: not the expected image, nothing changed")
                img = xsh.encode(img, off, icon(label, (w, h), box))
        new[name] = bigtool.rebuild(inner, {sheet: img})
    if new:
        tmp = path + ".new"
        open(tmp, "wb").write(bigtool.rebuild(d, new))
        os.replace(tmp, path)


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    for viv in ("fe.viv", "ig.viv"):
        convert(os.path.join(sys.argv[1], "aptanims", viv))


if __name__ == "__main__":
    main()
