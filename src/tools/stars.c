/*
 * stars.c - rebuild an upscaled starfield with sharp stars (the C version of
 * tools/textures/sharpen_stars.py, which stays as the reference).
 *
 * AI upscalers turn the small, soft stars of a low-resolution space backdrop into blobs. This keeps the
 * upscaled picture's nebula and redraws each star as a sharp point in the same place, colour and
 * brightness:
 *   1. background = the picture with the stars opened away (min then max filter) and smoothed;
 *   2. stars = compact, round peaks of (picture - background); crowded clusters and streaks are left
 *      as painted;
 *   3. each star's blob is filled from the ring around it and a crisp point (with a soft glow for
 *      bright stars) drawn in its place.
 * No platform code: avp2m_textures.exe uses it, and it builds on its own for tests.
 */
#include "stars.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float y, x, flux, top, col[3]; } Star;

static int wrapi(int v, int n) { v %= n; return v < 0 ? v + n : v; }

/* separable min (mx = 0) or max (mx = 1) filter of radius r, rows (y) first, wrapping */
static void minmax(float *a, float *tmp, int w, int h, int r, int mx)
{
    int x, y, d;
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        float v = a[y * w + x];
        for (d = 1; d <= r; d++) {
            float p = a[wrapi(y - d, h) * w + x], q = a[wrapi(y + d, h) * w + x];
            if (mx) { if (p > v) v = p; if (q > v) v = q; } else { if (p < v) v = p; if (q < v) v = q; }
        }
        tmp[y * w + x] = v;
    }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        const float *row = tmp + y * w;
        float v = row[x];
        for (d = 1; d <= r; d++) {
            float p = row[wrapi(x - d, w)], q = row[wrapi(x + d, w)];
            if (mx) { if (p > v) v = p; if (q > v) v = q; } else { if (p < v) v = p; if (q < v) v = q; }
        }
        a[y * w + x] = v;
    }
}

/* box blur of radius r, wrapping, rows (y) first, by running sums */
static void box(float *a, float *tmp, int w, int h, int r)
{
    int x, y, k;
    double inv = 1.0 / (2 * r + 1);
    for (x = 0; x < w; x++) {
        double sum = 0;
        for (k = -r; k <= r; k++) sum += a[wrapi(k, h) * w + x];
        for (y = 0; y < h; y++) {
            tmp[y * w + x] = (float)(sum * inv);
            sum += a[wrapi(y + r + 1, h) * w + x] - a[wrapi(y - r, h) * w + x];
        }
    }
    for (y = 0; y < h; y++) {
        const float *row = tmp + y * w;
        double sum = 0;
        for (k = -r; k <= r; k++) sum += row[wrapi(k, w)];
        for (x = 0; x < w; x++) {
            a[y * w + x] = (float)(sum * inv);
            sum += row[wrapi(x + r + 1, w)] - row[wrapi(x - r, w)];
        }
    }
}

static float lum(float r, float g, float b) { return r * 0.299f + g * 0.587f + b * 0.114f; }

