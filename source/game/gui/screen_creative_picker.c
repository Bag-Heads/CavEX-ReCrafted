/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Creative ITEM PICKER (docs/creative_mode.md phase 2; UI card 14 look).
 * NET-NEW addition under the 2026-08-25 maintainer exception -- Beta 1.7.3
 * has no creative mode, so there is no decompile to mirror, and nothing here
 * changes a world rule:
 * - ONE box with seven tabs (screen_creative_picker.h): six catalogue groups
 *   and the player's own inventory, over the owner's LIVE HUD hotbar. The
 *   box draws no hotbar row; the highlight walks down onto the live cells.
 * - Take is ONE fire-and-forget SRPC_CREATIVE_GIVE per activation; the
 *   server validates and pushes the authoritative slot back. No client-side
 *   inventory write, no count prediction, no hold-to-repeat.
 * - The Inventory tab is the REAL window 0 (container_menu_step): the same
 *   slot ids, window clicks, held stack and close as the survival inventory.
 * - Creative is local only: creative_picker_access() gates every entry and
 *   every Take, so a remote session never reaches the catalogue even when
 *   the last world's creative flag is still set.
 * The catalogue (content, order, groups) lives in creative_picker_list.c.
 *
 * DESIGN-BUILD 11-22 (maintainer Q3 ruling 2026-11-22): a SPLIT pane is the
 * approved r24 picture (r21 design B without the chest tab): the catalogue
 * box left, the REAL window 0 as the "Inventory" box right (armour column,
 * bag, its own hotbar row), no HUD hotbar, "To inventory" on Quick move.
 * See screen_creative_picker.h. Full screen keeps the one box above. */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../../block/blocks.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../item/inventory.h"
#include "../../item/items.h" // direct include (was transitive via gui_util.h pre-split)
#include "../../item/window_container.h"
#include "../../network/server_interface.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../../platform/menu_sound.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../client_session.h"
#include "../game_state.h"
#include "../menu_autopilot.h"
#include "container_compact.h"
#include "creative_picker_list.h"
#include "hud_survival_row.h"
#include "menu_header.h"
#include "portrait_look.h"
#include "screen.h"
#include "screen_creative_picker.h"

#define COLS CREATIVE_PICKER_COLS
#define TAB_INV CREATIVE_PICKER_TAB_INVENTORY
#define T_NONE CREATIVE_PICKER_T_NONE
#define T_CELL CREATIVE_PICKER_T_CELL
#define T_LIVE CREATIVE_PICKER_T_LIVE
#define T_TAB CREATIVE_PICKER_T_TAB
#define T_ROW CREATIVE_PICKER_T_ROW
/* r24 opt-notab (render_r24_creative_inv.py notab): 28 px cells both sides */
#define SPLIT_CELL 28

enum picker_act { PA_MOVE, PA_TAKE, PA_PICK, PA_SPLIT, PA_TAB, PA_CLOSE,
	PA_TO_INV, PA_QUICK };

/* Single-player keeps its state between opens; split state lives in each host. */
static struct creative_picker solo;

bool creative_picker_access(void) {
	return gstate.config_creative && !gstate.remote_session;
}

static bool picker_full(const struct creative_picker* p) {
	return p->height >= 480;
}
static int picker_rows(const struct creative_picker* p) {
	return picker_full(p) ? CREATIVE_PICKER_ROWS_FULL : CREATIVE_PICKER_ROWS_SPLIT;
}
/* The owner's REAL window 0, or NULL (then the Inventory tab is not offered). */
static struct window_container* picker_window(const struct creative_picker* p) {
	struct window_container* wc = p->owner ? p->owner->windows[WINDOWC_INVENTORY] : NULL;
	return wc && wc->type == WINDOW_TYPE_INVENTORY && wc->slot_count == INVENTORY_SIZE ? wc : NULL;
}
/* A split pane has no Inventory tab: the window is the box beside the list. */
static unsigned picker_tabs(const struct creative_picker* p) {
	return picker_full(p) && picker_window(p) ? CREATIVE_PICKER_TABS : CREATIVE_GROUP_COUNT;
}
MENU_ONE_COPY static bool picker_held(const struct creative_picker* p, struct item_data* out) {
	struct window_container* wc = picker_window(p);
	return wc && inventory_get_picked_item(windowc_get_latest(wc), out);
}
/* Split: the highlight is in the Inventory box. */
static bool picker_side(const struct creative_picker* p) {
	return !picker_full(p) && p->side && picker_window(p);
}
static void picker_layout(const struct creative_picker* p, struct creative_picker_layout* L) {
	creative_picker_layout_pane(p->width, p->height, p->tab, p->pane, L);
}

static struct gutil_button_bounds gb(struct creative_picker_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.width, r.height};
}
/* ---- geometry (pane-local; numbers from hb/render_hb2.py) ---------------- */
/* Review round 1: a tab's rectangle is its DRAWN face. The kit draws a closed
 * tab `drop` rows lower than the open one, so a closed tab's rectangle starts
 * there too: the pointer hits exactly what is drawn, never the blank rows
 * above a closed tab. picker_tab_whole gives the painter the rows back. */
#define SPLIT_TAB_DROP 7 /* r24: open 26 tall, closed 19 */
static void picker_tab_faces(struct creative_picker_layout* L, unsigned active, int drop) {
	for(unsigned t = 0; t < CREATIVE_PICKER_TABS; t++)
		if(t != active && L->tabs[t].height > drop) {
			L->tabs[t].y += drop;
			L->tabs[t].height -= drop;
		} else if(t == active && L->tabs[t].height >= GUTIL_TAB_JOIN_MIN_H) {
			/* round 3 (hit = drawn): the open joined tab is painted
			 * GUTIL_TAB_JOIN rows into the box */
			L->tabs[t].height += GUTIL_TAB_JOIN;
		}
}
static struct gutil_button_bounds picker_tab_whole(const struct creative_picker_layout* L,
	unsigned t, unsigned active, int drop) {
	struct gutil_button_bounds r = gb(L->tabs[t]);
	if(t != active && r.height > 0) {
		r.y -= drop;
		r.height += drop;
	} else if(t == active && r.height >= GUTIL_TAB_JOIN_MIN_H + GUTIL_TAB_JOIN) {
		r.height -= GUTIL_TAB_JOIN; /* the layout rectangle: the painter adds the join */
	}
	return r;
}
void creative_picker_layout(int width, int height, unsigned active,
	struct creative_picker_layout* L) {
	creative_picker_layout_pane(width, height, active, CREATIVE_PICKER_PANE_LOWER, L);
}
MENU_ONE_COPY void creative_picker_layout_pane(int width, int height, unsigned active, unsigned pane,
	struct creative_picker_layout* L) {
	*L = (struct creative_picker_layout) {0};
	L->hotbar_x = L->hotbar_y = L->title_x = L->title_y = -1;
	bool full = height >= 480;
	int ox = menu_frame_ox(width), oy = (height - (full ? 480 : 240)) / 2;
	if(full) {
		/* r11-creative{,-inv}-wii-hb2.png: box rows 58..321, tabs from 24,
		 * the 9 x 5 grid at 40 px on the live hotbar's columns (140 + 40 k). */
		L->box = (struct creative_picker_rect) {ox + 127, oy + 58, 398, 264};
		/* the kit's joined tabs (gutil_tab_strip_draw, .joined): the open
		 * tab stands on rows 24..57 on the box; a closed tab is DRAWN 6 rows
		 * lower (r20: "open tab 6 px taller"), and its rectangle here is that
		 * drawn face (picker_tab_faces below: drawn = hit, review round 1) */
		for(unsigned t = 0; t < CREATIVE_PICKER_TABS; t++)
			L->tabs[t] = (struct creative_picker_rect) {
				t == TAB_INV ? ox + 401 : ox + 137 + 38 * (int)t, oy + 24,
				t == TAB_INV ? 114 : 36, 34};
		L->strip = (struct creative_picker_rect) {ox + 139, oy + 71, 374, 28};
		L->grid_x = ox + 140; L->grid_y = oy + 106; L->cell = 40;
		L->rows = CREATIVE_PICKER_ROWS_FULL;
		L->scrollbar = (struct creative_picker_rect) {ox + 504, oy + 106, 10, 200};
		L->armour_x = ox + 164; L->armour_y = oy + 101; L->armour_cell = 24;
		L->well = (struct creative_picker_rect) {ox + 192, oy + 101, 78, 96};
		L->craft_title_x = ox + 305; L->craft_title_y = oy + 101;
		L->craft_x = ox + 305; L->craft_y = oy + 123; L->craft_cell = 28;
		L->arrow = (struct creative_picker_rect) {ox + 364, oy + 144, 22, 15};
		L->output_x = ox + 389; L->output_y = oy + 137;
		L->bag_x = ox + 164; L->bag_y = oy + 201; L->bag_cell = 36;
		picker_tab_faces(L, active, GUTIL_TAB_DROP);
		return;
	}
	/* r24 opt-notab.png (render_r24_creative_inv.py notab), from the pane's
	 * first safe row b: c = 28; boxes 9c+14 = 266 and c+5+266 = 299 wide,
	 * 6 apart, centred (x 35 / 307); the catalogue box hangs 12 lower so its
	 * tabs stand on it (seam b+26): tabs 36 wide on a 38 pitch from x 44,
	 * the open one 26 tall, the others DRAWN 19 tall (7 lower in the same
	 * rectangle: the kit's joined strip, .drop = 7); grid 9 x 3 from (42, b+34); the
	 * name strip 252 x 28 under it; the Inventory box from b+14, 150 tall:
	 * title 14 px at (349, b+19), armour column x 314 (the 4th cell 4 lower,
	 * level with the hotbar row), bag from (347, b+34), hotbar row b+122.
	 * Hint row: glyphs on rows b+178..b+201 (band b+176), as every r20 split
	 * menu. Everything on rows b..b+203, x 35..605. */
	int c = SPLIT_CELL;
	int b = oy + menu_pane_base(pane == CREATIVE_PICKER_PANE_UPPER ? MENU_PANE_TOP : MENU_PANE_BOTTOM);
	int seam = b + 26, gy = seam + 8;
	L->box = (struct creative_picker_rect) {ox + 35, seam, 9 * c + 14, 3 * c + 4 + c + 22};
	L->inv_box = (struct creative_picker_rect) {ox + 307, b + 14, c + 5 + 9 * c + 14,
		20 + 3 * c + 4 + c + 14};
	for(unsigned t = 0; t < CREATIVE_GROUP_COUNT; t++)
		L->tabs[t] = (struct creative_picker_rect) {ox + 44 + 38 * (int)t, seam - 26, 36, 26};
	L->grid_x = ox + 42; L->grid_y = gy; L->cell = c;
	L->rows = CREATIVE_PICKER_ROWS_SPLIT;
	L->strip = (struct creative_picker_rect) {ox + 42, gy + 3 * c + 4, 9 * c, c};
	L->name_x = L->strip.x + 8; L->name_y = L->strip.y + 7;
	L->title_x = ox + 349; L->title_y = b + 19;
	L->armour_x = ox + 314; L->armour_y = gy; L->armour_cell = c; L->armour_gap = 4;
	L->bag_x = ox + 347; L->bag_y = gy; L->bag_cell = c;
	L->hotbar_x = ox + 347; L->hotbar_y = gy + 3 * c + 4;
	L->band = (struct creative_picker_rect) {ox + 32, b + 176, 576, GUTIL_HINT_STRIP_H};
	picker_tab_faces(L, active, SPLIT_TAB_DROP);
}

