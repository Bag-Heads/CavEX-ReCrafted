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

/* UI card 02 -- tab and slot navigation; the first playable slot grid is the
 * dispenser, under the maintainer's 2026-11-19 "one hotbar" ruling:
 *   - the box holds the 9 machine slots and the 27 bag slots and draws NO
 *     hotbar row; the 9 hotbar descriptors ARE the live HUD hotbar cells at
 *     their gameplay place and size (x 140 + 40 k, y 385 full / 153 in a
 *     240 pane, 40 px);
 *   - the D-pad reaches all 45 slots, crosses machine <-> bag at the box
 *     edge and box bottom row <-> live hotbar (same column number, Up goes
 *     back to the box it came from);
 *   - every descriptor keeps Beta's ContainerDispenser wire slot
 *     (storage 0..8, main 9..35, hotbar 36..44) for the D-pad and the
 *     pointer; nothing about clicks, held-stack return or close changes.
 *
 * Sections (each prints its own line; UI02_ONLY=<letter> runs one):
 *   P  slot pins + hotbar descriptors == HUD cells, full and split, 640/802
 *   N  D-pad: all 45 reachable, box crossings both ways, edges stay
 *   W  D-pad focus and pointer -> the same wire slot as the drawn frame
 *   G  -/+ : one tab per press on a 2-page fixture, no-op on one page
 *   C  close with a held stack; pending and refused close
 *   O  split owner: two panes, own windows, own focus
 *   R  render: draw bounds == hit bounds, nothing of the box on the HUD
 *      band, the HUD draws the 9 hotbar cells, ONE highlight
 *   T  menu_tab_step / menu_tab_strip_layout            (card 02 API)
 *   F  gutil_slot_frame bounds                          (card 02 API)
 *   H  the locked container hint row: Move legend, cap  (card 02 API)
 * Round 2 (Sol R-UI02a):
 *   X  the pointer rule: with the pointer on screen a press acts only on
 *      what the pointer has rested on for a full frame; a press over a hint
 *      cell, the Move legend or an empty area never clicks a slot; the
 *      frame the pointer is lost or comes back ignores the press
 *   L  a pointer-chosen hotbar cell forgets the D-pad's return row
 *   S  split panes keep the outer margin: boxes, slots, highlight and
 *      notice from pane row 24, both owners; 63 descriptors per view
 *   K  the locked view's pointer controls are generic: hint row + tab strip
 *      from the layout the painter uses, the legacy arrow boxes are dead
 * DESIGN-BUILD 11-22:
 *   D  the r21 split dispenser (idea 2): boxes, cells, in-box hotbar row,
 *      name place, hint band + words (3 families), painter == hit bounds,
 *      ONE highlight, no HUD hotbar, 640 / 802, UPPER and LOWER pane
 *
 * UI02_BASE_PROBE compiles P N W G C O R only (no card 02 symbol), so the
 * same assertions can be run against the tree BEFORE the card: RED first. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/game_state.h"
#include "game/gui/container_compact.h"
#include "game/gui/container_menu.h"
#include "game/gui/menu_header.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "item/window_container.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"

/* ---- soft failures: every section reports, the run fails at the end ---- */
static int failures;
static const char* section = "?";
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			if(failures < 60) { \
				printf("  FAIL [%s] %s:%d: ", section, __FILE__, __LINE__); \
				printf(__VA_ARGS__); \
				printf("\n"); \
			} \
			failures++; \
		} \
	} while(0)

/* ---- link-time doubles (target_link_options --wrap) ---------------------- */
#define MAXQ 4096
struct quad {
	const struct tex_gfx* tex;
	bool textured;
	int x, y, w, h;
};
static struct quad quads[MAXQ];
static int nquads;
struct drawn_item {
	int id, x, y, size;
};
static struct drawn_item items_drawn[256];
static int nitems;
static bool recording, tex_on = true;
static const struct tex_gfx* bound;
static struct input_player_frame frames[2];
static int frame_w = 640, frame_h = 480;
static int sounds;

void __wrap_gfx_bind_texture(struct tex_gfx* t) { bound = t; }
void __wrap_gfx_texture(bool enabled) { tex_on = enabled; }
void __wrap_gfx_blending(enum gfx_blend mode) { (void)mode; }
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	(void)c;
	(void)uv;
	if(!recording || n != 4)
		return;
	assert(nquads < MAXQ);
	int minx = v[0], maxx = v[0], miny = v[1], maxy = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < minx) minx = v[3 * k];
		if(v[3 * k] > maxx) maxx = v[3 * k];
		if(v[3 * k + 1] < miny) miny = v[3 * k + 1];
		if(v[3 * k + 1] > maxy) maxy = v[3 * k + 1];
	}
	quads[nquads++] = (struct quad) {bound, tex_on, minx, miny, maxx - minx,
									 maxy - miny};
}
static void item_note(struct item_data* item, int x, int y, int size) {
	if(!recording)
		return;
	assert(nitems < 256);
	items_drawn[nitems++] = (struct drawn_item) {item ? item->id : -1, x, y,
												 size};
}
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	(void)layer;
	item_note(item, x, y, 32);
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	(void)layer;
	item_note(item, x, y, size);
}
int __wrap_gfx_width(void) { return frame_w; }
int __wrap_gfx_height(void) { return frame_h; }
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	assert(player < 2);
	*f = frames[player];
}
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event;
	(void)now;
	sounds++;
}

/* ---- fixtures ------------------------------------------------------------ */
/* The three families' approved cells (test_ui_geometry's table); 24 is the
 * whole D-pad (input_glyph.h). */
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
}

struct capture {
	unsigned clicks, closes, drops;
	struct server_rpc last;
};
static bool capture_send(void* user, struct server_rpc* rpc) {
	struct capture* out = user;
	out->last = *rpc;
	out->clicks += rpc->type == SRPC_WINDOW_CLICK;
	out->closes += rpc->type == SRPC_WINDOW_CLOSE;
	out->drops += rpc->type == SRPC_WINDOW_DROP;
	return true;
}

struct rect {
	int x, y, w, h;
};
static bool overlap(struct rect a, struct rect b) {
	return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h
		&& b.y < a.y + a.h;
}

/* THE EXPECTED GEOMETRY, written from the locked pictures
 * (bD-fable-dispenser-hb2.png, bD-fable-dispenser-split-hb2.png) and the
 * card 02 contract lines -- independent of the code under test. */
/* DESIGN-BUILD 11-22 (maintainer ruling: r21-fable-dispenser-split-2, numbers
 * from render_r21_fable.py dispenser(2)): a split pane's dispenser is a 134 px
 * box {108, b+7, 134, 158} with the nine slots on 40 px cells from (115, b+31)
 * and the chest's Inventory box {248, b+7, 284, 158}: 9x3 at 30 px from
 * (255, b+27) and its OWN hotbar row at b+121 (the same 9 wire slots, still
 * the menu's live row; no HUD hotbar). b = the pane's first safe row: 24 in
 * the UPPER pane, 12 in the LOWER one. The card-02 split numbers further down
 * (rows 24..128, 28 px, HUD cells) are superseded for split panes. */
static int pane_b(unsigned pane) { return pane == CONTAINER_COMPACT_PANE_UPPER ? 24 : 12; }
static struct rect r21_slot(int W, size_t wire, unsigned pane) {
	int ox = (W - 640) / 2, b = pane_b(pane);
	if(wire >= 36)
		return (struct rect) {ox + 255 + ((int)wire - 36) * 30, b + 121, 30, 30};
	if(wire < 9)
		return (struct rect) {ox + 115 + (int)(wire % 3) * 40, b + 31 + (int)(wire / 3) * 40, 40, 40};
	int k = (int)wire - 9;
	return (struct rect) {ox + 255 + (k % 9) * 30, b + 27 + (k / 9) * 30, 30, 30};
}
static struct gutil_button_bounds r21_band(int W, unsigned pane) {
	return (struct gutil_button_bounds) {(W - 640) / 2 + 32, pane_b(pane) + 176, 576, 28};
}
static struct rect expected_slot(int W, int H, size_t wire) {
	int ox = (W - 640) / 2;
	bool full = H >= 480;
	if(!full) /* container_compact_open is the LOWER pane */
		return r21_slot(W, wire, CONTAINER_COMPACT_PANE_LOWER);
	if(wire >= 36) { /* the LIVE hotbar: 40 px cells on the HUD's pitch */
		int k = (int)wire - 36;
		return (struct rect) {ox + 140 + 40 * k, full ? 385 : 153, 40, 40};
	}
	/* Round 2 (lead ruling on Sol R-UI02a P2-3): a split pane keeps its
	 * outer margin, so nothing of the menu starts above pane row 24 (card
	 * 01's MENU_SAFE_OUTER_Y). The two boxes sit in rows 24..128 on 28 px
	 * cells: machine 142,41; bag 263,41. Full screen is unchanged. */
	int s = full ? 40 : 28;
	if(wire < 9)
		return (struct rect) {ox + (full ? 260 : 142) + (int)(wire % 3) * s,
			(full ? 58 : 41) + (int)(wire / 3) * s, s, s};
	int k = (int)wire - 9;
	return (struct rect) {ox + (full ? 140 : 263) + (k % 9) * s,
		(full ? 204 : 41) + (k / 9) * s, s, s};
}
/* The HUD's own hotbar cell k, from the game's HUD layout: the selection
 * frame (bar + 1-unit overhang) inset by 2 units. */
static struct rect hud_cell(int W, int H, int k) {
	struct screen_ingame_hud_layout L;
	screen_ingame_hud_layout(W, H, &L);
	return (struct rect) {L.hotbar.x + 2 * GFX_GUI_SCALE + 20 * GFX_GUI_SCALE * k,
		L.hotbar.y + 2 * GFX_GUI_SCALE, 20 * GFX_GUI_SCALE, 20 * GFX_GUI_SCALE};
}

static void open_dispenser(struct container_compact* v,
						   struct window_container* wc, int W, int H,
						   size_t hotbar) {
	assert(windowc_create(wc, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE));
	bool opened = container_compact_open(v, WINDOW_TYPE_DISPENSER,
		DISPENSER_SIZE, hotbar, W, H);
	assert(opened && v->active && v->count == DISPENSER_SIZE);
}
static size_t index_of(const struct container_compact* v, size_t wire) {
	for(size_t k = 0; k < v->count; k++)
		if(v->slots[k].slot == wire)
			return k;
	return v->count;
}
static size_t focus_wire(const struct container_compact* v) {
	return v->menu.selected < v->count ? v->slots[v->menu.selected].slot
									   : (size_t)-1;
}
/* One D-pad press: the press frame, then a release frame. */
static void press_dir(struct container_compact* v, struct window_container* wc,
					  int dir) {
	struct capture c = {0};
	struct container_input in = {.up = dir == -1, .down = dir == 1,
		.left = dir == -2, .right = dir == 2};
	container_compact_step(v, wc, 7, &in, .016F, capture_send, &c);
	in = (struct container_input) {0};
	container_compact_step(v, wc, 7, &in, .016F, capture_send, &c);
	assert(!c.clicks && !c.closes && !c.drops);
}
static void focus_set(struct container_compact* v, size_t wire) {
	bool ok = container_compact_focus_slot(v, wire);
	assert(ok);
}

/* ==== P: pins ============================================================= */
static void test_pins(void) {
	section = "P";
	for(int W = 640; W <= 802; W += 162)
		for(int H = 240; H <= 480; H += 240) {
			struct container_compact v;
			struct window_container wc;
			open_dispenser(&v, &wc, W, H, 4);
			bool seen[DISPENSER_SIZE] = {0};
			for(size_t k = 0; k < v.count; k++) {
				size_t wire = v.slots[k].slot;
				CHECK(wire < DISPENSER_SIZE && !seen[wire],
					  "%dx%d descriptor %u: wire slot %u repeated or out of range",
					  W, H, (unsigned)k, (unsigned)wire);
				if(wire >= DISPENSER_SIZE)
					continue;
				seen[wire] = true;
				struct rect e = expected_slot(W, H, wire);
				int extent = container_slot_extent(&v.menu, &v.slots[k]);
				CHECK(v.slots[k].x == e.x && v.slots[k].y == e.y && extent == e.w,
					  "%dx%d wire %u at %d,%d size %d, the picture has %d,%d size %d",
					  W, H, (unsigned)wire, v.slots[k].x, v.slots[k].y, extent,
					  e.x, e.y, e.w);
				if(wire >= 36 && H >= 480) { /* full screen: the live HUD cells */
					struct rect h = hud_cell(W, H, (int)wire - 36);
					CHECK(v.slots[k].x == h.x && v.slots[k].y == h.y
						  && extent == h.w,
						  "%dx%d hotbar descriptor %u is not the HUD cell %d,%d %d",
						  W, H, (unsigned)wire - 36, h.x, h.y, h.w);
				}
			}
			/* Opening focus: the held hotbar slot, where the gameplay frame
			 * was (Beta ContainerDispenser hotbar = 36 + k). */
			CHECK(focus_wire(&v) == 36 + 4, "%dx%d opens on wire %u, not the held slot 40",
				  W, H, (unsigned)focus_wire(&v));
			windowc_destroy(&wc);
		}
	printf("  P pins: 9 machine + 27 bag in the box, 9 hotbar descriptors == HUD cells (640/802, full/split)\n");
}

