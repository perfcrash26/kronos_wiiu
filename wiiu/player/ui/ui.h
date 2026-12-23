/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/* (from our pcsx_rearmed Wii U port, frontend/wiiu_common/ui)
 * Small menu UI for the Wii U frontends: an RGBA canvas drawn on the CPU and handed to the screen by ui_present
 * (the player's: the GX2 renderer's thread shows it), a proportional font (ui/font_roboto.h, Roboto, OFL), a list
 * menu with help lines, and button edges with auto-repeat. Nothing here knows about the emulator.
 * Kronos: the renderer cannot blend the canvas over a live game picture, so every canvas is opaque; a translucent
 * ui_clear colour is laid over the backdrop (ui_set_backdrop: the game's last picture, for the pause menu). */
#ifndef WIIU_UI_H
#define WIIU_UI_H
#include <stdint.h>

#define UI_W 854
#define UI_H 480

/* colours are 0xRRGGBBAA */
#define UI_BG		0x101820e0u	/* panel */
#define UI_DIM		0x000000a8u	/* over the game picture */
#define UI_TEXT		0xe8eef4ffu
#define UI_FAINT	0x8a98a8ffu
#define UI_ACCENT	0x4fb3ffffu
#define UI_SEL		0x2a5a8cffu
#define UI_WARN		0xffc857ffu

void ui_clear(uint32_t rgba);				/* the whole canvas: rgba over the backdrop (or black) */
void ui_rect(int x, int y, int w, int h, uint32_t rgba);	/* alpha "over" */
int ui_text(int x, int y, const char *s, uint32_t rgba, int big);	/* y = top of the line; returns width */
int ui_text_width(const char *s, int big);
int ui_text_fit(int x, int y, int maxw, const char *s, uint32_t rgba, int big);	/* cut with "..." */
int ui_line_h(int big);
/* lines drawn since the last ui_clear that ran past the canvas edge (off) or were cut with "..." by ui_text_fit (cut):
 * the screens' tests check them */
extern int ui_text_off, ui_text_cut;
/* an RGBA8 image (R, G, B, A bytes, w x h rows), alpha "over", clipped to the canvas */
void ui_image(int x, int y, int w, int h, const uint8_t *rgba);
/* a page: the panel, its accent line, the title (large) and a faint footer (or NULL), over black */
void ui_draw_page(const char *title, const char *footer);
void ui_show(void);					/* hand the canvas to the screen */
void ui_hide(void);					/* the game picture again */
/* the picture behind translucent ui_clear colours: RGBA8 rows (R, G, B, A bytes), w x h, scaled to fit at the shape of
 * shape_w x shape_h (0 x 0: w x h, the aspect kept); NULL: black */
void ui_set_backdrop(const uint8_t *rgba, unsigned w, unsigned h, unsigned shape_w, unsigned shape_h);
/* the frontend's: show an opaque UI_W x UI_H canvas (0xRRGGBBAA words), NULL: back to the game picture */
void ui_present(const uint32_t *rgba);

/* buttons (any controller, mapped by the caller) */
enum {
	UI_B_UP = 1 << 0, UI_B_DOWN = 1 << 1, UI_B_LEFT = 1 << 2, UI_B_RIGHT = 1 << 3,
	UI_B_A = 1 << 4, UI_B_B = 1 << 5, UI_B_X = 1 << 6, UI_B_Y = 1 << 7,
	UI_B_L = 1 << 8, UI_B_R = 1 << 9, UI_B_ZL = 1 << 10, UI_B_ZR = 1 << 11,
	UI_B_PLUS = 1 << 12, UI_B_MINUS = 1 << 13, UI_B_HOME = 1 << 14,
};
/* held buttons in, newly pressed out; held directions and L/R repeat (after 0.4 s, every 0.08 s at 60 calls/s).
 * ui_input_reset: the next call sees everything held as already pressed (no stray press when a menu opens). */
uint32_t ui_input(uint32_t held);
void ui_input_reset(uint32_t held);

/* list menu */
enum { UI_ITEM_ACTION, UI_ITEM_CHOICE, UI_ITEM_PAGE, UI_ITEM_INFO };
typedef struct {
	const char *label;
	char value[80];		/* shown on the right (choices: the current value) */
	const char *help;	/* one or two lines under the list for the selected item */
	int kind, id, disabled;
} ui_item;
typedef struct {
	const char *title, *subtitle, *footer;
	const char *title_note;	/* small faint text right of the title (the launcher: release and commit), or NULL */
	ui_item *items;
	int n, sel, top;
} ui_menu;
/* draws the menu as a panel (over a dimmed picture if dim), returns nothing; ui_show() puts it up */
void ui_draw_menu(ui_menu *m, int dim);
/* moves the selection for UP/DOWN/L/R, skipping disabled items; returns the buttons it didn't use */
uint32_t ui_menu_nav(ui_menu *m, uint32_t pressed);
#define UI_MIDDOT 0xb7	/* in a string: a centred dot between two spaces (the font is ASCII) */
#endif
