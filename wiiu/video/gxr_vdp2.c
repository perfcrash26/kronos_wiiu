/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_vdp2: VDP2 on the GPU, render thread (wiiu/DESIGN-WiiU.md).
 *
 * GPU copies, written only by draws (GPU-ordered uploads): VDP2 RAM in an RGBA8 target of 1024 x 256 texels (one 4 KB
 * page per row, bytes in Saturn order: texel t of row p = bytes 4t..4t+3 of page p as R, G, B, A), colour RAM in an
 * RGBA8 target of 1024 x 512 (row n = colour-RAM version n as syncVDP2ColorLine(n) recorded it, raw bytes; row 511 =
 * colour RAM at VBlank-in), and the compose line table (RGBA8 1024 x 4: per line back colour, line colour, windows,
 * colour offsets, ratios). A 4 KB row reaches the GPU as a uniform block of 512 vec4 (16-bit halves as floats) read by
 * a one-row draw: the data travels in the draw's own stream memory, so every draw sees the RAM as it was recorded.
 *
 * Layer pass (`vdp2_nbg`, NBG0-NBG3): per output pixel the screen's virtual coordinate (scroll, line scroll, zoom,
 * vertical cell scroll, mosaic), then for cells plane -> page -> pattern name (1/2 words, 1x1/2x2, flips, aux mode) ->
 * character dot, for bitmaps the dot directly; colour numbers 16/256/2048/RGB15/RGB24 with colour-RAM modes 0-2 per
 * line version; special priority (per pattern / per dot), special colour calculation (modes 1-3). All in float
 * arithmetic on texel bytes. Output RGBA8: colour, alpha = 0 transparent, else 128 + 8 * CC bit + priority.
 * Per-line values (scroll, zoom, line scroll, colour-RAM row, enable, priority) ride in the pass's uniform block.
 *
 * Compose (short passes, see "compose" below: sprite dot, selection, candidate atlas, blend): per pixel the layers by priority (7..1; NBG0..NBG3 on equal priority, as
 * Kronos orders them) with windows W0/W1/sprite window (AND/OR), the first three opaque ones + back screen, line colour
 * insertion, colour calculation (ratio of top / of second, addition, extended), colour-calculation window, then the
 * top screen's colour offset A/B. Shadow needs VDP1 shadow pixels: the per-layer enables are decoded only.
 *
 * model=1 renders the Kronos-GL model picture: Kronos's arithmetic (normalised floats, its colour-offset encoding, blue
 * LSB = CC flag) and its known deviations, for the oracle comparison only. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "gxr_int.h"
#include "gxr_gpu.h"
#include "vdp_rec.h"

#define MAXL 256		/* register lines per picture (PAL 256) */
#define NBGS 4

#define RBG_L NBGS	/* t_layer index of RBG0 */
static gxc_prog *p_upload, *p_nbg, *p_cspr, *p_csel, *p_cblend[2], *p_cfill, *p_rbg;
static gxc_tex *t_vram, *t_cram, *t_ctab, *t_layer[NBGS + 1];
static gxc_tex *t_spa, *t_spc, *t_sel, *t_atl;	/* compose intermediates (see the compose passes) */
static unsigned layer_w, layer_h, cmp_w, cmp_h;

int gxr_vdp2_init(void)
{
	p_upload = gxr_prog(GXR_P_VDP2_UPLOAD);	/* programs: gxr_shaders.c */
	p_nbg = gxr_prog(GXR_P_VDP2_NBG);
	p_cspr = gxr_prog(GXR_P_CMP_SPR);
	p_csel = gxr_prog(GXR_P_CMP_SEL);
	p_cblend[0] = gxr_prog(GXR_P_CMP_BLEND);
	p_cblend[1] = gxr_prog(GXR_P_CMP_BLEND_KM);
	p_cfill = gxr_prog(GXR_P_CMP_FILL);
	p_rbg = gxr_prog(GXR_P_VDP2_RBG);
	t_vram = gxc_tex_create(1024, 256, GXC_RGBA8, GXC_TEX_TARGET);
	t_cram = gxc_tex_create(1024, GXR_CRAM_ROWS, GXC_RGBA8, GXC_TEX_TARGET);
	t_ctab = gxc_tex_create(1024, 8, GXC_RGBA8, GXC_TEX_TARGET);
	return p_upload && p_nbg && p_cspr && p_csel && p_cblend[0] && p_cblend[1] && p_cfill && p_rbg && t_vram &&
	       t_cram && t_ctab;
}

/* ---- uploads ---- */
static void quad(float x0, float y0, float x1, float y1)
{
	float *v = (float *)gxc_vtx_alloc(6 * 2 * sizeof(float));
	v[0] = x0; v[1] = y0; v[2] = x1; v[3] = y0; v[4] = x1; v[5] = y1;
	v[6] = x0; v[7] = y0; v[8] = x1; v[9] = y1; v[10] = x0; v[11] = y1;
	gxc_draw_triangles(v, 6);
}

static float ublock[4 + 12 * 4 + 512 * 4 + 16];

/* debug outputs (gxr_gpu.h gxr_dbg): NBG pass (gxinv bits 8-11) 1 map X/Y, 2 pattern-name address, 3 character/palette, 4 dot/base; compose (bits 12-15)
   1 top colour, 2 second, 4 CC result, 5 offset texel */
static unsigned last_layers;

/* the frame's layer textures as PPMs (debug, shot frames): <dir>/<label>L<k>_f<frame>.ppm = rgb, ...A<k>... = alpha;
   k = 0-3 NBG, 4 RBG0, then the real picture's compose intermediates 5 t_spa, 6 t_spc, 7 t_sel */
void gxr_vdp2_dump_layers(const char *dir, const char *label, unsigned frame)
{
	static uint8_t buf[704 * 512 * 4];
	unsigned k, i, n, tw, th;
	for (k = 0; k <= NBGS + 3; k++) {
		char path[600];
		FILE *f;
		gxc_tex *t = k <= NBGS ? t_layer[k] : (k == NBGS + 1 ? t_spa : (k == NBGS + 2 ? t_spc : t_sel));
		if ((k <= NBGS && !(last_layers & (1u << k))) || !t)
			continue;
		tw = gxc_tex_width(t);
		th = gxc_tex_height(t);
		if (tw * th > 704 * 512 || !gxc_readback(t, buf, tw * 4))
			continue;
		n = tw * th;
		snprintf(path, sizeof(path), "%s/%sL%u_f%05u.ppm", dir, label, k, frame);
		if ((f = fopen(path, "wb"))) {
			fprintf(f, "P6\n%u %u\n255\n", tw, th);
			for (i = 0; i < n; i++)
				fwrite(buf + i * 4, 1, 3, f);
			fclose(f);
		}
		snprintf(path, sizeof(path), "%s/%sA%u_f%05u.ppm", dir, label, k, frame);
		if ((f = fopen(path, "wb"))) {
			fprintf(f, "P6\n%u %u\n255\n", tw, th);
			for (i = 0; i < n; i++) {
				fputc(buf[i * 4 + 3], f);
				fputc(buf[i * 4 + 3], f);
				fputc(buf[i * 4 + 3], f);
			}
			fclose(f);
		}
	}
}

void gxr_upload_row(gxc_tex *t, unsigned row, const uint8_t *d)
{
	unsigned i;
	if (!t || row >= gxc_tex_height(t) || gxc_tex_width(t) != 1024)
		return;
	gxc_set_target(t);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p_upload);
	ublock[0] = (float)gxc_tex_width(t);
	ublock[1] = (float)gxc_tex_height(t);
	ublock[2] = ublock[3] = 0.0f;
	for (i = 0; i < 2048; i++)
		ublock[4 + i] = (float)(((unsigned)d[2 * i] << 8) | d[2 * i + 1]);
	gxc_uniforms(ublock, (4 + 2048) * sizeof(float));
	/* no 1-row scissor: the quad covers the row already, and in Cemu a draw with a 1-row scissor box wiped other rows
	   of the target (rows 64-66 and 80-82 when row 96 was drawn; the stale VRAM / VDP1 RAM copies of early versions) */
	quad(0.0f, (float)row, 1024.0f, (float)row + 1.0f);
}

void gxr_vdp2_vram_page(unsigned page, const uint8_t *data)
{
	gxr_upload_row(t_vram, page, data);
}

/* colour RAM rows hold Saturn byte order (gxr_replay.c swaps the T2 words on little-endian hosts) */
void gxr_vdp2_cram_version(unsigned index, const uint8_t *data)
{
	gxr_upload_row(t_cram, index, data);
}

/* the GPU copy of VDP2 RAM read back and compared with the CPU shadow, page by page (shot frames; checks that the
   uploads reached the texture the passes sample). Returns the number of differing pages, first one in *first. */
unsigned gxr_vdp2_check_vram(const uint8_t *shadow, unsigned pages, int *first, char *detail, unsigned dsize)
{
	static uint8_t buf[1024 * 256 * 4];
	unsigned p, bad = 0, i, nb;
	*first = -1;
	detail[0] = 0;
	if (!t_vram || !gxc_readback(t_vram, buf, 1024 * 4))
		return 9999;
	for (p = 0; p < pages; p++)
		if (memcmp(buf + p * 4096, shadow + p * 4096, 4096)) {
			if (*first < 0) {
				*first = (int)p;
				for (i = 0, nb = 0; i < 4096; i++)
					nb += buf[p * 4096 + i] != shadow[p * 4096 + i];
				for (i = 0; i < 4096 && buf[p * 4096 + i] == shadow[p * 4096 + i]; i++)
					;
				snprintf(detail, dsize, "bytes=%u at=%u gpu=%02x%02x%02x%02x ram=%02x%02x%02x%02x", nb, i,
					 buf[p * 4096 + (i & ~3u)], buf[p * 4096 + (i & ~3u) + 1], buf[p * 4096 + (i & ~3u) + 2],
					 buf[p * 4096 + (i & ~3u) + 3], shadow[p * 4096 + (i & ~3u)],
					 shadow[p * 4096 + (i & ~3u) + 1], shadow[p * 4096 + (i & ~3u) + 2],
					 shadow[p * 4096 + (i & ~3u) + 3]);
			}
			{	/* the list of differing pages, as far as it fits */
				size_t len = strlen(detail);
				if (len + 6 < dsize)
					snprintf(detail + len, dsize - len, " %u", p);
			}
			bad++;
		}
	return bad;
}

/* ---- registers ---- */
static unsigned rd16(uint32_t a)
{
	return ((unsigned)gxr_vram[a & 0x7FFFF] << 8) | gxr_vram[(a + 1) & 0x7FFFF];
}

static unsigned cram16(unsigned row, uint32_t a)
{
	const uint8_t *c = gxr_cram[row < GXR_CRAM_ROWS ? row : 0];
	return ((unsigned)c[a & 0xFFF] << 8) | c[(a + 1) & 0xFFF];
}

