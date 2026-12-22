/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_vdp1: VDP1 on the GPU, render thread (wiiu/DESIGN-WiiU.md).
 *
 * GPU copies, written only by draws: VDP1 RAM in an RGBA8 target of 1024 x 128 texels (one 4 KB page per row, Saturn
 * byte order, the same row upload as VDP2 RAM), and the two framebuffers (RGBA8 1024 x 512, texel = 0, 0, code >> 8,
 * code & 0xFF: the raw 16-bit pixel codes Kronos keeps; the compositor resolves sprite types, priority and colour
 * calculation). A CPU shadow of VDP1 RAM serves the end-code tables.
 *
 * Commands as Kronos's compute renderer sees them (KR vdp1_compute.c vdp1_add / drawQuad / drawLine, programs in
 * vdp1_prog_compute.h): sprites and polygons cover their bounding box (clipped to the system clip) and the fragment
 * shader decides per pixel: axis-aligned rectangles (normal and scaled sprites) with Kronos's exact texel mapping
 * (u = (k + 0.5) / (L + 1) along each line), other quads by inverse bilinear mapping plus Kronos's line test on the four
 * edges; lines and polyline segments by Kronos's isOnLine test. Texels decoded from VDP1 RAM in the shader (colour
 * modes 0-5, SPD, end codes, flips), then the colour calculation on the code (replace, shadow, half-luminance,
 * half-transparency, Gouraud and combinations, MSB on), mesh, user and system clip, 8-bit framebuffer. Commands that
 * read the destination (MSB on, shadow, half-transparency) first copy their box into a second texture (one copy per
 * command: a later step could group them). Up to 64 other commands share one draw (per-command values in the uniform block, the
 * command index in the vertex).
 *
 * Kronos behaviours kept: a command whose clipped top-left corner sits on the system clip's right or bottom edge is not
 * drawn; end codes end a texture row at its third end code; colour-calculation mode 5 draws nothing; an RGB dot with
 * MSB 0 is transparent unless SPD; shadow / half-transparency on a non-RGB destination write the sprite's colour. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core.h"
#include "vdp1.h"
#include "gxr_int.h"
#include "gxr_gpu.h"
#include "vdp_rec.h"

#define FB_W 1024
#define FB_H 512
#define BATCH 64	/* commands (line segments count one each) per draw */
#define CV 10		/* vec4 per command in the uniform block */
#define UB_END 4	/* floats: u_size, then u_end[64] (256 floats), then u_cmd */
#define UB_CMD (4 + 256)

struct gxr_vdp1_stats gxr_vdp1_stats;

static gxc_prog *p_draw, *p_fill;
static gxc_tex *t_ram, *t_fb[2], *t_dst;
static uint8_t ram[0x80000];		/* VDP1 RAM shadow, Saturn byte order */
static uint32_t page_gen[128], gen_now;

int gxr_vdp1_init(void)
{
	int i;
	p_draw = gxr_prog(GXR_P_VDP1_DRAW);	/* programs: gxr_shaders.c */
	p_fill = gxr_prog(GXR_P_VDP1_FILL);
	t_ram = gxc_tex_create(1024, 128, GXC_RGBA8, GXC_TEX_TARGET);
	for (i = 0; i < 2; i++)
		t_fb[i] = gxc_tex_create(FB_W, FB_H, GXC_RGBA8, GXC_TEX_TARGET);
	t_dst = gxc_tex_create(FB_W, FB_H, GXC_RGBA8, GXC_TEX_TARGET);
	if (!p_draw || !p_fill || !t_ram || !t_fb[0] || !t_fb[1] || !t_dst)
		return 0;
	/* GL textures start undefined: every target starts as code 0 (transparent) */
	for (i = 0; i < 2; i++) {
		gxc_set_target(t_fb[i]);
		gxc_clear(0.0f, 0.0f, 0.0f, 0.0f);
	}
	gxc_set_target(t_ram);
	gxc_clear(0.0f, 0.0f, 0.0f, 0.0f);
	return 1;
}

gxc_tex *gxr_vdp1_fb(unsigned frame)
{
	return t_fb[frame & 1];
}

