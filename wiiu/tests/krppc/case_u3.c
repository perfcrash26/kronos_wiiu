/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U3: blocks (the rules of krblk.h) on the JIT. Programs are hand-made (krppcu_gen.h builder) around the case's
 * subject, with random filler; every one runs on the JIT and on the interpreter from the same state, a block at a time
 * (krppcu_exec_blocks) and through the dispatcher (SH2Core->Exec, slices, tables cold or warm).
 *   U3a  block ends and length: krblk_flags against the SH-2 manual's list (all 65536 words); the block the core
 *        builds at a PC (from the pool) for straight runs with a block end anywhere, a hook entry (decode) anywhere,
 *        or none: up to and including the first end, at most KRBLK_MAX_INSNS, cut before a hook, end and dslot
 *        right; straight programs longer than a block, differential
 *   U3b  page boundaries (256-byte pages, and the 4 KB boundary of High / Low Work RAM and the BIOS ROM): a branch as
 *        the last word of a page (a delay slot on the next page), its slot as the last word, a block across the
 *        boundary, the branch as the first word of a page; kinds bra bsr bt/s bf/s bt bf jmp jsr rts
 *   U3c  bt / bf (no slot): taken and fall-through, targets forward and backward up to the 8-bit limits, T from the
 *        same block or from the block before (a bra in between)
 *   U3d  a call into the middle of a block that is compiled already (both blocks live after the run)
 *   U3e  the same code from two entry points: two call sites, two mirrors of PC (the block is rebuilt per mirror),
 *        a loop entered in its middle */
#include <stdio.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "memory.h"

void krblk_flush_all(void);

static krg_prog P;
static krg_vec V;
static int printed;

/* the program's two runs in both modes; a failure names the case's what and trial */
static void diff_both(struct krppcu_res *r, krppcu_rng *g, const char *what, unsigned t)
{
	char d[160];
	int disp, k;
	for (disp = 0; disp < 2; disp++) {
		krg_vec_init(&V, &P, g, disp, disp && (krppcu_rnd(g) & 3) == 0);
		snprintf(krppcu_where, sizeof(krppcu_where), "%s trial=%u disp=%d", what, t, disp);
		k = krg_diff(&V, d, sizeof(d));
		r->n++;
		if (k == 0)
			continue;
		krppcu_fail(r, "%s trial=%u %s at=%d %s", what, t, disp ? "dispatch" : "blocks", k - 1, d);
		if (printed++ < 2)
			krg_print(&P, &V.S, what);
	}
}

/* a filler word: ALU or memory through the bases, never one that sets doNotInterrupt (the loop would go on past a
   budget of one cycle) */
static u16 filler(krppcu_rng *g)
{
	for (;;) {
		const u16 w = krg_single(g, (krppcu_rnd(g) & 3) == 0);
		switch (krppcu_kind[w]) {
		case KRK_ldcgbr: case KRK_ldsmach: case KRK_ldsmacl: case KRK_stcgbr: case KRK_stcsr: case KRK_stcvbr:
		case KRK_stsmach: case KRK_stsmacl: case KRK_stspr:
			continue;
		}
		return w;
	}
}

//////////////////////////////////////////////////////////////////////////////
// U3a

/* the SH-2 programming manual: branches, rte, trapa, sleep and ldc to SR end a block; the delayed ones have a slot */
static unsigned spec_flags(u16 w)
{
	const unsigned hi = w >> 12, lo8 = w & 0xFF, top8 = w >> 8;
	if (top8 == 0x89 || top8 == 0x8B)
		return KRBLK_END;				/* bt bf */
	if (top8 == 0x8D || top8 == 0x8F || hi == 0xA || hi == 0xB)
		return KRBLK_END | KRBLK_DELAY;			/* bt/s bf/s bra bsr */
	if ((hi == 0x0 && (lo8 == 0x23 || lo8 == 0x03)) || (hi == 0x4 && (lo8 == 0x2B || lo8 == 0x0B)))
		return KRBLK_END | KRBLK_DELAY;			/* braf bsrf jmp jsr */
	if (w == 0x000B || w == 0x002B)
		return KRBLK_END | KRBLK_DELAY;			/* rts rte */
	if (top8 == 0xC3 || w == 0x001B)
		return KRBLK_END;				/* trapa sleep */
	if (hi == 0x4 && (lo8 == 0x0E || lo8 == 0x07))
		return KRBLK_END;				/* ldc Rm,SR  ldc.l @Rm+,SR */
	return 0;
}

