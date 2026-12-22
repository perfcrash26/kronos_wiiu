/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F3: jumps through registers and returns, checked before they get a cache (a jump cache, a return stack): every way a
 * predicted target can be wrong, or right for a block that is gone. Dispatcher-level runs against the interpreter
 * (krppcu_loop.h kl_diff).
 *   F3a  returns that do not match their call: PR changed by lds, the saved PR changed on the stack, rts inside a trapa
 *        handler, a stacked PC changed before rte, a frame skipped, a return by jmp, calls that never return, rts with
 *        no call; mixed with plain calls, many rounds
 *   F3b  recursion 1-40 deep (bsr and jsr, one routine or two that call each other, two call sites)
 *   F3c  jumps through registers to any instruction of a run of code (backward, into the middle of blocks, the jump's
 *        own block), by jmp, jsr, braf, bsrf and rts, through every mirror of the code (PC-relative data shows the PC);
 *        both CPUs run the same jumps with targets of their own
 *   F3d  the target rewritten (a store through either mirror, a DMA write, another thread), flushed (the block cache,
 *        the code area full) or replaced by a state load between jumps
 *   F3e  tight loops of register jumps (one or two blocks, the count in a slot or none) take interrupts raised between
 *        slices, by FRT, WDT and by the slot, at the interpreter's instruction; they leave at the end of each slice
 *   F3f  static branches whose target is not in any RAM or ROM (not taken), from the first words of each area */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"

#define CODE 0x06008000u
#define TABLE 0x060F0000u	/* addresses, R12 points at them */
#define LDT(d) (u16)(0x50C0 | (d))	/* mov.l @(d,R12),R0 */

static kl_run run;
static kla a, h;

static void table(int i, u32 v)
{
	T2WriteWord(HighWram, (TABLE & 0xFFFFF) + 4 * i, (u16)(v >> 16));
	T2WriteWord(HighWram, (TABLE & 0xFFFFF) + 4 * i + 2, (u16)v);
}

static void vector(int v, u32 to)
{
	T2WriteWord(HighWram, 4 * v, (u16)(to >> 16));
	T2WriteWord(HighWram, 4 * v + 2, (u16)to);
}

/* a word of work on R0-R7, not R5 */
static void work(kla *p, krppcu_rng *g, int n)
{
	static const u16 w[] = { 0x7401, 0x343C, 0x4424, 0x7103, 0x214A, 0x3142, 0x6413, 0x4401, 0x324C, 0x0629, 0x4621,
				 0x346E, 0x0009 };
	while (n-- > 0)
		kla_w(p, w[krppcu_rnd(g) % (sizeof(w) / sizeof(w[0]))]);
}

static int finish(struct krppcu_res *r, kla *p)
{
	if (kla_end(p)) {
		krppcu_fail(r, "program_out_of_range");
		r->bad = 1;
		return -1;
	}
	return 0;
}

//////////////////////////////////////////////////////////////////////////////
// F3a

enum { G_PLAIN, G_LDS, G_STACK, G_TRAP_RTS, G_TRAP_PC, G_SKIP, G_JMP, G_GETPC, G_NOCALL, G_NEST, G_N };
static const char *const g_name[G_N] = { "plain", "lds_pr", "stack_changed", "rts_in_handler", "rte_pc_changed",
					 "frame_skipped", "jmp_return", "call_no_return", "rts_no_call", "nested" };
/* labels: 1 + gadget: its routine; 20 + i: free ones in main */

static void call(kla *p, krppcu_rng *g, int k)
{
	if (krppcu_rnd(g) & 1) {
		kla_w(p, LDT(k));
		kla_w(p, SH_JSR(0));
	} else
		kla_br(p, SH_BSR, 1 + k);
	work(p, g, 1);
}

