/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H4: the random-program fuzzer (krppcu_gen.h). Each program: straight code, loops with counters (and the count loop
 * krppc runs in closed form), bsr / jsr / bsrf calls and rts, every branch kind with and without a delay slot,
 * conditional branches on T, loads and stores to the data windows of High and Low Work RAM (bases, R0 index, GBR,
 * post-increment / pre-decrement, tas), mac.l / mac.w and div0 / div1 sequences, GBR and VBR, SR changes (ldc ends a
 * block), the stack, trapa with handlers (rte), code in High / Low Work RAM or the BIOS ROM, in any mirror. The same
 * starting state (registers, bus flag, open rows, data windows, page tags) runs on the JIT and on the interpreter;
 * the whole context and the data windows must agree.
 *   H4a  krppcu_exec_blocks: a block at a time, compiled fresh, against the handlers; compared at the end of the
 *        budget. A failing program is traced block by block (the interpreter catches up to the JIT's cycles after
 *        each JIT block: a collapsed count loop is one JIT block) to name the first differing block.
 *   H4b  the dispatcher: SH2Core->Exec (block cache, links, table hooks) against SH2KronosInterpreterExec, 1-6
 *        slices, compared after each slice, the program's table entries too; tables start cold or warm.
 * A failing program is shrunk (groups removed while it still fails) and printed as hex + disassembly with its state.
 * Deterministic per seed; -x scales the programs; KRPPCU_H4_SEED=<n> adds n to the seeds (parallel soaks).
 * Self-modifying stores stay off (knob smc; U6 covers them). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_gen.h"
#include "krppcu_loop.h"
#include "krppc.h"
#include "krflow.h"
#include "krhot.h"
#include "krledger.h"
#include "krprobe.h"
#include "krprof.h"
#include "memory.h"

#define H4_PROGRAMS 1500	/* per seed, times -x */
#define H4_PRINT 2		/* failing programs printed (shrunk) per case */
#define SHRINK_TRIES 4000

static krg_prog P, Q;
static krg_vec V;

/* stray stores: both Work RAMs but the data windows and the High Work RAM code window, before and after a program's
   runs (a Low Work RAM program does not change while it runs) */
static u8 ram0[2][0x100000];

static int outside(u32 off, int low)
{
	if (off >= KRPPCU_DATA_OFF && off < KRPPCU_DATA_OFF + KRPPCU_WIN)
		return 0;
	return low || off < KRPPCU_CODE_OFF || off >= KRPPCU_CODE_OFF + KRPPCU_CODE_WIN;
}

static void ram_save(void)
{
	memcpy(ram0[0], HighWram, 0x100000);
	memcpy(ram0[1], LowWram, 0x100000);
}

/* the first changed byte outside the windows: its Saturn address + 1, or 0 */
static u32 ram_changed(void)
{
	u32 i;
	for (i = 0; i < 0x100000; i++)
		if (HighWram[i] != ram0[0][i] && outside(i, 0))
			return 0x06000000u + (i ^ 1) + 1;	/* T2: halfwords in host order */
	for (i = 0; i < 0x100000; i++)
		if (LowWram[i] != ram0[1][i] && outside(i, 1))
			return 0x00200000u + (i ^ 1) + 1;
	return 0;
}

static u32 seed_offset(void)
{
	const char *s = getenv("KRPPCU_H4_SEED");
	return s ? (u32)strtoul(s, NULL, 0) : 0;
}

/* the program mix: 0 H4a / H4b; 1 any-register programs with T pairs (H4c / H4d); 2 pressure runs (H4e); 3 interrupts
   raised from inside blocks by the test device (H14a) */
static int mode;
static u64 irq_programs;

