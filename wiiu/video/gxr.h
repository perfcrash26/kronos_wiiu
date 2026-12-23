/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr: the render thread of the Kronos GX2 renderer (gxr_replay.c; wiiu/DESIGN-WiiU.md,
 * 1.5, 8). It owns the GPU (Wii U: core 0, GX2 is tied to the thread that initialised it; x86: an EGL surfaceless GL
 * context of its own), consumes the stream that vid_gx2.c records (vdp_rec.h), composes and presents.
 *
 * The frontend side (kronos_bench) uses the gxr_bench_* calls; it declares them weak, so a NULLVID core links too. */
#ifndef GXR_H
#define GXR_H
#include <stdint.h>

/* video core side (vid_gx2.c) */
int gxr_start(void);		/* the render thread, once per process; later calls do nothing */
void gxr_drain(void);		/* waits until the render thread has consumed everything recorded so far */

/* frontend side */
/* present=1: compose + present (and pictures); 0: the render thread only consumes the stream.
 * shot_every=N: the picture of every Nth frame (frame tags, 1-based) is read back and hashed ("PICTURE" log line);
 * shot_dir: where PPMs go (<dir>/<label>_f<NNNNN>.ppm), NULL = no PPM. Call before the game loads. */
void gxr_bench_options(int present, int shot_every, const char *shot_dir, const char *label);
void gxr_bench_shot_from(int frame);	/* no pictures before that frame tag (after gxr_bench_options) */
void gxr_bench_gpu_ts(int on);		/* GPU timestamps: a "GPU" line with every report (GX2 only) */
void gxr_bench_gx_invalidate(int mode);	/* gxinv=: debug switches (gxr_gpu.h gxr_dbg_set) */
void gxr_bench_present_mode(int mode);	/* pres=: frame pacing (gxr_present.h GXR_PRES_*), before the game loads */
void gxr_bench_present_tv(int tv);	/* tv=: TV picture size (gxr_present.h gxr_present_tv), before the game loads */
void gxr_bench_shaders_from_text(int on);	/* shsrc=1: compile the GLSL text, not the .gsh (diag builds) */
void gxr_bench_bitmap_ls(int on);	/* bmpls=0: bitmap line scroll wraps in the row (the old real path); 1 (default): read on linearly (gxr_vdp2.c) */
void gxr_bench_frame(uint32_t frame);	/* before each retro_run: frame tag (1-based, = refrun's shot numbers) */
void gxr_bench_after_loadstate(void);	/* VDP RAM was replaced behind the recorder's back */
void gxr_bench_report(const char *label, int frame);	/* VREC / GXR statistics lines through the log */
void gxr_set_log(void (*fn)(const char *line));
void gxr_final_shutdown(void);	/* Wii U: after ProcUI released the foreground; GX2 shut down on its own thread */

/* the player's screens (wiiu/player): the render thread owns the GPU, so the menus' CPU-drawn picture is handed to it.
 * Start the thread first (gxr_bench_options(1, ...) then gxr_start(), before a game loads: the launcher needs it).
 * gxr_ui_show: a GXR_UI_W x GXR_UI_H RGBA8 picture (0xRRGGBBAA words, opaque) is copied and shown instead of the
 * game's (game pictures are composed but not presented meanwhile); NULL: the game's last picture again, and from
 * then on every composed one. Returns 0 when the render thread is not up.
 * gxr_ui_snapshot: the last composed game picture read back (RGBA8 rows, *w x *h), for the pause menu's backdrop;
 * NULL when there is none. Call between frames, after gxr_drain; valid until the next frame runs. */
#define GXR_UI_W 854
#define GXR_UI_H 480
int gxr_ui_show(const uint32_t *rgba);
const uint8_t *gxr_ui_snapshot(unsigned *w, unsigned *h);
/* a Saturn picture's display size (gxr_present.c gives it to gxcore's gxc_present_set_display_size): hi-res widths
 * (640, 704 dots) count half, double-density heights (448, 480, 512 lines) half, so every TV mode shows at the shape of
 * 320 / 352 x 224 / 240 / 256 (the TV draws a hi-res dot half as wide, a double-density line half as tall). Pure. */
void gxr_display_size(unsigned w, unsigned h, unsigned *dw, unsigned *dh);

#endif