/* ---- the hint row --------------------------------------------------------
 * Full screen: Move | Take or Pick (+ Split) | Tab | Close, laid out by the
 * locked policy in the gameplay strip (max 5).
 * Split (r21 creative B, r21-fable-creative-pads.png: the same four cells on
 * every controller family), in the pane's own band:
 *   on the list        Move | Take | To inventory | Close
 *   on the Inventory   Move | Pick | Quick move | Close
 *   holding a stack    Move | Place | Place one | Close
 * (Drop keeps working on its button; the row has no fifth cell for it.) */
MENU_ONE_COPY static int picker_row(const struct creative_picker* p, struct gutil_hint_row* row,
	uint8_t acts[GUTIL_HINT_ROW_MAX]) {
	struct container_glyphs fallback;
	const struct container_glyphs* g = &p->glyphs;
	if(!p->glyphs_valid) {
		container_compact_owner_glyphs(p->player, &fallback);
		g = &fallback;
	}
	struct input_player_frame frame;
	container_compact_glyph_frame(g, &frame);
	bool one = frame.glyphs[IB_GUI_UP] == frame.glyphs[IB_GUI_DOWN]
		&& frame.glyphs[IB_GUI_UP] == frame.glyphs[IB_GUI_LEFT]
		&& frame.glyphs[IB_GUI_UP] == frame.glyphs[IB_GUI_RIGHT];
	struct gutil_hint_item items[GUTIL_HINT_ROW_MAX];
	int n = 0;
	if(!picker_full(p)) {
		struct creative_picker_layout L;
		picker_layout(p, &L);
		struct gutil_button_bounds band = gb(L.band);
		bool side = picker_side(p), held = side && picker_held(p, NULL);
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_LEFT, IB_GUI_UP},
			.role_count = one ? 1 : 2, .label = "Move"};
		acts[n++] = PA_MOVE;
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_CLICK},
			.label = !side ? "Take" : held ? "Place" : "Pick", .priority = 6};
		acts[n++] = side ? PA_PICK : PA_TAKE;
		if(held) {
			items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_SPLIT}, .label = "Place one",
				.priority = 3};
			acts[n++] = PA_SPLIT;
		} else if(picker_window(p)) {
			items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_QUICK_MOVE},
				.label = side ? "Quick move" : "To inventory", .priority = 3};
			acts[n++] = side ? PA_QUICK : PA_TO_INV;
		}
		items[n] = (struct gutil_hint_item) {.roles = {IB_INVENTORY}, .label = "Close", .keep = true};
		acts[n++] = PA_CLOSE;
		if(!gutil_hint_row_layout_locked(&frame, band, true, GUTIL_HINT_ALIGN_CENTRE, items, n,
				1u << 0, row)) {
			memset(row, 0, sizeof(*row));
			return 0;
		}
		return row->count;
	}
	items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_LEFT, IB_GUI_UP},
		.role_count = one ? 1 : 2, .label = "Move"};
	acts[n++] = PA_MOVE;
	if(p->tab == TAB_INV) {
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_CLICK}, .label = "Pick", .priority = 6};
		acts[n++] = PA_PICK;
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_SPLIT}, .label = "Split", .priority = 1};
		acts[n++] = PA_SPLIT;
	} else {
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_CLICK}, .label = "Take", .priority = 6};
		acts[n++] = PA_TAKE;
	}
	items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_PREVIOUS, IB_GUI_PAGE},
		.role_count = 2, .label = "Tab", .priority = 5}; /* r20-fable-creative: "Tab" */
	acts[n++] = PA_TAB;
	items[n] = (struct gutil_hint_item) {.roles = {IB_INVENTORY}, .label = "Close", .keep = true};
	acts[n++] = PA_CLOSE;
	struct gutil_button_bounds band = screen_ingame_row_band(p->width, p->height);
	if(!gutil_hint_row_layout_locked(&frame, band, screen_ingame_split_pane(p->height),
			GUTIL_HINT_ALIGN_CENTRE, items, n, 1u << 0, row)) {
		memset(row, 0, sizeof(*row));
		return 0;
	}
	return row->count;
}
int creative_picker_row(const struct creative_picker* p, struct gutil_hint_row* row,
	uint8_t acts[GUTIL_HINT_ROW_MAX]) {
	return picker_row(p, row, acts);
}

/* ---- the visible page and the focused name: rebuilt on change only -------
 * (the name by the painter: the step never reads the item registry) */
MENU_ONE_COPY static void picker_view(struct creative_picker* p) {
	if(p->tab >= CREATIVE_GROUP_COUNT)
		return;
	uint32_t key = 0x80000000u | (uint32_t)p->tab | ((uint32_t)p->scroll[p->tab] << 8)
		| ((uint32_t)picker_rows(p) << 16);
	if(key == p->view_key)
		return;
	p->view_key = key;
	p->view_count = (uint8_t)creative_picker_group_page((enum creative_group)p->tab,
		(size_t)p->scroll[p->tab] * COLS, p->view, p->view_index,
		(size_t)picker_rows(p) * COLS);
}
MENU_ONE_COPY static void picker_scroll_fit(struct creative_picker* p, unsigned g) {
	unsigned n = p->count[g], rows = (unsigned)picker_rows(p);
	if(p->sel[g] >= n)
		p->sel[g] = n ? (uint16_t)(n - 1) : 0;
	unsigned row = p->sel[g] / COLS, total = (n + COLS - 1) / COLS, scroll = p->scroll[g];
	if(!picker_full(p)) {
		/* split (r24: no scrollbar, "page of pages" in the name strip): the
		 * list shows whole pages of 3 rows */
		p->scroll[g] = (uint8_t)(row / rows * rows);
		return;
	}
	if(row < scroll) scroll = row;
	if(row >= scroll + rows) scroll = row - rows + 1;
	if(total <= rows) scroll = 0;
	else if(scroll + rows > total) scroll = total - rows;
	p->scroll[g] = (uint8_t)scroll;
}
MENU_ONE_COPY static void picker_fit(char* text, size_t cap, int size, int width) {
	if(gutil_font_width(text, size) <= width)
		return;
	size_t n = strlen(text);
	int dots = gutil_font_width("...", size);
	while(n && gutil_font_width(text, size) > width - dots)
		text[--n] = 0;
	if(n + 3 < cap)
		memcpy(text + n, "...", 4);
}
static const char* picker_title(const struct creative_picker* p) {
	if(p->tab == TAB_INV)
		return picker_full(p) ? "Your inventory" : "Inventory";
	return creative_picker_group_name((enum creative_group)p->tab);
}
/* The item the ONE highlight is on (false: an empty slot / nothing). */
static bool picker_focused_item(const struct creative_picker* p, struct item_data* out) {
	struct window_container* wc = picker_window(p);
	struct inventory* inv = wc ? windowc_get_latest(wc) : NULL;
	if(p->tab == TAB_INV || picker_side(p))
		return inv && p->menu.selected < p->slot_count
			&& inventory_get_slot(inv, p->slots[p->menu.selected].slot, out);
	if(p->live >= 0)
		return inv && inventory_get_slot(inv, INVENTORY_SLOT_HOTBAR + (size_t)p->live, out);
	unsigned g = p->tab;
	unsigned cell = (unsigned)p->sel[g] - (unsigned)p->scroll[g] * COLS;
	if(cell >= p->view_count)
		return false;
	*out = p->view[cell];
	return true;
}
/* Split: the name strip. On the list: the entry's name, "page of pages"
 * right. On the Inventory box: the split chest's line (the slot's name or
 * the window's status) and "x N" (the held stack's count first). */
