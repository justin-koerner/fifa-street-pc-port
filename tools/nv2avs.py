"""Disassemble Xbox NV2A vertex-shader microcode as stored in EAGL <name>__EAGLMicroCodeVS symbols
(u32 header, then n * 4 dwords (header bits 8.. hold n), u32 0xffffffff).  Field layout after xemu's vsh.c; unverified against hardware.
Usage: nv2avs.py <mat.o|model.ord> [<model.orl>] [symbol-substring]"""
import struct, sys
import eagl

MAC = 'nop mov mul add mad dp3 dph dp4 dst min max slt sge arl'.split()
ILU = 'nop mov rcp rcc rsq exp log lit'.split()
OREG = {0: 'oPos', 3: 'oD0', 4: 'oD1', 5: 'oFog', 6: 'oPts', 7: 'oB0', 8: 'oB1', 9: 'oT0', 10: 'oT1', 11: 'oT2', 12: 'oT3'}

def f(w, lo, n):
    return (w >> lo) & ((1 << n) - 1)

def swz(w, lo):
    return ''.join('xyzw'[f(w, lo - 2 * i, 2)] for i in range(4))

def src(neg, mux, r, w, c, s):
    if mux == 1: n = 'r%d' % r
    elif mux == 2: n = 'v%d' % f(w[1], 9, 4)
    elif mux == 3: n = 'c[%d]' % (f(w[1], 13, 8) - 96)
    else: n = '?'
    sw = '' if s == 'xyzw' else '.' + s
    return ('-' if neg else '') + n + sw

def disasm(code):
    n = f(code[0], 8, 16) if False else (len(code) - 2) // 4
    out = []
    for i in range(n):
        w = code[1 + 4 * i:5 + 4 * i]
        mac, ilu = f(w[1], 21, 4), f(w[1], 25, 3)
        a = src(f(w[1], 8, 1), f(w[2], 26, 2), f(w[2], 28, 4), w, 0, swz(w[1], 6))
        b = src(f(w[2], 25, 1), f(w[2], 11, 2), f(w[2], 13, 4), w, 0, swz(w[2], 23))
        cr = (f(w[2], 0, 2) << 2) | f(w[3], 30, 2)
        c = src(f(w[2], 10, 1), f(w[3], 28, 2), cr, w, 0, swz(w[2], 8))
        m = lambda v: ''.join(ch for ch, bit in zip('xyzw', (8, 4, 2, 1)) if v & bit)
        dst = []
        if mac:
            if f(w[3], 24, 4): dst.append('%s r%d.%s' % (MAC[mac], f(w[3], 20, 4), m(f(w[3], 24, 4))))
            if f(w[3], 12, 4) and not f(w[3], 2, 1):
                t = OREG.get(f(w[3], 3, 8), 'o%d' % f(w[3], 3, 8)) if f(w[3], 11, 1) else 'c[%d]' % (f(w[3], 3, 8) - 96)
                dst.append('%s %s.%s' % (MAC[mac], t, m(f(w[3], 12, 4))))
            ops = {'mov': (a,), 'arl': (a,), 'mul': (a, b), 'add': (a, c), 'mad': (a, b, c), 'dp3': (a, b), 'dph': (a, b), 'dp4': (a, b), 'dst': (a, b), 'min': (a, b), 'max': (a, b), 'slt': (a, b), 'sge': (a, b)}[MAC[mac]]
            out.append('%2d  %s  <- %s' % (i, ' + '.join(dst) or MAC[mac] + ' (no dest)', ', '.join(ops)))
        if ilu:
            t = 'r1.' + m(f(w[3], 16, 4)) if f(w[3], 16, 4) else ''
            if f(w[3], 12, 4) and f(w[3], 2, 1):
                t += ' + %s.%s' % (OREG.get(f(w[3], 3, 8), 'o%d' % f(w[3], 3, 8)), m(f(w[3], 12, 4)))
            out.append('%2d  %s %s <- %s' % (i, ILU[ilu], t, c))
        if not mac and not ilu: out.append('%2d  nop' % i)
        if f(w[3], 0, 1): out[-1] += '   ; FINAL'
    return out

if __name__ == '__main__':
    d = eagl.load(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 and not sys.argv[2].startswith('@') else None)
    pat = sys.argv[-1] if len(sys.argv) > 2 and (sys.argv[-1].startswith('@')) else ''
    pat = pat[1:]
    sy = sorted((v, s, n) for v, s, n, sh in eagl.symbols(d) if sh == 1)
    for k, (v, s, n) in enumerate(sy):
        if n.endswith('MicroCodeVS') and pat in n:
            end = sy[k + 1][0] if k + 1 < len(sy) else len(d) - 0x40
            code = struct.unpack_from('<%dI' % ((end - v) // 4), d, 0x40 + v)
            cnt = f(code[0], 0, 32)
            # cut at the 0xffffffff terminator
            if 0xffffffff in code: code = code[:code.index(0xffffffff) + 1]
            print('== %s (%d dwords)' % (n, len(code)))
            print('\n'.join(disasm(code)))
