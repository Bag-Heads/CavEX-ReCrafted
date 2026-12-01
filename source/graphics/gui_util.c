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

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../item/items.h" // direct include (was transitive via gui_util.h pre-split)
#include "../platform/controller_events.h"
#include "../platform/gfx.h"
#include "../platform/input_glyph.h"
#include "../platform/input_inventory.h"
#include "../platform/input_owner.h"
#include "beta_text_color.h"
#include "gfx_settings.h"
#include "gui_util.h"
#include "render_block.h"
#include "texture_atlas.h"

void gutil_menu_focus_border(const struct gutil_button_bounds* bounds) {
	int edge = GFX_GUI_SCALE;
	int x = bounds->x - edge, y = bounds->y - edge;
	int width = bounds->width + 2 * edge;
	int height = bounds->height + 2 * edge;
	gfx_texture(false);
	gutil_texquad(x, y, 0, 0, 0, 0, width, edge);
	gutil_texquad(x, y + height - edge, 0, 0, 0, 0, width, edge);
	gutil_texquad(x, y + edge, 0, 0, 0, 0, edge, height - 2 * edge);
	gutil_texquad(x + width - edge, y + edge, 0, 0, 0, 0, edge,
				  height - 2 * edge);
	gfx_texture(true);
}

/* PC caps/mouse (cells 44-49) exist only in approved-controls.png; without
 * it they fall back to controls.png's generic KEY (42) / MSE (43) cells. */
static bool gutil_pc_cell(int cell) {
	return cell >= INPUT_GLYPH_CELL_KEY_1U
		&& cell <= INPUT_GLYPH_CELL_MOUSE_WHEEL;
}
static struct tex_gfx* gutil_glyph_texture(int cell) {
	return (cell < 42 || gutil_pc_cell(cell)) && texture_approved_controls.data ?
		&texture_approved_controls : &texture_controls;
}
/* ci-1101/18: the sheet to DRAW a cell from, or NULL when it never loaded.
 * The Wii tex_gfx_bind keeps the previously bound texture for an empty one
 * (valid GP state), so drawing through an unloaded sheet sampled whatever
 * was bound last -- the FONT sheet -- as glyph art (garbled glyphs on an
 * install without sd:/assets). Never sample a sheet that is not there:
 * skip the cell, keep the advance (the text labels stay put) and say once
 * which file is missing. */
static struct tex_gfx* gutil_glyph_sheet(int cell) {
	struct tex_gfx* sheet = gutil_glyph_texture(cell);
	if(sheet->data)
		return sheet;
	static bool reported;
	if(!reported) {
		reported = true;
		fprintf(stderr,
				"[gui] no controller glyph sheet loaded (%s missing%s); "
				"button cells are not drawn\n",
				sheet == &texture_approved_controls ? "gui/approved-controls.png"
													 : "controls.png",
				texture_approved_controls.data || texture_controls.data
					? ""
					: ", controls.png and gui/approved-controls.png both");
	}
	return NULL;
}
/* Bind `sheet` and draw one 32x32 (or wide) cell; nothing when it is NULL. */
static void gutil_glyph_quad(struct tex_gfx* sheet, int x, int y, int cell,
							 bool wide, int size, uint8_t gray) {
	if(!sheet)
		return;
	gfx_bind_texture(sheet);
	gutil_texquad_col(x, y, (cell % 8) * 32, (cell / 8) * 32, wide ? 64 : 32,
					  32, wide ? 2 * size : size, size, gray, gray, gray, 255);
}
/* The cell actually drawn: a PC cell on the fallback atlas becomes 42/43. */
static int gutil_glyph_drawn_cell(int cell) {
	if(!gutil_pc_cell(cell) || texture_approved_controls.data)
		return cell;
	return cell >= INPUT_GLYPH_CELL_MOUSE_LEFT ? 43 : 42;
}
/* The wide (64x32: cells 45+46) PC cap draws two cells wide. */
static bool gutil_glyph_wide(int cell) {
	return cell == INPUT_GLYPH_CELL_KEY_WIDE && texture_approved_controls.data;
}

int gutil_prompt_glyph_width(int glyph, int size) {
	int modifier, button;
	if(glyph < 0 || !input_glyph_cells(glyph, &modifier, &button))
		return 0;
	int w = gutil_glyph_wide(button) ? 2 * size : size;
	return modifier >= 0 ? size + size / 2 + w : w;
}

int gutil_prompt_glyph(int x, int y, int size, int glyph) {
	return gutil_prompt_glyph_gray(x, y, size, glyph, 255);
}

/* Classic shoulder keycaps (maintainer 10-31): approved-controls.png cells
 * 22/23/14/15 are BLANK caps and the letters follow the ACTIVE pack font.
 * See gui_util.h. */
const char* gutil_keycap_label(int cell) {
	/* one label table for every blank cap: input_glyph_label_for_code (a
	 * plain cell below 64 equals its code; PC caps go through the code) */
	return cell >= 0 && cell < INPUT_GLYPH_CELLS ?
		input_glyph_label_for_code(cell, NULL) : NULL;
}

bool gutil_keycap_label_rect(int cell, int size, int* x, int* y, int* w,
							 int* h) {
	const char* label = gutil_keycap_label(cell);
	if(!label || size <= 0)
		return false;
	int scale = size / 2;
	/* gutil_font_width's advance ends with one font unit of spacing: the
	 * gap between letters (2 px at a 32 px glyph); the last one is not ink */
	*w = gutil_font_width(label, scale) - scale / 8;
	*h = 7 * scale / 8; /* Beta's 7-row letters */
	*x = (size - *w) / 2;
	*y = (int)floorf(size * 14.1F / 32.0F - *h / 2.0F + 0.5F);
	return true;
}

/* PC caps (ctl1031-pc-glyphs style A, 10-31): the key NAME on the blank 1u or
 * wide cap, in the active pack font, same placement as the Classic keycaps
 * (size/2 text, centred, vertical centre 14.1/32); a name wider than the cap
 * face (cap width - 10/32 of the size) drops to the 1x font (size/4). */
bool gutil_pc_cap_label_rect(const char* label, int cap_w, int size, int* x,
							 int* y, int* w, int* h, int* scale) {
	if(!label || !label[0] || size <= 0 || cap_w <= 0)
		return false;
	*scale = size / 2;
	*w = gutil_font_width(label, *scale) - *scale / 8;
	if(*w > cap_w - 10 * size / 32) {
		*scale = size / 4;
		*w = gutil_font_width(label, *scale) - *scale / 8;
	}
	*h = 7 * *scale / 8;
	*x = (cap_w - *w) / 2;
	*y = (int)floorf(size * 14.1F / 32.0F - *h / 2.0F + 0.5F);
	return true;
}

static void gutil_keycap_overlay(int x, int y, int size, int cell,
								 uint8_t gray) {
	int lx, ly, lw, lh;
	if(gutil_glyph_texture(cell) != &texture_approved_controls
	   || !gutil_keycap_label_rect(cell, size, &lx, &ly, &lw, &lh))
		return; /* the fallback controls.png keeps its own lettered cells */
	uint8_t ink = (uint8_t)(20 * gray / 255);
	gutil_text_rgb(x + lx, y + ly, gutil_keycap_label(cell), size / 2, false,
				   ink, ink, ink);
}

/* One atlas cell (or the wide 2-cell cap) at x,y; returns the drawn width. */
static int gutil_glyph_cell(int x, int y, int size, int cell, uint8_t gray) {
	int drawn = gutil_glyph_drawn_cell(cell);
	bool wide = gutil_glyph_wide(cell);
	gutil_glyph_quad(gutil_glyph_sheet(cell), x, y, drawn, wide, size, gray);
	return wide ? 2 * size : size;
}

int gutil_prompt_glyph_gray(int x, int y, int size, int glyph, uint8_t gray) {
	int modifier, button;
	if(!input_glyph_cells(glyph, &modifier, &button))
		return 0;
	int start = x;
	if(modifier < 0 && gutil_pc_cell(button)) {
		/* a PC glyph code: the cap (or mouse) and, on a cap, the key name */
		int w = gutil_glyph_cell(x, y, size, button, gray);
		int lx, ly, lw, lh, scale;
		const char* label = texture_approved_controls.data ?
			input_glyph_label_for_code(glyph, NULL) : NULL;
		if(gutil_pc_cap_label_rect(label, w, size, &lx, &ly, &lw, &lh, &scale)) {
			uint8_t ink = (uint8_t)(20 * gray / 255);
			gutil_text_rgb(x + lx, y + ly, label, scale, false, ink, ink, ink);
		}
		return w;
	}
	if(modifier >= 0) {
		gutil_glyph_quad(gutil_glyph_sheet(modifier), x, y, modifier, false,
						 size, gray);
		gutil_keycap_overlay(x, y, size, modifier, gray);
		x += size;
		gutil_text_rgb(x, y + size / 4, "+", size / 2, true, gray, gray, gray);
		x += size / 2;
	}
	gutil_glyph_quad(gutil_glyph_sheet(button), x, y, button, false, size,
					 gray);
	gutil_keycap_overlay(x, y, size, button, gray);
	return x + size - start;
}

/* Maintainer-approved October 28 sheet: native large and mini cells. */
int gutil_controller_picture_width(int picture, int height) {
	int width;
	switch(picture) {
		case CONTROLLER_PICTURE_REMOTE: width = 24; break;
		case CONTROLLER_PICTURE_NUNCHUK: width = 56; break;
		case CONTROLLER_PICTURE_GAMECUBE: width = 96; break;
		case CONTROLLER_PICTURE_CLASSIC: width = 120; break;
		default: return 0;
	}
	return height >= 48 ? width * height / 64 : 40 * height / 24;
}

void gutil_controller_picture(int x, int y, int width, int height, int picture) {
	int sx, sy, sw, sh;
	if(height >= 48) {
		sy = 4; sh = 64;
		sw = gutil_controller_picture_width(picture, 64);
		switch(picture) {
			case CONTROLLER_PICTURE_REMOTE: sx = 4; break;
			case CONTROLLER_PICTURE_NUNCHUK: sx = 36; break;
			case CONTROLLER_PICTURE_GAMECUBE: sx = 100; break;
			case CONTROLLER_PICTURE_CLASSIC: sx = 4; sy = 76; break;
			default: return;
		}
	} else {
		sw = 40; sh = 24;
		switch(picture) {
			case CONTROLLER_PICTURE_REMOTE: sx = 132; sy = 76; break;
			case CONTROLLER_PICTURE_NUNCHUK: sx = 180; sy = 76; break;
			case CONTROLLER_PICTURE_GAMECUBE: sx = 132; sy = 108; break;
			case CONTROLLER_PICTURE_CLASSIC: sx = 180; sy = 108; break;
			default: return;
		}
	}
	if(!texture_controller_pictures.data || width <= 0 || height <= 0)
		return;
	gfx_bind_texture(&texture_controller_pictures);
	gutil_texquad_col(x, y, sx, sy, sw, sh, width, height, 255, 255, 255, 255);
}

/* DESIGN-GAPS-2: the silhouette cells of gui/controller-pictures.png (see
 * gui_util.h; written by merge/design-gaps-2/make_silhouettes.py): the body
 * mask at y 148, the relief mask at y 188. */
static bool silhouette_cell(int picture, int* sx, int* sy, int* w, int* h) {
	switch(picture) {
		/* Maintainer call 6 (2026-11-23): "slightly SMALLER so it sits fully
		 * inside the badge's edge bands" -- the pictures' art fitted in
		 * 37 x 26 instead of 44 x 31 (it was 30x33 / 44x21 / 44x31 / 11x31) */
		case CONTROLLER_PICTURE_NUNCHUK: *sx = 4; *w = 25; *h = 28; break;
		case CONTROLLER_PICTURE_CLASSIC: *sx = 56; *w = 37; *h = 18; break;
		case CONTROLLER_PICTURE_GAMECUBE: *sx = 108; *w = 37; *h = 26; break;
		case CONTROLLER_PICTURE_REMOTE: *sx = 160; *w = 9; *h = 26; break;
		default: return false;
	}
	*sy = 148;
	return true;
}
bool gutil_controller_silhouette_size(int picture, int* width, int* height) {
	int sx, sy, w, h;
	if(!silhouette_cell(picture, &sx, &sy, &w, &h))
		return false;
	if(width)
		*width = w;
	if(height)
		*height = h;
	return true;
}
void gutil_controller_silhouette_inks(uint8_t body[3], uint8_t relief[3]) {
	/* the pictures' inks; on a pack box that is not light enough to carry
	 * the dark body (the kit's ink rule, MENU_MATERIAL_INK_CONTRAST: Isabella
	 * II), the body takes the pack's ink and the dots the box's colour */
	const struct menu_material* m = menu_material_get();
	body[0] = GUTIL_SILHOUETTE_R;
	body[1] = GUTIL_SILHOUETTE_G;
	body[2] = GUTIL_SILHOUETTE_B;
	relief[0] = 167;
	relief[1] = 169;
	relief[2] = 166;
	int box = (299 * m->panel[0] + 587 * m->panel[1] + 114 * m->panel[2]) / 1000;
	int art = (299 * body[0] + 587 * body[1] + 114 * body[2]) / 1000;
	if(box - art < MENU_MATERIAL_INK_CONTRAST)
		for(int k = 0; k < 3; k++) {
			body[k] = m->ink[k];
			relief[k] = m->panel[k];
		}
}
void gutil_controller_silhouette(int x, int y, int picture) {
	int sx, sy, w, h;
	if(!silhouette_cell(picture, &sx, &sy, &w, &h)
	   || !texture_controller_pictures.data)
		return;
	uint8_t body[3], relief[3];
	gutil_controller_silhouette_inks(body, relief);
	/* two white masks of the sheet, tinted: the outline, then its relief
	 * dots 40 rows under it */
	gfx_bind_texture(&texture_controller_pictures);
	gutil_texquad_col(x, y, sx, sy, w, h, w, h, body[0], body[1], body[2], 255);
	gutil_texquad_col(x, y, sx, sy + 40, w, h, w, h, relief[0], relief[1],
					  relief[2], 255);
}
void gutil_controller_silhouette_centred(int x, int y, int width, int height,
										 int picture) {
	int w, h;
	if(gutil_controller_silhouette_size(picture, &w, &h))
		gutil_controller_silhouette(x + (width - w) / 2, y + (height - h) / 2,
									picture);
}

/* ---- the join glyph: ONE detected-device identity (Astra pack-0926 #1) ----
 * The title's "Press A to join" and the approved Join card both draw the
 * OFFERED device's own bundled A cell -- Remote/Nunchuk 0, Classic 10,
 * GameCube 32 (menus.html:922) -- and both derive it here, from the
 * inventory's PUBLISHED (debounced) identity of a real device. Nothing is
 * inferred from "unassigned": no detected eligible device means no glyph at
 * all (the title keeps its text, without icon spacing) and no actionable
 * card. The old pack-font "[A]" stand-in is gone: a font glyph differs per
 * pack and is not approved art. The cells live on gui/approved-controls.png
 * (controls.png as the cell fallback), both bundled-only in texture.c. */
static const struct input_inventory* gutil_inventory_override;

void gutil_join_inventory_override(const struct input_inventory* inventory) {
	gutil_inventory_override = inventory;
}

static const struct input_inventory* gutil_inventory(void) {
	return gutil_inventory_override ? gutil_inventory_override :
		input_devices();
}

static int gutil_family_confirm_cell(struct input_device device,
									 enum input_category family) {
	if(family == INPUT_CAT_GAMECUBE)
		return 32;
	if(device.kind == INPUT_DEVICE_GAMECUBE)
		return -1; /* a GameCube port never publishes another family */
	if(family == INPUT_CAT_CLASSIC_CONTROLLER)
		return 10;
	if(family == INPUT_CAT_NUNCHUK)
		return 0;
	return -1; /* bare Remote / none / keyboard: not an eligible device */
}

/* The A cell of `device` if the inventory currently publishes it as a
 * connected, eligible controller; -1 otherwise. */
