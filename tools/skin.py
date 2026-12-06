"""Character skin blend tables of EAGL models. Every character __RM object carries a table of 16-byte records
(float w0, w1, w2, float packed ids = b0<<24 | b1<<16 | b2<<8); vertex stream 16 (s16 = 4*slot - 96) selects a record and the
VS blends the bone matrices: M(slot) = w0*bone[b0] + w1*bone[b1] + w2*bone[b2] (engine: FUN_001a0440, 3 bones max, weights sum to 1).
The table is found through the RM's (pointer, count) pair chain; the engine gets it from the RM command list (op 0x1f).
Usage: skin.py <model.ord> [<model.orl>]   (bone names come from skel0000 when ../workspace/extract/sk/models exists)"""
import struct, sys
import eagl

def section_relocs(d):
    """Offsets of relocations that point into .data itself (section symbol); symbol relocations (TAR, constants, ...) also store 0 in the file."""
    shoff, = struct.unpack_from('<I', d, 0x20); n, = struct.unpack_from('<H', d, 0x30)
    secs = [struct.unpack_from('<10I', d, shoff + 40 * i) for i in range(n)]
    st = next(s for s in secs if s[1] == 2); out = set()
    for s in secs:
        if s[1] == 9:
            for j in range(s[5] // 8):
                off, info = struct.unpack_from('<II', d, s[4] + 8 * j)
                if struct.unpack_from('<I', d, st[4] + 16 * (info >> 8))[0] == 0 and struct.unpack_from('<H', d, st[4] + 16 * (info >> 8) + 14)[0] == 1: out.add(off)
    return out

def blend_table(d, rm, rel=None, need=8):
    """List of (weights(3), bone ids(3)) for the __RM symbol at .data offset `rm`; slot index = list index.
    The RM object holds (relocated pointer, count) pairs; the blend table is the last pair whose pointer leads to exactly `count` valid
    records (verified: RM 0 points to the model's table at .data 0, every other RM to the table embedded behind the previous RM)."""
    rel = rel or eagl.relocs(d); sec = section_relocs(d)
    best = []
    for o in range(rm + 0x38, rm + 0x100, 4):
        if o not in rel or o not in sec: continue
        cnt, = struct.unpack_from('<I', d, 0x40 + o + 4)
        t = _records(d, rel[o], False)
        # last pair whose table covers the slots the vertices use (bott/hand parts list (table 0, n) first and the previous RM's table, up to 38 records, second)
        if 8 <= cnt <= 64 and len(t) >= need: best = t
    return best

def slots_needed(d, model, group):
    """Table records addressed by the vertex slots of a group (stream 16 = 4*slot-96, slots 14.. shifted by one; padding vertices are ignored)."""
    vb = {n.split(':::')[1]: v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__VB:::')}
    n, stride, data = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb['__GPvb_16_%d_%s' % (group, model)]); n //= stride
    n2, s2, _ = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb['__GPvb_12_%d_%s' % (group, model)]); n = min(n, n2 // s2)
    b = [(struct.unpack_from('<h', d, 0x40 + data + 2 * i)[0] + 96) // 4 for i in range(n)]
    return max(x if x < 14 else x - 1 for x in b if 0 <= x <= 32) + 1

def _records(d, o, trim=True):
    out = []
    while o + 16 <= len(d) - 0x40:
        w0, w1, w2, idf = struct.unpack_from('<4f', d, 0x40 + o)
        u = int(idf) if 0 <= idf < 4e9 else -1
        if u != idf or min(w0, w1, w2) < 0 or abs(w0 + w1 + w2 - 1) > 0.02 and (w0, w1, w2, u) != (0, 0, 0, 0): break
        out.append(((w0, w1, w2), ((u >> 24) & 255, (u >> 16) & 255, (u >> 8) & 255)))
        o += 16
    while trim and out and out[-1][0] == (0, 0, 0): out.pop()  # unused trailing records are all zero
    return out

if __name__ == '__main__':
    d = eagl.load(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else sys.argv[1][:-4] + '.orl')
    for v, _, n, sh in eagl.symbols(d):
        if sh == 1 and n.startswith('__RM:::__GP_RM_'):
            g = n.split(':::')[1][len('__GP_RM_'):].rsplit('_', 1)
            t = blend_table(d, v, need=slots_needed(d, g[0], int(g[1])))
            print(n.split(':::')[1], len(t), 'slots')
            for i, (w, b) in enumerate(t): print('  %2d %s %s' % (i, tuple(round(x, 2) for x in w), b))
