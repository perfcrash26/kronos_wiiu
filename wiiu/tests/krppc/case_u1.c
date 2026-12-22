/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U1 / U10: every SH-2 instruction word, generated code (krppc, in the simulator on x86) against the interpreter's
 * handler, from the same state; the whole context and the data windows + open rows must agree.
 *   U1a  every decoded word, its own one-instruction block, random states
 *   U1b  the same, edge-value states (0, 1, -1, 0x7FFFFFFF, 0x80000000, 16- and 8-bit edges; MACH near saturation)
 *   U1c  every word that may sit in a delay slot, in the slot of bra, bsr, bt/s, bf/s, jmp, jsr, braf, bsrf, rts
 *   U1d  undecoded words: the illegal-instruction exception (SR, PC + 2 pushed, PC from VBR + 16) on both
 *   U1e  block-end words in a delay slot: krppc leaves the branch to its handler (Kronos has no slot-illegal
 *        exception: SH2delay runs the word), the result is the interpreter's
 *   U1f  memory words in a delay slot with the bus flag clear at the block entry (regression)
 *   U10  mac.l / mac.w, every register pair, the mac self-test's state mix (krppc_selftest.c), many trials
 * Per instruction kind a "krppcu: cov" line: words, natively compiled, left to the handler (fallbacks are checked
 * too), failures. */
#include <stdio.h>
#include <string.h>
#include "krppcu.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "memory.h"

struct cov {
	u32 words[KRK_COUNT], native[KRK_COUNT], fails[KRK_COUNT];
};

static SH2_struct base, A, B, S;
static krppcu_mem pre, post_jit, post_int;

/* the code window: nops (a stray or a next-instruction fetch runs a nop), then the test words at KRPPCU_PC */
static void code_window(const u16 *w, int n)
{
	u32 i;
	for (i = 0; i < KRPPCU_CODE_WIN; i += 2)
		T2WriteWord(HighWram, KRPPCU_CODE_OFF + i, 0x0009);
	krppcu_put_words(KRPPCU_PC, w, n);
}

/* one trial on state S (set by the caller): generated code on A, the handlers on B, compare; memory back as before */
static int trial(struct krppcu_res *r, krblk *b, const char *what, u32 t)
{
	char d[120];
	int bad = 0;

	snprintf(krppcu_where, sizeof(krppcu_where), "%s trial=%u", what, (unsigned)t);
	memcpy(&A, &S, sizeof(A));
	memcpy(&B, &S, sizeof(B));
	krppcu_mem_save(&pre);
	krppcu_run_jit(&A, b);
	krppcu_mem_save(&post_jit);
	krppcu_mem_load(&pre);
	krppcu_run_interp(&B, b);
	krppcu_mem_save(&post_int);
	r->n++;
	if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || krppcu_mem_cmp(&post_jit, &post_int, d, sizeof(d))) {
		krppcu_fail(r, "%s trial=%u jit:interp %s", what, (unsigned)t, d);
		bad = 1;
	}
	krppcu_mem_load(&pre);
	return bad;
}

static void cov_print(struct krppcu_res *r, const char *id, const struct cov *c)
{
	u32 k, w = 0, nat = 0, kinds = 0;
	for (k = 0; k < KRK_COUNT; k++)
		if (c->words[k]) {
			krppcu_log("cov case=%s kind=%s words=%u native=%u fallback=%u fails=%u", id, krppc_kind_name[k],
				   (unsigned)c->words[k], (unsigned)c->native[k], (unsigned)(c->words[k] - c->native[k]),
				   (unsigned)c->fails[k]);
			w += c->words[k];
			nat += c->native[k];
			kinds++;
		}
	krppcu_note(r, "kinds=%u words=%u native=%u fallback=%u", (unsigned)kinds, (unsigned)w, (unsigned)nat,
		    (unsigned)(w - nat));
}

/* guard: nothing outside the windows changed (a stray store) since the last check */
static void guard(struct krppcu_res *r, uint32_t *h, unsigned w)
{
	const uint32_t now = krppcu_mem_guard();
	if (now != *h) {
		krppcu_fail(r, "stray_store:Work_RAM_outside_the_windows_changed_by_words_up_to=%04x", w);
		*h = now;
	}
}