/* ==== N: D-pad ============================================================ */
static void test_navigation(void) {
	section = "N";
	static const int dirs[4] = {-1, 1, -2, 2};
	for(int H = 240; H <= 480; H += 240) {
		bool full = H >= 480;
		struct container_compact v;
		struct window_container wc;
		open_dispenser(&v, &wc, 640, H, 0);
		/* (1) every slot reachable from the opening focus */
		bool reached[DISPENSER_SIZE] = {0};
		size_t queue[DISPENSER_SIZE], head = 0, tail = 0;
		queue[tail++] = focus_wire(&v);
		reached[queue[0]] = true;
		while(head < tail) {
			size_t from = queue[head++];
			for(int d = 0; d < 4; d++) {
				focus_set(&v, from);
				press_dir(&v, &wc, dirs[d]);
				size_t to = focus_wire(&v);
				if(to < DISPENSER_SIZE && !reached[to]) {
					reached[to] = true;
					queue[tail++] = to;
				}
			}
		}
		int count = 0;
		for(size_t k = 0; k < DISPENSER_SIZE; k++)
			count += reached[k];
		CHECK(count == 45, "%s: the D-pad reaches %d of 45 slots", full ? "full" : "split", count);

		/* (2) inside a box: one cell per press, the outer edges stay */
		for(size_t wire = 0; wire < 36; wire++) {
			bool machine = wire < 9;
			int cols = machine ? 3 : 9, k = machine ? (int)wire : (int)wire - 9;
			int r = k / cols, c = k % cols;
			size_t base = machine ? 0 : 9;
			focus_set(&v, wire); press_dir(&v, &wc, -2);
			size_t left = focus_wire(&v);
			focus_set(&v, wire); press_dir(&v, &wc, 2);
			size_t right = focus_wire(&v);
			focus_set(&v, wire); press_dir(&v, &wc, -1);
			size_t up = focus_wire(&v);
			if(c > 0)
				CHECK(left == wire - 1, "%s wire %u left -> %u", full ? "full" : "split", (unsigned)wire, (unsigned)left);
			if(c < cols - 1)
				CHECK(right == wire + 1, "%s wire %u right -> %u", full ? "full" : "split", (unsigned)wire, (unsigned)right);
			if(r > 0)
				CHECK(up == base + (size_t)((r - 1) * cols + c), "%s wire %u up -> %u", full ? "full" : "split", (unsigned)wire, (unsigned)up);
			if(r < 2) {
				focus_set(&v, wire); press_dir(&v, &wc, 1);
				CHECK(focus_wire(&v) == base + (size_t)((r + 1) * cols + c), "%s wire %u down -> %u", full ? "full" : "split", (unsigned)wire, (unsigned)focus_wire(&v));
			}
			/* box edges */
			if(full) {
				/* machine over bag: the side edges stay put, never a
				 * diagonal jump into the other box */
				if(c == 0)
					CHECK(left == wire, "full wire %u left edge jumped to %u", (unsigned)wire, (unsigned)left);
				if(c == cols - 1)
					CHECK(right == wire, "full wire %u right edge jumped to %u", (unsigned)wire, (unsigned)right);
				if(machine && r == 0)
					CHECK(up == wire, "full machine top row %u up -> %u", (unsigned)wire, (unsigned)up);
				if(!machine && r == 0) /* bag top row -> machine bottom row, nearest column */
					CHECK(up == (size_t)(6 + (c <= 3 ? 0 : c == 4 ? 1 : 2)), "full bag col %d up -> %u", c, (unsigned)up);
				if(machine && r == 2) {
					focus_set(&v, wire); press_dir(&v, &wc, 1);
					CHECK(focus_wire(&v) == (size_t)(9 + 3 + c), "full machine col %d down -> %u, not the bag slot under it", c, (unsigned)focus_wire(&v));
				}
			} else {
				/* machine beside bag: the facing edges cross on the same row */
				if(machine && c == 2)
					CHECK(right == (size_t)(9 + r * 9), "split machine row %d right -> %u", r, (unsigned)right);
				if(machine && c == 0)
					CHECK(left == wire, "split machine left edge %u -> %u", (unsigned)wire, (unsigned)left);
				if(!machine && c == 0) /* r21: bag rows b+27/57/87 face machine rows b+31/71/111 */
					CHECK(left == (size_t)((r ? 1 : 0) * 3 + 2), "split bag row %d left -> %u", r, (unsigned)left);
				if(!machine && c == 8)
					CHECK(right == wire, "split bag right edge %u -> %u", (unsigned)wire, (unsigned)right);
				if(r == 0)
					CHECK(up == wire, "split top row %u up -> %u", (unsigned)wire, (unsigned)up);
			}
		}
		/* (3) box bottom row <-> live hotbar: same column number down, back
		 * to the box it came from going up */
		for(int box = 0; box < 2; box++) {
			if(full && box == 0)
				continue; /* full: the machine's bottom row leads to the bag */
			int cols = box ? 9 : 3;
			size_t bottom = box ? 9 + 18 : 6;
			for(int c = 0; c < cols; c++) {
				focus_set(&v, bottom + (size_t)c);
				press_dir(&v, &wc, 1);
				CHECK(focus_wire(&v) == (size_t)(36 + c), "%s %s col %d down -> wire %u, not live slot %d",
					  full ? "full" : "split", box ? "bag" : "machine", c, (unsigned)focus_wire(&v), c);
				press_dir(&v, &wc, 1);
				CHECK(focus_wire(&v) == (size_t)(36 + c), "down on the live hotbar moved to %u", (unsigned)focus_wire(&v));
				press_dir(&v, &wc, -1);
				CHECK(focus_wire(&v) == bottom + (size_t)c, "%s live %d up -> %u, not back to the %s", full ? "full" : "split", c, (unsigned)focus_wire(&v), box ? "bag" : "machine");
			}
			/* walk along the live row, then up: the box it came from, the
			 * live slot's column number (clamped to the box's width) */
			focus_set(&v, bottom);
			press_dir(&v, &wc, 1);
			for(int k = 1; k < 9; k++) {
				press_dir(&v, &wc, 2);
				CHECK(focus_wire(&v) == (size_t)(36 + k), "live row right -> %u", (unsigned)focus_wire(&v));
			}
			press_dir(&v, &wc, 2);
			CHECK(focus_wire(&v) == 44, "live row right edge -> %u", (unsigned)focus_wire(&v));
			press_dir(&v, &wc, -1);
			CHECK(focus_wire(&v) == bottom + (size_t)(cols - 1), "%s live 8 up -> %u (came from the %s)", full ? "full" : "split", (unsigned)focus_wire(&v), box ? "bag" : "machine");
			focus_set(&v, bottom + (size_t)(cols - 1));
			press_dir(&v, &wc, 1);
			for(int k = cols - 1; k > 0; k--)
				press_dir(&v, &wc, -2);
			press_dir(&v, &wc, -2);
			CHECK(focus_wire(&v) == 36, "live row left edge -> %u", (unsigned)focus_wire(&v));
			press_dir(&v, &wc, -1);
			CHECK(focus_wire(&v) == bottom, "%s live 0 up -> %u", full ? "full" : "split", (unsigned)focus_wire(&v));
		}
		/* (4) Up from the OPENING focus (no box visited yet): the bag slot
		 * straight above in Beta's slot order (hotbar k -> main row 3,
		 * column k), full and split (round 2, Sol R-UI02a P2-2) */
		windowc_destroy(&wc);
		for(size_t hb = 0; hb < 9; hb++) {
			open_dispenser(&v, &wc, 640, H, hb);
			press_dir(&v, &wc, -1);
			size_t want = 9 + 18 + hb;
			CHECK(focus_wire(&v) == want, "%s opening focus live %u up -> %u, want %u", full ? "full" : "split", (unsigned)hb, (unsigned)focus_wire(&v), (unsigned)want);
			windowc_destroy(&wc);
		}
	}
	printf("  N D-pad: 45 of 45 reachable, machine <-> bag and box <-> live hotbar both ways, edges stay (full + split)\n");
}

/* ==== W: wire slots ======================================================= */
static size_t wire_at(int W, int H, float px, float py) {
	for(size_t wire = 0; wire < DISPENSER_SIZE; wire++) {
		struct rect e = expected_slot(W, H, wire);
		if(px >= e.x && px < e.x + e.w && py >= e.y && py < e.y + e.h)
			return wire;
	}
	return (size_t)-1;
}
static void test_wire(void) {
	section = "W";
	for(int H = 240; H <= 480; H += 240) {
		struct container_compact v;
		struct window_container wc;
		open_dispenser(&v, &wc, 640, H, 0);
		for(size_t wire = 0; wire < DISPENSER_SIZE; wire++) {
			struct rect e = expected_slot(640, H, wire);
			for(int mode = 0; mode < 3; mode++) {
				/* 0 D-pad focus + A; 1 pointer centre + A; 2 pointer last pixel + A */
				struct inventory* inv = windowc_get_latest(&wc);
				for(size_t k = 0; k < DISPENSER_SIZE; k++)
					inv->items[k] = (struct item_data) {.id = 1, .count = (uint8_t)(k + 1)};
				inv->picked_item = (struct item_data) {0};
				struct capture c = {0};
				struct container_input in = {0};
				if(mode == 0) {
					/* the pointer has been off screen for a full frame */
					container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
					focus_set(&v, wire);
				} else {
					focus_set(&v, wire == 0 ? 44 : 0);
					v.menu.focus = (struct gutil_menu_focus) {0};
					in.pointer_valid = true;
					in.pointer_x = mode == 1 ? e.x + e.w * .5F : e.x + e.w - .5F;
					in.pointer_y = mode == 1 ? e.y + e.h * .5F : e.y + e.h - .5F;
					assert(wire_at(640, H, in.pointer_x, in.pointer_y) == wire);
					container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
					CHECK(v.menu.pointer_on_slot && focus_wire(&v) == wire,
						  "%d pointer on wire %u's drawn cell focuses %u", H, (unsigned)wire, (unsigned)focus_wire(&v));
				}
				in.pick = true;
				container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
				CHECK(c.clicks == 1 && !c.closes && !c.drops
					  && c.last.payload.window_click.window == 7
					  && c.last.payload.window_click.slot == wire
					  && !c.last.payload.window_click.right_click
					  && !c.last.payload.window_click.quick_move,
					  "%d mode %d: wire %u sent %u click(s) for slot %u", H, mode, (unsigned)wire, c.clicks, (unsigned)c.last.payload.window_click.slot);
				struct item_data held = windowc_get_latest(&wc)->picked_item;
				CHECK(held.id == 1 && held.count == wire + 1,
					  "%d mode %d: wire %u picked count %u, the slot held %u", H, mode, (unsigned)wire, held.count, (unsigned)wire + 1);
				windowc_discard_pending_actions(&wc);
			}
		}
		/* a press on the box between the cells clicks no slot */
		struct capture c = {0};
		struct inventory* inv = windowc_get_latest(&wc);
		inv->picked_item = (struct item_data) {0};
		focus_set(&v, 0);
		v.menu.focus = (struct gutil_menu_focus) {0};
		struct rect m = expected_slot(640, H, 0);
		struct container_input in = {.pointer_valid = true, .pointer_x = m.x - 6.0F, .pointer_y = m.y + 3.0F};
		assert(wire_at(640, H, in.pointer_x, in.pointer_y) == (size_t)-1);
		container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
		CHECK(!v.menu.pointer_on_slot, "%d pointer beside the machine grid is on a slot", H);
		windowc_destroy(&wc);
	}
	printf("  W wire: 45 slots x (D-pad, pointer centre, pointer last pixel) send Beta's ContainerDispenser slot and keep the count (full + split)\n");
}

/* ==== G: -/+ ============================================================== */
static void test_groups(void) {
	section = "G";
	struct container_compact v;
	struct window_container wc;
	struct capture c = {0};
	/* 2-page fixture: the split Large Chest (Chest 1 / Chest 2). Card 15
	 * re-pin: the single chest is ONE page now (storage + bag together). */
	assert(windowc_create(&wc, WINDOW_TYPE_CHEST, 90));
	assert(container_compact_open(&v, WINDOW_TYPE_CHEST, 90, 0, 640, 240));
	assert(v.view_count == 2);
	unsigned start = v.view;
	struct container_input next = {.page = true}, prev = {.previous = true},
		both = {.page = true, .previous = true}, idle = {0};
	container_compact_step(&v, &wc, 7, &next, .016F, capture_send, &c);
	CHECK(v.view == (start + 1) % 2, "+ moved %u -> %u", start, v.view);
	container_compact_step(&v, &wc, 7, &idle, .016F, capture_send, &c);
	CHECK(v.view == (start + 1) % 2, "an idle frame changed the tab");
	container_compact_step(&v, &wc, 7, &next, .016F, capture_send, &c);
	CHECK(v.view == start, "second + press -> %u", v.view);
	container_compact_step(&v, &wc, 7, &prev, .016F, capture_send, &c);
	CHECK(v.view == (start + 1) % 2, "- moved to %u", v.view);
	unsigned before = v.view;
	container_compact_step(&v, &wc, 7, &both, .016F, capture_send, &c);
	CHECK(v.view == before, "- and + together changed the tab");
	CHECK(!c.clicks && !c.closes && !c.drops, "a tab press sent an RPC");
	windowc_destroy(&wc);
	/* one page: the dispenser. -/+ do nothing at all. */
	for(int H = 240; H <= 480; H += 240) {
		open_dispenser(&v, &wc, 640, H, 3);
		focus_set(&v, 4);
		struct container_compact was = v;
		container_compact_step(&v, &wc, 7, &next, .016F, capture_send, &c);
		container_compact_step(&v, &wc, 7, &prev, .016F, capture_send, &c);
		CHECK(v.view == was.view && v.view_count == 1 && v.menu.selected == was.menu.selected
			  && !c.clicks && !c.closes, "%d: -/+ changed the one-page dispenser", H);
		windowc_destroy(&wc);
	}
	printf("  G -/+: one tab per press on the 2-page fixture, no-op on the one-page dispenser\n");
}

