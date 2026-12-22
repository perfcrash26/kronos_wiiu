/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H9: the SH-2 pair as a system, on the thin bus (no SCU, VDP, SCSP or CD block: see README). Generated programs
 * (krppcu_gen.h), the JIT against the interpreter from the same state, compared after every slice: both contexts,
 * the data windows, and here also the on-chip registers and the FRT's internal counters.
 *   H9a  master and slave in turn on shared Work RAM (MSH2 / SSH2 themselves: the input-capture writes reach the
 *        other CPU through them): code in High / Low Work RAM, each its own vectors and stack, the master's writes
 *        to SINIT set the slave's input-capture flag (TIER ICIE, an interrupt when the slave's level allows), the
 *        slave's to MINIT the master's
 *   H9b  an IRL interrupt raised after every budget 1 .. the program's first 160 cycles (so at every instruction
 *        offset of the first blocks), then a long slice
 *   H9c  FRT: reads and writes of FTCSR, FRC, OCRA, TCR in generated code (the FRC follows the cycle count at each
 *        access), output compare A due within a few accesses (TIER OCIAE, an interrupt mid-block), overflow
 *   H9d  a save state loaded in the middle of a run: the CPU's state saved by SH2SaveState for program P2, run P1 on
 *        the JIT (blocks compiled, tables warm), load (RAM images, SH2LoadState, the frontends' after-load sequence),
 *        run on; equal to the interpreter from the same state after a fresh start. Variants: SH2WriteNotify of both
 *        Work RAMs and krblk_flush_all (player.c code_after_load, bench_state.c state_load), the notify alone. Without
 *        the notify (the flush alone, or neither: YabLoadStateStream by itself) the interpreter's table keeps P1's
 *        handlers for P2's words, on either core; such a run may never end, so it is not run here (README)
 *   H9e  H9d's load with the CPU inside an interrupt handler, then an IRL: equal to a load into a CPU in no handler
 *        (SH2Reset drops the interrupt-return tracking; a kept address blocked P2's interrupt) */
#include <stdio.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "memory.h"

void krblk_flush_all(void);

static krg_prog P, Q;
static krg_vec V;
static int printed;
static SH2_struct base_m, base_s;	/* MSH2 / SSH2 as the case found them (restored at the end) */

static void bases_save(void)
{
	memcpy(&base_m, MSH2, sizeof(base_m));
	memcpy(&base_s, SSH2, sizeof(base_s));
}

static void bases_restore(void)
{
	memcpy(MSH2, &base_m, sizeof(base_m));
	memcpy(SSH2, &base_s, sizeof(base_s));
}

static void exec(int core, SH2_struct *c, u32 budget)
{
	if (core == KRPPCU_JIT)
		SH2Core->Exec(c, budget);
	else
		SH2KronosInterpreterExec(c, budget);
}

/* the on-chip registers and the FRT's counters */
static int onchip_cmp(const SH2_struct *a, const SH2_struct *b, char *d, unsigned n)
{
	const u8 *x = (const u8 *)&a->onchip, *y = (const u8 *)&b->onchip;
	unsigned i;
	for (i = 0; i < sizeof(a->onchip); i++)
		if (x[i] != y[i]) {
			snprintf(d, n, "onchip+%u=%02x:%02x", i, x[i], y[i]);
			return 1;
		}
	if (a->frc.leftover != b->frc.leftover || a->frtcycles != b->frtcycles) {
		snprintf(d, n, "frc_leftover=%u:%u frtcycles=%u:%u", (unsigned)a->frc.leftover,
			 (unsigned)b->frc.leftover, (unsigned)a->frtcycles, (unsigned)b->frtcycles);
		return 1;
	}
	return 0;
}

static int snap_cmp(const krg_snap *a, const krg_snap *b, char *d, unsigned n)
{
	return krppcu_ctx_cmp(&a->c, &b->c, d, n) || onchip_cmp(&a->c, &b->c, d, n) || krppcu_mem_cmp(&a->m, &b->m, d, n);
}

/* V on both cores; 0 equal, else 1 + the first differing slice */
static int run_cmp(char *d, unsigned n)
{
	static krg_snap a[KRG_MAX_SLICES], b[KRG_MAX_SLICES];
	int i, na, nb;
	na = krg_run(&V, KRPPCU_JIT, a);
	if (V.disp && kl_jc_audit(d, n))
		return 1;
	nb = krg_run(&V, KRPPCU_INTERP, b);
	if (na != nb || na < 0) {
		snprintf(d, n, "runs=%d:%d", na, nb);
		return 1;
	}
	for (i = 0; i < na; i++)
		if (snap_cmp(&a[i], &b[i], d, n))
			return 1 + i;
	return 0;
}

static void report(struct krppcu_res *r, const char *what, unsigned t, int at, const char *d, const krg_prog *p,
		   const SH2_struct *S)
{
	krppcu_fail(r, "%s trial=%u at=%d %s", what, t, at, d);
	if (printed++ < 2)
		krg_print(p, S, what);
}

//////////////////////////////////////////////////////////////////////////////
// H9a

#define SLAVE_VBR 0x060EF400u
#define SLAVE_STACK 0x060F0C00u

typedef struct {
	SH2_struct m, s;
	krppcu_mem mem;
} pair_snap;

static struct {
	SH2_struct m0, s0;
	krppcu_mem pre;
	int n, warm;
	u32 bm[KRG_MAX_SLICES], bs[KRG_MAX_SLICES];
} W;

static void pair_run(int core, pair_snap *out)
{
	int i;
	krppcu_mem_load(&W.pre);
	krg_load(&P);
	krg_load(&Q);
	memcpy(MSH2, &W.m0, sizeof(W.m0));
	memcpy(SSH2, &W.s0, sizeof(W.s0));
	krg_tables(P.org, krg_bytes(&P), W.warm);
	krg_tables(Q.org, krg_bytes(&Q), W.warm);
	for (i = 0; i < W.n; i++) {
		exec(core, MSH2, W.bm[i]);
		exec(core, SSH2, W.bs[i]);
		memcpy(&out[i].m, MSH2, sizeof(out[i].m));
		memcpy(&out[i].s, SSH2, sizeof(out[i].s));
		krppcu_mem_save(&out[i].mem);
	}
}

void krppcu_H9a(struct krppcu_res *r, uint32_t seed)
{
	static pair_snap a[KRG_MAX_SLICES], b[KRG_MAX_SLICES];
	krppcu_rng g;
	krg_knobs km, ks;
	unsigned s, t, icm = 0, ics = 0;
	char d[160];

	printed = 0;
	bases_save();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 1500 * krppcu_scale; t++) {
			const u32 ps = (seed + s) * 1000003u + 2 * t;
			int i, k;
			krg_default(&km);
			krg_default(&ks);
			km.code_area = KRBLK_AREA_HWRAM;
			ks.code_area = KRBLK_AREA_LWRAM;
			km.ic = 1;			/* the master signals the slave (SINIT) */
			ks.ic = 2;			/* and the slave the master (MINIT) */
			km.irq = ks.irq = 1;
			ks.vbr = SLAVE_VBR;
			ks.stack = SLAVE_STACK;
			km.max_ops = ks.max_ops = 60 + (int)(krppcu_rnd(&g) % 200);
			if (krg_generate(&P, ps, &km) != 0 || krg_generate(&Q, ps + 1, &ks) != 0)
				continue;
			memcpy(&W.m0, &base_m, sizeof(W.m0));
			memcpy(&W.s0, &base_s, sizeof(W.s0));
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krppcu_mem_save(&W.pre);
			krg_state(&W.m0, &g, &P, 0);
			krg_state(&W.s0, &g, &Q, 0);
			W.m0.interruptReturnAddress = W.s0.interruptReturnAddress = 0;
			W.m0.branchDepth = W.s0.branchDepth = 0;
			/* input capture interrupts on: ICIE, a level, the vector of an IRL handler */
			for (i = 0; i < 2; i++) {
				SH2_struct *c = i ? &W.s0 : &W.m0;
				c->onchip.TIER = (krppcu_rnd(&g) & 3) ? 0x80 : 0;
				c->onchip.FTCSR = c->onchip.FTCSRM = 0;
				c->onchip.IPRB = (u16)((1 + krppcu_rnd(&g) % 15) << 8);
				c->onchip.VCRC = (u16)((0x40 + krppcu_rnd(&g) % 8) << 8);
				c->regs.SR.all = (c->regs.SR.all & ~0xF0u) | ((krppcu_rnd(&g) % 16) << 4);
				c->frtcycles = c->cycles;
			}
			W.warm = (int)(krppcu_rnd(&g) & 1);
			W.n = 1 + (int)(krppcu_rnd(&g) % KRG_MAX_SLICES);
			for (i = 0; i < W.n; i++) {
				W.bm[i] = (krppcu_rnd(&g) & 1) ? 1 + krppcu_rnd(&g) % 64 : krg_budget(&g);
				W.bs[i] = (krppcu_rnd(&g) & 1) ? 1 + krppcu_rnd(&g) % 64 : krg_budget(&g);
			}
			snprintf(krppcu_where, sizeof(krppcu_where), "H9a trial=%u", t);
			pair_run(KRPPCU_JIT, a);
			pair_run(KRPPCU_INTERP, b);
			r->n++;
			for (k = 0; k < W.n; k++)
				if (krppcu_ctx_cmp(&a[k].m, &b[k].m, d, sizeof(d)) || onchip_cmp(&a[k].m, &b[k].m, d, sizeof(d))) {
					report(r, "H9a-master", t, k, d, &P, &W.m0);
					break;
				} else if (krppcu_ctx_cmp(&a[k].s, &b[k].s, d, sizeof(d)) ||
					   onchip_cmp(&a[k].s, &b[k].s, d, sizeof(d))) {
					report(r, "H9a-slave", t, k, d, &Q, &W.s0);
					break;
				} else if (krppcu_mem_cmp(&a[k].mem, &b[k].mem, d, sizeof(d))) {
					report(r, "H9a-memory", t, k, d, &P, &W.m0);
					break;
				}
			icm += (a[W.n - 1].m.onchip.FTCSR & 0x80) != 0;
			ics += (a[W.n - 1].s.onchip.FTCSR & 0x80) != 0;
		}
	}
	bases_restore();
	krppcu_note(r, "input_capture_flag_master=%u slave=%u", icm, ics);
}

