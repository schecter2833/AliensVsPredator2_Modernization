"""sharpen_stars.py - rebuild a starfield texture with crisp stars (numpy + Pillow only).

The reference for src/tools/stars.c, which avp2m_textures.exe uses (its stars command and pack); the two agree
within one level per channel.

AI upscalers turn the small, soft stars of a low-resolution space backdrop into blobs. This keeps the
upscaled picture's nebula and redraws each star as a sharp point at the full resolution, in the same
place, colour and brightness:
  1. background = the picture with the stars opened away (min then max filter) and smoothed;
  2. stars = local peaks of (picture - background) above a threshold; each one's light, colour and
     centre are measured;
  3. out = the picture with the stars feathered back to the background, plus every star drawn as a
     small gaussian core (and a faint halo for bright ones).
Usage: python sharpen_stars.py <in.png> <out.png> [threshold 0-255, default 20] [core size, default 1] [upscale factor, default 4] [wrap 1/0, default 1]
With wrap 0 (one face of a sky box) stars near the edges are left as they are, so the faces still meet.
The output keeps the input's size and alpha.
"""
import sys
import numpy as np
from PIL import Image


def shift_filter(a, r, fn):
    """separable min/max filter of radius r (edges wrap: textures repeat)"""
    out = a.copy()
    for d in range(1, r + 1):
        out = fn(out, np.roll(a, d, 0)); out = fn(out, np.roll(a, -d, 0))
    a2 = out.copy()
    for d in range(1, r + 1):
        out = fn(out, np.roll(a2, d, 1)); out = fn(out, np.roll(a2, -d, 1))
    return out


def box(a, r):
    """box blur of radius r, wrapping, via cumulative sums"""
    for ax in (0, 1):
        n = a.shape[ax]
        pad = np.concatenate([np.take(a, range(n - r - 1, n), axis=ax), a, np.take(a, range(0, r), axis=ax)], axis=ax)
        c = np.cumsum(pad, axis=ax, dtype=np.float64)
        hi = np.take(c, range(2 * r + 1, 2 * r + 1 + n), axis=ax)
        lo = np.take(c, range(0, n), axis=ax)
        a = ((hi - lo) / (2 * r + 1)).astype(np.float32)
    return a


