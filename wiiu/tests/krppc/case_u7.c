/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U7: links and the dispatcher.
 *   U7a  every way out of generated code (krprof.h KRX_*): the loop test inside and at the end of a block, an
 *        unlinked direct jump (with doNotInterrupt carried), after a handler (loop test, PC changed, block
 *        discarded), a delay slot in C (fetch with the bus flag clear, slot word changed), the rts tail, a jump
 *        through a register, a block-ending handler: the exit's cause (blocks compiled with the profile) and the
 *        whole context (the next PC) equal to the interpreter's
 *   U7b  a ring of blocks joined by every static branch kind (bra, bsr, bt, bf, bt/s, bf/s, a block cut at 32
 *        instructions), dispatcher-level against the interpreter, blocks discarded between slices (krblk_touch, as
 *        a hook write does): links made and unlinked
 *   U7c  lookup misses: the same code through its mirrors (0x0... / 0x2...: High, Low Work RAM, BIOS), on one
 *        CPU and on both at once
 *   U7d  the code area full (compile returns 0): flush, then execution goes on; links made before
 *   U7e  the block pool full: 24 / 64 blocks, slot reuse and eviction on / off
 *   U7f  the block cache flushed between slices (as a state load) while blocks are linked
 * The linking-off build (krppc_unit_nolink, krppc_link wrapped to nothing as KRPPC_LINK=0 does) runs the same
 * cases; the note says which (linking=on|off). */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "krprof.h"
#include "memory.h"

//////////////////////////////////////////////////////////////////////////////
// U7a: exit kinds

static const char *const krx_name[KRX_N] = { "none", "test", "pchg", "dead", "htest", "link", "delay", "rtstail",
					     "dyn", "lasth" };
static krblk *xb;		/* the block of the trial (the handlers below change it) */
static u16 xw;			/* the word the wrapped handler runs */
static u32 xpc;			/* where h_pchg sends PC */

static void FASTCALL h_stop(SH2_struct *sh) { (void)sh; }   /* a discarded block's function: PC stays */
static void FASTCALL h_dead(SH2_struct *sh)   /* the handler, then its block discarded (as a store into it does) */
{
	int i;
	opcodeTable[xw](sh);
	xb->dead = 1;
	for (i = 0; i < xb->n; i++)
		xb->fn[i] = h_stop;
}
static void FASTCALL h_pchg(SH2_struct *sh)   /* the handler, then PC elsewhere (an exception taken inside C) */
{
	opcodeTable[xw](sh);
	sh->regs.PC = xpc;
}

enum { X_TEST_MID, X_TEST_END, X_LINK, X_LINK_DNI, X_HTEST, X_PCHG, X_DEAD, X_DFETCH, X_DRUN, X_RTSTAIL, X_DYN,
       X_LASTH, X_N };
static const struct xcase {
	const char *name;
	u16 w[3];
	int n;
	u16 slot;
	int cause;
} xcases[X_N] = {
	{ "test_mid", { 0x7101, 0x7201, 0x7301 }, 3, 0, KRX_TEST },	/* budget 1: out after the first */
	{ "test_end", { 0x7101, 0xA010 }, 2, 0x0009, KRX_TEST },	/* add; bra: out at the branch's test */
	{ "link", { 0x7101, 0xA010 }, 2, 0x7501, KRX_LINK },		/* the unlinked jump, a record returned */
	{ "link_dni", { 0x7101, 0x411E }, 2, 0, KRX_LINK },		/* ends with ldc R1,GBR: no test, dni set */
	{ "htest", { 0x321F, 0x7301 }, 2, 0, KRX_HTEST },		/* addv (handler), budget 1 */
	{ "pchg", { 0x441B, 0x7301 }, 2, 0, KRX_PCHG },		/* tas.b @R4 (handler), then PC moved */
	{ "dead", { 0x441B, 0x7301 }, 2, 0, KRX_DEAD },		/* tas.b @R4, then the block discarded */
	{ "delay_fetch", { 0x7101, 0xA010 }, 2, 0x7501, KRX_DELAY },	/* the bus flag clear at the entry */
	{ "delay_run", { 0x7101, 0xA010 }, 2, 0x7501, KRX_DELAY },	/* the slot word changed after the compile */
	{ "rts_tail", { 0x7101, 0x000B }, 2, 0x7501, KRX_RTSTAIL },	/* rts, an interrupt return pending */
	{ "dyn", { 0x7101, 0x432B }, 2, 0x7501, KRX_DYN },		/* jmp @R3 */
	{ "lasth", { 0x7101, 0x001B }, 2, 0, KRX_LASTH },		/* sleep */
};

