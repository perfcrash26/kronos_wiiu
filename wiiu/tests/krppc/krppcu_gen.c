/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu_gen: random SH-2 programs (krppcu_gen.h): the pieces, the assembler, loading, starting states, printing and
 * the group edits of the shrinker; the interpreter-table reset of the dispatcher runs. */
#include <stdio.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppcu_loop.h"
#include "krppc_kind.h"
#include "memory.h"
#include "sh2d.h"

//////////////////////////////////////////////////////////////////////////////
// generator state

typedef struct {
	krg_prog *p;
	krppcu_rng *g;
	const krg_knobs *k;
	u32 grp;		/* the group ops go to now */
	u32 next_grp;
	int depth;		/* nesting of pieces */
	int loops;		/* loop counters in use (R13, then R14) */
	int ctx;		/* 0 main, 1 leaf subroutine, 2 subroutine that calls, 3 exception handler */
	int sub;		/* the subroutine being generated (calls go to higher ones only) */
	int nsubs, sub_lab[8];
	int nhand, hand_lab[4];
	int irq_lab;
	int left;		/* ops main may still take */
	int region;		/* krg_op.region of the ops now */
	int bad;		/* out of room */
	/* anyreg (krppcu_gen.h) */
	u16 busy;		/* registers no piece may write (the loop counters, R15) */
	int lc[2];		/* the loop counters (R13 R14; anyreg: two of R1-R14) */
	int force;		/* the next dreg() is this register (-1: none) */
	int pend;		/* slot_prep: the delay slot word chosen (its mask emitted), -1: none */
	int in_pair;		/* inside a T pair: no R15 writes */
} gen;

#define RND(n) (krppcu_rnd(G->g) % (u32)(n))
#define D() dreg(G)			/* a destination: R0-R7 (anyreg: any free register) */
#define ANY() ((int)RND(16))		/* any register as a source */
#define BASE() (8 + (int)RND(3))	/* R8, R9, R10 */

static krg_op *put(gen *G, int type, u16 w, int fix, int lab)
{
	krg_prog *p = G->p;
	krg_op *o;
	if (p->nop >= KRG_MAX_OPS - 8) {
		G->bad = 1;
		return &p->op[KRG_MAX_OPS - 1];
	}
	o = &p->op[p->nop++];
	memset(o, 0, sizeof(*o));
	o->type = (u8)type;
	o->w = w;
	o->fix = (u8)fix;
	o->lab = (s16)lab;
	o->anchor = -1;
	o->grp = G->grp;
	o->region = (u8)G->region;
	if (type == KRG_INSN)
		G->left--;
	return o;
}

static krg_op *op(gen *G, u16 w) { return put(G, KRG_INSN, w, FX_NONE, -1); }
static krg_op *opf(gen *G, u16 w, int fix, int lab) { return put(G, KRG_INSN, w, fix, lab); }
static int label_new(gen *G)
{
	if (G->p->nlab >= KRG_MAX_LABELS) {
		G->bad = 1;
		return 0;
	}
	return G->p->nlab++;
}
static void label_at(gen *G, int l) { put(G, KRG_LABEL, 0, FX_NONE, l)->grp = 0; }
static void group(gen *G) { G->grp = G->next_grp++; }
static void fixed(gen *G) { G->grp = 0; }

/* words from op index from to the end; dropping them again (a body too long for an 8-bit branch) */
static int words_since(gen *G, int from)
{
	int i, n = 0;
	for (i = from; i < G->p->nop; i++)
		n += G->p->op[i].type == KRG_INSN;
	return n;
}

static void drop_since(gen *G, int from)
{
	G->left += words_since(G, from);
	G->p->nop = from;
}

/* a body under an 8-bit branch (bt / bf: +-127 words) */
#define BODY_MAX 100

//////////////////////////////////////////////////////////////////////////////
// registers (anyreg: krppcu_gen.h)

/* a destination: R0-R7, or with anyreg any of R0-R14 that is not busy (G->force first) */
u64 krg_dst[16], krg_pairs, krg_pressure;
static int dreg(gen *G)
{
	int r;
	if (!G->k->anyreg)
		return (int)RND(8);
	if (G->force >= 0) {
		r = G->force;
		G->force = -1;
		return r;
	}
	do
		r = (int)RND(15);
	while (G->busy >> r & 1);
	krg_dst[r]++;
	return r;
}

/* anyreg: a free register of R0-R14 not in avoid */
static int freg(gen *G, u32 avoid)
{
	int r;
	avoid |= G->busy;
	do
		r = (int)RND(15);
	while (avoid >> r & 1);
	return r;
}

/* anyreg: a free register (not in avoid) masked into the data window: GBR + 0..0x3FC from its own value, aligned to
   size (shll2 / add Rb,Rb / nothing: no T change); returns it */
static int mbase(gen *G, int size, u32 avoid)
{
	const int b = freg(G, avoid), t = freg(G, avoid | 1u << b);
	op(G, (u16)(0x0012 | t << 8));			/* stc GBR,Rt */
	op(G, (u16)(0x600C | b << 8 | b << 4));		/* extu.b Rb,Rb */
	if (size == 4)
		op(G, (u16)(0x4008 | b << 8));		/* shll2 Rb */
	else if (size == 2)
		op(G, (u16)(0x300C | b << 8 | b << 4));	/* add Rb,Rb */
	op(G, (u16)(0x300C | b << 8 | t << 4));		/* add Rt,Rb */
	return b;
}

/* anyreg: R0 = 0..mask from its own value (and #mask,R0), or #imm when imm >= 0 */
static void r0_small(gen *G, int mask)
{
	if (RND(2))
		op(G, (u16)(0xC900 | (mask & 0xFF)));	/* and #mask,R0 */
	else
		op(G, (u16)(0xE000 | (RND(256) & (u32)mask & 0x7F)));
}

/* anyreg: R15 may be written here (main, no asynchronous interrupts, not inside a T pair) */
static int sp_ok(gen *G)
{
	return G->k->anyreg && G->ctx == 0 && !G->k->irq && !G->in_pair;
}

/* anyreg: after a write of R15: its value used (mov R15,Rx), then R15 the stack top again (mov / shll8 / add on R15
   alone: every byte of the stack top is below 0x80) */
static void sp_after(gen *G)
{
	const u32 v = G->p->stack | (RND(4) == 0 ? 0x20000000u : 0);
	krg_dst[15]++;
	op(G, (u16)(0x6003 | dreg(G) << 8 | 15 << 4));	/* mov R15,Rx */
	op(G, (u16)(0xEF00 | (v >> 24)));		/* mov #b3,R15 */
	op(G, 0x4F18);					/* shll8 R15 */
	op(G, (u16)(0x7F00 | ((v >> 16) & 0xFF)));	/* add #b2,R15 */
	op(G, 0x4F18);
	op(G, (u16)(0x7F00 | ((v >> 8) & 0xFF)));
	op(G, 0x4F18);
	if (v & 0xFF)
		op(G, (u16)(0x7F00 | (v & 0xFF)));
}

//////////////////////////////////////////////////////////////////////////////
// single instructions (any of them may sit in a delay slot)

/* ALU, flags, MAC, system registers: destinations R0-R7 only */
static u16 alu_word(gen *G)
{
	static const u16 nm_dst[] = { 0x300C, 0x300E, 0x300F, 0x3008, 0x300A, 0x300B, 0x2009, 0x200B, 0x200A,
				      0x6003, 0x6007, 0x600B, 0x600A, 0x6008, 0x6009, 0x600C, 0x600D, 0x600E,
				      0x600F, 0x200D, 0x3004 };
	static const u16 nm_flag[] = { 0x2008, 0x3000, 0x3002, 0x3003, 0x3006, 0x3007, 0x200C, 0x2007,
				       0x0007, 0x200F, 0x200E, 0x300D, 0x3005 };
	static const u16 n_dst[] = { 0x4000, 0x4001, 0x4020, 0x4021, 0x4004, 0x4005, 0x4024, 0x4025, 0x4008,
				     0x4009, 0x4018, 0x4019, 0x4028, 0x4029, 0x4010, 0x0029, 0x000A, 0x001A,
				     0x0002, 0x0012, 0x0022, 0x002A };
	static const u16 zero[] = { 0x0009, 0x0018, 0x0008, 0x0028, 0x0019 };
	static const u16 i8r0[] = { 0xC900, 0xCB00, 0xCA00, 0x8800, 0xC800 };
	static const u8 imm_edge[] = { 0x00, 0x01, 0x7F, 0x80, 0xFF, 0xFE, 0x81 };
	const u32 r = RND(100);
	u32 imm = RND(4) == 0 ? imm_edge[RND(sizeof(imm_edge))] : RND(256);

	if (r < 30)
		return (u16)(nm_dst[RND(sizeof(nm_dst) / 2)] | D() << 8 | ANY() << 4);
	if (r < 42)
		return (u16)(nm_flag[RND(sizeof(nm_flag) / 2)] | ANY() << 8 | ANY() << 4);
	if (r < 62)
		return (u16)(n_dst[RND(sizeof(n_dst) / 2)] | D() << 8);
	if (r < 66)
		return (u16)((RND(2) ? 0x4011 : 0x4015) | ANY() << 8);   /* cmp/pz cmp/pl */
	if (r < 70)
		return (u16)((RND(2) ? 0x400A : 0x401A) | ANY() << 8);   /* lds Rm,MACH / MACL */
	if (r < 80)
		return (u16)(0xE000 | D() << 8 | imm);   /* mov #imm */
	if (r < 88)
		return (u16)(0x7000 | D() << 8 | imm);   /* add #imm */
	if (r < 95)
		return (u16)(i8r0[RND(sizeof(i8r0) / 2)] | imm);
	return zero[RND(sizeof(zero) / 2)];
}

