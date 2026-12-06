#!/usr/bin/env python3
"""Dump the constant pool of an Apt .const file (from the UI movie archives in data/aptanims/).

Usage: aptconst.py FILE.const      (one "index<TAB>type<TAB>value" line per entry)

Layout: 17-byte text "Apt constant file" + 0x1a, u32 apt data offset,
u32 entry count, u32 first entry offset, then 8-byte entries (u32 type, u32 value).
Types: 1 string (value = file offset), 4 float, 5 register, 6 boolean, 7 null, 8 integer (type names inferred, unverified).
"""
import struct
import sys


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    sys.stdout.reconfigure(encoding="utf-8")
    d = open(sys.argv[1], "rb").read()
    if d[:17] != b"Apt constant file":
        raise SystemExit("not an Apt constant file")
    _, count, first = struct.unpack("<3I", d[0x14:0x20])
    for i in range(count):
        t, v = struct.unpack_from("<II", d, first + 8 * i)
        if t == 1:
            v = d[v:d.index(b"\0", v)].decode("utf-8", "replace")
        elif t == 4:
            v = struct.unpack("<f", struct.pack("<I", v))[0]
        print(f"{i}\t{t}\t{v}")


if __name__ == "__main__":
    main()