/* the test vector of program seed ps: program, data windows, page tags, rows, state, slices */
static int make(krg_vec *v, krg_prog *p, u32 ps, int disp)
{
	krg_knobs k;
	krppcu_rng g;
	int irq = 0, i;

	krg_default(&k);
	krppcu_rng_seed(&g, ps ^ 0x9E3779B9u);
	k.illegal = (krppcu_rnd(&g) & 7) == 0;
	if (krppcu_rnd(&g) % 5 == 0)
		k.max_ops = 40;		/* short ones too: budgets reach the end */
	if (mode) {
		k.anyreg = 1;
		k.tpairs = 8;
		k.fallbacks = 3;
		k.pressure = 2;
		/* the dispatcher: an interrupt handler and IRLs between slices now and then (no R15 writes then) */
		irq = disp && (mode == 3 || (krppcu_rnd(&g) & 3) == 0);
		k.irq = irq;
		if (mode == 3)
			k.devirq = 12;
		if (mode == 2) {	/* long straight-ish programs, mostly pressure runs; every register free */
			k.pressure = 30;
			k.fallbacks = 8;
			k.loops = 0;
			k.max_ops = 120 + (int)(krppcu_rnd(&g) % 200);
		}
	}
	if (krg_generate(p, ps, &k) != 0)
		return -1;
	krg_vec_init(v, p, &g, disp, disp && (krppcu_rnd(&g) & 3) == 0);
	if (irq) {
		irq_programs++;
		for (i = 0; i < v->nslices; i++)
			v->irl[i] = (krppcu_rnd(&g) & 1) ? (u8)(1 + krppcu_rnd(&g) % 15) : 0;
	}
	return 0;
}

/* blocks mode, lockstep: a JIT block, then interpreter blocks until it has the JIT's cycles; the first block after
   which they differ (*pc its start), -1 none */
static int trace_blocks(const krg_vec *v, char *d, unsigned size, u32 *pc)
{
	static SH2_struct a, b;
	static krppcu_mem ma, mb;
	int blk;

	krppcu_mem_load(&v->pre0);
	krg_load(v->p);
	krppcu_mem_save(&ma);
	mb = ma;
	memcpy(&a, &v->S, sizeof(a));
	memcpy(&b, &v->S, sizeof(b));
	for (blk = 0; blk < 1 << 22; blk++) {
		if (!(a.cycles < a.target_cycles || a.doNotInterrupt))
			return -1;
		*pc = a.regs.PC;
		krppcu_mem_load(&ma);
		if (krppcu_exec_blocks(KRPPCU_JIT, &a, 1) != 1)
			return -1;
		krppcu_mem_save(&ma);
		krppcu_mem_load(&mb);
		do
			if (krppcu_exec_blocks(KRPPCU_INTERP, &b, 1) != 1)
				break;
		while (b.cycles < a.cycles);
		krppcu_mem_save(&mb);
		if (krppcu_ctx_cmp(&a, &b, d, size) || krppcu_mem_cmp(&ma, &mb, d, size))
			return blk;
	}
	return -1;
}

/* remove groups while the program still fails; returns the words left */
static int shrink(krg_vec *v)
{
	static u32 ids[KRG_MAX_OPS];
	char d[160];
	int tries = 0, changed = 1, i, n;

	while (changed && tries < SHRINK_TRIES) {
		changed = 0;
		n = krg_groups(&P, ids, KRG_MAX_OPS);
		for (i = n - 1; i >= 0 && tries < SHRINK_TRIES; i--) {
			if (krg_without(&Q, &P, ids[i]) != 0)
				continue;
			tries++;
			v->p = &Q;
			if (krg_diff(v, d, sizeof(d)) > 0) {
				memcpy(&P, &Q, sizeof(P));
				changed = 1;
			}
		}
	}
	v->p = &P;
	return P.nw;
}