static int offset9(int v)
{
	v &= 0x1FF;
	return (v & 0x100) ? v - 0x200 : v;
}

/* Kronos isEnabled: both RBGs on hide the NBGs */
static int nbg_on(int id, const Vdp2 *r)
{
	if ((r->BGON & 0x30) == 0x30)
		return 0;
	return (r->BGON & (1 << id)) != 0;
}

/* one NBG's registers (Kronos Vdp2DrawNBG0-3) */
struct nreg {
	int bitmap, cn, bmsz, wh2, tpon, pnc, plsz, mpof, prio, craof, spm, scm, sfsel, scrctl, mz, cc, ccr, ofbit, sd;
	int lncl, wctl, ch_code, pn_code;
	uint16_t mpab, mpcd;
	int scx, scxd, scy, scyd;
	uint32_t zmx, zmy, lsta;
	int zmctl;
};

static void nreg_get(int id, const Vdp2 *r, struct nreg *n)
{
	memset(n, 0, sizeof(*n));
	n->ch_code = 4 + id;
	n->pn_code = id;
	n->ofbit = 1 << id;
	n->cc = (r->CCCTL >> id) & 1;
	n->lncl = (r->LNCLEN >> id) & 1;
	n->sd = (r->SDCTL >> id) & 1;
	n->mz = (r->MZCTL >> id) & 1;
	n->spm = (r->SFPRMD >> (2 * id)) & 3;
	n->scm = (r->SFCCMD >> (2 * id)) & 3;
	n->sfsel = (r->SFSEL >> id) & 1;
	n->mpof = (r->MPOFN >> (4 * id)) & 7;
	n->craof = (r->CRAOFA >> (4 * id)) & 7;
	n->plsz = (r->PLSZ >> (2 * id)) & 3;
	switch (id) {
	case 0:
		n->tpon = !(r->BGON & 0x100);
		n->bitmap = (r->CHCTLA & 0x2) != 0;
		n->cn = (r->CHCTLA >> 4) & 7;
		n->bmsz = (r->CHCTLA >> 2) & 3;
		n->wh2 = r->CHCTLA & 1;
		n->pnc = r->PNCN0;
		n->mpab = r->MPABN0; n->mpcd = r->MPCDN0;
		n->scx = r->SCXIN0 & 0x7FF; n->scxd = r->SCXDN0 >> 8;
		n->scy = r->SCYIN0 & 0x7FF; n->scyd = r->SCYDN0 >> 8;
		n->zmx = r->ZMXN0.all; n->zmy = r->ZMYN0.all; n->zmctl = r->ZMCTL & 3;
		n->prio = r->PRINA & 7;
		n->ccr = r->CCRNA & 0x1F;
		n->scrctl = r->SCRCTL & 0xFF;
		n->lsta = r->LSTA0.all;
		n->wctl = r->WCTLA & 0xFF;
		break;
	case 1:
		n->tpon = !(r->BGON & 0x200);
		n->bitmap = (r->CHCTLA & 0x200) != 0;
		n->cn = (r->CHCTLA >> 12) & 3;
		n->bmsz = (r->CHCTLA >> 10) & 3;
		n->wh2 = (r->CHCTLA >> 8) & 1;
		n->pnc = r->PNCN1;
		n->mpab = r->MPABN1; n->mpcd = r->MPCDN1;
		n->scx = r->SCXIN1 & 0x7FF; n->scxd = r->SCXDN1 >> 8;
		n->scy = r->SCYIN1 & 0x7FF; n->scyd = r->SCYDN1 >> 8;
		n->zmx = r->ZMXN1.all; n->zmy = r->ZMYN1.all; n->zmctl = (r->ZMCTL >> 8) & 3;
		n->prio = (r->PRINA >> 8) & 7;
		n->ccr = (r->CCRNA >> 8) & 0x1F;
		n->scrctl = (r->SCRCTL >> 8) & 0xFF;
		n->lsta = r->LSTA1.all;
		n->wctl = (r->WCTLA >> 8) & 0xFF;
		break;
	case 2:
		n->tpon = !(r->BGON & 0x400);
		n->cn = (r->CHCTLB >> 1) & 1;
		n->wh2 = r->CHCTLB & 1;
		n->pnc = r->PNCN2;
		n->mpab = r->MPABN2; n->mpcd = r->MPCDN2;
		n->scx = r->SCXN2 & 0x7FF;
		n->scy = r->SCYN2 & 0x7FF;
		n->zmx = n->zmy = 0x10000;
		n->prio = r->PRINB & 7;
		n->ccr = r->CCRNB & 0x1F;
		n->wctl = r->WCTLB & 0xFF;
		break;
	default:
		n->tpon = !(r->BGON & 0x800);
		n->cn = (r->CHCTLB >> 5) & 1;
		n->wh2 = (r->CHCTLB >> 4) & 1;
		n->pnc = r->PNCN3;
		n->mpab = r->MPABN3; n->mpcd = r->MPCDN3;
		n->scx = r->SCXN3 & 0x7FF;
		n->scy = r->SCYN3 & 0x7FF;
		n->zmx = n->zmy = 0x10000;
		n->prio = (r->PRINB >> 8) & 7;
		n->ccr = (r->CCRNB >> 8) & 0x1F;
		n->wctl = (r->WCTLB >> 8) & 0xFF;
		break;
	}
}

/* Kronos's Vdp2External.AC_VRAM (vdp2.c updateCyclePattern, from line 1's registers): per bank, which timings hold the
   access code; *banks = bank bits with it, return = timing bits (any bank) */
static unsigned access(const Vdp2 *r, int code, unsigned *banks)
{
	uint16_t regs[8];
	unsigned t = 0, b, j;
	regs[0] = r->CYCA0L; regs[1] = r->CYCA0U;
	regs[2] = (r->RAMCTL & 0x100) ? r->CYCA1L : r->CYCA0L;
	regs[3] = (r->RAMCTL & 0x100) ? r->CYCA1U : r->CYCA0U;
	regs[4] = r->CYCB0L; regs[5] = r->CYCB0U;
	regs[6] = (r->RAMCTL & 0x200) ? r->CYCB1L : r->CYCB0L;
	regs[7] = (r->RAMCTL & 0x200) ? r->CYCB1U : r->CYCB0U;
	*banks = 0;
	for (b = 0; b < 4; b++)
		for (j = 0; j < 8; j++)
			if (((regs[2 * b + j / 4] >> (12 - 4 * (j & 3))) & 0xF) == (unsigned)code) {
				*banks |= 1u << b;
				t |= 1u << j;
			}
	return t;
}

/* Kronos Vdp2CheckCharAccessPenalty: non-zero = the pattern is fetched 8 dots late */
static int penalty(int ch, int pn, int hires)
{
	if (hires) {
		if ((pn & 1) && (ch & 0x07)) return ch < pn ? -1 : 0;
		if ((pn & 2) && (ch & 0x0E)) return ch < pn ? -1 : 0;
		if ((pn & 4) && (ch & 0x0D)) return ch < pn ? -1 : 0;
		if ((pn & 8) && (ch & 0x0B)) return ch < pn ? -1 : 0;
		return -1;
	}
	if ((pn & 0x01) && (ch & 0xF7)) return 0;
	if ((pn & 0x02) && (ch & 0xEF)) return 0;
	if ((pn & 0x04) && (ch & 0xCF)) return 0;
	if ((pn & 0x08) && (ch & 0x8F)) return 0;
	if ((pn & 0x10) && (ch & 0x0F)) return 0;
	if ((pn & 0x20) && (ch & 0x0E)) return 0;
	if ((pn & 0x40) && (ch & 0x0C)) return 0;
	if ((pn & 0x80) && (ch & 0x08)) return 0;
	return -1;
}

/* vidshared.h CalcPlaneAddr */
static uint32_t plane_addr(const struct nreg *n, unsigned tmp, int pns, int planew, int planeh)
{
	int deca = planeh + planew - 2, multi = planeh * planew;
	if (pns == 1)
		return !n->wh2 ? ((tmp & 0x3F) >> deca) * (uint32_t)(multi * 0x2000) : (tmp >> deca) * (uint32_t)(multi * 0x800);
	return !n->wh2 ? ((tmp & 0x1F) >> deca) * (uint32_t)(multi * 0x4000)
		       : ((tmp & 0x7F) >> deca) * (uint32_t)(multi * 0x1000);
}

/* the window line table Kronos builds (vidcs.c Vdp2GenerateWindowInfo) for window `w` from registers r, line v */
static uint32_t window_line(const Vdp2 *r, int w, int v, int hshift)
{
	unsigned u = w ? r->LWTA1.part.U : r->LWTA0.part.U, l = w ? r->LWTA1.part.L : r->LWTA0.part.L;
	int sy = w ? r->WPSY1 : r->WPSY0, ey = w ? r->WPEY1 : r->WPEY0;
	if (!(v >= sy && v <= ey))
		return 0xFF;
	if (u & 0x8000) {
		uint32_t a = ((((u & 0x07) << 15) | (l >> 1)) << 2) + ((uint32_t)v << 2);
		short hs = (short)rd16(a), he = (short)rd16(a + 2);
		if (he < hs || he < 0)
			return 0xFF;
		return (uint32_t)((hs >> hshift) | ((he >> hshift) << 16));
	}
	if ((short)ey < (short)sy || (short)ey < 0)
		return 0xFF;
	return (uint32_t)(((w ? r->WPSX1 : r->WPSX0) >> hshift) | (((w ? r->WPEX1 : r->WPEX0) >> hshift) << 16));
}

/* window bits of a screen from its WCTL byte (Kronos's Win0/Win0_mode/Win1/Win1_mode/WinS/WinS_mode/Win_op) */
static int win_bits(int wctl)
{
	return ((wctl >> 1) & 1) | ((wctl & 1) << 1) | (((wctl >> 3) & 1) << 2) | (((wctl >> 2) & 1) << 3) |
	       (((wctl >> 5) & 1) << 4) | (((wctl >> 4) & 1) << 5) | (((wctl >> 7) & 1) << 6);
}

/* CC mode of a screen: Kronos setupBlend (1 none, 2 add, 3 ratio of top, 4 ratio of second) */
static int cc_mode(const Vdp2 *r, int enabled)
{
	if (!enabled)
		return 1;
	if ((r->CCCTL >> 8) & 1)
		return 2;
	return ((r->CCCTL >> 9) & 1) ? 4 : 3;
}

/* ---- layer setup ---- */
struct nbg {
	int drawn, path;
	struct nreg n;
	int mode, isrgb, lncl, win;
	float p[12][4];
	float lines[MAXL][2][4];
};

static struct nbg nbg[NBGS];
static uint32_t win_tab[2][MAXL];	/* the frame's window line tables (as Kronos packs them) */

