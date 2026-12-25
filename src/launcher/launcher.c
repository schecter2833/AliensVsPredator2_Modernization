/*
 * AVP2M Launcher: starts Aliens versus Predator 2 or Primal Hunt with the avp2m Direct3D 11 renderer and its
 * settings, in place of the PLAY_*.bat files.
 *
 * Put AVP2M_Launcher.exe in the game folder, next to lithtech.exe and avp2m_d3d11.ren. It works out which game
 * the folder holds (Primal Hunt has avp2x.rez), shows the settings, saves them in avp2m_launcher.ini next to
 * itself and starts lithtech.exe with the same -rez list and options as the .bat launchers, plus the settings
 * as +console variables. The engine keeps +variables in autoexec.cfg, as it does for the .bat files. Nothing
 * else in the game folder is changed.
 *
 * Plain Win32, no resources: builds with MinGW-w64 (CMake target avp2m_launcher).
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0600
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "merge.h"

#define APP_TITLE "AVP2M Launcher"
/* Marker that tools/make_release.py looks for: it only ships an .exe that carries it (our own build). */
const char avp2m_launcher_marker[] = "avp2m launcher " AVP2M_VERSION;

enum { GAME_NONE, GAME_AVP2, GAME_PH };

enum {
    ID_PLAY = 100, ID_SAVE, ID_QUIT, ID_BROWSE,
    ID_AVP2DIR, ID_PHDIR, ID_BROWSEPH, ID_WINDOWED, ID_RES, ID_VSYNC, ID_MAXFPS, ID_MOVIES, ID_VMFOV, ID_HDR, ID_HDROUT, ID_FSR, ID_SHARPEN,
    ID_SCOPE, ID_MOVEFIX, ID_MOUSEFIX, ID_HOSTSAFE, ID_PHFIXES, ID_BROWSERSAFE, ID_PVS, ID_UNIFIED, ID_EXTRA, ID_STATUS
};

typedef struct Settings {
    char avp2dir[MAX_PATH];
    char phdir[MAX_PATH];   /* Primal Hunt's data, when the launcher's folder is a copy without the .rez files */
    int windowed, vsync, skipmovies, fsr, scope43, movefix, mousefix, hostsafe, phfixes, browsersafe, pvs, unified;
    int maxfps, vmfov, hdr, hdrout, sharpen;
    char res[32];       /* "" = as set in the game, else "WxH" */
    char extra[512];
} Settings;

static HWND g_wnd, g_status;
static HFONT g_font;
static int g_game, g_ph_here;
static char g_dir[MAX_PATH], g_ini[MAX_PATH];
static Settings g_s;

