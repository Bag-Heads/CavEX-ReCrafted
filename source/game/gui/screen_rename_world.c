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

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <m-lib/m-string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/level_archive.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "frontend_presentation.h"
#include "../game_state.h"
#include "screen.h"
#include "widget_osk.h"
#include "screen_world_editor.h" /* UI card 04 */

/* Beta GuiRenameWorld [740c583]: title "Rename World" at h/4-60+20
 * (0xFFFFFF), "Enter world name" label (0xA0A0A0) at (w/2-100, 47), ONE
 * field (w/2-100, y=60, 200x20, max 32) prefilled with the world's
 * CURRENT LevelName and focused, Rename (h/4+96+12) + Cancel (h/4+120+12)
 * buttons. Rename.enabled = getText().TRIM().length() > 0 -- note the
 * trim, unlike the create dialog's raw length. actionPerformed(0) calls
 * renameWorld(folder, text.trim()): the SAVED name is TRIMMED and the
 * FOLDER does not change (level.dat's LevelName is rewritten in place).
 * '\r' presses Rename; Cancel returns to the parent.
 *
 * ADAPTED (carve-out #2): the on-screen keyboard. DESIGN-BUILD 11-22 wave 2:
 * Rename is the SAME world-name editor as Create's (r21 "worldname", the r20
 * keyboard: OSK_FRONT_PROFILE_NAME20) with the strip "Rename world" and the
 * commit key "Rename". The name is edited at its end, as Beta's field is with
 * a pad (no caret keys). OSK cells and physical typing share the frontend
 * mutator. Native length, trim, folder and save semantics stay above; Cancel
 * and physical ESC return without saving. Unlike Create there is no default
 * name: a name that trims to nothing keeps the Rename key dark (Beta's
 * Rename.enabled rule). */

#define RWORLD_NAME_MAX 32 /* [740c583 GuiRenameWorld.initGui] */

static char rename_folder_path[512]; /* the world DIRECTORY (unchanged) */
static char name_buf[RWORLD_NAME_MAX + 4];
static char prefill_buf[RWORLD_NAME_MAX + 4];
static struct osk_frontend osk;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;
static bool rename_latch;
static bool rename_failed;

void screen_rename_world_setup(const char* directory_path,
							   const char* current_name) {
	assert(directory_path && current_name);
	snprintf(rename_folder_path, sizeof(rename_folder_path), "%s",
			 directory_path);
	/* prefill = the CURRENT LevelName [740c583 GuiRenameWorld.initGui ->
	 * getWorldInfo().getWorldName()]; the caller passes the resolved row
	 * name. Truncated to the field max like any typed content. */
	snprintf(prefill_buf, sizeof(prefill_buf), "%.32s", current_name);
}

/* The rename operation [740c583 ISaveFormat.renameWorld]: rewrite
 * level.dat's LevelName IN PLACE (trimmed); the folder never changes.
 * Exposed for the env test. */
bool screen_rworld_apply(const char* directory_path, const char* new_name) {
	assert(directory_path && new_name);

	char trimmed[64];
	screen_cworld_java_trim(new_name, trimmed, sizeof(trimmed));
	if(!trimmed[0])
		return false; /* the enable rule already guards; belt-and-braces */

	string_t dir;
	string_init_set_str(dir, directory_path);
	struct level_archive la;
	if(!level_archive_create(&la, dir)) {
		string_clear(dir);
		return false;
	}
	string_clear(dir);

	bool ok = level_archive_write(&la, LEVEL_NAME, trimmed)
		&& level_archive_save(&la);
	level_archive_discard(&la);
	return ok;
}

static void screen_rworld_reset(struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;
	assert(rename_folder_path[0]); /* setup() must precede screen_set */
	input_pointer_enable(true);
	input_text_enable(true);

	snprintf(name_buf, sizeof(name_buf), "%s", prefill_buf);
	osk_frontend_reset(&osk, name_buf, sizeof(name_buf), RWORLD_NAME_MAX, 0, false);
	/* The commit key reads "Rename" (bA-astra-rename.png; lead, R-UI04a
	 * P2-4). Every other caller of the shared keyboard keeps "Done". */
	osk_frontend_set_done_label(&osk, "Rename");
	osk_frontend_set_profile(&osk, OSK_FRONT_PROFILE_NAME20);
	rename_latch = false;
	pointer_available = false;
	rename_failed = false;
}

static void rworld_leave(struct screen* to) {
	input_text_enable(false);
	rename_folder_path[0] = 0;
	screen_set(to);
}

