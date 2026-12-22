/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_gpu: the renderer's GPU adapter on gxcore (the shared GX2 helper library, gxlab branch lib; wiiu/gxcore.pin).
 *
 * Contract:
 * - The Saturn code (gxr_*.c) draws through gxcore's portable layer (gxcore/gx.h: textures, targets, programs, draws,
 *   copies, read-back) and this file; nothing else touches GX2 or GL. gxcore owns the generic parts (device, fenced
 *   stream, render-to-texture flushes, present, GPU frame timer, the GL twin); this file holds what is Kronos's:
 *   which programs exist (gxr_shaders.h), the GPU line of the bench report, the debug switches.
 * - Thread: the render thread (gxr_replay.c), which calls gxr_gpu_init and owns the GPU after it.
 * - Programs: the Wii U loads the offline .gsh (gxr_gsh.c) whose source hash matches the table's text; a stale .gsh is
 *   an error line, and diag builds (gxcore with its run-time compiler) compile the text instead. shsrc=1 (bench) always
 *   compiles the text (diag builds). x86: the GL twin compiles the text.
 * - Leaving (Wii U): gxr_gpu_quiesce while the app still owns the foreground, gxr_gpu_shutdown after ProcUI released
 *   it (gxcore device.h). */
#ifndef GXR_GPU_H
#define GXR_GPU_H
#include <stdint.h>
#include "gxcore/gx.h"
#include "gxr_shaders.h"

int gxr_gpu_init(void);			/* x86: makes the thread's GL context first. 0 on failure (logged) */
void gxr_gpu_quiesce(void);
void gxr_gpu_shutdown(void);
const char *gxr_gpu_backend(void);	/* "gx2" / "gl" */
gxc_prog *gxr_prog(enum gxr_prog_id id);	/* made by gxr_gpu_init */
uint64_t gxr_gpu_draws(void);		/* gx draws issued since start (the census) */
unsigned gxr_gpu_stream_waits(void);	/* GX2: fenced-stream waits for the GPU since start; GL: 0 */
void gxr_gpu_shaders_from_text(int on);	/* before gxr_gpu_init: compile the GLSL text, not the .gsh (diag builds) */

/* debug switches (bench gxinv=<bits>, diag): 5 verify the VRAM copy after uploads, 7 layer PPMs on shot frames,
 * 8-11 NBG pass output, 12-15 compose stage output, 16 drain the GPU after every present, 17-18 present scaling
 * (0 nearest, 1 linear, 2 integer). The old Cemu experiment bits (0-1 invalidate mode, 3 fill pattern, 4 stream page
 * alignment) are gone with the gx layer. */
struct gxr_dbg {
	int verify, layers, nbg, cmp, present_sync;
};
extern struct gxr_dbg gxr_dbg;
void gxr_dbg_set(int gxinv);

/* GPU frame timer (gpu_ts=1; console only: Cemu's GPU timestamps read 0). Marks per composed frame: START (top of
 * pipe, the frame's first GPU work), UPLOADED (before the compose), COMPOSED, then inside the present (gxr_present.c)
 * PDRAWN (TV / GamePad pictures drawn), PCOPIED (scan-buffer copies done, before the swap), PRESENTED (the swap
 * queued). gxr_ts_report writes the g1 GPU line fields (upload_ms compose_ms present_ms gpu_busy_lo_pct
 * gpu_busy_hi_pct cycles_per_us invalid late) plus present_draw_ms scan_copy_ms swap_ms; present_ms = COMPOSED to
 * PRESENTED. A frame whose present was deferred or skipped (gxr_present.c) has no present marks: counted as late. */
enum { GXR_TS_START = 0, GXR_TS_UPLOADED, GXR_TS_COMPOSED, GXR_TS_PDRAWN, GXR_TS_PCOPIED, GXR_TS_PRESENTED, GXR_TS_N };
#if KR_MEASURE
void gxr_ts_enable(int on);
void gxr_ts_frame(void);
void gxr_ts_mark(int stage);
struct gxc_frame_timer *gxr_ts_timer(void);	/* NULL while off */
void gxr_ts_report(char *buf, unsigned size);
#else	/* release: no timer (gxcore's timer.c is not linked) */
static inline void gxr_ts_enable(int on) { (void)on; }
static inline void gxr_ts_frame(void) {}
static inline void gxr_ts_mark(int stage) { (void)stage; }
static inline struct gxc_frame_timer *gxr_ts_timer(void) { return 0; }
static inline void gxr_ts_report(char *buf, unsigned size) { if (size) buf[0] = 0; }
#endif

#endif
