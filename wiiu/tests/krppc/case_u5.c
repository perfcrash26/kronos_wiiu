/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* U5: memory accesses of generated code against the interpreter.
 *   U5a  every region the SH-2 reaches on the thin bus x size (8/16/32) x load / store x path (inline High Work RAM,
 *        the shared Low Work RAM stub, the call of C): one access in a two-instruction block. Per address (each
 *        mirror: cache, cache-through, the 0x1... / 0x3... aliases) the bus flag set or clear at the entry, the
 *        open row the access's or another, every page-tag bit (stores), aligned and each misalignment; a second
 *        block shape makes a High Work RAM access first (the flag is then known: the access under test does not
 *        test it). Context (values, cycles with the row changes, bus flag), the region's bytes, device registers and
 *        the open rows must equal the interpreter's, and the path must be the one expected (krppc_mem.c rules);
 *        "krppcu: cov" per region x size x direction x path.
 *   U5b  the bus flag cleared by C after an access (the test device, as SCU DMA does) with later accesses in the
 *        block: the flag-stop stub leaves the block and the dispatcher goes on (dispatcher-level, krppcu_loop.h).
 *   U5c  mac.l and mac.w, one read of which raises an interrupt (the hook of the interpreter discards the running block), the other
 *        read inline, in the Low Work RAM stub or in C: the block ends after the instruction (dispatcher-level).
 * Regions the thin bus cannot reach (no device behind them, a NULL pointer in C) are listed in README.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"
#include "scu.h"
#include "smpc.h"
#include "vdp2.h"

enum { P_INLINE, P_LWSTUB, P_C, P_N };
static const char *const path_name[P_N] = { "inline", "lwstub", "C" };
enum { RG_HW = 1, RG_LW = 2 };

struct region {
	const char *name;
	u32 addr[6];
	int ram;		/* RG_HW, RG_LW, 0 (always C) */
	int store;		/* stores are safe (no side effect the thin bus cannot carry) */
	unsigned sizes;		/* 1 | 2 | 4 */
};

static const struct region regions[] = {
	{ "hwram", { 0x060F0000, 0x070F0104, 0x260F0208, 0x370F030C, 0x160F0410, 0x27FF0514 }, RG_HW, 1, 7 },
	{ "lwram", { 0x002F0000, 0x202F0104, 0x102F0208, 0x302F030C, 0x002807F0, 0x202FFFF0 }, RG_LW, 1, 7 },
	{ "bios", { 0x00000800, 0x20000904, 0x00080A08, 0x10000B0C, 0x3007FFF0, 0 }, 0, 1, 7 },
	{ "onchip", { 0xFFFFFF00, 0xFFFFFEE0, 0xFFFFFE60, 0xFFFFFFE0, 0xFFFFFF04, 0 }, 0, 1, 7 },
	{ "dataarray", { 0xC0000000, 0xC0000404, 0xC0000FF0, 0xC1000808, 0, 0 }, 0, 1, 7 },
	{ "purge", { 0x40000000, 0x46000404, 0x5FFFFF00, 0, 0, 0 }, 0, 1, 7 },
	{ "addrarray", { 0x60000000, 0x60000404, 0x7FFFFF00, 0, 0, 0 }, 0, 1, 7 },
	{ "cache8x", { 0x860F0600, 0x802F0700, 0x90000C00, 0, 0, 0 }, 0, 1, 7 },
	{ "sdram_etc", { 0xFFFF8000, 0xE0000000, 0xFFFFC000, 0, 0, 0 }, 0, 1, 7 },
	{ "unmapped", { 0x01800000, 0x21900404, 0xA0000808, 0x217F0000, 0, 0 }, 0, 1, 7 },
	{ "cs0_nocart", { 0x22000000, 0x02400404, 0, 0, 0, 0 }, 0, 1, 7 },
	{ "smpc", { 0x20100021, 0x20100003, 0x00100005, 0x20100061, 0, 0 }, 0, 1, 7 },
	{ "scu", { 0x25FE0000, 0x25FE0004, 0x05FE0008, 0, 0, 0 }, 0, 1, 7 },
	{ "vdp2ram", { 0x25E00100, 0x05E40204, 0x25E7FF08, 0, 0, 0 }, 0, 1, 7 },
	{ "vdp2cram", { 0x25F00100, 0x05F00F04, 0, 0, 0, 0 }, 0, 1, 7 },
	{ "vdp2reg", { 0x25F80000, 0x25F80020, 0, 0, 0, 0 }, 0, 0, 7 },
	{ "testdev", { 0x21000010, 0x01000014, 0, 0, 0, 0 }, 0, 1, 7 },
};
#define NREG ((int)(sizeof(regions) / sizeof(regions[0])))

