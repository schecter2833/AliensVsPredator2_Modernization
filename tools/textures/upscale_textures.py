#!/usr/bin/env python3
"""AI-upscale extracted textures 4x with Real-ESRGAN's compact general model, on the CPU, with NumPy only.

    python tools/textures/upscale_textures.py --model realesr-general-x4v3.pth --in textures_avp2 --out mods/textures

The model is Real-ESRGAN's "realesr-general-x4v3" (SRVGGNetCompact, BSD-3-Clause, by Xintao Wang et al.):
https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesr-general-x4v3.pth
It is read straight from the .pth file, so PyTorch is not needed. With --wdn-model (the same model trained
to keep noise, realesr-general-wdn-x4v3.pth from the same release), the two are blended by --denoise, as
Real-ESRGAN's own -dn option does: 0.5 (the default) keeps the grain of the original art.

- Colour goes through the network; alpha is upscaled with Lanczos (the network is trained on colour only)
  and kept as it was (cut-outs stay sharp).
- Textures tile in the game, so each image is padded with its own wrapped edges before upscaling and cut
  back afterwards: no seams where the texture repeats.
- --sharpen adds a light unsharp mask after upscaling; --strength blends the AI result with a plain
  Lanczos upscale (1.0 = all AI) when the AI look is too strong for an old texture.
- Images already done are skipped, so a long run can be stopped and started again.

Copyright (C) 2026 AVP2 Modernization contributors. GPL-3.0, see LICENSE.
"""
import argparse
import io
import os
import pickle
import sys
import time
import zipfile

import numpy as np
from PIL import Image, ImageFilter


# ---- reading the PyTorch checkpoint without PyTorch ----

class _Storage:
    def __init__(self, key, dtype):
        self.key, self.dtype = key, dtype


class _Unpickler(pickle.Unpickler):
    def __init__(self, f, zf, prefix):
        super().__init__(f)
        self.zf, self.prefix = zf, prefix

    def find_class(self, module, name):
        if module == 'torch._utils' and name == '_rebuild_tensor_v2':
            return self._tensor
        if module == 'torch' and name.endswith('Storage'):
            return {'FloatStorage': np.float32, 'HalfStorage': np.float16}.get(name, np.float32)
        if module == 'collections' and name == 'OrderedDict':
            import collections
            return collections.OrderedDict
        raise pickle.UnpicklingError('unexpected %s.%s in the model file' % (module, name))

    def persistent_load(self, pid):
        _, dtype, key, _, _ = pid
        return _Storage(key, dtype)

    def _tensor(self, storage, offset, size, stride, *_):
        raw = self.zf.read('%s/data/%s' % (self.prefix, storage.key))
        a = np.frombuffer(raw, dtype=storage.dtype)
        n = int(np.prod(size)) if size else 1
        out = np.lib.stride_tricks.as_strided(a[offset:], shape=size,
                                              strides=[s * a.itemsize for s in stride]) if size else a[offset:offset + 1]
        return np.array(out[...] if size else out, dtype=np.float32).reshape(size if size else ())


def load_weights(path):
    zf = zipfile.ZipFile(path)
    pkl = next(n for n in zf.namelist() if n.endswith('data.pkl'))
    prefix = pkl.rsplit('/', 1)[0]
    d = _Unpickler(io.BytesIO(zf.read(pkl)), zf, prefix).load()
    return d.get('params', d.get('params_ema', d))


# ---- SRVGGNetCompact: conv, PReLU, (conv, PReLU) x N, conv, pixel shuffle, plus the nearest-upsampled input ----

def conv3x3(x, w, b):
    """x: (C, H, W), w: (O, C, 3, 3) -> (O, H, W), zero padding 1 (as the model was trained)."""
    c, h, wd = x.shape
    xp = np.pad(x, ((0, 0), (1, 1), (1, 1)))
    cols = np.empty((c, 9, h, wd), dtype=np.float32)
    k = 0
    for dy in range(3):
        for dx in range(3):
            cols[:, k] = xp[:, dy:dy + h, dx:dx + wd]
            k += 1
    out = w.reshape(w.shape[0], c * 9) @ cols.reshape(c * 9, h * wd)
    return (out + b[:, None]).reshape(w.shape[0], h, wd)


def prelu(x, a):
    return np.where(x >= 0, x, x * a.reshape(-1, 1, 1))


