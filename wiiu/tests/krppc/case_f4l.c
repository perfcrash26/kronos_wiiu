/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F4L: closed form of poll loops (design: wiiu/sh2_ppc/krppc_poll.c). The measurement first:
 *   F4La  the turn count of krppcu_turns.c (the F4L numbers of the game replays) on hand-made event lists whose answers
 *         are known: a run to the slice's end, one left on a timer flag, a value changed in the slice, interrupts of the
 *         timer and of another source, a loop of two blocks, a store, a device read, a loop too long, cycles that change
 * then the closed form against the interpreter (kl_diff), at f4l=0 (today: the recompiler as it is; F4L off must take no
 * closed form) and at f4l=1 once F4L exists (krppcu.h: its key and counters), where each case fails without closed forms:
 *   F4Lb  the games' loop shapes and variants: mov.b/w/l, @Rm / @(disp,GBR) / @(R0,Rm), tst / tst # / cmp/eq # / cmp/eq /
 *         cmp/pz / and #, bt / bf / bt/s / bf/s, counter none / in the body / in the slot, High / Low Work RAM cached and
 *         cache-through, open rows and bus flag random, every budget 0 to 3 turns + 3; each shape needs a closed form
 *   F4Lc  FTCSR polls: compare match A / B and overflow at 0-40 ticks, their interrupt on and off, counter clear, clocks
 *         8 / 32 / 128, the read mask; closed forms and closed forms cut by the timer (krppc_poll_limited)
 *   F4Ld  changes from outside: the other CPU, the store log (kr_wl_redo, into the code page too), DMA writes, the on-chip
 *         DMA at slice ends, interrupts at a slice start, cut slices (kr_cut); each needs a closed form
 *   F4Le  refusals: a store, a device read, an SR write, a second read, an uneven counter, a call: no closed form there,
 *         one in each twin without the offending instruction
 *   F4Lf  logs replayed: one of both CPUs polling recorded here on both cores (the same bytes), P3's; the games' with
 *         krppc_unit -g (local) at -k f4l=N
 * The planted faults of F4L wait for its code: mutations/pending/f4l-*.txt (README). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppcu_play.h"
#include "krppcu_progs.h"
#include "krppcu_turns.h"
#include "krppc.h"
#include "krsched.h"
#include "memory.h"

void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);

static uint16_t words(uint32_t pc)
{
	if (pc >= 0x06003000 && pc < 0x06003008)
		return pc == 0x06003002 ? 0x2122 : 0x0009;	/* mov.l r2,@r1: a store */
	return 0x0009;
}

static krt_state st;

static void ent(int cpu, uint32_t pc, int n) { krt_entry(cpu, pc, n, &st); }

/* turns of the one-block loop at pc (n instructions): each adds 1 to R4 and cpt cycles */
static void turns(int cpu, uint32_t pc, int n, int k, uint32_t cpt)
{
	int i;
	for (i = 0; i < k; i++) {
		ent(cpu, pc, n);
		st.r[4]++;
		st.cycles += cpt;
	}
}

static const krt_loop *find(int cpu, uint32_t head)
{
	unsigned i, n = krt_nloops();
	for (i = 0; i < n; i++)
		if (krt_loop_at(i)->cpu == cpu && krt_loop_at(i)->head == head)
			return krt_loop_at(i);
	return NULL;
}

struct want { int cpu; uint32_t head; unsigned long long turns, runs, steady, skip, skip_cycles, unsafe; int why, flags; };

