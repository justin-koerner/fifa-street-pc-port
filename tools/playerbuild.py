#!/usr/bin/env python3
"""Assemble one real player from the database as a posed, textured .glb.

Usage: playerbuild.py ROW OUT.glb [--assets DIR]... [--work DIR] [--anim NAME] [--bank DEF_BANK.ord] [--db xdbplayr.adf]

ROW = row of xdbplayr (the same index the game keeps in the entity at +0x3e4; the roster name is in xdbplrst field 1).
Column -> asset id, from entity_fill_from_id_tables (0x0001b9e0) and the loaders FUN_000b0200/000b3090/000b2cf0/000b3180/0009f830:
  12 star (head + hair, star####.big, sheet star####.xsh face/hair)   16 tops   21 bott   26 shoe   25 hdlg (0 = none)   49 skin (skin####.xsh)
--assets: folders searched recursively for the game's files by name (skel0000.ord, DEF_BANK.ord, star0007.big, tops0010.xsh, ...).
ponytail: bare torso/arms = tops0001 with the skin sheet "tops" (kit alpha holes show it); hands/legs are always hand0001/bott0001 with the skin sheet's hdlg texture (what the loaders' fall-through suggests, unverified);
id 7000 (special/placeholder) parts are skipped; no cloth, no detail textures.
"""
import argparse, os, sys, tempfile
import adf, bigtool, xsh, gltfplayer

INSET = 0.5  # ponytail: our own workaround, the game does not do this (pixel shader/alpha semantics undecoded); bare torso is pushed under the kit by this many model units (z-fight fix)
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


def png(idx, sheet, entry, work):
    """Export one entry of a sheet to PNG (cached); '' if the sheet or entry is missing."""
    if sheet not in idx: return ''
    path = os.path.join(work, sheet[:-4] + '_' + entry + '.png')
    if not os.path.exists(path):
        d = open(idx[sheet], 'rb').read()
        for name, off in xsh.entries(d):
            if name == entry:
                _, _, im = xsh.decode(d, off)
                if im is None: return ''
                im.save(path); break
        else: return ''
    return path


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('row', type=int); ap.add_argument('out')
    ap.add_argument('--assets', action='append', required=True); ap.add_argument('--work', default=tempfile.gettempdir() + '/playerbuild')
    ap.add_argument('--anim', default='bd_handonknee_stfwd_e'); ap.add_argument('--bank', default='DEF_BANK.ord'); ap.add_argument('--db', default='xdbplayr.adf')
    a = ap.parse_args()
    idx = index(a.assets); os.makedirs(a.work, exist_ok=True)
    d, cols, rows, pool2, pool3, strings, rows_at, types = adf.load(idx[a.db])
    if not 0 <= a.row < rows: sys.exit('row out of range 0..%d' % (rows - 1))
    import struct
    v = struct.unpack_from('<%dH' % cols, d, rows_at + a.row * cols * 2)
    ids = {k: struct.unpack('<h', struct.pack('<H', v[c]))[0] for k, c in COL.items()}
    print('row', a.row, ids)
    skin = png(idx, 'skin%04d.xsh' % ids['skin'], 'hdlg', a.work)
    parts = []

    def add(name, ordfile, tex, inset=0):
        if not ordfile or not os.path.exists(ordfile): return print('skip', name)  # e.g. bald heads have no -hair.ord
        parts.append(ordfile + ('+' + tex if tex else '') + ('@%s' % inset if inset else ''))

    for kind, base in (('star', 'star'), ('tops', 'tops'), ('bott', 'bott'), ('shoe', 'shoe')):
        n = ids[kind]; nm = '%s%04d' % (base, n)
        model = nm if nm + '.big' in idx else '%s%04d' % (base, n - n % 10)  # id xx1/xx2 = texture variant of model xx0 (sheet keeps the full id)
        if not n or model + '.big' not in idx: print('skip', nm); continue
        folder = unpack(idx, model + '.big', a.work)
        if kind == 'star':
            add(nm + '-head', os.path.join(folder, model + '-head.ord'), png(idx, nm + '.xsh', 'face', a.work))
            add(nm + '-hair', os.path.join(folder, model + '-hair.ord'), png(idx, nm + '.xsh', 'hair', a.work))
        else:
            add(nm, os.path.join(folder, model + '.ord'), png(idx, nm + '.xsh', {'tops': 'tops', 'bott': 'bott', 'shoe': 'shoe'}[kind], a.work))
    hd = png(idx, 'hdlg%04d.xsh' % ids['hdlg'], 'hdlg', a.work) if ids['hdlg'] else skin
    base = png(idx, 'skin%04d.xsh' % ids['skin'], 'tops', a.work)  # bare torso/arms: skin shows through the kit's alpha holes
    add('tops0001', os.path.join(unpack(idx, 'tops0001.big', a.work), 'tops0001.ord'), base, INSET)
    for nm in ('hand0001', 'bott0001'):
        add(nm, os.path.join(unpack(idx, nm + '.big', a.work), nm + '.ord'), hd or skin)
    gltfplayer.build(idx['skel0000.ord'], idx[a.bank], [a.anim], parts, a.out)


if __name__ == '__main__':
    main()
