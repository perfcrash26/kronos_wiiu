/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* kronos_bench on the Wii U: per-core load (idle spinners), a PC sampler on the emulation core and a stall watchdog.
 * From the pcsx_rearmed Wii U bench (bench_stats.c, bench_diag.c). The "samp" lines have that bench's format, so
 * A report tool reads them with the nm listing of kronos_bench.elf.
 *
 * Rules kept here (console safety): started late (after the game runs), the alarm is
 * cancelled and the spinners told to leave before the app exits, and nothing is joined. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <coreinit/alarm.h>
#include <coreinit/codegen.h>
#include <coreinit/context.h>
#include <coreinit/core.h>
#include <coreinit/dynload.h>
#include <coreinit/event.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include "bench_wiiu.h"
#include "krprof.h"	/* the guest profiler takes the emulation core's samples (prof=1) */
#include "krledger.h"	/* gap=1: krl_phase, krl_cur_sh2 */
#include <coreinit/debug.h>
#include <coreinit/memorymap.h>
#include <coreinit/interrupts.h>
#include <stdlib.h>

void blog(const char *fmt, ...);

/* ---- per-core idle time: priority-31 spinners ---- */

static volatile uint64_t idle_ticks[3];
static uint64_t idle_mark[3];
static OSTime mark_time;
static volatile int spin_stop, spin_on;
static OSThread spinner[3];
static uint8_t spinner_stack[3][16 * 1024] __attribute__((aligned(16)));

static int spinner_main(int core, const char **argv)
{
    OSTime last = OSGetSystemTime();
    const OSTime gap = OSMicrosecondsToTicks(20);   /* a longer gap means something else ran on this core */
    (void)argv;
    while (!spin_stop) {
        OSTime t = OSGetSystemTime();
        if (t - last < gap)
            idle_ticks[core] += t - last;
        last = t;
    }
    return 0;
}

static void spinners_start(void)
{
    static const OSThreadAttributes aff[3] = { OS_THREAD_ATTRIB_AFFINITY_CPU0, OS_THREAD_ATTRIB_AFFINITY_CPU1,
                                               OS_THREAD_ATTRIB_AFFINITY_CPU2 };
    int c;
    for (c = 0; c < 3; c++)	/* a second run: the last run's spinners must have left their loop */
        if (spinner[c].entryPoint && !OSIsThreadTerminated(&spinner[c]))
            return;
    spin_stop = 0;
    for (c = 0; c < 3; c++) {
        OSCreateThread(&spinner[c], spinner_main, c, NULL, spinner_stack[c] + sizeof(spinner_stack[c]),
                       sizeof(spinner_stack[c]), 31, aff[c]);
        OSSetThreadName(&spinner[c], "kronos idle");
        OSResumeThread(&spinner[c]);
    }
    spin_on = 1;
}

/* busy percent per core since the last call */
void bench_prof_cores(const char *label, int frame)
{
    OSTime now = OSGetSystemTime();
    int busy[3], c;
    if (!spin_on)
        return;
    for (c = 0; c < 3; c++) {
        uint64_t idle = idle_ticks[c];
        double span = (double)(now - mark_time);
        busy[c] = span > 0 ? (int)(100.0 - 100.0 * (double)(idle - idle_mark[c]) / span + 0.5) : 0;
        idle_mark[c] = idle;
    }
    mark_time = now;
    blog("CORES %s f=%d busy0=%d busy1=%d busy2=%d", label, frame, busy[0], busy[1], busy[2]);
}

/* ---- PC sampler: a periodic alarm on the calling (emulation) core ---- */

#define SAMP_SLOTS 32768
/* one table set per core: [emulation core] is armed by the caller; with samplercores=1 the other two cores get
 * their own alarm, armed and cancelled by a helper thread on that core (an alarm fires on the core that set it) */
static uint32_t samp_pc_t[3][SAMP_SLOTS], samp_cnt_t[3][SAMP_SLOTS];
static uint32_t samp_lr_t[3][SAMP_SLOTS], samp_lr_cnt_t[3][SAMP_SLOTS];
static volatile uint32_t samp_n_t[3], samp_lost_t[3];
static volatile int samp_active;
static OSAlarm samp_alarm, samp_core_alarm[3];
static OSThread samp_armer[3];
static OSEvent samp_core_stop;
static int samp_hz, samp_emu_core = 1, samp_armers_up;
int bench_prof_sampler_cores;	/* samplercores=1: sample cores 0 and 2 as well */

static void samp_add(uint32_t *keys, uint32_t *counts, uint32_t key, volatile uint32_t *lost)
{
    uint32_t i = (key >> 2) * 2654435761u % SAMP_SLOTS, n;
    for (n = 0; n < 64; n++, i = (i + 1) % SAMP_SLOTS) {
        if (keys[i] == key) {
            counts[i]++;
            return;
        }
        if (!keys[i]) {
            keys[i] = key;
            counts[i] = 1;
            return;
        }
    }
    (*lost)++;
}

/* emulation core: the running SH-2's guest PC per sample (wiiu/measure/krledger.h), slave PCs with bit 0 set;
 * busy-wait loops show as a few hot guest PCs */
extern uint32_t krl_guest_pc(int *which);
static uint32_t samp_gpc[SAMP_SLOTS], samp_gpc_cnt[SAMP_SLOTS];
static volatile uint32_t samp_gwho[3], samp_glost;	/* none, master, slave */

/* emulation core, who the time belongs to (per-thread OS samples, the back-chain caller; an early version put
 * 10-13 % of core 1 at one coreinit address, 0103d2f0, the scheduler's unlock that Citra and pcsx also saw):
 *   thr     every sample by interrupted thread (OSGetCurrentThread in the alarm: 1 = the emulation thread, 3 = none,
 *           else the OSThread address, named by a "thrname" line)
 *   systhr  samples in system code (0x01000000-0x017fffff) by interrupted thread
 *   sys     samples in system code by their first caller of ours: LR, else the first return address found walking
 *           the back chain (2 = the caller is generated code, 1 = none found) */
