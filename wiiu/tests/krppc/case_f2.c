/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F2: what a block register cache, T in the condition register, the cycle count in a register and one budget check per
 * block must keep, checked before they exist (today's code passes trivially where it keeps everything in memory).
 *   F2a  every fallback word (compiled as a call of its handler) in the middle of a block, between instructions that
 *        leave values in registers, T, MACH, MACL, GBR and instructions that use them: the handler must see and may
 *        change all of it; the budget also runs out right before and after it
 *   F2b  the free-running timer read in the middle of a block, after every count of cycles since the block's start
 *        (FRC high / low byte and word, FTCSR; the three clocks): the value names the exact cycle. Compare match A due
 *        anywhere, its interrupt on or off, and the FTCSR polling loop of the games
 *   F2c  budgets at every distance from the deadline for blocks whose cycles depend on the Work RAM rows: loads and
 *        stores that change rows, or not, in both RAMs; the open row at the entry matches or not
 *   F2d  the PowerPC condition-register instructions F2 will need (cr logic, mcrf, mtcrf, mfcr, compares into every
 *        field, bc on any bit) as generated code against a model of the manual
 *   F2e  dt loops next to the closed form krppc runs at once: lengths, nops, bodies without dt or with two, counters
 *        0 and 1, ends in both bf kinds, the budget anywhere */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc_int.h"
#undef patch

static SH2_struct S, JA, B;
static krppcu_mem pre, ma, mb;

/* both runs of one compiled block from S and the memory in pre; 1 when they differ */
static int both(struct krppcu_res *r, krblk *b, const char *what)
{
	char d[160];
	snprintf(krppcu_where, sizeof(krppcu_where), "%s", what);
	krppcu_mem_load(&pre);
	memcpy(&JA, &S, sizeof(JA));
	krppcu_run_jit(&JA, b);
	krppcu_mem_save(&ma);
	krppcu_mem_load(&pre);
	memcpy(&B, &S, sizeof(B));
	krppcu_run_interp(&B, b);
	krppcu_mem_save(&mb);
	r->n++;
	if (krppcu_ctx_cmp(&JA, &B, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d))) {
		krppcu_fail(r, "%s jit:interp %s", what, d);
		return 1;
	}
	return 0;
}

//////////////////////////////////////////////////////////////////////////////
// F2a

/* one word that writes register n (and maybe T) from any register */
static u16 producer(krppcu_rng *g, int n)
{
	static const u16 op[] = { 0x300C, 0x3008, 0x200A, 0x2009, 0x200B, 0x300E, 0x300A, 0x6003, 0x6007, 0x600B, 0x600C,
				  0x600F, 0x6008, 0x6009, 0x200D, 0x3004, 0x600A };
	const int m = (int)(krppcu_rnd(g) & 15);
	switch (krppcu_rnd(g) % 8) {
	case 0: return SH_MOVI(krppcu_rnd(g), n);
	case 1: return SH_ADDI(krppcu_rnd(g), n);
	case 2: return (u16)(0x4000 | n << 8 | ((const u8[]){ 0x00, 0x01, 0x04, 0x05, 0x20, 0x21, 0x24, 0x25, 0x08, 0x28, 0x10 })[krppcu_rnd(g) % 11]);
	case 3: return (u16)(0x0029 | n << 8);	/* movt */
	default: return SH_RMN(op[krppcu_rnd(g) % (sizeof(op) / sizeof(op[0]))], m, n);
	}
}

/* T, MACH / MACL, PR moves */
static u16 special(krppcu_rng *g, int n)
{
	const int m = (int)(krppcu_rnd(g) & 15);
	switch (krppcu_rnd(g) % 10) {
	case 0: return SH_RMN(0x3000, m, n);			/* cmp/eq */
	case 1: return SH_RMN(0x3007, m, n);			/* cmp/gt */
	case 2: return SH_RMN(0x2008, m, n);			/* tst */
	case 3: return 0x0018;					/* sett */
	case 4: return 0x0008;					/* clrt */
	case 5: return SH_RMN(0x0007, m, n);			/* mul.l */
	case 6: return SH_RMN(0x300D, m, n);			/* dmuls.l */
	case 7: return SH_RN(0x400A, n);			/* lds Rn,MACH */
	case 8: return SH_RN(0x401A, n);			/* lds Rn,MACL */
	default: return SH_RMN(0x2007, m, n);			/* div0s */
	}
}

