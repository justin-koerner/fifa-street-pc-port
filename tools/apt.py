"""Dump the structure of an Apt movie (.apt): apt.py FILE.apt
Layouts from the engine's unload/fixup code FUN_001e9d70 (character types) and FUN_00207010 (frame items), checked against data of f_BOOT_i_0400 and 31 movies:
 header: "Apt Data:" 36 1a 00; the movie record (type 9 + signature 0x09876543) is found by search. All pointers are file offsets.
 character: u32 type, u32 signature. 1 shape {bounds 4f, +0x18 geometry id}; 2 edit text {+0x34 text ptr, +0x38 variable ptr, ...}; 3 font {+8 name ptr, +0xc glyph count, +0x10 glyph id array};
  4 button {+0x24, +0x28 ptrs, +0x2c record count, +0x30 records (0x44 bytes, +4 = character id), +0x34 action count, +0x38 actions (8 bytes: flags, code ptr), +0x3c ptr};
  5 sprite / 9 movie {+8 frame count, +0xc frames ptr; movie: +0x14 character count, +0x18 characters ptr, +0x1c/+0x20 width/height};
  6 sound / 7 image {+8 id}; 8 morph {+8, +0xc start/end shape ids}; 10 static text {+0x30 record count, +0x34 records (0x38 bytes, glyph array ptr at +0x34 in each)}
 frame = {item count, items ptr}; item types: 1 action {+4 code ptr}, 2 label {+4 name ptr}, 3 place object {+4 flags, +8 depth, +0xc character, +0x10 rot/scale 4f, +0x20 translation 2f,
  +0x28 colour, +0x34 name ptr, +0x38 clip depth, +0x3c clip actions ptr}, 4 remove object, 5 background colour {+4 ARGB}, 6/7 start sound, 8 init action {+4 sequence, +8 code ptr}
 action stream: opcode bytes (SWF AS1 numbering); opcodes >= 0x80 are followed by padding to 4 bytes and u32 arguments"""
import struct, sys

OPS = {0x04: 'NextFrame', 0x05: 'PrevFrame', 0x06: 'Play', 0x07: 'Stop', 0x0a: 'Add', 0x0b: 'Subtract', 0x0c: 'Multiply', 0x0d: 'Divide',
       0x12: 'Not', 0x13: 'StringEquals', 0x17: 'Pop', 0x1c: 'GetVariable', 0x1d: 'SetVariable', 0x20: 'SetTarget2', 0x21: 'StringAdd',
       0x22: 'GetProperty', 0x23: 'SetProperty', 0x3d: 'CallFunction', 0x3c: 'DefineLocal', 0x40: 'NewObject', 0x4e: 'GetMember',
       0x4f: 'SetMember', 0x52: 'CallMethod', 0x49: 'Equals2', 0x9d: 'If', 0x99: 'Jump', 0x96: 'Push', 0x88: 'ConstantPool',
       0x9a: 'GetURL2', 0x81: 'GotoFrame', 0x8b: 'SetTarget', 0x8c: 'GotoLabel', 0x8e: 'DefineFunction2', 0x9f: 'GotoFrame2', 0x00: 'End',
       0x9b: 'DefineFunction', 0x87: 'StoreRegister', 0x26: 'Trace', 0x3a: 'Delete', 0x3b: 'Delete2', 0x47: 'Add2', 0x48: 'Less2', 0x4a: 'ToNumber', 0x4b: 'ToString', 0x4c: 'PushDuplicate',
       0x4d: 'StackSwap', 0x50: 'Increment', 0x51: 'Decrement', 0x53: 'NewMethod', 0x54: 'InstanceOf', 0x55: 'Enumerate2', 0x60: 'BitAnd', 0x61: 'BitOr', 0x62: 'BitXor', 0x63: 'BitLShift',
       0x64: 'BitRShift', 0x65: 'BitURShift', 0x66: 'StrictEquals', 0x67: 'Greater', 0x68: 'StringGreater', 0x3e: 'Return', 0x3f: 'Modulo', 0x41: 'DeclareLocal',
       0x42: 'DeclareArray', 0x43: 'DeclareObject', 0x44: 'TypeOf', 0x45: 'GetTarget', 0x46: 'Enumerate', 0x69: 'Extends', 0x2a: 'Throw', 0x2b: 'CastOp', 0x2c: 'ImplementsOp',
       0x01: 'GotoFrame?', 0x02: 'GetURL?', 0x0e: 'Equals', 0x0f: 'Less', 0x10: 'And', 0x11: 'Or', 0x14: 'StringLength', 0x15: 'SubString', 0x1b: 'Call?'}
CHAR = {1: 'shape', 2: 'edittext', 3: 'font', 4: 'button', 5: 'sprite', 6: 'sound', 7: 'image', 8: 'morph', 9: 'movie', 10: 'statictext'}

d = open(sys.argv[1], 'rb').read()
w = lambda o: struct.unpack_from('<I', d, o)[0]
f4 = lambda o: struct.unpack_from('<f', d, o)[0]

def cstr(o):
    return d[o:d.index(b'\0', o)].decode('latin1') if 0 < o < len(d) else ''

