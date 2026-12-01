/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22: lane 1's screens for tests/capture_ui_screens.c
 * (recipe_browser / container_compact / creative picker). Owned by lane 1; the harness file is
 * lane 3's and is never edited for these.
 *
 * Every function draws ONE state (c->state) with the REAL painter in the
 * pane's own viewport and returns false for a state it does not know.
 * panes: "full", "split" (p1 and p2) or "any". The picture path is under
 * tmp/jobs/ui-overhaul-1117/ ("" = none).
 *
 *   chest-split      storage, bag, hotbar, holding      r20 chest-split
 *   dchest-split     half1, half2, bag                  r20 dchest-split
 *   furnace-split    input, fuel, output, lit           r20 furnace-split
 *   dispenser-split  slot, bag                          r21 dispenser-split-2
 *   inventory-split  recipes, bag, hotbar, holding, empty   r20 inventory-split
 *   crafting-split   recipes, bag, hotbar, holding, empty   r20 crafting-split
 *   creative-split   list, afterz, bag, holding, armour     r24 opt-notab
 *   creative-full    blocks                             r20 creative
 *   wave 2 (plan R2.6), the 11-18 lock pictures in the kit look:
 *   creative-inv-full  inventory                        r11 creative-inv-wii-hb2
 *   inventory-full   recipes, bag                       bC astra inv2x2-hb2
 *   table-full       recipes, bag                       r13 table-wii-hb2
 *   (recipes = a recipe highlighted: the faded preview in the real grid)
 *   These three pictures are drawn at 2x (1280 x 960). The matrix tool pastes
 *   a picture's top-left 640 x 480, so run it for them with --pictures set to
 *   a folder of half-size (NEAREST) copies at the same relative paths
 *   (merge/lane1/pictures-1x/ on the build PC). */
#include "game/gui/recipe_browser.h"
#include "game/gui/screen_creative_picker.h"

/* PARITY-HANDSON: "ptr-ul" / "ptr-r" / "ptr-dl" park the IR pointer at the
 * top left / middle right / bottom left of the pane, so the captures show the
 * figure following it (Beta GuiInventory look). false = not a pointer state. */
static bool cap_l1_pointer_state(const char* state, int width, int height, float* x, float* y) {
	if(!strcmp(state, "ptr-ul")) { *x = 40; *y = 30; return true; }
	if(!strcmp(state, "ptr-r")) { *x = (float)width - 40; *y = (float)height * 0.5F; return true; }
	if(!strcmp(state, "ptr-dl")) { *x = 40; *y = (float)height - 30; return true; }
	return false;
}

/* The pane half of the capture, in each module's own words. */
static unsigned cap_l1_upper(const struct cap* c) {
	return c->pane == CAP_P1;
}
static void cap_l1_pane_view(const struct cap* c) {
	cap_begin(c);
	if(c->pane != CAP_FULL)
		cap_seam(c);
	cap_view_pane(c);
}

