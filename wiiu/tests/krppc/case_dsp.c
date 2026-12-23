/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* D1 (case_dsp.c): the SCU DSP's fast run (key scudsp=1, kr_scu_dsp; scu.c ScuDspExecFast) against its plain run
 * (ScuDspExec) from the same states. Each trial saves the DSP, the SCU registers and a bus of its own, runs the plain
 * interpreter, keeps what it left, restores, runs the fast one and compares: every DSP register and RAM, the SCU
 * registers (the end interrupt's status bits), the bus and the order of its accesses.
 *   D1a  random programs and states: every instruction class, conditions on random flags, delayed jumps, loops,
 *        DMA of every form both ways (program RAM too), a DMA still pending at the start, END / ENDI, runs cut into
 *        1-4 calls of random length
 *   D1b  the idle loop  X: NOP  X+1: JMP X  X+2: NOP  from each position (a pending jump, delayed 0 / 1), every count
 *        1-40 and long ones, X from 0 to 0xFF (0xFE / 0xFF: no loop), and near misses (another target, a word that is
 *        not a NOP, a DMA pending): the closed form must be taken where it applies (counted) and nowhere else
 * The DMA of the DSP goes to the core's DMAMappedMemory* functions; the runner wraps them (-Wl,--wrap) and, while a D1
 * trial runs, sends every access to the bus array here (any address: the A-bus, B-bus and CPU-bus paths all run). */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "krppcu.h"
#include "scu.h"
#include "krfast.h"

extern scudspregs_struct *ScuDsp;   /* scu.c */
extern scubp_struct *ScuBP;
void kr_scu_dsp_run(u32 n, int fast);   /* scu.c: one DSP run, ScuDspExec (0) or ScuDspExecFast (1) */
extern u32 kr_scu_dsp_idle_taken;	/* scu.c (KR_MEASURE): closed forms of the idle loop taken */

/* ---- the bus while a trial runs ---- */
#define BUS_N 4096u				/* longs; an address picks (addr >> 2) % BUS_N */
#define LOG_N 2048u
static u32 bus[BUS_N];
static u32 alog[LOG_N], alog_n;			/* (address, write value) pairs, reads with value 0 */
static int bus_on;

static void bus_log(u32 a, u32 v)
{
	if (alog_n + 2 <= LOG_N) {
		alog[alog_n++] = a;
		alog[alog_n++] = v;
	} else
		alog_n = LOG_N + 1;		/* overflow: still compared (both must overflow) */
}

u32 FASTCALL __real_DMAMappedMemoryReadLong(u32 addr);
void FASTCALL __real_DMAMappedMemoryWriteLong(u32 addr, u32 val);
void FASTCALL __real_DMAMappedMemoryWriteWord(u32 addr, u16 val);
u32 FASTCALL __wrap_DMAMappedMemoryReadLong(u32 addr)
{
	if (!bus_on)
		return __real_DMAMappedMemoryReadLong(addr);
	bus_log(addr | 1, 0);
	return bus[(addr >> 2) % BUS_N];
}
void FASTCALL __wrap_DMAMappedMemoryWriteLong(u32 addr, u32 val)
{
	if (!bus_on) {
		__real_DMAMappedMemoryWriteLong(addr, val);
		return;
	}
	bus_log(addr | 2, val);
	bus[(addr >> 2) % BUS_N] = val;
}
void FASTCALL __wrap_DMAMappedMemoryWriteWord(u32 addr, u16 val)
{
	u32 *p;
	if (!bus_on) {
		__real_DMAMappedMemoryWriteWord(addr, val);
		return;
	}
	bus_log(addr | 3, val);
	p = &bus[(addr >> 2) % BUS_N];
	*p = (addr & 2) ? ((*p & 0xFFFF0000u) | val) : ((*p & 0xFFFFu) | ((u32)val << 16));
}

/* ---- snapshots ---- */
typedef struct {
	scudspregs_struct d;
	Scu r;
	u32 bus[BUS_N], alog[LOG_N], alog_n;
} dsp_snap;
static dsp_snap s0, sref;

static void snap_take(dsp_snap *s)
{
	s->d = *ScuDsp;
	s->r = *ScuRegs;
	memcpy(s->bus, bus, sizeof(bus));
	memcpy(s->alog, alog, sizeof(alog));
	s->alog_n = alog_n;
}

static void snap_load(const dsp_snap *s)
{
	*ScuDsp = s->d;
	*ScuRegs = s->r;
	memcpy(bus, s->bus, sizeof(bus));
	alog_n = 0;
}

/* 0 when the live state equals s (the fast run against the plain one), else the first difference in buf */
static int snap_cmp(const dsp_snap *s, char *buf, size_t size)
{
	const scudspregs_struct *a = &s->d, *b = ScuDsp;
	unsigned i, j;
#define F(f) do { if ((u64)(a->f) != (u64)(b->f)) { snprintf(buf, size, #f "=%llx:%llx", (unsigned long long)(u64)(a->f), \
		(unsigned long long)(u64)(b->f)); return 1; } } while (0)
	F(PC); F(TOP); F(LOP); F(jmpaddr); F(delayed); F(CT[0]); F(CT[1]); F(CT[2]); F(CT[3]); F(RX); F(RY); F(RA0); F(WA0);
	F(RA0M); F(WA0M); F(AC.all); F(P.all); F(ALU.all); F(MUL.all); F(ProgControlPort.all); F(dsp_dma_wait);
	F(dsp_dma_size); F(dsp_dma_instruction); F(DataRamPage); F(DataRamReadAddress);
