/*
 * Where the game puts its target markers on the screen.
 *
 * cshell.dll's GetScreenPos(hCamera, hObj, LTIntPt &pt, bTargetTorso) (ClientUtilities.cpp in the game
 * source) projects an object to a point of the game's 4:3 screen. Everything the game draws in 2D at
 * a point of the 3D world goes through it: the predator's auto-target and lock-on brackets
 * (PredTargetFx), the smart gun's tracking crosshair and the auto-target checks (AutoTargetMgr).
 *
 * The renderer moves HUD elements near the sides of the 4:3 screen out to the edges of a wide screen
 * (avp2m_hudedges). That must never happen to a marker drawn on a target, or it would no longer sit on
 * the target. This hook records the points GetScreenPos returns each frame, so the HUD code can leave
 * the blits drawn at (or travelling towards) them where the game put them.
 *
 * The function is found by its first 48 bytes, with the two address fields masked (cshell.dll is
 * relocated): the same in AVP2 1.0.9.6 (0x10072D30 at the preferred base) and Primal Hunt (0x10077E30).
 * Its first instruction, sub esp,0x140 (6 bytes), is moved to the trampoline. Nothing on disk changes.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "screenpos_hook.h"

static const uint8_t k_gsp_pat[48] = {
    0x81, 0xec, 0x40, 0x01, 0x00, 0x00, 0x8b, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x8d, 0x44, 0x24, 0x20,
    0x53, 0x55, 0x56, 0x8b, 0xb4, 0x24, 0x50, 0x01, 0x00, 0x00, 0x57, 0x6a, 0x01, 0x50, 0x56, 0xe8,
    0x00, 0x00, 0x00, 0x00, 0x8d, 0x8c, 0x24, 0xf4, 0x00, 0x00, 0x00, 0x6a, 0x01, 0x51, 0x8b, 0x0d,
};
static int gsp_masked(int i) { return (i >= 8 && i < 12) || (i >= 32 && i < 36); }
#define GSP_STOLEN 6

typedef int (__cdecl *GspFn)(void *cam, void *obj, int32_t *pt, int torso);
static GspFn g_gsp_orig;
static HMODULE g_gsp_module;

#define MAX_PTS 32
static volatile LONG g_npts;
static int32_t g_pts[MAX_PTS][2];

static int __cdecl gsp_hook(void *cam, void *obj, int32_t *pt, int torso)
{
    int r = g_gsp_orig(cam, obj, pt, torso);
    if (pt) {
        LONG i = InterlockedIncrement(&g_npts) - 1;
        if (i < MAX_PTS) { g_pts[i][0] = pt[0]; g_pts[i][1] = pt[1]; }
    }
    return r;
}

static uint8_t *find_gsp(HMODULE m)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)m;
    IMAGE_NT_HEADERS *nt;
    IMAGE_SECTION_HEADER *sec;
    unsigned i;
    if (!m || dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    nt = (IMAGE_NT_HEADERS *)((uint8_t *)m + dos->e_lfanew);
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        uint8_t *p, *end, *found = NULL;
        int nfound = 0;
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        p = (uint8_t *)m + sec->VirtualAddress;
        end = p + sec->Misc.VirtualSize - sizeof k_gsp_pat;
        for (; p < end; p++) {
            int k;
            if (p[0] != 0x81 || p[1] != 0xec) continue;
            for (k = 2; k < (int)sizeof k_gsp_pat; k++) if (!gsp_masked(k) && p[k] != k_gsp_pat[k]) break;
            if (k == (int)sizeof k_gsp_pat) { found = p; nfound++; }
        }
        if (nfound == 1) return found;   /* exactly one, or we leave it alone */
    }
    return NULL;
}

int avp2m_screenpos_install(screenpos_log_fn log)
{
    HMODULE m = GetModuleHandleA("cshell.dll");
    uint8_t *target, *tramp;
    DWORD old;
    if (!m || m == g_gsp_module) return 0;   /* not loaded yet, or done for this module */
    g_gsp_module = m;
    target = find_gsp(m);
    if (!target) { if (log) log("target markers: GetScreenPos not found in cshell.dll (markers may be moved by the HUD edges)"); return 0; }
    tramp = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return 0;
    memcpy(tramp, target, GSP_STOLEN);
    tramp[GSP_STOLEN] = 0xE9;
    *(int32_t *)(tramp + GSP_STOLEN + 1) = (int32_t)((target + GSP_STOLEN) - (tramp + GSP_STOLEN + 5));
    FlushInstructionCache(GetCurrentProcess(), tramp, 32);
    g_gsp_orig = (GspFn)(void *)tramp;
    if (!VirtualProtect(target, GSP_STOLEN, PAGE_EXECUTE_READWRITE, &old)) return 0;
    target[0] = 0xE9;
    *(int32_t *)(target + 1) = (int32_t)((uint8_t *)(uintptr_t)gsp_hook - (target + 5));
    target[5] = 0x90;
    VirtualProtect(target, GSP_STOLEN, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, GSP_STOLEN);
    if (log) log("target markers: cshell.dll GetScreenPos hooked (markers stay on their targets in widescreen)");
    return 1;
}

int avp2m_screenpos_take(int32_t (*out)[2], int max)
{
    LONG n = InterlockedExchange(&g_npts, 0);
    int i;
    if (n > MAX_PTS) n = MAX_PTS;
    if (n > max) n = max;
    for (i = 0; i < n; i++) { out[i][0] = g_pts[i][0]; out[i][1] = g_pts[i][1]; }
    return (int)n;
}