/* line scroll table entries as Kronos's Vdp2GenLineinfo reads them (entry i at table + i * bound) */
static void line_entry(uint32_t tbl, int ls, int i, int *h, int *v, int *z, int *hf)
{
	int bound = 4 * (((ls >> 0) & 1) + ((ls >> 1) & 1) + ((ls >> 2) & 1)), idx = 0;
	uint32_t a = tbl + (uint32_t)(i * bound);
	*h = *v = 0;
	*z = 0x100;
	*hf = 0;
	if (ls & 1) {
		int x = (int)rd16(a);
		*h = (x & 0x400) ? (x | ~0x7FF) : (x & 0x7FF);
		*hf = (int)(rd16(a + 2) >> 8);
		idx += 4;
	}
	if (ls & 2) {
		int y = (int)rd16(a + idx);
		*v = (y & 0x400) ? (y | ~0x7FF) : (y & 0x7FF);
		idx += 4;
	}
	if (ls & 4) {
		unsigned v1 = rd16(a + idx), v2 = rd16(a + idx + 2);
		*z = (int)(((v1 & 0x07) << 8) | (v2 >> 8));
	}
}

static float pack_win(uint32_t v)
{
	unsigned s = v & 0xFFFF, e = (v >> 16) & 0xFFFF;
	if (s > 2047) s = 2047;
	if (e > 2047) e = 2047;
	return (float)(s + 2048u * e);
}

/* setup_nbg's working values: VRAM access, zoom, line / vertical cell scroll, the pattern layout */
struct nbg_cfg {
	unsigned chb, pnb, cht, pnt;
	int pns, pw, planew, planeh, delayed, ls, lineinc, vcs, vcsinc;
	float cix, ciy, maxzoom;
	uint32_t lstbl, vcstbl;
};

/* Kronos Vdp2DrawNBG0-3 gating: 0 when the layer draws nothing this frame; else its VRAM access and zoom */
static int nbg_gate(int id, unsigned nl, int model, const struct nreg *n, struct nbg_cfg *c)
{
	const Vdp2 *r0 = &gxr_lines[0], *rac = &gxr_lines[nl > 1 ? 1 : 0];
	unsigned l, any = 0;
	int prio_any = 0, cn0;

	for (l = 0; l < nl; l++)
		any |= nbg_on(id, &gxr_lines[l]) ? 1u : 0u;
	if (!any)
		return 0;
	c->cht = access(rac, n->ch_code, &c->chb);
	c->pnt = access(rac, n->pn_code, &c->pnb);
	cn0 = (r0->CHCTLA >> 4) & 7;
	if (id == 2 && ((r0->BGON & 1) && cn0 >= 2))
		return 0;
	if (id == 3 && (((r0->BGON & 1) && cn0 == 4) || ((r0->BGON & 2) && ((r0->CHCTLA >> 12) & 3) >= 2)))
		return 0;
	if (id == 1 && (r0->BGON & 1) && cn0 == 4)
		return 0;
	if (!c->cht)
		return 0;
	if (n->bitmap) {
		/* RBG0 using the bitmap's bank: Kronos drops it only when no line is left */
		int bk = ((((n->mpof * 0x20000) >> 16) & 0xF) >> ((r0->VRSIZE >> 15) & 1)) >> 1, keep = 0;
		for (l = 0; l < nl; l++)
			if (nbg_on(id, &gxr_lines[l]) &&
			    !((gxr_lines[l].BGON & 0x10) && ((gxr_lines[l].RAMCTL >> (bk << 1)) & 3)))
				keep = 1;
		if (!keep)
			return 0;
	} else if (!c->pnt)
		return 0;
	if (id < 2) {
		if ((n->zmx & 0x7FF00) == 0)
			return 0;
		c->cix = (float)65536 / (n->zmx & 0x7FF00);
		if ((n->zmy & 0x7FF00) == 0) {
			if (id == 0)
				return 0;
			c->ciy = 1.0f;
		} else
			c->ciy = (float)65536 / (n->zmy & 0x7FF00);
		c->maxzoom = n->zmctl == 0 ? 1.0f : (n->zmctl == 1 ? 0.5f : 0.25f);
	}
	for (l = 0; l < nl; l++) {
		struct nreg q;
		nreg_get(id, &gxr_lines[l], &q);
		prio_any |= q.prio;
	}
	if (model ? n->prio == 0 : prio_any == 0)
		return 0;
	return 1;
}

/* line scroll and vertical cell scroll (NBG0/1) */
static void nbg_scroll(int id, const Vdp2 *r0, const struct nreg *n, struct nbg_cfg *c)
{
	if (id >= 2)
		return;
	if (n->scrctl & 0xE) {
		c->ls = (n->scrctl >> 1) & 7;
		c->lstbl = (n->lsta & 0x7FFFE) << 1;
		c->lineinc = 1 << ((n->scrctl >> 4) & 3);
	}
	if (n->scrctl & 1) {
		c->vcs = 1;
		c->vcstbl = (r0->VCSTA.all & 0x7FFFE) << 1;
		c->vcsinc = 4;
		if (id == 0 && (r0->SCRCTL & 0x100))
			c->vcsinc = 8;
		if (id == 1 && (r0->SCRCTL & 0x1)) {
			c->vcstbl += 4;
			c->vcsinc = 8;
		}
	}
}

/* the pattern layout (cells) or the bitmap's path */
static void nbg_layout(int id, unsigned w, const struct nreg *n, struct nbg *s, struct gxr_frame_info *fi, struct nbg_cfg *c)
{
	if (!n->bitmap) {
		c->pns = (n->pnc & 0x8000) ? 1 : 2;
		c->pw = n->wh2 ? 16 : 8;
		c->planew = n->plsz == 1 ? 2 : (n->plsz == 3 ? 2 : 1);
		c->planeh = n->plsz == 3 ? 2 : 1;
		s->path = c->ls ? 1 : 0;
		/* "setting miss of cycle pattern": 8 dots late (Kronos; not with line scroll, it draws per line then) */
		if (!c->ls) {
			if (id < 2)
				c->delayed = (!(c->pnt & 1) && penalty((int)c->cht, (int)c->pnt, w >= 640) != 0);
			else
				c->delayed = penalty((int)c->cht, (int)c->pnt, w >= 640) != 0;
		}
		fi->feat |= GXR_F_CELL | (n->wh2 ? GXR_F_2X2 : 0) | (c->pns == 1 ? GXR_F_PN1 : 0) |
			    (c->delayed ? GXR_F_DELAY : 0);
	} else {
		fi->feat |= GXR_F_BITMAP;
		if (c->cix != 1.0f || c->ciy != 1.0f || (c->ls & 4))
			s->path = 4;
		else
			s->path = c->ls ? 3 : 2;
		if (s->path == 4)
			fi->other |= GXR_X_MODELGAP;
	}
}

/* the layer's uniforms (s->p) */
static void nbg_header(int id, unsigned rows, int model, struct nbg *s, struct gxr_frame_info *fi, const struct nbg_cfg *c)
{
	const Vdp2 *r0 = &gxr_lines[0];
	const struct nreg *n = &s->n;
	int k;

	s->p[0][0] = (float)n->bitmap;
	s->p[0][1] = (float)n->cn;
	s->p[0][2] = (float)n->tpon;
	s->p[0][3] = (float)((r0->RAMCTL >> 12) & 3);
	s->p[1][0] = (float)c->pns;
	s->p[1][1] = (float)c->pw;
	s->p[1][2] = (float)(n->pnc & 0x3FF);
	s->p[1][3] = (float)((n->pnc >> 14) & 1);
	s->p[2][0] = (float)c->planew;
	s->p[2][1] = (float)c->planeh;
	s->p[2][2] = (float)(n->craof << 8);
	s->p[2][3] = (r0->VRSIZE & 0x8000) ? 32768.0f : 16384.0f;
	for (k = 0; k < 4; k++) {
		unsigned tmp = ((unsigned)n->mpof << 6) | ((k & 2 ? n->mpcd : n->mpab) >> ((k & 1) * 8) & 0xFF);
		s->p[3][k] = (float)plane_addr(n, tmp, c->pns, c->planew, c->planeh);
	}
	s->p[4][0] = (float)n->spm;
	s->p[4][1] = (float)n->scm;
	s->p[4][2] = (float)(n->sfsel ? r0->SFCODE >> 8 : r0->SFCODE & 0xFF);
	/* bitmap special priority: NBG0 BMPNA bit 5; Kronos takes 0 for NBG1 (hardware: bit 13) */
	s->p[4][3] = (float)(id == 0 ? (r0->BMPNA >> 5) & 1 : (model ? 0 : (r0->BMPNA >> 13) & 1));
	if (n->bitmap) {
		s->p[5][0] = (float)((n->bmsz & 2) ? 1024 : 512);
		s->p[5][1] = (float)((n->bmsz & 1) ? 512 : 256);
		s->p[5][2] = (float)(n->mpof * 0x20000);
		s->p[5][3] = (float)(((id == 0 ? r0->BMPNA : r0->BMPNA >> 8) & 7) << 8);
	}
	s->p[6][0] = (float)c->chb;
	s->p[6][1] = (float)c->pnb;
	s->p[6][2] = (float)((r0->VRSIZE >> 15) & 1);
	s->p[6][3] = (float)c->delayed;
	s->p[7][0] = (float)((id == 0 ? r0->BMPNA >> 4 : r0->BMPNA >> 12) & 1);
	s->p[7][1] = (float)GXR_CRAM_LIVE;
	s->p[7][2] = (float)s->path;
	s->p[7][3] = (float)(model && s->path == 0 && c->cix == 1.0f && c->ciy == 1.0f &&
			     (((n->wctl >> 1) & 1) || ((n->wctl >> 3) & 1)));
	if (c->vcs && !n->bitmap && (model ? s->path == 0 : 1)) {
		s->p[8][0] = 1.0f;
		s->p[8][1] = (float)c->vcstbl;
		s->p[8][2] = (float)c->vcsinc;
		s->p[8][3] = (float)(model ? c->pw : 8);
		s->p[9][2] = model ? 1.0f : 0.0f;	/* Kronos: the first tile column (left of the screen) takes entry 0 */
	}
	if (n->mz) {
		s->p[9][0] = (float)(((r0->MZCTL >> 8) & 0xF) + 1);
		s->p[9][1] = (float)((r0->MZCTL >> 12) + 1);
		fi->feat |= GXR_F_MOSAIC;
	}
	s->p[10][0] = (float)((n->wctl >> 1) & 1);
	s->p[10][1] = (float)(n->wctl & 1);
	s->p[10][2] = (float)((n->wctl >> 3) & 1);
	s->p[10][3] = (float)((n->wctl >> 2) & 1);
	s->p[11][0] = (float)((n->wctl >> 7) & 1);
	s->p[11][1] = (float)rows;
	s->p[11][2] = (float)gxr_dbg.nbg;
}