static void picker_name_split(struct creative_picker* p) {
	struct window_container* wc = picker_window(p);
	struct inventory* inv = wc ? windowc_get_latest(wc) : NULL;
	bool side = picker_side(p);
	struct item_data it = {0}, held = {0};
	bool have = picker_focused_item(p, &it);
	bool holding = side && inv && inventory_get_picked_item(inv, &held);
	unsigned g = p->tab < CREATIVE_GROUP_COUNT ? p->tab : 0;
	unsigned rows = (p->count[g] + COLS - 1u) / COLS;
	unsigned pages = rows ? (rows + CREATIVE_PICKER_ROWS_SPLIT - 1u) / CREATIVE_PICKER_ROWS_SPLIT : 1u;
	unsigned page = p->scroll[g] / CREATIVE_PICKER_ROWS_SPLIT + 1u;
	uint32_t h = 2166136261u;
#define MIX(x) do { h ^= (uint32_t)(x); h *= 16777619u; } while(0)
	MIX(side); MIX(have ? it.id : 0xFFFF); MIX(have ? it.durability : 0);
	MIX(side && have ? it.count : 0); MIX(holding ? held.id : 0xFFFF);
	MIX(holding ? held.count : 0); MIX(side ? p->menu.selected : page); MIX(side ? 0 : pages);
	MIX(p->width);
	if(side) {
		MIX(p->menu.suspended); MIX(p->menu.close_requested); MIX(p->menu.return_blocked);
		MIX(p->menu.send_failed); MIX(p->menu.server_wait); MIX(wc->quick_pending);
		MIX(wc->correction_pending); MIX(wc->transaction_reply_pending);
	}
#undef MIX
	h |= 1u;
	if(h == p->name_key)
		return;
	p->name_key = h;
	p->name[0][0] = p->name[1][0] = 0;
	if(side) {
		char label[64] = "";
		if(p->menu.selected < p->slot_count)
			container_menu_label(&p->menu, wc, p->slots[p->menu.selected].slot, label, sizeof label);
		/* the picture's strip is the stack's own name; "x N" says how many */
		const char* text = strncmp(label, "Holding: ", 9) ? label : label + 9;
		snprintf(p->name[0], sizeof p->name[0], "%s", text);
		bool status = p->menu.suspended || p->menu.close_requested || p->menu.return_blocked
			|| p->menu.send_failed || wc->quick_pending;
		unsigned count = status ? 0 : holding ? held.count : have ? it.count : 0;
		if(count && p->name[0][0])
			snprintf(p->name[1], sizeof p->name[1], "x %u", count);
	} else {
		struct item* def = have ? item_get(&it) : NULL;
		if(def)
			snprintf(p->name[0], sizeof p->name[0], "%s", item_display_name(&it));
		snprintf(p->name[1], sizeof p->name[1], "%u of %u", page, pages);
	}
	struct creative_picker_layout L;
	picker_layout(p, &L);
	p->name_w = (int16_t)(p->name[1][0] ? gutil_font_width(p->name[1], 16) : 0);
	picker_fit(p->name[0], sizeof p->name[0], 16,
		L.strip.width - 16 - (p->name_w ? p->name_w + 10 : 0));
}
static void picker_name(struct creative_picker* p) {
	if(!picker_full(p)) {
		picker_name_split(p);
		return;
	}
	struct item_data it;
	bool have = picker_focused_item(p, &it);
	uint32_t key = have ? (0x40000000u | (((uint32_t)it.id << 12) ^ it.durability
		^ ((uint32_t)p->tab << 26) ^ (picker_full(p) ? 0x20000000u : 0))) : 1u;
	if(key == p->name_key)
		return;
	p->name_key = key;
	p->name[0][0] = p->name[1][0] = 0;
	p->name_w = 0;
	struct item* def = have ? item_get(&it) : NULL;
	if(!def)
		return;
	snprintf(p->name[0], sizeof p->name[0], "%s", item_display_name(&it));
	/* one line, right in the title strip, clear of the title */
	struct creative_picker_layout L;
	picker_layout(p, &L);
	picker_fit(p->name[0], sizeof p->name[0], 16,
		L.strip.width - 24 - gutil_font_width(picker_title(p), 16));
	p->name_w = (int16_t)gutil_font_width(p->name[0], 16);
}

/* ---- the Inventory tab's / box's slots: wire ids unchanged --------------- */
static void picker_add(struct creative_picker* p, int x, int y, size_t slot, int cell) {
	p->slots[p->slot_count++] = (struct container_slot) {x, y, slot, (uint8_t)cell};
}
_Static_assert(INVENTORY_SIZE_ARMOR + INVENTORY_SIZE_CRAFTING + 1 + INVENTORY_SIZE_MAIN + 9
	<= CREATIVE_PICKER_SLOTS, "the Inventory tab's descriptors");
MENU_ONE_COPY static void picker_fill_slots(struct creative_picker* p) {
	size_t keep = p->slot_count && p->menu.selected < p->slot_count
		? p->slots[p->menu.selected].slot : INVENTORY_SLOT_MAIN;
	struct creative_picker_layout L;
	picker_layout(p, &L);
	p->slot_count = 0;
	for(int k = 0; k < INVENTORY_SIZE_ARMOR; k++)
		picker_add(p, L.armour_x, L.armour_y + k * L.armour_cell + (k == 3 ? L.armour_gap : 0),
			INVENTORY_SLOT_ARMOR + (size_t)k, L.armour_cell);
	if(L.craft_cell) {
		for(int k = 0; k < INVENTORY_SIZE_CRAFTING; k++)
			picker_add(p, L.craft_x + (k % 2) * L.craft_cell, L.craft_y + (k / 2) * L.craft_cell,
				INVENTORY_SLOT_CRAFTING + (size_t)k, L.craft_cell);
		picker_add(p, L.output_x, L.output_y, INVENTORY_SLOT_OUTPUT, L.craft_cell);
	}
	for(int k = 0; k < INVENTORY_SIZE_MAIN; k++)
		picker_add(p, L.bag_x + (k % COLS) * L.bag_cell, L.bag_y + (k / COLS) * L.bag_cell,
			INVENTORY_SLOT_MAIN + (size_t)k, L.bag_cell);
	p->menu.live_first = p->slot_count;
	p->menu.live_count = 9;
	p->menu.live_return = 0;
	/* split: the hotbar is the Inventory box's own 4th row -- the same 9
	 * wire slots, still the menu's live row (pointer rule, held-stack
	 * return); full screen: the owner's HUD cells */
	p->menu.live_in_box = L.hotbar_x >= 0;
	if(L.hotbar_x >= 0) {
		for(int k = 0; k < 9; k++)
			p->slots[p->slot_count + k] = (struct container_slot) {L.hotbar_x + k * L.bag_cell,
				L.hotbar_y, INVENTORY_SLOT_HOTBAR + (size_t)k, (uint8_t)L.bag_cell};
	} else
		container_live_hotbar_slots(p->slots + p->slot_count, p->width, p->height,
			INVENTORY_SLOT_HOTBAR);
	p->slot_count += 9;
	/* keep the focused WIRE slot; one that is not on this layout (the 2x2 in
	 * a split pane) falls to the first bag slot */
	size_t bag = 0;
	p->menu.selected = p->slot_count;
	for(size_t k = 0; k < p->slot_count; k++) {
		if(p->slots[k].slot == keep) p->menu.selected = k;
		if(p->slots[k].slot == INVENTORY_SLOT_MAIN) bag = k;
	}
	if(p->menu.selected >= p->slot_count)
		p->menu.selected = bag;
}

MENU_ONE_COPY static void picker_settle_reset(struct creative_picker* p) {
	p->settle = (struct gutil_settle) {0};
	p->settle_what = -1;
	p->menu.settle_valid = p->menu.settle_control_valid = false;
	p->repeat = (struct gutil_menu_repeat) {0};
	p->menu.repeat = (struct gutil_menu_repeat) {0};
}
/* A new pane size (open, or a partner joined / left): every selection is
 * kept and made valid for the new grid; pending window actions and the held
 * stack live in the window and are not touched. */
static void picker_relayout(struct creative_picker* p, int width, int height) {
	p->width = width;
	p->height = height;
	p->compact = height < 480;
	/* full <-> split: the Inventory TAB (full) is the Inventory BOX (split) */
	if(p->compact) {
		if(p->tab == TAB_INV) {
			p->tab = p->last_group < CREATIVE_GROUP_COUNT ? p->last_group : 0;
			p->side = true;
		}
		p->live = -1;
		if(!picker_window(p))
			p->side = false;
	} else {
		if(p->side && picker_window(p))
			p->tab = TAB_INV;
		p->side = false;
	}
	for(unsigned g = 0; g < CREATIVE_GROUP_COUNT; g++)
		picker_scroll_fit(p, g);
	picker_fill_slots(p);
	picker_settle_reset(p);
	p->view_key = p->name_key = 0;
	p->pointer_available = false;
	p->menu.pointer_available = p->menu.pointer_on_slot = false;
	/* A stationary IR sprite after a layout change cannot steal the focus. */
	p->focus = (struct gutil_menu_focus) {.initialized = true};
	p->menu.focus = (struct gutil_menu_focus) {.initialized = true};
	if(p->tab >= picker_tabs(p))
		p->tab = 0;
	if(!p->compact && p->tab < CREATIVE_GROUP_COUNT && !p->count[p->tab] && p->live < 0)
		p->live = 0;
	picker_view(p);
}

void creative_picker_open(struct creative_picker* p, const struct client_session* owner,
	unsigned player, int width, int height) {
	/* player 0 (the host) owns the UPPER pane, as the station and the chest */
	creative_picker_open_pane(p, owner, player, width, height,
		player == 0 ? CREATIVE_PICKER_PANE_UPPER : CREATIVE_PICKER_PANE_LOWER);
}
void creative_picker_open_pane(struct creative_picker* p, const struct client_session* owner,
	unsigned player, int width, int height, unsigned pane) {
	*p = (struct creative_picker) {.owner = owner, .player = (uint8_t)player, .live = -1,
		.settle_what = -1, .pane = (uint8_t)pane,
		.menu = {.slot_extent = 36, .sort_disabled = true}};
	for(unsigned g = 0; g < CREATIVE_GROUP_COUNT; g++)
		p->count[g] = (uint16_t)creative_picker_group_count((enum creative_group)g);
	picker_relayout(p, width, height);
	/* a fresh open: a pointer that is already on screen owns the highlight */
	p->focus = (struct gutil_menu_focus) {0};
	p->menu.focus = (struct gutil_menu_focus) {0};
}

