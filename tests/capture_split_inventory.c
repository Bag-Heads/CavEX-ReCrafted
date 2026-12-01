/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SPLITINV-R12 PC captures of the split crafting station (personal
 * inventory) in the r12 layout: the REAL recipe_station_render drawn into
 * the PC OpenGL framebuffer (640x480 window), the pane a 640x240 GL viewport
 * exactly as a split pane is laid out (pane-local coordinates), with the
 * shipped default art ("assets", or the pack in argv[2]) and the config_wii.json bindings per
 * controller family for the hint row. No world is drawn: the backdrop is a
 * flat colour. Not a ctest (it needs a GL window):
 *   test_split_inventory_capture <out_dir> [pack]  (run from the repo root)
 * Writes split-inv-<family>.png (P2 menu in the lower pane, upper pane
 * empty, as r12-split-*.png) and split-inv-both.png (P1 crafting table in
 * the upper pane, P2 inventory in the lower), 640x480 at 1x. */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/container_compact.h"
#include "game/gui/recipe_browser.h"
#include "game/gui/screen_creative_picker.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "item/recipe.h"
#include "item/window_container.h"
#include "light_brightness.h"
#include "lodepng/lodepng.h"
#include "network/inventory_crafting.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/texture.h"

static struct window_container wcs[2][2];

/* config_wii.json input.* key per family: click, inventory, previous, page,
 * up, down, left, right, split, drop, quick move. */
static void frame_of(int fam, struct input_player_frame* f) {
	static const enum input_category cat[3]
		= {INPUT_CAT_NUNCHUK, INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
	static const int keys[3][11] = {
		{4, 6, 9, 8, 0, 1, 2, 3, 5, 7, 100},
		{204, 206, 210, 211, 200, 201, 202, 203, 205, 213, 207},
		{404, 407, 409, 410, 400, 401, 402, 403, 405, 408, 406},
	};
	static const enum input_button role[11] = {IB_GUI_CLICK, IB_INVENTORY,
		IB_GUI_PREVIOUS, IB_GUI_PAGE, IB_GUI_UP, IB_GUI_DOWN, IB_GUI_LEFT,
		IB_GUI_RIGHT, IB_GUI_SPLIT, IB_GUI_DROP, IB_GUI_QUICK_MOVE};
	memset(f, 0, sizeof(*f));
	f->connected = true;
	f->category = cat[fam];
	for(int i = 0; i < IB_COUNT; i++)
		f->glyphs[i] = -1;
	for(int k = 0; k < 11; k++)
		f->glyphs[role[k]] = input_glyph_key(cat[fam], keys[fam][k]);
}

static bool no_send(void* user, struct server_rpc* rpc) {
	(void)user; (void)rpc;
	return true;
}

static void put(unsigned p, bool table, size_t slot, int id, int count) {
	inventory_set_slot(windowc_get_latest(&wcs[p][table]), slot,
		(struct item_data) {.id = (uint16_t)id, .count = (uint8_t)count});
}

static struct recipe_browser* open_pane(unsigned p, bool table, int fam, unsigned which) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	for(int k = 0; k < 2; k++) {
		memset(&wcs[p][k], 0, sizeof(wcs[p][k]));
		assert(windowc_create(&wcs[p][k], k ? WINDOW_TYPE_WORKBENCH : WINDOW_TYPE_INVENTORY,
			k ? CRAFTING_SIZE : INVENTORY_SIZE));
	}
	s->windows[WINDOWC_INVENTORY] = &wcs[p][0];
	s->windows[WINDOWC_CRAFTING] = &wcs[p][1];
	s->visible_window = table ? WINDOWC_CRAFTING : -1;
	size_t m = table ? CRAFTING_SLOT_MAIN : INVENTORY_SLOT_MAIN;
	/* the r12 picture's stacks: bag 3 logs, 8 planks, 16 sticks, 4 coal,
	 * 64 stone; hotbar stone, glass, torch, pickaxe, bucket, bread, ... */
	put(p, table, m + 0, BLOCK_LOG, 3);
	put(p, table, m + 1, BLOCK_PLANKS, 8);
	put(p, table, m + 2, ITEM_STICK, 16);
	put(p, table, m + 3, ITEM_COAL, 4);
	put(p, table, m + 4, BLOCK_STONE, 64);
	static const int bar[9] = {BLOCK_STONE, BLOCK_GLASS, BLOCK_TORCH, ITEM_STONE_PICKAXE,
		ITEM_BUCKET, ITEM_BREAD, BLOCK_DIRT, ITEM_FISHING_ROD, 0}; /* stone in cell 0, as the pictures */
	for(int k = 0; k < 9; k++)
		if(bar[k]) put(p, table, m + 27 + (size_t)k, bar[k], 1);
	struct recipe_browser* b = &s->recipes;
	assert(recipe_station_open_pane(b, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY,
		&wcs[p][table], 0, 640, 240, which));
	struct input_player_frame f;
	frame_of(fam, &f);
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &f);
	struct container_input none = {0};
	for(int k = 0; k < 80; k++)
		recipe_station_step(b, s, p, &wcs[p][table], &none, &g, 1.0F / 60.0F, no_send, NULL);
	if(b->station.slots_focus) {
		struct container_input swap = {.page_swap = true};
		recipe_station_step(b, s, p, &wcs[p][table], &swap, &g, 1.0F / 60.0F, no_send, NULL);
	}
	for(int k = 0; k < 4; k++)
		recipe_station_step(b, s, p, &wcs[p][table], &none, &g, 1.0F / 60.0F, no_send, NULL);
	return b;
}

