#!/usr/bin/env python3
"""List and extract entries of an EA BIG archive (BIGF/BIG4 and 0xC0FB), decoding RefPack entries.

Usage:
  bigtool.py list ARCHIVE
  bigtool.py extract ARCHIVE OUTDIR [NAME]    (all entries, or just NAME)

Only the 0x10/0x90 RefPack variants are decoded.
ponytail: no streaming, whole archive is read into memory; fine for the game's archives (<= 100 MB).
"""
import os
import struct
import sys


def entries(data):
    if data[0:2] == bytes((0xC0, 0xFB)):  # u16 header size, u16 count, then per entry u24 offset, u24 size, name, NUL
        count, pos, out = struct.unpack(">H", data[4:6])[0], 6, []
        for _ in range(count):
            end = data.index(b"\0", pos + 6)
            out.append((data[pos + 6:end].decode("latin-1"), int.from_bytes(data[pos:pos + 3], "big"), int.from_bytes(data[pos + 3:pos + 6], "big")))
            pos = end + 1
        return out
    if data[:3] != b"BIG":
        raise SystemExit("not a BIG archive")
    count, header_size = struct.unpack(">II", data[8:16])
    n = 3 if data[3:4] == b"3" else 4  # BIG3: u24 offset/size, BIGF/BIG4: u32
    pos, out = 16, []
    for _ in range(count):
        offset, size = (int.from_bytes(data[pos + i * n:pos + i * n + n], "big") for i in (0, 1))
        end = data.index(b"\0", pos + 2 * n)
        out.append((data[pos + 2 * n:end].decode("latin-1"), offset, size))
        pos = end + 1
    if pos > header_size:
        raise SystemExit("directory runs past the header size")
    return out


def refpack(src):
    """Decode a RefPack stream (header 10 FB / 90 FB). Returns bytes."""
    flags = src[0]
    if src[1] != 0xFB or (flags & 0xFE) not in (0x10, 0x90):
        raise ValueError("not RefPack")
    big = flags & 0x80
    p = 2 + (4 if big else 3) * (1 if flags & 1 else 0)
    n = 4 if big else 3
    size = int.from_bytes(src[p:p + n], "big")
    p += n
    out = bytearray()
    while p < len(src):
        c = src[p]
        if c < 0x80:
            b = src[p + 1]
            lit, ref, ln = c & 3, ((c & 0x60) << 3) + b + 1, ((c >> 2) & 7) + 3
            p += 2
        elif c < 0xC0:
            b1, b2 = src[p + 1], src[p + 2]
            lit, ref, ln = b1 >> 6, ((b1 & 0x3F) << 8) + b2 + 1, (c & 0x3F) + 4
            p += 3
        elif c < 0xE0:
            b1, b2, b3 = src[p + 1], src[p + 2], src[p + 3]
            lit, ref, ln = c & 3, ((c & 0x10) << 12) + (b1 << 8) + b2 + 1, ((c & 0x0C) << 6) + b3 + 5
            p += 4
        elif c < 0xFC:
            out += src[p + 1:p + 1 + ((c & 0x1F) + 1) * 4]
            p += 1 + ((c & 0x1F) + 1) * 4
            continue
        else:
            out += src[p + 1:p + 1 + (c & 3)]
            break
        out += src[p:p + lit]
        p += lit
        for _ in range(ln):
            out.append(out[-ref])
    if len(out) != size:
        raise ValueError(f"decoded {len(out)} bytes, header says {size}")
    return bytes(out)


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("list", "extract"):
        raise SystemExit(__doc__)
    data = open(sys.argv[2], "rb").read()
    for name, offset, size in entries(data):
        if sys.argv[1] == "list":
            print(f"{name}\t{offset}\t{size}\t{'refpack' if data[offset + 1:offset + 2] == b'\xfb' else 'raw'}")
            continue
        if len(sys.argv) > 4 and name != sys.argv[4]:
            continue
        blob = data[offset:offset + size]
        if blob[1:2] == b"\xfb":
            blob = refpack(blob)
        path = os.path.join(sys.argv[3], name)
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        open(path, "wb").write(blob)
        print("wrote", path, len(blob))


if __name__ == "__main__":
    main()
