/*
 * Mouse look that turns by the motion, not by the frame rate (avp2src RETAIL_BUGS "The mouse look turns further
 * at a higher frame rate"; their fix is M-6, raw input in the game code).
 *
 * lithtech.exe's input_ReadActions (AVP2 0x0043f490, Primal Hunt 0x00443260; avp2src clientinput.cpp) reads the
 * mouse's buffered DirectInput data one event at a time, once a frame. After each event it adds the current value
 * of every object into the axis offsets the game turns the view by. A mouse axis keeps its last motion until a
 * tenth of InputRate milliseconds pass without an event, and the value is smoothed towards the mean of its last
 * three motions. So one event's motion is added in its own frame, again in the next frame, and again for every
 * other event read in between. The turn for the same hand movement grows with the frame rate: avp2src measured
 * 78-87 degrees at 20-40 fps against 121-139 at 60-140 fps for the same 200 counts.
 *
 * The fix, for relative axes (the mouse, object type 3) only: the value added is the event's own motion, once.
 * The instruction that finishes the smoothing, "fadd dword [edi+0xEC]" (m_fValue), is replaced by a call:
 *   - the smoothing term is dropped and the value becomes m_fValue x gain;
 *   - m_dwTime (+0xF8) is moved far into the past, so the code that follows always pushes a zero: the motion is
 *     not added again for the next event or frame.
 * Buttons, the POV hat and joystick axes are unchanged. With the cvar off the call does exactly the stock add.
 *
 * Gain: one count now turns the view once. Retail at 60 fps or more turned it about 2 to 2.8 times, and that is the
 * feel players know, so the default gain is 2 (avp2src M-6 uses the same factor). avp2m_mousegain sets it in percent.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "mouse_fix.h"
#include "timing_fixes.h"

struct MouseSite { uint32_t fadd; uint32_t input_rate; };
static const struct MouseSite k_mouse[2] = {
    { 0x0043F792, 0x004E3728 },   /* AVP2 1.0.9.6 */
    { 0x0044356A, 0x004F48B4 },   /* Primal Hunt */
};

volatile int32_t g_mouse_on;
volatile int32_t g_mouse_hold;
volatile int32_t g_mouse_held_n;
float g_mouse_gain = 2.0f;

uint32_t __cdecl avp2m_mouse_past(void) { return GetTickCount() - 0x40000000u; }

/* At the call: ST(0) = the smoothing term, EAX = the object's type, EDI = the object; the flags of "cmp eax,3"
   are read by the jne that follows. */
__asm__(".text\n.globl _avp2m_mouse_thunk\n_avp2m_mouse_thunk:\n"
        "  pushfl\n"
        "  cmpl $3, %eax\n  jne 1f\n"
        "  cmpl $0, _g_mouse_hold\n  jne 2f\n"
        "  cmpl $0, _g_mouse_on\n  je 1f\n"
        "  fstp %st(0)\n  flds 0xEC(%edi)\n  fmuls _g_mouse_gain\n"
        "  push %eax\n  push %ecx\n  push %edx\n  call _avp2m_mouse_past\n  movl %eax, 0xF8(%edi)\n"
        "  pop %edx\n  pop %ecx\n  pop %eax\n  popfl\n  ret\n"
        /* held (the renderer's dev panel is open): no motion at all */
        "2:\n  fstp %st(0)\n  fldz\n  lock incl _g_mouse_held_n\n"
        "  push %eax\n  push %ecx\n  push %edx\n  call _avp2m_mouse_past\n  movl %eax, 0xF8(%edi)\n"
        "  pop %edx\n  pop %ecx\n  pop %eax\n  popfl\n  ret\n"
        "1:\n  fadds 0xEC(%edi)\n  popfl\n  ret\n");
void avp2m_mouse_thunk(void);

static int install(void (*log)(const char *), const char *why)
{
    static int done;
    static const uint8_t after[7] = { 0x75, 0x5C, 0xB8, 0xCD, 0xCC, 0xCC, 0xCC };
    int ex = avp2m_engine_build();
    uint8_t *c;
    DWORD old;
    if (done) return done > 0;
    if (ex < 0 || ex > 1) return 0;
    done = -1;
    c = (uint8_t *)(uintptr_t)k_mouse[ex].fadd;
    /* fadd dword [edi+0xEC], then jne / mov eax,0xCCCCCCCD; and "fild dword [InputRate]" 14 bytes before */
    if (IsBadReadPtr(c - 14, 27) || c[0] != 0xD8 || c[1] != 0x87 || *(uint32_t *)(c + 2) != 0xEC
        || memcmp(c + 6, after, sizeof after) != 0
        || c[-14] != 0xDB || c[-13] != 0x05 || *(uint32_t *)(c - 12) != k_mouse[ex].input_rate) {
        if (log) log("mouse: input_ReadActions not recognised, not patched");
        return 0;
    }
    if (!VirtualProtect(c, 6, PAGE_EXECUTE_READWRITE, &old)) return 0;
    c[0] = 0xE8;
    *(int32_t *)(c + 1) = (int32_t)((uint8_t *)(uintptr_t)avp2m_mouse_thunk - (c + 5));
    c[5] = 0x90;
    VirtualProtect(c, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), c, 6);
    if (log) log(why);
    done = 1;
    return 1;
}

int avp2m_mouse_fix(int on, int gain_pct, void (*log)(const char *))
{
    g_mouse_on = on != 0;
    if (gain_pct < 10) gain_pct = 10;
    if (gain_pct > 1000) gain_pct = 1000;
    g_mouse_gain = (float)gain_pct / 100.0f;
    if (!on) return 0;
    return install(log, "mouse look by motion: each mouse event's motion counted once, not again each frame (avp2m_mousefix)");
}

int avp2m_mouse_hold(int on, void (*log)(const char *))
{
    int ok = install(log, "mouse: input_ReadActions patched so the view can be held still (dev panel)");
    if (!on && g_mouse_hold && log) {
        char b[96];
        wsprintfA(b, "dev panel: the engine's mouse axes were zeroed %ld times", (long)g_mouse_held_n);
        log(b);
    }
    if (on) g_mouse_held_n = 0;
    g_mouse_hold = on && ok;
    return ok;
}
