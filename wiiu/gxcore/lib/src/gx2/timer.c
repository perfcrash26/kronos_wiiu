/* gxcore GPU timers on GX2 (timer.h): gxlab's blocking GpuTimer and Kronos's per-frame gx_ts ring. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/dynload.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/time.h>
#include <gx2/event.h>
#include "gxcore/timer.h"

/* gx2.rpl exports, not declared by wut (signatures as documented by the decaf project) */
static void (*sample_top)(uint64_t *);
static void (*sample_bottom)(uint64_t *);
static uint64_t (*to_cpu)(uint64_t);
static int looked;

int gxc_gpu_timestamps_available(void)
{
	if (!looked) {
		OSDynLoad_Module mod = NULL;
		void *t = NULL, *b = NULL, *c = NULL;
		looked = 1;
		if (OSDynLoad_Acquire("gx2.rpl", &mod) != OS_DYNLOAD_OK)
			return 0;
		OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "GX2SampleTopGPUCycle", &t);
		OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "GX2SampleBottomGPUCycle", &b);
		OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "GX2GPUTimeToCPUTime", &c);
		sample_top = (void (*)(uint64_t *))t;
		sample_bottom = (void (*)(uint64_t *))b;
		to_cpu = (uint64_t(*)(uint64_t))c;
	}
	return sample_top && sample_bottom && to_cpu;
}

static double cycles_us(uint64_t a, uint64_t b)
{
	return (double)OSTicksToNanoseconds((OSTime)(to_cpu(b) - to_cpu(a))) / 1000.0;
}

/* ---- blocking ---- */
int gxc_gpu_timer_init(gxc_gpu_timer *t)
{
	t->ts = NULL;
	if (!gxc_gpu_timestamps_available())
		return 0;
	t->ts = (uint64_t *)MEMAllocFromDefaultHeapEx(64, 64);
	return t->ts != NULL;
}

void gxc_gpu_timer_free(gxc_gpu_timer *t)
{
	if (t->ts)
		MEMFreeToDefaultHeap(t->ts);
	t->ts = NULL;
}

void gxc_gpu_timer_begin(gxc_gpu_timer *t)
{
	if (!t->ts)
		return;
	memset(t->ts, 0, 64);
	DCFlushRange(t->ts, 64);
	sample_bottom(&t->ts[0]);
}

void gxc_gpu_timer_end(gxc_gpu_timer *t)
{
	if (t->ts)
		sample_bottom(&t->ts[1]);
}

double gxc_gpu_timer_us(gxc_gpu_timer *t)
{
	if (!t->ts)
		return 0.0;
	GX2DrawDone();
	DCInvalidateRange(t->ts, 64);
	if (!t->ts[0] || !t->ts[1])
		return 0.0;
	return cycles_us(t->ts[0], t->ts[1]);
}

/* ---- per frame, read GXC_FT_LAG frames later ---- */
#define STRIDE 8	/* u64 slots a frame: 64 bytes, no cache line shared between frames */
struct gxc_frame_timer {
	char names[GXC_FT_STAGES][24];
	unsigned n;
	uint64_t *ring;		/* GXC_FT_FRAMES x STRIDE */
	uint32_t k;		/* frames begun */
	float ms[GXC_FT_STAGES][GXC_FT_WINDOW];	/* per stage: from the previous mark (stage 1: from the frame's start or the
						   last frame's end, whichever is later) */
	char span_names[GXC_FT_SPANS][24];
	unsigned span_from[GXC_FT_SPANS], span_to[GXC_FT_SPANS], spans, busy_from;
	float span_ms[GXC_FT_SPANS][GXC_FT_WINDOW];
	unsigned frames, invalid, late;
	double busy_us, busy_from_us;
	uint64_t prev_end;
	OSTime window_start;
};

gxc_frame_timer *gxc_frame_timer_create(const char *const *names, unsigned n)
{
	gxc_frame_timer *ft;
	unsigned i;
	if (n < 2 || n > GXC_FT_STAGES)
		return NULL;
	ft = (gxc_frame_timer *)calloc(1, sizeof(*ft));
	if (!ft)
		return NULL;
	ft->n = n;
	for (i = 0; i < n; i++)
		snprintf(ft->names[i], sizeof(ft->names[i]), "%s", names[i]);
	if (gxc_gpu_timestamps_available()) {
		ft->ring = (uint64_t *)MEMAllocFromDefaultHeapEx(GXC_FT_FRAMES * STRIDE * sizeof(uint64_t), 64);
		if (ft->ring) {
			memset(ft->ring, 0, GXC_FT_FRAMES * STRIDE * sizeof(uint64_t));
			DCFlushRange(ft->ring, GXC_FT_FRAMES * STRIDE * sizeof(uint64_t));
		}
	}
	ft->window_start = OSGetSystemTime();
	return ft;
}

int gxc_frame_timer_add_span(gxc_frame_timer *ft, const char *name, unsigned from, unsigned to)
{
	if (!ft || ft->spans >= GXC_FT_SPANS || from >= to || to >= ft->n)
		return -1;
	snprintf(ft->span_names[ft->spans], sizeof(ft->span_names[0]), "%s", name);
	ft->span_from[ft->spans] = from;
	ft->span_to[ft->spans] = to;
	return (int)ft->spans++;
}

void gxc_frame_timer_busy_from(gxc_frame_timer *ft, unsigned stage)
{
	if (ft)
		ft->busy_from = stage < ft->n ? stage : 0;
}

void gxc_frame_timer_destroy(gxc_frame_timer *ft)
{
	if (!ft)
		return;
	if (ft->ring) {
		GX2DrawDone();
		MEMFreeToDefaultHeap(ft->ring);
	}
	free(ft);
}

