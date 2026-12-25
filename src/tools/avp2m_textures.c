/*
 * avp2m_textures.exe - writes the game's textures as PNG files, from the player's own install.
 *
 *   avp2m_textures.exe extract <output folder> <pad> <AVP2 folder> [Primal Hunt folder]
 *   avp2m_textures.exe crop <upscaled folder> <output folder> <scale> <pad> [originals folder]
 *   avp2m_textures.exe pack <mods\textures folder>
 *   avp2m_textures.exe heights <mods\textures folder>
 *   avp2m_textures.exe stars <mods\textures folder>
 *
 * pack turns every PNG in mods\textures into what the renderer loads fastest and keeps smallest: a .dds
 * next to it, block-compressed (BC1, or BC3 with alpha) with its mip chain, and a normal map <name>_n.dds
 * (BC5). The 32-bit game can only hold so much: uncompressed 4x textures run it out of memory. Normal maps
 * are made per kind of texture: human skin gets only fine detail and its painted look softened (the AI
 * upscale draws outlines on faces), creatures (aliens, predators) and the level get stronger relief.
 * Character skins (creatures, people) also get a height map <name>_h.dds (BC4) for the renderer's
 * displacement: the skin's broad shapes from its shading, evened out so dark and bright skins rise alike.
 * heights makes only those, for skins packed before height maps existed. Only aliens and the predalien get them
 * (the renderer displaces nothing else).
 * Starfields (the menus' space backdrops, the levels' night skies; a list below) are rebuilt with sharp
 * stars (stars.c): the AI upscale turns small stars into blobs. They are kept uncompressed (block
 * compression smears points again). stars remakes only those, for textures packed before it existed.
 * A .dds that is newer than its PNG is left alone; delete the .dds files to pack again.
 *
 * extract writes each texture with <pad> pixels of its own opposite edges around it (textures repeat in
 * the game), so an upscaler sees the neighbours a tiling texture really has; crop then cuts the padding
 * (pad x scale) off the upscaled images and writes the final mods\textures files. Pad 0 writes them as is.
 *
 * The .rez archives are read in the games' own load order (AVP2's, then Primal Hunt's when given), so each
 * texture comes out as the game would use it. Each PNG keeps the texture's path in the archives
 * (WorldTextures\Walls\x.dtx -> <out>\WorldTextures\Walls\x.png): the name the renderer looks for under
 * mods\textures\. The largest mip is written, alpha kept. Textures already written are skipped.
 *
 * The textures belong to the games' owners: use them with your own copy, don't share them.
 *
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE.
 */
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <math.h>

#include "stars.h"
#define STB_DXT_IMPLEMENTATION
#include "../../third_party/stb/stb_dxt.h"

static const GUID k_clsid_wic = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID k_iid_wicfactory = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
static const GUID k_fmt_bgra = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f } };
static const GUID k_container_png = { 0x1b7cfaf4, 0x713f, 0x473c, { 0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf } };

static const char *const k_avp2_rez[] = { "AVP2.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ", "MULTI.REZ",
                                          "AVP2L.REZ", "AVP2DLL.REZ", "AVP2P.REZ", "AVP2P1.REZ", "AVP2SP.REZ", "AVP2P5.REZ", NULL };
static const char *const k_ph_rez[] = { "multi.rez", "AVP2dll.rez", "AVP2l.rez", "dialogue.rez", "avp2p.rez", "avp2p1.rez", "avp2x.rez", NULL };

/* ---- every .dtx in the archives, the last archive winning ---- */

typedef struct { char path[260]; char rez[MAX_PATH]; unsigned pos, size; } Entry;
static Entry *g_e;
static size_t g_n, g_cap;

static void add(const char *path, const char *rez, unsigned pos, unsigned size)
{
    size_t i;
    for (i = 0; i < g_n; i++)
        if (!_stricmp(g_e[i].path, path)) break;
    if (i == g_n) {
        if (g_n == g_cap) {
            g_cap = g_cap ? g_cap * 2 : 4096;
            g_e = (Entry *)realloc(g_e, g_cap * sizeof *g_e);
            if (!g_e) { fprintf(stderr, "out of memory\n"); exit(1); }
        }
        g_n++;
    }
    _snprintf(g_e[i].path, sizeof g_e[i].path, "%s", path);
    _snprintf(g_e[i].rez, sizeof g_e[i].rez, "%s", rez);
    g_e[i].pos = pos;
    g_e[i].size = size;
}

static void walk(FILE *f, const char *rez, unsigned pos, unsigned size, const char *prefix, int depth)
{
    unsigned char *d;
    unsigned i = 0;
    if (depth > 16 || size > 16u * 1024 * 1024) return;
    d = (unsigned char *)malloc(size + 1);
    if (!d) return;
    if (fseek(f, (long)pos, SEEK_SET) || fread(d, 1, size, f) != size) { free(d); return; }
    d[size] = 0;
    while (i + 4 <= size) {
        unsigned type = *(unsigned *)(d + i);
        i += 4;
        if (type == 1) {
            unsigned p, s;
            char sub[260];
            if (i + 12 > size) break;
            p = *(unsigned *)(d + i); s = *(unsigned *)(d + i + 4);
            i += 12;
            _snprintf(sub, sizeof sub, "%s%s\\", prefix, (const char *)d + i); sub[sizeof sub - 1] = 0;
            i += (unsigned)strlen((const char *)d + i) + 1;
            walk(f, rez, p, s, sub, depth + 1);
        } else {
            unsigned p, s, nk;
            char ext[5], full[260];
            const char *name;
            if (i + 24 > size) break;
            p = *(unsigned *)(d + i); s = *(unsigned *)(d + i + 4);
            ext[0] = (char)d[i + 19]; ext[1] = (char)d[i + 18]; ext[2] = (char)d[i + 17]; ext[3] = (char)d[i + 16]; ext[4] = 0;
            nk = *(unsigned *)(d + i + 20);
            i += 24;
            name = (const char *)d + i;
            i += (unsigned)strlen(name) + 1;
            i += (unsigned)strlen((const char *)d + i) + 1;
            i += 4 * nk;
            {
                int a = 0;
                while (a < 4 && (ext[a] == 0 || ext[a] == ' ')) a++;
                if (_strnicmp(ext + a, "DTX", 3)) continue;
            }
            {
                _snprintf(full, sizeof full, "%s%s.dtx", prefix, name); full[sizeof full - 1] = 0;
                add(full, rez, p, s);
            }
        }
    }
    free(d);
}