//////////////////////////////////////////////////////////////////////////////
// what a trial may change outside the context: the bytes around the address, device registers, the open rows

#define WIN 32
typedef struct {
	u8 win[2 * WIN];
	u8 scu[sizeof(Scu)], smpc[sizeof(Smpc)], vdp2[sizeof(Vdp2)];
	u32 row_hw, row_lw;
	kl_dev dev;
} side;

/* the host bytes behind address a (a window of 2 * WIN from a - WIN), NULL for none */
static u8 *backing(u32 a, u32 *mask)
{
	const u32 top = a >> 29, page = (a >> 16) & 0xFFF;
	if (top > 1 && top != 4)
		return NULL;
	if (page >= 0x600 && page <= 0x7FF) { *mask = 0xFFFFF; return HighWram; }
	if (page >= 0x020 && page <= 0x02F) { *mask = 0xFFFFF; return LowWram; }
	if (page <= 0x00F) { *mask = 0x7FFFF; return BiosRom; }
	if (page >= 0x5E0 && page <= 0x5EF) { *mask = 0x7FFFF; return Vdp2Ram; }
	if (page >= 0x5F0 && page <= 0x5F7) { *mask = 0xFFF; return Vdp2ColorRam; }
	return NULL;
}

static void side_save(side *s, u32 a)
{
	u32 mask;
	int i;
	u8 *m = backing(a, &mask);
	for (i = 0; i < 2 * WIN; i++)
		s->win[i] = m ? m[(a - WIN + i) & mask] : 0;
	memcpy(s->scu, ScuRegs, sizeof(Scu));
	memcpy(s->smpc, SmpcRegs, sizeof(Smpc));
	memcpy(s->vdp2, Vdp2Regs, sizeof(Vdp2));
	s->row_hw = lastHWRamBankCol;
	s->row_lw = lastLWRamBankCol;
	s->dev = kl_device;
}

static void side_load(const side *s, u32 a)
{
	u32 mask;
	int i;
	u8 *m = backing(a, &mask);
	if (m)
		for (i = 0; i < 2 * WIN; i++)
			m[(a - WIN + i) & mask] = s->win[i];
	memcpy(ScuRegs, s->scu, sizeof(Scu));
	memcpy(SmpcRegs, s->smpc, sizeof(Smpc));
	memcpy(Vdp2Regs, s->vdp2, sizeof(Vdp2));
	lastHWRamBankCol = s->row_hw;
	lastLWRamBankCol = s->row_lw;
	kl_device = s->dev;
}

static int side_cmp(const side *a, const side *b, u32 addr, char *d, unsigned size)
{
	int i;
	for (i = 0; i < 2 * WIN; i++)
		if (a->win[i] != b->win[i]) {
			snprintf(d, size, "mem=0x%08x:%02x:%02x", (unsigned)(addr - WIN + i), a->win[i], b->win[i]);
			return 1;
		}
	if (a->row_hw != b->row_hw || a->row_lw != b->row_lw) {
		snprintf(d, size, "rows=%x/%x:%x/%x", (unsigned)a->row_hw, (unsigned)a->row_lw, (unsigned)b->row_hw,
			 (unsigned)b->row_lw);
		return 1;
	}
	if (memcmp(a->scu, b->scu, sizeof(a->scu)) || memcmp(a->smpc, b->smpc, sizeof(a->smpc)) ||
	    memcmp(a->vdp2, b->vdp2, sizeof(a->vdp2))) {
		snprintf(d, size, "device_registers");
		return 1;
	}
	if (memcmp(&a->dev, &b->dev, sizeof(kl_dev))) {
		snprintf(d, size, "testdev=pc%x/c%x/l%x:pc%x/c%x/l%x", (unsigned)a->dev.at_pc, (unsigned)a->dev.at_cycles,
			 (unsigned)a->dev.last, (unsigned)b->dev.at_pc, (unsigned)b->dev.at_cycles, (unsigned)b->dev.last);
		return 1;
	}
	return 0;
}

