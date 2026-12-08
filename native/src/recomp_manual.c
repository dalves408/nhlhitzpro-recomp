/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdint.h>
#ifdef __linux__
#include "kernel.h"
#define RECOMP_TLS __thread
#else
#define RECOMP_TLS __declspec(thread)
#endif
#include <stddef.h>   /* ptrdiff_t */
#include <stdlib.h>   /* getenv */
#include <string.h>   /* memcpy */

/* ── ICALL trace ring buffer ───────────────────────────────── */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ── Register state (defined in xbox_memory_layout.c) ──────── */

extern RECOMP_TLS uint32_t g_eax;
extern ptrdiff_t g_xbox_mem_offset;

/* ── Manual function overrides ─────────────────────────────── */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
/* Task 3 fix attempt: complete queued IO callbacks on a LATER pump, as on hardware.
 *
 * The game's IO job list (head 0x3ADCFC) is drained by sub_001C9FC0. sub_001CA200
 * queues a read job plus a callback job (handler sub_001C9790, which calls the
 * completion routine, e.g. the loader's sub_0015C3D0) and then pumps immediately.
 * On the Xbox the read is overlapped, so the callback job does not run in that
 * first pump; it runs in a later one. Here reads finish synchronously, so the
 * completion ran nested inside the request. The group loader sub_00028AC0 does
 * "counter++ ; request(cb=sub_00028A70)" and sub_00028A70 posts event 0x117 when
 * the counter returns to 0, so with nested completion the counter hit 0 after
 * every request and 0x117 (load NewCrowd.pck) was posted once per group.
 *
 * sub_001C9790 is reached through an indirect call ([job+0x34]), so it can be
 * overridden here without regenerating. First visit of a job: report "pending"
 * (return 0, leave it queued; the pump stops). Second visit: run the real one.
 * RESULT: this STALLED the boot (nothing pumps the list again), so it is OFF by default.
 * RECOMP_DEFER_IO_CB=1 turns it on (diagnostic only).
 */
extern void sub_001C9790(void);
static int nhl_trace_loader = -1;
#define NHL_G32(a) (*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + (a)))
extern RECOMP_TLS uint32_t g_esp;
#define NHL_DEFER_SLOTS 256
static uint32_t nhl_defer_seen[NHL_DEFER_SLOTS];
static int nhl_defer_state = -1; /* -1 unread, 0 off, 1 on */
static unsigned nhl_defer_log;

static void nhl_io_cb_job_handler(void)
{
    uint32_t job = *(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp + 8);
    int i, free_slot = -1;
    /* Only the loader's own completion job is deferred; other IO callbacks keep their timing. */
    if (NHL_G32(job + 0x2C) != 0x0015C3D0u) { sub_001C9790(); return; }
    for (i = 0; i < NHL_DEFER_SLOTS; i++) {
        if (nhl_defer_seen[i] == job) {
            nhl_defer_seen[i] = 0;          /* second visit: complete it */
            if (nhl_trace_loader > 0 && NHL_G32(job + 0x2C) == 0x0015C3D0u) { uint32_t s = g_esp; fprintf(stderr, "[DEFER] 2nd visit job 0x%08X cb=0x15C3D0 stack:"); for (int k = 0; k < 24; k++) fprintf(stderr, " %08X", NHL_G32(s + 4*k)); fprintf(stderr, "\n"); }
            sub_001C9790();
            return;
        }
        if (free_slot < 0 && nhl_defer_seen[i] == 0) free_slot = i;
    }
    if (free_slot < 0) { sub_001C9790(); return; } /* table full: old behavior */
    nhl_defer_seen[free_slot] = job;
    if (nhl_trace_loader > 0 && NHL_G32(job + 0x2C) == 0x0015C3D0u) { uint32_t s = g_esp; fprintf(stderr, "[DEFER] 1st visit job 0x%08X cb=0x15C3D0 stack:", job); for (int k = 0; k < 24; k++) fprintf(stderr, " %08X", NHL_G32(s + 4*k)); fprintf(stderr, "\n"); }
    if (nhl_defer_log < 40) {
        nhl_defer_log++;
        fprintf(stderr, "[DEFER] io callback job 0x%08X deferred to next pump (#%u)\n", job, nhl_defer_log);
    }
    g_esp += 4;   /* ret */
    g_eax = 0;    /* "pending": pump stops, job stays queued */
}
/* Diagnostic tracer (Task 3): RECOMP_TRACE_LOADER=1 logs the group-load completion
 * callbacks and the loader completion routine with the counter at guest 0x3FCDFC.
 * All of these are reached through indirect calls, so no regeneration is needed. */