static uint32_t samp_thr[SAMP_SLOTS], samp_thr_cnt[SAMP_SLOTS];
static uint32_t samp_systhr[SAMP_SLOTS], samp_systhr_cnt[SAMP_SLOTS];
static uint32_t samp_sys[SAMP_SLOTS], samp_sys_cnt[SAMP_SLOTS];
static volatile uint32_t samp_xlost;
static OSThread *samp_emu_thread;
static uint32_t samp_cg_lo, samp_cg_hi;	/* the codegen area */
static uint32_t samp_stk_lo, samp_stk_hi;	/* the emulation thread's stack (the profiler: its context is the interrupted one) */

static uint32_t samp_ours(uint32_t a)	/* 0 not ours, 2 generated code, else the address */
{
    if (a >= samp_cg_lo && a < samp_cg_hi)
        return 2;
    return (a >= 0x02000000 && a < 0x10000000) ? a : 0;
}

static uint32_t samp_sys_caller(OSContext *ctx, uint32_t lr)
{
    OSThread *t = OSGetCurrentThread();
    uint32_t sp, lo, hi, i, r;
    if ((r = samp_ours(lr)))
        return r;
    if (!t)
        return 1;
    hi = (uint32_t)t->stackStart;
    lo = (uint32_t)t->stackEnd;
    if (lo > hi) {
        uint32_t x = lo;
        lo = hi;
        hi = x;
    }
    sp = ctx->gpr[1];
    for (i = 0; i < 8; i++) {
        uint32_t frame, ret;
        if (sp < lo || sp + 8 > hi || (sp & 3))
            return 1;
        frame = *(volatile uint32_t *)sp;
        if (frame < lo || frame + 8 > hi || frame <= sp)
            return 1;
        ret = *(volatile uint32_t *)(frame + 4);
        if ((r = samp_ours(ret)))
            return r;
        sp = frame;
    }
    return 1;
}

/* ---- who has core 1 when the emulation thread does not (gap=1) ----
 * census   at the run's start and end (any run, no sampler needed): every thread of the process (the active list),
 *          its priority, affinity, state and run time per core (OSContext coretime, OSThread coreTimeConsumedNs,
 *          wakeCount): core-1 time by thread without any sampling
 * classes  every emulation-core sample by (current thread is the emulation thread, the alarm's context is the
 *          emulation thread's OSContext, r1 in the emulation thread's stack) x the SH-2 running (krl_cur_sh2)
 * records  each sample outside the emulation thread's own context (current thread not it, or r1 not on its stack):
 *          the interrupted srr0 / lr / srr1 / r1, the current thread and the context pointer, the emulation thread's
 *          saved context (srr0, lr, r1, state) with a back-chain walk on its stack (where it is blocked), and a short
 *          walk on the current thread's stack
 * alarm    the callback's own time and the interval between callbacks (a late alarm = interrupts were off)
 * Dumped to <bench dir>/gap_<label>.txt. */
int bench_prof_gap;
#define GREC_N 16384
#define GECH 8
#define GOCH 4
typedef struct {
    uint32_t t, cur, ctx, pc, lr, srr1, sp, fl;	/* fl: who | cls << 2 | in_gen << 5 | phase << 8 | outer << 16 | estate << 24 */
    uint32_t epc, elr, esp, ech[GECH], och[GOCH];
} grec;
static grec g_rec[GREC_N];
static volatile uint32_t g_nrec, g_nskip;
static uint32_t g_cls[8][3];	/* [cur==emu | ctx==emu ctx << 1 | sp in emu stack << 2][who] */
#define GTHR_N 32
static uint32_t g_thr[GTHR_N], g_thr_cnt[GTHR_N][3], g_thr_lost;	/* samples by current thread x who */
#define GHIST_N 200	/* alarm intervals in 25 us buckets */
static uint32_t g_hist[GHIST_N + 1], g_last_tick, g_cost_max;
static uint64_t g_cost;	/* ticks inside samp_cb on the emulation core */
static uint32_t g_ncb;

typedef struct {
    OSThread *t;
    uint64_t ct0[3], ct1[3], st0, st1, cons0, cons1, wake0, wake1;
    uint32_t state0, state1;
    int ends;
} gcen;
#define GCEN_N 128
static gcen g_cen[GCEN_N];
static int g_ncen, g_cen_trunc;
static OSTime g_cen_t0, g_cen_t1;
static uint32_t g_cen_tb0, g_cen_tb1;

static uint32_t g_rd(uint32_t a, uint32_t lo, uint32_t hi, int *ok)
{
    if (a < lo || a + 8 > hi || (a & 3)) {
        *ok = 0;
        return 0;
    }
    return *(volatile uint32_t *)(uintptr_t)a;
}

/* return addresses up the back chain from sp, inside [lo, hi) */
static void g_walk(uint32_t sp, uint32_t lo, uint32_t hi, uint32_t *out, int n)
{
    int k, ok = 1;
    for (k = 0; k < n; k++)
        out[k] = 0;
    for (k = 0; k < n; k++) {
        const uint32_t next = g_rd(sp, lo, hi, &ok);
        if (!ok || next <= sp)
            return;
        out[k] = g_rd(next + 4, lo, hi, &ok);
        if (!ok) {
            out[k] = 0;
            return;
        }
        sp = next;
    }
}

static void g_stack_of(const OSThread *t, uint32_t *lo, uint32_t *hi)
{
    uint32_t a = (uint32_t)(uintptr_t)t->stackStart, b = (uint32_t)(uintptr_t)t->stackEnd;
    *lo = a < b ? a : b;
    *hi = a < b ? b : a;
}

