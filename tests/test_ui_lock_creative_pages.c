/* UI card 14: Creative Blocks catalogue + Inventory (screen_creative_picker).
 * Production picker / host / container code through the shared test pools;
 * only the gfx / input / audio edge is doubled. Creative is a CavEX addition
 * (maintainer exception 2026-08-25), so these are DESIGN pins against the
 * locked pictures (full screen: r11-creative{,-inv}-wii-hb2; a SPLIT pane,
 * DESIGN-BUILD 11-22: the approved r24-creative-inv/out/opt-notab.png, r21
 * design B without the chest tab, numbers from render_r24_creative_inv.py)
 * and the SOLCHECK items, not Beta goldens.
 *
 * Sections
 *   A  access: survival world, remote join with the creative flag still set
 *      (entry AND activation), lost reply -- nothing is sent
 *   C  the groups partition the catalogue (index and in-group order kept)
 *   G  geometry: -hb2 numbers, safe area, nothing on the HUD, hit == draw
 *   T  -/+ = one tab per press, every tab reachable, full and split
 *   R  every catalogue entry and every live hotbar cell reachable by pad;
 *      every Inventory slot reachable; column rule onto the live hotbar
 *   K  Take: exactly ONE give per activation, the highlighted entry; no
 *      hold-to-repeat; a live hotbar cell grants nothing
 *   P  the pointer rule checklist 1-5 with real pointer sequences (cells,
 *      tabs, hint cells, Inventory slots), full and split
 *   S  split: two owners, independent focus and tab, input stays in its pane
 *   I  the Inventory tab is the real window 0: clicks, held stack across
 *      tabs, one close; a Blocks-only visit closes without a window request
 *   L  full <-> split keeps the tab, the entry and the wire slot
 *   H  one hotbar: the box draws no hotbar row, the HUD draws it once with
 *      the highlight; armour outlines for EMPTY armour slots only
 *   O  idle frames rebuild nothing; controller loss forgets the settle
 * Split (two boxes) arms: G the r24 numbers in both pane halves at 640 and
 * 802; T six tabs; R pages, the crossings list <-> Inventory box, every one
 * of the 40 slots by pad; K To inventory (one bag-first give); P / I the
 * box is window 0 under the container's rule; L Inventory tab <-> Inventory
 * box; H no HUD hotbar, the box's own row, armour glyphs, one highlight. */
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
#include "game/gui/creative_picker_list.h"
#include "game/gui/hud_survival_row.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/screen.h"
#include "game/gui/screen_creative_picker.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "item/inventory.h"
#include "item/items.h"
#include "item/recipe.h"
#include "item/window_container.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"
#include "platform/time.h"

/* screen_creative_picker.c, CAVEWII_CLIENT_INTERFACE_TEST: the full-screen picker */
struct creative_picker* screen_picker_test_solo(void);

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

#define T_CELL CREATIVE_PICKER_T_CELL
#define T_LIVE CREATIVE_PICKER_T_LIVE
#define T_TAB CREATIVE_PICKER_T_TAB
#define T_ROW CREATIVE_PICKER_T_ROW
#define TAB_INV CREATIVE_PICKER_TAB_INVENTORY

/* ---- link-time doubles ---------------------------------------------------- */
struct quad { bool textured; int x, y, w, h; };
static struct quad quads[8192];
static int nquads;
struct item_draw { int x, y, size; };
static struct item_draw item_draws[512];
static int nitems;
static bool recording, tex_on = true;
static struct input_player_frame frames[2];
static unsigned page_fills, hud_calls;
static struct hud_menu_hotbar hud_last;
static const struct client_session* hud_owner;

/* review round 1, blocker 4: per-frame draw counts of the split picker */
static unsigned dcount_calls, dcount_quads, dcount_binds, dcount_items;
static bool counting;
void __wrap_gfx_bind_texture(struct tex_gfx* t) { (void)t; if(counting) dcount_binds++; }
void __wrap_gfx_texture(bool enabled) { tex_on = enabled; }
void __wrap_gfx_blending(enum gfx_blend mode) { (void)mode; }
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	if(counting) { dcount_calls++; dcount_quads += (unsigned)(n / 4); }
	(void)c; (void)uv;
	if(!recording || n != 4 || nquads >= 8192)
		return;
	int minx = v[0], maxx = v[0], miny = v[1], maxy = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < minx) minx = v[3 * k];
		if(v[3 * k] > maxx) maxx = v[3 * k];
		if(v[3 * k + 1] < miny) miny = v[3 * k + 1];
		if(v[3 * k + 1] > maxy) maxy = v[3 * k + 1];
	}
	quads[nquads++] = (struct quad) {tex_on, minx, miny, maxx - minx, maxy - miny};
}
void __wrap_gutil_draw_item(struct item_data* item, int x, int y, int layer) {
	if(counting) dcount_items++;
	(void)item; (void)layer;
	if(recording && nitems < 512) item_draws[nitems++] = (struct item_draw) {x, y, 32};
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	if(counting) dcount_items++;
	(void)item; (void)layer;
	if(recording && nitems < 512) item_draws[nitems++] = (struct item_draw) {x, y, size};
}
void __wrap_container_inventory_portrait(struct window_container* wc, int x,
	int y, int w, int h,
	const struct portrait_look* look) {
	(void)wc; (void)x; (void)y; (void)w; (void)h; (void)look;
}
/* The HUD hotbar: recorded, not painted, so every recorded quad and item is
 * the picker's own. */
void __wrap_hud_menu_draw_hotbar(const struct client_session* owner, int width,
	int height, const struct hud_menu_hotbar* bar) {
	(void)width; (void)height;
	hud_calls++;
	hud_owner = owner;
	hud_last = *bar;
}
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	*f = frames[player < 2 ? player : 0];
}
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event; (void)now;
}
size_t __real_creative_picker_group_page(enum creative_group, size_t,
	struct item_data*, uint16_t*, size_t);