extern void sub_00028A70(void);
extern void sub_00028AA0(void);
extern void sub_00028A90(void);
extern void sub_0015C3D0(void);
static void nhl_tr_28A70(void) { fprintf(stderr, "[LDR] sub_00028A70 (group done) counter=%d before\n", (int)NHL_G32(0x3FCDFC)); sub_00028A70(); fprintf(stderr, "[LDR]   -> counter=%d\n", (int)NHL_G32(0x3FCDFC)); }
static void nhl_tr_28AA0(void) { fprintf(stderr, "[LDR] sub_00028AA0 (crowd loaded cb)\n"); sub_00028AA0(); }
static void nhl_tr_28A90(void) { fprintf(stderr, "[LDR] sub_00028A90 (load FAIL cb)\n"); sub_00028A90(); }
static void nhl_tr_15C3D0(void) { fprintf(stderr, "[LDR] sub_0015C3D0 (load completion) queued=%d\n", (int)NHL_G32(0x584A98)); sub_0015C3D0(); }
/* Task 3 fix: coalesce the "all groups loaded" event (0x117) across one batch.
 *
 * Event handler sub_0002A4C0 (registered via push 0x2A4C0 at 0x2AFA4) requests a
 * batch of resource groups with sub_00028AC0: "counter[0x3FCDFC]++ ; async load,
 * on completion call sub_00028A70". sub_00028A70 does "if (--counter == 0) post
 * event 0x117", and 0x117 starts the NewCrowd.pck load. On the Xbox the loads
 * complete after the whole batch has been queued, so the counter reaches 0 once.
 * Here every load finishes synchronously inside its own request, so the counter
 * goes 1 -> 0 after EACH of the ~20 requests and 0x117 is posted ~20 times, each
 * time re-loading and re-parsing NewCrowd.pck (~2 MB of never-freed contiguous
 * memory per pass) until the 64 MB arena is exhausted.
 *
 * Fix: while sub_0002A4C0 is on the stack, a counter that reaches 0 only sets a
 * pending flag; when the outermost sub_0002A4C0 returns, if the counter is still 0
 * the post happens exactly once (by running the original sub_00028A70 with the
 * counter set to 1). Both functions are reached through indirect calls (a stored
 * handler pointer and a loader callback pointer), so this needs no regeneration.
 * RECOMP_COALESCE_LOAD=0 disables it.
 */
extern void sub_0002A4C0(void);
extern RECOMP_TLS uint32_t g_ecx, g_edx;
static int nhl_coalesce_state = -1;
static int nhl_coalesce_depth;
static int nhl_coalesce_pending;
static unsigned nhl_coalesce_log;

static void nhl_coalesce_28A70(void)
{
    volatile uint32_t *ctr = (volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + 0x3FCDFC);
    if (nhl_coalesce_depth > 0) {
        *ctr = *ctr - 1;
        if (*ctr == 0) nhl_coalesce_pending = 1;
        if (nhl_coalesce_log < 60) { nhl_coalesce_log++; fprintf(stderr, "[COALESCE] group done inside batch: counter=%d pending=%d\n", (int)*ctr, nhl_coalesce_pending); }
        g_esp += 4;   /* ret */
        return;
    }
    sub_00028A70();
}

static void nhl_coalesce_2A4C0(void)
{
    uint32_t esp0 = g_esp; static unsigned dbg; static int dbgon = -1;
    if (dbgon < 0) { const char *e = getenv("RECOMP_TRACE_LOADER"); dbgon = (e && *e == '1'); }
    nhl_coalesce_depth++;
    if (dbgon && dbg < 40) fprintf(stderr, "[COALESCE] 2A4C0 enter esp=%08X ret=%08X depth=%d\n", esp0, *(volatile uint32_t*)((uintptr_t)g_xbox_mem_offset + esp0), nhl_coalesce_depth);
    sub_0002A4C0();
    if (dbgon && dbg++ < 40) fprintf(stderr, "[COALESCE] 2A4C0 exit esp=%08X (expected %08X) eax=%08X\n", g_esp, esp0+4, g_eax);
    nhl_coalesce_depth--;
    if (nhl_coalesce_depth == 0 && nhl_coalesce_pending) {
        volatile uint32_t *ctr = (volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + 0x3FCDFC);
        uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
        nhl_coalesce_pending = 0;
        if (*ctr == 0) {
            fprintf(stderr, "[COALESCE] batch finished, counter=0: posting event 0x117 once\n");
            *ctr = 1;
            g_esp -= 4;
            *(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp) = 0; /* dummy return address */
            sub_00028A70();    /* --counter == 0 -> posts 0x117, pops the dummy */
            g_eax = eax; g_ecx = ecx; g_edx = edx;
        } else {
            fprintf(stderr, "[COALESCE] batch finished, counter=%d (loads still outstanding): not posting\n", (int)*ctr);
        }
    }
}
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern int nhl_xpp_wait_hook_for(uint32_t xbox_va);
extern void nhl_xpp_wait_hook(void);
/* ── Determinism test (netplay groundwork) ─────────────────────
 *
 * NHL_DET_LOG=<file>: sub_00034000 is the game's pad update (it calls XAPI
 * XInputGetState, sub_002F7831) and is reached only through an indirect call,
 * so wrapping it here counts game input frames. After each call the hash of
 * the game's .data section (globals + bss) is appended to the file as
 * "<frame> <hash>". NHL_DET_DUMP=<frame> also writes .data at that frame to
 * <file>.<frame>.bin, to find which bytes differ between two runs.
 * Lockstep netplay needs two runs given the same inputs to stay identical. */
