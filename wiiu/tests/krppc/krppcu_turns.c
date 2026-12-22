/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F4L measurement: the turns of short loops a closed form could skip (krppcu_turns.h). */
#include <stdlib.h>
#include <string.h>
#include "krppcu_turns.h"

#define NLOOPS 8192
#define HIST 8
#define MAXP 4
#define MAXINSN 16

typedef struct { uint32_t pc; int n; } ent;

typedef struct {
	ent h[HIST];		/* h[0] the newest entry */
	unsigned nh;
	krt_loop *l;		/* the loop it is in, or NULL */
	int have;		/* a head was seen in this run: prev valid */
	krt_state prev;		/* the state at the run's last head */
	int dvalid;		/* the first completed turn's change is known */
	uint32_t d[KRT_NREG], dmask, cpt;	/* the first completed turn: added to each register, which changed, cycles */
	unsigned long long k;	/* completed turns like the first */
	unsigned rflags;	/* reads in C since the run began */
	int int_any, int_frt;	/* an interrupt taken since the last head */
	uint32_t slice_c0;
	int in_slice;
	unsigned long long cycles;
} cpu_st;

static krt_loop loops[NLOOPS];
static unsigned nloops;
static cpu_st cpus[2];
static krt_code_fn code;
int krt_debug;

void krt_reset(void)
{
	memset(loops, 0, sizeof(loops));
	memset(cpus, 0, sizeof(cpus));
	nloops = 0;
}

void krt_set_code(krt_code_fn f) { code = f; }

static int is_store(uint16_t w)
{
	const unsigned h = w >> 12, lo = w & 15;
	return h == 1 || (h == 2 && lo <= 6 && lo != 3) || (h == 0 && lo >= 4 && lo <= 6) || (h == 8 && (w >> 8 & 15) <= 1) ||
	       (h == 0xC && ((w >> 8 & 15) <= 3 || (w >> 8 & 15) >= 13)) ||	/* gbr stores, trapa, and / xor / or.b / tst.b */
	       (h == 4 && (lo == 2 || lo == 3)) || (w & 0xF0FF) == 0x401B;	/* sts.l / stc.l, tas.b */
}

/* SR written, rte, sleep: not a candidate either */
static int is_sr_or_special(uint16_t w)
{
	return (w & 0xF0FF) == 0x400E || (w & 0xF0FF) == 0x4007 || w == 0x002B || w == 0x001B;
}

static krt_loop *get_loop(int cpu, const ent *e, int p)
{
	uint32_t pcs[MAXP], ns[MAXP], head = 0xFFFFFFFFu;
	int i, j, insns = 0;
	krt_loop *l;

	for (i = 0; i < p; i++) {	/* sorted by address */
		uint32_t pc = e[i].pc, n = (uint32_t)e[i].n;
		for (j = i; j > 0 && pcs[j - 1] > pc; j--) {
			pcs[j] = pcs[j - 1];
			ns[j] = ns[j - 1];
		}
		pcs[j] = pc;
		ns[j] = n;
		insns += e[i].n;
		if (pc < head)
			head = pc;
	}
	for (l = loops; l < loops + nloops; l++)
		if (l->cpu == cpu && l->head == head && l->nblk == p && !memcmp(l->pc, pcs, sizeof(uint32_t) * (unsigned)p) &&
		    !memcmp(l->n, ns, sizeof(uint32_t) * (unsigned)p))
			return l;
	if (nloops == NLOOPS)
		return NULL;
	l = &loops[nloops++];
	l->cpu = cpu;
	l->head = head;
	l->nblk = p;
	l->insns = insns;
	memcpy(l->pc, pcs, sizeof(uint32_t) * (unsigned)p);
	memcpy(l->n, ns, sizeof(uint32_t) * (unsigned)p);
	for (i = 0; i < p && code; i++)
		for (j = 0; j < (int)ns[i]; j++) {
			const uint16_t w = code(pcs[i] + 2 * (uint32_t)j);
			if (is_store(w) || is_sr_or_special(w))
				l->flags |= KRT_F_STORE;
		}
	return l;
}