/* a memory access with a fixed base (R8, R9, R10, GBR): stays in the data windows whatever the registers hold */
static u16 mem_word(gen *G)
{
	const int b = BASE(), sz = (int)RND(3), d = (int)RND(16);
	switch (RND(7)) {
	case 0: return (u16)(0x6000 | D() << 8 | b << 4 | sz);			/* mov.x @Rb,Rn */
	case 1: return (u16)(0x2000 | b << 8 | ANY() << 4 | sz);		/* mov.x Rm,@Rb */
	case 2: return sz == 2 ? (u16)(0x5000 | D() << 8 | b << 4 | d)		/* mov.l @(d,Rb),Rn */
				: (u16)((sz ? 0x8500 : 0x8400) | b << 4 | d);	/* mov.b/w @(d,Rb),R0 */
	case 3: return sz == 2 ? (u16)(0x1000 | b << 8 | ANY() << 4 | d)	/* mov.l Rm,@(d,Rb) */
				: (u16)((sz ? 0x8100 : 0x8000) | b << 4 | d);	/* mov.b/w R0,@(d,Rb) */
	case 4: return (u16)(0xC400 + (sz << 8) + RND(256));			/* mov.x @(d,GBR),R0 */
	case 5: return (u16)(0xC000 + (sz << 8) + RND(256));			/* mov.x R0,@(d,GBR) */
	default: return (u16)(0x5000 | D() << 8 | b << 4 | d);
	}
}

static u16 single_word(gen *G)
{
	return RND(4) == 0 && G->k->memory ? mem_word(G) : alu_word(G);
}

/* anyreg: a memory access word; the mask of its base register is emitted first (not R0 or a register of avoid) */
static u16 mem_any(gen *G, u32 avoid)
{
	const int sz = (int)RND(3), size = 1 << sz, d = (int)RND(16), kind = (int)RND(7);
	int b;
	switch (kind) {
	case 4: return (u16)(0xC400 + (sz << 8) + RND(256));			/* mov.x @(d,GBR),R0 */
	case 5: return (u16)(0xC000 + (sz << 8) + RND(256));			/* mov.x R0,@(d,GBR) */
	}
	b = mbase(G, size, avoid | 1);
	switch (kind) {
	case 0: return (u16)(0x6000 | D() << 8 | b << 4 | sz);			/* mov.x @Rb,Rn */
	case 1: return (u16)(0x2000 | b << 8 | ANY() << 4 | sz);		/* mov.x Rm,@Rb */
	case 2: return sz == 2 ? (u16)(0x5000 | D() << 8 | b << 4 | d)		/* mov.l @(d,Rb),Rn */
				: (u16)((sz ? 0x8500 : 0x8400) | b << 4 | d);	/* mov.b/w @(d,Rb),R0 */
	case 3: return sz == 2 ? (u16)(0x1000 | b << 8 | ANY() << 4 | d)	/* mov.l Rm,@(d,Rb) */
				: (u16)((sz ? 0x8100 : 0x8000) | b << 4 | d);	/* mov.b/w R0,@(d,Rb) */
	default: return (u16)(0x6000 | D() << 8 | b << 4 | sz);
	}
}

/* anyreg: the delay slot word of the branch that comes next, chosen now: a memory word's mask goes before the
   branch (and before an R0 set-up for jmp / braf: the mask never uses R0). Without anyreg nothing (slot draws). */
static void slot_prep(gen *G)
{
	G->pend = -1;
	if (!G->k->anyreg)
		return;
	G->pend = RND(4) == 0 && G->k->memory ? mem_any(G, 0) : alu_word(G);
}

/* a delay slot: its own group, a nop when shrunk */
static void slot(gen *G)
{
	u16 w;
	if (G->k->anyreg) {
		w = G->pend >= 0 ? (u16)G->pend : 0x0009;
		G->pend = -1;
	} else
		w = single_word(G);
	group(G);
	put(G, KRG_INSN, w, FX_NONE, -1)->slot = 1;
}

//////////////////////////////////////////////////////////////////////////////
// groups

/* anyreg g_mem: the same shapes on masked registers (a pointer is busy while its group uses it) */
static void g_mem_any(gen *G)
{
	const int sz = (int)RND(3), step = 1 << sz;
	int i, n, b;
	group(G);
	switch (RND(6)) {
	case 0:	/* @(R0,Rb) */
		b = mbase(G, step, 1);
		r0_small(G, 0xFC & ~(step - 1));
		if (RND(2))
			op(G, (u16)(0x000C | D() << 8 | b << 4 | sz));
		else
			op(G, (u16)(0x0004 | b << 8 | ANY() << 4 | sz));
		break;
	case 1:	/* and / or / xor / tst.b #imm,@(R0,GBR) */
		r0_small(G, 0x7F);
		for (n = 1 + (int)RND(3); n; n--)
			op(G, (u16)(0xCC00 + (RND(4) << 8) + RND(256)));
		break;
	case 2: {	/* a pointer: post-increment / pre-decrement / plain */
		const int p = mbase(G, step, 0);
		const u16 keep = G->busy;
		G->busy |= (u16)(1u << p);
		for (n = 1 + (int)RND(6), i = 0; i < n; i++)
			switch (RND(4)) {
			case 0: op(G, (u16)(0x6004 | D() << 8 | p << 4 | sz)); break;
			case 1: op(G, (u16)(0x2004 | p << 8 | ANY() << 4 | sz)); break;
			case 2: op(G, (u16)(0x6000 | D() << 8 | p << 4 | sz)); break;
			default: op(G, (u16)(0x2000 | p << 8 | ANY() << 4 | sz)); break;
			}
		switch (RND(4)) {	/* the pointer its own source / destination last (Rn == Rm forms) */
		case 0: op(G, (u16)(0x6004 | p << 8 | p << 4 | sz)); break;	/* mov @Rp+,Rp: the load wins */
		case 1: op(G, (u16)(0x2004 | p << 8 | p << 4 | sz)); break;	/* mov Rp,@-Rp: Rp before */
		case 2: op(G, (u16)(0x6000 | p << 8 | p << 4 | sz)); break;	/* mov @Rp,Rp */
		default: break;
		}
		G->busy = keep;
		break;
	}
	case 3:	/* tas.b @Rb (a fallback) */
		b = mbase(G, 1, 0);
		op(G, (u16)(0x401B | b << 8));
		break;
	default:
		for (n = 1 + (int)RND(4); n; n--) {
			if (sp_ok(G) && RND(12) == 0) {	/* a load into R15 */
				G->force = 15;
				op(G, mem_any(G, 0));
				if (G->force < 0)
					sp_after(G);
				G->force = -1;
			} else
				op(G, mem_any(G, 0));
		}
		break;
	}
}

static void g_mem(gen *G)
{
	const int sz = (int)RND(3), step = 1 << sz;
	int i, n;
	if (G->k->anyreg) {
		g_mem_any(G);
		return;
	}
	group(G);
	switch (RND(6)) {
	case 0:	/* @(R0,Rb) */
		op(G, (u16)(0xE000 | ((RND(256) & ~(u32)(step - 1)) & 0xFF)));
		if (RND(2))
			op(G, (u16)(0x000C | D() << 8 | BASE() << 4 | sz));
		else
			op(G, (u16)(0x0004 | BASE() << 8 | ANY() << 4 | sz));
		break;
	case 1:	/* and / or / xor / tst.b #imm,@(R0,GBR) */
		op(G, (u16)(0xE000 | RND(128)));
		for (n = 1 + (int)RND(3); n; n--)
			op(G, (u16)(0xCC00 + (RND(4) << 8) + RND(256)));
		break;
	case 2: {	/* R11 / R12 from a base, then post-increment / pre-decrement / plain */
		const int p = 11 + (int)RND(2);
		op(G, (u16)(0x6003 | p << 8 | BASE() << 4));
		if (RND(2))
			op(G, (u16)(0x7000 | p << 8 | ((RND(32) * 4 - 64) & 0xFF)));
		for (n = 1 + (int)RND(6), i = 0; i < n; i++)
			switch (RND(4)) {
			case 0: op(G, (u16)(0x6004 | D() << 8 | p << 4 | sz)); break;
			case 1: op(G, (u16)(0x2004 | p << 8 | ANY() << 4 | sz)); break;
			case 2: op(G, (u16)(0x6000 | D() << 8 | p << 4 | sz)); break;
			default: op(G, (u16)(0x2000 | p << 8 | ANY() << 4 | sz)); break;
			}
		break;
	}
	case 3:	/* tas.b @Rb (a fallback) */
		op(G, (u16)(0x401B | BASE() << 8));
		break;
	default:
		for (n = 1 + (int)RND(4); n; n--)
			op(G, mem_word(G));
		break;
	}
}

/* mac.l / mac.w over two pointers (or one twice), with clrmac and the S bit now and then */
static void g_mac(gen *G)
{
	const int w = (int)RND(2), same = RND(5) == 0;
	int n, pm = 11, pn = 12;
	const u16 keep = G->busy;
	group(G);
	if (G->k->anyreg) {	/* two masked pointers (or one), busy while the group uses them; R0 is set below */
		pm = mbase(G, w ? 2 : 4, 1);
		G->busy |= (u16)(1u << pm);
		pn = same ? pm : mbase(G, w ? 2 : 4, 1);
		G->busy |= (u16)(1u << pn);
	} else {
		op(G, (u16)(0x6B03 | BASE() << 4));	/* mov Rb,R11 */
		op(G, (u16)(0x6C03 | BASE() << 4));	/* mov Rb,R12 */
	}
	if (RND(2))
		op(G, 0x0028);				/* clrmac */
	if (RND(3) == 0) {				/* S on or off: stc SR,R0; or #2 / and #0xFD; ldc R0,SR */
		op(G, 0x0002);
		op(G, RND(2) ? 0xCB02 : 0xC9FD);
		op(G, 0x400E);
	}
	if (!G->k->anyreg)
		pn = same ? 11 : 12;
	for (n = 1 + (int)RND(6); n; n--)
		op(G, (u16)((w ? 0x400F : 0x000F) | pn << 8 | pm << 4));	/* mac @Rm+,@Rn+ */
	G->busy = keep;
	op(G, (u16)(0x001A | D() << 8));		/* sts MACL */
	if (RND(2))
		op(G, (u16)(0x000A | D() << 8));	/* sts MACH */
}