void krppcu_U7a(struct krppcu_res *r, uint32_t seed)
#if !KR_MEASURE
{
	(void)seed;
	r->skip = "built_without_the_measurement";
}
#else
{
	static SH2_struct S, A, B;
	static krppcu_mem pre, ma, mb;
	krppcu_rng g;
	unsigned s, t;
	int x, i, seen[X_N];
	char d[120];

	memset(seen, 0, sizeof(seen));
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		krppcu_mem_fill(&g);
		for (x = 0; x < X_N; x++) {
			const struct xcase *c = &xcases[x];
			u16 words[5];
			for (t = 0; t < 16 * krppcu_scale; t++) {
				u32 rec;
				int cause;
				memcpy(words, c->w, sizeof(c->w));
				words[c->n] = c->slot;
				words[c->n + 1] = 0x0009;
				krppcu_put_words(KRPPCU_PC, words, c->n + 2);
				xb = krppcu_block(KRPPCU_PC, c->w, c->n, c->slot);
				xw = c->w[0];
				xpc = KRPPCU_PC + 0x40 + 2 * (krppcu_rnd(&g) & 15);
				if (x == X_PCHG)
					xb->fn[0] = h_pchg;
				if (x == X_DEAD)
					xb->fn[0] = h_dead;
				krprof_on = 1;   /* exits store their cause (krprof_exit) */
				if (krppcu_compile(xb, NULL) != 1) {
					krprof_on = 0;
					krppcu_fail(r, "%s not_compiled", c->name);
					continue;
				}
				krprof_on = 0;
				memcpy(&S, MSH2, sizeof(S));
				memset(&S.regs, 0, sizeof(S.regs));
				for (i = 0; i < 16; i++)
					S.regs.R[i] = krppcu_rnd(&g);
				S.regs.R[3] = KRPPCU_PC + 0x20 + 2 * (krppcu_rnd(&g) & 31);
				S.regs.R[4] = 0x060F0000u + (krppcu_rnd(&g) & 0x7FF);
				S.regs.PR = KRPPCU_PC + 0x30 + 2 * (krppcu_rnd(&g) & 31);
				S.regs.SR.all = 0xF0 | (krppcu_rnd(&g) & 1);
				S.regs.PC = KRPPCU_PC;
				S.cycles = 1000 + (krppcu_rnd(&g) & 0xFF);
				S.target_cycles = x == X_TEST_MID || x == X_HTEST ? S.cycles + 1 :
						  x == X_TEST_END ? S.cycles + 2 + (krppcu_rnd(&g) & 1) :
						  x == X_LINK_DNI ? S.cycles + 2 : S.cycles + 100000;
				S.isAccessingCPUBUS = x != X_DFETCH;
				S.isDelayed = 0;
				S.interruptReturnAddress = x == X_RTSTAIL ? 0x06005000u : 0;
				S.branchDepth = x == X_RTSTAIL ? (s16)(krppcu_rnd(&g) & 1) : 0;
				if (x == X_DRUN)   /* the slot word in memory differs from the block's (no write notify) */
					T2WriteWord(HighWram, (KRPPCU_PC + 2 * c->n) & 0xFFFFF, 0x7502);
				snprintf(krppcu_where, sizeof(krppcu_where), "U7a %s t=%u", c->name, t);
				memcpy(&A, &S, sizeof(A));
				memcpy(&B, &S, sizeof(B));
				krppcu_mem_save(&pre);
				A.doNotInterrupt = 0;
				krprof_exit = 0;
				rec = krppc_run(&A, xb);
				cause = (int)(krprof_exit >> 24);
				krppcu_mem_save(&ma);
				krppcu_mem_load(&pre);
				xb->dead = 0;   /* h_dead's discard undone for the interpreter's run */
				for (i = 0; i < xb->n; i++)
					xb->fn[i] = x == X_DEAD && i == 0 ? h_dead : x == X_PCHG && i == 0 ? h_pchg : opcodeTable[c->w[i]];
				krppcu_run_interp(&B, xb);
				krppcu_mem_save(&mb);
				krppcu_mem_load(&pre);
				r->n++;
				if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d)))
					krppcu_fail(r, "%s t=%u jit:interp %s", c->name, t, d);
				else if (cause != c->cause)
					krppcu_fail(r, "%s t=%u exit=%s(want_%s)", c->name, t, cause < KRX_N ? krx_name[cause] : "?",
						    krx_name[c->cause]);
				else if (c->cause == KRX_DYN ? rec != KRPPC_REC_JUMP : (c->cause == KRX_LINK) != (rec != 0))
					krppcu_fail(r, "%s t=%u link_record=%x", c->name, t, (unsigned)rec);
				else
					seen[x]++;
			}
		}
	}
	for (x = 0; x < X_N; x++)
		krppcu_log("cov case=U7a exit=%s want=%s ok=%d", xcases[x].name, krx_name[xcases[x].cause], seen[x]);
	krppcu_note(r, "exit_kinds=%d", X_N);
}
#endif

