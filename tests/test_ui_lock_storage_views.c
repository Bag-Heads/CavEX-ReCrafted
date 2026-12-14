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

/* UI card 15 -- chests, Large Chest and furnace in the locked look, under
 * the maintainer's 2026-11-19 "one hotbar" ruling and Q7 (the Large Chest
 * shows ONE 27-slot half, Chest 1 / Chest 2 tabs, -/+ flips):
 *   - single chest: 27 storage + 27 bag + the 9 live HUD hotbar cells;
 *   - Large Chest: the same 63 descriptors per half, storage 0..26 or 27..53;
 *   - furnace: input, fuel, output + 27 bag + 9 live cells;
 *   - every descriptor keeps Beta's wire slot (chest_layout.c bases: chest
 *     hotbar 54-62, large chest 81-89, furnace 30-38); clicks, held-stack
 *     return, pending / refused close are the shared container code.
 * The expected geometry below is written from the locked pictures
 * (r6-chest-*-hb2, bE-fable-dchest*-hb2, r4-furnace-*-hb2) and card 02's
 * lead ruling for split panes (rows 24..128, 28 px cells), independent of
 * the code under test.
 *
 * Sections (UI15_ONLY=<letter> runs one):
 *   P  pins: every wire slot at its cell, 640/802, full/split, single /
 *      Large / furnace; the 9 hotbar descriptors == the HUD's cells; wire
 *      slots 26 / 27 / 53 through the half flip; first bag, last hotbar
 *   N  D-pad: storage <-> bag at the box edge, bag/storage bottom row <->
 *      live hotbar (same column; Up returns), all 63 / 39 reachable
 *   G  halves: -/+ flips the Large Chest's half (focus keeps its cell, no
 *      RPC), does nothing on the single chest / furnace; a rested A on a
 *      tab shows that half, never on the arrival frame
 *   X  the pointer rule (BRIEF checklist 1-6) on chest + furnace, full and
 *      split: only the rested target acts; arrival frame; blank / hint /
 *      legend / box; loss + D-pad then reacquire over Close; pointer off
 *      screen = D-pad + A; split owners
 *   C  close with a held stack (one acknowledged return click, then the
 *      close), full inventory refuses, pending click waited for
 *   O  two owners on the same chest: own views, each sees the other's
 *      change, neither loses a held stack; accepted + rejected clicks vs
 *      the live HUD's contents; window 0 mirrors the accepted click
 *   R  render: draw bounds == hit bounds in both pane origins, nothing of
 *      the box on the hearts / hotbar, the box draws nothing for a live
 *      descriptor, one highlight, no held-slot frame
 *   F  furnace flame / arrow at 0, mid and full (Beta GuiFurnace formulas)
 *   S  split safe area: boxes, cells, highlight and notice inside the
 *      pane's rows b .. b+171 and the 32 px side margins, both panes
 *   T  DESIGN-BUILD 11-22: the r20 split pictures (r20-fable-chest-split,
 *      -dchest-split, -furnace-split), numbers from render_r20_fable.py:
 *      boxes, cells, the in-box hotbar row, "1" "2" tabs, name strip, hint
 *      band and words, at 640 and 802, in the UPPER (b = 24) and LOWER
 *      (b = 12) pane; the painter draws every descriptor (hotbar row
 *      included), ONE highlight, no HUD hotbar, nothing outside the pane
 *
 * Split panes (maintainer ruling 2026-11-22, the 11-20 r20 picks): the
 * card-15 split numbers above (rows 24..128, 28 px cells, the HUD hotbar as
 * the row) are superseded; expected_slot's split arm is the r20 picture.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/container_compact.h"
#include "game/gui/container_menu.h"
#include "game/gui/menu_header.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "item/window_container.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"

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
#define MAXQ 8192
struct quad {
	const struct tex_gfx* tex;
	bool textured;
	enum gfx_blend blend;
	int x, y, w, h;
	uint8_t r, g, b; /* the first vertex colour (section I) */
};
static struct quad quads[MAXQ];
static int nquads;
struct drawn_item {
	int id, x, y, size;
};
static struct drawn_item items_drawn[256];
static int nitems;
static bool recording, tex_on = true;
static enum gfx_blend blend_now = MODE_BLEND;
static const struct tex_gfx* bound;
static struct input_player_frame frames[2];
static int frame_w = 640, frame_h = 480;

/* ---- section D: a digest of EVERYTHING one render draws, and its counts ---
 * (review round 1). Texture binds (by order of first appearance, so the
 * value does not depend on where the linker put the textures), texturing and
 * blending switches, every quad batch (vertices, colours, texture
 * coordinates) and every item icon (id, count, place, size, layer). */
static bool digesting;
static uint32_t digest_value;
static const struct tex_gfx* digest_seen[16];
static int digest_seen_n;
static unsigned dcount_calls, dcount_quads, dcount_binds, dcount_items;
static void dmix(const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t k = 0; k < n; k++) { digest_value ^= b[k]; digest_value *= 16777619u; }
}
static void dmix_int(int v) { dmix(&v, sizeof v); }
static void digest_bind(const struct tex_gfx* t) {
	if(!digesting) return;
	int id = 0;
	while(id < digest_seen_n && digest_seen[id] != t) id++;
	if(id == digest_seen_n && digest_seen_n < 16) digest_seen[digest_seen_n++] = t;
	dmix_int(100 + id);
	dcount_binds++;
}
static void digest_quads(size_t n, const int16_t* v, const uint8_t* c, const uint16_t* uv, bool textured) {
	if(!digesting) return;
	dcount_calls++;
	dcount_quads += (unsigned)(n / 4);
	dmix_int(textured ? 201 : 200);
	dmix_int((int)n);
	if(v) dmix(v, 3 * n * sizeof(*v));
	if(c) dmix(c, 4 * n);
	if(uv && textured) dmix(uv, 2 * n * sizeof(*uv));
}
static void digest_item(const struct item_data* item, int x, int y, int size, int layer) {
	if(!digesting) return;
	dcount_items++;
	int v[6] = {item ? (int)item->id : -1, item ? (int)item->count : 0, x, y, size, layer};
	dmix(v, sizeof v);
}

void __wrap_gfx_bind_texture(struct tex_gfx* t) { bound = t; digest_bind(t); }
void __wrap_gfx_texture(bool enabled) { tex_on = enabled; if(digesting) dmix_int(enabled ? 301 : 300); }
void __wrap_gfx_blending(enum gfx_blend mode) { blend_now = mode; if(digesting) dmix_int(400 + (int)mode); }
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	digest_quads(n, v, c, uv, tex_on);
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
	quads[nquads++] = (struct quad) {bound, tex_on, blend_now, minx, miny, maxx - minx,
									 maxy - miny, c ? c[0] : 0, c ? c[1] : 0, c ? c[2] : 0};
}
static void item_note(struct item_data* item, int x, int y, int size) {
	if(!recording)
		return;
	assert(nitems < 256);
	items_drawn[nitems++] = (struct drawn_item) {item ? item->id : -1, x, y, size};
}
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	digest_item(item, x, y, 32, layer);
	item_note(item, x, y, 32);
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	digest_item(item, x, y, size, layer);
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
	return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

/* The three screens: single chest (63), Large Chest (90), furnace (39). */
enum kind { SINGLE, LARGE, FURNACE, KINDS };
static const char* const kind_name[KINDS] = {"chest", "Large Chest", "furnace"};
static enum window_type kind_type(enum kind k) {
	return k == FURNACE ? WINDOW_TYPE_FURNACE : WINDOW_TYPE_CHEST;
}
static size_t kind_size(enum kind k) {
	return k == SINGLE ? 63 : k == LARGE ? 90 : FURNACE_SIZE;
}
static size_t kind_main(enum kind k) {
	return k == SINGLE ? 27 : k == LARGE ? 54 : 3;
}
/* the Beta wire bases (chest_layout.c / ContainerFurnace) */
static size_t kind_hotbar(enum kind k) {
	return k == SINGLE ? 54 : k == LARGE ? 81 : 30;
}

static struct rect hud_cell(int W, int H, int k) {
	struct screen_ingame_hud_layout L;
	screen_ingame_hud_layout(W, H, &L);
	return (struct rect) {L.hotbar.x + 2 * GFX_GUI_SCALE + 20 * GFX_GUI_SCALE * k,
		L.hotbar.y + 2 * GFX_GUI_SCALE, 20 * GFX_GUI_SCALE, 20 * GFX_GUI_SCALE};
}

/* THE EXPECTED GEOMETRY (pictures + contract), pane-local. `half` = the
 * shown Large Chest half. Returns w == 0 for a wire slot not on screen. */
/* r20: a split pane's first safe row -- 24 under the TV's top edge (UPPER
 * pane), 12 under the seam (LOWER pane); render_r20_fable.py BASE. */
static int pane_b(unsigned pane) { return pane == CONTAINER_COMPACT_PANE_UPPER ? 24 : 12; }
/* The r20 split pictures, pane-local, design frame at (W - 640) / 2:
 * storage 9x3 at 30 px from (40, b+27); Inventory 9x3 from (330, b+27) and
 * its own hotbar row at b+121; furnace = Beta's art at 2x at (65, b+37):
 * input (95, b+37) 36, fuel (95, b+109) 36, output (207, b+65) 52. */
static struct rect r20_slot(enum kind k, int W, unsigned half, size_t wire, unsigned pane) {
	int ox = (W - 640) / 2, b = pane_b(pane);
	size_t main = kind_main(k), hotbar = kind_hotbar(k);
	if(wire >= hotbar && wire < hotbar + 9)
		return (struct rect) {ox + 330 + (int)(wire - hotbar) * 30, b + 121, 30, 30};
	if(wire >= main && wire < main + 27) {
		int i = (int)(wire - main);
		return (struct rect) {ox + 330 + (i % 9) * 30, b + 27 + (i / 9) * 30, 30, 30};
	}
	if(k == FURNACE)
		return wire == 0 ? (struct rect) {ox + 95, b + 37, 36, 36}
			: wire == 1 ? (struct rect) {ox + 95, b + 109, 36, 36}
			: (struct rect) {ox + 207, b + 65, 52, 52};
	if(wire < half * 27 || wire >= half * 27 + 27)
		return (struct rect) {0, 0, 0, 0};
	int i = (int)(wire - half * 27);
	return (struct rect) {ox + 40 + (i % 9) * 30, b + 27 + (i / 9) * 30, 30, 30};
}
/* r20: the hint row's band (glyphs b+178 .. b+201: the strip is rows
 * b+176 .. b+203), 576 wide in the design frame */
static struct gutil_button_bounds r20_band(int W, unsigned pane) {
	return (struct gutil_button_bounds) {(W - 640) / 2 + 32, pane_b(pane) + 176, 576, 28};
}

static struct rect expected_slot(enum kind k, int W, int H, unsigned half, size_t wire) {
	int ox = (W - 640) / 2;
	bool full = H >= 480;
	size_t main = kind_main(k), hotbar = kind_hotbar(k);
	if(!full) /* container_compact_open is the LOWER pane */
		return r20_slot(k, W, half, wire, CONTAINER_COMPACT_PANE_LOWER);
	if(wire >= hotbar && wire < hotbar + 9)
		return hud_cell(W, H, (int)(wire - hotbar));
	int s = full ? 40 : 28;
	if(wire >= main && wire < main + 27) {
		int i = (int)(wire - main);
		if(k == FURNACE)
			return (struct rect) {ox + (full ? 140 : 263) + (i % 9) * s,
				(full ? 210 : 41) + (i / 9) * s, s, s};
		return (struct rect) {ox + (full ? 140 : 330) + (i % 9) * s,
			(full ? 204 : 41) + (i / 9) * s, s, s};
	}
	if(k == FURNACE) {
		if(full)
			return wire == 0 ? (struct rect) {ox + 240, 64, 36, 36}
				: wire == 1 ? (struct rect) {ox + 240, 136, 36, 36}
				: (struct rect) {ox + 352, 92, 52, 52};
		return wire == 0 ? (struct rect) {ox + 130, 41, 28, 28}
			: wire == 1 ? (struct rect) {ox + 130, 97, 28, 28}
			: (struct rect) {ox + 210, 69, 28, 28};
	}
	if(wire < half * 27 || wire >= half * 27 + 27)
		return (struct rect) {0, 0, 0, 0};
	int i = (int)(wire - half * 27);
	return (struct rect) {ox + (full ? 140 : 57) + (i % 9) * s,
		(full ? 58 : 41) + (i / 9) * s, s, s};
}

static void open_kind(struct container_compact* v, struct window_container* wc,
					  enum kind k, int W, int H, size_t hotbar) {
	assert(windowc_create(wc, kind_type(k), kind_size(k)));
	bool opened = container_compact_open(v, kind_type(k), kind_size(k), hotbar, W, H);
	assert(opened && v->active);
}
static void open_kind_pane(struct container_compact* v, struct window_container* wc,
						   enum kind k, int W, size_t hotbar, unsigned pane) {
	assert(windowc_create(wc, kind_type(k), kind_size(k)));
	bool opened = container_compact_open_pane(v, kind_type(k), kind_size(k), hotbar, W, 240, pane);
	assert(opened && v->active);
}
static size_t focus_wire(const struct container_compact* v) {
	return v->menu.selected < v->count ? v->slots[v->menu.selected].slot : (size_t)-1;
}
static bool step_in(struct container_compact* v, struct window_container* wc,
					struct capture* c, struct container_input in) {
	uint8_t win = wc->type == WINDOW_TYPE_FURNACE ? WINDOWC_FURNACE
		: wc->slot_count == 90 ? WINDOWC_IRON_CHEST : WINDOWC_CHEST;
	return container_compact_step(v, wc, win, &in, .016F, capture_send, c);
}
static void press_dir(struct container_compact* v, struct window_container* wc, int dir) {
	struct capture c = {0};
	step_in(v, wc, &c, (struct container_input) {.up = dir == -1, .down = dir == 1,
		.left = dir == -2, .right = dir == 2});
	step_in(v, wc, &c, (struct container_input) {0});
	assert(!c.clicks && !c.closes && !c.drops);
}
static void focus_set(struct container_compact* v, size_t wire) {
	bool ok = container_compact_focus_slot(v, wire);
	assert(ok);
}
static struct container_input ptr_at(float x, float y) {
	return (struct container_input) {.pointer_valid = true, .pointer_x = x, .pointer_y = y};
}
static struct container_input press(struct container_input in, int button) {
	in.pick = button == 0;
	in.split = button == 1;
	in.quick_move = button == 2;
	return in;
}
static float cx(struct rect r) { return r.x + r.w * .5F; }
static float cy(struct rect r) { return r.y + r.h * .5F; }

