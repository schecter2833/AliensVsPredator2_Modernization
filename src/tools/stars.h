#ifndef AVP2M_STARS_H
#define AVP2M_STARS_H

#include <stdint.h>

/* Rebuild an upscaled starfield in place (BGRA, alpha untouched) with sharp stars.
 * s: the upscale factor (texels per original texel, 4); wrap: the picture repeats (0 for a sky box face:
 * stars near its edges are left alone so the faces still meet); thr: the least star light (0-1, 20/255);
 * core: point size (1). Returns the number of stars redrawn, -1 when out of memory or too small. */
int avp2m_sharpen_stars(uint8_t *bgra, unsigned w, unsigned h, int s, int wrap, float thr, float core);

#endif
