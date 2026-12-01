/* Native container UX: real input latch, screen updates and window revisions.
 * The renderer/GLFW device is absent; the server still owns slot permissions. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#undef GLFW_DLL
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include "block/blocks.h"
#include "game/game_state.h"
#include "game/gui/container_menu.h"
#include "game/gui/container_compact.h"
#include "game/gui/screen.h"
#include "platform/controller_events.h"
#include "graphics/gui_util.h"
#include "item/items.h"
#include "network/server_interface.h"
#include "item/inventory_click.h"
#include "network/inventory_logic.h"
#include "network/server_local_state.h"
#include "network/server_local.h"
#include "network/client_interface.h"
#include "item/recipe.h"
#include "platform/input_glyph.h"
#include "platform/input_owner.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/recipe_browser.h"
#include "game/gui/screen_creative_picker.h"
#include "game/gui/portrait_look.h"
#include <math.h>

static void test_quick_move_rules(void) {
	struct inventory inv;
	struct server_player player = {0};
	set_inv_slot_t changes;
	set_inv_slot_init(changes);
	assert(inventory_create(&inv, NULL, NULL, NULL, 90, 0, 0, 0));
	inv.logic = &inventory_logic_double_chest;
	inv.items[0] = (struct item_data) {.id = 1, .count = 20};
	inv.items[89] = (struct item_data) {.id = 1, .count = 60};
	assert(!inventory_quick_move(&inv, &player, 0, NULL).id);
	assert(inv.items[0].count == 20 && inv.items[89].count == 60);
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	assert(!inv.items[0].id && inv.items[89].count == 64 && inv.items[88].count == 16);
	assert(!inv.picked_item.id);
	assert(inventory_quick_move(&inv, &player, 88, changes).id);
	assert(inv.items[0].count == 16 && !inv.items[88].id);
	/* Full destination: preserve the source; partial room: move only what fits. */
	for(size_t k = 54; k < 90; k++) inv.items[k] = (struct item_data) {.id = 3, .count = 64};
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	inv.items[89] = (struct item_data) {.id = 1, .count = 63};
	/* Comparison is tested at the server boundary, after mutation. */
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	assert(inv.items[0].count == 15 && inv.items[89].count == 64);
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	assert(!inventory_quick_move(&inv, &player, 255, changes).id);
	inv.invalidated = true;
	assert(!inventory_quick_move(&inv, &player, 0, changes).id);
	inv.invalidated = false;
	inv.logic = NULL; inventory_destroy(&inv, NULL);

	/* ContainerPlayer: partial output transfers still consume one recipe. */
	assert(inventory_create(&inv, NULL, NULL, NULL, 45, 0, 0, 0));
	inv.logic = &inventory_logic_player;
	inv.items[1] = (struct item_data) {.id = BLOCK_LOG, .count = 2};
	inv.logic->post_action(&inv, &player, 1, false, true, changes);
	assert(inv.items[0].id == BLOCK_PLANKS && inv.items[0].count == 4);
	for(size_t k = 9; k < 45; k++) inv.items[k] = (struct item_data) {.id = 3, .count = 64};
	inv.items[44] = (struct item_data) {.id = BLOCK_PLANKS, .count = 62};
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	assert(inv.items[1].count == 1 && inv.items[44].count == 64);
	inv.items[43] = (struct item_data) {0};
	assert(inventory_quick_move(&inv, &player, 0, changes).id);
	assert(!inv.items[1].id && inv.items[44].count == 64 && inv.items[43].count == 4);
	assert(!inv.picked_item.id && !inv.items[0].id);
	/* No automatic armor equip. Normal inventory transfers use the hotbar. */
	inventory_clear(&inv);
	inv.items[9] = (struct item_data) {.id = ITEM_IRON_HELMET, .count = 1};
	assert(inventory_quick_move(&inv, &player, 9, changes).id);
	assert(!inv.items[5].id && inv.items[36].id == ITEM_IRON_HELMET);
	inv.picked_item = (struct item_data) {.id = 1, .count = 1};
	assert(inventory_quick_move(&inv, &player, 36, changes).id);
	assert(inv.picked_item.count == 1);
	/* PR-SAVE-B r3: an imported Count-0 helmet placed on the empty armor
	 * slot moves whole; placing "one" would wrap the uint8 cursor to 255
	 * (one worn + 255 in hand). A cursor of 2 still places exactly one. */
	inventory_clear(&inv);
	inv.picked_item = (struct item_data) {.id = ITEM_IRON_HELMET, .count = 0};
	assert(!inventory_click_pre(&inv, WINDOW_TYPE_INVENTORY, 5, false, changes, NULL));
	assert(inv.items[5].id == ITEM_IRON_HELMET && inv.items[5].count == 0);
	assert(!inv.picked_item.id && !inv.picked_item.count);
	inventory_clear(&inv);
	inv.picked_item = (struct item_data) {.id = ITEM_IRON_HELMET, .count = 2};
	assert(!inventory_click_pre(&inv, WINDOW_TYPE_INVENTORY, 5, false, changes, NULL));
	assert(inv.items[5].count == 1 && inv.picked_item.count == 1);
	inventory_clear(&inv);
	inv.logic = NULL; inventory_destroy(&inv, NULL);

	/* Beta furnace main -> hotbar, never into the output/fuel/input slots. */
	assert(inventory_create(&inv, NULL, NULL, NULL, 39, 0, 0, 0));
	inv.logic = &inventory_logic_furnace;
	inv.items[3] = (struct item_data) {.id = ITEM_COAL, .count = 16};
	assert(inventory_quick_move(&inv, &player, 3, changes).id);
	assert(inv.items[30].count == 16 && !inv.items[0].id && !inv.items[1].id && !inv.items[2].id);
	inv.logic = NULL; inventory_destroy(&inv, NULL);
	set_inv_slot_clear(changes);
	puts("PASS quick move: transfer order, partial/full stacks, stale requests, whole crafting result, armor/furnace restrictions");
}

static void test_quick_cake(void) {
	struct inventory inv;
	struct server_player actor = {0};
	set_inv_slot_t changes;
	set_inv_slot_init(changes);
	assert(inventory_create(&inv, NULL, NULL, NULL, CRAFTING_SIZE, 0, 0, 0));
	inv.logic = &inventory_logic_crafting;
	const uint16_t recipe[] = {ITEM_MILK_BUCKET, ITEM_MILK_BUCKET, ITEM_MILK_BUCKET,
		ITEM_SUGAR, ITEM_EGG, ITEM_SUGAR, ITEM_WHEAT, ITEM_WHEAT, ITEM_WHEAT};
	for(size_t k = 0; k < 9; k++) inv.items[1 + k] = (struct item_data) {.id = recipe[k], .count = 1};
	inv.logic->post_action(&inv, &actor, 1, false, true, changes);
	assert(inv.items[0].id == ITEM_CAKE);
	assert(inventory_quick_move(&inv, &actor, 0, changes).id);
	assert(inv.items[45].id == ITEM_CAKE && inv.items[45].count == 1);
	for(size_t k = 1; k <= 3; k++) assert(inv.items[k].id == ITEM_BUCKET && inv.items[k].count == 1);
	for(size_t k = 4; k <= 9; k++) assert(!inv.items[k].id);
	assert(!inv.items[0].id && !inv.picked_item.id);
	inv.logic = NULL; inventory_destroy(&inv, NULL);
	set_inv_slot_clear(changes);
	puts("PASS quick craft: real cake recipe consumed once; all three buckets stay in the crafting grid");
}

extern GLFWwindow* window;
static bool keys[GLFW_KEY_LAST + 1];
static bool mouse_buttons[GLFW_MOUSE_BUTTON_LAST + 1];
static double px = -1, py = -1;

int glfwGetKey(GLFWwindow* w, int key) {
	(void)w;
	assert(key >= 0 && key <= GLFW_KEY_LAST);
	return keys[key] ? GLFW_PRESS : GLFW_RELEASE;
}
int glfwGetMouseButton(GLFWwindow* w, int button) {
	(void)w;
	assert(button >= 0 && button <= GLFW_MOUSE_BUTTON_LAST);
	return mouse_buttons[button] ? GLFW_PRESS : GLFW_RELEASE;
}
void glfwSetInputMode(GLFWwindow* w, int mode, int value) {
	(void)w; (void)mode; (void)value;
}
void glfwSetCursorPos(GLFWwindow* w, double x, double y) {
	(void)w; px = x; py = y;
}
void glfwGetCursorPos(GLFWwindow* w, double* x, double* y) {
	(void)w; *x = px; *y = py;
}
#ifdef _WIN32
int (*__imp_glfwGetKey)(GLFWwindow*, int) = glfwGetKey;
int (*__imp_glfwGetMouseButton)(GLFWwindow*, int) = glfwGetMouseButton;
void (*__imp_glfwSetInputMode)(GLFWwindow*, int, int) = glfwSetInputMode;
void (*__imp_glfwSetCursorPos)(GLFWwindow*, double, double) = glfwSetCursorPos;
void (*__imp_glfwGetCursorPos)(GLFWwindow*, double*, double*) = glfwGetCursorPos;
#endif

struct capture {
	unsigned clicks, closes, drops, pauses;
	struct server_rpc last;
};
static void receive(struct server_rpc* call, void* user) {
	struct capture* out = user;
	out->last = *call;
	out->clicks += call->type == SRPC_WINDOW_CLICK;
	out->closes += call->type == SRPC_WINDOW_CLOSE;
	out->drops += call->type == SRPC_WINDOW_DROP;
	out->pauses += call->type == SRPC_TOGGLE_PAUSE;
}
static struct capture drain(void) {
	struct capture out = {0};
	svin_process_messages(receive, &out, false);
	return out;
}
static void frame(struct screen* screen, const char* pressed, float dt) {
	memset(keys, 0, sizeof(keys));
	for(const char* p = pressed; *p; p++)
		keys[(unsigned char)*p] = true;
	input_poll();
	screen->update(screen, dt);
}
static void press(struct screen* screen, const char* pressed) {
	frame(screen, "", 0.016F);
	frame(screen, pressed, 0.016F);
}

static void test_bindings(void) {
	/* These keys were intentionally omitted from the loaded legacy config. */
	memset(keys, 0, sizeof(keys));
	input_poll();
	keys['R'] = true;
	input_poll();
	assert(input_pressed(IB_GUI_SPLIT));
	assert(!input_pressed(IB_GUI_CLICK_ALT));
	struct container_input input;
	container_menu_read_input(&input, 0, 0, 640, 480);
	assert(input.split && !input.close);
	int symbol, glyph;
	enum input_category category;
	assert(input_symbol(IB_GUI_SPLIT, &symbol, &glyph, &category));
	assert(glyph == INPUT_GLYPH_PC_KEY_BASE + 'R'); /* R cap, as the real binding */
	JSON_Object* root = json_object(gstate.config_user.root);
	assert(json_object_dotset_value(root, "input.gui_split", json_value_init_array()) == JSONSuccess);
	assert(json_object_dotset_value(root, "input.gui_click_alt", json_parse_string("[1001]")) == JSONSuccess);
	memset(keys, 0, sizeof(keys)); memset(mouse_buttons, 0, sizeof(mouse_buttons)); input_poll();
	mouse_buttons[GLFW_MOUSE_BUTTON_RIGHT] = true; input_poll();
	container_menu_read_input(&input, 0, 0, 640, 480);
	assert(input.split && !input.close); /* Beta PC right-click remains split. */
	assert(json_object_dotset_value(root, "input.gui_click_alt", json_parse_string("[66]")) == JSONSuccess);
	memset(mouse_buttons, 0, sizeof(mouse_buttons)); input_poll();
	memset(keys, 0, sizeof(keys)); input_poll();
	keys['R'] = true; input_poll();
	assert(!input_pressed(IB_GUI_SPLIT));
	assert(!input_symbol(IB_GUI_SPLIT, &symbol, &glyph, &category));
	assert(json_object_dotremove(root, "input.gui_split") == JSONSuccess);
	assert(json_object_dotset_value(root, "input.gui_quick_move", json_parse_string("[69]")) == JSONSuccess);
	memset(keys, 0, sizeof(keys)); input_poll();
	keys['E'] = true; input_poll();
	container_menu_read_input(&input, 0, 0, 640, 480);
	assert(input.quick_move && input.close); /* Close is never suppressed by Quick Move. */
	assert(json_object_dotremove(root, "input.gui_quick_move") == JSONSuccess);
	assert(config_set_string(&gstate.config_user, "debug.container_glyphs", "wiimote"));
	assert(input_symbol(IB_INVENTORY, &symbol, &glyph, &category));
	assert(glyph == 2 && category == INPUT_CAT_NUNCHUK);
	assert(input_symbol(IB_HOME, &symbol, &glyph, &category) && glyph == 4);
	assert(config_set_string(&gstate.config_user, "debug.container_glyphs", "classic"));
	assert(input_symbol(IB_GUI_QUICK_MOVE, &symbol, &glyph, &category));
	assert(glyph == 13 && category == INPUT_CAT_CLASSIC_CONTROLLER);
	assert(input_symbol(IB_GUI_SPLIT, &symbol, &glyph, &category) && glyph == 11);
	assert(input_symbol(IB_INVENTORY, &symbol, &glyph, &category) && glyph == 12);
	assert(input_symbol(IB_GUI_DROP, &symbol, &glyph, &category) && glyph == 6);
	assert(input_symbol(IB_GUI_PREVIOUS, &symbol, &glyph, &category) && glyph == 22);
	assert(input_symbol(IB_GUI_PAGE, &symbol, &glyph, &category) && glyph == 23);
	assert(config_set_string(&gstate.config_user, "debug.container_glyphs", "auto"));
	puts("PASS container bindings: legacy fallback, matching glyph, explicit disable");
}

static void test_neighbors(void) {
	struct container_slot slots[45];
	for(int k = 0; k < 45; k++)
		slots[k] = (struct container_slot) {(k % 9) * 36, (k / 9) * 36, k, 0};
	for(size_t k = 0; k < 45; k++) {
		assert(container_menu_neighbor(slots, 45, k, -2) == (k % 9 ? k - 1 : k));
		assert(container_menu_neighbor(slots, 45, k, 2) == (k % 9 < 8 ? k + 1 : k));
		assert(container_menu_neighbor(slots, 45, k, -1) == (k >= 9 ? k - 9 : k));
		assert(container_menu_neighbor(slots, 45, k, 1) == (k < 36 ? k + 9 : k));
	}
	puts("PASS container navigation: every empty grid slot reachable, clamped edges");
}

/* GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B"; was: T opened the full
 * screen Manual Grid popup and the slot cases ran on the popup): full screen
 * the table's window box IS the container -- T puts the focus on the REAL
 * 3x3's first slot (wire CRAFTING_SLOT_INPUT), no popup, the station stays. */
