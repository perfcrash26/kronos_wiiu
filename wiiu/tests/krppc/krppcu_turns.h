/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F4L measurement: the turns of short loops a closed form could skip (krppcu_turns.c). Fed with events by the game replay
 * (krppcu_game.c, the recompiler with no links and no jump cache: every block entry goes through the dispatcher) and by
 * case F4La (hand-made event lists with known answers). No emulator state is read here: the caller passes it.
 *
 * A loop: 1 to 4 blocks entered in a repeating order, 16 instructions or fewer in all. Its head is the lowest block address;
 * a turn starts at each entry of the head. A run: the turns of one loop in one slice with no other block between them.
 * A turn is steady when the registers at its start differ from the turn before only in the counting registers, each by the
 * same amount as the turn before, and it took the same cycles.
 * A loop is seen from its second entry on (the first is not counted).
 * Skippable: a closed form decides at the end of a run's first steady turn and leaves one turn (the slice's last, partial
 * one, or the one that reads the new value) to run as now, so a run of k completed steady turns skips k - 1 of them;
 * none when the run's end was not foreseeable (KRT_E_OTHER, KRT_E_INT_OTHER) or the loop is not pure or reads a device. */
#ifndef KRPPCU_TURNS_H
#define KRPPCU_TURNS_H
#include <stdint.h>
#include <stdio.h>

/* registers at a block entry: R0-R15, SR, GBR, MACH, MACL, PR */
#define KRT_NREG 21
typedef struct {
	uint32_t r[KRT_NREG];
	uint32_t cycles;
	uint32_t ftcsr;		/* the on-chip timer's flags (FRT) */
} krt_state;

/* how a run ended */
enum {
	KRT_E_SLICE,		/* the slice ended in it */
	KRT_E_FRT,		/* it left the loop or changed in the slice, the timer's flags having changed: foreseeable */
	KRT_E_INT_FRT,		/* an interrupt of the timer was taken in the slice: foreseeable */
	KRT_E_INT_OTHER,	/* another interrupt in the slice */
	KRT_E_OTHER,		/* it left the loop or a register changed otherwise in the slice, nothing foreseeable seen */
	KRT_E_CYCLES,		/* the second turn took other cycles than the first, the registers changing as before (the open row
				   or the bus left by the first turn): a precondition the closed form tests. Later: KRT_E_OTHER */
	KRT_E_N
};
/* why turns cannot be skipped at all */
enum { KRT_F_STORE = 1, KRT_F_DEVICE = 2, KRT_F_ONCHIP = 4 /* on-chip reads other than the timer's (kept: no effects) */ };

typedef struct {
	int cpu, nblk, insns;
	uint32_t head, pc[4], n[4];
	unsigned flags;
	unsigned long long turns, runs, steady, skip, skip_cycles, cycles;
	unsigned long long end_runs[KRT_E_N], end_turns[KRT_E_N];	/* runs and their steady turns by how they ended */
	unsigned long long unsafe;	/* runs with a completed turn that ended in the slice with nothing foreseeable: a closed form would be wrong */
	uint32_t cpt;			/* cycles per steady turn, the last seen */
	uint32_t delta_mask;		/* registers that changed each turn (bit i: R[i]; 16 SR, 17 GBR, 18 MACH, 19 MACL, 20 PR), the last steady run */
} krt_loop;

void krt_reset(void);
/* the code of a block: n words at pc (the caller reads them) */
typedef uint16_t (*krt_code_fn)(uint32_t pc);
void krt_set_code(krt_code_fn f);
void krt_slice(int cpu, int begin, uint32_t cycles);	/* a slice of cpu begins / ended (its cycles) */
void krt_entry(int cpu, uint32_t pc, int n, const krt_state *s);
void krt_int(int cpu, int frt);				/* an interrupt was taken (frt: a source of the timer) */
void krt_read(int cpu, uint32_t addr);			/* a read made in C */
void krt_end(void);					/* closes the open runs */
extern int krt_debug;					/* > 0: that many runs ended on nothing foreseeable printed to stderr */

/* the loops, by turns (krt_end first) */
unsigned krt_nloops(void);
const krt_loop *krt_loop_at(unsigned i);
/* all cycles of the slices of cpu */
unsigned long long krt_cycles(int cpu);
void krt_report(FILE *f, double frames);

#endif