/* a block end whose run stays harmless with the bases and stack of krg_state */
static u16 end_word(krppcu_rng *g)
{
	static const u16 e[] = { 0x8900, 0x8B00, 0x8D00, 0x8F00, 0xA000, 0xB000, 0x0023, 0x0003, 0x402B, 0x400B,
				 0x000B, 0x002B, 0xC300, 0x001B, 0x400E, 0x4F07 };
	u16 w = e[krppcu_rnd(g) % (sizeof(e) / sizeof(e[0]))];
	if ((w & 0xF000) == 0x8000 || w == 0xC300)
		w |= (u16)(krppcu_rnd(g) & 0x7F);
	else if ((w & 0xE000) == 0xA000)
		w |= (u16)(krppcu_rnd(g) & 0x3FF);
	else if (w != 0x000B && w != 0x002B && w != 0x001B && w != 0x4F07)
		w |= (u16)((krppcu_rnd(g) & 7) << 8);
	return w;
}

static u16 raw(u32 a)
{
	const u32 hi = (a >> 20) & 0x1FF;
	return hi == 0x000 ? T2ReadWord(BiosRom, a & 0x7FFFF) : hi == 0x002 ? T2ReadWord(LowWram, a & 0xFFFFF) :
								    T2ReadWord(HighWram, a & 0xFFFFF);
}

/* the block the core builds at word s of the program (hook: the word index whose entry is decode, or -1) */
static void check_shape(struct krppcu_res *r, const SH2_struct *S, int s, int hook, unsigned t, int *next)
{
	static SH2_struct c;
	const u32 pc = P.org + 2u * (u32)s;
	u32 b0, built, i;
	int n = 0;
	unsigned fl = 0;
	krblk *pool = krblk_pool_base(NULL), *b = NULL;

	while (n < KRBLK_MAX_INSNS) {	/* the oracle */
		if (s + n == hook)
			break;
		fl = spec_flags(raw(pc + 2u * (u32)n));
		n++;
		if (fl & KRBLK_END)
			break;
	}
	*next = n == KRBLK_MAX_INSNS && !(fl & KRBLK_END) ? s + n : -1;
	krblk_flush_all();
	b0 = krblk_stats[KRBLK_ST_BUILT];
	memcpy(&c, S, sizeof(c));
	c.regs.PC = pc;
	SH2Core->Exec(&c, 1);
	built = krblk_stats[KRBLK_ST_BUILT] - b0;
	for (i = 1; i <= built; i++)
		if (pool[i].pc == pc)
			b = &pool[i];
	r->n++;
	if (!n) {
		if (b)
			krppcu_fail(r, "U3a trial=%u start=%d hook=%d a_block_was_built_over_a_hook n=%u", t, s, hook, b->n);
		return;
	}
	if (!b) {
		krppcu_fail(r, "U3a trial=%u start=%d no_block_built want_n=%d", t, s, n);
		return;
	}
	{
		const u16 last = raw(pc + 2u * (u32)(n - 1));
		const u32 want_end = b->idx + (u32)n + ((spec_flags(last) & KRBLK_DELAY) ? 1 : 0);
		if (b->n != n || b->end != want_end || b->dead)
			krppcu_fail(r, "U3a trial=%u start=%d hook=%d n=%u:%d end=+%u:+%u dead=%u", t, s, hook, b->n, n,
				    (unsigned)(b->end - b->idx), (unsigned)(want_end - b->idx), b->dead);
		else if ((spec_flags(last) & KRBLK_DELAY) && b->dslot != raw(pc + 2u * (u32)n))
			krppcu_fail(r, "U3a trial=%u start=%d dslot=%04x:%04x", t, s, b->dslot, raw(pc + 2u * (u32)n));
		for (i = 0; i < (u32)n; i++)
			if (b->insn[i] != raw(pc + 2 * i)) {
				krppcu_fail(r, "U3a trial=%u start=%d insn%u=%04x:%04x", t, s, (unsigned)i, b->insn[i],
					    raw(pc + 2 * i));
				break;
			}
	}
}

/* the entry of word i of the program back to decode in both CPUs' tables (a hook: the block must stop before it) */
static void hook_at(u32 a)
{
	const u32 id = krblk_interp.id[(a >> 20) & 0xFFF], idx = (a >> 1) & (u32)krblk_interp.mask[id];
	int cpu;
	for (cpu = 0; cpu < 2; cpu++) {
		krblk_interp.code[cpu][id][idx] = krblk_interp.decode;
		krblk_touch(cpu, (int)id, idx);
	}
}