/* div0u / div0s, then div1 steps with rotcl (the 32-bit division of the SH-2 manual), or a multiply */
static void g_div(gen *G)
{
	int rm = D(), rn = D(), rq = D(), n;
	group(G);
	if (RND(3) == 0) {
		static const u16 mul[] = { 0x0007, 0x200F, 0x200E, 0x300D, 0x3005 };
		op(G, (u16)(mul[RND(5)] | ANY() << 8 | ANY() << 4));
		op(G, (u16)(0x001A | D() << 8));
		if (RND(2))
			op(G, (u16)(0x000A | D() << 8));
		return;
	}
	while (rn == rm)
		rn = D();
	while (rq == rn || rq == rm)
		rq = D();
	op(G, RND(2) ? 0x0019 : (u16)(0x2007 | rn << 8 | rm << 4));
	for (n = RND(3) ? 1 + (int)RND(8) : 32; n; n--) {
		op(G, (u16)(0x4024 | rq << 8));		/* rotcl Rq */
		op(G, (u16)(0x3004 | rn << 8 | rm << 4));	/* div1 Rm,Rn */
	}
	if (RND(2))
		op(G, (u16)(0x4024 | rq << 8));
}

/* SR through R0 (ldc Rm,SR ends a block): T or S changed, M / Q / I kept */
static void g_sr(gen *G)
{
	static const u16 imm[] = { 0xCA01, 0xCB02, 0xC9FD, 0xCB01, 0xC9FE };
	group(G);
	op(G, 0x0002);
	op(G, imm[RND(5)]);
	op(G, 0x400E);
}

/* push and pop through R15 (balanced): system registers, MACH / MACL, data registers; ldc.l @R15+,SR ends a block */
static void g_stack(gen *G)
{
	/* push, pop pairs that give the register its own value back, or move a value between the free ones */
	static const u16 push_same[][2] = {
		{ 0x4F13, 0x4F17 },	/* stc.l GBR,@-R15  ldc.l @R15+,GBR */
		{ 0x4F23, 0x4F27 },	/* stc.l VBR        ldc.l @R15+,VBR */
		{ 0x4F03, 0x4F07 },	/* stc.l SR         ldc.l @R15+,SR */
		{ 0x4F22, 0x4F26 },	/* sts.l PR         lds.l @R15+,PR */
	};
	static const u16 push_free[] = { 0x4F02, 0x4F12 };	/* sts.l MACH / MACL,@-R15 */
	static const u16 pop_free[] = { 0x4F06, 0x4F16 };	/* lds.l @R15+,MACH / MACL */
	int n;
	group(G);
	if (RND(2)) {
		const int i = (int)RND(4);
		op(G, push_same[i][0]);
		for (n = (int)RND(3); n; n--)
			op(G, alu_word(G));
		op(G, push_same[i][1]);
		return;
	}
	op(G, RND(3) ? push_free[RND(2)] : (u16)(0x2F06 | ANY() << 4));	/* or mov.l Rm,@-R15 */
	for (n = (int)RND(3); n; n--)
		op(G, alu_word(G));
	op(G, RND(3) ? pop_free[RND(2)] : (u16)(0x60F6 | D() << 8));	/* or mov.l @R15+,Rn */
}

/* reads relative to PC: mova, mov.w / mov.l @(d,PC) (the program's own words and what follows it) */
static void g_literal(gen *G)
{
	group(G);
	switch (RND(3)) {
	case 0: op(G, (u16)(0xC700 | RND(256))); break;
	case 1: op(G, (u16)(0x9000 | D() << 8 | RND(256))); break;
	default: op(G, (u16)(0xD000 | D() << 8 | RND(256))); break;
	}
}

/* R0 = the address of label l (another mirror when aux): mov #b3,R0; shll8; or #b2; shll8; or #b1; shll8; or #b0 */
static void addr_r0(gen *G, int l, u32 aux)
{
	opf(G, 0xE000, FX_ABS3, l)->aux = aux;
	op(G, 0x4018);
	opf(G, 0xCB00, FX_ABS2, l)->aux = aux;
	op(G, 0x4018);
	opf(G, 0xCB00, FX_ABS1, l)->aux = aux;
	op(G, 0x4018);
	opf(G, 0xCB00, FX_ABS0, l)->aux = aux;
}

/* R0 = label l - (the address of the braf / bsrf that follows + 4): mov #hi,R0; shll8 R0; or #lo,R0; then that label */
static int rel_r0(gen *G, int l)
{
	const int a = label_new(G);
	opf(G, 0xE000, FX_RELH, l)->anchor = (s16)a;
	op(G, 0x4018);
	opf(G, 0xCB00, FX_RELL, l)->anchor = (s16)a;
	label_at(G, a);
	return a;
}

static u32 mirror_aux(gen *G)
{
	return G->k->mirrors && RND(4) == 0 ? 0x20000000u : 0;
}

static void pieces(gen *G, int n);

static void g_cond(gen *G)
{
	static const u16 br[4] = { 0x8900, 0x8B00, 0x8D00, 0x8F00 };	/* bt bf bt/s bf/s */
	const int k = (int)RND(4), l = label_new(G);
	if (RND(2)) {		/* a compare right before (else T as the code before left it) */
		group(G);
		op(G, (u16)((0x3000 + (RND(4) == 0 ? 0 : RND(2) ? 6 : 3)) | ANY() << 8 | ANY() << 4));
	}
	group(G);
	if (k >= 2)
		slot_prep(G);
	opf(G, br[k], FX_D8, l);
	if (k >= 2)
		slot(G);
	{
		const int from = G->p->nop;
		G->depth++;
		pieces(G, 1 + (int)RND(4));
		G->depth--;
		if (words_since(G, from) > BODY_MAX)
			drop_since(G, from);
	}
	label_at(G, l);
}

/* forward over dead code: bra, jmp @R0 (absolute address), braf R0 (offset) */
static void g_jump(gen *G)
{
	const int l = label_new(G), how = (int)RND(3);
	int n;
	group(G);
	slot_prep(G);	/* anyreg: before R0 is set */
	if (how == 0)
		opf(G, 0xA000, FX_D12, l);
	else if (how == 1) {
		addr_r0(G, l, mirror_aux(G));
		op(G, 0x402B);
	} else {
		rel_r0(G, l);
		op(G, 0x0023);
	}
	slot(G);
	group(G);
	for (n = (int)RND(4); n; n--)	/* dead: never run */
		op(G, single_word(G));
	label_at(G, l);
}

static void g_call(gen *G)
{
	const int lo = G->ctx == 0 ? 0 : G->sub + 1;
	int s, how = (int)RND(3);
	if (lo >= G->nsubs)
		return;
	s = G->sub_lab[lo + (int)RND(G->nsubs - lo)];
	group(G);
	slot_prep(G);
	if (how == 0)
		opf(G, 0xB000, FX_D12, s);
	else if (how == 1) {
		addr_r0(G, s, mirror_aux(G));
		op(G, 0x400B);
	} else {
		rel_r0(G, s);
		op(G, 0x0003);
	}
	slot(G);
}

/* loops on R13 (outer) / R14 (inner): dt + bf, bf/s, bt + bra, add #-1 + cmp/pl + bt; the pure count loop krppc
   runs in closed form (dt; bf to itself, or bf/s with a nop) with counts up to 2^32 */
static void g_loop(gen *G)
{
	const int rc = G->lc[G->loops], top = label_new(G), kind = (int)RND(6);
	u32 body = 1 + RND(4);
	group(G);
	{
		const u32 my = G->grp;
		if (kind == 5) {	/* count loop */
			const int nops = (int)RND(3), ds = (int)RND(2);
			op(G, (u16)(0xE000 | rc << 8 | RND(128)));
			if (RND(2))
				op(G, (u16)(0x4018 | rc << 8));	/* shll8: up to 32512 rounds */
			label_at(G, top);
			G->grp = my;
			for (body = 0; body < (u32)nops; body++)
				op(G, 0x0009);
			op(G, (u16)(0x4010 | rc << 8));
			opf(G, ds ? 0x8F00 : 0x8B00, FX_D8, top);
			if (ds)
				put(G, KRG_INSN, 0x0009, FX_NONE, -1)->slot = 0;
			return;
		}
		op(G, (u16)(0xE000 | rc << 8 | (1 + RND(10))));
		label_at(G, top);
		{
			const int from = G->p->nop;
			G->loops++;
			G->depth++;
			pieces(G, (int)body);
			G->depth--;
			G->loops--;
			if (words_since(G, from) > BODY_MAX)
				drop_since(G, from);
		}
		G->grp = my;
		switch (kind) {
		case 0:
			op(G, (u16)(0x4010 | rc << 8));
			opf(G, 0x8B00, FX_D8, top);
			break;
		case 1:
			slot_prep(G);
			op(G, (u16)(0x4010 | rc << 8));
			opf(G, 0x8F00, FX_D8, top);
			slot(G);
			break;
		case 2: {
			const int out = label_new(G);
			slot_prep(G);
			op(G, (u16)(0x4010 | rc << 8));
			opf(G, 0x8900, FX_D8, out);
			opf(G, 0xA000, FX_D12, top);
			slot(G);
			label_at(G, out);
			break;
		}
		case 3: {
			const int out = label_new(G);
			slot_prep(G);
			op(G, (u16)(0x4010 | rc << 8));
			opf(G, 0x8D00, FX_D8, out);	/* bt/s out */
			slot(G);
			G->grp = my;
			slot_prep(G);
			opf(G, 0xA000, FX_D12, top);
			slot(G);
			label_at(G, out);
			break;
		}
		default:
			op(G, (u16)(0x70FF | rc << 8));	/* add #-1,Rc */
			op(G, (u16)(0x4015 | rc << 8));	/* cmp/pl Rc */
			opf(G, 0x8900, FX_D8, top);
			break;
		}
	}
}

