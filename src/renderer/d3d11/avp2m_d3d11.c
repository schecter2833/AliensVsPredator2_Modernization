/*
 * avp2m_d3d11.ren - Direct3D 11 renderer for AVP2 1.0.9.6 / Primal Hunt.
 *
 * Milestone 1: owns the window and presentation, draws all 2D (menus, HUD,
 * text) natively, offers modern display modes, presents aspect-correct with
 * vsync. The 3D world (RenderScene) is not implemented yet and draws nothing.
 * Video playback hooks return NULL, which makes the engine skip videos.
 *
 * Interface: see src/renderer/render_struct.h and docs/renderer-interface.md.
 *
 * Original code. SPDX-License-Identifier: GPL-3.0-or-later
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "../../compat/game_fixes.h"
#include "../../compat/timing_fixes.h"
#include "../../compat/cursor_hooks.h"
#include "../../compat/screenpos_hook.h"
#include "../../compat/movement_fix.h"
#include "../../compat/mouse_fix.h"
#include "../../compat/dinput_block.h"
#include "../../compat/game_pause.h"
#include "../../compat/host_safety.h"
#include "../../compat/ph_fixes.h"
#include "../../compat/browser_safety.h"
#include "../../compat/unified_menu.h"
#include "fsr.h"
#include "texmods.h"
#include <stddef.h>
#include <string.h>
#include <math.h>

#include "../render_struct.h"

#define RENDERER_VERSION "0.5.0-test2"
#define MAX_QUADS_PER_BATCH 4096

/* ------------------------------------------------------------------ */
/* Logging                                                              */
/* ------------------------------------------------------------------ */
static HMODULE g_self;
static HANDLE  g_log = INVALID_HANDLE_VALUE;
static DWORD   g_t0;

static void rlog(const char *fmt, ...)
{
    char buf[1024], line[1100];
    va_list ap;
    DWORD w;
    if (g_log == INVALID_HANDLE_VALUE) {
        char path[MAX_PATH];
        DWORD n = GetModuleFileNameA(g_self, path, MAX_PATH - 32);
        while (n > 0 && path[n - 1] != '\\' && path[n - 1] != '/') n--;
        path[n] = 0;
        lstrcatA(path, "avp2m_d3d11.log");
        g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_log == INVALID_HANDLE_VALUE) return;
    }
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);
    wsprintfA(line, "[%7lu ms] %s\r\n", GetTickCount() - g_t0, buf);
    WriteFile(g_log, line, (DWORD)lstrlenA(line), &w, NULL);
}

/* ------------------------------------------------------------------ */
/* State                                                                */
/* ------------------------------------------------------------------ */
typedef struct Surface {
    uint32_t w, h, pitch;
    uint8_t *pixels;              /* X8R8G8B8, engine writes here when locked */
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    uint32_t tex_key;             /* key the texture was built with           */
    int dirty;
    uint32_t opt_key;             /* key from OptimizeSurface                 */
    uint32_t tex_w, tex_h;        /* size of tex (an upscaled replacement can be larger than w x h) */
    uint64_t hash;                /* of the pixels last uploaded (surface replacements) */
    int changes;                  /* uploads with new contents; past a few the surface is live, not art */
    struct Surface *next, *prev;
} Surface;

typedef struct Vertex { float x, y, u, v; uint32_t rgba; } Vertex;

static RenderStruct *g_rs;
static HWND  g_hwnd;
static int   g_windowed;
static uint32_t g_w = 640, g_h = 480;          /* game render resolution */
/* Widescreen (cvar avp2m_widescreen, default 1): the game only offers 4:3 modes, so the game target is
 * made as wide as the window's aspect (g_tw x g_h). Full-screen 3D scenes fill all of it with a wider
 * horizontal FOV (Hor+); everything 2D stays 4:3 in the middle, g_xoff pixels from the left. */
static uint32_t g_tw = 640, g_xoff = 0;
static int g_widescreen = 1;
static int g_wm_vis = 1;
static int g_wm_strict = 1;   /* hide every world model the engine did not report visible */
static int g_sky_portal = 1;     /* cvar avp2m_skyportal (level load): sky portals write depth so nothing behind them shows */
static int g_world_trans = 1;   /* cvar avp2m_worldtrans (read at level load): blend SURF_TRANSPARENT surfaces */
static int g_light_anims = 1;   /* cvar avp2m_wmvis: 0 draws every world model BSP (old behaviour) */
static uint32_t g_last_clear;   /* last screen clear colour (RGB), diagnostics */
/* HUD to the screen edges (cvar avp2m_hudedges, default 1). In a widescreen frame with a full-screen
 * scene, 2D blits after the scene are collected, grouped into elements (runs of glyphs from one surface
 * on one line), and each element moves to the left or right screen edge when it sits in that part of the
 * 4:3 screen. Full-screen overlays are stretched to the whole width. */
typedef struct HudQuad { ID3D11ShaderResourceView *srv; int blend; float x0, y0, x1, y1, u0, v0, u1, v1; uint32_t rgba; } HudQuad;
#define MAX_HUD_QUADS 8192
static HudQuad g_hud[MAX_HUD_QUADS];
static int g_nhud, g_hud_frame, g_hud_edges = 1;
/* target-marker points (game screen pixels) from cshell's GetScreenPos, this frame and the one before */
static int32_t g_marks[64][2];
static int g_nmarks;
static float g_disp_x0, g_disp_y0, g_disp_s;   /* game pixel (0,0) and scale in the window, from the last Present */

static ID3D11Device        *g_dev;
/* avp2m_prof (frame timing, see prof_frame_end) */
enum { PF_SCENE, PF_MODELS, PF_SPRITES, PF_PRESENT, PF_SWAP, PF_FRAME, PF_WELD, PF_WNRM, PF_HOOK, PF_LIGHTS, PF_GRID, PF_DRAWS, PF_VERTS, PF_TWIN, PF_TRIS, PF_TEX, PF_N };
enum { PG_START, PG_MODELS0, PG_MODELS1, PG_SCENE_END, PG_POST0, PG_END, PG_N };
static uint32_t g_pf_models, g_pf_mverts, g_pf_pn, g_pf_maxgroup, g_pf_welded;
static void prof_begin(int i);
static void prof_end(int i);
static void prof_gpu(int mark);
static void prof_frame_start(void);
static void prof_frame_end(void);
static ID3D11DeviceContext *g_ctx;
static IDXGISwapChain      *g_swap;
static ID3D11RenderTargetView *g_bb_rtv;
static uint32_t g_bb_w, g_bb_h;

static ID3D11Texture2D          *g_rt_tex;     /* game-resolution render target */
static ID3D11Texture2D          *g_scr_staging;   /* LockScreen readback */
static uint8_t *g_scr_buf;
static uint32_t g_scr_w, g_scr_h;
/* HDR (cvar avp2m_hdr): the 3D scene renders into a float target and is
 * tone mapped into g_rt before the HUD is drawn, so the 2D layer stays exact. */
static ID3D11Texture2D          *g_hdr_tex;
static ID3D11RenderTargetView   *g_hdr_rtv;
static ID3D11ShaderResourceView *g_hdr_srv;
static ID3D11VertexShader       *g_vs_fs;
static ID3D11PixelShader        *g_ps_tonemap;
static ID3D11Buffer             *g_cb_tm;
static int   g_hdr;                     /* 0 off, 1 ACES filmic, 2 Reinhard */
/* HDR display output (cvar avp2m_hdrout, read at start; needs Windows HDR on and avp2m_hdr): the swap chain
   is scRGB (16-bit float); everything is drawn as before into an SDR picture (g_bb_rtv), then a last pass
   puts it on the display at paper white (avp2m_paperwhite nits; 0, the default, follows Windows' SDR content brightness) and adds the 3D scene's highlights up
   to the display's peak (avp2m_peaknits, 1000): muzzle flashes, lamps, explosions. */
static int   g_hdr_out;
static ID3D11RenderTargetView   *g_bb_real_rtv;
static ID3D11Texture2D          *g_sdr_tex, *g_xs_tex;
static ID3D11ShaderResourceView *g_sdr_srv, *g_xs_srv;
static ID3D11RenderTargetView   *g_xs_rtv;
static ID3D11PixelShader        *g_ps_tm_x, *g_ps_hdrout;
static ID3D11Buffer             *g_cb_hdr;
static int   g_xs_valid;               /* the scene's highlights were written this frame */
static int   g_hdr_scene_frame;        /* this frame showed a level (g_level_frame, kept past its reset) */
static float g_exposure = 1.0f;         /* cvar avp2m_exposure x100 */
static const char k_hlsl_tm[] =
    "cbuffer T : register(b0) { float4 p; float4 q; };\n"   /* p: x exposure, y mode; q: xy 1/target size, z glow */
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD; };\n"
    "VO vs(uint id : SV_VertexID) { VO o; float2 q = float2((id << 1) & 2, id & 2);\n"
    "  o.uv = q; o.p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float3 aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }\n"
    /* glow (avp2m_bloom): the blurred light above the threshold, a little more saturated so flares stay coloured */
    "Texture2D bl : register(t2); SamplerState sb : register(s2);\n"
    "float3 glow(float2 px) { if (q.z <= 0) return 0; float3 b = bl.SampleLevel(sb, px * q.xy, 0).rgb * q.z;\n"
    "  float l = dot(b, float3(0.2126, 0.7152, 0.0722)); return max(lerp(l.xxx, b, 1.35), 0); }\n"
    /* pixel for pixel (the float target is the game target's size), so a scene in part of the screen maps right */
    "float4 ps(VO i) : SV_Target { float3 c = t.Load(int3(i.p.xy, 0)).rgb * p.x;\n"
    /* the game's art is authored in display (gamma) space: tone map in linear, then back */
    "  float3 lin = pow(max(c, 0), 2.2) * 0.8 + glow(i.p.xy);\n"
    "  float3 m = p.y > 1.5 ? lin / 0.8 / (1 + lin / 0.8) * 1.25 : aces(lin);\n"
    "  return float4(pow(saturate(m), 1 / 2.2), 1); }\n"
    /* HDR display output (avp2m_hdrout): the same tone mapped picture, plus what lies beyond white (muzzle
       flashes, lamps) in a second target, with the tone mapped brightness in its alpha so the final pass can
       tell where the HUD was drawn over it */
    "struct PO { float4 sdr : SV_Target0; float4 xs : SV_Target1; };\n"
    "PO ps_x(VO i) { PO o; float3 c = t.Load(int3(i.p.xy, 0)).rgb * p.x;\n"
    "  float3 lin = pow(max(c, 0), 2.2) * 0.8 + glow(i.p.xy);\n"
    "  float3 m = p.y > 1.5 ? lin / 0.8 / (1 + lin / 0.8) * 1.25 : aces(lin);\n"
    "  o.sdr = float4(pow(saturate(m), 1 / 2.2), 1);\n"
    /* what the SDR curve squeezed: the scene's light above the tone mapped value, from the upper mid tones up */
    "  float3 sm = p.y > 1.5 ? lin / 0.8 : lin;\n"
    "  o.xs = float4(max(sm - saturate(m), 0) * smoothstep(0.35, 0.9, sm), dot(saturate(m), float3(0.2126, 0.7152, 0.0722))); return o; }\n"
    /* final pass to the HDR swap chain (scRGB, 1.0 = 80 nits): the finished SDR picture at paper white, and
       where the 3D scene shows through, its highlights added up to the display's peak */
    "Texture2D xs : register(t1); SamplerState sx : register(s1);\n"
    "cbuffer H : register(b1) { float4 hp; float4 hm; };\n"   /* hp: paper white, peak (nits), excess on; hm: game picture origin and 1/size, in screen uv */
    "float4 ps_hdr(VO i) : SV_Target { float3 s = t.Load(int3(i.p.xy, 0)).rgb; float3 lin = pow(max(s, 0), 2.2);\n"
    "  float3 o = lin * hp.x;\n"
    "  float2 uv = (i.uv - hm.xy) * hm.zw;\n"
    "  if (hp.z > 0.5 && all(uv >= 0) && all(uv <= 1)) { float4 x = xs.SampleLevel(sx, uv, 0);\n"
    /* only where the picture is still the tone mapped scene (not HUD or menus drawn over it) */
    "    float w = saturate(1 - abs(dot(lin, float3(0.2126, 0.7152, 0.0722)) - x.a) * 12);\n"
    /* in nits: one for one at paper white scale at first, rolling off to the display's peak */
    "    float hd = max(hp.y - hp.x, 1);\n"
    "    o += hd * (1 - exp(-x.rgb * hp.x / hd)) * w; }\n"
    "  return float4(o / 80, 1); }\n";
/* Glow (cvar avp2m_bloom, percent; 100 with HDR output, else 0): the scene's light above avp2m_bloomthr (x100,
   in tone map input units) is blurred down a chain of half-size targets and back up (the dual filter of
   Bjorge, SIGGRAPH 2015) and added before the tone map, so flares, muzzle flashes and lamps bleed light. */
#define BLOOM_LEVELS 6
static ID3D11Texture2D          *g_bl_tex[BLOOM_LEVELS];
static ID3D11RenderTargetView   *g_bl_rtv[BLOOM_LEVELS];
static ID3D11ShaderResourceView *g_bl_srv[BLOOM_LEVELS];
static uint32_t g_bl_w[BLOOM_LEVELS], g_bl_h[BLOOM_LEVELS], g_bl_srcw, g_bl_srch;
static int g_bl_n;
static ID3D11PixelShader *g_ps_bl_pre, *g_ps_bl_down, *g_ps_bl_up;
static ID3D11Buffer *g_cb_bl;
static int g_bloom, g_bloom_thr = 90;
/* light sources made brighter in the scene's float target (so they glow and, on an HDR display, rise above
   paper white): muzzle flashes (avp2m_glowmuzzle, percent, 180) and lamp flares and light beams, among them the
   characters' flashlights (avp2m_glowlights, 140); with the HDR scene (avp2m_hdr) only */
static int g_glow_muzzle = 180, g_glow_lights = 140, g_scene_hdr;
static int g_spr_sat = 140;   /* avp2m_sprsat: colour of sprites and particles, percent (140) */
static const char k_hlsl_bloom[] =
    "cbuffer B : register(b0) { float4 bp; };\n"   /* xy: tap spacing (uv), z: threshold or level weight, w: exposure */
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD; };\n"
    "float3 tap(float2 uv) { return t.SampleLevel(s, uv, 0).rgb; }\n"
    "float3 bright(float2 uv) { float3 c = pow(max(tap(uv) * bp.w, 0), 2.2) * 0.8;\n"
    "  float l = max(c.r, max(c.g, c.b)); float k = bp.z * 0.5;\n"
    "  float q = clamp(l - bp.z + k, 0, 2 * k); q = q * q / (4 * k + 1e-4);\n"
    "  return c * max(q, l - bp.z) / max(l, 1e-4); }\n"
    /* first step: four taps, each weighted down by its brightness so single hot pixels do not flicker */
    "float4 ps_pre(VO i) : SV_Target { float2 d = bp.xy;\n"
    "  float3 a = bright(i.uv - d), b = bright(i.uv + d), c = bright(i.uv + float2(d.x, -d.y)), e = bright(i.uv + float2(-d.x, d.y));\n"
    "  float wa = 1 / (1 + max(a.r, max(a.g, a.b)) * 0.25), wb = 1 / (1 + max(b.r, max(b.g, b.b)) * 0.25);\n"
    "  float wc = 1 / (1 + max(c.r, max(c.g, c.b)) * 0.25), we = 1 / (1 + max(e.r, max(e.g, e.b)) * 0.25);\n"
    "  return float4((a * wa + b * wb + c * wc + e * we) / (wa + wb + wc + we), 1); }\n"
    "float4 ps_down(VO i) : SV_Target { float2 d = bp.xy;\n"
    "  float3 c = tap(i.uv) * 4 + tap(i.uv - d) + tap(i.uv + d) + tap(i.uv + float2(d.x, -d.y)) + tap(i.uv + float2(-d.x, d.y));\n"
    "  return float4(c / 8, 1); }\n"
    "float4 ps_up(VO i) : SV_Target { float2 d = bp.xy;\n"
    "  float3 c = tap(i.uv + float2(-2 * d.x, 0)) + tap(i.uv + float2(2 * d.x, 0)) + tap(i.uv + float2(0, -2 * d.y)) + tap(i.uv + float2(0, 2 * d.y))\n"
    "    + (tap(i.uv - d) + tap(i.uv + d) + tap(i.uv + float2(d.x, -d.y)) + tap(i.uv + float2(-d.x, d.y))) * 2;\n"
    "  return float4(c / 12 * bp.z, 1); }\n";
static ID3D11RenderTargetView   *g_rt_rtv;
static ID3D11ShaderResourceView *g_rt_srv;

static ID3D11VertexShader *g_vs;
static ID3D11PixelShader  *g_ps;
static ID3D11InputLayout  *g_layout;
static ID3D11Buffer       *g_vb;
static ID3D11Buffer       *g_cb;
static ID3D11SamplerState *g_samp_point, *g_samp_linear, *g_samp_wrap;
static ID3D11BlendState   *g_blend[OPT2D_BLEND_COUNT];
static ID3D11RasterizerState *g_rast, *g_rast_cull[2];   /* [0] culls counter-clockwise (stock D3DCULL_CCW), [1] culls clockwise */
static ID3D11Texture2D *g_white_tex;
static ID3D11ShaderResourceView *g_white_srv;
static ID3D11Texture2D *g_flatn_tex;          /* 1x1 straight-out normal (128,128,255) */
static ID3D11ShaderResourceView *g_flatn_srv;
static int g_normals = 100;                     /* cvar avp2m_normals: normal map strength in percent, 0 off */
static int g_normals_off;                       /* toggled with avp2m_normalskey (default "/") */

static UINT g_vb_pos;                          /* in vertices */

static Surface g_surfaces = { 0 };             /* list head   */

/* 3D world (milestone 2, step 1: untextured geometry) */
typedef struct WVertex { float x, y, z, u, v, lu, lv; uint32_t rgba; } WVertex;

/* Renderer-side texture, created from engine TextureData. Its pointer is
 * stored in SharedTexture+0x0C, like the stock renderer does. */
typedef struct RTexture {
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    ID3D11Texture2D *ntex;           /* normal map (texture mods), or NULL: the flat one is bound */
    ID3D11ShaderResourceView *nsrv;
    ID3D11Texture2D *htex;           /* height map for displacement (a pack's <name>_h.dds), or NULL */
    ID3D11ShaderResourceView *hsrv;
    float gloss, gpow, gmode;        /* sheen of this skin by its name: mode 1 wet (aliens), 2 metal and skin (predators), 3 predaliens, 4 humans (matte) */
    float relief;                    /* normal-map strength for this skin (0: the default 1) */
    uint32_t w, h;                   /* uploaded size (top mip the engine gave us) */
    uint32_t bw, bh;                 /* DTX base size; larger when detail settings drop top mips */
    void *shared;                    /* engine SharedTexture */
    uint32_t mean;                   /* average colour 0xRRGGBB of the smallest uploaded mip (diagnostics) */
    uint32_t aref;                   /* DTX command string "AlphaRef N" (stock ALPHAREF for this texture), 0 if none */
    uint32_t cutpct;                 /* percent of mip-0 texels the model alpha test (alpha <= aref) removes */
    uint32_t cut50;                  /* percent of mip-0 texels the world alpha test (alpha < 0.5) removes */
    uint32_t fmt;                    /* DTX format (3 = 32-bit, 4 DXT1, 5 DXT3, 6 DXT5) */
    uint32_t dtxflags;               /* DTX header flags (TextureData +0x18): 1 fullbright, 2 prefer 16-bit,
                                        0x80 / 0x100 prefer 4444 / 5551 */
    int has_alpha;                   /* stock keeps an alpha channel for it (else 565, alpha ignored) */
    int emis;                        /* light source by name (glow): 0 unknown yet, 1 none, 2 muzzle flash, 3 lamp flare / beam */
    struct RTexture *next;
} RTexture;
static RTexture *g_textures;
static int g_gen_mips = 1;   /* cvar avp2m_genmips: complete short mip chains of 32-bit textures */
static int g_twin_cull = 1;
static int g_atest_skipfull = 1;
static int g_t32;                 /* engine console variable 32BitTextures, read on the main thread (Init, level load) */
static int g_world_atest = 1;     /* cvar avp2m_worldatest: alpha-test only chromakey world models, like stock (0: old rule) */
static int g_mdl_atest = 1;       /* cvar avp2m_mdlatest: alpha-test only chromakey models, like stock (0: every solid model) */
static int g_fullbright = 1;
static int g_wt_obj = 1;
static int g_dl_stock = 1;
static int g_vc_sat = -1;         /* cvar avp2m_vcsat: -1 follows Saturate (stock's gouraud ramps double then), 0/1 force */
static int g_parity = 1;          /* cvar avp2m_parity: 0 turns the avp2src-derived defaults off together */
static int g_fog_on;
static int g_screen_pass = 1;
static int g_spr_light = 1;       /* cvar avp2m_sprlight: sprites lit by the light grid and dynamic lights (unless FLAG_NOLIGHT) */     /* cvar avp2m_screenpass: the scene's light scale / add and world colour */
static int g_light_add_poly = 1;  /* engine console variable LightAddPoly (stock default 1) */              /* FogEnable (and avp2m_fog), read each level frame */
static float g_hor_factor = 1.0f;       /* Hor+ widening of the current scene (target width / 4:3 width) */
static int g_phcli_skipped;              /* DllMain: phcli.dll's patch of the stock renderer turned off */
static int g_wide_overlays = 1;         /* cvar avp2m_wideoverlay: full-view camera overlays cover the wide screen */
static int g_scope43;                   /* cvar avp2m_scope43: the rail gun scope stays 4:3, black beside it */
static int g_scope_bars;                /* the scope was drawn this frame: present fills beside the 4:3 area */
static int g_light_flags = 1;     /* cvar avp2m_lightflags: lights obey FLAG_ONLYLIGHTWORLD / FLAG_ONLYLIGHTOBJECTS */
static int g_splash_frame;        /* this frame drew the launch splash over the whole screen: no menu zoom */
static int g_sky_step = -1;       /* avp2m_skydiag: during a burst, each image shows one sky object */
static int g_sky_drawn = -2;      /* the sky object the last frame showed alone (-1: all) */
static float g_sky_fog[2] = { 0, 2000 };   /* SkyFogNearZ / SkyFogFarZ: stock fogs the sky objects over these */
static int g_fog_sky;             /* write_dlights_f: use the sky fog distances (sky pass) */
static int g_burst_dump;          /* set when a burst starts: the next frame logs every visible object */
static int g_vm_pct;
/* view tuning (the dev panel, avp2m_view.cfg): level FOV percent, view-model FOV (as avp2m_vmfov, may go below
   0 for smaller) and the view models' offset in camera space (right, up, forward, in world units) */
static struct { int fov, vmfov; float vmx, vmy, vmz; int vmsize, vmstretch; float vmdepth; int vmanchor; } g_view = { 100, 0, -0.3f, 0, 0, 100, 0, 15, 25 };
static int g_view_init, g_dev_on;
static float g_fov_k = 1.0f;          /* the level scene's FOV scale this frame (tan of half angle) */
static float g_cur_yfov_game, g_level_aspect;   /* the game's own vertical FOV of the last level scene; its viewport's shape */
static float g_cur_yfov, g_cur_xfov;  /* (defined with the scene state below) */
typedef struct { float pos[3], rot[4], xfov, yfov, nearz, farz; int hdr_on; } g_cam_t;
static g_cam_t g_cam;   /* the last camera write_camera made */
static float g_cam_voff[3];   /* write_camera's voff: the camera position when positions are relative to it */
static void write_camera_near(float nearz, float farz, int rel);
static void view_init(void);
static void view_save(void);
static void dev_toggle(void);
static void dev_release(void);
static float g_vm_scale = 1.0f;   /* view-model magnification from avp2m_vmfov (1 = the level's Hor+ FOV) */
static int g_vision = 1;          /* cvar avp2m_vision: follow the vision-mode console variables InvertHack and LMFullBright */
static int g_lm_fullbright;       /* engine console variable LMFullBright (alien Hunting vision): world drawn at texture brightness */
static int g_invert_hack;         /* engine console variable InvertHack (alien Hunting vision): the scene is inverted at the end */
static int g_fog_sqrt = 1;        /* cvar avp2m_fogsqrt: stock passes the fog colour through sqrt(c / 512) (d3d_PackSqrtRGB) */
static ID3D11BlendState *g_blend_invert;   /* INVDESTCOLOR / ZERO, stock d3d_DrawLightScalePoly under InvertHack */
static ID3D11BlendState *g_blend_override;
static ID3D11BlendState *g_blend_nocolor;  /* depth only (sky portals) */ /* flush_batch uses this instead of g_blend[] when set */
static float g_fog[12];           /* FogR, G, B, NearZ, FarZ, VFog, VFogMax, VFogMinY, MaxY, MinYVal, MaxYVal, Density */
static const char *cvar_string(const char *name);
static int cvar_int(const char *name, int def);
static float cvar_float(const char *name, float def)
{
    const char *v = cvar_string(name);
    return (v && *v) ? (float)atof(v) : def;
}
static void read_fog(void)
{
    {   /* avp2m_parity 0 switches every avp2src-derived default off at once; each cvar still wins when set */
        int par = cvar_int("avp2m_parity", 1) != 0;
        g_screen_pass = cvar_int("avp2m_screenpass", par);
        g_spr_light = cvar_int("avp2m_sprlight", par);
        g_world_atest = cvar_int("avp2m_worldatest", par);
        g_mdl_atest = cvar_int("avp2m_mdlatest", par);
        g_fullbright = cvar_int("avp2m_fullbright", par);
        g_wt_obj = cvar_int("avp2m_wtobj", par);
        g_dl_stock = cvar_int("avp2m_dlstock", par);
        g_vc_sat = cvar_int("avp2m_vcsat", par ? -1 : 0);
        g_parity = par;
    }
    g_light_add_poly = cvar_int("LightAddPoly", 1);
    g_vision = cvar_int("avp2m_vision", g_parity);
    {   /* avp2m_vmfov: 0 = view models use the Hor+ level FOV (unchanged, as the 4:3 game showed them, with
           empty space beside them); 100 = the game's 4:3 horizontal FOV spread over the whole width (bigger);
           in between blends */
        int p;
        static int lastp = -1;
        view_init();
        p = g_view.vmfov;
        g_vm_pct = p;
        if (p != lastp && !g_dev_on) { lastp = p; rlog("view models: fov %d", p); }
    }
    g_light_flags = cvar_int("avp2m_lightflags", g_parity);
    g_wide_overlays = cvar_int("avp2m_wideoverlay", 1);
    g_scope43 = cvar_int("avp2m_scope43", 0);
    g_fog_sqrt = cvar_int("avp2m_fogsqrt", g_parity);
    {
        int fb = g_vision && cvar_int("LMFullBright", 0) != 0, inv = g_vision && cvar_int("InvertHack", 0) != 0;
        static int vlog;
        if ((fb != g_lm_fullbright || inv != g_invert_hack) && vlog < 40) {
            vlog++;
            rlog("vision: LMFullBright %d InvertHack %d", fb, inv);
        }
        g_lm_fullbright = fb; g_invert_hack = inv;
    }
    g_fog_on = cvar_int("FogEnable", 0) != 0 && cvar_int("avp2m_fog", g_parity) != 0;
    {   /* the game's fog and vision console variables, logged when they change (vision modes set them) */
        static char last[160];
        char cur[160];
        const char *fr = cvar_string("FogR"), *fg = cvar_string("FogG"), *fb = cvar_string("FogB"), *fn = cvar_string("FogNearZ"),
                   *ff = cvar_string("FogFarZ"), *ma = cvar_string("ModelAdd"), *wa = cvar_string("WMAmbient");
        static int clog;
        _snprintf(cur, sizeof cur - 1, "FogEnable %d VFog %d rgb %s,%s,%s z %s..%s ModelAdd %s WMAmbient %s", cvar_int("FogEnable", 0),
                  cvar_int("VFog", 0), fr ? fr : "-", fg ? fg : "-", fb ? fb : "-", fn ? fn : "-", ff ? ff : "-", ma ? ma : "-", wa ? wa : "-");
        cur[sizeof cur - 1] = 0;
        if (clog < 40 && strcmp(cur, last)) { clog++; strcpy(last, cur); rlog("console: %s", cur); }
    }
    if (!g_fog_on) return;
    g_fog[0] = cvar_float("FogR", 255); g_fog[1] = cvar_float("FogG", 255); g_fog[2] = cvar_float("FogB", 255);
    g_fog[3] = cvar_float("FogNearZ", 0); g_fog[4] = cvar_float("FogFarZ", 2000);
    g_fog[5] = cvar_int("VFog", 0) ? 1.0f : 0.0f; g_fog[6] = cvar_float("VFogMax", 180);
    g_fog[7] = cvar_float("VFogMinY", 0); g_fog[8] = cvar_float("VFogMaxY", 1300);
    g_fog[9] = cvar_float("VFogMinYVal", 0.5f); g_fog[10] = cvar_float("VFogMaxYVal", 0);
    g_fog[11] = cvar_float("VFogDensity", 1800);
    {
        float sn = cvar_float("SkyFogNearZ", 0), sf = cvar_float("SkyFogFarZ", 2000);
        static int slog;
        if ((sn != g_sky_fog[0] || sf != g_sky_fog[1] || !slog) && slog < 20) { slog++; rlog("sky fog: near %d far %d", (int)sn, (int)sf); }
        g_sky_fog[0] = sn; g_sky_fog[1] = sf;
    }
    {
        static int flog;
        static float last[12];
        if (flog < 20 && memcmp(last, g_fog, sizeof last)) {
            memcpy(last, g_fog, sizeof last); flog++;
            rlog("fog: colour %d,%d,%d near %d far %d, VFog %d max %d y %d..%d val x100 %d..%d density %d",
                 (int)g_fog[0], (int)g_fog[1], (int)g_fog[2], (int)g_fog[3], (int)g_fog[4], (int)g_fog[5], (int)g_fog[6],
                 (int)g_fog[7], (int)g_fog[8], (int)(g_fog[9] * 100), (int)(g_fog[10] * 100), (int)g_fog[11]);
        }
    }
}        /* cvar avp2m_dlstock: dynamic lights on the world with stock's formula */          /* cvar avp2m_wtobj: translucent world models use the object's colour, alpha and additive flag */      /* cvar avp2m_fullbright: fullbright textures' bright texels over the lighting */   /* cvar avp2m_atestskip: no model alpha test for textures it would remove entirely */
static char g_solo[40];          /* cvar avp2m_solo: draw only world BSPs whose name starts with this (diagnostics) */
static int g_wm_pose = 1;         /* cvar avp2m_wmpose: place moved lifts/doors from their position and rotation */
static int g_mdl_cull = 1;    /* cvar avp2m_mdlcull: cull back faces of all model pieces like stock (0: twins only) */
static int g_level_frame;     /* a level scene (draw mode 1) was rendered since the last present */
static int g_menu_zoom = -1;  /* cvar avp2m_menuzoom: scale the game's 640x480 menus to the window height */  /* cvar avp2m_twincull: 0 off, 1 cull CCW-wound (stock D3DCULL_CCW), 2 cull CW-wound */

typedef struct DrawBatch { RTexture *tex; void *shared; int lmpage; int bsp; UINT first, count; int trans; int tool; int portal; float bmin[3], bmax[3]; UINT ib_first, ib_count; } DrawBatch;

/* Lightmap atlas pages (built per world at load). */
#define LM_PAGE 2048
typedef struct LMPage {
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} LMPage;
typedef struct RenderContext {
    void *world;                     /* engine world (first field of the init block) */
    ID3D11Buffer *vb;
    UINT vcount;
    DrawBatch *batches;
    UINT nbatches;
    LMPage *lmpages;
    int nlmpages;
    ID3D11Buffer *cvb;               /* vertex colours (stream 1); alpha 1 = lightmapped */
    const uint8_t **bsps;            /* WorldBsp pointer per BSP index */
    uint32_t nbsps;
    const float **bsp_xf;            /* per frame: world-model transform (engine 4x4) or NULL */
    uint8_t *sky;                    /* per frame: 1 = BSP belongs to the sky */
    uint8_t *wm;                     /* 1 = BSP is a world model (info flag 2): drawn only while an object shows it */
    uint8_t *wmvis;                  /* per frame: 1 = a visible object (or the sky list) uses this world model */
    uint8_t *wmadd;                  /* world model whose first surface has SURF_ADDITIVE (0x80000): drawn ONE/ONE */
    uint32_t *wmcol;                 /* per frame: the visible object's colour and alpha (0xAARRGGBB) */
    uint8_t *wmck;                   /* per frame: 1 = drawn by a visible chromakey object (FLAG2_CHROMAKEY 0x2) */
    uint8_t *wmown;                  /* per frame: 1 = some object in the world tree (visible or not) owns this world model */
    uint8_t *wmlit;                  /* 1 = the BSP has at least one lit, drawable surface (not just tool brushes) */
    uint32_t *vcol;                  /* CPU copy, for light animation updates */
    int built;
    /* animated light (flicker anims): polygons that reference a light animation
       other than LightAnim_BASE are recomputed when an animation changes */
    struct DynLM { const uint8_t *poly; int page, x, y, w, h; } *dlm;
    uint32_t ndlm;
    struct DynGV { const uint8_t *poly; uint32_t nv, first; } *dgv;
    uint32_t ndgv, ndgv_cols;
    struct DynVert { uint32_t vcol; uint32_t col; } *dvert;   /* col = dgv_cols index */
    uint32_t ndvert;
    uint32_t *anim_state;            /* last seen frame A/B/blend/intensity per anim */
    uint32_t nanim_state;
    WVertex *cpuv;                   /* the vertex buffer's contents, for diagnostics (screen picks) */
    /* avp2m_pvs: the level's visibility. Triangles of polygons the VisBSP's leaves list can be culled
       to the leaves the engine's vis query reaches from the camera, as stock draws */
    const uint8_t **pvs_polys;       /* sorted, unique */
    uint32_t npvs;
    uint32_t *pvs_stamp;             /* per pvs polygon: the frame it was seen */
    int32_t *tri_pvs;                /* per triangle: index into pvs_polys, -1 = always drawn */
    uint32_t ntris;
    ID3D11Buffer *ib;                /* dynamic: the visible triangles' indices, batch by batch */
    uint32_t *ibcpu;
} RenderContext;
static RenderContext *g_cur_ctx;
static float g_lmscale = 1.0f;       /* cvar avp2m_lmscale x100 */
/* The engine's "Saturate" console variable (on in AVP2's default autoexec): stock blends the lightmap pass
   with SRCBLEND DESTCOLOR instead of ZERO (0x1000a8c0, 0x1000a70d), i.e. 2 x lightmap x texture, and builds
   its lightmap ramps doubled (0x10017e2b). Without it every lightmapped surface was half as bright as stock. */
static float g_lm_sat = 1.0f;
static float g_sun_dir[3], g_sun_col[3];   /* RenderStruct +0x138 / +0x144, read per frame */
static int g_sun_on;
static int g_human_grade = 100;          /* cvar avp2m_humangrade: humans' low-key film grade in percent (0 off) */
static int g_softlight = 1;              /* cvar avp2m_softlight: models' light wrapped and rolled off instead of clipped */
static float g_model_sat = 2.0f;        /* model color multiplier (stock: 2x); cvar avp2m_modelsat x100 */
static char g_mode_dev[64], g_mode_desc[128];   /* the names of the mode the game started this renderer in */
static int g_mode_known;
static int g_lmdebug;                /* cvar avp2m_lmdebug: 1 light only, 2 vertex colour only */
static ID3D11VertexShader *g_vs3d;
static ID3D11PixelShader  *g_ps3d, *g_ps_spr, *g_ps_mdl, *g_ps_wt, *g_ps_ms, *g_ps_mse, *g_ps_nc, *g_ps_fb;
static ID3D11DepthStencilState *g_ds_test;      /* depth test, no depth write */
static ID3D11Buffer *g_cbw;                     /* b1: object-to-world rows (3 x float4) */
#define MAX_SPRITES 16384             /* sprites plus particles */
static ID3D11Buffer *g_spr_vb, *g_spr_cvb;
#define MAX_MODEL_VERTS (3 * 120000)
static ID3D11Buffer *g_mdl_vb, *g_mdl_cvb;
static ID3D11InputLayout  *g_layout3d;
static ID3D11InputLayout  *g_layout_pn;          /* model smoothing: g_layout3d plus a NORMAL stream */
static ID3D11VertexShader *g_vs_pn;
static ID3D11HullShader   *g_hs_pn, *g_hs_pn_ccw;   /* output winding: the models' own (cw), or flipped (avp2m_smoothwind 1) */
static ID3D11DomainShader *g_ds_pn;
static ID3D11Buffer       *g_cbpn;               /* b4: pnp, pcam */
static ID3D11Buffer       *g_mdl_nvb;            /* model normals (welded by position), 12 bytes a vertex */
static D3D_FEATURE_LEVEL   g_fl;
static int g_smooth_human = 30, g_smooth_pred = 30;   /* avp2m_smoothhuman, avp2m_smoothpred: their share of it, percent */
static int g_smooth = 100;                       /* cvar avp2m_smooth: model smoothing strength in percent, 0 off */
static int g_smooth_off;                         /* toggled with avp2m_smoothkey (default ]) */
static int g_displace = 100;                     /* cvar avp2m_displace: displacement on smoothed models, percent */
static int g_displace_off;                       /* toggled with avp2m_displacekey (default Page Up) */
static ID3D11Buffer       *g_cb3d, *g_cbdl;
static ID3D11Buffer       *g_cbml;   /* b3: a model's main light direction for its normal maps (w: how much of its light has a direction) */
static ID3D11Texture2D    *g_depth_tex;
static ID3D11DepthStencilView *g_dsv;
/* Menu page at screen resolution (cvar avp2m_menuss, default 1): the game draws menus as a 640x480 page in
   the middle of the screen, which the menu zoom then stretched to the window, so the menu's 3D characters
   were rendered at 640x480. While menus show, the game's targets are swapped for page-sized ones at the
   window's scale and every viewport is mapped onto them (pg_map), so the page is drawn at full resolution. */
typedef struct { ID3D11Texture2D *rt, *hdr, *depth; ID3D11RenderTargetView *rtv, *hrtv; ID3D11ShaderResourceView *srv, *hsrv; ID3D11DepthStencilView *dsv; } GameTargets;
static GameTargets g_tg_main, g_tg_page;
static int g_pg_on;                       /* this frame draws into the page targets */
static float g_pg_k = 1, g_pg_x0, g_pg_y0; /* page scale, and the page's corner in game target pixels */
static uint32_t g_pg_w, g_pg_h;
static ID3D11DepthStencilState *g_ds_on, *g_ds_off;
static ID3D11DepthStencilState *g_ds_st, *g_ds_portal2;   /* depth + stencil write (portals ref 1, level ref 0); portal depth reset */

static int g_in3d, g_in_opt2d;
static int g_opt_blend = OPT2D_ALPHA;
static uint32_t g_opt_color = 0xFFFFFFFFu;     /* A8R8G8B8 */
static int g_vsync = 1;

/* ------------------------------------------------------------------ */
/* Engine console variables                                             */
/* ------------------------------------------------------------------ */
typedef void *(__cdecl *PFN_GetVar)(const char *);
typedef const char *(__cdecl *PFN_GetVarString)(void *);

static const char *cvar_string(const char *name)
{
    void *v;
    if (!g_rs) return NULL;
    v = ((PFN_GetVar)(void *)g_rs->engine_callbacks[RS_CB_GET_CONSOLE_VAR])(name);
    if (!v) return NULL;
    return ((PFN_GetVarString)(void *)g_rs->engine_callbacks[RS_CB_GET_CONSOLE_VAR_STRING])(v);
}

static int cvar_int(const char *name, int def)
{
    const char *s = cvar_string(name);
    return (s && *s) ? atoi(s) : def;
}

/* View models moved out towards the screen's edges (avp2m_vmanchor, percent, 25: a little right of the middle, as
   modern games place them on wide screens; 100 puts them against the edges): the first-person weapon and hands sit
   against the sides of a wide screen as they did against the sides of the 4:3 picture they were made for. Each
   point's place across the screen, in units of the 4:3 picture's half width (u, 0 in the middle, 1 at the 4:3
   edge), moves out by the extra width on its side (a 3440x1440 screen's edge is at u 1.79, so 0.79), fading to
   no move over the middle tenth or so, so the two hands go to their own sides and nothing in the middle moves.
   Sizes and heights stay as in 4:3. cx, cz: camera space right and forward. */
/* the move as a shear: camera-space x gains s x forward distance, which moves everything by the same amount across
   the screen whatever its depth (a straight move in space would move near parts more than far ones). u: where the
   piece is across the screen, in 4:3 half widths; each mesh piece moves as a whole, by where its middle is, so an
   arm reaching in from the bottom middle moves with its hand instead of stretching. */
static float vm_anchor_shear(float u)
{
    float h43, A, t;
    if (g_view.vmanchor <= 0 || g_level_aspect <= 1.34f) return 0;
    h43 = tanf(g_cur_yfov * 0.5f) * (4.0f / 3.0f);
    A = g_level_aspect / (4.0f / 3.0f);
    if (u >= 0) {   /* the right side (the weapon): against the screen's edge */
        t = u / 0.12f;
        if (t > 1) t = 1;
        t = 1.5f * t - 0.5f * t * t * t;
    } else           /* the left side (a free hand): out in proportion, as far across the wide screen as across 4:3 */
        t = u < -1 ? -1 : u;
    return t * (A - 1.0f) * g_view.vmanchor / 100.0f * h43;
}
static uint8_t vm_out[4096];   /* view-model vertices beyond the 4:3 picture's left edge (avp2m_vmcull) */
static int g_vm_cull = 1;
static const void *g_vm_shear_obj[8];
static float g_vm_shear[8];
static int g_vm_shear_next;
static float vm_anchor_dx(float cx, float cz)
{
    float h43 = tanf(g_cur_yfov * 0.5f) * (4.0f / 3.0f);
    if (cz <= 0.5f) return 0;
    return vm_anchor_shear(cx / (cz * h43)) * cz;
}

static void view_init(void)
{
    FILE *f;
    if (g_view_init || !g_rs) return;
    g_view_init = 1;
    g_view.fov = cvar_int("avp2m_fov", 100);
    g_view.vmfov = cvar_int("avp2m_vmfov", 0);
    g_view.vmx = cvar_int("avp2m_vmx", -30) / 100.0f;   /* tuned on 21:9 */
    g_view.vmy = cvar_int("avp2m_vmy", 0) / 100.0f;
    g_view.vmz = cvar_int("avp2m_vmz", 0) / 100.0f;
    g_view.vmsize = cvar_int("avp2m_vmsize", 100);
    g_view.vmstretch = cvar_int("avp2m_vmstretch", 0);
    g_view.vmdepth = cvar_int("avp2m_vmdepth", 1500) / 100.0f;
    g_view.vmanchor = cvar_int("avp2m_vmanchor", 25);
    f = fopen("avp2m_view.cfg", "r");
    if (f) {
        char key[32];
        float v;
        while (fscanf(f, "%31s %f", key, &v) == 2) {
            if (!strcmp(key, "fov")) g_view.fov = (int)v;
            else if (!strcmp(key, "vmfov")) g_view.vmfov = (int)v;
            else if (!strcmp(key, "vmx")) g_view.vmx = v;
            else if (!strcmp(key, "vmy")) g_view.vmy = v;
            else if (!strcmp(key, "vmz")) g_view.vmz = v;
            else if (!strcmp(key, "vmsize")) g_view.vmsize = (int)v;
            else if (!strcmp(key, "vmstretch")) g_view.vmstretch = (int)v;
            else if (!strcmp(key, "vmdepth")) g_view.vmdepth = v;
            else if (!strcmp(key, "vmanchor")) g_view.vmanchor = (int)v;
        }
        fclose(f);
    }
    if (g_view.fov < 60) g_view.fov = 60;
    if (g_view.fov > 160) g_view.fov = 160;
    if (g_view.vmfov < -100) g_view.vmfov = -100;
    if (g_view.vmfov > 150) g_view.vmfov = 150;
    if (g_view.vmsize < 50) g_view.vmsize = 50;
    if (g_view.vmsize > 200) g_view.vmsize = 200;
    if (g_view.vmstretch < 0) g_view.vmstretch = 0;
    if (g_view.vmstretch > 400) g_view.vmstretch = 400;
    if (g_view.vmdepth < 1) g_view.vmdepth = 1;
    if (g_view.vmdepth > 60) g_view.vmdepth = 60;
    if (g_view.vmanchor < 0) g_view.vmanchor = 0;
    if (g_view.vmanchor > 100) g_view.vmanchor = 100;
    rlog("view: fov %d%%, view models fov %d size %d%% offset %d,%d,%d (x100)%s", g_view.fov, g_view.vmfov, g_view.vmsize, (int)(g_view.vmx * 100),
         (int)(g_view.vmy * 100), (int)(g_view.vmz * 100), f ? " from avp2m_view.cfg" : "");
}

static void view_save(void)
{
    FILE *f = fopen("avp2m_view.cfg", "w");
    if (f) {
        fprintf(f, "fov %d\nvmanchor %d\nvmfov %d\nvmsize %d\nvmstretch %d\nvmdepth %.1f\nvmx %.1f\nvmy %.1f\nvmz %.1f\n", g_view.fov,
                g_view.vmanchor, g_view.vmfov, g_view.vmsize, g_view.vmstretch, g_view.vmdepth, g_view.vmx, g_view.vmy, g_view.vmz);
        fclose(f);
    }
    rlog("view saved to avp2m_view.cfg: fov %d%%, view models fov %d size %d%% stretch %d%% from %d offset %d,%d,%d (x100)%s", g_view.fov, g_view.vmfov, g_view.vmsize,
         g_view.vmstretch, (int)g_view.vmdepth,
         (int)(g_view.vmx * 100), (int)(g_view.vmy * 100), (int)(g_view.vmz * 100), f ? "" : " (could not write the file)");
}

/* ------------------------------------------------------------------ */
/* Shaders                                                              */
/* ------------------------------------------------------------------ */
/* Model smoothing (avp2m_smooth): PN triangles (Vlachos et al. 2001) on character pieces. The GPU subdivides each
   triangle and bends the new points along a cubic patch built from the corners' positions and their real,
   position-welded normals (a third vertex stream), so silhouettes round off. Each edge's curve depends only on
   that edge's two ends, which is what keeps neighbouring patches together; edges whose ends' normals differ a
   lot (hard edges) are bent less. Subdivision follows the edge's size on screen. */
static const char k_hlsl_pn[] =
    "cbuffer C : register(b0) { float4x4 vp; float4 lmscale; float4 voff; };\n"
    "cbuffer W : register(b1) { float4 w0, w1, w2, wt, wf; };\n"
    "cbuffer PN : register(b4) { float4 pnp; float4 pcam; };\n"   /* x strength, y max factor, z density, w displacement; pcam camera */
    "cbuffer ML : register(b3) { float4 mld; float4 msp; float4 mcam; float4 mcr; float4 mcu; float4 mex; };\n"
    "Texture2D t : register(t0); Texture2D ht : register(t1); SamplerState s : register(s0);\n"
    /* displacement (avp2m_displace): height guessed from the skin itself, its brightness against the area around
       it (a fine mip against a coarser one), so no height maps are needed; bright stands out, dark sinks */
    "float lum4(float2 uv, float l, float2 e) { return dot(t.SampleLevel(s, uv + float2(e.x, e.y), l).rgb + t.SampleLevel(s, uv + float2(-e.x, e.y), l).rgb\n"
    "  + t.SampleLevel(s, uv + float2(e.x, -e.y), l).rgb + t.SampleLevel(s, uv - e, l).rgb, 0.0833); }\n"
    /* broad shapes only: a blurred band (about 64 texels across the skin against 8), so painted grime and fine
       speckle don't become lumps; the band is the same whatever the skin's size (upscaled or stock) */
    "float dheight(float2 uv) { uint w, h, nl; t.GetDimensions(0, w, h, nl); float sz = max(w, h); float L = max(log2(sz / 64.0), 0);\n"
    "  float2 e = 0.75 / (sz / exp2(L));\n"
    "  float a = lum4(uv, L, e), b = lum4(uv, L + 3, e * 8);\n"
    "  return clamp((a - b) * 4, -1, 1); }\n"
    /* world units at full height, by kind (msp.z): aliens and predaliens only (on predators and humans the
       displacement looked lumpy rather than detailed, so they keep the smoothing alone) */
    "float damp() { float g = msp.z; return pnp.w * (g > 3.5 ? 0 : g > 2.5 ? 2.5 : g > 1.5 ? 0 : g > 0.5 ? 3.0 : 0) * (mcam.w > 0 ? mcam.w : 1); }\n"
    "struct VI { float3 p : POSITION; float2 uv : TEXCOORD0; float2 luv : TEXCOORD1; float4 c : COLOR; float3 n : NORMAL; };\n"
    "struct CP { float3 wp : WPOS; float2 uv : TEXCOORD0; float2 luv : TEXCOORD1; float4 c : COLOR; float3 n : NORMAL; float2 dc : DISP; };\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float2 luv : TEXCOORD1; float4 c : COLOR; float3 wp : TEXCOORD2; };\n"
    "CP vs_pn(VI i) { CP o; float4 p = float4(i.p, 1);\n"
    "  o.wp = float3(dot(w0, p), dot(w1, p), dot(w2, p));\n"
    "  float3 n = float3(dot(w0.xyz, i.n), dot(w1.xyz, i.n), dot(w2.xyz, i.n)); o.n = dot(n, n) > 1e-12 ? normalize(n) : float3(0, 0, 0);\n"
    /* the normal's length carries the seam flag and the displacement cap (weld_model): x 1 off a seam, y cap */
    "  float ln = length(i.n); o.dc = ln >= 999 ? float2(0, ln - 1000) : float2(1, max(ln - 1, 0));\n"
    "  o.uv = i.uv; o.luv = i.luv; o.c = i.c; return o; }\n"
    "struct PC { float e[3] : SV_TessFactor; float ins : SV_InsideTessFactor;\n"
    "  float3 b210 : B210; float3 b120 : B120; float3 b021 : B021; float3 b012 : B012; float3 b102 : B102; float3 b201 : B201; float3 b111 : B111; };\n"
    /* the inner control point of edge i->j, near i; bent less as the two normals part (hard edges), none without normals */
    /* small detail (teeth, claws, spikes) stays as modelled: bending it pushes it through what lies close behind
       (the gums), which flickers as the model moves; only edges that are large for their distance bend */
    "float3 ecp(float3 pi, float3 pj, float3 ni, float3 nj) { float sz = length(pj - pi) / max(length((pi + pj) * 0.5 - pcam.xyz), 1);\n"
    "  float k = pnp.x * mex.x * smoothstep(0.25, 0.8, dot(ni, nj)) * smoothstep(0.006, 0.02, sz);\n"
    "  return (2 * pi + pj - k * dot(pj - pi, ni) * ni) / 3; }\n"
    "float efac(float3 a, float3 b) { float3 m = (a + b) * 0.5; float d = max(length(m - pcam.xyz), 1);\n"
    "  return clamp(length(b - a) / d * pnp.z, 1, pnp.y); }\n"
    "PC pcf(InputPatch<CP, 3> ip) { PC o; float3 p1 = ip[0].wp, p2 = ip[1].wp, p3 = ip[2].wp, n1 = ip[0].n, n2 = ip[1].n, n3 = ip[2].n;\n"
    "  o.e[0] = efac(p2, p3); o.e[1] = efac(p3, p1); o.e[2] = efac(p1, p2); o.ins = max(o.e[0], max(o.e[1], o.e[2]));\n"
    "  o.b210 = ecp(p1, p2, n1, n2); o.b120 = ecp(p2, p1, n2, n1); o.b021 = ecp(p2, p3, n2, n3);\n"
    "  o.b012 = ecp(p3, p2, n3, n2); o.b102 = ecp(p3, p1, n3, n1); o.b201 = ecp(p1, p3, n1, n3);\n"
    "  float3 e = (o.b210 + o.b120 + o.b021 + o.b012 + o.b102 + o.b201) / 6, v = (p1 + p2 + p3) / 3; o.b111 = e + (e - v) / 2;\n"
    "  return o; }\n"
    "[domain(\"tri\")] [partitioning(\"fractional_odd\")] [outputtopology(\"triangle_cw\")] [outputcontrolpoints(3)]\n"
    "[patchconstantfunc(\"pcf\")] [maxtessfactor(32.0)]\n"
    "CP hs_pn(InputPatch<CP, 3> ip, uint id : SV_OutputControlPointID) { return ip[id]; }\n"
    "[domain(\"tri\")] [partitioning(\"fractional_odd\")] [outputtopology(\"triangle_ccw\")] [outputcontrolpoints(3)]\n"
    "[patchconstantfunc(\"pcf\")] [maxtessfactor(32.0)]\n"
    "CP hs_pn_ccw(InputPatch<CP, 3> ip, uint id : SV_OutputControlPointID) { return ip[id]; }\n"
    "[domain(\"tri\")] VO ds_pn(PC pc, float3 bc : SV_DomainLocation, const OutputPatch<CP, 3> cp) {\n"
    "  float w = bc.x, u = bc.y, v = bc.z; VO o;\n"
    "  float3 p = cp[0].wp * w * w * w + cp[1].wp * u * u * u + cp[2].wp * v * v * v\n"
    "    + pc.b210 * 3 * w * w * u + pc.b120 * 3 * w * u * u + pc.b201 * 3 * w * w * v\n"
    "    + pc.b021 * 3 * u * u * v + pc.b102 * 3 * w * v * v + pc.b012 * 3 * u * v * v + pc.b111 * 6 * w * u * v;\n"
    "  o.wp = p + voff.xyz; o.p = mul(float4(p, 1), vp);\n"
    "  o.uv = cp[0].uv * w + cp[1].uv * u + cp[2].uv * v; o.luv = cp[0].luv * w + cp[1].luv * u + cp[2].luv * v;\n"
    "  o.c = cp[0].c * w + cp[1].c * u + cp[2].c * v;\n"
    /* pushed along the smooth normal by the skin's height map (or the guess without one), up to each
       vertex's cap, less toward seam corners (the sides there would push apart) */
    "  float A = damp(); if (A > 0) { float3 n = cp[0].n * w + cp[1].n * u + cp[2].n * v; float ln = dot(n, n);\n"
    "    float cap = cp[0].dc.y * w + cp[1].dc.y * u + cp[2].dc.y * v;\n"
    /* weight from the corners alone (seam corners 0): on a shared edge it depends only on that edge's two
       ends, so both triangles push its points alike; a seam edge has seam corners at both ends and stays put */
    "    float f = smoothstep(0, 0.5, cp[0].dc.x * w + cp[1].dc.x * u + cp[2].dc.x * v);\n"
    "    float hgt; if (mcr.w > 0.5) { uint hw, hh, hn; ht.GetDimensions(0, hw, hh, hn);\n"
    "      hgt = ht.SampleLevel(s, o.uv, max(log2(max(hw, hh) / 256.0), 0)).r * 2 - 1; } else hgt = dheight(o.uv);\n"
    "    if (ln > 1e-8) { p += n * rsqrt(ln) * hgt * min(A, cap) * f;\n"
    "      o.wp = p + voff.xyz; o.p = mul(float4(p, 1), vp); } }\n"
    "  return o; }\n";

static const char k_hlsl3d[] =
    "cbuffer C : register(b0) { float4x4 vp; float4 lmscale; float4 voff; };\n"
    "Texture2D t : register(t0); Texture2D lm : register(t1); Texture2D nm : register(t2);\n"
    "cbuffer ML : register(b3) { float4 mld; float4 msp; float4 mcam; float4 mcr; float4 mcu; float4 mex; };\n"
    "SamplerState s : register(s0); SamplerState sl : register(s1);\n"
    "struct VI { float3 p : POSITION; float2 uv : TEXCOORD0; float2 luv : TEXCOORD1; float4 c : COLOR; };\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float2 luv : TEXCOORD1; float4 c : COLOR; float3 wp : TEXCOORD2; };\n"
    "cbuffer W : register(b1) { float4 w0, w1, w2, wt, wf; };\n"
    "cbuffer D : register(b2) { float4 dlc; float4 dlp[16]; float4 dlcol[16]; float4 sund; float4 sunc;\n"
    "  float4 fogc; float4 fogp; float4 vfa; float4 vfb; float4 lsc; float4 ladd; float4 wcol; };\n"
    /* the scene's light scale (+0x50) and add (+0x74), stock's two screen passes, applied per draw;
       and its world colour (+0x5C), which scales the world's lighting */
    "float3 post(float3 o) { return o * lsc.rgb + ladd.rgb; }\n"
    /* fog (stock d3d_CalcFog / d3d_CalcVFog, avp2src mr_FogFactor / mr_VFogFactor): fogc rgb + on, fogp near, far,
       VFog on, VFogMax; vfa VFogMinY, MaxY, MinYVal, MaxYVal; vfb 255 / VFogDensity, camera xyz */
    "float vfval(float y) { if (y <= vfa.x) return vfa.z; if (y >= vfa.y) return vfa.w;\n"
    "  return (y - vfa.x) / (vfa.y - vfa.x) * (vfa.w - vfa.z) + vfa.z; }\n"
    "float vfmode(float y) { return y >= vfa.y ? 1 : (y <= vfa.x ? 0 : 2); }\n"
    "float fogf(float3 wp) { if (fogc.w < 0.5) return 1;\n"
    "  float3 cam = vfb.yzw; float d = length(wp - cam);\n"
    "  if (fogp.z < 0.5) return d < fogp.x ? 1 : (d > fogp.y ? 0 : 1 - (d - fogp.x) / max(fogp.y - fogp.x, 0.001));\n"
    "  float rng = vfa.y != vfa.x ? 1 / (vfa.y - vfa.x) : 0; float vs = vfa.w - vfa.z; float den = vfb.x;\n"
    "  float em = vfmode(cam.y); float eye = em == 2 ? vfval(cam.y) : (em == 1 ? vfa.w : vfa.z);\n"
    "  float pm = vfmode(wp.y); float f;\n"
    "  if (em == pm) { f = pm == 2 ? d * ((wp.y - vfa.x) * rng * vs + eye + vfa.z) * den : d * eye * 2 * den; }\n"
    "  else { float t = wp.y != cam.y ? (vfa.y - cam.y) / (wp.y - cam.y) : 0;\n"
    "    float3 hit = float3((wp.x - cam.x) * t + cam.x, vfa.y, (wp.z - cam.z) * t + cam.z);\n"
    "    f = em == 1 ? length(hit - wp) * (vfval(wp.y) + vfa.w) * den + length(cam - hit) * vfa.w * 2 * den\n"
    "               : length(cam - hit) * (vfval(cam.y) + vfa.w) * den + length(hit - wp) * vfa.w * 2 * den; }\n"
    "  f = clamp(f, 0, fogp.w); return (255 - f) / 255; }\n"
    "float3 fogit(float3 o, float3 wp) { return fogc.w < 0.5 ? o : lerp(fogc.rgb, o, fogf(wp)); }\n"
    /* normal maps (avp2m_normals, strength in lmscale.w): the tangent frame from screen-space derivatives
       (no tangents in the vertex data), the map's xy scaled by the strength */
    "float3 gN(float3 wp) { return normalize(cross(ddx(wp), ddy(wp))); }\n"
    /* models carry their smooth normal (octahedral) in the second coordinates: shading against it, not the
       flat triangle, keeps faces round; turned to face the same side as the triangle */
    "float3 mN(VO i) { float3 g = gN(i.wp); if (msp.w < 0.5) return g;\n"
    "  float3 za = normalize(cross(mcr.xyz, mcu.xyz)); if (dot(za, mcam.xyz - i.wp) < 0) za = -za;\n"
    "  float3 n = normalize(i.luv.x * mcr.xyz + i.luv.y * mcu.xyz + sqrt(saturate(1 - dot(i.luv, i.luv))) * za);\n"
    "  if (dot(g, mcam.xyz - i.wp) < 0) g = -g;\n"
    /* a smooth normal turned away from the visible side is mirrored back across the surface: continuous at
       the edge, so no triangle-shaped dark patches where it crosses over (a sign flip there jumped) */
    "  float d = dot(n, g); return d < 0 ? normalize(n - 2 * d * g) : n; }\n"
    "float metalof(float3 alb) { float mx = max(alb.r, max(alb.g, alb.b)), mn = min(alb.r, min(alb.g, alb.b));\n"
    "  return saturate(1 - (mx - mn) / max(mx, 0.05) * 3.5) * saturate((dot(alb, 0.333) - 0.18) * 4); }\n"
    /* metal (predator armour and mask, marine gear) gets a smoother surface than skin: a quarter of the relief;
       aliens 1.75 times as much as other surfaces */
    /* humans (4): cloth and skin as matte as the level's surfaces, a softer relief so fabric doesn't crinkle
       like plastic; bare metal a little smoother still */
    "float bumpk(float3 alb) { return (msp.z > 3.5 ? 0.6 - 0.3 * metalof(alb) : msp.z > 2.5 ? lerp(0.45, 1.1, saturate((0.32 - dot(alb, 0.333)) * 5)) : msp.z > 1.5 ? 1 - 0.75 * metalof(alb) : (msp.z > 0.5 ? 1.75 : 1)) * (mcam.w > 0 ? mcam.w : 1); }\n"
    "float3 bumpNk(float3 N, float3 wp, float2 uv, float k) { if (lmscale.w <= 0) return N;\n"
    "  float2 mxy = nm.Sample(s, uv).xy * 2 - 1; float3 m = float3(mxy * lmscale.w * k, sqrt(saturate(1 - dot(mxy, mxy))));\n"
    "  float3 dp1 = ddx(wp), dp2 = ddy(wp); float2 du1 = ddx(uv), du2 = ddy(uv);\n"
    "  float3 a = cross(dp2, N), b = cross(N, dp1); float3 T = a * du1.x + b * du2.x; float3 B = a * du1.y + b * du2.y;\n"
    "  float im = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-20));\n"
    "  return normalize(T * im * m.x + B * im * m.y + N * max(m.z, 0.05)); }\n"
    "float3 bumpN(float3 N, float3 wp, float2 uv) { return bumpNk(N, wp, uv, 1); }\n"
    /* baked light has no direction: take it from where the lightmap (or vertex light) gets brighter
       across the surface, and shade the bumped normal against that, relative to the flat surface */
    /* light direction for baked light: models bring theirs (mld); lightmapped surfaces take it from the
       lightmap's slope, read one lightmap texel to each side and turned into a world direction; vertex-lit
       ones from the screen-space slope of their light. The slope relative to the brightness tilts the
       light from straight-on toward where it gets brighter. */
    "float3 sgrad(float3 N, float3 wp, float dfx, float dfy) { float3 dp1 = ddx(wp), dp2 = ddy(wp);\n"
    "  float3 a = cross(dp2, N), b = cross(N, dp1); float det = dot(dp1, a);\n"
    "  return abs(det) > 1e-12 ? (a * dfx + b * dfy) / det : float3(0, 0, 0); }\n"
    "float lml(float2 uv) { return dot(lm.Sample(sl, uv).rgb, 0.333); }\n"
    "float3 lmgrad(float3 N, float3 wp, float2 luv) { uint lw, lh; lm.GetDimensions(lw, lh);\n"
    "  float2 e = float2(1.0 / max(lw, 1), 1.0 / max(lh, 1));\n"
    "  float fu = (lml(luv + float2(e.x, 0)) - lml(luv - float2(e.x, 0))) / (2 * e.x);\n"
    "  float fv = (lml(luv + float2(0, e.y)) - lml(luv - float2(0, e.y))) / (2 * e.y);\n"
    "  return fu * sgrad(N, wp, ddx(luv.x), ddy(luv.x)) + fv * sgrad(N, wp, ddx(luv.y), ddy(luv.y)); }\n"
    "float bumpg(float3 N, float3 Nb, float3 g, float lum) { if (lmscale.w <= 0) return 1;\n"
    "  if (mld.w > 0.001) { float3 L = mld.xyz;\n"
    /* the change in the light's share, added to the vertex light the engine gave the surface: where the
       surface turns away from the light (the terminator) a ratio of the two exploded (up to x2), and on faces
       lit from the side whole triangles went cream white, edged by the per-triangle tangent frame. A plain
       ratio also went black where both face away. In lit areas this matches the ratio closely. */
    "    return clamp(lerp(saturate(dot(Nb, N) * 1.15), 1 + (saturate(dot(Nb, L)) - saturate(dot(N, L))) * 0.8, mld.w), 0.3, 1.5); }\n"
    "  float gl = length(g); float tilt = saturate(gl / max(lum, 0.02) * 48);\n"
    "  float3 L = normalize(N + (gl > 1e-7 ? g / gl * tilt * 1.5 : float3(0, 0, 0)));\n"
    "  return clamp(saturate(dot(Nb, L)) / max(dot(N, L), 0.25), 0, 2); }\n"
    "float3 dyn(float3 wp, float3 nn) { float3 l = 0; int n = (int)dlc.x; if (n <= 0) return l;\n"
    "  for (int k = 0; k < n; k++) { float3 d = dlp[k].xyz - wp; float dist = length(d) + 1e-4;\n"
    "    float att = saturate(1 - dist / dlp[k].w); float ndl = saturate(dot(nn, d / dist));\n"
    "    l += dlcol[k].rgb * att * ndl; }\n"
    "  return l * dlc.y; }\n"
    "float3 dyns(float3 wp) { float3 l = 0; int n = (int)dlc.x; if (n <= 0) return l;\n"
    "  for (int k = 0; k < n; k++) { float3 d = dlp[k].xyz - wp;\n"
    "    float att = saturate((1 - dot(d, d) / (dlp[k].w * dlp[k].w)) * dlc.w);\n"
    "    l += (2 * dlcol[k].rgb - 1) * att; }\n"
    "  return l * dlc.y; }\n"
    "float3 wlight(VO i, float3 N, float3 Nb) { if (wcol.w > 0.5) return 1;\n"
    "  float3 base = i.c.a > 0.5 ? lm.Sample(sl, i.luv).rgb * i.c.a : i.c.rgb;\n"
    "  float lum = dot(base, 0.333);\n"
    "  float3 g = i.c.a > 0.5 ? lmgrad(N, i.wp, i.luv) * i.c.a : sgrad(N, i.wp, ddx(lum), ddy(lum));\n"
    "  float bf = bumpg(N, Nb, g, lum);\n"
    "  if (dlc.z > 0) { float3 D = dyns(i.wp);\n"
    "    return (i.c.a > 0.5 ? saturate(base * bf + D) * lmscale.x : saturate(base * bf + D * dlc.z)) * wcol.rgb; }\n"
    "  return ((i.c.a > 0.5 ? base * lmscale.x : base) * bf + dyn(i.wp, Nb)) * wcol.rgb; }\n"
    "VO vs(VI i) { VO o; float4 p = float4(i.p, 1);\n"
    "  float3 wp = float3(dot(w0, p), dot(w1, p), dot(w2, p));\n"
    "  o.p = mul(float4(wp, 1), vp); o.uv = i.uv; o.luv = i.luv; o.c = i.c; o.wp = wp + voff.xyz; return o; }\n"
    /* wet sheen (avp2m_gloss): a highlight from the model's main light plus a rim at grazing angles, for
       glossy skins (aliens, predators); msp.x strength, msp.y sharpness, mcam the camera */
    /* msp.z 1: one wet material (aliens). 2: predators, metal and skin told apart per pixel by colour:
       grey and fairly bright is armour (sharp highlight tinted by the metal), coloured is skin (soft sheen) */
    "float3 sheen(float3 mN0, float3 Nb, float3 wp, float3 lit, float3 alb) { if (msp.x <= 0) return float3(0, 0, 0);\n"
    "  float3 V = normalize(mcam.xyz - wp); float3 L = mld.w > 0.001 ? mld.xyz : V; float3 H = normalize(L + V);\n"
    "  float dl = mld.w > 0.001 ? 1.6 : 0.5; float nh = saturate(dot(Nb, H)); float fr = pow(1 - saturate(dot(Nb, V)), 4);\n"
    "  float3 tint = lit * 0.7 + 0.3 * dot(lit, 0.333);\n"
    /* humans: no sheen on cloth or skin and no rim (the level's surfaces have none, and it read as plastic);
       only clearly metallic pixels (grey, fairly bright) get a small highlight from a real light */
    "  if (msp.z > 3.5) { float mt = metalof(alb); mt *= mt;\n"
    "    return pow(nh, msp.y) * (mld.w > 0.001 ? 0.35 : 0) * mt * msp.x * lerp(float3(1, 1, 1), alb / max(dot(alb, 0.333), 0.05), 0.5) * tint; }\n"
    /* aliens: the highlight off a half-bumped normal and sharper, so a smooth dome breaks into wet streaks
       along the ridges instead of one broad plastic shine or sparkle; little sheen with no real light */
    "  if (msp.z < 1.5) { float nh2 = saturate(dot(normalize(Nb + mN0), H));\n"
    "    return (pow(nh2, msp.y * 1.5) * (mld.w > 0.001 ? 1.3 : 0.2) + fr * 0.18) * msp.x * dot(tint, 0.333); }\n"
    /* 3: predaliens, dark carapace (dome, plates, tail) wet and glossy as the aliens, pale skin a soft satin */
    "  if (msp.z > 2.5) { float nh2 = saturate(dot(normalize(Nb + mN0), H)); float dk = saturate((0.32 - dot(alb, 0.333)) * 5);\n"
    "    float wet = pow(nh2, msp.y * 1.5) * (mld.w > 0.001 ? 1.3 : 0.2) + fr * 0.18;\n"
    "    float sat = pow(nh, 14) * (mld.w > 0.001 ? 0.5 : 0.1) + fr * 0.12;\n"
    "    return lerp(sat, wet, dk) * msp.x * dot(tint, 0.333); }\n"
    "  float mx = max(alb.r, max(alb.g, alb.b)), mn = min(alb.r, min(alb.g, alb.b)), lu = dot(alb, 0.333);\n"
    "  float metal = metalof(alb);\n"
    "  float3 m = pow(nh, 72) * dl * 2.2 * lerp(float3(1, 1, 1), alb / max(lu, 0.05), 0.6) + fr * 0.25;\n"
    "  float3 k = (pow(nh, 18) * dl * 0.45 + fr * 0.2).xxx;\n"
    "  return lerp(k, m, metal) * msp.x * tint; }\n"
    "float4 shade(VO i, float4 c) {\n"
    "  float3 lmc = lm.Sample(sl, i.luv).rgb * lmscale.x * i.c.a;\n"
    "  float3 N = mN(i), Nb = bumpNk(N, i.wp, i.uv, bumpk(c.rgb)); float3 l = wlight(i, N, Nb);\n"
    "  if (sunc.w > 0.5 && i.c.a < 0.5) l += sunc.rgb * saturate(dot(Nb, sund.xyz));\n"
    "  if (lmscale.y > 3.5) return float4(lerp(dot(c.rgb, 0.33).xxx, i.c.a > 0.5 ? float3(1,0.2,0.2) : float3(0.2,1,0.2), 0.5), 1);\n"
    "  if (lmscale.y > 2.5) return float4(lmc, 1);\n"
    "  if (lmscale.y > 1.5) return float4(i.c.rgb, 1);\n"
    "  if (lmscale.y > 0.5) return float4(saturate(l), 1);\n"
    "  float3 o = c.rgb * l + sheen(N, Nb, i.wp, l, c.rgb); return float4(post(fogit(lmscale.z > 0.5 ? o : saturate(o), i.wp)), 1); }\n"
    "float4 ps(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); clip(c.a - 0.5); return shade(i, c); }\n"
    "float4 ps_nc(VO i) : SV_Target { return shade(i, t.Sample(s, i.uv)); }\n"
    "float4 ps_fb(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); float4 o = shade(i, c);\n"
    "  float3 N = gN(i.wp), Nb = bumpN(N, i.wp, i.uv); float3 l = wlight(i, N, Nb); if (sunc.w > 0.5 && i.c.a < 0.5) l += sunc.rgb * saturate(dot(Nb, sund.xyz));\n"
    "  float3 b = c.rgb * l; b = lmscale.z > 0.5 ? b : saturate(b);\n"
    "  return lmscale.y > 0.5 ? o : float4(post(fogit(lerp(b, c.rgb, c.a), i.wp)), 1); }\n"
    "float4 ps_ms(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); clip(i.c.a > 125.5 / 255.0 ? 1.0 : c.a - i.c.a * (255.0 / 125.0) - 0.002); return shade(i, c); }\n"
    "float4 ps_mse(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); clip(i.c.a > 125.5 / 255.0 ? 1.0 : c.a - i.c.a * (255.0 / 125.0) - 0.002);\n"
    "  float4 o = shade(i, c); float3 e = lm.Sample(sl, i.luv).rgb;\n"
    "  return float4(lmscale.z > 0.5 ? max(o.rgb + e - 0.5, 0) : saturate(o.rgb + e - 0.5), 1); }\n"
    "float4 ps_wt(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); if (wf.x < 0.5) c.a = 1; clip(c.a - 0.004);\n"
    "  float3 lmc = lm.Sample(sl, i.luv).rgb * lmscale.x * i.c.a;\n"
    "  float3 N = gN(i.wp), Nb = bumpN(N, i.wp, i.uv); float3 l = wlight(i, N, Nb);\n"
    "  if (sunc.w > 0.5 && i.c.a < 0.5) l += sunc.rgb * saturate(dot(Nb, sund.xyz));\n"
    "  float3 o = c.rgb * l * wt.rgb; o = lmscale.z > 0.5 ? o : saturate(o);\n"
    "  return wf.y > 0.5 ? float4(o * c.a * wt.a * fogf(i.wp) * lsc.rgb, 1) : float4(post(fogit(o, i.wp)), c.a * wt.a); }\n"
    "float4 ps_spr(VO i) : SV_Target { float4 o = t.Sample(s, i.uv) * i.c;\n"
    /* wt: rgb a light source's gain, a the sprites' colour (avp2m_sprsat) */
    "  o.rgb = max(lerp(dot(o.rgb, float3(0.2126, 0.7152, 0.0722)).xxx, o.rgb, wt.a), 0) * wt.rgb;\n"
    "  if (wf.w > 0.5 && fogc.w > 0.5) { float3 fc = wf.z > 1.5 ? float3(1, 1, 1) : (wf.z > 0.5 ? float3(0, 0, 0) : fogc.rgb);\n"
    "    o.rgb = lerp(fc, o.rgb, fogf(i.wp)); }\n"
    "  if (wf.w > 0.5) o.rgb = wf.z > 1.5 ? o.rgb : (wf.z > 0.5 ? o.rgb * lsc.rgb : post(o.rgb));\n"
    "  return o; }\n"
    /* humans (avp2m_humangrade, in mcu.w): a low-key film look, as the marines in the films: colours pulled a
       quarter of the way to grey, a little cooler, highlights eased and the whole a touch darker */
    "float3 hgrade(float3 o) { float g = mcu.w; if (g <= 0) return o; float l = dot(o, float3(0.3, 0.59, 0.11));\n"
    "  float3 d = lerp(l.xxx, o, 0.72) * float3(0.95, 0.99, 1.04); d = d / (1 + d * 0.35) * 1.2; d *= 0.9;\n"
    "  return lerp(o, d, g); }\n"
    "float4 ps_mdl(VO i) : SV_Target { float4 c = t.Sample(s, i.uv); float3 N = mN(i);\n"
    "  float ml = dot(i.c.rgb, 0.333); float3 Nb = bumpNk(N, i.wp, i.uv, bumpk(c.rgb));\n"
    "  float3 o = hgrade(c.rgb * i.c.rgb * bumpg(N, Nb, sgrad(N, i.wp, ddx(ml), ddy(ml)), ml)) + sheen(N, Nb, i.wp, i.c.rgb, c.rgb) * c.a;\n"
    "  if (mcu.w < 0) o *= -mcu.w;\n"
    "  return float4(post(fogit(lmscale.z > 0.5 ? o : saturate(o), i.wp)), c.a * i.c.a); }\n";

static const char k_hlsl[] =
    "cbuffer C : register(b0) { float4 xf; };\n"
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct VI { float2 p : POSITION; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "VO vs(VI i) { VO o; o.p = float4(i.p * xf.xy + xf.zw, 0, 1); o.uv = i.uv; o.c = i.c; return o; }\n"
    "float4 ps(VO i) : SV_Target { return t.Sample(s, i.uv) * i.c; }\n";

typedef HRESULT (WINAPI *PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *,
                                         ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT,
                                         ID3DBlob **, ID3DBlob **);

static int create_shaders(void)
{
    static HMODULE comp;
    PFN_D3DCompile compile;
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    D3D11_INPUT_ELEMENT_DESC il[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    HRESULT hr;

    if (!comp) comp = LoadLibraryA("d3dcompiler_47.dll");
    if (!comp) { rlog("ERROR: d3dcompiler_47.dll not found"); return 0; }
    compile = (PFN_D3DCompile)(void *)GetProcAddress(comp, "D3DCompile");
    if (!compile) return 0;

    hr = compile(k_hlsl, sizeof(k_hlsl) - 1, "avp2m", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &err);
    if (FAILED(hr)) { rlog("VS compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0; }
    hr = compile(k_hlsl, sizeof(k_hlsl) - 1, "avp2m", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &err);
    if (FAILED(hr)) { rlog("PS compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0; }

    hr = ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_vs);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_ps);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateInputLayout(g_dev, il, 3, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &g_layout);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    if (FAILED(hr)) return 0;

    {
        D3D11_INPUT_ELEMENT_DESC il3[4] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        vsb = psb = err = NULL;
        hr = compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &err);
        if (SUCCEEDED(hr)) hr = compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &err);
        if (FAILED(hr)) { rlog("3D shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0; }
        hr = ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_vs3d);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_ps3d);
        if (SUCCEEDED(hr)) {
            ID3DBlob *sb = NULL;
            hr = compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_spr", "ps_4_0", 0, 0, &sb, &err);
            if (SUCCEEDED(hr)) {
                hr = ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_spr);
                ID3D10Blob_Release(sb);
            } else {
                rlog("sprite shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_nc", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_nc);
                ID3D10Blob_Release(sb);
            } else {
                rlog("no-cut world shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_fb", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_fb);
                ID3D10Blob_Release(sb);
            } else {
                rlog("fullbright world shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_wt", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_wt);
                ID3D10Blob_Release(sb);
            } else {
                rlog("translucent world shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_ms", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_ms);
                ID3D10Blob_Release(sb);
            } else {
                rlog("solid model shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_mse", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_mse);
                ID3D10Blob_Release(sb);
            } else {
                rlog("environment-mapped model shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            sb = NULL;
            if (SUCCEEDED(compile(k_hlsl3d, sizeof(k_hlsl3d) - 1, "avp2m3d", NULL, NULL, "ps_mdl", "ps_4_0", 0, 0, &sb, &err))) {
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sb), ID3D10Blob_GetBufferSize(sb), NULL, &g_ps_mdl);
                ID3D10Blob_Release(sb);
            } else {
                rlog("translucent model shader compile failed: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
        }
        if (SUCCEEDED(hr)) {
            ID3DBlob *tv = NULL, *tp = NULL;
            if (SUCCEEDED(compile(k_hlsl_tm, sizeof(k_hlsl_tm) - 1, "avp2mtm", NULL, NULL, "vs", "vs_4_0", 0, 0, &tv, &err)) &&
                SUCCEEDED(compile(k_hlsl_tm, sizeof(k_hlsl_tm) - 1, "avp2mtm", NULL, NULL, "ps", "ps_4_0", 0, 0, &tp, &err))) {
                ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(tv), ID3D10Blob_GetBufferSize(tv), NULL, &g_vs_fs);
                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(tp), ID3D10Blob_GetBufferSize(tp), NULL, &g_ps_tonemap);
                {
                    ID3DBlob *b2 = NULL, *e2 = NULL;
                    if (SUCCEEDED(compile(k_hlsl_tm, sizeof(k_hlsl_tm) - 1, "avp2mtm", NULL, NULL, "ps_x", "ps_4_0", 0, 0, &b2, &e2))) {
                        ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), NULL, &g_ps_tm_x);
                        ID3D10Blob_Release(b2);
                    } else rlog("HDR output: highlight shader failed: %s", e2 ? (char *)ID3D10Blob_GetBufferPointer(e2) : "?");
                    if (e2) { ID3D10Blob_Release(e2); e2 = NULL; }
                    if (SUCCEEDED(compile(k_hlsl_tm, sizeof(k_hlsl_tm) - 1, "avp2mtm", NULL, NULL, "ps_hdr", "ps_4_0", 0, 0, &b2, &e2))) {
                        ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), NULL, &g_ps_hdrout);
                        ID3D10Blob_Release(b2);
                    } else rlog("HDR output: final pass shader failed: %s", e2 ? (char *)ID3D10Blob_GetBufferPointer(e2) : "?");
                    if (e2) { ID3D10Blob_Release(e2); e2 = NULL; }
                    {
                        static const char *const ent[3] = { "ps_pre", "ps_down", "ps_up" };
                        ID3D11PixelShader **dst[3] = { &g_ps_bl_pre, &g_ps_bl_down, &g_ps_bl_up };
                        int k;
                        for (k = 0; k < 3; k++) {
                            if (SUCCEEDED(compile(k_hlsl_bloom, sizeof(k_hlsl_bloom) - 1, "avp2mbloom", NULL, NULL, ent[k], "ps_4_0", 0, 0, &b2, &e2))) {
                                ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), NULL, dst[k]);
                                ID3D10Blob_Release(b2);
                            } else rlog("glow shader %s failed: %s", ent[k], e2 ? (char *)ID3D10Blob_GetBufferPointer(e2) : "?");
                            if (e2) { ID3D10Blob_Release(e2); e2 = NULL; }
                        }
                    }
                }
            } else {
                rlog("tone map shader compile failed: %s (HDR unavailable)", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
            }
            if (tv) ID3D10Blob_Release(tv);
            if (tp) ID3D10Blob_Release(tp);
        }
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(g_dev, il3, 4, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &g_layout3d);
        ID3D10Blob_Release(vsb);
        ID3D10Blob_Release(psb);
        if (SUCCEEDED(hr) && g_fl >= D3D_FEATURE_LEVEL_11_0) {   /* model smoothing needs hull and domain shaders */
            D3D11_INPUT_ELEMENT_DESC ilp[5] = {
                { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 2, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            };
            ID3DBlob *pv = NULL, *ph = NULL, *pd = NULL;
            HRESULT h2 = compile(k_hlsl_pn, sizeof(k_hlsl_pn) - 1, "avp2mpn", NULL, NULL, "vs_pn", "vs_5_0", 0, 0, &pv, &err);
            if (SUCCEEDED(h2)) h2 = compile(k_hlsl_pn, sizeof(k_hlsl_pn) - 1, "avp2mpn", NULL, NULL, "hs_pn", "hs_5_0", 0, 0, &ph, &err);
            if (SUCCEEDED(h2)) h2 = compile(k_hlsl_pn, sizeof(k_hlsl_pn) - 1, "avp2mpn", NULL, NULL, "ds_pn", "ds_5_0", 0, 0, &pd, &err);
            if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(pv), ID3D10Blob_GetBufferSize(pv), NULL, &g_vs_pn);
            if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateHullShader(g_dev, ID3D10Blob_GetBufferPointer(ph), ID3D10Blob_GetBufferSize(ph), NULL, &g_hs_pn);
            if (SUCCEEDED(h2)) {
                ID3DBlob *pc = NULL;
                if (SUCCEEDED(compile(k_hlsl_pn, sizeof(k_hlsl_pn) - 1, "avp2mpn", NULL, NULL, "hs_pn_ccw", "hs_5_0", 0, 0, &pc, &err))) {
                    ID3D11Device_CreateHullShader(g_dev, ID3D10Blob_GetBufferPointer(pc), ID3D10Blob_GetBufferSize(pc), NULL, &g_hs_pn_ccw);
                    ID3D10Blob_Release(pc);
                }
            }
            if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateDomainShader(g_dev, ID3D10Blob_GetBufferPointer(pd), ID3D10Blob_GetBufferSize(pd), NULL, &g_ds_pn);
            if (SUCCEEDED(h2)) h2 = ID3D11Device_CreateInputLayout(g_dev, ilp, 5, ID3D10Blob_GetBufferPointer(pv), ID3D10Blob_GetBufferSize(pv), &g_layout_pn);
            if (FAILED(h2)) {
                rlog("model smoothing shaders failed (%08lX): %s", (unsigned long)h2, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
                if (g_vs_pn) { ID3D11VertexShader_Release(g_vs_pn); g_vs_pn = NULL; }
                if (g_hs_pn) { ID3D11HullShader_Release(g_hs_pn); g_hs_pn = NULL; }
                if (g_ds_pn) { ID3D11DomainShader_Release(g_ds_pn); g_ds_pn = NULL; }
                if (g_layout_pn) { ID3D11InputLayout_Release(g_layout_pn); g_layout_pn = NULL; }
            } else {
                rlog("model smoothing ready (PN triangles, avp2m_smooth)");
            }
            if (pv) ID3D10Blob_Release(pv);
            if (ph) ID3D10Blob_Release(ph);
            if (pd) ID3D10Blob_Release(pd);
        }
    }
    return SUCCEEDED(hr);
}

/* ------------------------------------------------------------------ */
/* Device objects                                                       */
/* ------------------------------------------------------------------ */
#define SAFE_RELEASE(p, kind) do { if (p) { kind##_Release(p); (p) = NULL; } } while (0)

static void make_blend(int mode, D3D11_BLEND src, D3D11_BLEND dst, BOOL enable)
{
    D3D11_BLEND_DESC d;
    memset(&d, 0, sizeof d);
    d.RenderTarget[0].BlendEnable = enable;
    d.RenderTarget[0].SrcBlend = src;
    d.RenderTarget[0].DestBlend = dst;
    d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(g_dev, &d, &g_blend[mode]);
}

static int create_objects(void)
{
    D3D11_BUFFER_DESC bd;
    D3D11_SAMPLER_DESC sd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA init;
    uint32_t white = 0xFFFFFFFFu;

    if (!create_shaders()) return 0;

    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof(Vertex) * 6 * MAX_QUADS_PER_BATCH;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_vb))) return 0;

    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb))) return 0;

    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 96;               /* float4x4 vp + float4 lmscale + float4 voff (camera-relative positions' offset) */
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb3d))) return 0;
    bd.ByteWidth = 80;   /* 3 rows, translucent tint (object colour, alpha), flags (texture alpha, additive) */
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cbw))) return 0;
    bd.ByteWidth = 16 + 32 * 16 + 32 + 64 + 48;   /* dynamic lights: count/scale, 16 positions+radius, 16 colours; sun dir, colour; fog */
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cbdl))) return 0;
    bd.ByteWidth = 32;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb_tm);
    bd.ByteWidth = 16;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb_bl);
    bd.ByteWidth = 32;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb_hdr);
    bd.ByteWidth = 96;   /* mld, msp, mcam, camera right, camera up, extra (x: smoothing of this skin) */
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cbml);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof(WVertex) * 6 * MAX_SPRITES;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_spr_vb))) return 0;
    bd.ByteWidth = 4 * 6 * MAX_SPRITES;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_spr_cvb))) return 0;
    bd.ByteWidth = sizeof(WVertex) * MAX_MODEL_VERTS;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_mdl_vb))) return 0;
    bd.ByteWidth = 4 * MAX_MODEL_VERTS;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_mdl_cvb))) return 0;
    bd.ByteWidth = 12 * MAX_MODEL_VERTS;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_mdl_nvb);
    bd.ByteWidth = 32;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cbpn);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    {
        D3D11_DEPTH_STENCIL_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_ds_on);
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_ds_test);
        dd.DepthEnable = FALSE;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_ds_off);
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        dd.StencilEnable = TRUE;
        dd.StencilReadMask = dd.StencilWriteMask = 0xFF;
        dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
        dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
        dd.FrontFace.StencilFailOp = dd.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
        dd.BackFace = dd.FrontFace;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_ds_st);
        dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        dd.FrontFace.StencilFunc = D3D11_COMPARISON_EQUAL;
        dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
        dd.BackFace = dd.FrontFace;
        ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_ds_portal2);
    }

    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(g_dev, &sd, &g_samp_point);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    ID3D11Device_CreateSamplerState(g_dev, &sd, &g_samp_linear);
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ID3D11Device_CreateSamplerState(g_dev, &sd, &g_samp_wrap);

    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = FALSE;
    rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_rast);
    rd.CullMode = D3D11_CULL_BACK;
    rd.FrontCounterClockwise = FALSE; ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_rast_cull[0]);   /* culls CCW (stock D3DCULL_CCW) */
    rd.FrontCounterClockwise = TRUE;  ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_rast_cull[1]);   /* culls CW */
    rd.CullMode = D3D11_CULL_NONE;
    rd.FrontCounterClockwise = FALSE;

    /* Blend modes, matching the stock renderer's SetOptimized2DBlend. */
    make_blend(OPT2D_ALPHA,     D3D11_BLEND_SRC_ALPHA,  D3D11_BLEND_INV_SRC_ALPHA, TRUE);
    make_blend(OPT2D_SOLID,     D3D11_BLEND_ONE,        D3D11_BLEND_ZERO,          FALSE);
    make_blend(OPT2D_ADD,       D3D11_BLEND_ONE,        D3D11_BLEND_ONE,           TRUE);
    make_blend(OPT2D_MULTIPLY,  D3D11_BLEND_DEST_COLOR, D3D11_BLEND_ZERO,          TRUE);
    make_blend(OPT2D_MULTIPLY2, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_SRC_COLOR,     TRUE);
    make_blend(OPT2D_MASK,      D3D11_BLEND_ZERO,       D3D11_BLEND_INV_SRC_COLOR, TRUE);
    make_blend(OPT2D_MASKADD,   D3D11_BLEND_ONE,        D3D11_BLEND_INV_SRC_COLOR, TRUE);
    {
        D3D11_BLEND_DESC d;
        memset(&d, 0, sizeof d);
        d.RenderTarget[0].BlendEnable = TRUE;
        d.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR;
        d.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
        d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11Device_CreateBlendState(g_dev, &d, &g_blend_invert);
        d.RenderTarget[0].BlendEnable = FALSE;
        d.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
        d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].RenderTargetWriteMask = 0;
        ID3D11Device_CreateBlendState(g_dev, &d, &g_blend_nocolor);
    }

    memset(&td, 0, sizeof td);
    td.Width = td.Height = 1;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    init.pSysMem = &white;
    init.SysMemPitch = 4;
    init.SysMemSlicePitch = 4;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_white_tex))) return 0;
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_white_tex, NULL, &g_white_srv);
    {
        static const uint32_t flatn = 0xFF8080FFu;   /* BGRA bytes FF 80 80 FF: B (z) 255, G (y) 128, R (x) 128 */
        init.pSysMem = &flatn;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_flatn_tex)))
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_flatn_tex, NULL, &g_flatn_srv);
    }
    return 1;
}

static int create_game_target(void)
{
    D3D11_TEXTURE2D_DESC td;
    g_tw = g_w;
    if (g_widescreen && g_bb_w && g_bb_h && (uint64_t)g_bb_w * g_h > (uint64_t)g_bb_h * g_w + g_bb_h) {
        g_tw = (uint32_t)((double)g_h * g_bb_w / g_bb_h + 0.5) & ~1u;
        if (g_tw > 8192) g_tw = 8192;
        if (g_tw < g_w) g_tw = g_w;
    }
    g_xoff = (g_tw - g_w) / 2;
    memset(&td, 0, sizeof td);
    td.Width = g_tw;
    td.Height = g_h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_rt_tex))) return 0;
    if (g_tw != g_w) rlog("widescreen: game target %lux%lu, 4:3 area at x %lu", (unsigned long)g_tw, (unsigned long)g_h, (unsigned long)g_xoff);
    ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_rt_tex, NULL, &g_rt_rtv);
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_rt_tex, NULL, &g_rt_srv);
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_hdr_tex))) {
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_hdr_tex, NULL, &g_hdr_rtv);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_hdr_tex, NULL, &g_hdr_srv);
    }
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_depth_tex)))
        ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource *)g_depth_tex, NULL, &g_dsv);
    return g_rt_rtv && g_rt_srv && g_dsv;
}

static void tg_get(GameTargets *t)
{
    t->rt = g_rt_tex; t->hdr = g_hdr_tex; t->depth = g_depth_tex; t->rtv = g_rt_rtv; t->hrtv = g_hdr_rtv;
    t->srv = g_rt_srv; t->hsrv = g_hdr_srv; t->dsv = g_dsv;
}

static void tg_set(const GameTargets *t)
{
    g_rt_tex = t->rt; g_hdr_tex = t->hdr; g_depth_tex = t->depth; g_rt_rtv = t->rtv; g_hdr_rtv = t->hrtv;
    g_rt_srv = t->srv; g_hdr_srv = t->hsrv; g_dsv = t->dsv;
}

static void tg_release(GameTargets *t)
{
    if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
    if (t->hsrv) ID3D11ShaderResourceView_Release(t->hsrv);
    if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
    if (t->hrtv) ID3D11RenderTargetView_Release(t->hrtv);
    if (t->dsv) ID3D11DepthStencilView_Release(t->dsv);
    if (t->rt) ID3D11Texture2D_Release(t->rt);
    if (t->hdr) ID3D11Texture2D_Release(t->hdr);
    if (t->depth) ID3D11Texture2D_Release(t->depth);
    memset(t, 0, sizeof *t);
}

/* Switch between the game targets and the menu page targets (made on first use, remade if the scale
   changes); 0 if the page can't be had. */
static int pg_select(int on)
{
    if (!on) {
        if (g_pg_on) { tg_set(&g_tg_main); g_pg_on = 0; }
        return 1;
    }
    if (!g_pg_on) tg_get(&g_tg_main);
    {
        float sx = (float)g_bb_w / 640.0f, sy = (float)g_bb_h / 480.0f, k = sx < sy ? sx : sy;
        uint32_t w = (uint32_t)(640.0f * k + 0.5f), h = (uint32_t)(480.0f * k + 0.5f);
        if (!g_tg_page.rt || w != g_pg_w || h != g_pg_h) {
            D3D11_TEXTURE2D_DESC td;
            tg_release(&g_tg_page);
            memset(&td, 0, sizeof td);
            td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = 1; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_tg_page.rt))) {
                ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_tg_page.rt, NULL, &g_tg_page.rtv);
                ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_tg_page.rt, NULL, &g_tg_page.srv);
            }
            if (g_tg_main.hdr) {
                td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_tg_page.hdr))) {
                    ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_tg_page.hdr, NULL, &g_tg_page.hrtv);
                    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_tg_page.hdr, NULL, &g_tg_page.hsrv);
                }
            }
            td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_tg_page.depth)))
                ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource *)g_tg_page.depth, NULL, &g_tg_page.dsv);
            if (!g_tg_page.rtv || !g_tg_page.srv || !g_tg_page.dsv) {
                tg_release(&g_tg_page);
                if (g_pg_on) { tg_set(&g_tg_main); g_pg_on = 0; }
                return 0;
            }
            g_pg_w = w; g_pg_h = h;
            rlog("menu page at screen resolution: %lux%lu (x%d.%02d)", (unsigned long)w, (unsigned long)h, (int)k, (int)(k * 100) % 100);
        }
        g_pg_k = k;
    }
    g_pg_x0 = (float)g_xoff + (float)((g_w - 640) / 2);
    g_pg_y0 = (float)((g_h - 480) / 2);
    tg_set(&g_tg_page);
    g_pg_on = 1;
    return 1;
}

/* A viewport in game target pixels, onto the page target */
static void pg_map(D3D11_VIEWPORT *v)
{
    if (!g_pg_on) return;
    v->TopLeftX = (v->TopLeftX - g_pg_x0) * g_pg_k;
    v->TopLeftY = (v->TopLeftY - g_pg_y0) * g_pg_k;
    v->Width *= g_pg_k;
    v->Height *= g_pg_k;
}

static void bloom_release(void)
{
    int k;
    for (k = 0; k < BLOOM_LEVELS; k++) {
        SAFE_RELEASE(g_bl_rtv[k], ID3D11RenderTargetView);
        SAFE_RELEASE(g_bl_srv[k], ID3D11ShaderResourceView);
        SAFE_RELEASE(g_bl_tex[k], ID3D11Texture2D);
    }
    g_bl_n = 0;
    g_bl_srcw = g_bl_srch = 0;
}

/* builds the glow chain from the scene target (sw x sh); returns the finished half size glow or NULL */
static ID3D11ShaderResourceView *bloom_run(ID3D11ShaderResourceView *src, uint32_t sw, uint32_t sh)
{
    D3D11_VIEWPORT keep, v;
    UINT nv = 1;
    ID3D11ShaderResourceView *none = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    float bf[4] = { 0, 0, 0, 0 };
    int k;
    if (!g_ps_bl_pre || !g_ps_bl_down || !g_ps_bl_up || !g_cb_bl || !g_vs_fs || sw < 32 || sh < 32) return NULL;
    if (sw != g_bl_srcw || sh != g_bl_srch) {
        uint32_t w = sw, h = sh;
        bloom_release();
        for (k = 0; k < BLOOM_LEVELS; k++) {
            D3D11_TEXTURE2D_DESC td;
            w = (w + 1) / 2; h = (h + 1) / 2;
            if (w < 4 || h < 4) break;
            memset(&td, 0, sizeof td);
            td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R11G11B10_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_bl_tex[k]))) break;
            ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_bl_tex[k], NULL, &g_bl_rtv[k]);
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_bl_tex[k], NULL, &g_bl_srv[k]);
            if (!g_bl_rtv[k] || !g_bl_srv[k]) break;
            g_bl_w[k] = w; g_bl_h[k] = h;
            g_bl_n = k + 1;
        }
        g_bl_srcw = sw; g_bl_srch = sh;
        rlog("glow: %d levels from %lux%lu", g_bl_n, (unsigned long)sw, (unsigned long)sh);
    }
    if (g_bl_n < 2) return NULL;
    ID3D11DeviceContext_RSGetViewports(g_ctx, &nv, &keep);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_off, 0);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs_fs, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_cb_bl);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp_linear);
    v.TopLeftX = v.TopLeftY = 0; v.MinDepth = 0; v.MaxDepth = 1;
    /* down: scene -> level 0 (bright part), then each level from the one above */
    for (k = 0; k < g_bl_n; k++) {
        uint32_t iw = k ? g_bl_w[k - 1] : sw, ih = k ? g_bl_h[k - 1] : sh;
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_bl_rtv[k], NULL);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        v.Width = (float)g_bl_w[k]; v.Height = (float)g_bl_h[k];
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb_bl, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            float *b = (float *)m.pData;
            b[0] = 1.0f / iw; b[1] = 1.0f / ih; b[2] = g_bloom_thr / 100.0f; b[3] = g_exposure;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb_bl, 0);
        }
        ID3D11DeviceContext_PSSetShader(g_ctx, k ? g_ps_bl_down : g_ps_bl_pre, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, k ? &g_bl_srv[k - 1] : &src);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    }
    /* up: each level added onto the one above it */
    for (k = g_bl_n - 2; k >= 0; k--) {
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_bl_rtv[k], NULL);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_ADD], bf, 0xFFFFFFFFu);
        v.Width = (float)g_bl_w[k]; v.Height = (float)g_bl_h[k];
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v);
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb_bl, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            float *b = (float *)m.pData;
            b[0] = 0.5f / g_bl_w[k + 1]; b[1] = 0.5f / g_bl_h[k + 1]; b[2] = 1.0f; b[3] = g_exposure;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb_bl, 0);
        }
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_bl_up, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_bl_srv[k + 1]);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    }
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
    if (nv) ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &keep);
    return g_bl_srv[0];
}

static void release_backbuffer_view(void)
{
    SAFE_RELEASE(g_bb_rtv, ID3D11RenderTargetView);
    SAFE_RELEASE(g_bb_real_rtv, ID3D11RenderTargetView);
    SAFE_RELEASE(g_sdr_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_sdr_tex, ID3D11Texture2D);
}

static int create_backbuffer_view(void)
{
    ID3D11Texture2D *bb = NULL;
    DXGI_SWAP_CHAIN_DESC sd;
    if (FAILED(IDXGISwapChain_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
    IDXGISwapChain_GetDesc(g_swap, &sd);
    g_bb_w = sd.BufferDesc.Width;
    g_bb_h = sd.BufferDesc.Height;
    if (g_hdr_out) {   /* the real (scRGB) back buffer gets the last pass; everything else draws into an SDR picture */
        D3D11_TEXTURE2D_DESC td;
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, NULL, &g_bb_real_rtv);
        memset(&td, 0, sizeof td);
        td.Width = g_bb_w; td.Height = g_bb_h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_sdr_tex))) {
            ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_sdr_tex, NULL, &g_bb_rtv);
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_sdr_tex, NULL, &g_sdr_srv);
        }
    } else
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, NULL, &g_bb_rtv);
    ID3D11Texture2D_Release(bb);
    return g_bb_rtv != NULL;
}

static void client_size(uint32_t *w, uint32_t *h)
{
    RECT r;
    GetClientRect(g_hwnd, &r);
    *w = (uint32_t)(r.right - r.left);
    *h = (uint32_t)(r.bottom - r.top);
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

/* Windows' "SDR content brightness" for the display named dev (\\.\DISPLAYn), in nits; 0 if unknown. Paper white
   follows it unless avp2m_paperwhite is set, so the game sits at the brightness of the rest of the desktop. */
static int g_sdr_white_nits;
static int windows_sdr_white(const WCHAR *dev)
{
    typedef LONG (WINAPI *PFN_GDBS)(UINT32, UINT32 *, UINT32 *);
    typedef LONG (WINAPI *PFN_QDC)(UINT32, UINT32 *, DISPLAYCONFIG_PATH_INFO *, UINT32 *, DISPLAYCONFIG_MODE_INFO *, DISPLAYCONFIG_TOPOLOGY_ID *);
    typedef LONG (WINAPI *PFN_DCGDI)(DISPLAYCONFIG_DEVICE_INFO_HEADER *);
    HMODULE u = GetModuleHandleA("user32.dll");
    PFN_GDBS gdbs = u ? (PFN_GDBS)(void *)GetProcAddress(u, "GetDisplayConfigBufferSizes") : NULL;
    PFN_QDC qdc = u ? (PFN_QDC)(void *)GetProcAddress(u, "QueryDisplayConfig") : NULL;
    PFN_DCGDI gdi = u ? (PFN_DCGDI)(void *)GetProcAddress(u, "DisplayConfigGetDeviceInfo") : NULL;
    UINT32 np = 0, nm = 0, i;
    DISPLAYCONFIG_PATH_INFO *pa;
    DISPLAYCONFIG_MODE_INFO *ma;
    int nits = 0;
    if (!gdbs || !qdc || !gdi || gdbs(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return 0;
    pa = (DISPLAYCONFIG_PATH_INFO *)calloc(np, sizeof *pa);
    ma = (DISPLAYCONFIG_MODE_INFO *)calloc(nm ? nm : 1, sizeof *ma);
    if (pa && ma && qdc(QDC_ONLY_ACTIVE_PATHS, &np, pa, &nm, ma, NULL) == ERROR_SUCCESS) {
        for (i = 0; i < np && !nits; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME sn;
            DISPLAYCONFIG_SDR_WHITE_LEVEL wl;
            memset(&sn, 0, sizeof sn);
            sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof sn;
            sn.header.adapterId = pa[i].sourceInfo.adapterId; sn.header.id = pa[i].sourceInfo.id;
            if (gdi(&sn.header) != ERROR_SUCCESS || lstrcmpiW(sn.viewGdiDeviceName, dev) != 0) continue;
            memset(&wl, 0, sizeof wl);
            wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL; wl.header.size = sizeof wl;
            wl.header.adapterId = pa[i].targetInfo.adapterId; wl.header.id = pa[i].targetInfo.id;
            if (gdi(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel) nits = (int)(wl.SDRWhiteLevel * 80 / 1000);
        }
    }
    free(pa); free(ma);
    return nits;
}

static int create_swapchain(void)
{
    IDXGIDevice *dxdev = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *f2 = NULL;
    IDXGIFactory *f1 = NULL;
    uint32_t cw, ch;
    HRESULT hr = E_FAIL;

    client_size(&cw, &ch);
    ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&dxdev);
    IDXGIDevice_GetAdapter(dxdev, &adapter);
    IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory, (void **)&f1);

    if (SUCCEEDED(IDXGIFactory_QueryInterface(f1, &IID_IDXGIFactory2, (void **)&f2))) {
        DXGI_SWAP_CHAIN_DESC1 d;
        IDXGISwapChain1 *sc1 = NULL;
        memset(&d, 0, sizeof d);
        d.Width = cw;
        d.Height = ch;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        hr = IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown *)g_dev, g_hwnd, &d, NULL, NULL, &sc1);
        if (FAILED(hr)) {               /* pre-Windows 10: flip sequential */
            d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            hr = IDXGIFactory2_CreateSwapChainForHwnd(f2, (IUnknown *)g_dev, g_hwnd, &d, NULL, NULL, &sc1);
        }
        if (SUCCEEDED(hr)) {
            IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain, (void **)&g_swap);
            IDXGISwapChain1_Release(sc1);
        }
        IDXGIFactory2_Release(f2);
    }
    if (!g_swap) {                      /* legacy blt model */
        DXGI_SWAP_CHAIN_DESC d;
        memset(&d, 0, sizeof d);
        d.BufferDesc.Width = cw;
        d.BufferDesc.Height = ch;
        d.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 1;
        d.OutputWindow = g_hwnd;
        d.Windowed = TRUE;
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        hr = IDXGIFactory_CreateSwapChain(f1, (IUnknown *)g_dev, &d, &g_swap);
    }
    if (g_swap)
        IDXGIFactory_MakeWindowAssociation(f1, g_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    IDXGIFactory_Release(f1);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxdev);
    if (!g_swap) { rlog("ERROR: CreateSwapChain failed hr=%08lX", (unsigned long)hr); return 0; }
    g_hdr_out = 0;
    if (cvar_int("avp2m_hdrout", 0)) {   /* HDR display output: only on a display Windows runs in HDR */
        IDXGIOutput *out = NULL;
        IDXGIOutput6 *o6 = NULL;
        IDXGISwapChain3 *sc3 = NULL;
        DXGI_OUTPUT_DESC1 od;
        int hdr_display = 0;
        if (SUCCEEDED(IDXGISwapChain_GetContainingOutput(g_swap, &out))) {
            if (SUCCEEDED(IDXGIOutput_QueryInterface(out, &IID_IDXGIOutput6, (void **)&o6))) {
                if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &od))) {
                    hdr_display = od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    if (hdr_display) g_sdr_white_nits = windows_sdr_white(od.DeviceName);
                    rlog("HDR output: display peak %d nits, max full-frame %d nits, %s", (int)od.MaxLuminance,
                         (int)od.MaxFullFrameLuminance, hdr_display ? "Windows HDR on" : "Windows HDR off (turn it on in Display settings)");
                }
                IDXGIOutput6_Release(o6);
            }
            IDXGIOutput_Release(out);
        }
        if (hdr_display && SUCCEEDED(IDXGISwapChain_QueryInterface(g_swap, &IID_IDXGISwapChain3, (void **)&sc3))) {
            UINT sup = 0;
            if (SUCCEEDED(IDXGISwapChain3_ResizeBuffers(sc3, 0, 0, 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0)) &&
                SUCCEEDED(IDXGISwapChain3_CheckColorSpaceSupport(sc3, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &sup)) &&
                (sup & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) &&
                SUCCEEDED(IDXGISwapChain3_SetColorSpace1(sc3, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709))) {
                g_hdr_out = 1;
                rlog("HDR output: on (scRGB); Windows SDR brightness %d nits; avp2m_paperwhite %d (0 = follow Windows), highlights to avp2m_peaknits %d",
                     g_sdr_white_nits, cvar_int("avp2m_paperwhite", 0), cvar_int("avp2m_peaknits", 1000));
            } else {
                IDXGISwapChain3_ResizeBuffers(sc3, 0, 0, 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
                rlog("HDR output: the swap chain refused scRGB, staying SDR");
            }
            IDXGISwapChain3_Release(sc3);
        }
    }
    return create_backbuffer_view();
}

static void release_surface_textures(void)
{
    Surface *s;
    for (s = g_surfaces.next; s && s != &g_surfaces; s = s->next) {
        SAFE_RELEASE(s->srv, ID3D11ShaderResourceView);
        SAFE_RELEASE(s->tex, ID3D11Texture2D);
        s->dirty = 1;
    }
}

static void release_all_textures(void);
static void release_device(void)
{
    int i;
    pg_select(0);
    tg_release(&g_tg_page);
    g_pg_w = g_pg_h = 0;
    release_surface_textures();
    if (g_ctx) ID3D11DeviceContext_ClearState(g_ctx);
    SAFE_RELEASE(g_white_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_flatn_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_flatn_tex, ID3D11Texture2D);
    SAFE_RELEASE(g_white_tex, ID3D11Texture2D);
    for (i = 0; i < OPT2D_BLEND_COUNT; i++) SAFE_RELEASE(g_blend[i], ID3D11BlendState);
    SAFE_RELEASE(g_blend_invert, ID3D11BlendState);
    SAFE_RELEASE(g_blend_nocolor, ID3D11BlendState);
    SAFE_RELEASE(g_rast, ID3D11RasterizerState);
    SAFE_RELEASE(g_rast_cull[0], ID3D11RasterizerState);
    SAFE_RELEASE(g_rast_cull[1], ID3D11RasterizerState);
    SAFE_RELEASE(g_samp_point, ID3D11SamplerState);
    SAFE_RELEASE(g_samp_linear, ID3D11SamplerState);
    SAFE_RELEASE(g_samp_wrap, ID3D11SamplerState);
    SAFE_RELEASE(g_cb, ID3D11Buffer);
    SAFE_RELEASE(g_vb, ID3D11Buffer);
    SAFE_RELEASE(g_layout, ID3D11InputLayout);
    SAFE_RELEASE(g_ps, ID3D11PixelShader);
    SAFE_RELEASE(g_vs, ID3D11VertexShader);
    if (g_cur_ctx) {
        SAFE_RELEASE(g_cur_ctx->vb, ID3D11Buffer);
        free(g_cur_ctx->batches);
        g_cur_ctx->batches = NULL;
        g_cur_ctx->nbatches = 0;
        g_cur_ctx->built = 0;
    }
    release_all_textures();
    SAFE_RELEASE(g_dsv, ID3D11DepthStencilView);
    SAFE_RELEASE(g_depth_tex, ID3D11Texture2D);
    SAFE_RELEASE(g_ds_on, ID3D11DepthStencilState);
    SAFE_RELEASE(g_ds_off, ID3D11DepthStencilState);
    SAFE_RELEASE(g_ds_st, ID3D11DepthStencilState);
    SAFE_RELEASE(g_ds_portal2, ID3D11DepthStencilState);
    SAFE_RELEASE(g_cb3d, ID3D11Buffer);
    SAFE_RELEASE(g_cbdl, ID3D11Buffer);
    SAFE_RELEASE(g_cbml, ID3D11Buffer);
    SAFE_RELEASE(g_layout3d, ID3D11InputLayout);
    SAFE_RELEASE(g_ps3d, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_spr, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_mdl, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_ms, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_mse, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_wt, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_nc, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_fb, ID3D11PixelShader);
    SAFE_RELEASE(g_vs_fs, ID3D11VertexShader);
    SAFE_RELEASE(g_ps_tonemap, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_tm_x, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_hdrout, ID3D11PixelShader);
    SAFE_RELEASE(g_cb_hdr, ID3D11Buffer);
    SAFE_RELEASE(g_cb_tm, ID3D11Buffer);
    SAFE_RELEASE(g_cb_bl, ID3D11Buffer);
    SAFE_RELEASE(g_ps_bl_pre, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_bl_down, ID3D11PixelShader);
    SAFE_RELEASE(g_ps_bl_up, ID3D11PixelShader);
    bloom_release();
    if (g_dev_on) dev_toggle();
    dev_release();
    avp2m_fsr_release();
    SAFE_RELEASE(g_cbw, ID3D11Buffer);
    SAFE_RELEASE(g_spr_vb, ID3D11Buffer);
    SAFE_RELEASE(g_spr_cvb, ID3D11Buffer);
    SAFE_RELEASE(g_mdl_vb, ID3D11Buffer);
    SAFE_RELEASE(g_mdl_cvb, ID3D11Buffer);
    SAFE_RELEASE(g_mdl_nvb, ID3D11Buffer);
    SAFE_RELEASE(g_cbpn, ID3D11Buffer);
    SAFE_RELEASE(g_layout_pn, ID3D11InputLayout);
    SAFE_RELEASE(g_vs_pn, ID3D11VertexShader);
    SAFE_RELEASE(g_hs_pn, ID3D11HullShader);
    SAFE_RELEASE(g_hs_pn_ccw, ID3D11HullShader);
    SAFE_RELEASE(g_ds_pn, ID3D11DomainShader);
    SAFE_RELEASE(g_ds_test, ID3D11DepthStencilState);
    SAFE_RELEASE(g_vs3d, ID3D11VertexShader);
    SAFE_RELEASE(g_rt_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_hdr_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_hdr_rtv, ID3D11RenderTargetView);
    SAFE_RELEASE(g_hdr_tex, ID3D11Texture2D);
    SAFE_RELEASE(g_rt_rtv, ID3D11RenderTargetView);
    SAFE_RELEASE(g_scr_staging, ID3D11Texture2D);
    g_scr_w = g_scr_h = 0;
    SAFE_RELEASE(g_rt_tex, ID3D11Texture2D);
    release_backbuffer_view();
    SAFE_RELEASE(g_xs_rtv, ID3D11RenderTargetView);
    SAFE_RELEASE(g_xs_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_xs_tex, ID3D11Texture2D);
    SAFE_RELEASE(g_swap, IDXGISwapChain);
    SAFE_RELEASE(g_ctx, ID3D11DeviceContext);
    SAFE_RELEASE(g_dev, ID3D11Device);
}

/* ------------------------------------------------------------------ */
/* Window placement (fixes the stock renderer's off-screen windows)     */
/* ------------------------------------------------------------------ */
static LONG g_win_cw, g_win_ch;   /* the client size place_window gave a window (windowed mode) */
static void place_window(void)
{
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    GetMonitorInfoA(mon, &mi);

    if (g_windowed) {
        RECT r = { 0, 0, (LONG)g_w, (LONG)g_h };
        LONG ww, wh, x, y;
        LONG style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
        SetWindowLongA(g_hwnd, GWL_STYLE, style | WS_VISIBLE);
        AdjustWindowRect(&r, (DWORD)style, FALSE);
        ww = r.right - r.left;
        wh = r.bottom - r.top;
        {   /* a game resolution larger than the desktop: shrink the window to fit, keeping the shape (the image
               is scaled into the window, so the game still renders at its own resolution) */
            LONG bw = ww - (LONG)g_w, bh = wh - (LONG)g_h;   /* frame and title bar */
            LONG aw = (mi.rcWork.right - mi.rcWork.left) - bw, ah = (mi.rcWork.bottom - mi.rcWork.top) - bh;
            if (aw > 0 && ah > 0 && ((LONG)g_w > aw || (LONG)g_h > ah)) {
                double k = (double)aw / g_w < (double)ah / g_h ? (double)aw / g_w : (double)ah / g_h;
                LONG cw = (LONG)(g_w * k), ch = (LONG)(g_h * k);
                rlog("windowed: %lux%lu does not fit the desktop, window client %ldx%ld", (unsigned long)g_w,
                     (unsigned long)g_h, (long)cw, (long)ch);
                ww = cw + bw;
                wh = ch + bh;
            }
            g_win_cw = ww - bw;
            g_win_ch = wh - bh;
        }
        x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2;
        y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, x, y, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        /* Borderless fullscreen on the current monitor; the game image is
         * scaled to fit with correct aspect ratio. */
        SetWindowLongA(g_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
}

/* ------------------------------------------------------------------ */
/* Quad batching                                                        */
/* ------------------------------------------------------------------ */
static ID3D11ShaderResourceView *g_batch_srv;
static int g_batch_blend = -1;
static Vertex g_batch[6 * MAX_QUADS_PER_BATCH];
static UINT g_batch_verts;

static void set_transform(float w, float h)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float *f = (float *)m.pData;
        f[0] = 2.0f / w;  f[1] = -2.0f / h;  f[2] = -1.0f;  f[3] = 1.0f;
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb, 0);
    }
}

static void bind_pipeline_at(ID3D11RenderTargetView *rtv, float x, float w, float h, ID3D11SamplerState *samp)
{
    D3D11_VIEWPORT vp = { x, 0, w, h, 0, 1 };
    UINT stride = sizeof(Vertex), offset = 0;
    if (g_pg_on && (rtv == g_rt_rtv || rtv == g_hdr_rtv)) {
        pg_map(&vp);
        if (samp == g_samp_point) samp = g_samp_linear;   /* the page's 2D art scaled up, smooth as the zoom was */
    }
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_off, 0);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &samp);
    set_transform(w, h);
}

static void bind_pipeline(ID3D11RenderTargetView *rtv, float w, float h, ID3D11SamplerState *samp)
{
    bind_pipeline_at(rtv, 0, w, h, samp);
}

static void flush_batch(void)
{
    D3D11_MAPPED_SUBRESOURCE m;
    D3D11_MAP mode;
    float bf[4] = { 0, 0, 0, 0 };
    UINT n = g_batch_verts;
    if (!n || !g_ctx) { g_batch_verts = 0; return; }
    if (g_vb_pos + n > 6 * MAX_QUADS_PER_BATCH) g_vb_pos = 0;
    mode = g_vb_pos ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_vb, 0, mode, 0, &m))) {
        memcpy((Vertex *)m.pData + g_vb_pos, g_batch, n * sizeof(Vertex));
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_vb, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_batch_srv);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend_override ? g_blend_override : g_blend[g_batch_blend], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_Draw(g_ctx, n, g_vb_pos);
        g_vb_pos += n;
    }
    g_batch_verts = 0;
}

static void push_quad(ID3D11ShaderResourceView *srv, int blend,
                      float x0, float y0, float x1, float y1,
                      float u0, float v0, float u1, float v1, uint32_t rgba)
{
    Vertex *q;
    if (srv != g_batch_srv || blend != g_batch_blend || g_batch_verts + 6 > 6 * MAX_QUADS_PER_BATCH) {
        flush_batch();
        g_batch_srv = srv;
        g_batch_blend = blend;
    }
    q = &g_batch[g_batch_verts];
    q[0].x = x0; q[0].y = y0; q[0].u = u0; q[0].v = v0;
    q[1].x = x1; q[1].y = y0; q[1].u = u1; q[1].v = v0;
    q[2].x = x0; q[2].y = y1; q[2].u = u0; q[2].v = v1;
    q[3] = q[2];
    q[4] = q[1];
    q[5].x = x1; q[5].y = y1; q[5].u = u1; q[5].v = v1;
    q[0].rgba = q[1].rgba = q[2].rgba = q[3].rgba = q[4].rgba = q[5].rgba = rgba;
    g_batch_verts += 6;
}

/* Begin 2D drawing into the game-resolution target. */
static void begin_game_pass(void)
{
    bind_pipeline_at(g_rt_rtv, (float)g_xoff, (float)g_w, (float)g_h, g_samp_point);
}

/* Draw the collected HUD blits (see g_hud). Called before anything else draws to the game target. */
static void flush_hud(void)
{
    /* elements: [first, end) runs of blits, their box and where they go (-1 left, 0 middle, 1 right, 2 full) */
    static int es[MAX_HUD_QUADS], ee[MAX_HUD_QUADS], side[MAX_HUD_QUADS];
    static float bx0[MAX_HUD_QUADS], by0[MAX_HUD_QUADS], bx1[MAX_HUD_QUADS], by1[MAX_HUD_QUADS];
    int i, j, n = g_nhud, ne = 0, e, f, pass, changed;
    float lim_l, lim_r, off = (float)g_xoff;
    if (!n) return;
    g_nhud = 0;
    flush_batch();
    bind_pipeline_at(g_rt_rtv, 0, (float)g_tw, (float)g_h, g_samp_point);   /* whole wide target, x in target pixels */
    lim_l = (float)g_w * 0.42f;
    lim_r = (float)g_w * 0.58f;
    for (i = 0; i < n; i = j) {
        float l = g_hud[i].x0, r = g_hud[i].x1, t = g_hud[i].y0, b = g_hud[i].y1;
        int full = g_hud[i].x0 <= 0.5f && g_hud[i].x1 >= (float)g_w - 0.5f;
        /* a run: same surface, same line, each blit starting near where the last one ended */
        for (j = i + 1; j < n && !full; j++) {
            const HudQuad *a = &g_hud[j - 1], *q = &g_hud[j];
            float gw = a->x1 - a->x0;
            if (q->srv != a->srv || q->y0 != a->y0 || q->y1 != a->y1) break;
            if (q->x0 < a->x1 - 2.0f || q->x0 > a->x1 + (gw > 8.0f ? gw : 8.0f)) break;
            if (q->x1 > r) r = q->x1;
        }
        if (full) j = i + 1;
        es[ne] = i; ee[ne] = j; bx0[ne] = l; bx1[ne] = r; by0[ne] = t; by1[ne] = b;
        side[ne] = full ? 2 : r <= lim_l ? -1 : l >= lim_r ? 1 : 0;
        ne++;
    }
    /* Target markers stay where the game put them: an element at a point the game projected a target to,
       or on the way there from the bottom middle of the screen (the predator's locking triangles fly in
       from there), is drawn over the 4:3 view as it is (stock positions, Hor+ keeps that view exact). */
    if (g_nmarks) {
        for (e = 0; e < ne; e++) {
            float cx, cy, hw, hh;
            int m;
            if (side[e] != -1 && side[e] != 1) continue;
            cx = (bx0[e] + bx1[e]) * 0.5f; cy = (by0[e] + by1[e]) * 0.5f;
            hw = (bx1[e] - bx0[e]) * 0.5f; hh = (by1[e] - by0[e]) * 0.5f;
            for (m = 0; m < g_nmarks; m++) {
                float ax = (float)g_w * 0.5f, ay = (float)g_h, px = (float)g_marks[m][0], py = (float)g_marks[m][1];
                float vx = px - ax, vy = py - ay, len2 = vx * vx + vy * vy, t = 1.0f, qx, qy, d2, lim;
                if (len2 > 1.0f) {
                    t = ((cx - ax) * vx + (cy - ay) * vy) / len2;
                    if (t < 0) t = 0;
                    if (t > 1) t = 1;
                }
                qx = ax + t * vx - cx; qy = ay + t * vy - cy;
                d2 = qx * qx + qy * qy;
                lim = (hw > hh ? hw : hh) + 8.0f;
                if (d2 <= lim * lim) { side[e] = 0; break; }
            }
        }
    }
    /* Pieces of a centred panel (a message box's end caps, its border) stay with it: anything that
       touches or overlaps a centred element is centred too. */
    for (pass = 0, changed = 1; pass < 4 && changed; pass++) {
        changed = 0;
        for (e = 0; e < ne; e++) {
            if (side[e] != -1 && side[e] != 1) continue;
            for (f = 0; f < ne; f++) {
                if (side[f] != 0) continue;
                if (bx0[e] <= bx1[f] + 4 && bx1[e] >= bx0[f] - 4 && by0[e] <= by1[f] + 4 && by1[e] >= by0[f] - 4) {
                    side[e] = 0; changed = 1; break;
                }
            }
        }
    }
    for (e = 0; e < ne; e++) {
        float dx = side[e] == -1 ? 0 : side[e] == 1 ? 2 * off : off;
        for (i = es[e]; i < ee[e]; i++) {
            const HudQuad *q = &g_hud[i];
            if (side[e] == 2) push_quad(q->srv, q->blend, 0, q->y0, (float)g_tw, q->y1, q->u0, q->v0, q->u1, q->v1, q->rgba);
            else push_quad(q->srv, q->blend, q->x0 + dx, q->y0, q->x1 + dx, q->y1, q->u0, q->v0, q->u1, q->v1, q->rgba);
        }
    }
    flush_batch();
    for (i = 0; i < n; i++) if (g_hud[i].srv) ID3D11ShaderResourceView_Release(g_hud[i].srv);
    begin_game_pass();
}

/* ------------------------------------------------------------------ */
/* Surfaces                                                             */
/* ------------------------------------------------------------------ */
/* Menu art, upscaled (cvar avp2m_surfmods, default 1). The engine hands us menus, fonts and other 2D art
   as bare pixel surfaces with no file name, so they are known by their contents: a hash of the pixels.
   mods\surfaces\<hash>.png (any larger size, e.g. a 4x Real-ESRGAN upscale) replaces the surface; the
   transparency still comes from the original pixels and the colour key, scaled up. With
   avp2m_surfdump 1 every surface seen is written to mods\surfaces\_dump\<hash>.png for upscaling
   (UPSCALE_MENUS.bat). Surfaces whose contents keep changing (live text) are left alone. */
static int g_surf_mods = -1, g_surf_dump;
static uint32_t g_surf_dumped, g_surf_replaced;

static uint64_t surface_hash(const Surface *s)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t x, y;
    h = (h ^ s->w) * 1099511628211ull;
    h = (h ^ s->h) * 1099511628211ull;
    for (y = 0; y < s->h; y++) {
        const uint32_t *row = (const uint32_t *)(s->pixels + (size_t)y * s->pitch);
        for (x = 0; x < s->w; x++) h = (h ^ (row[x] & 0x00FFFFFFu)) * 1099511628211ull;
    }
    return h;
}

/* The replacement for these contents, as a texture with the key's transparency; NULL if none */
static ID3D11Texture2D *surface_replacement(Surface *s, uint32_t key, uint32_t *ow, uint32_t *oh)
{
    char name[64];
    TexModImage img;
    ID3D11Texture2D *t = NULL;
    D3D11_TEXTURE2D_DESC td;
    uint32_t X, Y, W, H, keyrgb = key & 0x00FFFFFFu;
    int use_key = (key != COLORKEY_NONE);
    uint8_t *p;
    if (s->w * s->h < 256) return NULL;
    _snprintf(name, sizeof name, "..\\surfaces\\%08lx%08lx.png", (unsigned long)(s->hash >> 32), (unsigned long)s->hash);
    name[sizeof name - 1] = 0;
    if (!avp2m_texmod_load(name, &img)) return NULL;
    if (img.dxgi != 87 || img.w < s->w || img.h < s->h) { avp2m_texmod_free(&img); return NULL; }
    W = img.w; H = img.h; p = img.pix[0];
    for (Y = 0; Y < H; Y++) {
        /* the colour key's mask, scaled up bilinearly and sharpened back to an edge */
        float fy = ((float)Y + 0.5f) * (float)s->h / (float)H - 0.5f;
        int y0 = (int)floorf(fy), y1;
        float wy = fy - (float)y0;
        if (y0 < 0) { y0 = 0; wy = 0; }
        y1 = y0 + 1 < (int)s->h ? y0 + 1 : y0;
        for (X = 0; X < W; X++) {
            uint8_t *q = p + ((size_t)Y * W + X) * 4;
            if (use_key) {
                float fx = ((float)X + 0.5f) * (float)s->w / (float)W - 0.5f, m, a;
                int x0 = (int)floorf(fx), x1;
                float wx = fx - (float)x0;
                const uint32_t *r0, *r1;
                if (x0 < 0) { x0 = 0; wx = 0; }
                x1 = x0 + 1 < (int)s->w ? x0 + 1 : x0;
                r0 = (const uint32_t *)(s->pixels + (size_t)y0 * s->pitch);
                r1 = (const uint32_t *)(s->pixels + (size_t)y1 * s->pitch);
                m = (1 - wy) * ((1 - wx) * ((r0[x0] & 0xFFFFFFu) != keyrgb) + wx * ((r0[x1] & 0xFFFFFFu) != keyrgb)) +
                    wy * ((1 - wx) * ((r1[x0] & 0xFFFFFFu) != keyrgb) + wx * ((r1[x1] & 0xFFFFFFu) != keyrgb));
                a = (m - 0.5f) * 3.0f + 0.5f;
                q[3] = (uint8_t)(a <= 0 ? 0 : a >= 1 ? 255 : a * 255.0f + 0.5f);
            } else q[3] = 255;
        }
    }
    memset(&td, 0, sizeof td);
    td.Width = W; td.Height = H; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &t))) t = NULL;
    else ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)t, 0, NULL, p, W * 4, 0);
    avp2m_texmod_free(&img);
    if (t) {
        *ow = W; *oh = H;
        if (g_surf_replaced++ < 40)
            rlog("menu art: surface %lux%lu %08lx%08lx replaced by %lux%lu", (unsigned long)s->w, (unsigned long)s->h,
                 (unsigned long)(s->hash >> 32), (unsigned long)s->hash, (unsigned long)W, (unsigned long)H);
    }
    return t;
}

static void surface_dump(const Surface *s)
{
    char path[MAX_PATH * 2];
    const char *root = avp2m_texmods_root();
    uint8_t *tmp;
    uint32_t y;
    if (!root || s->w * s->h < 256 || g_surf_dumped >= 5000) return;
    _snprintf(path, sizeof path, "%s..\\surfaces", root); path[sizeof path - 1] = 0;
    CreateDirectoryA(path, NULL);
    _snprintf(path, sizeof path, "%s..\\surfaces\\_dump", root); path[sizeof path - 1] = 0;
    CreateDirectoryA(path, NULL);
    _snprintf(path, sizeof path, "%s..\\surfaces\\_dump\\%08lx%08lx.png", root, (unsigned long)(s->hash >> 32), (unsigned long)s->hash);
    path[sizeof path - 1] = 0;
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    tmp = (uint8_t *)malloc((size_t)s->w * s->h * 4);
    if (!tmp) return;
    for (y = 0; y < s->h; y++) memcpy(tmp + (size_t)y * s->w * 4, s->pixels + (size_t)y * s->pitch, (size_t)s->w * 4);
    if (avp2m_texmod_save_png(path, tmp, s->w, s->h)) {
        if (g_surf_dumped++ < 5) rlog("menu art: dumping surfaces to %s..\\surfaces\\_dump (avp2m_surfdump)", root);
    }
    free(tmp);
}

static int upload_surface(Surface *s, uint32_t key)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA init;
    uint32_t *tmp, *dst;
    const uint8_t *row;
    uint32_t x, y, keyrgb = key & 0x00FFFFFFu, rw = 0, rh = 0;
    int use_key = (key != COLORKEY_NONE);
    ID3D11Texture2D *rep = NULL;

    if (g_surf_mods < 0) { g_surf_mods = cvar_int("avp2m_surfmods", 1); g_surf_dump = cvar_int("avp2m_surfdump", 0); }
    if ((g_surf_mods || g_surf_dump) && s->changes < 4 && avp2m_texmods_present()) {
        uint64_t h = surface_hash(s);
        if (h != s->hash) { if (s->hash) s->changes++; s->hash = h; }
        if (s->changes < 4) {
            if (g_surf_mods) rep = surface_replacement(s, key, &rw, &rh);
            if (!rep && g_surf_dump) surface_dump(s);
        }
    }
    if (rep) {
        ID3D11ShaderResourceView *v = NULL;
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)rep, NULL, &v))) {
            ID3D11Texture2D_Release(rep);
        } else {
            ID3D11DeviceContext_GenerateMips(g_ctx, v);
            SAFE_RELEASE(s->srv, ID3D11ShaderResourceView);
            SAFE_RELEASE(s->tex, ID3D11Texture2D);
            s->tex = rep; s->srv = v; s->tex_w = rw; s->tex_h = rh;
            s->tex_key = key;
            s->dirty = 0;
            return 1;
        }
    }
    if (s->tex && (s->tex_w != s->w || s->tex_h != s->h)) {   /* was a replacement: back to the surface's own size */
        SAFE_RELEASE(s->srv, ID3D11ShaderResourceView);
        SAFE_RELEASE(s->tex, ID3D11Texture2D);
    }

    tmp = (uint32_t *)malloc((size_t)s->w * s->h * 4);
    if (!tmp) return 0;
    for (y = 0; y < s->h; y++) {
        const uint32_t *src;
        row = s->pixels + (size_t)y * s->pitch;
        src = (const uint32_t *)row;
        dst = tmp + (size_t)y * s->w;
        for (x = 0; x < s->w; x++) {
            uint32_t p = src[x] & 0x00FFFFFFu;
            dst[x] = (use_key && p == keyrgb) ? 0u : (p | 0xFF000000u);
        }
    }

    if (s->tex) {
        ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)s->tex, 0, NULL, tmp, s->w * 4, 0);
    } else {
        memset(&td, 0, sizeof td);
        td.Width = s->w;
        td.Height = s->h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        init.pSysMem = tmp;
        init.SysMemPitch = s->w * 4;
        init.SysMemSlicePitch = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &s->tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->srv))) {
            SAFE_RELEASE(s->tex, ID3D11Texture2D);
            free(tmp);
            return 0;
        }
        s->tex_w = s->w; s->tex_h = s->h;
    }
    free(tmp);
    s->tex_key = key;
    s->dirty = 0;
    return 1;
}


/* ------------------------------------------------------------------ */
/* 3D world: geometry from the engine's world data                      */
/* Layouts (AVP2 1.0.9.6 / PH, see docs/renderer-interface.md):         */
/*   world+0x18C  entry** bsps, world+0x190 count, entry+4 -> WorldBsp  */
/*   bsp+0xA0     WorldPoly** polies, bsp+0xA4 count                    */
/*   poly+0x28    float *plane (normal xyz, dist)                       */
/*   poly+0x2C    Surface*                                              */
/*   poly+0x50    vertex array (0x18 bytes each), poly+0x54 u16 count   */
/*   vertex+0     float *pos (xyz)                                      */
/* Every pointer is validated before it is read.                        */
/* ------------------------------------------------------------------ */
static int readable(const void *p, UINT_PTR n)
{
    return (uintptr_t)p >= 0x10000 && !IsBadReadPtr(p, n);
}

#define RD32(base, off) (*(const uint32_t *)((const uint8_t *)(base) + (off)))
#define RDPTR(base, off) ((const uint8_t *)(uintptr_t)RD32(base, off))



/* ------------------------------------------------------------------ */
/* Textures                                                             */
/* SharedTexture+0x0C: renderer data. Engine callbacks:                 */
/*   [1] +0x08 TextureData *GetTexture(SharedTexture*, int *flag)       */
/*   [2] +0x0C void FreeTexture(SharedTexture*)                         */
/* TextureData: +0x14 u16 mip count, +0x22 u8 format (0/3 = 32-bit,     */
/*   4/5/6 = DXT1/3/5), mips from +0xCC, 0x18 bytes each:               */
/*   width, height, data*, pitch.                                       */
/* ------------------------------------------------------------------ */
typedef void *(__cdecl *PFN_GetTexture)(void *shared, int *flag);
typedef void (__cdecl *PFN_FreeTexture)(void *shared);

static const char *tex_filename(const RTexture *t);
static float emis_gain(RTexture *rt);
static int emis_class(RTexture *rt);

/* A PNG under mods\textures\ with the texture's archive path replaces its picture (texmods.c). The game's
   texture keeps deciding sizes, alpha settings and flags; only the image the GPU samples changes.
   avp2m_texmods 0 turns it off (read when a texture is made: change it, then load a level). */
/* The texture's normal map: a mod's own <name>_n.png when there is one, else made from the replacement
   picture's brightness. Slopes are scaled by how much larger the picture is than the game's texture, so a
   4x upscale gets the same relief as the original would. */
static void make_normal_map(RTexture *rt, const char *nm, const TexModImage *pic)
{
    static uint32_t nlog;
    TexModImage n;
    char nname[300];
    const char *dot = strrchr(nm, '.');
    int own;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA init[TEXMOD_MAX_MIPS];
    uint32_t i;
    _snprintf(nname, sizeof nname, "%.*s_n.dtx", dot ? (int)(dot - nm) : (int)strlen(nm), nm);
    nname[sizeof nname - 1] = 0;
    own = avp2m_texmod_load(nname, &n);
    if (!own && !avp2m_texmod_normalmap(pic, &n, 2.0f * (float)pic->w / (float)(rt->w ? rt->w : pic->w))) return;
    memset(&desc, 0, sizeof desc);
    desc.Width = n.w;
    desc.Height = n.h;
    desc.MipLevels = n.mips;
    desc.ArraySize = 1;
    desc.Format = (DXGI_FORMAT)n.dxgi;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (i = 0; i < n.mips; i++) {
        init[i].pSysMem = n.pix[i];
        init[i].SysMemPitch = n.pitch[i];
        init[i].SysMemSlicePitch = 0;
    }
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &desc, init, &rt->ntex)) &&
        FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)rt->ntex, NULL, &rt->nsrv))) {
        ID3D11Texture2D_Release(rt->ntex);
        rt->ntex = NULL;
    }
    if (nlog++ < 3) rlog("normal maps: %s %s (%lux%lu)", nm, own ? "from the mod's _n file" : "made from its picture",
                         (unsigned long)n.w, (unsigned long)n.h);
    avp2m_texmod_free(&n);
}

/* The texture's height map for displacement: the pack's <name>_h.dds (character skins), else none and the
   domain shader guesses from the picture. */
static void load_height_map(RTexture *rt, const char *nm)
{
    static uint32_t hlog;
    TexModImage hm;
    char hname[300];
    const char *dot = strrchr(nm, '.');
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA init[TEXMOD_MAX_MIPS];
    uint32_t i;
    _snprintf(hname, sizeof hname, "%.*s_h.dtx", dot ? (int)(dot - nm) : (int)strlen(nm), nm);
    hname[sizeof hname - 1] = 0;
    if (!avp2m_texmod_load(hname, &hm)) return;
    memset(&desc, 0, sizeof desc);
    desc.Width = hm.w; desc.Height = hm.h; desc.MipLevels = hm.mips; desc.ArraySize = 1;
    desc.Format = (DXGI_FORMAT)hm.dxgi; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (i = 0; i < hm.mips; i++) { init[i].pSysMem = hm.pix[i]; init[i].SysMemPitch = hm.pitch[i]; init[i].SysMemSlicePitch = 0; }
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &desc, init, &rt->htex)) &&
        FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)rt->htex, NULL, &rt->hsrv))) {
        ID3D11Texture2D_Release(rt->htex);
        rt->htex = NULL;
    }
    if (hlog++ < 3) rlog("height maps: %s (%lux%lu)", hname, (unsigned long)hm.w, (unsigned long)hm.h);
    avp2m_texmod_free(&hm);
}

static void replace_from_mods(RTexture *rt)
{
    static uint32_t nrep, nlog;
    TexModImage img;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA init[TEXMOD_MAX_MIPS];
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    const char *nm;
    uint32_t i;
    if (!avp2m_texmods_present() || !cvar_int("avp2m_texmods", 1)) return;
    if (rt->dtxflags & 0x40) return;   /* the engine keeps and changes this one's data: leave it the game's size */
    nm = tex_filename(rt);
    if (!nm || !avp2m_texmod_load(nm, &img)) return;
    memset(&desc, 0, sizeof desc);
    desc.Width = img.w;
    desc.Height = img.h;
    desc.MipLevels = img.mips;
    desc.ArraySize = 1;
    desc.Format = (DXGI_FORMAT)img.dxgi;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (i = 0; i < img.mips; i++) {
        init[i].pSysMem = img.pix[i];
        init[i].SysMemPitch = img.pitch[i];
        init[i].SysMemSlicePitch = 0;
    }
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &desc, init, &tex)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &srv))) {
        if (rt->srv) ID3D11ShaderResourceView_Release(rt->srv);
        if (rt->tex) ID3D11Texture2D_Release(rt->tex);
        rt->tex = tex;
        rt->srv = srv;
        nrep++;
        make_normal_map(rt, nm, &img);
        load_height_map(rt, nm);
        if (nlog < 5 || (nrep % 100) == 0) {
            rlog("texture mods: %s replaced by a %lux%lu PNG (%lu so far, from %s)", nm, (unsigned long)img.w,
                 (unsigned long)img.h, (unsigned long)nrep, avp2m_texmods_root());
            nlog++;
        }
    } else if (tex) {
        ID3D11Texture2D_Release(tex);
    }
    avp2m_texmod_free(&img);
}

/* Wet, glossy skins by name: aliens (chitin), predators (skin and armour). */
static void set_gloss(RTexture *rt)
{
    const char *nm = tex_filename(rt);
    char up[300];
    size_t i;
    if (!nm) return;
    for (i = 0; nm[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)nm[i]);
    up[i] = 0;
    if (!strstr(up, "SKINS\\")) return;
    if (strstr(up, "EGG")) { rt->relief = 0.3f; return; }   /* the eggs: smooth, leathery */
    if (strstr(up, "PREDALIEN") || strstr(up, "PREDBRSTR")) {   /* checked before ALIEN and PRED */
        rt->gloss = 1.35f; rt->gpow = 48; rt->gmode = 3;
        return;
    }
    if (strstr(up, "ALIEN") || strstr(up, "DRONE") || strstr(up, "RUNNER") || strstr(up, "PRAETORIAN") || strstr(up, "QUEEN") ||
        strstr(up, "EMPERESS") || strstr(up, "HUGGER") || strstr(up, "BRSTR") || strstr(up, "WARRIOR")) {
        rt->gloss = 1.35f; rt->gpow = 48; rt->gmode = 1;
    } else if (strstr(up, "PRED")) {
        rt->gloss = 1.0f; rt->gpow = 18; rt->gmode = 2;
    } else if (strstr(up, "CHARACTERS\\MARINE\\") || strstr(up, "SP_MARINE") || strstr(up, "DUNYA")) {
        rt->gloss = 1.0f; rt->gpow = 40; rt->gmode = 4;   /* humans: matte like the level, only bare metal glints */
    }
}

static RTexture *create_texture(void *shared)
{
    const uint8_t *td;
    int flag = 0;
    uint32_t fmt, nmips, w, h, i;
    DXGI_FORMAT dxfmt;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA init[16];
    RTexture *rt = NULL;
    void *genmem[16];
    int ngenmem = 0;

    if (!g_dev || !readable(shared, 0x10)) return NULL;
    td = (const uint8_t *)((PFN_GetTexture)(void *)g_rs->engine_callbacks[1])(shared, &flag);
    if (!readable(td, 0xCC + 0x18)) {
        static int w1;
        if (w1++ < 5) rlog("texture %p: GetTexture returned %p (flag %d)", shared, (void *)td, flag);
        goto done;
    }
    nmips = *(const uint16_t *)(td + 0x14);
    fmt = td[0x22];
    if (fmt == 0) fmt = 3;
    switch (fmt) {
    case 3: dxfmt = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case 4: dxfmt = DXGI_FORMAT_BC1_UNORM; break;
    case 5: dxfmt = DXGI_FORMAT_BC2_UNORM; break;
    case 6: dxfmt = DXGI_FORMAT_BC3_UNORM; break;
    default: {
        static int warned;
        if (warned++ < 5) rlog("texture %p: unsupported format %lu", shared, (unsigned long)fmt);
        goto done;
    }
    }
    w = RD32(td, 0xCC);
    h = RD32(td, 0xD0);
    {   /* format histogram (diagnostics) */
        static uint32_t nfmt[8], ntot;
        nfmt[fmt & 7]++;
        if ((++ntot % 200) == 0)
            rlog("textures: %lu created: 32-bit %lu, DXT1 %lu, DXT3 %lu, DXT5 %lu", (unsigned long)ntot,
                 (unsigned long)nfmt[3], (unsigned long)nfmt[4], (unsigned long)nfmt[5], (unsigned long)nfmt[6]);
    }
    if (nmips < 1 || nmips > 16 || w < 1 || h < 1 || w > 4096 || h > 4096) {
        static int w2;
        if (w2++ < 5) rlog("texture %p: bad header nmips=%lu w=%lu h=%lu fmt=%lu", shared,
                           (unsigned long)nmips, (unsigned long)w, (unsigned long)h, (unsigned long)fmt);
        goto done;
    }
    if (fmt != 3 && ((w & 3) || (h & 3))) nmips = 1;     /* BC needs 4x4 blocks */
    for (i = 0; i < nmips; i++) {
        const uint8_t *m = td + 0xCC + i * 0x18;
        uint32_t mw = RD32(m, 0), mh = RD32(m, 4), pitch = RD32(m, 12);
        const void *data = (const void *)(uintptr_t)RD32(m, 8);
        uint32_t rows = fmt == 3 ? mh : (mh + 3) / 4;
        /* The engine leaves pitch at 0 for block-compressed mips. */
        if (fmt != 3) pitch = ((mw + 3) / 4) * (fmt == 4 ? 8u : 16u);
        else if (!pitch) pitch = mw * 4;
        if (mw != (w >> i ? w >> i : 1) || mh != (h >> i ? h >> i : 1)) break;
        if (fmt != 3 && ((mw & 3) || (mh & 3))) break;
        if (!pitch || !readable(data, (UINT_PTR)pitch * rows)) break;
        init[i].pSysMem = data;
        init[i].SysMemPitch = pitch;
        init[i].SysMemSlicePitch = 0;
    }
    if (i == 0) {
        static int w3;
        if (w3++ < 8) rlog("texture %p: mip0 rejected w=%lu h=%lu fmt=%lu pitch=%lu data=%08lX m0=%lu,%lu",
                           shared, (unsigned long)w, (unsigned long)h, (unsigned long)fmt,
                           (unsigned long)RD32(td, 0xCC + 12), (unsigned long)RD32(td, 0xCC + 8),
                           (unsigned long)RD32(td, 0xCC), (unsigned long)RD32(td, 0xD0));
        goto done;
    }
    {   /* 32-bit textures that come with a short mip chain (often one level): build the rest on the CPU
           with a box filter, so minified textures don't shimmer (the alien head on the menu) */
        uint32_t full = 1, mw0 = w, mh0 = h;
        static uint32_t ngen;
        while (mw0 > 1 || mh0 > 1) { full++; mw0 = mw0 > 1 ? mw0 / 2 : 1; mh0 = mh0 > 1 ? mh0 / 2 : 1; }
        if (fmt == 3 && i < full && full <= 16 && g_gen_mips) {
            uint32_t lv;
            for (lv = i; lv < full; lv++) {
                uint32_t pw = w >> (lv - 1), ph = h >> (lv - 1), cw, ch, x, y;
                const uint8_t *src = (const uint8_t *)init[lv - 1].pSysMem;
                uint32_t sp = init[lv - 1].SysMemPitch;
                uint8_t *dst;
                if (!pw) pw = 1;
                if (!ph) ph = 1;
                cw = pw > 1 ? pw / 2 : 1; ch = ph > 1 ? ph / 2 : 1;
                dst = (uint8_t *)malloc((size_t)cw * ch * 4);
                if (!dst) break;
                for (y = 0; y < ch; y++) for (x = 0; x < cw; x++) {
                    uint32_t x0 = x * 2 < pw ? x * 2 : pw - 1, x1 = x * 2 + 1 < pw ? x * 2 + 1 : pw - 1;
                    uint32_t y0 = y * 2 < ph ? y * 2 : ph - 1, y1 = y * 2 + 1 < ph ? y * 2 + 1 : ph - 1;
                    int c;
                    for (c = 0; c < 4; c++)
                        dst[(y * cw + x) * 4 + c] = (uint8_t)((src[y0 * sp + x0 * 4 + c] + src[y0 * sp + x1 * 4 + c] +
                                                               src[y1 * sp + x0 * 4 + c] + src[y1 * sp + x1 * 4 + c] + 2) / 4);
                }
                init[lv].pSysMem = dst;
                init[lv].SysMemPitch = cw * 4;
                init[lv].SysMemSlicePitch = 0;
                genmem[ngenmem++] = dst;
            }
            if (lv > i) {
                if (ngen++ < 5) rlog("texture %lux%lu: engine gave %lu of %lu mip levels, built the rest", (unsigned long)w, (unsigned long)h, (unsigned long)i, (unsigned long)full);
                i = lv;
            }
        }
    }
    memset(&desc, 0, sizeof desc);
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = i;
    desc.ArraySize = 1;
    desc.Format = dxfmt;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    rt = (RTexture *)calloc(1, sizeof *rt);
    if (!rt) goto done;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &desc, init, &rt->tex)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)rt->tex, NULL, &rt->srv))) {
        static int w4;
        if (w4++ < 5) rlog("texture %p: CreateTexture2D failed %lux%lu fmt=%lu mips=%lu", shared,
                           (unsigned long)w, (unsigned long)h, (unsigned long)fmt, (unsigned long)i);
        if (rt->tex) ID3D11Texture2D_Release(rt->tex);
        free(rt);
        rt = NULL;
        goto done;
    }
    rt->w = w;
    rt->h = h;
    {   /* average colour of the smallest uploaded mip (diagnostics: identify textures in logs) */
        /* Size from the level itself: past the engine's chain (generated mips) the header has no entry */
        const uint8_t *d = (const uint8_t *)init[i - 1].pSysMem;
        uint32_t mw = w >> (i - 1), mh = h >> (i - 1), x, y, n = 0;
        if (!mw) mw = 1;
        if (!mh) mh = 1;
        uint64_t r = 0, g = 0, b = 0;
        if (fmt == 3) {
            for (y = 0; y < mh; y++) for (x = 0; x < mw; x++) {
                const uint8_t *px = d + y * init[i - 1].SysMemPitch + x * 4;
                b += px[0]; g += px[1]; r += px[2]; n++;
            }
        } else {
            uint32_t bw = (mw + 3) / 4, bh = (mh + 3) / 4, bs = fmt == 4 ? 8 : 16, off = fmt == 4 ? 0 : 8;
            for (y = 0; y < bh; y++) for (x = 0; x < bw; x++) {
                const uint8_t *blk = d + y * init[i - 1].SysMemPitch + x * bs + off;
                uint32_t c0 = blk[0] | blk[1] << 8, c1 = blk[2] | blk[3] << 8;
                r += ((c0 >> 11) * 255 / 31 + (c1 >> 11) * 255 / 31) / 2;
                g += (((c0 >> 5) & 63) * 255 / 63 + ((c1 >> 5) & 63) * 255 / 63) / 2;
                b += ((c0 & 31) * 255 / 31 + (c1 & 31) * 255 / 31) / 2;
                n++;
            }
        }
        if (n) rt->mean = (uint32_t)(r / n) << 16 | (uint32_t)(g / n) << 8 | (uint32_t)(b / n);
    }
    {   /* DTX header at td+0x0C; its 128-byte command string (header+0x24) may hold "AlphaRef N" */
        const char *cs = (const char *)(td + 0x30);
        char buf[129];
        int k;
        static int alog;
        for (k = 0; k < 128 && cs[k]; k++) buf[k] = (cs[k] >= 'A' && cs[k] <= 'Z') ? (char)(cs[k] + 32) : cs[k];
        buf[k] = 0;
        {
            const char *a = strstr(buf, "alpharef");
            if (a) {
                int v = atoi(a + 8);
                rt->aref = v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v;
                if (alog++ < 10) rlog("texture %lux%lu: command string \"%.60s\" -> AlphaRef %lu", (unsigned long)rt->w, (unsigned long)rt->h, buf, (unsigned long)rt->aref);
            }
        }
    }
    {   /* DTX header at TextureData +0x08: base width/height (u16) at +0x10/+0x12 */
        uint32_t bw = *(const uint16_t *)(td + 0x10), bh = *(const uint16_t *)(td + 0x12);
        static int blog;
        rt->bw = (bw >= w && bw <= 8192) ? bw : w;
        rt->bh = (bh >= h && bh <= 8192) ? bh : h;
        if ((rt->bw != w || rt->bh != h) && blog < 10) {
            rlog("texture %p: loaded %lux%lu, base size %lux%lu", shared, (unsigned long)w, (unsigned long)h,
                 (unsigned long)rt->bw, (unsigned long)rt->bh);
            blog++;
        }
    }
    rt->fmt = fmt;
    rt->dtxflags = RD32(td, 0x18);
    {   /* stock's format choice (avp2src d3d_CreateRTexture, modern mr_texture.cpp): S3TC keeps its alpha; a
           32-bit texture keeps it only when its flags ask for 4444, 5551 or fullbright, or with 32BitTextures
           (except "prefer 16-bit"); every other texture becomes 565, opaque whatever its file's alpha says */
        rt->has_alpha = fmt != 3 || (rt->dtxflags & (0x80 | 0x100 | 1)) || (g_t32 && !(rt->dtxflags & 2));
    }
    {   /* diagnostics: how much of mip 0 does ALPHAFUNC GREATER aref remove? */
        const uint8_t *d0 = (const uint8_t *)init[0].pSysMem;
        uint64_t ncut = 0, ntot = 0, nc50 = 0;
        uint32_t x, y;
        if (fmt == 3) {
            for (y = 0; y < h; y++) for (x = 0; x < w; x++, ntot++) {
                uint32_t a8 = d0[y * init[0].SysMemPitch + x * 4 + 3];
                if (a8 <= rt->aref) ncut++;
                if (a8 < 128) nc50++;
            }
        } else if (fmt == 6) {   /* DXT5: two endpoints and 3-bit indices */
            for (y = 0; y < (h + 3) / 4; y++) for (x = 0; x < (w + 3) / 4; x++) {
                const uint8_t *blk = d0 + y * init[0].SysMemPitch + x * 16;
                uint32_t a0 = blk[0], a1 = blk[1], pal[8], k5;
                uint64_t bits = 0;
                int t;
                pal[0] = a0; pal[1] = a1;
                if (a0 > a1) for (k5 = 1; k5 < 7; k5++) pal[k5 + 1] = ((7 - k5) * a0 + k5 * a1) / 7;
                else { for (k5 = 1; k5 < 5; k5++) pal[k5 + 1] = ((5 - k5) * a0 + k5 * a1) / 5; pal[6] = 0; pal[7] = 255; }
                for (t = 0; t < 6; t++) bits |= (uint64_t)blk[2 + t] << (8 * t);
                for (t = 0; t < 16; t++, ntot++) {
                    uint32_t a8 = pal[(bits >> (3 * t)) & 7];
                    if (a8 <= rt->aref) ncut++;
                    if (a8 < 128) nc50++;
                }
            }
        } else if (fmt == 5 || fmt == 4) {
            for (y = 0; y < (h + 3) / 4; y++) for (x = 0; x < (w + 3) / 4; x++) {
                const uint8_t *blk = d0 + y * init[0].SysMemPitch + x * (fmt == 4 ? 8 : 16);
                int t;
                if (fmt == 5) {
                    for (t = 0; t < 16; t++, ntot++) {
                        uint32_t a4 = (blk[t >> 1] >> ((t & 1) * 4)) & 15;
                        if (a4 * 17 <= rt->aref) ncut++;
                        if (a4 * 17 < 128) nc50++;
                    }
                } else {
                    uint32_t c0 = blk[0] | blk[1] << 8, c1 = blk[2] | blk[3] << 8, bits = RD32(blk, 4);
                    for (t = 0; t < 16; t++, ntot++)
                        if (c0 <= c1 && ((bits >> (t * 2)) & 3) == 3) { ncut++; nc50++; }
                }
            }
        }
        rt->cutpct = ntot ? (uint32_t)(ncut * 100 / ntot) : 0;
        rt->cut50 = ntot ? (uint32_t)(nc50 * 100 / ntot) : 0;
    }
    rt->shared = shared;
    set_gloss(rt);
    replace_from_mods(rt);
    rt->next = g_textures;
    g_textures = rt;
    *(void **)((uint8_t *)shared + 0x0C) = rt;
done:
    while (ngenmem > 0) free(genmem[--ngenmem]);
    if (td) ((PFN_FreeTexture)(void *)g_rs->engine_callbacks[2])(shared);
    return rt;
}

static RTexture *get_texture(void *shared)
{
    RTexture *rt;
    if (!readable(shared, 0x10)) return NULL;
    rt = (RTexture *)(uintptr_t)RD32(shared, 0x0C);
    for (RTexture *t = g_textures; t; t = t->next) if (t == rt) return rt;   /* ours and alive */
    return create_texture(shared);
}

static void release_texture(RTexture *rt)
{
    RTexture **pp;
    for (pp = &g_textures; *pp; pp = &(*pp)->next) {
        if (*pp == rt) {
            *pp = rt->next;
            if (readable(rt->shared, 0x10) && RD32(rt->shared, 0x0C) == (uint32_t)(uintptr_t)rt)
                *(void **)((uint8_t *)rt->shared + 0x0C) = NULL;
            if (rt->srv) ID3D11ShaderResourceView_Release(rt->srv);
            if (rt->tex) ID3D11Texture2D_Release(rt->tex);
            if (rt->nsrv) ID3D11ShaderResourceView_Release(rt->nsrv);
            if (rt->ntex) ID3D11Texture2D_Release(rt->ntex);
            if (rt->hsrv) ID3D11ShaderResourceView_Release(rt->hsrv);
            if (rt->htex) ID3D11Texture2D_Release(rt->htex);
            free(rt);
            return;
        }
    }
}

static void release_all_textures(void)
{
    while (g_textures) release_texture(g_textures);
}

/* ------------------------------------------------------------------ */
/* Lightmaps                                                            */
/* ------------------------------------------------------------------ */
/* Engine layout (see docs/renderer-interface.md, "Lightmaps"):
 *   world+0x08/+0x0C  light animation array (0x60 bytes each) and count
 *   world+0xF8        lightmap grid size (world units per texel)
 *   poly+0x0C/+0x10   list of {u16 anim, u16 entry} refs and count
 *   poly+0x14         flags; (flags >> 11) & 7 selects the lightmap axis frame
 *   poly+0x38         lightmap origin; poly+0x4C/+0x4D lightmap width/height
 *   anim+0x20         0 = baked colour frames (others are shadow-mask lights)
 *   anim+0x24         frame table: frame -> array of 0x18-byte entries
 *   anim+0x30         u16 entry count; +0x34/+0x38 frames A/B; +0x3C blend 0..255
 *   anim+0x40         float intensity
 *   entry+0 / +4      RLE data pointer / u16 byte size
 * RLE: a u32 0x00RRGGBB pixel; if bit 31 is set a u8 run length follows. */
#define LM_MAX_TEXELS 1024

/* Reference "up" vector per lightmap axis frame; P = R x N, Q = N x P. */
static const float k_lm_ref[6][3] = {
    { 0, 0, -1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, -1, 0 }, { 0, -1, 0 },
};

static void cross3(const float *a, const float *b, float *o)
{
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

static void rlog_dump(const char *tag, const void *p, UINT_PTR n);
static const uint8_t *obj_model(const uint8_t *o);
static uint32_t g_model_off;      /* model objects: Model pointer at +0x1F8 (AVP2) or +0x1FC (PH) */
static int g_skin_normalize = 1;  /* cvar avp2m_skinnorm: normalise vertex weights that do not sum to 1 */
static int lm_decode(const uint8_t *src, uint32_t size, uint32_t *dst, uint32_t count)
{
    const uint8_t *end = src + size;
    uint32_t outn = 0;
    if (!src || !size || !readable(src, size)) return 0;
    while (src + 4 <= end) {
        uint32_t px = *(const uint32_t *)src, run = 1, k;
        src += 4;
        if (px & 0x80000000u) {
            if (src >= end) return 0;
            run = *src++;
            px &= 0x7FFFFFFFu;
        }
        if (outn + run > LM_MAX_TEXELS) return 0;
        for (k = 0; k < run; k++) dst[outn++] = px;
    }
    return outn >= count;
}

static const uint8_t *lm_entry(const uint8_t *anim, int frame, uint32_t entry)
{
    const uint8_t *frames = RDPTR(anim, 0x24), *fr;
    if (frame < 0 || frame > 65535 || !readable(frames, (UINT_PTR)(frame + 1) * 4)) return NULL;
    fr = RDPTR(frames, frame * 4);
    if (!readable(fr, (UINT_PTR)(entry + 1) * 0x18)) return NULL;
    return fr + entry * 0x18;
}



/* Shadow-mask entries: bytes are run lengths of alternating states over the w*h texels
 * (e.g. 15x15 = 30 bytes summing to 225). Output 255 for lit texels, 0 for shadowed.
 * avp2m_shadowfirst picks the state of the first run (default 1 = lit). */
static int g_shadow_first = 0;   /* stock FUN_10032503 starts with the shadow state (0), then 255 */
static int lm_decode_mask(const uint8_t *src, uint32_t size, uint32_t *dst, uint32_t count)
{
    uint32_t outn = 0, i, k;
    int lit = g_shadow_first;
    if (!src || !size || !readable(src, size)) return 0;
    for (i = 0; i < size && outn < count; i++) {
        uint32_t run = src[i];
        for (k = 0; k < run && outn < count; k++) dst[outn++] = lit ? 255u : 0u;
        lit = !lit;
    }
    while (outn < count) dst[outn++] = lit ? 255u : 0u;   /* tail, if the stream stops early */
    return 1;
}

/* Shadow-mask light animations (anim +0x20 != 0): the frame entry is a per-texel mask; the light is a
 * point light at anim +0x44 (xyz), colour +0x50 (0-255 floats), radius +0x5C. Turns the decoded mask
 * in m into colour texels. avp2m_shadowlm 1: colour x mask (mask taken to include falloff);
 * 2: colour x mask x (1 - d/r) x N.L. */
static int g_shadow_lm = 3;
static float g_light_saturate = 1.0f;   /* engine console variable LightSaturate (stock default 1) */   /* 3 = stock: colour x mask x clamp(LightSaturate x (1 - d^2/r^2)) */
static void shadow_light(const uint8_t *world, const uint8_t *poly, const uint8_t *anim, uint32_t w, uint32_t h,
                         float inten, uint32_t *m)
{
    const float *L = (const float *)(anim + 0x44), *col = (const float *)(anim + 0x50);
    float rad = *(const float *)(anim + 0x5C), grid = 16.0f, P[3], Q[3], N[3], O[3];
    const float *plane = (const float *)RDPTR(poly, 0x28);
    uint32_t axis = ((uint32_t)*(const uint16_t *)(poly + 0x14) >> 11) & 7, x, y;
    static int slog;
    if (readable(world, 0xFC)) grid = *(const float *)(world + 0xF8);
    if (!(grid > 0.01f && grid < 4096.0f)) grid = 16.0f;
    if (axis > 5 || !readable(plane, 12)) axis = 0;
    memcpy(N, plane, sizeof N);
    cross3(k_lm_ref[axis], N, P);
    cross3(N, P, Q);
    memcpy(O, poly + 0x38, sizeof O);
    if (inten > 1.0f) inten = 1.0f;
    if (slog < 6) {
        uint32_t i, a0 = 0xFFFFFFFFu, a1 = 0;
        for (i = 0; i < w * h; i++) { if (m[i] < a0) a0 = m[i]; if (m[i] > a1) a1 = m[i]; }
        rlog("shadow mask raw: min %08lx max %08lx first %08lx", (unsigned long)a0, (unsigned long)a1, (unsigned long)m[0]);
    }
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        uint32_t i = y * w + x, mk = m[i] & 0xFF, o = 0;
        float f = (float)mk / 255.0f * inten;
        int k;
        if (g_shadow_lm == 3) {   /* stock FUN_100338d0: 64-step table of min(1, LightSaturate x (1 - d^2/r^2)) */
            float p[3], d2 = 0, t;
            for (k = 0; k < 3; k++) { float dd; p[k] = O[k] + grid * ((float)x * P[k] + (float)y * Q[k]); dd = L[k] - p[k]; d2 += dd * dd; }
            if (!(rad > 0) || d2 >= rad * rad) f = 0;
            else {
                t = (float)(int)(63.0f * (1.0f - d2 / (rad * rad))) / 63.0f * g_light_saturate;
                f *= t > 1.0f ? 1.0f : t;
            }
        } else if (g_shadow_lm == 2) {
            float p[3], d[3], dist, att, ndl;
            for (k = 0; k < 3; k++) { p[k] = O[k] + grid * ((float)x * P[k] + (float)y * Q[k]); d[k] = L[k] - p[k]; }
            dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-4f;
            att = rad > 0 ? 1.0f - dist / rad : 0;
            ndl = (d[0] * N[0] + d[1] * N[1] + d[2] * N[2]) / dist;
            f *= (att > 0 ? att : 0) * (ndl > 0 ? ndl : 0);
        }
        for (k = 0; k < 3; k++) {
            float c = col[k] * f;
            o |= (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : c) << (16 - 8 * k);
        }
        m[i] = o;
    }
    if (slog < 6) {
        uint32_t mn = 255, mx = 0, i;
        char nm[24];
        memcpy(nm, anim, 23); nm[23] = 0;
        slog++;
        for (i = 0; i < w * h; i++) { uint32_t v = m[i] & 0xFF; if (v < mn) mn = v; if (v > mx) mx = v; }
        rlog("shadow light %s: pos %d,%d,%d colour %d,%d,%d radius %d intensity x100 %d, %lux%lu texels, out blue %lu..%lu",
             nm, (int)L[0], (int)L[1], (int)L[2], (int)col[0], (int)col[1], (int)col[2], (int)rad,
             (int)(inten * 100), (unsigned long)w, (unsigned long)h, (unsigned long)mn, (unsigned long)mx);
    }
}

/* VisBSP duplicates: in most levels the VisBSP repeats surfaces of the main (PhysicsBSP) world without
 * lightmaps, and drawing both z-fights (a1s1: flickering unlit patches); in AVP2 m6s1 it also holds
 * surfaces found nowhere else. A set of (vertex position, plane normal) keys from the main world lets
 * the build skip VisBSP polygons whose corners mostly coincide with main-world corners on the same plane. */
static int g_visbsp_mode = 3;
/* VisBSP and the main world (PhysicsBSP): in most levels the VisBSP repeats main-world surfaces, with the
 * detailed textures the player sees (a1s1's grooved floor plates) but without lightmaps; the stock renderer
 * shows those VisBSP textures lit like the main world. In AVP2 m6s1 the VisBSP also holds surfaces found
 * nowhere else. Corner keys (rounded position + plane normal) match the two:
 *   mode 3 (default): a main-world polygon whose corners are mostly VisBSP corners is not drawn, and the
 *            VisBSP polygon over it borrows its lightmap; VisBSP-only polygons draw as they are;
 *   mode 2: skip VisBSP polygons that duplicate the main world; 1: draw both; 0: never draw the VisBSP. */
typedef struct LMInfo { const uint8_t *poly; int page, x, y, w, h; float O[3], P[3], Q[3]; } LMInfo;
static uint64_t *g_vkeys;          /* main-world corner keys */
static const uint8_t **g_vpoly;    /* main-world polygon per key */
static uint32_t g_vkey_cap;
static uint64_t *g_vvkeys;         /* VisBSP corner keys */
static const uint8_t **g_vvtex;    /* VisBSP surface texture handle per key */
static uint32_t g_vvkey_cap;
static LMInfo *g_lmi;              /* lightmap frame of main-world polygons, by polygon pointer */
static uint32_t g_lmi_cap;
static uint64_t vkey(const float *p, const float *n)
{
    uint64_t k = 0;
    int c;
    for (c = 0; c < 3; c++) {
        long q = lroundf(p[c]);
        if (q < -32767) q = -32767;
        if (q > 32767) q = 32767;
        k = (k << 16) | (uint64_t)(uint16_t)(q + 32768);
    }
    for (c = 0; c < 3; c++) {
        long q = lroundf((n[c] + 1.0f) * 15.0f);
        k = k * 31u + (uint64_t)(q & 31);
    }
    return k | 1u;   /* never 0 (0 = empty slot) */
}
static uint32_t khash(uint64_t k, uint32_t cap) { return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1); }
static void kset_add(uint64_t *t, const uint8_t **vals, uint32_t cap, uint64_t k, const uint8_t *v)
{
    uint32_t h = khash(k, cap);
    while (t[h] && t[h] != k) h = (h + 1) & (cap - 1);
    t[h] = k;
    if (vals) vals[h] = v;
}
static int kset_find(const uint64_t *t, uint32_t cap, uint64_t k)
{
    uint32_t h;
    if (!t || !cap) return -1;
    h = khash(k, cap);
    while (t[h]) { if (t[h] == k) return (int)h; h = (h + 1) & (cap - 1); }
    return -1;
}
static void lmi_put(const LMInfo *in)
{
    uint32_t h;
    if (!g_lmi || !g_lmi_cap) return;
    h = khash((uint64_t)(uintptr_t)in->poly, g_lmi_cap);
    while (g_lmi[h].poly && g_lmi[h].poly != in->poly) h = (h + 1) & (g_lmi_cap - 1);
    g_lmi[h] = *in;
}
static const LMInfo *lmi_get(const uint8_t *poly)
{
    uint32_t h;
    if (!g_lmi || !g_lmi_cap || !poly) return NULL;
    h = khash((uint64_t)(uintptr_t)poly, g_lmi_cap);
    while (g_lmi[h].poly) { if (g_lmi[h].poly == poly) return &g_lmi[h]; h = (h + 1) & (g_lmi_cap - 1); }
    return NULL;
}
static void vkeys_free(void)
{
    free(g_vkeys); free(g_vpoly); free(g_vvkeys); free(g_vvtex); free(g_lmi);
    g_vkeys = NULL; g_vpoly = NULL; g_vvkeys = NULL; g_vvtex = NULL; g_lmi = NULL;
    g_vkey_cap = g_vvkey_cap = g_lmi_cap = 0;
}
static uint32_t pow2_at_least(uint32_t n) { uint32_t c = 1024; while (c < n) c *= 2; return c; }
static int g_diag;               /* cvar avp2m_diag: per-frame traces (a_open dropship and lift) */
static int g_squarepx = 1;       /* cvar avp2m_squarepx (refreshed twice a second) */
static int g_mdl_nodepth;        /* cvar avp2m_mdlnodepth (diagnostics) */
static int g_raw_vc = 1;          /* cvar avp2m_rawvc: polygons with no lightmap and no light animation use the
                                     engine's vertex colours (loaded from the level, vertex +0x14 B,G,R) like stock */
/* stock gouraud colour ramp (avp2src ph/d3d_draw.cpp BUILD_RAMP on g_GammaTable*): x2 with Saturate, clamped per vertex */
static uint32_t gv_ramp(uint32_t c)
{
    int dbl = g_vc_sat < 0 ? g_lm_sat > 1.5f : g_vc_sat;
    uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    if (!dbl) return c;
    r *= 2; g *= 2; b *= 2;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (c & 0xFF000000u) | (r << 16) | (g << 8) | b;
}
static int g_visbsp_lm = 1;      /* cvar avp2m_visbsplm: VisBSP copies borrow the main-world lightmap (0: drawn unlit) */
static int g_poly_hiverts = 1;   /* cvar avp2m_hiverts: render vertex count (+0x56) like stock */
/* A world polygon's vertices, as the stock renderer reads them (0x100147b0): the list at +0x50 goes with the
   count at +0x56 (the render vertex count, which includes the vertices added to fix T-junctions). +0x54 is the
   count of the inline list at +0x58 (the simplified polygon). Using +0x54 with the +0x50 list dropped every added
   vertex: a_open's landing pad lost a corner of 180 of its 459 polygons (quads drawn as triangles, holes). */
static uint32_t poly_nverts(const uint8_t *poly)
{
    uint32_t hi = *(const uint16_t *)(poly + 0x56), lo = *(const uint16_t *)(poly + 0x54);
    return (g_poly_hiverts && hi >= 3 && hi <= 128 && hi >= lo) ? hi : lo;
}

/* The BSP the engine's visibility query walks: MainWorld vtable slot 1, GetVisBSP (thiscall). Stock
   (avp2src ph/tagnodes.cpp d3d_QueueAllObjects / d3d_TagVisibleLeaves) draws only that BSP's polygons, each
   with its own lightmap or, without one, its own vertex colours. */
typedef const uint8_t *(__attribute__((thiscall)) *GetVisBspFn)(const void *self);
static const uint8_t *engine_vis_bsp(const uint8_t *world)
{
    const uint8_t *vt;
    GetVisBspFn fn;
    if (!readable(world, 4) || !readable((vt = RDPTR(world, 0)), 8)) return NULL;
    fn = (GetVisBspFn)(uintptr_t)RD32(vt, 4);
    if (!readable((const void *)(uintptr_t)fn, 16)) return NULL;
    return fn(world);
}

/* The level polygons stock draws in normal play (AVP2-Reconstructed d3dren tagnodes.cpp d3d_TagVisibleLeaves,
   world de_mainworld.cpp SetupLeafPolies): the world tree query walks the VisBSP's leaves, and each leaf lists
   polygons of the level's BSPs by (world, poly) index, resolved to WorldPoly pointers at load. The VisBSP keeps
   them all in one array, WorldBsp +0x90 (m_LeafPolies) with the count at +0x94. Sorted here for lookups. */
static const uint8_t **g_leafpolys;
static uint32_t g_nleafpolys;
static int cmp_ptr(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)*(const uint8_t *const *)a, y = (uintptr_t)*(const uint8_t *const *)b;
    return x < y ? -1 : x > y;
}
static uint32_t leafpolys_build(const uint8_t *vis)
{
    const uint8_t *arr;
    uint32_t n, i, m = 0;
    free(g_leafpolys); g_leafpolys = NULL; g_nleafpolys = 0;
    if (!vis || !readable(vis, 0x98)) return 0;
    arr = RDPTR(vis, 0x90);
    n = RD32(vis, 0x94);
    if (!n || n > 4000000 || !readable(arr, (UINT_PTR)n * 4)) return 0;
    g_leafpolys = (const uint8_t **)malloc((size_t)n * sizeof *g_leafpolys);
    if (!g_leafpolys) return 0;
    for (i = 0; i < n; i++) {
        const uint8_t *pp = RDPTR(arr, i * 4);
        if (pp) g_leafpolys[m++] = pp;
    }
    qsort(g_leafpolys, m, sizeof *g_leafpolys, cmp_ptr);
    {   /* drop duplicates (a polygon can sit in several leaves) */
        uint32_t k = 0;
        for (i = 0; i < m; i++) if (!k || g_leafpolys[k - 1] != g_leafpolys[i]) g_leafpolys[k++] = g_leafpolys[i];
        m = k;
    }
    g_nleafpolys = m;
    return m;
}
static int leafpoly_has(const uint8_t *poly)
{
    return g_nleafpolys && bsearch(&poly, g_leafpolys, g_nleafpolys, sizeof *g_leafpolys, cmp_ptr) != NULL;
}

static void vkeys_build(const uint8_t *list, uint32_t nbsp)
{
    uint32_t b, pass, nmain = 0, nvis = 0, npoly = 0, first_vis = 0xFFFFFFFFu, last_main = 0;
    vkeys_free();
    for (b = 0; b < nbsp; b++) {   /* borrowing needs the main world built before the VisBSP */
        const uint8_t *entry = RDPTR(list, b * 4), *bsp;
        if (!readable(entry, 8) || !readable((bsp = RDPTR(entry, 4)), 0xA8)) continue;
        if ((RD32(bsp, 0x48) & 0x20) && b < first_vis) first_vis = b;
        if (RD32(bsp, 0x48) & 0x10) last_main = b;
    }
    if (g_visbsp_mode == 3 && first_vis != 0xFFFFFFFFu && first_vis < last_main) {
        rlog("world: VisBSP comes before the main world; using VisBSP mode 2");
        g_visbsp_mode = 2;
    }
    for (pass = 0; pass < 2; pass++) {
        for (b = 0; b < nbsp; b++) {
            const uint8_t *entry = RDPTR(list, b * 4), *bsp, *polies;
            uint32_t np, pi, info;
            if (!readable(entry, 8)) continue;
            bsp = RDPTR(entry, 4);
            if (!readable(bsp, 0xA8)) continue;
            info = RD32(bsp, 0x48);
            if (!(info & 0x30)) continue;   /* main world (0x10) and VisBSP (0x20) only */
            polies = RDPTR(bsp, 0xA0);
            np = RD32(bsp, 0xA4);
            if (np > 2000000 || !readable(polies, np * 4)) continue;
            for (pi = 0; pi < np; pi++) {
                const uint8_t *poly = RDPTR(polies, pi * 4), *vlist;
                const float *plane;
                uint32_t nv, k;
                if (!readable(poly, 0x58)) continue;
                vlist = RDPTR(poly, 0x50);
                nv = poly_nverts(poly);
                plane = (const float *)RDPTR(poly, 0x28);
                if (nv < 3 || nv > 128 || !readable(vlist, nv * 0x18) || !readable(plane, 12)) continue;
                if (pass == 0 && (info & 0x10)) npoly++;
                for (k = 0; k < nv; k++) {
                    const float *pp = (const float *)RDPTR(vlist + k * 0x18, 0);
                    if (!readable(pp, 12)) continue;
                    if (pass == 0) { if (info & 0x10) nmain++; else nvis++; }
                    else if (info & 0x10) kset_add(g_vkeys, g_vpoly, g_vkey_cap, vkey(pp, plane), poly);
                    else kset_add(g_vvkeys, g_vvtex, g_vvkey_cap, vkey(pp, plane),
                                  readable(RDPTR(poly, 0x2C), 0x30) ? (const uint8_t *)(uintptr_t)RD32(RDPTR(poly, 0x2C), 0x2C) : NULL);
                }
            }
        }
        if (pass == 0) {
            if (!nmain || !nvis) return;
            g_vkey_cap = pow2_at_least(nmain * 2);
            g_vvkey_cap = pow2_at_least(nvis * 2);
            g_lmi_cap = pow2_at_least(npoly * 2);
            g_vkeys = (uint64_t *)calloc(g_vkey_cap, sizeof *g_vkeys);
            g_vpoly = (const uint8_t **)calloc(g_vkey_cap, sizeof *g_vpoly);
            g_vvkeys = (uint64_t *)calloc(g_vvkey_cap, sizeof *g_vvkeys);
            g_vvtex = (const uint8_t **)calloc(g_vvkey_cap, sizeof *g_vvtex);
            g_lmi = (LMInfo *)calloc(g_lmi_cap, sizeof *g_lmi);
            if (!g_vkeys || !g_vpoly || !g_vvkeys || !g_vvtex || !g_lmi) { vkeys_free(); return; }
        }
    }
}
/* VisBSP polygon: returns the main-world polygon sharing most of its corners when at least half of
   its corners are main-world corners on the same plane, else NULL */
static const uint8_t *visbsp_match(const uint8_t *vlist, uint32_t nv, const float *plane)
{
    const uint8_t *cand[64];
    uint32_t cnt[64], nc = 0, k, j, hit = 0, best = 0;
    const uint8_t *bp = NULL;
    for (k = 0; k < nv; k++) {
        const float *pp = (const float *)RDPTR(vlist + k * 0x18, 0);
        int h;
        if (!readable(pp, 12) || (h = kset_find(g_vkeys, g_vkey_cap, vkey(pp, plane))) < 0) continue;
        hit++;
        for (j = 0; j < nc && cand[j] != g_vpoly[h]; j++) ;
        if (j == nc && nc < 64) { cand[nc] = g_vpoly[h]; cnt[nc++] = 0; }
        if (j < 64) cnt[j]++;
    }
    if (hit * 2 < nv) return NULL;
    for (j = 0; j < nc; j++) if (cnt[j] > best) { best = cnt[j]; bp = cand[j]; }
    return bp ? bp : (const uint8_t *)1;
}
/* main-world polygon whose corners are mostly VisBSP corners (the VisBSP draws it instead) */
static int main_covered(const uint8_t *vlist, uint32_t nv, const float *plane, uint32_t tex)
{
    /* only by VisBSP corners of a surface with the same texture: where the textures differ the stock
       look is the main world's (AVP2 a1s1 cutscene landing pad walls) */
    uint32_t k, hit = 0;
    int h;
    for (k = 0; k < nv; k++) {
        const float *pp = (const float *)RDPTR(vlist + k * 0x18, 0);
        if (readable(pp, 12) && (h = kset_find(g_vvkeys, g_vvkey_cap, vkey(pp, plane))) >= 0 &&
            (uint32_t)(uintptr_t)g_vvtex[h] == tex) hit++;
    }
    return hit * 2 >= nv;
}

/* Gather the poly's lightmap into out (w*h 0x00RRGGBB). Returns 1 if lit. */
static int lm_gather(const uint8_t *world, const uint8_t *poly, uint32_t w, uint32_t h, uint32_t *out)
{
    static uint32_t a[LM_MAX_TEXELS], b[LM_MAX_TEXELS];
    const uint8_t *anims = RDPTR(world, 0x08), *refs = RDPTR(poly, 0x0C);
    uint32_t nanim = RD32(world, 0x0C), nref = RD32(poly, 0x10), r, i, count = w * h;
    int got = 0;

    if (!nref || nref > 64 || nanim > 65535 || !readable(refs, nref * 4) ||
        !readable(anims, (UINT_PTR)nanim * 0x60)) return 0;
    for (r = 0; r < nref; r++) {
        uint32_t ai = ((const uint16_t *)(refs + r * 4))[0];
        uint32_t ei = ((const uint16_t *)(refs + r * 4))[1];
        const uint8_t *anim, *ea, *eb;
        int fa, fb, blend;
        float inten;
        if (ai >= nanim) continue;
        anim = anims + ai * 0x60;
        fa = (int)RD32(anim, 0x34);
        fb = (int)RD32(anim, 0x38);
        blend = (int)RD32(anim, 0x3C);
        inten = *(const float *)(anim + 0x40);
        if (fa == -1 || !(inten >= 0.02f)) continue;
        if (RD32(anim, 0x20) != 0) {   /* shadow-mask light: frames hold a mask, light from anim +0x44.. */
            if (!g_shadow_lm) continue;
            ea = lm_entry(anim, (blend >= 255 && fb >= 0) ? fb : fa, ei);
            if (!ea || !lm_decode_mask(RDPTR(ea, 0), *(const uint16_t *)(ea + 4), a, count)) continue;
            if (fa != fb && blend >= 1 && blend < 255 && fb >= 0) {   /* stock blends the two frames' masks */
                eb = lm_entry(anim, fb, ei);
                if (eb && lm_decode_mask(RDPTR(eb, 0), *(const uint16_t *)(eb + 4), b, count))
                    for (i = 0; i < count; i++)
                        a[i] = (uint32_t)((int)a[i] + ((((int)b[i] - (int)a[i]) * blend) >> 8));
            }
            shadow_light(world, poly, anim, w, h, inten, a);
            goto accumulate;
        }
        if (ei >= *(const uint16_t *)(anim + 0x30)) continue;
        if (fa == fb || blend < 1) {
            ea = lm_entry(anim, fa, ei);
            if (!ea || !lm_decode(RDPTR(ea, 0), *(const uint16_t *)(ea + 4), a, count)) continue;
        } else if (blend >= 255) {
            ea = lm_entry(anim, fb, ei);
            if (!ea || !lm_decode(RDPTR(ea, 0), *(const uint16_t *)(ea + 4), a, count)) continue;
        } else {
            ea = lm_entry(anim, fa, ei);
            eb = lm_entry(anim, fb, ei);
            if (!ea || !eb || !lm_decode(RDPTR(ea, 0), *(const uint16_t *)(ea + 4), a, count) ||
                !lm_decode(RDPTR(eb, 0), *(const uint16_t *)(eb + 4), b, count)) continue;
            for (i = 0; i < count; i++) {
                uint32_t o = 0; int sh;
                for (sh = 0; sh < 24; sh += 8) {
                    int ca = (a[i] >> sh) & 0xFF, cb = (b[i] >> sh) & 0xFF;
                    int c = ca + (((cb - ca) * blend) >> 8);
                    o |= (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : c) << sh;
                }
                a[i] = o;
            }
        }
    accumulate:
        if (!got) {
            memcpy(out, a, count * 4);
        } else {
            uint32_t scale = inten >= 1.0f ? 256u : (uint32_t)(inten * 256.0f);
            for (i = 0; i < count; i++) {
                uint32_t o = 0; int sh;
                for (sh = 0; sh < 24; sh += 8) {
                    uint32_t c = ((out[i] >> sh) & 0xFF) + ((((a[i] >> sh) & 0xFF) * scale) >> 8);
                    o |= (c > 255 ? 255 : c) << sh;
                }
                out[i] = o;
            }
        }
        got = 1;
    }
    return got;
}

/* Gouraud polys: a light animation entry with no lightmap carries per-vertex
 * colours as three byte arrays (entry+8/+12/+16 = R/G/B, entry+20 = count).
 * Output is R8G8B8A8 (alpha 0 = not lightmapped). */
static int lm_vertex_colors(const uint8_t *world, const uint8_t *poly, uint32_t nv, uint32_t *out)
{
    /* Same as the stock renderer (FUN_1002f780): every active animation adds its colours, saturating
       at 255; frames A and B are blended by the blend byte; intensity only switches an animation on
       (>= 0.02), it doesn't scale it. Scaling by intensity and ignoring frame B made flickering and
       fading lights pop on vertex-lit geometry. */
    const uint8_t *anims = RDPTR(world, 0x08), *refs = RDPTR(poly, 0x0C);
    uint32_t nanim = RD32(world, 0x0C), nref = RD32(poly, 0x10), r, k;
    uint32_t acc[128][3];
    int got = 0;

    if (!nv || nv > 128 || !nref || nref > 64 || !readable(refs, nref * 4) ||
        !readable(anims, (UINT_PTR)nanim * 0x60)) return 0;
    memset(acc, 0, sizeof acc);
    for (r = 0; r < nref; r++) {
        uint32_t ai = ((const uint16_t *)(refs + r * 4))[0];
        uint32_t ei = ((const uint16_t *)(refs + r * 4))[1];
        const uint8_t *anim, *ea, *eb;
        const uint8_t *ar[3], *br[3];
        uint32_t blend, n, c;
        float inten;
        int fa, fb;
        if (ai >= nanim) continue;
        anim = anims + ai * 0x60;
        inten = *(const float *)(anim + 0x40);
        fa = (int)RD32(anim, 0x34);
        fb = (int)RD32(anim, 0x38);
        if (fa == -1 || !(inten >= 0.02f) || RD32(anim, 0x20) != 0) continue;
        if (ei >= *(const uint16_t *)(anim + 0x30)) continue;
        blend = RD32(anim, 0x3C) & 0xFF;
        ea = lm_entry(anim, fa, ei);
        eb = (blend == 0 || fb == fa || fb < 0) ? ea : lm_entry(anim, fb, ei);
        if (blend == 255 && eb) ea = eb;
        if (!ea || !eb) continue;
        n = RD32(ea, 20) < RD32(eb, 20) ? RD32(ea, 20) : RD32(eb, 20);
        if (n > nv) n = nv;
        if (!n) continue;
        for (c = 0; c < 3; c++) {
            ar[c] = RDPTR(ea, 8 + c * 4);
            br[c] = RDPTR(eb, 8 + c * 4);
            if (!readable(ar[c], n) || !readable(br[c], n)) break;
        }
        if (c < 3) continue;
        for (k = 0; k < n; k++)
            for (c = 0; c < 3; c++) {
                uint32_t v = (ea == eb) ? ar[c][k]
                           : (ar[c][k] * (255 - blend) + br[c][k] * blend) / 255;
                acc[k][c] += v;
            }
        got = 1;
    }
    if (!got) return 0;
    for (k = 0; k < nv; k++) {
        uint32_t c0 = acc[k][0] > 255 ? 255 : acc[k][0], c1 = acc[k][1] > 255 ? 255 : acc[k][1];
        uint32_t c2 = acc[k][2] > 255 ? 255 : acc[k][2];
        out[k] = c0 | (c1 << 8) | (c2 << 16);   /* arrays are R, G, B */
    }
    return 1;
}

/* Shelf packer over LM_PAGE x LM_PAGE pages; CPU copies are uploaded at the end. */
typedef struct LMBuild {
    uint32_t **pix;          /* per page */
    int npages;
    int sx, sy, shelf_h;     /* cursor in current page */
} LMBuild;

static int lm_alloc(LMBuild *lb, int w, int h, int *page, int *x, int *y)
{
    if (w > LM_PAGE || h > LM_PAGE) return 0;
    if (lb->npages && lb->sx + w > LM_PAGE) { lb->sx = 0; lb->sy += lb->shelf_h; lb->shelf_h = 0; }
    if (!lb->npages || lb->sy + h > LM_PAGE) {
        uint32_t **np;
        if (lb->npages >= 16) return 0;
        np = (uint32_t **)realloc(lb->pix, (lb->npages + 1) * sizeof *np);
        if (!np) return 0;
        lb->pix = np;
        lb->pix[lb->npages] = (uint32_t *)malloc((size_t)LM_PAGE * LM_PAGE * 4);
        if (!lb->pix[lb->npages]) return 0;
        {   /* fill with mid grey so unlit gaps don't read as black holes */
            size_t k;
            for (k = 0; k < (size_t)LM_PAGE * LM_PAGE; k++) lb->pix[lb->npages][k] = 0xFF808080u;
        }
        lb->npages++;
        lb->sx = lb->sy = lb->shelf_h = 0;
    }
    *page = lb->npages - 1; *x = lb->sx; *y = lb->sy;
    lb->sx += w;
    if (h > lb->shelf_h) lb->shelf_h = h;
    return 1;
}

/* Place a w*h lightmap with a 1-texel clamped border; returns the inner origin. */
static int lm_place(LMBuild *lb, const uint32_t *src, int w, int h, int *page, int *ox, int *oy)
{
    int x0, y0, x, y;
    uint32_t *dst;
    if (!lm_alloc(lb, w + 2, h + 2, page, &x0, &y0)) return 0;
    dst = lb->pix[*page];
    for (y = -1; y <= h; y++) {
        int sy = y < 0 ? 0 : y >= h ? h - 1 : y;
        for (x = -1; x <= w; x++) {
            int sx = x < 0 ? 0 : x >= w ? w - 1 : x;
            dst[(size_t)(y0 + 1 + y) * LM_PAGE + (x0 + 1 + x)] = src[sy * w + sx] | 0xFF000000u;
        }
    }
    *ox = x0 + 1; *oy = y0 + 1;
    return 1;
}

static void lm_upload(RenderContext *rc, LMBuild *lb)
{
    int i;
    if (!lb->npages) return;
    rc->lmpages = (LMPage *)calloc((size_t)lb->npages, sizeof *rc->lmpages);
    if (rc->lmpages) rc->nlmpages = lb->npages;
    for (i = 0; i < lb->npages; i++) {
        D3D11_TEXTURE2D_DESC td;
        D3D11_SUBRESOURCE_DATA init;
        if (!rc->lmpages) break;
        memset(&td, 0, sizeof td);
        td.Width = td.Height = LM_PAGE;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;    /* animated lights update parts of it */
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        init.pSysMem = lb->pix[i];
        init.SysMemPitch = LM_PAGE * 4;
        init.SysMemSlicePitch = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &rc->lmpages[i].tex)))
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)rc->lmpages[i].tex, NULL,
                                                  &rc->lmpages[i].srv);
    }
    if (cvar_int("avp2m_lmdump", 0) && lb->pix[0]) {   /* write atlas page 0 as a BMP (diagnostics) */
        FILE *f = fopen("avp2m_lmpage0.bmp", "wb");
        if (f) {
            uint8_t hdr[54];
            uint32_t sz = LM_PAGE * LM_PAGE * 4;
            int32_t hh = -LM_PAGE;
            memset(hdr, 0, sizeof hdr);
            hdr[0] = 'B'; hdr[1] = 'M';
            *(uint32_t *)(hdr + 2) = 54 + sz; *(uint32_t *)(hdr + 10) = 54; *(uint32_t *)(hdr + 14) = 40;
            *(int32_t *)(hdr + 18) = LM_PAGE; memcpy(hdr + 22, &hh, 4);
            *(uint16_t *)(hdr + 26) = 1; *(uint16_t *)(hdr + 28) = 32; *(uint32_t *)(hdr + 34) = sz;
            fwrite(hdr, 1, 54, f);
            fwrite(lb->pix[0], 1, sz, f);
            fclose(f);
            rlog("lightmap atlas page 0 written to avp2m_lmpage0.bmp");
        }
    }
    for (i = 0; i < lb->npages; i++) free(lb->pix[i]);
    free(lb->pix);
    lb->pix = NULL;
    lb->npages = 0;
}

static void lm_release(RenderContext *rc)
{
    int i;
    for (i = 0; i < rc->nlmpages; i++) {
        SAFE_RELEASE(rc->lmpages[i].srv, ID3D11ShaderResourceView);
        SAFE_RELEASE(rc->lmpages[i].tex, ID3D11Texture2D);
    }
    free(rc->lmpages);
    rc->lmpages = NULL;
    rc->nlmpages = 0;
}

typedef struct BuildTri { int bsp; RTexture *tex; int lmpage; WVertex v[3]; uint32_t col[3]; int dyn; uint8_t corner[3]; uint8_t trans; uint8_t tool; uint8_t portal; uint8_t pvs; const uint8_t *poly; } BuildTri;

static int cmp_tri(const void *a, const void *b)
{
    const BuildTri *p = (const BuildTri *)a, *q = (const BuildTri *)b;
    uintptr_t x = (uintptr_t)p->tex, y = (uintptr_t)q->tex;
    if (p->bsp != q->bsp) return p->bsp - q->bsp;
    if (p->trans != q->trans) return (int)p->trans - (int)q->trans;
    if (p->tool != q->tool) return (int)p->tool - (int)q->tool;
    if (p->portal != q->portal) return (int)p->portal - (int)q->portal;
    if (x != y) return x < y ? -1 : 1;
    return (p->lmpage > q->lmpage) - (p->lmpage < q->lmpage);
}

/* Surface flags (LithTech; tentative names). */
#define SURF_INVISIBLE 0x04
#define SURF_SKY       0x10
#define SURF_TRANSPARENT 0x08   /* alpha-blended in a pass after the solid world (grates, glass, grime overlays) */
#define SURF_LIGHTMAP  0x80

/* 1 if the poly references a baked light animation other than LightAnim_BASE
 * (index 0); such polys are relit when the animation changes. */
static int poly_has_anim(const uint8_t *world, const uint8_t *poly)
{
    const uint8_t *anims = RDPTR(world, 0x08), *refs = RDPTR(poly, 0x0C);
    uint32_t nanim = RD32(world, 0x0C), nref = RD32(poly, 0x10), r;
    if (!nref || nref > 64 || !readable(refs, nref * 4) || !readable(anims, (UINT_PTR)nanim * 0x60)) return 0;
    for (r = 0; r < nref; r++) {
        uint32_t ai = ((const uint16_t *)(refs + r * 4))[0];
        uint32_t ei = ((const uint16_t *)(refs + r * 4))[1];
        const uint8_t *anim, *e;
        uint32_t nf, f, k;
        if (!ai || ai >= nanim) continue;
        anim = anims + ai * 0x60;
        if (RD32(anim, 0x20) != 0 || ei >= *(const uint16_t *)(anim + 0x30)) continue;
        nf = RD32(anim, 0x28);
        for (f = 0; f < nf && f < 64; f++) {   /* any frame with light for this poly */
            e = lm_entry(anim, (int)f, ei);
            if (!e) continue;
            if (RD32(e, 0) && *(const uint16_t *)(e + 4)) return 1;      /* lightmap data */
            {
                uint32_t nv = RD32(e, 20);
                const uint8_t *c0 = RDPTR(e, 8), *c1 = RDPTR(e, 12), *c2 = RDPTR(e, 16);
                if (nv && nv <= 64 && readable(c0, nv) && readable(c1, nv) && readable(c2, nv))
                    for (k = 0; k < nv; k++) if (c0[k] | c1[k] | c2[k]) return 1;
            }
        }
    }
    return 0;
}

static void build_world(RenderContext *rc)
{
    const uint8_t *world = (const uint8_t *)rc->world;
    const uint8_t *list, *vis_bsp = NULL;
    int bsp_trans = 0, portal = 0, inpvs = 0;
    float probe_x = (float)cvar_int("avp2m_probex", 0), probe_y = (float)cvar_int("avp2m_probey", 0),
          probe_z = (float)cvar_int("avp2m_probez", 0), probe_r = (float)cvar_int("avp2m_prober", 0);
    uint32_t nprobe = 0;
    char probe_name[40] = { 0 };
    {
        const char *pn = cvar_string("avp2m_probebsp");
        if (pn) { strncpy(probe_name, pn, sizeof probe_name - 1); }
    }
    uint32_t nbsp, b, total_polys = 0, skipped = 0, hidden = 0, untextured = 0, visdup = 0, visdraw = 0, viscov = 0, visborrow = 0, vistexdiff = 0, rawvc = 0, flatuv[3] = { 0, 0, 0 };
    int draw_untextured = cvar_int("avp2m_untextured", 0);   /* 1: draw texture-less surfaces white */
    g_shadow_lm = cvar_int("avp2m_shadowlm", 3);
    g_world_trans = cvar_int("avp2m_worldtrans", 1);
    g_sky_portal = cvar_int("avp2m_skyportal", 1);
    g_shadow_first = cvar_int("avp2m_shadowfirst", 0);
    g_gen_mips = cvar_int("avp2m_genmips", 1);
    g_twin_cull = cvar_int("avp2m_twincull", 1);
    g_mdl_cull = cvar_int("avp2m_mdlcull", 1);
    g_wm_pose = cvar_int("avp2m_wmpose", 1);
    g_poly_hiverts = cvar_int("avp2m_hiverts", 1);
    g_visbsp_lm = cvar_int("avp2m_visbsplm", 1);
    g_parity = cvar_int("avp2m_parity", 1) != 0;
    g_raw_vc = cvar_int("avp2m_rawvc", g_parity);
    g_vc_sat = cvar_int("avp2m_vcsat", g_parity ? -1 : 0);
    g_atest_skipfull = cvar_int("avp2m_atestskip", 1);
    g_world_atest = cvar_int("avp2m_worldatest", g_parity);
    g_t32 = cvar_int("32BitTextures", 0) != 0;
    g_mdl_atest = cvar_int("avp2m_mdlatest", g_parity);
    g_fullbright = cvar_int("avp2m_fullbright", g_parity);
    g_wt_obj = cvar_int("avp2m_wtobj", g_parity);
    g_dl_stock = cvar_int("avp2m_dlstock", g_parity);
    {   /* LightSaturate is the stock renderer's own console variable; same name, same default */
        const char *ls = cvar_string("LightSaturate");
        float v = (ls && *ls) ? (float)atof(ls) : 1.0f;
        g_light_saturate = (v > 0.01f && v <= 10.0f) ? v : 1.0f;
    }
    uint32_t fl[32], flc[32], nfl = 0;
    RTexture *flt[32][4];
    uint32_t nflt[32];
    int hide_mask = cvar_int("avp2m_hidemask", 0), hide_match = cvar_int("avp2m_hidematch", 0);
    BuildTri *tris = NULL;
    size_t cap = 0, n = 0, i;
    WVertex *verts;
    LMBuild lb;
    uint32_t lit = 0, lmfail = 0, gouraud = 0, dvcap = 0;
    double lmsum = 0;
    float grid = 1.0f;
    static uint32_t lmpix[LM_MAX_TEXELS];
    memset(&lb, 0, sizeof lb);

    rc->built = 1;
    if (!readable(world, 0x194)) { rlog("world: bad world pointer %p", (void *)world); return; }
    list = RDPTR(world, 0x18C);
    nbsp = RD32(world, 0x190);
    if (readable(world, 0xFC)) grid = *(const float *)(world + 0xF8);
    if (!(grid > 0.01f && grid < 4096.0f)) grid = 16.0f;
    rlog("world: %lu light animations, lightmap grid %d", (unsigned long)RD32(world, 0x0C), (int)grid);
    {   /* diagnostics: dump the light animation headers */
        const uint8_t *anims = RDPTR(world, 0x08);
        uint32_t na = RD32(world, 0x0C), ai;
        for (ai = 0; ai < na && ai < 8 && readable(anims, (ai + 1) * 0x60); ai++) {
            const uint32_t *d = (const uint32_t *)(anims + ai * 0x60);
            char nm[33]; int k;
            for (k = 0; k < 32; k++) { char ch = ((const char *)d)[k]; nm[k] = (ch >= 32 && ch < 127) ? ch : '.'; }
            nm[32] = 0;
            rlog("  anim %lu: [%s] 20=%08lx 24=%08lx 28=%08lx 2c=%08lx 30=%08lx 34=%ld 38=%ld 3c=%ld 40=%d/1000",
                 (unsigned long)ai, nm, (unsigned long)d[8], (unsigned long)d[9], (unsigned long)d[10],
                 (unsigned long)d[11], (unsigned long)d[12], (long)d[13], (long)d[14], (long)d[15],
                 (int)(((const float *)d)[16] * 1000));
            if (d[8] == 0) {   /* how much light frame 0 holds: entries with lightmap data, and vertex colour sums */
                uint32_t ne = *(const uint16_t *)((const uint8_t *)d + 0x30), e, nlm = 0, nvc = 0;
                unsigned long vsum = 0, vcnt = 0;
                for (e = 0; e < ne && e < 200000; e++) {
                    const uint8_t *en = lm_entry((const uint8_t *)d, 0, e);
                    uint32_t nv2, q;
                    if (!en) continue;
                    if (RD32(en, 0) && *(const uint16_t *)(en + 4)) nlm++;
                    nv2 = en[20];
                    if (nv2) {
                        const uint8_t *c0 = RDPTR(en, 8), *c1 = RDPTR(en, 12), *c2 = RDPTR(en, 16);
                        if (readable(c0, nv2) && readable(c1, nv2) && readable(c2, nv2)) {
                            nvc++;
                            for (q = 0; q < nv2; q++) { vsum += c0[q] + c1[q] + c2[q]; vcnt += 3; }
                        }
                    }
                }
                rlog("    frame 0: %lu entries, %lu with lightmap data, %lu with vertex colours (mean %lu)", (unsigned long)ne,
                     (unsigned long)nlm, (unsigned long)nvc, vcnt ? vsum / vcnt : 0UL);
            }
        }
    }
    if (nbsp > 4096 || !readable(list, nbsp * 4)) { rlog("world: bad bsp list %p n=%lu", (void *)list, (unsigned long)nbsp); return; }

    rc->bsps = (const uint8_t **)calloc(nbsp ? nbsp : 1, sizeof *rc->bsps);
    rc->bsp_xf = (const float **)calloc(nbsp ? nbsp : 1, sizeof *rc->bsp_xf);
    rc->sky = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wm = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wmvis = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wmown = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wmck = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wmadd = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->wmcol = (uint32_t *)calloc(nbsp ? nbsp : 1, 4);
    rc->wmlit = (uint8_t *)calloc(nbsp ? nbsp : 1, 1);
    rc->nbsps = (rc->bsps && rc->bsp_xf && rc->sky && rc->wm && rc->wmvis && rc->wmown && rc->wmck && rc->wmadd && rc->wmcol && rc->wmlit) ? nbsp : 0;
    {
        int vmode = cvar_int("avp2m_visbsp", g_parity ? 5 : 3);   /* see g_visbsp_mode; 5 = stock */
        uint32_t q;
        vis_bsp = engine_vis_bsp(world);
        for (q = 0; q < nbsp; q++) {
            const uint8_t *e2 = RDPTR(list, q * 4), *b2;
            if (!readable(e2, 8) || !readable((b2 = RDPTR(e2, 4)), 0xA8)) continue;
            if (b2 == vis_bsp) {
                char nm[24];
                memcpy(nm, b2 + 4, 23); nm[23] = 0;
                { int z; for (z = 0; z < 23 && nm[z]; z++) if (nm[z] < 32 || nm[z] > 126) { nm[z] = 0; break; } }
                rlog("world: engine vis BSP is bsp %lu '%s' info %08lx, %lu polygons", (unsigned long)q, nm,
                     (unsigned long)RD32(b2, 0x48), (unsigned long)RD32(b2, 0xA4));
                break;
            }
        }
        if (q == nbsp) { rlog("world: engine vis BSP %p is not in the BSP list", (const void *)vis_bsp); vis_bsp = NULL; }
        if (vmode == 4 && !vis_bsp) { rlog("world: avp2m_visbsp 4 needs the engine vis BSP; using mode 3"); vmode = 3; }
        if (vmode == 5) {
            uint32_t nl = leafpolys_build(vis_bsp);
            rlog("world: VisBSP leaves reference %lu level polygons (avp2m_visbsp 5)", (unsigned long)nl);
            if (!nl) { rlog("world: no leaf polygons; using VisBSP mode 3"); vmode = 3; }
        }
        g_visbsp_mode = vmode;
        if (vmode == 2 || vmode == 3) vkeys_build(list, nbsp); else vkeys_free();
    }
    for (b = 0; b < nbsp; b++) {
        const uint8_t *entry = RDPTR(list, b * 4), *bsp, *polies;
        uint32_t np, pi;
        if (!readable(entry, 8)) continue;
        bsp = RDPTR(entry, 4);
        if (!readable(bsp, 0xA8)) continue;
        if (rc->nbsps) rc->bsps[b] = bsp;
        /* WorldBsp +0x48 info flags: 0x14 main world (PhysicsBSP), 0x08 terrain, 0x20 VisBSP,
           0x02 world model (doors, water and AI volumes, sky pieces...) */
        /* VisBSP is drawn like the main world: in AVP2 m6s1 it holds 3151 polygons of real level geometry */
        if (rc->nbsps) rc->wm[b] = (RD32(bsp, 0x48) & 0x02) ? 1 : 0;
        {   /* diagnostics: BSP names and info words */
            static int nbl;
            if (nbl < 140 && !(RD32(bsp, 0x48) & 0x02)) {   /* the level's own BSPs, not world models */
                char nm[33]; int q2;
                nbl++;
                for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
                nm[q2] = 0;
                rlog("  bsp %lu '%s' +48 %08lx +4c %08lx +50 %08lx polys %lu", (unsigned long)b, nm, (unsigned long)RD32(bsp, 0x48),
                     (unsigned long)RD32(bsp, 0x4C), (unsigned long)RD32(bsp, 0x50), (unsigned long)RD32(bsp, 0xA4));
            }
        }
        polies = RDPTR(bsp, 0xA0);
        np = RD32(bsp, 0xA4);
        if (np > 2000000 || !readable(polies, np * 4)) { skipped++; continue; }
        bsp_trans = 0;
        if ((RD32(bsp, 0x48) & 0x02) && np) {
            /* stock (avp2src mr_ProcessWorldModel / d3d_ProcessWorldModel): a world model is translucent, all of
               it, when its first polygon's surface has SURF_TRANSLUCENT (0x08) */
            const uint8_t *p1 = RDPTR(polies, 0), *s1 = readable(p1, 0x30) ? RDPTR(p1, 0x2C) : NULL;
            if (readable(s1, 0x34) && (RD32(s1, 0x30) & SURF_TRANSPARENT)) { bsp_trans = 1; if (rc->nbsps) rc->wmadd[b] |= 2; }
            if (readable(s1, 0x34) && (RD32(s1, 0x30) & 0x80000) && rc->nbsps) rc->wmadd[b] |= 1;
        }
        for (pi = 0; pi < np; pi++) {
            const uint8_t *poly = RDPTR(polies, pi * 4), *vlist, *surface, *v0;
            const float *plane, *p0;
            uint32_t nv, k, sflags;
            RTexture *tex = NULL;
            float iw = 1.0f / 64, ih = 1.0f / 64;
            int lmpage = -1, lmx = 0, lmy = 0, have_vc = 0, dyn = -1;
            int covered = 0, lmw = 0, lmh = 0, probe_this = 0, unlit_full = 0;
            const uint8_t *borrow = NULL;
            uint32_t vcols[128];
            float P[3] = { 0, 0, 0 }, Q[3] = { 0, 0, 0 }, O[3] = { 0, 0, 0 };
            if (!readable(poly, 0x58)) { skipped++; continue; }
            vlist = RDPTR(poly, 0x50);
            nv = poly_nverts(poly);
            plane = (const float *)RDPTR(poly, 0x28);
            surface = RDPTR(poly, 0x2C);
            if (nv < 3 || nv > 128 || !readable(vlist, nv * 0x18) || !readable(plane, 12) ||
                !readable(surface, 0x34)) { skipped++; continue; }
            sflags = RD32(surface, 0x30);
            {   /* diagnostics: distinct surface flag values in this world */
                uint32_t q;
                for (q = 0; q < nfl && fl[q] != sflags; q++) ;
                if (q < nfl) flc[q]++; else if (nfl < 32) { fl[nfl] = sflags; flc[nfl] = 1; nflt[nfl++] = 0; q = nfl - 1; } else q = 99;
                if (q < 32) {
                    RTexture *t0 = get_texture((void *)(uintptr_t)RD32(surface, 0x2C));
                    uint32_t z;
                    for (z = 0; z < nflt[q] && flt[q][z] != t0; z++) ;
                    if (z == nflt[q] && z < 4 && t0) flt[q][nflt[q]++] = t0;
                }
            }
            if (probe_r > 0 || probe_name[0]) {   /* diagnostics (avp2m_probex/y/z/r, avp2m_probebsp): every polygon near a point, and its fate */
                const float *pp0 = (const float *)RDPTR(vlist, 0);
                float cx = 0, cy = 0, cz = 0;
                uint32_t q6;
                for (q6 = 0; q6 < nv; q6++) {
                    const float *pq = (const float *)RDPTR(vlist, q6 * 0x18);
                    if (!readable(pq, 12)) break;
                    cx += pq[0]; cy += pq[1]; cz += pq[2];
                }
                cx /= nv; cy /= nv; cz /= nv;
                (void)pp0;
                if (nprobe < 3000 && ((probe_name[0] && strncmp((const char *)bsp + 4, probe_name, strlen(probe_name)) == 0) ||
                    (probe_r > 0 && fabsf(cx - probe_x) < probe_r && fabsf(cy - probe_y) < probe_r && fabsf(cz - probe_z) < probe_r &&
                     strncmp((const char *)bsp + 4, "AIVolume", 8) != 0))) {
                    probe_this = 1;
                    RTexture *tq = get_texture((void *)(uintptr_t)RD32(surface, 0x2C));
                    char nm[33]; int q2;
                    for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
                    nm[q2] = 0;
                    nprobe++;
                    if ((sflags & SURF_LIGHTMAP) && readable(poly, 0x50)) {   /* lightmap coordinates of this polygon */
                        uint32_t lw2 = poly[0x4C], lh2 = poly[0x4D], ax2 = ((uint32_t)*(const uint16_t *)(poly + 0x14) >> 11) & 7, q7;
                        float P2[3], Q2[3], umin = 1e9f, umax = -1e9f, vmin = 1e9f, vmax = -1e9f;
                        const float *O2 = (const float *)(poly + 0x38);
                        if (ax2 < 6) {
                            cross3(k_lm_ref[ax2], plane, P2);
                            cross3(plane, P2, Q2);
                            for (q7 = 0; q7 < nv; q7++) {
                                const float *pq = (const float *)RDPTR(vlist, q7 * 0x18);
                                float d0, d1, d2, tu, tv;
                                if (!readable(pq, 12)) break;
                                d0 = pq[0] - O2[0]; d1 = pq[1] - O2[1]; d2 = pq[2] - O2[2];
                                tu = (d0 * P2[0] + d1 * P2[1] + d2 * P2[2]) / grid;
                                tv = (d0 * Q2[0] + d1 * Q2[1] + d2 * Q2[2]) / grid;
                                if (tu < umin) umin = tu; if (tu > umax) umax = tu;
                                if (tv < vmin) vmin = tv; if (tv > vmax) vmax = tv;
                            }
                            rlog("probe lm: %lux%lu axis %lu O %d,%d,%d u %d..%d v %d..%d (x10)", (unsigned long)lw2, (unsigned long)lh2,
                                 (unsigned long)ax2, (int)O2[0], (int)O2[1], (int)O2[2], (int)(umin * 10), (int)(umax * 10), (int)(vmin * 10), (int)(vmax * 10));
                        }
                    }
                    if (probe_name[0]) {   /* every corner, for an offline rebuild */
                        char vb[600]; int o2 = 0; uint32_t q8;
                        for (q8 = 0; q8 < nv && q8 < 12 && o2 < 560; q8++) {
                            const float *pq = (const float *)RDPTR(vlist, q8 * 0x18);
                            if (!readable(pq, 12)) break;
                            o2 += snprintf(vb + o2, sizeof vb - o2, " %.1f,%.1f,%.1f", pq[0], pq[1], pq[2]);
                        }
                        rlog("probe verts:%s", vb);
                    }
                    rlog("probe: bsp %lu '%s' info %08lx poly at %d,%d,%d normal x100 %d,%d,%d nv %lu flags %08lx tex %p %lux%lu fmt %lu mean %06lx cut50 %lu%% dtx %lx%s",
                         (unsigned long)b, nm, (unsigned long)RD32(bsp, 0x48), (int)cx, (int)cy, (int)cz,
                         (int)(plane[0] * 100), (int)(plane[1] * 100), (int)(plane[2] * 100), (unsigned long)nv,
                         (unsigned long)sflags, (void *)tq, tq ? (unsigned long)tq->w : 0ul, tq ? (unsigned long)tq->h : 0ul,
                         tq ? (unsigned long)tq->fmt : 0ul, tq ? (unsigned long)tq->mean : 0ul, tq ? (unsigned long)tq->cut50 : 0ul, tq ? (unsigned long)tq->dtxflags : 0ul,
                         (sflags & SURF_SKY) ? " SKY-skipped" : (sflags & SURF_INVISIBLE) ? " INVISIBLE-skipped" : "");
                }
            }
            portal = 0;
            if (sflags & SURF_INVISIBLE) { hidden++; continue; }
            if (sflags & SURF_SKY) {
                /* sky portals: stock shows the sky through them and nothing that lies behind (outside the level);
                   they are kept as depth-only surfaces drawn before the level (avp2m_skyportal) */
                if (!g_sky_portal || (RD32(bsp, 0x48) & 0x02)) { hidden++; continue; }
                portal = 1;
            }
            {   /* diagnostics: polygons whose texture coordinates are all the same (texture shows as one colour) */
                static int dglog;
                static const void *dgw;
                uint32_t q3, same = 1;
                const float *uv0 = (const float *)(vlist + 4);
                if (dgw != world) { dgw = world; dglog = 0; }
                for (q3 = 1; q3 < nv; q3++) {
                    const float *uvq = (const float *)(vlist + q3 * 0x18 + 4);
                    if (fabsf(uvq[0] - uv0[0]) > 0.01f || fabsf(uvq[1] - uv0[1]) > 0.01f) { same = 0; break; }
                }
                if (same) {
                    flatuv[(RD32(bsp, 0x48) & 0x20) ? 1 : (RD32(bsp, 0x48) & 0x10) ? 0 : 2]++;
                    if (dglog < 10) {
                        const float *pp = (const float *)RDPTR(vlist, 0);
                        RTexture *t3 = get_texture((void *)(uintptr_t)RD32(surface, 0x2C));
                        dglog++;
                        rlog("flat-uv poly: bsp %lu info %08lx flags %08lx tex %lux%lu uv %d,%d at %d,%d,%d nv %lu", (unsigned long)b,
                             (unsigned long)RD32(bsp, 0x48), (unsigned long)sflags, t3 ? (unsigned long)t3->w : 0ul, t3 ? (unsigned long)t3->h : 0ul,
                             (int)uv0[0], (int)uv0[1], readable(pp, 12) ? (int)pp[0] : 0, readable(pp, 12) ? (int)pp[1] : 0,
                             readable(pp, 12) ? (int)pp[2] : 0, (unsigned long)nv);
                    }
                }
            }
            covered = 0;
            borrow = NULL;
            inpvs = 0;
            if (portal) {
                /* every copy is kept: depth only, duplicates do no harm */
            } else if (g_visbsp_mode == 5) {
                /* avp2m_visbsp 5: as stock in play, the level's own BSPs (main world, terrain, VisBSP) draw only
                   the polygons the VisBSP's leaves list; world models (0x02) draw as before */
                if ((RD32(bsp, 0x48) & 0x3C) && !(RD32(bsp, 0x48) & 0x02)) {
                    if (!leafpoly_has(poly)) { visdup++; continue; }
                    visdraw++;
                    inpvs = 1;
                }
            } else if (g_visbsp_mode == 4) {
                /* avp2m_visbsp 4: as stock, only the engine's vis BSP among the main world and VisBSP */
                if ((RD32(bsp, 0x48) & 0x30) && bsp != vis_bsp) { visdup++; continue; }
                if (RD32(bsp, 0x48) & 0x30) visdraw++;
            } else if (RD32(bsp, 0x48) & 0x20) {   /* VisBSP */
                const uint8_t *m = g_visbsp_mode >= 2 ? visbsp_match(vlist, nv, plane) : NULL;
                if (g_visbsp_mode == 0 || (g_visbsp_mode == 2 && m)) { visdup++; continue; }
                if (g_visbsp_mode == 3 && m && m != (const uint8_t *)1) {
                    const uint8_t *ms = RDPTR(m, 0x2C);
                    if (readable(ms, 0x30) && RD32(ms, 0x2C) != RD32(surface, 0x2C)) { visdup++; vistexdiff++; continue; }
                    borrow = m;
                }
                visdraw++;
            } else if (g_visbsp_mode == 3 && (RD32(bsp, 0x48) & 0x10) && main_covered(vlist, nv, plane, RD32(surface, 0x2C))) {
                covered = 1;   /* lightmap still placed (the VisBSP borrows it), triangles not emitted */
            }
            /* lit = lightmapped, vertex-lit, flat-shaded or fullbright; the water/occluder tool brushes
               of PH exh3s2 have none of these (flags 0x101) */
            if (rc->nbsps && (sflags & (0x20 | 0x40 | SURF_LIGHTMAP | 0x800 | 0x1000))) rc->wmlit[b] = 1;
            if (hide_mask && (sflags & (uint32_t)hide_mask) == (uint32_t)hide_match) { hidden++; continue; }   /* diagnostics */
            tex = get_texture((void *)(uintptr_t)RD32(surface, 0x2C));
            if (tex) { iw = 1.0f / (float)tex->w; ih = 1.0f / (float)tex->h; }
            else {
                static int ulog;
                untextured++;
                if (ulog < 12) {
                    ulog++;
                    const float *vp0 = (const float *)RDPTR(vlist, 0);
                    int px = 0, py = 0, pz = 0;
                    if (readable(vp0, 12)) { px = (int)vp0[0]; py = (int)vp0[1]; pz = (int)vp0[2]; }
                    rlog("untextured poly: bsp %lu surface flags %08lx texture handle %08lx nv %lu at %d,%d,%d",
                         (unsigned long)b, (unsigned long)sflags, (unsigned long)RD32(surface, 0x2C), (unsigned long)nv, px, py, pz);
                }
                /* Surfaces with no texture at all (handle 0) are not drawn: in Primal Hunt's exp1s1 they are
                   large blocker brushes (flags 0x01000160) that covered the sky in white. A texture that
                   exists but failed to load still draws, untextured, so missing art stays visible. */
                if (!RD32(surface, 0x2C) && !draw_untextured) { hidden++; continue; }
            }
            if ((sflags & SURF_LIGHTMAP) && readable(poly, 0x50)) {
                uint32_t lw = poly[0x4C], lh = poly[0x4D];
                uint32_t axis = ((uint32_t)*(const uint16_t *)(poly + 0x14) >> 11) & 7;
                if (lw && lh && lw * lh <= LM_MAX_TEXELS && axis < 6) {
                    int anim = poly_has_anim(world, poly), got = lm_gather(world, poly, lw, lh, lmpix);
                    if (!got && anim) { memset(lmpix, 0, lw * lh * 4); got = 1; }   /* dark now, may light up */
                    if (probe_this && got) {
                        uint32_t q9, sr = 0, sg = 0, sb2 = 0, mx = 0, nn = lw * lh;
                        for (q9 = 0; q9 < nn; q9++) {
                            uint32_t r9 = (lmpix[q9] >> 16) & 255, g9 = (lmpix[q9] >> 8) & 255, b9 = lmpix[q9] & 255;
                            sr += r9; sg += g9; sb2 += b9;
                            if (r9 + g9 + b9 > mx) mx = r9 + g9 + b9;
                        }
                        rlog("probe lmmean: %lu,%lu,%lu over %lu texels, brightest sum %lu", (unsigned long)(sr / nn), (unsigned long)(sg / nn),
                             (unsigned long)(sb2 / nn), (unsigned long)nn, (unsigned long)mx);
                    }
                    if (got && lm_place(&lb, lmpix, (int)lw, (int)lh, &lmpage, &lmx, &lmy)) {
                        if (anim) {
                            if ((rc->ndlm & 255) == 0) rc->dlm = (struct DynLM *)realloc(rc->dlm, (rc->ndlm + 256) * sizeof *rc->dlm);
                            if (rc->dlm) {
                                struct DynLM *d = &rc->dlm[rc->ndlm++];
                                d->poly = poly; d->page = lmpage; d->x = lmx; d->y = lmy; d->w = (int)lw; d->h = (int)lh;
                            }
                        }
                        cross3(k_lm_ref[axis], plane, P);
                        cross3(plane, P, Q);
                        memcpy(O, poly + 0x38, sizeof O);
                        {
                            uint32_t k, sum = 0;
                            for (k = 0; k < lw * lh; k++)
                                sum += ((lmpix[k] >> 16) & 0xFF) + ((lmpix[k] >> 8) & 0xFF) + (lmpix[k] & 0xFF);
                            lmsum += (double)sum / (3.0 * lw * lh);
                        }
                        lit++;
                    } else {
                        lmpage = -1;
                        lmfail++;
                    }
                }
            }
            if (lmpage >= 0 && (RD32(bsp, 0x48) & 0x10) && g_visbsp_mode == 3) {
                LMInfo li;
                li.poly = poly; li.page = lmpage; li.x = lmx; li.y = lmy; li.w = poly[0x4C]; li.h = poly[0x4D];
                memcpy(li.O, O, sizeof O); memcpy(li.P, P, sizeof P); memcpy(li.Q, Q, sizeof Q);
                lmi_put(&li);
            }
            if (covered && lmpage < 0) covered = 0;   /* nothing to lend: keep the main-world polygon */
            if (covered) { viscov++; continue; }
            if (borrow && lmpage < 0 && g_visbsp_lm == 2) {
                /* avp2m_visbsplm 2 (test): the VisBSP copy keeps the engine's own vertex colours (vertex
                   +0x14..+0x16, B,G,R), which stock 0x1002329f feeds through its light ramps for every
                   world polygon it draws */
                uint32_t q;
                visborrow++;
                for (q = 0; q < nv && q < 128; q++) {
                    const uint8_t *vr = vlist + q * 0x18;
                    vcols[q] = ((uint32_t)vr[0x16] << 16) | ((uint32_t)vr[0x15] << 8) | vr[0x14];
                }
                have_vc = 1;
            } else if (borrow && lmpage < 0 && !g_visbsp_lm) {
                /* avp2m_visbsplm 0 (test): the VisBSP copy has no lightmap of its own; draw it unlit at texture
                   brightness, the way stock draws a surface without lightmap data, instead of lending it the
                   main-world surface's lightmap (the a_open hangar floor's is near black, stock shows it grey) */
                visborrow++;
                unlit_full = 1;
            } else if (borrow && lmpage < 0) {
                const LMInfo *li = lmi_get(borrow);
                if (li) {
                    lmpage = li->page; lmx = li->x; lmy = li->y; lmw = li->w; lmh = li->h;
                    memcpy(O, li->O, sizeof O); memcpy(P, li->P, sizeof P); memcpy(Q, li->Q, sizeof Q);
                    visborrow++;
                    {   /* diagnostics: VisBSP surface replacing a main-world surface with a different texture */
                        static int blog;
                        static const void *bw;
                        const uint8_t *ms = RDPTR(borrow, 0x2C);
                        if (bw != world) { bw = world; blog = 0; }
                        if (blog < 16 && readable(ms, 0x34) && RD32(ms, 0x2C) != RD32(surface, 0x2C)) {
                            RTexture *tv = get_texture((void *)(uintptr_t)RD32(surface, 0x2C)), *tm = get_texture((void *)(uintptr_t)RD32(ms, 0x2C));
                            const float *pp = (const float *)RDPTR(vlist, 0);
                            blog++;
                            rlog("visbsp swap at %d,%d,%d n %d,%d,%d: VisBSP flags %08lx tex %lux%lu#%06lx, main flags %08lx tex %lux%lu#%06lx",
                                 readable(pp, 12) ? (int)pp[0] : 0, readable(pp, 12) ? (int)pp[1] : 0, readable(pp, 12) ? (int)pp[2] : 0,
                                 (int)(plane[0] * 100), (int)(plane[1] * 100), (int)(plane[2] * 100),
                                 (unsigned long)sflags, tv ? (unsigned long)tv->w : 0ul, tv ? (unsigned long)tv->h : 0ul, tv ? (unsigned long)(tv->mean & 0xFFFFFF) : 0ul,
                                 (unsigned long)RD32(ms, 0x30), tm ? (unsigned long)tm->w : 0ul, tm ? (unsigned long)tm->h : 0ul, tm ? (unsigned long)(tm->mean & 0xFFFFFF) : 0ul);
                        }
                    }
                } else {   /* the main-world polygon kept its own drawing (no lightmap): skip the copy */
                    visdraw--; visdup++;
                    continue;
                }
            }
            /* Vertex colour stream: alpha 1 = lightmapped (colour unused); otherwise the
             * gouraud light from the light animations, or mid grey if there is none. */
            if (lmpage < 0 && !have_vc && (have_vc = lm_vertex_colors(world, poly, nv, vcols)) != 0) gouraud++;
            if (lmpage < 0 && !have_vc && !unlit_full && g_raw_vc && RD32(poly, 0x10) == 0) {
                /* no lightmap, no light animation: stock draws the colours the level gave each vertex */
                uint32_t q;
                for (q = 0; q < nv && q < 128; q++) {
                    const uint8_t *vr = vlist + q * 0x18;
                    vcols[q] = ((uint32_t)vr[0x16] << 16) | ((uint32_t)vr[0x15] << 8) | vr[0x14];
                }
                have_vc = 1;
                rawvc++;
            }
            if (have_vc) { uint32_t q; for (q = 0; q < nv && q < 128; q++) vcols[q] = gv_ramp(vcols[q]); }
            if (probe_this && nprobe < 3000) {
                const uint8_t *refs2 = RDPTR(poly, 0x0C);
                uint32_t nref2 = RD32(poly, 0x10);
                nprobe++;
                {   /* every light reference of this polygon */
                    const uint8_t *anims2 = RDPTR(world, 0x08);
                    uint32_t nanim2 = RD32(world, 0x0C), r2;
                    for (r2 = 0; r2 < nref2 && r2 < 16 && readable(refs2, nref2 * 4); r2++) {
                        uint32_t ai2 = ((const uint16_t *)(refs2 + r2 * 4))[0], ei2 = ((const uint16_t *)(refs2 + r2 * 4))[1];
                        const uint8_t *an;
                        char nm2[33];
                        if (ai2 >= nanim2 || !readable(anims2, (UINT_PTR)nanim2 * 0x60)) continue;
                        an = anims2 + ai2 * 0x60;
                        memcpy(nm2, an, 32); nm2[32] = 0;
                        { int z3; for (z3 = 0; z3 < 32 && nm2[z3]; z3++) if (nm2[z3] < 32 || nm2[z3] > 126) { nm2[z3] = 0; break; } }
                        rlog("probe ref: anim %lu '%s' entry %lu shadow %lu frames %d/%d blend %lu inten x100 %d pos %d,%d,%d col %d,%d,%d rad %d",
                             (unsigned long)ai2, nm2, (unsigned long)ei2, (unsigned long)RD32(an, 0x20), (int)RD32(an, 0x34), (int)RD32(an, 0x38),
                             (unsigned long)(RD32(an, 0x3C) & 0xFF), (int)(*(const float *)(an + 0x40) * 100),
                             (int)((const float *)(an + 0x44))[0], (int)((const float *)(an + 0x44))[1], (int)((const float *)(an + 0x44))[2],
                             (int)((const float *)(an + 0x50))[0], (int)((const float *)(an + 0x50))[1], (int)((const float *)(an + 0x50))[2],
                             (int)*(const float *)(an + 0x5C));
                    }
                }
                {   /* raw engine vertex colours (vertex +0x14..+0x16 B,G,R) and poly flags word +0x14 */
                    const uint8_t *va = vlist, *vb = vlist + 0x18 * (nv > 1), *vc2 = vlist + 0x18 * (nv > 2 ? 2 : 0);
                    rlog("probe raw: polyflags %04x vcol %02x%02x%02x %02x%02x%02x %02x%02x%02x borrow %d", (unsigned)*(const uint16_t *)(poly + 0x14),
                         va[0x16], va[0x15], va[0x14], vb[0x16], vb[0x15], vb[0x14], vc2[0x16], vc2[0x15], vc2[0x14], borrow ? 1 : 0);
                }
                rlog("probe light: lmpage %d nref %lu anim %d vc %d cols %06lx %06lx %06lx%s", lmpage, (unsigned long)nref2,
                     poly_has_anim(world, poly), have_vc, have_vc ? (unsigned long)(vcols[0] & 0xFFFFFF) : 0ul,
                     have_vc && nv > 1 ? (unsigned long)(vcols[1] & 0xFFFFFF) : 0ul, have_vc && nv > 2 ? (unsigned long)(vcols[2] & 0xFFFFFF) : 0ul,
                     readable(refs2, 4) ? "" : " (refs unreadable)");
            }
            dyn = -1;
            if (lmpage < 0 && poly_has_anim(world, poly)) {   /* vertex-lit and animated */
                if ((rc->ndgv & 255) == 0) rc->dgv = (struct DynGV *)realloc(rc->dgv, (rc->ndgv + 256) * sizeof *rc->dgv);
                if (rc->dgv) {
                    rc->dgv[rc->ndgv].poly = poly; rc->dgv[rc->ndgv].nv = nv; rc->dgv[rc->ndgv].first = rc->ndgv_cols;
                    rc->ndgv_cols += nv;
                    dyn = (int)rc->ndgv++;
                }
            }
            v0 = vlist;
            p0 = (const float *)RDPTR(v0, 0);
            if (!readable(p0, 12)) { skipped++; continue; }
            if (n + (nv - 2) > cap) {
                size_t ncap = cap ? cap * 2 : 32768;
                while (ncap < n + (nv - 2)) ncap *= 2;
                tris = (BuildTri *)realloc(tris, ncap * sizeof *tris);
                if (!tris) { rlog("world: out of memory"); return; }
                cap = ncap;
            }
            for (k = 1; k + 1 < nv; k++) {
                const uint8_t *vv[3];
                int c;
                vv[0] = v0;
                vv[1] = vlist + k * 0x18;
                vv[2] = vlist + (k + 1) * 0x18;
                tris[n].tex = tex;
                tris[n].bsp = (int)b;
                tris[n].lmpage = lmpage;
                tris[n].dyn = dyn;
                /* avp2m_worldtrans 2 (stock): whole translucent world models; the level's own BSPs are drawn solid.
                   1: every surface with SURF_TRANSLUCENT blended (the old way); 0: none */
                tris[n].trans = g_world_trans == 2 ? bsp_trans : (sflags & SURF_TRANSPARENT) && g_world_trans ? 1 : 0;
                /* no shading bit at all (not lightmapped, vertex-lit, flat or fullbright): editor tool
                   brushes such as the OCCLUDER walls in PH exh3s2; hidden outside the sky */
                tris[n].portal = (uint8_t)portal;
                tris[n].pvs = (uint8_t)inpvs;
                tris[n].poly = poly;
                tris[n].tool = portal ? 0 : (sflags & (0x20 | 0x40 | SURF_LIGHTMAP | 0x800 | 0x1000)) ? 0 : 1;
                tris[n].corner[0] = 0; tris[n].corner[1] = (uint8_t)k; tris[n].corner[2] = (uint8_t)(k + 1);
                tris[n].col[0] = lmpage >= 0 ? 0xFF000000u : have_vc ? vcols[0] : unlit_full ? 0x00FFFFFFu : 0x00808080u;
                tris[n].col[1] = lmpage >= 0 ? 0xFF000000u : have_vc ? vcols[k] : unlit_full ? 0x00FFFFFFu : 0x00808080u;
                tris[n].col[2] = lmpage >= 0 ? 0xFF000000u : have_vc ? vcols[k + 1] : unlit_full ? 0x00FFFFFFu : 0x00808080u;
                for (c = 0; c < 3; c++) {
                    const float *p = (const float *)RDPTR(vv[c], 0);
                    const float *uv = (const float *)(vv[c] + 4);
                    if (!readable(p, 12)) break;
                    tris[n].v[c].x = p[0]; tris[n].v[c].y = p[1]; tris[n].v[c].z = p[2];
                    tris[n].v[c].u = uv[0] * iw; tris[n].v[c].v = uv[1] * ih;
                    tris[n].v[c].rgba = 0;
                    if (lmpage >= 0) {
                        float d0 = p[0] - O[0], d1 = p[1] - O[1], d2 = p[2] - O[2];
                        float tu = (d0 * P[0] + d1 * P[1] + d2 * P[2]) / grid + 0.5f;
                        float tv = (d0 * Q[0] + d1 * Q[1] + d2 * Q[2]) / grid + 0.5f;
                        if (lmw > 0) {   /* borrowed lightmap: stay inside the main polygon's rectangle */
                            if (tu < 0.5f) tu = 0.5f;
                            if (tu > (float)lmw - 0.5f) tu = (float)lmw - 0.5f;
                            if (tv < 0.5f) tv = 0.5f;
                            if (tv > (float)lmh - 0.5f) tv = (float)lmh - 0.5f;
                        }
                        tris[n].v[c].lu = (tu + (float)lmx) / (float)LM_PAGE;
                        tris[n].v[c].lv = (tv + (float)lmy) / (float)LM_PAGE;
                    } else {
                        tris[n].v[c].lu = tris[n].v[c].lv = 0;
                    }
                }
                if (c == 3 && readable(plane, 12)) {
                    /* wind every triangle so its geometric normal is the polygon's plane normal: front faces are then
                       clockwise on screen, and the sky pass can drop the back faces as stock does (it draws a sky
                       polygon only when the sky camera is on the front side of its plane) */
                    float e1[3], e2[3], cx, cy, cz;
                    e1[0] = tris[n].v[1].x - tris[n].v[0].x; e1[1] = tris[n].v[1].y - tris[n].v[0].y; e1[2] = tris[n].v[1].z - tris[n].v[0].z;
                    e2[0] = tris[n].v[2].x - tris[n].v[0].x; e2[1] = tris[n].v[2].y - tris[n].v[0].y; e2[2] = tris[n].v[2].z - tris[n].v[0].z;
                    cx = e1[1] * e2[2] - e1[2] * e2[1]; cy = e1[2] * e2[0] - e1[0] * e2[2]; cz = e1[0] * e2[1] - e1[1] * e2[0];
                    if (cx * plane[0] + cy * plane[1] + cz * plane[2] < 0) {
                        WVertex tv = tris[n].v[1]; uint32_t tc = tris[n].col[1]; uint8_t tk = tris[n].corner[1];
                        tris[n].v[1] = tris[n].v[2]; tris[n].v[2] = tv;
                        tris[n].col[1] = tris[n].col[2]; tris[n].col[2] = tc;
                        tris[n].corner[1] = tris[n].corner[2]; tris[n].corner[2] = tk;
                    }
                }
                if (c == 3) n++;
            }
            total_polys++;
        }
    }

    if (n) {
        /* A texture seen on a tool brush (the OCCLUDER texture on PH's unlit water/occluder volumes) marks
           every surface using it as a tool brush: exh3s2 also has OCCLUDER brushes with ordinary lit flags. */
        RTexture *tooltex[16];
        size_t ntt = 0, nmarked = 0, z2;
        for (i = 0; i < n; i++)
            if (tris[i].tool && tris[i].tex && ntt < 16) {
                for (z2 = 0; z2 < ntt && tooltex[z2] != tris[i].tex; z2++) ;
                if (z2 == ntt) tooltex[ntt++] = tris[i].tex;
            }
        if (ntt)
            for (i = 0; i < n; i++)
                if (!tris[i].tool)
                    for (z2 = 0; z2 < ntt; z2++)
                        if (tris[i].tex == tooltex[z2]) { tris[i].tool = 1; nmarked++; break; }
        if (ntt) rlog("world: %lu tool-brush textures, %lu more triangles marked as tool brushes", (unsigned long)ntt, (unsigned long)nmarked);
        qsort(tris, n, sizeof *tris, cmp_tri);
        verts = (WVertex *)malloc(n * 3 * sizeof *verts);
        rc->batches = (DrawBatch *)calloc(n, sizeof *rc->batches);
        if (verts && rc->batches) {
            D3D11_BUFFER_DESC bd;
            D3D11_SUBRESOURCE_DATA init;
            rc->vcol = (uint32_t *)malloc(n * 3 * sizeof *rc->vcol);
            for (i = 0; i < n; i++) {
                memcpy(&verts[i * 3], tris[i].v, sizeof tris[i].v);
                if (rc->vcol) memcpy(&rc->vcol[i * 3], tris[i].col, sizeof tris[i].col);
                if (tris[i].dyn >= 0) {
                    int c;
                    if (rc->ndvert + 3 > dvcap) {
                        dvcap = dvcap ? dvcap * 2 : 3072;
                        rc->dvert = (struct DynVert *)realloc(rc->dvert, dvcap * sizeof *rc->dvert);
                        if (!rc->dvert) { rc->ndvert = 0; dvcap = 0; }
                    }
                    if (rc->dvert && rc->dgv)
                        for (c = 0; c < 3; c++) {
                            rc->dvert[rc->ndvert].vcol = (uint32_t)(i * 3 + c);
                            rc->dvert[rc->ndvert].col = rc->dgv[tris[i].dyn].first + tris[i].corner[c];
                            rc->ndvert++;
                        }
                }
                if (!rc->nbatches || rc->batches[rc->nbatches - 1].tex != tris[i].tex ||
                    rc->batches[rc->nbatches - 1].lmpage != tris[i].lmpage ||
                    rc->batches[rc->nbatches - 1].bsp != tris[i].bsp ||
                    rc->batches[rc->nbatches - 1].trans != (int)tris[i].trans ||
                    rc->batches[rc->nbatches - 1].tool != (int)tris[i].tool ||
                    rc->batches[rc->nbatches - 1].portal != (int)tris[i].portal) {
                    rc->batches[rc->nbatches].tool = tris[i].tool;
                    rc->batches[rc->nbatches].portal = tris[i].portal;
                    rc->batches[rc->nbatches].bsp = tris[i].bsp;
                    rc->batches[rc->nbatches].trans = tris[i].trans;
                    rc->batches[rc->nbatches].tex = tris[i].tex;
                    rc->batches[rc->nbatches].shared = tris[i].tex ? tris[i].tex->shared : NULL;
                    rc->batches[rc->nbatches].lmpage = tris[i].lmpage;
                    rc->batches[rc->nbatches].first = (UINT)(i * 3);
                    rc->batches[rc->nbatches].bmin[0] = rc->batches[rc->nbatches].bmin[1] = rc->batches[rc->nbatches].bmin[2] = 1e30f;
                    rc->batches[rc->nbatches].bmax[0] = rc->batches[rc->nbatches].bmax[1] = rc->batches[rc->nbatches].bmax[2] = -1e30f;
                    rc->nbatches++;
                }
                rc->batches[rc->nbatches - 1].count += 3;
                {   /* bounding box (in the BSP's own space) */
                    DrawBatch *db = &rc->batches[rc->nbatches - 1];
                    int c2;
                    for (c2 = 0; c2 < 3; c2++) {
                        const float pv[3] = { tris[i].v[c2].x, tris[i].v[c2].y, tris[i].v[c2].z };
                        int a2;
                        for (a2 = 0; a2 < 3; a2++) {
                            if (pv[a2] < db->bmin[a2]) db->bmin[a2] = pv[a2];
                            if (pv[a2] > db->bmax[a2]) db->bmax[a2] = pv[a2];
                        }
                    }
                }
            }
            memset(&bd, 0, sizeof bd);
            bd.ByteWidth = (UINT)(n * 3 * sizeof(WVertex));
            bd.Usage = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            init.pSysMem = verts;
            init.SysMemPitch = init.SysMemSlicePitch = 0;
            if (SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &bd, &init, &rc->vb))) rc->vcount = (UINT)(n * 3);
            memset(&bd, 0, sizeof bd);
            bd.ByteWidth = (UINT)(n * 3 * 4);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            init.pSysMem = rc->vcol;
            if (!rc->vcol || FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, &init, &rc->cvb))) {
                SAFE_RELEASE(rc->vb, ID3D11Buffer);
                rc->vcount = 0;
            }
        }
        if (rc->vcount) rc->cpuv = verts; else free(verts);
        if (rc->vcount) {   /* avp2m_pvs: which triangles belong to polygons the leaves list */
            uint32_t npv = 0, k2;
            rc->tri_pvs = (int32_t *)malloc(n * sizeof *rc->tri_pvs);
            rc->pvs_polys = (const uint8_t **)malloc(n * sizeof *rc->pvs_polys);
            if (rc->tri_pvs && rc->pvs_polys) {
                for (i = 0; i < n; i++) if (tris[i].pvs) rc->pvs_polys[npv++] = tris[i].poly;
                qsort(rc->pvs_polys, npv, sizeof *rc->pvs_polys, cmp_ptr);
                for (i = 0, k2 = 0; i < npv; i++)
                    if (!k2 || rc->pvs_polys[k2 - 1] != rc->pvs_polys[i]) rc->pvs_polys[k2++] = rc->pvs_polys[i];
                rc->npvs = k2;
                rc->pvs_stamp = (uint32_t *)calloc(k2 ? k2 : 1, sizeof *rc->pvs_stamp);
                for (i = 0; i < n; i++) {
                    rc->tri_pvs[i] = -1;
                    if (tris[i].pvs) {
                        uint32_t lo = 0, hi = rc->npvs;
                        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if ((uintptr_t)rc->pvs_polys[mid] < (uintptr_t)tris[i].poly) lo = mid + 1; else hi = mid; }
                        if (lo < rc->npvs && rc->pvs_polys[lo] == tris[i].poly) rc->tri_pvs[i] = (int32_t)lo;
                    }
                }
                rc->ntris = (uint32_t)n;
                rc->ibcpu = (uint32_t *)malloc(n * 3 * sizeof *rc->ibcpu);
                if (rc->ibcpu) {
                    D3D11_BUFFER_DESC ibd;
                    memset(&ibd, 0, sizeof ibd);
                    ibd.ByteWidth = (UINT)(n * 3 * 4);
                    ibd.Usage = D3D11_USAGE_DYNAMIC;
                    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
                    ibd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &ibd, NULL, &rc->ib))) rc->ib = NULL;
                }
                rlog("world: %lu polygons under the level's visibility (avp2m_pvs)", (unsigned long)rc->npvs);
            }
        }
    }
    free(tris);
    lm_upload(rc, &lb);
    rlog("world: animated light on %lu lightmapped and %lu vertex-lit polygons", (unsigned long)rc->ndlm, (unsigned long)rc->ndgv);
    {   /* light animations: list them (kind +0x20: 0 baked frames, else shadow-mask light) */
        const uint8_t *anims = RDPTR(world, 0x08);
        uint32_t na = RD32(world, 0x0C), ai, nk = 0;
        static int alog;
        if (alog++ < 1 && readable(anims, (UINT_PTR)na * 0x60)) {
            for (ai = 0; ai < na; ai++) {
                const uint8_t *an = anims + ai * 0x60;
                if (RD32(an, 0x20) == 0 && ai > 3) continue;
                if (nk++ >= 24) break;
                {
                    char nm[32];
                    const char *src = readable(RDPTR(an, 0), 32) ? (const char *)RDPTR(an, 0) : (const char *)an;
                    int c;
                    for (c = 0; c < 31 && src[c] >= 0x20 && src[c] < 0x7F; c++) nm[c] = src[c];
                    nm[c] = 0;
                    rlog("lightanim %lu: %s kind %08lx", (unsigned long)ai, nm, (unsigned long)RD32(an, 0x20));
                }
                rlog_dump("  la", an, 0x60);
            }
            rlog("lightanims: %lu total", (unsigned long)na);
        }
    }
    rlog("world: %lu lightmapped polygons on %d atlas pages (%lu without lightmap data), lmscale %d%%, mean texel %d",
         (unsigned long)lit, rc->nlmpages, (unsigned long)lmfail, (int)(g_lmscale * 100),
         lit ? (int)(lmsum / lit) : -1);
    rlog("world: %lu gouraud-lit polygons from light animations, %lu from level vertex colours (avp2m_rawvc %d), vertex light x%d",
         (unsigned long)gouraud, (unsigned long)rawvc, g_raw_vc, gv_ramp(0x80) == 0x80 ? 1 : 2);
    {
        uint32_t ntex = 0;
        for (RTexture *t = g_textures; t; t = t->next) ntex++;
        rlog("world: %lu bsps, %lu polygons -> %lu triangles in %lu batches, %lu textures "
             "(%lu hidden, %lu untextured, %lu skipped)", (unsigned long)nbsp, (unsigned long)total_polys,
             (unsigned long)n, (unsigned long)rc->nbatches, (unsigned long)ntex,
             (unsigned long)hidden, (unsigned long)untextured, (unsigned long)skipped);
        rlog("world: VisBSP mode %d: %lu polygons drawn (%lu lit with a main-world lightmap), %lu skipped; "
             "%lu main-world polygons drawn by the VisBSP instead; %lu VisBSP copies skipped for a different texture",
             g_visbsp_mode, (unsigned long)visdraw, (unsigned long)visborrow, (unsigned long)visdup, (unsigned long)viscov,
             (unsigned long)vistexdiff);
        rlog("world: polygons with flat texture coordinates: main %lu, VisBSP %lu, other %lu",
             (unsigned long)flatuv[0], (unsigned long)flatuv[1], (unsigned long)flatuv[2]);
    {
        uint32_t q;
        for (q = 0; q < nfl; q++) {
            char tb[160]; int tl = 0; uint32_t z;
            tb[0] = 0;
            for (z = 0; z < nflt[q]; z++)
                tl += snprintf(tb + tl, sizeof tb - tl, " %lux%lu#%06lx", (unsigned long)flt[q][z]->w, (unsigned long)flt[q][z]->h, (unsigned long)flt[q][z]->mean);
            rlog("  surface flags %08lx: %lu polygons, textures%s", (unsigned long)fl[q], (unsigned long)flc[q], tb);
        }
    }
    }
}

/* SceneDesc fields used so far (dword offsets into the engine's struct). */
#define SD_DRAWMODE   0x00
#define SD_CONTEXT    0x34
#define SD_RECT       0xBC
#define SD_XFOV       0xCC
#define SD_YFOV       0xD0
#define SD_FARZ       0xD4
#define SD_POS        0xD8
#define SD_ROT        0xE4

static void quat_basis(const float *q, float *right, float *up, float *fwd)
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    right[0] = 1 - 2 * (y * y + z * z); right[1] = 2 * (x * y + w * z);     right[2] = 2 * (x * z - w * y);
    up[0]    = 2 * (x * y - w * z);     up[1]    = 1 - 2 * (x * x + z * z); up[2]    = 2 * (y * z + w * x);
    fwd[0]   = 2 * (x * z + w * y);     fwd[1]   = 2 * (y * z - w * x);     fwd[2]   = 1 - 2 * (x * x + y * y);
}

#define MAX_MODEL_PIECES 256   /* the alien intro's power loader has 68 pieces */
#define OBJ_FLAGS     0x88    /* bit 0: visible */
#define OBJ_FLAGS2    0x8C
#define OBJ_COLOR     0x94
#define OBJ_TYPE      0xBC    /* byte: 1 model, 2 world model, 3 sprite, 4 light, 6 particles, 7 polygrid, 8 lines, 9 container, 10 canvas */
#define OBJ_POS       0x194   /* position (3 floats) */
#define OBJ_ROT       0x168   /* rotation quaternion x, y, z, w (tentative) */
#define OBJ_SCALE     0x1A0   /* scale (3 floats; world models: half size) */

#define MAX_VIS_OBJECTS 4096
static uint8_t *g_vis_objs[MAX_VIS_OBJECTS];
static uint32_t g_nvis_objs, g_nvis_seen;

/* ------------------------------------------------------------------ */
/* Models (characters, weapons, props)                                  */
/* ------------------------------------------------------------------ */
/* The engine animates the skeleton: model object vtable slot 18 (+0x48,
 * thiscall, no arguments) returns one 4x4 (row-major, translation in the last
 * column) per node, in model space. The renderer skins the vertices.
 *   object +0x1C0..+0x1CC  skins: up to 4 SharedTexture pointers
 *   object +0x1F8          model
 *   model  +0x28 / +0x2C   node array / node count
 *   model  +0x38 / +0x3C   piece pointers / piece count
 *   piece  +0x04 / +0x08   vertices (0x20 bytes each) / count
 *   piece  +0x14 / +0x18   triangles (0x20 bytes each) / count
 *   piece  +0x24           skin index (stock d3d.ren 0x1000447A)
 *   vertex +0x00 weights pointer, +0x04 u16 weight count,
 *          +0x08 position, +0x14 normal (bind pose)
 *   weight {float offset[3]; float weight; u32 node} (0x14 bytes): the
 *          vertex is sum(weight * (node transform * offset))
 *   triangle +0x00 u16 indices[3], +0x08 uv[3] (float pairs) */
typedef const float *(__fastcall *PFN_NodeXforms)(void *self, void *edx);
/* blend: 0 solid, 1 alpha (object alpha < 255), 2 additive (flags2 0x04) */
typedef struct MdlDraw { RTexture *tex; RTexture *env; UINT first, count; int blend; int cull; int pn; int rc; float ld[5]; } MdlDraw;
static float g_ml_cam[4];   /* camera position for the sheen, set with each scene */
static float g_ml_cr[4], g_ml_cu[4];   /* camera right and up, for the models' packed normals */
static int g_gloss = 100;   /* cvar avp2m_gloss: wet sheen strength in percent, 0 off */
static int g_envmap = 1;   /* cvar avp2m_envmap: FLAG_ENVIRONMENTMAP models add their skin's linked environment texture */

/* b3 for the 3D pixel shaders: a model's main light direction (w: its share of the light), or zero for
   level surfaces, which take theirs from the lightmap. */
static void set_model_light(const float *ld, const RTexture *tex)
{
    static const float zero[4] = { 0, 0, 0, 0 };
    D3D11_MAPPED_SUBRESOURCE m;
    if (!g_cbml) return;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cbml, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float *o = (float *)m.pData;
        memcpy(o, ld ? ld : zero, 16);
        o[4] = tex && ld ? tex->gloss * (float)g_gloss / 100.0f : 0;
        o[5] = tex && tex->gpow > 0 ? tex->gpow : 32;
        o[6] = tex ? tex->gmode : 0;
        o[7] = ld ? ld[4] : 0;   /* 1: the second texture coordinates carry the smooth normal */
        memcpy(o + 8, g_ml_cam, 16);
        o[11] = tex && tex->relief > 0 ? tex->relief : 1;
        memcpy(o + 12, g_ml_cr, 16);
        memcpy(o + 16, g_ml_cu, 16);
        o[19] = tex && tex->gmode == 4 ? (float)g_human_grade / 100.0f : 0;   /* mcu.w: the humans' film grade */
        if (tex && tex->gmode != 4) { float eg = emis_gain((RTexture *)tex); if (eg != 1.0f) o[19] = -eg; }   /* or, below 0, a light source's gain */
        o[15] = tex && tex->hsrv ? 1.0f : 0.0f;   /* mcr.w: the skin has a height map (displacement) */
        /* mex.x: smoothing of this skin; humans and predators are bent less (the full curve made them look puffy) */
        o[20] = !tex ? 1.0f : tex->gmode > 3.5f ? g_smooth_human / 100.0f : tex->gmode > 1.5f && tex->gmode < 2.5f ? g_smooth_pred / 100.0f : 1.0f;
        o[21] = o[22] = o[23] = 0;
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cbml, 0);
    }
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 3, 1, &g_cbml);
}

static void xform34(const float *m, const float *v, float *o)
{
    o[0] = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3];
    o[1] = m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7];
    o[2] = m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11];
}
static void rot33(const float *m, const float *v, float *o)
{
    o[0] = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
    o[1] = m[4] * v[0] + m[5] * v[1] + m[6] * v[2];
    o[2] = m[8] * v[0] + m[9] * v[1] + m[10] * v[2];
}

/* Object-to-world 3x4 from position, rotation quaternion and scale. */
/* rel: a really-close object's matrix relative to the camera (camera position not added). Far from the level's
   origin (the lower levels sit 30000 units out) float positions are only good to a few thousandths of a unit, and a
   first-person weapon an inch from the eye built in level space then shook ("warbly"); stock draws them in camera space. */
static void object_matrix(const uint8_t *o, const float *campos, const float *cr, const float *cu,
                          const float *cf, float *m, int rel)
{
    const float *pos = (const float *)(o + OBJ_POS), *sc = (const float *)(o + 0xAC);
    float r[3], u[3], f[3];
    int k;
    quat_basis((const float *)(o + 0x9C), r, u, f);
    for (k = 0; k < 3; k++) {          /* columns are the scaled basis vectors */
        m[k * 4 + 0] = r[k] * sc[0];
        m[k * 4 + 1] = u[k] * sc[1];
        m[k * 4 + 2] = f[k] * sc[2];
        m[k * 4 + 3] = pos[k];
    }
    if (RD32(o, OBJ_FLAGS) & 0x40) {   /* "really close": camera space */
        float w[12];
        if (o[OBJ_TYPE] == 1 && cvar_int("avp2m_vmlog", 0)) {   /* diagnostics: the view model's camera-space placement */
            static DWORD vl;
            DWORD nv = GetTickCount();
            if (nv - vl > 1000) {
                vl = nv;
                rlog("view model %p: pos x100 %d,%d,%d scale x1000 %d,%d,%d rows x1000 [%d %d %d] [%d %d %d] [%d %d %d] fov %d,%d mrad",
                     (const void *)o, (int)(pos[0] * 100), (int)(pos[1] * 100), (int)(pos[2] * 100), (int)(sc[0] * 1000), (int)(sc[1] * 1000),
                     (int)(sc[2] * 1000), (int)(m[0] * 1000), (int)(m[1] * 1000), (int)(m[2] * 1000), (int)(m[4] * 1000), (int)(m[5] * 1000),
                     (int)(m[6] * 1000), (int)(m[8] * 1000), (int)(m[9] * 1000), (int)(m[10] * 1000), (int)(g_cur_xfov * 1000), (int)(g_cur_yfov * 1000));
            }
        }
        if (o[OBJ_TYPE] == 1 && fabsf(g_vm_scale - 1.0f) > 0.0001f) {
            /* first-person view models (weapon, hands): shown with a narrower field of view than the Hor+
               level view, so they reach further towards the sides of a wide screen (avp2m_vmfov). Scaling
               camera-space x and y at the same depth is the same as drawing them with a smaller FOV. */
            for (k = 0; k < 4; k++) { m[0 * 4 + k] *= g_vm_scale; m[1 * 4 + k] *= g_vm_scale; }
        }
        if (o[OBJ_TYPE] == 1) {   /* view tuning: moved, and resized about the bottom middle of the screen */
            m[3] += g_view.vmx; m[7] += g_view.vmy; m[11] += g_view.vmz;
            if (g_view.vmsize != 100) {
                float vs = g_view.vmsize / 100.0f, py = -tanf(g_cur_yfov * 0.5f);
                for (k = 0; k < 4; k++) { m[0 * 4 + k] *= vs; m[1 * 4 + k] = vs * m[1 * 4 + k] + (1.0f - vs) * py * m[2 * 4 + k]; }
            }
        }
        for (k = 0; k < 4; k++) {
            int a;
            for (a = 0; a < 3; a++)
                w[a * 4 + k] = cr[a] * m[0 * 4 + k] + cu[a] * m[1 * 4 + k] + cf[a] * m[2 * 4 + k] +
                               (k == 3 && !rel ? campos[a] : 0.0f);
        }
        memcpy(m, w, sizeof w);
    }
}

/* World light grid (world+0xFC): ambient light for objects.
 *   +0x00 cells (u32 0x00RRGGBB), +0x08 y stride, +0x20 z stride (in cells),
 *   +0x14/+0x18/+0x1C max cell index x/y/z, +0x30 1/cell size (3 floats),
 *   +0x3C grid minimum (3 floats). Sampled trilinearly. */
static int lightgrid_sample(const uint8_t *world, const float *pos, float *rgb)
{
    const uint8_t *g, *cells;
    int32_t mx, my, mz, sy, sz, ix[3], k;
    float f[3];
    if (!world || !readable(world + 0xFC, 0x48)) return 0;
    g = world + 0xFC;
    cells = RDPTR(g, 0);
    sy = (int32_t)RD32(g, 0x08); sz = (int32_t)RD32(g, 0x20);
    mx = (int32_t)RD32(g, 0x14); my = (int32_t)RD32(g, 0x18); mz = (int32_t)RD32(g, 0x1C);
    if (!cells || mx < 0 || my < 0 || mz < 0 || mx > 4096 || my > 4096 || mz > 4096 || sy <= 0 || sz <= 0) return 0;
    for (k = 0; k < 3; k++) {
        float t = (pos[k] - ((const float *)(g + 0x3C))[k]) * ((const float *)(g + 0x30))[k];
        int32_t lim = k == 0 ? mx : k == 1 ? my : mz;
        int32_t i = (int32_t)floorf(t);
        if (i < 0) { i = 0; t = 0; }
        if (i >= lim) { i = lim; t = (float)lim; }
        ix[k] = i;
        f[k] = t - (float)i;
    }
    if (!readable(cells, ((size_t)mx + 1 + (size_t)my * sy + (size_t)mz * sz + 1) * 4)) return 0;
    rgb[0] = rgb[1] = rgb[2] = 0;
    for (k = 0; k < 8; k++) {
        int dx = k & 1, dy = (k >> 1) & 1, dz = (k >> 2) & 1;
        int32_t x = ix[0] + dx, y = ix[1] + dy, z = ix[2] + dz;
        float w = (dx ? f[0] : 1 - f[0]) * (dy ? f[1] : 1 - f[1]) * (dz ? f[2] : 1 - f[2]);
        uint32_t c;
        if (x > mx) x = mx;
        if (y > my) y = my;
        if (z > mz) z = mz;
        c = RD32(cells, ((size_t)x + (size_t)y * sy + (size_t)z * sz) * 4);
        rgb[0] += w * (float)((c >> 16) & 0xFF);
        rgb[1] += w * (float)((c >> 8) & 0xFF);
        rgb[2] += w * (float)(c & 0xFF);
    }
    return 1;
}

/* Point lights affecting a model: static lights from the world tree (box
 * query, list 1) and dynamic light objects (type 4) from this frame's list. */
#define MAX_MODEL_LIGHTS 8
typedef struct MLight { float pos[3], radius, col[3]; } MLight;
static MLight g_mlights[MAX_MODEL_LIGHTS];
static int g_nmlights;
static float g_mlight_center[3], g_mlight_reach;

typedef struct BoxQuery {
    uint32_t engine;                      /* engine writes the tree pointer */
    uint32_t list_index;                  /* 1 = static lights */
    float min[3], max[3];
    uint32_t pad[3];                      /* callback must sit at +0x2C, user at +0x30 */
    void (__cdecl *on_object)(const uint8_t *light, void *user);
    void *user;
    uint32_t scratch[8];
} BoxQuery;
typedef char box_query_layout_check[(offsetof(BoxQuery, on_object) == 0x2C && offsetof(BoxQuery, user) == 0x30) ? 1 : -1];
typedef void (__fastcall *PFN_WorldTreeBox)(void *self, void *edx, BoxQuery *q);

static void add_mlight(const float *pos, float radius, float r, float g, float b)
{
    float d[3], dist;
    int k;
    if (g_nmlights >= MAX_MODEL_LIGHTS || !(radius > 0)) return;
    for (k = 0; k < 3; k++) d[k] = pos[k] - g_mlight_center[k];
    dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist - g_mlight_reach >= radius) return;
    memcpy(g_mlights[g_nmlights].pos, pos, 12);
    g_mlights[g_nmlights].radius = radius;
    g_mlights[g_nmlights].col[0] = r / 255.0f;
    g_mlights[g_nmlights].col[1] = g / 255.0f;
    g_mlights[g_nmlights].col[2] = b / 255.0f;
    g_nmlights++;
}

/* Static light: +0x68 position, +0x74 radius, +0x78 color (3 floats, 0..255). */
static void __cdecl on_static_light(const uint8_t *l, void *user)
{
    const float *f;
    (void)user;
    if (!readable(l, 0xA0)) return;
    f = (const float *)(l + 0x68);
    add_mlight(f, f[3], f[4], f[5], f[6]);
}

static void gather_model_lights(const uint8_t *world, const float *center, float reach)
{
    uint32_t i;
    g_nmlights = 0;
    memcpy(g_mlight_center, center, 12);
    g_mlight_reach = reach;
    if (world && readable(world, 0x70) && readable(RDPTR(world + 0x6C, 0), 0x10)) {
        BoxQuery q;
        int k;
        memset(&q, 0, sizeof q);
        q.list_index = 1;
        for (k = 0; k < 3; k++) { q.min[k] = center[k] - reach; q.max[k] = center[k] + reach; }
        q.on_object = on_static_light;
        ((PFN_WorldTreeBox)(void *)(uintptr_t)RD32(RDPTR(world + 0x6C, 0), 0x08))((void *)(world + 0x6C), NULL, &q);
    }
    for (i = 0; i < g_nvis_objs; i++) {
        const uint8_t *o = g_vis_objs[i];
        if (o[OBJ_TYPE] != 4 || !readable(o, 0x1B4)) continue;
        if (g_light_flags && (RD32(o, OBJ_FLAGS) & 0x20)) continue;   /* FLAG_ONLYLIGHTWORLD: not models (stock ApplyVisibleDynamicLight) */
        add_mlight((const float *)(o + OBJ_POS), *(const float *)(o + 0x1B0), o[0x94], o[0x95], o[0x96]);
    }
}


/* The game code's model hook (SceneDesc +0xFC, user data +0x100), called per
 * model as the stock renderer does. It may change the model's light add and
 * color; the game uses it for things like vision modes and highlights. */
typedef struct ModelHookData {
    void *object;
    uint32_t hook_flags;          /* the stock renderer passes 1 */
    uint32_t object_flags;        /* object +0x88 */
    float *light_add;             /* 3 floats, 0..255; starts at SceneDesc +0x1C */
    float *object_color;          /* 3 floats, 0..255; starts at the object's color */
} ModelHookData;
typedef void (__cdecl *PFN_ModelHook)(ModelHookData *data, void *user);
static const uint8_t *g_cur_sd;

static void run_model_hook(uint8_t *o, float *add, float *col)
{
    int k;
    for (k = 0; k < 3; k++) {
        add[k] = (g_cur_sd && readable(g_cur_sd, 0x104)) ? ((const float *)(g_cur_sd + 0x1C))[k] : 0.0f;
        col[k] = (float)o[0x94 + k];
    }
    if (g_cur_sd && readable(g_cur_sd, 0x104) && RD32(g_cur_sd, 0xFC)) {
        ModelHookData hd;
        hd.object = o;
        hd.hook_flags = 1;
        hd.object_flags = RD32(o, OBJ_FLAGS);
        hd.light_add = add;
        hd.object_color = col;
        ((PFN_ModelHook)(void *)(uintptr_t)RD32(g_cur_sd, 0xFC))(&hd, (void *)(uintptr_t)RD32(g_cur_sd, 0x100));
    }
}

/* Weld model normals by position: a model's seams (the back of a head, where the texture wraps) duplicate
   vertices, each with only its own side's normal; averaged per position, both copies agree, so the smoothed
   surfaces meet and the normal-mapped shading has no seam either. */
static const int32_t *g_weld_keys;
static int weld_cmp(const void *a, const void *b)
{
    const int32_t *ka = g_weld_keys + *(const uint16_t *)a * 3, *kb = g_weld_keys + *(const uint16_t *)b * 3;
    if (ka[0] != kb[0]) return ka[0] < kb[0] ? -1 : 1;
    if (ka[1] != kb[1]) return ka[1] < kb[1] ? -1 : 1;
    if (ka[2] != kb[2]) return ka[2] < kb[2] ? -1 : 1;
    return 0;
}

static void weld_normals(const float *pos, float *nrm, uint32_t n)
{
    static int32_t keys[4096 * 3];
    static uint16_t order[4096];
    uint32_t i, j, k;
    if (n > 4096) n = 4096;
    for (i = 0; i < n; i++) {
        for (k = 0; k < 3; k++) keys[i * 3 + k] = (int32_t)floorf(pos[i * 3 + k] * 8.0f + 0.5f);
        order[i] = (uint16_t)i;
    }
    g_weld_keys = keys;
    qsort(order, n, sizeof order[0], weld_cmp);
    for (i = 0; i < n; i = j) {
        float sum[3] = { 0, 0, 0 }, l;
        for (j = i; j < n && !weld_cmp(&order[i], &order[j]); j++)
            for (k = 0; k < 3; k++) sum[k] += nrm[order[j] * 3 + k];
        if (j - i < 2) continue;
        l = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        if (l < 1e-6f) continue;
        for (k = i; k < j; k++) { nrm[order[k] * 3] = sum[0] / l; nrm[order[k] * 3 + 1] = sum[1] / l; nrm[order[k] * 3 + 2] = sum[2] / l; }
    }
}

/* Weld the smoothing normals across a whole model once all its pieces are written: a character's face and
   head (and other parts) are separate pieces, each with only its own normals, so where they meet the smoothed
   patches bent apart (the marines' faces split down the middle). Same position, one normal, across pieces. */
static uint32_t *g_mw_order, g_mw_last;
static float *g_mw_pos_src, *g_mw_n_src;   /* this frame's model positions and normals, CPU side */
static float *g_mw_uv_src;                  /* and texture coordinates */
static const void **g_mw_tex_src;           /* and the skin each vertex is drawn with */
static float *g_mw_cap;                     /* per vertex: how far displacement may push it (its triangles' size) */
static int32_t *g_mw_key;    /* CPU copies: the vertex and normal buffers are write-only (slow to read back) */
static float *g_mw_n;
static int mw_cmp(const void *a, const void *b)
{
    const int32_t *ka = g_mw_key + *(const uint32_t *)a * 3, *kb = g_mw_key + *(const uint32_t *)b * 3;
    if (ka[0] != kb[0]) return ka[0] < kb[0] ? -1 : 1;
    if (ka[1] != kb[1]) return ka[1] < kb[1] ? -1 : 1;
    if (ka[2] != kb[2]) return ka[2] < kb[2] ? -1 : 1;
    return 0;
}
/* pos: the model's positions as written (CPU side), nb: the mapped normal buffer, range [first, end) */
/* Displacement needs two things per vertex that only the whole model knows, sent in the length of its
   normal (the smoothing normalises it): whether it sits on a seam (another vertex at the same place with
   other texture coordinates or another skin, so the two sides would push by different heights) and how far
   it may be pushed (a sixth of the smallest triangle around it, so teeth and claws keep their shape; the same
   on both sides of every edge, so no cracks). Length 1 + cap, or 1000 + cap on a seam. */
static void mw_encode(float *nb, uint32_t first, uint32_t n, const uint8_t *seam)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        const float *q = g_mw_n_src + (first + i) * 3;
        float *o = nb + (first + i) * 3;
        float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        float m = (seam && seam[i] ? 1000.0f : 1.0f) + (g_mw_cap ? g_mw_cap[first + i] : 0);
        if (l < 1e-6f) { o[0] = o[1] = o[2] = 0; continue; }
        o[0] = q[0] / l * m; o[1] = q[1] / l * m; o[2] = q[2] / l * m;
    }
}

static float mw_dist(const float *a, const float *b)
{
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}

/* Put vertices with the same grid cell next to each other in g_mw_order (the order of the groups does not
   matter): a hash table instead of sorting, which cost over 10 ms a frame with a dozen characters. */
static void mw_group(uint32_t n)
{
    static int32_t *head, *next;
    static uint8_t *done;
    static uint32_t cap;
    uint32_t size = 1, mask, i, out = 0;
    while (size < n * 2) size <<= 1;
    if (size > cap || !head) {
        free(head); free(next); free(done);
        cap = size < MAX_MODEL_VERTS * 2 ? MAX_MODEL_VERTS * 2 : size;
        while (cap & (cap - 1)) cap &= cap - 1;
        cap <<= 1;
        head = (int32_t *)malloc(sizeof(int32_t) * cap);
        next = (int32_t *)malloc(sizeof(int32_t) * MAX_MODEL_VERTS);
        done = (uint8_t *)malloc(MAX_MODEL_VERTS);
        if (!head || !next || !done) {   /* fall back to sorting */
            free(head); free(next); free(done); head = next = NULL; done = NULL; cap = 0;
            for (i = 0; i < n; i++) g_mw_order[i] = i;
            qsort(g_mw_order, n, sizeof(uint32_t), mw_cmp);
            return;
        }
    }
    mask = size - 1;
    memset(head, 0xFF, sizeof(int32_t) * size);
    memset(done, 0, n);
    for (i = 0; i < n; i++) {
        const int32_t *k = g_mw_key + i * 3;
        uint32_t h = ((uint32_t)k[0] * 73856093u) ^ ((uint32_t)k[1] * 19349663u) ^ ((uint32_t)k[2] * 83492791u);
        h = (h ^ (h >> 15)) & mask;
        next[i] = head[h];
        head[h] = (int32_t)i;
    }
    for (i = 0; i < n; i++) {
        const int32_t *k = g_mw_key + i * 3;
        uint32_t h;
        int32_t c;
        if (done[i]) continue;
        h = ((uint32_t)k[0] * 73856093u) ^ ((uint32_t)k[1] * 19349663u) ^ ((uint32_t)k[2] * 83492791u);
        h = (h ^ (h >> 15)) & mask;
        for (c = head[h]; c >= 0; c = next[c]) {
            const int32_t *kc = g_mw_key + c * 3;
            if (!done[c] && kc[0] == k[0] && kc[1] == k[1] && kc[2] == k[2]) { done[c] = 1; g_mw_order[out++] = (uint32_t)c; }
        }
    }
}

/* One grouping pass: vertices in the same cell of a 1/8-unit grid (shifted by off) are one place. Their
   normals are averaged, a place with other texture coordinates or skins among its vertices is a seam, and
   all take the smallest cap among them. */
static void weld_pass(const float *pos, uint32_t first, uint32_t n, float off, uint8_t *seam, uint32_t *ord_out, uint8_t *start_out)
{
    uint32_t i, j, k;
    for (i = 0; i < n; i++)
        for (k = 0; k < 3; k++) g_mw_key[i * 3 + k] = (int32_t)floorf(pos[(first + i) * 3 + k] * 8.0f + off);
    memcpy(g_mw_n, g_mw_n_src + first * 3, n * 12);
    mw_group(n);
    for (i = 0; i < n; i = j) {
        float sum[3] = { 0, 0, 0 }, l, cap = 1e30f;
        int sm = 0;
        uint32_t f0 = first + g_mw_order[i];
        for (j = i; j < n && !mw_cmp(&g_mw_order[i], &g_mw_order[j]); j++) {
            /* each distinct normal once (a vertex repeats once per triangle that uses it) */
            const float *q = g_mw_n + g_mw_order[j] * 3;
            uint32_t fj = first + g_mw_order[j];
            int dup = 0;
            for (k = i; k < j && !dup; k++) {
                const float *r2 = g_mw_n + g_mw_order[k] * 3;
                dup = fabsf(r2[0] - q[0]) < 1e-4f && fabsf(r2[1] - q[1]) < 1e-4f && fabsf(r2[2] - q[2]) < 1e-4f;
            }
            if (!dup) { sum[0] += q[0]; sum[1] += q[1]; sum[2] += q[2]; }
            /* other texture coordinates or skin, or the same place but not quite the same position (pieces
               that meet without sharing vertices): the two sides would move apart */
            if ((g_mw_uv_src && g_mw_tex_src &&
                 (g_mw_tex_src[fj] != g_mw_tex_src[f0] || fabsf(g_mw_uv_src[fj * 2] - g_mw_uv_src[f0 * 2]) > 1e-4f ||
                  fabsf(g_mw_uv_src[fj * 2 + 1] - g_mw_uv_src[f0 * 2 + 1]) > 1e-4f)) ||
                fabsf(pos[fj * 3] - pos[f0 * 3]) > 1e-3f || fabsf(pos[fj * 3 + 1] - pos[f0 * 3 + 1]) > 1e-3f ||
                fabsf(pos[fj * 3 + 2] - pos[f0 * 3 + 2]) > 1e-3f) sm = 1;
            if (g_mw_cap && g_mw_cap[fj] < cap) cap = g_mw_cap[fj];
        }
        if (j - i > g_pf_maxgroup) g_pf_maxgroup = j - i;
        if (ord_out) {
            memcpy(ord_out + i, g_mw_order + i, (j - i) * sizeof(uint32_t));
            memset(start_out + i, 0, j - i);
            start_out[i] = 1;
        }
        for (k = i; k < j; k++) {
            if (sm) seam[g_mw_order[k]] = 1;
            if (g_mw_cap) g_mw_cap[first + g_mw_order[k]] = cap;
        }
        if (j - i < 2) continue;
        l = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        if (l < 1e-6f) continue;
        for (k = i; k < j; k++) {
            float *q = g_mw_n_src + (first + g_mw_order[k]) * 3;
            q[0] = sum[0] / l; q[1] = sum[1] / l; q[2] = sum[2] / l;
        }
    }
}

/* The same averaging over groups found earlier (weld_pass with ord_out): no grid, no hashing */
static void weld_apply(uint32_t first, uint32_t n, const uint32_t *ord, const uint8_t *start)
{
    uint32_t i, j, k;
    memcpy(g_mw_n, g_mw_n_src + first * 3, n * 12);
    for (i = 0; i < n; i = j) {
        float sum[3] = { 0, 0, 0 }, l, cap = 1e30f;
        for (j = i; j < n && (j == i || !start[j]); j++) {
            const float *q = g_mw_n + ord[j] * 3;
            int dup = 0;
            for (k = i; k < j && !dup; k++) {
                const float *r2 = g_mw_n + ord[k] * 3;
                dup = fabsf(r2[0] - q[0]) < 1e-4f && fabsf(r2[1] - q[1]) < 1e-4f && fabsf(r2[2] - q[2]) < 1e-4f;
            }
            if (!dup) { sum[0] += q[0]; sum[1] += q[1]; sum[2] += q[2]; }
            if (g_mw_cap && g_mw_cap[first + ord[j]] < cap) cap = g_mw_cap[first + ord[j]];
        }
        if (g_mw_cap) for (k = i; k < j; k++) g_mw_cap[first + ord[k]] = cap;
        if (j - i < 2) continue;
        l = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        if (l < 1e-6f) continue;
        for (k = i; k < j; k++) {
            float *q = g_mw_n_src + (first + ord[k]) * 3;
            q[0] = sum[0] / l; q[1] = sum[1] / l; q[2] = sum[2] / l;
        }
    }
}

/* Which vertices share a place hardly changes from frame to frame: the groups (and seams) of each model
   are found again every 16 frames and reused in between (finding them was about 5 ms a frame with a
   dozen characters). */
#define WELD_CACHE 64
typedef struct WeldCache { const void *obj; uint32_t n, age; uint32_t *ord[2]; uint8_t *start[2], *seam; } WeldCache;
static WeldCache g_wc[WELD_CACHE];
static const void *g_mw_obj;   /* the model whose pieces weld_model is given */

static void weld_model(const float *pos, float *nb, uint32_t first, uint32_t end)
{
    static uint8_t *seam;
    uint32_t n = end - first, i;
    if (!g_mw_order) {
        g_mw_order = (uint32_t *)malloc(sizeof(uint32_t) * MAX_MODEL_VERTS);
        g_mw_key = (int32_t *)malloc(sizeof(int32_t) * 3 * MAX_MODEL_VERTS);
        g_mw_n = (float *)malloc(sizeof(float) * 3 * MAX_MODEL_VERTS);
        seam = (uint8_t *)malloc(MAX_MODEL_VERTS);
    }
    /* each vertex's cap from its own triangle (vertices come three to a triangle) */
    if (g_mw_cap) for (i = 0; i + 2 < n; i += 3) {
        const float *a = pos + (first + i) * 3, *b = a + 3, *c = a + 6;
        float m = mw_dist(a, b), t = mw_dist(b, c), u = mw_dist(c, a);
        if (t < m) m = t;
        if (u < m) m = u;
        g_mw_cap[first + i] = g_mw_cap[first + i + 1] = g_mw_cap[first + i + 2] = m / 6.0f;
    }
    if (n < 2 || !g_mw_order || !g_mw_key || !g_mw_n || !seam) {
        mw_encode(nb, first, n, NULL);
        return;
    }
    g_pf_welded += n;
    {
        WeldCache *c = NULL, *empty = NULL, *oldest = &g_wc[0];
        int w;
        for (w = 0; w < WELD_CACHE; w++) {
            if (g_wc[w].obj == g_mw_obj && g_mw_obj) { c = &g_wc[w]; break; }
            if (!g_wc[w].obj && !empty) empty = &g_wc[w];
            if (g_wc[w].age > oldest->age) oldest = &g_wc[w];
        }
        if (c && c->n == n && c->age < 16 && c->ord[0]) {
            c->age++;
            weld_apply(first, n, c->ord[0], c->start[0]);
            weld_apply(first, n, c->ord[1], c->start[1]);
            mw_encode(nb, first, n, c->seam);
            return;
        }
        if (!c) c = empty ? empty : oldest;
        if (c->n < n || !c->ord[0]) {
            free(c->ord[0]); free(c->ord[1]); free(c->start[0]); free(c->start[1]); free(c->seam);
            c->ord[0] = (uint32_t *)malloc(4 * n); c->ord[1] = (uint32_t *)malloc(4 * n);
            c->start[0] = (uint8_t *)malloc(n); c->start[1] = (uint8_t *)malloc(n); c->seam = (uint8_t *)malloc(n);
            if (!c->ord[0] || !c->ord[1] || !c->start[0] || !c->start[1] || !c->seam) {
                free(c->ord[0]); free(c->ord[1]); free(c->start[0]); free(c->start[1]); free(c->seam);
                memset(c, 0, sizeof *c);
                c = NULL;
            }
        }
        memset(seam, 0, n);
        /* twice, the second grid shifted half a cell: two positions a hair apart can straddle a cell edge in
           one grid but not in both */
        weld_pass(pos, first, n, 0.5f, seam, c ? c->ord[0] : NULL, c ? c->start[0] : NULL);
        weld_pass(pos, first, n, 0.0f, seam, c ? c->ord[1] : NULL, c ? c->start[1] : NULL);
        if (c) { memcpy(c->seam, seam, n); c->obj = g_mw_obj; c->n = n; c->age = 0; }
        mw_encode(nb, first, n, seam);
    }
}

/* Switch model draws between the plain pipeline and the smoothing one (avp2m_smooth). */
static void set_pn(int on)
{
    if (on) {
        ID3D11Buffer *nvb = g_mdl_nvb;
        UINT st = 12, off = 0;
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout_pn);
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 2, 1, &nvb, &st, &off);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs_pn, NULL, 0);
        ID3D11DeviceContext_HSSetShader(g_ctx, cvar_int("avp2m_smoothwind", 0) && g_hs_pn_ccw ? g_hs_pn_ccw : g_hs_pn, NULL, 0);
        ID3D11DeviceContext_DSSetShader(g_ctx, g_ds_pn, NULL, 0);
        ID3D11DeviceContext_HSSetConstantBuffers(g_ctx, 4, 1, &g_cbpn);
        ID3D11DeviceContext_HSSetConstantBuffers(g_ctx, 3, 1, &g_cbml);
        ID3D11DeviceContext_DSSetConstantBuffers(g_ctx, 0, 1, &g_cb3d);
        ID3D11DeviceContext_DSSetConstantBuffers(g_ctx, 4, 1, &g_cbpn);
        ID3D11DeviceContext_DSSetConstantBuffers(g_ctx, 3, 1, &g_cbml);
        ID3D11DeviceContext_DSSetSamplers(g_ctx, 0, 1, &g_samp_wrap);
    } else {
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout3d);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs3d, NULL, 0);
        ID3D11DeviceContext_HSSetShader(g_ctx, NULL, NULL, 0);
        ID3D11DeviceContext_DSSetShader(g_ctx, NULL, NULL, 0);
    }
}

static void draw_models(const float *campos, const float *cr, const float *cu, const float *cf)
{
    memcpy(g_ml_cr, cr, 12); memcpy(g_ml_cu, cu, 12);
    const uint8_t *world = g_cur_ctx ? (const uint8_t *)g_cur_ctx->world : NULL;
    if (g_rs && readable((const uint8_t *)g_rs + 0x138, 0x18)) {
        const float *d = (const float *)((const uint8_t *)g_rs + 0x138), *c = d + 3;
        int q;
        /* RenderStruct holds the direction the light travels; shading needs the
         * direction towards the light (the stock renderer stores it negated). */
        for (q = 0; q < 3; q++) { g_sun_dir[q] = -d[q]; g_sun_col[q] = c[q] / 255.0f; }
        g_sun_on = (c[0] > 0 || c[1] > 0 || c[2] > 0);
    } else {
        g_sun_on = 0;
    }
    static MdlDraw list[1024];
    static float skinned[4096 * 3];
    static float envuv[4096 * 2];
    static float vnrm[4096 * 2];   /* each vertex's smooth normal (camera right/up parts), for normal maps */
    static float wnrm[4096 * 3];   /* each vertex's world normal, welded by position */
    float *nb = NULL;
    static uint32_t light[4096];
    D3D11_MAPPED_SUBRESOURCE mv, mc;
    WVertex *vv, *vv_map;
    uint32_t *cc_map;
    float *nb_map = NULL;
    uint32_t *cc, i, nv_out = 0, nd = 0, nmodels = 0, k, malpha = 0, ntrans = 0;
    int mblend = 0, mck = 0;
    static int logged, glog, mlog;
    float bf[4] = { 0, 0, 0, 0 }, mamb[3] = { 1, 1, 1 }, mcol[3] = { 1, 1, 1 };

    if (!g_mdl_vb) return;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_mdl_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mv))) return;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_mdl_cvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) {
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_mdl_vb, 0);
        return;
    }
    /* Vertices are built in CPU memory and copied to the mapped buffers in one go: the mapped memory is
       write-combined, and writing it field by field across three buffers cost about 30 ms a frame with a
       dozen characters on screen (avp2m_prof). */
    {
        static WVertex *vv_cpu;
        static uint32_t *cc_cpu;
        if (!vv_cpu) { vv_cpu = (WVertex *)malloc(sizeof(WVertex) * MAX_MODEL_VERTS); cc_cpu = (uint32_t *)malloc(4 * MAX_MODEL_VERTS); }
        vv_map = (WVertex *)mv.pData;
        cc_map = (uint32_t *)mc.pData;
        vv = vv_cpu ? vv_cpu : vv_map;
        cc = cc_cpu ? cc_cpu : cc_map;
    }
    if (g_mdl_nvb && g_hs_pn && g_smooth > 0 && !g_smooth_off) {
        D3D11_MAPPED_SUBRESOURCE mn;
        if (!g_mw_pos_src) {
            g_mw_pos_src = (float *)malloc(sizeof(float) * 3 * MAX_MODEL_VERTS);
            g_mw_n_src = (float *)malloc(sizeof(float) * 3 * MAX_MODEL_VERTS);
            g_mw_uv_src = (float *)malloc(sizeof(float) * 2 * MAX_MODEL_VERTS);
            g_mw_tex_src = (const void **)malloc(sizeof(void *) * MAX_MODEL_VERTS);
            g_mw_cap = (float *)malloc(sizeof(float) * MAX_MODEL_VERTS);
        }
        if (g_mw_pos_src && g_mw_n_src &&
            SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_mdl_nvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mn))) {
            static float *nb_cpu;
            if (!nb_cpu) nb_cpu = (float *)malloc(12 * MAX_MODEL_VERTS);
            nb_map = (float *)mn.pData;
            nb = nb_cpu ? nb_cpu : nb_map;
        }
    }
    for (i = 0; i < g_nvis_objs; i++) {
        uint8_t *o = g_vis_objs[i];
        const uint8_t *m, *pieces;
        const float *nodes;
        uint32_t nnodes, npieces, pi, hidden;
        if (nb && i && nv_out > g_mw_last) { prof_begin(PF_WELD); g_mw_obj = g_vis_objs[i - 1]; weld_model(g_mw_pos_src, nb, g_mw_last, nv_out); prof_end(PF_WELD); }   /* the previous model's pieces */
        g_mw_last = nv_out;
        float om[12];
        if (g_burst_dump && readable(o, 0x200) && o[OBJ_TYPE] == 1) {
            const uint8_t *mm = obj_model(o);
            const float *pp = (const float *)(o + OBJ_POS);
            rlog("burst model %p at %d,%d,%d flags %08lx flags2 %08lx rgba %d,%d,%d,%d model %p nodes %lu pieces %lu hidden %08lx%s",
                 (void *)o, (int)pp[0], (int)pp[1], (int)pp[2], (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)RD32(o, OBJ_FLAGS2),
                 o[0x94], o[0x95], o[0x96], o[0x97], (const void *)mm,
                 readable(mm, 0x80) ? (unsigned long)RD32(mm, 0x2C) : 0ul, readable(mm, 0x80) ? (unsigned long)RD32(mm, 0x3C) : 0ul,
                 readable(o, 0x264) ? (unsigned long)RD32(o, g_model_off == 0x1FC ? 0x260 : 0x24C) : 0ul,
                 o[0x97] == 0 ? " (alpha 0: skipped)" : "");
        }
        if (o[OBJ_TYPE] != 1 || !readable(o, 0x200) || o[0x97] == 0) continue;
        m = obj_model(o);
        if (!readable(m, 0x80)) continue;
        nnodes = RD32(m, 0x2C);
        npieces = RD32(m, 0x3C);
        pieces = RDPTR(m, 0x38);
        if (!nnodes || nnodes > 512 || !npieces || npieces > MAX_MODEL_PIECES || !readable(pieces, npieces * 4)) continue;
        if (!readable(RDPTR(o, 0), 0x4C)) continue;
        nodes = ((PFN_NodeXforms)(void *)(uintptr_t)RD32(RDPTR(o, 0), 0x48))(o, NULL);
        if (!readable(nodes, nnodes * 64)) continue;
        {   /* diagnostics: nodes with unusual scale or large offsets (PH cutscene spikes) */
            static const uint8_t *seen[48];
            static int nseen;
            int q;
            uint32_t ni, nbad = 0;
            for (q = 0; q < nseen && seen[q] != o; q++) ;
            if (q == nseen && nseen < 48) {
                seen[nseen++] = o;
                for (ni = 0; ni < nnodes; ni++) {
                    const float *x = nodes + ni * 16;
                    float sx = sqrtf(x[0] * x[0] + x[4] * x[4] + x[8] * x[8]);
                    float sy = sqrtf(x[1] * x[1] + x[5] * x[5] + x[9] * x[9]);
                    float sz = sqrtf(x[2] * x[2] + x[6] * x[6] + x[10] * x[10]);
                    float tl = sqrtf(x[3] * x[3] + x[7] * x[7] + x[11] * x[11]);
                    if (sx < 0.8f || sx > 1.25f || sy < 0.8f || sy > 1.25f || sz < 0.8f || sz > 1.25f || tl > 300.0f || x[3] != x[3]) {
                        if (nbad++ < 12)
                            rlog("  odd node %lu/%lu of model %p: scale x100 %d,%d,%d offset %d,%d,%d", (unsigned long)ni, (unsigned long)nnodes,
                                 (const void *)o, (int)(sx * 100), (int)(sy * 100), (int)(sz * 100), (int)x[3], (int)x[7], (int)x[11]);
                    }
                }
                if (nbad) rlog("  model %p: %lu of %lu nodes odd", (const void *)o, (unsigned long)nbad, (unsigned long)nnodes);
            }
        }
        int vm_rel = g_level_frame && (RD32(o, OBJ_FLAGS) & 0x40) != 0;   /* positions relative to the camera */
        const float zero3[3] = { 0, 0, 0 };
        const float *cb = vm_rel ? zero3 : campos;                       /* the camera in this object's positions */
        object_matrix(o, campos, cr, cu, cf, om, vm_rel);
        int vm_stretch = (RD32(o, OBJ_FLAGS) & 0x40) && o[OBJ_TYPE] == 1 && g_level_frame && (g_view.vmstretch > 0 || g_view.vmanchor > 0);
        nmodels++;
        {   /* name each model once (diagnostics) */
            static const uint8_t *named[256];
            static uint32_t nnamed;
            uint32_t j;
            for (j = 0; j < nnamed && named[j] != o; j++) ;
            if (j == nnamed && nnamed < 256) {
                const char *fn = (const char *)RDPTR(m, 0x04);
                if (!readable(fn, 8) || fn[0] < 0x20 || fn[0] > 0x7E) fn = (const char *)(m + 0x04);   /* inline name */
                const float *op = (const float *)(o + OBJ_POS);
                named[nnamed++] = o;
                rlog("model %p: %s at %d,%d,%d flags %08lx flags2 %08lx rgba %02x%02x%02x%02x", (const void *)o,
                     (fn[0] >= 0x20 && fn[0] <= 0x7E) ? fn : "?", (int)op[0], (int)op[1], (int)op[2],
                     (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)RD32(o, OBJ_FLAGS2), o[0x94], o[0x95], o[0x96], o[0x97]);
            }
        }
        {   /* diagnostics: follow dropships (the alien intro's landing) about once a second */
            const char *fn = (const char *)RDPTR(m, 0x04);
            static DWORD last_ds;
            DWORD now = GetTickCount();
            if (!readable(fn, 8) || fn[0] < 0x20 || fn[0] > 0x7E) fn = (const char *)(m + 0x04);
            if (g_diag && (strstr(fn, "ropship") || strstr(fn, "ROPSHIP")) && now - last_ds > 1000 && !strstr(fn, "MENU")) {
                const float *op = (const float *)(o + OBJ_POS);
                float wp0[3], wp1[3], n1[3];
                const float *nn = nodes + (nnodes > 1 ? 16 : 0);
                n1[0] = nn[3]; n1[1] = nn[7]; n1[2] = nn[11];
                xform34(om, n1, wp1);
                wp0[0] = om[3]; wp0[1] = om[7]; wp0[2] = om[11];
                last_ds = now;
                {
                    float d[3] = { wp1[0] - campos[0], wp1[1] - campos[1], wp1[2] - campos[2] };
                    float vx = d[0] * cr[0] + d[1] * cr[1] + d[2] * cr[2], vy = d[0] * cu[0] + d[1] * cu[1] + d[2] * cu[2];
                    float vz = d[0] * cf[0] + d[1] * cf[1] + d[2] * cf[2];
                    rlog("dropship view space x %d y %d z %d (x/z %d%%, y/z %d%%), hidden %08lx, pieces %lu, scale x100 %d,%d,%d",
                         (int)vx, (int)vy, (int)vz, vz > 1 ? (int)(vx / vz * 100) : -999, vz > 1 ? (int)(vy / vz * 100) : -999,
                         (unsigned long)(readable(o, 0x264) ? RD32(o, g_model_off == 0x1FC ? 0x260 : 0x24C) : 0), (unsigned long)npieces, (int)(((const float *)(o + 0xAC))[0] * 100),
                         (int)(((const float *)(o + 0xAC))[1] * 100), (int)(((const float *)(o + 0xAC))[2] * 100));
                }
                rlog("dropship %p (%s): pos %d,%d,%d flags %08lx alpha %d, node 1 at %d,%d,%d (origin %d,%d,%d) cam %d,%d,%d",
                     (const void *)o, fn, (int)op[0], (int)op[1], (int)op[2], (unsigned long)RD32(o, OBJ_FLAGS), o[0x97],
                     (int)wp1[0], (int)wp1[1], (int)wp1[2],
                     (int)wp0[0], (int)wp0[1], (int)wp0[2], (int)campos[0], (int)campos[1], (int)campos[2]);
            }
        }
        {   /* the stock renderer sorts models with alpha < 255 into a translucent list */
            uint32_t a8 = o[0x97];
            mblend = (RD32(o, OBJ_FLAGS2) & 4) ? 2 : (a8 < 255 && g_ps_mdl) ? 1 : 0;
            /* stock (avp2src d3d_ProcessModel): only a chromakey model (FLAG2_CHROMAKEY 0x2) is alpha-tested */
            mck = (RD32(o, OBJ_FLAGS2) & 2) != 0;
            malpha = mblend ? (a8 << 24) : 0;
        }
        {   /* ambient from the world light grid at the model, tinted by the object color */
            float amb[3] = { 160, 160, 160 };
            const float *lp = (RD32(o, OBJ_FLAGS) & 0x40) ? campos : (const float *)(o + OBJ_POS);
            if (world) {
                int ok;
                prof_begin(PF_GRID);
                ok = lightgrid_sample(world, lp, amb);
                prof_end(PF_GRID);
                if (mlog < 12 && (lp[0] != 0 || lp[1] != 0 || lp[2] != 0))
                    rlog("  model %p at %d,%d,%d: light grid %s %d,%d,%d", (void *)o, (int)lp[0], (int)lp[1], (int)lp[2],
                         ok ? "ok" : "unavailable", (int)amb[0], (int)amb[1], (int)amb[2]);
                if (glog < 1 && nmodels == 1) {
                    const uint8_t *g = world + 0xFC;
                    rlog_dump("  lightgrid", g, 0x48);
                }
            }
            /* Stock formula (measured from the original renderer with the trace probe):
             * light = add + color x (grid + global light x max(0, N.dir) + point lights),
             * with color = object color / 255 x 2. */
            {
                float hadd[3], hcol[3];
                prof_begin(PF_HOOK);
                run_model_hook(o, hadd, hcol);
                prof_end(PF_HOOK);
                if (mlog < 12 && (lp[0] != 0 || lp[1] != 0 || lp[2] != 0))
                    rlog("    hook: light add %d,%d,%d color %d,%d,%d", (int)hadd[0], (int)hadd[1], (int)hadd[2],
                         (int)hcol[0], (int)hcol[1], (int)hcol[2]);
                for (k = 0; k < 3; k++) {
                    float c = hcol[k] / 255.0f;
                    mcol[k] = c < 0 ? 0 : c;
                    mcol[k] *= g_model_sat;
                    mamb[k] = hadd[k] / 255.0f + amb[k] / 255.0f * mcol[k];
                }
            }
            prof_begin(PF_LIGHTS);
            gather_model_lights(world, lp, readable(m, 0xAC) && *(const float *)(m + 0xA8) > 0 ?
                                *(const float *)(m + 0xA8) : 64.0f); prof_end(PF_LIGHTS);
            if (mlog < 12 && (lp[0] != 0 || lp[1] != 0 || lp[2] != 0)) {
                rlog("    %d lights%s, global light %d,%d,%d dir %d,%d,%d (x100)", g_nmlights,
                     (RD32(o, OBJ_FLAGS) & 0x40) ? " (camera-space model)" : "",
                     (int)(g_sun_col[0] * 25500), (int)(g_sun_col[1] * 25500), (int)(g_sun_col[2] * 25500),
                     (int)(g_sun_dir[0] * 100), (int)(g_sun_dir[1] * 100), (int)(g_sun_dir[2] * 100));
                mlog++;
            }
        }
        {   /* diagnostics: vertex weights that point past the node list, too many weights, or don't sum to 1 */
            static const uint8_t *seenw[64];
            static int nseenw;
            int q;
            for (q = 0; q < nseenw && seenw[q] != o; q++) ;
            if (q == nseenw && nseenw < 64) {
                uint32_t p2, badnode = 0, toomany = 0, badsum = 0, total = 0, maxnode = 0;
                seenw[nseenw++] = o;
                for (p2 = 0; p2 < npieces; p2++) {
                    const uint8_t *pc2 = RDPTR(pieces, p2 * 4), *vs;
                    uint32_t nvs, v2;
                    if (!readable(pc2, 0x44)) continue;
                    vs = RDPTR(pc2, 0x04); nvs = RD32(pc2, 0x08);
                    if (!nvs || nvs > 4096 || !readable(vs, nvs * 0x20)) continue;
                    for (v2 = 0; v2 < nvs; v2++) {
                        const uint8_t *vv2 = vs + v2 * 0x20, *w2 = RDPTR(vv2, 0);
                        uint32_t nw2 = *(const uint16_t *)(vv2 + 4), k2;
                        float sum = 0;
                        total++;
                        if (nw2 > 32) { toomany++; continue; }
                        if (!readable(w2, nw2 * 0x14)) continue;
                        for (k2 = 0; k2 < nw2; k2++) {
                            uint32_t nd = *(const uint32_t *)(w2 + k2 * 0x14 + 0x10);
                            sum += ((const float *)(w2 + k2 * 0x14))[3];
                            if (nd >= nnodes) badnode++;
                            if (nd > maxnode) maxnode = nd;
                        }
                        if (nw2 && (sum < 0.95f || sum > 1.05f)) badsum++;   /* normalised when skinning */
                    }
                }
                if (badnode || toomany || badsum)
                    rlog("  weights of model %p: %lu verts, %lu weights past node %lu (max node %lu), %lu with >32 weights, %lu sums off",
                         (const void *)o, (unsigned long)total, (unsigned long)badnode, (unsigned long)nnodes,
                         (unsigned long)maxnode, (unsigned long)toomany, (unsigned long)badsum);
            }
        }
        /* hidden pieces: one bit per piece index at object +0x24C (AVP2) or
           +0x260 (Primal Hunt), tested by the stock renderer before drawing */
        hidden = readable(o, 0x264) ? RD32(o, g_model_off == 0x1FC ? 0x260 : 0x24C) : 0;
        {   /* diagnostics: describe each model object's pieces once */
            static const uint8_t *seenm[64];
            static int nseenm;
            int q;
            for (q = 0; q < nseenm && seenm[q] != o; q++) ;
            if (q == nseenm && nseenm < 32) {
                char line[512];
                int len;
                uint32_t pj;
                seenm[nseenm++] = o;
                len = sprintf(line, "model %p pieces %lu hidden %08lx skins %08lx %08lx %08lx %08lx %08lx:", (const void *)o,
                              (unsigned long)npieces, (unsigned long)hidden, (unsigned long)RD32(o, 0x1C0), (unsigned long)RD32(o, 0x1C4),
                              (unsigned long)RD32(o, 0x1C8), (unsigned long)RD32(o, 0x1CC), (unsigned long)RD32(o, 0x1D0));
                for (pj = 0; pj < npieces && pj < 24 && len < 440; pj++) {
                    const uint8_t *pp = RDPTR(pieces, pj * 4);
                    len += sprintf(line + len, " %lu", readable(pp, 0x44) ? (unsigned long)RD32(pp, 0x24) : 99ul);
                }
                rlog("%s", line);
            }
        }
        int pdiag = 0;
        {   /* diagnostics: per-piece details for character-sized models, once per model file */
            static const uint8_t *pdm[12];
            static int npdm;
            int q;
            for (q = 0; q < npdm && pdm[q] != m; q++) ;
            if (q == npdm && npdm < 12 && npieces >= 10) {
                const char *fn = (const char *)RDPTR(m, 0x04);
                if (!readable(fn, 8) || fn[0] < 0x20 || fn[0] > 0x7E) fn = (const char *)(m + 0x04);
                pdm[npdm++] = m;
                pdiag = 1;
                rlog("pieces of %s (object %p, %lu nodes):", (fn[0] >= 0x20 && fn[0] <= 0x7E) ? fn : "?", (const void *)o, (unsigned long)nnodes);
                {
                    uint32_t ni;
                    for (ni = 0; ni < nnodes && ni < 64; ni++) {
                        const float *nm = nodes + ni * 16;
                        rlog("  node %lu: x100 [%d %d %d %d] [%d %d %d %d] [%d %d %d %d] [%d %d %d %d]", (unsigned long)ni,
                             (int)(nm[0] * 100), (int)(nm[1] * 100), (int)(nm[2] * 100), (int)(nm[3] * 100),
                             (int)(nm[4] * 100), (int)(nm[5] * 100), (int)(nm[6] * 100), (int)(nm[7] * 100),
                             (int)(nm[8] * 100), (int)(nm[9] * 100), (int)(nm[10] * 100), (int)(nm[11] * 100),
                             (int)(nm[12] * 100), (int)(nm[13] * 100), (int)(nm[14] * 100), (int)(nm[15] * 100));
                    }
                }
            }
        }
        float vm_su = 0, vm_sh = 0;
        uint32_t vm_cull = 0;
        uint32_t vm_su_n = 0;
        {   /* the move found for this object last frame (vm_anchor_shear) */
            int q;
            for (q = 0; q < 8; q++) if (g_vm_shear_obj[q] == (const void *)o) { vm_sh = g_vm_shear[q]; break; }
        }
        for (pi = 0; pi < npieces; pi++) {
            const uint8_t *pc = RDPTR(pieces, pi * 4), *verts, *tris;
            uint32_t nverts, ntris, vi, ti, skin;
            RTexture *tex = NULL, *penv = NULL;
            int pcull = 0;
            if (pi < 32 && (hidden & (1u << pi))) continue;
            if (!readable(pc, 0x44)) continue;
            verts = RDPTR(pc, 0x04); nverts = RD32(pc, 0x08);
            g_pf_mverts += nverts;
            tris = RDPTR(pc, 0x14); ntris = RD32(pc, 0x18);
            if (!nverts || nverts > 4096 || !ntris || !readable(verts, nverts * 0x20) || !readable(tris, ntris * 0x20))
                continue;
            if (nv_out + ntris * 3 > MAX_MODEL_VERTS || nd >= 1024) break;
            skin = RD32(pc, 0x24);   /* skin index: piece +0x24, as both stock renderers read it (d3d.ren 0x1000447a) */
            if (skin > 3) skin = 0;
            prof_begin(PF_TEX);
            if (RD32(o, 0x1C0 + skin * 4)) tex = get_texture((void *)(uintptr_t)RD32(o, 0x1C0 + skin * 4));
            if (!tex && RD32(o, 0x1C0)) tex = get_texture((void *)(uintptr_t)RD32(o, 0x1C0));
            prof_end(PF_TEX);
            {   /* environment map (stock FUN_10024589): object FLAG_ENVIRONMENTMAP (flags 0x08) and a texture
                   linked from the skin's SharedTexture +0x28; stage 1, D3DTOP_ADDSIGNED */
                const uint8_t *ss2 = (const uint8_t *)(uintptr_t)RD32(o, 0x1C0 + skin * 4);
                static int elog;
                penv = NULL;
                if (g_envmap && (RD32(o, OBJ_FLAGS) & 0x08) && readable(ss2, 0x2C) && RD32(ss2, 0x28))
                    penv = get_texture((void *)(uintptr_t)RD32(ss2, 0x28));
                if (elog < 6 && readable(ss2, 0x2C) && (RD32(ss2, 0x28) || (RD32(o, OBJ_FLAGS) & 0x08))) {
                    elog++;
                    rlog("envmap: object %p flags %08lx skin %lu linked texture %08lx -> %s", (const void *)o,
                         (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)skin, (unsigned long)RD32(ss2, 0x28), penv ? "on" : "off");
                }
            }
            prof_begin(PF_VERTS);
            for (vi = 0; vi < nverts; vi++) {
                const uint8_t *v = verts + vi * 0x20, *w = RDPTR(v, 0);
                uint32_t nw = *(const uint16_t *)(v + 4), k;
                float acc[3] = { 0, 0, 0 }, nrm[3] = { 0, 0, 0 }, wp[3], n2[3], wsum = 0;
                if (nw > 32 || !readable(w, nw * 0x14)) nw = 0;
                for (k = 0; k < nw; k++) {
                    const float *ww = (const float *)(w + k * 0x14);
                    uint32_t node = *(const uint32_t *)(w + k * 0x14 + 0x10);
                    float t[3], tn[3];
                    if (node >= nnodes) continue;
                    /* The offsets are stored already multiplied by their weight (sp_marine.abc: a vertex split
                       0.5/0.5 between head and eyelid has offsets half its node-space position), so rotate
                       the offset as is and weight only the node's translation. Checked against the bind
                       pose of every vertex of sp_marine.abc (max error 1e-6). */
                    {
                        const float *nm = nodes + node * 16;
                        rot33(nm, ww, t);
                        t[0] += nm[3] * ww[3]; t[1] += nm[7] * ww[3]; t[2] += nm[11] * ww[3];
                    }
                    rot33(nodes + node * 16, (const float *)(v + 0x14), tn);
                    acc[0] += t[0]; acc[1] += t[1]; acc[2] += t[2];
                    nrm[0] += tn[0] * ww[3]; nrm[1] += tn[1] * ww[3]; nrm[2] += tn[2] * ww[3];
                    wsum += ww[3];
                }
                /* Some Primal Hunt models (dunya.abc, merc*.abc) list the same weight several
                 * times, e.g. head node x6 at 1.0 each; a plain sum pushes those vertices out
                 * along their bone (the stretched head spikes the stock renderer also shows).
                 * Normalising by the weight total puts them back where the artist placed them. */
                /* With weight-scaled offsets the position is sum(R*o + w*T) / sum(w): that also reproduces the
                 * vertices whose weights add up to 0.8 or 0.9 (the menu marine's cheek) exactly. */
                if (g_skin_normalize && wsum > 0.001f && (wsum < 0.9999f || wsum > 1.0001f)) {
                    float inv = 1.0f / wsum;
                    for (k = 0; k < 3; k++) { acc[k] *= inv; nrm[k] *= inv; }
                }
                if (!nw) memcpy(acc, v + 8, sizeof acc);
                xform34(om, acc, wp);
                if (vm_stretch) {   /* view tuning: the part nearest the eye spread out towards the screen's edge (the cut-off
                                       back of a weapon leaves the screen instead of showing its open end) */
                    float c[3] = { wp[0] - cb[0], wp[1] - cb[1], wp[2] - cb[2] };
                    float cx = c[0] * cr[0] + c[1] * cr[1] + c[2] * cr[2], cy = c[0] * cu[0] + c[1] * cu[1] + c[2] * cu[2];
                    float cz = c[0] * cf[0] + c[1] * cf[1] + c[2] * cf[2], t = (g_view.vmdepth - cz) / g_view.vmdepth;
                    if (t > 0 && g_view.vmstretch > 0) {
                        float sf;
                        if (t > 1) t = 1;
                        sf = 1.0f + g_view.vmstretch / 100.0f * t * t;
                        cx *= sf; cy *= sf;
                    }
                    for (k = 0; k < 3; k++) wp[k] = cb[k] + cx * cr[k] + cy * cu[k] + cz * cf[k];
                }
                memcpy(skinned + vi * 3, wp, sizeof wp);
                rot33(om, nrm, n2);
                {   /* the smooth normal for the normal-mapped shading, as its camera right and up parts: what can be
                       seen faces the camera, so the third part follows and the two blend cleanly across a triangle
                       (a world-space packing jumped between vertices and made the shading swim) */
                    float ln = sqrtf(n2[0] * n2[0] + n2[1] * n2[1] + n2[2] * n2[2]) + 1e-9f;
                    if (vi < 4096) { wnrm[vi * 3] = n2[0] / ln; wnrm[vi * 3 + 1] = n2[1] / ln; wnrm[vi * 3 + 2] = n2[2] / ln; }
                }
                if (penv) {   /* sphere map from the view-space normal */
                    float ln = sqrtf(n2[0] * n2[0] + n2[1] * n2[1] + n2[2] * n2[2]) + 1e-6f;
                    envuv[vi * 2]     = 0.5f + 0.5f * (n2[0] * cr[0] + n2[1] * cr[1] + n2[2] * cr[2]) / ln;
                    envuv[vi * 2 + 1] = 0.5f - 0.5f * (n2[0] * cu[0] + n2[1] * cu[1] + n2[2] * cu[2]) / ln;
                }
                {   /* light grid ambient (gentle top-down term) plus point lights */
                    float len = sqrtf(n2[0] * n2[0] + n2[1] * n2[1] + n2[2] * n2[2]) + 1e-6f;
                    float pl[3] = { 0, 0, 0 };
                    uint32_t ch[3];
                    int li;
                    for (li = 0; li < g_nmlights; li++) {
                        const MLight *L = &g_mlights[li];
                        float d[3] = { L->pos[0] - wp[0] - (cb == campos ? 0 : campos[0]), L->pos[1] - wp[1] - (cb == campos ? 0 : campos[1]),
                                       L->pos[2] - wp[2] - (cb == campos ? 0 : campos[2]) };
                        float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f;
                        float ndl = (d[0] * n2[0] + d[1] * n2[1] + d[2] * n2[2]) / (dist * len);
                        float att = 1.0f - dist / L->radius;
                        if (g_softlight) ndl = (ndl + 0.4f) / 1.4f;   /* wrapped: a soft terminator */
                        if (att <= 0 || ndl <= 0) continue;
                        pl[0] += L->col[0] * ndl * att;
                        pl[1] += L->col[1] * ndl * att;
                        pl[2] += L->col[2] * ndl * att;
                    }
                    if (g_sun_on) {   /* global (sky) light */
                        float sd = (n2[0] * g_sun_dir[0] + n2[1] * g_sun_dir[1] + n2[2] * g_sun_dir[2]) / len;
                        if (g_softlight) sd = (sd + 0.4f) / 1.4f;
                        if (sd > 0) for (k = 0; k < 3; k++) pl[k] += g_sun_col[k] * sd;
                    }
                    for (k = 0; k < 3; k++) {
                        float l = (mamb[k] + pl[k] * mcol[k]) * g_lmscale;
                        /* a soft shoulder instead of the hard clip: the lit side of a character clipped flat white
                           at 1 and met the shadow at a hard line, which read as cel shading */
                        if (g_softlight && l > 0.6f) l = 0.6f + 0.4f * (1.0f - expf(-(l - 0.6f) / 0.4f));
                        ch[k] = (uint32_t)((l < 0 ? 0 : l > 1 ? 1 : l) * 255.0f);
                    }
                    light[vi] = ch[0] | (ch[1] << 8) | (ch[2] << 16);
                }
            }
            prof_end(PF_VERTS);
            vm_cull = 0;
            if (vm_stretch && g_vm_cull && g_level_aspect > 1.34f && nverts <= 4096) {
                /* parts of the first-person model beyond the left edge of the 4:3 picture it was made for (the off hand
                   that the pistol view keeps below the left of the screen) were never meant to be seen; a wide screen
                   shows them, so triangles lying wholly out there are left out */
                float h43 = tanf(g_cur_yfov * 0.5f) * (4.0f / 3.0f);
                uint32_t q2;
                for (q2 = 0; q2 < nverts; q2++) {
                    const float *wq = skinned + q2 * 3;
                    float c[3] = { wq[0] - cb[0], wq[1] - cb[1], wq[2] - cb[2] };
                    float cz = c[0] * cf[0] + c[1] * cf[1] + c[2] * cf[2], cx = c[0] * cr[0] + c[1] * cr[1] + c[2] * cr[2];
                    vm_out[q2] = cz > 0.05f ? cx < -1.02f * cz * h43 : cx < 0;
                    vm_cull += vm_out[q2];
                }
            }
            if ((vm_stretch || (g_level_frame && tex && emis_class(tex) == 2)) && g_view.vmanchor > 0 && nverts <= 4096) {
                /* view models against the screen's sides (vm_anchor_shear), the piece as a whole; also the muzzle
                   flash models the game puts in the world at the first-person weapon */
                float h43 = tanf(g_cur_yfov * 0.5f) * (4.0f / 3.0f), su = 0, sz = 0, sh;
                uint32_t q2, nu = 0;
                for (q2 = 0; q2 < nverts; q2++) {
                    const float *wq = skinned + q2 * 3;
                    float c[3] = { wq[0] - cb[0], wq[1] - cb[1], wq[2] - cb[2] };
                    float cz = c[0] * cf[0] + c[1] * cf[1] + c[2] * cf[2];
                    if (cz > 0.5f) { su += (c[0] * cr[0] + c[1] * cr[1] + c[2] * cr[2]) / (cz * h43); sz += cz; nu++; }
                }
                /* the whole object moves alike (the pistol and the hand holding it are separate pieces), by where its
                   pieces' middle was last frame; a muzzle flash model by its own place */
                if (vm_stretch) { vm_su += su; vm_su_n += nu; sh = vm_sh; }
                else sh = nu && sz / nu < 150.0f ? vm_anchor_shear(su / nu) : 0;
                if (sh != 0) for (q2 = 0; q2 < nverts; q2++) {
                    float *wq = skinned + q2 * 3;
                    float c[3] = { wq[0] - cb[0], wq[1] - cb[1], wq[2] - cb[2] };
                    float dx = sh * (c[0] * cf[0] + c[1] * cf[1] + c[2] * cf[2]);
                    for (k = 0; k < 3; k++) wq[k] += dx * cr[k];
                }
            }
            if (pdiag) {
                float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
                uint32_t q2, nzero = 0, nbad = 0;
                for (q2 = 0; q2 < nverts; q2++) {
                    const uint8_t *v = verts + q2 * 0x20, *w = RDPTR(v, 0);
                    uint32_t nw = *(const uint16_t *)(v + 4), k, ok = 0;
                    int c;
                    for (c = 0; c < 3; c++) {
                        float x = skinned[q2 * 3 + c] - om[c * 4 + 3];
                        if (x < mn[c]) mn[c] = x;
                        if (x > mx[c]) mx[c] = x;
                    }
                    if (!nw) nzero++;
                    else if (nw <= 32 && readable(w, nw * 0x14)) {
                        for (k = 0; k < nw; k++) if (*(const uint32_t *)(w + k * 0x14 + 0x10) < nnodes) ok++;
                        if (!ok) nbad++;
                    } else nbad++;
                }
                rlog("  piece %lu: %lu verts %lu tris skin %lu lods %lu tex %s %lux%lu fmt %lu aref %lu cuts %lu%%, %lu unweighted, %lu with no valid node, box %d..%d %d..%d %d..%d",
                     (unsigned long)pi, (unsigned long)nverts, (unsigned long)ntris, (unsigned long)skin, (unsigned long)RD32(pc, 0x3C),
                     tex ? "ok" : "none", tex ? (unsigned long)tex->w : 0ul, tex ? (unsigned long)tex->h : 0ul,
                     tex ? (unsigned long)tex->fmt : 0ul, tex ? (unsigned long)tex->aref : 0ul, tex ? (unsigned long)tex->cutpct : 0ul,
                     (unsigned long)nzero, (unsigned long)nbad,
                     (int)mn[0], (int)mx[0], (int)mn[1], (int)mx[1], (int)mn[2], (int)mx[2]);
            }
            if (pdiag) {   /* diagnostics: weight sums and node use of this piece */
                uint32_t q4, noff = 0, maxw = 0, nodes_used[4] = { 0, 0, 0, 0 };
                float smin = 1e9f, smax = -1e9f;
                for (q4 = 0; q4 < nverts; q4++) {
                    const uint8_t *v = verts + q4 * 0x20, *w = RDPTR(v, 0);
                    uint32_t nw = *(const uint16_t *)(v + 4), k;
                    float s = 0;
                    if (nw > 32 || !readable(w, nw * 0x14)) continue;
                    if (nw > maxw) maxw = nw;
                    for (k = 0; k < nw; k++) {
                        uint32_t nd = *(const uint32_t *)(w + k * 0x14 + 0x10);
                        s += ((const float *)(w + k * 0x14))[3];
                        if (nd < 128) nodes_used[nd >> 5] |= 1u << (nd & 31);
                    }
                    if (s < smin) smin = s;
                    if (s > smax) smax = s;
                    if (s < 0.99f || s > 1.01f) noff++;
                }
                {   /* do the weights of one vertex agree on where it is? (they should, unless a node's transform
                       is not in the space the offsets were written for) */
                    float worst = 0; uint32_t wv = 0, wn[2] = { 0, 0 };
                    for (q4 = 0; q4 < nverts; q4++) {
                        const uint8_t *v = verts + q4 * 0x20, *w = RDPTR(v, 0);
                        uint32_t nw = *(const uint16_t *)(v + 4), k, k2;
                        if (nw < 2 || nw > 32 || !readable(w, nw * 0x14)) continue;
                        for (k = 0; k < nw; k++) for (k2 = k + 1; k2 < nw; k2++) {
                            uint32_t n1 = *(const uint32_t *)(w + k * 0x14 + 0x10), n2 = *(const uint32_t *)(w + k2 * 0x14 + 0x10);
                            float t1[3], t2[3], dd;
                            if (n1 >= nnodes || n2 >= nnodes) continue;
                            {   /* node-space position = offset / weight */
                                const float *o1 = (const float *)(w + k * 0x14), *o2 = (const float *)(w + k2 * 0x14);
                                float a1[3], a2[3];
                                int c4;
                                if (o1[3] < 1e-4f || o2[3] < 1e-4f) continue;
                                for (c4 = 0; c4 < 3; c4++) { a1[c4] = o1[c4] / o1[3]; a2[c4] = o2[c4] / o2[3]; }
                                xform34(nodes + n1 * 16, a1, t1);
                                xform34(nodes + n2 * 16, a2, t2);
                            }
                            dd = fabsf(t1[0] - t2[0]) + fabsf(t1[1] - t2[1]) + fabsf(t1[2] - t2[2]);
                            if (dd > worst) { worst = dd; wv = q4; wn[0] = n1; wn[1] = n2; }
                        }
                    }
                    if (worst > 0)
                        rlog("  piece %lu weights disagree by up to %d (x100) at vertex %lu (nodes %lu, %lu)", (unsigned long)pi,
                             (int)(worst * 100), (unsigned long)wv, (unsigned long)wn[0], (unsigned long)wn[1]);
                }
                rlog("  piece %lu weights: sum %d..%d (x1000), %lu off, up to %lu per vertex, nodes %08lx%08lx%08lx%08lx",
                     (unsigned long)pi, (int)(smin * 1000), (int)(smax * 1000), (unsigned long)noff, (unsigned long)maxw,
                     (unsigned long)nodes_used[3], (unsigned long)nodes_used[2], (unsigned long)nodes_used[1], (unsigned long)nodes_used[0]);
            }
            if (pdiag) {   /* diagnostics: is this piece a copy of an earlier one (same vertex count and positions)? */
                static const uint8_t *pv[MAX_MODEL_PIECES]; static uint32_t pn[MAX_MODEL_PIECES], pt[MAX_MODEL_PIECES];
                uint32_t q;
                if (pi == 0) memset(pn, 0, sizeof pn);
                if (pi < MAX_MODEL_PIECES) { pv[pi] = verts; pn[pi] = nverts; pt[pi] = ntris; }
                for (q = 0; q < pi && q < MAX_MODEL_PIECES; q++) {
                    if (pn[q] == nverts && pt[q] == ntris && readable(pv[q], nverts * 0x20)) {
                        uint32_t k3; float dp = 0, du = 0;
                        const uint8_t *ta = RDPTR(pieces, q * 4);
                        const uint8_t *tq = readable(ta, 0x1C) ? RDPTR(ta, 0x14) : NULL;
                        for (k3 = 0; k3 < nverts; k3++) {
                            const float *a3 = (const float *)(pv[q] + k3 * 0x20 + 8), *b3 = (const float *)(verts + k3 * 0x20 + 8);
                            float d = fabsf(a3[0] - b3[0]) + fabsf(a3[1] - b3[1]) + fabsf(a3[2] - b3[2]);
                            if (d > dp) dp = d;
                        }
                        if (tq && readable(tq, ntris * 0x20))
                            for (k3 = 0; k3 < ntris; k3++) {
                                const float *ua = (const float *)(tq + k3 * 0x20 + 8), *ub = (const float *)(tris + k3 * 0x20 + 8);
                                int c3;
                                for (c3 = 0; c3 < 6; c3++) { float d = fabsf(ua[c3] - ub[c3]); if (d > du) du = d; }
                            }
                        rlog("  piece %lu repeats piece %lu: max position difference x1000 %d, max uv difference x1000 %d, "
                             "first index %d/%d, winding %d/%d",
                             (unsigned long)pi, (unsigned long)q, (int)(dp * 1000), (int)(du * 1000),
                             tq ? (int)((const uint16_t *)tq)[0] : -1, (int)((const uint16_t *)tris)[0],
                             tq ? (int)((const uint16_t *)tq)[1] : -1, (int)((const uint16_t *)tris)[1]);
                    }
                }
            }
            prof_begin(PF_TWIN);
            {   /* Twin pieces: same vertex positions with reversed winding and their own texture mapping (the menu
                   alien's teeth: pieces 6/10, 7/11 are the outside and the inside). Drawn double-sided they lie on
                   top of each other, the later one wins and rounding makes them trade pixels; stock culls back
                   faces there (D3DCULL_CCW). Cull only pieces that have such a twin. */
                static const uint8_t *tv[MAX_MODEL_PIECES]; static uint32_t tn[MAX_MODEL_PIECES], tt[MAX_MODEL_PIECES];
                uint32_t q;
                pcull = 0;
                if (pi < MAX_MODEL_PIECES) { tv[pi] = verts; tn[pi] = nverts; tt[pi] = ntris; }
                for (q = 0; q < npieces && q < MAX_MODEL_PIECES && g_twin_cull; q++) {
                    const uint8_t *pq;
                    uint32_t nq, k3;
                    if (q == pi) continue;
                    if (q < pi) { pq = tv[q]; nq = tn[q]; if (tt[q] != ntris) continue; }
                    else {
                        const uint8_t *pc2 = RDPTR(pieces, q * 4);
                        if (!readable(pc2, 0x1C) || RD32(pc2, 0x18) != ntris) continue;
                        pq = RDPTR(pc2, 0x04); nq = RD32(pc2, 0x08);
                    }
                    if (nq != nverts || pq == verts || !readable(pq, nverts * 0x20)) continue;
                    for (k3 = 0; k3 < nverts; k3++) {
                        const float *a3 = (const float *)(pq + k3 * 0x20 + 8), *b3 = (const float *)(verts + k3 * 0x20 + 8);
                        if (fabsf(a3[0] - b3[0]) + fabsf(a3[1] - b3[1]) + fabsf(a3[2] - b3[2]) > 0.01f) break;
                    }
                    if (k3 == nverts) { pcull = g_twin_cull; break; }
                }
            }
            prof_end(PF_TWIN);
            if (g_mdl_cull) {
                /* Stock draws models with back faces culled (it hides the inside of the eyelids and eye sockets
                   of the menu marine, and the inside of the alien's teeth). A mirrored object matrix (negative
                   determinant) reverses the winding, so cull the other side there. */
                float det = om[0] * (om[5] * om[10] - om[6] * om[9]) - om[1] * (om[4] * om[10] - om[6] * om[8]) +
                            om[2] * (om[4] * om[9] - om[5] * om[8]);
                pcull = det < 0 ? 2 : 1;
            }
            {
                uint32_t nn = nverts < 4096 ? nverts : 4096, q;
                prof_begin(PF_WNRM); weld_normals(skinned, wnrm, nn); prof_end(PF_WNRM);
                for (q = 0; q < nn; q++) {
                    vnrm[q * 2] = wnrm[q * 3] * cr[0] + wnrm[q * 3 + 1] * cr[1] + wnrm[q * 3 + 2] * cr[2];
                    vnrm[q * 2 + 1] = wnrm[q * 3] * cu[0] + wnrm[q * 3 + 1] * cu[1] + wnrm[q * 3 + 2] * cu[2];
                }
            }
            {   /* the model's main light direction, for its normal maps: the lights that reach its centre,
                   weighted by brightness, and how much of its light that is (the rest is the ambient grid) */
                float c3[3] = { om[3], om[7], om[11] }, dsum[3] = { 0, 0, 0 }, dl, amb;
                int li, kk;
                for (li = 0; li < g_nmlights; li++) {
                    const MLight *L = &g_mlights[li];
                    float d[3] = { L->pos[0] - c3[0], L->pos[1] - c3[1], L->pos[2] - c3[2] };
                    float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f, att = 1.0f - dist / L->radius;
                    float lum = (L->col[0] + L->col[1] + L->col[2]) / 3.0f * att;
                    if (att <= 0) continue;
                    for (kk = 0; kk < 3; kk++) dsum[kk] += d[kk] / dist * lum;
                }
                if (g_sun_on) {
                    float lum = (g_sun_col[0] + g_sun_col[1] + g_sun_col[2]) / 3.0f;
                    for (kk = 0; kk < 3; kk++) dsum[kk] += g_sun_dir[kk] * lum;
                }
                dl = sqrtf(dsum[0] * dsum[0] + dsum[1] * dsum[1] + dsum[2] * dsum[2]);
                amb = (mamb[0] + mamb[1] + mamb[2]) / 3.0f;
                for (kk = 0; kk < 3; kk++) list[nd].ld[kk] = dl > 1e-6f ? dsum[kk] / dl : 0;
                list[nd].ld[3] = dl > 1e-6f ? dl / (dl + amb + 0.05f) : 0;
            }
            list[nd].ld[4] = penv ? 0.0f : 1.0f;
            list[nd].pn = !penv && tex && tex->gmode > 0 && nb != NULL;   /* characters (skins with a sheen type) */
            /* "really close": the first-person weapon and hands (in levels; menus' camera-space characters stay as they were) */
            list[nd].rc = g_level_frame && (RD32(o, OBJ_FLAGS) & 0x40) != 0;
            g_pf_pn += list[nd].pn ? 1 : 0;
            list[nd].tex = tex;
            list[nd].env = penv;
            list[nd].cull = pcull;
            list[nd].first = nv_out;
            list[nd].blend = mblend;
            prof_begin(PF_TRIS);
            for (ti = 0; ti < ntris; ti++) {
                const uint8_t *t = tris + ti * 0x20;
                const float *uv = (const float *)(t + 8);
                int c;
                if (vm_cull) {
                    const uint16_t *ix = (const uint16_t *)t;
                    if (ix[0] < nverts && ix[1] < nverts && ix[2] < nverts && vm_out[ix[0]] && vm_out[ix[1]] && vm_out[ix[2]]) continue;
                }
                for (c = 0; c < 3; c++) {
                    uint32_t idx = ((const uint16_t *)t)[c];
                    WVertex *w = vv + nv_out;
                    if (idx >= nverts) idx = 0;
                    w->x = skinned[idx * 3]; w->y = skinned[idx * 3 + 1]; w->z = skinned[idx * 3 + 2];
                    w->u = uv[c * 2]; w->v = uv[c * 2 + 1];
                    if (penv) { w->lu = envuv[idx * 2]; w->lv = envuv[idx * 2 + 1]; }
                    else if (idx < 4096) { w->lu = vnrm[idx * 2]; w->lv = vnrm[idx * 2 + 1]; }
                    else w->lu = w->lv = 0;
                    w->rgba = 0;
                    if (nb) {
                        float *cn = g_mw_n_src + nv_out * 3, *cp = g_mw_pos_src + nv_out * 3;
                        if (idx < 4096) memcpy(cn, wnrm + idx * 3, 12);
                        else cn[0] = cn[1] = cn[2] = 0;
                        cp[0] = w->x; cp[1] = w->y; cp[2] = w->z;
                        if (g_mw_uv_src) { g_mw_uv_src[nv_out * 2] = w->u; g_mw_uv_src[nv_out * 2 + 1] = w->v; }
                        if (g_mw_tex_src) g_mw_tex_src[nv_out] = tex;
                    }
                    /* solid pieces carry the texture's AlphaRef in vertex alpha (x 0.49, below the 0.5
                       that selects lightmapping in shade()); ps_ms cuts texels with alpha <= it */
                    /* 126: no alpha test. A texture whose alpha test would remove every texel (the guard's, Eisenberg's
                       and the smuggler's head skins have alpha 0 everywhere) is not a cut-out; stock draws those heads. */
                    cc[nv_out] = light[idx] | (mblend ? malpha : (g_mdl_atest && (!mck || (tex && !tex->has_alpha))) ? 126u << 24 :
                                                (tex && tex->cutpct >= 99 && g_atest_skipfull) ? 126u << 24 :
                                                (uint32_t)((tex ? tex->aref : 0) * 125u / 255u) << 24);
                    nv_out++;
                }
            }
            prof_end(PF_TRIS);
            list[nd].count = nv_out - list[nd].first;
            g_pf_models++;
            nd++;
        }
        if (vm_su_n) {   /* this object's place across the screen, for its move next frame (all its pieces alike) */
            int q;
            for (q = 0; q < 8 && g_vm_shear_obj[q] != (const void *)o; q++) ;
            if (q == 8) { q = g_vm_shear_next; g_vm_shear_next = (g_vm_shear_next + 1) & 7; g_vm_shear_obj[q] = o; }
            g_vm_shear[q] = vm_anchor_shear(vm_su / vm_su_n);
        }
    }
    if (nb && nv_out > g_mw_last) { prof_begin(PF_WELD); g_mw_obj = g_nvis_objs ? g_vis_objs[g_nvis_objs - 1] : NULL; weld_model(g_mw_pos_src, nb, g_mw_last, nv_out); prof_end(PF_WELD); }   /* the last model's pieces */
    prof_begin(PF_DRAWS);
    if (vv != vv_map) memcpy(vv_map, vv, sizeof(WVertex) * nv_out);
    if (cc != cc_map) memcpy(cc_map, cc, 4 * nv_out);
    if (nb && nb != nb_map) memcpy(nb_map, nb, 12 * nv_out);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_mdl_vb, 0);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_mdl_cvb, 0);
    if (nb) ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_mdl_nvb, 0);
    if (nb && g_cbpn) {
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cbpn, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
            float *o = (float *)mp.pData;
            o[0] = (float)g_smooth / 100.0f; o[1] = 24.0f; o[2] = (float)cvar_int("avp2m_smoothdetail", 160);
            o[3] = g_displace_off ? 0 : (float)g_displace / 100.0f;
            o[4] = campos[0]; o[5] = campos[1]; o[6] = campos[2]; o[7] = 0;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cbpn, 0);
        }
    }
    if (logged < 2) { rlog("models: %lu drawn, %lu pieces, %lu vertices", (unsigned long)nmodels, (unsigned long)nd, (unsigned long)nv_out); logged++; }
    if (world && nmodels && glog < 1) {
        rlog_dump("  rs+100", (const uint8_t *)g_rs + 0x100, 0x60);
        glog++;
    }
    if (!nd) return;
    {
        ID3D11Buffer *vbs[2] = { g_mdl_vb, g_mdl_cvb };
        UINT strides[2] = { sizeof(WVertex), 4 }, offs[2] = { 0, 0 };
        ID3D11SamplerState *ss[2] = { g_samp_wrap, g_samp_linear };
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 2, vbs, strides, offs);
        /* models: stock alpha test is ALPHAFUNC GREATER with the texture's ALPHAREF (normally 0), so only
           fully transparent texels are cut (the alien's teeth gaps), while skins with low but non-zero
           alpha (Eisenberg's head, the Predator's shoulder cannon) stay; ps3d's 0.5 cut those away */
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_ms ? g_ps_ms : g_ps3d, NULL, 0);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 2, ss);
        /* avp2m_mdlnodepth 1 (diagnostics): models ignore the depth buffer, to tell hidden from not drawn */
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_mdl_nodepth ? g_ds_off : g_ds_on, 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    }
    int envon = 0, rcull = 0, pnon = 0, pass, nrc = 0;
    D3D11_VIEWPORT vp0;
    UINT nvp = 1;
    ID3D11DeviceContext_RSGetViewports(g_ctx, &nvp, &vp0);
    for (pass = 0; pass < 2; pass++) {
    if (pass) {
        /* the first-person weapon and hands (FLAG_REALLYCLOSE), as stock draws them: with a near plane of 0.01
           (ReallyCloseNearZ) instead of the level's, so the parts right in front of the eye (the back of the
           pulse rifle) are not cut away, and in front of everything in the level (a depth range of their own) */
        D3D11_VIEWPORT v1 = vp0;
        if (!nrc || !nvp) break;
        ntrans = 0; envon = 0; rcull = 0; pnon = 0;
        /* the depth range: in front of the level (its depth is 0.05 only 1.05 units from the eye, nearer than the
           player can stand to a wall), and wide enough that their own parts still sort (0.002 made parts of the
           hacking device and the rifle show through each other) */
        v1.MinDepth = 0.0f; v1.MaxDepth = 0.05f;
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &v1);
        write_camera_near(0.01f, 200.0f, 1);   /* a short far plane: the depth range of their own is small; camera at 0 */
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_ms ? g_ps_ms : g_ps3d, NULL, 0);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_mdl_nodepth ? g_ds_off : g_ds_on, 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    }
    for (i = 0; i < nd; i++) {
        ID3D11ShaderResourceView *srv[3];
        if (list[i].rc != pass) { if (!pass) nrc++; continue; }
        if (list[i].blend) { ntrans++; continue; }
        srv[0] = list[i].tex ? list[i].tex->srv : g_white_srv;
        srv[1] = list[i].env ? list[i].env->srv : g_white_srv;
        srv[2] = list[i].tex && list[i].tex->nsrv ? list[i].tex->nsrv : g_flatn_srv;
        if (list[i].cull != rcull) {
            rcull = list[i].cull;
            ID3D11DeviceContext_RSSetState(g_ctx, rcull && g_rast_cull[rcull - 1] ? g_rast_cull[rcull - 1] : g_rast);
        }
        if ((list[i].env != NULL) != envon && g_ps_mse) {
            envon = list[i].env != NULL;
            ID3D11DeviceContext_PSSetShader(g_ctx, envon ? g_ps_mse : (g_ps_ms ? g_ps_ms : g_ps3d), NULL, 0);
        }
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 3, srv);
        set_model_light(list[i].ld, list[i].tex);
        if (list[i].pn != pnon) { pnon = list[i].pn; set_pn(pnon); }
        if (pnon) {
            ID3D11ShaderResourceView *ds[2];
            ds[0] = srv[0];
            ds[1] = list[i].tex ? list[i].tex->hsrv : NULL;
            ID3D11DeviceContext_DSSetShaderResources(g_ctx, 0, 2, ds);
        }
        ID3D11DeviceContext_Draw(g_ctx, list[i].count, list[i].first);
    }
    if (pnon) { pnon = 0; set_pn(0); }
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
    if (rcull) ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    set_model_light(NULL, NULL);
    if (ntrans) {   /* translucent and additive models: after the solid ones, depth test without writes */
        int cur = -1;
        static int tlog;
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_mdl, NULL, 0);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_test, 0);
        for (i = 0; i < nd; i++) {
            ID3D11ShaderResourceView *srv[3];
            if (!list[i].blend || list[i].rc != pass) continue;
            if (list[i].blend != cur) {
                cur = list[i].blend;
                ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[cur == 2 ? OPT2D_ADD : OPT2D_ALPHA], bf, 0xFFFFFFFFu);
            }
            srv[0] = list[i].tex ? list[i].tex->srv : g_white_srv;
            srv[1] = g_white_srv;
            srv[2] = list[i].tex && list[i].tex->nsrv ? list[i].tex->nsrv : g_flatn_srv;
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 3, srv);
            set_model_light(list[i].ld, list[i].tex);
            ID3D11DeviceContext_Draw(g_ctx, list[i].count, list[i].first);
        }
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_on, 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
        if (tlog < 5) { rlog("models: %lu translucent or additive pieces", (unsigned long)ntrans); tlog++; }
        set_model_light(NULL, NULL);
    }
    }
    if (nrc && nvp) {
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp0);
        write_camera_near(g_cam.nearz, g_cam.farz, 0);
    }
    prof_end(PF_DRAWS);
}

/* ------------------------------------------------------------------ */
/* Sprites                                                              */
/* ------------------------------------------------------------------ */
/* Sprite objects (type 3): +0x1B4 sprite, +0x1B8 pointer to the current
 * frame entry whose first dword is the frame's SharedTexture. Color bytes at
 * +0x94..+0x97 (r, g, b, a). Flags (+0x88): 0x08 rotatable (oriented by the
 * object's rotation), 0x40 "really close" (position in camera space).
 * Flags 2 (+0x8C): 0x04 additive, 0x08 multiply, otherwise alpha blend. */
#define SPR_ADD   0
#define SPR_MUL   1
#define SPR_ALPHA 2
#define SPR_SOLID 3
typedef struct SprDraw { RTexture *tex; int blend; float depth; UINT first, count; int nodepth; } SprDraw;
static float g_spr_scale = 1.0f;        /* half size per texel per unit scale: the stock renderer puts the corners at +-texture size (d3d.ren 0x1002e310) */
static float g_particle_scale = 1.0f;   /* extra particle size multiplier; cvar avp2m_psize x100 */
static float g_cur_xfov = 1.5708f;
static float g_cur_yfov = 1.1781f;      /* vertical FOV of the current scene (radians) */      /* horizontal FOV of the current scene (radians) */

static int cmp_spr(const void *a, const void *b)
{
    const SprDraw *p = (const SprDraw *)a, *q = (const SprDraw *)b;
    if (p->blend != q->blend) {   /* opaque, additive, multiply, then far-to-near alpha */
        int pa = p->blend == SPR_SOLID ? -1 : p->blend, qa = q->blend == SPR_SOLID ? -1 : q->blend;
        return pa - qa;
    }
    return (p->depth < q->depth) - (p->depth > q->depth);
}

/* Canvases (object type 10) are drawn by the game itself: the renderer calls
 * the client function at canvas+0x1B0 as fn(iface, canvas, user data at
 * +0x1B4), and the client draws through iface, a C++ object whose vtable has
 * five thiscall methods (stock d3d.ren vtable 0x100463C8):
 *   0 DrawPrimitive(verts, count, flags): triangle fan of 0x20-byte vertices
 *     {x, y, z, rhw, diffuse ARGB, specular, u, v}; world space unless the
 *     canvas is "really close" (object flag 0x40) or flags & 0x40, then
 *     camera space
 *   1 SetState(state, value)   2 GetState(state, *value)
 *     0 alpha blend on/off, 1 z test, 2 z write, 3 src blend, 4 dest blend
 *     (1 zero 2 one 3 src color 4 inv src color 5 src alpha 6 inv src alpha),
 *     5 texture address, 6 colour op, 7 alpha op
 *     (1 texture 2 diffuse 3 modulate 4 add 5 add signed)
 *   3 SetTexture(handle; engine callback 0 maps it to a SharedTexture)
 *   4 GetTextureSize(int *w, int *h) */
typedef struct CanvasCtx {
    WVertex *vv; uint32_t *cc; uint32_t *nv; SprDraw *list; uint32_t *n;
    const float *campos, *cr, *cu, *cf;
    const uint8_t *obj; int camspace;
} CanvasCtx;
typedef void (__cdecl *CanvasFn)(void *iface, void *canvas, void *user);
typedef struct CanvasIface { void **vtbl; } CanvasIface;
static CanvasCtx *g_cv;
static int32_t g_cv_state[8];
static RTexture *g_cv_tex;
static void *g_cv_lasttex;
static uint32_t g_cv_stat[3];
static int g_cv_log;

static void cv_reset(void)
{
    static const int32_t def[8] = { 0, 1, 1, 5, 6, 1, 3, 3 };
    memcpy(g_cv_state, def, sizeof def);
    g_cv_tex = NULL;
}

static int __attribute__((thiscall)) cv_draw(void *self, const float *v, int count, uint32_t flags)
{
    CanvasCtx *c = g_cv;
    int t, k, cam, blend;
    float dsum = 0;
    (void)self;
    g_cv_stat[0]++;
    if (!c || !v || count < 3) return 1;
    if (*c->n >= MAX_SPRITES || *c->nv + (uint32_t)(count - 2) * 3 > MAX_SPRITES * 6u) return 0;
    if (!readable(v, (UINT_PTR)count * 32)) return 1;
    cam = c->camspace || (flags & 0x40);
    {
        static int vlog;
        if (vlog < 4) {
            int q;
            vlog++;
            rlog("cv prim: %d verts flags %lx cam %d states %ld %ld %ld %ld %ld %ld %ld %ld tex %p campos %d,%d,%d",
                 count, (unsigned long)flags, cam, (long)g_cv_state[0], (long)g_cv_state[1], (long)g_cv_state[2],
                 (long)g_cv_state[3], (long)g_cv_state[4], (long)g_cv_state[5], (long)g_cv_state[6], (long)g_cv_state[7],
                 (void *)g_cv_tex, (int)c->campos[0], (int)c->campos[1], (int)c->campos[2]);
            for (q = 0; q < count && q < 6; q++)
                rlog("   v%d %d,%d,%d argb %08lx uv %d,%d (x100)", q, (int)v[q * 8], (int)v[q * 8 + 1], (int)v[q * 8 + 2],
                     (unsigned long)((const uint32_t *)v)[q * 8 + 4], (int)(v[q * 8 + 6] * 100), (int)(v[q * 8 + 7] * 100));
        }
    }
    {
        int en = g_cv_state[0], sb = g_cv_state[3], db = g_cv_state[4];
        if (!en) blend = SPR_SOLID;
        else if (db == 2) blend = SPR_ADD;                          /* src x factor + dest */
        else if ((sb == 1 && db == 3) || (sb == 3 && db == 1)) blend = SPR_MUL;
        else blend = SPR_ALPHA;
    }
    {
        SprDraw *d = &c->list[*c->n];
        WVertex *w = c->vv + *c->nv;
        uint32_t *cc = c->cc + *c->nv;
        int cop = g_cv_state[6], aop = g_cv_state[7];
        for (t = 0; t < count - 2; t++) {
            int idx[3];
            idx[0] = 0; idx[1] = t + 1; idx[2] = t + 2;
            for (k = 0; k < 3; k++) {
                const float *sv = v + idx[k] * 8;
                uint32_t argb = ((const uint32_t *)sv)[4], a, col;
                float p[3];
                int q;
                if (cam) for (q = 0; q < 3; q++) p[q] = c->campos[q] + sv[0] * c->cr[q] + sv[1] * c->cu[q] + sv[2] * c->cf[q];
                else for (q = 0; q < 3; q++) p[q] = sv[q];
                w->x = p[0]; w->y = p[1]; w->z = p[2];
                w->u = sv[6]; w->v = sv[7];
                w->lu = w->lv = 0; w->rgba = 0;
                a = argb >> 24;
                col = ((argb >> 16) & 0xFF) | (argb & 0xFF00) | ((argb & 0xFF) << 16);
                if (cop == 1) col = 0xFFFFFF;               /* texture only */
                if (aop == 1) a = 255;
                *cc++ = col | (a << 24);
                dsum += (p[0] - c->campos[0]) * c->cf[0] + (p[1] - c->campos[1]) * c->cf[1] + (p[2] - c->campos[2]) * c->cf[2];
                w++;
            }
        }
        d->tex = (cop == 2) ? NULL : g_cv_tex;
        d->blend = blend;
        d->depth = dsum / (float)((count - 2) * 3);
        d->first = *c->nv;
        d->count = (uint32_t)(count - 2) * 3;
        d->nodepth = !g_cv_state[1];
        *c->nv += d->count;
        (*c->n)++;
        g_cv_stat[1] += (uint32_t)(count - 2);
    }
    return 0;
}

static int __attribute__((thiscall)) cv_setstate(void *self, uint32_t st, int32_t val)
{
    (void)self;
    if (st > 7) return 1;
    g_cv_state[st] = val;
    return 0;
}

static int __attribute__((thiscall)) cv_getstate(void *self, uint32_t st, int32_t *val)
{
    (void)self;
    if (st > 7) return 1;
    if (val) *val = g_cv_state[st];
    return 0;
}

static int __attribute__((thiscall)) cv_settexture(void *self, void *shared)
{
    (void)self;
    g_cv_stat[2]++;
    /* the client passes a texture handle; engine callback 0 (RenderStruct
       +0x04) turns it into the SharedTexture, as the stock renderer does */
    g_cv_lasttex = shared;
    if (shared && g_rs && g_rs->engine_callbacks[0])
        shared = ((void *(__cdecl *)(void *))(void *)g_rs->engine_callbacks[0])(shared);
    else
        shared = NULL;
    g_cv_tex = shared ? get_texture(shared) : NULL;
    return !g_cv_tex;
}

static int __attribute__((thiscall)) cv_texsize(void *self, int32_t *w, int32_t *h)
{
    (void)self;
    if (w) *w = g_cv_tex ? (int32_t)g_cv_tex->w : 0;
    if (h) *h = g_cv_tex ? (int32_t)g_cv_tex->h : 0;
    return 0;
}

static void *g_cv_vtbl[5] = { (void *)cv_draw, (void *)cv_setstate, (void *)cv_getstate,
                              (void *)cv_settexture, (void *)cv_texsize };
static CanvasIface g_cv_iface = { g_cv_vtbl };

/* The file a texture came from (SharedTexture +0x24 FileIdentifier, +0x1C its upper-case file name), or NULL. */
static int emis_class(RTexture *rt)
{
    if (!rt) return 1;
    if (!rt->emis) {
        const char *nm = tex_filename(rt);
        char up[300];
        size_t i;
        rt->emis = 1;
        if (nm) {
            for (i = 0; nm[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)nm[i]);
            up[i] = 0;
            if ((strstr(up, "MUZZLEFX") || strstr(up, "MUZZLEFLASH")) && !strstr(up, "SMKPUFF") && !strstr(up, "BLACK"))
                rt->emis = 2;
            else if (strstr(up, "SFX\\FLARES\\") || strstr(up, "SFX/FLARES/") || strstr(up, "SFX\\POLYS\\BEAM") || strstr(up, "SFX/POLYS/BEAM"))
                rt->emis = 3;
            if (rt->emis > 1) rlog("glow: %s is a %s", nm, rt->emis == 2 ? "muzzle flash" : "lamp flare or beam");
        }
    }
    return rt->emis;
}
static float emis_gain(RTexture *rt)
{
    if (!rt || !g_scene_hdr) return 1.0f;
    emis_class(rt);
    return rt->emis == 2 ? g_glow_muzzle / 100.0f : rt->emis == 3 ? g_glow_lights / 100.0f : 1.0f;
}

static const char *tex_filename(const RTexture *t)
{
    const uint8_t *st = (const uint8_t *)t->shared, *fi;
    const char *nm;
    if (!st || !readable(st, 0x28)) return NULL;
    fi = RDPTR(st, 0x24);
    if (!fi || !readable(fi, 0x20)) return NULL;
    nm = (const char *)RDPTR(fi, 0x1C);
    if (!nm || !readable(nm, 4)) return NULL;
    return nm;
}

static void set_world_rows_t(const float *m, const float *tint, const float *flags);
static void set_world_rows(const float *m);
static void draw_sprites(const float *campos, const float *cr, const float *cu, const float *cf)
{
    static SprDraw list[MAX_SPRITES];
    D3D11_MAPPED_SUBRESOURCE mv, mc;
    WVertex *vv;
    uint32_t *cc, i, n = 0, nspr = 0, nv = 0, ncv = 0;
    float bf[4] = { 0, 0, 0, 0 };
    static int logged;

    if (!g_ps_spr || !g_spr_vb) return;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_spr_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mv))) return;
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_spr_cvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mc))) {
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_spr_vb, 0);
        return;
    }
    vv = (WVertex *)mv.pData;
    cc = (uint32_t *)mc.pData;
    for (i = 0; i < g_nvis_objs && n < MAX_SPRITES; i++) {
        const uint8_t *o = g_vis_objs[i], *frame;
        RTexture *tex;
        const float *pos, *sc;
        float p[3], r[3], u[3], hx, hy, d;
        uint32_t fl = RD32(o, OBJ_FLAGS), fl2 = RD32(o, OBJ_FLAGS2), col;
        int k;
        if (o[OBJ_TYPE] != 3 || !readable(o, 0x1C0)) continue;
        frame = RDPTR(o, 0x1B8);
        if (!RD32(o, 0x1B4) || !readable(frame, 4) || !RD32(frame, 0)) continue;
        tex = get_texture((void *)(uintptr_t)RD32(frame, 0));
        if (!tex) continue;
        pos = (const float *)(o + OBJ_POS);
        sc = (const float *)(o + 0xAC);
        if (fl & 0x40) {          /* camera space */
            for (k = 0; k < 3; k++) p[k] = campos[k] + pos[0] * cr[k] + pos[1] * cu[k] + pos[2] * cf[k];
        } else {
            for (k = 0; k < 3; k++) p[k] = pos[k];
        }
        if (fl & 0x08) {          /* rotatable: oriented by the object's rotation */
            float rf[3];
            quat_basis((const float *)(o + 0x9C), r, u, rf);
            if (fl & 0x40) {
                float rr[3], uu[3];
                for (k = 0; k < 3; k++) {
                    rr[k] = r[0] * cr[k] + r[1] * cu[k] + r[2] * cf[k];
                    uu[k] = u[0] * cr[k] + u[1] * cu[k] + u[2] * cf[k];
                }
                memcpy(r, rr, sizeof r); memcpy(u, uu, sizeof u);
            }
        } else {
            memcpy(r, cr, sizeof r); memcpy(u, cu, sizeof u);
        }
        hx = (float)tex->bw * sc[0] * g_spr_scale;   /* base size: sprite size doesn't follow texture detail */
        hy = (float)tex->bh * sc[1] * g_spr_scale;
        d = (p[0] - campos[0]) * cf[0] + (p[1] - campos[1]) * cf[1] + (p[2] - campos[2]) * cf[2];
        {   /* menu sprites (draw mode 2): describe each once (diagnostics) */
            static const uint8_t *seen[32];
            static int nseen;
            int q;
            if (g_cur_sd && RD32(g_cur_sd, 0) == 2) {
                for (q = 0; q < nseen && seen[q] != o; q++) ;
                if (q == nseen && nseen < 32) {
                    seen[nseen++] = o;
                    rlog("menu sprite %p: pos x100 %d,%d,%d scale x100 %d,%d flags %08lx flags2 %08lx tex %lux%lu (base %lux%lu) rgba %02x%02x%02x%02x xfov x100 %d",
                         (const void *)o, (int)(pos[0] * 100), (int)(pos[1] * 100), (int)(pos[2] * 100),
                         (int)(sc[0] * 100), (int)(sc[1] * 100), (unsigned long)fl, (unsigned long)fl2,
                         (unsigned long)tex->w, (unsigned long)tex->h, (unsigned long)tex->bw, (unsigned long)tex->bh,
                         o[0x94], o[0x95], o[0x96], o[0x97], (int)(g_cur_xfov * 100));
                }
            }
        }
        if (d < 1.0f && !(fl & 0x08)) continue;
        if (g_wide_overlays && (fl & 0x40) && g_hor_factor > 1.001f && pos[2] > 0.01f &&
            fabsf(pos[0]) < 0.01f * pos[2] && fabsf(pos[1]) < 0.01f * pos[2] &&
            hy >= 0.9f * pos[2] * (float)tan(g_cur_yfov * 0.5)) {
            /* a camera overlay sized by the game to its 4:3 view (vision modes, the alien's Hunting vignette):
               widen it with the view so it covers the wide screen, as avp2src's M-1 does in the game code.
               The rail gun's scope (railgunoverlay.spr) is the exception there: it keeps its 4:3 shape with
               black beside it (avp2m_scope43). */
            const char *nm = tex_filename(tex);
            int scope = g_scope43 && nm && (strstr(nm, "RAILGUN") || strstr(nm, "SCOPE"));
            {
                static const void *seen[16];
                static int nseen;
                int q;
                for (q = 0; q < nseen && seen[q] != (const void *)tex; q++) ;
                if (q == nseen && nseen < 16) {
                    seen[nseen++] = tex;
                    rlog("camera overlay %s: %s", nm ? nm : "(no file name)", scope ? "kept 4:3 (scope)" : "widened");
                }
            }
            if (scope) g_scope_bars = 1;
            else hx *= g_hor_factor;
        } else if ((fl & 0x40) && (fabsf(g_vm_scale - 1.0f) > 0.0001f || g_view.vmx != 0 || g_view.vmy != 0 || g_view.vmz != 0 || g_view.vmsize != 100 ||
                                   (g_view.vmanchor > 0 && g_level_frame))) {
            /* other camera-space sprites (muzzle flashes at the weapon) follow the view models' FOV, offset and size */
            float X = pos[0] * g_vm_scale + g_view.vmx, Y = pos[1] * g_vm_scale + g_view.vmy, Z = pos[2] + g_view.vmz;
            float vs = g_view.vmsize / 100.0f;
            if (g_view.vmsize != 100) { X *= vs; Y = vs * Y + (1.0f - vs) * -tanf(g_cur_yfov * 0.5f) * Z; }
            if (g_level_frame) X += vm_anchor_dx(X, Z);
            for (k = 0; k < 3; k++) p[k] = campos[k] + X * cr[k] + Y * cu[k] + Z * cf[k];
            hx *= g_vm_scale * vs; hy *= g_vm_scale * vs;
        } else if (g_level_frame && g_view.vmanchor > 0 && emis_class(tex) == 2) {
            /* a muzzle flash the game puts in the world at the first-person weapon's muzzle: with the weapon */
            float c[3] = { p[0] - campos[0], p[1] - campos[1], p[2] - campos[2] };
            float cz = c[0] * cf[0] + c[1] * cf[1] + c[2] * cf[2];
            if (cz > 0.5f && cz < 150.0f) {
                float dx = vm_anchor_dx(c[0] * cr[0] + c[1] * cr[1] + c[2] * cr[2], cz);
                for (k = 0; k < 3; k++) p[k] += dx * cr[k];
            }
        }
        col = (uint32_t)o[0x94] | ((uint32_t)o[0x95] << 8) | ((uint32_t)o[0x96] << 16) | ((uint32_t)o[0x97] << 24);
        if (g_spr_light && !(fl & 0x200) && g_cur_ctx && g_cur_sd && RD32(g_cur_sd, 0) == 1) {
            /* stock (avp2src mr_SpriteColor): unless FLAG_NOLIGHT, (colour x world colour + dynamic lights) x light grid,
               each light adding (2c - 255) x (1 - d/r) x 0.7 */
            float grid[3], c[3], add[3] = { 0, 0, 0 };
            const float *wcl = readable(g_cur_sd, 0x68) ? (const float *)(g_cur_sd + 0x5C) : NULL;
            if (lightgrid_sample((const uint8_t *)g_cur_ctx->world, p, grid)) {
                uint32_t li;
                for (li = 0; li < g_nvis_objs; li++) {
                    const uint8_t *L = g_vis_objs[li];
                    float rr, dx, dy, dz, d2, f;
                    if (L[OBJ_TYPE] != 4 || !readable(L, 0x1B4) || (RD32(L, OBJ_FLAGS) & 0x20)) continue;
                    rr = *(const float *)(L + 0x1B0);
                    dx = ((const float *)(L + OBJ_POS))[0] - p[0]; dy = ((const float *)(L + OBJ_POS))[1] - p[1];
                    dz = ((const float *)(L + OBJ_POS))[2] - p[2];
                    d2 = dx * dx + dy * dy + dz * dz;
                    if (!(rr > 0) || d2 >= rr * rr) continue;
                    f = (1.0f - sqrtf(d2) / rr) * 0.7f;
                    for (k = 0; k < 3; k++) add[k] += (2.0f * L[0x94 + k] - 255.0f) * f;
                }
                for (k = 0; k < 3; k++) {
                    float w = (wcl && wcl[k] >= 0 && wcl[k] < 4 && (wcl[0] != 0 || wcl[1] != 0 || wcl[2] != 0)) ? wcl[k] : 1.0f;
                    c[k] = (o[0x94 + k] * w + add[k]) * grid[k] / 255.0f;
                    c[k] = c[k] < 0 ? 0 : c[k] > 255 ? 255 : c[k];
                }
                col = (uint32_t)(c[0] + 0.5f) | ((uint32_t)(c[1] + 0.5f) << 8) | ((uint32_t)(c[2] + 0.5f) << 16) | ((uint32_t)o[0x97] << 24);
            }
        }
        {
            static const float cx[6] = { -1, 1, 1, -1, 1, -1 }, cy[6] = { 1, 1, -1, 1, -1, -1 };
            WVertex *w = vv + nv;
            for (k = 0; k < 6; k++) {
                int a;
                for (a = 0; a < 3; a++) (&w[k].x)[a] = p[a] + r[a] * hx * cx[k] + u[a] * hy * cy[k];
                w[k].u = cx[k] > 0 ? 1.0f : 0.0f;
                w[k].v = cy[k] > 0 ? 0.0f : 1.0f;
                w[k].lu = w[k].lv = 0;
                w[k].rgba = 0;
                cc[nv + k] = col;
            }
        }
        list[n].tex = tex;
        list[n].blend = (fl2 & 4) ? SPR_ADD : (fl2 & 8) ? SPR_MUL : SPR_ALPHA;
        list[n].depth = d;
        list[n].first = nv; list[n].count = 6; list[n].nodepth = 0;
        nv += 6;
        n++;
    }

    /* Particle systems (type 6): +0x1F0 SharedTexture, +0x1D0 first particle,
     * +0x230 particle count; the list ends at the sentinel at +0x1B0.
     * Particle: +0x0C color (3 floats, 0..255), +0x18 alpha (0..1), +0x1C size,
     * +0x20 next, +0x24 position in system space (the object's transform
     * applies). Drawn as camera-facing quads. */
    nspr = n;
    for (i = 0; i < g_nvis_objs && n < MAX_SPRITES; i++) {
        const uint8_t *o = g_vis_objs[i], *pt, *sentinel;
        RTexture *tex;
        float om[12];
        uint32_t fl2, cnt, guard = 0;
        int blend;
        if (o[OBJ_TYPE] != 6 || !readable(o, 0x240) || !RD32(o, 0x1F0)) continue;
        tex = get_texture((void *)(uintptr_t)RD32(o, 0x1F0));
        if (!tex) continue;
        object_matrix(o, campos, cr, cu, cf, om, 0);
        fl2 = RD32(o, OBJ_FLAGS2);
        blend = (fl2 & 4) ? SPR_ADD : (fl2 & 8) ? SPR_MUL : SPR_ALPHA;
        sentinel = o + 0x1B0;
        cnt = RD32(o, 0x230);
        for (pt = RDPTR(o, 0x1D0); pt && pt != sentinel && guard < cnt + 1 && n < MAX_SPRITES; pt = RDPTR(pt, 0x20), guard++) {
            const float *pf;
            float p[3], hs, d;
            uint32_t col, cr8, cg8, cb8, ca8;
            int k;
            if (!readable(pt, 0x30)) break;
            pf = (const float *)pt;
            xform34(om, pf + 9, p);                    /* +0x24 */
            d = (p[0] - campos[0]) * cf[0] + (p[1] - campos[1]) * cf[1] + (p[2] - campos[2]) * cf[2];
            if (d < 1.0f) continue;
            /* The stock renderer sizes particles in screen space: half size in pixels =
             * size x viewport width x K / depth, with K = 1.0 (measured with the trace
             * probe). In world units that is size x 2 x tan(xfov / 2). */
            hs = pf[7] * 2.0f * (float)tan(g_cur_xfov * 0.5) * g_particle_scale;   /* +0x1C */
            if (!(hs > 0)) continue;
            cr8 = (uint32_t)(fminf(fmaxf(pf[3] * o[0x94] / 255.0f, 0), 255));
            cg8 = (uint32_t)(fminf(fmaxf(pf[4] * o[0x95] / 255.0f, 0), 255));
            cb8 = (uint32_t)(fminf(fmaxf(pf[5] * o[0x96] / 255.0f, 0), 255));
            ca8 = (uint32_t)(fminf(fmaxf(pf[6] * o[0x97], 0), 255));
            col = cr8 | (cg8 << 8) | (cb8 << 16) | (ca8 << 24);
            {
                static const float cx[6] = { -1, 1, 1, -1, 1, -1 }, cy[6] = { 1, 1, -1, 1, -1, -1 };
                WVertex *w = vv + nv;
                for (k = 0; k < 6; k++) {
                    int a;
                    for (a = 0; a < 3; a++) (&w[k].x)[a] = p[a] + cr[a] * hs * cx[k] + cu[a] * hs * cy[k];
                    w[k].u = cx[k] > 0 ? 1.0f : 0.0f;
                    w[k].v = cy[k] > 0 ? 0.0f : 1.0f;
                    w[k].lu = w[k].lv = 0;
                    w[k].rgba = 0;
                    cc[nv + k] = col;
                }
            }
            list[n].tex = tex;
            list[n].blend = blend;
            list[n].depth = d;
            list[n].first = nv; list[n].count = 6; list[n].nodepth = 0;
            nv += 6;
            n++;
        }
    }
    {   /* canvases (type 10): the game draws them itself through g_cv_iface */
        CanvasCtx cx;
        cx.vv = vv; cx.cc = cc; cx.nv = &nv; cx.list = list; cx.n = &n;
        cx.campos = campos; cx.cr = cr; cx.cu = cu; cx.cf = cf;
        g_cv = &cx;
        for (i = 0; i < g_nvis_objs && n < MAX_SPRITES; i++) {
            const uint8_t *o = g_vis_objs[i];
            CanvasFn fn;
            if (o[OBJ_TYPE] != 10 || !readable(o, 0x1B8)) continue;
            if (g_cv_log < 3) {
                rlog("canvas %p: fn %08lx user %08lx flags %08lx flags2 %08lx +188 %08lx pos %d,%d,%d", (const void *)o,
                     (unsigned long)RD32(o, 0x1B0), (unsigned long)RD32(o, 0x1B4), (unsigned long)RD32(o, OBJ_FLAGS),
                     (unsigned long)RD32(o, OBJ_FLAGS2), (unsigned long)RD32(o, 0x188),
                     (int)((const float *)(o + OBJ_POS))[0], (int)((const float *)(o + OBJ_POS))[1], (int)((const float *)(o + OBJ_POS))[2]);
                g_cv_log++;
            }
            if (!RD32(o, 0x1B0)) continue;
            if (RD32(o, OBJ_FLAGS2) & 0x100) continue;
            fn = (CanvasFn)(uintptr_t)RD32(o, 0x1B0);
            cx.obj = o;
            cx.camspace = (RD32(o, OBJ_FLAGS) & 0x40) != 0;
            cv_reset();
            fn(&g_cv_iface, (void *)o, (void *)(uintptr_t)RD32(o, 0x1B4));
            ncv++;
        }
        g_cv = NULL;
        if (ncv && g_cv_log < 8) {
            const uint8_t *co = NULL;
            const float *op;
            for (i = 0; i < g_nvis_objs && !co; i++) if (g_vis_objs[i][OBJ_TYPE] == 10) co = g_vis_objs[i];
            op = (const float *)(co + OBJ_POS);
            rlog("canvas: %lu drawn, %lu prims, %lu tris, settex %lu (last %p ok %d), fn %08lx flags %08lx pos %d,%d,%d",
                 (unsigned long)ncv, (unsigned long)g_cv_stat[0], (unsigned long)g_cv_stat[1], (unsigned long)g_cv_stat[2],
                 g_cv_lasttex, g_cv_tex != NULL, (unsigned long)RD32(co, 0x1B0),
                 (unsigned long)RD32(co, OBJ_FLAGS), (int)op[0], (int)op[1], (int)op[2]);
            g_cv_log++;
        }
    }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_spr_vb, 0);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_spr_cvb, 0);
    if (logged < 2) { rlog("sprites: %lu drawn", (unsigned long)n); logged++; }
    {   /* in-game particle diagnostics (menu frames don't count): log when the
           number of visible systems changes, or the quad count jumps, or every 5 s */
        static int plog;
        static DWORD plast;
        static uint32_t prev_quads, prev_sys = 0xFFFFFFFFu;
        if (g_cur_sd && RD32(g_cur_sd, 0) == 1) {
            uint32_t q, nsys = 0, quads = n - nspr;
            DWORD now = GetTickCount();
            for (q = 0; q < g_nvis_objs; q++) if (g_vis_objs[q][OBJ_TYPE] == 6) nsys++;
            {   /* describe each newly seen particle system once (up to 300) and
                   count object types the renderer doesn't draw yet */
                static const uint8_t *seen[64];
                static uint32_t nseen, ndesc, tlast_log;
                uint32_t tc[16] = { 0 };
                for (q = 0; q < g_nvis_objs; q++) {
                    const uint8_t *o = g_vis_objs[q];
                    uint32_t t = o[OBJ_TYPE], j;
                    if (t < 16) tc[t]++;
                    if (t != 6 || ndesc >= 300) continue;
                    for (j = 0; j < nseen && seen[j] != o; j++) ;
                    if (j < nseen) continue;
                    seen[nseen++ % 64] = o; if (nseen > 64) nseen = 64;
                    {
                        const uint8_t *pt = readable(o, 0x240) ? RDPTR(o, 0x1D0) : NULL;
                        void *st = readable(o, 0x240) ? (void *)(uintptr_t)RD32(o, 0x1F0) : NULL;
                        RTexture *tx = st ? get_texture(st) : NULL;
                        int sz = -1, a = -1, r = -1, g = -1, b = -1;
                        if (pt && pt != o + 0x1B0 && readable(pt, 0x30)) {
                            const float *pf = (const float *)pt;
                            sz = (int)(pf[7] * 100); a = (int)(pf[6] * 100);
                            r = (int)pf[3]; g = (int)pf[4]; b = (int)pf[5];
                        }
                        rlog("psys %p: tex %p (%s %ux%u) count %lu flags %08lx flags2 %08lx objcol %02x%02x%02x%02x first size x100 %d rgb %d,%d,%d alpha x100 %d",
                             (void *)o, st, tx ? "ok" : "NONE", tx ? tx->w : 0, tx ? tx->h : 0,
                             (unsigned long)RD32(o, 0x230), (unsigned long)RD32(o, OBJ_FLAGS),
                             (unsigned long)RD32(o, OBJ_FLAGS2), o[0x94], o[0x95], o[0x96], o[0x97],
                             sz, r, g, b, a);
                        ndesc++;
                    }
                }
                if ((tc[7] || tc[8] || tc[10]) && now - tlast_log > 1000 && ndesc < 300) {
                    rlog("undrawn types visible: polygrid %lu linesystem %lu canvas %lu",
                         (unsigned long)tc[7], (unsigned long)tc[8], (unsigned long)tc[10]);
                    tlast_log = now; ndesc++;
                }
            }
            int jump = quads > prev_quads + 16 || quads + 16 < prev_quads;
            if (plog < 2000 && (nsys != prev_sys || jump || now - plast > 5000)) {
                rlog("particles: %lu systems visible, %lu particle quads, %lu sprite quads",
                     (unsigned long)nsys, (unsigned long)quads, (unsigned long)nspr);
                plog++;
                plast = now;
                prev_sys = nsys;
                prev_quads = quads;
            }
        }
    }
    if (!n) return;
    qsort(list, n, sizeof list[0], cmp_spr);
    {
        ID3D11Buffer *vbs[2] = { g_spr_vb, g_spr_cvb };
        UINT strides[2] = { sizeof(WVertex), 4 }, offs[2] = { 0, 0 };
        ID3D11SamplerState *ss[2] = { g_samp_linear, g_samp_linear };
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 2, vbs, strides, offs);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_spr, NULL, 0);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 2, ss);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_test, 0);
    }
    {
        int cur = -1, curnd = 0;
        float curg = 1.0f;
        for (i = 0; i < n; i++) {
            float eg = list[i].blend == SPR_ADD || list[i].blend == SPR_ALPHA ? emis_gain(list[i].tex) : 1.0f;
            if (list[i].blend != cur || eg != curg) {
                cur = list[i].blend;
                curg = eg;
                {   /* fog like stock's sprites: additive ones towards black, multiplicative ones towards white */
                    float fl[4] = { 1, 0, 0, 1 }, tn[4];
                    fl[2] = cur == SPR_ADD ? 1.0f : cur == SPR_MUL ? 2.0f : 0.0f;
                    tn[0] = tn[1] = tn[2] = eg; tn[3] = g_spr_sat / 100.0f;   /* light sources brighter (glow) */
                    set_world_rows_t(NULL, tn, fl);
                }
                ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[cur == SPR_ADD ? OPT2D_ADD : cur == SPR_MUL ? OPT2D_MULTIPLY :
                                                                   cur == SPR_SOLID ? OPT2D_SOLID : OPT2D_ALPHA],
                                                    bf, 0xFFFFFFFFu);
            }
            if (list[i].nodepth != curnd) {
                curnd = list[i].nodepth;
                ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, curnd ? g_ds_off : g_ds_test, 0);
            }
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, list[i].tex ? &list[i].tex->srv : &g_white_srv);
            ID3D11DeviceContext_Draw(g_ctx, list[i].count, list[i].first);
        }
        if (curnd) ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_test, 0);
        set_world_rows(NULL);
    }
}

/* Object-to-world transform for the 3D shader: rows of the engine's 4x4
 * (row-major, translation in the last column). NULL = identity. */
static void set_world_rows_t(const float *m, const float *tint, const float *flags)
{
    static const float ident[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    static const float one[4] = { 1, 1, 1, 1 }, deff[4] = { 1, 0, 0, 0 };
    D3D11_MAPPED_SUBRESOURCE map;
    if (!g_cbw) return;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cbw, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, m ? m : ident, 48);
        memcpy((uint8_t *)map.pData + 48, tint ? tint : one, 16);
        memcpy((uint8_t *)map.pData + 64, flags ? flags : deff, 16);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cbw, 0);
    }
}
static void set_world_rows(const float *m) { set_world_rows_t(m, NULL, NULL); }

/* World models (type 2): +0x1B0 is their WorldBsp; +0x1F8 their current
 * transform (identity until a door or lift moves). */
#define WM_BSP 0x1B0
#define WM_XF  0x1F8
static float g_wm_xf[1024][12];   /* world-model transforms computed from position and rotation */
static uint8_t *g_all_wm[1024];   /* every world-model object the tree query returns, wanted or not */
static uint32_t g_nall_wm;
static int obj_wanted(const uint8_t *obj);
static void update_world_models(RenderContext *rc)
{
    uint32_t i, b;
    static int logged;
    uint32_t matched = 0, moved = 0;
    if (!rc->nbsps) return;
    memset(rc->bsp_xf, 0, rc->nbsps * sizeof *rc->bsp_xf);
    memset(rc->wmvis, 0, rc->nbsps);
    memset(rc->wmown, 0, rc->nbsps);
    memset(rc->wmck, 0, rc->nbsps);
    memset(rc->wmcol, 0xFF, rc->nbsps * 4);
    for (i = 0; i < g_nvis_objs; i++) {
        const uint8_t *o = g_vis_objs[i], *bsp;
        const float *m;
        if (o[OBJ_TYPE] != 2 || !readable(o, WM_XF + 64)) continue;
        bsp = RDPTR(o, WM_BSP);
        for (b = 0; b < rc->nbsps; b++) if (rc->bsps[b] == bsp) break;
        if (b == rc->nbsps) continue;
        matched++;
        rc->wmvis[b] = 1;
        if (RD32(o, OBJ_FLAGS2) & 0x02) rc->wmck[b] = 1;
        rc->wmcol[b] = (uint32_t)o[0x97] << 24 | (uint32_t)o[0x94] << 16 | (uint32_t)o[0x95] << 8 | o[0x96];
        {   /* diagnostics: which BSPs have a visible world-model object, with its flags */
            static int nwl;
            static const RenderContext *wrc;
            if (wrc != rc) { wrc = rc; nwl = 0; }
            if (nwl < 80) {
                const float *op = (const float *)(o + OBJ_POS), *oq = (const float *)(o + 0x9C), *xf = (const float *)(o + WM_XF);
                char nm[33]; int q2;
                for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
                nm[q2] = 0;
                nwl++;
                rlog("  wm obj %p bsp %lu '%s' flags %08lx flags2 %08lx pos %d,%d,%d rot x1000 %d,%d,%d,%d xf t %d,%d,%d diag x1000 %d,%d,%d",
                     (const void *)o, (unsigned long)b, nm, (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)RD32(o, OBJ_FLAGS + 4),
                     (int)op[0], (int)op[1], (int)op[2], (int)(oq[0] * 1000), (int)(oq[1] * 1000), (int)(oq[2] * 1000), (int)(oq[3] * 1000),
                     (int)xf[3], (int)xf[7], (int)xf[11], (int)(xf[0] * 1000), (int)(xf[5] * 1000), (int)(xf[10] * 1000));
                if (nwl <= 3) rlog_dump("  wm obj", o + 0x180, 0x80);
                if (nwl <= 3) rlog_dump("  wm bsp", bsp, 0x100);
            }
        }
        m = (const float *)(o + WM_XF);
        if (g_diag && readable(bsp, 0xF4) && strncmp((const char *)bsp + 4, "final_pad", 9) == 0) {   /* diagnostics: the alien intro's lift */
            static DWORD lastfp;
            DWORD now = GetTickCount();
            if (now - lastfp > 1000) {
                const float *op = (const float *)(o + OBJ_POS), *bmin = (const float *)(bsp + 0xC4), *bmax = (const float *)(bsp + 0xD0),
                            *orig = (const float *)(bsp + 0xE8), *oq = (const float *)(o + 0x9C);
                lastfp = now;
                rlog("final_pad: pos %d,%d,%d rot x1000 %d,%d,%d,%d xf t %d,%d,%d diag x1000 %d,%d,%d | bsp box %d,%d,%d..%d,%d,%d +E8 %d,%d,%d",
                     (int)op[0], (int)op[1], (int)op[2], (int)(oq[0] * 1000), (int)(oq[1] * 1000), (int)(oq[2] * 1000), (int)(oq[3] * 1000),
                     (int)m[3], (int)m[7], (int)m[11], (int)(m[0] * 1000), (int)(m[5] * 1000), (int)(m[10] * 1000),
                     (int)bmin[0], (int)bmin[1], (int)bmin[2], (int)bmax[0], (int)bmax[1], (int)bmax[2], (int)orig[0], (int)orig[1], (int)orig[2]);
                rlog_dump("  final_pad bsp", bsp + 0xA0, 0x60);
            }
        }
        if (g_wm_pose && b < 1024 && readable(bsp, 0xF4) &&
            m[0] == 1 && m[5] == 1 && m[10] == 1 && m[1] == 0 && m[2] == 0 && m[4] == 0 &&
            m[6] == 0 && m[8] == 0 && m[9] == 0 && m[3] == 0 && m[7] == 0 && m[11] == 0) {
            /* The engine moves lifts and doors by their object position and rotation and leaves +0x1F8 at
               identity (the alien intro's 'final_pad' lift, lowered into its pit). The WorldBsp keeps where it
               was built: bounding box at +0xC4/+0xD0 and its original position at +0xE8. Current transform:
               v' = pos + R * (v - orig). */
            const float *bmin = (const float *)(bsp + 0xC4), *bmax = (const float *)(bsp + 0xD0), *orig = (const float *)(bsp + 0xE8);
            const float *pos = (const float *)(o + OBJ_POS);
            int k, inside = 1;
            /* +0xE8 is the world model's translation when it was built; it need not lie inside its geometry
               (final_pad: the lift's geometry sits at 12240-12304 while its object starts higher). Only reject
               values that are clearly not positions. */
            (void)bmin; (void)bmax;
            if (orig[0] == 0 && orig[1] == 0 && orig[2] == 0) inside = 0;   /* unset */
            for (k = 0; k < 3; k++)
                if (!(orig[k] == orig[k]) || fabsf(orig[k]) > 1e6f || fabsf(pos[k] - orig[k]) > 20000.0f) inside = 0;
            if (inside) {
                float r[3], u[3], f[3], *w = g_wm_xf[b];
                quat_basis((const float *)(o + 0x9C), r, u, f);
                for (k = 0; k < 3; k++) {
                    w[k * 4 + 0] = r[k]; w[k * 4 + 1] = u[k]; w[k * 4 + 2] = f[k];
                    w[k * 4 + 3] = pos[k] - (r[k] * orig[0] + u[k] * orig[1] + f[k] * orig[2]);
                }
                if (fabsf(w[3]) > 0.01f || fabsf(w[7]) > 0.01f || fabsf(w[11]) > 0.01f ||
                    fabsf(w[0] - 1) > 1e-4f || fabsf(w[5] - 1) > 1e-4f || fabsf(w[10] - 1) > 1e-4f) {
                    static int plog;
                    char nm[33]; int q2;
                    m = w;
                    if (plog < 12) {
                        plog++;
                        for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
                        nm[q2] = 0;
                        rlog("  wm '%s' moved: built at %d,%d,%d, now at %d,%d,%d", nm, (int)orig[0], (int)orig[1], (int)orig[2],
                             (int)pos[0], (int)pos[1], (int)pos[2]);
                    }
                }
            }
        }
        if (m[0] != 1 || m[5] != 1 || m[10] != 1 || m[1] != 0 || m[2] != 0 || m[4] != 0 ||
            m[6] != 0 || m[8] != 0 || m[9] != 0 || m[3] != 0 || m[7] != 0 || m[11] != 0) {
            rc->bsp_xf[b] = m;
            moved++;
            if (logged < 1) {
                int k;
                for (k = 0; k < 4; k++)
                    rlog("  wm %p bsp %lu m[%d] = %d %d %d %d (x1000)", (const void *)o, (unsigned long)b, k,
                         (int)(m[k * 4] * 1000), (int)(m[k * 4 + 1] * 1000), (int)(m[k * 4 + 2] * 1000), (int)(m[k * 4 + 3] * 1000));
                rlog("  wm pos %d,%d,%d", (int)((const float *)(o + OBJ_POS))[0], (int)((const float *)(o + OBJ_POS))[1],
                     (int)((const float *)(o + OBJ_POS))[2]);
            }
        }
    }
    {   /* which world models belong to an object at all; log the ones the visibility filter drops */
        static int nul;
        for (i = 0; i < g_nall_wm; i++) {
            const uint8_t *o = g_all_wm[i], *bsp = RDPTR(o, WM_BSP);
            char nm[33]; int q2;
            for (b = 0; b < rc->nbsps; b++) if (rc->bsps[b] == bsp) break;
            if (b == rc->nbsps) continue;
            if (obj_wanted(o)) continue;
            rc->wmown[b] = 1;   /* owned by an object that is not visible (a door's other state, a switch) */
            if (nul >= 12) continue;
            for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
            nm[q2] = 0;
            nul++;
            rlog("  dropped wm obj %p bsp %lu '%s' flags %08lx flags2 %08lx +124 %08lx", (const void *)o, (unsigned long)b, nm,
                 (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)RD32(o, OBJ_FLAGS2), (unsigned long)RD32(o, 0x124));
        }
    }
    {   /* diagnostics, once per level: world-model BSPs that end up hidden */
        static const RenderContext *seen;
        static int frames;
        if (seen != rc && ++frames > 120) {   /* a couple of seconds into the level, once the object lists are filled */
            int nh = 0;
            seen = rc; frames = 0;
            for (b = 0; b < rc->nbsps && nh < 80; b++) {
                const uint8_t *bsp = rc->bsps[b];
                char nm[33]; int q2;
                if (rc->wm[b] != 1 || rc->wmvis[b] || !bsp) continue;
                for (q2 = 0; q2 < 32 && bsp[4 + q2] >= 32 && bsp[4 + q2] < 127; q2++) nm[q2] = (char)bsp[4 + q2];
                nm[q2] = 0;
                nh++;
                rlog("  wm bsp %lu '%s' not visible, invisible owner %d, lit %d, polys %lu", (unsigned long)b, nm, rc->wmown[b], rc->wmlit[b], (unsigned long)RD32(bsp, 0xA4));
            }
        }
    }
    if (logged < 3 && (moved || logged == 0)) {
        logged++;
        rlog("world models: %lu matched to BSPs, %lu transformed", (unsigned long)matched, (unsigned long)moved);
    }
}

/* View * projection for a camera, written to the 3D constant buffer. */
static void write_camera(const float *pos, const float *rot, float xfov, float yfov, float nearz, float farz,
                         int hdr_on, float *r, float *u, float *f)
{
    D3D11_MAPPED_SUBRESOURCE map;
    float m[16], sx, sy, a, bq;
    memcpy(g_cam.pos, pos, 12); memcpy(g_cam.rot, rot, 16);
    g_cam.xfov = xfov; g_cam.yfov = yfov; g_cam.nearz = nearz; g_cam.farz = farz; g_cam.hdr_on = hdr_on;
    quat_basis(rot, r, u, f);
    sx = 1.0f / (float)tan(xfov * 0.5);
    sy = 1.0f / (float)tan(yfov * 0.5);
    a = farz / (farz - nearz);
    bq = -nearz * farz / (farz - nearz);
    /* row-vector convention: clip = [x y z 1] * M, M = View * Proj */
    m[0] = r[0] * sx; m[1] = u[0] * sy; m[2]  = f[0] * a; m[3]  = f[0];
    m[4] = r[1] * sx; m[5] = u[1] * sy; m[6]  = f[1] * a; m[7]  = f[1];
    m[8] = r[2] * sx; m[9] = u[2] * sy; m[10] = f[2] * a; m[11] = f[2];
    {
        float tx = -(pos[0] * r[0] + pos[1] * r[1] + pos[2] * r[2]);
        float ty = -(pos[0] * u[0] + pos[1] * u[1] + pos[2] * u[2]);
        float tz = -(pos[0] * f[0] + pos[1] * f[1] + pos[2] * f[2]);
        m[12] = tx * sx; m[13] = ty * sy; m[14] = tz * a + bq; m[15] = tz;
    }
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb3d, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        /* HLSL mul(v, M) with default column-major packing needs the transpose */
        float *o = (float *)map.pData;
        int i, j;
        for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) o[i * 4 + j] = m[j * 4 + i];
        o[16] = g_lmscale * g_lm_sat; o[17] = (float)g_lmdebug; o[18] = hdr_on ? 1.0f : 0.0f; o[19] = g_normals_off ? 0.0f : (float)g_normals / 100.0f;
        /* voff: added to positions for shading only (fog, dynamic lights) when they are relative to the camera */
        o[20] = g_cam_voff[0]; o[21] = g_cam_voff[1]; o[22] = g_cam_voff[2]; o[23] = 0;
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb3d, 0);
    }
}

/* the last camera again with another near plane (the really-close objects: stock ReallyCloseNearZ, 0.01) */
static void write_camera_near(float nearz, float farz, int rel)
{
    float pos[3] = { 0, 0, 0 }, rot[4], r[3], u[3], f[3], keep[3];
    float n0 = g_cam.nearz, f0 = g_cam.farz;
    memcpy(keep, g_cam.pos, 12);
    if (!rel) memcpy(pos, g_cam.pos, 12);
    else memcpy(g_cam_voff, g_cam.pos, 12);
    memcpy(rot, g_cam.rot, 16);
    write_camera(pos, rot, g_cam.xfov, g_cam.yfov, nearz, farz, g_cam.hdr_on, r, u, f);
    g_cam.nearz = n0; g_cam.farz = f0;   /* the scene's own planes stay what write_camera_near(g_cam.nearz, g_cam.farz) puts back */
    memcpy(g_cam.pos, keep, 12);
    g_cam_voff[0] = g_cam_voff[1] = g_cam_voff[2] = 0;
}

/* Sky (draw mode 1): SceneDesc +0x84/+0x90 sky box min/max, +0x9C/+0xA8 sky
 * view min/max (the sky camera position range), +0xB4/+0xB8 sky objects.
 * The sky objects (world models placed far outside the level) are drawn
 * first from the sky camera with the main camera's rotation; the level's
 * sky-flagged polygons are left out, so the sky shows through them. */
#define SD_SKY_MIN      0x84
#define SD_SKY_VIEWMIN  0x9C
#define SD_SKY_VIEWMAX  0xA8
#define SD_SKY_OBJS     0xB4
#define SD_SKY_COUNT    0xB8

static int mark_sky_bsps(RenderContext *rc, const uint8_t *sd, const float *campos, float *skypos)
{
    const uint8_t *list = RDPTR(sd, SD_SKY_OBJS);
    uint32_t n = RD32(sd, SD_SKY_COUNT), i, b, found = 0;
    const float *vmin = (const float *)(sd + SD_SKY_VIEWMIN), *vmax = (const float *)(sd + SD_SKY_VIEWMAX);
    int k;
    if (!rc->sky) return 0;
    memset(rc->sky, 0, rc->nbsps);
    if (!n || n > 4096 || !readable(list, n * 4)) return 0;
    for (i = 0; i < n; i++) {
        const uint8_t *o = RDPTR(list, i * 4), *bsp;
        if (!readable(o, 0x200) || o[OBJ_TYPE] != 2) continue;
        bsp = RDPTR(o, WM_BSP);
        for (b = 0; b < rc->nbsps; b++)
            if (rc->bsps[b] == bsp) { rc->sky[b] = (uint8_t)(i < 254 ? i + 1 : 255); found++; break; }   /* list order + 1 */
    }
    /* sky camera: the view range is usually a single point; otherwise move
     * within it in proportion to the camera's place in the level */
    for (k = 0; k < 3; k++) {
        (void)campos;
        skypos[k] = 0.5f * (vmin[k] + vmax[k]);
    }
    return (int)found;
}

/* Dynamic lights on level surfaces: visible light objects (type 4) go to the
 * world shader (b2), nearest first, at most 16. Light = colour / 255 x
 * (1 - distance / radius) x N.L with the face normal; models get the same
 * lights on the CPU (gather_model_lights). count 0 turns them off (sky pass,
 * models). */
#define MAX_DLIGHTS 16
static float g_dl_scale = 1.0f;   /* cvar avp2m_dlscale x100 */
static int g_world_sun = 1;       /* cvar avp2m_worldsun */
static void write_dlights_f(const float *campos, int enable, int fog);
static void write_dlights(const float *campos, int enable) { write_dlights_f(campos, enable, enable); }
static void write_dlights_f(const float *campos, int enable, int fog)
{
    D3D11_MAPPED_SUBRESOURCE map;
    float buf[4 + 8 * MAX_DLIGHTS + 8 + 16 + 12];
    float dd[MAX_DLIGHTS];
    uint32_t i, n = 0;
    static int dlog;
    if (!g_cbdl) return;
    memset(buf, 0, sizeof buf);
    if (enable && g_dl_scale > 0) {
        for (i = 0; i < g_nvis_objs; i++) {
            const uint8_t *o = g_vis_objs[i];
            const float *p;
            float rad, d2;
            uint32_t j, slot;
            if (o[OBJ_TYPE] != 4 || !readable(o, 0x1B4)) continue;
            if (g_light_flags && (RD32(o, OBJ_FLAGS) & 0x80)) continue;   /* FLAG_ONLYLIGHTOBJECTS: not the world (stock ApplyVisibleDynamicLight) */
            p = (const float *)(o + OBJ_POS);
            rad = *(const float *)(o + 0x1B0);
            if (!(rad > 0) || (o[0x94] | o[0x95] | o[0x96]) == 0) continue;
            d2 = (p[0] - campos[0]) * (p[0] - campos[0]) + (p[1] - campos[1]) * (p[1] - campos[1]) + (p[2] - campos[2]) * (p[2] - campos[2]);
            if (n < MAX_DLIGHTS) slot = n++;
            else {   /* replace the farthest if this one is nearer */
                slot = 0;
                for (j = 1; j < n; j++) if (dd[j] > dd[slot]) slot = j;
                if (dd[slot] <= d2) continue;
            }
            dd[slot] = d2;
            buf[4 + slot * 4 + 0] = p[0]; buf[4 + slot * 4 + 1] = p[1]; buf[4 + slot * 4 + 2] = p[2];
            buf[4 + slot * 4 + 3] = rad;
            buf[4 + 4 * MAX_DLIGHTS + slot * 4 + 0] = o[0x94] / 255.0f;
            buf[4 + 4 * MAX_DLIGHTS + slot * 4 + 1] = o[0x95] / 255.0f;
            buf[4 + 4 * MAX_DLIGHTS + slot * 4 + 2] = o[0x96] / 255.0f;
            {   /* log each light object once */
                static const uint8_t *seen[128];
                static uint32_t nseen;
                uint32_t q;
                for (q = 0; q < nseen && seen[q] != o; q++) ;
                if (q == nseen && nseen < 128) seen[nseen++] = o; else q = 0xFFFFFFFFu;
                if (q != 0xFFFFFFFFu && dlog < 100) dlog++; else goto logged_dl;
            }
            {
                rlog("dlight %p at %d,%d,%d radius %d color %d,%d,%d flags %08lx", (const void *)o, (int)p[0], (int)p[1], (int)p[2],
                     (int)rad, o[0x94], o[0x95], o[0x96], (unsigned long)RD32(o, OBJ_FLAGS));
            }
logged_dl:;
        }
    }
    buf[0] = (float)n;
    buf[1] = g_dl_scale;
    /* avp2m_dlstock 1 (stock, avp2src mr_LightPolyLM / mr_DrawPolyDynLights): a light adds (2C - 1) x
       min(1, (1 - d^2/r^2) x LightSaturate), no N.L, into the lightmap before it is doubled; a vertex-lit
       surface gets half that per Saturate step. z: the vertex-lit factor (0 = the old formula), w: LightSaturate */
    buf[2] = g_dl_stock ? g_lm_sat * 0.5f : 0.0f;
    buf[3] = g_light_saturate;
    /* global (sky) light on vertex-lit level surfaces: RenderStruct +0x138 is
       the direction the light travels, +0x144 its colour (0-255). The stock
       renderer lights upward-facing vertex-lit ground with it (moonlight in
       Unwelcome Guests); lightmapped surfaces already have it baked. */
    if (enable && g_world_sun && g_rs && readable((const uint8_t *)g_rs + 0x138, 0x18)) {
        const float *d = (const float *)((const uint8_t *)g_rs + 0x138), *c = d + 3;
        float *sd = buf + 4 + 8 * MAX_DLIGHTS;
        if (c[0] > 0 || c[1] > 0 || c[2] > 0) {
            sd[0] = -d[0]; sd[1] = -d[1]; sd[2] = -d[2];
            sd[4] = c[0] / 255.0f; sd[5] = c[1] / 255.0f; sd[6] = c[2] / 255.0f; sd[7] = 1;
        }
    }
    if (fog && g_fog_on) {   /* the level's fog, from the console variables the game sets */
        float *fb = buf + 4 + 8 * MAX_DLIGHTS + 8;
        int q;
        for (q = 0; q < 3; q++) {
            float c = g_fog[q] < 0 ? 0 : g_fog[q] > 255 ? 255 : g_fog[q];
            fb[q] = g_fog_sqrt ? (float)sqrt(c * 0.001953125) : c / 255.0f;   /* stock: (uint8)(sqrt(c / 512) x 255) */
            if (fb[q] > 1) fb[q] = 1;
        }
        fb[3] = 1;
        fb[4] = g_fog[3]; fb[5] = g_fog[4]; fb[6] = g_fog[5]; fb[7] = g_fog[6];
        if (g_fog_sky) { fb[4] = g_sky_fog[0]; fb[5] = g_sky_fog[1]; fb[6] = 0; }   /* stock d3d_CalcSkyFogAlpha: plain distance fog */
        fb[8] = g_fog[7]; fb[9] = g_fog[8]; fb[10] = g_fog[9]; fb[11] = g_fog[10];
        fb[12] = g_fog[11] != 0 ? 255.0f / g_fog[11] : 0; fb[13] = campos[0]; fb[14] = campos[1]; fb[15] = campos[2];
    }
    {   /* light scale / add (stock's screen passes, d3d_DrawLightScalePoly / d3d_DrawLightAddPoly) and world colour */
        float *pb = buf + 4 + 8 * MAX_DLIGHTS + 8 + 16;
        int k;
        for (k = 0; k < 3; k++) { pb[k] = 1; pb[4 + k] = 0; pb[8 + k] = 1; }
        if (g_screen_pass && g_cur_sd && readable(g_cur_sd, 0x80)) {
            const float *sc = (const float *)(g_cur_sd + 0x50), *ad = (const float *)(g_cur_sd + 0x74),
                        *wc = (const float *)(g_cur_sd + 0x5C);
            int unit = 1;
            for (k = 0; k < 3; k++) if (!(sc[k] > 0.99f && sc[k] < 1.01f)) unit = 0;
            {   /* all-zero values (a scene that never set them) are taken as "no change", logged */
                static int zlog;
                int zs = sc[0] == 0 && sc[1] == 0 && sc[2] == 0, zw = wc[0] == 0 && wc[1] == 0 && wc[2] == 0;
                if ((zs || zw) && zlog < 5) { zlog++; rlog("scene: zero light scale %d / world colour %d (draw mode %lu) ignored", zs, zw, (unsigned long)RD32(g_cur_sd, 0)); }
                if (zs) unit = 1;
                if (zw) wc = NULL;
            }
            {   /* log the values when they change */
                static float last[9]; static int nlog;
                float cur[9];
                for (k = 0; k < 3; k++) { cur[k] = sc[k]; cur[3 + k] = ad[k]; cur[6 + k] = wc ? wc[k] : 1; }
                if (nlog < 40 && memcmp(cur, last, sizeof cur)) {
                    memcpy(last, cur, sizeof last); nlog++;
                    rlog("screen: light scale x1000 %d,%d,%d add x1000 %d,%d,%d world colour x1000 %d,%d,%d",
                         (int)(cur[0] * 1000), (int)(cur[1] * 1000), (int)(cur[2] * 1000), (int)(cur[3] * 1000), (int)(cur[4] * 1000),
                         (int)(cur[5] * 1000), (int)(cur[6] * 1000), (int)(cur[7] * 1000), (int)(cur[8] * 1000));
                }
            }
            for (k = 0; k < 3; k++) {
                if (!unit && !g_invert_hack) pb[k] = sc[k] < 0 ? 0 : sc[k] > 2 ? 2 : sc[k];   /* stock: scale x 127.5 in a byte */
                if (g_light_add_poly) pb[4 + k] = ad[k] < 0.001f ? 0 : ad[k] > 1 ? 1 : ad[k];
                pb[8 + k] = wc && wc[k] >= 0 && wc[k] < 4 ? wc[k] : 1;
            }
        }
        pb[3] = pb[7] = 0;
        pb[11] = g_lm_fullbright ? 1.0f : 0.0f;   /* LMFullBright: no lightmap or vertex-light pass, the texture alone */
    }
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cbdl, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, buf, sizeof buf);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cbdl, 0);
    }
}

/* Animated light: when any baked light animation changes frame, blend or
 * intensity, relight the polygons that use one (lightmap rectangles and
 * vertex colours) with the same code that built them. */
static void update_light_anims(RenderContext *rc)
{
    const uint8_t *world = (const uint8_t *)rc->world, *anims;
    uint32_t na, ai, changed = 0, i;
    static uint32_t lmpix[LM_MAX_TEXELS];
    static int ulog;
    if ((!rc->ndlm && !rc->ndgv) || !readable(world, 0x10)) return;
    if (!g_light_anims) return;   /* cvar avp2m_lightanims 0: keep the lightmaps as loaded (diagnostics) */
    anims = RDPTR(world, 0x08);
    na = RD32(world, 0x0C);
    if (!na || na > 4096 || !readable(anims, (UINT_PTR)na * 0x60)) return;
    if (rc->nanim_state != na) {
        free(rc->anim_state);
        rc->anim_state = (uint32_t *)calloc(na * 4, 4);
        rc->nanim_state = rc->anim_state ? na : 0;
        changed = 1;
    }
    if (!rc->anim_state) return;
    for (ai = 0; ai < na; ai++) {
        const uint32_t *a = (const uint32_t *)(anims + ai * 0x60);
        uint32_t *st = rc->anim_state + ai * 4;
        if (st[0] != a[13] || st[1] != a[14] || st[2] != a[15] || st[3] != a[16]) {
            static int alog;
            /* frames, blend and intensity changes of the non-flickering kind are worth a line: a layer switched on or
               off (StarLightView__SV layers are how vision modes relight a level) */
            if (alog < 80 && (st[0] != a[13] || ((st[3] == 0) != (a[16] == 0)))) {
                char nm[33];
                memcpy(nm, a, 32); nm[32] = 0;
                { int z; for (z = 0; z < 32 && nm[z]; z++) if (nm[z] < 32 || nm[z] > 126) { nm[z] = 0; break; } }
                alog++;
                rlog("light anim %lu '%s' frames %ld,%ld blend %lu intensity x1000 %d", (unsigned long)ai, nm, (long)(int32_t)a[13],
                     (long)(int32_t)a[14], (unsigned long)(a[15] & 255), (int)(*(const float *)&a[16] * 1000.0f));
            }
            st[0] = a[13]; st[1] = a[14]; st[2] = a[15]; st[3] = a[16];
            changed = 1;
        }
    }
    if (!changed) return;
    for (i = 0; i < rc->ndlm; i++) {
        const struct DynLM *d = &rc->dlm[i];
        D3D11_BOX box;
        if (d->page < 0 || d->page >= rc->nlmpages || !rc->lmpages[d->page].tex) continue;
        if (!lm_gather(world, d->poly, (uint32_t)d->w, (uint32_t)d->h, lmpix)) memset(lmpix, 0, (size_t)d->w * d->h * 4);
        box.left = (UINT)d->x; box.top = (UINT)d->y; box.right = (UINT)(d->x + d->w); box.bottom = (UINT)(d->y + d->h);
        box.front = 0; box.back = 1;
        ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)rc->lmpages[d->page].tex, 0, &box, lmpix, (UINT)d->w * 4, 0);
    }
    if (rc->ndgv && rc->vcol && rc->cvb) {
        static uint32_t *cols;
        static uint32_t ncols;
        D3D11_MAPPED_SUBRESOURCE map;
        if (ncols < rc->ndgv_cols) { free(cols); cols = (uint32_t *)malloc(rc->ndgv_cols * 4); ncols = cols ? rc->ndgv_cols : 0; }
        if (cols) {
            for (i = 0; i < rc->ndgv; i++) {
                const struct DynGV *g = &rc->dgv[i];
                if (!lm_vertex_colors(world, g->poly, g->nv, cols + g->first)) memset(cols + g->first, 0, g->nv * 4);
                else { uint32_t q; for (q = 0; q < g->nv; q++) cols[g->first + q] = gv_ramp(cols[g->first + q]); }
            }
            for (i = 0; i < rc->ndvert; i++) rc->vcol[rc->dvert[i].vcol] = cols[rc->dvert[i].col];
            if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)rc->cvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                memcpy(map.pData, rc->vcol, (size_t)rc->vcount * 4);
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)rc->cvb, 0);
            }
        }
    }
    if (ulog < 40) {
        rlog("light anims changed: relit %lu lightmaps, %lu vertex-lit polygons", (unsigned long)rc->ndlm, (unsigned long)rc->ndgv);
        ulog++;
    }
    {   /* every 2 s for a while: anim intensities and mean relit vertex brightness */
        static DWORD last;
        static int plog;
        DWORD now = GetTickCount();
        if (plog < 12 && now - last > 2000 && rc->ndvert && rc->vcol) {
            uint32_t sum = 0;
            last = now; plog++;
            for (i = 0; i < rc->ndvert; i++) {
                uint32_t c = rc->vcol[rc->dvert[i].vcol];
                sum += (c & 0xFF) + ((c >> 8) & 0xFF) + ((c >> 16) & 0xFF);
            }
            rlog("light anims: intensity x100 %d %d, mean relit vertex light %lu",
                 na > 1 ? (int)(*(const float *)(anims + 0x60 + 0x40) * 100) : -1,
                 na > 2 ? (int)(*(const float *)(anims + 0xC0 + 0x40) * 100) : -1,
                 (unsigned long)(sum / (rc->ndvert * 3)));
        }
    }
}


/* ---- avp2m_pvs: the level's visibility, as stock (AVP2-Reconstructed d3dren tagnodes.cpp d3d_TagVisibleLeaves).
   The engine's world tree (MainWorld +0x6C, a C++ object; its vtable slot 0x14 is DoVisQuery) is asked from
   the camera: its vis container runs the BSP's leaf visibility lists from the camera's leaf and calls back
   for each leaf it reaches (Leaf: +0x20 WorldPoly **m_Polies, +0x24 m_nPolies). Primal Hunt's engine has the
   same world tree, request (0x48 bytes) and leaf layouts (avp2src src/modern/render/ltworld.h, whose renderer
   makes the same call in both games); only its code is larger, so the range check is per build. ---- */
typedef struct VisReq {
    uint32_t obj_array;               /* 0x00 NOA_Objects */
    float view[3];                    /* 0x04 */
    float radius;                     /* 0x10 */
    void (__cdecl *add_object)(void *obj, void *user);   /* 0x14 */
    void *get_objects;                /* 0x18 NULL: the engine's default */
    void *user;                       /* 0x1C */
    void (__cdecl *leaf)(const uint8_t *leaf, void *user);   /* 0x20 */
    int (__cdecl *portal)(const void *portal);               /* 0x24 */
    void *node_filter;                /* 0x28 NULL: accept every node */
    float box_min[3], box_max[3];     /* 0x2C, 0x38 filled by the engine */
    void *tree;                       /* 0x44 */
    uint8_t spare[0x40];              /* room, in case */
} VisReq;
typedef void (__attribute__((thiscall)) *DoVisQueryFn)(void *tree, VisReq *req);

static RenderContext *g_pvs_rc;
static uint32_t g_pvs_frame = 1, g_pvs_leaves, g_pvs_hits;
static void __cdecl pvs_add_object(void *obj, void *user) { (void)obj; (void)user; }
static int __cdecl pvs_portal(const void *portal) { (void)portal; return 1; }   /* stock: in the view frustum; open = conservative */
static void __cdecl pvs_leaf(const uint8_t *leaf, void *user)
{
    RenderContext *rc = g_pvs_rc;
    const uint8_t *const *polys;
    uint32_t n, i;
    (void)user;
    g_pvs_leaves++;
    if (!rc || !readable(leaf, 0x30)) return;
    polys = (const uint8_t *const *)RDPTR(leaf, 0x20);
    n = RD32(leaf, 0x24);
    if (!n || n > 100000 || !readable(polys, n * 4)) return;
    for (i = 0; i < n; i++) {
        uint32_t lo = 0, hi = rc->npvs;
        const uint8_t *p = polys[i];
        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if ((uintptr_t)rc->pvs_polys[mid] < (uintptr_t)p) lo = mid + 1; else hi = mid; }
        if (lo < rc->npvs && rc->pvs_polys[lo] == p) { rc->pvs_stamp[lo] = g_pvs_frame; g_pvs_hits++; }
    }
}

/* Runs the vis query and writes the visible triangles' indices, batch by batch. 1 when the main pass should
   draw indexed (culled), 0 to draw everything. */
static int pvs_prepare(RenderContext *rc, const float *campos)
{
    const uint8_t *world = (const uint8_t *)rc->world, *tree, *vt;
    DoVisQueryFn fn;
    VisReq req;
    D3D11_MAPPED_SUBRESOURCE ms;
    uint32_t bi, cur = 0, t;
    static int logged;
    int ex = avp2m_engine_build();
    if (!rc->ib || !rc->ibcpu || !rc->tri_pvs || !rc->npvs || ex < 0 || ex > 1) return 0;
    tree = world + 0x6C;
    if (!readable(tree, 8) || !readable((vt = RDPTR(tree, 0)), 0x18)) return 0;
    fn = (DoVisQueryFn)(uintptr_t)RD32(vt, 0x14);
    if ((uintptr_t)fn < 0x00401000u || (uintptr_t)fn >= (ex ? 0x004D30CEu : 0x004C54B5u)) return 0;   /* lithtech.exe .text only */
    memset(&req, 0, sizeof req);
    req.view[0] = campos[0]; req.view[1] = campos[1]; req.view[2] = campos[2];
    req.radius = 10000.0f;
    req.add_object = pvs_add_object;
    req.leaf = pvs_leaf;
    req.portal = pvs_portal;
    g_pvs_rc = rc;
    g_pvs_frame++;
    if (!g_pvs_frame) g_pvs_frame = 1;
    g_pvs_leaves = g_pvs_hits = 0;
    fn((void *)tree, &req);
    g_pvs_rc = NULL;
    if (!g_pvs_leaves || !g_pvs_hits) {
        if (logged < 3) { logged++; rlog("pvs: the vis query reached %lu leaves, %lu of our polygons: drawing everything", (unsigned long)g_pvs_leaves, (unsigned long)g_pvs_hits); }
        return 0;
    }
    for (bi = 0; bi < rc->nbatches; bi++) {
        DrawBatch *db = &rc->batches[bi];
        UINT t0 = db->first / 3, t1 = (db->first + db->count) / 3;
        db->ib_first = cur;
        for (t = t0; t < t1 && t < rc->ntris; t++) {
            int32_t k = rc->tri_pvs[t];
            if (k >= 0 && rc->pvs_stamp[k] != g_pvs_frame) continue;
            rc->ibcpu[cur++] = t * 3; rc->ibcpu[cur++] = t * 3 + 1; rc->ibcpu[cur++] = t * 3 + 2;
        }
        db->ib_count = cur - db->ib_first;
    }
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)rc->ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
    memcpy(ms.pData, rc->ibcpu, cur * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)rc->ib, 0);
    if (logged < 6 || g_burst_dump) {
        logged++;
        rlog("pvs: %lu leaves, %lu polygon hits, %lu of %lu triangles drawn", (unsigned long)g_pvs_leaves,
             (unsigned long)g_pvs_hits, (unsigned long)(cur / 3), (unsigned long)rc->ntris);
    }
    return 1;
}

static void render_world(const uint8_t *sd)
{
    RenderContext *rc;
    const float *pos, *rot;
    float xfov, yfov, farz, nearz = 1.0f;
    float r[3], u[3], f[3];
    const int32_t *rect;
    D3D11_VIEWPORT vp;
    float bf[4] = { 0, 0, 0, 0 };
    static int logged;
    int hdr_on = g_hdr && g_hdr_rtv && g_hdr_srv && g_ps_tonemap && g_vs_fs && g_cb_tm;
    g_scene_hdr = hdr_on;

    if (!readable(sd, 0x100)) return;
    if (RD32(sd, SD_DRAWMODE) == 1) {
        rc = (RenderContext *)RDPTR(sd, SD_CONTEXT);
        if (!rc || rc != g_cur_ctx) return;
        if (!rc->built) build_world(rc);
        if (!rc->vb) return;
        g_level_frame = 1;
    } else if (RD32(sd, SD_DRAWMODE) == 2) {
        rc = NULL;                     /* object list only (menus) */
    } else {
        return;
    }

    pos = (const float *)(sd + SD_POS);
    rot = (const float *)(sd + SD_ROT);
    rect = (const int32_t *)(sd + SD_RECT);
    xfov = *(const float *)(sd + SD_XFOV);
    yfov = *(const float *)(sd + SD_YFOV);
    farz = *(const float *)(sd + SD_FARZ);
    if (!(farz > 10.0f && farz < 1e7f)) farz = 10000.0f;
    if (!(xfov > 0.05f && xfov < 3.1f)) xfov = 1.5708f;
    g_cur_xfov = xfov;
    if (!(yfov > 0.05f && yfov < 3.1f)) yfov = 1.1781f;
    g_cur_yfov = yfov;
    g_hor_factor = 1.0f;
    g_vm_scale = 1.0f;
    g_fov_k = 1.0f;
    if (rc && g_dev_on) {   /* dev panel diagnostics: does the view still turn while the mouse is held? */
        static float lr[4]; static DWORD lt; static int nturn;
        DWORD now = GetTickCount();
        if (fabsf(rot[0] - lr[0]) + fabsf(rot[1] - lr[1]) + fabsf(rot[2] - lr[2]) + fabsf(rot[3] - lr[3]) > 0.002f) {
            nturn++;
            if (now - lt > 500) { rlog("dev panel: the view turned (%d changes) rot x1000 %d,%d,%d,%d", nturn, (int)(rot[0] * 1000), (int)(rot[1] * 1000),
                                       (int)(rot[2] * 1000), (int)(rot[3] * 1000)); lt = now; }
            memcpy(lr, rot, sizeof lr);
        }
    }
    if (rc) {   /* view tuning: the level's FOV scaled (the dev panel, avp2m_fov) */
        view_init();
        g_cur_yfov_game = yfov;
        if (g_view.fov != 100) {
            float k = (float)g_view.fov / 100.0f;
            float ny = 2.0f * atanf(tanf(yfov * 0.5f) * k), nx = 2.0f * atanf(tanf(xfov * 0.5f) * k);
            if (ny > 0.05f && ny < 3.0f && nx > 0.05f && nx < 3.1f) { yfov = ny; xfov = nx; g_fov_k = k; g_cur_xfov = xfov; g_cur_yfov = yfov; }
        }
    }
    if (logged < 3) {
        rlog("scene: pos %d,%d,%d rot %d,%d,%d,%d (x1000) fov %d,%d (mrad) far %d rect %ld,%ld,%ld,%ld",
             (int)pos[0], (int)pos[1], (int)pos[2], (int)(rot[0] * 1000), (int)(rot[1] * 1000),
             (int)(rot[2] * 1000), (int)(rot[3] * 1000), (int)(xfov * 1000), (int)(yfov * 1000), (int)farz,
             (long)rect[0], (long)rect[1], (long)rect[2], (long)rect[3]);
        logged++;
    }

    flush_batch();
    {   /* live-tunable from the console */
        static DWORD last;
        DWORD now = GetTickCount();
        if (now - last > 500) {
            float sc = (float)cvar_int("avp2m_lmscale", 100) / 100.0f;
            g_normals = cvar_int("avp2m_normals", 100);
            g_gloss = cvar_int("avp2m_gloss", 100);
            g_smooth = cvar_int("avp2m_smooth", 100);
            g_vm_cull = cvar_int("avp2m_vmcull", 1);
            g_smooth_human = cvar_int("avp2m_smoothhuman", 30); if (g_smooth_human < 0) g_smooth_human = 0; if (g_smooth_human > 200) g_smooth_human = 200;
            g_smooth_pred = cvar_int("avp2m_smoothpred", 30); if (g_smooth_pred < 0) g_smooth_pred = 0; if (g_smooth_pred > 200) g_smooth_pred = 200;
            g_displace = cvar_int("avp2m_displace", 100);
            if (g_displace < 0) g_displace = 0;
            if (g_displace > 400) g_displace = 400;
            if (g_smooth < 0) g_smooth = 0;
            if (g_smooth > 200) g_smooth = 200;
            if (g_gloss < 0) g_gloss = 0;
            if (g_normals < 0) g_normals = 0;
            if (g_normals > 400) g_normals = 400;
            g_lmscale = (sc > 0.05f && sc < 8.0f) ? sc : 1.0f;
            {
                const char *sat = cvar_string("Saturate");
                int on = sat && atof(sat) != 0, forced = cvar_int("avp2m_saturate", -1);
                if (forced >= 0) on = forced > 0;
                if ((on ? 2.0f : 1.0f) != g_lm_sat) rlog("lightmaps: Saturate %s -> x%d", on ? "on" : "off", on ? 2 : 1);
                g_lm_sat = on ? 2.0f : 1.0f;
            }
            g_lmdebug = cvar_int("avp2m_lmdebug", 0);
            g_hdr = cvar_int("avp2m_hdr", 0);
            g_particle_scale = (float)cvar_int("avp2m_psize", 100) / 100.0f;
            g_dl_scale = (float)cvar_int("avp2m_dlscale", 100) / 100.0f;
            g_world_sun = cvar_int("avp2m_worldsun", 1);
            g_skin_normalize = cvar_int("avp2m_skinnorm", 1);
            g_wm_vis = cvar_int("avp2m_wmvis", 1);
            g_squarepx = cvar_int("avp2m_squarepx", 1);
            g_diag = cvar_int("avp2m_diag", 0);
            g_mdl_nodepth = cvar_int("avp2m_mdlnodepth", 0);
            g_wm_strict = cvar_int("avp2m_wmstrict", 1);
            g_light_anims = cvar_int("avp2m_lightanims", 1);
            {
                const char *so = cvar_string("avp2m_solo");
                g_solo[0] = 0;
                if (so && so[0] && strcmp(so, "0") != 0) strncpy(g_solo, so, sizeof g_solo - 1);
            }
            if (!(g_particle_scale > 0.01f && g_particle_scale < 100.0f)) g_particle_scale = 1.0f;
            g_model_sat = (float)cvar_int("avp2m_modelsat", 200) / 100.0f;
            /* off unless asked for (tried on Dec 4; the matte humans were liked without them) */
            g_softlight = cvar_int("avp2m_softlight", 0);
            g_human_grade = cvar_int("avp2m_humangrade", 0);
            if (!(g_model_sat > 0.05f && g_model_sat < 8.0f)) g_model_sat = 2.0f;
            g_exposure = (float)cvar_int("avp2m_exposure", 100) / 100.0f;
            if (!(g_exposure > 0.05f && g_exposure < 16.0f)) g_exposure = 1.0f;
            g_bloom = cvar_int("avp2m_bloom", g_hdr_out ? 100 : 0);
            if (g_bloom < 0) g_bloom = 0; if (g_bloom > 1000) g_bloom = 1000;
            g_bloom_thr = cvar_int("avp2m_bloomthr", 90);
            g_glow_muzzle = cvar_int("avp2m_glowmuzzle", 180); if (g_glow_muzzle < 0) g_glow_muzzle = 0; if (g_glow_muzzle > 2000) g_glow_muzzle = 2000;
            g_spr_sat = cvar_int("avp2m_sprsat", 140); if (g_spr_sat < 0) g_spr_sat = 0; if (g_spr_sat > 400) g_spr_sat = 400;
            g_glow_lights = cvar_int("avp2m_glowlights", 140); if (g_glow_lights < 0) g_glow_lights = 0; if (g_glow_lights > 2000) g_glow_lights = 2000;
            if (g_bloom_thr < 10) g_bloom_thr = 10; if (g_bloom_thr > 1000) g_bloom_thr = 1000;
            last = now;
        }
    }
    write_camera(pos, rot, xfov, yfov, nearz, farz, hdr_on, r, u, f);

    vp.TopLeftX = (float)rect[0];
    vp.TopLeftY = (float)rect[1];
    vp.Width = (float)(rect[2] - rect[0]);
    vp.Height = (float)(rect[3] - rect[1]);
    vp.MinDepth = 0;
    vp.MaxDepth = 1;
    if (vp.Width <= 0 || vp.Height <= 0) { vp.TopLeftX = vp.TopLeftY = 0; vp.Width = (float)g_w; vp.Height = (float)g_h; }
    {   /* Square pixels. At wide resolutions the game (with the master server patch) hands menu scenes a
           vertical FOV that does not match the screen shape (3440x1440: 90 x 41.8 degrees, about 9% too
           tall), which stretched the menu characters vertically. Derive the vertical scale from the
           horizontal one and the viewport shape. avp2m_squarepx: 0 off, 1 menus square pixels + levels Hor+ (default),
           2 all scenes square pixels from the horizontal FOV. */
        int sq = g_squarepx;
        if (rc) {   /* diagnostics: scene global light values (stock 0x100103c2 copies +0x38..+0x70) */
            static float last[15]; static int nll;
            const float *gl = (const float *)(sd + 0x38);
            int ch = 0, q;
            for (q = 0; q < 15; q++) if (fabsf(gl[q] - last[q]) > 0.001f) ch = 1;
            if (ch && nll < 60 && readable(sd, 0x74)) {
                nll++; memcpy(last, gl, sizeof last);
                rlog("scene light: +38 %d,%d,%d +44 %d,%d,%d scale(+50) x1000 %d,%d,%d add(+5C) x1000 %d,%d,%d model add(+68) %d,%d,%d",
                     (int)RD32(sd, 0x38), (int)RD32(sd, 0x3C), (int)RD32(sd, 0x40), (int)RD32(sd, 0x44), (int)RD32(sd, 0x48), (int)RD32(sd, 0x4C),
                     (int)(gl[6] * 1000), (int)(gl[7] * 1000), (int)(gl[8] * 1000), (int)(gl[9] * 1000), (int)(gl[10] * 1000), (int)(gl[11] * 1000),
                     (int)gl[12], (int)gl[13], (int)gl[14]);
            }
        }
        if (rc) {   /* diagnostics: level scene FOV, each time it changes */
            static float lx, ly; static int nl;
            if ((fabsf(lx - xfov) > 0.001f || fabsf(ly - yfov) > 0.001f) && nl < 40) {
                nl++; lx = xfov; ly = yfov;
                rlog("level fov: x %d y %d mrad, viewport %dx%d at %d,%d, square pixels would be y %d", (int)(xfov * 1000), (int)(yfov * 1000),
                     (int)vp.Width, (int)vp.Height, (int)vp.TopLeftX, (int)vp.TopLeftY,
                     (int)(atan(tan(xfov * 0.5) * (double)vp.Height / (double)vp.Width) * 2000.0));
            }
        }
        float want = (float)atan(tan(xfov * 0.5) * (double)vp.Height / (double)vp.Width) * 2.0f;
        static int sqlog;
        if (sq == 1 && rc) {
            /* Level scenes: the game passes a 4:3-shaped FOV (a_open's intro camera: 75 x 60 degrees) for the
               whole 3440x1440 viewport, which stretched every level about 1.8x sideways (the flat landing pad,
               low mountains). Hor+: keep the game's vertical FOV and widen the horizontal one to the screen. */
            float wantx = (float)atan(tan(yfov * 0.5) * (double)vp.Width / (double)vp.Height) * 2.0f;
            static int hlog;
            if (fabsf(wantx - xfov) > 0.002f && wantx > 0.01f && wantx < 3.1f) {
                if (hlog++ < 8) rlog("scene level: xfov %d mrad -> %d mrad for a %dx%d viewport (Hor+, yfov %d kept)",
                                     (int)(xfov * 1000), (int)(wantx * 1000), (int)vp.Width, (int)vp.Height, (int)(yfov * 1000));
                xfov = wantx;
                write_camera(pos, rot, xfov, yfov, nearz, farz, hdr_on, r, u, f);
            }
        } else if (sq >= 2 || (sq == 1 && !rc)) {
            if (fabsf(want - yfov) > 0.002f) {
                if (sqlog++ < 6) rlog("scene %s: yfov %d mrad -> %d mrad for a %dx%d viewport (square pixels)",
                                      rc ? "level" : "menu", (int)(yfov * 1000), (int)(want * 1000), (int)vp.Width, (int)vp.Height);
                yfov = want;
                write_camera(pos, rot, xfov, yfov, nearz, farz, hdr_on, r, u, f);
            }
        } else if (rc && fabsf(want - yfov) > 0.01f && sqlog < 6) {
            sqlog++;
            rlog("scene level: xfov %d yfov %d mrad, square pixels would be yfov %d (%dx%d)", (int)(xfov * 1000),
                 (int)(yfov * 1000), (int)(want * 1000), (int)vp.Width, (int)vp.Height);
        }
    }
    if (g_tw != g_w) {
        if (vp.TopLeftX <= 0 && vp.TopLeftY <= 0 && vp.Width >= (float)g_w && vp.Height >= (float)g_h) {
            /* full-screen scene: fill the whole wide target, Hor+ (same vertical FOV, wider horizontal) */
            xfov = 2.0f * (float)atan(tan(xfov * 0.5) * (double)g_tw / (double)g_w);
            g_hor_factor = (float)g_tw / (float)g_w;
            g_vm_scale = 1.0f + (g_hor_factor - 1.0f) * (float)g_vm_pct / 100.0f;
            if (g_vm_scale < 0.3f) g_vm_scale = 0.3f;
            vp.TopLeftX = 0;
            vp.Width = (float)g_tw;
            write_camera(pos, rot, xfov, yfov, nearz, farz, hdr_on, r, u, f);
            g_hud_frame = g_hud_edges && rc;   /* only over a level (draw mode 1); menus draw object-only scenes */
        } else {
            vp.TopLeftX += (float)g_xoff;   /* sub-rect scenes stay inside the 4:3 area */
        }
    }
    if (rc) {   /* view models keep their size when the level's FOV changes; the view-model FOV is separate */
        g_vm_scale *= g_fov_k;
        if (vp.Height > 0) g_level_aspect = vp.Width / vp.Height;
    }

    if (hdr_on) {
        float black[4] = { 0, 0, 0, 1 };
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_hdr_rtv, g_dsv);
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_hdr_rtv, black);
    } else {
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rt_rtv, g_dsv);
    }
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_on, 0);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
    {
        D3D11_VIEWPORT vr = vp;
        pg_map(&vr);
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vr);
    }
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout3d);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (rc) {
        ID3D11Buffer *vbs[2] = { rc->vb, rc->cvb };
        UINT strides[2] = { sizeof(WVertex), 4 }, offs[2] = { 0, 0 };
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 2, vbs, strides, offs);
    }
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs3d, NULL, 0);
    {
        ID3D11Buffer *cbs[2] = { g_cb3d, g_cbw };
        ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 2, cbs);
    }
    set_world_rows(NULL);
    read_fog();
    if (rc) update_world_models(rc);
    if (rc) update_light_anims(rc);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
    {
        ID3D11Buffer *pcbs[3] = { g_cb3d, g_cbw, g_cbdl };
        ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 3, pcbs);
        set_model_light(NULL, NULL);
    }
    g_ml_cam[0] = pos[0]; g_ml_cam[1] = pos[1]; g_ml_cam[2] = pos[2];
    write_dlights(pos, 0);
    {
        ID3D11SamplerState *ss[2] = { g_samp_wrap, g_samp_linear };
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 2, ss);
    }
    if (rc) {
        UINT bi;
        const float *cur_xf = NULL;
        int cur_nc = 0, cur_add = 0;
        float skypos[3], sr[3], su[3], sf[3];
        int pass, nsky = mark_sky_bsps(rc, sd, pos, skypos);
        static int sky_logged;
        if (sky_logged < 2 || g_burst_dump) {
            rlog("sky: %d sky BSPs, sky camera %d,%d,%d", nsky, (int)skypos[0], (int)skypos[1], (int)skypos[2]);
            if (sky_logged == 0 || g_burst_dump) {   /* diagnostics: what the sky pass has to draw */
                const uint8_t *list = RDPTR(sd, SD_SKY_OBJS);
                uint32_t n = RD32(sd, SD_SKY_COUNT), i, ty[16];
                const float *bmin = (const float *)(sd + SD_SKY_MIN);
                memset(ty, 0, sizeof ty);
                if (n <= 4096 && readable(list, n * 4))
                    for (i = 0; i < n; i++) {
                        const uint8_t *o = RDPTR(list, i * 4);
                        if (readable(o, 0x200)) {
                            ty[o[OBJ_TYPE] & 15]++;
                            if (o[OBJ_TYPE] == 2 && g_burst_dump && i < 40)
                            {
                                uint32_t bq; int sb = -1;
                                for (bq = 0; bq < rc->nbsps; bq++) if (rc->bsps[bq] == RDPTR(o, WM_BSP)) { sb = (int)bq; break; }
                                rlog("  sky object %lu: bsp %d first-surface translucent %d additive %d", (unsigned long)i, sb,
                                     sb >= 0 ? (rc->wmadd[sb] >> 1) & 1 : -1, sb >= 0 ? rc->wmadd[sb] & 1 : -1);
                                rlog("  sky world model %p flags %08lx flags2 %08lx rgba %d,%d,%d,%d pos %d,%d,%d", (const void *)o,
                                     (unsigned long)RD32(o, OBJ_FLAGS), (unsigned long)RD32(o, OBJ_FLAGS2), o[0x94], o[0x95], o[0x96], o[0x97],
                                     (int)((const float *)(o + OBJ_POS))[0], (int)((const float *)(o + OBJ_POS))[1], (int)((const float *)(o + OBJ_POS))[2]);
                            }
                            if (o[OBJ_TYPE] != 2 && i < 40)
                                rlog("  sky obj %p type %d flags %08lx pos %d,%d,%d", (const void *)o, o[OBJ_TYPE],
                                     (unsigned long)RD32(o, OBJ_FLAGS), (int)((const float *)(o + OBJ_POS))[0],
                                     (int)((const float *)(o + OBJ_POS))[1], (int)((const float *)(o + OBJ_POS))[2]);
                        }
                    }
                rlog("  sky objects %lu: models %lu, world models %lu, sprites %lu, other %lu; sky box %d,%d,%d .. %d,%d,%d",
                     (unsigned long)n, (unsigned long)ty[1], (unsigned long)ty[2], (unsigned long)ty[3],
                     (unsigned long)(n - ty[1] - ty[2] - ty[3]), (int)bmin[0], (int)bmin[1], (int)bmin[2],
                     (int)bmin[3], (int)bmin[4], (int)bmin[5]);
                for (i = 0; i < rc->nbatches; i++) {
                    int bb = rc->batches[i].bsp;
                    if (bb < 0 || (uint32_t)bb >= rc->nbsps || !rc->sky[bb]) continue;
                    rlog("  sky batch %lu: bsp %d tex %p %lux%lu tris %lu lmpage %d", (unsigned long)i, bb,
                         (void *)rc->batches[i].tex, rc->batches[i].tex ? (unsigned long)rc->batches[i].tex->w : 0ul,
                         rc->batches[i].tex ? (unsigned long)rc->batches[i].tex->h : 0ul,
                         (unsigned long)(rc->batches[i].count / 3), rc->batches[i].lmpage);
                }
                rlog("  last clear colour %08lx", (unsigned long)g_last_clear);
            }
            sky_logged++;
        }
      for (pass = (nsky && cvar_int("avp2m_skypass", 1)) ? 0 : 1; pass < 2; pass++) {
        if (pass == 0) {
            write_camera(skypos, rot, xfov, yfov, 1.0f, 200000.0f, hdr_on, sr, su, sf);
        } else if (nsky) {
            ID3D11DeviceContext_ClearDepthStencilView(g_ctx, g_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
            write_camera(pos, rot, xfov, yfov, nearz, farz, hdr_on, r, u, f);
        }
        if (pass == 1) write_dlights(pos, 1);
       int tpass;
       int skyroom = 0, skyroom_skipped = 0, pvs_on = 0;
       float sbmin[3], sbmax[3];
       if (pass == 1 && nsky && cvar_int("avp2m_skyroom", 1)) {
           const float *bm = (const float *)(sd + SD_SKY_MIN);
           int k2;
           for (k2 = 0; k2 < 3; k2++) { sbmin[k2] = bm[k2] - 256.0f; sbmax[k2] = bm[3 + k2] + 256.0f; }
           skyroom = sbmax[0] > sbmin[0] + 512.0f;
       }
       if (pass == 0 && cvar_int("avp2m_skystock", 1)) {
        /* stock d3d_DrawSkyObjects: no depth test or write; the sky objects are painted in their list order
           (layered domes and cloud shells share one place, so a depth test splits them where they cross);
           each is tinted by its colour and alpha, translucent (alpha or additive) when its first surface
           says so, solid otherwise */
        const uint8_t *list = RDPTR(sd, SD_SKY_OBJS);
        uint32_t nso = RD32(sd, SD_SKY_COUNT), so;
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_off, 0);
        if (g_ps_wt) ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_wt, NULL, 0);
        {   /* only the faces whose front side looks at the sky camera (stock: DistTo(sky position) > 0); a
               starfield shell seen from inside shows nothing. 1: clockwise is front, 2: the other way, 0: both */
            int sc = cvar_int("avp2m_skycull", 1);
            if (sc == 1 || sc == 2) ID3D11DeviceContext_RSSetState(g_ctx, g_rast_cull[sc - 1]);
        }
        if (nso > 254) nso = 254;
        if (!readable(list, nso * 4)) nso = 0;
        g_sky_drawn = (g_sky_step >= 0 && (uint32_t)g_sky_step < nso) ? g_sky_step : -1;
        int skyfog = -1, skyfog_on = cvar_int("avp2m_skyfog", g_parity);
        for (so = 0; so < nso; so++) {
            const uint8_t *o = RDPTR(list, so * 4);
            if (g_sky_drawn >= 0 && (int)so != g_sky_drawn) continue;
            float tint[4], fl[4] = { 0, 0, 0, 0 };
            int mode = -1;   /* 0 solid, 1 alpha, 2 additive */
            if (!readable(o, 0x200) || o[OBJ_TYPE] != 2 || !(RD32(o, OBJ_FLAGS) & 1)) continue;
            tint[0] = o[0x94] / 255.0f; tint[1] = o[0x95] / 255.0f; tint[2] = o[0x96] / 255.0f; tint[3] = o[0x97] / 255.0f;
            {   /* stock: the level's fog colour over SkyFogNearZ..SkyFogFarZ from the sky camera, unless FLAG_FOGDISABLE */
                int want = skyfog_on && !(RD32(o, OBJ_FLAGS) & 0x80);
                if (want != skyfog) {
                    skyfog = want;
                    g_fog_sky = 1;
                    write_dlights_f(skypos, 0, want);
                    g_fog_sky = 0;
                }
            }
            for (bi = 0; bi < rc->nbatches; bi++) {
                ID3D11ShaderResourceView *srv[3];
                int bb = rc->batches[bi].bsp, lp = rc->batches[bi].lmpage, want;
                const RTexture *bt;
                if (bb < 0 || (uint32_t)bb >= rc->nbsps || rc->sky[bb] != so + 1 || rc->batches[bi].portal) continue;
                if (rc->batches[bi].tool && g_wm_vis) continue;
                want = (rc->wmadd[bb] & 2) ? ((rc->wmadd[bb] & 1) ? 2 : 1) : 0;
                if (want != mode) {
                    mode = want;
                    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[mode == 2 ? OPT2D_ADD : mode == 1 ? OPT2D_ALPHA : OPT2D_SOLID], bf, 0xFFFFFFFFu);
                }
                if (rc->batches[bi].shared && RD32(rc->batches[bi].shared, 0x0C) != (uint32_t)(uintptr_t)rc->batches[bi].tex)
                    rc->batches[bi].tex = get_texture(rc->batches[bi].shared);
                bt = rc->batches[bi].tex;
                fl[0] = (mode > 0 && bt && bt->has_alpha) ? 1.0f : 0.0f;   /* solid: no alpha cut */
                fl[1] = mode == 2 ? 1.0f : 0.0f;
                set_world_rows_t(rc->bsp_xf[bb], tint, fl);
                cur_xf = rc->bsp_xf[bb];
                srv[0] = bt ? bt->srv : g_white_srv;
                srv[1] = (lp >= 0 && lp < rc->nlmpages && rc->lmpages[lp].srv) ? rc->lmpages[lp].srv : g_white_srv;
                srv[2] = bt && bt->nsrv ? bt->nsrv : g_flatn_srv;
                ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 3, srv);
                ID3D11DeviceContext_Draw(g_ctx, rc->batches[bi].count, rc->batches[bi].first);
            }
        }
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
        ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
        cur_nc = 0;
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_on, 0);
        cur_xf = NULL;
        set_world_rows(NULL);
        continue;
       }
       if (pass == 1 && g_blend_nocolor) {
        /* sky portals first, depth only: the sky drawn before stays visible through them and whatever lies
           behind them (outside the level, such as the intro's starfield box) fails the depth test */
        int nport = 0;
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend_nocolor, bf, 0xFFFFFFFFu);
        if (g_ds_st) ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_st, 1);   /* stencil 1 where a portal is in front */
        if (g_ps_nc) ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_nc, NULL, 0);   /* no alpha cut */
        for (bi = 0; bi < rc->nbatches; bi++) {
            int bb = rc->batches[bi].bsp;
            const float *xf2;
            if (!rc->batches[bi].portal || (bb >= 0 && (uint32_t)bb < rc->nbsps && rc->sky[bb])) continue;
            xf2 = (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->bsp_xf[bb] : NULL;
            if (xf2 != cur_xf) { set_world_rows(xf2); cur_xf = xf2; }
            ID3D11DeviceContext_Draw(g_ctx, rc->batches[bi].count, rc->batches[bi].first);
            nport++;
        }
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
        cur_nc = 0;
        /* the level clears the stencil where it is drawn in front of a portal */
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_st ? g_ds_st : g_ds_on, 0);
        {
            static int plog;
            if (plog < 2 && nport) { plog++; rlog("sky portals: %d batches drawn depth-only before the level", nport); }
        }
       }
       pvs_on = 0;
       if (pass == 1 && cvar_int("avp2m_pvs", 0) && pvs_prepare(rc, pos)) {
           pvs_on = 1;
           ID3D11DeviceContext_IASetIndexBuffer(g_ctx, rc->ib, DXGI_FORMAT_R32_UINT, 0);
       }
       for (tpass = 0; tpass < 2; tpass++) {
        cur_add = 0;
        if (tpass == 1) {   /* translucent world surfaces: blended, depth-tested, no depth write */
            if (cur_nc) { ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0); cur_nc = 0; }
            if (!g_ps_wt) break;
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_wt, NULL, 0);
            ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_ALPHA], bf, 0xFFFFFFFFu);
            ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_test, 0);
        }
        for (bi = 0; bi < rc->nbatches; bi++) {
            ID3D11ShaderResourceView *srv[3];
            int lp = rc->batches[bi].lmpage;
            if (rc->batches[bi].trans != tpass || rc->batches[bi].portal) continue;
            int bb = rc->batches[bi].bsp;
            const float *xf = (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->bsp_xf[bb] : NULL;
            int is_sky = (bb >= 0 && (uint32_t)bb < rc->nbsps) && rc->sky[bb];
            if (is_sky != (pass == 0)) continue;
            /* VisBSP is drawn (AVP2 m6s1 keeps its start room there). A world model the engine didn't report
               as visible this frame is hidden: doors' other states, water/AI volumes and trigger brushes such as
               PH exh3s2's 'music1trigger', whose OCCLUDER-textured faces covered the sky. avp2m_wmstrict 0 draws
               lit unreported world models that no invisible object owns (diagnostics). */
            if (bb >= 0 && (uint32_t)bb < rc->nbsps && !is_sky && g_wm_vis &&
                (rc->wm[bb] == 2 || (rc->wm[bb] == 1 && !rc->wmvis[bb] && (g_wm_strict || rc->wmown[bb] || !rc->wmlit[bb])))) continue;
            if (rc->batches[bi].tool && g_wm_vis) continue;   /* tool brushes (OCCLUDER), sky included */
            if (pass == 1 && skyroom && !xf) {
                /* the sky box is a room of the level (its own walls, a starfield) far from the playing area; stock
                   only reaches it through the sky pass, and its visibility (PVS) keeps the main view out of it */
                const DrawBatch *db = &rc->batches[bi];
                if (db->bmin[0] >= sbmin[0] && db->bmin[1] >= sbmin[1] && db->bmin[2] >= sbmin[2] &&
                    db->bmax[0] <= sbmax[0] && db->bmax[1] <= sbmax[1] && db->bmax[2] <= sbmax[2]) { skyroom_skipped++; continue; }
            }
            if (g_solo[0] && !is_sky && bb >= 0 && (uint32_t)bb < rc->nbsps) {   /* diagnostics: avp2m_solo <bsp name> */
                const uint8_t *sb = rc->bsps ? rc->bsps[bb] : NULL;
                if (!sb || !readable(sb, 0x40) || strncmp((const char *)sb + 4, g_solo, strlen(g_solo)) != 0) continue;
            }
            if (tpass == 1 && g_wt_obj) {
                /* stock (avp2src mr_DrawTranslucentWorldModel): tinted and faded by the object's colour and alpha,
                   additive when the first surface says so; a texture without an alpha channel (565 in stock) is
                   blended by the object's alpha alone */
                float tint[4] = { 1, 1, 1, 1 }, fl[4] = { 1, 0, 0, 0 };
                int add = 0;
                const RTexture *bt = rc->batches[bi].tex;
                if (bb >= 0 && (uint32_t)bb < rc->nbsps && rc->wm[bb] == 1) {
                    uint32_t c = rc->wmcol[bb];
                    tint[0] = ((c >> 16) & 255) / 255.0f; tint[1] = ((c >> 8) & 255) / 255.0f;
                    tint[2] = (c & 255) / 255.0f; tint[3] = (c >> 24) / 255.0f;
                    add = rc->wmadd[bb] & 1;
                }
                /* level surfaces keep their file alpha (the base-AVP2 sweep's grime overlays need it) */
                fl[0] = (bb >= 0 && (uint32_t)bb < rc->nbsps && rc->wm[bb] == 1 && bt && !bt->has_alpha) ? 0.0f : 1.0f;
                fl[1] = (float)add;
                set_world_rows_t(xf, tint, fl);
                cur_xf = (const float *)(uintptr_t)1;   /* force a reload for the next batch */
                if (add != cur_add) {
                    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[add ? OPT2D_ADD : OPT2D_ALPHA], bf, 0xFFFFFFFFu);
                    cur_add = add;
                }
            } else if (xf != cur_xf) { set_world_rows(xf); cur_xf = xf; }
            /* The engine can release and re-create a texture during a level (BindTexture with changed,
               UnbindTexture). The batch's RTexture pointer is then stale and its memory may already hold
               another texture (a use-after-free waiting to happen), so check it against the
               SharedTexture's renderer-data slot each frame and look the texture up again when it moved. */
            if (rc->batches[bi].shared && RD32(rc->batches[bi].shared, 0x0C) != (uint32_t)(uintptr_t)rc->batches[bi].tex)
                rc->batches[bi].tex = get_texture(rc->batches[bi].shared);
            srv[0] = rc->batches[bi].tex ? rc->batches[bi].tex->srv : g_white_srv;
            srv[1] = (lp >= 0 && lp < rc->nlmpages && rc->lmpages[lp].srv) ? rc->lmpages[lp].srv : g_white_srv;
            srv[2] = rc->batches[bi].tex && rc->batches[bi].tex->nsrv ? rc->batches[bi].tex->nsrv : g_flatn_srv;
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 3, srv);
            if (tpass == 0) {
                /* 0: alpha cut at 0.5 (ps), 1: solid (ps_nc), 2: solid with fullbright texels (ps_fb).
                   avp2m_worldatest 1 (stock, avp2src d3d_FlushObjectQueues): only world models of visible chromakey
                   objects (FLAG2_CHROMAKEY) are alpha-tested, and only when the texture keeps an alpha channel;
                   the level itself is solid. A fullbright texture (DTX flag 1) has its bright texels (its alpha)
                   drawn over the lit result, as stock's extra pass does. avp2m_worldatest 0: the old rule (cut
                   everything, except textures whose alpha is under half everywhere). */
                const RTexture *bt = rc->batches[bi].tex;
                int nc;
                if (g_world_atest) {
                    int ck = !is_sky && bb >= 0 && (uint32_t)bb < rc->nbsps && rc->wm[bb] == 1 && rc->wmck[bb] && bt && bt->has_alpha;
                    nc = ck ? 0 : (bt && (bt->dtxflags & 1) && g_ps_fb && g_fullbright) ? 2 : 1;
                } else {
                    nc = (g_atest_skipfull && bt && bt->cut50 >= 99) ? 1 : 0;
                }
                if (!g_ps_nc && nc == 1) nc = 0;
                if (nc != cur_nc) { ID3D11DeviceContext_PSSetShader(g_ctx, nc == 2 ? g_ps_fb : nc == 1 ? g_ps_nc : g_ps3d, NULL, 0); cur_nc = nc; }
            }
            if (pvs_on) {
                if (rc->batches[bi].ib_count)
                    ID3D11DeviceContext_DrawIndexed(g_ctx, rc->batches[bi].ib_count, rc->batches[bi].ib_first, 0);
            } else
                ID3D11DeviceContext_Draw(g_ctx, rc->batches[bi].count, rc->batches[bi].first);
        }
        if (tpass == 1) {
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
            ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
            ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_on, 0);
        }
       }
       if (pass == 1 && g_blend_nocolor && g_ds_portal2) {
        /* where a portal stayed in front (stencil 1), put the depth back to the far plane: objects drawn next
           (models, sprites) show against the sky as in stock, the level behind the portal stays hidden */
        D3D11_VIEWPORT ov, fv;
        UINT nvp = 1;
        ID3D11DeviceContext_RSGetViewports(g_ctx, &nvp, &ov);
        fv = ov; fv.MinDepth = fv.MaxDepth = 1.0f;
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &fv);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend_nocolor, bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_portal2, 1);
        if (g_ps_nc) ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_nc, NULL, 0);
        for (bi = 0; bi < rc->nbatches; bi++) {
            int bb = rc->batches[bi].bsp;
            const float *xf2;
            if (!rc->batches[bi].portal || (bb >= 0 && (uint32_t)bb < rc->nbsps && rc->sky[bb])) continue;
            xf2 = (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->bsp_xf[bb] : NULL;
            if (xf2 != cur_xf) { set_world_rows(xf2); cur_xf = xf2; }
            ID3D11DeviceContext_Draw(g_ctx, rc->batches[bi].count, rc->batches[bi].first);
        }
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &ov);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps3d, NULL, 0);
        cur_nc = 0;
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_on, 0);
       }
        if (pass == 1 && g_burst_dump && rc->cpuv) {
            /* diagnostics: what the main view shows at a few points of the screen (nearest triangles along the
               view ray through each point, with their batch, BSP and whether they were drawn this frame) */
            static const float pts[5][2] = { { 0.85f, 0.10f }, { 0.65f, 0.08f }, { 0.75f, 0.25f }, { 0.20f, 0.10f }, { 0.50f, 0.05f } };
            float tx = (float)tan(xfov * 0.5), ty = (float)tan(yfov * 0.5);
            int pk;
            for (pk = 0; pk < 5; pk++) {
                float dir[3], bestt[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
                UINT bestb[4] = { 0, 0, 0, 0 };
                int k3, nb2 = 0;
                for (k3 = 0; k3 < 3; k3++)
                    dir[k3] = f[k3] + r[k3] * (2 * pts[pk][0] - 1) * tx + u[k3] * (1 - 2 * pts[pk][1]) * ty;
                for (bi = 0; bi < rc->nbatches; bi++) {
                    int bb = rc->batches[bi].bsp;
                    const float *m = (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->bsp_xf[bb] : NULL;
                    UINT t3;
                    for (t3 = 0; t3 < rc->batches[bi].count; t3 += 3) {
                        float P[3][3], e1[3], e2[3], pv[3], qv[3], sv[3], det, inv, uu, vv, tt;
                        int c3;
                        for (c3 = 0; c3 < 3; c3++) {
                            const WVertex *w = &rc->cpuv[rc->batches[bi].first + t3 + c3];
                            if (m) {
                                P[c3][0] = m[0] * w->x + m[1] * w->y + m[2] * w->z + m[3];
                                P[c3][1] = m[4] * w->x + m[5] * w->y + m[6] * w->z + m[7];
                                P[c3][2] = m[8] * w->x + m[9] * w->y + m[10] * w->z + m[11];
                            } else { P[c3][0] = w->x; P[c3][1] = w->y; P[c3][2] = w->z; }
                        }
                        for (c3 = 0; c3 < 3; c3++) { e1[c3] = P[1][c3] - P[0][c3]; e2[c3] = P[2][c3] - P[0][c3]; sv[c3] = pos[c3] - P[0][c3]; }
                        pv[0] = dir[1] * e2[2] - dir[2] * e2[1]; pv[1] = dir[2] * e2[0] - dir[0] * e2[2]; pv[2] = dir[0] * e2[1] - dir[1] * e2[0];
                        det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
                        if (fabsf(det) < 1e-9f) continue;
                        inv = 1.0f / det;
                        uu = (sv[0] * pv[0] + sv[1] * pv[1] + sv[2] * pv[2]) * inv;
                        if (uu < 0 || uu > 1) continue;
                        qv[0] = sv[1] * e1[2] - sv[2] * e1[1]; qv[1] = sv[2] * e1[0] - sv[0] * e1[2]; qv[2] = sv[0] * e1[1] - sv[1] * e1[0];
                        vv = (dir[0] * qv[0] + dir[1] * qv[1] + dir[2] * qv[2]) * inv;
                        if (vv < 0 || uu + vv > 1) continue;
                        tt = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
                        if (tt <= 0) continue;
                        {   /* keep the 4 nearest, one per batch */
                            int q, j;
                            for (q = 0; q < nb2 && bestb[q] != bi; q++) ;
                            if (q < nb2) { if (tt < bestt[q]) bestt[q] = tt; continue; }
                            if (nb2 < 4) { bestb[nb2] = bi; bestt[nb2] = tt; nb2++; continue; }
                            for (j = 0, q = 0; j < 4; j++) if (bestt[j] > bestt[q]) q = j;
                            if (tt < bestt[q]) { bestb[q] = bi; bestt[q] = tt; }
                        }
                    }
                }
                rlog("pick %.2f,%.2f: %d batches on the ray", pts[pk][0], pts[pk][1], nb2);
                for (k3 = 0; k3 < nb2; k3++) {
                    const DrawBatch *db = &rc->batches[bestb[k3]];
                    int bb = db->bsp;
                    const uint8_t *sb = (bb >= 0 && (uint32_t)bb < rc->nbsps && rc->bsps) ? rc->bsps[bb] : NULL;
                    char nm[33] = "?";
                    if (readable(sb, 0x40)) { memcpy(nm, sb + 4, 32); nm[32] = 0; }
                    rlog("  at distance %d: batch %lu bsp %d '%s' info %08lx tex %lux%lu dtx %lx tris %lu trans %d tool %d wm %d wmvis %d sky %d",
                         (int)(bestt[k3] * sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2])), (unsigned long)bestb[k3], bb, nm,
                         readable(sb, 0x4C) ? (unsigned long)RD32(sb, 0x48) : 0ul,
                         db->tex ? (unsigned long)db->tex->w : 0ul, db->tex ? (unsigned long)db->tex->h : 0ul,
                         db->tex ? (unsigned long)db->tex->dtxflags : 0ul, (unsigned long)(db->count / 3), db->trans, db->tool,
                         (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->wm[bb] : -1, (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->wmvis[bb] : -1,
                         (bb >= 0 && (uint32_t)bb < rc->nbsps) ? rc->sky[bb] : -1);
                }
            }
        }
        {
            static int srlog;
            if (pass == 1 && skyroom && srlog < 3 && (skyroom_skipped || g_burst_dump)) {
                srlog++;
                rlog("sky room: %d batches inside the sky box %d,%d,%d .. %d,%d,%d left out of the main view", skyroom_skipped,
                     (int)sbmin[0], (int)sbmin[1], (int)sbmin[2], (int)sbmax[0], (int)sbmax[1], (int)sbmax[2]);
            }
        }
        cur_xf = NULL;
        set_world_rows(NULL);
      }
    }

    set_world_rows(NULL);
    write_dlights_f(pos, 0, 1);   /* models are lit on the CPU; fog stays on */
    prof_gpu(PG_MODELS0);
    prof_begin(PF_MODELS);
    draw_models(pos, r, u, f);
    prof_end(PF_MODELS);
    prof_gpu(PG_MODELS1);
    g_burst_dump = 0;
    prof_begin(PF_SPRITES);
    draw_sprites(pos, r, u, f);
    prof_end(PF_SPRITES);

    if (g_invert_hack && g_blend_invert && rc) {
        /* InvertHack (alien Hunting vision): stock d3d_DrawLightScalePoly draws, after every object, a
           quad over the view in the light scale's colour (x 255, not x 127.5) with INVDESTCOLOR / ZERO:
           the scene becomes scale x (1 - scene). The overlay sprite's white edges turn into a dark vignette. */
        uint32_t c = 0xFF000000u;
        int k;
        for (k = 0; k < 3; k++) {
            float v = 1.0f;
            if (g_screen_pass && g_cur_sd && readable(g_cur_sd, 0x80)) {
                const float *sc = (const float *)(g_cur_sd + 0x50);
                if (!(sc[0] == 0 && sc[1] == 0 && sc[2] == 0)) v = sc[k] < 0 ? 0 : sc[k] > 1 ? 1 : sc[k];
            }
            c |= (uint32_t)(v * 255.0f + 0.5f) << (8 * k);
        }
        flush_batch();
        bind_pipeline_at(hdr_on ? g_hdr_rtv : g_rt_rtv, vp.TopLeftX, vp.Width, vp.TopLeftY + vp.Height, g_samp_point);
        g_batch_srv = NULL;
        push_quad(g_white_srv, OPT2D_SOLID, 0, vp.TopLeftY, vp.Width, vp.TopLeftY + vp.Height, 0, 0, 1, 1, c);
        g_blend_override = g_blend_invert;
        flush_batch();
        g_blend_override = NULL;
    }

    if (hdr_on) {   /* tone map the scene into the game target; the HUD is drawn on top later */
        ID3D11ShaderResourceView *none[3] = { NULL, NULL, NULL };
        ID3D11ShaderResourceView *glow = NULL;
        D3D11_MAPPED_SUBRESOURCE tm;
        D3D11_TEXTURE2D_DESC sdsc;
        int xs_on = 0;
        ID3D11Texture2D_GetDesc(g_hdr_tex, &sdsc);
        if (g_bloom > 0) glow = bloom_run(g_hdr_srv, sdsc.Width, sdsc.Height);
        if (g_hdr_out && g_ps_tm_x && g_hdr_tex) {   /* highlights for the HDR display, at the scene target's size */
            D3D11_TEXTURE2D_DESC hd, xd;
            ID3D11Texture2D_GetDesc(g_hdr_tex, &hd);
            if (g_xs_tex) { ID3D11Texture2D_GetDesc(g_xs_tex, &xd); if (xd.Width != hd.Width || xd.Height != hd.Height) {
                SAFE_RELEASE(g_xs_rtv, ID3D11RenderTargetView); SAFE_RELEASE(g_xs_srv, ID3D11ShaderResourceView); SAFE_RELEASE(g_xs_tex, ID3D11Texture2D); } }
            if (!g_xs_tex) {
                hd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                hd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &hd, NULL, &g_xs_tex))) {
                    ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_xs_tex, NULL, &g_xs_rtv);
                    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_xs_tex, NULL, &g_xs_srv);
                }
            }
            xs_on = g_xs_rtv && g_xs_srv;
        }
        if (xs_on) {
            ID3D11RenderTargetView *two[2] = { g_rt_rtv, g_xs_rtv };
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 2, two, NULL);
            g_xs_valid = 1;
        } else
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rt_rtv, NULL);
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb_tm, 0, D3D11_MAP_WRITE_DISCARD, 0, &tm))) {
            float *t = (float *)tm.pData;
            t[0] = g_exposure; t[1] = (float)g_hdr; t[2] = t[3] = 0;
            t[4] = 1.0f / sdsc.Width; t[5] = 1.0f / sdsc.Height;
            t[6] = glow ? g_bloom / 100.0f * 0.8f / g_bl_n : 0; t[7] = 0;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb_tm, 0);
        }
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_off, 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs_fs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, xs_on ? g_ps_tm_x : g_ps_tonemap, NULL, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_cb_tm);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp_point);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_hdr_srv);
        if (glow) {
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 2, 1, &glow);
            ID3D11DeviceContext_PSSetSamplers(g_ctx, 2, 1, &g_samp_linear);
        }
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 3, none);
        if (xs_on) ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rt_rtv, NULL);
    }

    /* back to the 2D pipeline */
    {
        ID3D11ShaderResourceView *none[2] = { NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 2, none);
    }
    g_batch_srv = NULL;
    begin_game_pass();
}

/* ------------------------------------------------------------------ */
/* Slot implementations                                                 */
/* ------------------------------------------------------------------ */

/* Window message log (focus, minimise, close): the game window's procedure belongs to the engine; we
 * subclass it only to log, then pass every message on unchanged. */
static WNDPROC g_old_wndproc;
static int g_keepalive = 1;
static HWND g_sub_hwnd;
static LRESULT CALLBACK log_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    static int n;
    if (n < 400) {
        const char *name = NULL;
        switch (m) {
        case WM_ACTIVATEAPP: name = "WM_ACTIVATEAPP"; break;
        case WM_ACTIVATE:    name = "WM_ACTIVATE"; break;
        case WM_SIZE:        name = "WM_SIZE"; break;
        case WM_CLOSE:       name = "WM_CLOSE"; break;
        case WM_DESTROY:     name = "WM_DESTROY"; break;
        case WM_QUIT:        name = "WM_QUIT"; break;
        case WM_SYSCOMMAND:  name = "WM_SYSCOMMAND"; break;
        case WM_KILLFOCUS:   name = "WM_KILLFOCUS"; break;
        case WM_SETFOCUS:    name = "WM_SETFOCUS"; break;
        case WM_ENDSESSION:  name = "WM_ENDSESSION"; break;
        }
        if (name) { n++; rlog("window: %s wparam %08lx lparam %08lx", name, (unsigned long)w, (unsigned long)l); }
    }
    /* Losing focus: the engine answers WM_ACTIVATEAPP(FALSE) in fullscreen by shutting the renderer
       down, after which the game exits (AVP2's old alt-tab problem). Our fullscreen is a borderless
       window with no display mode to restore, so the engine doesn't need to hear about it: the game
       keeps running behind other windows (avp2m_keepalive 0 restores the old behaviour). */
    if (m == WM_ACTIVATEAPP && !w && g_keepalive && !g_windowed) {
        rlog("window: focus lost, kept running (avp2m_keepalive)");
        return 0;
    }
    return CallWindowProcA(g_old_wndproc, h, m, w, l);
}
static void hook_window_log(HWND h)
{
    g_keepalive = cvar_int("avp2m_keepalive", 1);
    if (!h || h == g_sub_hwnd || (!cvar_int("avp2m_winlog", 1) && !g_keepalive)) return;
    if (g_sub_hwnd && g_old_wndproc && IsWindow(g_sub_hwnd)) {
        if ((WNDPROC)GetWindowLongPtrA(g_sub_hwnd, GWLP_WNDPROC) != log_wndproc) return;   /* buried: keep it */
        SetWindowLongPtrA(g_sub_hwnd, GWLP_WNDPROC, (LONG_PTR)g_old_wndproc);
    }
    g_old_wndproc = (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)log_wndproc);
    g_sub_hwnd = g_old_wndproc ? h : NULL;
}


static void plain_log(const char *what);
static int unified_on(void) { return cvar_int("avp2m_unified", 0); }
static int __cdecl r_init(RenderInit *init)
{
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got;
    HRESULT hr;

    init->version = AVP2M_RENDER_VERSION;
    avp2m_unified_watch(unified_on, plain_log);   /* before the client shell builds its menus */
    g_hwnd = (HWND)init->main_window;
    hook_window_log(g_hwnd);
    g_w = init->mode.width ? init->mode.width : 640;
    g_h = init->mode.height ? init->mode.height : 480;
    g_windowed = cvar_int("windowed", 0) == 1;
    g_vsync = cvar_int("avp2m_vsync", 1) != 0;
    g_widescreen = cvar_int("avp2m_widescreen", 1) != 0;
    g_hud_edges = cvar_int("avp2m_hudedges", 1) != 0;
    g_lmscale = (float)cvar_int("avp2m_lmscale", 100) / 100.0f;
    g_t32 = cvar_int("32BitTextures", 0) != 0;
    {
        const char *sat = cvar_string("Saturate");
        int on = sat && atof(sat) != 0;
        if (cvar_int("avp2m_saturate", -1) >= 0) on = cvar_int("avp2m_saturate", -1) > 0;
        if ((on ? 2.0f : 1.0f) != g_lm_sat) rlog("lightmaps: Saturate %s -> x%d", on ? "on" : "off", on ? 2 : 1);
        g_lm_sat = on ? 2.0f : 1.0f;
    }
    if (!(g_lmscale > 0.05f && g_lmscale < 8.0f)) g_lmscale = 1.0f;
    g_lmdebug = cvar_int("avp2m_lmdebug", 0);
    rlog("Init %lux%lu windowed=%d vsync=%d hwnd=%p", (unsigned long)g_w, (unsigned long)g_h,
         g_windowed, g_vsync, (void *)g_hwnd);
    rlog("Init mode: dll \"%.60s\" device \"%.60s\" description \"%.80s\" %lu-bit", init->mode.render_dll,
         init->mode.internal_name, init->mode.description, (unsigned long)init->mode.bit_depth);
    /* the mode list names its modes as the game named this one (see GetSupportedModes) */
    lstrcpynA(g_mode_dev, init->mode.internal_name, sizeof g_mode_dev);
    lstrcpynA(g_mode_desc, init->mode.description, sizeof g_mode_desc);
    g_mode_known = 1;

    place_window();

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           levels, 3, D3D11_SDK_VERSION, &g_dev, &got, &g_ctx);
    if (FAILED(hr)) {
        rlog("hardware device failed (%08lX), trying WARP", (unsigned long)hr);
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               levels, 3, D3D11_SDK_VERSION, &g_dev, &got, &g_ctx);
    }
    if (FAILED(hr)) { rlog("ERROR: D3D11CreateDevice failed %08lX", (unsigned long)hr); return 1; }
    g_fl = got;
    rlog("D3D11 device ready, feature level %lX", (unsigned long)got);

    if (!create_objects() || !create_swapchain() || !create_game_target()) {
        rlog("ERROR: device object creation failed");
        release_device();
        return 1;
    }

    g_rs->screen_width = g_w;
    g_rs->screen_height = g_h;
    g_in3d = g_in_opt2d = 0;
    g_vb_pos = 0;
    g_batch_verts = 0;
    g_batch_srv = NULL;
    g_batch_blend = -1;
    begin_game_pass();
    rlog("Init done: backbuffer %lux%lu", (unsigned long)g_bb_w, (unsigned long)g_bb_h);
    return 0;
}

static void __cdecl r_term(int full)
{
    rlog("Term(%d)", full);
    /* Unhook only when we are still on top. Otherwise (cshell or our mouse mapper subclassed over us) the
       procedure stays in the chain, g_sub_hwnd stays set so the next Init doesn't hook a second time (that
       would make g_old_wndproc point back up the chain: an endless loop), and the module is pinned. */
    if (g_sub_hwnd && g_old_wndproc && IsWindow(g_sub_hwnd) &&
        (WNDPROC)GetWindowLongPtrA(g_sub_hwnd, GWLP_WNDPROC) == log_wndproc) {
        SetWindowLongPtrA(g_sub_hwnd, GWLP_WNDPROC, (LONG_PTR)g_old_wndproc);
        g_sub_hwnd = NULL;
    } else if (g_sub_hwnd) {
        HMODULE self;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)(void *)log_wndproc, &self);
        if (!IsWindow(g_sub_hwnd)) g_sub_hwnd = NULL;
    }
    flush_batch();
    release_device();
}

static void __cdecl r_clear(LTRect *rect, uint32_t flags, const float *color)
{
    flush_hud();
    float c[4] = { 0, 0, 0, 1 };
    if (g_ctx && g_dsv && (flags & CLEAR_DEPTH))
        ID3D11DeviceContext_ClearDepthStencilView(g_ctx, g_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    if (!g_ctx || !(flags & CLEAR_SCREEN)) return;
    if (color) { c[0] = color[0] / 255.0f; c[1] = color[1] / 255.0f; c[2] = color[2] / 255.0f; }
    {
        uint32_t cc = color ? ((uint32_t)color[0] << 16 | (uint32_t)color[1] << 8 | (uint32_t)color[2]) : 0xFF000000u;
        static int nlog;
        if (cc != g_last_clear && nlog < 40) {
            nlog++;
            rlog("clear colour %08lx flags %lx rect %s%ld,%ld,%ld,%ld", (unsigned long)cc, (unsigned long)flags, rect ? "" : "(none) ",
                 rect ? (long)rect->left : 0L, rect ? (long)rect->top : 0L, rect ? (long)rect->right : 0L, rect ? (long)rect->bottom : 0L);
        }
        g_last_clear = cc;
    }
    if (!rect || (rect->left <= 0 && rect->top <= 0 &&
                  rect->right >= (int32_t)g_w && rect->bottom >= (int32_t)g_h)) {
        flush_batch();
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_rt_rtv, c);
    } else {
        uint32_t rgba = 0xFF000000u | ((uint32_t)(c[2] * 255) << 16) |
                        ((uint32_t)(c[1] * 255) << 8) | (uint32_t)(c[0] * 255);
        begin_game_pass();
        push_quad(g_white_srv, OPT2D_SOLID, (float)rect->left, (float)rect->top,
                  (float)rect->right, (float)rect->bottom, 0, 0, 1, 1, rgba);
    }
}

static int __cdecl r_start3d(void)        { g_in3d = 1; return 1; }
static int __cdecl r_end3d(void)          { flush_batch(); g_in3d = 0; return 1; }
static int __cdecl r_isin3d(void)         { return g_in3d; }
static int __cdecl r_start_opt2d(void)    { g_in_opt2d = 1; return 1; }
static void __cdecl r_end_opt2d(void)     { flush_batch(); g_in_opt2d = 0; }
static int __cdecl r_isin_opt2d(void)     { return g_in_opt2d; }
static int __cdecl r_set_opt2d_blend(int mode)
{
        if (mode < 0 || mode >= OPT2D_BLEND_COUNT) return 0;
    g_opt_blend = mode;
    return 1;
}
static int __cdecl r_get_opt2d_blend(int *mode)        { if (mode) *mode = g_opt_blend; return 1; }
static int __cdecl r_set_opt2d_color(uint32_t argb)    { g_opt_color = argb | 0xFF000000u; return 1; }
static int __cdecl r_get_opt2d_color(uint32_t *argb)   { if (argb) *argb = g_opt_color; return 1; }

/* Diagnostics: hex dump of a block of engine memory, 8 dwords per line. */
static void rlog_dump(const char *tag, const void *p, UINT_PTR n)
{
    UINT_PTR o;
    if (!readable(p, n)) { rlog("%s %p: unreadable", tag, p); return; }
    for (o = 0; o < n; o += 32) {
        const uint32_t *d = (const uint32_t *)((const uint8_t *)p + o);
        rlog("%s +%03lx: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx", tag, (unsigned long)o,
             (unsigned long)d[0], (unsigned long)d[1], (unsigned long)d[2], (unsigned long)d[3],
             (unsigned long)d[4], (unsigned long)d[5], (unsigned long)d[6], (unsigned long)d[7]);
    }
}

/* ------------------------------------------------------------------ */
/* Objects: visibility query through the engine's world tree            */
/* ------------------------------------------------------------------ */
/* world+0x6C is the engine's world tree (vtable at its +0). vtable[5] (+0x14)
 * is a thiscall visibility query. It walks a quadtree: nodes that hold BSP
 * leaves hand their objects over through on_object_list (after the leaf's
 * own visibility test); other nodes report objects whose box overlaps
 * pos +/- max_dist through on_object. The engine uses 0x2C-0x47 as scratch. */
typedef struct VisQuery {
    uint32_t list_index;                  /* which per-node object list (0 = normal objects) */
    float pos[3];                         /* viewpoint */
    float max_dist;
    void (__cdecl *on_object)(uint8_t *obj, void *user);
    void (__cdecl *on_object_list)(void *list_head, uint8_t ***out, uint32_t *count);
    void *user;                           /* passed to on_object */
    void (__cdecl *on_leaf)(uint8_t *leaf);
    int (__cdecl *box_visible)(const uint8_t *box);     /* center +0x0C, half size +0x18 */
    int (__cdecl *node_visible)(const uint8_t *node);   /* center +0x30, radius +0x40 */
    uint32_t engine_scratch[8];           /* +0x2C: query box min/max, tree pointer */
} VisQuery;
typedef void (__fastcall *PFN_WorldTreeQuery)(void *self, void *edx, VisQuery *q);


static int obj_wanted(const uint8_t *obj)
{
    return obj && (RD32(obj, OBJ_FLAGS) & 1) && !(RD32(obj, OBJ_FLAGS2) & 0x100) && !(RD32(obj, 0x124) & 0x400);
}
static void note_all(uint8_t *obj)
{
    if (obj && readable(obj, 0x200) && obj[OBJ_TYPE] == 2 && g_nall_wm < 1024) g_all_wm[g_nall_wm++] = obj;
}
static void __cdecl vis_on_object(uint8_t *obj, void *user)
{
    (void)user;
    g_nvis_seen++;
    note_all(obj);
    if (!obj_wanted(obj) || g_nvis_objs >= MAX_VIS_OBJECTS) return;
    g_vis_objs[g_nvis_objs++] = obj;
}
static uint32_t g_nvis_listed;
/* Linked list of {next, prev, obj}; the list ends at the head or at an object
 * whose +0x190 is set. Objects are also appended to the engine's array, as the
 * stock renderer does. */
static void __cdecl vis_on_object_list(void *list_head, uint8_t ***out, uint32_t *count)
{
    uint8_t *it = (uint8_t *)RDPTR(list_head, 0);
    while (it && it != (uint8_t *)list_head) {
        uint8_t *obj = (uint8_t *)RDPTR(it, 8);
        if (!obj || RD32(obj, 0x190)) break;
        g_nvis_listed++;
        note_all(obj);
        if (obj_wanted(obj)) {
            if (out && count && *out) (*out)[(*count)++] = obj;
            if (g_nvis_objs < MAX_VIS_OBJECTS) g_vis_objs[g_nvis_objs++] = obj;
        }
        it = (uint8_t *)RDPTR(it, 0);
    }
}
static void __cdecl vis_on_leaf(uint8_t *leaf) { (void)leaf; }
static int __cdecl vis_always(const uint8_t *p) { (void)p; return 1; }


/* Model objects keep their Model pointer at +0x1F8 in AVP2 and at +0x1FC in
 * Primal Hunt, whose engine build inserts a field near +0x1D0 (the stock PH
 * d3d.ren reads +0x1FC and +0x1D4 where AVP2's reads +0x1F8 and +0x1D0).
 * Decided on the first model seen: the right slot points at a Model whose
 * first dword is a vtable inside the engine executable. */
static int in_exe_image(uintptr_t v)
{
    static uintptr_t lo, hi;
    if (!lo) {
        const uint8_t *b = (const uint8_t *)GetModuleHandleA(NULL);
        const uint8_t *nt = b + *(const uint32_t *)(b + 0x3C);
        lo = (uintptr_t)b;
        hi = lo + *(const uint32_t *)(nt + 0x50);   /* SizeOfImage */
    }
    return v >= lo && v < hi;
}
static const uint8_t *obj_model(const uint8_t *o)
{
    if (!g_model_off) {
        static const uint32_t cand[2] = { 0x1F8, 0x1FC };
        int k;
        for (k = 0; k < 2; k++) {
            const uint8_t *m = RDPTR(o, cand[k]);
            if (readable(m, 0x80) && in_exe_image(RD32(m, 0))) {
                g_model_off = cand[k];
                rlog("model objects: Model pointer at +0x%lX", (unsigned long)g_model_off);
                break;
            }
        }
        if (!g_model_off) return RDPTR(o, 0x1F8);
    }
    return RDPTR(o, g_model_off);
}

/* Diagnostics for the model format: the object's model (+0x1F8), its
 * animated node transforms (object vtable slot 18, thiscall, no arguments;
 * count at model+0x78) and candidate piece arrays. */
typedef const float *(__fastcall *PFN_GetNodeTransforms)(void *self, void *edx);
static void dump_model(uint8_t *o)
{
    const uint8_t *m = obj_model(o);
    uint32_t nn, k;
    rlog("model object %p, model %p, tracker +1d0:", (void *)o, (void *)m);
    rlog_dump("  trk", o + 0x1D0, 0x60);
    rlog_dump("  obj+1a0", o + 0x1A0, 0x60);
    {
        uint32_t q;
        for (q = 0x1A0; q < 0x200; q += 4) {
            const uint8_t *t = RDPTR(o, q);
            if ((uintptr_t)t > 0x10000 && readable(t, 0x20)) {
                char tag[24];
                sprintf(tag, "  obj+%03lx", (unsigned long)q);
                rlog_dump(tag, t, 0x20);
            }
        }
    }
    if (!readable(m, 0x180)) { rlog("  mdl %p: unreadable", (const void *)m); return; }
    rlog_dump("  mdl", m, 0x180);
    nn = RD32(m, 0x78);
    if (readable(RDPTR(o, 0), 0x4C) && nn && nn < 256) {
        const float *x = ((PFN_GetNodeTransforms)(void *)(uintptr_t)RD32(RDPTR(o, 0), 0x48))(o, NULL);
        rlog("  %lu nodes, transforms at %p", (unsigned long)nn, (const void *)x);
        for (k = 0; k < nn && k < 3 && readable(x, (k + 1) * 64); k++) {
            const float *q = x + k * 16;
            rlog("   node %lu: %d %d %d %d | %d %d %d %d | %d %d %d %d (x1000)", (unsigned long)k,
                 (int)(q[0] * 1000), (int)(q[1] * 1000), (int)(q[2] * 1000), (int)(q[3] * 1000),
                 (int)(q[4] * 1000), (int)(q[5] * 1000), (int)(q[6] * 1000), (int)(q[7] * 1000),
                 (int)(q[8] * 1000), (int)(q[9] * 1000), (int)(q[10] * 1000), (int)(q[11] * 1000));
        }
    }
    {   /* pieces: array at model+0x38 (count +0x3C); each piece has vertex and triangle arrays */
        const uint8_t *pa = RDPTR(m, 0x38);
        uint32_t np = RD32(m, 0x3C), pi;
        for (pi = 0; pi < np && pi < 2 && readable(pa, (pi + 1) * 4); pi++) {
            const uint8_t *pc = RDPTR(pa, pi * 4), *vv, *tt;
            rlog("  piece %lu at %p", (unsigned long)pi, (const void *)pc);
            rlog_dump("   pc", pc, 0x80);
            vv = RDPTR(pc, 0x04);
            tt = RDPTR(pc, 0x14);
            rlog_dump("   verts", vv, 0xC0);
            rlog_dump("   tris", tt, 0x80);
            if (readable(vv, 0x10)) rlog_dump("   v0 weights", RDPTR(vv, 0), 0x40);
        }
    }
    /* follow every pointer-looking dword of the model one level */
    for (k = 0; k < 0x180; k += 4) {
        const uint8_t *p = RDPTR(m, k);
        if ((uintptr_t)p > 0x10000 && readable(p, 0x40)) {
            char tag[24];
            sprintf(tag, "  mdl+%03lx", (unsigned long)k);
            rlog_dump(tag, p, 0x40);
        }
    }
}


/* Attachments (a marine's gun, a Predator's mask): object +0x98 is a list of
 * attachment records (next at +0x24). For each, RenderStruct +0x00 is the
 * engine's ProcessAttachment(parent, attachment), which places the attached
 * object and returns it; the stock renderer then draws it like any other
 * object (d3d.ren 0x10039900). Attached objects can have attachments too. */
typedef uint8_t *(__cdecl *PFN_ProcessAttachment)(const uint8_t *parent, const uint8_t *attachment);
static void add_attachments(void)
{
    uint32_t i, n0 = g_nvis_objs, added = 0;
    static int alog;
    PFN_ProcessAttachment pa;
    if (!g_rs || !g_rs->engine_0x00) return;
    pa = (PFN_ProcessAttachment)(uintptr_t)g_rs->engine_0x00;
    for (i = 0; i < g_nvis_objs && i < MAX_VIS_OBJECTS; i++) {   /* grows as children are added */
        const uint8_t *o = g_vis_objs[i], *at;
        uint32_t guard = 0;
        if (!readable(o, 0x9C)) continue;
        {
            static int clog;
            if (o[OBJ_TYPE] == 1 && (RD32(o, OBJ_FLAGS) & 0x40000) && clog < 4) {
                clog++;
                rlog("attach: character %p +98 = %08lx", (const void *)o, (unsigned long)RD32(o, 0x98));
            }
        }
        for (at = RDPTR(o, 0x98); at && guard < 32 && readable(at, 0x28); at = RDPTR(at, 0x24), guard++) {
            uint8_t *child = pa(o, at);
            uint32_t j;
            {
                static int dlog;
                if (dlog < 4) {
                    dlog++;
                    rlog("attach: parent %p type %d att %p -> child %p type %d flags %08lx flags2 %08lx +124 %08lx",
                         (const void *)o, o[OBJ_TYPE], (const void *)at, (void *)child,
                         child && readable(child, 0x1C0) ? child[OBJ_TYPE] : -1,
                         child && readable(child, 0x1C0) ? (unsigned long)RD32(child, OBJ_FLAGS) : 0ul,
                         child && readable(child, 0x1C0) ? (unsigned long)RD32(child, OBJ_FLAGS2) : 0ul,
                         child && readable(child, 0x1C0) ? (unsigned long)RD32(child, 0x124) : 0ul);
                    rlog_dump("  att", at, 0x28);
                }
            }
            /* +0x124 & 0x400 marks objects drawn through their parent; the stock
               renderer checks it on top-level objects only */
            if (!child || !readable(child, 0x1C0) || !(RD32(child, OBJ_FLAGS) & 1) || (RD32(child, OBJ_FLAGS2) & 0x100)) continue;
            for (j = 0; j < g_nvis_objs && g_vis_objs[j] != child; j++) ;
            if (j < g_nvis_objs || g_nvis_objs >= MAX_VIS_OBJECTS) continue;
            g_vis_objs[g_nvis_objs++] = child;
            added++;
        }
    }
    if (added && alog < 3) {
        rlog("attachments: %lu objects added to %lu", (unsigned long)added, (unsigned long)n0);
        alog++;
    }
}
static void collect_objects(const uint8_t *world, const float *eye)
{
    VisQuery q;
    uint8_t *tree;
    static int logged, calls;
    g_nvis_objs = g_nvis_seen = g_nvis_listed = 0;
    g_nall_wm = 0;
    calls++;
    if (!readable(world, 0x70)) return;
    tree = (uint8_t *)world + 0x6C;
    if (!readable(RDPTR(tree, 0), 0x18)) return;
    memset(&q, 0, sizeof q);
    q.pos[0] = eye[0]; q.pos[1] = eye[1]; q.pos[2] = eye[2];
    q.max_dist = 1000000.0f;
    q.on_object = vis_on_object;
    q.on_object_list = vis_on_object_list;
    q.on_leaf = vis_on_leaf;
    q.box_visible = vis_always;
    q.node_visible = vis_always;
    ((PFN_WorldTreeQuery)(void *)(uintptr_t)RD32(RDPTR(tree, 0), 0x14))(tree, NULL, &q);
    {   /* an object can be reported by more than one node or leaf */
        uint32_t i, n = 0;
        qsort(g_vis_objs, g_nvis_objs, sizeof g_vis_objs[0], cmp_ptr);
        for (i = 0; i < g_nvis_objs; i++)
            if (!n || g_vis_objs[n - 1] != g_vis_objs[i]) g_vis_objs[n++] = g_vis_objs[i];
        g_nvis_objs = n;
    }
    if ((calls == 1 || calls == 400 || calls == 1500) && logged < 3) {
        uint32_t i, bytype[16] = { 0 };
        logged++;
        rlog("objects (frame %d): engine reported %lu directly, %lu through leaf lists", calls,
             (unsigned long)g_nvis_seen, (unsigned long)g_nvis_listed);
        rlog("  world tree %p vtable %p query fn %08lx", (void *)tree, (void *)RDPTR(tree, 0),
             (unsigned long)RD32(RDPTR(tree, 0), 0x14));
        for (i = 0; i < g_nvis_objs; i++) bytype[g_vis_objs[i][OBJ_TYPE] & 15]++;
        rlog("objects: %lu visible (model %lu, worldmodel %lu, sprite %lu, light %lu, particles %lu, polygrid %lu, lines %lu, container %lu, canvas %lu, normal %lu)",
             (unsigned long)g_nvis_objs, (unsigned long)bytype[1], (unsigned long)bytype[2], (unsigned long)bytype[3],
             (unsigned long)bytype[4], (unsigned long)bytype[6], (unsigned long)bytype[7], (unsigned long)bytype[8],
             (unsigned long)bytype[9], (unsigned long)bytype[10], (unsigned long)bytype[0]);
        for (i = 0; i < g_nvis_objs && i < 40; i++) {
            const float *pp = (const float *)(g_vis_objs[i] + OBJ_POS);
            rlog("  obj %p type %d flags %08lx pos %d,%d,%d", (void *)g_vis_objs[i], g_vis_objs[i][OBJ_TYPE],
                 (unsigned long)RD32(g_vis_objs[i], OBJ_FLAGS), (int)pp[0], (int)pp[1], (int)pp[2]);
        }
        if (logged == 2) {
            for (i = 0; i < g_nvis_objs; i++) {
                if (g_vis_objs[i][OBJ_TYPE] == 1 && !(RD32(g_vis_objs[i], OBJ_FLAGS) & 0x40)) {
                    dump_model(g_vis_objs[i]);
                    break;
                }
            }
            for (i = 0; i < g_nvis_objs; i++) {
                if (g_vis_objs[i][OBJ_TYPE] == 3) { rlog_dump("  sprite", g_vis_objs[i], 0x200); break; }
            }
            for (i = 0; i < g_nvis_objs; i++) {
                if (g_vis_objs[i][OBJ_TYPE] == 4) { rlog_dump("  light", g_vis_objs[i], 0x200); break; }
            }
            for (i = 0; i < g_nvis_objs; i++) {
                if (g_vis_objs[i][OBJ_TYPE] == 6) {
                    uint32_t q;
                    rlog_dump("  psys", g_vis_objs[i], 0x280);
                    for (q = 0x1A0; q < 0x280; q += 4) {
                        const uint8_t *t = RDPTR(g_vis_objs[i], q);
                        if ((uintptr_t)t > 0x10000 && readable(t, 0x40)) {
                            char tag[24];
                            sprintf(tag, "  psys+%03lx", (unsigned long)q);
                            rlog_dump(tag, t, 0x40);
                        }
                    }
                    break;
                }
            }
        }
    }
}

static void dump_scene(const uint8_t *sd)
{
    static int dumped[3];
    uint32_t mode;
    if (!readable(sd, 0x100)) return;
    mode = RD32(sd, 0);
    if (mode > 2 || dumped[mode] >= 1) return;
    dumped[mode]++;
    rlog("SceneDesc dump (mode %lu):", (unsigned long)mode);
    rlog_dump("  sd", sd, 0x120);
    {
        int k;
        for (k = 1; k <= 6; k++) {
            char tag[16];
            sprintf(tag, "  sd[%d]", k);
            rlog("  sd+%02x -> %p", k * 4, (void *)RDPTR(sd, k * 4));
            rlog_dump(tag, RDPTR(sd, k * 4), 0x40);
        }
        if (RD32(sd, 0x2C)) rlog_dump("  sd2c", RDPTR(sd, 0x2C), 0x80);
    }
    {
        const uint8_t *list = RDPTR(sd, mode == 1 ? 0xB4 : 0xF4);
        uint32_t cnt = RD32(sd, mode == 1 ? 0xB8 : 0xF8), i;
        rlog("  object list %p count %lu", (void *)list, (unsigned long)cnt);
        for (i = 0; i < cnt && i < 12 && readable(list, (i + 1) * 4); i++) {
            char tag[16];
            sprintf(tag, "  obj%lu", (unsigned long)i);
            rlog("  object %lu at %p", (unsigned long)i, (void *)RDPTR(list, i * 4));
            rlog_dump(tag, RDPTR(list, i * 4), 0x280);
        }
    }
}

static int __cdecl r_render_scene(void *scene)
{
    const uint8_t *sd = (const uint8_t *)scene;
    flush_hud();
    g_cur_sd = sd;
    dump_scene(sd);
    g_nvis_objs = 0;
    if (g_ctx && readable(sd, 0x100) && RD32(sd, 0) == 1 && g_cur_ctx && RDPTR(sd, 0x34) == (const uint8_t *)g_cur_ctx) {
        collect_objects((const uint8_t *)g_cur_ctx->world, (const float *)(sd + 0xD8));
    } else if (readable(sd, 0x100) && RD32(sd, 0) == 2) {
        const uint8_t *list = RDPTR(sd, 0xF4);
        uint32_t cnt = RD32(sd, 0xF8), i;
        if (cnt <= MAX_VIS_OBJECTS && readable(list, cnt * 4))
            for (i = 0; i < cnt; i++) {
                uint8_t *o = (uint8_t *)RDPTR(list, i * 4);
                if (readable(o, 0x1C0) && obj_wanted(o)) g_vis_objs[g_nvis_objs++] = o;
            }
    }
    add_attachments();
    prof_frame_start();
    prof_begin(PF_SCENE);
    if (g_ctx) render_world(sd);
    prof_end(PF_SCENE);
    prof_gpu(PG_SCENE_END);
    return 1;
}

/* avp2m_prof 1: where a frame's time goes, logged every 5 s: CPU time of the scene (world, models, sprites),
   of present (with and without the swap chain's Present, which waits for vsync), and the GPU time of the
   same parts from timestamp queries (read back three frames late, so nothing stalls). */
#define PROF_RING 4
static int g_prof = -1;
static LARGE_INTEGER g_pf_freq;
static double g_pf_acc[PF_N], g_pg_acc[PG_N];
static uint32_t g_pf_frames, g_pg_frames;
static LARGE_INTEGER g_pf_t0[PF_N], g_pf_last_frame;
static ID3D11Query *g_pq_dis[PROF_RING], *g_pq_ts[PROF_RING][PG_N];
static int g_pq_cur, g_pq_used[PROF_RING], g_pq_mark[PROF_RING][PG_N];
static DWORD g_pf_log;
static void prof_begin(int i) { if (g_prof > 0) QueryPerformanceCounter(&g_pf_t0[i]); }
static void prof_end(int i)
{
    LARGE_INTEGER t;
    if (g_prof <= 0) return;
    QueryPerformanceCounter(&t);
    g_pf_acc[i] += (double)(t.QuadPart - g_pf_t0[i].QuadPart) * 1000.0 / (double)g_pf_freq.QuadPart;
}
static void prof_gpu(int mark)
{
    int r = g_pq_cur;
    if (g_prof <= 0 || !g_ctx || !g_pq_ts[r][mark] || !g_pq_used[r]) return;
    ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)g_pq_ts[r][mark]);
    g_pq_mark[r][mark] = 1;
}
/* avp2m_prof: who sleeps between frames (the game's own frame cap) */
static void (WINAPI *real_Sleep)(DWORD);
static uint32_t g_pf_sleeps, g_pf_sleep_ms;
static double g_pf_sleep_real;
static void WINAPI prof_Sleep(DWORD ms)
{
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    real_Sleep(ms);
    QueryPerformanceCounter(&b);
    g_pf_sleeps++;
    g_pf_sleep_ms += ms;
    {   /* where from: the first callers, as module + offset */
        static void *seen[8];
        static int nseen;
        void *ra = __builtin_return_address(0);
        int i;
        for (i = 0; i < nseen && seen[i] != ra; i++) ;
        if (i == nseen && nseen < 8) {
            HMODULE hm = NULL;
            char nm[MAX_PATH] = "?";
            seen[nseen++] = ra;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ra, &hm))
                GetModuleFileNameA(hm, nm, sizeof nm);
            rlog("prof: Sleep(%lu) called from %s +0x%lx", (unsigned long)ms, strrchr(nm, '\\') ? strrchr(nm, '\\') + 1 : nm,
                 (unsigned long)((uintptr_t)ra - (uintptr_t)hm));
        }
    }
    if (g_pf_freq.QuadPart) g_pf_sleep_real += (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)g_pf_freq.QuadPart;
}
static void prof_hook_sleep(void)
{
    static const char *mods[] = { NULL, "cshell.dll", "object.lto", "server.dll" };
    static HMODULE done[4];
    int i;
    for (i = 0; i < 4; i++) {
        HMODULE m = mods[i] ? GetModuleHandleA(mods[i]) : GetModuleHandleA(NULL);
        if (!m || m == done[i]) continue;
        done[i] = m;
        if (avp2m_patch_import(m, "kernel32.dll", "Sleep", (void *)prof_Sleep, real_Sleep ? NULL : (void **)&real_Sleep))
            rlog("prof: Sleep hooked in %s", mods[i] ? mods[i] : "lithtech.exe");
    }
}
static void prof_frame_start(void)
{
    int r, k;
    if (g_prof < 0) g_prof = cvar_int("avp2m_prof", 0);
    if (g_prof <= 0 || !g_dev || !g_ctx) return;
    prof_hook_sleep();
    if (!g_pf_freq.QuadPart) QueryPerformanceFrequency(&g_pf_freq);
    if (!g_pq_dis[0]) {
        D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        for (r = 0; r < PROF_RING; r++) {
            qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
            ID3D11Device_CreateQuery(g_dev, &qd, &g_pq_dis[r]);
            qd.Query = D3D11_QUERY_TIMESTAMP;
            for (k = 0; k < PG_N; k++) ID3D11Device_CreateQuery(g_dev, &qd, &g_pq_ts[r][k]);
        }
    }
    r = g_pq_cur;
    if (g_pq_used[r]) return;   /* this frame is already open */
    g_pq_used[r] = 1;
    memset(g_pq_mark[r], 0, sizeof g_pq_mark[r]);
    if (g_pq_dis[r]) ID3D11DeviceContext_Begin(g_ctx, (ID3D11Asynchronous *)g_pq_dis[r]);
    prof_gpu(PG_START);
}
static void prof_frame_end(void)
{
    int r = g_pq_cur, k, old;
    LARGE_INTEGER t;
    if (g_prof <= 0 || !g_ctx) return;
    QueryPerformanceCounter(&t);
    if (g_pf_last_frame.QuadPart)
        g_pf_acc[PF_FRAME] += (double)(t.QuadPart - g_pf_last_frame.QuadPart) * 1000.0 / (double)g_pf_freq.QuadPart;
    g_pf_last_frame = t;
    g_pf_frames++;
    if (g_pq_used[r]) {
        prof_gpu(PG_END);
        if (g_pq_dis[r]) ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)g_pq_dis[r]);
    }
    /* read the oldest frame in the ring, without waiting */
    old = (r + 1) % PROF_RING;
    if (g_pq_used[old] == 2) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 ts[PG_N];
        int ok = ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_pq_dis[old], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        for (k = 0; ok && k < PG_N; k++)
            if (g_pq_mark[old][k] && ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)g_pq_ts[old][k], &ts[k], sizeof ts[k], D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) ok = 0;
        if (ok && !dj.Disjoint && dj.Frequency && g_pq_mark[old][PG_START] && g_pq_mark[old][PG_END]) {
            double f = 1000.0 / (double)dj.Frequency;
            g_pg_acc[PG_END] += (double)(ts[PG_END] - ts[PG_START]) * f;
            if (g_pq_mark[old][PG_MODELS0] && g_pq_mark[old][PG_MODELS1]) {
                g_pg_acc[PG_MODELS1] += (double)(ts[PG_MODELS1] - ts[PG_MODELS0]) * f;
                g_pg_acc[PG_MODELS0] += (double)(ts[PG_MODELS0] - ts[PG_START]) * f;
            }
            if (g_pq_mark[old][PG_SCENE_END] && g_pq_mark[old][PG_MODELS1]) g_pg_acc[PG_SCENE_END] += (double)(ts[PG_SCENE_END] - ts[PG_MODELS1]) * f;
            if (g_pq_mark[old][PG_POST0]) g_pg_acc[PG_POST0] += (double)(ts[PG_END] - ts[PG_POST0]) * f;
            g_pg_frames++;
        }
        g_pq_used[old] = 0;
    }
    if (g_pq_used[r]) g_pq_used[r] = 2;
    g_pq_cur = (r + 1) % PROF_RING;
    if (g_pq_used[g_pq_cur]) g_pq_used[g_pq_cur] = 0;   /* not read back in time: dropped */
    if (!g_pf_log) g_pf_log = GetTickCount();
    if (GetTickCount() - g_pf_log >= 5000 && g_pf_frames) {
        double n = g_pf_frames, gn = g_pg_frames ? g_pg_frames : 1;
#define PM(x) (int)((x) * 100.0 + 0.5)
        rlog("prof (ms x100): frame %d (%d fps) | CPU scene %d (models %d, sprites %d) present %d (swap/vsync %d) | "
             "GPU frame %d: world %d, models %d, rest of scene %d, post %d | %d model pieces (%d smoothed), %d model verts per frame",
             PM(g_pf_acc[PF_FRAME] / n), (int)(n * 1000.0 / (GetTickCount() - g_pf_log)), PM(g_pf_acc[PF_SCENE] / n), PM(g_pf_acc[PF_MODELS] / n),
             PM(g_pf_acc[PF_SPRITES] / n), PM(g_pf_acc[PF_PRESENT] / n), PM(g_pf_acc[PF_SWAP] / n),
             PM(g_pg_acc[PG_END] / gn), PM(g_pg_acc[PG_MODELS0] / gn), PM(g_pg_acc[PG_MODELS1] / gn), PM(g_pg_acc[PG_SCENE_END] / gn), PM(g_pg_acc[PG_POST0] / gn),
             (int)(g_pf_models / n), (int)(g_pf_pn / n), (int)(g_pf_mverts / n));
        rlog("prof (ms x100) models: weld %d, weld_normals %d, light hook %d, gather lights %d, light grid %d, after skinning (upload, draws) %d",
             PM(g_pf_acc[PF_WELD] / n), PM(g_pf_acc[PF_WNRM] / n), PM(g_pf_acc[PF_HOOK] / n), PM(g_pf_acc[PF_LIGHTS] / n),
             PM(g_pf_acc[PF_GRID] / n), PM(g_pf_acc[PF_DRAWS] / n));
        rlog("prof weld: %d vertices a frame, largest group %d | Sleep per frame: %d calls, %d ms asked, %d ms x100 slept",
             (int)(g_pf_welded / n), (int)g_pf_maxgroup, (int)(g_pf_sleeps / n), (int)(g_pf_sleep_ms / n), PM(g_pf_sleep_real / n));
        g_pf_sleeps = g_pf_sleep_ms = 0; g_pf_sleep_real = 0;
        g_pf_welded = g_pf_maxgroup = 0;
        rlog("prof (ms x100) pieces: vertices (skin, light) %d, twin check %d, triangles %d, get_texture %d",
             PM(g_pf_acc[PF_VERTS] / n), PM(g_pf_acc[PF_TWIN] / n), PM(g_pf_acc[PF_TRIS] / n), PM(g_pf_acc[PF_TEX] / n));
#undef PM
        memset(g_pf_acc, 0, sizeof g_pf_acc);
        memset(g_pg_acc, 0, sizeof g_pg_acc);
        g_pf_frames = g_pg_frames = g_pf_models = g_pf_mverts = g_pf_pn = 0;
        g_pf_log = GetTickCount();
    }
}

static void __cdecl r_render_command(int argc, char **argv) { (void)argc; (void)argv; }

/* ------------------------------------------------------------------ */
/* Video playback: DirectDraw stand-ins for the engine's Bink player     */
/* ------------------------------------------------------------------ */
/* The engine plays movies (the logos, cutscenes) through Bink (AVP2-Reconstructed kernel/sys/win/
 * binkvideomgrimpl.cpp): GetHook("LPDIRECTDRAW") gives an IDirectDraw7 to ask GetDisplayMode of and
 * CreateSurface a movie surface with; each frame it Locks that surface, Bink decodes into it, and it
 * Blts (full screen) or BltFasts (centred) it onto GetHook("BACKBUFFER"), in the engine's screen
 * coordinates; the engine then flips. Here both are small objects with the DirectDraw vtable layout
 * (the design of avp2src's src/modern/render/mr_movie.cpp): the movie surface is system memory in
 * X8R8G8B8, and a Blt onto the back buffer uploads it and draws it into the game target. Calls the player
 * doesn't make answer E_NOTIMPL with the right argument count (COM methods are stdcall). */
#define DD_OK_ 0
#define DD_NOTIMPL_ ((HRESULT)0x80004001L)
#define DD_INVALID_ ((HRESULT)0x80070057L)
#define DDBLT_COLORFILL_ 0x00000400u

typedef struct DDPixFmt { uint32_t size, flags, fourcc, bits, rmask, gmask, bmask, amask; } DDPixFmt;
typedef struct DDSurfDesc {            /* DDSURFACEDESC2, 0x7C bytes */
    uint32_t size, flags, height, width;
    int32_t pitch;
    uint32_t backbuffers, mipmaps, alphabits, reserved;
    void *surface;
    uint32_t ck[8];
    DDPixFmt pf;                       /* 0x48 */
    uint32_t caps[4];                  /* 0x68 */
    uint32_t stage;                    /* 0x78 */
} DDSurfDesc;
typedef struct MovieSurf {
    void **vtbl;
    LONG refs;
    int backbuffer;
    uint32_t w, h;
    uint32_t *pix;                     /* X8R8G8B8, pitch w * 4 */
} MovieSurf;

static MovieSurf g_mv_back;
static ID3D11Texture2D *g_mv_tex;
static ID3D11ShaderResourceView *g_mv_srv;
static uint32_t g_mv_tw, g_mv_th, g_mv_frames;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define DD_STUB(n, args) static HRESULT __stdcall dd_stub##n args { return DD_NOTIMPL_; }
DD_STUB(0, (void *a)) DD_STUB(1, (void *a, void *b)) DD_STUB(2, (void *a, void *b, void *c))
DD_STUB(3, (void *a, void *b, void *c, void *d)) DD_STUB(4, (void *a, void *b, void *c, void *d, void *e))
DD_STUB(5, (void *a, void *b, void *c, void *d, void *e, void *f))
#undef DD_STUB
#pragma GCC diagnostic pop
static HRESULT __stdcall dd_qi(void *p, void *iid, void **out) { (void)p; (void)iid; if (out) *out = NULL; return (HRESULT)0x80004002L; }
static ULONG __stdcall mv_addref(void *p) { return (ULONG)InterlockedIncrement(&((MovieSurf *)p)->refs); }
static ULONG __stdcall mv_release(void *p)
{
    MovieSurf *s = (MovieSurf *)p;
    LONG n;
    if (s->backbuffer) return 1;
    n = InterlockedDecrement(&s->refs);
    if (n <= 0) { free(s->pix); free(s); return 0; }
    return (ULONG)n;
}
static void mv_pixfmt(DDPixFmt *f)
{
    memset(f, 0, sizeof *f);
    f->size = sizeof *f; f->flags = 0x40;   /* DDPF_RGB */
    f->bits = 32; f->rmask = 0x00FF0000u; f->gmask = 0x0000FF00u; f->bmask = 0x000000FFu;
}
static void mv_desc(const MovieSurf *s, DDSurfDesc *d)
{
    uint32_t sz = d->size ? d->size : (uint32_t)sizeof *d;
    memset(d, 0, sz < sizeof *d ? sz : sizeof *d);
    d->size = sz;
    d->flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000;   /* CAPS, HEIGHT, WIDTH, PITCH, PIXELFORMAT */
    d->width = s->backbuffer ? g_w : s->w;
    d->height = s->backbuffer ? g_h : s->h;
    d->pitch = (int32_t)(d->width * 4);
    mv_pixfmt(&d->pf);
}

/* Upload the movie frame and draw it into the game target at dst (engine screen pixels). */
static void mv_draw(MovieSurf *src, const RECT *dst, const RECT *sr)
{
    D3D11_BOX box;
    if (!g_dev || !g_ctx || !src || src->backbuffer || !src->pix) return;
    if (!g_mv_tex || g_mv_tw != src->w || g_mv_th != src->h) {
        D3D11_TEXTURE2D_DESC td;
        SAFE_RELEASE(g_mv_srv, ID3D11ShaderResourceView);
        SAFE_RELEASE(g_mv_tex, ID3D11Texture2D);
        memset(&td, 0, sizeof td);
        td.Width = src->w; td.Height = src->h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8X8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_mv_tex))) { g_mv_tex = NULL; return; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_mv_tex, NULL, &g_mv_srv))) {
            SAFE_RELEASE(g_mv_tex, ID3D11Texture2D);
            return;
        }
        g_mv_tw = src->w; g_mv_th = src->h;
        rlog("video: %lux%lu movie surface", (unsigned long)src->w, (unsigned long)src->h);
    }
    flush_batch();
    box.left = 0; box.top = 0; box.front = 0; box.right = src->w; box.bottom = src->h; box.back = 1;
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_mv_tex, 0, &box, src->pix, src->w * 4, 0);
    begin_game_pass();
    push_quad(g_mv_srv, OPT2D_SOLID, (float)dst->left, (float)dst->top, (float)dst->right, (float)dst->bottom,
              (float)sr->left / (float)src->w, (float)sr->top / (float)src->h,
              (float)sr->right / (float)src->w, (float)sr->bottom / (float)src->h, 0xFFFFFFFFu);
    flush_batch();
    g_mv_frames++;
}

static HRESULT __stdcall mv_blt(void *p, RECT *pdst, void *psrc, RECT *psr, DWORD flags, void *fx)
{
    MovieSurf *s = (MovieSurf *)p, *from = (MovieSurf *)psrc;
    RECT sr, dst;
    if (flags & DDBLT_COLORFILL_) {
        uint32_t col = fx ? *(uint32_t *)((uint8_t *)fx + 0x50) : 0;   /* DDBLTFX dwFillColor */
        if (s->backbuffer) {
            float c[3];   /* r_clear takes 0..255 floats */
            LTRect r;
            c[0] = (float)((col >> 16) & 255); c[1] = (float)((col >> 8) & 255); c[2] = (float)(col & 255);
            r.left = pdst ? pdst->left : 0; r.top = pdst ? pdst->top : 0;
            r.right = pdst ? pdst->right : (int32_t)g_w; r.bottom = pdst ? pdst->bottom : (int32_t)g_h;
            r_clear(&r, 1, c);
        } else if (s->pix) {
            uint32_t x, y, x0 = 0, y0 = 0, x1 = s->w, y1 = s->h;
            if (pdst) {
                x0 = pdst->left < 0 ? 0 : (uint32_t)pdst->left; y0 = pdst->top < 0 ? 0 : (uint32_t)pdst->top;
                x1 = (uint32_t)pdst->right < s->w ? (uint32_t)pdst->right : s->w;
                y1 = (uint32_t)pdst->bottom < s->h ? (uint32_t)pdst->bottom : s->h;
            }
            for (y = y0; y < y1; y++) for (x = x0; x < x1; x++) s->pix[y * s->w + x] = col;
        }
        return DD_OK_;
    }
    if (!s->backbuffer || !from || from->backbuffer) return DD_NOTIMPL_;
    sr.left = 0; sr.top = 0; sr.right = (LONG)from->w; sr.bottom = (LONG)from->h;
    dst.left = 0; dst.top = 0; dst.right = (LONG)g_w; dst.bottom = (LONG)g_h;
    if (psr) sr = *psr;
    if (pdst) dst = *pdst;
    mv_draw(from, &dst, &sr);
    return DD_OK_;
}
static HRESULT __stdcall mv_bltfast(void *p, DWORD x, DWORD y, void *psrc, RECT *psr, DWORD flags)
{
    MovieSurf *s = (MovieSurf *)p, *from = (MovieSurf *)psrc;
    RECT sr, dst;
    (void)flags;
    if (!s->backbuffer || !from || from->backbuffer) return DD_NOTIMPL_;
    sr.left = 0; sr.top = 0; sr.right = (LONG)from->w; sr.bottom = (LONG)from->h;
    if (psr) sr = *psr;
    dst.left = (LONG)x; dst.top = (LONG)y; dst.right = (LONG)x + (sr.right - sr.left); dst.bottom = (LONG)y + (sr.bottom - sr.top);
    mv_draw(from, &dst, &sr);
    return DD_OK_;
}
static HRESULT __stdcall mv_getdesc(void *p, void *d) { if (!d) return DD_INVALID_; mv_desc((MovieSurf *)p, (DDSurfDesc *)d); return DD_OK_; }
static HRESULT __stdcall mv_getpf(void *p, void *f) { (void)p; if (!f) return DD_INVALID_; mv_pixfmt((DDPixFmt *)f); return DD_OK_; }
static HRESULT __stdcall mv_lock(void *p, RECT *r, void *d, DWORD flags, void *ev)
{
    MovieSurf *s = (MovieSurf *)p;
    DDSurfDesc *sd = (DDSurfDesc *)d;
    (void)r; (void)flags; (void)ev;
    if (s->backbuffer || !s->pix || !sd) return DD_NOTIMPL_;
    mv_desc(s, sd);
    sd->flags |= 0x800;   /* DDSD_LPSURFACE */
    sd->surface = s->pix;
    return DD_OK_;
}
static HRESULT __stdcall mv_unlock(void *p, void *r) { (void)p; (void)r; return DD_OK_; }
static HRESULT __stdcall mv_ok0(void *p) { (void)p; return DD_OK_; }

static void *g_mv_surf_vtbl[49] = {
    (void *)dd_qi, (void *)mv_addref, (void *)mv_release,
    (void *)dd_stub1, (void *)dd_stub1,                 /* AddAttachedSurface, AddOverlayDirtyRect */
    (void *)mv_blt, (void *)dd_stub3, (void *)mv_bltfast,   /* Blt, BltBatch, BltFast */
    (void *)dd_stub2, (void *)dd_stub2, (void *)dd_stub3,   /* DeleteAttachedSurface, EnumAttachedSurfaces, EnumOverlayZOrders */
    (void *)dd_stub2, (void *)dd_stub2, (void *)dd_stub1,   /* Flip, GetAttachedSurface, GetBltStatus */
    (void *)dd_stub1, (void *)dd_stub1, (void *)dd_stub2,   /* GetCaps, GetClipper, GetColorKey */
    (void *)dd_stub1, (void *)dd_stub1, (void *)dd_stub2,   /* GetDC, GetFlipStatus, GetOverlayPosition */
    (void *)dd_stub1, (void *)mv_getpf, (void *)mv_getdesc, /* GetPalette, GetPixelFormat, GetSurfaceDesc */
    (void *)dd_stub2, (void *)mv_ok0, (void *)mv_lock,      /* Initialize, IsLost, Lock */
    (void *)dd_stub1, (void *)mv_ok0, (void *)dd_stub1,     /* ReleaseDC, Restore, SetClipper */
    (void *)dd_stub2, (void *)dd_stub2, (void *)dd_stub1,   /* SetColorKey, SetOverlayPosition, SetPalette */
    (void *)mv_unlock, (void *)dd_stub5, (void *)dd_stub1,  /* Unlock, UpdateOverlay, UpdateOverlayDisplay */
    (void *)dd_stub2, (void *)dd_stub1, (void *)dd_stub1,   /* UpdateOverlayZOrder, GetDDInterface, PageLock */
    (void *)dd_stub1, (void *)dd_stub2, (void *)dd_stub4,   /* PageUnlock, SetSurfaceDesc, SetPrivateData */
    (void *)dd_stub3, (void *)dd_stub1, (void *)dd_stub1,   /* GetPrivateData, FreePrivateData, GetUniquenessValue */
    (void *)dd_stub0, (void *)dd_stub1, (void *)dd_stub1,   /* ChangeUniquenessValue, SetPriority, GetPriority */
    (void *)dd_stub1, (void *)dd_stub1,                     /* SetLOD, GetLOD */
};

static ULONG __stdcall dd_addref(void *p) { (void)p; return 2; }
static ULONG __stdcall dd_release(void *p) { (void)p; return 1; }
static HRESULT __stdcall dd_create_surface(void *p, void *desc, void **out, void *outer)
{
    const DDSurfDesc *d = (const DDSurfDesc *)desc;
    MovieSurf *s;
    (void)p; (void)outer;
    if (!d || !out) return DD_INVALID_;
    *out = NULL;
    if (!(d->flags & 0x4) || !(d->flags & 0x2) || !d->width || !d->height || d->width > 4096 || d->height > 4096)
        return DD_INVALID_;
    s = (MovieSurf *)calloc(1, sizeof *s);
    if (!s) return (HRESULT)0x8007000EL;
    s->vtbl = g_mv_surf_vtbl; s->refs = 1; s->w = d->width; s->h = d->height;
    s->pix = (uint32_t *)calloc((size_t)d->width * d->height, 4);
    if (!s->pix) { free(s); return (HRESULT)0x8007000EL; }
    *out = s;
    return DD_OK_;
}
static HRESULT __stdcall dd_get_display_mode(void *p, void *d) { (void)p; if (!d) return DD_INVALID_; mv_desc(&g_mv_back, (DDSurfDesc *)d); return DD_OK_; }

static void *g_mv_dd_vtbl[30] = {
    (void *)dd_qi, (void *)dd_addref, (void *)dd_release,
    (void *)mv_ok0, (void *)dd_stub3, (void *)dd_stub4,          /* Compact, CreateClipper, CreatePalette */
    (void *)dd_create_surface, (void *)dd_stub2, (void *)dd_stub4,   /* CreateSurface, DuplicateSurface, EnumDisplayModes */
    (void *)dd_stub4, (void *)mv_ok0, (void *)dd_stub2,          /* EnumSurfaces, FlipToGDISurface, GetCaps */
    (void *)dd_get_display_mode, (void *)dd_stub2, (void *)dd_stub1, /* GetDisplayMode, GetFourCCCodes, GetGDISurface */
    (void *)dd_stub1, (void *)dd_stub1, (void *)dd_stub1,        /* GetMonitorFrequency, GetScanLine, GetVerticalBlankStatus */
    (void *)dd_stub1, (void *)mv_ok0, (void *)dd_stub2,          /* Initialize, RestoreDisplayMode, SetCooperativeLevel */
    (void *)dd_stub5, (void *)dd_stub2, (void *)dd_stub3,        /* SetDisplayMode, WaitForVerticalBlank, GetAvailableVidMem */
    (void *)dd_stub2, (void *)mv_ok0, (void *)mv_ok0,            /* GetSurfaceFromDC, RestoreAllSurfaces, TestCooperativeLevel */
    (void *)dd_stub2, (void *)dd_stub3, (void *)dd_stub2,        /* GetDeviceIdentifier, StartModeTest, EvaluateMode */
};
static struct { void **vtbl; } g_mv_dd = { g_mv_dd_vtbl };

static void *__cdecl r_get_hook(const char *name)
{
    static int logged;
    void *r = NULL;
    if (name && g_dev && cvar_int("avp2m_video", 1)) {
        if (!_stricmp(name, "LPDIRECTDRAW")) r = &g_mv_dd;
        else if (!_stricmp(name, "BACKBUFFER")) {
            g_mv_back.vtbl = g_mv_surf_vtbl; g_mv_back.refs = 1; g_mv_back.backbuffer = 1;
            r = &g_mv_back;
        }
    }
    if (logged < 8) { rlog("GetHook(%s) -> %p", name ? name : "?", r); logged++; }
    return r;
}

/* The engine resizes its own window after Init (for its old exclusive
 * fullscreen). In fullscreen, keep the window borderless and covering the
 * monitor; checked once per frame, only acts when something changed it. */
static void enforce_fullscreen_window(void)
{
    RECT wr;
    HMONITOR mon;
    MONITORINFO mi;
    LONG style;
    if (g_windowed && g_hwnd && !IsIconic(g_hwnd) && g_win_cw) {
        /* windowed: the engine sizes its window to the game resolution afterwards; one larger than the
           desktop goes off the bottom of the screen. Put back the size and place chosen at Init. */
        RECT cr;
        GetClientRect(g_hwnd, &cr);
        if (cr.right - cr.left != g_win_cw || cr.bottom - cr.top != g_win_ch) {
            static int logged;
            if (logged++ < 3)
                rlog("windowed: window client was %ldx%ld, restoring %ldx%ld", (long)(cr.right - cr.left),
                     (long)(cr.bottom - cr.top), (long)g_win_cw, (long)g_win_ch);
            place_window();
        }
        return;
    }
    if (g_windowed || !g_hwnd || IsIconic(g_hwnd)) return;
    mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoA(mon, &mi)) return;
    GetWindowRect(g_hwnd, &wr);
    style = GetWindowLongA(g_hwnd, GWL_STYLE);
    if (!EqualRect(&wr, &mi.rcMonitor) || (style & (WS_CAPTION | WS_THICKFRAME))) {
        static int logged;
        if (logged++ < 3)
            rlog("fullscreen: window was %ld,%ld-%ld,%ld style %08lX, restoring borderless fullscreen",
                 (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom, (unsigned long)style);
        place_window();
    }
}


/* Write a B8G8R8A8 texture (the game target) to a 24-bit BMP. Returns 1 on success. */
static int save_texture_bmp(ID3D11Texture2D *src, const char *path)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *st = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    FILE *f;
    uint32_t y, x, row, sz;
    uint8_t hdr[54], *line;
    int ok = 0;
    if (!src || !g_dev || !g_ctx) return 0;
    ID3D11Texture2D_GetDesc(src, &td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &st))) return 0;
    flush_batch();
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        row = (td.Width * 3 + 3) & ~3u;
        sz = row * td.Height;
        line = (uint8_t *)calloc(1, row);
        f = fopen(path, "wb");
        if (f && line) {
            memset(hdr, 0, sizeof hdr);
            hdr[0] = 'B'; hdr[1] = 'M';
            *(uint32_t *)(hdr + 2) = 54 + sz; *(uint32_t *)(hdr + 10) = 54; *(uint32_t *)(hdr + 14) = 40;
            *(int32_t *)(hdr + 18) = (int32_t)td.Width; *(int32_t *)(hdr + 22) = (int32_t)td.Height;
            *(uint16_t *)(hdr + 26) = 1; *(uint16_t *)(hdr + 28) = 24; *(uint32_t *)(hdr + 34) = sz;
            fwrite(hdr, 1, 54, f);
            for (y = td.Height; y-- > 0;) {   /* bottom-up */
                const uint8_t *px = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                for (x = 0; x < td.Width; x++) { line[x * 3] = px[x * 4]; line[x * 3 + 1] = px[x * 4 + 1]; line[x * 3 + 2] = px[x * 4 + 2]; }
                fwrite(line, 1, row, f);
            }
            ok = 1;
        }
        if (f) fclose(f);
        free(line);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
    return ok;
}

/* Frame limiter (cvar avp2m_maxfps, 0 = off; read live). The stock engine runs uncapped and vsync
 * only caps at the refresh rate, which on 144-240 Hz monitors is still fast enough to upset the game's
 * movement code. Sleeps on a high-resolution waitable timer, then spins the last half millisecond. */
static void limit_frame_rate(void)
{
    static LARGE_INTEGER freq, next;
    static HANDLE timer;
    static int maxfps;
    static DWORD lastread;
    LARGE_INTEGER now;
    DWORD tick = GetTickCount();
    static DWORD fps_t0;
    static unsigned fps_n;
    fps_n++;
    if (tick - fps_t0 >= 10000) {   /* average frame rate, every 10 s */
        if (fps_t0) rlog("fps: %u (avp2m_maxfps %d, vsync %d)", fps_n * 1000u / (tick - fps_t0), maxfps, g_vsync);
        fps_t0 = tick; fps_n = 0;
    }
    if (tick - lastread > 500) {
        maxfps = cvar_int("avp2m_maxfps", 0);
        if (maxfps < 0 || maxfps > 1000) maxfps = 0;
        lastread = tick;
    }
    if (!maxfps) { next.QuadPart = 0; return; }
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    if (!timer) {
        timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    }
    QueryPerformanceCounter(&now);
    if (next.QuadPart && now.QuadPart < next.QuadPart) {
        LONGLONG left = next.QuadPart - now.QuadPart;
        LONGLONG ticks100ns = left * 10000000 / freq.QuadPart - 5000;   /* wake 0.5 ms early */
        if (timer && ticks100ns > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -ticks100ns;
            if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100);
        }
        do { QueryPerformanceCounter(&now); } while (now.QuadPart < next.QuadPart);
        next.QuadPart += freq.QuadPart / maxfps;
        if (now.QuadPart - next.QuadPart > freq.QuadPart / 10) next.QuadPart = now.QuadPart;   /* fell far behind: resync */
    } else {
        next.QuadPart = now.QuadPart + freq.QuadPart / maxfps;
    }
}

static void plain_log(const char *what);
static void plain_log(const char *what);
/* ------------------------------------------------------------------ */
/* Dev panel (avp2m_devkey, default 46: Delete): frees the mouse and shows sliders for the level's field of view
   and the first-person view models (their FOV and position). Values apply at once and are kept in
   avp2m_view.cfg in the game folder (read at start, written when the panel closes); delete that file to go back
   to the console settings (avp2m_fov, avp2m_vmfov, avp2m_vmx, avp2m_vmy, avp2m_vmz). While it is open the game
   gets no mouse motion or buttons (dinput_block.c), and its cursor recentring is switched off. */
#define DEV_ROWS 9
#define DEV_W 640
#define DEV_ROWH 54
#define DEV_TOP 50
#define DEV_H (DEV_TOP + DEV_ROWS * DEV_ROWH + 56)
static const char *const k_dev_label[DEV_ROWS] = {
    "World field of view", "View model field of view", "View model size", "View model left / right", "View model up / down",
    "View model forward / back", "Stretch the near end out", "Stretch reaches this far", "Weapon and hands to the screen's sides" };
static const float k_dev_min[DEV_ROWS] = { 60, -100, 50, -20, -20, -30, 0, 1, 0 };
static const float k_dev_max[DEV_ROWS] = { 160, 150, 200, 20, 20, 30, 400, 60, 100 };
static const float k_dev_step[DEV_ROWS] = { 1, 1, 1, 0.1f, 0.1f, 0.1f, 1, 0.5f, 1 };
static int g_dev_shows, g_dev_drag = -1, g_dev_dirty = 1, g_dev_hover = -1;
static float g_dev_s = 1.0f, g_dev_x = 24, g_dev_y = 24;
static ID3D11Texture2D *g_dev_tex;
static ID3D11ShaderResourceView *g_dev_srv;
static uint32_t g_dev_tw, g_dev_th;
static HDC g_dev_dc;
static HBITMAP g_dev_bmp;
static uint32_t *g_dev_px;
static HFONT g_dev_font, g_dev_bold;

static float dev_get(int i)
{
    switch (i) {
    case 0: return (float)g_view.fov;
    case 1: return (float)g_view.vmfov;
    case 2: return (float)g_view.vmsize;
    case 3: return g_view.vmx;
    case 4: return g_view.vmy;
    case 5: return g_view.vmz;
    case 6: return (float)g_view.vmstretch;
    case 7: return g_view.vmdepth;
    default: return (float)g_view.vmanchor;
    }
}
static void dev_set(int i, float v)
{
    if (v < k_dev_min[i]) v = k_dev_min[i];
    if (v > k_dev_max[i]) v = k_dev_max[i];
    v = floorf(v / k_dev_step[i] + 0.5f) * k_dev_step[i];
    if (v == dev_get(i)) return;
    switch (i) {
    case 0: g_view.fov = (int)v; break;
    case 1: g_view.vmfov = (int)v; break;
    case 2: g_view.vmsize = (int)v; break;
    case 3: g_view.vmx = v; break;
    case 4: g_view.vmy = v; break;
    case 5: g_view.vmz = v; break;
    case 6: g_view.vmstretch = (int)v; break;
    case 7: g_view.vmdepth = v; break;
    default: g_view.vmanchor = (int)v; break;
    }
    g_vm_pct = g_view.vmfov;
    g_dev_dirty = 1;
}

static void dev_release(void)
{
    SAFE_RELEASE(g_dev_srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(g_dev_tex, ID3D11Texture2D);
    if (g_dev_dc) DeleteDC(g_dev_dc);
    if (g_dev_bmp) DeleteObject(g_dev_bmp);
    if (g_dev_font) DeleteObject(g_dev_font);
    if (g_dev_bold) DeleteObject(g_dev_bold);
    g_dev_dc = NULL; g_dev_bmp = NULL; g_dev_font = g_dev_bold = NULL; g_dev_px = NULL;
    g_dev_tw = g_dev_th = 0;
}

static void dev_fill(int x0, int y0, int x1, int y1, COLORREF c)
{
    RECT r;
    HBRUSH b = CreateSolidBrush(c);
    r.left = x0; r.top = y0; r.right = x1; r.bottom = y1;
    FillRect(g_dev_dc, &r, b);
    DeleteObject(b);
}

static void dev_text(int x, int y, int w, int h, const char *t, COLORREF c, HFONT f, UINT fl)
{
    RECT r;
    r.left = x; r.top = y; r.right = x + w; r.bottom = y + h;
    SelectObject(g_dev_dc, f);
    SetTextColor(g_dev_dc, c);
    DrawTextA(g_dev_dc, t, -1, &r, fl | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}

/* draws the panel with GDI into a bitmap and uploads it */
static void dev_render(void)
{
    float S = g_dev_s;
    uint32_t w = (uint32_t)(DEV_W * S), h = (uint32_t)(DEV_H * S), i;
    int k;
#define P(v) ((int)((v) * S))
    if (w != g_dev_tw || h != g_dev_th || !g_dev_tex) {
        BITMAPINFO bi;
        D3D11_TEXTURE2D_DESC td;
        dev_release();
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = (LONG)w; bi.bmiHeader.biHeight = -(LONG)h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        g_dev_dc = CreateCompatibleDC(NULL);
        g_dev_bmp = CreateDIBSection(g_dev_dc, &bi, DIB_RGB_COLORS, (void **)&g_dev_px, NULL, 0);
        if (!g_dev_dc || !g_dev_bmp || !g_dev_px) { dev_release(); return; }
        SelectObject(g_dev_dc, g_dev_bmp);
        SetBkMode(g_dev_dc, TRANSPARENT);
        g_dev_font = CreateFontA(-P(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        g_dev_bold = CreateFontA(-P(17), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        memset(&td, 0, sizeof td);
        td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_dev_tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_dev_tex, NULL, &g_dev_srv))) { dev_release(); return; }
        g_dev_tw = w; g_dev_th = h;
    }
    dev_fill(0, 0, (int)w, (int)h, RGB(20, 22, 26));
    dev_fill(0, 0, (int)w, P(2), RGB(230, 140, 40));
    dev_text(P(16), P(8), P(400), P(30), "AVP2M view tuning", RGB(240, 240, 240), g_dev_bold, DT_LEFT);
    dev_text(P(300), P(8), P(DEV_W - 316), P(30), "Delete closes and saves", RGB(150, 150, 155), g_dev_font, DT_RIGHT);
    for (k = 0; k < DEV_ROWS; k++) {
        int top = P(DEV_TOP + k * DEV_ROWH), tx0 = P(16), tx1 = P(DEV_W - 16), ty = top + P(28);
        float v = dev_get(k), t = (v - k_dev_min[k]) / (k_dev_max[k] - k_dev_min[k]);
        char val[80];
        int kx = tx0 + (int)((tx1 - tx0) * t);
        COLORREF lc = (k == g_dev_drag || k == g_dev_hover) ? RGB(255, 255, 255) : RGB(205, 205, 210);
        if (k == 0) {
            float base = g_cur_yfov_game > 0.05f ? g_cur_yfov_game : 1.1781f;
            float ny = 2.0f * atanf(tanf(base * 0.5f) * v / 100.0f);
            float nx = 2.0f * atanf(tanf(ny * 0.5f) * (g_level_aspect > 0.1f ? g_level_aspect : 1.7778f));
            sprintf(val, "%d%%   (%d x %d degrees)", (int)v, (int)(nx * 57.2958f + 0.5f), (int)(ny * 57.2958f + 0.5f));
        } else if (k == 1) sprintf(val, "%d", (int)v);
        else if (k == 2 || k == 6 || k == 8) sprintf(val, "%d%%", (int)v);
        else sprintf(val, "%.1f", v);
        dev_text(tx0, top, P(360), P(24), k_dev_label[k], lc, g_dev_font, DT_LEFT);
        dev_text(tx1 - P(260), top, P(260), P(24), val, RGB(240, 200, 150), g_dev_font, DT_RIGHT);
        dev_fill(tx0, ty, tx1, ty + P(6), RGB(60, 62, 68));
        {   /* the default's mark */
            float d0 = k == 0 || k == 2 ? 100.0f : k == 8 ? 25.0f : k == 7 ? 15.0f : 0.0f;
            int dx = tx0 + (int)((tx1 - tx0) * (d0 - k_dev_min[k]) / (k_dev_max[k] - k_dev_min[k]));
            dev_fill(dx - P(1), ty - P(4), dx + P(1), ty + P(10), RGB(110, 112, 120));
        }
        dev_fill(tx0, ty, kx, ty + P(6), RGB(230, 140, 40));
        dev_fill(kx - P(6), ty - P(8), kx + P(6), ty + P(14), RGB(245, 245, 245));
    }
    {
        int by = P(DEV_H - 44);
        dev_fill(P(16), by, P(136), by + P(30), g_dev_hover == 100 ? RGB(80, 82, 90) : RGB(55, 57, 63));
        dev_text(P(16), by, P(120), P(30), "Reset", RGB(235, 235, 235), g_dev_font, DT_CENTER);
        dev_text(P(150), by, P(DEV_W - 166), P(30), "Drag a slider, or point at one and turn the wheel", RGB(150, 150, 155), g_dev_font, DT_RIGHT);
    }
    GdiFlush();
    for (i = 0; i < w * h; i++) g_dev_px[i] = (g_dev_px[i] & 0x00FFFFFFu) | 0xF0000000u;   /* GDI leaves alpha 0 */
    {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_dev_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            for (i = 0; i < h; i++) memcpy((uint8_t *)m.pData + i * m.RowPitch, g_dev_px + i * w, w * 4);
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_dev_tex, 0);
        }
    }
    g_dev_dirty = 0;
#undef P
}

static void dev_draw(void)
{
    float s = (float)g_bb_h / 1080.0f;
    if (s < 1.0f) s = 1.0f;
    if (s > 2.5f) s = 2.5f;
    if (s != g_dev_s) { g_dev_s = s; g_dev_dirty = 1; }
    g_dev_x = g_dev_y = 24.0f * s;
    if (g_dev_dirty || !g_dev_srv) dev_render();
    if (!g_dev_srv) return;
    flush_batch();
    bind_pipeline(g_bb_rtv, (float)g_bb_w, (float)g_bb_h, g_samp_point);
    push_quad(g_dev_srv, OPT2D_ALPHA, g_dev_x, g_dev_y, g_dev_x + g_dev_tw, g_dev_y + g_dev_th, 0, 0, 1, 1, 0xFFFFFFFFu);
    flush_batch();
}

/* window mouse messages while the panel is open (client pixels = back buffer pixels) */
static void dev_mouse(UINT m, int x, int y, int wheel)
{
    float S = g_dev_s, px = (x - g_dev_x) / S, py = (y - g_dev_y) / S;
    int row = -1, hov;
    if (px >= 0 && px < DEV_W && py >= DEV_TOP && py < DEV_TOP + DEV_ROWS * DEV_ROWH) row = (int)((py - DEV_TOP) / DEV_ROWH);
    hov = row;
    if (px >= 16 && px < 136 && py >= DEV_H - 44 && py < DEV_H - 14) hov = 100;
    if (hov != g_dev_hover) { g_dev_hover = hov; g_dev_dirty = 1; }
    if (m == WM_LBUTTONDOWN) {
        if (hov == 100) {
            g_view.fov = 100; g_view.vmfov = 0; g_view.vmsize = 100; g_view.vmx = -0.3f; g_view.vmy = g_view.vmz = 0;
            g_view.vmstretch = 0; g_view.vmdepth = 15; g_view.vmanchor = 25;
            g_vm_pct = 0; g_dev_dirty = 1;
            return;
        }
        if (row >= 0) { g_dev_drag = row; SetCapture(g_hwnd); }
    } else if (m == WM_LBUTTONUP) {
        if (g_dev_drag >= 0) ReleaseCapture();
        g_dev_drag = -1; g_dev_dirty = 1;
    } else if (m == WM_MOUSEWHEEL && row >= 0) {
        float st = k_dev_step[row] * (row >= 3 && row <= 5 ? 2 : 1);
        dev_set(row, dev_get(row) + (wheel > 0 ? st : -st));
    }
    if (g_dev_drag >= 0 && (m == WM_LBUTTONDOWN || m == WM_MOUSEMOVE)) {
        float t = (px - 16) / (float)(DEV_W - 32);
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        dev_set(g_dev_drag, k_dev_min[g_dev_drag] + t * (k_dev_max[g_dev_drag] - k_dev_min[g_dev_drag]));
    }
}

static void dev_toggle(void)
{
    g_dev_on = !g_dev_on;
    view_init();
    if (g_dev_on) {
        avp2m_dinput_block(1, plain_log);
        avp2m_mouse_hold(1, plain_log);
        avp2m_game_pause(1, plain_log);
        avp2m_cursor_set_free(1);
        while (ShowCursor(TRUE) < 0 && g_dev_shows < 50) g_dev_shows++;
        g_dev_dirty = 1;
        rlog("dev panel open");
    } else {
        avp2m_dinput_block(0, plain_log);
        avp2m_mouse_hold(0, plain_log);
        avp2m_game_pause(0, plain_log);
        avp2m_cursor_set_free(0);
        while (g_dev_shows > 0) { ShowCursor(FALSE); g_dev_shows--; }
        if (g_dev_drag >= 0) ReleaseCapture();
        g_dev_drag = -1;
        view_save();
    }
}

static void present_frame(void)
{
    uint32_t cw, ch;
    float sx, sy, s, dw, dh, x0, y0;
    float black[4] = { 0, 0, 0, 1 };
    avp2m_movement_frame();   /* frame time for the M-14 spark chance */
    ID3D11ShaderResourceView *none = NULL;

    prof_frame_start();
    prof_begin(PF_PRESENT);
    prof_gpu(PG_POST0);
    flush_batch();
    enforce_fullscreen_window();
    client_size(&cw, &ch);
    if (cw != g_bb_w || ch != g_bb_h) {
        release_backbuffer_view();
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
        IDXGISwapChain_ResizeBuffers(g_swap, 0, cw, ch, DXGI_FORMAT_UNKNOWN, 0);
        create_backbuffer_view();
    }

    {   /* target-marker points: the ones the game projected this frame, plus the frame before */
        static int32_t prev[32][2];
        static int nprev;
        int32_t cur[32][2];
        int nc = avp2m_screenpos_take(cur, 32), q;
        g_nmarks = 0;
        for (q = 0; q < nprev; q++) { g_marks[g_nmarks][0] = prev[q][0]; g_marks[g_nmarks][1] = prev[q][1]; g_nmarks++; }
        for (q = 0; q < nc; q++) { g_marks[g_nmarks][0] = cur[q][0]; g_marks[g_nmarks][1] = cur[q][1]; g_nmarks++; }
        memcpy(prev, cur, sizeof prev);
        nprev = nc;
    }
    if (g_scope_bars && g_xoff > 0) {   /* avp2m_scope43: black beside the 4:3 area under the scope, below the HUD */
        flush_batch();
        bind_pipeline_at(g_rt_rtv, 0, (float)g_tw, (float)g_h, g_samp_point);
        push_quad(g_white_srv, OPT2D_SOLID, 0, 0, (float)g_xoff, (float)g_h, 0, 0, 1, 1, 0xFF000000u);
        push_quad(g_white_srv, OPT2D_SOLID, (float)(g_xoff + g_w), 0, (float)g_tw, (float)g_h, 0, 0, 1, 1, 0xFF000000u);
        flush_batch();
    }
    g_scope_bars = 0;
    flush_hud();
    g_hud_frame = 0;
    {   /* the splash is drawn over the whole screen, not on the menus' 640x480 page */
        static int was;
        if (g_splash_frame != was) { rlog("present: launch splash %s", g_splash_frame ? "shown whole (no menu zoom)" : "done"); was = g_splash_frame; }
    }
    {
        static DWORD zl;
        DWORD nowz = GetTickCount();
        if (g_menu_zoom < 0 || nowz - zl > 2000) { g_menu_zoom = cvar_int("avp2m_menuzoom", 1); zl = nowz; }
    }
    if (g_menu_zoom && !g_level_frame && !g_splash_frame && g_w >= 960 && g_h >= 720) {
        /* Menus and loading screens: the game (and the master server patches) draws them as a 640x480 page in
           the middle of any larger resolution. Scale that page to the window height, like a 640x480 game. */
        float mx = (float)((g_w - 640) / 2), my = (float)((g_h - 480) / 2);
        sx = (float)g_bb_w / 640.0f;
        sy = (float)g_bb_h / 480.0f;
        s = sx < sy ? sx : sy;
        dw = 640.0f * s;
        dh = 480.0f * s;
        x0 = ((float)g_bb_w - dw) * 0.5f;
        y0 = ((float)g_bb_h - dh) * 0.5f;
        g_disp_x0 = x0 - mx * s;
        g_disp_y0 = y0 - my * s;
        g_disp_s = s;
        bind_pipeline(g_bb_rtv, (float)g_bb_w, (float)g_bb_h, g_samp_linear);
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_bb_rtv, black);
        if (g_pg_on)   /* the page drawn at this scale already */
            push_quad(g_rt_srv, OPT2D_SOLID, x0, y0, x0 + dw, y0 + dh, 0, 0, 1, 1, 0xFFFFFFFFu);
        else
            push_quad(g_rt_srv, OPT2D_SOLID, x0, y0, x0 + dw, y0 + dh,
                      ((float)g_xoff + mx) / (float)g_tw, my / (float)g_h,
                      ((float)g_xoff + mx + 640.0f) / (float)g_tw, (my + 480.0f) / (float)g_h, 0xFFFFFFFFu);
    } else {
    /* Scale the game image to the window, preserving aspect ratio. */
    sx = (float)g_bb_w / (float)g_tw;
    sy = (float)g_bb_h / (float)g_h;
    s = sx < sy ? sx : sy;
    dw = g_tw * s;
    dh = g_h * s;
    x0 = ((float)g_bb_w - dw) * 0.5f;
    g_disp_x0 = x0 + g_xoff * s;   /* where game pixel 0 lands in the window (for cursor mapping) */
    g_disp_s = s;
    y0 = ((float)g_bb_h - dh) * 0.5f;
    g_disp_y0 = y0;

    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_bb_rtv, black);
    {   /* AMD FSR 1 (fsr.c): avp2m_fsr upscales with EASU when the window is larger than the game picture,
           avp2m_sharpen (percent) sharpens with RCAS; read every 2 s */
        static DWORD fl;
        static int fsr = -1, sharpen;
        DWORD nowf = GetTickCount();
        if (fsr < 0 || nowf - fl > 2000) { fsr = cvar_int("avp2m_fsr", 0); sharpen = cvar_int("avp2m_sharpen", 0); fl = nowf; }
        if (fsr || sharpen > 0) flush_batch();   /* whatever is queued for the game target first */
        if ((fsr || sharpen > 0) &&
            avp2m_fsr_present(g_dev, g_ctx, g_rt_srv, g_tw, g_h, g_samp_linear, g_bb_rtv, x0, y0, dw, dh, fsr, sharpen, plain_log)) {
            bind_pipeline(g_bb_rtv, (float)g_bb_w, (float)g_bb_h, g_samp_linear);   /* the 2D state, for what follows */
        } else {
            bind_pipeline(g_bb_rtv, (float)g_bb_w, (float)g_bb_h,
                          (s == 1.0f) ? g_samp_point : g_samp_linear);
            push_quad(g_rt_srv, OPT2D_SOLID, x0, y0, x0 + dw, y0 + dh, 0, 0, 1, 1, 0xFFFFFFFFu);
        }
    }
    }
    {   /* next frame on the menu page at screen resolution while menus show (avp2m_menuss, read every 2 s) */
        static DWORD ml;
        static int mss = -1;
        DWORD nowm = GetTickCount();
        int menu = g_menu_zoom && !g_level_frame && !g_splash_frame && g_w >= 960 && g_h >= 720;
        if (mss < 0 || nowm - ml > 2000) { mss = cvar_int("avp2m_menuss", 1); ml = nowm; }
        g_hdr_scene_frame = g_level_frame;   /* the HDR output pass below still needs it */
        g_level_frame = 0;
        g_splash_frame = 0;
        flush_batch();
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
        pg_select(menu && mss && g_bb_h >= 600);
    }

    {   /* avp2m_devkey (virtual-key code, default 46: Delete; 0 disables) opens and closes the dev panel */
        static int vkey = -1, vheld;
        static DWORD lastv;
        DWORD now = GetTickCount();
        if (vkey < 0 || now - lastv > 2000) { vkey = cvar_int("avp2m_devkey", 46); lastv = now; }
        if (vkey > 0 && vkey < 256 && g_hwnd && GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(vkey) & 0x8000)) {
            if (!vheld) { vheld = 1; dev_toggle(); }
        } else vheld = 0;
        if (g_dev_on && g_hwnd && GetForegroundWindow() != g_hwnd) dev_toggle();   /* alt-tabbed away: give the mouse back */
    }
    {   /* avp2m_normalskey (virtual-key code, default 219: [ ; 0 disables) turns the
           normal maps off and on, to compare */
        static int nkey = -1, nheld;
        static DWORD lastn;
        DWORD now = GetTickCount();
        if (nkey < 0 || now - lastn > 2000) { nkey = cvar_int("avp2m_normalskey", 219); lastn = now; }
        if (nkey > 0 && nkey < 256 && g_hwnd && GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(nkey) & 0x8000)) {
            if (!nheld) { nheld = 1; g_normals_off = !g_normals_off; rlog("normal maps %s (avp2m_normalskey)", g_normals_off ? "off" : "on"); }
        } else nheld = 0;
    }
    {   /* avp2m_displacekey (virtual-key code, default 220: \\ ; 0 disables) turns displacement off and on */
        static int dkey = -1, dheld;
        static DWORD lastd;
        DWORD now = GetTickCount();
        if (dkey < 0 || now - lastd > 2000) { dkey = cvar_int("avp2m_displacekey", 220); lastd = now; }
        if (dkey > 0 && dkey < 256 && g_hwnd && GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(dkey) & 0x8000)) {
            if (!dheld) { dheld = 1; g_displace_off = !g_displace_off; rlog("displacement %s (avp2m_displacekey)", g_displace_off ? "off" : "on"); }
        } else dheld = 0;
    }
    {   /* avp2m_smoothkey (virtual-key code, default 221: ] ; 0 disables) turns model smoothing off and on */
        static int skey = -1, sheld;
        static DWORD lasts;
        DWORD now = GetTickCount();
        if (skey < 0 || now - lasts > 2000) { skey = cvar_int("avp2m_smoothkey", 221); lasts = now; }
        if (skey > 0 && skey < 256 && g_hwnd && GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(skey) & 0x8000)) {
            if (!sheld) { sheld = 1; g_smooth_off = !g_smooth_off; rlog("model smoothing %s (avp2m_smoothkey)", g_smooth_off ? "off" : "on"); }
        } else sheld = 0;
    }
    {   /* Burst screenshots for bug reports: hold avp2m_burstkey (virtual-key code, default the 0 key = 48) while
           the game window has focus; saves the game image every avp2m_burstms (100) ms to avp2m_burst\\,
           numbered across the session, up to avp2m_burstmax (600) images. 0 disables. */
        static DWORD lastb, lastcfg;
        static int key = -1, ms = 100, maxb = 600, nb, held, burstno;
        DWORD now = GetTickCount();
        if (key < 0 || now - lastcfg > 2000) {
            key = cvar_int("avp2m_burstkey", 48);
            ms = cvar_int("avp2m_burstms", 100);
            maxb = cvar_int("avp2m_burstmax", 600);
            if (ms < 16) ms = 16;
            if (maxb > 9999) maxb = 9999;
            lastcfg = now;
        }
        if (key > 0 && key < 256 && g_hwnd && GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(key) & 0x8000)) {
            if (!held) {
                uint32_t q, cnt[16];
                held = 1; burstno++; rlog("burst %d started", burstno); lastb = now - (DWORD)ms;
                memset(cnt, 0, sizeof cnt);
                for (q = 0; q < g_nvis_objs; q++) if (readable(g_vis_objs[q], 0xC0)) cnt[g_vis_objs[q][OBJ_TYPE] & 15]++;
                rlog("burst objects: %lu visible: models %lu world models %lu sprites %lu lights %lu particles %lu polygrids %lu lines %lu canvases %lu",
                     (unsigned long)g_nvis_objs, (unsigned long)cnt[1], (unsigned long)cnt[2], (unsigned long)cnt[3], (unsigned long)cnt[4],
                     (unsigned long)cnt[6], (unsigned long)cnt[7], (unsigned long)cnt[8], (unsigned long)cnt[10]);
                g_burst_dump = 1;
                g_sky_step = cvar_int("avp2m_skydiag", 0) ? 0 : -1;
            }
            if (nb < maxb && now - lastb >= (DWORD)ms) {
                char path[96];
                CreateDirectoryA("avp2m_burst", NULL);
                sprintf(path, "avp2m_burst\\b%02d_%04d.bmp", burstno % 100, nb);
                if (save_texture_bmp(g_rt_tex, path)) {
                    rlog("burst screenshot %s", path);
                    if (g_sky_step >= 0) {
                        if (g_sky_drawn >= 0) rlog("sky diag: this image shows sky object %d alone", g_sky_drawn);
                        else rlog("sky diag: this image shows the whole sky");
                        g_sky_step++;
                    }
                }
                nb++;
                lastb = now;
            }
        } else if (held) {
            held = 0;
            g_sky_step = -1;
            rlog("burst %d stopped (%d images so far)", burstno, nb);
        }
    }
    {   /* avp2m_shotevery N: save the game image every N seconds (unattended test runs), up to avp2m_shotmax
           (20); avp2m_shotms overrides the interval in milliseconds, avp2m_shotdelay waits N seconds first */
        static DWORD t0, tstart, lastread;
        static int every_ms, n, maxn = 20, delay;
        DWORD now = GetTickCount();
        if (now - lastread > 1000) {
            int ms = cvar_int("avp2m_shotms", 0);
            every_ms = ms > 0 ? ms : cvar_int("avp2m_shotevery", 0) * 1000;
            maxn = cvar_int("avp2m_shotmax", 20);
            if (maxn > 999) maxn = 999;
            delay = cvar_int("avp2m_shotdelay", 0);
            lastread = now;
            if (!t0) t0 = tstart = now;
        }
        if (every_ms > 0 && n < maxn && now - tstart >= (DWORD)delay * 1000u && now - t0 >= (DWORD)every_ms) {
            char path[96];
            const char *dir = cvar_string("avp2m_shotdir");
            if (!dir || !*dir || strlen(dir) > 40 || strpbrk(dir, ":\\/.")) dir = "avp2m_shots";   /* a plain folder name only */
            CreateDirectoryA(dir, NULL);
            sprintf(path, "%s\\shot_%03d.bmp", dir, n);
            if (save_texture_bmp(g_rt_tex, path)) rlog("screenshot %s (%lux%lu)", path, (unsigned long)g_tw, (unsigned long)g_h);
            n++;
            t0 = now;
        }
    }
    if (g_dev_on) dev_draw();
    if (g_hdr_out && g_bb_real_rtv && g_sdr_srv && g_ps_hdrout && g_vs_fs && g_cb_hdr) {
        static int pw = -1, peak;
        static DWORD hl;
        D3D11_MAPPED_SUBRESOURCE hm;
        D3D11_VIEWPORT vpo;
        ID3D11ShaderResourceView *srv2[2], *none2[2] = { NULL, NULL };
        DWORD nowh = GetTickCount();
        float bf2[4] = { 0, 0, 0, 0 };
        if (pw < 0 || nowh - hl > 2000) {
            pw = cvar_int("avp2m_paperwhite", 0); if (pw <= 0) pw = g_sdr_white_nits > 0 ? g_sdr_white_nits : 200;
            peak = cvar_int("avp2m_peaknits", 1000); hl = nowh;
            if (pw < 80) pw = 80; if (pw > 1000) pw = 1000; if (peak < pw) peak = pw; if (peak > 10000) peak = 10000;
        }
        flush_batch();
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb_hdr, 0, D3D11_MAP_WRITE_DISCARD, 0, &hm))) {
            float *h = (float *)hm.pData;
            int scene = g_xs_valid && g_xs_srv && g_hdr_scene_frame && dw > 0 && dh > 0;
            h[0] = (float)pw; h[1] = (float)peak; h[2] = scene ? 1.0f : 0.0f; h[3] = 0;
            h[4] = scene ? x0 / (float)g_bb_w : 0; h[5] = scene ? y0 / (float)g_bb_h : 0;
            h[6] = scene ? (float)g_bb_w / dw : 1; h[7] = scene ? (float)g_bb_h / dh : 1;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb_hdr, 0);
        }
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_bb_real_rtv, NULL);
        vpo.TopLeftX = vpo.TopLeftY = 0; vpo.Width = (float)g_bb_w; vpo.Height = (float)g_bb_h; vpo.MinDepth = 0; vpo.MaxDepth = 1;
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vpo);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_ds_off, 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend[OPT2D_SOLID], bf2, 0xFFFFFFFFu);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs_fs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_hdrout, NULL, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 1, 1, &g_cb_hdr);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 1, 1, &g_samp_linear);
        srv2[0] = g_sdr_srv; srv2[1] = g_xs_srv;
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 2, srv2);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 2, none2);
        if (g_xs_valid && g_xs_rtv) {
            float zero[4] = { 0, 0, 0, 0 };
            ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_xs_rtv, zero);
        }
        g_xs_valid = 0;
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_bb_rtv, NULL);
    }
    limit_frame_rate();
    prof_begin(PF_SWAP);
    prof_frame_end();   /* GPU end mark and readback before Present */
    IDXGISwapChain_Present(g_swap, g_vsync ? 1 : 0, 0);
    prof_end(PF_SWAP);
    prof_end(PF_PRESENT);
    g_batch_srv = NULL;
    begin_game_pass();
}

uint32_t g_frame_no;

/* Cursor calls from the game assume the window is the game's display mode. When the image is scaled
 * (borderless fullscreen), map game-pixel rectangles and points to where the image is shown. */
static void cursor_log(const char *line) { rlog("%s", line); }
static void cursor_map(void *user, int kind, long *d)
{
    POINT o = { 0, 0 };
    float s = g_disp_s;
    (void)user;
    if (!g_hwnd || !(s > 0) || (s == 1.0f && g_disp_x0 == 0 && g_disp_y0 == 0)) return;
    ClientToScreen(g_hwnd, &o);
    if (kind == CURSOR_MAP_RECT) {
        long w = d[2] - d[0], h = d[3] - d[1];
        /* only a game-mode-sized rectangle at the window origin (what the engine passes) */
        if (d[0] != o.x || d[1] != o.y || w != (long)g_w || h != (long)g_h) return;
        d[0] = o.x + (long)g_disp_x0;
        d[1] = o.y + (long)g_disp_y0;
        d[2] = o.x + (long)(g_disp_x0 + g_w * s);
        d[3] = o.y + (long)(g_disp_y0 + g_h * s);
    } else if (kind == CURSOR_UNMAP_POINT) {
        long gx = (long)(((float)(d[0] - o.x) - g_disp_x0) / s), gy = (long)(((float)(d[1] - o.y) - g_disp_y0) / s);
        if (gx < 0) gx = 0;
        if (gy < 0) gy = 0;
        if (gx > (long)g_w - 1) gx = (long)g_w - 1;
        if (gy > (long)g_h - 1) gy = (long)g_h - 1;
        d[0] = o.x + gx;
        d[1] = o.y + gy;
    } else {
        long gx = d[0] - o.x, gy = d[1] - o.y;
        if (gx < 0 || gy < 0 || gx > (long)g_w || gy > (long)g_h) return;
        d[0] = o.x + (long)(g_disp_x0 + gx * s);
        d[1] = o.y + (long)(g_disp_y0 + gy * s);
    }
}

/* Mouse messages carry client coordinates of the real window, but the game's menus (cshell.dll's own
 * window hook) expect game pixels. cshell subclasses the window after we do, so a small procedure is
 * put on top of the chain whenever something else is on top, and maps the coordinates before anyone
 * sees them. Each instance needs its own "previous procedure", hence a few identical thunks; a nested
 * instance (when cshell hooked over an earlier one) passes messages through untouched. The module is
 * pinned (never unloaded), so a procedure left inside the chain can't point at freed code. */
static int g_mouse_in;
static int g_mouse_map_on = -1;
static int map_mouse_lparam(LPARAM *l)
{
    long p[2];
    POINT o = { 0, 0 };
    if (!g_hwnd || !(g_disp_s > 0) || (g_disp_s == 1.0f && g_disp_x0 == 0 && g_disp_y0 == 0)) return 0;
    ClientToScreen(g_hwnd, &o);
    p[0] = o.x + (short)LOWORD(*l);
    p[1] = o.y + (short)HIWORD(*l);
    cursor_map(NULL, CURSOR_UNMAP_POINT, p);
    *l = MAKELPARAM((WORD)(short)(p[0] - o.x), (WORD)(short)(p[1] - o.y));
    return 1;
}
#define MOUSE_THUNKS 4
static WNDPROC g_mouse_old[MOUSE_THUNKS];
static int g_mouse_n;
static LRESULT mouse_proc(int k, HWND h, UINT m, WPARAM w, LPARAM l)
{
    LRESULT r;
    int outer = !g_mouse_in;
    if (outer && g_mouse_map_on > 0 && h == g_hwnd && m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && m != WM_MOUSEWHEEL
        && m != 0x020E /* WM_MOUSEHWHEEL: screen coordinates */) {
        static int nlog;
        LPARAM l0 = l;
        if (map_mouse_lparam(&l) && m != WM_MOUSEMOVE && nlog < 24) {
            nlog++;
            rlog("mouse: msg %04x at %d,%d -> game %d,%d", m, (short)LOWORD(l0), (short)HIWORD(l0), (short)LOWORD(l), (short)HIWORD(l));
        }
    }
    if (outer && g_dev_on && h == g_hwnd) {   /* the dev panel has the mouse: the game sees none of it */
        if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT) { SetCursor(LoadCursor(NULL, IDC_ARROW)); return TRUE; }
        if (m == 0x00FF) {   /* WM_INPUT: AVP2's 2018 community client (AVP2P5.REZ) turns the view by raw mouse input */
            static int nraw;
            if (nraw++ == 0) rlog("dev panel: raw mouse input held back from the game");
            return DefWindowProcA(h, m, w, l);
        }
        if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) {
            POINT pt;
            pt.x = (short)LOWORD(l); pt.y = (short)HIWORD(l);
            if (m == WM_MOUSEWHEEL || m == 0x020E) ScreenToClient(h, &pt);
            dev_mouse(m, pt.x, pt.y, m == WM_MOUSEWHEEL ? (short)HIWORD(w) : 0);
            return 0;
        }
    }
    if (outer && m == WM_SETCURSOR && h == g_hwnd && LOWORD(l) == HTCLIENT && !avp2m_game_cursor_started()) {
        /* splash screen and intro movies: the engine recentres the cursor every frame and the game has not
           shown a cursor yet; stock's exclusive fullscreen shows none, so hide the arrow stuck in the middle */
        SetCursor(NULL);
        return TRUE;
    }
    g_mouse_in++;
    r = CallWindowProcA(g_mouse_old[k], h, m, w, l);
    g_mouse_in--;
    return r;
}
static LRESULT CALLBACK mouse_wndproc0(HWND h, UINT m, WPARAM w, LPARAM l) { return mouse_proc(0, h, m, w, l); }
static LRESULT CALLBACK mouse_wndproc1(HWND h, UINT m, WPARAM w, LPARAM l) { return mouse_proc(1, h, m, w, l); }
static LRESULT CALLBACK mouse_wndproc2(HWND h, UINT m, WPARAM w, LPARAM l) { return mouse_proc(2, h, m, w, l); }
static LRESULT CALLBACK mouse_wndproc3(HWND h, UINT m, WPARAM w, LPARAM l) { return mouse_proc(3, h, m, w, l); }
static WNDPROC const g_mouse_thunk[MOUSE_THUNKS] = { mouse_wndproc0, mouse_wndproc1, mouse_wndproc2, mouse_wndproc3 };
static void ensure_mouse_front(void)
{
    WNDPROC cur;
    int k;
    if (g_mouse_map_on < 0) {
        HMODULE self;
        g_mouse_map_on = cvar_int("avp2m_mousemap", 1) != 0;
        if (g_mouse_map_on)   /* pin: our window procedures may stay in the chain after Term */
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               (LPCSTR)(void *)ensure_mouse_front, &self);
    }
    if (!g_mouse_map_on || !g_hwnd || !IsWindow(g_hwnd)) return;
    cur = (WNDPROC)GetWindowLongPtrA(g_hwnd, GWLP_WNDPROC);
    for (k = 0; k < g_mouse_n; k++) if (cur == g_mouse_thunk[k]) return;   /* already on top */
    if (g_mouse_n >= MOUSE_THUNKS) return;
    k = g_mouse_n++;
    g_mouse_old[k] = (WNDPROC)SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_mouse_thunk[k]);
    rlog("mouse: coordinate mapper %d on top of window procedure %p", k, (void *)g_mouse_old[k]);
}

static void timing_log(const char *what) { rlog("timing fix applied: %s", what); }
static void plain_log(const char *what) { rlog("%s", what); }

/* Diagnostics (cvar avp2m_dumpcshell 1): the loaded cshell.dll's image written once to
   avp2m_cshell_image.bin in the game folder, addresses as in memory (offset = RVA), for finding crashes
   in game code that isn't on disk as a plain file (it is unpacked from a .rez to the temp folder). */
static void ph_mode_list_fix(void);
static void sp_frame_cap_fix(void);
static void dump_cshell_image(void)
{
    static HMODULE done;
    HMODULE m;
    uint8_t *b;
    DWORD size, i, w;
    HANDLE f;
    if (!cvar_int("avp2m_dumpcshell", 0)) return;
    m = GetModuleHandleA("cshell.dll");
    if (!m || m == done) return;
    done = m;
    b = (uint8_t *)m;
    size = ((IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew))->OptionalHeader.SizeOfImage;
    f = CreateFileA("avp2m_cshell_image.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    for (i = 0; i < size; i += 4096) {
        static const uint8_t zero[4096];
        const void *src = readable(b + i, 4096) ? (const void *)(b + i) : (const void *)zero;
        WriteFile(f, src, 4096, &w, NULL);
    }
    CloseHandle(f);
    rlog("cshell.dll image at %p, %lu bytes, written to avp2m_cshell_image.bin (avp2m_dumpcshell)", (void *)b, (unsigned long)size);
}

static void __cdecl r_swap_buffers(uint32_t flags)
{
    (void)flags;
    g_frame_no++;
    {   /* fixes for original game-module bugs (src/compat/game_fixes.c); cvar avp2m_gamefixes 0 disables */
        const char *fname; void *fwhere;
        static int checked;
        if (!checked) {
            checked = 1;
            if (cvar_int("avp2m_gamefixes", 1)) avp2m_start_game_fix_watcher();
            else rlog("game fixes disabled (avp2m_gamefixes 0)");
        }
        if (avp2m_game_fix_news(&fname, &fwhere)) rlog("game fix applied at %p: %s", fwhere, fname);
    }
    {   /* frame-rate fixes for the engine (src/compat/timing_fixes.c); cvar avp2m_worldtick 0 turns the
           server tick gate off (read every second) */
        static int installed;
        static DWORD tlast;
        DWORD tnow = GetTickCount();
        if (!installed) {
            installed = 1;
            if (!avp2m_install_timing_fixes(timing_log)) rlog("timing fixes: none applied (not the AVP2 1.0.9.6 or Primal Hunt lithtech.exe)");
        }
        if (tnow - tlast > 1000) {
            static int tlog;
            unsigned long tk, sk;
            tlast = tnow;
            avp2m_timing_fix_enable(cvar_int("avp2m_worldtick", 1));
            avp2m_timing_fix_options(cvar_int("avp2m_animms", 1), cvar_int("avp2m_qpcclock", 1));
            avp2m_timing_fix_stats(&tk, &sk);
            if (tlog < 6 && tk + sk > 0) { tlog++; rlog("world ticks: %lu ran, %lu network-only calls", tk, sk); }
        }
    }
    {   /* cursor call hooks (src/compat/cursor_hooks.c); cshell.dll loads late, so look again every second */
        static DWORD last;
        static int on = -1;
        DWORD now = GetTickCount();
        if (on < 0) {
            on = cvar_int("avp2m_cursorhooks", 1) != 0;
            if (on) avp2m_cursor_hooks_init(cursor_log, cursor_map, NULL);
        }
        if (now - last > 1000) { if (on) avp2m_hook_cursor_apis(); avp2m_screenpos_install(plain_log); avp2m_hook_game_clock(plain_log); avp2m_movement_fix(cvar_int("avp2m_movefix", 0), plain_log); avp2m_mouse_fix(cvar_int("avp2m_mousefix", 0), cvar_int("avp2m_mousegain", 200), plain_log); avp2m_host_safety(cvar_int("avp2m_hostsafety", 0), plain_log); avp2m_ph_fixes(cvar_int("avp2m_phfixes", 0), plain_log); avp2m_browser_safety(cvar_int("avp2m_browsersafety", 0), plain_log); avp2m_unified_menu(cvar_int("avp2m_unified", 0), plain_log); ensure_mouse_front(); dump_cshell_image(); ph_mode_list_fix(); sp_frame_cap_fix(); last = now; }
    }
    {   /* automated test runs: avp2m_quitafter N closes the game N seconds after the first frame */
        static DWORD t0;
        static int secs = -1, closing;
        DWORD now = GetTickCount();
        if (secs < 0) { secs = cvar_int("avp2m_quitafter", 0); t0 = now; }
        if (secs > 0 && !closing && now - t0 > (DWORD)secs * 1000u) {
            rlog("avp2m_quitafter %d: closing the game", secs);
            closing = 1;
            PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
        } else if (closing && now - t0 > (DWORD)secs * 1000u + 8000u) {
            rlog("avp2m_quitafter: still running, exiting");
            ExitProcess(0);
        }
    }
    if (g_ctx && g_swap) present_frame();
}

static int __cdecl r_get_info_flags(void) { return 0; }

static void __cdecl r_get_screen_format(void *pformat)
{
    typedef void (__attribute__((thiscall)) *PFN_PFInit)(void *self, int type,
                                                         uint32_t a, uint32_t r, uint32_t g, uint32_t b);
    void **vtbl;
    if (!pformat) return;
    vtbl = *(void ***)pformat;
    ((PFN_PFInit)vtbl[0])(pformat, PFORMAT_BPP_32, 0, 0x00FF0000u, 0x0000FF00u, 0x000000FFu);
}

static void *__cdecl r_create_surface(int w, int h)
{
    Surface *s;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return NULL;
    s = (Surface *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->w = (uint32_t)w;
    s->h = (uint32_t)h;
    s->pitch = (uint32_t)w * 4;
    s->pixels = (uint8_t *)calloc((size_t)s->pitch, (size_t)h);
    if (!s->pixels) { free(s); return NULL; }
    s->dirty = 1;
    s->opt_key = COLORKEY_NONE;
    if (!g_surfaces.next) { g_surfaces.next = g_surfaces.prev = &g_surfaces; }
    s->next = g_surfaces.next;
    s->prev = &g_surfaces;
    g_surfaces.next->prev = s;
    g_surfaces.next = s;
    return s;
}

static void __cdecl r_delete_surface(Surface *s)
{
    if (!s) return;
    flush_hud();
    if (g_batch_srv && g_batch_srv == s->srv) {
        flush_batch();
        g_batch_srv = NULL;
    }
    s->prev->next = s->next;
    s->next->prev = s->prev;
    SAFE_RELEASE(s->srv, ID3D11ShaderResourceView);
    SAFE_RELEASE(s->tex, ID3D11Texture2D);
    free(s->pixels);
    free(s);
}

static void __cdecl r_get_surface_info(Surface *s, uint32_t *w, uint32_t *h, int32_t *pitch)
{
    if (!s) return;
    if (w) *w = s->w;
    if (h) *h = s->h;
    if (pitch) *pitch = (int32_t)s->pitch;
}

static void *__cdecl r_lock_surface(Surface *s)        { return s ? s->pixels : NULL; }
static void __cdecl r_unlock_surface(Surface *s)       { if (s) s->dirty = 1; }

static int __cdecl r_optimize_surface(Surface *s, uint32_t key)
{
    if (!s) return 0;
    s->opt_key = key;
    return 1;
}
static void __cdecl r_unoptimize_surface(Surface *s)   { (void)s; }

static void __cdecl r_blit_to_screen(BlitRequest *req)
{
    Surface *s;
    uint32_t key, rgba;
    int blend, optimized;
    const LTRect *sr, *dr;
    float u0, v0, u1, v1;

    if (!g_ctx || !req || !(s = (Surface *)req->surface) || !req->src || !req->dst) return;
    optimized = g_in3d && g_in_opt2d;

    if (optimized) {
        /* Optimized path: the request's key always applies (-1 = opaque);
         * modulated by the optimized-2D color and the request alpha. */
        float a = req->alpha;
        uint32_t ab;
        key = req->color_key;
        blend = g_opt_blend;
        if (a < 0) a = 0;
        if (a > 1) a = 1;
        ab = (uint32_t)(a * 255.0f + 0.5f);
        /* g_opt_color is A8R8G8B8; vertex color is R8G8B8A8 (bytes R,G,B,A) */
        rgba = ((g_opt_color >> 16) & 0xFFu) | (g_opt_color & 0xFF00u) |
               ((g_opt_color & 0xFFu) << 16) | (ab << 24);
        if (blend == OPT2D_SOLID && key != COLORKEY_NONE) blend = OPT2D_ALPHA;
    } else {
        key = (req->flags & BLIT_FLAG_COLORKEY) ? req->color_key : COLORKEY_NONE;
        blend = (key != COLORKEY_NONE) ? OPT2D_ALPHA : OPT2D_SOLID;
        rgba = 0xFFFFFFFFu;
    }

    if (s->dirty || !s->tex || s->tex_key != key) {
        flush_batch();
        if (!upload_surface(s, key)) return;
    }

    sr = req->src;
    dr = req->dst;
    {   /* the launch splash (Interface\\splash.pcx, 640x480) is scaled over the whole screen before the game
           shows its menus: keep its 4:3 shape on a wide screen instead of stretching it */
        static LTRect pb;
        long sw = sr->right - sr->left, sh = sr->bottom - sr->top;
        if (cvar_int("avp2m_pillarsplash", 1) && !avp2m_game_cursor_started() && sw > 0 && sh > 0 &&
            dr->left == 0 && dr->top == 0 && dr->right == (long)g_w && dr->bottom == (long)g_h &&
            (float)sw / (float)sh < 1.4f && (float)g_w / (float)g_h > (float)sw / (float)sh + 0.05f) {
            long w = (long)((float)g_h * (float)sw / (float)sh + 0.5f);
            pb.left = ((long)g_w - w) / 2; pb.right = pb.left + w; pb.top = 0; pb.bottom = (long)g_h;
            dr = &pb;
            g_splash_frame = 1;
            if (g_white_srv && !(g_hud_frame && g_nhud < MAX_HUD_QUADS)) {   /* black bars, whatever was on screen */
                push_quad(g_white_srv, OPT2D_SOLID, 0, 0, (float)pb.left, (float)g_h, 0, 0, 1, 1, 0xFF000000u);
                push_quad(g_white_srv, OPT2D_SOLID, (float)pb.right, 0, (float)g_w, (float)g_h, 0, 0, 1, 1, 0xFF000000u);
            }
        }
    }
    u0 = (float)sr->left / (float)s->w;
    v0 = (float)sr->top / (float)s->h;
    u1 = (float)sr->right / (float)s->w;
    v1 = (float)sr->bottom / (float)s->h;
    if (g_hud_frame && g_nhud < MAX_HUD_QUADS) {
        HudQuad *q = &g_hud[g_nhud++];
        q->srv = s->srv; q->blend = blend;
        if (q->srv) ID3D11ShaderResourceView_AddRef(q->srv);   /* the surface may be re-uploaded before the HUD is drawn */
        q->x0 = (float)dr->left; q->y0 = (float)dr->top; q->x1 = (float)dr->right; q->y1 = (float)dr->bottom;
        q->u0 = u0; q->v0 = v0; q->u1 = u1; q->v1 = v1; q->rgba = rgba;
        return;
    }
    push_quad(s->srv, blend, (float)dr->left, (float)dr->top, (float)dr->right, (float)dr->bottom,
              u0, v0, u1, v1, rgba);
}

/* Not used in normal play yet: safe no-ops. */
static int  __cdecl r_bind_texture(void *tex, int changed)
{
    RTexture *rt;
    if (!g_dev || !tex) return 0;
    rt = get_texture(tex);
    if (rt && changed) {            /* texture contents changed: rebuild */
        release_texture(rt);
        rt = create_texture(tex);
    }
    return rt != NULL;
}
static void __cdecl r_unbind_texture(void *tex)
{
    RTexture *rt;
    if (!readable(tex, 0x10)) return;
    rt = (RTexture *)(uintptr_t)RD32(tex, 0x0C);
    for (RTexture *t = g_textures; t; t = t->next)
        if (t == rt) { release_texture(rt); return; }
}
static int  __cdecl r_load_world_data(void *p)               { (void)p; return 1; }
static void *__cdecl r_create_context(void *init)
{
    RenderContext *rc = (RenderContext *)calloc(1, sizeof *rc);
    if (!rc) return NULL;
    rc->world = readable(init, 4) ? (void *)(uintptr_t)RD32(init, 0) : NULL;
    g_cur_ctx = rc;
    rlog("CreateContext: world %p", rc->world);
    return rc;
}
static void __cdecl r_delete_context(void *ctx)
{
    RenderContext *rc = (RenderContext *)ctx;
    if (!rc) return;
    if (rc == g_cur_ctx) g_cur_ctx = NULL;
    if (rc->vb) ID3D11Buffer_Release(rc->vb);
    lm_release(rc);
    if (rc->cvb) ID3D11Buffer_Release(rc->cvb);
    free(rc->vcol);
    free(rc->cpuv);
    free(rc->pvs_polys);
    free(rc->pvs_stamp);
    free(rc->tri_pvs);
    free(rc->ibcpu);
    SAFE_RELEASE(rc->ib, ID3D11Buffer);
    free(rc->dlm); free(rc->dgv); free(rc->dvert); free(rc->anim_state);
    free(rc->bsps);
    free(rc->bsp_xf);
    free(rc->sky);
    free(rc->wm);
    free(rc->wmvis);
    free(rc->wmown);
    free(rc->wmck);
    free(rc->wmadd);
    free(rc->wmcol);
    free(rc->wmlit);
    free(rc->batches);
    free(rc);
}
/* Screen lock (the console and other software drawing): the stock renderer
 * locks a rectangle of the back buffer and the engine reads and writes its
 * pixels directly (32-bit 0x00RRGGBB, the screen format we report).
 * LockScreen(left, top, right, bottom, void **pixels, long *pitch) returns 1
 * on success with pixels pointing at the rectangle's top-left. We copy the
 * rectangle of the game target into CPU memory and upload it on unlock. */
static D3D11_BOX g_scr_box;
static int g_scr_locked;

/* Leave the menu page mid-frame for code that needs the game target itself (the engine reading the
   screen, a screenshot): the page so far is scaled back into its place on the game target, and the rest
   of the frame draws there. */
static void pg_leave(void)
{
    if (!g_pg_on) return;
    flush_batch();
    pg_select(0);
    bind_pipeline_at(g_rt_rtv, 0, (float)g_tw, (float)g_h, g_samp_linear);
    push_quad(g_tg_page.srv, OPT2D_SOLID, g_pg_x0, g_pg_y0, g_pg_x0 + 640.0f, g_pg_y0 + 480.0f, 0, 0, 1, 1, 0xFFFFFFFFu);
    flush_batch();
    g_batch_srv = NULL;
    begin_game_pass();
}

static int __cdecl r_lock_screen(int l, int t, int r, int b, void **pixels, long *pitch)
{
    D3D11_MAPPED_SUBRESOURCE map;
    uint32_t y;
    static int slog;
    if (g_scr_locked || !g_dev || !g_rt_tex) return 0;
    flush_hud();
    pg_leave();
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > (int)g_w) r = (int)g_w;
    if (b > (int)g_h) b = (int)g_h;
    if (r <= l || b <= t) return 0;
    if (!g_scr_staging || g_scr_w != g_w || g_scr_h != g_h) {
        D3D11_TEXTURE2D_DESC td;
        if (g_scr_staging) { ID3D11Texture2D_Release(g_scr_staging); g_scr_staging = NULL; }
        free(g_scr_buf);
        g_scr_buf = (uint8_t *)malloc((size_t)g_w * g_h * 4);
        memset(&td, 0, sizeof td);
        td.Width = g_w; td.Height = g_h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!g_scr_buf || FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_scr_staging))) {
            free(g_scr_buf); g_scr_buf = NULL; g_scr_staging = NULL;
            return 0;
        }
        g_scr_w = g_w; g_scr_h = g_h;
    }
    flush_batch();
    g_scr_box.left = (UINT)l; g_scr_box.top = (UINT)t; g_scr_box.right = (UINT)r; g_scr_box.bottom = (UINT)b;
    g_scr_box.front = 0; g_scr_box.back = 1;
    {   /* the game's 4:3 area sits g_xoff pixels into the (possibly wider) game target */
        D3D11_BOX src = g_scr_box;
        src.left += g_xoff; src.right += g_xoff;
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_scr_staging, 0, (UINT)l, (UINT)t, 0,
                                                  (ID3D11Resource *)g_rt_tex, 0, &src);
    }
    if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_scr_staging, 0, D3D11_MAP_READ, 0, &map))) return 0;
    for (y = (UINT)t; y < (UINT)b; y++)
        memcpy(g_scr_buf + ((size_t)y * g_w + (UINT)l) * 4, (const uint8_t *)map.pData + (size_t)y * map.RowPitch + (size_t)l * 4,
               (size_t)(r - l) * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_scr_staging, 0);
    if (pixels) *pixels = g_scr_buf + ((size_t)t * g_w + (UINT)l) * 4;
    if (pitch) *pitch = (long)(g_w * 4);
    g_scr_locked = 1;
    if (slog < 3) { rlog("LockScreen(%d,%d,%d,%d)", l, t, r, b); slog++; }
    return 1;
}
static void __cdecl r_unlock_screen(void)
{
    if (!g_scr_locked) return;
    g_scr_locked = 0;
    {
        D3D11_BOX dst = g_scr_box;
        dst.left += g_xoff; dst.right += g_xoff;
        ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_rt_tex, 0, &dst,
                                          g_scr_buf + ((size_t)g_scr_box.top * g_w + g_scr_box.left) * 4, g_w * 4, 0);
    }
}
static int  __cdecl r_warp_to_screen(void *req)              { (void)req; return 0; }
static void __cdecl r_make_screenshot(const char *file)
{
    int ok;
    pg_leave();
    ok = file && save_texture_bmp(g_rt_tex, file);
    rlog("MakeScreenShot(%s): %s", file ? file : "?", ok ? "written" : "failed");
}
static void __cdecl r_read_console_variables(void)           { }
static void __cdecl r_blit_from_screen(void *req)            { (void)req; }

/* ------------------------------------------------------------------ */
/* Exports                                                              */
/* ------------------------------------------------------------------ */
#define SLOT(fn) ((AVP2M_Fn)(void *)(fn))

__declspec(dllexport) void __cdecl RenderDLLSetup(RenderStruct *rs)
{
    static const AVP2M_Fn slots[RS_SLOT_COUNT] = {
        SLOT(r_init), SLOT(r_term), SLOT(r_bind_texture), SLOT(r_unbind_texture),
        SLOT(r_load_world_data), SLOT(r_create_context), SLOT(r_delete_context),
        SLOT(r_clear), SLOT(r_start3d), SLOT(r_end3d), SLOT(r_isin3d),
        SLOT(r_start_opt2d), SLOT(r_end_opt2d), SLOT(r_isin_opt2d),
        SLOT(r_set_opt2d_blend), SLOT(r_get_opt2d_blend), SLOT(r_set_opt2d_color),
        SLOT(r_get_opt2d_color), SLOT(r_render_scene), SLOT(r_render_command),
        SLOT(r_get_hook), SLOT(r_swap_buffers), SLOT(r_get_info_flags),
        SLOT(r_get_screen_format), SLOT(r_create_surface), SLOT(r_delete_surface),
        SLOT(r_get_surface_info), SLOT(r_lock_surface), SLOT(r_unlock_surface),
        SLOT(r_optimize_surface), SLOT(r_unoptimize_surface), SLOT(r_lock_screen),
        SLOT(r_unlock_screen), SLOT(r_blit_to_screen), SLOT(r_warp_to_screen),
        SLOT(r_make_screenshot), SLOT(r_read_console_variables), SLOT(r_blit_from_screen),
    };
    int i;
    g_rs = rs;
    for (i = 0; i < RS_SLOT_COUNT; i++) rs->slots[i] = slots[i];
    rlog("avp2m_d3d11 %s: RenderDLLSetup(%p)", RENDERER_VERSION, (void *)rs);
    if (g_phcli_skipped) rlog("phcli.dll (Primal Hunt community fix): its patch for the stock d3d.ren skipped (it would write into this renderer)");
    else if (GetModuleHandleA("phcli.dll")) rlog("phcli.dll is loaded but its renderer patch was not recognised");
}

/* Display modes: everything the primary output supports at 32 bpp, plus the
 * classic 4:3 modes, deduplicated, smallest first. */
static void add_mode(RenderMode **head, uint32_t w, uint32_t h, const char *dev, const char *desc)
{
    RenderMode *m, **pp;
    for (m = *head; m; m = m->next)
        if (m->width == w && m->height == h) return;
    m = (RenderMode *)calloc(1, sizeof *m);
    if (!m) return;
    m->hardware = 1;
    lstrcpynA(m->render_dll, "avp2m_d3d11.ren", sizeof m->render_dll);
    lstrcpynA(m->internal_name, dev, sizeof m->internal_name);
    lstrcpynA(m->description, desc, sizeof m->description);
    m->width = w;
    m->height = h;
    m->bit_depth = 32;
    for (pp = head; *pp && ((*pp)->width < w || ((*pp)->width == w && (*pp)->height < h)); pp = &(*pp)->next) {}
    m->next = *pp;
    *pp = m;
}

/* Primal Hunt's Graphics menu (PHCShell CFolderDisplay, RVA 0xE710) lists the modes that carry the same names as
   the FIRST mode the engine returns, and the engine returns the modes of every .ren in the game folder, the
   stock d3d.ren's first. So the menu showed d3d.ren's modes, found the current mode (ours) nowhere, selected
   640x480 and, on leaving, restarted the game in d3d.ren at 640x480 (which changed the desktop's display mode
   and hung). AVP2 1.0.9.6's menu lists only the current mode's names and is not affected.
   The fix wraps the engine's GetRenderModes in the client interface table the menu calls through: the list
   keeps only the modes of the renderer the game is running (others are freed by the engine's FreeModes).
   Applied only when the menu's call site is byte for byte the known one. */
typedef RenderMode *(__cdecl *PFN_GetModes)(void);
typedef void (__cdecl *PFN_FreeModes)(RenderMode *);
typedef void (__cdecl *PFN_GetMode)(RenderMode *);
static PFN_GetModes g_ph_get_modes;
static PFN_FreeModes g_ph_free_modes;
static PFN_GetMode g_ph_get_mode;

static RenderMode *__cdecl ph_get_modes(void)
{
    RenderMode cur, *list = g_ph_get_modes(), *keep = NULL, **kt = &keep, *drop = NULL, **dt = &drop, *r, *n;
    memset(&cur, 0, sizeof cur);
    g_ph_get_mode(&cur);
    if (!cur.render_dll[0]) return list;
    for (r = list; r; r = n) {
        n = r->next;
        r->next = NULL;
        if (!lstrcmpiA(r->render_dll, cur.render_dll)) { *kt = r; kt = &r->next; }
        else { *dt = r; dt = &r->next; }
    }
    if (!keep) {   /* nothing of ours (should not happen): give the whole list back */
        *kt = drop;
        return keep;
    }
    if (drop) g_ph_free_modes(drop);
    return keep;
}

/* AVP2's single player is held at 60 frames a second by the client shell (AVP2 1.0.9.6 cshell.dll + 0x7AF2C,
   CGameClientShell: the FrameLimit console variable counts only in multiplayer; single player always takes
   60.0, then waits out the rest of the 1/60 s with a Sleep(0) spin, which avp2m_prof showed as about 9 ms of
   every frame). The 60.0 the code loads is pointed at our own value instead: avp2m_maxfps when set, else
   1000 (no practical cap: vsync or the display decides). avp2m_sp60 1 keeps the stock 60. Applied only when
   the code is byte for byte the known one. Primal Hunt's client shell has no such cap. */
static double g_sp_fps = 1000.0;
static void sp_frame_cap_fix(void)
{
    static const uint8_t sig[] = { 0x85, 0xC0, 0x75, 0x08, 0xDD, 0x05 };
    static HMODULE done;
    HMODULE m = GetModuleHandleA("cshell.dll");
    uint8_t *site;
    DWORD old;
    int mf;
    if (!m) return;
    mf = cvar_int("avp2m_maxfps", 0);
    g_sp_fps = mf > 0 && mf <= 1000 ? (double)mf : 1000.0;
    if (m == done) return;
    done = m;
    if (avp2m_engine_build() == 1 || cvar_int("avp2m_sp60", 0)) return;
    site = (uint8_t *)m + 0x7AF31;
    if (!readable(site, 16) || memcmp(site, sig, sizeof sig) || site[10] != 0xEB || site[11] != 0x15) {
        rlog("single player frame cap: client shell not recognised, left at its own setting");
        return;
    }
    if (*(const double *)(uintptr_t)*(const uint32_t *)(site + 6) != 60.0) return;
    if (!VirtualProtect(site + 6, 4, PAGE_EXECUTE_READWRITE, &old)) return;
    *(uint32_t *)(site + 6) = (uint32_t)(uintptr_t)&g_sp_fps;
    VirtualProtect(site + 6, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 16);
    rlog("single player frame cap: 60 lifted (now avp2m_maxfps, or none when 0; avp2m_sp60 1 keeps 60)");
}

static void ph_mode_list_fix(void)
{
    static const uint8_t before[] = { 0x83, 0xC4, 0x14, 0x85, 0xC0, 0x75, 0x04, 0x89, 0x44, 0x24, 0x24, 0x8B, 0x15 };
    static HMODULE done;
    HMODULE m = GetModuleHandleA("cshell.dll");
    uint8_t *site, **table_ptr, *t;
    DWORD old;
    if (!m || m == done || avp2m_engine_build() != 1) return;
    done = m;
    site = (uint8_t *)m + 0xE75B;
    if (!readable(site, sizeof before + 7) || memcmp(site, before, sizeof before) ||
        site[17] != 0xFF || site[18] != 0x52 || site[19] != 0x70) {
        rlog("Primal Hunt Graphics menu: PHCShell not recognised, its resolution list left as it is");
        return;
    }
    table_ptr = *(uint8_t ***)(site + sizeof before);
    if (!readable(table_ptr, 4) || !(t = *table_ptr) || !readable(t + 0x70, 12)) return;
    if (*(void **)(t + 0x70) == (void *)ph_get_modes) return;
    g_ph_get_modes = (PFN_GetModes)*(void **)(t + 0x70);
    g_ph_free_modes = (PFN_FreeModes)*(void **)(t + 0x74);
    g_ph_get_mode = (PFN_GetMode)*(void **)(t + 0x78);
    if (!VirtualProtect(t + 0x70, 4, PAGE_READWRITE, &old)) return;
    *(void **)(t + 0x70) = (void *)ph_get_modes;
    VirtualProtect(t + 0x70, 4, old, &old);
    rlog("Primal Hunt Graphics menu: lists only this renderer's modes (other .ren files' modes hid the current one)");
}

__declspec(dllexport) RenderMode *__cdecl GetSupportedModes(void)
{
    RenderMode *head = NULL;
    IDXGIFactory *f = NULL;
    IDXGIAdapter *a = NULL;
    IDXGIOutput *o = NULL;
    /* named as the stock d3d.ren names its modes: the display device (\\.\DISPLAY1) as the internal
       name, the graphics card as the description. The game saves them (CARDDESC) and its Graphics menu
       lists only modes whose names match the saved ones; with other names its resolution list stayed
       empty and leaving the menu crashed in cshell.dll reading entry 0 of it. The description is left
       empty: the game starts from its saved settings, so its current mode has an empty description, and the
       menu compares that too */
    char desc[128] = "", dev[64] = "\\\\.\\DISPLAY1";
    /* Once the game has started this renderer, its modes carry the names the game gave the current
       one, whatever it saved: AVP2 1.0.9.6 saves \\.\DISPLAY1, Primal Hunt's stock settings say
       "display" (DirectDraw's name for the primary display). Primal Hunt's menu, finding none of its
       modes under that name, showed 640x480 and switched to it on leaving. */
    static int calls;
    const char *saved = g_mode_known ? NULL : cvar_string("CardDesc");
    if (g_mode_known) { lstrcpynA(dev, g_mode_dev, sizeof dev); lstrcpynA(desc, g_mode_desc, sizeof desc); }
    else if (saved && *saved) lstrcpynA(dev, saved, sizeof dev);   /* before Init: the name the game saved */
    /* 4:3 sizes are always offered: the image is scaled into the window, the monitor's mode never changes,
       and a 4:3 game resolution keeps the classic HUD layout (1920x1440 matches a 1440-line display) */
    static const uint32_t classic[][2] = { { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 960 },
                                           { 1440, 1080 }, { 1600, 1200 }, { 1920, 1440 }, { 2880, 2160 } };
    int i;

    if (SUCCEEDED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&f)) &&
        SUCCEEDED(IDXGIFactory_EnumAdapters(f, 0, &a))) {
        DXGI_ADAPTER_DESC ad;
        if (SUCCEEDED(IDXGIAdapter_GetDesc(a, &ad))) {
            char name[100];
            WideCharToMultiByte(CP_ACP, 0, ad.Description, -1, name, sizeof name, NULL, NULL);
            (void)name;   /* the description stays empty, see above */
        }
        if (SUCCEEDED(IDXGIAdapter_EnumOutputs(a, 0, &o))) {
            UINT n = 0;
            DXGI_OUTPUT_DESC od;
            if (!g_mode_known && !(saved && *saved) && SUCCEEDED(IDXGIOutput_GetDesc(o, &od)))
                WideCharToMultiByte(CP_ACP, 0, od.DeviceName, -1, dev, sizeof dev, NULL, NULL);
            IDXGIOutput_GetDisplayModeList(o, DXGI_FORMAT_B8G8R8A8_UNORM, 0, &n, NULL);
            if (n) {
                DXGI_MODE_DESC *md = (DXGI_MODE_DESC *)calloc(n, sizeof *md);
                if (md && SUCCEEDED(IDXGIOutput_GetDisplayModeList(o, DXGI_FORMAT_B8G8R8A8_UNORM, 0, &n, md))) {
                    UINT k;
                    for (k = 0; k < n; k++)
                        if (md[k].Width >= 640 && md[k].Height >= 480)
                            add_mode(&head, md[k].Width, md[k].Height, dev, desc);
                }
                free(md);
            }
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter_Release(a);
    }
    if (f) IDXGIFactory_Release(f);
    for (i = 0; i < (int)(sizeof classic / sizeof classic[0]); i++) add_mode(&head, classic[i][0], classic[i][1], dev, desc);
    /* and the mode the game runs in now, even if this display doesn't list it (set up on another monitor,
       or a remote session at a smaller size): the Graphics menu looks the current mode up in this list and
       crashed in cshell.dll when it wasn't there */
    if (g_w >= 640 && g_h >= 480) add_mode(&head, g_w, g_h, dev, desc);
    if (calls++ < 8) rlog("mode list named \"%s\" \"%s\" (%s)", dev, desc,
                          g_mode_known ? "as the game started this renderer" : saved && *saved ? "CardDesc" : "display device");
    return head;
}

__declspec(dllexport) void __cdecl FreeModeList(RenderMode *list)
{
    while (list) {
        RenderMode *n = list->next;
        free(list);
        list = n;
    }
}

/* Primal Hunt's community client fix, phcli.dll (2022, loaded by its dinput.dll), hooks the engine's
   LoadLibraryA of the renderer and patches the module it gets back as if it were the stock PH d3d.ren: a
   call at +0x1B9FF and 0.5f into eight floats at +0x5DFA4..+0x5E16C. In our renderer those offsets are our
   own code and read-only data, so the game crashed at start (an access violation in phcli.dll). We are
   loaded from inside that hook, so our DllMain runs before it goes on: it makes the hook return straight
   after LoadLibraryA ("push 0" after "mov esi,eax" becomes "jmp" to its "mov eax,esi; pop esi; ret 4").
   Only that one phcli build, checked byte for byte (relocated addresses skipped); its other fixes stay. */
static void skip_phcli_renderer_patch(void)
{
    static const uint8_t a[] = { 0x8B, 0x44, 0x24, 0x04, 0x56, 0x50, 0xFF, 0x15 };          /* +0x5090 */
    static const uint8_t b[] = { 0x8B, 0xF0, 0x6A, 0x00, 0x68 };                              /* +0x509C */
    static const uint8_t c[] = { 0x8D, 0x8E, 0xFF, 0xB9, 0x01, 0x00, 0x51, 0xE8 };          /* +0x50A5 */
    static const uint8_t d[] = { 0x85, 0xF6, 0x74, 0x35, 0xB8, 0x00, 0x00, 0x00, 0x3F,
                                 0x89, 0x86, 0xA4, 0xDF, 0x05, 0x00 };                        /* +0x50B4 */
    static const uint8_t e[] = { 0x8B, 0xC6, 0x5E, 0xC2, 0x04, 0x00 };                        /* +0x50ED */
    uint8_t *m = (uint8_t *)GetModuleHandleA("phcli.dll"), *p;
    DWORD old;
    if (!m || IsBadReadPtr(m + 0x5090, 0x70)) return;
    if (memcmp(m + 0x5090, a, sizeof a) || memcmp(m + 0x509C, b, sizeof b) || memcmp(m + 0x50A5, c, sizeof c) ||
        memcmp(m + 0x50B4, d, sizeof d) || memcmp(m + 0x50ED, e, sizeof e)) return;
    p = m + 0x509E;
    if (!VirtualProtect(p, 2, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xEB; p[1] = 0x4D;   /* jmp +0x50ED */
    VirtualProtect(p, 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 2);
    g_phcli_skipped = 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        g_t0 = GetTickCount();
        DisableThreadLibraryCalls(inst);
        skip_phcli_renderer_patch();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    }
    return TRUE;
}
