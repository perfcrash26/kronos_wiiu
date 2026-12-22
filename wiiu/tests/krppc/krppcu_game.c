/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* H16, local only (x86, not a case): krppc_unit -g <log> -b <bios> [-r <report>] replays a log of a game (kronos_bench
 * play=w:<file>) on the interpreter, then on the recompiler with the jump cache on and off. The log and the ROM hold data of
 * others: never in the repo. -r: what the interpreter's run read, for the design of F4: registers and poll loops.
 *   SITE  reads by CPU and register (areas of RAM as one line); poll: those made by a poll loop
 *   LOOP  a poll loop: 2 to 8 instructions (the delay slot with them) that end in a branch to the first, no store and no other
 *         branch in them, the read at the same address as the last one at that PC. An episode: no read of that CPU from elsewhere
 *   SEEN  the reads of that loop, how often the value had changed at the end of an episode */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krppcu_play.h"
#include "krppcu_turns.h"
#include "krplay.h"
#include "krppc.h"
#include "krprobe.h"
#include "memory.h"

#if KR_MEASURE
#define NSITE 8192
#define NLOOP 512
#define NREAD 4

typedef struct { u32 key, addr; u8 cpu, size, used; unsigned long long n, poll; } site;
typedef struct { u32 pc, addr, size, now, prev; int have; unsigned long long n, changed; } loop_read;
typedef struct {
	u32 pc;			/* the first instruction */
	u16 word[10];
	int cpu, len;
	loop_read r[NREAD];
	int nread;
	unsigned long long turns, episodes, cycles, same;	/* same: ended with no value changed */
	u32 at;			/* cycles at the last turn */
} loop;
typedef struct { u32 pc, addr; u8 have; loop *l; u16 word; } pcinfo;

static site sites[NSITE];
static loop loops[NLOOP];
static unsigned nloops, sites_lost, loops_lost;
static pcinfo *pcs[2];		/* by PC: High Work RAM, then Low */
static loop *in[2];
static int on;
static unsigned long long total[4];	/* on-chip, device, Work RAM cache-through, Work RAM cached and the rest */

static u16 code(u32 pc)
{
	const u32 p = pc >> 20 & 0x1FF;
	return p >= 0x60 && p < 0x80 ? T2ReadWord(HighWram, pc & 0xFFFFE) : p == 2 ? T2ReadWord(LowWram, pc & 0xFFFFE) : 0;
}

static int is_store(u16 w)
{
	const unsigned h = w >> 12, lo = w & 15;
	return h == 1 || (h == 2 && lo <= 6 && lo != 3) || (h == 0 && lo >= 4 && lo <= 6) || (h == 8 && (w >> 8 & 15) <= 1) ||
	       (h == 0xC && ((w >> 8 & 15) <= 3 || (w >> 8 & 15) >= 13)) ||	/* trapa, and / xor / or.b too */
	       (h == 4 && (w & 0xF) == 2) || (h == 4 && (w & 0xF) == 3) || (w & 0xF0FF) == 0x401B;
}

static int is_branch(u16 w)
{
	const unsigned b = w >> 8;
	return b == 0x89 || b == 0x8B || b == 0x8D || b == 0x8F || w >> 12 == 0xA || w >> 12 == 0xB || (w & 0xF0FF) == 0x400B ||
	       (w & 0xF0FF) == 0x402B || (w & 0xF0DF) == 0x0003 || w == 0x000B || w == 0x002B || w == 0x001B;
}