static void g_trapa(gen *G)
{
	if (!G->nhand)
		return;
	group(G);
	op(G, (u16)(0xC300 | (KRG_TRAPA0 + RND(G->nhand))));
}

static void g_illegal(gen *G)
{
	u16 w;
	if (!G->nhand)
		return;
	do
		w = (u16)krppcu_rnd(G->g);
	while (krppcu_kind[w] != KRK_undecoded);
	group(G);
	op(G, w);
}

/* the self-modifying store (knob smc, off): a word of the program ahead, through mova + R11 */
static void g_smc(gen *G)
{
	group(G);
	op(G, (u16)(0xC700 | RND(16)));		/* mova @(d,PC),R0 */
	op(G, 0x6B03);				/* mov R0,R11 */
	op(G, (u16)(0x2B01 | D() << 4));	/* mov.w Rm,@R11 */
}

/* an input-capture write (H9): mov #1,R0; shll8 R0; [or #0x80,R0: MINIT]; shll16 R0; mov.w R0,@R0 */
static void g_ic(gen *G)
{
	const int m = G->k->ic == 3 ? (int)RND(2) : G->k->ic == 2;
	group(G);
	op(G, 0xE001);
	op(G, 0x4018);
	if (m)
		op(G, 0xCB80);
	op(G, 0x4028);
	op(G, 0x2001);
}

/* FRT registers through R11 = 0xFFFFFE10: mov #-2,R11; shll8 R11; add #0x10,R11; then reads of FTCSR, FRC, OCRA,
   TCR / TOCR and writes of FTCSR (flags cleared), FRC, OCRA (each runs FRTExec at the cycle of the access) */
static void g_frt(gen *G)
{
	static const u8 rd[] = { 1, 2, 3, 2, 3, 4, 5, 6, 7 };
	int n;
	group(G);
	op(G, 0xEBFE);
	op(G, 0x4B18);
	op(G, 0x7B10);
	for (n = 1 + (int)RND(3); n; n--)
		switch (RND(8)) {
		case 0:	/* FTCSR = 0: the flags cleared */
			op(G, 0xE000);
			op(G, 0x80B1);
			break;
		case 1:	/* FRC high or low byte */
			op(G, (u16)(0xE000 | RND(256)));
			op(G, (u16)(0x80B2 + RND(2)));
			break;
		case 2:	/* OCRA (TOCR selects A) high or low byte */
			op(G, (u16)(0xE000 | RND(256)));
			op(G, (u16)(0x80B4 + RND(2)));
			break;
		case 3:	/* FRC as a word */
			op(G, 0x85B1);
			break;
		default:
			op(G, (u16)(0x84B0 | rd[RND(sizeof(rd))]));
			break;
		}
}

//////////////////////////////////////////////////////////////////////////////
// anyreg pieces (C0.6): GBR rebase, fallbacks, pressure runs, T pairs

/* GBR another window centre (High / Low Work RAM, a mirror): built in a free register, ldc Rt,GBR */
static void g_gbr(gen *G)
{
	static const u8 c[5][2] = { { 0x06, 0x0F }, { 0x26, 0x0F }, { 0x06, 0x1F }, { 0x00, 0x2F }, { 0x20, 0x2F } };
	const int t = freg(G, 0), i = (int)RND(5);
	group(G);
	if (c[i][0]) {
		op(G, (u16)(0xE000 | t << 8 | c[i][0]));	/* mov #hi,Rt */
		op(G, (u16)(0x4018 | t << 8));			/* shll8 Rt */
		op(G, (u16)(0x7000 | t << 8 | c[i][1]));	/* add #lo,Rt */
	} else
		op(G, (u16)(0xE000 | t << 8 | c[i][1]));
	op(G, (u16)(0x4028 | t << 8));				/* shll16 Rt */
	op(G, (u16)(0x401E | t << 8));				/* ldc Rt,GBR */
	if (RND(2))
		op(G, (u16)(0x0012 | D() << 8));		/* stc GBR,Rx */
}

/* one fallback instruction (left to its handler by krppc), its set-up in the same group */
static void fallback_ops(gen *G)
{
	switch (RND(7)) {
	case 0: op(G, (u16)(0x300F | D() << 8 | ANY() << 4)); break;		/* addv */
	case 1: op(G, (u16)(0x300B | D() << 8 | ANY() << 4)); break;		/* subv */
	case 2: op(G, (u16)(0x200C | ANY() << 8 | ANY() << 4)); break;		/* cmp/str */
	case 3: op(G, (u16)(0x401B | mbase(G, 1, 0) << 8)); break;		/* tas.b @Rb */
	case 4:									/* and / or / xor / tst.b */
		r0_small(G, 0x7F);
		op(G, (u16)(0xCC00 + (RND(4) << 8) + RND(256)));
		break;
	case 5:									/* T flipped through R0: ldc ends a block */
		op(G, 0x0002);
		op(G, RND(2) ? 0xCA01 : RND(2) ? 0xCB01 : 0xC9FE);
		op(G, 0x400E);
		break;
	default:								/* ldc.l @R15+,SR of the pushed SR */
		op(G, 0x4F03);
		op(G, RND(2) ? 0x0018 : 0x0008);
		op(G, 0x4F07);
		break;
	}
}

static void g_fallback(gen *G)
{
	group(G);
	fallback_ops(G);
}

/* every free register written from the one before it (a chain: each value is read later), MACH / MACL / PR (main) /
   GBR set from them and read back, fallbacks, masked accesses and an R15 write in between, then every register read
   into the next in the reverse order: all GPRs, GBR, MACH, MACL (and PR in main) live in one straight run */
static void g_pressure(gen *G)
{
	static const u16 two[] = { 0x300C, 0x200A, 0x200B, 0x3008, 0x2009, 0x6003, 0x300E, 0x600B, 0x6007, 0x200D };
	int reg[16], n = 0, i, j, t;
	const int pr = G->ctx == 0;
	krg_pressure++;
	for (i = 0; i < 15; i++)
		if (!(G->busy >> i & 1))
			reg[n++] = i;
	for (i = n - 1; i > 0; i--) {
		j = (int)RND(i + 1);
		t = reg[i]; reg[i] = reg[j]; reg[j] = t;
	}
	group(G);
	op(G, (u16)(0x400A | reg[0] << 8));			/* lds Rx,MACH */
	op(G, (u16)(0x401A | reg[1 % n] << 8));			/* lds Ry,MACL */
	if (pr)
		op(G, (u16)(0x402A | reg[2 % n] << 8));		/* lds Rz,PR */
	if (RND(2))
		g_gbr(G);
	for (i = 0; i < n; i++) {
		group(G);
		op(G, (u16)(two[RND(sizeof(two) / 2)] | reg[i] << 8 | reg[(i + n - 1) % n] << 4));
		krg_dst[reg[i]]++;
		if (G->k->fallbacks && RND(5) == 0)
			g_fallback(G);
		if (G->k->memory && RND(5) == 0) {
			group(G);
			op(G, mem_any(G, 0));
		}
		if (sp_ok(G) && RND(16) == 0) {
			group(G);
			G->force = 15;
			op(G, (u16)(two[RND(sizeof(two) / 2)] | 15 << 8 | reg[i] << 4));
			G->force = -1;
			sp_after(G);
		}
	}
	group(G);
	op(G, (u16)(0x000A | reg[(int)RND(n)] << 8));		/* sts MACH,Rx */
	op(G, (u16)(0x001A | reg[(int)RND(n)] << 8));		/* sts MACL,Rx */
	op(G, (u16)(0x0012 | reg[(int)RND(n)] << 8));		/* stc GBR,Rx */
	if (pr)
		op(G, (u16)(0x002A | reg[(int)RND(n)] << 8));	/* sts PR,Rx */
	for (i = n - 1; i > 0; i--) {
		group(G);
		op(G, (u16)(two[RND(sizeof(two) / 2)] | reg[i - 1] << 8 | reg[i] << 4));
	}
	if (RND(2)) {
		group(G);
		op(G, (u16)(0x6003 | reg[(int)RND(n)] << 8 | 15 << 4));	/* mov R15,Rx */
	}
}

/* a T producer (its set-up in the group too) */
static void t_produce(gen *G)
{
	static const u16 cmp[5] = { 0x3000, 0x3002, 0x3003, 0x3006, 0x3007 };
	static const u16 sh[8] = { 0x4000, 0x4001, 0x4020, 0x4021, 0x4004, 0x4005, 0x4024, 0x4025 };
	static const u16 cy[3] = { 0x300E, 0x300A, 0x600A };
	switch (RND(12)) {
	case 0: op(G, (u16)(cmp[RND(5)] | ANY() << 8 | ANY() << 4)); break;
	case 1: op(G, (u16)(0x2008 | ANY() << 8 | ANY() << 4)); break;			/* tst */
	case 2: op(G, (u16)((RND(2) ? 0x8800 : 0xC800) | RND(256))); break;		/* cmp/eq / tst #imm,R0 */
	case 3: op(G, (u16)((RND(2) ? 0x4011 : 0x4015) | ANY() << 8)); break;		/* cmp/pz cmp/pl */
	case 4: op(G, (u16)(0x4010 | D() << 8)); break;					/* dt */
	case 5: op(G, (u16)(sh[RND(8)] | D() << 8)); break;				/* shifts, rotates */
	case 6: op(G, (u16)(cy[RND(3)] | D() << 8 | ANY() << 4)); break;		/* addc subc negc */
	case 7: op(G, RND(2) ? (u16)(0x2007 | ANY() << 8 | ANY() << 4) : 0x0019); break;	/* div0s div0u */
	case 8: op(G, RND(2) ? 0x0018 : 0x0008); break;					/* sett clrt */
	case 9: case 10: fallback_ops(G); break;					/* addv ... ldc SR */
	default:									/* the pushed T comes back */
		op(G, 0x4F03);								/* stc.l SR,@-R15 */
		op(G, RND(2) ? 0x0018 : 0x0008);
		op(G, 0x4F07);								/* ldc.l @R15+,SR */
		break;
	}
}