static void enter_manual_container(struct screen* screen){
 if(screen!=&screen_crafting)return;
 const struct recipe_station* st=&gstate.players[0].recipes.station;
 assert(gstate.players[0].recipes.active);press(screen,"T");
 assert(gstate.players[0].recipes.active&&!gstate.players[0].manual_grid.active&&st->slots_focus
  &&st->slots[st->menu.selected].slot==CRAFTING_SLOT_INPUT);
}
/* The table station's (full screen) window-box slot `wire`: its top-left. */
static void station_slot_xy(size_t wire,float* x,float* y){
 const struct recipe_station* st=&gstate.players[0].recipes.station;
 for(size_t k=0;k<st->slot_count;k++)if(st->slots[k].slot==wire){*x=st->slots[k].x;*y=st->slots[k].y;return;}
 assert(!"slot not on the station");
}
static void test_screens(void) {
	struct screen* screens[] = {&screen_inventory, &screen_crafting,
		&screen_furnace, &screen_chest, &screen_dispenser, &screen_iron_chest};
	const int ids[] = {WINDOWC_INVENTORY, WINDOWC_CRAFTING, WINDOWC_FURNACE,
		WINDOWC_CHEST, WINDOWC_DISPENSER, WINDOWC_IRON_CHEST};
	const size_t hotbars[] = {36, 37, 30, 54, 36, 81};
	const size_t mains[] = {9, 10, 3, 27, 9, 54};
	for(size_t k = 0; k < 6; k++) {
		struct screen* screen = screens[k];
		struct window_container* wc = gstate.players[0].windows[ids[k]];
		screen_set(screen);
  enter_manual_container(screen);
		px = py = -1;
		/* Empty targets still emit the selected authoritative slot id. */
		press(screen, "D "); /* R-B consumes simultaneous navigation + A */
		struct capture c = drain();
		assert(!c.clicks);
		press(screen, " ");
		c = drain();
		/* k == 1 (GC-X: now the station's real 3x3, was the popup): D (right)
		 * from its first slot, wire 1, is wire 2 -- the same id as before */
		assert(c.clicks == 1 && c.last.payload.window_click.slot == (k==1?2:hotbars[k]+1));
		windowc_discard_pending_actions(wc);

		/* A stationary pointer must not override directional focus.
		 * UI card 02 round 2 (lead ruling on Sol R-UI02a P1-1): the
		 * dispenser (k == 4) is a LOCKED container and follows the pointer
		 * rule instead -- with the pointer on screen a press acts only on
		 * the slot the pointer rests on (168,236 is bag slot 0 = wire
		 * mains[k]), never on the D-pad's highlight. The other five
		 * screens keep the rule above. */
		/* UI card 13 (lead OK 2026-11-20): the personal inventory (k == 0)
		 * is the crafting station, a LOCKED container too: same rule as the
		 * dispenser; 310,250 is its bag slot 0 (303,244, 32 px) = wire 9. */
		/* UI card 13 r2: the workbench's Manual Grid (k == 1) is a locked
		 * container too (live hotbar row); 183,250 is its bag slot 0
		 * (176,244, 32 px) = wire 10. */
		/* UI card 15: the furnace (k == 2) and the chest (k == 3) are
		 * locked containers too; their bag slot 0 is 140,210 (furnace) /
		 * 140,204 (chest), 40 px = wire mains[k]. */
		size_t pointed = (k == 4 || k == 0 || k == 1 || k == 2 || k == 3) ? mains[k] : mains[k] + 1;
		screen_set(screen);
  enter_manual_container(screen);
		px = k == 5 ? 44 : 168;
		py = k == 5 ? 226 : 236; /* B3: inventory/machine panels up 14 (was 250) */
		/* Frozen chest.html:10,14,16,18: first player row at y=190. */
		if(k == 3) py = 198;
		if(k == 2) { px = 148; py = 218; }
		if(k == 3) { px = 148; py = 212; }
		if(k == 0) { px = 310; py = 250; }
		if(k == 1) { /* GC-X: the station's own bag slot 0 (was the popup's 183,250) */
			float sx, sy;
			station_slot_xy(mains[1], &sx, &sy);
			px = sx + 7; py = sy + 6;
		}
		frame(screen, "", 0.016F);
		press(screen, "D ");
		c = drain();
		assert(!c.clicks);
		press(screen, " ");
		c = drain();
		assert(c.clicks == 1 && c.last.payload.window_click.slot == pointed);
		windowc_discard_pending_actions(wc);
		px += 2;
		press(screen, " ");
		c = drain();
		assert(c.clicks == 1 && c.last.payload.window_click.slot == pointed);
		windowc_discard_pending_actions(wc);

		/* Split routes to the existing right-click action, not to Back. */
		px = py = -1;
		struct inventory* inv = windowc_get_latest(wc);
		inventory_set_slot(inv, pointed,
			(struct item_data) {.id = 1, .count = 9});
		press(screen, "R");
		c = drain();
		assert(c.clicks == 1 && c.closes == 0 && c.last.payload.window_click.right_click);
		assert(windowc_get_latest(wc)->picked_item.count == 5);
		assert(windowc_get_latest(wc)->items[pointed].count == 4);
		windowc_discard_pending_actions(wc);

		/* Outside clicks no longer implicitly drop. Explicit Drop sends one
		 * request and predicts the cursor deletion before either provider ACKs. */
		inv = windowc_get_latest(wc);
		inventory_set_picked_item(inv, (struct item_data) {.id = 1, .count = 9});
		px = py = 10;
		frame(screen, "", 0.016F); /* reacquire */
		px = 30; /* deliberate movement takes pointer ownership */
		press(screen, " ");
		c = drain();
		assert(!c.clicks && !c.drops);
		press(screen, "Q");
		c = drain();
		assert(c.drops == 1 && c.last.payload.window_drop.window == ids[k]);
		assert(!c.last.payload.window_drop.right && !windowc_get_latest(wc)->picked_item.id);
		windowc_action_apply_result(wc, c.last.payload.window_drop.action_id, true);
		inv = windowc_get_latest(wc);
		frame(screen, "Q", 1.0F);
		c = drain(); assert(!c.drops);
		inventory_set_picked_item(inv, (struct item_data){.id = 1, .count = 9});
		/* Inventory owns the frame. Containers return the cursor before
		 * sending Close; the PLAYER inventory closes as Beta does: one Close,
		 * the window owner drops the cursor (Container.java:154-160). */
		press(screen, "ERQ ");
		c = drain();
		if(k == 0) {
			assert(c.closes == 1 && !c.clicks && !c.drops);
			inventory_clear(windowc_get_latest(wc));
			continue;
		}
		assert(!c.closes && c.clicks == 1 && !c.drops);
		assert(inv->picked_item.count == 9);
		windowc_action_apply_result(wc, c.last.payload.window_click.action_id, true);
		frame(screen, "", .016F);
		c = drain();
		/* GC-X (was: k == 1 first returned from the popup, then a second E
		 * closed): the station's window box closes as the other containers */
		assert(c.closes == 1 && !c.drops && !gstate.players[0].manual_grid.active);
		inventory_clear(windowc_get_latest(wc));
	}
	puts("PASS all six screens: empty slots, focus priority, Split, explicit Drop, Back");
}

/* Q7 (maintainer 2026-10-31): the full-screen 90-slot chest shows ONE 27-slot
 * half at a time in the 3-row panel (off 146,24): storage cells at
 * x 160+36c, y 58+36r. Section Next/Prev (F/G) and the header's "<" ">"
 * arrows swap halves; the focus keeps its cell. */
static void test_full_chest(void) {
	struct window_container* wc = gstate.players[0].windows[WINDOWC_CHEST];
	windowc_destroy(wc);
	assert(windowc_create(wc, WINDOW_TYPE_CHEST, 90));
	screen_set(&screen_chest);
	px = py = -1;
	struct capture c = drain();
	assert(!c.clicks && !c.closes && !c.drops);
	for(unsigned half = 0; half < 2; half++) {
		/* Every cell of the shown half addresses that half's storage slot.
		 * UI card 15: the locked box, 40 px cells from 140,58. */
		for(size_t k = 0; k < 27; k++) {
			px = 150 + (k % 9) * 40; py = 70 + (k / 9) * 40;
			frame(&screen_chest, "", .016F);
			px += 10; /* deliberate pointer reacquisition on the first cell */
			press(&screen_chest, " ");
			c = drain();
			assert(c.clicks == 1 && c.last.payload.window_click.slot == half * 27 + k);
			windowc_discard_pending_actions(wc);
		}
		/* The row under the storage is the player's first main row (54):
		 * card 15, the Inventory box rows from 204. */
		px = 150; py = 216;
		frame(&screen_chest, "", .016F); px += 10;
		press(&screen_chest, " ");
		c = drain();
		assert(c.clicks == 1 && c.last.payload.window_click.slot == 54);
		windowc_discard_pending_actions(wc);
		/* Section Next (F) swaps the half; it never clicks, drops or closes. */
		px = py = -1;
		press(&screen_chest, "F");
		c = drain();
		assert(!c.clicks && !c.closes && !c.drops);
	}
	/* Two swaps are a round trip; Previous (G) is the other direction. */
	px = 160; py = 70; frame(&screen_chest, "", .016F); px = 150; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 0);
	windowc_discard_pending_actions(wc);
	px = py = -1; press(&screen_chest, "G"); c = drain(); assert(!c.clicks);
	px = 160; py = 70; frame(&screen_chest, "", .016F); px = 150; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 27);
	windowc_discard_pending_actions(wc);
	/* UI card 15: the "Chest 1" tab (right of the title row, 332..413 x
	 * 30..55, the rect the painter draws) is the pointer target now; a
	 * rested A shows Chest 1 and never clicks. */
	struct gutil_button_bounds r[4];
	px = 332 + 41; py = 30 + 13;
	frame(&screen_chest, "", .016F); px += 1; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); c = drain();
	assert(!c.clicks && !c.closes && !c.drops);
	px = 160; py = 70; frame(&screen_chest, "", .016F); px = 150; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 0 && "the Chest 1 tab did not swap back to half 1");
	windowc_discard_pending_actions(wc);

	/* The UNPAGED 63-slot chest draws no header arrows, so a click on the
	 * rect where the paged chest's "<" sits must NOT jump the focus section
	 * (the bug: container_menu_update hit-tested the invisible rects). */
	windowc_destroy(wc);
	assert(windowc_create(wc, WINDOW_TYPE_CHEST, 63));
	screen_set(&screen_chest);
	px = py = -1; frame(&screen_chest, "", .016F);
	container_chest_header_rects(146, 24, 348, "Chest", r);
	px = r[0].x + r[0].width / 2.0; py = r[0].y + r[0].height / 2.0;
	frame(&screen_chest, "", .016F); px += 1; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); drain();
	windowc_discard_pending_actions(wc);
	px = py = -1; frame(&screen_chest, "", .016F);
	press(&screen_chest, " "); c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 54
		   && "the invisible header rect jumped the focus to the storage section");
	windowc_discard_pending_actions(wc);
	/* The later round-trip test expects the double chest window again. */
	windowc_destroy(wc);
	assert(windowc_create(wc, WINDOW_TYPE_CHEST, 90));
	puts("PASS full chest: 90 slots as two 27-slot halves (F/G and the Chest 1 tab swap, "
		 "focus keeps its cell); the unpaged chest hit-tests no header rect");
}

static bool capture_send(void* user, struct server_rpc* rpc) {
	receive(rpc, user);
	return true;
}

static void test_quick_move_ui(void) {
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_CHEST, 90));
	struct inventory* inv = windowc_get_latest(&wc);
	inv->items[0] = (struct item_data) {.id = 1, .count = 12};
	struct container_menu menu = {0};
	const struct container_slot slots[] = {{160, 44, 0, 0}};
	struct container_input quick = {.quick_move = true, .pick = true};
	struct capture calls = {0};
	container_menu_step(&menu, slots, 1, 0, 0, &wc, 3, &quick, .016F, capture_send, &calls);
	assert(calls.clicks == 1 && calls.last.payload.window_click.quick_move);
	assert(calls.last.payload.window_click.expected.count == 12 && wc.quick_pending);
	assert(!windowc_get_latest(&wc)->items[0].id);
	assert(windowc_get_latest(&wc)->items[89].count == 12);
	assert(!windowc_get_latest(&wc)->picked_item.id);
	/* A slot update while the request is pending must not replay it as Pick. */
	windowc_slot_change(&wc, 0, (struct item_data) {.id = 1, .count = 5});
	assert(!windowc_get_latest(&wc)->items[0].id);
	assert(windowc_get_latest(&wc)->items[89].count == 5);
	assert(!windowc_get_latest(&wc)->picked_item.id);
	container_menu_step(&menu, slots, 1, 0, 0, &wc, 3, &quick, .016F, capture_send, &calls);
	assert(calls.clicks == 1);
	windowc_action_apply_result(&wc, calls.last.payload.window_click.action_id, false);
	assert(!wc.quick_pending && windowc_get_latest(&wc)->items[0].count == 5);
	windowc_destroy(&wc);
	puts("PASS quick move UI: one request, predicted transfer/replay, rejection keeps authoritative contents");
}
static void test_slot_activation_order(void) {
	struct window_container wc;
	assert(windowc_create(&wc,WINDOW_TYPE_CHEST,90));
	struct inventory* inv=windowc_get_latest(&wc);
	inv->items[0]=(struct item_data){.id=BLOCK_DIRT,.count=1};
	inv->items[1]=(struct item_data){.id=BLOCK_STONE,.count=1};
	const struct container_slot slots[]={{0,0,0,0},{40,0,1,0}};
	struct container_menu menu={.selected=1,.focus={.initialized=true}};
	struct capture calls={0};
	struct container_input in={.pointer_valid=true,.pointer_x=1,.pointer_y=1};
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	in.pick=true;
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	assert(!calls.clicks&&menu.selected==0); /* focus-only on first A */
	in.pick=false;in.right=true;
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	in.right=false;in.pick=true;
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	assert(calls.clicks==1&&calls.last.payload.window_click.slot==1);
	in.pick=false;in.pointer_x=20;
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	assert(menu.selected==0);
	in.pick=true;
	container_menu_step(&menu,slots,2,0,0,&wc,3,&in,.016F,capture_send,&calls);
	assert(calls.clicks==2&&calls.last.payload.window_click.slot==0);
	windowc_destroy(&wc);
	puts("PASS container last input wins: focus-only, ring slot, moved sprite slot");
}

static void apply_reply(const struct client_rpc* rpc, void* user) {
	(void)user;
	struct client_rpc copy = *rpc;
	clin_process_direct(&copy);
}

static void test_quick_move_round_trip(void) {
	static struct server_local server;
	struct inventory authoritative;
	assert(inventory_create(&authoritative, NULL, NULL, NULL, 90, 0, 0, 0));
	authoritative.logic = &inventory_logic_double_chest;
	server.player.active_inventory = &authoritative;
	server.player.has_pos = server.player.finished_loading = true;
	struct window_container* wc = gstate.players[0].windows[WINDOWC_CHEST];
	struct window_container* saved = gstate.players[0].windows[WINDOWC_IRON_CHEST];
	gstate.players[0].windows[WINDOWC_IRON_CHEST] = wc;
	windowc_discard_pending_actions(wc);
	inventory_clear(windowc_get_latest(wc));
	authoritative.items[75] = (struct item_data) {.id = ITEM_COAL, .count = 64};
	windowc_slot_change(wc, 75, authoritative.items[75]);
	assert(clin_init());
	clin_test_set_rpc_observer(apply_reply, NULL);
	struct container_menu menu = {0};
	struct container_slot target = {160, 44, 75, 0};
	struct container_input split = {.split = true}, pick = {.pick = true}, quick = {.quick_move = true};
	struct capture calls = {0};
	container_menu_step(&menu, &target, 1, 0, 0, wc, WINDOWC_IRON_CHEST, &split, .016F, capture_send, &calls);
	server_local_test_process_rpc(&server, &calls.last);
	clin_drain_discard();
	assert(authoritative.picked_item.count == 32 && authoritative.items[75].count == 32);
	assert(windowc_get_latest(wc)->picked_item.count == 32);
	target.slot = 27;
	container_menu_step(&menu, &target, 1, 0, 0, wc, WINDOWC_IRON_CHEST, &pick, .016F, capture_send, &calls);
	server_local_test_process_rpc(&server, &calls.last);
	clin_drain_discard();
	assert(authoritative.items[27].count == 32 && !authoritative.picked_item.id);
	assert(windowc_get_latest(wc)->items[27].count == 32);
	container_menu_step(&menu, &target, 1, 0, 0, wc, WINDOWC_IRON_CHEST, &quick, .016F, capture_send, &calls);
	server_local_test_process_rpc(&server, &calls.last);
	clin_drain_discard();
	assert(authoritative.items[75].count == 64 && !authoritative.items[27].id);
	assert(windowc_get_latest(wc)->items[75].count == 64 && !windowc_get_latest(wc)->items[27].id);
	/* Large-chest storage must never be mirrored into player main slots. */
	struct client_rpc update = {.type = CRPC_INVENTORY_SLOT,
		.payload.inventory_slot = {.window = WINDOWC_IRON_CHEST, .slot = 27,
			.item = {.id = ITEM_COAL, .count = 7}}};
	struct inventory* player = windowc_get_latest(gstate.players[0].windows[0]);
	struct item_data before = player->items[9];
	clin_process_direct(&update);
	assert(player->items[9].id == before.id && player->items[9].count == before.count);
	update.payload.inventory_slot.slot = 54;
	clin_process_direct(&update);
	assert(player->items[9].id == ITEM_COAL && player->items[9].count == 7);
	clin_test_set_rpc_observer(NULL, NULL);
	gstate.players[0].windows[WINDOWC_IRON_CHEST] = saved;
	authoritative.logic = NULL;
	inventory_destroy(&authoritative, NULL);
	inventory_clear(windowc_get_latest(wc));
	inventory_clear(player);
	puts("PASS live RPC round trip: split 64 into 32+32, place in Chest 2, quick-merge to 64, correct large-chest player mirror");
}

