/*
 * texmods.c - replacement textures: mods\textures\<texture path>.png in place of the game's own.
 *
 * The game names each texture by its path in the .rez archives (WorldTextures\Walls\mtl4_base.dtx); a PNG at
 * mods\textures\WorldTextures\Walls\mtl4_base.png next to lithtech.exe is used instead, at any size (an
 * upscaled pack is usually 4x). The game's own texture still decides everything else: its size for
 * texture coordinates and sprite sizes, its alpha settings, its flags. Only the picture changes, so
 * nothing on disk is touched and multiplayer is not affected.
 *
 * PNGs are read with the Windows Imaging Component (part of Windows), turned into 32-bit BGRA, and given a
 * full mip chain on the CPU.
 *
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE.
 */
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "texmods.h"

static const GUID k_clsid_wic = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID k_iid_wicfactory = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
static const GUID k_fmt_bgra = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f } };

static IWICImagingFactory *g_wic;
static int g_state;              /* 0 not looked yet, 1 folder there, -1 no folder or no WIC */
static char g_root[MAX_PATH];

static int ready(void)
{
    DWORD at;
    char *p;
    if (g_state) return g_state > 0;
    g_state = -1;
    if (!GetModuleFileNameA(NULL, g_root, sizeof g_root - 32)) return 0;
    p = strrchr(g_root, '\\');
    if (!p) return 0;
    strcpy(p + 1, "mods\\textures\\");
    at = GetFileAttributesA(g_root);
    if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);   /* already initialised (either way) is fine */
    if (FAILED(CoCreateInstance(&k_clsid_wic, NULL, CLSCTX_INPROC_SERVER, &k_iid_wicfactory, (void **)&g_wic)) || !g_wic)
        return 0;
    g_state = 1;
    return 1;
}

int avp2m_texmods_present(void)
{
    return ready();
}

const char *avp2m_texmods_root(void)
{
    return g_state > 0 ? g_root : NULL;
}

/* Levels 1.. of the chain from level 0, box filtered. */
static void build_mips(TexModImage *img)
{
    uint32_t lv;
    img->mips = 1;
    img->dxgi = 87;
    img->pitch[0] = img->w * 4;
    for (lv = 1; lv < TEXMOD_MAX_MIPS; lv++) {
        uint32_t pw = img->w >> (lv - 1), ph = img->h >> (lv - 1), cw, ch, x, y;
        const uint8_t *s;
        uint8_t *d;
        if (!pw) pw = 1;
        if (!ph) ph = 1;
        if (pw == 1 && ph == 1) break;
        cw = pw > 1 ? pw / 2 : 1;
        ch = ph > 1 ? ph / 2 : 1;
        s = img->pix[lv - 1];
        d = (uint8_t *)malloc((size_t)cw * ch * 4);
        if (!d) break;
        for (y = 0; y < ch; y++) for (x = 0; x < cw; x++) {
            uint32_t x0 = x * 2 < pw ? x * 2 : pw - 1, x1 = x * 2 + 1 < pw ? x * 2 + 1 : pw - 1;
            uint32_t y0 = y * 2 < ph ? y * 2 : ph - 1, y1 = y * 2 + 1 < ph ? y * 2 + 1 : ph - 1;
            int c;
            for (c = 0; c < 4; c++)
                d[(y * cw + x) * 4 + c] = (uint8_t)((s[(y0 * pw + x0) * 4 + c] + s[(y0 * pw + x1) * 4 + c] +
                                                     s[(y1 * pw + x0) * 4 + c] + s[(y1 * pw + x1) * 4 + c] + 2) / 4);
        }
        img->pix[lv] = d;
        img->pitch[lv] = cw * 4;
        img->mips = lv + 1;
    }
}

/* A tangent-space normal map from the picture's brightness (a height field): lightly blurred, Sobel
   slopes, wrapped at the edges (textures repeat). x right, y down the image (the texture's v), z out;
   stored as R = x, G = y, B = z. k scales the slopes. */
int avp2m_texmod_normalmap(const TexModImage *src, TexModImage *out, float k)
{
    uint32_t w = src->w, h = src->h, x, y;
    float *hgt, *blur;
    const uint8_t *p = src->pix[0];
    memset(out, 0, sizeof *out);
    if (!p || w < 2 || h < 2 || src->dxgi != 87 || src->blob) return 0;   /* only from a PNG; packed textures bring their own */
    hgt = (float *)malloc((size_t)w * h * sizeof(float));
    blur = (float *)malloc((size_t)w * h * sizeof(float));
    out->pix[0] = (uint8_t *)malloc((size_t)w * h * 4);
    if (!hgt || !blur || !out->pix[0]) { free(hgt); free(blur); free(out->pix[0]); out->pix[0] = NULL; return 0; }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        const uint8_t *q = p + ((size_t)y * w + x) * 4;
        hgt[y * w + x] = (q[2] * 0.299f + q[1] * 0.587f + q[0] * 0.114f) / 255.0f;
    }
