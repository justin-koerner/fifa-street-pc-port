"""Export skinned character parts + skeleton + a bank animation as one glTF 2.0 binary (.glb).
Every vertex gets its palette slot's blend as JOINTS_0/WEIGHTS_0 (tools/skin.py: up to 3 bones), joints = the 67 skel0000 bones with the file's inverse
bind matrices (our row-vector 4x4 floats are exactly glTF's column-major layout), node TRS = bind local pose, so a glTF viewer skins like the engine.
Animation: 0x12/0x13 chunks -> rotation channels, 0x14/0x15 translation slots (bone*12+8..10) -> translation channels; key time unit assumed to be frames
at 30 fps (unverified).  Usage: gltfplayer.py skel0000.ord bank.ord anim[,anim2] out.glb part.ord[+texture.png] ...  (PNG from tools/xsh.py export)"""
import json, struct, sys
import eagl, skin, skinpose as sp

FPS = 30.0

class Buf:
    def __init__(self): self.data = bytearray(); self.views = []; self.acc = []
    def add(self, raw, ctype, count, atype, target=None, mn=None, mx=None):
        while len(self.data) % 4: self.data.append(0)
        self.views.append(dict(buffer=0, byteOffset=len(self.data), byteLength=len(raw), **({'target': target} if target else {})))
        self.data += raw
        a = dict(bufferView=len(self.views) - 1, componentType=ctype, count=count, type=atype)
        if mn is not None: a['min'], a['max'] = mn, mx
        self.acc.append(a); return len(self.acc) - 1

def part_mesh(d, bones, inset=0.0):
    """glTF primitives (dict lists) of one part: one per skinned group."""
    rel = eagl.relocs(d)
    rms = {n.split(':::')[1][len('__GP_RM_'):]: v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__RM:::')}
    vb = {n.split(':::')[1]: v for v, _, n, sh in eagl.symbols(d) if sh == 1 and n.startswith('__VB:::')}
    out = []
    for k in sorted(vb):
        if not k.startswith('__GPvb_16_'): continue
        _, g, model = k.split('_', 5)[3:]
        t = skin.blend_table(d, rms[model + '_' + g], rel, skin.slots_needed(d, model, int(g)))
        n, stride, data = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb[k]); n //= stride
        n2, s2, pdata = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + vb['__GPvb_12_%s_%s' % (g, model)])
        n = min(n, n2 // s2)
        uv = vb.get('__GPvb_13_%s_%s' % (g, model))
        udata = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + uv)[2] if uv else None
        nv = vb.get('__GPvb_15_%s_%s' % (g, model)) if inset else None
        ndata = struct.unpack_from('<xxxxIIxxxxI', d, 0x40 + nv)[2] if nv else None
        pos, jw, tex = [], [], []
        for i in range(n):
            b = (struct.unpack_from('<h', d, 0x40 + data + 2 * i)[0] + 96) // 4
            ti = b if b < 14 else b - 1
            w, ids = t[ti] if 0 <= ti < len(t) else ((1, 0, 0), (0, 0, 0))
            p3 = struct.unpack_from('<3f', d, 0x40 + pdata + 12 * i)
            if ndata is not None: p3 = tuple(c - inset * k for c, k in zip(p3, struct.unpack_from('<3f', d, 0x40 + ndata + 12 * i)))
            pos.append(p3)
            jw.append((ids, w))
            tex.append(struct.unpack_from('<2f', d, 0x40 + udata + 8 * i) if udata else (0, 0))
        ix, _ = eagl.draw_indices(d, '__RM:::__GP_RM_%s_%s' % (model, g), n)
        tri = []
        for j, (a, b, c) in enumerate(zip(ix, ix[1:], ix[2:])):
            if a != b and b != c and a != c and max(a, b, c) < n: tri += [a, b, c] if j % 2 == 0 else [b, a, c]
        out.append((model + '_' + g, pos, jw, tex, tri))
    return out

