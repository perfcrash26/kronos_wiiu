/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F5: code that changes, checked before the way compiled blocks are kept and found again changes. Dispatcher-level runs
 * against the interpreter (krppcu_loop.h); U6 has the plain cases (one word, each writer).
 *   F5a  code copied by the on-chip DMA (both channels, 1 / 2 / 4 / 16-byte units) and by the SCU DMA, started by the
 *        program: the target a routine of changing length, across a page, or the block that starts the DMA itself; part of
 *        the copy at the store, the rest at the end of slices; the other CPU runs the same routine
 *   F5b  every store instruction into code: the running block (before, after, the delay slot), the next blocks, byte /
 *        word / long, through every mirror, at page ends, both CPUs
 *   F5c  1300 small linked blocks: all of them changed by another thread at once (the discard queue overflows), the code
 *        area full at any compile, flushes, small pools with and without reuse
 *   F5d  the write-notify filter: after a filtered notify of any range and address area, the unfiltered one finds nothing
 *   F5e  a block discarded by another thread, its unlink still queued: its pool slot must not be taken */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"
#include "scu.h"

extern int kr_wn_filter, kr_dma_fast;
static kla a, b;
static kl_run run;
#define CODE 0x06010000u
#define IMGS 0x060A0000u

/* an instruction on R2, R4, R13 that can stand anywhere; adds_only: the high byte of one with the low byte of another is
   one too (a copy by bytes stops in the middle of a word) */
static int adds_only;
static u16 filler(krppcu_rng *g)
{
	static const u16 k[6] = { 0x4404, 0x4224, 0x324C, 0x2D2A, 0x4D08, 0x0009 };	/* rotl R4, rotcl R2, add R4,R2, xor R2,R13, shll2 R13 */
	static const u8 n[3] = { 4, 2, 13 };
	const u32 x = krppcu_rnd(g);
	return (x & 1) | adds_only ? (u16)(0x7000 | n[(x >> 4) % 3] << 8 | (x >> 8 & 0xFF)) : k[(x >> 1) % 6];
}

static int finish(struct krppcu_res *r, kla *p)
{
	if (!kla_end(p))
		return 0;
	krppcu_fail(r, "program_out_of_range");
	r->bad = 1;
	return -1;
}

//////////////////////////////////////////////////////////////////////////////
// F5a

static Scu scu_start;

static void between_scu(kl_run *q, int core, int slice)
{
	(void)core;
	if (slice < q->slices - 1) {
		ScuExec(q->q[slice]);
		return;
	}
	ScuExec(0x100000);	/* to the end, then the SCU as it was for the other run */
	ScuExec(16);
	memcpy(ScuRegs, &scu_start, sizeof(scu_start));
}

