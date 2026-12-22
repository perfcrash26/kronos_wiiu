/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U8: every PowerPC instruction form krppc emits (the ppc_* encoders of ppcemit/ as krppc.c, krppc_mem.c,
 * krppc_ops.c and krppc_branch.c call them, and krppc's own li32, lis_addr, jmp_abs, bc_fwd + patch) against binutils
 * (devkitPPC in the image): each encoding written by krppc's emitter (into its buffer, krppc_emit_word) next to the
 * text it should be.
 *   1. powerpc-eabi-as assembles the expected text: the same 32-bit word, bit for bit
 *   2. powerpc-eabi-objdump disassembles the emitted word: the expected text (branches: the displacement)
 * Operands at their edges: r0 / r31, immediates 0, 1, -1, the largest and smallest, rotate and mask fields 0 / 31,
 * branch displacements up to the reach of b (+-32 MB) and bc (+-32 KB, krppc's whole block buffer), negative ones
 * sign-extended. Skipped when the tools are not there (a console runner). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "krppcu.h"
#include "krppc_int.h"

#define U8_MAX 4096
static struct u8enc {
	char text[48];		/* objdump's form; a branch: the mnemonic only */
	char as[48];		/* the assembler source when it differs (empty: text) */
	u32 word;
	int br;			/* a relative branch: disp is its displacement in bytes */
	s32 disp;
} tab[U8_MAX];
static int ntab, nbad_emit;

static void add(const char *text, u32 w)
{
	if (ntab < U8_MAX) {
		snprintf(tab[ntab].text, sizeof(tab[ntab].text), "%s", text);
		tab[ntab].word = w;
		tab[ntab].br = 0;
		tab[ntab].as[0] = 0;
		ntab++;
	}
}

static void add_br(const char *mn, u32 w, s32 disp)
{
	if (ntab < U8_MAX) {
		snprintf(tab[ntab].text, sizeof(tab[ntab].text), "%s", mn);
		tab[ntab].word = w;
		tab[ntab].br = 1;
		tab[ntab].as[0] = 0;
		tab[ntab].disp = disp;
		ntab++;
	}
}

/* one emitter call that must make one word, the expected text formatted after it */
#define E(emit, ...) do { char t_[48]; J.P = 0; emit; snprintf(t_, sizeof(t_), __VA_ARGS__); \
	if (J.P != 1) nbad_emit++; else add(t_, J.buf[0]); } while (0)

static const int regs[] = { 0, 1, 3, 12, 26, 29, 31 };
#define NR ((int)(sizeof(regs) / sizeof(regs[0])))

static void collect(void)
{
	static const s32 simm[] = { 0, 1, -1, 32767, -32768, 0x1234, -0x1235 };
	static const u32 uimm[] = { 0, 1, 0xFFFF, 0x8000, 0x7FFF, 0xCE00, 0xCFF };
	static const int sh[] = { 0, 1, 15, 16, 31 };
	int i, j, k;

	ntab = nbad_emit = 0;
	/* D-form arithmetic, immediates (addi / addis with rA = 0: li / lis) */
	for (i = 0; i < NR; i++)
		for (j = 0; j < 7; j++) {
			const int d = regs[i], a = regs[(i + j) % NR];
			if (a == 0) {
				E(ppc_addi(d, 0, simm[j]), "li r%d,%d", d, simm[j]);
				E(ppc_addis(d, 0, simm[j]), "lis r%d,%d", d, simm[j]);
			} else {
				E(ppc_addi(d, a, simm[j]), "addi r%d,r%d,%d", d, a, simm[j]);
				E(ppc_addis(d, a, simm[j]), "addis r%d,r%d,%d", d, a, simm[j]);
			}
			E(ppc_cmpi(ppc_cr0, d, simm[j], 0), "cmpwi r%d,%d", d, simm[j]);
			E(ppc_cmpli(ppc_cr0, d, uimm[j], 0), "cmplwi r%d,%u", d, uimm[j]);
			E(ppc_andi(a, d, uimm[j]), "andi. r%d,r%d,%u", a, d, uimm[j]);
			E(ppc_andis(a, d, uimm[j]), "andis. r%d,r%d,%u", a, d, uimm[j]);
			if (a | d | (int)uimm[j])   /* xori r0,r0,0: objdump says xnop */
				E(ppc_xori(a, d, uimm[j]), "xori r%d,r%d,%u", a, d, uimm[j]);
			E(ppc_xoris(a, d, uimm[j]), "xoris r%d,r%d,%u", a, d, uimm[j]);
			if (uimm[j])
				E(ppc_ori(a, d, uimm[j]), "ori r%d,r%d,%u", a, d, uimm[j]);
		}
	E(ppc_mr(3, 31), "ori r3,r31,0");   /* krppc's mr is ori rA,rS,0 */
	E(ppc_mr(31, 3), "ori r31,r3,0");
	E(ppc_ori(0, 0, 0), "nop");
	/* loads and stores, d(rA) and indexed */
	for (i = 0; i < NR; i++)
		for (j = 0; j < 7; j++) {
			const int d = regs[i], a = regs[(i + j + 1) % NR], b = regs[(i + 2 * j + 2) % NR];
			const s32 o = simm[j];
			if (a == 0)
				continue;
			E(ppc_lwz(d, a, o), "lwz r%d,%d(r%d)", d, o, a);
			E(ppc_stw(d, a, o), "stw r%d,%d(r%d)", d, o, a);
			E(ppc_lbz(d, a, o), "lbz r%d,%d(r%d)", d, o, a);
			E(ppc_stb(d, a, o), "stb r%d,%d(r%d)", d, o, a);
			E(ppc_sth(d, a, o), "sth r%d,%d(r%d)", d, o, a);
			E(ppc_lha(d, a, o), "lha r%d,%d(r%d)", d, o, a);
			if (d != a)
				E(ppc_stwu(d, a, o), "stwu r%d,%d(r%d)", d, o, a);
			E(ppc_lhzx(d, a, b), "lhzx r%d,r%d,r%d", d, a, b);
			E(ppc_lbzx(d, a, b), "lbzx r%d,r%d,r%d", d, a, b);
			E(ppc_lwzx(d, a, b), "lwzx r%d,r%d,r%d", d, a, b);
			E(ppc_lhax(d, a, b), "lhax r%d,r%d,r%d", d, a, b);
			E(ppc_stwx(d, a, b), "stwx r%d,r%d,r%d", d, a, b);
			E(ppc_sthx(d, a, b), "sthx r%d,r%d,r%d", d, a, b);
			E(ppc_stbx(d, a, b), "stbx r%d,r%d,r%d", d, a, b);
		}
	E(ppc_stwu(1, 1, -FRAME), "stwu r1,-%d(r1)", FRAME);
	/* X / XO-form register operations */
	for (i = 0; i < NR; i++)
		for (j = 0; j < 3; j++) {
			const int d = regs[i], a = regs[(i + 1 + j) % NR], b = regs[(i + 3 + 2 * j) % NR];
			E(ppc_add(d, a, b), "add r%d,r%d,r%d", d, a, b);
			E(ppc_subf(d, a, b), "subf r%d,r%d,r%d", d, a, b);
			E(ppc_mullw(d, a, b), "mullw r%d,r%d,r%d", d, a, b);
			E(ppc_mulhwx(d, a, b, 0), "mulhw r%d,r%d,r%d", d, a, b);
			E(ppc_mulhwux(d, a, b, 0), "mulhwu r%d,r%d,r%d", d, a, b);
			E(ppc_divwu(d, a, b), "divwu r%d,r%d,r%d", d, a, b);
			E(ppc_addcx(d, a, b, 0, 0), "addc r%d,r%d,r%d", d, a, b);
			E(ppc_addex(d, a, b, 0, 0), "adde r%d,r%d,r%d", d, a, b);
			E(ppc_neg(d, a), "neg r%d,r%d", d, a);
			E(ppc_and(d, a, b), "and r%d,r%d,r%d", d, a, b);
			E(ppc_and_(d, a, b), "and. r%d,r%d,r%d", d, a, b);
			E(ppc_andc(d, a, b), "andc r%d,r%d,r%d", d, a, b);
			if (a != b) {
				E(ppc_or(d, a, b), "or r%d,r%d,r%d", d, a, b);
				E(ppc_or_(d, a, b), "or. r%d,r%d,r%d", d, a, b);
				E(ppc_nor(d, a, b), "nor r%d,r%d,r%d", d, a, b);
			}
			E(ppc_nor(d, a, a), "not r%d,r%d", d, a);
			E(ppc_xor(d, a, b), "xor r%d,r%d,r%d", d, a, b);
			E(ppc_extsb(d, a), "extsb r%d,r%d", d, a);
			E(ppc_extsh(d, a), "extsh r%d,r%d", d, a);
			E(ppc_cntlzw(d, a), "cntlzw r%d,r%d", d, a);
			E(ppc_cmpw(d, a), "cmpw r%d,r%d", d, a);
			E(ppc_cmplw(d, a), "cmplw r%d,r%d", d, a);
			for (k = 0; k < 5; k++)
				E(ppc_srawi(d, a, sh[k]), "srawi r%d,r%d,%d", d, a, sh[k]);
		}
	/* rotates and masks, and the shift / rotate forms krppc uses (objdump's own mnemonics) */
	for (i = 0; i < NR; i++) {
		const int a = regs[i], s = regs[(i + 2) % NR];
		for (k = 1; k < 5; k++) {
			E(ppc_slwi(a, s, sh[k]), "slwi r%d,r%d,%d", a, s, sh[k]);
			E(ppc_srwi(a, s, sh[k]), "srwi r%d,r%d,%d", a, s, sh[k]);
			E(ppc_rotlwi(a, s, sh[k]), "rotlwi r%d,r%d,%d", a, s, sh[k]);
		}
		E(ppc_rlwinm(a, s, 0, 12, 31), "clrlwi r%d,r%d,12", a, s);
		E(ppc_rlwinm(a, s, 22, 22, 31), "rlwinm r%d,r%d,22,22,31", a, s);
		E(ppc_rlwinm(a, s, 21, 23, 31), "rlwinm r%d,r%d,21,23,31", a, s);
		E(ppc_rlwinm(a, s, 24, 20, 31), "rlwinm r%d,r%d,24,20,31", a, s);
		E(ppc_rlwinm(a, s, 1, 31, 31), "srwi r%d,r%d,31", a, s);
		E(ppc_rlwinm(a, s, 0, 0, 30), "clrrwi r%d,r%d,1", a, s);
		E(ppc_rlwinm(a, s, 31, 1, 0), "rlwinm r%d,r%d,31,1,0", a, s);
		E(ppc_rlwimi(a, s, 0, 31, 31), "rlwimi r%d,r%d,0,31,31", a, s);
		E(ppc_rlwimi(a, s, 1, 0, 30), "rlwimi r%d,r%d,1,0,30", a, s);
		E(ppc_rlwimi(a, s, 31, 0, 0), "rlwimi r%d,r%d,31,0,0", a, s);
		E(ppc_rlwimi(a, s, 16, 0, 15), "rlwimi r%d,r%d,16,0,15", a, s);
		E(ppc_rlwimi(a, s, 0, 16, 31), "rlwimi r%d,r%d,0,16,31", a, s);
	}
	/* condition register logic and moves, compares into every field (F2: T in a CR bit) */
	for (i = 0; i < 32; i++) {
		char n[3][12];
		int v[3];
		for (k = 0; k < 3; k++) {
			static const char *const bit[4] = { "lt", "gt", "eq", "so" };
			v[k] = (i * (5 + 2 * k) + 3 * k + (k == 2)) & 31;
			if (v[k] < 4)
				snprintf(n[k], sizeof(n[k]), "%s", bit[v[k]]);
			else
				snprintf(n[k], sizeof(n[k]), "4*cr%d+%s", v[k] >> 2, bit[v[k] & 3]);
		}
		E(ppc_crand(v[0], v[1], v[2]), "crand %s,%s,%s", n[0], n[1], n[2]);
		E(ppc_crandc(v[0], v[1], v[2]), "crandc %s,%s,%s", n[0], n[1], n[2]);
		E(ppc_crnand(v[0], v[1], v[2]), "crnand %s,%s,%s", n[0], n[1], n[2]);
		E(ppc_crorc(v[0], v[1], v[2]), "crorc %s,%s,%s", n[0], n[1], n[2]);
		if (v[1] != v[2]) {	/* else the aliases below */
			E(ppc_creqv(v[0], v[1], v[2]), "creqv %s,%s,%s", n[0], n[1], n[2]);
			E(ppc_crnor(v[0], v[1], v[2]), "crnor %s,%s,%s", n[0], n[1], n[2]);
			E(ppc_cror(v[0], v[1], v[2]), "cror %s,%s,%s", n[0], n[1], n[2]);
			E(ppc_crxor(v[0], v[1], v[2]), "crxor %s,%s,%s", n[0], n[1], n[2]);
		}
		E(ppc_crxor(v[0], v[0], v[0]), "crclr %s", n[0]);
		E(ppc_creqv(v[0], v[0], v[0]), "crset %s", n[0]);
		E(ppc_crnor(v[0], v[1], v[1]), "crnot %s,%s", n[0], n[1]);
		E(ppc_cror(v[0], v[1], v[1]), "crmove %s,%s", n[0], n[1]);
	}
	for (i = 0; i < 8; i++) {
		const int s = regs[i % NR], a = regs[(i + 3) % NR];
		E(ppc_mcrf(i, (i * 3 + 1) & 7), "mcrf cr%d,cr%d", i, (i * 3 + 1) & 7);
		E(ppc_mtcrf(0x80 >> i, s), "mtcrf %d,r%d", 0x80 >> i, s);
		E(ppc_mtcrf(0xFF, s), "mtcr r%d", s);
		E(ppc_mtcrf(0x18 | i, s), "mtcrf %d,r%d", 0x18 | i, s);
		if (i) {
			E(ppc_cmp(i, a, s, 0), "cmpw cr%d,r%d,r%d", i, a, s);
			E(ppc_cmpl(i, a, s, 0), "cmplw cr%d,r%d,r%d", i, a, s);
			E(ppc_cmpi(i, a, -5 * i, 0), "cmpwi cr%d,r%d,%d", i, a, -5 * i);
			E(ppc_cmpli(i, a, 5 * i, 0), "cmplwi cr%d,r%d,%d", i, a, 5 * i);
		}
	}
	/* special registers, branches through registers */
	for (i = 0; i < NR; i++) {
		E(ppc_mfcr(regs[i]), "mfcr r%d", regs[i]);
		E(ppc_mflr(regs[i]), "mflr r%d", regs[i]);
		E(ppc_mtlr(regs[i]), "mtlr r%d", regs[i]);
		E(ppc_mtctr(regs[i]), "mtctr r%d", regs[i]);
	}
	/* branch-always with BI = 2 (cr0 eq, ignored; binutils' blr has 0), so not the blr alias */
	E(ppc_blr(), "bclr 20,eq");
	snprintf(tab[ntab - 1].as, sizeof(tab[0].as), "bclr 20,2");
	E(ppc_bctr(), "bcctr 20,eq");
	snprintf(tab[ntab - 1].as, sizeof(tab[0].as), "bcctr 20,2");
	E(ppc_bctrl(), "bcctrl 20,eq");
	snprintf(tab[ntab - 1].as, sizeof(tab[0].as), "bcctrl 20,2");
}

/* the relative branches: the encoders at their reach, and krppc's own helpers (jmp_abs, bc_fwd + patch) */
static void collect_branches(void)
{
	static const s32 bdisp[] = { 0, 4, -4, 0x100, -0x100, 0x1FFFFFC, -0x2000000, 0x1000000, -0x1FFF000 };
	static const s32 cdisp[] = { 0, 4, -4, 0x7FFC, -0x8000, 0x4000, -0x4000 };
	static const struct { int bo, bi; const char *mn; } cc[4] = {
		{ BO_TRUE, BI_CR0_EQ, "beq" }, { BO_FALSE, BI_CR0_EQ, "bne" }, { BO_TRUE, BI_CR0_LT, "blt" },
		{ BO_FALSE, BI_CR0_LT, "bge" } };
	const u32 org = J.org;
	unsigned i;
	int c, lk;

	for (i = 0; i < sizeof(bdisp) / sizeof(bdisp[0]); i++)
		for (lk = 0; lk < 2; lk++) {
			J.P = 0;
			ppc_bx((u32)bdisp[i] >> 2, 0, lk);
			add_br(lk ? "bl" : "b", J.buf[0], bdisp[i]);
		}
	for (i = 0; i < sizeof(cdisp) / sizeof(cdisp[0]); i++)
		for (c = 0; c < 4; c++) {
			J.P = 0;
			ppc_bcx(cc[c].bo, cc[c].bi, (u32)cdisp[i] >> 2, 0, 0);
			add_br(cc[c].mn, J.buf[0], cdisp[i]);
		}
	/* jmp_abs from where the code area's last block may sit (console: 32 MB - 4 KB) back to the stubs, and forward */
	J.P = 0;
	J.org = ((32u << 20) - 4096) / 4 - 1;
	jmp_abs(cc_base, 0);
	add_br("b", J.buf[0], -(s32)(J.org * 4));
	J.P = 0;
	J.org = 0;
	jmp_abs(cc_base + 0x1FFFFFC, 1);
	add_br("bl", J.buf[0], 0x1FFFFFC);
	/* bc_fwd then patch to the far end of the block buffer (BUF_WORDS: bc reaches it exactly), and back */
	for (c = 0; c < 4; c++) {
		int s;
		J.P = 0;
		s = bc_fwd(cc[c].bo, cc[c].bi);
		patch(s, BUF_WORDS - 1);
		add_br(cc[c].mn, J.buf[s], (BUF_WORDS - 1) * 4);
		J.P = BUF_WORDS - 1;
		s = bc_fwd(cc[c].bo, cc[c].bi);
		patch(s, 0);
		add_br(cc[c].mn, J.buf[s], -(BUF_WORDS - 1) * 4);
	}
	J.P = 0;
	patch(b_fwd(), BUF_WORDS - 1);
	add_br("b", J.buf[0], (BUF_WORDS - 1) * 4);
	J.P = BUF_WORDS - 1;
	patch(b_fwd(), 0);
	add_br("b", J.buf[BUF_WORDS - 1], -(BUF_WORDS - 1) * 4);
	J.P = 0;
	J.org = org;
}

/* li32 / lis_addr: the word pairs for values around the 16-bit edges */
static void collect_li32(void)
{
	static const u32 v[] = { 0, 5, 0xFFFFFFFFu, 0x7FFF, 0x8000, 0xFFFF8000u, 0xFFFF7FFFu, 0x10000, 0x12345678u,
				 0x80000000u, 0x0000FFFFu, 0x30000000u };
	unsigned i;
	char t[48];
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		J.P = 0;
		li32(12, v[i]);
		if ((s32)v[i] >= -32768 && (s32)v[i] <= 32767) {
			snprintf(t, sizeof(t), "li r12,%d", (int)(s32)v[i]);
			add(t, J.buf[0]);
		} else {
			snprintf(t, sizeof(t), "lis r12,%d", (int)(s16)(v[i] >> 16));
			add(t, J.buf[0]);
			if (v[i] & 0xFFFF) {
				snprintf(t, sizeof(t), "ori r12,r12,%u", (unsigned)(v[i] & 0xFFFF));
				add(t, J.buf[1]);
			}
		}
		if (J.P != ((s32)v[i] >= -32768 && (s32)v[i] <= 32767 ? 1 : (v[i] & 0xFFFF) ? 2 : 1))
			nbad_emit++;
		/* lis_addr: high part adjusted for a negative low part (HA16 / LO16) */
		J.P = 0;
		lis_addr(11, v[i]);
		snprintf(t, sizeof(t), "lis r11,%d", (int)(s16)HA16(v[i]));
		add(t, J.buf[0]);
		if (LO16(v[i])) {
			snprintf(t, sizeof(t), "addi r11,r11,%d", (int)LO16(v[i]));
			add(t, J.buf[1]);
		}
	}
	J.P = 0;
}