/* ==== C: close ============================================================ */
static void test_close(void) {
	section = "C";
	for(int H = 240; H <= 480; H += 240) {
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		struct container_input pick = {.pick = true}, close = {.close = true}, idle = {0};
		/* (a) held stack: one ordinary acknowledged return click into the
		 * player's 36, then the close -- as before the card */
		open_dispenser(&v, &wc, 640, H, 0);
		windowc_get_latest(&wc)->items[2] = (struct item_data) {.id = 1, .count = 7};
		focus_set(&v, 2);
		container_compact_step(&v, &wc, 7, &pick, .016F, capture_send, &c);
		CHECK(c.clicks == 1 && windowc_get_latest(&wc)->picked_item.count == 7, "%d: pick did not hold the stack", H);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		/* walk the highlight onto the live hotbar first: closing from there
		 * is the same close */
		focus_set(&v, 36 + 5);
		bool closed = container_compact_step(&v, &wc, 7, &close, .016F, capture_send, &c);
		CHECK(!closed && c.closes == 0 && c.clicks == 2, "%d: close with a held stack sent %u closes / %u clicks", H, c.closes, c.clicks);
		size_t target = c.last.payload.window_click.slot;
		CHECK(target >= 9 && target < 45, "%d: the held stack returns to slot %u, outside the player's 36", H, (unsigned)target);
		closed = container_compact_step(&v, &wc, 7, &idle, .016F, capture_send, &c);
		CHECK(!closed && c.closes == 0, "%d: closed before the return click was acknowledged", H);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		closed = container_compact_step(&v, &wc, 7, &idle, .016F, capture_send, &c);
		CHECK(closed && c.closes == 1 && !c.drops && c.last.payload.window_close.window == 7, "%d: no close after the acknowledged return", H);
		CHECK(!inventory_get_picked_item(windowc_get_latest(&wc), NULL), "%d: the cursor still holds a stack after close", H);
		CHECK(windowc_get_latest(&wc)->items[target].id == 1 && windowc_get_latest(&wc)->items[target].count == 7, "%d: the returned stack is not 7 in slot %u", H, (unsigned)target);
		windowc_destroy(&wc);

		/* (b) refused: no room in the player's 36 -> no click, no close */
		open_dispenser(&v, &wc, 640, H, 0);
		c = (struct capture) {0};
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t k = 9; k < 45; k++)
			inv->items[k] = (struct item_data) {.id = 2, .count = 64};
		inv->items[0] = (struct item_data) {.id = 1, .count = 3};
		focus_set(&v, 0);
		container_compact_step(&v, &wc, 7, &pick, .016F, capture_send, &c);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		closed = container_compact_step(&v, &wc, 7, &close, .016F, capture_send, &c);
		CHECK(!closed && c.closes == 0 && c.clicks == 1 && v.menu.return_blocked && !v.menu.close_requested, "%d: a full inventory did not refuse the close", H);
		char label[128];
		container_menu_label(&v.menu, &wc, 0, label, sizeof label);
		CHECK(!strcmp(label, "Inventory full. Place item or Drop."), "%d: refused close says \"%s\"", H, label);
		windowc_destroy(&wc);

		/* (c) pending: Close while a click is unacknowledged waits (local
		 * authority), then closes once it is answered */
		open_dispenser(&v, &wc, 640, H, 0);
		c = (struct capture) {0};
		windowc_get_latest(&wc)->items[9] = (struct item_data) {.id = 1, .count = 5};
		windowc_get_latest(&wc)->items[10] = (struct item_data) {.id = 1, .count = 1};
		focus_set(&v, 9);
		container_compact_step(&v, &wc, 7, &pick, .016F, capture_send, &c);
		uint16_t pending = c.last.payload.window_click.action_id;
		closed = container_compact_step(&v, &wc, 7, &close, .016F, capture_send, &c);
		CHECK(!closed && c.closes == 0 && c.clicks == 1, "%d: close did not wait for the pending click", H);
		windowc_action_apply_result(&wc, pending, true);
		for(int n = 0; n < 4 && !closed; n++) {
			closed = container_compact_step(&v, &wc, 7, &idle, .016F, capture_send, &c);
			if(!closed && windowc_actions_pending(&wc))
				windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		}
		CHECK(closed && c.closes == 1 && !inventory_get_picked_item(windowc_get_latest(&wc), NULL), "%d: the pending close never completed", H);
		windowc_destroy(&wc);
	}
	printf("  C close: held stack returned by one acknowledged click then closed; full inventory refuses; a pending click is waited for (full + split)\n");
}

/* ==== O: split owners ===================================================== */
static void test_owners(void) {
	section = "O";
	struct container_compact a, b;
	struct window_container wa, wb;
	open_dispenser(&a, &wa, 640, 240, 1);
	open_dispenser(&b, &wb, 640, 240, 7);
	CHECK(focus_wire(&a) == 37 && focus_wire(&b) == 43, "each pane opens on its own held slot (%u, %u)", (unsigned)focus_wire(&a), (unsigned)focus_wire(&b));
	for(size_t k = 0; k < DISPENSER_SIZE; k++)
		CHECK(a.slots[k].x == b.slots[k].x && a.slots[k].y == b.slots[k].y && a.slots[k].slot == b.slots[k].slot, "pane-local descriptor %u differs between owners", (unsigned)k);
	windowc_get_latest(&wa)->items[36 + 1] = (struct item_data) {.id = 1, .count = 9};
	windowc_get_latest(&wb)->items[36 + 7] = (struct item_data) {.id = 3, .count = 4};
	struct container_compact b_before = b;
	struct capture ca = {0}, cb = {0};
	press_dir(&a, &wa, -1);
	press_dir(&a, &wa, 2);
	press_dir(&a, &wa, 1);
	CHECK(!memcmp(&b, &b_before, sizeof b), "player 1's moves changed player 2's menu");
	struct container_input pick = {.pick = true};
	focus_set(&a, 37);
	container_compact_step(&a, &wa, 11, &pick, .016F, capture_send, &ca);
	container_compact_step(&b, &wb, 12, &pick, .016F, capture_send, &cb);
	CHECK(ca.clicks == 1 && ca.last.payload.window_click.window == 11 && ca.last.payload.window_click.slot == 37, "owner 1's live-slot click went to window %u slot %u", ca.last.payload.window_click.window, (unsigned)ca.last.payload.window_click.slot);
	CHECK(cb.clicks == 1 && cb.last.payload.window_click.window == 12 && cb.last.payload.window_click.slot == 43, "owner 2's live-slot click went to window %u slot %u", cb.last.payload.window_click.window, (unsigned)cb.last.payload.window_click.slot);
	CHECK(windowc_get_latest(&wa)->picked_item.id == 1 && windowc_get_latest(&wb)->picked_item.id == 3, "the two cursors are not independent");
	/* a pointer outside the 640x240 pane is never this owner's */
	struct container_input outside = {.pointer_valid = true, .pointer_x = 160, .pointer_y = 393};
	container_compact_step(&a, &wa, 11, &outside, .016F, capture_send, &ca);
	CHECK(!a.menu.pointer_available, "a pointer in the other pane reached this owner");
	windowc_destroy(&wa);
	windowc_destroy(&wb);
	printf("  O split owners: own window, own focus, own cursor; the other pane's pointer is ignored\n");
}

/* ==== R: render =========================================================== */
static struct entity body[2];
static struct window_container inv_window[2];
static void render(const struct container_compact* v, struct window_container* wc, unsigned owner) {
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &frames[owner]);
	nquads = nitems = 0;
	tex_on = true;
	recording = true;
	container_compact_render(v, wc, 0, 0, &g);
	recording = false;
}
static int count_quads(const struct tex_gfx* tex, struct rect r) {
	int n = 0;
	for(int k = 0; k < nquads; k++)
		n += quads[k].textured && quads[k].tex == tex && quads[k].x == r.x && quads[k].y == r.y && quads[k].w == r.w && quads[k].h == r.h;
	return n;
}
static int count_items_at(int x, int y, int* id) {
	int n = 0;
	for(int k = 0; k < nitems; k++)
		if(items_drawn[k].x == x && items_drawn[k].y == y) {
			n++;
			if(id) *id = items_drawn[k].id;
		}
	return n;
}
static void test_render(void) {
	section = "R";
	for(unsigned owner = 0; owner < 2; owner++) {
		assert(windowc_create(&inv_window[owner], WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		body[owner].health = MAX_PLAYER_HEALTH;
		gstate.players[owner].local_player = &body[owner];
		gstate.players[owner].windows[WINDOWC_INVENTORY] = &inv_window[owner];
		/* window 0's own hotbar copy is deliberately DIFFERENT from the
		 * open window's: the live hotbar must show the open window */
		for(int k = 0; k < 9; k++)
			windowc_get_latest(&inv_window[owner])->items[INVENTORY_SLOT_HOTBAR + k] = (struct item_data) {.id = 5, .count = 1};
		inventory_set_hotbar(windowc_get_latest(&inv_window[owner]), 6);
	}
	for(int creative = 0; creative < 2; creative++)
	for(int H = 480; H <= 480; H += 240) /* full screen; the split painter is section D */
	for(unsigned owner = 0; owner < 2; owner++) {
		if(H == 480 && owner == 1)
			continue; /* player 2 only ever has a split pane */
		bool full = H >= 480;
		gstate.config_creative = creative != 0;
		struct screen_ingame_hud_layout L;
		screen_ingame_hud_layout(640, H, &L);
		/* The row a MENU draws: hearts + armour, 9 units, 10 above the bar
		 * (363..380 of 480, 131..148 of a pane). L.hearts also covers the
		 * air row above it, which a menu never draws (hud_survival_row.h). */
		struct rect hearts = {L.hearts.x, L.hearts.y + 9 * GFX_GUI_SCALE, L.hearts.width, 9 * GFX_GUI_SCALE};
		struct rect hotbar = {L.hotbar.x, L.hotbar.y, L.hotbar.width, L.hotbar.height};
		struct rect strip = {L.row.x, L.row.y, L.row.width, L.row.height};
		struct rect bar_body = {(640 - 182 * GFX_GUI_SCALE) / 2, L.hotbar.y + GFX_GUI_SCALE, 182 * GFX_GUI_SCALE, 22 * GFX_GUI_SCALE};
		struct container_compact v;
		struct window_container wc;
		open_dispenser(&v, &wc, 640, H, 6);
		v.menu.sort_owner = &gstate.players[owner];
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t k = 0; k < DISPENSER_SIZE; k++)
			inv->items[k] = (struct item_data) {.id = (uint16_t)(k < 36 ? 1 : 3), .count = (uint8_t)(k + 1)};
		for(size_t wire = 0; wire < DISPENSER_SIZE; wire += (wire == 0 || wire >= 35) ? 1 : 7) {
			focus_set(&v, wire);
			render(&v, &wc, owner);
			const char* tag = full ? "full" : owner ? "split P2" : "split P1";
			/* (1) every in-box descriptor: a slot drawn at exactly its hit
			 * bounds, its item inside it; live descriptors: no slot
			 * background, no item from the box */
			for(size_t k = 0; k < DISPENSER_SIZE; k++) {
				struct rect e = expected_slot(640, H, k);
				int backgrounds = count_quads(&texture_gui_crafting, e);
				if(k < 36) {
					CHECK(backgrounds == 1, "%s focus %u: wire %u has %d slot backgrounds at its hit bounds %d,%d %d", tag, (unsigned)wire, (unsigned)k, backgrounds, e.x, e.y, e.w);
					int inset = full ? 4 : 2, id = 0;
					CHECK(count_items_at(e.x + inset, e.y + inset, &id) == 1 && id == 1, "%s: wire %u's item is not drawn once inside its cell", tag, (unsigned)k);
				} else {
					CHECK(backgrounds == 0, "%s: the box draws a slot background on live hotbar cell %u", tag, (unsigned)k - 36);
					/* (3) the HUD draws the cell's item, from the OPEN
					 * window (id 3), exactly once, at the gameplay place */
					int id = 0, n = count_items_at(e.x + 4, e.y + 4, &id);
					CHECK(n == 1 && id == 3, "%s: live hotbar cell %u shows %d item(s), id %d (the open window holds id 3)", tag, (unsigned)k - 36, n, id);
				}
			}
			CHECK(nitems == 45, "%s focus %u: %d items drawn for 45 stacks", tag, (unsigned)wire, nitems);
			/* (2) the HUD band: only the HUD's own art is on it */
			CHECK(count_quads(&texture_gui_widgets, bar_body) == 1, "%s: the live hotbar body is drawn %d times at the gameplay place", tag, count_quads(&texture_gui_widgets, bar_body));
			int heart_quads = 0, selectors = 0;
			struct rect selector = {0, 0, 0, 0};
			for(int q = 0; q < nquads; q++) {
				struct rect r = {quads[q].x, quads[q].y, quads[q].w, quads[q].h};
				bool backdrop = !quads[q].textured && r.x <= 0 && r.y <= 0 && r.w >= 640 && r.h >= H;
				bool hud_art = quads[q].textured && (quads[q].tex == &texture_gui_widgets || quads[q].tex == &texture_icons);
				heart_quads += quads[q].textured && quads[q].tex == &texture_icons && overlap(r, hearts);
				if(quads[q].textured && quads[q].tex == &texture_gui_widgets && r.w != bar_body.w) {
					selectors++;
					selector = r;
				}
				if(backdrop || hud_art)
					continue;
				CHECK(!overlap(r, hearts), "%s focus %u: a box quad %d,%d %dx%d covers the hearts row", tag, (unsigned)wire, r.x, r.y, r.w, r.h);
				CHECK(!overlap(r, hotbar), "%s focus %u: a box quad %d,%d %dx%d covers the hotbar", tag, (unsigned)wire, r.x, r.y, r.w, r.h);
				/* everything of the box is in the pane and TV-safe: side
				 * margin, rows 24.. (full screen AND every split pane: the
				 * pane keeps its outer margin), above the hearts or inside
				 * the hint strip */
				bool in_strip = r.y >= strip.y && r.y + r.h <= strip.y + strip.h;
				CHECK(r.x >= 32 && r.x + r.w <= 608 && r.y >= MENU_SAFE_OUTER_Y && (in_strip || r.y + r.h <= hearts.y),
					  "%s focus %u: quad %d,%d %dx%d leaves the safe box area", tag, (unsigned)wire, r.x, r.y, r.w, r.h);
			}
			/* SPLITMENU-HUD-2 (maintainer 2026-11-20 late, "in split they should
			 * only hide in menus"; Fable red team B1): a split container keeps
			 * its live hotbar row but draws no hearts; full screen keeps them. */
			CHECK((creative || !full) ? heart_quads == 0 : heart_quads >= 10, "%s creative %d: %d heart quads", tag, creative, heart_quads);
			/* (4) ONE highlight. On a live cell it is the hotbar's own
			 * 48 px selector on that cell; in the box it surrounds the
			 * focused slot; the held-slot frame is not drawn. */
			struct rect e = expected_slot(640, H, wire);
			CHECK(selectors == 1, "%s focus %u: %d highlight frames drawn", tag, (unsigned)wire, selectors);
			if(wire >= 36)
				CHECK(selector.x == e.x - 4 && selector.y == e.y - 4 && selector.w == 48 && selector.h == 48, "%s: live cell %u highlight at %d,%d %dx%d", tag, (unsigned)wire - 36, selector.x, selector.y, selector.w, selector.h);
			else
				CHECK(selector.x < e.x && selector.y < e.y && selector.x + selector.w > e.x + e.w && selector.y + selector.h > e.y + e.h
					  && selector.x + selector.w / 2 >= e.x + e.w / 2 - 1 && selector.x + selector.w / 2 <= e.x + e.w / 2 + 1 && !overlap(selector, hotbar),
					  "%s: wire %u highlight at %d,%d %dx%d does not frame its cell", tag, (unsigned)wire, selector.x, selector.y, selector.w, selector.h);
		}
		/* (5) a held stack on the live hotbar: the cursor stack sits in the
		 * focused live cell and that cell's own item is hidden */
		inv->picked_item = (struct item_data) {.id = 4, .count = 2};
		focus_set(&v, 36 + 2);
		render(&v, &wc, owner);
		struct rect e = expected_slot(640, H, 36 + 2);
		int id = 0, n = count_items_at(e.x + 4, e.y + 4, &id);
		CHECK(n == 1 && id == 4, "%d owner %u: the held stack over live cell 2 draws %d item(s), id %d", H, owner, n, id);
		windowc_destroy(&wc);
	}
	gstate.config_creative = false;
	for(unsigned owner = 0; owner < 2; owner++) {
		gstate.players[owner].local_player = NULL;
		gstate.players[owner].windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&inv_window[owner]);
	}
	printf("  R render: slot draw bounds == hit bounds, the box never touches hearts or hotbar, the HUD draws the 9 hotbar cells from the open window, one highlight (full, split P1, split P2, survival + creative)\n");
}

