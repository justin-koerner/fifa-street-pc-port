"""EA bitmap fonts (.xfn): `xfn.py info <f>` lists glyphs and kerning, `xfn.py png <f> <out.png>` exports the atlas.

Header (u32 unless noted): 0x00 `FNTX` or `FntX`, 0x04 size, 0x08 u16 version (317, 366, 408, 414),
0x0a u16 glyph count, 0x0e u16 (12 = 16-byte glyph records, else 12-byte), 0x14 glyph table (0x80),
0x18 kerning table (0 = none), 0x1c atlas: an SHPX image entry (tools/xsh.py), code 0x7b or 0x64.
12-byte glyph: u16 code, u8 w, u8 h, u16 x, u16 y, u8 advance, s8 x offset, s8 y offset, u8 number of kerning
  pairs with this glyph as the second character; kerning table: u32 count, then {u8 first, 0, s8 amount, u8 second}.
16-byte glyph: u16 code, u8 w, u8 h, u16 x, u16 y, 0, s8 x offset, s8 y offset, u8 kerning count, u16 index of
  its first kerning entry, u8 advance, 0; kerning table: u32 count, then {0, 0, s8 amount, u8 second}.
Rules checked on all 21 fonts of fonts.big (counts sum to the table length, pairs match); the engine reader is
not located."""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xsh


def parse(d):
    """Return (glyphs, kerning, atlas). glyph = dict(code, w, h, x, y, advance, dx, dy, nkern[, kern]),
    kerning = list of (first or 0, amount, second), atlas = RGBA Pillow image or None."""
    assert d[:4] in (b'FntX', b'FNTX'), 'not an xfn font'
    n, wide = struct.unpack_from('<H', d, 10)[0], struct.unpack_from('<H', d, 0x0e)[0] == 12
    glyphs = []
    for i in range(n):
        o = 0x80 + (16 if wide else 12) * i
        code, w, h, x, y = struct.unpack_from('<HBBHH', d, o)
        g = dict(code=code, w=w, h=h, x=x, y=y)
        if wide:
            dx, dy, nk, ki, adv = struct.unpack_from('<bbBHB', d, o + 9)
            g.update(advance=adv, dx=dx, dy=dy, nkern=nk, kern=ki)
        else:
            adv, dx, dy, nk = struct.unpack_from('<BbbB', d, o + 8)
            g.update(advance=adv, dx=dx, dy=dy, nkern=nk)
        glyphs.append(g)
    k = struct.unpack_from('<I', d, 0x18)[0]
    kerning = [struct.unpack_from('<BxbB', d, k + 4 + 4 * i) for i in range(struct.unpack_from('<I', d, k)[0])] if k else []
    return glyphs, kerning, xsh.decode(d, struct.unpack_from('<I', d, 0x1c)[0])[2]


if __name__ == '__main__':
    glyphs, kerning, atlas = parse(open(sys.argv[2], 'rb').read())
    if sys.argv[1] == 'info':
        print(f'{len(glyphs)} glyphs, {len(kerning)} kerning entries, atlas {atlas.size if atlas else None}')
        for g in glyphs: print(' '.join(f'{k}={v}' for k, v in g.items()))
        for f, a, s in kerning: print(f'kern {f} {s} {a}')
    else:
        atlas.save(sys.argv[3])
