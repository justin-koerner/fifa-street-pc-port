"""Decode the delta-coded animation curves of an EAGL animation bank: animcurve.py <BANK.ord> <BANK.orl> [N]  (prints N curves, default 5)
Layout read from the engine's evaluator FUN_001ac4c0 / init FUN_001acd20 (chunk types 0x14 / 0x15):
 +4 ptr u16[ch] (bone*12), +8 ptr u16 frame times or 0, +0xc u16 frames, +0xe u16 channels, +0x10 u8 block shift, +0x11 u8 constant channel count (type 0x15 only),
 +4 table: output float slot per channel (slot/12 = bone, 12 floats per bone record), the `flag` extra entries are constant channels whose f32 values follow the blocks (after the table, 4-aligned);
 +0x14 per channel {f32 base, f32 scale, u16 a, u16 b}, then blocks of 2^shift frames: u16 absolute value per channel, then u8 deltas per frame and channel
 (last block holds the remaining frames).
 value(abs) = u16 * scale/65535 + base; each delta adds u8 * scale*b/(32767*255) + (scale*a/32767 - scale)."""
import struct, sys
from eagl import load, relocs

def decode(d, obj):
    w16 = lambda o: struct.unpack_from('<H', d, 0x40 + o)[0]
    f32 = lambda o: struct.unpack_from('<f', d, 0x40 + o)[0]
    typ = struct.unpack_from('<I', d, 0x40 + obj)[0] & 0xffff
    frames, nch, shift, flag = w16(obj + 0xc), w16(obj + 0xe), d[0x40 + obj + 0x10], d[0x40 + obj + 0x11]
    par = []
    for c in range(nch):
        base, scale = f32(obj + 0x14 + 12 * c), f32(obj + 0x18 + 12 * c)
        a, b = w16(obj + 0x1c + 12 * c), w16(obj + 0x1e + 12 * c)
        par.append((base, scale / 65535, scale * a / 32767 - scale, scale * b / (32767 * 255)))
    p = obj + 0x14 + 12 * nch
    blk = (((1 << shift) + 1) * nch + 1) & ~1
    vals = [[0.0] * nch for _ in range(frames)]
    for j0 in range(0, frames, 1 << shift):
        n = min(1 << shift, frames - j0)
        cur = [struct.unpack_from('<H', d, 0x40 + p + 2 * c)[0] * par[c][1] + par[c][0] for c in range(nch)]
        vals[j0] = list(cur)
        for k in range(1, n):
            for c in range(nch):
                cur[c] += d[0x40 + p + (k + 1) * nch + c] * par[c][3] + par[c][2]
            vals[j0 + k] = list(cur)
        p += blk if n == 1 << shift else (((n + 1) * nch + 1) & ~1)
    tab = struct.unpack_from('<I', d, 0x40 + obj + 4)[0]  # relocated ptr value read from the file
    slots = [w16(tab + 2 * c) for c in range(nch)]
    if nch == 0: p = (p + 1) & ~1
    flag = flag if typ == 0x15 else 0  # only type 0x15 carries constant channels (0x14: the +0x11 byte means something else, unverified)
    cslots = [w16(p + 2 * i) for i in range(flag)]
    q = (p + 3 + flag * 2) & ~3
    consts = [f32(q + 4 * i) for i in range(flag)]
    return vals, slots, list(zip(cslots, consts))

def decode13(d, obj):
    """Type 0x13 (class FUN_001aeec0, evaluator FUN_001af220, init FUN_001b0fa0): single-axis bone rotations stored as (axis component, w) of a unit quaternion.
    Layout: +4 u16 frames, +6 u8 channels, +7 u8 block shift, +8 ptr u16 key times or 0, +0xc ptr u8 bone id per channel,
    +0x10 14-byte record per channel {u16 x2 unknown, u16 axisBase, u16 wBase, u16 axisScale, u16 wScale, u16 axis(0 x,1 y,2 z)},
    then blocks of (2^shift+1)*nch bytes (padded to even): 2 u8 absolute values per channel (v/127.5-1), then one u8 delta per channel and frame (hi nibble axis, lo nibble w).
    Returns (bones, axes, frames) with frames[f][c] = (axis component, w) normalised; a rotation about `axis` by angle 2*atan2(component, w). The engine multiplies in a rest rotation (unverified here)."""
    w16 = lambda o: struct.unpack_from('<H', d, 0x40 + o)[0]
    frames, nch, shift = w16(obj + 4), d[0x40 + obj + 6], d[0x40 + obj + 7]
    ids = struct.unpack_from('<I', d, 0x40 + obj + 0xc)[0]
    bones = list(d[0x40 + ids:0x40 + ids + nch])
    k = 1 / 32767.5  # constants 0x2b474c / 0x2b489c
    rec = [(w16(obj + 0x10 + 14 * c + 4) * k - 1, w16(obj + 0x10 + 14 * c + 6) * k - 1, w16(obj + 0x10 + 14 * c + 8) * k / 15,
            w16(obj + 0x10 + 14 * c + 10) * k / 15, w16(obj + 0x10 + 14 * c + 12)) for c in range(nch)]
    p = obj + 0x10 + 14 * nch
    blk = (((1 << shift) + 1) * nch + 1) & ~1
    out = []
    for j0 in range(0, frames, 1 << shift):
        b = 0x40 + p
        a = [d[b + 2 * c] / 127.5 - 1 for c in range(nch)]
        w = [d[b + 2 * c + 1] / 127.5 - 1 for c in range(nch)]
        for f in range(min(1 << shift, frames - j0)):
            if f:
                for c in range(nch):
                    v = d[b + (f + 1) * nch + c]
                    a[c] += (v >> 4) * rec[c][2] + rec[c][0]
                    w[c] += (v & 15) * rec[c][3] + rec[c][1]
            out.append([(a[c], w[c]) for c in range(nch)])
        p += blk
    return bones, [r[4] for r in rec], out