/* ---- the batch ---- */
#define VF 8			/* floats per vertex: x, y, command slot, line index (-1 box), L.x, L.y, R.x, R.y */
#define VMAX (6 * 2048)		/* vertices per draw */
static float ub[UB_CMD + BATCH * CV * 4];
static float vtx[VMAX * VF];
static unsigned nb, nv;
static int batch_frame, batch_dst;
static float cur_c[CV][4];	/* the command being added (re-entered when its lines overflow a draw) */
static float cur_ci;

void gxr_vdp1_flush(void)
{
	float *v;
	if (!nb)
		return;
	gxc_set_target(t_fb[batch_frame]);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p_draw);
	gxc_bind_tex(0, t_ram);
	gxc_bind_tex(1, batch_dst ? t_dst : t_ram);
	ub[0] = (float)FB_W;
	ub[1] = (float)FB_H;
	ub[2] = ub[3] = 0.0f;
	gxc_uniforms(ub, (UB_CMD + nb * CV * 4) * sizeof(float));
	if (nv) {
		v = (float *)gxc_vtx_alloc(nv * VF * sizeof(float));
		memcpy(v, vtx, nv * VF * sizeof(float));
		gxc_draw_triangles(v, nv);
		gxr_vdp1_stats.draws++;
	}
	nb = nv = 0;
	batch_dst = 0;
}

/* a command's slot in the batch; the box x0..x1, y0..y1 is what a destination read copies */
static void cmd_begin(const float c[CV][4], int x0, int y0, int x1, int y1, int frame, int need_dst, const float *endtab)
{
	if (nb && (frame != batch_frame || nb >= BATCH || need_dst || endtab))
		gxr_vdp1_flush();
	if (need_dst) {
		gxc_copy_rect(t_dst, x0, y0, t_fb[frame], x0, y0, x1 - x0 + 1, y1 - y0 + 1);
		gxr_vdp1_stats.copies++;
	}
	if (endtab) {
		memcpy(ub + UB_END, endtab, 256 * sizeof(float));
		gxr_vdp1_stats.endtabs++;
	}
	memcpy(cur_c, c, sizeof(cur_c));
	memcpy(ub + UB_CMD + nb * CV * 4, c, CV * 4 * sizeof(float));
	cur_ci = (float)nb;
	nb++;
	batch_frame = frame;
	batch_dst = need_dst;
}

static void cmd_end(int alone)
{
	if (alone)
		gxr_vdp1_flush();
}

/* room for n more vertices of the current command: a full draw is issued and the command re-entered as slot 0 (the
   end table stays in the uniform data, a destination copy stays valid: it holds the frame before the command) */
static void vtx_room(unsigned n)
{
	int dst = batch_dst;
	if (nv + n <= VMAX)
		return;
	gxr_vdp1_flush();
	memcpy(ub + UB_CMD, cur_c, CV * 4 * sizeof(float));
	cur_ci = 0.0f;
	nb = 1;
	batch_dst = dst;
}

static void put_tri2(const float xy[4][2], float line, const float lr[4])
{
	static const int order[6] = { 0, 1, 2, 0, 2, 3 };
	float *q;
	int i;
	vtx_room(6);
	q = vtx + nv * VF;
	for (i = 0; i < 6; i++, q += VF) {
		q[0] = xy[order[i]][0];
		q[1] = xy[order[i]][1];
		q[2] = cur_ci;
		q[3] = line;
		q[4] = lr[0];
		q[5] = lr[1];
		q[6] = lr[2];
		q[7] = lr[3];
	}
	nv += 6;
}