static int gutil_detected_confirm_cell(const struct input_inventory* inventory,
									   struct input_device device,
									   bool require_unassigned) {
	if(!inventory || device.kind == INPUT_DEVICE_NONE)
		return -1;
	const struct input_device_status* status
		= input_inventory_device(inventory, device);
	if(!status || !status->published.connected
	   || (require_unassigned && status->published_assigned))
		return -1;
	return gutil_family_confirm_cell(device, status->published.category);
}

int gutil_join_offer_cell(const struct input_inventory* inventory) {
	if(!inventory)
		return -1;
	/* The inventory's own join offer names THE offered device... */
	if(inventory->join.state == INPUT_JOIN_OFFERED) {
		int cell = gutil_detected_confirm_cell(inventory, inventory->join.device,
											   true);
		if(cell >= 0)
			return cell;
	}
	/* ...and when that offer lapsed (its device left or was assigned) while
	 * another eligible device stays connected, the offer hands over to the
	 * first such device in port order: Wii Remote channels, then GameCube. */
	static const enum input_device_kind kinds[2]
		= {INPUT_DEVICE_WPAD, INPUT_DEVICE_GAMECUBE};
	for(int k = 0; k < 2; k++)
		for(unsigned channel = 0; channel < 4; channel++) {
			int cell = gutil_detected_confirm_cell(
				inventory, (struct input_device) {kinds[k], channel}, true);
			if(cell >= 0)
				return cell;
		}
	return -1;
}

/* Player 1 holds a controller: some device's published assignment is player
 * 1 (kept while that device is away -- the owner stays bound). Until then the
 * only join is player 1's own ("Press A to join"), so a detected device's
 * card offers no "Join P2" (Astra glyph visual review 2026-09-26). */
static bool gutil_player_one_assigned(const struct input_inventory* inventory) {
	for(size_t k = 0; inventory && k < INPUT_DEVICE_COUNT; k++)
		if(inventory->devices[k].published_assigned
		   && inventory->devices[k].published_player == 0)
			return true;
	return false;
}

/* The title's join glyph: the offered device's A cell, or nothing. Returns
 * the drawn width (0 when there is no detected eligible device). */
static int gutil_join_glyph(int x, int y, int size) {
	int cell = gutil_join_offer_cell(gutil_inventory());
	return cell >= 0 ? gutil_prompt_glyph(x, y, size, cell) : 0;
}
static int gutil_join_glyph_width(int size) {
	return gutil_join_offer_cell(gutil_inventory()) >= 0 ? size : 0;
}

/* Glyph-to-label gap of the approved INVENTORY/MACHINE footers: 3 px, 6 px
 * for Close, which the design draws as a button with its own internal gap
 * (menus.html:29/33/35, Astra ui1). Every other prompt -- chest footers and
 * Sort (chests.html:12), options, video settings, sign controls -- keeps the
 * 4 px gap (GUTIL_MENU_HINT_GAP); Astra ui2 scoped it so. */
int gutil_footer_hint_gap(enum input_button b) {
	return b == IB_INVENTORY ? 6 : 3;
}

/* The width a menu hint DRAWS with the given glyph-to-label gap, so footers
 * can space and centre on measured prompts: a chord (modifier + "+" +
 * button) is size + size/2 + size = 80 px at the 32 px icon, not the 32 px
 * the old fixed 36/48 stepping assumed. */
int gutil_menu_hint_width_gap(const struct input_player_frame* input,
							  enum input_button b, const char* text, int gap) {
	int icon_size = 16 * GFX_GUI_SCALE;
	int text_size = 8 * GFX_GUI_SCALE;
	int glyph = 0;
	if(input && input->join_prompt) {
		if(b != IB_GUI_CLICK)
			return 0;
		text = "Press A to join";
		glyph = gutil_join_glyph_width(icon_size); /* = gutil_join_glyph */
		if(!glyph) /* no device: the text alone, no icon spacing */
			return gutil_font_width(text, text_size);
	} else if(input && b >= 0 && b < IB_COUNT) {
		glyph = gutil_prompt_glyph_width(input->glyphs[b], icon_size);
	}
	return glyph + gap + gutil_font_width(text, text_size);
}
int gutil_menu_hint_width_owned(const struct input_player_frame* input,
								enum input_button b, const char* text) {
	return gutil_menu_hint_width_gap(input, b, text, GUTIL_MENU_HINT_GAP);
}

void gutil_menu_hint_gap(const struct input_player_frame* input, int x, int y,
						 enum input_button b, const char* text, int gap) {
	if(input && input->join_prompt) {
		if(b != IB_GUI_CLICK)
			return;
		text = "Press A to join";
	}
	int icon_size = 16 * GFX_GUI_SCALE;
	int text_size = 8 * GFX_GUI_SCALE;
	int width = input && input->join_prompt ?
		gutil_join_glyph(x, y, icon_size) :
		input && b >= 0 && b < IB_COUNT ?
		gutil_prompt_glyph(x, y, icon_size, input->glyphs[b]) :
		0;
	if(input && input->join_prompt && !width)
		gap = 0; /* no detected device: the text alone, no icon spacing */
	gutil_text(x + width + gap, y + (icon_size - text_size) / 2, text, text_size,
			   true);
}

void gutil_menu_hint_owned(const struct input_player_frame* input, int x, int y,
						   enum input_button b, const char* text) {
	gutil_menu_hint_gap(input, x, y, b, text, GUTIL_MENU_HINT_GAP);
}

void gutil_menu_hint_player(unsigned player, int x, int y, enum input_button b,
	const char* text) {
	struct input_player_frame input;
	input_prompt_frame(player, &input);
	gutil_menu_hint_owned(&input, x, y, b, text);
}

/* Player 1's global screens; split panes call the _player/_owned forms. */
void gutil_menu_hint(int x, int y, enum input_button b, const char* text) {
	gutil_menu_hint_player(0, x, y, b, text);
}

/* ---- the hint row (see gui_util.h for the contract) ---------------------- */
int gutil_hint_row_margin(int width) {
	return width > 0 ? (width * 5 + 99) / 100 : 0;
}

/* The gameplay HUD's pane anchors (gui_util.h, A2 10-31). Pure geometry on
 * the hint-row constants, kept here beside gutil_hint_row_margin so the
 * container menus (container_menu.c's live hotbar row and hint band) carry no
 * link dependency on screen_ingame.c; screen_ingame.c draws to the same
 * expressions. Moved verbatim from screen_ingame.c (UI02 follow-up). */
bool screen_ingame_split_pane(int height) {
	return height <= SCREEN_INGAME_SPLIT_PANE_H;
}

struct gutil_button_bounds screen_ingame_row_band(int width, int height) {
	int margin = gutil_hint_row_margin(width);
	int bottom = height - (screen_ingame_split_pane(height) ?
		GUTIL_HINT_BOTTOM_SPLIT : GUTIL_HINT_BOTTOM_FULL);
	return (struct gutil_button_bounds) {margin, bottom - GUTIL_HINT_STRIP_H,
		width - 2 * margin, GUTIL_HINT_STRIP_H};
}

int screen_ingame_hotbar_top(int height, int scale) {
	return screen_ingame_row_band(0, height).y - SCREEN_INGAME_ROW_HOTBAR_GAP
		- 22 * scale;
}

/* Width gutil_prompt_glyph draws for `glyph` at `size`; 0 when undrawable. */
static int hint_glyph_width(int glyph, int size) {
	return gutil_prompt_glyph_width(glyph, size); /* wide PC caps: 2x */
}

/* Exclusive alpha right edges measured from the bundled 32 px cells.
 * PC wide cap includes both cells. Tests rescan the real PNGs so asset edits
 * cannot silently stale these metrics. Match the active A glyph's visible gap,
 * rounding to the nearest screen pixel (at most half a pixel of error). */
int gutil_hint_label_gap(int glyph) {
	static const uint8_t fallback[INPUT_GLYPH_CELLS] = {
		29, 29, 29, 29, 30, 29, 29, 29,
		29, 29, 29, 29, 29, 29, 29, 29,
		11, 29, 29, 29, 11, 11, 29, 29,
		32, 11, 11, 11, 11, 11, 11, 11,
		31, 29, 30, 25, 31, 31, 31, 30,
		31, 31, 29, 29, 11, 11, 11, 11,
		11, 11, 11, 11, 11, 11, 11, 11,
		11, 11, 11, 11, 11, 11, 11, 11,
	};
	static const uint8_t approved[INPUT_GLYPH_CELLS] = {
		26, 26, 26, 26, 26, 26, 26, 26,
		29, 26, 26, 26, 26, 26, 32, 32,
		29, 32, 32, 32, 0, 0, 32, 32,
		32, 32, 32, 32, 32, 32, 23, 32,
		31, 29, 30, 25, 31, 31, 31, 30,
		31, 31, 29, 29, 32, 64, 32, 29,
		29, 29, 11, 11, 11, 11, 11, 11,
		11, 11, 11, 11, 11, 11, 11, 11,
	};
	int modifier, button;
	if(!input_glyph_cells(glyph, &modifier, &button))
		return GUTIL_HINT_LABEL_GAP;
	const uint8_t* edges = gutil_glyph_texture(button) == &texture_approved_controls
		? approved : fallback;
	int cell = gutil_glyph_drawn_cell(button);
	if(!edges[cell])
		return GUTIL_HINT_LABEL_GAP; /* no visible art */
	int padding = (gutil_glyph_wide(button) ? 64 : 32) - edges[cell];
	int a_padding = 32 - (texture_approved_controls.data ? approved[0] : fallback[0]);
	return GUTIL_HINT_LABEL_GAP
		+ (int)floorf((a_padding - padding) * GUTIL_HINT_GLYPH / 32.0F + 0.5F);
}

/* Measures items[k] into `cell` with content starting at x = 0. Returns the
 * item's width, 0 when none of its roles has a drawable glyph. */
static int hint_measure(const struct input_player_frame* input,
						const struct gutil_hint_item* item, int k,
						bool picture, struct gutil_hint_cell* cell) {
	memset(cell, 0, sizeof(*cell));
	cell->item = k;
	cell->label = item->label ? item->label : "";
	int roles = item->role_count == 2 ? 2 : 1, at = 0;
	for(int r = 0; r < roles; r++) {
		enum input_button b = item->roles[r];
		if(!input || b < 0 || b >= IB_COUNT)
			continue;
		int w = hint_glyph_width(input->glyphs[b], GUTIL_HINT_GLYPH);
		if(!w)
			continue;
		if(cell->glyph_count)
			at += picture ? GUTIL_HINT_ROW_PAIR_GAP : GUTIL_HINT_PAIR_GAP;
		cell->glyph[cell->glyph_count] = input->glyphs[b];
		cell->glyph_x[cell->glyph_count] = at;
		cell->glyph_w[cell->glyph_count] = w;
		cell->glyph_count++;
		at += w;
	}
	if(!cell->glyph_count)
		return 0;
	cell->label_w = gutil_font_width(cell->label, GUTIL_HINT_TEXT);
	cell->label_x = at + (picture ? GUTIL_HINT_ROW_WORD_GAP /* pitch + 4 */
		: gutil_hint_label_gap(cell->glyph[cell->glyph_count - 1]));
	return cell->label_x + cell->label_w;
}

/* The frame a hint row is laid out in: where LEFT starts, the content room,
 * the span CENTRE (and the not-fits fallback) centres on, the strip's bottom
 * edge. The legacy entry derives it from the whole frame exactly as before;
 * the locked policy derives it from the pane's safe rectangle. */
struct hint_frame {
	int left, room, centre_x, centre_w, bottom;
	/* KIT (DESIGN-BUILD 11-22, hint style B): a split pane's words sit one
	 * row higher (pane base + 182), so the 2 px drop shadow stays on the
	 * glyph's centre line. Full screen is unchanged. */
	bool split;
	/* SPLITINV-MATCH: the locked menu rows use the approved pictures'
	 * spacing (GUTIL_HINT_ROW_*); the legacy entry (play HUD, title, death)
	 * keeps its own. */
	bool picture;
};

static void hint_omit(struct gutil_hint_row* out, int item) {
	if(out->omitted_count < GUTIL_HINT_ROW_MAX)
		out->omitted[out->omitted_count++] = item;
}

/* The locked policy's fail-safe for reserved cells that do not fit: drop the
 * label of cells[k] (glyph-only; the glyph extent becomes the cell width). */
static void hint_cell_glyph_only(struct gutil_hint_cell* cell, int* width) {
	int extent = 0;
	for(int g = 0; g < cell->glyph_count; g++)
		if(cell->glyph_x[g] + cell->glyph_w[g] > extent)
			extent = cell->glyph_x[g] + cell->glyph_w[g];
	cell->label = "";
	cell->label_w = 0;
	cell->label_x = extent;
	*width = extent;
}

static bool hint_row_fail_safe(struct gutil_hint_row* out, int count) {
	memset(out, 0, sizeof(*out));
	for(int k = 0; k < count; k++)
		hint_omit(out, k);
	return false;
}

/* `cap` limits the drawn cells (GUTIL_HINT_ROW_MAX = no extra limit, the
 * legacy row); `legends` (bit k = items[k]) marks legend items, reserved like
 * `keep` ones and never hit. With cap at the maximum and no legends (the
 * legacy entry) the layout is the original one, step for step.
 * `locked` = the locked policy (gutil_hint_row_layout_locked): reserved cells
 * that cannot fit fail safe instead of overflowing. The legacy entry passes
 * false, which keeps its original "draw every reserved cell anyway" step. */
static bool hint_row_layout_core(const struct input_player_frame* input,
								 const struct hint_frame* fr,
								 enum gutil_hint_align align,
								 const struct gutil_hint_item* items, int count,
								 int cap, unsigned legends, bool locked,
								 struct gutil_hint_row* out) {
	if(count > GUTIL_HINT_ROW_MAX)
		count = GUTIL_HINT_ROW_MAX;
	struct gutil_hint_cell cells[GUTIL_HINT_ROW_MAX];
	int widths[GUTIL_HINT_ROW_MAX], n = 0;
	for(int k = 0; k < count; k++) {
		int w = hint_measure(input, &items[k], k, fr->picture, &cells[n]);
		if(w > 0) {
			cells[n].legend = (legends >> k) & 1u;
			widths[n++] = w;
		} else {
			hint_omit(out, k);
		}
	}
	if(!n)
		return false;
	bool dropped[GUTIL_HINT_ROW_MAX] = {false};
	int room = fr->room;
	int gap;
	for(;;) {
		int sum = 0;
		for(int k = 0; k < n; k++)
			sum += widths[k];
		bool over_cap = n > cap;
		if(fr->picture && !over_cap && sum + (n - 1) * GUTIL_HINT_ROW_GAP <= room) {
			gap = GUTIL_HINT_ROW_GAP; /* the pictures' 22 px */
			out->fits = true;
			break;
		}
		if(!over_cap && sum + (n - 1) * GUTIL_HINT_GAP <= room) {
			gap = GUTIL_HINT_GAP;
			out->fits = true;
			break;
		}
		if(!over_cap && sum + (n - 1) * GUTIL_HINT_GAP_TIGHT <= room) {
			gap = GUTIL_HINT_GAP_TIGHT;
			out->fits = true;
			break;
		}
		/* drop the lowest priority droppable item; ties: the rightmost */
		int drop = -1;
		for(int k = 0; k < n; k++) {
			const struct gutil_hint_item* it = &items[cells[k].item];
			if(!it->keep && !cells[k].legend
			   && (drop < 0 || it->priority
								   <= items[cells[drop].item].priority))
				drop = k;
		}
		if(drop < 0 && locked) {
			/* Only reserved items remain and they do not fit. Over the cap
			 * nothing can help: fail safe. Otherwise shorten -- legends
			 * glyph-only first, then every reserved cell -- and retry. */
			if(over_cap)
				return hint_row_fail_safe(out, count);
			int victim = -1;
			for(int pass = 0; pass < 2 && victim < 0; pass++)
				for(int k = 0; k < n && victim < 0; k++)
					if(cells[k].label_w > 0 && (pass || cells[k].legend))
						victim = k;
			if(victim < 0)
				return hint_row_fail_safe(out, count);
			hint_cell_glyph_only(&cells[victim], &widths[victim]);
			out->labels_dropped = true;
			continue;
		}
		if(drop < 0) {
			/* LEGACY: only reserved items remain. Over the cap they are
			 * still all drawn (a reserved action is never hidden); the
			 * caller's row is then reported as not fitting. */
			gap = GUTIL_HINT_GAP_TIGHT;
			out->fits = false;
			break;
		}
		dropped[cells[drop].item] = true;
		for(int k = drop; k + 1 < n; k++) {
			cells[k] = cells[k + 1];
			widths[k] = widths[k + 1];
		}
		n--;
	}
	for(int k = 0; k < count; k++)
		if(dropped[k])
			hint_omit(out, k);
	int content = 0;
	for(int k = 0; k < n; k++)
		content += widths[k];
	content += (n - 1) * gap;
	int strip_w = content + 2 * GUTIL_HINT_PAD;
	int bottom = fr->bottom;
	/* centred as the pictures: the content starts at centre - content / 2 */
	int strip_x = align == GUTIL_HINT_ALIGN_CENTRE || !out->fits ?
		(fr->picture
			 ? fr->centre_x + fr->centre_w / 2 - content / 2 - GUTIL_HINT_PAD
			 : fr->centre_x + (fr->centre_w - strip_w) / 2)
		: fr->left;
	out->strip = (struct gutil_button_bounds) {
		strip_x, bottom - GUTIL_HINT_STRIP_H, strip_w, GUTIL_HINT_STRIP_H};
	out->glyph_y = out->strip.y + (GUTIL_HINT_STRIP_H - GUTIL_HINT_GLYPH) / 2;
	/* one centre line: Beta's letters are 7 rows (14 px at 16) tall */
	out->text_y = out->glyph_y + GUTIL_HINT_GLYPH / 2 - 7
		- (fr->split ? GUTIL_HINT_SPLIT_TEXT_UP : 0);
	out->gap = gap;
	out->count = n;
	int at = strip_x + GUTIL_HINT_PAD;
	for(int k = 0; k < n; k++) {
		struct gutil_hint_cell* c = &out->cells[k];
		*c = cells[k];
		for(int g = 0; g < c->glyph_count; g++)
			c->glyph_x[g] += at;
		c->label_x += at;
		c->rect = (struct gutil_button_bounds) {
			at, out->strip.y, widths[k], GUTIL_HINT_STRIP_H};
		at += widths[k] + gap;
	}
	return true;
}

