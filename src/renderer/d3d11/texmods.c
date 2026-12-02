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
    uint32_t lv;
    int ok = 0;

    memset(out, 0, sizeof *out);
    if (!name || !*name || !ready()) return 0;
    n = strlen(g_root);
    dot = strrchr(name, '.');
    if (!dot || strchr(dot, '\\') || strchr(dot, '/')) dot = name + strlen(name);
    if (n + (size_t)(dot - name) + 5 >= sizeof path) return 0;
    memcpy(path, g_root, n);
    memcpy(path + n, name, (size_t)(dot - name));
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
    /* the rest of the mip chain, box filtered */
    for (lv = 1; lv < TEXMOD_MAX_MIPS; lv++) {
        uint32_t pw = w >> (lv - 1), ph = h >> (lv - 1), cw, ch, x, y;
        const uint8_t *s;
        uint8_t *d;
        if (!pw) pw = 1;
        if (!ph) ph = 1;
        if (pw == 1 && ph == 1) break;
        cw = pw > 1 ? pw / 2 : 1;
        ch = ph > 1 ? ph / 2 : 1;
        s = out->pix[lv - 1];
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
        out->pix[lv] = d;
        out->mips = lv + 1;
    }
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
    for (i = 0; i < TEXMOD_MAX_MIPS; i++) free(img->pix[i]);
    memset(img, 0, sizeof *img);
}