static void assert_compact_slots(const struct container_compact* v,
	bool seen[90], size_t capacity) {
	bool reachable[90] = {0};
	reachable[0] = true;
	for(size_t pass = 0; pass < v->count; pass++) {
		for(size_t k = 0; k < v->count; k++) {
			if(!reachable[k]) continue;
			const int directions[] = {-2, -1, 1, 2};
			/* UI card 02: a view with a live hotbar row (the dispenser)
			 * moves by the one-hotbar rule. */
			struct container_menu walk = v->menu;
			for(size_t d = 0; d < 4; d++)
				reachable[v->menu.live_count
					? container_menu_live_step(&walk, v->slots, v->count, k, directions[d])
					: container_menu_neighbor(v->slots, v->count, k, directions[d])] = true;
		}
	}
	for(size_t k = 0; k < v->count; k++) {
		const struct container_slot* a = &v->slots[k];
		assert(a->slot < capacity && reachable[k]);
		int ae=container_slot_extent(&v->menu,a);
  /* UI card 15: the split chest and furnace are the same locked look. */
  if(v->type==WINDOW_TYPE_DISPENSER||v->type==WINDOW_TYPE_CHEST||v->type==WINDOW_TYPE_FURNACE) {
   /* DESIGN-BUILD 11-22 (r20-fable-chest-split / -furnace-split,
    * r21-fable-dispenser-split-2; container_compact_open = the LOWER pane,
    * first safe row b = 12): 30 px storage and bag cells from row b+27,
    * the dispenser's nine on 40 px, the furnace art's own 36 / 52 px
    * frames; the 9 hotbar descriptors (still the menu's live row) are the
    * Inventory box's own 4th row at b+121, 30 px; the boxes end at b+164. */
   bool live=container_menu_live_index(&v->menu,k)>=0;
   bool machine=v->type!=WINDOW_TYPE_CHEST&&a->slot<v->main_base;
   assert(machine?(ae==(v->type==WINDOW_TYPE_DISPENSER?40:a->slot==FURNACE_SLOT_OUTPUT?52:36)):ae==30);
   assert(a->x >= 32 && a->x + ae <= 608);
   assert(live ? a->y == 12 + 121 : (a->y >= 12 + 27 && a->y + ae <= 12 + 165));
   seen[a->slot] = true;
   for(size_t j = 0; j < k; j++) {
    const struct container_slot* b = &v->slots[j];
    assert(a->slot != b->slot);
    int be=container_slot_extent(&v->menu,b);
    assert(a->x+ae<=b->x||b->x+be<=a->x||a->y+ae<=b->y||b->y+be<=a->y);
   }
   continue;
  }
  assert(ae==26||ae==28||ae==32||ae==36); /* 26 = T13 split inventory work area */
  assert(a->x >= 32 && a->x + ae <= 608);
		assert(a->y >= 40 && a->y + ae <= 188);
		seen[a->slot] = true;
		for(size_t j = 0; j < k; j++) {
			const struct container_slot* b = &v->slots[j];
			assert(a->slot != b->slot);
			int be=container_slot_extent(&v->menu,b);
   assert(a->x+ae<=b->x||b->x+be<=a->x||a->y+ae<=b->y||b->y+be<=a->y);
		}
	}
}

static void test_compact_layouts(void) {
	assert(container_layout_for_height(480) == CONTAINER_LAYOUT_FULL);
	assert(container_layout_for_height(240) == CONTAINER_LAYOUT_COMPACT);
	const enum window_type types[] = {WINDOW_TYPE_INVENTORY, WINDOW_TYPE_WORKBENCH,
		WINDOW_TYPE_FURNACE, WINDOW_TYPE_DISPENSER, WINDOW_TYPE_CHEST,
		WINDOW_TYPE_CHEST, WINDOW_TYPE_IRON_CHEST};
	const size_t sizes[] = {45, 46, 39, 45, 63, 90, 90};
	for(size_t k = 0; k < 7; k++) {
		struct container_compact v;
		struct window_container wc;
		assert(windowc_create(&wc, types[k], sizes[k]));
		bool machine=types[k]==WINDOW_TYPE_FURNACE||types[k]==WINDOW_TYPE_DISPENSER
			||types[k]==WINDOW_TYPE_CHEST; /* UI card 15: the chest full screen too */
  assert(container_compact_open(&v, types[k], sizes[k], 0, 640, 480)==machine);
		assert(!container_compact_open(&v, types[k], sizes[k], 0, 640, 120));
		assert(container_compact_open(&v, types[k], sizes[k], 0, 640, 240));
		bool seen[90] = {0};
		struct capture calls = {0};
		struct container_input page = {.page = true, .pick = true, .drop = true};
		unsigned initial = v.view;
		for(unsigned p = 0; p < v.view_count; p++) {
			assert_compact_slots(&v, seen, sizes[k]);
			if(v.type==WINDOW_TYPE_INVENTORY){
    /* T13 approved V1: ONE split page -- 36 carried slots + armor, real 2x2
     * and output on 26 px cells (v1-5-split-inventory). */
    assert(v.view_count==1&&v.count==45);
    for(size_t j=0;j<36;j++){assert(v.slots[j].slot==v.main_base+j);assert(v.slots[j].x==272+(int)(j%9)*36);assert(v.slots[j].y==40+(int)(j/9)*36+(j>=27?4:0));}
    for(size_t j=36;j<v.count;j++)assert(v.slots[j].extent==26);
    for(size_t j=0;j<4;j++){
     assert(v.slots[36+j].slot==INVENTORY_SLOT_ARMOR+j&&v.slots[36+j].x==44&&v.slots[36+j].y==46+(int)j*26);
     assert(v.slots[40+j].slot==INVENTORY_SLOT_CRAFTING+j&&v.slots[40+j].x==138+(int)(j%2)*26&&v.slots[40+j].y==64+(int)(j/2)*26);
    }
    assert(v.slots[44].slot==INVENTORY_SLOT_OUTPUT&&v.slots[44].x==220&&v.slots[44].y==76);
   }else if(v.type==WINDOW_TYPE_CHEST){
    /* UI card 15: one view per Q7 half = 27 storage + 27 bag + 9 live */
    assert(v.count==63&&v.view_count==(sizes[k]==90?2u:1u));
    for(size_t j=0;j<27;j++)assert(v.slots[j].slot==v.view*27+j&&v.slots[27+j].slot==v.main_base+j);
   }else if(machine){
    size_t work=v.type==WINDOW_TYPE_FURNACE?3:9;assert(v.view_count==1&&v.count==work+36);
    for(size_t j=0;j<36;j++)assert(v.slots[work+j].slot==v.main_base+j);
   }else if(v.view == 0) {
    assert(v.count == 36);
				for(size_t j = 0; j < 36; j++) assert(v.slots[j].slot == v.main_base + j);
			}
			v.menu.selected = v.count - 1; /* Tab meaning never depends on focus. */
			struct container_input nav=page;if(machine)nav.pick=nav.drop=false;
   assert(!container_compact_step(&v, &wc, 7, &nav, .016F, capture_send, &calls));
			assert(v.slots[v.type==WINDOW_TYPE_INVENTORY?27:v.count-9].slot == v.main_base + 27);
		}
		assert(v.view == initial);
		struct container_input previous = {.previous = true};
		container_compact_step(&v, &wc, 7, &previous, .016F, capture_send, &calls);
		assert(v.view == (initial + v.view_count - 1) % v.view_count);
		struct container_input nav=page;if(machine)nav.pick=nav.drop=false;
  container_compact_step(&v, &wc, 7, &nav, .016F, capture_send, &calls);
		if(v.type==WINDOW_TYPE_INVENTORY) {
			/* Next is the full inventory's section jump (craft/armor -> main ->
			 * hotbar), never a page and never a click. */
			assert(v.view == initial && v.slots[v.menu.selected].slot >= v.main_base
				&& v.slots[v.menu.selected].slot < v.main_base + 27);
			for(size_t slot = 0; slot < sizes[k]; slot++) assert(seen[slot]);
			assert(!calls.clicks && !calls.drops && !calls.closes);
			windowc_destroy(&wc);
			continue; /* no header Previous/Next pointer targets any more */
		}
		assert(v.view == initial && v.menu.selected == v.count - 1);
		v.menu.focus.pointer_owner = true;
		struct container_input pointer_next = {.pointer_valid = true,
			.pointer_x = 400, .pointer_y = 24, .pick = true};
		/* Approved header: Next follows the measured title + 8 px (Astra ui1),
		 * the same rectangle the renderer and the pointer test use. */
		struct menu_tab_strip strip;
		if(v.type == WINDOW_TYPE_CHEST && container_compact_tab_strip(&v, 0, 0, &strip)) {
			/* UI card 15: the Large Chest's "2" tab (the strip the painter
			 * draws); the locked pointer rule needs the pointer rested a
			 * full frame before the fresh A. */
			unsigned next_tab = (v.view + 1) % v.view_count;
			pointer_next.pointer_x = strip.tabs[next_tab].x + 2.0F;
			pointer_next.pointer_y = strip.tabs[next_tab].y + 2.0F;
			struct container_input rest = pointer_next;
			rest.pick = false;
			container_compact_step(&v, &wc, 7, &rest, .016F, capture_send, &calls);
		}
		container_compact_step(&v, &wc, 7, &pointer_next, .016F, capture_send, &calls);
		assert(v.view == (initial + 1) % v.view_count);
		for(size_t slot = 0; slot < sizes[k]; slot++) assert(seen[slot]);
		assert(!calls.clicks && !calls.drops && !calls.closes);
		windowc_destroy(&wc);
	}
	puts("PASS compact layouts: every slot reachable across pages, no overlap, mixed 28/32/36px slots");
}

static void test_two_view_owners(void) {
	struct container_compact a, b;
	struct window_container wa, wb;
	assert(windowc_create(&wa, WINDOW_TYPE_CHEST, 90));
	assert(windowc_create(&wb, WINDOW_TYPE_CHEST, 90));
	assert(container_compact_open(&a, wa.type, wa.slot_count, 0, 640, 240));
	assert(container_compact_open(&b, wb.type, wb.slot_count, 0, 640, 240));
	inventory_set_slot(windowc_get_latest(&wa), 81, (struct item_data) {.id = 1, .count = 9});
	inventory_set_slot(windowc_get_latest(&wb), 81, (struct item_data) {.id = 3, .count = 7});
	struct capture ca = {0}, cb = {0};
	struct container_input split = {.split = true};
	a.menu.selected = b.menu.selected = 54; /* UI card 15: live cell 0 = wire 81 */
	container_compact_step(&a, &wa, 11, &split, .016F, capture_send, &ca);
	assert(windowc_get_latest(&wa)->picked_item.count == 5);
	assert(!inventory_get_picked_item(windowc_get_latest(&wb), NULL));
	container_compact_step(&b, &wb, 12, &split, .016F, capture_send, &cb);
	assert(windowc_get_latest(&wb)->picked_item.count == 4);
	assert(windowc_get_latest(&wa)->picked_item.id == 1);
	assert(windowc_get_latest(&wb)->picked_item.id == 3);
	assert(ca.last.payload.window_click.window == 11);
	assert(cb.last.payload.window_click.window == 12);
	struct container_compact b_before = b;
	/* Next always means the next labelled view, even over the hotbar. */
	struct container_input page = {.page = true, .pointer_valid = true,
		.pointer_x = 168, .pointer_y = 164};
	container_compact_step(&a, &wa, 11, &page, .016F, capture_send, &ca);
	assert(a.view == 1 && a.slots[0].slot == 27); /* UI card 15: Chest 2 is view 1 */
	assert(memcmp(&b, &b_before, sizeof(b)) == 0);
	assert(ca.clicks == 1 && cb.clicks == 1);
	assert(windowc_get_latest(&wa)->picked_item.count == 5);
	/* Full-framebuffer lower-half pointer coordinates must be translated first. */
	struct container_input outside = {.pointer_valid = true, .pointer_x = 48, .pointer_y = 320};
	container_compact_step(&a, &wa, 11, &outside, .016F, capture_send, &ca);
	assert(!a.menu.pointer_available);
	struct container_input close = {.close = true, .page = true, .pick = true};
	assert(!container_compact_step(&a, &wa, 11, &close, .016F, capture_send, &ca));
	assert(ca.closes == 0 && ca.clicks == 1 && cb.closes == 0);
	windowc_action_apply_result(&wa, ca.last.payload.window_click.action_id, true);
	struct container_input idle = {0};
	assert(!container_compact_step(&a, &wa, 11, &idle, .016F, capture_send, &ca));
	assert(ca.clicks == 2 && ca.last.payload.window_click.window == 11);
	windowc_action_apply_result(&wa, ca.last.payload.window_click.action_id, true);
	assert(container_compact_step(&a, &wa, 11, &idle, .016F, capture_send, &ca));
	assert(ca.closes == 1 && cb.closes == 0 && !ca.drops);
	windowc_destroy(&wa); windowc_destroy(&wb);
	puts("PASS two view owners: independent pages/focus/cursors, explicit window transport, Back priority");
}