bool gutil_hint_row_layout(const struct input_player_frame* input, int x,
						   int y, int width, int height, bool split,
						   enum gutil_hint_align align,
						   const struct gutil_hint_item* items, int count,
						   struct gutil_hint_row* out) {
	memset(out, 0, sizeof(*out));
	if(!items || count <= 0 || width <= 0 || height <= 0)
		return false;
	int margin = gutil_hint_row_margin(width);
	struct hint_frame fr = {
		.left = x + margin,
		.room = width - 2 * margin - 2 * GUTIL_HINT_PAD,
		.centre_x = x,
		.centre_w = width,
		.bottom = y + height
			- (split ? GUTIL_HINT_BOTTOM_SPLIT : GUTIL_HINT_BOTTOM_FULL),
		.split = split,
	};
	return hint_row_layout_core(input, &fr, align, items, count,
								GUTIL_HINT_ROW_MAX, 0u, false, out);
}

bool gutil_hint_row_layout_locked(const struct input_player_frame* input,
								  struct gutil_button_bounds safe, bool split,
								  enum gutil_hint_align align,
								  const struct gutil_hint_item* items,
								  int count, unsigned legends,
								  struct gutil_hint_row* out) {
	return gutil_hint_row_layout_locked_cap(input, safe, split, align, items,
		count, legends, split ? GUTIL_HINT_CAP_SPLIT : GUTIL_HINT_CAP_FULL, out);
}

bool gutil_hint_row_layout_locked_cap(const struct input_player_frame* input,
									  struct gutil_button_bounds safe, bool split,
									  enum gutil_hint_align align,
									  const struct gutil_hint_item* items,
									  int count, unsigned legends, int cap,
									  struct gutil_hint_row* out) {
	memset(out, 0, sizeof(*out));
	if(!items || count <= 0 || safe.width <= 0 || safe.height <= 0)
		return false;
	if(count > GUTIL_HINT_ROW_MAX)
		count = GUTIL_HINT_ROW_MAX;
	/* A strip that cannot stand inside the safe rectangle is never laid out
	 * outside it. */
	if(safe.height < GUTIL_HINT_STRIP_H
	   || safe.width < 2 * GUTIL_HINT_PAD + GUTIL_HINT_GLYPH)
		return hint_row_fail_safe(out, count);
	struct hint_frame fr = {
		.left = safe.x,
		.room = safe.width - 2 * GUTIL_HINT_PAD,
		.centre_x = safe.x,
		.centre_w = safe.width,
		.bottom = safe.y + safe.height,
		.split = split,
		.picture = true,
	};
	if(cap < 1 || cap > GUTIL_HINT_ROW_MAX)
		cap = split ? GUTIL_HINT_CAP_SPLIT : GUTIL_HINT_CAP_FULL;
	return hint_row_layout_core(input, &fr, align, items, count, cap, legends,
		true, out);
}

int gutil_hint_row_hit(const struct gutil_hint_row* row, float px, float py) {
	for(int k = 0; row && k < row->count; k++)
		if(!row->cells[k].legend
		   && gutil_button_hit(&row->cells[k].rect, px, py))
			return row->cells[k].item;
	return -1;
}

void gutil_hint_row_draw(const struct gutil_hint_row* row) {
	if(!row || row->count <= 0 || row->strip.width <= 0)
		return;
	/* No backing strip (maintainer 2026-10-31: it read as a grey bar on the
	 * TV). The strip rect still bounds layout and hit tests; glyphs and
	 * labels draw directly over the scene. The caller's blend state is not
	 * guaranteed here, so set it for the glyph alpha.
	 * KIT (DESIGN-BUILD 11-22, maintainer pick r20 "hint text B"): white
	 * words, and a solid black shadow GUTIL_HINT_SHADOW px down-right under
	 * the words AND the glyphs (was: the font's grey shadow under the words
	 * only). Layout and hit rectangles are untouched. */
	gfx_blending(MODE_BLEND);
	gfx_texture(true);
	for(int k = 0; k < row->count; k++) {
		const struct gutil_hint_cell* c = &row->cells[k];
		for(int g = 0; g < c->glyph_count; g++)
			gutil_prompt_glyph_gray(c->glyph_x[g] + GUTIL_HINT_SHADOW,
									row->glyph_y + GUTIL_HINT_SHADOW,
									GUTIL_HINT_GLYPH, c->glyph[g], 0);
		gutil_text_rgb(c->label_x + GUTIL_HINT_SHADOW,
					   row->text_y + GUTIL_HINT_SHADOW, c->label,
					   GUTIL_HINT_TEXT, false, 0, 0, 0);
		for(int g = 0; g < c->glyph_count; g++)
			gutil_prompt_glyph(c->glyph_x[g], row->glyph_y, GUTIL_HINT_GLYPH,
							   c->glyph[g]);
		gutil_text_rgb(c->label_x, row->text_y, c->label, GUTIL_HINT_TEXT,
					   false, 0xFF, 0xFF, 0xFF);
	}
}

/* ---- SPLITHUD-S: split PLAY HUD at Beta scale 1 (gui_util.h) ------------- */
void screen_ingame_split_hud_layout(int width, int height,
	struct screen_ingame_split_hud* out) {
	const int s = SCREEN_INGAME_SPLIT_S_SCALE;
	int left = (width - 182 * s) / 2;
	int top = height - SCREEN_INGAME_SPLIT_S_HOTBAR_UP;
	int margin = gutil_hint_row_margin(width);
	out->hotbar = (struct gutil_button_bounds) {left, top, 182 * s, 22 * s};
	/* Beta GuiIngame: the frame at (w/2-91-1 + 20k, h-22-1), items at
	 * (w/2-90 + 20k + 2, h-16-3) = bar + (3,3), hearts at h-32 = bar - 10
	 * (GuiIngame.java:53-54, :96-118, :140-146). */
	out->selection = (struct gutil_button_bounds) {left - s, top - s, 24 * s,
		24 * s};
	out->item = (struct gutil_button_bounds) {left + 3 * s, top + 3 * s, 16 * s,
		16 * s};
	out->slot_step = 20 * s;
	out->heart_x = left;
	out->heart_y = top - 10 * s;
	out->hint_x = margin;
	out->hint_glyph_y = height - SCREEN_INGAME_SPLIT_S_GLYPH_UP;
	/* one centre line with the 24 px cell: 8 px font, 7-row letters */
	out->hint_text_y = out->hint_glyph_y + (GUTIL_HINT_GLYPH - 8) / 2;
	out->hint_room = width - 2 * margin;
	/* Beta GuiIngame.java:58: drawTexturedModalRect(w/2 - 7, h/2 - 7, 0, 0,
	 * 16, 16), pane-local. */
	out->crosshair = (struct gutil_button_bounds) {width / 2 - 7 * s,
		height / 2 - 7 * s, 16 * s, 16 * s};
}

bool screen_ingame_split_play_pane(int height) {
	return screen_ingame_split_pane(height) || height < gfx_height();
}

bool gutil_hint_row_layout_split_s(const struct input_player_frame* input,
	int x, int glyph_y, int room, int cap, const struct gutil_hint_item* items,
	int count, struct gutil_hint_row* out) {
	memset(out, 0, sizeof(*out));
	if(!items || count <= 0 || room <= 0)
		return false;
	if(count > GUTIL_HINT_ROW_MAX)
		count = GUTIL_HINT_ROW_MAX;
	struct gutil_hint_cell cells[GUTIL_HINT_ROW_MAX];
	int widths[GUTIL_HINT_ROW_MAX], n = 0;
	for(int k = 0; k < count; k++) {
		struct gutil_hint_cell* c = &cells[n];
		memset(c, 0, sizeof(*c));
		c->item = k;
		c->label = items[k].label ? items[k].label : "";
		int roles = items[k].role_count == 2 ? 2 : 1, at = 0;
		for(int r = 0; r < roles; r++) {
			enum input_button b = items[k].roles[r];
			if(!input || b < 0 || b >= IB_COUNT)
				continue;
			int w = hint_glyph_width(input->glyphs[b], GUTIL_HINT_GLYPH);
			if(!w)
				continue;
			if(c->glyph_count)
				at += GUTIL_HINT_PAIR_GAP;
			c->glyph[c->glyph_count] = input->glyphs[b];
			c->glyph_x[c->glyph_count] = at;
			c->glyph_w[c->glyph_count] = w;
			c->glyph_count++;
			at += w;
		}
		if(!c->glyph_count) {
			hint_omit(out, k);
			continue;
		}
		c->label_w = gutil_font_width(c->label, SCREEN_INGAME_SPLIT_S_TEXT);
		c->label_x = at + SCREEN_INGAME_SPLIT_S_LABEL_GAP;
		widths[n++] = c->label_x + c->label_w;
	}
	if(!n)
		return false;
	bool dropped[GUTIL_HINT_ROW_MAX] = {false};
	out->fits = true;
	for(;;) {
		int sum = 0;
		for(int k = 0; k < n; k++)
			sum += widths[k];
		if(n <= cap && sum + (n - 1) * SCREEN_INGAME_SPLIT_S_HINT_GAP <= room)
			break;
		int drop = -1;
		for(int k = 0; k < n; k++) {
			const struct gutil_hint_item* it = &items[cells[k].item];
			if(!it->keep && (drop < 0 || it->priority
								<= items[cells[drop].item].priority))
				drop = k;
		}
		if(drop < 0) {
			out->fits = false; /* only kept items left: drawn anyway */
			break;
		}
		dropped[cells[drop].item] = true;
		for(int k = drop; k + 1 < n; k++) {
			cells[k] = cells[k + 1];
			widths[k] = widths[k + 1];
		}
		n--;
	}
	for(int k = 0; k < count; k++)
		if(dropped[k])
			hint_omit(out, k);
	out->glyph_y = glyph_y;
	out->text_y = glyph_y + (GUTIL_HINT_GLYPH - SCREEN_INGAME_SPLIT_S_TEXT) / 2;
	out->gap = SCREEN_INGAME_SPLIT_S_HINT_GAP;
	out->count = n;
	int at = x;
	for(int k = 0; k < n; k++) {
		struct gutil_hint_cell* c = &out->cells[k];
		*c = cells[k];
		for(int g = 0; g < c->glyph_count; g++)
			c->glyph_x[g] += at;
		c->label_x += at;
		c->rect = (struct gutil_button_bounds) {at, glyph_y, widths[k],
			GUTIL_HINT_GLYPH};
		at += widths[k] + SCREEN_INGAME_SPLIT_S_HINT_GAP;
	}
	out->strip = (struct gutil_button_bounds) {x, glyph_y,
		at - SCREEN_INGAME_SPLIT_S_HINT_GAP - x, GUTIL_HINT_GLYPH};
	return true;
}

void gutil_hint_row_draw_split_s(const struct gutil_hint_row* row) {
	if(!row || row->count <= 0 || row->strip.width <= 0)
		return;
	/* No backing (design S). Same blend bracket as gutil_hint_row_draw. */
	gfx_blending(MODE_BLEND);
	gfx_texture(true);
	for(int k = 0; k < row->count; k++) {
		const struct gutil_hint_cell* c = &row->cells[k];
		/* hard black (+1,+1) shadow under the glyph art and the word */
		for(int g = 0; g < c->glyph_count; g++)
			gutil_prompt_glyph_gray(c->glyph_x[g] + 1, row->glyph_y + 1,
									GUTIL_HINT_GLYPH, c->glyph[g], 0);
		gutil_text_rgb(c->label_x + 1, row->text_y + 1, c->label,
					   SCREEN_INGAME_SPLIT_S_TEXT, false, 0, 0, 0);
		for(int g = 0; g < c->glyph_count; g++)
			gutil_prompt_glyph(c->glyph_x[g], row->glyph_y, GUTIL_HINT_GLYPH,
							   c->glyph[g]);
		gutil_text_rgb(c->label_x, row->text_y, c->label,
					   SCREEN_INGAME_SPLIT_S_TEXT, false, 0xFF, 0xFF, 0xFF);
	}
}

/* Approved fixed-size notice artwork. One newest live card per owner. */
static void notice_solid(int x,int y,int w,int h,uint8_t r,uint8_t g,uint8_t b) {
 if(w>0&&h>0)gutil_texquad_col(x,y,0,0,0,0,w,h,r,g,b,255);
}
/* Approved battery glyph: 24x12 body (2 px outline, nub in the 4 px right
 * margin, a low-charge cell inside) -- menus.html:96, Astra ui1. On the
 * Beta-grey card A (10-31) the outline is dark (32) instead of white. */
