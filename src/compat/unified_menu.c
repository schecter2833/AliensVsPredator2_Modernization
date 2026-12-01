/*
 * One game: AvP2's three campaigns in Primal Hunt's single-player menu.
 *
 * Primal Hunt already loads all of AvP2's data (its launcher puts AvP2's .rez files first), and its game code
 * plays AvP2's levels. What it lacks is the way there: its mission list and its menu know only its own three
 * campaigns. The launcher supplies a merged Attributes\Missions.txt (Primal Hunt's 21 missions as shipped, then
 * AvP2's 53 campaign missions as 21-73), so finishing an AvP2 level leads to the next one. This file adds the
 * menu part, in PHCShell.dll in memory, with avp2m_unified 1 (which the launcher sets with the merged list):
 *
 *   - The single-player menu (CFolderSingle::Build) gets three more links before "Warp": AVP2 Marine, AVP2
 *     Predator, AVP2 Alien. Their labels are string ids 47000-47005, which the engine's FormatString answers from here
 *     (hooked in the client interface's vtable); the game's string table has no such text.
 *   - Choosing one (CFolderSingle::OnCommand) remembers the AvP2 campaign and opens the same species folder as
 *     Corporate / Predator / Predalien.
 *   - While that folder has the focus (CFolderCampaignLevel::OnFocus), the species' campaign in the mission
 *     manager (CMissionMgr +0x1178, 0x1FC bytes each) holds AvP2's seven chapters instead of Primal Hunt's, and
 *     all chapters are shown (m_bShowAllMissions, +0xB3C): Primal Hunt's profile only records its own
 *     campaigns' progress. Leaving the folder puts Primal Hunt's campaign back. "Launch" then starts the chapter
 *     through the merged mission list, as for Primal Hunt's own.
 *   - At the end of an AvP2 level, CInterfaceMgr::HandleMissionStatus would write the profile's progress of the
 *     species (and, at a campaign's end, Primal Hunt's "game won" state) as if it were Primal Hunt's campaign. For
 *     missions 21 and above (AvP2's) it is not called.
 *
 * Every patched place is checked first (call targets, vtable slots, the bytes around), for the PHCShell.dll of
 * Primal Hunt 1.0.2.2. With the cvar 0 the hooks do exactly what the game did.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "unified_menu.h"
#include "cursor_hooks.h"
#include "timing_fixes.h"

/* PHCShell.dll RVAs (preferred base 0x10000000) */
#define R_ADDLINK          0x00006FD0u   /* CBaseFolder::AddLink(stringId, cmd, helpId) */
#define R_WARP_CALL        0x0002FE3Du   /* call AddLink for "Warp" in CFolderSingle::Build */
#define R_SINGLE_VT        0x001AEA88u   /* CFolderSingle vtable */
#define R_SINGLE_ONCMD     0x0002FE50u
#define R_LEVEL_VT         0x001AD54Cu   /* CFolderCampaignLevel vtable */
#define R_LEVEL_ONFOCUS    0x0000A1D0u
#define R_STATUS_CALL      0x00041D0Cu   /* call HandleMissionStatus */
#define R_STATUS           0x00041E00u
#define OFF_NEXTLINK 0xE8u        /* CBaseFolder::m_nNextLink */
#define OFF_FIXED 0x48u           /* CBaseFolder::m_fixedControlArray (begin, end) */
#define COLUMN_GAP 48
#define R_MISSIONMGR       0x001F7B20u   /* g_pMissionMgr */
#define R_LTCLIENT         0x001F7024u   /* g_pLTClient */
#define OFF_CAMPAIGNS      0x1178
#define CAMPAIGN_SIZE      0x1FC
#define OFF_SPECIES        0xAAC          /* CFolderCampaignLevel::m_Species */
#define OFF_SHOWALL        0xB3C          /* CFolderCampaignLevel::m_bShowAllMissions */
#define OFF_PREVMISSION    0x342FC        /* CInterfaceMgr::m_nPrevMissionId */
#define PH_MISSIONS        21             /* Primal Hunt's own Mission0..20 come first in the merged list */

#define ID_LABEL           47000          /* 47000-47002 labels, 47003-47005 help */
#define CMD_BASE           0x7A00         /* our commands: CMD_BASE + the stock command (0x13 Marine, 0x14 Predator, 0x15 Alien) */

enum { ALIEN = 0, MARINE = 1, PREDATOR = 2 };

typedef struct { int32_t name_id, desc_id; char world[64]; } MissionStart;
typedef struct { int32_t n; MissionStart m[7]; } Campaign;

