/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F4: reads of the on-chip registers and of cache-through device memory by generated code, checked before any of them is
 * done inline (measured: these reads are most of the calls of C).
 *   F4a  every on-chip address x size x addressing form, loads: value, cycles (the divide unit's stall), the timer moved
 *        on to the access's cycle, flags cleared by the read (FTCSR, CHCR), interrupts raised by it; two reads a block
 *   F4b  every on-chip address x size, stores: the same state after, DMA started by the store included
 *   F4c  SCU registers, VDP1 / VDP2 / sound RAM, BIOS and both Work RAMs, cache-through and cached: loads, two a block
 *   F4d  loops that poll on-chip registers on both CPUs while their DMA channels run (at CHCR stores and slice ends)
 *   F4e  the cache emulation on (yabsys.usecache): the recompiler must leave every block to the handlers (CCR written,
 *        purges, ways, address and data array, cached and cache-through accesses to the same memory); and off, where
 *        CCR is a plain register */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"
#include "scu.h"
#include "vdp1.h"
#include "vdp2.h"
#include "yabause.h"

extern u8 *SoundRam;
void InvalidateCache(SH2_struct *ctx);
extern scudspregs_struct *ScuDsp;
static SH2_struct S, A, B;
static krppcu_mem pre, ma, mb;
static kl_run run;
static kla a;

static void rnd_bytes(krppcu_rng *g, void *p, unsigned n)
{
	u8 *b = (u8 *)p;
	while (n--)
		*b++ = (u8)krppcu_rnd(g);
}

/* random on-chip state a running CPU can have: the timers' clocks valid, DMA channels with a bounded transfer */
static void onchip_state(SH2_struct *c, krppcu_rng *g)
{
	rnd_bytes(g, &c->onchip, sizeof(c->onchip));
	c->onchip.TCR &= 0x83;
	if ((c->onchip.TCR & 3) == 3)
		c->onchip.TCR &= 0x80;
	c->frc.shift = 3 + 2 * (c->onchip.TCR & 3);
	c->frc.leftover = krppcu_rnd(g) & ((1u << c->frc.shift) - 1);
	c->frtcycles = c->cycles - krppcu_rnd(g) % 300;
	c->divcycles = c->cycles + krppcu_rnd(g) % 80;
	if (krppcu_rnd(g) & 1)		/* compare A about now */
		c->onchip.OCRA = (u16)(c->onchip.FRC.all + krppcu_rnd(g) % 12);
	c->wdt.isenable = 0;
	c->wdt.isinterval = 0x40;
	c->wdt.shift = 1;
	c->wdt.leftover = 0;
	c->onchip.SAR0 = KRPPCU_DATA_MID + 0x06000000u - 0x400 + (krppcu_rnd(g) & 0x1FC);
	c->onchip.DAR0 = KRPPCU_DATA_MID + 0x00200000u + (krppcu_rnd(g) & 0x1FC);
	c->onchip.SAR1 = KRPPCU_DATA_MID + 0x00200000u - 0x400 + (krppcu_rnd(g) & 0x1FC);
	c->onchip.DAR1 = KRPPCU_DATA_MID + 0x06000000u + (krppcu_rnd(g) & 0x1FC);
	c->onchip.TCR0 = 1 + krppcu_rnd(g) % 40;
	c->onchip.TCR1 = 1 + krppcu_rnd(g) % 40;
	c->dma_ch0.copy_clock = c->dma_ch1.copy_clock = 0;
	c->intPriority = 0;
	c->intc.irl = c->intc.nmi = 0;
}

/* the access forms: a load (store) of size bytes at ea through base register b (R0, GBR and displacements as the form
   needs), into (from) register v; sets the registers of S; the word */
static u16 access_word(krppcu_rng *g, u32 ea, int size, int store, int b, int v)
{
	const int z = size == 1 ? 0 : size == 2 ? 1 : 2;
	const u32 d = (krppcu_rnd(g) & 7) * (u32)size;
	switch (krppcu_rnd(g) % 5) {
	case 1:				/* @(d,Rb): byte and word through R0 */
		S.regs.R[b] = ea - d;
		if (size == 4)
			return (u16)(store ? 0x1000 | b << 8 | v << 4 | d >> 2 : 0x5000 | v << 8 | b << 4 | d >> 2);
		return (u16)((store ? 0x8000 : 0x8400) | (size == 2 ? 0x100 : 0) | b << 4 | d >> (size == 2));
	case 2:				/* @(d,GBR), R0 */
		S.regs.GBR = ea - d;
		return (u16)((store ? 0xC000 : 0xC400) | z << 8 | d >> z);
	case 3:				/* @(R0,Rb) */
		if (v == 0 || b == 0)
			break;
		S.regs.R[0] = krppcu_rnd(g) & 0xFF;
		S.regs.R[b] = ea - S.regs.R[0];
		return (u16)(store ? 0x0004 | z | b << 8 | v << 4 : 0x000C | z | v << 8 | b << 4);
	case 4:				/* @Rb+ / @-Rb */
		S.regs.R[b] = store ? ea + (u32)size : ea;
		return (u16)(store ? 0x2004 | z | b << 8 | v << 4 : 0x6004 | z | v << 8 | b << 4);
	}
	S.regs.R[b] = ea;
	return (u16)(store ? 0x2000 | z | b << 8 | v << 4 : 0x6000 | z | v << 8 | b << 4);
}

/* what the devices of F4c hold outside the context */
typedef struct { Scu scu; scudspregs_struct dsp; } devs;
static devs dev0, dev1;
static int dev_use;
static void devs_put(const devs *d)
{
	if (!dev_use)
		return;
	memcpy(ScuRegs, &d->scu, sizeof(Scu));
	memcpy(ScuDsp, &d->dsp, sizeof(*ScuDsp));
	Vdp1RamReadByte(NULL, Vdp1Ram, 0);	/* its open row (static in vdp1.c) the same for both runs */
}

static unsigned early;
/* the DMA channels hold pointers to their registers in the context they were set up for (MSH2): to c's own for a run of
   c, back (as MSH2's) for the compare */
static void dma_own(SH2_struct *c, SH2_struct *of)
{
	Dmac *d0 = &c->dma_ch0, *d1 = &c->dma_ch1;
	d0->CHCR = &of->onchip.CHCR0; d0->SAR = &of->onchip.SAR0; d0->DAR = &of->onchip.DAR0;
	d0->TCR = &of->onchip.TCR0; d0->CHCRM = &of->onchip.CHCR0M; d0->VCRDMA = &of->onchip.VCRDMA0;
	d1->CHCR = &of->onchip.CHCR1; d1->SAR = &of->onchip.SAR1; d1->DAR = &of->onchip.DAR1;
	d1->TCR = &of->onchip.TCR1; d1->CHCRM = &of->onchip.CHCR1M; d1->VCRDMA = &of->onchip.VCRDMA1;
}
static int both(struct krppcu_res *r, krblk *b, const char *what)
{
	char d[160];
	int bad = 0, i;
	snprintf(krppcu_where, sizeof(krppcu_where), "%s", what);
	krppcu_mem_save(&pre);
	memcpy(&A, &S, sizeof(A));
	devs_put(&dev0);
	dma_own(&A, &A);
	krppcu_run_jit(&A, b);
	if (A.regs.PC != b->pc + 2 * (u32)b->n && A.cycles < A.target_cycles) {
		/* left early: allowed only with the bus flag clear and an access to come that counts on it (krppc_mem.c); the
		   dispatcher goes on there, here the handlers do */
		const u32 at = (A.regs.PC - b->pc) / 2;
		if (A.isAccessingCPUBUS || at >= (u32)b->n)
			bad = 2;
		else {
			early++;
			for (i = (int)at; i < b->n; i++)
				b->fn[i](&A);
			A.doNotInterrupt = 0;
		}
	}
	if (dev_use) {
		memcpy(&dev1.scu, ScuRegs, sizeof(Scu));
		memcpy(&dev1.dsp, ScuDsp, sizeof(*ScuDsp));
	}
	krppcu_mem_save(&ma);
	krppcu_mem_load(&pre);
	devs_put(&dev0);
	memcpy(&B, &S, sizeof(B));
	dma_own(&B, &B);
	krppcu_run_interp(&B, b);
	dma_own(&A, MSH2);
	dma_own(&B, MSH2);
	krppcu_mem_save(&mb);
	krppcu_mem_load(&pre);
	r->n++;
	if (bad)
		snprintf(d, sizeof(d), "left_early_at=%08x", (unsigned)A.regs.PC);
	else if (krppcu_ctx_cmp(&A, &B, d, sizeof(d)) || krppcu_mem_cmp(&ma, &mb, d, sizeof(d)))
		bad = 1;
	else if (dev_use && (memcmp(&dev1.scu, ScuRegs, sizeof(Scu)) || memcmp(&dev1.dsp, ScuDsp, sizeof(*ScuDsp)))) {
		snprintf(d, sizeof(d), "scu_registers");
		bad = 1;
	}
	if (bad)
		krppcu_fail(r, "%s jit:interp %s", what, d);
	return bad;
}

static void state(krppcu_rng *g)
{
	int i;
	memcpy(&S, MSH2, sizeof(S));
	for (i = 0; i < 16; i++)
		S.regs.R[i] = krppcu_edge(g);
	S.regs.SR.all = krppcu_rnd(g) & 0x3F3;
	S.regs.PC = KRPPCU_PC;
	S.regs.VBR = 0x060EF000u;
	S.cycles = 5000 + (krppcu_rnd(g) & 0x3FF);
	S.target_cycles = S.cycles + 1000;
	S.isAccessingCPUBUS = (u8)(krppcu_rnd(g) & 1);
	S.interruptReturnAddress = 0;
	S.isDelayed = 0;
	onchip_state(&S, g);
}

/* load ea1, some cycles, load ea2, uses */
static krblk *two_loads(krppcu_rng *g, u32 ea1, int s1, u32 ea2, int s2)
{
	u16 w[16];
	int n = 0, i;
	w[n++] = access_word(g, ea1, s1, 0, 2, 1);
	for (i = (int)(krppcu_rnd(g) % 5); i > 0; i--)
		w[n++] = krppcu_rnd(g) & 1 ? 0x7701 : 0x0567;	/* add #1,R7; mul.l R6,R5 */
	w[n++] = 0x6403;					/* mov R0,R4: the first value, where it may be */
	w[n++] = (u16)(0x6002 | 5 << 8 | 3 << 4);		/* the second by @R3 */
	w[n - 1] = (u16)((w[n - 1] & ~3) | (s2 == 1 ? 0 : s2 == 2 ? 1 : 2));
	S.regs.R[3] = ea2;
	w[n++] = 0x361C;					/* add R1,R6 */
	w[n++] = 0x365A;					/* subc R5,R6 */
	w[n++] = 0x0829;					/* movt R8 */
	krppcu_put_words(KRPPCU_PC, w, n);
	return krppcu_block(KRPPCU_PC, w, n, 0);
}

static void note_regs(struct krppcu_res *r, unsigned n, unsigned stalls, unsigned ints, unsigned flags)
{
	krppcu_note(r, "addresses=%u stalls=%u interrupts_raised=%u flags_cleared=%u", n, stalls, ints, flags);
	if (!stalls || !ints || !flags)
		r->bad = 1;
}

void krppcu_F4a(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, n = 0, stalls = 0, ints = 0, flags = 0;
	u32 off;
	int size, mis;
	char what[96];

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (off = 0; off < 0x200; off++)
			for (size = 1; size <= 4; size <<= 1) {
				mis = (off & (u32)(size - 1)) != 0;
				n += s == 0;
				for (t = 0; t < krppcu_n(mis ? 1 : 12); t++) {
					const int s2 = 1 << (krppcu_rnd(&g) % 3);
					u32 off2 = krppcu_rnd(&g) & 1 ? off : krppcu_rnd(&g) & 0x1FF;
					krblk *b;
					if (krppcu_rnd(&g) & 1)	/* the timer again: its count follows the cycles between */
						off2 = 0x10 + (krppcu_rnd(&g) & 7);
					krppcu_mem_fill(&g);
					state(&g);
					b = two_loads(&g, 0xFFFFFE00u + off, size, 0xFFFFFE00u + (off2 & ~(u32)(s2 - 1)), s2);
					if (krppcu_compile(b, NULL) != 1) {
						krppcu_fail(r, "off=%03x not_compiled", (unsigned)off);
						continue;
					}
					snprintf(what, sizeof(what), "F4a addr=%08x size=%d second=%03x/%d t=%u",
						 0xFFFFFE00u + (unsigned)off, size, (unsigned)off2, s2, t);
					both(r, b, what);
					stalls += B.cycles - S.cycles > 24;
					ints += B.intPriority != 0;
					flags += B.onchip.FTCSRM != S.onchip.FTCSRM || B.onchip.CHCR0M != S.onchip.CHCR0M ||
						 B.onchip.CHCR1M != S.onchip.CHCR1M;
				}
			}
	}
	note_regs(r, n, stalls, ints, flags);
}