extern void sub_00034000(void);
extern volatile int32_t nhl_vt_frame;   /* kernel_hal.c */
extern int nhl_vt_enabled(void);
extern void nhl_vt_set_thread(void);
extern int nhl_vt_active(void);
extern void nhl_vt_sync(void);
extern int nhl_apu_lockstep_frame(void);   /* overrides/apu_core.c */
extern int nhl_ls_drain_dpcs(void);         /* overrides/kernel_hal.c */
extern void nhl_ls_frame_start(void);       /* overrides/kernel_hal.c */
extern long nhl_apu_self_grants(void);      /* overrides/apu_core.c */
extern long nhl_vt_reads_this_frame(void);  /* overrides/kernel_hal.c */
extern long nhl_vt_src[4];
extern volatile int32_t nhl_vbl_ev[4];
extern volatile int32_t nhl_apu_ev[4];         /* overrides/apu_core.c */         /* overrides/kernel_bridge.c */
extern int nhl_ls_gpu_settle(void);         /* overrides/xbox_memory_layout.c */                  /* overrides/kernel_hal.c: reads per source */
extern volatile int32_t nhl_timer_fires;       /* overrides/kernel_bridge.c */
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
static unsigned long nhl_det_tid(void) { return GetCurrentThreadId(); }
#else
static unsigned long nhl_det_tid(void) { return 0; }
#endif
#define NHL_DATA_START 0x00357220u
#define NHL_DATA_END   0x005A06B4u
extern int netplay_on(void);                 /* src/netplay.c */
extern void netplay_before_frame(uint32_t f);
extern void netplay_after_frame(uint32_t f, uint64_t hash);
extern int netplay_seed(uint32_t *seed);
extern int netplay_pad(unsigned port, uint8_t *g, uint32_t *packet);
extern unsigned netplay_ports(void);                 /* src/netplay.c: the game ports in use, 0 when not online */
static int nhl_det_state = -1;
static FILE *nhl_det_file;
static const char *nhl_det_path;
static unsigned long nhl_det_frame;
static unsigned long nhl_det_dumps[16];
static int nhl_det_ndumps, nhl_det_seed_set, nhl_det_sync_on;
static unsigned long nhl_det_sync_frame;
static uint32_t nhl_det_seed;
static int nhl_det_dump_wanted(unsigned long f)
{
    int i;
    for (i = 0; i < nhl_det_ndumps; i++) if (nhl_det_dumps[i] == f) return 1;
    return 0;
}

