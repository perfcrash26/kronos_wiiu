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

static void samp_cb(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t pc, lr;
    int emu;
    (void)alarm;
    if (!samp_active || !ctx)
        return;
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
