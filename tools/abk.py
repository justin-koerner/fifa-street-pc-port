"""List the named entries of an EA sound bank (.abk): abk.py <bank.abk>   (partial: only structure and names verified)
Layout found in fe_sfx.abk: 'ABKC' header; u32 0 at tail-table start, then u32 count + count u32 stream offsets (first table, 0x38e04);
then u32 n + n 12-byte entries {u32 value, u32 file offset of a name record, u32 flags}; name record = u32 hash + 16-byte zero-padded string.
Table positions are found by scanning (header fields not decoded): the entry table is the one whose name pointers all fall inside the file."""
import struct, sys

d = open(sys.argv[1], 'rb').read()
u = lambda o: struct.unpack_from('<I', d, o)[0]
for o in range(0, len(d) - 16, 4):
    n = u(o)
    if 8 <= n < 4096 and o + 4 + 12 * n <= len(d):
        es = [struct.unpack_from('<3I', d, o + 4 + 12 * i) for i in range(n)]
        if all(0 < p <= len(d) - 20 and (lambda s: len(s) > 1 and s.isascii() and s.isprintable())(d[p + 4:d.index(bytes(1), p + 4)].decode('latin1')) for _, p, _ in es):
            print('entries at', hex(o), 'count', n)
            for v, p, f in es:
                print(v, hex(f), d[p + 4:d.index(b'\0', p + 4)].decode())
            break
