/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F5 measurement: why a block is compiled. See krwhy.h. No core headers: the unit suite links this file alone. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "krwhy.h"

#if defined(KR_MEASURE) && KR_MEASURE
int krwhy_on;
int krwhy_src = KRW_W_NOTIFY;
uint32_t krwhy_wpc;
#endif

static uint8_t *st[2][3];	/* per entry: was it in a compiled block, and what removed that */
static uint8_t *sc[2][3];	/* per entry: was a compiled block started there, and what removed it */
static uint32_t nent[3];
static int frame, from_frame;
static uint32_t n_comp[KRWC_SPLIT + KRW_N], n_disc[KRW_N], n_same_last[KRWC_SPLIT + KRW_N], n_same_any[KRWC_SPLIT + KRW_N];
static uint32_t flush_gen, n_rev, first_cc;

#define TOP_BITS 16
typedef struct {
	uint32_t key;		/* pc | cpu, 0: free */
	uint32_t compiles, last_class;
	uint32_t by_class[KRW_N];	/* compiles by the cause (split or not) */
	krwhy_write w;		/* the last write that removed it */
	uint32_t w_at;		/* its block's first address (pc) then */
	int has_w;
	uint32_t hash[KRWHY_KEEP], gen[KRWHY_KEEP];	/* its last compiles (newest first), at which flush generation */
	int nh;
} top_rec;
static top_rec *top;

static const char *const names[KRW_N] = {
	"first", "live", "w_cpu0", "w_cpu1", "w_dma", "w_notify", "h_int", "h_retset", "h_retclr",
	"mirror", "evict", "disc_other", "f_pool", "f_cc", "f_other", "f_ext"
};

const char *krwhy_name(int c)
{
	return c >= 0 && c < KRW_N ? names[c] : "?";
}

void krwhy_free(void)
{
	int c, a;
	for (c = 0; c < 2; c++)
		for (a = 0; a < 3; a++) {
			free(st[c][a]);
			free(sc[c][a]);
			st[c][a] = sc[c][a] = NULL;
		}
	free(top);
	top = NULL;
}

int krwhy_init(const uint32_t entries[3], int from)
{
	int c, a;
	krwhy_free();
	for (a = 0; a < 3; a++)
		nent[a] = entries[a];
	for (c = 0; c < 2; c++)
		for (a = 0; a < 3; a++)
			if (!(st[c][a] = (uint8_t *)calloc(nent[a], 1)) || !(sc[c][a] = (uint8_t *)calloc(nent[a], 1)))
				return -1;
	if (!(top = (top_rec *)calloc(1u << TOP_BITS, sizeof(top_rec))))
		return -1;
	frame = 0;
	from_frame = from;
	memset(n_comp, 0, sizeof(n_comp));
	memset(n_disc, 0, sizeof(n_disc));
	memset(n_same_last, 0, sizeof(n_same_last));
	memset(n_same_any, 0, sizeof(n_same_any));
	flush_gen = 0;
	n_rev = 0;
	first_cc = 0;
	return 0;
}

void krwhy_frame(void)
{
	frame++;
}

uint32_t krwhy_frames(void)
{
	return frame >= from_frame ? (uint32_t)(frame - from_frame) : 0;
}

static int counting(void)
{
	return frame >= from_frame;
}

static top_rec *top_of(int cpu, uint32_t pc)
{
	const uint32_t key = (pc & ~1u) | (uint32_t)(cpu & 1) | 0x80000000u;	/* never 0 */
	uint32_t h = (key * 2654435761u) >> (32 - TOP_BITS), i;
	if (!top)
		return NULL;
	for (i = 0; i < 64; i++, h = (h + 1) & ((1u << TOP_BITS) - 1)) {
		if (top[h].key == key)
			return &top[h];
		if (!top[h].key) {
			top[h].key = key;
			return &top[h];
		}
	}
	return NULL;	/* the table is full there: not counted per block */
}

static int span(int cpu, int area, uint32_t *idx, uint32_t *end)
{
	if (cpu < 0 || cpu > 1 || area < 0 || area > 2 || !st[cpu][area])
		return 0;
	if (*end > nent[area])
		*end = nent[area];
	return *idx < *end;
}