static void read_rez(const char *dir, const char *name)
{
    char p[MAX_PATH];
    unsigned hdr[3];
    FILE *f;
    _snprintf(p, sizeof p, "%s\\%s", dir, name); p[sizeof p - 1] = 0;
    f = fopen(p, "rb");
    if (!f) return;
    if (!fseek(f, 127, SEEK_SET) && fread(hdr, 4, 3, f) == 3) {
        size_t before = g_n;
        walk(f, p, hdr[1], hdr[2], "", 0);
        printf("  %s: %u textures known so far (+%u)\n", p, (unsigned)g_n, (unsigned)(g_n - before));
    }
    fclose(f);
}

/* ---- DTX to BGRA ---- */

static void rgb565(unsigned c, uint8_t *o)
{
    o[2] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
    o[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
    o[0] = (uint8_t)((c & 31) * 255 / 31);
    o[3] = 255;
}

static void color_block(const uint8_t *b, uint8_t pal[4][4], int dxt1)
{
    unsigned c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    int k;
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    for (k = 0; k < 3; k++) {
        if (c0 > c1 || !dxt1) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        } else {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = (uint8_t)((c0 > c1 || !dxt1) ? 255 : 0);
}

static uint8_t *decode(const uint8_t *d, unsigned n, unsigned *ow, unsigned *oh)
{
    unsigned w, h, nm, bpp, bx, by;
    const uint8_t *s = d + 0xA4;
    uint8_t *out;
    if (n < 0xA4 || *(const uint32_t *)d != 0 || *(const int32_t *)(d + 4) != -5) return NULL;
    w = *(const uint16_t *)(d + 8); h = *(const uint16_t *)(d + 10); nm = *(const uint16_t *)(d + 12);
    bpp = d[0x1A] ? d[0x1A] : 3;
    if (!w || !h || w > 4096 || h > 4096 || !nm || nm > 15) return NULL;
    out = (uint8_t *)malloc((size_t)w * h * 4);
    if (!out) return NULL;
    if (bpp == 3) {
        if (n - 0xA4 < w * h * 4) { free(out); return NULL; }
        memcpy(out, s, (size_t)w * h * 4);
    } else if (bpp >= 4 && bpp <= 6) {
        unsigned bs = bpp == 4 ? 8 : 16, bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (n - 0xA4 < bw * bh * bs) { free(out); return NULL; }
        for (by = 0; by < bh; by++) for (bx = 0; bx < bw; bx++) {
            const uint8_t *b = s + (by * bw + bx) * bs, *cb = bpp == 4 ? b : b + 8;
            uint8_t pal[4][4], alpha[16];
            unsigned bits = cb[4] | cb[5] << 8 | cb[6] << 16 | (unsigned)cb[7] << 24, t;
            color_block(cb, pal, bpp == 4);
            for (t = 0; t < 16; t++) alpha[t] = 255;
            if (bpp == 5) {
                for (t = 0; t < 16; t++) alpha[t] = (uint8_t)(((b[t >> 1] >> ((t & 1) * 4)) & 15) * 17);
            } else if (bpp == 6) {
                unsigned a0 = b[0], a1 = b[1], av[8], k;
                uint64_t ab = 0;
                for (k = 0; k < 6; k++) ab |= (uint64_t)b[2 + k] << (8 * k);
                av[0] = a0; av[1] = a1;
                for (k = 2; k < 8; k++)
                    av[k] = a0 > a1 ? ((8 - k) * a0 + (k - 1) * a1) / 7 : (k < 6 ? ((6 - k) * a0 + (k - 1) * a1) / 5 : (k == 6 ? 0 : 255));
                for (t = 0; t < 16; t++) alpha[t] = (uint8_t)av[(ab >> (3 * t)) & 7];
            }
            for (t = 0; t < 16; t++) {
                unsigned px = bx * 4 + (t & 3), py = by * 4 + (t >> 2);
                uint8_t *o;
                if (px >= w || py >= h) continue;
                o = out + ((size_t)py * w + px) * 4;
                memcpy(o, pal[(bits >> (2 * t)) & 3], 4);
                if (bpp != 4) o[3] = alpha[t];
            }
        }
    } else {
        free(out);
        return NULL;
    }
    *ow = w; *oh = h;
    return out;
}

/* ---- PNG out (Windows Imaging Component) ---- */

static IWICImagingFactory *g_wic;

static int write_png(const char *path, const uint8_t *bgra, unsigned w, unsigned h)
{
    WCHAR wp[MAX_PATH * 2];
    IWICStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    WICPixelFormatGUID pf = k_fmt_bgra;
    int ok = 0;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH * 2);
    if (FAILED(IWICImagingFactory_CreateStream(g_wic, &st))) goto done;
    if (FAILED(IWICStream_InitializeFromFilename(st, wp, GENERIC_WRITE))) goto done;
    if (FAILED(IWICImagingFactory_CreateEncoder(g_wic, &k_container_png, NULL, &enc))) goto done;
    if (FAILED(IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache))) goto done;
    if (FAILED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, NULL))) goto done;
    if (FAILED(IWICBitmapFrameEncode_Initialize(fr, NULL))) goto done;
    if (FAILED(IWICBitmapFrameEncode_SetSize(fr, w, h))) goto done;
    if (FAILED(IWICBitmapFrameEncode_SetPixelFormat(fr, &pf))) goto done;
    if (FAILED(IWICBitmapFrameEncode_WritePixels(fr, h, w * 4, w * h * 4, (BYTE *)bgra))) goto done;
    if (FAILED(IWICBitmapFrameEncode_Commit(fr)) || FAILED(IWICBitmapEncoder_Commit(enc))) goto done;
    ok = 1;
done:
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IWICStream_Release(st);
    return ok;
}