static uint64_t nhl_det_hash(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;
    for (i = 0; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/* NHL_DET_MASK=<file>: one byte per .data dword, nonzero = leave it out of the
 * fourth log column (values known to differ for reasons other than game logic). */
static uint8_t *nhl_det_mask;
#include "netplay_mask.inc"   /* NHL_NETPLAY_MASK: the default when NHL_DET_MASK is not set */
static uint64_t nhl_det_masked_hash(const uint8_t *p)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i, n = (NHL_DATA_END - NHL_DATA_START) / 4;
    if (!nhl_det_mask) return 0;
    for (i = 0; i < n; i++) {
        uint32_t w;
        if (nhl_det_mask[i]) continue;
        memcpy(&w, p + i * 4, 4);
        h = (h ^ w) * 0x100000001b3ull;
    }
    return h;
}

/* XInputGetState packet numbers: counted per call and restarted at the sync
 * point, so both runs store the same numbers in the game's 60-frame pad ring
 * (0x4DF640, 22 bytes per read). */
static uint32_t nhl_det_packet;
/* NHL_DET_WATCH=3FCE20,*58EA80+18 : guest dwords logged every frame; *A+O reads
 * the pointer at A and adds O. */
static struct { uint32_t addr, off; int deref; } nhl_det_watch[16];
static int nhl_det_nwatch;

static void nhl_det_34000(void)
{
    const uint8_t *data;
    long vt_reads, src[4];
    static long src_prev[4];
    /* Lockstep, before frame 1: every fixed pad plugged in and configured first
     * (overrides/ohci.c), then a quarter second for XAPI to take it in. The
     * timer thread still runs USB work until frame 1; after that a pad still
     * arriving would leave the pad update waiting forever (seen on Linux). */
    if (nhl_det_frame == 0 && nhl_vt_enabled()) {
        extern int nhl_usb_pads_settled(void);
        extern void xbox_HostSleepNs(uint64_t ns);
        int i, waited = 0;
        for (i = 0; i < 1500 && !nhl_usb_pads_settled(); i++, waited++) xbox_HostSleepNs(10000000ull);
        if (waited) xbox_HostSleepNs(250000000ull);
        if (nhl_det_file) fprintf(nhl_det_file, "# waited %d ms for USB pads (%s)\n", waited * 10,
                                  nhl_usb_pads_settled() ? "all in" : "TIMED OUT");
    }
    netplay_before_frame((uint32_t)nhl_det_frame + 1);   /* netplay.c: waits for this frame's inputs */
    sub_00034000();
    vt_reads = nhl_vt_reads_this_frame();   /* clock reads of the frame just ended, in virtual us */
    { int k; for (k = 0; k < 4; k++) { src[k] = nhl_vt_src[k] - src_prev[k]; src_prev[k] = nhl_vt_src[k]; } }
    data = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + NHL_DATA_START);
    nhl_det_frame++;
    nhl_vt_set_thread();
    /* Sync point (NHL_DET_SYNC=1, needs NHL_DET_SEED): the first frame the game
     * draws from its RNG. Frames and the virtual clock restart there, the way
     * two netplay machines would line up before play. */
    if (nhl_det_sync_on && !nhl_det_sync_frame && nhl_det_frame > 1 &&
        *(const uint32_t *)(data + (0x003ADD18u - NHL_DATA_START)) != nhl_det_seed) {
        nhl_det_sync_frame = nhl_det_frame;
        nhl_vt_sync();
        if (nhl_det_file) fprintf(nhl_det_file, "# sync at frame %lu\n", nhl_det_frame);
    }
    nhl_vt_frame = (long)(nhl_det_frame - nhl_det_sync_frame);   /* kernel_hal.c virtual clock */
    nhl_det_packet = (uint32_t)nhl_vt_frame + 1;   /* read by next frame's pad update */
    if (nhl_det_frame == 1 && nhl_det_file) {
        extern volatile int32_t nhl_pre_vblanks, nhl_pre_fallbacks;   /* overrides/kernel_hal.c, kernel_bridge.c */
        fprintf(nhl_det_file, "# first frame on thread %lu, virtual clock %s, vblanks before it %ld (host fallbacks %ld)\n",
                (unsigned long)nhl_det_tid(), !nhl_vt_enabled() ? "off" : nhl_vt_active() ? "on" : "ON ANOTHER THREAD",
                (long)nhl_pre_vblanks, (long)nhl_pre_fallbacks);
    }
    if (nhl_det_file) {
        fprintf(nhl_det_file, "%lu %016llx %08x %016llx\n", nhl_det_frame,
                (unsigned long long)nhl_det_hash(data, NHL_DATA_END - NHL_DATA_START),
                (unsigned)*(const uint32_t *)(data + (0x003ADD18u - NHL_DATA_START)),   /* RNG state */
                (unsigned long long)nhl_det_masked_hash(data));
        if (nhl_det_nwatch) {   /* NHL_DET_WATCH values, as extra lines */
            int i;
            fprintf(nhl_det_file, "w %ld %ld/%ld/%ld/%ld v%ld/%ld/%ld/%ld a%ld/%ld/%ld/%ld", vt_reads, src[0], src[1], src[2], src[3], (long)nhl_vbl_ev[0], (long)nhl_vbl_ev[1], (long)nhl_vbl_ev[2], (long)nhl_vbl_ev[3], (long)nhl_apu_ev[0], (long)nhl_apu_ev[1], (long)nhl_apu_ev[2], (long)nhl_apu_ev[3]);
            for (i = 0; i < nhl_det_nwatch; i++) {
                uint32_t a = nhl_det_watch[i].addr;
                if (nhl_det_watch[i].deref) a = NHL_G32(a) + nhl_det_watch[i].off;
                fprintf(nhl_det_file, " %08x", a ? (unsigned)NHL_G32(a) : 0u);
            }
            fprintf(nhl_det_file, "\n");
        }
        if (nhl_det_frame % 60 == 0) fflush(nhl_det_file);
    }
    if (netplay_on())
        netplay_after_frame((uint32_t)nhl_det_frame, nhl_det_masked_hash(data));
    if (nhl_det_frame == 1 && netplay_seed(&nhl_det_seed)) nhl_det_seed_set = 1;
    if (nhl_det_frame == 1 && nhl_det_seed_set)   /* the game's RNG state (srand is sub_001CB6A0) */
        *(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + 0x003ADD18u) = nhl_det_seed;
    if (nhl_det_sync_on ? (nhl_det_sync_frame && nhl_det_dump_wanted(nhl_det_frame - nhl_det_sync_frame))
                        : nhl_det_dump_wanted(nhl_det_frame)) {
        char name[1024];
        FILE *f;
        snprintf(name, sizeof name, "%s.%lu.bin", nhl_det_path, nhl_det_frame);
        f = fopen(name, "wb");
        if (f) { fwrite(data, 1, NHL_DATA_END - NHL_DATA_START, f); fclose(f); }
        if (getenv("NHL_DET_DUMP_RAM")) {   /* all 64 MB of guest RAM, for the heap */
            snprintf(name, sizeof name, "%s.%lu.ram", nhl_det_path, nhl_det_frame);
            f = fopen(name, "wb");
            if (f) { fwrite((const void *)(uintptr_t)g_xbox_mem_offset, 1, 64u << 20, f); fclose(f); }
        }
    }
    /* The APU makes this frame's audio frames now, while the game waits
     * (overrides/apu_core.c), so its writes land at the same point each run. */
    {   /* NHL_DET_GPUSYNC=1: the GPU catches up before the boundary (xbox_memory_layout.c) */
        static int gs = -1; static unsigned long gto;
        if (gs < 0) gs = getenv("NHL_DET_GPUSYNC") && atoi(getenv("NHL_DET_GPUSYNC")) > 0;
        if (gs && nhl_vt_enabled() && !nhl_ls_gpu_settle() && nhl_det_file && ++gto <= 20)
            fprintf(nhl_det_file, "# gpu settle timeout at frame %lu\n", nhl_det_frame);
    }
    nhl_ls_frame_start();   /* kernel_hal.c: 60 Hz pacing and this frame's vblank */
    if (nhl_vt_enabled() && !nhl_apu_lockstep_frame()) {
        static int said;
        if (nhl_det_file && said++ < 20)
            fprintf(nhl_det_file, "# apu lockstep timeout at frame %lu\n", nhl_det_frame);
    }
    {   /* kernel_hal.c: what the APU's interrupt queued, now */
        static unsigned long dpcs;
        dpcs += (unsigned long)nhl_ls_drain_dpcs();
        if (nhl_det_file && nhl_det_frame % 300 == 0)
            fprintf(nhl_det_file, "# dpcs run at frame boundaries: %lu, apu self-grants %ld, timer fires %ld\n",
                    dpcs, nhl_apu_self_grants(), (long)nhl_timer_fires);
    }
}

/* XAPI XInputGetState(handle, state) -- sub_002F7831, renamed in its generated file
 * by cmake/nhl_hooks.cmake so the game's direct call lands here. The state is a
 * DWORD packet number followed by XINPUT_GAMEPAD. The packet number counts USB
 * reports, which arrive in real time (about four a frame); under the determinism
 * test it counts calls instead, so it no longer depends on the host's timing. */
/* The game timer, sub_001D4910(uint64_t *out): rdtsc into *out, returns 1.
 * With the virtual clock on, the game thread reads the frame's start time. */
