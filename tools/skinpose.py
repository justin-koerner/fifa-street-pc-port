"""Pose a skinned character part (tops/hair/head .ord) and write an OBJ. Engine formula (eagl_skeleton_build_skin_matrices, verified in
decompilation): skin(bone) = inverse_bind(bone) x world_pose(bone) (row vectors: bind space -> bone space -> posed world; the engine multiplies in the other operand order for its own matrix layout, inverse bind = 4x4 at skeleton record +0x30);
slot matrix = sum w_k * skin(b_k) (tools/skin.py); vertex = v x slot matrix.  Rotation convention (quaternion -> matrix) is checked by the
self-test: world_bind x inverse_bind must be identity.  Usage: skinpose.py skel0000.ord [part.ord out.obj [bank.ord anim[,anim2] key]]"""
import struct, sys, json
import eagl, skin

def mm(a, b):  # 4x4 row-major, row vectors: a x b
    return [sum(a[4 * i + k] * b[4 * k + j] for k in range(4)) for i in range(4) for j in range(4)]

def rot(q, s=(1, 1, 1)):
    x, y, z, w = q
    r = [[1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)],
         [2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)],
         [2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)]]
    return r

def local(q, p, s):
    r = rot(q)
    return [r[0][0] * s[0], r[0][1] * s[0], r[0][2] * s[0], 0, r[1][0] * s[1], r[1][1] * s[1], r[1][2] * s[1], 0,
            r[2][0] * s[2], r[2][1] * s[2], r[2][2] * s[2], 0, p[0], p[1], p[2], 1]

