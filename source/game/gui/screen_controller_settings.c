/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* UI card 06: a player's OWN options, drawn inside that player's pane.
 *
 * One small menu engine serves three pages (DESIGN-LOCK: Options split =
 * bE-fable-options-split*, Controls = bB-astra-controls*):
 *   My options   - Look speed, Invert look, Button hints, Controls, Skins
 *   Game options - Music, Sound, Difficulty, View bobbing, Texture packs,
 *                  Split-screen: shown to both players, changed only by
 *                  Player 1 ("Texture packs..." opens Player 1's pane list,
 *                  UI-HANDSON 3)
 *   Controls     - names the pad and the player; Invert look, Look speed,
 *                  Attack assist
 * -/+ switch between My options and Game options. The D-pad moves the
 * highlight (Left/Right on a volume slider step it by 5%, clamped); A changes
 * the highlighted setting.
 *
 * Pointer rule (round 2, P1-1): with the pointer on screen, a fresh A changes
 * only the cell the pointer has rested on since the frame before; over blank
 * space it does nothing. With the pointer off screen the D-pad and A work.
 *
 * State is PER OWNER (struct owner_menu, one per local player), so two
 * players editing at the same time never share a draft, and a change is
 * written to that owner's keys only (input_owner_prefs_store).
 *
 * Two ways to run it:
 *  - in a split pane (local_pause): saved the way Beta saves its options
 *    (round 2, P1-3). A switch is written to the file when it changes
 *    [740c583 GameSettings.setOptionValue -> saveOptions] and is in force
 *    for that pad only once the file has it; a volume slider is live at once
 *    and written when the page is left [GuiOptions Done -> saveOptions].
 *    A failed write changes nothing (live == file, the config tree is put
 *    back whole) and the page says "Could not save";
 *  - as the full-screen Controls screen opened from Options (Player 1): the
 *    values are a draft, saved on Done and put in force only after the save
 *    succeeded - the behaviour this screen always had. */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_inventory.h"
#include "../../platform/input_owner.h"
#include "../../platform/menu_sound.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../game_state.h"
#include "frontend_presentation.h"
#include "menu_header.h"
#include "r20_paint.h"
#include "screen.h"

enum { OWNER_CELLS_MAX = 7 };
/* Hit ids past the cells: the hint row's Done/Back cell and its -/+ cell. */
enum { OWNER_HIT_NONE = -1, OWNER_HIT_LEAVE = 8, OWNER_HIT_SWITCH = 9 };

/* Cell ids, in grid order (two per row; Controls full-screen is one column).
 * Game options is the drawing's six cells (bE-fable-options-split-shared)
 * plus Split-screen, which the drawing does not place: Player 1 must keep a
 * way to the confirmed turn-off flow from inside split. */
enum { MY_SPEED, MY_INVERT, MY_HINTS, MY_CONTROLS, MY_SKINS, MY_DONE,
	MY_COUNT };
enum { GAME_MUSIC, GAME_SOUND, GAME_DIFFICULTY, GAME_BOBBING, GAME_PACKS,
	GAME_SPLIT, GAME_DONE, GAME_COUNT };
enum { CT_INVERT, CT_SPEED, CT_ASSIST, CT_DONE, CT_COUNT };

struct owner_menu {
	bool open;
	bool staged; /* the full-screen Controls screen: draft until Done */
	bool save_failed;
	enum owner_options_page page;
	int selected;
	struct gutil_menu_focus focus;
	enum gutil_menu_origin origin;
	bool pointer_available;
	bool pointer_was; /* there was a pointer in the frame before */
	float pointer_x, pointer_y, pointer_angle; /* pane-local */
	int rest; /* the cell or hint cell the pointer was on LAST frame */
	struct input_owner_prefs draft;
};
static struct owner_menu owner_menus[INPUT_LOCAL_PLAYERS];

struct owner_layout {
	bool split;
	int count, cols;
	struct menu_rect card, title, note; /* note: the pad's name line */
	struct menu_rect badge; /* full-screen Controls: the pad's light badge */
	struct menu_rect cells[OWNER_CELLS_MAX];
	struct gutil_button_bounds safe;
};

static const char* const assist_names[] = {"Off", "Low", "Normal"};
static const char* const hint_names[INPUT_HINTS_COUNT]
	= {"Always", "First minutes", "Off"};

static int owner_cell_count(enum owner_options_page page) {
	return page == OWNER_OPTIONS_CONTROLS ? CT_COUNT
		: page == OWNER_OPTIONS_GAME ? GAME_COUNT : MY_COUNT;
}

/* DESIGN-BUILD 11-22: a split pane's first content row b is the kit's
 * menu_pane_base(pane): 24 under the screen top for the top pane, 12 under
 * the seam for the bottom pane. */
/* Player 1 owns the top pane, Player 2 the bottom one. Panes are drawn and
 * hit-tested in pane-LOCAL rows (y is 0 in both), so the pane comes from the
 * owner, never from y. */
static enum menu_pane owner_pane(unsigned owner, int h) {
	return h >= 480 ? MENU_PANE_FULL
		: owner == 0 ? MENU_PANE_TOP : MENU_PANE_BOTTOM;
}