/* ---- targets ------------------------------------------------------------- */
static bool picker_in(const struct creative_picker_rect* r, float px, float py) {
	return px >= r->x && px < r->x + r->width && py >= r->y && py < r->y + r->height;
}
MENU_ONE_COPY static int picker_target(const struct creative_picker* p, float px, float py,
	uint8_t acts[GUTIL_HINT_ROW_MAX]) {
	struct creative_picker_layout L;
	picker_layout(p, &L);
	unsigned tabs = picker_tabs(p);
	for(unsigned t = 0; t < tabs; t++)
		if(gutil_tab_face_hit(gb(L.tabs[t]), px, py)) /* round 3: painted pixels only */
			return T_TAB + (int)t;
	struct gutil_hint_row row;
	if(picker_row(p, &row, acts)) {
		int item = gutil_hint_row_hit(&row, px, py);
		if(item >= 0)
			return T_ROW + item;
	}
	if(p->tab == TAB_INV)
		return T_NONE; /* slots follow the container's own pointer rule */
	for(int k = 0; k < p->view_count; k++) {
		struct creative_picker_rect c = {L.grid_x + (k % COLS) * L.cell,
			L.grid_y + (k / COLS) * L.cell, L.cell, L.cell};
		if(picker_in(&c, px, py))
			return T_CELL + k;
	}
	if(!picker_full(p))
		return T_NONE; /* split: the box's slots follow the container's rule */
	for(int k = 0; k < 9; k++) {
		struct gutil_button_bounds h = container_live_hotbar_cell(p->width, p->height, k);
		struct creative_picker_rect c = {h.x, h.y, h.width, h.height};
		if(picker_in(&c, px, py))
			return T_LIVE + k;
	}
	return T_NONE;
}
int creative_picker_target_at(const struct creative_picker* p, float px, float py) {
	uint8_t acts[GUTIL_HINT_ROW_MAX] = {0};
	return picker_target(p, px, py, acts);
}
/* Group tabs: the highlight as a target. */
static int picker_focus_target(const struct creative_picker* p) {
	unsigned g = p->tab;
	if(p->live >= 0 || !p->count[g])
		return T_LIVE + (p->live >= 0 ? p->live : 0);
	return T_CELL + (int)(p->sel[g] - (unsigned)p->scroll[g] * COLS);
}
MENU_ONE_COPY static void picker_focus_set(struct creative_picker* p, int target) {
	unsigned g = p->tab;
	if(target >= T_LIVE && target < T_LIVE + 9)
		p->live = (int8_t)(target - T_LIVE);
	else if(target >= T_CELL && target < T_CELL + p->view_count) {
		p->sel[g] = (uint16_t)((unsigned)p->scroll[g] * COLS + (unsigned)(target - T_CELL));
		p->live = -1;
	}
}
int creative_picker_highlight(const struct creative_picker* p, int* slot) {
	if(slot)
		*slot = -1;
	if(p->tab == TAB_INV || picker_side(p)) {
		if(slot)
			*slot = (int)p->menu.selected;
		return T_NONE;
	}
	return picker_focus_target(p);
}
/* WHAT a target is: a cell is its catalogue entry, so a scroll under a
 * resting pointer is a new target; a hint cell is its action. */
static int picker_what(const struct creative_picker* p, int target, const uint8_t* acts) {
	if(target >= T_CELL && target < T_CELL + p->view_count)
		return p->view_index[target - T_CELL];
	if(target >= T_ROW && target < T_ROW + GUTIL_HINT_ROW_MAX)
		return 0x20000 + acts[target - T_ROW];
	return target < 0 ? -1 : 0x10000 + target;
}

/* The D-pad on a group tab: one cell per press, no wrap; the grid scrolls
 * with the focus; Down from the group's LAST row goes to the live hotbar
 * cell with the same column number, Up from there returns to that row. */
static void picker_move(struct creative_picker* p, int step) {
	unsigned g = p->tab, n = p->count[g];
	if(p->live >= 0 || !n) {
		if(p->live < 0)
			p->live = 0;
		if(step == -2 && p->live > 0) p->live--;
		else if(step == 2 && p->live < 8) p->live++;
		else if(step == -1 && n) {
			unsigned s = (p->sel[g] / COLS) * COLS + (unsigned)p->live;
			p->sel[g] = (uint16_t)(s < n ? s : n - 1);
			p->live = -1;
		}
		picker_scroll_fit(p, g);
		return;
	}
	unsigned sel = p->sel[g], col = sel % COLS;
	switch(step) {
		case -2: if(col > 0) sel--; break;
		case 2: if(col < COLS - 1 && sel + 1 < n) sel++; break;
		case -1: if(sel >= COLS) sel -= COLS; break;
		case 1:
			if(sel + COLS < n) sel += COLS;
			else if(sel / COLS < (n - 1) / COLS) sel = n - 1;
			else p->live = (int8_t)col;
			break;
		default: break;
	}
	p->sel[g] = (uint16_t)sel;
	picker_scroll_fit(p, g);
}

static void picker_set_tab(struct creative_picker* p, unsigned tab) {
	if(tab >= picker_tabs(p) || tab == p->tab)
		return;
	p->tab = (uint8_t)tab;
	if(tab < CREATIVE_GROUP_COUNT)
		p->last_group = (uint8_t)tab;
	/* the pointer rule starts over on every page; window actions, the held
	 * stack and who owns the focus (pointer or D-pad) carry across */
	picker_settle_reset(p);
	if(picker_full(p) && tab < CREATIVE_GROUP_COUNT && !p->count[tab] && p->live < 0)
		p->live = 0;
	picker_view(p);
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}

/* Take: exactly ONE give request for the entry in visible cell `cell`.
 * `to_inventory` (split, Quick move): the same request, the server puts the
 * stack in the first free bag slot instead of the hotbar (server_creative.c). */
MENU_ONE_COPY static void picker_grant(struct creative_picker* p, int cell, bool to_inventory,
	container_send_fn send, void* user) {
	if(!creative_picker_access() || cell < 0 || cell >= p->view_count)
		return;
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	p->takes++;
	p->take_id = p->view[cell].id;
	send(user, &(struct server_rpc) {
		.type = SRPC_CREATIVE_GIVE,
		.payload.creative_give.id = p->view[cell].id,
		.payload.creative_give.durability = p->view[cell].durability,
		.payload.creative_give.to_inventory = to_inventory,
	});
}

/* Close. Once the Inventory tab has stepped window 0 the picker closes as
 * the inventory does (Beta's one close-window request, the server drops the
 * held stack and the 2x2: container_menu_close_step); before that there is
 * no window state of ours and it just leaves. */
static enum creative_picker_action picker_close(struct creative_picker* p, bool request,
	float dt, container_send_fn send, void* user) {
	struct window_container* wc = picker_window(p);
	if(!p->inventory_used || !wc) {
		p->menu.close_requested = false;
		audio_menu_event(MENU_SOUND_BACK, time_get());
		return CREATIVE_PICKER_CLOSE;
	}
	struct container_input in = {.close = request};
	if(container_menu_step(&p->menu, p->slots, p->slot_count, 0, 0, wc, WINDOWC_INVENTORY,
			&in, dt, send, user)) {
		p->inventory_used = false;
		return CREATIVE_PICKER_CLOSE;
	}
	return CREATIVE_PICKER_KEEP;
}

static enum creative_picker_action picker_control(struct creative_picker* p, int act,
	const uint8_t* acts, float dt, container_send_fn send, void* user) {
	if(act >= T_TAB && act < T_TAB + CREATIVE_PICKER_TABS) {
		picker_set_tab(p, (unsigned)(act - T_TAB));
		return CREATIVE_PICKER_KEEP;
	}
	if(act >= T_ROW && act < T_ROW + GUTIL_HINT_ROW_MAX) {
		if(acts[act - T_ROW] == PA_TAB)
			picker_set_tab(p, menu_tab_step(p->tab, picker_tabs(p), false, true));
		else if(acts[act - T_ROW] == PA_CLOSE)
			return picker_close(p, true, dt, send, user);
		/* Take / Pick / Split are words for the pointer: nothing is clicked */
	}
	return CREATIVE_PICKER_KEEP;
}

/* ---- the split step (two boxes) ------------------------------------------- */
static size_t picker_slot_index(const struct creative_picker* p, size_t wire) {
	for(size_t k = 0; k < p->slot_count; k++)
		if(p->slots[k].slot == wire)
			return k;
	return SIZE_MAX;
}
static int picker_slot_at(const struct creative_picker* p, float px, float py) {
	for(size_t k = 0; k < p->slot_count; k++) {
		const struct container_slot* c = &p->slots[k];
		if(px >= c->x && px < c->x + c->extent && py >= c->y && py < c->y + c->extent)
			return (int)k;
	}
	return -1;
}
/* The D-pad on the list: one cell per press, no wrap; Up / Down past the
 * page shows the next page; Right from the last column (or the row's last
 * entry) crosses to the armour cell on that row. */
