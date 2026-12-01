/*
 * Frame-rate fixes for the original engine, applied in memory by our renderer.
 * Nothing on disk changes.
 *
 * Fix T1 - the world runs fast above 100 frames a second (AVP2 1.0.9.6 lithtech.exe).
 *   CServerMgr::Update (0x00483520, AVP2-Reconstructed src/server/servermgr.cpp) runs one game tick
 *   each time the client calls it, which is every client frame in single player and on a listen
 *   server. A tick advances game time by the real frame time clamped to 0.01..0.2 s, so above 100
 *   frames a second every frame still adds 10 ms: the world runs at (frame rate / 100) times real
 *   time (avp2src measured 1.44x at 139 fps and 2.37x at 237 fps with the retail binaries; its fix
 *   is M-10 in docs/MODERN.md).
 *
 *   The fix wraps the function. When the world is running and less than 10 ms of server time has
 *   passed since the last tick, it calls the original with UPDATEFLAG_NONACTIVE (1): packets and the
 *   network are still serviced, no tick runs. That path sets m_LastTime to now, so the wrapper puts
 *   the previous value back and the time keeps accumulating until a tick is due. Time that runs
 *   backwards (a new world) ticks at once, as before.
 *
 *   CServerMgr fields used: +0x198 m_State (0 = running), +0x19C server flags (bit 0 paused),
 *   +0xAC4 time offset, +0xAE4 m_LastTime.
 *
 *   Primal Hunt's lithtech.exe is a different build with the same function at 0x0048B5D0 (avp2src
 *   smgr.cpp, which carries the same fix as M-10): identical code and field offsets, only its call
 *   targets and one string address differ. Both builds have a fixed base (0x400000, no relocations), so
 *   each is recognised by the function's first 0x4C bytes and patched at its own address.
 *
 * Fix T2 - animations lose time to whole milliseconds (avp2src M-11).
 *   The engine advances every animation by the frame time in whole milliseconds,
 *   (int)(frame time * 1000), and drops the rest: up to a millisecond lost each frame, so at 240
 *   frames a second animations (and the rate of fire, which the weapon animations drive) ran about a
 *   twentieth slow. Five client sites (AVP2-Reconstructed client/cobject.cpp: UpdateAnimations,
 *   UpdateParticleSystems, UpdateModelAnimations, UpdatePolyGrids, UpdateModels) and one server site
 *   (sm_UpdateObject, once per object each tick) do it with fld / fmul 1000.0 / call __ftol. Each of
 *   those calls is pointed at a small thunk that converts the same value but keeps the fraction for
 *   the next frame (one carry per site; the server site works it out once per tick, so every object
 *   of a tick still advances by the same amount). avp2m_animms 0 goes back to stock truncation.
 *
 * Fix T3 - the engine clock in whole milliseconds (avp2src M-12).
 *   time_GetTime returns (timeGetTime() - base) / 1000: whole milliseconds, a quarter of a frame of
 *   jitter at 240 frames a second. It is replaced by the same clock from the performance counter,
 *   lined up with timeGetTime when installed and following the engine's base if it is reset.
 *   avp2m_qpcclock 0 goes back to timeGetTime.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "timing_fixes.h"
#include "cursor_hooks.h"

#define SRV_STATE   0x198
#define SRV_FLAGS   0x19C
#define SRV_TOFFSET 0xAC4
#define SRV_LAST    0xAE4

/* The first 0x4C bytes of CServerMgr::Update in AVP2 1.0.9.6 lithtech.exe (0x00483520). */
static const uint8_t k_srv_update_sig_avp2[0x4C] = {
    0x83, 0xec, 0x08, 0x56, 0x57, 0x8b, 0xf1, 0xe8, 0xe4, 0x02, 0x00, 0x00, 0x8b, 0xce, 0xe8, 0x9d,
    0xff, 0xff, 0xff, 0xd9, 0x44, 0x24, 0x18, 0xd8, 0x86, 0xc4, 0x0a, 0x00, 0x00, 0x6a, 0x01, 0x8d,
    0x8e, 0xec, 0x0a, 0x00, 0x00, 0xd9, 0x54, 0x24, 0x1c, 0x8b, 0x44, 0x24, 0x1c, 0xd9, 0xc0, 0xd8,
    0xa6, 0xe4, 0x0a, 0x00, 0x00, 0x50, 0x68, 0x74, 0x69, 0x4d, 0x00, 0xd9, 0x9e, 0xe0, 0x0a, 0x00,
    0x00, 0xd9, 0x9e, 0xe4, 0x0a, 0x00, 0x00, 0xe8, 0x44, 0xf9, 0xfd, 0xff,
};