static uint32_t g_unswap(uint32_t v)	/* Cemu keeps the alarm context's words byte-swapped (bench samp_cb) */
{
    return (v & 3) ? __builtin_bswap32(v) : v;
}

static uint32_t g_unswap_sp(uint32_t v)	/* a stack pointer: user memory lies in 0x10000000-0x50000000 */
{
    return v < 0x01000000 || v >= 0x60000000 ? __builtin_bswap32(v) : v;
}

/* a back-chain walk from sp on a stack of unknown bounds: every word read must be in a mapped page, at most 64 KB up */
static void g_walk_mapped(uint32_t sp, uint32_t *out, int n)
{
    const uint32_t hi = sp + 0x10000;
    uint32_t page = 0;
    int k;
    for (k = 0; k < n; k++)
        out[k] = 0;
    if (sp < 0x01000000 || sp >= 0xF0000000 || (sp & 3))
        return;
    for (k = 0; k < n; k++) {
        uint32_t next, a;
        if ((sp & ~0xFFFu) != page) {
            if (!OSEffectiveToPhysical(sp & ~0xFFFu))
                return;
            page = sp & ~0xFFFu;
        }
        next = *(volatile uint32_t *)(uintptr_t)sp;
        if (next <= sp || next + 8 > hi || (next & 3))
            return;
        a = (next + 4) & ~0xFFFu;
        if (a != page && !OSEffectiveToPhysical(a))
            return;
        out[k] = *(volatile uint32_t *)(uintptr_t)(next + 4);
        sp = next;
    }
}

static void gap_sample(OSContext *ctx)
{
    OSThread *cur = OSGetCurrentThread(), *emu = samp_emu_thread;
    const uint32_t tick = (uint32_t)OSGetTick();
    uint32_t sp = g_unswap_sp(ctx->gpr[1]), who, cls, i;
    if (g_ncb++) {
        uint32_t us = (uint32_t)OSTicksToMicroseconds(tick - g_last_tick), b = us / 25;
        g_hist[b < GHIST_N ? b : GHIST_N]++;
    }
    g_last_tick = tick;
    {
        int w = 0;
        krl_guest_pc(&w);
        who = (uint32_t)w & 3;
        if (who > 2)
            who = 0;
    }
    cls = (cur == emu) | (ctx == (OSContext *)emu) << 1 | (sp >= samp_stk_lo && sp < samp_stk_hi) << 2;
    g_cls[cls][who]++;
    const uint32_t ckey = cur ? (uint32_t)(uintptr_t)cur : 1;	/* 1: no current thread */
    for (i = 0; i < GTHR_N; i++) {
        if (g_thr[i] == ckey) {
            g_thr_cnt[i][who]++;
            break;
        }
        if (!g_thr[i]) {
            g_thr[i] = ckey;
            g_thr_cnt[i][who]++;
            break;
        }
    }
    if (i == GTHR_N)
        g_thr_lost++;
    if (cls == 7 || cls == 5)	/* the emulation thread on its own stack: not a gap sample */
        return;
    if (g_nrec >= GREC_N) {
        g_nskip++;
        return;
    }
    {
        grec *r = &g_rec[g_nrec++];
        uint32_t lo, hi;
        r->t = tick;
        r->cur = (uint32_t)(uintptr_t)cur;
        r->ctx = (uint32_t)(uintptr_t)ctx;
        r->pc = g_unswap(ctx->srr0);
        r->lr = g_unswap(ctx->lr);
        r->srr1 = ctx->srr1;
        r->sp = sp;
        r->fl = who | cls << 2 | (krprof_in_gen ? 1u << 5 : 0) | (uint32_t)(krl_phase & 63) << 8 |
                (uint32_t)(krl_phase_outer & 63) << 16 | (uint32_t)(emu->state & 0xFF) << 24;
        r->epc = g_unswap(emu->context.srr0);
        r->elr = g_unswap(emu->context.lr);
        r->esp = g_unswap_sp(emu->context.gpr[1]);
        g_walk(r->esp, samp_stk_lo, samp_stk_hi, r->ech, GECH);
        if (cur && cur != emu && ((const OSContext *)cur)->tag == OS_CONTEXT_TAG) {
            g_stack_of(cur, &lo, &hi);
            g_walk(sp, lo, hi, r->och, GOCH);
        } else	/* the emulation thread with r1 off its stack (an interrupt / kernel context?), or no thread */
            g_walk_mapped(sp, r->och, GOCH);
    }
}

/* run time of t on core c so far (a running thread's current stint added) */
static void g_census_read(OSThread *t, uint64_t *ct, uint64_t *st, uint64_t *cons, uint64_t *wake, uint32_t *state)
{
    int c;
    for (c = 0; c < 3; c++)
        ct[c] = t->context.coretime[c];
    *st = t->context.starttime;
    *cons = t->coreTimeConsumedNs;
    *wake = t->wakeCount;
    *state = (uint32_t)t->state | (uint32_t)t->priority << 8 | (uint32_t)(t->attr & 7) << 16 | (uint32_t)t->basePriority << 24;
}

/* the process's threads: from the current one back to the head of the active list, then forward */
static int g_census_list(OSThread **out, int max)
{
    OSThread *t = OSGetCurrentThread(), *p;
    int n = 0, k;
    for (k = 0; k < 512 && (p = t->activeLink.prev) && p->tag == OS_THREAD_TAG && p != OSGetCurrentThread(); k++)
        t = p;
    p = t;	/* a circular list ends where it started */
    for (k = 0; t && t->tag == OS_THREAD_TAG && n < max && k < 512 && (k == 0 || t != p); k++, t = t->activeLink.next)
        out[n++] = t;
    return n;
}

