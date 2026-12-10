/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_int: what the render thread's files share (gxr_replay.c: the loop, pictures, present; gxr_vdp2.c: VDP2 RAM and
 * colour RAM on the GPU, layer passes, compose). Render thread only. */
#ifndef GXR_INT_H
#define GXR_INT_H
#include <stdint.h>
#include "core.h"
#include "vdp2.h"
#include "gx.h"

/* VDP2 as the render side knows it (gxr_replay.c) */
extern uint8_t gxr_vram[0x100000];		/* VDP2 RAM shadow, Saturn byte order */
extern Vdp2 gxr_lines[270];			/* the last VDP2_FRAME's per-line registers */
extern int32_t gxr_cram_line[270];		/* its colour-RAM version per line (_Ygl->colorRamIndexFull) */
extern uint32_t gxr_n_lines, gxr_frame_pal;
/* colour-RAM versions as recorded (Saturn byte order); row GXR_CRAM_LIVE = colour RAM at VBlank-in (VDP2_FRAME), the
   RAM Kronos-GL's draw reads directly (line colour screen, special colour calculation by colour MSB) */
#define GXR_CRAM_ROWS 512
#define GXR_CRAM_LIVE 511
extern uint8_t gxr_cram[GXR_CRAM_ROWS][4096];
extern int gxr_cram_live_dirty;			/* row GXR_CRAM_LIVE changed since its last GPU upload */
extern uint32_t gxr_vdp1_tvmr;			/* VDP1 TVMR as last recorded (8-bit framebuffer: no sprite CC) */

