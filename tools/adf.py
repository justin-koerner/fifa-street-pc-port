#!/usr/bin/env python3
"""Dump the tables of the game's .adf database files (data/database/*.adf).

Usage:
  adf.py info FILE
  adf.py dump FILE         (one tab-separated row per line)

Layout from db_table_select_field (0x00156c30) and
FUN_00156be0, checked against all 21 files of the Xbox disc.
ponytail: reads one table per file (the header at offset 0); no writer.
"""
import struct
import sys


def load(path):
    d = open(path, "rb").read()
    cols, rows, pool2, pool3, strings = struct.unpack("<5I", d[:20])
    rows_at = pool2 - ((cols * rows * 2 + 2) & ~3)
    if rows_at < 0x18 + (cols + 3) // 4 or pool2 > len(d):
        raise SystemExit("not an ADF table (row array does not fit)")
    types = [(d[0x18 + (i >> 2)] >> (6 - 2 * (i & 3))) & 3 for i in range(cols)]
    return d, cols, rows, pool2, pool3, strings, rows_at, types


def cell(d, t, v, pool2, pool3, strings):
    if t == 1:
        return d[strings + v:d.index(b"\0", strings + v)].decode("latin-1")
    if t in (2, 3):
        raw = struct.unpack("<I", d[(pool2 if t == 2 else pool3) + v * 4:][:4])[0]
        return f"{raw:#x}"
    return str(struct.unpack("<h", struct.pack("<H", v))[0])


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    if len(sys.argv) != 3 or sys.argv[1] not in ("info", "dump"):
        raise SystemExit(__doc__)
    d, cols, rows, pool2, pool3, strings, rows_at, types = load(sys.argv[2])
    if sys.argv[1] == "info":
        print(f"fields {cols}  rows {rows}  rows at {rows_at:#x}  pool2 {pool2:#x}  pool3 {pool3:#x}  strings {strings:#x}  size {len(d)}")
        print("types", "".join(map(str, types)), "(0 short, 1 string, 2 pool2 u32, 3 pool3 u32)")
        return
    for r in range(rows):
        vals = struct.unpack_from(f"<{cols}H", d, rows_at + r * cols * 2)
        print("\t".join(cell(d, t, v, pool2, pool3, strings) for t, v in zip(types, vals)))


if __name__ == "__main__":
    main()