extern void nhl_orig_001D4910(void);
extern int nhl_vt_active(void);
extern uint64_t nhl_vt_frame_tsc(void);
extern int nhl_vt_enabled(void);
extern void nhl_vt_set_thread(void);
void sub_001D4910(void)
{
    /* The game timer's first reader is the game's startup code: give that
     * thread the virtual clock from there, not from the first pad update. */
    if (nhl_vt_enabled()) nhl_vt_set_thread();
    if (nhl_vt_active()) {
        uint32_t out = NHL_G32(g_esp + 4);
        uint64_t t = nhl_vt_frame_tsc();
        NHL_G32(out) = (uint32_t)t;
        NHL_G32(out + 4) = (uint32_t)(t >> 32);
        g_eax = 1;
        g_esp += 8;   /* ret 4 */
        return;
    }
    nhl_orig_001D4910();
}

extern void nhl_xapi_XInputGetState(void);
/* The game port behind an XInputGetState handle. The state address does not say (the game's 60-entry ring takes
 * the reads of all its pads, interleaved), so: the game reads its pads in port order every time it polls, and in
 * an online game every pad is plugged in before the first frame, so the handles first seen 1st, 2nd, ... are the
 * ports in use (netplay_ports()), lowest first. Both PCs open them in the same order and agree. */
static unsigned nhl_pad_port(uint32_t handle)
{
    static uint32_t seen[4];
    static int nseen;
    unsigned used = netplay_ports(), p;
    int i, rank = -1;
    for (i = 0; i < nseen; i++) if (seen[i] == handle) { rank = i; break; }
    if (rank < 0) {
        if (nseen == 4) return 0;
        rank = nseen; seen[nseen++] = handle;
        fprintf(stderr, "[NETPLAY] pad handle %08X is pad %d\n", handle, rank + 1);
    }
    if (!used) used = 0xF;
    for (p = 0; p < 4; p++)
        if ((used >> p) & 1) { if (rank-- == 0) return p; }
    return 0;
}

void sub_002F7831(void)
{
    uint32_t state = NHL_G32(g_esp + 8), handle = NHL_G32(g_esp + 4);
    nhl_xapi_XInputGetState();
    {   /* An online game skips the intro movies (overrides/nhl_skip_intros.h): while one is open every pad read
         * sees Start + A, pressed on every other read of that pad, with a new packet number. In lockstep both PCs
         * open and close the movies on the same frames, so both see the same presses (and the agreed input of
         * the pad ring below is not used for those frames). */
        extern int nhl_intro_playing(void);
        static uint32_t pk[4], logged;
        if (state && nhl_intro_playing()) {
            uint8_t *g = (uint8_t *)((uintptr_t)g_xbox_mem_offset + state + 4);
            unsigned port = nhl_pad_port(handle);
            int down = (++pk[port] & 1) != 0;
            if (logged++ < 4) fprintf(stderr, "  [PAD] intro movie: skip press on pad read at 0x%08X\n", state);
            memset(g, 0, 18);
            if (down) { g[0] = 0x10; g[2] = 0xFF; }   /* wButtons START, analog A */
            NHL_G32(state) = 0x40000000u + pk[port];
            g_eax = 0;
            return;
        }
    }
    /* Netplay: a read into the game's pad ring gets the agreed input of its handle's port. (The port used to be
     * worked out from the ring entry, which was wrong: each pad got its own input on half its reads and nothing
     * on the others, so held buttons repeated and the sticks kept snapping back.) */
    if (state && g_eax == 0 && state >= 0x4DF640u && state < 0x4DF640u + 60u * 4u * 22u) {
        uint8_t g[18];
        uint32_t pk;
        if (netplay_on() && netplay_pad(nhl_pad_port(handle), g, &pk)) {
            NHL_G32(state) = pk;
            memcpy((void *)((uintptr_t)g_xbox_mem_offset + state + 4), g, 18);
            return;
        }
    }
    if (nhl_det_state > 0 && state && g_eax == 0) {
        NHL_G32(state) = nhl_det_packet;
    }
}

static int nhl_det_enabled(void)
{
    if (nhl_det_state < 0) {
        const char *d = getenv("NHL_DET_DUMP");
        nhl_det_path = getenv("NHL_DET_LOG");
        nhl_det_state = nhl_det_path && *nhl_det_path;
        if (nhl_det_state) nhl_det_file = fopen(nhl_det_path, "w");
        if (netplay_on()) nhl_det_state = 1;   /* the frame boundary is netplay's too */
        if (!nhl_det_path) nhl_det_path = "netplay-det";
        while (d && *d && nhl_det_ndumps < 16) {      /* "300,3000,6000" */
            char *end;
            unsigned long v = strtoul(d, &end, 10);
            if (end == d) break;
            nhl_det_dumps[nhl_det_ndumps++] = v;
            d = *end == ',' ? end + 1 : end;
        }
        d = getenv("NHL_DET_SEED");
        if (d && *d) { nhl_det_seed = (uint32_t)strtoul(d, NULL, 16); nhl_det_seed_set = 1; }
        nhl_det_sync_on = nhl_det_seed_set && getenv("NHL_DET_SYNC") != NULL;
        d = getenv("NHL_DET_WATCH");
        while (d && *d && nhl_det_nwatch < 16) {
            char *e;
            int deref = (*d == '*');
            if (deref) d++;
            nhl_det_watch[nhl_det_nwatch].deref = deref;
            nhl_det_watch[nhl_det_nwatch].addr = (uint32_t)strtoul(d, &e, 16);
            nhl_det_watch[nhl_det_nwatch].off = (*e == '+') ? (uint32_t)strtoul(e + 1, &e, 16) : 0;
            nhl_det_nwatch++;
            d = (*e == ',') ? e + 1 : NULL;
        }
        d = getenv("NHL_DET_MASK");
        if (d && *d) {
            FILE *mf = fopen(d, "rb");
            size_t n = (NHL_DATA_END - NHL_DATA_START) / 4;
            nhl_det_mask = (uint8_t *)calloc(n, 1);
            if (mf && nhl_det_mask && fread(nhl_det_mask, 1, n, mf) != n) { free(nhl_det_mask); nhl_det_mask = NULL; }
            if (mf) fclose(mf);
        } else if (netplay_on()) {   /* the built-in mask (netplay_mask.inc), so the sync check means something */
            size_t n = (NHL_DATA_END - NHL_DATA_START) / 4, k;
            nhl_det_mask = (uint8_t *)calloc(n, 1);
            for (k = 0; nhl_det_mask && k < sizeof NHL_NETPLAY_MASK / sizeof NHL_NETPLAY_MASK[0]; k++) {
                uint32_t a;
                for (a = NHL_NETPLAY_MASK[k][0]; a < NHL_NETPLAY_MASK[k][1]; a += 4)
                    if (a >= NHL_DATA_START && a < NHL_DATA_END) nhl_det_mask[(a - NHL_DATA_START) / 4] = 1;
            }
        }
    }
    return nhl_det_state;
}

recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    if (xbox_va == 0x00034000u && nhl_det_enabled()) return nhl_det_34000;
    if (xbox_va >= 0xFE000000u && nhl_xpp_wait_hook_for(xbox_va)) return nhl_xpp_wait_hook;
    if (xbox_va == 0x0002A4C0u || xbox_va == 0x00028A70u) {
        if (nhl_coalesce_state < 0) { const char *e = getenv("RECOMP_COALESCE_LOAD"); nhl_coalesce_state = !(e && *e == '0'); }
        if (nhl_coalesce_state) return xbox_va == 0x0002A4C0u ? nhl_coalesce_2A4C0 : nhl_coalesce_28A70;
    }
    if (nhl_trace_loader < 0) { const char *e = getenv("RECOMP_TRACE_LOADER"); nhl_trace_loader = (e && *e == '1'); }
    if (nhl_trace_loader) {
        if (xbox_va == 0x00028A70u && !nhl_coalesce_state) return nhl_tr_28A70;
        if (xbox_va == 0x00028AA0u) return nhl_tr_28AA0;
        if (xbox_va == 0x00028A90u) return nhl_tr_28A90;
        if (xbox_va == 0x0015C3D0u) return nhl_tr_15C3D0;
    }
    if (xbox_va == 0x001C9790u) {
        if (nhl_defer_state < 0) { const char *e = getenv("RECOMP_DEFER_IO_CB"); nhl_defer_state = (e && *e == '1'); }
        if (nhl_defer_state) return nhl_io_cb_job_handler;
    }
    /*
     * TODO: Add your overrides here. Examples:
     *
     * if (xbox_va == 0x00012345) return traced_sub_00012345;
     * if (xbox_va == 0x00067890) return stub_00067890;
     * if (xbox_va == 0x000ABCDE) return fixed_sub_000ABCDE;
     */

    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    /* Dump last 16 call targets from the ring buffer */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    /* Who called: the guest return address is on top of the stack, and the
     * words below it that look like code addresses are the callers up the
     * chain. Informational only; the skip itself is unchanged. One buffer,
     * one write: other threads log to stderr concurrently. */
    {
        char buf[1400];
        int n;
        uint32_t s = g_esp, obj = NHL_G32(s + 4u), td = NHL_G32(s + 0x18u), k, shown = 0;
        n = snprintf(buf, sizeof buf, "[ICALL]   esp=0x%08X ret=0x%08X arg1=0x%08X arg2=0x%08X obj@arg1:",
                     s, NHL_G32(s), obj, NHL_G32(s + 8u));
        if (obj < 0x07F00000u)
            for (k = 0; k < 12 && n < 1000; k++)
                n += snprintf(buf + n, sizeof buf - n, " %08X", NHL_G32(obj + 4u * k));
        n += snprintf(buf + n, sizeof buf - n, " | td@[esp+0x18]=0x%08X:", td);
        if (td >= 0x80000000u && td < 0x84000000u)
            for (k = 0; k < 12 && n < 1100; k++)
                n += snprintf(buf + n, sizeof buf - n, " %08X", NHL_G32(td + 4u * k));
        n += snprintf(buf + n, sizeof buf - n, " | raw[esp+0x20..]:");
        for (k = 8; k < 16; k++)
            n += snprintf(buf + n, sizeof buf - n, " %08X", NHL_G32(s + 4u * k));
        {
            uint32_t o2 = NHL_G32(s + 0x28u), vt;
            if (o2 > 0x10000u && o2 < 0x07F00000u) {
                vt = NHL_G32(o2);
                n += snprintf(buf + n, sizeof buf - n, " | o2=0x%08X vt=0x%08X vt[0..3]:", o2, vt);
                if (vt > 0x10000u && vt < 0x07F00000u)
                    for (k = 0; k < 4; k++)
                        n += snprintf(buf + n, sizeof buf - n, " %08X", NHL_G32(vt + 4u * k));
            }
        }
        {
            /* [0x530000]+4 is the asset manager `this` that sub_000C81A0 caches in [0x4ED33C];
             * m = saved edi in sub_00155600's frame (only meaningful for the 0x14EBBB skip). */
            uint32_t g = NHL_G32(0x530000u), m1 = (g > 0x10000u && g < 0x07F00000u) ? NHL_G32(g + 4u) : 0,
                     m2 = NHL_G32(s + 0x44u);
            n += snprintf(buf + n, sizeof buf - n, " | mgr[0x530000]->+4=0x%08X:", m1);
            if (m1 > 0x10000u && m1 < 0x07F00000u)
                for (k = 0; k < 7; k++)
                    n += snprintf(buf + n, sizeof buf - n, " +%02X=%08X", 0xA8 + 4 * k, NHL_G32(m1 + 0xA8u + 4u * k));
            n += snprintf(buf + n, sizeof buf - n, " | mgr@[esp+0x44]=0x%08X", m2);
            if (m2 > 0x10000u && m2 < 0x07F00000u)
                n += snprintf(buf + n, sizeof buf - n, " +BC=%08X", NHL_G32(m2 + 0xBCu));
        }
        n += snprintf(buf + n, sizeof buf - n, " | code-range stack words:");
        for (k = 0; k < 64 && shown < 8 && n < 1300; k++) {
            uint32_t w = NHL_G32(s + 4u * k);
            if (w >= 0x00010000u && w < 0x005B0000u) {
                n += snprintf(buf + n, sizeof buf - n, " [+%02X]%08X", 4 * k, w);
                shown++;
            }
        }
        snprintf(buf + n, sizeof buf - n, "\n");
        fputs(buf, stderr);
    }    fflush(stderr);
}