static void pane(unsigned p, bool table, int fam, bool lower) {
	struct recipe_browser* b = open_pane(p, table, fam,
		lower ? RECIPE_STATION_PANE_LOWER : RECIPE_STATION_PANE_UPPER);
	struct input_player_frame f;
	frame_of(fam, &f);
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &f);
	glViewport(0, lower ? 0 : 240, 640, 240);
	gfx_mode_gui_viewport(640, 240);
	recipe_station_render(b, &gstate.players[p], &wcs[p][table], &g);
	glViewport(0, 0, 640, 480);
	gfx_mode_gui_viewport(640, 480);
}

static void shoot(const char* out, const char* name, int fam, bool both) {
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(58, 52, 46);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	if(both) {
		pane(0, true, fam, false); /* P1: crafting table, upper pane */
		pane(1, false, fam, true); /* P2: inventory, lower pane */
	} else
		pane(1, false, fam, true);
	size_t w, h;
	uint8_t* px = malloc(640 * 480 * 4);
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert(w == 640 && h == 480);
	char file[512];
	snprintf(file, sizeof(file), "%s/split-inv-%s.png", out, name);
	assert(lodepng_encode32_file(file, px, (unsigned)w, (unsigned)h) == 0);
	free(px);
	printf("wrote %s\n", file);
}

/* ---- DESIGN-BUILD 11-22: the r20 / r21 split containers --------------------
 * test_split_inventory_capture --containers <out_dir> <pack> <width>
 * (width 640 or 802). One PNG per screen x state x controller family x
 * pane: the REAL container_compact_render in a <width> x 240 GL viewport at
 * the pane's place (P1 upper, P2 lower), the other pane left empty.
 * Files: <screen>-<state>-<family>-<p1|p2>-<width>.png */