//////////////////////////////////////////////////////////////////////////////
// the path krppc_mem.c takes (ram_test): inline / stub only for the RAM, aligned, the bus flag set (or known), and
// for stores no page-tag bit of the mask (High: both code bits and the other CPU's watch bit; Low: all four)

static int ram_of(u32 a)
{
	if ((a & 0xCE000000u) == 0x06000000u)
		return RG_HW;
	if ((a & 0xCFF00000u) == 0x00200000u)
		return RG_LW;
	return 0;
}

static int expect_path(u32 a, int size, int store, int bus, u8 tag)
{
	const int ram = ram_of(a);
	const u8 mask = ram == RG_HW ? KRBLK_PG_CODE | KRBLK_PG_WATCH_S : KRBLK_PG_CODE | KRBLK_PG_WATCH_M | KRBLK_PG_WATCH_S;
	if (!ram || (a & (u32)(size - 1)) || !bus || (store && (tag & mask)))
		return P_C;
	return ram == RG_HW ? P_INLINE : P_LWSTUB;
}

static const int rd_sig[5] = { 0, KRPPC_SIG_RD8, KRPPC_SIG_RD16, 0, KRPPC_SIG_RD32 };
static const int wr_sig[5] = { 0, KRPPC_SIG_WR8, KRPPC_SIG_WR16, 0, KRPPC_SIG_WR32 };

//////////////////////////////////////////////////////////////////////////////
// U5a

struct cov5 { u32 n[NREG][3][2][P_N], f[NREG][3][2][P_N]; };
static SH2_struct S, A, B;
static side pre, sa, sb;

static int size_idx(int size) { return size == 1 ? 0 : size == 2 ? 1 : 2; }

/* one trial: state S, the block b, the address a; path checked, everything compared */
static void trial5(struct krppcu_res *r, krblk *b, int rg, u32 a, int size, int store, int shape, u8 tag,
		   int bus, struct cov5 *cov, const char *what)
{
	char d[160];
	int path, want, bad = 0;
	const int sig = store ? wr_sig[size] : rd_sig[size];
	const u32 page = (a >> 8) & 0xFFF;
	const int tarea = ram_of(a) == RG_LW ? 0 : 1;
	u8 *const tagp = ram_of(a) ? &krblk_codepg[tarea][page] : NULL;

	snprintf(krppcu_where, sizeof(krppcu_where), "U5a %s", what);
	if (tagp)
		*tagp = tag;
	side_save(&pre, a);
	memcpy(&A, &S, sizeof(A));
	memcpy(&B, &S, sizeof(B));
	want = expect_path(a, size, store, bus || shape == 1, tag);
#ifdef KRPPC_SIM
	const u64 calls0 = krppc_sim_calls[sig] + (shape == 1 && !bus && sig == KRPPC_SIG_RD32);   /* shape 1: its first access */
	krppcu_run_jit(&A, b);
	path = krppc_sim_calls[sig] != calls0 ? P_C : ram_of(a) == RG_HW ? P_INLINE : ram_of(a) == RG_LW ? P_LWSTUB : P_C;
#else
	(void)sig;
	krppcu_run_jit(&A, b);
	path = want;	/* native code counts no C calls: the path is checked on x86 only, the values here */
#endif
	side_save(&sa, a);
	side_load(&pre, a);
	krppcu_run_interp(&B, b);
	side_save(&sb, a);
	side_load(&pre, a);
	if (tagp)
		*tagp = 0;
	r->n++;
	if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || side_cmp(&sa, &sb, a, d, sizeof(d))) {
		krppcu_fail(r, "%s jit:interp %s", what, d);
		bad = 1;
	} else if (path != want) {
		krppcu_fail(r, "%s path=%s(want_%s)", what, path_name[path], path_name[want]);
		bad = 1;
	}
	cov->n[rg][size_idx(size)][store][path]++;
	cov->f[rg][size_idx(size)][store][path] += bad;
}