/* ==== P: pins ============================================================= */
static void test_pins(void) {
	section = "P";
	for(int W = 640; W <= 802; W += 162)
	for(int H = 240; H <= 480; H += 240)
	for(int k = 0; k < KINDS; k++) {
		struct container_compact v;
		struct window_container wc;
		open_kind(&v, &wc, (enum kind)k, W, H, 5);
		size_t size = kind_size((enum kind)k);
		unsigned halves = k == LARGE ? 2 : 1;
		CHECK(v.view_count == halves && v.view == 0, "%s %dx%d: %u views, view %u", kind_name[k], W, H, v.view_count, v.view);
		CHECK(v.count == (k == FURNACE ? 39u : 63u) && v.menu.live_count == 9 && v.menu.live_first == v.count - 9,
			  "%s %dx%d: %u descriptors, live %u from %u", kind_name[k], W, H, (unsigned)v.count, v.menu.live_count, (unsigned)v.menu.live_first);
		/* opening focus: the held hotbar slot, a live cell now */
		CHECK(focus_wire(&v) == kind_hotbar((enum kind)k) + 5, "%s %dx%d opens on wire %u", kind_name[k], W, H, (unsigned)focus_wire(&v));
		bool seen[90] = {0};
		for(unsigned half = 0; half < halves; half++) {
			if(half) step_in(&v, &wc, &(struct capture) {0}, (struct container_input) {.page = true});
			CHECK(v.view == half, "%s: + did not show half %u", kind_name[k], half);
			for(size_t d = 0; d < v.count; d++) {
				size_t wire = v.slots[d].slot;
				CHECK(wire < size, "%s: descriptor %u has wire %u", kind_name[k], (unsigned)d, (unsigned)wire);
				if(wire >= size) continue;
				seen[wire] = true;
				struct rect e = expected_slot((enum kind)k, W, H, half, wire);
				int extent = container_slot_extent(&v.menu, &v.slots[d]);
				CHECK(e.w && v.slots[d].x == e.x && v.slots[d].y == e.y && extent == e.w,
					  "%s %dx%d half %u wire %u at %d,%d size %d, the picture has %d,%d size %d",
					  kind_name[k], W, H, half, (unsigned)wire, v.slots[d].x, v.slots[d].y, extent, e.x, e.y, e.w);
				bool live = container_menu_live_index(&v.menu, d) >= 0;
				CHECK(live == (wire >= kind_hotbar((enum kind)k)), "%s: wire %u live flag %d", kind_name[k], (unsigned)wire, live);
			}
		}
		for(size_t wire = 0; wire < size; wire++)
			CHECK(seen[wire], "%s %dx%d: wire %u never on screen", kind_name[k], W, H, (unsigned)wire);
		windowc_destroy(&wc);
	}
	/* the named wire slots, through the real click path: storage 26 / 27 /
	 * 53 (half flip), the first bag slot, the last hotbar slot (live) */
	for(int H = 240; H <= 480; H += 240)
	for(int k = 0; k < KINDS; k++) {
		size_t wires[5] = {26, 27, 53, kind_main((enum kind)k), kind_hotbar((enum kind)k) + 8};
		if(k == FURNACE) { wires[0] = 0; wires[1] = 1; wires[2] = 2; }
		for(int n = 0; n < 5; n++) {
			if(k == SINGLE && (n == 1 || n == 2)) continue; /* 27.. is the bag */
			struct container_compact v;
			struct window_container wc;
			struct capture c = {0};
			open_kind(&v, &wc, (enum kind)k, 640, H, 0);
			if(k == LARGE && wires[n] >= 27 && wires[n] < 54)
				step_in(&v, &wc, &c, (struct container_input) {.page = true});
			struct rect e = expected_slot((enum kind)k, 640, H, v.view, wires[n]);
			struct container_input at = ptr_at(cx(e), cy(e));
			step_in(&v, &wc, &c, at);
			step_in(&v, &wc, &c, at);
			step_in(&v, &wc, &c, press(at, 0));
			CHECK(c.clicks == 1 && c.last.payload.window_click.slot == wires[n],
				  "%s %d: a rested A on the cell of wire %u sent %u click(s) for slot %u",
				  kind_name[k], H, (unsigned)wires[n], c.clicks, (unsigned)c.last.payload.window_click.slot);
			windowc_destroy(&wc);
		}
	}
	printf("  P pins: every wire slot at its picture cell (640/802, full/split), hotbar descriptors == HUD cells, 26/27/53 + first bag + last hotbar clicked by wire\n");
}

/* ==== N: D-pad ============================================================ */
static void test_navigation(void) {
	section = "N";
	for(int H = 240; H <= 480; H += 240)
	for(int k = 0; k < KINDS; k++) {
		bool full = H >= 480;
		struct container_compact v;
		struct window_container wc;
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		size_t main = kind_main((enum kind)k), hotbar = kind_hotbar((enum kind)k);
		/* bag bottom row, column 4 -> Down -> live cell 4 -> Up -> back */
		focus_set(&v, main + 18 + 4);
		press_dir(&v, &wc, 1);
		CHECK(focus_wire(&v) == hotbar + 4, "%s %d: Down from the bag's bottom row went to %u", kind_name[k], H, (unsigned)focus_wire(&v));
		press_dir(&v, &wc, -1);
		CHECK(focus_wire(&v) == main + 18 + 4, "%s %d: Up from the live hotbar went to %u", kind_name[k], H, (unsigned)focus_wire(&v));
		if(k != FURNACE) {
			/* storage bottom row, column 2 */
			focus_set(&v, 18 + 2);
			press_dir(&v, &wc, 1);
			if(full) /* the bag is straight below */
				CHECK(focus_wire(&v) == main + 2, "%s full: Down from storage 20 went to %u", kind_name[k], (unsigned)focus_wire(&v));
			else { /* split: the live cell with that column number; Up returns */
				CHECK(focus_wire(&v) == hotbar + 2, "%s split: Down from storage 20 went to %u", kind_name[k], (unsigned)focus_wire(&v));
				press_dir(&v, &wc, -1);
				CHECK(focus_wire(&v) == 18 + 2, "%s split: Up from live 2 went to %u, not back to the storage box", kind_name[k], (unsigned)focus_wire(&v));
				/* Right at the storage box's edge crosses to the bag, same row */
				focus_set(&v, 9 + 8);
				press_dir(&v, &wc, 2);
				CHECK(focus_wire(&v) == main + 9, "%s split: Right from storage 17 went to %u", kind_name[k], (unsigned)focus_wire(&v));
				press_dir(&v, &wc, -2);
				CHECK(focus_wire(&v) == 9 + 8, "%s split: Left from bag 9 went to %u", kind_name[k], (unsigned)focus_wire(&v));
			}
		}
		/* every descriptor is reachable from the opening focus by the D-pad */
		bool reached[64] = {0};
		size_t queue[64], head = 0, tail = 0;
		queue[tail++] = v.menu.selected;
		reached[v.menu.selected] = true;
		while(head < tail) {
			size_t at = queue[head++];
			for(int dir = -2; dir <= 2; dir++) {
				if(!dir) continue;
				struct container_menu m = v.menu;
				size_t next = container_menu_live_step(&m, v.slots, v.count, at, dir);
				if(next < v.count && !reached[next]) { reached[next] = true; queue[tail++] = next; }
			}
		}
		CHECK(tail == v.count, "%s %d: %u of %u slots reachable by the D-pad", kind_name[k], H, (unsigned)tail, (unsigned)v.count);
		windowc_destroy(&wc);
	}
	printf("  N D-pad: bag/storage <-> live hotbar by column (Up returns), storage <-> bag at the box edge, every slot reachable\n");
}

/* ==== G: halves =========================================================== */
static struct menu_tab_strip strip_of(const struct container_compact* v) {
	struct menu_tab_strip s;
	container_compact_tab_strip(v, 0, 0, &s);
	return s;
}
static void test_halves(void) {
	section = "G";
	for(int H = 240; H <= 480; H += 240) {
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		open_kind(&v, &wc, LARGE, 640, H, 3);
		struct menu_tab_strip s = strip_of(&v);
		CHECK(s.count == 2 && s.fits && !s.arrows && !s.dot_count && s.tabs[0].w > 0 && s.tabs[1].w > 0,
			  "%d: the Large Chest strip: %d tabs, fits %d, arrows %d, dots %d", H, s.count, s.fits, s.arrows, s.dot_count);
		if(H >= 480) /* the picture: 82 px cards at the right of the title row */
			CHECK(s.tabs[0].x == 332 && s.tabs[0].y == 30 && s.tabs[0].w == 82 && s.tabs[0].h == 26 && s.tabs[1].x == 418,
				  "full tabs at %d,%d %dx%d / %d", s.tabs[0].x, s.tabs[0].y, s.tabs[0].w, s.tabs[0].h, s.tabs[1].x);
		else /* r20-fable-dchest-split: "1" "2" 26 x 17 at x 254 / 282, y b+9 (lower pane: 21) */
			CHECK(s.tabs[0].x == 254 && s.tabs[0].y == 21 && s.tabs[0].w == 26 && s.tabs[0].h == 17
				  && s.tabs[1].x == 282 && s.tabs[1].y == 21 && s.tabs[1].w == 26 && s.tabs[1].h == 17,
				  "split tabs at %d,%d %dx%d / %d,%d, the picture has 254,21 26x17 / 282,21",
				  s.tabs[0].x, s.tabs[0].y, s.tabs[0].w, s.tabs[0].h, s.tabs[1].x, s.tabs[1].y);
		/* + / -: one half per press, the highlight keeps its cell, no RPC */
		focus_set(&v, 13);
		size_t cell = v.menu.selected;
		step_in(&v, &wc, &c, (struct container_input) {.page = true});
		CHECK(v.view == 1 && v.menu.selected == cell && focus_wire(&v) == 27 + 13, "%d: + -> view %u, focus wire %u", H, v.view, (unsigned)focus_wire(&v));
		step_in(&v, &wc, &c, (struct container_input) {0});
		step_in(&v, &wc, &c, (struct container_input) {.page = true});
		CHECK(v.view == 0 && focus_wire(&v) == 13, "%d: second + -> view %u wire %u", H, v.view, (unsigned)focus_wire(&v));
		step_in(&v, &wc, &c, (struct container_input) {.previous = true});
		CHECK(v.view == 1 && focus_wire(&v) == 40, "%d: - -> view %u wire %u", H, v.view, (unsigned)focus_wire(&v));
		/* on the live hotbar the flip leaves the highlight there */
		focus_set(&v, 81 + 6);
		step_in(&v, &wc, &c, (struct container_input) {.previous = true});
		CHECK(focus_wire(&v) == 81 + 6, "%d: a flip moved the highlight off the live hotbar (%u)", H, (unsigned)focus_wire(&v));
		CHECK(!c.clicks && !c.closes && !c.drops, "%d: a flip sent an RPC", H);
		/* tabs by pointer: rested + fresh A; the arrival frame does nothing */
		unsigned shown = v.view, other = shown ? 0 : 1;
		s = strip_of(&v);
		/* CHESTTAB: a closed full-screen tab is DRAWN 6 rows lower (the kit:
		 * GUTIL_TAB_DROP), so the rows above its face are empty ground: a
		 * rested, fresh A there flips nothing. The split tabs have no drop. */
		int drop = H >= 480 ? 6 : 0;
		if(drop) {
			struct container_input band = ptr_at(s.tabs[other].x + 3.0F, s.tabs[other].y + 3.0F);
			step_in(&v, &wc, &c, (struct container_input) {0});
			step_in(&v, &wc, &c, band);
			step_in(&v, &wc, &c, press(band, 0));
			CHECK(v.view == shown && !c.clicks, "%d: a rested A in the blank band above closed tab %u flipped to view %u (%u clicks)", H, other, v.view, c.clicks);
			step_in(&v, &wc, &c, (struct container_input) {0});
		}
		struct container_input on = ptr_at(s.tabs[other].x + 3.0F, s.tabs[other].y + drop + 3.0F);
		step_in(&v, &wc, &c, (struct container_input) {0});
		step_in(&v, &wc, &c, press(on, 0));
		CHECK(v.view == shown, "%d: a press on the arrival frame flipped the half", H);
		step_in(&v, &wc, &c, on);
		step_in(&v, &wc, &c, press(on, 0));
		CHECK(v.view == other && !c.clicks, "%d: a rested A on tab %u -> view %u, %u clicks", H, other, v.view, c.clicks);
		/* a flip never changes which slots are sent: the cell of storage
		 * index 0 sends 0 on Chest 1 and 27 on Chest 2 */
		for(unsigned half = 0; half < 2; half++) {
			if(v.view != half) step_in(&v, &wc, &c, (struct container_input) {.page = true});
			struct rect e = expected_slot(LARGE, 640, H, half, half * 27);
			struct container_input at = ptr_at(cx(e), cy(e));
			struct capture d = {0};
			step_in(&v, &wc, &d, at);
			step_in(&v, &wc, &d, press(at, 0));
			CHECK(d.clicks == 1 && d.last.payload.window_click.slot == half * 27, "%d half %u: storage cell 0 sent slot %u", H, half, (unsigned)d.last.payload.window_click.slot);
			windowc_discard_pending_actions(&wc);
			windowc_get_latest(&wc)->picked_item = (struct item_data) {0};
		}
		windowc_destroy(&wc);
		/* one half: -/+ change nothing (single chest, furnace) */
		for(int k = 0; k < KINDS; k += 2) {
			open_kind(&v, &wc, (enum kind)k, 640, H, 3);
			focus_set(&v, kind_main((enum kind)k) + 4);
			struct container_compact was = v;
			step_in(&v, &wc, &c, (struct container_input) {.page = true});
			step_in(&v, &wc, &c, (struct container_input) {.previous = true});
			CHECK(v.view == was.view && v.view_count == 1 && v.menu.selected == was.menu.selected && !strip_of(&v).count,
				  "%d: -/+ changed the one-page %s", H, kind_name[k]);
			windowc_destroy(&wc);
		}
	}
	printf("  G halves: -/+ flips the Large Chest half (focus keeps its cell, no RPC, same wire ids), rested A on a tab only; one-page views ignore -/+\n");
}