/* ---- split chest / Large Chest / furnace / dispenser ---------------------- */
struct cap_l1_cstate {
	const char* state;
	size_t focus;
	bool half2, holding, lit;
};
static bool cap_l1_container(const struct cap* c, enum window_type type, size_t size,
	const struct cap_l1_cstate* states, size_t count) {
	const struct cap_l1_cstate* cs = NULL;
	for(size_t k = 0; k < count; k++)
		if(cap_is(c, states[k].state))
			cs = &states[k];
	if(!cs)
		return false;
	unsigned p = cap_player(c);
	struct client_session* s = cap_session(p);
	static struct window_container win;
	memset(&win, 0, sizeof(win));
	assert(windowc_create(&win, type, size));
	size_t main = size - 36;
	/* the stacks of the pictures (render_r20_fable.py BAG / HOT, chest_split) */
	cap_put(&win, main + 0, BLOCK_LOG, 12);
	cap_put(&win, main + 1, ITEM_ARROW, 40);
	cap_put(&win, main + 9, ITEM_COAL, 8);
	static const int bar[9] = {BLOCK_STONE, BLOCK_PLANKS, BLOCK_GLASS, BLOCK_TORCH,
		ITEM_STONE_PICKAXE, ITEM_BUCKET, ITEM_BREAD, 0, 0};
	for(int k = 0; k < 9; k++)
		if(bar[k]) cap_put(&win, main + 27 + (size_t)k, bar[k], k == 1 ? 12 : 1);
	if(type == WINDOW_TYPE_CHEST) {
		cap_put(&win, 0, BLOCK_LOG, 16);
		cap_put(&win, 1, ITEM_COAL, 8);
		cap_put(&win, 12, BLOCK_COBBLESTONE, 32);
		if(size == 90) {
			cap_put(&win, 10, ITEM_IRON, 18);
			cap_put(&win, 27 + 3, BLOCK_GLASS, 64);
			cap_put(&win, 27 + 13, ITEM_BREAD, 5);
		}
	} else if(type == WINDOW_TYPE_FURNACE) {
		cap_put(&win, FURNACE_SLOT_INPUT, BLOCK_IRON_ORE, 5);
		cap_put(&win, FURNACE_SLOT_FUEL, BLOCK_LOG, 3);
		cap_put(&win, FURNACE_SLOT_OUTPUT, ITEM_IRON, 2);
		if(cs->lit) {
			win.furnace_burn_time = 800;
			win.furnace_current_item_burn = 1600;
			win.furnace_cook_time = 120;
		}
	} else {
		cap_put(&win, 0, ITEM_ARROW, 64);
		cap_put(&win, 1, ITEM_ARROW, 22);
		cap_put(&win, 4, ITEM_SNOW_BALL, 16);
		cap_put(&win, 8, ITEM_EGG, 5);
	}
	struct container_compact* v = &s->container;
	assert(container_compact_open_pane(v, type, size, 0, c->width, 240,
		cap_l1_upper(c) ? CONTAINER_COMPACT_PANE_UPPER : CONTAINER_COMPACT_PANE_LOWER));
	v->menu.sort_owner = s;
	struct container_glyphs g;
	cap_glyphs(c, &g);
	if(cs->half2) {
		struct container_input page = {.page = true};
		container_compact_step(v, &win, 5, &page, 1.0F / 60.0F, cap_no_send, NULL);
	}
	assert(container_compact_focus_slot(v, cs->focus));
	if(cs->holding)
		windowc_get_latest(&win)->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	cap_l1_pane_view(c);
	container_compact_render(v, &win, 0, 0, &g);
	windowc_destroy(&win);
	return true;
}
static bool cap_l1_chest_split(const struct cap* c) {
	static const struct cap_l1_cstate states[] = {{"storage", 12, false, false, false},
		{"bag", 27 + 9, false, false, false}, {"hotbar", 54 + 1, false, false, false},
		{"holding", 14, false, true, false}};
	return cap_l1_container(c, WINDOW_TYPE_CHEST, 63, states, 4);
}
static bool cap_l1_dchest_split(const struct cap* c) {
	static const struct cap_l1_cstate states[] = {{"half1", 10, false, false, false},
		{"half2", 27 + 13, true, false, false}, {"bag", 54 + 1, false, false, false}};
	return cap_l1_container(c, WINDOW_TYPE_CHEST, 90, states, 3);
}
static bool cap_l1_furnace_split(const struct cap* c) {
	static const struct cap_l1_cstate states[] = {{"input", FURNACE_SLOT_INPUT, false, false, false},
		{"fuel", FURNACE_SLOT_FUEL, false, false, false}, {"output", FURNACE_SLOT_OUTPUT, false, false, false},
		{"lit", FURNACE_SLOT_INPUT, false, false, true}};
	return cap_l1_container(c, WINDOW_TYPE_FURNACE, 39, states, 4);
}
static bool cap_l1_dispenser_split(const struct cap* c) {
	static const struct cap_l1_cstate states[] = {{"slot", 0, false, false, false},
		{"bag", 9 + 1, false, false, false}};
	return cap_l1_container(c, WINDOW_TYPE_DISPENSER, 45, states, 2);
}

