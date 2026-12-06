"""Print the skeleton of an EAGL object: skel.py <skel0000.ord> <skel0000.orl>
`__Bone:::<skeleton>.<name>` symbols point at 16-byte records whose first u32 is the bone number; the `__Skeleton` record {tag, 0, bone count, 0, ...}
is followed by one 0x70-byte record per bone (layout verified on skel0000, 67 bones, the last record ends exactly at the end of .data):
 +0x00 scale xyz (f32), +0x0c parent bone (i32, -1 = root), +0x10 rotation quaternion xyzw, +0x20 translation xyz(w), +0x30 4x4 matrix (meaning unverified: inverse bind pose?)."""
import struct, sys
from eagl import load, symbols

d = load(*sys.argv[1:3])
w = lambda o: struct.unpack_from('<I', d, 0x40 + o)[0]
f = lambda o, n: struct.unpack_from('<%df' % n, d, 0x40 + o)
syms = list(symbols(d))
name = {w(v): n.split('.', 1)[1] for v, _, n, sh in syms if sh == 1 and n.startswith('__Bone:::')}
sk = next(v for v, _, n, sh in syms if sh == 1 and n.startswith('__Skeleton'))
count = w(sk + 8)
first = sk + 0x10
for i in range(count):
    o = first + 0x70 * i
    parent = struct.unpack_from('<i', d, 0x40 + o + 0xc)[0]
    print(i, name.get(i, '?'), 'parent', parent, 'quat', [round(x, 3) for x in f(o + 0x10, 4)], 'pos', [round(x, 3) for x in f(o + 0x20, 3)])
