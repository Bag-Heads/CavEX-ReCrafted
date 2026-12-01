/*
	Copyright (c) 2026 CaveWii_v2 contributors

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

#ifndef GAME_GUI_HUD_SURVIVAL_ROW_H
#define GAME_GUI_HUD_SURVIVAL_ROW_H

/* Draws the Beta hearts + armor + air HUD rows from the real Beta
 * gui/icons.png (texture_icons), byte-identical to the pre-split
 * screen_ingame_render2D block this was extracted from -- see the UV/state
 * commentary in hud_survival_row.c. `hud_left` is the hotbar's left edge and
 * `heart_row_y` the hearts' unjittered top-left Y (both computed by the
 * caller off the current screen size), matching Beta's own layout anchors.
 *
 * SURVIVAL ONLY: maintainer ruling 2026-09-03 (docs/creative_mode.md,
 * "Creative HUD -- no hearts/armor/air") -- a creative world's HUD must not
 * draw health, armor, or air. The caller (screen_ingame.c) is the single
 * gate: it calls this function only when `!gstate.config_creative`. This
 * function itself does not re-check the mode -- keeping the gate at one call
 * site makes "does creative draw this row" answerable by reading the one
 * `if` in screen_ingame.c, and lets tests exercise the row-drawing logic in
 * isolation from the mode gate. */
void hud_survival_row_draw(int hud_left, int heart_row_y);

/* Explicit owner for each viewport. Requires an admitted body and inventory. */
struct client_session;
void hud_survival_row_draw_owned(const struct client_session* session,
	int hud_left, int heart_row_y);

/* SOL-REVIEW item 4 (10-31): the same row with the air bubbles optional.
 * Gameplay draws them (with_air=true, what hud_survival_row_draw_owned
 * does); hud_menu_draw_owned passes false so a container/menu screen never
 * shows the oxygen bubbles above its hearts and a full panel clears the HUD. */
#include <stdbool.h>
void hud_survival_row_draw_owned_ex(const struct client_session* session,
	int hud_left, int heart_row_y, bool with_air);
/* SPLITHUD-S: the gameplay row at an explicit GUI scale (1 in a split play
 * pane, design S); _ex is this with GFX_GUI_SCALE. */
void hud_survival_row_draw_owned_scaled(const struct client_session* session,
	int hud_left, int heart_row_y, bool with_air, int scale);

/* A2 (10-31): a menu's hearts + hotbar at exactly the gameplay positions of
 * a width x height pane (screen_ingame_hotbar_top). Hearts only in survival,
 * the same single gate gameplay uses. Defined in screen_ingame.c, next to
 * the gameplay draw whose anchors it reuses. */
void hud_menu_draw_owned(const struct client_session* owner, int width,
	int height);

/* UI card 02 (maintainer 2026-11-19, "one hotbar everywhere"): the SAME menu
 * HUD, as the open container's hotbar row. FROZEN after card 02; cards
 * 13/14/15 call it, 11/16 may only touch the function body.
 *   owner        the pane's own player (never assume players[0]); needs a
 *                body and an inventory window, as above.
 *   width/height the pane (640x480, or the owner's 640x240 half).
 *   x, y         the pane's origin in the current GUI viewport (0,0 for every
 *                caller today: each pane has its own viewport).
 *   window       the OPEN window whose hotbar the cells show, read at
 *                hotbar_base + 0..8 (the ACTIVE window's wire slots:
 *                inventory 36, workbench 37, furnace 30, dispenser 36,
 *                chest 54 / 81). NULL = the owner's window 0 at its hotbar.
 *                The open window's copy is drawn because that is the one a
 *                click predicts into.
 *   focus        0..8: the menu highlight is on that live cell -- the
 *                hotbar's own 48 px selector is drawn there. -1: the
 *                highlight is in the box; NO frame is drawn on the hotbar
 *                (the held-slot frame is hidden while this pane's menu is
 *                open, so one highlight is on screen). HUD_MENU_FOCUS_HELD:
 *                the gameplay held-slot frame (what hud_menu_draw_owned
 *                draws).
 *   hide_item    0..8: that cell's own item is not drawn (the menu draws the
 *                cursor stack there); -1 none.
 * The cells' rectangles are container_live_hotbar_cell (container_menu.h).
 * SPLITMENU-HUD (maintainer 2026-11-20 late): with no window (bar NULL or
 * bar->window NULL: a display-only menu HUD) nothing is drawn in a split
 * pane (screen_ingame_split_play_pane); full screen is unchanged. */
#define HUD_MENU_FOCUS_HELD (-2)
struct window_container;
struct hud_menu_hotbar {
	int x, y;
	struct window_container* window;
	unsigned hotbar_base;
	int focus, hide_item;
};
void hud_menu_draw_hotbar(const struct client_session* owner, int width,
	int height, const struct hud_menu_hotbar* bar);

#endif
