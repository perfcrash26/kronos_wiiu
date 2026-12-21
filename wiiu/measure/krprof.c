/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Guest profiler, see krprof.h. Everything here runs only with krprof_on (bench prof=1). The sampler side
 * (krprof_sample) runs in the PC sampler's alarm callback on core 1 while the emulation thread is stopped: it only
 * reads, and writes its own tables. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krprof.h"
#include "krledger.h"
#include "sh2core.h"
#include "memory.h"

int krprof_on;
volatile uint32_t krprof_exit, krprof_blk, krprof_in_gen;
volatile uint32_t krprof_gen_sp;	/* generated code: r1 of its frame (the entry stub stores it) */
volatile uint32_t krprof_gi[2];	/* generated code: guest instructions per CPU (block entries x their instructions) */
static uint32_t gi_fix[2];	/* instructions not run: mid-block exits (window) */
static uint32_t gi_t0[2], gi_t1[2];	/* krprof_gi at the window start / end */
int kr_dsp_pdirty = 1;

/* the entry stub's frame (krppc.c FRAME_T0 / FRAME_T1): where the call stub / the memory stubs keep the LR of the
   block that called them */
#define GEN_FRAME_T0 8
#define GEN_FRAME_T1 12

static int win_on;	/* a sampling window is open */
static uint64_t win_t0, win_t1;
static int win_hz;

/* ---- code map ---- */

typedef struct { uint32_t org, end, owner, ninsn; } mrec;
static uint32_t map_base, map_words, map_stub_words;
static uint16_t *map_meta;
#define MREC_MAX (1u << 18)
static mrec *recs;
static volatile uint32_t nrec;
static uint32_t stubs[KRPS_N];
static uint32_t map_resets, map_full;

void krprof_map_area(uint32_t base, uint32_t words, uint32_t stub_words)
{
	map_base = base;
	map_words = words;
	map_stub_words = stub_words;
	if (!krprof_on || map_meta)
		return;
	map_meta = (uint16_t *)calloc(words, sizeof(uint16_t));
	recs = (mrec *)calloc(MREC_MAX, sizeof(mrec));
	if (!map_meta || !recs) {
		free(map_meta);
		free(recs);
		map_meta = NULL;
		recs = NULL;
	}
}

void krprof_map_stubs(const uint32_t *starts)
{
	memcpy(stubs, starts, sizeof(stubs));
}

void krprof_map_reset(void)
{
	nrec = 0;
	map_resets++;
}

void krprof_map_add(uint32_t org, uint32_t n, uint32_t owner, const uint16_t *meta, uint32_t ninsn)
{
	uint32_t k = nrec;
	if (!map_meta || org + n > map_words)
		return;
	memcpy(map_meta + org, meta, n * sizeof(uint16_t));
	if (k && recs[k - 1].org >= org) {	/* not in code-area order (no reset seen): start over */
		k = 0;
		map_resets++;
	}
	if (k >= MREC_MAX) {
		map_full++;
		return;
	}
	recs[k].org = org;
	recs[k].end = org + n;
	recs[k].owner = owner;
	recs[k].ninsn = ninsn;
	nrec = k + 1;	/* the record is complete before it counts */
}

/* the block record holding word w (binary search over records in code-area order), or NULL */
static const mrec *map_find(uint32_t w)
{
	uint32_t lo = 0, hi = nrec;
	if (!recs)
		return NULL;
	while (lo < hi) {
		const uint32_t mid = (lo + hi) >> 1;
		if (recs[mid].org <= w)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo || w >= recs[lo - 1].end)
		return NULL;
	return &recs[lo - 1];
}

static int in_cc(uint32_t a)
{
	return a >= map_base && a < map_base + map_words * 4;
}

/* ---- hash tables (open addressing, keys never 0 together) ---- */