static void g_census_start(void)
{
    static OSThread *list[GCEN_N];
    int n, i;
    const uint32_t lvl = OSDisableInterrupts();
    n = g_census_list(list, GCEN_N);
    g_cen_t0 = OSGetSystemTime();
    g_cen_tb0 = (uint32_t)OSGetTick();
    for (i = 0; i < n; i++) {
        gcen *e = &g_cen[i];
        memset(e, 0, sizeof(*e));
        e->t = list[i];
        g_census_read(list[i], e->ct0, &e->st0, &e->cons0, &e->wake0, &e->state0);
    }
    OSRestoreInterrupts(lvl);
    g_ncen = n;
    g_cen_trunc = n == GCEN_N;
}

static void g_census_end(void)
{
    static OSThread *list[GCEN_N];
    int n, i, j;
    const uint32_t lvl = OSDisableInterrupts();
    n = g_census_list(list, GCEN_N);
    g_cen_t1 = OSGetSystemTime();
    g_cen_tb1 = (uint32_t)OSGetTick();
    for (i = 0; i < n; i++) {
        gcen *e = NULL;
        for (j = 0; j < g_ncen; j++)
            if (g_cen[j].t == list[i]) {
                e = &g_cen[j];
                break;
            }
        if (!e && g_ncen < GCEN_N) {	/* new since the start */
            e = &g_cen[g_ncen++];
            memset(e, 0, sizeof(*e));
            e->t = list[i];
            e->ends = 2;
        }
        if (!e)
            continue;
        e->ends |= 1;
        g_census_read(list[i], e->ct1, &e->st1, &e->cons1, &e->wake1, &e->state1);
    }
    OSRestoreInterrupts(lvl);
}

void bench_prof_gap_reset(void)
{
    memset(g_cls, 0, sizeof(g_cls));
    memset(g_thr, 0, sizeof(g_thr));
    memset(g_thr_cnt, 0, sizeof(g_thr_cnt));
    memset(g_hist, 0, sizeof(g_hist));
    g_thr_lost = g_nrec = g_nskip = g_ncb = g_cost_max = 0;
    g_cost = 0;
    g_ncen = 0;
}

static void samp_cb_body(OSAlarm *alarm, OSContext *ctx);

static void samp_cb(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t t0;
    if (!samp_active || !ctx)
        return;
    if (OSGetCoreId() % 3 != samp_emu_core) {
        samp_cb_body(alarm, ctx);
        return;
    }
    t0 = (uint32_t)OSGetTick();
    if (bench_prof_gap)
        gap_sample(ctx);
    samp_cb_body(alarm, ctx);
    t0 = (uint32_t)OSGetTick() - t0;
    g_cost += t0;
    if (t0 > g_cost_max)
        g_cost_max = t0;
}

static void samp_cb_body(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t pc, lr;
    int emu;
    (void)alarm;
    emu = OSGetCoreId() % 3 == samp_emu_core;
    if (emu && krprof_on) {	/* profiler (krprof.h): only the guest profile, the tables below stay empty */
        pc = ctx->srr0;
        lr = ctx->lr;
        if (pc & 3)
            pc = __builtin_bswap32(pc);
        if (lr & 3)
            lr = __builtin_bswap32(lr);
        krprof_sample(pc, lr, ctx->gpr[1], samp_stk_lo, samp_stk_hi, ctx == (OSContext *)samp_emu_thread);
        samp_n_t[samp_emu_core]++;
        return;
    }
    if (emu) {
        int who;
        uint32_t g = krl_guest_pc(&who);
        samp_gwho[who]++;
        if (who)
            samp_add(samp_gpc, samp_gpc_cnt, (g & ~1u) | (who == 2), &samp_glost);
    }
    pc = ctx->srr0;
    lr = ctx->lr;
    if (pc & 3)                      /* Cemu keeps srr0 byte-swapped; a real PC is word aligned */
        pc = __builtin_bswap32(pc);
    if (lr & 3)
        lr = __builtin_bswap32(lr);
    if (emu) {
        const OSThread *cur = OSGetCurrentThread();	/* the interrupted thread (the alarm's ctx is not its context) */
        const uint32_t th = cur == samp_emu_thread ? 1 : cur ? (uint32_t)(uintptr_t)cur : 3;
        samp_add(samp_thr, samp_thr_cnt, th, &samp_xlost);
        if (pc >= 0x01000000 && pc < 0x01800000) {
            samp_add(samp_systhr, samp_systhr_cnt, th, &samp_xlost);
            samp_add(samp_sys, samp_sys_cnt, samp_sys_caller(ctx, lr), &samp_xlost);
        }
    }
    {
        int c = OSGetCoreId() % 3;
        samp_add(samp_pc_t[c], samp_cnt_t[c], pc & ~15u, &samp_lost_t[c]);   /* 16-byte buckets: fewer lines, same functions */
        samp_add(samp_lr_t[c], samp_lr_cnt_t[c], lr & ~15u, &samp_lost_t[c]);
        samp_n_t[c]++;
    }
}

static int samp_armer_main(int core, const char **argv)
{
    (void)argv;
    OSCreateAlarm(&samp_core_alarm[core]);
    OSSetPeriodicAlarm(&samp_core_alarm[core], OSGetTime() + OSMillisecondsToTicks(1),
                       OSMicrosecondsToTicks(1000000 / (samp_hz > 0 ? samp_hz : 1000)), samp_cb);
    OSWaitEvent(&samp_core_stop);
    OSCancelAlarm(&samp_core_alarm[core]);
    return 0;
}