static void picker_move_split(struct creative_picker* p, int step) {
	unsigned g = p->tab, n = p->count[g];
	unsigned sel = n ? p->sel[g] : 0, col = sel % COLS;
	bool cross = false;
	switch(step) {
		case -2: if(n && col > 0) sel--; break;
		case 2:
			if(n && col < COLS - 1 && sel + 1 < n) sel++;
			else cross = true;
			break;
		case -1: if(sel >= COLS) sel -= COLS; break;
		case 1:
			if(sel + COLS < n) sel += COLS;
			else if(n && sel / COLS < (n - 1) / COLS) sel = n - 1;
			break;
		default: break;
	}
	if(cross && picker_window(p)) {
		unsigned row = n ? sel / COLS - p->scroll[g] : 0;
		size_t to = picker_slot_index(p, INVENTORY_SLOT_ARMOR + (row < 3 ? row : 2));
		if(to < p->slot_count) {
			p->side = true;
			p->menu.selected = to;
			p->menu.selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
			p->menu.live_return = 0;
			p->menu.repeat = p->repeat; /* a held direction does not step again */
		}
		return;
	}
	p->sel[g] = (uint16_t)sel;
	picker_scroll_fit(p, g);
}
/* The D-pad on the Inventory box where the picture's grid differs from the
 * container's one-hotbar rule (the armour column stands beside the bag and
 * the boots beside the hotbar row): Down from the bag's last row = the
 * hotbar cell of that column, Up from a hotbar cell = the bag slot straight
 * above; boots Right = hotbar cell 0, hotbar cell 0 Left = boots; Down from
 * the boots stays; Left from the armour column = back to the list (*list).
 * SIZE_MAX = not a crossing: the container's rule applies. */
static size_t picker_cross(struct creative_picker* p, int step, bool* list) {
	size_t sel = p->menu.selected;
	if(sel >= p->slot_count)
		return SIZE_MAX;
	size_t wire = p->slots[sel].slot, last = INVENTORY_SLOT_MAIN + 18;
	int live = container_menu_live_index(&p->menu, sel);
	if(step == 1 && live < 0 && wire >= last && wire < last + COLS) {
		p->menu.live_return = sel + 1;
		return p->menu.live_first + (wire - last);
	}
	if(step == -1 && live >= 0)
		return picker_slot_index(p, last + (size_t)live);
	if(step == -2 && live == 0)
		return picker_slot_index(p, INVENTORY_SLOT_ARMOR + 3);
	if(wire >= INVENTORY_SLOT_ARMOR && wire < INVENTORY_SLOT_ARMOR + INVENTORY_SIZE_ARMOR) {
		if(step == -2) {
			*list = true;
			return sel;
		}
		if(wire == INVENTORY_SLOT_ARMOR + 3)
			return step == 2 ? p->menu.live_first : step == 1 ? sel : SIZE_MAX;
	}
	return SIZE_MAX;
}
static enum creative_picker_action picker_step_split(struct creative_picker* p,
	const struct container_input* in, bool a_down, float dt,
	container_send_fn send, void* user) {
	struct window_container* wc = picker_window(p);
	if(p->tab >= CREATIVE_GROUP_COUNT) {
		p->tab = 0;
		picker_settle_reset(p);
	}
	if(!wc)
		p->side = false;
	picker_view(p);
	bool pointer = in->pointer_valid && in->pointer_x >= 0 && in->pointer_x < p->width
		&& in->pointer_y >= 0 && in->pointer_y < p->height;
	p->pointer_available = pointer;
	if(pointer) {
		p->pointer_x = in->pointer_x;
		p->pointer_y = in->pointer_y;
		p->pointer_angle = in->pointer_angle;
	}
	/* a close already under way (window 0 still owes a reply) finishes first */
	if(p->menu.close_requested)
		return picker_close(p, false, dt, send, user);

	bool lost = gutil_settle_lost(&p->settle, pointer);
	int dir = lost ? 0 : in->left ? -2 : in->right ? 2 : in->up ? -1 : in->down ? 1 : 0;
	bool tabbing = !lost && in->previous != in->page;
	bool owns = gutil_menu_pointer_focus(&p->focus, pointer, in->pointer_x, in->pointer_y,
		dir != 0 || tabbing);
	if(tabbing) {
		/* -/+ : one tab per press; the frame does nothing else */
		picker_set_tab(p, menu_tab_step(p->tab, picker_tabs(p), in->previous, in->page));
		return CREATIVE_PICKER_KEEP;
	}
	bool a = in->pick && dir == 0;
	bool a_held = in->pick || a_down;
	uint8_t acts[GUTIL_HINT_ROW_MAX] = {0};
	bool side_before = picker_side(p);
	int before = side_before ? 0x1000 + (int)p->menu.selected : picker_focus_target(p);
	int slot_hit = pointer && wc ? picker_slot_at(p, in->pointer_x, in->pointer_y) : -1;
	int target = pointer ? picker_target(p, in->pointer_x, in->pointer_y, acts) : T_NONE;
	/* a pointer that moved since the last D-pad press owns the highlight:
	 * over a slot the Inventory box has it, over an entry the list does */
	if(owns && !lost) {
		if(slot_hit >= 0)
			p->side = true;
		else if(target >= T_CELL && target < T_LIVE) {
			picker_focus_set(p, target);
			p->side = false;
		}
	}

	/* the D-pad: on the list here; on the box the container's own step,
	 * except the crossings (the probe replays the container's key repeat, so
	 * a crossing happens exactly when it would step) */
	struct container_input m = *in;
	m.pointer_valid = pointer;
	m.close = m.previous = m.page = m.page_swap = false;
	if(lost)
		m.up = m.down = m.left = m.right = false;
	if(picker_side(p)) {
		struct gutil_menu_repeat probe = p->menu.repeat;
		int cdir = (m.up || m.down) ? (int)m.down - (int)m.up : 2 * ((int)m.right - (int)m.left);
		int step = gutil_menu_repeat_step(&probe, cdir, dt);
		bool list = false;
		size_t to = step ? picker_cross(p, step, &list) : SIZE_MAX;
		if(to < p->slot_count) {
			p->menu.repeat = probe;
			m.up = m.down = m.left = m.right = false;
			m.pick = m.split = m.quick_move = false;
			unsigned g = p->tab, n = p->count[g];
			if(!list) {
				p->menu.selected = to;
				p->menu.selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
			} else if(n) {
				/* back to the list: the last column of the row beside the
				 * armour cell (the boots: the last row), else the last entry */
				size_t wire = p->slots[to].slot - INVENTORY_SLOT_ARMOR;
				unsigned cell = ((unsigned)p->scroll[g] + (wire < 3 ? (unsigned)wire : 2u)) * COLS
					+ COLS - 1;
				p->sel[g] = (uint16_t)(cell < n ? cell : n - 1);
				p->side = false;
				p->repeat = probe;
				picker_scroll_fit(p, g);
			}
		}
	} else {
		m.up = m.down = m.left = m.right = false;
		int step = gutil_menu_repeat_step(&p->repeat, dir, dt);
		if(step) {
			picker_move_split(p, step);
			picker_view(p);
			if(pointer) /* the page may have changed under the pointer */
				target = picker_target(p, in->pointer_x, in->pointer_y, acts);
		}
	}

	/* the list, the tabs and the hint cells: the settled-pointer rule */
	int what = picker_what(p, target, acts);
	if(p->settle.armed && p->settle_what != what)
		p->settle.armed = false;
	bool rested = pointer && p->settle.armed && target >= T_CELL && target < T_LIVE
		&& p->settle.target == target;
	bool side = picker_side(p);
	int focused = side ? GUTIL_SETTLE_NONE : picker_focus_target(p), shown = focused;
	bool control = target >= T_TAB;
	int act = gutil_settled_activate(&p->settle, pointer, target, control ? NULL : &focused,
		a, a_held, GUTIL_SETTLE_NONE, 0u);
	p->settle_what = what;
	if(!control && focused != shown && focused >= T_CELL && focused < T_LIVE) {
		picker_focus_set(p, focused); /* the press brought the highlight back */
		p->side = side = false;
	}
	if(side && !pointer)
		act = GUTIL_SETTLE_NONE; /* the box's own D-pad + A below */
	enum creative_picker_action result = CREATIVE_PICKER_KEEP;
	bool close = false;
	if(act >= T_TAB) {
		if(act >= T_ROW && act < T_ROW + GUTIL_HINT_ROW_MAX && acts[act - T_ROW] == PA_CLOSE)
			close = true;
		else if(act < T_ROW)
			picker_set_tab(p, (unsigned)(act - T_TAB));
		/* the other hint cells are words for the pointer: nothing is clicked */
	} else if(act >= T_CELL && act < T_LIVE)
		picker_grant(p, act - T_CELL, false, send, user);
	/* To inventory (Quick move) on the list: pointer off screen = the
	 * highlight; pointer on screen = only the entry it has rested on */
	if(in->quick_move && dir == 0 && !lost && wc && act < T_TAB && !close) {
		if(pointer ? rested : !side) {
			int cell = pointer ? target - T_CELL : picker_focus_target(p) - T_CELL;
			if(pointer) {
				picker_focus_set(p, target);
				p->side = side = false;
			}
			picker_grant(p, cell, true, send, user);
		}
	}
	if(act < 0 && in->close)
		close = true;
	if(close)
		return picker_close(p, true, dt, send, user);

	if(wc) {
		/* the Inventory box: slots, the held stack, Drop (the container's
		 * rule). With the pointer on screen a press acts only on the SLOT
		 * under it (rested there: the container checks); with the pointer
		 * off screen only while the highlight is in the box. */
		if(pointer ? slot_hit < 0 : !side)
			m.pick = m.split = m.quick_move = false;
		bool click = m.pick || m.split || m.quick_move;
		/* a rested press on a slot puts the highlight there (the container
		 * selects it), whoever had the highlight before */
		if(click && pointer && p->menu.settle_valid && p->menu.settle_hit == slot_hit)
			p->side = side = true;
		if(side || click || m.drop)
			p->inventory_used = true;
		if(container_menu_step(&p->menu, p->slots, p->slot_count, 0, 0, wc, WINDOWC_INVENTORY,
				&m, dt, send, user))
			return CREATIVE_PICKER_CLOSE;
	}
	int after = picker_side(p) ? 0x1000 + (int)p->menu.selected : picker_focus_target(p);
	if(after != before && !(picker_side(p) && side_before))
		audio_menu_event(MENU_SOUND_FOCUS, time_get()); /* the box's own moves sound in its step */
	return result;
}