/* T produced, then something between (nothing, a call of C, a block end, a fallback that keeps T, SR moves, trapa
   and rte), then consumed (bt / bf with and without a slot, movt, addc / subc / negc, rotcl / rotcr, div1, stc SR,
   the pushed SR popped into a register). One group. */
static void g_tpair(gen *G)
{
	int t, l;
	group(G);
	G->in_pair = 1;
	krg_pairs++;
	t_produce(G);
	switch (RND(9)) {
	case 0: break;
	case 1:	/* C: BIOS ROM */
		t = freg(G, 0);
		op(G, (u16)(0xE000 | t << 8 | (RND(32) * 4)));		/* mov #a,Rt */
		op(G, (u16)(0x6002 | D() << 8 | t << 4));		/* mov.l @Rt,Rx */
		break;
	case 2:	/* C: the FRC (a read latches its low byte; FRTExec at the access) or SAR0 */
		t = freg(G, 0);
		if (RND(2)) {
			op(G, (u16)(0xE0FE | t << 8));			/* mov #-2,Rt */
			op(G, (u16)(0x4018 | t << 8));			/* shll8 */
			op(G, (u16)(0x7012 | t << 8));			/* add #0x12,Rt: FRC high */
			op(G, (u16)(0x6000 | D() << 8 | t << 4));	/* mov.b @Rt,Rx */
		} else {
			op(G, (u16)(0xE080 | t << 8));			/* mov #-128,Rt: SAR0 */
			op(G, (u16)(0x6002 | D() << 8 | t << 4));
		}
		break;
	case 3:	/* C: an odd word access in a window */
		t = mbase(G, 1, 0);
		op(G, (u16)(0x7001 | t << 8));				/* add #1,Rt */
		op(G, (u16)(0x6001 | D() << 8 | t << 4));		/* mov.w @Rt,Rx */
		break;
	case 4:	/* a block end (bra, a nop slot) */
		l = label_new(G);
		opf(G, 0xA000, FX_D12, l);
		put(G, KRG_INSN, 0x0009, FX_NONE, -1);
		label_at(G, l);
		break;
	case 5:	/* a fallback that keeps T */
		r0_small(G, 0x7F);
		op(G, (u16)(0xCD00 + (RND(3) << 8) + RND(256)));	/* and / xor / or.b #imm,@(R0,GBR) */
		break;
	case 6:	/* SR through a register (ldc ends a block) */
		t = freg(G, 0);
		op(G, (u16)(0x0002 | t << 8));
		op(G, (u16)(0x400E | t << 8));
		break;
	case 7:	/* SR through the stack */
		op(G, 0x4F03);
		op(G, 0x4F07);
		break;
	default:	/* trapa: the handler, then rte gives SR (T) back */
		if (G->nhand && G->ctx != 3)
			op(G, (u16)(0xC300 | (KRG_TRAPA0 + RND(G->nhand))));
		break;
	}
	switch (RND(9)) {
	case 0: case 1: {	/* bt / bf / bt/s / bf/s over a few words */
		static const u16 br[4] = { 0x8900, 0x8B00, 0x8D00, 0x8F00 };
		const int k = (int)RND(4);
		int n;
		l = label_new(G);
		if (k >= 2)
			slot_prep(G);
		opf(G, br[k], FX_D8, l);
		if (k >= 2) {
			const u32 g = G->grp;
			slot(G);
			G->grp = g;
		}
		for (n = 1 + (int)RND(3); n; n--)
			op(G, alu_word(G));
		label_at(G, l);
		break;
	}
	case 2: op(G, (u16)(0x0029 | D() << 8)); break;					/* movt */
	case 3: op(G, (u16)((RND(3) == 0 ? 0x600A : RND(2) ? 0x300E : 0x300A) | D() << 8 | ANY() << 4)); break;
	case 4: op(G, (u16)((RND(2) ? 0x4024 : 0x4025) | D() << 8)); break;		/* rotcl rotcr */
	case 5: op(G, (u16)(0x3004 | D() << 8 | ANY() << 4)); break;			/* div1 */
	case 6: op(G, (u16)(0x0002 | D() << 8)); break;					/* stc SR,Rn */
	default:
		op(G, 0x4F03);								/* stc.l SR,@-R15 */
		op(G, (u16)(0x60F6 | D() << 8));					/* mov.l @R15+,Rn */
		break;
	}
	G->in_pair = 0;
}

/* H14: the test device (krppcu_loop.h) raises an interrupt from inside a block: by a store, a load, an NMI, a store in
   a delay slot, a store right before an instruction that sets doNotInterrupt, or before a sleep */
static void g_devirq(gen *G)
{
	static const u16 br[5] = { 0x8D00, 0x8F00, 0xA000, 0x8D00, 0x8F00 };
	static const u16 dni[6] = { 0x0012, 0x000A, 0x001A, 0x0002, 0x0022, 0x002A };	/* stc GBR/SR/VBR, sts MACH/MACL/PR */
	const int t = freg(G, 0), x = freg(G, 1u << t), lvl = 1 + (int)RND(15);
	int l, n;
	u32 my;
	group(G);
	my = G->grp;
	op(G, (u16)(0xE021 | t << 8));			/* mov #0x21,Rt */
	op(G, (u16)(0x4028 | t << 8));			/* shll16 */
	op(G, (u16)(0x4018 | t << 8));			/* shll8: KL_DEV */
	op(G, (u16)(0xE000 | x << 8 | lvl));		/* mov #level,Rx */
	switch (RND(8)) {
	case 0: case 1: case 2:
		op(G, (u16)(0x1004 | t << 8 | x << 4));		/* mov.l Rx,@(KL_DEV_IRL,Rt) */
		break;
	case 3: case 4:
		op(G, (u16)(0x7040 | t << 8));			/* add #KL_DEV_RIRL,Rt */
		op(G, (u16)(0x5000 | x << 8 | t << 4 | lvl));	/* mov.l @(4 * level,Rt),Rx */
		break;
	case 5:
		if (G->ctx == 3)	/* an NMI has no mask: never in a handler (it would nest without end) */
			break;
		op(G, (u16)(0x1006 | t << 8 | x << 4));		/* mov.l Rx,@(KL_DEV_NMI,Rt) */
		break;
	case 6:
		l = label_new(G);
		n = (int)RND(5);
		opf(G, br[n], n == 2 ? FX_D12 : FX_D8, l);
		op(G, (u16)(0x1004 | t << 8 | x << 4))->slot = 1;
		for (n = (int)RND(4); n; n--)
			op(G, alu_word(G));
		label_at(G, l);
		G->grp = my;
		break;
	default:
		op(G, (u16)(0x1004 | t << 8 | x << 4));
		if (RND(6) == 0)
			op(G, 0x001B);				/* sleep: ends when the interrupt is taken */
		else
			for (n = 1 + (int)RND(3); n; n--)
				op(G, (u16)(dni[RND(6)] | D() << 8));
		break;
	}
}

static void piece(gen *G)
{
	const krg_knobs *k = G->k;
	const int flow = !k->straight && G->depth < 3;
	const int w_loop = flow && G->ctx == 0 && G->loops < 2 ? k->loops : 0;
	const int w_call = flow && (G->ctx == 0 || G->ctx == 2) ? k->calls : 0;
	const int w_br = flow ? k->branches : 0;
	const int w_trap = flow && G->ctx != 3 ? k->trapa : 0;
	const int w_ill = flow && G->ctx != 3 ? k->illegal : 0;
	const int w_ic = k->ic ? 2 : 0, w_frt = k->frt ? 4 : 0;
	/* the C0.6 pieces need anyreg (masked addresses, free registers) */
	const int w_pres = k->anyreg ? k->pressure : 0, w_pair = k->anyreg ? k->tpairs : 0;
	const int w_fb = k->anyreg ? k->fallbacks : 0, w_gbr = k->anyreg ? 2 : 0;
	const int w_dev = k->anyreg && k->irq ? k->devirq : 0;
	const int total = 40 + k->memory + 2 * k->macdiv + k->srops + k->literals + w_loop + w_call + 2 * w_br +
			  w_trap + w_ill + w_ic + w_frt + (k->smc ? 2 : 0) + w_pres + w_pair + w_fb + w_gbr + w_dev;
	int r = (int)RND(total);

	if ((r -= 40) < 0) {
		group(G);
		if (sp_ok(G) && RND(12) == 0) {		/* anyreg: R15 a destination (main) */
			G->force = 15;
			op(G, alu_word(G));
			if (G->force < 0)
				sp_after(G);
			G->force = -1;
		} else
			op(G, alu_word(G));
	} else if ((r -= w_pres) < 0)
		g_pressure(G);
	else if ((r -= w_pair) < 0)
		g_tpair(G);
	else if ((r -= w_fb) < 0)
		g_fallback(G);
	else if ((r -= w_gbr) < 0)
		g_gbr(G);
	else if ((r -= w_dev) < 0)
		g_devirq(G);
	else if ((r -= k->memory) < 0)
		g_mem(G);
	else if ((r -= k->macdiv) < 0)
		g_mac(G);
	else if ((r -= k->macdiv) < 0)
		g_div(G);
	else if ((r -= k->srops) < 0)
		RND(2) ? g_sr(G) : g_stack(G);
	else if ((r -= k->literals) < 0)
		g_literal(G);
	else if ((r -= w_loop) < 0)
		g_loop(G);
	else if ((r -= w_call) < 0)
		g_call(G);
	else if ((r -= w_br) < 0)
		g_cond(G);
	else if ((r -= w_br) < 0)
		g_jump(G);
	else if ((r -= w_trap) < 0)
		g_trapa(G);
	else if ((r -= w_ill) < 0)
		g_illegal(G);
	else if ((r -= w_ic) < 0)
		g_ic(G);
	else if ((r -= w_frt) < 0)
		g_frt(G);
	else
		g_smc(G);
}