static void samp_cores_start(void)
{
    static uint8_t stacks[3][8 * 1024] __attribute__((aligned(16)));
    static const OSThreadAttributes aff[3] = { OS_THREAD_ATTRIB_AFFINITY_CPU0, OS_THREAD_ATTRIB_AFFINITY_CPU1,
                                               OS_THREAD_ATTRIB_AFFINITY_CPU2 };
    int c;
    samp_emu_core = OSGetCoreId() % 3;
    OSInitEvent(&samp_core_stop, FALSE, OS_EVENT_MODE_MANUAL);
    for (c = 0; c < 3; c++) {
        if (c == samp_emu_core)
            continue;
        if (OSCreateThread(&samp_armer[c], samp_armer_main, c, NULL, stacks[c] + sizeof(stacks[c]), sizeof(stacks[c]), 1,
                           aff[c])) {
            OSSetThreadName(&samp_armer[c], "kronos sampler arm");
            OSResumeThread(&samp_armer[c]);
        }
    }
    samp_armers_up = 1;
}

static void samp_dump_table(const char *label, const char *kind, uint32_t *keys, uint32_t *counts)
{
    char line[900];
    int n = 0, len = 0, i, lines = 0;
    for (i = 0; i < SAMP_SLOTS; i++) {
        if (!keys[i])
            continue;
        len += snprintf(line + len, sizeof(line) - len, " %x:%u", (unsigned)keys[i], (unsigned)counts[i]);
        if (++n == 24) {
            blog("samp %s %s #%d%s", label, kind, lines, line);
            n = len = 0;
            if (++lines % 8 == 0)
                OSSleepTicks(OSMillisecondsToTicks(4));
        }
    }
    if (n)
        blog("samp %s %s #%d%s", label, kind, lines, line);
    blog("samp %s %s_lines=%d", label, kind, lines + (n ? 1 : 0));
}

/* where system functions are, to name system PCs offline as the nearest
 * anchor below; once per launch */
static void samp_anchors(void)
{
    static const char *const names[] = { "DCFlushRange", "DCInvalidateRange", "DCStoreRange", "ICInvalidateRange",
        "OSBlockMove", "OSBlockSet", "memcpy", "memset", "OSGetSystemTime", "OSGetTime", "OSGetTick",
        "OSFastMutex_Lock", "OSFastMutex_Unlock", "OSLockMutex", "OSUnlockMutex", "OSWaitCond", "OSSignalCond",
        "OSSignalEvent", "OSWaitEvent", "OSResetEvent", "OSSwitchSecCodeGenMode", "OSCodegenCopy", "OSSleepTicks",
        "OSYieldThread", "__OSLockScheduler", "__OSUnlockScheduler", "OSDisableInterrupts", "OSRestoreInterrupts",
        "OSUninterruptibleSpinLock_Acquire", "OSUninterruptibleSpinLock_Release", "OSGetCurrentThread",
        "MEMAllocFromExpHeapEx", "MEMFreeToExpHeap", "OSSetAlarm", "OSSetPeriodicAlarm", "OSCancelAlarm",
        "OSSendMessage", "OSReceiveMessage", "OSResumeThread", "OSSuspendThread", "OSSleepThread", "OSWakeupThread",
        "OSTestThreadCancel", "OSGetSymbolName", NULL };
    static int done;
    OSDynLoad_Module h;
    char line[300];
    int n, k;
    if (done)
        return;
    done = 1;
    if (OSDynLoad_Acquire("coreinit.rpl", &h) != OS_DYNLOAD_OK)
        return;
    n = snprintf(line, sizeof(line), "anchors coreinit");
    for (k = 0; names[k]; k++) {
        void *a = NULL;
        if (OSDynLoad_FindExport(h, OS_DYNLOAD_EXPORT_FUNC, names[k], &a) == OS_DYNLOAD_OK && a)
            n += snprintf(line + n, sizeof(line) - n, " %s=%08x", names[k], (unsigned)(uintptr_t)a);
        if (n > 200) {
            blog("%s", line);
            n = snprintf(line, sizeof(line), "anchors coreinit");
        }
    }
    blog("%s", line);
}

/* the threads in a thr / systhr table, by name */
static void samp_thread_names(const char *label)
{
    int i;
    for (i = 0; i < SAMP_SLOTS; i++) {
        uint32_t k = samp_thr[i];
        const OSContext *c = (const OSContext *)(uintptr_t)k;
        const char *name = "?";
        if (!k || k == 1 || k == 3)
            continue;
        if (!(k & 3) && c->tag == OS_CONTEXT_TAG) {
            const OSThread *t = (const OSThread *)c;   /* an OSThread starts with its OSContext */
            name = t->name ? t->name : "(unnamed)";
        } else
            name = "(not a thread context)";
        blog("samp %s thrname %x %s", label, (unsigned)k, name);
    }
}

/* ---- stall watchdog: priority 10 on core 0, reports when the frame counter stands still ---- */

static OSThread wd_thread;
static uint8_t wd_stack[16 * 1024] __attribute__((aligned(16)));
static volatile int wd_stop, wd_on;
extern int bench_frame(void);

static int wd_main(int argc, const char **argv)
{
    int last = -1, still = 0;
    (void)argc;
    (void)argv;
    while (!wd_stop) {
        int f = bench_frame();
        OSSleepTicks(OSMillisecondsToTicks(1000));
        if (f == last && f >= 0 && !wd_stop) {
            if (++still % 5 == 0)
                blog("STALL frame=%d for %d s", f, still);
        } else
            still = 0;
        last = f;
    }
    wd_on = 0;	/* left the loop: bench_prof_exit waits for this */
    return 0;
}

/* the app is leaving: the watchdog must have left its loop before SYSLaunchMenu / SYSRelaunchTitle (early builds hung
 * on the white screen to the Wii U Menu with it still running on core 0 at priority 10, the Yabause player has none;
 * see the exit order in bench_wiiu.c). Never joined: waits up to 2 s. */
