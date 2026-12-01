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
#include "container_compact.h"
#include "recipe_browser.h"
#include "local_menu_host.h"
#include "../../platform/menu_sound.h"

static uint8_t crafting_container;

void screen_crafting_set_windowc(uint8_t container) {
	crafting_container = container;
}

/* UI card 13 (r13-table-*-hb2.png): the crafting table is the crafting
 * STATION -- the recipe box ("Can make now" + the catalog tabs) and the
 * Crafting box (the REAL 3x3 + output, showing the highlighted recipe as a
 * faded preview while empty, and the bag) over the live HUD hotbar. The
 * Manual Grid (Quick move on a recipe) is the station box look over the same live hotbar (r2). Full screen here; a
 * split pane goes through local_menu_host. */
static void screen_crafting_reset(struct screen* s, int width, int height) {
	input_pointer_enable(true);
	local_menu_host_reset(&gstate.players[0]);
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	s->render3D = screen_ingame.render3D;
	struct recipe_browser* browser = &gstate.players[0].recipes;
	browser->active = browser->blocked = false;
	browser->station.open = false;
	gstate.players[0].manual_grid.active = false;
	if(local_menu_host_open(&gstate.players[0], 0, crafting_container, width, height))
		return;
	struct window_container* wc = gstate.players[0].windows[crafting_container];
	struct window_container* inv = gstate.players[0].windows[WINDOWC_INVENTORY];
	if(wc && recipe_station_open(browser, crafting_container, wc,
		inv ? inventory_get_hotbar(windowc_get_latest(inv)) : 0, width, height))
		browser->active = true;
}

static void screen_crafting_update(struct screen* s, float dt) {
	(void)s;
	struct client_session* session = &gstate.players[0];
	struct recipe_browser* browser = &session->recipes;
	struct window_container* wc = session->windows[crafting_container];
	if(!wc) return;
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
	struct container_input input;
	container_menu_read_input(&input, 0, 0, width, height);
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	if(session->manual_grid.active) {
		if(manual_grid_step(&session->manual_grid, wc, crafting_container, &input,
			&glyphs, dt, container_menu_send, NULL)) {
			session->manual_grid.active = false;
			browser->active = true;
			browser->details = false;
			browser->station.settle = (struct gutil_settle) {0};
			audio_menu_event(MENU_SOUND_BACK, time_get());
		}
		return;
	}
	if(!browser->station.open) {
		screen_set(&screen_ingame);
		return;
	}
	enum recipe_station_result result = recipe_station_step(browser, session, 0, wc,
		&input, &glyphs, dt, container_menu_send, NULL);
	if(result == RECIPE_STATION_CLOSED) {
		browser->station.open = browser->active = false;
		screen_set(&screen_ingame);
	} else if(result == RECIPE_STATION_MANUAL) {
		/* GC-X-MANUAL-CRAFTING (maintainer 2026-11-26 "B"): full screen
		 * never opens the Manual Grid popup -- the REAL 3x3 is on this
		 * screen, so the shortcut focuses its first slot, exactly as the
		 * full-screen inventory does for its 2x2. */
		if(recipe_station_focus_grid(browser))
			audio_menu_event(MENU_SOUND_SECTION, time_get());
	}
}

static void screen_crafting_render2D(struct screen* s, int width, int height) {
	(void)s; (void)width; (void)height;
	struct container_glyphs glyphs;
	container_compact_active_glyphs(&glyphs);
	if(local_menu_host_active(&gstate.players[0])) {
		local_menu_host_render(&gstate.players[0], &glyphs);
		screen_notice_compose(0, 0, 0, 0, true); /* already painted by the owner host */
		return;
	}
	if(gstate.players[0].manual_grid.active) {
		manual_grid_render(&gstate.players[0].manual_grid,
			gstate.players[0].windows[crafting_container], 0, 0, &glyphs);
		return;
	}
	recipe_station_render(&gstate.players[0].recipes, &gstate.players[0],
		gstate.players[0].windows[crafting_container], &glyphs);
}

struct screen screen_crafting = {
	.reset = screen_crafting_reset,
	.update = screen_crafting_update,
	.render2D = screen_crafting_render2D,
	.render3D = NULL,
	.render_world = true,
};