#define H(a, xx, yy) a[((yy + h) % h) * w + ((xx + w) % w)]
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        int xi = (int)x, yi = (int)y;
        blur[y * w + x] = (H(hgt, xi - 1, yi) + H(hgt, xi + 1, yi) + H(hgt, xi, yi - 1) + H(hgt, xi, yi + 1) + 4 * hgt[y * w + x]) / 8;
    }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        int xi = (int)x, yi = (int)y;
        float dx = (H(blur, xi + 1, yi - 1) + 2 * H(blur, xi + 1, yi) + H(blur, xi + 1, yi + 1))
                 - (H(blur, xi - 1, yi - 1) + 2 * H(blur, xi - 1, yi) + H(blur, xi - 1, yi + 1));
        float dy = (H(blur, xi - 1, yi + 1) + 2 * H(blur, xi, yi + 1) + H(blur, xi + 1, yi + 1))
                 - (H(blur, xi - 1, yi - 1) + 2 * H(blur, xi, yi - 1) + H(blur, xi + 1, yi - 1));
        float nx = -dx * k, ny = -dy * k, nz = 1, l = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
        uint8_t *o = out->pix[0] + ((size_t)y * w + x) * 4;
        o[2] = (uint8_t)(nx * l * 127.5f + 127.5f);
        o[1] = (uint8_t)(ny * l * 127.5f + 127.5f);
        o[0] = (uint8_t)(nz * l * 127.5f + 127.5f);
        o[3] = 255;
    }
#undef H
    free(hgt);
    free(blur);
    out->w = w;
    out->h = h;
    build_mips(out);
    return 1;
}

/* A .dds written by avp2m_textures pack (or any tool): BC1 (DXT1), BC3 (DXT5), BC4 (ATI1/BC4U), BC5 (ATI2/BC5U) with mips,
   or uncompressed 32-bit BGRA (the starfields: block compression smears their stars). */
static int load_dds(const char *path, TexModImage *out)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    DWORD size, got = 0;
    const uint32_t *h;
    uint32_t w, ht, mips, fourcc, bs, lv, off = 128;
    if (f == INVALID_HANDLE_VALUE) return 0;
    size = GetFileSize(f, NULL);
    if (size < 128 || size > 256u * 1024 * 1024 || !(out->blob = (uint8_t *)malloc(size)) ||
        !ReadFile(f, out->blob, size, &got, NULL) || got != size) {
        CloseHandle(f);
        free(out->blob);
        out->blob = NULL;
        return 0;
    }
    CloseHandle(f);
    h = (const uint32_t *)out->blob;
    w = h[4]; ht = h[3]; mips = h[7] ? h[7] : 1; fourcc = h[21];
    if (h[0] != 0x20534444 || !w || !ht || w > 16384 || ht > 16384 || (w & 3) || (ht & 3)) goto bad;
    if (!(h[20] & 0x4) && (h[20] & 0x40) && h[22] == 32 && h[23] == 0x00FF0000 && h[24] == 0x0000FF00 && h[25] == 0x000000FF) {
        out->dxgi = 87; bs = 0;   /* B8G8R8A8_UNORM */
    } else switch (fourcc) {
    case 0x31545844: out->dxgi = 71; bs = 8; break;      /* DXT1 -> BC1_UNORM */
    case 0x35545844: out->dxgi = 77; bs = 16; break;     /* DXT5 -> BC3_UNORM */
    case 0x32495441: case 0x55354342: out->dxgi = 83; bs = 16; break;   /* ATI2 / BC5U -> BC5_UNORM */
    case 0x31495441: case 0x55344342: out->dxgi = 80; bs = 8; break;    /* ATI1 / BC4U -> BC4_UNORM (height maps) */
    default: goto bad;
    }
    if (mips > TEXMOD_MAX_MIPS) mips = TEXMOD_MAX_MIPS;
    for (lv = 0; lv < mips; lv++) {
        uint32_t mw = w >> lv ? w >> lv : 1, mh = ht >> lv ? ht >> lv : 1;
        uint32_t pitch = bs ? ((mw + 3) / 4) * bs : mw * 4, n = bs ? pitch * ((mh + 3) / 4) : pitch * mh;
        if (off + n > size) break;
        out->pix[lv] = out->blob + off;
        out->pitch[lv] = pitch;
        off += n;
    }
    if (!lv) goto bad;
    out->w = w; out->h = ht; out->mips = lv;
    return 1;