/* the whole box x0..x1, y0..y1 (rectangles, line commands) */
static void put_box(int x0, int y0, int x1, int y1)
{
	const float xy[4][2] = { { (float)x0, (float)y0 }, { (float)x1 + 1.0f, (float)y0 },
				 { (float)x1 + 1.0f, (float)y1 + 1.0f }, { (float)x0, (float)y1 + 1.0f } };
	const float z[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	put_tri2(xy, -1.0f, z);
}

/* one drawQuad line L-R: a band 2 pixels each side of the ideal line along its major axis (Kronos's isOnLine and
   onChangeAliased dots lie within 1.5 of it), the line's bounding box along the major axis */
static void put_line(int idx, int lx, int ly, int rx, int ry)
{
	const float lr[4] = { (float)lx, (float)ly, (float)rx, (float)ry };
	float xy[4][2];
	int dx = rx - lx, dy = ry - ly;
	if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy)) {
		float s = dx ? (float)dy / (float)dx : 0.0f;
		float xa = (float)(lx < rx ? lx : rx), xb = (float)(lx < rx ? rx : lx) + 1.0f;
		float ya = (float)ly + 0.5f + (xa - (float)lx - 0.5f) * s, yb = (float)ly + 0.5f + (xb - (float)lx - 0.5f) * s;
		xy[0][0] = xa; xy[0][1] = ya - 2.0f;
		xy[1][0] = xb; xy[1][1] = yb - 2.0f;
		xy[2][0] = xb; xy[2][1] = yb + 2.0f;
		xy[3][0] = xa; xy[3][1] = ya + 2.0f;
	} else {
		float s = (float)dx / (float)dy;
		float ya = (float)(ly < ry ? ly : ry), yb = (float)(ly < ry ? ry : ly) + 1.0f;
		float xa = (float)lx + 0.5f + (ya - (float)ly - 0.5f) * s, xb = (float)lx + 0.5f + (yb - (float)ly - 0.5f) * s;
		xy[0][0] = xa - 2.0f; xy[0][1] = ya;
		xy[1][0] = xa + 2.0f; xy[1][1] = ya;
		xy[2][0] = xb + 2.0f; xy[2][1] = yb;
		xy[3][0] = xb - 2.0f; xy[3][1] = yb;
	}
	put_tri2((const float(*)[2])xy, (float)idx, lr);
	gxr_vdp1_stats.lines++;
}

/* one entry (a sprite / polygon box, or one line segment) covering pixels x0..x1, y0..y1 */
static void add_entry(const float c[CV][4], int x0, int y0, int x1, int y1, int frame, int need_dst, const float *endtab)
{
	cmd_begin(c, x0, y0, x1, y1, frame, need_dst, endtab);
	put_box(x0, y0, x1, y1);
	cmd_end(need_dst || endtab);
}

/* ---- end codes (Kronos getEndIndex: a texture row ends at its third end code) ---- */
#define ECACHE 512
struct ecache {
	uint32_t srca, size, cm, stamp, valid, any;
	float tab[256];
};
static struct ecache ecache[ECACHE];

static unsigned dot_at(uint32_t base, uint32_t srca, int cm, unsigned tw, unsigned x, unsigned y)
{
	unsigned pos = y * tw + x, b;
	switch (cm) {
	case 0:
	case 1:
		b = ram[(srca * 8 + pos / 2) & 0x7FFFF];
		return (x & 1) ? (b & 0xF) : (b >> 4);
	case 5:
		return ((unsigned)ram[(base + pos * 2) & 0x7FFFF] << 8) | ram[(base + pos * 2 + 1) & 0x7FFFF];
	default:
		return ram[(base + pos) & 0x7FFFF];
	}
}

/* NULL when no row of the texture ends early (the shader's end-code check of each dot is enough) */
static const float *end_table(uint32_t srca, uint32_t size, int cm)
{
	unsigned tw = ((size >> 8) & 0x3F) * 8, th = size & 0xFF, x, y, n, p, p0, p1;
	uint32_t base = (srca * 8) & 0x7FFFF, bytes, h;
	unsigned endc = cm < 2 ? 0xF : (cm == 5 ? 0x7FFF : 0xFF);
	struct ecache *e;
	if (!tw || !th || cm > 5)
		return NULL;
	bytes = cm < 2 ? tw * th / 2 : (cm == 5 ? tw * th * 2 : tw * th);
	h = (srca * 2654435761u) ^ (size * 40503u) ^ (unsigned)cm;
	e = &ecache[(h >> 7) % ECACHE];
	p0 = base >> 12;
	p1 = (base + (bytes ? bytes - 1 : 0)) >> 12;
	if (e->valid && e->srca == srca && e->size == size && e->cm == (uint32_t)cm) {
		int fresh = 1;
		for (p = p0; p <= p1; p++)
			if (page_gen[p & 127] > e->stamp)
				fresh = 0;
		if (fresh)
			return e->any ? e->tab : NULL;
	}
	e->valid = 1;
	e->srca = srca;
	e->size = size;
	e->cm = (uint32_t)cm;
	e->stamp = gen_now;
	e->any = 0;
	for (y = 0; y < 256; y++) {
		e->tab[y] = 1024.0f;
		if (y >= th)
			continue;
		for (x = 0, n = 0; x < tw; x++)
			if (dot_at(base, srca, cm, tw, x, y) == endc && ++n > 2) {
				e->tab[y] = (float)x;
				e->any = 1;
				break;
			}
	}
	return e->any ? e->tab : NULL;
}