/* Pane-local geometry in physical pixels, then moved to (x, y). The layout is
 * the 640-wide design centred in the pane; a pane shorter than 480 rows is the
 * split composition.
 *
 * DESIGN-BUILD 11-22 targets:
 *  - full-screen Controls (r20-fable-controls.png): the Options box
 *    (84,58,472,296), strip (96,70,448,30), the pad's badge (480,65,64,40),
 *    the pad's name at (102,116), three rows (98,142+46k,444,40) and Done
 *    (324,300,218,40);
 *  - a split pane (r20-fable-options-split.png), rows from the pane base b:
 *    box (42,b+2,556,168), strip (54,b+12,532,28), cells 260x34 at x 56 /
 *    324 on rows b+48, b+86, b+124 (My options: six cells, Done the last).
 *    The Controls page adds the pad's name line (b+46) and starts its rows at
 *    b+68. Game options has seven cells (four rows) and no r20 picture: it
 *    keeps card 02's tight 28-px rows on a 32-px pitch (strip 22 high) inside
 *    the same box until its wave-2 card makes it six cells. */
static void owner_layout(enum owner_options_page page, enum menu_pane pane,
						 int x, int y, int w, int h, struct owner_layout* l) {
	*l = (struct owner_layout) {0};
	l->split = h < 480;
	l->count = owner_cell_count(page);
	int ox = x + menu_frame_ox(w), oy = y + (l->split ? 0 : (h - 480) / 2);
	/* The hint row stands at the bottom of the PANE's safe rectangle: glyph
	 * rows b+178..b+201, words from b+182 (kit, hint style B). */
	struct menu_rect safe = menu_safe_local(l->split ? pane : MENU_PANE_FULL,
											w, h);
	l->safe = (struct gutil_button_bounds) {x + safe.x, y + safe.y, safe.w,
		safe.h};
	bool controls = page == OWNER_OPTIONS_CONTROLS;
	if(controls && !l->split) {
		/* r20-fable-controls.png: one column, Done in the Options place. */
		l->cols = 1;
		l->card = (struct menu_rect) {ox + 84, oy + 58, 472, 296};
		l->title = (struct menu_rect) {ox + 96, oy + 70, 448, 30};
		l->badge = (struct menu_rect) {ox + 480, oy + 65, 64, 40};
		l->note = (struct menu_rect) {ox + 102, oy + 116, 440, 16};
		for(int k = 0; k < 3; k++)
			l->cells[k] = (struct menu_rect) {ox + 98, oy + 142 + k * 46,
				444, 40};
		l->cells[CT_DONE] = (struct menu_rect) {ox + 324, oy + 300, 218, 40};
		return;
	}
	l->cols = 2;
	int rows = (l->count + 1) / 2;
	if(l->split) {
		int b = y + menu_pane_base(pane);
		bool four = rows > 3;
		int row_h = four ? 28 : 34, step = four ? 32 : 38;
		int first_y = b + (four ? 36 : controls ? 68 : 48);
		l->card = (struct menu_rect) {ox + 42, b + 2, 556, 168};
		l->title = (struct menu_rect) {ox + 54, b + (four ? 10 : 12), 532,
			four ? 22 : 28};
		if(controls)
			l->note = (struct menu_rect) {ox + 60, b + 46, 520, 16};
		for(int k = 0; k < l->count; k++)
			l->cells[k] = (struct menu_rect) {ox + (k % 2 ? 324 : 56),
				first_y + (k / 2) * step, 260, row_h};
		/* An odd count leaves the last cell (Done) alone in its row. */
		if(l->count % 2)
			l->cells[l->count - 1].x = ox + 190;
		return;
	}
	/* Four rows in a pane (Game options): 28-px rows on a 32-px pitch, the
	 * split cell size of card 02, so the card still ends above the hint
	 * band (pane rows 24..184). Three rows keep the drawing's 30 on 36. */
	bool tight = l->split && rows > 3;
	int row_h = tight ? 28 : l->split ? 30 : 40;
	int pitch = tight ? 32 : l->split ? 36 : 48;
	int top = oy + (l->split ? 24 : rows > 3 ? 72 : 96);
	int title_h = tight ? 22 : l->split ? 24 : 28;
	int gap = tight ? 4 : 6;
	int note_h = controls ? 16 : 0;
	int first = top + gap + title_h + gap + (note_h ? note_h + 6 : 0);
	l->title = (struct menu_rect) {ox + 56, top + gap, 528, title_h};
	if(note_h)
		l->note = (struct menu_rect) {ox + 60, top + 6 + title_h + 6, 520,
			note_h};
	for(int k = 0; k < l->count; k++)
		l->cells[k] = (struct menu_rect) {ox + 56 + (k % 2) * 268,
			first + (k / 2) * pitch, 260, row_h};
	/* An odd count leaves the last cell (Done) alone in its row: centred. */
	if(l->count % 2)
		l->cells[l->count - 1].x = ox + 190;
	l->card = (struct menu_rect) {ox + 44, top, 552,
		first + (rows - 1) * pitch + row_h + gap + 2 - top};
}

/* ---- what each cell says and whether it can be changed ------------------ */

static enum options_shared game_setting(int cell) {
	static const enum options_shared map[] = {OPTIONS_SHARED_MUSIC,
		OPTIONS_SHARED_SOUND, OPTIONS_SHARED_DIFFICULTY,
		OPTIONS_SHARED_BOBBING, OPTIONS_SHARED_PACKS, OPTIONS_SHARED_SPLIT};
	return map[cell];
}

static bool game_slider(const struct owner_menu* m, int cell) {
	return m->page == OWNER_OPTIONS_GAME
		&& (cell == GAME_MUSIC || cell == GAME_SOUND);
}

