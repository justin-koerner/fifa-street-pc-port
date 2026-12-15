#!/usr/bin/env python3
"""Replace the Xbox button icons in the front-end and in-game movie archives with keyboard keys (ADR 0005).

Usage:
  pc_assets.py DATA_DIR      (rewrites DATA_DIR/aptanims/fe.viv and ig.viv in place; a second run changes nothing)

The keys are drawn here (own artwork, Windows Arial Bold) for the host keyboard mapping in src/runtime/input.c:
A = Space, B = E, X = Q, Y = R, left trigger = Left Shift, right trigger = Left Ctrl.
shortcut: every language frame of the trigger icons gets the same key, so German shows Ctrl, not Strg; upgrade
with the frame-to-language table of the xbox_L1/xbox_R1 movies.
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

import bigtool
import xsh

FONT = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts", "arialbd.ttf")
KEYS = {"xbox_A": "space", "xbox_B": "E", "xbox_X": "Q", "xbox_Y": "R", "xbox_L1": "shift", "xbox_R1": "Ctrl"}


def keycap(label, size=22, s=4):
    """A key with a light rim, a dark top face and a white label, drawn at s times the size and scaled down."""
    n = size * s
    im = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    g = ImageDraw.Draw(im)
    g.rounded_rectangle((2 * s, 3 * s, n - 1 * s, n), 4 * s, fill=(0, 0, 0, 140))                    # shadow
    g.rounded_rectangle((1 * s, 1 * s, n - 2 * s, n - 2 * s), 4 * s, fill=(175, 175, 175, 255))      # key body
    g.rounded_rectangle((3 * s, 2 * s, n - 4 * s, n - 4 * s), 3 * s, fill=(28, 28, 28, 255))         # top face
    cx, cy, white = (n - 2 * s) // 2, (n - 3 * s) // 2, (255, 255, 255, 255)
    if label == "space":  # the space-bar sign: an open bracket lying on its back
        g.line([(cx - 5 * s, cy - s), (cx - 5 * s, cy + 2 * s), (cx + 5 * s, cy + 2 * s), (cx + 5 * s, cy - s)],
               fill=white, width=int(1.5 * s), joint="curve")
    elif label == "shift":  # the shift sign: an outlined arrow pointing up
        g.polygon([(cx, cy - 5 * s), (cx + 5 * s, cy), (cx + 2 * s, cy), (cx + 2 * s, cy + 4 * s),
                   (cx - 2 * s, cy + 4 * s), (cx - 2 * s, cy), (cx - 5 * s, cy)], outline=white, width=int(1.5 * s))
    else:
        font = ImageFont.truetype(FONT, (13 if len(label) == 1 else 7) * s)
        g.text((cx, cy), label, font=font, fill=white, anchor="mm")
    out = Image.new("RGBA", (32, 32), (0, 0, 0, 0))  # the originals draw in the top-left 22x22 of their 32x32
    out.alpha_composite(im.resize((size, size), Image.LANCZOS), (1, 1))
    return out


def convert(path):
    d = open(path, "rb").read()
    if bigtool.rebuild(d, {}) != d:
        raise SystemExit(f"{path}: layout not understood, nothing changed")
    new = {}
    for name, offset, size in bigtool.entries(d):
        stem = name[:-4]
        if stem not in KEYS or d[offset + 1] != 0xFB:  # not an icon, or stored raw = converted already
            continue
        inner = bigtool.refpack(d[offset:offset + size])
        if bigtool.rebuild(inner, {}) != inner:
            raise SystemExit(f"{path} {name}: layout not understood, nothing changed")
        sheet, at, length = next(e for e in bigtool.entries(inner) if e[0].endswith(".xsh"))
        img = inner[at:at + length]
        for _, off in xsh.entries(img):
            img = xsh.encode(img, off, keycap(KEYS[stem]))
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