void krppcu_F4La(struct krppcu_res *r, uint32_t seed)
{
	static const struct want w[] = {
		/* (a loop is seen from its second entry) S1 + S2: 10 entries to the slice's end (9 heads, 8 turns, 7 skipped), then 6 heads
		   left on a timer flag (5 turns, 4 skipped) */
		{ 1, 0x06001000, 15, 2, 13, 11, 11 * 5, 0, -1, 0 },
		/* S3: R0 changes at the 4th entry (a run of 1 turn ended on nothing seen: unsafe), the next 5 to the end (4, 3) */
		{ 0, 0x06001200, 7, 2, 5, 3, 3 * 7, 1, -1, 0 },
		/* S4: 5 entries, an interrupt of another source, its handler: 3 turns, one unsafe run, none skipped */
		{ 0, 0x06001400, 4, 1, 3, 0, 0, 1, KRT_E_INT_OTHER, 0 },
		/* S5: blocks 06002000 + 06002010 (3 + 4 instructions), 7 rounds to the end: 6 heads, 5 turns, 4 skipped */
		{ 1, 0x06002000, 6, 1, 5, 4, 4 * 9, 0, KRT_E_SLICE, 0 },
		/* S6: a store in the loop: nothing skipped */
		{ 0, 0x06003000, 5, 1, 4, 0, 0, 0, KRT_E_SLICE, KRT_F_STORE },
		/* S7: a device read in the loop */
		{ 1, 0x06004000, 5, 1, 4, 0, 0, 0, KRT_E_SLICE, KRT_F_DEVICE },
		/* S9: 4 entries, an interrupt of the timer, its handler: 2 turns, 1 skipped */
		{ 0, 0x06005000, 3, 1, 2, 1, 1 * 6, 0, KRT_E_INT_FRT, 0 },
		/* S10: the 4th turn takes 2 cycles more: a run of 2 turns ends on it (unsafe), 5 heads more to the end (4, 3) */
		{ 1, 0x06006000, 8, 2, 6, 3, 3 * 5, 1, -1, 0 },
		/* S11: the first turn takes 6 cycles, the next 5: a run of 1 ends on the cycles (no harm), 6 heads more to the end (5, 4) */
		{ 0, 0x06008000, 8, 2, 6, 4, 4 * 5, 0, -1, 0 },
	};
	unsigned i;
	(void)seed;
	krt_reset();
	krt_set_code(words);
	memset(&st, 0, sizeof(st));

	/* S1, S2 (cpu 1) */
	krt_slice(1, 1, st.cycles);
	ent(1, 0x06000F00, 6);
	turns(1, 0x06001000, 4, 10, 5);
	krt_slice(1, 0, st.cycles);
	krt_slice(1, 1, st.cycles);
	turns(1, 0x06001000, 4, 6, 5);
	st.ftcsr = 0x08;			/* compare match A */
	ent(1, 0x06001100, 3);
	krt_slice(1, 0, st.cycles);
	st.ftcsr = 0;

	/* S3 (cpu 0) */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06001200, 3, 3, 7);
	st.r[0] = 0x55;				/* the value read changed, nothing seen */
	turns(0, 0x06001200, 3, 5, 7);
	krt_slice(0, 0, st.cycles);

	/* S4 */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06001400, 3, 5, 4);
	krt_int(0, 0);
	ent(0, 0x06000800, 5);
	krt_slice(0, 0, st.cycles);

	/* S5 */
	krt_slice(1, 1, st.cycles);
	for (i = 0; i < 7; i++) {
		ent(1, 0x06002000, 3);
		st.cycles += 4;
		ent(1, 0x06002010, 4);
		st.cycles += 5;
		st.r[4]++;
	}
	krt_slice(1, 0, st.cycles);

	/* S6, S7 */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06003000, 4, 6, 5);
	krt_slice(0, 0, st.cycles);
	krt_slice(1, 1, st.cycles);
	for (i = 0; i < 6; i++) {
		ent(1, 0x06004000, 3);
		krt_read(1, 0x25FE00A4);
		krt_read(1, 0xFFFFFE11);
		st.cycles += 8;
	}
	krt_slice(1, 0, st.cycles);

	/* S8: 17 instructions: no loop */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06007000, 17, 6, 20);
	krt_slice(0, 0, st.cycles);

	/* S9 */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06005000, 2, 4, 6);
	krt_int(0, 1);
	ent(0, 0x06000900, 5);
	krt_slice(0, 0, st.cycles);

	/* S10 */
	krt_slice(1, 1, st.cycles);
	turns(1, 0x06006000, 2, 4, 5);
	st.cycles += 2;
	turns(1, 0x06006000, 2, 5, 5);
	krt_slice(1, 0, st.cycles);

	/* S11 */
	krt_slice(0, 1, st.cycles);
	turns(0, 0x06008000, 3, 1, 5);
	ent(0, 0x06008000, 3);
	st.r[4]++;
	st.cycles += 6;
	turns(0, 0x06008000, 3, 7, 5);
	krt_slice(0, 0, st.cycles);
	krt_end();

	for (i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
		const struct want *const x = &w[i];
		const krt_loop *const l = find(x->cpu, x->head);
		r->n++;
		if (!l) {
			krppcu_fail(r, "F4La:loop=%08x:missing", (unsigned)x->head);
			continue;
		}
		if (l->turns != x->turns || l->runs != x->runs || l->steady != x->steady || l->skip != x->skip ||
		    l->skip_cycles != x->skip_cycles || l->unsafe != x->unsafe || (unsigned)(l->flags & ~KRT_F_ONCHIP) != (unsigned)x->flags ||
		    (x->why >= 0 && l->end_runs[x->why] != l->runs))
			krppcu_fail(r, "F4La:loop=%08x:turns=%llu/%llu:runs=%llu/%llu:steady=%llu/%llu:skip=%llu/%llu:cyc=%llu/%llu:unsafe=%llu/%llu:flags=%u/%d",
				    (unsigned)x->head, l->turns, x->turns, l->runs, x->runs, l->steady, x->steady, l->skip, x->skip,
				    l->skip_cycles, x->skip_cycles, l->unsafe, x->unsafe, l->flags, x->flags);
	}
	/* S2 ended on the timer flag, S3's first run on nothing seen, S10's on the cycles */
	r->n += 5;
	if (find(1, 0x06001000) && find(1, 0x06001000)->end_runs[KRT_E_FRT] != 1)
		krppcu_fail(r, "F4La:loop=06001000:end_frt=%llu", find(1, 0x06001000)->end_runs[KRT_E_FRT]);
	if (find(0, 0x06001200) && find(0, 0x06001200)->end_runs[KRT_E_OTHER] != 1)
		krppcu_fail(r, "F4La:loop=06001200:end_other=%llu", find(0, 0x06001200)->end_runs[KRT_E_OTHER]);
	if (find(1, 0x06006000) && find(1, 0x06006000)->end_runs[KRT_E_OTHER] != 1)
		krppcu_fail(r, "F4La:loop=06006000:end_other=%llu", find(1, 0x06006000)->end_runs[KRT_E_OTHER]);
	if (find(0, 0x06008000) && find(0, 0x06008000)->end_runs[KRT_E_CYCLES] != 1)
		krppcu_fail(r, "F4La:loop=06008000:end_cycles=%llu", find(0, 0x06008000)->end_runs[KRT_E_CYCLES]);
	if (find(0, 0x06007000))
		krppcu_fail(r, "F4La:loop=06007000:17_instructions_counted");
	if (find(0, 0x06001200) && find(0, 0x06001200)->delta_mask != 0x10)
		krppcu_fail(r, "F4La:loop=06001200:counters=%05x", (unsigned)find(0, 0x06001200)->delta_mask);
	krppcu_note(r, "loops=%u cycles=%llu+%llu", krt_nloops(), krt_cycles(0), krt_cycles(1));
}

//////////////////////////////////////////////////////////////////////////////
// F4Lb-F4Lf: the closed form against the interpreter. Each program runs whole slices both ways (kl_diff: contexts,
// cycles, PC, both Work RAMs, open rows, bus flag, the test device and its log); with f4l=0 always (today's recompiler,
// and F4L off must take no closed form), with f4l=1 once F4L exists, where the closed forms taken are counted and a
// case fails when a shape it must cover never got one.

#define CODE 0x06008000u
#define HANDLER 0x06006000u
#define VBR_AT 0x06070000u
#define SH_RTE 0x002Bu
#define SH_TST(m, n) SH_RMN(0x2008u, m, n)
#define SH_TSTI(i) ((u16)(0xC800u | ((i) & 0xFF)))
#define SH_CMPEQI(i) ((u16)(0x8800u | ((i) & 0xFF)))
#define SH_CMPEQ(m, n) SH_RMN(0x3000u, m, n)
#define SH_CMPPZ(n) SH_RN(0x4011u, n)
#define SH_ANDI(i) ((u16)(0xC900u | ((i) & 0xFF)))
#define SH_LDCSR(m) SH_RN(0x400Eu, m)
#define SH_SHLL(n) SH_RN(0x4000u, n)
#define SH_MOVLSD(m, d, n) ((u16)(0x1000u | ((n) & 15) << 8 | ((m) & 15) << 4 | ((d) & 15)))	/* mov.l Rm,@(4d,Rn) */

static kla a, c2;
static kl_run run;

/* one program both ways at each key the case runs: f4l=0 (closed forms must stay 0), f4l=1 (their count returned) */
static u64 both_keys(struct krppcu_res *r, int modes, const char *what, u64 *limited)
{
	char w[150];
	u64 got = 0;
	int m;
	for (m = 0; m < 2; m++) {
		u64 c0, l0;
		int old;
		if (!(modes >> m & 1))
			continue;
		old = krppcu_f4l_set(m);
		c0 = krppcu_f4l_closed();
		l0 = krppcu_f4l_limited();
		snprintf(w, sizeof(w), "%s:f4l=%d", what, m);
		kl_diff(r, &run, w);
		if (m == 0 && krppcu_f4l_closed() != c0)
			krppcu_fail(r, "%s closed_form_with_f4l=0", w);
		if (m == 1) {
			got = krppcu_f4l_closed() - c0;
			if (limited)
				*limited += krppcu_f4l_limited() - l0;
		}
		krppcu_f4l_set(old);
	}
	return got;
}

static u8 *ram_of(u32 addr) { return (addr & 0x0FF00000u) == 0x06000000u ? HighWram : LowWram; }

static void put(u32 addr, int size, u32 v)
{
	u8 *const m = ram_of(addr);
	const u32 o = addr & 0xFFFFF;
	if (size == 1)
		T2WriteByte(m, o, (u8)v);
	else if (size == 2)
		T2WriteWord(m, o, (u16)v);
	else
		T2WriteLong(m, o, v);
}

/* the budgets: random (kl_quanta), or each of 1..64 cycles in turn, or 64 draws of 1..48: every budget from 0 to 3
   turns + 3 cycles of the loops here (a turn 4-12 cycles) */
