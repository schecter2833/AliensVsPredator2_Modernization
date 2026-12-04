/*
 * Holding the game's DirectInput mouse still, for the renderer's dev panel (see dinput_block.h).
 *
 * lithtech.exe reads the mouse through dinput.dll (DirectInputCreateA). Every mouse device of one interface
 * version shares one method table inside dinput.dll, so we make a mouse device of our own, find its tables
 * (IDirectInputDevice, 2 and 7, which may be the same) and replace GetDeviceState and GetDeviceData there.
 * The replacements call the real ones, so the device's buffer is still drained, and while the block is on they
 * hand a mouse device nothing: no motion and no buttons. Keyboards pass through untouched. Nothing on disk
 * changes, and with the block off every call goes straight through.
 */
#define DIRECTINPUT_VERSION 0x0700
#include <windows.h>
#include <dinput.h>
#include <stdint.h>
#include <string.h>
#include "dinput_block.h"

typedef HRESULT (WINAPI *GetDeviceState_t)(void *self, DWORD cb, void *data);
typedef HRESULT (WINAPI *GetDeviceData_t)(void *self, DWORD cb, DIDEVICEOBJECTDATA *od, DWORD *n, DWORD fl);
typedef HRESULT (WINAPI *GetCaps_t)(void *self, DIDEVCAPS *caps);
typedef HRESULT (WINAPI *DICreateA_t)(HINSTANCE, DWORD, IDirectInputA **, IUnknown *);

#define MAX_TABLES 4
static struct { void **vt; GetDeviceState_t gds; GetDeviceData_t gdd; GetCaps_t caps; } g_tab[MAX_TABLES];
static int g_ntab;
static volatile LONG g_block, g_held, g_calls, g_events;
static struct { void *dev; int mouse; LONG reads, events; } g_devs[16];
static int g_ndev;
static void (*g_log)(const char *);

static int find_tab(void *self)
{
    void **vt = *(void ***)self;
    int k;
    for (k = 0; k < g_ntab; k++) if (g_tab[k].vt == vt) return k;
    return -1;
}

static int dev_slot(void *self, int t)
{
    DIDEVCAPS c;
    int k, m;
    for (k = 0; k < g_ndev; k++) if (g_devs[k].dev == self) return k;
    memset(&c, 0, sizeof c);
    c.dwSize = sizeof c;
    m = SUCCEEDED(g_tab[t].caps(self, &c)) && (GET_DIDEVICE_TYPE(c.dwDevType) == DIDEVTYPE_MOUSE || GET_DIDEVICE_TYPE(c.dwDevType) == 0x12);
    if (g_log) {
        char b[160];
        wsprintfA(b, "dev panel: DirectInput device %p (table %d) type %08lx %s", self, t, (unsigned long)c.dwDevType, m ? "mouse" : "not a mouse");
        g_log(b);
    }
    if (g_ndev >= 16) return -1;
    g_devs[g_ndev].dev = self; g_devs[g_ndev].mouse = m; g_devs[g_ndev].reads = g_devs[g_ndev].events = 0;
    return g_ndev++;
}
static int is_mouse(void *self, int t)
{
    int k = dev_slot(self, t);
    if (k < 0) return 0;
    if (g_block) g_devs[k].reads++;
    return g_devs[k].mouse;
}
static void count_events(void *self, LONG n)
{
    int k;
    for (k = 0; k < g_ndev; k++) if (g_devs[k].dev == self) { g_devs[k].events += n; return; }
}

static HRESULT WINAPI hook_gds(void *self, DWORD cb, void *data)
{
    int t = find_tab(self);
    HRESULT r;
    if (t < 0) return DIERR_GENERIC;
    r = g_tab[t].gds(self, cb, data);
    InterlockedIncrement(&g_calls);
    if (g_block && SUCCEEDED(r) && data && is_mouse(self, t)) { memset(data, 0, cb); InterlockedIncrement(&g_held); }
    return r;
}

static HRESULT WINAPI hook_gdd(void *self, DWORD cb, DIDEVICEOBJECTDATA *od, DWORD *n, DWORD fl)
{
    int t = find_tab(self);
    HRESULT r;
    if (t < 0) return DIERR_GENERIC;
    r = g_tab[t].gdd(self, cb, od, n, fl);
    InterlockedIncrement(&g_calls);
    if (g_block && SUCCEEDED(r) && n && is_mouse(self, t)) {
        InterlockedIncrement(&g_held);
        if (!(fl & DIGDD_PEEK)) { InterlockedExchangeAdd(&g_events, (LONG)*n); count_events(self, (LONG)*n); }
        DWORD left = (fl & DIGDD_PEEK) ? 0 : *n;
        /* drain what is queued, so nothing is replayed when the block ends */
        while (left && od && !(fl & DIGDD_PEEK)) {
            DWORD m = *n;
            if (FAILED(g_tab[t].gdd(self, cb, od, &m, 0)) || !m) break;
            InterlockedExchangeAdd(&g_events, (LONG)m);
            count_events(self, (LONG)m);
            left = m;
        }
        *n = 0;
    }
    return r;
}