/* the loop around a read at pc, or NULL */
static loop *find(int cpu, u32 pc)
{
	u32 q;
	int i, n;
	q = code(pc - 2);		/* the read may be in the delay slot of the loop's branch */
	q = (q >> 8 == 0x8D || q >> 8 == 0x8F || q >> 12 == 0xA) ? pc - 2 : pc;
	for (; q < pc + 16; q += 2) {
		const u16 w = code(q);
		const unsigned b = w >> 8;
		const int slot = b == 0x8D || b == 0x8F || w >> 12 == 0xA;
		u32 to;
		loop *l;
		if (!is_branch(w))
			continue;
		if (w >> 12 == 0xA)
			to = q + 4 + 2 * (u32)((s32)((u32)w << 20) >> 20);
		else if (w >> 12 == 8)
			to = q + 4 + 2 * (u32)(s32)(s8)w;
		else
			return NULL;
		n = (int)((s32)(q - to) / 2) + 1 + slot;
		if (to > pc || n < 2 || n > 8)
			return NULL;
		for (i = 0; i < n; i++) {
			const u16 x = code(to + 2 * (u32)i);
			if (is_store(x) || (is_branch(x) && to + 2 * (u32)i != q))
				return NULL;
		}
		for (l = loops; l < loops + nloops; l++)
			if (l->cpu == cpu && l->pc == to && l->len == n) {
				for (i = 0; i < n && l->word[i] == code(to + 2 * (u32)i); i++)
					;
				if (i == n)
					return l;
			}
		if (nloops == NLOOP) {
			loops_lost++;
			return NULL;
		}
		l = &loops[nloops++];
		l->pc = to;
		l->cpu = cpu;
		l->len = n;
		for (i = 0; i < n; i++)
			l->word[i] = code(to + 2 * (u32)i);
		return l;
	}
	return NULL;
}

static void leave(int cpu)
{
	loop *const l = in[cpu];
	int i, ch = 0;
	if (!l)
		return;
	for (i = 0; i < l->nread; i++) {
		if (l->r[i].have == 2 && l->r[i].now != l->r[i].prev) {
			l->r[i].changed++;
			ch = 1;
		}
		l->r[i].have = 0;
	}
	l->same += !ch;
	in[cpu] = NULL;
}

/* registers one by one, RAM and data ports as areas (the address with the low bits 0 and the area's bits kept) */
static u32 canon(u32 a, int *area)
{
	static const struct { u32 lo, hi; } ram[] = {
		{ 0x00180000, 0x00190000 }, { 0x05A00000, 0x05B00000 }, { 0x05C00000, 0x05C80000 }, { 0x05C80000, 0x05D00000 },
		{ 0x05E00000, 0x05F00000 }, { 0x05F00000, 0x05F01000 }, { 0x02000000, 0x04000000 }, { 0x04000000, 0x05000000 },
		{ 0x05B00000, 0x05B00400 }, { 0x05B00600, 0x05B01000 }, { 0x05000000, 0x05800000 } };
	unsigned i;
	*area = 0;
	if (a >= 0xFFFFFE00)
		return a;
	a &= 0x1FFFFFFF;
	for (i = 0; i < sizeof(ram) / sizeof(ram[0]); i++)
		if (a >= ram[i].lo && a < ram[i].hi) {
			*area = 1;
			return ram[i].lo;
		}
	return a;
}

static void count(int cpu, u32 addr, int size, int poll)
{
	int area;
	const u32 a = canon(addr, &area), key = a ^ (u32)cpu << 30 ^ (u32)size << 27;
	u32 h = key * 2654435761u >> 19, i;
	for (i = 0; i < NSITE; i++, h++) {
		site *const s = &sites[h % NSITE];
		if (s->used && (s->addr != a || s->cpu != cpu || s->size != size))
			continue;
		s->used = (u8)(1 + area);
		s->addr = a;
		s->cpu = (u8)cpu;
		s->size = (u8)size;
		s->n++;
		s->poll += (unsigned)poll;
		return;
	}
	sites_lost++;
}

