"""List the animations of an EAGL animation bank: animbank.py <BANK.ord> <BANK.orl>  ->  name, record offset (.data), size.
Bank object (symbol __AnimationBank:::<BANK>): u32 0x1c, u32 2*count, ptr 0, u32 0, ptr record table, ptr name table.
Record contents (compressed tracks, chunks tagged 0x2704xxxx) are NOT decoded."""
import struct, sys
from eagl import load, symbols

d = load(*sys.argv[1:3])
o = next(v for v, _, n, sh in symbols(d) if n.startswith('__AnimationBank'))
w = lambda p: struct.unpack_from('<I', d, 0x40 + p)[0]
count, rec, names = w(o + 4) // 2, w(o + 16), w(o + 20)
ptr = [w(rec + 4 * i) for i in range(count)]
end = max(ptr) + 4  # size of the last record is unknown
for i in range(count):
    n = w(names + 4 * i) + 0x40
    nxt = sorted(p for p in ptr if p > ptr[i])
    print(d[n:d.index(b'\0', n)].decode(), hex(ptr[i]), (nxt[0] - ptr[i]) if nxt else '?')