size_t __wrap_creative_picker_group_page(enum creative_group group, size_t first,
	struct item_data* out, uint16_t* index, size_t cap) {
	page_fills++;
	return __real_creative_picker_group_page(group, first, out, index, cap);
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

struct capture {
	unsigned gives, to_inv, clicks, closes, other;
	struct server_rpc last;
};
static bool capture_send(void* user, struct server_rpc* rpc) {
	struct capture* out = user;
	out->last = *rpc;
	if(rpc->type == SRPC_CREATIVE_GIVE) {
		out->gives++;
		if(rpc->payload.creative_give.to_inventory) out->to_inv++;
	} else if(rpc->type == SRPC_WINDOW_CLICK) out->clicks++;
	else if(rpc->type == SRPC_WINDOW_CLOSE) out->closes++;
	else out->other++;
	return true;
}
static unsigned sent(const struct capture* c) {
	return c->gives + c->clicks + c->closes + c->other;
}

struct rect { int x, y, w, h; };
static bool overlap(struct rect a, struct rect b) {
	return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
static struct rect B(struct gutil_button_bounds m) {
	return (struct rect) {m.x, m.y, m.width, m.height};
}
static struct rect P(struct creative_picker_rect m) {
	return (struct rect) {m.x, m.y, m.width, m.height};
}

static struct window_container wcs[2];
static bool created[2];
static struct entity bodies[2];
static void reset_session(unsigned p) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	if(created[p]) windowc_destroy(&wcs[p]);
	created[p] = true;
	memset(&wcs[p], 0, sizeof(wcs[p]));
	assert(windowc_create(&wcs[p], WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s->windows[WINDOWC_INVENTORY] = &wcs[p];
	s->visible_window = -1;
	s->current_screen = &screen_ingame;
	s->local_player = &bodies[p];
}
static void put(unsigned p, size_t slot, int id, int count) {
	inventory_set_slot(windowc_get_latest(&wcs[p]), slot,
		(struct item_data) {.id = (uint16_t)id, .count = (uint8_t)count});
}
static void world(bool creative, bool remote) {
	gstate.config_creative = creative;
	gstate.remote_session = remote;
}

/* One picker step for owner `p` in a 640 x H pane at framebuffer row py. */
static struct creative_picker pk[2];
static int pane_y[2];
static enum creative_picker_action upd(unsigned p, struct input_player_frame f, struct capture* c) {
	struct capture dummy = {0};
	return creative_picker_update(&pk[p], &f, 0, pane_y[p], pk[p].width, pk[p].height, .016F,
		capture_send, c ? c : &dummy);
}
static struct input_player_frame neutral(int fam) {
	struct input_player_frame f;
	make_frame(&f, fam);
	return f;
}
static struct input_player_frame with(struct input_player_frame f, enum input_button b) {
	f.pressed[b] = f.down[b] = true;
	return f;
}
/* pane-local pointer */
static struct input_player_frame at(unsigned p, struct input_player_frame f, int x, int y) {
	f.pointer_valid = true;
	f.pointer_x = (float)x;
	f.pointer_y = (float)(pane_y[p] + y);
	return f;
}
static void open_picker(unsigned p, int H, int py) {
	reset_session(p);
	pane_y[p] = py;
	creative_picker_open(&pk[p], &gstate.players[p], p, 640, H);
}
/* one press + one release frame (a new press edge every time) */
static enum creative_picker_action tap(unsigned p, int fam, enum input_button b, struct capture* c) {
	enum creative_picker_action r = upd(p, with(neutral(fam), b), c);
	if(r == CREATIVE_PICKER_KEEP)
		upd(p, neutral(fam), c);
	return r;
}
static void taps(unsigned p, int fam, enum input_button b, int n) {
	for(int k = 0; k < n; k++) tap(p, fam, b, NULL);
}
/* the catalogue index of the highlighted entry, or -1 */
static int hl_index(const struct creative_picker* q) {
	int t = creative_picker_highlight(q, NULL);
	return t >= T_CELL && t < T_CELL + q->view_count ? q->view_index[t - T_CELL] : -1;
}
/* the picker's own layout (its pane half) */
static void lay(const struct creative_picker* q, struct creative_picker_layout* L) {
	creative_picker_layout_pane(q->width, q->height, q->tab, q->pane, L);
}
/* split: is the highlight in the Inventory box, and on which wire slot */
static bool in_box(const struct creative_picker* q) {
	int slot = -1;
	return creative_picker_highlight(q, &slot) == CREATIVE_PICKER_T_NONE && slot >= 0;
}
static int box_wire(const struct creative_picker* q) {
	int slot = -1;
	if(creative_picker_highlight(q, &slot) != CREATIVE_PICKER_T_NONE || slot < 0
	   || slot >= q->slot_count)
		return -1;
	return (int)q->slots[slot].slot;
}
static void cell_centre(const struct creative_picker* q, int cell, int* x, int* y) {
	struct creative_picker_layout L;
	lay(q, &L);
	*x = L.grid_x + (cell % 9) * L.cell + L.cell / 2;
	*y = L.grid_y + (cell / 9) * L.cell + L.cell / 2;
}
static void render(unsigned p) {
	nquads = nitems = 0;
	hud_calls = 0;
	recording = true;
	creative_picker_render(&pk[p], p, pk[p].width, pk[p].height);
	recording = false;
}
/* the player's own slots: the Inventory tab (full) / the Inventory box
 * (split: Right along the first row crosses to the helmet, once more is the
 * first bag slot) */
static void enter_inventory(unsigned p, int fam, struct capture* c) {
	if(pk[p].height >= 480) {
		tap(p, fam, IB_GUI_PREVIOUS, c);
		return;
	}
	for(int k = 0; k < 10; k++) tap(p, fam, IB_GUI_RIGHT, c);
}
/* the hint cell whose action is `act` (1 Take, 2 Pick, 3 Split, 4 Tab, 5 Close,
 * 6 To inventory, 7 Quick move) */
static bool row_cell(const struct creative_picker* q, int act, struct rect* out) {
	struct gutil_hint_row row;
	uint8_t acts[8] = {0};
	int n = creative_picker_row(q, &row, acts);
	for(int k = 0; k < n; k++)
		if(acts[row.cells[k].item] == act) {
			*out = B(row.cells[k].rect);
			return true;
		}
	return false;
}

/* ---- C: the groups partition the catalogue -------------------------------- */
static void section_c(void) {
	section = "C";
	size_t total = creative_picker_count(), sum = 0;
	static uint8_t seen[4096];
	memset(seen, 0, sizeof seen);
	CHECK(total > 0 && total < 4096, "catalogue size %u", (unsigned)total);
	for(int g = 0; g < CREATIVE_GROUP_COUNT; g++) {
		size_t n = creative_picker_group_count((enum creative_group)g);
		sum += n;
		CHECK(n > 0, "group %d (%s) is empty", g, creative_picker_group_name((enum creative_group)g));
		struct item_data it[45];
		uint16_t idx[45];
		int last = -1;
		for(size_t first = 0; first < n; first += 45) {
			size_t got = creative_picker_group_page((enum creative_group)g, first, it, idx, 45);
			CHECK(got == (n - first < 45 ? n - first : 45), "group %d page at %u: %u entries", g,
				(unsigned)first, (unsigned)got);
			for(size_t k = 0; k < got; k++) {
				struct item_data want;
				CHECK(creative_picker_entry(idx[k], &want) && want.id == it[k].id
					&& want.durability == it[k].durability && want.count == it[k].count,
					"group %d entry %u is not catalogue entry %u", g, (unsigned)(first + k), idx[k]);
				CHECK((int)idx[k] > last, "group %d: in-group order is not the catalogue order", g);
				last = idx[k];
				CHECK(!seen[idx[k]], "catalogue entry %u is in two groups", idx[k]);
				seen[idx[k]] = 1;
				CHECK(creative_picker_group(&it[k]) == (enum creative_group)g, "entry %u group", idx[k]);
			}
		}
	}
	CHECK(sum == total, "groups hold %u entries, the catalogue %u", (unsigned)sum, (unsigned)total);
	/* the first catalogue entry is still Stone, and it leads Blocks */
	struct item_data first;
	uint16_t at;
	CHECK(creative_picker_group_page(CREATIVE_GROUP_BLOCKS, 0, &first, &at, 1) == 1
		&& first.id == BLOCK_STONE && at == 0, "Blocks starts with catalogue entry 0 (Stone)");
}

/* ---- A: access ------------------------------------------------------------ */
static void section_a(void) {
	section = "A";
	struct capture c = {0};
	struct input_player_frame open = with(neutral(2), IB_OPEN_INVENTORY);
	/* survival world: the open is the ordinary inventory */
	world(false, false);
	reset_session(1);
	CHECK(!local_menu_host_open_creative(&gstate.players[1], 1, 640, 240), "survival: creative route opened");
	local_menu_host_frame(&gstate.players[1], 1, &open, 0, 240, 640, 240, .016F, capture_send, &c);
	CHECK(gstate.players[1].menu_host.mode != LOCAL_MENU_CREATIVE, "survival: the picker opened");
	CHECK(c.gives == 0, "survival: a give was sent");
	/* remote join after a creative world, the flag still set */
	world(true, true);
	reset_session(1);
	c = (struct capture) {0};
	CHECK(!creative_picker_access(), "remote session has creative access");
	CHECK(!local_menu_host_open_creative(&gstate.players[1], 1, 640, 240), "remote: creative route opened");
	local_menu_host_frame(&gstate.players[1], 1, &open, 0, 240, 640, 240, .016F, capture_send, &c);
	CHECK(gstate.players[1].menu_host.mode != LOCAL_MENU_CREATIVE,
		"remote join with the creative flag set opened the picker");
	CHECK(local_menu_host_active(&gstate.players[1]), "remote: the ordinary inventory did not open");
	local_menu_host_reset(&gstate.players[1]);
	/* the full-screen route: the picker screen hands over to the inventory */
	reset_session(0);
	gstate.players[0].current_screen = &screen_creative_picker;
	screen_creative_picker.reset(&screen_creative_picker, 640, 480);
	CHECK(gstate.players[0].current_screen == &screen_inventory,
		"remote: the full-screen picker stayed up instead of the inventory");
	gstate.players[0].current_screen = &screen_ingame;
	gstate.players[0].recipes.station.open = gstate.players[0].recipes.active = false;
	/* activation: a picker that is already open when access goes away */
	world(true, false);
	open_picker(0, 480, 0);
	c = (struct capture) {0};
	CHECK(tap(0, 2, IB_GUI_CLICK, &c) == CREATIVE_PICKER_KEEP && c.gives == 1, "local creative: A takes one");
	world(true, true);
	c = (struct capture) {0};
	CHECK(upd(0, with(neutral(2), IB_GUI_CLICK), &c) == CREATIVE_PICKER_CLOSE && sent(&c) == 0,
		"remote with the flag set: A sent %u request(s)", sent(&c));
	world(false, false);
	c = (struct capture) {0};
	CHECK(upd(0, with(neutral(2), IB_GUI_CLICK), &c) == CREATIVE_PICKER_CLOSE && sent(&c) == 0,
		"survival: an open picker sent %u request(s)", sent(&c));
	/* To inventory (split): the same gate -- online or survival nothing is sent */
	world(true, false);
	open_picker(1, 240, 240);
	c = (struct capture) {0};
	CHECK(tap(1, 2, IB_GUI_QUICK_MOVE, &c) == CREATIVE_PICKER_KEEP && c.gives == 1 && c.to_inv == 1,
		"local creative: To inventory is one give (%u, %u)", c.gives, c.to_inv);
	world(true, true);
	c = (struct capture) {0};
	CHECK(upd(1, with(neutral(2), IB_GUI_QUICK_MOVE), &c) == CREATIVE_PICKER_CLOSE && sent(&c) == 0,
		"remote with the flag set: To inventory sent %u request(s)", sent(&c));
	world(false, false);
	open_picker(1, 240, 240);
	c = (struct capture) {0};
	CHECK(upd(1, with(neutral(2), IB_GUI_QUICK_MOVE), &c) == CREATIVE_PICKER_CLOSE && sent(&c) == 0,
		"survival: To inventory sent %u request(s)", sent(&c));
	/* lost reply: the host steps nothing */
	world(true, false);
	reset_session(1);
	c = (struct capture) {0};
	CHECK(local_menu_host_frame(&gstate.players[1], 1, &open, 0, 240, 640, 240, .016F, capture_send, &c)
		&& gstate.players[1].menu_host.mode == LOCAL_MENU_CREATIVE, "local creative: the picker opens");
	gstate.players[1].local_reply_failed = true;
	struct input_player_frame a = with(neutral(2), IB_GUI_CLICK);
	local_menu_host_frame(&gstate.players[1], 1, &a, 0, 240, 640, 240, .016F, capture_send, &c);
	CHECK(sent(&c) == 0, "lost reply: %u request(s) sent", sent(&c));
	gstate.players[1].local_reply_failed = false;
	local_menu_host_reset(&gstate.players[1]);
}

/* ---- G: geometry ---------------------------------------------------------- */
static void section_g(void) {
	section = "G";
	world(true, false);
	struct creative_picker_layout L;
	creative_picker_layout(640, 480, 0, &L);
	CHECK(L.box.x == 127 && L.box.y == 58 && L.box.width == 398 && L.box.height == 264,
		"full box rows 58..321, got %d,%d %dx%d", L.box.x, L.box.y, L.box.width, L.box.height);
	CHECK(L.grid_x == 140 && L.grid_y == 106 && L.cell == 40 && L.rows == 5, "full grid 9 x 5 at 40 px, 140,106");
	CHECK(L.tabs[0].y == 24 && L.tabs[0].x == 137 && L.tabs[1].x == 175 && L.tabs[TAB_INV].x == 401
		&& L.tabs[TAB_INV].width == 114, "full tabs from row 24, 38 px pitch, Inventory right");
	/* the kit's joined strip: the open tab (0 here) is rows 24..57 on the
	 * box; a closed tab's rectangle is its DRAWN face, 6 rows lower (rows
	 * 30..57) -- review round 1: drawn = hit, the 6 rows above a closed tab
	 * are no control (was: every rectangle rows 24..57) */
	/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the open tab's face includes
	 * the 6 join rows painted inside the box (rows 24..63) */
	for(unsigned t = 0; t < CREATIVE_PICKER_TABS; t++)
		CHECK(L.tabs[t].y == (t ? 30 : 24) && L.tabs[t].height == (t ? 28 : 34 + GUTIL_TAB_JOIN)
			&& L.tabs[t].y + L.tabs[t].height == L.box.y + (t ? 0 : GUTIL_TAB_JOIN),
			"full tab %u rows %d..%d", t, L.tabs[t].y, L.tabs[t].y + L.tabs[t].height - 1);
	CHECK(L.bag_cell == 36 && L.armour_cell == 24 && L.craft_cell == 28 && L.bag_x == 164 && L.bag_y == 201,
		"full Inventory: bag 36, armour 24, 2x2 28");
	for(int k = 0; k < 9; k++) {
		struct gutil_button_bounds hud = container_live_hotbar_cell(640, 480, k);
		CHECK(hud.x == L.grid_x + k * L.cell && hud.width == L.cell,
			"full grid column %d is not on the live hotbar's column", k);
	}
	/* split: r24 opt-notab (render_r24_creative_inv.py notab), from the pane's
	 * first safe row b = 12 (lower half) / 24 (upper half) */
	static const int widths[2] = {640, 802};
	for(int wi = 0; wi < 2; wi++)
		for(unsigned pane = 0; pane < 2; pane++) {
			int W = widths[wi], ox = (W - 640) / 2, b = pane == CREATIVE_PICKER_PANE_UPPER ? 24 : 12;
			creative_picker_layout_pane(W, 240, 0, pane, &L);
			CHECK(L.box.x == ox + 35 && L.box.y == b + 26 && L.box.width == 266 && L.box.height == 138,
				"W %d pane %u: catalogue box %d,%d %dx%d", W, pane, L.box.x, L.box.y, L.box.width, L.box.height);
			CHECK(L.inv_box.x == ox + 307 && L.inv_box.y == b + 14 && L.inv_box.width == 299
				&& L.inv_box.height == 150, "W %d pane %u: Inventory box %d,%d %dx%d", W, pane, L.inv_box.x,
				L.inv_box.y, L.inv_box.width, L.inv_box.height);
			CHECK(L.grid_x == ox + 42 && L.grid_y == b + 34 && L.cell == 28 && L.rows == 3,
				"W %d pane %u: list 9 x 3 at 28 px from 42,b+34", W, pane);
			CHECK(L.tabs[0].x == ox + 44 && L.tabs[0].y == b && L.tabs[0].width == 36
				&& L.tabs[0].height == 26 + GUTIL_TAB_JOIN,
				"W %d pane %u: the open tab 36 x 26 at 44,b (+ its 6 join rows in the box)", W, pane);
			/* the kit's joined strip: a closed tab is DRAWN 7 rows lower, 19
			 * tall, and that face is its rectangle (review round 1: drawn =
			 * hit; was the open tab's 36 x 26 for every tab) */
			CHECK(L.tabs[1].x == ox + 82 && L.tabs[1].y == b + 7 && L.tabs[1].height == 19
				&& L.tabs[5].x == ox + 234 && L.tabs[5].width == 36 && L.tabs[5].y == b + 7
				&& L.tabs[5].height == 19,
				"W %d pane %u: closed tabs 36 x 19 at b+7 on a 38 pitch (tab 1: %d,%d %d tall)", W, pane,
				L.tabs[1].x, L.tabs[1].y, L.tabs[1].height);
			CHECK(L.tabs[TAB_INV].width == 0 && L.tabs[TAB_INV].height == 0,
				"W %d pane %u: a split pane has no Inventory tab", W, pane);
			CHECK(L.strip.x == ox + 42 && L.strip.y == b + 122 && L.strip.width == 252 && L.strip.height == 28
				&& L.name_x == ox + 50 && L.name_y == b + 129, "W %d pane %u: name strip 252 x 28 at 42,b+122", W, pane);
			CHECK(L.title_x == ox + 349 && L.title_y == b + 19, "W %d pane %u: Inventory title at 349,b+19", W, pane);
			CHECK(L.armour_x == ox + 314 && L.armour_y == b + 34 && L.armour_cell == 28 && L.armour_gap == 4,
				"W %d pane %u: armour column x 314 from b+34, the 4th 4 lower", W, pane);
			CHECK(L.bag_x == ox + 347 && L.bag_y == b + 34 && L.bag_cell == 28 && L.craft_cell == 0,
				"W %d pane %u: bag 28 px from 347,b+34, no 2x2", W, pane);
			CHECK(L.hotbar_x == ox + 347 && L.hotbar_y == b + 122, "W %d pane %u: own hotbar row at b+122", W, pane);
			CHECK(L.band.x == ox + 32 && L.band.y == b + 176 && L.band.width == 576 && L.band.height == 28,
				"W %d pane %u: hint band rows b+176..b+203", W, pane);
			CHECK(L.scrollbar.width == 0, "W %d pane %u: no scrollbar (the strip says the page)", W, pane);
			/* rows b..b+203, x 32..607, the two boxes apart, every tab the same */
			for(unsigned tab = 0; tab < CREATIVE_GROUP_COUNT; tab++) {
				creative_picker_layout_pane(W, 240, tab, pane, &L);
				struct rect all[4 + CREATIVE_GROUP_COUNT];
				int n = 0;
				all[n++] = P(L.box);
				all[n++] = P(L.inv_box);
				all[n++] = P(L.strip);
				all[n++] = P(L.band);
				for(unsigned t = 0; t < CREATIVE_GROUP_COUNT; t++) all[n++] = P(L.tabs[t]);
				for(int k = 0; k < n; k++) {
					CHECK(all[k].y >= b && all[k].y + all[k].h <= b + 204 && all[k].y + all[k].h <= 240,
						"W %d pane %u tab %u rect %d rows %d..%d outside b..b+203", W, pane, tab, k, all[k].y,
						all[k].y + all[k].h - 1);
					CHECK(all[k].x >= ox + 32 && all[k].x + all[k].w <= ox + 608,
						"W %d pane %u tab %u rect %d outside x 32..607", W, pane, tab, k);
				}
				CHECK(!overlap(P(L.box), P(L.inv_box)) && !overlap(P(L.box), P(L.band))
					&& !overlap(P(L.inv_box), P(L.band)), "W %d pane %u: boxes / hint band overlap", W, pane);
				CHECK(L.tabs[tab].height == 26 + GUTIL_TAB_JOIN && L.tabs[tab].y + 26 == L.box.y, "the open tab stands on the box");
				CHECK(L.grid_y + L.rows * L.cell <= L.strip.y && L.strip.y + L.strip.height <= L.box.y + L.box.height,
					"list and name strip inside the catalogue box");
				CHECK(L.hotbar_y + L.bag_cell <= L.inv_box.y + L.inv_box.height
					&& L.bag_x + 9 * L.bag_cell <= L.inv_box.x + L.inv_box.width, "slots inside the Inventory box");
			}
		}
	/* full screen: safe area, HUD clearance, every tab, 640 and 802 wide */
	for(int wi = 0; wi < 2; wi++)
		for(int h = 0; h < 1; h++)
			for(unsigned tab = 0; tab < CREATIVE_PICKER_TABS; tab++) {
				int W = widths[wi], H = h ? 240 : 480, ox = (W - 640) / 2;
				creative_picker_layout(W, H, tab, &L);
				struct screen_ingame_hud_layout hud;
				screen_ingame_hud_layout(W, H, &hud);
				struct rect all[2 + CREATIVE_PICKER_TABS];
				int n = 0;
				all[n++] = P(L.box);
				all[n++] = P(L.strip);
				for(unsigned t = 0; t < CREATIVE_PICKER_TABS; t++) all[n++] = P(L.tabs[t]);
				for(int k = 0; k < n; k++) {
					CHECK(all[k].y >= 24, "%dx%d tab %u rect %d starts at row %d (< 24)", W, H, tab, k, all[k].y);
					CHECK(all[k].x >= ox + 32 && all[k].x + all[k].w <= ox + 608,
						"%dx%d tab %u rect %d outside x 32..607", W, H, tab, k);
					CHECK(!overlap(all[k], B(hud.hotbar)), "%dx%d tab %u rect %d on the hotbar", W, H, tab, k);
					CHECK(!overlap(all[k], B(hud.row)), "%dx%d tab %u rect %d on the hint strip", W, H, tab, k);
				}
				CHECK(L.box.y + L.box.height <= hud.hotbar.y, "%dx%d box ends %d, hotbar frame starts %d",
					W, H, L.box.y + L.box.height, hud.hotbar.y);
				CHECK(L.grid_y + L.rows * L.cell <= L.box.y + L.box.height, "grid inside the box");
			}
	for(int h = 0; h < 2; h++) {
		int H = h ? 240 : 480;
		open_picker(0, H, 0);
		struct creative_picker* q = &pk[0];
		upd(0, neutral(0), NULL);
		lay(q, &L);
		/* every tab's rectangle is its own target; cells are theirs */
		for(unsigned t = 0; t < (h ? (unsigned)CREATIVE_GROUP_COUNT : CREATIVE_PICKER_TABS); t++) {
			struct creative_picker_rect r = L.tabs[t];
			/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the face's painted pixels
			 * only -- row 0 from its 5th pixel to 7 before its end, the
			 * notched corners are ground; the last row over its whole width;
			 * the row under the face is not the tab */
			CHECK(creative_picker_target_at(q, r.x + 4, r.y) == T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + 3, r.y) != T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + r.width - 7, r.y) == T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + r.width - 6, r.y) != T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + r.width - 2, r.y + 5) != T_TAB + (int)t
				&& creative_picker_target_at(q, r.x, r.y + 6) == T_TAB + (int)t
				&& creative_picker_target_at(q, r.x, r.y + r.height - 1) == T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + r.width - 1, r.y + r.height - 1) == T_TAB + (int)t
				&& creative_picker_target_at(q, r.x + 4, r.y + r.height) != T_TAB + (int)t,
				"H %d: tab %u hit != drawn", H, t);
			/* review round 1: the rows above a closed tab's drawn face (the
			 * open tab is taller) are no control */
			if(t != q->tab) {
				int drop = h ? 7 : 6;
				/* round 3: the open tab's face carries its 6 join rows */
				CHECK(r.y == L.tabs[q->tab].y + drop && r.height == L.tabs[q->tab].height - GUTIL_TAB_JOIN - drop,
					"H %d: closed tab %u is rows %d..%d, drawn %d rows under the open tab's top %d", H, t, r.y,
					r.y + r.height - 1, drop, L.tabs[q->tab].y);
				for(int dy = 1; dy <= drop; dy++)
					CHECK(creative_picker_target_at(q, r.x + 4, r.y - dy) != T_TAB + (int)t,
						"H %d: the blank row %d above closed tab %u is a control", H, r.y - dy, t);
			}
		}
		for(int k = 0; k < q->view_count; k++) {
			int x, y;
			cell_centre(q, k, &x, &y);
			CHECK(creative_picker_target_at(q, x, y) == T_CELL + k, "H %d cell %d hit", H, k);
		}
		if(h) {
			/* split: the box's 40 slots at the picture's places, the real
			 * window-0 wire ids; none of them is a picker target (they follow
			 * the container's own pointer rule); the HUD cells are no target */
			int b = 24; /* pk[0] = the host = the upper half */
			CHECK(q->pane == CREATIVE_PICKER_PANE_UPPER && q->slot_count == 40, "host pane, %u slots", q->slot_count);
			for(int k = 0; k < q->slot_count; k++) {
				const struct container_slot* c = &q->slots[k];
				int wx, wy;
				size_t wire;
				if(k < 4) { wx = 314; wy = b + 34 + 28 * k + (k == 3 ? 4 : 0); wire = INVENTORY_SLOT_ARMOR + (size_t)k; }
				else if(k < 31) { wx = 347 + 28 * ((k - 4) % 9); wy = b + 34 + 28 * ((k - 4) / 9); wire = INVENTORY_SLOT_MAIN + (size_t)(k - 4); }
				else { wx = 347 + 28 * (k - 31); wy = b + 122; wire = INVENTORY_SLOT_HOTBAR + (size_t)(k - 31); }
				CHECK(c->x == wx && c->y == wy && c->extent == 28 && c->slot == wire,
					"slot %d: %d,%d wire %u, want %d,%d wire %u", k, c->x, c->y, (unsigned)c->slot, wx, wy, (unsigned)wire);
				CHECK(creative_picker_target_at(q, c->x + 14, c->y + 14) == CREATIVE_PICKER_T_NONE,
					"slot %d is a picker target", k);
				CHECK((container_menu_live_index(&q->menu, (size_t)k) >= 0) == (k >= 31), "slot %d live row", k);
			}
			CHECK(q->menu.live_in_box, "the hotbar row is the box's own");
			for(int k = 0; k < 9; k++) {
				struct gutil_button_bounds c = container_live_hotbar_cell(640, H, k);
				CHECK(creative_picker_target_at(q, c.x + 2, c.y + 2) < T_LIVE
					|| creative_picker_target_at(q, c.x + 2, c.y + 2) >= T_TAB, "split: a HUD hotbar cell is a target");
			}
			/* the hint row: 4 cells in the pane's own band, in every state */
			for(int state = 0; state < 3; state++) {
				if(state == 1) enter_inventory(0, 0, NULL);
				if(state == 2) { put(0, INVENTORY_SLOT_MAIN, BLOCK_LOG, 3); tap(0, 0, IB_GUI_CLICK, NULL); }
				struct gutil_hint_row row;
				uint8_t acts[8];
				int n = creative_picker_row(q, &row, acts);
				struct rect cell = {0, 0, 0, 0};
				CHECK(n == 4, "split state %d: %d hint cells", state, n);
				CHECK(row.cells[0].legend && acts[row.cells[0].item] == 0, "Move legend first");
				CHECK(row_cell(q, 5, &cell), "split state %d: Close is not in the row", state);
				CHECK(row_cell(q, state ? 2 : 1, &cell), "split state %d: %s is not in the row", state,
					state ? "Pick / Place" : "Take");
				/* list: To inventory; box: Quick move; holding: Place one (Split) */
				CHECK(row_cell(q, state == 0 ? 6 : state == 1 ? 7 : 3, &cell), "split state %d: %s is not in the row",
					state, state == 0 ? "To inventory" : state == 1 ? "Quick move" : "Place one");
				static const char* const words[3][4] = {{"Move", "Take", "To inventory", "Close"},
					{"Move", "Pick", "Quick move", "Close"}, {"Move", "Place", "Place one", "Close"}};
				for(int k = 0; k < n && k < 4; k++)
					CHECK(row.cells[k].label && !strcmp(row.cells[k].label, words[state][k]),
						"split state %d cell %d reads '%s', the picture '%s'", state, k,
						row.cells[k].label ? row.cells[k].label : "(none)", words[state][k]);
				CHECK(row.strip.y >= L.band.y && row.strip.y + row.strip.height <= L.band.y + L.band.height
					&& row.strip.x >= L.band.x && row.strip.x + row.strip.width <= L.band.x + L.band.width,
					"split state %d: hint row outside the pane's band", state);
				for(int k = 0; k < n; k++)
					if(row.cells[k].legend)
						CHECK(creative_picker_target_at(q, row.cells[k].rect.x + 2, row.cells[k].rect.y + 2) < 0,
							"the Move legend is a pointer target");
			}
			continue;
		}
		for(int k = 0; k < 9; k++) {
			struct gutil_button_bounds c = container_live_hotbar_cell(640, H, k);
			CHECK(creative_picker_target_at(q, c.x, c.y) == T_LIVE + k
				&& creative_picker_target_at(q, c.x + c.width - 1, c.y + c.height - 1) == T_LIVE + k,
				"H %d: live cell %d is not the HUD cell", H, k);
		}
		/* the hint row: in the game's strip, at most 5 full, Close kept */
		for(int inv = 0; inv < 2; inv++) {
			if(inv) while(q->tab != TAB_INV) tap(0, 0, IB_GUI_PAGE, NULL);
			struct gutil_hint_row row;
			uint8_t acts[8];
			int n = creative_picker_row(q, &row, acts);
			struct gutil_button_bounds band = screen_ingame_row_band(640, H);
			struct rect close = {0, 0, 0, 0};
			CHECK(n >= 4 && n <= (h ? 4 : 5), "H %d inv %d: %d hint cells", H, inv, n);
			CHECK(row.cells[0].legend && acts[row.cells[0].item] == 0, "Move legend first");
			CHECK(row_cell(q, 5, &close), "H %d inv %d: Close is not in the row", H, inv);
			CHECK(row.strip.y >= band.y && row.strip.y + row.strip.height <= band.y + band.height,
				"H %d: hint row outside the game's strip (%d..%d)", H, band.y, band.y + band.height - 1);
			for(int k = 0; k < n; k++)
				if(row.cells[k].legend)
					CHECK(creative_picker_target_at(q, row.cells[k].rect.x + 2, row.cells[k].rect.y + 2) < 0,
						"the Move legend is a pointer target");
		}
	}
}