static uint8_t *wrap_pad(const uint8_t *px, unsigned w, unsigned h, unsigned pad)
{
    unsigned W = w + 2 * pad, H = h + 2 * pad, x, y;
    uint8_t *o = (uint8_t *)malloc((size_t)W * H * 4);
    if (!o) return NULL;
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
        unsigned sx = (x + w * 64 - pad) % w, sy = (y + h * 64 - pad) % h;
        memcpy(o + ((size_t)y * W + x) * 4, px + ((size_t)sy * w + sx) * 4, 4);
    }
    return o;
}

static uint8_t *read_png(const char *path, unsigned *ow, unsigned *oh)
{
    WCHAR wp[MAX_PATH * 2];
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    UINT w = 0, h = 0;
    uint8_t *px = NULL;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wp, MAX_PATH * 2);
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(g_wic, wp, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) && SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &w, &h)) &&
        w && h && w <= 32768 && h <= 32768 && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(g_wic, &cv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &k_fmt_bgra, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)) &&
        (px = (uint8_t *)malloc((size_t)w * h * 4)) != NULL &&
        FAILED(IWICFormatConverter_CopyPixels(cv, NULL, w * 4, w * h * 4, px))) {
        free(px); px = NULL;
    }
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    *ow = w; *oh = h;
    return px;
}

static void make_dirs(char *path)
{
    char *p;
    for (p = path; *p; p++) {
        if ((*p == '\\' || *p == '/') && p > path && p[-1] != ':') {
            char c = *p;
            *p = 0;
            CreateDirectoryA(path, NULL);
            *p = c;
        }
    }
}

static unsigned g_crop_done, g_crop_skip, g_crop_bad, g_crop_regrain;
static int kind_of(const char *path);
#define REGRAIN_MIX 0.3f   /* share of the plain enlargement in human skins (tried Dec 2026: the AI look alone read as cel shading) */

/* Catmull-Rom sample of a BGRA image at (x, y) in pixels (centres at .5), wrapping (the sources carry their wrapped
   edges already, so clamping would do too) */
static void bicubic(const uint8_t *p, unsigned w, unsigned h, float x, float y, float *out)
{
    int ix = (int)floorf(x - 0.5f), iy = (int)floorf(y - 0.5f), i, j, c;
    float fx = x - 0.5f - ix, fy = y - 0.5f - iy, wx[4], wy[4];
    #define CR(t, a) ((a) == 0 ? ((-0.5f*(t)+1.0f)*(t)-0.5f)*(t) : (a) == 1 ? (1.5f*(t)-2.5f)*(t)*(t)+1.0f : \
                      (a) == 2 ? ((-1.5f*(t)+2.0f)*(t)+0.5f)*(t) : (0.5f*(t)-0.5f)*(t)*(t))
    for (i = 0; i < 4; i++) { wx[i] = CR(fx, i); wy[i] = CR(fy, i); }
    #undef CR
    for (c = 0; c < 3; c++) out[c] = 0;
    for (j = 0; j < 4; j++) {
        int yy = iy - 1 + j;
        yy = yy < 0 ? 0 : yy >= (int)h ? (int)h - 1 : yy;
        for (i = 0; i < 4; i++) {
            int xx = ix - 1 + i;
            const uint8_t *q;
            xx = xx < 0 ? 0 : xx >= (int)w ? (int)w - 1 : xx;
            q = p + ((size_t)yy * w + xx) * 4;
            for (c = 0; c < 3; c++) out[c] += q[c] * wx[i] * wy[j];
        }
    }
}

/* crop: cut the wrapped edges off; with the originals' folder (orig), human skins also get a plain enlargement of the
   original mixed back in (REGRAIN_MIX), so cloth and skin keep their material instead of the AI's flat paint */