#ifndef UI02_BASE_PROBE
/* ==== T: tabs ============================================================= */
static void test_tabs(void) {
	section = "T";
	/* one press, one tab; wraps; both or neither = stay; one page = stay */
	CHECK(menu_tab_step(0, 3, false, true) == 1 && menu_tab_step(2, 3, false, true) == 0, "+ does not step one tab");
	CHECK(menu_tab_step(0, 3, true, false) == 2 && menu_tab_step(1, 3, true, false) == 0, "- does not step one tab");
	CHECK(menu_tab_step(1, 3, true, true) == 1 && menu_tab_step(1, 3, false, false) == 1, "both / neither moved");
	CHECK(menu_tab_step(0, 1, false, true) == 0 && menu_tab_step(0, 1, true, false) == 0 && menu_tab_step(0, 0, false, true) == 0, "a one-page screen moved");
	CHECK(menu_tab_step(7, 2, false, true) == 0, "an out-of-range tab was not clamped");
	/* the three labelled front-end tabs (Load / Create / Join, 152 wide,
	 * 4 apart: screen_multiplayer_setup.c) and two unequal container tabs */
	struct menu_tab_strip s;
	int equal[3] = {152, 152, 152};
	menu_tab_strip_layout((struct menu_rect) {88, 50, 464, 46}, equal, 3, 2, 4, 0, &s);
	CHECK(s.count == 3 && s.active == 2 && s.fits && !s.arrows && s.dot_count == 0, "front-end strip: count %d active %d fits %d", s.count, s.active, s.fits);
	for(int k = 0; k < 3; k++)
		CHECK(s.tabs[k].x == 88 + k * 156 && s.tabs[k].y == 50 && s.tabs[k].w == 152 && s.tabs[k].h == 46, "front-end tab %d at %d,%d %dx%d", k, s.tabs[k].x, s.tabs[k].y, s.tabs[k].w, s.tabs[k].h);
	CHECK(menu_tab_strip_hit(&s, 88, 50) == 0 && menu_tab_strip_hit(&s, 88 + 156 + 151, 95) == 1 && menu_tab_strip_hit(&s, 88 + 153, 60) == MENU_TAB_HIT_NONE && menu_tab_strip_hit(&s, 400, 96) == MENU_TAB_HIT_NONE, "front-end tab hit != drawn rect");
	int two[2] = {114, 28};
	struct menu_rect box = {135, 24, 370, 28};
	menu_tab_strip_layout(box, two, 2, 0, 2, MENU_TAB_ARROWS | MENU_TAB_DOTS, &s);
	CHECK(s.count == 2 && s.arrows && s.dot_count == 2 && s.fits, "2-page strip: arrows %d dots %d fits %d", s.arrows, s.dot_count, s.fits);
	CHECK(s.prev.x == box.x && s.prev.w > 0 && s.next.x + s.next.w == box.x + box.w, "arrows are not at the strip's two ends");
	CHECK(s.tabs[0].x >= s.prev.x + s.prev.w && s.tabs[1].x == s.tabs[0].x + 114 + 2 && s.tabs[1].x + s.tabs[1].w <= s.next.x, "tabs are not between the arrows");
	for(int k = 0; k < s.dot_count; k++) {
		struct menu_rect d = s.dots[k];
		CHECK(d.x >= s.tabs[1].x + s.tabs[1].w && d.x + d.w <= s.next.x && d.y >= box.y && d.y + d.h <= box.y + box.h, "page dot %d outside the strip", k);
	}
	CHECK(menu_tab_strip_hit(&s, s.prev.x + 1, s.prev.y + 1) == MENU_TAB_HIT_PREV && menu_tab_strip_hit(&s, s.next.x + 1, s.next.y + 1) == MENU_TAB_HIT_NEXT && menu_tab_strip_hit(&s, s.tabs[1].x, s.tabs[1].y) == 1, "arrow / tab hit != drawn rect");
	CHECK(menu_tab_strip_hit(&s, s.dots[0].x, s.dots[0].y) == MENU_TAB_HIT_NONE, "a page dot is a hit target");
	/* one page: no arrows, no dots, even when asked for */
	menu_tab_strip_layout(box, two, 1, 0, 2, MENU_TAB_ARROWS | MENU_TAB_DOTS, &s);
	CHECK(s.count == 1 && !s.arrows && s.dot_count == 0 && s.prev.w == 0 && s.next.w == 0, "a one-page strip has arrows or dots");
	CHECK(menu_tab_strip_hit(&s, box.x + 1, box.y + 1) != MENU_TAB_HIT_PREV, "a one-page strip has an arrow hit");
	/* too many / too wide: reported, never laid outside the box */
	int wide[3] = {200, 200, 200};
	menu_tab_strip_layout(box, wide, 3, 1, 2, MENU_TAB_ARROWS, &s);
	CHECK(!s.fits, "an overflowing strip claims to fit");
	for(int k = 0; k < s.count; k++)
		CHECK(s.tabs[k].w == 0 || (s.tabs[k].x >= box.x && s.tabs[k].x + s.tabs[k].w <= box.x + box.w), "tab %d laid outside the box", k);
	/* Round 2 (Sol R-UI02a P2-4): the crafting table has NINE pages with a
	 * dot each (r13-table-wii-hb2.png). Nine are laid out, none dropped. */
	int nine[9];
	for(int k = 0; k < 9; k++)
		nine[k] = 28;
	struct menu_rect table = {44, 24, 460, 36};
	menu_tab_strip_layout(table, nine, 9, 8, 2, MENU_TAB_ARROWS | MENU_TAB_DOTS, &s);
	CHECK(s.count == 9 && s.dot_count == 9 && s.fits && s.active == 8, "9 pages: %d tabs, %d dots, fits %d, active %d", s.count, s.dot_count, s.fits, s.active);
	if(s.count == 9 && s.dot_count == 9) {
		for(int k = 0; k < 9; k++) {
			CHECK(s.tabs[k].w == 28 && s.tabs[k].x >= s.prev.x + s.prev.w && s.tabs[k].x + s.tabs[k].w <= s.dots[0].x, "9 pages: tab %d at %d w %d", k, s.tabs[k].x, s.tabs[k].w);
			CHECK(menu_tab_strip_hit(&s, s.tabs[k].x + 1, s.tabs[k].y + 1) == k, "9 pages: tab %d is not its own hit target", k);
			CHECK(s.dots[k].w == MENU_TAB_DOT && s.dots[k].x + s.dots[k].w <= s.next.x && (k == 0 || s.dots[k].x > s.dots[k - 1].x), "9 pages: dot %d at %d", k, s.dots[k].x);
		}
	}
	/* a window of 5 shown tabs out of 9 pages (as drawn): width 0 = this
	 * page's tab is not shown; that is not an overflow, and all 9 dots stay */
	int window[9] = {0, 0, 60, 60, 60, 60, 60, 0, 0};
	menu_tab_strip_layout(table, window, 9, 4, 2, MENU_TAB_ARROWS | MENU_TAB_DOTS, &s);
	CHECK(s.count == 9 && s.dot_count == 9 && s.fits, "5 of 9 shown: count %d dots %d fits %d", s.count, s.dot_count, s.fits);
	CHECK(s.tabs[0].w == 0 && s.tabs[8].w == 0 && s.tabs[2].w == 60 && s.tabs[2].x == s.prev.x + s.prev.w + 2 && s.tabs[6].x == s.tabs[2].x + 4 * 62, "5 of 9 shown: the shown tabs are not packed from the left arrow");
	/* beyond the maximum: refused whole (nothing laid, nothing hit), never
	 * silently cut to the first few */
	int many[32];
	for(int k = 0; k < 32; k++)
		many[k] = 10;
	CHECK(MENU_TAB_STRIP_MAX >= 9 && MENU_TAB_STRIP_MAX < 32, "the strip cannot hold the 9 crafting pages (max %d)", MENU_TAB_STRIP_MAX);
	menu_tab_strip_layout(table, many, MENU_TAB_STRIP_MAX + 1, 0, 2, MENU_TAB_ARROWS | MENU_TAB_DOTS, &s);
	CHECK(s.count == 0 && !s.fits && s.dot_count == 0 && !s.arrows && menu_tab_strip_hit(&s, table.x + 30, table.y + 2) == MENU_TAB_HIT_NONE,
		  "%d tabs were not refused: count %d fits %d", MENU_TAB_STRIP_MAX + 1, s.count, s.fits);
	printf("  T tabs: one tab per press, wrap, one page = none; strip layout serves the 3 front-end tabs and paged containers; arrows + dots only with > 1 page; hit == drawn\n");
}