/* the value a read of Work RAM or of the timer's flags is about to return (a device: krppcu_play_value tells it) */
static int peek(const SH2_struct *sh, u32 a, int size, u32 *v)
{
	const u32 p = a >> 20 & 0x1FF;
	u8 *const m = p >= 0x60 && p < 0x80 ? HighWram : p == 2 ? LowWram : NULL;
	if (a == 0xFFFFFE11 && size == 1) {
		*v = sh->onchip.FTCSR;
		return 1;
	}
	if (a >= 0xE0000000 || !m)
		return 0;
	*v = size == 1 ? T2ReadByte(m, a & 0xFFFFF) : size == 2 ? T2ReadWord(m, a & 0xFFFFE) : T2ReadLong(m, a & 0xFFFFC);
	return 1;
}

static loop_read *waits;	/* the device read whose value comes next */

static void value(loop_read *r, u32 v)
{
	r->prev = r->now;
	r->now = v;
	r->have = r->have ? 2 : 1;
}

static void device_value(int write, uint32_t v)
{
	if (waits && !write)
		value(waits, v);
	waits = NULL;
}

static void seen(SH2_struct *sh, u32 addr, int size)
{
	const int cpu = sh->isslave ? 1 : 0, p = (int)(addr >> 20 & 0x1FF);
	const int wram = addr < 0xE0000000u && ((p >= 0x60 && p < 0x80) || p == 2);
	const int kind = addr >= 0xFFFFFE00 ? 0 : wram ? (addr >> 29 == 1 ? 2 : 3) : addr >> 29 > 1 && addr >> 29 != 4 ? 3 : 1;
	/* regs.PC is the target's already in the delay slot of a taken branch */
	const u32 pc = sh->isDelayed ? sh->isDelayed : sh->regs.PC, pp = pc >> 20 & 0x1FF;
	const u32 idx = (pc & 0xFFFFE) >> 1 | (pp == 2 ? 0x80000u : 0);
	pcinfo *pi;
	loop *l = NULL;
	int i;
	u32 v;

	waits = NULL;
	if (size == 2 && addr == pc)	/* the fetch of a delay slot, or of the word at PC when an interrupt is told */
		return;
	total[kind]++;
	if ((pp >= 0x60 && pp < 0x80) || pp == 2) {
		pi = &pcs[cpu][idx];
		if (!pi->have || pi->pc != pc || pi->word != code(pc)) {
			memset(pi, 0, sizeof(*pi));
			pi->pc = pc;
			pi->word = code(pc);
			pi->l = find(cpu, pc);
			pi->have = 1;
		} else if (pi->l && pi->addr == addr) {	/* (the first read of all is not counted) */
			l = pi->l;
			for (i = 0; i < l->len && l->word[i] == code(l->pc + 2 * (u32)i); i++)
				;
			if (i < l->len)
				l = pi->l = find(cpu, pc);
		}
		pi->addr = addr;
	}
	if (kind < 2)
		count(cpu, addr, size, l != NULL);
	if (l != in[cpu]) {
		leave(cpu);
		if (l)
			l->episodes++;
		in[cpu] = l;
		if (l)
			l->at = sh->cycles;
	}
	if (!l)
		return;
	for (i = 0; i < l->nread && l->r[i].pc != pc; i++)
		;
	if (i == l->nread) {
		if (i == NREAD)
			return;
		l->nread++;
		l->r[i].pc = pc;
	}
	if (l->r[i].addr != addr)
		l->r[i].have = 0;
	l->r[i].addr = addr;
	l->r[i].size = (u32)size;
	l->r[i].n++;
	if (i == 0) {
		l->turns++;
		if (sh->cycles > l->at)		/* (0 again each frame) */
			l->cycles += sh->cycles - l->at;
		l->at = sh->cycles;
	}
	if (peek(sh, addr, size, &v))
		value(&l->r[i], v);
	else if (kind == 1)
		waits = &l->r[i];
}

static int turns_on;