void krppcu_F4b(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	unsigned s, t, n = 0, ints = 0, dmas = 0, divs = 0;
	u32 off;
	int size;
	char what[96];

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (off = 0; off < 0x200; off++)
			for (size = 1; size <= 4; size <<= 1) {
				const int mis = (off & (u32)(size - 1)) != 0;
				n += s == 0;
				const int dma = size == 4 && (off == 0x18C || off == 0x19C || off == 0x1B0);
				for (t = 0; t < krppcu_n(mis ? 1 : dma ? 40 : 5); t++) {
					u16 w[5];
					u32 v;
					krblk *b;
					krppcu_mem_fill(&g);
					state(&g);
					v = krppcu_edge(&g);
					S.onchip.CHCR0 = (S.onchip.CHCR0 & ~2u) & (krppcu_rnd(&g) & 1 ? ~0u : ~1u);
					S.onchip.CHCR1 = (S.onchip.CHCR1 & ~2u) & (krppcu_rnd(&g) & 1 ? ~0u : ~1u);
					S.onchip.DMAOR &= 9;
					if (off >= 0x180 && off < 0x1A0)	/* a CHCR store runs both to the end: not the other with TCR 0 */
						*(off < 0x190 ? &S.onchip.CHCR1 : &S.onchip.CHCR0) &= ~1u;
					if (dma)
						v = (v & ~7u) | 1;	/* go: DE / DME, no error flags */
					w[0] = access_word(&g, 0xFFFFFE00u + off, size, 1, 2, 1);
					S.regs.R[1] = v;
					if ((w[0] & 0xF000) >= 0x8000)
						S.regs.R[0] = v;	/* the R0 forms */
					w[1] = 0x7701;
					w[2] = (u16)(0x6002 | 5 << 8 | 3 << 4);	/* read it back, long */
					S.regs.R[3] = 0xFFFFFE00u + (off & ~3u);
					w[3] = 0x365A;
					w[4] = 0x0829;
					krppcu_put_words(KRPPCU_PC, w, 5);
					b = krppcu_block(KRPPCU_PC, w, 5, 0);
					if (krppcu_compile(b, NULL) != 1) {
						krppcu_fail(r, "off=%03x not_compiled", (unsigned)off);
						continue;
					}
					snprintf(what, sizeof(what), "F4b addr=%08x size=%d v=%08x t=%u",
						 0xFFFFFE00u + (unsigned)off, size, (unsigned)v, t);
					both(r, b, what);
					ints += B.intPriority != 0;
					dmas += B.onchip.TCR0 < S.onchip.TCR0 || B.onchip.TCR1 < S.onchip.TCR1;
					divs += B.divcycles != S.divcycles;
				}
			}
	}
	krppcu_note(r, "addresses=%u interrupts_raised=%u dma_ran=%u divides=%u", n, ints, dmas, divs);
	if (!ints || !dmas || !divs)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F4c