static u16 consumer(krppcu_rng *g, int n)
{
	switch (krppcu_rnd(g) % 8) {
	case 0: return (u16)(0x0029 | n << 8);			/* movt */
	case 1: return (u16)(0x000A | n << 8);			/* sts MACH */
	case 2: return (u16)(0x001A | n << 8);			/* sts MACL */
	case 3: return (u16)(0x0012 | n << 8);			/* stc GBR */
	case 4: return SH_RMN(0x3004, krppcu_rnd(g) & 15, n);	/* div1 */
	case 5: return (u16)(0x002A | n << 8);			/* sts PR */
	default: return producer(g, n);
	}
}

void krppcu_F2a(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, w, words = 0, t, kinds = 0;
	static u8 seen[256];
	char what[80];

	memset(seen, 0, sizeof(seen));
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (w = 0; w < 0x10000; w++) {
			unsigned base, index, avoid;
			int gbr, stack, nat, i, n = 0;
			u16 b[12];
			krblk *k;
			if (krppcu_kind[w] == KRK_undecoded || krppcu_block_end((u16)w))
				continue;
			b[0] = (u16)w;
			krppcu_put_words(KRPPCU_PC, b, 1);
			if (krppcu_compile(krppcu_block(KRPPCU_PC, b, 1, 0), &nat) != 1 || nat)
				continue;
			words += s == 0;
			if (!seen[krppcu_kind[w]]) {
				seen[krppcu_kind[w]] = 1;
				kinds++;
			}
			krppcu_addr_roles((u16)w, &base, &index, &gbr, &stack);
			avoid = base | index | (stack ? 0x8000u : 0);
			for (t = 0; t < krppcu_n(4); t++) {
				u32 full, c;
				n = 0;
				for (i = 0; i < 4; i++) {	/* the live state */
					int d;
					do
						d = (int)(krppcu_rnd(&g) & 15);
					while (avoid & 1u << d);
					b[n++] = producer(&g, d);
				}
				b[n++] = special(&g, (int)(krppcu_rnd(&g) & 15));
				b[n++] = (u16)w;
				for (i = 0; i < 5; i++)
					b[n++] = consumer(&g, (int)(krppcu_rnd(&g) & 15));
				krppcu_put_words(KRPPCU_PC, b, n);
				k = krppcu_block(KRPPCU_PC, b, n, 0);
				if (krppcu_compile(k, &nat) != 1) {
					krppcu_fail(r, "w=%04x not_compiled", w);
					continue;
				}
				krppcu_mem_fill(&g);
				krppcu_mem_save(&pre);
				memcpy(&S, MSH2, sizeof(S));
				krppcu_state(&S, &g, (u16)w, -1, (int)(t & 1));
				S.target_cycles = S.cycles + 100000;
				snprintf(what, sizeof(what), "F2a w=%04x(%s) t=%u", w, krppc_kind_name[krppcu_kind[w]], t);
				if (both(r, k, what))
					break;
				full = B.cycles - S.cycles;
				for (c = 4; c < full && c < 16; c += 2) {	/* the budget's end around the word */
					S.target_cycles = S.cycles + c;
					snprintf(what, sizeof(what), "F2a w=%04x(%s) t=%u budget=%u", w,
						 krppc_kind_name[krppcu_kind[w]], t, (unsigned)c);
					both(r, k, what);
				}
			}
		}
	}
	krppcu_note(r, "fallback_words=%u kinds=%u", words, kinds);
	if (!words)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F2b

/* n cycles of work in one block: 1-cycle and 2 / 3-cycle instructions */
static void burn(kla *a, krppcu_rng *g, int n)
{
	while (n > 0) {
		const u32 x = krppcu_rnd(g) % 6;
		if (x == 0 && n >= 2) {
			kla_w(a, 0x3565);		/* dmulu.l R6,R5: 2 */
			n -= 2;
		} else if (x == 1 && n >= 2) {
			kla_w(a, 0x0567);		/* mul.l R6,R5: 2 */
			n -= 2;
		} else {
			kla_w(a, x == 2 ? 0x7501 : x == 3 ? 0x4600 : x == 4 ? 0x365C : 0x0009);
			n--;
		}
	}
}