/* ---- the crafting station: personal inventory / crafting table ------------- */
static bool cap_l1_station(const struct cap* c, bool table, const char* state) {
	static const char* const known[5] = {"recipes", "bag", "hotbar", "holding", "empty"};
	bool ok = false;
	for(int k = 0; k < 5; k++)
		ok = ok || !strcmp(state, known[k]);
	unsigned p = cap_player(c);
	int H = cap_pane_h(c);
	float ptr_x = 0, ptr_y = 0;
	bool ptr = cap_l1_pointer_state(state, c->width, H, &ptr_x, &ptr_y);
	if(ptr)
		state = "bag";
	else if(!ok)
		return false;
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	static struct window_container wins[2];
	for(int k = 0; k < 2; k++) {
		memset(&wins[k], 0, sizeof(wins[k]));
		assert(windowc_create(&wins[k], k ? WINDOW_TYPE_WORKBENCH : WINDOW_TYPE_INVENTORY,
			k ? CRAFTING_SIZE : INVENTORY_SIZE));
	}
	struct window_container* wc = &wins[table];
	s->windows[WINDOWC_INVENTORY] = &wins[0];
	s->windows[WINDOWC_CRAFTING] = &wins[1];
	s->visible_window = table ? WINDOWC_CRAFTING : -1;
	size_t m = table ? CRAFTING_SLOT_MAIN : INVENTORY_SLOT_MAIN;
	bool empty = !strcmp(state, "empty");
	if(!empty && H >= 480) {
		/* DESIGN-GAPS-2: full screen = the lock pictures' own stacks
		 * (hb/render_hb2.py: inventory log 3, stick 8, coal 4; table log 1,
		 * stick 8) */
		cap_put(wc, m + 0, BLOCK_LOG, table ? 1 : 3);
		cap_put(wc, m + 1, ITEM_STICK, 8);
		if(!table)
			cap_put(wc, m + 2, ITEM_COAL, 4);
	} else if(!empty) {
		/* the picture's stacks (render_r20_fable.py craft_split) */
		cap_put(wc, m + 0, BLOCK_LOG, 3);
		cap_put(wc, m + 1, BLOCK_PLANKS, 8);
		cap_put(wc, m + 2, ITEM_STICK, 16);
		cap_put(wc, m + 3, ITEM_COAL, 4);
		cap_put(wc, m + 4, BLOCK_STONE, 64);
	}
	if(!empty) {
		/* the picture's hotbar: stone in cell 0 (review round 1, Opus) */
		static const int bar[9] = {BLOCK_STONE, BLOCK_PLANKS, BLOCK_GLASS, BLOCK_TORCH,
			ITEM_IRON_PICKAXE, ITEM_BUCKET, ITEM_BREAD, 0, 0};
		for(int k = 0; k < 9; k++)
			if(bar[k]) cap_put(wc, m + 27 + (size_t)k, bar[k], k == 1 ? 12 : 1);
	}
	struct recipe_browser* b = &s->recipes;
	assert(recipe_station_open_pane(b, table ? WINDOWC_CRAFTING : WINDOWC_INVENTORY, wc, 0, c->width, H,
		c->pane == CAP_P2 ? RECIPE_STATION_PANE_LOWER : RECIPE_STATION_PANE_UPPER));
	struct container_glyphs g;
	cap_glyphs(c, &g);
	struct container_input none = {0};
	for(int k = 0; k < 80; k++)
		recipe_station_step(b, s, p, wc, &none, &g, 1.0F / 60.0F, cap_no_send, NULL);
	bool want_recipes = !strcmp(state, "recipes") || empty;
	if(b->station.slots_focus == want_recipes) {
		struct container_input swap = {.page_swap = true};
		recipe_station_step(b, s, p, wc, &swap, &g, 1.0F / 60.0F, cap_no_send, NULL);
	}
	if(!strcmp(state, "bag") || !strcmp(state, "holding"))
		for(size_t k = 0; k < b->station.slot_count; k++)
			if(b->station.slots[k].slot == m + 10) b->station.menu.selected = k;
	/* DESIGN-GAPS-2: full screen "hotbar" = the pictures' state, the
	 * highlight on the live hotbar's planks (hb2: Pick / Split, the slot's
	 * name at the right of the window's title strip) */
	if(!strcmp(state, "hotbar") && H >= 480)
		for(size_t k = 0; k < b->station.slot_count; k++)
			if(b->station.slots[k].slot == m + 27 + 1) b->station.menu.selected = k;
	if(!strcmp(state, "holding"))
		windowc_get_latest(wc)->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	/* the pointer arrives 24 px away, then moves onto its spot: a moved
	 * pointer owns the focus (gutil_menu_pointer_focus) */
	struct container_input at = {.pointer_valid = ptr, .pointer_x = ptr_x + 24, .pointer_y = ptr_y};
	if(ptr)
		recipe_station_step(b, s, p, wc, &at, &g, 1.0F / 60.0F, cap_no_send, NULL);
	at.pointer_x = ptr_x;
	for(int k = 0; k < 4; k++)
		recipe_station_step(b, s, p, wc, ptr ? &at : &none, &g, 1.0F / 60.0F, cap_no_send, NULL);
	cap_l1_pane_view(c);
	recipe_station_render(b, s, wc, &g);
	for(int k = 0; k < 2; k++)
		windowc_destroy(&wins[k]);
	return true;
}
static bool cap_l1_inventory_split(const struct cap* c) {
	return cap_l1_station(c, false, c->state);
}
static bool cap_l1_crafting_split(const struct cap* c) {
	return cap_l1_station(c, true, c->state);
}
static bool cap_l1_station_full(const struct cap* c) {
	if(!cap_is(c, "recipes") && !cap_is(c, "bag") && !cap_is(c, "hotbar")
	   && !cap_is(c, "ptr-ul") && !cap_is(c, "ptr-r") && !cap_is(c, "ptr-dl"))
		return false;
	return cap_l1_station(c, !strcmp(c->screen, "table-full"), c->state);
}