void bench_prof_exit(void)
{
    int i;
    spin_stop = 1;
    wd_stop = 1;
    for (i = 0; i < 200 && wd_on; i++)
        OSSleepTicks(OSMillisecondsToTicks(10));
    blog("EXIT watchdog %s", wd_on ? "STILL RUNNING after 2 s" : "stopped");
}

/* ---- start / stop ---- */

void bench_prof_start(int hz, int spinners, int watchdog)
{
    if (bench_prof_gap) {	/* gap=1: the thread census (any run) and the sampler's gap tables */
        samp_emu_thread = OSGetCurrentThread();
        bench_prof_gap_reset();
        g_census_start();
    }
    if (spinners && !spin_on) {
        spinners_start();
        mark_time = OSGetSystemTime();
    }
    if (watchdog && !wd_on) {
        OSCreateThread(&wd_thread, wd_main, 0, NULL, wd_stack + sizeof(wd_stack), sizeof(wd_stack), 10,
                       OS_THREAD_ATTRIB_AFFINITY_CPU0);
        OSSetThreadName(&wd_thread, "kronos watchdog");
        OSResumeThread(&wd_thread);
        wd_on = 1;
    }
    if (hz > 0 && !samp_active) {
        OSTime iv = OSNanosecondsToTicks(1000000000ull / (unsigned)hz);
        memset(samp_pc_t, 0, sizeof(samp_pc_t));
        memset(samp_cnt_t, 0, sizeof(samp_cnt_t));
        memset(samp_lr_t, 0, sizeof(samp_lr_t));
        memset(samp_lr_cnt_t, 0, sizeof(samp_lr_cnt_t));
        memset(samp_gpc, 0, sizeof(samp_gpc));
        memset(samp_gpc_cnt, 0, sizeof(samp_gpc_cnt));
        memset((void *)samp_gwho, 0, sizeof(samp_gwho));
        samp_glost = 0;
        memset(samp_thr, 0, sizeof(samp_thr));
        memset(samp_thr_cnt, 0, sizeof(samp_thr_cnt));
        memset(samp_systhr, 0, sizeof(samp_systhr));
        memset(samp_systhr_cnt, 0, sizeof(samp_systhr_cnt));
        memset(samp_sys, 0, sizeof(samp_sys));
        memset(samp_sys_cnt, 0, sizeof(samp_sys_cnt));
        samp_xlost = 0;
        samp_emu_thread = OSGetCurrentThread();
        {
            uint32_t a = (uint32_t)(uintptr_t)samp_emu_thread->stackStart, b = (uint32_t)(uintptr_t)samp_emu_thread->stackEnd;
            samp_stk_lo = a < b ? a : b;
            samp_stk_hi = a < b ? b : a;
        }
        {
            void *a = NULL;
            uint32_t s = 0;
            OSGetCodegenVirtAddrRange(&a, &s);
            samp_cg_lo = (uint32_t)(uintptr_t)a;
            samp_cg_hi = samp_cg_lo + s;
        }
        samp_anchors();
        memset((void *)samp_n_t, 0, sizeof(samp_n_t));
        memset((void *)samp_lost_t, 0, sizeof(samp_lost_t));
        samp_hz = hz;
        samp_emu_core = OSGetCoreId() % 3;
        OSCreateAlarm(&samp_alarm);
        samp_active = 1;
        OSSetPeriodicAlarm(&samp_alarm, OSGetTime() + iv, iv, samp_cb);
        if (bench_prof_sampler_cores)
            samp_cores_start();
    }
}

/* end of a run: stop the sampler and the spinners (never joined), dump the samples if any were taken; the
 * watchdog keeps running until the app exits */
void bench_prof_stop(const char *label)
{
    if (bench_prof_gap && g_ncen)
        g_census_end();
    if (samp_active) {
        samp_active = 0;
        OSCancelAlarm(&samp_alarm);
        {
            int c;
            if (samp_armers_up) {
                OSSignalEvent(&samp_core_stop);   /* the armer threads cancel their alarms and end */
                OSSleepTicks(OSMillisecondsToTicks(20));
                samp_armers_up = 0;
            }
            for (c = 0; c < 3; c++) {
                char l2[80];
                if (!samp_n_t[c])
                    continue;
                if (c == samp_emu_core)
                    snprintf(l2, sizeof(l2), "%s", label);
                else
                    snprintf(l2, sizeof(l2), "%s.c%d", label, c);   /* render cores: <label>.c0 / <label>.c2 */
                blog("samp %s summary n=%u lost=%u hz=%d", l2, (unsigned)samp_n_t[c], (unsigned)samp_lost_t[c], samp_hz);
                if (c == samp_emu_core && krprof_on) {	/* profiler: the samples are in prof_<label>.txt */
                    blog("samp %s stack %08x-%08x end", l2, (unsigned)samp_stk_lo, (unsigned)samp_stk_hi);
                    continue;
                }
                samp_dump_table(l2, "pc", samp_pc_t[c], samp_cnt_t[c]);
                samp_dump_table(l2, "lr", samp_lr_t[c], samp_lr_cnt_t[c]);
                if (c == samp_emu_core) {
                    blog("samp %s guest none=%u master=%u slave=%u lost=%u", l2, (unsigned)samp_gwho[0],
                         (unsigned)samp_gwho[1], (unsigned)samp_gwho[2], (unsigned)samp_glost);
                    samp_dump_table(l2, "gpc", samp_gpc, samp_gpc_cnt);
                    blog("samp %s xlost=%u", l2, (unsigned)samp_xlost);
                    samp_dump_table(l2, "thr", samp_thr, samp_thr_cnt);
                    samp_dump_table(l2, "systhr", samp_systhr, samp_systhr_cnt);
                    samp_dump_table(l2, "sys", samp_sys, samp_sys_cnt);
                    samp_thread_names(l2);
                }
                blog("samp %s end", l2);
            }
        }
    }
    spin_stop = 1;
    spin_on = 0;
}