static const u8 rte_handler[] = { 0x2F, 0x06, 0x1D, 0x07, 0x60, 0xF6, 0x00, 0x2B, 0x00, 0x09 };

void krppcu_F2b(struct krppcu_res *r, uint32_t seed)
{
	static const u16 rd[4] = { 0x84B2, 0x84B3, 0x85B1, 0x84B1 };	/* mov.b FRCH, FRCL, mov.w FRC, mov.b FTCSR (R11 0xFFFFFE10) */
	static const char *const rd_name[4] = { "frch", "frcl", "frc", "ftcsr" };
	static kla a;
	static kl_run run;
	krppcu_rng g;
	unsigned s, polls = 0, ints = 0;
	int k, clk, v, i;
	char what[96];

	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (clk = 0; clk < 3; clk++)
			for (v = 0; v < 8; v++)
				for (k = 0; k < 28; k++) {
					const int poll = v >= 4, irq = v & 1;
					if (krppcu_div > 1 && (k + v) % 3 != clk)	/* the console: each count with each program, the clocks in turn */
						continue;
					memset(&kl_device, 0, sizeof(kl_device));
					kla_init(&a, KRPPCU_PC);
					kla_w(&a, SH_MOVI(clk, 0));
					kla_w(&a, 0x80B6);		/* mov.b R0,@(6,R11): TCR */
					kla_w(&a, SH_MOVI(6, 14));
					kla_label(&a, 0);
					if (poll) {		/* wait for OCF, the games' loop; clear it; the cycle counts */
						burn(&a, &g, k);
						kla_label(&a, 1);
						kla_w(&a, 0x84B1);
						burn(&a, &g, (int)(krppcu_rnd(&g) % 4));
						kla_w(&a, 0xC808);	/* tst #8,R0 */
						kla_br(&a, SH_BT, 1);
						kla_w(&a, SH_MOVI(1, 0));
						kla_w(&a, 0x80B1);
					} else {
						burn(&a, &g, k);
						kla_w(&a, rd[v]);
						kla_w(&a, 0x4424);	/* rotcl R4 */
						kla_w(&a, SH_ADD(0, 4));
						burn(&a, &g, (int)(krppcu_rnd(&g) % 20));
						kla_w(&a, rd[(v + 1) & 3]);
						kla_w(&a, SH_XOR(0, 3));
						kla_w(&a, SH_ADD(3, 4));
					}
					kla_w(&a, 0x1D47);	/* the sum to the log, with the cycle */
					kla_w(&a, SH_DT(14));
					kla_br(&a, SH_BF, 0);
					kla_w(&a, SH_SELF);
					kla_w(&a, SH_NOP);
					if (kla_end(&a)) {
						r->bad = 1;
						return;
					}
					krppcu_mem_fill(&g);
					kla_put(&a);
					
					for (i = 0; i < 10; i += 2)
						T2WriteWord(HighWram, 0x5000 + i, (u16)(rte_handler[i] << 8 | rte_handler[i + 1]));
					for (i = 0; i < 128; i++) {
						T2WriteWord(HighWram, 4 * i, 0x0600);
						T2WriteWord(HighWram, 4 * i + 2, 0x5000);
					}
					kl_image();
					memset(&run, 0, sizeof(run));
					kl_start(&run, KRPPCU_PC, 0);
					run.full = 1;
					run.m.regs.R[11] = 0xFFFFFE10u;
					run.m.regs.R[13] = KL_DEV;
					run.m.regs.R[5] = krppcu_rnd(&g);
					run.m.regs.R[6] = krppcu_rnd(&g);
					run.m.regs.SR.all = irq ? 0 : 0xF0;
					run.m.onchip.TIER = irq ? 0x09 : 0x01;
					run.m.onchip.FTCSR = 0;
					run.m.onchip.FRC.all = (u16)(krppcu_rnd(&g) & 3 ? krppcu_rnd(&g) : 0xFFF0 + (krppcu_rnd(&g) & 15));
					run.m.onchip.OCRA = (u16)(run.m.onchip.FRC.all + 1 + krppcu_rnd(&g) % 40);
					run.m.onchip.IPRB = 0x0700;
					run.m.onchip.VCRC = 0x4041;
					run.slices = 60;
					for (i = 0; i < run.slices; i++)
						run.q[i] = 20 + krppcu_rnd(&g) % 400;
					snprintf(what, sizeof(what), "F2b:%s:clk=%d:cycles=%d:irq=%d:seed=%u",
						 poll ? "poll" : rd_name[v & 3], 8 << (2 * clk), k, irq, seed + s);
					kl_diff(r, &run, what);
					polls += poll;
					ints += (unsigned)kl_device.nlog;
				}
	}
	kl_dev_off();
	krppcu_note(r, "polls=%u log_entries=%u", polls, ints);
	if (!ints)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F2c