/* ---- T: tabs --------------------------------------------------------------- */
static void section_t(void) {
	section = "T";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		open_picker(0, h ? 240 : 480, 0);
		struct creative_picker* q = &pk[0];
		CHECK(q->tab == 0, "opens on Blocks");
		/* a split pane has the six group tabs only (the Inventory is the box) */
		const unsigned TABS = h ? (unsigned)CREATIVE_GROUP_COUNT : CREATIVE_PICKER_TABS;
		for(unsigned k = 1; k <= TABS; k++) {
			upd(0, with(neutral(0), IB_GUI_PAGE), NULL);
			CHECK(q->tab == k % TABS, "+ press %u: tab %u", k, q->tab);
			/* held: no second tab */
			struct input_player_frame hold = neutral(0);
			hold.down[IB_GUI_PAGE] = true;
			for(int f = 0; f < 30; f++) upd(0, hold, NULL);
			CHECK(q->tab == k % TABS, "holding + changed the tab again");
			upd(0, neutral(0), NULL);
		}
		for(unsigned k = 1; k <= TABS; k++) {
			tap(0, 0, IB_GUI_PREVIOUS, NULL);
			CHECK(q->tab == (TABS - k) % TABS, "- press %u: tab %u", k, q->tab);
		}
		upd(0, with(with(neutral(0), IB_GUI_PAGE), IB_GUI_PREVIOUS), NULL);
		CHECK(q->tab == 0, "- and + together changed the tab");
		upd(0, neutral(0), NULL);
		/* a tab press does nothing else that frame */
		struct capture c = {0};
		upd(0, with(with(neutral(0), IB_GUI_PAGE), IB_GUI_CLICK), &c);
		CHECK(q->tab == 1 && sent(&c) == 0, "+ with A: %u request(s)", sent(&c));
	}
	/* no inventory window: six tabs, the Inventory tab is not offered */
	pane_y[0] = 0;
	creative_picker_open(&pk[0], NULL, 0, 640, 240);
	for(unsigned k = 1; k <= 6; k++) {
		tap(0, 2, IB_GUI_PAGE, NULL);
		CHECK(pk[0].tab == k % 6, "no window: + press %u reached tab %u", k, pk[0].tab);
	}
}

