/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Deterministic event counters for vetting speed-ups, bench key probe=1.
 * Off by default: one branch per site (krp_on, set by the bench around retro_run only). They count, they never
 * change emulation state, so the hashes stay those of a run without them. Meant for the x86 reference (exact
 * counts: everything goes through C with kronos_sh2core=10; the recompiler's per-block / per-kind cost needs the
 * x86 simulator of kronos_sh2core=12); on the console they work too but cost time.
 *   - interrupts requested / taken per CPU and source, and the cycles from request to take (lateness)
 *   - FRT input-capture writes (one CPU signalling the other), mid-slice interrupt notifications
 *   - cross-CPU work RAM traffic: per 256-byte page the last writer and reader with a global cycle clock; a read by
 *     one CPU of a page the other CPU wrote (first read after that write) and a write into a page the other CPU
 *     read, bucketed by the cycles between the two
 *   - memory accesses that go through the C memory functions, per source (master, slave, DMA) and region
 *   - per block (kronos_sh2core=10: exact cycles, runs, instructions per block; =12: dispatcher entries), busy-wait
 *     loop episodes (self-loops: iterations, entry-to-exit cycles, the polled addresses and what ended the wait)
 *   - VDP1 commands per type and the VDP1 cycles they cost; VDP1 status / framebuffer reads in the visible lines */
#ifndef KRPROBE_H
#define KRPROBE_H
#include <stdint.h>

#if KR_MEASURE
extern int krp_on;
#else
#define krp_on 0	/* KR_MEASURE=0 (wiiu/kronos.mk): not built in, what it guards drops out */
#endif

struct SH2_struct_s;
/* the cycle loop: a slice of n cycles starts (before the master runs) */
void krp_slice(uint32_t n);
/* memory.c: an access through the C memory functions (ctx NULL: DMA / no CPU) */
void krp_mem(const void *ctx, uint32_t addr, int size, int write);
/* those accesses by the SH-2s so far: plain memory (Work RAM, BIOS), on-chip register reads, and everything else
   (devices, on-chip writes, cache, cartridge); for the replay trials of krreplay.h */
void krp_mem_kinds(uint64_t *plain, uint64_t *onchip_rd, uint64_t *device);
/* sh2core.c: SH2EvaluateInterrupt raised intPriority (src: KRP_IS_*); sh2int.c: the CPU takes it */
enum { KRP_IS_NMI, KRP_IS_IRL, KRP_IS_DIVU, KRP_IS_DMAC0, KRP_IS_DMAC1, KRP_IS_WDT, KRP_IS_FRT_ICI, KRP_IS_FRT_OCIA,
       KRP_IS_FRT_OVI, KRP_IS_N };
void krp_int_raise(const void *sh, int src);
void krp_int_take(const void *sh);
void krp_int_notify(const void *sh);	/* a mid-slice interrupt hook was written into the table (discards a block) */
/* sh2core.c: an input-capture write (writer: the CPU that wrote, target: the CPU whose FRT captures) */
void krp_ic(const void *writer, const void *target);
/* scu.c: SetInterrupt(id), mvec: the master's vector for it */
void krp_scu_int(int id, int mvec);
/* vdp1.c: a command of type t (0-15, 16 = skipped) done, costing cyc VDP1 cycles; a walk (Vdp1DrawCommands) */
void krp_vdp1_cmd(int t, int cyc);
void krp_vdp1_walk(void);
/* krblk.c: a block (pc, cpu, n instructions, its loop class) ran from cycle c0 to c1 (core 10: exact) */
void krp_block(const void *sh, uint32_t pc, int n, int loopcls, uint32_t c0, uint32_t c1);
/* krblk.c (core 10): that block is about to run (busy-wait episodes start and end at block starts) */
void krp_enter(const void *sh, uint32_t pc, int n, int loopcls, uint32_t c0);
/* krblk.c: core 12, generated code entered at the block (pc, cpu) from the dispatcher */
void krp_dispatch(const void *sh, uint32_t pc, int n);
/* krppc_host_sim.c (x86 simulator only): fold the per-word counts of the code area into per-block / per-kind sums */
void krp_jit_word(uint32_t owner, int kind, int first, int entry, uint64_t own, uint64_t stub, uint64_t calls);
void krp_jit_mem(int region, int write, uint64_t n);	/* inline Work RAM accesses of generated code (0 High, 1 Low) */
/* the report: lines of "PROBE <label> <part> ..." through out(), then everything is reset */
void krp_report(const char *label, unsigned frames, void (*out)(const char *line));
void krp_reset(void);

/* ---- the span scheduler (krsched.h) ---- */
/* a quantum that started with krp_slice(n) ran s cycles, cause KR_CUT_* (0 none); small: held at 32 (1 an SCU DMA,
   2 a hot window); nlog: master stores logged, npieces: slave pieces run for them */
void krp_qend(uint32_t s, int cause, int small, int nlog, int npieces);
/* a logged store undone (the word forgets the master's write) / redone at the master's time t (cycles from the
   quantum start) */
void krp_wl(uint32_t addr, int low, int redo, uint32_t t);
/* a master register write (cut: 1 when it cut the quantum) */
void krp_regw(uint32_t addr, int cut);
#endif
