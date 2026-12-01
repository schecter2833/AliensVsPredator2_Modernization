/*
 * Safety of a game you host (listen server): three retail bugs of the game's server code, Object.lto
 * (avp2src RETAIL_BUGS, fixed there as M-B86, M-32 and M-31).
 *
 *   commands  A client can send MID_CONSOLE_TRIGGER (210) and MID_CONSOLE_COMMAND (211): the server sends
 *             the trigger's message to the named objects, or runs the command (CCommandMgr). AvP2 runs both
 *             for any client; Primal Hunt checks the command but not the trigger. A player with a changed
 *             client can open doors, end the level, ... Now both come only from the host's own client
 *             (CIF_LOCAL), as Primal Hunt does for commands.
 *   refusal   VerifyClient refuses a client (wrong password, full server, Primal Hunt's class lock), but the
 *             engine only tells the client, and the client refuses itself. A changed client that ignores
 *             it enters the world. Now a refused client that enters the world anyway is kicked at the
 *             next server update (not during its entry: the engine is in the middle of it).
 *   names     The client's name (MPClientData +0, 32 bytes) is used with strlen/strcpy as the client sent
 *             it; 32 bytes without a terminator are read past. Now byte 31 is set to 0.
 *
 * How: CGameServerShell's vtable in Object.lto is patched in five slots (IServerShell order): 3
 * OnRemoveClient, 4 VerifyClient, 5 OnClientEnterWorld, 11 OnMessage, 15 Update. Each of our functions calls
 * the original. The vtable is found at a fixed RVA per build and recognised by all the original slot values.
 * The engine interface is Object.lto's g_pLTServer; GetClientInfoFlags and KickClient are its function
 * members at +0xEC and +0xF8 (iltserver.h; the same in both games). Object.lto is found by its export
 * GetServerShellFunctions, whatever the name of the engine's temp copy.
 *
 * Only for a server in this process (single player, or a game hosted from the game). A dedicated server
 * (server.dll) does not load the renderer. With avp2m_hostsafety 0 our functions just call the originals.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "host_safety.h"
#include "timing_fixes.h"

#define CIF_LOCAL 1
#define MID_CONSOLE_TRIGGER 210
#define MID_CONSOLE_COMMAND 211

struct HostSites {
    uint32_t vtable;          /* RVA of CGameServerShell's vtable */
    uint32_t slot[16];        /* expected RVAs of the original slots 0..15 (0 = not checked) */
    uint32_t ltserver;        /* RVA of g_pLTServer */
};
static const struct HostSites k_host[2] = {
    { 0x0026D10C,   /* AVP2 1.0.9.6 Object.lto */
      { 0x001169E0, 0x00119640, 0x00116B90, 0x00116BA0, 0x00116BD0, 0x00116C60, 0x00116EA0, 0x00116EE0,
        0x00116F40, 0x001167E0, 0x00152DC0, 0x00117070, 0x00116980, 0x00117B80, 0x00152DC0, 0x00119510 },
      0x002FF6C0 },
    { 0x00287DF8,   /* Primal Hunt Object.lto */
      { 0x000579D0, 0x0005AB80, 0x00057B80, 0x00057B90, 0x00057BC0, 0x00057CA0, 0x00057EE0, 0x00057F20,
        0x00057FA0, 0x000577F0, 0x001EA260, 0x000580E0, 0x000C3F40, 0x00059020, 0x001EA260, 0x0005A990 },
      0x00317F48 },
};

typedef void *HCLIENT;
typedef void (__attribute__((thiscall)) *RemoveFn)(void *self, HCLIENT c);
typedef void (__attribute__((thiscall)) *VerifyFn)(void *self, HCLIENT c, void *data, uint32_t *code);
typedef void *(__attribute__((thiscall)) *EnterFn)(void *self, HCLIENT c, void *data, uint32_t len);
typedef void (__attribute__((thiscall)) *MessageFn)(void *self, HCLIENT c, uint32_t id, void *msg);
typedef void (__attribute__((thiscall)) *UpdateFn)(void *self, float t);

static RemoveFn g_remove;
static VerifyFn g_verify;
static EnterFn g_enter;
static MessageFn g_message;
static UpdateFn g_update;
static void **g_ltserver;            /* &g_pLTServer in Object.lto */
static volatile int g_on;
static void (*g_log)(const char *);
static unsigned long g_dropped, g_kicked;

#define MAXC 32
static HCLIENT g_refused[MAXC], g_kick[MAXC];

static void list_del(HCLIENT *l, HCLIENT c) { int i; for (i = 0; i < MAXC; i++) if (l[i] == c) l[i] = NULL; }
static int list_has(HCLIENT *l, HCLIENT c) { int i; for (i = 0; i < MAXC; i++) if (l[i] == c) return 1; return 0; }
static int list_add(HCLIENT *l, HCLIENT c)
{
    int i;
    if (list_has(l, c)) return 1;
    for (i = 0; i < MAXC; i++) if (!l[i]) { l[i] = c; return 1; }
    return 0;
}