void __real_krp_mem(const void *ctx, uint32_t addr, int size, int write);
void __wrap_krp_mem(const void *ctx, uint32_t addr, int size, int write)
{
	if (turns_on) {
		if (ctx && !write)
			krt_read(((const SH2_struct *)ctx)->isslave ? 1 : 0, addr);
	} else if (!on)
		__real_krp_mem(ctx, addr, size, write);
	else if (ctx && !write)
		seen((SH2_struct *)ctx, addr, size);
}

/* ---- F4L: the turns of short loops (krppcu_turns.h), on the recompiler with no links and no jump cache ---- */
static int raised[2];	/* the source of the interrupt raised last (sh2core.c: one is pending at a time) */

static uint16_t any_code(uint32_t pc)
{
	return (pc >> 20 & 0x1FF) == 0 ? T2ReadWord(BiosRom, pc & 0x7FFFE) : code(pc);
}

static void turn_entry(const SH2_struct *sh, uint32_t pc, int n)
{
	krt_state s;
	int i;
	for (i = 0; i < 16; i++)
		s.r[i] = sh->regs.R[i];
	s.r[16] = sh->regs.SR.all;
	s.r[17] = sh->regs.GBR;
	s.r[18] = sh->regs.MACH;
	s.r[19] = sh->regs.MACL;
	s.r[20] = sh->regs.PR;
	s.cycles = sh->cycles;
	s.ftcsr = sh->onchip.FTCSR;
	krt_entry(sh->isslave ? 1 : 0, pc, n, &s);
}

static void turn_slice(SH2_struct *sh, int begin)
{
	krt_slice(sh->isslave ? 1 : 0, begin, sh->cycles);
}

void __real_krp_dispatch(const void *p, uint32_t pc, int n);
void __wrap_krp_dispatch(const void *p, uint32_t pc, int n)
{
	if (turns_on)
		turn_entry(p, pc, n);
	else
		__real_krp_dispatch(p, pc, n);
}

void __real_krp_enter(const void *p, uint32_t pc, int n, int loopcls, uint32_t c0);
void __wrap_krp_enter(const void *p, uint32_t pc, int n, int loopcls, uint32_t c0)
{
	if (turns_on)
		turn_entry(p, pc, n);
	else
		__real_krp_enter(p, pc, n, loopcls, c0);
}

/* loopcls -1: a call of the interpreter's table at pc (a hook, or no block), after it ran: an entry of one instruction */
void __real_krp_block(const void *p, uint32_t pc, int n, int loopcls, uint32_t c0, uint32_t c1);
void __wrap_krp_block(const void *p, uint32_t pc, int n, int loopcls, uint32_t c0, uint32_t c1)
{
	if (!turns_on)
		__real_krp_block(p, pc, n, loopcls, c0, c1);
	else if (loopcls == -1)
		turn_entry(p, pc, 1);
}

void __real_krp_int_raise(const void *p, int src);
void __wrap_krp_int_raise(const void *p, int src)
{
	if (turns_on)
		raised[((const SH2_struct *)p)->isslave ? 1 : 0] = src;
	else
		__real_krp_int_raise(p, src);
}

/* the timer's compare match A (7) and overflow (8) come at cycles the closed form can compute; input capture (6) comes
   from the other CPU's store */
void __real_krp_int_take(const void *p);
void __wrap_krp_int_take(const void *p)
{
	const int c = ((const SH2_struct *)p)->isslave ? 1 : 0;
	if (turns_on)
		krt_int(c, raised[c] == 7 || raised[c] == 8);
	else
		__real_krp_int_take(p);
}

extern int krppcu_nolink __attribute__((weak));

static int by_count(const void *a, const void *b)
{
	const site *const x = a, *const y = b;
	return x->n < y->n ? 1 : x->n > y->n ? -1 : 0;
}

static int by_turns(const void *a, const void *b)
{
	const loop *const x = a, *const y = b;
	return x->turns < y->turns ? 1 : x->turns > y->turns ? -1 : 0;
}

