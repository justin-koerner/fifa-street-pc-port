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

def group_shapes(d):
    """{group number: texture name} from each __RM object's relocation to its TAR symbol (SHAPENAME=<name>,1) - the texture slot the game binds for that group."""
    shoff, = struct.unpack_from('<I', d, 0x20)
    shnum, shstr = struct.unpack_from('<HH', d, 0x30)
    secs = [struct.unpack_from('<10I', d, shoff + i * 40) for i in range(shnum)]
    ss = secs[shstr]; names = d[ss[4]:ss[4] + ss[5]]
    sec = {names[s[0]:names.index(b'\0', s[0])].decode(): s for s in secs}
    st, stt = sec['.symtab'], sec['.strtab']
    sy = [(d[stt[4] + n:d.index(b'\0', stt[4] + n)].decode() if n else '', val, shn) for n, val, _, _, _, shn in (struct.unpack_from('<IIIBBH', d, st[4] + i * 16) for i in range(st[5] // 16))]
    rd = next(x for x in secs if x[1] == 9)
    ents = [struct.unpack_from('<II', d, rd[4] + 8 * j) for j in range(rd[5] // 8)]
    out = {}
    for name, val, shn in sy:
        if shn == 1 and name.startswith('__RM:::'):
            for off, info in ents:
                t = sy[info >> 8][0]
                if val <= off < val + 0x60 and sy[info >> 8][2] == 0 and 'SHAPENAME=' in t:
                    out[int(name.rsplit('_', 1)[1])] = t.split('SHAPENAME=')[1].split(',')[0]
    return out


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
    """Write each __RM mesh as OBJ: per group (__GPvb_<stream>_<group>_<model>) the lowest stream with stride 12 = xyz and the lowest with stride 8 = uv
    (characters: 12/13, stadium: 7/8); faces come from the RM's index list as a triangle strip (checked on 63 character models and pitch.ord)."""
    groups = {}
    for v, _, n, sh in symbols(d):
        if sh == 1 and n.startswith('__VB:::__GPvb_'):
            st, g, model = n.split(':::')[1].split('_', 5)[3:]
            groups.setdefault((model, int(g)), {})[int(st)] = v
    rms = {n.split(':::')[1][len('__GP_RM_'):]: n for v, _, n, sh in symbols(d) if sh == 1 and n.startswith('__RM:::')}
    base, vbase = 0x40, 0
    for (model, g), streams in sorted(groups.items()):
        def stream(want):
            for st in sorted(streams):
                size, stride, data = struct.unpack_from('<xxxxIIxxxxI', d, base + streams[st])
                if stride == want:
                    return size // stride, base + data
        pos, uv = stream(12), stream(8)
        if not pos or not uv:
            continue
        n, p = pos; uvp = uv[1]
        vs = [struct.unpack_from('<3f', d, p + 12 * i) for i in range(n)]
        for i in range(n):
            out.write('v %f %f %f' % vs[i] + chr(10))
            out.write('vt %f %f' % struct.unpack_from('<2f', d, uvp + 8 * i) + chr(10))
        try:
            ix, _ = draw_indices(d, rms[f'{model}_{g}'], n)
        except (ValueError, KeyError):
            ix = []
        for i in range(len(ix) - 2):
            t = (ix[i], ix[i + 1], ix[i + 2]) if i % 2 == 0 else (ix[i + 1], ix[i], ix[i + 2])
            if len(set(t)) == 3:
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
