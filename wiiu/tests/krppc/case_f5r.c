/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F5r: F5, a discarded compiled block taken back without a compile (krblk.h krblk_revive, krblk.c blk_revive), checked
 * through the dispatcher against the interpreter (krppcu_loop.h). A loop at CODE goes on to the block at NEXT; per scenario:
 *   hook   every fourth turn the test device raises an interrupt (decodeInt / outOfInt placed and taken away by the
 *          interpreter in revived blocks), and between slices an interrupt-return / decode / foreign entry is written into
 *          NEXT's first entry and taken away: the block comes back revived (>= 10)
 *   half   every fourth turn a store changes NEXT's second word (add R4,R5 <-> add R6,R5); byte: its first word's low
 *          byte (add #1 <-> add #2): never revived, every such lookup a miss (>= 5); dslot: the delay slot of
 *          NEXT's bra (nop <-> add #1,R6), its words the same, the bra discarded between slices: never revived (the delay-slot compare), a miss
 *   links  between slices both blocks are discarded, CODE's first or NEXT's first (its old links point at a block
 *          discarded since): both revived, links made again
 *   flush  NEXT discarded between slices, every sixth slice the block cache flushed right after, or (in turn) every
 *          block discarded and the code area emptied alone (krppc_reset, as the unit helpers do): nothing revived in the
 *          next slice, revived otherwise
 *   sweep  a ladder of 40 blocks after NEXT, interrupts as in hook (returns into blocks: new starts), a pool of 64 blocks
 *          (sweeps, evictions): blocks revived, a swept slot never
 *   two    both CPUs run the loop and raise their own interrupts; hooks in both tables: each CPU revives its own blocks
 *   poll   (F4L with F5) a Work RAM poll loop (mov.l @R9,R0; tst R0,R0; bt/s; add #1,R4) with an F4L closed form, discarded
 *          after every slice and revived in the next; every seventh slice the polled long set (both cores): the loop
 *          leaves, counts, clears it, polls again. ftcsr: an FTCSR poll (NiGHTS's shape, mov.b @R2,R0; tst #8,R0; bt/s;
 *          add #1,R4) with compare match A and counter clear, the loop and its exit block discarded in turn: closed
 *          forms cut by the timer in revived code. Both at f4l=0 and 1 (krppcu_f4l_modes); f4l=1 needs closed forms
 *          in revived blocks (>= 10, with >= 10 revives), f4l=0 none
 * Every scenario runs with F5 on (the counts above must be reached: it cannot pass without reviving) and off (nothing
 * revived, the same results). After every slice of the JIT run, besides the jump cache (kl_jc_audit): every live block
 * is the one the table finds at its PC, every record in its list of incoming jumps is a linked jump to it, and every
 * live block's jump out is either linked (the word a branch to a live block of its CPU and PC, the record
 * in that block's list) or its own unlinked word. */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "krppc_int.h"
#include "memory.h"

#define CODE 0x06030000u
#define NEXT 0x06030040u
#define LADDER 0x06030800u
#define LADDER_N 40
#define VTAB 0x06038000u
#define HANDLER 0x06039000u

enum { SC_HOOK, SC_HALF, SC_BYTE, SC_DSLOT, SC_LINKS, SC_FLUSH, SC_SWEEP, SC_TWO, SC_POLL, SC_FTCSR, SC_N };
static const char *const s_name[SC_N] = { "hook", "half", "byte", "dslot", "links", "flush", "sweep", "two", "poll", "ftcsr" };
#define POLLW 0x06034000u	/* the long the poll scenario reads */
#define SH_TST(m, n) SH_RMN(0x2008u, m, n)
#define SH_TSTI(i) ((u16)(0xC800u | ((i) & 0xFF)))
static u32 poll_out;	/* the poll scenarios' exit block (after the loop) */

static kla prog;
static kl_run run;
static char bad[160];
static unsigned flush_checks, swept_seen;
static int flush_slice;
static u32 rev_at_flush;

#ifndef LNK_LINKED
#define LNK_LINKED 0x80000000u
#endif

static u32 revived(void)
{
	return krblk_revived[0] + krblk_revived[1];
}

/* the audit of the links and the tables (see above) */
static int link_audit(char *d, unsigned size)
{
	u32 bytes, n, i, k, rec, steps;
	krblk *pool = krblk_pool_base(&bytes);

	if (!pool || !krppc_cc_used)
		return 0;
	n = krblk_pool_used();
	for (i = 1; i < n; i++) {
		const krblk *b = &pool[i];
		if (!b->code)
			continue;
		if (!b->dead) {
			if (krblk_at(b->cpu ? SSH2 : MSH2, b->pc) != b) {
				snprintf(d, size, "table:slot=%u:cpu%u:%08x", (unsigned)i, (unsigned)b->cpu, (unsigned)b->pc);
				return 1;
			}
			for (rec = b->in_head, steps = 0; rec; steps++) {
				const u32 *L;
				if (steps > 2 * n || ((rec - 1) >> 1) >= n) {
					snprintf(d, size, "in_list_broken:slot=%u", (unsigned)i);
					return 1;
				}
				L = pool[(rec - 1) >> 1].link[(rec - 1) & 1];
				if (!(L[LNK_SITE] & LNK_LINKED) || L[LNK_TGT] != i) {
					snprintf(d, size, "in_list_record:slot=%u:rec=%x", (unsigned)i, (unsigned)rec);
					return 1;
				}
				rec = L[LNK_NEXT];
			}
		}
		if (b->dead)
			continue;	/* its jumps matter once it is live again (a revive); its code may be gone (a code-area reset) */
		for (k = 0; k < 2; k++) {
			const u32 *L = b->link[k];
			const u32 site = L[LNK_SITE] & ~LNK_LINKED;
			u32 word, want, found = 0;
			const krblk *t;
			if (!site)
				continue;
			word = krppc_cc_host[site];
			if (!(L[LNK_SITE] & LNK_LINKED)) {
				if (word != L[LNK_ORIG]) {
					snprintf(d, size, "unlinked_word:slot=%u:k=%u:%s", (unsigned)i, (unsigned)k, b->dead ? "dead" : "live");
					return 1;
				}
				continue;
			}
			t = L[LNK_TGT] < n ? &pool[L[LNK_TGT]] : NULL;
			if (!t || t->dead || !t->code || t->cpu != b->cpu || t->pc != L[LNK_PC]) {
				snprintf(d, size, "linked_to_no_block:slot=%u:k=%u:%s", (unsigned)i, (unsigned)k, b->dead ? "dead" : "live");
				return 1;
			}
			want = 0x48000000u | (((u32)(uintptr_t)t->code - (krppc_cc_base + site * 4)) & 0x03FFFFFCu);
			if (word != want) {
				snprintf(d, size, "linked_word:slot=%u:k=%u", (unsigned)i, (unsigned)k);
				return 1;
			}
			for (rec = t->in_head, steps = 0; rec && steps <= 2 * n; steps++) {
				if (rec == ((i << 1) | k) + 1)
					found = 1;
				rec = pool[(rec - 1) >> 1].link[(rec - 1) & 1][LNK_NEXT];
			}
			if (!found) {
				snprintf(d, size, "linked_not_in_list:slot=%u:k=%u", (unsigned)i, (unsigned)k);
				return 1;
			}
		}
	}
	return 0;
}

/* a hook written into the entry of addr in that CPU's table and taken away, as the interpreter's hooks do */
static void poke(int cpu, u32 addr, int kind_of)
{
	const u32 idx = (addr >> 1) & (u32)krblk_interp.mask[6];
	opcode_func *e = &krblk_interp.code[cpu][6][idx];
	const opcode_func keep = *e;
	if (!keep || keep == krblk_interp.decode || keep == krblk_interp.out_of_int)
		return;
	*e = kind_of == 0 ? krblk_interp.out_of_int : kind_of == 1 ? krblk_interp.decode : (opcode_func)(void *)poke;
	krblk_touch(cpu, 6, idx);
	*e = keep;
}

static void between(kl_run *q, int core, int slice)
{
	const int s = *(const int *)q->arg;
	if (s == SC_POLL && slice % 7 == 6)
		T2WriteLong(HighWram, POLLW & 0xFFFFF, 1);	/* both cores: the loop leaves in the next slice */
	if (core != KRPPCU_JIT)
		return;
	switch (s) {
	case SC_HOOK:
		poke(0, NEXT, slice % 3);
		break;
	case SC_TWO:
		poke(0, NEXT, slice % 3);
		poke(1, NEXT, (slice + 1) % 3);
		break;
	case SC_DSLOT:	/* a delay-slot store discards nothing (the code checks the word): the bra discarded here */
		poke(0, NEXT + 8, 2);
		break;
	case SC_LINKS:
		if (slice & 1) {
			poke(0, CODE, 2);
			poke(0, NEXT, 2);
		} else {
			poke(0, NEXT, 2);
			poke(0, CODE, 2);
		}
		break;
	case SC_FLUSH:
		if (flush_slice >= 0 && slice == flush_slice + 1) {
			flush_checks++;
			if (revived() != rev_at_flush && !bad[0])
				snprintf(bad, sizeof(bad), "revived_after_flush:slice=%d", slice);
		}
		poke(0, NEXT, 2);
		if (slice % 12 == 3) {
			krblk_flush_all();
			flush_slice = slice;
			rev_at_flush = revived();
		} else if (slice % 12 == 9) {	/* the code area emptied alone, as the unit helpers do: every block dead first */
			u32 bytes, i, n = krblk_pool_used();
			krblk *pool = krblk_pool_base(&bytes);
			for (i = 1; pool && i < n; i++)
				if (!pool[i].dead)
					krblk_discard(&pool[i]);
			krppc_reset();
			flush_slice = slice;
			rev_at_flush = revived();
		}
		break;
	case SC_POLL:
		poke(0, CODE, 2);
		break;
	case SC_FTCSR:
		poke(0, slice & 1 ? poll_out : CODE, 2);
		break;
	case SC_SWEEP: {
		u32 bytes, i, n = krblk_pool_used();
		krblk *pool = krblk_pool_base(&bytes);
		for (i = 1; pool && i < n; i++)
			if (pool[i].dead && pool[i].swept)
				swept_seen++;
		poke(0, NEXT, 2);
		break;
	}
	default:
		break;
	}
}

static void hword(u32 at, u16 w)
{
	T2WriteWord(HighWram, at & 0xFFFFF, w);
}

static int program(int s)
{
	int i;
	kla_init(&prog, CODE);
	kla_label(&prog, 0);
	if (s == SC_POLL || s == SC_FTCSR) {
		if (s == SC_POLL) {
			kla_w(&prog, SH_MOVLL(9, 0));		/* mov.l @R9,R0 (POLLW) */
			kla_w(&prog, SH_TST(0, 0));
		} else {
			kla_w(&prog, SH_MOVBL(2, 0));		/* mov.b @R2,R0 (R2 FFFFFE11) */
			kla_w(&prog, SH_TSTI(8));		/* OCFA */
		}
		kla_br(&prog, SH_BTS, 0);
		kla_w(&prog, SH_ADDI(1, 4));
		poll_out = prog.base + 2u * (u32)prog.n;
		kla_w(&prog, SH_ADDI(1, 3));			/* seen: counted, cleared, again */
		kla_w(&prog, s == SC_POLL ? SH_MOVLS(8, 9) : SH_MOVBS(6, 12));	/* POLLW = R8 (0); FTCSR = R6 (CCLRA) */
		kla_br(&prog, SH_BRA, 0);
		kla_w(&prog, SH_NOP);
		return kla_end(&prog);
	}
	kla_w(&prog, SH_MOV(14, 0));
	kla_w(&prog, 0xC803);	/* tst #3,R0 */
	kla_br(&prog, SH_BF, 2);
	switch (s) {
	case SC_HOOK: case SC_TWO: case SC_SWEEP:
		kla_w(&prog, SH_MOVLS(10, 11));	/* the device raises an IRL interrupt of level R10 on this CPU */
		break;
	case SC_HALF: case SC_DSLOT:
		kla_w(&prog, SH_XOR(2, 1));
		kla_w(&prog, SH_MOVWS(1, 7));	/* NEXT + 2: add R4,R5 <-> add R6,R5; dslot: NEXT + 10, nop <-> add #1,R6 */
		break;
	case SC_BYTE:
		kla_w(&prog, SH_XOR(2, 1));
		kla_w(&prog, SH_MOVBS(1, 7));	/* NEXT + 1: add #1,R4 <-> add #2,R4 */
		break;
	default:
		break;
	}
	kla_label(&prog, 2);
	kla_br(&prog, SH_BRA, 1);
	kla_w(&prog, SH_NOP);
	kla_org(&prog, NEXT);
	kla_label(&prog, 1);
	kla_w(&prog, SH_ADDI(1, 4));
	kla_w(&prog, SH_ADD(4, 5));
	kla_w(&prog, SH_DT(14));
	kla_br(&prog, SH_BT, 9);
	kla_br(&prog, SH_BRA, s == SC_SWEEP ? 4 : 0);
	kla_w(&prog, SH_NOP);
	kla_label(&prog, 9);
	kla_w(&prog, SH_SELF);
	if (s == SC_SWEEP) {
		kla_org(&prog, LADDER);
		kla_label(&prog, 4);
		for (i = 0; i < LADDER_N; i++) {
			kla_w(&prog, SH_ADDI(1, 6));
			if (i + 1 < LADDER_N) {
				kla_br(&prog, SH_BRA, 10 + i);
				kla_w(&prog, SH_NOP);
				kla_label(&prog, 10 + i);
			} else {
				kla_br(&prog, SH_BRA, 0);
				kla_w(&prog, SH_NOP);
			}
		}
	}
	return kla_end(&prog);
}

static void start(kl_run *q, SH2_struct *c, int s, u32 stack)
{
	c->regs.SR.all = 0;
	c->regs.VBR = VTAB;
	c->regs.R[15] = stack;
	c->regs.R[14] = 2000;
	c->regs.R[10] = 8;
	c->regs.R[11] = KL_DEV + KL_DEV_IRL;
	c->regs.R[1] = s == SC_BYTE ? 0x01u : s == SC_DSLOT ? 0x0009u : 0x354Cu;
	c->regs.R[2] = s == SC_BYTE ? 0x03u : s == SC_DSLOT ? 0x7608u : 0x0020u;
	c->regs.R[7] = s == SC_BYTE ? NEXT + 1 : s == SC_DSLOT ? NEXT + 10 : NEXT + 2;
	c->intc.irl = 0;
	c->intPriority = 0;
	c->onchip.ICR = 0;
	if (s == SC_POLL || s == SC_FTCSR) {
		c->regs.SR.all = 0xF0;
		c->regs.R[8] = 0;
		c->regs.R[9] = POLLW;
		c->regs.R[2] = c->regs.R[12] = 0xFFFFFE11u;
		c->regs.R[6] = 1;
	}
	if (s == SC_FTCSR) {	/* clock 8, compare match A every 151 ticks with counter clear (FTCSR CCLRA), no interrupt */
		memset(&c->onchip, 0, sizeof(c->onchip));
		c->onchip.TCR = 0;
		c->frc.shift = 3;
		c->frc.leftover = 0;
		c->frtcycles = c->cycles;
		c->divcycles = c->wdtcycles = c->cycles;
		c->wdt.isenable = 0;
		c->onchip.FTCSR = 1;
		c->onchip.FRC.all = 0;
		c->onchip.OCRA = 150;
		c->onchip.OCRB = 0xFFFF;
		c->onchip.TIER = 1;
		c->onchip.VCRC = 0x6061;
		c->onchip.VCRD = 0x6200;
	}
	(void)q;
}

/* one scenario, F5 on (f5 1) or off, F4L (f4l 0 or 1; -1: as it is, the scenarios without a poll loop); 0 or 1 (failed) */
static int scenario(struct krppcu_res *r, int s, int f5, int f4l)
{
	const unsigned keep_pool = krblk_pool_blocks;
	char what[64];
	u32 miss0, rev[2];
	const int f4l_keep = f4l >= 0 ? krppcu_f4l_set(f4l) : 0;
	u64 closed0 = krppcu_f4l_closed(), limited0 = krppcu_f4l_limited(), closed, limited;
	int i, v, fails = r->fails;

	if (program(s)) {
		krppcu_fail(r, "program:%s", s_name[s]);
		return 1;
	}
	memset(HighWram, 0, 0x100000);
	kla_put(&prog);
	for (v = 0x40; v < 0x48; v++) {	/* the IRL vectors: a handler that returns */
		hword(VTAB + 4 * v, (u16)(HANDLER >> 16));
		hword(VTAB + 4 * v + 2, (u16)HANDLER);
	}
	hword(HANDLER, 0x002B);	/* rte */
	hword(HANDLER + 2, SH_NOP);
	memset(&kl_device, 0, sizeof(kl_device));
	kl_image();
	if (s == SC_SWEEP)
		kl_pool(64);
	memset(&run, 0, sizeof(run));
	kl_start(&run, CODE, CODE);
	start(&run, &run.m, s, 0x06037000u);
	start(&run, &run.s, s, 0x06036000u);
	run.full = s == SC_FTCSR;	/* the on-chip timer runs (SH2Exec) */
	run.two = s == SC_TWO;
	run.slices = 96;
	for (i = 0; i < run.slices; i++)
		run.q[i] = s == SC_SWEEP ? 400 : s == SC_POLL || s == SC_FTCSR ? 300 : 60;
	run.arg = &s;
	run.between = between;
	krblk_revive = f5;
	krblk_revived[0] = krblk_revived[1] = 0;
	krblk_revive_miss = 0;
	bad[0] = 0;
	flush_checks = swept_seen = 0;
	flush_slice = -1;
	kl_slice_audit = link_audit;
	if (f4l >= 0)
		snprintf(what, sizeof(what), "F5r:%s:f5=%d:f4l=%d", s_name[s], f5, f4l);
	else
		snprintf(what, sizeof(what), "F5r:%s:f5=%d", s_name[s], f5);
	kl_diff(r, &run, what);
	kl_slice_audit = NULL;
	krblk_revive = 0;
	rev[0] = krblk_revived[0];
	rev[1] = krblk_revived[1];
	miss0 = krblk_revive_miss;
	closed = krppcu_f4l_closed() - closed0;
	limited = krppcu_f4l_limited() - limited0;
	if (f4l >= 0)
		krppcu_f4l_set(f4l_keep);
	if (s == SC_SWEEP)
		kl_pool(keep_pool);
	r->n++;
	if (bad[0])
		krppcu_fail(r, "%s %s", what, bad);
	if (f4l == 0 && closed)
		krppcu_fail(r, "%s:closed_forms_with_f4l=0:%llu", what, (unsigned long long)closed);
	if (f4l == 1 && (closed < 10 || (s == SC_FTCSR && !limited)))	/* f5=1: most of them in revived code */
		krppcu_fail(r, "%s:closed_forms=%llu:timer_limited=%llu:want>=10", what, (unsigned long long)closed,
			    (unsigned long long)limited);
	if (!f5) {
		if (rev[0] + rev[1] || miss0)
			krppcu_fail(r, "%s:revived_when_off=%u/%u:miss=%u", what, rev[0], rev[1], miss0);
		return r->fails != fails;
	}
	switch (s) {
	case SC_HOOK: case SC_LINKS: case SC_POLL: case SC_FTCSR:
		if (rev[0] < 10)
			krppcu_fail(r, "%s:revived=%u:want>=10", what, rev[0]);
		break;
	case SC_HALF: case SC_BYTE: case SC_DSLOT:
		if (miss0 < 5)
			krppcu_fail(r, "%s:miss=%u:want>=5", what, miss0);
		break;
	case SC_FLUSH:
		if (rev[0] < 10 || flush_checks < 3)
			krppcu_fail(r, "%s:revived=%u:flush_checks=%u", what, rev[0], flush_checks);
		break;
	case SC_SWEEP:
		if (rev[0] < 1 || swept_seen < 1)
			krppcu_fail(r, "%s:revived=%u:swept_seen=%u", what, rev[0], swept_seen);
		break;
	case SC_TWO:
		if (rev[0] < 5 || rev[1] < 5)
			krppcu_fail(r, "%s:revived=%u/%u:want>=5_each", what, rev[0], rev[1]);
		break;
	default:
		break;
	}
	if (f4l >= 0)
		krppcu_note(r, "%s_f4l=%d_rev=%u_miss=%u_closed=%llu_limited=%llu", s_name[s], f4l, rev[0], miss0,
			    (unsigned long long)closed, (unsigned long long)limited);
	else
		krppcu_note(r, "%s_rev=%u/%u_miss=%u%s", s_name[s], rev[0], rev[1], miss0,
			    s == SC_SWEEP ? (swept_seen ? "_swept" : "_noswept") : "");
	return r->fails != fails;
}

void krppcu_F5r(struct krppcu_res *r, uint32_t seed)
{
	const int keep = krblk_revive;
	const int modes = krppcu_f4l_modes(r);	/* the poll scenarios: f4l=0 and / or 1 (-k f4l=N) */
	int s;
	(void)seed;
	kl_dev_on();
	kl_tally_reset();
	for (s = 0; s < SC_N; s++) {
		int m;
		if (s != SC_POLL && s != SC_FTCSR) {
			scenario(r, s, 1, -1);
			scenario(r, s, 0, -1);
			continue;
		}
		for (m = 0; m < 2; m++)
			if (modes >> m & 1) {
				scenario(r, s, 1, m);
				scenario(r, s, 0, m);
			}
	}
	kl_dev_off();
	krblk_revive = keep;
}