#undef F
	for (i = 0; i < 4; i++)
		for (j = 0; j < 64; j++)
			if (a->MD[i][j] != b->MD[i][j]) {
				snprintf(buf, size, "MD[%u][%u]=%x:%x", i, j, a->MD[i][j], b->MD[i][j]);
				return 1;
			}
	for (i = 0; i < 256; i++)
		if (a->ProgramRam[i] != b->ProgramRam[i]) {
			snprintf(buf, size, "ProgramRam[%u]=%x:%x", i, a->ProgramRam[i], b->ProgramRam[i]);
			return 1;
		}
	if (memcmp(a, b, sizeof(*a))) {
		snprintf(buf, size, "dsp_other");
		return 1;
	}
	if (s->r.IST != ScuRegs->IST || s->r.ITEdge != ScuRegs->ITEdge) {
		snprintf(buf, size, "IST=%x:%x,ITEdge=%x:%x", s->r.IST, ScuRegs->IST, (u32)s->r.ITEdge, (u32)ScuRegs->ITEdge);
		return 1;
	}
	if (memcmp(&s->r, ScuRegs, sizeof(Scu))) {
		snprintf(buf, size, "scu_other");
		return 1;
	}
	if (s->alog_n != alog_n) {
		snprintf(buf, size, "bus_accesses=%u:%u", s->alog_n / 2, alog_n / 2);
		return 1;
	}
	for (i = 0; i < alog_n && i < LOG_N; i++)
		if (s->alog[i] != alog[i]) {
			snprintf(buf, size, "bus_access%u=%x:%x", i / 2, s->alog[i], alog[i]);
			return 1;
		}
	for (i = 0; i < BUS_N; i++)
		if (s->bus[i] != bus[i]) {
			snprintf(buf, size, "bus[%u]=%x:%x", i, s->bus[i], bus[i]);
			return 1;
		}
	return 0;
}

static int dsp_env(struct krppcu_res *r)
{
	if (krppcu_env_init() != 0 || (!ScuDsp && ScuInit() != 0)) {
		r->bad = 1;
		krppcu_note(r, "env=failed");
		return -1;
	}
	return 0;
}

/* ---- random words ---- */
static const u32 conds[10] = { 0x01, 0x02, 0x03, 0x04, 0x08, 0x21, 0x22, 0x23, 0x24, 0x28 };

/* dma = 0: any word but DMA counts from MD (they would be random 32-bit counts); dma = 1: every DMA form, MD writes
   only of small values (MD counts stay below 256) */