static void notice_battery(int x,int y,uint8_t o) {
 gfx_texture(false);
 notice_solid(x,y,24,2,o,o,o);notice_solid(x,y+10,24,2,o,o,o);
 notice_solid(x,y+2,2,8,o,o,o);notice_solid(x+22,y+2,2,8,o,o,o);
 notice_solid(x+24,y+4,3,4,o,o,o);notice_solid(x+4,y+4,4,4,215,152,75);
 gfx_texture(true);
}
struct notice_layout {
 struct controller_card card;
 int confirm,cancel,font,pad,height,picture_width,picture_height,glyph_size,confirm_width,cancel_width,fixed,width,gap,label_gap;
};
static int notice_action_width(const char* label,int glyph,int font,int size,int label_gap) {
 int gw=gutil_prompt_glyph_width(glyph,size);
 return label[0]&&gw?gw+label_gap+gutil_font_width(label,font):0;
}
static bool s_notice_menu_ctx; /* toast-1030, set by gutil_notices_menu_context */
static bool s_notice_join_pane; /* r20 join-split, set by gutil_notices_join_pane */
static bool notice_layout(unsigned player,bool split,bool header,bool mini,struct notice_layout* l) {
 const struct input_inventory* inventory=gutil_inventory();if(!inventory)return false;
 ptime_t now=time_get();const struct input_connection_notice* notice=NULL;
 for(size_t k=0;k<INPUT_NOTICE_COUNT;k++) {
  const struct input_connection_notice* n=&inventory->notices[k];
  if(!input_notice_visible(n,player,now))continue;
  if(s_notice_menu_ctx&&n->event==CONTROLLER_EVENT_POINTER_LOST)continue; /* #02: menus have the D-pad */
  if(s_notice_join_pane&&n->event==CONTROLLER_EVENT_JOIN_OFFERED)continue; /* r20 join-split: the pane says it */
  if(!notice||time_reached(n->expires,notice->expires))notice=n;
 }
 if(!notice||!controller_card_build(notice,player,split,now,0,0,640,480,&l->card))return false;
 enum input_category family=notice->connected?notice->category:notice->previous_category;
 if(family!=INPUT_CAT_NUNCHUK&&family!=INPUT_CAT_CLASSIC_CONTROLLER&&family!=INPUT_CAT_GAMECUBE) {
  const struct input_device_status* device=input_inventory_device(inventory,input_notice_device(notice));
  if(device)family=device->published.category;
 }
 controller_card_name_join_target(&l->card,inventory);
 if(l->card.picture!=CONTROLLER_PICTURE_NONE&&l->card.picture!=CONTROLLER_PICTURE_BATTERY)
  l->card.picture=controller_picture_of(input_notice_device(notice),family);
 if((notice->event==CONTROLLER_EVENT_DETECTED||notice->event==CONTROLLER_EVENT_JOIN_CANCELLED)
    &&!gutil_player_one_assigned(inventory))
  l->card.action_confirm[0]='\0'; /* no P2 join before player 1 exists */
 /* An ACTIONABLE card (Join / Retry / Cancel) belongs to a device that is
  * here now: its A/B cells come from that device's published identity -- the
  * same derivation as the title's join glyph -- and without a detected
  * eligible device the card is suppressed, never drawn with a guessed family. */
 if(l->card.action_confirm[0]||l->card.action_cancel[0]) {
  l->confirm=gutil_detected_confirm_cell(inventory,input_notice_device(notice),false);
  if(l->confirm<0)return false;
 } else l->confirm=-1;
 l->cancel=l->confirm>=0?l->confirm+1:-1;
 /* Card A (maintainer pick 10-31, opus_variants.py card()): Beta grey 198,
  * 32 tall, pad 8, 16 px grey-40 text, 24 px mini picture / glyph / battery,
  * children 8 apart, every child on the card's one centre line. The compact
  * in-header and mini strips keep their approved sizes. */
 bool card=!header&&!mini;
 l->font=card?GUTIL_NOTICE_TEXT:12;l->pad=header?0:mini?6:8;l->height=mini?16:header?24:GUTIL_NOTICE_CARD_H;
 l->picture_height=mini?16:header?20:24;l->glyph_size=mini?16:24;
 l->gap=card?8:6;l->label_gap=card?4:2;
 l->picture_width=l->card.picture==CONTROLLER_PICTURE_BATTERY?(card?27:28):l->card.picture==CONTROLLER_PICTURE_NONE?0:mini?26:header?32:40;
 l->confirm_width=notice_action_width(l->card.action_confirm,l->confirm,l->font,l->glyph_size,l->label_gap);
 l->cancel_width=notice_action_width(l->card.action_cancel,l->cancel,l->font,l->glyph_size,l->label_gap);
 int children=1+(l->picture_width>0)+(l->confirm_width>0)+(l->cancel_width>0);
 l->fixed=l->pad*2+l->picture_width+l->confirm_width+l->cancel_width+(children-1)*l->gap;
 l->width=l->fixed+gutil_font_width(l->card.text,l->font);return true;
}
#define GUTIL_TEXT_LOG 160
static bool s_text_log_on;
static int s_text_log_n;
static struct { int x, y, w, h; } s_text_log[GUTIL_TEXT_LOG];

void gutil_text_log_begin(void) {
	s_text_log_on = true;
	s_text_log_n = 0;
}
void gutil_text_log_end(void) { s_text_log_on = false; }
void gutil_keepout(int x, int y, int w, int h) {
	if(!s_text_log_on || s_text_log_n >= GUTIL_TEXT_LOG || w <= 0 || h <= 0)
		return;
	s_text_log[s_text_log_n].x = x;
	s_text_log[s_text_log_n].y = y;
	s_text_log[s_text_log_n].w = w;
	s_text_log[s_text_log_n].h = h;
	s_text_log_n++;
}
void gutil_notices_menu_context(bool menu) { s_notice_menu_ctx = menu; }
void gutil_notices_join_pane(bool shown) { s_notice_join_pane = shown; }

int gutil_notice_spot_hits(int x, int y, int w, int h) {
	const int m = 4;
	int hits = 0;
	for(int k = 0; k < s_text_log_n; k++) {
		if(x - m < s_text_log[k].x + s_text_log[k].w
		   && s_text_log[k].x < x + w + m
		   && y - m < s_text_log[k].y + s_text_log[k].h
		   && s_text_log[k].y < y + h + m)
			hits++;
	}
	return hits;
}

bool gutil_notice_free_spot(int width, int height, int card_w, int card_h,
	int* x, int* y) {
	/* notice-spot-1031 (maintainer 10-31): ONE anchor, top-left, the same
	 * (24, 16) gameplay uses (design A, 10-31). A heading under it nudges the card DOWN to just
	 * below that heading, same left edge; the nudge stays in the top band. It
	 * never jumps to another corner or edge (the toast-1030 corner search put
	 * the title's card bottom-left: its logo keep-out covered both top
	 * corners). If no in-band spot clears the content, the anchor itself is
	 * used and false is returned. */
	(void)width;
	const int m = 4, left = GUTIL_NOTICE_ANCHOR_X, top = GUTIL_NOTICE_ANCHOR_Y;
	const int band = height / 4;
	*x = left;
	*y = top;
	for(int pass = 0; pass < GUTIL_TEXT_LOG; pass++) {
		int below = -1;
		for(int k = 0; k < s_text_log_n; k++) {
			if(left - m < s_text_log[k].x + s_text_log[k].w
			   && s_text_log[k].x < left + card_w + m
			   && *y - m < s_text_log[k].y + s_text_log[k].h
			   && s_text_log[k].y < *y + card_h + m) {
				int b = s_text_log[k].y + s_text_log[k].h + m;
				if(b > below)
					below = b;
			}
		}
		if(below < 0)
			return true;
		if(below + card_h > band)
			break;
		*y = below;
	}
	*y = top;
	return false;
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Headless suites: pretend a notice of this width is up (0 = real state). */
static int s_test_notice_width;
void gutil_test_force_notice_width(int width);
void gutil_test_force_notice_width(int width) { s_test_notice_width = width; }
#endif
int gutil_connection_notice_width(unsigned player,bool split,bool header) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
 if(s_test_notice_width>0&&!header)return s_test_notice_width;
#endif
 struct notice_layout l;return notice_layout(player,split,header,false,&l)?l.width:0;
}
static void notice_fit(char out[48],const char* src,int font,int width) {
 snprintf(out,48,"%s",src);
 if(gutil_font_width(out,font)<=width)return;
 int dots=gutil_font_width("...",font);if(width<dots){out[0]='\0';return;}
 size_t n=strlen(out);while(n&&gutil_font_width(out,font)>width-dots)out[--n]='\0';
 if(n+3<48)memcpy(out+n,"...",4);
}
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* notice-spot-1031 stress: the last card notice_draw painted. Card A (10-31)
 * appends every child's drawn box (picture/battery, text ink, glyphs, action
 * label ink) so a test can check the one-centre-line rule. */
struct gutil_test_notice_draw { int x, y, w, h; char text[48];
 int children; struct { int x, y, w, h; } child[8]; };
struct gutil_test_notice_draw gutil_test_last_notice;
static void notice_child(int x,int y,int w,int h) {
 if(gutil_test_last_notice.children<8)
  gutil_test_last_notice.child[gutil_test_last_notice.children++].x=x,
  gutil_test_last_notice.child[gutil_test_last_notice.children-1].y=y,
  gutil_test_last_notice.child[gutil_test_last_notice.children-1].w=w,
  gutil_test_last_notice.child[gutil_test_last_notice.children-1].h=h;
}
#else
#define notice_child(x,y,w,h) ((void)0)
#endif
/* Text whose letters' ink (7 of 8 font rows) is centred on `cy`. The compact
 * strips keep their historic (size-font)/2 placement. */
static int notice_text_y(int y,int height,int font,bool card) {
 return card?y+height/2-font*7/16:y+(height-font)/2;
}
static int notice_action(int x,int y,int height,const char* label,int glyph,int font,uint8_t ink,int size,int label_gap,bool card) {
 int gy=y+(height-size)/2;
 int used=gutil_prompt_glyph(x,gy,size,glyph);notice_child(x,gy,used,size);x+=used+label_gap;
 int ty=notice_text_y(y,height,font,card);
 gutil_text_rgb(x,ty,label,font,false,ink,ink,ink);
 notice_child(x,ty,gutil_font_width(label,font),font*7/8);
 return x+gutil_font_width(label,font);
}
static void notice_draw(unsigned player,bool split,int x,int y,int width,int height,bool header,bool mini) {
 struct notice_layout l;if(!notice_layout(player,split,header,mini,&l)||height<l.height||width<l.fixed)return;
 char text[48];notice_fit(text,l.card.text,l.font,width-l.fixed);
 int text_width=gutil_font_width(text,l.font),card_width=l.fixed+text_width;
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
 memset(&gutil_test_last_notice,0,sizeof(gutil_test_last_notice));
 gutil_test_last_notice.x=x;gutil_test_last_notice.y=y;
 gutil_test_last_notice.w=card_width;gutil_test_last_notice.h=l.height;
 snprintf(gutil_test_last_notice.text,sizeof(gutil_test_last_notice.text),"%s",l.card.text);
#endif
 bool card=!header&&!mini;
 uint8_t ink=header?64:card?GUTIL_NOTICE_INK:255;
 if(card) {
  /* Beta button look: 2 px near-black edge outside the card, grey 198 body,
   * 2 px light (white at alpha 153) top/left, 2 px dark (85) bottom/right */
  gfx_blending(MODE_BLEND);gfx_texture(false);
  notice_solid(x-2,y-2,card_width+4,l.height+4,17,17,17);
  notice_solid(x,y,card_width,l.height,198,198,198);
  gutil_texquad_col(x,y,0,0,0,0,card_width,2,255,255,255,153);
  gutil_texquad_col(x,y,0,0,0,0,2,l.height,255,255,255,153);
  notice_solid(x,y+l.height-2,card_width,2,85,85,85);
  notice_solid(x+card_width-2,y,2,l.height,85,85,85);
  gfx_texture(true);
 } else if(!header) {
  gfx_texture(false);notice_solid(x,y,card_width,l.height,44,43,39);
  notice_solid(x,y,card_width,1,148,145,138);notice_solid(x,y,1,l.height,148,145,138);
  notice_solid(x,y+l.height-1,card_width,1,21,20,18);notice_solid(x+card_width-1,y,1,l.height,21,20,18);gfx_texture(true);
 }
 int at=x+l.pad;
 if(l.picture_width) {
  if(l.card.picture==CONTROLLER_PICTURE_BATTERY) {
   notice_battery(at,y+(l.height-12)/2,card?32:255);notice_child(at,y+(l.height-12)/2,27,12);
  } else {
   gutil_controller_picture(at,y+(l.height-l.picture_height)/2,l.picture_width,l.picture_height,l.card.picture);
   notice_child(at,y+(l.height-l.picture_height)/2,l.picture_width,l.picture_height);
  }
  at+=l.picture_width+l.gap;
 }
 int ty=notice_text_y(y,l.height,l.font,card);
 gutil_text_rgb(at,ty,text,l.font,false,ink,ink,ink);notice_child(at,ty,text_width,l.font*7/8);at+=text_width;
 if(l.confirm_width)at=notice_action(at+l.gap,y,l.height,l.card.action_confirm,l.confirm,l.font,ink,l.glyph_size,l.label_gap,card);
 if(l.cancel_width)(void)notice_action(at+l.gap,y,l.height,l.card.action_cancel,l.cancel,l.font,ink,l.glyph_size,l.label_gap,card);
}
void gutil_connection_notices(unsigned player,bool split,int x,int y,int width,int height) {
 notice_draw(player,split,x+8,y+8,width-16,height-16,false,false);
}
void gutil_connection_notices_mini(unsigned player,bool split,int x,int y,int width,int height) {
 notice_draw(player,split,x,y,width,height,false,true);
}
void gutil_connection_notices_in_header(unsigned player,bool split,int x,int y,int width,int height) {
 notice_draw(player,split,x,y,width,height,true,false);
}

/* ---- UI card 10 r2: the light-card toast (gui_util.h). Additive: it reads
 * the same notice_layout as the cards above and paints with gutil_light_card;
 * nothing above this line changed. */
struct toast_layout {
 struct notice_layout n;
 bool two_line,tick;
 int height,pad,gap,font,picture_h,picture_w,glyph,confirm_w,cancel_w,tick_w,fixed,width,unit;
 const char* words;
};
static bool toast_layout(unsigned player,bool split,bool any_event,int height,struct toast_layout* t) {
 if(height<16||!notice_layout(player,split,false,false,&t->n))return false;
 enum controller_event event=t->n.card.event;
 bool actions=t->n.card.action_confirm[0]||t->n.card.action_cancel[0];
 t->tick=!actions&&(event==CONTROLLER_EVENT_CONNECTED||event==CONTROLLER_EVENT_RECONNECTED);
 if(!any_event&&!t->tick)return false;
 t->height=height;t->two_line=height>=40&&!actions;
 t->unit=t->two_line?2:1;t->tick_w=t->tick?8*t->unit:0;
 bool battery=t->n.card.picture==CONTROLLER_PICTURE_BATTERY;
 if(t->two_line) {
  t->pad=12;t->gap=12;t->font=GUTIL_TOAST_WORDS_SIZE;t->picture_h=height-16;
  t->words=event==CONTROLLER_EVENT_CONNECTED?"Controller connected"
   :event==CONTROLLER_EVENT_RECONNECTED?"Controller is back":t->n.card.text;
 } else {
  t->pad=6;t->gap=6;t->font=height>=24?GUTIL_NOTICE_TEXT:12;
  t->picture_h=height>=30?24:height-6;t->words=t->n.card.text;
 }
 t->picture_w=battery?27:t->n.card.picture==CONTROLLER_PICTURE_NONE?0
  :gutil_controller_picture_width(t->n.card.picture,t->picture_h);
 t->glyph=height>=26?24:height-2;
 t->confirm_w=t->two_line?0:notice_action_width(t->n.card.action_confirm,t->n.confirm,t->font,t->glyph,2);
 t->cancel_w=t->two_line?0:notice_action_width(t->n.card.action_cancel,t->n.cancel,t->font,t->glyph,2);
 int children=1+(t->picture_w>0)+(t->confirm_w>0)+(t->cancel_w>0)+(t->tick_w>0);
 t->fixed=t->pad*2+t->picture_w+t->confirm_w+t->cancel_w+t->tick_w+(children-1)*t->gap;
 if(t->two_line) {
  /* DESIGN-GAPS-2: the words' column runs from GUTIL_TOAST_TEXT_X to 8 px
   * before the tick (or to the right pad) */
  t->width=GUTIL_TOAST_W;
  t->fixed=(t->picture_w?GUTIL_TOAST_TEXT_X:14)+(t->tick?GUTIL_TOAST_TICK_RIGHT+8:14);
 } else t->width=t->fixed+gutil_font_width(t->words,t->font);
 return true;
}
int gutil_connection_toast_width(unsigned player,bool split,bool any_event,int height) {
 struct toast_layout t;return toast_layout(player,split,any_event,height,&t)?t.width:0;
}
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* The last toast gutil_connection_toast painted (headless suites; cleared by
 * the test). */
struct gutil_test_toast_draw { int x, y, w, h; bool two_line, tick; char name[16], words[48];
	int text_x, name_y, name_size, words_y, words_size; /* DESIGN-GAPS-2: where the two lines were drawn */ };