static bool owner_cell_enabled(unsigned owner, const struct owner_menu* m,
							   int cell) {
	if(cell < 0 || cell >= owner_cell_count(m->page))
		return false;
	if(m->page == OWNER_OPTIONS_MINE)
		/* UI card 07: Skins opens this player's own picker in the pane;
		 * shown but closed in a remote session (screen_skins_available:
		 * an online client reads no skins/ file). */
		return cell != MY_SKINS || !gstate.remote_session;
	if(m->page == OWNER_OPTIONS_GAME)
		return cell == GAME_DONE
			|| (owner == 0 && screen_options_shared_enabled(game_setting(cell)));
	return true;
}

static void speed_label(char* out, size_t cap, int speed, bool of) {
	if(of)
		snprintf(out, cap, "Look speed: %d of 5", speed);
	else
		snprintf(out, cap, "Look speed: %d", speed);
}

static void owner_cell_label(const struct owner_menu* m, int cell, int room,
							 char* out, size_t cap) {
	const struct input_owner_prefs* d = &m->draft;
	out[0] = 0;
	if(m->page == OWNER_OPTIONS_GAME) {
		if(cell == GAME_DONE)
			snprintf(out, cap, "Done");
		else
			screen_options_shared_label(game_setting(cell), out, cap);
		return;
	}
	if(m->page == OWNER_OPTIONS_CONTROLS) {
		if(cell == CT_INVERT)
			snprintf(out, cap, "Invert look: %s", d->invert_look ? "ON" : "OFF");
		else if(cell == CT_SPEED)
			speed_label(out, cap, d->look_sensitivity, true);
		else if(cell == CT_ASSIST)
			snprintf(out, cap, "Attack assist: %s",
					 assist_names[d->attack_assist]);
		else
			snprintf(out, cap, "Done");
		return;
	}
	switch(cell) {
		case MY_SPEED: speed_label(out, cap, d->look_sensitivity, false); break;
		case MY_INVERT:
			snprintf(out, cap, "Invert look: %s", d->invert_look ? "ON" : "OFF");
			break;
		case MY_HINTS:
			snprintf(out, cap, "Button hints: %s", hint_names[d->button_hints]);
			/* The long value does not fit a split cell: drop "Button". */
			if(gutil_font_width(out, 8 * GFX_GUI_SCALE) > room)
				snprintf(out, cap, "Hints: %s", hint_names[d->button_hints]);
			break;
		case MY_CONTROLS: snprintf(out, cap, "Controls..."); break;
		case MY_SKINS: snprintf(out, cap, "Skins..."); break;
		default: snprintf(out, cap, "Done"); break;
	}
}

/* ---- the hint row (card 01 locked policy) -------------------------------- */

struct owner_hints {
	struct gutil_hint_row row;
	int leave, change; /* item indices, -1 when the page has none */
};