void krppcu_F4c(struct krppcu_res *r, uint32_t seed)
{
	static const struct { const char *name; u32 base, span; } rg[] = {
		{ "scu", 0x25FE0000u, 0x100 }, { "scu_cached", 0x05FE0000u, 0x100 }, { "vdp1ram", 0x25C00000u, 0x80000 },
		{ "vdp1ram_cached", 0x05C00000u, 0x80000 }, { "vdp2ram", 0x25E00000u, 0x80000 },
		{ "soundram", 0x25A00000u, 0x80000 }, { "cram", 0x25F00000u, 0x1000 }, { "bios", 0x20000000u, 0x80000 },
		{ "hwram", 0x26000000u, 0x100000 }, { "lwram", 0x20200000u, 0x100000 }, { "hwram_cached", 0x06000000u, 0x100000 },
	};
#define NRG ((int)(sizeof(rg) / sizeof(rg[0])))
	u8 *own1 = NULL, *own2 = NULL, *owns = NULL, *ownc = NULL;
	Vdp2 *ownr = NULL;
	krppcu_rng g;
	unsigned s, t, scu_changed = 0;
	int i, k, size;
	char what[96];

	if (!ScuRegs)
		ScuInit();
	if (!Vdp1Ram)
		Vdp1Ram = own1 = T1MemoryInit(0x80000);
	if (!Vdp2Regs)
		Vdp2Regs = ownr = (Vdp2 *)calloc(1, sizeof(Vdp2));
	if (!Vdp2Ram)
		Vdp2Ram = own2 = T1MemoryInit(0x100000);
	if (!SoundRam)
		SoundRam = owns = T2MemoryInit(0x80000);
	if (!Vdp2ColorRam)
		Vdp2ColorRam = ownc = T2MemoryInit(0x1000);
	dev_use = 1;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		rnd_bytes(&g, Vdp1Ram, 0x80000);
		rnd_bytes(&g, Vdp2Ram, 0x80000);
		rnd_bytes(&g, SoundRam, 0x80000);
		rnd_bytes(&g, Vdp2ColorRam, 0x1000);
		for (i = 0; i < NRG; i++)
			for (k = 0; k < 64; k++)	/* SCU: every long register */
				for (size = 1; size <= 4; size <<= 1)
					for (t = 0; t < krppcu_n(6); t++) {
						const u32 mask = (rg[i].span - 1) & ~(u32)(size - 1);
						const u32 ea = rg[i].base + ((rg[i].span == 0x100 ? 4 * (u32)k + (t < 3 ? 0 : krppcu_rnd(&g) & 3)
									      : krppcu_rnd(&g)) & mask);
						const int j = krppcu_rnd(&g) & 1 ? i : (int)(krppcu_rnd(&g) % NRG);
						const int s2 = 1 << (krppcu_rnd(&g) % 3);
						const u32 ea2 = rg[j].base + (krppcu_rnd(&g) & (rg[j].span - 1) & ~(u32)(s2 - 1));
						krblk *b;
						krppcu_mem_fill(&g);
						state(&g);
						rnd_bytes(&g, &dev0.scu, sizeof(dev0.scu));
						rnd_bytes(&g, &dev0.dsp, sizeof(dev0.dsp));
						dev0.dsp.DataRamPage &= 3;
						dev0.dsp.DataRamReadAddress &= 63;
						b = two_loads(&g, ea, size, ea2, s2);
						if (krppcu_compile(b, NULL) != 1) {
							krppcu_fail(r, "not_compiled");
							continue;
						}
						snprintf(what, sizeof(what), "F4c %s addr=%08x size=%d second=%08x/%d t=%u", rg[i].name,
							 (unsigned)ea, size, (unsigned)ea2, s2, t);
						both(r, b, what);
						scu_changed += memcmp(&dev1.scu, &dev0.scu, sizeof(Scu)) != 0 ||
							       memcmp(&dev1.dsp, &dev0.dsp, sizeof(dev0.dsp)) != 0;
					}
	}
	dev_use = 0;
	ScuDeInit();
	if (own1) { T1MemoryDeInit(own1); Vdp1Ram = NULL; }
	if (ownr) { free(ownr); Vdp2Regs = NULL; }
	if (own2) { T1MemoryDeInit(own2); Vdp2Ram = NULL; }
	if (owns) { T2MemoryDeInit(owns); SoundRam = NULL; }
	if (ownc) { T2MemoryDeInit(ownc); Vdp2ColorRam = NULL; }
	krppcu_note(r, "regions=%d reads_that_change_the_scu=%u", NRG, scu_changed);
	if (!scu_changed)
		r->bad = 1;
}

