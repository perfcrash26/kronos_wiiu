/* gxcore census: the common census line (census/README.md: questions, field definitions per guest), callable from
 * emulator measurement builds and dump tools.
 *
 *   census guest=<g> dump=<name> draws= vertices= state_cmds= cmds_per_draw= nochange_draws= shader_combos=
 *          tex_classes= textures= fbs= fb_switches= transfers=
 *          [frames= shader_combos_win= tex_classes_win= textures_win= fbs_win=] [set_overflow=]
 *   census guest=<g> dump=<name> d6_pages= d7_pages= host_draws_merged= [frames=] [host_frames=]   (gxc_census_line_d67)
 *
 * Frame = one guest display frame (a VBlank). Counters are summed over a window of frames and printed per frame: one
 * frame as integers (a PSP dump, as dumpcensus), more as means with one decimal plus frames=N.
 * Distinct counts (shader_combos, tex_classes, textures, fbs): the guest passes a 64-bit key per draw (its own
 * encoding). Each set is counted twice: distinct keys within each frame (printed: the mean over closed frames) and
 * distinct keys over the window (the *_win keys, printed when frames > 1). With one frame both are the same number.
 * host_draws_merged may come from another thread (a render thread) that sees its own frames: put its frame count in
 * host_frames (0 = frames), and its value is divided by that.
 * Threads: one thread owns a census; another thread's totals are added while both are quiet (before the line). */
#ifndef GXCORE_CENSUS_H
#define GXCORE_CENSUS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum gxc_census_set { GXC_CS_SHADER = 0, GXC_CS_TEX_CLASS, GXC_CS_TEXTURE, GXC_CS_FB, GXC_CS_N };
/* gxc_census_key result bits */
enum { GXC_CENSUS_NEW_FRAME = 1, GXC_CENSUS_NEW_WINDOW = 2 };

typedef struct gxc_census {
	char guest[16], dump[64];
	uint64_t frames;			/* closed frames (gxc_census_frame) */
	/* the guest adds to these directly */
	uint64_t draws, vertices, state_cmds, nochange_draws, fb_switches, transfers;
	uint64_t d6_pages, d7_pages, host_draws_merged;
	uint64_t host_frames;			/* frames host_draws_merged was counted over (0 = frames) */
	/* distinct keys (read only) */
	uint32_t count[GXC_CS_N];		/* in the window */
	uint32_t frame_count[GXC_CS_N];		/* in the open frame */
	uint64_t frame_sum[GXC_CS_N];		/* per-frame counts of the closed frames, summed */
	uint32_t overflow;			/* keys dropped: a set was full (their frame and window counts are low) */
	/* private */
	uint64_t *keys[GXC_CS_N];
	uint32_t *seen[GXC_CS_N];		/* frame id that last counted the slot's key */
	uint32_t cap[GXC_CS_N], frame_id;
} gxc_census;

/* set_cap: slots per distinct set, holding the window's keys (0 = 4096; a power of two is used; 3/4 fill) */
int gxc_census_init(gxc_census *c, const char *guest, const char *dump, uint32_t set_cap);
void gxc_census_free(gxc_census *c);
void gxc_census_reset(gxc_census *c);			/* new window: counters and sets cleared */
/* a key seen in the open frame; returns GXC_CENSUS_NEW_FRAME / NEW_WINDOW bits (0: seen before in this frame, or
   dropped when the set is full) */
int gxc_census_key(gxc_census *c, enum gxc_census_set s, uint64_t key);
void gxc_census_frame(gxc_census *c);			/* the open frame ends */
/* writes the line (no '\n'); returns its length (snprintf rules) */
int gxc_census_line(const gxc_census *c, char *buf, size_t size);
int gxc_census_line_d67(const gxc_census *c, char *buf, size_t size);

#ifdef __cplusplus
}
#endif
#endif
