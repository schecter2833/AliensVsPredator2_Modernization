/*
 * AMD FidelityFX Super Resolution 1 for the final picture (third_party/fidelityfx-fsr, MIT).
 *
 * The renderer draws the game at the engine's resolution into its game target and scales that to the window
 * at present. Run the engine below the window size (for example 2560x1080 in a 3440x1440 window) and that
 * scale is an upscale: FSR's EASU does it in place of the bilinear filter, then RCAS sharpens the result.
 * When no scaling is needed, RCAS alone sharpens the picture.
 *
 *   avp2m_fsr      1: EASU for upscales (the picture is larger than the game target), 0: bilinear (stock)
 *   avp2m_sharpen  RCAS strength in percent, 0 (off) .. 100 (FSR's maximum); 0 by default
 *
 * Both run in the gamma-encoded colours of the game target, as FSR 1 expects. Nothing changes in the engine:
 * only the last copy to the window.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "fsr.h"
#include "fsr_source.h"

typedef HRESULT (WINAPI *PFN_Compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR,
                                      LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

/* Our part of the shader: the callbacks FSR asks for, a full-screen triangle and the two passes. The pass
   draws into a viewport at the destination rectangle; c.dst gives its origin so pixel positions are relative. */
static const char k_fsr_main[] =
    "cbuffer C : register(b0) { uint4 con0, con1, con2, con3; float4 dst; int4 lim; };\n"
    "Texture2D<float4> src : register(t0); SamplerState lin : register(s0);\n"
    "#ifdef FSR_EASU_F\n"
    "AF4 FsrEasuRF(AF2 p) { return src.GatherRed(lin, p); }\n"
    "AF4 FsrEasuGF(AF2 p) { return src.GatherGreen(lin, p); }\n"
    "AF4 FsrEasuBF(AF2 p) { return src.GatherBlue(lin, p); }\n"
    "#endif\n"
    "#ifdef FSR_RCAS_F\n"
    "AF4 FsrRcasLoadF(ASU2 p) { return src.Load(int3(clamp(p + lim.zw, lim.zw, lim.xy), 0)); }\n"
    "void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) { }\n"
    "#endif\n"
    "AU2 pixel(float4 pos) { return AU2(max(pos.xy - dst.xy, 0)); }\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position { float2 q = float2((id << 1) & 2, id & 2);\n"
    "    return float4(q * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "#ifdef FSR_EASU_F\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target { AF3 c; FsrEasuF(c, pixel(pos), con0, con1, con2, con3); return float4(c, 1); }\n"
    "#endif\n"
    "#ifdef FSR_RCAS_F\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target { AF1 r, g, b; FsrRcasF(r, g, b, pixel(pos), con0); return float4(r, g, b, 1); }\n"
    "#endif\n";

typedef struct { uint32_t con[4][4]; float dst[4]; int32_t lim[4]; } FsrConst;

static ID3D11VertexShader *g_fvs;
static ID3D11PixelShader *g_easu, *g_rcas;
static ID3D11Buffer *g_fcb;
static ID3D11Texture2D *g_mid;
static ID3D11RenderTargetView *g_mid_rtv;
static ID3D11ShaderResourceView *g_mid_srv;
static UINT g_mid_w, g_mid_h;
static int g_failed;
static void (*g_log)(const char *);

static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static ID3DBlob *compile(PFN_Compile fn, const char *pass, const char *entry, const char *target)
{
    static const char pre[] = "#define A_GPU 1\n#define A_HLSL 1\n";
    size_t n = sizeof pre - 1 + sizeof k_ffx_a - 1 + sizeof k_ffx_fsr1 - 1 + sizeof k_fsr_main - 1;
    char *s = (char *)malloc(n + 1), *p = s;
    D3D_SHADER_MACRO m[2] = { { pass, "1" }, { NULL, NULL } };
    ID3DBlob *b = NULL, *err = NULL;
    if (!s) return NULL;
    memcpy(p, pre, sizeof pre - 1); p += sizeof pre - 1;
    memcpy(p, k_ffx_a, sizeof k_ffx_a - 1); p += sizeof k_ffx_a - 1;
    memcpy(p, k_ffx_fsr1, sizeof k_ffx_fsr1 - 1); p += sizeof k_ffx_fsr1 - 1;
    memcpy(p, k_fsr_main, sizeof k_fsr_main - 1); p += sizeof k_fsr_main - 1;
    *p = 0;
    if (FAILED(fn(s, n, "avp2m_fsr", m, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) {
        if (g_log) {
            char msg[600];
            wsprintfA(msg, "FSR %s shader compile failed: %.500s", pass, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
            g_log(msg);
        }
        b = NULL;
    }
    if (err) ID3D10Blob_Release(err);
    free(s);
    return b;
}

static int init(ID3D11Device *dev)
{
    HMODULE m;
    PFN_Compile fn;
    ID3DBlob *b;
    D3D11_BUFFER_DESC bd;
    if (g_fvs && g_easu && g_rcas && g_fcb) return 1;
    if (g_failed) return 0;
    g_failed = 1;   /* until it all works */
    m = LoadLibraryA("d3dcompiler_47.dll");
    fn = m ? (PFN_Compile)(void *)GetProcAddress(m, "D3DCompile") : NULL;
    if (!fn) return 0;
    if (!(b = compile(fn, "FSR_EASU_F", "vs", "vs_5_0"))) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_fvs);
    ID3D10Blob_Release(b);
    if (!(b = compile(fn, "FSR_EASU_F", "ps", "ps_5_0"))) return 0;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_easu);
    ID3D10Blob_Release(b);
    if (!(b = compile(fn, "FSR_RCAS_F", "ps", "ps_5_0"))) return 0;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_rcas);
    ID3D10Blob_Release(b);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = (sizeof(FsrConst) + 15) & ~15u;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &g_fcb);
    if (!g_fvs || !g_easu || !g_rcas || !g_fcb) return 0;
    g_failed = 0;
    if (g_log) g_log("FSR 1 ready (EASU upscale, RCAS sharpen)");
    return 1;
}