static void test_owned_controller_menus(void) {
	const enum input_category families[] = {INPUT_CAT_NUNCHUK,
		INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
	for(size_t k = 0; k < sizeof(families) / sizeof(families[0]); k++) {
		struct input_player_frame frame = {.connected = true, .category = families[k]};
		struct container_input input;
		frame.pressed[IB_GUI_SPLIT] = frame.pressed[IB_GUI_CLICK_ALT] = true;
		container_menu_read_player(&input, &frame, 0, 0, 640, 240);
		assert(input.split && !input.close && !input.quick_move);
		frame.pressed[IB_GUI_SPLIT] = frame.pressed[IB_GUI_CLICK_ALT] = false;
		frame.pressed[IB_GUI_QUICK_MOVE] = true;
		container_menu_read_player(&input, &frame, 0, 0, 640, 240);
		assert(input.quick_move && !input.close && !input.split);
		frame.pressed[IB_INVENTORY] = true;
		container_menu_read_player(&input, &frame, 0, 0, 640, 240);
		assert(input.close && input.quick_move && !input.split);
	}
	struct input_owner owners[2] = {0};
	assert(input_owner_bind(owners, 2, 0, (struct input_device){INPUT_DEVICE_WPAD, 0}));
	assert(input_owner_bind(owners, 2, 1, (struct input_device){INPUT_DEVICE_GAMECUBE, 0}));
	struct input_player_frame remote = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	struct input_player_frame pad = {.connected = true, .category = INPUT_CAT_GAMECUBE};
	remote.glyphs[IB_GUI_QUICK_MOVE] = 8; remote.glyphs[IB_GUI_SPLIT] = 1;
	pad.glyphs[IB_GUI_QUICK_MOVE] = 34; pad.glyphs[IB_GUI_SPLIT] = 33;
	remote.glyphs[IB_INVENTORY] = 2; pad.glyphs[IB_INVENTORY] = 35;
	input_owner_latch(&owners[0], &remote); input_owner_latch(&owners[1], &pad);
	struct container_glyphs ga, gb;
	container_compact_player_glyphs(&ga, &owners[0].frame);
	container_compact_player_glyphs(&gb, &owners[1].frame);
	assert(ga.symbols[CONTAINER_PROMPT_QUICK] == 8 && gb.symbols[CONTAINER_PROMPT_QUICK] == 34);
	assert(ga.symbols[CONTAINER_PROMPT_SPLIT] == 1 && gb.symbols[CONTAINER_PROMPT_SPLIT] == 33);
	assert(ga.symbols[CONTAINER_PROMPT_BACK] == 2 && gb.symbols[CONTAINER_PROMPT_BACK] == 35);
	struct container_compact a, b;
	struct window_container wa, wb;
	assert(windowc_create(&wa, WINDOW_TYPE_CHEST, 90));
	assert(windowc_create(&wb, WINDOW_TYPE_CHEST, 90));
	assert(container_compact_open(&a, wa.type, wa.slot_count, 0, 640, 240));
	assert(container_compact_open(&b, wb.type, wb.slot_count, 0, 640, 240));
	inventory_set_slot(windowc_get_latest(&wa), 0, (struct item_data){.id = 1, .count = 9});
	inventory_set_slot(windowc_get_latest(&wb), 0, (struct item_data){.id = 3, .count = 7});
	/* UI card 15: the chest opens on the held (live) hotbar cell now; the
	 * fixture's stacks are in storage cell 0 = wire 0 */
	a.menu.selected = b.menu.selected = 0;
	struct capture ca = {0}, cb = {0};
	struct container_input ia, ib;
	remote.down[IB_GUI_SPLIT] = true;
	pad.down[IB_GUI_QUICK_MOVE] = true;
	input_owner_latch(&owners[0], &remote); input_owner_latch(&owners[1], &pad);
	container_menu_read_player(&ia, &owners[0].frame, 0, 0, 640, 240);
	container_menu_read_player(&ib, &owners[1].frame, 0, 240, 640, 240);
	assert(ia.split && !ia.quick_move && ib.quick_move && !ib.close && !ib.split);
	container_compact_step(&a, &wa, 11, &ia, .016F, capture_send, &ca);
	container_compact_step(&b, &wb, 12, &ib, .016F, capture_send, &cb);
	assert(windowc_get_latest(&wa)->picked_item.count == 5);
	assert(!inventory_get_picked_item(windowc_get_latest(&wb), NULL));
	assert(ca.last.type == SRPC_WINDOW_CLICK && ca.last.payload.window_click.window == 11);
	assert(cb.last.type == SRPC_WINDOW_CLICK && cb.last.payload.window_click.window == 12);
	assert(cb.last.payload.window_click.quick_move && cb.last.payload.window_click.slot == 0);
	struct container_compact before_b = b;
	remote.down[IB_GUI_SPLIT] = false; remote.down[IB_GUI_PAGE] = true;
	input_owner_latch(&owners[0], &remote);
	container_menu_read_player(&ia, &owners[0].frame, 0, 0, 640, 240);
	container_compact_step(&a, &wa, 11, &ia, .016F, capture_send, &ca);
	assert(a.view == 1 && !memcmp(&b, &before_b, sizeof(b))); /* card 15: Chest 2 = view 1 */
	assert(windowc_get_latest(&wa)->picked_item.count == 5);
	remote.connected = false;
	remote.down[IB_GUI_DROP] = remote.down[IB_GUI_CLICK_ALT] = true;
	input_owner_latch(&owners[0], &remote);
	container_compact_player_glyphs(&ga, &owners[0].frame);
	assert(ga.symbols[CONTAINER_PROMPT_QUICK] == 8
		&& ga.symbols[CONTAINER_PROMPT_SPLIT] == 1);
	container_menu_read_player(&ia, &owners[0].frame, 0, 0, 640, 240);
	assert(!container_compact_step(&a, &wa, 11, &ia, .016F, capture_send, &ca));
	remote.connected = true;
	input_owner_latch(&owners[0], &remote);
	container_menu_read_player(&ia, &owners[0].frame, 0, 0, 640, 240);
	assert(!container_compact_step(&a, &wa, 11, &ia, .016F, capture_send, &ca));
	assert(!ca.drops && !ca.closes && windowc_get_latest(&wa)->picked_item.count == 5);
	/* IR spans either viewport; a mouse cannot address the other half. */
	remote.pointer_valid = remote.pointer_normalized = true;
	remote.pointer_x = .25F; remote.pointer_y = .75F;
	input_owner_latch(&owners[0], &remote);
	container_menu_read_player(&ia, &owners[0].frame, 0, 240, 640, 240);
	assert(ia.pointer_valid && ia.pointer_x == 160 && ia.pointer_y == 180);
	remote.pointer_normalized = false; remote.pointer_x = 160; remote.pointer_y = 420;
	input_owner_latch(&owners[0], &remote);
	container_menu_read_player(&ia, &owners[0].frame, 0, 0, 640, 240);
	assert(!ia.pointer_valid);
	container_menu_read_player(&ia, NULL, 0, 0, 640, 240);
	assert(!ia.pick && !ia.drop && !ia.close && !ia.pointer_valid);
	container_compact_player_glyphs(&ga, NULL);
	for(int k = 0; k < CONTAINER_PROMPT_COUNT; k++) assert(ga.symbols[k] == -1);
	windowc_destroy(&wa); windowc_destroy(&wb);
	puts("PASS owned menus: Wii split + GC Quick Move route separately; tabs, carried stack and reconnect isolated");
}

static void test_safe_back_and_sections(void) {
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_CHEST, 90));
	struct container_slot slots[90];
	for(size_t k = 0; k < 90; k++) slots[k] = (struct container_slot){0, 0, k, 0};
	struct container_menu menu = {.selected = 12};
	struct container_input next = {.page = true}, prev = {.previous = true};
	assert(container_menu_section_step(&menu, slots, 90, 54, &next) && menu.selected == 54);
	menu.selected = 65;
	assert(container_menu_section_step(&menu, slots, 90, 54, &next) && menu.selected == 81);
	menu.selected = 88;
	assert(container_menu_section_step(&menu, slots, 90, 54, &next) && menu.selected == 12);
	assert(container_menu_section_step(&menu, slots, 90, 54, &prev) && menu.selected == 88);
	assert(container_menu_section_step(&menu, slots, 90, 54, &prev) && menu.selected == 65);
	struct inventory* inv = windowc_get_latest(&wc);
	/* Close wins over a simultaneous Quick Move and waits for an already-sent
	 * transfer to be acknowledged before closing. It must not issue a second
	 * transfer while the close request is pending. */
	inv->items[65] = (struct item_data){.id = 1, .count = 9};
	struct capture calls = {0};
	struct container_input quick = {.quick_move = true};
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &quick, .016F,
		capture_send, &calls));
	assert(calls.clicks == 1 && calls.last.payload.window_click.quick_move
		&& wc.quick_pending && !calls.closes);
	uint16_t quick_action = calls.last.payload.window_click.action_id;
	struct container_input close_quick = {.close = true, .quick_move = true};
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &close_quick,
		.016F, capture_send, &calls));
	assert(menu.close_requested && calls.clicks == 1 && !calls.closes);
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &close_quick,
		.016F, capture_send, &calls));
	assert(calls.clicks == 1 && !calls.closes);
	windowc_action_apply_result(&wc, quick_action, true);
	struct container_input idle = {0};
	assert(container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F,
		capture_send, &calls));
	assert(calls.clicks == 1 && calls.closes == 1 && !calls.drops);

	menu = (struct container_menu){.selected = 65};
	calls = (struct capture){0};
	inv = windowc_get_latest(&wc);
	inventory_clear(inv);
	for(size_t k = 54; k < 90; k++) inv->items[k] = (struct item_data){.id = 3, .count = 64};
	inv->items[54] = (struct item_data){.id = 1, .count = 60};
	inv->picked_item = (struct item_data){.id = 1, .count = 9};
	struct container_input back = {.close = true, .drop = true, .pick = true,
		.quick_move = true};
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &back, .016F, capture_send, &calls));
	assert(menu.return_blocked && !calls.clicks && !calls.closes && !calls.drops);
	assert(inv->items[54].count == 60 && inv->picked_item.count == 9);
	inv->items[89] = (struct item_data){0};
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &back, .016F, capture_send, &calls));
	assert(calls.clicks == 1 && calls.last.payload.window_click.slot == 54
		&& !calls.last.payload.window_click.quick_move && !calls.drops);
	for(int i = 0; i < 5; i++)
		assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F, capture_send, &calls));
	assert(calls.clicks == 1 && !calls.closes);
	windowc_action_apply_result(&wc, calls.last.payload.window_click.action_id, true);
	assert(!container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F, capture_send, &calls));
	assert(calls.clicks == 2 && calls.last.payload.window_click.slot == 89
		&& !calls.last.payload.window_click.quick_move);
	windowc_action_apply_result(&wc, calls.last.payload.window_click.action_id, true);
	assert(container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F, capture_send, &calls));
	assert(calls.closes == 1 && !calls.drops);
	inv = windowc_get_latest(&wc);
	assert(inv->items[54].count == 64 && inv->items[89].count == 5 && !inv->picked_item.id);
	inv->picked_item = (struct item_data){.id = 1, .count = 2};
	container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &back, .016F, capture_send, &calls);
	windowc_action_apply_result(&wc, calls.last.payload.window_click.action_id, false);
	container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F, capture_send, &calls);
	assert(!menu.close_requested && menu.send_failed && calls.closes == 1);
	assert(windowc_get_latest(&wc)->picked_item.count == 2);
	container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &back, .016F, capture_send, &calls);
	struct container_input lost = {.suspended = true};
	container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &lost, .016F, capture_send, &calls);
	assert(menu.suspended && !menu.close_requested && calls.closes == 1 && !calls.drops);
	windowc_action_apply_result(&wc, calls.last.payload.window_click.action_id, true);
	container_menu_step(&menu, slots, 90, 0, 0, &wc, 3, &idle, .016F, capture_send, &calls);
	assert(calls.closes == 1);
	windowc_destroy(&wc);
	puts("PASS safe Back: Close beats Quick, waits pending ACK, capacity preflight, acknowledged returns, rejection/disconnect, section focus memory");
}

/* critique-1028 (betamc.org: inventory stuck, Close dead). Ordered capture so
 * the owed Packet106 ack is proven to precede the Packet101 close. */
struct ordered_capture { struct server_rpc rpc[8]; unsigned count; bool fail_ack; };
static bool ordered_send(void* user, struct server_rpc* rpc) {
	struct ordered_capture* out = user;
	if(out->fail_ack && rpc->type == SRPC_WINDOW_TRANSACTION) return false;
	assert(out->count < 8);
	out->rpc[out->count++] = *rpc;
	return true;
}

static void close_test_window(struct window_container* wc, enum window_type type,
	size_t count, struct container_slot* slots) {
	assert(windowc_create(wc, type, count));
	for(size_t k = 0; k < count; k++) slots[k] = (struct container_slot){0, 0, k, 0};
}