/* The same in Primal Hunt's lithtech.exe (SHA-256 042cf0d6..., 0x0048B5D0). */
static const uint8_t k_srv_update_sig_ph[0x4C] = {
    0x83, 0xec, 0x08, 0x56, 0x57, 0x8b, 0xf1, 0xe8, 0xf4, 0x02, 0x00, 0x00, 0x8b, 0xce, 0xe8, 0x9d,
    0xff, 0xff, 0xff, 0xd9, 0x44, 0x24, 0x18, 0xd8, 0x86, 0xc4, 0x0a, 0x00, 0x00, 0x6a, 0x01, 0x8d,
    0x8e, 0xec, 0x0a, 0x00, 0x00, 0xd9, 0x54, 0x24, 0x1c, 0x8b, 0x44, 0x24, 0x1c, 0xd9, 0xc0, 0xd8,
    0xa6, 0xe4, 0x0a, 0x00, 0x00, 0x50, 0x68, 0x24, 0x7b, 0x4e, 0x00, 0xd9, 0x9e, 0xe0, 0x0a, 0x00,
    0x00, 0xd9, 0x9e, 0xe4, 0x0a, 0x00, 0x00, 0xe8, 0x84, 0xca, 0xfd, 0xff,
};

static const struct SrvTarget { uint32_t addr; const uint8_t *sig; const char *what; } k_srv_targets[] = {
    { 0x00483520u, k_srv_update_sig_avp2, "AVP2 lithtech.exe" },
    { 0x0048B5D0u, k_srv_update_sig_ph, "Primal Hunt lithtech.exe" },
};
static int g_exe = -1;   /* index into k_srv_targets of the engine we run in */

/* Per engine build: __ftol, the animation call sites (5 client, then the server), time_GetTime and its
   base variable, and timeGetTime's import slot (to check the function's bytes). */
static const struct AnimSites {
    uint32_t ftol;
    uint32_t calls[6];
    uint32_t gettime, timebase, iat_tgt;
} k_sites[] = {
    { 0x004B4330u, { 0x00417D99u, 0x00417E62u, 0x00417F73u, 0x00418133u, 0x00418215u, 0x00477144u },
      0x0049C130u, 0x004E6228u, 0x004C62A8u },
    { 0x004BF918u, { 0x00419F59u, 0x0041A052u, 0x0041A163u, 0x0041A323u, 0x0041A405u, 0x0047DB34u },
      0x004A6530u, 0x004F7410u, 0x004D42A8u },
};
#define SRV_STOLEN 7   /* sub esp,8 / push esi / push edi / mov esi,ecx */

typedef int (__attribute__((thiscall)) *SrvUpdateFn)(void *self, int flags, float cur_time);

static SrvUpdateFn g_srv_orig;          /* trampoline: the stolen bytes, then a jump back */
static volatile LONG g_srv_on = 1;
static volatile LONG g_srv_skipped, g_srv_ticks;