struct gutil_test_toast_draw gutil_test_last_toast;
#endif
/* The tick: two strokes of `u`-px squares in an 8u x 6u box. */
static void toast_tick(int x,int y,int u) {
 static const signed char at[7][2]={{0,2},{1,3},{2,4},{3,3},{4,2},{5,1},{6,0}};
 gfx_texture(false);
 for(int k=0;k<7;k++)notice_solid(x+at[k][0]*u,y+at[k][1]*u,2*u,2*u,26,132,52); /* the pictures' tick green */
 gfx_texture(true);
}
bool gutil_connection_toast(unsigned player,bool split,bool any_event,int x,int y,int width,int height) {
 struct toast_layout t;
 if(!toast_layout(player,split,any_event,height,&t)||width<t.fixed)return false;
 int w=t.width<width?t.width:width;
 char words[48];
 if(t.two_line) {
  /* both lines share the column between the picture and the tick */
  int room=w-t.fixed;
  notice_fit(words,t.words,t.font,room);
 } else {
  notice_fit(words,t.words,t.font,width-t.fixed);
  w=t.fixed+gutil_font_width(words,t.font);
 }
 struct gutil_button_bounds card={x,y,w,height};
 gfx_blending(MODE_BLEND);
 gutil_light_card(&card);
 int at=x+t.pad;
 if(t.two_line) {
  /* DESIGN-GAPS-2 (bC-fable-toast-connected.png, card()): the silhouette
   * centred in the 44 px column 14 px in; "Player N" 20 px and the words
   * 14 px from x + 70 */
  if(t.n.card.picture==CONTROLLER_PICTURE_BATTERY)notice_battery(x+14+(44-27)/2,y+(height-12)/2,32);
  else if(t.picture_w)gutil_controller_silhouette_centred(x+14,y,44,height,t.n.card.picture);
  at=x+(t.picture_w?GUTIL_TOAST_TEXT_X:14);
  char name[16];snprintf(name,sizeof name,"Player %u",player+1);
  uint8_t who[3];gutil_player_label_rgb(who); /* blue, or the pack's ink on a dark box */
  gutil_text_rgb(at,y+GUTIL_TOAST_NAME_Y,name,GUTIL_TOAST_NAME_SIZE,false,who[0],who[1],who[2]);
  gutil_text_rgb(at,y+GUTIL_TOAST_WORDS_Y,words,t.font,false,GUTIL_INK_RGB);
 } else if(t.picture_w) {
  if(t.n.card.picture==CONTROLLER_PICTURE_BATTERY)notice_battery(at,y+(height-12)/2,32);
  else gutil_controller_picture(at,y+(height-t.picture_h)/2,t.picture_w,t.picture_h,t.n.card.picture);
  at+=t.picture_w+t.gap;
 }
 if(!t.two_line) {
  gutil_text_rgb(at,notice_text_y(y,height,t.font,true),words,t.font,false,GUTIL_INK_RGB);
  at+=gutil_font_width(words,t.font);
  if(t.confirm_w)at=notice_action(at+t.gap,y,height,t.n.card.action_confirm,t.n.confirm,t.font,0x40,t.glyph,2,true);
  if(t.cancel_w)(void)notice_action(at+t.gap,y,height,t.n.card.action_cancel,t.n.cancel,t.font,0x40,t.glyph,2,true);
 }
 if(t.tick_w&&t.two_line)toast_tick(x+w-GUTIL_TOAST_TICK_RIGHT,y+GUTIL_TOAST_TICK_Y,t.unit);
 else if(t.tick_w)toast_tick(x+w-t.pad-t.tick_w,y+(height-6*t.unit)/2,t.unit);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
 gutil_test_last_toast=(struct gutil_test_toast_draw){x,y,w,height,t.two_line,t.tick_w>0,"","",
  t.two_line?x+(t.picture_w?GUTIL_TOAST_TEXT_X:14):0,t.two_line?y+GUTIL_TOAST_NAME_Y:0,
  t.two_line?GUTIL_TOAST_NAME_SIZE:0,t.two_line?y+GUTIL_TOAST_WORDS_Y:0,t.two_line?t.font:0};
 if(t.two_line)snprintf(gutil_test_last_toast.name,sizeof gutil_test_last_toast.name,"Player %u",player+1);
 snprintf(gutil_test_last_toast.words,sizeof gutil_test_last_toast.words,"%s",words);
#endif
 return true;
}
bool gutil_connection_toast_top(unsigned player,bool split,int width,int height,bool draw,
 struct gutil_button_bounds* out) {
 int w=gutil_connection_toast_width(player,split,false,GUTIL_TOAST_H);
 if(out)*out=(struct gutil_button_bounds){0,0,0,0};
 if(w<=0)return false;
 int side=gutil_hint_row_margin(width);
 if(w>width-2*side)w=width-2*side;
 struct gutil_button_bounds r={(width-w)/2,
  screen_ingame_split_pane(height)?GUTIL_TOAST_TOP_SPLIT:GUTIL_TOAST_TOP_FULL,w,GUTIL_TOAST_H};
 if(draw&&!gutil_connection_toast(player,split,false,r.x,r.y,r.width,r.height))return false;
 if(out)*out=r;
 return true;
}

/* ---- KIT, wave 2: the lost-controller card's pieces (gui_util.h) -------- */
struct gutil_button_bounds gutil_picture_frame_inner(
	const struct gutil_button_bounds* frame, int picture) {
	struct gutil_button_bounds none = {0, 0, 0, 0};
	if(!frame)
		return none;
	/* DESIGN-GAPS-2: the silhouette at its own size, centred both ways (the
	 * pictures' badge(): x + (54 - w) // 2, y + (48 - h) // 2), for EVERY
	 * family. Since maintainer call 6 the art (at most 37 x 28) sits fully
	 * inside the frame's 6 px edge bands, and the fit rule says so again:
	 * round 2's rule had to let the 44 px Classic / GameCube art lie over
	 * the bands, round 1's refused it (an empty frame). */
	int w, h;
	if(!gutil_controller_silhouette_size(picture, &w, &h)
	   || w > frame->width - 12 || h > frame->height - 12)
		return none;
	return (struct gutil_button_bounds) {frame->x + (frame->width - w) / 2,
										 frame->y + (frame->height - h) / 2,
										 w, h};
}
void gutil_picture_frame(const struct gutil_button_bounds* frame, int picture) {
	if(!frame || frame->width <= 0 || frame->height <= 0)
		return;
	gutil_light_card(frame);
	struct gutil_button_bounds in = gutil_picture_frame_inner(frame, picture);
	if(in.width > 0)
		gutil_controller_silhouette(in.x, in.y, picture);
}
bool gutil_reconnect_hint_layout(enum input_category family,
								 struct gutil_button_bounds safe, bool split,
								 struct gutil_hint_row* out) {
	if(out)
		memset(out, 0, sizeof(*out));
	if(!out || family == INPUT_CAT_GAMECUBE)
		return false;
	/* A frame that carries only the Remote's two fixed buttons. */
	struct input_player_frame remote;
	memset(&remote, 0, sizeof(remote));
	remote.connected = true;
	remote.category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++)
		remote.glyphs[b] = -1;
	remote.glyphs[IB_GUI_LEFT] = GUTIL_GLYPH_REMOTE_1;
	remote.glyphs[IB_GUI_RIGHT] = GUTIL_GLYPH_REMOTE_2;
	const struct gutil_hint_item item = {
		{IB_GUI_LEFT, IB_GUI_RIGHT}, 2, "Reconnect", 0, true};
	return gutil_hint_row_layout_locked(&remote, safe, split,
										GUTIL_HINT_ALIGN_CENTRE, &item, 1, 1u,
										out);
}

bool gutil_menu_pointer_focus(struct gutil_menu_focus* focus, bool valid,
							  float x, float y, bool navigating) {
	if(!valid) {
		focus->pointer_valid = false;
		focus->pointer_owner = false;
		if(navigating)
			focus->initialized = true;
		return false;
	}
	if(!focus->pointer_valid) {
		focus->pointer_owner = !focus->initialized;
		focus->initialized = true;
		focus->x = x;
		focus->y = y;
	}
	float dx = x - focus->x, dy = y - focus->y;
	float threshold = GUTIL_MENU_POINTER_JITTER;
	if(navigating)
		focus->pointer_owner = false;
	else if(dx * dx + dy * dy >= threshold * threshold)
		focus->pointer_owner = true;
	if(navigating || focus->pointer_owner) {
		focus->x = x;
		focus->y = y;
	}
	focus->pointer_valid = true;
	return focus->pointer_owner;
}

bool gutil_menu_pointer_arrived(struct gutil_menu_arrival* arrival, bool valid,
								float x, float y, bool navigating) {
	if(navigating)
		arrival->arrived = false;
	if(!valid) {
		arrival->pointer_valid = false;
		return false;
	}
	if(!arrival->pointer_valid && !navigating) {
		float dx = x - arrival->x, dy = y - arrival->y;
		float threshold = GUTIL_MENU_POINTER_JITTER;
		if(!arrival->seen || dx * dx + dy * dy >= threshold * threshold)
			arrival->arrived = true;
	}
	arrival->seen = true;
	arrival->pointer_valid = true;
	arrival->x = x;
	arrival->y = y;
	return arrival->arrived;
}

/* Astra ruling 2's pure activation decision, extended by ruling 5 D2 for a
 * stationary pointer after directional input. gui_util.h carries the full
 * contract. This function reads only the caller's current state; the focus
 * helper owns the movement threshold and the caller maintains origin. */
struct gutil_menu_decision
gutil_menu_activate_decide(struct gutil_menu_activate_state in) {
	struct gutil_menu_decision out = {
		.action = GUTIL_MENU_NOTHING,
		.target = GUTIL_MENU_TARGET_NONE,
		.selected = in.selected,
		.selection_origin = in.selection_origin,
	};
	if(!in.pressed)
		return out; /* no fresh edge: the caller's re-arm has not opened yet */
	if(in.navigated)
		return out; /* R-B: this frame already moved the highlight */

	/* Astra ruling 5 D2: a direction press wins over a sprite resting on
	 * another enabled target. gutil_menu_pointer_focus changes the selection
	 * origin back to POINTER only after real movement (its 4 GUI-unit
	 * threshold), so this branch remains stable through IR jitter. A disabled
	 * hovered target still consumes the press under ruling 2 item 2. */
	/* Astra D2-destructive ruling (option B, 2026-09-24): a destructive
	 * confirmation does NOT take this branch -- the mismatch falls through
	 * to rule (1)'s FOCUS_ONLY, which executes neither answer, and only a
	 * later fresh press with hovered == selected activates. */
	if(!in.destructive_dialog
	   && in.pointer_valid && in.hovered != GUTIL_MENU_TARGET_NONE
	   && in.hovered_enabled && in.hovered != in.selected
	   && in.selection_origin == GUTIL_MENU_ORIGIN_DIRECTIONAL) {
		if(in.selected != GUTIL_MENU_TARGET_NONE && in.selected_enabled) {
			out.action = GUTIL_MENU_ACTIVATE;
			out.target = in.selected;
		}
		return out;
	}

	if(in.pointer_valid && in.hovered != GUTIL_MENU_TARGET_NONE) {
		/* (1) */
		if(!in.hovered_enabled)
			return out; /* consumed; never a fallback to `selected` */
		if(in.hovered == in.selected) {
			out.action = GUTIL_MENU_ACTIVATE;
			out.target = in.hovered;
			return out;
		}
		/* ui-build-1026 T01: a select-only list ROW chooses on ONE click.
		 * Its activation is itself just a selection (Load: select + focus
		 * Play; Packs: select the pack), so no fresh-press safety is lost --
		 * Play/Apply/Delete still need their own press with the sprite on
		 * them. A destructive confirmation keeps ruling B's FOCUS_ONLY.
		 * Selection and origin are left to the caller's activate handler,
		 * like every other ACTIVATE. */
		if(in.hovered_selects_only && !in.destructive_dialog) {
			out.action = GUTIL_MENU_ACTIVATE;
			out.target = in.hovered;
			return out;
		}
		out.action = GUTIL_MENU_FOCUS_ONLY;
		out.target = in.hovered;
		out.selected = in.hovered;
		out.selection_origin = GUTIL_MENU_ORIGIN_POINTER;
		return out;
	}

	/* (2), R-A + R-E: with the sprite on NO control, only a selection the
	 * player moved to with a direction press is activatable. A POINTER-armed
	 * one is what the pointer itself chose (A6-1); a DEFAULT one is what the
	 * screen chose, and firing it on a background click discarded a
	 * sub-editor's typing (A9-2). */
	if(in.pointer_valid
	   && in.selection_origin != GUTIL_MENU_ORIGIN_DIRECTIONAL)
		return out;

	if(in.selected == GUTIL_MENU_TARGET_NONE || !in.selected_enabled)
		return out;

	/* R-D: a destructive selection needs the player to have MEANT it. The
	 * hover branch above already returned for a sprite resting on it, so
	 * reaching here with a destructive selection means the sprite is NOT on
	 * it -- and then only a direction press is intent. */
	if(in.selected_destructive
	   && in.selection_origin != GUTIL_MENU_ORIGIN_DIRECTIONAL)
		return out;

	/* (2) directional half, and (3): the highlighted target. */
	out.action = GUTIL_MENU_ACTIVATE;
	out.target = in.selected;
	return out;
}

int gutil_menu_repeat_step(struct gutil_menu_repeat* repeat, int direction,
						   float dt) {
	if(!direction) {
		*repeat = (struct gutil_menu_repeat) {0};
		return 0;
	}
	if(direction != repeat->direction) {
		repeat->direction = direction;
		repeat->remaining = 0.35F;
		return direction;
	}
	if(isfinite(dt) && dt > 0.0F)
		repeat->remaining -= dt;
	if(repeat->remaining > 0.0F)
		return 0;
	repeat->remaining = 0.1F;
	return direction;
}

/* controls.png is a 256-square, eight-column atlas of 32px cells. */
int gutil_control_icon_owned(const struct input_player_frame* input, int height,
							 int x, enum input_button b, const char* str) {
	if(!input || b < 0 || b >= IB_COUNT)
		return 0;
	if(input->join_prompt) {
		if(b != IB_GUI_CLICK)
			return 0;
		str = "Press A to join";
	} else if(input->glyphs[b] < 0)
		return 0;
	int scale = 16 * GFX_GUI_SCALE, text_scale = 5 * GFX_GUI_SCALE;
	int y = height - scale * 8 / 5;
	int width = input->join_prompt ? gutil_join_glyph(x, y, scale) :
		gutil_prompt_glyph(x, y, scale, input->glyphs[b]);
	/* A join prompt with no detected device is text only: no icon spacing. */
	int lead = width ? text_scale / 2 : 0;
	gutil_text(x + width + lead, y + (scale - text_scale) / 2, str,
			   text_scale, true);
	return width + lead + text_scale / 2 + gutil_font_width(str, text_scale);
}

/* Astra ruling 6 (push-0921 A19). See gui_util.h for the contract and why the
 * hint is text-only. The text is the MENU font at the size every other menu
 * label uses (8 units = 16 px at scale 2), centred horizontally on the screen
 * and vertically in the band, so it can never touch the list viewport above it
 * or the strip below it. */