static int file_exists(const char *dir, const char *name)
{
    char p[MAX_PATH * 2];
    DWORD a;
    if (dir && *dir) _snprintf(p, sizeof p, "%s\\%s", dir, name); else _snprintf(p, sizeof p, "%s", name);
    p[sizeof p - 1] = 0;
    a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static void status(const char *msg) { SetWindowTextA(g_status, msg); }

/* ---- settings file ---- */

static int ini_int(const char *key, int def) { return (int)GetPrivateProfileIntA("avp2m", key, def, g_ini); }
static void ini_str(const char *key, const char *def, char *out, DWORD n) { GetPrivateProfileStringA("avp2m", key, def, out, n, g_ini); }
static void ini_put_int(const char *key, int v) { char b[16]; sprintf(b, "%d", v); WritePrivateProfileStringA("avp2m", key, b, g_ini); }

static void load_settings(void)
{
    ini_str("avp2dir", "C:\\Program Files (x86)\\Aliens vs. Predator 2", g_s.avp2dir, sizeof g_s.avp2dir);
    ini_str("phdir", "C:\\Program Files (x86)\\Aliens versus Predator 2 - Primal Hunt", g_s.phdir, sizeof g_s.phdir);
    g_s.windowed = ini_int("windowed", 0);
    g_s.vsync = ini_int("vsync", 1);
    g_s.skipmovies = ini_int("skipmovies", 1);
    g_s.maxfps = ini_int("maxfps", 0);
    g_s.vmfov = ini_int("vmfov", 0);
    g_s.hdr = ini_int("hdr", 0);
    g_s.hdrout = ini_int("hdrout", 0);
    g_s.fsr = ini_int("fsr", 0);
    g_s.sharpen = ini_int("sharpen", 0);
    g_s.scope43 = ini_int("scope43", 0);
    g_s.movefix = ini_int("movefix", 0);
    g_s.mousefix = ini_int("mousefix", 0);
    g_s.hostsafe = ini_int("hostsafety", 0);
    g_s.phfixes = ini_int("phfixes", 0);
    g_s.browsersafe = ini_int("browsersafety", 0);
    g_s.pvs = ini_int("pvs", 0);
    g_s.unified = ini_int("unified", 1);
    ini_str("resolution", "", g_s.res, sizeof g_s.res);
    ini_str("extra", "", g_s.extra, sizeof g_s.extra);
}

static void save_settings(void)
{
    WritePrivateProfileStringA("avp2m", "avp2dir", g_s.avp2dir, g_ini);
    WritePrivateProfileStringA("avp2m", "phdir", g_s.phdir, g_ini);
    ini_put_int("windowed", g_s.windowed);
    ini_put_int("vsync", g_s.vsync);
    ini_put_int("skipmovies", g_s.skipmovies);
    ini_put_int("maxfps", g_s.maxfps);
    ini_put_int("vmfov", g_s.vmfov);
    ini_put_int("hdr", g_s.hdr);
    ini_put_int("hdrout", g_s.hdrout);
    ini_put_int("fsr", g_s.fsr);
    ini_put_int("sharpen", g_s.sharpen);
    ini_put_int("scope43", g_s.scope43);
    ini_put_int("movefix", g_s.movefix);
    ini_put_int("mousefix", g_s.mousefix);
    ini_put_int("hostsafety", g_s.hostsafe);
    ini_put_int("phfixes", g_s.phfixes);
    ini_put_int("browsersafety", g_s.browsersafe);
    ini_put_int("pvs", g_s.pvs);
    ini_put_int("unified", g_s.unified);
    WritePrivateProfileStringA("avp2m", "resolution", g_s.res, g_ini);
    WritePrivateProfileStringA("avp2m", "extra", g_s.extra, g_ini);
}

/* ---- the window ---- */

static HWND add(const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExA(!strcmp(cls, "EDIT") ? WS_EX_CLIENTEDGE : 0, cls, text, WS_CHILD | WS_VISIBLE | style,
                             x, y, w, h, g_wnd, (HMENU)(INT_PTR)id, GetModuleHandleA(NULL), NULL);
    SendMessageA(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}
static HWND label(const char *text, int x, int y, int w) { return add("STATIC", text, 0, x, y + 3, w, 20, 0); }
static HWND check(const char *text, int x, int y, int w, int id, int on)
{
    HWND c = add("BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 22, id);
    SendMessageA(c, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    return c;
}
static HWND edit_int(int x, int y, int w, int id, int v)
{
    char b[16];
    sprintf(b, "%d", v);
    return add("EDIT", b, ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, x, y, w, 23, id);
}
static int get_check(int id) { return SendDlgItemMessageA(g_wnd, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static int get_int(int id, int lo, int hi)
{
    char b[16];
    int v;
    GetDlgItemTextA(g_wnd, id, b, sizeof b);
    v = atoi(b);
    return v < lo ? lo : v > hi ? hi : v;
}

static void fill_resolutions(HWND combo)
{
    DEVMODEA dm;
    DWORD i;
    char seen[64][16];
    int nseen = 0, k, sel = 0, idx;
    SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)"As set in the game");
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    for (i = 0; EnumDisplaySettingsA(NULL, i, &dm) && nseen < 64; i++) {
        char b[16];
        if (dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480 || dm.dmBitsPerPel != 32) continue;
        sprintf(b, "%lux%lu", (unsigned long)dm.dmPelsWidth, (unsigned long)dm.dmPelsHeight);
        for (k = 0; k < nseen && strcmp(seen[k], b); k++) ;
        if (k < nseen) continue;
        strcpy(seen[nseen++], b);
        idx = (int)SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)b);
        if (g_s.res[0] && !strcmp(g_s.res, b)) sel = idx;
    }
    SendMessageA(combo, CB_SETCURSEL, sel, 0);
}

static void read_controls(void)
{
    int sel;
    g_s.windowed = get_check(ID_WINDOWED);
    g_s.vsync = get_check(ID_VSYNC);
    g_s.skipmovies = get_check(ID_MOVIES);
    g_s.fsr = get_check(ID_FSR);
    g_s.scope43 = get_check(ID_SCOPE);
    g_s.movefix = get_check(ID_MOVEFIX);
    g_s.mousefix = get_check(ID_MOUSEFIX);
    g_s.hostsafe = get_check(ID_HOSTSAFE);
    g_s.browsersafe = get_check(ID_BROWSERSAFE);
    if (g_game == GAME_PH) g_s.phfixes = get_check(ID_PHFIXES);
    g_s.pvs = get_check(ID_PVS);
    if (g_game == GAME_PH) g_s.unified = get_check(ID_UNIFIED);
    g_s.maxfps = get_int(ID_MAXFPS, 0, 1000);
    g_s.vmfov = get_int(ID_VMFOV, 0, 100);
    g_s.sharpen = get_int(ID_SHARPEN, 0, 100);
    g_s.hdr = (int)SendDlgItemMessageA(g_wnd, ID_HDR, CB_GETCURSEL, 0, 0);
    if (g_s.hdr < 0) g_s.hdr = 0;
    g_s.hdrout = IsDlgButtonChecked(g_wnd, ID_HDROUT) == BST_CHECKED;
    sel = (int)SendDlgItemMessageA(g_wnd, ID_RES, CB_GETCURSEL, 0, 0);
    g_s.res[0] = 0;
    if (sel > 0) SendDlgItemMessageA(g_wnd, ID_RES, CB_GETLBTEXT, sel, (LPARAM)g_s.res);
    GetDlgItemTextA(g_wnd, ID_EXTRA, g_s.extra, sizeof g_s.extra);
    if (g_game == GAME_PH) GetDlgItemTextA(g_wnd, ID_AVP2DIR, g_s.avp2dir, sizeof g_s.avp2dir);
    if (g_game == GAME_PH && !g_ph_here) GetDlgItemTextA(g_wnd, ID_PHDIR, g_s.phdir, sizeof g_s.phdir);
}

/* ---- starting the game ---- */

static void cat(char *dst, size_t n, const char *fmt, ...)
{
    size_t l = strlen(dst);
    va_list ap;
    if (l >= n - 1) return;
    va_start(ap, fmt);
    _vsnprintf(dst + l, n - l - 1, fmt, ap);
    va_end(ap);
    dst[n - 1] = 0;
}

static int build_command(char *cmd, size_t n)
{
    unsigned w = 0, h = 0;
    cmd[0] = 0;
    cat(cmd, n, "\"%s\\lithtech.exe\"", g_dir);
    if (g_game == GAME_AVP2) {
        /* as PLAY_AVP2.bat */
        cat(cmd, n, " -rez AVP2.REZ -rez SOUNDS.REZ -rez ALIEN.REZ -rez MARINE.REZ -rez PREDATOR.REZ -rez MULTI.REZ"
                    " -rez AVP2L.REZ -rez AVP2DLL.REZ -rez AVP2P.REZ -rez AVP2P1.REZ");
        if (file_exists(g_dir, "AVP2SP.REZ")) cat(cmd, n, " -rez AVP2SP.REZ");
        if (file_exists(g_dir, "AVP2P5.REZ")) cat(cmd, n, " -rez AVP2P5.REZ");
        else if (file_exists(g_s.avp2dir, "AVP2P5.REZ")) cat(cmd, n, " -rez \"%s\\AVP2P5.REZ\"", g_s.avp2dir);   /* a test copy without it */
        cat(cmd, n, " +DisableMusic 0 +DisableSound 0");
    } else {
        /* as PLAY_PRIMAL_HUNT.bat: the order of the official Primal Hunt launcher (its avp2cmds.txt) */
        const char *a = g_s.avp2dir, *p = g_ph_here ? g_dir : g_s.phdir;
        if (!file_exists(p, "avp2x.rez")) {
            MessageBoxA(g_wnd, "Primal Hunt's data (avp2x.rez) was not found in the Primal Hunt folder you gave.", APP_TITLE, MB_ICONWARNING);
            return 0;
        }
        if (!file_exists(a, "AVP2.rez")) {
            MessageBoxA(g_wnd, "Your AVP2 install was not found in the AVP2 folder you gave.\n"
                               "Primal Hunt needs the data of AVP2: choose the folder with AVP2.rez.", APP_TITLE, MB_ICONWARNING);
            return 0;
        }
        cat(cmd, n, " -rez \"%s\\AVP2.rez\" -rez \"%s\\sounds.rez\" -rez \"%s\\Alien.rez\" -rez \"%s\\Marine.rez\""
                    " -rez \"%s\\Predator.rez\" -rez \"%s\\Multi.rez\"", a, a, a, a, a, a);
        cat(cmd, n, " -rez \"%s\\multi.rez\" -rez \"%s\\AVP2dll.rez\" -rez \"%s\\AVP2l.rez\" -rez \"%s\\dialogue.rez\""
                    " -rez \"%s\\avp2p.rez\" -rez \"%s\\avp2p1.rez\" -rez \"%s\\avp2x.rez\"", p, p, p, p, p, p, p);
        if (g_s.unified) {
            /* One game: AVP2's three campaigns beside Primal Hunt's.  avp2m_merge holds the merged
               mission list and menu models, read last so they win over both games' own files. */
            char m[MAX_PATH * 2], err[400];
            _snprintf(m, sizeof m, "%s\\avp2m_merge", g_dir); m[sizeof m - 1] = 0;
            /* Made fresh from the two installs at every start, so it follows any patch of either game. */
            if (!avp2m_build_merge(m, a, p, err, sizeof err)) {
                char msg[600];
                _snprintf(msg, sizeof msg, "The AVP2 campaigns could not be set up:\n%s\n\n"
                          "Untick \"AVP2 campaigns in the Primal Hunt menu\" to play Primal Hunt alone.", err);
                msg[sizeof msg - 1] = 0;
                MessageBoxA(g_wnd, msg, APP_TITLE, MB_ICONWARNING);
                return 0;
            }
            cat(cmd, n, " -rez \"%s\"", m);
        }
        cat(cmd, n, " +DisableMusic 0 +DisableSound 0 +EnableTripBuf 1 +DisableHardwareCursor 0");
    }
    cat(cmd, n, " +windowed %d +NoMovies %d +RenderDll avp2m_d3d11.ren", g_s.windowed ? 1 : 0, g_s.skipmovies ? 1 : 0);
    if (g_s.res[0] && sscanf(g_s.res, "%ux%u", &w, &h) == 2)
        cat(cmd, n, " +GameScreenWidth %u +GameScreenHeight %u +GameBitDepth 32", w, h);
    cat(cmd, n, " +avp2m_vsync %d +avp2m_maxfps %d +avp2m_vmfov %d +avp2m_hdr %d +avp2m_fsr %d +avp2m_sharpen %d"
                " +avp2m_scope43 %d +avp2m_movefix %d +avp2m_mousefix %d +avp2m_hostsafety %d +avp2m_phfixes %d +avp2m_browsersafety %d +avp2m_pvs %d",
        g_s.vsync, g_s.maxfps, g_s.vmfov, g_s.hdrout && !g_s.hdr ? 1 : g_s.hdr, g_s.fsr, g_s.sharpen, g_s.scope43, g_s.movefix, g_s.mousefix, g_s.hostsafe, g_game == GAME_PH ? g_s.phfixes : 0, g_s.browsersafe, g_s.pvs);
    if (g_game == GAME_PH && g_s.unified) cat(cmd, n, " +avp2m_unified 1");
    if (g_s.hdrout) cat(cmd, n, " +avp2m_hdrout 1");
    if (g_s.extra[0]) cat(cmd, n, " %s", g_s.extra);
    return 1;
}

static void play(void)
{
    char cmd[4096];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    read_controls();
    save_settings();
    if (!file_exists(g_dir, "lithtech.exe")) {
        MessageBoxA(g_wnd, "lithtech.exe was not found. Put AVP2M_Launcher.exe in your game folder, next to lithtech.exe.", APP_TITLE, MB_ICONWARNING);
        return;
    }
    if (!file_exists(g_dir, "avp2m_d3d11.ren")) {
        MessageBoxA(g_wnd, "avp2m_d3d11.ren was not found. Copy it into the game folder too.", APP_TITLE, MB_ICONWARNING);
        return;
    }
    if (!build_command(cmd, sizeof cmd)) return;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, g_dir, &si, &pi)) {
        char msg[128];
        sprintf(msg, "The game could not be started (error %lu).", GetLastError());
        MessageBoxA(g_wnd, msg, APP_TITLE, MB_ICONERROR);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    {   /* the command, for bug reports */
        char p[MAX_PATH];
        FILE *f;
        _snprintf(p, sizeof p, "%s\\avp2m_launcher.log", g_dir);
        p[sizeof p - 1] = 0;
        if ((f = fopen(p, "w")) != NULL) { fprintf(f, "%s\n", cmd); fclose(f); }
    }
    PostQuitMessage(0);
}

static void browse(int id_edit, const char *title)
{
    BROWSEINFOA bi;
    LPITEMIDLIST id;
    char path[MAX_PATH];
    memset(&bi, 0, sizeof bi);
    bi.hwndOwner = g_wnd;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    id = SHBrowseForFolderA(&bi);
    if (!id) return;
    if (SHGetPathFromIDListA(id, path)) SetDlgItemTextA(g_wnd, id_edit, path);
    CoTaskMemFree(id);
}

static void create_controls(void)
{
    HWND c;
    int y = 12, x2 = 200;
    char head[160];
    _snprintf(head, sizeof head, "%s in %s",
              g_game == GAME_PH ? "Aliens versus Predator 2: Primal Hunt" :
              g_game == GAME_AVP2 ? "Aliens versus Predator 2" : "No game found", g_dir);
    head[sizeof head - 1] = 0;
    add("STATIC", head, SS_PATHELLIPSIS, 12, y, 496, 20, 0);
    y += 30;
    if (g_game == GAME_PH) {
        label("AVP2 folder (Primal Hunt reads its data):", 12, y, 300);
        y += 22;
        add("EDIT", g_s.avp2dir, ES_AUTOHSCROLL | WS_TABSTOP, 12, y, 400, 23, ID_AVP2DIR);
        add("BUTTON", "Browse...", BS_PUSHBUTTON | WS_TABSTOP, 420, y, 88, 24, ID_BROWSE);
        y += 34;
        if (!g_ph_here) {   /* a copy of the game's programs without its data */
            label("Primal Hunt folder (with avp2x.rez):", 12, y, 300);
            y += 22;
            add("EDIT", g_s.phdir, ES_AUTOHSCROLL | WS_TABSTOP, 12, y, 400, 23, ID_PHDIR);
            add("BUTTON", "Browse...", BS_PUSHBUTTON | WS_TABSTOP, 420, y, 88, 24, ID_BROWSEPH);
            y += 34;
        }
    }
    label("Resolution:", 12, y, 180);
    c = add("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x2, y, 200, 300, ID_RES);
    fill_resolutions(c);
    y += 30;
    check("Window instead of borderless full screen", 12, y, 400, ID_WINDOWED, g_s.windowed); y += 26;
    check("VSync", 12, y, 120, ID_VSYNC, g_s.vsync);
    label("Frame rate cap (0 = none):", 150, y, 190);
    edit_int(345, y, 60, ID_MAXFPS, g_s.maxfps);
    y += 30;
    check("Skip the intro movies", 12, y, 400, ID_MOVIES, g_s.skipmovies); y += 30;
    label("Weapon view (0 = level FOV, 100 = 4:3):", 12, y, 290);
    edit_int(345, y, 60, ID_VMFOV, g_s.vmfov);
    y += 30;
    label("HDR tone mapping:", 12, y, 180);
    c = add("COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, x2, y, 200, 200, ID_HDR);
    SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)"Off (stock look)");
    SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)"ACES filmic");
    SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)"Reinhard");
    SendMessageA(c, CB_SETCURSEL, g_s.hdr >= 0 && g_s.hdr <= 2 ? g_s.hdr : 0, 0);
    y += 32;
    /* HDR display output needs the HDR scene (avp2m_hdr): with tone mapping off it is played with ACES */
    check("HDR display output (turn on HDR in Windows' display settings first)", 12, y, 496, ID_HDROUT, g_s.hdrout); y += 26;
    check("AMD FSR 1 upscaling (when the game resolution is below the screen's)", 12, y, 496, ID_FSR, g_s.fsr); y += 26;
    label("Sharpening, percent (0 = off, try 30-60):", 12, y, 290);
    edit_int(345, y, 60, ID_SHARPEN, g_s.sharpen);
    y += 30;
    check("Rail gun scope stays 4:3 (black beside it)", 12, y, 496, ID_SCOPE, g_s.scope43); y += 30;
    label("Being tested:", 12, y, 200); y += 22;
    check("Movement as at 60 fps at any frame rate", 24, y, 484, ID_MOVEFIX, g_s.movefix); y += 26;
    check("Mouse look by how far the mouse moves, at any frame rate", 24, y, 484, ID_MOUSEFIX, g_s.mousefix); y += 26;
    check("Safer hosting: only you run console commands, refused players kicked", 24, y, 484, ID_HOSTSAFE, g_s.hostsafe); y += 26;
    check("Safer server list: cut over-long server names and texts", 24, y, 484, ID_BROWSERSAFE, g_s.browsersafe); y += 26;
    if (g_game == GAME_PH) { check("Primal Hunt game bug fixes (recoil, cloak, fog, turrets)", 24, y, 484, ID_PHFIXES, g_s.phfixes); y += 26; }
    check("Draw only what the level's visibility reaches (PVS)", 24, y, 484, ID_PVS, g_s.pvs); y += 26;
    if (g_game == GAME_PH) { check("AVP2 campaigns in the Primal Hunt menu (one game)", 24, y, 484, ID_UNIFIED, g_s.unified); y += 26; }
    y += 4;
    label("Extra command line:", 12, y, 180);
    add("EDIT", g_s.extra, ES_AUTOHSCROLL | WS_TABSTOP, x2, y, 308, 23, ID_EXTRA);
    y += 36;
    c = add("BUTTON", "Play", BS_DEFPUSHBUTTON | WS_TABSTOP, 248, y, 80, 28, ID_PLAY);
    if (g_game == GAME_NONE) EnableWindow(c, FALSE);
    add("BUTTON", "Save", BS_PUSHBUTTON | WS_TABSTOP, 338, y, 80, 28, ID_SAVE);
    add("BUTTON", "Quit", BS_PUSHBUTTON | WS_TABSTOP, 428, y, 80, 28, ID_QUIT);
    g_status = add("STATIC", "", 0, 12, y + 6, 230, 20, ID_STATUS);
    if (g_game == GAME_NONE) status("Put the launcher in the game folder.");
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PLAY: play(); return 0;
        case ID_SAVE: read_controls(); save_settings(); status("Settings saved."); return 0;
        case ID_QUIT: PostQuitMessage(0); return 0;
        case ID_BROWSE: browse(ID_AVP2DIR, "Choose your Aliens versus Predator 2 folder (the one with AVP2.rez)"); return 0;
        case ID_BROWSEPH: browse(ID_PHDIR, "Choose your Primal Hunt folder (the one with avp2x.rez)"); return 0;
        }
        break;
    case WM_CLOSE: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    WNDCLASSA wc;
    MSG msg;
    RECT r = { 0, 0, 520, 0 };
    char *slash;
    NONCLIENTMETRICSA ncm;
    (void)prev; (void)cmdline;
    SetProcessDPIAware();
    CoInitialize(NULL);
    GetModuleFileNameA(NULL, g_dir, sizeof g_dir);
    if ((slash = strrchr(g_dir, '\\')) != NULL) *slash = 0;
    _snprintf(g_ini, sizeof g_ini, "%s\\avp2m_launcher.ini", g_dir);
    g_ini[sizeof g_ini - 1] = 0;
    g_ph_here = file_exists(g_dir, "avp2x.rez");
    /* Primal Hunt: its data here, or a copy of its programs (phcli.dll is Primal Hunt's own) */
    g_game = g_ph_here || file_exists(g_dir, "phcli.dll") ? GAME_PH : file_exists(g_dir, "AVP2.REZ") ? GAME_AVP2 : GAME_NONE;
    load_settings();

    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    g_font = SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0) ? CreateFontIndirectA(&ncm.lfMessageFont)
                                                                                  : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "avp2m_launcher";
    RegisterClassA(&wc);
    r.bottom = g_game == GAME_PH ? (g_ph_here ? 672 : 728) : 564;
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    g_wnd = CreateWindowA("avp2m_launcher", APP_TITLE " " AVP2M_VERSION, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                          CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    create_controls();
    ShowWindow(g_wnd, show);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_wnd, &msg)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    }
    return 0;
}