def main():
    src, dst = sys.argv[1], sys.argv[2]
    thr = float(sys.argv[3]) / 255.0 if len(sys.argv) > 3 else 20 / 255.0
    core = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
    im = Image.open(src).convert('RGBA')
    a = np.asarray(im).astype(np.float32) / 255.0
    rgb, alpha = a[..., :3], a[..., 3]
    h, w = rgb.shape[:2]
    s = int(sys.argv[5]) if len(sys.argv) > 5 else 4   # texels per original texel: the upscale factor
    wrap = (int(sys.argv[6]) if len(sys.argv) > 6 else 1) != 0
    lum = rgb @ np.array([0.299, 0.587, 0.114], np.float32)

    # 1. background: stars opened away, smoothed
    r = 4 * s
    bg = np.stack([box(box(shift_filter(shift_filter(rgb[..., k], r, np.minimum), r, np.maximum), s), s) for k in range(3)], -1)
    E = np.clip(rgb - bg, 0, None)                   # light above the background, per channel
    ex = E @ np.array([0.299, 0.587, 0.114], np.float32)

    # 2. stars: compact peaks of that light (a peak well above the ring around it; nebula grain isn't)
    exs = box(ex, max(1, s // 2))
    peak = (exs == shift_filter(exs, 2 * s, np.maximum)) & (exs > thr)
    ys, xs = np.nonzero(peak)
    R = 3 * s
    yy, xx = np.mgrid[-R:R + 1, -R:R + 1]
    dd = np.sqrt(yy * yy + xx * xx)
    ring = (dd >= 2.5 * s) & (dd <= 3 * s)
    stars = []
    # crowded clusters stay as painted: a peak with several others close by is part of one
    pts = np.stack([ys, xs], 1).astype(np.float32)
    crowd = np.zeros(len(pts), int)
    for k in range(len(pts)):
        dk = np.abs(pts - pts[k])
        if wrap: dk = np.minimum(dk, np.array([h, w], np.float32) - dk)
        crowd[k] = int(((dk[:, 0] ** 2 + dk[:, 1] ** 2) < (6 * s) ** 2).sum()) - 1
    for k, (y, x) in enumerate(zip(ys, xs)):
        if crowd[k] >= 3: continue
        if not wrap and (y < 7 * s or x < 7 * s or y >= h - 7 * s or x >= w - 7 * s): continue   # near a face's edge
        iy = (y + yy) % h; ix = (x + xx) % w
        e = ex[iy, ix]
        if e[ring].mean() > 0.4 * exs[y, x]: continue        # not compact: nebula, not a star
        cw = e * (dd <= 2 * s)
        tot = cw.sum()
        if tot <= 0: continue
        cy = y + (cw * yy).sum() / tot; cx = x + (cw * xx).sum() / tot
        # a streak (a meteor's trail, a line in the art) isn't a star: its light is long, not round
        my, mx = (cw * yy).sum() / tot, (cw * xx).sum() / tot
        syy = (cw * (yy - my) ** 2).sum() / tot; sxx = (cw * (xx - mx) ** 2).sum() / tot; sxy = (cw * (yy - my) * (xx - mx)).sum() / tot
        tr, det = syy + sxx, syy * sxx - sxy * sxy
        l1 = tr / 2 + np.sqrt(max(tr * tr / 4 - det, 0)); l2 = max(tr / 2 - np.sqrt(max(tr * tr / 4 - det, 0)), 1e-6)
        if l1 / l2 > 2.0: continue
        col = (E[iy, ix] * (dd <= 2 * s)[..., None]).reshape(-1, 3).sum(0)
        stars.append((cy, cx, tot / (s * s), rgb[y, x].max(), col / max(col.max(), 1e-6)))

    # 3. each star's blurry core lifted out (its glow further out stays), a sharp point in its place
    out = rgb.copy()
    add = np.zeros_like(out)
    for cy, cx, flux, top, col in stars:
        # how far the old blob reaches: its light spread over its peak, as a disc
        reach = min(6.0 * s, max(2.2 * s, np.sqrt(flux * s * s / max(top, 0.05) / np.pi) * 1.6 + 1.2 * s))
        rr = int(np.ceil(reach + 1.5 * s))
        y0 = int(round(cy)); x0 = int(round(cx))
        gy, gx = np.mgrid[y0 - rr:y0 + rr + 1, x0 - rr:x0 + rr + 1]
        d2 = (gy - cy) ** 2 + (gx - cx) ** 2
        d = np.sqrt(d2)
        iy = gy % h; ix = gx % w
        # the whole blob out, down to the background
        wgt = np.clip((reach - d) / (1.2 * s) + 1, 0, 1)[..., None]
        ann = (d > reach) & (d <= reach + 1.5 * s)               # what surrounds it fills the hole
        fill = rgb[iy, ix][ann].mean(0) if ann.any() else bg[y0 % h, x0 % w]
        out[iy, ix] = out[iy, ix] * (1 - wgt) + fill * wgt
        # a point about two original texels across at most: crisp at full size, a soft glow for bright stars
        big = min(1.0, np.sqrt(flux) / 4.0)
        sig = core * (0.28 + 0.22 * big) * s
        glow = (0.12 + 0.25 * big) * np.exp(-d2 / (2 * (0.9 * s + 1.2 * s * big) ** 2))
        g = np.exp(-d2 / (2 * sig * sig)) + glow
        bright = min(1.0, top * 1.25 + 0.05)                     # as bright as the original star at its peak
        tint = 0.75 * col + 0.25                                 # the star's colour, a little whiter at the core
        add[iy, ix] += (g * bright)[..., None] * tint
    out = 1 - (1 - out) * (1 - np.clip(add, 0, 1))               # screen blend: points never clip harshly
    res = np.concatenate([np.clip(out, 0, 1), alpha[..., None]], -1)
    Image.fromarray((res * 255 + 0.5).astype(np.uint8), 'RGBA').save(dst)
    print('%s: %d stars redrawn (%dx%d)' % (src, len(stars), w, h))


if __name__ == '__main__':
    main()