static void owner_hints(unsigned owner, const struct owner_menu* m,
						const struct input_player_frame* f,
						const struct owner_layout* l, struct owner_hints* out) {
	struct gutil_hint_item items[4];
	int n = 0;
	unsigned legends = 0;
	out->leave = out->change = -1;
	bool can_change = false;
	for(int k = 0; k < l->count - 1; k++)
		can_change |= owner_cell_enabled(owner, m, k);
	if(can_change) {
		legends |= 1u << n;
		items[n++] = (struct gutil_hint_item) {{IB_GUI_UP}, 1, "Move", 1, false};
		items[n++] = (struct gutil_hint_item) {{IB_GUI_CLICK}, 1, "Change", 2,
			false};
	}
	if(m->page != OWNER_OPTIONS_CONTROLS && !m->staged) {
		out->change = n;
		items[n++] = (struct gutil_hint_item) {
			{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2,
			m->page == OWNER_OPTIONS_MINE ? "Game options" : "My options", 3,
			false};
	}
	out->leave = n;
	/* r20: every options page leaves with "Done" (Controls said "Back"). */
	items[n++] = (struct gutil_hint_item) {{IB_INVENTORY}, 1, "Done", 0, true};
	if(!gutil_hint_row_layout_locked(f, l->safe, l->split,
									 GUTIL_HINT_ALIGN_CENTRE, items, n, legends,
									 &out->row))
		out->row.count = 0;
	/* gutil_hint_row keeps `label` pointers into items[]: they are string
	 * literals, so the row stays valid after this frame's array is gone. */
}

static int owner_hint_hit(const struct owner_hints* hints, float px, float py) {
	if(!hints->row.count)
		return OWNER_HIT_NONE;
	int item = gutil_hint_row_hit(&hints->row, px, py);
	if(item < 0)
		return OWNER_HIT_NONE;
	if(item == hints->leave)
		return OWNER_HIT_LEAVE;
	if(item == hints->change)
		return OWNER_HIT_SWITCH;
	return OWNER_HIT_NONE;
}

/* ---- open / change / leave ---------------------------------------------- */

static int owner_first_enabled(unsigned owner, const struct owner_menu* m) {
	for(int k = 0; k < owner_cell_count(m->page); k++)
		if(owner_cell_enabled(owner, m, k))
			return k;
	return 0;
}

static void owner_show(unsigned owner, struct owner_menu* m,
					   enum owner_options_page page, int selected) {
	m->page = page;
	m->selected = selected;
	if(!owner_cell_enabled(owner, m, m->selected))
		m->selected = owner_first_enabled(owner, m);
	m->focus = (struct gutil_menu_focus) {.initialized = true};
	m->origin = GUTIL_MENU_ORIGIN_DEFAULT;
	m->rest = OWNER_HIT_NONE;
}

void screen_owner_options_open(unsigned owner) {
	if(owner >= INPUT_LOCAL_PLAYERS)
		return;
	struct owner_menu* m = &owner_menus[owner];
	*m = (struct owner_menu) {.open = true, .draft = input_owner_prefs(owner)};
	screen_options_shared_refresh();
	owner_show(owner, m, OWNER_OPTIONS_MINE, MY_SPEED);
}

/* The Game options page is being left by Player 1: its volume sliders are
 * saved now (Beta saves a slider on Done). False = the write failed; the
 * volumes are back at the file's values and the page says so. */
static bool owner_sliders_saved(unsigned owner, struct owner_menu* m) {
	if(owner != 0 || m->staged || screen_options_shared_commit())
		return true;
	m->save_failed = true;
	return false;
}

void screen_owner_options_close(unsigned owner) {
	if(owner >= INPUT_LOCAL_PLAYERS)
		return;
	/* Closed from outside (the pause went away): still never left for the
	 * world's teardown. A failure has already put the volumes back. */
	if(owner_menus[owner].open)
		(void)owner_sliders_saved(owner, &owner_menus[owner]);
	owner_menus[owner].open = false;
}

void screen_owner_options_resume_packs(unsigned owner) {
	if(owner >= INPUT_LOCAL_PLAYERS || !owner_menus[owner].open)
		return;
	/* A fresh rest: the press that left the list never acts here. */
	owner_show(owner, &owner_menus[owner], OWNER_OPTIONS_GAME, GAME_PACKS);
	owner_menus[owner].pointer_was = false;
	owner_menus[owner].pointer_available = false;
}
void screen_owner_options_resume_skins(unsigned owner) {
	if(owner >= INPUT_LOCAL_PLAYERS || !owner_menus[owner].open)
		return;
	/* A fresh rest: the press that left the picker never acts here. */
	owner_show(owner, &owner_menus[owner], OWNER_OPTIONS_MINE, MY_SKINS);
	owner_menus[owner].pointer_was = false;
	/* UIINTEG-FIX2: the return frame is drawn before this page's next update;
	 * never draw the cursor cached from before Skins (the Remote may have
	 * been lowered in the picker). The next update reads the pointer anew. */
	owner_menus[owner].pointer_available = false;
	owner_menus[owner].pointer_x = 0.0F;
	owner_menus[owner].pointer_y = 0.0F;
	owner_menus[owner].pointer_angle = 0.0F;
}

enum owner_options_page screen_owner_options_page(unsigned owner) {
	return owner < INPUT_LOCAL_PLAYERS ? owner_menus[owner].page
									   : OWNER_OPTIONS_MINE;
}

/* One owner's values -> that owner's keys -> the file, and only then in
 * force. On any failure the whole config tree is put back (this preserves
 * absent or malformed values and removes a `controls` object that dotset
 * created from nothing; the transactional config_save contract preserves or
 * recovers the prior disk file), and nothing is in force: live == file. */
static bool owner_commit(unsigned owner, const struct input_owner_prefs* draft) {
	JSON_Value* before = json_value_deep_copy(gstate.config_user.root);
	if(!before)
		return false;
	bool saved = input_owner_prefs_store(owner, draft)
		&& config_save(&gstate.config_user, "config.json");
	if(!saved) {
		json_value_free(gstate.config_user.root);
		gstate.config_user.root = before;
		return false;
	}
	json_value_free(before);
	/* config_save wrote the whole object, a pending volume included. */
	screen_options_shared_saved();
	return input_owner_prefs_set(owner, draft);
}

/* A personal switch changed in a pane: saved at once (Beta's
 * setOptionValue -> saveOptions). A failed write puts the old value back on
 * the page and in force, and the page says so. */
static void owner_draft_changed(unsigned owner, struct owner_menu* m) {
	m->save_failed = false;
	if(m->staged)
		return;
	if(!owner_commit(owner, &m->draft)) {
		m->draft = input_owner_prefs(owner);
		m->save_failed = true;
	}
}

static void owner_cycle_speed(struct input_owner_prefs* d) {
	d->look_sensitivity = d->look_sensitivity >= 5 ? 1
												   : d->look_sensitivity + 1;
}

static enum owner_options_result owner_leave(unsigned owner,
											 struct owner_menu* m) {
	if(m->page == OWNER_OPTIONS_CONTROLS && !m->staged) {
		owner_show(owner, m, OWNER_OPTIONS_MINE, MY_CONTROLS);
		audio_menu_event(MENU_SOUND_BACK, time_get());
		return OWNER_OPTIONS_STAY;
	}
	/* A failed slider save keeps the page up once, with the message and the
	 * old volumes; the next Done has nothing left to save and leaves. */
	if(!owner_sliders_saved(owner, m))
		return OWNER_OPTIONS_STAY;
	return OWNER_OPTIONS_DONE;
}

/* -/+ : My options <-> Game options. Leaving Game options saves its sliders;
 * a failed save keeps the page (see owner_leave). */
static void owner_switch(unsigned owner, struct owner_menu* m) {
	if(!owner_sliders_saved(owner, m))
		return;
	m->save_failed = false;
	owner_show(owner, m, m->page == OWNER_OPTIONS_MINE ? OWNER_OPTIONS_GAME
													   : OWNER_OPTIONS_MINE, 0);
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}

/* A volume slider cell, Player 1 only: `percent` is the new value. */
static void owner_volume(unsigned owner, struct owner_menu* m, int cell,
						 int percent) {
	if(screen_options_shared_volume(owner, game_setting(cell), percent)) {
		m->save_failed = false;
		audio_menu_event(MENU_SOUND_SELECT, time_get());
	}
}

static enum owner_options_result owner_activate(unsigned owner,
												struct owner_menu* m,
												int cell, bool pointed,
												const struct owner_layout* l) {
	struct input_owner_prefs* d = &m->draft;
	if(m->page == OWNER_OPTIONS_GAME) {
		if(cell == GAME_DONE)
			return owner_leave(owner, m);
		if(cell == GAME_SPLIT) {
			if(owner != 0 || !owner_sliders_saved(owner, m))
				return OWNER_OPTIONS_STAY;
			return OWNER_OPTIONS_SPLIT;
		}
		if(cell == GAME_PACKS) {
			/* UI-HANDSON 3: Player 1's pane list; the page stays open
			 * underneath and gets the focus back on this cell. */
			if(owner != 0 || !owner_sliders_saved(owner, m))
				return OWNER_OPTIONS_STAY;
			return OWNER_OPTIONS_PACKS;
		}
		if(game_slider(m, cell)) {
			/* With the pointer resting on it A puts the handle under the
			 * pointer (Beta's GuiSlider mapping); without one A is the old
			 * "+" button: up 5%, nothing at 100%. */
			int now = screen_options_shared_percent(game_setting(cell));
			int want = now + 5;
			if(pointed) {
				float t = (m->pointer_x - (float)(l->cells[cell].x + 8))
					/ (float)(l->cells[cell].w - 16);
				want = (int)(100.0F * (t < 0.0F ? 0.0F : t > 1.0F ? 1.0F : t)
							 + 0.5F);
			}
			owner_volume(owner, m, cell, want);
			return OWNER_OPTIONS_STAY;
		}
		enum options_shared_result r
			= screen_options_shared_change(owner, game_setting(cell));
		m->save_failed = r == OPTIONS_SHARED_SAVE_FAILED;
		if(r == OPTIONS_SHARED_CHANGED)
			audio_menu_event(MENU_SOUND_SELECT, time_get());
		return OWNER_OPTIONS_STAY;
	}
	if(m->page == OWNER_OPTIONS_CONTROLS) {
		if(cell == CT_DONE)
			return owner_leave(owner, m);
		if(cell == CT_INVERT)
			d->invert_look = !d->invert_look;
		else if(cell == CT_SPEED)
			owner_cycle_speed(d);
		else
			d->attack_assist = (d->attack_assist + 1) % 3;
	} else {
		if(cell == MY_DONE)
			return owner_leave(owner, m);
		if(cell == MY_CONTROLS) {
			owner_show(owner, m, OWNER_OPTIONS_CONTROLS, CT_INVERT);
			audio_menu_event(MENU_SOUND_SECTION, time_get());
			return OWNER_OPTIONS_STAY;
		}
		if(cell == MY_SKINS) /* UI card 07: local_pause opens the picker */
			return OWNER_OPTIONS_SKINS;
		if(cell == MY_SPEED)
			owner_cycle_speed(d);
		else if(cell == MY_INVERT)
			d->invert_look = !d->invert_look;
		else if(cell == MY_HINTS)
			d->button_hints = (d->button_hints + 1) % INPUT_HINTS_COUNT;
		else
			return OWNER_OPTIONS_STAY;
	}
	owner_draft_changed(owner, m);
	audio_menu_event(MENU_SOUND_SELECT, time_get());
	return OWNER_OPTIONS_STAY;
}

/* The nearest enabled cell in a direction; the highlight stays put when
 * there is none. Up/Down prefer the same column, then the row's other one. */
static int owner_step(unsigned owner, const struct owner_menu* m,
					  const struct owner_layout* l, int dx, int dy) {
	int cols = l->cols, row = m->selected / cols, col = m->selected % cols;
	int rows = (l->count + cols - 1) / cols;
	if(dx) {
		int next = row * cols + col + dx;
		if(col + dx >= 0 && col + dx < cols && next < l->count
		   && owner_cell_enabled(owner, m, next))
			return next;
		return m->selected;
	}
	for(int r = row + dy; r >= 0 && r < rows; r += dy)
		for(int k = 0; k < cols; k++) {
			int next = r * cols + (k ? cols - 1 - col : col);
			if(next < l->count && owner_cell_enabled(owner, m, next))
				return next;
		}
	return m->selected;
}

enum owner_options_result
screen_owner_options_update(unsigned owner, const struct input_player_frame* f,
							int x, int y, int w, int h) {
	if(owner >= INPUT_LOCAL_PLAYERS || !f || !owner_menus[owner].open)
		return OWNER_OPTIONS_STAY;
	struct owner_menu* m = &owner_menus[owner];
	/* In a pane the page always shows what is in force: every change is
	 * saved (or refused) in its own frame, and the attack assist a guest only
	 * follows may move while the page is open. */
	if(!m->staged)
		m->draft = input_owner_prefs(owner);
	struct owner_layout l;
	owner_layout(m->page, owner_pane(owner, h), 0, 0, w, h, &l);
	struct owner_hints hints;
	owner_hints(owner, m, f, &l, &hints);
	float px, py, angle;
	m->pointer_available = input_owner_pointer(f, x, y, w, h, &px, &py, &angle);
	if(m->pointer_available) {
		m->pointer_x = px;
		m->pointer_y = py;
		m->pointer_angle = angle;
	}
	bool up = f->pressed[IB_GUI_UP], down = f->pressed[IB_GUI_DOWN];
	bool left = f->pressed[IB_GUI_LEFT], right = f->pressed[IB_GUI_RIGHT];
	bool direction = up || down || left || right;
	bool click = f->pressed[IB_GUI_CLICK];
	bool pointer_owns = gutil_menu_pointer_focus(&m->focus,
		m->pointer_available, px, py, direction);
	/* What the pointer is on: a cell, a hint cell, or nothing. */
	int hovered = OWNER_HIT_NONE, hit = OWNER_HIT_NONE;
	if(m->pointer_available) {
		for(int k = 0; k < l.count; k++) {
			struct gutil_button_bounds b = {l.cells[k].x, l.cells[k].y,
				l.cells[k].w, l.cells[k].h};
			if(gutil_button_hit(&b, px, py)) {
				hovered = k;
				break;
			}
		}
		hit = hovered != OWNER_HIT_NONE ? hovered
										: owner_hint_hit(&hints, px, py);
	}
	/* The pointer rule (round 2, P1-1; maintainer 2026-11-19 21:11). With the
	 * pointer ON screen a fresh A acts only on what the pointer has RESTED on
	 * since the frame before - a cell that can be changed, or a hint cell -
	 * and with no direction held. Over blank space, a disabled cell, or in
	 * the frame the pointer appears or is lost, the press does nothing. With
	 * the pointer OFF screen the D-pad's highlight and A work. */
	int rested = m->pointer_was && m->pointer_available ? m->rest
														: OWNER_HIT_NONE;
	bool pointer_edge = m->pointer_was != m->pointer_available;
	m->rest = hit;
	m->pointer_was = m->pointer_available;
	if(hovered != OWNER_HIT_NONE && pointer_owns
	   && owner_cell_enabled(owner, m, hovered)) {
		if(hovered != m->selected)
			audio_menu_event(MENU_SOUND_FOCUS, time_get());
		m->selected = hovered;
		m->origin = GUTIL_MENU_ORIGIN_POINTER;
	}
	if(direction) {
		/* Left/Right on a volume slider Player 1 may change: the old 5%
		 * stepping, clamped (P2-5). Everywhere else the highlight moves. */
		if((left || right) && game_slider(m, m->selected)
		   && owner_cell_enabled(owner, m, m->selected)) {
			owner_volume(owner, m, m->selected,
				screen_options_shared_percent(game_setting(m->selected))
					+ 5 * (right - left));
		} else {
			int next = owner_step(owner, m, &l, right - left,
								  left || right ? 0 : down - up);
			if(next != m->selected)
				audio_menu_event(MENU_SOUND_FOCUS, time_get());
			m->selected = next;
		}
		m->origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}
	if(click) {
		/* Every activation edge is consumed, whatever it did. */
		if(pointer_edge || direction)
			return OWNER_OPTIONS_STAY;
		if(!m->pointer_available) {
			if(owner_cell_enabled(owner, m, m->selected))
				return owner_activate(owner, m, m->selected, false, &l);
			return OWNER_OPTIONS_STAY;
		}
		if(hit == OWNER_HIT_NONE || rested != hit)
			return OWNER_OPTIONS_STAY;
		if(hit == OWNER_HIT_LEAVE)
			return owner_leave(owner, m);
		if(hit == OWNER_HIT_SWITCH) {
			owner_switch(owner, m);
			return OWNER_OPTIONS_STAY;
		}
		if(!owner_cell_enabled(owner, m, hit))
			return OWNER_OPTIONS_STAY;
		m->selected = hit;
		m->origin = GUTIL_MENU_ORIGIN_POINTER;
		return owner_activate(owner, m, hit, true, &l);
	}
	if(direction)
		return OWNER_OPTIONS_STAY;
	if(m->page != OWNER_OPTIONS_CONTROLS && !m->staged
	   && (f->pressed[IB_GUI_PREVIOUS] || f->pressed[IB_GUI_PAGE])) {
		owner_switch(owner, m);
		return OWNER_OPTIONS_STAY;
	}
	if(f->pressed[IB_HOME] || f->pressed[IB_GUI_CLICK_ALT]
	   || f->pressed[IB_INVENTORY])
		return owner_leave(owner, m);
	return OWNER_OPTIONS_STAY;
}

/* ---- drawing -------------------------------------------------------------- */

static struct gutil_button_bounds owner_bounds(struct menu_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.w, r.h};
}

