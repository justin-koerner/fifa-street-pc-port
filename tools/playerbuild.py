#!/usr/bin/env python3
"""Assemble one real player from the database as a posed, textured .glb.

Usage: playerbuild.py ROW OUT.glb [--assets DIR]... [--work DIR] [--anim NAME] [--bank DEF_BANK.ord] [--db xdbplayr.adf]

ROW = row of xdbplayr (the same index the game keeps in the entity at +0x3e4; the roster name is in xdbplrst field 1).
Column -> asset id, from entity_fill_from_id_tables (0x0001b9e0) and the loaders FUN_000b0200/000b3090/000b2cf0/000b3180/0009f830:
  12 star (head + hair, star####.big, sheet star####.xsh face/hair)   16 tops   21 bott   26 shoe   25 hdlg (0 = none)   49 skin (skin####.xsh)
--assets: folders searched recursively for the game's files by name (skel0000.ord, DEF_BANK.ord, star0007.big, tops0010.xsh, ...).
Textures are composed like the game's Process*Textures (FUN_000b02e0 tops, 000b0630 bott, 000b04b0 hdlg, 000b0570 shoe): base = skin sheet entry, then the part sheet's
 main/secd/detl entries alpha-blended on top; main/secd are recoloured by hsvtune with xdbhsvbc rows named by xdbplayr cols 32/33 (tops), 35/36 (bott), 40/41 (hdlg), 42/43 (shoe).
ponytail: hands/legs are always hand0001/bott0001 with the skin sheet's hdlg texture (what the loaders' fall-through suggests, unverified);
id 7000 (special/placeholder) parts are skipped; no cloth, no detail textures.
"""
import argparse, os, sys, tempfile
import struct
import adf, bigtool, xsh, gltfplayer, hsvtune
from PIL import Image

COL = dict(star=12, tops=16, bott=21, shoe=26, hdlg=25, skin=49)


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
    """Decode one sheet entry to an RGBA image; None if the sheet or entry is missing."""
    if sheet not in idx: return None
    d = open(idx[sheet], 'rb').read()
    for name, off in xsh.entries(d):
        if name == entry:
            im = xsh.decode(d, off)[2]
            return im.convert('RGBA') if im is not None else None


def compose(idx, work, out, base, layers):
    """base: RGBA image or None; layers: (image, hsv params or None) alpha-blended at (0,0) like FUN_001694a8. Saves a PNG, returns its path ('' if empty)."""
    if base is None:
        base = next((im for im, _ in layers if im is not None), None)
        if base is None: return ''
        base = Image.new('RGBA', base.size, (0, 0, 0, 0))
    base = base.copy()
    for im, p in layers:
        if im is not None: base.alpha_composite(hsvtune.tune_image(im, p) if p else im)
    path = os.path.join(work, out)
    base.save(path); return path


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('row', type=int); ap.add_argument('out')
    ap.add_argument('--assets', action='append', required=True); ap.add_argument('--work', default=tempfile.gettempdir() + '/playerbuild')
    ap.add_argument('--anim', default='bd_handonknee_stfwd_e'); ap.add_argument('--bank', default='DEF_BANK.ord'); ap.add_argument('--db', default='xdbplayr.adf')
    a = ap.parse_args()
    idx = index(a.assets); os.makedirs(a.work, exist_ok=True)
    d, cols, rows, pool2, pool3, strings, rows_at, types = adf.load(idx[a.db])
    if not 0 <= a.row < rows: sys.exit('row out of range 0..%d' % (rows - 1))
    v = struct.unpack_from('<%dH' % cols, d, rows_at + a.row * cols * 2)
    ids = {k: struct.unpack('<h', struct.pack('<H', v[c]))[0] for k, c in COL.items()}
    h = adf.load(idx['xdbhsvbc.adf'])  # row id -> hue, saturation, value, brightness, contrast (fields 2..6)
    hsv = lambda col: tuple(struct.unpack('<h', struct.pack('<H', struct.unpack_from('<H', h[0], h[6] + (v[col] * h[1] + f) * 2)[0]))[0] for f in range(2, 7))
    print('row', a.row, ids)
    w, sk = a.work, 'skin%04d.xsh' % ids['skin']
    parts = []

    def add(name, ordfile, tex):
        if not ordfile or not os.path.exists(ordfile): return print('skip', name)  # e.g. bald heads have no -hair.ord
        parts.append(ordfile + ('+' + tex if tex else ''))

    def kit(sheet, entry, ca, cb, base):  # main entry recoloured with colour ca, secd with cb, detl as is; the kit sheet may be absent
        return compose(idx, w, '%s_%s_%d.png' % (sheet[:-4], entry, a.row), base, [(img(idx, sheet, entry), hsv(ca) if ca else None),
                       (img(idx, sheet, 'secd'), hsv(cb) if cb else None), (img(idx, sheet, 'detl'), None)])

    for kind, ca, cb, entry, base in (('star', 0, 0, '', None), ('tops', 32, 33, 'tops', img(idx, sk, 'tops')), ('bott', 35, 36, 'bott', None), ('shoe', 42, 43, 'shoe', img(idx, sk, 'shoe'))):
        n = ids[kind]; nm = '%s%04d' % (kind, n)
        model = nm if nm + '.big' in idx else '%s%04d' % (kind, n - n % 10)  # id xx1/xx2 = texture variant of model xx0 (sheet keeps the full id)
        if not n or model + '.big' not in idx: print('skip', nm); continue
        folder = unpack(idx, model + '.big', w)
        if kind == 'star':
            add(nm + '-head', os.path.join(folder, model + '-head.ord'), compose(idx, w, nm + '_face.png', None, [(img(idx, nm + '.xsh', 'face'), None)]))
            add(nm + '-hair', os.path.join(folder, model + '-hair.ord'), compose(idx, w, nm + '_hair.png', None, [(img(idx, nm + '.xsh', 'hair'), None)]))
        else:
            add(nm, os.path.join(folder, model + '.ord'), kit(nm + '.xsh', entry, ca, cb, base))
    # hands and legs: skin hdlg, plus the hdlg#### overlay (col 25) recoloured with colours 40/41
    hd = kit('hdlg%04d.xsh' % ids['hdlg'], 'hdlg', 40, 41, img(idx, sk, 'hdlg')) if ids['hdlg'] else compose(idx, w, 'skin_hdlg_%d.png' % a.row, img(idx, sk, 'hdlg'), [])
    for nm in ('hand0001', 'bott0001'):
        add(nm, os.path.join(unpack(idx, nm + '.big', w), nm + '.ord'), hd)
    gltfplayer.build(idx['skel0000.ord'], idx[a.bank], [a.anim], parts, a.out)


if __name__ == '__main__':
    main()
