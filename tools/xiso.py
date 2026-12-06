#!/usr/bin/env python3
"""Minimal XDVDFS (Xbox DVD filesystem) reader: list and extract files from an Xbox ISO.

Usage:
  xiso.py list ISO
  xiso.py extract ISO OUTDIR [NAME_PREFIX]
"""
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
# Known partition offsets: plain xiso, XGD1 (original Xbox) video partition size, XGD2/3
OFFSETS = [0, 0x18300000, 0xFD90000, 0x2080000]


def find_volume(f):
    for off in OFFSETS:
        f.seek(off + 32 * SECTOR)
        if f.read(20) == MAGIC:
            return off
    raise SystemExit("XDVDFS signature not found at known offsets")


def read_dir(f, base, sector, size):
    """Return list of (path-relative name, is_dir, start_sector, size) for one directory table."""
    f.seek(base + sector * SECTOR)
    data = f.read(size)
    out = []
    seen = set()

    def walk(node_off):
        if node_off in seen or node_off + 14 > len(data):
            return
        seen.add(node_off)
        left, right, start, fsize, attr, nlen = struct.unpack_from("<HHIIBB", data, node_off)
        if left == 0xFFFF and right == 0xFFFF and start == 0xFFFFFFFF:
            return
        name = data[node_off + 14: node_off + 14 + nlen].decode("latin-1")
        out.append((name, bool(attr & 0x10), start, fsize))
        if left:
            walk(left * 4)
        if right:
            walk(right * 4)

    walk(0)
    return out


def walk_tree(f, base, sector, size, prefix=""):
    for name, is_dir, start, fsize in sorted(read_dir(f, base, sector, size)):
        path = prefix + name
        if is_dir:
            yield path + "/", True, start, fsize
            yield from walk_tree(f, base, start, fsize, path + "/")
        else:
            yield path, False, start, fsize


def open_volume(f):
    base = find_volume(f)
    f.seek(base + 32 * SECTOR + 20)
    root, rsize = struct.unpack("<II", f.read(8))
    return base, root, rsize


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("list", "extract"):
        raise SystemExit(__doc__)
    with open(sys.argv[2], "rb") as f:
        base, root, rsize = open_volume(f)
        entries = list(walk_tree(f, base, root, rsize))
        if sys.argv[1] == "list":
            for path, is_dir, start, fsize in entries:
                print(f"{'D' if is_dir else 'F'} {fsize:>12} {path}")
            return
        out = sys.argv[3]
        prefix = sys.argv[4].lower() if len(sys.argv) > 4 else ""
        for path, is_dir, start, fsize in entries:
            if is_dir or not path.lower().startswith(prefix):
                continue
            dest = os.path.join(out, *path.split("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            f.seek(base + start * SECTOR)
            left = fsize
            with open(dest, "wb") as o:
                while left > 0:
                    chunk = f.read(min(left, 1 << 20))
                    if not chunk:
                        break
                    o.write(chunk)
                    left -= len(chunk)
            print("extracted", path, fsize)


if __name__ == "__main__":
    main()