static void crop_tree(const char *in, const char *out, unsigned scale, unsigned pad, const char *orig)
{
    char pat[MAX_PATH * 2], src[MAX_PATH * 2], dst[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    _snprintf(pat, sizeof pat, "%s\\*", in); pat[sizeof pat - 1] = 0;
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        size_t n = strlen(fd.cFileName);
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        _snprintf(src, sizeof src, "%s\\%s", in, fd.cFileName); src[sizeof src - 1] = 0;
        _snprintf(dst, sizeof dst, "%s\\%s", out, fd.cFileName); dst[sizeof dst - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char osub[MAX_PATH * 2];
            if (orig) { _snprintf(osub, sizeof osub, "%s\\%s", orig, fd.cFileName); osub[sizeof osub - 1] = 0; }
            crop_tree(src, dst, scale, pad, orig ? osub : NULL);
            continue;
        }
        if (n < 5 || _stricmp(fd.cFileName + n - 4, ".png")) continue;
        if (GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) { g_crop_skip++; continue; }
        {
            unsigned w, hh, cut = pad * scale, y;
            uint8_t *px = read_png(src, &w, &hh), *o;
            if (!px || w <= 2 * cut || hh <= 2 * cut) { free(px); g_crop_bad++; continue; }
            o = (uint8_t *)malloc((size_t)(w - 2 * cut) * (hh - 2 * cut) * 4);
            if (!o) { free(px); g_crop_bad++; continue; }
            for (y = 0; y < hh - 2 * cut; y++)
                memcpy(o + (size_t)y * (w - 2 * cut) * 4, px + ((size_t)(y + cut) * w + cut) * 4, (size_t)(w - 2 * cut) * 4);
            if (orig && kind_of(dst) == 1 /* KIND_HUMAN */) {
                char op[MAX_PATH * 2];
                unsigned ow, oh, x;
                uint8_t *sp;
                _snprintf(op, sizeof op, "%s\\%s", orig, fd.cFileName); op[sizeof op - 1] = 0;
                sp = read_png(op, &ow, &oh);
                if (sp && ow * scale == w && oh * scale == hh) {
                    unsigned cw = w - 2 * cut, ch = hh - 2 * cut;
                    for (y = 0; y < ch; y++) for (x = 0; x < cw; x++) {
                        float c3[3];
                        uint8_t *d = o + ((size_t)y * cw + x) * 4;
                        int c;
                        bicubic(sp, ow, oh, (x + cut + 0.5f) / scale, (y + cut + 0.5f) / scale, c3);
                        for (c = 0; c < 3; c++) {
                            float v = d[c] * (1.0f - REGRAIN_MIX) + c3[c] * REGRAIN_MIX;
                            d[c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
                        }
                    }
                    g_crop_regrain++;
                }
                free(sp);
            }
            make_dirs(dst);
            if (write_png(dst, o, w - 2 * cut, hh - 2 * cut)) g_crop_done++; else g_crop_bad++;
            free(o); free(px);
            if (g_crop_done && (g_crop_done % 250) == 0) printf("  %u written\n", g_crop_done);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}


/* ---- pack: PNG -> BC-compressed DDS with mips, plus a BC5 normal map ---- */

enum { KIND_WORLD, KIND_HUMAN, KIND_CREATURE, KIND_FLAT };

static int has(const char *up, const char *needle) { return strstr(up, needle) != NULL; }

static int kind_of(const char *path)
{
    char up[MAX_PATH * 2];
    size_t i;
    for (i = 0; path[i] && i < sizeof up - 1; i++) up[i] = (char)(path[i] == '/' ? '\\' : toupper((unsigned char)path[i]));
    up[i] = 0;
    if (has(up, "\\INTERFACE\\") && has(up, "\\MENUS\\SKINS\\")) {   /* the 3D characters in the menus */
        if (has(up, "SP_MARINE") || has(up, "SP_CORPORATE") || has(up, "DUNYA") || has(up, "SP_HUMAN")) return KIND_HUMAN;
        if (has(up, "SP_DRONE") || has(up, "PRED") || has(up, "SP_ALIEN") || has(up, "SP_ANCIENT")) return KIND_CREATURE;
    }
    if (has(up, "\\INTERFACE\\") || has(up, "\\SPRITETEXTURES\\") || has(up, "VISION\\") || has(up, "\\SFX\\")) return KIND_FLAT;
    if (has(up, "\\SKINS\\")) {
        if (has(up, "ALIEN") || has(up, "PRED") || has(up, "HUGGER") || has(up, "QUEEN") || has(up, "BRSTR") ||
            has(up, "DRONE") || has(up, "RUNNER") || has(up, "PRAETORIAN") || has(up, "EGG")) return KIND_CREATURE;
        if (has(up, "\\CHARACTERS\\MARINE\\")) return KIND_HUMAN;
        if (has(up, "\\PROPS\\") && (has(up, "HEAD") || has(up, "TORSO") || has(up, "ARMS") || has(up, "LEGS") ||
                                     has(up, "DEAD") || has(up, "BODY") || has(up, "LABOR") || has(up, "SCIENTIST")))
            return KIND_HUMAN;
    }
    return KIND_WORLD;
}

/* The renderer displaces only aliens and the predalien (humans and predators looked puffy with it), so only their
   skins get height maps; the others would be loaded for nothing. */
static int wants_height(const char *path)
{
    char up[MAX_PATH * 2];
    size_t i;
    if (kind_of(path) != KIND_CREATURE) return 0;
    for (i = 0; path[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)path[i]);
    up[i] = 0;
    return !has(up, "PRED") || has(up, "PREDALIEN");
}

typedef struct { unsigned w, h; uint8_t *p; } Img;   /* BGRA */

static Img downsample(const Img *s)
{
    Img d;
    unsigned x, y;
    d.w = s->w > 1 ? s->w / 2 : 1; d.h = s->h > 1 ? s->h / 2 : 1;
    d.p = (uint8_t *)malloc((size_t)d.w * d.h * 4);
    if (!d.p) return d;
    for (y = 0; y < d.h; y++) for (x = 0; x < d.w; x++) {
        unsigned x0 = x * 2 < s->w ? x * 2 : s->w - 1, x1 = x * 2 + 1 < s->w ? x * 2 + 1 : s->w - 1;
        unsigned y0 = y * 2 < s->h ? y * 2 : s->h - 1, y1 = y * 2 + 1 < s->h ? y * 2 + 1 : s->h - 1;
        int c;
        for (c = 0; c < 4; c++)
            d.p[(y * d.w + x) * 4 + c] = (uint8_t)((s->p[(y0 * s->w + x0) * 4 + c] + s->p[(y0 * s->w + x1) * 4 + c] +
                                                   s->p[(y1 * s->w + x0) * 4 + c] + s->p[(y1 * s->w + x1) * 4 + c] + 2) / 4);
    }
    return d;
}

/* Human skin: blend toward a soft (quarter size, bilinear back up) version, which takes the painted
   outlines the AI upscale draws on faces back out while keeping most of the new sharpness. */
static void soften(Img *im, float amount)
{
    Img a = downsample(im), b;
    unsigned x, y;
    if (!a.p) return;
    b = downsample(&a);
    free(a.p);
    if (!b.p) return;
    for (y = 0; y < im->h; y++) for (x = 0; x < im->w; x++) {
        float fx = ((float)x + 0.5f) * b.w / im->w - 0.5f, fy = ((float)y + 0.5f) * b.h / im->h - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - x0, ty = fy - y0;
        int c;
        for (c = 0; c < 3; c++) {
#define BP(xx, yy) (float)b.p[((((yy) + (int)b.h) % (int)b.h) * b.w + (((xx) + (int)b.w) % (int)b.w)) * 4 + c]
            float v = (BP(x0, y0) * (1 - tx) + BP(x0 + 1, y0) * tx) * (1 - ty) + (BP(x0, y0 + 1) * (1 - tx) + BP(x0 + 1, y0 + 1) * tx) * ty;
#undef BP
            uint8_t *o = im->p + ((size_t)y * im->w + x) * 4 + c;
            *o = (uint8_t)(*o + (v - *o) * amount + 0.5f);
        }
    }
    free(b.p);
}

/* Human skins: a fine grain (luminance, a little softened so it reads as weave and pores rather than
   pixels): the upscale leaves cloth and skin as flat painted areas, a cel-shaded look on characters. */
static void add_grain(Img *im, float amount)
{
    unsigned x, y, w = im->w, h = im->h;
    float *n = (float *)malloc(sizeof(float) * w * h), *t = (float *)malloc(sizeof(float) * w * h);
    uint32_t s = 0x9E3779B9u ^ (w * 7919u + h);
    if (!n || !t) { free(n); free(t); return; }
    for (y = 0; y < (size_t)w * h; y++) {   /* uniform sum of 4: close to a normal distribution, sd 1 */
        float v = 0;
        int k;
        for (k = 0; k < 4; k++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; v += (float)(s & 0xFFFF) / 65535.0f; }
        n[y] = (v - 2.0f) * 1.732f;
    }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {   /* 3x3 tent, wrapping: softened, sd about 0.5 */
        float v = 0;
        int dx, dy;
        for (dy = -1; dy <= 1; dy++) for (dx = -1; dx <= 1; dx++)
            v += n[((y + h + dy) % h) * w + (x + w + dx) % w] * (float)((2 - abs(dx)) * (2 - abs(dy)));
        t[y * w + x] = v / 16.0f * 2.0f;
    }
    for (y = 0; y < (size_t)w * h; y++) {
        uint8_t *p = im->p + (size_t)y * 4;
        float lum = (p[0] + p[1] + p[2]) / 3.0f, g = t[y] * amount * (0.4f + 0.6f * (lum > 128 ? 1 : lum / 128));
        int c;
        for (c = 0; c < 3; c++) { float v = p[c] + g; p[c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f); }
    }
    free(n);
    free(t);
}

/* Box blur of radius r, wrapping (textures repeat), each direction a running sum: the same cost at any r */
static void box_blur(float *a, float *tmp, unsigned w, unsigned h, int r)
{
    unsigned x, y;
    int k;
    float inv = 1.0f / (2 * r + 1);
    for (y = 0; y < h; y++) {
        const float *row = a + (size_t)y * w;
        float sum = 0;
        for (k = -r; k <= r; k++) sum += row[((k % (int)w) + (int)w) % (int)w];
        for (x = 0; x < w; x++) {
            tmp[(size_t)y * w + x] = sum * inv;
            sum += row[(((int)x + r + 1) % (int)w + (int)w) % (int)w] - row[(((int)x - r) % (int)w + (int)w) % (int)w];
        }
    }
    for (x = 0; x < w; x++) {
        float sum = 0;
        for (k = -r; k <= r; k++) sum += tmp[(size_t)(((k % (int)h) + (int)h) % (int)h) * w + x];
        for (y = 0; y < h; y++) {
            a[(size_t)y * w + x] = sum * inv;
            sum += tmp[(size_t)((((int)y + r + 1) % (int)h + (int)h) % (int)h) * w + x] - tmp[(size_t)((((int)y - r) % (int)h + (int)h) % (int)h) * w + x];
        }
    }
}

/* Normal map (x right, y down the image, z out; stored R, G, B) from brightness, high-passed so
   painted colour regions (dark eyebrows, a red stripe) don't become dents: only detail smaller than
   about 1/32 of the texture shapes the surface. */
static Img normal_map(const Img *im, float k, int detail_only)
{
    Img n;
    unsigned w = im->w, h = im->h, x, y;
    float *hg = (float *)malloc((size_t)w * h * sizeof(float)), *lo = (float *)malloc((size_t)w * h * sizeof(float)),
          *tmp = (float *)malloc((size_t)w * h * sizeof(float));
    n.w = w; n.h = h; n.p = (uint8_t *)malloc((size_t)w * h * 4);
    if (!hg || !lo || !tmp || !n.p) { free(hg); free(lo); free(tmp); free(n.p); n.p = NULL; return n; }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        const uint8_t *q = im->p + ((size_t)y * w + x) * 4;
        hg[y * w + x] = lo[y * w + x] = (q[2] * 0.299f + q[1] * 0.587f + q[0] * 0.114f) / 255.0f;
    }
    {
        int r = (int)(w < h ? w : h) / (detail_only ? 96 : 32);
        if (r < 1) r = 1;
        box_blur(lo, tmp, w, h, r);
        box_blur(lo, tmp, w, h, r);
        for (y = 0; y < w * h; y++) hg[y] -= lo[y];
        box_blur(hg, tmp, w, h, 1);
    }
#define H(xx, yy) hg[((((int)(yy)) + (int)h) % (int)h) * w + ((((int)(xx)) + (int)w) % (int)w)]
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        int xi = (int)x, yi = (int)y;
        float dx = (H(xi + 1, yi - 1) + 2 * H(xi + 1, yi) + H(xi + 1, yi + 1)) - (H(xi - 1, yi - 1) + 2 * H(xi - 1, yi) + H(xi - 1, yi + 1));
        float dy = (H(xi - 1, yi + 1) + 2 * H(xi, yi + 1) + H(xi + 1, yi + 1)) - (H(xi - 1, yi - 1) + 2 * H(xi, yi - 1) + H(xi + 1, yi - 1));
        float nx = -dx * k, ny = -dy * k, l = 1.0f / sqrtf(nx * nx + ny * ny + 1);
        uint8_t *o = n.p + ((size_t)y * w + x) * 4;
        o[2] = (uint8_t)(nx * l * 127.5f + 127.5f);
        o[1] = (uint8_t)(ny * l * 127.5f + 127.5f);
        o[0] = (uint8_t)(l * 127.5f + 127.5f);
        o[3] = 255;
    }
#undef H
    free(hg); free(lo); free(tmp);
    return n;
}

/* Height map for displacement (grey, 128 = the surface as modelled): the broad shapes of the skin's shading.
   Painted shading is light falling on a shape, so brighter than the area around it reads as raised and
   darker as sunk; fine speckle is blurred away first (it would only make lumps), and the result is divided
   by how much the shading varies around it, so a dark alien and a pale face get the same range. */
static Img height_map(const Img *im, int human)
{
    Img o;
    unsigned w = im->w, h = im->h, x, y, sz = w < h ? w : h;
    size_t i, n = (size_t)w * h;
    float *a = (float *)malloc(n * sizeof(float)), *b = (float *)malloc(n * sizeof(float)),
          *v = (float *)malloc(n * sizeof(float)), *tmp = (float *)malloc(n * sizeof(float));
    int r1 = (int)sz / (human ? 192 : 384), r2 = (int)sz / (human ? 12 : 20);
    o.w = w; o.h = h; o.p = (uint8_t *)malloc(n * 4);
    if (!a || !b || !v || !tmp || !o.p) { free(a); free(b); free(v); free(tmp); free(o.p); o.p = NULL; return o; }
    if (r1 < 1) r1 = 1;
    if (r2 < 2) r2 = 2;
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        const uint8_t *q = im->p + ((size_t)y * w + x) * 4;
        a[y * w + x] = (q[2] * 0.299f + q[1] * 0.587f + q[0] * 0.114f) / 255.0f;
    }
    memcpy(b, a, n * sizeof(float));
    box_blur(a, tmp, w, h, r1); box_blur(a, tmp, w, h, r1);
    box_blur(b, tmp, w, h, r2); box_blur(b, tmp, w, h, r2);
    for (i = 0; i < n; i++) { a[i] -= b[i]; v[i] = a[i] * a[i]; }
    box_blur(v, tmp, w, h, r2); box_blur(v, tmp, w, h, r2);
    for (i = 0; i < n; i++) {
        float t = a[i] / (sqrtf(v[i]) * 2.5f + 0.015f), g = tanhf(t);
        uint8_t c = (uint8_t)(g * 127.0f + 128.0f);
        o.p[i * 4] = o.p[i * 4 + 1] = o.p[i * 4 + 2] = c; o.p[i * 4 + 3] = 255;
    }
    free(a); free(b); free(v); free(tmp);
    return o;
}