static void gadget(kla *p, krppcu_rng *g, int k, int *lab)
{
	switch (k) {
	case G_TRAP_RTS: kla_w(p, 0xC321); break;
	case G_TRAP_PC: kla_w(p, 0xC322); break;
	case G_GETPC:	/* bsr over nothing: PR is data */
		kla_br(p, SH_BSR, *lab);
		work(p, g, 1);
		kla_label(p, (*lab)++);
		kla_w(p, 0x002A);			/* sts PR,R0 */
		kla_w(p, SH_ADD(0, 4));
		break;
	case G_NOCALL:	/* PR made by hand, rts to the next instructions */
		kla_br(p, SH_BSR, *lab);
		kla_w(p, SH_NOP);
		kla_label(p, (*lab)++);
		kla_w(p, 0x002A);
		kla_w(p, SH_ADDI(10, 0));
		kla_w(p, 0x402A);			/* lds R0,PR */
		kla_w(p, SH_RTS);
		work(p, g, 1);
		break;
	default: call(p, g, k);
	}
	kla_w(p, SH_ADDI(1 + k, 4));	/* a return one word too far skips this */
	kla_w(p, 0x4404);		/* rotl R4 */
}

/* R5 is 0 and 2 in turn: the return address off by one instruction every other time */
static void flip(kla *p) { kla_w(p, 0x655B); kla_w(p, SH_ADDI(2, 5)); }

static void routines(kla *p, krppcu_rng *g)
{
	kla_label(p, 1 + G_PLAIN);
	work(p, g, 2); kla_w(p, SH_RTS); work(p, g, 1);
	kla_label(p, 1 + G_LDS);
	flip(p);
	kla_w(p, 0x002A); kla_w(p, SH_ADD(5, 0)); kla_w(p, 0x402A);
	work(p, g, (int)(krppcu_rnd(g) % 3));
	kla_w(p, SH_RTS); work(p, g, 1);
	kla_label(p, 1 + G_STACK);
	kla_w(p, 0x4F22);				/* sts.l PR,@-R15 */
	flip(p);
	kla_w(p, 0x60F2); kla_w(p, SH_ADD(5, 0)); kla_w(p, 0x2F02);	/* the saved PR += R5 */
	kla_w(p, 0x4F26);				/* lds.l @R15+,PR */
	kla_w(p, SH_RTS); work(p, g, 1);
	kla_label(p, 1 + G_TRAP_RTS);			/* the handler leaves by rts */
	kla_w(p, 0x4F26);				/* PR = the stacked PC */
	kla_w(p, SH_ADDI(4, 15));			/* SR dropped */
	kla_w(p, SH_RTS); work(p, g, 1);
	kla_label(p, 1 + G_TRAP_PC);
	flip(p);
	kla_w(p, 0x60F2); kla_w(p, SH_ADD(5, 0)); kla_w(p, 0x2F02);
	kla_w(p, 0x002B); kla_w(p, SH_NOP);		/* rte */
	kla_label(p, 1 + G_SKIP);			/* its callee returns to main */
	kla_w(p, 0x4F22);
	kla_br(p, SH_BSR, 15); kla_w(p, SH_NOP);
	kla_w(p, SH_ADDI(99, 4)); kla_w(p, 0x4F26); kla_w(p, SH_RTS); kla_w(p, SH_NOP);	/* never */
	kla_label(p, 15);
	work(p, g, 1);
	kla_w(p, 0x4F26); kla_w(p, SH_RTS); work(p, g, 1);
	kla_label(p, 1 + G_JMP);
	kla_w(p, 0x002A); work(p, g, 1); kla_w(p, SH_JMP(0)); work(p, g, 1);
	kla_label(p, 1 + G_NEST);			/* three deep, the middle one returns off by one now and then */
	kla_w(p, 0x4F22);
	call(p, g, G_LDS); kla_w(p, SH_ADDI(3, 4));
	call(p, g, G_STACK); kla_w(p, SH_ADDI(5, 4));
	kla_w(p, 0x4F26); kla_w(p, SH_RTS); work(p, g, 1);
}

