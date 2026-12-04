/* D3D's KickOff (0x00253E30), written by hand from the generated code so its wait can change.
 *
 * Before it hands the GPU a new PUT, KickOff sets the PFB write-buffer flush bit (NV_PFB_WBC, register
 * 0x100410 bit 16) and spins until the hardware clears it. On the console that is the time the CPU's
 * write-combining buffers take to drain, a few cycles. Here the register is plain memory, and the bit
 * was cleared only by the pushbuffer executor between commands (every 16, xbox_Nv2aAckBusyBits) or in
 * its idle passes, so the game thread waited for the render thread at every kickoff: on a 2-core laptop
 * (E6440, Linux) a third of the game thread's time was this loop, and the two threads took turns instead
 * of running side by side. Emulated memory needs no flush, so the bit is cleared at once, as xemu reads
 * NV_PFB_WBC as "no flush pending".
 *
 * The one time the executor holds the bit on purpose is a flip held for its vblank (RECOMP_FLIP_PACING,
 * off by default): that hold is how the title feels the console's FLIP_STALL, so it still waits then.
 *
 * RECOMP_KICK_FLUSH=0 (profiling builds) restores the old wait.
 *
 * scripts/manual_functions.json keeps the recompiler from generating this function again. Apart from
 * the wait (loc_00253E70) the body is the generated one. */
#define RECOMP_GENERATED_CODE
#include <stdlib.h>
#include "recomp/gen/recomp_funcs.h"
#ifdef __linux__
#include "linux_gpu_wait.h"
#endif

extern int nv2a_pb_exec_flip_held(void);

static int kick_flush_on(void)
{
    static volatile int on = -1;
    if (on < 0) { const char *e = getenv("RECOMP_KICK_FLUSH"); on = !(e && e[0] == '0'); }
    return on;
}

/* One pass of the KickOff wait on the flush bit at guest address `reg`. */
static void kick_flush_wait(uint32_t reg)
{
    volatile uint32_t *r = (volatile uint32_t *)XBOX_PTR(reg);
#ifdef __linux__
    extern int g_hitz_ab;   /* RECOMP_AB (testing): 1 = the old wait, to compare in one match */
    int old = !kick_flush_on() || g_hitz_ab == 1;
#else
    int old = !kick_flush_on();
#endif
    if (!old && !nv2a_pb_exec_flip_held()) {
#ifdef _MSC_VER
        _InterlockedAnd((volatile long *)r, ~0x10000L);
#else
        __atomic_fetch_and(r, ~0x10000u, __ATOMIC_SEQ_CST);
#endif
        return;
    }
#ifdef __linux__
    hitz_linux_gpu_wait_hint(r);   /* spins briefly, then sleeps until the executor clears it */
#else
    _mm_pause();
#endif
}

void sub_00253E30(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_flags; (void)_fa; (void)_fb; (void)_fas; (void)_fbs;

loc_00253E30: ;
    PUSH32(esp, esi);
    esi = ecx;
    eax = MEM32(esi + 8);
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(4) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 4 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_00253E42; /* je: equal / zero */

loc_00253E3A: ;
    edx = MEM32(esi + 0x76C);
    goto loc_00253E44;

loc_00253E42: ;
    edx = MEM32(esi);

loc_00253E44: ;
    _fa = (uint32_t)(HI8(eax)) & 0xFFu; _fb = (uint32_t)(0x20) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test HI8(eax), 0x20 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_00253EA6; /* jne: not equal / not zero */

loc_00253E49: ;
    eax = MEM32(0x269608);
    eax = MEM32(eax + 0x1C18);
    (void)0; /* sfence: cache/ordering hint, nothing to model */
    ecx = MEM32(eax + 0x100410);
    ecx = ecx | 0x10000;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* or result */
    MEM32(eax + 0x100410) = ecx;
    /* nop */

loc_00253E70: ;
    kick_flush_wait(eax + 0x100410);   /* hand-written: the flush completes at once (see the top) */
    _fa = (uint32_t)(MEM32(eax + 0x100410)) & 0xFFFFFFFFu; _fb = (uint32_t)(0x10000) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test MEM32(eax + 0x100410), 0x10000 (32-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_00253E70; /* jne: not equal / not zero */

loc_00253E7C: ;
    ecx = MEM32(esi + 0x1C10);
    edx = edx & 0xFFFFFFF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* and result */
    MEM32(ecx + 0x40) = edx;
    eax = MEM32(0x269160);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_00253EDE; /* je: equal / zero */

loc_00253E94: ;
    PUSH32(esp, 0x00253E99u); RECOMP_ABI_CALL(0x0024BAD0u, sub_0024BAD0); /* call 0x0024BAD0 */

loc_00253E99: ;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_00253E94; /* jne: not equal / not zero */

loc_00253E9D: ;
    MEM32(esi + 8) = MEM32(esi + 8) | 0x2000;
    _fa = (uint32_t)(MEM32(esi + 8)) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* or result */
    POP32(esp, esi);
    esp += 4; return; /* ret */

loc_00253EA6: ;
    eax = MEM32(esi);
    ecx = 0x269150;
    _fb = (uint32_t)(0x40) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* sub source, before the write */
    ecx = ecx - 0x40;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* sub result */
    MEM32(esi + 0x1C10) = ecx;
    eax = eax & 0xFFFFFFF;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* and result */
    MEM32(ecx + 0x40) = eax;
    edx = MEM32(esi + 0x1C10);
    MEM32(edx + 0x44) = eax;
    eax = MEM32(esi + 0x2C);
    ecx = MEM32(esi + 0x30);
    _fb = (uint32_t)(2) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* sub source, before the write */
    eax = eax - 2;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* sub result */
    MEM32(ecx) = eax;
    edx = MEM32(esi + 0x2468);
    MEM32(esi + 0x1DD4) = edx;

loc_00253EDE: ;
    POP32(esp, esi);
    esp += 4; return; /* ret */
}
