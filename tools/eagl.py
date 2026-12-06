"""List the symbols of an EAGL model: <name>.ord + <name>.orl are one ELF32 relocatable
(.ord = file start up to .data end, .orl = the rest: .rel.data, .shstrtab, .symtab, .strtab)
and <name>_morph.o is a complete ELF.  Usage: eagl.py <name.ord> [<name.orl>]"""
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

if __name__ == '__main__':
    d = load(*sys.argv[1:3])
    for val, size, name, shndx in sorted(symbols(d), key=lambda s: (s[3], s[0])):
        print(f'{val:#08x} {size:6d} sec{shndx} {name}')