/* ==== F: slot frame ======================================================= */
static void test_slot_frame(void) {
	section = "F";
	static const int extents[4] = {40, 30, 36, 32};
	for(int k = 0; k < 4; k++) {
		int s = extents[k];
		struct gutil_button_bounds b = gutil_slot_frame_bounds(100, 200, s);
		/* the pack's hotbar selector, 24/18 of the slot (48 px on a 36 px
		 * slot, as the locked pictures draw it), centred on the slot */
		CHECK(b.width == s * 48 / 36 && b.height == b.width, "extent %d frame %dx%d", s, b.width, b.height);
		CHECK(b.x == 100 - (b.width - s) / 2 && b.y == 200 - (b.height - s) / 2, "extent %d frame at %d,%d", s, b.x, b.y);
		nquads = 0;
		recording = true;
		gutil_slot_frame(100, 200, s);
		recording = false;
		CHECK(nquads == 1 && quads[0].tex == &texture_gui_widgets && quads[0].textured && quads[0].x == b.x && quads[0].y == b.y && quads[0].w == b.width && quads[0].h == b.height, "extent %d: the frame is not one selector quad at its bounds", s);
	}
	/* the live hotbar cell's highlight IS the gameplay selector: 48 px */
	for(int H = 240; H <= 480; H += 240)
		for(int k = 0; k < 9; k++) {
			struct gutil_button_bounds cell = container_live_hotbar_cell(640, H, k);
			struct rect h = hud_cell(640, H, k);
			CHECK(cell.x == h.x && cell.y == h.y && cell.width == 40 && cell.height == 40, "live cell %d at %d,%d", k, cell.x, cell.y);
		}
	/* Lead note (Sol, cards 13-16): the live cells carry the ACTIVE window's
	 * own hotbar wire ids -- inventory 36, workbench 37, furnace 30,
	 * dispenser 36, chest 54, large chest 81 -- and a click sends that id. */
	static const struct { enum window_type type; size_t slots, base; } windows[6] = {
		{WINDOW_TYPE_INVENTORY, 45, 36}, {WINDOW_TYPE_WORKBENCH, 46, 37},
		{WINDOW_TYPE_FURNACE, 39, 30}, {WINDOW_TYPE_DISPENSER, 45, 36},
		{WINDOW_TYPE_CHEST, 63, 54}, {WINDOW_TYPE_CHEST, 90, 81}};
	for(int w = 0; w < 6; w++)
		for(int H = 240; H <= 480; H += 240) {
			struct window_container wc;
			assert(windowc_create(&wc, windows[w].type, windows[w].slots));
			CHECK(windows[w].base == windows[w].slots - 9, "window %d: hotbar base %u is not its last 9 slots", w, (unsigned)windows[w].base);
			/* a fixture menu: one box row of 9 (the window's last main row)
			 * over the live row -- what cards 13-15 will declare */
			struct container_slot slots[18];
			struct container_menu menu = {.slot_extent = 30, .live_first = 9, .live_count = 9};
			for(int k = 0; k < 9; k++)
				slots[k] = (struct container_slot) {100 + k * 30, 60, windows[w].base - 9 + (size_t)k, 0};
			container_live_hotbar_slots(slots + 9, 640, H, windows[w].base);
			for(int k = 0; k < 9; k++) {
				struct rect h = hud_cell(640, H, k);
				CHECK(slots[9 + k].slot == windows[w].base + (size_t)k && slots[9 + k].x == h.x && slots[9 + k].y == h.y && container_slot_extent(&menu, &slots[9 + k]) == 40,
					  "window %d live cell %d: wire %u at %d,%d", w, k, (unsigned)slots[9 + k].slot, slots[9 + k].x, slots[9 + k].y);
				CHECK(container_menu_live_index(&menu, 9 + (size_t)k) == k && container_menu_live_index(&menu, (size_t)k) == -1, "window %d: live index of %d", w, k);
				/* Down from box column k = live cell k; Up = back */
				CHECK(container_menu_live_step(&menu, slots, 18, (size_t)k, 1) == 9 + (size_t)k, "window %d: down from column %d", w, k);
				CHECK(container_menu_live_step(&menu, slots, 18, 9 + (size_t)k, -1) == (size_t)k, "window %d: up from live %d", w, k);
				/* D-pad focus + A and the pointer both send the window's id */
				for(int mode = 0; mode < 2; mode++) {
					windowc_get_latest(&wc)->items[windows[w].base + (size_t)k] = (struct item_data) {.id = 1, .count = 3};
					windowc_get_latest(&wc)->picked_item = (struct item_data) {0};
					struct capture c = {0};
					struct container_input in = {0};
					menu.selected = mode ? 0 : 9 + (size_t)k;
					menu.selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
					menu.focus = (struct gutil_menu_focus) {.initialized = mode == 0};
					if(mode) {
						in.pointer_valid = true;
						in.pointer_x = h.x + 20.0F;
						in.pointer_y = h.y + 20.0F;
					}
					/* one frame without the press: the pointer rests on the
					 * cell, or has been off screen for a full frame */
					container_menu_step(&menu, slots, 18, 0, 0, &wc, 9, &in, .016F, capture_send, &c);
					in.pick = true;
					container_menu_step(&menu, slots, 18, 0, 0, &wc, 9, &in, .016F, capture_send, &c);
					CHECK(c.clicks == 1 && c.last.payload.window_click.slot == windows[w].base + (size_t)k && c.last.payload.window_click.window == 9,
						  "window %d (%u slots) %s on live cell %d sent slot %u, want %u", w, (unsigned)windows[w].slots, mode ? "pointer" : "D-pad", k, (unsigned)c.last.payload.window_click.slot, (unsigned)(windows[w].base + (size_t)k));
					windowc_discard_pending_actions(&wc);
				}
			}
			windowc_destroy(&wc);
		}
	printf("  F slot frame: the pack selector centred on the slot (48 px on 36); live cells = HUD cells; the live row carries the ACTIVE window's hotbar ids (inventory 36, workbench 37, furnace 30, dispenser 36, chest 54 / 81)\n");
}

/* ==== H: the locked container hint row ==================================== */
static const char* cell_label(const struct gutil_hint_row* row, int k) {
	return row->cells[k].label ? row->cells[k].label : "";
}
static void test_hint_row(void) {
	section = "H";
	for(int fam = 0; fam < 3; fam++)
	for(int H = 240; H <= 480; H += 240)
	for(int held = 0; held < 2; held++) {
		bool full = H >= 480;
		struct screen_ingame_hud_layout L;
		screen_ingame_hud_layout(640, H, &L);
		struct gutil_hint_row row;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		int n = container_row_layout_locked(CONTAINER_ROW_MACHINE, held, false, &frames[fam ? 1 : 0], 0, 0, 640, H, &row, actions);
		(void)fam;
		CHECK(n > 0 && n <= (full ? GUTIL_HINT_CAP_FULL : GUTIL_HINT_CAP_SPLIT), "%d held %d: %d cells", H, held, n);
		/* in the gameplay hint strip: rows 428..455 full, 196..223 in a pane */
		CHECK(row.strip.y == L.row.y && row.strip.height == L.row.height && row.strip.x >= L.row.x && row.strip.x + row.strip.width <= L.row.x + L.row.width, "%d: strip %d,%d %dx%d is not in the HUD strip", H, row.strip.x, row.strip.y, row.strip.width, row.strip.height);
		CHECK(row.strip.y >= L.hotbar.y + L.hotbar.height - 1, "%d: the strip touches the hotbar", H);
		/* Move first (a legend), Close last (always) */
		CHECK(n >= 2 && !strcmp(cell_label(&row, 0), "Move") && row.cells[0].legend, "%d: the first cell is \"%s\"", H, cell_label(&row, 0));
		CHECK(n >= 2 && !strcmp(cell_label(&row, n - 1), "Close") && !row.cells[n - 1].legend, "%d: the last cell is \"%s\"", H, cell_label(&row, n - 1));
		const char* want_full[2][5] = {{"Move", "Pick", "Split", "Quick move", "Close"}, {"Move", "Place", "One", "Drop", "Close"}};
		const char* want_split[2][4] = {{"Move", "Pick", "Quick move", "Close"}, {"Move", "Place", "Drop", "Close"}};
		for(int k = 0; k < n; k++)
			CHECK(!strcmp(cell_label(&row, k), full ? want_full[held][k] : want_split[held][k]), "%d held %d: cell %d is \"%s\"", H, held, k, cell_label(&row, k));
		/* the legend is never a pointer target; a real cell is exactly its
		 * own action, and a hint cell is never a slot click (round 2) */
		enum container_row_action hit_actions[CONTAINER_ROW_LOCKED_ITEMS];
		CHECK(container_row_hit_locked(CONTAINER_ROW_MACHINE, held, false, &frames[0], 0, 0, 640, H, row.cells[0].rect.x + 2.0F, row.cells[0].rect.y + 2.0F, hit_actions) == -1, "%d: the Move legend is a pointer target", H);
		for(int k = 1; k < n; k++) {
			int item = container_row_hit_locked(CONTAINER_ROW_MACHINE, held, false, &frames[0], 0, 0, 640, H, row.cells[k].rect.x + 2.0F, row.cells[k].rect.y + 2.0F, hit_actions);
			CHECK(item == row.cells[k].item && hit_actions[item] == actions[item], "%d held %d: cell %d \"%s\" hit-tests as item %d", H, held, k, cell_label(&row, k), item);
			if(item < 0)
				continue;
			struct container_input in = {.pick = true, .pointer_valid = true,
				.pointer_x = row.cells[k].rect.x + 2.0F, .pointer_y = row.cells[k].rect.y + 2.0F};
			container_row_apply_locked(hit_actions[item], &in);
			CHECK(!in.pick && !in.split && !in.quick_move && !in.pointer_valid, "%d: a press on \"%s\" is still a slot click", H, cell_label(&row, k));
			CHECK(in.close == (hit_actions[item] == CONTAINER_ROW_CLOSE) && in.drop == (hit_actions[item] == CONTAINER_ROW_DROP) && !in.page && !in.previous, "%d: a press on \"%s\" is not exactly its own action", H, cell_label(&row, k));
		}
	}
	/* the dispenser's step and painter use this same row: a pointer press on
	 * its Close cell closes, on its Move legend does nothing */
	for(int H = 240; H <= 480; H += 240) {
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		open_dispenser(&v, &wc, 640, H, 0);
		windowc_get_latest(&wc)->items[36] = (struct item_data) {.id = 1, .count = 2};
		struct gutil_hint_row row;
		enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
		int n = H >= 480 ? container_row_layout_locked(CONTAINER_ROW_MACHINE, false, false, &frames[0], 0, 0, 640, H, &row, actions)
			: container_row_layout_band(CONTAINER_ROW_MACHINE, false, false, NULL, &frames[0], r21_band(640, CONTAINER_COMPACT_PANE_LOWER), true, &row, actions);
		assert(n >= 2);
		v.menu.focus = (struct gutil_menu_focus) {0};
		struct container_input in = {.pointer_valid = true, .pointer_x = row.cells[0].rect.x + 2.0F, .pointer_y = row.cells[0].rect.y + 2.0F};
		container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
		in.pick = true;
		bool closed = container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
		CHECK(!closed && !c.closes && !c.drops, "%d: a press on the Move legend closed or dropped", H);
		windowc_discard_pending_actions(&wc);
		/* round 2: the pointer rests on Close for a frame, then the press */
		in = (struct container_input) {.pointer_valid = true, .pointer_x = row.cells[n - 1].rect.x + 2.0F, .pointer_y = row.cells[n - 1].rect.y + 2.0F};
		c = (struct capture) {0};
		closed = container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
		in.pick = true;
		closed = closed || container_compact_step(&v, &wc, 7, &in, .016F, capture_send, &c);
		CHECK(closed && c.closes == 1 && !c.clicks, "%d: a pointer press on the drawn Close cell did not close (closes %u, clicks %u)", H, c.closes, c.clicks);
		windowc_destroy(&wc);
		/* the painter draws that row: glyph quads only inside the strip */
		open_dispenser(&v, &wc, 640, H, 0);
		render(&v, &wc, 0);
		struct screen_ingame_hud_layout L;
		screen_ingame_hud_layout(640, H, &L);
		/* nothing of the menu is drawn between the hotbar and the strip, or
		 * under the strip: the row is painted inside the strip only */
		for(int q = 0; q < nquads; q++) {
			bool hud = quads[q].textured && (quads[q].tex == &texture_gui_widgets || quads[q].tex == &texture_icons);
			bool backdrop = !quads[q].textured && quads[q].w >= 640;
			/* split (r21): no HUD hotbar; everything above the hint band is the boxes */
			if(hud || backdrop || quads[q].y + quads[q].h <= (H >= 480 ? L.hotbar.y : row.strip.y))
				continue;
			/* rows only: this headless run loads no font, so label quads
			 * have no real widths to hold against the strip's x extent */
			CHECK(quads[q].y >= row.strip.y && quads[q].y + quads[q].h <= row.strip.y + row.strip.height,
				  "%d: quad %d,%d %dx%d under the hotbar is outside the locked row's strip", H, quads[q].x, quads[q].y, quads[q].w, quads[q].h);
		}
		windowc_destroy(&wc);
	}
	printf("  H hint row: Move legend first (never an action), Close last, 5 full / 4 split, inside the gameplay strip; the dispenser's pointer and painter use it\n");
}
/* ==== X: the pointer rule (round 2, Sol R-UI02a P1-1) ===================== */
static struct container_input ptr_at(float x, float y) {
	return (struct container_input) {.pointer_valid = true, .pointer_x = x,
		.pointer_y = y};
}
static struct container_input press(struct container_input in, int button) {
	in.pick = button == 0;
	in.split = button == 1;
	in.quick_move = button == 2;
	return in;
}
static bool step_in(struct container_compact* v, struct window_container* wc,
					struct capture* c, struct container_input in) {
	return container_compact_step(v, wc, 7, &in, .016F, capture_send, c);
}
static void fill_all(struct window_container* wc) {
	struct inventory* inv = windowc_get_latest(wc);
	for(size_t k = 0; k < DISPENSER_SIZE; k++)
		inv->items[k] = (struct item_data) {.id = 1, .count = (uint8_t)(k + 1)};
	inv->picked_item = (struct item_data) {0};
}
struct spot {
	const char* name;
	float x, y;
	bool close;
};
/* The places a press must never turn into a slot click: every cell of the
 * drawn hint row (Move legend, Pick, Split, Quick move, Close), the dimmed
 * world beside the boxes and the box itself beside the 3x3. */