static void pieces(gen *G, int n)
{
	while (n-- > 0 && G->left > 0 && !G->bad)
		piece(G);
}

//////////////////////////////////////////////////////////////////////////////

void krg_default(krg_knobs *k)
{
	memset(k, 0, sizeof(*k));
	k->max_ops = 200;
	k->subs = 4;
	k->loops = 6;
	k->calls = 5;
	k->branches = 6;
	k->memory = 22;
	k->macdiv = 3;
	k->srops = 4;
	k->literals = 2;
	k->trapa = 1;
	k->illegal = 0;
	k->mirrors = 1;
	k->smc = 0;
	k->code_area = -1;
}

static const struct { u32 lo, hi; } region[3] = {
	{ 0x00003000u, 0x00005000u },	/* BIOS ROM */
	{ 0x00203000u, 0x00205000u },	/* Low Work RAM */
	{ 0x06003000u, 0x06005000u },	/* High Work RAM: the code window of krppcu.h */
};

static int area_of(u32 a)
{
	const u32 hi = (a >> 20) & 0x1FF;
	return hi == 0x000 ? KRBLK_AREA_BIOS : hi == 0x002 ? KRBLK_AREA_LWRAM : KRBLK_AREA_HWRAM;
}

static int has_vector(const krg_prog *p, int v)
{
	int i;
	if (v < 0)
		return 1;
	for (i = 0; i < p->nvec; i++)
		if (p->vec[i] == v)
			return 1;
	return 0;
}

int krg_assemble(krg_prog *p)
{
	int i, n = 0;
	u32 a = p->org;
	const int ar = area_of(p->org);
	static u8 placed[KRG_MAX_LABELS];

	memset(placed, 0, sizeof(placed));

	for (i = 0; i < p->nop; i++) {
		const krg_op *o = &p->op[i];
		if (o->type == KRG_LABEL) {
			p->lab_addr[o->lab] = a;
			placed[o->lab] = 1;
		}
		else
			a += 2;
	}
	n = (int)((a - p->org) / 2);
	if (n > KRG_MAX_WORDS || ((p->org & 0x1FFFFFFF) & 0xFFFFF) + 2u * (u32)n > (region[ar].hi & 0xFFFFF))
		return -1;
	a = p->org;
	n = 0;
	for (i = 0; i < p->nop; i++) {
		const krg_op *o = &p->op[i];
		u16 w = o->w;
		if (o->type == KRG_LABEL)
			continue;
		if (o->fix && (!placed[o->lab] || (o->anchor >= 0 && !placed[o->anchor])))
			return -1;	/* its target went with a shrink */
		if (o->fix) {
			const u32 t = p->lab_addr[o->lab];
			const s32 d = (s32)(t - (a + 4)) / 2;
			const u32 x = t ^ o->aux;
			s32 rel;
			switch (o->fix) {
			case FX_D8:
				if (d < -128 || d > 127)
					return -1;
				w |= (u16)(d & 0xFF);
				break;
			case FX_D12:
				if (d < -2048 || d > 2047)
					return -1;
				w |= (u16)(d & 0xFFF);
				break;
			case FX_ABS3:
				if ((x >> 24) > 0x7F)
					return -1;
				w |= (u16)(x >> 24);
				break;
			case FX_ABS2: w |= (u16)((x >> 16) & 0xFF); break;
			case FX_ABS1: w |= (u16)((x >> 8) & 0xFF); break;
			case FX_ABS0: w |= (u16)(x & 0xFF); break;
			case FX_RELH:
			case FX_RELL:
				rel = (s32)(t - (p->lab_addr[o->anchor] + 4));
				if (rel < -32768 || rel > 32767)
					return -1;
				w |= (u16)(o->fix == FX_RELH ? (rel >> 8) & 0xFF : rel & 0xFF);
				break;
			}
		}
		if (w == 0xAFFE && !o->fixed)
			w = 0x0009;	/* a generated bra to itself would be SH2InfiniteLoop: only main's end is one */
		if (!has_vector(p, krppcu_kind[w] == KRK_trapa ? (w & 0xFF) : krppcu_kind[w] == KRK_undecoded ? 4 : -1))
			return -1;	/* an exception with no handler left (a shrink took it) */
		p->w[n++] = w;
		a += 2;
	}
	for (i = 0; i < p->nvec; i++)
		if (!placed[p->vec_lab[i]])
			return -1;
	p->nw = n;
	return 0;
}

int krg_generate(krg_prog *p, uint32_t seed, const krg_knobs *k)
{
	static gen G0;
	gen *G = &G0;
	krppcu_rng g;
	int tries, i;

	krppcu_rng_seed(&g, seed);
	for (tries = 0; tries < 16; tries++) {
		int ar = k->code_area;
		u32 span, mir;
		memset(G, 0, sizeof(*G));
		memset(p, 0, sizeof(*p));
		p->seed = seed;
		p->vbr = k->vbr ? k->vbr : KRG_VBR;
		p->stack = k->stack ? k->stack : KRG_STACK_TOP;
		G->p = p;
		G->g = &g;
		G->k = k;
		G->next_grp = 1;
		G->force = G->pend = -1;
		G->lc[0] = 13;
		G->lc[1] = 14;
		if (k->anyreg) {	/* R15 is written only through sp_ok / sp_after; loop counters: two of R1-R14 */
			p->anyreg = 1;
			G->busy = 1u << 15;
			if (k->loops && !k->straight) {
				G->lc[0] = 1 + (int)RND(14);
				do
					G->lc[1] = 1 + (int)RND(14);
				while (G->lc[1] == G->lc[0]);
				G->busy |= (u16)(1u << G->lc[0] | 1u << G->lc[1]);
			}
		}
		G->left = 8 + (int)RND(k->max_ops > 8 ? k->max_ops - 8 : 1);
		if (k->org)
			ar = area_of(k->org);
		if (ar < 0)
			ar = RND(8) == 0 ? KRBLK_AREA_LWRAM : RND(16) == 0 ? KRBLK_AREA_BIOS : KRBLK_AREA_HWRAM;
		if (!k->straight) {
			G->nsubs = (int)RND((u32)k->subs + 1);
			for (i = 0; i < G->nsubs; i++)
				G->sub_lab[i] = label_new(G);
			G->nhand = k->trapa || k->illegal ? 1 + (int)RND(2) : 0;
			for (i = 0; i < G->nhand; i++) {
				G->hand_lab[i] = label_new(G);
				p->vec[p->nvec] = (u8)(KRG_TRAPA0 + i);
				p->vec_lab[p->nvec++] = (s16)G->hand_lab[i];
			}
			if (k->illegal && G->nhand) {	/* general illegal instruction: handler 0 */
				p->vec[p->nvec] = 4;
				p->vec_lab[p->nvec++] = (s16)G->hand_lab[0];
			}
		}
		if (k->irq) {	/* one handler for every IRL vector */
			G->irq_lab = label_new(G);
			for (i = 0; i < 8; i++) {
				p->vec[p->nvec] = (u8)(KRG_IRQ_VEC + i);
				p->vec_lab[p->nvec++] = (s16)G->irq_lab;
			}
		}
		if (k->irq && k->devirq) {	/* the NMI too */
			p->vec[p->nvec] = 11;
			p->vec_lab[p->nvec++] = (s16)G->irq_lab;
		}
		/* main */
		G->ctx = 0;
		while (G->left > 0 && !G->bad)
			piece(G);
		{
			const int end = label_new(G);
			fixed(G);
			label_at(G, end);
			p->op[p->nop - 1].fixed = 1;
			op(G, 0xAFFE)->fixed = 1;	/* bra . (SH2InfiniteLoop: the rest of the budget) */
			op(G, 0x0009)->fixed = 1;
		}
		/* subroutines (no loops: the counters are the caller's), then the handlers (rte) */
		for (i = 0; i < G->nsubs && !G->bad; i++) {
			const int calls = i + 1 < G->nsubs && RND(2);
			G->ctx = calls ? 2 : 1;
			G->sub = i;
			G->region = 1 + i;
			G->left = 4 + (int)RND(24);
			label_at(G, G->sub_lab[i]);
			fixed(G);
			if (calls)
				op(G, 0x4F22)->fixed = 1;	/* sts.l PR,@-R15 */
			pieces(G, 1 << 30);
			fixed(G);
			slot_prep(G);
			if (calls)
				op(G, 0x4F26)->fixed = 1;	/* lds.l @R15+,PR */
			op(G, 0x000B)->fixed = 1;		/* rts */
			slot(G);
		}
		for (i = 0; i < G->nhand && !G->bad; i++) {
			G->ctx = 3;
			G->region = 32 + i;
			G->left = 2 + (int)RND(12);
			label_at(G, G->hand_lab[i]);
			pieces(G, 1 << 30);
			fixed(G);
			slot_prep(G);
			op(G, 0x002B)->fixed = 1;		/* rte */
			slot(G);
		}
		if (k->irq && !G->bad) {
			G->ctx = 3;
			G->region = 48;
			G->left = 1 + (int)RND(10);
			label_at(G, G->irq_lab);
			/* it comes between any two instructions: it keeps what the pieces write (R0-R7, R11, R12, MACH, MACL) */
			/* (anyreg: R0-R14, every register a piece may write) */
			const int ns = k->anyreg ? 15 : 10;
			fixed(G);
			for (i = 0; i < ns; i++)
				op(G, (u16)(0x2F06 | (i < 8 || ns == 15 ? i : i + 3) << 4))->fixed = 1;	/* mov.l Rn,@-R15 */
			op(G, 0x4F02)->fixed = 1;		/* sts.l MACH,@-R15 */
			op(G, 0x4F12)->fixed = 1;		/* sts.l MACL,@-R15 */
			if (k->anyreg && k->devirq) {	/* the stacked PC and SR to the device's log: where it was taken */
				static const u16 lg[] = { 0x61F3, 0x7144, 0x6016, 0x6212,	/* mov R15,R1; add #68; @R1+,R0; @R1,R2 */
							  0xE121, 0x4128, 0x4118, 0x1107, 0x1127 };	/* KL_DEV; R0, R2 to KL_DEV_LOG */
				for (i = 0; i < (int)(sizeof(lg) / 2); i++)
					op(G, lg[i])->fixed = 1;
			}
			pieces(G, 1 << 30);
			fixed(G);
			op(G, 0x4F16)->fixed = 1;		/* lds.l @R15+,MACL */
			op(G, 0x4F06)->fixed = 1;		/* lds.l @R15+,MACH */
			for (i = ns - 1; i >= 0; i--)
				op(G, (u16)(0x60F6 | (i < 8 || ns == 15 ? i : i + 3) << 8))->fixed = 1;	/* mov.l @R15+,Rn */
			op(G, 0x002B)->fixed = 1;		/* rte */
			op(G, 0x0009)->fixed = 1;
		}
		if (G->bad)
			continue;
		/* the origin: a random place in the area's code region, in one of its mirrors */
		p->org = region[ar].lo;
		if (krg_assemble(p) != 0)
			continue;
		if (k->org)
			p->org = k->org;
		else {
		span = (region[ar].hi - region[ar].lo) - krg_bytes(p);
		p->org = region[ar].lo + (RND(span / 2 + 1) * 2);
		mir = ar == KRBLK_AREA_HWRAM ? (RND(4) == 0 ? 0x20000000u : RND(4) == 0 ? 0x00100000u : 0) :
		      (RND(4) == 0 ? 0x20000000u : 0);
		p->org |= mir;
		}
		if (krg_assemble(p) != 0)
			continue;
		for (i = 0; i < p->nop; i++)
			if (p->op[i].type == KRG_LABEL && p->op[i].fixed)
				p->main_end = p->lab_addr[p->op[i].lab];
		return 0;
	}
	return -1;
}