/* ---- R: reachability ------------------------------------------------------- */
static void section_r(void) {
	section = "R";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		int H = h ? 240 : 480;
		for(int g = 0; g < CREATIVE_GROUP_COUNT; g++) {
			open_picker(0, H, 0);
			struct creative_picker* q = &pk[0];
			taps(0, 2, IB_GUI_PAGE, g);
			unsigned n = q->count[g];
			CHECK(n == creative_picker_group_count((enum creative_group)g), "group %d count", g);
			/* snake through every entry: Right along a row, Down, Left back... */
			struct item_data want[1];
			uint16_t idx[1];
			unsigned reached = 0;
			for(unsigned e = 0; e < n; e++) {
				/* walk from the top each 9th entry would be slow: step once */
				int col = (int)(q->sel[g] % 9);
				if(q->sel[g] != e) {
					if(e / 9 > q->sel[g] / 9u) {
						while(col > 0) { tap(0, 2, IB_GUI_LEFT, NULL); col--; }
						tap(0, 2, IB_GUI_DOWN, NULL);
					} else
						tap(0, 2, IB_GUI_RIGHT, NULL);
				}
				creative_picker_group_page((enum creative_group)g, e, want, idx, 1);
				if(q->sel[g] == e && hl_index(q) == idx[0]) reached++;
			}
			CHECK(reached == n, "H %d group %d: %u of %u entries reached by pad", H, g, reached, n);
			if(h) {
				/* split: whole pages of 3 rows; Down from the last row stays;
				 * Right past the row's end crosses to the armour cell on that
				 * row, Left from there comes back to the row's last entry */
				CHECK(q->scroll[g] % 3 == 0 && q->sel[g] / 9 >= q->scroll[g] && q->sel[g] / 9 < q->scroll[g] + 3u,
					"split group %d: page scroll %u for row %u", g, q->scroll[g], q->sel[g] / 9);
				unsigned at = q->sel[g], row = at / 9 - q->scroll[g];
				tap(0, 2, IB_GUI_DOWN, NULL);
				CHECK(!in_box(q) && q->sel[g] == at, "split group %d: Down from the last row moved", g);
				tap(0, 2, IB_GUI_RIGHT, NULL); /* the last entry: nothing right of it */
				CHECK(in_box(q) && box_wire(q) == (int)(INVENTORY_SLOT_ARMOR + row),
					"split group %d: Right from row %u reached wire %d", g, row, box_wire(q));
				tap(0, 2, IB_GUI_LEFT, NULL);
				unsigned back = (q->scroll[g] + row) * 9 + 8;
				CHECK(!in_box(q) && q->sel[g] == (back < n ? back : n - 1) && hl_index(q) >= 0,
					"split group %d: Left from the armour column returned to entry %u", g, q->sel[g]);
				taps(0, 2, IB_GUI_UP, 40);
				CHECK(q->sel[g] < 9 && q->scroll[g] == 0, "split group %d: Up walks back to the first page", g);
				continue;
			}
			/* Down from the last row: the live cell with the same column */
			int col = (int)(q->sel[g] % 9);
			tap(0, 2, IB_GUI_DOWN, NULL);
			CHECK(creative_picker_highlight(q, NULL) == T_LIVE + col, "H %d group %d: Down from the last row",
				H, g);
			taps(0, 2, IB_GUI_LEFT, 9);
			CHECK(creative_picker_highlight(q, NULL) == T_LIVE, "Left along the live hotbar stops at cell 0");
			for(int k = 1; k < 9; k++) {
				tap(0, 2, IB_GUI_RIGHT, NULL);
				CHECK(creative_picker_highlight(q, NULL) == T_LIVE + k, "live cell %d reached", k);
			}
			tap(0, 2, IB_GUI_RIGHT, NULL);
			tap(0, 2, IB_GUI_DOWN, NULL);
			CHECK(creative_picker_highlight(q, NULL) == T_LIVE + 8, "the live row has no wrap and no Down");
			tap(0, 2, IB_GUI_UP, NULL);
			CHECK(creative_picker_highlight(q, NULL) < T_LIVE && hl_index(q) >= 0,
				"Up from the live hotbar returns to an entry");
			/* the highlight is always a real entry: empty tail cells are no target */
			CHECK(q->sel[g] < n, "selection past the group's end");
		}
		if(h) {
			/* split: every one of the box's 40 slots, and the list again, by
			 * real presses (a search over the picker's states) */
			open_picker(0, H, 0);
			struct creative_picker* q = &pk[0];
			enter_inventory(0, 2, NULL);
			CHECK(in_box(q) && box_wire(q) == INVENTORY_SLOT_MAIN, "ten Rights: the first bag slot (wire %d)", box_wire(q));
			CHECK(q->slot_count == 40, "split: %u slot descriptors", q->slot_count);
			static struct creative_picker states[64];
			bool seen[CREATIVE_PICKER_SLOTS] = {false}, list_again = false;
			int top = 0;
			seen[q->menu.selected] = true;
			states[top++] = *q;
			static const enum input_button dirs[4] = {IB_GUI_UP, IB_GUI_DOWN, IB_GUI_LEFT, IB_GUI_RIGHT};
			while(top) {
				struct creative_picker from = states[--top];
				for(int d = 0; d < 4; d++) {
					*q = from;
					tap(0, 2, dirs[d], NULL);
					if(!in_box(q)) { list_again = true; continue; }
					if(!seen[q->menu.selected] && top < 64) { seen[q->menu.selected] = true; states[top++] = *q; }
				}
			}
			for(size_t k = 0; k < 40; k++)
				CHECK(seen[k], "split: slot %u (wire %u) not reachable by pad", (unsigned)k, (unsigned)pk[0].slots[k].slot);
			CHECK(list_again, "split: no way back from the Inventory box to the list");
			bool wire[INVENTORY_SIZE] = {false};
			for(size_t k = 0; k < q->slot_count; k++) {
				CHECK(!wire[q->slots[k].slot], "wire slot %u twice", (unsigned)q->slots[k].slot);
				wire[q->slots[k].slot] = true;
			}
			for(size_t w = 0; w < INVENTORY_SIZE; w++)
				CHECK(wire[w] == (w >= INVENTORY_SLOT_ARMOR), "split: wire slot %u %s", (unsigned)w,
					wire[w] ? "has a descriptor (the 2x2 is not shown)" : "has no descriptor");
			/* the picture's grid: bag column 4 down to hotbar cell 4 and back */
			open_picker(0, H, 0);
			enter_inventory(0, 2, NULL);
			taps(0, 2, IB_GUI_RIGHT, 4);
			taps(0, 2, IB_GUI_DOWN, 3);
			CHECK(box_wire(q) == INVENTORY_SLOT_HOTBAR + 4, "split: Down from bag column 4 reached wire %d", box_wire(q));
			tap(0, 2, IB_GUI_DOWN, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_HOTBAR + 4, "split: Down on the hotbar row moved");
			tap(0, 2, IB_GUI_UP, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_MAIN + 18 + 4, "split: Up from hotbar cell 4 reached wire %d", box_wire(q));
			/* hotbar cell 0 <-> boots; the armour column top to bottom */
			tap(0, 2, IB_GUI_DOWN, NULL);
			taps(0, 2, IB_GUI_LEFT, 4);
			CHECK(box_wire(q) == INVENTORY_SLOT_HOTBAR, "split: Left along the hotbar row stops at cell 0 first");
			tap(0, 2, IB_GUI_LEFT, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_ARMOR + 3, "split: Left from hotbar cell 0 is the boots (wire %d)", box_wire(q));
			tap(0, 2, IB_GUI_DOWN, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_ARMOR + 3, "split: Down from the boots moved to wire %d", box_wire(q));
			tap(0, 2, IB_GUI_RIGHT, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_HOTBAR, "split: Right from the boots is hotbar cell 0");
			tap(0, 2, IB_GUI_LEFT, NULL);
			for(int k = 3; k > 0; k--) {
				tap(0, 2, IB_GUI_UP, NULL);
				CHECK(box_wire(q) == INVENTORY_SLOT_ARMOR + k - 1, "split: Up the armour column: wire %d", box_wire(q));
			}
			tap(0, 2, IB_GUI_UP, NULL);
			CHECK(box_wire(q) == INVENTORY_SLOT_ARMOR, "split: Up from the helmet moved");
			for(int k = 0; k < 3; k++) {
				tap(0, 2, IB_GUI_RIGHT, NULL);
				CHECK(box_wire(q) == (int)(INVENTORY_SLOT_MAIN + 9 * k), "split: Right from armour %d is bag row %d (wire %d)",
					k, k, box_wire(q));
				tap(0, 2, IB_GUI_LEFT, NULL);
				tap(0, 2, IB_GUI_DOWN, NULL);
			}
			/* the boots: Left goes back to the list's last row */
			CHECK(box_wire(q) == INVENTORY_SLOT_ARMOR + 3, "the boots again");
			tap(0, 2, IB_GUI_LEFT, NULL);
			CHECK(!in_box(q) && q->sel[0] == 2 * 9 + 8, "split: Left from the boots: list entry %u", q->sel[0]);
			continue;
		}
		/* Inventory: every slot reachable by the D-pad's own rule */
		open_picker(0, H, 0);
		struct creative_picker* q = &pk[0];
		tap(0, 2, IB_GUI_PREVIOUS, NULL);
		CHECK(q->tab == TAB_INV, "- from Blocks is Inventory");
		CHECK(q->slot_count == (h ? 40 : 45), "H %d: %u slot descriptors", H, q->slot_count);
		bool seen[CREATIVE_PICKER_SLOTS] = {false};
		size_t stack[CREATIVE_PICKER_SLOTS], top = 0;
		seen[q->menu.selected] = true;
		stack[top++] = q->menu.selected;
		while(top) {
			size_t at = stack[--top];
			static const int dirs[4] = {-1, 1, -2, 2};
			for(int d = 0; d < 4; d++) {
				struct container_menu m = q->menu;
				size_t to = container_menu_live_step(&m, q->slots, q->slot_count, at, dirs[d]);
				if(to < q->slot_count && !seen[to]) { seen[to] = true; stack[top++] = to; }
			}
		}
		for(size_t k = 0; k < q->slot_count; k++)
			CHECK(seen[k], "H %d: Inventory slot %u (wire %u) not reachable by pad", H, (unsigned)k,
				(unsigned)q->slots[k].slot);
		/* wire ids: the real window 0 */
		bool wire[INVENTORY_SIZE] = {false};
		for(size_t k = 0; k < q->slot_count; k++) wire[q->slots[k].slot] = true;
		for(size_t s = INVENTORY_SLOT_ARMOR; s < INVENTORY_SIZE; s++)
			CHECK(wire[s], "H %d: wire slot %u has no descriptor", H, (unsigned)s);
		CHECK(wire[INVENTORY_SLOT_OUTPUT] == !h && wire[INVENTORY_SLOT_CRAFTING] == !h,
			"the 2x2 is on the full Inventory tab only");
		/* opening focus = first bag slot; Down x3 = live cell 0 (same column) */
		CHECK(q->slots[q->menu.selected].slot == INVENTORY_SLOT_MAIN, "Inventory opens on the first bag slot");
		taps(0, 2, IB_GUI_RIGHT, 4);
		taps(0, 2, IB_GUI_DOWN, 3);
		CHECK(container_menu_live_index(&q->menu, q->menu.selected) == 4,
			"H %d: Down from bag column 4 reached live cell %d", H,
			container_menu_live_index(&q->menu, q->menu.selected));
		CHECK(q->slots[q->menu.selected].slot == INVENTORY_SLOT_HOTBAR + 4, "live cell 4 is wire slot 40");
		tap(0, 2, IB_GUI_UP, NULL);
		CHECK(q->slots[q->menu.selected].slot == INVENTORY_SLOT_MAIN + 18 + 4,
			"H %d: Up from live cell 4 returned to wire %u", H, (unsigned)q->slots[q->menu.selected].slot);
		/* the armour rail by pad: Left from the bag's first column, then Down */
		taps(0, 2, IB_GUI_UP, 2);
		taps(0, 2, IB_GUI_LEFT, 4);
		/* full: the rail stands above the bag's first column; split: left of it */
		tap(0, 2, h ? IB_GUI_LEFT : IB_GUI_UP, NULL);
		CHECK(q->slots[q->menu.selected].slot >= INVENTORY_SLOT_ARMOR
			&& q->slots[q->menu.selected].slot < INVENTORY_SLOT_ARMOR + 4,
			"H %d: Left from the bag reached wire %u, not the armour rail", H,
			(unsigned)q->slots[q->menu.selected].slot);
		taps(0, 2, IB_GUI_UP, 4);
		for(int k = 0; k < 4; k++) {
			CHECK(q->slots[q->menu.selected].slot == INVENTORY_SLOT_ARMOR + (size_t)k,
				"H %d: armour slot %d by pad is wire %u", H, k, (unsigned)q->slots[q->menu.selected].slot);
			tap(0, 2, IB_GUI_DOWN, NULL);
		}
	}
}