def build(skel, bank, names, parts, out):
    bones = sp.load_skeleton(skel)
    B = Buf(); nodes, meshes = [], []
    for i, b in enumerate(bones):
        nodes.append(dict(name='bone%d' % i, translation=list(b['pos']), rotation=list(b['quat'])))
    for i, b in enumerate(bones):
        if b['parent'] >= 0: nodes[b['parent']].setdefault('children', []).append(i)
    roots = [i for i, b in enumerate(bones) if b['parent'] < 0]
    ibm = B.add(struct.pack('<%df' % (16 * len(bones)), *[x for b in bones for x in b['inv']]), 5126, len(bones), 'MAT4')
    skins = [dict(joints=list(range(len(bones))), inverseBindMatrices=ibm, skeleton=roots[0])]
    mesh_nodes = []
    images, textures, materials = [], [], []
    for pf in parts:
        pf, _, inset = pf.partition('@'); pf, _, png = pf.partition('+'); mat = None  # part.ord[+texture.png][@inset]: inset = push vertices inward along the normal (layers under a kit)
        if png:  # part.ord+texture.png: one base-colour material for the whole part
            raw = open(png, 'rb').read(); vi = len(B.views); B.add(raw, 5121, len(raw), 'SCALAR'); B.acc.pop()
            images.append(dict(bufferView=vi, mimeType='image/png')); textures.append(dict(source=len(images) - 1))
            materials.append(dict(pbrMetallicRoughness=dict(baseColorTexture=dict(index=len(textures) - 1), metallicFactor=0, roughnessFactor=1), alphaMode='MASK', alphaCutoff=0.5, doubleSided=True)); mat = len(materials) - 1
        d = eagl.load(pf, pf[:-4] + '.orl'); prims = []
        for name, pos, jw, tex, tri in part_mesh(d, bones, float(inset or 0)):
            if not tri: continue
            J = struct.pack('<%dH' % (4 * len(jw)), *[x for ids, w in jw for x in (list(ids) + [0])[:4]])
            W = struct.pack('<%df' % (4 * len(jw)), *[x for ids, w in jw for x in (list(w) + [0])[:4]])
            P = struct.pack('<%df' % (3 * len(pos)), *[c for p in pos for c in p])
            mn = [min(p[i] for p in pos) for i in range(3)]; mx = [max(p[i] for p in pos) for i in range(3)]
            prims.append(dict(attributes=dict(POSITION=B.add(P, 5126, len(pos), 'VEC3', 34962, mn, mx), JOINTS_0=B.add(J, 5123, len(jw), 'VEC4', 34962),
                                              WEIGHTS_0=B.add(W, 5126, len(jw), 'VEC4', 34962),
                                              TEXCOORD_0=B.add(struct.pack('<%df' % (2 * len(tex)), *[c for t in tex for c in t]), 5126, len(tex), 'VEC2', 34962)),
                              indices=B.add(struct.pack('<%dI' % len(tri), *tri), 5125, len(tri), 'SCALAR', 34963), **({'material': mat} if mat is not None else {})))
        meshes.append(dict(name=pf.replace('\\', '/').split('/')[-1][:-4], primitives=prims))
        nodes.append(dict(name=meshes[-1]['name'], mesh=len(meshes) - 1, skin=0)); mesh_nodes.append(len(nodes) - 1)
    samplers, channels = [], []
    import animexport
    anim = animexport.export(eagl.load(bank, bank[:-4] + '.orl'))
    for nm in names:
        for c in anim[nm]['chunks']:
            tm = B.add(struct.pack('<%df' % len(c['times']), *[x / FPS for x in c['times']]), 5126, len(c['times']), 'SCALAR', None, [c['times'][0] / FPS], [c['times'][-1] / FPS])
            if c['type'] in (0x12, 0x13):
                for k, b in enumerate(c['bones']):
                    q = [tuple(c['quat'][f][k]) for f in range(len(c['times']))]
                    samplers.append(dict(input=tm, output=B.add(struct.pack('<%df' % (4 * len(q)), *[x for v in q for x in v]), 5126, len(q), 'VEC4'), interpolation='LINEAR'))
                    channels.append(dict(sampler=len(samplers) - 1, target=dict(node=b, path='rotation')))
            elif c['type'] in (0x14, 0x15):
                per = {}
                for k, slot in enumerate(c['slots']):
                    b, fld = divmod(slot, 12)
                    if 8 <= fld <= 10: per.setdefault(b, {})[fld - 8] = k
                for b, comp in per.items():
                    tr = [tuple(c['values'][f][comp[i]] if i in comp else bones[b]['pos'][i] for i in range(3)) for f in range(len(c['times']))]
                    samplers.append(dict(input=tm, output=B.add(struct.pack('<%df' % (3 * len(tr)), *[x for v in tr for x in v]), 5126, len(tr), 'VEC3'), interpolation='LINEAR'))
                    channels.append(dict(sampler=len(samplers) - 1, target=dict(node=b, path='translation')))
    g = dict(asset=dict(version='2.0', generator='fifa-street-pc-port tools/gltfplayer.py'), scene=0, scenes=[dict(nodes=roots + mesh_nodes)], nodes=nodes,
             meshes=meshes, skins=skins, **({'images': images, 'textures': textures, 'materials': materials} if images else {}), buffers=[dict(byteLength=len(B.data))], bufferViews=B.views, accessors=B.acc,
             animations=[dict(name=','.join(names), samplers=samplers, channels=channels)])
    js = json.dumps(g, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4); bin_ = bytes(B.data) + b'\0' * (-len(B.data) % 4)
    with open(out, 'wb') as f:
        f.write(struct.pack('<4sII', b'glTF', 2, 12 + 8 + len(js) + 8 + len(bin_)) + struct.pack('<I4s', len(js), b'JSON') + js + struct.pack('<I4s', len(bin_), b'BIN\0') + bin_)
    print('wrote', out, len(meshes), 'meshes', len(channels), 'channels', len(B.data), 'bytes')

if __name__ == '__main__':
    build(sys.argv[1], sys.argv[2], sys.argv[3].split(','), sys.argv[5:], sys.argv[4])