void krppcu_F5a(struct krppcu_res *r, uint32_t seed)
{
	static const char *const dn[3] = { "ch0", "ch1", "scu" };
	krppcu_rng g;
	unsigned s, t;
	char what[96];
	const int fast = kr_dma_fast;

	if (!ScuRegs)
		ScuInit();
	ScuRegs->IMS = 0xFFFFFFFFu;	/* no interrupt from the DMA's end */
	memcpy(&scu_start, ScuRegs, sizeof(scu_start));
	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(180); t++) {
			const int dev = (int)(t % 3), own = (int)(t / 3 & 1), two = (int)(krppcu_rnd(&g) & 1);
			const int type = dev == 2 ? 2 : (int)(krppcu_rnd(&g) & 3);	/* unit 1, 2, 4, 16 bytes */
			const int len = 8 * (1 + (int)(krppcu_rnd(&g) % (own ? 2 : 8)));	/* words */
			const int alias = (int)(krppcu_rnd(&g) & 1);
			u32 tgt;
			int i, k;

			adds_only = type == 0;

			kla_init(&a, CODE);
			kla_label(&a, 0);
			if (dev == 2) {
				kla_w(&a, 0x1B50);	/* mov.l R5,@(0,R11): D0R */
				kla_w(&a, 0x1B61);	/* D0W */
				kla_w(&a, 0x1B72);	/* D0C */
				kla_w(&a, 0x1BA3);	/* D0AD */
				kla_w(&a, 0x1BC5);	/* D0MD */
				kla_w(&a, SH_ADD(9, 5));
				kla_w(&a, 0x1B84);	/* D0EN: go */
			} else {
				if (type == 0)	/* CHCR = 0: a byte copy still going must not mix the new SAR with the old DAR */
					kla_w(&a, 0x1BA3);
				kla_w(&a, 0x1B50);	/* SAR */
				kla_w(&a, 0x1B61);	/* DAR */
				kla_w(&a, 0x1B72);	/* TCR */
				kla_w(&a, 0x50B3);	/* CHCR read: TE can be cleared */
				kla_w(&a, SH_ADD(9, 5));
				kla_w(&a, 0x1B83);	/* CHCR: go */
			}
			if (own) {	/* the words after the go are the target */
				for (i = (int)(krppcu_rnd(&g) % 3); i > 0; i--)
					kla_w(&a, SH_NOP);
				while ((a.base + 2u * (u32)a.n) & 15)
					kla_w(&a, SH_NOP);
				kla_label(&a, 2);
				for (i = 0; i < len; i++)
					kla_w(&a, filler(&g));
			} else {
				kla_w(&a, SH_JSR(3));
				kla_w(&a, filler(&g));
			}
			kla_w(&a, SH_DT(14));
			kla_br(&a, SH_BF, 0);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			if (!own) {
				kla_org(&a, CODE + 0x200u - 16u * (krppcu_rnd(&g) % 5));
				kla_label(&a, 2);
				for (i = 0; i < len - 2; i++)
					kla_w(&a, filler(&g));
				kla_w(&a, SH_RTS);
				kla_w(&a, filler(&g));
			}
			tgt = kla_at(&a, 2);
			kla_init(&b, CODE + 0x4000u);	/* the slave: calls the routine (or counts) */
			kla_label(&b, 0);
			kla_w(&b, own ? SH_NOP : SH_JSR(3));
			kla_w(&b, SH_ADDI(1, 4));
			kla_w(&b, SH_DT(14));
			kla_br(&b, SH_BF, 0);
			kla_w(&b, SH_SELF);
			kla_w(&b, SH_NOP);
			if (finish(r, &a) || finish(r, &b))
				goto out;
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			kla_put(&b);
			for (k = 0; k < 40; k++)	/* the images: the routine's end stays where it is */
				for (i = 0; i < len; i++) {
					u16 w = filler(&g);
					if (!own && i == len - 2)
						w = !(krppcu_rnd(&g) & 3) ? SH_NOP : SH_RTS;	/* now and then longer */
					T2WriteWord(HighWram, (IMGS & 0xFFFFF) + 2 * (k * len + i), w);
				}
			if (!own) {	/* behind it: the end of a longer one */
				T2WriteWord(HighWram, (tgt & 0xFFFFF) + 2 * len, SH_RTS);
				T2WriteWord(HighWram, (tgt & 0xFFFFF) + 2 * len + 2, 0x7401);
			}
			kr_dma_fast = fast && (krppcu_rnd(&g) & 1);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, a.base, b.base);
			run.two = two;
			run.full = 1;
			for (i = 0; i < 2; i++) {
				SH2_struct *c = i ? &run.s : &run.m;
				c->onchip.CHCR0 = c->onchip.CHCR1 = c->onchip.CHCR0M = c->onchip.CHCR1M = 0;
				c->onchip.DMAOR = 1;
				c->dma_ch0.copy_clock = c->dma_ch1.copy_clock = 0;
				c->regs.R[3] = tgt;
				c->regs.R[4] = krppcu_rnd(&g);
				c->regs.R[14] = i ? 400 : 38;
			}
			run.m.regs.R[5] = IMGS;
			run.m.regs.R[6] = tgt | (alias ? 0x20000000u : 0);
			run.m.regs.R[9] = 2u * (u32)len;
			run.m.regs.R[7] = dev == 2 ? 2u * (u32)len : type == 0 ? 2u * (u32)len : type == 1 ? (u32)len : (u32)len / 2;
			if (dev == 2) {
				run.m.regs.R[8] = 0x101;
				run.m.regs.R[10] = 0x102;
				run.m.regs.R[12] = 7;
				run.m.regs.R[11] = 0x25FE0000u;
				run.between = between_scu;
			} else {
				run.m.regs.R[8] = 0x5201u | (u32)type << 10 | (krppcu_rnd(&g) & 8);
				run.m.regs.R[11] = dev ? 0xFFFFFF90u : 0xFFFFFF80u;
			}
			kl_quanta(&run, &g, 120);
			snprintf(what, sizeof(what), "F5a:%s:%s:unit=%d:len=%d:two=%d:seed=%u:t=%u", dn[dev], own ? "own_block" : "routine",
				 type, len, two, seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	if (!kl_sum.discarded)
		r->bad = 1;
	kl_tally_note(r);
out:
	adds_only = 0;
	kr_dma_fast = fast;
	ScuDeInit();
}

