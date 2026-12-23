/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/* Small menu UI for the Wii U frontends, see ui.h. From our pcsx_rearmed Wii U port (frontend/wiiu_common/ui). */
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "font_roboto.h"

static uint32_t canvas[UI_W * UI_H] __attribute__((aligned(64)));
static uint32_t backdrop[UI_W * UI_H] __attribute__((aligned(64)));
static int have_backdrop;
int ui_text_off, ui_text_cut;

/* src over dst, both 0xRRGGBBAA, coverage c (0-255) on top of src's alpha */
static inline uint32_t over(uint32_t dst, uint32_t src, unsigned c)
{
	unsigned a = ((src & 0xff) * c + 127) / 255, ia = 255 - a, r, g, b, da;
	if (!a)
		return dst;
	r = ((src >> 24) * a + (dst >> 24) * ia) / 255;
	g = (((src >> 16) & 0xff) * a + ((dst >> 16) & 0xff) * ia) / 255;
	b = (((src >> 8) & 0xff) * a + ((dst >> 8) & 0xff) * ia) / 255;
	da = a + (dst & 0xff) * ia / 255;
	return r << 24 | g << 16 | b << 8 | da;
}

void ui_set_backdrop(const uint8_t *rgba, unsigned w, unsigned h, unsigned shape_w, unsigned shape_h)
{
	unsigned x, y, dw, dh, x0, y0;
	have_backdrop = 0;
	if (!rgba || !w || !h)
		return;
	if (!shape_w || !shape_h) {
		shape_w = w;
		shape_h = h;
	}
	/* fit at the shape (nearest), the rest black */
	dw = UI_W;
	dh = UI_W * shape_h / shape_w;
	if (dh > UI_H) {
		dh = UI_H;
		dw = UI_H * shape_w / shape_h;
	}
	x0 = (UI_W - dw) / 2;
	y0 = (UI_H - dh) / 2;
	for (y = 0; y < UI_H; y++)
		for (x = 0; x < UI_W; x++) {
			uint32_t v = 0x000000ffu;
			if (x >= x0 && x < x0 + dw && y >= y0 && y < y0 + dh) {
				const uint8_t *p = rgba + ((size_t)((y - y0) * h / dh) * w + (x - x0) * w / dw) * 4;
				v = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | 0xffu;
			}
			backdrop[y * UI_W + x] = v;
		}
	have_backdrop = 1;
}

void ui_clear(uint32_t rgba)
{
	int i;
	ui_text_off = ui_text_cut = 0;
	if ((rgba & 0xff) == 0xff)
		for (i = 0; i < UI_W * UI_H; i++)
			canvas[i] = rgba;
	else
		for (i = 0; i < UI_W * UI_H; i++)
			canvas[i] = over(have_backdrop ? backdrop[i] : 0x000000ffu, rgba, 255);
}

void ui_rect(int x, int y, int w, int h, uint32_t rgba)
{
	int i, j;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > UI_W) w = UI_W - x;
	if (y + h > UI_H) h = UI_H - y;
	for (j = 0; j < h; j++)
		for (i = 0; i < w; i++)
			canvas[(y + j) * UI_W + x + i] = over(canvas[(y + j) * UI_W + x + i], rgba, 255);
}

void ui_image(int x, int y, int w, int h, const uint8_t *rgba)
{
	int i, j;
	for (j = 0; j < h; j++) {
		if (y + j < 0 || y + j >= UI_H)
			continue;
		for (i = 0; i < w; i++) {
			const uint8_t *p = rgba + ((size_t)j * w + i) * 4;
			if (x + i >= 0 && x + i < UI_W)
				canvas[(y + j) * UI_W + x + i] = over(canvas[(y + j) * UI_W + x + i],
					(uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3], 255);
		}
	}
}

static const ui_font *fnt(int big)
{
	return big ? &font1 : &font0;
}

int ui_line_h(int big)
{
	return fnt(big)->line;
}

int ui_text_width(const char *s, int big)
{
	const ui_font *f = fnt(big);
	int w = 0;
	for (; *s; s++)	/* as glyph() draws it: other bytes (UTF-8 names) as '?' */
		if ((unsigned char)*s == UI_MIDDOT)
			w += f->glyphs['.' - 32].advance + 2 * f->glyphs[0].advance;
		else
			w += f->glyphs[(*s >= 32 && *s < 127 ? *s : '?') - 32].advance;
	return w;
}