static enum creative_picker_action picker_step(struct creative_picker* p,
	const struct container_input* in, bool a_down, float dt,
	container_send_fn send, void* user) {
	if(!picker_full(p))
		return picker_step_split(p, in, a_down, dt, send, user);
	struct window_container* wc = picker_window(p);
	if(p->tab >= picker_tabs(p)) { /* the window went away under the tab */
		p->tab = 0;
		picker_settle_reset(p);
	}
	picker_view(p);
	bool pointer = in->pointer_valid && in->pointer_x >= 0 && in->pointer_x < p->width
		&& in->pointer_y >= 0 && in->pointer_y < p->height;
	p->pointer_available = pointer;
	if(pointer) {
		p->pointer_x = in->pointer_x;
		p->pointer_y = in->pointer_y;
		p->pointer_angle = in->pointer_angle;
	}
	/* a close already under way (window 0 still owes a reply) finishes first */
	if(p->menu.close_requested)
		return picker_close(p, false, dt, send, user);

	bool lost = gutil_settle_lost(&p->settle, pointer);
	int dir = lost ? 0 : in->left ? -2 : in->right ? 2 : in->up ? -1 : in->down ? 1 : 0;
	bool tabbing = !lost && in->previous != in->page;
	bool owns = gutil_menu_pointer_focus(&p->focus, pointer, in->pointer_x, in->pointer_y,
		dir != 0 || tabbing);
	if(tabbing) {
		/* -/+ : one tab per press; the frame does nothing else */
		picker_set_tab(p, menu_tab_step(p->tab, picker_tabs(p), in->previous, in->page));
		return CREATIVE_PICKER_KEEP;
	}
	bool a = in->pick && dir == 0;
	bool a_held = in->pick || a_down;
	uint8_t acts[GUTIL_HINT_ROW_MAX] = {0};
	enum creative_picker_action result = CREATIVE_PICKER_KEEP;

	if(p->tab == TAB_INV) {
		/* tabs and hint cells: the settled-pointer rule. Slots: the
		 * container's own (a menu with a live row), in container_menu_step. */
		struct container_input m = *in;
		m.pointer_valid = pointer;
		if(lost)
			m.up = m.down = m.left = m.right = false;
		int target = pointer ? picker_target(p, in->pointer_x, in->pointer_y, acts) : T_NONE;
		int what = picker_what(p, target, acts);
		if(p->settle.armed && p->settle_what != what)
			p->settle.armed = false;
		int act = gutil_settled_activate(&p->settle, pointer, target, NULL, a, a_held,
			GUTIL_SETTLE_NONE, 0u);
		p->settle_what = what;
		if(act >= 0) {
			result = picker_control(p, act, acts, dt, send, user);
			return result;
		}
		if(target >= 0)
			m.pick = m.split = m.quick_move = false; /* a control is never a slot click */
		if(m.close)
			return picker_close(p, true, dt, send, user);
		m.previous = m.page = m.page_swap = false;
		p->inventory_used = true;
		container_menu_step(&p->menu, p->slots, p->slot_count, 0, 0, wc, WINDOWC_INVENTORY,
			&m, dt, send, user);
		return CREATIVE_PICKER_KEEP;
	}

	int before = picker_focus_target(p);
	int target = pointer ? picker_target(p, in->pointer_x, in->pointer_y, acts) : T_NONE;
	/* a pointer that moved since the last D-pad press owns the highlight */
	if(owns && !lost && target >= T_CELL && target < T_TAB)
		picker_focus_set(p, target);
	int step = gutil_menu_repeat_step(&p->repeat, dir, dt);
	if(step) {
		picker_move(p, step);
		picker_view(p);
		if(pointer) /* the grid may have scrolled under the pointer */
			target = picker_target(p, in->pointer_x, in->pointer_y, acts);
	}
	int what = picker_what(p, target, acts);
	if(p->settle.armed && p->settle_what != what)
		p->settle.armed = false;
	int focused = picker_focus_target(p);
	bool control = target >= T_TAB;
	int act = gutil_settled_activate(&p->settle, pointer, target, control ? NULL : &focused,
		a, a_held, GUTIL_SETTLE_NONE, 0u);
	p->settle_what = what;
	if(!control && focused != picker_focus_target(p))
		picker_focus_set(p, focused); /* the press brought the highlight back */
	if(picker_focus_target(p) != before)
		audio_menu_event(MENU_SOUND_FOCUS, time_get());
	if(act >= T_TAB)
		result = picker_control(p, act, acts, dt, send, user);
	else if(act >= T_CELL && act < T_LIVE)
		picker_grant(p, act - T_CELL, false, send, user);
	/* a live hotbar cell is no catalogue target: A there takes nothing */
	else if(act < 0 && in->close)
		result = picker_close(p, true, dt, send, user);
	return result;
}

/* Controller loss (also called by the host on a recovery-gated frame): the
 * pointer rule forgets everything and input stays latched until every
 * button has been released. */
void creative_picker_suspend(struct creative_picker* p) {
	p->suspended = true;
	picker_settle_reset(p);
	p->pointer_available = false;
	p->menu.pointer_available = p->menu.pointer_on_slot = false;
}

enum creative_picker_action creative_picker_update(struct creative_picker* p,
	const struct input_player_frame* frame, int x, int y, int width, int height,
	float dt, container_send_fn send, void* user) {
	/* Local creative access, every frame: a picker left open across a world
	 * change or a remote join closes and sends nothing. */
	if(!creative_picker_access())
		return CREATIVE_PICKER_CLOSE;
	if(!frame || !frame->connected) {
		creative_picker_suspend(p);
		return CREATIVE_PICKER_KEEP;
	}
	/* Reconnect latch (same rule as the compact container views): after a
	 * loss, ignore input until every button has been released, so a button
	 * still held from before cannot take an item or close. */
	if(p->suspended) {
		for(int b = 0; b < IB_COUNT; b++)
			if(frame->down[b] || frame->pressed[b]) return CREATIVE_PICKER_KEEP;
		p->suspended = false;
	}
	if(width != p->width || height != p->height)
		picker_relayout(p, width, height);
	struct container_input in;
	container_menu_read_player_owned(&in, p->player, frame, x, y, width, height);
	in.close = in.close || frame->pressed[IB_HOME];
	container_compact_player_glyphs(&p->glyphs, frame);
	p->glyphs_valid = true;
	return picker_step(p, &in, frame->down[IB_GUI_CLICK], dt, send, user);
}