//////////////////////////////////////////////////////////////////////////////
// H9b

void krppcu_H9b(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	krg_knobs k;
	unsigned s, t, runs = 0;
	char d[160];

	printed = 0;
	krg_default(&k);
	k.irq = 1;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 40 * krppcu_scale; t++) {
			const u8 level = (u8)(1 + krppcu_rnd(&g) % 15);
			u32 c;
			if (krg_generate(&P, (seed + s) * 1000003u + t, &k) != 0)
				continue;
			krg_vec_init(&V, &P, &g, 1, (krppcu_rnd(&g) & 3) == 0);
			V.S.regs.SR.all = (V.S.regs.SR.all & ~0xF0u) | ((krppcu_rnd(&g) % level) << 4);
			V.nslices = 2;
			V.irl[0] = level;
			V.slice[1] = 3000;
			for (c = 1; c <= 160; c++) {
				int res;
				V.slice[0] = c;
				snprintf(krppcu_where, sizeof(krppcu_where), "H9b trial=%u at=%u", t, (unsigned)c);
				res = run_cmp(d, sizeof(d));
				r->n++;
				runs++;
				if (res) {
					report(r, "H9b", t, (int)c, d, &P, &V.S);
					break;
				}
			}
		}
	}
	krppcu_note(r, "runs=%u", runs);
}