/* fmt: 1 BC1, 3 BC3, 4 BC4 (height: from R), 5 BC5 (normal: x from R, y from G) */
static int write_dds(const char *path, Img level0, int fmt)   /* fmt 0: uncompressed BGRA */
{
    FILE *f;
    unsigned mips = 1, w = level0.w, h = level0.h, lv;
    uint32_t hdr[32];
    Img cur = level0;
    while ((w >> mips) || (h >> mips)) mips++;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 0x20534444;                         /* "DDS " */
    hdr[1] = 124; hdr[2] = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000;
    hdr[3] = h; hdr[4] = w;
    hdr[5] = ((w + 3) / 4) * ((h + 3) / 4) * (fmt == 1 || fmt == 4 ? 8 : 16);
    hdr[7] = mips;
    hdr[19] = 32; hdr[20] = 0x4;
    hdr[21] = fmt == 1 ? 0x31545844 : fmt == 3 ? 0x35545844 : fmt == 4 ? 0x31495441 : 0x32495441;   /* DXT1, DXT5, ATI1, ATI2 */
    if (fmt == 0) {   /* 32-bit BGRA: pitch, RGB with alpha, the masks */
        hdr[2] = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x20000;
        hdr[5] = w * 4;
        hdr[20] = 0x40 | 0x1; hdr[21] = 0; hdr[22] = 32;
        hdr[23] = 0x00FF0000; hdr[24] = 0x0000FF00; hdr[25] = 0x000000FF; hdr[26] = 0xFF000000;
    }
    hdr[27] = 0x1000 | 0x400000 | 0x8;
    f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(hdr, 4, 32, f);
    for (lv = 0; lv < mips; lv++) {
        unsigned bx, by, bw = (cur.w + 3) / 4, bh = (cur.h + 3) / 4;
        if (fmt == 0) { fwrite(cur.p, 4, (size_t)cur.w * cur.h, f); bw = bh = 0; }
        for (by = 0; by < bh; by++) for (bx = 0; bx < bw; bx++) {
            uint8_t blk[64], out[16];
            int t;
            for (t = 0; t < 16; t++) {
                unsigned px = bx * 4 + (t & 3), py = by * 4 + (t >> 2);
                const uint8_t *q;
                if (px >= cur.w) px = cur.w - 1;
                if (py >= cur.h) py = cur.h - 1;
                q = cur.p + ((size_t)py * cur.w + px) * 4;
                if (fmt == 4) blk[t] = q[2];
                else if (fmt == 5) { blk[t * 2] = q[2]; blk[t * 2 + 1] = q[1]; }
                else { blk[t * 4] = q[2]; blk[t * 4 + 1] = q[1]; blk[t * 4 + 2] = q[0]; blk[t * 4 + 3] = q[3]; }
            }
            if (fmt == 4) stb_compress_bc4_block(out, blk);
            else if (fmt == 5) stb_compress_bc5_block(out, blk);
            else stb_compress_dxt_block(out, blk, fmt == 3, STB_DXT_HIGHQUAL);
            fwrite(out, 1, fmt == 1 || fmt == 4 ? 8 : 16, f);
        }
        if (lv + 1 < mips) {
            Img nx = downsample(&cur);
            if (cur.p != level0.p) free(cur.p);
            if (!nx.p) { fclose(f); return 0; }
            if (fmt == 5) {   /* keep normals unit length down the chain */
                size_t i;
                for (i = 0; i < (size_t)nx.w * nx.h; i++) {
                    uint8_t *q = nx.p + i * 4;
                    float a = q[2] / 127.5f - 1, b = q[1] / 127.5f - 1, c = q[0] / 127.5f - 1, l = sqrtf(a * a + b * b + c * c);
                    if (l > 1e-4f) { q[2] = (uint8_t)(a / l * 127.5f + 127.5f); q[1] = (uint8_t)(b / l * 127.5f + 127.5f); q[0] = (uint8_t)(c / l * 127.5f + 127.5f); }
                }
            }
            cur = nx;
        }
    }
    if (cur.p != level0.p) free(cur.p);
    return fclose(f) == 0;
}