static void budgets(krppcu_rng *g, int how)
{
	int i;
	if (how == 0) {
		kl_quanta(&run, g, 40);
		return;
	}
	run.slices = 64;
	for (i = 0; i < 64; i++)
		run.q[i] = how == 1 ? 1 + (u32)i : 1 + krppcu_rnd(g) % 48;
}

/* writes of the polled word between slices (the same on both runs): v[k] after slice at[k] */
static struct { u32 addr; int size, n; int at[8]; u32 v[8]; } wr;

/* that the programs poll: slices of the interpreter's runs that end with PC in the loop [in_lo, in_hi) */
static u32 in_lo, in_hi;
static u64 in_loop;
static void count_in(int core)
{
	if (core == KRPPCU_INTERP && MSH2->regs.PC >= in_lo && MSH2->regs.PC < in_hi)
		in_loop++;
}
static void between_count(kl_run *q, int core, int slice) { (void)q; (void)slice; count_in(core); }

static void between_wr(kl_run *q, int core, int slice)
{
	int k;
	(void)q;
	count_in(core);
	for (k = 0; k < wr.n; k++)
		if (wr.at[k] == slice)
			put(wr.addr, wr.size, wr.v[k]);
}

static void vectors(u32 handler)
{
	int i;
	for (i = 0; i < 128; i++)
		T2WriteLong(HighWram, (VBR_AT + 4u * (u32)i) & 0xFFFFF, handler);
}

//////////////////////////////////////////////////////////////////////////////
// F4Lb: the shapes of the games' loops and their variants

enum { RD_AT, RD_GBR, RD_R0, RD_N };
enum { TS_TST, TS_TSTI, TS_CMPEQI, TS_CMPEQ, TS_CMPPZ, TS_AND, TS_N };
enum { BR_BT, BR_BF, BR_BTS, BR_BFS, BR_N };
enum { CT_NONE, CT_BODY, CT_SLOT, CT_N };
enum { FB_SIZE = 0, FB_FORM = 3, FB_TEST = FB_FORM + RD_N, FB_BR = FB_TEST + TS_N, FB_CT = FB_BR + BR_N, FB_MEM = FB_CT + CT_N,
       FB_ALL = FB_MEM + 4 };

/* T after the test of a read value v (size bytes, sign-extended into the register) */
static int t_of(int test, int size, u32 v, u32 imm, u32 r5)
{
	const u32 d = size == 1 ? (u32)(s32)(s8)v : size == 2 ? (u32)(s32)(s16)v : v;
	switch (test) {
	case TS_TST: return d == 0;
	case TS_TSTI: case TS_AND: return (d & imm & 0xFF) == 0;
	case TS_CMPEQI: return d == (u32)(s32)(s8)imm;
	case TS_CMPEQ: return d == r5;
	default: return (s32)d >= 0;
	}
}

void krppcu_F4Lb(struct krppcu_res *r, uint32_t seed)
{
	static const u32 mem[4] = { 0x06000000u, 0x26000000u, 0x00200000u, 0x20200000u };
	const int modes = krppcu_f4l_modes(r);
	krppcu_rng g;
	unsigned s, t, progs = 0;
	u32 tried = 0, closed_on = 0;
	u64 closed = 0;
	char what[120];

	if (!modes)
		return;
	in_loop = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(240); t++) {
			const int size = 1 << (krppcu_rnd(&g) % 3), form = (int)(krppcu_rnd(&g) % RD_N), br = (int)(krppcu_rnd(&g) % BR_N);
			const int dst = form == RD_R0 ? 1 : form == RD_GBR ? 0 : (int)(krppcu_rnd(&g) & 1);
			const int test = dst ? (int)((const int[]){ TS_TST, TS_CMPEQ, TS_CMPPZ })[krppcu_rnd(&g) % 3] : (int)(krppcu_rnd(&g) % TS_N);
			const int slot = br >= BR_BTS;
			const int ct = (int)(krppcu_rnd(&g) % (slot ? 3 : 2)), mk = (int)(krppcu_rnd(&g) & 3);
			const u32 addr = mem[mk] + 0xA000u + (krppcu_rnd(&g) & 0xFFCu) + (krppcu_rnd(&g) & 3u & ~(u32)(size - 1));
			const u32 imm = krppcu_rnd(&g) & 0xFF, r5 = (u32)(s32)(s8)krppcu_rnd(&g);
			const u16 add = SH_ADDI(krppcu_rnd(&g) & 1 ? 1 : (int)(krppcu_rnd(&g) & 0xFF), 4);
			const u32 feat = 1u << (FB_SIZE + (size >> 1)) | 1u << (FB_FORM + form) | 1u << (FB_TEST + test) |
					 1u << (FB_BR + br) | 1u << (FB_CT + ct) | 1u << (FB_MEM + mk);
			const int z = size >> 1;	/* 0, 1, 2 */
			u32 vl = 0, vl2 = 0, vx = 0, cand;
			const int pre = ct == CT_BODY && (krppcu_rnd(&g) & 1);	/* the counter before the read */
			int found = 0, i, k, ri;
			u64 got;

			/* a value that loops, another that loops, one that leaves */
			for (k = 0; k < 200 && found != 7; k++) {
				cand = ((const u32[]){ 0, imm, (u32)(s32)(s8)imm, r5, 0x80, 0xFF, 0x7F, krppcu_rnd(&g) })[k < 8 ? k : 7];
				cand &= size == 4 ? 0xFFFFFFFFu : (1u << 8 * size) - 1;
				if (t_of(test, size, cand, imm, r5) == (br == BR_BT || br == BR_BTS)) {
					if (!(found & 1)) { vl = cand; found |= 1; }
					else if (cand != vl) { vl2 = cand; found |= 2; }
				} else if (!(found & 4)) {
					vx = cand;
					found |= 4;
				}
			}
			if ((found & 5) != 5)
				continue;	/* (cmp/eq #i with a value of one size only, and so on) */
			if (!(found & 2))
				vl2 = vl;
			kla_init(&a, CODE);
			if (krppcu_rnd(&g) & 1)
				kla_w(&a, SH_MOVI(0, 3));	/* the loop entered from another block */
			kla_label(&a, 0);
			if (pre)
				kla_w(&a, add);
			ri = a.n;
			switch (form) {
			case RD_AT: kla_w(&a, SH_RMN(0x6000u | (u16)z, 2, dst)); break;
			case RD_GBR: kla_w(&a, (u16)(0xC400u | z << 8 | (krppcu_rnd(&g) & 31))); break;
			default: kla_w(&a, SH_RMN(0x000Cu | (u16)z, 2, 1)); break;
			}
			if (ct == CT_BODY && !pre)
				kla_w(&a, add);
			switch (test) {
			case TS_TST: kla_w(&a, SH_TST(dst, dst)); break;
			case TS_TSTI: kla_w(&a, SH_TSTI(imm)); break;
			case TS_CMPEQI: kla_w(&a, SH_CMPEQI(imm)); break;
			case TS_CMPEQ: kla_w(&a, SH_CMPEQ(5, dst)); break;
			case TS_CMPPZ: kla_w(&a, SH_CMPPZ(dst)); break;
			default: kla_w(&a, SH_ANDI(imm)); kla_w(&a, SH_TST(0, 0)); break;
			}
			kla_br(&a, ((const u16[]){ SH_BT, SH_BF, SH_BTS, SH_BFS })[br], 0);
			if (slot)
				kla_w(&a, ct == CT_SLOT ? add : SH_NOP);
			in_hi = a.base + 2u * (u32)a.n;
			kla_w(&a, SH_ADDI(1, 3));
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			if (kla_end(&a)) {
				r->bad = 1;
				return;
			}
			in_lo = kla_at(&a, 0);
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			kla_put(&a);
			put(addr, size, vl);
			lastHWRamBankCol = krppcu_rnd(&g) & 1 ? (addr >> 10) & 0x3FF : krppcu_rnd(&g) & 0x3FF;
			lastLWRamBankCol = krppcu_rnd(&g) & 1 ? (addr >> 11) & 0x1FF : krppcu_rnd(&g) & 0x1FF;
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0);
			for (i = 0; i < 15; i++)
				run.m.regs.R[i] = krppcu_rnd(&g);
			run.m.regs.R[5] = r5;
			if (form == RD_GBR)
				run.m.regs.GBR = addr - (u32)(a.w[ri] & 0xFF) * (u32)size;
			else if (form == RD_R0) {
				run.m.regs.R[0] = krppcu_rnd(&g) & 0xFF;
				run.m.regs.R[2] = addr - run.m.regs.R[0];
			} else
				run.m.regs.R[2] = addr;
			run.m.isAccessingCPUBUS = (u8)(krppcu_rnd(&g) & 1);
			budgets(&g, (int)(t % 3));
			/* the value changes between slices: to another that loops, then (maybe never) to one that leaves */
			wr.addr = addr;
			wr.size = size;
			wr.n = 2;
			wr.at[0] = (int)(krppcu_rnd(&g) % (u32)run.slices);
			wr.v[0] = vl2;
			wr.at[1] = krppcu_rnd(&g) & 1 ? (int)(krppcu_rnd(&g) % (u32)run.slices) : -1;
			wr.v[1] = vx;
			run.between = between_wr;
			snprintf(what, sizeof(what), "F4Lb:seed=%u:t=%u:size=%d:form=%d:test=%d:br=%d:ct=%d:mem=%d", seed + s, t, size,
				 form, test, br, ct, mk);
			got = both_keys(r, modes, what, NULL);
			tried |= feat;
			if (got)
				closed_on |= feat;
			closed += got;
			progs++;
		}
	}
	krppcu_note(r, "programs=%u slices_ending_in_the_loop=%llu", progs, (unsigned long long)in_loop);
	if (progs < 20 || tried != (1u << FB_ALL) - 1 || !in_loop)
		r->bad = 1;
	if (modes & 2) {
		krppcu_note(r, "closed_forms=%llu", (unsigned long long)closed);
		if (!closed || closed_on != tried)
			krppcu_fail(r, "F4Lb shapes_without_a_closed_form=%06x", (unsigned)(tried & ~closed_on));
	}
}