void krppcu_F3a(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, n[G_N] = { 0 };
	char what[96];
	int i;

	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(160); t++) {
			const int only = t < 2 * G_N ? (int)(t % G_N) : -1;	/* each alone first */
			int lab = 20, k = G_N;
			kla_init(&a, CODE);
			kla_label(&a, 0);
			for (i = 0; i < 7; i++) {
				k = only >= 0 ? only : (int)(krppcu_rnd(&g) % G_N);
				n[k]++;
				gadget(&a, &g, k, &lab);
				work(&a, &g, (int)(krppcu_rnd(&g) % 3));
			}
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BT, 16);
			kla_br(&a, SH_BRA, 0);
			kla_w(&a, SH_NOP);
			kla_label(&a, 16);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			routines(&a, &g);
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			for (i = 0; i < G_N; i++)
				table(i, a.lab[1 + i] >= 0 ? kla_at(&a, 1 + i) : CODE);
			vector(0x21, kla_at(&a, 1 + G_TRAP_RTS));
			vector(0x22, kla_at(&a, 1 + G_TRAP_PC));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0);
			for (i = 1; i < 8; i++)
				run.m.regs.R[i] = krppcu_rnd(&g);
			run.m.regs.R[5] = 0;
			run.m.regs.R[12] = TABLE;
			run.m.regs.R[14] = 30;
			run.slices = 40;
			kl_quanta(&run, &g, 40);
			snprintf(what, sizeof(what), "F3a:%s:seed=%u:t=%u", only >= 0 ? g_name[only] : "mix", seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	for (i = 0; i < G_N; i++)
		if (!n[i])
			r->bad = 1;
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// F3b

void krppcu_F3b(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t;
	int deepest = 0;
	char what[96];

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(160); t++) {
			const int shape = (int)(t & 3), depth = 1 + (int)(t / 4 % 40);
			int i;
			/* R3 = the depth of this round (it changes by R6 each round), R2 the level, R1 the sum */
			kla_init(&a, CODE);
			kla_label(&a, 0);
			kla_w(&a, SH_MOV(3, 2));
			kla_br(&a, SH_BSR, 1);
			work(&a, &g, 1);
			kla_w(&a, SH_ADDI(1, 1));
			kla_w(&a, SH_XOR(6, 3));	/* another depth next time */
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BF, 0);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			for (i = 1; i <= 2; i++) {	/* routine i calls routine i (shapes 0, 1) or the other (2, 3) */
				const int to = shape >= 2 ? 3 - i : i;
				kla_label(&a, i);
				kla_w(&a, 0x4F22);
				kla_w(&a, SH_DT(2));
				kla_br(&a, SH_BT, 10 + i);
				if (shape & 1) {
					kla_w(&a, LDT(to));
					kla_w(&a, 0x0929);	/* movt R9 */
					kla_w(&a, SH_JSR(0));
				} else if (krppcu_rnd(&g) & 1) {	/* two call sites, by the level's parity */
					kla_w(&a, SH_MOV(2, 0));
					kla_w(&a, 0xC801);
					kla_br(&a, SH_BT, 20 + i);
					kla_br(&a, SH_BSR, to);
					work(&a, &g, 1);
					kla_w(&a, SH_ADDI(7, 1));
					kla_br(&a, SH_BRA, 10 + i);
					kla_w(&a, SH_NOP);
					kla_label(&a, 20 + i);
					kla_br(&a, SH_BSR, to);
				} else
					kla_br(&a, SH_BSR, to);
				work(&a, &g, 1);
				kla_w(&a, 0x4104);	/* rotl R1 */
				kla_w(&a, SH_ADDI(i, 1));
				kla_label(&a, 10 + i);
				kla_w(&a, 0x4F26);
				kla_w(&a, SH_RTS);
				kla_w(&a, krppcu_rnd(&g) & 1 ? SH_ADDI(1, 1) : SH_NOP);
			}
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			table(1, kla_at(&a, 1));
			table(2, kla_at(&a, 2));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0);
			for (i = 1; i < 8; i++)
				run.m.regs.R[i] = krppcu_rnd(&g);
			run.m.regs.R[3] = (u32)depth;
			run.m.regs.R[6] = (u32)(depth ^ (1 + krppcu_rnd(&g) % 40));
			run.m.regs.R[12] = TABLE;
			run.m.regs.R[14] = 12;
			if (depth > deepest)
				deepest = depth;
			kl_quanta(&run, &g, 60);
			run.q[59] = 20000;
			snprintf(what, sizeof(what), "F3b:depth=%d:shape=%d:seed=%u:t=%u", depth, shape, seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	krppcu_note(r, "deepest=%d", deepest);
}