static struct window_container cwin;
static void cput(size_t slot, int id, int count) {
	inventory_set_slot(windowc_get_latest(&cwin), slot,
		(struct item_data) {.id = (uint16_t)id, .count = (uint8_t)count});
}
struct cstate {
	const char* screen;
	const char* state;
	enum window_type type;
	size_t size, focus;
	bool half2, holding, lit;
};
static void container_shot(const char* out, const struct cstate* cs, int fam, unsigned p, int W) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	memset(&cwin, 0, sizeof(cwin));
	assert(windowc_create(&cwin, cs->type, cs->size));
	size_t main = cs->size - 36;
	/* the stacks of the pictures (render_r20_fable.py BAG / HOT, chest_split) */
	cput(main + 0, BLOCK_LOG, 12);
	cput(main + 1, ITEM_ARROW, 40);
	cput(main + 9, ITEM_COAL, 8);
	static const int bar[9] = {BLOCK_STONE, BLOCK_PLANKS, BLOCK_GLASS, BLOCK_TORCH,
		ITEM_STONE_PICKAXE, ITEM_BUCKET, ITEM_BREAD, 0, 0};
	for(int k = 0; k < 9; k++)
		if(bar[k]) cput(main + 27 + (size_t)k, bar[k], k == 1 ? 12 : 1);
	if(cs->type == WINDOW_TYPE_CHEST) {
		cput(0, BLOCK_LOG, 16);
		cput(1, ITEM_COAL, 8);
		cput(12, BLOCK_COBBLESTONE, 32);
		if(cs->size == 90) {
			cput(10, ITEM_IRON, 18);
			cput(27 + 3, BLOCK_GLASS, 64);
			cput(27 + 13, ITEM_BREAD, 5);
		}
	} else if(cs->type == WINDOW_TYPE_FURNACE) {
		cput(FURNACE_SLOT_INPUT, BLOCK_IRON_ORE, 5);
		cput(FURNACE_SLOT_FUEL, BLOCK_LOG, 3);
		cput(FURNACE_SLOT_OUTPUT, ITEM_IRON, 2);
		if(cs->lit) {
			cwin.furnace_burn_time = 800;
			cwin.furnace_current_item_burn = 1600;
			cwin.furnace_cook_time = 120;
		}
	} else {
		cput(0, ITEM_ARROW, 64);
		cput(1, ITEM_ARROW, 22);
		cput(4, ITEM_SNOW_BALL, 16);
		cput(8, ITEM_EGG, 5);
	}
	struct container_compact* v = &s->container;
	assert(container_compact_open_pane(v, cs->type, cs->size, 0, W, 240,
		p == 0 ? CONTAINER_COMPACT_PANE_UPPER : CONTAINER_COMPACT_PANE_LOWER));
	v->menu.sort_owner = s;
	struct input_player_frame f;
	frame_of(fam, &f);
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &f);
	if(cs->half2) {
		struct container_input page = {.page = true};
		container_compact_step(v, &cwin, 5, &page, 1.0F / 60.0F, no_send, NULL);
	}
	assert(container_compact_focus_slot(v, cs->focus));
	if(cs->holding)
		windowc_get_latest(&cwin)->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(58, 52, 46);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	glViewport(0, p ? 0 : 240, W, 240);
	gfx_mode_gui_viewport(W, 240);
	container_compact_render(v, &cwin, 0, 0, &g);
	glViewport(0, 0, W, 480);
	gfx_mode_gui_viewport(W, 480);
	size_t w, h;
	uint8_t* px = malloc((size_t)W * 480 * 4);
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert((int)w == W && h == 480);
	static const char* famname[3] = {"wii", "classic", "gc"};
	char file[512];
	snprintf(file, sizeof(file), "%s/%s-%s-%s-p%u-%d.png", out, cs->screen, cs->state, famname[fam], p + 1, W);
	assert(lodepng_encode32_file(file, px, (unsigned)w, (unsigned)h) == 0);
	free(px);
	windowc_destroy(&cwin);
	printf("wrote %s\n", file);
}
static void containers(const char* out, int W) {
	static const struct cstate states[] = {
		{"chest", "storage", WINDOW_TYPE_CHEST, 63, 12, false, false, false},
		{"chest", "bag", WINDOW_TYPE_CHEST, 63, 27 + 9, false, false, false},
		{"chest", "hotbar", WINDOW_TYPE_CHEST, 63, 54 + 1, false, false, false},
		{"chest", "holding", WINDOW_TYPE_CHEST, 63, 14, false, true, false},
		{"dchest", "half1", WINDOW_TYPE_CHEST, 90, 10, false, false, false},
		{"dchest", "half2", WINDOW_TYPE_CHEST, 90, 27 + 13, true, false, false},
		{"dchest", "bag", WINDOW_TYPE_CHEST, 90, 54 + 1, false, false, false},
		{"furnace", "input", WINDOW_TYPE_FURNACE, 39, FURNACE_SLOT_INPUT, false, false, false},
		{"furnace", "fuel", WINDOW_TYPE_FURNACE, 39, FURNACE_SLOT_FUEL, false, false, false},
		{"furnace", "output", WINDOW_TYPE_FURNACE, 39, FURNACE_SLOT_OUTPUT, false, false, false},
		{"furnace", "lit", WINDOW_TYPE_FURNACE, 39, FURNACE_SLOT_INPUT, false, false, true},
		{"dispenser", "slot", WINDOW_TYPE_DISPENSER, 45, 0, false, false, false},
		{"dispenser", "bag", WINDOW_TYPE_DISPENSER, 45, 9 + 1, false, false, false},
	};
	for(size_t k = 0; k < sizeof(states) / sizeof(states[0]); k++)
		for(int fam = 0; fam < 3; fam++)
			for(unsigned p = 0; p < 2; p++)
				container_shot(out, &states[k], fam, p, W);
}