/* the run of c ends: in the slice (left, or changed) or with it; s: the state now (NULL at a slice's end) */
static void close_run(cpu_st *c, int why, const krt_state *s)
{
	krt_loop *const l = c->l;
	unsigned long long skip = 0;

	if (!l || !c->have) {
		c->have = 0;
		return;
	}
	if (why < 0)
		why = c->int_any ? (c->int_frt ? KRT_E_INT_FRT : KRT_E_INT_OTHER) : s && s->ftcsr != c->prev.ftcsr ? KRT_E_FRT : KRT_E_OTHER;
	if (krt_debug > 0 && why == KRT_E_OTHER && c->k >= 1 && s) {
		uint32_t m = 0;
		int i;
		for (i = 0; i < KRT_NREG; i++)
			m |= (s->r[i] != c->prev.r[i]) << i;
		krt_debug--;
		fprintf(stderr, "KRTDBG cpu%d head=%08x k=%llu cpt=%u at=%08x+%d cyc=%u->%u ftcsr=%02x->%02x changed=%05x r0=%08x->%08x r1=%08x->%08x\n",
			l->cpu, (unsigned)l->head, c->k, (unsigned)c->cpt, (unsigned)c->h[0].pc, c->h[0].n, (unsigned)c->prev.cycles, (unsigned)s->cycles,
			(unsigned)c->prev.ftcsr, (unsigned)s->ftcsr, (unsigned)m, (unsigned)c->prev.r[0], (unsigned)s->r[0],
			(unsigned)c->prev.r[1], (unsigned)s->r[1]);
	}
	l->runs++;
	l->end_runs[why]++;
	l->end_turns[why] += c->k;
	l->steady += c->k;
	l->flags |= c->rflags;
	if ((why == KRT_E_OTHER || why == KRT_E_INT_OTHER) && c->k >= 1)
		l->unsafe++;	/* a closed form taken after the first turn would have run past it */
	if (c->k >= 2 && why != KRT_E_OTHER && why != KRT_E_INT_OTHER && !(l->flags & (KRT_F_STORE | KRT_F_DEVICE)))
		skip = c->k - 1;
	l->skip += skip;
	l->skip_cycles += skip * c->cpt;
	c->have = 0;
	c->dvalid = 0;
	c->k = 0;
	c->rflags = 0;
}

static void head_turn(cpu_st *c, const krt_state *s)
{
	krt_loop *const l = c->l;
	uint32_t d[KRT_NREG], mask = 0, cpt;
	int i, same = 1;

	l->turns++;
	if (!c->have) {
		c->have = 1;
		c->prev = *s;
		c->dvalid = 0;
		c->k = 0;
		c->int_any = c->int_frt = 0;
		return;
	}
	cpt = s->cycles - c->prev.cycles;
	l->cycles += cpt;
	for (i = 0; i < KRT_NREG; i++) {
		d[i] = s->r[i] - c->prev.r[i];
		if (d[i])
			mask |= 1u << i;
	}
	if (c->int_any)
		same = 0;
	else if (!c->dvalid) {
		memcpy(c->d, d, sizeof(d));
		c->dmask = mask;
		c->cpt = cpt;
		c->dvalid = 1;
	} else if (mask != c->dmask || cpt != c->cpt || memcmp(d, c->d, sizeof(d)))
		same = 0;
	/* SR may only change in T (the same each turn when the loop goes on) */
	if (same && (mask & 1u << 16))
		same = 0;
	if (!same) {
		close_run(c, c->k == 1 && !c->int_any && mask == c->dmask && !memcmp(d, c->d, sizeof(d)) ? KRT_E_CYCLES : -1, s);
		c->have = 1;	/* this head starts the next run */
		c->prev = *s;
		c->int_any = c->int_frt = 0;
		return;
	}
	c->k++;
	l->cpt = c->cpt;
	l->delta_mask = c->dmask;
	c->prev = *s;
	c->int_any = c->int_frt = 0;
}

void krt_entry(int cpu, uint32_t pc, int n, const krt_state *s)
{
	cpu_st *const c = &cpus[cpu & 1];
	int p, i, insns, found = 0;

	memmove(&c->h[1], &c->h[0], sizeof(ent) * (HIST - 1));
	c->h[0].pc = pc;
	c->h[0].n = n;
	if (c->nh < HIST)
		c->nh++;
	for (p = 1; p <= MAXP && p < (int)c->nh; p++) {
		if (c->h[p].pc != pc)
			continue;
		for (insns = 0, i = 0; i < p; i++)
			insns += c->h[i].n;
		found = insns <= MAXINSN;
		break;	/* the smallest period only: a block twice in it is no loop of this kind */
	}
	if (found) {
		uint32_t head = pc;
		for (i = 1; i < p; i++)
			if (c->h[i].pc < head)
				head = c->h[i].pc;
		if (c->l && c->l->head == head && c->l->nblk == p) {
			if (pc == head)
				head_turn(c, s);
			return;
		}
		close_run(c, -1, s);
		c->l = get_loop(cpu & 1, c->h, p);
		c->have = 0;
		c->rflags = 0;
		if (c->l && pc == head)
			head_turn(c, s);
		return;
	}
	if (c->l) {
		/* still inside: the loop's blocks in its order are what the period test needs; another block ends it */
		for (i = 0; i < c->l->nblk; i++)
			if (c->l->pc[i] == pc && c->l->n[i] == (uint32_t)n)
				return;
		close_run(c, -1, s);
		c->l = NULL;
	}
}