#define TG_N 32768
typedef struct { uint32_t owner; uint16_t meta, pad; uint32_t c[3]; } tg_ent;	/* c: in the word, stub for it, C from it */
static tg_ent tg[TG_N];
#define TB_N 8192
enum { TB_GEN, TB_STUB, TB_CGEN, TB_DISP, TB_MARK, TB_MDISP, TB_N_ };
typedef struct { uint32_t key; uint32_t c[TB_N_]; uint32_t words, hwords, ninsn; } tb_ent;	/* the block's code (dump) */
static tb_ent tb[TB_N];
#define TC_N 16384
#define TC_A 6
typedef struct { uint32_t ctx; uint32_t a[TC_A]; uint32_t cnt; } tc_ent;
static tc_ent tc[TC_N];
#define TX_N 65536
typedef struct { uint32_t owner; uint16_t meta; uint8_t cause, pad; uint32_t cnt; } tx_ent;
static tx_ent tx[TX_N];
#define TL_N 1024
typedef struct
{
	uint32_t key, n, flags, naddr, addr[4];
	uint32_t wq, wsamp, wcyc_lo, wcyc_hi;	/* quanta whole in the loop, the samples in them, their cycles */
	uint32_t eq, esamp;			/* quanta entered at the loop (not whole), their samples */
} tl_ent;
static tl_ent tl[TL_N];
static uint32_t lost_tg, lost_tb, lost_tc, lost_tx, lost_tl;

