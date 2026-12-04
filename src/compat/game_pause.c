/*
 * Pausing the game the way its Escape menu does, for the renderer's dev panel.
 *
 * The client shell's CGameClientShell::PauseGame (avp2src GameClientShell.cpp) sends MID_GAME_PAUSE, on which the
 * server shell sets SS_PAUSED through ILTServer::SetServerFlags (the world stops: no AI, no physics, no timers), and
 * calls ILTClient::SetInputState(FALSE) (the engine reads no mouse or keyboard actions). We call the same two engine
 * functions directly, found by their code in lithtech.exe:
 *   ci_SetInputState   AVP2 0x0040a820, Primal Hunt 0x0040b390: mov ecx,[g_pClientMgr]; mov eax,[esp+4];
 *                      mov [ecx+0x162c],eax; ret
 *   si_GetServerFlags  AVP2 0x0047f580, Primal Hunt 0x004868b0
 *   si_SetServerFlags  AVP2 0x0047f5b0, Primal Hunt 0x004868e0 (only SS_PAUSED, bit 0, can be set)
 * The server is only paused when this process runs one (single player, or hosting), and only if it was not
 * paused already; closing puts back exactly what was there.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "game_pause.h"
#include "timing_fixes.h"

typedef void (__cdecl *SetInputState_t)(uint32_t);
typedef uint32_t (__cdecl *GetServerFlags_t)(void);
typedef uint32_t (__cdecl *SetServerFlags_t)(uint32_t);

static const uint32_t k_sites[2][3] = {
    { 0x0040A820, 0x0047F580, 0x0047F5B0 },   /* AVP2 1.0.9.6 */
    { 0x0040B390, 0x004868B0, 0x004868E0 },   /* Primal Hunt */
};

static int g_found = -1;
static SetInputState_t g_set_input;
static GetServerFlags_t g_get_flags;
static SetServerFlags_t g_set_flags;
static uint32_t g_server_mgr;           /* address of g_pServerMgr */
static int g_paused_input, g_paused_server;

static int find(void (*log)(const char *))
{
    int ex = avp2m_engine_build();
    const uint8_t *a, *g, *s;
    if (g_found >= 0) return g_found;
    g_found = 0;
    if (ex < 0 || ex > 1) return 0;
    a = (const uint8_t *)(uintptr_t)k_sites[ex][0];
    g = (const uint8_t *)(uintptr_t)k_sites[ex][1];
    s = (const uint8_t *)(uintptr_t)k_sites[ex][2];
    if (IsBadReadPtr(a, 17) || IsBadReadPtr(g, 37) || IsBadReadPtr(s, 32)) return 0;
    if (a[0] == 0x8B && a[1] == 0x0D && a[6] == 0x8B && a[7] == 0x44 && a[8] == 0x24 && a[9] == 0x04 &&
        a[10] == 0x89 && a[11] == 0x81 && *(const uint32_t *)(a + 12) == 0x162C && a[16] == 0xC3)
        g_set_input = (SetInputState_t)(uintptr_t)a;
    if (g[0] == 0x8B && g[1] == 0x15 && g[6] == 0x56 && g[7] == 0x8B && g[8] == 0x8A && *(const uint32_t *)(g + 9) == 0x1A0 &&
        s[0] == 0x8B && s[1] == 0x44 && s[2] == 0x24 && s[3] == 0x04 && s[4] == 0x8B && s[5] == 0x0D &&
        *(const uint32_t *)(s + 6) == *(const uint32_t *)(g + 2) && s[10] == 0x83 && s[11] == 0xE0 && s[12] == 0x01) {
        g_get_flags = (GetServerFlags_t)(uintptr_t)g;
        g_set_flags = (SetServerFlags_t)(uintptr_t)s;
        g_server_mgr = *(const uint32_t *)(g + 2);
    }
    if (log) log(g_set_input ? (g_set_flags ? "dev panel: pauses the game like the Escape menu (input off, world stopped)"
                                            : "dev panel: turns the game's input off (the world pause was not found)")
                             : "dev panel: the engine's SetInputState was not recognised; the game is not paused");
    g_found = g_set_input != NULL;
    return g_found;
}

int avp2m_game_pause(int on, void (*log)(const char *))
{
    if (!find(log)) return 0;
    if (on) {
        g_set_input(0);
        g_paused_input = 1;
        g_paused_server = 0;
        if (g_set_flags && !IsBadReadPtr((const void *)(uintptr_t)g_server_mgr, 4) && *(const uint32_t *)(uintptr_t)g_server_mgr) {
            uint32_t f = g_get_flags();
            if (!(f & 1)) { g_set_flags(f | 1); g_paused_server = 1; }
        }
    } else {
        if (g_paused_input) g_set_input(1);
        if (g_paused_server && g_set_flags && !IsBadReadPtr((const void *)(uintptr_t)g_server_mgr, 4) && *(const uint32_t *)(uintptr_t)g_server_mgr)
            g_set_flags(g_get_flags() & ~1u);
        g_paused_input = g_paused_server = 0;
    }
    return 1;
}