/* ---- paint --------------------------------------------------------------- */
static void picker_rect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, r, g, b, a);
}
MENU_ONE_COPY static void picker_slot_bg(int x, int y, int e) {
	gfx_bind_texture(&texture_gui_crafting);
	gutil_texquad(x, y, 29, 16, 18, 18, e, e);
}
static void picker_item(struct item_data* item, int x, int y, int e, int layer) {
	if(e >= 36) gutil_draw_item(item, x + (e - 32) / 2, y + (e - 32) / 2, layer);
	else gutil_draw_item_sized(item, x + 2, y + 2, e - 4, layer);
}
/* A catalogue cell: the icon alone, never the stack's "64" (r20 / r21). */
MENU_ONE_COPY static void picker_entry(const struct item_data* entry, int x, int y, int e) {
	struct item_data icon = *entry;
	icon.count = 1;
	picker_item(&icon, x, y, e, 1);
}
/* ---- the split pane: r24 opt-notab (two boxes) ---------------------------- */
static void picker_render_split(struct creative_picker* p, int width, int height) {
	struct creative_picker_layout L;
	picker_layout(p, &L);
	struct window_container* wc = picker_window(p);
	struct inventory* inv = wc ? windowc_get_latest(wc) : NULL;
	struct item_data held_item;
	bool held = picker_held(p, &held_item), side = picker_side(p);
	bool on_pointer = side && p->menu.pointer_available && p->menu.pointer_on_slot;

	gfx_texture(false);
	picker_rect(0, 0, width, height, 0, 0, 0, 160);
	gfx_texture(true);
	struct gutil_button_bounds tab_rects[CREATIVE_GROUP_COUNT], box = gb(L.box),
		inv_box = gb(L.inv_box), strip = gb(L.strip);
	for(unsigned t = 0; t < CREATIVE_GROUP_COUNT; t++)
		tab_rects[t] = picker_tab_whole(&L, t, p->tab, SPLIT_TAB_DROP);
	gutil_light_card(&box);
	if(inv)
		gutil_light_card(&inv_box);
	/* the kit's joined tabs, AFTER the box (the open tab paints over the
	 * box's top edge); closed tabs 7 rows lower (26 / 19 tall) */
	struct gutil_tab_strip tab_strip = {.count = CREATIVE_GROUP_COUNT, .active = p->tab,
		.focus = -1, .tabs = tab_rects, .labels = NULL, .joined = true, .drop = SPLIT_TAB_DROP};
	gutil_tab_strip_draw(&tab_strip);
	for(unsigned t = 0; t < CREATIVE_GROUP_COUNT; t++) {
		/* 18 px icons, centred in the drawn tab, 1 px low (the picture) */
		struct item_data icon = creative_picker_group_icon((enum creative_group)t);
		const struct creative_picker_rect* r = &L.tabs[t];
		/* round 3: the open tab's face carries its join rows; the icon stays
		 * centred in the tab above the box */
		int tall = picker_tab_whole(&L, t, p->tab, SPLIT_TAB_DROP).height - (t == p->tab ? 0 : SPLIT_TAB_DROP);
		gutil_draw_item_sized(&icon, r->x + 9, r->y + (tall - 18) / 2 + 1, 18, 1);
	}
	/* the catalogue page */
	for(int k = 0; k < L.rows * COLS; k++) {
		int cx = L.grid_x + (k % COLS) * L.cell, cy = L.grid_y + (k / COLS) * L.cell;
		picker_slot_bg(cx, cy, L.cell);
		if(k < p->view_count)
			picker_entry(&p->view[k], cx, cy, L.cell);
	}
	/* the kit's name strip: name left (white), page / count right (pale) */
	gutil_name_strip(&strip, p->name[0], p->name[1]);
	/* the Inventory box: the real window 0 */
	if(inv) {
		const uint8_t* ink = menu_material_get()->ink;
		gutil_text_rgb(L.title_x, L.title_y, "Inventory", 14, false, ink[0], ink[1], ink[2]);
		for(size_t k = 0; k < p->slot_count; k++) {
			const struct container_slot* c = &p->slots[k];
			picker_slot_bg(c->x, c->y, c->extent);
			struct item_data item;
			bool have = inventory_get_slot(inv, c->slot, &item);
			if(have && (!side || k != p->menu.selected || !held || on_pointer))
				picker_item(&item, c->x, c->y, c->extent, 1);
			else if(!have && c->slot >= INVENTORY_SLOT_ARMOR
					&& c->slot < INVENTORY_SLOT_ARMOR + INVENTORY_SIZE_ARMOR)
				/* ruling 11-22: an EMPTY armour slot always shows its piece */
				container_armour_ghost(c->x, c->y, c->extent, (int)(c->slot - INVENTORY_SLOT_ARMOR));
		}
	}
	struct gutil_hint_row row;
	uint8_t acts[GUTIL_HINT_ROW_MAX];
	if(picker_row(p, &row, acts))
		gutil_hint_row_draw(&row);
	/* ONE highlight: a slot of the box, or an entry of the list */
	struct gutil_button_bounds frame_cell = {0, 0, 0, 0};
	if(side && p->menu.selected < p->slot_count) {
		const struct container_slot* c = &p->slots[p->menu.selected];
		frame_cell = (struct gutil_button_bounds) {c->x, c->y, c->extent, c->extent};
	} else if(!side) {
		int k = picker_focus_target(p) - T_CELL;
		if(k >= 0 && k < p->view_count)
			frame_cell = (struct gutil_button_bounds) {L.grid_x + (k % COLS) * L.cell,
				L.grid_y + (k / COLS) * L.cell, L.cell, L.cell};
	}
	if(frame_cell.width)
		gutil_slot_frame(frame_cell.x, frame_cell.y, frame_cell.width);
	if(held) {
		if(p->pointer_available && (on_pointer || !side))
			gutil_draw_item(&held_item, (int)p->pointer_x - 16, (int)p->pointer_y - 16, 0);
		else if(side && frame_cell.width)
			picker_item(&held_item, frame_cell.x, frame_cell.y, frame_cell.width, 0);
	}
	if(p->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(p->pointer_x, p->pointer_y, glm_rad(p->pointer_angle), 0, 0,
			256, 256, 48, 48);
	}
}
static void picker_scrollbar(const struct creative_picker_rect* r, unsigned scroll, unsigned rows,
	unsigned total) {
	int e = GFX_GUI_SCALE;
	gfx_texture(false);
	picker_rect(r->x, r->y, r->width, r->height, 0x37, 0x37, 0x37, 255);
	picker_rect(r->x + e, r->y + e, r->width - e, r->height - e, 0xFF, 0xFF, 0xFF, 255);
	picker_rect(r->x + e, r->y + e, r->width - 2 * e, r->height - 2 * e, 0x8B, 0x8B, 0x8B, 255);
	int room = r->height - 2 * e, th = room, ty = 0;
	if(total > rows) {
		th = room * (int)rows / (int)total;
		if(th < 8) th = 8;
		ty = (room - th) * (int)scroll / (int)(total - rows);
	}
	picker_rect(r->x + e, r->y + e + ty, r->width - 2 * e, th, 0x55, 0x55, 0x55, 255);
	picker_rect(r->x + e, r->y + e + ty, r->width - 3 * e, th - e, 0xFF, 0xFF, 0xFF, 255);
	picker_rect(r->x + 2 * e, r->y + 2 * e + ty, r->width - 4 * e, th - 2 * e, 0xC6, 0xC6, 0xC6, 255);
	gfx_texture(true);
}

/* PARITY-HANDSON: the Inventory tab's figure looks like Beta's GuiInventory
 * figure (portrait_look.h): at the pointer while it owns the focus, else at
 * the centre of the focused slot, else straight ahead. */
struct portrait_look creative_picker_portrait_look(const struct creative_picker* p,
	int x, int y, int w, int h) {
	bool has = false;
	float tx = 0, ty = 0;
	if(p->pointer_available && p->focus.pointer_owner) {
		has = true;
		tx = p->pointer_x;
		ty = p->pointer_y;
	} else if(p->menu.selected < p->slot_count) {
		const struct container_slot* c = &p->slots[p->menu.selected];
		/* container_slot_extent's rule, inline: this unit links without
		 * container_menu.c in the frontend rig */
		int extent = c->extent ? c->extent : p->menu.slot_extent ? p->menu.slot_extent
			: 16 * GFX_GUI_SCALE;
		float half = extent * 0.5F;
		has = true;
		tx = c->x + half;
		ty = c->y + half;
	}
	return portrait_look_at(portrait_frame_of(x, y, w, h), has, tx, ty);
}

void creative_picker_render(struct creative_picker* p, unsigned player, int width, int height) {
	(void)player;
	if(width != p->width || height != p->height)
		return; /* the next step lays it out for this pane */
	bool full = picker_full(p), inv_tab = p->tab == TAB_INV;
	picker_view(p);
	picker_name(p); /* formatted only when the focused item changes */
	if(!full) {
		picker_render_split(p, width, height);
		return;
	}
	struct creative_picker_layout L;
	picker_layout(p, &L);
	struct window_container* wc = picker_window(p);
	struct inventory* inv = wc ? windowc_get_latest(wc) : NULL;
	struct item_data held_item;
	bool held = picker_held(p, &held_item);
	unsigned tabs = picker_tabs(p);

	gfx_texture(false);
	picker_rect(0, 0, width, height, 0, 0, 0, 150);
	gfx_texture(true);
	static const char* const tab_labels[CREATIVE_PICKER_TABS]
		= {NULL, NULL, NULL, NULL, NULL, NULL, "Inventory"};
	struct gutil_button_bounds tab_rects[CREATIVE_PICKER_TABS], box = gb(L.box), strip = gb(L.strip);
	for(unsigned t = 0; t < CREATIVE_PICKER_TABS; t++)
		tab_rects[t] = picker_tab_whole(&L, t, p->tab, GUTIL_TAB_DROP);
	gutil_light_card(&box);
	/* the kit's joined tabs, AFTER the box (r20-fable-creative: the open tab
	 * taller, panel-coloured, no line under it; closed tabs 6 rows lower) */
	struct gutil_tab_strip tab_strip = {.count = (int)tabs, .active = p->tab,
		.focus = -1, .tabs = tab_rects, .labels = tab_labels, .joined = true};
	gutil_tab_strip_draw(&tab_strip);
	for(unsigned t = 0; t < tabs; t++) {
		if(t == TAB_INV)
			continue; /* the word */
		struct item_data icon = creative_picker_group_icon((enum creative_group)t);
		const struct creative_picker_rect* r = &L.tabs[t];
		/* round 3: without the open tab's join rows (see picker_tab_faces) */
		int tall = picker_tab_whole(&L, t, p->tab, GUTIL_TAB_DROP).height - (t == p->tab ? 0 : GUTIL_TAB_DROP);
		int size = tall - 6 > 24 ? 24 : tall - 6;
		gutil_draw_item_sized(&icon, r->x + (r->width - size) / 2, r->y + (tall - size) / 2,
			size, 1);
	}
	gutil_title_strip(&strip, picker_title(p));
	if(p->name[0][0])
		gutil_text(L.strip.x + L.strip.width - 6 - p->name_w, L.strip.y + 6, p->name[0], 16, true);

	int live = -1, hide = -1;
	bool on_pointer = false;
	struct gutil_button_bounds frame_cell = {0, 0, 0, 0};
	if(!inv_tab) {
		unsigned g = p->tab;
		for(int k = 0; k < L.rows * COLS; k++) {
			int cx = L.grid_x + (k % COLS) * L.cell, cy = L.grid_y + (k / COLS) * L.cell;
			picker_slot_bg(cx, cy, L.cell);
			if(k < p->view_count)
				picker_entry(&p->view[k], cx, cy, L.cell);
		}
		picker_scrollbar(&L.scrollbar, p->scroll[g], (unsigned)L.rows,
			(p->count[g] + COLS - 1u) / COLS);
		int target = picker_focus_target(p);
		if(target >= T_LIVE)
			live = target - T_LIVE;
		else {
			int k = target - T_CELL;
			frame_cell = (struct gutil_button_bounds) {L.grid_x + (k % COLS) * L.cell,
				L.grid_y + (k / COLS) * L.cell, L.cell, L.cell};
		}
	} else if(inv) {
		on_pointer = p->menu.pointer_available && p->menu.pointer_on_slot;
		/* wave 2 (r11-creative-inv-wii-hb2): the figure stands in the kit's
		 * grey inset well, not on black */
		struct gutil_button_bounds well = gb(L.well);
		gutil_well(&well);
		/* PARITY-HANDSON (maintainer hands-on 48fde32: the figure here
		 * never followed the cursor; it was drawn at fixed 0, 0) */
		struct portrait_look look = creative_picker_portrait_look(p, L.well.x, L.well.y,
			L.well.width, L.well.height);
		container_inventory_portrait(wc, L.well.x, L.well.y, L.well.width, L.well.height,
			&look);
		const uint8_t* ink = menu_material_get()->ink;
		gutil_text_rgb(L.craft_title_x, L.craft_title_y, "Crafting", 16, false, ink[0], ink[1], ink[2]);
		gfx_bind_texture(&texture_gui_crafting);
		gutil_texquad(L.arrow.x, L.arrow.y, 90, 35, 22, 15, L.arrow.width, L.arrow.height);
		for(size_t k = 0; k < p->slot_count; k++) {
			if(container_menu_live_index(&p->menu, k) >= 0)
				continue; /* the owner's HUD draws them */
			const struct container_slot* c = &p->slots[k];
			picker_slot_bg(c->x, c->y, c->extent);
			struct item_data item;
			bool have = inventory_get_slot(inv, c->slot, &item);
			if(have && (k != p->menu.selected || !held || on_pointer))
				picker_item(&item, c->x, c->y, c->extent, 1);
			else if(!have && c->slot >= INVENTORY_SLOT_ARMOR
					&& c->slot < INVENTORY_SLOT_ARMOR + INVENTORY_SIZE_ARMOR) {
				/* an EMPTY armour slot shows its piece (ruling 11-22: never a
				 * blank placeholder): Beta's slot outline when the pack has
				 * it, else the pack's own armour icon as a ghost */
				container_armour_ghost(c->x, c->y, c->extent, (int)(c->slot - INVENTORY_SLOT_ARMOR));
			}
		}
		if(p->menu.selected < p->slot_count) {
			const struct container_slot* c = &p->slots[p->menu.selected];
			live = container_menu_live_index(&p->menu, p->menu.selected);
			if(live < 0)
				frame_cell = (struct gutil_button_bounds) {c->x, c->y, c->extent, c->extent};
			if(held && live >= 0 && !on_pointer)
				hide = live;
		}
	}

	struct gutil_hint_row row;
	uint8_t acts[GUTIL_HINT_ROW_MAX];
	if(picker_row(p, &row, acts))
		gutil_hint_row_draw(&row);
	/* ONE hotbar: the owner's live HUD; its own selector is the highlight
	 * when the focus is on it, otherwise it draws no frame. */
	if(p->owner)
		hud_menu_draw_hotbar(p->owner, width, height, &(struct hud_menu_hotbar) {
			.window = wc, .hotbar_base = INVENTORY_SLOT_HOTBAR, .focus = live, .hide_item = hide});
	if(frame_cell.width)
		gutil_slot_frame(frame_cell.x, frame_cell.y, frame_cell.width);
	if(held) {
		/* the held stack stays the player's across tabs */
		if(p->pointer_available && (on_pointer || !inv_tab))
			gutil_draw_item(&held_item, (int)p->pointer_x - 16, (int)p->pointer_y - 16, 0);
		else if(frame_cell.width)
			picker_item(&held_item, frame_cell.x, frame_cell.y, frame_cell.width, 0);
		else if(live >= 0) {
			struct gutil_button_bounds c = container_live_hotbar_cell(width, height, live);
			picker_item(&held_item, c.x, c.y, c.width, 0);
		}
	}
	if(p->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(p->pointer_x, p->pointer_y, glm_rad(p->pointer_angle), 0, 0,
			256, 256, 48, 48);
	}
}