static void fuzz(struct krppcu_res *r, uint32_t seed, int disp, const char *id)
{
	const u64 c0 = krppc_stats[KRPPC_ST_COMPILED], i0 = krppc_stats[KRPPC_ST_INSNS];
	const u32 off = seed_offset();
	const char *sh = getenv("KRPPCU_H4_SHOW");	/* print this program (prog_seed) */
	const u32 show = sh ? (u32)strtoul(sh, NULL, 0) : 0;
	u64 words = 0, genfail = 0, runfail = 0, guards = 0, printed = 0;
	unsigned s, t;
	char d[160];

	krg_blocks_run = krg_slices_run = 0;
	for (s = 0; s < krppcu_seeds; s++)
		for (t = 0; t < H4_PROGRAMS * krppcu_scale; t++) {
			const u32 ps = (seed + off + s) * 1000003u + t;
			const int guard = (t & 63) == 0;
			int k;
			snprintf(krppcu_where, sizeof(krppcu_where), "case=%s prog_seed=%u", id, (unsigned)ps);
			if (make(&V, &P, ps, disp) != 0) {
				genfail++;
				continue;
			}
			if (show == ps)
				krg_print(&P, &V.S, "show");
			if (guard) {
				krppcu_mem_load(&V.pre0);
				krg_load(&P);
				ram_save();
			}
			k = krg_diff(&V, d, sizeof(d));
			r->n++;
			words += (u64)P.nw;
			if (guard) {
				guards++;
				const u32 a = ram_changed();
				if (a)
					krppcu_fail(r, "prog_seed=%u stray_store=%08x", (unsigned)ps, (unsigned)(a - 1));
			}
			if (k < 0) {
				runfail++;	/* left Work RAM on both (a generator gap, not a JIT difference) */
				if (runfail <= 3)
					krppcu_log("%s prog_seed=%u run failed on a core: %s", id, (unsigned)ps, d);
				continue;
			}
			if (k == 0)
				continue;
			{
				const int w0 = P.nw, at = k - 1;
				char d2[160], tag[48];
				u32 pc = 0;
				int blk = -1, w1;
				w1 = shrink(&V);
				krg_diff(&V, d2, sizeof(d2));
				if (!disp)
					blk = trace_blocks(&V, d2, sizeof(d2), &pc);
				krppcu_fail(r, "prog_seed=%u %s=%d %s shrunk_words=%d->%d first_block=%d@%08x after_shrink:%s", (unsigned)ps,
					    disp ? "slice" : "end", at, d, w0, w1, blk, (unsigned)pc, d2);
				if (printed++ < H4_PRINT) {
					snprintf(tag, sizeof(tag), "%s-repro%u", id, (unsigned)printed);
					krppcu_log("%s prog_seed=%u: the shrunk program (warm=%d slices=%d)", tag, (unsigned)ps,
						   V.warm, V.nslices);
					krg_print(&P, &V.S, tag);
				}
			}
		}
	krppcu_note(r, "programs=%llu words=%llu %s=%llu compiled=%llu insns=%llu genfail=%llu runfail=%llu guards=%llu",
		    (unsigned long long)r->n, (unsigned long long)words, disp ? "slices" : "blocks",
		    (unsigned long long)(disp ? krg_slices_run : krg_blocks_run),
		    (unsigned long long)(krppc_stats[KRPPC_ST_COMPILED] - c0),
		    (unsigned long long)(krppc_stats[KRPPC_ST_INSNS] - i0), (unsigned long long)genfail,
		    (unsigned long long)runfail, (unsigned long long)guards);
	if (genfail > r->n / 10)
		r->bad = 1;	/* the generator lost too many programs */
}

void krppcu_H4a(struct krppcu_res *r, uint32_t seed)
{
	fuzz(r, seed, 0, "H4a");
}

void krppcu_H4b(struct krppcu_res *r, uint32_t seed)
{
	fuzz(r, seed, 1, "H4b");
}

/* the any-register counts of the programs made since the last call, as a note */
static void anyreg_note(struct krppcu_res *r)
{
	char b[200];
	int i, n = 0;
	for (i = 0; i < 16; i++)
		n += snprintf(b + n, sizeof(b) - n, "%s%llu", i ? "," : "", (unsigned long long)krg_dst[i]);
	krppcu_note(r, "dst_R0-15=%s tpairs=%llu pressure_runs=%llu", b, (unsigned long long)krg_pairs,
		    (unsigned long long)krg_pressure);
	memset(krg_dst, 0, sizeof(krg_dst));
	krg_pairs = krg_pressure = 0;
}

/* C0.6 (krppcu_gen.h knob anyreg): any register a destination (addresses masked into the data windows), T producer /
   consumer pairs across a C call, a block end, a fallback, SR moves and trapa / rte, fallbacks mid-block, pressure
   runs; H4d also programs with an interrupt handler and IRLs between slices (interrupt entry / rte across T) */
void krppcu_H4c(struct krppcu_res *r, uint32_t seed)
{
	anyreg_note(&(struct krppcu_res){ 0 });	/* counts from zero */
	mode = 1;
	fuzz(r, seed, 0, "H4c");
	mode = 0;
	anyreg_note(r);
}

void krppcu_H4d(struct krppcu_res *r, uint32_t seed)
{
	anyreg_note(&(struct krppcu_res){ 0 });
	irq_programs = 0;
	mode = 1;
	fuzz(r, seed, 1, "H4d");
	mode = 0;
	krppcu_note(r, "irq_programs=%llu", (unsigned long long)irq_programs);
	anyreg_note(r);
}

/* pressure mode: long programs mostly of pressure runs (every GPR, GBR, MACH, MACL, PR live in one straight run,
   fallbacks and masked accesses inside), no loops (no register reserved), blocks then the dispatcher */
