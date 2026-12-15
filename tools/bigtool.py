#!/usr/bin/env python3
"""List and extract entries of an EA BIG archive (BIGF/BIG4 and 0xC0FB), decoding RefPack entries.

Usage:
  bigtool.py list ARCHIVE                     (also a .bh directory file)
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


def rebuild(data, new):
    """A BIGF/BIG4 archive with the entries named in new (name -> bytes) replaced, stored raw. Same layout as
    the game's archives: directory unchanged except offsets and sizes, data aligned to 128 bytes, zero fill."""
    if data[:4] not in (b"BIGF", b"BIG4"):
        raise SystemExit("only BIGF/BIG4 archives can be rebuilt")
    header_size = struct.unpack(">I", data[12:16])[0]
    head, body, pos = bytearray(data[:header_size]), bytearray(), 16
    for name, offset, size in entries(data):
        blob = new.get(name, data[offset:offset + size])
        at = header_size + len(body)
        at += -at % 128
        body += bytes(at - header_size - len(body)) + blob
        head[pos:pos + 8] = struct.pack(">II", at, len(blob))
        pos = data.index(b"\0", pos + 8) + 1
    out = head + body
    out[4:8] = struct.pack("<I", len(out))
    return bytes(out)


def bh(data):
    """(offset, size, unpacked size) per entry of a .bh file: the directory of the .big of the same name without names,
    read before the archive to size its buffer (preloadz.bh at 0xb5220 via 0xa8550). 'Viv' + width char ('3' or 'F' as
    in BIG), u32 LE file size, BE count, BE header size, per entry three fields of that width, then a u32 (equal in all
    stadium files) and the .big's size."""
    assert data[:3] == b"Viv", "not a .bh file"
    n = 3 if data[3:4] == b"3" else 4
    pos = 16
    return [tuple(int.from_bytes(data[pos + (3 * i + k) * n:pos + (3 * i + k + 1) * n], "big") for k in range(3))
            for i in range(struct.unpack(">I", data[8:12])[0])]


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
    if data[:3] == b"Viv":
        for row in bh(data): print("\t".join(map(str, row)))
        return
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