//////////////////////////////////////////////////////////////////////////////
// F4Lc: FTCSR polls and the timer's events: compare match A / B and overflow at every distance from a closed form,
// their interrupt on and off (taken at the same cycle: the device log holds each handler's stacked PC and cycles),
// counter clear on match A, the flags' read mask (FTCSRM), clocks 8 / 32 / 128

void krppcu_F4Lc(struct krppcu_res *r, uint32_t seed)
{
	static const u8 masks[5] = { 0x08, 0x04, 0x02, 0x0E, 0x8E };
	const int modes = krppcu_f4l_modes(r);
	krppcu_rng g;
	unsigned s, t, progs = 0, ints = 0;
	u32 tried = 0, closed_on = 0;
	u64 closed = 0, limited = 0;
	char what[120];

	if (!modes)
		return;
	in_loop = 0;
	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(240); t++) {
			const int cks = (int)(krppcu_rnd(&g) % 3), ev = (int)(krppcu_rnd(&g) & 3), cclr = (int)(krppcu_rnd(&g) & 1);
			const int form = (int)(krppcu_rnd(&g) % RD_N), br = (int)(krppcu_rnd(&g) % 3);	/* bt, bt/s, bf */
			const int rd = form == RD_R0 ? 1 : 0, tirq = (int)(krppcu_rnd(&g) & 1);
			const u8 mask = masks[krppcu_rnd(&g) % 5];
			const u32 d1 = krppcu_rnd(&g) % 41, d2 = krppcu_rnd(&g) % 41;
			/* features: clock, event, interrupt on, counter clear */
			const u32 feat = 1u << cks | 1u << (3 + ev) | 1u << (7 + tirq) | 1u << (9 + cclr);
			SH2_struct *const x = &run.m;
			int i;
			u64 got;

			kla_init(&a, CODE);
			kla_label(&a, 0);
			switch (form) {
			case RD_AT: kla_w(&a, SH_MOVBL(2, 0)); break;		/* mov.b @R2,R0 (R2 FFFFFE11) */
			case RD_GBR: kla_w(&a, 0xC411u); break;			/* mov.b @(0x11,GBR),R0 */
			default: kla_w(&a, SH_RMN(0x000Cu, 2, 1)); break;	/* mov.b @(R0,R2),R1 (R0 0x11, R2 FFFFFE00) */
			}
			if (krppcu_rnd(&g) & 1)
				kla_w(&a, SH_ADDI(1, 4));
			if (rd)
				kla_w(&a, SH_TST(5, 1));			/* R5 the mask */
			else if (krppcu_rnd(&g) & 1)
				kla_w(&a, SH_TSTI(mask));
			else {
				kla_w(&a, SH_ANDI(mask));
				kla_w(&a, SH_TST(0, 0));
			}
			kla_br(&a, br == 0 ? SH_BT : br == 1 ? SH_BTS : SH_BF, 0);	/* bt: while clear; bf: while set */
			if (br == 1)
				kla_w(&a, krppcu_rnd(&g) & 1 ? SH_ADDI(1, 4) : SH_NOP);
			in_hi = a.base + 2u * (u32)a.n;
			kla_w(&a, SH_ADDI(1, 3));			/* seen: counted, flags cleared (a byte store of R6), again */
			kla_w(&a, SH_RMN(0x2000u, 6, 12));		/* mov.b R6,@R12 (R12 FFFFFE11) */
			kla_br(&a, SH_BRA, 0);
			kla_w(&a, SH_NOP);
			kla_init(&c2, HANDLER);			/* the handler: logs the stacked PC, reads and clears the flags */
			kla_w(&c2, 0x2F06);				/* mov.l R0,@-R15 */
			kla_w(&c2, 0x50F1);				/* mov.l @(4,R15),R0 */
			kla_w(&c2, SH_MOVLSD(0, KL_DEV_LOG / 4, 13));
			kla_w(&c2, SH_MOVBL(12, 0));			/* FTCSR read: FTCSRM clear */
			kla_w(&c2, SH_RMN(0x2000u, 6, 12));
			kla_w(&c2, 0x60F6);				/* mov.l @R15+,R0 */
			kla_w(&c2, SH_RTE);
			kla_w(&c2, SH_NOP);
			if (kla_end(&a) || kla_end(&c2)) {
				r->bad = 1;
				break;
			}
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			kla_put(&c2);
			vectors(HANDLER);
			memset(&kl_device, 0, sizeof(kl_device));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0);
			run.full = 1;
			for (i = 0; i < 15; i++)
				x->regs.R[i] = krppcu_rnd(&g);
			x->regs.R[0] = 0x11;
			x->regs.R[2] = form == RD_AT ? 0xFFFFFE11u : 0xFFFFFE00u;
			x->regs.GBR = 0xFFFFFE00u;
			x->regs.R[5] = mask;
			x->regs.R[6] = (u32)cclr;
			x->regs.R[12] = 0xFFFFFE11u;
			x->regs.R[13] = KL_DEV;
			x->regs.VBR = VBR_AT;
			memset(&x->onchip, 0, sizeof(x->onchip));
			x->onchip.TCR = (u8)cks;
			x->frc.shift = 3 + 2 * (u32)cks;
			x->frc.leftover = krppcu_rnd(&g) & ((1u << x->frc.shift) - 1);
			x->frtcycles = x->cycles - krppcu_rnd(&g) % 300;
			x->divcycles = x->wdtcycles = x->cycles;
			x->wdt.isenable = 0;
			x->intPriority = 0;
			x->intc.irl = x->intc.nmi = 0;
			x->onchip.FTCSR = (u8)cclr;
			switch (ev) {
			case 0:		/* compare match A d1 ticks on (with counter clear: again every OCRA + 1 ticks) */
				x->onchip.FRC.all = (u16)(cclr ? krppcu_rnd(&g) % 32 : krppcu_rnd(&g) % 0xFF00);
				x->onchip.OCRA = (u16)(x->onchip.FRC.all + d1);
				x->onchip.OCRB = (u16)(x->onchip.FRC.all - 1);
				break;
			case 1:		/* compare match B */
				x->onchip.FRC.all = (u16)(krppcu_rnd(&g) % 0xFF00);
				x->onchip.OCRB = (u16)(x->onchip.FRC.all + d1);
				x->onchip.OCRA = (u16)(x->onchip.FRC.all - 1);
				break;
			case 2:		/* overflow */
				x->onchip.FRC.all = (u16)(0xFFFF - d1);
				x->onchip.OCRA = x->onchip.OCRB = (u16)(x->onchip.FRC.all - 1);
				break;
			default:	/* A and B both near */
				x->onchip.FRC.all = (u16)(krppcu_rnd(&g) % 0xFF00);
				x->onchip.OCRA = (u16)(x->onchip.FRC.all + d1);
				x->onchip.OCRB = (u16)(x->onchip.FRC.all + d2);
				break;
			}
			x->onchip.TIER = (u8)(1 | (tirq ? 0x0A : 0) | (krppcu_rnd(&g) & 4));	/* OCIA, OVI (OCIB: no source here) */
			x->onchip.IPRB = (u16)((1 + krppcu_rnd(&g) % 15) << 8);
			x->onchip.VCRC = 0x6061;
			x->onchip.VCRD = 0x6200;
			/* the level unmasked (taken) or not (pending: no closed form may run past it either) */
			x->regs.SR.all = krppcu_rnd(&g) & 1 ? 0xF0 : 0;
			budgets(&g, (int)(t % 3));
			in_lo = CODE;
			run.between = between_count;
			snprintf(what, sizeof(what), "F4Lc:seed=%u:t=%u:cks=%d:ev=%d:cclr=%d:tirq=%d:form=%d:br=%d:mask=%02x", seed + s,
				 t, cks, ev, cclr, tirq, form, br, mask);
			got = both_keys(r, modes, what, &limited);
			tried |= feat;
			if (got)
				closed_on |= feat;
			closed += got;
			ints += kl_device.nlog;
			progs++;
		}
	}
	kl_dev_off();
	krppcu_note(r, "programs=%u interrupts=%u slices_ending_in_the_loop=%llu", progs, ints, (unsigned long long)in_loop);
	if (tried != (1u << 11) - 1 || !ints || !in_loop)
		r->bad = 1;
	if (modes & 2) {
		krppcu_note(r, "closed_forms=%llu timer_limited=%llu", (unsigned long long)closed, (unsigned long long)limited);
		if (!closed || closed_on != tried || !limited)
			krppcu_fail(r, "F4Lc without_a_closed_form=%03x timer_limited=%llu", (unsigned)(tried & ~closed_on),
				    (unsigned long long)limited);
	}
}

