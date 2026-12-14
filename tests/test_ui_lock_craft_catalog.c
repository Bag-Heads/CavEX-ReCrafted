/*
	This file is part of CaveWii_v2 (a CavEX/fCavEX derivative).

	CaveWii_v2 is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CaveWii_v2 is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CaveWii_v2.  If not, see <http://www.gnu.org/licenses/>.
*/

/* UI card 13 -- the crafting STATION: personal inventory (2x2) and crafting
 * table (3x3) as one screen of two boxes over the live HUD hotbar, with the
 * "Can make now" view over the approved catalog.
 *
 * Sections (UI13_ONLY=<letter> runs one):
 *   G  geometry: the -hb2 pins (recipe cells, bag, grid), tab arrow tips
 *      207 px apart, every box / slot / tab / dot clear of the HUD hearts
 *      block and hotbar (screen_ingame_hud_layout), full + split, 640/802
 *   H  live hotbar: the 9 descriptors are the HUD cells with the ACTIVE
 *      window's wire ids (inventory 36.., workbench 37..)
 *   C  "Can make now": empty / changing inventories, 2x2 vs 3x3, exactly
 *      the preflight-OK entries, catalog counts unchanged
 *   I  idle cost: ZERO preflight calls on 600 idle frames; a change (also
 *      an in-place server slot update) rebuilds exactly once
 *   A  preview id == name id == the id A sends; one request per A; full
 *      output space refused; denied + timed-out reply; nothing predicted
 *   O  online: one-press craft drives lockstep window clicks, ordinary clicks still work
 *   F  stable focus when the list changes under it
 *   N  D-pad: recipe box <-> window box <-> live hotbar crossings
 *   X  the pointer checklist 1-6 at this screen's call sites
 *   S  two owners independent
 *   T  tabs: -/+ one page with wrap over 9 pages, walker observers
 *   R  render smoke: full + split paint without touching the HUD band
 * SPLITINV-MATCH (2026-11-23):
 *   E  the r20 pictures' edges (the box = Beta's container frame nine-sliced,
 *      raised tabs = its top, the well = the slot nine-sliced, the highlight
 *      = the pack's selector frame) and where the highlight opens (split
 *      personal: the first recipe of "Can make" once the list has landed)
 * Round 2 (R-UI13a):
 *   D  M1: the dirty signature covers every preflight input (pin / NBT
 *      record, invalidated, transaction pending)
 *   Z  H2: settlement is on the recipe, not the screen cell -- a rebuild
 *      that replaces the recipe under the pointer / the Craft cell / the
 *      D-pad highlight right before A crafts nothing
 *   P  M2: idle frames measure no string and rebuild no view; measured
 *      cold + dirty rebuild cost (worst-case catalogue) and per-owner sizes
 *   M  H1: the Manual Grid in the locked look -- one live hotbar (the
 *      owner's HUD), split inside rows 24..111, the pointer checklist
 * Round 3 (R-UI13b):
 *   W  C1: the "Can make now" rebuild is time-sliced -- every step (and
 *      the open) runs at most RECIPE_STATION_SLICE preflights (full) or
 *      half of it per split pane, two split owners together never more
 *      than RECIPE_STATION_SLICE in one frame; a stream of 20 dirty events
 *      per second for 5 s keeps the bound and the shown list complete; the
 *      list converges within ceil(145 / slice) + 1 steps of the last change
 *      and equals a fresh preflight of every entry; idle again after
 *   L  L2: the Manual Grid forgets a hint cell settled before a controller
 *      loss (a press on the second frame back acts on nothing)
 * Sections C, I, F, S, D, Z, P land the sliced list with land() (steps until
 * the back sweep has been swapped in) where r2 needed one step.
 * SPLITINV-R12 (maintainer 2026-11-22, "doesn't look like the approved
 * design"): the split pane is the ORIGINAL r12-split picture.
 *   Q  split geometry pinned to the measured r12 numbers (boxes, 34 px
 *      recipes, 30 px bag / armour, the hotbar as the 4th row inside the
 *      window box, tabs 36 px with the open one raised, no title), the
 *      drawn pane (no HUD hotbar / hearts, hotbar items in the box row, name
 *      + needs row, every quad inside the boxes / rail / hint row), the hint
 *      row per controller, the D-pad onto and off the in-box hotbar
 *   V  full screen byte-identical: render digests pinned on f7dc22152
 *   U  round 2: both split panes (upper one 18 rows lower, TV-safe), the
 *      chevrons drawn == hit, r12 nits (armour outlines, 16 x 12 tick, no
 *      recipe-cell counts, the pale ring), Down/Up recipes <-> box hotbar,
 *      pointer transactions on the box hotbar (offline + online reject /
 *      correction) in both panes
 *   Y  round 3: split-only raised tabs (card 02's tab draw pinned
 *      byte-identical), sideways-then-Up, the thin needs arrow, chevron rows */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "entity/entity.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/container_compact.h"
#include "game/gui/container_menu.h"
#include "game/gui/menu_header.h"
#include "game/gui/hud_survival_row.h"
#include "game/gui/recipe_browser.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "item/recipe.h"
#include "item/window_container.h"
#include "network/client_interface.h"
#include "network/inventory_crafting.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"
#include "platform/time.h"

static int failures;
static const char* section = "?";
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			if(failures < 80) { \
				printf("  FAIL [%s] %s:%d: ", section, __FILE__, __LINE__); \
				printf(__VA_ARGS__); \
				printf("\n"); \
			} \
			failures++; \
		} \
	} while(0)

/* ---- link-time doubles ---------------------------------------------------- */
struct quad { bool textured; int x, y, w, h; uint8_t r, g, b; bool blended; };
static bool blend_on; /* the blend state the last gfx_blending call left */
static struct quad quads[8192];
static int nquads;
static bool recording, tex_on = true;
static struct input_player_frame frames[2];
static unsigned preflights;
/* SPLITINV-R12: item draws (Q) and a digest of everything drawn (V) */
struct drawn_item { int id, x, y, size, count; };
static struct drawn_item ditems[1024];
static int nditems;
static bool digesting;
static uint32_t digest;
static void dmix(const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t k = 0; k < n; k++) { digest ^= b[k]; digest *= 16777619u; }
}
static void item_drawn(const struct item_data* item, int x, int y, int size, int layer) {
	if(recording && nditems < 1024)
		ditems[nditems++] = (struct drawn_item) {item ? item->id : -1, x, y, size, item ? item->count : 0};
	if(digesting) {
		int v[6] = {item ? item->id : -1, item ? item->count : 0, x, y, size, layer};
		dmix(v, sizeof v);
	}
}
#ifndef RECIPE_STATION_SLICE /* the r2 header (behavioural RED run only) */
#define RECIPE_STATION_SLICE 8
#endif

void __wrap_gfx_bind_texture(struct tex_gfx* t) {
	if(digesting) {
		long long d = (long long)((intptr_t)t - (intptr_t)&texture_gui_crafting);
		dmix(&d, sizeof d);
	}
}
void __wrap_gfx_texture(bool enabled) {
	tex_on = enabled;
	if(digesting) { uint8_t e = enabled ? 3 : 2; dmix(&e, 1); }
}
void __wrap_gfx_blending(enum gfx_blend mode) {
	blend_on = mode != MODE_OFF;
	if(digesting) { int m = (int)mode + 16; dmix(&m, sizeof m); }
}
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
void __wrap_gfx_write_buffers(bool a, bool b, bool c) { (void)a; (void)b; (void)c; }
void __wrap_gfx_depth_range(float a, float b) { (void)a; (void)b; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	if(digesting) {
		uint8_t tag = tex_on;
		dmix(&tag, 1);
		dmix(&n, sizeof n);
		if(v) dmix(v, 3 * n * sizeof(*v));
		if(c) dmix(c, 4 * n);
		if(uv && tex_on) dmix(uv, 2 * n * sizeof(*uv));
	}
	if(!recording || n != 4 || nquads >= 8192)
		return;
	int minx = v[0], maxx = v[0], miny = v[1], maxy = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < minx) minx = v[3 * k];
		if(v[3 * k] > maxx) maxx = v[3 * k];
		if(v[3 * k + 1] < miny) miny = v[3 * k + 1];
		if(v[3 * k + 1] > maxy) maxy = v[3 * k + 1];
	}
	quads[nquads++] = (struct quad) {tex_on, minx, miny, maxx - minx, maxy - miny,
		c ? c[0] : 0, c ? c[1] : 0, c ? c[2] : 0, blend_on};
}
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	item_drawn(item, x, y, 32, layer);
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	item_drawn(item, x, y, size, layer);
}
void __wrap_container_inventory_portrait(struct window_container* wc, int x,
	int y, int w, int h,
	const struct portrait_look* look) {
	(void)wc; (void)x; (void)y; (void)w; (void)h; (void)look;
}
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	*f = frames[player < 2 ? player : 0];
}
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event; (void)now;
}
enum recipe_craft_reason __real_inventory_crafting_one_batch_preflight(
	const struct inventory*, enum window_type, uint16_t);
enum recipe_craft_reason __wrap_inventory_crafting_one_batch_preflight(
	const struct inventory* inv, enum window_type type, uint16_t recipe) {
	preflights++;
	return __real_inventory_crafting_one_batch_preflight(inv, type, recipe);
}

/* ---- fixtures ------------------------------------------------------------ */
static void make_frame(struct input_player_frame* f, int fam) {
	static const enum input_category cat[3] = {INPUT_CAT_NUNCHUK,
		INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
	*f = (struct input_player_frame) {.connected = true, .category = cat[fam]};
	for(int b = 0; b < IB_COUNT; b++)
		f->glyphs[b] = -1;
	f->glyphs[IB_GUI_UP] = f->glyphs[IB_GUI_DOWN] = 24;
	f->glyphs[IB_GUI_LEFT] = f->glyphs[IB_GUI_RIGHT] = 24;
	f->glyphs[IB_GUI_CLICK] = fam == 0 ? 0 : fam == 1 ? 10 : 32;
	f->glyphs[IB_INVENTORY] = fam == 0 ? 2 : fam == 1 ? 12 : 35;
	f->glyphs[IB_GUI_SPLIT] = fam == 0 ? 1 : fam == 1 ? 11 : 33;
	f->glyphs[IB_GUI_QUICK_MOVE] = fam == 0 ? 8 : fam == 1 ? 13 : 34;
	f->glyphs[IB_GUI_PREVIOUS] = fam == 0 ? 6 : fam == 1 ? 22 : 37;
	f->glyphs[IB_GUI_PAGE] = fam == 0 ? 5 : fam == 1 ? 23 : 38;
	f->glyphs[IB_GUI_DROP] = fam == 0 ? 3 : fam == 1 ? 6 : 36;
	f->glyphs[IB_GUI_PAGE_SWAP] = fam == 0 ? 7 : fam == 1 ? 21 : 39;
}
static struct container_glyphs glyphs_of(int fam) {
	struct input_player_frame f;
	make_frame(&f, fam);
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &f);
	return g;
}

struct capture {
	unsigned clicks, closes, crafts;
	uint16_t craft_recipe;
	struct server_rpc last;
};
static bool capture_send(void* user, struct server_rpc* rpc) {
	struct capture* out = user;
	out->last = *rpc;
	out->clicks += rpc->type == SRPC_WINDOW_CLICK;
	out->closes += rpc->type == SRPC_WINDOW_CLOSE;
	if(rpc->type == SRPC_RECIPE_CRAFT) {
		out->crafts++;
		out->craft_recipe = rpc->payload.recipe_craft.recipe_index;
	}
	return true;
}

struct rect { int x, y, w, h; };
static bool overlap(struct rect a, struct rect b) {
	return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
static struct rect R(struct menu_rect m) { return (struct rect) {m.x, m.y, m.w, m.h}; }
static struct rect B(struct gutil_button_bounds m) { return (struct rect) {m.x, m.y, m.width, m.height}; }

static struct window_container wcs[2][2]; /* [owner][inventory, workbench] */
static bool created[2][2];
static void reset_session(unsigned p) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	for(int k = 0; k < 2; k++) {
		if(created[p][k]) windowc_destroy(&wcs[p][k]);
		created[p][k] = true;
		memset(&wcs[p][k], 0, sizeof(wcs[p][k]));
		assert(windowc_create(&wcs[p][k], k ? WINDOW_TYPE_WORKBENCH : WINDOW_TYPE_INVENTORY,
			k ? CRAFTING_SIZE : INVENTORY_SIZE));
	}
	s->windows[WINDOWC_INVENTORY] = &wcs[p][0];
	s->windows[WINDOWC_CRAFTING] = &wcs[p][1];
	s->visible_window = -1;
}
static struct window_container* win(unsigned p, bool table) { return &wcs[p][table ? 1 : 0]; }
static void put(unsigned p, bool table, size_t slot, int id, int count) {
	inventory_set_slot(windowc_get_latest(win(p, table)), slot,
		(struct item_data) {.id = (uint16_t)id, .count = (uint8_t)count});
}
static size_t main_base(bool table) { return table ? CRAFTING_SLOT_MAIN : INVENTORY_SLOT_MAIN; }
static struct recipe_browser* open_station(unsigned p, bool table, int W, int H) {
	struct client_session* s = &gstate.players[p];
	s->visible_window = table ? WINDOWC_CRAFTING : -1;
	bool ok = recipe_station_open(&s->recipes, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY,
		win(p, table), 0, W, H);
	assert(ok);
	/* r3: the cold list is sliced; land it without stepping any input */
	for(int k = 0; k < 64 && !s->recipes.station.cache_valid; k++)
		recipe_station_refresh(&s->recipes, win(p, table));
	assert(s->recipes.station.cache_valid);
	return &s->recipes;
}
static enum recipe_station_result step(unsigned p, bool table, struct container_input in,
	struct capture* c) {
	struct container_glyphs g = glyphs_of(0);
	struct capture dummy = {0};
	return recipe_station_step(&gstate.players[p].recipes, &gstate.players[p], p,
		win(p, table), &in, &g, .016F, capture_send, c ? c : &dummy);
}
static void idle(unsigned p, bool table, int n) {
	for(int k = 0; k < n; k++) step(p, table, (struct container_input) {0}, NULL);
}
/* r3: idle steps until the shown list describes the window's content (the
 * sliced back sweep has landed); returns the steps it took. */
static int land(unsigned p, bool table) {
	const struct recipe_station* s = &gstate.players[p].recipes.station;
	int n = 0;
	do {
		idle(p, table, 1);
		n++;
	} while(n < 200 && (!s->cache_valid || s->cache_signature != recipe_station_signature(win(p, table))));
	return n;
}
/* r3: the steps a full sweep needs at this pane's slice */
static int sweep_steps(int H) {
	int k = H >= 480 ? RECIPE_STATION_SLICE : RECIPE_STATION_SLICE / CLIENT_LOCAL_PLAYERS;
	return (RECIPE_CATALOG_ENTRIES + k - 1) / k;
}
static int entry_index_of_recipe_result(const struct recipe_browser* b, int result_id) {
	const struct recipe_station* s = &b->station;
	for(unsigned k = 0; k < s->list_count; k++) {
		struct recipe_browser_entry be;
		/* the station's own list -> registration -> result */
		static struct recipe_browser probe;
		probe = *b;
		probe.station.cell = (uint8_t)k;
		uint16_t rec = recipe_station_recipe(&probe);
		if(recipe_browser_entry_at(rec, &be) && be.result.id == result_id)
			return (int)k;
	}
	return -1;
}

/* ---- G: geometry ---------------------------------------------------------- */
static void section_g(void) {
	section = "G";
	struct recipe_station_layout L;
	recipe_station_layout(3, 640, 480, &L);
	CHECK(L.grid_x == 67 && L.grid_y == 104 && L.cell == 36 && L.cols == 5 && L.rows == 6,
		"full recipe cells 36 px at 67,104 (5 x 6), got %d,%d %d", L.grid_x, L.grid_y, L.cell);
	CHECK(L.bag_x == 303 && L.bag_y == 244 && L.bag_cell == 32, "full bag 32 px at 303,244");
	CHECK(L.input_cell == 36 && L.output_cell == 36, "full 3x3 + result 36 px");
	recipe_station_layout(2, 640, 480, &L);
	CHECK(L.armour_cell == 30 && L.input_cell == 36 && L.bag_cell == 32, "personal armour 30, 2x2 36, bag 32");
	recipe_station_layout(2, 640, 240, &L);
	/* DESIGN-BUILD 11-22 re-pin: r20 = 6 x 3 at 25 px (section Q pins the rest) */
	CHECK(L.cols == 6 && L.rows == 3 && L.cell == 25, "split recipes 6 x 3 at 25 px");
	CHECK(L.input_x < 0, "split: no crafting grid on screen (Manual Grid route)");
	/* tab arrows. Wave 2 re-pin (DESIGN-BUILD 11-22 R2.6, section J): the
	 * chevrons are centred in two light buttons 2 px from the tabs, centres
	 * 211 px apart (x 52 / 263). r13-table-wii-hb2 cuts them into a rail with
	 * the tips 207 px apart (x 53 / 260); the kit look has no rail. Was: the
	 * font's "<" ">" with the tips 205..209 px apart. */
	recipe_station_layout(3, 640, 480, &L);
	struct menu_tab_strip strip;
	CHECK(recipe_station_tab_strip(&L, 0, &strip) && strip.arrows && strip.count == RECIPE_STATION_TABS
		&& strip.fits, "full tab wheel: 5 tabs + arrows, fits");
	int centre_l = strip.prev.x + strip.prev.w / 2, centre_r = strip.next.x + strip.next.w / 2;
	/* maintainer call 3 (2026-11-23): the chevrons are cut into the RAIL's
	 * ends as the pictures draw them (render_r11_fable.py astra_rail: centres
	 * 16 px inside the left end and 17 inside the right of the 236 px rail at
	 * x 39): rect centres 55 / 259. Was the kit look's two buttons, 52 / 263. */
	CHECK(centre_l == 55 && centre_r == 259, "arrow centres %d / %d, want 55 / 259", centre_l, centre_r);
	/* clearance: nothing of the station on the HUD hearts block or hotbar,
	 * nothing above the safe top, both stations, full + split, 640 / 802.
	 * SPLITINV-R12 re-pin (split only): split menus hide the pane's hearts
	 * and HUD hotbar (maintainer 2026-11-20 late), and the approved r12
	 * split picture puts the tab rail from pane row 16 (the open tab from
	 * row 6) and the boxes down to row 177. So in a split pane: no HUD is
	 * drawn (section Q), the boxes stay inside rows 6..177 of the pane and
	 * the window box holds every slot, the hotbar row included. Full
	 * screen: unchanged. */
	static const int widths[2] = {640, 802};
	for(int g = 2; g <= 3; g++)
		for(int wi = 0; wi < 2; wi++)
			for(int h = 0; h < 2; h++) {
				int W = widths[wi], H = h ? 240 : 480;
				recipe_station_layout((unsigned)g, W, H, &L);
				struct screen_ingame_hud_layout hud;
				screen_ingame_hud_layout(W, H, &hud);
				struct rect boxes[4] = {R(L.left), R(L.right), R(L.tabs), {0, 0, 0, 0}};
				for(int k = 0; k < 3; k++) {
					if(H < 480) {
						/* r20 (lower pane, b = 12): a box may use rows b .. b+171 */
						CHECK(boxes[k].y >= 12 && boxes[k].y + boxes[k].h <= 12 + 172,
							"grid %d %dx%d box %d rows %d..%d outside r20's 12..183", g, W, H, k,
							boxes[k].y, boxes[k].y + boxes[k].h - 1);
						continue;
					}
					/* MAINTAINER CALL 9 (2026-11-23, merge/STATE.md "CALLS": "full-
					 * screen inventory box = B, as tall as the picture (box
					 * reaches the hearts row; worn armour bar may be covered -
					 * maintainer accepted)"). The boxes are the lock pictures'
					 * 296 rows (58..353) and so lie over the first 9 rows of
					 * the HUD's armour / air row (345..362). This pin used to
					 * say "nothing of the station on the HUD hearts block";
					 * it now says: never past row 353, never on the hearts'
					 * own row (363 on), never on the hotbar. */
					int hearts_row = hud.hearts.y + 18; /* armour / air row 18 rows, then the hearts */
					CHECK(boxes[k].y + boxes[k].h <= 354 && boxes[k].y + boxes[k].h <= hearts_row
						&& hud.hearts.y == 345 && !overlap(boxes[k], B(hud.hotbar)),
						"grid %d %dx%d box %d (%d,%d %dx%d) on the hearts row or the hotbar (armour row from %d)", g, W,
						H, k, boxes[k].x, boxes[k].y, boxes[k].w, boxes[k].h, hud.hearts.y);
					if(k < 2)
						CHECK(boxes[k].y == 58 && boxes[k].h == 296,
							"grid %d %dx%d box %d rows %d..%d, want the pictures' 58..353", g, W, H, k, boxes[k].y,
							boxes[k].y + boxes[k].h - 1);
					CHECK(boxes[k].y >= 24, "grid %d %dx%d box %d above the safe top", g, W, H, k);
				}
				reset_session(0);
				struct recipe_browser* b = open_station(0, g == 3, W, H);
				const struct recipe_station* s = &b->station;
				for(size_t k = 0; k < s->slot_count; k++) {
					if(H >= 480 && container_menu_live_index(&s->menu, k) >= 0) continue;
					int e = s->slots[k].extent;
					struct rect r = {s->slots[k].x, s->slots[k].y, e, e};
					CHECK(H < 480 || (!overlap(r, B(hud.hearts)) && !overlap(r, B(hud.hotbar))),
						"grid %d %dx%d slot %zu on the HUD", g, W, H, s->slots[k].slot);
					CHECK(r.x >= R(L.right).x && r.x + r.w <= R(L.right).x + R(L.right).w
						&& r.y >= R(L.right).y && r.y + r.h <= R(L.right).y + R(L.right).h,
						"grid %d %dx%d slot %zu outside its box", g, W, H, s->slots[k].slot);
				}
				struct rect cells = {L.grid_x, L.grid_y, L.cols * L.cell, L.rows * L.cell};
				CHECK(cells.x >= L.left.x && cells.x + cells.w <= L.left.x + L.left.w
					&& cells.y >= L.left.y && cells.y + cells.h <= L.left.y + L.left.h,
					"grid %d %dx%d recipe cells outside the recipe box", g, W, H);
			}
	/* catalog counts unchanged: "Can make now" is a view, not a category */
	CHECK(recipe_catalog_category_count() == 8 && RECIPE_STATION_PAGES == 9,
		"8 categories, 9 pages");
}

/* ---- H: live hotbar -------------------------------------------------------- */
static void section_h(void) {
	section = "H";
	for(int t = 0; t < 2; t++)
		for(int h = 0; h < 2; h++) {
			int W = 640, H = h ? 240 : 480;
			reset_session(0);
			struct recipe_browser* b = open_station(0, t, W, H);
			const struct recipe_station* s = &b->station;
			CHECK(s->menu.live_count == 9, "live row declared");
			for(int k = 0; k < 9; k++) {
				const struct container_slot* d = &s->slots[s->menu.live_first + (size_t)k];
				struct gutil_button_bounds c = container_live_hotbar_cell(W, H, k);
				/* SPLITINV-R12 re-pin: in a split pane the live row is the
				 * window box's 4th row (r12), not the HUD cell (section Q) */
				if(h)
					c = (struct gutil_button_bounds) {331 + 30 * k, 136, 30, 30}; /* r20 */
				CHECK(d->x == c.x && d->y == c.y && d->extent == c.width,
					"t%d h%d live %d at the %s cell", t, h, k, h ? "in-box hotbar" : "HUD");
				CHECK(d->slot == main_base(t) + 27 + (size_t)k,
					"t%d live %d wire %zu, want %zu", t, k, d->slot, main_base(t) + 27 + (size_t)k);
			}
			CHECK(s->slot_count == (t ? (h ? 36 : 46) : (h ? 40 : 45)),
				"t%d h%d descriptor count %u", t, h, s->slot_count);
		}
}

