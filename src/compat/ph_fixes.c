/*
 * Primal Hunt gameplay bugs that are one or two instructions (avp2src RETAIL_BUGS; their fixes M-B56, M-B54,
 * M-B81, M-B80). Primal Hunt only: AvP2's code does not have these functions or these bugs.
 *
 *   recoil   PHCShell CameraMgrFX_RecoilUpdate (0x10069E80): while the recoil effect runs, the first-person
 *            weapon is moved by the camera's recoil offset *plus* 0.95 on each axis ("vPos += 0.95f"), not by
 *            the offset scaled by 0.95. Its three "fadd dword [0.95]" become "fmul dword [0.95]".
 *   cloak    PHCShell CWeaponModel::UpdateWeaponModel (0x100B46C2): the cloaked weapon's 0.35 visibility floor
 *            reads and writes the colour's red, not its alpha, so a cloaked weapon could vanish (and redden).
 *            The two stack offsets of r ([esp+0x40]) become a's ([esp+0x2C]).
 *   fog      PHObject VolumetricFog::OnUpdate (0x1015B9E0): a fading fog volume is coloured (blue, green, blue).
 *            The red argument (it pushed blue again, with a dead store before) becomes "push dword [esi+0x64]".
 *   turrets  PHObject CPlayerObj::RemoveTurret (0x10116AC0): the count is lowered before the slots above are
 *            moved down, and the loop also stops at count - 1: the last carried turret drops off the list
 *            (losing one of two turrets left none). The two "dec" of the loop bound go.
 *
 * Not done: "a tentacle's attack and burrow updates are swapped". In our Primal Hunt Object.lto the jump table
 * already sends state 3 (Burrow) to the update that waits for the burrow timer (+0x60) and state 4 (StartAttack)
 * to the one that waits for the attack timer (+0x64), so there is nothing to change.
 *
 * Every site is checked byte for byte (without the relocated addresses) before any is changed; the cvar
 * switches the bytes back and forth. cshell.dll and Object.lto are found by their exports.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "ph_fixes.h"
#include "timing_fixes.h"

enum { MOD_CSHELL, MOD_OBJECT };

typedef struct PhSite {
    int mod;
    uint32_t rva;              /* start of the checked window */
    const char *window;        /* hex: the stock bytes there */
    int at;                    /* offset of the changed bytes in the window */
    const char *patch;         /* hex: the new bytes */
    const char *what;
} PhSite;

static const PhSite k_ph[] = {
    { MOD_CSHELL, 0x0006A071, "d9442414d805", 5, "0d", "recoil" },
    { MOD_CSHELL, 0x0006A07B, "d9442418d805", 5, "0d", "recoil" },
    { MOD_CSHELL, 0x0006A099, "d944241cd805", 5, "0d", "recoil" },
    { MOD_CSHELL, 0x000B46BA, "f7c700080000741bd9442440", 11, "2c", "cloak" },
    { MOD_CSHELL, 0x000B46D1, "740ac74424403333b33e", 5, "2c", "cloak" },
    { MOD_OBJECT, 0x0015BA43, "505289442410508b460850", 2, "ff76649090", "fog" },
    { MOD_OBJECT, 0x00116B4B, "8b85841e0000483bf87d4c", 6, "90", "turrets" },
    { MOD_OBJECT, 0x00116B92, "8b95841e00004783c6084a3bfa7cb6", 10, "90", "turrets" },
};
#define NSITES (int)(sizeof k_ph / sizeof k_ph[0])

static int unhex(const char *h, uint8_t *out, int max)
{
    int n = 0;
    while (h[0] && h[1] && n < max) {
        unsigned v;
        char b[3] = { h[0], h[1], 0 };
        v = (unsigned)strtoul(b, NULL, 16);
        out[n++] = (uint8_t)v;
        h += 2;
    }
    return n;
}

static HMODULE module_with_export(const char *name, const char *export_name)
{
    HMODULE mods[256];
    DWORD need = 0, i;
    HMODULE m = GetModuleHandleA(name);
    BOOL (WINAPI *enum_mods)(HANDLE, HMODULE *, DWORD, LPDWORD);
    if (m && GetProcAddress(m, export_name)) return m;
    enum_mods = (BOOL (WINAPI *)(HANDLE, HMODULE *, DWORD, LPDWORD))(void *)
        GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32EnumProcessModules");
    if (!enum_mods || !enum_mods(GetCurrentProcess(), mods, sizeof mods, &need)) return NULL;
    for (i = 0; i < need / sizeof(HMODULE) && i < 256; i++)
        if (GetProcAddress(mods[i], export_name)) return mods[i];
    return NULL;
}

static void put(uint8_t *at, const uint8_t *b, int n)
{
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(at, b, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

/* 1: all sites of this module are stock, 2: all are patched, 0: anything else (leave it alone). */
static int module_state(uint8_t *base, int mod)
{
    int i, stock = 1, patched = 1;
    for (i = 0; i < NSITES; i++) {
        uint8_t win[32], pat[8];
        int n, np;
        if (k_ph[i].mod != mod) continue;
        n = unhex(k_ph[i].window, win, sizeof win);
        np = unhex(k_ph[i].patch, pat, sizeof pat);
        if (IsBadReadPtr(base + k_ph[i].rva, n)) return 0;
        if (memcmp(base + k_ph[i].rva, win, n) != 0) stock = 0;
        if (memcmp(base + k_ph[i].rva, win, k_ph[i].at) != 0 ||
            memcmp(base + k_ph[i].rva + k_ph[i].at, pat, np) != 0 ||
            memcmp(base + k_ph[i].rva + k_ph[i].at + np, win + k_ph[i].at + np, n - k_ph[i].at - np) != 0)
            patched = 0;
    }
    return stock ? 1 : patched ? 2 : 0;
}

static void apply(uint8_t *base, int mod, int on)
{
    int i;
    for (i = 0; i < NSITES; i++) {
        uint8_t win[32], pat[8];
        int np;
        if (k_ph[i].mod != mod) continue;
        unhex(k_ph[i].window, win, sizeof win);
        np = unhex(k_ph[i].patch, pat, sizeof pat);
        put(base + k_ph[i].rva + k_ph[i].at, on ? pat : win + k_ph[i].at, np);
    }
}

void avp2m_ph_fixes(int on, void (*log)(const char *))
{
    static HMODULE told[2];
    static const char *names[2] = { "cshell.dll", "object.lto" };
    static const char *exports[2] = { "GetClientShellFunctions", "GetServerShellFunctions" };
    int mod;
    if (avp2m_engine_build() != 1) return;   /* Primal Hunt only */
    for (mod = 0; mod < 2; mod++) {
        HMODULE m = module_with_export(names[mod], exports[mod]);
        int st;
        if (!m) continue;
        st = module_state((uint8_t *)m, mod);
        if (st == 0) {
            if (log && told[mod] != m)
                log(mod == MOD_CSHELL ? "Primal Hunt fixes: PHCShell not recognised, recoil and cloak fixes not applied"
                                      : "Primal Hunt fixes: PHObject not recognised, fog and turret fixes not applied");
            told[mod] = m;
            continue;
        }
        if ((st == 1) == (on != 0)) {   /* stock and wanted on, or patched and wanted off */
            apply((uint8_t *)m, mod, on);
            if (log && on)
                log(mod == MOD_CSHELL ? "Primal Hunt fixes: weapon recoil offset, cloaked weapon visibility floor"
                                      : "Primal Hunt fixes: fading fog colour, carried turrets list");
        }
    }
}