/* the model's line l: Kronos's coordinates from line 0's scroll, by path */
static inline void nbg_line_model(int id, unsigned l, unsigned w, const struct nreg *n, int path, const struct nbg_cfg *c,
				  int linemask, int incv, float *L0, float *L1)
{
	int h, v, z, hf;
	switch (path) {
	case 0:		/* tiles: the virtual coordinate at the dot centre, from line 0's scroll */
		L0[0] = 256.0f * n->scx + 0.5f * ((n->zmx & 0x7FF00) >> 8);
		L1[0] = (float)((n->zmx & 0x7FF00) >> 8);
		L0[1] = (float)(n->scy + (int)floorf(((float)l + 0.5f) * ((n->zmy & 0x7FF00) >> 8) / 256.0f));
		if (id >= 2) {
			L0[0] = 256.0f * n->scx + 128.0f;
			L1[0] = 256.0f;
			L0[1] = (float)(n->scy + (int)l);
		}
		break;
	case 1: {	/* Vdp2DrawMapPerLine */
		int li = (int)l / (c->lineinc ? c->lineinc : 1), sx, tv, inch;
		float cx = c->cix;
		line_entry(c->lstbl, c->ls, li, &h, &v, &z, &hf);
		sx = n->scx + ((c->ls & 1) ? h : 0);
		tv = (c->ls & 2) ? n->scy + ((int)l & linemask) + v : n->scy + (((int)l * incv) >> 8);
		if (c->vcs)
			tv += (int)rd16(c->vcstbl);
		if (c->ls & 4) {
			cx = z / 256.0f;
			cx = cx == 0 ? (float)w : 1.0f / cx;
		}
		if (cx < c->maxzoom)
			cx = c->maxzoom;
		inch = (int)(1.0 / cx * 256.0);
		L0[0] = 256.0f * sx;
		L1[0] = (float)inch;
		L0[1] = (float)tv;
		break;
	}
	case 3: {	/* Vdp2DrawBitmapLineScroll: entry of screen line l, one line read on, sv quirk */
		int bw = (n->bmsz & 2) ? 1024 : 512, bh = (n->bmsz & 1) ? 512 : 256, sh, sv, n0;
		line_entry(c->lstbl, c->ls, (int)l, &h, &v, &z, &hf);
		sh = (c->ls & 1) ? h + n->scx : n->scx;
		sv = (c->ls & 2) ? v + n->scy : (int)l + n->scy;
		sv &= bh - 1;
		sh &= bw - 1;
		if ((short)h >= 0 && (short)h < sh && sv > 0)
			sv -= 1;
		n0 = sh + sv * bw;
		if (n->cn == 0)
			n0 &= ~3;
		L1[3] = (float)n0;
		L0[0] = 256.0f * n->scx;
		L1[0] = 256.0f;
		L0[1] = (float)(n->scy + (int)l);
		break;
	}
	default:	/* 2 bitmap tiles; 4 (no model): as the real picture with line 0's scroll */
		L0[0] = 256.0f * n->scx;
		L1[0] = 256.0f;
		L0[1] = (float)(n->scy + (int)l);
		if (path == 4) {
			line_entry(c->lstbl, c->ls, (int)l / (c->lineinc ? c->lineinc : 1), &h, &v, &z, &hf);
			L0[0] = 256.0f * (n->scx + ((c->ls & 1) ? h : 0));
			L1[0] = (float)((c->ls & 4) ? z : (int)((n->zmx & 0x7FF00) >> 8));
			L0[1] = (float)((c->ls & 2) ? n->scy + ((int)l & linemask) + v
						 : n->scy + (((int)l * incv) >> 8));
		}
		break;
	}
}

/* a bitmap with line scroll (path 3): the line's start dot, read on linearly from there (the fs_nbg bitmap branch takes
 * L1.w = start), past the end of a bitmap row into the next one, as Kronos-GL Vdp2DrawBitmapLineScroll does. NiGHTS's
 * intro movie packs its 352-dot lines back to back at any horizontal offset (wrapped inside the row they showed lines
 * of other picture lines). Row and offset as Kronos-GL: the start's row is one up when the line's offset plus the
 * scroll wrapped (its "sv - 1"). Switch: gxr_bench_bitmap_ls (bench bmpls=, player gx_bmpls=). */
int gxr_bmp_ls_linear = 1;

static float bitmap_line_start(const struct nreg *q, int ls, int h, const float *L0)
{
	int bw = (q->bmsz & 2) ? 1024 : 512, bh = (q->bmsz & 1) ? 512 : 256;
	int sh = (int)floorf(L0[0] / 256.0f) & (bw - 1), sv = (int)L0[1] & (bh - 1), n0;
	if ((ls & 1) && h >= 0 && h < sh && sv > 0)
		sv -= 1;
	n0 = sh + sv * bw;
	if (q->cn == 0)
		n0 &= ~3;
	return (float)n0;
}

/* the real picture's line l: this line's registers, table entry of the line's interval */
static inline void nbg_line_real(int id, unsigned l, const struct nreg *q, const struct nbg_cfg *c, int linemask,
				 int path, float *L0, float *L1)
{
	int zx = id < 2 ? (int)((q->zmx & 0x7FF00) >> 8) : 256;
	int zy = id < 2 ? (int)((q->zmy & 0x7FF00) >> 8) : 256;
	int li = (int)l / (c->lineinc ? c->lineinc : 1);
	int x0 = (q->scx << 8) | q->scxd;
	int h, v, z, hf;
	line_entry(c->lstbl, c->ls, li, &h, &v, &z, &hf);
	if (c->ls & 1)
		x0 += (h << 8) | hf;
	L0[0] = (float)x0;
	L1[0] = (float)((c->ls & 4) ? z : zx);
	if (c->ls & 2)
		L0[1] = (float)(q->scy + ((int)l & linemask) + v);
	else
		L0[1] = (float)((((q->scy << 8) | q->scyd) + (int)l * zy) >> 8);
	if (path == 3 && gxr_bmp_ls_linear)
		L1[3] = bitmap_line_start(q, c->ls, h, L0);
}

/* the per-line table (model or real) */
static void nbg_lines(int id, unsigned nl, unsigned w, int model, struct nbg *s, struct gxr_frame_info *fi,
		      const struct nbg_cfg *c)
{
	const struct nreg *n = &s->n;
	int linemask = c->lineinc ? c->lineinc - 1 : 0;
	int incv = (int)(1.0 / c->ciy * 256.0);
	unsigned l;
	for (l = 0; l < MAXL; l++) {
		unsigned lr = l < nl ? l : (nl ? nl - 1 : 0);
		const Vdp2 *rl = &gxr_lines[lr];
		struct nreg q;
		float *L0 = s->lines[l][0], *L1 = s->lines[l][1];
		int32_t cr = gxr_cram_line[lr];
		int prio, shown;
		nreg_get(id, rl, &q);
		L0[2] = (float)(cr >= 0 && cr < GXR_CRAM_ROWS - 1 ? cr : 0);
		L1[1] = pack_win(win_tab[0][l]);
		L1[2] = pack_win(win_tab[1][l]);
		L1[3] = -1.0f;
		if (model) {
			prio = s->path == 1 ? q.prio : n->prio;
			shown = 1;
			nbg_line_model(id, l, w, n, s->path, c, linemask, incv, L0, L1);
		} else {
			prio = q.prio;
			shown = nbg_on(id, rl);
			nbg_line_real(id, l, &q, c, linemask, s->path, L0, L1);
		}
		L0[3] = (float)(shown + 2 * prio);
		if (l < nl && (uint32_t)cr > fi->cram_max && cr < GXR_CRAM_ROWS)
			fi->cram_max = (uint32_t)cr;
	}
}

/* compose-side values and the frame's feature bits */
static void nbg_finish(int id, int model, struct nbg *s, struct gxr_frame_info *fi, const struct nbg_cfg *c)
{
	const Vdp2 *r0 = &gxr_lines[0];
	const struct nreg *n = &s->n;

	s->mode = cc_mode(r0, n->cc);
	if (model)
		s->isrgb = id == 0 ? n->cn > 2 : (id == 1 ? (((r0->CHCTLA >> 12) & 0x4) > 2) : 0);
	else
		s->isrgb = id < 2 ? n->cn > 2 : 0;
	s->lncl = n->lncl;
	s->win = win_bits(n->wctl);

	if (c->cix != 1.0f || c->ciy != 1.0f)
		fi->feat |= GXR_F_ZOOM;
	if (c->ls & 3)
		fi->feat |= GXR_F_LSCR;
	if (c->ls & 4)
		fi->feat |= GXR_F_LZOOM;
	if (c->vcs && !n->bitmap)
		fi->feat |= GXR_F_VCS;
	if (n->spm)
		fi->feat |= GXR_F_SPRIO;
	if (n->scm)
		fi->feat |= GXR_F_SPCC;
	if (n->lncl)
		fi->feat |= GXR_F_LNCL;
	if (s->win & 0x05)
		fi->feat |= GXR_F_WINDOW;
	if (s->win & 0x10)
		fi->feat |= GXR_F_SPWIN;
	if (n->cc)
		fi->feat |= (s->mode == 2) ? GXR_F_CCADD : GXR_F_CC;
	if (n->sd)
		fi->feat |= GXR_F_SHADOW;
	if (id >= 2)
		fi->feat |= GXR_F_NBG23;
	s->drawn = 1;
	fi->layers |= 1u << id;
	fi->fmt[id] = (uint32_t)n->cn;
}

/* Kronos Vdp2DrawNBG0-3 gating and parameters, then the per-line table (model or real) */
static int setup_nbg(int id, unsigned nl, unsigned w, unsigned rows, int model, struct nbg *s, struct gxr_frame_info *fi)
{
	struct nbg_cfg c = { .pns = 2, .pw = 8, .planew = 1, .planeh = 1, .vcsinc = 4,
			     .cix = 1.0f, .ciy = 1.0f, .maxzoom = 1.0f };

	memset(s->p, 0, sizeof(s->p));
	s->drawn = 0;
	nreg_get(id, &gxr_lines[0], &s->n);
	if (!nbg_gate(id, nl, model, &s->n, &c))
		return 0;
	nbg_scroll(id, &gxr_lines[0], &s->n, &c);
	nbg_layout(id, w, &s->n, s, fi, &c);
	nbg_header(id, rows, model, s, fi, &c);
	nbg_lines(id, nl, w, model, s, fi, &c);
	nbg_finish(id, model, s, fi, &c);
	return 1;
}

/* ---- RBG0 (Kronos vidcs.c Vdp2DrawRBG0_part / Vdp2DrawRotation_in_sync, vidshared.c Vdp2ReadRotationTable) ---- */
struct rotp {
	float Xst, Yst, Zst, dXst, dYst, dX, dY, A, B, C, D, E, F, Px, Py, Pz, Cx, Cy, Cz, Mx, My, kx, ky, KAst, dKAst, dKAx;
	float dx, dy, Xp, Yp;
	int coefenab, linecoefenab, coefsize, coefmode, kmem, screenover, planew, planeh, MaxH, MaxV;
	uint32_t coeftbl, charaddr, plane[16];
};

