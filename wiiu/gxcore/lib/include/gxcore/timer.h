/* gxcore timer: GPU time (I9). GX2 only (gx2.rpl's GX2SampleTop/BottomGPUCycle and GX2GPUTimeToCPUTime, found with
 * OSDynLoad: wut does not declare them); Cemu exports them but reads 0, so timing is console-only. The GL back-end
 * returns 0 / an empty report.
 *
 * - blocking timer: one span (begin / end around queued work), read waits for the GPU (GX2DrawDone). Kits.
 * - frame timer: stage marks every frame, read `lag` frames later so nothing waits (from Kronos gx_ts). Emulators. A
 *   report covers the window since the last report: per stage ms p50/p90/max and GPU busy %.
 * Threads: the GPU owner thread. */
#ifndef GXCORE_TIMER_H
#define GXCORE_TIMER_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

int gxc_gpu_timestamps_available(void);	/* exports found (does not say they tick: Cemu's read 0) */

typedef struct gxc_gpu_timer { uint64_t *ts; } gxc_gpu_timer;
int gxc_gpu_timer_init(gxc_gpu_timer *t);	/* 0: no exports */
void gxc_gpu_timer_free(gxc_gpu_timer *t);
void gxc_gpu_timer_begin(gxc_gpu_timer *t);
void gxc_gpu_timer_end(gxc_gpu_timer *t);
double gxc_gpu_timer_us(gxc_gpu_timer *t);	/* waits for the GPU; 0 when the stamps read 0 */

#define GXC_FT_STAGES 8			/* stage 0 = frame start; marks 1..n-1 */
#define GXC_FT_FRAMES 8
#define GXC_FT_LAG 4
#define GXC_FT_WINDOW 512
typedef struct gxc_frame_timer gxc_frame_timer;
/* names[0] is the start (top of pipe), names[1..n-1] the stages (bottom-of-pipe marks), n <= GXC_FT_STAGES */
gxc_frame_timer *gxc_frame_timer_create(const char *const *names, unsigned n);
void gxc_frame_timer_destroy(gxc_frame_timer *ft);
void gxc_frame_timer_begin(gxc_frame_timer *ft);			/* the frame's first GPU work */
void gxc_frame_timer_mark(gxc_frame_timer *ft, unsigned stage);	/* after the stage's work is queued */
/* "frames=N <stage>_ms=p50/p90/max ... gpu_busy_pct= invalid= late=" (or why there are no frames); resets */
void gxc_frame_timer_report(gxc_frame_timer *ft, char *buf, size_t size);

/* derived figures for guests that keep their own report format (Kronos's GPU line):
 * - a span: mark `to` minus mark `from` of the same frame (from = 0: the frame start, or the last frame's end when
 *   later, as stage 1), e.g. "present" over several stages. Returns its index, -1 when full or invalid.
 * - busy_from: a second GPU busy figure, from mark `stage` to the frame's last mark (0 = off). */
#define GXC_FT_SPANS 4
int gxc_frame_timer_add_span(gxc_frame_timer *ft, const char *name, unsigned from, unsigned to);
void gxc_frame_timer_busy_from(gxc_frame_timer *ft, unsigned stage);
typedef struct gxc_ft_stat { float p50, p90, max; } gxc_ft_stat;	/* ms */
typedef struct gxc_frame_timer_summary {
	unsigned frames, invalid, late;		/* frames with all marks; out of order / ~0 marks; begun, not finished */
	unsigned stages, spans;			/* stage[1..stages-1], span[0..spans-1] */
	const char *stage_name[GXC_FT_STAGES], *span_name[GXC_FT_SPANS];
	gxc_ft_stat stage[GXC_FT_STAGES], span[GXC_FT_SPANS];
	double busy_pct, busy_from_pct;		/* GPU busy over the window's CPU time */
	double cycles_per_us;			/* GPU timestamp rate (GX2GPUTimeToCPUTime) */
	double window_us;
	int available;				/* 0: no timestamp exports (or the GL back-end) */
} gxc_frame_timer_summary;
/* fills *s for the window since the last report / summary and resets (as gxc_frame_timer_report) */
void gxc_frame_timer_summary_get(gxc_frame_timer *ft, gxc_frame_timer_summary *s);

#ifdef __cplusplus
}
#endif
#endif