//////////////////////////////////////////////////////////////////////////////
// H9c

void krppcu_H9c(struct krppcu_res *r, uint32_t seed)
{
	krppcu_rng g;
	krg_knobs k;
	unsigned s, t, ocf = 0, ovf = 0;
	char d[160];

	printed = 0;
	krg_default(&k);
	k.irq = 1;
	k.frt = 1;
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < 2000 * krppcu_scale; t++) {
			static krg_snap a[KRG_MAX_SLICES];
			SH2_struct *c = &V.S;
			int res;
			if (krg_generate(&P, (seed + s) * 1000003u + t, &k) != 0)
				continue;
			krg_vec_init(&V, &P, &g, (int)(krppcu_rnd(&g) & 1), 0);
			c->onchip.TIER = (u8)(((krppcu_rnd(&g) & 3) ? 0x08 : 0) | ((krppcu_rnd(&g) & 1) ? 0x02 : 0));
			c->onchip.FTCSR = c->onchip.FTCSRM = 0;
			c->onchip.TCR = (u8)(krppcu_rnd(&g) % 3);	/* the clock divisor: 8, 32, 128 */
			c->frc.shift = 3 + 2 * c->onchip.TCR;
			c->frc.leftover = krppcu_rnd(&g) & ((1u << c->frc.shift) - 1);
			c->onchip.FRC.all = (u16)((krppcu_rnd(&g) & 1) ? 0xFFF0 + krppcu_rnd(&g) % 16 : krppcu_rnd(&g));
			c->onchip.OCRA = (u16)(c->onchip.FRC.all + 1 + krppcu_rnd(&g) % 24);
			c->onchip.OCRB = 0xFFFF;
			c->onchip.TOCR = 0;
			c->onchip.IPRB = (u16)((1 + krppcu_rnd(&g) % 15) << 8);
			c->onchip.VCRC = 0x4142;			/* ICI 0x41, OCI 0x42 */
			c->onchip.VCRD = 0x4300;			/* OVI 0x43 */
			c->frtcycles = c->cycles - krppcu_rnd(&g) % 64;
			c->regs.SR.all &= ~0xF0u;
			snprintf(krppcu_where, sizeof(krppcu_where), "H9c trial=%u", t);
			res = run_cmp(d, sizeof(d));
			r->n++;
			if (res) {
				report(r, V.disp ? "H9c-dispatch" : "H9c-blocks", t, res - 1, d, &P, &V.S);
				continue;
			}
			krg_run(&V, KRPPCU_JIT, a);
			ocf += (a[V.disp ? V.nslices - 1 : 0].c.onchip.FTCSR & 0x08) != 0;
			ovf += (a[V.disp ? V.nslices - 1 : 0].c.onchip.FTCSR & 0x02) != 0;
		}
	}
	krppcu_note(r, "runs_ending_with_ocfa=%u ovf=%u", ocf, ovf);
}

