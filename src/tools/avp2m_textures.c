/*
 * avp2m_textures.exe - writes the game's textures as PNG files, from the player's own install.
 *
 *   avp2m_textures.exe extract <output folder> <pad> <AVP2 folder> [Primal Hunt folder]
 *   avp2m_textures.exe crop <upscaled folder> <output folder> <scale> <pad>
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
#include <stdint.h>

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

static unsigned g_crop_done, g_crop_skip, g_crop_bad;

static void crop_tree(const char *in, const char *out, unsigned scale, unsigned pad)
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
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { crop_tree(src, dst, scale, pad); continue; }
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
            make_dirs(dst);
            if (write_png(dst, o, w - 2 * cut, hh - 2 * cut)) g_crop_done++; else g_crop_bad++;
            free(o); free(px);
            if (g_crop_done && (g_crop_done % 250) == 0) printf("  %u written\n", g_crop_done);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

int main(int argc, char **argv)
{
    size_t i;
    unsigned done = 0, skipped = 0, bad = 0, pad;
    int k;
    if (argc < 5 || (_stricmp(argv[1], "extract") && _stricmp(argv[1], "crop"))) {
        printf("avp2m_textures extract <output folder> <pad> <AVP2 folder> [Primal Hunt folder]\n"
               "avp2m_textures crop <upscaled folder> <output folder> <scale> <pad>\n");
        return 2;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic))) {
        fprintf(stderr, "Windows Imaging Component not available\n");
        return 1;
    }
    if (!_stricmp(argv[1], "crop")) {
        if (argc < 6) return 2;
        crop_tree(argv[2], argv[3], (unsigned)atoi(argv[4]), (unsigned)atoi(argv[5]));
        printf("Done: %u written, %u already there, %u not readable\n", g_crop_done, g_crop_skip, g_crop_bad);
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