/* ---- C: Can make now -------------------------------------------------------- */
static void section_c(void) {
	section = "C";
	reset_session(0);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	CHECK(b->station.page == RECIPE_STATION_CAN_MAKE, "opens on Can make now");
	CHECK(b->station.can_count == 0 && b->station.list_count == 0, "empty inventory: nothing listed");
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	land(0, false);
	CHECK(b->station.list_count >= 1 && entry_index_of_recipe_result(b, BLOCK_PLANKS) >= 0,
		"one log lists Planks (%u listed)", b->station.list_count);
	/* exactly the preflight-OK entries */
	{
		unsigned listed = b->station.can_count, ok = 0;
		struct inventory* inv = windowc_get_latest(win(0, false));
		/* re-derive independently from the registry through the catalog */
		for(unsigned c = 0; c < recipe_catalog_category_count(); c++)
			for(unsigned f = 0; f < recipe_catalog_family_count(c); f++)
				for(unsigned v = 0; v < recipe_catalog_variant_count(c, f); v++) {
					struct recipe_catalog_entry e;
					recipe_catalog_lookup(c, f, v, &e);
					ok += __real_inventory_crafting_one_batch_preflight(inv,
						WINDOW_TYPE_INVENTORY, e.recipe) == RECIPE_CRAFT_OK;
				}
		CHECK(listed == ok, "listed %u, preflight-OK %u", listed, ok);
	}
	/* 2x2 vs 3x3: planks + sticks make a wooden pickaxe only on the table */
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_PLANKS, 3);
	put(0, false, INVENTORY_SLOT_MAIN + 1, ITEM_STICK, 2);
	b = open_station(0, false, 640, 480);
	CHECK(entry_index_of_recipe_result(b, ITEM_WOOD_PICKAXE) < 0, "2x2 never lists a 3x3 recipe");
	CHECK(entry_index_of_recipe_result(b, BLOCK_WORKBENCH) < 0, "3 planks: no crafting table");
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_PLANKS, 4);
	land(0, false);
	CHECK(entry_index_of_recipe_result(b, BLOCK_WORKBENCH) >= 0, "4 planks: crafting table listed");
	reset_session(1);
	put(1, true, CRAFTING_SLOT_MAIN, BLOCK_PLANKS, 3);
	put(1, true, CRAFTING_SLOT_MAIN + 1, ITEM_STICK, 2);
	struct recipe_browser* t = open_station(1, true, 640, 480);
	CHECK(entry_index_of_recipe_result(t, ITEM_WOOD_PICKAXE) >= 0, "table lists the wooden pickaxe");
	/* a held stack makes the one-request craft refuse: nothing is listed */
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	b = open_station(0, false, 640, 480);
	windowc_get_latest(win(0, false))->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 1};
	land(0, false);
	CHECK(b->station.list_count == 0, "held stack: preflight refuses everything (%u)", b->station.list_count);
	windowc_get_latest(win(0, false))->picked_item = (struct item_data) {0};
}

/* ---- I: idle cost ------------------------------------------------------------ */
static void section_i(void) {
	section = "I";
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 2);
	preflights = 0;
	struct recipe_browser* b = open_station(0, false, 640, 480);
	unsigned cold = preflights;
	CHECK(cold == RECIPE_CATALOG_ENTRIES, "cold list: one preflight per entry (%u)", cold);
	uint32_t builds = b->station.cache_builds;
	preflights = 0;
	idle(0, false, 600);
	CHECK(preflights == 0, "600 idle frames ran %u preflights", preflights);
	CHECK(b->station.cache_builds == builds, "idle frames rebuilt");
	/* render does not preflight either */
	struct container_glyphs g = glyphs_of(0);
	for(int k = 0; k < 10; k++)
		recipe_station_render(b, &gstate.players[0], win(0, false), &g);
	CHECK(preflights == 0, "render ran %u preflights", preflights);
	/* an in-place server slot update (no new revision) is a dirty signal */
	windowc_slot_change(win(0, false), INVENTORY_SLOT_MAIN + 5,
		(struct item_data) {.id = BLOCK_PLANKS, .count = 4});
	land(0, false);
	idle(0, false, 3);
	CHECK(b->station.cache_builds == builds + 1, "slot update: one rebuild (%u)", b->station.cache_builds - builds);
	CHECK(preflights == RECIPE_CATALOG_ENTRIES, "one rebuild = %u preflights", preflights);
	/* tabs and navigation are not dirty signals */
	preflights = 0;
	for(int k = 0; k < 20; k++) {
		step(0, false, (struct container_input) {.page = true}, NULL);
		idle(0, false, 1);
	}
	CHECK(preflights == 0, "tabbing ran %u preflights", preflights);
}

/* ---- A: one id, one request ---------------------------------------------------- */
static void section_a(void) {
	section = "A";
	gstate.remote_session = false;
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	int at = entry_index_of_recipe_result(b, BLOCK_PLANKS);
	CHECK(at >= 0, "planks listed");
	b->station.slots_focus = false;
	step(0, false, (struct container_input) {.page_swap = false}, NULL);
	/* select planks with the D-pad from cell 0 */
	for(int k = 0; k < at; k++) {
		step(0, false, (struct container_input) {.right = true}, NULL);
		idle(0, false, 1);
	}
	uint16_t shown = recipe_station_recipe(b);
	struct recipe_browser_entry e;
	CHECK(recipe_browser_entry_at(shown, &e) && e.result.id == BLOCK_PLANKS, "highlight is planks");
	CHECK(recipe_browser_selected_index(b) == shown, "the catalog selection names the same registration");
	struct recipe_browser_entry preview;
	CHECK(recipe_browser_selected(b, 0, &preview) && preview.result.id == e.result.id, "preview == highlight");
	struct capture c = {0};
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 1 && c.craft_recipe == shown, "A sent %u requests, recipe %u (shown %u)",
		c.crafts, c.craft_recipe, shown);
	CHECK(b->pending, "pending after A");
	CHECK(windowc_get_latest(win(0, false))->items[INVENTORY_SLOT_MAIN].id == BLOCK_LOG, "nothing predicted");
	idle(0, false, 1);
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 1, "second A while pending sent again");
	/* denied reply */
	gstate.players[0].craft_pending = false;
	gstate.players[0].craft_reason = RECIPE_CRAFT_NO_CAPACITY;
	gstate.players[0].craft_reply_serial++;
	idle(0, false, 1);
	CHECK(!b->pending && b->has_reason && b->reason == RECIPE_CRAFT_NO_CAPACITY, "denied reply kept with its reason");
	/* timed-out reply */
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	b = open_station(0, false, 640, 480);
	b->station.slots_focus = false;
	c = (struct capture) {0};
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 1, "craft sent");
	gstate.players[0].craft_reply_serial++; /* local retirement, still pending */
	idle(0, false, 1);
	CHECK(!b->pending && b->reason == RECIPE_CRAFT_TIMED_OUT, "timed out reported");
	/* full output space: the re-check before sending refuses */
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	for(int k = 1; k < 36; k++) put(0, false, INVENTORY_SLOT_MAIN + (size_t)k, BLOCK_COBBLESTONE, 64);
	b = open_station(0, false, 640, 480);
	b->station.slots_focus = false;
	recipe_station_set_page(b, 8); /* Materials */
	c = (struct capture) {0};
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 0, "a refused recipe sent a request");
	/* a list entry whose ingredients vanish since the cache: A re-checks */
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	b = open_station(0, false, 640, 480);
	b->station.slots_focus = false;
	inventory_set_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_MAIN, (struct item_data) {0});
	c = (struct capture) {0};
	b->station.cache_signature = recipe_station_signature(win(0, false)); /* stale cache */
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 0, "stale cache sent a craft");
}

/* ---- O: online ----------------------------------------------------------------- */
static void section_o(void) {
	section = "O";
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	gstate.remote_session = true;
	b->station.slots_focus = false;
	struct capture c = {0};
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 0 && b->pending && gstate.players[0].craft_pending,
		"online: one-press craft initiated via lockstep window clicks");
	CHECK(c.clicks == 1 && c.last.type == SRPC_WINDOW_CLICK
		&& c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN
		&& !c.last.payload.window_click.right_click
		&& !c.last.payload.window_click.quick_move,
		"online craft click 1 picked source slot (%u, slot %d)",
		c.clicks, c.last.payload.window_click.slot);
	/* Mid-craft input lock: PAGE_SWAP and duplicate A are ignored while pending */
	step(0, false, (struct container_input) {.page_swap = true}, &c);
	CHECK(!b->station.slots_focus && c.clicks == 1,
		"online craft: PAGE_SWAP locked while pending");
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.clicks == 1, "online craft: no second click sent before ACK");
	/* ACK click 1 -> click 2 places into grid slot 1 */
	struct client_rpc ack = {.type = CRPC_WINDOW_TRANSACTION,
		.payload.window_transaction = {.window = WINDOWC_INVENTORY,
			.action_id = c.last.payload.window_click.action_id, .accepted = true}};
	CHECK(client_session_window_reply(&gstate.players[0], &ack), "online craft ack 1");
	step(0, false, (struct container_input) {0}, &c);
	CHECK(c.clicks == 2 && c.last.payload.window_click.slot == INVENTORY_SLOT_CRAFTING,
		"online craft click 2 placed into grid slot 1 (%u, slot %d)",
		c.clicks, c.last.payload.window_click.slot);
	/* ACK click 2 -> click 3 left-clicks output slot 0 onto cursor */
	ack.payload.window_transaction.action_id = c.last.payload.window_click.action_id;
	CHECK(client_session_window_reply(&gstate.players[0], &ack), "online craft ack 2");
	step(0, false, (struct container_input) {0}, &c);
	CHECK(c.clicks == 3 && c.last.payload.window_click.slot == INVENTORY_SLOT_OUTPUT
		&& !c.last.payload.window_click.quick_move,
		"online craft click 3 left-clicked output slot 0 (%u)", c.clicks);
	/* ACK click 3 -> click 4 places cursor output into hotbar slot */
	ack.payload.window_transaction.action_id = c.last.payload.window_click.action_id;
	CHECK(client_session_window_reply(&gstate.players[0], &ack), "online craft ack 3");
	step(0, false, (struct container_input) {0}, &c);
	CHECK(c.clicks == 4 && c.last.payload.window_click.slot == INVENTORY_SLOT_HOTBAR,
		"online craft click 4 placed output into hotbar (%u)", c.clicks);
	/* ACK click 4 -> craft completes with 4 planks */
	ack.payload.window_transaction.action_id = c.last.payload.window_click.action_id;
	CHECK(client_session_window_reply(&gstate.players[0], &ack), "online craft ack 4");
	step(0, false, (struct container_input) {0}, &c);
	CHECK(!b->pending && !b->has_reason && gstate.players[0].craft_reason == RECIPE_CRAFT_OK,
		"online craft completed cleanly");
	unsigned planks = 0;
	struct inventory* inv = windowc_get_latest(win(0, false));
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
		if(inv->items[k].id == BLOCK_PLANKS) planks += inv->items[k].count;
	CHECK(planks == 4, "online craft produced 4 planks (got %u)", planks);
	/* Ordinary grid/bag clicks still work when not crafting */
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_COBBLESTONE, 4);
	b->station.slots_focus = true;
	for(size_t k = 0; k < b->station.slot_count; k++)
		if(b->station.slots[k].slot == INVENTORY_SLOT_MAIN) b->station.menu.selected = k;
	idle(0, false, 1);
	unsigned clicks_before = c.clicks;
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.clicks == clicks_before + 1 && c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN,
		"online bag click sent %u", c.clicks - clicks_before);
	gstate.remote_session = false;
}

/* ---- F: stable focus -------------------------------------------------------------- */
static void section_f(void) {
	section = "F";
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_PLANKS, 4);
	put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_LOG, 1);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	b->station.slots_focus = false;
	int wb = entry_index_of_recipe_result(b, BLOCK_WORKBENCH);
	CHECK(wb >= 0, "workbench listed");
	b->station.cell = (uint8_t)wb;
	uint16_t before = recipe_station_recipe(b);
	/* the log goes away: entries before the workbench may vanish */
	inventory_set_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_MAIN + 1, (struct item_data) {0});
	land(0, false);
	CHECK(recipe_station_recipe(b) == before, "focus stays on the same recipe when the list changes");
	/* the focused recipe itself vanishes: a valid neighbour, never past the end */
	inventory_set_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_MAIN, (struct item_data) {0});
	land(0, false);
	CHECK(b->station.list_count == 0 || b->station.cell < b->station.list_count, "focus clamped");
}

bool slot_wire_is_left(const struct recipe_station* s, size_t k);
/* ---- N: navigation ------------------------------------------------------------------ */
static void press(unsigned p, bool t, struct container_input in) {
	step(p, t, in, NULL);
	idle(p, t, 1);
}
static void section_n(void) {
	section = "N";
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 64);
	put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_PLANKS, 64);
	put(0, false, INVENTORY_SLOT_MAIN + 2, ITEM_STICK, 64);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	struct recipe_station* s = &b->station;
	CHECK(s->slots_focus && s->menu.selected == s->menu.live_first, "personal opens on the held live slot");
	recipe_station_set_page(b, 1); /* Building: 33 entries, 7 rows */
	press(0, false, (struct container_input) {.page_swap = true});
	CHECK(!s->slots_focus, "PAGE_SWAP moves the focus to the recipe box");
	for(int k = 0; k < 4; k++) press(0, false, (struct container_input) {.right = true});
	CHECK(!s->slots_focus && s->cell == 4, "right walks the row (cell %u)", s->cell);
	press(0, false, (struct container_input) {.right = true});
	CHECK(s->slots_focus && container_menu_live_index(&s->menu, s->menu.selected) < 0,
		"right from the last column enters the window box");
	size_t entered = s->menu.selected;
	CHECK(slot_wire_is_left(s, entered), "entered at a left-edge slot");
	press(0, false, (struct container_input) {.left = true});
	CHECK(!s->slots_focus, "left from the box edge returns to the recipes");
	/* down through the rows to the bottom: scroll, then the live hotbar */
	s->cell = 2;
	for(int k = 0; k < 7; k++) press(0, false, (struct container_input) {.down = true});
	CHECK(s->slots_focus && s->menu.selected == s->menu.live_first + 2,
		"down past the last row -> live slot with the same column (got %zu)", s->menu.selected);
	CHECK(s->scroll > 0, "the grid scrolled to the last row");
	press(0, false, (struct container_input) {.up = true});
	CHECK(!s->slots_focus && s->cell % 5 == 2, "up returns to the recipe box, same column");
	/* the bag's bottom row walks down to the live hotbar (card 02 rule) */
	press(0, false, (struct container_input) {.page_swap = true});
	CHECK(s->slots_focus, "swap back");
}

/* ---- X: the pointer checklist ----------------------------------------------------------- */
static struct container_input ptr(float x, float y) {
	return (struct container_input) {.pointer_valid = true, .pointer_x = x, .pointer_y = y};
}
static void section_x(void) {
	section = "X";
	gstate.remote_session = false;
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 64);
	put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_PLANKS, 64);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	struct recipe_station* s = &b->station;
	struct recipe_station_layout L;
	recipe_station_layout(2, 640, 480, &L);
	CHECK(s->list_count >= 2, "two craftable entries");
	float cx0 = L.grid_x + 10, cy0 = L.grid_y + 10, cx1 = cx0 + L.cell;
	struct capture c = {0};
	/* (2) the pointer moves onto a cell and A in the same frame: nothing */
	step(0, false, ptr(cx0 + 120, cy0 + 120), &c);
	struct container_input in = ptr(cx0, cy0);
	in.pick = true;
	step(0, false, in, &c);
	CHECK(c.crafts == 0, "(2) arrival frame crafted");
	CHECK(!s->slots_focus && s->cell == 0, "pointer over a recipe selects it");
	/* settled + fresh A: crafts that cell */
	step(0, false, ptr(cx0, cy0), &c);
	in = ptr(cx0, cy0); in.pick = true;
	uint16_t expect = recipe_station_recipe(b);
	step(0, false, in, &c);
	CHECK(c.crafts == 1 && c.craft_recipe == expect, "settled A crafts the pointed recipe");
	gstate.players[0].craft_pending = false; gstate.players[0].craft_reason = RECIPE_CRAFT_OK;
	gstate.players[0].craft_reply_serial++; idle(0, false, 1);
	/* (1) pointer resting on X, D-pad moves the highlight to Y, A: Y never acts */
	step(0, false, ptr(cx0, cy0), &c);
	in = ptr(cx0, cy0); in.right = true;
	step(0, false, in, &c);
	step(0, false, ptr(cx0, cy0), &c);
	CHECK(s->cell == 1, "D-pad moved the highlight to Y");
	unsigned crafts = c.crafts;
	in = ptr(cx0, cy0); in.pick = true;
	step(0, false, in, &c);
	CHECK(c.crafts == crafts, "(1) A crafted with the highlight away from the pointer");
	CHECK(s->cell == 0, "(1) the press brought the highlight back under the pointer");
	/* (3) pointer over blank space / the hint row's Move legend / the box */
	float blanks[3][2] = {{L.left.x + 4.0F, L.left.y + 4.0F}, {600, 200}, {20, 440}};
	for(int k = 0; k < 3; k++) {
		step(0, false, ptr(blanks[k][0], blanks[k][1]), &c);
		step(0, false, ptr(blanks[k][0], blanks[k][1]), &c);
		crafts = c.crafts;
		unsigned clicks = c.clicks;
		in = ptr(blanks[k][0], blanks[k][1]); in.pick = true;
		step(0, false, in, &c);
		CHECK(c.crafts == crafts && c.clicks == clicks, "(3) A over blank %d acted", k);
	}
	/* (4) pointer lost for one frame with a D-pad press, back over a cell, A */
	step(0, false, ptr(cx1, cy0), &c);
	step(0, false, ptr(cx1, cy0), &c);
	unsigned cell = s->cell;
	in = (struct container_input) {.down = true};
	step(0, false, in, &c);
	CHECK(s->cell == cell && !s->slots_focus, "(4) the loss frame moved the highlight");
	crafts = c.crafts;
	in = ptr(cx1, cy0); in.pick = true;
	step(0, false, in, &c);
	CHECK(c.crafts == crafts, "(4) reacquire frame crafted");
	/* (5) pointer off screen: D-pad + A works */
	idle(0, false, 2);
	press(0, false, (struct container_input) {.left = true});
	crafts = c.crafts;
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == crafts + 1, "(5) pointer off: A crafts the highlight");
	gstate.players[0].craft_pending = false; gstate.players[0].craft_reply_serial++; idle(0, false, 1);
	/* hint row Close: an arrival A does nothing, a settled fresh A closes */
	{
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		uint8_t acts[8];
		int n = recipe_station_row_probe(b, &f, false, &row, acts);
		float x = -1, y = -1;
		for(int k = 0; k < n; k++)
			if(acts[row.cells[k].item] == RECIPE_STATION_ACT_CLOSE) {
				x = row.cells[k].rect.x + 4.0F;
				y = row.cells[k].rect.y + 4.0F;
			}
		CHECK(x >= 0, "Close cell drawn");
		struct capture cc = {0};
		step(0, false, ptr(x - 60, y - 60), &cc);
		in = ptr(x, y); in.pick = true;
		step(0, false, in, &cc);
		CHECK(!s->menu.close_requested && cc.closes == 0, "arrival A on Close closed");
		step(0, false, ptr(x, y), &cc);
		in = ptr(x, y); in.pick = true;
		step(0, false, in, &cc);
		CHECK(s->menu.close_requested || cc.closes == 1, "settled A on Close did not close");
	}
}

/* ---- S: two owners --------------------------------------------------------------------- */
static void section_s(void) {
	section = "S";
	reset_session(0);
	reset_session(1);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	put(1, true, CRAFTING_SLOT_MAIN, BLOCK_PLANKS, 8);
	struct recipe_browser* a = open_station(0, false, 640, 240);
	struct recipe_browser* t = open_station(1, true, 640, 240);
	recipe_station_set_page(t, 3);
	CHECK(a->station.page == 0 && t->station.page == 3, "pages are per owner");
	CHECK(a->station.can_count != t->station.can_count || a->station.window != t->station.window,
		"each owner's list is its own window's");
	preflights = 0;
	put(1, true, CRAFTING_SLOT_MAIN + 1, ITEM_STICK, 4);
	idle(0, false, 5);
	CHECK(preflights == 0, "owner 2's change rebuilt owner 1 (%u)", preflights);
	land(1, true);
	CHECK(preflights == RECIPE_CATALOG_ENTRIES, "owner 2 rebuilt once (%u)", preflights);
	struct capture c = {0};
	t->station.slots_focus = false;
	gstate.players[1].visible_window = WINDOWC_CRAFTING;
	step(1, true, (struct container_input) {.page = true}, &c);
	CHECK(a->station.page == 0, "owner 2's Tab moved owner 1");
}

/* ---- T: tabs + observers ------------------------------------------------------------------ */
static void section_t(void) {
	section = "T";
	reset_session(0);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	for(int k = 1; k <= 9; k++) {
		press(0, false, (struct container_input) {.page = true});
		CHECK(b->station.page == (unsigned)(k % 9), "+ step %d -> page %u", k, b->station.page);
	}
	press(0, false, (struct container_input) {.previous = true});
	CHECK(b->station.page == 8, "- from 0 wraps to 8");
	CHECK(recipe_station_tab_page(0, 2) == 0 && recipe_station_tab_page(0, 0) == 7
		&& recipe_station_tab_page(0, 4) == 2, "the wheel centres the active page");
	press(0, false, (struct container_input) {.page = true, .previous = true});
	CHECK(b->station.page == 8, "both -/+ at once change nothing");
}

/* ---- R: render smoke -------------------------------------------------------------------------- */
static void section_r(void) {
	section = "R";
	for(int t = 0; t < 2; t++)
		for(int h = 0; h < 2; h++) {
			reset_session(0);
			put(0, t, main_base(t), BLOCK_LOG, 3);
			int H = h ? 240 : 480;
			struct recipe_browser* b = open_station(0, t, 640, H);
			struct container_glyphs g = glyphs_of(t + h);
			for(int d = 0; d < 2; d++) {
				b->details = d;
				nquads = 0; recording = true;
				recipe_station_render(b, &gstate.players[0], win(0, t), &g);
				recording = false;
				CHECK(nquads > 20, "t%d h%d d%d drew %d quads", t, h, d, nquads);
			}
			b->details = false;
		}
}

/* ==== round 2 (R-UI13a) ================================================== */
#ifndef UI13_RED_R1
#define MG_OPEN(v, owner, g, W, H) manual_grid_open((v), (owner), (g), (W), (H))
#else /* the r1 API, for the behavioural RED run only */
#define MG_OPEN(v, owner, g, W, H) manual_grid_open((v), (g), (W), (H))
#endif

/* ---- D: the dirty signature covers every preflight input (M1) ------------ */
static void section_d(void) {
	section = "D";
	gstate.remote_session = false;
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	struct inventory* inv = windowc_get_latest(win(0, false));
	CHECK(entry_index_of_recipe_result(b, BLOCK_PLANKS) >= 0, "one log lists Planks");
	/* pin-only change: the import record 255 = pinned, never eligible */
	inv->items[INVENTORY_SLOT_MAIN].nbt_record = 255;
	land(0, false);
	CHECK(entry_index_of_recipe_result(b, BLOCK_PLANKS) < 0,
		"pin-only change: Planks still listed (the list was not refreshed)");
	inv->items[INVENTORY_SLOT_MAIN].nbt_record = 0;
	land(0, false);
	CHECK(entry_index_of_recipe_result(b, BLOCK_PLANKS) >= 0, "unpinned: Planks back");
	/* NBT-only change (another import record) is a new signature */
	uint32_t before = recipe_station_signature(win(0, false));
	inv->items[INVENTORY_SLOT_MAIN].nbt_record = 3;
	CHECK(recipe_station_signature(win(0, false)) != before, "NBT-only change: same signature");
	inv->items[INVENTORY_SLOT_MAIN].nbt_record = 0;
	land(0, false);
	/* invalidated / transaction pending: the preflight says BUSY */
	inv->invalidated = true;
	land(0, false);
	CHECK(b->station.list_count == 0, "invalidated window still lists %u", b->station.list_count);
	inv->invalidated = false;
	land(0, false);
	CHECK(entry_index_of_recipe_result(b, BLOCK_PLANKS) >= 0, "valid again: Planks back");
	inv->transaction_pending = true;
	land(0, false);
	CHECK(b->station.list_count == 0, "transaction pending still lists %u", b->station.list_count);
	inv->transaction_pending = false;
	land(0, false);
	CHECK(entry_index_of_recipe_result(b, BLOCK_PLANKS) >= 0, "transaction done: Planks back");
}

/* ---- Z: settlement is on the RECIPE, not the screen cell (H2) ------------- */
/* Remove whichever ingredient makes cell 0's recipe vanish, so another
 * recipe moves under cell 0 (log 1 + planks 4: cell 0 is either Planks, made
 * from the log, or a planks recipe). */
static void swap_cell0(struct recipe_browser* b) {
	struct recipe_browser_entry e;
	recipe_browser_entry_at(recipe_station_recipe(b), &e);
	size_t slot = e.result.id == BLOCK_PLANKS ? INVENTORY_SLOT_MAIN : INVENTORY_SLOT_MAIN + 1;
	inventory_set_slot(windowc_get_latest(win(0, false)), slot, (struct item_data) {0});
}
static struct recipe_browser* z_open(void) {
	reset_session(0);
	put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 1);
	put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_PLANKS, 4);
	struct recipe_browser* b = open_station(0, false, 640, 480);
	b->station.slots_focus = false;
	recipe_station_select(b, 0);
	return b;
}
/* r3: step `in` until the NEXT step is the one that swaps the sliced list in
 * (the r2 code under the RED run lands in one step: nothing to run). */