/* the GPU copy of VDP1 RAM read back against the shadow (shot frames): differing pages, the first one */
unsigned gxr_vdp1_check_ram(int *first, char *detail, unsigned dsize)
{
	static uint8_t buf[0x80000];
	unsigned p, bad = 0, i, nb;
	*first = -1;
	detail[0] = 0;
	gxr_vdp1_flush();
	if (!t_ram || !gxc_readback(t_ram, buf, 1024 * 4))
		return 9999;
	for (p = 0; p < 128; p++)
		if (memcmp(buf + p * 4096, ram + p * 4096, 4096)) {
			if (*first < 0) {
				const uint8_t *g = buf + p * 4096, *s = ram + p * 4096;
				*first = (int)p;
				for (i = 0, nb = 0; i < 4096; i++)
					nb += g[i] != s[i];
				for (i = 0; i < 4096 && g[i] == s[i]; i++)
					;
				i &= ~3u;
				snprintf(detail, dsize, "bytes=%u at=%u gpu=%02x%02x%02x%02x ram=%02x%02x%02x%02x gen=%u/%u", nb, i,
					 g[i], g[i + 1], g[i + 2], g[i + 3], s[i], s[i + 1], s[i + 2], s[i + 3],
					 (unsigned)page_gen[p], (unsigned)gen_now);
			}
			bad++;
		}
	return bad;
}