void krwhy_discarded(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc, int cause, const krwhy_write *w)
{
	uint32_t i;
	if (cause <= KRW_LIVE || cause >= KRW_N || !span(cpu, area, &idx, &end))
		return;
	for (i = idx; i < end; i++)
		st[cpu][area][i] = (uint8_t)cause;
	sc[cpu][area][idx] = (uint8_t)cause;
	if (counting()) {
		top_rec *t;
		n_disc[cause]++;
		if (w && (t = top_of(cpu, pc)) != NULL) {
			t->w = *w;
			t->w_at = pc;
			t->has_w = 1;
		}
	}
}

void krwhy_flushed(int cause)
{
	int c, a;
	uint32_t i;
	if (cause < KRW_F_POOL || cause >= KRW_N)
		return;
	flush_gen++;	/* the code of every block before is gone */
	if (cause == KRW_F_CC && !first_cc)
		first_cc = frame + 1;
	for (c = 0; c < 2; c++)
		for (a = 0; a < 3; a++)
			if (st[c][a])
				for (i = 0; i < nent[a]; i++) {
					if (st[c][a][i] == KRW_LIVE)
						st[c][a][i] = (uint8_t)cause;
					if (sc[c][a][i] == KRW_LIVE)
						sc[c][a][i] = (uint8_t)cause;
				}
	if (counting())
		n_disc[cause]++;	/* flushes, not blocks */
}

int krwhy_compiled(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc, uint32_t hash)
{
	uint32_t i;
	int cls = KRWC_FIRST, k, same_last = 0, same_any = 0;
	uint8_t *s;
	top_rec *t;
	if (!span(cpu, area, &idx, &end))
		return -1;
	s = st[cpu][area];
	if (sc[cpu][area][idx] > KRW_LIVE)
		cls = sc[cpu][area][idx];	/* a compiled block started here before: what removed it */
	else if (sc[cpu][area][idx] == KRW_LIVE)
		cls = KRWC_SPLIT | KRW_MIRROR;	/* one still starts here (not seen: a mirror is discarded first) */
	else if (s[idx] == KRW_LIVE)
		cls = KRWC_SPLIT | KRW_LIVE;	/* its start lies in a live compiled block (an entry into its middle) */
	else if (s[idx])
		cls = KRWC_SPLIT | s[idx];	/* never a start, inside what a removed block held */
	else
		for (i = idx + 1; i < end; i++)
			if (s[i] > KRW_LIVE) {
				cls = KRWC_SPLIT | s[i];	/* a new start inside what a removed block held */
				break;
			}
	for (i = idx; i < end; i++)
		s[i] = KRW_LIVE;
	sc[cpu][area][idx] = KRW_LIVE;
	t = top_of(cpu, pc);	/* before the window too: the words of the compiles before it */
	if (t && hash) {
		for (k = 0; k < t->nh; k++)
			if (t->hash[k] == hash && t->gen[k] == flush_gen) {
				same_last |= k == 0;
				same_any = 1;
			}
		for (k = KRWHY_KEEP - 1; k > 0; k--) {
			t->hash[k] = t->hash[k - 1];
			t->gen[k] = t->gen[k - 1];
		}
		t->hash[0] = hash;
		t->gen[0] = flush_gen;
		if (t->nh < KRWHY_KEEP)
			t->nh++;
	}
	if (counting()) {
		n_comp[cls]++;
		n_same_last[cls] += (uint32_t)same_last;
		n_same_any[cls] += (uint32_t)same_any;
		if (t) {
			t->compiles++;
			t->last_class = (uint32_t)cls;
			t->by_class[cls & (KRWC_SPLIT - 1)]++;
		}
	}
	return cls;
}

void krwhy_revived(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc)
{
	uint32_t i;
	(void)pc;
	if (!span(cpu, area, &idx, &end))
		return;
	for (i = idx; i < end; i++)
		st[cpu][area][i] = KRW_LIVE;
	sc[cpu][area][idx] = KRW_LIVE;
	if (counting())
		n_rev++;
}

uint32_t krwhy_revives(void)
{
	return n_rev;
}

uint32_t krwhy_first_cc_frame(void)
{
	return first_cc;
}

uint32_t krwhy_compiles(int c)
{
	return c >= 0 && c < KRWC_SPLIT + KRW_N ? n_comp[c] : 0;
}

uint32_t krwhy_discards(int c)
{
	return c >= 0 && c < KRW_N ? n_disc[c] : 0;
}

uint32_t krwhy_same_last(int c)
{
	return c >= 0 && c < KRWC_SPLIT + KRW_N ? n_same_last[c] : 0;
}