//////////////////////////////////////////////////////////////////////////////
// rings of blocks (U7b, U7d-f)

#define RING_STEP 0x80u
enum { RING_LOOP = 60 };

static u16 alu(krppcu_rng *g)
{
	const int n = 1 + (int)(krppcu_rnd(g) % 6), m = 1 + (int)(krppcu_rnd(g) % 6);
	switch (krppcu_rnd(g) % 8) {
	case 0: return SH_ADDI(krppcu_rnd(g), n);
	case 1: return SH_ADD(m, n);
	case 2: return SH_XOR(m, n);
	case 3: return SH_RN(0x4000u, n);		/* shll */
	case 4: return SH_RMN(0x3000u, m, n);		/* cmp/eq */
	case 5: return SH_MOVLL(9, n);			/* High Work RAM data */
	case 6: return SH_MOVLS(n, 10);			/* Low Work RAM data */
	default: return SH_MOVWS(n, 9);
	}
}

/* k blocks at base + i * RING_STEP, each a few ALU / memory words then a branch to the next (kind at random); the
   last one: dt R8; bf to the first */
static void build_ring(kla *a, krppcu_rng *g, u32 base, int k)
{
	int i, j;
	kla_init(a, base);
	for (i = 0; i < k; i++) {
		const int next = i + 1;
		const int kindr = (int)(krppcu_rnd(g) % 7);
		kla_org(a, base + (u32)i * RING_STEP);
		kla_label(a, i);
		for (j = (int)(krppcu_rnd(g) % 5); j > 0; j--)
			kla_w(a, alu(g));
		if (i == k - 1) {
			kla_w(a, SH_DT(8));
			kla_br(a, SH_BT, 63);
			kla_w(a, SH_JMP(11));
			kla_w(a, SH_NOP);
			kla_label(a, 63);
			kla_w(a, SH_SELF);
			kla_w(a, SH_NOP);
			break;
		}
		switch (kindr) {
		case 0: kla_br(a, SH_BRA, next); kla_w(a, alu(g)); break;
		case 1: kla_br(a, SH_BSR, next); kla_w(a, alu(g)); break;
		case 2: kla_br(a, SH_BT, next); kla_br(a, SH_BRA, next); kla_w(a, SH_NOP); break;
		case 3: kla_br(a, SH_BF, next); kla_br(a, SH_BRA, next); kla_w(a, SH_NOP); break;
		case 4: kla_br(a, SH_BTS, next); kla_w(a, alu(g)); kla_br(a, SH_BRA, next); kla_w(a, SH_NOP); break;
		case 5: kla_br(a, SH_BFS, next); kla_w(a, alu(g)); kla_br(a, SH_BRA, next); kla_w(a, SH_NOP); break;
		default:   /* no branch: the block is cut at 32 instructions, the run falls into the next one */
			while (a->base + 2u * (u32)a->n < base + (u32)next * RING_STEP)
				kla_w(a, (krppcu_rnd(g) & 3) ? SH_NOP : alu(g));
		}
	}
}