//////////////////////////////////////////////////////////////////////////////
// F4d

/* R11 0xFFFFFF80 (channel 0's registers), R10 the channel's CHCR, R9 a table of on-chip addresses to poll, R8 rounds */
static int poll_prog(kla *p, krppcu_rng *g)
{
	int i, n = 2 + (int)(krppcu_rnd(g) % 5);
	kla_w(p, 0x2A72);			/* mov.l R7,@R10: CHCR, go */
	kla_label(p, 0);
	for (i = 0; i < n; i++) {
		const int d = (int)(krppcu_rnd(g) & 15);
		kla_w(p, (u16)(0x5090 | d));	/* mov.l @(d,R9),R0 */
		kla_w(p, d < 4 ? 0x6100 : d < 8 ? 0x6101 : 0x6102);	/* byte, word, long by the table's quarter */
		kla_w(p, 0x341E);		/* addc R1,R4 */
		kla_w(p, 0x4404);		/* rotl R4 */
		if (krppcu_rnd(g) & 1)
			kla_w(p, 0x2D42);	/* the sum to memory */
	}
	kla_w(p, 0x62A2);			/* mov.l @R10,R2: CHCR (clears TE's read flag) */
	kla_w(p, 0x324C);
	kla_w(p, SH_MOVI(2, 0));
	kla_w(p, 0x2208);			/* tst R0,R2 */
	kla_br(p, SH_BT, 1);
	kla_w(p, SH_ADDI(3, 5));		/* TE seen: counted */
	kla_label(p, 1);
	kla_w(p, 0x6EF2);			/* R14 = a word the DMA writes */
	kla_w(p, SH_ADD(14, 5));
	kla_w(p, SH_DT(8));
	kla_br(p, SH_BF, 0);
	kla_w(p, SH_SELF);
	kla_w(p, SH_NOP);
	return kla_end(p);
}

