#!/usr/bin/env python3
"""Extract the game's textures (.dtx) from a player's own install into PNG files.

    python tools/textures/extract_textures.py --game "C:\\...\\Aliens vs. Predator 2" --out textures_avp2
    python tools/textures/extract_textures.py --game <AVP2 folder> --ph <Primal Hunt folder> --out textures_ph
    python tools/textures/extract_textures.py ... --list level_textures.txt   # only the names in the list

The .rez archives are read in the games' own load order, so where two archives hold the same texture,
the PNG is the one the game would use. Each PNG keeps the texture's path inside the archives
(worldtextures/x/y.dtx -> <out>/worldtextures/x/y.png), which is the name the renderer looks for under
mods/textures/. Only the largest mipmap is written; alpha is kept.

Nothing extracted here may be redistributed: the textures belong to the games' owners. Use them with the
copy you own.

Copyright (C) 2026 AVP2 Modernization contributors. GPL-3.0, see LICENSE.
"""
import argparse
import io
import os
import struct
import sys

from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))

AVP2_REZ = ['AVP2.REZ', 'SOUNDS.REZ', 'ALIEN.REZ', 'MARINE.REZ', 'PREDATOR.REZ', 'MULTI.REZ', 'AVP2L.REZ',
            'AVP2DLL.REZ', 'AVP2P.REZ', 'AVP2P1.REZ', 'AVP2SP.REZ', 'AVP2P5.REZ']
PH_REZ = ['multi.rez', 'AVP2dll.rez', 'AVP2l.rez', 'dialogue.rez', 'avp2p.rez', 'avp2p1.rez', 'avp2x.rez']
REZ_HEADER = 127


def rez_files(path):
    """{lower-case path inside the archive: (archive, offset, size, path as stored)}"""
    out = {}
    with open(path, 'rb') as f:
        f.seek(REZ_HEADER)
        _, root, rsize = struct.unpack('<III', f.read(12))

        def walk(pos, size, prefix, depth):
            if depth > 16:
                return
            f.seek(pos)
            d = f.read(size)
            i = 0
            while i + 4 <= len(d):
                typ, = struct.unpack_from('<I', d, i)
                i += 4
                if typ == 1:
                    p, s, _ = struct.unpack_from('<III', d, i)
                    i += 12
                    e = d.index(b'\0', i)
                    name = d[i:e].decode('latin1')
                    i = e + 1
                    walk(p, s, prefix + name + '/', depth + 1)
                    f.seek(pos)
                else:
                    p, s, _, _ = struct.unpack_from('<IIII', d, i)
                    i += 16
                    ext = d[i:i + 4][::-1].strip(b'\0 ').decode('latin1')
                    i += 4
                    nk, = struct.unpack_from('<I', d, i)
                    i += 4
                    e = d.index(b'\0', i)
                    name = d[i:e].decode('latin1')
                    i = e + 1
                    i = d.index(b'\0', i) + 1 + 4 * nk
                    full = prefix + name + ('.' + ext if ext else '')
                    out[full.lower()] = (path, p, s, full)
        walk(root, rsize, '', 0)
    return out


def dds_header(w, h, fourcc):
    """A minimal DDS header for one compressed mip, so Pillow decodes the blocks."""
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000
    blocks = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fourcc == b'DXT1' else 16)
    pf = struct.pack('<II4sIIIII', 32, 0x4, fourcc, 0, 0, 0, 0, 0)
    hdr = struct.pack('<IIIIIII', 124, flags, h, w, blocks, 0, 1) + b'\0' * 44 + pf + struct.pack('<IIIII', 0x1000, 0, 0, 0, 0)
    return b'DDS ' + hdr


def decode_dtx(data):
    """The largest mip of a DTX as an RGBA image, or None (with the reason)."""
    if len(data) < 0xA4:
        return None, 'short'
    restype, ver, w, h, nmips = struct.unpack_from('<IiHHH', data, 0)
    bpp = data[0x1A] or 3          # the engine treats 0 as 32-bit
    if restype != 0 or ver != -5 or not (1 <= nmips <= 15) or not (1 <= w <= 4096 and 1 <= h <= 4096):
        return None, 'not a DTX (v%d)' % ver
    body = data[0xA4:]
    if bpp == 3:
        n = w * h * 4
        if len(body) < n:
            return None, 'truncated'
        return Image.frombuffer('RGBA', (w, h), body[:n], 'raw', 'BGRA', 0, 1).copy(), None
    if bpp in (4, 5, 6):
        fourcc = {4: b'DXT1', 5: b'DXT3', 6: b'DXT5'}[bpp]
        n = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if bpp == 4 else 16)
        if len(body) < n:
            return None, 'truncated'
        img = Image.open(io.BytesIO(dds_header(w, h, fourcc) + body[:n]))
        img.load()
        return img.convert('RGBA'), None
    return None, 'format %d not handled' % bpp


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, help='the AVP2 folder (its .rez files)')
    ap.add_argument('--ph', help='the Primal Hunt folder: its .rez files are read after AVP2\'s, as the Primal Hunt launcher does')
    ap.add_argument('--out', required=True)
    ap.add_argument('--list', help='a text file of texture paths (one per line) to extract instead of all')
    a = ap.parse_args()

    order = [os.path.join(a.game, r) for r in AVP2_REZ]
    if a.ph:
        order += [os.path.join(a.ph, r) for r in PH_REZ]
    files = {}
    for r in order:
        real = r if os.path.exists(r) else next((os.path.join(os.path.dirname(r), x) for x in os.listdir(os.path.dirname(r))
                                                 if x.lower() == os.path.basename(r).lower()), None)
        if real and os.path.exists(real):
            files.update({k: v for k, v in rez_files(real).items() if k.endswith('.dtx')})
    want = None
    if a.list:
        want = {n.strip().replace('\\', '/').lower() for l in open(a.list, encoding='latin1')
                for n in l.split(';') if n.strip()}   # model skins come as name;name;...
        want = {w if w.endswith('.dtx') else w + '.dtx' for w in want}
    done = skipped = 0
    handles = {}
    for key, (rez, pos, size, full) in sorted(files.items()):
        if want is not None and key not in want:
            continue
        f = handles.get(rez) or handles.setdefault(rez, open(rez, 'rb'))
        f.seek(pos)
        img, why = decode_dtx(f.read(size))
        if img is None:
            skipped += 1
            print('skipped %s: %s' % (full, why))
            continue
        dst = os.path.join(a.out, os.path.splitext(full.replace('\\', '/'))[0] + '.png')
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        img.save(dst)
        done += 1
    if want is not None:
        missing = want - set(files)
        for m in sorted(missing):
            print('not in the archives: %s' % m)
    print('%d textures written to %s, %d skipped' % (done, a.out, skipped))


if __name__ == '__main__':
    main()