struct ring_opt {
	int touch;		/* krblk_touch a ring block every few slices (JIT run) */
	int ccfull;		/* the code area made full every few slices (JIT run) */
	int flush;		/* krblk_flush_all every few slices (JIT run) */
	int k;			/* blocks */
	u32 base;
};
static struct ring_opt ropt;
static krppcu_rng rgen;

static void between_ring(kl_run *run, int core, int slice)
{
	(void)run;
	if (core != KRPPCU_JIT)
		return;
	if (ropt.touch && slice % 3 == 1) {
		const u32 pc = ropt.base + (krppcu_rnd(&rgen) % (u32)ropt.k) * RING_STEP;
		const int low = (pc & 0x0FF00000u) == 0x00200000u;
		krblk_touch(0, low ? 1 : 6, (pc >> 1) & 0x7FFFF);
	}
	if (ropt.ccfull && slice % 7 == 3) {
		krppc_cc_used = krppc_cc_words - KL_BUF_WORDS + 1;   /* the next compile finds the code area full */
		if (!ropt.touch) {
			const u32 pc = ropt.base + (krppcu_rnd(&rgen) % (u32)ropt.k) * RING_STEP;
			krblk_touch(0, (pc & 0x0FF00000u) == 0x00200000u ? 1 : 6, (pc >> 1) & 0x7FFFF);
		}
	}
	if (ropt.flush && slice % 5 == 4)
		krblk_flush_all();
}

static void ring_runs(struct krppcu_res *r, uint32_t seed, const struct ring_opt *o, unsigned trials, const char *id)
{
	static kla a;
	static kl_run run;
	krppcu_rng g;
	unsigned s, t;
	char what[80];

	ropt = *o;
	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		krppcu_rng_seed(&rgen, seed + s + 1000);
		for (t = 0; t < krppcu_n(trials); t++) {
			ropt.base = (t & 3) == 3 ? 0x00210000u : 0x06010000u;
			ropt.k = 8 + (int)(krppcu_rnd(&g) % (o->k - 7));
			build_ring(&a, &g, ropt.base, ropt.k);
			if (kla_end(&a)) {
				krppcu_fail(r, "%s ring_out_of_range", id);
				r->bad = 1;
				break;
			}
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			kla_put(&a);
			krppcu_mem_fill(&g);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, ropt.base, 0);
			for (int i = 1; i <= 6; i++)
				run.m.regs.R[i] = krppcu_rnd(&g);
			run.m.regs.R[8] = 10 + krppcu_rnd(&g) % 30;
			run.m.regs.R[9] = 0x060F0000u + (krppcu_rnd(&g) & 0x3FC);
			run.m.regs.R[10] = 0x002F0000u + (krppcu_rnd(&g) & 0x3FC);
			run.m.regs.R[11] = ropt.base;
			run.between = between_ring;
			kl_quanta(&run, &g, 80);
			snprintf(what, sizeof(what), "%s:seed=%u:t=%u:k=%d:%s", id, seed + s, t, ropt.k,
				 ropt.base >> 24 ? "hwram" : "lwram");
			if (kl_diff(r, &run, what))
				break;
		}
	}
	kl_dev_off();
}

static void need(struct krppcu_res *r, int ok, const char *what)
{
	if (!ok) {
		krppcu_fail(r, "scenario_not_reached:%s", what);
		r->bad = 1;
	}
}

void krppcu_U7b(struct krppcu_res *r, uint32_t seed)
{
	const struct ring_opt o = { 1, 0, 0, RING_LOOP / 2, 0 };
	kl_tally_reset();
	ring_runs(r, seed, &o, 16, "U7b");
	need(r, !kl_linking() || (kl_sum.links && kl_sum.unlinks), "links_and_unlinks");
	need(r, kl_sum.discarded > 0, "discards");
	kl_tally_note(r);
}