static void begin(krppcu_rng *g, uint32_t seed)
{
	krppcu_rng_seed(g, seed);
	memcpy(&base, MSH2, sizeof(base));
	krppcu_mem_fill(g);
}

//////////////////////////////////////////////////////////////////////////////
// U1a, U1b, U10: one-instruction blocks

static int any_decoded(u16 w) { return krppcu_kind[w] != KRK_undecoded; }
static int is_mac(u16 w) { return krppcu_kind[w] == KRK_macl || krppcu_kind[w] == KRK_macw; }

static void sweep_single(struct krppcu_res *r, uint32_t seed, const char *id, int (*want)(u16), unsigned trials,
			 int edge)
{
	static struct cov c;
	krppcu_rng g;
	uint32_t h;
	unsigned s, t, w;
	char what[48];

	memset(&c, 0, sizeof(c));
	for (s = 0; s < krppcu_seeds; s++) {
		begin(&g, seed + s);
		h = krppcu_mem_guard();
		for (w = 0; w < 0x10000; w++) {
			const u16 words[2] = { (u16)w, 0x0009 };   /* a branch's delay slot: nop */
			krblk *b;
			int nat, f = 0;
			if (!want((u16)w))
				continue;
			code_window(words, 2);
			b = krppcu_block(KRPPCU_PC, words, 1, 0x0009);
			if (krppcu_compile(b, &nat) != 1) {
				krppcu_fail(r, "w=%04x(%s) not_compiled", w, krppc_kind_name[krppcu_kind[w]]);
				continue;
			}
			snprintf(what, sizeof(what), "w=%04x(%s)%s", w, krppc_kind_name[krppcu_kind[w]], edge ? "edge" : "");
			for (t = 0; t < krppcu_n(trials); t++) {
				memcpy(&S, &base, sizeof(S));
				krppcu_state(&S, &g, (u16)w, -1, edge);
				f |= trial(r, b, what, t);
			}
			if (s == 0) {
				c.words[krppcu_kind[w]]++;
				c.native[krppcu_kind[w]] += nat > 0;
			}
			c.fails[krppcu_kind[w]] += f;
			if ((w & 0xFF) == 0xFF)
				guard(r, &h, w);
		}
		guard(r, &h, 0xFFFF);
	}
	cov_print(r, id, &c);
}

void krppcu_U1a(struct krppcu_res *r, uint32_t seed) { sweep_single(r, seed, "U1a", any_decoded, 4, 0); }
void krppcu_U1b(struct krppcu_res *r, uint32_t seed) { sweep_single(r, seed, "U1b", any_decoded, 4, 1); }
void krppcu_U10(struct krppcu_res *r, uint32_t seed) { sweep_single(r, seed, "U10", is_mac, 300, 1); }

//////////////////////////////////////////////////////////////////////////////
// U1c, U1e: words in a delay slot

enum { BR_BRA, BR_BSR, BR_BTS, BR_BFS, BR_JMP, BR_JSR, BR_BRAF, BR_BSRF, BR_RTS, BR_N };
static const char *const br_name[BR_N] = { "bra", "bsr", "bt/s", "bf/s", "jmp", "jsr", "braf", "bsrf", "rts" };

/* the branch word of variant v; *reg: the target register (jmp, jsr, braf, bsrf), -1 else */
static u16 branch_word(int v, krppcu_rng *g, unsigned avoid, int *reg)
{
	/* static targets near the block (inside the code window), not the branch or its slot: a slot that runs the word
	   at the target at once (ldc Rm,SR) would run the branch again, without end, in the interpreter too */
	static const int disp[10] = { -6, -5, -4, -3, 0, 2, 3, 4, 5, 6 };
	const int d = disp[krppcu_rnd(g) % 10];
	int j;

	*reg = -1;
	if (v >= BR_JMP && v <= BR_BSRF) {
		do
			j = (int)(krppcu_rnd(g) & 15);
		while (avoid & (1u << j));
		*reg = j;
	}
	switch (v) {
	case BR_BRA: return (u16)(0xA000 | (d & 0xFFF));
	case BR_BSR: return (u16)(0xB000 | (d & 0xFFF));
	case BR_BTS: return (u16)(0x8D00 | (d & 0xFF));
	case BR_BFS: return (u16)(0x8F00 | (d & 0xFF));
	case BR_JMP: return (u16)(0x402B | j << 8);
	case BR_JSR: return (u16)(0x400B | j << 8);
	case BR_BRAF: return (u16)(0x0023 | j << 8);
	case BR_BSRF: return (u16)(0x0003 | j << 8);
	}
	return 0x000B;   /* rts */
}