class Model:
    def __init__(self, params):
        self.body = []
        i = 0
        while 'body.%d.weight' % i in params:
            w = params['body.%d.weight' % i]
            if w.ndim == 4:
                self.body.append(('conv', w.astype(np.float32), params['body.%d.bias' % i].astype(np.float32)))
            else:
                self.body.append(('prelu', w.astype(np.float32)))
            i += 1
        self.scale = 4

    def __call__(self, rgb):
        """rgb: (3, H, W) float32 in 0..1 -> (3, 4H, 4W)"""
        x = rgb
        for layer in self.body:
            x = conv3x3(x, layer[1], layer[2]) if layer[0] == 'conv' else prelu(x, layer[1])
        c, h, w = x.shape
        r = self.scale
        x = x.reshape(c // (r * r), r, r, h, w).transpose(0, 3, 1, 4, 2).reshape(c // (r * r), h * r, w * r)
        base = rgb.repeat(r, axis=1).repeat(r, axis=2)
        return x + base


def upscale(model, img, tile=128, pad=8, strength=1.0, sharpen=0):
    """RGBA PIL image -> 4x RGBA PIL image."""
    w, h = img.size
    rgba = np.asarray(img.convert('RGBA'), dtype=np.float32) / 255.0
    rgb = rgba[..., :3].transpose(2, 0, 1)
    # wrap the edges: textures repeat in the game
    wrapped = np.pad(rgb, ((0, 0), (pad, pad), (pad, pad)), mode='wrap')
    out = np.zeros((3, h * 4, w * 4), dtype=np.float32)
    for ty in range(0, h, tile):
        for tx in range(0, w, tile):
            th, tw = min(tile, h - ty), min(tile, w - tx)
            piece = wrapped[:, ty:ty + th + 2 * pad, tx:tx + tw + 2 * pad]
            up = model(piece)
            out[:, ty * 4:(ty + th) * 4, tx * 4:(tx + tw) * 4] = up[:, pad * 4:(pad + th) * 4, pad * 4:(pad + tw) * 4]
    out = np.clip(out.transpose(1, 2, 0), 0, 1)
    if strength < 1.0:
        plain = np.asarray(img.convert('RGB').resize((w * 4, h * 4), Image.LANCZOS), dtype=np.float32) / 255.0
        out = plain + (out - plain) * strength
    res = Image.fromarray((out * 255 + 0.5).astype(np.uint8), 'RGB')
    if sharpen:
        res = res.filter(ImageFilter.UnsharpMask(radius=1.5, percent=sharpen, threshold=2))
    alpha = img.getchannel('A')
    if alpha.getextrema() != (255, 255):
        res.putalpha(alpha.resize((w * 4, h * 4), Image.LANCZOS))
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--model', required=True)
    ap.add_argument('--in', dest='src', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--wdn-model', help='realesr-general-wdn-x4v3.pth, for --denoise')
    ap.add_argument('--denoise', type=float, default=0.5, help='with --wdn-model: 1.0 smooth, 0 keep all grain')
    ap.add_argument('--strength', type=float, default=1.0, help='1.0 all AI, 0.5 half way to a plain upscale')
    ap.add_argument('--sharpen', type=int, default=0, help='unsharp mask percent after upscaling (0 = none)')
    ap.add_argument('--max-size', type=int, default=4096, help='leave textures whose 4x result would be larger as they are')
    a = ap.parse_args()
    params = load_weights(a.model)
    if a.wdn_model:
        wdn = load_weights(a.wdn_model)
        params = {k: a.denoise * params[k] + (1 - a.denoise) * wdn[k] for k in params}
    model = Model(params)
    files = sorted(os.path.join(dp, f) for dp, _, fs in os.walk(a.src) for f in fs if f.lower().endswith('.png'))
    t0 = time.time()
    for i, f in enumerate(files):
        rel = os.path.relpath(f, a.src)
        dst = os.path.join(a.out, rel)
        if os.path.exists(dst):
            continue
        img = Image.open(f)
        if max(img.size) * 4 > a.max_size:
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        upscale(model, img, strength=a.strength, sharpen=a.sharpen).save(dst + '.tmp.png')
        os.replace(dst + '.tmp.png', dst)
        print('[%d/%d] %s %dx%d (%.0f s so far)' % (i + 1, len(files), rel, img.size[0], img.size[1], time.time() - t0))
        sys.stdout.flush()


if __name__ == '__main__':
    main()
