/*
	Copyright (c) 2023 ByteBit/xtreme8000

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "../../platform/input_owner.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "widget_osk.h"

/* Cell geometry in logical units. Grid cells are uniform; the function row
 * has per-key widths that sum to the same total. */
#define OSK_CELL_W 13
#define OSK_CELL_H 13
#define OSK_TOTAL_W (OSK_COLS * OSK_CELL_W)

/* '\0' cells are non-selectable blanks (design doc: the symbols page does
 * not fill every slot). */
static const char osk_pages[OSK_PAGES][OSK_ROWS][OSK_COLS] = {
	{
		{'1', '2', '3', '4', '5', '6', '7', '8', '9', '0'},
		{'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p'},
		{'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', '-'},
		{'z', 'x', 'c', 'v', 'b', 'n', 'm', '_', '.', '\''},
	},
	{
		{'1', '2', '3', '4', '5', '6', '7', '8', '9', '0'},
		{'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P'},
		{'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', '-'},
		{'Z', 'X', 'C', 'V', 'B', 'N', 'M', '_', '.', '\''},
	},
	{
		{'!', '@', '#', '$', '%', '^', '&', '*', '(', ')'},
		{'`', '~', '[', ']', '{', '}', '<', '>', '\\', '|'},
		{';', ':', '"', '/', '?', '=', '+', ',', 0, 0},
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	},
	/* OSK_PAGE_NUM -- the seed page (widget_osk.h). Digits and '-' only:
	 * exactly Java 6 Long.parseLong's alphabet [740c583 GuiCreateWorld
	 * .actionPerformed]. Deliberately sparse; the blank rows are skipped by
	 * osk_step_row and never drawn, so this renders as a compact keypad. */
	{
		{'1', '2', '3', '4', '5', '6', '7', '8', '9', '0'},
		{'-', 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
	},
};

enum osk_fn {
	OSK_FN_SHIFT = 0,
	OSK_FN_SYM,
	OSK_FN_SPACE,
	OSK_FN_BACK,
	OSK_FN_NEXT,
	OSK_FN_DONE,
};

static const struct {
	const char* label;
	int width; /* logical units; must sum to OSK_TOTAL_W */
} osk_fn_keys[OSK_FN_KEYS] = {
	[OSK_FN_SHIFT] = {"Shift", 26}, [OSK_FN_SYM] = {"Sym", 20},
	[OSK_FN_SPACE] = {"Space", 34}, [OSK_FN_BACK] = {"<-", 16},
	[OSK_FN_NEXT] = {"Next", 20},   [OSK_FN_DONE] = {"OK", 14},
};

static bool osk_cell_selectable(const struct osk_state* o, int row, int col);
static void osk_step_col(struct osk_state* o, int dir);

void osk_reset_page(struct osk_state* o, char* buf, size_t buf_cap,
					int beta_max, int page) {
	assert(o && buf && buf_cap > 0 && beta_max >= 0);
	assert(page >= 0 && page < OSK_PAGES);
	o->buf = buf;
	o->buf_cap = buf_cap;
	o->beta_max = beta_max;
	o->page = page;
	o->row = 1;
	o->col = 0;
	o->rest = (struct osk_pointer_rest) {false, -1}; /* UI card 03 r2 */
	o->inline_actions = OSK_INLINE_OFF;
	/* Row 1 col 0 is a letter on the lower/upper pages but may be blank on a
	 * sparse page; park on the first selectable cell instead of leaving the
	 * cursor somewhere osk_activate would ignore. */
	if(!osk_cell_selectable(o, o->row, o->col))
		osk_step_col(o, 1);
}

void osk_reset(struct osk_state* o, char* buf, size_t buf_cap, int beta_max) {
	osk_reset_page(o, buf, buf_cap, beta_max, OSK_PAGE_LOWER);
}

/* UI card 03 r2: THE POINTER RULE's memory (widget_osk.h). */
int osk_pointer_rest_step(struct osk_pointer_rest* r, bool valid, int key) {
	assert(r);
	bool was = r->valid;
	int was_key = r->key;
	r->valid = valid;
	r->key = valid ? key : -1;
	if(!valid)
		return was ? OSK_REST_NONE : OSK_REST_DPAD; /* the loss frame: none */
	/* valid now: the return frame (was == false) and a key the pointer only
	 * just reached never type; only the same key as last frame does. */
	return was && key >= 0 && key == was_key ? key : OSK_REST_NONE;
}

enum osk_event osk_feed_char(struct osk_state* o, char c) {
	assert(o && o->buf);
	size_t len = strlen(o->buf);

	/* [740c583 GuiTextField.textboxKeyTyped]: backspace (keycode 14 there)
	 * removes the LAST char only -- Beta text fields are append-only, no
	 * cursor movement. */
	if(c == '\b') {
		if(len == 0)
			return OSK_EV_NONE;
		o->buf[len - 1] = 0;
		return OSK_EV_CHANGED;
	}

	/* '\t' -> selectNextField, '\r' -> confirm [740c583 GuiTextField
	 * .textboxKeyTyped / GuiCreateWorld.keyTyped], ESC -> close [740c583
	 * GuiScreen.keyTyped key 1]. The embedder acts. */
	if(c == '\t')
		return OSK_EV_NEXT;
	if(c == '\r' || c == '\n')
		return OSK_EV_DONE;
	if(c == 27)
		return OSK_EV_CANCEL;

	/* Beta's filter is membership in font.txt's printable set; ours is
	 * printable ASCII (the pack font's coverage). */
	if(c < 32 || c > 126)
		return OSK_EV_NONE;

	if(len + 1 >= o->buf_cap)
		return OSK_EV_NONE;

	/* The Beta max rule: `length < max || max == 0`
	 * [740c583 GuiTextField.textboxKeyTyped]. */
	if(o->beta_max > 0 && (int)len >= o->beta_max)
		return OSK_EV_NONE;

	o->buf[len] = c;
	o->buf[len + 1] = 0;
	return OSK_EV_CHANGED;
}

static bool osk_cell_selectable(const struct osk_state* o, int row, int col) {
	if(row == OSK_ROWS)
		return col >= 0 && col < OSK_FN_KEYS;
	return row >= 0 && row < OSK_ROWS && col >= 0 && col < OSK_COLS
		&& osk_pages[o->page][row][col] != 0;
}

/* Function-row x extent (logical units, relative to the widget origin). */
static void osk_fn_extent(int idx, int* x0, int* w) {
	int x = 0;
	for(int k = 0; k < idx; k++)
		x += osk_fn_keys[k].width;
	*x0 = x;
	*w = osk_fn_keys[idx].width;
}

/* Step left/right along the current row, skipping blanks, wrapping. A row
 * with no selectable cell cannot be current (page 2 row 3 is all blanks --
 * vertical movement skips it below). */
static void osk_step_col(struct osk_state* o, int dir) {
	int cols = (o->row == OSK_ROWS) ? OSK_FN_KEYS : OSK_COLS;
	int c = o->col;
	for(int k = 0; k < cols; k++) {
		c = (c + dir + cols) % cols;
		if(osk_cell_selectable(o, o->row, c)) {
			o->col = c;
			return;
		}
	}
}

/* Step up/down, mapping the column proportionally between the 10-wide grid
 * and the 6-wide function row, then snapping to the nearest selectable
 * cell in the new row (skipping fully-blank rows). */
static void osk_step_row(struct osk_state* o, int dir) {
	int rows_total = OSK_ROWS + 1;
	int r = o->row;
	for(int tries = 0; tries < rows_total; tries++) {
		r = (r + dir + rows_total) % rows_total;
		int cols = (r == OSK_ROWS) ? OSK_FN_KEYS : OSK_COLS;
		int old_cols = (o->row == OSK_ROWS) ? OSK_FN_KEYS : OSK_COLS;
		int c = o->col * cols / old_cols;
		if(c >= cols)
			c = cols - 1;
		/* nearest selectable in row r */
		for(int off = 0; off < cols; off++) {
			int cl = c - off;
			int cr = c + off;
			if(cl >= 0 && osk_cell_selectable(o, r, cl) == true) {
				o->row = r, o->col = cl;
				return;
			}
			if(cr < cols && osk_cell_selectable(o, r, cr)) {
				o->row = r, o->col = cr;
				return;
			}
		}
		/* row entirely blank: keep walking */
	}
}

static enum osk_event osk_activate(struct osk_state* o) {
	if(o->row < OSK_ROWS) {
		char c = osk_pages[o->page][o->row][o->col];
		return c ? osk_feed_char(o, c) : OSK_EV_NONE;
	}

	switch(o->col) {
		case OSK_FN_SHIFT:
			o->page = (o->page == 1) ? 0 : 1;
			return OSK_EV_NONE;
		case OSK_FN_SYM:
			o->page = (o->page == 2) ? 0 : 2;
			/* the symbols page has blank cells; make sure the cursor is
			 * still on a selectable one next time it enters the grid */
			return OSK_EV_NONE;
		case OSK_FN_SPACE: return osk_feed_char(o, ' ');
		case OSK_FN_BACK: return osk_feed_char(o, '\b');
		case OSK_FN_NEXT: return osk_feed_char(o, '\t');
		case OSK_FN_DONE: return osk_feed_char(o, '\r');
		default: return OSK_EV_NONE;
	}
}

enum osk_event osk_update_scaled(struct osk_state* o, int ox, int oy, int scale,
								 bool ptr, float px, float py,
								 bool allow_click) {
	assert(o && o->buf);
	int s = scale > 0 ? scale : 1;
	enum osk_event ev = OSK_EV_NONE;

	/* PC physical keyboard: the faithful Beta input path, same mutator. */
	char qc;
	while(input_text_poll(&qc)) {
		enum osk_event fe = osk_feed_char(o, qc);
		if(fe != OSK_EV_NONE)
			ev = fe; /* the LAST meaningful event of the frame wins */
	}

	/* Pointer hover overrides the d-pad cell (screen_sign precedence). */
	if(ptr) {
		float lx = (px - (float)ox) / (float)s;
		float ly = (py - (float)oy) / (float)s;
		if(lx >= 0 && lx < OSK_TOTAL_W && ly >= 0
		   && ly < (OSK_ROWS + 1) * OSK_CELL_H) {
			int r = (int)(ly / OSK_CELL_H);
			if(r < OSK_ROWS) {
				int c = (int)(lx / OSK_CELL_W);
				if(osk_cell_selectable(o, r, c))
					o->row = r, o->col = c;
			} else {
				int x = 0;
				for(int k = 0; k < OSK_FN_KEYS; k++) {
					if(lx >= x && lx < x + osk_fn_keys[k].width) {
						o->row = OSK_ROWS, o->col = k;
						break;
					}
					x += osk_fn_keys[k].width;
				}
			}
		}
	}

	/* While a REAL keyboard owns the screen (PC), the letter-aliased d-pad
	 * IB actions are suppressed -- typing 'w' must not move the cell
	 * cursor (input.h: a focused Beta text screen owns the whole
	 * keyboard). Mouse clicks (IB_GUI_CLICK/_ALT ride the 1000+ mouse
	 * codes on PC) stay live. */
	bool typing = input_text_active();
	if(!typing) {
		if(input_pressed(IB_GUI_LEFT))
			osk_step_col(o, -1);
		if(input_pressed(IB_GUI_RIGHT))
			osk_step_col(o, 1);
		if(input_pressed(IB_GUI_UP))
			osk_step_row(o, -1);
		if(input_pressed(IB_GUI_DOWN))
			osk_step_row(o, 1);
	}

	/* After a page switch the cursor may sit on a blank symbol cell. */
	if(!osk_cell_selectable(o, o->row, o->col))
		osk_step_col(o, 1);

	if(allow_click && input_pressed(IB_GUI_CLICK)) {
		enum osk_event ae = osk_activate(o);
		if(ae != OSK_EV_NONE)
			ev = ae;
	}

	/* Backspace accelerator from anywhere on the widget. */
	if(input_pressed(IB_GUI_CLICK_ALT)) {
		enum osk_event be = osk_feed_char(o, '\b');
		if(be != OSK_EV_NONE)
			ev = be;
	}

	return ev;
}

enum osk_event osk_update(struct osk_state* o, int ox, int oy, bool ptr,
						  float px, float py, bool allow_click) {
	return osk_update_scaled(o, ox, oy, GFX_GUI_SCALE, ptr, px, py,
							 allow_click);
}

/* One bordered cell in the GuiTextField palette [740c583 GuiTextField
 * .drawTextBox]: 0xA0A0A0 border, black fill; selected = white border,
 * hover-yellow label (the GuiButton hover color). */
static void osk_draw_cell(int x, int y, int w, int h, int s, const char* label,
						  bool selected, bool page_lit) {
	gfx_texture(false);
	if(selected)
		gutil_texquad_col(x - s, y - s, 0, 0, 0, 0, w + 2 * s, h + 2 * s, 0xFF,
						  0xFF, 0xFF, 255);
	else
		gutil_texquad_col(x - s, y - s, 0, 0, 0, 0, w + 2 * s, h + 2 * s, 0xA0,
						  0xA0, 0xA0, 255);
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, 0, 0, 0, 255);
	gfx_texture(true);

	int tw = gutil_font_width(label, 8 * s);
	uint8_t cr = 0xE0, cg = 0xE0, cb = 0xE0;
	if(selected)
		cr = 0xFF, cg = 0xFF, cb = 0xE0;
	else if(page_lit)
		cr = 0xFF, cg = 0xFF, cb = 0x00;
	gutil_text_rgb(x + (w - tw) / 2, y + (h - 8 * s) / 2, label, 8 * s, false,
				   cr, cg, cb);
}