/* ==== X: the pointer rule ================================================= */
static void fill_all(struct window_container* wc, size_t size) {
	struct inventory* inv = windowc_get_latest(wc);
	for(size_t k = 0; k < size; k++)
		inv->items[k] = (struct item_data) {.id = 1, .count = (uint8_t)(k % 60 + 1)};
	inv->picked_item = (struct item_data) {0};
}
struct spot {
	char name[24];
	float x, y;
	bool close;
};
/* every hint cell (Move legend included), the dimmed world, the box beside
 * the first cell, a title row */
static int spots_for(const struct container_compact* v, struct spot out[12]) {
	struct gutil_hint_row row;
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
	enum container_row_kind kind = v->type == WINDOW_TYPE_FURNACE ? CONTAINER_ROW_MACHINE
		: CONTAINER_ROW_STORAGE;
	int n = v->height >= 480
		? container_row_layout_locked(kind, false, v->view_count > 1, &frames[0], 0, 0,
			v->width, v->height, &row, actions)
		: container_row_layout_band(kind, false, v->view_count > 1, "Chest 1 / 2", &frames[0],
			r20_band(v->width, v->pane), true, &row, actions);
	int count = 0;
	assert(n >= 2 && n <= 8);
	for(int k = 0; k < n; k++) {
		out[count] = (struct spot) {"", row.cells[k].rect.x + 2.0F, row.cells[k].rect.y + 2.0F,
			!strcmp(row.cells[k].label, "Close")};
		snprintf(out[count].name, sizeof out[count].name, "%s", row.cells[k].label);
		count++;
	}
	bool full = v->height >= 480;
	out[count++] = (struct spot) {"the dimmed world", 12.0F, full ? 200.0F : 70.0F, false};
	out[count++] = (struct spot) {"the box edge", (float)v->slots[0].x - 5.0F, (float)v->slots[0].y + 3.0F, false};
	out[count++] = (struct spot) {"the title row", (float)v->slots[0].x + 2.0F, (float)v->slots[0].y - 8.0F, false};
	return count;
}
static void test_pointer_rule(void) {
	section = "X";
	for(int H = 240; H <= 480; H += 240)
	for(int k = 0; k < KINDS; k++) {
		const char* tag = H >= 480 ? "full" : "split";
		size_t size = kind_size((enum kind)k), main = kind_main((enum kind)k), hot = kind_hotbar((enum kind)k);
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		fill_all(&wc, size);
		struct rect X = expected_slot((enum kind)k, 640, H, 0, main + 10);
		struct rect Y = expected_slot((enum kind)k, 640, H, 0, main + 11);
		/* (1) pointer rests on X, the D-pad moves the highlight to Y, A:
		 * only X may act */
		struct container_input onX = ptr_at(cx(X), cy(X));
		step_in(&v, &wc, &c, onX);
		step_in(&v, &wc, &c, onX);
		focus_set(&v, main + 11);
		step_in(&v, &wc, &c, press(onX, 0));
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == main + 10, "%s %s (1): A sent %u click(s) for slot %u, X is %u (Y %u)",
			  tag, kind_name[k], c.clicks, (unsigned)c.last.payload.window_click.slot, (unsigned)(main + 10), (unsigned)(main + 11));
		windowc_discard_pending_actions(&wc);
		fill_all(&wc, size);
		/* (2) the pointer moves onto Y and A in the same frame: nothing */
		c = (struct capture) {0};
		struct container_input onY = ptr_at(cx(Y), cy(Y));
		step_in(&v, &wc, &c, press(onY, 0));
		CHECK(c.clicks == 0, "%s %s (2): the arrival-frame A sent %u click(s)", tag, kind_name[k], c.clicks);
		/* (3) blank space, a hint cell, the Move legend, a box, a title: A
		 * never clicks a slot (Close closes, which is its job) */
		struct spot spots[12];
		int nspots = spots_for(&v, spots);
		for(int t = 0; t < nspots; t++)
		for(int button = 0; button < 3; button++) {
			if(spots[t].close && button == 0) continue;
			c = (struct capture) {0};
			struct container_input at = ptr_at(spots[t].x, spots[t].y);
			step_in(&v, &wc, &c, at);
			step_in(&v, &wc, &c, at);
			bool closed = step_in(&v, &wc, &c, press(at, button));
			CHECK(!c.clicks && !c.drops && !closed && !c.closes, "%s %s (3): button %d over %s sent %u click(s), closed %d",
				  tag, kind_name[k], button, spots[t].name, c.clicks, closed);
		}
		/* (4) the pointer is lost for one frame while the D-pad is pressed,
		 * then comes back over Close and A is pressed: nothing; the loss
		 * frame leaves the highlight on a slot (the safe answer), never on
		 * a control */
		int close_spot = -1;
		for(int t = 0; t < nspots; t++) if(spots[t].close) close_spot = t;
		CHECK(close_spot >= 0, "%s %s: no Close cell", tag, kind_name[k]);
		if(close_spot >= 0) {
			c = (struct capture) {0};
			struct container_input onClose = ptr_at(spots[close_spot].x, spots[close_spot].y);
			step_in(&v, &wc, &c, onClose);
			step_in(&v, &wc, &c, onClose);
			bool closed = step_in(&v, &wc, &c, (struct container_input) {.right = true});
			CHECK(!closed && v.menu.selected < v.count, "%s %s (4): the loss frame closed or lost the highlight", tag, kind_name[k]);
			closed = step_in(&v, &wc, &c, press(onClose, 0));
			CHECK(!closed && !c.closes && !c.clicks, "%s %s (4): reacquired over Close + A closed (%d) / clicked (%u)", tag, kind_name[k], closed, c.clicks);
			/* rested a full frame, then a fresh A: Close closes */
			step_in(&v, &wc, &c, onClose);
			closed = step_in(&v, &wc, &c, press(onClose, 0));
			CHECK(closed && c.closes == 1 && !c.clicks, "%s %s (4): a rested A on Close did not close (%d)", tag, kind_name[k], closed);
		}
		windowc_destroy(&wc);
		/* (5) pointer off screen (and Classic / GameCube pads): D-pad + A act
		 * on the highlight */
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		fill_all(&wc, size);
		c = (struct capture) {0};
		step_in(&v, &wc, &c, (struct container_input) {0});
		press_dir(&v, &wc, 2);
		step_in(&v, &wc, &c, (struct container_input) {.pick = true});
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == hot + 1, "%s %s (5): D-pad + A sent %u click(s) for %u", tag, kind_name[k], c.clicks, (unsigned)c.last.payload.window_click.slot);
		windowc_destroy(&wc);
	}
	/* (6) split: each owner's input acts only in its own pane -- a pointer
	 * outside the 640x240 pane is not this owner's */
	struct container_compact a, b;
	struct window_container wa, wb;
	open_kind(&a, &wa, SINGLE, 640, 240, 0);
	open_kind(&b, &wb, SINGLE, 640, 240, 0);
	fill_all(&wa, 63);
	fill_all(&wb, 63);
	struct capture ca = {0}, cb = {0};
	struct rect e = expected_slot(SINGLE, 640, 240, 0, 4);
	struct container_input other_pane = ptr_at(cx(e), cy(e) + 240.0F);
	struct container_compact b_before = b;
	step_in(&a, &wa, &ca, other_pane);
	step_in(&a, &wa, &ca, press(other_pane, 0));
	CHECK(!a.menu.pointer_available && ca.clicks == 1 && ca.last.payload.window_click.slot == 54,
		  "(6) a pointer in the other pane reached owner 1 (pointer %d, %u clicks, slot %u)", a.menu.pointer_available, ca.clicks, (unsigned)ca.last.payload.window_click.slot);
	CHECK(!memcmp(&b, &b_before, sizeof b) && !cb.clicks, "(6) owner 1's input changed owner 2's view");
	windowc_destroy(&wa);
	windowc_destroy(&wb);
	printf("  X pointer rule: rested target only, arrival frame, blank/hint/legend/box/title, loss + reacquire over Close, pointer off = D-pad + A, own pane only (chest, Large Chest, furnace; full + split)\n");
}

/* ==== C: close ============================================================ */
static void test_close(void) {
	section = "C";
	for(int H = 240; H <= 480; H += 240)
	for(int k = 0; k < KINDS; k++) {
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		size_t main = kind_main((enum kind)k), hot = kind_hotbar((enum kind)k);
		size_t size = kind_size((enum kind)k);
		struct container_input pick = {.pick = true}, close = {.close = true}, idle = {0};
		/* (a) held stack: pick from the container's own section (the Large
		 * Chest's second half), close -> one return click into the
		 * player's 36, acknowledged, then the close */
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		size_t src = k == LARGE ? 40 : k == SINGLE ? 2 : 0;
		windowc_get_latest(&wc)->items[src] = (struct item_data) {.id = 1, .count = 7};
		if(k == LARGE) step_in(&v, &wc, &c, (struct container_input) {.page = true});
		focus_set(&v, src);
		step_in(&v, &wc, &c, pick);
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == src && windowc_get_latest(&wc)->picked_item.count == 7, "%s %d: pick did not hold the stack", kind_name[k], H);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		focus_set(&v, hot + 5);
		bool closed = step_in(&v, &wc, &c, close);
		CHECK(!closed && c.closes == 0 && c.clicks == 2, "%s %d: close with a held stack sent %u closes / %u clicks", kind_name[k], H, c.closes, c.clicks);
		size_t target = c.last.payload.window_click.slot;
		CHECK(target >= main && target < main + 36, "%s %d: the held stack returns to slot %u, outside the player's 36", kind_name[k], H, (unsigned)target);
		closed = step_in(&v, &wc, &c, idle);
		CHECK(!closed && c.closes == 0, "%s %d: closed before the return click was acknowledged", kind_name[k], H);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		closed = step_in(&v, &wc, &c, idle);
		CHECK(closed && c.closes == 1 && !c.drops, "%s %d: no close after the acknowledged return", kind_name[k], H);
		CHECK(!inventory_get_picked_item(windowc_get_latest(&wc), NULL) && windowc_get_latest(&wc)->items[target].count == 7,
			  "%s %d: the held stack was lost (slot %u)", kind_name[k], H, (unsigned)target);
		windowc_destroy(&wc);
		/* (b) refused: the player's 36 full -> no click, no close */
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		c = (struct capture) {0};
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t s = main; s < size; s++)
			inv->items[s] = (struct item_data) {.id = 2, .count = 64};
		inv->items[0] = (struct item_data) {.id = 1, .count = 3};
		focus_set(&v, 0);
		step_in(&v, &wc, &c, pick);
		windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		closed = step_in(&v, &wc, &c, close);
		CHECK(!closed && c.closes == 0 && c.clicks == 1 && v.menu.return_blocked, "%s %d: a full inventory did not refuse the close", kind_name[k], H);
		windowc_destroy(&wc);
		/* (c) pending: Close while a click is unacknowledged waits */
		open_kind(&v, &wc, (enum kind)k, 640, H, 0);
		c = (struct capture) {0};
		windowc_get_latest(&wc)->items[main] = (struct item_data) {.id = 1, .count = 5};
		focus_set(&v, main);
		step_in(&v, &wc, &c, pick);
		uint16_t pending = c.last.payload.window_click.action_id;
		closed = step_in(&v, &wc, &c, close);
		CHECK(!closed && c.closes == 0 && c.clicks == 1, "%s %d: close did not wait for the pending click", kind_name[k], H);
		windowc_action_apply_result(&wc, pending, true);
		for(int n = 0; n < 4 && !closed; n++) {
			closed = step_in(&v, &wc, &c, idle);
			if(!closed && windowc_actions_pending(&wc))
				windowc_action_apply_result(&wc, c.last.payload.window_click.action_id, true);
		}
		CHECK(closed && c.closes == 1 && !inventory_get_picked_item(windowc_get_latest(&wc), NULL), "%s %d: the pending close never completed", kind_name[k], H);
		windowc_destroy(&wc);
	}
	printf("  C close: held stack returned by one acknowledged click then closed, full inventory refuses, a pending click is waited for (all three, full + split)\n");
}

/* ==== render helpers ====================================================== */
static struct entity body[2];
static struct window_container inv_window[2];
static void owners_up(void) {
	for(unsigned owner = 0; owner < 2; owner++) {
		assert(windowc_create(&inv_window[owner], WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		body[owner].health = MAX_PLAYER_HEALTH;
		gstate.players[owner].local_player = &body[owner];
		gstate.players[owner].windows[WINDOWC_INVENTORY] = &inv_window[owner];
		/* window 0's hotbar is deliberately different: the live hotbar
		 * must show the OPEN window */
		for(int k = 0; k < 9; k++)
			windowc_get_latest(&inv_window[owner])->items[INVENTORY_SLOT_HOTBAR + k] = (struct item_data) {.id = 5, .count = 1};
	}
}
static void owners_down(void) {
	for(unsigned owner = 0; owner < 2; owner++) {
		gstate.players[owner].local_player = NULL;
		gstate.players[owner].windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&inv_window[owner]);
	}
}
static void render_at(const struct container_compact* v, struct window_container* wc,
					  unsigned owner, int x, int y) {
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &frames[owner]);
	nquads = nitems = 0;
	tex_on = true;
	recording = true;
	container_compact_render(v, wc, x, y, &g);
	recording = false;
}
static int count_quads(const struct tex_gfx* tex, struct rect r) {
	int n = 0;
	for(int k = 0; k < nquads; k++)
		n += quads[k].textured && quads[k].tex == tex && quads[k].x == r.x && quads[k].y == r.y && quads[k].w == r.w && quads[k].h == r.h;
	return n;
}
static int items_at(int x, int y, int* id) {
	int n = 0;
	for(int k = 0; k < nitems; k++)
		if(items_drawn[k].x == x && items_drawn[k].y == y) {
			n++;
			if(id) *id = items_drawn[k].id;
		}
	return n;
}
/* where the painter puts a cell's item: 32 px centred in a >= 36 px cell,
 * else extent - 4 at +2 */
static int item_inset(int extent) { return extent >= 36 ? (extent - 32) / 2 : 2; }

