#!/usr/bin/env python3
"""Print basic facts about an original Xbox executable (XBE): header, certificate,
sections, library versions and kernel import ordinals.

Usage: xbeinfo.py default.xbe
"""
import struct
import sys

ENTRY_KEYS = {"retail": 0xA8FC57AB, "debug": 0x94859D4B}
THUNK_KEYS = {"retail": 0x5B6D40B6, "debug": 0xEFB1F152}


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def main():
    d = open(sys.argv[1], "rb").read()
    if d[:4] != b"XBEH":
        raise SystemExit("not an XBE")
    base, hdr_size, img_size = u32(d, 0x104), u32(d, 0x108), u32(d, 0x10C)
    cert, nsec, sec_tab = u32(d, 0x118), u32(d, 0x11C), u32(d, 0x120)
    entry_x, thunk_x = u32(d, 0x128), u32(d, 0x158)
    nlib, lib_tab = u32(d, 0x160), u32(d, 0x164)
    dbg_path_a, dbg_name_a = u32(d, 0x14C), u32(d, 0x150)

    kind = None
    for k in ENTRY_KEYS:
        e = entry_x ^ ENTRY_KEYS[k]
        if base <= e < base + img_size:
            kind, entry = k, e
    if kind is None:
        raise SystemExit("entry point key not recognised")
    thunk = thunk_x ^ THUNK_KEYS[kind]

    print(f"build kind     : {kind}")
    print(f"base address   : 0x{base:08X}")
    print(f"image size     : 0x{img_size:X} ({img_size} bytes)")
    print(f"entry point    : 0x{entry:08X}")

    def cstr(va):
        if not (base <= va < base + hdr_size):
            return "?"
        o = va - base
        return d[o:d.index(b"\0", o)].decode("latin-1")

    print(f"debug path     : {cstr(dbg_path_a)}")
    print(f"debug filename : {cstr(dbg_name_a)}")
    print(f"kernel thunks  : 0x{thunk:08X}")

    c = cert - base
    title_id = u32(d, c + 0x08)
    title = d[c + 0x0C:c + 0x0C + 80].decode("utf-16le").rstrip("\0")
    media, region, ver = u32(d, c + 0x9C), u32(d, c + 0xA0), u32(d, c + 0xAC)
    print(f"title          : {title!r}  id=0x{title_id:08X}")
    print(f"region flags   : 0x{region:X}  media types: 0x{media:X}  version: {ver}")

    print("\nsections:")
    secs = []
    for i in range(nsec):
        o = sec_tab - base + i * 0x38
        flags, va, vsz, raw, rsz, name_a = struct.unpack_from("<IIIIII", d, o)
        n = name_a - base
        name = d[n:d.index(b"\0", n)].decode("latin-1")
        secs.append((va, vsz, raw, rsz))
        print(f"  {name:<10} va=0x{va:08X} vsize=0x{vsz:07X} raw=0x{raw:07X} rsize=0x{rsz:07X} flags=0x{flags:X}")

    print(f"\nlibrary versions ({nlib}):")
    for i in range(nlib):
        o = lib_tab - base + i * 0x10
        name = d[o:o + 8].rstrip(b"\0").decode("latin-1")
        major, minor, build, flags = struct.unpack_from("<HHHH", d, o + 8)
        print(f"  {name:<8} {major}.{minor}.{build}  flags=0x{flags:X}")

    def va_to_off(va):
        for sva, svs, raw, rsz in secs:
            if sva <= va < sva + max(svs, rsz):
                return raw + (va - sva)
        if base <= va < base + hdr_size:
            return va - base
        return None

    off = va_to_off(thunk)
    ords = []
    while off is not None and len(ords) < 1024:
        v = u32(d, off)
        if v == 0:
            break
        ords.append(v & 0x7FFFFFFF)
        off += 4
    print(f"\nkernel imports : {len(ords)} ordinals")
    print("  " + " ".join(str(o) for o in sorted(ords)))


if __name__ == "__main__":
    main()