/* the devices the thin bus lacks but can carry (plain register blocks and RAMs), the test device; BIOS ROM kept
   (U5a writes random bytes into it, the other cases read it) */
static u8 bios_keep[0x80000];
static void devices_on(void)
{
	memcpy(bios_keep, BiosRom, sizeof(bios_keep));
	snprintf(krppcu_where, sizeof(krppcu_where), "U5 device init");
	if (!ScuRegs)
		ScuInit();
	if (!SmpcRegs)
		SmpcInit(0, 1, NULL, 0);
	if (!Vdp2Regs) {   /* Vdp2Init without its colour-line sync (that needs the renderer) */
		Vdp2Regs = (Vdp2 *)calloc(1, sizeof(Vdp2));
		Vdp2Ram = T1MemoryInit(0x100000);
		Vdp2ColorRam = T2MemoryInit(0x1000);
	}
	kl_dev_on();
}

static void devices_off(void)
{
	kl_dev_off();
	ScuDeInit();
	SmpcDeInit();
	SmpcRegs = NULL;
	Vdp2DeInit();
	memcpy(BiosRom, bios_keep, sizeof(bios_keep));
}

void krppcu_U5a(struct krppcu_res *r, uint32_t seed)
{
	static struct cov5 cov;
	static const u8 tags[6] = { 0, KRBLK_PG_CODE_M, KRBLK_PG_CODE_S, KRBLK_PG_WATCH_M, KRBLK_PG_WATCH_S,
				    KRBLK_PG_CODE_M | KRBLK_PG_WATCH_S };
	krppcu_rng g;
	unsigned s;
	int rg, i, size, store, shape;
	char what[120];

	memset(&cov, 0, sizeof(cov));
	devices_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (shape = 0; shape < 2; shape++)
			for (store = 0; store < 2; store++)
				for (size = 1; size <= 4; size <<= 1) {
					/* shape 0: the access, add #1,R7; shape 1: mov.l @R4,R3 (High Work RAM), the access */
					const u16 acc = (u16)(store ? 0x2210 : 0x6120) | (size == 1 ? 0 : size == 2 ? 1 : 2);
					const u16 words[2] = { shape ? 0x6342 : acc, shape ? acc : 0x7701 };
					krblk *b;
					int nat;
					krppcu_put_words(KRPPCU_PC, words, 2);
					b = krppcu_block(KRPPCU_PC, words, 2, 0);
					if (krppcu_compile(b, &nat) != 1 || nat != 2) {
						krppcu_fail(r, "block=%04x,%04x not_compiled_natively(native=%d)", words[0], words[1], nat);
						continue;
					}
					for (rg = 0; rg < NREG; rg++) {
						const struct region *R = &regions[rg];
						if (!(R->sizes & (unsigned)size) || (store && !R->store))
							continue;
						for (i = 0; i < 6 && R->addr[i]; i++) {
							int bus, row, mis, ti;
							for (bus = 0; bus < 2; bus++)
								for (row = 0; row < 2; row++)
									for (mis = 0; mis < size; mis++)
										for (ti = 0; ti < (store && R->ram ? 6 : 1); ti++) {
											const u32 a = (R->addr[i] & ~(u32)(size - 1)) + (u32)mis;
											u32 mask;
											int k;
											u8 *m = backing(a, &mask);
											memcpy(&S, MSH2, sizeof(S));
											memset(&S.regs, 0, sizeof(S.regs));
											for (k = 0; k < 16; k++)
												S.regs.R[k] = krppcu_rnd(&g);
											S.regs.R[2] = a;
											if (R->addr[0] == 0xC0000000u)	/* the cache data array is in the context */
												for (k = 0; k < (int)sizeof(S.DataArray); k++)
													S.DataArray[k] = (u8)krppcu_rnd(&g);
											S.regs.R[4] = 0x060F8000u;
											S.regs.SR.all = 0xF0;
											S.regs.PC = KRPPCU_PC;
											S.cycles = 1000 + (krppcu_rnd(&g) & 0xFF);
											S.target_cycles = S.cycles + 100000;
											S.isAccessingCPUBUS = (u8)bus;
											S.isDelayed = 0;
											S.interruptReturnAddress = 0;
											S.branchDepth = 0;
											lastHWRamBankCol = row ? (a >> 10) & 0x3FF : (krppcu_rnd(&g) & 0x3FF);
											lastLWRamBankCol = row ? (a >> 11) & 0x1FF : (krppcu_rnd(&g) & 0x1FF);
											if (m)
												for (k = -WIN; k < WIN; k++)
													m[(a + (u32)k) & mask] = (u8)krppcu_rnd(&g);
											snprintf(what, sizeof(what), "%s@%08x:size=%d:%s:shape=%d:bus=%d:row=%s:tag=%x",
												 R->name, (unsigned)a, size, store ? "store" : "load", shape,
												 bus, row ? "same" : "other", tags[ti]);
											trial5(r, b, rg, a, size, store, shape, tags[ti], bus, &cov, what);
										}
						}
					}
				}
	}
	devices_off();
	for (rg = 0; rg < NREG; rg++)
		for (size = 0; size < 3; size++)
			for (store = 0; store < 2; store++)
				for (i = 0; i < P_N; i++)
					if (cov.n[rg][size][store][i])
						krppcu_log("cov case=U5a region=%s size=%d dir=%s path=%s n=%u fails=%u", regions[rg].name,
							   1 << size, store ? "store" : "load", path_name[i], (unsigned)cov.n[rg][size][store][i],
							   (unsigned)cov.f[rg][size][store][i]);
	krppcu_note(r, "regions=%d", NREG);