//////////////////////////////////////////////////////////////////////////////
// F4Ld: what changes a polled word comes only between slices (or ends the slice): the other CPU's store, the span
// scheduler's store log redone between the pieces of a slice (kr_wl_redo, into code too), DMA writes between slices,
// the on-chip DMA at slice ends, interrupts raised at a slice's start, a slice cut short (kr_cut, KL_DEV_CUT)

enum { LD_OTHER, LD_WLOG, LD_DMAW, LD_ONCHIP, LD_INT, LD_CUT, LD_N };
static const char *const ld_name[LD_N] = { "other_cpu", "store_log", "dma_write", "onchip_dma", "interrupt", "cut" };
#define LD_A 0x0600A800u	/* the polled long */
#define LD_SRC 0x0600B000u	/* the on-chip DMA's source */
#define LD_CODEW (CODE + 0x200u)	/* a word on the loop's page no program runs */

static struct { int sc, n; u32 salt; } ld;

static void between_ld(kl_run *q, int core, int slice)
{
	const u32 v = (ld.salt ^ (u32)slice * 0x9E3779B9u) | 1u;
	(void)q;
	count_in(core);
	if (slice == 0)
		ld.n = 0;		/* each run redoes the log from its start */
	switch (ld.sc) {
	case LD_WLOG:
		if (slice % 3 == 1 && ld.n < kr_wl_n)
			kr_wl_redo(ld.n++);
		break;
	case LD_DMAW:
		if (slice % 4 == 2)
			DMAMappedMemoryWriteLong(LD_A, slice % 8 == 2 ? v : 0);
		if (slice % 7 == 5)
			DMAMappedMemoryWriteWord(LD_CODEW, (u16)v);	/* into the loop's page: its blocks told of it */
		break;
	case LD_INT:
		if (slice % 5 == 3)
			SH2IntcSetIrl(MSH2, (u8)(1 + v % 15), 0);
		if (slice % 9 == 4)
			T2WriteLong(HighWram, LD_A & 0xFFFFF, v);
		break;
	case LD_CUT:
		if (slice % 3 == 2)
			T2WriteLong(HighWram, LD_A & 0xFFFFF, v);
		break;
	}
}

/* the master's poll: until the long at R2 is not 0, R4 counted in the slot; then counted in R3, the word cleared (a
   store of R7 = 0) and again; cut: before each poll a store to KL_DEV_CUT ends the slice R6 cycles on */
static void ld_master(int cut)
{
	kla_init(&a, CODE);
	kla_label(&a, 1);
	if (cut) {
		kla_w(&a, SH_MOVLSD(6, KL_DEV_CUT / 4, 13));
		kla_w(&a, SH_ADDI(29, 6));
	}
	kla_label(&a, 0);
	kla_w(&a, SH_MOVLL(2, 0));
	kla_w(&a, SH_TST(0, 0));
	kla_br(&a, SH_BTS, 0);
	kla_w(&a, SH_ADDI(1, 4));
	in_hi = a.base + 2u * (u32)a.n;
	kla_w(&a, SH_ADDI(1, 3));
	kla_w(&a, SH_MOVLS(7, 2));
	kla_br(&a, SH_BRA, 1);
	kla_w(&a, SH_NOP);
}

