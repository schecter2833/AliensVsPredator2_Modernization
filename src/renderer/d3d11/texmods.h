/* texmods.h - replacement textures from mods\textures\ (see texmods.c).
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE. */
#ifndef AVP2M_TEXMODS_H
#define AVP2M_TEXMODS_H
#include <stdint.h>

#define TEXMOD_MAX_MIPS 14

typedef struct TexModImage {
    uint32_t w, h, mips;               /* size of level 0, number of levels */
    uint8_t *pix[TEXMOD_MAX_MIPS];     /* BGRA, tightly packed, level i is (w>>i) x (h>>i) (at least 1) */
} TexModImage;

int avp2m_texmods_present(void);                          /* is there a mods\textures folder? */
const char *avp2m_texmods_root(void);
int avp2m_texmod_load(const char *name, TexModImage *out); /* name: the texture's path in the archives */
void avp2m_texmod_free(TexModImage *img);
/* a normal map from the picture's brightness; k scales the slopes */
int avp2m_texmod_normalmap(const TexModImage *src, TexModImage *out, float k);

#endif