static void owner_text_right(int right, int y, const char* text, uint8_t r,
							 uint8_t g, uint8_t b) {
	int size = 8 * GFX_GUI_SCALE;
	gutil_text_rgb(right - gutil_font_width(text, size), y, text, size, true, r,
				   g, b);
}

void screen_owner_options_render(unsigned owner,
								 const struct input_player_frame* f, int x,
								 int y, int w, int h) {
	if(owner >= INPUT_LOCAL_PLAYERS || !owner_menus[owner].open || w <= 0
	   || h <= 0)
		return;
	const struct owner_menu* m = &owner_menus[owner];
	struct owner_layout l;
	owner_layout(m->page, owner_pane(owner, h), x, y, w, h, &l);
	struct gutil_button_bounds card = owner_bounds(l.card);
	struct gutil_button_bounds title = owner_bounds(l.title);
	gutil_light_card(&card);
	bool controls = m->page == OWNER_OPTIONS_CONTROLS;
	int text_y = l.title.y + (l.title.h - 8 * GFX_GUI_SCALE) / 2;
	int right = l.title.x + l.title.w - 3 * GFX_GUI_SCALE;
	enum input_category category = f ? f->category : INPUT_CAT_NONE;
	/* A pane's failed write: said plainly in the title strip, where the
	 * player's name was (there is no free row under a pane's card). The old
	 * value is already back on the page and in force. */
	const char* pane_error = m->save_failed && !m->staged
		? "Could not save - not changed" : NULL;
	if(controls && !l.split) {
		/* r20-fable-controls.png: the whole strip, then the pad's light
		 * badge (the Game menu's) over its right end, the pad's name under
		 * the strip in the box's dark ink. */
		enum controller_picture picture
			= controller_picture_of((struct input_device) {0}, category);
		r20_strip(&title, "Controls", NULL, 0, 0, 0);
		struct gutil_button_bounds badge = owner_bounds(l.badge);
		gutil_light_card(&badge);
		int ph = l.badge.h - 12;
		int pw = gutil_controller_picture_width(picture, ph);
		gutil_controller_picture(l.badge.x + (l.badge.w - pw) / 2,
								 l.badge.y + (l.badge.h - ph) / 2, pw, ph,
								 picture);
		r20_text_ink(l.note.x, l.note.y, controller_family_name(category),
					 8 * GFX_GUI_SCALE);
	} else if(controls) {
		/* A pane's Controls page (no r20 picture): the pad's picture closes
		 * the strip; the strip ends before it. */
		enum controller_picture picture
			= controller_picture_of((struct input_device) {0}, category);
		int ph = l.title.h + 2 * GFX_GUI_SCALE;
		int pw = gutil_controller_picture_width(picture, ph);
		title.width -= pw + 2 * GFX_GUI_SCALE;
		gutil_title_strip(&title, "Controls");
		gutil_controller_picture(l.title.x + l.title.w - pw,
								 l.title.y - GFX_GUI_SCALE, pw, ph, picture);
		right = title.x + title.width - 3 * GFX_GUI_SCALE;
		if(pane_error)
			owner_text_right(right, text_y, pane_error, 0xFF, 0x60, 0x60);
		else
			owner_text_right(right, text_y, owner ? "Player 2" : "Player 1",
							 R20_PALE, R20_PALE, R20_PALE);
		r20_text_ink(l.note.x, l.note.y, controller_family_name(category),
					 8 * GFX_GUI_SCALE);
	} else if(m->page == OWNER_OPTIONS_MINE) {
		/* r20-fable-options-split.png: "My options" + the player, quiet. */
		if(pane_error)
			r20_strip(&title, "My options", pane_error, 0xFF, 0x60, 0x60);
		else
			r20_strip(&title, "My options", owner ? "Player 2" : "Player 1",
					  R20_PALE, R20_PALE, R20_PALE);
	} else {
		if(pane_error)
			r20_strip(&title, "Game options", pane_error, 0xFF, 0x60, 0x60);
		else
			r20_strip(&title, "Game options",
					  owner != 0 ? "Only Player 1 can change" : NULL, R20_PALE,
					  R20_PALE, R20_PALE);
	}
	for(int k = 0; k < l.count; k++) {
		char label[64];
		owner_cell_label(m, k, l.cells[k].w - 6 * GFX_GUI_SCALE, label,
						 sizeof(label));
		struct gutil_button_bounds b = owner_bounds(l.cells[k]);
		/* Cells of any width (444 px is over gutil_menu_row_draw's 200
		 * units, 218 px is an odd count): the pack's button row. */
		r20_keycap(&b, label, 8 * GFX_GUI_SCALE,
				   owner_cell_enabled(owner, m, k), m->selected == k, 0);
	}
	if(m->save_failed && m->staged) {
		/* A white caption above the box (the Options page's helper place):
		 * the hearts start 10 px under the r20 box. */
		const char* say
			= "Could not save. Press Back again to leave without saving";
		gutil_text_rgb(l.card.x + (l.card.w - gutil_font_width(say, 14)) / 2,
					   l.card.y - 16, say, 14, true, 0xFF, 0xFF, 0xFF);
	}
	if(f) {
		struct owner_hints hints;
		owner_hints(owner, m, f, &l, &hints);
		if(hints.row.count)
			gutil_hint_row_draw(&hints.row);
	}
	if(m->pointer_available) {
		int size = m->staged ? 48 * gfx_height() / 480 : 48 * GFX_GUI_SCALE;
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(m->pointer_x + x, m->pointer_y + y,
							 glm_rad(m->pointer_angle), 0, 0, 256, 256, size,
							 size);
	}
}

