/* texmods.h - replacement textures from mods\textures\ (see texmods.c).
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE. */
#ifndef AVP2M_TEXMODS_H
#define AVP2M_TEXMODS_H
#include <stdint.h>

#define TEXMOD_MAX_MIPS 14

typedef struct TexModImage {
    uint32_t w, h, mips;               /* size of level 0, number of levels */
    uint32_t dxgi;                     /* DXGI_FORMAT: 87 BGRA (from a PNG or an uncompressed .dds), 71 BC1, 77 BC3, 80 BC4, 83 BC5 (from a .dds) */
    uint8_t *pix[TEXMOD_MAX_MIPS];     /* level i, (w>>i) x (h>>i) at least 1 */
    uint32_t pitch[TEXMOD_MAX_MIPS];   /* bytes per row (of 4x4 blocks for BC) */
    uint8_t *blob;                     /* a .dds file's data, which pix[] point into */
} TexModImage;

int avp2m_texmods_present(void);                          /* is there a mods\textures folder? */
const char *avp2m_texmods_root(void);
int avp2m_texmod_load(const char *name, TexModImage *out); /* name: the texture's path in the archives */
void avp2m_texmod_free(TexModImage *img);
/* a normal map from the picture's brightness; k scales the slopes */
int avp2m_texmod_normalmap(const TexModImage *src, TexModImage *out, float k);

/* a 24-bit PNG from BGRA pixels (alpha dropped); path absolute */
int avp2m_texmod_save_png(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h);

#endif
