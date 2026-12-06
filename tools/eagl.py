"""List the symbols of an EAGL model: <name>.ord + <name>.orl are one ELF32 relocatable
(.ord = file start up to .data end, .orl = the rest: .rel.data, .shstrtab, .symtab, .strtab)
and <name>_morph.o is a complete ELF.  Usage: eagl.py <name.ord> [<name.orl>]   |   eagl.py obj <name.ord> <name.orl> > mesh.obj"""
import struct, sys

def load(ord_path, orl_path=None):
    d = open(ord_path, 'rb').read()
    if orl_path:
        d += open(orl_path, 'rb').read()
    return d

def symbols(d):
    shoff, = struct.unpack_from('<I', d, 0x20)
    shnum, shstr = struct.unpack_from('<HH', d, 0x30)
    secs = [struct.unpack_from('<10I', d, shoff + i * 40) for i in range(shnum)]
    ss = secs[shstr]
    names = d[ss[4]:ss[4] + ss[5]]
    sec = {names[s[0]:names.index(b'\0', s[0])].decode(): s for s in secs}
    st, stt = sec['.symtab'], sec['.strtab']
    for i in range(st[5] // 16):
        n, val, size, info, _, shndx = struct.unpack_from('<IIIBBH', d, st[4] + i * 16)
        if n:
            yield val, size, d[stt[4] + n:d.index(b'\0', stt[4] + n)].decode(), shndx

def relocs(d):
    """Return {offset in .data: target value read from the file} for every .rel.data entry (offsets are .data-relative)."""
    shoff, = struct.unpack_from('<I', d, 0x20)
    shnum, = struct.unpack_from('<H', d, 0x30)
    for i in range(shnum):
        s = struct.unpack_from('<10I', d, shoff + i * 40)
        if s[1] == 9:
            return {struct.unpack_from('<I', d, s[4] + 8 * j)[0]: struct.unpack_from('<I', d, 0x40 + struct.unpack_from('<I', d, s[4] + 8 * j)[0])[0] for j in range(s[5] // 8)}
    return {}

def draw_indices(d, rm, nverts):
    """(index list, count) of a __RM symbol. The RM object is {cmd list ptr, n, pairs...}; op 14 reads a u16 strip index list through a
    relocated pointer, and the draw count (op 2) is the u32 0x20 bytes before the list (seen in star0001/star0007/tops files;
    RMs without op 2 keep it there too). The right pointer is found by validation: count fits and all indices are < nverts."""
    syms = {n: v for v, _, n, sh in symbols(d) if sh == 1}
    rel = relocs(d)
    for o in range(syms[rm] + 8, syms[rm] + 0x100, 4):
        idx = rel.get(o, 0)
        if idx < 0x40:
            continue
        count, = struct.unpack_from('<I', d, 0x40 + idx - 0x20)
        if 2 < count < 65536 and 0x40 + idx + 2 * count <= len(d):
            ix = struct.unpack_from('<%dH' % count, d, 0x40 + idx)
            if max(ix) < nverts and len(set(ix)) > count // 4:
                return list(ix), count
    raise ValueError(rm)

def to_obj(d, out):
    """Write each __RM mesh as OBJ: stream 12 = xyz, 13 = uv, faces from the RM's index list as a triangle strip (layout verified on star0001-head only)."""
    syms = {n.split(':::')[1]: v for v, _, n, sh in symbols(d) if sh == 1 and n.startswith('__VB')}
    rms = {n.rsplit('_', 1)[1]: n for v, _, n, sh in symbols(d) if sh == 1 and n.startswith('__RM')}
    base, vbase = 0x40, 0
    for name in sorted(syms):
        if not name.startswith('__GPvb_12_'):
            continue
        tail = name.split('_', 4)[4]; k = tail.split('_')[0]
        def stream(a):
            size, stride, data = struct.unpack_from('<xxxxIIxxxxI', d, base + syms[f'__GPvb_{a}_{tail}'])
            return size // stride, stride, base + data
        n, _, p = stream(12); _, _, uvp = stream(13)
        pos = [struct.unpack_from('<3f', d, p + 12 * i) for i in range(n)]
        for i in range(n):
            out.write('v %f %f %f' % pos[i] + chr(10))
            out.write('vt %f %f' % struct.unpack_from('<2f', d, uvp + 8 * i) + chr(10))
        ix, _ = draw_indices(d, next(r for r in rms.values() if r.endswith('_' + k)), n)
        for i in range(len(ix) - 2):
            t = (ix[i], ix[i + 1], ix[i + 2]) if i % 2 == 0 else (ix[i + 1], ix[i], ix[i + 2])
            if len(set(t)) == 3 and max(t) < n:
                out.write('f ' + ' '.join(f'{vbase + x + 1}/{vbase + x + 1}' for x in t) + chr(10))
        vbase += n

def rm_commands(d, name):
    """Yield (opcode, args) of a __RM symbol's command list: u16 length (words), u16 opcode (slot of the engine's eagl_command_vtbl)."""
    sym = {n: v for v, _, n, sh in symbols(d) if sh == 1}[name]
    p = 0x40 + struct.unpack_from('<I', d, 0x40 + sym)[0]
    while (w := struct.unpack_from('<I', d, p)[0]):
        n, op = w & 0xffff, w >> 16
        yield op, struct.unpack_from('<%dI' % (n - 1), d, p + 4)
        p += 4 * n

if __name__ == '__main__':
    if sys.argv[1] == 'rm':
        d = load(*sys.argv[2:4])
        for n in sorted(n for _, _, n, sh in symbols(d) if sh == 1 and n.startswith('__RM')):
            print(n)
            for op, args in rm_commands(d, n): print('  op %2d' % op, ' '.join('%x' % a for a in args))
        sys.exit()
    if sys.argv[1] == 'obj':
        to_obj(load(*sys.argv[2:4]), sys.stdout); sys.exit()
    d = load(*sys.argv[1:3])
    for val, size, name, shndx in sorted(symbols(d), key=lambda s: (s[3], s[0])):
        print(f'{val:#08x} {size:6d} sec{shndx} {name}')