/* ==== The full-screen Controls screen (Options -> Controls, Player 1) ====== */

static bool controller_commit(const struct input_owner_prefs* draft) {
	/* Player 1's keys only; the whole tree is put back on failure. */
	return owner_commit(0, draft);
}

static void controller_leave(void) {
	struct owner_menu* m = &owner_menus[0];
	/* Second Back after a failed save: discard the draft and leave. The
	 * failed controller_commit already restored the config tree and never
	 * applied the live values, so nothing is left to undo. Any value edit
	 * clears save_failed and so re-arms the save-on-Back path. Without this a
	 * card that keeps refusing writes traps the player here. */
	if(m->save_failed || controller_commit(&m->draft)) {
		m->open = false;
		screen_set(&screen_options);
	} else
		m->save_failed = true;
}

static void screen_controller_settings_reset(struct screen* s, int width,
											 int height) {
	s->render_world = screen_options_from_pause();
	(void)width;
	(void)height;
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	input_pointer_enable(true);
	struct owner_menu* m = &owner_menus[0];
	*m = (struct owner_menu) {.open = true, .staged = true,
		.draft = input_owner_prefs(0)};
	owner_show(0, m, OWNER_OPTIONS_CONTROLS, CT_INVERT);
	m->focus = (struct gutil_menu_focus) {0};
}

