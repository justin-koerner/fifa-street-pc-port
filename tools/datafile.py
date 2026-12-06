#!/usr/bin/env python3
"""Parse and validate the game's text 'datafile' format (decoded entries of data/datafile.big).

Usage: datafile.py FILE.txt [FILE.txt ...]    (prints a summary per file, exits 1 on a grammar error)

Grammar:
  block    := "0x" HEX(class hash) " " N " " M ";" { INDEX " " NAME ";" }*N "\n"  instance*M
  instance := "0x" HEX(instance name hash) " " K ["<" NAME ">"] ";" { INDEX " " VALUE ";" }*K "\n"
Hashes are djb2 (seed 5381, *33 + c). Values may contain spaces; a value ends at the next ';'.
"""
import re
import sys


def djb2(s):
    h = 5381
    for c in s.encode("latin-1"):
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def parse(text):
    """Yield (class_hash, props{index: name}, instances[(hash, name, [(index, value)])])."""
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    i = 0
    while i < len(lines):
        m = re.fullmatch(r"0x([0-9a-f]+) (\d+) (\d+);(.*)", lines[i])
        if not m:
            raise ValueError(f"line {i + 1}: bad block header")
        cls, n, count = int(m[1], 16), int(m[2]), int(m[3])
        pairs = [p for p in m[4].split(";") if p != ""]
        props = {}
        for p in pairs:
            idx, name = p.split(" ", 1)
            props[int(idx)] = name
        if len(props) != n:
            raise ValueError(f"line {i + 1}: {len(props)} property names, header says {n}")
        i += 1
        inst = []
        for _ in range(count):
            m = re.fullmatch(r"0x([0-9a-f]+) (\d+)(?:<([^>]*)>)?;(.*)", lines[i])
            if not m:
                raise ValueError(f"line {i + 1}: bad instance")
            k = int(m[2])
            vals = []
            body = m[4]
            if body.endswith(";"):
                body = body[:-1]
            # values may hold ';'-free text only (arrays use '#'); split once per property
            parts = body.split(";") if body else []
            for p in parts:
                idx, _, val = p.partition(" ")
                vals.append((int(idx), val))  # indices may repeat in the shipped data
            if len(vals) != k:
                raise ValueError(f"line {i + 1}: {len(vals)} values, header says {k}")
            if m[3] is not None and djb2(m[3]) != int(m[1], 16):
                raise ValueError(f"line {i + 1}: instance hash is not djb2 of its name")
            if not {v[0] for v in vals} <= set(props):
                raise ValueError(f"line {i + 1}: property index outside the schema")
            inst.append((int(m[1], 16), m[3], vals))
            i += 1
        yield cls, props, inst


def main():
    bad = 0
    for path in sys.argv[1:]:
        try:
            blocks = list(parse(open(path, encoding="latin-1").read()))
            print(f"{path}: {len(blocks)} blocks, {sum(len(b[2]) for b in blocks)} instances")
        except (ValueError, IndexError) as e:
            bad += 1
            print(f"{path}: ERROR {e}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
