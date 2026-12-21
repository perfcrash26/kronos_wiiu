/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Control flow at block ends, for the recompiler measurement (bench flow=1).
 * Measures only: it reads the CPU state after each block, never changes it (hashes stay those of a run without it).
 *
 * CONTRACT
 *   Where    the block cache's own loop (cores 10/11: every block runs in C, exact), krblk.c, after a block ran:
 *            krflow_note(sh, b, ran, c0) with the instructions that ran and the cycle count at its entry; a table
 *            call (hook) at pc: krflow_note_table(sh, pc). Core 12 never calls it (its blocks run as generated code).
 *   Counts   per CPU, in the window (krflow_begin .. krflow_report):
 *            ends     how each block run ended: by the kind of its last instruction (static: bt bf bts bfs bra bsr;
 *                     length: a block cut at its size or before a hook; jmp jsr braf bsrf rts rte; handler: trapa,
 *                     sleep, ldc-sr ...), or mid-block (ran < n: the loop test failed, or a handler moved PC)
 *            targets  of jumps through a register, the next unit that ran on that CPU:
 *                     jc   a direct-mapped jump cache of 1024 / 4096 entries per CPU, keyed by target PC (hit: the
 *                          target was the entry's last occupant: no dispatcher lookup needed)
 *                     ic   a per-site inline cache (one target per jump instruction, last seen)
 *                     ras  an 8-deep return stack per CPU: bsr / jsr / bsrf push PC + 4, rts pops and predicts
 *            budget   per block entry: slack = target_cycles - cycles at entry, used = cycles it took. A single
 *                     check at entry is exact unless the run stopped mid-block on the loop test (overrun cases);
 *                     entries whose used >= slack would take a per-instruction fallback
 *   Output   FLOW lines through line(); then everything is reset.
 *   Off      krflow_on 0 (KR_MEASURE=0: the constant 0). Emulation thread only. */
#ifndef KRFLOW_H
#define KRFLOW_H
#include <stdint.h>

#if KR_MEASURE
extern int krflow_on;
#else
#define krflow_on 0
#endif

struct SH2_struct_s;
void krflow_note(struct SH2_struct_s *sh, const void *b, int ran, uint32_t c0);
void krflow_note_table(struct SH2_struct_s *sh, uint32_t pc);
void krflow_begin(void);
void krflow_report(const char *label, unsigned frames, void (*line)(const char *));
#endif