/* Attributes\Missions.txt of AvP2 1.0.9.6: [CampaignAlien], [CampaignMarine], [CampaignPredator] */
static const Campaign k_avp2[3] = {
    { 7, { { 2500, 2600, "Worlds\\SinglePlayer\\A_Open" }, { 2501, 2601, "Worlds\\SinglePlayer\\a2s1" },
           { 2502, 2602, "Worlds\\SinglePlayer\\a3s1" }, { 2503, 2603, "Worlds\\SinglePlayer\\a4_open" },
           { 2504, 2604, "Worlds\\SinglePlayer\\a5s1" }, { 2505, 2605, "Worlds\\SinglePlayer\\a6s1" },
           { 2506, 2606, "Worlds\\SinglePlayer\\a7s1" } } },
    { 7, { { 2510, 2610, "Worlds\\SinglePlayer\\m_open" }, { 2511, 2611, "Worlds\\SinglePlayer\\m2s1" },
           { 2512, 2612, "Worlds\\SinglePlayer\\m3_open" }, { 2513, 2613, "Worlds\\SinglePlayer\\M4_Open" },
           { 2514, 2614, "Worlds\\SinglePlayer\\m5s1" }, { 2515, 2615, "Worlds\\SinglePlayer\\m6s1" },
           { 2516, 2616, "Worlds\\SinglePlayer\\m7s1" } } },
    { 7, { { 2520, 2620, "Worlds\\SinglePlayer\\p_open" }, { 2521, 2621, "Worlds\\SinglePlayer\\p2s1" },
           { 2522, 2622, "Worlds\\SinglePlayer\\p3s1" }, { 2523, 2623, "Worlds\\SinglePlayer\\p4s1" },
           { 2524, 2624, "Worlds\\SinglePlayer\\p5s1" }, { 2525, 2625, "Worlds\\SinglePlayer\\p6s1" },
           { 2526, 2626, "Worlds\\SinglePlayer\\p7s1" } } },
};

static const char *const k_text[6] = {
    "AVP2 Marine", "AVP2 Predator", "AVP2 Alien",
    "The original Aliens versus Predator 2 Marine campaign",
    "The original Aliens versus Predator 2 Predator campaign",
    "The original Aliens versus Predator 2 Alien campaign",
};

typedef void *(__attribute__((thiscall)) *AddLinkFn)(void *folder, int32_t str, uint32_t cmd, int32_t help);
typedef uint32_t (__attribute__((thiscall)) *OnCommandFn)(void *folder, uint32_t cmd, uint32_t p1, uint32_t p2);
typedef void (__attribute__((thiscall)) *OnFocusFn)(void *folder, int32_t focus);
typedef int32_t (__attribute__((thiscall)) *StatusFn)(void *imgr);

static uint8_t *g_cs;                /* PHCShell.dll base */
static AddLinkFn g_addlink;
static OnCommandFn g_oncmd;
static OnFocusFn g_onfocus;
static StatusFn g_status;
static volatile int g_on;
static int g_species = -1;           /* the AvP2 campaign chosen in the menu, or -1 */
static int g_swapped = -1;           /* species whose campaign holds AvP2's now */
static Campaign g_saved;
static int32_t g_saved_showall;
static void (*g_log)(const char *);

/* The labels: ILTClient::FormatString (vtable +0xB8, cdecl: this, id, ...) of the engine's client interface
   answers ids 47000-47005 with an HSTRING made by its CreateString (+0xC0, thiscall); other ids go on to the
   engine. (lithtech.exe's LoadStringA can't be used: Primal Hunt's phcli.dll takes it over.) */
void *__cdecl avp2m_unified_text(void *self, int idx)
{
    void *(__attribute__((thiscall)) *create)(void *, const char *) =
        (void *(__attribute__((thiscall)) *)(void *, const char *))(*(void ***)self)[0xC0 / 4];
    return create(self, k_text[idx]);
}
__asm__(".text\n.globl _avp2m_unified_format\n_avp2m_unified_format:\n"
        "  movl 8(%esp), %eax\n  subl $47000, %eax\n  cmpl $6, %eax\n  jae 1f\n"
        "  pushl %eax\n  pushl 8(%esp)\n  call _avp2m_unified_text\n  addl $8, %esp\n  ret\n"
        "1:\n  jmp *_g_unified_format_orig\n");
void *g_unified_format_orig;
void avp2m_unified_format(void);