/* registers the slot word uses for addresses (the branch's target register must be another one) */
static unsigned slot_regs(u16 w)
{
	unsigned base, index;
	int gbr, stack;
	krppcu_addr_roles(w, &base, &index, &gbr, &stack);
	return base | (index ? 1u : 0) | (stack ? 0x8000u : 0);
}

static int slot_word(u16 w) { return krppcu_kind[w] != KRK_undecoded && !krppcu_block_end(w); }
static int slot_illegal(u16 w) { return krppcu_kind[w] != KRK_undecoded && krppcu_block_end(w); }

/* abus0: the bus flag clear at the block entry (else random) */
static void sweep_slot(struct krppcu_res *r, uint32_t seed, const char *id, int (*want)(u16), int expect_native,
		       int abus0)
{
	static struct cov c;
	static u32 vnat[BR_N], vn[BR_N];
	krppcu_rng g;
	uint32_t h;
	unsigned s, w;
	int v;
	char what[64];

	memset(&c, 0, sizeof(c));
	memset(vnat, 0, sizeof(vnat));
	memset(vn, 0, sizeof(vn));
	for (s = 0; s < krppcu_seeds; s++) {
		begin(&g, seed + s);
		h = krppcu_mem_guard();
		for (w = 0; w < 0x10000; w++) {
			int f = 0, natw = 0;
			unsigned t;
			if (!want((u16)w))
				continue;
			for (v = 0; v < BR_N; v++)
				for (t = 0; t < krppcu_scale; t++) {
					int reg, nat;
					const u16 br = branch_word(v, &g, slot_regs((u16)w), &reg);
					const u16 words[4] = { br, (u16)w, 0x0009, 0x0009 };
					krblk *b;
					code_window(words, 4);
					b = krppcu_block(KRPPCU_PC, words, 1, (u16)w);
					if (krppcu_compile(b, &nat) != 1) {
						krppcu_fail(r, "w=%04x(%s) in %s not_compiled", w,
							    krppc_kind_name[krppcu_kind[w]], br_name[v]);
						continue;
					}
					natw |= nat > 0;
					if (s == 0 && t == 0) {
						vn[v]++;
						vnat[v] += nat > 0;
					}
					if (expect_native == 0 && nat) {
						krppcu_fail(r, "w=%04x(%s) in %s compiled natively (want the handler)", w,
							    krppc_kind_name[krppcu_kind[w]], br_name[v]);
						f = 1;
					}
					memcpy(&S, &base, sizeof(S));
					krppcu_state(&S, &g, br, (int)w, krppcu_rnd(&g) & 1);
					if (abus0)
						S.isAccessingCPUBUS = 0;
					/* the target near the block: PC-relative slots (and stray fetches) stay in the code window */
					if (reg >= 0)
						S.regs.R[reg] = v == BR_BRAF || v == BR_BSRF ? (u32)(8 + 2 * (krppcu_rnd(&g) % 64))
										   : KRPPCU_PC + 8 + 2 * (krppcu_rnd(&g) % 64);
					if (v == BR_RTS)
						S.regs.PR = KRPPCU_PC + 8 + 2 * (krppcu_rnd(&g) % 64);
					snprintf(what, sizeof(what), "w=%04x(%s)in_%s=%04x", w, krppc_kind_name[krppcu_kind[w]],
						 br_name[v], br);
					f |= trial(r, b, what, t);
				}
			if (s == 0) {
				c.words[krppcu_kind[w]]++;
				c.native[krppcu_kind[w]] += natw;
			}
			c.fails[krppcu_kind[w]] += f;
			if ((w & 0xFF) == 0xFF)
				guard(r, &h, w);
		}
	}
	cov_print(r, id, &c);
	for (v = 0; v < BR_N; v++)
		krppcu_log("cov case=%s branch=%s slot_words=%u branch_native=%u", id, br_name[v], (unsigned)vn[v],
			   (unsigned)vnat[v]);
}