static uint32_t rd32(uint32_t a)
{
	return ((uint32_t)rd16(a) << 16) | rd16(a + 2);
}

static float fx(uint32_t i, uint32_t mask, uint32_t sign, uint32_t ext)
{
	return (float)(int32_t)((i & mask) | ((i & sign) ? ext : 0)) / 65536;
}

static void bank_of(const Vdp2 *r, uint32_t a, int *bank)
{
	/* vidshared.c Vdp2GetBank, 4 Mbit VRAM */
	if (a < 0x20000) *bank = 0;
	else if (a < 0x40000) *bank = (r->RAMCTL & 0x100) ? 1 : 0;
	else if (a < 0x60000) *bank = 2;
	else *bank = (r->RAMCTL & 0x200) ? 3 : 2;
}

static void read_rot(int which, struct rotp *p, const Vdp2 *r)
{
	uint32_t addr = (uint32_t)r->RPTA.all << 1, i;
	memset(p, 0, sizeof(*p));
	if (which == 0) {
		addr &= 0x000FFF7C;
		p->linecoefenab = r->KTCTL & 0x10;
		p->coefenab = r->KTCTL & 0x1;
	} else {
		addr = (addr & 0x000FFFFC) | 0x80;
		p->coefenab = r->KTCTL & 0x100;
		p->linecoefenab = r->KTCTL & 0x1000;
	}
	p->Xst = fx(rd32(addr), 0x1FFFFFC0, 0x10000000, 0xF0000000); addr += 4;
	p->Yst = fx(rd32(addr), 0x1FFFFFC0, 0x10000000, 0xF0000000); addr += 4;
	p->Zst = fx(rd32(addr), 0x1FFFFFC0, 0x10000000, 0xF0000000); addr += 4;
	p->dXst = fx(rd32(addr), 0x0007FFC0, 0x00040000, 0xFFFC0000); addr += 4;
	p->dYst = fx(rd32(addr), 0x0007FFC0, 0x00040000, 0xFFFC0000); addr += 4;
	p->dX = fx(rd32(addr), 0x0007FFC0, 0x00040000, 0xFFFC0000); addr += 4;
	p->dY = fx(rd32(addr), 0x0007FFC0, 0x00040000, 0xFFFC0000); addr += 4;
	p->A = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
	p->B = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
	p->C = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
	p->D = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
	p->E = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
	p->F = fx(rd32(addr), 0x000FFFC0, 0x00080000, 0xFFF80000); addr += 4;
#define S14(v) ((float)(int32_t)(((v) & 0x3FFF) | (((v) & 0x2000) ? 0xFFFFC000u : 0)))
	i = rd16(addr); p->Px = S14(i); addr += 2;
	i = rd16(addr); p->Py = S14(i); addr += 2;
	i = rd16(addr); p->Pz = S14(i); addr += 4;
	i = rd16(addr); p->Cx = S14(i); addr += 2;
	i = rd16(addr); p->Cy = S14(i); addr += 2;
	i = rd16(addr); p->Cz = S14(i); addr += 4;
#undef S14
	p->Mx = fx(rd32(addr), 0x3FFFFFC0, 0x20000000, 0xE0000000); addr += 4;
	p->My = fx(rd32(addr), 0x3FFFFFC0, 0x20000000, 0xE0000000); addr += 4;
	p->kx = fx(rd32(addr), 0x00FFFFFF, 0x00800000, 0xFF800000); addr += 4;
	p->ky = fx(rd32(addr), 0x00FFFFFF, 0x00800000, 0xFF800000); addr += 4;
	if (p->coefenab) {
		int bank, perdot = 0;
		i = rd32(addr);
		p->KAst = (float)(uint32_t)(i & 0xFFFFFFC0) / 65536;
		addr += 4;
		p->dKAst = fx(rd32(addr), 0x03FFFFC0, 0x02000000, 0xFE000000);
		addr += 4;
		if (r->RAMCTL & 0x8000) {
			p->kmem = 1;
			p->dKAx = fx(rd32(addr), 0x03FFFFC0, 0x02000000, 0xFE000000);
		}
		addr += 4;
		if (which == 0) {
			p->coefsize = (r->KTCTL & 0x2) ? 2 : 4;
			p->coeftbl = (uint32_t)(((r->KTAOF & 0x7) * 0x10000 + (int)p->KAst) * p->coefsize);
			p->coefmode = (r->KTCTL >> 2) & 3;
		} else {
			p->coefsize = (r->KTCTL & 0x200) ? 2 : 4;
			p->coeftbl = (uint32_t)((((r->KTAOF >> 8) & 0x7) * 0x10000 + (int)p->KAst) * p->coefsize);
			p->coefmode = (r->KTCTL >> 10) & 3;
		}
		/* setupPerdot: dKAx from the table when the coefficient table's bank is set to coefficients (RAMCTL 1) */
		if (p->kmem == 0 && !(which == 1 && r->RPMD == 2)) {
			bank_of(r, p->coeftbl, &bank);
			perdot = (r->RAMCTL >> (2 * bank)) & 3;
			p->dKAx = perdot == 1 ? fx(rd32(addr - 4), 0x03FFFFC0, 0x02000000, 0xFE000000) : 0.0f;
		}
	}
}

struct rbg {
	int drawn;
	float c[8][4], pa[26][4], lines[MAXL][4];
	int mode, isrgb, lncl, win;
};
static struct rbg rbg0;

static void plane_size(int reg, int *w, int *h)
{
	*w = (reg & 3) == 1 || (reg & 3) == 3 ? 2 : 1;
	*h = (reg & 3) == 3 ? 2 : 1;
}

/* Vdp2DrawRotation_in_sync: screen position terms of A, and of B when RPMD != 0 */
static void rbg_screen_terms(const Vdp2 *r, struct rotp pp[2])
{
	int p;
	for (p = 0; p < 2; p++) {
		struct rotp *q = &pp[p];
		if (p == 1 && r->RPMD == 0)
			break;
		q->dx = q->A * q->dX + q->B * q->dY;
		q->dy = q->D * q->dX + q->E * q->dY;
		q->Xp = q->A * (q->Px - q->Cx) + q->B * (q->Py - q->Cy) + q->C * (q->Pz - q->Cz) + q->Cx + q->Mx;
		q->Yp = q->D * (q->Px - q->Cx) + q->E * (q->Py - q->Cy) + q->F * (q->Pz - q->Cz) + q->Cy + q->My;
	}
}

/* each parameter's screen size and its 16 plane addresses */
static void rbg_planes(const Vdp2 *r, struct rotp pp[2], const struct nreg *n, int pns, int iw, int ih)
{
	int p, k;
	for (p = 0; p < 2; p++) {
		struct rotp *q = &pp[p];
		q->MaxH = 8 * 64 * q->planew * 4;
		q->MaxV = 8 * 64 * q->planeh * 4;
		if (q->screenover == 3) {
			q->MaxH = 512;
			q->MaxV = 512;
		}
		for (k = 0; k < 16; k++) {
			static const int off[16] = { 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1 };
			const uint16_t ra[8] = { r->MPABRA, r->MPCDRA, r->MPEFRA, r->MPGHRA, r->MPIJRA, r->MPKLRA, r->MPMNRA, r->MPOPRA };
			const uint16_t rb[8] = { r->MPABRB, r->MPCDRB, r->MPEFRB, r->MPGHRB, r->MPIJRB, r->MPKLRB, r->MPMNRB, r->MPOPRB };
			unsigned reg = p == 0 ? ra[k / 2] : rb[k / 2];
			unsigned tmp = (p == 0 ? ((unsigned)(r->MPOFR & 0x7) << 6) : ((unsigned)(r->MPOFR & 0x70) << 2)) |
				       (off[k] ? reg >> 8 : reg & 0xFF);
			q->plane[k] = plane_addr(n, tmp, pns, iw, ih);
		}
	}
}

/* the layer's uniforms (rbg0.c) */
static void rbg_uniforms(const Vdp2 *r, int bitmap, int cn, int pns, int wh, int iw, int rpmd, int model)
{
	rbg0.c[0][0] = (float)bitmap;
	rbg0.c[0][1] = (float)cn;
	rbg0.c[0][2] = (float)!(r->BGON & 0x1000);
	rbg0.c[0][3] = (float)((r->RAMCTL >> 12) & 3);
	rbg0.c[1][0] = (float)pns;
	rbg0.c[1][1] = (float)wh;
	rbg0.c[1][2] = (float)(r->PNCR & 0x3FF);
	rbg0.c[1][3] = (float)((r->PNCR >> 14) & 1);
	rbg0.c[2][0] = (float)(64 >> (wh - 1));
	rbg0.c[2][1] = (float)((64 >> (wh - 1)) * (64 >> (wh - 1)));
	rbg0.c[2][2] = (float)(2 + wh);
	rbg0.c[2][3] = (float)iw;
	if (bitmap) {
		rbg0.c[3][0] = 512.0f;
		rbg0.c[3][1] = ((r->CHCTLB >> 10) & 1) ? 512.0f : 256.0f;
		rbg0.c[3][2] = (float)((r->BMPNB & 7) << 4);
	}
	rbg0.c[4][0] = (float)((r->SFPRMD >> 8) & 3);
	rbg0.c[4][1] = (float)((r->SFCCMD >> 8) & 3);
	rbg0.c[4][2] = (float)((r->SFSEL & 0x10) ? r->SFCODE >> 8 : r->SFCODE & 0xFF);
	rbg0.c[4][3] = (float)((r->CRAOFB & 7) << 8);
	rbg0.c[5][0] = (float)rpmd;
	rbg0.c[5][2] = 0.0f;
	if (rpmd == 3) {
		if ((r->WCTLD >> 1) & 1) {
			rbg0.c[5][1] = (float)(r->WCTLD & 1);
			rbg0.c[5][2] = 0.0f;
		} else if ((r->WCTLD >> 3) & 1) {
			rbg0.c[5][1] = (float)((r->WCTLD >> 2) & 1);
			rbg0.c[5][2] = 1.0f;
		} else
			rbg0.c[5][0] = 0.0f;	/* updateRBG0: RPMD 3 without a window uses parameter A */
	}
	rbg0.c[5][3] = (float)GXR_CRAM_LIVE;
	rbg0.c[6][0] = (float)(r->PRIR & 7);
	rbg0.c[6][1] = (float)model;
}