/* ---- the gap file ---- */

static void g_name(FILE *f, const OSThread *t)
{
    const char *n = t && t->tag == OS_THREAD_TAG ? t->name : NULL;
    char buf[64];
    int i;
    if (!t) {
        fprintf(f, "(none)");
        return;
    }
    if (!n) {
        fprintf(f, t->tag == OS_THREAD_TAG ? "(unnamed)" : "(not a thread)");
        return;
    }
    for (i = 0; i < (int)sizeof(buf) - 1 && n[i]; i++)
        buf[i] = n[i] >= ' ' && n[i] < 127 ? n[i] : '?';
    buf[i] = 0;
    fprintf(f, "%s", buf);
}

/* coreinit and a few other system exports: offline, a system PC is named by the nearest one below it. The modules
   stay acquired: in Cemu, OSDynLoad_Release of an HLE library the app also uses runs its unload entry and resets it
   (gx2.rpl: GX2's retire timestamp back to 0, so the renderer's older fences never retire and its render thread
   waited forever). The console only drops a reference. */
static void g_anchors(FILE *f)
{
    static const char *const core[] = { "DCFlushRange", "DCInvalidateRange", "DCStoreRange", "ICInvalidateRange",
        "OSBlockMove", "OSBlockSet", "memcpy", "memset", "OSGetSystemTime", "OSGetTime", "OSGetTick", "OSGetSystemTick",
        "OSFastMutex_Lock", "OSFastMutex_Unlock", "OSFastCond_Wait", "OSFastCond_Signal", "OSLockMutex", "OSUnlockMutex",
        "OSTryLockMutex", "OSWaitCond", "OSSignalCond", "OSSignalEvent", "OSWaitEvent", "OSWaitEventWithTimeout",
        "OSResetEvent", "OSWaitSemaphore", "OSSignalSemaphore", "OSSwitchSecCodeGenMode", "OSCodegenCopy",
        "OSGetCodegenVirtAddrRange", "OSSleepTicks", "OSYieldThread", "__OSLockScheduler", "__OSUnlockScheduler",
        "OSDisableInterrupts", "OSRestoreInterrupts", "OSUninterruptibleSpinLock_Acquire",
        "OSUninterruptibleSpinLock_Release", "OSGetCurrentThread", "OSGetCoreId", "MEMAllocFromExpHeapEx",
        "MEMFreeToExpHeap", "MEMAllocFromDefaultHeapEx", "OSSetAlarm", "OSSetPeriodicAlarm", "OSCancelAlarm",
        "OSWaitAlarm", "OSSendMessage", "OSReceiveMessage", "OSResumeThread", "OSSuspendThread", "OSSleepThread",
        "OSWakeupThread", "OSExitThread", "OSTestThreadCancel", "OSGetSymbolName", "OSReport", "OSConsoleWrite",
        "OSCompareAndSwapAtomic", "OSMemoryBarrier", "IOS_Open", "IOS_Ioctl", "IOS_Ioctlv", "IOS_IoctlAsync",
        "IOS_IoctlvAsync", "FSReadFile", "FSGetStat", "OSDynLoad_FindExport", "OSGetThreadSpecific",
        "__OSGetProcessSD", "OSIsInterruptEnabled", "OSSetInterruptHandler", "OSDriver_Register", NULL };
    static const char *const snd[] = { "AXInit", "AXInitWithParams", "AXQuit", "AXRegisterAppFrameCallback",
        "AXGetVoiceOffsets", "AXSetVoiceState", "AXVoiceBegin", "AXVoiceEnd", "AXSetVoiceSrcRatio",
        "AXSetVoiceCurrentOffset", "AXRmtGetSamples", NULL };
    static const char *const gx2[] = { "GX2Init", "GX2Flush", "GX2DrawDone", "GX2WaitForVsync", "GX2WaitForFlip",
        "GX2SwapScanBuffers", "GX2CopyColorBufferToScanBuffer", "GX2WaitTimeStamp", "GX2GetLastSubmittedTimeStamp",
        "GX2SetContextState", "GX2DrawEx", "GX2Invalidate", NULL };
    static const char *const net[] = { "socket", "sendto", "recvfrom", "send", "select", "socketclose", NULL };
    static const struct { const char *rpl; const char *const *names; } mods[] = {
        { "coreinit.rpl", core }, { "sndcore2.rpl", snd }, { "gx2.rpl", gx2 }, { "nsysnet.rpl", net } };
    static OSDynLoad_Module held[sizeof(mods) / sizeof(mods[0])];	/* acquired once, never released */
    unsigned m;
    for (m = 0; m < sizeof(mods) / sizeof(mods[0]); m++) {
        OSDynLoad_Module h;
        int k;
        if (!held[m] && OSDynLoad_Acquire(mods[m].rpl, &held[m]) != OS_DYNLOAD_OK)
            held[m] = NULL;
        if (!(h = held[m]))
            continue;
        for (k = 0; mods[m].names[k]; k++) {
            void *a = NULL;
            if (OSDynLoad_FindExport(h, OS_DYNLOAD_EXPORT_FUNC, mods[m].names[k], &a) == OS_DYNLOAD_OK && a)
                fprintf(f, "K24G anchor %s %08x %s\n", mods[m].rpl, (unsigned)(uintptr_t)a, mods[m].names[k]);
        }
    }
}

