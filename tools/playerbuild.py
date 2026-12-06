#!/usr/bin/env python3
"""Assemble one real player from the database as a posed, textured .glb.

Usage: playerbuild.py ROW OUT.glb [--assets DIR]... [--work DIR] [--anim NAME] [--bank DEF_BANK.ord] [--db xdbplayr.adf] [--datafile DIR]

ROW = row of xdbplayr (the same index the game keeps in the entity at +0x3e4; the roster name is in xdbplrst field 1).
Column -> asset id, from entity_fill_from_id_tables (0x0001b9e0) and the loaders FUN_000b0200/000b3090/000b2cf0/000b3180/0009f830:
  12 star (head + hair, star####.big, sheet star####.xsh face/hair)   16 tops   21 bott (shorts model + sheet)   5 leg/sock model (bott10xx.big, bott0001/0002 = bare/no socks)
  24 sock sheet (bott####.xsh entries sock/secd/detl, blitted into the bott texture at the entry's own x/y)   26 shoe   25 hdlg (hand model hand00xx + sheet, 0 = bare)   49 skin (skin####.xsh)
--assets: folders searched recursively for the game's files by name (skel0000.ord, DEF_BANK.ord, star0007.big, tops0010.xsh, ...).
Textures are composed like the game's Process*Textures (FUN_000b02e0 tops, 000b0630 bott, 000b04b0 hdlg, 000b0570 shoe): base = skin sheet entry (tops/hdlg/shoe), then the part
sheet's main/secd/detl entries blitted at their own x/y; main/secd are recoloured by hsvtune with xdbhsvbc rows named by xdbplayr cols 32/33 (tops), 35/36 (bott), 38/39 (socks), 40/41 (hdlg),
42/43 (shoe). Each model group takes the texture named by its RM's TAR SHAPENAME (eagl.group_shapes), as in the game; head and hair of real players are the star sheet's face/hair, untouched
(FUN_000b09d0). Real players have no accessories (cols 27-30 are 0).
ponytail: blit = alpha-over (FUN_001694a8 not decompiled in detail); id 7000 (placeholder) parts skipped; no cloth shader, logos/tattoos (cols 17-19, 22 are 0 for all rows).
"""
import argparse, os, sys, tempfile
import struct
import adf, bigtool, xsh, gltfplayer, hsvtune
from PIL import Image

COL = dict(star=12, tops=16, bott=21, shoe=26, hdlg=25, skin=49, legs=5, sock=24)


def index(dirs):
    idx = {}
    for top in dirs:
        for root, _, files in os.walk(top):
            for f in files: idx.setdefault(f, os.path.join(root, f))
    return idx


def unpack(idx, big, work):
    """Extract a part archive once; returns the folder holding NAME*.ord/.orl."""
    out = os.path.join(work, big[:-4])
    if not os.path.isdir(out):
        d = open(idx[big], 'rb').read()
        os.makedirs(out)
        for name, off, size in bigtool.entries(d):
            raw = d[off:off + size]
            try: raw = bigtool.refpack(raw)
            except ValueError: pass  # stored raw
            open(os.path.join(out, name), 'wb').write(raw)
    return out


def img(idx, sheet, entry):
    """Decode one sheet entry -> (RGBA image, (x, y) blit offset from the entry header u32 at +12); None if the sheet or entry is missing."""
    if sheet not in idx: return None
    d = open(idx[sheet], 'rb').read()
    for name, off in xsh.entries(d):
        if name == entry:
            im = xsh.decode(d, off)[2]
            u = struct.unpack_from('<I', d, off + 12)[0]
            return (im.convert('RGBA'), (u & 0xfff, (u >> 16) & 0xfff)) if im is not None else None