void osk_render_scaled(const struct osk_state* o, int ox, int oy, int scale) {
	assert(o);
	int s = scale > 0 ? scale : 1;

	for(int r = 0; r < OSK_ROWS; r++) {
		for(int c = 0; c < OSK_COLS; c++) {
			char ch = osk_pages[o->page][r][c];
			if(!ch)
				continue;
			char label[2] = {ch, 0};
			osk_draw_cell(ox + c * OSK_CELL_W * s, oy + r * OSK_CELL_H * s,
						  OSK_CELL_W * s - 2 * s, OSK_CELL_H * s - 2 * s, s,
						  label, o->row == r && o->col == c, false);
		}
	}

	for(int k = 0; k < OSK_FN_KEYS; k++) {
		int fx, fw;
		osk_fn_extent(k, &fx, &fw);
		bool lit = (k == OSK_FN_SHIFT && o->page == 1)
			|| (k == OSK_FN_SYM && o->page == 2);
		osk_draw_cell(ox + fx * s, oy + OSK_ROWS * OSK_CELL_H * s,
					  fw * s - 2 * s, OSK_CELL_H * s - 2 * s, s,
					  osk_fn_keys[k].label, o->row == OSK_ROWS && o->col == k,
					  lit);
	}
}

void osk_render(const struct osk_state* o, int ox, int oy) {
	osk_render_scaled(o, ox, oy, GFX_GUI_SCALE);
}

int osk_width(void) {
	return OSK_TOTAL_W;
}

int osk_height(void) {
	return (OSK_ROWS + 1) * OSK_CELL_H;
}

char osk_page_char(int page, int row, int col) {
	if(page < 0 || page >= OSK_PAGES || row < 0 || row >= OSK_ROWS || col < 0
	   || col >= OSK_COLS)
		return 0;
	return osk_pages[page][row][col];
}

/* ---- UI card 03: the ONE keyboard geometry (widget_osk.h) ---------------- */
#define KB_COMPACT_SIDE_NUM 31 /* side column = w * 31 / 273 (62 of 546, Fable) */
#define KB_COMPACT_SIDE_DEN 273
static bool kb_compact(int size) {
	return size == OSK_KB_COMPACT;
}
static int kb_key_h(int size) {
	return size == OSK_KB_COMPACT ? OSK_KB_COMPACT_KEY_H
		: size == OSK_KB_FULL20 ? OSK_KB20_KEY_H : OSK_KB_FULL_KEY_H;
}
int osk_kb_height(int size) {
	if(size == OSK_KB_FULL20) /* tabs, 3 character rows, the utility row */
		return OSK_KB20_UTIL_DY + OSK_KB20_UTIL_H;
	/* full: tabs + 3 character rows + utility; compact: 3 rows + utility. */
	int rows = kb_compact(size) ? 4 : 5;
	return rows * kb_key_h(size) + (rows - 1) * OSK_KB_GAP;
}
static int kb_side_w(const struct osk_kb_frame* f) {
	return f->w * KB_COMPACT_SIDE_NUM / KB_COMPACT_SIDE_DEN;
}
void osk_kb_grid_box(const struct osk_kb_frame* f, int* gx, int* gw) {
	if(kb_compact(f->size)) {
		*gx = f->x;
		*gw = f->w - kb_side_w(f) - OSK_KB_GAP;
		return;
	}
	if(f->size == OSK_KB_FULL20) {
		*gw = OSK_KB20_GRID_W;
		*gx = f->x + (f->w - *gw) / 2;
		return;
	}
	*gw = f->w < OSK_KB_FULL_GRID_W ? f->w : OSK_KB_FULL_GRID_W;
	*gx = f->x + (f->w - *gw) / 2;
}
/* Top of band row `band` (0..2 characters, 3 utility); full puts the tab row
 * above the characters. */