static void run_to_landing(unsigned p, bool t, struct container_input in, struct capture* c) {
#ifndef UI13_RED_R2
	const struct recipe_station* s = &gstate.players[p].recipes.station;
	unsigned k = s->height >= 480 ? RECIPE_STATION_SLICE : RECIPE_STATION_SLICE / CLIENT_LOCAL_PLAYERS;
	for(int n = 0; n < 200; n++) {
		bool dirty = !s->cache_valid || s->cache_signature != recipe_station_signature(win(p, t));
		bool fresh = !s->back_active || s->back_signature != recipe_station_signature(win(p, t));
		unsigned done = fresh ? 0 : s->back_next;
		if(!dirty || done + k >= RECIPE_CATALOG_ENTRIES) return;
		step(p, t, in, c);
	}
#else
	(void)p; (void)t; (void)in; (void)c;
#endif
}
static void section_z(void) {
	section = "Z";
	gstate.remote_session = false;
	struct recipe_station_layout L;
	recipe_station_layout(2, 640, 480, &L);
	float cx = L.grid_x + 10.0F, cy = L.grid_y + 10.0F;
	/* (a) pointer settled on cell 0; the inventory update removes that
	 * recipe. While the back sweep runs the shown row is stale: A re-checks
	 * and crafts nothing. On the frame the new list lands (another recipe
	 * under cell 0), A crafts nothing either. */
	struct recipe_browser* b = z_open();
	struct capture c = {0};
	step(0, false, ptr(cx + 100, cy + 100), &c);
	step(0, false, ptr(cx, cy), &c);
	step(0, false, ptr(cx, cy), &c);
	uint16_t old = recipe_station_recipe(b);
	swap_cell0(b);
	struct container_input in = ptr(cx, cy);
	in.pick = true;
#ifndef UI13_RED_R2
	step(0, false, in, &c); /* the stale row: the fresh preflight refuses */
	CHECK(recipe_station_recipe(b) == old && c.crafts == 0,
		"(a) stale row: A crafted %u (shown %u)", c.craft_recipe, old);
	step(0, false, ptr(cx, cy), &c);
	run_to_landing(0, false, ptr(cx, cy), &c);
#endif
	step(0, false, in, &c);
	CHECK(b->station.list_count > 0 && recipe_station_recipe(b) != old, "another recipe is under cell 0");
	CHECK(c.crafts == 0, "(a) A crafted the replacement recipe %u (settled on %u)", c.craft_recipe, old);
	/* one full settled frame on the new recipe, then a fresh A crafts it */
	step(0, false, ptr(cx, cy), &c);
	uint16_t now = recipe_station_recipe(b);
	step(0, false, in, &c);
	CHECK(c.crafts == 1 && c.craft_recipe == now, "(a) settled again: A crafts the new recipe (%u)", c.crafts);
	/* (b) the pointer rests on the Craft hint; the highlighted recipe is
	 * replaced by a rebuild: A on Craft does nothing */
	b = z_open();
	c = (struct capture) {0};
	{
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		uint8_t acts[8];
		int n = recipe_station_row_probe(b, &f, false, &row, acts);
		float x = -1, y = -1;
		for(int k = 0; k < n; k++)
			if(acts[row.cells[k].item] == RECIPE_STATION_ACT_CRAFT) {
				x = row.cells[k].rect.x + 4.0F;
				y = row.cells[k].rect.y + 4.0F;
			}
		CHECK(x >= 0, "Craft cell drawn");
		step(0, false, ptr(x - 60, y - 60), &c); /* the pointer moves onto Craft */
		step(0, false, ptr(x, y), &c);
		step(0, false, ptr(x, y), &c);
		old = recipe_station_recipe(b);
		swap_cell0(b);
		run_to_landing(0, false, ptr(x, y), &c);
		CHECK(c.crafts == 0, "(b) resting on Craft crafted during the sweep");
		in = ptr(x, y);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.crafts == 0, "(b) A on Craft crafted the replacement %u (was %u)", c.craft_recipe, old);
		step(0, false, ptr(x, y), &c);
		step(0, false, in, &c);
		CHECK(c.crafts == 1, "(b) settled again: Craft works (%u)", c.crafts);
	}
	/* (c) pointer off screen: the landing swap replaces the highlighted
	 * recipe on the frame of the A press -- the player never saw it: nothing */
	b = z_open();
	c = (struct capture) {0};
	idle(0, false, 2);
	swap_cell0(b);
	run_to_landing(0, false, (struct container_input) {0}, &c);
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 0, "(c) D-pad A crafted a recipe that replaced the highlight this frame");
	idle(0, false, 1);
	step(0, false, (struct container_input) {.pick = true}, &c);
	CHECK(c.crafts == 1, "(c) next A crafts the shown recipe (%u)", c.crafts);
	/* (d) a rebuild that keeps the same recipe under the pointer keeps it
	 * settled (no needless re-arm): add more logs */
	b = z_open();
	c = (struct capture) {0};
	step(0, false, ptr(cx + 100, cy + 100), &c);
	step(0, false, ptr(cx, cy), &c);
	step(0, false, ptr(cx, cy), &c);
	old = recipe_station_recipe(b);
	put(0, false, INVENTORY_SLOT_MAIN + 2, BLOCK_COBBLESTONE, 1);
	run_to_landing(0, false, ptr(cx, cy), &c);
	step(0, false, ptr(cx, cy), &c); /* the landing step */
	CHECK(recipe_station_recipe(b) == old, "same recipe stays under the pointer");
	in = ptr(cx, cy);
	in.pick = true;
	step(0, false, in, &c);
	CHECK(c.crafts == 1 && c.craft_recipe == old, "(d) unchanged recipe: settled A crafts (%u)", c.crafts);
}

/* ---- P: per-frame cost (M2) ------------------------------------------------ */
static unsigned font_calls;
int __real_gutil_font_width(const char* str, int scale);
int __wrap_gutil_font_width(const char* str, int scale) {
	font_calls++;
	return __real_gutil_font_width(str, scale);
}
static void section_p(void) {
	section = "P";
	gstate.remote_session = false;
	/* idle frames: the painter neither formats nor measures a string, and
	 * the view is not rebuilt; full + split, both stations, Details too */
	for(int t = 0; t < 2; t++)
		for(int h = 0; h < 2; h++)
			for(int d = 0; d < 2; d++) {
				reset_session(0);
				put(0, t, main_base(t), BLOCK_LOG, 3);
				put(0, t, main_base(t) + 1, BLOCK_PLANKS, 9);
				struct recipe_browser* b = open_station(0, t, 640, h ? 240 : 480);
				b->station.slots_focus = d; /* d: focus in the window box */
				if(!d) step(0, t, (struct container_input) {.split = true}, NULL); /* Details */
				idle(0, t, 2);
#ifndef UI13_RED_R1
				uint32_t builds = b->station.view_builds;
#endif
				struct container_glyphs g = glyphs_of(0);
				unsigned painted = 0;
				for(int k = 0; k < 60; k++) {
					step(0, t, (struct container_input) {0}, NULL);
					/* counted for the painter only: the frozen card 02
					 * container_menu_step measures its constant "Sort"
					 * entry once a step (not this card's code) */
					unsigned before = font_calls;
					recipe_station_render(b, &gstate.players[0], win(0, t), &g);
					painted += font_calls - before;
				}
				CHECK(painted == 0, "t%d h%d d%d: 60 idle painted frames measured %u strings", t, h, d, painted);
#ifndef UI13_RED_R1
				CHECK(b->station.view_builds == builds, "t%d h%d d%d: idle frames rebuilt the view %u times",
					t, h, d, b->station.view_builds - builds);
				/* a change rebuilds it once */
				step(0, t, (struct container_input) {.page = true}, NULL);
				CHECK(b->station.view_builds == builds + 1, "t%d h%d d%d: a tab rebuilt the view %u times",
					t, h, d, b->station.view_builds - builds);
#endif
			}
	/* measured rebuild cost, worst-case catalogue: the table carrying 20
	 * different ingredients */
	static const int ids[20] = {BLOCK_LOG, BLOCK_PLANKS, ITEM_STICK, BLOCK_COBBLESTONE, ITEM_IRON,
		ITEM_GOLD, ITEM_DIAMOND, BLOCK_WOOL, ITEM_STRING, ITEM_REDSTONE, BLOCK_SAND,
		BLOCK_STONE, ITEM_PAPER, ITEM_LEATHER, ITEM_COAL, ITEM_REED, BLOCK_GLASS, ITEM_FEATHER,
		ITEM_FLINT, ITEM_CLAY_BALL};
	reset_session(0);
	/* 33 stacks of 32 (room for every result: each preflight runs its plan
	 * AND its dry run to the end) + 3 empty slots */
	for(int k = 0; k < 33; k++) put(0, true, CRAFTING_SLOT_MAIN + (size_t)k, ids[k % 20], 32);
	preflights = 0;
	ptime_t t0 = time_get();
	struct recipe_browser* b = open_station(0, true, 640, 480);
	double cold = (double)time_diff_us(t0, time_get());
	CHECK(preflights == RECIPE_CATALOG_ENTRIES, "cold open ran %u preflights", preflights);
	unsigned listed = b->station.can_count;
	const int N = 200;
	double best = 1e18, sum = 0, slice_max = 0;
	for(int k = 0; k < N; k++) {
		/* a dirty change each time (one count up/down), then the refresh */
		struct inventory* inv = windowc_get_latest(win(0, true));
		inv->items[CRAFTING_SLOT_MAIN + 32].count = (uint8_t)(k & 1 ? 32 : 31);
		/* r3: the sliced sweep, step by step; the cost is the whole sweep
		 * (and the largest single slice is printed below) */
		ptime_t a = time_get();
		bool rebuilt = false;
		for(int n = 0; n < 64 && !rebuilt; n++) {
			ptime_t sa = time_get();
			rebuilt = recipe_station_refresh(b, win(0, true));
			double se = (double)time_diff_us(sa, time_get());
			if(se > slice_max) slice_max = se;
		}
		double e = (double)time_diff_us(a, time_get());
		CHECK(rebuilt, "dirty change %d did not rebuild", k);
		sum += e;
		if(e < best) best = e;
	}
	printf("UI13 COST worst-case catalogue (table, 33 stacks of 20 ingredients, %u listed): cold open %.0f us, "
		   "dirty rebuild mean %.1f us / best %.1f us over %d (PC, %u preflights each, whole sweep); "
		   "largest single step slice %.1f us (<= %d preflights); "
		   "per owner: struct recipe_station %zu B, struct recipe_browser %zu B, struct manual_grid %zu B\n",
		listed, cold, sum / N, best, N, (unsigned)RECIPE_CATALOG_ENTRIES, slice_max, RECIPE_STATION_SLICE,
		sizeof(struct recipe_station), sizeof(struct recipe_browser), sizeof(struct manual_grid));
}

/* ---- M: the Manual Grid in the locked look (H1) ------------------------------ */
static struct entity bodies[2];
static bool inside_hud(struct rect q, int W, int H) {
	struct screen_ingame_hud_layout hud;
	screen_ingame_hud_layout(W, H, &hud);
	struct gutil_button_bounds band = screen_ingame_row_band(W, H);
	struct rect zones[3] = {B(hud.hearts), B(hud.hotbar), B(band)};
	for(int k = 0; k < 3; k++) {
		struct rect z = {zones[k].x - 6, zones[k].y - 6, zones[k].w + 12, zones[k].h + 12};
		if(q.x >= z.x && q.y >= z.y && q.x + q.w <= z.x + z.w && q.y + q.h <= z.y + z.h)
			return true;
	}
	return false;
}
static bool mg_step(unsigned p, struct manual_grid* v, bool table, struct container_input in, struct capture* c) {
	struct container_glyphs g = glyphs_of(0);
	struct capture dummy = {0};
	return manual_grid_step(v, win(p, table), table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY, &in, &g, .016F,
		capture_send, c ? c : &dummy);
}
static int mg_find(const struct manual_grid* v, size_t wire) {
	for(size_t k = 0; k < v->count; k++)
		if(v->slots[k].slot == wire && container_menu_live_index(&v->menu, k) < 0) return (int)k;
	return -1;
}
static void section_m(void) {
	section = "M";
	gstate.remote_session = false;
	static const int widths[2] = {640, 802};
	for(int g = 2; g <= 3; g++)
		for(int wi = 0; wi < 2; wi++)
			for(int h = 0; h < 2; h++) {
				int W = widths[wi], H = h ? 240 : 480;
				bool table = g == 3;
				unsigned p = 1; /* the second owner: never players[0]'s HUD */
				reset_session(0);
				reset_session(p);
				gstate.players[0].local_player = NULL;
				gstate.players[p].local_player = &bodies[p];
				struct manual_grid* v = &gstate.players[p].manual_grid;
				MG_OPEN(v, &gstate.players[p], (unsigned)g, W, H);
				size_t base = main_base(table);
				/* slot ids unchanged; exactly one hotbar = the live HUD cells */
				CHECK(v->count == (size_t)(g * g + 1 + 27 + 9), "g%d %dx%d %zu descriptors", g, W, H, v->count);
				CHECK(v->menu.live_count == 9, "g%d %dx%d: no live hotbar row (own hotbar drawn)", g, W, H);
				bool seen[64] = {0};
				for(size_t k = 0; k < v->count; k++) {
					CHECK(v->slots[k].slot < 64 && !seen[v->slots[k].slot], "g%d duplicate wire %zu", g, v->slots[k].slot);
					if(v->slots[k].slot < 64) seen[v->slots[k].slot] = true;
				}
				for(int k = 0; k <= g * g; k++) CHECK(seen[k], "g%d grid/output wire %d missing", g, k);
				for(size_t k = base; k < base + 36; k++) CHECK(seen[k], "g%d bag/hotbar wire %zu missing", g, k);
				for(int k = 0; k < 9 && v->menu.live_count == 9; k++) {
					const struct container_slot* d = &v->slots[v->menu.live_first + (size_t)k];
					struct gutil_button_bounds cell = container_live_hotbar_cell(W, H, k);
					CHECK(d->x == cell.x && d->y == cell.y && d->extent == cell.width
						&& d->slot == base + 27 + (size_t)k, "g%d %dx%d live %d is not the HUD cell", g, W, H, k);
				}
				for(size_t k = base + 27; k < base + 36; k++)
					CHECK(mg_find(v, k) < 0, "g%d %dx%d: own hotbar slot %zu in the box", g, W, H, k);
				/* box slots: inside the pane's rows (split 24..111), clear of the HUD */
				struct screen_ingame_hud_layout hud;
				screen_ingame_hud_layout(W, H, &hud);
				for(size_t k = 0; k < v->count; k++) {
					if(container_menu_live_index(&v->menu, k) >= 0) continue;
					int e = v->slots[k].extent;
					struct rect r = {v->slots[k].x, v->slots[k].y, e, e};
					CHECK(!overlap(r, B(hud.hearts)) && !overlap(r, B(hud.hotbar)),
						"g%d %dx%d slot %zu on the HUD", g, W, H, v->slots[k].slot);
					CHECK(r.y >= 24 && (H >= 480 || r.y + r.h <= 112) && r.x >= (W - 640) / 2 + 32
						&& r.x + r.w <= (W - 640) / 2 + 608,
						"g%d %dx%d slot %zu (%d,%d %d) outside the safe rows", g, W, H, v->slots[k].slot, r.x, r.y, e);
				}
				/* render: the box above the HUD, the owner's HUD hotbar drawn */
				struct container_glyphs gl = glyphs_of(0);
				nquads = 0;
				recording = true;
				manual_grid_render(v, win(p, table), 0, 0, &gl);
				recording = false;
				int on_bar = 0, stray = 0;
				for(int k = 0; k < nquads; k++) {
					struct rect q = {quads[k].x, quads[k].y, quads[k].w, quads[k].h};
					if(q.w >= W && q.h >= H) continue; /* the dim */
					if(overlap(q, B(hud.hotbar))) on_bar++;
					int bottom = H >= 480 ? (H - 480) / 2 + 345 : (H - 240) / 2 + 112;
					if(!(q.y >= 24 && q.y + q.h <= bottom) && !inside_hud(q, W, H)) {
						if(stray < 3)
							printf("    stray quad %d,%d %dx%d\n", q.x, q.y, q.w, q.h);
						stray++;
					}
				}
				CHECK(on_bar > 0, "g%d %dx%d: the owner's HUD hotbar was not drawn", g, W, H);
				CHECK(stray == 0, "g%d %dx%d: %d quads outside the box rows and the HUD", g, W, H, stray);
			}

	/* the pointer rule at the Manual Grid's call sites (split + full) */
	for(int h = 0; h < 2; h++) {
		int W = 640, H = h ? 240 : 480;
		reset_session(0);
		gstate.players[0].local_player = &bodies[0];
		struct inventory* inv = windowc_get_latest(win(0, true));
		for(int k = 0; k < 6; k++) put(0, true, CRAFTING_SLOT_MAIN + (size_t)k, BLOCK_PLANKS, 8);
		struct manual_grid* v = &gstate.players[0].manual_grid;
		MG_OPEN(v, &gstate.players[0], 3, W, H);
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		int n = container_row_layout_locked(CONTAINER_ROW_MANUAL, false, false, &f, 0, 0, W, H, &row, actions);
		float rx = -1, ry = -1, mx = -1, my = -1;
		for(int k = 0; k < n; k++) {
			if(actions[row.cells[k].item] == CONTAINER_ROW_CLOSE) {
				rx = row.cells[k].rect.x + 4.0F;
				ry = row.cells[k].rect.y + 4.0F;
			}
			if(actions[row.cells[k].item] == CONTAINER_ROW_MOVE) {
				mx = row.cells[k].rect.x + 4.0F;
				my = row.cells[k].rect.y + 4.0F;
			}
		}
		CHECK(rx >= 0 && mx >= 0, "h%d: Recipes and Move cells drawn", h);
		struct capture c = {0};
		/* (2) arrival on Recipes + A in the same frame: nothing */
		mg_step(0, v, true, ptr(rx - 80, ry - 80), &c);
		struct container_input in = ptr(rx, ry);
		in.pick = true;
		bool back = mg_step(0, v, true, in, &c);
		CHECK(!back && v->active && !c.clicks, "h%d (2) arrival A on Recipes acted", h);
		/* (3) Move legend / box background / blank: nothing */
		int b0 = mg_find(v, CRAFTING_SLOT_MAIN);
		float blanks[3][2] = {{mx, my}, {(float)v->slots[b0].x - 3.0F, (float)v->slots[b0].y + 4.0F},
			{(float)(W - 20), (float)(H / 2)}};
		for(int k = 0; k < 3; k++) {
			mg_step(0, v, true, ptr(blanks[k][0], blanks[k][1]), &c);
			mg_step(0, v, true, ptr(blanks[k][0], blanks[k][1]), &c);
			in = ptr(blanks[k][0], blanks[k][1]);
			in.pick = true;
			back = mg_step(0, v, true, in, &c);
			CHECK(!back && v->active && !c.clicks && !c.closes, "h%d (3) A over blank %d acted", h, k);
		}
		/* slot: arrival A nothing, settled A clicks THAT slot */
		float sx = v->slots[b0].x + 4.0F, sy = v->slots[b0].y + 4.0F;
		in = ptr(sx, sy);
		in.pick = true;
		mg_step(0, v, true, in, &c);
		CHECK(!c.clicks, "h%d (2) arrival A on a slot clicked", h);
		mg_step(0, v, true, ptr(sx, sy), &c);
		mg_step(0, v, true, in, &c);
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == CRAFTING_SLOT_MAIN,
			"h%d settled A clicked %u (slot %u)", h, c.clicks, (unsigned)c.last.payload.window_click.slot);
		windowc_discard_pending_actions(win(0, true));
		inv = windowc_get_latest(win(0, true));
		inv->picked_item = (struct item_data) {0};
		inventory_set_slot(inv, CRAFTING_SLOT_MAIN, (struct item_data) {.id = BLOCK_PLANKS, .count = 8});
		/* (1) pointer resting on X, D-pad moves the highlight to Y, A: Y never acts */
		c = (struct capture) {0};
		mg_step(0, v, true, ptr(sx, sy), &c);
		in = ptr(sx, sy);
		in.right = true;
		mg_step(0, v, true, in, &c);
		mg_step(0, v, true, ptr(sx, sy), &c);
		in = ptr(sx, sy);
		in.pick = true;
		mg_step(0, v, true, in, &c);
		CHECK(c.clicks == 0 || c.last.payload.window_click.slot == CRAFTING_SLOT_MAIN,
			"h%d (1) A clicked the D-pad slot %u", h, (unsigned)c.last.payload.window_click.slot);
		windowc_discard_pending_actions(win(0, true));
		windowc_get_latest(win(0, true))->picked_item = (struct item_data) {0};
		/* (4) settled on Recipes, pointer lost with a D-pad press, reacquired + A */
		c = (struct capture) {0};
		mg_step(0, v, true, ptr(rx, ry), &c);
		mg_step(0, v, true, ptr(rx, ry), &c);
		size_t sel = v->menu.selected;
		in = (struct container_input) {.down = true, .pick = true};
		back = mg_step(0, v, true, in, &c);
		CHECK(!back && v->menu.selected == sel && !c.clicks, "h%d (4) the loss frame acted or moved", h);
		in = ptr(rx, ry);
		in.pick = true;
		back = mg_step(0, v, true, in, &c);
		CHECK(!back && v->active, "h%d (4) reacquire A on Recipes acted", h);
		/* settled + fresh A on Recipes: back to the recipes */
		mg_step(0, v, true, ptr(rx, ry), &c);
		back = mg_step(0, v, true, in, &c);
		CHECK(back && !c.closes, "h%d settled A on Recipes did not return (or closed the window)", h);
		/* (5) pointer off: D-pad + A clicks the highlighted slot */
		MG_OPEN(v, &gstate.players[0], 3, W, H);
		c = (struct capture) {0};
		mg_step(0, v, true, (struct container_input) {0}, &c);
		v->menu.selected = (size_t)mg_find(v, CRAFTING_SLOT_MAIN + 1);
		mg_step(0, v, true, (struct container_input) {0}, &c);
		mg_step(0, v, true, (struct container_input) {.pick = true}, &c);
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == CRAFTING_SLOT_MAIN + 1,
			"h%d (5) pointer off: A did not click the highlight", h);
		windowc_discard_pending_actions(win(0, true));
		windowc_get_latest(win(0, true))->picked_item = (struct item_data) {0};
		/* D-pad from the bag's bottom row goes down to the live hotbar */
		MG_OPEN(v, &gstate.players[0], 3, W, H);
		v->menu.selected = (size_t)mg_find(v, CRAFTING_SLOT_MAIN + 18);
		mg_step(0, v, true, (struct container_input) {.down = true}, NULL);
		mg_step(0, v, true, (struct container_input) {0}, NULL);
		CHECK(container_menu_live_index(&v->menu, v->menu.selected) >= 0,
			"h%d down from the bag's last row did not reach the live hotbar", h);
	}
	/* (6) split: two owners' Manual Grids are independent */
	reset_session(0);
	reset_session(1);
	gstate.players[0].local_player = &bodies[0];
	gstate.players[1].local_player = &bodies[1];
	struct manual_grid* a = &gstate.players[0].manual_grid;
	struct manual_grid* t = &gstate.players[1].manual_grid;
	MG_OPEN(a, &gstate.players[0], 2, 640, 240);
	MG_OPEN(t, &gstate.players[1], 3, 640, 240);
	struct manual_grid keep = *a;
	struct capture c = {0};
	for(int k = 0; k < 5; k++) mg_step(1, t, true, (struct container_input) {.right = true, .pick = true}, &c);
	CHECK(!memcmp(&keep, a, sizeof keep), "owner 2's input changed owner 1's Manual Grid");
	gstate.players[0].local_player = gstate.players[1].local_player = NULL;
}