/* ---- K: Take ---------------------------------------------------------------- */
static void section_k(void) {
	section = "K";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		open_picker(0, h ? 240 : 480, 0);
		struct creative_picker* q = &pk[0];
		taps(0, 2, IB_GUI_RIGHT, 3);
		taps(0, 2, IB_GUI_DOWN, 1);
		int want = hl_index(q);
		struct item_data it;
		CHECK(want >= 0 && creative_picker_entry((size_t)want, &it), "a highlighted entry");
		struct capture c = {0};
		struct input_player_frame a = with(neutral(2), IB_GUI_CLICK);
		CHECK(upd(0, a, &c) == CREATIVE_PICKER_KEEP, "Take keeps the picker open");
		CHECK(c.gives == 1 && sent(&c) == 1, "one A: %u give(s), %u request(s)", c.gives, sent(&c));
		CHECK(c.last.payload.creative_give.id == it.id
			&& c.last.payload.creative_give.durability == it.durability,
			"the give is item %u, the highlighted entry is %u", c.last.payload.creative_give.id, it.id);
		/* held: no repeat */
		a.pressed[IB_GUI_CLICK] = false;
		for(int f = 0; f < 90; f++) upd(0, a, &c);
		CHECK(c.gives == 1, "holding A sent %u gives", c.gives);
		upd(0, neutral(2), &c);
		tap(0, 2, IB_GUI_CLICK, &c);
		CHECK(c.gives == 2, "a second press takes a second one");
		/* A with a direction on the same frame takes nothing (R-B) */
		c = (struct capture) {0};
		upd(0, with(with(neutral(2), IB_GUI_RIGHT), IB_GUI_CLICK), &c);
		upd(0, neutral(2), &c);
		CHECK(sent(&c) == 0, "A + Right on one frame sent %u", sent(&c));
		/* dye colours keep their damage value */
		while(q->tab != CREATIVE_GROUP_MISC) tap(0, 2, IB_GUI_PAGE, NULL);
		struct item_data misc[45];
		uint16_t misc_at[45];
		size_t got = creative_picker_group_page(CREATIVE_GROUP_MISC, 0, misc, misc_at, 45);
		int dye = -1;
		for(size_t e = 0; e < got && dye < 0; e++)
			if(misc[e].id == ITEM_DYE && misc[e].durability != 0) dye = (int)e;
		CHECK(dye >= 0, "a dye colour in the first 45 Other entries");
		if(dye >= 0) {
			taps(0, 2, IB_GUI_DOWN, dye / 9);
			taps(0, 2, IB_GUI_RIGHT, dye % 9);
			c = (struct capture) {0};
			tap(0, 2, IB_GUI_CLICK, &c);
			CHECK(c.gives == 1 && c.last.payload.creative_give.id == ITEM_DYE
				&& c.last.payload.creative_give.durability == misc[dye].durability,
				"a dye colour is granted with its damage value (%u, want %u)",
				c.last.payload.creative_give.durability, misc[dye].durability);
		}
		if(h) {
			/* split: To inventory (Quick move) = ONE bag-first give of the
			 * highlighted entry; no repeat; never with a direction */
			open_picker(0, 240, 0);
			taps(0, 2, IB_GUI_RIGHT, 2);
			want = hl_index(q);
			creative_picker_entry((size_t)want, &it);
			c = (struct capture) {0};
			struct input_player_frame z = with(neutral(2), IB_GUI_QUICK_MOVE);
			CHECK(upd(0, z, &c) == CREATIVE_PICKER_KEEP && c.gives == 1 && c.to_inv == 1 && sent(&c) == 1,
				"To inventory: %u give(s), %u to the inventory, %u request(s)", c.gives, c.to_inv, sent(&c));
			CHECK(c.last.payload.creative_give.id == it.id && c.last.payload.creative_give.durability == it.durability,
				"To inventory gives item %u, the highlight is %u", c.last.payload.creative_give.id, it.id);
			z.pressed[IB_GUI_QUICK_MOVE] = false;
			for(int f = 0; f < 90; f++) upd(0, z, &c);
			CHECK(c.gives == 1, "holding Quick move sent %u gives", c.gives);
			upd(0, neutral(2), &c);
			c = (struct capture) {0};
			upd(0, with(with(neutral(2), IB_GUI_RIGHT), IB_GUI_QUICK_MOVE), &c);
			upd(0, neutral(2), &c);
			CHECK(sent(&c) == 0, "Quick move + Right on one frame sent %u", sent(&c));
			/* a plain Take never asks for the inventory */
			c = (struct capture) {0};
			tap(0, 2, IB_GUI_CLICK, &c);
			CHECK(c.gives == 1 && c.to_inv == 0, "Take set to_inventory");
			/* in the Inventory box A and Quick move are window clicks, never a give */
			open_picker(0, 240, 0);
			put(0, INVENTORY_SLOT_MAIN, BLOCK_STONE, 7);
			enter_inventory(0, 2, NULL);
			c = (struct capture) {0};
			tap(0, 2, IB_GUI_QUICK_MOVE, &c);
			CHECK(c.gives == 0 && c.clicks == 1 && c.last.payload.window_click.quick_move
				&& c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN,
				"Quick move in the box: %u give(s), %u click(s)", c.gives, c.clicks);
			continue;
		}
		/* full screen: Quick move takes nothing (the Inventory tab is the way) */
		c = (struct capture) {0};
		tap(0, 2, IB_GUI_QUICK_MOVE, &c);
		CHECK(sent(&c) == 0, "full screen: Quick move on the list sent %u request(s)", sent(&c));
		/* a live hotbar cell is no catalogue target */
		open_picker(0, h ? 240 : 480, 0);
		put(0, INVENTORY_SLOT_HOTBAR + 2, BLOCK_STONE, 7);
		q->live = 2;
		c = (struct capture) {0};
		tap(0, 2, IB_GUI_CLICK, &c);
		CHECK(sent(&c) == 0, "A on a focused Blocks hotbar cell sent %u request(s)", sent(&c));
	}
}