/* the rotation parameters A and B (rbg0.pa, 13 rows each) */
static void rbg_param_uniforms(const Vdp2 *r, const struct rotp pp[2], int bitmap)
{
	int p, k;
	for (p = 0; p < 2; p++) {
		const struct rotp *q = &pp[p];
		float (*a)[4] = rbg0.pa + 13 * p;
		a[0][0] = q->Xst; a[0][1] = q->Yst; a[0][2] = q->Zst; a[0][3] = q->dXst;
		a[1][0] = q->dYst; a[1][1] = q->A; a[1][2] = q->B; a[1][3] = q->C;
		a[2][0] = q->D; a[2][1] = q->E; a[2][2] = q->F; a[2][3] = q->Px;
		a[3][0] = q->Py; a[3][1] = q->Pz; a[3][2] = q->dx; a[3][3] = q->dy;
		a[4][0] = q->Xp; a[4][1] = q->Yp; a[4][2] = q->kx; a[4][3] = q->ky;
		a[5][0] = (float)(q->coefenab != 0); a[5][1] = (float)q->coeftbl; a[5][2] = q->dKAst; a[5][3] = q->dKAx;
		a[6][0] = (float)q->coefsize; a[6][1] = (float)q->coefmode; a[6][2] = (float)q->kmem;
		a[6][3] = (float)(q->linecoefenab != 0);
		a[7][0] = (float)q->screenover; a[7][1] = (float)q->MaxH; a[7][2] = (float)q->MaxV;
		a[7][3] = bitmap ? (float)q->charaddr : (float)(p == 0 ? r->OVPNRA : r->OVPNRB);
		a[8][0] = (float)(8 + q->planew); a[8][1] = (float)(8 + q->planeh);
		a[8][2] = (float)(8 * 64 * q->planew - 1); a[8][3] = (float)(8 * 64 * q->planeh - 1);
		for (k = 0; k < 16; k++)
			a[9 + k / 4][k % 4] = (float)q->plane[k];
	}
}

static int setup_rbg(unsigned nl, unsigned rows, int model, struct gxr_frame_info *fi)
{
	const Vdp2 *r = &gxr_lines[0];
	struct rotp pp[2];
	struct nreg n;
	int bitmap, cn, pns, wh, iw, ih, rpmd = r->RPMD & 3;
	unsigned l;
	memset(&rbg0, 0, sizeof(rbg0));
	if (!(r->BGON & 0x10) || (r->RAMCTL & 0xFF) == 0 || (r->PRIR & 7) == 0)
		return 0;
	bitmap = (r->CHCTLB & 0x200) != 0;
	cn = (r->CHCTLB >> 12) & 7;
	read_rot(0, &pp[0], r);
	read_rot(1, &pp[1], r);
	pp[0].charaddr = (r->MPOFR & 0x7) * 0x20000;
	pp[1].charaddr = (r->MPOFR & 0x70) * 0x2000;
	plane_size(r->PLSZ >> 8, &pp[0].planew, &pp[0].planeh);
	plane_size(r->PLSZ >> 12, &pp[1].planew, &pp[1].planeh);
	pp[0].screenover = (r->PLSZ >> 10) & 3;
	pp[1].screenover = (r->PLSZ >> 14) & 3;
	if (bitmap) {
		uint32_t ca = (rpmd == 1) ? pp[1].charaddr : pp[0].charaddr;
		int bk = (int)(((ca >> 16) & 0xF) >> ((r->VRSIZE >> 15) & 1)) >> 1;
		if ((((r->RAMCTL >> (bk << 1)) & 3) != 3) && rpmd < 2)
			return 0;
	}
	rbg_screen_terms(r, pp);
	memset(&n, 0, sizeof(n));
	pns = (r->PNCR & 0x8000) ? 1 : 2;
	wh = (r->CHCTLB & 0x100) ? 2 : 1;
	n.wh2 = wh == 2;
	plane_size(rpmd == 1 ? r->PLSZ >> 12 : r->PLSZ >> 8, &iw, &ih);
	rbg_planes(r, pp, &n, pns, iw, ih);
	rbg_uniforms(r, bitmap, cn, pns, wh, iw, rpmd, model);
	rbg_param_uniforms(r, pp, bitmap);
	for (l = 0; l < MAXL; l++) {
		unsigned lr = l < nl ? l : (nl ? nl - 1 : 0);
		int32_t cr = gxr_cram_line[lr];
		rbg0.lines[l][0] = (float)(cr >= 0 && cr < GXR_CRAM_ROWS - 1 ? cr : 0);
		rbg0.lines[l][1] = (gxr_lines[lr].BGON & 0x10) ? 1.0f : 0.0f;
		rbg0.lines[l][2] = pack_win(win_tab[0][l]);
		rbg0.lines[l][3] = pack_win(win_tab[1][l]);
	}
	(void)rows;
	rbg0.mode = cc_mode(r, (r->CCCTL >> 4) & 1);
	rbg0.isrgb = cn > 2;
	rbg0.lncl = (r->LNCLEN >> 4) & 1;
	rbg0.win = win_bits(r->WCTLC & 0xFF);
	if (pp[0].kmem || pp[1].kmem || ((r->SFCCMD >> 8) & 3) == 3)
		fi->feat |= GXR_F_SPCC;	/* reads the live colour-RAM row */
	rbg0.drawn = 1;
	fi->layers |= 1u << RBG_L;
	return 1;
}

static void rbg_pass(unsigned w, unsigned h, unsigned rep, int model)
{
	float *u = ublock;
	gxc_set_target(t_layer[RBG_L]);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p_rbg);
	gxc_bind_tex(0, t_vram);
	gxc_bind_tex(1, t_cram);
	u[0] = (float)w;
	u[1] = (float)h;
	u[2] = (float)rep;
	u[3] = (float)model;
	memcpy(u + 4, rbg0.c, sizeof(rbg0.c));
	memcpy(u + 4 + 32, rbg0.pa, sizeof(rbg0.pa));
	memcpy(u + 4 + 32 + 104, rbg0.lines, sizeof(rbg0.lines));
	gxc_uniforms(u, (4 + 32 + 104 + 4 * MAXL) * sizeof(float));
	quad(0.0f, 0.0f, (float)w, (float)h);
}

static void frame_flags(unsigned nl, struct gxr_frame_info *fi)
{
	unsigned l;
	for (l = 0; l < nl; l++) {
		const Vdp2 *r = &gxr_lines[l];
		if (r->BGON & 0x20)	/* RBG1 (RBG0 is drawn since stage 2) */
			fi->other |= GXR_X_RBG;
		if ((r->TVMD & 0xC0) == 0xC0 || (r->TVMD & 2))
			fi->other |= GXR_X_HIRES;
	}
	if (gxr_lines[0].CCCTL & 0x8000)
		fi->other |= GXR_X_GRAD;
}

/* ---- passes ---- */
static uint8_t ctab[8][4096];	/* line table rows (t_ctab rows 0-7; 5-7: CC ratios per compose candidate) */

static void nbg_pass(int id, unsigned w, unsigned h, unsigned rep, int model)
{
	float *u = ublock;
	gxc_set_target(t_layer[id]);
	gxc_blend(GXC_BLEND_NONE);
	gxc_use(p_nbg);
	gxc_bind_tex(0, t_vram);
	gxc_bind_tex(1, t_cram);
	u[0] = (float)w;
	u[1] = (float)h;
	u[2] = (float)rep;
	u[3] = (float)model;
	memcpy(u + 4, nbg[id].p, sizeof(nbg[id].p));
	memcpy(u + 4 + 48, nbg[id].lines, sizeof(nbg[id].lines));
	gxc_uniforms(u, (4 + 48 + 8 * MAXL) * sizeof(float));
	quad(0.0f, 0.0f, (float)w, (float)h);
}

/* Kronos's colour-offset byte (VIDCSReadColorOffset: 128 + off / 2, truncated) */
static uint8_t kronos_off_byte(int off)
{
	return (uint8_t)((int)(128.0f + (off / 2.0)) & 0xFF);
}

/* colour offset of a screen (CLOFEN/CLOFSL bit) on line r into a table texel */
static void put_offset(uint8_t *t, const Vdp2 *r, int bit, int shown, int model)
{
	int o[3] = { 0, 0, 0 }, k, en = (r->CLOFEN & bit) != 0;
	if (en) {
		int b = (r->CLOFSL & bit) != 0;
		o[0] = offset9(b ? r->COBR : r->COAR);
		o[1] = offset9(b ? r->COBG : r->COAG);
		o[2] = offset9(b ? r->COBB : r->COAB);
	}
	if (model) {
		for (k = 0; k < 3; k++)
			t[k] = !shown ? 0 : en ? kronos_off_byte(o[k]) : 0x80;
		t[3] = 0;
		return;
	}
	t[3] = 0;
	for (k = 0; k < 3; k++) {
		t[k] = (uint8_t)(o[k] & 0xFF);
		if (o[k] < 0)
			t[3] |= (uint8_t)(1 << k);
	}
}

/* an RGB colour from colour RAM row `row`, entry idx (Kronos Vdp2ColorRamGetLineColor for the model) */
static void cram_rgb(unsigned row, unsigned idx, int mode, uint8_t *rgb)
{
	if (mode < 2) {
		unsigned c = cram16(row, (idx << 1) & 0xFFF);
		rgb[0] = (uint8_t)((c & 0x1F) << 3);
		rgb[1] = (uint8_t)(((c >> 5) & 0x1F) << 3);
		rgb[2] = (uint8_t)(((c >> 10) & 0x1F) << 3);
	} else {
		unsigned a = (idx << 2) & 0xFFF, d1 = cram16(row, a), d2 = cram16(row, (a + 2) & 0xFFF);
		rgb[0] = (uint8_t)(d2 & 0xFF);
		rgb[1] = (uint8_t)(d2 >> 8);
		rgb[2] = (uint8_t)(d1 & 0xFE);
	}
}

static double now_ms(void)
{
	return vrec_ticks_us(vrec_ticks()) / 1000.0;
}

#define CU_N (4 * 33)	/* the compose uniforms (floats) */

/* window line tables: Kronos builds them once from line 0's registers; the real picture per line */
static void cmp_windows(unsigned nl, unsigned rows, int model, int hshift, struct gxr_frame_info *fi)
{
	const Vdp2 *r0 = &gxr_lines[0];
	unsigned l;
	for (l = 0; l < MAXL; l++) {
		const Vdp2 *rw = model ? r0 : &gxr_lines[l < nl ? l : nl - 1];
		win_tab[0][l] = l < rows ? window_line(rw, 0, (int)l, hshift) : 0xFF;
		win_tab[1][l] = l < rows ? window_line(rw, 1, (int)l, hshift) : 0xFF;
	}
	if ((r0->LWTA0.part.U | r0->LWTA1.part.U) & 0x8000)
		fi->feat |= GXR_F_LNWIN;
}