static int kb_band_y(const struct osk_kb_frame* f, int band) {
	if(f->size == OSK_KB_FULL20)
		return f->y + (band < 3 ? OSK_KB20_ROWS_DY + band * OSK_KB20_ROW_STEP
								: OSK_KB20_UTIL_DY);
	int pitch = kb_key_h(f->size) + OSK_KB_GAP;
	return f->y + (kb_compact(f->size) ? band : band + 1) * pitch;
}
static void kb_col_edges(const struct osk_kb_frame* f, int c0, int c1,
						 int* left, int* right) {
	int gx, gw;
	osk_kb_grid_box(f, &gx, &gw);
	if(f->size == OSK_KB_FULL20) { /* fixed 50-px keys, 3 apart */
		int pitch = OSK_KB20_KEY_W + OSK_KB20_KEY_GAP;
		*left = gx + c0 * pitch;
		*right = gx + c1 * pitch + OSK_KB20_KEY_W;
		return;
	}
	int span = gw - (OSK_KB_COLUMNS - 1) * OSK_KB_GAP;
	*left = gx + OSK_KB_GAP * c0 + span * c0 / OSK_KB_COLUMNS;
	*right = gx + OSK_KB_GAP * c1 + span * (c1 + 1) / OSK_KB_COLUMNS;
}
bool osk_kb_span_bounds(const struct osk_kb_frame* f, int band, int c0, int c1,
						struct gutil_button_bounds* out) {
	if(!f || !out || band < 0 || band > 3 || c0 < 0 || c1 < c0
	   || c1 >= OSK_KB_COLUMNS)
		return false;
	int l, r;
	kb_col_edges(f, c0, c1, &l, &r);
	*out = (struct gutil_button_bounds) {l, kb_band_y(f, band), r - l,
		f->size == OSK_KB_FULL20 && band == 3 ? OSK_KB20_UTIL_H
											  : kb_key_h(f->size)};
	return true;
}
bool osk_kb_tab_bounds(const struct osk_kb_frame* f, int k,
					   struct gutil_button_bounds* out) {
	if(!f || !out || k < 0 || k >= OSK_KB_TABS_MAX)
		return false;
	if(kb_compact(f->size)) {
		int side = kb_side_w(f);
		*out = (struct gutil_button_bounds) {f->x + f->w - side,
											 kb_band_y(f, k), side,
											 kb_key_h(f->size)};
		return true;
	}
	if(f->size == OSK_KB_FULL20) {
		int gx, gw;
		osk_kb_grid_box(f, &gx, &gw);
		*out = (struct gutil_button_bounds) {gx + k * OSK_KB20_TAB_PITCH, f->y,
			OSK_KB20_TAB_W, OSK_KB20_TAB_H};
		return true;
	}
	int l, r;
	kb_col_edges(f, 2 * k, 2 * k + 1, &l, &r);
	*out = (struct gutil_button_bounds) {l, f->y, r - l, OSK_KB_FULL_KEY_H};
	return true;
}
bool osk_kb_action_bounds(const struct osk_kb_frame* f, int side,
						  struct gutil_button_bounds* out) {
	if(!f || !out || f->size != OSK_KB_FULL || side < 0 || side > 1)
		return false;
	int l, r;
	kb_col_edges(f, side ? 5 : 0, side ? 9 : 4, &l, &r);
	*out = (struct gutil_button_bounds) {
		l, f->y + osk_kb_height(OSK_KB_FULL) + OSK_KB_ACTION_GAP, r - l,
		OSK_KB_ACTION_H};
	return true;
}
/* UI card 03 r2: the in-world utility row with its inline action cells
 * (widget_osk.h). Column spans per OSK_KB_CELL_*: with the case key (full
 * chat) 0 | 1-3 | 4-5 | 6-7 | 8-9, without 0-2 | 3-5 | 6-7 | 8-9. */
bool osk_kb_inline_bounds(const struct osk_kb_frame* f, bool with_case,
						  int cell, struct gutil_button_bounds* out) {
	static const int cc0[OSK_KB_CELL_COUNT] = {0, 1, 4, 6, 8};
	static const int cc1[OSK_KB_CELL_COUNT] = {0, 3, 5, 7, 9};
	static const int nc0[OSK_KB_CELL_COUNT] = {-1, 0, 3, 6, 8};
	static const int nc1[OSK_KB_CELL_COUNT] = {-1, 2, 5, 7, 9};
	if(!f || !out || cell < 0 || cell >= OSK_KB_CELL_COUNT)
		return false;
	if(f->size == OSK_KB_FULL20) {
		/* r20: sized by the words (widget_osk.h). Space takes what is left,
		 * and the case key's place too when there is none. */
		if(cell == OSK_KB_CELL_CASE && !with_case)
			return false;
		int gx, gw, g = OSK_KB20_KEY_GAP;
		osk_kb_grid_box(f, &gx, &gw);
		int w[OSK_KB_CELL_COUNT] = {with_case ? OSK_KB20_CASE_W : 0, 0,
			OSK_KB20_BACK_W, OSK_KB20_ACCEPT_W, OSK_KB20_CANCEL_W};
		w[OSK_KB_CELL_SPACE] = gw - w[0] - w[2] - w[3] - w[4]
			- g * (with_case ? 4 : 3);
		int x = gx;
		for(int k = with_case ? 0 : 1; k < cell; k++)
			x += w[k] + g;
		*out = (struct gutil_button_bounds) {x, f->y + OSK_KB20_UTIL_DY,
			w[cell], OSK_KB20_UTIL_H};
		return true;
	}
	bool c = with_case && f->size == OSK_KB_FULL;
	int c0 = c ? cc0[cell] : nc0[cell], c1 = c ? cc1[cell] : nc1[cell];
	return c0 >= 0 && osk_kb_span_bounds(f, 3, c0, c1, out);
}
const char* osk_kb_inline_label(int kind, int cell) {
	switch(cell) {
		case OSK_KB_CELL_SPACE: return "Space";
		case OSK_KB_CELL_BACK: return "Backspace";
		case OSK_KB_CELL_ACCEPT: return kind == OSK_INLINE_CHAT ? "Send" : "Done";
		case OSK_KB_CELL_CANCEL: return "Cancel";
		default: return "";
	}
}

static const char* const sign_chars[OSK_PAGES]={
 [OSK_PAGE_LOWER]="qwertyuiopasdfghjkl;zxcvbnm,./",
 [OSK_PAGE_UPPER]="QWERTYUIOPASDFGHJKL;ZXCVBNM,./",
 [OSK_PAGE_SYMBOLS]="\"#$%&'*<=>@[\\]^_`{|}~",
 [OSK_PAGE_NUM]="1234567890.,!?-+/:;()",
};
static const int sign_modes[]={OSK_PAGE_UPPER,OSK_PAGE_LOWER,OSK_PAGE_NUM,OSK_PAGE_SYMBOLS};
static const char* const sign_mode_labels[]={"ABC","abc","123","#+="};
static bool sign_letters(int page){return page==OSK_PAGE_LOWER||page==OSK_PAGE_UPPER;}
static int sign_row_count(const struct osk_state* o,int row){
 if(row==0)return o->kb20?3:4; /* r20: Letters | Numbers | Symbols */
 if(row==4)return o->inline_actions?(o->kb20?5:4):2; /* r2: + Done/Send | Cancel inline; r20: + case (col 4) */
 int n=(int)strlen(sign_chars[o->page])-(row-1)*10;
 return n<=0?0:n<10?n:10;
}
void osk_sign_reset(struct osk_state* o,char* buf,size_t cap,int beta_max){
 assert(o&&buf&&cap);o->buf=buf;o->buf_cap=cap;o->beta_max=beta_max;
 o->page=OSK_PAGE_UPPER;o->row=1;o->col=0;
 o->rest=(struct osk_pointer_rest){false,-1};o->inline_actions=OSK_INLINE_OFF; /* UI card 03 r2 */
 o->kb20=0; /* DESIGN-BUILD 11-22 wave 2 */
}
/* r20: can the highlight rest here? The case key only on Letters. */
static bool sign_selectable(const struct osk_state* o,int row,int col){
 if(row<0||row>4||col<0||col>=sign_row_count(o,row))return false;
 return !(o->kb20&&row==4&&col==4&&!sign_letters(o->page));
}
int osk_sign_row_count_for(const struct osk_state* o,int row){return o&&row>=0&&row<=4?sign_row_count(o,row):0;}
bool osk_sign_key_enabled_for(const struct osk_state* o,int row,int col){return o&&sign_selectable(o,row,col);}
int osk_sign20_tab(const struct osk_state* o){return o?osk_chat_tab_of_page(o->page):0;}
static int sign20_page(const struct osk_state* o,int tab){
 return tab==1?OSK_PAGE_NUM:tab==2?OSK_PAGE_SYMBOLS:(o->kb20&OSK_SIGN20_UPPER)?OSK_PAGE_UPPER:OSK_PAGE_LOWER;
}
void osk_sign20_set(struct osk_state* o,bool on){
 assert(o);
 if(on==(o->kb20!=0))return;
 if(on){
  o->kb20=OSK_SIGN20_ON|(o->page==OSK_PAGE_LOWER?0:OSK_SIGN20_UPPER);
  if(o->row==0)o->col=osk_chat_tab_of_page(o->page);
 } else {
  o->kb20=0;
  if(o->row==0)o->col=osk_sign_keyset_of_page(o->page);
  else if(o->row==4&&o->col>=sign_row_count(o,4))o->col=0;
 }
}
char osk_sign_page_char(int page,int row,int col){
 if(page<0||page>=OSK_PAGES||row<1||row>3||col<0||col>=10)return 0;
 size_t at=(size_t)(row-1)*10+col;
 return at<strlen(sign_chars[page])?sign_chars[page][at]:0;
}
/* UI card 03: the shared keyboard (osk_kb_*). Row 0 = key-set tabs, 1..3 =
 * characters, 4 = the utility row (Space = columns 0..4, Backspace = 5..9;
 * r2 inline: Space | Backspace | Done/Send | Cancel, osk_kb_inline_bounds). */