/* ==== O: two owners, accepted / rejected clicks, window 0 ================= */
static void test_owners(void) {
	section = "O";
	owners_up();
	/* two players looking into the same chest: each has its own window and
	 * view (the server sends both the same slot updates) */
	struct container_compact a, b;
	struct window_container wa, wb;
	open_kind(&a, &wa, LARGE, 640, 240, 1);
	open_kind(&b, &wb, LARGE, 640, 240, 7);
	a.menu.sort_owner = &gstate.players[0];
	b.menu.sort_owner = &gstate.players[1];
	CHECK(focus_wire(&a) == 82 && focus_wire(&b) == 88, "each pane opens on its own held slot (%u, %u)", (unsigned)focus_wire(&a), (unsigned)focus_wire(&b));
	/* player 2 holds a stack picked from the chest */
	windowc_get_latest(&wb)->items[5] = (struct item_data) {.id = 3, .count = 4};
	windowc_get_latest(&wa)->items[5] = (struct item_data) {.id = 3, .count = 4};
	struct capture ca = {0}, cb = {0};
	focus_set(&b, 5);
	step_in(&b, &wb, &cb, (struct container_input) {.pick = true});
	windowc_action_apply_result(&wb, cb.last.payload.window_click.action_id, true);
	CHECK(windowc_get_latest(&wb)->picked_item.id == 3, "player 2 holds nothing");
	/* the server's update of that slot reaches player 1's window: player 1
	 * sees the change on its next frame (Chest 2 shown, then back) */
	windowc_slot_change(&wa, 5, (struct item_data) {0});
	windowc_slot_change(&wa, 33, (struct item_data) {.id = 4, .count = 2});
	step_in(&a, &wa, &ca, (struct container_input) {.page = true});
	render_at(&a, &wa, 0, 0, 240);
	struct rect e = expected_slot(LARGE, 640, 240, 1, 33);
	int id = 0;
	CHECK(items_at(e.x + 2, e.y + 240 + 2, &id) == 1 && id == 4, "player 1 does not see the other's change in Chest 2 (id %d)", id);
	step_in(&a, &wa, &ca, (struct container_input) {.previous = true});
	render_at(&a, &wa, 0, 0, 240);
	e = expected_slot(LARGE, 640, 240, 0, 5);
	CHECK(items_at(e.x + 2, e.y + 240 + 2, NULL) == 0, "player 1 still sees the stack player 2 took");
	/* player 1's moves never touch player 2's view or held stack */
	struct container_compact b_before = b;
	press_dir(&a, &wa, -1);
	press_dir(&a, &wa, 2);
	CHECK(!memcmp(&b, &b_before, sizeof b) && windowc_get_latest(&wb)->picked_item.id == 3, "player 1's input changed player 2's menu or held stack");
	windowc_destroy(&wa);
	windowc_destroy(&wb);

	/* accepted and rejected clicks against the live HUD's contents, and
	 * window 0's mirror, through the real reply route */
	for(int reject = 0; reject < 2; reject++)
	for(int k = 0; k < KINDS; k++) {
		struct window_container wc;
		struct container_compact v;
		uint8_t window = k == FURNACE ? WINDOWC_FURNACE : WINDOWC_CHEST;
		open_kind(&v, &wc, (enum kind)k, 640, 480, 0);
		v.menu.sort_owner = &gstate.players[0];
		struct client_session session = {.local_player = &body[0], .visible_window = window};
		session.windows[WINDOWC_INVENTORY] = &inv_window[0];
		session.windows[window] = &wc;
		size_t hot = kind_hotbar((enum kind)k), main = kind_main((enum kind)k);
		windowc_get_latest(&wc)->items[main] = (struct item_data) {.id = 7, .count = 3};
		struct capture c = {0};
		/* pick the bag stack, place it on live cell 2 */
		focus_set(&v, main);
		container_compact_step(&v, &wc, window, &(struct container_input) {.pick = true}, .016F, capture_send, &c);
		struct client_rpc reply = {.type = CRPC_WINDOW_TRANSACTION, .payload.window_transaction = {
			.window = window, .action_id = c.last.payload.window_click.action_id, .accepted = true}};
		assert(client_session_window_reply(&session, &reply));
		focus_set(&v, hot + 2);
		container_compact_step(&v, &wc, window, &(struct container_input) {.pick = true}, .016F, capture_send, &c);
		CHECK(c.clicks == 2 && c.last.payload.window_click.slot == hot + 2, "%s: the place went to slot %u", kind_name[k], (unsigned)c.last.payload.window_click.slot);
		/* the prediction is on the live HUD at once */
		focus_set(&v, main + 1);
		render_at(&v, &wc, 0, 0, 0);
		struct rect cell = hud_cell(640, 480, 2);
		id = 0;
		CHECK(items_at(cell.x + 4, cell.y + 4, &id) == 1 && id == 7, "%s: the predicted place is not on the live hotbar (id %d)", kind_name[k], id);
		reply.payload.window_transaction.action_id = c.last.payload.window_click.action_id;
		reply.payload.window_transaction.accepted = !reject;
		assert(client_session_window_reply(&session, &reply));
		render_at(&v, &wc, 0, 0, 0);
		id = 0;
		int n = items_at(cell.x + 4, cell.y + 4, &id);
		struct item_data mirror = windowc_get_latest(&inv_window[0])->items[INVENTORY_SLOT_HOTBAR + 2];
		if(!reject) {
			CHECK(n == 1 && id == 7, "%s accepted: the live hotbar shows %d item(s), id %d", kind_name[k], n, id);
			CHECK(mirror.id == 7 && mirror.count == 3, "%s accepted: window 0's hotbar 2 is %u x%u, not the placed stack", kind_name[k], mirror.id, mirror.count);
		} else {
			/* a refusal leaves the window waiting for the server's
			 * correction; the HUD shows the window as it now stands --
			 * never a stale copy from window 0 (which holds id 5) */
			struct item_data now;
			bool has = inventory_get_slot(windowc_get_latest(&wc), hot + 2, &now);
			CHECK(wc.correction_pending, "%s rejected: no correction pending", kind_name[k]);
			CHECK(has ? (n == 1 && id == now.id) : n == 0, "%s rejected: the live hotbar shows id %d, the window holds %d", kind_name[k], n ? id : -1, has ? now.id : -1);
			CHECK(mirror.id != 7, "%s rejected: window 0 mirrored a refused click (id %u)", kind_name[k], mirror.id);
		}
		session.windows[window] = NULL;
		session.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		windowc_get_latest(&inv_window[0])->items[INVENTORY_SLOT_HOTBAR + 2] = (struct item_data) {.id = 5, .count = 1};
	}
	owners_down();
	printf("  O owners: two views on one chest see each other's changes, own focus, held stack kept; accepted / rejected clicks vs the live HUD; window 0 mirrors only the accepted click\n");
}

/* ==== G2 (CHESTTAB): a tab's hit rectangle is its DRAWN face ================
 * Full screen the kit painter (gutil_tab_strip_draw) draws a closed 26-row
 * tab 6 rows lower, so layout rows 0..5 of a closed tab are empty ground and
 * take no click; the open tab is its whole rectangle. The split "1" "2" tabs
 * (17 rows, painted over their whole rectangle) take every row. 640 / 802,
 * full, split P1 upper and P2 lower, either half shown. */
static void test_tab_faces(void) {
	section = "G2";
	owners_up();
	enum container_row_action got[CONTAINER_ROW_LOCKED_ITEMS];
	for(int W = 640; W <= 802; W += 162)
	for(int mode = 0; mode < 3; mode++) /* 0 full, 1 split P1 upper, 2 split P2 lower */
	for(unsigned shown = 0; shown < 2; shown++) {
		const char* tag = mode == 0 ? "full" : mode == 1 ? "split P1" : "split P2";
		unsigned owner = mode == 2 ? 1 : 0;
		struct container_compact v;
		struct window_container wc;
		struct capture c = {0};
		frame_w = W;
		if(mode == 0)
			open_kind(&v, &wc, LARGE, W, 480, 3);
		else
			open_kind_pane(&v, &wc, LARGE, W, 3, mode == 1 ? CONTAINER_COMPACT_PANE_UPPER : CONTAINER_COMPACT_PANE_LOWER);
		v.menu.sort_owner = &gstate.players[owner];
		if(shown) {
			step_in(&v, &wc, &c, (struct container_input) {.page = true});
			step_in(&v, &wc, &c, (struct container_input) {0});
		}
		CHECK(v.view == shown, "%s %d: view %u, want %u", tag, W, v.view, shown);
		struct menu_tab_strip s = strip_of(&v);
		int drop = mode == 0 ? 6 : 0;
		CHECK(s.count == 2 && s.tabs[0].h == (mode == 0 ? 26 : 17), "%s %d: %d tabs %d rows", tag, W, s.count, s.tabs[0].h);
		for(int k = 0; k < 2 && s.count == 2; k++) {
			int top = (unsigned)k == shown ? 0 : drop, bad = 0, first = -1;
			/* SPLITINV-MATCH round 3 (Astra: hit = drawn): a tall full-screen tab
			 * is the frame's top -- its two notched top corners are ground.
			 * Probed on the first 3 and last 3 columns and the middle one, so
			 * every corner boundary is crossed (face row 0: columns 4 ..
			 * w-7; row 1: 2 .. w-5; row 2: 0 .. w-3; below: all). */
			for(int row = -1; row <= s.tabs[k].h; row++)
			for(int ci = 0; ci < 15; ci++) {
				int w = s.tabs[k].w;
				int col = ci < 7 ? ci : ci == 7 ? w / 2 : w - 1 - (14 - ci);
				bool want = row >= top && row < s.tabs[k].h;
				if(want && mode == 0) {
					int fr = (row - top) / 2;
					if(fr == 0) want = col >= 4 && col < w - 6;
					else if(fr == 1) want = col >= 2 && col < w - 4;
					else if(fr == 2) want = col < w - 2;
				}
				int at = container_compact_control_at(&v, false, &frames[owner],
					s.tabs[k].x + col + .5F, s.tabs[k].y + row + .5F, got);
				if((at == CONTAINER_COMPACT_CONTROL_TAB + k) != want
				   || (row >= 0 && row < top && at != CONTAINER_CONTROL_NONE)) {
					bad++;
					if(first < 0) first = row;
				}
			}
			CHECK(!bad, "%s %d shown %u: tab %d (%s) hit != its drawn face on %d points, first at row %d (face rows %d..%d)",
				  tag, W, shown, k, (unsigned)k == shown ? "open" : "closed", bad, first, top, s.tabs[k].h - 1);
		}
		/* the review's point: 640x480, Chest 1 shown, (421,33) is above the
		 * closed Chest 2 face (rows 36..55) and flips nothing; (421,39) does */
		if(mode == 0 && W == 640 && shown == 0) {
			CHECK(container_compact_control_at(&v, false, &frames[0], 421.0F, 33.0F, got) == CONTAINER_CONTROL_NONE,
				  "640x480: (421,33) in the blank band above closed Chest 2 is a control");
			CHECK(container_compact_control_at(&v, false, &frames[0], 421.0F, 35.0F, got) == CONTAINER_CONTROL_NONE,
				  "640x480: (421,35), the last blank row, is a control");
			/* round 3: row 36 is the closed face's first row -- painted from
			 * its 5th pixel (the notched corner before it is ground) */
			CHECK(container_compact_control_at(&v, false, &frames[0], (float)s.tabs[1].x + 4.0F, 36.0F, got) == CONTAINER_COMPACT_CONTROL_TAB + 1
				  && container_compact_control_at(&v, false, &frames[0], (float)s.tabs[1].x + 3.0F, 36.0F, got) == CONTAINER_CONTROL_NONE
				  && container_compact_control_at(&v, false, &frames[0], (float)(s.tabs[1].x + s.tabs[1].w) - 7.0F, 36.0F, got) == CONTAINER_COMPACT_CONTROL_TAB + 1
				  && container_compact_control_at(&v, false, &frames[0], (float)(s.tabs[1].x + s.tabs[1].w) - 6.0F, 36.0F, got) == CONTAINER_CONTROL_NONE,
				  "640x480: row 36, the first drawn row of closed Chest 2: its painted pixels are not exactly its tab");
			struct container_input band = ptr_at(421.0F, 33.0F), face = ptr_at(421.0F, 39.0F);
			step_in(&v, &wc, &c, (struct container_input) {0});
			step_in(&v, &wc, &c, band);
			step_in(&v, &wc, &c, press(band, 0));
			CHECK(v.view == 0 && !c.clicks, "640x480: a rested A at (421,33) -> view %u, %u clicks", v.view, c.clicks);
			step_in(&v, &wc, &c, (struct container_input) {0});
			step_in(&v, &wc, &c, face);
			step_in(&v, &wc, &c, press(face, 0));
			CHECK(v.view == 1 && !c.clicks, "640x480: a rested A at (421,39) on the Chest 2 face -> view %u, %u clicks", v.view, c.clicks);
		}
		CHECK(!c.clicks && !c.closes && !c.drops, "%s %d: a tab probe sent an RPC", tag, W);
		windowc_destroy(&wc);
	}
	frame_w = 640;
	printf("  G2 tab faces: a closed full-screen tab takes clicks on its drawn face only (6 blank rows above it), open + split tabs whole; 640/802, full / P1 / P2, either half\n");
}