/* ---- solo <-> split: keep the tab and every selection -------------------- */
void screen_creative_picker_to_compact(struct creative_picker* p) {
	if(!solo.width)
		return; /* never opened full screen: keep the fresh pane picker */
	int width = p->width ? p->width : 640, height = p->height ? p->height : 240;
	*p = solo;
	p->owner = &gstate.players[0];
	p->player = 0;
	picker_relayout(p, width, height);
}
void screen_creative_picker_from_compact(const struct creative_picker* p) {
	int width = solo.width ? solo.width : 640, height = solo.height >= 480 ? solo.height : 480;
	solo = *p;
	solo.owner = &gstate.players[0];
	solo.player = 0;
	picker_relayout(&solo, width, height);
}

static bool picker_solo_send(void* user, struct server_rpc* rpc) {
	(void)user;
	return svin_rpc_send(rpc);
}
static void screen_creative_picker_reset(struct screen* s, int width, int height) {
	(void)s;
	/* Entry gate: a session without local creative access (a survival world,
	 * or a remote server joined while the last world's flag is still set)
	 * gets the ordinary inventory. */
	if(!creative_picker_access()) {
		screen_set(&screen_inventory);
		return;
	}
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	input_pointer_enable(true);
	if(!solo.width) {
		creative_picker_open(&solo, &gstate.players[0], 0, width, height);
		return;
	}
	/* a re-open keeps the tab and the selections; it is a new window session */
	solo.owner = &gstate.players[0];
	solo.player = 0;
	solo.suspended = solo.inventory_used = false;
	solo.menu.close_requested = solo.menu.close_force = false;
	solo.menu.send_failed = solo.menu.return_blocked = solo.menu.server_wait = false;
	picker_relayout(&solo, width, height);
	solo.focus = (struct gutil_menu_focus) {0};
	solo.menu.focus = (struct gutil_menu_focus) {0};
}
static void screen_creative_picker_update(struct screen* s, float dt) {
	(void)s;
	/* WALKER-CREATIVE: an armed menus_dwell walker's frame (its one press,
	 * pointer off) stands in for player 1's; otherwise the owned frame. */
	static struct input_player_frame walker_frame;
	const struct input_player_frame* owner
		= menu_autopilot_player_frame(0, input_player_frame(0), &walker_frame);
	struct input_player_frame frame;
	if(!owner) {
		/* no per-player frame (single input source): the global state */
		input_prompt_frame(0, &frame);
		frame.connected = true;
		frame.pointer_valid = input_pointer(&frame.pointer_x, &frame.pointer_y,
			&frame.pointer_angle);
		const enum input_button buttons[] = {IB_GUI_UP, IB_GUI_DOWN, IB_GUI_LEFT, IB_GUI_RIGHT,
			IB_GUI_CLICK, IB_GUI_SPLIT, IB_GUI_CLICK_ALT, IB_GUI_DROP, IB_GUI_PAGE,
			IB_GUI_PREVIOUS, IB_GUI_QUICK_MOVE, IB_GUI_PAGE_SWAP, IB_INVENTORY, IB_HOME};
		for(size_t k = 0; k < sizeof buttons / sizeof *buttons; k++) {
			frame.pressed[buttons[k]] = input_pressed(buttons[k]);
			frame.down[buttons[k]] = input_held(buttons[k]) || frame.pressed[buttons[k]];
			frame.released[buttons[k]] = input_released(buttons[k]);
		}
		owner = &frame;
	}
	if(creative_picker_update(&solo, owner, 0, 0, gfx_width(), gfx_height(), dt,
			picker_solo_send, NULL) == CREATIVE_PICKER_CLOSE)
		screen_set(&screen_ingame);
}
static void screen_creative_picker_render2D(struct screen* s, int width, int height) {
	(void)s;
	creative_picker_render(&solo, 0, width, height);
}

/* WALKER-CREATIVE: hotbar + bag slots of window 0 holding `id` (id 0: the
 * EMPTY ones). -1 without a window. */
static int picker_walk_count(const struct creative_picker* p, int id) {
	struct window_container* wc = picker_window(p);
	struct inventory* inv = wc ? windowc_get_latest(wc) : NULL;
	if(!inv)
		return -1;
	int n = 0;
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SLOT_HOTBAR + INVENTORY_SIZE_HOTBAR; k++) {
		struct item_data cur;
		bool full = inventory_get_slot(inv, k, &cur) && item_get(&cur);
		if(id == 0 ? !full : (full && cur.id == id))
			n++;
	}
	return n;
}
bool screen_creative_picker_walk_view(struct creative_picker_walk_view* out) {
	*out = (struct creative_picker_walk_view) {.tab = -1, .tabs = -1, .cell = -1,
		.slot = -1, .slot_x = -1, .slot_y = -1, .armour_x = -1, .armour_y = -1,
		.take_id = -1, .free_slots = -1, .item_slots = -1, .take_slots = -1};
	const struct creative_picker* p = &solo;
	if(gstate.players[0].current_screen != &screen_creative_picker || !p->width)
		return false;
	out->tab = p->tab;
	out->tabs = (int)picker_tabs(p);
	out->takes = p->takes;
	out->take_id = p->takes ? p->take_id : -1;
	if(p->tab < CREATIVE_GROUP_COUNT && p->live < 0 && p->count[p->tab]) {
		unsigned g = p->tab;
		unsigned cell = (unsigned)p->sel[g] - (unsigned)p->scroll[g] * COLS;
		if(cell < p->view_count && p->view_key) {
			out->cell = p->sel[g];
			out->item = p->view[cell].id;
		}
	}
	if(p->tab == TAB_INV && p->menu.selected < p->slot_count) {
		const struct container_slot* sl = &p->slots[p->menu.selected];
		out->slot = (int)sl->slot;
		out->slot_x = sl->x;
		out->slot_y = sl->y;
		out->slot_w = sl->extent;
		struct creative_picker_layout L;
		picker_layout(p, &L);
		out->armour_x = L.armour_x;
		out->armour_y = L.armour_y;
		out->armour_w = L.armour_cell;
		out->armour_h = INVENTORY_SIZE_ARMOR * L.armour_cell + L.armour_gap;
	}
	out->free_slots = picker_walk_count(p, 0);
	out->item_slots = out->item > 0 ? picker_walk_count(p, out->item) : 0;
	out->take_slots = out->take_id > 0 ? picker_walk_count(p, out->take_id) : 0;
	return true;
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* The target the picker draws HIGHLIGHTED (enum creative_picker_target). */
int screen_picker_test_highlight(void) {
	return creative_picker_highlight(&solo, NULL);
}
struct creative_picker* screen_picker_test_solo(void) {
	return &solo;
}
#endif

struct screen screen_creative_picker = {
	.reset = screen_creative_picker_reset,
	.update = screen_creative_picker_update,
	.render2D = screen_creative_picker_render2D,
	.render3D = NULL,
	.render_world = true,
};
