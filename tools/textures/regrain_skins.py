#!/usr/bin/env python3
"""regrain_skins.py - give upscaled character skins back the texture of the originals.

The AI upscaler smooths cloth and skin into flat painted areas (a cel-shaded look on characters).
This mixes a plain (Lanczos) enlargement of the original texture back in and adds a fine grain, so
fabric and skin read as material again. Alpha is kept from the upscaled image.

    python regrain_skins.py <originals folder> <mods/textures folder> <list.txt> [mix=0.35] [grain=0]

list.txt holds texture paths relative to both folders (x/y.dtx or x/y.png). Each upscaled PNG is backed up
the first time to <mods/textures>_upscaled_backup/<same path> (outside the textures folder, so packing
skips it); the backup is the source for later runs, so the mix can be changed and run again.
avp2m_textures pack adds the fine grain to human skins when it packs them.
"""
import os
import sys
# Copyright (C) 2026 AVP2 Modernization contributors. GPL-3.0, see LICENSE.

import numpy as np
from PIL import Image, ImageFilter


def regrain(orig_path, up_path, src, mix, grain, seed):
    if not os.path.exists(src):
        os.makedirs(os.path.dirname(src), exist_ok=True)
        os.replace(up_path, src)
    g = Image.open(src).convert('RGBA')
    o = Image.open(orig_path).convert('RGBA')
    lz = o.resize(g.size, Image.LANCZOS)
    ga = np.asarray(g).astype(np.float32)
    la = np.asarray(lz).astype(np.float32)
    rgb = ga[..., :3] * (1 - mix) + la[..., :3] * mix
    # fine grain: luminance noise softened a little, so it reads as weave and pores, not pixels
    rng = np.random.default_rng(seed)
    n = rng.normal(0, 1, ga.shape[:2]).astype(np.float32)
    ni = Image.fromarray(np.clip(n * 40 + 128, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(0.7))
    n = (np.asarray(ni).astype(np.float32) - 128) / 40
    n /= max(n.std(), 1e-3)
    lum = rgb.mean(axis=2, keepdims=True)
    rgb = rgb + n[..., None] * grain * (0.4 + 0.6 * np.clip(lum / 128, 0, 1))
    out = np.concatenate([np.clip(rgb, 0, 255), ga[..., 3:]], axis=2).astype(np.uint8)
    Image.fromarray(out, 'RGBA').save(up_path)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 1
    orig, mods, lst = sys.argv[1:4]
    mix = float(sys.argv[4]) if len(sys.argv) > 4 else 0.35
    grain = float(sys.argv[5]) if len(sys.argv) > 5 else 0.0
    backup = os.path.normpath(mods) + '_upscaled_backup'
    done = 0
    for i, line in enumerate(open(lst, encoding='utf-8')):
        rel = line.strip().replace('\\', '/')
        if not rel:
            continue
        rel = os.path.splitext(rel)[0] + '.png'
        op, up, bk = os.path.join(orig, rel), os.path.join(mods, rel), os.path.join(backup, rel)
        if not os.path.exists(op) or not (os.path.exists(up) or os.path.exists(bk)):
            print('skipped', rel)
            continue
        regrain(op, up, bk, mix, grain, i)
        done += 1
    print(done, 'skins regrained')
    return 0


if __name__ == '__main__':
    sys.exit(main())