/* ==== R: render =========================================================== */
static void test_render(void) {
	section = "R";
	owners_up();
	/* full screen (one hotbar: the live HUD); the split painter is section T */
	for(int H = 480; H <= 480; H += 240)
	for(unsigned owner = 0; owner < 1; owner++)
	for(int k = 0; k < KINDS; k++) {
		bool full = H >= 480;
		const char* tag = full ? "full" : owner ? "split P2" : "split P1";
		int pane_y = full || !owner ? 0 : 240; /* both pane origins */
		struct screen_ingame_hud_layout L;
		screen_ingame_hud_layout(640, H, &L);
		struct rect hearts = {L.hearts.x, L.hearts.y + 9 * GFX_GUI_SCALE + pane_y, L.hearts.width, 9 * GFX_GUI_SCALE};
		struct rect hotbar = {L.hotbar.x, L.hotbar.y + pane_y, L.hotbar.width, L.hotbar.height};
		struct rect strip = {L.row.x, L.row.y + pane_y, L.row.width, L.row.height};
		struct container_compact v;
		struct window_container wc;
		open_kind(&v, &wc, (enum kind)k, 640, H, 6);
		v.menu.sort_owner = &gstate.players[owner];
		size_t size = kind_size((enum kind)k), hot = kind_hotbar((enum kind)k);
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t s = 0; s < size; s++)
			inv->items[s] = (struct item_data) {.id = (uint16_t)(s < hot ? 1 : 3), .count = 1};
		size_t probes[4] = {0, kind_main((enum kind)k), hot + 3, k == LARGE ? 50 : kind_main((enum kind)k) + 26};
		for(int p = 0; p < 4; p++) {
			if(k == LARGE && probes[p] >= 27 && probes[p] < 54 && v.view == 0)
				step_in(&v, &wc, &(struct capture) {0}, (struct container_input) {.page = true});
			focus_set(&v, probes[p]);
			render_at(&v, &wc, owner, 0, pane_y);
			unsigned half = v.view;
			int drawn_items = 0;
			for(size_t d = 0; d < v.count; d++) {
				size_t wire = v.slots[d].slot;
				struct rect e = expected_slot((enum kind)k, 640, H, half, wire);
				e.y += pane_y;
				int extent = container_slot_extent(&v.menu, &v.slots[d]);
				bool live = container_menu_live_index(&v.menu, d) >= 0;
				int bg = count_quads(&texture_gui_crafting, e);
				bool art = k == FURNACE && full && wire < 3; /* the round 4 art's own frames */
				if(live || art)
					CHECK(bg == 0, "%s %s: a box slot background on %s wire %u", tag, kind_name[k], live ? "live" : "art", (unsigned)wire);
				else
					CHECK(bg == 1, "%s %s: wire %u has %d slot backgrounds at its hit bounds %d,%d %d", tag, kind_name[k], (unsigned)wire, bg, e.x, e.y, e.w);
				int inset = live ? 4 : item_inset(extent), id = 0;
				int n = items_at(e.x + inset, e.y + inset, &id);
				CHECK(n == 1 && id == (wire < hot ? 1 : 3), "%s %s: wire %u's item drawn %d time(s) at its cell (id %d)", tag, kind_name[k], (unsigned)wire, n, id);
				drawn_items += n;
			}
			CHECK(nitems == drawn_items, "%s %s: %d items drawn, %d inside cells", tag, kind_name[k], nitems, drawn_items);
			int selectors = 0;
			for(int q = 0; q < nquads; q++) {
				struct rect r = {quads[q].x, quads[q].y, quads[q].w, quads[q].h};
				bool backdrop = !quads[q].textured && r.w >= 640 && r.h >= H;
				bool hud_art = quads[q].textured && (quads[q].tex == &texture_gui_widgets || quads[q].tex == &texture_icons);
				if(quads[q].textured && quads[q].tex == &texture_gui_widgets && r.w == 48 && r.h == 48 && overlap(r, hotbar)) selectors++;
				if(backdrop || hud_art) continue;
				bool in_strip = r.y >= strip.y && r.y + r.h <= strip.y + strip.h;
				CHECK(!overlap(r, hearts) && !overlap(r, hotbar), "%s %s focus %u: a box quad %d,%d %dx%d covers the hearts / hotbar", tag, kind_name[k], (unsigned)probes[p], r.x, r.y, r.w, r.h);
				CHECK(r.x >= 32 && r.x + r.w <= 608 && r.y >= pane_y + MENU_SAFE_OUTER_Y && (in_strip || r.y + r.h <= hearts.y),
					  "%s %s focus %u: quad %d,%d %dx%d leaves the safe area", tag, kind_name[k], (unsigned)probes[p], r.x, r.y, r.w, r.h);
			}
			/* ONE highlight; on a live cell it is the hotbar's own 48 px
			 * selector, and there is no held-slot frame */
			int live_focus = container_menu_live_index(&v.menu, v.menu.selected);
			if(live_focus >= 0)
				CHECK(selectors == 1, "%s %s: %d 48 px frames with the focus on live cell %d", tag, kind_name[k], selectors, live_focus);
			else
				CHECK(selectors == 0, "%s %s: a held-slot frame on the live hotbar while the focus is in the box (%d)", tag, kind_name[k], selectors);
		}
		windowc_destroy(&wc);
	}
	owners_down();
	printf("  R render (full screen): draw == hit bounds, nothing on the hearts / hotbar, live cells drawn by the HUD only, one highlight, no held-slot frame\n");
}

/* ==== F: furnace flame / arrow ============================================ */
static void test_furnace(void) {
	section = "F";
	owners_up();
	/* Beta GuiFurnace: flame = burn * 12 / currentItemBurn (0 -> 200) only
	 * while burning, sprite 14 x (flame + 2); arrow = cook * 24 / 200, width
	 * arrow + 1, drawn always. 2x full screen (art row 12 at y 56) and in a
	 * split pane (r20: art row 16 at y b+37, x 65; lower pane b = 12). */
	struct { int burn, item, cook, flame, arrow; } cases[] = {
		{0, 0, 0, -1, 0}, {800, 1600, 100, 6, 12}, {1600, 1600, 199, 12, 23}, {1, 0, 200, 0, 24},
	};
	for(int H = 240; H <= 480; H += 240)
	for(size_t t = 0; t < sizeof cases / sizeof cases[0]; t++) {
		bool full = H >= 480;
		struct container_compact v;
		struct window_container wc;
		open_kind(&v, &wc, FURNACE, 640, H, 0);
		wc.furnace_burn_time = cases[t].burn;
		wc.furnace_current_item_burn = cases[t].item;
		wc.furnace_cook_time = cases[t].cook;
		render_at(&v, &wc, 0, 0, 0);
		/* split draws the empty flame / arrow first, the sprite over it:
		 * the LAST quad at the place is the sprite */
		int flames = 0, arrows = 0, flame_h = -1, arrow_w = -1;
		for(int q = 0; q < nquads; q++) {
			if(!quads[q].textured || quads[q].tex != &texture_gui_furnace) continue;
			struct rect r = {quads[q].x, quads[q].y, quads[q].w, quads[q].h};
			if(full) {
				if(r.x == 242 && r.w == 28) { flames++; flame_h = r.h; CHECK(r.y + r.h == 56 + 2 * (36 + 14 - 12), "flame bottom %d", r.y + r.h); }
				if(r.x == 288 && r.y == 100 && r.h == 32) { arrows++; arrow_w = r.w; }
			} else {
				/* flame: x 65 + (56 - 40) * 2, bottom (12 + 37) + (36 + 14 - 16) * 2;
				 * arrow: x 65 + (79 - 40) * 2, y (12 + 37) + (34 - 16) * 2 */
				if(r.x == 97 && r.w == 28) { flames++; flame_h = r.h; CHECK(r.y + r.h == 49 + 68, "split flame bottom %d", r.y + r.h); }
				if(r.x == 143 && r.y == 85 && r.h == 32) { arrows++; arrow_w = r.w; }
				if(r.w == 220) CHECK(r.x == 65 && r.y == 49 && r.h == 112, "split furnace art at %d,%d %dx%d, the picture has 65,49 220x112", r.x, r.y, r.w, r.h);
			}
		}
		int want_flame = cases[t].flame < 0 ? -1 : (cases[t].flame + 2) * 2;
		int want_arrow = (cases[t].arrow + 1) * 2;
		CHECK(cases[t].flame < 0 ? flames == 0 : flames == 1 && flame_h == want_flame, "%s case %u: flame drawn %d time(s) %d tall, want %d",
			  full ? "full" : "split", (unsigned)t, flames, flame_h, want_flame);
		CHECK(arrows == 1 && arrow_w == want_arrow, "%s case %u: arrow drawn %d time(s) %d wide, want %d", full ? "full" : "split", (unsigned)t, arrows, arrow_w, want_arrow);
		windowc_destroy(&wc);
	}
	owners_down();
	printf("  F furnace: flame and arrow at 0, mid and full follow GuiFurnace's formulas (full 2x art, split)\n");
}

/* ==== S: split safe area ================================================== */
static void test_split_safe(void) {
	section = "S";
	for(unsigned pane = 0; pane < 2; pane++)
	for(int k = 0; k < KINDS; k++) {
		struct container_compact v;
		struct window_container wc;
		open_kind_pane(&v, &wc, (enum kind)k, 640, 0, pane);
		v.menu.sort_owner = &gstate.players[pane == CONTAINER_COMPACT_PANE_UPPER ? 0 : 1];
		const char* tag = pane == CONTAINER_COMPACT_PANE_UPPER ? "upper" : "lower";
		int b = pane_b(pane);
		struct gutil_button_bounds box[2], notice;
		int boxes = container_compact_boxes(&v, box);
		CHECK(boxes == 2, "%s %s: %d boxes", kind_name[k], tag, boxes);
		/* a split box may use rows b .. b+171 and columns 32 .. 607 */
		for(int n = 0; n < boxes; n++)
			CHECK(box[n].y >= b && box[n].y + box[n].height <= b + 172 && box[n].x >= 32 && box[n].x + box[n].width <= 608,
				  "%s %s box %d %d,%d %dx%d leaves rows %d..%d / columns 32..607", kind_name[k], tag, n, box[n].x, box[n].y, box[n].width, box[n].height, b, b + 171);
		CHECK(box[0].x + box[0].width <= box[1].x, "%s: the boxes overlap", kind_name[k]);
		for(size_t d = 0; d < v.count; d++) {
			int e = container_slot_extent(&v.menu, &v.slots[d]);
			bool storage = v.slots[d].slot < v.main_base;
			const struct gutil_button_bounds* home = &box[storage ? 0 : 1];
			CHECK(v.slots[d].x >= home->x + 4 && v.slots[d].x + e <= home->x + home->width - 4 && v.slots[d].y >= home->y + 20
				  && v.slots[d].y + e <= home->y + home->height - 4, "%s %s wire %u at %d,%d is not inside its box under the title row", kind_name[k], tag, (unsigned)v.slots[d].slot, v.slots[d].x, v.slots[d].y);
			/* the highlight (gutil_slot_frame) stays on the pane's safe rows */
			struct gutil_button_bounds f = gutil_slot_frame_bounds(v.slots[d].x, v.slots[d].y, e);
			CHECK(f.y >= b && f.y + f.height <= b + 172 && f.x >= 32 && f.x + f.width <= 608, "%s %s wire %u: the highlight %d,%d %dx%d leaves the pane's safe rows",
				  kind_name[k], tag, (unsigned)v.slots[d].slot, f.x, f.y, f.width, f.height);
		}
		container_compact_notice_bounds(&v, &wc, 1000, &notice);
		CHECK(notice.width > 0 && notice.y >= b && notice.x >= box[1].x && notice.x + notice.width <= box[1].x + box[1].width,
			  "%s %s: the controller notice %d,%d %dx%d leaves the Inventory box", kind_name[k], tag, notice.x, notice.y, notice.width, notice.height);
		for(size_t d = 0; d < v.count; d++)
			if(v.slots[d].slot >= v.main_base)
				CHECK(notice.y + notice.height <= v.slots[d].y, "%s %s: the notice covers wire %u", kind_name[k], tag, (unsigned)v.slots[d].slot);
		windowc_destroy(&wc);
	}
	printf("  S split safe area: both boxes, cells, highlight and notice inside rows b..b+171 and the side margins, both panes\n");
}