void krppcu_U7d(struct krppcu_res *r, uint32_t seed)
{
	const struct ring_opt o = { 0, 1, 0, RING_LOOP / 2, 0 };
	kl_tally_reset();
	ring_runs(r, seed, &o, 12, "U7d");
	need(r, kl_sum.ccfull > 0 && kl_sum.flushes > 0, "code_area_full_flush");
	need(r, !kl_linking() || kl_sum.links, "links");
	kl_tally_note(r);
}

void krppcu_U7f(struct krppcu_res *r, uint32_t seed)
{
	const struct ring_opt o = { 0, 0, 1, RING_LOOP / 2, 0 };
	kl_tally_reset();
	ring_runs(r, seed, &o, 12, "U7f");
	need(r, kl_sum.flushes > 0, "flushes");
	need(r, !kl_linking() || kl_sum.links, "links");
	kl_tally_note(r);
}

void krppcu_U7e(struct krppcu_res *r, uint32_t seed)
{
	static const unsigned pools[2] = { 24, 64 };
	static const int modes[3][2] = { { 1, 1 }, { 1, 0 }, { 0, 0 } };   /* reuse, evict */
	const struct ring_opt o = { 1, 0, 0, RING_LOOP, 0 };
	const unsigned keep = krblk_pool_blocks;
	int p, m;

	kl_tally_reset();
	for (p = 0; p < 2; p++)
		for (m = 0; m < 3; m++) {
			char id[40];
			kl_pool(pools[p]);
			krblk_pool_reuse = modes[m][0];
			krblk_pool_evict = modes[m][1];
			snprintf(id, sizeof(id), "U7e:pool=%u:reuse=%d:evict=%d", pools[p], modes[m][0], modes[m][1]);
			ring_runs(r, seed, &o, 4, id);
		}
	krblk_pool_reuse = krblk_pool_evict = 1;
	kl_pool(keep);
	need(r, kl_sum.flushes > 0, "pool_flushes");
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// U7c: lookup misses through mirrors

void krppcu_U7c(struct krppcu_res *r, uint32_t seed)
{
	/* X: add #1,R5; xor R7,R3; dt R8; bt done; jmp @R3; nop; done: bra .; nop  (R3 = X, R7 = the mirror bit) */
	static const u16 prog[8] = { 0x7501, 0x237A, 0x4810, 0x8901, 0x432B, 0x0009, 0xAFFE, 0x0009 };
	static const u32 at[3] = { 0x06012000u, 0x00212000u, 0x00001000u };   /* High, Low Work RAM, BIOS */
	static const char *const at_name[3] = { "hwram", "lwram", "bios" };
	static kl_run run;
	static u8 bios_keep[0x2000];
	krppcu_rng g;
	unsigned s, t;
	char what[64];

	kl_tally_reset();
	memcpy(bios_keep, BiosRom, sizeof(bios_keep));
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(12); t++) {
			const int w = (int)(t % 3), two = (t / 3) & 1;
			u32 mask;
			int i;
			u8 *m = at[w] >> 20 == 0x060 ? HighWram : at[w] >> 20 == 0x002 ? LowWram : BiosRom;
			mask = m == BiosRom ? 0x7FFFF : 0xFFFFF;
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			for (i = 0; i < 8; i++)
				T2WriteWord(m, (at[w] + 2 * i) & mask, prog[i]);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, at[w], at[w] | 0x20000000u);
			run.two = two;
			run.m.regs.R[3] = run.s.regs.R[3] = at[w];
			run.m.regs.R[7] = run.s.regs.R[7] = 0x20000000u;
			run.m.regs.R[8] = 20 + krppcu_rnd(&g) % 60;
			run.s.regs.R[8] = 20 + krppcu_rnd(&g) % 60;
			kl_quanta(&run, &g, 40);
			snprintf(what, sizeof(what), "U7c:%s:two=%d:t=%u", at_name[w], two, t);
			if (kl_diff(r, &run, what))
				break;
		}
	}
	memcpy(BiosRom, bios_keep, sizeof(bios_keep));
	need(r, kl_sum.mismatch > 0, "pc_mismatch");
	kl_tally_note(r);
}