static int spots_for(int H, struct spot out[10]) {
	struct gutil_hint_row row;
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
	int n = H >= 480 ? container_row_layout_locked(CONTAINER_ROW_MACHINE, false, false,
		&frames[0], 0, 0, 640, H, &row, actions)
		: container_row_layout_band(CONTAINER_ROW_MACHINE, false, false, NULL, &frames[0],
			r21_band(640, CONTAINER_COMPACT_PANE_LOWER), true, &row, actions);
	int count = 0;
	assert(n >= 2 && n <= 8);
	for(int k = 0; k < n; k++)
		out[count++] = (struct spot) {row.cells[k].label,
			row.cells[k].rect.x + 2.0F, row.cells[k].rect.y + 2.0F,
			!strcmp(row.cells[k].label, "Close")};
	out[count++] = (struct spot) {"the dimmed world", 60.0F, H >= 480 ? 200.0F : 70.0F, false};
	struct rect m = expected_slot(640, H, 0);
	out[count++] = (struct spot) {"the box beside the 3x3", m.x - 6.0F, m.y + 3.0F, false};
	for(int k = 0; k < count; k++)
		assert(wire_at(640, H, out[k].x, out[k].y) == (size_t)-1);
	return count;
}
static void test_pointer_rule(void) {
	section = "X";
	static const char* const button_name[3] = {"A", "B", "quick move"};
	for(int H = 240; H <= 480; H += 240) {
		const char* tag = H >= 480 ? "full" : "split";
		struct spot spots[10];
		int nspots = spots_for(H, spots);
		struct rect e10 = expected_slot(640, H, 10), e20 = expected_slot(640, H, 20);
		float x10 = e10.x + e10.w * .5F, y10 = e10.y + e10.h * .5F;
		float x20 = e20.x + e20.w * .5F, y20 = e20.y + e20.h * .5F;
		for(int t = 0; t < nspots; t++)
		for(int button = 0; button < 3; button++) {
			struct container_compact v;
			struct window_container wc;
			struct capture c = {0};
			struct container_input rest = ptr_at(spots[t].x, spots[t].y);
			/* (1) Sol's sequence: D-pad onto an occupied hotbar slot, the
			 * pointer drops out for one frame and comes back over the spot
			 * on the frame of the press */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			focus_set(&v, 36 + 3);
			struct container_input in = ptr_at(60.0F, H >= 480 ? 200.0F : 70.0F);
			in.right = true;
			step_in(&v, &wc, &c, in);
			in.right = false;
			step_in(&v, &wc, &c, in);
			CHECK(focus_wire(&v) == 36 + 4, "%s: the D-pad did not reach live slot 4", tag);
			step_in(&v, &wc, &c, (struct container_input) {0});
			bool closed = step_in(&v, &wc, &c, press(rest, button));
			CHECK(c.clicks == 0 && c.drops == 0, "%s (1) pointer back over %s + %s on the same frame sent %u slot click(s) for slot %u",
				  tag, spots[t].name, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot);
			CHECK(!closed && c.closes == 0, "%s (1) pointer back over %s + %s on the same frame closed", tag, spots[t].name, button_name[button]);
			/* rested there for a full frame, then a fresh press: Close
			 * closes (A only); nothing else there ever clicks a slot */
			step_in(&v, &wc, &c, rest);
			closed = step_in(&v, &wc, &c, press(rest, button));
			CHECK(c.clicks == 0 && c.drops == 0, "%s (1) a settled %s on %s sent %u slot click(s)", tag, button_name[button], spots[t].name, c.clicks);
			CHECK(closed == (spots[t].close && button == 0) && c.closes == (unsigned)(spots[t].close && button == 0),
				  "%s (1) a settled %s on %s: closes %u", tag, button_name[button], spots[t].name, c.closes);
			windowc_destroy(&wc);

			/* (2) no drop-out at all: the pointer rests on the spot while
			 * the D-pad moves the highlight, then the press */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			c = (struct capture) {0};
			focus_set(&v, 36 + 3);
			step_in(&v, &wc, &c, rest);
			in = rest;
			in.right = true;
			step_in(&v, &wc, &c, in);
			step_in(&v, &wc, &c, rest);
			CHECK(focus_wire(&v) == 36 + 4, "%s (2): the D-pad did not reach live slot 4", tag);
			closed = step_in(&v, &wc, &c, press(rest, button));
			CHECK(c.clicks == 0 && c.drops == 0, "%s (2) D-pad highlight + %s with the pointer resting on %s sent %u slot click(s) for slot %u",
				  tag, button_name[button], spots[t].name, c.clicks, (unsigned)c.last.payload.window_click.slot);
			CHECK(closed == (spots[t].close && button == 0), "%s (2) %s on %s: closed %d", tag, button_name[button], spots[t].name, closed);
			windowc_destroy(&wc);
		}
		for(int button = 0; button < 3; button++) {
			struct container_compact v;
			struct window_container wc;
			struct capture c = {0};
			/* (3) the frame the pointer is LOST ignores the press, even with
			 * the pointer settled on a slot the frame before */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			focus_set(&v, 36);
			step_in(&v, &wc, &c, ptr_at(x10, y10));
			step_in(&v, &wc, &c, ptr_at(x10 + 9.0F, y10));
			step_in(&v, &wc, &c, press((struct container_input) {0}, button));
			CHECK(c.clicks == 0, "%s (3) %s on the frame the pointer was lost sent %u click(s) for slot %u", tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot);
			/* pointer off screen: the D-pad and the button work as before */
			press_dir(&v, &wc, 2);
			size_t walked = focus_wire(&v);
			step_in(&v, &wc, &c, press((struct container_input) {0}, button));
			CHECK(c.clicks == 1 && c.last.payload.window_click.slot == walked, "%s (3) pointer off screen: D-pad + %s sent %u click(s), slot %u (highlight %u)",
				  tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot, (unsigned)walked);
			windowc_destroy(&wc);

			/* (4) the frame the pointer COMES BACK ignores the press, even
			 * over a slot; one rested frame later the fresh press acts on
			 * exactly that slot */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			c = (struct capture) {0};
			focus_set(&v, 36);
			step_in(&v, &wc, &c, (struct container_input) {0});
			step_in(&v, &wc, &c, press(ptr_at(x10, y10), button));
			CHECK(c.clicks == 0, "%s (4) %s on the frame the pointer came back over a slot sent %u click(s)", tag, button_name[button], c.clicks);
			step_in(&v, &wc, &c, ptr_at(x10, y10));
			step_in(&v, &wc, &c, press(ptr_at(x10, y10), button));
			CHECK(c.clicks == 1 && c.last.payload.window_click.slot == 10, "%s (4) settled on wire 10 + %s: %u click(s), slot %u", tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot);
			windowc_destroy(&wc);

			/* (5) arriving on another slot on the press frame is not settled */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			c = (struct capture) {0};
			step_in(&v, &wc, &c, ptr_at(x10, y10));
			step_in(&v, &wc, &c, ptr_at(x10, y10));
			step_in(&v, &wc, &c, press(ptr_at(x20, y20), button));
			CHECK(c.clicks == 0, "%s (5) %s on the frame the pointer reached another slot sent %u click(s) for slot %u", tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot);
			step_in(&v, &wc, &c, ptr_at(x20, y20));
			step_in(&v, &wc, &c, press(ptr_at(x20, y20), button));
			CHECK(c.clicks == 1 && c.last.payload.window_click.slot == 20, "%s (5) settled on wire 20 + %s: %u click(s), slot %u", tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot);
			windowc_destroy(&wc);

			/* (6) the D-pad moved the highlight elsewhere while the pointer
			 * rests on a slot: the press acts on the slot under the pointer
			 * (and the highlight goes there), never on the other one */
			open_dispenser(&v, &wc, 640, H, 0);
			fill_all(&wc);
			c = (struct capture) {0};
			focus_set(&v, 20);
			struct container_input in = ptr_at(x10, y10);
			step_in(&v, &wc, &c, in);
			in.right = true;
			step_in(&v, &wc, &c, in);
			in.right = false;
			step_in(&v, &wc, &c, in);
			CHECK(focus_wire(&v) == 21, "%s (6): the D-pad did not move the highlight (%u)", tag, (unsigned)focus_wire(&v));
			step_in(&v, &wc, &c, press(in, button));
			CHECK(c.clicks == 1 && c.last.payload.window_click.slot == 10 && focus_wire(&v) == 10,
				  "%s (6) %s with the pointer resting on wire 10 and the highlight on 21: %u click(s), slot %u, highlight %u",
				  tag, button_name[button], c.clicks, (unsigned)c.last.payload.window_click.slot, (unsigned)focus_wire(&v));
			windowc_destroy(&wc);
		}
	}
	printf("  X pointer rule: back/lost-frame presses ignored; hint cells, Move, empty areas never click a slot (A, B, quick move); a settled press acts on the slot under the pointer; Close needs a settled A (full + split)\n");
}

/* ==== L: pointer entry forgets the return row (round 2, P2-2) ============= */
static void test_pointer_return(void) {
	section = "L";
	for(int H = 240; H <= 480; H += 240) {
		bool full = H >= 480;
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		open_dispenser(&v, &wc, 640, H, 0);
		/* come down from a box row that is NOT the bag's bottom row where
		 * the layout allows it (split: the machine's bottom row) */
		size_t from = full ? 9 + 18 + 1 : 6 + 1;
		focus_set(&v, from);
		press_dir(&v, &wc, 1);
		CHECK(focus_wire(&v) == 36 + 1 && v.menu.live_return, "%d: down from wire %u -> %u", H, (unsigned)from, (unsigned)focus_wire(&v));
		/* the pointer picks live cell 7 (it has to move to take the highlight) */
		struct rect e = expected_slot(640, H, 36 + 7);
		step_in(&v, &wc, &c, ptr_at(e.x + 6.0F, e.y + 20.0F));
		step_in(&v, &wc, &c, ptr_at(e.x + 26.0F, e.y + 20.0F));
		CHECK(focus_wire(&v) == 36 + 7 && v.menu.pointer_on_slot, "%d: the pointer did not take live cell 7 (%u)", H, (unsigned)focus_wire(&v));
		CHECK(v.menu.live_return == 0, "%d: a pointer-chosen hotbar cell kept the D-pad's return row", H);
		step_in(&v, &wc, &c, (struct container_input) {0});
		press_dir(&v, &wc, -1);
		CHECK(focus_wire(&v) == 9 + 18 + 7, "%d: Up from pointer-chosen live cell 7 -> wire %u, not the bag slot above it (34)", H, (unsigned)focus_wire(&v));
		CHECK(!c.clicks && !c.closes && !c.drops, "%d: hovering sent an RPC", H);
		windowc_destroy(&wc);
	}
	printf("  L pointer entry: a pointer-chosen hotbar cell forgets the return row; Up goes to the bag slot above it (full + split)\n");
}

