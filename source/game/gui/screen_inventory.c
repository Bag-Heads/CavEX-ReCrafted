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

#include "../../graphics/gfx_util.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../graphics/render_model.h"
#include "../../item/items.h" // direct include (was transitive via gui_util.h pre-split)
#include "../../network/server_interface.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/time.h"
#include "../game_state.h"
#include "screen.h"
#include "container_menu.h"
#include "../../platform/input_glyph.h"
#include "container_compact.h"
#include "recipe_browser.h"
#include "local_menu_host.h"
#include "../../platform/menu_sound.h"
#include "hud_survival_row.h"

/* UI card 13 (bC-astra-inv2x2-hb2.png): the personal inventory is ONE
 * screen of two boxes -- the recipe box ("Can make now" + the catalog
 * tabs) and the inventory box (armour, portrait, the REAL 2x2 craftMatrix
 * + output, the bag) over the live HUD hotbar. It replaces the T12
 * Inventory | Crafting pages: PAGE_SWAP now moves the focus between the two
 * boxes. Beta keeps ONE ContainerPlayer for the life of GuiInventory
 * (ContainerPlayer.java:13); the grid is emptied at the window close
 * (ContainerPlayer.java:48-57, Container.java:154-160 for the held stack),
 * which the station's close path does through the shared container close.
 * Full screen here; a split pane goes through local_menu_host. */
static void screen_inventory_reset(struct screen* s, int width, int height) {
	input_pointer_enable(true);
	local_menu_host_reset(&gstate.players[0]);
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	s->render3D = screen_ingame.render3D;
	struct recipe_browser* browser = &gstate.players[0].recipes;
	browser->active = browser->blocked = false;
	browser->station.open = false;
	if(local_menu_host_open(&gstate.players[0], 0, WINDOWC_INVENTORY, width, height))
		return;
	local_menu_host_inventory_opened(&gstate.players[0], 0);
	struct window_container* wc = gstate.players[0].windows[WINDOWC_INVENTORY];
	if(wc && recipe_station_open(browser, WINDOWC_INVENTORY, wc,
		inventory_get_hotbar(windowc_get_latest(wc)), width, height))
		browser->active = true;
}

static void screen_inventory_update(struct screen* s, float dt) {
	(void)s;
	struct client_session* session = &gstate.players[0];
	struct recipe_browser* browser = &session->recipes;
	struct window_container* wc = session->windows[WINDOWC_INVENTORY];
	int width = gfx_width(), height = gfx_height();
	if(local_menu_host_active(session)) {
		struct container_input input;
		container_menu_read_input(&input, 0, 0, width, height);
		struct container_glyphs glyphs;
		container_compact_active_glyphs(&glyphs);
		local_menu_host_update(session, &input, &glyphs, dt, container_menu_send, NULL);
		if(!local_menu_host_active(session)) screen_set(&screen_ingame);
		return;
	}
	if(!wc || !browser->station.open) {
		screen_set(&screen_ingame);
		return;
	}
	struct container_input input;
	container_menu_read_input(&input, 0, 0, width, height);
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	enum recipe_station_result result = recipe_station_step(browser, session, 0, wc,
		&input, &glyphs, dt, container_menu_send, NULL);
	if(result == RECIPE_STATION_CLOSED) {
		browser->station.open = browser->active = false;
		screen_set(&screen_ingame);
	} else if(result == RECIPE_STATION_MANUAL) {
		/* T12 fix r1 kept: the personal grid needs no Manual Grid popup --
		 * the REAL 2x2 slots are on this screen; the shortcut focuses the
		 * first of them (shared with the table, GC-X-MANUAL-CRAFTING). */
		if(recipe_station_focus_grid(browser))
			audio_menu_event(MENU_SOUND_SECTION, time_get());
	}
}

static void screen_inventory_render2D(struct screen* s, int width, int height) {
	(void)s; (void)width; (void)height;
	if(local_menu_host_active(&gstate.players[0])) {
		struct container_glyphs glyphs;
		container_compact_active_glyphs(&glyphs);
		local_menu_host_render(&gstate.players[0], &glyphs);
		screen_notice_compose(0, 0, 0, 0, true); /* already painted by the owner host */
		return;
	}
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	recipe_station_render(&gstate.players[0].recipes, &gstate.players[0],
		gstate.players[0].windows[WINDOWC_INVENTORY], &glyphs);
}

/* READ-ONLY OBSERVATION (push-0921/B4b): where the D-pad focus sits, as a
 * window-0 slot number (main 9..35, hotbar 36..44), or -1 -- also while
 * the recipe box has the focus. Observes only. */
int screen_inventory_focus_player_slot(void) {
	if(gstate.players[0].current_screen != &screen_inventory)
		return -1;
	const struct recipe_station* st = &gstate.players[0].recipes.station;
	if(local_menu_host_active(&gstate.players[0]) || !st->open || !st->slots_focus)
		return -1;
	return container_menu_focus_player_slot(&st->menu, st->slots, st->slot_count);
}

/* menus_dwell walker observers (screen.h). Reads only. UI card 13: page 1
 * = the recipe box has the focus (PAGE_SWAP moves it), tab = the station
 * page 0..RECIPE_STATION_PAGES-1 (0 = Can make now). */
int screen_inventory_page(void) {
	if(gstate.players[0].current_screen != &screen_inventory)
		return -1;
	if(local_menu_host_active(&gstate.players[0]))
		return gstate.players[0].recipes.station.open
			&& !gstate.players[0].recipes.station.slots_focus ? 1 : 0;
	return recipe_station_recipes_focused(&gstate.players[0].recipes) ? 1 : 0;
}

int screen_inventory_crafting_tab(void) {
	return screen_inventory_page() == 1 ? (int)gstate.players[0].recipes.station.page : -1;
}

struct screen screen_inventory = {
	.reset = screen_inventory_reset,
	.update = screen_inventory_update,
	.render2D = screen_inventory_render2D,
	.render3D = NULL,
	.render_world = true,
};