static int glyph(int x, int y, const ui_font *f, char ch, uint32_t rgba)
{
	const ui_glyph *g;
	int i, j;
	if (ch < 32 || ch >= 127)
		ch = '?';
	g = &f->glyphs[ch - 32];
	for (j = 0; j < g->h; j++) {
		int py = y + g->y + j;
		if (py < 0 || py >= UI_H)
			continue;
		for (i = 0; i < g->w; i++) {
			int px = x + g->x + i;
			unsigned c = f->alpha[g->offset + j * g->w + i];
			if (c && px >= 0 && px < UI_W)
				canvas[py * UI_W + px] = over(canvas[py * UI_W + px], rgba, c);
		}
	}
	return g->advance;
}

int ui_text(int x, int y, const char *s, uint32_t rgba, int big)
{
	const ui_font *f = fnt(big);
	int x0 = x;
	for (; *s; s++)
		if ((unsigned char)*s == UI_MIDDOT) {	/* a raised full stop between two spaces */
			x += f->glyphs[0].advance;
			x += glyph(x, y - f->line / 4, f, '.', rgba);
			x += f->glyphs[0].advance;
		} else
			x += glyph(x, y, f, *s, rgba);
	if (x0 < 0 || x > UI_W || y < 0 || y + f->line > UI_H)
		ui_text_off++;
	return x - x0;
}

int ui_text_fit(int x, int y, int maxw, const char *s, uint32_t rgba, int big)
{
	const ui_font *f = fnt(big);
	int x0 = x, dots = 3 * f->glyphs['.' - 32].advance;
	if (ui_text_width(s, big) <= maxw)
		return ui_text(x, y, s, rgba, big);
	ui_text_cut++;
	for (; *s && x - x0 + f->glyphs[(*s >= 32 && *s < 127 ? *s : '?') - 32].advance + dots <= maxw; s++)
		x += glyph(x, y, f, *s, rgba);
	x += ui_text(x, y, "...", rgba, big);
	return x - x0;
}

void ui_show(void)
{
	ui_present(canvas);
}

void ui_hide(void)
{
	ui_present(NULL);
}

/* ---- input ---- */
static uint32_t in_prev;
static int in_repeat;
#define UI_REPEATING (UI_B_UP | UI_B_DOWN | UI_B_LEFT | UI_B_RIGHT | UI_B_L | UI_B_R)

uint32_t ui_input(uint32_t held)
{
	uint32_t pressed = held & ~in_prev, rep = held & UI_REPEATING;
	if (rep && rep == (in_prev & UI_REPEATING)) {
		if (++in_repeat > 24 && in_repeat % 5 == 0)
			pressed |= rep;
	} else
		in_repeat = 0;
	in_prev = held;
	return pressed;
}

void ui_input_reset(uint32_t held)
{
	in_prev = held;
	in_repeat = 0;
}

/* ---- list menu ---- */
#define PANEL_X 40
#define PANEL_Y 24
#define PANEL_W (UI_W - 2 * PANEL_X)
#define PANEL_H (UI_H - 2 * PANEL_Y)
#define LIST_Y (PANEL_Y + 84)
#define ROW_H 30
#define HELP_H 56
#define ROWS ((PANEL_H - (LIST_Y - PANEL_Y) - HELP_H - 30) / ROW_H)

static int selectable(const ui_menu *m, int i)
{
	return i >= 0 && i < m->n && !m->items[i].disabled && m->items[i].kind != UI_ITEM_INFO;
}

uint32_t ui_menu_nav(ui_menu *m, uint32_t pressed)
{
	int step = 0, i, k;
	if (pressed & UI_B_DOWN)
		step = 1;
	else if (pressed & UI_B_UP)
		step = -1;
	if (step) {
		for (k = 0, i = m->sel; k < m->n; k++) {
			i = (i + step + m->n) % m->n;
			if (selectable(m, i))
				break;
		}
		m->sel = i;
		pressed &= ~(UI_B_UP | UI_B_DOWN);
	}
	if (pressed & (UI_B_L | UI_B_R)) {	/* a page at a time */
		int to = m->sel + ((pressed & UI_B_R) ? ROWS : -ROWS);
		to = to < 0 ? 0 : to >= m->n ? m->n - 1 : to;
		while (!selectable(m, to) && to < m->n - 1)
			to++;
		while (!selectable(m, to) && to > 0)
			to--;
		m->sel = to;
		pressed &= ~(UI_B_L | UI_B_R);
	}
	if (!selectable(m, m->sel))	/* first selectable */
		for (i = 0; i < m->n; i++)
			if (selectable(m, i)) {
				m->sel = i;
				break;
			}
	if (m->sel < m->top)
		m->top = m->sel;
	if (m->sel >= m->top + ROWS)
		m->top = m->sel - ROWS + 1;
	return pressed;
}