def decode12(d, obj):
    """Type 0x12 (ctor FUN_001b1220, evaluator FUN_001b2570, delta FUN_001b2bf0): full 4-component bone quaternions, 12 bits per component.
    Layout: +4 u16 frames, +6 u8 channels, +7 u8 extra constant channels (not decoded), +8 ptr key times or 0, +0xc ptr u8 bone ids, +0x10 u8 block shift,
    +0x12 per channel 8 u16 {base xyzw, scale xyzw}, then blocks of (2^shift+1)*nch*3 bytes (even-padded): abs 3 u16 per channel (x,y,z = v>>4, w = the three low nibbles; q = v/2047.5-1),
    then 3 delta bytes per channel and frame (top 6 bits of each = x,y,z, low 2 bits of the three = w); delta = n6 * scale/63 + base with u16/32767.5 (base - 1).
    Returns (bones, frames) with frames[f][c] = (x, y, z, w). Scaling read from FUN_001b32d0."""
    w16 = lambda o: struct.unpack_from('<H', d, 0x40 + o)[0]
    frames, nch, shift = w16(obj + 4), d[0x40 + obj + 6], d[0x40 + obj + 0x10]
    ids = struct.unpack_from('<I', d, 0x40 + obj + 0xc)[0]
    bones = list(d[0x40 + ids:0x40 + ids + nch])
    k = 1 / 32767.5  # constants 0x2b474c / 0x2b489c
    rec = []
    for c in range(nch):
        u = [w16(obj + 0x12 + 16 * c + 2 * i) for i in range(8)]
        rec.append(([x * k - 1 for x in u[:4]], [x * k / 63 for x in u[4:]]))
    p = obj + 0x12 + 16 * nch
    blk = ((((1 << shift) + 1) * nch * 3) + 1) & ~1
    out = []
    for j0 in range(0, frames, 1 << shift):
        b = 0x40 + p
        q = []
        for c in range(nch):
            x = struct.unpack_from('<3H', d, b + 6 * c)
            q.append([(x[0] >> 4) / 2047.5 - 1, (x[1] >> 4) / 2047.5 - 1, (x[2] >> 4) / 2047.5 - 1,
                      (((x[0] & 15) << 8) | ((x[1] & 15) << 4) | (x[2] & 15)) / 2047.5 - 1])
        for f in range(min(1 << shift, frames - j0)):
            if f:
                for c in range(nch):
                    o = b + ((f + 1) * nch + c) * 3
                    v = d[o:o + 3]
                    n = [v[0] >> 2, v[1] >> 2, v[2] >> 2, ((v[0] & 3) << 4) | ((v[1] & 3) << 2) | (v[2] & 3)]
                    for i in range(4): q[c][i] += n[i] * rec[c][1][i] + rec[c][0][i]
            out.append([tuple(x) for x in q])
        p += blk
    return bones, out

if __name__ == '__main__':
    d = load(*sys.argv[1:3]); rel = relocs(d)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 5
    import math
    for o in range(0, len(d) - 0x40, 4):  # type 0x13 has no relocation at +4, so scan for the tag
        if struct.unpack_from('<I', d, 0x40 + o)[0] == 0x27040013:
            bones, axes, fr = decode13(d, o)
            print(hex(o), 'rot13 frames', len(fr), 'bones', bones, 'axes', axes)
            for f in fr[:2]: print('  deg', [round(math.degrees(2 * math.atan2(a, w)), 1) for a, w in f])
            break
    for r in sorted(rel):
        o = r - 4
        w = lambda x: struct.unpack_from('<I', d, 0x40 + x)[0]
        if o < 0 or w(o) >> 16 != 0x2704 or w(o) & 0xffff not in (0x14, 0x15):
            continue
        vals, slots, consts = decode(d, o)
        print(hex(o), 'frames', len(vals), 'channels', len(vals[0]), 'slots', slots, 'consts', [(a, round(b, 3)) for a, b in consts])
        for v in vals[:3]: print('  ', [round(x, 3) for x in v])
        n -= 1
        if n == 0: break
