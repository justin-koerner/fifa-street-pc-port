"""FNTX bitmap font (.xfn): `xfn.py info <f>` lists glyphs, `xfn.py png <f> <out.png>` exports the atlas.
Layout: 0x80 header, 12-byte glyph records, 4-byte kerning
pairs, then u16 width/height at +4 of the bitmap header and the 8-bit atlas (high nibble used)."""
import struct, sys

def parse(d):
    assert d[:4] == b'FNTX'
    n = struct.unpack_from('<H', d, 10)[0]            # glyph records at 0x80
    kern_off, bmp_hdr = struct.unpack_from('<II', d, 0x18)
    glyphs = [struct.unpack_from('<HBBHHBbBx', d, 0x80 + 12 * i) for i in range(n)]
    w, h = struct.unpack_from('<HH', d, bmp_hdr + 4)
    return glyphs, w, h, d[bmp_hdr + 8:bmp_hdr + 8 + w * h]

if __name__ == '__main__':
    d = open(sys.argv[2], 'rb').read()
    glyphs, w, h, px = parse(d)
    if sys.argv[1] == 'info':
        print(f'{len(glyphs)} glyphs, atlas {w}x{h}')
        for g in glyphs: print('code=%d w=%d h=%d x=%d y=%d adv=%d xoff=%d yoff=%d' % g)
    else:
        from PIL import Image
        Image.frombytes('L', (w, h), bytes(min(255, b * 17 // 15 if b < 16 else b) for b in px)).save(sys.argv[3])
