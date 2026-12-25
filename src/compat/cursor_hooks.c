/*
 * Cursor API hooks for the original modules (lithtech.exe, cshell.dll).
 *
 * The engine reads the mouse through DirectInput and only touches the Windows
 * cursor through ClipCursor, SetCursorPos, GetCursorPos, ShowCursor and SetCursor. Those
 * calls assume the window is the size of the game's display mode. In our
 * upscaled borderless fullscreen it isn't, so the renderer gets a chance to
 * map rectangles and points from game pixels to where the game image is
 * actually shown. Every call is also logged (rate-limited) so a single test
 * run shows what the game does with the cursor.
 *
 * Hooks are import-table patches in the loaded game modules; nothing on disk
 * changes. cshell.dll is loaded from a .rez after startup, so
 * avp2m_hook_cursor_apis is cheap to call repeatedly and only patches modules
 * it hasn't seen.
 */
#include <windows.h>
#include <psapi.h>
#include <stdint.h>
#include <string.h>
#include "cursor_hooks.h"

static cursor_log_fn g_log;
static cursor_map_fn g_map;
static void *g_map_user;
static HMODULE g_self;

typedef BOOL (WINAPI *ClipCursor_t)(const RECT *);
typedef BOOL (WINAPI *SetCursorPos_t)(int, int);
typedef int  (WINAPI *ShowCursor_t)(BOOL);
typedef HCURSOR (WINAPI *SetCursor_t)(HCURSOR);
typedef BOOL (WINAPI *GetCursorPos_t)(POINT *);

static ClipCursor_t   real_ClipCursor;
static SetCursorPos_t real_SetCursorPos;
static ShowCursor_t   real_ShowCursor;
static SetCursor_t    real_SetCursor;
static GetCursorPos_t real_GetCursorPos;

static volatile LONG g_ncalls[5];
static volatile LONG g_show_count;     /* game's view: last ShowCursor result */
static volatile LONG g_last_cursor;    /* last cursor handle the game set */
static volatile LONG g_free;           /* the renderer's dev panel has the cursor: the game may not move or clip it */

void avp2m_cursor_set_free(int on) { InterlockedExchange(&g_free, on != 0); if (on && real_ClipCursor) real_ClipCursor(NULL); }

/* Log the first 8 calls of each kind, then calls 16, 32, 64, ... */
static int want_log(int kind, LONG *n)
{
    *n = InterlockedIncrement(&g_ncalls[kind]);
    return g_log && (*n <= 8 || (*n & (*n - 1)) == 0);
}

static BOOL WINAPI hook_ClipCursor(const RECT *r)
{
    RECT m;
    char b[160];
    LONG n;
    if (g_free) return TRUE;
    if (!r) {
        if (want_log(0, &n)) { wsprintfA(b, "ClipCursor(NULL) [call %ld]", n); g_log(b); }
        return real_ClipCursor(NULL);
    }
    m = *r;
    if (g_map) g_map(g_map_user, CURSOR_MAP_RECT, (long *)&m);
    if (want_log(0, &n)) {
        wsprintfA(b, "ClipCursor(%ld,%ld,%ld,%ld) -> %ld,%ld,%ld,%ld [call %ld]", r->left, r->top, r->right, r->bottom,
                  m.left, m.top, m.right, m.bottom, n);
        g_log(b);
    }
    return real_ClipCursor(&m);
}

static BOOL WINAPI hook_SetCursorPos(int x, int y)
{
    long p[2];
    char b[120];
    LONG n;
    if (g_free) return TRUE;
    p[0] = x; p[1] = y;
    if (g_map) g_map(g_map_user, CURSOR_MAP_POINT, p);
    if (want_log(1, &n)) { wsprintfA(b, "SetCursorPos(%d,%d) -> %ld,%ld [call %ld]", x, y, p[0], p[1], n); g_log(b); }
    return real_SetCursorPos((int)p[0], (int)p[1]);
}

static int WINAPI hook_ShowCursor(BOOL show)
{
    int r = real_ShowCursor(show);
    char b[80];
    LONG n;
    InterlockedExchange(&g_show_count, r);
    if (want_log(2, &n)) { wsprintfA(b, "ShowCursor(%d) = %d [call %ld]", show, r, n); g_log(b); }
    return r;
}

