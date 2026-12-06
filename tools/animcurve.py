"""Decode the delta-coded animation curves of an EAGL animation bank: animcurve.py <BANK.ord> <BANK.orl> [N]  (prints N curves, default 5)
Layout read from the engine's evaluator FUN_001ac4c0 / init FUN_001acd20 (chunk types 0x14 / 0x15):
 +4 ptr u16[ch] (bone*12), +8 ptr u16 frame times or 0, +0xc u16 frames, +0xe u16 channels, +0x10 u8 block shift, +0x11 u8 has output table,
 +0x14 per channel {f32 base, f32 scale, u16 a, u16 b}, then blocks of 2^shift frames: u16 absolute value per channel, then u8 deltas per frame and channel
 (last block holds the remaining frames), then u16 output float slot per channel.
 value(abs) = u16 * scale/65535 + base; each delta adds u8 * scale*b/(32767*255) + (scale*a/32767 - scale)."""
import struct, sys
from eagl import load, relocs

def decode(d, obj):
    w16 = lambda o: struct.unpack_from('<H', d, 0x40 + o)[0]
    f32 = lambda o: struct.unpack_from('<f', d, 0x40 + o)[0]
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
    slots = [w16(p + 2 * c) for c in range(nch)] if flag else None  # ponytail: the table position after a partial block / zero channels is unchecked
    return vals, slots

if __name__ == '__main__':
    d = load(*sys.argv[1:3]); rel = relocs(d)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 5
    for r in sorted(rel):
        o = r - 4
        w = lambda x: struct.unpack_from('<I', d, 0x40 + x)[0]
        if o < 0 or w(o) >> 16 != 0x2704 or w(o) & 0xffff not in (0x14, 0x15):
            continue
        vals, slots = decode(d, o)
        print(hex(o), 'frames', len(vals), 'channels', len(vals[0]), 'slots', slots)
        for v in vals[:3]: print('  ', [round(x, 3) for x in v])
        n -= 1
        if n == 0: break