static void test_close_never_waits(void) {
	bool was_remote = gstate.remote_session;
	struct window_container wc;
	struct container_slot slots[63];
	struct container_input pick = {.pick = true}, close = {.close = true}, idle = {0};
	char label[128];

	/* Local authority (review M1): the acknowledged close is unchanged -- a
	 * pending correction still holds Close and no packet is sent. */
	gstate.remote_session = false;
	close_test_window(&wc, WINDOW_TYPE_INVENTORY, 45, slots);
	wc.correction_pending = true;
	struct container_menu menu = {.selected = 36};
	struct ordered_capture out = {0};
	assert(!container_menu_step(&menu, slots, 45, 0, 0, &wc, WINDOWC_INVENTORY, &close,
		.016F, ordered_send, &out));
	assert(!out.count && menu.close_requested);
	windowc_destroy(&wc);

	gstate.remote_session = true;
	/* A sent click the server never answered (NetServerHandler.java:499 drops
	 * it silently), plus a rejection still owing its correction and ack. */
	close_test_window(&wc, WINDOW_TYPE_INVENTORY, 45, slots);
	windowc_get_latest(&wc)->items[36] = (struct item_data){.id = 1, .count = 9};
	uint16_t action;
	assert(windowc_new_action(&wc, &action, false, 36));
	windowc_get_latest(&wc)->revision.sent = true;
	assert(windowc_get_latest(&wc)->picked_item.count == 9); /* predicted pickup */
	wc.correction_pending = wc.transaction_reply_pending = true;
	wc.transaction_reply_action = 7;

	/* Clicks are refused while the correction is owed: a wait, not a send failure. */
	menu = (struct container_menu){.selected = 36};
	assert(!container_menu_step(&menu, slots, 45, 0, 0, &wc, WINDOWC_INVENTORY, &pick,
		.016F, ordered_send, &out));
	container_menu_label(&menu, &wc, 36, label, sizeof label);
	assert(!out.count && menu.send_failed && menu.server_wait);
	assert(!strcmp(label, "Waiting for server..."));

	/* An ack that cannot be queued blocks the close honestly (never dropped). */
	out.fail_ack = true;
	assert(!container_menu_step(&menu, slots, 45, 0, 0, &wc, WINDOWC_INVENTORY, &close,
		.016F, ordered_send, &out));
	assert(!out.count && menu.send_failed && wc.transaction_reply_pending);
	container_menu_label(&menu, &wc, 36, label, sizeof label);
	assert(!strcmp(label, "Action not sent. Try again."));

	/* One Close press: ack first, then Packet101, on the same step. */
	out = (struct ordered_capture){0};
	assert(container_menu_step(&menu, slots, 45, 0, 0, &wc, WINDOWC_INVENTORY, &close,
		.016F, ordered_send, &out));
	assert(out.count == 2);
	assert(out.rpc[0].type == SRPC_WINDOW_TRANSACTION
		&& out.rpc[0].payload.window_transaction.window == WINDOWC_INVENTORY
		&& out.rpc[0].payload.window_transaction.action_id == 7
		&& out.rpc[0].payload.window_transaction.accepted);
	assert(out.rpc[1].type == SRPC_WINDOW_CLOSE
		&& out.rpc[1].payload.window_close.window == WINDOWC_INVENTORY);
	assert(!menu.close_requested && !menu.send_failed && !wc.transaction_reply_pending);
	/* Review H2: Beta's client keeps the click and clears its cursor on close
	 * (EntityClientPlayerMP.java:134); the server drops the held stack with no
	 * cursor packet (server Container.java:185-190). */
	assert(!windowc_actions_pending(&wc));
	assert(!windowc_get_latest(&wc)->picked_item.id && !windowc_get_latest(&wc)->items[36].id);
	/* A late accept of that click changes nothing (no slot update follows an
	 * accept, NetServerHandler.java:502-506); the stack never comes back. */
	windowc_action_apply_result(&wc, action, true);
	assert(!windowc_get_latest(&wc)->picked_item.id && !windowc_get_latest(&wc)->items[36].id);
	windowc_destroy(&wc);

	/* A rejection arriving after Close was pressed cannot cancel it. */
	close_test_window(&wc, WINDOW_TYPE_CHEST, 63, slots);
	windowc_get_latest(&wc)->picked_item = (struct item_data){.id = 1, .count = 3};
	menu = (struct container_menu){.selected = 0};
	out = (struct ordered_capture){0};
	assert(!container_menu_step(&menu, slots, 63, 0, 0, &wc, 3, &close,
		.016F, ordered_send, &out));
	assert(out.count == 1 && out.rpc[0].type == SRPC_WINDOW_CLICK && menu.close_requested);
	/* ...while its own return click is merely in flight, it still waits. */
	assert(!container_menu_step(&menu, slots, 63, 0, 0, &wc, 3, &idle,
		.016F, ordered_send, &out));
	assert(out.count == 1);
	windowc_action_apply_result(&wc, out.rpc[0].payload.window_click.action_id, false);
	assert(container_menu_step(&menu, slots, 63, 0, 0, &wc, 3, &idle,
		.016F, ordered_send, &out));
	assert(out.count == 2 && out.rpc[1].type == SRPC_WINDOW_CLOSE && !menu.send_failed);
	assert(!windowc_get_latest(&wc)->picked_item.id);
	windowc_destroy(&wc);

	/* Review H1: the ~5 s no-progress deadline COMMITS an unanswered click as
	 * Beta's client holds it; it holds while an ack is owed, restarts on any
	 * reply, and never guesses past a pending correction. */
	for(int late_accept = 0; late_accept < 2; late_accept++) {
		close_test_window(&wc, WINDOW_TYPE_INVENTORY, 45, slots);
		windowc_get_latest(&wc)->items[36] = (struct item_data){.id = 1, .count = 9};
		assert(windowc_new_action(&wc, &action, false, 36));
		windowc_get_latest(&wc)->revision.sent = true;
		ptime_t t0 = time_get();
		assert(!windowc_expire_unanswered(&wc, t0)); /* arms */
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t0, WINDOWC_REPLY_TIMEOUT_MS - 1)));
		wc.transaction_reply_pending = true;
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t0, WINDOWC_REPLY_TIMEOUT_MS * 3)));
		wc.transaction_reply_pending = false;
		ptime_t t1 = time_add_ms(t0, WINDOWC_REPLY_TIMEOUT_MS * 3);
		assert(!windowc_expire_unanswered(&wc, t1)); /* re-arms after the held ack */
		windowc_action_apply_result(&wc, 999, true); /* unknown id: still progress */
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t1, WINDOWC_REPLY_TIMEOUT_MS)));
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t1, WINDOWC_REPLY_TIMEOUT_MS * 2 - 1)));
		assert(windowc_expire_unanswered(&wc, time_add_ms(t1, WINDOWC_REPLY_TIMEOUT_MS * 2)));
		struct inventory* inv = windowc_get_latest(&wc);
		assert(!windowc_actions_pending(&wc) && !wc.quick_pending);
		assert(inv->picked_item.count == 9 && !inv->items[36].id); /* kept, not rolled back */
		uint32_t serial = wc.rejection_serial;
		windowc_action_apply_result(&wc, action, late_accept);
		inv = windowc_get_latest(&wc);
		if(late_accept) {
			/* Late accept: no slot update follows; the committed state stands. */
			assert(wc.rejection_serial == serial);
			assert(inv->picked_item.count == 9 && !inv->items[36].id);
		} else {
			/* Late reject: recorded, and the server's Packet104 + Packet103(-1,-1)
			 * replace the state (EntityPlayerMP.java:322-325). */
			assert(wc.rejection_serial == serial + 1);
			wc.correction_pending = true;
			windowc_slot_change(&wc, 36, (struct item_data){.id = 1, .count = 9});
			windowc_slot_change(&wc, SPECIAL_SLOT_PICKED_ITEM, (struct item_data){0});
			inv = windowc_get_latest(&wc);
			assert(inv->items[36].count == 9 && !inv->picked_item.id);
		}
		windowc_destroy(&wc);
	}
	close_test_window(&wc, WINDOW_TYPE_INVENTORY, 45, slots);
	wc.correction_pending = true;
	ptime_t t2 = time_get();
	for(int k = 0; k < 4; k++)
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t2, WINDOWC_REPLY_TIMEOUT_MS * 3 * k)));
	assert(wc.correction_pending); /* clicks stay blocked until the 0x67 lands */
	windowc_destroy(&wc);
	gstate.remote_session = was_remote;
	puts("PASS close never waits (remote): ack precedes Packet101 on one press, cursor cleared, "
		"rejection cannot cancel, local close unchanged, 5 s deadline commits, late accept/reject");
}

static void test_session_replies(void) {
	struct client_session players[2] = {0};
	struct capture requests[2] = {0};
	for(unsigned p = 0; p < 2; p++) {
		const uint8_t ids[] = {0, 17, 18};
		const enum window_type types[] = {WINDOW_TYPE_INVENTORY, WINDOW_TYPE_CHEST, WINDOW_TYPE_FURNACE};
		const size_t sizes[] = {45, 90, 39};
		for(unsigned k = 0; k < 3; k++) {
			players[p].windows[ids[k]] = malloc(sizeof(struct window_container));
			assert(players[p].windows[ids[k]]);
			assert(windowc_create(players[p].windows[ids[k]], types[k], sizes[k]));
		}
		players[p].visible_window = 17;
		players[p].camera.x = 10 + p;
		assert(container_compact_open(&players[p].container, WINDOW_TYPE_CHEST, 90, 0, 640, 240));
		players[p].container.menu.selected = 0; /* UI card 15: opens on the live cell; storage cell 0 = wire 0 */
		struct client_rpc item = {.type = CRPC_INVENTORY_SLOT,
			.payload.inventory_slot = {.window = 17, .slot = 0,
				.item = {.id = p ? 3 : 1, .count = p ? 7 : 9}}};
		assert(client_session_window_reply(&players[p], &item));
		struct container_input quick = {.quick_move = true};
		container_compact_step(&players[p].container, players[p].windows[17], 17,
			&quick, .016F, capture_send, &requests[p]);
		assert(players[p].windows[17]->quick_pending);
	}
	/* Equal window/action ids are normal across players. Only the intended
	 * owner may consume the reply or clear its pending transaction. */
	assert(requests[0].last.payload.window_click.action_id == requests[1].last.payload.window_click.action_id);
	assert(requests[0].last.payload.window_click.expected.count == 9);
	assert(requests[1].last.payload.window_click.expected.count == 7);
	struct client_rpc ack = {.type = CRPC_WINDOW_TRANSACTION,
		.payload.window_transaction = {.window = 17, .accepted = true,
			.action_id = requests[0].last.payload.window_click.action_id}};
	assert(client_session_window_reply(&players[0], &ack));
	assert(!players[0].windows[17]->quick_pending && players[1].windows[17]->quick_pending);
	ack.payload.window_transaction.accepted = false;
	assert(client_session_window_reply(&players[1], &ack));
	assert(!players[1].windows[17]->quick_pending);
	struct client_rpc item = {.type = CRPC_INVENTORY_SLOT,
		.payload.inventory_slot = {.window = 17, .slot = 81, .item = {.id = 4, .count = 23}}};
	assert(client_session_window_reply(&players[1], &item));
	assert(windowc_get_latest(players[1].windows[0])->items[36].count == 23);
	assert(!windowc_get_latest(players[0].windows[0])->items[36].id);
	item.payload.inventory_slot.slot = SPECIAL_SLOT_PICKED_ITEM;
	assert(client_session_window_reply(&players[1], &item));
	assert(windowc_get_latest(players[1].windows[17])->picked_item.count == 23);
	assert(!windowc_get_latest(players[0].windows[17])->picked_item.id);
	assert(!windowc_get_latest(players[1].windows[0])->picked_item.id);
	item.payload.inventory_slot.slot = 254; /* malformed non-cursor slot */
	assert(client_session_window_reply(&players[1], &item));
	struct client_rpc progress = {.type = CRPC_WINDOW_PROGRESS,
		.payload.window_progress = {.window = 18, .cook_time = 77, .burn_time = 88,
			.current_item_burn_time = 99}};
	assert(client_session_window_reply(&players[1], &progress));
	assert(players[1].windows[18]->furnace_cook_time == 77);
	assert(players[0].windows[18]->furnace_cook_time == 0);
	struct client_rpc batch = {.type = CRPC_WINDOW_ITEMS,
		.payload.window_items = {.window = 18, .count = UINT16_MAX}};
	batch.payload.window_items.items[30] = (struct item_data){.id = 1, .count = 12};
	assert(client_session_window_reply(&players[0], &batch));
	assert(windowc_get_latest(players[0].windows[0])->items[36].count == 12);
	assert(windowc_get_latest(players[1].windows[0])->items[36].count == 23);
	struct client_rpc hotbar = {.type = CRPC_PLAYER_HOTBAR_SLOT, .payload.player_hotbar_slot.slot = 8};
	assert(client_session_window_reply(&players[1], &hotbar));
	assert(windowc_get_latest(players[1].windows[0])->hotbar_slot == 8);
	assert(windowc_get_latest(players[0].windows[0])->hotbar_slot == 0);
	hotbar.payload.player_hotbar_slot.slot = 255;
	assert(client_session_window_reply(&players[1], &hotbar));
	assert(windowc_get_latest(players[1].windows[0])->hotbar_slot == 8);
	struct client_rpc world = {.type = CRPC_WORLD_RESET};
	assert(!client_session_window_reply(&players[1], &world));
	client_session_clear_windows(&players[0]);
	client_session_clear_windows(&players[0]);
	for(unsigned k = 0; k < 256; k++) assert(!players[0].windows[k]);
	assert(players[0].visible_window == -1 && players[0].camera.x == 10);
	assert(players[1].visible_window == 17 && players[1].container.active);
	assert(windowc_get_latest(players[1].windows[17])->picked_item.count == 23);
	client_session_clear_windows(&players[1]);
	puts("PASS player sessions: equal window/action ids, inventory mirrors, replies and teardown stay with their owner");
}

static void test_compact_screen_adapter(void) {
	/* The regular screen chooses compact only for a short viewport. */
	screen_set(&screen_inventory);
	screen_inventory.reset(&screen_inventory, 640, 240);
	px = py = -1;
	press(&screen_inventory, "F");
	press(&screen_inventory, " ");
	struct capture c = drain();
	/* UI card 13 (lead OK 2026-11-20; DESIGN-LOCK -/+ = Tab): Next steps the
	 * recipe tab, never the slot focus: A clicks the held hotbar slot (36). */
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 36);
	windowc_discard_pending_actions(gstate.players[0].windows[WINDOWC_INVENTORY]);
	screen_set(&screen_inventory); /* restore normal 640x480 */
	press(&screen_inventory, "F");
	press(&screen_inventory, " ");
	c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == 36);
	windowc_discard_pending_actions(gstate.players[0].windows[WINDOWC_INVENTORY]);
	puts("PASS viewport adapter: compact and full both open the station on the held hotbar slot");
}

static bool enqueue_click(void* user, struct server_rpc* rpc) {
	(void)user;
	return svin_rpc_send(rpc);
}

static void test_unsent_revision(void) {
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_WORKBENCH, 46));
	struct container_menu menu = {0};
	const struct container_slot slot = {160,44,10,0};
	struct container_input pick = {.pick = true};
	windowc_slot_change(&wc, 10, (struct item_data){.id=1,.count=9});
	struct window_container* saved = gstate.players[0].windows[1];
	gstate.players[0].windows[1] = &wc;
	/* Retain the actual initial base 0. A whole uint16 range of failed
	 * enqueues must not consume action 1 or alias that base on the next ACK. */
	assert(windowc_get_latest(&wc)->revision.action_id == 0);
	struct server_rpc filler = {.type=SRPC_WINDOW_CLICK};
	unsigned queued = 0;
	while(svin_rpc_send(&filler)) assert(++queued < 4096);
	for(unsigned i = 0; i < 65535; i++) {
		container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
		assert(menu.send_failed);
		assert(windowc_get_latest(&wc)->items[10].count == 9);
		assert(!windowc_get_latest(&wc)->picked_item.id);
		assert(wc.next_action_id == 1 && windowc_revision_count(&wc) == 1);
		assert(windowc_get_latest(&wc)->revision.action_id == 0);
	}
	(void)drain();
	while(svin_pending_count()) { svin_rpc_flush_pending(); (void)drain(); }
	/* Send A through the real transport, then fail B against its full queue. */
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	uint16_t a = windowc_get_latest(&wc)->revision.action_id;
	assert(a == 1 && windowc_revision_count(&wc) == 2);
	assert(windowc_get_latest(&wc)->revision.sent);
	windowc_cancel_unsent(&wc, a);
	assert(wc.next_action_id == 2 && windowc_revision_count(&wc) == 2);
	struct capture sent = drain();
	assert(sent.clicks == 1 && sent.last.payload.window_click.action_id == a);
	queued = 0;
	while(svin_rpc_send(&filler)) assert(++queued < 4096);
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	assert(menu.send_failed && windowc_revision_count(&wc) == 2);
	assert(windowc_get_latest(&wc)->revision.action_id == a && wc.next_action_id == 2);
	struct client_rpc ack = {.type=CRPC_WINDOW_TRANSACTION,
		.payload.window_transaction={.window=1,.action_id=a,.accepted=true}};
	clin_rpc_send(&ack); clin_update_drain();
	assert(!windowc_actions_pending(&wc) && wc.next_action_id == 2);
	assert(!windowc_get_latest(&wc)->items[10].id && windowc_get_latest(&wc)->picked_item.count == 9);
	(void)drain();
	while(svin_pending_count()) { svin_rpc_flush_pending(); (void)drain(); }
	/* Rejection/resync in THIS history cannot reclaim either sent ID. */
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	sent = drain();
	assert(sent.clicks == 1 && sent.last.payload.window_click.action_id == 2);
	ack.payload.window_transaction.action_id = 2;
	ack.payload.window_transaction.accepted = false;
	clin_rpc_send(&ack); clin_update_drain();
	assert(wc.correction_pending && wc.next_action_id == 3);
	uint16_t blocked;
	assert(!windowc_new_action(&wc, &blocked, false, 10));
	sent = drain();
	assert(sent.last.type == SRPC_WINDOW_TRANSACTION);
	assert(sent.last.payload.window_transaction.action_id == 2);
	struct client_rpc resync = {.type=CRPC_WINDOW_ITEMS,
		.payload.window_items={.window=1,.count=46}};
	clin_rpc_send(&resync);
	struct client_rpc cursor = {.type=CRPC_INVENTORY_SLOT,
		.payload.inventory_slot={.window=1,.slot=SPECIAL_SLOT_PICKED_ITEM,
			.item={.id=1,.count=9}}};
	clin_rpc_send(&cursor); clin_update_drain();
	assert(!wc.correction_pending && !wc.transaction_reply_pending && wc.next_action_id == 3);
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	sent = drain();
	assert(sent.clicks == 1 && sent.last.payload.window_click.action_id == 3);
	ack.payload.window_transaction.action_id = 3;
	ack.payload.window_transaction.accepted = true;
	clin_rpc_send(&ack); clin_update_drain();
	assert(!windowc_actions_pending(&wc) && wc.next_action_id == 4);
	/* The wrap predecessor is really enqueued, observed and ACKed too. */
	wc.next_action_id = UINT16_MAX;
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	sent = drain();
	assert(sent.clicks == 1 && sent.last.payload.window_click.action_id == UINT16_MAX);
	uint16_t unsent;
	assert(windowc_new_action(&wc, &unsent, false, 10) && unsent == 0);
	windowc_cancel_unsent(&wc, UINT16_MAX); // non-LIFO cannot reclaim sent predecessor
	assert(windowc_get_latest(&wc)->revision.action_id == 0);
	windowc_cancel_unsent(&wc, unsent);
	assert(wc.next_action_id == 0 && windowc_get_latest(&wc)->revision.action_id == UINT16_MAX);
	ack.payload.window_transaction.action_id = UINT16_MAX;
	clin_rpc_send(&ack); clin_update_drain();
	assert(!windowc_actions_pending(&wc) && wc.next_action_id == 0);
	container_menu_step(&menu, &slot, 1, 0, 0, &wc, 1, &pick, .016F, enqueue_click, NULL);
	sent = drain();
	assert(sent.clicks == 1 && sent.last.payload.window_click.action_id == 0);
	ack.payload.window_transaction.action_id = 0;
	clin_rpc_send(&ack); clin_update_drain();
	assert(!windowc_actions_pending(&wc) && wc.next_action_id == 1);
	queued = 0;
	while(svin_rpc_send(&filler)) assert(++queued < 4096);
	windowc_slot_change(&wc, SPECIAL_SLOT_PICKED_ITEM, (struct item_data){0});
	windowc_slot_change(&wc, 0, (struct item_data){.id=358,.count=1});
	for(size_t i = 1; i <= 9; i++) windowc_slot_change(&wc, i,
		(struct item_data){.id=i == 5 ? 345 : 339,.count=1});
	const struct container_slot output = {160,44,0,0};
	for(unsigned quick = 0; quick < 2; quick++) {
		for(unsigned wrap = 0; wrap < 2; wrap++) {
			wc.map_counter = wrap ? UINT16_MAX : 0;
			struct container_input craft = {.pick=true,.quick_move=quick};
			container_menu_step(&menu, &output, 1, 0, 0, &wc, 1, &craft, .016F, enqueue_click, NULL);
			assert(menu.send_failed && !windowc_actions_pending(&wc) && !wc.quick_pending);
			assert(wc.map_counter == (wrap ? UINT16_MAX : 0));
			assert(windowc_get_latest(&wc)->items[5].count == 1);
			assert(!windowc_get_latest(&wc)->picked_item.id);
		}
	}
	(void)drain();
	while(svin_pending_count()) { svin_rpc_flush_pending(); (void)drain(); }
	gstate.players[0].windows[1] = saved;
	windowc_destroy(&wc);
	puts("PASS base 0 + 65535 cancellations; real send/ACK/wrap/rejection/resync; enqueue A, saturated B, ACK A preserves A; unsent normal/quick map craft restores counter including wrap");
}