def load_skeleton(path):
    d = eagl.load(path, path[:-4] + '.orl')
    sk = next(v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__Skeleton'))
    n, = struct.unpack_from('<I', d, 0x40 + sk + 8)
    bones = []
    for i in range(n):
        o = 0x40 + sk + 0x10 + 0x70 * i
        s = struct.unpack_from('<3f', d, o); par, = struct.unpack_from('<i', d, o + 0xc)
        bones.append(dict(scale=s, parent=par, quat=struct.unpack_from('<4f', d, o + 0x10), pos=struct.unpack_from('<3f', d, o + 0x20),
                          inv=list(struct.unpack_from('<16f', d, o + 0x30))))
    return bones

def skin_matrices(bones, quats=None, trans=None):
    """quats: {bone: (x,y,z,w)} overriding the bind local rotation. Returns the 16-float skin matrix per bone."""
    world, out = [], []
    for i, b in enumerate(bones):
        q = (quats or {}).get(i, b['quat'])
        l = local(q, (trans or {}).get(i, b['pos']), (1, 1, 1))
        world.append(l if b['parent'] < 0 else mm(l, world[b['parent']]))
        out.append(mm(b['inv'], world[i]))
    return out

def slot_matrix(sm, rec):
    (w, ids) = rec
    m = [0.0] * 16
    for wk, b in zip(w, ids):
        if wk: m = [a + wk * c for a, c in zip(m, sm[b])]
    return m

def part_vertices(d, sm, quats=None):
    """{group: [(x,y,z)...]} posed vertex positions of every skinned group of a part."""
    rel = eagl.relocs(d)
    rms = {n.split(':::')[1][len('__GP_RM_'):]: v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__RM:::')}
    vb = {n.split(':::')[1]: v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__VB:::')}
    res = {}
    for k in vb:
        if not k.startswith('__GPvb_16_'): continue
        st, g, model = k.split('_', 5)[3:]
        t = skin.blend_table(d, rms[model + '_' + g], rel, skin.slots_needed(d, model, int(g)))
        n, stride, data = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb[k]); n //= stride
        _, _, pdata = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb['__GPvb_12_%s_%s' % (g, model)])
        cache, pts = {}, []
        for i in range(n):
            b = (struct.unpack_from('<h', d, 0x40 + data + 2 * i)[0] + 96) // 4
            ti = b if b < 14 else b - 1
            if ti not in cache:  # padding vertices (huge slot) and groups whose table was not found stay unposed
                cache[ti] = slot_matrix(sm, t[ti]) if 0 <= ti < len(t) else [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
            m = cache[ti]; x, y, z = struct.unpack_from('<3f', d, 0x40 + pdata + 12 * i)
            pts.append(tuple(x * m[j] + y * m[4 + j] + z * m[8 + j] + m[12 + j] for j in range(3)))
        res[(model, int(g))] = pts
    return res

def sane(c, k):
    """ponytail: stopgap, NOT the game's method. In every 0x14 chunk with >= 3 channels (DEF_BANK: 34 of 34) channel index 2 has garbage record
    parameters (base ~1e22 / scale ~1e19; it lands on bone 19/17/65 translation x). The game evaluator (FUN_001aced0, init FUN_001acd20) has no
    special case and no mask on this path, so the game most likely poses those bones at ~1e19 too (eye/face mesh clipped away; unverified).
    We keep the rest translation instead so viewers do not show a spike. Upgrade: drop this to reproduce the game, or find the real handling."""
    return all(abs(f[k]) < 1e4 for f in c['values'])

def _key(times, t):
    """(i, j, u): key indices around time t and the blend factor (clamped to the first/last key)."""
    if t <= times[0]: return 0, 0, 0.0
    for i in range(len(times) - 1):
        if t < times[i + 1]: return i, i + 1, (t - times[i]) / (times[i + 1] - times[i])
    return len(times) - 1, len(times) - 1, 0.0

def _nlerp(a, b, u):  # ponytail: normalised lerp instead of slerp (keys are close), upgrade if joints visibly speed up
    if sum(x * y for x, y in zip(a, b)) < 0: b = tuple(-x for x in b)
    q = [x + (y - x) * u for x, y in zip(a, b)]
    n = sum(x * x for x in q) ** .5
    return tuple(x / n for x in q)

def anim_pose(bank, names, time):
    """({bone: quat}, {bone: (x,y,z)}) at `time` (in the animation's key time units, linearly blended between keys) from the chunks of the named
    animations (e.g. ['x_e', 'x_r']).  0x12/0x13 give rotations; 0x14/0x15 give float channels addressed by slot = bone*12 + field
    (fields 8..10 = translation xyz, as in the engine's 12-float pose record). Missing translation components keep the bind value."""
    import animexport
    a = animexport.export(eagl.load(bank, bank[:-4] + '.orl'))
    q, t = {}, {}
    for name in names:
        for c in a[name]['chunks']:
            i, j, u = _key(c['times'], time)
            if c['type'] in (0x12, 0x13):
                for k, b in enumerate(c['bones']): q[b] = _nlerp(c['quat'][i][k], c['quat'][j][k], u)
            elif c['type'] in (0x14, 0x15):
                for k, slot in enumerate(c['slots']):
                    b, fld = divmod(slot, 12)
                    if 8 <= fld <= 10 and sane(c, k): t.setdefault(b, {})[fld - 8] = c['values'][i][k] * (1 - u) + c['values'][j][k] * u
    return q, t


def with_bind_pos(bones, t):
    return {b: tuple(c.get(i, bones[b]['pos'][i]) for i in range(3)) for b, c in t.items()}

def write_obj(d, pts, out):
    lines, base = [], 0
    for (model, g), p in sorted(pts.items()):
        ix, _ = eagl.draw_indices(d, '__RM:::__GP_RM_%s_%d' % (model, g), len(p))
        lines += ['v %f %f %f' % v for v in p] + ['g %s_%d' % (model, g)]
        for k, (a, b, c) in enumerate(zip(ix, ix[1:], ix[2:])):
            if a != b and b != c and a != c:  # triangle strip, alternate winding
                lines.append('f %d %d %d' % tuple(x + 1 + base for x in ((a, b, c) if k % 2 == 0 else (b, a, c))))
        base += len(p)
    open(out, 'w').write(chr(10).join(lines) + chr(10))

if __name__ == '__main__':
    bones = load_skeleton(sys.argv[1])
    sm0 = skin_matrices(bones)
    print('bind self-test: max |skin - I| = %.4f' % max(abs(sm0[i][j] - (1.0 if j % 5 == 0 else 0.0)) for i in range(len(bones)) for j in range(16)))
    if len(sys.argv) > 3:
        d = eagl.load(sys.argv[2], sys.argv[2][:-4] + '.orl')
        q, t = anim_pose(sys.argv[4], sys.argv[5].split(','), float(sys.argv[6])) if len(sys.argv) > 6 else (None, None)
        write_obj(d, part_vertices(d, skin_matrices(bones, q, with_bind_pos(bones, t) if t else None)), sys.argv[3])