static const u32 areas[3][2] = { { 0x06003000u, 0x06004F00u }, { 0x00203000u, 0x00204F00u }, { 0x00003000u, 0x00004F00u } };

static u32 some_org(krppcu_rng *g, unsigned words)
{
	const u32 r = krppcu_rnd(g) % 8, a = r < 6 ? 0 : r == 6 ? 1 : 2;
	const u32 span = areas[a][1] - areas[a][0] - 2u * words;
	u32 org = areas[a][0] + (krppcu_rnd(g) % (span / 2)) * 2;
	if ((krppcu_rnd(g) & 3) == 0)
		org |= 0x20000000u;
	return org;
}

void krppcu_U3a(struct krppcu_res *r, uint32_t seed)
{
	static SH2_struct S;
	krppcu_rng g;
	unsigned t, s, w, bad = 0;
	int shapes = 0;

	/* the flag table */
	for (w = 0; w < 0x10000; w++) {
		const unsigned want = spec_flags((u16)w), have = krblk_flags[w] & (KRBLK_END | KRBLK_DELAY);
		r->n++;
		if (want != have && bad++ < 4)
			krppcu_fail(r, "U3a flags word=%04x krblk=%x manual=%x", w, have, want);
	}
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(600); t++) {
			const int L = 1 + (int)(krppcu_rnd(&g) % 80);
			const int e = (krppcu_rnd(&g) & 3) ? (int)(krppcu_rnd(&g) % (u32)L) : -1;
			const int hook = (krppcu_rnd(&g) & 3) == 0 ? (int)(krppcu_rnd(&g) % (u32)(L + 1)) : -1;
			int i, next;
			krg_begin(&P, some_org(&g, (unsigned)L + 2));
			for (i = 0; i < L; i++)
				krg_word(&P, i == e ? end_word(&g) : filler(&g));
			krg_word(&P, filler(&g));	/* a slot */
			if (krg_finish(&P) != 0)
				continue;
			snprintf(krppcu_where, sizeof(krppcu_where), "U3a trial=%u", t);
			memcpy(&S, MSH2, sizeof(S));
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krg_load(&P);
			krg_state(&S, &g, &P, 1);
			krg_tables(P.org, krg_bytes(&P) + 2 * KRBLK_MAX_INSNS, 1);
			if (hook >= 0)
				hook_at(P.org + 2u * (u32)hook);
			check_shape(r, &S, 0, hook, t, &next);
			shapes++;
			if (next > 0 && next < L) {	/* the block after one cut by the length limit */
				check_shape(r, &S, next, hook, t, &next);
				shapes++;
			}
		}
		/* straight programs longer than a block: the JIT against the interpreter */
		for (t = 0; t < krppcu_n(300); t++) {
			krg_knobs k;
			krg_default(&k);
			k.straight = 1;
			k.max_ops = 20 + (int)(krppcu_rnd(&g) % 100);
			if (krg_generate(&P, seed * 7919u + s * 100003u + t, &k) != 0)
				continue;
			diff_both(r, &g, "U3a-long", t);
		}
	}
	krppcu_note(r, "flags=65536 shapes=%d max_insns=%d", shapes, KRBLK_MAX_INSNS);
}

//////////////////////////////////////////////////////////////////////////////
// U3b, U3c, U3d, U3e: hand-made layouts

/* n filler words */
static void fill(krppcu_rng *g, int n)
{
	while (n-- > 0)
		krg_word(&P, filler(g));
}

/* main's end */
static void stop(void)
{
	krg_word(&P, 0xAFFE);
	krg_word(&P, 0x0009);
}

enum { K_BRA, K_BSR, K_BTS, K_BFS, K_BT, K_BF, K_JMP, K_JSR, K_RTS, K_N };
static const char *const kname[K_N] = { "bra", "bsr", "bts", "bfs", "bt", "bf", "jmp", "jsr", "rts" };

/* [pre fillers][set-up][branch of kind k to T][slot][bra .; nop][T: fillers; bra . or rts for calls]; the branch is
   word *at of the program (its index) */