static int __attribute__((thiscall)) srv_update_hook(void *self, int flags, float cur_time)
{
    uint8_t *s = (uint8_t *)self;
    if (g_srv_on && s && *(int32_t *)(s + SRV_STATE) == 0 && !(flags & 1) && !(*(uint32_t *)(s + SRV_FLAGS) & 1)) {
        float last = *(float *)(s + SRV_LAST);
        float dt = cur_time + *(float *)(s + SRV_TOFFSET) - last;
        if (dt >= 0.0f && dt < 0.01f) {
            int r = g_srv_orig(self, flags | 1, cur_time);   /* network only, no tick */
            *(float *)(s + SRV_LAST) = last;
            g_srv_skipped++;
            return r;
        }
    }
    g_srv_ticks++;
    return g_srv_orig(self, flags, cur_time);
}

static int sig_matches(const uint8_t *target, const uint8_t *sig)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(target, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
        !(mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return 0;
    if ((const uint8_t *)mbi.BaseAddress + mbi.RegionSize < target + 0x4C) return 0;
    return memcmp(target, sig, 0x4C) == 0;
}

static const char *install_srv_update(void)
{
    uint8_t *target = NULL, *tramp;
    const char *what = NULL;
    DWORD old;
    unsigned i;
    for (i = 0; i < sizeof k_srv_targets / sizeof k_srv_targets[0]; i++) {
        if (sig_matches((const uint8_t *)(uintptr_t)k_srv_targets[i].addr, k_srv_targets[i].sig)) {
            target = (uint8_t *)(uintptr_t)k_srv_targets[i].addr;
            what = k_srv_targets[i].what;
            g_exe = (int)i;
            break;
        }
    }
    if (!target) return NULL;   /* neither engine build we know */
    tramp = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return NULL;
    memcpy(tramp, target, SRV_STOLEN);
    tramp[SRV_STOLEN] = 0xE9;   /* jmp target + SRV_STOLEN */
    *(int32_t *)(tramp + SRV_STOLEN + 1) = (int32_t)((target + SRV_STOLEN) - (tramp + SRV_STOLEN + 5));
    FlushInstructionCache(GetCurrentProcess(), tramp, 32);
    g_srv_orig = (SrvUpdateFn)(void *)tramp;
    if (!VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &old)) return NULL;
    target[0] = 0xE9;           /* jmp srv_update_hook */
    *(int32_t *)(target + 1) = (int32_t)((uint8_t *)(uintptr_t)srv_update_hook - (target + 5));
    VirtualProtect(target, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 5);
    return what;
}

/* ---- T2: animation milliseconds with the fraction carried ---- */
static volatile LONG g_animms_on = 1;
static float g_ms_carry[6];
static LONG g_ms_tick_seen = -1;
static int g_ms_tick_val;

/* Called by the thunks with the value __ftol would have converted (frame time x 1000). */
int __cdecl avp2m_ms_carry(int site, double v)
{
    double t;
    int whole;
    if (!g_animms_on) return (int)v;   /* stock: truncate */
    if (site == 5) {   /* server: once per tick, the same for every object of the tick */
        LONG tick = g_srv_ticks;
        if (tick == g_ms_tick_seen) return g_ms_tick_val;
        g_ms_tick_seen = tick;
    }
    t = v + g_ms_carry[site];
    if (t <= 0.0 || t > 1e7) { g_ms_carry[site] = 0.0f; whole = (t > 1e7) ? (int)v : 0; }
    else { whole = (int)t; g_ms_carry[site] = (float)(t - (double)whole); }
    if (site == 5) g_ms_tick_val = whole;
    return whole;
}

/* Thunks: ST(0) holds the value (as for __ftol); pop it, keep ECX (as __ftol does), return in EAX. */
#define MS_THUNK(n) \
    __asm__(".text\n.globl _avp2m_ms_thunk" #n "\n_avp2m_ms_thunk" #n ":\n" \
            "  push %ecx\n  sub $8, %esp\n  fstpl (%esp)\n  push $" #n "\n" \
            "  call _avp2m_ms_carry\n  add $12, %esp\n  pop %ecx\n  cdq\n  ret\n");