void krppcu_F2c(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, spread = 0;
	char what[96];

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(400); t++) {
			const int n = 2 + (int)(krppcu_rnd(&g) % 31);
			u32 total[4];
			u16 w[KRBLK_MAX_INSNS];
			krblk *b;
			int i, rows;
			for (i = 0; i < n; i++) {
				const u32 x = krppcu_rnd(&g);
				const int p = 8 + (int)(x & 3), v = (int)((x >> 2) & 7);	/* R8, R9 High, R10, R11 Low, two rows each */
				switch ((x >> 5) % 8) {
				case 0: w[i] = SH_MOVLL(p, v); break;
				case 1: w[i] = SH_MOVWL(p, v); break;
				case 2: w[i] = SH_MOVLS(v, p); break;
				case 3: w[i] = SH_MOVBS(v, p); break;
				case 4: w[i] = (u16)(0x5000 | v << 8 | p << 4 | ((x >> 8) & 15)); break;	/* mov.l @(d,Rp),Rv */
				case 5: w[i] = (u16)(0x1000 | p << 8 | v << 4 | ((x >> 8) & 15)); break;	/* mov.l Rv,@(d,Rp) */
				case 6: w[i] = (u16)(0x000F | p << 8 | (8 + ((x >> 8) & 3)) << 4); break;	/* mac.l @Rm+,@Rn+ */
				default: w[i] = SH_ADD(v, (v + 1) & 7); break;
				}
			}
			krppcu_put_words(KRPPCU_PC, w, n);
			b = krppcu_block(KRPPCU_PC, w, n, 0);
			if (krppcu_compile(b, NULL) != 1) {
				krppcu_fail(r, "t=%u not_compiled", t);
				continue;
			}
			krppcu_mem_fill(&g);
			for (rows = 0; rows < 4; rows++) {	/* the open rows at the entry: each base's */
				u32 c;
				memcpy(&S, MSH2, sizeof(S));
				krppcu_state(&S, &g, 0x0009, -1, 0);
				S.regs.R[8] = 0x060EFC00u - 64 + (krppcu_rnd(&g) & 0x1C) * 2;	/* around a 1 KB row end */
				S.regs.R[9] = 0x060F0800u + (krppcu_rnd(&g) & 0x3C);
				S.regs.R[10] = 0x002F0000u - 64 + (krppcu_rnd(&g) & 0x1C) * 2;	/* around a 2 KB row end */
				S.regs.R[11] = 0x002F0C00u + (krppcu_rnd(&g) & 0x3C);
				S.regs.PC = KRPPCU_PC;
				S.isAccessingCPUBUS = 1;
				lastHWRamBankCol = (S.regs.R[8 + (rows & 1)] >> 10) & 0x3FF;
				lastLWRamBankCol = (S.regs.R[10 + (rows >> 1)] >> 11) & 0x1FF;
				krppcu_mem_save(&pre);
				S.target_cycles = S.cycles + 100000;
				snprintf(what, sizeof(what), "F2c t=%u rows=%d whole", t, rows);
				if (both(r, b, what))
					break;
				total[rows] = B.cycles - S.cycles;
				for (c = 1; c <= total[rows] + 2; c++) {
					S.target_cycles = S.cycles + c;
					snprintf(what, sizeof(what), "F2c t=%u seed=%u rows=%d budget=%u", t, seed + s, rows, (unsigned)c);
					if (both(r, b, what))
						break;
				}
				spread += rows && total[rows] != total[0];
			}
		}
	}
	krppcu_note(r, "entries_whose_cycles_depend_on_the_rows=%u", spread);
	if (!spread)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F2d

static krblk *cr_block;
/* the words in krppc's buffer, then the exit, as the code of cr_block (the same place every time) */
static void cr_run(SH2_struct *c)
{
	jmp_abs(cc_base + stub_exit * 4, 0);
	cc_commit(cc_used, J.buf, J.P);
	cr_block->code = (void *)(uintptr_t)(cc_base + cc_used * 4);
	krppcu_run_jit(c, cr_block);
}