//////////////////////////////////////////////////////////////////////////////
// H9d

static u8 img_h[0x100000], img_l[0x100000];
static u8 state_buf[0x8000];

/* P2 (Q) from the saved state: the RAM images, the CPU from the stream, then the variant's after-load steps */
static void load_state(int variant)
{
	int ver = 0, size = 0;
	memcpy(HighWram, img_h, sizeof(img_h));
	memcpy(LowWram, img_l, sizeof(img_l));
	MemStateSetOffset(0);
	MemStateCheckRetrieveHeader(state_buf, "MSH2", &ver, &size);
	SH2LoadState(MSH2, state_buf, ver, size);
	SH2WriteNotify(MSH2, 0x06000000, 0x100000);
	SH2WriteNotify(MSH2, 0x00200000, 0x100000);
	if (variant == 0)
		krblk_flush_all();
}

void krppcu_H9d(struct krppcu_res *r, uint32_t seed)
{
	static krg_snap a[KRG_MAX_SLICES], b[KRG_MAX_SLICES];
	static const char *const vname[2] = { "notify+flush", "notify" };
	krppcu_rng g;
	krg_knobs k;
	unsigned s, t, nv[2] = { 0, 0 }, stale = 0, still = 0;
	char d[160];

	printed = 0;
	bases_save();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(200); t++) {
			const int variant = (int)(krppcu_rnd(&g) & 1);
			void *bp = state_buf;
			int i, n, res = 0;
			SH2_struct S1, X;
			u32 rows[2];
			krg_default(&k);
			/* Work RAM: a state brings no new BIOS (SH2WriteNotify leaves the ROM's entries) */
			k.code_area = (krppcu_rnd(&g) & 1) ? KRBLK_AREA_HWRAM : KRBLK_AREA_LWRAM;
			if (krg_generate(&P, (seed + s) * 1000003u + 2 * t, &k) != 0)
				continue;
			k.org = P.org;			/* P2 at P1's place: the code the JIT compiled changes under it */
			if (krg_generate(&Q, (seed + s) * 1000003u + 2 * t + 1, &k) != 0)
				continue;
			/* the state: P2's RAM and context, saved */
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krg_load(&Q);
			memcpy(img_h, HighWram, sizeof(img_h));
			memcpy(img_l, LowWram, sizeof(img_l));
			memcpy(MSH2, &base_m, sizeof(base_m));
			krg_state(MSH2, &g, &Q, 0);
			MemStateSetOffset(0);
			SH2SaveState(MSH2, &bp);
			/* P1's start */
			krg_vec_init(&V, &P, &g, 1, 0);
			memcpy(&S1, &V.S, sizeof(S1));
			n = 1 + (int)(krppcu_rnd(&g) % 8);
			for (i = 0; i < n; i++)
				V.slice[i] = (krppcu_rnd(&g) & 1) ? 1 + krppcu_rnd(&g) % 64 : krg_budget(&g);
			snprintf(krppcu_where, sizeof(krppcu_where), "H9d trial=%u variant=%s", t, vname[variant]);
			/* the JIT: P1 for a while, the load, then on */
			krppcu_mem_load(&V.pre0);
			krg_load(&P);
			memcpy(MSH2, &S1, sizeof(S1));
			krg_tables(P.org, krg_bytes(&P), 1);
			for (i = 0; i < 1 + (int)(krppcu_rnd(&g) % 4); i++)
				SH2Core->Exec(MSH2, krg_budget(&g));
			memcpy(&X, MSH2, sizeof(X));	/* the context and rows the load meets (what the state leaves out stays) */
			rows[0] = lastHWRamBankCol;
			rows[1] = lastLWRamBankCol;
			load_state(variant);
			for (i = 0; i < n; i++) {
				SH2Core->Exec(MSH2, V.slice[i]);
				memcpy(&a[i].c, MSH2, sizeof(a[i].c));
				krppcu_mem_save(&a[i].m);
			}
			/* the interpreter after a fresh start (tables back to decode, pool empty), same state */
			krppcu_env_reset();
			memcpy(MSH2, &X, sizeof(X));
			if (X.interruptReturnAddress) {	/* its hook, as on the JIT side (SH2WriteNotify leaves out_of_int) */
				const u32 ra = X.interruptReturnAddress, id = krblk_interp.id[(ra >> 20) & 0xFFF];
				const u32 idx = (ra >> 1) & (u32)krblk_interp.mask[id];
				krblk_interp.code[0][id][idx] = krblk_interp.out_of_int;
				krblk_touch(0, (int)id, idx);
				stale++;
			}
			lastHWRamBankCol = rows[0];
			lastLWRamBankCol = rows[1];
			load_state(0);
			for (i = 0; i < n; i++) {
				SH2KronosInterpreterExec(MSH2, V.slice[i]);
				memcpy(&b[i].c, MSH2, sizeof(b[i].c));
				krppcu_mem_save(&b[i].m);
			}
			r->n++;
			nv[variant]++;
			still += X.interruptReturnAddress && a[n - 1].c.interruptReturnAddress == X.interruptReturnAddress;
			for (i = 0; i < n && !res; i++)
				if (snap_cmp(&a[i], &b[i], d, sizeof(d)))
					res = 1 + i;
			if (res)
				report(r, vname[variant], t, res - 1, d, &Q, MSH2);
		}
	}
	bases_restore();
	krppcu_env_reset();
	krppcu_note(r, "notify+flush=%u notify=%u loads_in_a_handler=%u its_ira_left_at_the_end=%u", nv[0], nv[1], stale, still);
}