/* ---- P: the pointer rule ---------------------------------------------------- */
static void section_p(void) {
	section = "P";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		int H = h ? 240 : 480, py = h ? 240 : 0;
		int x3, y3, x5, y5;
		struct capture c;
		struct creative_picker* q = &pk[1];
#define OPEN() do { open_picker(1, H, py); cell_centre(q, 3, &x3, &y3); cell_centre(q, 5, &x5, &y5); \
		c = (struct capture) {0}; } while(0)
		/* (2) arrives on a cell and A on the SAME frame: nothing */
		OPEN();
		upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_CLICK), &c);
		CHECK(sent(&c) == 0, "H %d: pointer arrived + A on one frame sent %u", H, sent(&c));
		upd(1, at(1, neutral(0), x3, y3), &c);
		/* rested a full frame, fresh A: exactly that cell */
		upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_CLICK), &c);
		CHECK(c.gives == 1 && hl_index(q) == q->view_index[3], "H %d: settled A on cell 3: %u give(s)", H, c.gives);
		struct item_data it;
		creative_picker_entry(q->view_index[3], &it);
		CHECK(c.last.payload.creative_give.id == it.id, "the give is the cell under the pointer");
		/* (2b) moves to another cell and presses on the arrival frame: nothing */
		upd(1, at(1, neutral(0), x3, y3), &c);
		c = (struct capture) {0};
		upd(1, with(at(1, neutral(0), x5, y5), IB_GUI_CLICK), &c);
		CHECK(sent(&c) == 0, "H %d: moved onto cell 5 + A on one frame sent %u", H, sent(&c));
		/* (1) pointer rests on X, the D-pad moves the focus to Y, A: nothing for Y */
		OPEN();
		upd(1, at(1, neutral(0), x3, y3), &c);
		upd(1, at(1, neutral(0), x3, y3), &c);
		upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_RIGHT), &c);
		upd(1, at(1, neutral(0), x3, y3), &c);
		CHECK(creative_picker_highlight(q, NULL) == T_CELL + 4, "the D-pad moved the highlight to cell 4");
		upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_CLICK), &c);
		CHECK(sent(&c) == 0, "H %d: pointer on 3, focus on 4, A sent %u", H, sent(&c));
		CHECK(creative_picker_highlight(q, NULL) == T_CELL + 3, "that press brings the highlight back under the pointer");
		/* (3) blank space, box edge, the Move legend, the Take word, the world */
		OPEN();
		struct creative_picker_layout L;
		lay(q, &L);
		struct gutil_hint_row row;
		uint8_t acts[8];
		creative_picker_row(q, &row, acts);
		struct rect take = {0, 0, 0, 0}, toinv = {0, 0, 0, 0};
		CHECK(row_cell(q, 1, &take), "Take is in the row");
		if(h) CHECK(row_cell(q, 6, &toinv), "To inventory is in the split row");
		/* split adds: the To inventory word, the Inventory title, the gap
		 * between the two boxes (full: the Take word and the world again) */
		int spots[8][2] = {
			{L.box.x + 3, L.box.y + 3},
			{L.strip.x + 5, L.strip.y + 5},
			{row.cells[0].rect.x + 2, row.cells[0].rect.y + 2},
			{take.x + 2, take.y + 2},
			{16, H - 4},
			{h ? toinv.x + 2 : take.x + 2, h ? toinv.y + 2 : take.y + 2},
			{h ? L.title_x + 4 : 16, h ? L.title_y + 4 : H - 4},
			{h ? L.box.x + L.box.width + 3 : 16, h ? L.box.y + 40 : H - 4}};
		for(int s = 0; s < 8; s++) {
			taps(1, 0, IB_GUI_RIGHT, 1); /* a D-pad highlight exists */
			for(int f = 0; f < 3; f++) upd(1, at(1, neutral(0), spots[s][0], spots[s][1]), &c);
			upd(1, with(at(1, neutral(0), spots[s][0], spots[s][1]), IB_GUI_CLICK), &c);
			upd(1, at(1, neutral(0), spots[s][0], spots[s][1]), &c);
			CHECK(sent(&c) == 0, "H %d: A with the pointer on spot %d sent %u", H, s, sent(&c));
			upd(1, with(at(1, neutral(0), spots[s][0], spots[s][1]), IB_GUI_QUICK_MOVE), &c);
			upd(1, at(1, neutral(0), spots[s][0], spots[s][1]), &c);
			CHECK(sent(&c) == 0, "H %d: Quick move with the pointer on spot %d sent %u", H, s, sent(&c));
		}
		if(h) {
			/* To inventory by pointer: only the entry the pointer has rested
			 * on; the arrival frame and a D-pad highlight elsewhere give nothing */
			OPEN();
			upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_QUICK_MOVE), &c);
			CHECK(sent(&c) == 0, "split: pointer arrived + Quick move on one frame sent %u", sent(&c));
			upd(1, at(1, neutral(0), x3, y3), &c);
			upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_QUICK_MOVE), &c);
			struct item_data e3;
			creative_picker_entry(q->view_index[3], &e3);
			CHECK(c.gives == 1 && c.to_inv == 1 && c.last.payload.creative_give.id == e3.id
				&& hl_index(q) == q->view_index[3], "split: settled Quick move on cell 3: %u give(s)", c.gives);
			upd(1, at(1, neutral(0), x3, y3), &c);
			upd(1, with(at(1, neutral(0), x3, y3), IB_GUI_RIGHT), &c);
			upd(1, at(1, neutral(0), x3, y3), &c);
			c = (struct capture) {0};
			upd(1, with(at(1, neutral(0), x5, y5), IB_GUI_QUICK_MOVE), &c);
			CHECK(sent(&c) == 0, "split: moved onto cell 5 + Quick move on one frame sent %u", sent(&c));
		}
		/* (4) lost for one frame (+ D-pad that frame), back over Close, A: nothing */
		OPEN();
		struct rect close = {0, 0, 0, 0};
		CHECK(row_cell(q, 5, &close), "Close is in the row");
		upd(1, at(1, neutral(0), x3, y3), &c);
		upd(1, at(1, neutral(0), x3, y3), &c);
		int before = creative_picker_highlight(q, NULL);
		upd(1, with(neutral(0), IB_GUI_RIGHT), &c); /* the loss frame */
		CHECK(creative_picker_highlight(q, NULL) == before, "H %d: the loss frame moved the highlight", H);
		CHECK(upd(1, with(at(1, neutral(0), close.x + 4, close.y + 4), IB_GUI_CLICK), &c) == CREATIVE_PICKER_KEEP
			&& sent(&c) == 0, "H %d: reacquired over Close + A closed the picker", H);
		/* ... and a rested Close with a fresh A does close */
		upd(1, at(1, neutral(0), close.x + 4, close.y + 4), &c);
		CHECK(upd(1, with(at(1, neutral(0), close.x + 4, close.y + 4), IB_GUI_CLICK), &c) == CREATIVE_PICKER_CLOSE,
			"H %d: settled Close did not close", H);
		CHECK(c.closes == 0 && c.gives == 0, "a Blocks-only close sends no window request");
		/* tabs by pointer: arrival + A nothing; rested + A that tab */
		OPEN();
		lay(q, &L);
		struct creative_picker_rect t3 = L.tabs[3];
		upd(1, with(at(1, neutral(0), t3.x + 4, t3.y + 4), IB_GUI_CLICK), &c);
		CHECK(q->tab == 0, "H %d: pointer arrived on a tab + A changed the tab", H);
		upd(1, at(1, neutral(0), t3.x + 4, t3.y + 4), &c);
		upd(1, with(at(1, neutral(0), t3.x + 4, t3.y + 4), IB_GUI_CLICK), &c);
		CHECK(q->tab == 3 && sent(&c) == 0, "H %d: settled A on tab 3 -> tab %u", H, q->tab);
		/* the page changed under a resting pointer: the next A needs a new settle */
		upd(1, at(1, neutral(0), t3.x + 4, t3.y + 4), &c);
		/* a scroll under a resting pointer is a new target */
		OPEN();
		int rows = h ? 3 : 5;
		int xb, yb;
		cell_centre(q, (rows - 1) * 9, &xb, &yb);
		taps(1, 0, IB_GUI_DOWN, rows - 1); /* the bottom row */
		upd(1, at(1, neutral(0), xb, yb), &c);
		upd(1, at(1, neutral(0), xb, yb), &c);
		int under = q->view_index[(rows - 1) * 9];
		upd(1, with(with(at(1, neutral(0), xb, yb), IB_GUI_DOWN), IB_GUI_CLICK), &c); /* scrolls */
		CHECK(q->scroll[0] == (h ? 3 : 1) && q->view_index[(rows - 1) * 9] != under,
			"Down from the bottom row scrolls (split: the next page)");
		CHECK(sent(&c) == 0, "H %d: Down + A on the scroll frame sent %u", H, sent(&c));
		/* (5) pointer off screen: D-pad + A (Classic, GameCube, Remote lowered) */
		for(int fam = 0; fam < 3; fam++) {
			open_picker(1, H, py);
			c = (struct capture) {0};
			taps(1, fam, IB_GUI_RIGHT, 2);
			int want = hl_index(q);
			tap(1, fam, IB_GUI_CLICK, &c);
			CHECK(c.gives == 1 && want == q->view_index[2], "H %d family %d: D-pad + A gave %u", H, fam, c.gives);
		}
		/* Inventory tab (split: the Inventory box, always on screen): slots
		 * under the container's own pointer rule */
		OPEN();
		put(1, INVENTORY_SLOT_MAIN + 1, BLOCK_COBBLESTONE, 8);
		if(!h) {
			tap(1, 0, IB_GUI_PREVIOUS, NULL);
			CHECK(q->tab == TAB_INV, "Inventory tab");
		} else
			CHECK(q->tab == 0 && !in_box(q), "split: the highlight starts on the list");
		const struct container_slot* s1 = NULL;
		for(size_t k = 0; k < q->slot_count; k++)
			if(q->slots[k].slot == INVENTORY_SLOT_MAIN + 1) s1 = &q->slots[k];
		int sx = s1->x + s1->extent / 2, sy = s1->y + s1->extent / 2;
		upd(1, with(at(1, neutral(0), sx, sy), IB_GUI_CLICK), &c);
		CHECK(c.clicks == 0, "H %d: pointer arrived on a slot + A clicked it", H);
		upd(1, at(1, neutral(0), sx, sy), &c);
		upd(1, with(at(1, neutral(0), sx, sy), IB_GUI_CLICK), &c);
		CHECK(c.clicks == 1 && c.last.payload.window_click.window == WINDOWC_INVENTORY
			&& c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN + 1 && c.gives == 0,
			"H %d: settled A on bag slot 10: %u click(s), slot %u", H, c.clicks,
			(unsigned)c.last.payload.window_click.slot);
		if(h) CHECK(in_box(q) && box_wire(q) == INVENTORY_SLOT_MAIN + 1, "split: the click put the highlight on the slot");
		upd(1, at(1, neutral(0), sx, sy), &c);
		/* blank space and the Pick word click nothing */
		struct rect pick = {0, 0, 0, 0};
		CHECK(row_cell(q, 2, &pick), "Pick is in the row");
		lay(q, &L);
		int inv_spots[3][2] = {{h ? L.inv_box.x + 3 : L.box.x + 3, h ? L.inv_box.y + 3 : L.box.y + 3},
			{pick.x + 2, pick.y + 2}, {16, H - 4}};
		for(int s = 0; s < 3; s++) {
			unsigned clicks = c.clicks;
			for(int f = 0; f < 3; f++) upd(1, at(1, neutral(0), inv_spots[s][0], inv_spots[s][1]), &c);
			upd(1, with(at(1, neutral(0), inv_spots[s][0], inv_spots[s][1]), IB_GUI_CLICK), &c);
			upd(1, at(1, neutral(0), inv_spots[s][0], inv_spots[s][1]), &c);
			CHECK(c.clicks == clicks, "H %d: Inventory, A with the pointer on spot %d clicked a slot", H, s);
		}
		CHECK(c.closes == 0 && c.gives == 0, "no close, no give from the Inventory tab");
		if(h) {
			/* split: the D-pad's highlight is on the LIST and the pointer comes
			 * to rest on a slot without owning the highlight (it re-appeared
			 * where it was): a fresh A still acts on the slot under it and
			 * nothing else -- the container's rule -- and the highlight goes
			 * there. (Found by test_mp_container_wire: the click was dropped.) */
			OPEN();
			put(1, INVENTORY_SLOT_MAIN + 1, BLOCK_COBBLESTONE, 8);
			tap(1, 0, IB_GUI_RIGHT, &c);
			CHECK(!in_box(q), "the highlight is on the list");
			upd(1, at(1, neutral(0), sx, sy), &c);
			upd(1, at(1, neutral(0), sx, sy), &c);
			CHECK(!in_box(q), "a resting pointer that did not move took the highlight");
			upd(1, with(at(1, neutral(0), sx, sy), IB_GUI_CLICK), &c);
			CHECK(c.clicks == 1 && c.gives == 0 && c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN + 1,
				"split: A on a rested slot while the list had the highlight: %u click(s), %u give(s)", c.clicks, c.gives);
			CHECK(in_box(q) && box_wire(q) == INVENTORY_SLOT_MAIN + 1, "the highlight did not go to the clicked slot");
		}
#undef OPEN
	}
}

/* ---- S: split, two owners --------------------------------------------------- */
static void section_s(void) {
	section = "S";
	world(true, false);
	open_picker(0, 240, 0);
	open_picker(1, 240, 240);
	struct capture c0 = {0}, c1 = {0};
	taps(1, 2, IB_GUI_PAGE, 2);
	taps(1, 2, IB_GUI_RIGHT, 3);
	CHECK(pk[1].tab == 2 && pk[0].tab == 0, "P2 changed its own tab only");
	CHECK(pk[1].sel[2] == 3 && pk[0].sel[0] == 0 && pk[0].sel[2] == 0, "independent focus");
	struct creative_picker saved = pk[0];
	tap(1, 2, IB_GUI_CLICK, &c1);
	CHECK(c1.gives == 1 && !memcmp(&saved, &pk[0], sizeof saved), "P2's Take left P1's picker alone");
	/* P2's pointer in P1's pane is not P1's pointer and not P2's */
	int x, y;
	cell_centre(&pk[0], 4, &x, &y);
	struct input_player_frame f = neutral(0);
	f.pointer_valid = true; f.pointer_x = (float)x; f.pointer_y = (float)y; /* framebuffer rows of P1's pane */
	for(int k = 0; k < 3; k++) upd(1, f, &c1);
	CHECK(!pk[1].pointer_available, "a pointer in the other pane is this pane's pointer");
	c1 = (struct capture) {0};
	int want = hl_index(&pk[1]);
	upd(1, with(f, IB_GUI_CLICK), &c1);
	struct item_data it;
	creative_picker_entry((size_t)want, &it);
	CHECK(c1.gives == 1 && c1.last.payload.creative_give.id == it.id,
		"pointer outside the pane: D-pad + A acts on the owner's own highlight");
	CHECK(!memcmp(&saved, &pk[0], sizeof saved) && sent(&c0) == 0, "P1 untouched");
	/* through the host: P2 opens, takes and closes; P1's session is untouched */
	reset_session(0);
	reset_session(1);
	struct client_session untouched = gstate.players[0];
	struct input_player_frame open = with(neutral(2), IB_OPEN_INVENTORY);
	c1 = (struct capture) {0};
	CHECK(local_menu_host_frame(&gstate.players[1], 1, &open, 0, 240, 640, 240, .016F, capture_send, &c1)
		&& gstate.players[1].menu_host.mode == LOCAL_MENU_CREATIVE, "P2 opens the picker");
	struct input_player_frame n = neutral(2), a = with(neutral(2), IB_GUI_CLICK);
	local_menu_host_frame(&gstate.players[1], 1, &n, 0, 240, 640, 240, .016F, capture_send, &c1);
	local_menu_host_frame(&gstate.players[1], 1, &a, 0, 240, 640, 240, .016F, capture_send, &c1);
	CHECK(c1.gives == 1 && c1.last.payload.creative_give.id == BLOCK_STONE, "P2 takes Stone through the host");
	local_menu_host_frame(&gstate.players[1], 1, &n, 0, 240, 640, 240, .016F, capture_send, &c1);
	struct input_player_frame home = with(neutral(2), IB_HOME);
	local_menu_host_frame(&gstate.players[1], 1, &home, 0, 240, 640, 240, .016F, capture_send, &c1);
	CHECK(!local_menu_host_active(&gstate.players[1]), "Home closes P2's picker");
	CHECK(!memcmp(&untouched, &gstate.players[0], sizeof untouched), "P1's session changed");
}