static bool sign_bounds(int ox,int oy,int width,bool compact,bool inl,bool k20,int row,int col,struct gutil_button_bounds* out){
 if(!out||row<0||row>4)return false;
 k20=k20&&!compact; /* the r20 keyboard belongs to the FULL layout */
 int cols=row==0?(k20?3:4):row==4?(inl?(k20?5:4):2):10;if(col<0||col>=cols)return false;
 struct osk_kb_frame f={ox,oy,width,compact?OSK_KB_COMPACT:k20?OSK_KB_FULL20:OSK_KB_FULL};
 /* r20: the case key (col 4) is the row's first cell, then the inline four */
 if(row==4&&inl&&k20)return osk_kb_inline_bounds(&f,true,col==4?OSK_KB_CELL_CASE:OSK_KB_CELL_SPACE+col,out);
 if(row==0)return osk_kb_tab_bounds(&f,col,out);
 if(row==4&&inl)return osk_kb_inline_bounds(&f,false,OSK_KB_CELL_SPACE+col,out);
 if(row==4)return osk_kb_span_bounds(&f,3,col?5:0,col?9:4,out);
 return osk_kb_span_bounds(&f,row-1,col,col,out);
}
bool osk_sign_key_bounds(int ox,int oy,int width,bool compact,int row,int col,struct gutil_button_bounds* out){
 return sign_bounds(ox,oy,width,compact,false,false,row,col,out);
}
bool osk_sign_key_bounds_for(const struct osk_state* o,int ox,int oy,int width,bool compact,int row,int col,struct gutil_button_bounds* out){
 return o&&sign_bounds(ox,oy,width,compact,o->inline_actions!=OSK_INLINE_OFF,o->kb20!=0,row,col,out);
}
static void sign_step_col(struct osk_state* o,int dir){int n=sign_row_count(o,o->row);if(n)o->col=(o->col+dir+n)%n;}
/* Compact (side column): the nearest key in the pressed direction, from the
 * drawn rectangles (front_move's rule: vertical = nearest row, then nearest
 * centre; horizontal = same row only). Edges stop. Geometry is translation-
 * invariant, so a frame at the origin decides for every pane. */
static void sign_step_geom(struct osk_state* o,int width,bool compact,int dx,int dy){
 struct gutil_button_bounds here;
 if(!osk_sign_key_bounds_for(o,0,0,width,compact,o->row,o->col,&here))return;
 int best_r=-1,best_c=-1;long score=0x7FFFFFFFL;
 for(int row=0;row<5;row++)for(int col=0;col<sign_row_count(o,row);col++){
  struct gutil_button_bounds r;
  if((row==o->row&&col==o->col)||!sign_selectable(o,row,col)||!osk_sign_key_bounds_for(o,0,0,width,compact,row,col,&r))continue;
  int vx=(r.x*2+r.width)-(here.x*2+here.width),vy=r.y-here.y;
  if((dx&&(vy||vx*dx<=0))||(dy&&vy*dy<=0))continue;
  long cost=dy?(long)abs(vy)*2048+abs(vx):abs(vx);
  if(cost<score){score=cost;best_r=row;best_c=col;}
 }
 if(best_r>=0){o->row=best_r;o->col=best_c;}
}
int osk_sign_keyset_of_page(int page){
 for(int k=0;k<4;k++)if(sign_modes[k]==page)return k;
 return 0;
}
bool osk_sign_keyset_step(struct osk_state* o,int dir){
 assert(o);
 if(!dir)return false;
 if(o->kb20){ /* r20: Letters | Numbers | Symbols, Letters in its remembered case */
  int t=osk_chat_tab_of_page(o->page)+(dir<0?-1:1);
  if(t<0||t>2)return true;
  o->page=sign20_page(o,t);
  if(o->row==0)o->col=t;
  else {int n=sign_row_count(o,o->row);if(!n){o->row=4;o->col=0;}else if(o->col>=n)o->col=n-1;
   if(!sign_selectable(o,o->row,o->col))o->col=0;}
  return true;
 }
 int k=osk_sign_keyset_of_page(o->page)+(dir<0?-1:1);
 if(k<0||k>3)return true; /* consumed: one set per press, stops at the ends */
 o->page=sign_modes[k];
 if(o->row==0)o->col=k;
 else {int n=sign_row_count(o,o->row);if(!n){o->row=4;o->col=0;}else if(o->col>=n)o->col=n-1;}
 return true;
}
bool osk_sign_route_keyset(struct osk_state* o,int dir){
 assert(o);
 return o->row==0&&osk_sign_keyset_step(o,dir);
}
static void sign_step_row(struct osk_state* o,int dir){
 int old=sign_row_count(o,o->row),row=o->row;
 do row=(row+dir+5)%5;while(!sign_row_count(o,row));
 int n=sign_row_count(o,row);o->col=old?o->col*n/old:0;if(o->col>=n)o->col=n-1;o->row=row;
}
static enum osk_event sign_activate(struct osk_state* o){
 if(o->kb20&&o->row==0){o->page=sign20_page(o,o->col);return OSK_EV_NONE;}
 if(o->kb20&&o->row==4&&o->col==4){ /* the case key: Letters only */
  if(sign_letters(o->page)){o->kb20^=OSK_SIGN20_UPPER;o->page=sign20_page(o,0);}
  return OSK_EV_NONE;
 }
 if(o->row==0){o->page=sign_modes[o->col];return OSK_EV_NONE;}
 if(o->row==4&&o->col>=2)return o->col==2?OSK_EV_DONE:OSK_EV_CANCEL; /* r2 inline */
 if(o->row==4)return osk_feed_char(o,o->col?'\b':' ');
 char ch=osk_sign_page_char(o->page,o->row,o->col);return ch?osk_feed_char(o,ch):OSK_EV_NONE;
}
/* One sign / compact-chat keyboard frame. `ptr` = the pointer is on screen,
 * `owns` = it owns the highlight. ruled = THE POINTER RULE (widget_osk.h);
 * !ruled = the caller-routed path (osk_sign_update_owned, unchanged: a press
 * with the pointer on a key acts on that key at once). Both keep the memory. */