static HCURSOR WINAPI hook_SetCursor(HCURSOR c)
{
    char b[80];
    LONG n;
    InterlockedExchange(&g_last_cursor, (LONG)(intptr_t)c);
    if (want_log(3, &n)) { wsprintfA(b, "SetCursor(%08lX) [call %ld]", (unsigned long)(uintptr_t)c, n); g_log(b); }
    return real_SetCursor(c);
}

/* The game reads the cursor in its own pixels (menus); map back from where the image is shown. */
static BOOL WINAPI hook_GetCursorPos(POINT *pt)
{
    BOOL r = real_GetCursorPos(pt);
    long p[2];
    char b[120];
    LONG n;
    if (!r || !pt || !g_map) return r;
    p[0] = pt->x; p[1] = pt->y;
    g_map(g_map_user, CURSOR_UNMAP_POINT, p);
    if (want_log(4, &n)) { wsprintfA(b, "GetCursorPos %ld,%ld -> %ld,%ld [call %ld]", pt->x, pt->y, p[0], p[1], n); g_log(b); }
    pt->x = p[0]; pt->y = p[1];
    return r;
}

/* AVP2's 2018 community client (AVP2P5.REZ) turns the view by raw mouse input (WM_INPUT). While the renderer's
   dev panel has the cursor, the mouse reports no motion and no buttons to it. */
typedef UINT (WINAPI *GetRawInputData_t)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
static GetRawInputData_t real_GetRawInputData;
static UINT WINAPI hook_GetRawInputData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT hdr)
{
    UINT r = real_GetRawInputData(h, cmd, data, size, hdr);
    if (g_free && data && cmd == RID_INPUT && r != (UINT)-1 && r >= sizeof(RAWINPUTHEADER)) {
        RAWINPUT *ri = (RAWINPUT *)data;
        if (ri->header.dwType == RIM_TYPEMOUSE && r >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
            ri->data.mouse.lLastX = 0;
            ri->data.mouse.lLastY = 0;
            ri->data.mouse.usButtonFlags = 0;
            ri->data.mouse.usButtonData = 0;
        }
    }
    return r;
}

/* 1: path is under the Windows folder (System32, SysWOW64): the system's own dinput.dll, not a game's proxy */
static int in_windows_dir(const char *path)
{
    char win[MAX_PATH];
    UINT n = GetWindowsDirectoryA(win, sizeof win);
    return n && n < sizeof win && !_strnicmp(path, win, n) && (path[n] == '\\' || !path[n]);
}

/* Replace one import of a module (from dll). Returns 1 if patched. */
int avp2m_patch_import(HMODULE mod, const char *dll, const char *name, void *hook, void **orig)
{
    uint8_t *base = (uint8_t *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS32 *nt;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    DWORD rva;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return 0;
    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + rva); imp->Name; imp++) {
        IMAGE_THUNK_DATA32 *names, *addrs;
        if (lstrcmpiA((const char *)(base + imp->Name), dll)) continue;
        names = (IMAGE_THUNK_DATA32 *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        addrs = (IMAGE_THUNK_DATA32 *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, addrs++) {
            IMAGE_IMPORT_BY_NAME *ibn;
            DWORD old;
            if (names->u1.Ordinal & IMAGE_ORDINAL_FLAG32) continue;
            ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (strcmp((const char *)ibn->Name, name)) continue;
            if ((void *)(uintptr_t)addrs->u1.Function == hook) return 0;
            if (orig && !*orig) *orig = (void *)(uintptr_t)addrs->u1.Function;
            if (!VirtualProtect(&addrs->u1.Function, 4, PAGE_READWRITE, &old)) return 0;
            addrs->u1.Function = (DWORD)(uintptr_t)hook;
            VirtualProtect(&addrs->u1.Function, 4, old, &old);
            return 1;
        }
    }
    return 0;
}

static int patch_import(HMODULE mod, const char *name, void *hook, void **orig)
{
    return avp2m_patch_import(mod, "user32.dll", name, hook, orig);
}