MS_THUNK(0) MS_THUNK(1) MS_THUNK(2) MS_THUNK(3) MS_THUNK(4) MS_THUNK(5)
void avp2m_ms_thunk0(void); void avp2m_ms_thunk1(void); void avp2m_ms_thunk2(void);
void avp2m_ms_thunk3(void); void avp2m_ms_thunk4(void); void avp2m_ms_thunk5(void);
static void (*const k_ms_thunks[6])(void) = {
    avp2m_ms_thunk0, avp2m_ms_thunk1, avp2m_ms_thunk2, avp2m_ms_thunk3, avp2m_ms_thunk4, avp2m_ms_thunk5,
};

static int install_anim_ms(void)
{
    const struct AnimSites *a;
    int i;
    if (g_exe < 0) return 0;
    a = &k_sites[g_exe];
    for (i = 0; i < 6; i++) {   /* every site must be what we expect, or none is touched */
        const uint8_t *c = (const uint8_t *)(uintptr_t)a->calls[i];
        if (c[0] != 0xE8 || (uint32_t)(uintptr_t)(c + 5 + *(const int32_t *)(c + 1)) != a->ftol) return 0;
    }
    for (i = 0; i < 6; i++) {
        uint8_t *c = (uint8_t *)(uintptr_t)a->calls[i];
        DWORD old;
        if (!VirtualProtect(c, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
        *(int32_t *)(c + 1) = (int32_t)((uint8_t *)(uintptr_t)k_ms_thunks[i] - (c + 5));
        VirtualProtect(c, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), c, 5);
    }
    return 1;
}

/* ---- T3: the engine clock from the performance counter ---- */
static volatile LONG g_qpc_on = 1;
static LARGE_INTEGER g_qpc_freq, g_qpc0;
static DWORD g_tgt0;
static DWORD (WINAPI *g_timeGetTime)(void);
static const volatile DWORD *g_timebase;

static float __cdecl qpc_gettime(void)
{
    if (g_qpc_on) {
        /* integer arithmetic first: the FPU may be in 24-bit precision (Direct3D's default for old
           engines), where a double sum of milliseconds since boot would lose them */
        LARGE_INTEGER now;
        LONGLONG d, whole, rem, ms;
        QueryPerformanceCounter(&now);
        d = (now.QuadPart - g_qpc0.QuadPart) * 1000;
        whole = d / g_qpc_freq.QuadPart;
        rem = d - whole * g_qpc_freq.QuadPart;
        ms = (LONGLONG)(int32_t)(g_tgt0 - *g_timebase) + whole;   /* since the engine's base (time_Init, maybe set after we started counting) */
        if (ms < 0) ms = 0;
        return (float)(ms / 1000) + ((float)(ms % 1000) + (float)rem / (float)g_qpc_freq.QuadPart) * 0.001f;
    }
    return (float)(DWORD)(g_timeGetTime() - *g_timebase) * 0.001f;
}

static int install_qpc_clock(void)
{
    const struct AnimSites *a;
    uint8_t *f;
    DWORD old;
    HMODULE winmm = GetModuleHandleA("winmm.dll");
    if (g_exe < 0 || !winmm) return 0;
    a = &k_sites[g_exe];
    f = (uint8_t *)(uintptr_t)a->gettime;
    /* sub esp,8 / call [timeGetTime] / mov ecx,[base] */
    if (f[0] != 0x83 || f[1] != 0xEC || f[2] != 0x08 || f[3] != 0xFF || f[4] != 0x15 ||
        *(const uint32_t *)(f + 5) != a->iat_tgt || f[9] != 0x8B || f[10] != 0x0D || *(const uint32_t *)(f + 11) != a->timebase)
        return 0;
    g_timeGetTime = (DWORD (WINAPI *)(void))(void *)GetProcAddress(winmm, "timeGetTime");
    if (!g_timeGetTime || !QueryPerformanceFrequency(&g_qpc_freq) || g_qpc_freq.QuadPart <= 0) return 0;
    g_timebase = (const volatile DWORD *)(uintptr_t)a->timebase;
    QueryPerformanceCounter(&g_qpc0);
    g_tgt0 = g_timeGetTime();
    if (!VirtualProtect(f, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
    f[0] = 0xE9;
    *(int32_t *)(f + 1) = (int32_t)((uint8_t *)(uintptr_t)qpc_gettime - (f + 5));
    VirtualProtect(f, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 5);
    return 1;
}

/* ---- T3b: the game's clock (cshell.dll CWinUtil::GetTime: GetTickCount / 1000, 10-16 ms steps; the menus'
   model animations and other game timers) from the performance counter, in whole milliseconds as
   GetTickCount gives them, lined up with GetTickCount when hooked (avp2src M-12) ---- */
static DWORD (WINAPI *g_real_gtc)(void);
static LARGE_INTEGER g_gtc_q0;
static DWORD g_gtc0;

static DWORD WINAPI hook_GetTickCount(void)
{
    LARGE_INTEGER now;
    if (!g_qpc_on || g_qpc_freq.QuadPart <= 0) return g_real_gtc();
    QueryPerformanceCounter(&now);
    return g_gtc0 + (DWORD)((now.QuadPart - g_gtc_q0.QuadPart) * 1000 / g_qpc_freq.QuadPart);
}

int avp2m_hook_game_clock(timing_fix_log_fn log)
{
    static HMODULE done;
    HMODULE m = GetModuleHandleA("cshell.dll");
    if (!m || m == done || g_exe < 0) return 0;
    done = m;
    if (g_qpc_freq.QuadPart <= 0 && !QueryPerformanceFrequency(&g_qpc_freq)) return 0;
    if (!g_real_gtc) {
        g_real_gtc = (DWORD (WINAPI *)(void))(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetTickCount");
        QueryPerformanceCounter(&g_gtc_q0);
        g_gtc0 = g_real_gtc();
    }
    if (!avp2m_patch_import(m, "kernel32.dll", "GetTickCount", (void *)hook_GetTickCount, NULL)) return 0;
    if (log) log("cshell.dll GetTickCount from the performance counter (the game's clock in 1 ms steps)");
    return 1;
}

int avp2m_install_timing_fixes(timing_fix_log_fn log)
{
    static int done;
    int n = 0;
    if (done) return 0;
    done = 1;
    {
        const char *what = install_srv_update();
        if (what) {
            char msg[160];
            n++;
            wsprintfA(msg, "%s CServerMgr::Update: a world tick only every 10 ms (world speed at high frame rates)", what);
            if (log) log(msg);
            if (install_anim_ms()) {
                n++;
                if (log) log("animations keep the fraction of a millisecond each frame (5 client sites, 1 server site)");
            }
            if (install_qpc_clock()) {
                n++;
                if (log) log("engine clock (time_GetTime) from the performance counter");
            }
        }
    }
    return n;
}

/* Which engine build this is: known as soon as asked (before the timing fixes go in, for the early hooks). */
int avp2m_engine_build(void)
{
    unsigned i;
    if (g_exe >= 0) return g_exe;
    for (i = 0; i < sizeof k_srv_targets / sizeof k_srv_targets[0]; i++)
        if (sig_matches((const uint8_t *)(uintptr_t)k_srv_targets[i].addr, k_srv_targets[i].sig)) { g_exe = (int)i; break; }
    return g_exe;
}

void avp2m_timing_fix_enable(int server_gate) { g_srv_on = server_gate != 0; }
void avp2m_timing_fix_options(int anim_ms, int qpc_clock) { g_animms_on = anim_ms != 0; g_qpc_on = qpc_clock != 0; }

void avp2m_timing_fix_stats(unsigned long *ticks, unsigned long *skipped)
{
    if (ticks) *ticks = (unsigned long)g_srv_ticks;
    if (skipped) *skipped = (unsigned long)g_srv_skipped;
}