void krppcu_F4Ld(struct krppcu_res *r, uint32_t seed)
{
	const int modes = krppcu_f4l_modes(r);
	krppcu_rng g;
	unsigned s, t, progs = 0;
	u64 closed[LD_N] = { 0 }, done[LD_N] = { 0 };
	unsigned ints = 0;
	char what[100];
	int sc;

	if (!modes)
		return;
	in_loop = 0;
	kl_dev_on();
	kl_cuts = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(180); t++) {
			SH2_struct *const x = &run.m;
			int i;
			sc = (int)(t % LD_N);
			ld.sc = sc;
			ld.n = 0;
			ld.salt = krppcu_rnd(&g);
			ld_master(sc == LD_CUT);
			if (sc == LD_ONCHIP) {	/* the DMA started first: a store of R7 to CHCR0 (R10), its last long not 0 */
				kla_init(&a, CODE);
				kla_w(&a, SH_MOVLS(7, 10));
				kla_label(&a, 0);
				kla_w(&a, SH_MOVLL(2, 0));
				kla_w(&a, SH_TST(0, 0));
				kla_br(&a, SH_BTS, 0);
				kla_w(&a, SH_ADDI(1, 4));
				in_hi = a.base + 2u * (u32)a.n;
				kla_w(&a, SH_ADDI(1, 3));
				kla_w(&a, SH_SELF);
				kla_w(&a, SH_NOP);
			}
			kla_init(&c2, HANDLER);
			if (sc == LD_OTHER) {	/* the slave: a count loop, then a store into the master's word, again */
				kla_init(&c2, 0x0600C000u);
				kla_label(&c2, 0);
				kla_w(&c2, SH_DT(8));
				kla_br(&c2, SH_BF, 0);
				kla_w(&c2, SH_MOVLS(5, 2));
				kla_w(&c2, SH_ADDI(1, 5));
				kla_w(&c2, SH_MOV(9, 8));
				kla_br(&c2, SH_BRA, 0);
				kla_w(&c2, SH_NOP);
			} else {		/* the handler: logs the stacked PC, takes the level back (R11 = 0 to KL_DEV_IRL) */
				kla_w(&c2, 0x2F06);
				kla_w(&c2, 0x50F1);
				kla_w(&c2, SH_MOVLSD(0, KL_DEV_LOG / 4, 13));
				kla_w(&c2, SH_MOVLSD(11, KL_DEV_IRL / 4, 13));
				kla_w(&c2, 0x60F6);
				kla_w(&c2, SH_RTE);
				kla_w(&c2, SH_NOP);
			}
			if (kla_end(&a) || kla_end(&c2)) {
				r->bad = 1;
				break;
			}
			in_lo = kla_at(&a, 0);
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			kla_put(&c2);
			vectors(HANDLER);
			if (sc == LD_ONCHIP) {
				const unsigned n = 2 + krppcu_rnd(&g) % 60;
				for (i = 0; i < (int)n; i++)
					T2WriteLong(HighWram, (LD_SRC & 0xFFFFF) + 4u * (u32)i, i == (int)n - 1 ? krppcu_rnd(&g) | 1 : 0);
				ld.n = (int)n;
			}
			if (sc == LD_WLOG) {	/* the log: values for the polled long (0 or not), one store into the loop's page */
				kr_wl_n = 2 + (int)(krppcu_rnd(&g) % 12);
				for (i = 0; i < kr_wl_n; i++) {
					kr_wl_ent *const e = &kr_wl[i];
					const u32 v = krppcu_rnd(&g) & 1 ? krppcu_rnd(&g) : 0;
					const int code = i == kr_wl_n / 2;
					memset(e, 0, sizeof(*e));
					e->addr = (code ? LD_CODEW : LD_A) & 0xFFFFF;
					e->size = code ? 2 : 4;
					e->t = (u32)i * 10;
					e->newb[0] = (u8)(v >> 24); e->newb[1] = (u8)(v >> 16); e->newb[2] = (u8)(v >> 8); e->newb[3] = (u8)v;
				}
			}
			lastHWRamBankCol = krppcu_rnd(&g) & 0x3FF;
			memset(&kl_device, 0, sizeof(kl_device));
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, 0x0600C000u);
			for (i = 0; i < 15; i++)
				x->regs.R[i] = krppcu_rnd(&g);
			x->regs.R[2] = LD_A;
			x->regs.R[6] = krppcu_rnd(&g) % 200;
			x->regs.R[7] = 0;
			x->regs.R[11] = 0;
			x->regs.R[13] = KL_DEV;
			x->regs.VBR = VBR_AT;
			x->intc.irl = x->intc.nmi = 0;
			x->intPriority = 0;
			x->regs.SR.all = (krppcu_rnd(&g) % 15) << 4;
			if (sc == LD_OTHER) {
				run.two = 1;
				run.s.regs.R[2] = LD_A;
				run.s.regs.R[5] = 1 + (krppcu_rnd(&g) & 0xFFFF);
				run.s.regs.R[8] = run.s.regs.R[9] = 20 + krppcu_rnd(&g) % 400;
			}
			if (sc == LD_ONCHIP) {
				run.full = 1;
				memset(&x->onchip, 0, sizeof(x->onchip));
				x->frc.shift = 3;
				x->frtcycles = x->divcycles = x->wdtcycles = x->cycles;
				x->wdt.isenable = 0;
				x->onchip.TIER = 1;
				x->onchip.DMAOR = 1;
				x->onchip.SAR0 = LD_SRC;
				x->onchip.TCR0 = (u32)ld.n;
				x->onchip.DAR0 = LD_A - 4u * (u32)(ld.n - 1);
				x->dma_ch0.copy_clock = x->dma_ch1.copy_clock = 0;
				x->regs.R[7] = 0x5801;		/* destination and source incremented, longs, enabled */
				x->regs.R[10] = 0xFFFFFF8Cu;
			}
			budgets(&g, (int)(t / LD_N % 3));
			run.between = between_ld;
			snprintf(what, sizeof(what), "F4Ld:%s:seed=%u:t=%u", ld_name[sc], seed + s, t);
			ld.n = 0;
			closed[sc] += both_keys(r, modes, what, NULL);
			done[sc]++;
			if (sc == LD_INT)
				ints += kl_device.nlog;
			kr_wl_n = 0;
			progs++;
		}
	}
	kl_dev_off();
	krppcu_note(r, "programs=%u slices_ending_in_the_loop=%llu cuts=%u interrupts=%u", progs, (unsigned long long)in_loop,
		    (unsigned)kl_cuts, ints);
	for (sc = 0; sc < LD_N; sc++)
		if (!done[sc] || !in_loop || !kl_cuts || !ints)
			r->bad = 1;
	if (modes & 2) {
		krppcu_note(r, "closed_forms=%llu,%llu,%llu,%llu,%llu,%llu", (unsigned long long)closed[0], (unsigned long long)closed[1],
			    (unsigned long long)closed[2], (unsigned long long)closed[3], (unsigned long long)closed[4],
			    (unsigned long long)closed[5]);
		for (sc = 0; sc < LD_N; sc++)
			if (!closed[sc])
				krppcu_fail(r, "F4Ld %s no_closed_form", ld_name[sc]);
	}
}