/* ── Untranslated instructions ───────────────────────────────────────────
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * The default trap exits with code 86 at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
#include <stdlib.h>

void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = !trap || *trap != '0'; /* Fail closed unless explicitly disabled. */

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X"
                " (default: stop; RECOMP_UNIMPL_TRAP=0 permits diagnostic continuation)\n",
                text, va);
        fflush(stderr);
    }
    if (stop) _Exit(86); /* Diagnostic stop without the Debug CRT abort dialog. */
}

/* Guest RAM is coherent host-backed memory with no emulated CPU cache.
 * WBINVD therefore has no dirty guest lines to write back or invalidate.
 * Preserve memory ordering without executing the privileged host opcode.
 * This does not drain or acknowledge NV2A GPU commands.
 */
#ifdef _WIN32
#include <windows.h>
#endif
void nhl_guest_wbinvd(void)
{
#ifdef _WIN32
    MemoryBarrier();
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif

}

/* Replace the GPU-interrupt sleep with a wait on the executor's actual
 * completion word. No submitted values are copied into completion memory.
 * Target is the fence record selected by D3D at guest 0x00254037.
 */
/* What the renderer is doing when it is slow (a shader compile and link, for example): set by the renderer around
 * that work and named in the stall report below, so a hang says where it is. */
const char *volatile nhl_gl_op;
volatile unsigned long long nhl_gl_op_start;

int g_hitz_ab = -1;   /* A/B test switch (backend_gl.c RECOMP_AB); -1 = not testing */
void nhl_wait_gpu_fence(uint32_t word, uint32_t target)
{
    volatile LONG *completed = (volatile LONG *)((uintptr_t)g_xbox_mem_offset + word);
    ULONGLONG start = GetTickCount64(), noted = start;
    /* The wait gives up (and the game stops with code 87) when the GPU side makes no progress. 10 s was too short
     * for a first run on a slow machine, where every shader is compiled on the spot: 60 s now, and
     * RECOMP_GPU_WAIT_MS changes it. It says so every 5 s while it waits. */
    static unsigned long limit_ms;
    if (!limit_ms) {
        const char *e = getenv("RECOMP_GPU_WAIT_MS");
        limit_ms = e && atol(e) > 0 ? (unsigned long)atol(e) : 60000ul;
    }
    extern int xbox_time_paused(void);   /* kernel_hal.c */
    while ((int32_t)((uint32_t)InterlockedCompareExchange(completed, 0, 0) - target) < 0) {
        ULONGLONG now = GetTickCount64();
        /* A menu over the game pauses it inside flip(): the GPU side waits for the player then, so that time
         * does not count (an E6440 run stopped here after a minute in the online menu). */
        if (xbox_time_paused()) { start = noted = now; Sleep(1); continue; }
        if (now - start > limit_ms) {
            const char *op = nhl_gl_op;
            fprintf(stderr, "[GPUWAIT] stalled: word=%08X completed=%08X target=%08X after %lu ms; renderer: %s%s\n",
                    word, (uint32_t)*completed, target, limit_ms, op ? op : "idle or unknown",
                    op ? " (since it started the render thread has not come back)" : "");
            _Exit(87);
        }
        if (now - noted >= 5000) {
            const char *op = nhl_gl_op;
            noted = now;
            fprintf(stderr, "[GPUWAIT] still waiting after %llu s: completed=%08X target=%08X; renderer: %s (%llu ms)\n",
                    (unsigned long long)((now - start) / 1000), (uint32_t)*completed, target,
                    op ? op : "idle or unknown", op ? (unsigned long long)(now - nhl_gl_op_start) : 0ull);
        }
        Sleep(1);
    }
}

/* ---- Diagnostic: RECOMP_WATCH_VA=<hex guest VA> logs every write to that dword (default off).
 * The page holding it is made read-only; a vectored handler logs old/new value, thread id, time and
 * the code-range words on the guest stack (the guest callers), then single-steps the write and
 * re-protects. Writes by another thread during that one instruction are missed. Used to find who
 * stores [asset manager + 0xBC] (boot hang investigation). Not a fix. */
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef _WIN32
static uintptr_t nhl_watch_host;          /* host address of the watched dword */
static uintptr_t nhl_watch_page;          /* host page base */
static uint32_t  nhl_watch_va;
static __declspec(thread) uint32_t nhl_watch_old;
static __declspec(thread) int nhl_watch_stepping;

