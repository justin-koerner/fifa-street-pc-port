#!/usr/bin/env python3
"""Read the game's localisation files (data/FE*.loc, data/MC*.loc).

Usage:
  loc.py dump FILE            (index, key hash, text; one per line)
  loc.py get FILE KEY         (KEY like kCOUNTRY_BRAZIL; a leading ~ is ignored)
  loc.py pc DATA_DIR          (rewrites the strings listed in pc_texts.tsv in DATA_DIR's .loc files, ADR 0005)


ponytail: one language per file (the header has a language count of 1 in all files seen).
"""
import os
import re
import struct
import sys
import zlib


def djb2(s):
    h = 5381
    for c in s.encode("latin-1"):
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def load(path):
    d = open(path, "rb").read()
    base = struct.unpack("<I", d[0x10:0x14])[0] if d[:4] == b"LOCH" else 0  # start of LOCL (MC files: LOCI first)
    if d[base:base + 4] != b"LOCL":
        raise SystemExit("not a LOC file")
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
    pairs = struct.unpack_from(f"<{(len(d) - t - 12) // 4}I", d, t + 12)  # MC files list fewer keys than strings
    return texts, list(zip(pairs[::2], pairs[1::2]))


def rebuild(d, texts):
    """The file with its LOCL chunk rebuilt from texts; the chunks before it and LOCT after it (found by the
    engine at LOCL + size, 0xe568b) are kept byte for byte."""
    base = struct.unpack("<I", d[0x10:0x14])[0] if d[:4] == b"LOCH" else 0
    size, zero, count = struct.unpack("<3I", d[base + 4:base + 16])
    assert count == len(texts)
    blob, offs = b"", []
    for t in texts:
        offs.append(16 + 4 * count + len(blob))
        blob += t.encode("utf-16le") + b"\0" * (4 if t else 2)  # as on the disc: two NULs, one for an empty string
    blob += b"\0" * (-len(blob) % 4)
    body = struct.pack(f"<{count}I", *offs) + blob
    return d[:base] + b"LOCL" + struct.pack("<3I", 16 + len(body), zero, count) + body + d[base + size:]


def pc(data_dir):
    table = os.path.join(os.path.dirname(os.path.abspath(__file__)), "pc_texts.tsv")
    todo = {}
    for line in open(table, encoding="utf-8"):
        if line.strip() and not line.startswith("#"):
            name, index, crc, text = line.rstrip("\n").split("\t")
            todo.setdefault(name, []).append((int(index), int(crc, 16), text))
    for name, items in todo.items():
        path = os.path.join(data_dir, name + ".loc")
        d = open(path, "rb").read()
        texts, _ = load(path)
        if rebuild(d, texts) != d:
            raise SystemExit(f"{path}: layout not understood, nothing changed")
        for index, crc, text in items:
            if zlib.crc32(texts[index].encode("utf-16le")) == crc:
                if re.findall(r"[%~]\d", texts[index]) != re.findall(r"[%~]\d", text):
                    raise SystemExit(f"{name} {index}: placeholders differ")
                texts[index] = text
            elif texts[index] != text:
                raise SystemExit(f"{name} {index}: not the expected string, nothing changed")
        tmp = path + ".new"
        open(tmp, "wb").write(rebuild(d, texts))
        os.replace(tmp, path)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "pc":
        return pc(sys.argv[2])
    if len(sys.argv) < 3 or sys.argv[1] not in ("dump", "get") or (sys.argv[1] == "get") != (len(sys.argv) == 4):
        raise SystemExit(__doc__)
    texts, table = load(sys.argv[2])
    if sys.argv[1] == "dump":
        for h, i in table:
            if i < len(texts):  # MC files end the key table with an index past the strings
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