static void *server_member(uint32_t off)
{
    uint8_t *s = g_ltserver ? (uint8_t *)*g_ltserver : NULL;
    return s ? *(void **)(s + off) : NULL;
}
static int is_local(HCLIENT c)
{
    uint32_t (__cdecl *flags)(HCLIENT) = (uint32_t (__cdecl *)(HCLIENT))server_member(0xEC);
    return !c || !flags || (flags(c) & CIF_LOCAL);   /* in doubt (no interface yet), as stock */
}
static void kick(HCLIENT c)
{
    void (__cdecl *k)(HCLIENT) = (void (__cdecl *)(HCLIENT))server_member(0xF8);
    if (k) { k(c); g_kicked++; }
}
static void cut_name(void *data) { if (data) ((char *)data)[31] = 0; }

static void __attribute__((thiscall)) my_remove(void *self, HCLIENT c)
{
    list_del(g_refused, c);
    list_del(g_kick, c);
    g_remove(self, c);
}

static void __attribute__((thiscall)) my_verify(void *self, HCLIENT c, void *data, uint32_t *code)
{
    if (g_on) cut_name(data);
    list_del(g_refused, c);
    g_verify(self, c, data, code);
    if (g_on && code && *code && !is_local(c)) list_add(g_refused, c);
}

static void *__attribute__((thiscall)) my_enter(void *self, HCLIENT c, void *data, uint32_t len)
{
    if (g_on) {
        if (len >= 32) cut_name(data);
        if (list_has(g_refused, c) && !is_local(c)) {
            if (!list_add(g_kick, c)) kick(c);
            if (g_log) g_log("host safety: a client the server refused entered the world anyway: kicked");
        }
    }
    return g_enter(self, c, data, len);
}

static void __attribute__((thiscall)) my_message(void *self, HCLIENT c, uint32_t id, void *msg)
{
    uint8_t mid = (uint8_t)id;
    if (g_on && (mid == MID_CONSOLE_TRIGGER || mid == MID_CONSOLE_COMMAND) && !is_local(c)) {
        if (g_dropped++ < 5 && g_log)
            g_log(mid == MID_CONSOLE_COMMAND ? "host safety: a console command from another player was ignored"
                                             : "host safety: a console trigger from another player was ignored");
        return;
    }
    g_message(self, c, id, msg);
}

static void __attribute__((thiscall)) my_update(void *self, float t)
{
    int i;
    g_update(self, t);
    for (i = 0; i < MAXC; i++) {
        if (g_kick[i]) {
            HCLIENT c = g_kick[i];
            g_kick[i] = NULL;
            list_del(g_refused, c);
            kick(c);
        }
    }
}

static HMODULE find_object_module(void)
{
    HMODULE mods[256];
    DWORD need = 0, i;
    HMODULE m = GetModuleHandleA("object.lto");
    BOOL (WINAPI *enum_mods)(HANDLE, HMODULE *, DWORD, LPDWORD);
    if (m && GetProcAddress(m, "GetServerShellFunctions")) return m;
    enum_mods = (BOOL (WINAPI *)(HANDLE, HMODULE *, DWORD, LPDWORD))(void *)
        GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32EnumProcessModules");
    if (!enum_mods || !enum_mods(GetCurrentProcess(), mods, sizeof mods, &need)) return NULL;
    for (i = 0; i < need / sizeof(HMODULE) && i < 256; i++)
        if (GetProcAddress(mods[i], "GetServerShellFunctions")) return mods[i];
    return NULL;
}

static void set_slot(void **vt, int i, void *fn)
{
    DWORD old;
    if (!VirtualProtect(&vt[i], sizeof(void *), PAGE_READWRITE, &old)) return;
    vt[i] = fn;
    VirtualProtect(&vt[i], sizeof(void *), old, &old);
}

void avp2m_host_safety(int on, void (*log)(const char *))
{
    HMODULE m;
    uint8_t *b;
    void **vt;
    const struct HostSites *s;
    int ex = avp2m_engine_build(), i;
    g_on = on != 0;
    g_log = log;
    if (!on || ex < 0 || ex > 1) return;
    m = find_object_module();
    if (!m) return;
    b = (uint8_t *)m;
    s = &k_host[ex];
    vt = (void **)(b + s->vtable);
    if (IsBadReadPtr(vt, 16 * sizeof(void *))) return;
    if (vt[11] == (void *)my_message) return;   /* done for this load of Object.lto (a new load has fresh slots) */
    for (i = 0; i < 16; i++) {
        if ((uint8_t *)vt[i] != b + s->slot[i]) {
            static HMODULE told;
            if (log && told != m) log("host safety: Object.lto's server shell not recognised, not applied");
            told = m;
            return;
        }
    }
    memset(g_refused, 0, sizeof g_refused);
    memset(g_kick, 0, sizeof g_kick);
    g_ltserver = (void **)(b + s->ltserver);
    g_remove = (RemoveFn)vt[3];
    g_verify = (VerifyFn)vt[4];
    g_enter = (EnterFn)vt[5];
    g_message = (MessageFn)vt[11];
    g_update = (UpdateFn)vt[15];
    set_slot(vt, 3, (void *)my_remove);
    set_slot(vt, 4, (void *)my_verify);
    set_slot(vt, 5, (void *)my_enter);
    set_slot(vt, 11, (void *)my_message);
    set_slot(vt, 15, (void *)my_update);
    if (log) log("host safety: console commands and triggers from the host only, refused clients kicked, names cut to 31 characters (avp2m_hostsafety)");
}