bad:
    free(out->blob);
    memset(out, 0, sizeof *out);
    return 0;
}

int avp2m_texmod_load(const char *name, TexModImage *out)
{
    char path[MAX_PATH * 2];
    WCHAR wpath[MAX_PATH * 2];
    const char *dot;
    size_t n;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT w = 0, h = 0;
    int ok = 0;

    memset(out, 0, sizeof *out);
    if (!name || !*name || !ready()) return 0;
    n = strlen(g_root);
    dot = strrchr(name, '.');
    if (!dot || strchr(dot, '\\') || strchr(dot, '/')) dot = name + strlen(name);
    if (n + (size_t)(dot - name) + 5 >= sizeof path) return 0;
    memcpy(path, g_root, n);
    memcpy(path + n, name, (size_t)(dot - name));
    strcpy(path + n + (dot - name), ".dds");
    if (load_dds(path, out)) return 1;
    strcpy(path + n + (dot - name), ".png");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return 0;
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH * 2)) return 0;

    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(g_wic, wpath, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) goto done;
    if (FAILED(IWICBitmapDecoder_GetFrame(dec, 0, &frame))) goto done;
    if (FAILED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) || w < 1 || h < 1 || w > 8192 || h > 8192) goto done;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(g_wic, &conv))) goto done;
    if (FAILED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &k_fmt_bgra, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto done;
    out->pix[0] = (uint8_t *)malloc((size_t)w * h * 4);
    if (!out->pix[0]) goto done;
    if (FAILED(IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * h * 4, out->pix[0]))) goto done;
    out->w = w;
    out->h = h;
    out->mips = 1;
    build_mips(out);
    ok = 1;
done:
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (!ok) avp2m_texmod_free(out);
    return ok;
}

void avp2m_texmod_free(TexModImage *img)
{
    uint32_t i;
    if (img->blob) free(img->blob);
    else for (i = 0; i < TEXMOD_MAX_MIPS; i++) free(img->pix[i]);
    memset(img, 0, sizeof *img);
}

/* Write a 24-bit PNG (from BGRA pixels, alpha dropped) with WIC; path absolute. For dumping the game's
   2D surfaces (menus) so they can be upscaled. */
int avp2m_texmod_save_png(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h)
{
    static const GUID fmt_png = { 0x1b7cfaf4, 0x713f, 0x473c, { 0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf } };
    static const GUID fmt_bgr24 = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c } };
    WCHAR wpath[MAX_PATH * 2];
    IWICStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    WICPixelFormatGUID pf;
    uint8_t *rgb = NULL;
    uint32_t i, n = w * h;
    int ok = 0;
    if (!ready() || !path || !bgra || !w || !h) return 0;
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH * 2)) return 0;
    rgb = (uint8_t *)malloc((size_t)n * 3);
    if (!rgb) return 0;
    for (i = 0; i < n; i++) { rgb[i * 3] = bgra[i * 4]; rgb[i * 3 + 1] = bgra[i * 4 + 1]; rgb[i * 3 + 2] = bgra[i * 4 + 2]; }
    if (FAILED(IWICImagingFactory_CreateStream(g_wic, &st))) goto done;
    if (FAILED(IWICStream_InitializeFromFilename(st, wpath, GENERIC_WRITE))) goto done;
    if (FAILED(IWICImagingFactory_CreateEncoder(g_wic, &fmt_png, NULL, &enc))) goto done;
    if (FAILED(IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache))) goto done;
    if (FAILED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, NULL))) goto done;
    if (FAILED(IWICBitmapFrameEncode_Initialize(fr, NULL))) goto done;
    if (FAILED(IWICBitmapFrameEncode_SetSize(fr, w, h))) goto done;
    pf = fmt_bgr24;
    if (FAILED(IWICBitmapFrameEncode_SetPixelFormat(fr, &pf)) || memcmp(&pf, &fmt_bgr24, sizeof pf)) goto done;
    if (FAILED(IWICBitmapFrameEncode_WritePixels(fr, h, w * 3, n * 3, rgb))) goto done;
    if (FAILED(IWICBitmapFrameEncode_Commit(fr))) goto done;
    if (FAILED(IWICBitmapEncoder_Commit(enc))) goto done;
    ok = 1;
done:
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IWICStream_Release(st);
    free(rgb);
    return ok;
}