static enum osk_event sign_update(struct osk_state* o,int ox,int oy,int width,bool compact,bool ptr,bool owns,float px,float py,bool allow_click,bool* text_queued,const struct input_player_frame* owner,bool keyboard,bool ruled){
 assert(o&&o->buf);enum osk_event ev=OSK_EV_NONE;char ch;bool queued=false;
 while(keyboard&&input_text_poll(&ch)){queued=true;enum osk_event e=osk_feed_char(o,ch);if(e)ev=e;}
 if(text_queued)*text_queued=queued;
 int hover=-1;
 if(ptr)for(int row=0;row<5&&hover<0;row++)for(int col=0;col<sign_row_count(o,row);col++){
  struct gutil_button_bounds q;
  if(!sign_selectable(o,row,col)||!osk_sign_key_bounds_for(o,ox,oy,width,compact,row,col,&q))continue;
  if(gutil_button_hit(&q,px,py)){hover=row*16+col;break;}
 }
 if(owns&&hover>=0){o->row=hover/16;o->col=hover%16;}
 int rest=osk_pointer_rest_step(&o->rest,ptr,hover);
 bool typing=keyboard&&input_text_active(),nav=false;
 if(!typing){
  bool l=(owner ? owner->connected&&owner->pressed[IB_GUI_LEFT] : input_pressed(IB_GUI_LEFT));
  bool r=(owner ? owner->connected&&owner->pressed[IB_GUI_RIGHT] : input_pressed(IB_GUI_RIGHT));
  bool u=(owner ? owner->connected&&owner->pressed[IB_GUI_UP] : input_pressed(IB_GUI_UP));
  bool d=(owner ? owner->connected&&owner->pressed[IB_GUI_DOWN] : input_pressed(IB_GUI_DOWN));
  nav=l||r||u||d;
  if(compact||o->kb20){ /* r20 full: the same nearest-key rule, edges stop */
   if(l)sign_step_geom(o,width,compact,-1,0);
   if(r)sign_step_geom(o,width,compact,1,0);
   if(u)sign_step_geom(o,width,compact,0,-1);
   if(d)sign_step_geom(o,width,compact,0,1);
  } else {
   if(l)sign_step_col(o,-1);
   if(r)sign_step_col(o,1);
   if(u)sign_step_row(o,-1);
   if(d)sign_step_row(o,1);
  }
 }
 /* PC key characters are already delivered by the text queue. Mouse clicks
  * still activate visible keys, but the keyboard's bound Space must not. */
 /* B keeps its text-editor meaning even when focus is on another key. It has
  * priority over A so a combined controller report performs one deletion. */
 if(allow_click&&!queued&&(owner ? owner->connected&&owner->pressed[IB_GUI_CLICK_ALT] : input_pressed(IB_GUI_CLICK_ALT)))
  return osk_feed_char(o,'\b');
 bool a=allow_click&&!queued&&(owner ? owner->connected&&owner->pressed[IB_GUI_CLICK] : input_pressed(IB_GUI_CLICK));
 if(!ruled){
  if(a&&(!ptr||hover>=0)&&(!typing||ptr)){enum osk_event e=sign_activate(o);if(e)ev=e;}
  return ev;
 }
 /* THE POINTER RULE: the rested key, else (pointer off screen a full frame)
  * the D-pad focus; never on a frame that also moved (R-B). */
 if(a&&!nav&&rest>=0){o->row=rest/16;o->col=rest%16;enum osk_event e=sign_activate(o);if(e)ev=e;}
 else if(a&&!nav&&rest==OSK_REST_DPAD&&!typing){enum osk_event e=sign_activate(o);if(e)ev=e;}
 return ev;
}
enum osk_event osk_sign_update_owned(struct osk_state* o,int ox,int oy,int width,bool compact,bool ptr,float px,float py,bool allow_click,bool* text_queued,const struct input_player_frame* owner,bool keyboard){
 return sign_update(o,ox,oy,width,compact,ptr,ptr,px,py,allow_click,text_queued,owner,keyboard,false);
}
enum osk_event osk_sign_update_ruled(struct osk_state* o,int ox,int oy,int width,bool compact,bool ptr_valid,bool ptr_owner,float px,float py,bool allow_click,bool* text_queued,const struct input_player_frame* owner,bool keyboard){
 return sign_update(o,ox,oy,width,compact,ptr_valid,ptr_owner&&ptr_valid,px,py,allow_click,text_queued,owner,keyboard,true);
}
enum osk_event osk_sign_update(struct osk_state* o,int x,int y,int width,bool compact,bool ptr,float px,float py,bool click,bool* queued) {
 return osk_sign_update_owned(o,x,y,width,compact,ptr,px,py,click,queued,NULL,true);
}
/* A sign key. The label is FITTED (UI card 16 r3, kept for option B's split
 * keys): the largest of 14 / 12 / 10 / 8 px whose text and 1-px shadow stay
 * 2 px inside the key on each side with the active pack font -- "Backspace"
 * does not fit the split keyboard's 83-px cell at 14 px. A label that fits at
 * 14 px (every key of the full keyboard, every character key) is drawn
 * exactly as before. */
#define SIGN_LABEL_PAD 2
static int sign_label_size(const struct gutil_button_bounds* q,const char* label){
 int size=14;
 while(size>8&&gutil_font_width(label,size)+size/8>q->width-2*SIGN_LABEL_PAD)size-=2;
 return size;
}
static void sign_button(const struct gutil_button_bounds* q,const char* label,bool hot){
 int half=q->width/2,size=sign_label_size(q,label);gfx_bind_texture(&texture_gui_widgets);
 gutil_texquad(q->x,q->y,0,hot?86:66,100,20,half,q->height);
 gutil_texquad(q->x+half,q->y,100,hot?86:66,100,20,q->width-half,q->height);
 gutil_text_rgb(q->x+(q->width-gutil_font_width(label,size))/2,q->y+(q->height-size)/2,label,size,true,hot?255:224,hot?255:224,224);
}
/* UI card 03 r2 (Sol R-UI03a P2-3): ONE highlight. Only the focused key gets
 * the selected treatment; the active key set is marked by a plain underline
 * on its tab (the chat keyboard's mark), never by the focus texture. */
static void sign_active_mark(const struct gutil_button_bounds* q){
 gfx_texture(false);
 gutil_texquad_col(q->x+8,q->y+q->height-5,0,0,0,0,q->width-16,2,0xFF,0xFF,0xFF,255);
 gfx_texture(true);
}
const char* osk_sign_key_label_for(const struct osk_state* o,int row,int col,char one[2]){
 if(!o||!one||row<0||row>4||col<0||col>=sign_row_count(o,row))return "";
 if(row==0){
  static const char* const tabs20[]={"Letters","Numbers","Symbols"};
  return o->kb20?tabs20[col]:sign_mode_labels[col];
 }
 if(row==4){
  if(col==4)return (o->kb20&OSK_SIGN20_UPPER)?"abc":"ABC";
  return o->inline_actions?osk_kb_inline_label(o->inline_actions,OSK_KB_CELL_SPACE+col):col?"Backspace":"Space";
 }
 one[0]=osk_sign_page_char(o->page,row,col);one[1]=0;return one;
}
void osk_sign_render(const struct osk_state* o,int ox,int oy,int width,bool compact){
 for(int row=0;row<5;row++)for(int col=0;col<sign_row_count(o,row);col++){
  struct gutil_button_bounds q;char one[2]={0};const char* label;
  osk_sign_key_bounds_for(o,ox,oy,width,compact,row,col,&q);
  if(row==0)label=sign_mode_labels[col];
  else if(row==4)label=o->inline_actions?osk_kb_inline_label(o->inline_actions,OSK_KB_CELL_SPACE+col):col?"Backspace":"Space";
  else {one[0]=osk_sign_page_char(o->page,row,col);label=one;}
  sign_button(&q,label,o->row==row&&o->col==col);
  if(row==0&&sign_modes[col]==o->page)sign_active_mark(&q);
 }
}

/* ======================================================================== */
/* Chat profile -- docs/ui_design/chat-keyboard/SPEC.md, "Keyboard grid and
 * page states". CHAT-SCOPED: everything above this line, including every
 * osk_sign_* entry point, its tables and its geometry, is untouched. The chat
 * profile reuses sign_chars through osk_sign_page_char and mutates only
 * through osk_feed_char -- "a chat presentation/navigation profile sharing
 * existing character lookup/mutation, not a second text editor". */

/* DESIGN-BUILD 11-22 (r20 "keyboard"): the chat keyboard is the r20 FULL
 * keyboard (OSK_KB_FULL20) in the frame (ox + 56, 150, 528): boxed tabs
 * 104x26 at y150, characters 50x34 from (56,182) every 53 / 37 px, utility
 * y297..332 sized by its words: ABC 62 | Space 153 | Backspace 132 | Send 78
 * | Cancel 90. Was UI card 03's column keyboard at y204 (28-px rows). */
#define CHAT_KB_LEFT 56
#define CHAT_TAB_Y 150 /* DESIGN-BUILD 11-22: the r20 keyboard, (56,150,528) */
static const char* const chat_tab_labels[OSK_CHAT_TABS]
	= {"Letters", "Numbers", "Symbols"};
/* Tab order is Letters, Numbers, Symbols; Letters resolves through the
 * remembered case. */
static const int chat_tab_pages[OSK_CHAT_TABS]
	= {OSK_PAGE_LOWER, OSK_PAGE_NUM, OSK_PAGE_SYMBOLS};