/* The global screens read Player 1 through input_pressed / input_pointer;
 * the pane engine takes an owner frame. Same buttons, one adapter. */
static void controller_frame(struct input_player_frame* f) {
	static const enum input_button used[] = {IB_GUI_UP, IB_GUI_DOWN,
		IB_GUI_LEFT, IB_GUI_RIGHT, IB_GUI_CLICK, IB_GUI_CLICK_ALT, IB_HOME,
		IB_INVENTORY};
	input_prompt_frame(0, f);
	f->connected = true;
	memset(f->pressed, 0, sizeof(f->pressed));
	memset(f->down, 0, sizeof(f->down));
	for(size_t k = 0; k < sizeof(used) / sizeof(used[0]); k++) {
		f->pressed[used[k]] = input_pressed(used[k]);
		f->down[used[k]] = input_held(used[k]);
	}
	f->pointer_normalized = false;
	f->pointer_valid = input_pointer(&f->pointer_x, &f->pointer_y,
									 &f->pointer_angle);
}

static void screen_controller_settings_update(struct screen* s, float dt) {
	(void)s;
	(void)dt;
	struct input_player_frame f;
	controller_frame(&f);
	if(screen_owner_options_update(0, &f, 0, 0, gfx_width(), gfx_height())
	   == OWNER_OPTIONS_DONE) {
		audio_menu_event(MENU_SOUND_BACK, time_get());
		controller_leave();
	}
}