static int layout_branch(krppcu_rng *g, int k, int pre, int *at)
{
	const int T = krg_label(&P), call = k == K_BSR || k == K_JSR;
	fill(g, pre);
	if (k == K_JMP || k == K_JSR || k == K_RTS)
		krg_addr_r0(&P, T, 0);
	if (k == K_RTS)
		krg_word(&P, 0x402A);		/* lds R0,PR */
	if (k == K_BT || k == K_BF || k == K_BTS || k == K_BFS)
		krg_word(&P, (u16)(0x3000 | (krppcu_rnd(g) & 0xFF0)));	/* cmp/eq Rm,Rn: T */
	switch (k) {
	case K_BRA: krg_ref(&P, 0xA000, FX_D12, T); break;
	case K_BSR: krg_ref(&P, 0xB000, FX_D12, T); break;
	case K_BTS: krg_ref(&P, 0x8D00, FX_D8, T); break;
	case K_BFS: krg_ref(&P, 0x8F00, FX_D8, T); break;
	case K_BT: krg_ref(&P, 0x8900, FX_D8, T); break;
	case K_BF: krg_ref(&P, 0x8B00, FX_D8, T); break;
	case K_JMP: krg_word(&P, 0x402B); break;
	case K_JSR: krg_word(&P, 0x400B); break;
	default: krg_word(&P, 0x000B); break;
	}
	if (k != K_BT && k != K_BF)
		krg_word(&P, filler(g));	/* the slot */
	stop();
	krg_place(&P, T);
	fill(g, 1 + (int)(krppcu_rnd(g) % 4));
	if (call) {
		krg_word(&P, 0x000B);
		krg_word(&P, filler(g));
	} else
		stop();
	if (krg_finish(&P) != 0)
		return -1;
	*at = pre + (k == K_JMP || k == K_JSR || k == K_RTS ? 7 : 0) + (k == K_RTS) +
	      (k == K_BT || k == K_BF || k == K_BTS || k == K_BFS);
	return 0;
}

/* move the program so that word at lands on address a (same area); -1 when it leaves the region */
static int place_word(int at, u32 a)
{
	const u32 org = a - 2u * (u32)at, lo = (org & 0x1FFFFFFF) & 0xFFFFF;
	if (lo < 0x3000 || lo + krg_bytes(&P) > 0x5000)
		return -1;
	P.org = org;
	return krg_assemble(&P);
}

void krppcu_U3b(struct krppcu_res *r, uint32_t seed)
{
	static const u32 four_k[3] = { 0x06004000u, 0x00204000u, 0x00004000u };
	krppcu_rng g;
	unsigned s, t, per[4] = { 0, 0, 0, 0 };

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 1200 * krppcu_scale; t++) {
			const int k = (int)(krppcu_rnd(&g) % K_N), v = (int)(krppcu_rnd(&g) % 4);
			const int area = (krppcu_rnd(&g) % 4) == 0 ? 1 + (int)(krppcu_rnd(&g) & 1) : 0;
			u32 B = (krppcu_rnd(&g) & 1) ? four_k[area] : (four_k[area] - 0x800 + 0x100 * (krppcu_rnd(&g) % 16));
			int pre = 1 + (int)(krppcu_rnd(&g) % 40), at;
			u32 want;
			if (krppcu_rnd(&g) & 1)
				B |= 0x20000000u;
			krg_begin(&P, B - 0x400);
			if (layout_branch(&g, k, pre, &at) != 0)
				continue;
			switch (v) {
			case 0: want = B - 2; break;			/* the branch ends the page, its slot on the next */
			case 1: want = B - 4; break;			/* the slot is the page's last word */
			case 2: want = B - 2u * (1 + krppcu_rnd(&g) % (u32)pre) + 2u * (u32)at; break;	/* B among the fillers */
			default: want = B; break;			/* the branch is a page's first word */
			}
			if (place_word(at, want) != 0)
				continue;
			per[v]++;
			diff_both(r, &g, kname[k], t);
		}
	}
	krppcu_note(r, "slot_next_page=%u slot_last_word=%u across=%u branch_first_word=%u", per[0], per[1], per[2], per[3]);
}