//////////////////////////////////////////////////////////////////////////////
// F4Le: loops F4L must leave as they are, each next to its twin without the offending instruction (a nop there):
// a store, a device read, an SR write, a second read of a word that changes, a counter that does not move by a constant,
// a call, a poll whose only read is a device (its twin reads Work RAM), a store in the delay slot. The same results as the interpreter both ways; with f4l=1 no closed form in the loop, and one in its twin.

enum { LE_STORE, LE_DEVICE, LE_SR, LE_TWO, LE_UNEVEN, LE_CALL, LE_DEVPOLL, LE_SLOT, LE_N };
static const char *const le_name[LE_N] = { "store", "device_read", "sr_write", "two_reads", "uneven_counter", "call", "device_poll", "slot_store" };
#define LE_B (LD_A + 0x100u)	/* the second word (stores, second reads) */

static void between_le(kl_run *q, int core, int slice)
{
	(void)q;
	count_in(core);
	T2WriteLong(HighWram, LE_B & 0xFFFFF, (u32)slice * 0x01010101u);	/* the second word moves every slice */
	if (slice == wr.at[1])
		T2WriteLong(HighWram, LD_A & 0xFFFFF, wr.v[1]);
}

void krppcu_F4Le(struct krppcu_res *r, uint32_t seed)
{
	const int modes = krppcu_f4l_modes(r);
	krppcu_rng g;
	unsigned s, t, progs = 0;
	u64 twin[LE_N] = { 0 }, taken[LE_N] = { 0 };
	char what[100];
	int k;

	if (!modes)
		return;
	in_loop = 0;
	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(120); t++) {
			const int kind = (int)(t % LE_N), before = (int)(krppcu_rnd(&g) & 1);
			const u32 exit_at = krppcu_rnd(&g), exit_v = krppcu_rnd(&g) | 1, q_seed = krppcu_rnd(&g);
			int tw;
			for (tw = 0; tw < 2; tw++) {	/* the loop, then its twin */
				static const u16 off[LE_N] = { SH_MOVLS(5, 6), SH_MOVLL(13, 7), SH_LDCSR(12), SH_MOVLL(6, 7), SH_SHLL(4), 0, SH_NOP, SH_NOP };
				SH2_struct *const x = &run.m;
				krppcu_rng gq;
				u64 got;
				int i;
				kla_init(&a, CODE);
				kla_label(&a, 0);
				if (before && kind != LE_CALL)
					kla_w(&a, tw ? SH_NOP : off[kind]);
				kla_w(&a, SH_MOVLL(2, 0));
				if (!before && kind != LE_CALL)
					kla_w(&a, tw ? SH_NOP : off[kind]);
				kla_w(&a, kind == LE_DEVPOLL ? SH_CMPPZ(0) : SH_TST(0, 0));
				if (kind == LE_CALL) {
					if (tw)
						kla_w(&a, SH_NOP);
					else
						kla_br(&a, SH_BSR, 1);
					kla_w(&a, SH_NOP);
				}
				kla_br(&a, SH_BTS, 0);
				kla_w(&a, kind == LE_SLOT && !tw ? SH_MOVLS(5, 6) : SH_ADDI(1, 4));	/* slot_store: the store in the slot */
				in_hi = a.base + 2u * (u32)a.n;
				kla_w(&a, SH_ADDI(1, 3));
				kla_w(&a, SH_SELF);
				kla_w(&a, SH_NOP);
				kla_label(&a, 1);
				kla_w(&a, SH_RTS);
				kla_w(&a, SH_NOP);
				if (kla_end(&a)) {
					r->bad = 1;
					break;
				}
				in_lo = CODE;
				memset(HighWram, 0, 0x100000);
				kla_put(&a);
				memset(&kl_device, 0, sizeof(kl_device));
				kl_image();
				memset(&run, 0, sizeof(run));
				kl_start(&run, CODE, 0);
				krppcu_rng_seed(&gq, q_seed);
				for (i = 0; i < 15; i++)
					x->regs.R[i] = krppcu_rnd(&gq);
				x->regs.R[2] = kind == LE_DEVPOLL && !tw ? KL_DEV : LD_A;	/* device_poll: the only read is the device's */
				x->regs.R[6] = LE_B;
				x->regs.R[12] = 0xF0;
				x->regs.R[13] = KL_DEV;
				x->isAccessingCPUBUS = (u8)(krppcu_rnd(&gq) & 1);
				budgets(&gq, (int)(t / LE_N % 3));
				wr.at[1] = exit_at & 1 ? (int)(exit_at % (u32)run.slices) : -1;
				wr.v[1] = exit_v;
				run.between = between_le;
				snprintf(what, sizeof(what), "F4Le:%s:%s:before=%d:seed=%u:t=%u", le_name[kind], tw ? "twin" : "loop",
					 before, seed + s, t);
				got = both_keys(r, modes, what, NULL);
				if (tw)
					twin[kind] += got;
				else if (got) {
					taken[kind] += got;
					krppcu_fail(r, "%s:f4l=1 closed_forms=%llu", what, (unsigned long long)got);
				}
			}
			progs++;
		}
	}
	kl_dev_off();
	krppcu_note(r, "programs=%u slices_ending_in_the_loop=%llu", progs, (unsigned long long)in_loop);
	if (progs < LE_N || !in_loop)
		r->bad = 1;
	if (modes & 2) {
		krppcu_note(r, "twin_closed_forms=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu", (unsigned long long)twin[0], (unsigned long long)twin[1],
			    (unsigned long long)twin[2], (unsigned long long)twin[3], (unsigned long long)twin[4], (unsigned long long)twin[5], (unsigned long long)twin[6], (unsigned long long)twin[7]);
		for (k = 0; k < LE_N; k++)
			if (!twin[k])
				krppcu_fail(r, "F4Le twin_of_%s no_closed_form", le_name[k]);
	}
}

//////////////////////////////////////////////////////////////////////////////
// F4Lf: logs replayed (H16) on the interpreter and on the recompiler (jump cache on and off) at each key: a log made
// here of both CPUs polling (the master Work RAM that DMA writes between slices, the slave FTCSR with counter clear),
// recorded on the interpreter and on the recompiler (the logs must be the same bytes), and the own programs' logs
// (play/, P3: device polls, which F4L leaves). The games' logs are local: krppc_unit -g <log> -b <bios> [-k f4l=N].

#define LF_LOG (1u << 20)
#define LF_SLICES 160

static void between_lf(int i)
{
	if (i % 6 == 4)
		DMAMappedMemoryWriteLong(LD_A, (u32)i * 0x10001u | 1u);
}