/* ---- events ---- */
void gxr_vdp1_pages(const uint32_t *p)
{
	uint32_t n = *p++, i;
	uint64_t t0 = vrec_ticks();
	for (i = 0; i < n; i++, p += 1 + 1024)
		if (p[0] < 128) {
			memcpy(ram + p[0] * 4096, p + 1, 4096);
			page_gen[p[0]] = ++gen_now;
			if (gxr_gpu_up) {
				gxr_vdp1_flush();	/* the batched commands read the RAM as it was */
				gxr_upload_row(t_ram, p[0], (const uint8_t *)(p + 1));
			}
		}
	gxr_vdp1_stats.ticks += vrec_ticks() - t0;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static void set_common(float c[CV][4], const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r, float kind, int flags,
		       int mode)
{
	int i;
	memset(c, 0, CV * 4 * sizeof(float));
	c[2][0] = (float)k->CMDPMOD;
	c[2][1] = (float)k->CMDCOLR;
	c[2][2] = (float)k->CMDSRCA;
	c[2][3] = (float)k->CMDSIZE;
	c[3][0] = kind;
	c[3][1] = (float)(k->flip & 3);
	c[3][2] = (float)flags;
	c[3][3] = (float)mode;
	c[4][0] = (float)r->userclip_x1;
	c[4][1] = (float)r->userclip_y1;
	c[4][2] = (float)r->userclip_x2;
	c[4][3] = (float)r->userclip_y2;
	c[5][0] = (float)r->sysclip_x2;
	c[5][1] = (float)r->sysclip_y2;
	for (i = 0; i < 12; i++)
		c[7 + i / 4][i % 4] = roundf((k->G[i] + 0.5f) * 31.0f) - 15.5f;	/* 31 G exactly (k - 15.5) */
}

/* the box a command covers, clipped to [0, system clip]; 0 when Kronos does not draw it */
static int box(int minx, int miny, int maxx, int maxy, const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r,
	       int *x0, int *y0, int *x1, int *y1)
{
	int sx = r->sysclip_x2, sy = r->sysclip_y2;
	*x0 = imax(imin(minx, sx), 0);
	*y0 = imax(imin(miny, sy), 0);
	*x1 = imax(imin(maxx, sx), 0);
	*y1 = imax(imin(maxy, sy), 0);
	/* Kronos drawPolygonLine: a top-left corner on the system clip's edge draws nothing */
	if (*x0 == sx || *y0 == sy)
		return 0;
	if (((k->CMDPMOD >> 9) & 3) == 2) {	/* drawing inside the user clip only */
		*x0 = imax(*x0, r->userclip_x1);
		*y0 = imax(*y0, r->userclip_y1);
		*x1 = imin(*x1, r->userclip_x2);
		*y1 = imin(*y1, r->userclip_y2);
	}
	*x1 = imin(*x1, FB_W - 1);
	*y1 = imin(*y1, FB_H - 1);
	return *x1 >= *x0 && *y1 >= *y0;
}

static void line_entry(float c[CV][4], int ax, int ay, int bx, int by, const vdp1cmd_struct *k,
		       const struct vrec_vdp1_regs *r, int frame, int need_dst)
{
	int x0, y0, x1, y1;
	/* Kronos drawLine -> drawPolygonLine(A, B): Bound = min of the two clamped end points */
	if (!box(imin(ax, bx), imin(ay, by), imax(ax, bx), imax(ay, by), k, r, &x0, &y0, &x1, &y1)) {
		gxr_vdp1_stats.skipped++;
		return;
	}
	c[0][0] = (float)ax;
	c[0][1] = (float)ay;
	c[0][2] = (float)bx;
	c[0][3] = (float)by;
	add_entry((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, NULL);
}

static int iabs(int a) { return a < 0 ? -a : a; }

/* ---- Kronos drawQuad (vdp1_compute.c): lines between the Bresenham points of A-D and B-C ---- */
#define BMAX 16384
struct ipt { int x, y; };
static struct ipt bl_pts[BMAX], br_pts[BMAX];

/* computeBresenhamLinePoints; 0 when the edge is longer than BMAX points */
static int bres(int x1, int y1, int x2, int y2, struct ipt *d)
{
	int dx = iabs(x2 - x1), sx = x1 < x2 ? 1 : -1, dy = -iabs(y2 - y1), sy = y1 < y2 ? 1 : -1;
	int err = dx + dy, e2, i = 0;
	if (imax(dx, -dy) + 1 > BMAX)
		return 0;
	for (;;) {
		d[i].x = x1;
		d[i].y = y1;
		i++;
		if (x1 == x2 && y1 == y2)
			break;
		e2 = 2 * err;
		if (e2 >= dy) {
			err += dy;
			x1 += sx;
		}
		if (e2 <= dx) {
			err += dx;
			y1 += sy;
		}
	}
	return i;
}

static void quad_lines(float c[CV][4], const vdp1cmd_struct *k, const struct vrec_vdp1_regs *r, int x0, int y0, int x1,
		       int y1, int frame, int need_dst, const float *et)
{
	int li = bres(k->CMDXA, k->CMDYA, k->CMDXD, k->CMDYD, bl_pts);
	int ri = bres(k->CMDXB, k->CMDYB, k->CMDXC, k->CMDYC, br_pts);
	int n, i, a = 0, idl = 0, idr = 0, cx = r->sysclip_x2 + 1, cy = r->sysclip_y2 + 1;
	if (!li || !ri) {
		gxr_vdp1_stats.skipped++;
		return;
	}
	n = imax(li, ri);
	c[6][0] = (float)n;
	c[6][1] = 0.0f;
	c[6][2] = (float)li;
	c[6][3] = (float)ri;
	cmd_begin((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, et);
	for (i = 0; i < n; i++) {
		const struct ipt *L, *R;
		int keep;
		if (li > ri) {
			a += ri;
			idl = i;
		} else {
			a += li;
			idr = i;
		}
		L = &bl_pts[idl];
		R = &br_pts[idr];
		/* Kronos's visibility test of a line (the two branches differ) */
		if (li > ri)
			keep = (L->y < cy || L->x < cx || R->y < cy || R->x < cx) && (L->y >= 0 || L->x >= 0 || R->y >= 0 || R->x >= 0);
		else
			keep = (L->y < cy || R->y < cy) && (L->x < cx || R->x < cx) && (L->x >= 0 || R->x >= 0) &&
			       (L->y >= 0 || R->y >= 0);
		/* and ours: a line wholly outside the command's drawn box has no dot to draw */
		if (keep && imax(L->x, R->x) >= x0 && imin(L->x, R->x) <= x1 && imax(L->y, R->y) >= y0 &&
		    imin(L->y, R->y) <= y1)
			put_line(i, L->x, L->y, R->x, R->y);
		if (li > ri) {
			if (a >= li) {
				a -= li;
				idr++;
			}
		} else if (a >= ri) {
			a -= ri;
			idl++;
		}
	}
	cmd_end(need_dst || et);
}

void gxr_vdp1_cmd(int kind, const void *ev, uint32_t size)
{
	const struct vrec_vdp1_cmd_ev *e = (const struct vrec_vdp1_cmd_ev *)ev;
	const vdp1cmd_struct *k;
	const struct vrec_vdp1_regs *r;
	float c[CV][4];
	int frame, is8, mode, need_dst, flags, cc;
	uint32_t pmod;
	uint64_t t0;
	if (!gxr_gpu_up || size < sizeof(*e))
		return;
	t0 = vrec_ticks();
	k = &e->cmd;
	r = &e->regs;
	frame = (int)(e->drawframe & 1);
	pmod = k->CMDPMOD;
	is8 = (int)(gxr_vdp1_tvmr & 1);
	cc = (int)(pmod & 7);
	gxr_vdp1_stats.cmds++;
	/* Kronos getProgramLine: MSB on first; colour calculation only on a 16-bit framebuffer; mode 5 draws nothing */
	if (pmod & 0x8000)
		mode = 8;
	else if (is8)
		mode = 0;
	else if (cc == 5) {
		gxr_vdp1_stats.skipped++;
		goto out;
	} else
		mode = cc;
	need_dst = mode == 8 || mode == 1 || mode == 3 || mode == 7;
	flags = (is8 ? 1 : 0) | (need_dst ? 2 : 0);
	if (kind == VREC_K_LINE || kind == VREC_K_POLYLINE) {
		set_common(c, k, r, 2.0f, flags, mode);
		line_entry(c, k->CMDXA, k->CMDYA, k->CMDXB, k->CMDYB, k, r, frame, need_dst);
		if (kind == VREC_K_POLYLINE) {
			line_entry(c, k->CMDXB, k->CMDYB, k->CMDXC, k->CMDYC, k, r, frame, need_dst);
			line_entry(c, k->CMDXC, k->CMDYC, k->CMDXD, k->CMDYD, k, r, frame, need_dst);
			line_entry(c, k->CMDXD, k->CMDYD, k->CMDXA, k->CMDYA, k, r, frame, need_dst);
		}
	} else if (kind <= VREC_K_POLYGON) {
		int x0, y0, x1, y1, textured = kind != VREC_K_POLYGON;
		const float *et = NULL;
		int minx = imin(imin(k->CMDXA, k->CMDXB), imin(k->CMDXC, k->CMDXD));
		int miny = imin(imin(k->CMDYA, k->CMDYB), imin(k->CMDYC, k->CMDYD));
		int maxx = imax(imax(k->CMDXA, k->CMDXB), imax(k->CMDXC, k->CMDXD));
		int maxy = imax(imax(k->CMDYA, k->CMDYB), imax(k->CMDYC, k->CMDYD));
		/* a textured command without a texture (w or h 0): vdp1.c still calls the renderer; nothing to sample */
		if ((textured && (!((k->CMDSIZE >> 8) & 0x3F) || !(k->CMDSIZE & 0xFF))) ||
		    !box(minx, miny, maxx, maxy, k, r, &x0, &y0, &x1, &y1)) {
			gxr_vdp1_stats.skipped++;
			goto out;
		}
		if (textured && !(pmod & 0x80)) {
			et = end_table(k->CMDSRCA, k->CMDSIZE, (int)((pmod >> 3) & 7));
			if (et)
				flags |= 4;
		}
		set_common(c, k, r, textured ? 0.0f : 1.0f, flags, mode);
		c[0][0] = (float)k->CMDXA;
		c[0][1] = (float)k->CMDYA;
		c[0][2] = (float)k->CMDXB;
		c[0][3] = (float)k->CMDYB;
		c[1][0] = (float)k->CMDXC;
		c[1][1] = (float)k->CMDYC;
		c[1][2] = (float)k->CMDXD;
		c[1][3] = (float)k->CMDYD;
		if (k->CMDYA == k->CMDYB && k->CMDYD == k->CMDYC && k->CMDXA == k->CMDXD && k->CMDXB == k->CMDXC) {
			c[6][1] = 1.0f;
			add_entry((const float(*)[4])c, x0, y0, x1, y1, frame, need_dst, et);
		} else {
			/* Kronos's antialiased line test: uniform `antialiased` = DISTORTED or POLYGON */
			if (kind == VREC_K_DISTORTED || kind == VREC_K_POLYGON)
				c[3][2] = (float)(flags | 8);
			quad_lines(c, k, r, x0, y0, x1, y1, frame, need_dst, et);
		}
	}
out:
	gxr_vdp1_stats.ticks += vrec_ticks() - t0;
}

static void fill_quad(int x0, int y0, int x1, int y1)
{
	float *v = (float *)gxc_vtx_alloc(6 * 2 * sizeof(float));
	v[0] = (float)x0; v[1] = (float)y0; v[2] = (float)x1; v[3] = (float)y0; v[4] = (float)x1; v[5] = (float)y1;
	v[6] = (float)x0; v[7] = (float)y0; v[8] = (float)x1; v[9] = (float)y1; v[10] = (float)x0; v[11] = (float)y1;
	gxc_draw_triangles(v, 6);
}

static float fub[8 + 512];

/* erase (Kronos VIDCSEraseWriteVdp1 / vdp1_clear): EWDR over the EWLR/EWRR rectangle, both ends included */
void gxr_vdp1_erase(const struct vrec_vdp1_erase *e)
{
	int shift = (e->tvmr & 1) ? 4 : 3, x1, y1, x2, y2;
	if (!gxr_gpu_up)
		return;
	x1 = (int)((e->ewlr >> 9) & 0x3F) << shift;
	y1 = (int)(e->ewlr & 0x1FF);
	x2 = ((int)((e->ewrr >> 9) & 0x7F) << shift) - 1;
	y2 = (int)(e->ewrr & 0x1FF);
	if (x2 == -1 || y2 == 0 || x1 >= x2 || y1 > y2)
		return;
	x2 = imin(x2, FB_W - 1);
	y2 = imin(y2, FB_H - 1);
	gxr_vdp1_flush();
	gxc_set_target(t_fb[e->frame & 1]);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p_fill);
	memset(fub, 0, 8 * sizeof(float));
	fub[0] = (float)FB_W;
	fub[1] = (float)FB_H;
	fub[4] = (float)(e->ewdr & 0xFFFF);
	gxc_uniforms(fub, 8 * sizeof(float) + 128 * 16);
	fill_quad(x1, y1, x2 + 1, y2 + 1);
}

/* rows the CPU wrote into a framebuffer (vid_gx2.c record_fb_rows): its written pixels over the drawing */
void gxr_vdp1_fb_cpu(const uint32_t *p)
{
	uint32_t frame = p[0] & 1, n = p[1], i, x;
	if (!gxr_gpu_up)
		return;
	gxr_vdp1_flush();
	p += 2;
	for (i = 0; i < n; i++, p += 1 + 512) {
		uint32_t row = p[0];
		if (row >= 256)
			continue;
		gxc_set_target(t_fb[frame]);
		gxc_blend(GXC_BLEND_NONE);
		gxc_use(p_fill);
		fub[0] = (float)FB_W;
		fub[1] = (float)FB_H;
		fub[2] = fub[3] = 0.0f;
		fub[4] = 0.0f;
		fub[5] = 1.0f;
		fub[6] = fub[7] = 0.0f;
		for (x = 0; x < 512; x++)
			fub[8 + x] = (p[1 + x] & 0xFF000000u) ? 65536.0f + (float)(p[1 + x] & 0xFFFF) : 0.0f;
		gxc_uniforms(fub, sizeof(fub));
		fill_quad(0, (int)row, 512, (int)row + 1);
	}
}
