"""Decode Xbox NV2A register-combiner pixel shaders as stored in EAGL <name>__EAGLMicroCodePS symbols
('PSB0' + 60 dwords of D3DPIXELSHADERDEF, field order verified against the data of mat.o: combiner inputs/outputs/
count line up for Gouraud/MVPTexture/TextureApt; bit layouts from xemu pgraph (UNVERIFIED on hardware)).
Usage: xps.py <mat.o|model.ord [model.orl]> [@symbol-substring]"""
import struct, sys
import eagl

REG = {0: '0', 1: 'c0', 2: 'c1', 3: 'fog', 4: 'v0', 5: 'v1', 8: 't0', 9: 't1', 10: 't2', 11: 't3',
       12: 'spare0', 13: 'spare1', 14: 'sum', 15: 'ef'}
MAP = ['{}', '(1-{})', 'expand({})', '-expand({})', 'bias({})', '-bias({})', 'signed({})', '-signed({})']
SHIFT = ['', ' <<1', ' <<1 bias', ' <<2', ' >>1']
TEXMODE = {0: 'none', 1: 'project2d', 2: 'project3d', 3: 'cubemap', 4: 'passthru', 5: 'clipplane', 6: 'bumpenv',
           7: 'bumpenv_lum', 8: 'brdf', 9: 'dot_st', 10: 'dot_zw', 11: 'dot_reflect_diffuse', 12: 'dot_reflect_spec',
           13: 'dot_str_3d', 14: 'dot_str_cube', 15: 'dpndnt_ar', 16: 'dpndnt_gb', 17: 'dot_reflect_spec_const'}

def operand(b, rgb=True):
    reg, alpha, m = b & 15, (b >> 4) & 1, b >> 5
    n = REG.get(reg, '?%d' % reg)
    if reg and not rgb: n += '.a'
    elif reg and alpha: n += '.a'
    if reg == 0 and m in (0, 1): return '0' if m == 0 else '1'
    return MAP[m].format(n)

def inputs(w, rgb):
    return [operand((w >> s) & 255, rgb) if True else '' for s in (24, 16, 8, 0)]

def stage(name, i, inp, out, const):
    a, b, c, d = inputs(inp, name == 'rgb')
    ab_dst, cd_dst, sum_dst = (out >> 4) & 15, out & 15, (out >> 8) & 15
    dot_ab, dot_cd, mux = (out >> 13) & 1, (out >> 12) & 1, (out >> 14) & 1
    op = (out >> 15) & 7
    s = []
    ab = ('dot3(%s, %s)' if dot_ab else '%s * %s') % (a, b)
    cd = ('dot3(%s, %s)' if dot_cd else '%s * %s') % (c, d)
    if ab_dst: s.append('%s = %s' % (REG[ab_dst], ab))
    if cd_dst: s.append('%s = %s' % (REG[cd_dst], cd))
    if sum_dst: s.append('%s = (%s %s %s)%s' % (REG[sum_dst], ab, 'mux' if mux else '+', cd, SHIFT[op] if op < 5 else ' ?op%d' % op))
    return '  %s%d: %s' % (name, i, '; '.join(s) if s else 'nop')

def decode(code):
    if code[0] != 0x30425350: return ['not a PSB0 block']
    d = code[1:]
    ainp, fabcd, fefg = d[0:8], d[8], d[9]
    c0, c1, aout, rinp = d[10:18], d[18:26], d[26:34], d[34:42]
    cmp_, fc0, fc1, rout = d[42], d[43], d[44], d[45:53]
    cnt, texmodes, dotmap, intex, c0map, c1map, fcmap = d[53:60]
    n = cnt & 15
    L = ['combiners=%d countdword=%#x texmodes=%s' % (n, cnt, ','.join(TEXMODE.get((texmodes >> (5 * k)) & 31, '?') for k in range(4)))]
    if dotmap or intex: L.append('dotmapping=%#x inputtexture=%#x' % (dotmap, intex))
    for i in range(n):
        L.append('  const%d: c0=%08x c1=%08x' % (i, c0[i], c1[i]) if (c0[i] or c1[i]) else '')
        L.append(stage('rgb', i, rinp[i], rout[i], None))
        L.append(stage('a', i, ainp[i], aout[i], None))
    if not fabcd and not fefg:
        L.append('final: default (rgb = spare0, a = spare0.a) - assumption: all-zero final inputs mean unused')
        return [l for l in L if l]
    A, B, C, D = [operand((fabcd >> s) & 255) for s in (24, 16, 8, 0)]
    E, F, G = [operand((fefg >> s) & 255) for s in (24, 16, 8)]
    L.append('final: rgb = %s*%s + (1-%s)*%s + %s ; a = %s  [E*F=%s*%s, clamp_sum=%d comp_v1=%d comp_r0=%d] fc0=%08x fc1=%08x' %
             (A, B, A, C, D, G, E, F, fefg & 1, (fefg >> 1) & 1, (fefg >> 2) & 1, fc0, fc1))
    return [l for l in L if l]

def main():
    a = [x for x in sys.argv[1:] if not x.startswith('@')]
    key = ''.join(x[1:] for x in sys.argv[1:] if x.startswith('@'))
    d = eagl.load(a[0], a[1] if len(a) > 1 else None)
    sy = sorted((v, n) for v, s, n, sh in eagl.symbols(d) if sh == 1)
    for k, (v, n) in enumerate(sy):
        if 'MicroCodePS' in n and key in n:
            end = sy[k + 1][0] if k + 1 < len(sy) else len(d) - 0x40
            code = struct.unpack_from('<64I', d, 0x40 + v)
            print('== %s' % n)
            print('\n'.join(decode(code)))

if __name__ == '__main__':
    main()
