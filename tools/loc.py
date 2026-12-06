#!/usr/bin/env python3
"""Read the game's localisation files (data/FE*.loc, data/MC*.loc).

Usage:
  loc.py dump FILE            (index, key hash, text; one per line)
  loc.py get FILE KEY         (KEY like kCOUNTRY_BRAZIL; a leading ~ is ignored)


ponytail: one language per file (the header has a language count of 1 in all files seen).
"""
import struct
import sys


def djb2(s):
    h = 5381
    for c in s.encode("latin-1"):
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def load(path):
    d = open(path, "rb").read()
    if d[:4] != b"LOCH" or d[0x14:0x18] != b"LOCL":
        raise SystemExit("not a LOC file")
    base = struct.unpack("<I", d[4:8])[0]  # header size = start of the LOCL chunk
    size, _, count = struct.unpack("<3I", d[base + 4:base + 16])
    offs = struct.unpack_from(f"<{count}I", d, base + 16)
    texts = []
    for o in offs:
        p = base + o
        e = p
        while d[e:e + 2] != b"\0\0" or (e - p) % 2:
            e += 1
        texts.append(d[p:e].decode("utf-16le"))
    t = base + size
    if d[t:t + 4] != b"LOCT":
        raise SystemExit("LOCT chunk not where LOCL says")
    pairs = struct.unpack_from(f"<{2 * count}I", d, t + 12)
    return texts, list(zip(pairs[::2], pairs[1::2]))


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("dump", "get") or (sys.argv[1] == "get") != (len(sys.argv) == 4):
        raise SystemExit(__doc__)
    texts, table = load(sys.argv[2])
    if sys.argv[1] == "dump":
        for h, i in table:
            print(f"{i}\t{h:#010x}\t{texts[i]}")
        return
    want = djb2(sys.argv[3].lstrip("~"))
    for h, i in table:
        if h == want:
            print(texts[i])
            return
    raise SystemExit("key not found")


if __name__ == "__main__":
    main()