static u32 rnd_word(krppcu_rng *g, int dma)
{
	const u32 k = krppcu_rnd(g) % 100, x = krppcu_rnd(g);
	if (k < 40) {   /* operation: ALU, X, Y, D1 */
		u32 w = x & 0x3FFFFFFFu;
		if (dma) {
			/* D1: SImm only 0..127 into MD; [s],[d] only from MD into MD / registers */
			if (((w >> 12) & 3) == 1)
				w &= ~0x80u;
			if (((w >> 12) & 3) == 3)
				w &= ~0x8u;
		}
		return w;
	}
	if (k < 55) {   /* MVI */
		u32 w = 0x80000000u | (x & 0x3FFFFFFFu);
		if (krppcu_rnd(g) & 1)
			w = (w & ~(0x3Fu << 19)) | (1u << 25) | (conds[krppcu_rnd(g) % 10] << 19);
		if (dma && ((w >> 26) & 0xF) <= 3)
			w &= (w & (1u << 25)) ? ~0x7FF00u : ~0x1FFFF00u;
		return w;
	}
	if (k < 67) {   /* DMA */
		u32 w = 0xC0000000u | (x & 0x0FFFFFFFu);
		if (!dma) {   /* immediate counts only: clear bit 13 (the MD-count forms) */
			w &= ~(1u << 13);
		}
		return w;
	}
	if (k < 82) {   /* JMP */
		u32 cc = (krppcu_rnd(g) % 8) ? (krppcu_rnd(g) % 3 ? (0x40u | conds[krppcu_rnd(g) % 10]) : 0) : (x >> 8) & 0x7F;
		return 0xD0000000u | (cc << 19) | (x & 0xFF);
	}
	if (k < 90)	/* LPS / BTM */
		return 0xE0000000u | (x & 0x08000000u) | (x & 0xFF);
	if (k < 93)	/* END / ENDI */
		return 0xF0000000u | (x & 0x08000000u);
	if (k < 97 || dma)
		return 0;
	return ((x >> 28) == 0xC) ? x & ~(1u << 13) : x;   /* no DMA counted from MD (random 32-bit MD) */
}

static void rnd_state(krppcu_rng *g, int dma)
{
	scudspregs_struct *d = ScuDsp;
	unsigned i, j;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 64; j++)
			d->MD[i][j] = dma ? krppcu_rnd(g) & 0xFF : (krppcu_rnd(g) & 3 ? krppcu_rnd(g) : krppcu_edge(g));
	d->PC = krppcu_rnd(g);
	d->TOP = krppcu_rnd(g);
	d->LOP = krppcu_rnd(g) & 1 ? krppcu_rnd(g) % 8 : krppcu_rnd(g);
	if (krppcu_rnd(g) % 4) {
		d->jmpaddr = (s32)0xFFFFFFFF;
		d->delayed = krppcu_rnd(g) & 1;
	} else {
		d->jmpaddr = krppcu_rnd(g) & 0xFF;
		d->delayed = krppcu_rnd(g) % 3 ? 1 : 0;
	}
	for (i = 0; i < 4; i++)
		d->CT[i] = krppcu_rnd(g) & 1 ? krppcu_rnd(g) & 0x3F : krppcu_rnd(g);
	d->RX = krppcu_rnd(g) & 1 ? krppcu_rnd(g) : krppcu_edge(g);
	d->RY = krppcu_rnd(g) & 1 ? krppcu_rnd(g) : krppcu_edge(g);
	d->RA0 = krppcu_rnd(g) & 0x1FFFFFF;
	d->WA0 = krppcu_rnd(g) & 0x1FFFFFF;
	d->RA0M = krppcu_rnd(g);
	d->WA0M = krppcu_rnd(g);
	d->AC.all = krppcu_rnd(g) & 1 ? (s64)(s32)krppcu_rnd(g) : (s64)(((u64)krppcu_rnd(g) << 32) | krppcu_rnd(g));
	d->P.all = krppcu_rnd(g) & 1 ? (s64)(s32)krppcu_edge(g) : (s64)(((u64)krppcu_rnd(g) << 32) | krppcu_rnd(g));
	d->ALU.all = (s64)(((u64)krppcu_rnd(g) << 32) | krppcu_rnd(g));
	d->MUL.all = (s64)(((u64)krppcu_rnd(g) << 32) | krppcu_rnd(g));
	d->ProgControlPort.all = krppcu_rnd(g);
	d->ProgControlPort.part.EX = 1;
	d->ProgControlPort.part.T0 = 0;
	d->dsp_dma_wait = 0;
	d->dsp_dma_instruction = 0;
	d->dsp_dma_size = 0;
	if (krppcu_rnd(g) % 4 == 0) {   /* a DMA pending */
		d->ProgControlPort.part.T0 = 1;
		d->dsp_dma_wait = krppcu_rnd(g) % 4;
		d->dsp_dma_instruction = rnd_word(g, 1) | 0xC0000000u;
		d->dsp_dma_size = krppcu_rnd(g) & 0xFF;
	}
	d->DataRamPage = krppcu_rnd(g) & 3;
	d->DataRamReadAddress = krppcu_rnd(g) & 0x3F;
	/* dma: small words (MD counts stay below 256); else safe instruction words (program RAM loads from the bus) */
	for (i = 0; i < BUS_N; i++)
		bus[i] = dma ? krppcu_rnd(g) & 0xFF : rnd_word(g, 0);
}

