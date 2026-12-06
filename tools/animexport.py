"""Export all animations of an EAGL animation bank as JSON: animexport.py <BANK.ord> <BANK.orl> [out.json]
Record = list chunk 0x2704000f {+4 ptr shared bone table, +8 u16 curve count, +0xa u16 bones, +0xc ptr[count] -> curve chunks 0x12/0x13/0x14/0x15}
(a `_r` record often points into the chunks stored inside its `_e` record). Rotation chunks give per-bone quaternions (x,y,z,w); 0x13 single-axis
rotations are expanded to quaternions; 0x14/0x15 give float channels addressed by output slot: slot/12 = bone, slot%12 = float in the 12-float bone record (quaternion at floats 4..7 = offset 0x10, translation xyz = floats 8..10; only 8..10 occur in all 18 banks)."""
import json, struct, sys
from eagl import load, symbols
from animcurve import decode, decode12, decode13

def times(d, o, frames):
    """Key frame numbers: `frames` keys, key 0 is at frame 0, the u16 list at +8 (frames-1 entries) holds the rest; no list = one key per frame."""
    p = struct.unpack_from('<I', d, 0x40 + o + 8)[0]
    return [0] + list(struct.unpack_from('<%dH' % (frames - 1), d, 0x40 + p)) if p and frames else list(range(frames))

def chunk(d, o):
    c = chunk_data(d, o)
    c['times'] = times(d, o, len(c.get('quat', c.get('values', []))))
    return c

def chunk_data(d, o):
    typ = struct.unpack_from('<I', d, 0x40 + o)[0] & 0xffff
    if typ == 0x12:
        bones, fr = decode12(d, o)
        return {'type': 0x12, 'bones': bones, 'quat': [[list(q) for q in f] for f in fr]}
    if typ == 0x13:
        bones, axes, fr = decode13(d, o)
        quat = []
        for f in fr:
            row = []
            for (a, w), ax in zip(f, axes):
                n = (a * a + w * w) ** .5 or 1
                q = [0, 0, 0, w / n]; q[ax] = a / n
                row.append(q)
            quat.append(row)
        return {'type': 0x13, 'bones': bones, 'quat': quat}
    vals, slots, consts = decode(d, o)
    return {'type': typ, 'slots': slots, 'values': vals, 'consts': consts}

def export(d):
    w = lambda p: struct.unpack_from('<I', d, 0x40 + p)[0]
    h = lambda p: struct.unpack_from('<H', d, 0x40 + p)[0]
    o = next(v for v, _, n, sh in symbols(d) if n.startswith('__AnimationBank'))
    count, rec, names = w(o + 4), w(o + 16), w(o + 20)
    cache, out = {}, {}
    for i in range(count):
        n = w(names + 4 * i) + 0x40
        r = w(rec + 4 * i)
        assert w(r) & 0xffff == 0xf, hex(r)  # the high word is usually 0x2704, RTSINT01 has other values
        cnt, bones = h(r + 8), h(r + 10)
        cs = []
        for p in struct.unpack_from('<%dI' % cnt, d, 0x40 + r + 12):
            if p not in cache: cache[p] = chunk(d, p)
            cs.append(dict(cache[p], offset=p))
        out[d[n:d.index(b'\0', n)].decode()] = {'bones': bones, 'chunks': cs}
    return out

if __name__ == '__main__':
    out = export(load(*sys.argv[1:3]))
    s = json.dumps(out, separators=(',', ':'))
    if len(sys.argv) > 3: open(sys.argv[3], 'w').write(s)
    else: print({k: [(c['type'], c['offset']) for c in v['chunks']] for k, v in out.items()})