static u32 bit(u32 cr, int b) { return (cr >> (31 - b)) & 1; }
static u32 setb(u32 cr, int b, u32 v) { return (cr & ~(0x80000000u >> b)) | (v & 1) << (31 - b); }

void krppcu_F2d(struct krppcu_res *r, uint32_t seed)
{
	static const u16 nop[1] = { 0x0009 };
	krppcu_rng g;
	unsigned s, t, ops = 0, cov[12] = { 0 };
	int i;

	krppcu_put_words(KRPPCU_PC, nop, 1);
	cr_block = krppcu_block(KRPPCU_PC, nop, 1, 0);
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(3000); t++) {
			u32 cr, v[4], sum = 0;
			char last[40] = "-";
			if (t % 256 == 0 && krppcu_compile(cr_block, NULL) != 1) {	/* room in the code area */
				r->bad = 1;
				return;
			}
			memcpy(&S, MSH2, sizeof(S));
			cr = S.regs.R[0] = krppcu_rnd(&g);
			for (i = 0; i < 4; i++)
				v[i] = S.regs.R[2 + i] = krppcu_edge(&g);
			S.target_cycles = S.cycles + 1000;
			J.P = 0;
			J.org = cc_used;
			J.overflow = 0;
			ppc_lwz(3, RCTX, OFF_R(0));
			ppc_mtcrf(0xFF, 3);
			for (i = 0; i < 4; i++)
				ppc_lwz(5 + i, RCTX, OFF_R(2 + i));
			ppc_li(9, 0);
			for (i = 0; i < 24; i++) {
				const u32 x = krppcu_rnd(&g);
				const int d = x & 31, a = (x >> 5) & 31, b = (x >> 10) & 31, op = (int)((x >> 15) % 12);
				const int f = d >> 2, ra = a & 3, rb = b & 3;
				const u32 p = bit(cr, a), q = bit(cr, b);
				ops++;
				cov[op]++;
				snprintf(last, sizeof(last), "op%d(%d,%d,%d)", op, d, a, b);
				switch (op) {
				case 0: ppc_crand(d, a, b); cr = setb(cr, d, p & q); break;
				case 1: ppc_crandc(d, a, b); cr = setb(cr, d, p & ~q); break;
				case 2: ppc_creqv(d, a, b); cr = setb(cr, d, ~(p ^ q)); break;
				case 3: ppc_crnand(d, a, b); cr = setb(cr, d, ~(p & q)); break;
				case 4: ppc_crnor(d, a, b); cr = setb(cr, d, ~(p | q)); break;
				case 5: ppc_cror(d, a, b); cr = setb(cr, d, p | q); break;
				case 6: ppc_crorc(d, a, b); cr = setb(cr, d, p | ~q); break;
				case 7: ppc_crxor(d, a, b); cr = setb(cr, d, p ^ q); break;
				case 8:
					ppc_mcrf(f, a >> 2);
					cr = (cr & ~(0xF0000000u >> 4 * f)) | ((cr << 4 * (a >> 2)) >> 28) << (28 - 4 * f);
					break;
				case 9: {	/* mtcrf: any set of fields */
					const u32 m = (x >> 20) & 0xFF;
					u32 mm = 0;
					int k;
					ppc_mtcrf(m, 5 + ra);
					for (k = 0; k < 8; k++)
						if (m & 0x80u >> k)
							mm |= 0xF0000000u >> 4 * k;
					cr = (cr & ~mm) | (v[ra] & mm);
					break;
				}
				case 10: {	/* a compare into field f (SO 0: no overflow form ran) */
					const u32 y = v[rb];
					u32 z;
					if (x & 1u << 20) {
						ppc_cmpl(f, 5 + ra, 5 + rb, 0);
						z = v[ra] < y ? 8 : v[ra] > y ? 4 : 2;
					} else {
						ppc_cmp(f, 5 + ra, 5 + rb, 0);
						z = (s32)v[ra] < (s32)y ? 8 : (s32)v[ra] > (s32)y ? 4 : 2;
					}
					cr = (cr & ~(0xF0000000u >> 4 * f)) | z << (28 - 4 * f);
					break;
				}
				default: {	/* bc on any bit, both senses, over an add; mfcr into the sum */
					const int bo = x & 1u << 20 ? BO_TRUE : BO_FALSE, site = bc_fwd(bo, a);
					ppc_addi(9, 9, i + 1);
					krppc_patch(site, J.P);
					if (bit(cr, a) != (bo == BO_TRUE))
						sum += (u32)i + 1;
					ppc_mfcr(10);
					ppc_add(9, 9, 10);
					sum += cr;
				}
				}
			}
			ppc_mfcr(3);
			ppc_stw(3, RCTX, OFF_R(1));
			ppc_stw(9, RCTX, OFF_R(6));
			memcpy(&JA, &S, sizeof(JA));
			snprintf(krppcu_where, sizeof(krppcu_where), "F2d t=%u", t);
			cr_run(&JA);
			r->n++;
			if (JA.regs.R[1] != cr || JA.regs.R[6] != sum)
				krppcu_fail(r, "t=%u seed=%u cr=%08x(want_%08x) sum=%08x(want_%08x) last=%s", t, seed + s,
					    (unsigned)JA.regs.R[1], (unsigned)cr, (unsigned)JA.regs.R[6], (unsigned)sum, last);
		}
	}
	J.P = 0;
	for (i = 0; i < 12; i++)
		if (!cov[i])
			r->bad = 1;
	krppcu_note(r, "instructions=%u", ops);
}