//////////////////////////////////////////////////////////////////////////////
// F5b

enum { ST_IND, ST_DEC, ST_DISP, ST_R0, ST_GBR, ST_LOGIC, ST_TAS, ST_STSL, ST_N };
static const char *const st_name[ST_N] = { "@Rn", "@-Rn", "@(d,Rn)", "@(R0,Rn)", "@(d,GBR)", "logic.b", "tas.b", "sts.l" };

void krppcu_F5b(struct krppcu_res *r, uint32_t seed)
{
	static const u32 mirr[5] = { 0, 0, 0x20000000u, 0x00300000u, 0x21F00000u };
	krppcu_rng g;
	unsigned s, t;
	char what[96];

	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(50 * ST_N); t++) {
			const int form = (int)(t % ST_N), low = !(krppcu_rnd(&g) & 3), two = (int)(krppcu_rnd(&g) & 1);
			int size = 1 << (krppcu_rnd(&g) % 3), n, p, q, slot = (int)(krppcu_rnd(&g) & 1), v, i, z, hi = 0;
			const u32 org = (low ? 0x00210000u : CODE) + 0x100u - 2u * (krppcu_rnd(&g) % 40);
			u32 ea, base, gbr, r0 = 0, val;
			u16 st = 0, upd;

			if (form == ST_LOGIC || form == ST_TAS)
				size = 1;
			if (form == ST_STSL)
				size = 4;
			z = size >> 1;
			n = (size == 4 ? 8 : 4) + (int)(krppcu_rnd(&g) % 14);	/* words between the head and the loop's end (an aligned pair fits) */
			p = (int)(krppcu_rnd(&g) % (u32)n);	/* the store after p of them */
			kla_init(&a, org);
			kla_label(&a, 0);
			/* layout: word i of the body at 2 + i; p: the update and the store (and the pointer put back) */
			kla_w(&a, SH_ADDI(1, 4));
			{
				const int at = a.n, stn = form == ST_DEC || form == ST_STSL ? 3 : 2;
				const int slotw = at + n + stn + 2;	/* dt, bf/s, slot */
				do {
					q = at + (int)(krppcu_rnd(&g) % (u32)(n + stn));
					if (slot && size < 4 && !(krppcu_rnd(&g) & 3))
						q = slotw;
				} while ((q >= at + p && q < at + p + stn) || (size == 4 && (((org + 2u * (u32)q) & 2) ||
					 (q + 1 >= at + p && q + 1 < at + p + stn) || q + 1 >= at + n + stn)));
				ea = org + 2u * (u32)q;
				/* value register: R0 where the form wants it, else R1; a word 0x74kk, a pair, or the low byte */
				v = (form == ST_DISP && size < 4) || form == ST_GBR ? 0 : 1;
				val = size == 4 ? 0x74017201u : size == 2 ? 0x7401u : 1u;
				if (size == 1)
					ea++;
				upd = SH_ADDI(1, v);
				if (form == ST_LOGIC && (krppcu_rnd(&g) & 1)) {	/* the opcode's byte: R4 <-> R6... as 0x74 ^ 6 = 0x72 */
					ea--;
					hi = 1;
				}
				base = ea ^ (low ? 0 : mirr[krppcu_rnd(&g) % 5]);
				gbr = 0;
				switch (form) {
				case ST_IND: st = (u16)(0x2000 | z | 7 << 8 | v << 4); break;
				case ST_DEC: st = (u16)(0x2004 | z | 7 << 8 | v << 4); base += (u32)size; break;
				case ST_DISP: {
					const u32 d = krppcu_rnd(&g) & 7;
					base -= d * (u32)size;
					st = (u16)(size == 4 ? 0x1000 | 7 << 8 | v << 4 | d : 0x8000 | z << 8 | 7 << 4 | d);
					break; }
				case ST_R0: r0 = krppcu_rnd(&g) & 0xFC; base -= r0; st = (u16)(0x0004 | z | 7 << 8 | v << 4); break;
				case ST_GBR: {
					const u32 d = krppcu_rnd(&g) & 0x3F;
					gbr = base - d * (u32)size;
					st = (u16)(0xC000 | z << 8 | d);
					break; }
				case ST_LOGIC: r0 = krppcu_rnd(&g) & 0xFC; gbr = base - r0;
					st = (u16)(hi ? 0xCE06 : 0xCD00 + krppcu_rnd(&g) % 0x300); break;
				case ST_TAS: st = 0x471B; break;
				case ST_STSL: base += 4; st = krppcu_rnd(&g) & 1 ? 0x4712 : 0x4722; break;	/* macl, pr */
				}
				if (form == ST_STSL)	/* the value through the system register */
					upd = st == 0x4712 ? 0x411A : 0x412A;
				for (i = 0; i < n; i++) {
					if (i == p) {
						kla_w(&a, upd);
						kla_w(&a, st);
						if (stn == 3)
							kla_w(&a, SH_ADDI(size, 7));
					}
					kla_w(&a, filler(&g));
				}
				a.w[q] = 0x7401;
				if (size == 4)
					a.w[q + 1] = 0x7201;
				kla_w(&a, SH_DT(14));
				kla_br(&a, slot ? SH_BFS : SH_BF, 0);
				if (slot)
					kla_w(&a, q == slotw ? 0x7401 : filler(&g));
				kla_w(&a, SH_ADDI(1, 1));	/* R1 again by a new value after the loop: a second turn */
				kla_w(&a, SH_MOVI(30, 14));
				kla_w(&a, SH_DT(12));
				kla_br(&a, SH_BF, 0);
				kla_w(&a, SH_SELF);
				kla_w(&a, SH_NOP);
			}
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			kla_put(&a);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, org, org);
			run.two = two;
			for (i = 0; i < 2; i++) {
				SH2_struct *c = i ? &run.s : &run.m;
				c->regs.R[0] = v ? r0 : val;
				c->regs.R[1] = val;
				c->regs.R[2] = krppcu_rnd(&g);
				c->regs.R[4] = krppcu_rnd(&g);
				c->regs.R[7] = base;
				c->regs.R[12] = 3;
				c->regs.R[13] = krppcu_rnd(&g);
				c->regs.R[14] = 20 + 9 * (u32)i;
				c->regs.GBR = gbr;
			}
			kl_quanta(&run, &g, 40);
			snprintf(what, sizeof(what), "F5b:%s:size=%d:at=%d:to=%d:two=%d:seed=%u:t=%u", st_name[form], size, p, q, two,
				 seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	if (!kl_sum.discarded)
		r->bad = 1;
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// F5c

#define CHAIN 1300
enum { C_THREAD, C_OUTSIDE, C_AREA, C_FLUSH, C_N };
static const char *const c_name[C_N] = { "thread_all", "outside_all", "area_full", "flush" };
struct f5c { int how; u32 base, rnd; };

static void *write_chain(void *p)
{
	const struct f5c *x = (const struct f5c *)p;
	int i;
	for (i = 0; i < CHAIN; i++)
		DMAMappedMemoryWriteWord(x->base + 6u * (u32)i, (u16)(0x7400 | ((x->rnd + (u32)i * 7) & 0x7F)));
	return NULL;
}

static void between_chain(kl_run *q, int core, int slice)
{
	struct f5c x = *(const struct f5c *)q->arg;
	x.rnd += (u32)slice * 29;
	if (slice % 4 != 2)
		return;
	if (x.how == C_THREAD)
		kl_other_thread(write_chain, &x);
	else if (x.how == C_OUTSIDE)
		write_chain(&x);
	else if (core != KRPPCU_JIT)
		;
	else if (x.how == C_FLUSH)
		krblk_flush_all();
	else	/* full after some more compiles, in the middle of the chain */
		krppc_cc_used = krppc_cc_words - KL_BUF_WORDS - (x.rnd * 37) % 4000;
	if (core == KRPPCU_JIT && x.how == C_AREA)	/* what lies there now is no block's: the blocks so far go */
		krblk_flush_all(), krppc_cc_used = krppc_cc_words - KL_BUF_WORDS - (x.rnd * 37) % 4000;
}

void krppcu_F5c(struct krppcu_res *r, uint32_t seed)
{
	static const struct { unsigned pool; int reuse, evict; } pools[4] = { { 0, 1, 1 }, { 700, 1, 1 }, { 700, 1, 0 }, { 700, 0, 0 } };
	const unsigned keep = krblk_pool_blocks;
	krppcu_rng g;
	unsigned s, t;
	int i, p;
	char what[96];
	struct f5c x;

	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (p = 0; p < 4; p++) {
			kl_pool(pools[p].pool ? pools[p].pool : keep);
			krblk_pool_reuse = pools[p].reuse;
			krblk_pool_evict = pools[p].evict;
			for (t = 0; t < krppcu_n(C_N); t++) {
				const int two = (int)(krppcu_rnd(&g) & 1);
				kla_init(&a, CODE);
				for (i = 0; i < CHAIN; i++) {
					kla_w(&a, (u16)(0x7400 | (i & 0x7F)));
					kla_w(&a, SH_BRA);	/* to the next block */
					kla_w(&a, SH_NOP);
				}
				kla_w(&a, SH_JMP(8));
				kla_w(&a, SH_ADDI(1, 6));
				if (finish(r, &a))
					goto out;
				memset(HighWram, 0, 0x100000);
				kla_put(&a);
				kl_image();
				memset(&run, 0, sizeof(run));
				kl_start(&run, CODE, CODE + 6 * 650);
				run.two = two;
				run.m.regs.R[8] = run.s.regs.R[8] = CODE;
				x.how = (int)(t % C_N);
				x.base = CODE;
				x.rnd = krppcu_rnd(&g) & 0xFFFF;
				run.arg = &x;
				run.between = between_chain;
				run.slices = 14;
				for (i = 0; i < run.slices; i++)
					run.q[i] = 3000 + krppcu_rnd(&g) % 9000;
				snprintf(what, sizeof(what), "F5c:%s:pool=%u:reuse=%d:evict=%d:two=%d:seed=%u:t=%u", c_name[x.how],
					 pools[p].pool, pools[p].reuse, pools[p].evict, two, seed + s, t);
				kl_diff(r, &run, what);
			}
		}
	}
	if (!kl_sum.ccfull || kl_sum.deferred <= 1024 || !kl_sum.flushes)
		r->bad = 1;
	kl_tally_note(r);
out:
	krblk_pool_reuse = krblk_pool_evict = 1;
	kl_pool(keep);
}