void krppcu_U3c(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, nv[4] = { 0, 0, 0, 0 };

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 1500 * krppcu_scale; t++) {
			const int v = (int)(krppcu_rnd(&g) % 4), bf = (int)(krppcu_rnd(&g) & 1);
			const int setter = (int)(krppcu_rnd(&g) % 4);
			int i, pad, T;
			krg_begin(&P, 0x06003400u + 2 * (krppcu_rnd(&g) % 0x400));
			T = krg_label(&P);
			/* where T is: 0 forward near, 1 forward to the 8-bit limit, 2 backward (a loop), 3 backward to the limit */
			if (v >= 2) {
				krg_place(&P, T);
				fill(&g, v == 3 ? 100 : 1 + (int)(krppcu_rnd(&g) % 12));
			}
			fill(&g, (int)(krppcu_rnd(&g) % 6));
			switch (setter) {	/* T from: a compare, sett / clrt, the block before (a bra between), the state */
			case 0: krg_word(&P, (u16)(0x3000 | (krppcu_rnd(&g) & 0xFF0) | ((krppcu_rnd(&g) & 1) ? 6 : 0))); break;
			case 1: krg_word(&P, (krppcu_rnd(&g) & 1) ? 0x0018 : 0x0008); break;
			case 2: {
				const int n = krg_label(&P);
				krg_word(&P, (u16)(0x3000 | (krppcu_rnd(&g) & 0xFF0)));
				krg_ref(&P, 0xA000, FX_D12, n);
				krg_word(&P, 0x0009);
				krg_place(&P, n);
				break;
			}
			default: break;
			}
			if (v == 3) {	/* pad the loop to d = -128: T is 126 words before the branch */
				for (i = 0, pad = 0; i < P.nop; i++)
					pad += P.op[i].type == KRG_INSN;
				fill(&g, 126 - pad);
			}
			krg_ref(&P, bf ? 0x8B00 : 0x8900, FX_D8, T);
			fill(&g, 1 + (int)(krppcu_rnd(&g) % 3));	/* fall-through */
			stop();
			if (v < 2) {
				if (v == 1) {	/* d = 127 */
					int before = 0, b = 0;
					for (i = 0; i < P.nop; i++)
						if (P.op[i].type == KRG_INSN) {
							before++;
							if (P.op[i].fix == FX_D8)
								b = before;
						}
					fill(&g, 127 + b + 1 - before);
				}
				krg_place(&P, T);
				fill(&g, 1 + (int)(krppcu_rnd(&g) % 3));
				stop();
			}
			if (krg_finish(&P) != 0) {
				krppcu_fail(r, "U3c trial=%u layout_did_not_assemble v=%d", t, v);
				continue;
			}
			nv[v]++;
			diff_both(r, &g, bf ? "bf" : "bt", t);
		}
	}
	krppcu_note(r, "fwd_near=%u fwd_127=%u back=%u back_128=%u", nv[0], nv[1], nv[2], nv[3]);
}

/* live blocks the JIT run built (the pool after krblk_flush_all, slots 1..built) that start at pc */
static int live_at(u32 pc, u32 built, const krblk **out)
{
	const krblk *pool = krblk_pool_base(NULL);
	u32 i;
	int n = 0;
	for (i = 1; i <= built; i++)
		if (!pool[i].dead && pool[i].pc == pc) {
			n++;
			if (out)
				*out = &pool[i];
		}
	return n;
}