/* ---- DESIGN-BUILD 11-22: the r20 split station (inventory / crafting table) --
 * test_split_inventory_capture --stations <out_dir> <pack> <width>
 * Files: <inventory|crafting>-<state>-<family>-<p1|p2>-<width>.png; states:
 * recipes (a recipe highlighted), bag (a bag slot), hotbar (the opening
 * focus on the box's hotbar row), holding (a carried stack), empty (nothing
 * to make). */
static void station_shot(const char* out, bool table, const char* state, int fam, unsigned p, int W, int H) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	for(int k = 0; k < 2; k++) {
		memset(&wcs[p][k], 0, sizeof(wcs[p][k]));
		assert(windowc_create(&wcs[p][k], k ? WINDOW_TYPE_WORKBENCH : WINDOW_TYPE_INVENTORY,
			k ? CRAFTING_SIZE : INVENTORY_SIZE));
	}
	s->windows[WINDOWC_INVENTORY] = &wcs[p][0];
	s->windows[WINDOWC_CRAFTING] = &wcs[p][1];
	s->visible_window = table ? WINDOWC_CRAFTING : -1;
	size_t m = table ? CRAFTING_SLOT_MAIN : INVENTORY_SLOT_MAIN;
	bool empty = !strcmp(state, "empty");
	if(!empty) {
		/* the picture's stacks (render_r20_fable.py craft_split) */
		put(p, table, m + 0, BLOCK_LOG, 3);
		put(p, table, m + 1, BLOCK_PLANKS, 8);
		put(p, table, m + 2, ITEM_STICK, 16);
		put(p, table, m + 3, ITEM_COAL, 4);
		put(p, table, m + 4, BLOCK_STONE, 64);
		/* the picture's hotbar: stone in cell 0 (review round 1, Opus) */
		static const int bar[9] = {BLOCK_STONE, BLOCK_PLANKS, BLOCK_GLASS, BLOCK_TORCH,
			ITEM_STONE_PICKAXE, ITEM_BUCKET, ITEM_BREAD, 0, 0};
		for(int k = 0; k < 9; k++)
			if(bar[k]) put(p, table, m + 27 + (size_t)k, bar[k], k == 1 ? 12 : 1);
	}
	struct recipe_browser* b = &s->recipes;
	assert(recipe_station_open_pane(b, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY, &wcs[p][table], 0, W, H,
		p == 0 ? RECIPE_STATION_PANE_UPPER : RECIPE_STATION_PANE_LOWER));
	struct input_player_frame f;
	frame_of(fam, &f);
	struct container_glyphs g;
	container_compact_player_glyphs(&g, &f);
	struct container_input none = {0};
	for(int k = 0; k < 80; k++)
		recipe_station_step(b, s, p, &wcs[p][table], &none, &g, 1.0F / 60.0F, no_send, NULL);
	bool want_recipes = !strcmp(state, "recipes") || empty;
	if(b->station.slots_focus == want_recipes) {
		struct container_input swap = {.page_swap = true};
		recipe_station_step(b, s, p, &wcs[p][table], &swap, &g, 1.0F / 60.0F, no_send, NULL);
	}
	if(!strcmp(state, "bag") || !strcmp(state, "holding"))
		for(size_t k = 0; k < b->station.slot_count; k++)
			if(b->station.slots[k].slot == m + 10) b->station.menu.selected = k;
	if(!strcmp(state, "holding"))
		windowc_get_latest(&wcs[p][table])->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	for(int k = 0; k < 4; k++)
		recipe_station_step(b, s, p, &wcs[p][table], &none, &g, 1.0F / 60.0F, no_send, NULL);
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(58, 52, 46);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	glViewport(0, H >= 480 ? 0 : p ? 0 : 240, W, H);
	gfx_mode_gui_viewport(W, H);
	recipe_station_render(b, s, &wcs[p][table], &g);
	glViewport(0, 0, W, 480);
	gfx_mode_gui_viewport(W, 480);
	size_t w, h;
	uint8_t* px = malloc((size_t)W * 480 * 4);
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert((int)w == W && h == 480);
	static const char* famname[3] = {"wii", "classic", "gc"};
	char file[512];
	snprintf(file, sizeof(file), "%s/%s-%s-%s-p%u-%d.png", out, H >= 480 ? (table ? "fullcrafting" : "fullinventory") : table ? "crafting" : "inventory", state, famname[fam], p + 1, W);
	assert(lodepng_encode32_file(file, px, (unsigned)w, (unsigned)h) == 0);
	free(px);
	printf("wrote %s\n", file);
}