/* ==== round 3 (R-UI13b) ================================================== */
/* ---- W: the "Can make now" rebuild is time-sliced (C1) -------------------- */
static unsigned cap_of(int H) {
	return H >= 480 ? RECIPE_STATION_SLICE : RECIPE_STATION_SLICE / CLIENT_LOCAL_PLAYERS;
}
static unsigned step_cost(unsigned p, bool t, struct container_input in) {
	unsigned before = preflights;
	step(p, t, in, NULL);
	return preflights - before;
}
/* The shown list is ONE complete sweep: can[] is exactly the OK verdicts. */
static bool shown_complete(const struct recipe_station* s) {
	if(!s->cache_valid) return false;
	unsigned ok = 0;
	for(unsigned e = 0; e < RECIPE_CATALOG_ENTRIES; e++) ok += s->cache_reason[e] == RECIPE_CRAFT_OK;
	if(ok != s->can_count) return false;
	for(unsigned k = 0; k < s->can_count; k++)
		if(s->can[k] >= RECIPE_CATALOG_ENTRIES || s->cache_reason[s->can[k]] != RECIPE_CRAFT_OK) return false;
	return true;
}
/* The shown Can-make page equals a fresh preflight of every catalog entry. */
static bool matches_fresh(unsigned p, bool t) {
	const struct recipe_browser* b = &gstate.players[p].recipes;
	struct inventory* inv = windowc_get_latest(win(p, t));
	enum window_type type = t ? WINDOW_TYPE_WORKBENCH : WINDOW_TYPE_INVENTORY;
	unsigned ok = 0;
	for(unsigned c = 0; c < recipe_catalog_category_count(); c++)
		for(unsigned f = 0; f < recipe_catalog_family_count(c); f++)
			for(unsigned v = 0; v < recipe_catalog_variant_count(c, f); v++) {
				struct recipe_catalog_entry e;
				recipe_catalog_lookup(c, f, v, &e);
				ok += __real_inventory_crafting_one_batch_preflight(inv, type, e.recipe) == RECIPE_CRAFT_OK;
			}
	if(b->station.page != RECIPE_STATION_CAN_MAKE || b->station.list_count != ok || b->station.can_count != ok)
		return false;
	static struct recipe_browser probe;
	probe = *b;
	for(unsigned k = 0; k < ok; k++) {
		probe.station.cell = (uint8_t)k;
		if(__real_inventory_crafting_one_batch_preflight(inv, type, recipe_station_recipe(&probe)) != RECIPE_CRAFT_OK)
			return false;
	}
	return true;
}
static void w_stock(unsigned p, bool t) {
	size_t m = main_base(t);
	put(p, t, m, BLOCK_LOG, 64);
	put(p, t, m + 1, BLOCK_PLANKS, 64);
	put(p, t, m + 2, ITEM_STICK, 64);
	put(p, t, m + 3, BLOCK_COBBLESTONE, 64);
	put(p, t, m + 4, ITEM_IRON, 20);
	put(p, t, m + 5, BLOCK_WOOL, 8);
}
static void section_w(void) {
	section = "W";
	gstate.remote_session = false;
	/* (1) the cold list: the open and every step stay inside the slice; the
	 * list lands within one sweep; until then "Checking recipes..." and a
	 * D-pad A crafts nothing */
	for(int t = 0; t < 2; t++)
		for(int h = 0; h < 2; h++) {
			int H = h ? 240 : 480;
			unsigned cap = cap_of(H);
			reset_session(0);
			w_stock(0, t);
			struct client_session* sess = &gstate.players[0];
			sess->visible_window = t ? WINDOWC_CRAFTING : -1;
			preflights = 0;
			bool ok = recipe_station_open(&sess->recipes, t ? WINDOWC_CRAFTING : WINDOWC_INVENTORY, win(0, t), 0,
				640, H);
			CHECK(ok, "t%d h%d open", t, h);
			struct recipe_browser* b = &sess->recipes;
			CHECK(preflights <= cap, "t%d h%d: the open ran %u preflights (cap %u)", t, h, preflights, cap);
#ifndef UI13_RED_R2
			/* the table opens with the focus in the recipe box (the personal
			 * inventory on the held slot, whose name is the status) */
			CHECK(!b->station.cache_valid && (!t || !strcmp(b->station.view.label, "Checking recipes...")),
				"t%d h%d: before the cold sweep lands the status is '%s'", t, h, b->station.view.label);
#endif
			struct capture c = {0};
			b->station.slots_focus = false;
			unsigned worst = preflights, n = 1;
			step(0, t, (struct container_input) {.pick = true}, &c);
			bool landed_at_a = b->station.cache_valid;
			while(n < 400 && (!b->station.cache_valid
				  || b->station.cache_signature != recipe_station_signature(win(0, t)))) {
				unsigned d = step_cost(0, t, (struct container_input) {0});
				if(d > worst) worst = d;
				n++;
			}
			CHECK(c.crafts == 0 || landed_at_a, "t%d h%d: A during the cold sweep crafted", t, h);
			CHECK(worst <= cap, "t%d h%d: a cold step ran %u preflights (cap %u)", t, h, worst, cap);
			CHECK((int)n <= sweep_steps(H), "t%d h%d: the cold list took %u steps (sweep %d)", t, h, n,
				sweep_steps(H));
			CHECK(matches_fresh(0, t), "t%d h%d: the landed cold list differs from a fresh preflight", t, h);
			gstate.players[0].craft_pending = false;
		}
	/* (2) a stream: 20 dirty events per second for 5 s (one every 3rd frame
	 * at 60 fps, 300 frames): every frame inside the slice, the shown list
	 * always one complete sweep; it converges after the stream stops */
	for(int t = 0; t < 2; t++) {
		reset_session(0);
		w_stock(0, t);
		struct recipe_browser* b = open_station(0, t, 640, 480);
		unsigned worst = 0, incomplete = 0;
		for(int f = 0; f < 300; f++) {
			if(f % 3 == 0) /* an item pickup: one bag slot's count moves */
				put(0, t, main_base(t) + 9, BLOCK_DIRT, 1 + (f / 3) % 60);
			unsigned d = step_cost(0, t, (struct container_input) {0});
			if(d > worst) worst = d;
			incomplete += !shown_complete(&b->station);
		}
		CHECK(worst <= RECIPE_STATION_SLICE, "t%d stream: a frame ran %u preflights (cap %d)", t, worst,
			RECIPE_STATION_SLICE);
		CHECK(incomplete == 0, "t%d stream: %u frames showed an incomplete list", t, incomplete);
		/* the stream stops: the list converges within one sweep (+ the step
		 * that sees the change) */
		put(0, t, main_base(t) + 9, BLOCK_DIRT, 61);
		int n = land(0, t);
		CHECK(n <= sweep_steps(480) + 1, "t%d stream: converged after %d steps (sweep %d)", t, n, sweep_steps(480));
		CHECK(matches_fresh(0, t), "t%d stream: the converged list differs from a fresh preflight", t);
		preflights = 0;
		idle(0, t, 60);
		CHECK(preflights == 0, "t%d stream: %u preflights on idle frames after the stream", t, preflights);
	}
	/* (3) split: both owners stream in the same frames; together they never
	 * pass the one frame budget */
	{
		reset_session(0);
		reset_session(1);
		w_stock(0, false);
		w_stock(1, true);
		open_station(0, false, 640, 240);
		open_station(1, true, 640, 240);
		gstate.players[1].visible_window = WINDOWC_CRAFTING;
		unsigned worst = 0, incomplete = 0;
		for(int f = 0; f < 300; f++) {
			if(f % 3 == 0) put(0, false, INVENTORY_SLOT_MAIN + 9, BLOCK_DIRT, 1 + (f / 3) % 60);
			if(f % 3 == 1) put(1, true, CRAFTING_SLOT_MAIN + 9, BLOCK_DIRT, 1 + (f / 3) % 60);
			unsigned d = step_cost(0, false, (struct container_input) {0});
			d += step_cost(1, true, (struct container_input) {0});
			if(d > worst) worst = d;
			incomplete += !shown_complete(&gstate.players[0].recipes.station)
				+ !shown_complete(&gstate.players[1].recipes.station);
		}
		CHECK(worst <= RECIPE_STATION_SLICE, "split stream: one frame ran %u preflights for both owners (cap %d)",
			worst, RECIPE_STATION_SLICE);
		CHECK(incomplete == 0, "split stream: %u incomplete lists shown", incomplete);
		put(0, false, INVENTORY_SLOT_MAIN + 9, BLOCK_DIRT, 61);
		put(1, true, CRAFTING_SLOT_MAIN + 9, BLOCK_DIRT, 61);
		int n0 = land(0, false), n1 = land(1, true);
		CHECK(n0 <= sweep_steps(240) + 1 && n1 <= sweep_steps(240) + 1,
			"split: converged after %d / %d steps (sweep %d)", n0, n1, sweep_steps(240));
		CHECK(matches_fresh(0, false) && matches_fresh(1, true),
			"split: a converged list differs from a fresh preflight");
	}
#ifndef UI13_RED_R2
	/* (4) a click's prediction then its acknowledgement back to the shown
	 * content: the half-done sweep is dropped, nothing is swapped */
	{
		reset_session(0);
		w_stock(0, false);
		struct recipe_browser* b = open_station(0, false, 640, 480);
		uint32_t builds = b->station.cache_builds;
		put(0, false, INVENTORY_SLOT_MAIN + 9, BLOCK_DIRT, 1);
		idle(0, false, 1);
		CHECK(b->station.back_active, "a change starts the back sweep");
		inventory_set_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_MAIN + 9, (struct item_data) {0});
		preflights = 0;
		idle(0, false, 30);
		CHECK(!b->station.back_active && b->station.cache_builds == builds && preflights == 0,
			"back to the shown content: the sweep kept running (%u preflights, %u swaps)", preflights,
			b->station.cache_builds - builds);
	}
#endif
}

/* ---- L: the Manual Grid forgets its settle on controller loss (L2) -------- */
static void section_l(void) {
	section = "L";
	for(int h = 0; h < 2; h++) {
		int W = 640, H = h ? 240 : 480;
		reset_session(0);
		gstate.players[0].local_player = &bodies[0];
		for(int k = 0; k < 6; k++) put(0, true, CRAFTING_SLOT_MAIN + (size_t)k, BLOCK_PLANKS, 8);
		struct manual_grid* v = &gstate.players[0].manual_grid;
		MG_OPEN(v, &gstate.players[0], 3, W, H);
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		int n = container_row_layout_locked(CONTAINER_ROW_MANUAL, false, false, &f, 0, 0, W, H, &row, actions);
		float rx = -1, ry = -1;
		for(int k = 0; k < n; k++)
			if(actions[row.cells[k].item] == CONTAINER_ROW_CLOSE) {
				rx = row.cells[k].rect.x + 4.0F;
				ry = row.cells[k].rect.y + 4.0F;
			}
		CHECK(rx >= 0, "h%d: Recipes cell drawn", h);
		struct capture c = {0};
		/* settled on Recipes (armed), then the controller is lost */
		mg_step(0, v, true, ptr(rx - 80, ry - 80), &c);
		mg_step(0, v, true, ptr(rx, ry), &c);
		mg_step(0, v, true, ptr(rx, ry), &c);
		for(int k = 0; k < 3; k++) mg_step(0, v, true, (struct container_input) {.suspended = true}, &c);
		/* back: the first frame, then A on the second -- nothing */
		bool back = mg_step(0, v, true, ptr(rx, ry), &c);
		struct container_input in = ptr(rx, ry);
		in.pick = true;
		back = mg_step(0, v, true, in, &c) || back;
		CHECK(!back && v->active && !c.clicks && !c.closes,
			"h%d: a Recipes cell settled before the loss acted on the second frame back", h);
		/* a new full settled frame, then a fresh A: Recipes works */
		mg_step(0, v, true, ptr(rx, ry), &c);
		back = mg_step(0, v, true, in, &c);
		CHECK(back && !c.closes, "h%d: settled A on Recipes after the reconnect did not return", h);
	}
	gstate.players[0].local_player = NULL;
}

/* SPLITINV-R12 V: full-screen render digests of f7dc22152 (UI13 r3 + card
 * 02 frozen look), printed by section V on that build (merge/SPLITINV-R12-
 * RED.log) and pinned here: the r12 split rework must not move a pixel of
 * the full-screen inventory or crafting table.
 * DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2; the ONE reviewed
 * re-pin): the kit changed ONLY the hint row paint (style B: black twins at
 * +2,+2 under words and glyphs) and the tab strip paint (the one tab look);
 * before/after pictures merge/lane3/kit-pairs/ (pair-inventory-full,
 * pair-table-full: the changed pixels are the tab strip rows and the hint
 * row, nothing between). Old -> new, as printed by section V on 24d5447ca:
 *   0 0x3e4ca672 -> 0xfb6d5912   1 0x1638e5be -> 0xea2d964e
 *   2 0xc8c9da84 -> 0x7a5ab4c4   3 0xa78cac38 -> 0xac743688
 *   4 0xc6e6b009 -> 0x64b9df31   5 0xde000ded -> 0x4b9b1635
 * From here "unchanged full screen" means equal to these post-kit values.
 * DZ-CONTAINERS 3 on the kit (lane 1, the rebase onto 89122bce5): the
 * full-screen crafting preview veil now sets blending on and back off (two
 * gfx_blending calls per veil; same quads, same places), which the digest
 * counts. Post-kit -> with the veil fix, as printed by section V:
 *   0 0xfb6d5912 -> 0xf7d89fba   1 0xea2d964e -> 0xab46199e
 *   2 0x7a5ab4c4 -> 0x911c00ac   3 0xac743688 -> 0xc656fe88
 *   4 0x64b9df31 -> 0xbccdf849   5 0x4b9b1635 -> 0x304149ed
 * DESIGN-BUILD 11-22 wave 2 (lane 1, plan R2.6; section J pins the geometry):
 * the full-screen station's tab strip is the kit's joined strip drawn after
 * the boxes, "<" ">" are two light buttons with the bold chevron, nine page
 * dots show, recipe cells carry no count, empty armour slots show their
 * piece. Rows 24..57 (tabs), the dots on the left title strip, the recipe
 * cells' count digits and the four armour cells change; nothing else.
 * Old -> new, as printed by section V:
 *   0 0xf7d89fba -> 0x16393626   1 0xab46199e -> 0x45d31b32
 *   2 0x911c00ac -> 0x74b7b9cf   3 0xc656fe88 -> 0x7bc4a882
 *   4 0xbccdf849 -> 0x0ee02af4   5 0x304149ed -> 0x9ad02dd5
 * DZ-CONTAINERS 8 (wave 2): the portrait painter draws the figure only and
 * its CALLER draws what stands behind it, so the personal inventory's black
 * portrait backing is now one of the station's own quads (same place, same
 * colour; this rig doubles the painter, so the digest gains that quad). The
 * three personal-inventory cases only, old -> new:
 *   0 0x16393626 -> 0xe9ee3779   1 0x45d31b32 -> 0xff82a081
 *   4 0x0ee02af4 -> 0x4cf32a91   (2, 3, 5 = the crafting table: unchanged) */
/* SPLITINV-MATCH (2026-11-23, maintainer: "the edges of the design do not
 * match") re-pinned BY DESIGN: gutil_light_card now paints Beta's container
 * frame as the approved pictures draw it (notched 1-unit outline, 2-unit light
 * band top / left, 2-unit shadow band bottom / right; 18 quads for 4), joined
 * tabs are that frame's top, the inset strip has the slot art's two corner
 * units. Pixel proof against the r20 renderer: merge/SPLITINV-MATCH-RESULT.md.
 * Full-screen station digests, old -> new: 0xe9ee3779 -> 0xebcc8f8d, 0xff82a081 -> 0xd7bc20dd, 0x74b7b9cf -> 0xc677ee2b, 0x7bc4a882 -> 0x15119486, 0x4cf32a91 -> 0x78ab5731, 0x9ad02dd5 -> 0x94eafe35 */
/* SPLITINV-MATCH round 2 (2026-11-23, lead: "the design is the target")
 * re-pinned BY DESIGN: the locked menu hint row has the approved pictures'
 * spacing (glyph pitch + 2, word 6 px after the glyph, hints 22 px apart,
 * centred as the picture), and an empty armour slot's outline is drawn in the
 * pack art's own colour (it was tinted 66/255).
 * Full-screen station digests, old -> new: 0xebcc8f8d -> 0x14e7c9cd, 0xd7bc20dd -> 0x074ab959, 0xc677ee2b -> 0x9142a40b, 0x15119486 -> 0x629bc596, 0x78ab5731 -> 0xf22e0671, 0x94eafe35 -> 0x48f45075
 *
 * DESIGN-GAPS-2 re-pin. Reason: the two title strips' words of the
 * FULL-SCREEN station start 8 px in and 7 rows down (the lock pictures'
 * two_box: F12.text_mid(sx + 8, mid); they were 6 px in, 6 rows down), and
 * the highlighted slot's name at the right of the window strip ends 8 px
 * inside it by its letters and sits on the same row (it was 2 px further
 * left, 1 row higher). Nothing else of these six frames changed: the split
 * digests and every wire digest are untouched. Section J2 pins the numbers.
 * old -> new: 0x14e7c9cd -> 0x2f72d1fd, 0x074ab959 -> 0x8006f3c9, 0x9142a40b -> 0x807fcc8b, 0x629bc596 -> 0xaa5e5716, 0xf22e0671 -> 0xca743b71, 0x48f45075 -> 0x2f6edef5
 *
 * DESIGN-GAPS-2 round 2 re-pin, the three INVENTORY frames only (the crafting
 * table has no portrait: its three digests stand). Reason: the figure stands
 * in the picture's inset well (bC-astra-inv2x2-hb2: the kit's well frame
 * around a 24,24,24 ground, 70 x 120 at 336,110); it was one flat black
 * rectangle. Section J3 pins the well's quads.
 * old -> new: 0x2f72d1fd -> 0xdff0e8a0, 0x8006f3c9 -> 0x962a4d2c, 0xca743b71 -> 0xacdde916
 *
 * DESIGN-GAPS-2 MAINTAINER CALLS re-pin (2026-11-23), all six. Reasons:
 * call 3 -- the tabs are the pictures' rail wheel (a light rail card, raised
 * tabs, chevrons cut into its ends; the joined strip and its two light
 * buttons are gone); call 9 -- both boxes are 296 rows (were 286) and the
 * recipe name sits on the pictures' row 327 (was 324); and the "Can make"
 * tick is the pictures' seven squares in 26,132,52. Sections G and J pin
 * each of these by number.
 * old -> new: 0xdff0e8a0 -> 0xcbe21a29, 0x962a4d2c -> 0x11c09175, 0x807fcc8b -> 0x7c2923e0, 0xaa5e5716 -> 0xd6899e67, 0xacdde916 -> 0xf6086973, 0x2f6edef5 -> 0xf01b8736
 *
 * PARITY-TEXT (2026-11-23, integrated in INTEG-1122 batch 3 on top of the
 * pins above): the stations now draw Beta's en_US.lang names ("Wooden
 * Planks", "Crafting Table", "Wood", ...: item_display_name). This suite
 * never loads a font (the width table is all zero), so only the strings move
 * the digest. On its own branch PARITY-TEXT re-pinned the pre-SPLITINV
 * values (0xe9ee3779 -> 0x430eb8b8, 0xff82a081 -> 0x1892793c, 0x74b7b9cf ->
 * 0x33434604, 0x7bc4a882 -> 0x5895c332, 0x4cf32a91 -> 0x07b566dc,
 * 0x9ad02dd5 -> 0xfdef9102); combined with the design re-pins all six are new:
 * old -> new: 0xcbe21a29 -> 0x8dc8ec34, 0x11c09175 -> 0x9409eab4, 0x7c2923e0 -> 0xb02a1c4d, 0xd6899e67 -> 0xf29a4967, 0xf6086973 -> 0x9d3ca92e, 0xf01b8736 -> 0x1a482c0b */
/* Milestone 2 #66 (2026-12-04, maintainer: "Wire up and polish existing source/item/inventory_sort.c")
 * re-pinned BY DESIGN for the three personal inventory (g2) frames only (the
 * crafting table g3 digests 2, 3, 5 are byte-identical): personal inventory now
 * renders the non-overlapping Sort entry button above the 2x2 output slot.
 * old -> new (g2 only): 0x8dc8ec34->0xe3167a6f, 0x9409eab4->0x59a5ccef, 0x9d3ca92e->0xbc5f1335 */
#define DIGEST_PIN_0 0xe3167a6f
#define DIGEST_PIN_1 0x59a5ccef
#define DIGEST_PIN_2 0xb02a1c4d
#define DIGEST_PIN_3 0xf29a4967
#define DIGEST_PIN_4 0xbc5f1335
#define DIGEST_PIN_5 0x1a482c0b

/* DESIGN-BUILD 11-22 (maintainer ruling 2026-11-22: the 11-20 r20 picks win,
 * r20-fable-inventory-split / -crafting-split): sections Q, U and Y below are
 * re-pinned from the r12 numbers to render_r20_fable.py craft_split, lower
 * pane (b = 12): recipe box {32,50,249,130}, window box {289,22,319,158},
 * recipes 6 x 3 at 25 px from 40,58, needs column at 198,58 (result at
 * 248,83), dots ending at 271 on row 118, name well {40,139,233,30} (name at
 * 48,147), title at 333,27, armour 30 px at 296,42 (+4 before boots), bag
 * 9 x 3 at 30 px from 331,42, the hotbar row at 331,136, tabs 36 px at
 * 62 + 38 k (rows 24..49, the open one 16..55) on the rail {36,26,240,32},
 * hint glyphs on rows 190..213; the upper pane 12 rows lower. The r12 text
 * in the comments below is history. */
/* ==== SPLITINV-R12 (maintainer 2026-11-22): the split pane = r12 ========== */
/* The approved picture tmp/jobs/ui-overhaul-1117/r12/fable/out/r12-split-
 * wii.png (1280x960 = 2x; the lower half is P2's 640x240 pane), measured from
 * its renderer (render_r12_fable.py -> r10 split_pane, call log) and checked
 * by pixel count on the PNG: boxes {32,40,246,138} + {286,40,321,138},
 * recipes 6 x 2 at 34 px from 53,48, name at 54,121, 9 page dots ending at
 * 256 (pitch 9), needs strip 30 px at 53,140, armour 30 px at 295,48 (+4
 * before boots), bag 9 x 3 at 30 px from 330,48, the HOTBAR as the 4th row
 * at 330,142 inside the right box, tabs 36 px at 61 + 38 k (inactive rows
 * 14..39, the open one raised 6..45) on a rail {35,16,240,32}, hint row
 * Move / Craft / Tab / Close centred on row ~194. */
static int hud_hotbar_calls, hud_owned_calls;
void __real_hud_menu_draw_hotbar(const struct client_session* owner, int width,
	int height, const struct hud_menu_hotbar* bar);
