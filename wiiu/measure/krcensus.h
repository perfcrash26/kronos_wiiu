/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krcensus: the Saturn graphics census, bench key census=1 (censusfrom=<frame>, default 60), in gxlab's common
 * census format (the census README in gxlab). Data for the shared GX2 toolkit design; no renderer change.
 *
 * Contract
 *  - Counts only: writes no emulator state and leaves the recorded stream (vdp_rec.h) as it is, so memory, audio and
 *    picture hashes equal those of a run without it.
 *  - Off by default. KR_MEASURE=0 (release player): krc_on is the constant 0 and every hook compiles to nothing.
 *    KR_MEASURE=1 (bench, diag player): one branch per hook site while krc_on is 0.
 *  - GX2 renderer cores only: the hooks sit in wiiu/video (vid_gx2.c, vdp_rec.c, gxr_replay.c) and in vdp1.c's
 *    command walk and framebuffer reads (krhooks.h KRC_*).
 *  - Threads: krc_frame, krc_list_*, krc_vdp1_*, krc_fb_read, krc_vdp2_frame on the emulation thread; krc_rt_* on the
 *    render thread; krc_reset and krc_report between runs, after gxr_drain (neither thread runs then).
 *  - Window: frames tagged >= start. Emulation side: between two krc_frame marks (vrec_frame_mark); render side:
 *    between two VREC_FRAME events it consumes. Every figure is a mean per frame of the window unless named max.
 *
 * Output (krc_report): the common lines
 *   census guest=saturn dump=<label> draws= vertices= state_cmds= cmds_per_draw= nochange_draws= shader_combos=
 *          tex_classes= textures= fbs= fb_switches= transfers=
 *   census guest=saturn dump=<label> d6_pages= d7_pages= host_draws_merged=
 * then "CENSUS <label> <table> k=v ..." lines: s1 (VDP1 mix), s2 (mid-list writes), s3 (VDP2 screens), s4 (VDP2
 * features), s5 (per-line state), s6 (render-thread time per frame), d5, d10, tex, ring, max.
 * Field meanings: the comments in krcensus.c. */
#ifndef KRCENSUS_H
#define KRCENSUS_H
#include <stdint.h>

#if KR_MEASURE
extern int krc_on;
#else
#define krc_on 0
#endif

/* the recorder's running totals (vdp_rec.h struct vrec_stats), at each frame mark */
struct krc_ring {
	uint64_t bytes, events, v1_pages, v2_pages, cram_versions, fb_rows, readbacks, full_waits;
	double cost_us;		/* time inside the recorder (core 1) */
};
/* what compose found (gxr_int.h struct gxr_frame_info) */
struct krc_compose {
	uint32_t layers, other, feat, cram_max, fmt[4];
};

void krc_reset(uint32_t start);
/* ---- emulation thread ---- */
void krc_frame(uint32_t tag, const struct krc_ring *r);	/* a frame starts (closes the one before) */
/* a VDP1 list starts / ends; v1dirty: VDP1 RAM dirty pages (128 bits) before the start's page flush */
void krc_list_begin(uint32_t tvmr, uint32_t fbcr, const uint32_t v1dirty[4]);
void krc_list_end(void);
/* a VDP1 draw command (kind: vdp_rec.h VREC_K_*, cmd: vdp1cmd_struct); v1dirty / v2dirty: dirty pages of VDP1 RAM
   (128 bits) and VDP2 RAM (256 bits) before the command's page flush */
void krc_vdp1_cmd(int kind, const void *cmd, int sysclip_x2, int sysclip_y2, int fb8, const uint32_t v1dirty[4],
		  const uint32_t v2dirty[8]);
void krc_vdp1_state(void);	/* a clip or local-coordinate command */
void krc_vdp1_entry(void);	/* vdp1.c: a command-table entry walked (skipped ones too) */
void krc_vdp1_erase(void);
void krc_vdp1_swap(void);
void krc_fb_read(uint32_t addr);	/* vdp1.c: the CPU read the VDP1 framebuffer */
void krc_vdp2_frame(const void *lines, unsigned n, unsigned tvmd);	/* VBlank-in: Vdp2Lines[0..n) */
/* ---- render thread ---- */
/* a VREC_FRAME event: running totals of gx draws (gxr_gpu.h gxr_gpu_draws) and gxr_vdp1_stats draws / copies / endtabs */
void krc_rt_frame(uint32_t tag, uint64_t gx_draws, uint64_t v1_draws, uint64_t v1_copies, uint64_t v1_endtabs);
void krc_rt_event(int type, double us);	/* an event (vdp_rec.h type) took us on the render thread */
void krc_rt_compose(const struct krc_compose *c, double present_us);
/* ---- report ---- */
void krc_report(const char *label, void (*out)(const char *line));

#endif
