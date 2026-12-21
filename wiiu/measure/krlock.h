/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H6: lockstep of the recompiler against the interpreter's handlers (bench lockstep=w:<file> / r:<file>, run by
 * wiiu/tools/krppc-lockstep.sh; unit case H6a). Two runs of the same start: the writer (core 12, generated code) emits
 * a record of the CPU state each time generated code is back in the dispatcher; the reader (core 10, the handlers one
 * by one) waits for the record of its own place (slice, CPU, cycle count, PC) and compares. It stops at the first
 * state that differs, or that the handlers never pass through, and prints the block that made it.
 *
 * CONTRACT
 *   Where    krblk_exec (sh2_ppc/krblk.c): krlock_point(sh, KRLOCK_DISPATCH) before each block or table call,
 *            KRLOCK_INSN between two handlers of a block (core 10 only), KRLOCK_END at the slice's end. Nonzero
 *            return (writer without links=1): the dispatcher makes no link, so every block has its record.
 *   Compared R0-R15, SR, GBR, VBR, MACH, MACL, PR, PC, cycles, target, bus flag, sleeping, the pending interrupt,
 *            the interrupt-return address, the call depth, a hash of the on-chip registers and the FRT / WDT counters (the FRT as of the cycle count: FRTExec is lazy);
 *            every KRLOCK_MEM_EVERY slices a hash of both Work RAMs. Not: doNotInterrupt (cleared earlier or later
 *            around a stopped block; what it changes shows in the next state).
 *   Records  krlock_rec, host byte order; a FIFO, a file or (krlock_mem) a buffer.
 *   Off      krlock_on 0 (KR_MEASURE=0: the constant 0). Emulation thread only. */
#ifndef KRLOCK_H
#define KRLOCK_H
#include <stdint.h>

#if KR_MEASURE
extern int krlock_on;	/* 0 off, 1 write, 2 read */
#else
#define krlock_on 0
#endif

enum { KRLOCK_DISPATCH, KRLOCK_INSN, KRLOCK_END };
#define KRLOCK_MEM_EVERY 4096u

typedef struct {
	uint32_t slice, where, cpu;
	uint32_t r[16], sr, gbr, vbr, mach, macl, pr, pc, cycles, target;
	uint32_t flags;		/* bus flag, sleeping, intPriority, intVector: a byte each */
	uint32_t ira, depth, onchip, mem;
} krlock_rec;

struct SH2_struct_s;
int krlock_point(struct SH2_struct_s *sh, int where);
/* write != 0: the writer; links: let the dispatcher link blocks (fewer, longer steps). 0, or -1 (no such file) */
int krlock_open(const char *path, int write, int links);
/* the same over a buffer (unit tests): the writer fills it up to size bytes (krlock_used: how many), the reader
   takes used bytes. The reader does not exit at a difference: krlock_diff is set and it stops comparing */
void krlock_mem(void *buf, uint32_t size, int write, int links);
extern uint32_t krlock_used;
extern int krlock_diff;		/* the reader found a difference (text: krlock_text) */
extern char krlock_text[200];
/* the KRLOCK result line through line(); closes. 0 equal (reader: every record matched), else 1 */
int krlock_report(const char *label, void (*line)(const char *));
/* lines of the difference go here (default stdout) */
extern void (*krlock_out)(const char *);
#endif