//////////////////////////////////////////////////////////////////////////////

static void put_word(u32 a, u16 w)
{
	switch (area_of(a)) {
	case KRBLK_AREA_BIOS: T2WriteWord(BiosRom, a & 0x7FFFF, w); break;
	case KRBLK_AREA_LWRAM: T2WriteWord(LowWram, a & 0xFFFFF, w); break;
	default: T2WriteWord(HighWram, a & 0xFFFFF, w); break;
	}
}

static u16 get_word(u32 a)
{
	switch (area_of(a)) {
	case KRBLK_AREA_BIOS: return T2ReadWord(BiosRom, a & 0x7FFFF);
	case KRBLK_AREA_LWRAM: return T2ReadWord(LowWram, a & 0xFFFFF);
	default: return T2ReadWord(HighWram, a & 0xFFFFF);
	}
}

void krg_load(const krg_prog *p)
{
	int i;
	const u32 lo = region[area_of(p->org)].lo, hi = region[area_of(p->org)].hi;
	u32 a;
	/* the rest of the region: nops (literal reads see them; nothing runs there) */
	for (a = lo; a < hi; a += 2)
		put_word(a, 0x0009);
	for (i = 0; i < p->nw; i++)
		put_word(p->org + 2u * (u32)i, p->w[i]);
	for (i = 0; i < p->nvec; i++)
		T2WriteLong(HighWram, (p->vbr + 4u * p->vec[i]) & 0xFFFFF, p->lab_addr[p->vec_lab[i]]);
}

void krg_tables(u32 pc, u32 bytes, int warm)
{
	u32 a;
	int cpu;
	for (a = pc & ~1u; a < pc + bytes; a += 2) {
		const u32 id = krblk_interp.id[(a >> 20) & 0xFFF];
		const u32 idx = (a >> 1) & (u32)krblk_interp.mask[id];
		for (cpu = 0; cpu < 2; cpu++) {
			opcode_func *e = &krblk_interp.code[cpu][id][idx];
			*e = krblk_interp.decode;
			krblk_touch(cpu, (int)id, idx);
			if (warm) {
				*e = opcodeTable[get_word(a)];
				krblk_decoded(cpu, (int)id, idx);
			}
		}
	}
}

unsigned krg_budget(krppcu_rng *g)
{
	const u32 r = krppcu_rnd(g) % 10;
	if (r < 3)
		return 1 + krppcu_rnd(g) % 64;
	if (r < 8)
		return 64 + krppcu_rnd(g) % 2000;
	return 2000 + krppcu_rnd(g) % 18000;
}

void krg_tags(krppcu_rng *g)
{
	int i;
	for (i = 0; i < (int)(KRPPCU_WIN >> 8); i++) {
		const u32 t = krppcu_rnd(g);
		krblk_codepg[0][(KRPPCU_DATA_OFF >> 8) + i] = (t & 15) == 0 ? (u8)((t >> 4) & 15) : 0;
		krblk_codepg[1][(KRPPCU_DATA_OFF >> 8) + i] = (t & 0x300) == 0 ? (u8)((t >> 12) & 15) : 0;
	}
	lastHWRamBankCol = (krppcu_rnd(g) & 1) ? (KRPPCU_DATA_MID >> 10) & 0x3FF : krppcu_rnd(g) & 0x3FF;
	lastLWRamBankCol = (krppcu_rnd(g) & 1) ? (KRPPCU_DATA_MID >> 11) & 0x1FF : krppcu_rnd(g) & 0x1FF;
}

void krg_state(SH2_struct *c, krppcu_rng *g, const krg_prog *p, unsigned budget)
{
	static const u32 hw[3] = { 0x06000000u, 0x26000000u, 0x06100000u }, lw[2] = { 0x00200000u, 0x20200000u };
	static const u32 depth[4] = { 0, 1, 5, 0xFFFF };
	const int edge = (krppcu_rnd(g) & 3) == 0;
	int i;
	for (i = 0; i < 8; i++)
		c->regs.R[i] = edge && (krppcu_rnd(g) & 1) ? krppcu_edge(g) : krppcu_rnd(g);
	c->regs.R[8] = hw[krppcu_rnd(g) % 3] | KRPPCU_DATA_MID;
	c->regs.R[9] = lw[krppcu_rnd(g) & 1] | KRPPCU_DATA_MID;
	c->regs.R[10] = (krppcu_rnd(g) & 1) ? c->regs.R[8] : c->regs.R[9];
	c->regs.R[11] = c->regs.R[8];
	c->regs.R[12] = c->regs.R[9];
	c->regs.R[13] = krppcu_rnd(g);
	c->regs.R[14] = krppcu_rnd(g);
	c->regs.R[15] = p->stack | ((krppcu_rnd(g) & 3) == 0 ? 0x20000000u : 0);
	c->regs.SR.all = krppcu_rnd(g) & 0x3F3;
	c->regs.GBR = c->regs.R[10];
	c->regs.VBR = p->vbr;
	c->regs.MACH = edge ? krppcu_edge(g) : krppcu_rnd(g);
	c->regs.MACL = krppcu_rnd(g);
	c->regs.PR = krppcu_rnd(g);
	c->regs.PC = p->org;
	c->cycles = 1000 + (krppcu_rnd(g) & 0xFF);
	c->target_cycles = c->cycles + budget;
	c->doNotInterrupt = 0;
	c->isAccessingCPUBUS = (krppcu_rnd(g) & 7) != 0;
	c->isDelayed = 0;
	c->isSleeping = 0;
	c->intPriority = 0;
	c->interruptReturnAddress = (krppcu_rnd(g) & 3) == 0 ? 0x06005000u : 0;
	c->branchDepth = (s16)depth[krppcu_rnd(g) & 3];
	if (p->anyreg)	/* no fixed bases: R8-R12 data too (GBR stays a window centre) */
		for (i = 8; i <= 12; i++)
			c->regs.R[i] = edge && (krppcu_rnd(g) & 1) ? krppcu_edge(g) : krppcu_rnd(g);
}

//////////////////////////////////////////////////////////////////////////////

void krg_print(const krg_prog *p, const SH2_struct *s, const char *tag)
{
	char d[96];
	int i, n = 0, j;
	if (s) {
		krppcu_log("%s state R0-7=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x", tag, (unsigned)s->regs.R[0],
			   (unsigned)s->regs.R[1], (unsigned)s->regs.R[2], (unsigned)s->regs.R[3], (unsigned)s->regs.R[4],
			   (unsigned)s->regs.R[5], (unsigned)s->regs.R[6], (unsigned)s->regs.R[7]);
		krppcu_log("%s state R8-15=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x", tag, (unsigned)s->regs.R[8],
			   (unsigned)s->regs.R[9], (unsigned)s->regs.R[10], (unsigned)s->regs.R[11], (unsigned)s->regs.R[12],
			   (unsigned)s->regs.R[13], (unsigned)s->regs.R[14], (unsigned)s->regs.R[15]);
		krppcu_log("%s state SR=%03x GBR=%08x VBR=%08x MACH=%08x MACL=%08x PR=%08x PC=%08x cycles=%u target=%u "
			   "abus=%u ira=%08x depth=%d rows=%x/%x", tag, (unsigned)s->regs.SR.all, (unsigned)s->regs.GBR,
			   (unsigned)s->regs.VBR, (unsigned)s->regs.MACH, (unsigned)s->regs.MACL, (unsigned)s->regs.PR,
			   (unsigned)s->regs.PC, (unsigned)s->cycles, (unsigned)s->target_cycles,
			   (unsigned)s->isAccessingCPUBUS, (unsigned)s->interruptReturnAddress, (int)s->branchDepth,
			   (unsigned)lastHWRamBankCol, (unsigned)lastLWRamBankCol);
	}
	for (i = 0; i < p->nvec; i++)
		krppcu_log("%s vector %02x -> %08x", tag, (unsigned)p->vec[i], (unsigned)p->lab_addr[p->vec_lab[i]]);
	for (i = 0; i < p->nop; i++) {
		const krg_op *o = &p->op[i];
		const u32 a = p->org + 2u * (u32)n;
		if (o->type == KRG_LABEL)
			continue;
		SH2Disasm(a, p->w[n], 0, NULL, d);
		for (j = 0; d[j]; j++)
			if (d[j] == '\t')
				d[j] = ' ';
		krppcu_log("%s %08x %04x g%-4u %s", tag, (unsigned)a, (unsigned)p->w[n], (unsigned)o->grp,
			   strchr(d, ' ') ? strchr(d, ' ') + 1 : d);
		n++;
	}
}