//////////////////////////////////////////////////////////////////////////////
// F2e

void krppcu_F2e(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, closed = 0;
	char what[80];

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(400); t++) {
			const int n = 2 + (int)(krppcu_rnd(&g) % 9), bfs = (int)(krppcu_rnd(&g) & 1);
			const int shape = (int)(krppcu_rnd(&g) % 6), rn = (int)(krppcu_rnd(&g) & 15);
			const int at = (int)(krppcu_rnd(&g) % (u32)(n - 1)), at2 = (int)(krppcu_rnd(&g) % (u32)(n - 1));
			const u32 org = krppcu_rnd(&g) & 1 ? 0x060F0000u : KRPPCU_PC;
			static kla a;
			static kl_run run;
			int i, rx, ds;
			krblk *b;
			kla_init(&a, org);
			kla_w(&a, SH_XOR(1, 2));
			kla_label(&a, 0);
			for (i = 0; i < n - 1; i++)
				kla_w(&a, SH_NOP);
			if (shape != 0)				/* 0: nops only, T never changes */
				a.w[1 + at] = SH_DT(rn);
			if (shape == 1)				/* a second dt: the same or another counter */
				a.w[1 + at2] = SH_DT(krppcu_rnd(&g) & 1 ? rn : rn ^ 1);
			if (shape == 2)
				a.w[1 + at2] = SH_ADDI(1, rn ^ 2);
			kla_br(&a, bfs ? SH_BFS : SH_BF, 0);
			if (bfs)
				kla_w(&a, shape == 3 ? SH_ADDI(1, rn ^ 3) : SH_NOP);
			kla_w(&a, SH_ADDI(1, 3));
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			if (kla_end(&a)) {
				r->bad = 1;
				return;
			}
			memset(HighWram, 0, 0x100000);
			kla_put(&a);
			b = krppcu_block(org + 2, a.w + 1, n, bfs ? a.w[1 + n] : 0);
			closed += krppc_count_loop(b, &rx, &ds) != 0;
			krppcu_block(KRPPCU_PC, a.w, 1, 0);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, org, 0);
			for (i = 0; i < 15; i++)
				run.m.regs.R[i] = krppcu_rnd(&g);
			run.m.regs.R[rn] = ((const u32[]){ 0, 1, 2, 3, 100, 5000, 0x80000000u, 0xFFFFFFFFu })[krppcu_rnd(&g) & 7];
			run.m.isAccessingCPUBUS = (u8)(krppcu_rnd(&g) & 1);
			kl_quanta(&run, &g, 12);
			snprintf(what, sizeof(what), "F2e t=%u seed=%u n=%d shape=%d bfs=%d rn=%d", t, seed + s, n, shape, bfs, rn);
			if (kl_diff(r, &run, what))
				break;
		}
	}
	krppcu_note(r, "closed_form_blocks=%u", closed);
	if (!closed || closed == r->n)
		r->bad = 1;
}