/* ---- I: the Inventory tab is window 0 --------------------------------------- */
static void section_i(void) {
	section = "I";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		open_picker(0, h ? 240 : 480, 0);
		struct creative_picker* q = &pk[0];
		struct window_container* wc = &wcs[0];
		put(0, INVENTORY_SLOT_MAIN, BLOCK_LOG, 16);
		struct capture c = {0};
		enter_inventory(0, 2, &c);
		CHECK((h ? in_box(q) && box_wire(q) == INVENTORY_SLOT_MAIN : q->tab == TAB_INV) && sent(&c) == 0,
			"entering the Inventory tab / box sends nothing");
		tap(0, 2, IB_GUI_CLICK, &c);
		struct item_data held;
		CHECK(c.clicks == 1 && c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN
			&& !c.last.payload.window_click.right_click && !c.last.payload.window_click.quick_move,
			"A on the first bag slot is a plain window click on slot 9");
		CHECK(inventory_get_picked_item(windowc_get_latest(wc), &held) && held.id == BLOCK_LOG && held.count == 16,
			"the click is predicted like any inventory click");
		/* tab change with a held stack: nothing sent, the stack stays held */
		unsigned before = sent(&c);
		tap(0, 2, IB_GUI_PAGE, &c);
		/* split: + shows the next group; the highlight stays in the box */
		CHECK(q->tab == (h ? 1 : 0) && sent(&c) == before, "leaving the tab sent %u request(s)", sent(&c) - before);
		CHECK(inventory_get_picked_item(windowc_get_latest(wc), &held) && held.count == 16,
			"the held stack was dropped by a tab change");
		CHECK(windowc_actions_pending(wc), "the pending click is still pending after the tab change");
		tap(0, 2, IB_GUI_PREVIOUS, &c);
		CHECK((h ? q->tab == 0 && in_box(q) : q->tab == TAB_INV)
			&& q->slots[q->menu.selected].slot == INVENTORY_SLOT_MAIN,
			"back on the Inventory tab the focus is where it was");
		/* B = split click (right click) on a slot */
		taps(0, 2, IB_GUI_RIGHT, 1);
		c = (struct capture) {0};
		tap(0, 2, IB_GUI_SPLIT, &c);
		CHECK(c.clicks == 1 && c.last.payload.window_click.right_click
			&& c.last.payload.window_click.slot == INVENTORY_SLOT_MAIN + 1, "Split is a right click on slot 10");
		/* Close: a remote-style immediate close is not in play; local authority
		 * waits for the pending clicks, then ONE close-window request */
		windowc_commit_pending(wc);
		c = (struct capture) {0};
		enum creative_picker_action r = upd(0, with(neutral(2), IB_INVENTORY), &c);
		for(int f = 0; f < 8 && r == CREATIVE_PICKER_KEEP; f++) r = upd(0, neutral(2), &c);
		CHECK(r == CREATIVE_PICKER_CLOSE && c.closes == 1 && c.clicks == 0 && c.gives == 0
			&& c.last.payload.window_close.window == WINDOWC_INVENTORY,
			"H %d: Close after the Inventory tab: result %d, %u close(s), %u click(s)", h ? 240 : 480, r,
			c.closes, c.clicks);
		/* a close while window 0 still owes a reply waits, and never gives up */
		open_picker(0, h ? 240 : 480, 0);
		put(0, INVENTORY_SLOT_MAIN, BLOCK_LOG, 16);
		enter_inventory(0, 2, NULL);
		tap(0, 2, IB_GUI_CLICK, NULL);
		c = (struct capture) {0};
		r = upd(0, with(neutral(2), IB_INVENTORY), &c);
		for(int f = 0; f < 5 && r == CREATIVE_PICKER_KEEP; f++) r = upd(0, neutral(2), &c);
		CHECK(r == CREATIVE_PICKER_KEEP && c.closes == 0, "close sent while a click was unacknowledged");
		/* ... and neither a tab press nor A does anything while it waits */
		upd(0, with(neutral(2), IB_GUI_PAGE), &c);
		CHECK(q->tab == (h ? 0 : TAB_INV) && sent(&c) == 0, "input acted during a pending close");
		windowc_commit_pending(&wcs[0]);
		r = upd(0, neutral(2), &c);
		CHECK(r == CREATIVE_PICKER_CLOSE && c.closes == 1, "the close goes out once the window is settled");
		/* never visited: no window request at all */
		open_picker(0, h ? 240 : 480, 0);
		c = (struct capture) {0};
		CHECK(upd(0, with(neutral(2), IB_INVENTORY), &c) == CREATIVE_PICKER_CLOSE && sent(&c) == 0,
			"a Blocks-only visit closed with %u request(s)", sent(&c));
	}
}

/* ---- L: full <-> split ------------------------------------------------------ */
static void section_l(void) {
	section = "L";
	world(true, false);
	reset_session(0);
	/* drive a full-screen picker, then hand it over as main.c does */
	struct creative_picker full;
	creative_picker_open(&full, &gstate.players[0], 0, 640, 480);
	pk[0] = full; pane_y[0] = 0;
	/* B48-SMALLBUGS 3: Blocks has 50 entries since the technical blocks left
	 * (6 rows, the last one 5 cells), so row 5 column 3 is the deepest real,
	 * scrolled entry (a 6th Down now leaves the grid). */
	taps(0, 2, IB_GUI_DOWN, 5);
	taps(0, 2, IB_GUI_RIGHT, 3);
	int entry = hl_index(&pk[0]);
	CHECK(entry >= 0 && pk[0].scroll[0] > 0, "a scrolled selection (entry %d scroll %u sel %u)", entry,
		(unsigned)pk[0].scroll[0], (unsigned)pk[0].sel[0]);
	screen_creative_picker_from_compact(&pk[0]); /* solo = this picker, full layout */
	struct creative_picker pane;
	creative_picker_open(&pane, &gstate.players[0], 0, 640, 240);
	screen_creative_picker_to_compact(&pane);
	CHECK(pane.height == 240 && pane.tab == 0 && hl_index(&pane) == entry,
		"full -> split: entry %d became %d", entry, hl_index(&pane));
	CHECK(pane.sel[0] / 9 >= pane.scroll[0] && pane.sel[0] / 9 < pane.scroll[0] + 3u, "the entry is on screen");
	/* a stationary pointer after the layout change does not steal the focus */
	pk[0] = pane;
	int x, y;
	cell_centre(&pk[0], 0, &x, &y);
	upd(0, at(0, neutral(0), x, y), NULL);
	upd(0, at(0, neutral(0), x, y), NULL);
	CHECK(hl_index(&pk[0]) == entry, "a resting pointer stole the selection after the hand-over");
	screen_creative_picker_from_compact(&pk[0]);
	creative_picker_open(&pane, &gstate.players[0], 0, 640, 240);
	screen_creative_picker_to_compact(&pane);
	CHECK(hl_index(&pane) == entry, "split -> full -> split keeps the entry");
	/* the Inventory tab: the wire slot is kept; a 2x2 slot falls to the bag */
	pk[0] = full;
	put(0, INVENTORY_SLOT_MAIN + 12, BLOCK_DIRT, 5);
	tap(0, 2, IB_GUI_PREVIOUS, NULL);
	taps(0, 2, IB_GUI_RIGHT, 3);
	taps(0, 2, IB_GUI_DOWN, 1);
	size_t wire = pk[0].slots[pk[0].menu.selected].slot;
	struct capture c = {0};
	tap(0, 2, IB_GUI_CLICK, &c); /* pick something up: pending + held */
	screen_creative_picker_from_compact(&pk[0]);
	creative_picker_open(&pane, &gstate.players[0], 0, 640, 240);
	screen_creative_picker_to_compact(&pane);
	/* the Inventory TAB (full) is the Inventory BOX (split): no such tab there */
	CHECK(pane.tab < CREATIVE_GROUP_COUNT && in_box(&pane) && pane.slots[pane.menu.selected].slot == wire,
		"full -> split: Inventory focus on wire %u became tab %u wire %u", (unsigned)wire, pane.tab,
		(unsigned)pane.slots[pane.menu.selected].slot);
	{
		struct creative_picker back = pane;
		screen_creative_picker_from_compact(&back);
		struct creative_picker* solo = screen_picker_test_solo();
		CHECK(solo->tab == TAB_INV && solo->height == 480
			&& solo->slots[solo->menu.selected].slot == wire, "split box -> full: the Inventory tab, wire %u",
			(unsigned)solo->slots[solo->menu.selected].slot);
	}
	CHECK(pane.inventory_used, "the hand-over forgot that window 0 is in use (Close must close it)");
	CHECK(windowc_actions_pending(&wcs[0]), "the hand-over dropped a pending window action");
	for(size_t k = 0; k < pk[0].slot_count; k++)
		if(pk[0].slots[k].slot == INVENTORY_SLOT_CRAFTING) pk[0].menu.selected = k;
	screen_creative_picker_from_compact(&pk[0]);
	creative_picker_open(&pane, &gstate.players[0], 0, 640, 240);
	screen_creative_picker_to_compact(&pane);
	CHECK(pane.menu.selected < pane.slot_count && pane.slots[pane.menu.selected].slot == INVENTORY_SLOT_MAIN
		&& in_box(&pane), "a 2x2 focus in a split pane falls to the first bag slot");
	/* split, highlight on the list of group 3 -> full: that group's tab */
	creative_picker_open(&pane, &gstate.players[0], 0, 640, 240);
	pk[0] = pane;
	taps(0, 2, IB_GUI_PAGE, 3);
	screen_creative_picker_from_compact(&pk[0]);
	CHECK(screen_picker_test_solo()->tab == 3, "split list -> full: tab %u", screen_picker_test_solo()->tab);
}