/* layer setup (only with the display on: Kronos does not draw the screens with it off); the layer targets at size */
static int cmp_layers(unsigned nl, unsigned w, unsigned h, unsigned rows, int display_on, int model, struct gxr_frame_info *fi)
{
	unsigned k;
	int layers = 0;
	if (display_on)
		for (k = 0; k < NBGS; k++)
			if (setup_nbg((int)k, nl, w, rows, model, &nbg[k], fi))
				layers |= 1 << k;
	if (display_on && setup_rbg(nl, rows, model, fi))
		layers |= 1 << RBG_L;
	if (layers && (!t_layer[0] || layer_w != w || layer_h != h)) {
		for (k = 0; k < NBGS + 1; k++) {
			gxc_tex_destroy(t_layer[k]);
			t_layer[k] = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		}
		layer_w = w;
		layer_h = h;
	}
	return layers;
}

/* compose line table, line l: back screen, line colour, windows, colour offsets, CC ratios, sprite */
static inline void cmp_line(unsigned l, unsigned nl, int model, int per_line, uint32_t base, int rmode,
			    struct gxr_frame_info *fi)
{
	const Vdp2 *r0 = &gxr_lines[0];
	const Vdp2 *r = &gxr_lines[l < nl ? l : nl - 1];
	uint8_t *t0r = ctab[0] + l * 16, *t1r = ctab[1] + l * 16, *t2r = ctab[2] + l * 16;
	unsigned dot = rd16(per_line ? base + 2 * l : base), k;
	int32_t cr = gxr_cram_line[l < nl ? l : nl - 1];
	int bk = model ? (int)((r0->CCRLB >> 8) & 0x1F) : (int)((r->CCRLB >> 8) & 0x1F);
	/* back screen */
	t0r[0] = (uint8_t)((dot & 0x1F) << 3);
	t0r[1] = (uint8_t)(((dot >> 5) & 0x1F) << 3);
	t0r[2] = (uint8_t)(((dot >> 10) & 0x1F) << 3);
	t0r[3] = (uint8_t)(((31 - bk) << 3) | 1);
	if (model && !per_line)
		t0r[3] = 0xF9;	/* YglSetBackColor: alpha 0xF8 | NONE */
	if (model && per_line && (r->CLOFEN & 0x20)) {
		/* Kronos bakes the back's colour offset into its per-line colour (wrapping in a u8) and the
		   compose adds it again */
		int b = (r->CLOFSL & 0x20) != 0, c[3], i;
		c[0] = (int)((dot & 0x1F) << 3) + offset9(b ? r->COBR : r->COAR);
		c[1] = (int)(((dot >> 5) & 0x1F) << 3) + offset9(b ? r->COBG : r->COAG);
		c[2] = (int)(((dot >> 10) & 0x1F) << 3) + offset9(b ? r->COBB : r->COAB);
		for (i = 0; i < 3; i++)
			t0r[i] = (uint8_t)(c[i] < 0 ? 0 : c[i]);
	}
	/* line colour screen: Kronos reads colour RAM at VBlank-in, line 0's table registers */
	{
		const Vdp2 *rc = model ? r0 : r;
		int inc = (rc->LCTA.part.U & 0x8000) ? 2 : 0, lc = (int)(rc->CCRLB & 0x1F);
		uint32_t a = ((rc->LCTA.all & 0x7FFFF) << 1) + (uint32_t)(inc * (int)l);
		unsigned row = model ? GXR_CRAM_LIVE : (unsigned)(cr >= 0 && cr < GXR_CRAM_ROWS - 1 ? cr : 0);
		if (r0->LNCLEN) {
			cram_rgb(row, rd16(a), rmode, t0r + 4);
			t0r[7] = (uint8_t)(((31 - lc) << 3) | 1);
		}
	}
	/* windows */
	t0r[8] = (uint8_t)(win_tab[0][l] & 0xFF);
	t0r[9] = (uint8_t)((win_tab[0][l] >> 8) & 0xFF);
	t0r[10] = (uint8_t)((win_tab[0][l] >> 16) & 0xFF);
	t0r[11] = (uint8_t)((win_tab[0][l] >> 24) & 0xFF);
	t0r[12] = (uint8_t)(win_tab[1][l] & 0xFF);
	t0r[13] = (uint8_t)((win_tab[1][l] >> 8) & 0xFF);
	t0r[14] = (uint8_t)((win_tab[1][l] >> 16) & 0xFF);
	t0r[15] = (uint8_t)((win_tab[1][l] >> 24) & 0xFF);
	/* colour offsets: back, NBG0-2 / NBG3; CC ratios */
	put_offset(t1r + 0, r, 0x20, 1, model);
	put_offset(t1r + 4, r, 0x01, nbg_on(0, r), model);
	put_offset(t1r + 8, r, 0x02, nbg_on(1, r), model);
	put_offset(t1r + 12, r, 0x04, nbg_on(2, r), model);
	put_offset(t2r + 0, r, 0x08, nbg_on(3, r), model);
	t2r[4] = (uint8_t)(r->CCRNA & 0x1F);
	t2r[5] = (uint8_t)((r->CCRNA >> 8) & 0x1F);
	t2r[6] = (uint8_t)(r->CCRNB & 0x1F);
	t2r[7] = (uint8_t)((r->CCRNB >> 8) & 0x1F);
	put_offset(t2r + 8, r, 0x10, (r->BGON & 0x10) != 0, model);	/* RBG0 */
	t2r[12] = (uint8_t)(r->CCRR & 0x1F);
	if (r->CLOFEN & 0x2F)
		fi->feat |= GXR_F_OFFSET;
	/* sprite: priorities and CC ratios S0-S7 (Kronos YglUpdateVdp2Reg, per line), its colour offset, colour-RAM
	   row, colour-RAM offset (CRAOFB bits 4-6), SPCCN */
	{
		uint8_t *t3r = ctab[3] + l * 16, *t4r = ctab[4] + l * 16;
		const uint16_t pr[4] = { r->PRISA, r->PRISB, r->PRISC, r->PRISD };
		const uint16_t ra[4] = { r->CCRSA, r->CCRSB, r->CCRSC, r->CCRSD };
		int32_t crow = cr >= 0 && cr < GXR_CRAM_ROWS - 1 ? cr : 0;
		for (k = 0; k < 4; k++) {
			t3r[2 * k] = (uint8_t)(pr[k] & 7);
			t3r[2 * k + 1] = (uint8_t)((pr[k] >> 8) & 7);
			t3r[8 + 2 * k] = (uint8_t)(ra[k] & 0x1F);
			t3r[8 + 2 * k + 1] = (uint8_t)((ra[k] >> 8) & 0x1F);
		}
		put_offset(t4r, r, 0x40, 1, model);
		t4r[4] = (uint8_t)(crow & 0xFF);
		t4r[5] = (uint8_t)((crow >> 8) & 0xFF);
		t4r[6] = (uint8_t)((r->CRAOFB >> 4) & 7);
		t4r[7] = (uint8_t)((r->SPCTL >> 8) & 7);
	}
}

/* the compose line table (ctab rows 0-7) */
static void cmp_line_table(unsigned nl, unsigned rows, int model, int rmode, struct gxr_frame_info *fi)
{
	const Vdp2 *r0 = &gxr_lines[0];
	uint32_t base;
	int per_line;
	unsigned l, k;
	memset(ctab, 0, sizeof(ctab));
	base = (r0->VRSIZE & 0x8000) ? ((((uint32_t)r0->BKTAU & 0x7) << 16) | r0->BKTAL) * 2
				     : ((((uint32_t)r0->BKTAU & 0x3) << 16) | r0->BKTAL) * 2;
	per_line = (r0->BKTAU & 0x8000) != 0;
	if (per_line)
		fi->feat |= GXR_F_BACKLN;
	for (l = 0; l < rows; l++)
		cmp_line(l, nl, model, per_line, base, rmode, fi);
	/* rows 5-7: the CC ratio of each compose candidate k (row 5 + k / 4, slot k % 4, byte 0; 8 = none: row 7, zero) */
	for (l = 0; l < rows; l++) {
		const uint8_t *t0r = ctab[0] + l * 16, *t2r = ctab[2] + l * 16;
		uint8_t rr[8];
		rr[0] = 0;
		rr[1] = t2r[12];
		for (k = 0; k < 4; k++)
			rr[2 + k] = t2r[4 + k];
		rr[6] = (uint8_t)(31 - (t0r[3] >> 3));
		rr[7] = (uint8_t)(31 - (t0r[7] >> 3));
		for (k = 0; k < 8; k++)
			ctab[5 + k / 4][l * 16 + (k % 4) * 4] = rr[k];
	}
}

/* the line table and the live colour-RAM row to the GPU, then the layer passes */
static void cmp_layer_passes(int layers, unsigned w, unsigned h, unsigned rep, int model)
{
	unsigned k;
	for (k = 0; k < 8; k++)
		gxr_upload_row(t_ctab, k, ctab[k]);
	/* colour RAM at VBlank-in: only special CC by colour MSB reads it on the GPU */
	if (gxr_cram_live_dirty)
		for (k = 0; k < NBGS; k++)
			if ((layers & (1 << k)) && nbg[k].n.scm == 3) {
				gxr_upload_row(t_cram, GXR_CRAM_LIVE, gxr_cram[GXR_CRAM_LIVE]);
				gxr_cram_live_dirty = 0;
				break;
			}
	/* RBG0 reads it for coefficients in colour RAM and special CC by colour MSB */
	if (gxr_cram_live_dirty && (layers & (1 << RBG_L)) &&
	    (rbg0.pa[6][2] > 0.5f || rbg0.pa[19][2] > 0.5f || rbg0.c[4][1] == 3.0f)) {
		gxr_upload_row(t_cram, GXR_CRAM_LIVE, gxr_cram[GXR_CRAM_LIVE]);
		gxr_cram_live_dirty = 0;
	}
	for (k = 0; k < NBGS; k++)
		if (layers & (1 << k))
			nbg_pass((int)k, w, h, rep, model);
	if (layers & (1 << RBG_L))
		rbg_pass(w, h, rep, model);
	last_layers = (unsigned)layers;
}

