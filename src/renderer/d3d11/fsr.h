#ifndef AVP2M_FSR_H
#define AVP2M_FSR_H
/* AMD FSR 1 for the final copy of the game picture to the window (fsr.c). Draws src (src_w x src_h) into
   dst at the rectangle x0,y0,dw,dh: EASU when upscale is set and the rectangle is larger, then RCAS when
   sharpen_pct > 0. Returns 0 when it drew nothing (the caller draws the picture as usual). */
int avp2m_fsr_present(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *src,
                      unsigned src_w, unsigned src_h, ID3D11SamplerState *linear,
                      ID3D11RenderTargetView *dst, float x0, float y0, float dw, float dh,
                      int upscale, int sharpen_pct, void (*log)(const char *));
void avp2m_fsr_release(void);
#endif