uint32_t krwhy_same_any(int c)
{
	return c >= 0 && c < KRWC_SPLIT + KRW_N ? n_same_any[c] : 0;
}

static int cmp_top(const void *a, const void *b)
{
	const top_rec *x = *(const top_rec *const *)a, *y = *(const top_rec *const *)b;
	return x->compiles < y->compiles ? 1 : x->compiles > y->compiles ? -1 : 0;
}

void krwhy_report(const char *label, void (*line)(const char *))
{
	char b[512];
	const uint32_t fr = krwhy_frames() ? krwhy_frames() : 1;
	uint32_t all = 0, i, n = 0;
	int c, k;
	top_rec **v;

	for (c = 0; c < KRWC_SPLIT + KRW_N; c++)
		all += n_comp[c];
	{
		uint32_t sl = 0, sa = 0;
		for (c = 0; c < KRWC_SPLIT + KRW_N; c++)
			sl += n_same_last[c], sa += n_same_any[c];
		snprintf(b, sizeof(b), "KRWHY %s frames=%u compiles=%u per_frame=%.2f same_words_as_last=%u (%.1f%%) as_one_of_%d=%u (%.1f%%) "
			 "revived=%u per_frame=%.2f first_cc_flush_frame=%u",
			 label, krwhy_frames(), all, (double)all / fr, sl, 100.0 * sl / (all ? all : 1), KRWHY_KEEP, sa,
			 100.0 * sa / (all ? all : 1), n_rev, (double)n_rev / fr, first_cc);
	}
	line(b);
	for (c = 0; c < KRWC_SPLIT + KRW_N; c++)
		if (n_comp[c]) {
			snprintf(b, sizeof(b), "KRWHY_CLASS %s %s%s n=%u per_frame=%.2f share=%.1f%% same_words_as_last=%u as_one_of_%d=%u", label,
				 c & KRWC_SPLIT ? "split_" : "", c == KRWC_FIRST ? "first" : krwhy_name(c & (KRWC_SPLIT - 1)),
				 n_comp[c], (double)n_comp[c] / fr, 100.0 * n_comp[c] / (all ? all : 1), n_same_last[c], KRWHY_KEEP, n_same_any[c]);
			line(b);
		}
	for (c = KRW_LIVE + 1; c < KRW_N; c++)
		if (n_disc[c]) {
			snprintf(b, sizeof(b), "KRWHY_GONE %s %s n=%u per_frame=%.2f%s", label, krwhy_name(c), n_disc[c],
				 (double)n_disc[c] / fr, c >= KRW_F_POOL ? " (flushes)" : " (blocks)");
			line(b);
		}
	if (!top)
		return;
	v = (top_rec **)malloc(sizeof(*v) << TOP_BITS);
	if (!v)
		return;
	for (i = 0; i < (1u << TOP_BITS); i++)
		if (top[i].key && top[i].compiles)
			v[n++] = &top[i];
	qsort(v, n, sizeof(*v), cmp_top);
	snprintf(b, sizeof(b), "KRWHY_BLOCKS %s distinct=%u", label, n);
	line(b);
	for (i = 0; i < n && i < 25; i++) {
		const top_rec *t = v[i];
		int o = snprintf(b, sizeof(b), "KRWHY_TOP %s cpu%u pc=%08x compiles=%u per_frame=%.2f last=%s%s by:", label,
				 t->key & 1, t->key & 0x7FFFFFFEu, t->compiles, (double)t->compiles / fr,
				 t->last_class & KRWC_SPLIT ? "split_" : "",
				 t->last_class == KRWC_FIRST ? "first" : krwhy_name((int)(t->last_class & (KRWC_SPLIT - 1))));
		for (k = 0; k < KRW_N && o < (int)sizeof(b) - 40; k++)
			if (t->by_class[k])
				o += snprintf(b + o, sizeof(b) - o, " %s=%u", k == 0 ? "first" : krwhy_name(k), t->by_class[k]);
		if (t->has_w && o < (int)sizeof(b) - 80)
			snprintf(b + o, sizeof(b) - o, " lastwrite=%08x+%u by=%s wpc=%08x dist=%d", t->w.addr, t->w.len,
				 krwhy_name(t->w.src), t->w.wpc, (int)((t->w.addr & 0x0FFFFFFF) - (t->w_at & 0x0FFFFFFF)));
		line(b);
	}
	free(v);
}