struct gutil_button_bounds gutil_menu_nav_hint_rect(int width, int strip_top,
													const char* text) {
	int size = 8 * GFX_GUI_SCALE;
	int band = GUTIL_MENU_NAV_HINT_BAND;
	if(!text || !text[0])
		return (struct gutil_button_bounds) {0, 0, 0, 0};
	int w = gutil_font_width(text, size);
	return (struct gutil_button_bounds) {(width - w) / 2,
										 strip_top - band + (band - size) / 2,
										 w, size};
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* See gui_util.h: the draw observer (review A20-2). Test builds only. */
static unsigned nav_hint_draws;
static char nav_hint_drawn[32];
static struct gutil_button_bounds nav_hint_drawn_rect;

void gutil_menu_nav_hint_observe_reset(void) {
	nav_hint_draws = 0;
	nav_hint_drawn[0] = '\0';
	nav_hint_drawn_rect = (struct gutil_button_bounds) {0, 0, 0, 0};
}

unsigned gutil_menu_nav_hint_observed(char* text, size_t cap,
									  struct gutil_button_bounds* r) {
	if(text && cap)
		snprintf(text, cap, "%s", nav_hint_drawn);
	if(r)
		*r = nav_hint_drawn_rect;
	return nav_hint_draws;
}
#endif

void gutil_menu_nav_hint(int width, int strip_top, const char* text) {
	struct gutil_button_bounds r
		= gutil_menu_nav_hint_rect(width, strip_top, text);
	if(r.width <= 0)
		return;
	gutil_text(r.x, r.y, text, 8 * GFX_GUI_SCALE, true);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	/* AFTER the draw, not instead of it: what this records is the text and
	 * rect that went to gutil_text on this frame. */
	nav_hint_draws++;
	snprintf(nav_hint_drawn, sizeof(nav_hint_drawn), "%s", text);
	nav_hint_drawn_rect = r;
#endif
}

int gutil_control_icon_player(unsigned player, int x, enum input_button b,
	const char* str) {
	struct input_player_frame input;
	input_prompt_frame(player, &input);
	return gutil_control_icon_owned(&input, gfx_height(), x, b, str);
}

int gutil_control_icon(int x, enum input_button b, const char* str) {
	return gutil_control_icon_player(0, x, b, str);
}

void gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy, int width,
					   int height, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	gfx_draw_quads(
		4,
		(int16_t[]) {x, y, -2, x + width, y, -2, x + width, y + height, -2, x,
					 y + height, -2},
		(uint8_t[]) {r, g, b, a, r, g, b, a, r, g, b, a, r, g, b, a},
		(uint16_t[]) {tx, ty, tx + sx, ty, tx + sx, ty + sy, tx, ty + sy});
}

void gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int width,
				   int height) {
	gutil_texquad_col(x, y, tx, ty, sx, sy, width, height, 0xFF, 0xFF, 0xFF,
					  0xFF);
}

void gutil_texquad_rt(int x, int y, int tx, int ty, int sx, int sy, int width,
					  int height) {
	gfx_draw_quads(
		4,
		(int16_t[]) {x, y, -2, x + width, y, -2, x + width, y + height, -2, x,
					 y + height, -2},
		(uint8_t[]) {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
					 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
		(uint16_t[]) {tx, ty + sy, tx, ty, tx + sx, ty, tx + sx, ty + sy});
}

void gutil_texquad_rt_any(int x, int y, float angle, int tx, int ty, int sx,
						  int sy, float width, float height) {
	width *= 0.707107F; // 1 / sqrt(2)
	height *= 0.707107F;
	angle -= glm_rad(45.0F);

	gfx_draw_quads(
		4,
		(int16_t[]) {x + sinf(angle) * width, y - cosf(angle) * height, -2,
					 x + cosf(angle) * width, y + sinf(angle) * height, -2,
					 x - sinf(angle) * width, y + cosf(angle) * height, -2,
					 x - cosf(angle) * width, y - sinf(angle) * height, -2},
		(uint8_t[]) {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
					 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
		(uint16_t[]) {tx, ty, tx + sx, ty, tx + sx, ty + sy, tx, ty + sy});
}

void gutil_bg() {
	gfx_bind_texture(&texture_terrain);

	int scale = 16 * 4;
	int cx = (gfx_width() + scale - 1) / scale;
	int cy = (gfx_height() + scale - 1) / scale;

	uint8_t tex = tex_atlas_lookup(TEXAT_DIRT);

	uint8_t s = TEX_OFFSET(TEXTURE_X(tex));
	uint8_t t = TEX_OFFSET(TEXTURE_Y(tex));

	for(int y = 0; y < cy; y++) {
		for(int x = 0; x < cx; x++) {
			gutil_texquad_col(x * scale, y * scale, s, t, 16, 16, scale, scale,
							  0x40, 0x40, 0x40, 0xFF);
		}
	}
}

static uint8_t font_char_width[256];

void gutil_reset_font(struct tex_gfx* tex) {
	assert(tex);

	int char_width = tex->width / 16;
	int char_height = tex->height / 16;

	/* [FontRenderer.java:34-60] Beta scans each cell from its RIGHT edge for
	 * the last column with any pixel whose blue byte (`getRGB & 255`) is
	 * non-zero, and sets charWidth = lastColumn + 2 (an empty cell: -1 + 2 =
	 * 1). Atlas cell 32, the space, is forced to lastColumn 2, so a space
	 * advances 4 [:55-59]. Callers here advance by font_char_width + 1 in
	 * native 8-unit cells, so the table holds lastColumn + 1 (scaled for
	 * packs whose cells are wider than 8 px; Beta 1.7.3 itself only reads
	 * 8-px cells) and the space holds 3. PARITY-TEXT: the old left-to-right
	 * scan stopped at the first empty column, and the space held 4 (an
	 * advance of 5, 1 px wider than Beta per space). */
	for(int y = 0; y < 16; y++) {
		for(int x = 0; x < 16; x++) {
			int last = -1;

			for(int i = char_width - 1; i >= 0 && last < 0; i--) {
				for(int j = 0; j < char_height; j++) {
					uint8_t col[4];
					tex_gfx_lookup(tex, x * char_width + i, y * char_height + j,
								   col);

					if(col[2]) {
						last = i;
						break;
					}
				}
			}

			font_char_width[x + y * 16] = (last + 1) * 8 / char_width;
		}
	}

	font_char_width[' '] = 3;
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Headless suites have no font texture: give them metrics to measure with. */
void gutil_test_set_font_widths(const uint8_t widths[256]);
void gutil_test_set_font_widths(const uint8_t widths[256]) {
	memcpy(font_char_width, widths, 256);
}
#endif

const uint8_t* gutil_font_glyph_widths(void) {
	return font_char_width;
}

/* Beta colour codes (beta_text_color.h): 0xA7 skips itself and the next
 * char [FontRenderer.java:190-191 getStringWidth]; a lone trailing 0xA7
 * adds nothing. */
int gutil_font_width(const char* str, int scale) {
	int x = 0;

	for(; *str; str++) {
		if(*str == BETA_TEXT_SECTION) {
			if(str[1])
				str++;
			continue;
		}
		x += (font_char_width[(unsigned char)*str] + 1) * scale / 8;
	}

	return x;
}

void gutil_text_rgba(int x, int y, const char* str, int scale, bool shadow,
					 uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	if(s_text_log_on && str && str[0])
		gutil_keepout(x, y, gutil_font_width(str, scale) + (shadow ? scale / 8 : 0),
					  scale + (shadow ? scale / 8 : 0));
	gfx_bind_texture(&texture_font);

	uint8_t cr = r, cg = g, cb = b;
	/* Shadow of the explicit base colour: (c & 0xFC) >> 2
	 * [FontRenderer.java:127-131]. */
	uint8_t sr = beta_text_shadow_channel(r), sg = beta_text_shadow_channel(g),
			sb = beta_text_shadow_channel(b);

	/* [FontRenderer.java:147-161 renderString]: while a 0xA7 has a next
	 * char, it and its selector switch colour (upper case selects too, an
	 * unknown selector is 15/white) and draw nothing. The shadow pass calls
	 * list index + 16 (its own table entry, :83-106 -- gold's shadow gets no
	 * boost). The lists are glColor3f, which sets alpha to 1.0, so text after
	 * a code is opaque whatever `a` the caller faded to. A lone trailing 0xA7
	 * is not in font.txt and draws nothing. */
	for(; *str; str++) {
		if(*str == BETA_TEXT_SECTION) {
			if(str[1]) {
				int code = beta_text_code_index(str[1]);
				uint8_t rgb[3];
				beta_text_code_rgb(code, false, rgb);
				cr = rgb[0];
				cg = rgb[1];
				cb = rgb[2];
				beta_text_code_rgb(code, true, rgb);
				sr = rgb[0];
				sg = rgb[1];
				sb = rgb[2];
				a = 0xFF;
				str++;
			}
		} else {
			/* The atlas is byte-indexed; signed char must never index it. */
			unsigned char glyph = (unsigned char)*str;
			uint8_t tex_x = glyph % 16 * 16;
			uint8_t tex_y = glyph / 16 * 16;
			uint8_t width = (font_char_width[glyph] + 1) * scale / 8;

			if(shadow) {
				gfx_draw_quads(
					4,
					(int16_t[]) {x + scale / 8, y + scale / 8, -2,
								 x + scale + scale / 8, y + scale / 8, -2,
								 x + scale + scale / 8, y + scale + scale / 8,
								 -2, x + scale / 8, y + scale + scale / 8, -2},
					(uint8_t[]) {sr, sg, sb, a, sr, sg, sb, a,
								 sr, sg, sb, a, sr, sg, sb, a},
					(uint16_t[]) {tex_x, tex_y, tex_x + 16, tex_y, tex_x + 16,
								  tex_y + 16, tex_x, tex_y + 16});
			}

			gfx_draw_quads(
				4,
				(int16_t[]) {x, y, -1, x + scale, y, -1, x + scale, y + scale,
							 -1, x, y + scale, -1},
				(uint8_t[]) {cr, cg, cb, a, cr, cg, cb, a,
							 cr, cg, cb, a, cr, cg, cb, a},
				(uint16_t[]) {tex_x, tex_y, tex_x + 16, tex_y, tex_x + 16,
							  tex_y + 16, tex_x, tex_y + 16});

			x += width;
		}
	}
}

void gutil_text_rgb(int x, int y, const char* str, int scale, bool shadow,
					uint8_t r, uint8_t g, uint8_t b) {
	gutil_text_rgba(x, y, str, scale, shadow, r, g, b, 0xFF);
}

void gutil_text(int x, int y, const char* str, int scale, bool shadow) {
	// White base = Beta colour 15 (beta_text_color.h), the old hardcoded default.
	gutil_text_rgb(x, y, str, scale, shadow, 0xFF, 0xFF, 0xFF);
}

void gutil_text_rot(int anchor_x, int anchor_y, const char* str, int scale,
					float angle_deg, bool shadow, uint8_t r, uint8_t g,
					uint8_t b) {
	gutil_text_rot_zoom(anchor_x, anchor_y, str, scale, angle_deg, 1.0F, shadow, r, g, b);
}

void gutil_text_rot_zoom(int anchor_x, int anchor_y, const char* str, int scale,
					float angle_deg, float zoom, bool shadow, uint8_t r, uint8_t g,
					uint8_t b) {
	gfx_bind_texture(&texture_font);

	float a = glm_rad(angle_deg);
	float ca = cosf(a), sa = sinf(a);
	float ox = -(float)gutil_font_width(str, scale) / 2.0f;
	float oy = -(float)scale;
	float sh = (float)scale / 8.0f; /* the in-matrix shadow offset */
	uint8_t sr = beta_text_shadow_channel(r), sg = beta_text_shadow_channel(g),
			sb = beta_text_shadow_channel(b);

	for(; *str; str++) {
		/* [FontRenderer.java:147-161 renderString], as gutil_text_rgba: a
		 * 0xA7 with a next char switches colour (and its shadow entry) and
		 * DRAWS NOTHING; a lone trailing 0xA7 is not in font.txt and draws
		 * nothing. gutil_font_width gives both zero width
		 * [getStringWidth:183-202], so measuring and drawing now agree --
		 * before, the code bytes were drawn as glyphs past the measured
		 * width (TITLE-Q r3, Astra r2 blocker: a coded splash left the
		 * screen). */
		if(*str == BETA_TEXT_SECTION) {
			if(str[1]) {
				int code = beta_text_code_index(str[1]);
				uint8_t rgb[3];
				beta_text_code_rgb(code, false, rgb);
				r = rgb[0];
				g = rgb[1];
				b = rgb[2];
				beta_text_code_rgb(code, true, rgb);
				sr = rgb[0];
				sg = rgb[1];
				sb = rgb[2];
				str++;
			}
			continue;
		}
		unsigned char glyph = (unsigned char)*str;
		uint8_t tex_x = glyph % 16 * 16;
		uint8_t tex_y = glyph / 16 * 16;
		int width = (font_char_width[glyph] + 1) * scale / 8;

		for(int pass = shadow ? 0 : 1; pass < 2; pass++) {
			float px = pass == 0 ? ox + sh : ox;
			float py = pass == 0 ? oy + sh : oy;
			int16_t z = pass == 0 ? -2 : -1;
			uint8_t cr = pass == 0 ? sr : r;
			uint8_t cg = pass == 0 ? sg : g;
			uint8_t cb = pass == 0 ? sb : b;
			float lx[4] = {px, px + scale, px + scale, px};
			float ly[4] = {py, py, py + scale, py + scale};
			int16_t v[12];
			for(int k = 0; k < 4; k++) {
				v[k * 3 + 0] = (int16_t)(anchor_x + zoom * (lx[k] * ca - ly[k] * sa));
				v[k * 3 + 1] = (int16_t)(anchor_y + zoom * (lx[k] * sa + ly[k] * ca));
				v[k * 3 + 2] = z;
			}
			gfx_draw_quads(
				4, v,
				(uint8_t[]) {cr, cg, cb, 0xFF, cr, cg, cb, 0xFF, cr, cg, cb,
							 0xFF, cr, cg, cb, 0xFF},
				(uint16_t[]) {tex_x, tex_y, tex_x + 16, tex_y, tex_x + 16,
							  tex_y + 16, tex_x, tex_y + 16});
		}

		ox += (float)width;
	}
}

void gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	assert(item);

	struct item* it = item_get(item);

	if(it) {
		mat4 model;
		glm_translate_make(model, (vec3) {x, y, 0});

		gfx_depth_range(0.1F * layer, 0.1F * (layer + 1));
		gfx_write_buffers(true, true, true);
		it->renderItem(it, item, model, true, R_ITEM_ENV_INVENTORY);
		gfx_write_buffers(true, false, false);
		gfx_depth_range(0.0F, 1.0F);

		if(it->has_damage && item->durability > 0) {
			gfx_texture(false);
			gutil_texquad_col(x + 4, y + 26, 0, 0, 0, 0, 26, 4, 0, 0, 0, 255);
			gutil_texquad_col(
				x + 4, y + 26, 0, 0, 0, 0,
				26 * (1.0F - (float)item->durability / (float)it->max_damage),
				2, 4, 251, 0, 255);
			gfx_texture(true);
		}

		if(item->count > 1) {
			char count[4];
			snprintf(count, sizeof(count), "%u", item->count);
			gutil_text(17 * GFX_GUI_SCALE - gutil_font_width(count, 8 * GFX_GUI_SCALE) + x, y + 9 * GFX_GUI_SCALE, count,
					   8 * GFX_GUI_SCALE, true);
		}
	} else {
		char tmp[16];
		snprintf(tmp, sizeof(tmp), "%u", item->id);
		gutil_text(17 * GFX_GUI_SCALE - gutil_font_width(tmp, 8 * GFX_GUI_SCALE) + x, y + GFX_GUI_SCALE, tmp, 8 * GFX_GUI_SCALE,
				   true);

		snprintf(tmp, sizeof(tmp), "%u", item->count);
		gutil_text(17 * GFX_GUI_SCALE - gutil_font_width(tmp, 8 * GFX_GUI_SCALE) + x, y + 9 * GFX_GUI_SCALE, tmp, 8 * GFX_GUI_SCALE,
				   true);
	}
}

void gutil_text_field(int x, int y, int w_units, const char* text,
					  bool show_cursor) {
	int s = GFX_GUI_SCALE;
	int w = w_units * s, h = 20 * s;

	/* [740c583 GuiTextField.drawTextBox]: 0xA0A0A0 border rect, black
	 * fill, 0xE0E0E0 text, trailing '_' cursor. */
	gfx_texture(false);
	gutil_texquad_col(x - s, y - s, 0, 0, 0, 0, w + 2 * s, h + 2 * s, 0xA0,
					  0xA0, 0xA0, 255);
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, 0, 0, 0, 255);
	gfx_texture(true);

	char shown[80];
	snprintf(shown, sizeof(shown), "%s%s", text, show_cursor ? "_" : "");
	gutil_text_rgb(x + 4 * s, y + (20 - 8) * s / 2, shown, 8 * s, true, 0xE0,
				   0xE0, 0xE0);
}

struct gutil_button_bounds gutil_button_rect(int x, int y, int w_units) {
	/* [740c583 GuiButton.GuiButton]: the default/fixed button height is 20. */
	return (struct gutil_button_bounds) {x, y, w_units * GFX_GUI_SCALE,
										  20 * GFX_GUI_SCALE};
}

bool gutil_button_hit(const struct gutil_button_bounds* bounds, float x,
					  float y) {
	assert(bounds);
	/* [740c583 GuiButton.mousePressed]: lower bounds inclusive, upper bounds
	 * exclusive. Keep this pure so synthetic pointer tests need no GL context. */
	return x >= bounds->x && x < bounds->x + bounds->width && y >= bounds->y
		&& y < bounds->y + bounds->height;
}

bool gutil_button_even_width(int w_units) {
	/* [740c583 GuiButton.drawButton] always splits into two halves via
	 * integer width/2 -- gutil_button_draw_bg below replicates that exactly.
	 * The split is lossless only when w_units is even (half*2 == w_units);
	 * an odd w_units silently drops a 1-unit seam that the old per-screen
	 * private draws (lw=bw/2, rw=bw-lw, always exact) would NOT have
	 * dropped -- recorded as debt in 7a10eb4's commit body. Every button on
	 * this helper today is even (200/150/98/70); kept pure and exported so
	 * the invariant is unit-testable without a GL context
	 * (test_slotlist_env.c), and gutil_button_draw_bg asserts it at the
	 * split site so a future odd-width button fails loudly instead of
	 * silently diverging. */
	return w_units % 2 == 0;
}

static void gutil_button_draw_bg(int x, int y, int w_units, bool enabled,
								 bool hover) {
	int s = GFX_GUI_SCALE;
	/* [740c583 GuiButton.getHoverState/drawButton]: strip rows are
	 * disabled=46, idle=66, hover=86; every button is 20 units tall. */
	int ty = enabled ? (hover ? 86 : 66) : 46;
	int half = w_units / 2;
	/* Odd-width guard (the split site): an odd w_units would silently drop
	 * a 1-unit seam here instead of matching the old private per-screen
	 * math -- fail loudly rather than ship the drift. */
	assert(gutil_button_even_width(w_units)
		   && "gutil_button_draw_bg: w_units must be even -- odd widths drop "
			  "a 1-unit half-split seam (see gutil_button_even_width)");
	gfx_bind_texture(&texture_gui_widgets);
	/* [740c583 GuiButton.drawButton]: both halves use integer width/2. */
	gutil_texquad(x, y, 0, ty, half, 20, half * s, 20 * s);
	gutil_texquad(x + half * s, y, 200 - half, ty, half, 20, half * s,
				  20 * s);
}

static void gutil_button_draw_label(int x, int y, int w_units,
									const char* label, bool enabled,
									bool hover) {
	assert(label);
	int s = GFX_GUI_SCALE;
	/* [740c583 GuiButton.drawButton]: 0xA0A0A0 disabled, 0xE0E0E0 idle,
	 * and 0xFFFFE0 hover. */
	uint8_t r = 0xE0, g = 0xE0, b = 0xE0;
	if(!enabled)
		r = g = b = 0xA0;
	else if(hover)
		r = g = 0xFF, b = 0xE0;
	int tw = gutil_font_width(label, 8 * s);
	gutil_text_rgb(x + (w_units * s - tw) / 2, y + (20 - 8) * s / 2,
				   label, 8 * s, true, r, g, b);
}

void gutil_button_draw(int x, int y, int w_units, const char* label,
					   bool enabled, bool hover) {
	assert(label);
	/* Pure composition of the two pieces above -- byte-identical to the
	 * pre-refactor monolithic body (same calls, same arguments, same order);
	 * factored so gutil_button_draw_dwell (below) can insert its overlay
	 * between them. */
	gutil_button_draw_bg(x, y, w_units, enabled, hover);
	gutil_button_draw_label(x, y, w_units, label, enabled, hover);
}

/* ---- UI card 01 shared paint (see gui_util.h) ------------------------- */

static void card_solid(int x, int y, int w, int h, uint8_t r, uint8_t g,
					   uint8_t b) {
	if(w > 0 && h > 0)
		gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, r, g, b, 0xFF);
}