int osk_chat_tab_of_page(int page) {
	if(page == OSK_PAGE_NUM)
		return OSK_CHAT_TAB_NUMBERS;
	if(page == OSK_PAGE_SYMBOLS)
		return OSK_CHAT_TAB_SYMBOLS;
	return OSK_CHAT_TAB_LETTERS; /* LOWER and UPPER are one tab */
}

int osk_chat_page_of_tab(int tab, bool upper) {
	if(tab < 0 || tab >= OSK_CHAT_TABS)
		return OSK_PAGE_LOWER;
	if(tab == OSK_CHAT_TAB_LETTERS)
		return upper ? OSK_PAGE_UPPER : OSK_PAGE_LOWER;
	return chat_tab_pages[tab];
}

bool osk_chat_case_enabled(int page) {
	return osk_chat_tab_of_page(page) == OSK_CHAT_TAB_LETTERS;
}

const char* osk_chat_tab_label(int tab) {
	return (tab >= 0 && tab < OSK_CHAT_TABS) ? chat_tab_labels[tab] : "";
}

/* "Case label ABC while lower, abc while upper" -- the label is the case the
 * key would switch TO. */
const char* osk_chat_case_label(bool upper) {
	return upper ? "abc" : "ABC";
}

/* `inl`: UI card 03 r2 inline Send | Cancel (OSK_INLINE_CHAT) -- the utility
 * row gains two cells after Backspace; nothing else changes. */
static int chat_rows(int page, int row, bool inl) {
	if(page < 0 || page >= OSK_PAGES)
		return 0;
	if(row == OSK_CHAT_ROW_TABS)
		return OSK_CHAT_TABS;
	if(row == OSK_CHAT_ROW_UTILITY)
		return inl ? OSK_CHAT_UTIL_CANCEL + 1 : OSK_CHAT_UTILS;
	if(row < OSK_CHAT_GRID_ROW_FIRST || row > OSK_CHAT_GRID_ROW_LAST)
		return 0;
	int n = (int)strlen(sign_chars[page]) - (row - 1) * 10;
	return n <= 0 ? 0 : n < 10 ? n : 10;
}
static bool chat_inline(const struct osk_state* o) {
	return o && o->inline_actions == OSK_INLINE_CHAT;
}

int osk_chat_row_count(int page, int row) {
	return chat_rows(page, row, false);
}
int osk_chat_row_count_for(const struct osk_state* o, int row) {
	return o ? chat_rows(o->page, row, chat_inline(o)) : 0;
}

static bool chat_sel(int page, int row, int col, bool inl) {
	int n = chat_rows(page, row, inl);
	if(col < 0 || col >= n)
		return false;
	/* "Empty cells have no button and cannot receive focus" and the case key
	 * is skipped while disabled. */
	if(row == OSK_CHAT_ROW_UTILITY && col == OSK_CHAT_UTIL_CASE)
		return osk_chat_case_enabled(page);
	return true;
}
bool osk_chat_selectable(int page, int row, int col) {
	return chat_sel(page, row, col, false);
}
bool osk_chat_selectable_for(const struct osk_state* o, int row, int col) {
	return o && chat_sel(o->page, row, col, chat_inline(o));
}

static bool chat_bounds(int ox, int row, int col, bool inl,
						struct gutil_button_bounds* out) {
	if(!out || row < 0 || row >= OSK_CHAT_ROWS || col < 0)
		return false;
	struct osk_kb_frame f = {ox + CHAT_KB_LEFT, CHAT_TAB_Y,
							 OSK_KB_FULL_GRID_W, OSK_KB_FULL20};
	if(row == OSK_CHAT_ROW_TABS)
		return col < OSK_CHAT_TABS && osk_kb_tab_bounds(&f, col, out);
	if(row == OSK_CHAT_ROW_UTILITY && inl)
		/* OSK_CHAT_UTIL_* == OSK_KB_CELL_* (case, Space, Backspace, Send,
		 * Cancel): the shared inline row with its case key. */
		return col <= OSK_CHAT_UTIL_CANCEL
			&& osk_kb_inline_bounds(&f, true, col, out);
	if(row == OSK_CHAT_ROW_UTILITY) {
		/* No inline Send | Cancel: ABC 62 | Space | Backspace 132, Space
		 * taking the two cells' room (r20 sizes; the shipping composer is
		 * always inline). */
		struct gutil_button_bounds cs, sp, cancel;
		if(col >= OSK_CHAT_UTILS
		   || !osk_kb_inline_bounds(&f, true, OSK_KB_CELL_CASE, &cs)
		   || !osk_kb_inline_bounds(&f, true, OSK_KB_CELL_SPACE, &sp)
		   || !osk_kb_inline_bounds(&f, true, OSK_KB_CELL_CANCEL, &cancel))
			return false;
		int right = cancel.x + cancel.width;
		*out = cs;
		if(col == OSK_CHAT_UTIL_SPACE) {
			out->x = sp.x;
			out->width = right - OSK_KB20_BACK_W - OSK_KB20_KEY_GAP - sp.x;
		} else if(col == OSK_CHAT_UTIL_BACK) {
			out->x = right - OSK_KB20_BACK_W;
			out->width = OSK_KB20_BACK_W;
		}
		return true;
	}
	if(col >= OSK_COLS)
		return false;
	return osk_kb_span_bounds(&f, row - OSK_CHAT_GRID_ROW_FIRST, col, col,
							  out);
}
/* chat_bounds hands a utility column straight to osk_kb_inline_bounds. */
typedef char osk_chat_util_is_kb_cell[((int)OSK_CHAT_UTIL_CASE == (int)OSK_KB_CELL_CASE
	&& (int)OSK_CHAT_UTIL_SPACE == (int)OSK_KB_CELL_SPACE
	&& (int)OSK_CHAT_UTIL_BACK == (int)OSK_KB_CELL_BACK
	&& (int)OSK_CHAT_UTIL_SEND == (int)OSK_KB_CELL_ACCEPT
	&& (int)OSK_CHAT_UTIL_CANCEL == (int)OSK_KB_CELL_CANCEL) ? 1 : -1];
bool osk_chat_key_bounds(int ox, int row, int col,
						 struct gutil_button_bounds* out) {
	return chat_bounds(ox, row, col, false, out);
}
bool osk_chat_key_bounds_for(const struct osk_state* o, int ox, int row,
							 int col, struct gutil_button_bounds* out) {
	return o && chat_bounds(ox, row, col, chat_inline(o), out);
}

/* Horizontal wrap, skipping cells that cannot take focus (the existing
 * behaviour, extended by the disabled case key). */
static void chat_step_col(struct osk_state* o, int dir) {
	int n = osk_chat_row_count_for(o, o->row);
	if(n <= 0)
		return;
	int c = o->col;
	for(int k = 0; k < n; k++) {
		c = (c + dir + n) % n;
		if(osk_chat_selectable_for(o, o->row, c)) {
			o->col = c;
			return;
		}
	}
}

/* Proportional vertical-neighbour selection (sign_step_row's rule), snapping
 * to the nearest selectable column and skipping fully blank rows. */
static void chat_step_row(struct osk_state* o, int dir) {
	int old = osk_chat_row_count_for(o, o->row);
	int r = o->row;
	for(int tries = 0; tries < OSK_CHAT_ROWS; tries++) {
		r = (r + dir + OSK_CHAT_ROWS) % OSK_CHAT_ROWS;
		int n = osk_chat_row_count_for(o, r);
		if(n <= 0)
			continue;
		int c = old > 0 ? o->col * n / old : 0;
		if(c >= n)
			c = n - 1;
		for(int off = 0; off < n; off++) {
			if(c - off >= 0 && osk_chat_selectable_for(o, r, c - off)) {
				o->row = r, o->col = c - off;
				return;
			}
			if(c + off < n && osk_chat_selectable_for(o, r, c + off)) {
				o->row = r, o->col = c + off;
				return;
			}
		}
	}
}

/* "Page shortcut changes preserve focus row/column where valid, otherwise
 * clamp to the nearest existing column, skip empty rows toward utility." */
static void chat_clamp_focus(struct osk_state* o) {
	if(o->row < 0 || o->row >= OSK_CHAT_ROWS)
		o->row = OSK_CHAT_GRID_ROW_FIRST;
	if(osk_chat_selectable_for(o, o->row, o->col))
		return;
	for(int row = o->row; row < OSK_CHAT_ROWS; row++) {
		int n = osk_chat_row_count_for(o, row);
		if(n <= 0)
			continue;
		int c = o->col < n ? o->col : n - 1;
		for(int off = 0; off < n; off++) {
			if(c - off >= 0 && osk_chat_selectable_for(o, row, c - off)) {
				o->row = row, o->col = c - off;
				return;
			}
			if(c + off < n && osk_chat_selectable_for(o, row, c + off)) {
				o->row = row, o->col = c + off;
				return;
			}
		}
	}
	/* Unreachable with the shipped pages (the utility row always has Space). */
	o->row = OSK_CHAT_ROW_UTILITY, o->col = OSK_CHAT_UTIL_SPACE;
}