/* ==== S: split panes keep the outer margin (round 2, P2-3) ================ */
static void test_split_safe(void) {
	section = "S";
	struct menu_rect safe = menu_safe_local(MENU_PANE_TOP, 640, 240);
	CHECK(safe.y == 24 && safe.x == 32 && safe.w == 576, "card 01's upper-pane safe rectangle moved (%d,%d %d)", safe.x, safe.y, safe.w);
	/* r21: owner 1 (P1) has the UPPER pane (first safe row b = 24), owner 2
	 * the LOWER one (b = 12); a box may use rows b .. b+171 */
	for(unsigned owner = 0; owner < 2; owner++) {
		struct container_compact v;
		struct window_container wc;
		unsigned pane = owner ? CONTAINER_COMPACT_PANE_LOWER : CONTAINER_COMPACT_PANE_UPPER;
		int b = pane_b(pane), hearts_y = b + 172;
		safe.y = b;
		assert(windowc_create(&wc, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE));
		assert(container_compact_open_pane(&v, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE, 0, 640, 240, pane));
		v.menu.sort_owner = &gstate.players[owner];
		struct gutil_button_bounds box[2], notice;
		int boxes = container_compact_boxes(&v, box);
		CHECK(boxes == 2, "P%u: %d boxes", owner + 1, boxes);
		for(int k = 0; k < boxes; k++) {
			CHECK(box[k].y >= safe.y, "P%u box %d starts at pane row %d, above the outer margin (%d)", owner + 1, k, box[k].y, safe.y);
			CHECK(box[k].x >= safe.x && box[k].x + box[k].width <= safe.x + safe.w, "P%u box %d x %d..%d leaves the side margins", owner + 1, k, box[k].x, box[k].x + box[k].width);
			CHECK(box[k].y + box[k].height <= hearts_y, "P%u box %d ends at %d, on the hearts row (%d)", owner + 1, k, box[k].y + box[k].height, hearts_y);
		}
		CHECK(box[0].x + box[0].width <= box[1].x, "P%u: the two boxes overlap", owner + 1);
		for(size_t k = 0; k < v.count; k++) { /* the in-box hotbar row too */
			const struct gutil_button_bounds* home = &box[v.slots[k].slot < 9 ? 0 : 1];
			int e = container_slot_extent(&v.menu, &v.slots[k]);
			CHECK(v.slots[k].y >= home->y + 20 && v.slots[k].x >= home->x + 4 && v.slots[k].x + e <= home->x + home->width - 4
				  && v.slots[k].y + e <= home->y + home->height - 4, "P%u wire %u at %d,%d size %d is not inside its box under the title row", owner + 1, (unsigned)v.slots[k].slot, v.slots[k].x, v.slots[k].y, e);
			/* the highlight around a bottom-row cell stays off the hearts */
			struct gutil_button_bounds f = gutil_slot_frame_bounds(v.slots[k].x, v.slots[k].y, e);
			CHECK(f.y + f.height <= hearts_y, "P%u wire %u: the highlight reaches row %d, the hearts start at %d", owner + 1, (unsigned)v.slots[k].slot, f.y + f.height, hearts_y);
		}
		container_compact_notice_bounds(&v, &wc, 1000, &notice);
		CHECK(notice.width > 0 && notice.y >= safe.y && notice.x >= box[1].x && notice.x + notice.width <= box[1].x + box[1].width, "P%u: the controller notice %d,%d %dx%d leaves the bag box or the margin", owner + 1, notice.x, notice.y, notice.width, notice.height);
		for(size_t k = 0; k < v.count; k++)
			CHECK(notice.y + notice.height <= v.slots[k].y, "P%u: the controller notice covers wire %u", owner + 1, (unsigned)v.slots[k].slot);
		windowc_destroy(&wc);
	}
	/* a Q7 chest half + the bag + the live hotbar must fit one view */
	CHECK(sizeof(((struct container_compact*)0)->slots) / sizeof(struct container_slot) >= 27 + 27 + 9,
		  "a compact view holds %u descriptors; a chest half + bag + live hotbar needs 63",
		  (unsigned)(sizeof(((struct container_compact*)0)->slots) / sizeof(struct container_slot)));
	printf("  S split safe area: both panes' boxes, slots, highlight and notice inside rows b..b+171 and the side margins; 63 descriptors per view\n");
}

/* ==== D: the r21 split dispenser (idea 2) ================================= */
static int count_plain(struct rect r) {
	int n = 0;
	for(int k = 0; k < nquads; k++)
		n += !quads[k].textured && quads[k].x == r.x && quads[k].y == r.y && quads[k].w == r.w && quads[k].h == r.h;
	return n;
}
static void test_r21_dispenser(void) {
	section = "D";
	for(unsigned owner = 0; owner < 2; owner++) {
		assert(windowc_create(&inv_window[owner], WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		body[owner].health = MAX_PLAYER_HEALTH;
		gstate.players[owner].local_player = &body[owner];
		gstate.players[owner].windows[WINDOWC_INVENTORY] = &inv_window[owner];
	}
	for(int W = 640; W <= 802; W += 162)
	for(unsigned owner = 0; owner < 2; owner++) {
		unsigned pane = owner ? CONTAINER_COMPACT_PANE_LOWER : CONTAINER_COMPACT_PANE_UPPER;
		int ox = (W - 640) / 2, b = pane_b(pane);
		char tag[40];
		snprintf(tag, sizeof tag, "%d %s", W, owner ? "P2 lower" : "P1 upper");
		struct container_compact v;
		struct window_container wc;
		frame_w = W;
		assert(windowc_create(&wc, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE));
		assert(container_compact_open_pane(&v, WINDOW_TYPE_DISPENSER, DISPENSER_SIZE, 4, W, 240, pane));
		v.menu.sort_owner = &gstate.players[owner];
		CHECK(container_compact_pane_base(&v) == b && container_compact_split20(&v), "%s: pane base %d (want %d)", tag, container_compact_pane_base(&v), b);
		/* (1) boxes {108, b+7, 134, 158} and {248, b+7, 284, 158} */
		struct gutil_button_bounds box[2] = {{0}};
		int boxes = container_compact_boxes(&v, box);
		CHECK(boxes == 2 && box[0].x == ox + 108 && box[0].y == b + 7 && box[0].width == 134 && box[0].height == 158
			  && box[1].x == ox + 248 && box[1].y == b + 7 && box[1].width == 284 && box[1].height == 158,
			  "%s: %d boxes %d,%d %dx%d / %d,%d %dx%d, the picture has %d,%d 134x158 / %d,%d 284x158", tag, boxes,
			  box[0].x, box[0].y, box[0].width, box[0].height, box[1].x, box[1].y, box[1].width, box[1].height, ox + 108, b + 7, ox + 248, b + 7);
		/* (2) 45 descriptors at the picture's cells, Beta's wire ids, the
		 * hotbar row = the menu's live row (the last 9) */
		CHECK(v.count == DISPENSER_SIZE && v.menu.live_count == 9 && v.menu.live_first == 36 && focus_wire(&v) == 40,
			  "%s: %u descriptors, live %u from %u, opens on %u", tag, (unsigned)v.count, v.menu.live_count, (unsigned)v.menu.live_first, (unsigned)focus_wire(&v));
		for(size_t k = 0; k < v.count; k++) {
			size_t wire = v.slots[k].slot;
			struct rect e = r21_slot(W, wire, pane);
			int extent = container_slot_extent(&v.menu, &v.slots[k]);
			CHECK(wire == k && v.slots[k].x == e.x && v.slots[k].y == e.y && extent == e.w, "%s wire %u at %d,%d size %d, the picture has %d,%d size %d",
				  tag, (unsigned)wire, v.slots[k].x, v.slots[k].y, extent, e.x, e.y, e.w);
			CHECK((container_menu_live_index(&v.menu, k) >= 0) == (wire >= 36), "%s wire %u: live flag", tag, (unsigned)wire);
		}
		/* (3) the hint band and its words, every controller family */
		struct gutil_button_bounds band = container_compact_split20_band(&v), want = r21_band(W, pane);
		CHECK(band.x == want.x && band.y == want.y && band.width == 576 && band.height == 28, "%s: hint band %d,%d %dx%d, want %d,%d 576x28", tag, band.x, band.y, band.width, band.height, want.x, want.y);
		CHECK(container_compact_split20_name(&v).width == 0, "%s: a name strip (the dispenser's name is in the Inventory title row)", tag);
		for(int fam = 0; fam < 3; fam++) {
			struct input_player_frame f;
			make_frame(&f, fam);
			static const char* const words[4] = {"Move", "Pick", "Quick move", "Close"};
			struct gutil_hint_row row;
			enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS], got[CONTAINER_ROW_LOCKED_ITEMS];
			int n = container_row_layout_band(CONTAINER_ROW_MACHINE, false, false, NULL, &f, want, true, &row, actions);
			CHECK(n == 4 && row.glyph_y == b + 178 && row.fits && !row.labels_dropped, "%s family %d: %d hints, glyphs at row %d (want 4 at %d)", tag, fam, n, row.glyph_y, b + 178);
			for(int c = 0; c < n && c < 4; c++) {
				CHECK(!strcmp(row.cells[c].label, words[c]), "%s family %d: hint %d reads '%s', the picture has '%s'", tag, fam, c, row.cells[c].label, words[c]);
				int at = container_compact_control_at(&v, false, &f, row.cells[c].rect.x + 3.0F, row.cells[c].rect.y + 3.0F, got);
				CHECK(c == 0 ? at == CONTAINER_CONTROL_NONE : (at >= CONTAINER_COMPACT_CONTROL_ROW && at < CONTAINER_COMPACT_CONTROL_PREV && got[at] == actions[row.cells[c].item]),
					  "%s family %d: the pointer on '%s' is control %d", tag, fam, row.cells[c].label, at);
			}
		}
		/* (4) the painter */
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t k = 0; k < DISPENSER_SIZE; k++)
			inv->items[k] = (struct item_data) {.id = (uint16_t)(k < 36 ? 1 : 3), .count = (uint8_t)(k + 1)};
		static const size_t probes[3] = {4, 9 + 13, 36 + 3};
		for(int p = 0; p < 3; p++) {
			focus_set(&v, probes[p]);
			render(&v, &wc, owner);
			for(int n = 0; n < 2; n++)
				/* SPLITINV-MATCH: the box is Beta's container frame; its body is
				 * the outline quad over the full width, 6 rows in from top and
				 * bottom (GUTIL_CARD_FRAME_BODY), and nothing is painted over
				 * the whole bounds any more (the corners are notched) */
				CHECK(count_plain((struct rect) {box[n].x, box[n].y + GUTIL_CARD_FRAME_BODY, box[n].width, box[n].height - 2 * GUTIL_CARD_FRAME_BODY}) == 1
					  && count_plain((struct rect) {box[n].x, box[n].y, box[n].width, box[n].height}) == 0, "%s: box %d is not drawn at its bounds", tag, n);
			for(size_t k = 0; k < DISPENSER_SIZE; k++) {
				struct rect e = r21_slot(W, k, pane);
				int bg = count_quads(&texture_gui_crafting, e), id = 0, inset = e.w >= 36 ? (e.w - 32) / 2 : 2;
				CHECK(bg == 1, "%s: wire %u has %d slot backgrounds at %d,%d %d", tag, (unsigned)k, bg, e.x, e.y, e.w);
				CHECK(count_items_at(e.x + inset, e.y + inset, &id) == 1 && id == (k < 36 ? 1 : 3), "%s: wire %u's item is not drawn once in its cell (id %d)", tag, (unsigned)k, id);
			}
			CHECK(nitems == 45, "%s: %d items drawn for 45 stacks", tag, nitems);
			struct rect sel = r21_slot(W, probes[p], pane);
			struct gutil_button_bounds fb = gutil_slot_frame_bounds(sel.x, sel.y, sel.w);
			int highlights = 0, hud = 0, outside = 0;
			for(int q = 0; q < nquads; q++) {
				struct rect r = {quads[q].x, quads[q].y, quads[q].w, quads[q].h};
				bool backdrop = !quads[q].textured && r.w >= W && r.h >= 240;
				if(quads[q].textured && quads[q].tex == &texture_gui_widgets) {
					if(r.x == fb.x && r.y == fb.y && r.w == fb.width && r.h == fb.height) highlights++;
					else hud++;
				}
				hud += quads[q].textured && quads[q].tex == &texture_icons;
				if(!backdrop && (r.x < ox + 32 || r.x + r.w > ox + 608 || r.y < b || r.y + r.h > b + 204)) outside++;
			}
			CHECK(highlights == 1 && hud == 0, "%s focus %u: %d highlights at the focused cell, %d HUD hotbar / hearts quads", tag, (unsigned)probes[p], highlights, hud);
			CHECK(outside == 0, "%s focus %u: %d quads outside columns %d..%d / rows %d..%d", tag, (unsigned)probes[p], outside, ox + 32, ox + 607, b, b + 203);
		}
		/* (5) a held stack: drawn in the focused cell, whose own item hides */
		inv->picked_item = (struct item_data) {.id = 4, .count = 2};
		focus_set(&v, 36 + 2);
		render(&v, &wc, owner);
		struct rect e = r21_slot(W, 36 + 2, pane);
		int id = 0, n = count_items_at(e.x + 2, e.y + 2, &id);
		CHECK(n == 1 && id == 4, "%s: the held stack over hotbar cell 2 draws %d item(s), id %d", tag, n, id);
		windowc_destroy(&wc);
	}
	frame_w = 640;
	for(unsigned owner = 0; owner < 2; owner++) {
		gstate.players[owner].local_player = NULL;
		gstate.players[owner].windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&inv_window[owner]);
	}
	printf("  D r21 split dispenser: boxes, 45 cells, in-box hotbar row, hint band + words (3 families), painter == hit bounds, one highlight, no HUD, 640/802, both panes\n");
}
/* ==== K: a locked view's controls are generic (round 2, P2-4) ============= */
/* The fixture is what card 15 will declare for the split single chest: the
 * view's own slots, the live hotbar row and a 2-page tab strip. Nothing in
 * the step or the painter may depend on the window being a dispenser. */