//////////////////////////////////////////////////////////////////////////////
// F5d

#define LIVE 4096
static struct { u8 cpu, id; u32 idx; } live[LIVE];
static u8 gone[LIVE];
static int nlive;

static int entry_is_live(int i)
{
	const opcode_func e = krblk_interp.code[live[i].cpu][live[i].id][live[i].idx];
	return e != krblk_interp.decode && e != krblk_interp.out_of_int;
}

void krppcu_F5d(struct krppcu_res *r, uint32_t seed)
{
	/* code areas and, for the filter, the others: BIOS, cartridge CS0, the cache's data array, mirrors, no memory */
	static const u32 tops[8] = { 0x06000000u, 0x26000000u, 0x00200000u, 0x00000000u, 0x02000000u, 0xC0000000u, 0x07F00000u, 0x05C00000u };
	krppcu_rng g;
	unsigned s, t, hits = 0, kept = 0, skipped = 0;
	u8 bios[0x1000];
	SH2_struct km, ks;
	int i, k;

	memcpy(&km, MSH2, sizeof(km));
	memcpy(&ks, SSH2, sizeof(ks));
	memcpy(bios, BiosRom, sizeof(bios));
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(150); t++) {
			u32 spots[12];
			SH2Core->Init();
			nlive = 0;
			for (i = 0; i < 0x100000; i += 2) {
				T2WriteWord(HighWram, i, SH_NOP);
				T2WriteWord(LowWram, i, SH_NOP);
			}
			for (k = 0; k < 12; k++) {	/* short runs of nops on either CPU */
				SH2_struct *c = krppcu_rnd(&g) & 1 ? SSH2 : MSH2;
				const u32 top = k < 8 ? tops[k % 3] : tops[krppcu_rnd(&g) % 8];
				const u32 pc = spots[k] = top + (k & 1 ? (krppcu_rnd(&g) & 0xFFF00) + 0xF8 : krppcu_rnd(&g) & 0xFFFE);
				const int id = krblk_interp.id[(pc >> 20) & 0xFFF];
				const int len = 3 + (int)(krppcu_rnd(&g) % 20);
				if (id == 1 || id == 6) {	/* the page tags come with the decode */
					c->regs.PC = pc;
					c->regs.SR.all = 0xF0;
					c->cycles = 0;
					SH2Core->Exec(c, (u32)len);
				} else
					for (i = 0; i < len; i++)	/* no code there on this bus: the entries themselves */
						krblk_interp.code[c == SSH2][id][((pc >> 1) + (u32)i) & (u32)krblk_interp.mask[id]] = opcodeTable[SH_NOP];
				for (i = 0; i < 64 && nlive < LIVE; i++) {
					live[nlive].cpu = (u8)(c == SSH2);
					live[nlive].id = (u8)id;
					live[nlive].idx = ((pc >> 1) + (u32)i) & (u32)krblk_interp.mask[id];
					if (entry_is_live(nlive))
						nlive++;
				}
			}
			for (k = 0; k < 24; k++) {
				const u32 x = krppcu_rnd(&g), at = (spots[x % 12] ^ (x & 0x40 ? 0x20000000u : 0)) - 24 + (x >> 8) % 64;
				const u32 len = (x & 0x80) ? 1u << (x >> 16 & 3) : 1 + (x >> 16) % 700;
				const int need = krblk_notify_needed(at, len);
				kr_wn_filter = 1;
				SH2WriteNotify(MSH2, at, len);
				for (i = 0; i < nlive; i++)
					gone[i] = !entry_is_live(i);
				kr_wn_filter = 0;
				SH2WriteNotify(MSH2, at, len);
				kr_wn_filter = 1;
				r->n++;
				for (i = 0; i < nlive; i++)
					if (gone[i])
						;
					else if (entry_is_live(i))
						kept++;
					else {
						krppcu_fail(r, "start=%08x len=%u needed=%d cpu=%d id=%d idx=%x filtered_out", (unsigned)at,
							    (unsigned)len, need, live[i].cpu, live[i].id, (unsigned)live[i].idx);
						break;
					}
				for (i = 0; i < nlive; )	/* the dead leave the list */
					if (gone[i]) {
						live[i] = live[--nlive];
						gone[i] = gone[nlive];
						hits++;
					} else
						i++;
				skipped += !need;
			}
		}
	}
	memcpy(BiosRom, bios, sizeof(bios));
	memcpy(MSH2, &km, sizeof(km));
	memcpy(SSH2, &ks, sizeof(ks));
	SH2Core->Init();
	krppcu_note(r, "entries_dropped=%u entries_kept=%u filtered=%u", hits, kept, skipped);
	if (!hits || !kept || !skipped)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F5e