/* ---- H: one hotbar, armour outlines ----------------------------------------- */
static void section_h(void) {
	section = "H";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		int H = h ? 240 : 480;
		open_picker(0, H, 0);
		struct creative_picker* q = &pk[0];
		put(0, INVENTORY_SLOT_HOTBAR + 1, BLOCK_PLANKS, 64);
		struct screen_ingame_hud_layout hud;
		screen_ingame_hud_layout(640, H, &hud);
		if(h) {
			/* split (r24): NO HUD hotbar; the Inventory box draws its own row
			 * (9 cells at 347 + 28 k, b+122); exactly ONE highlight */
			struct creative_picker_layout L;
			lay(q, &L);
			for(int pass = 0; pass < 3; pass++) {
				/* 0 the list; 1 a bag slot; 2 the box's hotbar cell 2 */
				if(pass == 1) enter_inventory(0, 2, NULL);
				if(pass == 2) { taps(0, 2, IB_GUI_RIGHT, 2); taps(0, 2, IB_GUI_DOWN, 3); }
				upd(0, neutral(2), NULL);
				render(0);
				CHECK(hud_calls == 0, "split pass %d: the HUD hotbar was drawn %u time(s)", pass, hud_calls);
				int row_cells = 0, frames = 0, fx = -1, fy = -1;
				struct gutil_button_bounds fb = gutil_slot_frame_bounds(0, 0, 28);
				for(int k = 0; k < nquads; k++) {
					if(quads[k].textured && quads[k].y == L.hotbar_y && quads[k].w == 28 && quads[k].h == 28
					   && quads[k].x >= L.hotbar_x && (quads[k].x - L.hotbar_x) % 28 == 0
					   && quads[k].x < L.hotbar_x + 9 * 28) row_cells++;
					if(quads[k].textured && quads[k].w == fb.width && quads[k].h == fb.height) {
						frames++; fx = quads[k].x - fb.x; fy = quads[k].y - fb.y;
					}
				}
				CHECK(row_cells == 9, "split pass %d: %d hotbar cells drawn in the box", pass, row_cells);
				int wx = pass == 0 ? L.grid_x : pass == 1 ? L.bag_x : L.hotbar_x + 2 * 28;
				int wy = pass == 0 ? L.grid_y : pass == 1 ? L.bag_y : L.hotbar_y;
				CHECK(frames == 1 && fx == wx && fy == wy, "split pass %d: %d highlight(s) at %d,%d, want %d,%d",
					pass, frames, fx, fy, wx, wy);
				/* the planks in hotbar cell 1 are drawn in the box's row */
				int planks = 0;
				for(int k = 0; k < nitems; k++)
					if(item_draws[k].x == L.hotbar_x + 28 + 2 && item_draws[k].y == L.hotbar_y + 2
					   && item_draws[k].size == 24) planks++;
				CHECK(planks == 1, "split pass %d: hotbar cell 1's stack drawn %d time(s)", pass, planks);
			}
			/* armour glyphs: every EMPTY armour cell shows its piece (ruling 11-22) */
			open_picker(0, H, 0);
			put(0, INVENTORY_SLOT_ARMOR + 1, ITEM_IRON_CHESTPLATE, 1);
			upd(0, neutral(2), NULL);
			render(0);
			for(int k = 0; k < 4; k++) {
				const struct container_slot* sl = &q->slots[k];
				CHECK(sl->slot == INVENTORY_SLOT_ARMOR + (size_t)k && sl->extent == 28, "armour slot %d", k);
				int ghosts = 0, worn = 0;
				for(int n = 0; n < nquads; n++)
					if(quads[n].textured && quads[n].w < 28 && quads[n].x > sl->x && quads[n].y > sl->y
					   && quads[n].x + quads[n].w < sl->x + 28 && quads[n].y + quads[n].h < sl->y + 28) ghosts++;
				for(int n = 0; n < nitems; n++)
					if(item_draws[n].x == sl->x + 2 && item_draws[n].y == sl->y + 2) worn++;
				CHECK((ghosts > 0) == (k != 1) && worn == (k == 1), "split armour slot %d (%s): %d glyph quad(s), %d item(s)",
					k, k == 1 ? "worn" : "empty", ghosts, worn);
			}
			/* only the visible page's icons, the six tab icons and the worn piece */
			CHECK(nitems == q->view_count + 6 + 1, "split: %d item icons drawn for %d cells", nitems, q->view_count);
			/* the name strip: the entry's name and the page; in the box the count
			 * (Building Blocks spans 3 split-screen pages after Beta 1.7.3 log/wool/slab variants). */
			CHECK(q->name[0][0] && !strcmp(q->name[1], "1 of 3"), "split name strip: '%s' | '%s'", q->name[0], q->name[1]);
			taps(0, 2, IB_GUI_DOWN, 3);
			render(0);
			CHECK(!strcmp(q->name[1], "2 of 3"), "split name strip on the second page: '%s'", q->name[1]);
			open_picker(0, H, 0);
			put(0, INVENTORY_SLOT_MAIN, BLOCK_COBBLESTONE, 64);
			enter_inventory(0, 2, NULL);
			render(0);
			CHECK(!strcmp(q->name[0], "Cobblestone") && !strcmp(q->name[1], "x 64"),
				"split name strip in the box: '%s' | '%s'", q->name[0], q->name[1]);
			continue;
		}
		for(int pass = 0; pass < 4; pass++) {
			/* 0 Blocks, focus in the grid; 1 Blocks, focus on live cell 6;
			 * 2 Inventory, focus in the bag; 3 Inventory, focus on live cell 2 */
			if(pass == 1) q->live = 6;
			if(pass == 2) { q->live = -1; tap(0, 2, IB_GUI_PREVIOUS, NULL); }
			if(pass == 3) { taps(0, 2, IB_GUI_RIGHT, 2); taps(0, 2, IB_GUI_DOWN, 3); }
			upd(0, neutral(2), NULL);
			render(0);
			CHECK(hud_calls == 1 && hud_owner == &gstate.players[0], "H %d pass %d: the HUD hotbar is drawn %u time(s)",
				H, pass, hud_calls);
			int want = pass == 1 ? 6 : pass == 3 ? 2 : -1;
			CHECK(hud_last.focus == want && hud_last.hotbar_base == INVENTORY_SLOT_HOTBAR
				&& hud_last.window == &wcs[0], "H %d pass %d: HUD focus %d, want %d", H, pass, hud_last.focus, want);
			int on_bar = 0, frames48 = 0;
			for(int k = 0; k < nquads; k++) {
				struct rect r = {quads[k].x, quads[k].y, quads[k].w, quads[k].h};
				if(r.w >= 640) continue; /* the dim over the world */
				if(overlap(r, B(hud.hotbar))) on_bar++;
			}
			for(int k = 0; k < nitems; k++)
				if(overlap((struct rect) {item_draws[k].x, item_draws[k].y, item_draws[k].size, item_draws[k].size},
						B(hud.hotbar))) on_bar++;
			CHECK(on_bar == 0, "H %d pass %d: the picker drew %d thing(s) on the hotbar", H, pass, on_bar);
			/* exactly ONE highlight: in the box (the slot frame) or on the HUD */
			struct creative_picker_layout L;
			lay(q, &L);
			int cell = pass < 2 ? L.cell : L.bag_cell;
			struct gutil_button_bounds fb = gutil_slot_frame_bounds(0, 0, cell);
			for(int k = 0; k < nquads; k++)
				if(quads[k].textured && quads[k].w == fb.width && quads[k].h == fb.height) frames48++;
			CHECK(frames48 == (want < 0 ? 1 : 0), "H %d pass %d: %d slot frame(s) in the box", H, pass, frames48);
		}
		/* armour outlines: empty slots only */
		open_picker(0, H, 0);
		tap(0, 2, IB_GUI_PREVIOUS, NULL);
		put(0, INVENTORY_SLOT_ARMOR + 1, ITEM_IRON_CHESTPLATE, 1);
		render(0);
		for(int k = 0; k < 4; k++) {
			const struct container_slot* s = &q->slots[k];
			CHECK(s->slot == INVENTORY_SLOT_ARMOR + (size_t)k && s->extent == 24, "armour slot %d", k);
			int ghosts = 0;
			for(int n = 0; n < nquads; n++)
				if(quads[n].textured && quads[n].x == s->x + 3 && quads[n].y == s->y + 3
				   && quads[n].w == s->extent - 6 && quads[n].h == s->extent - 6) ghosts++;
			CHECK(ghosts == (k == 1 ? 0 : 1), "H %d armour slot %d (%s): %d outline(s)", H, k,
				k == 1 ? "worn" : "empty", ghosts);
		}
		{
			/* DESIGN-BUILD 11-22 wave 2 (R2.6; AUDIT-B "Creative (full)
			 * Inventory": portrait well black, approved mid grey,
			 * r11-creative-inv-wii-hb2): the figure stands in the kit's inset
			 * well (gutil_well: edge, light, strip fill), drawn by the picker
			 * at the layout's well; the portrait painter paints no backing. */
			struct creative_picker_layout L;
			lay(q, &L);
			int edge = 0, fill = 0;
			for(int n = 0; n < nquads; n++) {
				if(quads[n].textured) continue;
				if(quads[n].x == L.well.x && quads[n].y == L.well.y && quads[n].w == L.well.width
				   && quads[n].h == L.well.height) edge++;
				if(quads[n].x == L.well.x + 2 && quads[n].y == L.well.y + 2 && quads[n].w == L.well.width - 4
				   && quads[n].h == L.well.height - 4) fill++;
			}
			CHECK(L.well.width == 78 && L.well.height == 96 && edge == 1 && fill == 1,
				"H %d: the portrait well %d x %d has %d edge / %d fill quad(s), want the kit's inset well (1 / 1)", H,
				L.well.width, L.well.height, edge, fill);
		}
		/* Blocks: only the visible page's icons + the tab icons are drawn */
		open_picker(0, H, 0);
		upd(0, neutral(2), NULL);
		render(0);
		CHECK(nitems == q->view_count + 6, "H %d: %d item icons drawn for %d cells", H, nitems,
			q->view_count);
	}
}

/* ---- O: idle cost, controller loss ------------------------------------------ */
static void section_o(void) {
	section = "O";
	world(true, false);
	for(int h = 0; h < 2; h++) {
		open_picker(0, h ? 240 : 480, 0);
		struct creative_picker* q = &pk[0];
		upd(0, neutral(0), NULL);
		render(0);
		unsigned fills = page_fills;
		char name[32];
		snprintf(name, sizeof name, "%s", q->name[0]);
		for(int f = 0; f < 120; f++) { upd(0, neutral(0), NULL); render(0); }
		CHECK(page_fills == fills, "idle frames refilled the page %u time(s)", page_fills - fills);
		CHECK(q->name[0][0] && !strcmp(name, q->name[0]), "the focused name is shown and stable");
		tap(0, 0, IB_GUI_RIGHT, NULL);
		render(0);
		CHECK(page_fills == fills, "a move inside the page refilled it");
		CHECK(strcmp(name, q->name[0]), "the name follows the highlight");
		/* controller loss: a cell rested on before the loss never acts on the
		 * frames after it without a new settled frame */
		int x, y;
		cell_centre(q, 4, &x, &y);
		struct capture c = {0};
		upd(0, at(0, neutral(0), x - 12, y), &c); /* a real move: the pointer owns the highlight */
		upd(0, at(0, neutral(0), x, y), &c);
		upd(0, at(0, neutral(0), x, y), &c);
		CHECK(creative_picker_highlight(q, NULL) == T_CELL + 4, "a moved pointer owns the highlight");
		struct input_player_frame lost = {.connected = false};
		upd(0, lost, &c);
		struct input_player_frame a = with(at(0, neutral(0), x, y), IB_GUI_CLICK);
		upd(0, a, &c); /* still held from before: latched */
		CHECK(sent(&c) == 0, "a button held across the loss acted");
		upd(0, neutral(0), &c); /* released; the pointer is not on screen this frame */
		upd(0, a, &c);			/* back on the cell + A on the same frame */
		CHECK(sent(&c) == 0, "H %d: first frame back + A sent %u", h ? 240 : 480, sent(&c));
		upd(0, at(0, neutral(0), x, y), &c);
		upd(0, a, &c);
		CHECK(c.gives == 1, "after a settled frame the Take works again");
		/* the host's recovery gate reaches the same reset */
		upd(0, at(0, neutral(0), x, y), &c);
		upd(0, at(0, neutral(0), x, y), &c);
		creative_picker_suspend(q);
		c = (struct capture) {0};
		upd(0, at(0, neutral(0), x, y), &c); /* latch released (nothing held) */
		upd(0, a, &c);
		CHECK(c.gives == 1, "a full settled frame after the gate, then A");
		creative_picker_suspend(q);
		c = (struct capture) {0};
		upd(0, a, &c);
		upd(0, a, &c);
		CHECK(sent(&c) == 0, "A held through the recovery gate acted");
	}
}

/* N  review round 1 (blocker 4): what ONE frame of the split picker draws --
 *    draw calls (quad batches), quads, item icons, texture binds -- printed to
 *    compare lane 1's base and tip (the same section builds against both).
 *    Not pinned. The HUD hotbar is a double in this rig and is not counted
 *    (the base's split picker drew one, the r24 picker draws its own row). */
static void section_counts(void) {
	section = "N";
	world(true, false);
	for(int state = 0; state < 2; state++) {
		open_picker(0, 240, 0);
		put(0, INVENTORY_SLOT_MAIN, BLOCK_COBBLESTONE, 64);
		put(0, INVENTORY_SLOT_MAIN + 5, BLOCK_PLANKS, 12);
		put(0, INVENTORY_SLOT_HOTBAR + 1, BLOCK_PLANKS, 64);
		upd(0, neutral(0), NULL);
		if(state) tap(0, 2, IB_GUI_PREVIOUS, NULL); /* base: the Inventory tab; tip: the last group */
		upd(0, neutral(0), NULL);
		dcount_calls = dcount_quads = dcount_binds = dcount_items = 0;
		counting = true;
		render(0);
		counting = false;
		printf("  COUNT split creative state %d: %u draw calls, %u quads, %u item icons, %u texture binds, %u HUD hotbar call(s)\n",
			state, dcount_calls, dcount_quads, dcount_items, dcount_binds, hud_calls);
	}
}

int main(void) {
	blocks_init();
	items_init();
	recipe_init();
	memset(&gstate, 0, sizeof(gstate));
	for(int p = 0; p < 2; p++) make_frame(&frames[p], 0);
	section_c();
	section_a();
	section_g();
	section_t();
	section_r();
	section_k();
	section_p();
	section_s();
	section_i();
	section_l();
	section_h();
	section_o();
	section_counts();
	if(failures) {
		printf("FAIL UI card 14: %d check(s) failed\n", failures);
		return 1;
	}
	puts("PASS test_ui_lock_creative_pages (C A G T R K P S I L H O; split = r24 two boxes)");
	return 0;
}