/* the idle loop at x (x <= 0xFD) */
static void put_loop(u32 x)
{
	ScuDsp->ProgramRam[x] = 0;
	ScuDsp->ProgramRam[(x + 1) & 0xFF] = 0xD0000000u | x;
	ScuDsp->ProgramRam[(x + 2) & 0xFF] = 0;
}

/* runs ns[0..k) on both interpreters from the live state; 0 equal, else the first difference in buf */
static int both(const u32 *ns, int k, char *buf, size_t size)
{
	int i;
	alog_n = 0;
	snap_take(&s0);
	bus_on = 1;
	for (i = 0; i < k; i++)
		kr_scu_dsp_run(ns[i], 0);
	snap_take(&sref);
	snap_load(&s0);
	for (i = 0; i < k; i++)
		kr_scu_dsp_run(ns[i], 1);
	bus_on = 0;
	return snap_cmp(&sref, buf, size);
}

static void setup_scu(void)
{
	memset(ScuRegs, 0, sizeof(*ScuRegs));
	ScuRegs->IMS = 0xFFFFFFFFu;	/* every interrupt masked: ENDI sets status bits only (no SH-2 interrupt) */
	ScuBP->numcodebreakpoints = 0;
}

void krppcu_D1a(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	const unsigned n = krppcu_n(6000);
	unsigned t, i, ends = 0, dmas = 0, idles0 = kr_scu_dsp_idle_taken;
	char buf[160];

	if (dsp_env(r))
		return;
	krppcu_rng_seed(&g, seed);
	for (t = 0; t < n; t++) {
		const int dma = t & 1;
		u32 ns[4];
		int k = 1 + krppcu_rnd(&g) % 4;
		setup_scu();
		rnd_state(&g, dma);
		for (i = 0; i < 256; i++)
			ScuDsp->ProgramRam[i] = rnd_word(&g, dma);
		if (krppcu_rnd(&g) % 3 == 0)	/* an idle loop somewhere, jumps into it likely */
			put_loop(krppcu_rnd(&g) % 0xFE);
		for (i = 0; i < (unsigned)k; i++)
			ns[i] = krppcu_rnd(&g) % 4 ? 1 + krppcu_rnd(&g) % 64 : 1 + krppcu_rnd(&g) % 600;
		snprintf(krppcu_where, sizeof(krppcu_where), "D1a seed=%u trial=%u", seed, t);
		krppcu_progress++;
		r->n++;
		if (both(ns, k, buf, sizeof(buf)))
			krppcu_fail(r, "trial=%u,dma=%d,calls=%d,n0=%u,%s", t, dma, k, ns[0], buf);
		ends += !ScuDsp->ProgControlPort.part.EX;
		dmas += alog_n > 0;
	}
	krppcu_note(r, "ended=%u bus_used=%u idle_closed=%u", ends, dmas, kr_scu_dsp_idle_taken - idles0);
	if (!ends || !dmas) {
		r->bad = 1;
		krppcu_note(r, "vacuous=no_end_or_no_dma");
	}
}