static int report(const char *path, unsigned frames)
{
	static const char *const kind[4] = { "onchip", "device", "wram_through", "wram_cached_and_rest" };
	FILE *const f = fopen(path, "w");
	const double fr = frames ? frames : 1;
	unsigned i, k;
	if (!f)
		return 1;
	leave(0);
	leave(1);
	qsort(sites, NSITE, sizeof(sites[0]), by_count);
	qsort(loops, nloops, sizeof(loops[0]), by_turns);
	fprintf(f, "frames=%u sites_lost=%u loops_lost=%u (all counts per frame)\n", frames, sites_lost, loops_lost);
	for (i = 0; i < 4; i++)
		fprintf(f, "TOTAL %s %.1f\n", kind[i], (double)total[i] / fr);
	for (i = 0; i < NSITE && sites[i].n; i++)
		fprintf(f, "SITE cpu%d %08x%s .%d reads=%.2f poll=%.2f\n", sites[i].cpu, (unsigned)sites[i].addr,
			sites[i].used == 2 ? "+" : "", sites[i].size, (double)sites[i].n / fr, (double)sites[i].poll / fr);
	for (i = 0; i < nloops && loops[i].turns; i++) {
		const loop *const l = &loops[i];
		fprintf(f, "LOOP cpu%d %08x len=%d turns=%.2f episodes=%.3f cycles=%.0f ended_unchanged=%.3f words=", l->cpu,
			(unsigned)l->pc, l->len, (double)l->turns / fr, (double)l->episodes / fr, (double)l->cycles / fr, (double)l->same / fr);
		for (k = 0; k < (unsigned)l->len; k++)
			fprintf(f, "%04x%s", l->word[k], k + 1 < (unsigned)l->len ? " " : "\n");
		for (k = 0; k < (unsigned)l->nread; k++)
			fprintf(f, "  SEEN %08x %08x .%u reads=%.2f ended_by_a_change=%.3f\n", (unsigned)l->r[k].pc, (unsigned)l->r[k].addr,
				(unsigned)l->r[k].size, (double)l->r[k].n / fr, (double)l->r[k].changed / fr);
	}
	return fclose(f) != 0;
}

static uint8_t *load(const char *path, uint32_t *n)
{
	FILE *const f = fopen(path, "rb");
	uint8_t *p = NULL;
	long len;
	if (!f)
		return NULL;
	if (!fseek(f, 0, SEEK_END) && (len = ftell(f)) > 0 && len < 0x7FFFFFFF && !fseek(f, 0, SEEK_SET) && (p = malloc((size_t)len))) {
		*n = (uint32_t)len;
		if (fread(p, 1, (size_t)len, f) != (size_t)len) {
			free(p);
			p = NULL;
		}
	}
	fclose(f);
	return p;
}