/* ---- DESIGN-BUILD 11-22: creative (split = r24 opt-notab, full = r20) ------
 * test_split_inventory_capture --creative <out_dir> <pack> <width>
 * The REAL creative_picker_render. Files:
 *   creative-<state>-<family>-<p1|p2>-<width>.png, states: list (the
 *   picture: Blocks, the highlight on cell 12), afterz (To inventory was
 *   pressed: the stack is in the first free bag slot), bag (the highlight
 *   on that stack), holding (a carried stack over a bag slot), armour (the
 *   boots cell, a chestplate worn);
 *   fullcreative-<blocks|inventory>-wii-p1-<width>.png (640 x 480 layout). */
static void creative_shot(const char* out, const char* state, int fam, unsigned p, int W, int H) {
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	memset(&wcs[p][0], 0, sizeof(wcs[p][0]));
	assert(windowc_create(&wcs[p][0], WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s->windows[WINDOWC_INVENTORY] = &wcs[p][0];
	s->visible_window = -1;
	gstate.config_creative = true;
	/* the picture's stacks (render_r21_fable.py CRE_BAG / CRE_HOT) */
	put(p, false, INVENTORY_SLOT_MAIN + 0, BLOCK_LOG, 12);
	put(p, false, INVENTORY_SLOT_MAIN + 1, ITEM_ARROW, 40);
	put(p, false, INVENTORY_SLOT_MAIN + 9, ITEM_COAL, 8);
	static const int bar[9] = {0, BLOCK_STONE, BLOCK_DIAMOND_ORE, BLOCK_TORCH, ITEM_IRON_PICKAXE,
		ITEM_BUCKET, ITEM_BREAD, BLOCK_PLANKS, ITEM_FISHING_ROD};
	for(int k = 0; k < 9; k++)
		if(bar[k]) put(p, false, INVENTORY_SLOT_HOTBAR + (size_t)k, bar[k], 1);
	static struct creative_picker pk;
	creative_picker_open_pane(&pk, s, p, W, H,
		p == 0 ? CREATIVE_PICKER_PANE_UPPER : CREATIVE_PICKER_PANE_LOWER);
	pk.sel[0] = 12;
	struct item_data ore[1];
	uint16_t index[1];
	creative_picker_group_page(CREATIVE_GROUP_BLOCKS, 12, ore, index, 1);
	bool afterz = !strcmp(state, "afterz"), bag = !strcmp(state, "bag"), holding = !strcmp(state, "holding");
	bool armour = !strcmp(state, "armour"), inventory = !strcmp(state, "inventory");
	if(afterz || bag || holding)
		put(p, false, INVENTORY_SLOT_MAIN + 2, ore[0].id, ore[0].count);
	if(armour)
		put(p, false, INVENTORY_SLOT_ARMOR + 1, ITEM_IRON_CHESTPLATE, 1);
	struct input_player_frame f;
	frame_of(fam, &f);
	creative_picker_update(&pk, &f, 0, 0, W, H, 1.0F / 60.0F, no_send, NULL);
	if(H >= 480) {
		if(inventory) pk.tab = CREATIVE_PICKER_TAB_INVENTORY;
	} else if(bag || holding || armour) {
		size_t wire = armour ? INVENTORY_SLOT_ARMOR + 3 : INVENTORY_SLOT_MAIN + 2;
		pk.side = true;
		for(size_t k = 0; k < pk.slot_count; k++)
			if(pk.slots[k].slot == wire) pk.menu.selected = k;
	}
	if(holding)
		windowc_get_latest(&wcs[p][0])->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	for(int k = 0; k < 3; k++)
		creative_picker_update(&pk, &f, 0, 0, W, H, 1.0F / 60.0F, no_send, NULL);
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(58, 52, 46);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	glViewport(0, H >= 480 ? 0 : p ? 0 : 240, W, H);
	gfx_mode_gui_viewport(W, H);
	creative_picker_render(&pk, p, W, H);
	glViewport(0, 0, W, 480);
	gfx_mode_gui_viewport(W, 480);
	size_t w, h;
	uint8_t* px = malloc((size_t)W * 480 * 4);
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert((int)w == W && h == 480);
	static const char* famname[3] = {"wii", "classic", "gc"};
	char file[512];
	snprintf(file, sizeof(file), "%s/%s-%s-%s-p%u-%d.png", out, H >= 480 ? "fullcreative" : "creative", state,
		famname[fam], p + 1, W);
	assert(lodepng_encode32_file(file, px, (unsigned)w, (unsigned)h) == 0);
	free(px);
	windowc_destroy(&wcs[p][0]);
	printf("wrote %s\n", file);
}

int main(int argc, char** argv) {
	if(argc == 5 && (!strcmp(argv[1], "--containers") || !strcmp(argv[1], "--stations")
			|| !strcmp(argv[1], "--creative"))) {
		int W = atoi(argv[4]);
		assert(W == 640 || W == 802);
		gstate.config_user.root = json_value_init_object();
		json_object_dotset_string(json_value_get_object(gstate.config_user.root),
								  "paths.texturepack", argv[3]);
		assert(gfx_setup());
		glfwSetWindowSize(glfwGetCurrentContext(), W, 480);
		glfwPollEvents();
		blocks_init();
		items_init();
		recipe_init();
		assert(tex_init());
		gfx_update_light(1.0F, 0.0F, 0.0F, light_lookup_overworld);
		gstate.remote_session = false;
		if(!strcmp(argv[1], "--containers")) {
			containers(argv[2], W);
			return 0;
		}
		if(!strcmp(argv[1], "--creative")) {
			static const char* const cstates[5] = {"list", "afterz", "bag", "holding", "armour"};
			for(int k = 0; k < 5; k++)
				for(int fam = 0; fam < 3; fam++)
					for(unsigned p = 0; p < 2; p++)
						creative_shot(argv[2], cstates[k], fam, p, W, 240);
			creative_shot(argv[2], "blocks", 0, 0, W, 480);
			creative_shot(argv[2], "inventory", 0, 0, W, 480);
			return 0;
		}
		static const char* const states[5] = {"recipes", "bag", "hotbar", "holding", "empty"};
		for(int table = 0; table < 2; table++)
			for(int k = 0; k < 5; k++)
				for(int fam = 0; fam < 3; fam++)
					for(unsigned p = 0; p < 2; p++)
						station_shot(argv[2], table != 0, states[k], fam, p, W, 240);
		/* full screen, a recipe highlighted: the faded preview in the real grid */
		for(int table = 0; table < 2; table++)
			station_shot(argv[2], table != 0, "recipes", 0, 0, W, 480);
		return 0;
	}
	assert(argc == 2 || argc == 3);
	const char* out = argv[1];
	/* argv[2]: an optional texture pack folder (e.g. a Beta 1.7.3 pack made
	 * by the game's own importer from b1.7.3.jar); default the shipped
	 * "assets" art. */
	const char* pack = argc == 3 ? argv[2] : "assets";
	gstate.config_user.root = json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
							  "paths.texturepack", pack);
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), 640, 480);
	glfwPollEvents();
	blocks_init();
	items_init();
	recipe_init();
	assert(tex_init());
	gfx_update_light(1.0F, 0.0F, 0.0F, light_lookup_overworld); /* block items: the lit lightmap, as main.c's menus */
	gstate.remote_session = false;
	static const char* fam[3] = {"wii", "classic", "gc"};
	for(int k = 0; k < 3; k++)
		shoot(out, fam[k], k, false);
	shoot(out, "both", 0, true);
	return 0;
}