void gxr_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* gxr_vdp1.c: VDP1 RAM on the GPU, the two framebuffers (raw pixel codes, texel = 0, 0, code >> 8, code & 0xFF:
   the big-endian u32 of vdp1.c's CPU view), command drawing, erase, CPU-written rows */
struct vrec_vdp1_erase;
struct vrec_vdp1_list;
int gxr_vdp1_init(void);
void gxr_vdp1_pages(const uint32_t *payload);		/* VREC_VDP1_PAGES (CPU shadow always, GPU when up) */
void gxr_vdp1_cmd(int kind, const void *ev, uint32_t size);	/* VREC_VDP1_CMD (struct vrec_vdp1_cmd_ev) */
void gxr_vdp1_erase(const struct vrec_vdp1_erase *e);
void gxr_vdp1_fb_cpu(const uint32_t *payload);	/* VREC_VDP1_FB_CPU */
void gxr_vdp1_flush(void);			/* draws the commands still batched (before anything reads a framebuffer) */
gx_tex *gxr_vdp1_fb(unsigned frame);
unsigned gxr_vdp1_check_ram(int *first, char *detail, unsigned dsize);	/* GPU copy of VDP1 RAM vs the shadow: differing pages */
struct gxr_vdp1_stats {
	uint64_t cmds, draws, copies, endtabs, skipped, ticks;	/* since start; ticks = render-thread time in gxr_vdp1 */
	uint64_t lines;		/* Kronos drawQuad lines drawn (distorted sprites / polygons) */
};
extern struct gxr_vdp1_stats gxr_vdp1_stats;
extern int gxr_gpu_up;				/* gxr_replay.c: the GPU side exists (present=1) */

/* gxr_vdp2.c */
int gxr_vdp2_init(void);			/* programs and GPU copies; 0 on failure */
/* a 4 KB row (Saturn byte order) into row `row` of a 1024-texel-wide RGBA8 target, by a draw */
void gxr_upload_row(gx_tex *t, unsigned row, const uint8_t *d);
extern int gxr_dbg_nbg;				/* debug: NBG pass output selector */
extern int gxr_dbg_cmp;				/* debug: compose stage output */
void gxr_vdp2_dump_layers(const char *dir, const char *label, unsigned frame);	/* debug: layer textures as PPMs */
/* VDP2 RAM pages (Saturn byte order) into the GPU copy, by draws (design 1.3: GPU-ordered uploads) */
void gxr_vdp2_vram_page(unsigned page, const uint8_t *data);
/* one colour-RAM version (raw 4 KB, Saturn byte order) into row `index` of the colour-RAM texture */
void gxr_vdp2_cram_version(unsigned index, const uint8_t *data);

/* the GPU copy of VDP2 RAM read back against the shadow: differing pages, the first one and its first bytes */
unsigned gxr_vdp2_check_vram(const uint8_t *shadow, unsigned pages, int *first, char *detail, unsigned dsize);

struct gxr_frame_info {			/* what compose found, for the PICTURE line and the frame classification */
	uint32_t layers;		/* bit k: NBG k drawn */
	uint32_t other;			/* why a frame cannot be judged yet (GXR_X_* bits) */
	uint32_t feat;			/* VDP2 features the frame uses (GXR_F_* bits), for the per-feature tables */
	uint32_t fmt[4];		/* colour number per drawn NBG */
	uint32_t cram_max;		/* highest colour-RAM version used by a line */
	float gpu_layers_ms, cpu_setup_ms;	/* x86: CPU time of the frame's parameter setup; layer passes issued */
};
/* not judged: what later work adds, and Kronos's display-off quirk */
#define GXR_X_DISPOFF	0x0001	/* display off (TVMD bit 15 clear): Kronos keeps presenting its last picture */
#define GXR_X_RBG	0x0004	/* RBG0/RBG1 on (M10) */
#define GXR_X_VDP1	0x0200	/* VDP1 drew into (or the CPU wrote) the frame shown */
#define GXR_X_HIRES	0x0800	/* interlace / hi-res (M11) */
#define GXR_X_GRAD	0x4000	/* gradation (CCCTL BOKEN): not built */
#define GXR_X_MODELGAP	0x8000	/* a path whose Kronos model is not written (bitmap zoom / line zoom) */
/* features (any drawn NBG or the compose of the frame) */
#define GXR_F_CELL	0x000001
#define GXR_F_BITMAP	0x000002
#define GXR_F_NBG23	0x000004	/* NBG2 or NBG3 drawn */
#define GXR_F_ZOOM	0x000008	/* NBG0/1 reduction not 1:1 */
#define GXR_F_LSCR	0x000010	/* line scroll X/Y (table) */
#define GXR_F_LZOOM	0x000020	/* line zoom (table) */
#define GXR_F_VCS	0x000040	/* vertical cell scroll */
#define GXR_F_MOSAIC	0x000080
#define GXR_F_SPRIO	0x000100	/* special priority mode 1/2 */
#define GXR_F_SPCC	0x000200	/* special colour calculation mode 1-3 on a drawn layer */
#define GXR_F_LNCL	0x000400	/* line colour insertion on a drawn layer */
#define GXR_F_WINDOW	0x000800	/* W0/W1 on a drawn layer */
#define GXR_F_SPWIN	0x001000	/* sprite window enabled on a drawn layer */
#define GXR_F_CCWIN	0x002000	/* colour-calculation window */
#define GXR_F_CC	0x004000	/* colour calculation (ratio) on a drawn layer */
#define GXR_F_CCADD	0x008000	/* colour calculation by addition */
#define GXR_F_CCEXT	0x010000	/* extended colour calculation */
#define GXR_F_OFFSET	0x020000	/* colour offset A/B on a drawn layer or the back screen */
#define GXR_F_BACKLN	0x040000	/* back screen colour per line */
#define GXR_F_SHADOW	0x080000	/* SDCTL shadow enables (need VDP1 shadow pixels to show) */
#define GXR_F_2X2	0x100000	/* 2x2-cell characters */
#define GXR_F_PN1	0x200000	/* 1-word pattern names */
#define GXR_F_DELAY	0x400000	/* Kronos's 8-dot pattern-access delay */
#define GXR_F_LNWIN	0x800000	/* window from a line table */

/* compose the frame into `out` (w x h, `rep` output rows per register line). model=1: the Kronos-GL model picture
 * (its known quirks), for the oracle comparison only. */
void gxr_vdp2_compose(gx_tex *out, unsigned w, unsigned h, unsigned rep, int display_on, int model,
		      gx_tex *vdp1fb, struct gxr_frame_info *fi);

#endif
