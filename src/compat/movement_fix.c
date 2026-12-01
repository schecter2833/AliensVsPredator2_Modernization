/*
 * Movement amounts that the game applied once a frame, made per 60th of a second (avp2src M-14).
 *
 * The developers tuned these at 60 frames a second. At a higher rate each one applies more often (or
 * with a smaller frame), so the feel of the movement changes with the frame rate. All four are in
 * CharacterMovement (src/AVP2/Shared/CharacterMovement.cpp in the game source), in cshell.dll:
 *
 *   stop    Update: a velocity under 3 units a second (MagSqr < 9) is set to zero each frame. A short
 *           frame starts movement from rest below that, so the next frame threw it away. Now the
 *           limit is 3 * min(dt * 60, 1): the share of a 60 fps frame.
 *   move    a frame's move of under 0.1 units (MagSqr <= 0.01) was dropped: 6 units a second at 60,
 *           24 at 240. Now 0.1 * min(dt * 60, 1).
 *   crouch  the "don't skid" damping when crouched and not pressing a direction: vVel *= 0.5 * (1 - dt)
 *           each frame (four times as strong at 240). Now vVel *= (0.5 * 59/60) ^ (dt * 60).
 *   ladder  the same on a ladder with 0.75.
 * At 60 frames a second every amount is what it was.
 *
 * Each site is one 6-byte x87 instruction with an absolute constant (fcomp / fmul dword [const]). It is
 * replaced by a call to a thunk and a nop. The thunks do the same compare or multiply with the amount
 * for this frame. The frame time is CharacterMovement's m_Vars.m_fFrameTime (this = ESI at every site).
 * At the stop check it still holds the previous frame's time (Update sets it just after), which at a
 * steady rate is the same. Every site is checked (its opcode, the constant it reads, and the bytes
 * around it) before any is touched. avp2m_movefix 0 makes the thunks do exactly the stock operation.
 *
 * cshell.dll is relocated, so the sites are RVAs. AVP2 1.0.9.6 and Primal Hunt are separate builds.
 * The other M-14 items (client_physics bounce stop, FireFX spark chance) are not done here.
 */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "movement_fix.h"
#include "timing_fixes.h"

struct MoveSites {
    uint32_t stop, move, crouch, ladder;   /* RVAs of the 6-byte instructions */
    uint32_t frame_time;                   /* offset of m_Vars.m_fFrameTime in CharacterMovement */
};
static const struct MoveSites k_move[2] = {
    /* AVP2 1.0.9.6 cshell.dll (preferred base 0x10000000) */
    { 0x00069033, 0x000692A8, 0x0006E34B, 0x0006E6E2, 0x85C },
    /* Primal Hunt cshell.dll */
    { 0x0006DEC3, 0x0006E138, 0x0007328B, 0x00073622, 0x89C },
};

volatile int32_t g_m14_on;          /* read by the thunks */
int32_t g_m14_ft;                   /* frame-time offset for this build */
float g_m14_thr;                    /* scratch for the compare thunks */
const float g_m14_k60 = 60.0f, g_m14_kstop = 3.0f, g_m14_kmove = 0.1f;
const float g_m14_ostop = 9.0f, g_m14_omove = 0.01f;

/* ST(0) = 1 - min(dt, 1). Returns the factor in ST(0), as the stock fmul by 0.5 or 0.75 left it. */
float __cdecl avp2m_m14_damp(int ladder, float one_minus_dt)
{
    float base = ladder ? 0.75f : 0.5f;
    float dt;
    if (!g_m14_on) return base * one_minus_dt;
    dt = 1.0f - one_minus_dt;
    if (dt <= 0.0f) return 1.0f;
    return (float)pow((double)base * (59.0 / 60.0), (double)dt * 60.0);
}

/* Damping thunks: replace "fmul dword [0.5 / 0.75]". ST(0) is the only value on the FPU stack here. */
__asm__(".text\n"
        ".globl _avp2m_m14_crouch\n_avp2m_m14_crouch:\n"
        "  push %eax\n  push %ecx\n  push %edx\n"
        "  sub $4, %esp\n  fstps (%esp)\n  push $0\n  call _avp2m_m14_damp\n  add $8, %esp\n"
        "  pop %edx\n  pop %ecx\n  pop %eax\n  ret\n"
        ".globl _avp2m_m14_ladder\n_avp2m_m14_ladder:\n"
        "  push %eax\n  push %ecx\n  push %edx\n"
        "  sub $4, %esp\n  fstps (%esp)\n  push $1\n  call _avp2m_m14_damp\n  add $8, %esp\n"
        "  pop %edx\n  pop %ecx\n  pop %eax\n  ret\n");