static void hook_format(void)
{
    void ***client = *(void ****)(g_cs + R_LTCLIENT), **vt, **slot;
    DWORD old;
    if (!client || !*client) return;
    vt = *client;
    slot = &vt[0xB8 / 4];
    if (*slot == (void *)avp2m_unified_format) return;
    g_unified_format_orig = *slot;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return;
    *slot = (void *)avp2m_unified_format;
    VirtualProtect(slot, 4, old, &old);
    if (g_log) g_log("unified menu: labels from ILTClient::FormatString");
}

/* In place of AddLink("Warp") in CFolderSingle::Build: our three links first. */
/* Lay the three AVP2 links out as a second column: each one on the row of
   the stock link for the same species (Corporate, Predator, Predalien),
   to the right of the widest of them.  Links are fixed controls, so the
   position set here is where they stay (CLTGUICtrl::m_pos at +0x20). */
typedef int (__attribute__((thiscall)) *ctrl_width_fn)(void *);
static void second_column(void *folder, uint8_t *mine[3], const uint32_t stock[3])
{
    uint8_t **arr = *(uint8_t ***)((uint8_t *)folder + OFF_FIXED);
    uint8_t **end = *(uint8_t ***)((uint8_t *)folder + OFF_FIXED + 4);
    uint8_t *theirs[3] = { 0, 0, 0 };
    int right = 0, i;
    char msg[200];
    if (!arr || end < arr || end - arr > 256) return;
    for (; arr < end; arr++) {
        uint8_t *c = *arr;
        if (!c) continue;
        for (i = 0; i < 3; i++)
            if (*(uint32_t *)(c + 0x8) == stock[i] && !theirs[i]) theirs[i] = c;
    }
    for (i = 0; i < 3; i++) {
        int w, x;
        if (!theirs[i] || !mine[i]) {
            if (g_log) g_log("unified menu: stock campaign link not found; AVP2 links left where AddLink put them");
            return;
        }
        w = ((ctrl_width_fn)(*(void ***)theirs[i])[0x14 / 4])(theirs[i]);
        x = *(int32_t *)(theirs[i] + 0x20) + (w > 0 && w < 640 ? w : 0);
        if (x > right) right = x;
    }
    right += COLUMN_GAP;
    for (i = 0; i < 3; i++) {
        *(int32_t *)(mine[i] + 0x20) = right;
        *(int32_t *)(mine[i] + 0x24) = *(int32_t *)(theirs[i] + 0x24);
    }
    if (g_log) {
        wsprintfA(msg, "unified menu: AVP2 links placed at x %d, rows %d/%d/%d (stock links at x %d)",
                  right, *(int32_t *)(mine[0] + 0x24), *(int32_t *)(mine[1] + 0x24),
                  *(int32_t *)(mine[2] + 0x24), *(int32_t *)(theirs[0] + 0x20));
        g_log(msg);
    }
}

static void *__attribute__((thiscall)) my_warp_link(void *folder, int32_t str, uint32_t cmd, int32_t help)
{
    {
        char msg[160];
        wsprintfA(msg, "unified menu: single-player menu being built (folder %p, on %d)", folder, g_on);
        if (g_log) g_log(msg);
    }
    if (g_on) hook_format();
    if (g_on) {
        static const uint32_t stock[3] = { 0x13, 0x14, 0x15 };   /* Marine, Predator, Alien */
        static const int32_t fx[3] = { 1, 2, 3 };                  /* the species picture (Param1), as the stock links */
        uint8_t *mine[3];
        int i;
        for (i = 0; i < 3; i++) {
            uint8_t *c = (uint8_t *)g_addlink(folder, ID_LABEL + i, CMD_BASE + stock[i], ID_LABEL + 3 + i);
            if (c) *(int32_t *)(c + 0xC) = fx[i];
            mine[i] = c;
        }
        /* AddLink took link slots 4-6 of the folder's 6 (m_nNextLink at +0xE8):
           give them back, so Warp keeps its own slot 4 and nothing reads past
           the end of m_LinkPos. */
        *(int32_t *)((uint8_t *)folder + OFF_NEXTLINK) -= 3;
        second_column(folder, mine, stock);
    }
    return g_addlink(folder, str, cmd, help);
}

/* The species model beside the menu: CFolderSingle::Render (slot 7) shows the
   ScaleFX named in the folder's m_FXNames for the selected link.  While one
   of the AVP2 links is selected, lend it AVP2's names (still defined in
   Primal Hunt's FX.txt), and forget the last model shown whenever the
   selection moves between the two columns, so it is made again. */
