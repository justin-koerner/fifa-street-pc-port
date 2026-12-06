"""Dump the structure of an Apt movie (.apt): apt.py FILE.apt
Verified on f_BOOT_i_0400.apt only (layout inferred from the hex dump, compatible with the public OpenSAGE description of Apt):
 header: "Apt Data:" 36 1a 00, the movie record (type 9 + signature) is found by search; its character pointer table is at movie+0x18
 character: u32 type (1 shape, 5 sprite, 9 movie), u32 signature 0x09876543, then type fields
  movie : frames count, frames ptr, pad, characters count, characters ptr, screen w/h (float as u32), ...
  sprite: frame count, frames ptr, ...      shape: bounds (4 floats), geometry id
 frame = {item count, items ptr}; item = u32 type (1 action, 3 place object, 5 background colour ...) + fields
 action stream: opcode bytes (SWF AS1 numbering); opcodes >= 0x80 are followed by padding to 4 bytes and u32 arguments"""
import struct, sys

OPS = {0x04: 'NextFrame', 0x05: 'PrevFrame', 0x06: 'Play', 0x07: 'Stop', 0x0a: 'Add', 0x0b: 'Subtract', 0x0c: 'Multiply', 0x0d: 'Divide',
       0x12: 'Not', 0x13: 'StringEquals', 0x17: 'Pop', 0x1c: 'GetVariable', 0x1d: 'SetVariable', 0x20: 'SetTarget2', 0x21: 'StringAdd',
       0x22: 'GetProperty', 0x23: 'SetProperty', 0x3d: 'CallFunction', 0x3c: 'DefineLocal', 0x40: 'NewObject', 0x4e: 'GetMember',
       0x4f: 'SetMember', 0x52: 'CallMethod', 0x49: 'Equals2', 0x9d: 'If', 0x99: 'Jump', 0x96: 'Push', 0x88: 'ConstantPool',
       0x9a: 'GetURL2', 0x81: 'GotoFrame', 0x8b: 'SetTarget', 0x8c: 'GotoLabel', 0x8e: 'DefineFunction2', 0x9f: 'GotoFrame2', 0x00: 'End'}

d = open(sys.argv[1], 'rb').read()
w = lambda o: struct.unpack_from('<I', d, o)[0]

def actions(o, indent):
    while o < len(d):
        op = d[o]; o += 1
        if op == 0: print(indent + 'End'); return
        if op < 0x80: print(indent + OPS.get(op, '0x%02x' % op)); continue
        o = (o + 3) & ~3
        n = {0x88: 2, 0x96: 2, 0x9a: 1, 0x9d: 1, 0x99: 1, 0x81: 1, 0x8b: 1, 0x8c: 1, 0x9f: 1}.get(op, 1)
        print(indent + OPS.get(op, '0x%02x' % op), [hex(w(o + 4 * i)) for i in range(n)]); o += 4 * n

def frames(o, n, indent):
    for i in range(n):
        cnt, ptr = w(o + 8 * i), w(o + 8 * i + 4)
        print(f'{indent}frame {i}: {cnt} items')
        for j in range(cnt):
            it = w(ptr + 4 * j); t = w(it)
            print(f'{indent}  item @{it:#x} type {t}', end=' ')
            if t == 1: print('action @', hex(w(it + 4))); actions(w(it + 4), indent + '    ')
            elif t == 3: print('place depth', w(it + 8), 'char', w(it + 12), 'flags', hex(w(it + 4)))
            elif t == 5: print('background', hex(w(it + 4)))
            else: print()

movie = d.index(struct.pack('<II', 9, 0x09876543))  # ponytail: the header does not point at the movie in every file; the 9/signature pair is unique enough
chars = w(movie + 0x18)  # characters ptr
n = w(movie + 0x14)
print('movie @', hex(movie), 'characters', n, 'size', w(movie + 0x1c), w(movie + 0x20))
for i in range(n):
    c = w(chars + 4 * i)
    t = w(c)
    print(f'char {i} @{c:#x} type {t}')
    if t in (5, 9): frames(w(c + 12), w(c + 8), '  ')