/* ---- creative: split = r24 opt-notab (two boxes), full = r20 --------------- */
static bool cap_l1_creative(const struct cap* c) {
	bool full = c->pane == CAP_FULL;
	static const char* const split_states[5] = {"list", "afterz", "bag", "holding", "armour"};
	bool inv_ptr = full && (cap_is(c, "inv-ptr-ul") || cap_is(c, "inv-ptr-r") || cap_is(c, "inv-ptr-dl"));
	bool ok = full ? cap_is(c, "blocks") || cap_is(c, "inventory") || inv_ptr : false;
	for(int k = 0; k < 5 && !full; k++)
		ok = ok || cap_is(c, split_states[k]);
	if(!ok)
		return false;
	unsigned p = cap_player(c);
	int H = cap_pane_h(c);
	struct client_session* s = &gstate.players[p];
	memset(s, 0, sizeof(*s));
	static struct window_container win;
	memset(&win, 0, sizeof(win));
	assert(windowc_create(&win, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s->windows[WINDOWC_INVENTORY] = &win;
	s->visible_window = -1;
	gstate.config_creative = true;
	gstate.remote_session = false;
	/* the picture's stacks (render_r21_fable.py CRE_BAG / CRE_HOT) */
	cap_put(&win, INVENTORY_SLOT_MAIN + 0, BLOCK_LOG, 12);
	cap_put(&win, INVENTORY_SLOT_MAIN + 1, ITEM_ARROW, 40);
	cap_put(&win, INVENTORY_SLOT_MAIN + 9, ITEM_COAL, 8);
	static const int bar[9] = {0, BLOCK_STONE, BLOCK_DIAMOND_ORE, BLOCK_TORCH, ITEM_IRON_PICKAXE,
		ITEM_BUCKET, ITEM_BREAD, BLOCK_PLANKS, ITEM_FISHING_ROD};
	for(int k = 0; k < 9; k++)
		if(bar[k]) cap_put(&win, INVENTORY_SLOT_HOTBAR + (size_t)k, bar[k], 1);
	static struct creative_picker pk;
	creative_picker_open_pane(&pk, s, p, c->width, H,
		cap_l1_upper(c) ? CREATIVE_PICKER_PANE_UPPER : CREATIVE_PICKER_PANE_LOWER);
	pk.sel[0] = 12; /* the picture's highlight: row 2, column 4 */
	struct item_data entry[1];
	uint16_t index[1];
	creative_picker_group_page(CREATIVE_GROUP_BLOCKS, 12, entry, index, 1);
	bool afterz = cap_is(c, "afterz"), bag = cap_is(c, "bag"), holding = cap_is(c, "holding");
	bool armour = cap_is(c, "armour");
	if(afterz || bag || holding) /* To inventory was pressed: the first free bag slot */
		cap_put(&win, INVENTORY_SLOT_MAIN + 2, entry[0].id, entry[0].count);
	if(armour)
		cap_put(&win, INVENTORY_SLOT_ARMOR + 1, ITEM_IRON_CHESTPLATE, 1);
	creative_picker_update(&pk, &c->frame, 0, 0, c->width, H, 1.0F / 60.0F, cap_no_send, NULL);
	if(full) {
		if(cap_is(c, "inventory") || inv_ptr)
			pk.tab = CREATIVE_PICKER_TAB_INVENTORY;
	} else if(bag || holding || armour) {
		size_t wire = armour ? INVENTORY_SLOT_ARMOR + 3 : INVENTORY_SLOT_MAIN + 2;
		pk.side = true;
		for(size_t k = 0; k < pk.slot_count; k++)
			if(pk.slots[k].slot == wire) pk.menu.selected = k;
	}
	if(holding)
		windowc_get_latest(&win)->picked_item = (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 32};
	struct input_player_frame at = c->frame;
	if(inv_ptr) {
		at.pointer_valid = cap_l1_pointer_state(c->state + 4, c->width, H, &at.pointer_x,
			&at.pointer_y);
		/* arrives 24 px away, then moves onto its spot: a moved pointer
		 * owns the focus (gutil_menu_pointer_focus) */
		at.pointer_x += 24;
		creative_picker_update(&pk, &at, 0, 0, c->width, H, 1.0F / 60.0F, cap_no_send, NULL);
		at.pointer_x -= 24;
	}
	for(int k = 0; k < 3; k++)
		creative_picker_update(&pk, &at, 0, 0, c->width, H, 1.0F / 60.0F, cap_no_send, NULL);
	cap_l1_pane_view(c);
	creative_picker_render(&pk, p, c->width, H);
	gstate.config_creative = false;
	windowc_destroy(&win);
	return true;
}

#define UI_CAPTURE_LANE1(X) \
	X("chest-split", "split", "storage,bag,hotbar,holding", \
	  "r20/fable/out/r20-fable-chest-split.png", cap_l1_chest_split) \
	X("dchest-split", "split", "half1,half2,bag", \
	  "r20/fable/out/r20-fable-dchest-split.png", cap_l1_dchest_split) \
	X("furnace-split", "split", "input,fuel,output,lit", \
	  "r20/fable/out/r20-fable-furnace-split.png", cap_l1_furnace_split) \
	X("dispenser-split", "split", "slot,bag", \
	  "r21/fable/out/r21-fable-dispenser-split-2.png", cap_l1_dispenser_split) \
	X("inventory-split", "split", "recipes,bag,hotbar,holding,empty,ptr-ul,ptr-r,ptr-dl", \
	  "r20/fable/out/r20-fable-inventory-split.png", cap_l1_inventory_split) \
	X("crafting-split", "split", "recipes,bag,hotbar,holding,empty", \
	  "r20/fable/out/r20-fable-crafting-split.png", cap_l1_crafting_split) \
	X("creative-split", "split", "list,afterz,bag,holding,armour", \
	  "r24-creative-inv/out/opt-notab.png", cap_l1_creative) \
	X("creative-full", "full", "blocks", \
	  "r20/fable/out/r20-fable-creative.png", cap_l1_creative) \
	X("creative-inv-full", "full", "inventory,inv-ptr-ul,inv-ptr-r,inv-ptr-dl", \
	  "r11/astra/out/r11-creative-inv-wii-hb2.png", cap_l1_creative) \
	X("inventory-full", "full", "recipes,bag,hotbar,ptr-ul,ptr-r,ptr-dl", \
	  "bC/astra/out/bC-astra-inv2x2-hb2.png", cap_l1_station_full) \
	X("table-full", "full", "recipes,bag,hotbar", \
	  "r13/fable/out/r13-table-wii-hb2.png", cap_l1_station_full)