//////////////////////////////////////////////////////////////////////////////
// F3c

#define BODY 44
void krppcu_F3c(struct krppcu_res *r, uint32_t seed)
{
	static const u32 high[] = { 0, 0x20000000u, 0x01000000u, 0x21000000u, 0x00100000u, 0x20F00000u };
	static const char *const jname[5] = { "jmp", "jsr", "braf", "bsrf", "rts" };
	krppcu_rng g;
	unsigned s, t, mirrors = 0;
	char what[96];

	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(120); t++) {
			const int kind = (int)(t % 5), low = (int)(t / 5 & 1), two = (int)(t / 10 & 1);
			const u32 org = low ? 0x00208000u : CODE;
			u32 body;
			int i, c;
			/* the jump: target from the CPU's list (R12, 4 each; braf / bsrf: an offset) */
			kla_init(&a, org);
			kla_label(&a, 0);
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BT, 2);
			kla_w(&a, 0x60C6);			/* mov.l @R12+,R0 */
			work(&a, &g, (int)(krppcu_rnd(&g) % 3));
			kla_label(&a, 3);
			switch (kind) {
			case 0: kla_w(&a, SH_JMP(0)); break;
			case 1: kla_w(&a, SH_JSR(0)); break;
			case 2: kla_w(&a, 0x0023); break;
			case 3: kla_w(&a, 0x0003); break;
			default: kla_w(&a, 0x402A); kla_w(&a, SH_RTS); break;	/* lds R0,PR */
			}
			work(&a, &g, 1);
			kla_label(&a, 2);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			while (a.n & 1)
				kla_w(&a, SH_NOP);
			/* the targets: any instruction here; mova and mov.w @(d,PC) show the PC they run at */
			kla_label(&a, 1);
			for (i = 0; i < BODY; i++)
				if (krppcu_rnd(&g) % 5 == 0) {
					kla_w(&a, krppcu_rnd(&g) & 1 ? 0xC702 : 0x9003);
					kla_w(&a, SH_ADD(0, 4));
					i++;
				} else
					work(&a, &g, 1);
			kla_w(&a, SH_JMP(11));
			work(&a, &g, 1);
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			kla_put(&a);
			body = kla_at(&a, 1);
			memset(&run, 0, sizeof(run));
			for (c = 0; c < 2; c++)
				for (i = 0; i < 64; i++) {
					const u32 x = krppcu_rnd(&g) % 4 ? 0 : low ? 0x20000000u : high[krppcu_rnd(&g) % 6];
					/* a few favourites (a cache hits), else any word of the body */
					u32 to = body + 2 * (krppcu_rnd(&g) & 1 ? 4 * (krppcu_rnd(&g) % 5) : krppcu_rnd(&g) % BODY);
					mirrors += x != 0;
					to ^= x;
					if (kind == 2 || kind == 3)	/* the base is this CPU's own PC: the mirror R11 gave */
						to -= kla_at(&a, 3) + 4;
					table(i + 64 * c, to);
				}
			kl_image();
			kl_start(&run, org, org);
			run.two = two;
			for (i = 1; i < 8; i++) {
				run.m.regs.R[i] = krppcu_rnd(&g);
				run.s.regs.R[i] = krppcu_rnd(&g);
			}
			run.m.regs.R[12] = TABLE;
			run.s.regs.R[12] = TABLE + 256;
			run.m.regs.R[11] = run.s.regs.R[11] = org;
			run.m.regs.R[14] = run.s.regs.R[14] = 64;
			kl_quanta(&run, &g, 50);
			snprintf(what, sizeof(what), "F3c:%s:%s:two=%d:seed=%u:t=%u", jname[kind], low ? "lwram" : "hwram", two,
				 seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	krppcu_note(r, "mirror_targets=%u", mirrors);
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// F3d

enum { D_STORE, D_ALIAS, D_DMA, D_OUTSIDE, D_THREAD, D_FLUSH, D_AREA, D_STATE, D_N };
static const char *const d_name[D_N] = { "store", "alias_store", "dma", "outside", "thread", "flush", "area_full",
					 "state_load" };
struct f3d { int how; u32 t; };

static void *write_t(void *p)
{
	const u32 *w = (const u32 *)p;
	DMAMappedMemoryWriteWord(w[0], (u16)w[1]);
	return NULL;
}

static void between_f3d(kl_run *q, int core, int slice)
{
	const struct f3d *x = (const struct f3d *)q->arg;
	u32 w[2] = { x->t, 0x7400u | (u32)((slice * 37) & 0x7F) };

	if (slice % (x->how >= D_FLUSH ? 9 : 3) != 1)
		return;
	switch (x->how) {
	case D_OUTSIDE:
		write_t(w);
		break;
	case D_THREAD:
		kl_other_thread(write_t, w);
		break;
	case D_FLUSH:
		if (core == KRPPCU_JIT)
			krblk_flush_all();
		break;
	case D_AREA:	/* the next compile finds no room */
		if (core == KRPPCU_JIT)
			krppc_cc_used = krppc_cc_words - KL_BUF_WORDS + 1;
		break;
	case D_STATE:	/* other words at the same addresses, as the frontends load a state (H9d) */
		T2WriteWord(HighWram, x->t & 0xFFFFF, (u16)w[1]);
		T2WriteWord(HighWram, (x->t & 0xFFFFF) + 2, (u16)(0x7100 | (slice & 0x3F)));
		MSH2->regs.PC = CODE;	/* the state's PC: somewhere else than the JIT's last block */
		MSH2->regs.PR = CODE;
		SH2WriteNotify(MSH2, 0x06000000, 0x100000);
		SH2WriteNotify(MSH2, 0x00200000, 0x100000);
		SH2WriteNotify(SSH2, 0x06000000, 0x100000);
		SH2WriteNotify(SSH2, 0x00200000, 0x100000);
		if (core == KRPPCU_JIT)
			krblk_flush_all();
		break;
	}
}

void krppcu_F3d(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t;
	char what[96];

	kl_dev_on();
	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(12 * D_N); t++) {
			const int how = (int)(t % D_N), ret = (int)(t / D_N & 1), two = (int)(t / D_N >> 1 & 1);
			struct f3d x;
			int i;
			kla_init(&a, CODE);
			kla_label(&a, 0);
			if (how == D_STORE || how == D_ALIAS) {
				kla_w(&a, SH_ADDI(1, 1));
				kla_w(&a, SH_MOVWS(1, 2));		/* T = R1 (add #k,R4) */
			} else if (how == D_DMA) {
				kla_w(&a, SH_MOVLS(2, 10));	/* latch = T */
				kla_w(&a, SH_ADDI(1, 1));
				kla_w(&a, SH_MOVLS(1, 11));
			}
			if (krppcu_rnd(&g) & 1) {	/* the jump in a block of its own */
				kla_br(&a, SH_BRA, 5);
				kla_w(&a, SH_NOP);
				kla_label(&a, 5);
			}
			kla_w(&a, ret ? SH_JSR(3) : SH_JMP(3));
			kla_w(&a, krppcu_rnd(&g) & 1 ? SH_ADDI(1, 6) : SH_NOP);
			kla_label(&a, 1);
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BF, 0);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			kla_org(&a, CODE + (krppcu_rnd(&g) & 1 ? 0x40 : 0x200));
			kla_label(&a, 2);
			kla_w(&a, SH_NOP);
			kla_label(&a, 3);
			kla_w(&a, SH_ADDI(1, 4));		/* T */
			kla_w(&a, 0x4404);		/* rotl R4 */
			kla_w(&a, ret ? SH_RTS : SH_JMP(12));
			kla_w(&a, SH_NOP);
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			memset(&kl_device, 0, sizeof(kl_device));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, CODE);
			run.two = two;
			for (i = 0; i < 2; i++) {
				SH2_struct *c = i ? &run.s : &run.m;
				c->regs.R[1] = 0x7401u + 0x20u * (u32)i;
				c->regs.R[2] = kla_at(&a, 3) | (how == D_ALIAS ? 0x20000000u : 0);
				c->regs.R[3] = kla_at(&a, 2);
				c->regs.R[4] = krppcu_rnd(&g);
				c->regs.R[10] = KL_DEV + KL_DEV_LATCH;
				c->regs.R[11] = KL_DEV + KL_DEV_DMAW;
				c->regs.R[12] = kla_at(&a, 1);
				c->regs.R[14] = 100 + krppcu_rnd(&g) % 100;
			}
			x.how = how;
			x.t = kla_at(&a, 3);
			run.arg = &x;
			run.between = between_f3d;
			kl_quanta(&run, &g, 60);
			snprintf(what, sizeof(what), "F3d:%s:%s:two=%d:seed=%u:t=%u", d_name[how], ret ? "jsr" : "jmp", two,
				 seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	kl_dev_off();
	if (!kl_sum.discarded || !kl_sum.ccfull || !kl_sum.deferred || !kl_sum.flushes)
		r->bad = 1;
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// F3e

static void between_irl(kl_run *q, int core, int slice)
{
	const int lvl = (slice * 7) & 15;
	(void)q;
	(void)core;
	if (slice & 1)
		SH2IntcSetIrl(MSH2, (u8)lvl, 0);
}

void krppcu_F3e(struct krppcu_res *r, uint32_t seed)
{
	static const char *const sname[4] = { "between", "frt", "wdt", "slot" };
	krppcu_rng g;
	unsigned s, t, taken[4] = { 0 };
	char what[96];

	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(96); t++) {
			const int src = (int)(t & 3), shape = (int)(t / 4 % 4);
			int i;
			kla_init(&a, CODE);
			kla_label(&a, 0);
			switch (shape) {
			case 0: kla_w(&a, SH_JMP(8)); break;			/* itself */
			case 1: kla_w(&a, SH_JMP(9)); kla_w(&a, 0x7401); kla_label(&a, 1); kla_w(&a, SH_JMP(8)); break;
			case 2: kla_w(&a, SH_JSR(9)); kla_w(&a, 0x7401); kla_w(&a, SH_JMP(8)); kla_w(&a, SH_NOP);
				kla_label(&a, 1); kla_w(&a, SH_RTS); break;
			default: kla_w(&a, 0x0823); break;			/* braf R8 */
			}
			kla_w(&a, src == 3 ? 0x1DC4 : krppcu_rnd(&g) & 1 ? 0x7401 : 0x0009);	/* the slot: raises, counts, nothing */
			if (a.lab[1] < 0)
				a.lab[1] = 0;
			kla_init(&h, 0x06005000u);	/* logs the stacked PC, lowers the level, returns */
			kla_w(&h, 0x2F06);
			kla_w(&h, 0x50F1); kla_w(&h, 0x1D07);
			kla_w(&h, 0xE001); kla_w(&h, 0x80B1);		/* FTCSR = 1 */
			kla_w(&h, 0x60F6); kla_w(&h, 0x002B); kla_w(&h, src == 3 ? 0x7CFF : SH_NOP);
			if (finish(r, &a) || finish(r, &h))
				return;
			memset(HighWram, 0, 0x100000);
			for (i = 0; i < 128; i++)
				vector(i, 0x06005000u);
			kla_put(&a);
			kla_put(&h);
			memset(&kl_device, 0, sizeof(kl_device));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0);
			run.full = 1;
			run.m.regs.SR.all = 0;
			run.m.regs.R[8] = shape == 3 ? 0xFFFFFFFCu : CODE;
			run.m.regs.R[9] = kla_at(&a, 1);
			run.m.regs.R[11] = 0xFFFFFE10u;
			run.m.regs.R[12] = 15;
			run.m.regs.R[13] = KL_DEV;
			run.m.intc.irl = 0;
			run.m.intPriority = 0;
			run.m.onchip.ICR = 0;
			run.m.onchip.IPRB = 0x0800;
			run.m.onchip.IPRA = 0x0070;
			run.m.onchip.VCRC = 0x4142;
			run.m.onchip.VCRWDT = 0x4300;
			run.m.onchip.TIER = src == 1 ? 9 : 1;
			run.m.onchip.FTCSR = 1;
			run.m.onchip.FRC.all = 0;
			run.m.onchip.OCRA = (u16)(1 + krppcu_rnd(&g) % 30);
			run.m.frc.shift = 3;
			if (src == 2) {
				run.m.wdt.isenable = 0x20;
				run.m.wdt.isinterval = 0x40;
				run.m.wdt.shift = 1;
				run.m.onchip.WTCSR = 0x20;
				run.m.onchip.WTCNT = (u8)(0xFF - krppcu_rnd(&g) % 60);
			}
			if (src == 0)
				run.between = between_irl;
			kl_quanta(&run, &g, 50);
			snprintf(what, sizeof(what), "F3e:%s:shape=%d:seed=%u:t=%u", sname[src], shape, seed + s, t);
			kl_diff(r, &run, what);
			taken[src] += (unsigned)kl_device.nlog;
		}
	}
	kl_dev_off();
	for (t = 0; t < 4; t++)
		if (!taken[t])
			r->bad = 1;
	krppcu_note(r, "interrupts_taken=between:%u,frt:%u,wdt:%u,slot:%u", taken[0], taken[1], taken[2], taken[3]);
}