//////////////////////////////////////////////////////////////////////////////
// H9e

void SH2IntcSetIrl(SH2_struct *sh, u8 irl, u8 d);

/* H9d's load with the CPU inside an interrupt handler (P1 took an IRL), then an IRL for P2's state: the run must
   equal a load into a CPU in no handler (the interpreter after a fresh start). A load that keeps the old
   interrupt-return address (no reset of it) places no interrupt hook, so P2's interrupt waits. */
void krppcu_H9e(struct krppcu_res *r, uint32_t seed)
{
	static krg_snap a[KRG_MAX_SLICES], b[KRG_MAX_SLICES];
	static const char *const vname[2] = { "H9e-notify+flush", "H9e-notify" };
	krppcu_rng g;
	krg_knobs k;
	unsigned s, t, loads = 0, no_handler = 0, raised = 0;
	char d[160];

	printed = 0;
	bases_save();
	for (s = 0; s < krppcu_seeds; s++) {
		krppcu_rng_seed(&g, seed + s);
		for (t = 0; t < krppcu_n(200); t++) {
			const int variant = (int)(krppcu_rnd(&g) & 1);
			const u8 level = (u8)(1 + krppcu_rnd(&g) % 15), level1 = (u8)(1 + krppcu_rnd(&g) % 15);
			void *bp = state_buf;
			int i, n, res = 0;
			SH2_struct S1, X;
			u32 rows[2];
			krg_default(&k);
			k.irq = 1;
			k.code_area = (krppcu_rnd(&g) & 1) ? KRBLK_AREA_HWRAM : KRBLK_AREA_LWRAM;
			if (krg_generate(&P, (seed + s) * 1000003u + 2 * t, &k) != 0)
				continue;
			k.org = P.org;
			if (krg_generate(&Q, (seed + s) * 1000003u + 2 * t + 1, &k) != 0)
				continue;
			/* the state: P2's RAM and context (its level below the IRL that follows the load), saved */
			krppcu_mem_fill(&g);
			krg_tags(&g);
			krg_load(&Q);
			memcpy(img_h, HighWram, sizeof(img_h));
			memcpy(img_l, LowWram, sizeof(img_l));
			memcpy(MSH2, &base_m, sizeof(base_m));
			krg_state(MSH2, &g, &Q, 0);
			MSH2->regs.SR.all = (MSH2->regs.SR.all & ~0xF0u) | ((krppcu_rnd(&g) % level) << 4);
			MemStateSetOffset(0);
			SH2SaveState(MSH2, &bp);
			/* P1 on the JIT until it is in its interrupt handler */
			krg_vec_init(&V, &P, &g, 1, 0);
			memcpy(&S1, &V.S, sizeof(S1));
			S1.interruptReturnAddress = 0;
			S1.branchDepth = 0;
			S1.intPriority = 0;
			S1.regs.SR.all &= ~0xF0u;
			n = 1 + (int)(krppcu_rnd(&g) % 8);
			for (i = 0; i < n; i++)
				V.slice[i] = (krppcu_rnd(&g) & 1) ? 1 + krppcu_rnd(&g) % 64 : krg_budget(&g);
			snprintf(krppcu_where, sizeof(krppcu_where), "H9e trial=%u variant=%s", t, vname[variant]);
			krppcu_mem_load(&V.pre0);
			krg_load(&P);
			memcpy(MSH2, &S1, sizeof(S1));
			krg_tables(P.org, krg_bytes(&P), 1);
			SH2IntcSetIrl(MSH2, level1, 0);
			for (i = 0; i < 64 && !MSH2->interruptReturnAddress; i++)
				SH2Core->Exec(MSH2, 1 + krppcu_rnd(&g) % 8);
			if (!MSH2->interruptReturnAddress) {
				no_handler++;
				continue;
			}
			memcpy(&X, MSH2, sizeof(X));
			rows[0] = lastHWRamBankCol;
			rows[1] = lastLWRamBankCol;
			load_state(variant);
			SH2IntcSetIrl(MSH2, level, 0);
			raised += MSH2->intPriority != 0;
			for (i = 0; i < n; i++) {
				SH2Core->Exec(MSH2, V.slice[i]);
				memcpy(&a[i].c, MSH2, sizeof(a[i].c));
				krppcu_mem_save(&a[i].m);
			}
			/* the interpreter after a fresh start: the same state into a CPU in no handler */
			krppcu_env_reset();
			memcpy(MSH2, &X, sizeof(X));
			MSH2->interruptReturnAddress = 0;
			MSH2->branchDepth = 0;
			lastHWRamBankCol = rows[0];
			lastLWRamBankCol = rows[1];
			load_state(0);
			SH2IntcSetIrl(MSH2, level, 0);
			for (i = 0; i < n; i++) {
				SH2KronosInterpreterExec(MSH2, V.slice[i]);
				memcpy(&b[i].c, MSH2, sizeof(b[i].c));
				krppcu_mem_save(&b[i].m);
			}
			r->n++;
			loads++;
			for (i = 0; i < n && !res; i++)
				if (snap_cmp(&a[i], &b[i], d, sizeof(d)))
					res = 1 + i;
			if (res)
				report(r, vname[variant], t, res - 1, d, &Q, MSH2);
		}
	}
	bases_restore();
	krppcu_env_reset();
	krppcu_note(r, "loads_in_a_handler=%u irl_pending_after_load=%u p1_never_in_a_handler=%u", loads, raised,
		    no_handler);
}