#define R_GETCONTROL 0x000032B0u  /* CBaseFolder::GetControl(index), thiscall */
#define OFF_SELECTION 0xD0u       /* CBaseFolder::m_nSelection */
#define OFF_LASTCHAR 0xAB0u
#define OFF_FXNAMES 0xABCu        /* MarineFX, PredatorFX0, AlienFX, PredatorFX1; 128 bytes each */
typedef int (__attribute__((thiscall)) *render_fn)(void *, void *);
typedef uint8_t *(__attribute__((thiscall)) *getctrl_fn)(void *, int32_t);
static render_fn g_render;
static int g_model_ours = -1;
static int __attribute__((thiscall)) my_render(void *folder, void *surf)
{
    static const char k_names[4][16]  /* Sp_AVP2Drone: AVP2's Sp_Drone, added by the merge (PH redefines Sp_Drone as the predalien) */ = { "Sp_Marine", "Sp_Predator", "Sp_AVP2Drone", "Sp_Laser" };
    uint8_t *f = (uint8_t *)folder;
    uint8_t *sel = ((getctrl_fn)(g_cs + R_GETCONTROL))(folder, *(int32_t *)(f + OFF_SELECTION));
    uint32_t cmd = sel ? *(uint32_t *)(sel + 0x8) : 0;
    int ours = g_on && cmd >= CMD_BASE + 0x13 && cmd <= CMD_BASE + 0x15;
    char keep[4][128];
    int r;
    if (ours != g_model_ours) {
        *(int32_t *)(f + OFF_LASTCHAR) = -1;
        g_model_ours = ours;
    }
    if (!ours) return g_render(folder, surf);
    memcpy(keep, f + OFF_FXNAMES, sizeof keep);
    memset(f + OFF_FXNAMES, 0, sizeof keep);
    for (r = 0; r < 4; r++) lstrcpyA((char *)f + OFF_FXNAMES + r * 128, k_names[r]);
    r = g_render(folder, surf);
    memcpy(f + OFF_FXNAMES, keep, sizeof keep);
    {
        static void *last[2] = { (void *)1, (void *)1 };
        void **m = (void **)(f + 0xAB4);   /* m_pModels[2] */
        if (g_log && (m[0] != last[0] || m[1] != last[1])) {
            char msg[160];
            wsprintfA(msg, "unified menu: AVP2 model for link cmd %x: ScaleFX %p / %p (character %d)",
                      cmd, m[0], m[1], *(int32_t *)(f + OFF_LASTCHAR));
            g_log(msg);
            last[0] = m[0]; last[1] = m[1];
        }
    }
    return r;
}

static uint32_t __attribute__((thiscall)) my_oncmd(void *folder, uint32_t cmd, uint32_t p1, uint32_t p2)
{
    if (cmd >= CMD_BASE + 0x13 && cmd <= CMD_BASE + 0x15) {
        static const int species[3] = { MARINE, PREDATOR, ALIEN };
        g_species = species[cmd - CMD_BASE - 0x13];
        return g_oncmd(folder, cmd - CMD_BASE, p1, p2);
    }
    if (cmd >= 0x13 && cmd <= 0x15) g_species = -1;
    return g_oncmd(folder, cmd, p1, p2);
}

static Campaign *campaign_of(int species)
{
    uint8_t *mm = *(uint8_t **)(g_cs + R_MISSIONMGR);
    if (!mm || species < 0 || species > 2) return NULL;
    return (Campaign *)(mm + OFF_CAMPAIGNS + species * CAMPAIGN_SIZE);
}

static void restore(uint8_t *folder)
{
    Campaign *c;
    if (g_swapped < 0) return;
    if ((c = campaign_of(g_swapped)) != NULL) memcpy(c, &g_saved, sizeof g_saved);
    if (folder) *(int32_t *)(folder + OFF_SHOWALL) = g_saved_showall;
    g_swapped = -1;
}

static void __attribute__((thiscall)) my_onfocus(void *folder, int32_t focus)
{
    uint8_t *f = (uint8_t *)folder;
    if (focus) {
        int sp = *(int32_t *)(f + OFF_SPECIES);
        Campaign *c;
        restore(f);
        if (g_on && g_species >= 0 && g_species == sp && (c = campaign_of(sp)) != NULL) {
            memcpy(&g_saved, c, sizeof g_saved);
            memcpy(c, &k_avp2[sp], sizeof *c);
            g_saved_showall = *(int32_t *)(f + OFF_SHOWALL);
            *(int32_t *)(f + OFF_SHOWALL) = 1;
            g_swapped = sp;
        }
        g_onfocus(folder, focus);
    } else {
        g_onfocus(folder, focus);
        restore(f);
    }
}

static int32_t __attribute__((thiscall)) my_status(void *imgr)
{
    if (g_on && *(int32_t *)((uint8_t *)imgr + OFF_PREVMISSION) >= PH_MISSIONS) return 0;   /* an AvP2 mission */
    return g_status(imgr);
}