static float ms_between(uint64_t a, uint64_t b)
{
	return b > a ? (float)(cycles_us(a, b) / 1000.0) : 0.0f;
}

static void read_frame(gxc_frame_timer *ft, uint32_t k)
{
	uint64_t *s = ft->ring + (k % GXC_FT_FRAMES) * STRIDE, from, last;
	unsigned i;
	DCInvalidateRange(s, STRIDE * sizeof(uint64_t));
	if (!s[0] || !s[ft->n - 1]) {	/* the GPU has not written it yet */
		if (s[0])
			ft->late++;
		return;
	}
	for (i = 0; i < ft->n; i++)
		if (s[i] == ~0ull || (i && s[i] < s[i - 1])) {
			ft->invalid++;
			return;
		}
	from = ft->prev_end > s[0] ? ft->prev_end : s[0];
	last = s[ft->n - 1];
	if (ft->frames < GXC_FT_WINDOW) {
		for (i = 1; i < ft->n; i++)
			ft->ms[i][ft->frames] = ms_between(i == 1 ? from : s[i - 1], s[i]);
		for (i = 0; i < ft->spans; i++)
			ft->span_ms[i][ft->frames] = ms_between(ft->span_from[i] ? s[ft->span_from[i]] : from, s[ft->span_to[i]]);
		ft->frames++;
	}
	ft->busy_us += last > from ? cycles_us(from, last) : 0.0;
	if (ft->busy_from)
		ft->busy_from_us += last > s[ft->busy_from] ? cycles_us(s[ft->busy_from], last) : 0.0;
	ft->prev_end = last;
}

void gxc_frame_timer_begin(gxc_frame_timer *ft)
{
	uint64_t *s;
	if (!ft || !ft->ring)
		return;
	ft->k++;
	if (ft->k > GXC_FT_LAG)
		read_frame(ft, ft->k - GXC_FT_LAG);
	s = ft->ring + (ft->k % GXC_FT_FRAMES) * STRIDE;
	memset(s, 0, STRIDE * sizeof(uint64_t));
	DCFlushRange(s, STRIDE * sizeof(uint64_t));
	sample_top(&s[0]);
}

void gxc_frame_timer_mark(gxc_frame_timer *ft, unsigned stage)
{
	if (ft && ft->ring && ft->k && stage > 0 && stage < ft->n)
		sample_bottom(&ft->ring[(ft->k % GXC_FT_FRAMES) * STRIDE + stage]);
}

static int cmp_float(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

static gxc_ft_stat stat_of(float *v, unsigned n)
{
	gxc_ft_stat r = { 0.0f, 0.0f, 0.0f };
	if (!n)
		return r;
	qsort(v, n, sizeof(float), cmp_float);
	r.p50 = v[n / 2];
	r.p90 = v[n * 9 / 10];
	r.max = v[n - 1];
	return r;
}

void gxc_frame_timer_summary_get(gxc_frame_timer *ft, gxc_frame_timer_summary *s)
{
	OSTime now = OSGetSystemTime();
	unsigned i;
	memset(s, 0, sizeof(*s));
	if (!ft)
		return;
	s->available = ft->ring != NULL;
	s->window_us = (double)OSTicksToMicroseconds(now - ft->window_start);
	s->frames = ft->frames;
	s->invalid = ft->invalid;
	s->late = ft->late;
	s->stages = ft->n;
	s->spans = ft->spans;
	for (i = 0; i < ft->n; i++) {
		s->stage_name[i] = ft->names[i];
		if (i)
			s->stage[i] = stat_of(ft->ms[i], ft->frames);
	}
	for (i = 0; i < ft->spans; i++) {
		s->span_name[i] = ft->span_names[i];
		s->span[i] = stat_of(ft->span_ms[i], ft->frames);
	}
	if (s->window_us > 0) {
		s->busy_pct = ft->busy_us / s->window_us * 100.0;
		s->busy_from_pct = ft->busy_from_us / s->window_us * 100.0;
	}
	if (s->available)	/* cycles in a microsecond of CPU time (Latte: ~27) */
		s->cycles_per_us = 1e6 / cycles_us(0, 1000000);
	ft->frames = ft->invalid = ft->late = 0;
	ft->busy_us = ft->busy_from_us = 0;
	ft->window_start = now;
}

void gxc_frame_timer_report(gxc_frame_timer *ft, char *buf, size_t size)
{
	gxc_frame_timer_summary s;
	size_t len;
	unsigned i;
	if (!size)
		return;
	gxc_frame_timer_summary_get(ft, &s);
	if (!s.available) {
		snprintf(buf, size, "frames=0 (no GPU timestamp exports)");
	} else if (!s.frames) {
		snprintf(buf, size, "frames=0 invalid=%u late=%u (no valid GPU timestamps: Cemu gives none)", s.invalid, s.late);
	} else {
		len = (size_t)snprintf(buf, size, "frames=%u", s.frames);
		for (i = 1; i < s.stages && len < size; i++)
			len += (size_t)snprintf(buf + len, size - len, " %s_ms=%.2f/%.2f/%.2f", s.stage_name[i], s.stage[i].p50,
						s.stage[i].p90, s.stage[i].max);
		for (i = 0; i < s.spans && len < size; i++)
			len += (size_t)snprintf(buf + len, size - len, " %s_ms=%.2f/%.2f/%.2f", s.span_name[i], s.span[i].p50,
						s.span[i].p90, s.span[i].max);
		if (len < size)
			snprintf(buf + len, size - len, " gpu_busy_pct=%.1f invalid=%u late=%u", s.busy_pct, s.invalid, s.late);
	}
}
