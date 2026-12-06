"""Character skin blend tables of EAGL models. Every character __RM object carries a table of 16-byte records
(float w0, w1, w2, float packed ids = b0<<24 | b1<<16 | b2<<8); vertex stream 16 (s16 = 4*slot - 96) selects a record and the
VS blends the bone matrices: M(slot) = w0*bone[b0] + w1*bone[b1] + w2*bone[b2] (engine: FUN_001a0440, 3 bones max, weights sum to 1).
The table starts right after the RM's pointer/count pair chain; the engine gets it from the RM command list (op 0x1f).
Usage: skin.py <model.ord> [<model.orl>]   (bone names come from skel0000 when ../workspace/extract/sk/models exists)"""
import struct, sys
import eagl

def blend_table(d, rm, rel=None):
    """List of (weights(3), bone ids(3)) for the __RM symbol at .data offset `rm`; slot index = list index.
    The table follows the RM's (pointer, count) pair array: its first record starts 4 bytes after the last relocated pointer of the pair chain."""
    rel = rel or eagl.relocs(d)
    ks = sorted(k - rm for k in rel if rm <= k < rm + 0x100)
    chain = [k for k in ks if k >= 0x30]
    end = chain[0]
    for k in chain[1:]:
        if k - end != 8: break
        end = k
    for gap in (4, 8, 12, 16):  # 0..3 padding words between the last pointer and the first record
        out = _records(d, rm + end + gap)
        if len(out) > 1: return out
    return out

def _records(d, o):
    out = []
    while o + 16 <= len(d) - 0x40:
        w0, w1, w2, idf = struct.unpack_from('<4f', d, 0x40 + o)
        u = int(idf) if 0 <= idf < 4e9 else -1
        if u != idf or u & 0xff or min(w0, w1, w2) < 0 or abs(w0 + w1 + w2 - 1) > 0.02 and (w0, w1, w2, u) != (0, 0, 0, 0): break
        out.append(((w0, w1, w2), ((u >> 24) & 255, (u >> 16) & 255, (u >> 8) & 255)))
        o += 16
    while out and out[-1][0] == (0, 0, 0): out.pop()
    return out

if __name__ == '__main__':
    d = eagl.load(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else sys.argv[1][:-4] + '.orl')
    for v, _, n, sh in eagl.symbols(d):
        if sh == 1 and n.startswith('__RM:::__GP_RM_'):
            t = blend_table(d, v)
            print(n.split(':::')[1], len(t), 'slots')
            for i, (w, b) in enumerate(t): print('  %2d %s %s' % (i, tuple(round(x, 2) for x in w), b))
