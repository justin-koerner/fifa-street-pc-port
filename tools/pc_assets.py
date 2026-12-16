#!/usr/bin/env python3
"""Replace the Xbox button icons in the front-end and in-game movie archives with keyboard keys (ADR 0005).

Usage:
  pc_assets.py DATA_DIR      (rewrites DATA_DIR/aptanims/fe.viv and ig.viv in place; a second run changes nothing)

The keys are drawn here (own artwork, Windows Arial Bold) for the host keyboard mapping in src/runtime/input.c:
A = Space, B = E, X = Q, Y = R, Back = Esc, Start = Enter, left trigger = Left Shift, right trigger = Left Alt,
left stick = W A S D, right stick = I J K L. Loading tips show the relevant key or group of keys.
The pick-sides screen keeps a neutral pad to represent each player.
The trigger and stick icons come in language frames (L/G/S/I/V = left, R/D/H = right); German shares the
English frame, so every frame gets the same key (Alt, named alike on German keyboards).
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
MENU = {"xbox_A": "space", "xbox_B": "E", "xbox_X": "Q", "xbox_Y": "R", "xbox_L1": "shift", "xbox_R1": "Alt"}
# other icons: (movie, image) -> key, the original's opaque box, CRC-32 of its pixels and palette (guard)
ICONS = {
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
    # the pause menu's and the options' controller screens and the shared A (stick-click icons 68/88 are left: no
    # Xbox detail, and they stand for either stick)
    ("CommonComponents", "13"): ("space", (1, 0, 24, 24), 0x9ae35e62),
    ("f_INGAME_i_1500", "6"): ("space", (1, 0, 24, 24), 0x9ae35e62),
    ("f_INGAME_i_1500", "45"): ("Esc", (1, 1, 22, 22), 0x8d3f83ab),
    ("f_INGAME_i_1500", "46"): ("Enter", (1, 1, 22, 22), 0xbe2c8207),
    ("f_INGAME_i_1500", "47"): ("Q", (2, 2, 29, 29), 0x9c859793),
    ("f_INGAME_i_1500", "48"): ("R", (1, 2, 28, 30), 0x4ea025a5),
    ("f_INGAME_i_1500", "49"): ("E", (2, 2, 30, 29), 0x6729adcf),
    ("f_INGAME_i_1500", "50"): ("space", (2, 2, 29, 30), 0x77b8097e),
    ("f_INGAME_i_1500", "52"): ("Alt", (2, 2, 25, 24), 0x02772750),
    ("f_INGAME_i_1500", "54"): ("Alt", (2, 1, 25, 23), 0x67bc6ac0),
    ("f_INGAME_i_1500", "56"): ("Alt", (2, 1, 25, 23), 0x4a99afb0),
    ("f_INGAME_i_1500", "59"): ("shift", (2, 1, 25, 23), 0x73193829),
    ("f_INGAME_i_1500", "61"): ("shift", (2, 1, 25, 23), 0xd4b25c9a),
    ("f_INGAME_i_1500", "63"): ("shift", (2, 1, 25, 23), 0xe2f4d406),
    ("f_INGAME_i_1500", "65"): ("shift", (2, 1, 25, 23), 0xf7a36275),
    ("f_INGAME_i_1500", "67"): ("shift", (2, 1, 25, 23), 0xc4c3b413),
    ("f_INGAME_i_1500", "70"): ("WASD", (2, 2, 31, 31), 0x761d97ff),
    ("f_INGAME_i_1500", "72"): ("WASD", (2, 2, 31, 31), 0x283d3d9d),
    ("f_INGAME_i_1500", "74"): ("WASD", (2, 2, 31, 31), 0x59a75f6b),
    ("f_INGAME_i_1500", "76"): ("WASD", (2, 2, 31, 31), 0xa41ea388),
    ("f_INGAME_i_1500", "78"): ("WASD", (2, 2, 31, 31), 0xf905b5dd),
    ("f_INGAME_i_1500", "81"): ("IJKL", (2, 2, 31, 31), 0x56c7c117),
    ("f_INGAME_i_1500", "83"): ("IJKL", (2, 2, 31, 31), 0x8d3cc168),
    ("f_INGAME_i_1500", "85"): ("IJKL", (2, 2, 31, 31), 0x8b4264e3),
    ("f_OPTIONS_i_0500", "8"): ("space", (1, 0, 24, 24), 0x5dbf5b71),
    ("f_OPTIONS_i_0500", "25"): ("WASD", (2, 2, 31, 31), 0x761d97ff),
    ("f_OPTIONS_i_0500", "27"): ("WASD", (2, 2, 31, 31), 0x8e3caf9a),
    ("f_OPTIONS_i_0500", "29"): ("WASD", (2, 2, 31, 31), 0xf33438cd),
    ("f_OPTIONS_i_0500", "31"): ("WASD", (2, 2, 31, 31), 0x0a4a7505),
    ("f_OPTIONS_i_0500", "33"): ("WASD", (2, 2, 31, 31), 0xa8677fb3),
    ("f_OPTIONS_i_0500", "36"): ("IJKL", (2, 2, 31, 31), 0x56c7c117),
    ("f_OPTIONS_i_0500", "38"): ("IJKL", (2, 2, 31, 31), 0x4a788fc3),
    ("f_OPTIONS_i_0500", "40"): ("IJKL", (2, 2, 31, 31), 0x35eb02c7),
    ("f_OPTIONS_i_0500", "43"): ("Esc", (1, 1, 22, 22), 0x8d3f83ab),
    ("f_OPTIONS_i_0500", "44"): ("Enter", (1, 1, 22, 22), 0xbe2c8207),
    ("f_OPTIONS_i_0500", "45"): ("Q", (2, 2, 29, 29), 0x9c859793),
    ("f_OPTIONS_i_0500", "46"): ("R", (1, 2, 28, 30), 0x4ea025a5),
    ("f_OPTIONS_i_0500", "47"): ("E", (2, 2, 30, 29), 0x6729adcf),
    ("f_OPTIONS_i_0500", "48"): ("space", (2, 2, 29, 30), 0x77b8097e),
    ("f_OPTIONS_i_0500", "50"): ("shift", (2, 1, 25, 23), 0x73193829),
    ("f_OPTIONS_i_0500", "52"): ("shift", (2, 1, 25, 23), 0xd4b25c9a),
    ("f_OPTIONS_i_0500", "54"): ("shift", (2, 1, 25, 23), 0xe2f4d406),
    ("f_OPTIONS_i_0500", "56"): ("shift", (2, 1, 25, 23), 0xf7a36275),
    ("f_OPTIONS_i_0500", "58"): ("shift", (2, 1, 25, 23), 0xc4c3b413),
    ("f_OPTIONS_i_0500", "61"): ("Alt", (2, 2, 25, 24), 0xfbf1a362),
    ("f_OPTIONS_i_0500", "63"): ("Alt", (2, 1, 25, 23), 0x67bc6ac0),
    ("f_OPTIONS_i_0500", "65"): ("Alt", (2, 1, 25, 23), 0x4a99afb0),
}

# The second guard permits upgrading the previous neutral-pad banners in place.
# Each pair identifies the pixels and palette of image 1 in a loading movie.
LOADING = {f"f_LOADING_i_{i:04d}": guards for i, guards in enumerate((
    (0x0f45c57b, 0x5b864e0f), (0xf7f053d2, 0x08d220ee), (0x57e8fc91, 0x128b2e6f),
    (0x367c4b7d, 0xd4e1cdfc), (0x3c7630e2, 0xad1a9d70), (0xc5e00200, 0x25ef92ac),
    (0xc5e00200, 0x25ef92ac), (0xfdb84741, 0xa2917a24), (0x89b5ef44, 0xfe12310f),
), 1)}
PICK_SIDES = {("f_GAME_i_0100", "19"), ("f_INGAME_i_1600", "19")}


def neutral_pad(im, s=4):
    """Cover the pick-sides logo and turn its face buttons grey."""
    lx, ly, lr = 38.3, 15.8, 6.5
    buttons, br = ((53.3, 17), (58.8, 11.3), (64.5, 17), (58.8, 22.5)), 3.5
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


def loading_banner(img, off, stem):
    """Draw over the baked-in pad. The movie still draws its own captions and callout lines."""
    tip = ICONS.get((stem, "9"))
    left, top, width, height = (94, 88, 208, 162) if tip else (190, 126, 258, 208)
    panel = Image.new("RGB", (width, height), "#142435")
    g = ImageDraw.Draw(panel)
    # Pitch markings behind the keys, clear of the white labels drawn by the game.
    ink = "#405363"
    x, y = width // 2, height // 2
    for i in range(-height, width, 6):
        g.line((i, 0, i + height, height), fill="#213444")
    g.rectangle((6, 6, width - 7, height - 7), outline=ink, width=2)
    g.line((6, y, width - 7, y), fill=ink)
    g.ellipse((x - 30, y - 30, x + 30, y + 30), outline=ink)
    for edge, sign in ((6, 1), (height - 7, -1)):
        for half, depth in ((54, 29), (24, 11)):
            end = edge + sign * depth
            g.line([(x - half, edge), (x - half, end), (x + half, end), (x + half, edge)], fill=ink, width=2)

    def place(label, cx, cy, size):
        half = size // 2
        cap = icon(label, (size, size), (0, 0, size, size))
        panel.paste(cap, (cx - left - half, cy - top - half), cap)

    if tip:
        place(tip[0], 198, 167, 174 if tip[0] in ("WASD", "IJKL") else 120)
    else:
        # Coordinates in the 640x480 movie before the PAL vertical stretch.
        place("shift", 295, 148, 25)
        place("Alt", 360, 148, 25)
        place("WASD", 260, 165, 54)
        place("IJKL", 338, 199, 54)
        place("Esc", 239, 206, 21)
        place("Enter", 252, 241, 28)
        for label, x, y in (("Q", 366, 179), ("R", 389, 166), ("E", 406, 184), ("space", 383, 197)):
            place(label, x, y, 20)
        for label, x, y in (("↑", 275, 195), ("←", 261, 208), ("→", 289, 208), ("↓", 275, 221)):
            place(label, x, y, 15)
    return xsh.paste_opaque(img, off, left, top, panel)


def convert(path):
    d = open(path, "rb").read()
    if bigtool.rebuild(d, {}) != d:
        raise SystemExit(f"{path}: layout not understood, nothing changed")
    movies = set(MENU) | {m for m, _ in ICONS} | set(LOADING) | {m for m, _ in PICK_SIDES}
    new = {}
    for name, offset, size in bigtool.entries(d):
        stem = name[:-4]
        packed = d[offset + 1] == 0xFB
        if stem not in movies or (not packed and stem not in LOADING):
            continue
        inner = d[offset:offset + size]
        if packed:
            inner = bigtool.refpack(inner)
        if bigtool.rebuild(inner, {}) != inner:
            raise SystemExit(f"{path} {name}: layout not understood, nothing changed")
        sheet, at, length = next(e for e in bigtool.entries(inner) if e[0].endswith(".xsh"))
        img = inner[at:at + length]
        for entry, off in xsh.entries(img):
            w, h = struct.unpack("<HH", img[off + 4:off + 8])
            slot = stem, entry.strip()
            if stem in MENU:
                img = xsh.encode(img, off, icon(MENU[stem], (w, h), (1, 1, 23, 23)))
                continue
            banner = stem in LOADING and slot[1] == "1"
            if not banner and (not packed or (slot not in PICK_SIDES and slot not in ICONS)):
                continue
            pal = off + int.from_bytes(img[off + 1:off + 4], "little")
            actual = zlib.crc32(img[off + 16:off + 16 + w * h] + img[pal + 16:pal + 1040])
            if banner:
                expected = LOADING[stem][0 if packed else 1]
                if not packed and actual != expected:  # already converted or unknown raw banner
                    continue
            elif slot in PICK_SIDES:
                expected = 0xe1d90564
            else:
                label, box, expected = ICONS[slot]
            if actual != expected:
                raise SystemExit(f"{path} {name} image {entry}: not the expected image, nothing changed")
            if banner:
                img = loading_banner(img, off, stem)
            elif slot in PICK_SIDES:
                img = xsh.repaint(img, off, neutral_pad(xsh.decode(img, off)[2]))
            else:
                img = xsh.encode(img, off, icon(label, (w, h), box))
        if img != inner[at:at + length]:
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
