/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U4: timing. The cycle count is part of every compare (krppcu_ctx_cmp), so each case compares this run's cycles from
 * the same start: per-test deltas, never running totals. Blocks are generated straight code (ALU, memory, mac,
 * div, SR and stack groups; code in High / Low Work RAM or the BIOS ROM, any mirror) ended by a branch kind.
 *   U4a  one block, an unlimited budget: its cycles on the JIT equal the interpreter's (bus flag set or clear at
 *        entry, open rows equal or not)
 *   U4b  the budget runs out at every cycle of the block (target = start + 1 .. the block's cycles + 1), so the loop
 *        test fails after every instruction offset: state and cycles at the exit equal the interpreter's stopped at
 *        the same point; a block at a time and through the dispatcher (which then runs on to the budget)
 *   U4c  interrupts at block boundaries: generated programs with an interrupt handler, the dispatcher in 16 short
 *        slices, an IRL interrupt raised after half of them (SR.I low): entry at the slice's block boundary,
 *        compared after every slice
 *   U4d  Work RAM row changes in sequences: loads and stores on both sides of a High (1 KB) and a Low (2 KB) Work RAM
 *        row boundary, both RAMs in turn, delay-slot fetches from the code's row in between */
#include <stdio.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "memory.h"

static krg_prog P, Q;
static krg_vec V;
static int printed;

enum { E_BT, E_BF, E_BTS, E_BFS, E_BRA, E_BSR, E_JMP, E_JSR, E_RTS, E_NONE, E_N };

/* a block: generated straight code (up to 40 ops: often more than one block of 32), then an end of kind e to T,
   its slot, bra .; T: bra . (or rts for calls) */
static int block_prog(krppcu_rng *g, u32 ps, int e)
{
	krg_knobs k;
	int i, T;
	krg_default(&k);
	k.straight = 1;
	k.max_ops = 1 + (int)(krppcu_rnd(g) % 40);
	if (krg_generate(&Q, ps, &k) != 0)
		return -1;
	krg_begin(&P, Q.org);
	T = krg_label(&P);
	for (i = 0; i < Q.nw - 2; i++)	/* Q ends in bra .; nop */
		krg_word(&P, Q.w[i]);
	if (e == E_JMP || e == E_JSR || e == E_RTS)
		krg_addr_r0(&P, T, 0);
	if (e == E_RTS)
		krg_word(&P, 0x402A);
	switch (e) {
	case E_BT: krg_ref(&P, 0x8900, FX_D8, T); break;
	case E_BF: krg_ref(&P, 0x8B00, FX_D8, T); break;
	case E_BTS: krg_ref(&P, 0x8D00, FX_D8, T); break;
	case E_BFS: krg_ref(&P, 0x8F00, FX_D8, T); break;
	case E_BRA: krg_ref(&P, 0xA000, FX_D12, T); break;
	case E_BSR: krg_ref(&P, 0xB000, FX_D12, T); break;
	case E_JMP: krg_word(&P, 0x402B); break;
	case E_JSR: krg_word(&P, 0x400B); break;
	case E_RTS: krg_word(&P, 0x000B); break;
	default: break;
	}
	if (e != E_BT && e != E_BF && e != E_NONE)
		krg_word(&P, krg_single(g, (krppcu_rnd(g) & 3) == 0));
	krg_word(&P, 0xAFFE);
	krg_word(&P, 0x0009);
	krg_place(&P, T);
	krg_word(&P, krg_single(g, 0));
	krg_word(&P, 0xAFFE);
	krg_word(&P, 0x0009);
	return krg_finish(&P);
}

/* one block of P from S on a core (and the blocks after it while doNotInterrupt is set: the JIT may leave a block
   after an instruction that set it, for the dispatcher to go on): memory from pre, the context out, the data windows m */
static void one_block(const SH2_struct *S, const krppcu_mem *pre, int core, SH2_struct *out, krppcu_mem *m)
{
	krppcu_mem_load(pre);
	krg_load(&P);
	memcpy(out, S, sizeof(*out));
	krppcu_exec_blocks(core, out, 1);
	while (out->doNotInterrupt && krppcu_exec_blocks(core, out, 1) == 1)
		;
	krppcu_mem_save(m);
}

static void report(struct krppcu_res *r, const char *what, unsigned t, const SH2_struct *S, const char *d, u32 extra)
{
	krppcu_fail(r, "%s trial=%u start=%u x=%u %s", what, t, (unsigned)S->cycles, (unsigned)extra, d);
	if (printed++ < 2)
		krg_print(&P, S, what);
}

void krppcu_U4a(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct S, A, B;
	static krppcu_mem pre, ma, mb;
	krppcu_rng g;
	unsigned s, t, kinds[E_N];
	char d[160];

	printed = 0;
	memset(kinds, 0, sizeof(kinds));
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 4000 * krppcu_scale; t++) {
			const int e = (int)(krppcu_rnd(&g) % E_N);
			if (block_prog(&g, (seed + s) * 1000003u + t, e) != 0)
				continue;
			memcpy(&S, MSH2, sizeof(S));
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krppcu_mem_save(&pre);
			krg_state(&S, &g, &P, 1000000);
			snprintf(krppcu_where, sizeof(krppcu_where), "U4a trial=%u", t);
			one_block(&S, &pre, KRPPCU_JIT, &A, &ma);
			one_block(&S, &pre, KRPPCU_INTERP, &B, &mb);
			r->n++;
			kinds[e]++;
			if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d)))
				report(r, "U4a", t, &S, d, B.cycles - S.cycles);
		}
	}
	krppcu_note(r, "bt=%u bf=%u bts=%u bfs=%u bra=%u bsr=%u jmp=%u jsr=%u rts=%u infinite_loop=%u", kinds[0],
		    kinds[1], kinds[2], kinds[3], kinds[4], kinds[5], kinds[6], kinds[7], kinds[8], kinds[9]);
}