/* REL-11-seam: accept_serial counts accepted replies only; rejections, unknown
 * accepted ids and pending-action discards (position corrections) leave it. */
static void test_accept_serial(void) {
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_CHEST, 63));
	assert(wc.accept_serial == 0);
	uint16_t a, b, c;
	assert(windowc_new_action(&wc, &a, false, 0));
	assert(windowc_new_action(&wc, &b, false, 0));
	windowc_action_apply_result(&wc, a, true);
	assert(wc.accept_serial == 1 && wc.rejection_serial == 0);
	windowc_action_apply_result(&wc, 0x7ff0, true); /* untracked id: ignored */
	assert(wc.accept_serial == 1);
	windowc_action_apply_result(&wc, b, false);
	assert(wc.accept_serial == 1 && wc.rejection_serial == 1);
	assert(windowc_new_action(&wc, &c, false, 0));
	windowc_discard_pending_actions(&wc); /* correction handoff */
	assert(wc.accept_serial == 1);
	assert(windowc_new_action(&wc, &c, false, 0));
	windowc_action_apply_result(&wc, c, true);
	assert(wc.accept_serial == 2);
	windowc_destroy(&wc);
	puts("PASS accept_serial: bumps on accepted replies only, survives rejection and correction");
}

static void test_failed_send(void) {
	struct window_container* wc = gstate.players[0].windows[WINDOWC_INVENTORY];
	struct inventory* inv = windowc_get_latest(wc);
	inventory_set_slot(inv, 36, (struct item_data) {.id = 1, .count = 9});
	screen_set(&screen_inventory);
	px = py = -1;
	struct server_rpc filler = {.type = SRPC_WINDOW_CLICK};
	unsigned queued = 0;
	while(svin_rpc_send(&filler)) {
		assert(++queued < 4096);
	}
	press(&screen_inventory, " ");
	assert(windowc_revision_count(wc) == 1);
	assert(!inventory_get_picked_item(windowc_get_latest(wc), NULL));
	assert(windowc_get_latest(wc)->items[36].count == 9);
	(void)drain();
	while(svin_pending_count()) { svin_rpc_flush_pending(); (void)drain(); }
	puts("PASS full request queue: rejected click rolls back its client revision");
}

static void test_primary_controller_recovery(void) {
	input_pointer_enable(false); /* Keyboard test; Wii driver coverage is separate. */
	struct entity player = {0};
	gstate.players[0].local_player = &player;
	gstate.paused = false;
	assert(input_player_bind(0, (struct input_device){INPUT_DEVICE_KEYBOARD, 0}));
	memset(keys, 0, sizeof(keys)); input_poll();
	struct screen* original = gstate.players[0].current_screen;
	window = NULL; input_poll();
	screen_controller_recovery();
	assert(gstate.paused && gstate.players[0].current_screen == original);
	struct capture c = drain(); assert(c.pauses == 1);
	screen_controller_recovery();
	c = drain(); assert(!c.pauses && !c.clicks && !c.drops && !c.closes);
	struct container_input in;
	container_menu_read_input(&in, 0, 0, 640, 480);
	assert(in.suspended && !in.close && !in.drop);
	/* The controller comes back. Approved rule: STAY paused -- reconnection
	 * requires neutral input and then a fresh Resume action. The base tree
	 * resumed right here, which is what this assertion now forbids. */
	window = (GLFWwindow*)1; input_poll();
	screen_controller_recovery();
	assert(gstate.paused && gstate.players[0].current_screen == original);
	c = drain(); assert(!c.pauses);
	assert(screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_READY);
	/* Idling at the open gate never resumes on its own. */
	for(unsigned f = 0; f < 8; f++) {
		input_poll(); screen_controller_recovery();
		c = drain(); assert(!c.pauses && !c.clicks && !c.drops && !c.closes);
	}
	assert(gstate.paused);
	/* A fresh deliberate Resume press, and only then. */
	keys[32] = true; input_poll();
	assert(input_player_frame(0)->pressed[IB_GUI_CLICK]);
	screen_controller_recovery();
	assert(!gstate.paused && gstate.players[0].current_screen == original);
	c = drain(); assert(c.pauses == 1);
	/* ...and the menu retained underneath never sees that press. */
	assert(!input_player_frame(0)->pressed[IB_GUI_CLICK]
		   && !input_player_frame(0)->down[IB_GUI_CLICK]);
	container_menu_read_input(&in, 0, 0, 640, 480);
	assert(!in.pick && !in.close && !in.drop);
	keys[32] = false; input_poll();
	assert(screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_NONE);
	input_player_unbind(0);
	gstate.players[0].local_player = NULL;
	screen_controller_recovery();
	puts("PASS primary recovery: pause on loss, STAYS paused through the "
		 "reconnect, resumes only on a fresh press the menu never sees");
}


static void test_manual_grid_owned(void) {
 /* UI card 13 r2 (R-UI13a H1, re-pinned): the Manual Grid is the station's
  * window-box look -- grid + output + all 27 bag slots in one box (no
  * pages), NO hotbar row of its own: the 9 live HUD cells (wire main+27..)
  * are its hotbar row. Wire ids, the two-acknowledged-click cursor return
  * and "never closes the window" are unchanged. */
 struct container_glyphs glyphs;container_compact_active_glyphs(&glyphs);
 for(unsigned grid=2;grid<=3;grid++)for(int height=240;height<=480;height+=240) {
  struct window_container wc;size_t capacity=grid==2?45:46,base=capacity-36;
  assert(windowc_create(&wc,grid==2?WINDOW_TYPE_INVENTORY:WINDOW_TYPE_WORKBENCH,capacity));
  struct manual_grid v;manual_grid_open(&v,&gstate.players[0],grid,640,height);
  assert(v.count==grid*grid+1+27+9&&v.menu.live_count==9&&v.menu.live_first==grid*grid+1+27);
  bool seen[46]={0};for(size_t k=0;k<v.count;k++){assert(v.slots[k].slot<capacity&&!seen[v.slots[k].slot]);seen[v.slots[k].slot]=true;}
  assert(v.slots[0].x==(height==480?(grid==2?224:206):(grid==2?56:44)));
  assert(v.slots[0].y==(height==480?(grid==2?128:110):(grid==2?51:39)));
  assert(v.slots[grid*grid].slot==0&&v.slots[grid*grid].extent==(height==480?36:24));
  for(size_t k=base;k<base+36;k++)assert(seen[k]);
  for(size_t k=0;k<9;k++)assert(v.slots[v.menu.live_first+k].slot==base+27+k);
  if(grid==2)for(int k=5;k<9;k++)assert(!seen[k]);
  struct capture calls={0};struct container_input idle={0};
  if(height==240) {
   /* no pages any more: -/+ change nothing and click nothing */
   v.menu.selected=2;struct container_input page={.page=true};
   assert(!manual_grid_step(&v,&wc,7,&page,&glyphs,.016F,capture_send,&calls));
   assert(v.count==grid*grid+37&&v.menu.selected==2&&!calls.clicks&&!calls.closes);
   struct container_input blank={.pointer_valid=true,.pointer_x=270,.pointer_y=120};
   manual_grid_step(&v,&wc,7,&blank,&glyphs,.016F,capture_send,&calls);
   blank.pointer_x=290;blank.pick=true;
   manual_grid_step(&v,&wc,7,&blank,&glyphs,.016F,capture_send,&calls);
   assert(!calls.clicks&&!calls.closes&&!v.menu.sort_open&&!v.menu.sort_focus);
   page=(struct container_input){.previous=true};
   manual_grid_step(&v,&wc,7,&page,&glyphs,.016F,capture_send,&calls);assert(v.menu.selected==2&&!calls.clicks);
  }
  /* A pointer on screen never clicks the D-pad focus (the pointer rule;
   * was: a stale pointer over the footer let A click the focus). */
  v.menu.focus=(struct gutil_menu_focus){.initialized=true,.pointer_valid=true,.x=560,.y=height==480?350:200};
  struct container_input select={.pick=true,.pointer_valid=true,.pointer_x=560,.pointer_y=height==480?350:200};
  {struct container_input direction=select;direction.pick=false;direction.down=true;
   manual_grid_step(&v,&wc,7,&direction,&glyphs,.016F,capture_send,&calls);}
  manual_grid_step(&v,&wc,7,&select,&glyphs,.016F,capture_send,&calls);
  assert(!calls.clicks&&!calls.closes);
  /* pointer off screen: D-pad focus + A click as before */
  manual_grid_open(&v,&gstate.players[0],grid,640,height);v.menu.selected=grid*grid+1;
  manual_grid_step(&v,&wc,7,&idle,&glyphs,.016F,capture_send,&calls);
  select=(struct container_input){.pick=true};
  manual_grid_step(&v,&wc,7,&select,&glyphs,.016F,capture_send,&calls);
  assert(v.active&&calls.clicks==1&&!calls.closes);windowc_discard_pending_actions(&wc);calls=(struct capture){0};
  /* Return needs two acknowledged clicks; it must never close the window. */
  struct inventory* inv=windowc_get_latest(&wc);inventory_clear(inv);
  for(size_t k=base;k<capacity;k++)inv->items[k]=(struct item_data){.id=3,.count=64};
  inv->items[base]=(struct item_data){.id=1,.count=60};inv->picked_item=(struct item_data){.id=1,.count=9};
  struct container_input back={.close=true,.pick=true,.drop=true};
  assert(!manual_grid_step(&v,&wc,7,&back,&glyphs,.016F,capture_send,&calls));assert(v.active&&v.menu.return_blocked&&!calls.clicks);
  inv->items[capacity-1]=(struct item_data){0};
  assert(!manual_grid_step(&v,&wc,7,&back,&glyphs,.016F,capture_send,&calls));assert(calls.clicks==1&&v.active&&!calls.closes);
  assert(!manual_grid_step(&v,&wc,7,&idle,&glyphs,.016F,capture_send,&calls));assert(calls.clicks==1);
  windowc_action_apply_result(&wc,calls.last.payload.window_click.action_id,true);
  assert(!manual_grid_step(&v,&wc,7,&idle,&glyphs,.016F,capture_send,&calls));assert(calls.clicks==2);
  windowc_action_apply_result(&wc,calls.last.payload.window_click.action_id,true);
  assert(manual_grid_step(&v,&wc,7,&idle,&glyphs,.016F,capture_send,&calls));assert(!v.active&&!calls.closes&&!calls.drops);
  inv=windowc_get_latest(&wc);assert(!inv->picked_item.id&&inv->items[base].count==64&&inv->items[capacity-1].count==5);
  windowc_destroy(&wc);
 }
 puts("PASS Manual Grid: exact slots, 2x2/3x3, live hotbar row, no pages, pointer rule, acknowledged cursor return without close");
}

/* The Manual Grid footer's POINTER hit targets follow the VISIBLE row
 * (Astra ruling 6 Q1). Empty cursor, cell 2 reads "Quick Move"; holding a
 * stack, the same cell reads "Drop" -- and must then DROP, never quick-move.
 * The geometry comes from the shipping helper itself, so what is clicked is
 * what is drawn.
 *
 * Quick Move's BINDING is not touched by its prompt leaving the row: the
 * footer only overrides actions when a cell was actually hit. Proven below
 * by pressing the binding with no pointer over the row -- the engine's own
 * rule (container_menu.c refuses a quick move while the cursor holds a
 * stack, unchanged Beta behaviour) makes the held case a no-op, so the
 * binding is shown live on the same manual grid once the cursor is empty. */
extern size_t manual_grid_footer_probe(const struct manual_grid* v,
	const struct container_glyphs* g, bool held,
	struct gutil_button_bounds bounds[4], int symbols[4],
	const char* labels[4]);

static void manual_grid_footer_click(struct manual_grid* v,
									 struct window_container* wc,
									 const struct container_glyphs* glyphs,
									 bool held, int cell,
									 struct capture* calls) {
	struct gutil_button_bounds b[4];
	int symbols[4];
	const char* labels[4];
	assert(manual_grid_footer_probe(v, glyphs, held, b, symbols, labels) == 4);
	float px = (float)(b[cell].x + b[cell].width / 2);
	float py = (float)(b[cell].y + b[cell].height / 2);
	/* r2: the hint cells follow the settled-pointer rule -- one frame
	 * resting on the cell with A up, then the frame with a fresh A. */
	v->menu.focus = (struct gutil_menu_focus) {.initialized = true};
	struct container_input park = {.pointer_valid = true,
		.pointer_x = px, .pointer_y = py};
	manual_grid_step(v, wc, 7, &park, glyphs, .016F, capture_send, calls);
	struct container_input in = {.pick = true, .pointer_valid = true,
		.pointer_x = px, .pointer_y = py};
	manual_grid_step(v, wc, 7, &in, glyphs, .016F, capture_send, calls);
}