int krg_groups(const krg_prog *p, u32 *ids, int max)
{
	u8 seen_region[64];
	int i, n = 0;
	u32 last = 0;

	memset(seen_region, 0, sizeof(seen_region));
	for (i = 0; i < p->nop && n < max; i++) {
		const int rg = p->op[i].region;
		if (rg && !seen_region[rg]) {
			seen_region[rg] = 1;
			ids[n++] = KRG_REGION | (u32)rg;
		}
	}
	for (i = 0; i < p->nop && n < max; i++) {
		const u32 g = p->op[i].grp;
		int j, seen = 0;
		if (!g || p->op[i].fixed || g == last)
			continue;
		for (j = 0; j < n && !seen; j++)
			seen = ids[j] == g;
		if (!seen)
			ids[n++] = g;
		last = g;
	}
	return n;
}

int krg_without(krg_prog *dst, const krg_prog *src, u32 grp)
{
	static u8 present[KRG_MAX_LABELS];
	int i, n = 0, nv = 0;

	if (dst != src)
		memcpy(dst, src, sizeof(*dst));
	memset(present, 0, sizeof(present));
	for (i = 0; i < src->nop; i++) {
		krg_op o = src->op[i];
		if (grp & KRG_REGION) {
			if (o.region == (grp & 0xFF))
				continue;	/* a whole subroutine or handler */
		} else if (o.grp == grp && !o.fixed && o.type == KRG_INSN) {
			const int after_branch = n && dst->op[n - 1].type == KRG_INSN && krppcu_has_delay(dst->op[n - 1].w);
			if (!o.slot || (o.w == 0x0009 && !after_branch))
				continue;	/* a slot its branch left goes too */
			if (o.w == 0x0009)
				return -1;	/* a nop slot of a branch: nothing to take */
			o.w = 0x0009;	/* a slot of a branch that is still there: a nop */
			o.fix = FX_NONE;
		}
		if (o.type == KRG_LABEL)
			present[o.lab] = 1;
		dst->op[n++] = o;
	}
	dst->nop = n;
	for (i = 0; i < src->nvec; i++)	/* the vectors of a handler that went */
		if (present[src->vec_lab[i]]) {
			dst->vec[nv] = src->vec[i];
			dst->vec_lab[nv++] = src->vec_lab[i];
		}
	dst->nvec = nv;
	return krg_assemble(dst);
}

//////////////////////////////////////////////////////////////////////////////
// hand-made programs

static gen H;
static krg_knobs H_knobs;

void krg_begin(krg_prog *p, u32 org)
{
	memset(p, 0, sizeof(*p));
	memset(&H, 0, sizeof(H));
	krg_default(&H_knobs);
	H.p = p;
	H.k = &H_knobs;
	H.next_grp = 1;
	H.force = H.pend = -1;
	H.left = 1 << 30;
	p->org = org;
	p->vbr = KRG_VBR;
	p->stack = KRG_STACK_TOP;
}

void krg_word(krg_prog *p, u16 w)
{
	(void)p;
	group(&H);
	op(&H, w)->fixed = w == 0xAFFE;	/* bra . stays one (krg_assemble) */
}

int krg_label(krg_prog *p)
{
	(void)p;
	return label_new(&H);
}

void krg_place(krg_prog *p, int l)
{
	(void)p;
	label_at(&H, l);
}

void krg_ref(krg_prog *p, u16 w, int fix, int l)
{
	(void)p;
	group(&H);
	opf(&H, w, fix, l);
}

void krg_addr_r0(krg_prog *p, int l, u32 aux)
{
	(void)p;
	group(&H);
	addr_r0(&H, l, aux);
}

void krg_vector(krg_prog *p, int vec, int l)
{
	p->vec[p->nvec] = (u8)vec;
	p->vec_lab[p->nvec++] = (s16)l;
}

int krg_finish(krg_prog *p)
{
	return H.bad ? -1 : krg_assemble(p);
}

u16 krg_single(krppcu_rng *g, int mem)
{
	gen G;
	memset(&G, 0, sizeof(G));
	G.g = g;
	G.k = &H_knobs;
	G.force = G.pend = -1;
	krg_default(&H_knobs);
	return mem ? mem_word(&G) : alu_word(&G);
}

//////////////////////////////////////////////////////////////////////////////
// runs

u64 krg_blocks_run, krg_slices_run, krg_irqs;
static krg_snap snap_a[KRG_MAX_SLICES], snap_b[KRG_MAX_SLICES];
static opcode_func tab_a[2][KRG_MAX_WORDS];

void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);

int krg_run(const krg_vec *v, int core, krg_snap *out)
{
	static SH2_struct c;
	int i;

	krppcu_mem_load(&v->pre0);
	krg_load(v->p);
	memcpy(&c, &v->S, sizeof(c));
	if (!v->disp) {
		const int n = krppcu_exec_blocks(core, &c, 1 << 22);
		if (n < 0)
			return -1;
		krg_blocks_run += (u64)n;
		memcpy(&out[0].c, &c, sizeof(c));
		krppcu_mem_save(&out[0].m);
		return 1;
	}
	krg_tables(v->p->org, krg_bytes(v->p), v->warm);
	for (i = 0; i < v->nslices; i++) {
		if (core == KRPPCU_JIT)
			SH2Core->Exec(&c, v->slice[i]);
		else
			SH2KronosInterpreterExec(&c, v->slice[i]);
		if (v->irl[i])
			SH2IntcSetIrl(&c, v->irl[i], 0);
		if (v->after)
			v->after(&c, i, v->arg);
		memcpy(&out[i].c, &c, sizeof(c));
		krppcu_mem_save(&out[i].m);
	}
	krg_slices_run += (u64)v->nslices;
	return v->nslices;
}

/* the program's table entries of both CPUs (save 0: compare, returns the first differing address + 1) */
static u32 tables(const krg_prog *p, int save)
{
	int i, cpu;
	for (i = 0; i < p->nw; i++) {
		const u32 a = p->org + 2u * (u32)i, id = krblk_interp.id[(a >> 20) & 0xFFF];
		const u32 idx = (a >> 1) & (u32)krblk_interp.mask[id];
		for (cpu = 0; cpu < 2; cpu++) {
			if (save)
				tab_a[cpu][i] = krblk_interp.code[cpu][id][idx];
			else if (tab_a[cpu][i] != krblk_interp.code[cpu][id][idx])
				return a + 1;
		}
	}
	return 0;
}

int krg_diff(const krg_vec *v, char *d, unsigned size)
{
	const int dev = kl_dev_active();
	kl_dev dj;
	int na, nb, i;
	u32 t;

	if (dev)
		memset(&kl_device, 0, sizeof(kl_device));
	kl_log_core = KRPPCU_JIT;
	na = krg_run(v, KRPPCU_JIT, snap_a);
	if (v->disp && kl_jc_audit(d, size))
		return 1;
	dj = kl_device;
	if (dev)
		memset(&kl_device, 0, sizeof(kl_device));
	kl_log_core = KRPPCU_INTERP;
	krg_irqs += dj.nlog / 2;

	if (v->disp)
		tables(v->p, 1);
	nb = krg_run(v, KRPPCU_INTERP, snap_b);
	if (na < 0 || nb < 0 || na != nb) {
		snprintf(d, size, "run_failed=%d:%d", na, nb);
		return -1;
	}
	if (dev && (kl_log_cmp(dj.nlog, kl_device.nlog, d, size) || memcmp(&dj, &kl_device, sizeof(dj)))) {
		if (dj.nlog == kl_device.nlog && dj.loghash == kl_device.loghash)
			snprintf(d, size, "device=pc_%08x@%u:%08x@%u", (unsigned)dj.at_pc, (unsigned)dj.at_cycles,
				 (unsigned)kl_device.at_pc, (unsigned)kl_device.at_cycles);
		return na;
	}
	for (i = 0; i < na; i++)
		if (krppcu_ctx_cmp(&snap_a[i].c, &snap_b[i].c, d, size) ||
		    krppcu_mem_cmp(&snap_a[i].m, &snap_b[i].m, d, size))
			return i + 1;
	if (v->disp && (t = tables(v->p, 0)) != 0) {
		snprintf(d, size, "table_entry=%08x", (unsigned)(t - 1));
		return na;
	}
	return 0;
}

void krg_vec_init(krg_vec *v, krg_prog *p, krppcu_rng *g, int disp, int slave)
{
	int i;
	memset(v, 0, sizeof(*v));
	memcpy(&v->S, slave ? SSH2 : MSH2, sizeof(SH2_struct));
	krppcu_mem_fill(g);
	krg_tags(g);
	krppcu_mem_save(&v->pre0);
	krg_state(&v->S, g, p, krg_budget(g));
	v->p = p;
	v->disp = disp;
	v->warm = (int)(krppcu_rnd(g) & 1);
	v->nslices = 1 + (int)(krppcu_rnd(g) % 6);
	for (i = 0; i < v->nslices; i++)
		v->slice[i] = (krppcu_rnd(g) & 1) ? 1 + krppcu_rnd(g) % 48 : krg_budget(g);
}