import os
CONST = []
cf = os.path.splitext(sys.argv[1])[0] + '.const'
if os.path.exists(cf):  # .const entries: 8 bytes {type, value}; 1 string (value = offset), 4 float, 5 register, 6 bool, 7 null, 8 integer
    c = open(cf, 'rb').read()
    cnt, first = struct.unpack_from('<II', c, 0x18)
    for i in range(cnt):
        t, v = struct.unpack_from('<II', c, first + 8 * i)
        CONST.append((t, c[v:c.index(bytes(1), v)].decode('latin1') if t == 1 else (struct.unpack('<f', struct.pack('<I', v))[0] if t == 4 else v)))

def const(i, pool):
    if i >= len(CONST): return '#%d' % i
    t, v = CONST[i]
    return pool[v] if t == 8 and v < len(pool) else (v if t != 8 else 'pool#%d' % v)  # type 8 = index into the action's ConstantPool

def actions(o, indent, limit=None, pool=None):
    pool = [] if pool is None else pool  # functions share the ConstantPool of the enclosing action block
    """Push {count, ptr to count u32 .const indices}, ConstantPool {count, ptr to .const indices}; GetURL2 (0x9a) carries no argument word (the next opcode follows directly)."""
    while o < (limit or len(d)):
        op = d[o]; o += 1
        if op == 0: print(indent + 'End'); return o
        if op < 0x80 or op == 0x9a: print(indent + OPS.get(op, '0x%02x' % op)); continue
        o = (o + 3) & ~3
        if op == 0x9b:  # DefineFunction {name ptr, parameter count, parameter ptr, code size}; 8 marker bytes (0x98765432, 0x12345678) and the body follow inline
            nm, np_, pp, size = w(o), w(o + 4), w(o + 8), w(o + 12)
            print(indent + 'DefineFunction', repr(cstr(nm)), [cstr(w(pp + 4 * k)) for k in range(np_)], 'size', size)
            o += 16
            if d[o:o + 8] == bytes.fromhex('3254769878563412'): o += 8
            end = o + size  # body = `size` bytes right after the marker, no End opcode (verified: the next DefineFunction starts exactly there in f_BOOT_i_0100)
            o2 = actions(o, indent + '    ', end, pool)
            if o2 != end: print(indent + '    !! body parse ended at %#x, expected %#x' % (o2, end))
            o = end; continue
        if op in (0x88, 0x96):
            n, p = w(o), w(o + 4)
            vals = [const(w(p + 4 * i), pool) for i in range(n)]
            if op == 0x88: pool[:] = [CONST[w(p + 4 * i)][1] for i in range(n)]
            print(indent + OPS[op], vals); o += 8; continue
        print(indent + OPS.get(op, '0x%02x' % op), hex(w(o))); o += 4
    return o

def frames(o, n, indent):
    for i in range(n):
        cnt, ptr = w(o + 8 * i), w(o + 8 * i + 4)
        print(f'{indent}frame {i}: {cnt} items')
        for j in range(cnt):
            it = w(ptr + 4 * j); t = w(it)
            print(f'{indent}  item @{it:#x} type {t}', end=' ')
            if t == 1: print('action @', hex(w(it + 4))); actions(w(it + 4), indent + '    ')
            elif t == 2: print('label', repr(cstr(w(it + 4))))
            elif t == 3:
                print('place flags %#x depth %d char %d matrix %s pos %s colour %#010x name %r clipdepth %d clip@%#x' % (
                    w(it + 4), w(it + 8), w(it + 12), [round(f4(it + 16 + 4 * k), 3) for k in range(4)], [round(f4(it + 32 + 4 * k), 2) for k in range(2)],
                    w(it + 40), cstr(w(it + 52)), w(it + 56) & 0xffffffff, w(it + 60)))
            elif t == 4: print('remove depth', w(it + 4))
            elif t == 5: print('background', hex(w(it + 4)))
            elif t == 8: print('init action seq', w(it + 4), '@', hex(w(it + 8))); actions(w(it + 8), indent + '    ')
            else: print([hex(w(it + 4 * k)) for k in range(1, 4)])

movie = d.index(struct.pack('<II', 9, 0x09876543))  # ponytail: the header does not point at the movie in every file; the 9/signature pair is unique enough
chars = w(movie + 0x18)
n = w(movie + 0x14)
print('movie @', hex(movie), 'characters', n, 'size', w(movie + 0x1c), w(movie + 0x20))
for i in range(n):
    c = w(chars + 4 * i)
    if not c: continue
    t = w(c)
    print(f'char {i} @{c:#x} type {t} ({CHAR.get(t, "?")})', end=' ')
    if t == 1: print('bounds', [f4(c + 8 + 4 * k) for k in range(4)], 'geometry', w(c + 0x18))
    elif t == 3: print('font', repr(cstr(w(c + 8))), 'glyphs', w(c + 12))
    elif t == 2: print('text', repr(cstr(w(c + 0x34))), 'variable', repr(cstr(w(c + 0x38))))
    elif t == 4: print('records', w(c + 0x2c), 'actions', w(c + 0x34)); [actions(w(w(c + 0x38) + 8 * k + 4), '    ') for k in range(w(c + 0x34))]
    elif t in (5, 9): print(); frames(w(c + 12), w(c + 8), '  ')
    else: print([hex(w(c + 4 * k)) for k in range(2, 6)])