void krppcu_H4e(struct krppcu_res *r, uint32_t seed)
{
	static struct krppcu_res r2;
	anyreg_note(&(struct krppcu_res){ 0 });
	mode = 2;
	fuzz(r, seed, 0, "H4e");
	memset(&r2, 0, sizeof(r2));
	fuzz(&r2, seed + 7, 1, "H4e");
	mode = 0;
	r->n += r2.n;
	if (r2.fails) {
		if (!r->fails)
			snprintf(r->first, sizeof(r->first), "%s", r2.first);
		r->fails += r2.fails;
	}
	r->bad |= r2.bad;
	krppcu_note(r, "dispatch_programs=%llu", (unsigned long long)r2.n);
	anyreg_note(r);
}

/* H14a: interrupt timing. Generated any-register programs whose code raises interrupts from inside blocks: a store or
   a load of the test device (IRL 1-15 on the running CPU, NMI) anywhere, in delay slots, before instructions that set
   doNotInterrupt, before sleep, in the handler itself; IRLs between slices too. The handler logs the stacked PC and SR
   with the cycle count: the JIT must take every interrupt at the interpreter's instruction (log compared first) */
void krppcu_H14a(struct krppcu_res *r, uint32_t seed)
{
	anyreg_note(&(struct krppcu_res){ 0 });
	krg_irqs = 0;
	irq_programs = 0;
	kl_dev_on();
	mode = 3;
	fuzz(r, seed, 1, "H14a");
	mode = 0;
	kl_dev_off();
	krppcu_note(r, "interrupts_taken=%llu", (unsigned long long)krg_irqs);
	if (krg_irqs < r->n / 2)
		r->bad = 1;
	anyreg_note(&(struct krppcu_res){ 0 });
}

/* H4f: the recompiler's other modes against the interpreter, any-register programs through the dispatcher: the stop
   path (core 13: a running block discarded after its first instruction now and then; core 11: the same with handlers),
   mac by its handlers (jitmac=0), and each measurement hook of the benches on: a measured run must be the same run */
#ifndef __wut__
extern int krppc_native_mac;
extern int krppc_jdump_on;
void krppc_jdump(FILE *f, const char *label, unsigned frames);
void krppcu_H4f(struct krppcu_res *r, uint32_t seed)
#if !KR_MEASURE
{
	(void)seed;
	r->skip = "built_without_the_measurement";
}
#else
{
	static const char *const mname[] = { "stop_path", "stop_path_handlers", "no_native_mac", "ledger", "events_jitdump",
					     "profile", "hotness", "flow_handlers" };
	SH2Interface_struct *const jit = SH2Core;
	static struct krppcu_res one;
	FILE *null = fopen("/dev/null", "w");
	int m;

	for (m = 0; m < 8; m++) {
		unsigned long long stopped = 0;
		SH2Core = m == 0 ? &SH2KronosPPCTest : m == 1 ? &SH2KronosBlockTest : m == 7 ? &SH2KronosBlock : jit;
		krppc_native_mac = m != 2;
		krl_on = m == 3;
		krp_on = krppc_jdump_on = m == 4;
		krprof_on = m == 5;
		krhot_on = m == 6;
		krflow_on = m == 7;
		SH2Core->Init();
		memset(&one, 0, sizeof(one));
		mode = 1;
		fuzz(&one, seed + 10 * m, 1, mname[m]);
		mode = 0;
		stopped = krblk_stats[KRBLK_ST_DISCARDED];
		if (m == 4 && null)
			krppc_jdump(null, "H4f", 1);
		r->n += one.n;
		if (one.fails) {
			if (!r->fails)
				snprintf(r->first, sizeof(r->first), "%s:%.150s", mname[m], one.first);
			r->fails += one.fails;
		}
		r->bad |= one.bad;
		if (m < 2) {
			krppcu_note(r, "%s_discards=%llu", mname[m], stopped);
			if (!stopped)
				r->bad = 1;
		}
	}
	krppc_native_mac = 1;
	krl_on = krp_on = krppc_jdump_on = krprof_on = krhot_on = krflow_on = 0;
	free(krppc_sim_wcount);	/* made by the first run with krp_on; while they exist every krppc_reset clears 24 MB (H13: 720 000) */
	free(krppc_sim_wstub);
	free(krppc_sim_wcall);
	krppc_sim_wcount = krppc_sim_wstub = krppc_sim_wcall = NULL;
	SH2Core = jit;
	SH2Core->Init();
	if (null)
		fclose(null);
}
#endif
#endif