void krt_slice(int cpu, int begin, uint32_t cycles)
{
	cpu_st *const c = &cpus[cpu & 1];
	if (begin) {
		c->slice_c0 = cycles;
		c->in_slice = 1;
		c->int_any = c->int_frt = 0;
		return;
	}
	if (c->in_slice)
		c->cycles += cycles - c->slice_c0;
	c->in_slice = 0;
	close_run(c, KRT_E_SLICE, NULL);
}

void krt_int(int cpu, int frt)
{
	cpu_st *const c = &cpus[cpu & 1];
	c->int_any = 1;
	c->int_frt |= frt;
}

void krt_read(int cpu, uint32_t addr)
{
	cpu_st *const c = &cpus[cpu & 1];
	uint32_t a;
	if (!c->l)
		return;
	if (addr >= 0xFFFFFE00u) {
		if (addr < 0xFFFFFE10u || addr > 0xFFFFFE19u)
			c->rflags |= KRT_F_ONCHIP;	/* the timer's: foreseen by the closed form */
		return;
	}
	a = addr & 0x1FFFFFFFu;
	if (a < 0x00100000u || (a >= 0x00200000u && a < 0x00300000u) || (a >= 0x06000000u && a < 0x08000000u))
		return;		/* ROM, Work RAM */
	c->rflags |= KRT_F_DEVICE;
}

void krt_end(void)
{
	int i;
	for (i = 0; i < 2; i++)
		close_run(&cpus[i], KRT_E_SLICE, NULL);
}

static int by_turns(const void *a, const void *b)
{
	const krt_loop *const x = a, *const y = b;
	return x->cycles < y->cycles ? 1 : x->cycles > y->cycles ? -1 : 0;
}

unsigned krt_nloops(void)
{
	qsort(loops, nloops, sizeof(loops[0]), by_turns);
	return nloops;
}

const krt_loop *krt_loop_at(unsigned i) { return i < nloops ? &loops[i] : NULL; }

unsigned long long krt_cycles(int cpu) { return cpus[cpu & 1].cycles; }

void krt_report(FILE *f, double fr)
{
	static const char *const why[KRT_E_N] = { "slice", "frt", "int_frt", "int_other", "other", "cycles" };
	unsigned i, k, n = krt_nloops();
	unsigned long long sk[2] = { 0, 0 }, lc[2] = { 0, 0 };
	for (i = 0; i < n; i++) {
		sk[loops[i].cpu] += loops[i].skip_cycles;
		lc[loops[i].cpu] += loops[i].cycles;
	}
	for (i = 0; i < 2; i++)
		fprintf(f, "TCPU cpu%u cycles=%.0f in_loops=%.0f skippable_cycles=%.0f\n", i, (double)krt_cycles((int)i) / fr,
			(double)lc[i] / fr, (double)sk[i] / fr);
	for (i = 0; i < n; i++) {
		const krt_loop *const l = &loops[i];
		if ((double)l->cycles / fr < 100)
			break;
		fprintf(f, "TLOOP cpu%d %08x blocks=%d insns=%d flags=%s%s%s turns=%.1f runs=%.1f steady=%.1f skip=%.1f skip_cycles=%.0f "
			"cycles=%.0f cpt=%u counters=%05x unsafe=%.1f", l->cpu, (unsigned)l->head, l->nblk, l->insns,
			l->flags & KRT_F_STORE ? "store" : "", l->flags & KRT_F_DEVICE ? "device" : "", l->flags & KRT_F_ONCHIP ? "onchip" : "",
			(double)l->turns / fr, (double)l->runs / fr, (double)l->steady / fr, (double)l->skip / fr, (double)l->skip_cycles / fr,
			(double)l->cycles / fr, (unsigned)l->cpt, (unsigned)l->delta_mask, (double)l->unsafe / fr);
		for (k = 0; k < KRT_E_N; k++)
			fprintf(f, " end_%s=%.1f/%.1f", why[k], (double)l->end_runs[k] / fr, (double)l->end_turns[k] / fr);
		fprintf(f, " at=");
		for (k = 0; k < (unsigned)l->nblk; k++)
			fprintf(f, "%08x+%u%s", (unsigned)l->pc[k], (unsigned)l->n[k], k + 1 < (unsigned)l->nblk ? "," : "");
		fprintf(f, " words=");
		for (k = 0; code && k < (unsigned)l->nblk; k++) {
			unsigned w;
			for (w = 0; w < l->n[k]; w++)
				fprintf(f, "%04x%s", code(l->pc[k] + 2 * w), w + 1 < l->n[k] ? " " : "");
			fprintf(f, "%s", k + 1 < (unsigned)l->nblk ? "|" : "");
		}
		fprintf(f, "\n");
	}
}