//////////////////////////////////////////////////////////////////////////////

static const char *tooldir(void)
{
	static char dir[256];
	const char *e = getenv("DEVKITPPC");
	snprintf(dir, sizeof(dir), "%s/bin", e && *e ? e : "/opt/devkitpro/devkitPPC");
	return dir;
}

static void norm(char *s)   /* tabs and runs of spaces to one space, no trailing space */
{
	char *d = s, *p = s;
	int sp = 0;
	for (; *p; p++) {
		if (*p == ' ' || *p == '\t' || *p == '\n') {
			sp = d != s;
			continue;
		}
		if (sp)
			*d++ = ' ';
		sp = 0;
		*d++ = *p;
	}
	*d = 0;
}

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

void krppcu_U8(struct krppcu_res *r, uint32_t seed)
{
	char dir[] = "/tmp/krppcu-u8-XXXXXX", cmd[1024], path[300], line[256];
	const char *tools = tooldir();
	FILE *f;
	int i, n_as = 0, n_dis = 0, nbr = 0;
	static u8 asbin[U8_MAX * 4];

	(void)seed;
	snprintf(path, sizeof(path), "%s/powerpc-eabi-objdump", tools);
	if (access(path, X_OK) != 0) {
		r->skip = "no_binutils_(devkitPPC)";
		return;
	}
	collect();
	collect_branches();
	collect_li32();
	if (nbad_emit)
		krppcu_fail(r, "emitter_calls_with_an_unexpected_word_count=%d", nbad_emit);
	if (!mkdtemp(dir)) {
		r->bad = 1;
		return;
	}
	/* the emitted words, and the expected text as assembler source */
	snprintf(path, sizeof(path), "%s/emit.bin", dir);
	f = fopen(path, "wb");
	for (i = 0; f && i < ntab; i++) {
		const u8 b[4] = { (u8)(tab[i].word >> 24), (u8)(tab[i].word >> 16), (u8)(tab[i].word >> 8), (u8)tab[i].word };
		fwrite(b, 1, 4, f);
	}
	if (f)
		fclose(f);
	snprintf(path, sizeof(path), "%s/exp.s", dir);
	f = fopen(path, "w");
	if (f) {
		fprintf(f, "\t.text\n");
		for (i = 0; i < ntab; i++)
			if (tab[i].br)
				fprintf(f, "\t%s .%+d\n", tab[i].text, (int)tab[i].disp);
			else
				fprintf(f, "\t%s\n", tab[i].as[0] ? tab[i].as : tab[i].text);
		fclose(f);
	}
	snprintf(cmd, sizeof(cmd),
		 "cd %s && %s/powerpc-eabi-as -mregnames -many -o exp.o exp.s 2> as.err && "
		 "%s/powerpc-eabi-objcopy -O binary -j .text exp.o exp.bin && "
		 "%s/powerpc-eabi-objdump -D -b binary -m powerpc:common -EB emit.bin > emit.dis",
		 dir, tools, tools, tools);
	if (system(cmd) != 0) {
		krppcu_fail(r, "binutils_failed_(%s/as.err)", dir);
		r->bad = 1;
		return;
	}
	/* 1. the assembler's words */
	snprintf(path, sizeof(path), "%s/exp.bin", dir);
	f = fopen(path, "rb");
	n_as = f ? (int)fread(asbin, 4, U8_MAX, f) : 0;
	if (f)
		fclose(f);
	if (n_as != ntab)
		krppcu_fail(r, "as_made_%d_words_for_%d_lines", n_as, ntab);
	for (i = 0; i < ntab && i < n_as; i++) {
		r->n++;
		if (be32(asbin + 4 * i) != tab[i].word)
			krppcu_fail(r, "as:'%s%s' emitted=%08x as=%08x", tab[i].text, tab[i].br ? "_(branch)" : "",
				    (unsigned)tab[i].word, (unsigned)be32(asbin + 4 * i));
	}
	/* 2. objdump's text of the emitted words: "   <offset>:\t<bytes> \t<text>" */
	snprintf(path, sizeof(path), "%s/emit.dis", dir);
	f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *tab1 = strchr(line, '\t'), *text;
		unsigned off;
		if (!tab1 || sscanf(line, " %x:", &off) != 1 || off % 4 || off / 4 >= (unsigned)ntab)
			continue;
		text = strchr(tab1 + 1, '\t');
		if (!text)
			continue;
		norm(++text);
		i = (int)(off / 4);
		n_dis++;
		r->n++;
		if (tab[i].br) {
			char mn[16], tgt[64];
			unsigned long t;
			nbr++;
			if (sscanf(text, "%15s %63s", mn, tgt) != 2 || strcmp(mn, tab[i].text) ||
			    (t = strtoul(tgt, NULL, 16), (s32)((u32)t - off) != tab[i].disp))
				krppcu_fail(r, "objdump:%08x='%s'(want_%s_.%+d)", (unsigned)tab[i].word, text, tab[i].text,
					    (int)tab[i].disp);
		} else if (strcmp(text, tab[i].text))
			krppcu_fail(r, "objdump:%08x='%s'(want_'%s')", (unsigned)tab[i].word, text, tab[i].text);
	}
	if (f)
		fclose(f);
	if (n_dis != ntab)
		krppcu_fail(r, "objdump_listed_%d_of_%d_words", n_dis, ntab);
	if (!r->fails) {
		snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
		(void)!system(cmd);
	}
	krppcu_note(r, "encodings=%d branches=%d dir=%s", ntab, nbr, r->fails ? dir : "-");
}