void krppcu_F4d(struct krppcu_res *r, uint32_t seed)
{
	/* bytes: FTCSR FRC FRC+1 TCR; words: FRC IPRA VCRWDT IPRB; longs: SAR DAR TCR CHCR x2 ... */
	static const u32 tab[16] = { 0xFFFFFE11u, 0xFFFFFE12u, 0xFFFFFE13u, 0xFFFFFE16u, 0xFFFFFE12u, 0xFFFFFEE2u, 0xFFFFFEE4u,
				     0xFFFFFE60u, 0xFFFFFF80u, 0xFFFFFF84u, 0xFFFFFF88u, 0xFFFFFF8Cu, 0xFFFFFF94u, 0xFFFFFF98u,
				     0xFFFFFFB0u, 0xFFFFFF14u };
	krppcu_rng g;
	unsigned s, t, done = 0;
	static kla b;
	char what[80];
	int i, c;

	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(120); t++) {
			memset(HighWram, 0, 0x100000);
			kla_init(&a, 0x06008000u);
			kla_init(&b, 0x0600A000u);
			if (poll_prog(&a, &g) || poll_prog(&b, &g)) {
				r->bad = 1;
				return;
			}
			krppcu_mem_fill(&g);
			kla_put(&a);
			kla_put(&b);
			for (i = 0; i < 16; i++) {
				T2WriteWord(HighWram, 0x9000 + 4 * i, (u16)(tab[i] >> 16));
				T2WriteWord(HighWram, 0x9002 + 4 * i, (u16)tab[i]);
			}
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, a.base, b.base);
			run.two = (int)(t & 1);
			run.full = 1;
			for (c = 0; c < 2; c++) {
				SH2_struct *x = c ? &run.s : &run.m;
				const int ch = (int)(krppcu_rnd(&g) & 1), type = (int)(krppcu_rnd(&g) & 3);
				for (i = 0; i < 7; i++)
					x->regs.R[i] = krppcu_rnd(&g);
				onchip_state(x, &g);
				x->onchip.CHCR0 = x->onchip.CHCR1 = 0;
				x->onchip.CHCR0M = x->onchip.CHCR1M = 0;
				x->onchip.TIER = 1;
				x->onchip.DMAOR = 1 | (krppcu_rnd(&g) & 8);
				x->onchip.WTCSR = 0;
				x->onchip.DVCR = 0;
				x->divcycles = x->frtcycles = x->wdtcycles = 0;
				x->onchip.TCR0 = 20 + krppcu_rnd(&g) % 400;
				x->onchip.TCR1 = 20 + krppcu_rnd(&g) % 400;
				x->onchip.SAR0 = x->onchip.SAR1 = 0x06040000u;
				x->onchip.DAR0 = 0x06050000u + 0x8000u * (u32)c;
				x->onchip.DAR1 = 0x00250000u + 0x8000u * (u32)c;
				x->regs.R[7] = 0x5001u | (u32)type << 10 | (krppcu_rnd(&g) & 8);
				x->regs.R[8] = 60;
				x->regs.R[9] = 0x06009000u;
				x->regs.R[10] = ch ? 0xFFFFFF9Cu : 0xFFFFFF8Cu;
				x->regs.R[13] = 0x060F0000u + 64u * (u32)c;
				x->regs.R[15] = ch ? x->onchip.DAR1 + 32 : x->onchip.DAR0 + 32;
			}
			kl_quanta(&run, &g, 100);
			snprintf(what, sizeof(what), "F4d:two=%d:seed=%u:t=%u", run.two, seed + s, t);
			kl_diff(r, &run, what);
			done++;
		}
	}
	krppcu_note(r, "programs=%u", done);
}