static bool rworld_enabled(void) {
	/* Rename.enabled = trim(text).length > 0 [740c583 GuiRenameWorld
	 * .keyTyped] */
	char trimmed[64];
	screen_cworld_java_trim(name_buf, trimmed, sizeof(trimmed));
	return trimmed[0] != 0;
}

static void rworld_try_rename(void) {
	if(rename_latch || !rworld_enabled())
		return;
	rename_latch = true;
	if(screen_rworld_apply(rename_folder_path, name_buf)) {
		rworld_leave(&screen_select_world);
	} else {
		fprintf(stderr, "[rworld] rename failed for %s\n",
				rename_folder_path);
		rename_latch = false; /* stay, retryable */
		rename_failed = true;
	}
}

/* The frontend keyboard owns all visible action rectangles; Done retains
 * this screen's real trim/save operation, Cancel changes neither name nor folder. */
static void screen_rworld_update(struct screen* s, float dt) {
	(void)s; (void)dt;
	bool was_valid = osk.rest.valid;
	pointer_available = input_pointer(&pointer_x,&pointer_y,&pointer_angle);
	struct input_player_frame scratch;
	enum osk_event ev=osk_frontend_update_owned(&osk,gfx_width(),gfx_height(),
		osk_frontend_input_frame(&scratch),true,pointer_available,pointer_x,pointer_y,true,rworld_enabled());
	/* THE POINTER RULE, case 4 (R-UI04a P2-2): the frame the pointer is LOST
	 * ends the one highlight on the safe answer, Back (it writes nothing),
	 * never on the Rename key that commits -- whatever else the frame
	 * carried, a D-pad press included. The keyboard already refuses A on
	 * that frame and on the frame the pointer comes back. */
	if(was_valid && !osk.rest.valid) {
		osk.target = OSK_FRONT_CANCEL;
		osk.origin = GUTIL_MENU_ORIGIN_DEFAULT;
	}
	if(ev==OSK_EV_DONE) rworld_try_rename();
	else if(ev==OSK_EV_CANCEL) rworld_leave(&screen_select_world);
	else if(ev==OSK_EV_CHANGED) rename_failed=false;
	/* OSK_EV_NEXT is inert: Rename has only one field. */
}
/* A bare Remote cannot own gameplay input, so it has no player frame.
 * Keep this editor's presentation useful before assignment as well. Resolve
 * the Remote's configured bindings; never advertise a Nunchuk-only button. */
static void rworld_prompt_frame(struct input_player_frame* prompts) {
	input_prompt_frame(0, prompts);
	if(prompts->category != INPUT_CAT_NONE || prompts->glyphs[IB_GUI_CLICK] >= 0)
		return;
	prompts->category = INPUT_CAT_WIIMOTE;
	static const struct { enum input_button role; const char* key; } bindings[] = {
		{IB_GUI_CLICK, "input.gui_click"},
		{IB_GUI_PREVIOUS, "input.gui_previous"},
		{IB_GUI_PAGE, "input.gui_page"},
		{IB_GUI_CLICK_ALT, "input.gui_click_alt"},
		{IB_INVENTORY, "input.inventory"},
		{IB_GUI_QUICK_MOVE, "input.gui_quick_move"},
	};
	for(size_t k = 0; k < sizeof(bindings) / sizeof(bindings[0]); k++) {
		int keys[INPUT_BINDINGS_PER_ACTION];
		size_t count = INPUT_BINDINGS_PER_ACTION;
		if(config_read_int_array(&gstate.config_user, bindings[k].key, keys, &count))
			prompts->glyphs[bindings[k].role]
				= input_glyph_binding(prompts->category, keys, count);
	}
}

static void screen_rworld_render2D(struct screen* s,int width,int height) {
	(void)s;
	if(!fep_backdrop(width,height,FEP_BACKDROP_WASH_MENU)) gutil_bg();
	struct input_player_frame prompts; rworld_prompt_frame(&prompts);
	/* Cancel (Back) changes neither the name nor the folder; a failed write
	 * keeps the editor up and says so. */
	screen_world_editor_draw20(&osk, width, height, "Rename world", NULL,
		rworld_enabled(),
		rename_failed ? "Could not rename this world. Try again." : NULL,
		&prompts);
	if(pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(pointer_x,pointer_y,glm_rad(pointer_angle),0,0,256,256,48*GFX_GUI_SCALE,48*GFX_GUI_SCALE);
	}
}

/* Test hook (test_ui_lock_world_forms): the live keyboard, read-only. */
const struct osk_frontend* screen_rworld_test_osk(void) {
	return &osk;
}

struct screen screen_rename_world = {
	.reset = screen_rworld_reset,
	.update = screen_rworld_update,
	.render2D = screen_rworld_render2D,
	.render3D = NULL,
	.render_world = false,
};