void krppcu_U3d(struct krppcu_res *r, uint32_t seed)
{
	static krg_snap snaps[KRG_MAX_SLICES];
	krppcu_rng g;
	unsigned s, t, both = 0, runs = 0;
	char d[160];

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(800); t++) {
			const int m = 2 + (int)(krppcu_rnd(&g) % 28), k = 1 + (int)(krppcu_rnd(&g) % (u32)(m - 1));
			int X, M, top, i, res;
			u32 b0;
			krg_begin(&P, some_org(&g, 80));
			X = krg_label(&P);
			M = krg_label(&P);
			top = krg_label(&P);
			krg_word(&P, 0xED03);			/* mov #3,R13 */
			krg_place(&P, top);
			krg_ref(&P, 0xB000, FX_D12, X);		/* bsr X: X's block is compiled first */
			krg_word(&P, 0x0009);
			krg_ref(&P, 0xB000, FX_D12, M);		/* bsr M: into its middle */
			krg_word(&P, 0x0009);
			krg_word(&P, 0x4D10);			/* dt R13 */
			krg_ref(&P, 0x8B00, FX_D8, top);
			stop();
			krg_place(&P, X);
			for (i = 0; i < m; i++) {
				if (i == k)
					krg_place(&P, M);
				krg_word(&P, filler(&g));
			}
			krg_word(&P, 0x000B);
			krg_word(&P, filler(&g));
			if (krg_finish(&P) != 0)
				continue;
			krg_vec_init(&V, &P, &g, 1, 0);
			V.nslices = 1;
			V.slice[0] = 20000;
			snprintf(krppcu_where, sizeof(krppcu_where), "U3d trial=%u", t);
			krblk_flush_all();
			b0 = krblk_stats[KRBLK_ST_BUILT];
			krg_run(&V, KRPPCU_JIT, snaps);
			{	/* both live after the JIT run: X's block (it holds M's word) and M's own */
				const krblk *bx = NULL;
				const u32 built = krblk_stats[KRBLK_ST_BUILT] - b0;
				const int nx = live_at(P.lab_addr[X], built, &bx), nm = live_at(P.lab_addr[M], built, NULL);
				if (nx == 1 && nm == 1 && bx->n > k)
					both++;
				else
					krppcu_fail(r, "U3d trial=%u m=%d k=%d blocks_at_X=%d at_M=%d X_n=%d", t, m, k, nx, nm,
						    bx ? bx->n : -1);
			}
			res = krg_diff(&V, d, sizeof(d));
			r->n++;
			runs++;
			if (res) {
				krppcu_fail(r, "U3d trial=%u m=%d k=%d warm=%d %s", t, m, k, V.warm, d);
				if (printed++ < 2)
					krg_print(&P, &V.S, "U3d");
			}
		}
	}
	krppcu_note(r, "runs=%u both_blocks_live=%u", runs, both);
}

void krppcu_U3e(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, nv[3] = { 0, 0, 0 };
	const u32 mm0 = krblk_stats[KRBLK_ST_PC_MISMATCH];

	printed = 0;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 900 * krppcu_scale; t++) {
			const int v = (int)(krppcu_rnd(&g) % 3);
			int i, S, top;
			krg_begin(&P, some_org(&g, 120) & ~0x20000000u);
			S = krg_label(&P);
			top = krg_label(&P);
			krg_word(&P, 0xED04);			/* mov #4,R13 */
			krg_place(&P, top);
			if (v == 0) {			/* two call sites */
				krg_ref(&P, 0xB000, FX_D12, S);
				krg_word(&P, filler(&g));
				fill(&g, (int)(krppcu_rnd(&g) % 4));
				krg_ref(&P, 0xB000, FX_D12, S);
				krg_word(&P, filler(&g));
			} else if (v == 1) {		/* two mirrors of S: jsr @R0 with R0 = S, then S | 0x20000000 */
				krg_addr_r0(&P, S, 0);
				krg_word(&P, 0x400B);
				krg_word(&P, 0x0009);
				krg_addr_r0(&P, S, 0x20000000u);
				krg_word(&P, 0x400B);
				krg_word(&P, 0x0009);
			} else {			/* a loop entered in its middle: bra mid; top2: a; mid: b; dt; bf top2 */
				const int mid = krg_label(&P), top2 = krg_label(&P);
				krg_word(&P, (u16)(0xEE00 | (1 + (krppcu_rnd(&g) % 6))));	/* mov #n,R14 */
				krg_ref(&P, 0xA000, FX_D12, mid);
				krg_word(&P, filler(&g));
				krg_place(&P, top2);
				fill(&g, 1 + (int)(krppcu_rnd(&g) % 8));
				krg_place(&P, mid);
				fill(&g, 1 + (int)(krppcu_rnd(&g) % 8));
				krg_word(&P, 0x4E10);		/* dt R14 */
				krg_ref(&P, 0x8B00, FX_D8, top2);
			}
			krg_word(&P, 0x4D10);			/* dt R13 */
			krg_ref(&P, 0x8B00, FX_D8, top);
			stop();
			krg_place(&P, S);
			for (i = 1 + (int)(krppcu_rnd(&g) % 40); i; i--)
				krg_word(&P, filler(&g));
			krg_word(&P, 0x000B);
			krg_word(&P, filler(&g));
			if (krg_finish(&P) != 0)
				continue;
			nv[v]++;
			diff_both(r, &g, v == 0 ? "two_calls" : v == 1 ? "two_mirrors" : "loop_mid", t);
		}
	}
	krppcu_note(r, "two_calls=%u two_mirrors=%u loop_mid=%u pc_mismatch_rebuilds=%u", nv[0], nv[1], nv[2],
		    (unsigned)(krblk_stats[KRBLK_ST_PC_MISMATCH] - mm0));
}