void krppcu_D1b(struct krppcu_res *r, uint32_t seed)
{
	static const u32 xs[] = { 0, 1, 5, 0x40, 0x80, 0xC3, 0xFC, 0xFD, 0xFE, 0xFF };
	static const u32 ns_long[] = { 41, 100, 255, 256, 1000, 4097 };
	krppcu_rng g;
	unsigned xi, ph, cnt, miss, taken_want = 0;
	u32 idles0 = kr_scu_dsp_idle_taken;
	char buf[160];
	double ns_ref = 0, ns_fast = 0;

	if (dsp_env(r))
		return;
	krppcu_rng_seed(&g, seed);
	for (xi = 0; xi < sizeof(xs) / sizeof(xs[0]); xi++)
		for (ph = 0; ph < 5; ph++)	/* 0 X, 1 X + 1, 2 X + 2 jump pending delayed 1, 3 X + 2 delayed 0, 4 X jump pending */
			for (miss = 0; miss < 5; miss++)	/* 0 the loop, 1 JMP to X + 1, 2 a word not NOP at X / X + 2, 3 DMA pending, 4 LOP word */
				for (cnt = 1; cnt <= 40 + sizeof(ns_long) / sizeof(ns_long[0]); cnt++) {
					const u32 x = xs[xi];
					u32 n = cnt <= 40 ? cnt : ns_long[cnt - 41];
					int fits;
					u32 before;
					setup_scu();
					rnd_state(&g, 1);
					ScuDsp->ProgControlPort.part.T0 = 0;
					ScuDsp->dsp_dma_wait = 0;
					for (unsigned i = 0; i < 256; i++)
						ScuDsp->ProgramRam[i] = rnd_word(&g, 1);
					put_loop(x);
					if (miss == 1)
						ScuDsp->ProgramRam[(x + 1) & 0xFF] = 0xD0000000u | ((x + 1) & 0xFF);
					if (miss == 2)
						ScuDsp->ProgramRam[(x + (krppcu_rnd(&g) & 1 ? 0 : 2)) & 0xFF] = 1u << 26;   /* AND */
					if (miss == 3) {
						ScuDsp->ProgControlPort.part.T0 = 1;
						ScuDsp->dsp_dma_wait = 1 + krppcu_rnd(&g) % 3;
						ScuDsp->dsp_dma_instruction = 0xC0000000u | (krppcu_rnd(&g) & 0x0FFFDFFFu);
					}
					if (miss == 4)
						ScuDsp->ProgramRam[(x + 1) & 0xFF] = 0xE0000000u;   /* BTM */
					ScuDsp->PC = (u8)(x + (ph == 0 || ph == 4 ? 0 : ph == 1 ? 1 : 2));
					ScuDsp->jmpaddr = (ph >= 2) ? (s32)x : (s32)0xFFFFFFFF;
					ScuDsp->delayed = ph == 3 ? 0 : (ph == 4 ? 1 : (krppcu_rnd(&g) & 1));
					if (ph == 2)
						ScuDsp->delayed = 1;
					/* the closed form applies: the loop words, X <= 0xFD, no DMA pending, a phase it knows */
					fits = miss == 0 && x <= 0xFD && (ph == 0 || ph == 1 || ph == 2);
					before = kr_scu_dsp_idle_taken;
					snprintf(krppcu_where, sizeof(krppcu_where), "D1b x=%x phase=%u miss=%u n=%u", x, ph, miss, n);
					krppcu_progress++;
					r->n++;
					if (both(&n, 1, buf, sizeof(buf)))
						krppcu_fail(r, "x=%x,phase=%u,miss=%u,n=%u,%s", x, ph, miss, n, buf);
					else if (fits && kr_scu_dsp_idle_taken == before)
						krppcu_fail(r, "x=%x,phase=%u,miss=%u,n=%u,closed_form_not_taken", x, ph, miss, n);
					else if (!fits && miss != 3 && kr_scu_dsp_idle_taken != before && x > 0xFD)
						krppcu_fail(r, "x=%x,phase=%u,miss=%u,n=%u,closed_form_past_FD", x, ph, miss, n);
					taken_want += fits;
				}
	/* speed (information): an idle call of 120 counts, plain vs fast */
	{
		u32 n = 120;
		int k;
		setup_scu();
		rnd_state(&g, 1);
		ScuDsp->ProgControlPort.part.T0 = 0;
		put_loop(0x40);
		ScuDsp->PC = 0x41;
		ScuDsp->jmpaddr = (s32)0xFFFFFFFF;
		snap_take(&s0);
		for (k = 0; k < 2; k++) {
			struct timespec t0, t1;	/* monotonic, as D1c: clock() reads 0 on the Wii U */
			double ns;
			clock_gettime(CLOCK_MONOTONIC, &t0);
			for (int i = 0; i < 20000; i++) {
				*ScuDsp = s0.d;
				kr_scu_dsp_run(n, k);
			}
			clock_gettime(CLOCK_MONOTONIC, &t1);
			ns = (t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec);
			if (k)
				ns_fast += ns;
			else
				ns_ref += ns;
		}
	}
	krppcu_note(r, "closed_forms=%u want>=%u idle_call_ns_plain=%.0f fast=%.0f", kr_scu_dsp_idle_taken - idles0, taken_want,
		    ns_ref / 20000, ns_fast / 20000);
}

/* D1c: a job like a game's (own program: bit work and multiply-accumulate in BTM loops, an outer loop counted down in
   MD, DMA in and out, then the idle loop), run in calls of 55 counts (MSHvSF at q128: ~55 counts a call, ~4250 calls a
   frame) on both interpreters: the states must be equal after every call; the note has ns per count of each (x86:
   information, not the console's) */