/* system addresses in the records, named by OSGetSymbolName (once each) */
#define GSYM_N 4096
static uint32_t g_sym[GSYM_N];
static int g_nsym;
static void g_sym_add(uint32_t a)
{
    uint32_t i, n;
    if (a < 0x01000000 || a >= 0x02000000)
        return;
    a &= ~3u;
    for (i = (a >> 2) * 2654435761u % GSYM_N, n = 0; n < GSYM_N; n++, i = (i + 1) % GSYM_N) {
        if (g_sym[i] == a)
            return;
        if (!g_sym[i]) {
            if (g_nsym >= GSYM_N * 3 / 4)
                return;
            g_sym[i] = a;
            g_nsym++;
            return;
        }
    }
}

void bench_prof_gap_dump(FILE *f, const char *label, int frames, int hz)
{
    uint32_t i;
    int c, k;
    if (!f)
        return;
    fprintf(f, "K24G hdr label=%s frames=%d hz=%d nrec=%u nskip=%u ncb=%u cost_ticks=%llu cost_max=%u ticks_per_ms=%u "
               "emu=%08x stk=%08x-%08x cen_wall_ticks=%llu cen_tb=%u cen_n=%d cen_trunc=%d prio=%d affinity=%x\n",
            label, frames, hz, (unsigned)g_nrec, (unsigned)g_nskip, (unsigned)g_ncb, (unsigned long long)g_cost,
            (unsigned)g_cost_max, (unsigned)OSMillisecondsToTicks(1), (unsigned)(uintptr_t)samp_emu_thread,
            (unsigned)samp_stk_lo, (unsigned)samp_stk_hi, (unsigned long long)(g_cen_t1 - g_cen_t0),
            (unsigned)(g_cen_tb1 - g_cen_tb0), g_ncen, g_cen_trunc,
            samp_emu_thread ? OSGetThreadPriority(samp_emu_thread) : -1,
            samp_emu_thread ? (unsigned)OSGetThreadAffinity(samp_emu_thread) : 0u);
    for (c = 0; c < 8; c++)
        if (g_cls[c][0] | g_cls[c][1] | g_cls[c][2])
            fprintf(f, "K24G cls %d %u %u %u\n", c, (unsigned)g_cls[c][0], (unsigned)g_cls[c][1], (unsigned)g_cls[c][2]);
    for (i = 0; i < GTHR_N && g_thr[i]; i++) {
        fprintf(f, "K24G thr %08x %u %u %u ", (unsigned)g_thr[i], (unsigned)g_thr_cnt[i][0], (unsigned)g_thr_cnt[i][1],
                (unsigned)g_thr_cnt[i][2]);
        g_name(f, g_thr[i] == 1 ? NULL : (const OSThread *)(uintptr_t)g_thr[i]);
        fprintf(f, "\n");
    }
    fprintf(f, "K24G thrlost %u\n", (unsigned)g_thr_lost);
    for (i = 0; i <= GHIST_N; i++)
        if (g_hist[i])
            fprintf(f, "K24G hist %u %u\n", (unsigned)i, (unsigned)g_hist[i]);
    /* census: state word = state | prio << 8 | affinity << 16 | base prio << 24 */
    for (k = 0; k < g_ncen; k++) {
        const gcen *e = &g_cen[k];
        fprintf(f, "K24G cen %08x %d %08x %08x %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu ",
                (unsigned)(uintptr_t)e->t, e->ends, (unsigned)e->state0, (unsigned)e->state1,
                (unsigned long long)e->ct0[0], (unsigned long long)e->ct0[1], (unsigned long long)e->ct0[2],
                (unsigned long long)e->ct1[0], (unsigned long long)e->ct1[1], (unsigned long long)e->ct1[2],
                (unsigned long long)e->st0, (unsigned long long)e->st1, (unsigned long long)e->cons0,
                (unsigned long long)e->cons1, (unsigned long long)e->wake0, (unsigned long long)e->wake1);
        g_name(f, e->t);
        fprintf(f, "\n");
    }
    fprintf(f, "K24G now_tb %llu\n", (unsigned long long)OSGetSystemTime());
    memset(g_sym, 0, sizeof(g_sym));
    g_nsym = 0;
    for (i = 0; i < g_nrec; i++) {
        const grec *r = &g_rec[i];
        fprintf(f, "K24G r %x %x %x %x %x %x %x %x %x %x %x", (unsigned)r->t, (unsigned)r->cur, (unsigned)r->ctx,
                (unsigned)r->pc, (unsigned)r->lr, (unsigned)r->srr1, (unsigned)r->sp, (unsigned)r->fl, (unsigned)r->epc,
                (unsigned)r->elr, (unsigned)r->esp);
        for (k = 0; k < GECH; k++)
            fprintf(f, " %x", (unsigned)r->ech[k]);
        for (k = 0; k < GOCH; k++)
            fprintf(f, " %x", (unsigned)r->och[k]);
        fprintf(f, "\n");
        g_sym_add(r->pc);
        g_sym_add(r->lr);
        g_sym_add(r->epc);
        g_sym_add(r->elr);
        for (k = 0; k < GECH; k++)
            g_sym_add(r->ech[k]);
        for (k = 0; k < GOCH; k++)
            g_sym_add(r->och[k]);
        if (i % 512 == 511)
            OSSleepTicks(OSMillisecondsToTicks(1));
    }
    g_anchors(f);
    for (i = 0; i < GSYM_N; i++)
        if (g_sym[i]) {
            char buf[96];
            uint32_t r;
            memset(buf, 0, sizeof(buf));
            r = OSGetSymbolName(g_sym[i], buf, sizeof(buf) - 1);
            for (k = 0; buf[k]; k++)
                if (buf[k] <= ' ' || buf[k] >= 127)
                    buf[k] = '_';
            fprintf(f, "K24G sym %08x %08x %s\n", (unsigned)g_sym[i], (unsigned)r, buf[0] ? buf : "-");
        }
    fprintf(f, "K24G end\n");
}