static void test_manual_grid_footer_actions(void) {
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_WORKBENCH, 46));
	struct inventory* inv = windowc_get_latest(&wc);
	inventory_clear(inv);
	for(size_t k = 10; k < 46; k++)
		inv->items[k] = (struct item_data) {.id = 3, .count = 64};
	struct manual_grid v;
	manual_grid_open(&v, &gstate.players[0], 3, 640, 480);
	v.menu.selected = 10; /* the first carried main slot, not a grid cell */

	/* ---- EMPTY cursor: cell 2 is Quick Move -- a word for the pointer
	 * (card 02 locked row, r2): the press is consumed, nothing is dropped
	 * and no slot is clicked (the Quick Move BUTTON still works, below). */
	struct capture calls = {0};
	manual_grid_footer_click(&v, &wc, &glyphs, false, 2, &calls);
	assert(!calls.drops && "the empty row's third cell dropped a stack");
	assert(!calls.clicks && "the empty row's Quick move cell clicked a slot");
	windowc_discard_pending_actions(&wc);

	/* ---- HOLDING: the same cell is Drop -- drop, never quick-move ----- */
	calls = (struct capture) {0};
	inv = windowc_get_latest(&wc);
	inv->picked_item = (struct item_data) {.id = 1, .count = 9};
	manual_grid_footer_click(&v, &wc, &glyphs, true, 2, &calls);
	assert(calls.drops == 1 && "the holding row's third cell did not drop");
	assert(!calls.clicks
		   && "the holding row's third cell quick-moved instead of dropping");
	assert(calls.last.type == SRPC_WINDOW_DROP);
	windowc_discard_pending_actions(&wc);

	/* ---- the Quick Move BINDING is still live -------------------------
	 * Pressed with the pointer nowhere near the footer, so no cell is hit
	 * and manual_grid_step overrides nothing. While the cursor holds a
	 * stack container_menu.c refuses the transfer itself (Beta), so the
	 * observable proof that the binding was never filtered out is that the
	 * very same press transfers once the cursor is put down -- no reopen,
	 * no rebind, no re-arm in between. */
	calls = (struct capture) {0};
	v.menu.focus = (struct gutil_menu_focus) {.initialized = true};
	struct container_input quick = {.quick_move = true};
	manual_grid_step(&v, &wc, 7, &quick, &glyphs, .016F, capture_send, &calls);
	assert(!calls.drops && !calls.closes
		   && "a held-cursor quick move was re-routed to another action");
	windowc_get_latest(&wc)->picked_item = (struct item_data) {0};
	manual_grid_step(&v, &wc, 7, &quick, &glyphs, .016F, capture_send, &calls);
	assert(calls.clicks == 1 && calls.last.payload.window_click.quick_move
		   && "the Quick Move binding died with its prompt");
	windowc_discard_pending_actions(&wc);
	windowc_destroy(&wc);
	puts("PASS Manual Grid footer actions: the third cell follows the visible "
		 "row (Quick Move when empty, Drop when holding) and the Quick Move "
		 "binding outlives its prompt");
}

/* PARITY-HANDSON: Beta GuiInventory.java:47-55 in every figure box.
 * dx = (left + 51) - mouseX, dy = (top + 75 - 50) - mouseY in Beta GUI
 * units (portrait_look.h: one unit = scale * 16 / 30 px, the figure's own
 * size); our yaw is Beta's mirrored (cursor right = turns right). */
static bool look_near(float a, float b) { return fabsf(a - b) < 1e-4F; }
static void look_beta(float dx, float dy, struct portrait_look* want) {
 want->figure_pitch = -atanf(dy / 40.0F) * 20.0F;
 want->body_yaw = -atanf(dx / 40.0F) * 20.0F;
 want->head_yaw = -(atanf(dx / 40.0F) * 40.0F - atanf(dx / 40.0F) * 20.0F);
 want->head_pitch = -atanf(dy / 40.0F) * 20.0F;
}
static void look_check(const struct portrait_look* got, struct portrait_frame f, float tx, float ty) {
 struct portrait_look want;
 look_beta((f.feet_x - tx) / f.unit, (f.anchor_y - ty) / f.unit, &want);
 assert(look_near(got->figure_pitch, want.figure_pitch));
 assert(look_near(got->body_yaw, want.body_yaw));
 assert(look_near(got->head_yaw, want.head_yaw));
 assert(look_near(got->head_pitch, want.head_pitch));
}
static void test_inventory_portrait_look(void) {
 /* full screen: the figure box is 80x112 at (228,63) */
 struct portrait_frame full = portrait_frame_of(228, 63, 80, 112);
 struct container_compact a={.width=640,.height=480,.count=1};
 a.menu.pointer_available=true;a.menu.focus.pointer_owner=true;
 a.menu.pointer_x=full.feet_x;a.menu.pointer_y=full.anchor_y;
 struct portrait_look l;
 container_inventory_look(&a,&l);
 assert(l.figure_pitch==0&&l.body_yaw==0&&l.head_yaw==0&&l.head_pitch==0);
 a.menu.pointer_x=460;a.menu.pointer_y=289;
 container_inventory_look(&a,&l);
 look_check(&l,full,460,289);
 assert(l.body_yaw>0&&l.head_yaw>0&&l.figure_pitch>0&&l.head_pitch>0);
 a.menu.pointer_x=76;a.menu.pointer_y=-95;
 container_inventory_look(&a,&l);
 look_check(&l,full,76,-95);
 assert(l.body_yaw<0&&l.figure_pitch<0);
 /* Keyboard/stick focus wins over a stale pointer and looks at the slot. */
 a.menu.focus.pointer_owner=false;
 a.slots[0]=(struct container_slot){.x=400,.y=200};
 container_inventory_look(&a,&l);
 float half=container_slot_extent(&a.menu,&a.slots[0])*0.5F;
 look_check(&l,full,400+half,200+half);
 assert(l.body_yaw>0&&l.figure_pitch>0);
 struct portrait_look slot_look=l;
 a.menu.pointer_available=false;a.menu.focus.pointer_owner=true;
 container_inventory_look(&a,&l);
 assert(!memcmp(&l,&slot_look,sizeof l));
 /* nothing focused, no pointer: Beta's reference point, all zero */
 a.menu.selected=a.count;
 container_inventory_look(&a,&l);
 assert(l.figure_pitch==0&&l.body_yaw==0&&l.head_yaw==0&&l.head_pitch==0);
 /* Compact and centered widescreen views use their own local coordinates:
  * T13 split portrait 58x104 at (74,46) + the 80 px centring. */
 struct portrait_frame split = portrait_frame_of(80+74, 46, 58, 104);
 struct container_compact b={.width=800,.height=240};
 b.menu.pointer_available=true;b.menu.focus.pointer_owner=true;
 b.menu.pointer_x=split.feet_x;b.menu.pointer_y=split.anchor_y;
 container_inventory_look(&b,&l);
 assert(look_near(l.figure_pitch,0)&&look_near(l.body_yaw,0));
 b.menu.pointer_x=52;
 container_inventory_look(&b,&l);
 look_check(&l,split,52,split.anchor_y);
 assert(l.body_yaw<0);
 puts("PASS inventory figure: Beta GuiInventory look at the pointer, the "
      "focused slot, or straight ahead (full + split)");
}

/* PARITY-HANDSON (hands-on 48fde32: the creative Inventory tab figure never
 * followed). The creative well and the personal station use the same rule. */
static void test_creative_and_station_portrait_look(void) {
 static struct creative_picker p;
 memset(&p,0,sizeof p);
 p.slot_count=1;
 p.slots[0]=(struct container_slot){.x=300,.y=330};
 struct portrait_frame f=portrait_frame_of(40,60,90,126);
 p.pointer_available=true;p.focus.pointer_owner=true;p.pointer_x=500;p.pointer_y=20;
 struct portrait_look l=creative_picker_portrait_look(&p,40,60,90,126);
 look_check(&l,f,500,20);
 assert(l.body_yaw>0&&l.figure_pitch<0);
 p.focus.pointer_owner=false; /* D-pad moved last: the focused slot */
 l=creative_picker_portrait_look(&p,40,60,90,126);
 float half=container_slot_extent(&p.menu,&p.slots[0])*0.5F;
 look_check(&l,f,300+half,330+half);
 p.pointer_available=false;p.menu.selected=1; /* nothing: straight ahead */
 l=creative_picker_portrait_look(&p,40,60,90,126);
 assert(l.figure_pitch==0&&l.body_yaw==0&&l.head_yaw==0&&l.head_pitch==0);

 static struct recipe_station s;
 memset(&s,0,sizeof s);
 s.pointer_valid=true;s.focus.pointer_owner=true;s.pointer_x=10;s.pointer_y=400;
 l=recipe_station_portrait_look(&s,200,50,80,112);
 look_check(&l,portrait_frame_of(200,50,80,112),10,400);
 assert(l.body_yaw<0&&l.figure_pitch>0);
 s.focus.pointer_owner=false; /* stale pointer, no slot focus: straight ahead */
 l=recipe_station_portrait_look(&s,200,50,80,112);
 assert(l.figure_pitch==0&&l.body_yaw==0&&l.head_yaw==0&&l.head_pitch==0);
 puts("PASS creative Inventory tab + crafting station figures follow the "
      "pointer / focused slot with Beta's GuiInventory math");
}

/* ui-build-1026/T12: the personal inventory has two pages. A tap of
 * PAGE_SWAP (PC default C) swaps Inventory <-> Crafting with NO RPC: the
 * window, the cursor stack and the four real 2x2 craftMatrix slots are the
 * same objects on both pages (Beta ContainerPlayer.java:13 -- one container
 * for the whole GUI). -/+ stay section jumps on Inventory and category tabs
 * on Crafting. Close from the Crafting page is the window close (held stack
 * returned first), which is where Beta empties the grid
 * (ContainerPlayer.java:48-57). */