/* ==== T: the r20 split pictures =========================================== */
static int count_plain(struct rect r) {
	int n = 0;
	for(int k = 0; k < nquads; k++)
		n += !quads[k].textured && quads[k].x == r.x && quads[k].y == r.y && quads[k].w == r.w && quads[k].h == r.h;
	return n;
}
static void test_r20(void) {
	section = "T";
	owners_up();
	for(int W = 640; W <= 802; W += 162)
	for(unsigned pane = 0; pane < 2; pane++)
	for(int k = 0; k < KINDS; k++) {
		int ox = (W - 640) / 2, b = pane_b(pane);
		unsigned owner = pane == CONTAINER_COMPACT_PANE_UPPER ? 0 : 1;
		int pane_y = owner ? 240 : 0; /* where main.c puts that pane */
		char tag[48];
		snprintf(tag, sizeof tag, "%s %d %s", kind_name[k], W, owner ? "P2 lower" : "P1 upper");
		struct container_compact v;
		struct window_container wc;
		frame_w = W;
		open_kind_pane(&v, &wc, (enum kind)k, W, 6, pane);
		v.menu.sort_owner = &gstate.players[owner];
		size_t size = kind_size((enum kind)k), hot = kind_hotbar((enum kind)k), main = kind_main((enum kind)k);
		CHECK(container_compact_pane_base(&v) == b, "%s: pane base %d, want %d", tag, container_compact_pane_base(&v), b);
		/* (1) the two boxes: {33, b+7, 284, 158} and {323, b+7, 284, 158} */
		struct gutil_button_bounds box[2] = {{0}};
		int boxes = container_compact_boxes(&v, box);
		CHECK(boxes == 2 && box[0].x == ox + 33 && box[0].y == b + 7 && box[0].width == 284 && box[0].height == 158
			  && box[1].x == ox + 323 && box[1].y == b + 7 && box[1].width == 284 && box[1].height == 158,
			  "%s: %d boxes %d,%d %dx%d / %d,%d %dx%d, the picture has %d,%d 284x158 / %d,%d 284x158", tag, boxes,
			  box[0].x, box[0].y, box[0].width, box[0].height, box[1].x, box[1].y, box[1].width, box[1].height, ox + 33, b + 7, ox + 323, b + 7);
		/* (2) every descriptor at its picture cell, wire ids unchanged; the
		 * hotbar row is the view's last 9 descriptors = the menu's live row */
		CHECK(v.count == (k == FURNACE ? 39u : 63u) && v.menu.live_count == 9 && v.menu.live_first == v.count - 9,
			  "%s: %u descriptors, live %u from %u", tag, (unsigned)v.count, v.menu.live_count, (unsigned)v.menu.live_first);
		CHECK(focus_wire(&v) == hot + 6, "%s opens on wire %u, not the held hotbar slot %u", tag, (unsigned)focus_wire(&v), (unsigned)(hot + 6));
		for(unsigned half = 0; half < (k == LARGE ? 2u : 1u); half++) {
			if(half) step_in(&v, &wc, &(struct capture) {0}, (struct container_input) {.page = true});
			for(size_t d = 0; d < v.count; d++) {
				size_t wire = v.slots[d].slot;
				struct rect e = r20_slot((enum kind)k, W, half, wire, pane);
				int extent = container_slot_extent(&v.menu, &v.slots[d]);
				CHECK(wire < size && e.w && v.slots[d].x == e.x && v.slots[d].y == e.y && extent == e.w,
					  "%s half %u wire %u at %d,%d size %d, the picture has %d,%d size %d", tag, half, (unsigned)wire, v.slots[d].x, v.slots[d].y, extent, e.x, e.y, e.w);
				CHECK((container_menu_live_index(&v.menu, d) >= 0) == (wire >= hot), "%s: wire %u live flag", tag, (unsigned)wire);
			}
			if(k == LARGE) {
				struct menu_tab_strip s = strip_of(&v);
				CHECK(s.count == 2 && s.active == (int)half && s.tabs[0].x == ox + 254 && s.tabs[0].y == b + 9 && s.tabs[0].w == 26 && s.tabs[0].h == 17
					  && s.tabs[1].x == ox + 282 && s.tabs[1].y == b + 9 && s.tabs[1].w == 26 && s.tabs[1].h == 17,
					  "%s half %u: tabs %d,%d %dx%d / %d,%d (active %d), the picture has %d,%d 26x17 / %d,%d", tag, half,
					  s.tabs[0].x, s.tabs[0].y, s.tabs[0].w, s.tabs[0].h, s.tabs[1].x, s.tabs[1].y, s.active, ox + 254, b + 9, ox + 282, b + 9);
			}
		}
		if(k == LARGE) step_in(&v, &wc, &(struct capture) {0}, (struct container_input) {.previous = true});
		/* (3) the name strip {40, b+121, 270, 30} (chests), the hint band */
		struct gutil_button_bounds strip = container_compact_split20_name(&v), band = container_compact_split20_band(&v);
		if(k == FURNACE)
			CHECK(strip.width == 0, "%s: a name strip %d wide (the furnace's name is in its title row)", tag, strip.width);
		else
			CHECK(strip.x == ox + 40 && strip.y == b + 121 && strip.width == 270 && strip.height == 30,
				  "%s: name strip %d,%d %dx%d, the picture has %d,%d 270x30", tag, strip.x, strip.y, strip.width, strip.height, ox + 40, b + 121);
		struct gutil_button_bounds want_band = r20_band(W, pane);
		CHECK(container_compact_split20(&v) && band.x == want_band.x && band.y == want_band.y && band.width == 576 && band.height == 28,
			  "%s: hint band %d,%d %dx%d, want %d,%d 576x28", tag, band.x, band.y, band.width, band.height, want_band.x, want_band.y);
		/* (4) the words, in order, for every controller family: Move, Pick,
		 * Quick move (Large Chest: Chest 1 / 2), Close -- max 4; glyphs on
		 * rows b+178 .. b+201; the pointer's control is the drawn cell */
		for(int fam = 0; fam < 3; fam++) {
			struct input_player_frame f;
			make_frame(&f, fam);
			static const char* const words[2][4] = {{"Move", "Pick", "Quick move", "Close"}, {"Move", "Pick", "Chest 1 / 2", "Close"}};
			struct gutil_hint_row row;
			enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
			int n = container_row_layout_band(k == FURNACE ? CONTAINER_ROW_MACHINE : CONTAINER_ROW_STORAGE, false, k == LARGE,
				"Chest 1 / 2", &f, want_band, true, &row, actions);
			CHECK(n == 4 && row.glyph_y == b + 178 && row.fits && !row.labels_dropped, "%s family %d: %d hints, glyphs at row %d (want 4 at %d)", tag, fam, n, row.glyph_y, b + 178);
			for(int c = 0; c < n && c < 4; c++) {
				CHECK(!strcmp(row.cells[c].label, words[k == LARGE][c]), "%s family %d: hint %d reads '%s', the picture has '%s'", tag, fam, c, row.cells[c].label, words[k == LARGE][c]);
				enum container_row_action got[CONTAINER_ROW_LOCKED_ITEMS];
				int at = container_compact_control_at(&v, false, &f, row.cells[c].rect.x + 3.0F, row.cells[c].rect.y + 3.0F, got);
				if(c == 0)
					CHECK(at == CONTAINER_CONTROL_NONE, "%s family %d: the Move legend is a pointer control (%d)", tag, fam, at);
				else
					CHECK(at >= CONTAINER_COMPACT_CONTROL_ROW && at < CONTAINER_COMPACT_CONTROL_PREV && got[at] == actions[row.cells[c].item],
						  "%s family %d: the pointer on '%s' is control %d", tag, fam, row.cells[c].label, at);
			}
			/* the old place of the row (the gameplay hint strip) is dead */
			struct gutil_button_bounds old = screen_ingame_row_band(W, 240);
			if(old.y + old.height <= band.y || old.y >= band.y + band.height) {
				enum container_row_action got[CONTAINER_ROW_LOCKED_ITEMS];
				CHECK(container_compact_control_at(&v, false, &f, (float)(W / 2), old.y + 14.0F, got) == CONTAINER_CONTROL_NONE,
					  "%s family %d: a control outside the hint band", tag, fam);
			}
		}
		/* (5) the painter: the two boxes, every cell's background and item at
		 * its hit bounds (the in-box hotbar row too; the furnace art has its
		 * own three frames), the name strip, ONE highlight at the focused
		 * cell, no HUD hotbar / hearts, nothing outside the pane's rows */
		struct inventory* inv = windowc_get_latest(&wc);
		for(size_t n = 0; n < size; n++)
			inv->items[n] = (struct item_data) {.id = (uint16_t)(n < hot ? 1 : 3), .count = 1};
		size_t probes[3] = {0, main + 13, hot + 3};
		for(int p = 0; p < 3; p++) {
			focus_set(&v, probes[p]);
			render_at(&v, &wc, owner, 0, pane_y);
			for(int n = 0; n < 2; n++)
				/* SPLITINV-MATCH: the box is Beta's container frame; its body is
				 * the outline quad over the full width, 6 rows in from top and
				 * bottom (GUTIL_CARD_FRAME_BODY), and nothing is painted over
				 * the whole bounds any more (the corners are notched) */
				CHECK(count_plain((struct rect) {box[n].x, box[n].y + pane_y + GUTIL_CARD_FRAME_BODY, box[n].width, box[n].height - 2 * GUTIL_CARD_FRAME_BODY}) == 1
					  && count_plain((struct rect) {box[n].x, box[n].y + pane_y, box[n].width, box[n].height}) == 0, "%s: box %d is not drawn at its bounds", tag, n);
			int drawn = 0;
			for(size_t d = 0; d < v.count; d++) {
				size_t wire = v.slots[d].slot;
				struct rect e = r20_slot((enum kind)k, W, 0, wire, pane);
				e.y += pane_y;
				bool art = k == FURNACE && wire < 3;
				int bg = count_quads(&texture_gui_crafting, e);
				CHECK(bg == (art ? 0 : 1), "%s: wire %u has %d slot backgrounds at %d,%d %d", tag, (unsigned)wire, bg, e.x, e.y, e.w);
				int id = 0, inset = item_inset(e.w);
				int n = items_at(e.x + inset, e.y + inset, &id);
				CHECK(n == 1 && id == (wire < hot ? 1 : 3), "%s: wire %u's item drawn %d time(s) at its cell (id %d)", tag, (unsigned)wire, n, id);
				drawn += n;
			}
			CHECK(nitems == drawn, "%s: %d items drawn, %d inside cells", tag, nitems, drawn);
			if(k != FURNACE)
				CHECK(count_plain((struct rect) {ox + 40, pane_y + b + 121, 270, 30}) == 1, "%s: the name strip is not drawn at %d,%d 270x30", tag, ox + 40, pane_y + b + 121);
			else
				CHECK(count_quads(&texture_gui_furnace, (struct rect) {ox + 65, pane_y + b + 37, 220, 112}) == 1, "%s: the furnace art is not at %d,%d 220x112", tag, ox + 65, pane_y + b + 37);
			struct rect sel = r20_slot((enum kind)k, W, 0, probes[p], pane);
			struct gutil_button_bounds fb = gutil_slot_frame_bounds(sel.x, sel.y + pane_y, sel.w);
			int frames_drawn = 0, hud = 0, outside = 0;
			for(int q = 0; q < nquads; q++) {
				struct rect r = {quads[q].x, quads[q].y, quads[q].w, quads[q].h};
				bool backdrop = !quads[q].textured && r.w >= W && r.h >= 240;
				if(quads[q].textured && quads[q].tex == &texture_gui_widgets) {
					if(r.x == fb.x && r.y == fb.y && r.w == fb.width && r.h == fb.height) frames_drawn++;
					else hud++;
				}
				hud += quads[q].textured && quads[q].tex == &texture_icons;
				if(!backdrop && (r.x < ox + 32 || r.x + r.w > ox + 608 || r.y < pane_y + b || r.y + r.h > pane_y + b + 204)) outside++;
			}
			CHECK(frames_drawn == 1, "%s focus %u: %d highlights at the focused cell", tag, (unsigned)probes[p], frames_drawn);
			CHECK(hud == 0, "%s focus %u: %d HUD hotbar / hearts quads in a split container", tag, (unsigned)probes[p], hud);
			CHECK(outside == 0, "%s focus %u: %d quads outside columns %d..%d / rows %d..%d", tag, (unsigned)probes[p], outside, ox + 32, ox + 607, pane_y + b, pane_y + b + 203);
		}
		windowc_destroy(&wc);
	}
	frame_w = 640;
	/* (6) a click on the in-box hotbar row predicts into the open window and
	 * the row shows it at once; accepted keeps it and mirrors window 0, a
	 * refusal shows the window as it stands (never window 0's copy) */
	for(int reject = 0; reject < 2; reject++)
	for(int k = 0; k < KINDS; k++) {
		struct window_container wc;
		struct container_compact v;
		uint8_t window = k == FURNACE ? WINDOWC_FURNACE : WINDOWC_CHEST;
		open_kind_pane(&v, &wc, (enum kind)k, 640, 0, CONTAINER_COMPACT_PANE_UPPER);
		v.menu.sort_owner = &gstate.players[0];
		struct client_session session = {.local_player = &body[0], .visible_window = window};
		session.windows[WINDOWC_INVENTORY] = &inv_window[0];
		session.windows[window] = &wc;
		size_t hot = kind_hotbar((enum kind)k), main = kind_main((enum kind)k);
		windowc_get_latest(&wc)->items[main] = (struct item_data) {.id = 7, .count = 3};
		struct capture c = {0};
		focus_set(&v, main);
		container_compact_step(&v, &wc, window, &(struct container_input) {.pick = true}, .016F, capture_send, &c);
		struct client_rpc reply = {.type = CRPC_WINDOW_TRANSACTION, .payload.window_transaction = {
			.window = window, .action_id = c.last.payload.window_click.action_id, .accepted = true}};
		assert(client_session_window_reply(&session, &reply));
		focus_set(&v, hot + 2);
		container_compact_step(&v, &wc, window, &(struct container_input) {.pick = true}, .016F, capture_send, &c);
		CHECK(c.clicks == 2 && c.last.payload.window_click.slot == hot + 2, "%s split: the place went to slot %u", kind_name[k], (unsigned)c.last.payload.window_click.slot);
		focus_set(&v, main + 1);
		render_at(&v, &wc, 0, 0, 0);
		struct rect cell = r20_slot((enum kind)k, 640, 0, hot + 2, CONTAINER_COMPACT_PANE_UPPER);
		int id = 0;
		CHECK(items_at(cell.x + 2, cell.y + 2, &id) == 1 && id == 7, "%s split: the predicted place is not on the box's hotbar row (id %d)", kind_name[k], id);
		reply.payload.window_transaction.action_id = c.last.payload.window_click.action_id;
		reply.payload.window_transaction.accepted = !reject;
		assert(client_session_window_reply(&session, &reply));
		render_at(&v, &wc, 0, 0, 0);
		id = 0;
		int n = items_at(cell.x + 2, cell.y + 2, &id);
		struct item_data mirror = windowc_get_latest(&inv_window[0])->items[INVENTORY_SLOT_HOTBAR + 2];
		if(!reject) {
			CHECK(n == 1 && id == 7, "%s split accepted: the hotbar row shows %d item(s), id %d", kind_name[k], n, id);
			CHECK(mirror.id == 7 && mirror.count == 3, "%s split accepted: window 0's hotbar 2 is %u x%u", kind_name[k], mirror.id, mirror.count);
		} else {
			struct item_data now;
			bool has = inventory_get_slot(windowc_get_latest(&wc), hot + 2, &now);
			CHECK(wc.correction_pending, "%s split rejected: no correction pending", kind_name[k]);
			CHECK(has ? (n == 1 && id == now.id) : n == 0, "%s split rejected: the hotbar row shows id %d, the window holds %d", kind_name[k], n ? id : -1, has ? now.id : -1);
			CHECK(mirror.id != 7, "%s split rejected: window 0 mirrored a refused click (id %u)", kind_name[k], mirror.id);
		}
		session.windows[window] = NULL;
		session.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		windowc_get_latest(&inv_window[0])->items[INVENTORY_SLOT_HOTBAR + 2] = (struct item_data) {.id = 5, .count = 1};
	}
	owners_down();
	printf("  T r20 split pictures: boxes, cells, in-box hotbar row, tabs, name strip, hint band + words (3 families), painter == hit bounds, one highlight, no HUD, 640/802, both panes; hotbar-row click accepted / rejected\n");
}

/* W  DESIGN-BUILD 11-22 wave 2 (plan R2.6, "re-pinned only"): the full-screen
 *    chest, Large Chest and furnace keep "Close" as their LAST hint -- the
 *    lock rule (Close for a container). The r6 / r4 pictures say "Back"
 *    (AUDIT-B, chest single / furnace single: SMALL DIFFS); the rule wins and
 *    no cell reads "Back". Nothing changed in the product for this. */
static void test_full_words(void) {
	section = "W";
	for(int machine = 0; machine < 2; machine++)
		for(int paged = 0; paged < 2; paged++)
			for(int held = 0; held < 2; held++)
				for(int fam = 0; fam < 3; fam++) {
					struct input_player_frame f;
					make_frame(&f, fam);
					struct gutil_hint_row row;
					enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
					int n = container_row_layout_locked(machine ? CONTAINER_ROW_MACHINE : CONTAINER_ROW_STORAGE,
						held, paged, &f, 0, 0, 640, 480, &row, actions);
					CHECK(n >= 2 && n <= 5 && !strcmp(row.cells[n - 1].label, "Close"),
						"full %s paged %d held %d family %d: %d hints, the last reads '%s' (want Close)",
						machine ? "furnace" : "chest", paged, held, fam, n, n > 0 ? row.cells[n - 1].label : "");
					for(int c = 0; c < n; c++)
						CHECK(strcmp(row.cells[c].label, "Back"), "full %s: hint %d reads Back", machine ? "furnace" : "chest", c);
				}
}

/* I  pack material (lane 3's plan A; lead 2026-11-22): on a pack whose box is
 *    dark the material's ink is white, so text on the kit's box must be drawn
 *    with the material's ink, never a literal dark grey. The Isabella II
 *    fixture = the neutral material with the values lane 3 pins for that pack
 *    (test_ui_lock_pack_material D / G: panel 115,115,115, ink white). Every
 *    chest / Large Chest / furnace view, full screen and both split panes:
 *    no glyph is drawn in Beta's dark 0x40, and the titles are white. */