static unsigned e_waiting, e_freed, e_wrong;
static void *discard_b(void *p)
{
	krblk_discard((krblk *)p);
	return NULL;
}

/* JIT run only: the linked blocks of the chain in turn are discarded by another thread; until the queue is emptied
   their slots are not free */
static void between_reclaim(kl_run *q, int core, int slice)
{
	u32 bytes;
	krblk *pool = krblk_pool_base(&bytes);
	u32 i, n = bytes / sizeof(krblk);
	(void)q;
	if (core != KRPPCU_JIT || slice % 3 != 2)
		return;
	for (i = 1; i < n; i++)
		if (pool[i].n && !pool[i].dead && pool[i].code && pool[i].in_head)
			break;
	if (i == n)
		return;
	kl_other_thread(discard_b, &pool[i]);
	if (!pool[i].dead || krppc_reclaim(&pool[i]) != 0)
		e_wrong++;
	e_waiting++;
	if (krppc_drain() || krppc_reclaim(&pool[i]) != 1 || pool[i].in_head)
		e_wrong++;
	e_freed++;
}

void krppcu_F5e(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t;
	int i;
	char what[64];

	kl_tally_reset();
	e_waiting = e_freed = e_wrong = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(12); t++) {
			kla_init(&a, CODE);
			for (i = 0; i < 40; i++) {
				kla_w(&a, (u16)(0x7400 | i));
				kla_w(&a, SH_BRA);
				kla_w(&a, SH_NOP);
			}
			kla_w(&a, SH_JMP(8));
			kla_w(&a, SH_NOP);
			if (finish(r, &a))
				return;
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, CODE, CODE);
			run.two = (int)(t & 1);
			run.m.regs.R[8] = run.s.regs.R[8] = CODE;
			run.between = between_reclaim;
			kl_quanta(&run, &g, 60);
			snprintf(what, sizeof(what), "F5e:two=%d:seed=%u:t=%u", run.two, seed + s, t);
			kl_diff(r, &run, what);
		}
	}
	krppcu_note(r, "discards_with_links_waiting=%u", e_waiting);
	if (e_wrong)
		krppcu_fail(r, "slot_free_while_linked_or_kept_after=%u", e_wrong);
	if (kl_linking() && !e_waiting)
		r->bad = 1;
	kl_tally_note(r);
}