static void page_tap(struct screen* screen) {
	press(screen, "C");        /* pressed + held: no swap yet */
	frame(screen, "", 0.016F); /* release before 0.8 s: swap */
}
static void test_inventory_two_pages(void) {
	/* UI card 13 (lead OK 2026-11-20): the T12 Inventory | Crafting pages are
	 * replaced by the crafting STATION (bC-astra-inv2x2-hb2): both boxes on
	 * one screen, PAGE_SWAP moves the focus between them. The Beta rules this
	 * case protected are kept exactly: a swap sends nothing and leaves the
	 * window, the REAL 2x2 craftMatrix and the held stack untouched
	 * (ContainerPlayer.java:13); the close is ONE Close with no return
	 * clicks, even with full storage + held stack + 2x2 contents
	 * (ContainerPlayer.java:48-57, Container.java:154-160). */
	struct window_container* wc = gstate.players[0].windows[WINDOWC_INVENTORY];
	struct recipe_browser* b = &gstate.players[0].recipes;
	inventory_clear(windowc_get_latest(wc));
	windowc_discard_pending_actions(wc);
	screen_set(&screen_inventory);
	px = py = -1; /* screen_set re-centres the cursor; keep the pointer off screen */
	drain();
	struct inventory* inv = windowc_get_latest(wc);
	const struct item_data grid[4] = {{.id = 5, .count = 2}, {0},
		{.id = 4, .count = 1}, {.id = 5, .count = 9}};
	for(int k = 0; k < 4; k++) inv->items[INVENTORY_SLOT_CRAFTING + k] = grid[k];
	inventory_set_picked_item(inv, (struct item_data) {.id = 3, .count = 7});
	assert(b->active && b->station.open && b->grid == 2 && b->station.slots_focus);
	frame(&screen_inventory, "", 0.016F);
	/* A held page key is not a tap: nothing happens until release. */
	press(&screen_inventory, "C");
	assert(b->station.slots_focus);
	frame(&screen_inventory, "", 0.016F);
	struct capture c = drain();
	assert(!b->station.slots_focus && "the tap moves the focus to the recipe box");
	assert(!c.clicks && !c.closes && !c.drops);
	inv = windowc_get_latest(wc);
	for(int k = 0; k < 4; k++)
		assert(inv->items[INVENTORY_SLOT_CRAFTING + k].id == grid[k].id
			&& inv->items[INVENTORY_SLOT_CRAFTING + k].count == grid[k].count);
	assert(inv->picked_item.id == 3 && inv->picked_item.count == 7);
	assert(screen_inventory_focus_player_slot() == -1); /* no slot focus on the recipes */
	/* Next is a station TAB, never a focus change. */
	unsigned page = b->station.page;
	press(&screen_inventory, "F");
	assert(!b->station.slots_focus && b->station.page == (page + 1) % RECIPE_STATION_PAGES);
	/* Swap back: same window, same grid, same held stack, still no RPC. */
	page_tap(&screen_inventory);
	c = drain();
	assert(b->station.slots_focus && !c.clicks && !c.closes && !c.drops);
	inv = windowc_get_latest(wc);
	for(int k = 0; k < 4; k++)
		assert(inv->items[INVENTORY_SLOT_CRAFTING + k].count == grid[k].count);
	assert(inv->picked_item.count == 7);
	/* Manual Grid shortcut (T) on the recipe box: no popup -- focus on the
	 * REAL 2x2's first slot, whose click is window slot 1. */
	page_tap(&screen_inventory);
	assert(!b->station.slots_focus);
	press(&screen_inventory, "T");
	assert(b->station.slots_focus && !gstate.players[0].manual_grid.active);
	c = drain();
	assert(!c.clicks && !c.closes);
	inventory_set_picked_item(windowc_get_latest(wc), (struct item_data) {0});
	press(&screen_inventory, " ");
	c = drain();
	assert(c.clicks == 1 && c.last.payload.window_click.slot == INVENTORY_SLOT_CRAFTING);
	windowc_discard_pending_actions(wc);
	/* Full storage + held stack + 2x2: Close from either box is one Close. */
	for(int side = 0; side < 2; side++) {
		inv = windowc_get_latest(wc);
		inventory_clear(inv);
		for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
			inv->items[k] = (struct item_data) {.id = 1, .count = 64};
		for(int k = 0; k < 4; k++) inv->items[INVENTORY_SLOT_CRAFTING + k] = grid[k];
		inventory_set_picked_item(inv, (struct item_data) {.id = 3, .count = 7});
		screen_set(&screen_inventory);
		px = py = -1;
		frame(&screen_inventory, "", 0.016F);
		if(side) { page_tap(&screen_inventory); assert(!b->station.slots_focus); }
		drain();
		press(&screen_inventory, "E");
		c = drain();
		assert(c.closes == 1 && !c.clicks && !c.drops);
		assert(c.last.payload.window_close.window == WINDOWC_INVENTORY);
		frame(&screen_inventory, "", 0.016F);
		assert(!drain().closes);
	}
	inventory_clear(windowc_get_latest(wc));
	windowc_discard_pending_actions(wc);
	b->active = false;

	/* Split-screen owner host: the same station, same rules, per owner. */
	struct client_session peer = {0};
	struct window_container pw;
	assert(windowc_create(&pw, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	peer.windows[WINDOWC_INVENTORY] = &pw;
	peer.visible_window = -1;
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	assert(local_menu_host_open(&peer, 1, WINDOWC_INVENTORY, 640, 240));
	assert(peer.menu_host.mode == LOCAL_MENU_RECIPES && peer.recipes.station.open);
	inv = windowc_get_latest(&pw);
	for(int k = 0; k < 4; k++) inv->items[INVENTORY_SLOT_CRAFTING + k] = grid[k];
	inv->picked_item = (struct item_data) {.id = 3, .count = 7};
	struct capture calls = {0};
	struct container_input idle = {0}, swap = {.page_swap = true},
		prev = {.previous = true}, back = {.close = true};
	local_menu_host_update(&peer, &swap, &glyphs, .016F, capture_send, &calls);
	assert(!peer.recipes.station.slots_focus);
	page = peer.recipes.station.page;
	local_menu_host_update(&peer, &prev, &glyphs, .016F, capture_send, &calls);
	assert(peer.recipes.station.page == (page + RECIPE_STATION_PAGES - 1) % RECIPE_STATION_PAGES);
	local_menu_host_update(&peer, &swap, &glyphs, .016F, capture_send, &calls);
	assert(peer.recipes.station.slots_focus);
	assert(!calls.clicks && !calls.closes && !calls.drops);
	inv = windowc_get_latest(&pw);
	for(int k = 0; k < 4; k++)
		assert(inv->items[INVENTORY_SLOT_CRAFTING + k].count == grid[k].count);
	assert(inv->picked_item.count == 7);
	/* A suspended frame can never swap. */
	struct container_input lost = {.suspended = true, .page_swap = true};
	local_menu_host_update(&peer, &lost, &glyphs, .016F, capture_send, &calls);
	local_menu_host_update(&peer, &idle, &glyphs, .016F, capture_send, &calls);
	assert(peer.recipes.station.slots_focus);
	/* Split has no grid on screen: Manual Grid is the route to the real 2x2. */
	local_menu_host_update(&peer, &swap, &glyphs, .016F, capture_send, &calls);
	struct container_input manual = {.quick_move = true};
	local_menu_host_update(&peer, &manual, &glyphs, .016F, capture_send, &calls);
	assert(peer.menu_host.mode == LOCAL_MENU_MANUAL && peer.manual_grid.active && peer.manual_grid.grid == 2);
	assert(peer.manual_grid.owner == &peer); /* card 13 r2: the pane owner's HUD is its hotbar row */
	assert(!calls.clicks && !calls.closes);
	local_menu_host_reset(&peer); /* leave the Manual Grid (its own return is test_manual_grid_*) */
	assert(local_menu_host_open(&peer, 1, WINDOWC_INVENTORY, 640, 240));
	/* Full storage + held stack: one Close, never blocked, no return clicks. */
	inv = windowc_get_latest(&pw);
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
		inv->items[k] = (struct item_data) {.id = 1, .count = 64};
	local_menu_host_update(&peer, &back, &glyphs, .016F, capture_send, &calls);
	assert(calls.closes == 1 && !calls.clicks && !local_menu_host_active(&peer));
	assert(local_menu_host_open(&peer, 1, WINDOWC_INVENTORY, 640, 240));
	inv = windowc_get_latest(&pw);
	inv->picked_item = (struct item_data) {.id = 3, .count = 7};
	local_menu_host_update(&peer, &back, &glyphs, .016F, capture_send, &calls);
	assert(calls.closes == 2 && !calls.clicks && !local_menu_host_active(&peer));
	peer.windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&pw);
	puts("PASS inventory station (card 13): PAGE_SWAP moves focus with no RPC, grid and held "
		 "stack kept, -/+ are tabs, Manual Grid reaches the real 2x2, Beta close from both boxes "
		 "even with full storage (full + split)");
}

/* UI card 13: in split screen each owner has its OWN station page and focus. */
static void test_two_owner_pages(void) {
	struct client_session p1 = {0}, p2 = {0};
	struct window_container w1, w2;
	assert(windowc_create(&w1, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	assert(windowc_create(&w2, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	p1.windows[WINDOWC_INVENTORY] = &w1; p2.windows[WINDOWC_INVENTORY] = &w2;
	p1.visible_window = p2.visible_window = -1;
	assert(local_menu_host_open(&p1, 0, WINDOWC_INVENTORY, 640, 240));
	assert(local_menu_host_open(&p2, 1, WINDOWC_INVENTORY, 640, 240));
	struct input_player_frame remote = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	struct input_player_frame pad = {.connected = true, .category = INPUT_CAT_GAMECUBE};
	for(int k = 0; k < IB_COUNT; k++) remote.glyphs[k] = pad.glyphs[k] = -1;
	remote.glyphs[IB_GUI_PAGE_SWAP] = 9; pad.glyphs[IB_GUI_PAGE_SWAP] = 41;
	struct container_glyphs g1, g2;
	container_compact_player_glyphs(&g1, &remote);
	container_compact_player_glyphs(&g2, &pad);
	assert(g1.symbols[CONTAINER_PROMPT_PAGE_SWAP] == 9 && g2.symbols[CONTAINER_PROMPT_PAGE_SWAP] == 41);
	struct capture calls = {0};
	struct container_input idle = {0}, swap = {.page_swap = true}, right = {.right = true},
		next = {.page = true};
	local_menu_host_update(&p1, &right, &g1, .016F, capture_send, &calls);
	local_menu_host_update(&p1, &idle, &g1, .016F, capture_send, &calls);
	size_t p1_focus = p1.recipes.station.menu.selected, p2_focus = p2.recipes.station.menu.selected;
	assert(p1_focus != p2_focus);
	local_menu_host_update(&p1, &swap, &g1, .016F, capture_send, &calls);
	assert(!p1.recipes.station.slots_focus);
	unsigned tab = p1.recipes.station.page;
	local_menu_host_update(&p1, &next, &g1, .016F, capture_send, &calls);
	assert(p1.recipes.station.page == (tab + 1) % RECIPE_STATION_PAGES);
	assert(p2.recipes.station.slots_focus && p2.recipes.station.page == 0
		&& p2.recipes.station.menu.selected == p2_focus);
	local_menu_host_update(&p2, &swap, &g2, .016F, capture_send, &calls);
	assert(!p2.recipes.station.slots_focus && !p1.recipes.station.slots_focus);
	local_menu_host_update(&p1, &swap, &g1, .016F, capture_send, &calls);
	assert(p1.recipes.station.slots_focus && p1.recipes.station.menu.selected == p1_focus);
	local_menu_host_update(&p2, &swap, &g2, .016F, capture_send, &calls);
	assert(p2.recipes.station.slots_focus && p2.recipes.station.menu.selected == p2_focus);
	local_menu_host_update(&p1, &swap, &g1, .016F, capture_send, &calls);
	assert(p1.recipes.station.page == (tab + 1) % RECIPE_STATION_PAGES);
	assert(!calls.clicks && !calls.closes && !calls.drops);
	local_menu_host_reset(&p1); local_menu_host_reset(&p2);
	p1.windows[WINDOWC_INVENTORY] = p2.windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&w1); windowc_destroy(&w2);
	puts("PASS two owner stations: P1/P2 own page, tab and focus; per-owner Page glyph");
}

/* UI card 13: the station's hint row has no page-swap cell (the T12 pages
 * are gone); a pointer press anywhere on the strip clicks no slot. */
static void test_split_row_page_swap_clicks(void) {
	struct client_session p1 = {0};
	struct window_container w1;
	assert(windowc_create(&w1, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	p1.windows[WINDOWC_INVENTORY] = &w1; p1.visible_window = -1;
	assert(local_menu_host_open(&p1, 0, WINDOWC_INVENTORY, 640, 240));
	struct input_player_frame remote = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int k = 0; k < IB_COUNT; k++) remote.glyphs[k] = -1;
	remote.glyphs[IB_GUI_PAGE_SWAP] = 9; remote.glyphs[IB_GUI_CLICK] = 0;
	remote.glyphs[IB_GUI_SPLIT] = 1; remote.glyphs[IB_INVENTORY] = 2;
	struct container_glyphs g; container_compact_player_glyphs(&g, &remote);
	struct input_player_frame frame; container_compact_glyph_frame(&g, &frame);
	struct gutil_hint_row row; uint8_t acts[8];
	for(int side = 0; side < 2; side++) {
		p1.recipes.station.slots_focus = side;
		int n = recipe_station_row_probe(&p1.recipes, &frame, false, &row, acts);
		for(int k = 0; k < n; k++)
			assert(strcmp(row.cells[k].label, "Crafting") && strcmp(row.cells[k].label, "Inventory"));
	}
	struct capture calls = {0};
	float iy = 240 - GUTIL_HINT_BOTTOM_SPLIT - GUTIL_HINT_STRIP_H / 2.0F;
	for(float x = 40; x < 600; x += 40) {
		struct container_input hover = {.pointer_valid = true, .pointer_x = x, .pointer_y = iy};
		struct container_input click = hover; click.pick = true;
		local_menu_host_update(&p1, &hover, &g, .016F, capture_send, &calls);
		local_menu_host_update(&p1, &click, &g, .016F, capture_send, &calls);
		if(!local_menu_host_active(&p1)) break; /* the Close cell */
	}
	assert(!calls.clicks && !calls.drops);
	local_menu_host_reset(&p1);
	p1.windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&w1);
	puts("PASS station hint row (split): no page-swap cell; strip presses click no slot");
}

static void test_full_crafting_row_inventory_click(void) {
	/* UI card 13: the full screen's row has no Inventory/Crafting cell any
	 * more; a settled press on the strip's left end clicks nothing. */
	struct recipe_browser* b = &gstate.players[0].recipes;
	px = py = -1;
	screen_set(&screen_inventory);
	drain();
	frame(&screen_inventory, "", 0.016F);
	px = gutil_hint_row_margin(640) + GUTIL_HINT_PAD + 4;
	py = 480 - GUTIL_HINT_BOTTOM_FULL - GUTIL_HINT_STRIP_H / 2;
	frame(&screen_inventory, "", 0.016F); px += 1; frame(&screen_inventory, "", 0.016F);
	press(&screen_inventory, " ");
	struct capture c = drain();
	assert(b->station.open && !c.clicks && !c.drops);
	px = py = -1;
	press(&screen_inventory, "E");
	drain();
	puts("PASS full station row: no page cell, a strip press clicks nothing");
}

/* T13 fix r1 (Sol review): on the split Crafting page the variant chevrons
 * sit between the tabs and the strip without overlapping either, and a click
 * on each target reaches exactly that target -- the tab row never takes a
 * click aimed at the up chevron. */
static void test_split_crafting_hit_targets(void) {
	unsigned family = 0, variants = 0;
	for(unsigned f = 0; f < recipe_catalog_family_count(0); f++)
		if(recipe_catalog_variant_count(0, f) > 1) { family = f; variants = recipe_catalog_variant_count(0, f); break; }
	assert(variants > 1);
	struct recipe_browser b = {0};
	recipe_browser_open(&b, 2);
	b.category = 0; b.family[0] = (uint8_t)family;
	unsigned flat = 0; /* category 0 starts at flat family 0 */
	b.variant[flat + family] = 1;
	struct recipe_browser_geometry g;
	recipe_browser_geometry_grid(2, 240, family, recipe_catalog_family_count(0), 1, variants, &g);
	int tx = g.tile_x[family - g.first] + 12;
	struct container_input hover = {.pointer_valid = true, .pointer_x = tx - 20, .pointer_y = g.variant_up_y + 4};
	struct container_input up = {.pointer_valid = true, .pointer_x = tx, .pointer_y = g.variant_up_y + 4, .pick = true};
	recipe_browser_step(&b, &hover, 640, 240, .016F);
	assert(recipe_browser_step(&b, &up, 640, 240, .016F) == RECIPE_BROWSER_NONE);
	assert(b.category == 0 && b.variant[flat + family] == 0 && "the up chevron click went elsewhere");
	struct container_input down = {.pointer_valid = true, .pointer_x = tx, .pointer_y = g.variant_down_y + 4, .pick = true};
	hover.pointer_y = g.variant_down_y + 4;
	recipe_browser_step(&b, &hover, 640, 240, .016F);
	assert(recipe_browser_step(&b, &down, 640, 240, .016F) == RECIPE_BROWSER_NONE);
	assert(b.category == 0 && b.variant[flat + family] == 1 && "the down chevron click went elsewhere");
	/* The bottom pixel row of the tabs is still a tab, never the chevron. */
	struct container_input tab = {.pointer_valid = true, .pointer_x = 80 + 36 * 2 + 4, .pointer_y = g.category_y + 31, .pick = true};
	hover.pointer_x = tab.pointer_x - 20; hover.pointer_y = tab.pointer_y;
	recipe_browser_step(&b, &hover, 640, 240, .016F);
	assert(recipe_browser_step(&b, &tab, 640, 240, .016F) == RECIPE_BROWSER_NONE);
	assert(b.category == 2);
	puts("PASS split crafting hit targets: tabs, up/down chevrons each own their clicks");
}

int main(void) {
	test_inventory_portrait_look();
	test_creative_and_station_portrait_look();
	blocks_init(); items_init();
	recipe_init();
	test_quick_move_rules();
	test_quick_cake();
	assert(svin_init());
	memset(&gstate, 0, sizeof(gstate));
	world_create(&gstate.world);
	gstate.world_loaded = true;
	gstate.config_user.root = json_parse_string(
		"{\"input\":{\"inventory\":[69],\"gui_click\":[32],\"gui_click_alt\":[66],"
		"\"gui_up\":[87],\"gui_down\":[83],\"gui_left\":[65],\"gui_right\":[68]}}");
	assert(gstate.config_user.root);
	window = (GLFWwindow*)1;
	input_init();
	struct window_container wc[6];
	const int ids[] = {WINDOWC_INVENTORY, WINDOWC_CRAFTING, WINDOWC_FURNACE,
		WINDOWC_CHEST, WINDOWC_DISPENSER, WINDOWC_IRON_CHEST};
	const enum window_type types[] = {WINDOW_TYPE_INVENTORY, WINDOW_TYPE_WORKBENCH,
		WINDOW_TYPE_FURNACE, WINDOW_TYPE_CHEST, WINDOW_TYPE_DISPENSER, WINDOW_TYPE_IRON_CHEST};
	const size_t sizes[] = {45, 46, 39, 63, 45, 90};
	for(int k = 0; k < 6; k++) {
		assert(windowc_create(&wc[k], types[k], sizes[k]));
		gstate.players[0].windows[ids[k]] = &wc[k];
	}
	screen_crafting_set_windowc(WINDOWC_CRAFTING);
	screen_furnace_set_windowc(WINDOWC_FURNACE);
	screen_chest_set_windowc(WINDOWC_CHEST);
	screen_dispenser_set_windowc(WINDOWC_DISPENSER);
	screen_iron_chest_set_windowc(WINDOWC_IRON_CHEST);
	test_bindings(); test_neighbors(); test_screens();
	test_manual_grid_owned();
	test_manual_grid_footer_actions();
	test_quick_move_ui();
	test_slot_activation_order();
	test_safe_back_and_sections();
	test_close_never_waits();
	test_full_chest(); test_quick_move_round_trip(); test_compact_layouts(); test_two_view_owners();
	test_split_row_page_swap_clicks(); test_full_crafting_row_inventory_click();
	test_owned_controller_menus();
	test_session_replies();
	test_compact_screen_adapter(); test_failed_send(); test_accept_serial(); test_unsent_revision();
	test_primary_controller_recovery();
	test_inventory_two_pages();
	test_two_owner_pages();
	test_split_crafting_hit_targets();
	for(int k = 0; k < 6; k++) {
		windowc_destroy(&wc[k]);
		gstate.players[0].windows[ids[k]] = NULL;
	}
	world_destroy(&gstate.world);
	config_destroy(&gstate.config_user);
	window = NULL;
	puts("test_container_menu: PASS");
	return 0;
}