int avp2m_sharpen_stars(uint8_t *bgra, unsigned uw, unsigned uh, int s, int wrap, float thr, float core)
{
    int w = (int)uw, h = (int)uh, x, y, c, k, n = 0, cap = 0, nstar = 0;
    size_t np = (size_t)w * h, i;
    float *rgb[3], *bg[3], *ex, *exs, *tmp, *out[3], *add[3], *mx;
    int *py = NULL, *px = NULL;
    Star *st = NULL;
    const int R = 3 * s;
    if (w < 8 * s || h < 8 * s || s < 1) return -1;
    for (c = 0; c < 3; c++) {
        rgb[c] = (float *)malloc(np * sizeof(float)); bg[c] = (float *)malloc(np * sizeof(float));
        out[c] = (float *)malloc(np * sizeof(float)); add[c] = (float *)calloc(np, sizeof(float));
    }
    ex = (float *)malloc(np * sizeof(float)); exs = (float *)malloc(np * sizeof(float));
    tmp = (float *)malloc(np * sizeof(float)); mx = (float *)malloc(np * sizeof(float));
    for (c = 0; c < 3; c++) if (!rgb[c] || !bg[c] || !out[c] || !add[c]) goto oom;
    if (!ex || !exs || !tmp || !mx) goto oom;

    for (i = 0; i < np; i++) for (c = 0; c < 3; c++) rgb[c][i] = bgra[i * 4 + 2 - c] / 255.0f;

    /* 1. background: stars opened away, smoothed */
    for (c = 0; c < 3; c++) {
        memcpy(bg[c], rgb[c], np * sizeof(float));
        minmax(bg[c], tmp, w, h, 4 * s, 0);
        minmax(bg[c], tmp, w, h, 4 * s, 1);
        box(bg[c], tmp, w, h, s);
        box(bg[c], tmp, w, h, s);
    }
    for (i = 0; i < np; i++) {
        float e[3];
        for (c = 0; c < 3; c++) { e[c] = rgb[c][i] - bg[c][i]; if (e[c] < 0) e[c] = 0; }
        ex[i] = lum(e[0], e[1], e[2]);
    }

    /* 2. stars: compact, round peaks of that light */
    memcpy(exs, ex, np * sizeof(float));
    box(exs, tmp, w, h, s / 2 > 1 ? s / 2 : 1);
    memcpy(mx, exs, np * sizeof(float));
    minmax(mx, tmp, w, h, 2 * s, 1);
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        float v = exs[y * w + x];
        if (v == mx[y * w + x] && v > thr) {
            if (n == cap) {
                int nc = cap ? cap * 2 : 1024;
                int *ny = (int *)realloc(py, nc * sizeof(int)), *nx = ny ? (int *)realloc(px, nc * sizeof(int)) : NULL;
                if (ny) py = ny;
                if (!ny || !nx) goto oom;
                px = nx; cap = nc;
            }
            py[n] = y; px[n] = x; n++;
        }
    }
    st = (Star *)malloc((n ? n : 1) * sizeof(Star));
    if (!st) goto oom;
    for (k = 0; k < n; k++) {
        int crowd = 0, j, dy, dx;
        float ringsum = 0, tot = 0, sy = 0, sx = 0, syy = 0, sxx = 0, sxy = 0, my, mxx, tr, det, disc, l1, l2;
        float col[3] = { 0, 0, 0 }, cm, top;
        int ringn = 0;
        y = py[k]; x = px[k];
        /* crowded clusters stay as painted: a peak with several others close by is part of one */
        for (j = 0; j < n; j++) {
            float ay = fabsf((float)(py[j] - y)), ax = fabsf((float)(px[j] - x));
            if (wrap) { if (h - ay < ay) ay = h - ay; if (w - ax < ax) ax = w - ax; }
            if (ay * ay + ax * ax < (float)(6 * s) * (6 * s)) crowd++;
        }
        if (crowd - 1 >= 3) continue;
        if (!wrap && (y < 7 * s || x < 7 * s || y >= h - 7 * s || x >= w - 7 * s)) continue;   /* near a face's edge */
        for (dy = -R; dy <= R; dy++) for (dx = -R; dx <= R; dx++) {
            float dd = sqrtf((float)(dy * dy + dx * dx));
            size_t q = (size_t)wrapi(y + dy, h) * w + wrapi(x + dx, w);
            float e = ex[q];
            if (dd >= 2.5f * s && dd <= 3.0f * s) { ringsum += e; ringn++; }
            if (dd <= 2.0f * s) {
                tot += e; sy += e * dy; sx += e * dx;
                for (c = 0; c < 3; c++) { float v = rgb[c][q] - bg[c][q]; col[c] += v > 0 ? v : 0; }
            }
        }
        if (ringn && ringsum / ringn > 0.4f * exs[(size_t)y * w + x]) continue;   /* not compact: nebula */
        if (tot <= 0) continue;
        my = sy / tot; mxx = sx / tot;
        /* a streak (a meteor's trail, a line in the art) isn't a star: its light is long, not round */
        for (dy = -R; dy <= R; dy++) for (dx = -R; dx <= R; dx++) {
            float dd = sqrtf((float)(dy * dy + dx * dx)), e;
            if (dd > 2.0f * s) continue;
            e = ex[(size_t)wrapi(y + dy, h) * w + wrapi(x + dx, w)];
            syy += e * (dy - my) * (dy - my); sxx += e * (dx - mxx) * (dx - mxx); sxy += e * (dy - my) * (dx - mxx);
        }
        syy /= tot; sxx /= tot; sxy /= tot;
        tr = syy + sxx; det = syy * sxx - sxy * sxy; disc = tr * tr / 4 - det;
        disc = disc > 0 ? sqrtf(disc) : 0;
        l1 = tr / 2 + disc; l2 = tr / 2 - disc; if (l2 < 1e-6f) l2 = 1e-6f;
        if (l1 / l2 > 2.0f) continue;
        top = rgb[0][(size_t)y * w + x];
        if (rgb[1][(size_t)y * w + x] > top) top = rgb[1][(size_t)y * w + x];
        if (rgb[2][(size_t)y * w + x] > top) top = rgb[2][(size_t)y * w + x];
        cm = col[0]; if (col[1] > cm) cm = col[1]; if (col[2] > cm) cm = col[2]; if (cm < 1e-6f) cm = 1e-6f;
        st[nstar].y = y + my; st[nstar].x = x + mxx; st[nstar].flux = tot / (float)(s * s); st[nstar].top = top;
        for (c = 0; c < 3; c++) st[nstar].col[c] = col[c] / cm;
        nstar++;
    }

    /* 3. each blob filled from the ring around it, a sharp point in its place */
    for (c = 0; c < 3; c++) memcpy(out[c], rgb[c], np * sizeof(float));
    for (k = 0; k < nstar; k++) {
        const Star *t = &st[k];
        float reach = sqrtf(t->flux * s * s / (t->top > 0.05f ? t->top : 0.05f) / 3.14159265f) * 1.6f + 1.2f * s;
        float big = sqrtf(t->flux) / 4.0f, sig, gs, ga, bright, fill[3] = { 0, 0, 0 };
        int rr, y0 = (int)lrintf(t->y), x0 = (int)lrintf(t->x), dy, dx, an = 0;
        if (reach < 2.2f * s) reach = 2.2f * s;
        if (reach > 6.0f * s) reach = 6.0f * s;
        rr = (int)ceilf(reach + 1.5f * s);
        if (big > 1) big = 1;
        for (dy = -rr; dy <= rr; dy++) for (dx = -rr; dx <= rr; dx++) {   /* what surrounds it fills the hole */
            float yy = (float)(y0 + dy) - t->y, xx = (float)(x0 + dx) - t->x, d = sqrtf(yy * yy + xx * xx);
            if (d > reach && d <= reach + 1.5f * s) {
                size_t q = (size_t)wrapi(y0 + dy, h) * w + wrapi(x0 + dx, w);
                for (c = 0; c < 3; c++) fill[c] += rgb[c][q];
                an++;
            }
        }
        if (an) for (c = 0; c < 3; c++) fill[c] /= an;
        else for (c = 0; c < 3; c++) fill[c] = bg[c][(size_t)wrapi(y0, h) * w + wrapi(x0, w)];
        sig = core * (0.28f + 0.22f * big) * s;
        gs = 0.9f * s + 1.2f * s * big;
        ga = 0.12f + 0.25f * big;
        bright = t->top * 1.25f + 0.05f; if (bright > 1) bright = 1;
        for (dy = -rr; dy <= rr; dy++) for (dx = -rr; dx <= rr; dx++) {
            float yy = (float)(y0 + dy) - t->y, xx = (float)(x0 + dx) - t->x, d2 = yy * yy + xx * xx, d = sqrtf(d2);
            float wg = (reach - d) / (1.2f * s) + 1, g;
            size_t q = (size_t)wrapi(y0 + dy, h) * w + wrapi(x0 + dx, w);
            if (wg < 0) wg = 0;
            if (wg > 1) wg = 1;
            g = expf(-d2 / (2 * sig * sig)) + ga * expf(-d2 / (2 * gs * gs));
            for (c = 0; c < 3; c++) {
                out[c][q] = out[c][q] * (1 - wg) + fill[c] * wg;
                add[c][q] += g * bright * (0.75f * t->col[c] + 0.25f);   /* the star's colour, whiter at the core */
            }
        }
    }
    for (i = 0; i < np; i++) for (c = 0; c < 3; c++) {   /* screen blend: points never clip harshly */
        float a = add[c][i] > 1 ? 1 : add[c][i], v = 1 - (1 - out[c][i]) * (1 - a);
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        bgra[i * 4 + 2 - c] = (uint8_t)(v * 255.0f + 0.5f);
    }
    goto done;
oom:
    nstar = -1;
done:
    for (c = 0; c < 3; c++) { free(rgb[c]); free(bg[c]); free(out[c]); free(add[c]); }
    free(ex); free(exs); free(tmp); free(mx); free(py); free(px); free(st);
    return nstar;
}