static void patch(void **slot, void *fn)
{
    DWORD old;
    if (*slot == fn) return;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) return;
    *slot = fn;
    VirtualProtect(slot, sizeof(void *), old, &old);
}

static void add_table(void *itf)
{
    void **vt = *(void ***)itf;
    int k;
    for (k = 0; k < g_ntab; k++) if (g_tab[k].vt == vt) return;
    if (g_ntab >= MAX_TABLES) return;
    k = g_ntab++;
    g_tab[k].vt = vt;
    g_tab[k].caps = (GetCaps_t)vt[3];
    g_tab[k].gds = (GetDeviceState_t)vt[9];
    g_tab[k].gdd = (GetDeviceData_t)vt[10];
    if (g_tab[k].gds == (GetDeviceState_t)hook_gds || g_tab[k].gdd == (GetDeviceData_t)hook_gdd) { g_ntab--; return; }
    patch(&vt[9], (void *)hook_gds);
    patch(&vt[10], (void *)hook_gdd);
}

static int install(void (*log)(const char *))
{
    static int state;   /* 0 not tried, 1 installed, -1 failed */
    HMODULE di;
    DICreateA_t create;
    IDirectInputA *dinp = NULL;
    IDirectInputDeviceA *dev = NULL;
    void *q;
    char b[120];
    static const DWORD vers[3] = { 0x0700, 0x0500, 0x0300 };
    int vi;
    if (state) return state > 0;
    state = -1;
    di = GetModuleHandleA("dinput.dll");
    if (!di) { if (log) log("dev panel: dinput.dll is not loaded, the mouse can't be held"); return 0; }
    create = (DICreateA_t)(void *)GetProcAddress(di, "DirectInputCreateA");
    if (!create) { if (log) log("dev panel: no DirectInputCreateA"); return 0; }
    /* each interface version may have its own method table: make a mouse with each */
    for (vi = 0; vi < 3; vi++) {
        dinp = NULL; dev = NULL;
        if (FAILED(create(GetModuleHandleA(NULL), vers[vi], &dinp, NULL)) || !dinp) continue;
        if (SUCCEEDED(IDirectInput_CreateDevice(dinp, &GUID_SysMouse, &dev, NULL)) && dev) {
            add_table(dev);
            if (SUCCEEDED(IDirectInputDevice_QueryInterface(dev, &IID_IDirectInputDevice2A, &q)) && q) { add_table(q); ((IUnknown *)q)->lpVtbl->Release((IUnknown *)q); }
            if (SUCCEEDED(IDirectInputDevice_QueryInterface(dev, &IID_IDirectInputDevice7A, &q)) && q) { add_table(q); ((IUnknown *)q)->lpVtbl->Release((IUnknown *)q); }
            IDirectInputDevice_Release(dev);
        }
        IDirectInput_Release(dinp);
    }
    if (!g_ntab) { if (log) log("dev panel: no DirectInput mouse device, the mouse can't be held"); return 0; }
    /* pin dinput.dll: its tables now point into us, and we into it */
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN, "dinput.dll", &di);
    if (log) { wsprintfA(b, "dev panel: DirectInput mouse held through %d method table(s)", g_ntab); log(b); }
    state = 1;
    return 1;
}

int avp2m_dinput_block(int on, void (*log)(const char *))
{
    int ok, k;
    g_log = log;
    ok = install(log);
    if (!on && g_block && log) {
        char b[160];
        wsprintfA(b, "dev panel: %ld DirectInput reads, %ld mouse reads held, %ld mouse events swallowed", (long)g_calls, (long)g_held, (long)g_events);
        log(b);
        for (k = 0; k < g_ndev; k++) {
            wsprintfA(b, "dev panel:   device %p %s: %ld reads, %ld events", g_devs[k].dev, g_devs[k].mouse ? "mouse" : "other", (long)g_devs[k].reads, (long)g_devs[k].events);
            log(b);
        }
    }
    if (on) { g_calls = 0; g_held = 0; g_events = 0; for (k = 0; k < g_ndev; k++) g_devs[k].reads = g_devs[k].events = 0; }
    InterlockedExchange(&g_block, on && ok);
    return ok;
}