static void test_isabella_ink(void) {
	section = "I";
	owners_up();
	struct menu_material m;
	menu_material_neutral(&m);
	memset(m.panel, 115, 3);
	memset(m.tab_open, 115, 3);
	memset(m.ink, 255, 3);
	menu_material_set(&m);
	for(int h = 0; h < 3; h++)
		for(int k = 0; k < KINDS; k++) {
			struct container_compact v;
			struct window_container wc;
			if(h == 0) open_kind(&v, &wc, (enum kind)k, 640, 480, 6);
			else open_kind_pane(&v, &wc, (enum kind)k, 640, 6, h == 1 ? CONTAINER_COMPACT_PANE_UPPER : CONTAINER_COMPACT_PANE_LOWER);
			v.menu.sort_owner = &gstate.players[0];
			windowc_get_latest(&wc)->items[0] = (struct item_data) {.id = 1, .count = 1};
			focus_set(&v, 0);
			render_at(&v, &wc, 0, 0, 0);
			int dark = 0, white = 0;
			for(int q = 0; q < nquads; q++) {
				if(!quads[q].textured || quads[q].tex == &texture_gui_crafting) continue;
				if(quads[q].r == 64 && quads[q].g == 64 && quads[q].b == 64) dark++;
				if(quads[q].r == 255 && quads[q].g == 255 && quads[q].b == 255 && quads[q].w <= 16) white++;
			}
			CHECK(dark == 0 && white > 0, "%s %s on the Isabella material: %d glyph(s) in dark 0x40, %d white",
				h ? "split" : "full", kind_name[k], dark, white);
			windowc_destroy(&wc);
		}
	menu_material_set(NULL);
	owners_down();
}

/* D  review round 1 (Astra): the FULL-SCREEN chest, Large Chest (both halves),
 *    furnace (lit, cooking) and dispenser are NOT changed by DESIGN-BUILD
 *    11-22 lane 1 (plan: "full chest / furnace / dispenser layouts (digests
 *    stay)"). Proof: a digest of the whole render -- every bind, switch, quad
 *    batch and item icon, at 640 and 802, with a stack in the focused slot and
 *    on the cursor -- pinned to the values this very section prints when it is
 *    built against lane 3's b220ce7d3 product sources (lane 1's base), run
 *    log merge/lane1/BASE13-digest-storage-output.log. Equal = the same draw
 *    calls with the same numbers, in the same order.
 *    Also printed, not pinned (blocker 4): the per-frame draw counts of those
 *    views and of the SPLIT chest / Large Chest / furnace / dispenser, to
 *    compare base and tip. */
#ifndef DIGEST_D_PINS
/* printed by this section on b220ce7d3's product sources (BASE13-digest-storage-output.log):
 * chest, Large Chest 1, Large Chest 2, furnace, dispenser at 640, then at 802 */
/* SPLITINV-MATCH (2026-11-23, maintainer: "the edges of the design do not
 * match") re-pinned BY DESIGN: gutil_light_card now paints Beta's container
 * frame as the approved pictures draw it (notched 1-unit outline, 2-unit light
 * band top / left, 2-unit shadow band bottom / right; 18 quads for 4), joined
 * tabs are that frame's top, the inset strip has the slot art's two corner
 * units. Pixel proof against the r20 renderer: merge/SPLITINV-MATCH-RESULT.md.
 * Full-screen storage digests (chest, Large Chest 1 / 2, furnace, dispenser at
 * 640 then 802), old: 0xf34dc1fe 0x1c37e9d3 0xa4cd948c 0x350bf9ae 0x49868cf2 0x2622e54d 0xe9757c04 0x913d2243 0x1b9ce03e 0x7862491a */
/* SPLITINV-MATCH round 2 (2026-11-23, lead: "the design is the target")
 * re-pinned BY DESIGN: the locked menu hint row has the approved pictures'
 * spacing (glyph pitch + 2, word 6 px after the glyph, hints 22 px apart,
 * centred as the picture), and an empty armour slot's outline is drawn in the
 * pack art's own colour (it was tinted 66/255).
 * Full-screen storage digests (chest, Large Chest 1 / 2, furnace, dispenser at
 * 640 then 802), old: 0xf30a326e 0x6b1d254b 0x5bf09a1c 0x6ec8e19a 0x7d10b802 0x81a064e1 0x9e349934 0x56580253 0xcec63f8a 0x53728a2e */
/* Milestone 2 #66 (2026-12-04, maintainer: "Wire up and polish existing source/item/inventory_sort.c")
 * re-pinned BY DESIGN: wooden single & large chests now render the non-overlapping Sort entry
 * button in the header; furnace (indices 3, 8) and dispenser (indices 4, 9) are byte-identical.
 * old -> new (wooden chests only): 0x188310ce->0x2a14915b, 0x2569f2db->0x3a3b6fd6,
 * 0xd191adac->0xe2428561, 0x4680e181->0xc619f2a4, 0x2d235dc4->0x0778ff91, 0x4f4a09c3->0x329f7c96 */
#define DIGEST_D_PINS 	{0x2a14915b, 0x3a3b6fd6, 0xe2428561, 0x61cbe5ea, 0x1db85d22, 	 0xc619f2a4, 0x0778ff91, 0x329f7c96, 0x3ba185ca, 0x8d439f8e}
#endif
static void test_digest(void) {
	section = "D";
	owners_up();
	static const uint32_t pins[10] = DIGEST_D_PINS;
	int n = 0;
	for(int H = 480; H >= 240; H -= 240)
		for(int W = 640; W <= 802; W += 162)
			for(int k = 0; k < 5; k++) {
				/* 0 chest, 1 Large Chest half 1, 2 half 2, 3 furnace, 4 dispenser */
				static const char* const names[5] = {"chest", "Large Chest 1", "Large Chest 2", "furnace", "dispenser"};
				enum window_type type = k == 3 ? WINDOW_TYPE_FURNACE : k == 4 ? WINDOW_TYPE_DISPENSER : WINDOW_TYPE_CHEST;
				size_t size = k == 0 ? 63 : k < 3 ? 90 : k == 3 ? 39 : 45;
				struct container_compact v;
				struct window_container wc;
				assert(windowc_create(&wc, type, size));
				bool opened = container_compact_open(&v, type, size, 6, W, H);
				assert(opened && v.active);
				v.menu.sort_owner = &gstate.players[0];
				struct inventory* inv = windowc_get_latest(&wc);
				for(size_t s = 0; s < size; s++)
					if(s % 3 != 2)
						inv->items[s] = (struct item_data) {.id = (uint16_t)(1 + s % 5), .count = (uint8_t)(1 + s % 40)};
				inv->picked_item = (struct item_data) {.id = 4, .count = 7};
				if(k == 3) {
					wc.furnace_burn_time = 120;
					wc.furnace_current_item_burn = 200;
					wc.furnace_cook_time = 90;
				}
				if(k == 2)
					step_in(&v, &wc, &(struct capture) {0}, (struct container_input) {.page = true});
				focus_set(&v, k == 2 ? 30 : 1);
				struct container_glyphs g;
				container_compact_player_glyphs(&g, &frames[0]);
				frame_w = W;
				frame_h = H;
				digest_value = 2166136261u;
				digest_seen_n = 0;
				dcount_calls = dcount_quads = dcount_binds = dcount_items = 0;
				tex_on = true;
				digesting = true;
				container_compact_render(&v, &wc, 0, 0, &g);
				digesting = false;
				frame_w = 640;
				frame_h = 480;
				printf("  COUNT %s %s w%d: %u draw calls, %u quads, %u item icons, %u texture binds\n",
					H >= 480 ? "full" : "split", names[k], W, dcount_calls, dcount_quads, dcount_items, dcount_binds);
				if(H >= 480 && W == 640 + 162 * (n >= 5) && n < 10) {
					printf("  DIGEST full %s w%d 0x%08x\n", names[k], W, (unsigned)digest_value);
					if(n < 10 && pins[0])
						CHECK(digest_value == pins[n], "full %s w%d changed against b220ce7d3: 0x%08x, pinned 0x%08x",
							names[k], W, (unsigned)digest_value, (unsigned)pins[n]);
					n++;
				}
				windowc_destroy(&wc);
			}
	owners_down();
}