static LONG CALLBACK nhl_watch_veh(EXCEPTION_POINTERS *ep)
{
    DWORD old;
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[0] == 1) {
        uintptr_t a = (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];
        if (a >= nhl_watch_page && a < nhl_watch_page + 0x1000) {
            nhl_watch_old = *(volatile uint32_t *)nhl_watch_host;
            VirtualProtect((void *)nhl_watch_page, 0x1000, PAGE_READWRITE, &old);
            nhl_watch_stepping = 1;
            ep->ContextRecord->EFlags |= 0x100;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    } else if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP && nhl_watch_stepping) {
        uint32_t now = *(volatile uint32_t *)nhl_watch_host;
        nhl_watch_stepping = 0;
        VirtualProtect((void *)nhl_watch_page, 0x1000, PAGE_READONLY, &old);
        if (now != nhl_watch_old) {
            char buf[600]; int n; uint32_t s = g_esp, k, shown = 0;
            n = snprintf(buf, sizeof buf, "[WATCH] %08X: %08X -> %08X tid=%lu t=%llums esp=%08X stack:", nhl_watch_va,
                         nhl_watch_old, now, GetCurrentThreadId(), (unsigned long long)GetTickCount64(), s);
            if (s > 0x10000u && s < 0x07F00000u)
                for (k = 0; k < 96 && shown < 8; k++) {
                    uint32_t w = NHL_G32(s + 4u * k);
                    if (w >= 0x00010000u && w < 0x005B0000u) { n += snprintf(buf + n, sizeof buf - n, " [+%02X]%08X", 4 * k, w); shown++; }
                }
            snprintf(buf + n, sizeof buf - n, "\n");
            fputs(buf, stderr);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void nhl_watch_start(void)
{
    const char *e = getenv("RECOMP_WATCH_VA");
    DWORD old;
    if (!e || !*e) return;
    nhl_watch_va = (uint32_t)strtoul(e, NULL, 16);
    nhl_watch_host = (uintptr_t)g_xbox_mem_offset + nhl_watch_va;
    nhl_watch_page = nhl_watch_host & ~(uintptr_t)0xFFF;
    AddVectoredExceptionHandler(1, nhl_watch_veh);
    if (!VirtualProtect((void *)nhl_watch_page, 0x1000, PAGE_READONLY, &old))
        fprintf(stderr, "[WATCH] VirtualProtect failed err=%lu\n", GetLastError());
    else
        fprintf(stderr, "[WATCH] armed on guest VA 0x%08X (host page %p), value now %08X\n", nhl_watch_va, (void *)nhl_watch_page, *(volatile uint32_t *)nhl_watch_host);
}
#endif


/* XPP synchronous URB wait: diagnostic (RECOMP_XPP_WAIT_LOG=1), the fix itself is in main.c.
 *
 * sub_002F7659 (XPP's synchronous control request, called from the game's pad
 * init sub_000337E0/sub_00034000) builds its request object on the caller's
 * STACK (URB at [ebp-0x48], completion routine sub_002F8945 = KeSetEvent), and
 * builds the KEVENT it waits on by writing the header bytes itself
 * ([ebp-0x18]=0 type, [ebp-0x16]=4 size) -- no KeInitializeEvent. sub_002F8956
 * then calls KeWaitForSingleObject (import slot 0x2FEA00, call at 0x2F897C, return
 * 0x2F8983) with a 50 ms timeout. The kernel layer only knows events made by
 * KeInitializeEvent, so without RECOMP_TITLE_KEVENTS=1 it passes the stack address
 * to Win32 as a HANDLE and the wait fails AT ONCE with STATUS_UNSUCCESSFUL
 * (0xC0000001). XPP treats "not 0x102" as done and returns while the request is
 * still queued in the OHCI; the caller's frame is reused, and later the OHCI
 * completion (ISR thread, sub_002FDC32 -> 2FD8CD -> 2FD72B -> 2F8419) runs a
 * completion routine out of that recycled slot: the stale "[urb+8]=4" call
 * (skip 1, every boot), and when the slot is the live loader frame of
 * sub_00155600 it zeroes [loader+0x28] -> call through null (skip 2) -> the
 * font load never completes -> hang.
 * On the console the wait blocks until the OHCI completes the transfer.
 * RECOMP_XPP_WAIT_FIX=1 (main.c) turns RECOMP_TITLE_KEVENTS on, which makes
 * that wait real. This hook only logs the outcome of that one wait. */
#ifdef _WIN32
#include <windows.h>
#endif
static int nhl_xpp_wait_log = -1;
static unsigned nhl_xpp_wait_n;

int nhl_xpp_wait_hook_for(uint32_t xbox_va)
{
    if (nhl_xpp_wait_log < 0) { const char *l = getenv("RECOMP_XPP_WAIT_LOG"); nhl_xpp_wait_log = (l && l[0] == '1'); }
    if (!nhl_xpp_wait_log) return 0;
    return xbox_va == NHL_G32(0x002FEA00u);   /* XPP's KeWaitForSingleObject import */
}

void nhl_xpp_wait_hook(void)
{
    uint32_t esp = g_esp;
    uint32_t ret = NHL_G32(esp);
    int ours = (ret == 0x002F8983u);
    unsigned long long t0 = ours ? GetTickCount64() : 0;
    recomp_func_t orig = recomp_lookup_kernel(NHL_G32(0x002FEA00u));
    uint32_t obj = NHL_G32(esp + 4);
    if (orig) orig();
    if (ours && nhl_xpp_wait_n++ < 32)
        fprintf(stderr, "[XPPWAIT] KeWait(obj %08X, from XPP 0x2F8983) -> status=0x%X after %llu ms (0x102 = timed out, 0xC0000001 = bad handle) tid=%lu\n",
                obj, (unsigned)g_eax, (unsigned long long)(GetTickCount64() - t0), GetCurrentThreadId());
}