void krppcu_U4b(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct S, A, B;
	static krppcu_mem pre, ma, mb;
	krppcu_rng g;
	unsigned s, t, blocks = 0, exits = 0;
	char d[160];

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 700 * krppcu_scale; t++) {
			u32 full, c, last_pc = 0;
			if (block_prog(&g, (seed + s) * 1000003u + t, (int)(krppcu_rnd(&g) % (E_N - 1))) != 0)
				continue;
			memcpy(&S, MSH2, sizeof(S));
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krppcu_mem_save(&pre);
			krg_state(&S, &g, &P, 1000000);
			one_block(&S, &pre, KRPPCU_INTERP, &B, &mb);
			full = B.cycles - S.cycles;	/* the whole block */
			if (full > 400)
				full = 400;		/* a collapsed count loop */
			blocks++;
			for (c = 1; c <= full + 1; c++) {
				S.target_cycles = S.cycles + c;
				snprintf(krppcu_where, sizeof(krppcu_where), "U4b trial=%u budget=%u", t, (unsigned)c);
				one_block(&S, &pre, KRPPCU_JIT, &A, &ma);
				one_block(&S, &pre, KRPPCU_INTERP, &B, &mb);
				r->n++;
				if (B.regs.PC != last_pc) {
					exits++;
					last_pc = B.regs.PC;
				}
				if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d))) {
					report(r, "U4b-block", t, &S, d, c);
					break;
				}
			}
			/* the dispatcher with the same budgets (it goes on past the block to the budget) */
			krg_vec_init(&V, &P, &g, 1, 0);
			memcpy(&V.S, &S, sizeof(S));
			V.pre0 = pre;
			V.nslices = 1;
			for (c = 1; c <= full + 1 && c < 64; c++) {
				int k;
				V.slice[0] = c;
				snprintf(krppcu_where, sizeof(krppcu_where), "U4b-dispatch trial=%u budget=%u", t, (unsigned)c);
				k = krg_diff(&V, d, sizeof(d));
				r->n++;
				if (k) {
					report(r, "U4b-dispatch", t, &S, d, c);
					break;
				}
			}
		}
	}
	krppcu_note(r, "blocks=%u exit_points=%u", blocks, exits);
}

/* U4c: interrupts raised after the slices; the JIT run counts the ones taken */
static unsigned raised, taken;
static u8 pending;
static void count_ints(SH2_struct *c, int slice, void *arg)
{
	if (!arg)
		return;
	if (slice == 0)
		pending = 0;
	if (pending && !c->intPriority)
		taken++;
	pending = c->intPriority != 0;
	raised += pending;
}

/* both runs slice by slice (the first failures of a case) */
static void dump_slices(const char *what)
{
	static krg_snap a[KRG_MAX_SLICES], b[KRG_MAX_SLICES];
	int i;
	krg_run(&V, KRPPCU_JIT, a);
	krg_run(&V, KRPPCU_INTERP, b);
	for (i = 0; i < V.nslices; i++)
		krppcu_log("%s slice %d budget=%u irl=%u  jit pc=%08x cyc=%u sr=%03x ip=%u r15=%08x  interp pc=%08x cyc=%u "
			   "sr=%03x ip=%u r15=%08x", what, i, (unsigned)V.slice[i], V.irl[i], (unsigned)a[i].c.regs.PC,
			   (unsigned)a[i].c.cycles, (unsigned)a[i].c.regs.SR.all, a[i].c.intPriority,
			   (unsigned)a[i].c.regs.R[15], (unsigned)b[i].c.regs.PC, (unsigned)b[i].c.cycles,
			   (unsigned)b[i].c.regs.SR.all, b[i].c.intPriority, (unsigned)b[i].c.regs.R[15]);
}