/* Card 15 re-pin: the split Large Chest is locked by its own fill arm now
 * (27 storage + 27 bag + 9 live); the fixture only swaps in this test's
 * arrows-and-dots strip, so every strip feature is still exercised. */
static void lock_chest(struct container_compact* v) {
	assert(v->type == WINDOW_TYPE_CHEST && v->count == 63 && v->view_count == 2
		&& v->menu.live_first == 54 && v->menu.live_count == 9);
	v->tabs = (struct container_compact_tabs) {.x = 300, .y = 24, .w = 220,
		.h = 16, .gap = 2, .flags = MENU_TAB_ARROWS | MENU_TAB_DOTS,
		.width = {70, 60}};
}
static void test_generic_controls(void) {
	section = "K";
	struct container_compact v;
	struct window_container wc;
	struct capture c = {0};
	/* not locked: the iron chest (card 15 leaves it legacy) -- no strip,
	 * no locked control anywhere */
	struct menu_tab_strip strip;
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
	assert(container_compact_open(&v, WINDOW_TYPE_IRON_CHEST, IRON_CHEST_SIZE, 0, 640, 240));
	CHECK(!container_compact_locked(&v) && !container_compact_tab_strip(&v, 0, 0, &strip) && strip.count == 0, "a legacy view reports a locked strip");
	CHECK(container_compact_control_at(&v, false, &frames[0], 310.0F, 30.0F, actions) == CONTAINER_CONTROL_NONE, "a legacy view has locked controls");
	assert(windowc_create(&wc, WINDOW_TYPE_CHEST, 90));
	assert(container_compact_open(&v, WINDOW_TYPE_CHEST, 90, 0, 640, 240));
	for(size_t k = 0; k < 90; k++)
		windowc_get_latest(&wc)->items[k] = (struct item_data) {.id = 1, .count = 2};
	lock_chest(&v);
	CHECK(container_compact_locked(&v) && container_compact_tab_strip(&v, 0, 0, &strip), "the locked chest fixture has no strip");
	CHECK(strip.count == 2 && strip.arrows && strip.dot_count == 2 && strip.fits && strip.active == (int)v.view, "strip: count %d arrows %d dots %d fits %d active %d (view %u)", strip.count, strip.arrows, strip.dot_count, strip.fits, strip.active, v.view);
	/* the strip the pointer tests is the strip the painter draws */
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &frames[0]);
	struct input_player_frame prompts;
	container_compact_glyph_frame(&g, &prompts);
	nquads = 0;
	tex_on = true;
	recording = true;
	container_compact_controls_draw(&v, false, &prompts, 0, 0, NULL);
	recording = false;
	for(int k = 0; k < 2; k++) {
		int cards = 0, dots = 0;
		for(int q = 0; q < nquads; q++) {
			cards += !quads[q].textured && quads[q].x == strip.tabs[k].x && quads[q].y == strip.tabs[k].y && quads[q].w == strip.tabs[k].w && quads[q].h == strip.tabs[k].h;
			dots += !quads[q].textured && quads[q].x == strip.dots[k].x && quads[q].y == strip.dots[k].y && quads[q].w == strip.dots[k].w && quads[q].h == strip.dots[k].h;
		}
		CHECK(cards >= 1 && dots == 1, "tab %d: %d card quad(s) and %d dot(s) at the hit rectangle %d,%d %dx%d", k, cards, dots, strip.tabs[k].x, strip.tabs[k].y, strip.tabs[k].w, strip.tabs[k].h);
		CHECK(container_compact_control_at(&v, false, &frames[0], strip.tabs[k].x + 1.0F, strip.tabs[k].y + 1.0F, actions) == CONTAINER_COMPACT_CONTROL_TAB + k, "tab %d is not its own control", k);
		CHECK(container_compact_control_at(&v, false, &frames[0], strip.dots[k].x + 1.0F, strip.dots[k].y + 1.0F, actions) == CONTAINER_CONTROL_NONE, "page dot %d is a control", k);
	}
	CHECK(container_compact_control_at(&v, false, &frames[0], strip.prev.x + 1.0F, strip.prev.y + 1.0F, actions) == CONTAINER_COMPACT_CONTROL_PREV
		  && container_compact_control_at(&v, false, &frames[0], strip.next.x + 1.0F, strip.next.y + 1.0F, actions) == CONTAINER_COMPACT_CONTROL_NEXT, "the arrows are not controls");
	/* the row: Storage kind, paged -> a Tab cell, from the same layout */
	struct gutil_hint_row row;
	enum container_row_action row_actions[CONTAINER_ROW_LOCKED_ITEMS];
	int n = container_row_layout_band(CONTAINER_ROW_STORAGE, false, true, "Chest 1 / 2", &frames[0], r21_band(640, CONTAINER_COMPACT_PANE_LOWER), true, &row, row_actions);
	int tab_cell = -1, close_cell = -1, pick_cell = -1;
	for(int k = 0; k < n; k++) {
		if(!strcmp(cell_label(&row, k), "Chest 1 / 2")) tab_cell = k;
		if(!strcmp(cell_label(&row, k), "Close")) close_cell = k;
		if(!strcmp(cell_label(&row, k), "Pick")) pick_cell = k;
	}
	CHECK(tab_cell >= 0 && close_cell >= 0 && pick_cell >= 0, "the paged storage row has no Tab / Close / Pick cell (%d cells)", n);
	if(tab_cell < 0 || close_cell < 0 || pick_cell < 0) {
		windowc_destroy(&wc);
		return;
	}
	CHECK(container_compact_control_at(&v, false, &frames[0], row.cells[tab_cell].rect.x + 2.0F, row.cells[tab_cell].rect.y + 2.0F, actions) == CONTAINER_COMPACT_CONTROL_ROW + row.cells[tab_cell].item
		  && actions[row.cells[tab_cell].item] == CONTAINER_ROW_SECTION, "the row's Tab cell is not its own control");
	/* presses: rested + fresh A on tab 0 shows page 0; on the page already
	 * shown nothing; never a slot click, never on the arrival frame */
	unsigned start = v.view;
	unsigned other = start ? 0 : 1;
	struct container_input on_other = ptr_at(strip.tabs[other].x + 2.0F, strip.tabs[other].y + 2.0F);
	step_in(&v, &wc, &c, (struct container_input) {0});
	step_in(&v, &wc, &c, press(on_other, 0));
	CHECK(v.view == start && !c.clicks, "a press on the frame the pointer reached a tab changed the page (view %u, clicks %u)", v.view, c.clicks);
	step_in(&v, &wc, &c, on_other);
	step_in(&v, &wc, &c, press(on_other, 0));
	CHECK(v.view == other && !c.clicks && !c.closes, "a rested A on tab %u: view %u, clicks %u", other, v.view, c.clicks);
	lock_chest(&v); /* the fixture's fill arm (card 15's job) */
	step_in(&v, &wc, &c, on_other);
	step_in(&v, &wc, &c, press(on_other, 0));
	CHECK(v.view == other && !c.clicks, "A on the shown page's tab: view %u, clicks %u", v.view, c.clicks);
	lock_chest(&v); /* card 15: the shown tab re-fills the view too */
	/* the ">" arrow steps one page; B and quick move on it do nothing */
	struct container_input on_next = ptr_at(strip.next.x + 2.0F, strip.next.y + 2.0F);
	step_in(&v, &wc, &c, on_next);
	step_in(&v, &wc, &c, press(on_next, 1));
	step_in(&v, &wc, &c, on_next);
	step_in(&v, &wc, &c, press(on_next, 2));
	CHECK(v.view == other && !c.clicks, "B / quick move on the arrow: view %u, clicks %u", v.view, c.clicks);
	step_in(&v, &wc, &c, on_next);
	step_in(&v, &wc, &c, press(on_next, 0));
	CHECK(v.view == start && !c.clicks, "A on the > arrow: view %u (want %u), clicks %u", v.view, start, c.clicks);
	lock_chest(&v);
	/* the row's Tab cell steps one page; its Pick cell clicks nothing */
	struct container_input on_tab = ptr_at(row.cells[tab_cell].rect.x + 2.0F, row.cells[tab_cell].rect.y + 2.0F);
	step_in(&v, &wc, &c, on_tab);
	step_in(&v, &wc, &c, press(on_tab, 0));
	CHECK(v.view == other && !c.clicks, "A on the row's Tab cell: view %u, clicks %u", v.view, c.clicks);
	lock_chest(&v);
	struct container_input on_pick = ptr_at(row.cells[pick_cell].rect.x + 2.0F, row.cells[pick_cell].rect.y + 2.0F);
	step_in(&v, &wc, &c, on_pick);
	step_in(&v, &wc, &c, press(on_pick, 0));
	CHECK(v.view == other && !c.clicks && !c.closes, "A on the row's Pick cell: clicks %u", c.clicks);
	/* the legacy chest header boxes (r[0] "<", r[2] ">") and the old
	 * 16..48 Prev/Next band are dead on a locked view */
	int legacy_tested = 0;
	for(int title = 0; title < 2; title++)
	for(int k = 0; k < 3; k += 2) {
		struct gutil_button_bounds legacy[4];
		container_chest_header_rects(32, 8, 576, title ? "Chest" : "Inventory", legacy);
		struct container_input on_legacy = ptr_at(legacy[k].x + 2.0F, legacy[k].y + 12.0F);
		if(container_compact_control_at(&v, false, &frames[0], on_legacy.pointer_x, on_legacy.pointer_y, actions) != CONTAINER_CONTROL_NONE
		   || container_compact_control_at(&v, false, &frames[0], on_legacy.pointer_x + 12.0F, on_legacy.pointer_y, actions) != CONTAINER_CONTROL_NONE)
			continue; /* the fixture's own strip would cover it */
		legacy_tested++;
		unsigned before = v.view;
		/* the pointer MOVES onto the old box (so it owns the highlight, the
		 * state the legacy hit-test wanted), rests, then the press */
		step_in(&v, &wc, &c, ptr_at(on_legacy.pointer_x + 12.0F, on_legacy.pointer_y));
		step_in(&v, &wc, &c, on_legacy);
		CHECK(v.menu.focus.pointer_owner, "the pointer does not own the highlight on legacy box %d", k);
		step_in(&v, &wc, &c, on_legacy);
		step_in(&v, &wc, &c, press(on_legacy, 0));
		CHECK(v.view == before && !c.clicks, "the legacy header box %d still changes the page of a locked view (%u -> %u)", k, before, v.view);
	}
	CHECK(legacy_tested == 4, "only %d of the 4 legacy header boxes were tested", legacy_tested);
	/* Close on the row closes; -/+ still step one page (the buttons) */
	struct container_input next = {.page = true};
	unsigned before = v.view;
	step_in(&v, &wc, &c, next);
	CHECK(v.view == (before + 1) % 2, "+ on a locked paged view: %u -> %u", before, v.view);
	lock_chest(&v);
	struct container_input on_close = ptr_at(row.cells[close_cell].rect.x + 2.0F, row.cells[close_cell].rect.y + 2.0F);
	step_in(&v, &wc, &c, on_close);
	bool closed = step_in(&v, &wc, &c, press(on_close, 0));
	CHECK(closed && c.closes == 1 && !c.clicks && !c.drops, "a rested A on Close: closed %d, closes %u, clicks %u", closed, c.closes, c.clicks);
	windowc_destroy(&wc);
	/* the dispenser is just one more locked view: one page, so no strip */
	open_dispenser(&v, &wc, 640, 240, 0);
	CHECK(container_compact_locked(&v) && !container_compact_tab_strip(&v, 0, 0, &strip) && strip.count == 0, "the one-page dispenser has a tab strip");
	windowc_destroy(&wc);
	printf("  K generic controls: a locked 2-page chest fixture -- tabs, arrows, dots and the row's Tab/Close cells come from the drawn layout; rested A only; never a slot click; the legacy header boxes are dead\n");
}
#endif

int main(void) {
	puts("UI card 02: tab and slot navigation (dispenser, one hotbar)");
	blocks_init();
	items_init();
	make_frame(&frames[0], 0);
	make_frame(&frames[1], 2);
	const char* only = getenv("UI02_ONLY");
#define RUN(letter, fn) \
	do { \
		if(!only || !strcmp(only, letter)) \
			fn(); \
	} while(0)
	RUN("P", test_pins);
	RUN("N", test_navigation);
	RUN("W", test_wire);
	RUN("G", test_groups);
	RUN("C", test_close);
	RUN("O", test_owners);
	RUN("R", test_render);
#ifndef UI02_BASE_PROBE
	RUN("T", test_tabs);
	RUN("F", test_slot_frame);
	RUN("H", test_hint_row);
	RUN("X", test_pointer_rule);
	RUN("L", test_pointer_return);
	RUN("S", test_split_safe);
	RUN("K", test_generic_controls);
	RUN("D", test_r21_dispenser);
#else
	puts("  (UI02_BASE_PROBE: T F H need card 02's symbols and are not built)");
#endif
	if(failures) {
		printf("FAIL UI card 02: %d check(s) failed\n", failures);
		return 1;
	}
	puts("PASS UI card 02 slot navigation");
	return 0;
}