/* ==== U: Sort UI on locked chests & recipe_station inventory ============== */
static void test_sort_ui(void) {
	section = "U";
	owners_up();
	enum container_row_action got[CONTAINER_ROW_LOCKED_ITEMS];
	for(int W = 640; W <= 802; W += 162)
	for(int mode = 0; mode < 3; mode++) /* 0 full, 1 split P1 upper, 2 split P2 lower */
	for(int k = 0; k < KINDS; k++) {
		bool full = mode == 0;
		unsigned owner = mode == 2 ? 1u : 0u;
		unsigned pane = mode == 1 ? CONTAINER_COMPACT_PANE_UPPER : CONTAINER_COMPACT_PANE_LOWER;
		int ox = (W - 640) / 2;
		int b = full ? 0 : pane_b(pane);
		int pane_y = full || !owner ? 0 : 240;
		struct container_compact v;
		struct window_container wc;
		frame_w = W;
		frame_h = full ? 480 : 240;
		if(full) open_kind(&v, &wc, (enum kind)k, W, 480, 0);
		else open_kind_pane(&v, &wc, (enum kind)k, W, 0, pane);
		v.menu.sort_owner = &gstate.players[owner];
		if(k == FURNACE) {
			CHECK(v.menu.sort_entry_w == 0 && !container_menu_sort_enabled(&v.menu, &wc),
				  "furnace must not expose Sort UI");
			windowc_destroy(&wc);
			continue;
		}
		struct gutil_button_bounds box[2] = {{0}}, entry = {0}, popup = {0};
		assert(container_compact_boxes(&v, box) >= 1);
		container_menu_sort_entry_bounds(&v.menu, &wc, 0, 0, &entry);
		CHECK(entry.width > 0 && entry.height > 0, "chest Sort entry empty");
		/* Entry stays inside box[0] header, clear of title, tabs and every slot. */
		CHECK(entry.x >= box[0].x + 4 && entry.x + entry.width <= box[0].x + box[0].width - 4
			  && entry.y >= box[0].y + 2 && entry.y + entry.height <= box[0].y + (full ? 34 : 20),
			  "%s mode %d w%d: Sort entry %d,%d %dx%d leaves box[0] header",
			  kind_name[k], mode, W, entry.x, entry.y, entry.width, entry.height);
		struct rect er = {entry.x, entry.y, entry.width, entry.height};
		int title_x = box[0].x + (full ? 16 : 9);
		int title_y = box[0].y + (full ? 12 : 5);
		int title_sz = full ? 16 : 14;
		struct rect tr = {title_x, title_y, gutil_font_width(k == LARGE ? "Large Chest" : "Chest", title_sz), title_sz};
		CHECK(!overlap(er, tr), "%s mode %d: Sort entry overlaps title", kind_name[k], mode);
		if(k == LARGE) {
			struct menu_tab_strip s = strip_of(&v);
			for(int t = 0; t < s.count; t++) {
				struct rect tabr = {s.tabs[t].x, s.tabs[t].y, s.tabs[t].w, s.tabs[t].h};
				CHECK(!overlap(er, tabr), "%s mode %d: Sort entry overlaps tab %d", kind_name[k], mode, t);
			}
		}
		for(size_t d = 0; d < v.count; d++) {
			int e = container_slot_extent(&v.menu, &v.slots[d]);
			struct rect sr = {v.slots[d].x, v.slots[d].y, e, e};
			CHECK(!overlap(er, sr), "%s mode %d: Sort entry overlaps slot %u", kind_name[k], mode, (unsigned)d);
		}
		/* Control hit-test and Card 02 settled-pointer rule on Sort entry. */
		float sx = entry.x + entry.width * 0.5F, sy = entry.y + entry.height * 0.5F;
		CHECK(container_compact_control_at(&v, false, &frames[owner], sx, sy, got) == CONTAINER_COMPACT_CONTROL_SORT,
			  "%s mode %d: pointer on Sort entry did not hit CONTROL_SORT", kind_name[k], mode);
		struct capture c = {0};
		struct container_input on_sort = ptr_at(sx, sy);
		step_in(&v, &wc, &c, press(on_sort, 0)); /* arrival frame: must NOT open */
		CHECK(!v.menu.sort_open && !c.clicks, "%s mode %d: arrival-frame A opened Sort", kind_name[k], mode);
		step_in(&v, &wc, &c, on_sort); /* rested one full frame */
		step_in(&v, &wc, &c, press(on_sort, 0)); /* fresh A: opens Sort */
		CHECK(v.menu.sort_open && !c.clicks, "%s mode %d: rested A on Sort did not open popup", kind_name[k], mode);
		/* Popup stays inside safe columns and above hearts (full) / hint row (split). */
		container_menu_sort_popup_bounds(&v.menu, &wc, 0, 0, W, full ? 480 : 240, &popup);
		CHECK(popup.x >= ox + 32 && popup.x + popup.width <= ox + 608,
			  "%s mode %d w%d: Sort popup x %d..%d leaves safe margins", kind_name[k], mode, W, popup.x, popup.x + popup.width);
		if(full) {
			struct screen_ingame_hud_layout H;
			screen_ingame_hud_layout(W, 480, &H);
			CHECK(popup.y >= MENU_SAFE_OUTER_Y && popup.y + popup.height <= H.hearts.y,
				  "%s full: Sort popup y %d..%d covers HUD hearts (%d)", kind_name[k], popup.y, popup.y + popup.height, H.hearts.y);
		} else {
			struct gutil_button_bounds band = container_compact_split20_band(&v);
			CHECK(popup.y >= b && popup.y + popup.height <= band.y,
				  "%s split: Sort popup y %d..%d covers hint band (%d)", kind_name[k], popup.y, popup.y + popup.height, band.y);
		}
		/* Render while sort_open: zero widget quads in split, popup inside safe area,
		 * blending restored to MODE_BLEND (never leaked MODE_OFF into font/glyphs/caller),
		 * and every modal button fits strictly inside the card inner panel (6 px bevel). */
		blend_now = MODE_BLEND;
		render_at(&v, &wc, owner, 0, pane_y);
		CHECK(blend_now == MODE_BLEND,
			  "%s mode %d: Sort modal leaked gfx_blending(MODE_OFF) to caller", kind_name[k], mode);
		{
			int modal_unblended = 0;
			int max_modal_btn_bottom = 0;
			int py0 = popup.y + pane_y;
			int want_btn_h = full ? 28 : 24;
			for(int q = 0; q < nquads; q++) {
				if(quads[q].textured
				   && (quads[q].tex == &texture_font
					   || quads[q].tex == &texture_controls
					   || quads[q].tex == &texture_approved_controls)
				   && quads[q].x >= popup.x && quads[q].x + quads[q].w <= popup.x + popup.width
				   && quads[q].y >= py0 && quads[q].y + quads[q].h <= py0 + popup.height
				   && quads[q].blend != MODE_BLEND)
					modal_unblended++;
				if(!quads[q].textured && quads[q].h == want_btn_h
				   && quads[q].x >= popup.x && quads[q].x + quads[q].w <= popup.x + popup.width
				   && quads[q].y >= py0 && quads[q].y + quads[q].h > max_modal_btn_bottom)
					max_modal_btn_bottom = quads[q].y + quads[q].h;
			}
			CHECK(modal_unblended == 0,
				  "%s mode %d: %d Sort modal font/glyph quads rendered with blending OFF",
				  kind_name[k], mode, modal_unblended);
			CHECK(max_modal_btn_bottom > 0,
				  "%s mode %d: expected Sort modal action button quads (h=%d)",
				  kind_name[k], mode, want_btn_h);
			if(max_modal_btn_bottom > 0)
				CHECK(max_modal_btn_bottom <= py0 + popup.height - 6,
					  "%s mode %d: Sort button bottom %d clips into card bottom bevel (inner max %d)",
					  kind_name[k], mode, max_modal_btn_bottom, py0 + popup.height - 6);
		}
		if(!full) {
			int widgets = 0;
			for(int q = 0; q < nquads; q++)
				if(quads[q].textured && quads[q].tex == &texture_gui_widgets) widgets++;
			CHECK(widgets == 0, "%s split sort_open: %d unexpected widget quads", kind_name[k], widgets);
		}
		/* Close dismisses Sort popup without closing the chest. */
		CHECK(!step_in(&v, &wc, &c, (struct container_input) {.close = true}) && !v.menu.sort_open && !c.closes,
			  "%s mode %d: Close did not dismiss Sort popup cleanly", kind_name[k], mode);
		/* Wiimote IR + D-pad lockout/focus-trap & Card 02 negative regression checks:
		 * (1) Left/Right escapes sort_focus symmetrically without dropping/double-stepping.
		 * (2) Pointer loss while sort_focus clears sort_focus (chest + station).
		 * (3) Arrival-frame click off-Sort while sort_focus does NOT open Sort.
		 * (4) Stationary Wiimote IR off Sort + D-pad Up -> D-pad A opens Sort.
		 * (5) Inside open modal: arrival-frame click, loss-frame click while !pointer_owner,
		 *     and clicking visibly hovered Back while !pointer_owner NEVER execute Apply;
		 *     settled click on Back closes; D-pad Down + A off all targets applies Sort. */
		if(W == 640 && mode == 0 && k == SINGLE) {
			struct container_input idle = {0};
			struct container_input up = {.up = true};
			struct container_input ir_off = ptr_at(10.0F, 10.0F);
			struct container_input ir_right = ir_off; ir_right.right = true;
			struct container_input ir_up = ir_off; ir_up.up = true;
			struct container_input ir_down = ir_off; ir_down.down = true;
			struct container_input ir_pick = ir_off; ir_pick.pick = true;
			struct entity dummy_body = {0};
			struct client_session sort_sess = {.local_player = &dummy_body, .visible_window = WINDOWC_CHEST};
			sort_sess.windows[WINDOWC_CHEST] = &wc;
			v.menu.sort_owner = &sort_sess;
			windowc_get_latest(&wc)->items[2] = (struct item_data){.id = 1, .count = 4};
			/* (1) Left/Right escapes Sort focus cleanly without moving selected slot. */
			v.menu.sort_focus = false;
			focus_set(&v, 0);
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_up);
			CHECK(v.menu.sort_focus && !v.menu.sort_open,
				  "Wiimote IR + D-pad: Up from top row reaches Sort focus");
			size_t sel_before = v.menu.selected;
			step_in(&v, &wc, &c, ir_right);
			CHECK(!v.menu.sort_focus && v.menu.selected == sel_before,
				  "Wiimote IR + D-pad: Right escapes Sort focus cleanly (no trap/double-step)");
			/* (2) Pointer loss while sort_focus clears sort_focus on chest. */
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_up);
			CHECK(v.menu.sort_focus, "Wiimote IR + D-pad: re-focused Sort for loss check");
			step_in(&v, &wc, &c, idle); /* pointer valid -> invalid */
			CHECK(!v.menu.sort_focus,
				  "Card 02 Rule 4: pointer loss clears chest sort_focus");
			/* (3) Arrival-frame click off-Sort while sort_focus must NOT open Sort. */
			step_in(&v, &wc, &c, up); /* pointerless D-pad focus Sort */
			CHECK(v.menu.sort_focus && !v.menu.sort_open, "pointerless D-pad reached Sort");
			step_in(&v, &wc, &c, ir_pick); /* pointer arrives + A in same frame */
			CHECK(!v.menu.sort_open,
				  "Card 02 Rule 2: arrival-frame click off-Sort must NOT open Sort");
			/* (4) Stationary IR off Sort + D-pad Up -> D-pad A opens Sort. */
			focus_set(&v, 0);
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_up);
			CHECK(v.menu.sort_focus, "Wiimote IR + D-pad: re-focused Sort");
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_pick);
			CHECK(v.menu.sort_open,
				  "Wiimote IR + D-pad: A opens Sort while IR pointer is stationary off Sort");
			/* (5a) Loss-frame click inside open modal while !pointer_owner must NOT apply. */
			step_in(&v, &wc, &c, ir_down); /* !pointer_owner, settle_valid=true */
			CHECK(v.menu.sort_operation == 1u,
				  "Wiimote IR + D-pad: Down selects sort option 1");
			step_in(&v, &wc, &c, (struct container_input) {.pick = true}); /* pointer lost + A */
			CHECK(v.menu.sort_open && wc.sort.status == WINDOW_SORT_IDLE,
				  "Card 02 Rule 4: loss-frame click inside Sort modal must NOT apply");
			/* (5b) Arrival-frame click inside open modal must NOT apply. */
			step_in(&v, &wc, &c, idle);
			step_in(&v, &wc, &c, ir_pick); /* pointer arrives + A */
			CHECK(v.menu.sort_open && wc.sort.status == WINDOW_SORT_IDLE,
				  "Card 02 Rule 2: arrival-frame click inside Sort modal must NOT apply");
			/* (5c) Clicking visibly hovered Back while !pointer_owner NEVER applies,
			 *      and settled click on Back closes the modal cleanly. */
			float back_x = popup.x + popup.width * 0.62F;
			float back_y = popup.y + 180.0F + 14.0F; /* full modal btn_y = popup.y + 180, h = 28 */
			struct container_input on_back = ptr_at(back_x, back_y);
			struct container_input on_back_pick = on_back; on_back_pick.pick = true;
			step_in(&v, &wc, &c, on_back); /* settle on Back */
			step_in(&v, &wc, &c, (struct container_input) {.pointer_valid = true,
				.pointer_x = back_x, .pointer_y = back_y, .down = true}); /* !pointer_owner on Back */
			step_in(&v, &wc, &c, on_back); /* settle on Back with A up */
			step_in(&v, &wc, &c, on_back_pick); /* click highlighted Back */
			CHECK(!v.menu.sort_open && wc.sort.status == WINDOW_SORT_IDLE,
				  "Card 02 Rule 1: clicking hovered Back while !pointer_owner closes via Back, never Apply");
			/* (5d) Reopen and verify stationary IR off all targets + D-pad Down + A applies Sort. */
			focus_set(&v, 0);
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_up);
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_pick);
			CHECK(v.menu.sort_open, "Wiimote IR + D-pad: reopened Sort for apply check");
			step_in(&v, &wc, &c, ir_down);
			step_in(&v, &wc, &c, ir_off);
			step_in(&v, &wc, &c, ir_pick);
			CHECK(!v.menu.sort_open && wc.sort.status != WINDOW_SORT_IDLE,
				  "Wiimote IR + D-pad: A applies Sort while IR pointer is stationary off all modal targets");
			v.menu.sort_owner = NULL;
			wc.sort.status = WINDOW_SORT_IDLE;
		}
		windowc_destroy(&wc);
	}
	/* Local minecart chest (WINDOWC_MINECART_CHEST) disables Sort UI. */
	{
		struct container_compact mc;
		struct window_container wc;
		open_kind(&mc, &wc, SINGLE, 640, 480, 0);
		focus_set(&mc, 0);
		struct capture c = {0};
		container_compact_step(&mc, &wc, WINDOWC_MINECART_CHEST,
			&(struct container_input) {.up = true}, .016F, capture_send, &c);
		CHECK(mc.menu.sort_disabled && !mc.menu.sort_focus && !mc.menu.sort_open,
			  "local minecart chest must exclude Sort UI");
		windowc_destroy(&wc);
	}
	/* recipe_station Inventory Sort bounds: zero overlap full + split (upper/lower). */
	{
		struct window_container inv_wc;
		assert(windowc_create(&inv_wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		for(int W = 640; W <= 802; W += 162)
		for(int mode = 0; mode < 3; mode++) {
			bool full = mode == 0;
			unsigned pane = mode == 1 ? 1u : 0u;
			int ox = (W - 640) / 2;
			int H = full ? 480 : 240;
			struct container_menu m = {0};
			container_menu_sort_station_layout(&m, W, H, pane, &inv_wc);
			struct gutil_button_bounds entry = {0}, popup = {0};
			container_menu_sort_entry_bounds(&m, &inv_wc, 0, 0, &entry);
			container_menu_sort_popup_bounds(&m, &inv_wc, 0, 0, W, H, &popup);
			CHECK(entry.width > 0 && entry.height > 0, "station inv mode %d: empty Sort entry", mode);
			CHECK(popup.x >= ox + 32 && popup.x + popup.width <= ox + 608,
				  "station inv mode %d w%d: Sort popup leaves safe width", mode, W);
			if(full) {
				struct rect er = {entry.x, entry.y, entry.width, entry.height};
				struct rect title_r = {ox + 301, 70, 292, 28};
				struct rect craft_lbl = {ox + 423, 113, gutil_font_width("Crafting", 16), 16};
				struct rect output = {ox + 557, 162, 36, 36};
				struct rect portrait = {ox + 336, 110, 70, 120};
				CHECK(!overlap(er, title_r) && !overlap(er, craft_lbl)
					  && !overlap(er, output) && !overlap(er, portrait),
					  "station inv full w%d: Sort entry overlaps station UI", W);
				struct screen_ingame_hud_layout hud;
				screen_ingame_hud_layout(W, 480, &hud);
				CHECK(popup.y >= MENU_SAFE_OUTER_Y && popup.y + popup.height <= hud.hearts.y,
					  "station inv full: Sort popup covers HUD hearts");
			} else {
				int dy = pane == 1u ? 12 : 0;
				int b = pane == 1u ? 24 : 12;
				struct rect er = {entry.x, entry.y, entry.width, entry.height};
				struct rect inv_lbl = {ox + 333, dy + 27, gutil_font_width("Inventory", 14), 14};
				struct rect bag = {ox + 331, dy + 42, 270, 90};
				CHECK(!overlap(er, inv_lbl) && !overlap(er, bag)
					  && entry.x >= ox + 289 && entry.x + entry.width <= ox + 608,
					  "station inv split mode %d w%d: Sort entry overlaps title/bag", mode, W);
				CHECK(popup.y >= b && popup.y + popup.height <= b + 176,
					  "station inv split mode %d: Sort popup covers hint band", mode);
			}
		}
		/* container_menu_sort_station_step: pointer loss clears sort_focus cleanly. */
		{
			struct container_menu sm = {0};
			struct container_slot dummy_slots[1] = {{0, 0, INVENTORY_SLOT_MAIN, 30}};
			struct capture sc = {0};
			bool sf = false;
			container_menu_sort_station_layout(&sm, 640, 480, 0u, &inv_wc);
			struct gutil_button_bounds se = {0};
			container_menu_sort_entry_bounds(&sm, &inv_wc, 0, 0, &se);
			struct container_input on_se = ptr_at(se.x + se.width * 0.5F, se.y + se.height * 0.5F);
			container_menu_sort_station_step(&sm, NULL, dummy_slots, 1, 640, 480, 0u,
				&inv_wc, WINDOWC_INVENTORY, &on_se, .016F, capture_send, &sc, &sf);
			CHECK(sm.sort_focus, "station Sort: pointer hover sets sort_focus");
			struct container_input lost = {0};
			container_menu_sort_station_step(&sm, NULL, dummy_slots, 1, 640, 480, 0u,
				&inv_wc, WINDOWC_INVENTORY, &lost, .016F, capture_send, &sc, &sf);
			CHECK(!sm.sort_focus, "station Sort: pointer loss clears sort_focus");
		}
		windowc_destroy(&inv_wc);
	}
	frame_w = 640;
	frame_h = 480;
	owners_down();
	printf("  U Sort UI: full/split chest & recipe_station inventory entry/popup bounds disjoint, settled pointer, minecart excluded\n");
}

int main(void) {
	puts("UI card 15: chests, Large Chest and furnace (one hotbar, Q7 halves)");
	blocks_init();
	items_init();
	make_frame(&frames[0], 0);
	make_frame(&frames[1], 2);
	const char* only = getenv("UI15_ONLY");
#define RUN(letter, fn) \
	do { \
		if(!only || !strcmp(only, letter)) \
			fn(); \
	} while(0)
	RUN("P", test_pins);
	RUN("N", test_navigation);
	RUN("G", test_halves);
	RUN("G2", test_tab_faces);
	RUN("X", test_pointer_rule);
	RUN("C", test_close);
	RUN("O", test_owners);
	RUN("R", test_render);
	RUN("F", test_furnace);
	RUN("S", test_split_safe);
	RUN("D", test_digest);
	RUN("T", test_r20);
	RUN("W", test_full_words);
	RUN("I", test_isabella_ink);
	RUN("U", test_sort_ui);
	if(failures) {
		printf("FAIL UI card 15: %d check(s) failed\n", failures);
		return 1;
	}
	puts("PASS UI card 15 storage views");
	return 0;
}
