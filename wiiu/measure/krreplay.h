/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Warm-vs-cold replay of hot recompiled SH-2 blocks (bench jitreplay=<n>, with hot=1): host cycles per guest instruction
 * of the hottest blocks run alone, warm and with the caches emptied, beside the in-game cost. It answers whether the
 * tier-1 code is footprint-bound (Citra, olive) or instruction-bound. Method of Citra's tv1 jitbench.
 *
 * CONTRACT
 *   Inputs   krhot (krhot.h) counts: the n hottest PCs at the arm point. The recompiler's krppc_compile_copy / krppc_run
 *            (krppc.h): a private copy of each block, compiled with no links, so every way out returns to C.
 *   Steps    krreplay_arm(n), late in the run (the bench: frames - 60): picks the PCs and empties the code area, so the
 *            next entry of every block comes from the dispatcher (none is linked yet). krreplay_capture, from the
 *            dispatcher before a block's code runs while krreplay_cap is set: the first entry of each picked block
 *            keeps a copy of the block and a snapshot of what generated code reads and writes of the SH-2 context
 *            (registers, cycles, bus flag, branch depth, interrupt return address, doNotInterrupt) and the open rows
 *            of both Work RAMs. krreplay_run(...) after the measured run (its hashes and RESULT are out: the replays
 *            change guest memory): empties the code area, compiles every copy, and per copy
 *              trial      snapshot back, one run with the event counters on: a block whose run reaches the C memory
 *                         functions for anything but Work RAM, BIOS or on-chip register reads is skipped (devices,
 *                         on-chip writes: DMA, could act on it); the exit PC
 *                         and the SH-2 cycles it took are the reference
 *              warm       snapshot back, run, timed; R_WARM times, median (after one untimed run)
 *              icold      snapshot back, its code invalidated in L1-I (icbi, sync, isync), run, timed; R_COLD times
 *              l1cold     icold + a 64 KB read (L1-D emptied, context lines from L2)
 *              cold       icold + a 4 MB read (both L1 and the 2 MB L2 emptied: code, context, guest data); R_ALL times
 *            A run whose exit PC or SH-2 cycles differ from the trial (memory it changed led elsewhere) is not timed
 *            ("unstable" count). The null block (one nop, same stubs) is timed the same way per step and subtracted.
 *   Output   REPLAY <label> blk ... per block, REPLAY <label> null ..., REPLAY <label> sum ...: cycles per entry
 *            and per guest instruction, weighted by in-game entries (krhot), per step; the replayed blocks' share of
 *            the in-game instructions. The in-game cost is the report's: ledger sl_gen ms / guest instructions.
 *   Time     the console time base only (OSGetTick; cycles = ticks x 20, Espresso 1.243 GHz / 62.16 MHz), 20-cycle
 *            resolution; no performance counters (PMC reads crash on the console). On x86 the replays run in the
 *            simulator (krppc_sim.c): the same steps as a functional test, and its PowerPC instruction counts.
 *   Off      krreplay_cap 0 (KR_MEASURE=0: the constant 0): the dispatcher's one test of it is all that runs.
 *   Thread   the emulation thread only. */
#ifndef KRREPLAY_H
#define KRREPLAY_H
#include <stdint.h>

#if KR_MEASURE
extern int krreplay_cap;
#else
#define krreplay_cap 0
#endif

struct SH2_struct_s;
/* pick the n hottest PCs and arm the capture; returns how many were picked (0: no krhot counts) */
int krreplay_arm(int n);
/* the dispatcher, before the code of block b (a krblk *) runs */
void krreplay_capture(struct SH2_struct_s *sh, const void *b);
/* the replays (after the measured run); lines through line() */
void krreplay_run(const char *label, void (*line)(const char *));
#endif