void krppcu_U4c(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t;
	char d[160];
	krg_knobs k;
	static int jit_flag = 1;

	printed = 0;
	raised = taken = 0;
	krg_default(&k);
	k.irq = 1;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 1500 * krppcu_scale; t++) {
			const u32 ps = (seed + s) * 1000003u + t;
			int i, res;
			if (krg_generate(&P, ps, &k) != 0)
				continue;
			krg_vec_init(&V, &P, &g, 1, (krppcu_rnd(&g) & 3) == 0);
			V.S.regs.SR.all = (V.S.regs.SR.all & ~0xF0u) | ((krppcu_rnd(&g) % 8) << 4);
			V.nslices = KRG_MAX_SLICES;
			for (i = 0; i < V.nslices; i++) {
				V.slice[i] = 1 + krppcu_rnd(&g) % 40;
				V.irl[i] = (krppcu_rnd(&g) & 1) ? (u8)(1 + krppcu_rnd(&g) % 15) : 0;
			}
			V.after = count_ints;
			V.arg = &jit_flag;
			snprintf(krppcu_where, sizeof(krppcu_where), "U4c trial=%u", t);
			res = krg_diff(&V, d, sizeof(d));	/* the counts come from both runs: halve them below */
			r->n++;
			if (res) {
				if (printed < 2)
					dump_slices("U4c");
				report(r, "U4c", t, &V.S, d, (u32)(res - 1));
			}
		}
	}
	krppcu_note(r, "interrupts_pending_after_a_slice=%u taken_at_the_next_entry=%u", raised / 2, taken / 2);
}

/* U4d: [mov Rb,Rp; add #k,Rp; access] steps on both sides of the row boundary at KRPPCU_DATA_MID (High: 1 KB rows,
   Low: 2 KB rows), High and Low in turn, now and then a bra over nothing with a memory slot (its fetch opens the
   code's row) */
void krppcu_U4d(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, steps = 0;
	char d[160];

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 2500 * krppcu_scale; t++) {
			const int n = 1 + (int)(krppcu_rnd(&g) % 40);
			const u32 area = krppcu_rnd(&g) % 4;
			u32 org = area == 0 ? 0x00203000u : 0x06003000u;
			int i, disp, res;
			org += 2 * (krppcu_rnd(&g) % 0x800);
			krg_begin(&P, org);
			for (i = 0; i < n; i++) {
				const int low = (int)(krppcu_rnd(&g) & 1), p = 11 + (int)(krppcu_rnd(&g) & 1);
				const int sz = (int)(krppcu_rnd(&g) % 3), kk = (int)(krppcu_rnd(&g) % 32) * 4 - 64;
				krg_word(&P, (u16)(0x6003 | p << 8 | (low ? 9 : 8) << 4));	/* mov R8/R9,Rp */
				krg_word(&P, (u16)(0x7000 | p << 8 | (kk & 0xFF)));		/* add #k,Rp */
				krg_word(&P, (krppcu_rnd(&g) & 1) ? (u16)(0x6000 | (krppcu_rnd(&g) % 8) << 8 | p << 4 | sz)
								 : (u16)(0x2000 | p << 8 | (krppcu_rnd(&g) % 8) << 4 | sz));
				if ((krppcu_rnd(&g) % 6) == 0) {	/* bra +0 with a memory slot: a block boundary and a fetch */
					krg_word(&P, 0xA000);
					krg_word(&P, krg_single(&g, 1));
				}
				steps++;
			}
			krg_word(&P, 0xAFFE);
			krg_word(&P, 0x0009);
			if (krg_finish(&P) != 0)
				continue;
			for (disp = 0; disp < 2; disp++) {
				krg_vec_init(&V, &P, &g, disp, 0);
				snprintf(krppcu_where, sizeof(krppcu_where), "U4d trial=%u disp=%d", t, disp);
				res = krg_diff(&V, d, sizeof(d));
				r->n++;
				if (res)
					report(r, disp ? "U4d-dispatch" : "U4d-blocks", t, &V.S, d, (u32)(res - 1));
			}
		}
	}
	krppcu_note(r, "access_steps=%u", steps);
}