void avp2m_cursor_hooks_init(cursor_log_fn log, cursor_map_fn map, void *user)
{
    HMODULE u32 = GetModuleHandleA("user32.dll");
    g_log = log;
    g_map = map;
    g_map_user = user;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)(void *)avp2m_cursor_hooks_init, &g_self);
    /* fall back to the real functions if a module's import was already bound elsewhere */
    if (!real_ClipCursor)   real_ClipCursor   = (ClipCursor_t)(void *)GetProcAddress(u32, "ClipCursor");
    if (!real_SetCursorPos) real_SetCursorPos = (SetCursorPos_t)(void *)GetProcAddress(u32, "SetCursorPos");
    if (!real_ShowCursor)   real_ShowCursor   = (ShowCursor_t)(void *)GetProcAddress(u32, "ShowCursor");
    if (!real_SetCursor)    real_SetCursor    = (SetCursor_t)(void *)GetProcAddress(u32, "SetCursor");
    if (!real_GetCursorPos) real_GetCursorPos = (GetCursorPos_t)(void *)GetProcAddress(u32, "GetCursorPos");
    if (!real_GetRawInputData) real_GetRawInputData = (GetRawInputData_t)(void *)GetProcAddress(u32, "GetRawInputData");
}

int avp2m_hook_cursor_apis(void)
{
    static HMODULE seen[64];
    static int nseen;
    HMODULE mods[256];
    DWORD need = 0, i;
    int patched = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return 0;
    if (need > sizeof mods) need = sizeof mods;
    for (i = 0; i < need / sizeof(HMODULE); i++) {
        char path[MAX_PATH], *file;
        int k, known = 0;
        if (mods[i] == g_self) continue;
        for (k = 0; k < nseen; k++) if (seen[k] == mods[i]) { known = 1; break; }
        if (known) continue;
        if (!GetModuleFileNameA(mods[i], path, sizeof path)) continue;
        file = strrchr(path, '\\');
        file = file ? file + 1 : path;
        /* Primal Hunt's community client (phcli.dll, loaded by the dinput.dll in its folder) turns the view by raw
           mouse input too: only that import, so the dev panel can hold the view still */
        if (!lstrcmpiA(file, "phcli.dll") || (!lstrcmpiA(file, "dinput.dll") && !in_windows_dir(path))) {
            if (nseen < 64) seen[nseen++] = mods[i];
            patched += patch_import(mods[i], "GetRawInputData", (void *)hook_GetRawInputData, (void **)&real_GetRawInputData);
            if (g_log) { char b[MAX_PATH + 40]; wsprintfA(b, "cursor hooks: %s, %d imports patched so far", file, patched); g_log(b); }
            continue;
        }
        /* only the game's own modules: the engine and the client shell */
        if (lstrcmpiA(file, "lithtech.exe") && lstrcmpiA(file, "cshell.dll")) continue;
        if (nseen < 64) seen[nseen++] = mods[i];
        patched += patch_import(mods[i], "ClipCursor", (void *)hook_ClipCursor, (void **)&real_ClipCursor);
        patched += patch_import(mods[i], "SetCursorPos", (void *)hook_SetCursorPos, (void **)&real_SetCursorPos);
        patched += patch_import(mods[i], "ShowCursor", (void *)hook_ShowCursor, (void **)&real_ShowCursor);
        patched += patch_import(mods[i], "SetCursor", (void *)hook_SetCursor, (void **)&real_SetCursor);
        /* only the client shell: the engine centres the cursor in real window pixels */
        if (!lstrcmpiA(file, "cshell.dll")) {
            patched += patch_import(mods[i], "GetCursorPos", (void *)hook_GetCursorPos, (void **)&real_GetCursorPos);
            patched += patch_import(mods[i], "GetRawInputData", (void *)hook_GetRawInputData, (void **)&real_GetRawInputData);
        }
        if (g_log) { char b[MAX_PATH + 40]; wsprintfA(b, "cursor hooks: %s, %d imports patched so far", file, patched); g_log(b); }
    }
    return patched;
}

int avp2m_game_cursor_visible(void)
{
    return g_show_count >= 0 && g_last_cursor != 0;
}

int avp2m_game_cursor_started(void)
{
    return g_ncalls[2] > 0;
}