void __wrap_hud_menu_draw_hotbar(const struct client_session* owner, int width,
	int height, const struct hud_menu_hotbar* bar) {
	hud_hotbar_calls++;
	__real_hud_menu_draw_hotbar(owner, width, height, bar);
}
void __real_hud_menu_draw_owned(const struct client_session* owner, int width, int height);
void __wrap_hud_menu_draw_owned(const struct client_session* owner, int width, int height) {
	hud_owned_calls++;
	__real_hud_menu_draw_owned(owner, width, height);
}
static bool rect_in(struct rect a, struct rect box) {
	return a.x >= box.x && a.y >= box.y && a.x + a.w <= box.x + box.w && a.y + a.h <= box.y + box.h;
}
static const struct container_slot* slot_of(const struct recipe_station* s, size_t wire, size_t* index) {
	for(size_t k = 0; k < s->slot_count; k++)
		if(s->slots[k].slot == wire) {
			if(index) *index = k;
			return &s->slots[k];
		}
	return NULL;
}
static void section_q(void) {
	section = "Q";
	gstate.remote_session = false;
	static const int widths[2] = {640, 802};
	for(int wi = 0; wi < 2; wi++)
		for(int t = 0; t < 2; t++) {
			int W = widths[wi], ox = (W - 640) / 2;
			struct recipe_station_layout L;
			recipe_station_layout(t ? 3 : 2, W, 240, &L);
			/* gap 1: sizes */
			CHECK(L.left.x == ox + 32 && L.left.y == 50 && L.left.w == 249 && L.left.h == 130,
				"w%d t%d recipe box {%d,%d,%d,%d}, r12 {%d,40,246,138}", W, t, L.left.x, L.left.y,
				L.left.w, L.left.h, ox + 32);
			CHECK(L.right.x == ox + 289 && L.right.y == 22 && L.right.w == 319 && L.right.h == 158,
				"w%d t%d window box {%d,%d,%d,%d}, r12 {%d,40,321,138}", W, t, L.right.x, L.right.y,
				L.right.w, L.right.h, ox + 286);
			CHECK(L.cols == 6 && L.rows == 3 && L.cell == 25 && L.grid_x == ox + 40 && L.grid_y == 58,
				"w%d t%d recipes %d x %d at %d px from %d,%d, r12 6 x 2 at 34 px from %d,48", W, t,
				L.cols, L.rows, L.cell, L.grid_x, L.grid_y, ox + 53);
			CHECK(L.bag_x == ox + 331 && L.bag_y == 42 && L.bag_cell == 30,
				"w%d t%d bag %d px at %d,%d, r12 30 px at %d,48", W, t, L.bag_cell, L.bag_x, L.bag_y, ox + 330);
			/* gap 5: name left, dots right (one row), needs strip under it */
			CHECK(L.name_x == ox + 48 && L.name_y == 147 && !L.name_centre && L.name_well.x == ox + 40 && L.name_well.y == 139 && L.name_well.w == 233 && L.name_well.h == 30,
				"w%d t%d name at %d,%d, r12 %d,121 left", W, t, L.name_x, L.name_y, ox + 54);
			CHECK(L.dots_right == ox + 271 && L.dots_y == 118,
				"w%d t%d dots end %d at row %d, r12 %d / 125", W, t, L.dots_right, L.dots_y, ox + 256);
			CHECK(L.needs_x == ox + 198 && L.needs_y == 58 && L.needs_cell == 25,
				"w%d t%d needs strip at %d,%d, r12 %d,140", W, t, L.needs_x, L.needs_y, ox + 53);
			/* gap 4: no title in the split window box */
			CHECK(L.bag_title_x == ox + 333 && L.bag_title_y == 27, "w%d t%d split window box has a title", W, t);
			if(!t)
				CHECK(L.armour_x == ox + 296 && L.armour_y == 42 && L.armour_cell == 30,
					"w%d armour %d px at %d,%d, r12 30 px at %d,48", W, L.armour_cell, L.armour_x,
					L.armour_y, ox + 295);
			/* gap 7: tabs 36 px, inactive rows 14..39, the open one raised 6..45 */
			struct menu_tab_strip strip;
			CHECK(recipe_station_tab_strip(&L, 0, &strip) && strip.fits && strip.arrows
				&& strip.count == RECIPE_STATION_TABS, "w%d t%d tab strip", W, t);
			for(int k = 0; k < strip.count; k++) {
				bool open = k == strip.active;
				CHECK(strip.tabs[k].x == ox + 62 + 38 * k && strip.tabs[k].w == 36
					&& strip.tabs[k].y == (open ? 16 : 24) && strip.tabs[k].h == (open ? 40 : 26),
					"w%d t%d tab %d {%d,%d,%d,%d}, r12 {%d,%d,36,%d}", W, t, k, strip.tabs[k].x,
					strip.tabs[k].y, strip.tabs[k].w, strip.tabs[k].h, ox + 61 + 38 * k,
					open ? 6 : 14, open ? 40 : 26);
			}
			CHECK(strip.prev.x >= ox + 36 && strip.prev.x + strip.prev.w <= ox + 62
				&& strip.next.x >= ox + 250 && strip.next.x + strip.next.w <= ox + 276,
				"w%d t%d arrows inside the rail ends (prev %d..%d, next %d..%d)", W, t, strip.prev.x,
				strip.prev.x + strip.prev.w, strip.next.x, strip.next.x + strip.next.w);

			/* gap 2: the descriptors -- the hotbar is the 4th row INSIDE the box */
			reset_session(0);
			struct recipe_browser* b = open_station(0, t, W, 240);
			const struct recipe_station* s = &b->station;
			CHECK(s->menu.live_count == 9, "w%d t%d the hotbar row is still THE hotbar (live row)", W, t);
			for(int k = 0; k < 27; k++) {
				const struct container_slot* d = slot_of(s, main_base(t) + (size_t)k, NULL);
				CHECK(d && d->x == ox + 331 + 30 * (k % 9) && d->y == 42 + 30 * (k / 9) && d->extent == 30,
					"w%d t%d bag %d at %d,%d ext %d", W, t, k, d ? d->x : -1, d ? d->y : -1, d ? d->extent : -1);
			}
			for(int k = 0; k < 9; k++) {
				const struct container_slot* d = &s->slots[s->menu.live_first + (size_t)k];
				CHECK(d->slot == main_base(t) + 27 + (size_t)k && d->x == ox + 331 + 30 * k && d->y == 136
					&& d->extent == 30, "w%d t%d hotbar %d: wire %zu at %d,%d ext %d, r12 wire %zu at %d,142 30",
					W, t, k, d->slot, d->x, d->y, d->extent, main_base(t) + 27 + (size_t)k, ox + 330 + 30 * k);
			}
			if(!t)
				for(int k = 0; k < 4; k++) {
					const struct container_slot* d = slot_of(s, INVENTORY_SLOT_ARMOR + (size_t)k, NULL);
					int y = 42 + 30 * k + (k == 3 ? 4 : 0);
					CHECK(d && d->x == ox + 296 && d->y == y && d->extent == 30,
						"w%d armour %d at %d,%d ext %d, r12 %d,%d 30", W, k, d ? d->x : -1, d ? d->y : -1,
						d ? d->extent : -1, ox + 295, y);
				}
			for(size_t k = 0; k < s->slot_count; k++) {
				struct rect r = {s->slots[k].x, s->slots[k].y, s->slots[k].extent, s->slots[k].extent};
				CHECK(rect_in(r, R(L.right)), "w%d t%d slot %zu (wire %zu) outside the window box", W, t, k,
					s->slots[k].slot);
			}
		}

	/* gaps 2 + 3 + 5 + 7, drawn: no HUD hotbar / hearts in the pane while
	 * the station is open; the hotbar's items are drawn in the box row; the
	 * name + needs strip under the grid; every quad inside the boxes, the
	 * tab rail or the hint row. Full screen still draws the owner's HUD. */
	for(int h = 0; h < 2; h++) {
		int H = h ? 240 : 480;
		reset_session(0);
		static struct entity player;
		gstate.players[0].local_player = &player;
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		put(0, false, INVENTORY_SLOT_HOTBAR + 4, ITEM_STICK, 5);
		struct recipe_browser* b = open_station(0, false, 640, H);
		idle(0, false, 2);
		struct container_glyphs g = glyphs_of(0);
		hud_hotbar_calls = hud_owned_calls = 0;
		nquads = nditems = 0; recording = true;
		recipe_station_render(b, &gstate.players[0], win(0, false), &g);
		recording = false;
		if(H >= 480) {
			CHECK(hud_hotbar_calls >= 1, "full screen: the owner's HUD hotbar is no longer drawn");
			gstate.players[0].local_player = NULL;
			continue;
		}
		CHECK(hud_hotbar_calls == 0 && hud_owned_calls == 0,
			"split: the HUD hotbar was drawn under the open inventory (%d + %d calls)",
			hud_hotbar_calls, hud_owned_calls);
		struct recipe_station_layout L;
		recipe_station_layout(2, 640, 240, &L);
		bool stick_in_row = false, log_in_needs = false, result_in_needs = false;
		for(int k = 0; k < nditems; k++) {
			if(ditems[k].id == ITEM_STICK && ditems[k].y >= 136 && ditems[k].y < 166
			   && ditems[k].x >= 331 + 30 * 4 && ditems[k].x < 331 + 30 * 5)
				stick_in_row = true;
			if(ditems[k].id == BLOCK_LOG && ditems[k].y >= 58 && ditems[k].y < 83 && ditems[k].x >= 198
			   && ditems[k].x < 223)
				log_in_needs = true;
			if(ditems[k].id == BLOCK_PLANKS && ditems[k].y >= 83 && ditems[k].y < 108 && ditems[k].x >= 248
			   && ditems[k].x < 273)
				result_in_needs = true;
		}
		CHECK(stick_in_row, "split: hotbar slot 4's stick is not drawn in the box's hotbar row");
		CHECK(log_in_needs && result_in_needs, "split: needs row (log -> planks) not drawn under the grid "
			"(log %d, planks %d)", log_in_needs, result_in_needs);
		CHECK(b->station.view.name[0] != 0, "split: no recipe name under the grid");
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		uint8_t acts[8];
		recipe_station_row_probe(b, &f, false, &row, acts);
		/* the hint row's band: its rows across the pane's safe width (PC
		 * tests load no font, so label widths -- and the strip -- are not the
		 * drawn text widths; the row's own place is pinned below) */
		struct rect strip = {32, row.strip.y - 4, 576, row.strip.height + 8};
		struct rect rail = {36, 16, 240, 42};
		int outside = 0;
		for(int k = 0; k < nquads; k++) {
			struct rect q = {quads[k].x, quads[k].y, quads[k].w, quads[k].h};
			if(q.x <= 0 && q.y <= 0 && q.w >= 640 && q.h >= 240) continue; /* the pane's dim */
			if(rect_in(q, R(L.left)) || rect_in(q, R(L.right)) || rect_in(q, rail)
			   || (strip.w > 0 && rect_in(q, strip)))
				continue;
			if(outside++ < 4)
				CHECK(false, "split: quad {%d,%d,%d,%d} outside the boxes, rail and hint row",
					q.x, q.y, q.w, q.h);
		}
		gstate.players[0].local_player = NULL;
	}

	/* gap 5 empty state: nothing craftable -> no needs strip, nothing named */
	{
		reset_session(0);
		struct recipe_browser* b = open_station(0, false, 640, 240);
		idle(0, false, 2);
		struct container_glyphs g = glyphs_of(0);
		nquads = nditems = 0; recording = true;
		recipe_station_render(b, &gstate.players[0], win(0, false), &g);
		recording = false;
		int in_needs = 0;
		for(int k = 0; k < nditems; k++)
			if(ditems[k].y >= 50 && ditems[k].y < 180 && ditems[k].x < 281) in_needs++; /* anything in the recipe box */
		CHECK(b->station.list_count == 0 && in_needs == 0,
			"split empty: %d item(s) drawn in the name / needs rows", in_needs);
	}

	/* gap 6: the hint row under the boxes, centred on r12's row (~194),
	 * Move / Craft / Tab / Close with each family's own glyphs (4 hints). */
	for(int fam = 0; fam < 3; fam++)
		for(int focus = 0; focus < 2; focus++) {
			reset_session(0);
			put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
			struct recipe_browser* b = open_station(0, false, 640, 240);
			b->station.slots_focus = focus == 1;
			struct input_player_frame f;
			make_frame(&f, fam);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			/* GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B" + "keep Tab
			 * shown"; was Move / Craft / Tab / Close): the recipe box row
			 * alone holds 5 -- Tab stays, Manual grid advertises the popup */
			static const char* want[2][5] = {{"Move", "Craft", "Tab", "Manual grid", "Close"}, {"Move", "Pick", "Quick move", "Close", NULL}};
			int wn = focus ? 4 : 5;
			CHECK(n == wn, "fam %d focus %d: %d hints, want %d", fam, focus, n, wn);
			for(int k = 0; k < n && k < wn; k++)
				CHECK(row.cells[k].label && !strcmp(row.cells[k].label, want[focus][k]),
					"fam %d focus %d hint %d '%s', r12 '%s'", fam, focus, k,
					row.cells[k].label ? row.cells[k].label : "(null)", want[focus][k]);
			int centre = row.glyph_y + GUTIL_HINT_GLYPH / 2;
			CHECK(row.glyph_y == 190 && centre == 202, "fam %d focus %d: hint row centre on row %d, r12 ~194",
				fam, focus, centre);
			CHECK(row.strip.y == 188 && row.strip.y + row.strip.height == 216,
				"fam %d focus %d: hint strip rows %d..%d not between the boxes (177) and the safe bottom (215)",
				fam, focus, row.strip.y, row.strip.y + row.strip.height - 1);
			int left = 640, right = 0;
			for(int k = 0; k < n; k++) {
				if(row.cells[k].rect.x < left) left = row.cells[k].rect.x;
				if(row.cells[k].rect.x + row.cells[k].rect.width > right)
					right = row.cells[k].rect.x + row.cells[k].rect.width;
			}
			CHECK(n && left >= 32 && right <= 608 && abs((left + right) / 2 - 320) <= 6,
				"fam %d focus %d: hints x %d..%d, r12 centred in 32..608", fam, focus, left, right);
			if(n == wn && focus)
				CHECK(row.cells[1].glyph[0] == f.glyphs[IB_GUI_CLICK]
					&& row.cells[3].glyph[0] == f.glyphs[IB_INVENTORY]
					&& row.cells[2].glyph_count == 1 && row.cells[2].glyph[0] == f.glyphs[IB_GUI_QUICK_MOVE],
					"fam %d focus %d: glyphs are not this controller's", fam, focus);
			if(n == wn && !focus)
				CHECK(row.cells[1].glyph[0] == f.glyphs[IB_GUI_CLICK]
					&& row.cells[2].glyph_count == 2 && row.cells[2].glyph[0] == f.glyphs[IB_GUI_PREVIOUS]
					&& row.cells[2].glyph[1] == f.glyphs[IB_GUI_PAGE]
					&& row.cells[3].glyph_count == 1 && row.cells[3].glyph[0] == f.glyphs[IB_GUI_QUICK_MOVE]
					&& row.cells[4].glyph[0] == f.glyphs[IB_INVENTORY],
					"fam %d focus %d: glyphs are not this controller's", fam, focus);
		}

	/* gap 2: the in-box hotbar is selectable with the D-pad (personal) */
	{
		reset_session(0);
		struct recipe_browser* b = open_station(0, false, 640, 240);
		struct recipe_station* s = &b->station;
		/* SPLITINV-MATCH: nothing to make here (empty inventory), so the
		 * highlight opens on the held hotbar slot; see section E */
		CHECK(s->slots_focus && s->menu.selected == s->menu.live_first,
			"split personal with nothing to make opens on the held hotbar slot (in the box)");
		size_t bag20 = 0, boots = 0;
		slot_of(s, INVENTORY_SLOT_MAIN + 20, &bag20);
		slot_of(s, INVENTORY_SLOT_ARMOR + 3, &boots);
		s->menu.selected = bag20; /* bag row 3, column 2 */
		press(0, false, (struct container_input) {.down = true});
		CHECK(s->menu.selected == s->menu.live_first + 2,
			"down from bag row 3 col 2 -> hotbar col 2 (got wire %zu)", s->slots[s->menu.selected].slot);
		press(0, false, (struct container_input) {.up = true});
		CHECK(s->menu.selected == bag20, "up from the hotbar returns to bag row 3 col 2 (got wire %zu)",
			s->slots[s->menu.selected].slot);
		s->menu.selected = boots;
		press(0, false, (struct container_input) {.right = true});
		CHECK(s->menu.selected == s->menu.live_first, "right from boots -> hotbar col 0 (got wire %zu)",
			s->slots[s->menu.selected].slot);
		press(0, false, (struct container_input) {.left = true});
		CHECK(s->menu.selected == boots, "left from hotbar col 0 -> boots (got wire %zu)",
			s->slots[s->menu.selected].slot);
		s->menu.selected = s->menu.live_first + 8;
		s->menu.live_return = 0;
		press(0, false, (struct container_input) {.up = true});
		CHECK(s->slots[s->menu.selected].slot == INVENTORY_SLOT_MAIN + 26,
			"up from hotbar col 8 -> bag row 3 col 8 (got wire %zu)", s->slots[s->menu.selected].slot);
	}
}

/* ---- V: full screen byte-identical (pinned digests, taken on f7dc22152) ---- */
static uint32_t digest_of(int g, int W, bool recipes, bool details) {
	reset_session(0);
	static struct entity player;
	gstate.players[0].local_player = &player;
	bool t = g == 3;
	put(0, t, main_base(t), BLOCK_LOG, 3);
	put(0, t, main_base(t) + 1, BLOCK_PLANKS, 9);
	put(0, t, main_base(t) + 2, ITEM_STICK, 4);
	put(0, t, main_base(t) + 30, BLOCK_STONE, 12);
	struct recipe_browser* b = open_station(0, t, W, 480);
	if(recipes && b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
	if(!recipes && !b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
	idle(0, t, 2);
	b->details = details;
	if(details) idle(0, t, 1);
	struct container_glyphs gl = glyphs_of(t ? 1 : 0);
	digest = 2166136261u; digesting = true;
	recipe_station_render(b, &gstate.players[0], win(0, t), &gl);
	digesting = false;
	b->details = false;
	gstate.players[0].local_player = NULL;
	return digest;
}
static void section_v(void) {
	section = "V";
	struct { int g, W; bool recipes, details; uint32_t pin; } c[] = {
		{2, 640, false, false, DIGEST_PIN_0}, {2, 640, true, false, DIGEST_PIN_1},
		{3, 640, false, false, DIGEST_PIN_2}, {3, 640, true, true, DIGEST_PIN_3},
		{2, 802, false, false, DIGEST_PIN_4}, {3, 802, true, false, DIGEST_PIN_5},
	};
	for(size_t k = 0; k < sizeof(c) / sizeof(c[0]); k++) {
		uint32_t d = digest_of(c[k].g, c[k].W, c[k].recipes, c[k].details);
		printf("  DIGEST full g%d w%d recipes%d details%d 0x%08x\n", c[k].g, c[k].W, c[k].recipes,
			c[k].details, (unsigned)d);
		CHECK(d == c[k].pin, "full screen g%d w%d recipes %d details %d changed: 0x%08x, pinned 0x%08x",
			c[k].g, c[k].W, c[k].recipes, c[k].details, (unsigned)d, (unsigned)c[k].pin);
	}
}


/* ==== SPLITINV-R12 round 2 (Astra REJECT / Fable nits, 2026-11-22) ======== */
/* U  the two split panes (upper = player 1's, top = the TV's top edge: the
 *    whole layout RECIPE_STATION_UPPER_DY rows lower, open tab from row 24;
 *    lower = r12 as drawn, content ends <= pane row 215), the tab chevrons
 *    drawn == hit (one rect, boundary test), the r12 visual nits (armour
 *    outlines, 16 x 12 tick, no counts on recipe cells, the pale ring
 *    highlight), Down/Up between the last recipe row and the box hotbar, and
 *    pointer transactions on the relocated in-box hotbar in BOTH panes:
 *    settled click (wire main+27+k), a carried stack placed there, and the
 *    online path with a server rejection, the owed correction blocking the
 *    next click, and the correction landing. */
#ifdef RECIPE_STATION_SPLIT_R12
#define U_ROW_Y(l) ((l).row.y)
#else /* f7dc22152: no hint band in the layout */
#define U_ROW_Y(l) ((l).grid_y)
#endif
#ifdef RECIPE_STATION_PANE_UPPER
#define U_PANES 2
static struct recipe_browser* open_station_pane(unsigned p, bool table, unsigned pane) {
	struct client_session* s = &gstate.players[p];
	s->visible_window = table ? WINDOWC_CRAFTING : -1;
	bool ok = recipe_station_open_pane(&s->recipes, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY,
		win(p, table), 0, 640, 240, pane);
	assert(ok);
	for(int k = 0; k < 64 && !s->recipes.station.cache_valid; k++)
		recipe_station_refresh(&s->recipes, win(p, table));
	return &s->recipes;
}
static void layout_of(unsigned pane, unsigned g, struct recipe_station_layout* L) {
	recipe_station_layout_pane(g, 640, 240, pane, L);
}
#else /* round 1 (9662f8ebc): no pane -- every pane is laid out as the lower one */
#define U_PANES 2
static struct recipe_browser* open_station_pane(unsigned p, bool table, unsigned pane) {
	(void)pane;
	return open_station(p, table, 640, 240);
}
static void layout_of(unsigned pane, unsigned g, struct recipe_station_layout* L) {
	(void)pane;
	recipe_station_layout(g, 640, 240, L);
}
#endif
static void render_rec(struct recipe_browser* b, unsigned p, bool t) {
	struct container_glyphs g = glyphs_of(0);
	nquads = nditems = 0; recording = true;
	recipe_station_render(b, &gstate.players[p], win(p, t), &g);
	recording = false;
}
static int pane_dy(unsigned pane) { return pane ? 12 : 0; } /* r20: b = 24 upper, 12 lower */
static void u_ack(unsigned p, struct capture* c, bool accepted) {
	windowc_action_apply_result(win(p, false), c->last.payload.window_click.action_id, accepted);
}
static void section_u(void) {
	section = "U";
	gstate.remote_session = false;
	for(unsigned pane = 0; pane < U_PANES; pane++) {
		int dy = pane_dy(pane);
		/* --- the pane's rows --- */
		struct recipe_station_layout L0, L;
		recipe_station_layout(2, 640, 240, &L0);
		layout_of(pane, 2, &L);
		CHECK(L.left.y == L0.left.y + dy && L.right.y == L0.right.y + dy && L.grid_y == L0.grid_y + dy
			&& L.bag_y == L0.bag_y + dy && U_ROW_Y(L) == U_ROW_Y(L0) + dy && L.tabs.y == L0.tabs.y + dy,
			"pane %u: layout not %d rows below the lower pane's (box %d vs %d)", pane, dy, L.left.y, L0.left.y);
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		struct recipe_browser* b = open_station_pane(0, false, pane);
		idle(0, false, 2);
		render_rec(b, 0, false);
		int top = 999, bottom = -1;
		for(int k = 0; k < nquads; k++) {
			if(quads[k].x <= 0 && quads[k].y <= 0 && quads[k].w >= 640) continue; /* the dim */
			if(quads[k].y < top) top = quads[k].y;
			if(quads[k].y + quads[k].h > bottom) bottom = quads[k].y + quads[k].h;
		}
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		uint8_t acts[8];
		recipe_station_row_probe(b, &f, false, &row, acts);
		int row_end = row.glyph_y + GUTIL_HINT_GLYPH;
		if(pane) {
			CHECK(top >= 24, "upper pane: drawn from row %d, TV-safe top is 24", top);
			CHECK(bottom <= 240 && row_end <= 240, "upper pane: drawn to row %d / hints to %d, pane ends 240",
				bottom, row_end);
		} else {
			CHECK(top >= 16, "lower pane: drawn from row %d (r20: open tab from b+4 = 16)", top);
			CHECK(bottom <= 216 && row_end <= 216, "lower pane: content ends row %d / hints %d, must be <= 215",
				bottom - 1, row_end - 1);
		}
		/* --- chevrons: one rect, drawn == hit --- */
		struct menu_tab_strip strip;
		recipe_station_tab_strip(&L, b->station.page, &strip);
		int in_prev = 0, in_next = 0, stray = 0;
		for(int k = 0; k < nquads; k++) {
			if(quads[k].textured || quads[k].w != 3 || quads[k].h != 3) continue;
			struct rect q = {quads[k].x, quads[k].y, 3, 3};
			if(rect_in(q, R(strip.prev))) in_prev++;
			else if(rect_in(q, R(strip.next))) in_next++;
			else stray++;
		}
		CHECK(in_prev >= 12 && in_next >= 12 && stray == 0,
			"pane %u: chevron strokes prev %d next %d outside %d (drawn rect != hit rect)", pane, in_prev, in_next,
			stray);
		CHECK(menu_tab_strip_hit(&strip, strip.prev.x, strip.prev.y) == MENU_TAB_HIT_PREV
			&& menu_tab_strip_hit(&strip, strip.prev.x + strip.prev.w - 1, strip.prev.y + strip.prev.h - 1) == MENU_TAB_HIT_PREV
			&& menu_tab_strip_hit(&strip, strip.prev.x - 1, strip.prev.y) != MENU_TAB_HIT_PREV
			&& menu_tab_strip_hit(&strip, strip.prev.x, strip.prev.y - 1) != MENU_TAB_HIT_PREV
			&& menu_tab_strip_hit(&strip, strip.next.x, strip.next.y) == MENU_TAB_HIT_NEXT
			&& menu_tab_strip_hit(&strip, strip.next.x + strip.next.w - 1, strip.next.y + strip.next.h - 1) == MENU_TAB_HIT_NEXT
			&& menu_tab_strip_hit(&strip, strip.next.x + strip.next.w, strip.next.y) != MENU_TAB_HIT_NEXT,
			"pane %u: arrow hit boundaries", pane);
		CHECK(strip.prev.x <= 49 && strip.prev.x + strip.prev.w >= 56 && strip.next.x <= 256
			&& strip.next.x + strip.next.w >= 263, "pane %u: arrows do not cover r12's chevrons (x 48..54 / 255..261)",
			pane);
		/* --- Fable V2: the tick 16 x 12 (4 px strokes), not 24 px --- */
		const struct menu_rect* open = &strip.tabs[strip.active];
		int tick4 = 0, tick_big = 0;
		for(int k = 0; k < nquads; k++) {
			if(quads[k].textured || !rect_in((struct rect) {quads[k].x, quads[k].y, quads[k].w, quads[k].h}, R(*open)))
				continue;
			if(quads[k].w == 4 && quads[k].h == 4) tick4++;
			if(quads[k].w == 6 && quads[k].h == 6) tick_big++;
		}
		/* DESIGN-GAPS-2 (calls): the tick is the pictures' own seven squares
		 * (picture_tabs: S.tick, 26,132,52); it was an 8-square shape of the
		 * game's, 2 px right of the pictures' and 2 rows taller */
		CHECK(tick4 == 7 && tick_big == 0, "pane %u: tick strokes 4 px %d, 6 px %d (r12 16 x 12)", pane, tick4, tick_big);
		/* --- Fable V1: empty armour slots show the outlines --- */
		for(int a = 0; a < 4; a++) {
			int x = 296 + 3, y = 42 + 30 * a + (a == 3 ? 4 : 0) + 3 + dy;
			bool ghost = false;
			for(int k = 0; k < nquads; k++)
				if(quads[k].textured && quads[k].x == x && quads[k].y == y && quads[k].w == 24 && quads[k].h == 24)
					ghost = true;
			CHECK(ghost, "pane %u: armour slot %d has no outline at %d,%d", pane, a, x, y);
		}
		/* --- the highlight (SPLITINV-MATCH, r20-fable-inventory-split):
		 * the pack's own selector frame, cell + 8 = 33 px on the 25 px
		 * recipe cell, 4 px out (F12.Tabs.slot_focus); r12's two flat
		 * rings are gone. Never yellow. --- */
		if(b->station.slots_focus) press(0, false, (struct container_input) {.page_swap = true});
		CHECK(!b->station.slots_focus, "pane %u: swap to the recipes", pane);
		render_rec(b, 0, false);
		int pale = 0, selector = 0;
		for(int k = 0; k < nquads; k++) {
			if(!quads[k].textured && quads[k].r == 213 && quads[k].g == 232 && quads[k].b == 208) pale++;
			if(quads[k].textured && quads[k].w == 33 && quads[k].h == 33 && quads[k].x == 40 - 4
			   && quads[k].y == 58 - 4 + dy) selector++;
		}
		CHECK(pale == 0 && selector == 1, "pane %u: highlight flat pale sides %d, selector frame 33 px at the first cell %d",
			pane, pale, selector);
		/* --- Fable V3: recipe cells carry no count --- */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_PLANKS, 8);
		b = open_station_pane(0, false, pane);
		idle(0, false, 2);
		render_rec(b, 0, false);
		int counted = 0, result4 = 0;
		for(int k = 0; k < nditems; k++) {
			bool in_grid = ditems[k].x >= L.grid_x && ditems[k].x < L.grid_x + L.cols * L.cell
				&& ditems[k].y >= L.grid_y && ditems[k].y < L.grid_y + L.rows * L.cell;
			if(in_grid && ditems[k].count != 1) counted++;
			if(ditems[k].id == BLOCK_PLANKS && ditems[k].count == 4 && ditems[k].y >= L.needs_y + 25
			   && ditems[k].y < L.needs_y + 50)
				result4++;
		}
		CHECK(counted == 0 && result4 == 1, "pane %u: %d recipe cell(s) drew a count; needs-row result x4 %d", pane,
			counted, result4);

		/* --- Fable D-pad: Down from the last recipe row -> box hotbar, Up back --- */
		{
			struct recipe_station* s = &b->station;
			press(0, false, (struct container_input) {.page_swap = true});
			if(s->slots_focus) press(0, false, (struct container_input) {.page_swap = true});
			s->cell = 1;
			press(0, false, (struct container_input) {.down = true}); /* row 0 -> row 1 (or the hotbar) */
			for(int n = 0; n < 8 && !s->slots_focus; n++) press(0, false, (struct container_input) {.down = true});
			int live = container_menu_live_index(&s->menu, s->menu.selected);
			CHECK(live == 1, "pane %u: Down off the recipes landed on live %d, want 1", pane, live);
			press(0, false, (struct container_input) {.up = true});
			CHECK(!s->slots_focus && s->cell % (unsigned)L.cols == 1,
				"pane %u: Up from the hotbar did not return to the recipes (slots %d cell %u)", pane,
				s->slots_focus, s->cell);
		}

		/* --- pointer transactions on the in-box hotbar (offline) --- */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, ITEM_STICK, 5);
		b = open_station_pane(0, false, pane);
		idle(0, false, 2);
		struct capture c = {0};
		float bx = 331 + 15, by = 42 + 15 + dy;			/* bag slot 0 */
		float hx = 331 + 30 * 3 + 15, hy = 136 + 15 + dy; /* hotbar cell 3 */
		step(0, false, ptr(bx, by), &c);
		struct container_input in = ptr(bx, by);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN,
			"pane %u: settled pick on bag 0 sent %u click(s), slot %u", pane, c.clicks,
			c.last.payload.window_click.slot);
		struct item_data held;
		CHECK(inventory_get_picked_item(windowc_get_latest(win(0, false)), &held) && held.id == ITEM_STICK,
			"pane %u: the stick is not carried after the pick", pane);
		u_ack(0, &c, true);
		step(0, false, ptr(hx, hy), &c);
		step(0, false, ptr(hx, hy), &c);
		in = ptr(hx, hy);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.clicks == 2 && c.last.payload.window_click.slot == INVENTORY_SLOT_HOTBAR + 3,
			"pane %u: placing on box hotbar cell 3 sent %u click(s), slot %u (want %d)", pane, c.clicks,
			c.last.payload.window_click.slot, INVENTORY_SLOT_HOTBAR + 3);
		struct item_data at;
		CHECK(inventory_get_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_HOTBAR + 3, &at)
			&& at.id == ITEM_STICK && at.count == 5
			&& !inventory_get_picked_item(windowc_get_latest(win(0, false)), NULL),
			"pane %u: the carried stack is not in hotbar cell 3", pane);
		u_ack(0, &c, true);
		/* the highlight follows the pointer into the box row */
		CHECK(container_menu_live_index(&b->station.menu, b->station.menu.selected) == 3,
			"pane %u: the highlight is not on box hotbar cell 3", pane);

		/* --- online: the same click, the server rejects, the correction --- */
		gstate.remote_session = true;
		float h5 = 331 + 30 * 5 + 15;
		step(0, false, ptr(hx, hy), &c);
		in = ptr(hx, hy);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.clicks == 3 && c.last.payload.window_click.slot == INVENTORY_SLOT_HOTBAR + 3,
			"pane %u online: pick on hotbar cell 3 sent %u click(s), slot %u", pane, c.clicks,
			c.last.payload.window_click.slot);
		struct window_container* w = win(0, false);
		uint32_t serial = w->rejection_serial;
		u_ack(0, &c, false); /* Packet106 rejected */
		CHECK(w->rejection_serial == serial + 1, "pane %u online: the rejection was not recorded", pane);
		w->correction_pending = true; /* the server's Packet104 / 103(-1,-1) are owed */
		step(0, false, ptr(h5, hy), &c);
		step(0, false, ptr(h5, hy), &c);
		in = ptr(h5, hy);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.clicks == 3, "pane %u online: a click went out while the correction was owed", pane);
		windowc_slot_change(w, INVENTORY_SLOT_HOTBAR + 3, (struct item_data) {.id = ITEM_STICK, .count = 5});
		windowc_slot_change(w, SPECIAL_SLOT_PICKED_ITEM, (struct item_data) {0});
		w->correction_pending = false;
		CHECK(inventory_get_slot(windowc_get_latest(w), INVENTORY_SLOT_HOTBAR + 3, &at) && at.count == 5
			&& !inventory_get_picked_item(windowc_get_latest(w), NULL),
			"pane %u online: the correction did not restore hotbar cell 3", pane);
		idle(0, false, 1);
		step(0, false, ptr(hx, hy), &c);
		step(0, false, ptr(hx, hy), &c);
		in = ptr(hx, hy);
		in.pick = true;
		step(0, false, in, &c);
		CHECK(c.clicks == 4 && c.last.payload.window_click.slot == INVENTORY_SLOT_HOTBAR + 3,
			"pane %u online: after the correction the click did not go out (%u)", pane, c.clicks);
		u_ack(0, &c, true);
		gstate.remote_session = false;
	}
}