/* a replay at the key's halves; returns the closed forms of the f4l=1 runs */
static u64 replay(struct krppcu_res *r, int modes, const char *name, const uint8_t *log, uint32_t n)
{
	krppcu_play_stats st;
	const int jc = krppc_jump_cache;
	char d[200];
	u64 got = 0;
	int v, m;
	for (m = 0; m < 2; m++) {
		int old;
		if (!(modes >> m & 1))
			continue;
		old = krppcu_f4l_set(m);
		for (v = 0; v < 3; v++) {
			const u64 c0 = krppcu_f4l_closed();
			if (v == 0 && m == 1)
				continue;	/* (the interpreter has no key) */
			krppc_jump_cache = v == 1 ? 1 : v == 2 ? 0 : jc;
			snprintf(krppcu_where, sizeof(krppcu_where), "F4Lf %s run=%d f4l=%d", name, v, m);
			r->n++;
			if (krppcu_play(log, n, v ? KRPPCU_JIT : KRPPCU_INTERP, &st, d, sizeof(d)))
				krppcu_fail(r, "F4Lf:%s:%s:jc=%d:f4l=%d core:log %s", name, v ? "jit" : "interpreter", krppc_jump_cache, m, d);
			if (m == 0 && krppcu_f4l_closed() != c0)
				krppcu_fail(r, "F4Lf:%s closed_form_with_f4l=0", name);
			if (m == 1)
				got += krppcu_f4l_closed() - c0;
			krppc_jump_cache = jc;
		}
		krppcu_f4l_set(old);
	}
	return got;
}

void krppcu_F4Lf(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct keep[2], m0, s0;
	static u32 q[LF_SLICES];
	const int modes = krppcu_f4l_modes(r);
	const krppcu_log_file *l;
	uint8_t *li = NULL, *lj = NULL, *hw = NULL, *lw = NULL;
	krppcu_rng g;
	unsigned t, logs = 0;
	u64 own = 0, p3 = 0;
	int i;

	if (!modes)
		return;
	in_loop = 0;
#if !KR_MEASURE
	(void)seed; (void)g; (void)t; (void)l; (void)i; (void)own; (void)p3; (void)logs;
	r->skip = "built_without_the_measurement";
	return;
#else
	if (!(li = malloc(LF_LOG)) || !(lj = malloc(LF_LOG)) || !(hw = calloc(1, 0x100000)) || !(lw = calloc(1, 0x100000))) {
		free(li); free(lj); free(hw);
		r->skip = "no_memory";
		return;
	}
	memcpy(&keep[0], MSH2, sizeof(keep[0]));
	memcpy(&keep[1], SSH2, sizeof(keep[1]));
	kl_dev_on();
	for (t = 0; t < krppcu_seeds * krppcu_n(4); t++) {
		uint32_t ni, nj;
		int m;
		krppcu_rng_seed(&g, seed + t);
		/* the master: ld_master's poll; the slave: an FTCSR poll (F4Lc's, bt, counter clear) */
		ld_master(0);
		kla_init(&c2, 0x0600C000u);
		kla_label(&c2, 0);
		kla_w(&c2, SH_MOVBL(2, 0));
		kla_w(&c2, SH_TSTI(0x08));
		kla_br(&c2, SH_BTS, 0);
		kla_w(&c2, SH_ADDI(1, 4));
		kla_w(&c2, SH_ADDI(1, 3));
		kla_w(&c2, SH_RMN(0x2000u, 6, 12));
		kla_br(&c2, SH_BRA, 0);
		kla_w(&c2, SH_NOP);
		if (kla_end(&a) || kla_end(&c2)) {
			r->bad = 1;
			break;
		}
		memset(HighWram, 0, 0x100000);
		memset(LowWram, 0, 0x100000);
		kla_put(&a);
		kla_put(&c2);
		memcpy(hw, HighWram, 0x100000);
		memcpy(lw, LowWram, 0x100000);
		memcpy(&m0, &krppcu_ctx0[0], sizeof(m0));
		memcpy(&s0, &krppcu_ctx0[1], sizeof(s0));
		for (i = 0; i < 15; i++) {
			m0.regs.R[i] = krppcu_rnd(&g);
			s0.regs.R[i] = krppcu_rnd(&g);
		}
		m0.regs.PC = CODE;
		m0.regs.R[2] = LD_A;
		m0.regs.R[7] = 0;
		m0.regs.SR.all = s0.regs.SR.all = 0xF0;
		m0.cycles = s0.cycles = 0;
		s0.regs.PC = 0x0600C000u;
		s0.regs.R[2] = 0xFFFFFE11u;
		s0.regs.R[6] = 1;
		s0.regs.R[12] = 0xFFFFFE11u;
		memset(&s0.onchip, 0, sizeof(s0.onchip));
		s0.onchip.TCR = (u8)(krppcu_rnd(&g) % 3);
		s0.frc.shift = 3 + 2 * (u32)s0.onchip.TCR;
		s0.frc.leftover = 0;
		s0.frtcycles = s0.divcycles = s0.wdtcycles = 0;
		s0.wdt.isenable = 0;
		s0.onchip.TIER = 1;
		s0.onchip.FTCSR = 1;
		s0.onchip.OCRA = (u16)(8 + krppcu_rnd(&g) % 60);
		s0.onchip.OCRB = 0xFFFF;
		s0.intPriority = m0.intPriority = 0;
		s0.intc.irl = m0.intc.irl = 0;
		for (i = 0; i < LF_SLICES; i++)
			q[i] = 1 + krppcu_rnd(&g) % ((const u32[]){ 8, 64, 200, 900 })[krppcu_rnd(&g) & 3];
		snprintf(krppcu_where, sizeof(krppcu_where), "F4Lf record t=%u", t);
		r->n++;
		ni = krppcu_record(KRPPCU_INTERP, hw, lw, &m0, &s0, q, LF_SLICES, between_lf, li, LF_LOG);
		if (!ni) {
			krppcu_fail(r, "F4Lf:t=%u not_recorded", t);
			continue;
		}
		for (m = 0; m < 2; m++) {	/* recorded on the recompiler at each key: the same bytes */
			int old;
			if (!(modes >> m & 1))
				continue;
			old = krppcu_f4l_set(m);
			nj = krppcu_record(KRPPCU_JIT, hw, lw, &m0, &s0, q, LF_SLICES, between_lf, lj, LF_LOG);
			krppcu_f4l_set(old);
			r->n++;
			if (nj != ni || memcmp(li, lj, ni))
				krppcu_fail(r, "F4Lf:t=%u:f4l=%d logs_of_the_two_cores_differ size=%u:%u", t, m, (unsigned)ni, (unsigned)nj);
		}
		{
			char name[32];
			u64 got;
			snprintf(name, sizeof(name), "own_t=%u", t);
			got = replay(r, modes, name, li, ni);
			own += got;
			if ((modes & 2) && !got)
				krppcu_fail(r, "F4Lf:%s f4l=1 no_closed_form", name);
		}
		logs++;
	}
	kl_dev_off();
	for (l = krppcu_logs; l->name; l++) {	/* P3's logs */
		p3 += replay(r, modes, l->name, l->at, (uint32_t)(l->end - l->at));
		logs++;
	}
	free(li);
	free(lj);
	free(hw);
	free(lw);
	krppcu_core_init();
	memcpy(MSH2, &keep[0], sizeof(keep[0]));
	memcpy(SSH2, &keep[1], sizeof(keep[1]));
	krppcu_note(r, "logs=%u", logs);
	if (modes & 2)
		krppcu_note(r, "closed_forms_own=%llu closed_forms_p3=%llu", (unsigned long long)own, (unsigned long long)p3);
#endif
}