static void chat_set_tab(struct osk_state* o, struct osk_chat_view* v, int tab) {
	o->page = osk_chat_page_of_tab(tab, v->upper);
	chat_clamp_focus(o);
}

static enum osk_event chat_activate(struct osk_state* o,
									struct osk_chat_view* v, bool* rejected) {
	if(o->row == OSK_CHAT_ROW_TABS) {
		chat_set_tab(o, v, o->col);
		return OSK_EV_NONE;
	}
	char ch = 0;
	if(o->row == OSK_CHAT_ROW_UTILITY) {
		switch(o->col) {
			case OSK_CHAT_UTIL_CASE:
				if(!osk_chat_case_enabled(o->page))
					return OSK_EV_NONE;
				v->upper = !v->upper;
				o->page = osk_chat_page_of_tab(OSK_CHAT_TAB_LETTERS, v->upper);
				chat_clamp_focus(o);
				return OSK_EV_NONE;
			case OSK_CHAT_UTIL_SPACE: ch = ' '; break;
			case OSK_CHAT_UTIL_BACK: return osk_feed_char(o, '\b');
			/* UI card 03 r2 inline cells (OSK_INLINE_CHAT only). */
			case OSK_CHAT_UTIL_SEND:
				return chat_inline(o) ? OSK_EV_DONE : OSK_EV_NONE;
			case OSK_CHAT_UTIL_CANCEL:
				return chat_inline(o) ? OSK_EV_CANCEL : OSK_EV_NONE;
			default: return OSK_EV_NONE;
		}
	} else {
		ch = osk_sign_page_char(o->page, o->row, o->col);
	}
	if(!ch)
		return OSK_EV_NONE;
	enum osk_event e = osk_feed_char(o, ch);
	/* "At cap, text-producing keys (including Space) reject insertion with
	 * unchanged buffer and flash the counter yellow for 120 ms." */
	if(e == OSK_EV_NONE && rejected)
		*rejected = true;
	return e;
}

/* The chat profile is OWNER-FRAME ONLY -- it never reads the merged global
 * mask. That is the B1b owner-isolation requirement ("in a split-screen session
 * only the owning player's frame drives the composer"), and it keeps this
 * widget's link surface free of input_held, which the frozen sign test
 * (tests/test_sign_approved_flow.c, which links widget_osk.c standalone) does
 * not stub. screen_chat.c synthesises player 0's frame from the merged mask on
 * a PC with no paired controller, so there is exactly one input path. */
static bool chat_edge_raw(const struct input_player_frame* owner,
						  enum input_button b) {
	return owner && owner->connected && owner->pressed[b];
}

static bool chat_down(const struct input_player_frame* owner,
					  enum input_button b) {
	return owner && owner->connected && owner->down[b];
}

/* ---- B1b input hygiene: the neutral re-arm ------------------------------
 * SPEC: "Disconnect freezes edits; preserve draft/focus and require neutral
 * rearming before fresh actions." The same rule covers the press that OPENED
 * the composer and the press that closed it: a button that was already down
 * when the composer took over does nothing until it has been released, so a
 * held Send cannot re-fire and the opening press cannot type. CHAT-SCOPED:
 * osk_sign_* keeps its plain edge behaviour. */
static const enum input_button chat_arm_button[OSK_CHAT_ARM_COUNT] = {
	[OSK_CHAT_ARM_LEFT] = IB_GUI_LEFT,
	[OSK_CHAT_ARM_RIGHT] = IB_GUI_RIGHT,
	[OSK_CHAT_ARM_UP] = IB_GUI_UP,
	[OSK_CHAT_ARM_DOWN] = IB_GUI_DOWN,
	[OSK_CHAT_ARM_CLICK] = IB_GUI_CLICK,
	[OSK_CHAT_ARM_BACK] = IB_GUI_CLICK_ALT,
	[OSK_CHAT_ARM_PAGE] = IB_GUI_PAGE,
	[OSK_CHAT_ARM_PREVIOUS] = IB_GUI_PREVIOUS,
	[OSK_CHAT_ARM_SEND] = IB_GUI_QUICK_MOVE,
	[OSK_CHAT_ARM_CANCEL] = IB_INVENTORY,
	[OSK_CHAT_ARM_HOME] = IB_HOME,
	[OSK_CHAT_ARM_CHAT] = IB_CHAT,
};

void osk_chat_input_reset(struct osk_chat_view* view) {
	assert(view);
	view->repeat = (struct gutil_menu_repeat) {0};
	/* Block everything: the reset runs on the frame the opening press is still
	 * down, and the caller has no cheap way to know which button that was. */
	view->rearm_mask = (1u << OSK_CHAT_ARM_COUNT) - 1u;
	view->owner_was_disconnected = false;
}

/* Clear the block on every chat button that is currently neutral, and re-block
 * everything across a disconnect so a reconnecting pad cannot act on a button
 * it was already holding. Idempotent within a frame: the screen calls it once
 * before reading Send/Cancel, and osk_chat_update_owned calls it again. */
void osk_chat_input_tick(struct osk_chat_view* v,
						 const struct input_player_frame* owner) {
	assert(v);
	bool connected = owner ? owner->connected : true;
	if(connected && v->owner_was_disconnected)
		v->rearm_mask = (1u << OSK_CHAT_ARM_COUNT) - 1u;
	v->owner_was_disconnected = !connected;
	if(!connected) {
		v->repeat = (struct gutil_menu_repeat) {0};
		return;
	}
	for(int k = 0; k < OSK_CHAT_ARM_COUNT; k++)
		if(!chat_down(owner, chat_arm_button[k]))
			v->rearm_mask &= ~(1u << k);
}

/* A press edge that has passed the re-arm. */
static bool chat_edge(struct osk_chat_view* v,
					  const struct input_player_frame* owner, int arm) {
	if(v->rearm_mask & (1u << arm))
		return false;
	/* The character queue owns keyboard aliases across frame boundaries,
	 * not just on the frame that happened to contain queued text. */
	if(input_text_active()
	   && (arm == OSK_CHAT_ARM_CLICK || arm == OSK_CHAT_ARM_BACK))
		return owner && owner->connected
			&& input_text_mouse_pressed(chat_arm_button[arm]);
	return chat_edge_raw(owner, chat_arm_button[arm]);
}

static bool chat_held(struct osk_chat_view* v,
					  const struct input_player_frame* owner, int arm) {
	if(v->rearm_mask & (1u << arm))
		return false;
	return chat_down(owner, chat_arm_button[arm]);
}

bool osk_chat_send_edge(struct osk_chat_view* view,
						const struct input_player_frame* owner) {
	assert(view);
	return chat_edge(view, owner, OSK_CHAT_ARM_SEND);
}

bool osk_chat_cancel_edge(struct osk_chat_view* view,
						  const struct input_player_frame* owner) {
	assert(view);
	return chat_edge(view, owner, OSK_CHAT_ARM_CANCEL)
		|| chat_edge(view, owner, OSK_CHAT_ARM_HOME);
}

bool osk_chat_click_edge(struct osk_chat_view* view,
						 const struct input_player_frame* owner) {
	assert(view);
	return chat_edge(view, owner, OSK_CHAT_ARM_CLICK);
}

bool osk_chat_back_edge(struct osk_chat_view* view,
						const struct input_player_frame* owner) {
	assert(view);
	return chat_edge(view, owner, OSK_CHAT_ARM_BACK);
}

/* ---- B1b held-direction repeat (CHAT ONLY) ------------------------------
 * gutil_menu_repeat_step's shape with SPEC's cadence. A fresh press always
 * moves immediately and restarts the delay; a direction change does the same;
 * a neutral frame clears everything; and a late frame reloads the interval
 * instead of draining it, so a stalled frame cannot emit a burst. */
/* `seen` reports the countdown THIS decision consulted -- after the decrement
 * and before any reload -- so a caller can publish production's own number
 * instead of re-deriving one (struct osk_chat_result::repeat_seen_s). A release
 * consulted nothing (0); a fresh press or a direction change consulted nothing
 * either, and reports what was left before the delay was loaded. */
static int chat_repeat_step(struct gutil_menu_repeat* r, int dir, float dt,
							bool fresh, float* seen) {
	if(!dir) {
		*r = (struct gutil_menu_repeat) {0};
		if(seen)
			*seen = 0.0F;
		return 0;
	}
	if(fresh || dir != r->direction) {
		if(seen)
			*seen = r->remaining;
		r->direction = dir;
		r->remaining = OSK_CHAT_REPEAT_DELAY_S;
		return dir;
	}
	if(isfinite(dt) && dt > 0.0F)
		r->remaining -= dt;
	if(seen)
		*seen = r->remaining;
	if(r->remaining > 0.0F)
		return 0;
	r->remaining = OSK_CHAT_REPEAT_RATE_S;
	return dir;
}