//////////////////////////////////////////////////////////////////////////////
// F4e

#ifndef __wut__
static void cache_end(kl_run *q, int core, int slice)
{
	(void)core;
	if (slice == q->slices - 1 && yabsys.usecache)	/* the memory tables back (disableCache) */
		SH2MappedMemoryWriteByte(MSH2, 0xFFFFFE92u, 0);
}

void krppcu_F4e(struct krppcu_res *r, uint32_t seed)
{
	const int keep = yabsys.usecache;
	krppcu_rng g;
	unsigned s, t, ran[2] = { 0, 0 };
	char what[80];
	int i;

	yabsys.usecache = 1;
	InvalidateCache(MSH2);		/* the tag table (32 MB, made at the first use): one for both runs, its pointer is compared */
	yabsys.usecache = keep;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(16); t++) {
			const int on = (int)(t & 1);
			memset(HighWram, 0, 0x100000);
			memset(LowWram, 0, 0x100000);
			krppcu_mem_fill(&g);
			kla_init(&a, 0x06008000u);
			/* R13 CCR; R8 cached, R9 cache-through of the same High Work RAM; R10 cached, R11 Low; R12 address array */
			kla_w(&a, SH_MOVI(0x11, 0));		/* CP, CE: purge, on */
			kla_w(&a, 0x2D00);
			kla_label(&a, 0);
			for (i = 0; i < 30; i++)
				switch (krppcu_rnd(&g) % 12) {
				case 0: kla_w(&a, SH_MOVLL(8, 1)); kla_w(&a, SH_ADD(1, 4)); break;
				case 1: kla_w(&a, SH_MOVLL(9, 2)); kla_w(&a, SH_ADD(2, 4)); break;
				case 2: kla_w(&a, SH_MOVLS(4, 9)); break;	/* behind the cache: the line is stale */
				case 3: kla_w(&a, SH_MOVLS(4, 8)); break;
				case 4: kla_w(&a, SH_MOVWL(10, 3)); kla_w(&a, SH_ADD(3, 4)); break;
				case 5: kla_w(&a, SH_MOVBS(4, 10)); break;
				case 6: kla_w(&a, 0x61D0); kla_w(&a, SH_ADD(1, 4)); break;	/* mov.b @R13,R1: CCR */
				case 7: kla_w(&a, SH_MOVI((int)((const u8[]){ 0x01, 0x09, 0x41, 0x81, 0xC1, 0x11, 0x00 })[krppcu_rnd(&g) % 7], 0));
					kla_w(&a, 0x2D00); break;
				case 8: kla_w(&a, SH_MOVLL(12, 1)); kla_w(&a, SH_ADD(1, 4)); break;	/* address array */
				case 9: kla_w(&a, 0x2E42); break;		/* mov.l R4,@R14: associative purge */
				case 10: kla_w(&a, SH_ADDI(16, 8)); kla_w(&a, SH_ADDI(16, 9)); break;
				default: kla_w(&a, 0x4404); break;
				}
			kla_w(&a, SH_DT(7));
			kla_br(&a, SH_BF, 0);
			kla_w(&a, SH_SELF);
			kla_w(&a, SH_NOP);
			if (kla_end(&a)) {
				r->bad = 1;
				break;
			}
			kla_put(&a);
			kl_image();
			memset(&run, 0, sizeof(run));
			kl_start(&run, a.base, 0);
			run.m.regs.R[4] = krppcu_rnd(&g);
			run.m.regs.R[7] = 12;
			run.m.regs.R[8] = 0x060F0000u;
			run.m.regs.R[9] = 0x260F0000u;
			run.m.regs.R[10] = 0x002F0040u;
			run.m.regs.R[12] = 0x600F0000u;
			run.m.regs.R[13] = 0xFFFFFE92u;
			run.m.regs.R[14] = 0x460F0000u;
			run.m.cacheOn = 0;
			run.between = cache_end;
			kl_quanta(&run, &g, 40);
			yabsys.usecache = on;
			snprintf(what, sizeof(what), "F4e:usecache=%d:seed=%u:t=%u", on, seed + s, t);
			kl_diff(r, &run, what);
			yabsys.usecache = keep;
			ran[on] += run.jit[KRPPC_ST_COMPILED] != 0;
		}
	}
	free(MSH2->tagWay);
	MSH2->tagWay = NULL;
	krppcu_note(r, "runs_with_compiled_blocks:cache_off=%u,cache_on=%u", ran[0], ran[1]);
	if (!ran[0] || ran[1])
		r->bad = 1;
}
#endif
