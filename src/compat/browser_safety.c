/*
 * Server browser safety (avp2src RETAIL_BUGS "A server's name in the LAN or Internet list can overrun the
 * browser's stack" and "A race number from a server's GameSpy reply is used as an index unchecked"; their M-31).
 *
 * The browser (CFolderJoin::AddServerCtrl, CFolderJoinInfo::BuildGeneralString / BuildSetupString) copies the
 * name, map, game type, version and player names from each server's GameSpy reply into 128-byte stack buffers
 * with sprintf and no limit. A reply can be 1400 bytes, so a server (or anything answering GameSpy queries on the
 * LAN) with a long name overruns the stack of everyone who opens the list. avp2src showed a 400-character name
 * taking control of the client. The info page also uses each race number from the reply as an index into a
 * four-entry table.
 *
 * Every one of those values comes through the GameSpy SDK's ServerGetStringValue / ServerGetIntValue in
 * cshell.dll (AVP2 0x1013E5C0 / 0x1013E680, Primal Hunt 0x1013B670 / 0x1013B730; player values go through the
 * same function with "player_N" style keys). Both are hooked at their entry (a jump to us; their first seven
 * bytes run in a trampoline):
 *   - a string value longer than 80 characters is returned cut to 80, in a copy (one of 32 kept in turn), so no
 *     sprintf of the browser can reach 128 bytes. Shorter values are returned as they are.
 *   - an integer for a race key (race_N, hrace, prace, srace, mrace, drace, arace) outside 0..3 is returned as 0.
 *
 * Off by default (avp2m_browsersafety) until checked against the community Master Server Patch: if that patch
 * replaced these functions, the first bytes won't match and nothing is changed.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "browser_safety.h"
#include "timing_fixes.h"

#define CAP 80
#define RING 32

struct BrowserSites { uint32_t getstr, getint; };
static const struct BrowserSites k_browser[3] = {
    { 0x0013E5C0, 0x0013E680 },   /* AVP2 1.0.9.6 cshell.dll */
    { 0x0013B670, 0x0013B730 },   /* Primal Hunt cshell.dll */
    { 0x00153090, 0x00153150 },   /* AVP2 with the community AVP2P5.REZ (its own cshell.dll build) */
};
static const int k_browser_rows[2][2] = { { 0, 2 }, { 1, -1 } };
/* push ebx / push esi / push edi / mov edi,[esp+0x14] / mov esi,<key>; then the inlined strcmp */
static const uint8_t k_prologue[8] = { 0x53, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x14, 0xBE };
static const uint8_t k_after[6] = { 0x8B, 0xC7, 0x8A, 0x10, 0x8A, 0x1E };

typedef char *(__cdecl *GetStrFn)(void *server, const char *key, char *def);
typedef int (__cdecl *GetIntFn)(void *server, const char *key, int def);
static GetStrFn g_getstr;
static GetIntFn g_getint;
static volatile int g_on;
static char g_ring[RING][CAP + 1];
static unsigned g_next;
static unsigned long g_cut, g_clamped;
static void (*g_log)(const char *);

static char *__cdecl my_getstr(void *server, const char *key, char *def)
{
    char *r = g_getstr(server, key, def);
    size_t n;
    char *c;
    if (!g_on || !r) return r;
    for (n = 0; n <= CAP && r[n]; n++) ;
    if (n <= CAP) return r;
    c = g_ring[g_next++ % RING];
    memcpy(c, r, CAP);
    c[CAP] = 0;
    if (g_cut++ < 3 && g_log) g_log("browser safety: a server sent a value longer than 80 characters; cut");
    return c;
}

static int is_race_key(const char *k)
{
    size_t n;
    if (!k || IsBadStringPtrA(k, 32)) return 0;
    if (!_strnicmp(k, "race_", 5)) return 1;
    n = strlen(k);
    return n == 5 && !_stricmp(k + 1, "race") && strchr("hpsmda", k[0] | 0x20) != NULL;
}

static int __cdecl my_getint(void *server, const char *key, int def)
{
    int v = g_getint(server, key, def);
    if (g_on && (v < 0 || v > 3) && is_race_key(key)) {
        if (g_clamped++ < 3 && g_log) g_log("browser safety: a server sent a race number outside 0..3; shown as 0");
        return 0;
    }
    return v;
}

/* jmp to our function at f; the first seven bytes and a jump back in a trampoline, which is returned */
static void *hook(uint8_t *f, void *fn)
{
    uint8_t *t = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD old;
    if (!t) return NULL;
    memcpy(t, f, 7);
    t[7] = 0xE9;
    *(int32_t *)(t + 8) = (int32_t)((f + 7) - (t + 12));
    FlushInstructionCache(GetCurrentProcess(), t, 12);
    if (!VirtualProtect(f, 7, PAGE_EXECUTE_READWRITE, &old)) { VirtualFree(t, 0, MEM_RELEASE); return NULL; }
    f[0] = 0xE9;
    *(int32_t *)(f + 1) = (int32_t)((uint8_t *)fn - (f + 5));
    f[5] = 0x90; f[6] = 0x90;
    VirtualProtect(f, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 7);
    return t;
}

static int site_ok(uint8_t *f, const char *key)
{
    const char *k;
    if (IsBadReadPtr(f, 18) || memcmp(f, k_prologue, 8) != 0 || memcmp(f + 12, k_after, 6) != 0) return 0;
    k = (const char *)(uintptr_t)*(uint32_t *)(f + 8);
    return !IsBadStringPtrA(k, 16) && !strcmp(k, key);
}

void avp2m_browser_safety(int on, void (*log)(const char *))
{
    static HMODULE told;
    HMODULE m;
    uint8_t *b, *fs, *fi;
    int ex = avp2m_engine_build();
    g_on = on != 0;
    g_log = log;
    if (!on || ex < 0 || ex > 1) return;
    m = GetModuleHandleA("cshell.dll");
    if (!m) return;
    b = (uint8_t *)m;
    {
        int r, found = 0;
        for (r = 0; r < 2 && k_browser_rows[ex][r] >= 0; r++) {
            fs = b + k_browser[k_browser_rows[ex][r]].getstr;
            fi = b + k_browser[k_browser_rows[ex][r]].getint;
            if (!IsBadReadPtr(fs, 5) && fs[0] == 0xE9 && fs + 5 + *(int32_t *)(fs + 1) == (uint8_t *)my_getstr) return;   /* done */
            if (site_ok(fs, "hostaddr") && site_ok(fi, "ping")) { found = 1; break; }
        }
        if (!found) fs = NULL;
    }
    if (!fs) {
        if (log && told != m) log("browser safety: GameSpy value functions not recognised (replaced by a patch?), not applied");
        told = m;
        return;
    }
    g_getstr = (GetStrFn)hook(fs, (void *)my_getstr);
    g_getint = (GetIntFn)hook(fi, (void *)my_getint);
    if (log && g_getstr && g_getint)
        log("browser safety: server texts cut to 80 characters, race numbers checked (avp2m_browsersafety)");
}