static int mid_target(ID3D11Device *dev, UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC td;
    if (g_mid && g_mid_w == w && g_mid_h == h) return 1;
    if (g_mid_srv) { ID3D11ShaderResourceView_Release(g_mid_srv); g_mid_srv = NULL; }
    if (g_mid_rtv) { ID3D11RenderTargetView_Release(g_mid_rtv); g_mid_rtv = NULL; }
    if (g_mid) { ID3D11Texture2D_Release(g_mid); g_mid = NULL; }
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &g_mid))) return 0;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_mid, NULL, &g_mid_rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_mid, NULL, &g_mid_srv);
    g_mid_w = w; g_mid_h = h;
    return g_mid_rtv && g_mid_srv;
}

static void pass(ID3D11DeviceContext *ctx, ID3D11PixelShader *ps, ID3D11ShaderResourceView *srv,
                 ID3D11SamplerState *samp, ID3D11RenderTargetView *rtv, float x, float y, float w, float h,
                 const FsrConst *c)
{
    D3D11_MAPPED_SUBRESOURCE ms;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *none = NULL;
    vp.TopLeftX = x; vp.TopLeftY = y; vp.Width = w; vp.Height = h; vp.MinDepth = 0; vp.MaxDepth = 1;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_fcb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, c, sizeof *c);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_fcb, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, g_fvs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g_fcb);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &samp);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
}

int avp2m_fsr_present(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *src,
                      unsigned src_w, unsigned src_h, ID3D11SamplerState *linear,
                      ID3D11RenderTargetView *dst, float x0, float y0, float dw, float dh,
                      int upscale, int sharpen_pct, void (*log)(const char *))
{
    FsrConst c;
    UINT ow = (UINT)(dw + 0.5f), oh = (UINT)(dh + 0.5f);
    int easu = upscale && (ow > src_w || oh > src_h);
    float stops;
    g_log = log;
    if (sharpen_pct > 100) sharpen_pct = 100;
    if ((!easu && sharpen_pct <= 0) || !ow || !oh || !src_w || !src_h) return 0;
    /* RCAS alone works pixel for pixel: it needs the picture at its own size */
    if (!easu && (ow != src_w || oh != src_h)) return 0;
    if (!init(dev)) return 0;
    x0 = floorf(x0 + 0.5f); y0 = floorf(y0 + 0.5f);
    stops = sharpen_pct > 0 ? 2.0f * (1.0f - (float)sharpen_pct / 100.0f) : 0.0f;   /* 100% = 0 stops = FSR's maximum */
    if (easu) {
        float ix = (float)src_w, iy = (float)src_h, ox = (float)ow, oy = (float)oh;
        ID3D11RenderTargetView *target = dst;
        float tx = x0, ty = y0;
        if (sharpen_pct > 0) {   /* EASU into the middle target, then RCAS to the window */
            if (!mid_target(dev, ow, oh)) return 0;
            target = g_mid_rtv; tx = ty = 0;
        }
        memset(&c, 0, sizeof c);
        c.con[0][0] = fbits(ix / ox); c.con[0][1] = fbits(iy / oy);
        c.con[0][2] = fbits(0.5f * ix / ox - 0.5f); c.con[0][3] = fbits(0.5f * iy / oy - 0.5f);
        c.con[1][0] = fbits(1.0f / ix); c.con[1][1] = fbits(1.0f / iy);
        c.con[1][2] = fbits(1.0f / ix); c.con[1][3] = fbits(-1.0f / iy);
        c.con[2][0] = fbits(-1.0f / ix); c.con[2][1] = fbits(2.0f / iy);
        c.con[2][2] = fbits(1.0f / ix); c.con[2][3] = fbits(2.0f / iy);
        c.con[3][0] = fbits(0.0f); c.con[3][1] = fbits(4.0f / iy);
        c.dst[0] = tx; c.dst[1] = ty;
        pass(ctx, g_easu, src, linear, target, tx, ty, (float)ow, (float)oh, &c);
        if (sharpen_pct <= 0) return 1;
        src = g_mid_srv;
    }
    memset(&c, 0, sizeof c);
    c.con[0][0] = fbits(exp2f(-stops));
    c.dst[0] = x0; c.dst[1] = y0;
    c.lim[0] = (int32_t)ow - 1; c.lim[1] = (int32_t)oh - 1;   /* the source is ow x oh at its origin */
    pass(ctx, g_rcas, src, linear, dst, x0, y0, (float)ow, (float)oh, &c);
    return 1;
}

void avp2m_fsr_release(void)
{
    if (g_mid_srv) { ID3D11ShaderResourceView_Release(g_mid_srv); g_mid_srv = NULL; }
    if (g_mid_rtv) { ID3D11RenderTargetView_Release(g_mid_rtv); g_mid_rtv = NULL; }
    if (g_mid) { ID3D11Texture2D_Release(g_mid); g_mid = NULL; }
    if (g_fcb) { ID3D11Buffer_Release(g_fcb); g_fcb = NULL; }
    if (g_easu) { ID3D11PixelShader_Release(g_easu); g_easu = NULL; }
    if (g_rcas) { ID3D11PixelShader_Release(g_rcas); g_rcas = NULL; }
    if (g_fvs) { ID3D11VertexShader_Release(g_fvs); g_fvs = NULL; }
    g_mid_w = g_mid_h = 0;
    g_failed = 0;
}