/* help text: up to two lines, wrapped at spaces */
static void draw_help(int x, int y, int maxw, const char *s)
{
	char line[200];
	int lines = 0;
	while (*s && lines < 2) {
		int n = 0, cut = 0;
		while (s[n] && n < (int)sizeof(line) - 1) {
			line[n] = s[n];
			line[n + 1] = 0;
			if (ui_text_width(line, 0) > maxw)
				break;
			if (s[n] == ' ')
				cut = n;
			n++;
		}
		if (s[n] && cut)
			n = cut;
		memcpy(line, s, n);
		line[n] = 0;
		if (lines == 1 && s[n])
			ui_text_fit(x, y + lines * 24, maxw, s, UI_FAINT, 0);
		else
			ui_text(x, y + lines * 24, line, UI_FAINT, 0);
		s += n;
		while (*s == ' ')
			s++;
		lines++;
	}
}

void ui_draw_menu(ui_menu *m, int dim)
{
	int i, y;
	ui_menu_nav(m, 0);	/* keeps sel/top valid */
	ui_clear(dim ? UI_DIM : 0x000000ffu);
	ui_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, UI_BG);
	ui_rect(PANEL_X, PANEL_Y, PANEL_W, 3, UI_ACCENT);
	ui_text_fit(PANEL_X + 20, PANEL_Y + 12, PANEL_W - 40, m->title ? m->title : "", UI_TEXT, 1);
	if (m->title_note && m->title) {
		const int tx = PANEL_X + 20 + ui_text_width(m->title, 1) + 16;
		ui_text_fit(tx, PANEL_Y + 12 + ui_line_h(1) - ui_line_h(0), PANEL_X + PANEL_W - 20 - tx, m->title_note, UI_FAINT, 0);
	}
	if (m->subtitle)
		ui_text_fit(PANEL_X + 22, PANEL_Y + 50, PANEL_W - 44, m->subtitle, UI_FAINT, 0);
	for (i = m->top, y = LIST_Y; i < m->n && i < m->top + ROWS; i++, y += ROW_H) {
		const ui_item *it = &m->items[i];
		uint32_t col = it->disabled ? UI_FAINT : it->kind == UI_ITEM_INFO ? UI_ACCENT : UI_TEXT;
		int vw = 0;
		if (i == m->sel && selectable(m, i))
			ui_rect(PANEL_X + 10, y - 2, PANEL_W - 20, ROW_H, UI_SEL);
		if (it->kind == UI_ITEM_CHOICE && it->value[0]) {
			char v[100];
			snprintf(v, sizeof(v), "< %s >", it->value);
			vw = ui_text_width(v, 0);
			if (vw > PANEL_W / 2)
				vw = PANEL_W / 2;
			ui_text_fit(PANEL_X + PANEL_W - 24 - vw, y + 2, vw, v, it->disabled ? UI_FAINT : UI_ACCENT, 0);
		} else if (it->value[0]) {
			vw = ui_text_width(it->value, 0);
			if (vw > PANEL_W / 2)
				vw = PANEL_W / 2;
			ui_text_fit(PANEL_X + PANEL_W - 24 - vw, y + 2, vw, it->value, UI_FAINT, 0);
		}
		ui_text_fit(PANEL_X + 24, y + 2, PANEL_W - 64 - vw, it->label, col, 0);
		if (it->kind == UI_ITEM_PAGE && !it->value[0])
			ui_text(PANEL_X + PANEL_W - 36, y + 2, ">", UI_FAINT, 0);
	}
	if (m->top > 0)
		ui_text(PANEL_X + PANEL_W - 40, LIST_Y - 26, "^", UI_FAINT, 0);
	if (m->top + ROWS < m->n)
		ui_text(PANEL_X + PANEL_W - 40, LIST_Y + ROWS * ROW_H - 6, "v", UI_FAINT, 0);
	ui_rect(PANEL_X + 10, PANEL_Y + PANEL_H - HELP_H - 34, PANEL_W - 20, 1, 0x8a98a860u);
	if (m->sel >= 0 && m->sel < m->n && m->items[m->sel].help)
		draw_help(PANEL_X + 24, PANEL_Y + PANEL_H - HELP_H - 26, PANEL_W - 48, m->items[m->sel].help);
	if (m->footer)
		ui_text_fit(PANEL_X + 24, PANEL_Y + PANEL_H - 28, PANEL_W - 48, m->footer, UI_FAINT, 0);
}

void ui_draw_page(const char *title, const char *footer)
{
	ui_clear(0x000000ffu);
	ui_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, UI_BG);
	ui_rect(PANEL_X, PANEL_Y, PANEL_W, 3, UI_ACCENT);
	ui_text_fit(PANEL_X + 20, PANEL_Y + 12, PANEL_W - 40, title, UI_TEXT, 1);
	if (footer)
		ui_text_fit(PANEL_X + 24, PANEL_Y + PANEL_H - 28, PANEL_W - 48, footer, UI_FAINT, 0);
}