#ifndef KRPPC_SIM
	krppcu_note(r, "paths=not_checked_(native_code_counts_no_calls)");
#endif
}

//////////////////////////////////////////////////////////////////////////////
// U5b: the bus flag cleared by C between accesses

/* master loop: n rounds of (load Low / High Work RAM, a device store that clears the flag (or a plain one), loads
   and stores after it in the same block, a count); R8 rounds */
static void prog_abus(kla *a, krppcu_rng *g, int clear_reg)
{
	int i;
	kla_init(a, KRPPCU_PC);
	kla_label(a, 0);
	kla_w(a, SH_MOVLL(9, 1));		/* mov.l @R9,R1   (Low Work RAM) */
	kla_w(a, SH_MOVLS(1, clear_reg));	/* mov.l R1,@Rc   (device: flag clear, or a plain register) */
	for (i = 0; i < 4; i++) {		/* accesses that count on the flag (High, Low, both sizes) */
		switch (krppcu_rnd(g) & 3) {
		case 0: kla_w(a, SH_MOVLL(10, 2)); break;	/* mov.l @R10,R2 (High) */
		case 1: kla_w(a, SH_MOVWS(2, 10)); break;	/* mov.w R2,@R10 */
		case 2: kla_w(a, SH_MOVBL(9, 3)); break;	/* mov.b @R9,R3 (Low) */
		default: kla_w(a, SH_ADD(1, 4)); break;
		}
	}
	kla_w(a, SH_ADDI(4, 10));
	kla_w(a, SH_DT(8));
	kla_br(a, SH_BF, 0);
	kla_w(a, SH_SELF);
	kla_w(a, SH_NOP);
}

void krppcu_U5b(struct krppcu_res *r, uint32_t seed)
{
	static kla a;
	static kl_run run;
	krppcu_rng g;
	unsigned s, t;
	char what[64];

	kl_dev_on();
	kl_tally_reset();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(24); t++) {
			const int clear = (t & 1) == 0;
			prog_abus(&a, &g, 11);
			if (kla_end(&a)) {
				r->bad = 1;
				return;
			}
			kla_put(&a);
			krppcu_mem_fill(&g);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, KRPPCU_PC, 0);
			run.m.regs.R[8] = 20 + krppcu_rnd(&g) % 60;
			run.m.regs.R[9] = 0x002F0000u + (krppcu_rnd(&g) & 0x3FC);
			run.m.regs.R[10] = 0x060F0000u + (krppcu_rnd(&g) & 0x3FC);
			run.m.regs.R[11] = KL_DEV + (clear ? KL_DEV_ABUS : 0x40);
			kl_quanta(&run, &g, 40);
			snprintf(what, sizeof(what), "U5b:seed=%u:t=%u:%s", seed + s, t, clear ? "flag_cleared" : "plain");
			kl_diff(r, &run, what);
		}
	}
	kl_dev_off();
	kl_tally_note(r);
}

