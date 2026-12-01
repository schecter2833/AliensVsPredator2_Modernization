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
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "timing_fixes.h"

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
        }
    }
    return n;
}

void avp2m_timing_fix_enable(int server_gate) { g_srv_on = server_gate != 0; }

void avp2m_timing_fix_stats(unsigned long *ticks, unsigned long *skipped)
{
    if (ticks) *ticks = (unsigned long)g_srv_ticks;
    if (skipped) *skipped = (unsigned long)g_srv_skipped;
}