/* Compare thunks: replace "fcomp dword [9.0 / 0.01]". ST(0) = MagSqr; up to three more values sit
   below it (the stop site), so these use two FPU slots at most and no C call. The threshold goes
   through memory so the final fcomp sets C0/C3 exactly as the stock one did. EAX is restored; the
   flags are not used afterwards (fnstsw / test follow at both sites). */
#define M14_CMP(name, k, orig) \
    __asm__(".text\n.globl _" name "\n_" name ":\n" \
            "  cmpl $0, _g_m14_on\n  je 1f\n" \
            "  push %eax\n  movl _g_m14_ft, %eax\n  flds (%esi,%eax)\n  pop %eax\n" \
            "  fmuls _g_m14_k60\n  fld1\n  fcomi %st(1), %st\n  fcmovnb %st(1), %st\n  fstp %st(1)\n" \
            "  fmuls _" k "\n  fmul %st(0), %st\n  fstps _g_m14_thr\n  fcomps _g_m14_thr\n  ret\n" \
            "1:\n  fcomps _" orig "\n  ret\n");
M14_CMP("avp2m_m14_stop", "g_m14_kstop", "g_m14_ostop")
M14_CMP("avp2m_m14_move", "g_m14_kmove", "g_m14_omove")
void avp2m_m14_crouch(void); void avp2m_m14_ladder(void);
void avp2m_m14_stop(void); void avp2m_m14_move(void);

/* The instruction at rva is "<op> dword [abs]" (D8 xx) and abs holds the expected float. */
static int site_ok(uint8_t *b, uint32_t rva, uint8_t modrm, float want, DWORD size)
{
    uint8_t *c = b + rva;
    uint32_t abs;
    float v;
    if (rva + 6 > size || c[0] != 0xD8 || c[1] != modrm) return 0;
    abs = *(uint32_t *)(c + 2);
    if (abs < (uint32_t)(uintptr_t)b || abs + 4 > (uint32_t)(uintptr_t)b + size) return 0;
    memcpy(&v, (void *)(uintptr_t)abs, 4);
    return v == want;
}

/* "push 0 / push edx / mov ecx,esi" just before the damping fmul (the SetVelocity call being set up),
   and "fsubr dword [1.0]" 15 bytes before it. */
static int damp_ok(uint8_t *b, uint32_t rva, float want, DWORD size)
{
    static const uint8_t pre[5] = { 0x6A, 0x00, 0x52, 0x8B, 0xCE };
    uint8_t *c = b + rva;
    float one;
    if (!site_ok(b, rva, 0x0D, want, size) || memcmp(c - 5, pre, 5) != 0) return 0;
    if (c[-15] != 0xD8 || c[-14] != 0x2D) return 0;
    memcpy(&one, (void *)(uintptr_t)*(uint32_t *)(c - 13), 4);
    return one == 1.0f;
}

static void put_call(uint8_t *c, void (*fn)(void))
{
    DWORD old;
    if (!VirtualProtect(c, 6, PAGE_EXECUTE_READWRITE, &old)) return;
    c[0] = 0xE8;
    *(int32_t *)(c + 1) = (int32_t)((uint8_t *)(uintptr_t)fn - (c + 5));
    c[5] = 0x90;
    VirtualProtect(c, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), c, 6);
}

int avp2m_movement_fix(int on, void (*log)(const char *))
{
    static HMODULE done;
    const struct MoveSites *s;
    HMODULE m;
    uint8_t *b;
    DWORD size;
    int ex = avp2m_engine_build();
    g_m14_on = on != 0;
    if (!on || ex < 0 || ex > 1) return 0;
    m = GetModuleHandleA("cshell.dll");
    if (!m || m == done) return 0;
    done = m;
    b = (uint8_t *)m;
    {
        IMAGE_DOS_HEADER *d = (IMAGE_DOS_HEADER *)b;
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + d->e_lfanew);
        size = nt->OptionalHeader.SizeOfImage;
    }
    s = &k_move[ex];
    if (!site_ok(b, s->stop, 0x1D, 9.0f, size) || !site_ok(b, s->move, 0x1D, 0.01f, size)
        || !damp_ok(b, s->crouch, 0.5f, size) || !damp_ok(b, s->ladder, 0.75f, size)) {
        if (log) log("movement amounts per 60th of a second (M-14): cshell.dll code not recognised, not applied");
        return 0;
    }
    g_m14_ft = (int32_t)s->frame_time;
    put_call(b + s->stop, avp2m_m14_stop);
    put_call(b + s->move, avp2m_m14_move);
    put_call(b + s->crouch, avp2m_m14_crouch);
    put_call(b + s->ladder, avp2m_m14_ladder);
    if (log) log("movement amounts per 60th of a second (M-14): stop speed, minimum move, crouch and ladder damping");
    return 1;
}