/* ==== SPLITINV-R12 round 3 (2026-11-22) ===================================== */
/* Y  split-only r12 tabs (raised light buttons, no bottom edge; card 02's
 *    gutil_tab_strip_draw byte-identical for every other screen), sideways
 *    on the box hotbar then Up = the bag slot above, the thin dark needs
 *    arrow, the chevrons on r12's rows (dark bbox x 48..55 / 254..261, rows
 *    25..37 of the lower pane). */
/* card 02 gutil_tab_strip_draw digest, printed identically by the b2f82c19c
 * build (merge/SPLITINV-R12-r3-RED.log).
 * DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2): the kit's one
 * tab look (open = panel colour, closed = darker and lower, no blending);
 * 0x992dffe1 -> 0xa6670f83 as printed on 24d5447ca; picture pair
 * merge/lane3/kit-pairs/ pair-dchest-full.
 * Review round 2 (lane 3, Astra: the focus ring surrounds a closed tab's
 * drawn FACE, not the empty rows above it): this strip's focused tab 2 is
 * closed, so its ring starts 6 rows lower; 0xa6670f83 -> 0x89feb5f3 as
 * printed on e5b1cb694. Nothing else in the strip moved. */
/* SPLITINV-MATCH (2026-11-23, maintainer: "the edges of the design do not
 * match") re-pinned BY DESIGN: gutil_light_card now paints Beta's container
 * frame as the approved pictures draw it (notched 1-unit outline, 2-unit light
 * band top / left, 2-unit shadow band bottom / right; 18 quads for 4), joined
 * tabs are that frame's top, the inset strip has the slot art's two corner
 * units. Pixel proof against the r20 renderer: merge/SPLITINV-MATCH-RESULT.md.
 * The strip in section Y has 24-row tabs (>= GUTIL_TAB_JOIN_MIN_H): frame-top tabs. 0x89feb5f3 -> 0x664bdee1 */
#define TABDRAW_PIN 0x664bdee1u
static void section_y(void) {
	section = "Y";
	gstate.remote_session = false;
	/* card 02's tab draw, as the other screens call it: labels, focus, arrows, dots */
	{
		struct gutil_button_bounds tabs[3] = {{40, 30, 80, 24}, {124, 30, 80, 24}, {208, 30, 80, 24}};
		struct gutil_button_bounds dots[3] = {{300, 39, 6, 6}, {310, 39, 6, 6}, {320, 39, 6, 6}};
		static const char* labels[3] = {"One", "Two", "Three"};
		digest = 2166136261u; digesting = true;
		gutil_tab_strip_draw(&(struct gutil_tab_strip) {.count = 3, .active = 1, .focus = 2, .tabs = tabs,
			.labels = labels, .prev = {10, 30, 24, 24}, .next = {340, 30, 24, 24}, .dots = dots, .dot_count = 3});
		digesting = false;
		printf("  DIGEST card02 tab strip 0x%08x\n", (unsigned)digest);
		CHECK(digest == TABDRAW_PIN, "card 02 gutil_tab_strip_draw changed: 0x%08x, pinned 0x%08x",
			(unsigned)digest, (unsigned)TABDRAW_PIN);
	}
	for(unsigned pane = 0; pane < 2; pane++) {
		int dy = pane ? 12 : 0;
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		struct recipe_browser* b = open_station_pane(0, false, pane);
		idle(0, false, 2);
		if(b->station.slots_focus) press(0, false, (struct container_input) {.page_swap = true}); /* recipes: the needs row is drawn */
		render_rec(b, 0, false);
		struct recipe_station_layout L;
		layout_of(pane, 2, &L);
		struct menu_tab_strip strip;
		recipe_station_tab_strip(&L, b->station.page, &strip);
		/* raised tabs (SPLITINV-MATCH: the top of the box's own frame,
		 * gutil_light_tab): the fill runs from under the 3-unit top band to
		 * the tab's LAST row -- no bottom edge -- 198 open, 148 closed (the
		 * picture's 65-alpha veil), between the 2-unit light and shadow
		 * bands; nothing blended */
		for(int k = 0; k < strip.count; k++) {
			const struct menu_rect* t = &strip.tabs[k];
			bool open_bottom = false, veil = false;
			for(int q = 0; q < nquads; q++) {
				if(!quads[q].textured && quads[q].x == t->x + 6 && quads[q].y == t->y + 6
				   && quads[q].w == t->w - 12 && quads[q].h == t->h - 6
				   && quads[q].r == (k == strip.active ? 198 : 148))
					open_bottom = true;
				if(!quads[q].textured && quads[q].blended && quads[q].r == 0 && quads[q].g == 0 && quads[q].b == 0
				   && quads[q].x >= t->x && quads[q].x < t->x + t->w && quads[q].y >= t->y
				   && quads[q].y < t->y + t->h && quads[q].w >= t->w - 4 && quads[q].w <= t->w)
					veil = true;
			}
			CHECK(open_bottom && !veil, "pane %u tab %d: the bottom edge is drawn (r20: none), blended %d", pane, k, veil);
		}
		/* thin dark needs arrow: shaft 17 x 2 of ink 56 on rows 154..155 (+dy) at x 88 */
		bool shaft = false;
		int old_arrow = 0;
		for(int q = 0; q < nquads; q++) {
			if(!quads[q].textured && quads[q].w == 17 && quads[q].h == 2 && quads[q].r == 56
			   && quads[q].x == 212 && quads[q].y == 94 + dy) /* r20: needs_x + 14, second row's middle */
				shaft = true;
			if(quads[q].textured && quads[q].w == 22 && quads[q].h == 15 && quads[q].y >= 58 + dy
			   && quads[q].y < 133 + dy)
				old_arrow++;
		}
		CHECK(shaft && old_arrow == 0, "pane %u: needs arrow shaft %d, textured furnace arrows %d", pane, shaft,
			old_arrow);
		/* chevrons on r12's rows and columns */
		int bx[2][4] = {{999, -1, 999, -1}, {999, -1, 999, -1}};
		for(int q = 0; q < nquads; q++) {
			if(quads[q].textured || quads[q].w != 3 || quads[q].h != 3 || quads[q].r != 69) continue;
			int side = quads[q].x < 150 ? 0 : 1;
			if(quads[q].x < bx[side][0]) bx[side][0] = quads[q].x;
			if(quads[q].x + 2 > bx[side][1]) bx[side][1] = quads[q].x + 2;
			if(quads[q].y < bx[side][2]) bx[side][2] = quads[q].y;
			if(quads[q].y + 2 > bx[side][3]) bx[side][3] = quads[q].y + 2;
		}
		CHECK(bx[0][0] == 49 && bx[0][1] == 56 && bx[0][2] == 35 + dy && bx[0][3] == 47 + dy,
			"pane %u: prev chevron x %d..%d y %d..%d, r12 48..55 / %d..%d", pane, bx[0][0], bx[0][1], bx[0][2],
			bx[0][3], 25 + dy, 37 + dy);
		CHECK(bx[1][0] == 255 && bx[1][1] == 262 && bx[1][2] == 35 + dy && bx[1][3] == 47 + dy,
			"pane %u: next chevron x %d..%d y %d..%d, r12 254..261 / %d..%d", pane, bx[1][0], bx[1][1], bx[1][2],
			bx[1][3], 25 + dy, 37 + dy);
		/* sideways on the box hotbar, then Up: the bag slot above */
		{
			reset_session(0);
			put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
			put(0, false, INVENTORY_SLOT_MAIN + 1, BLOCK_PLANKS, 8);
			b = open_station_pane(0, false, pane);
			idle(0, false, 2);
			struct recipe_station* s = &b->station;
			if(s->slots_focus) press(0, false, (struct container_input) {.page_swap = true});
			s->cell = 1;
			for(int n = 0; n < 8 && !s->slots_focus; n++) press(0, false, (struct container_input) {.down = true});
			press(0, false, (struct container_input) {.right = true});
			CHECK(container_menu_live_index(&s->menu, s->menu.selected) == 2, "pane %u: Right on the hotbar", pane);
			press(0, false, (struct container_input) {.up = true});
			CHECK(s->slots_focus && s->slots[s->menu.selected].slot == INVENTORY_SLOT_MAIN + 20,
				"pane %u: Down, Right, Up went to %s wire %zu (want bag slot %d)", pane,
				s->slots_focus ? "slot" : "the recipes", s->slots_focus ? s->slots[s->menu.selected].slot : 0,
				INVENTORY_SLOT_MAIN + 20);
		}
	}
}

/* ==== DESIGN-BUILD 11-22: the full-screen crafting preview (AUDIT-B) ====== */
/* B  the highlighted recipe is SHOWN in the real grid and the result slot,
 *    faded: every veil quad (slot grey 139 over a pattern cell or the
 *    result) is drawn with blending ON, and the pattern items under it are
 *    drawn. On 8c14f1301 the veil was drawn with blending off -- opaque --
 *    so the grid stayed blank grey. */
/* ---- E: SPLITINV-MATCH (2026-11-23) -- the r20 pictures' edges and the open
 * highlight. The maintainer compared the real-Wii split inventory with
 * r20-fable-inventory-split.png: "the edges of the design do not match".
 *  E1 the box is Beta's container frame (gui/crafting.png 0,0 176x166)
 *     nine-sliced at GUI scale 2, as render_r20_fable.py R.panel draws it:
 *     the painted pixels of gutil_light_card equal the frame's four 7x7
 *     corners and its bands, texel for texel, in the menu material's inks;
 *  E2 a raised split tab (gutil_light_tab) is that frame's top with its sides
 *     running to the last row; closed = the inks under the 65-alpha veil;
 *  E3 the inset strip (gutil_well) is the slot art nine-sliced with a
 *     2-texel corner: the two off-diagonal corner units are the strip's own;
 *  E4 the split station paints the highlight with the pack's selector frame
 *     at cell * 48 / 36 (33 on the 25 px recipe cell, 40 on a 30 px slot);
 *  E5 where the highlight opens (the locked pictures). ---- */
#define E_CAN 40
static char e_canvas[E_CAN][E_CAN + 1];
static char e_ink(const struct quad* q) {
	if(q->r == 0 && q->g == 0 && q->b == 0) return 'O';
	if(q->r == 255) return 'L';
	if(q->r == 198) return 'P';
	if(q->r == 85) return 'S';
	if(q->r == 190) return 'l'; /* the veiled light */
	if(q->r == 148) return 'p'; /* the veiled fill */
	if(q->r == 63) return 's';	/* the veiled shadow */
	if(q->r == 139) return 'm'; /* the strip */
	if(q->r == 55) return 'd';	/* the strip's dark edge */
	return '?';
}
/* Paint the recorded plain quads, in order, into a canvas of GUI units (2 px)
 * whose origin is (x0, y0). */