void krppcu_U1c(struct krppcu_res *r, uint32_t seed) { sweep_slot(r, seed, "U1c", slot_word, -1, 0); }
void krppcu_U1e(struct krppcu_res *r, uint32_t seed) { sweep_slot(r, seed, "U1e", slot_illegal, 0, 0); }
/* U1f (regression, krppc_branch.c dslot_kind): a memory word in the slot with the bus flag clear at the block entry.
   The dry run of the slot left the flag "known", so the fetch before the slot skipped its test and the flag stayed
   clear (the interpreter's fetch sets it). */
static int slot_mem(u16 w)
{
	unsigned base, index;
	int gbr, stack;
	return slot_word(w) && (krppcu_addr_roles(w, &base, &index, &gbr, &stack) || krppcu_kind[w] == KRK_movli ||
				krppcu_kind[w] == KRK_movwi);
}
void krppcu_U1f(struct krppcu_res *r, uint32_t seed) { sweep_slot(r, seed, "U1f", slot_mem, -1, 1); }

//////////////////////////////////////////////////////////////////////////////
// U1d: undecoded words

void krppcu_U1d(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, w, nw = 0;
	uint32_t h;
	char what[40];

	for (s = 0; s < krppcu_seeds; s++) {
		begin(&g, seed + s);
		h = krppcu_mem_guard();
		for (w = 0; w < 0x10000; w++) {
			const u16 words[2] = { (u16)w, 0x0009 };
			krblk *b;
			if (krppcu_kind[w] != KRK_undecoded)
				continue;
			nw += s == 0;
			code_window(words, 2);
			b = krppcu_block(KRPPCU_PC, words, 1, 0);
			if (krppcu_compile(b, NULL) != 1) {
				krppcu_fail(r, "w=%04x not_compiled", w);
				continue;
			}
			snprintf(what, sizeof(what), "w=%04x(undecoded)", w);
			for (t = 0; t < 2 * krppcu_scale; t++) {
				u32 sp, pc_pushed, sr_pushed, vec;
				memcpy(&S, &base, sizeof(S));
				krppcu_state(&S, &g, (u16)w, -1, krppcu_rnd(&g) & 1);
				/* the expected-exception check reads the frame back: a stack in Work RAM (BIOS ROM drops the pushes) */
				S.regs.R[15] &= ~3u;
				if (S.regs.R[15] < 0x00100000u)
					S.regs.R[15] += 0x060EF800u;
				if (trial(r, b, what, t))
					continue;
				/* the exception itself (on the generated-code result A; memory is back as before, so redo it) */
				krppcu_run_jit(memcpy(&B, &S, sizeof(B)), b);
				sp = S.regs.R[15] - 8;
				memcpy(&A, &B, sizeof(A));   /* reads through a scratch copy: they move the bus flag and rows */
				pc_pushed = SH2MappedMemoryReadLong(&A, sp);
				sr_pushed = SH2MappedMemoryReadLong(&A, sp + 4);
				vec = SH2MappedMemoryReadLong(&A, S.regs.VBR + 16);
				if (B.regs.R[15] != sp || pc_pushed != KRPPCU_PC + 2 || sr_pushed != S.regs.SR.all ||
				    B.regs.PC != vec ||
				    ((B.cycles - S.cycles - 1) & 1) || B.cycles - S.cycles - 1 > 12)   /* 1 + row changes of 3 accesses */
					krppcu_fail(r, "%s trial=%u exception: R15=%x(want %x) pushed_PC=%x pushed_SR=%x(want %x) "
						    "PC=%x(want %x) cycles=+%u(want 1 + rows)", what, t, (unsigned)B.regs.R[15], (unsigned)sp,
						    (unsigned)pc_pushed, (unsigned)sr_pushed, (unsigned)S.regs.SR.all,
						    (unsigned)B.regs.PC, (unsigned)vec, (unsigned)(B.cycles - S.cycles));
				krppcu_mem_load(&pre);
			}
			if ((w & 0xFF) == 0xFF)
				guard(r, &h, w);
		}
	}
	krppcu_note(r, "undecoded_words=%u", nw);
}