//////////////////////////////////////////////////////////////////////////////
// U5c: mac.l / mac.w, one read of which raises an interrupt

void krppcu_U5c(struct krppcu_res *r, uint32_t seed)
{
	static const struct { const char *name; u32 at; } other[] = {	/* where the other read goes; in C: all but the first two */
		{ "high", 0x060F0000u }, { "low", 0x002F0000u }, { "high_odd", 0x060F0001u }, { "low_odd", 0x002F0001u },
		{ "bios", 0x00001000u }, { "device", KL_DEV + 0xC0 } };
	static const u16 h[] = { 0x7701, 0x1D77, 0x002B, 0x0009 };	/* the handler: counts, logs (the cycle with it), rte */
	static const int posts[] = { 0, 5 };
	static const char *const shape_name[] = { "mid", "bf", "slot" };
	static kla a;
	static kl_run run;
	krppcu_rng g;
	unsigned s, o, p, taken = 0, bad[2][6] = { { 0 } }, before;
	int size, first, shape, i;
	char what[100];

	kl_dev_on();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (size = 2; size <= 4; size += 2)
		for (first = 0; first < 2; first++)
		for (o = 0; o < sizeof(other) / sizeof(other[0]); o++)
		for (shape = 0; shape < 3; shape++)	/* in the middle, before dt and bf at the end; in the slot of bf/s */
		for (p = 0; p < 2; p++) {
			/* mac @Rm+,@Rn+ reads at Rn first; R11 raises: level 1 in the fourth round, by then the block is compiled */
			const u16 mac = SH_RMN(size == 4 ? 0x000F : 0x400F, first ? 9 : 11, first ? 11 : 9);
			kla_init(&a, KRPPCU_PC);
			kla_label(&a, 0);
			if (shape != 2)
				kla_w(&a, mac);
			for (i = 0; i < posts[p]; i++)
				kla_w(&a, SH_ADDI(1, 2));
			if (shape == 0)
				kla_w(&a, SH_MOVLS(2, 13));
			kla_w(&a, SH_DT(14));
			kla_br(&a, shape == 2 ? SH_BFS : SH_BF, 0);
			if (shape == 2)
				kla_w(&a, mac);
			for (i = 0; i < 20; i++)
				kla_w(&a, SH_ADDI(1, 3));
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			if (kla_end(&a)) {
				r->bad = 1;
				goto out;
			}
			memset(&kl_device, 0, sizeof(kl_device));
			krppcu_mem_fill(&g);
			kla_put(&a);
			for (i = 0; i < 4; i++)
				T2WriteWord(HighWram, 0x5000 + 2 * i, h[i]);
			for (i = 0; i < 128; i++)
				T2WriteLong(HighWram, 4 * i, 0x06005000u);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, KRPPCU_PC, 0);
			run.m.regs.SR.all = 0;
			run.m.regs.R[7] = 0;
			run.m.regs.R[9] = other[o].at - 3 * (u32)size;
			run.m.regs.R[11] = KL_DEV + KL_DEV_RIRL + 4 - 3 * (u32)size;
			run.m.regs.R[13] = KL_DEV;
			run.m.regs.R[14] = 8;
			run.slices = 30;
			for (i = 0; i < run.slices; i++)
				run.q[i] = 4 + krppcu_rnd(&g) % 40;
			snprintf(what, sizeof(what), "U5c:mac.%c:irl_by_%s:other=%s:%s:post=%d:seed=%u", size == 4 ? 'l' : 'w',
				 first ? "first" : "second", other[o].name, shape_name[shape], posts[p], seed + s);
			before = r->fails;
			kl_diff(r, &run, what);
			bad[first][o] += r->fails != before;
			taken += kl_device.nlog != 0;
		}
	}
out:
	kl_dev_off();
	if (!taken)
		r->bad = 1;
	krppcu_note(r, "interrupts=%u", taken);
	for (first = 0; first < 2; first++)
		for (o = 0; o < 6; o++)
			if (bad[first][o])
				krppcu_note(r, "fails:irl_by_%s:%s=%u", first ? "first" : "second", other[o].name, bad[first][o]);
}