/* ---- KIT (DESIGN-BUILD 11-22): the menu material ------------------------
 * The material itself (the neutral set, get / set, and the per-pack
 * sampling) lives in menu_material.c; the painters below only read it. */
#define material_now (*menu_material_get())

static void card_ink(int x, int y, int w, int h, const uint8_t c[3]) {
	card_solid(x, y, w, h, c[0], c[1], c[2]);
}

/* SPLITINV-MATCH (2026-11-23, maintainer: "the edges of the design do not
 * match"): the box is Beta's own container frame (gui/crafting.png 0,0
 * 176x166) nine-sliced at GUI scale, exactly as the approved pictures draw
 * it (render_r20_fable.py R.panel -> nine(P.craft, 7)): a 1-unit outline
 * with notched corners, a 2-unit light band top and left, a 2-unit shadow
 * band bottom and right, the fill inside. The frame's 7x7 corners, in the
 * menu material's inks (O outline, L light, P panel, S shadow, . nothing):
 *   ..OOOOO OOOO...      OLLPPPP PPPSSSO
 *   .OLLLLL LLLLO..      .OPSSSS SSSSSSO
 *   OLLLLLL LLLLPO.      ..OSSSS SSSSSO.
 *   OLLLPPP PPPPSSO      ...OOOO OOOOO..
 * Painted back to front as plain rectangles (18 quads), no texture: the
 * inks follow the pack through the menu material (plan A). */
void gutil_light_card(const struct gutil_button_bounds* r) {
	assert(r);
	int e = GFX_GUI_SCALE;
	if(r->width <= 4 * e || r->height <= 4 * e)
		return;
	const struct menu_material* m = &material_now;
	if(r->width < GUTIL_CARD_FRAME_MIN || r->height < GUTIL_CARD_FRAME_MIN) {
		/* a card under 24 px (the one-line notices, 16..22 px tall): the
		 * frame's 3-unit bands would leave no room for its words -- one
		 * unit per edge, square, as before */
		gfx_texture(false);
		card_ink(r->x, r->y, r->width, r->height, m->outline);
		card_ink(r->x + e, r->y + e, r->width - 2 * e, r->height - 2 * e,
				 m->light);
		card_ink(r->x + 2 * e, r->y + 2 * e, r->width - 3 * e,
				 r->height - 3 * e, m->shadow);
		card_ink(r->x + 2 * e, r->y + 2 * e, r->width - 4 * e,
				 r->height - 4 * e, m->panel);
		gfx_texture(true);
		return;
	}
	int x = r->x, y = r->y, w = r->width / e, h = r->height / e;
	/* a width or height that is not a whole number of units keeps its last
	 * odd pixel inside the right / bottom bands */
	int rw = r->width - w * e, rh = r->height - h * e;
	gfx_texture(false);
	/* the outline's silhouette, row by row */
	card_ink(x + 2 * e, y, (w - 5) * e + rw, e, m->outline);
	card_ink(x + e, y + e, (w - 3) * e + rw, e, m->outline);
	card_ink(x, y + 2 * e, (w - 1) * e + rw, e, m->outline);
	card_ink(x, y + 3 * e, w * e + rw, (h - 6) * e + rh, m->outline);
	card_ink(x + e, y + (h - 3) * e + rh, (w - 1) * e + rw, e, m->outline);
	card_ink(x + 2 * e, y + (h - 2) * e + rh, (w - 3) * e + rw, e, m->outline);
	card_ink(x + 3 * e, y + (h - 1) * e + rh, (w - 5) * e + rw, e, m->outline);
	/* the light band: top rows 1..2, left columns 1..2 */
	card_ink(x + 2 * e, y + e, (w - 5) * e + rw, e, m->light);
	card_ink(x + e, y + 2 * e, (w - 4) * e + rw, e, m->light);
	card_ink(x + e, y + 3 * e, 2 * e, (h - 6) * e + rh, m->light);
	/* the fill, with its two corner units beside the bands */
	card_ink(x + 3 * e, y + 3 * e, (w - 6) * e + rw, (h - 6) * e + rh, m->panel);
	card_ink(x + (w - 3) * e + rw, y + 2 * e, e, e, m->panel);
	card_ink(x + 2 * e, y + (h - 3) * e + rh, e, e, m->panel);
	card_ink(x + 3 * e, y + 3 * e, e, e, m->light);
	/* the shadow band: right columns, bottom rows */
	card_ink(x + (w - 3) * e + rw, y + 3 * e, 2 * e, (h - 6) * e + rh, m->shadow);
	card_ink(x + 3 * e, y + (h - 3) * e + rh, (w - 4) * e + rw, e, m->shadow);
	card_ink(x + 3 * e, y + (h - 2) * e + rh, (w - 5) * e + rw, e, m->shadow);
	card_ink(x + (w - 4) * e + rw, y + (h - 4) * e + rh, e, e, m->shadow);
	gfx_texture(true);
}

/* A raised tab of the split tab wheel: the TOP of that same frame (the two
 * top corners, the light band, the fill) with its sides running straight
 * down to the rectangle's last row and no bottom edge, so it stands on --
 * or, when open, runs into -- the box under it (render_r7a.py picture_tabs:
 * the nine-sliced frame cropped to the tab's height). A closed tab is the
 * same tab as under a 65-alpha black veil (the outline stays black: light
 * 190, fill 148, shadow 63 with Beta's inks), painted as inks. Leaves
 * blending OFF, like the card 02 strip painter. */
static void card_tab(const struct gutil_button_bounds* r,
					 const uint8_t outline[3], const uint8_t light[3],
					 const uint8_t panel[3], const uint8_t shadow[3]) {
	int e = GFX_GUI_SCALE;
	int x = r->x, y = r->y, w = r->width / e;
	int rw = r->width - w * e, rest = r->height - 3 * e;
	card_ink(x + 2 * e, y, (w - 5) * e + rw, e, outline);
	card_ink(x + e, y + e, (w - 3) * e + rw, e, outline);
	card_ink(x, y + 2 * e, (w - 1) * e + rw, e, outline);
	card_ink(x, y + 3 * e, w * e + rw, rest, outline);
	card_ink(x + 2 * e, y + e, (w - 5) * e + rw, e, light);
	card_ink(x + e, y + 2 * e, (w - 4) * e + rw, e, light);
	card_ink(x + e, y + 3 * e, 2 * e, rest, light);
	card_ink(x + 3 * e, y + 3 * e, (w - 6) * e + rw, rest, panel);
	card_ink(x + (w - 3) * e + rw, y + 2 * e, e, e, panel);
	card_ink(x + 3 * e, y + 3 * e, e, e, light);
	card_ink(x + (w - 3) * e + rw, y + 3 * e, 2 * e, rest, shadow);
}

void gutil_light_tab(const struct gutil_button_bounds* r, bool open) {
	assert(r);
	int e = GFX_GUI_SCALE;
	if(r->width < 8 * e || r->height < 4 * e)
		return;
	const struct menu_material* m = &material_now;
	gfx_blending(MODE_OFF);
	gfx_texture(false);
	if(open) {
		card_tab(r, m->outline, m->light, m->panel, m->shadow);
	} else {
		/* x * 190 / 255: the 65-alpha veil, as inks (no blending) */
		uint8_t l[3], p[3], sh[3];
		for(int k = 0; k < 3; k++) {
			l[k] = (uint8_t)((m->light[k] * 190 + 127) / 255);
			p[k] = (uint8_t)((m->panel[k] * 190 + 127) / 255);
			sh[k] = (uint8_t)((m->shadow[k] * 190 + 127) / 255);
		}
		card_tab(r, m->outline, l, p, sh);
	}
	gfx_texture(true);
}

/* The inset strip is the pack slot (crafting.png 7,83 18x18) nine-sliced
 * with a 2-texel corner, as the pictures draw it (R.well): a 1-unit dark
 * edge top and left, a 1-unit light edge bottom and right, and the strip's
 * own colour in the top-right and bottom-left corner units. */
void gutil_well(const struct gutil_button_bounds* r) {
	assert(r);
	int e = GFX_GUI_SCALE;
	if(r->width <= 2 * e || r->height <= 2 * e)
		return;
	const struct menu_material* m = &material_now;
	gfx_texture(false);
	card_ink(r->x, r->y, r->width, r->height, m->strip_edge);
	card_ink(r->x + e, r->y + e, r->width - e, r->height - e, m->light);
	card_ink(r->x + e, r->y + e, r->width - 2 * e, r->height - 2 * e,
			 m->strip);
	/* the slot art's two corner units: neither dark nor light */
	card_ink(r->x + r->width - e, r->y, e, e, m->strip);
	card_ink(r->x, r->y + r->height - e, e, e, m->strip);
	gfx_texture(true);
}

void gutil_title_strip(const struct gutil_button_bounds* r,
					   const char* title) {
	assert(r);
	int e = GFX_GUI_SCALE;
	gutil_well(r);
	if(title && title[0])
		gutil_text(r->x + 3 * e, r->y + (r->height - 8 * e) / 2, title, 8 * e,
				   true);
}

void gutil_name_strip(const struct gutil_button_bounds* r, const char* name,
					  const char* right) {
	assert(r);
	int size = 8 * GFX_GUI_SCALE;
	gutil_well(r);
	int ty = r->y + (r->height - size) / 2 + 1;
	if(name && name[0])
		gutil_text(r->x + GUTIL_NAME_STRIP_PAD, ty, name, size, true);
	if(right && right[0])
		gutil_text_rgb(r->x + r->width - GUTIL_NAME_STRIP_PAD
						   - gutil_font_width(right, size),
					   ty, right, size, true, GUTIL_PALE, GUTIL_PALE,
					   GUTIL_PALE);
}

void gutil_armour_outline(struct tex_gfx* items, int x, int y, int extent,
						  int piece) {
	if(piece < 0 || piece > 3 || extent <= 6)
		return;
	/* Lead ruling 2026-11-22: a pack with no outline art in its own
	 * items.png draws the BUNDLED pack's outlines -- a 16x64 strip the
	 * loader cut from the bundled sheet (texture.c
	 * tex_armour_outline_refresh), the four pieces top to bottom. Same
	 * place, same inset. SPLITINV-MATCH: drawn in the art's own colour (the
	 * pictures' 25,32,34 is Beta's texel), no longer tinted 66/255. */
	struct tex_gfx* strip = menu_armour_outline_strip();
	if(strip) {
		gfx_bind_texture(strip);
		gutil_texquad_col(x + 3, y + 3, 0, 64 * piece, 256, 64, extent - 6,
						  extent - 6, 255, 255, 255, 255);
		return;
	}
	if(!items)
		return;
	gfx_bind_texture(items);
	gutil_texquad_col(x + 3, y + 3, 240, 16 * piece, 16, 16, extent - 6,
					  extent - 6, 255, 255, 255, 255);
}

void gutil_menu_row_draw(const struct gutil_button_bounds* r, const char* label,
						 bool enabled, bool focused) {
	assert(r && label);
	int s = GFX_GUI_SCALE;
	int units = r->width / s;
	/* The same lossless two-half split as gutil_button_draw_bg (even units,
	 * at most the 200-texel row), stretched vertically to r->height. */
	assert(r->width == units * s && gutil_button_even_width(units)
		   && units <= 200 && "gutil_menu_row_draw: even units <= 200");
	int half = units / 2;
	int ty = enabled ? (focused ? 86 : 66) : 46;
	gfx_bind_texture(&texture_gui_widgets);
	gutil_texquad(r->x, r->y, 0, ty, half, 20, half * s, r->height);
	gutil_texquad(r->x + half * s, r->y, 200 - half, ty, half, 20, half * s,
				  r->height);
	/* [740c583 GuiButton.drawButton]: 0xa0a0a0 disabled, 0xffffa0 hover,
	 * 0xe0e0e0 otherwise -- the hover ink IS the approved yellow. */
	uint8_t cr = 0xE0, cg = 0xE0, cb = 0xE0;
	if(!enabled)
		cr = cg = cb = 0xA0;
	else if(focused)
		cr = cg = 0xFF, cb = 0xA0;
	int tw = gutil_font_width(label, 8 * s);
	gutil_text_rgb(r->x + (r->width - tw) / 2, r->y + (r->height - 8 * s) / 2,
				   label, 8 * s, true, cr, cg, cb);
}