static void e_raster(int x0, int y0) {
	for(int y = 0; y < E_CAN; y++) {
		memset(e_canvas[y], '.', E_CAN);
		e_canvas[y][E_CAN] = 0;
	}
	for(int k = 0; k < nquads; k++) {
		if(quads[k].textured) continue;
		for(int y = quads[k].y; y < quads[k].y + quads[k].h; y++)
			for(int x = quads[k].x; x < quads[k].x + quads[k].w; x++) {
				int ux = (x - x0) / 2, uy = (y - y0) / 2;
				if(x >= x0 && y >= y0 && ux < E_CAN && uy < E_CAN) e_canvas[uy][ux] = e_ink(&quads[k]);
			}
	}
}
static bool e_rows(int ux, int uy, const char* const* want, int rows) {
	for(int r = 0; r < rows; r++)
		if(strncmp(e_canvas[uy + r] + ux, want[r], strlen(want[r]))) {
			printf("    row %d at unit %d,%d: painted '%.*s', the frame has '%s'\n", r, ux, uy + r,
				(int)strlen(want[r]), e_canvas[uy + r] + ux, want[r]);
			return false;
		}
	return true;
}
static void section_e(void) {
	section = "E";
	gstate.remote_session = false;
	menu_material_set(NULL);
	/* E1: a 60 x 44 px card = 30 x 22 units. Beta's frame corners, read from
	 * the b1.7.3 gui/crafting.png texels (O outline 000000, L light FFFFFF,
	 * P fill C6C6C6, S shadow 555555, . nothing). */
	static const char* const tl[7] = {"..OOOOO", ".OLLLLL", "OLLLLLL", "OLLLPPP", "OLLPPPP", "OLLPPPP", "OLLPPPP"};
	static const char* const tr[7] = {"OOOO...", "LLLLO..", "LLLLPO.", "PPPPSSO", "PPPPSSO", "PPPPSSO", "PPPPSSO"};
	static const char* const bl[7] = {"OLLPPPP", "OLLPPPP", "OLLPPPP", "OLLPPPP", ".OPSSSS", "..OSSSS", "...OOOO"};
	static const char* const br[7] = {"PPPPSSO", "PPPPSSO", "PPPPSSO", "PPPSSSO", "SSSSSSO", "SSSSSO.", "OOOOO.."};
	{
		struct gutil_button_bounds card = {10, 10, 60, 44};
		gfx_blending(MODE_OFF);
		nquads = nditems = 0; recording = true;
		gutil_light_card(&card);
		recording = false;
		e_raster(10, 10);
		CHECK(e_rows(0, 0, tl, 7), "light card: the top-left corner is not the frame's");
		CHECK(e_rows(23, 0, tr, 7), "light card: the top-right corner is not the frame's");
		CHECK(e_rows(0, 15, bl, 7), "light card: the bottom-left corner is not the frame's");
		CHECK(e_rows(23, 15, br, 7), "light card: the bottom-right corner is not the frame's");
		bool bands = true, outside = false;
		for(int u = 7; u < 23; u++)
			bands = bands && !strncmp(e_canvas[0] + u, "O", 1) && e_canvas[1][u] == 'L' && e_canvas[2][u] == 'L'
				&& e_canvas[3][u] == 'P' && e_canvas[18][u] == 'P' && e_canvas[19][u] == 'S'
				&& e_canvas[20][u] == 'S' && e_canvas[21][u] == 'O';
		for(int u = 7; u < 15; u++)
			bands = bands && e_canvas[u][0] == 'O' && e_canvas[u][1] == 'L' && e_canvas[u][2] == 'L'
				&& e_canvas[u][3] == 'P' && e_canvas[u][26] == 'P' && e_canvas[u][27] == 'S'
				&& e_canvas[u][28] == 'S' && e_canvas[u][29] == 'O';
		for(int u = 0; u < E_CAN; u++)
			outside = outside || e_canvas[22][u] != '.' || e_canvas[u][30] != '.';
		CHECK(bands, "light card: bands are not outline 1 / light 2 (top, left) and shadow 2 / outline 1 (bottom, right) units");
		CHECK(!outside && nquads == 18, "light card: paints outside its bounds, or %d quads (18)", nquads);
		/* nothing blended, no texture: the inks are the material's */
		bool plain = true;
		for(int k = 0; k < nquads; k++) plain = plain && !quads[k].textured && !quads[k].blended;
		CHECK(plain, "light card: a textured or blended quad");
		/* under 24 px the one-line notices keep one unit per edge */
		struct gutil_button_bounds small = {10, 10, 60, 18};
		nquads = 0; recording = true;
		gutil_light_card(&small);
		recording = false;
		CHECK(nquads == 4 && quads[0].x == 10 && quads[0].y == 10 && quads[0].w == 60 && quads[0].h == 18,
			"an 18 px card is not the one-unit card (%d quads)", nquads);
	}
	/* E2: a 36 x 26 px tab = 18 x 13 units */
	for(int open = 0; open < 2; open++) {
		struct gutil_button_bounds tab = {10, 10, 36, 26};
		gfx_blending(MODE_BLEND); /* the tab turns blending off itself */
		nquads = 0; recording = true;
		gutil_light_tab(&tab, open);
		recording = false;
		e_raster(10, 10);
		static const char* const top_open[4] = {"..OOOOOOOOOOOOO...", ".OLLLLLLLLLLLLLO..", "OLLLLLLLLLLLLLLPO.",
			"OLLLPPPPPPPPPPPSSO"};
		static const char* const top_closed[4] = {"..OOOOOOOOOOOOO...", ".OlllllllllllllO..", "OllllllllllllllpO.",
			"OlllpppppppppppssO"};
		static const char* const foot_open = "OLLPPPPPPPPPPPPSSO";
		static const char* const foot_closed = "OllppppppppppppssO";
		CHECK(e_rows(0, 0, open ? top_open : top_closed, 4), "tab open %d: the top is not the frame's top", open);
		bool sides = true;
		for(int u = 4; u < 13; u++) sides = sides && !strncmp(e_canvas[u], open ? foot_open : foot_closed, 18);
		CHECK(sides && e_canvas[13][5] == '.', "tab open %d: the sides do not run to the last row with no bottom edge ('%.18s')",
			open, e_canvas[12]);
		bool blended = false;
		for(int k = 0; k < nquads; k++) blended = blended || quads[k].blended;
		CHECK(!blended, "tab open %d: blended", open);
	}
	/* E3: the well, 40 x 30 px = 20 x 15 units */
	{
		struct gutil_button_bounds well = {10, 10, 40, 30};
		nquads = 0; recording = true;
		gutil_title_strip(&well, NULL);
		recording = false;
		e_raster(10, 10);
		bool ok = e_canvas[0][0] == 'd' && e_canvas[0][18] == 'd' && e_canvas[0][19] == 'm' && e_canvas[13][0] == 'd'
			&& e_canvas[14][0] == 'm' && e_canvas[14][1] == 'L' && e_canvas[14][19] == 'L' && e_canvas[1][19] == 'L'
			&& e_canvas[1][1] == 'm' && e_canvas[13][18] == 'm' && e_canvas[15][0] == '.';
		CHECK(ok, "the well is not the nine-sliced slot (rows '%.20s' / '%.20s' / '%.20s')", e_canvas[0], e_canvas[1],
			e_canvas[14]);
	}
	/* E4 + E5 */
	for(unsigned pane = 0; pane < 2; pane++) {
		int dy = pane ? 12 : 0;
		/* E5a: something to make -> the first recipe of "Can make", and the
		 * picture's hint row (Move / Craft / Tab / Close) for every family */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		struct recipe_browser* b = open_station_pane(0, false, pane);
		struct recipe_station* s = &b->station;
		CHECK(s->cache_valid && s->list_count > 0 && !s->slots_focus && s->cell == 0 && s->scroll == 0
			&& s->page == RECIPE_STATION_CAN_MAKE && recipe_station_entry(b) == s->list[0],
			"pane %u: split personal with something to make does not open on the first recipe (slots %d, cell %u)", pane,
			s->slots_focus, s->cell);
		for(int fam = 0; fam < 3; fam++) {
			struct input_player_frame f;
			make_frame(&f, fam);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			/* GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B" + "keep Tab
			 * shown"; was Move / Craft / Tab / Close, 4 hints) */
			static const char* want[5] = {"Move", "Craft", "Tab", "Manual grid", "Close"};
			bool same = n == 5;
			for(int k = 0; same && k < 5; k++) same = row.cells[k].label && !strcmp(row.cells[k].label, want[k]);
			CHECK(same && row.cells[1].glyph[0] == f.glyphs[IB_GUI_CLICK] && row.cells[2].glyph_count == 2
				&& row.cells[2].glyph[0] == f.glyphs[IB_GUI_PREVIOUS] && row.cells[2].glyph[1] == f.glyphs[IB_GUI_PAGE]
				&& row.cells[3].glyph_count == 1 && row.cells[3].glyph[0] == f.glyphs[IB_GUI_QUICK_MOVE]
				&& row.cells[4].glyph[0] == f.glyphs[IB_INVENTORY],
				"pane %u fam %d: the opening hint row is not Move / Craft / Tab / Manual grid / Close with this controller's glyphs (%d hints)",
				pane, fam, n);
		}
		idle(0, false, 3);
		CHECK(!s->slots_focus && s->cell == 0, "pane %u: the open highlight left the first recipe on idle frames", pane);
		/* E6: the hint row's spacing is the picture's (render_r20_fable.py
		 * hint_row): a glyph takes its width + 2, the word starts 6 px after
		 * the last glyph, hints are 22 px apart, and the content starts at
		 * 320 - total / 2 (the picture: D-pad at x 118, "Move" at 148, A at
		 * 222, - at 328, + at 354, "1" at 442 with the game font). */
		for(int fam = 0; fam < 3; fam++) {
			struct input_player_frame f;
			make_frame(&f, fam);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			int total = 0;
			bool pitch = n == 5; /* GC-X "keep Tab shown": 5 hints (was 4), same spacing rule */
			for(int k = 0; pitch && k < n; k++) {
				const struct gutil_hint_cell* c = &row.cells[k];
				int last = c->glyph_count - 1;
				pitch = c->label_x == c->glyph_x[last] + c->glyph_w[last] + 6
					&& (c->glyph_count < 2 || c->glyph_x[1] == c->glyph_x[0] + c->glyph_w[0] + 2)
					&& (k == 0 || c->glyph_x[0] == row.cells[k - 1].label_x + row.cells[k - 1].label_w + 22);
				total += c->label_x + c->label_w - c->glyph_x[0] + (k ? 22 : 0);
			}
			CHECK(pitch && row.gap == 22 && row.cells[0].glyph_x[0] == 320 - total / 2,
				"pane %u fam %d: hint row spacing is not the picture's (gap %d, starts %d, total %d: want %d)", pane, fam,
				row.gap, row.cells[0].glyph_x[0], total, 320 - total / 2);
		}
		/* E4: the highlight on that recipe cell is the selector, 33 px, 4 out */
		render_rec(b, 0, false);
		int sel = 0, sel_other = 0;
		for(int k = 0; k < nquads; k++) {
			if(!quads[k].textured || quads[k].w != quads[k].h) continue;
			if(quads[k].w == 33 && quads[k].x == 40 - 4 && quads[k].y == 58 + dy - 4) sel++;
			else if(quads[k].w == 33 || quads[k].w == 40) sel_other++;
		}
		CHECK(sel == 1 && sel_other == 0, "pane %u: recipe highlight: %d selector frame(s) 33 px at 36,%d, %d elsewhere", pane, sel,
			54 + dy, sel_other);
		/* E7: an empty armour slot's outline is the pack's art in its own
		 * colour (the picture's 25,32,34 is Beta's texel): never tinted. A
		 * stand-in items sheet with pixels in column 15's four cells = a
		 * pack that has Beta's outline art. */
		{
			static uint8_t sheet[256 * 256 * 4];
			for(int piece = 0; piece < 4; piece++)
				memset(sheet + ((piece * 16 + 4) * 256 + 244) * 4, 255, 4 * 4);
			struct tex_gfx saved = texture_items;
			texture_items.data = sheet;
			texture_items.width = texture_items.height = 256;
			render_rec(b, 0, false);
			texture_items = saved;
			int outlines = 0, tinted = 0;
			for(int k = 0; k < nquads; k++)
				if(quads[k].textured && quads[k].w == 24 && quads[k].h == 24 && quads[k].x == 296 + 3) {
					outlines++;
					if(quads[k].r != 255 || quads[k].g != 255 || quads[k].b != 255 || quads[k].blended) tinted++;
				}
			CHECK(outlines == 4 && tinted == 0, "pane %u: %d armour outlines, %d tinted (want 4, 0)", pane, outlines, tinted);
			render_rec(b, 0, false);
		}
		/* ... and on a 30 px slot it is 40 px, 5 out */
		press(0, false, (struct container_input) {.page_swap = true});
		CHECK(s->slots_focus, "pane %u: swap to the slots", pane);
		render_rec(b, 0, false);
		const struct container_slot* at = &s->slots[s->menu.selected];
		sel = 0;
		for(int k = 0; k < nquads; k++)
			if(quads[k].textured && quads[k].w == 40 && quads[k].h == 40 && quads[k].x == at->x - 5 && quads[k].y == at->y - 5)
				sel++;
		CHECK(sel == 1, "pane %u: slot highlight: %d selector frame(s) 40 px around the 30 px slot", pane, sel);

		/* E5b: the list is swept in slices (C1), so on the open frame the
		 * recipe box is empty and cannot carry a highlight: it is on the
		 * HELD hotbar slot. When the first sweep lands with something to
		 * make and nothing was pressed, it takes the first recipe. */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		gstate.players[0].visible_window = -1;
		assert(recipe_station_open_pane(b, WINDOWC_INVENTORY, win(0, false), 3, 640, 240, pane));
		CHECK(s->slots_focus && !s->cache_valid && s->menu.selected == s->menu.live_first + 3,
			"pane %u: the cold open is not on the held hotbar slot (slots %d, valid %d)", pane, s->slots_focus,
			s->cache_valid);
		int frames = 0;
		for(; frames < 200 && !s->cache_valid; frames++) idle(0, false, 1);
		CHECK(s->cache_valid && s->list_count > 0 && !s->slots_focus && s->cell == 0,
			"pane %u: the landed list did not take the highlight (slots %d, cell %u, after %d frames)", pane,
			s->slots_focus, s->cell, frames);
		/* nothing to make: it stays on the held slot -> Move / Pick /
		 * Quick move / Close */
		reset_session(0);
		gstate.players[0].visible_window = -1;
		assert(recipe_station_open_pane(b, WINDOWC_INVENTORY, win(0, false), 3, 640, 240, pane));
		for(int k = 0; k < 200 && !s->cache_valid; k++) idle(0, false, 1);
		idle(0, false, 3);
		CHECK(s->cache_valid && s->list_count == 0 && s->slots_focus && s->menu.selected == s->menu.live_first + 3,
			"pane %u: nothing to make: the highlight is not on the held hotbar slot (slots %d, live %d)", pane, s->slots_focus,
			container_menu_live_index(&s->menu, s->menu.selected));
		{
			struct input_player_frame f;
			make_frame(&f, 0);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			CHECK(n == 4 && !strcmp(row.cells[1].label, "Pick") && !strcmp(row.cells[2].label, "Quick move"),
				"pane %u: nothing to make: the hint row is not Move / Pick / Quick move / Close", pane);
		}
		/* E5c: the player pressed something before the sweep landed: the
		 * highlight is theirs, the landing list does not take it */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		gstate.players[0].visible_window = -1;
		assert(recipe_station_open_pane(b, WINDOWC_INVENTORY, win(0, false), 3, 640, 240, pane));
		press(0, false, (struct container_input) {.right = true});
		size_t moved_to = s->menu.selected;
		for(int k = 0; k < 200 && !s->cache_valid; k++) idle(0, false, 1);
		idle(0, false, 3);
		CHECK(s->cache_valid && s->list_count > 0 && s->slots_focus && s->menu.selected == moved_to
			&& moved_to == s->menu.live_first + 4,
			"pane %u: a press before the list landed: the highlight moved by itself (slots %d, live %d)", pane,
			s->slots_focus, container_menu_live_index(&s->menu, s->menu.selected));
		/* a held stack keeps the highlight where the stack is */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		windowc_get_latest(win(0, false))->picked_item = (struct item_data) {.id = BLOCK_DIRT, .count = 2};
		gstate.players[0].visible_window = -1;
		assert(recipe_station_open_pane(b, WINDOWC_INVENTORY, win(0, false), 3, 640, 240, pane));
		for(int k = 0; k < 200 && !s->cache_valid; k++) idle(0, false, 1);
		CHECK(s->cache_valid && s->slots_focus, "pane %u: a held stack: the highlight left the slots", pane);
		windowc_get_latest(win(0, false))->picked_item = (struct item_data) {0};
		/* E5d: later, on the recipes with a list that EMPTIES, it stays (the
		 * empty box says why) -- the open rule runs once */
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		b = open_station_pane(0, false, pane);
		idle(0, false, 2);
		inventory_set_slot(windowc_get_latest(win(0, false)), INVENTORY_SLOT_MAIN, (struct item_data) {0});
		land(0, false);
		CHECK(s->list_count == 0 && !s->slots_focus, "pane %u: the list emptied later and the highlight jumped", pane);
		/* the crafting table opens on its first recipe, as before */
		reset_session(0);
		put(0, true, main_base(true), BLOCK_LOG, 3);
		b = open_station_pane(0, true, pane);
		CHECK(!b->station.slots_focus && b->station.cell == 0, "pane %u: the split table does not open on the first recipe", pane);
	}
	/* E8 (round 3, Astra: hit = drawn): a station tab is hit exactly where it
	 * is painted. Split wheel and full-screen joined strip, both panes /
	 * personal + table, 640 and 802:
	 *  - the painter is given each tab's FACE rectangle (the frame-top body
	 *    quad {x, y + 6, w, h - 6} is in the draw list), the open full-screen
	 *    tab's face including its 6 join rows inside the box;
	 *  - the two notched top corners are ground: row 0 is painted on
	 *    [x + 4, x + w - 6), row 1 on [x + 2, x + w - 4), row 2 on
	 *    [x, x + w - 2), the rows below over the whole width; the first row
	 *    under the face is not the tab. Probed pixel by pixel on those
	 *    boundaries through the hit function the station uses. */
	for(int W = 640; W <= 802; W += 162)
		for(int mode = 0; mode < 4; mode++) {
			bool full = mode >= 2, table = mode == 3;
			unsigned pane = full ? 0 : (unsigned)mode;
			reset_session(0);
			static struct entity e8_player;
			gstate.players[0].local_player = &e8_player;
			put(0, table, main_base(table), BLOCK_LOG, 3);
			struct client_session* cs = &gstate.players[0];
			cs->visible_window = table ? WINDOWC_CRAFTING : -1;
			struct recipe_browser* b = &cs->recipes;
			assert(recipe_station_open_pane(b, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY, win(0, table), 0, W,
				full ? 480 : 240, pane));
			for(int k = 0; k < 64 && !b->station.cache_valid; k++) recipe_station_refresh(b, win(0, table));
			render_rec(b, 0, table);
			struct recipe_station_layout L;
			recipe_station_layout_pane(table ? 3 : 2, W, full ? 480 : 240, pane, &L);
			struct menu_tab_strip strip;
			CHECK(recipe_station_tab_strip(&L, b->station.page, &strip) && strip.count == RECIPE_STATION_TABS,
				"w%d mode %d: no tab strip", W, mode);
			for(int k = 0; k < strip.count; k++) {
				const struct menu_rect* f = &strip.tabs[k];
				bool open = k == strip.active;
				bool body = false, below = false;
				for(int q = 0; q < nquads; q++) {
					if(quads[q].textured) continue;
					if(quads[q].x == f->x && quads[q].y == f->y + 6 && quads[q].w == f->w && quads[q].h == f->h - 6)
						body = true;
					/* nothing of this tab is painted under its face (the box's own
					 * quads span more than the tab's columns) */
					if(quads[q].x >= f->x && quads[q].x + quads[q].w <= f->x + f->w && quads[q].w >= f->w - 12
					   && quads[q].y < f->y + f->h && quads[q].y + quads[q].h > f->y + f->h && quads[q].y >= f->y)
						below = true;
				}
				CHECK(body && !below, "w%d mode %d tab %d: the painted tab is not its face {%d,%d,%d,%d} (body %d, below %d)",
					W, mode, k, f->x, f->y, f->w, f->h, body, below);
				if(full && open)
					CHECK(f->y + f->h == L.left.y + 6, "w%d mode %d: the open tab's face ends %d, the join ends %d", W, mode,
						f->y + f->h, L.left.y + 6);
				if(full && !open)
					CHECK(f->y + f->h == L.left.y, "w%d mode %d tab %d: a closed tab's face ends %d, the box starts %d", W,
						mode, k, f->y + f->h, L.left.y);
				struct { int x, y; bool on; const char* what; } probe[] = {
					{f->x + 3, f->y, false, "row 0 left notch"}, {f->x + 4, f->y, true, "row 0 first painted"},
					{f->x + f->w - 7, f->y, true, "row 0 last painted"}, {f->x + f->w - 6, f->y, false, "row 0 right notch"},
					{f->x + 1, f->y + 2, false, "row 1 left notch"}, {f->x + 2, f->y + 2, true, "row 1 first painted"},
					{f->x + f->w - 5, f->y + 3, true, "row 1 last painted"}, {f->x + f->w - 4, f->y + 3, false, "row 1 right notch"},
					{f->x, f->y + 4, true, "row 2 first painted"}, {f->x + f->w - 3, f->y + 5, true, "row 2 last painted"},
					{f->x + f->w - 2, f->y + 5, false, "row 2 right notch"}, {f->x, f->y + 6, true, "row 3 left edge"},
					{f->x + f->w - 1, f->y + 6, true, "row 3 right edge"}, {f->x + f->w, f->y + 6, false, "right of the tab"},
					{f->x - 1, f->y + 6, false, "left of the tab"}, {f->x + 5, f->y - 1, false, "above the tab"},
					{f->x + 5, f->y + f->h - 1, true, "the face's last row"},
				};
				for(size_t n = 0; n < sizeof(probe) / sizeof(probe[0]); n++) {
					int got = menu_tab_strip_hit_faces(&strip, (float)probe[n].x, (float)probe[n].y);
					CHECK((got == k) == probe[n].on, "w%d mode %d tab %d: %s (%d,%d) hits %d, want %s", W, mode, k,
						probe[n].what, probe[n].x, probe[n].y, got, probe[n].on ? "this tab" : "not this tab");
				}
				/* the first row under the face: never this tab (full open: the
				 * box under the join; split open: the box; closed: the box / rail) */
				CHECK(menu_tab_strip_hit_faces(&strip, (float)f->x + 5.0F, (float)(f->y + f->h)) != k,
					"w%d mode %d tab %d: the row under the face still hits the tab", W, mode, k);
			}
			/* through the real step: a settled A on a closed tab's notch pixel
			 * turns no page; on its first painted pixel of that row it does */
			{
				const struct menu_rect* f = &strip.tabs[strip.active + 1];
				unsigned page = b->station.page;
				struct capture c = {0};
				struct container_input in = ptr((float)f->x + 3.0F, (float)f->y);
				step(0, table, ptr(5.0F, 5.0F), &c); /* the pointer comes from elsewhere: it owns the focus */
				step(0, table, in, &c); step(0, table, in, &c);
				in.pick = true; step(0, table, in, &c);
				in.pick = false; step(0, table, in, &c);
				CHECK(b->station.page == page, "w%d mode %d: A on a tab's notch pixel turned the page", W, mode);
				in = ptr((float)f->x + 4.0F, (float)f->y);
				step(0, table, ptr(5.0F, 5.0F), &c);
				step(0, table, in, &c); step(0, table, in, &c);
				in.pick = true; step(0, table, in, &c);
				CHECK(b->station.page != page, "w%d mode %d: A on a tab's first painted pixel did not turn the page", W, mode);
			}
			gstate.players[0].local_player = NULL;
		}
	/* E9 (round 3, Opus nb1): a MOVING IR pointer before the list lands is
	 * input -- the highlight does not jump under it; a pointer that rests
	 * where it was still lets the first recipe take the highlight. */
	for(int moving = 0; moving < 2; moving++) {
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		gstate.players[0].visible_window = -1;
		struct recipe_browser* b = &gstate.players[0].recipes;
		struct recipe_station* s = &b->station;
		assert(recipe_station_open_pane(b, WINDOWC_INVENTORY, win(0, false), 3, 640, 240, RECIPE_STATION_PANE_LOWER));
		/* over the dim backdrop, on no control */
		step(0, false, ptr(8.0F, 8.0F), NULL);
		for(int k = 0; k < 200 && !s->cache_valid; k++)
			step(0, false, ptr(8.0F + (moving && k == 0 ? 3.0F : 0.0F), 8.0F), NULL);
		idle(0, false, 2);
		CHECK(s->cache_valid && s->list_count > 0 && s->slots_focus == (moving == 1),
			"pointer %s before the list landed: highlight on the %s", moving ? "moved" : "rested",
			s->slots_focus ? "slots" : "recipes");
	}
	/* full screen is unchanged: personal on the held hotbar slot (bC-astra-
	 * inv2x2-hb2: Move / Pick / Split / Tab / Close), table on the first
	 * recipe (r13-table-wii-hb2: Move / Craft / Details / Tab / Close) */
	for(int W = 640; W <= 802; W += 162) {
		reset_session(0);
		put(0, false, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3);
		struct recipe_browser* b = open_station(0, false, W, 480);
		CHECK(b->station.slots_focus && b->station.menu.selected == b->station.menu.live_first && !b->station.open_auto,
			"w%d: full-screen personal does not open on the held hotbar slot", W);
		idle(0, false, 3);
		CHECK(b->station.slots_focus, "w%d: full-screen personal left the hotbar on idle frames", W);
		reset_session(0);
		put(0, true, main_base(true), BLOCK_LOG, 3);
		b = open_station(0, true, W, 480);
		CHECK(!b->station.slots_focus && b->station.cell == 0, "w%d: the full-screen table does not open on the first recipe", W);
	}
}
static void section_b(void) {
	section = "B";
	gstate.remote_session = false;
	for(int t = 0; t < 2; t++) {
		reset_session(0);
		static struct entity player;
		gstate.players[0].local_player = &player;
		put(0, t, main_base(t), BLOCK_LOG, 3);
		struct recipe_browser* b = open_station(0, t, 640, 480);
		if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
		idle(0, t, 2);
		struct recipe_station_layout L;
		recipe_station_layout(t ? 3 : 2, 640, 480, &L);
		const struct recipe_station_view* v = &b->station.view;
		CHECK(!b->station.slots_focus && v->entry_valid && v->grid_empty, "t%d: no highlighted recipe to preview (valid %d, empty %d)",
			t, v->entry_valid, v->grid_empty);
		struct container_glyphs g = glyphs_of(0);
		blend_on = false; /* as the caller leaves it after the slot frames */
		nquads = nditems = 0; recording = true;
		recipe_station_render(b, &gstate.players[0], win(0, t), &g);
		recording = false;
		int n = t ? 3 : 2, veils = 0, opaque = 0, pattern_items = 0, result_items = 0;
		for(int k = 0; k < nquads; k++) {
			if(quads[k].textured || quads[k].r != 139 || quads[k].w != L.input_cell - 4 || quads[k].h != L.input_cell - 4)
				continue;
			bool in_grid = quads[k].x >= L.input_x && quads[k].x < L.input_x + n * L.input_cell
				&& quads[k].y >= L.input_y && quads[k].y < L.input_y + n * L.input_cell;
			bool on_result = quads[k].x == L.output_x + 2 && quads[k].y == L.output_y + 2;
			if(!in_grid && !on_result) continue;
			veils++;
			if(!quads[k].blended) opaque++;
		}
		for(int k = 0; k < nditems; k++) {
			if(ditems[k].x >= L.input_x && ditems[k].x < L.input_x + n * L.input_cell
			   && ditems[k].y >= L.input_y && ditems[k].y < L.input_y + n * L.input_cell)
				pattern_items++;
			if(ditems[k].x >= L.output_x && ditems[k].x < L.output_x + L.output_cell
			   && ditems[k].y >= L.output_y && ditems[k].y < L.output_y + L.output_cell)
				result_items++;
		}
		CHECK(veils >= 2 && pattern_items >= 1 && result_items == 1, "t%d: preview drew %d veil(s), %d pattern item(s), %d result item(s)",
			t, veils, pattern_items, result_items);
		CHECK(opaque == 0, "t%d: %d of %d preview veils are drawn with blending OFF (opaque: the recipe is hidden)", t, opaque, veils);
		gstate.players[0].local_player = NULL;
	}
}

bool slot_wire_is_left(const struct recipe_station* s, size_t k) {
	for(size_t j = 0; j < s->slot_count; j++) {
		if(j == k || container_menu_live_index(&s->menu, j) >= 0) continue;
		if(s->slots[j].x < s->slots[k].x && s->slots[j].y < s->slots[k].y + s->slots[k].extent
		   && s->slots[k].y < s->slots[j].y + s->slots[j].extent)
			return false;
	}
	return true;
}

/* J  DESIGN-BUILD 11-22 wave 2 (plan R2.6, lane 1; AUDIT-B "Inventory 2x2
 *    (single)" 1-4 and "Crafting table (single)" 1, 3): the FULL-SCREEN
 *    station is the lock pictures (bC-astra-inv2x2-hb2, r13-table-wii-hb2)
 *    in the kit look:
 *    - the five tabs are the kit's JOINED strip, drawn after the box and
 *      standing on it (tab bottom == box top, rows 24..57; closed tabs drawn
 *      6 rows lower in the same rectangles), at the pictures' places: 35 35
 *      36 35 35 wide, 2 apart, from x 65;
 *    - "<" and ">" are two light buttons 22 x 24 on rows 34..57, 2 px from
 *      the tabs (x 41 and 252; the pictures cut the chevrons into a rail);
 *    - NINE page dots show: 6 px squares on a 9 px pitch ending at x 259,
 *      row 81, the open page's white and 2 rows taller, the others grey 92
 *      (they were 139 on the 139 strip: one dark dot, eight invisible);
 *    - recipe cells carry no result count;
 *    - an empty armour slot of the full-screen inventory shows its piece.
 *    MAINTAINER CALLS 3 and 9 (2026-11-23, DESIGN-GAPS-2) replace two of
 *    the lines above: the tabs are the pictures' RAIL wheel (no joined
 *    strip, no light buttons), and the boxes are the pictures' 296 rows
 *    (58..353), over the first 9 rows of the HUD's armour / air row --
 *    accepted by the maintainer; section G carries the ruling. */
