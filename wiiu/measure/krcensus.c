/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* The Saturn graphics census (bench census=1), see krcensus.h. Counting only: nothing here writes emulator state.
 *
 * Census line fields (means per frame of the window):
 *   draws            VDP1 draw commands (normal, scaled, distorted, polygon, polyline, line)
 *   vertices         4 per quad, 2 per line, 8 per polyline (guest vertices; the renderer's drawQuad lines: s6)
 *   state_cmds       VDP1 clip + local-coordinate commands + VDP2 lines whose registers differ from line 0
 *   cmds_per_draw    command-table entries walked (skipped ones too, list ends) per draw
 *   nochange_draws   draws with the previous draw's kind, CMDPMOD and CMDCOLR
 *   shader_combos    distinct kind x colour mode x CC mode x (MSB, mesh, SPD, ECD, 8-bit FB) (untextured kinds: no
 *                    colour mode / SPD / ECD)
 *   tex_classes      distinct colour modes of textured draws
 *   textures         distinct (CMDSRCA, CMDSIZE, colour mode, CMDCOLR) of textured draws
 *   fbs              distinct (TVMR, FBCR interlace bits, TVMD resolution bits)
 *   fb_switches      VDP1 swaps + erases
 *   transfers        VDP1 + VDP2 RAM pages (4 KB) recorded + colour-RAM versions
 *   d6_pages         VDP1 framebuffer pages (4 KB of the CPU view) the CPU read
 *   d7_pages         VDP1 + VDP2 RAM pages the CPU wrote that the renderer reads (recorded pages)
 *   host_draws_merged gx draws the render thread issued (VDP1 batches + destination copies + page / colour-RAM uploads
 *                    + layer and compose passes) */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "krcensus.h"
#include "core.h"
#include "vdp1.h"
#include "vdp2.h"
#ifdef KRONOS_GX2
#include "vdp_rec.h"
#endif

int krc_on;

/* ---- per-frame fields (emulation side) ---- */
enum {
	F_DRAWS, F_VERTS, F_STATE_V1, F_STATE_V2, F_ENTRIES, F_LISTS, F_NOCHANGE, F_COMBOS, F_TEXCLS, F_TEX, F_TEXBYTES,
	F_FBS, F_SWAPS, F_ERASES, F_BOXPX, F_DST, F_ENDTAB,
	F_MID_FLUSH, F_MID_V1, F_MID_HAZ, F_INTER_V1, F_INTER_HAZ, F_MID_V2,
	F_MID_TRUE, F_MID_TRUE_B, F_INTER_TRUE, F_INTER_TRUE_B,
	F_FB_READS, F_FB_PAGES, F_D10_V1, F_V2_LINES, F_V2_SAME,
	/* ring deltas */
	F_R_BYTES, F_R_EVENTS, F_R_V1, F_R_V2, F_R_CRAM, F_R_FBROWS, F_R_READBACK, F_R_WAITS, F_R_COST_NS,
	F_N
};
static const char *const fname[F_N] = {
	"draws", "vertices", "state_v1", "state_v2", "entries", "lists", "nochange", "combos", "tex_classes", "textures",
	"tex_bytes", "fbs", "swaps", "erases", "box_px", "dst_reads", "end_tables",
	"mid_flushes", "mid_v1_pages", "mid_v1_hazard", "inter_v1_pages", "inter_v1_hazard", "mid_v2_pages",
	"mid_true_ranges", "mid_true_bytes", "inter_true_ranges", "inter_true_bytes",
	"fb_reads", "fb_pages", "same_cmds", "v2_lines", "v2_same_lines",
	"ring_bytes", "ring_events", "v1_pages", "v2_pages", "cram_versions", "fb_cpu_rows", "readbacks", "full_waits",
	"rec_cost_ns"
};
static uint64_t cur[F_N], sum[F_N], mx[F_N];
static uint32_t frames, start_tag, gen;
static int in_window;
static struct krc_ring last_ring;
static int have_ring;

/* per-frame distinct sets: generation stamps */
#define NCOMBO (1u << 14)
static uint32_t combo_gen[NCOMBO];
static uint8_t combo_run[NCOMBO / 8];
#define NTEX 4096
static uint64_t tex_key[NTEX];
static uint32_t tex_gen[NTEX];
static uint32_t fbs_keys[8], fbs_n;
static uint32_t fbs_run_key[8], fbs_run_frames[8], fbs_run_n;
static uint32_t cur_tvmr, cur_fbcr, cur_tvmd;

/* VDP1 list state: pages the list's commands read (texture, look-up table, Gouraud table) */
static int in_list, list_cmds;
static uint32_t list_read[4], prev_list_read[4];
static uint32_t v2_seen[8];
static uint32_t prev_key[3];
static int have_prev_key;
static uint64_t fb_page_mask;
static uint32_t cls_mask;	/* colour modes of textured draws this frame */
/* the byte ranges each of the last two lists read (address, length, hash of the bytes then) */
#define NRANGE 8192
static struct { uint32_t addr, len, hash; } rng[2][NRANGE];
static unsigned rng_n[2], rng_cur;

/* D10: draw commands identical to the previous frame's at the same index */
#define NCMD 4096
static uint32_t cmd_hash[2][NCMD];
static unsigned cmd_n[2], cmd_cur;
/* VDP2 line registers, per line, last frame */
static uint32_t line_hash[270];
static unsigned line_n;

/* ---- run tables (window only) ---- */
static uint64_t mix_n[6][8][8], mix_px[6][8][8];
enum { FL_MSB, FL_MESH, FL_SPD, FL_ECD, FL_FB8, FL_GOURAUD, FL_N };
static uint64_t flag_n[FL_N];
static uint64_t texsz_n[7];	/* texels per textured draw: <=64, 256, 1024, 4096, 16384, 65536, more */
static uint64_t scr_frames[6], scr_bitmap[6], scr_cc[6][8];
static uint64_t mid_frames, haz_frames, inter_haz_frames, fbread_frames, true_frames, inter_true_frames;

/* ---- render side ---- */
#define RT_TYPES 32
static double rt_us[RT_TYPES], rt_present_us;
static uint64_t rt_events[RT_TYPES];
static uint32_t rt_frames, rt_composed;
static int rt_in_window, rt_have;
static uint64_t rt_last[4], rt_sum[4], rt_max[4];	/* gx draws, VDP1 draws, copies, end tables */
static uint64_t rt_feat[24], rt_layers[4], rt_other[16], rt_fmt[4][8], rt_cram_max_sum, rt_cram_max_max;

static inline unsigned popc(uint32_t v)
{
	return (unsigned)__builtin_popcount(v);
}

static void true_hazards(unsigned l, const uint32_t v1dirty[4], int f_ranges, int f_bytes);

static uint32_t fnv(const void *p, unsigned n)
{
	const uint8_t *b = (const uint8_t *)p;
	uint32_t h = 2166136261u;
	while (n--)
		h = (h ^ *b++) * 16777619u;
	return h;
}

void krc_reset(uint32_t start)
{
	memset(cur, 0, sizeof(cur));
	memset(sum, 0, sizeof(sum));
	memset(mx, 0, sizeof(mx));
	frames = 0;
	start_tag = start;
	gen = 1;
	in_window = 0;
	have_ring = 0;
	memset(combo_gen, 0, sizeof(combo_gen));
	memset(combo_run, 0, sizeof(combo_run));
	memset(tex_gen, 0, sizeof(tex_gen));
	fbs_n = fbs_run_n = 0;
	in_list = list_cmds = 0;
	memset(list_read, 0, sizeof(list_read));
	memset(prev_list_read, 0, sizeof(prev_list_read));
	memset(v2_seen, 0, sizeof(v2_seen));
	have_prev_key = 0;
	fb_page_mask = 0;
	cmd_n[0] = cmd_n[1] = cmd_cur = 0;
	line_n = 0;
	memset(mix_n, 0, sizeof(mix_n));
	memset(mix_px, 0, sizeof(mix_px));
	memset(flag_n, 0, sizeof(flag_n));
	memset(texsz_n, 0, sizeof(texsz_n));
	memset(scr_frames, 0, sizeof(scr_frames));
	memset(scr_bitmap, 0, sizeof(scr_bitmap));
	memset(scr_cc, 0, sizeof(scr_cc));
	mid_frames = haz_frames = inter_haz_frames = fbread_frames = true_frames = inter_true_frames = 0;
	rng_n[0] = rng_n[1] = rng_cur = 0;
	memset(rt_us, 0, sizeof(rt_us));
	memset(rt_events, 0, sizeof(rt_events));
	rt_present_us = 0;
	rt_frames = rt_composed = 0;
	rt_in_window = rt_have = 0;
	memset(rt_last, 0, sizeof(rt_last));
	memset(rt_sum, 0, sizeof(rt_sum));
	memset(rt_max, 0, sizeof(rt_max));
	memset(rt_feat, 0, sizeof(rt_feat));
	memset(rt_layers, 0, sizeof(rt_layers));
	memset(rt_other, 0, sizeof(rt_other));
	memset(rt_fmt, 0, sizeof(rt_fmt));
	rt_cram_max_sum = rt_cram_max_max = 0;
}

static void fbs_add(void)
{
	uint32_t k = (cur_tvmr & 0xF) | (cur_fbcr & 0xC) << 4 | (cur_tvmd & 0xC7) << 8, i;
	for (i = 0; i < fbs_n; i++)
		if (fbs_keys[i] == k)
			return;
	if (fbs_n < 8)
		fbs_keys[fbs_n++] = k;
}

/* ---- emulation side ---- */
void krc_frame(uint32_t tag, const struct krc_ring *r)
{
	unsigned i;
	if (have_ring) {
		cur[F_R_BYTES] = r->bytes - last_ring.bytes;
		cur[F_R_EVENTS] = r->events - last_ring.events;
		cur[F_R_V1] = r->v1_pages - last_ring.v1_pages;
		cur[F_R_V2] = r->v2_pages - last_ring.v2_pages;
		cur[F_R_CRAM] = r->cram_versions - last_ring.cram_versions;
		cur[F_R_FBROWS] = r->fb_rows - last_ring.fb_rows;
		cur[F_R_READBACK] = r->readbacks - last_ring.readbacks;
		cur[F_R_WAITS] = r->full_waits - last_ring.full_waits;
		cur[F_R_COST_NS] = (uint64_t)((r->cost_us - last_ring.cost_us) * 1000.0);
	}
	if (in_window && have_ring) {
		cur[F_FBS] = fbs_n;
		cur[F_FB_PAGES] = (unsigned)__builtin_popcountll(fb_page_mask);
		cur[F_TEXCLS] = popc(cls_mask);
		for (i = 0; i < fbs_n; i++) {
			uint32_t j;
			for (j = 0; j < fbs_run_n && fbs_run_key[j] != fbs_keys[i]; j++)
				;
			if (j == fbs_run_n && fbs_run_n < 8) {
				fbs_run_key[fbs_run_n] = fbs_keys[i];
				fbs_run_frames[fbs_run_n++] = 0;
			}
			if (j < 8)
				fbs_run_frames[j]++;
		}
		if (cur[F_MID_V1] || cur[F_MID_V2])
			mid_frames++;
		if (cur[F_MID_HAZ])
			haz_frames++;
		if (cur[F_INTER_HAZ])
			inter_haz_frames++;
		if (cur[F_FB_READS])
			fbread_frames++;
		if (cur[F_MID_TRUE])
			true_frames++;
		if (cur[F_INTER_TRUE])
			inter_true_frames++;
		for (i = 0; i < F_N; i++) {
			sum[i] += cur[i];
			if (cur[i] > mx[i])
				mx[i] = cur[i];
		}
		frames++;
	}
	last_ring = *r;
	have_ring = 1;
	memset(cur, 0, sizeof(cur));
	in_window = tag >= start_tag;
	gen++;
	fbs_n = 0;
	fbs_add();
	fb_page_mask = 0;
	cls_mask = 0;
}

void krc_list_begin(uint32_t tvmr, uint32_t fbcr, const uint32_t v1dirty[4])
{
	int i;
	cur_tvmr = tvmr;
	cur_fbcr = fbcr;
	fbs_add();
	for (i = 0; i < 4; i++) {
		cur[F_INTER_V1] += popc(v1dirty[i]);
		cur[F_INTER_HAZ] += popc(v1dirty[i] & prev_list_read[i]);
	}
	true_hazards(rng_cur, v1dirty, F_INTER_TRUE, F_INTER_TRUE_B);	/* the list before: its ranges */
	rng_cur ^= 1;
	rng_n[rng_cur] = 0;
	cmd_cur ^= 1;	/* D10: against the list before */
	cmd_n[cmd_cur] = 0;
	in_list = 1;
	list_cmds = 0;
	memset(list_read, 0, sizeof(list_read));
	have_prev_key = 0;
	cur[F_LISTS]++;
}

void krc_list_end(void)
{
	cur[F_ENTRIES]++;	/* the end entry */
	memcpy(prev_list_read, list_read, sizeof(list_read));
	in_list = 0;
}

/* the byte ranges a list's commands read, with a hash of their bytes then: a later write that changes them is a true
   hazard (page bits alone also count writes to other bytes of the page) */

static uint32_t ram_hash(uint32_t addr, uint32_t len)
{
	return fnv(Vdp1Ram + addr, len);
}

static void read_range(uint32_t addr, uint32_t bytes)
{
	uint32_t p, last;
	if (!bytes)
		return;
	addr &= 0x7FFFF;
	if (addr + bytes > 0x80000)
		bytes = 0x80000 - addr;
	p = addr >> 12;
	last = (addr + bytes - 1) >> 12;
	for (; p <= last; p++)
		list_read[(p & 127) >> 5] |= 1u << (p & 31);
	if (rng_n[rng_cur] < NRANGE) {
		unsigned k = rng_n[rng_cur]++;
		rng[rng_cur][k].addr = addr;
		rng[rng_cur][k].len = bytes;
		rng[rng_cur][k].hash = ram_hash(addr, bytes);
	}
}

/* ranges of list `l` on a dirty page whose bytes changed since they were read: counted, then re-hashed */
static void true_hazards(unsigned l, const uint32_t v1dirty[4], int f_ranges, int f_bytes)
{
	unsigned k;
	for (k = 0; k < rng_n[l]; k++) {
		uint32_t a = rng[l][k].addr, n = rng[l][k].len, p, last = (a + n - 1) >> 12, h;
		int hit = 0;
		for (p = a >> 12; p <= last && !hit; p++)
			hit = (v1dirty[p >> 5] >> (p & 31)) & 1;
		if (!hit)
			continue;
		h = ram_hash(a, n);
		if (h != rng[l][k].hash) {
			cur[f_ranges]++;
			cur[f_bytes] += n;
			rng[l][k].hash = h;
		}
	}
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static uint64_t seg_px(int ax, int ay, int bx, int by)
{
	int dx = ax > bx ? ax - bx : bx - ax, dy = ay > by ? ay - by : by - ay;
	return (uint64_t)imax(dx, dy) + 1;
}

/* krc_vdp1_cmd, S2: pages written since the last command of this list (flushed now, before this command is recorded) */
static void cmd_list_dirty(const uint32_t v1dirty[4], const uint32_t v2dirty[8])
{
	int i;
	if (in_list && list_cmds > 0) {
		unsigned n = 0, hz = 0, n2 = 0;
		for (i = 0; i < 4; i++) {
			n += popc(v1dirty[i]);
			hz += popc(v1dirty[i] & list_read[i]);
		}
		for (i = 0; i < 8; i++)
			n2 += popc(v2dirty[i] & ~v2_seen[i]);
		if (n) {
			cur[F_MID_FLUSH]++;
			true_hazards(rng_cur, v1dirty, F_MID_TRUE, F_MID_TRUE_B);
			true_hazards(rng_cur ^ 1, v1dirty, F_INTER_TRUE, F_INTER_TRUE_B);	/* the list before, still read by a lagging GPU */
		}
		cur[F_MID_V1] += n;
		cur[F_MID_HAZ] += hz;
		cur[F_MID_V2] += n2;
	}
	for (i = 0; i < 8; i++)
		v2_seen[i] |= v2dirty[i];
	list_cmds++;
}

/* krc_vdp1_cmd: a textured command's texture (one per key in the frame), its size class */
static void cmd_texture(const vdp1cmd_struct *c, uint32_t w, uint32_t h, uint32_t cm)
{
	uint64_t tk = (uint64_t)(c->CMDSRCA & 0xFFFF) | (uint64_t)(c->CMDSIZE & 0x3FFF) << 16 | (uint64_t)cm << 30 |
		      (uint64_t)(c->CMDCOLR & 0xFFFF) << 33 | 1ull << 63;
	uint32_t s = (fnv(&tk, 8) & (NTEX - 1)), k;
	static const uint8_t bpp[8] = { 4, 4, 8, 8, 8, 16, 16, 16 };
	uint32_t texels = w * h, b;
	for (k = 0; k < NTEX; k++, s = (s + 1) & (NTEX - 1)) {
		if (tex_gen[s] != gen) {
			tex_gen[s] = gen;
			tex_key[s] = tk;
			cur[F_TEX]++;
			cur[F_TEXBYTES] += texels * bpp[cm] / 8;
			break;
		}
		if (tex_key[s] == tk)
			break;
	}
	cls_mask |= 1u << cm;
	if (in_window) {
		for (b = 0; b < 6 && texels > (64u << (2 * b)); b++)
			;
		texsz_n[b]++;
	}
}

/* krc_vdp1_cmd: covered pixels: the bounding box in the system clip, or the line lengths */
static uint64_t cmd_pixels(int kind, const vdp1cmd_struct *c, int sx2, int sy2)
{
	uint64_t px;
	if (kind == 5)
		px = seg_px(c->CMDXA, c->CMDYA, c->CMDXB, c->CMDYB);
	else if (kind == 4)
		px = seg_px(c->CMDXA, c->CMDYA, c->CMDXB, c->CMDYB) + seg_px(c->CMDXB, c->CMDYB, c->CMDXC, c->CMDYC) +
		     seg_px(c->CMDXC, c->CMDYC, c->CMDXD, c->CMDYD) + seg_px(c->CMDXD, c->CMDYD, c->CMDXA, c->CMDYA);
	else {
		int x0 = imax(imin(imin(c->CMDXA, c->CMDXB), imin(c->CMDXC, c->CMDXD)), 0);
		int y0 = imax(imin(imin(c->CMDYA, c->CMDYB), imin(c->CMDYC, c->CMDYD)), 0);
		int x1 = imin(imax(imax(c->CMDXA, c->CMDXB), imax(c->CMDXC, c->CMDXD)), sx2);
		int y1 = imin(imax(imax(c->CMDYA, c->CMDYB), imax(c->CMDYC, c->CMDYD)), sy2);
		px = (x1 >= x0 && y1 >= y0) ? (uint64_t)(x1 - x0 + 1) * (uint64_t)(y1 - y0 + 1) : 0;
	}
	return px;
}

/* krc_vdp1_cmd, D10: is the command the one at its place in the list before */
static void cmd_d10(const vdp1cmd_struct *c)
{
	uint32_t hsh = fnv(c, 15 * 4);	/* CMDCTRL .. CMDGRDA */
	unsigned n = cmd_n[cmd_cur];
	if (n < NCMD) {
		if (n < cmd_n[cmd_cur ^ 1] && cmd_hash[cmd_cur ^ 1][n] == hsh)
			cur[F_D10_V1]++;
		cmd_hash[cmd_cur][n] = hsh;
		cmd_n[cmd_cur] = n + 1;
	}
}

void krc_vdp1_cmd(int kind, const void *cmdp, int sx2, int sy2, int fb8, const uint32_t v1dirty[4],
		  const uint32_t v2dirty[8])
{
	const vdp1cmd_struct *c = (const vdp1cmd_struct *)cmdp;
	uint32_t pmod = c->CMDPMOD, cm = (pmod >> 3) & 7, cc = pmod & 7;
	int textured = kind <= 2;	/* VREC_K_NORMAL, SCALED, DISTORTED */
	uint32_t key, w = ((c->CMDSIZE >> 8) & 0x3F) * 8, h = c->CMDSIZE & 0xFF;
	uint64_t px;
	cmd_list_dirty(v1dirty, v2dirty);
	/* what this command reads in VDP1 RAM */
	if (textured) {
		static const uint8_t bpp[8] = { 4, 4, 8, 8, 8, 16, 16, 16 };
		read_range(c->CMDSRCA * 8, w * h * bpp[cm] / 8);
		if (cm == 1)
			read_range(c->CMDCOLR * 8, 32);
	}
	if (cc & 4)
		read_range(c->CMDGRDA * 8, 8);

	cur[F_DRAWS]++;
	cur[F_VERTS] += kind == 4 ? 8 : kind == 5 ? 2 : 4;	/* VREC_K_POLYLINE, VREC_K_LINE */
	if (have_prev_key && prev_key[0] == (uint32_t)kind && prev_key[1] == pmod && prev_key[2] == c->CMDCOLR)
		cur[F_NOCHANGE]++;
	prev_key[0] = (uint32_t)kind;
	prev_key[1] = pmod;
	prev_key[2] = c->CMDCOLR;
	have_prev_key = 1;
	/* shader combination */
	key = (uint32_t)kind << 11 | (textured ? cm : 0) << 8 | cc << 5 | ((pmod >> 15) & 1) << 4 | ((pmod >> 8) & 1) << 3 |
	      (textured ? ((pmod >> 6) & 1) << 2 | ((pmod >> 7) & 1) << 1 : 0) | (fb8 ? 1 : 0);
	key &= NCOMBO - 1;
	if (combo_gen[key] != gen) {
		combo_gen[key] = gen;
		cur[F_COMBOS]++;
	}
	/* D5: destination reads (gxr_vdp1.c: MSB on, else on a 16-bit framebuffer shadow / half-transparency), end codes */
	if ((pmod & 0x8000) || (!fb8 && (cc == 1 || cc == 3 || cc == 7)))
		cur[F_DST]++;
	if (textured && !(pmod & 0x80))
		cur[F_ENDTAB]++;
	/* textures */
	if (textured && w && h)
		cmd_texture(c, w, h, cm);
	px = cmd_pixels(kind, c, sx2, sy2);
	cur[F_BOXPX] += px;
	/* D10 */
	cmd_d10(c);
	if (in_window) {
		mix_n[kind][textured ? cm : 0][cc]++;
		mix_px[kind][textured ? cm : 0][cc] += px;
		flag_n[FL_MSB] += (pmod >> 15) & 1;
		flag_n[FL_MESH] += (pmod >> 8) & 1;
		flag_n[FL_SPD] += textured ? (pmod >> 6) & 1 : 0;
		flag_n[FL_ECD] += textured ? (pmod >> 7) & 1 : 0;
		flag_n[FL_FB8] += fb8 ? 1 : 0;
		flag_n[FL_GOURAUD] += (cc >> 2) & 1;
		combo_run[key >> 3] |= 1u << (key & 7);
	}
}

void krc_vdp1_state(void)
{
	cur[F_STATE_V1]++;
}

void krc_vdp1_entry(void)
{
	cur[F_ENTRIES]++;
}

void krc_vdp1_erase(void)
{
	cur[F_ERASES]++;
}

void krc_vdp1_swap(void)
{
	cur[F_SWAPS]++;
}

void krc_fb_read(uint32_t addr)
{
	cur[F_FB_READS]++;
	fb_page_mask |= 1ull << (((addr & 0x3FFFF) >> 12) & 63);
}

void krc_vdp2_frame(const void *lines, unsigned n, unsigned tvmd)
{
	const Vdp2 *l = (const Vdp2 *)lines;
	unsigned i, on = 0, s;
	uint32_t h0 = 0;
	cur_tvmd = tvmd;
	fbs_add();
	memset(v2_seen, 0, sizeof(v2_seen));	/* the page flush before this cleared the dirty bits */
	if (n > 270)
		n = 270;
	for (i = 0; i < n; i++) {
		uint32_t h = fnv(&l[i], sizeof(Vdp2));
		if (i == 0)
			h0 = h;
		else if (h != h0)
			cur[F_STATE_V2]++;
		if (i < line_n && line_hash[i] == h)
			cur[F_V2_SAME]++;
		line_hash[i] = h;
		on |= l[i].BGON & 0x3F;
	}
	line_n = n;
	cur[F_V2_LINES] += n;
	if (!in_window || !n)
		return;
	for (s = 0; s < 6; s++) {
		unsigned bm = 0, cc = 0;
		if (!(on & (1u << s)))
			continue;
		for (i = 0; i < n && !(l[i].BGON & (1u << s)); i++)
			;
		if (i == n)
			i = 0;
		switch (s) {	/* CHCTLA / CHCTLB: bitmap enable, character colour number */
		case 0: bm = (l[i].CHCTLA >> 1) & 1; cc = (l[i].CHCTLA >> 4) & 7; break;
		case 1: bm = (l[i].CHCTLA >> 9) & 1; cc = (l[i].CHCTLA >> 12) & 3; break;
		case 2: cc = (l[i].CHCTLB >> 1) & 1; break;
		case 3: cc = (l[i].CHCTLB >> 5) & 1; break;
		case 4: bm = (l[i].CHCTLB >> 9) & 1; cc = (l[i].CHCTLB >> 12) & 7; break;
		default: break;	/* RBG1 uses NBG0's registers */
		}
		scr_frames[s]++;
		scr_bitmap[s] += bm;
		scr_cc[s][cc]++;
	}
}

/* ---- render side ---- */
void krc_rt_frame(uint32_t tag, uint64_t gx_draws, uint64_t v1_draws, uint64_t v1_copies, uint64_t v1_endtabs)
{
	const uint64_t now[4] = { gx_draws, v1_draws, v1_copies, v1_endtabs };
	int i;
	if (rt_have && rt_in_window) {
		for (i = 0; i < 4; i++) {
			uint64_t d = now[i] - rt_last[i];
			rt_sum[i] += d;
			if (d > rt_max[i])
				rt_max[i] = d;
		}
		rt_frames++;
	}
	memcpy(rt_last, now, sizeof(now));
	rt_have = 1;
	rt_in_window = tag >= start_tag;
}

void krc_rt_event(int type, double us)
{
	if (!rt_in_window || type < 0 || type >= RT_TYPES)
		return;
	rt_us[type] += us;
	rt_events[type]++;
}

void krc_rt_compose(const struct krc_compose *c, double present_us)
{
	int i;
	if (!rt_in_window)
		return;
	rt_composed++;
	rt_present_us += present_us;
	for (i = 0; i < 24; i++)
		rt_feat[i] += (c->feat >> i) & 1;
	for (i = 0; i < 4; i++)
		if (c->layers & (1u << i)) {
			rt_layers[i]++;
			rt_fmt[i][c->fmt[i] & 7]++;
		}
	for (i = 0; i < 16; i++)
		rt_other[i] += (c->other >> i) & 1;
	rt_cram_max_sum += c->cram_max;
	if (c->cram_max > rt_cram_max_max)
		rt_cram_max_max = c->cram_max;
}

/* ---- report ---- */
static void outf(void (*out)(const char *), const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void outf(void (*out)(const char *), const char *fmt, ...)
{
	char b[900];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	out(b);
}

static double mean(int f)
{
	return frames ? (double)sum[f] / frames : 0.0;
}

typedef void (*krc_out)(const char *line);

/* krc_report: the summary lines, every field's mean and max */
static void rep_fields(const char *L, krc_out out, double R)
{
	const double draws = mean(F_DRAWS);
	char s[800];
	unsigned len, i;

	outf(out, "census guest=saturn dump=%s draws=%.1f vertices=%.1f state_cmds=%.1f cmds_per_draw=%.2f "
		  "nochange_draws=%.1f shader_combos=%.1f tex_classes=%.2f textures=%.1f fbs=%.2f fb_switches=%.2f "
		  "transfers=%.1f", L, draws, mean(F_VERTS), mean(F_STATE_V1) + mean(F_STATE_V2),
	     draws > 0 ? mean(F_ENTRIES) / draws : 0.0, mean(F_NOCHANGE),
	     mean(F_COMBOS), mean(F_TEXCLS), mean(F_TEX), mean(F_FBS),
	     mean(F_SWAPS) + mean(F_ERASES), mean(F_R_V1) + mean(F_R_V2) + mean(F_R_CRAM));
	outf(out, "census guest=saturn dump=%s d6_pages=%.2f d7_pages=%.1f host_draws_merged=%.1f", L, mean(F_FB_PAGES),
	     mean(F_R_V1) + mean(F_R_V2), rt_frames ? (double)rt_sum[0] / R : -1.0);
	outf(out, "CENSUS %s window frames=%u from=%u rt_frames=%u composed=%u", L, frames, start_tag, rt_frames,
	     rt_composed);
	/* all fields: mean and max */
	len = 0;
	s[0] = 0;
	for (i = 0; i < F_N; i++) {
		len += snprintf(s + len, sizeof(s) - len, " %s=%.2f/%llu", fname[i], mean(i), (unsigned long long)mx[i]);
		if (len > 600 || i == F_N - 1) {
			outf(out, "CENSUS %s fields(mean/max)%s", L, s);
			len = 0;
			s[0] = 0;
		}
	}
}

/* krc_report, S1: the VDP1 mix, top rows by draws; textures */
static void rep_s1(const char *L, krc_out out, double F)
{
	static const char *const kname[6] = { "normal", "scaled", "distorted", "polygon", "polyline", "line" };
	static const char *const ccname[8] = { "replace", "shadow", "halflum", "halftrans", "gour", "gour_r5", "gour_hl",
					       "gour_ht" };
	uint64_t px_all = 0, n_all = 0;
	unsigned i, k, m, c, combos_run = 0;
	struct { uint64_t n, px; unsigned k, m, c; } top[12];
	unsigned ntop = 0;

	for (i = 0; i < NCOMBO / 8; i++)
		combos_run += popc(combo_run[i]);
	/* S1: the VDP1 mix, top rows by draws */
	for (k = 0; k < 6; k++)
		for (m = 0; m < 8; m++)
			for (c = 0; c < 8; c++) {
				uint64_t n = mix_n[k][m][c];
				n_all += n;
				px_all += mix_px[k][m][c];
				if (!n)
					continue;
				if (ntop < 12)	/* keep the 12 largest: else replace the smallest kept row */
					i = ntop++;
				else {
					unsigned j;
					for (i = 0, j = 1; j < 12; j++)
						if (top[j].n < top[i].n)
							i = j;
					if (top[i].n >= n)
						continue;
				}
				top[i].n = n;
				top[i].px = mix_px[k][m][c];
				top[i].k = k;
				top[i].m = m;
				top[i].c = c;
			}
	for (i = 1; i < ntop; i++) {	/* largest first */
		unsigned j;
		for (j = i; j > 0 && top[j - 1].n < top[j].n; j--) {
			const __typeof__(top[0]) t = top[j];
			top[j] = top[j - 1];
			top[j - 1] = t;
		}
	}
	outf(out, "CENSUS %s s1 draws_run=%llu box_px_run=%llu combos_run=%u flags msb=%.3f mesh=%.3f spd=%.3f ecd=%.3f "
		  "fb8=%.3f gouraud=%.3f (share of draws)", L, (unsigned long long)n_all, (unsigned long long)px_all,
	     combos_run, n_all ? (double)flag_n[FL_MSB] / n_all : 0.0, n_all ? (double)flag_n[FL_MESH] / n_all : 0.0,
	     n_all ? (double)flag_n[FL_SPD] / n_all : 0.0, n_all ? (double)flag_n[FL_ECD] / n_all : 0.0,
	     n_all ? (double)flag_n[FL_FB8] / n_all : 0.0, n_all ? (double)flag_n[FL_GOURAUD] / n_all : 0.0);
	for (i = 0; i < ntop; i++)
		outf(out, "CENSUS %s s1 kind=%s cmode=%u cc=%s draws=%.4f px=%.4f per_frame=%.1f px_per_draw=%.0f", L,
		     kname[top[i].k], top[i].m, ccname[top[i].c], n_all ? (double)top[i].n / n_all : 0.0,
		     px_all ? (double)top[i].px / px_all : 0.0, top[i].n / F, (double)top[i].px / top[i].n);
	{
		uint64_t cmn[8] = { 0 };
		for (k = 0; k < 3; k++)
			for (m = 0; m < 8; m++)
				for (c = 0; c < 8; c++)
					cmn[m] += mix_n[k][m][c];
		outf(out, "CENSUS %s tex cmode0=%llu cmode1=%llu cmode2=%llu cmode3=%llu cmode4=%llu cmode5=%llu "
			  "texels<=64=%llu <=256=%llu <=1K=%llu <=4K=%llu <=16K=%llu <=64K=%llu more=%llu textures=%.1f "
			  "tex_kb=%.1f", L, (unsigned long long)cmn[0], (unsigned long long)cmn[1], (unsigned long long)cmn[2],
		     (unsigned long long)cmn[3], (unsigned long long)cmn[4], (unsigned long long)cmn[5],
		     (unsigned long long)texsz_n[0], (unsigned long long)texsz_n[1], (unsigned long long)texsz_n[2],
		     (unsigned long long)texsz_n[3], (unsigned long long)texsz_n[4], (unsigned long long)texsz_n[5],
		     (unsigned long long)texsz_n[6], mean(F_TEX), mean(F_TEXBYTES) / 1024.0);
	}
}

/* krc_report, S2-S5, D5, D10, framebuffers, the ring */
static void rep_s2_s5(const char *L, krc_out out, double F, double R)
{
	static const char *const featname[24] = { "cell", "bitmap", "nbg23", "zoom", "lscroll", "lzoom", "vcscroll",
		"mosaic", "spprio", "spcc", "lncl", "window", "spwin", "ccwin", "cc", "ccadd", "ccext", "offset", "backln",
		"shadow", "2x2", "pn1", "delay", "lnwin" };
	static const char *const scrname[6] = { "nbg0", "nbg1", "nbg2", "nbg3", "rbg0", "rbg1" };
	const double draws = mean(F_DRAWS);
	char s[800];
	unsigned len, i, c;

	/* S2: the memory-model table */
	outf(out, "CENSUS %s s2 lists=%.2f mid_flushes=%.2f mid_v1_pages=%.2f mid_v1_hazard=%.2f mid_v2_pages=%.2f "
		  "inter_v1_pages=%.2f inter_v1_hazard=%.2f frames_mid=%llu frames_hazard=%llu frames_inter_hazard=%llu "
		  "max mid_v1=%llu hazard=%llu inter_hazard=%llu", L, mean(F_LISTS), mean(F_MID_FLUSH), mean(F_MID_V1),
	     mean(F_MID_HAZ), mean(F_MID_V2), mean(F_INTER_V1), mean(F_INTER_HAZ), (unsigned long long)mid_frames,
	     (unsigned long long)haz_frames, (unsigned long long)inter_haz_frames, (unsigned long long)mx[F_MID_V1],
	     (unsigned long long)mx[F_MID_HAZ], (unsigned long long)mx[F_INTER_HAZ]);
	outf(out, "CENSUS %s s2 true (bytes a command read, changed later in its list = mid; bytes the list before read, changed up to the end of this list = inter) mid_ranges=%.2f mid_bytes=%.0f inter_ranges=%.2f "
		  "inter_bytes=%.0f frames_mid_true=%llu frames_inter_true=%llu max mid_bytes=%llu inter_bytes=%llu", L,
	     mean(F_MID_TRUE), mean(F_MID_TRUE_B), mean(F_INTER_TRUE), mean(F_INTER_TRUE_B), (unsigned long long)true_frames,
	     (unsigned long long)inter_true_frames, (unsigned long long)mx[F_MID_TRUE_B], (unsigned long long)mx[F_INTER_TRUE_B]);
	/* S3: VDP2 screens on, cell vs bitmap, colour number */
	len = 0;
	s[0] = 0;
	for (i = 0; i < 6; i++) {
		if (!scr_frames[i])
			continue;
		len += snprintf(s + len, sizeof(s) - len, " %s=%.2f bitmap=%.2f cc", scrname[i], scr_frames[i] / F,
				(double)scr_bitmap[i] / scr_frames[i]);
		for (c = 0; c < 8; c++)
			if (scr_cc[i][c])
				len += snprintf(s + len, sizeof(s) - len, ":%u=%.2f", c, (double)scr_cc[i][c] / scr_frames[i]);
	}
	outf(out, "CENSUS %s s3 (frames on; cc: CHCTL colour number code)%s", L, s);
	/* S4: features of composed frames (gxr_int.h GXR_F_*), layers drawn */
	len = 0;
	s[0] = 0;
	for (i = 0; i < 24; i++)
		if (rt_feat[i])
			len += snprintf(s + len, sizeof(s) - len, " %s=%.2f", featname[i],
					rt_composed ? (double)rt_feat[i] / rt_composed : 0.0);
	for (i = 0; i < 4; i++)
		if (rt_layers[i]) {
			len += snprintf(s + len, sizeof(s) - len, " drawn_nbg%u=%.2f fmt", i, (double)rt_layers[i] / rt_composed);
			for (c = 0; c < 8; c++)
				if (rt_fmt[i][c])
					len += snprintf(s + len, sizeof(s) - len, ":%u=%.2f", c, (double)rt_fmt[i][c] / rt_layers[i]);
		}
	len += snprintf(s + len, sizeof(s) - len, " other");
	for (i = 0; i < 16; i++)
		if (rt_other[i])
			len += snprintf(s + len, sizeof(s) - len, ":%x=%.2f", 1u << i, (double)rt_other[i] / rt_composed);
	outf(out, "CENSUS %s s4 (share of composed frames)%s", L, s);
	/* S5 */
	outf(out, "CENSUS %s s5 v2_lines=%.1f lines_differ_from_line0=%.1f (max %llu) cram_versions=%.2f (max %llu) "
		  "cram_max_row=%.2f (max %llu)", L, mean(F_V2_LINES), mean(F_STATE_V2), (unsigned long long)mx[F_STATE_V2],
	     mean(F_R_CRAM), (unsigned long long)mx[F_R_CRAM], rt_composed ? (double)rt_cram_max_sum / rt_composed : 0.0,
	     (unsigned long long)rt_cram_max_max);
	/* D5, D10, framebuffers */
	outf(out, "CENSUS %s d5 dst_reads=%.2f end_tables=%.2f gx_copies=%.2f gx_endtab_loads=%.2f", L, mean(F_DST),
	     mean(F_ENDTAB), rt_frames ? (double)rt_sum[2] / R : -1.0, rt_frames ? (double)rt_sum[3] / R : -1.0);
	outf(out, "CENSUS %s d10 same_vdp1_cmds=%.1f of %.1f v2_same_lines=%.1f of %.1f", L, mean(F_D10_V1), draws,
	     mean(F_V2_SAME), mean(F_V2_LINES));
	len = 0;
	s[0] = 0;
	for (i = 0; i < fbs_run_n; i++)
		len += snprintf(s + len, sizeof(s) - len, " %05x:%.2f", fbs_run_key[i], fbs_run_frames[i] / F);
	outf(out, "CENSUS %s fb swaps=%.2f erases=%.2f fb_reads=%.1f fb_pages=%.2f (max %llu) frames_with_reads=%llu "
		  "readbacks=%.2f fb_cpu_rows=%.1f modes(tvmr|fbcr<<4|tvmd<<8: share)%s", L, mean(F_SWAPS), mean(F_ERASES),
	     mean(F_FB_READS), mean(F_FB_PAGES), (unsigned long long)mx[F_FB_PAGES], (unsigned long long)fbread_frames,
	     mean(F_R_READBACK), mean(F_R_FBROWS), s);
	outf(out, "CENSUS %s ring kb=%.1f (max %.1f) events=%.1f full_waits=%.2f rec_cost_ms=%.3f (max %.3f)", L,
	     mean(F_R_BYTES) / 1024.0, mx[F_R_BYTES] / 1024.0, mean(F_R_EVENTS), mean(F_R_WAITS),
	     mean(F_R_COST_NS) / 1e6, mx[F_R_COST_NS] / 1e6);
}

/* krc_report, S6: render-thread time per frame by event type (core 0 on the Wii U), present wait apart */
static void rep_s6(const char *L, krc_out out, double R)
{
#ifdef KRONOS_GX2
	char s[800];
	unsigned len, i;
	static const struct { int t; const char *n; } ty[] = {
		{ VREC_VDP1_PAGES, "v1_pages" }, { VREC_VDP1_CMD, "v1_cmds" }, { VREC_VDP1_CLIP, "v1_clip" },
		{ VREC_VDP1_LOCAL, "v1_local" }, { VREC_VDP1_ERASE, "v1_erase" }, { VREC_VDP1_SWAP, "v1_swap" },
		{ VREC_VDP1_FB_CPU, "v1_fbcpu" }, { VREC_VDP2_PAGES, "v2_pages" }, { VREC_VDP2_FRAME, "v2_frame" },
		{ VREC_CRAM_VERSION, "cram" }, { VREC_COMPOSE, "compose" }, { VREC_FRAME, "frame" },
		{ VREC_VDP1_LIST_BEGIN, "list" }, { VREC_VDP1_LIST_END, "list_end" }, { VREC_INVALIDATE_ALL, "inval" },
		{ VREC_READBACK, "readback" },
	};
	double tot = 0;
	len = 0;
	s[0] = 0;
	for (i = 0; i < RT_TYPES; i++)
		tot += rt_us[i];
	for (i = 0; i < sizeof(ty) / sizeof(ty[0]); i++) {
		double us = rt_us[ty[i].t];
		if (ty[i].t == VREC_COMPOSE)
			us -= rt_present_us;
		if (rt_events[ty[i].t])
			len += snprintf(s + len, sizeof(s) - len, " %s=%.3f", ty[i].n, us / 1000.0 / R);
	}
	outf(out, "CENSUS %s s6 rt_ms_per_frame busy=%.3f present_wait=%.3f%s host_draws=%.1f (max %llu) vdp1_draws=%.1f "
		  "(max %llu)", L, tot / 1000.0 / R, rt_present_us / 1000.0 / R, s, (double)rt_sum[0] / R,
	     (unsigned long long)rt_max[0], (double)rt_sum[1] / R, (unsigned long long)rt_max[1]);
#else
	(void)L;
	(void)out;
	(void)R;
#endif
}

void krc_report(const char *L, void (*out)(const char *line))
{
	const double F = frames ? (double)frames : 1.0, R = rt_frames ? (double)rt_frames : 1.0;

	rep_fields(L, out, R);
	rep_s1(L, out, F);
	rep_s2_s5(L, out, F, R);
	rep_s6(L, out, R);
}