int krppcu_game(const char *log, const char *bios, const char *rep)
{
	static const char *const name[3] = { "interpreter", "jit_jc=1", "jit_jc=0" };
	krppcu_play_stats st;
	uint32_t n = 0, nb = 0, i;
	uint8_t *const b = load(bios, &nb), *const p = load(log, &n);
	/* the runs: the interpreter, then the recompiler with the jump cache and without, at f4l=0 and (F4L) f4l=1 */
	static const struct { int v, f4l; } runs[5] = { { 0, -1 }, { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } };
	const int key = krppcu_f4l, old = krppcu_f4l_set(0);
	char d[200];
	int k, bad = 0;

	if (!p || !b || nb != 0x80000 || krppcu_env_init() != 0) {
		printf("krppcu: no log, or no ROM of 512 KB\n");
		return 1;
	}
	if (key == 1 && !krppcu_f4l_have()) {
		printf("krppcu: f4l=1: no F4L yet (krppc_poll_loops is not in the code)\n");
		return 2;
	}
	if (key < 0 && !krppcu_f4l_have())
		printf("krppcu: f4l=1 runs: no F4L yet (krppc_poll_loops is not in the code)\n");
	for (k = 0; k < 5; k++) {
		const int v = runs[k].v, f4l = runs[k].f4l;
		u64 closed = 0;
		u32 sk[2] = { 0, 0 };
		int r;
		if ((f4l == 1 && (key == 0 || !krppcu_f4l_have())) || (f4l == 0 && key == 1))
			continue;
		krppcu_f4l_set(f4l == 1);
		krppcu_env_reset();
		for (i = 0; i < nb; i++)
			T2WriteByte(BiosRom, i, b[i]);
		krppc_jump_cache = v == 1;
		snprintf(krppcu_where, sizeof(krppcu_where), "game %s", name[v]);
		if (v == 0 && rep) {
			for (i = 0; i < 2; i++)
				pcs[i] = calloc(0x100000, sizeof(pcinfo));
			on = krp_on = pcs[0] && pcs[1];
			krppcu_play_value = device_value;
		}
		if (v == 2 && f4l == 0 && rep && &krppcu_nolink && krppcu_nolink) {
			krt_reset();
			krt_set_code(any_code);
			turns_on = krp_on = 1;
			if (getenv("KRT_DEBUG"))
				krt_debug = atoi(getenv("KRT_DEBUG"));
			krppcu_play_slice = turn_slice;
		}
		closed = krppcu_f4l_closed();
		if (krppc_poll_sum) {
			sk[0] = krppc_poll_sum[0];
			sk[1] = krppc_poll_sum[1];
		}
		r = krppcu_play(p, n, v ? KRPPCU_JIT : KRPPCU_INTERP, &st, d, sizeof(d));
		closed = krppcu_f4l_closed() - closed;
		if (krppc_poll_sum) {
			sk[0] = krppc_poll_sum[0] - sk[0];
			sk[1] = krppc_poll_sum[1] - sk[1];
		}
		if (!r && f4l == 1 && !closed)	/* a note: a game may have no poll loop F4L takes (MSHvSF); the cases F4Lb-F4Lf fail on none */
			snprintf(d, sizeof(d), "f4l=1_no_closed_form");
		if (on) {
			on = krp_on = 0;
			krppcu_play_value = NULL;
			r |= report(rep, st.frames + 1);
		}
		if (turns_on) {
			char tp[512];
			FILE *f;
			turns_on = krp_on = 0;
			krppcu_play_slice = NULL;
			krt_end();
			snprintf(tp, sizeof(tp), "%s.turns", rep);
			if (!(f = fopen(tp, "w")))
				r = 1;
			else {
				fprintf(f, "frames=%u links=%u (all counts per frame; the recompiler, no links, no jump cache)\n",
					(unsigned)st.frames + 1, (unsigned)krppc_stats[KRPPC_ST_LINKS]);
				krt_report(f, st.frames + 1);
				r |= fclose(f) != 0;
			}
		}
		bad |= r;
		printf("KRGAME core=%s f4l=%d closed_forms=%llu skipped_turns=%u skipped_cycles=%u result=%s bytes=%u frames=%u slices=%u reads=%u writes=%u ints=%u ram_bytes=%u hashes=%u compiled=%u %s\n",
		       name[v], f4l < 0 ? 0 : f4l, (unsigned long long)closed, (unsigned)sk[0], (unsigned)sk[1], r ? "DIFF" : "same", (unsigned)n, (unsigned)st.frames + 1, (unsigned)st.slices, (unsigned)st.reads,
		       (unsigned)st.writes, (unsigned)st.ints, (unsigned)st.ram, (unsigned)st.hashes, (unsigned)krppc_stats[KRPPC_ST_COMPILED], d);
		fflush(stdout);
	}
	krppcu_f4l_set(old);
	free(p);
	free(b);
	return bad;
}
#else
int krppcu_game(const char *log, const char *bios, const char *rep)
{
	(void)log; (void)bios; (void)rep;
	printf("krppcu: built without the measurement\n");
	return 1;
}
#endif