/* compose uniforms: frame, layers, CC / window flags */
static void cmp_uniforms(float *cu, unsigned w, unsigned h, unsigned rep, int display_on, int model, int layers,
			 struct gxr_frame_info *fi)
{
	const Vdp2 *r0 = &gxr_lines[0];
	unsigned k;
	memset(cu, 0, sizeof(float) * CU_N);
	cu[0] = (float)w;
	cu[1] = (float)h;
	cu[2] = (float)rep;
	cu[3] = (float)model;
	for (k = 0; k < NBGS; k++)
		if (layers & (1 << k)) {
			cu[4 + 4 * k + 0] = 1.0f;
			cu[4 + 4 * k + 1] = (float)nbg[k].mode;
			cu[4 + 4 * k + 2] = (float)nbg[k].isrgb;
			cu[4 + 4 * k + 3] = (float)nbg[k].lncl;
			cu[20 + k] = (float)nbg[k].win;
		}
	cu[24] = display_on ? 1.0f : 0.0f;
	cu[25] = (float)((r0->CCCTL & 0x8400) == 0x400);
	cu[26] = (float)((r0->RAMCTL >> 12) & 3);
	/* the line colour screen's CC mode: Kronos uses the sprite's (mode[6], setupBlend(6)); hardware LCCCEN */
	cu[27] = model ? (float)((gxr_vdp1_tvmr & 1) ? 1 : cc_mode(r0, (r0->CCCTL >> 6) & 1))
		       : (float)cc_mode(r0, (r0->CCCTL >> 5) & 1);
	cu[28] = (float)win_bits((r0->WCTLD >> 8) & 0xFF);
	cu[29] = (float)((r0->SPCTL >> 4) & 1);
	cu[31] = model ? 0.0f : (float)gxr_dbg.cmp;	/* debug: compose stage output (gxinv bits 12-15) */
	if (layers & (1 << RBG_L)) {
		cu[30] = (float)rbg0.win;
		cu[56] = 1.0f;
		cu[57] = (float)rbg0.mode;
		cu[58] = (float)rbg0.isrgb;
		cu[59] = (float)rbg0.lncl;
	}
	if ((r0->WCTLD >> 8) & 0x2A)
		fi->feat |= GXR_F_CCWIN;
	if (cu[25] > 0.5f && layers)
		fi->feat |= GXR_F_CCEXT;
}

/* sprite (u_spr, see fs_compose): Kronos setupVDP2Prog's program choice as uniforms */
static void cmp_sprite_uniforms(float *cu, unsigned w, unsigned rep)
{
	/* per type: priority shift/bits, CC shift/bits, colour-data bits (Yglprg_vdp2_sprite_type_0..F) */
	static const uint8_t tp[16][5] = {
		{ 14, 2, 11, 3, 11 }, { 13, 3, 11, 2, 11 }, { 14, 1, 11, 3, 11 }, { 13, 2, 11, 2, 11 },
		{ 13, 2, 10, 3, 10 }, { 12, 3, 11, 1, 11 }, { 12, 3, 10, 2, 10 }, { 12, 3, 9, 3, 9 },
		{ 7, 1, 0, 0, 7 }, { 7, 1, 6, 1, 6 }, { 6, 2, 0, 0, 6 }, { 0, 0, 6, 2, 6 },
		{ 7, 1, 0, 0, 8 }, { 7, 1, 6, 1, 8 }, { 6, 2, 0, 0, 8 }, { 0, 0, 6, 2, 8 },
	};
	const Vdp2 *r0 = &gxr_lines[0];
	int type = r0->SPCTL & 0xF, spcc = (r0->CCCTL >> 6) & 1;
	float *s = cu + 32;
	s[0] = 1.0f;
	s[1] = (float)type;
	s[2] = (float)((type > 7 ? 2 : 0) + (int)(gxr_vdp1_tvmr & 1));
	s[3] = (float)((r0->SPCTL >> 5) & 1);
	s[4] = spcc ? (float)(((r0->SPCTL >> 12) & 3) + 1) : 0.0f;
	s[5] = (float)(cc_mode(r0, spcc) - 1);
	s[6] = (float)((r0->SPCTL >> 4) & 1);
	s[7] = (float)((r0->SDCTL >> 8) & 1);
	s[8] = (float)win_bits((r0->WCTLC >> 8) & 0xFF);
	s[9] = (float)((r0->LNCLEN >> 5) & 1);
	s[10] = (float)(r0->SDCTL & 0x1F);
	s[11] = (float)tp[type][4];
	s[12] = (float)tp[type][0];
	s[13] = (float)tp[type][1];
	s[14] = (float)tp[type][2];
	s[15] = (float)tp[type][3];
	/* framebuffer dots per output dot: a 16-bit 512-wide framebuffer under a 640/704 picture is half */
	s[16] = (w >= 640 && !(gxr_vdp1_tvmr & 1)) ? 0.5f : 1.0f;
	s[17] = (float)rep;
}

/* compose candidates' constants (fs_cmp_blend u_cand): k 0 sprite, 1 RBG0, 2-5 NBG0-3, 6 back, 7 line colour, 8
   none; (CC mode, RGB, shadow enable, special CC applies), (offset row, offset slot). The sprite's mode and RGB
   flag are per dot; the shadow enables are SDCTL's (u_spr[2].z, set with the sprite layer only) */
static void cmp_candidates(float *cu)
{
	float *uc = cu + 60, sd = cu[42];
	int sdb = (int)sd;
	unsigned k;
	for (k = 0; k < 9; k++) {
		float *a = uc + 8 * k, *b = a + 4;
		a[0] = 1.0f;
		if (k == 1) {
			a[0] = cu[57];
			a[1] = cu[58];
			a[2] = (float)((sdb >> 4) & 1);
			a[3] = 1.0f;
			b[0] = 2.0f;
			b[1] = 2.0f;
		} else if (k >= 2 && k <= 5) {
			unsigned n = k - 2;
			a[0] = cu[4 + 4 * n + 1];
			a[1] = cu[4 + 4 * n + 2];
			a[2] = (float)((sdb >> n) & 1);
			a[3] = 1.0f;
			b[0] = n < 3 ? 1.0f : 2.0f;
			b[1] = n < 3 ? (float)(n + 1) : 0.0f;
		} else if (k == 0) {
			b[0] = 4.0f;
		} else if (k == 6) {
			a[1] = 1.0f;
			b[0] = 1.0f;
		} else if (k == 7) {
			a[0] = cu[27];
			a[1] = 1.0f;
		}
	}
}

/* the compose targets at size */
static void cmp_targets(unsigned w, unsigned h)
{
	if (!t_spa || cmp_w != w || cmp_h != h) {
		gxc_tex_destroy(t_spa);
		gxc_tex_destroy(t_spc);
		gxc_tex_destroy(t_sel);
		gxc_tex_destroy(t_atl);
		t_spa = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		t_spc = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		t_sel = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		t_atl = gxc_tex_create(w, 9 * h, GXC_RGBA8, GXC_TEX_TARGET);
		cmp_w = w;
		cmp_h = h;
	}
}

/* the compose passes: sprite dot, selection, candidate atlas, colour calculation and offset */
static void cmp_passes(gxc_tex *out, float *cu, unsigned w, unsigned h, unsigned rep, int model, int layers, gxc_tex *vdp1fb)
{
	unsigned k;
	gxc_blend(GXC_BLEND_NONE);
	/* 1. the sprite dot: attributes (always: the selection reads them), colour (only with a sprite layer) */
	for (k = 0; k < 2; k++) {
		if (k == 1 && cu[32] < 0.5f)
			break;	/* no sprite: its atlas region is never selected */
		cu[50] = (float)k;
		gxc_set_target(k ? t_spc : t_spa);
		gxc_use(p_cspr);
		gxc_bind_tex(0, vdp1fb ? vdp1fb : t_ctab);
		gxc_bind_tex(1, t_ctab);
		gxc_bind_tex(2, t_cram);
		gxc_uniforms(cu, sizeof(float) * CU_N);
		quad(0.0f, 0.0f, (float)w, (float)h);
	}
	cu[50] = 0.0f;
	/* 2. selection: the slots of the blend */
	gxc_set_target(t_sel);
	gxc_use(p_csel);
	for (k = 0; k < NBGS; k++)
		gxc_bind_tex(k, (layers & (1 << k)) ? t_layer[k] : t_ctab);
	gxc_bind_tex(4, t_ctab);
	gxc_bind_tex(5, t_spa);
	gxc_bind_tex(6, (layers & (1 << RBG_L)) ? t_layer[RBG_L] : t_ctab);
	gxc_uniforms(cu, sizeof(float) * CU_N);
	quad(0.0f, 0.0f, (float)w, (float)h);
	/* 3. the candidate atlas (region k = rows k h .. k h + h - 1): copies of the sprite colour and the drawn layers,
	   back and line colour per line from the line table, zeros for "none" (a region never selected is left as is) */
	if (cu[32] > 0.5f)
		gxc_copy_rect(t_atl, 0, 0, t_spc, 0, 0, (int)w, (int)h);
	if (layers & (1 << RBG_L))
		gxc_copy_rect(t_atl, 0, (int)h, t_layer[RBG_L], 0, 0, (int)w, (int)h);
	for (k = 0; k < NBGS; k++)
		if (layers & (1 << k))
			gxc_copy_rect(t_atl, 0, (int)((2 + k) * h), t_layer[k], 0, 0, (int)w, (int)h);
	gxc_set_target(t_atl);
	gxc_blend(GXC_BLEND_NONE);
	for (k = 6; k < 9; k++) {
		const float fu[8] = { (float)w, (float)(9 * h), (float)rep, 0.0f, (float)(k * h), k == 8 ? 7.0f : 0.0f,
				      k == 7 ? 1.0f : 0.0f, 0.0f };
		gxc_use(p_cfill);
		gxc_bind_tex(0, t_ctab);
		gxc_uniforms(fu, sizeof(fu));
		quad(0.0f, (float)(k * h), (float)w, (float)((k + 1) * h));
	}
	/* 4. colour calculation and colour offset */
	gxc_set_target(out);
	gxc_use(p_cblend[model ? 1 : 0]);
	gxc_bind_tex(0, t_atl);
	gxc_bind_tex(1, t_ctab);
	gxc_bind_tex(2, t_sel);
	gxc_uniforms(cu, sizeof(float) * CU_N);
	quad(0.0f, 0.0f, (float)w, (float)h);
}

void gxr_vdp2_compose(gxc_tex *out, unsigned w, unsigned h, unsigned rep, int display_on, int model,
		      gxc_tex *vdp1fb, struct gxr_frame_info *fi)
{
	const Vdp2 *r0 = &gxr_lines[0];
	unsigned nl = gxr_n_lines ? gxr_n_lines : 1, rows = h / rep;
	int layers, hshift = w >= 640 ? 0 : 1, rmode = (r0->RAMCTL >> 12) & 3;
	float cu[CU_N];
	double t0 = now_ms();
	memset(fi, 0, sizeof(*fi));
	if (nl > MAXL)
		nl = MAXL;
	if (rows > MAXL)
		rows = MAXL;
	frame_flags(nl, fi);
	if (!display_on)
		fi->other |= GXR_X_DISPOFF;
	cmp_windows(nl, rows, model, hshift, fi);
	layers = cmp_layers(nl, w, h, rows, display_on, model, fi);
	cmp_line_table(nl, rows, model, rmode, fi);
	fi->cpu_setup_ms = (float)(now_ms() - t0);
	cmp_layer_passes(layers, w, h, rep, model);
	cmp_uniforms(cu, w, h, rep, display_on, model, layers, fi);
	if (vdp1fb && display_on)
		cmp_sprite_uniforms(cu, w, rep);
	cmp_candidates(cu);
	cmp_targets(w, h);
	cmp_passes(out, cu, w, h, rep, model, layers, vdp1fb);
}