static uint32_t hmix(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

static tg_ent *tg_get(uint32_t owner, uint16_t meta)
{
	uint32_t i = hmix(owner ^ ((uint32_t)meta << 7)) & (TG_N - 1), n;
	for (n = 0; n < 64; n++, i = (i + 1) & (TG_N - 1)) {
		tg_ent *e = &tg[i];
		if (e->owner == owner && e->meta == meta && (e->c[0] | e->c[1] | e->c[2]))
			return e;
		if (!(e->c[0] | e->c[1] | e->c[2])) {
			e->owner = owner;
			e->meta = meta;
			return e;
		}
	}
	lost_tg++;
	return NULL;
}

static tb_ent *tb_get(uint32_t key)
{
	uint32_t i = hmix(key) & (TB_N - 1), n;
	key |= 0x80000000u;	/* SH-2 addresses never use bit 31 here (cached / uncached mirrors of Work RAM are below) */
	for (n = 0; n < 64; n++, i = (i + 1) & (TB_N - 1)) {
		tb_ent *e = &tb[i];
		if (e->key == key)
			return e;
		if (!e->key) {
			e->key = key;
			return e;
		}
	}
	lost_tb++;
	return NULL;
}

/* the entry of key, or NULL (no insert) */
static tb_ent *tb_find(uint32_t key)
{
	uint32_t i = hmix(key) & (TB_N - 1), n;
	key |= 0x80000000u;
	for (n = 0; n < 64; n++, i = (i + 1) & (TB_N - 1)) {
		if (tb[i].key == key)
			return &tb[i];
		if (!tb[i].key)
			return NULL;
	}
	return NULL;
}

static void tb_add(uint32_t key, int col)
{
	tb_ent *e = tb_get(key);
	if (e)
		e->c[col]++;
}

static void tc_add(uint32_t ctx, const uint32_t *a, int na)
{
	uint32_t h = ctx, i, n;
	int k;
	uint32_t aa[TC_A];
	for (k = 0; k < TC_A; k++) {
		aa[k] = k < na ? a[k] : 0;
		h = hmix(h ^ aa[k]);
	}
	for (i = h & (TC_N - 1), n = 0; n < 64; n++, i = (i + 1) & (TC_N - 1)) {
		tc_ent *e = &tc[i];
		if (e->cnt && e->ctx == ctx && !memcmp(e->a, aa, sizeof(aa))) {
			e->cnt++;
			return;
		}
		if (!e->cnt) {
			e->ctx = ctx;
			memcpy(e->a, aa, sizeof(aa));
			e->cnt = 1;
			return;
		}
	}
	lost_tc++;
}

static tl_ent *tl_get(uint32_t key, int add)
{
	uint32_t i = hmix(key) & (TL_N - 1), n;
	for (n = 0; n < 64; n++, i = (i + 1) & (TL_N - 1)) {
		tl_ent *e = &tl[i];
		if (e->key == key)
			return e;
		if (!e->key) {
			if (!add)
				return NULL;
			e->key = key;
			return e;
		}
	}
	if (add)
		lost_tl++;
	return NULL;
}

/* ---- sampler ---- */

static uint32_t ph[64][64];	/* [krl_phase_outer][krl_phase] */
static uint32_t n_all, n_ctxemu, n_stack, n_foreign, n_gen, n_stub, n_stubx, n_cgen, n_cgen_nosite, n_out,
	n_mark_agree, n_mark_differ, n_unmapped, n_who[3];
static uint32_t disp_cause[32];	/* samples outside generated code while an SH-2 runs, by the last exit's cause */
static volatile uint32_t qsamp;	/* samples in the current krblk_exec call (both CPUs share: one runs at a time) */
static volatile uint32_t last_cause;	/* the last exit's cause | slice end << 4 in this call, 0 at its start */

static uint32_t rd32(uint32_t a, uint32_t lo, uint32_t hi, int *ok)
{
	if (a < lo || a + 4 > hi || (a & 3)) {
		*ok = 0;
		return 0;
	}
	return *(volatile uint32_t *)(uintptr_t)a;
}

/* owner and meta of the word at code address a (a word of a block), 0 if none */
static uint32_t word_owner(uint32_t w, uint16_t *meta)
{
	const mrec *r = map_find(w);
	if (!r) {
		*meta = 0;
		return 0;
	}
	*meta = map_meta[w];
	return r->owner;
}

static void site_add(uint32_t site_addr, int col)
{
	uint16_t meta;
	uint32_t owner, w;
	tg_ent *e;
	if (!in_cc(site_addr) || ((site_addr - map_base) >> 2) < map_stub_words + 1) {
		n_cgen_nosite++;
		return;
	}
	w = ((site_addr - map_base) >> 2) - 1;	/* the bl before the return address */
	owner = word_owner(w, &meta);
	if (!owner) {
		n_unmapped++;
		return;
	}
	if ((e = tg_get(owner, meta)))
		e->c[col]++;
	tb_add(owner, col == 2 ? TB_CGEN : TB_STUB);
}

/* krprof_sample: pc in generated code (a stub: by its call site, the entry / exit stubs: the dispatcher) */
static inline void sample_gen(uint32_t pc, uint32_t lr, uint32_t sp, uint32_t lo, uint32_t hi, int who, uint32_t gkey,
			      int ingen)
{
	int ok = 1;
	const uint32_t w = (pc - map_base) >> 2;
	if (w < map_stub_words) {
		if (w >= stubs[KRPS_CALL] && w < stubs[KRPS_END] && ingen) {
			const int mem = w >= stubs[KRPS_MEM];
			uint32_t site = lr;
			if (!in_cc(lr) || ((lr - map_base) >> 2) < map_stub_words)
				site = rd32(sp + (mem ? GEN_FRAME_T1 : GEN_FRAME_T0), lo, hi, &ok);
			n_stub++;
			if (ok)
				site_add(site, 1);
		} else {
			n_stubx++;	/* entry / exit stub: the dispatcher's side */
			if (who)
				tb_add(gkey, TB_DISP);
		}
		return;
	}
	{
		uint16_t meta;
		const uint32_t owner = word_owner(w, &meta);
		tg_ent *e;
		n_gen++;
		if (!owner) {
			n_unmapped++;
			return;
		}
		if ((e = tg_get(owner, meta)))
			e->c[0]++;
		tb_add(owner, TB_GEN);
		if (ingen) {
			uint16_t m2;
			if (word_owner(krprof_blk, &m2) == owner)
				n_mark_agree++;
			else
				n_mark_differ++;
		}
	}
}

/* krprof_sample: pc in C or system code: the chain of return addresses up to generated code (C it called) or a few
   frames */
static inline void sample_c(uint32_t pc, uint32_t lr, uint32_t sp, uint32_t lo, uint32_t hi, int who, uint32_t gkey,
			    uint32_t outer, uint32_t inner, int ingen)
{
	int ok = 1;
	uint32_t a[TC_A], gsp = krprof_gen_sp, stubret = 0, f = sp, kind = 0;
	int na = 0, k;
	a[na++] = pc & ~3u;
	if (lr != pc && !in_cc(lr) && lr >= 0x01000000u && lr < 0x10000000u)
		a[na++] = lr & ~3u;
	if (ingen && gsp && sp == gsp && in_cc(lr))
		stubret = lr;	/* a C function without a frame (yet), called by a stub */
	else
		for (k = 0; k < 16; k++) {
			const uint32_t next = rd32(f, lo, hi, &ok);
			uint32_t ret;
			if (!ok || next <= f)
				break;
			ret = rd32(next + 4, lo, hi, &ok);
			if (!ok)
				break;
			if (ingen && next == gsp) {
				stubret = ret;
				break;
			}
			if (in_cc(ret))
				break;	/* generated code without the profile's frame record: give up */
			if (na < TC_A)
				a[na++] = ret & ~3u;
			f = next;
		}
	if (stubret && in_cc(stubret)) {
		const uint32_t sw = (stubret - map_base) >> 2;
		uint32_t site = 0;
		if (sw >= stubs[KRPS_CALL] && sw < stubs[KRPS_MEM])
			site = rd32(gsp + GEN_FRAME_T0, lo, hi, &ok);
		else if (sw >= stubs[KRPS_MEM] && sw < stubs[KRPS_END])
			site = rd32(gsp + GEN_FRAME_T1, lo, hi, &ok);
		n_cgen++;
		if (site && ok) {
			uint16_t meta = 0;
			if (in_cc(site) && ((site - map_base) >> 2) > map_stub_words)
				word_owner(((site - map_base) >> 2) - 1, &meta);
			kind = meta;
			site_add(site, 2);
		} else
			n_cgen_nosite++;
		tc_add(1u | (uint32_t)who << 2 | outer << 4 | inner << 10 | kind << 16, a, na);
		return;
	}
	n_out++;
	if (who)
		tb_add(gkey, TB_DISP);
	tc_add(2u | (uint32_t)who << 2 | outer << 4 | inner << 10 | (last_cause & 0xFF) << 16 | (ingen ? 1u << 24 : 0),
	       a, na);
}

void krprof_sample(uint32_t pc, uint32_t lr, uint32_t sp, uint32_t lo, uint32_t hi, int ctx_emu)
{
	const SH2_struct *sh = (const SH2_struct *)krl_cur_sh2;
	const int who = sh ? (sh == MSH2 ? 1 : 2) : 0;
	const uint32_t cpu = who == 2;
	const uint32_t gkey = sh ? ((sh->regs.PC & ~1u) | cpu) : 0;
	const uint32_t outer = krl_phase_outer & 63, inner = krl_phase & 63;
	const int ingen = krprof_in_gen != 0;
	if (!win_on)
		return;
	n_all++;
	n_who[who]++;
	ph[outer][inner]++;
	if (who)
		qsamp++;
	if (ctx_emu)
		n_ctxemu++;
	/* the marker (any context, Cemu too): generated code and the C it calls by the block entered last; else
	   the dispatcher by the SH-2's PC */
	if (who && ingen) {
		uint16_t m;
		const uint32_t o = word_owner(krprof_blk, &m);
		tb_add(o ? o : 1, TB_MARK);
	} else if (who) {
		tb_add(gkey, TB_MDISP);
		disp_cause[last_cause & 31]++;	/* the dispatcher after an exit, by its cause (Cemu too) */
	}
	if (sp < lo || sp >= hi) {
		n_foreign++;	/* not the emulation thread's context (or Cemu, whose alarm context is not one): phases only */
		return;
	}
	n_stack++;
	if (in_cc(pc)) {
		sample_gen(pc, lr, sp, lo, hi, who, gkey, ingen);
		return;
	}
	sample_c(pc, lr, sp, lo, hi, who, gkey, outer, inner, ingen);
}

/* ---- dispatcher: quanta, busy-wait loops, exits ---- */

void krprof_q_begin(void)
{
	qsamp = 0;
	last_cause = 0;
}

void krprof_q_end(uint32_t key, int whole, uint32_t cycles)
{
	tl_ent *e;
	if (!key || !win_on || !(e = tl_get(key, 1)))
		return;
	if (whole) {
		uint32_t lo0 = e->wcyc_lo;
		e->wq++;
		e->wsamp += qsamp;
		e->wcyc_lo += cycles;
		e->wcyc_hi += e->wcyc_lo < lo0;
	} else {
		e->eq++;
		e->esamp += qsamp;
	}
}

int krprof_loop_known(uint32_t key)
{
	const tl_ent *e = tl_get(key, 0);
	return e && e->n;
}

void krprof_loop_note(uint32_t key, int n, const uint32_t *addr, int naddr, uint32_t flags)
{
	tl_ent *e = tl_get(key, 1);
	int i;
	if (!e)
		return;
	e->n = (uint32_t)n;
	e->flags = flags;
	e->naddr = (uint32_t)(naddr > 4 ? 4 : naddr);
	for (i = 0; i < (int)e->naddr; i++)
		e->addr[i] = addr[i];
}

static uint32_t x_cnt[KRX_N][2], x_unknown;

void krprof_exit_note(int cpu, uint32_t pend, int slice_end)
{
	const uint32_t v = krprof_exit, w = v & 0xFFFFFF;
	uint32_t cause = v >> 24, owner = 0, i, n;
	uint16_t meta = 0;
	(void)cpu;
	if (cause >= KRX_N)
		cause = KRX_NONE;
	if (pend && cause != KRX_LINK)
		x_unknown++;
	last_cause = cause | (slice_end ? 16u : 0u);
	if (!win_on)
		return;
	x_cnt[cause][slice_end != 0]++;
	if (cause != KRX_NONE) {
		const mrec *r = map_find(w);
		if (r) {
			owner = r->owner;
			meta = map_meta[w];
			/* an exit after instruction idx inside the block: the block's entry counted all of them */
			if (cause == KRX_TEST || cause == KRX_PCHG || cause == KRX_DEAD || cause == KRX_HTEST) {
				const uint32_t idx = (uint32_t)meta >> 11;
				if (idx + 1 < r->ninsn)
					gi_fix[r->owner & 1] += r->ninsn - idx - 1;
			}
		}
	}
	for (i = hmix(owner ^ meta ^ (cause << 20) ^ (slice_end ? 0x8000000u : 0)) & (TX_N - 1), n = 0; n < 64;
	     n++, i = (i + 1) & (TX_N - 1)) {
		tx_ent *e = &tx[i];
		const uint8_t c = (uint8_t)(cause | (slice_end ? 16 : 0));
		if (e->cnt && e->owner == owner && e->meta == meta && e->cause == c) {
			e->cnt++;
			return;
		}
		if (!e->cnt) {
			e->owner = owner;
			e->meta = meta;
			e->cause = c;
			e->cnt = 1;
			return;
		}
	}
	lost_tx++;
}

/* ---- SCU DSP programs ---- */

#define TD_N 64
typedef struct { uint32_t hash, pc0, nz, calls, steps, turns, loads; uint64_t ticks; } td_ent;
static td_ent td[TD_N];
static int td_cur = -1;
static uint32_t lost_td;

void krprof_dsp(const uint32_t *pram, uint32_t pc0, uint32_t steps_in, uint32_t idle_turns, uint64_t ticks)
{
	td_ent *e;
	if (!win_on)
		return;
	if (kr_dsp_pdirty || td_cur < 0) {
		uint32_t h = 2166136261u, nz = 0, i;
		int k;
		kr_dsp_pdirty = 0;
		for (i = 0; i < 256; i++) {
			h = (h ^ pram[i]) * 16777619u;
			nz += pram[i] != 0;
		}
		td_cur = -1;
		for (k = 0; k < TD_N; k++)
			if (td[k].calls && td[k].hash == h) {
				td_cur = k;
				break;
			}
		if (td_cur < 0)
			for (k = 0; k < TD_N; k++)
				if (!td[k].calls) {
					td_cur = k;
					td[k].hash = h;
					td[k].pc0 = pc0;
					td[k].nz = nz;
					break;
				}
		if (td_cur < 0) {
			lost_td++;
			return;
		}
		td[td_cur].loads++;
	}
	e = &td[td_cur];
	e->calls++;
	e->steps += steps_in > 2 * idle_turns ? steps_in - 2 * idle_turns : 0;
	e->turns += idle_turns;
	e->ticks += ticks;
}

/* ---- window and ledger ---- */

static uint64_t led_acc[KRL_N], led_cnt[KRL_C_N];

void krprof_ledger_fold(int counters)
{
	int i;
	if (!win_on)
		return;
	if (counters)
		for (i = 0; i < KRL_C_N; i++)
			led_cnt[i] += krl_cnt[i];
	else
		for (i = 0; i < KRL_N; i++)
			led_acc[i] += krl_acc[i];
}

void krprof_begin(int hz)
{
	int i;
	memset(tg, 0, sizeof(tg));
	memset(tb, 0, sizeof(tb));
	memset(tc, 0, sizeof(tc));
	memset(tx, 0, sizeof(tx));
	memset(tl, 0, sizeof(tl));
	memset(td, 0, sizeof(td));
	memset(ph, 0, sizeof(ph));
	memset(x_cnt, 0, sizeof(x_cnt));
	memset(disp_cause, 0, sizeof(disp_cause));
	td_cur = -1;
	kr_dsp_pdirty = 1;
	x_unknown = lost_tg = lost_tb = lost_tc = lost_tx = lost_tl = lost_td = 0;
	n_all = n_ctxemu = n_stack = n_foreign = n_gen = n_stub = n_stubx = n_cgen = n_cgen_nosite = n_out = 0;
	n_mark_agree = n_mark_differ = n_unmapped = 0;
	memset(n_who, 0, sizeof(n_who));
	for (i = 0; i < KRL_N; i++)	/* the window starts inside a ledger window: its sums so far do not count */
		led_acc[i] = 0 - krl_acc[i];
	for (i = 0; i < KRL_C_N; i++)
		led_cnt[i] = 0 - krl_cnt[i];
	gi_t0[0] = krprof_gi[0];
	gi_t0[1] = krprof_gi[1];
	gi_fix[0] = gi_fix[1] = 0;
	win_hz = hz;
	win_t0 = krl_now();
	win_on = 1;
}

void krprof_end(void)
{
	if (!win_on)
		return;
	krprof_ledger_fold(0);
	krprof_ledger_fold(1);
	gi_t1[0] = krprof_gi[0];
	gi_t1[1] = krprof_gi[1];
	win_t1 = krl_now();
	win_on = 0;
}

/* ---- dump ---- */

static int tb_total_cmp(const void *x, const void *y)
{
	const tb_ent *a = *(const tb_ent *const *)x, *b = *(const tb_ent *const *)y;
	const uint32_t ta = a->c[TB_GEN] + a->c[TB_STUB] + a->c[TB_CGEN] + a->c[TB_DISP] + a->c[TB_MARK] + a->c[TB_MDISP];
	const uint32_t tbb = b->c[TB_GEN] + b->c[TB_STUB] + b->c[TB_CGEN] + b->c[TB_DISP] + b->c[TB_MARK] + b->c[TB_MDISP];
	return ta < tbb ? 1 : ta > tbb ? -1 : 0;
}

/* krprof_dump: the header, map, ledger and guest-instruction lines */
static void dump_head(FILE *f, const char *label, int frames, double tpm)
{
	int i;
	fprintf(f, "PROF hdr label=%s frames=%d hz=%d wall_ms=%.1f n=%u ctxemu=%u stack=%u foreign=%u gen=%u stub=%u stubx=%u "
		"cgen=%u cgen_nosite=%u out=%u unmapped=%u mark_agree=%u mark_differ=%u who=%u/%u/%u\n",
		label, frames, win_hz, (double)(win_t1 - win_t0) / tpm, n_all, n_ctxemu, n_stack, n_foreign, n_gen, n_stub,
		n_stubx, n_cgen, n_cgen_nosite, n_out, n_unmapped, n_mark_agree, n_mark_differ, n_who[0], n_who[1], n_who[2]);
	fprintf(f, "PROF map base=%08x words=%u stub_words=%u stubs=%u,%u,%u,%u,%u recs=%u resets=%u full=%u lost=%u/%u/%u/%u/%u/%u "
		"x_unknown=%u\n", (unsigned)map_base, (unsigned)map_words, (unsigned)map_stub_words, (unsigned)stubs[0],
		(unsigned)stubs[1], (unsigned)stubs[2], (unsigned)stubs[3], (unsigned)stubs[4], (unsigned)nrec,
		(unsigned)map_resets, (unsigned)map_full, (unsigned)lost_tg, (unsigned)lost_tb, (unsigned)lost_tc,
		(unsigned)lost_tx, (unsigned)lost_tl, (unsigned)lost_td, (unsigned)x_unknown);
	fprintf(f, "PROF led tpm=%.0f", tpm);
	for (i = 0; i < KRL_N; i++)
		fprintf(f, " %s=%.2f", krl_name(i), (double)(int64_t)led_acc[i] / tpm);
	fprintf(f, "\nPROF ledc");
	for (i = 0; i < KRL_C_N; i++)
		fprintf(f, " %s=%llu", krl_cname(i), (unsigned long long)led_cnt[i]);
	fprintf(f, "\n");
	/* guest instructions in the window per CPU (block entries x instructions, minus mid-block exits) */
	fprintf(f, "PROF gi m=%u s=%u fix_m=%u fix_s=%u\n", (unsigned)(gi_t1[0] - gi_t0[0] - gi_fix[0]),
		(unsigned)(gi_t1[1] - gi_t0[1] - gi_fix[1]), (unsigned)gi_fix[0], (unsigned)gi_fix[1]);
}

/* krprof_dump: each sampled block's code from its newest record (words emitted, words outside the shared exit /
   slow-path code (tag != stub), SH-2 instructions): the static expansion ratio, sample-weighted offline */
static void dump_block_sizes(void)
{
	int i;
	if (recs && map_meta)
		for (i = 0; i < (int)nrec; i++) {
			tb_ent *e = tb_find(recs[i].owner);
			uint32_t w, hw = 0;
			if (!e)
				continue;
			for (w = recs[i].org; w < recs[i].end; w++)
				hw += ((map_meta[w] >> 8) & 7) != 0;
			e->words = recs[i].end - recs[i].org;
			e->hwords = hw;
			e->ninsn = recs[i].ninsn;
		}
}

/* krprof_dump: the tables (phases, exits, dispatcher causes, generated code, blocks, C chains, loops, DSP); the
   blocks listed in order[], their number the return value */
static int dump_tables(FILE *f, double tpm, const tb_ent **order)
{
	int i, j, no = 0;
	for (i = 0; i < 64; i++)
		for (j = 0; j < 64; j++)
			if (ph[i][j])
				fprintf(f, "PROF ph %d %d %u\n", i, j, (unsigned)ph[i][j]);
	for (i = 0; i < KRX_N; i++)
		if (x_cnt[i][0] | x_cnt[i][1])
			fprintf(f, "PROF xc %d %u %u\n", i, (unsigned)x_cnt[i][0], (unsigned)x_cnt[i][1]);
	for (i = 0; i < 32; i++)
		if (disp_cause[i])
			fprintf(f, "PROF dc %d %u\n", i, (unsigned)disp_cause[i]);
	for (i = 0; i < TG_N; i++)
		if (tg[i].c[0] | tg[i].c[1] | tg[i].c[2])
			fprintf(f, "PROF g %x %x %u %u %u\n", (unsigned)tg[i].owner, (unsigned)tg[i].meta, (unsigned)tg[i].c[0],
				(unsigned)tg[i].c[1], (unsigned)tg[i].c[2]);
	for (i = 0; i < TB_N; i++)
		if (tb[i].key) {
			fprintf(f, "PROF b %x", (unsigned)(tb[i].key & 0x7FFFFFFFu));
			for (j = 0; j < TB_N_; j++)
				fprintf(f, " %u", (unsigned)tb[i].c[j]);
			fprintf(f, " %u %u %u\n", (unsigned)tb[i].words, (unsigned)tb[i].hwords, (unsigned)tb[i].ninsn);
			order[no++] = &tb[i];
		}
	for (i = 0; i < TC_N; i++)
		if (tc[i].cnt) {
			fprintf(f, "PROF c %x %u", (unsigned)tc[i].ctx, (unsigned)tc[i].cnt);
			for (j = 0; j < TC_A && tc[i].a[j]; j++)
				fprintf(f, " %x", (unsigned)tc[i].a[j]);
			fprintf(f, "\n");
		}
	for (i = 0; i < TX_N; i++)
		if (tx[i].cnt)
			fprintf(f, "PROF x %x %x %u %u\n", (unsigned)tx[i].owner, (unsigned)tx[i].meta, (unsigned)tx[i].cause,
				(unsigned)tx[i].cnt);
	for (i = 0; i < TL_N; i++)
		if (tl[i].key) {
			const tl_ent *e = &tl[i];
			fprintf(f, "PROF l %x %u %x %u %u %llu %u %u", (unsigned)e->key, (unsigned)e->n, (unsigned)e->flags,
				(unsigned)e->wq, (unsigned)e->wsamp,
				(unsigned long long)(((uint64_t)e->wcyc_hi << 32) | e->wcyc_lo), (unsigned)e->eq, (unsigned)e->esamp);
			for (j = 0; j < (int)e->naddr; j++)
				fprintf(f, " %x", (unsigned)e->addr[j]);
			fprintf(f, "\n");
		}
	for (i = 0; i < TD_N; i++)
		if (td[i].calls)
			fprintf(f, "PROF d %08x %x %u %u %.3f %u %u %u\n", (unsigned)td[i].hash, (unsigned)td[i].pc0,
				(unsigned)td[i].nz, (unsigned)td[i].calls, (double)td[i].ticks / tpm, (unsigned)td[i].steps,
				(unsigned)td[i].turns, (unsigned)td[i].loads);
	return no;
}

/* krprof_dump: the SH-2 code of the 80 blocks with the most samples (offline: loop shapes, poll addresses, classes) */
static void dump_code(FILE *f, const tb_ent **order, int no)
{
	char l[300];
	int i, j;
	qsort(order, no, sizeof(order[0]), tb_total_cmp);
	for (i = 0; i < no && i < 80; i++) {
		const uint32_t pc = order[i]->key & 0x7FFFFFFEu;
		int n;
		if ((pc >> 20 & 0x0F0) != 0x060 && (pc >> 20 & 0xFFF) > 0x00F && (pc >> 20 & 0xFF0) != 0x020)
			continue;	/* Work RAM and the BIOS only (reads without side effects) */
		n = snprintf(l, sizeof(l), "PROF code %x", (unsigned)(order[i]->key & 0x7FFFFFFFu));
		for (j = 0; j < 40; j++)
			n += snprintf(l + n, sizeof(l) - n, " %04x", (unsigned)DMAMappedMemoryReadWord(pc + 2 * j));
		fprintf(f, "%s\n", l);
	}
}

/* krprof_dump: the summary lines to the log */
static void dump_lines(const char *label, void (*line)(const char *), double tpm)
{
	char l[300];
	snprintf(l, sizeof(l), "PROF %s n=%u stack=%u foreign=%u gen=%u stub=%u cgen=%u out=%u unmapped=%u mark=%u/%u "
		 "wall_ms=%.0f", label, n_all, n_stack, n_foreign, n_gen, n_stub, n_cgen, n_out, n_unmapped, n_mark_agree,
		 n_mark_differ, (double)(win_t1 - win_t0) / tpm);
	line(l);
	snprintf(l, sizeof(l), "PROF %s exits test=%u/%u pchg=%u dead=%u htest=%u/%u link=%u delay=%u rtstail=%u dyn=%u lasth=%u none=%u/%u",
		 label, (unsigned)x_cnt[KRX_TEST][0], (unsigned)x_cnt[KRX_TEST][1], (unsigned)(x_cnt[KRX_PCHG][0] + x_cnt[KRX_PCHG][1]),
		 (unsigned)(x_cnt[KRX_DEAD][0] + x_cnt[KRX_DEAD][1]), (unsigned)x_cnt[KRX_HTEST][0], (unsigned)x_cnt[KRX_HTEST][1],
		 (unsigned)(x_cnt[KRX_LINK][0] + x_cnt[KRX_LINK][1]), (unsigned)(x_cnt[KRX_DELAY][0] + x_cnt[KRX_DELAY][1]),
		 (unsigned)(x_cnt[KRX_RTSTAIL][0] + x_cnt[KRX_RTSTAIL][1]), (unsigned)(x_cnt[KRX_DYN][0] + x_cnt[KRX_DYN][1]),
		 (unsigned)(x_cnt[KRX_LASTH][0] + x_cnt[KRX_LASTH][1]), (unsigned)x_cnt[KRX_NONE][0], (unsigned)x_cnt[KRX_NONE][1]);
	line(l);
	snprintf(l, sizeof(l), "PROF %s gi m=%u s=%u fix_m=%u fix_s=%u", label, (unsigned)(gi_t1[0] - gi_t0[0] - gi_fix[0]),
		 (unsigned)(gi_t1[1] - gi_t0[1] - gi_fix[1]), (unsigned)gi_fix[0], (unsigned)gi_fix[1]);
	line(l);
}

void krprof_dump(FILE *f, const char *label, int frames, void (*line)(const char *))
{
	static const tb_ent *order[TB_N];
	int no;
	const double tpm = (double)krl_ticks_per_ms();
	if (!f)
		return;
	dump_head(f, label, frames, tpm);
	dump_block_sizes();
	no = dump_tables(f, tpm, order);
	dump_code(f, order, no);
	fprintf(f, "PROF end\n");
	if (line)
		dump_lines(label, line, tpm);
}