static void screen_controller_settings_render2D(struct screen* s, int width,
												   int height) {
	(void)s;
	/* r20: in a world the world is dimmed (150) and Player 1's hearts and
	 * hotbar stay visible under the box (display only). */
	if(screen_options_from_pause())
		fep_fill(fep_rect(0, 0, width, height), 0, 0, 0, 150);
	else if(!fep_backdrop(width, height, FEP_BACKDROP_WASH_MENU))
		gutil_bg();
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	screen_owner_options_render(0, &prompts, 0, 0, width, height);
	/* The r20 box ends at row 353: above the hearts row (363). The menu HUD
	 * draws no air bubbles, so nothing of it is under the box. */
	if(screen_options_from_pause() && screen_ingame.menu_hud
	   && screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_NONE)
		screen_ingame.menu_hud(&gstate.players[0], width, height);
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Target ids: Invert 0, Look speed 1, Attack assist 2, Done 3. */
bool screen_controller_settings_test_target_rect(
	int target, struct gutil_button_bounds* out) {
	struct owner_layout l;
	owner_layout(OWNER_OPTIONS_CONTROLS, MENU_PANE_FULL, 0, 0, gfx_width(),
				 gfx_height(), &l);
	bool ok = target >= 0 && target < CT_COUNT;
	if(out)
		*out = ok ? owner_bounds(l.cells[target])
				  : (struct gutil_button_bounds) {0};
	return ok;
}
int screen_controller_settings_test_focus(void) {
	return owner_menus[0].selected;
}
/* The PC capture harness (tests/ui_capture_lane2.inc): light a row. */
void screen_controller_settings_test_focus_set(int target) {
	if(target >= 0 && target < CT_COUNT)
		owner_menus[0].selected = target;
}
bool screen_controller_settings_test_target_enabled(int target) {
	return owner_cell_enabled(0, &owner_menus[0], target);
}
int screen_controller_settings_test_sensitivity(void) {
	return owner_menus[0].draft.look_sensitivity;
}
bool screen_controller_settings_test_inverted(void) {
	return owner_menus[0].draft.invert_look;
}
int screen_controller_settings_test_assist(void) {
	return owner_menus[0].draft.attack_assist;
}
bool screen_controller_settings_test_save_failed(void) {
	return owner_menus[0].save_failed;
}
bool screen_owner_options_test_layout(enum owner_options_page page, int x,
									  int y, int w, int h,
									  struct gutil_button_bounds* card,
									  struct gutil_button_bounds* cells,
									  int* count) {
	struct owner_layout l;
	/* The test names the pane by its raster row: y 0 = the top pane (Player
	 * 1), y > 0 = the bottom pane (Player 2); 480 rows = full screen. */
	owner_layout(page, h >= 480 ? MENU_PANE_FULL
						: y > 0 ? MENU_PANE_BOTTOM : MENU_PANE_TOP,
				 x, y, w, h, &l);
	if(card)
		*card = owner_bounds(l.card);
	for(int k = 0; cells && k < l.count; k++)
		cells[k] = owner_bounds(l.cells[k]);
	if(count)
		*count = l.count;
	return l.count > 0;
}
bool screen_owner_options_test_save_failed(unsigned owner) {
	return owner < INPUT_LOCAL_PLAYERS && owner_menus[owner].save_failed;
}
int screen_owner_options_test_focus(unsigned owner) {
	return owner < INPUT_LOCAL_PLAYERS ? owner_menus[owner].selected : -1;
}
bool screen_owner_options_test_enabled(unsigned owner, int cell) {
	return owner < INPUT_LOCAL_PLAYERS
		&& owner_cell_enabled(owner, &owner_menus[owner], cell);
}
/* True when the page would draw its cursor (the sprite at the cached
 * pointer position) on the next render. */
bool screen_owner_options_test_cursor(unsigned owner) {
	return owner < INPUT_LOCAL_PLAYERS && owner_menus[owner].pointer_available;
}
struct input_owner_prefs screen_owner_options_test_draft(unsigned owner) {
	return owner < INPUT_LOCAL_PLAYERS ? owner_menus[owner].draft
									   : input_owner_prefs_default();
}
#endif

struct screen screen_controller_settings = {
	.reset = screen_controller_settings_reset,
	.update = screen_controller_settings_update,
	.render2D = screen_controller_settings_render2D,
	.render3D = NULL,
	.render_world = false,
};