//////////////////////////////////////////////////////////////////////////////
// F3f

void krppcu_F3f(struct krppcu_res *r, uint32_t seed)
{
	static const u32 org[] = { 0x06000000u, 0x26000000u, 0x00200000u, 0x20200000u, 0x00000000u, 0x20000000u };
	static u8 bios_keep[64];
	krppcu_rng g;
	unsigned t;
	char what[64];
	int i;

	memcpy(bios_keep, BiosRom, sizeof(bios_keep));
	krppcu_rng_seed(&g, seed);
	for (t = 0; t < 6 * 4; t++) {
		const int k = (int)(t / 6);
		kla_init(&a, org[t % 6]);
		kla_label(&a, 0);
		kla_w(&a, k & 1 ? 0x0018 : 0x0008);			/* sett / clrt */
		kla_w(&a, (u16)((k & 1 ? 0x8B00 : 0x8900) | (k & 2 ? 0x0400 : 0) | 0xF0));	/* bf / bt (/s) back out of the area */
		kla_w(&a, SH_ADDI(1, 4));
		kla_w(&a, SH_ADDI(1, 5));
		kla_w(&a, SH_DT(14));		/* again: a block is built once its words are decoded */
		kla_br(&a, SH_BF, 0);
		kla_w(&a, SH_SELF);
		kla_w(&a, SH_NOP);
		if (finish(r, &a))
			break;
		memset(HighWram, 0, 0x100000);
		memset(LowWram, 0, 0x100000);
		kla_put(&a);
		kl_image();
		memset(&run, 0, sizeof(run));
		kl_start(&run, org[t % 6], 0);
		run.m.regs.VBR = 0x06080000u;
		run.m.regs.R[14] = 12;
		run.slices = 40;
		for (i = 0; i < 40; i++)
			run.q[i] = 1 + krppcu_rnd(&g) % 8;
		snprintf(what, sizeof(what), "F3f:org=%08x:k=%d", (unsigned)org[t % 6], k);
		kl_diff(r, &run, what);
		r->bad |= !run.jit[KRPPC_ST_COMPILED];
	}
	memcpy(BiosRom, bios_keep, sizeof(bios_keep));
}