def compose(work, out, base, layers):
    """base: (image, _) or None; layers: [((image, (x, y)) or None, hsv params or None)] alpha-blended in order. Saves a PNG, returns its path ('' if empty)."""
    first = base or next((l for l, _ in layers if l), None)
    if first is None: return ''
    canvas = base[0].copy() if base else Image.new('RGBA', first[0].size, (0, 0, 0, 0))
    for l, p in layers:
        if l: canvas.alpha_composite(hsvtune.tune_image(l[0], p) if p else l[0], l[1])
    path = os.path.join(work, out)
    canvas.save(path); return path


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('row', type=int); ap.add_argument('out')
    ap.add_argument('--assets', action='append', required=True); ap.add_argument('--work', default=tempfile.gettempdir() + '/playerbuild')
    ap.add_argument('--anim', default='bd_handonknee_stfwd_e'); ap.add_argument('--bank', default='DEF_BANK.ord'); ap.add_argument('--db', default='xdbplayr.adf'); ap.add_argument('--datafile', help='decoded datafile text dir: per-clip data_rate (default 30 fps)')
    a = ap.parse_args()
    idx = index(a.assets); os.makedirs(a.work, exist_ok=True)
    d, cols, rows, pool2, pool3, strings, rows_at, types = adf.load(idx[a.db])
    if not 0 <= a.row < rows: sys.exit('row out of range 0..%d' % (rows - 1))
    v = struct.unpack_from('<%dH' % cols, d, rows_at + a.row * cols * 2)
    ids = {k: struct.unpack('<h', struct.pack('<H', v[c]))[0] for k, c in COL.items()}
    h = adf.load(idx['xdbhsvbc.adf'])  # row id -> hue, saturation, value, brightness, contrast (fields 2..6)
    hsv = lambda col: tuple(struct.unpack('<h', struct.pack('<H', struct.unpack_from('<H', h[0], h[6] + (v[col] * h[1] + f) * 2)[0]))[0] for f in range(2, 7))
    print('row', a.row, ids)
    w, r, sk = a.work, a.row, 'skin%04d.xsh' % ids['skin']
    star, nm = ids['star'], 'star%04d' % ids['star']

    def sheet(name, entry, ca, cb, base=None):  # main entry recoloured with colour column ca, secd with cb, detl as is
        return [(img(idx, name, entry), hsv(ca) if ca else None), (img(idx, name, 'secd'), hsv(cb) if cb else None), (img(idx, name, 'detl'), None)]

    tex = {'head': compose(w, '%s_face.png' % nm, None, [(img(idx, nm + '.xsh', 'face'), None)]),  # head groups bind TAR "head", the sheet entry is "face" (FUN_000b09d0)
           'hair': compose(w, '%s_hair.png' % nm, None, [(img(idx, nm + '.xsh', 'hair'), None)]),
           'extr': compose(w, 'extr0000.png', None, [(img(idx, 'extr0000.xsh', 'extr'), None)])}  # accessory slot with no accessories = plain extr0000 base (FUN_000b07a0)
    if ids['tops']:
        t = 'tops%04d.xsh' % ids['tops']
        tex['tops'] = compose(w, 'tops_%d.png' % r, img(idx, sk, 'tops'), sheet(t, 'tops', 32, 33))
    if ids['shoe']:
        t = 'shoe%04d.xsh' % ids['shoe']
        tex['shoe'] = compose(w, 'shoe_%d.png' % r, img(idx, sk, 'shoe'), sheet(t, 'shoe', 42, 43))
    bott = sheet('bott%04d.xsh' % ids['bott'], 'bott', 35, 36) if ids['bott'] else []
    if ids['sock']: bott += sheet('bott%04d.xsh' % ids['sock'], 'sock', 38, 39)  # socks are painted into the same bott texture
    tex['bott'] = compose(w, 'bott_%d.png' % r, None, bott)
    tex['hdlg'] = compose(w, 'hdlg_%d.png' % r, img(idx, sk, 'hdlg'), sheet('hdlg%04d.xsh' % ids['hdlg'], 'hdlg', 40, 41) if ids['hdlg'] else [])
    spec = '+' + ','.join('%s=%s' % kv for kv in tex.items() if kv[1])

    parts = []
    # (model family, id, file stem suffix): variant ids xx1/xx2 have a sheet of their own but use model xx0
    models = [(nm, 'star', star, '-head'), (nm, 'star', star, '-hair'), ('tops', 'tops', ids['tops'], ''), ('bott', 'bott', ids['bott'], ''), ('shoe', 'shoe', ids['shoe'], ''),
              ('bott', 'bott', ids['legs'], ''), ('hand', 'hand', ids['hdlg'] and ids['hdlg'] - ids['hdlg'] % 10 or 1, '')]
    for _, kind, n, suffix in models:
        m = '%s%04d' % (kind, n)
        if m + '.big' not in idx: m = '%s%04d' % (kind, n - n % 10)
        if not n or m + '.big' not in idx: print('skip', kind, n); continue
        ordf = os.path.join(unpack(idx, m + '.big', w), m + suffix + '.ord')
        if not os.path.exists(ordf): print('skip', m + suffix); continue  # e.g. bald heads have no -hair.ord
        parts.append(ordf + spec)
    gltfplayer.build(idx['skel0000.ord'], idx[a.bank], a.anim.split(','), parts, a.out, gltfplayer.clip_rates(a.datafile) if a.datafile else None)


if __name__ == '__main__':
    main()