int gutil_button_dwell_fill_px(int w_units, float fill_frac) {
	/* Wii-controller hold-to-confirm carve-out #2
	 * (docs/wii_controller_playability.md; Beta's GuiButton has no dwell
	 * state) -- the charged width in PHYSICAL pixels at fill_frac (clamped
	 * to [0,1]) of a w_units-wide button. GFX_GUI_SCALE is applied once at
	 * this logical-to-physical boundary, like every other site in this
	 * file. Pure and exported so the fill math is unit-testable without a
	 * GL context. */
	float p = fill_frac;
	if(p < 0.0f)
		p = 0.0f;
	if(p > 1.0f)
		p = 1.0f;
	return (int)((float)(w_units * GFX_GUI_SCALE) * p);
}

void gutil_button_draw_dwell(int x, int y, int w_units, const char* label,
							 bool enabled, bool hover, float fill_frac) {
	gutil_button_draw_bg(x, y, w_units, enabled, hover);

	/* fill_frac <= 0 -- including exactly 0 -- draws NO overlay, matching
	 * the death screen's original `hold_s > 0.0f` gate: an at-rest button
	 * shows the plain hover row, not a fully-dimmed one. The dimmed rect
	 * covers the UNFILLED remainder [x+fill, x+w_units*s) so the undimmed
	 * portion reads as charge filling left-to-right; black, alpha 110,
	 * untextured, drawn OVER the bg and UNDER the label so the label stays
	 * legible on top -- the exact order and values screen_death.c's private
	 * draw used before this helper existed. */
	if(fill_frac > 0.0f) {
		int s = GFX_GUI_SCALE;
		int fill = gutil_button_dwell_fill_px(w_units, fill_frac);
		gfx_texture(false);
		gutil_texquad_col(x + fill, y, 0, 0, 0, 0, w_units * s - fill,
						  20 * s, 0, 0, 0, 110);
		gfx_texture(true);
	}

	gutil_button_draw_label(x, y, w_units, label, enabled, hover);
}

/* Small equipment/crafting slots retain the actual stack and wear overlays. */
void gutil_draw_item_sized(struct item_data* item,int x,int y,int size,int layer) {
 if(size==32){gutil_draw_item(item,x,y,layer);return;}
 assert(item && size>0);
 struct item* it=item_get(item);
 if(it){
  mat4 model;glm_translate_make(model,(vec3){x,y,0});
  float q=size/32.0F;glm_scale(model,(vec3){q,q,1});
  gfx_depth_range(.1F*layer,.1F*(layer+1));gfx_write_buffers(true,true,true);
  it->renderItem(it,item,model,true,R_ITEM_ENV_INVENTORY);
  gfx_write_buffers(true,false,false);gfx_depth_range(0,1);
  if(it->has_damage && it->max_damage && item->durability>0){
   gfx_texture(false);
   gutil_texquad_col(x+4*q,y+26*q,0,0,0,0,26*q,4*q,0,0,0,255);
   gutil_texquad_col(x+4*q,y+26*q,0,0,0,0,26*q*(1.0F-(float)item->durability/it->max_damage),2*q,4,251,0,255);
   gfx_texture(true);
  }
 }else{
  char id[16];snprintf(id,sizeof id,"%u",item->id);
  gutil_text(x+size-gutil_font_width(id,12),y,id,12,true);
 }
 if(item->count>1){char count[4];snprintf(count,sizeof count,"%u",item->count);
  gutil_text(x+size-gutil_font_width(count,16),y+size-14,count,16,true);}
}

#define RECOVERY_TEXT 16
#define RECOVERY_ROW 20
#define RECOVERY_GLYPH 24
static int recovery_glyph_width(int glyph) {
 return gutil_prompt_glyph_width(glyph,RECOVERY_GLYPH);
}
void recovery_card_layout(int x,int y,int width,int height,bool split,
 const struct controller_recovery_card* c,bool resume,int glyph,
 struct recovery_card_layout* out) {
 memset(out,0,sizeof *out);
 if(!c)return;
 int pad=split?10:14,gap=split?8:10,pic_h=split?48:64;
 const char* rows[3]={c->title,c->detail,c->status};
 out->rows=c->status[0]?3:2;
 int tw=0;
 for(int k=0;k<out->rows;k++){int w=gutil_font_width(rows[k],RECOVERY_TEXT);if(w>tw)tw=w;}
 int pic_w=c->picture==CONTROLLER_PICTURE_NONE?0:gutil_controller_picture_width(c->picture,pic_h);
 int body=out->rows*RECOVERY_ROW;if(pic_w&&pic_h>body)body=pic_h;
 int w=pad*2+(pic_w?pic_w+16:0)+tw;
 out->glyph_w=resume?recovery_glyph_width(glyph):0;
 int bw=12+out->glyph_w+(out->glyph_w?6:0)+gutil_font_width("Resume",RECOVERY_TEXT)+12;
 if(resume&&bw+2*pad>w)w=bw+2*pad;
 int h=pad*2+body+(resume?gap+32:0);
 out->card=(struct gutil_button_bounds){x+(width-w)/2,y+(height-h)/2,w,h};
 int cy=out->card.y+pad+body/2;
 out->picture=(struct gutil_button_bounds){out->card.x+pad,cy-pic_h/2,pic_w,pic_w?pic_h:0};
 out->text_x=out->card.x+pad+(pic_w?pic_w+16:0);
 /* each row's 7-row letters (14 px at 16) centred on its own line centre */
 int first=cy-out->rows*RECOVERY_ROW/2+RECOVERY_ROW/2;
 for(int k=0;k<out->rows;k++)out->row_y[k]=first+k*RECOVERY_ROW-7;
 out->has_button=resume;
 if(resume) {
  out->button=(struct gutil_button_bounds){out->card.x+(w-bw)/2,out->card.y+pad+body+gap,bw,32};
  out->glyph_x=out->button.x+12;out->glyph_y=out->button.y+4;
  out->label_x=out->glyph_x+out->glyph_w+(out->glyph_w?6:0);out->label_y=out->button.y+16-7;
 }
}
void recovery_card_draw(const struct recovery_card_layout* l,
 const struct controller_recovery_card* c,int glyph,bool focus) {
 if(!l||!c||l->card.width<=0)return;
 const struct gutil_button_bounds* r=&l->card;
 gfx_texture(false);
 gutil_texquad_col(r->x-2,r->y-2,0,0,0,0,r->width+4,r->height+4,17,17,17,255);
 gutil_texquad_col(r->x,r->y,0,0,0,0,r->width,r->height,198,198,198,255);
 gutil_texquad_col(r->x,r->y,0,0,0,0,r->width,2,255,255,255,153);
 gutil_texquad_col(r->x,r->y,0,0,0,0,2,r->height,255,255,255,153);
 gutil_texquad_col(r->x,r->y+r->height-2,0,0,0,0,r->width,2,85,85,85,255);
 gutil_texquad_col(r->x+r->width-2,r->y,0,0,0,0,2,r->height,85,85,85,255);
 if(l->has_button) {
  const struct gutil_button_bounds* b=&l->button;
  if(focus)gutil_texquad_col(b->x-2,b->y-2,0,0,0,0,b->width+4,b->height+4,255,255,255,255);
  gutil_texquad_col(b->x,b->y,0,0,0,0,b->width,b->height,120,120,120,255);
 }
 gfx_texture(true);
 if(l->picture.width)gutil_controller_picture(l->picture.x,l->picture.y,l->picture.width,l->picture.height,c->picture);
 const char* rows[3]={c->title,c->detail,c->status};
 for(int k=0;k<l->rows;k++) {
  uint8_t ink=k<2?40:70;
  gutil_text_rgb(l->text_x,l->row_y[k],rows[k],RECOVERY_TEXT,false,ink,ink,ink);
 }
 if(l->has_button) {
  if(l->glyph_w)(void)gutil_prompt_glyph(l->glyph_x,l->glyph_y,RECOVERY_GLYPH,glyph);
  gutil_text(l->label_x,l->label_y,"Resume",RECOVERY_TEXT,true);
 }
}

/* ---- UI card 02: slot highlight + tab strip (gui_util.h) ----------------- */
struct gutil_button_bounds gutil_slot_frame_bounds(int x, int y, int extent) {
	int k = extent * 48 / 36;
	return (struct gutil_button_bounds) {x - (k - extent) / 2,
		y - (k - extent) / 2, k, k};
}

void gutil_slot_frame(int x, int y, int extent) {
	struct gutil_button_bounds b = gutil_slot_frame_bounds(x, y, extent);
	gfx_blending(MODE_BLEND);
	gfx_bind_texture(&texture_gui_widgets);
	/* Beta gui.png: the selected-slot frame is the 24x24 at 0,22. */
	gutil_texquad(b.x, b.y, 0, 22, 24, 24, b.width, b.height);
	gfx_blending(MODE_OFF);
}

/* x * 145 / 255: the closed tab's edges, darkened like its fill (0xC6 ->
 * 0x71 in the neutral material). */
static void tab_dark(const uint8_t in[3], uint8_t out[3]) {
	for(int k = 0; k < 3; k++)
		out[k] = (uint8_t)(in[k] * 145 / 255);
}

int gutil_tab_drop(const struct gutil_tab_strip* s, int k) {
	if(!s || !s->tabs || k < 0 || k >= s->count || k == s->active)
		return 0;
	if(s->drop > 0)
		return s->drop;
	if(s->tabs[k].height < GUTIL_TAB_JOIN_MIN_H)
		return 0;
	/* DESIGN-GAPS-2: the pictures' word tabs (_draw_tabs) drop 8 */
	return s->joined && s->labels ? GUTIL_WORD_TAB_DROP : GUTIL_TAB_DROP;
}

struct gutil_button_bounds gutil_tab_strip_face(const struct gutil_tab_strip* s,
												int k) {
	struct gutil_button_bounds r = {0};
	if(!s || !s->tabs || k < 0 || k >= s->count)
		return r;
	r = s->tabs[k];
	int drop = gutil_tab_drop(s, k);
	r.y += drop;
	r.height -= drop;
	/* round 3: a joined strip's open frame-top tab is painted GUTIL_TAB_JOIN
	 * rows into the box -- that is part of its face */
	if(s->joined && k == s->active && s->tabs[k].height >= GUTIL_TAB_JOIN_MIN_H
	   && s->tabs[k].width >= 8 * GFX_GUI_SCALE)
		r.height += GUTIL_TAB_JOIN;
	return r;
}

void gutil_tab_strip_draw(const struct gutil_tab_strip* s) {
	if(!s || !s->tabs)
		return;
	/* KIT (DESIGN-BUILD 11-22, P20 tabs): the ONE tab look. The open tab is
	 * the panel's own colour over its whole rectangle, dark ink, and has no
	 * bottom edge (with `joined` it also paints over the box's outline and
	 * light edge below it, so no line is left under it). A closed tab is
	 * darker and starts gutil_tab_drop() rows lower in the SAME rectangle
	 * (its face, gutil_tab_strip_face: what the pointer hits and the focus
	 * ring surrounds); a tab under
	 * GUTIL_TAB_JOIN_MIN_H rows (the small boxed page tabs inside a panel)
	 * does not drop. No blending. */
	const struct menu_material* m = &material_now;
	int e = GFX_GUI_SCALE;
	uint8_t light_c[3], shadow_c[3];
	tab_dark(m->light, light_c);
	tab_dark(m->shadow, shadow_c);
	for(int k = 0; k < s->count; k++) {
		const struct gutil_button_bounds* r = &s->tabs[k];
		int drop = gutil_tab_drop(s, k);
		if(r->width <= 4 * e || r->height <= 4 * e + drop)
			continue;
		bool active = k == s->active;
		int y = r->y + (active ? 0 : drop);
		int h = r->height - (active ? 0 : drop);
		int join = active && s->joined ? 2 * e : 0;
		gfx_texture(false);
		if(r->height >= GUTIL_TAB_JOIN_MIN_H && r->width >= 8 * e) {
			/* SPLITINV-MATCH: the pictures' tab is the TOP of the box's own
			 * frame (render_r2.py _draw_tabs: the nine-sliced frame cropped
			 * to the tab) -- notched top corners, the 2-unit light band top
			 * and left, the 2-unit shadow band right, no bottom edge. An
			 * open joined tab runs 3 units into the box (over its outline
			 * and light band); a closed one is the same tab in the
			 * darkened inks. */
			struct gutil_button_bounds t = {r->x, y, r->width,
				h + (join ? GUTIL_TAB_JOIN : 0)};
			uint8_t closed_fill[3];
			memcpy(closed_fill, m->tab_closed, 3);
			card_tab(&t, m->outline, active ? m->light : light_c,
					 active ? m->tab_open : closed_fill,
					 active ? m->shadow : shadow_c);
		} else {
			card_ink(r->x, y, r->width, h, m->outline);
			card_ink(r->x + e, y + e, r->width - 2 * e, h - e + join,
					 active ? m->light : light_c);
			card_ink(r->x + r->width - 2 * e, y + 2 * e, e,
					 h - 2 * e + (join ? e : 0), active ? m->shadow : shadow_c);
			card_ink(r->x + 2 * e, y + 2 * e, r->width - 4 * e,
					 h - 2 * e + join, active ? m->tab_open : m->tab_closed);
		}
		/* State contract kept from the card 02 painter: a closed tab leaves
		 * blending OFF behind it (it used to blend a shade over the card and
		 * switch blending off again). Screens draw on after the strip in
		 * that state, so it is part of what this function does. */
		if(!active)
			gfx_blending(MODE_OFF);
		gfx_texture(true);
		const char* label = s->labels ? s->labels[k] : NULL;
		if(label) {
			/* A joined tab's label sits 3 rows under centre (the open tab
			 * reads on into the box); a closed one follows its card down. */
			int ly = r->y + (r->height - 16) / 2;
			if(r->height >= GUTIL_TAB_JOIN_MIN_H) {
				/* the pictures: an open word 12 rows under the tab's top, a
				 * closed word-strip word 18 (GUTIL_WORD_TAB_DROP) */
				ly += 3 + (active || drop <= 0 ? 0
						   : drop >= GUTIL_WORD_TAB_DROP ? drop - 2 : drop - 1);
				if(ly > r->y + r->height - 16)
					ly = r->y + r->height - 16;
			}
			int lx = r->x + (r->width - gutil_font_width(label, 16)) / 2;
			if(active)
				gutil_text_rgb(lx, ly, label, 16, false, m->ink[0], m->ink[1],
							   m->ink[2]);
			else
				gutil_text_rgb(lx, ly, label, 16, true, 0xE0, 0xE0, 0xE0);
		}
		if(k == s->focus) {
			/* the ring surrounds the drawn face, not the empty rows above
			 * a dropped tab */
			struct gutil_button_bounds face = gutil_tab_strip_face(s, k);
			gutil_menu_focus_border(&face);
		}
	}
	const struct gutil_button_bounds* arrows[2] = {&s->prev, &s->next};
	for(int k = 0; k < 2; k++) {
		const struct gutil_button_bounds* r = arrows[k];
		if(r->width <= 0)
			continue;
		const char* text = k ? ">" : "<";
		gutil_text_rgb(r->x + (r->width - gutil_font_width(text, 16)) / 2,
					   r->y + (r->height - 16) / 2, text, 16, false,
					   GUTIL_INK_RGB);
	}
	if(s->dots && s->dot_count > 0) {
		gfx_texture(false);
		for(int k = 0; k < s->dot_count; k++) {
			uint8_t ink = k == s->active ? 64 : 139;
			gutil_texquad_col(s->dots[k].x, s->dots[k].y, 0, 0, 0, 0,
							  s->dots[k].width, s->dots[k].height, ink, ink,
							  ink, 255);
		}
		gfx_texture(true);
	}
}