static uint8_t *call_target(uint8_t *at) { return at + 5 + *(int32_t *)(at + 1); }

static void put_call(uint8_t *at, void *fn)
{
    DWORD old;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    *(int32_t *)(at + 1) = (int32_t)((uint8_t *)fn - (at + 5));
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
}

static void put_slot(void **slot, void *fn)
{
    DWORD old;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return;
    *slot = fn;
    VirtualProtect(slot, 4, old, &old);
}

static int sites_ok(uint8_t *b)
{
    static const uint8_t warp_pre[] = { 0x68, 0x89, 0x00, 0x00, 0x00, 0x6A, 0x11, 0x6A, 0x11, 0x8B, 0xCE, 0xE8 };
    uint8_t *w = b + R_WARP_CALL, *s = b + R_STATUS_CALL;
    void **vs = (void **)(b + R_SINGLE_VT), **vl = (void **)(b + R_LEVEL_VT);
    if (IsBadReadPtr(w - 11, 16) || IsBadReadPtr(s - 2, 7) || IsBadReadPtr(vs, 8) || IsBadReadPtr(vl, 44)) return 0;
    return !memcmp(w - 11, warp_pre, sizeof warp_pre) && call_target(w) == b + R_ADDLINK
        && s[-2] == 0x8B && s[-1] == 0xCE && s[0] == 0xE8 && call_target(s) == b + R_STATUS
        && (uint8_t *)vs[1] == b + R_SINGLE_ONCMD && (uint8_t *)vl[10] == b + R_LEVEL_ONFOCUS;
}

/* CFolderSingle::Build runs when the client shell sets up its menus, right after the engine loads cshell.dll,
   before the first frame: the hooks must be in by then. lithtech.exe's LoadLibraryA is watched for it. */
static HMODULE (WINAPI *g_loadlib)(LPCSTR);
static int (*g_get_on)(void);
static HMODULE WINAPI my_loadlib(LPCSTR name)
{
    HMODULE m = g_loadlib(name);
    if (m && g_get_on && GetProcAddress(m, "GetClientShellFunctions")) avp2m_unified_menu(g_get_on(), g_log);
    return m;
}

void avp2m_unified_watch(int (*get_on)(void), void (*log)(const char *))
{
    g_get_on = get_on;
    g_log = log;
    if (avp2m_engine_build() != 1 || g_loadlib) return;
    if (!avp2m_patch_import(GetModuleHandleA(NULL), "KERNEL32.dll", "LoadLibraryA", (void *)my_loadlib, (void **)&g_loadlib)) {
        if (log) log("unified menu: could not watch LoadLibraryA");
    }
    if (GetModuleHandleA("cshell.dll")) {
        if (log) log("unified menu: cshell.dll was already loaded when the renderer started");
        avp2m_unified_menu(get_on(), log);
    }
}

void avp2m_unified_menu(int on, void (*log)(const char *))
{
    static HMODULE told;
    HMODULE m;
    uint8_t *b;
    g_on = on != 0;
    g_log = log;
    if (!on || avp2m_engine_build() != 1) return;   /* Primal Hunt's game code only */
    m = GetModuleHandleA("cshell.dll");
    if (!m) return;
    b = (uint8_t *)m;
    if (b == g_cs) return;                           /* done for this load */
    if (!sites_ok(b)) {
        if (log && told != m) log("unified menu: PHCShell.dll not recognised, AVP2 campaigns not added");
        told = m;
        return;
    }
    g_cs = b;
    g_species = g_swapped = -1;
    g_addlink = (AddLinkFn)(void *)(b + R_ADDLINK);
    g_status = (StatusFn)(void *)(b + R_STATUS);
    g_oncmd = (OnCommandFn)((void **)(b + R_SINGLE_VT))[1];
    g_onfocus = (OnFocusFn)((void **)(b + R_LEVEL_VT))[10];
    put_call(b + R_WARP_CALL, (void *)my_warp_link);
    put_call(b + R_STATUS_CALL, (void *)my_status);
    put_slot(&((void **)(b + R_SINGLE_VT))[1], (void *)my_oncmd);
    g_render = (render_fn)((void **)(b + R_SINGLE_VT))[7];
    put_slot(&((void **)(b + R_SINGLE_VT))[7], (void *)my_render);
    put_slot(&((void **)(b + R_LEVEL_VT))[10], (void *)my_onfocus);
    if (log) log("unified menu: AVP2 Marine, Predator and Alien campaigns added to the single-player menu (avp2m_unified)");
}