static int quad_index(bool textured, int x, int y, int w, int h) {
	for(int k = 0; k < nquads; k++)
		if(quads[k].textured == textured && quads[k].x == x && quads[k].y == y && quads[k].w == w
		   && quads[k].h == h)
			return k;
	return -1;
}
static void section_j(void) {
	section = "J";
	gstate.remote_session = false;
	static const int widths[2] = {640, 802};
	static const int tw[RECIPE_STATION_TABS] = {35, 35, 36, 35, 35};
	for(int wi = 0; wi < 2; wi++)
		for(int t = 0; t < 2; t++) {
			int W = widths[wi], ox = (W - 640) / 2;
			struct recipe_station_layout L;
			recipe_station_layout(t ? 3 : 2, W, 480, &L);
			struct menu_tab_strip strip;
			CHECK(recipe_station_tab_strip(&L, 0, &strip) && strip.count == RECIPE_STATION_TABS && strip.arrows
				&& strip.fits && strip.active == RECIPE_STATION_TABS / 2,
				"w%d t%d: five tabs + arrows, the open one in the middle", W, t);
			/* MAINTAINER CALL 3 (2026-11-23): the tabs are the pictures' RAIL
			 * wheel (r13-table-wii-hb2 / bC-astra-inv2x2-hb2), the wheel the
			 * split pane draws, on the pictures' full-screen numbers: closed
			 * tabs on rows 32..57, the open one rows 24..63, 35 35 36 35 35
			 * wide, 2 apart, from x 65; the chevrons' rects 20 x 22 at x 45
			 * and 249, row 38, inside the rail {39,34,236,32}. Every tab
			 * rectangle is its drawn face and the pointer hits exactly its
			 * painted pixels (the frame's notched top corners are ground).
			 * Was the kit's joined strip: closed rows 30..57, open 24..63,
			 * two light buttons 22 x 24 at x 41 / 252. */
			CHECK(L.rail.x == ox + 39 && L.rail.y == 34 && L.rail.w == 236 && L.rail.h == 32,
				"w%d t%d: rail {%d,%d,%d,%d}, want {%d,34,236,32}", W, t, L.rail.x, L.rail.y, L.rail.w, L.rail.h, ox + 39);
			int x = ox + 65;
			for(int k = 0; k < RECIPE_STATION_TABS; k++) {
				int top = k == 2 ? 24 : 32, foot = k == 2 ? 64 : 58;
				CHECK(strip.tabs[k].x == x && strip.tabs[k].y == top && strip.tabs[k].w == tw[k]
					&& strip.tabs[k].h == foot - top,
					"w%d t%d: tab %d {%d,%d,%d,%d}, drawn face {%d,%d,%d,%d}", W, t, k, strip.tabs[k].x, strip.tabs[k].y,
					strip.tabs[k].w, strip.tabs[k].h, x, top, tw[k], foot - top);
				CHECK(menu_tab_strip_hit_faces(&strip, x + 4.0F, top + 1.0F) == k
					&& menu_tab_strip_hit_faces(&strip, x + 3.0F, top + 1.0F) != k
					&& menu_tab_strip_hit_faces(&strip, x + 4.0F, foot - 1.0F) == k
					&& menu_tab_strip_hit_faces(&strip, x + 4.0F, (float)foot) != k
					&& (k == 2 || menu_tab_strip_hit_faces(&strip, x + 4.0F, 29.0F) == MENU_TAB_HIT_NONE),
					"w%d t%d: tab %d: the pointer does not hit exactly the drawn face", W, t, k);
				/* inside the rail's width; a closed tab ends where the box begins */
				CHECK(strip.tabs[k].x >= L.rail.x + 26 && strip.tabs[k].x + strip.tabs[k].w <= L.rail.x + L.rail.w - 26
					&& (k == 2 || strip.tabs[k].y + strip.tabs[k].h == L.left.y),
					"w%d t%d: tab %d leaves the rail's tab zone or does not end on the box top", W, t, k);
				x += tw[k] + 2;
			}
			CHECK(strip.prev.x == ox + 45 && strip.prev.y == 38 && strip.prev.w == 20 && strip.prev.h == 22
				&& strip.next.x == ox + 249 && strip.next.y == 38 && strip.next.w == 20 && strip.next.h == 22
				&& strip.prev.x >= L.rail.x && strip.next.x + strip.next.w <= L.rail.x + L.rail.w
				&& strip.prev.x + strip.prev.w <= strip.tabs[0].x && strip.next.x >= strip.tabs[4].x + strip.tabs[4].w
				&& menu_tab_strip_hit_faces(&strip, ox + 55.0F, 49.0F) == MENU_TAB_HIT_PREV
				&& menu_tab_strip_hit_faces(&strip, ox + 259.0F, 49.0F) == MENU_TAB_HIT_NEXT,
				"w%d t%d: arrow rects {%d,%d,%d,%d} {%d,%d,%d,%d}, want 20 x 22 at %d / %d, row 38, in the rail ends", W, t,
				strip.prev.x, strip.prev.y, strip.prev.w, strip.prev.h, strip.next.x, strip.next.y, strip.next.w,
				strip.next.h, ox + 45, ox + 249);
			reset_session(0);
			static struct entity player;
			gstate.players[0].local_player = &player;
			put(0, t, main_base(t), BLOCK_LOG, 3);
			struct recipe_browser* b = open_station(0, t, W, 480);
			if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
			idle(0, t, 2);
			render_rec(b, 0, t);
			{
				/* J2 (DESIGN-GAPS-2): the title strips' words and the
				 * highlighted slot's name, as the lock pictures place them
				 * (bC-astra-inv2x2-hb2 "Inventory ... Wooden Planks") */
				CHECK(RECIPE_STATION_FULL_TITLE_DX == 8 && RECIPE_STATION_FULL_TITLE_DY == 7,
					"full-screen strip words start at +%d,+%d (want +8,+7)", RECIPE_STATION_FULL_TITLE_DX,
					RECIPE_STATION_FULL_TITLE_DY);
				press(0, t, (struct container_input) {.page_swap = true}); /* onto the slots */
				for(size_t k = 0; k < b->station.slot_count; k++)
					if(b->station.slots[k].slot == main_base(t)) b->station.menu.selected = k;
				idle(0, t, 2);
				const struct recipe_station_view* v = &b->station.view;
				CHECK(b->station.slots_focus && v->label[0]
					&& v->label_x == L.title_right.x + L.title_right.w - 8 - (gutil_font_width(v->label, 16) - 2),
					"w%d t%d: the slot's name \"%s\" starts at %d: its letters do not end 8 px inside the strip (%d)",
					W, t, v->label, v->label_x, L.title_right.x + L.title_right.w - 8);
				press(0, t, (struct container_input) {.page_swap = true}); /* back to the recipes */
				idle(0, t, 2);
				render_rec(b, 0, t);
			}
			if(!t) {
				/* J3 (DESIGN-GAPS-2 round 2): the inventory's figure stands
				 * in the picture's well -- a 24,24,24 ground 2 px inside the
				 * 70 x 120 well at (336,110) -- and no black rectangle of
				 * that size is drawn any more */
				/* the LAST plain quad on that rectangle: the kit's well paints
				 * its own grey fill there first, the ground goes over it */
				int ground = -1;
				for(int q = 0; q < nquads; q++)
					if(!quads[q].textured && quads[q].x == L.portrait_x + 2 && quads[q].y == L.portrait_y + 2
					   && quads[q].w == L.portrait_w - 4 && quads[q].h == L.portrait_h - 4)
						ground = q;
				/* the old paint: ONE black quad on the whole 70 x 120 box (the
				 * well's own frame quads there are its edge greys, never 0) */
				int black_box = -1;
				for(int q = 0; q < nquads; q++)
					if(!quads[q].textured && quads[q].x == L.portrait_x && quads[q].y == L.portrait_y
					   && quads[q].w == L.portrait_w && quads[q].h == L.portrait_h && quads[q].r == 0
					   && quads[q].g == 0 && quads[q].b == 0)
						black_box = q;
				CHECK(L.portrait_x == ox + 336 && L.portrait_y == 110 && L.portrait_w == 70 && L.portrait_h == 120
					&& ground >= 0 && quads[ground].r == 24 && quads[ground].g == 24 && quads[ground].b == 24
					&& black_box < 0,
					"w%d: the portrait's ground is quad %d (grey %d), want 24,24,24 at %d,%d %dx%d and no full black box", W,
					ground, ground >= 0 ? quads[ground].r : -1, L.portrait_x + 2, L.portrait_y + 2, L.portrait_w - 4,
					L.portrait_h - 4);
			}
			/* drawn: the boxes, then the rail (a light card over the box's top
			 * rows), then the raised tabs on it. Box and rail are Beta's
			 * container frame -- a card's body quad is {x, y + 6, w, h - 12};
			 * a raised tab's is {x, y + 6, w, rows to its foot}. */
			int box = quad_index(false, L.left.x, L.left.y + 6, L.left.w, L.left.h - 12);
			int rail_q = quad_index(false, L.rail.x, L.rail.y + 6, L.rail.w, L.rail.h - 12);
			int open = quad_index(false, strip.tabs[2].x, 24 + 6, 36, 34);
			CHECK(box >= 0 && rail_q > box && open > rail_q,
				"w%d t%d: draw order box %d, rail %d, open tab %d (want box < rail < tab)", W, t, box, rail_q, open);
			for(int k = 0; k < RECIPE_STATION_TABS; k++) {
				if(k == 2) continue;
				CHECK(quad_index(false, strip.tabs[k].x, 32 + 6, tw[k], 20) > rail_q,
					"w%d t%d: closed tab %d is not drawn on rows 32..57 after the rail", W, t, k);
			}
			CHECK(quad_index(false, ox + 41, 34, 22, 24) < 0 && quad_index(false, ox + 252, 34, 22, 24) < 0,
				"w%d t%d: the kit look's light < / > buttons are still drawn", W, t);
			{
				/* the chevrons: dark 69 strokes of 3 x 3 centred in the arrow
				 * rects (a light copy one row lower), nothing else there */
				int dark[2] = {0, 0};
				for(int q = 0; q < nquads; q++)
					for(int side = 0; side < 2; side++) {
						struct menu_rect ar = side ? strip.next : strip.prev;
						if(!quads[q].textured && quads[q].w == 3 && quads[q].h == 3 && quads[q].r == 69
						   && quads[q].x >= ar.x && quads[q].x + 3 <= ar.x + ar.w && quads[q].y >= ar.y
						   && quads[q].y + 3 <= ar.y + ar.h)
							dark[side]++;
					}
				CHECK(dark[0] == 12 && dark[1] == 12, "w%d t%d: chevron strokes %d / %d inside their rects (want 12 each)", W,
					t, dark[0], dark[1]);
			}
			{
				/* the "Can make" tick of the open tab: the pictures' seven
				 * 4 x 4 squares in 26,132,52 from (tab x + 10, row 36) */
				int green = 0, gx0 = 9999, gy0 = 9999, gx1 = 0, gy1 = 0;
				for(int q = 0; q < nquads; q++)
					if(!quads[q].textured && quads[q].r == 26 && quads[q].g == 132 && quads[q].b == 52 && quads[q].w == 4
					   && quads[q].h == 4 && quads[q].y < 58) {
						green++;
						if(quads[q].x < gx0) gx0 = quads[q].x;
						if(quads[q].y < gy0) gy0 = quads[q].y;
						if(quads[q].x + 4 > gx1) gx1 = quads[q].x + 4;
						if(quads[q].y + 4 > gy1) gy1 = quads[q].y + 4;
					}
				if(b->station.page == RECIPE_STATION_CAN_MAKE)
					CHECK(green == 7 && gx0 == strip.tabs[2].x + 10 && gy0 == 36 && gx1 - gx0 == 16 && gy1 - gy0 == 12,
						"w%d t%d: the tick is %d squares in %d,%d..%d,%d (want 7 in a 16 x 12 box at %d,36)", W, t, green,
						gx0, gy0, gx1, gy1, strip.tabs[2].x + 10);
			}
			/* nine dots */
			int page = (int)b->station.page;
			int strip_q = quad_index(false, L.title_left.x, L.title_left.y, L.title_left.w, L.title_left.h);
			for(int k = 0; k < RECIPE_STATION_PAGES; k++) {
				bool lit = k == page;
				int q = quad_index(false, ox + 182 + 9 * k, lit ? 80 : 81, 6, lit ? 8 : 6);
				CHECK(q > strip_q && quads[q].r == (lit ? 255 : 92),
					"w%d t%d: page dot %d (open %d): quad %d grey %d, want %d at %d,%d after the title strip", W, t, k,
					page, q, q >= 0 ? quads[q].r : -1, lit ? 255 : 92, ox + 182 + 9 * k, lit ? 80 : 81);
			}
			/* no result count on a recipe cell (planks come 4 from a log) */
			int cells = 0, counted = 0;
			for(int k = 0; k < nditems; k++) {
				if(ditems[k].x < L.grid_x || ditems[k].x >= L.grid_x + L.cols * L.cell || ditems[k].y < L.grid_y
				   || ditems[k].y >= L.grid_y + L.rows * L.cell)
					continue;
				cells++;
				if(ditems[k].count != 1) counted++;
			}
			CHECK(cells >= 1 && counted == 0, "w%d t%d: %d of %d recipe cells carry a result count", W, t, counted,
				cells);
			/* the four armour pieces in the empty armour slots (inventory) */
			for(int a = 0; a < 4 && !t; a++)
				CHECK(quad_index(true, L.armour_x + 3, L.armour_y + 30 * a + 3, 24, 24) >= 0,
					"w%d: empty armour slot %d shows no piece at %d,%d", W, a, L.armour_x + 3,
					L.armour_y + 30 * a + 3);
			gstate.players[0].local_player = NULL;
		}
}

/* K  pack material (lane 3's plan A; lead 2026-11-22): on a pack whose box is
 *    dark the material's ink is white, so the station's text on the kit's
 *    boxes is drawn with the material's ink, and the pieces the station
 *    paints itself in the box colour (the split tab face and the seam under
 *    the open tab) take the material's panel colour. The Isabella II fixture
 *    = the neutral material with the values lane 3 pins for that pack
 *    (test_ui_lock_pack_material D / G: panel 115,115,115, ink white).
 *    Inventory and crafting table, full screen and split, recipes and
 *    Details: no glyph in Beta's dark 0x40. */
static void section_k(void) {
	section = "K";
	gstate.remote_session = false;
	struct menu_material m;
	menu_material_neutral(&m);
	memset(m.panel, 115, 3);
	memset(m.tab_open, 115, 3);
	memset(m.ink, 255, 3);
	menu_material_set(&m);
	for(int h = 0; h < 2; h++)
		for(int t = 0; t < 2; t++)
			for(int details = 0; details < 2; details++) {
				int H = h ? 240 : 480;
				reset_session(0);
				static struct entity player;
				gstate.players[0].local_player = &player;
				put(0, t, main_base(t), BLOCK_LOG, 3);
				struct recipe_browser* b = open_station(0, t, 640, H);
				if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
				idle(0, t, 2);
				b->details = details && H >= 480;
				render_rec(b, 0, t);
				int dark = 0, white = 0;
				for(int k = 0; k < nquads; k++) {
					if(!quads[k].textured || quads[k].w > 16) continue;
					if(quads[k].r == 64 && quads[k].g == 64 && quads[k].b == 64) dark++;
					if(quads[k].r == 255 && quads[k].g == 255 && quads[k].b == 255) white++;
				}
				CHECK(dark == 0 && white > 0, "H%d t%d details %d on the Isabella material: %d glyph(s) in dark 0x40, %d white",
					H, t, details, dark, white);
				if(H < 480) {
					struct recipe_station_layout L;
					recipe_station_layout(t ? 3 : 2, 640, H, &L);
					struct menu_tab_strip strip;
					recipe_station_tab_strip(&L, 0, &strip);
					const struct menu_rect* o = &strip.tabs[strip.active];
					/* SPLITINV-MATCH: one fill from under the tab's top band to
					 * its last row, 6 rows inside the box -- face, foot and seam */
					int face = quad_index(false, o->x + 6, o->y + 6, o->w - 12, o->h - 6);
					CHECK(face >= 0 && quads[face].r == 115 && o->y + o->h == L.left.y + 6,
						"split t%d: the open tab's face / foot / seam is grey %d, the box is 115", t,
						face >= 0 ? quads[face].r : -1);
				}
				gstate.players[0].local_player = NULL;
			}
	menu_material_set(NULL);
}

/* ---- x: GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B") -------------------
 * Split: the station's bottom hint row advertises Quick Move as "<glyph>
 * Manual grid" exactly when that button opens the Manual Grid popup -- the
 * recipe box with no craft in flight, or Details -- with the pane owner's
 * own Quick Move glyph (Wiimote+Nunchuk, Classic, GameCube); never on the
 * slots (there Quick Move is the slot's own) and never full screen (full
 * screen jumps to its visible grid; the full row keeps Move / Craft /
 * Details / Tab / Close). The cell is a pointer target that opens the popup
 * like the button. Inventory (2x2) and crafting table (3x3). */
static int row_find(const struct gutil_hint_row* row, int n, const char* label) {
	for(int k = 0; k < n; k++)
		if(row->cells[k].label && !strcmp(row->cells[k].label, label)) return k;
	return -1;
}
static void section_gcx(void) {
	section = "x";
	gstate.remote_session = false;
	for(int t = 0; t < 2; t++)
		for(int fam = 0; fam < 3; fam++) {
			reset_session(0);
			put(0, t, main_base(t), BLOCK_LOG, 3);
			struct recipe_browser* b = open_station(0, t, 640, 240);
			if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
			idle(0, t, 2);
			CHECK(!b->station.slots_focus && b->station.list_count > 0, "t%d: recipe box not focused", t);
			struct input_player_frame f;
			make_frame(&f, fam);
			struct gutil_hint_row row;
			uint8_t acts[8];
			/* recipe box */
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			int m = row_find(&row, n, "Manual grid");
			CHECK(m >= 0 && row.cells[m].glyph_count == 1 && row.cells[m].glyph[0] == f.glyphs[IB_GUI_QUICK_MOVE]
				&& acts[row.cells[m].item] == RECIPE_STATION_ACT_MANUAL,
				"t%d fam %d split recipes: no '<Quick Move glyph> Manual grid' hint (%d hints)", t, fam, n);
			/* "keep Tab shown" (maintainer 2026-11-26): Tab with its -/+ pair
			 * stays; this row alone holds 5 cells, at the pictures' 22 px */
			int tb = row_find(&row, n, "Tab");
			CHECK(n == 5 && row_find(&row, n, "Move") == 0 && row_find(&row, n, "Craft") == 1 && tb == 2 && m == 3
				&& row_find(&row, n, "Close") == 4 && row.gap == 22 && row.fits && !row.labels_dropped,
				"t%d fam %d split recipes: row is not Move / Craft / Tab / Manual grid / Close at gap 22 (%d hints, gap %d)",
				t, fam, n, row.gap);
			CHECK(tb >= 0 && row.cells[tb].glyph_count == 2 && row.cells[tb].glyph[0] == f.glyphs[IB_GUI_PREVIOUS]
				&& row.cells[tb].glyph[1] == f.glyphs[IB_GUI_PAGE],
				"t%d fam %d split recipes: Tab is not drawn with this controller's -/+ pair", t, fam);
			/* the button opens the popup there (the route this hint names) */
			CHECK(step(0, t, (struct container_input) {.quick_move = true}, NULL) == RECIPE_STATION_MANUAL,
				"t%d fam %d split recipes: Quick Move does not open the Manual Grid", t, fam);
			/* a craft in flight: the button opens nothing, so no hint */
			b->pending = true; /* in flight: the step's poll keeps it while the owner waits */
			gstate.players[0].craft_pending = true;
			gstate.players[0].craft_reply_serial = b->pending_serial;
			n = recipe_station_row_probe(b, &f, false, &row, acts);
			CHECK(row_find(&row, n, "Manual grid") < 0, "t%d fam %d: Manual grid shown while a craft is pending", t, fam);
			{ /* ...and that row is exactly the pre-GC-X split row (cap 4) */
				static const char* old[4] = {"Move", "Craft", "Tab", "Close"};
				bool same = n == 4;
				for(int k = 0; same && k < 4; k++) same = row.cells[k].label && !strcmp(row.cells[k].label, old[k]);
				CHECK(same, "t%d fam %d pending: row is not the old Move / Craft / Tab / Close (%d hints)", t, fam, n);
			}
			CHECK(step(0, t, (struct container_input) {.quick_move = true}, NULL) != RECIPE_STATION_MANUAL,
				"t%d fam %d: pending, yet Quick Move opened the Manual Grid", t, fam);
			b->pending = false;
			gstate.players[0].craft_pending = false;
			/* Details */
			b->details = true;
			n = recipe_station_row_probe(b, &f, false, &row, acts);
			m = row_find(&row, n, "Manual grid");
			/* Details had no Tab before GC-X (Move / Craft / Back): + Manual grid */
			CHECK(n == 4 && m == 2 && row.cells[m].glyph[0] == f.glyphs[IB_GUI_QUICK_MOVE] && row_find(&row, n, "Back") == 3
				&& row_find(&row, n, "Craft") == 1 && row_find(&row, n, "Tab") < 0,
				"t%d fam %d split Details: row is not Move / Craft / Manual grid / Back (%d hints)", t, fam, n);
			CHECK(step(0, t, (struct container_input) {.quick_move = true}, NULL) == RECIPE_STATION_MANUAL,
				"t%d fam %d split Details: Quick Move does not open the Manual Grid", t, fam);
			b->details = false;
			/* slots: Quick Move is the slot's own -- no Manual grid hint */
			press(0, t, (struct container_input) {.page_swap = true});
			CHECK(b->station.slots_focus, "t%d: swap to the slots", t);
			for(int held = 0; held < 2; held++) {
				n = recipe_station_row_probe(b, &f, held != 0, &row, acts);
				CHECK(n > 0 && row_find(&row, n, "Manual grid") < 0, "t%d fam %d held %d: Manual grid on the slots row",
					t, fam, held);
			}
			CHECK(step(0, t, (struct container_input) {.quick_move = true}, NULL) == RECIPE_STATION_NONE,
				"t%d fam %d: Quick Move on a slot asked for the Manual Grid", t, fam);
		}
	/* the hint cell is a pointer target: settled A on it opens the popup */
	for(int t = 0; t < 2; t++) {
		reset_session(0);
		put(0, t, main_base(t), BLOCK_LOG, 3);
		struct recipe_browser* b = open_station(0, t, 640, 240);
		if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
		idle(0, t, 2);
		struct input_player_frame f;
		make_frame(&f, 0);
		struct gutil_hint_row row;
		uint8_t acts[8];
		int n = recipe_station_row_probe(b, &f, false, &row, acts);
		int m = row_find(&row, n, "Manual grid");
		CHECK(m >= 0, "t%d: no Manual grid cell to point at", t);
		if(m < 0) continue;
		float x = row.cells[m].rect.x + 4.0F, y = row.cells[m].rect.y + 4.0F;
		struct capture c = {0};
		/* the pointer comes along the row from the Move legend (never a slot
		 * or a recipe), arrives, rests one frame with A up, then a fresh A */
		step(0, t, ptr(row.cells[0].rect.x + 4.0F, y), &c);
		step(0, t, ptr(x, y), &c);
		step(0, t, ptr(x, y), &c);
		struct container_input in = ptr(x, y);
		in.pick = true;
		enum recipe_station_result r = step(0, t, in, &c);
		CHECK(r == RECIPE_STATION_MANUAL && !c.clicks && !c.closes && !c.crafts,
			"t%d: settled A on the Manual grid cell did not open the Manual Grid (%d)", t, (int)r);
		/* the Tab cell beside it still works: settled A = the next tab */
		n = recipe_station_row_probe(b, &f, false, &row, acts);
		int tb = row_find(&row, n, "Tab");
		CHECK(tb >= 0, "t%d: no Tab cell to point at", t);
		if(tb < 0) continue;
		unsigned page = b->station.page;
		float tx = row.cells[tb].rect.x + 4.0F;
		step(0, t, ptr(row.cells[0].rect.x + 4.0F, y), &c);
		step(0, t, ptr(tx, y), &c);
		step(0, t, ptr(tx, y), &c);
		in = ptr(tx, y);
		in.pick = true;
		r = step(0, t, in, &c);
		CHECK(r == RECIPE_STATION_NONE && b->station.page == (page + 1) % RECIPE_STATION_PAGES && !c.clicks && !c.crafts,
			"t%d: settled A on the Tab cell did not step one tab (page %u -> %u)", t, page, b->station.page);
	}
	/* full screen: never advertised (Quick Move jumps to the visible grid);
	 * the full rows are unchanged */
	for(int t = 0; t < 2; t++)
		for(int details = 0; details < 2; details++) {
			reset_session(0);
			put(0, t, main_base(t), BLOCK_LOG, 3);
			struct recipe_browser* b = open_station(0, t, 640, 480);
			if(b->station.slots_focus) press(0, t, (struct container_input) {.page_swap = true});
			idle(0, t, 2);
			b->details = details != 0;
			struct input_player_frame f;
			make_frame(&f, 0);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = recipe_station_row_probe(b, &f, false, &row, acts);
			CHECK(n > 0 && row_find(&row, n, "Manual grid") < 0, "full t%d details %d: Manual grid advertised", t, details);
			if(!details) {
				static const char* want[5] = {"Move", "Craft", "Details", "Tab", "Close"};
				bool same = n == 5;
				for(int k = 0; same && k < 5; k++) same = row.cells[k].label && !strcmp(row.cells[k].label, want[k]);
				CHECK(same, "full t%d: the recipe row is no longer Move / Craft / Details / Tab / Close", t);
			}
			b->details = false;
		}
}

int main(void) {
	blocks_init();
	items_init();
	recipe_init();
	memset(&gstate, 0, sizeof(gstate));
	make_frame(&frames[0], 0);
	make_frame(&frames[1], 1);
	const char* only = getenv("UI13_ONLY");
	struct { char id; void (*fn)(void); } sections[] = {
		{'G', section_g}, {'H', section_h}, {'C', section_c}, {'I', section_i},
		{'A', section_a}, {'O', section_o}, {'F', section_f}, {'N', section_n},
		{'X', section_x}, {'S', section_s}, {'T', section_t}, {'R', section_r},
		{'D', section_d}, {'Z', section_z}, {'P', section_p}, {'M', section_m},
		{'W', section_w}, {'L', section_l}, {'Q', section_q}, {'V', section_v}, {'U', section_u}, {'Y', section_y},
		{'B', section_b}, {'J', section_j}, {'K', section_k}, {'E', section_e},
		{'x', section_gcx}, /* GC-X-MANUAL-CRAFTING (all 26 capitals are taken) */
	};
	for(size_t k = 0; k < sizeof(sections) / sizeof(sections[0]); k++) {
		if(only && !strchr(only, sections[k].id)) continue;
		int before = failures;
		sections[k].fn();
		printf("section %c: %s\n", sections[k].id, failures == before ? "ok" : "FAILED");
	}
	if(failures) {
		printf("FAIL UI card 13: %d check(s) failed\n", failures);
		return 1;
	}
	printf("PASS UI card 13\n");
	return 0;
}
