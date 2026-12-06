"""EA bitmap fonts (.xfn): `xfn.py info <f>` lists glyphs, `xfn.py png <f> <out.png>` exports the atlas.
Two variants: `FNTX` (12-byte glyphs, plain 4-bit atlas) and
`FntX` (16-byte glyphs, atlas is an embedded SHPX 0x7b image block, 8-bit, swizzled if flag 0x20)."""
import struct, sys

def morton(x, y, bits):
    r = 0
    for i in range(bits):
        r |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1)
    return r

def parse(d):
    """Return (glyphs, w, h, pixels); glyph = (code, w, h, x, y, rest) with rest = remaining bytes."""
    new = d[:4] == b'FntX'
    assert new or d[:4] == b'FNTX', 'not an xfn font'
    n = struct.unpack_from('<H', d, 10)[0]
    bmp = struct.unpack_from('<I', d, 0x1c)[0]
    size = 16 if new else 12
    glyphs = [struct.unpack_from('<HBBHH', d, 0x80 + size * i) + (d[0x80 + size * i + 8:0x80 + size * (i + 1)],) for i in range(n)]
    if not new:
        w, h = struct.unpack_from('<HH', d, bmp + 4)
        return glyphs, w, h, d[bmp + 8:bmp + 8 + w * h]
    if d[bmp] != 0x7b:  # e.g. eu14b, se17b, twn14: no own atlas (shares another font's, unverified)
        return glyphs, 0, 0, None
    w, h = struct.unpack_from('<HH', d, bmp + 4)
    px = d[bmp + 16:bmp + 16 + w * h]
    if d[bmp + 13] & 0x20:  # swizzled: Morton order in tiles of the shorter side
        m = min(w, h); bits = m.bit_length() - 1
        assert m & (m - 1) == 0, 'non power-of-two swizzle'
        out = bytearray(w * h)  # shortcut: tiles side by side, w >= h only
        assert w >= h, 'tall atlas'
        for y in range(h):
            for x in range(w):
                out[y * w + x] = px[(x // m) * m * m + morton(x % m, y % m, bits)]
        px = bytes(out)
    return glyphs, w, h, px

if __name__ == '__main__':
    glyphs, w, h, px = parse(open(sys.argv[2], 'rb').read())
    if sys.argv[1] == 'png' and px is None:
        sys.exit('font has no embedded atlas')
    if sys.argv[1] == 'info':
        print(f'{len(glyphs)} glyphs, atlas {w}x{h}')
        for g in glyphs: print('code=%d w=%d h=%d x=%d y=%d rest=%s' % (*g[:5], g[5].hex()))
    else:
        from PIL import Image
        if open(sys.argv[2], 'rb').read(4) == b'FNTX':  # 4-bit alpha in the high nibble
            px = bytes(b * 17 // 15 for b in px)
        Image.frombytes('L', (w, h), px).save(sys.argv[3])