void krppcu_D1c(struct krppcu_res *r, uint32_t seed)
{
	static const u32 prog[] = {
		0x00001C00, 0x00001E00, 0x00001F00, 0xC0018208,	/* 00 CT0 = 0, CT2 = 0, CT3 = 0, DMA D0 -> MC2 x8 */
		0x01A71A07, 0x04041B05, 0x3C040000, 0x24040000,	/* 04 LOP = 7, P = M2, A = MC0; 05 AND TOP = 5; RL8; RR */
		0x05A7330A, 0x09E40000, 0xE0000000, 0x05A73309,	/* 08 AND, P = M2, A = MC0, MC3 = ALH; OR P = MC2; BTM; slot */
		0x00001A0F, 0x0259C000, 0x01071B0E, 0x1A59F20A,	/* 0C LOP = 15; X = MC1, Y = MC3; P = MUL, A = MC0, TOP; AD2 .. */
		0x01070000, 0xE0000000, 0x1800320A, 0x00001C09,	/* 10 P = MUL, A = MC0; BTM; AD2 MC2 = ALH; CT0 = 9 */
		0x00061501, 0x14003009, 0xC0011308, 0xD2080003,	/* 14 A = M0, PL = 1; SUB MC0 = ALL; DMA MC3 -> D0 x8; JMP NZ 3 */
		0x00001E00, 0x00000000, 0xD0000019, 0x00000000,	/* 18 CT2 = 0 (slot); 19 idle loop */
	};
	const unsigned jobs = krppcu_n(40);
	krppcu_rng g;
	unsigned j, i, calls[2] = { 0, 0 };
	unsigned done;
	u64 counts = 0;
	double ns[2] = { 0, 0 };
	char buf[160];
	static scudspregs_struct start, end[2];

	if (dsp_env(r))
		return;
	krppcu_rng_seed(&g, seed);
	for (j = 0; j < jobs; j++) {
		setup_scu();
		rnd_state(&g, 0);
		memset(ScuDsp->ProgramRam, 0, sizeof(ScuDsp->ProgramRam));
		memcpy(ScuDsp->ProgramRam, prog, sizeof(prog));
		ScuDsp->PC = 0;
		ScuDsp->jmpaddr = (s32)0xFFFFFFFF;
		ScuDsp->delayed = 1;
		ScuDsp->ProgControlPort.part.T0 = 0;
		ScuDsp->dsp_dma_wait = 0;
		ScuDsp->MD[0][9] = 60 + krppcu_rnd(&g) % 60;	/* outer turns */
		ScuDsp->RA0 = krppcu_rnd(&g) & 0x1FFFFFF;
		ScuDsp->WA0 = krppcu_rnd(&g) & 0x1FFFFFF;
		start = *ScuDsp;
		memcpy(sref.bus, bus, sizeof(bus));
		bus_on = 1;
		for (int f = 0; f < 2; f++) {
			struct timespec t0, t1;
			*ScuDsp = start;
			memcpy(bus, sref.bus, sizeof(bus));
			alog_n = 0;
			clock_gettime(CLOCK_MONOTONIC, &t0);
			/* the job, then as many idle calls again (the DSP waits for the next job most of a frame) */
			for (i = 0, calls[f] = 0, done = 0; i < 40000; i++) {
				kr_scu_dsp_run(55, f);
				calls[f]++;
				if (!done && ScuDsp->PC >= 0x19 && ScuDsp->PC <= 0x1B)
					done = calls[f];
				if (done && calls[f] >= 2 * done)
					break;
			}
			clock_gettime(CLOCK_MONOTONIC, &t1);
			ns[f] += (t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec);
			end[f] = *ScuDsp;
		}
		bus_on = 0;
		counts += 55ull * calls[0];
		r->n++;
		*ScuDsp = end[1];
		if (calls[0] != calls[1])
			krppcu_fail(r, "job=%u,calls=%u:%u", j, calls[0], calls[1]);
		else if (memcmp(&end[0], &end[1], sizeof(end[0]))) {
			s0.d = end[0];
			(void)snap_cmp(&s0, buf, sizeof(buf));
			krppcu_fail(r, "job=%u,%s", j, buf);
		}
	}
	krppcu_note(r, "jobs=%u counts=%llu ns_per_count_plain=%.1f fast=%.1f ratio=%.2f", jobs, (unsigned long long)counts,
		    ns[0] / counts, ns[1] / counts, ns[1] > 0 ? ns[0] / ns[1] : 0);
}