/* One chat keyboard frame. `ptr` = the pointer is on screen, `owns` = it owns
 * the highlight; ruled = THE POINTER RULE (widget_osk.h), !ruled = the
 * caller-routed path (osk_chat_update_owned, unchanged). */
static void chat_update(struct osk_state* o, struct osk_chat_view* view,
						float dt, bool ptr, bool owns, float px, float py,
						bool allow_click,
						const struct input_player_frame* owner, bool keyboard,
						struct osk_chat_result* out, bool ruled);
void osk_chat_update_owned(struct osk_state* o, struct osk_chat_view* view,
						   float dt, bool ptr, float px, float py,
						   bool allow_click,
						   const struct input_player_frame* owner,
						   bool keyboard, struct osk_chat_result* out) {
	chat_update(o, view, dt, ptr, ptr, px, py, allow_click, owner, keyboard,
				out, false);
}
void osk_chat_update_ruled(struct osk_state* o, struct osk_chat_view* view,
						   float dt, bool ptr_valid, bool ptr_owner, float px,
						   float py, bool allow_click,
						   const struct input_player_frame* owner,
						   bool keyboard, struct osk_chat_result* out) {
	chat_update(o, view, dt, ptr_valid, ptr_owner && ptr_valid, px, py,
				allow_click, owner, keyboard, out, true);
}
static void chat_update(struct osk_state* o, struct osk_chat_view* view,
						float dt, bool ptr, bool owns, float px, float py,
						bool allow_click,
						const struct input_player_frame* owner, bool keyboard,
						struct osk_chat_result* out, bool ruled) {
	assert(o && o->buf && view && out);
	*out = (struct osk_chat_result) {0};
	out->event = OSK_EV_NONE;
	out->press_row = out->press_col = -1;
	/* No step decision runs on a text-owned frame; report the live countdown
	 * so the field is never stale from a previous frame. */
	out->repeat_seen_s = view->repeat.remaining;
	int was_row = o->row, was_col = o->col, was_page = o->page;
	osk_chat_input_tick(view, owner);
	char ch;
	/* The opener's own key must not type: while IB_CHAT has not been seen up
	 * since the composer opened, drain the queue and DISCARD it (GLFW key
	 * repeat for a held 'T' would otherwise land in the draft on PC). */
	bool swallow = (view->rearm_mask & (1u << OSK_CHAT_ARM_CHAT)) != 0;
	while(keyboard && input_text_poll(&ch)) {
		if(swallow)
			continue;
		out->text_queued = true;
		size_t before = strlen(o->buf);
		enum osk_event e = osk_feed_char(o, ch);
		if(e)
			out->event = e;
		else if(ch >= 32 && ch <= 126 && before >= (size_t)o->beta_max
				&& o->beta_max > 0)
			out->rejected = true;
		/* Events are applied IN ORDER and the first confirm/cancel ends the
		 * frame: a queue of ['
','a'] must send, not type an 'a' after the
		 * send, and [27,'x'] must cancel with the draft untouched. */
		if(e == OSK_EV_DONE || e == OSK_EV_CANCEL)
			break;
	}
	/* Pointer hover overrides the cursor (the existing precedence rule) --
	 * while the pointer owns the highlight. */
	int hover = -1;
	if(ptr) {
		for(int row = 0; row < OSK_CHAT_ROWS && hover < 0; row++) {
			for(int col = 0; col < osk_chat_row_count_for(o, row); col++) {
				struct gutil_button_bounds q;
				if(!osk_chat_selectable_for(o, row, col)
				   || !osk_chat_key_bounds_for(o, view->ox, row, col, &q))
					continue;
				if(gutil_button_hit(&q, px, py)) {
					hover = row * 16 + col;
					break;
				}
			}
		}
	}
	bool pointer_key = hover >= 0;
	if(owns && pointer_key)
		o->row = hover / 16, o->col = hover % 16;
	int rest = osk_pointer_rest_step(&o->rest, ptr, hover);
	bool from_repeat = false, nav = false;
	if(!(keyboard && input_text_active())) {
		/* One active direction at a time, chosen deterministically: a fresh
		 * press always wins (so pressing Up while Left is held goes up), then
		 * the direction already repeating if it is still held, then the
		 * highest-priority held direction. A diagonal or a conflicting
		 * left+right report therefore has one defined outcome. */
		static const int arms[4] = {OSK_CHAT_ARM_LEFT, OSK_CHAT_ARM_RIGHT,
									OSK_CHAT_ARM_UP, OSK_CHAT_ARM_DOWN};
		int dir = 0;
		bool fresh = false;
		for(int k = 0; k < 4; k++)
			if(chat_edge(view, owner, arms[k])) {
				dir = k + 1;
				fresh = true;
				break;
			}
		if(!dir) {
			for(int k = 0; k < 4; k++)
				if(view->repeat.direction == k + 1
				   && chat_held(view, owner, arms[k])) {
					dir = k + 1;
					break;
				}
		}
		if(!dir) {
			for(int k = 0; k < 4; k++)
				if(chat_held(view, owner, arms[k])) {
					dir = k + 1;
					break;
				}
		}
		int step
			= chat_repeat_step(&view->repeat, dir, dt, fresh, &out->repeat_seen_s);
		if(step) {
			from_repeat = !fresh;
			nav = true;
			switch(step) {
				case 1: chat_step_col(o, -1); break;
				case 2: chat_step_col(o, 1); break;
				case 3: chat_step_row(o, -1); break;
				default: chat_step_row(o, 1); break;
			}
		}
		/* The EXISTING page actions, consumed while chat owns input (SPEC:
		 * "consume existing IB_GUI_PREVIOUS and IB_GUI_PAGE while chat owns
		 * input, without modifying input mappings"). Press-edge only, and they
		 * "stop at ends, do not repeat". */
		int tab = osk_chat_tab_of_page(o->page);
		if(chat_edge(view, owner, OSK_CHAT_ARM_PREVIOUS) && tab > 0)
			chat_set_tab(o, view, tab - 1);
		else if(chat_edge(view, owner, OSK_CHAT_ARM_PAGE)
				&& tab < OSK_CHAT_TABS - 1)
			chat_set_tab(o, view, tab + 1);
	}
	chat_clamp_focus(o);
	/* B keeps its text-editor meaning from any key and outranks A. */
	if(allow_click && !out->text_queued
	   && chat_edge(view, owner, OSK_CHAT_ARM_BACK)) {
		enum osk_event e = osk_feed_char(o, '\b');
		if(e)
			out->event = e;
		out->activated = true;
		out->press_row = OSK_CHAT_ROW_UTILITY;
		out->press_col = OSK_CHAT_UTIL_BACK;
	} else if(allow_click && !out->text_queued
			  && chat_edge(view, owner, OSK_CHAT_ARM_CLICK)
			  && (ruled
				  /* THE POINTER RULE: the rested key, else (pointer off screen
				   * a full frame, no PC typing) the D-pad focus; never on a
				   * frame that also moved (R-B). */
				  ? !nav && (rest >= 0
							 || (rest == OSK_REST_DPAD
								 && !(keyboard && input_text_active())))
				  : (!ptr || pointer_key)
					  && (!(keyboard && input_text_active()) || ptr))) {
		if(ruled && rest >= 0)
			o->row = rest / 16, o->col = rest % 16;
		out->press_row = o->row;
		out->press_col = o->col;
		out->activated = true;
		enum osk_event e = chat_activate(o, view, &out->rejected);
		if(e)
			out->event = e;
	}
	/* SPEC "Motion": FOCUS fires on the first actual move of a fresh press or
	 * a new pointer target, never on a repeated held step, and never when the
	 * cursor could not move (a one-cell row, or the disabled case key). */
	out->moved = o->row != was_row || o->col != was_col;
	out->moved_repeat = out->moved && from_repeat;
	out->page_changed = o->page != was_page;
	if(out->page_changed) {
		/* SPEC: "release/disconnect/page change resets the timer" -- the
		 * TIMER, not the active direction. Zeroing the direction made a
		 * still-held direction look brand new on the very next frame, so
		 * tapping Page while holding a direction walked the cursor one extra
		 * cell with no new press. Reloading the delay keeps the hold owned by
		 * the same direction and simply restarts its wait. */
		view->repeat.remaining = OSK_CHAT_REPEAT_DELAY_S;
	}
}