static unsigned g_pk_done, g_pk_skip, g_pk_bad;

static int newer(const char *a, const char *b)   /* is a newer than b? */
{
    WIN32_FILE_ATTRIBUTE_DATA fa, fb;
    if (!GetFileAttributesExA(a, GetFileExInfoStandard, &fa) || !GetFileAttributesExA(b, GetFileExInfoStandard, &fb)) return 0;
    return CompareFileTime(&fa.ftLastWriteTime, &fb.ftLastWriteTime) > 0;
}

static unsigned g_ht_done;

static void write_height(const char *src, const Img *im, int kind)
{
    char hds[MAX_PATH * 2];
    Img hm;
    if (kind != KIND_CREATURE || !wants_height(src)) return;
    _snprintf(hds, sizeof hds, "%.*s_h.dds", (int)strlen(src) - 4, src); hds[sizeof hds - 1] = 0;
    hm = height_map(im, kind == KIND_HUMAN);
    if (hm.p) { if (write_dds(hds, hm, 4)) g_ht_done++; else g_pk_bad++; free(hm.p); }
}

/* heights: height maps only, for character skins whose _h.dds is missing or older than the PNG */
static void heights_tree(const char *dir)
{
    char pat[MAX_PATH * 2], src[MAX_PATH * 2], hds[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE hf;
    _snprintf(pat, sizeof pat, "%s\\*", dir); pat[sizeof pat - 1] = 0;
    hf = FindFirstFileA(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        size_t n = strlen(fd.cFileName);
        int kind;
        Img im;
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        _snprintf(src, sizeof src, "%s\\%s", dir, fd.cFileName); src[sizeof src - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { heights_tree(src); continue; }
        if (n < 5 || _stricmp(fd.cFileName + n - 4, ".png") || (n > 6 && (!_stricmp(fd.cFileName + n - 6, "_n.png") || !_stricmp(fd.cFileName + n - 6, "_h.png")))) continue;
        kind = kind_of(src);
        if (kind != KIND_CREATURE || !wants_height(src)) continue;
        _snprintf(hds, sizeof hds, "%.*s_h.dds", (int)strlen(src) - 4, src); hds[sizeof hds - 1] = 0;
        if (newer(hds, src)) { g_pk_skip++; continue; }
        im.p = read_png(src, &im.w, &im.h);
        if (!im.p) { g_pk_bad++; continue; }
        if (kind == KIND_HUMAN) soften(&im, 0.45f);
        write_height(src, &im, kind);
        free(im.p);
        if (g_ht_done && (g_ht_done % 50) == 0) printf("  %u height maps\n", g_ht_done);
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
}

/* Starfields: path under mods\textures (without .png) and whether the picture repeats (a sky box face
   doesn't: stars near its edges are left so the faces still meet). Faces with dense star clusters or
   ground are left out: redrawing those looked worse. */
static const struct { const char *name; int wrap; } k_starfields[] = {
    { "Interface\\Menus\\SpriteTex\\bk1_stars", 1 },
    { "Interface\\Menus\\SpriteTex\\sp_stars", 1 },
    { "Interface\\Menus\\SpriteTex\\BK2_STARS", 1 },
    { "Interface\\EXP\\MENUS\\SPRITETEX\\BK2_STARS", 1 },
    { "worldtextures\\geoff\\stars", 1 },
    { "worldtextures\\geoff\\starssmall", 1 },
    { "worldtextures\\sky\\nebula3", 0 },
    { "worldtextures\\sky\\blue_fr", 0 }, { "worldtextures\\sky\\blue_lf", 0 },
    { "worldtextures\\sky\\blue_rt", 0 }, { "worldtextures\\sky\\blue_up", 0 },
    { "worldtextures\\sky\\sky2_up", 0 },
    { "worldtextures\\sky\\skynight_bk", 0 }, { "worldtextures\\sky\\skynight_lf", 0 },
    { "worldtextures\\sky\\skynight_rt", 0 }, { "worldtextures\\sky\\skynight_up", 0 },
};
static const char *g_pk_root;
static unsigned g_st_done;

/* -1: not a starfield; else whether it repeats. src is a PNG under g_pk_root. */
static int starfield_of(const char *src)
{
    size_t n = g_pk_root ? strlen(g_pk_root) : 0, i;
    const char *rel;
    if (!g_pk_root || _strnicmp(src, g_pk_root, n)) return -1;
    rel = src + n;
    while (*rel == '\\' || *rel == '/') rel++;
    for (i = 0; i < sizeof k_starfields / sizeof k_starfields[0]; i++) {
        size_t m = strlen(k_starfields[i].name);
        if (!_strnicmp(rel, k_starfields[i].name, m) && !_stricmp(rel + m, ".png")) return k_starfields[i].wrap;
    }
    return -1;
}

/* the starfield's .dds: its upscaled PNG with sharp stars, uncompressed */
static void write_starfield(const char *src, const char *dds, int wrap)
{
    Img im;
    int n;
    im.p = read_png(src, &im.w, &im.h);
    if (!im.p) { g_pk_bad++; return; }
    n = avp2m_sharpen_stars(im.p, im.w, im.h, 4, wrap, 20.0f / 255.0f, 1.0f);
    if (n >= 0 && write_dds(dds, im, 0)) { g_st_done++; printf("  sharp stars: %s (%d stars)\n", src, n); }
    else g_pk_bad++;
    free(im.p);
}

static void stars_tree(const char *root)
{
    size_t i;
    char src[MAX_PATH * 2], dds[MAX_PATH * 2];
    g_pk_root = root;
    for (i = 0; i < sizeof k_starfields / sizeof k_starfields[0]; i++) {
        _snprintf(src, sizeof src, "%s\\%s.png", root, k_starfields[i].name); src[sizeof src - 1] = 0;
        _snprintf(dds, sizeof dds, "%s\\%s.dds", root, k_starfields[i].name); dds[sizeof dds - 1] = 0;
        if (GetFileAttributesA(src) == INVALID_FILE_ATTRIBUTES) continue;
        write_starfield(src, dds, k_starfields[i].wrap);
    }
}

static void pack_tree(const char *dir)
{
    char pat[MAX_PATH * 2], src[MAX_PATH * 2], dds[MAX_PATH * 2], nds[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE hf;
    _snprintf(pat, sizeof pat, "%s\\*", dir); pat[sizeof pat - 1] = 0;
    hf = FindFirstFileA(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        size_t n = strlen(fd.cFileName);
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        _snprintf(src, sizeof src, "%s\\%s", dir, fd.cFileName); src[sizeof src - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { pack_tree(src); continue; }
        if (n < 5 || _stricmp(fd.cFileName + n - 4, ".png") || (n > 6 && (!_stricmp(fd.cFileName + n - 6, "_n.png") || !_stricmp(fd.cFileName + n - 6, "_h.png")))) continue;
        _snprintf(dds, sizeof dds, "%.*s.dds", (int)strlen(src) - 4, src); dds[sizeof dds - 1] = 0;
        _snprintf(nds, sizeof nds, "%.*s_n.dds", (int)strlen(src) - 4, src); nds[sizeof nds - 1] = 0;
        if (newer(dds, src)) { g_pk_skip++; continue; }
        {
            int sw = starfield_of(src);
            if (sw >= 0) { write_starfield(src, dds, sw); continue; }
        }
        {
            Img im;
            int kind = kind_of(src), alpha = 0;
            size_t i;
            im.p = read_png(src, &im.w, &im.h);
            if (!im.p) { g_pk_bad++; continue; }
            for (i = 0; i < (size_t)im.w * im.h && !alpha; i++) if (im.p[i * 4 + 3] < 250) alpha = 1;
            if (kind == KIND_HUMAN) { soften(&im, 0.3f); add_grain(&im, 3.0f); }
            if (kind != KIND_FLAT) {
                /* slopes: k for a 4x upscale; human skin only fine detail and gently */
                Img nm = normal_map(&im, kind == KIND_HUMAN ? 1.5f : kind == KIND_CREATURE ? 7.0f : 5.0f, kind == KIND_HUMAN);
                if (nm.p) { if (!write_dds(nds, nm, 5)) g_pk_bad++; free(nm.p); }
                write_height(src, &im, kind);
            }
            if (write_dds(dds, im, alpha ? 3 : 1)) g_pk_done++; else g_pk_bad++;
            free(im.p);
            if (g_pk_done && (g_pk_done % 100) == 0) printf("  %u packed\n", g_pk_done);
        }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
}

int main(int argc, char **argv)
{
    size_t i;
    unsigned done = 0, skipped = 0, bad = 0, pad;
    int k;
    if (argc >= 3 && !_stricmp(argv[1], "pack")) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic))) return 1;
        printf("Packing %s (BC-compressed textures and normal maps)...\n", argv[2]);
        g_pk_root = argv[2];
        pack_tree(argv[2]);
        printf("Done: %u packed, %u already packed, %u not readable\n", g_pk_done, g_pk_skip, g_pk_bad);
        return 0;
    }
    if (argc >= 3 && !_stricmp(argv[1], "stars")) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic))) return 1;
        printf("Sharpening the stars of the starfields in %s...\n", argv[2]);
        stars_tree(argv[2]);
        printf("Done: %u starfields, %u not readable\n", g_st_done, g_pk_bad);
        return 0;
    }
    if (argc >= 3 && !_stricmp(argv[1], "heights")) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic))) return 1;
        printf("Making height maps for the character skins in %s...\n", argv[2]);
        heights_tree(argv[2]);
        printf("Done: %u height maps, %u already made, %u not readable\n", g_ht_done, g_pk_skip, g_pk_bad);
        return 0;
    }
    if (argc < 5 || (_stricmp(argv[1], "extract") && _stricmp(argv[1], "crop"))) {
        printf("avp2m_textures extract <output folder> <pad> <AVP2 folder> [Primal Hunt folder]\n"
               "avp2m_textures crop <upscaled folder> <output folder> <scale> <pad> [originals folder]\n"
               "avp2m_textures pack <mods\\textures folder>\n"
               "avp2m_textures heights <mods\\textures folder>\n"
               "avp2m_textures stars <mods\\textures folder>\n");
        return 2;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic))) {
        fprintf(stderr, "Windows Imaging Component not available\n");
        return 1;
    }
    if (!_stricmp(argv[1], "crop")) {
        if (argc < 6) return 2;
        crop_tree(argv[2], argv[3], (unsigned)atoi(argv[4]), (unsigned)atoi(argv[5]), argc > 6 ? argv[6] : NULL);
        printf("Done: %u written (%u human skins with the original mixed back in), %u already there, %u not readable\n",
               g_crop_done, g_crop_regrain, g_crop_skip, g_crop_bad);
        return 0;
    }
    pad = (unsigned)atoi(argv[3]);
    printf("Reading the archives:\n");
    for (k = 0; k_avp2_rez[k]; k++) read_rez(argv[4], k_avp2_rez[k]);
    if (argc > 5) for (k = 0; k_ph_rez[k]; k++) read_rez(argv[5], k_ph_rez[k]);
    if (!g_n) { fprintf(stderr, "No textures found: is %s the AVP2 folder?\n", argv[4]); return 1; }
    printf("Writing %u textures to %s\n", (unsigned)g_n, argv[2]);
    for (i = 0; i < g_n; i++) {
        char out[MAX_PATH * 2];
        uint8_t *raw, *px, *pp;
        unsigned w, h;
        FILE *f;
        _snprintf(out, sizeof out, "%s\\%.*s.png", argv[2], (int)strlen(g_e[i].path) - 4, g_e[i].path); out[sizeof out - 1] = 0;
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) { skipped++; continue; }
        f = fopen(g_e[i].rez, "rb");
        if (!f) { bad++; continue; }
        raw = (uint8_t *)malloc(g_e[i].size);
        if (!raw || fseek(f, (long)g_e[i].pos, SEEK_SET) || fread(raw, 1, g_e[i].size, f) != g_e[i].size) {
            fclose(f); free(raw); bad++; continue;
        }
        fclose(f);
        px = decode(raw, g_e[i].size, &w, &h);
        free(raw);
        if (!px) { bad++; continue; }
        pp = pad ? wrap_pad(px, w, h, pad) : px;
        make_dirs(out);
        if (pp && write_png(out, pp, w + 2 * pad, h + 2 * pad)) done++; else bad++;
        if (pp != px) free(pp);
        free(px);
        if ((done % 250) == 0 && done) printf("  %u written\n", done);
    }
    printf("Done: %u written, %u already there, %u not readable\n", done, skipped, bad);
    return 0;
}
