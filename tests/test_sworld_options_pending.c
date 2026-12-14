/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Deterministic RED->GREEN regression test for the real-Wii menus_dwell FAIL
	(`walker_skip_unjustified`, np_rows=60, np_skipped=0x2):
	  When Select World re-enters with many worlds (e.g. returning from Create
	  World with a remembered world past resolve_cursor), opening World options
	  while the selected row is still WORLD_ROW_PENDING must resolve that one
	  selected row on demand so Rename is enabled for valid worlds, still
	  disabled for genuinely unreadable worlds, and never double-opens any row
	  when the budgeted sweep subsequently finishes.
*/

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define RMDIR(p) _rmdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define RMDIR(p) rmdir(p)
#endif

#include <m-lib/m-string.h>

#include "config.h"
#include "game/game_state.h"
#include "game/gui/play_session.h"
#include "game/gui/screen.h"
#include "network/level_archive.h"
#include "parson/parson.h"
#include "platform/audio.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "support/test_fixture_dir.h"

/* ---- Linker-wrapped input / gfx / audio doubles ------------------------ */
static bool s_edge[IB_COUNT];
static bool s_held[IB_COUNT];

int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_input_pointer_enable(bool enable) { (void)enable; }
bool __wrap_input_held(enum input_button b) { return s_held[b]; }
bool __wrap_input_pressed(enum input_button b) { return s_edge[b]; }
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	(void)x; (void)y; (void)angle;
	return false;
}
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	(void)player;
	if(f)
		memset(f, 0, sizeof(*f));
}
void __wrap_audio_play_ui(uint16_t s, float v, float p) {
	(void)s; (void)v; (void)p;
}

static void step_frame(int press_btn) {
	memset(s_edge, 0, sizeof(s_edge));
	memset(s_held, 0, sizeof(s_held));
	if(press_btn >= 0 && press_btn < IB_COUNT) {
		s_edge[press_btn] = true;
		s_held[press_btn] = true;
	}
	screen_select_world.update(&screen_select_world, 1.0F / 60.0F);
}

static void remove_world_dir(const char* dir) {
	char p[320];
	snprintf(p, sizeof(p), "%.300s/level.dat", dir);
	remove(p);
	snprintf(p, sizeof(p), "%.300s/level.dat_new", dir);
	remove(p);
	snprintf(p, sizeof(p), "%.300s/level.dat_old", dir);
	remove(p);
	snprintf(p, sizeof(p), "%.300s/region", dir);
	RMDIR(p);
	RMDIR(dir);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);

	char saves_root[128];
	test_fixture_dir("test_sworld_opt_pending", saves_root, sizeof(saves_root));
	MKDIR(saves_root);

	/* Build 20 valid worlds ("World_01" .. "World_20") plus 1 unreadable world
	 * ("Z_Broken"). With gui.world_list_resolve_per_frame = 2, remembering
	 * "World_18" places it far past resolve_cursor=0 on screen_sworld_reset(),
	 * mirroring returning from Create World on a 60-world Wii SD card. */
	const int N_VALID = 20;
	for(int i = 1; i <= N_VALID; i++) {
		char dir[256];
		snprintf(dir, sizeof(dir), "%s/World_%02d", saves_root, i);
		MKDIR(dir);
		char reg[280];
		snprintf(reg, sizeof(reg), "%s/region", dir);
		MKDIR(reg);

		string_t sp;
		string_init_set_str(sp, dir);
		struct level_archive la;
		vec3 spawn = {8.0F, 70.0F, 8.0F};
		assert(level_archive_create_new(&la, sp, (int64_t)(100 + i), spawn));
		level_archive_destroy(&la);
		string_clear(sp);
	}
	char broken_dir[256];
	snprintf(broken_dir, sizeof(broken_dir), "%s/Z_Broken", saves_root);
	MKDIR(broken_dir);

	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	config_set_string(&gstate.config_user, "paths.worlds", saves_root);
	config_set_int(&gstate.config_user, "gui.world_list_resolve_per_frame", 2);

	/* --- Case 1: Valid world still WORLD_ROW_PENDING when Options opens --- */
	play_session_remember_world("World_18");
	screen_sworld_test_reset(640, 480);
	assert(screen_sworld_test_row_count() == (size_t)(N_VALID + 1));
	assert(screen_sworld_test_pending() == (size_t)(N_VALID + 1));
	assert(screen_sworld_test_archive_opens() == 0);

	/* Navigate straight to World options... (few frames: World_18 is still
	 * WORLD_ROW_PENDING because resolve_cursor only advanced ~4 rows). */
	int guard = 0;
	while(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_OPTIONS
		  && guard++ < 12) {
		step_frame(IB_GUI_RIGHT);
	}
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	assert(screen_sworld_test_pending() > 0
		   && "test premise: list must still be mid-resolve when Options opens");

	/* Open World options modal (initially focuses Back). */
	step_frame(IB_GUI_CLICK);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_BACK);

	/* Walk UP twice inside the modal: Back -> Delete -> Rename.
	 * BEFORE FIX: modal_can_rename was latched false while WORLD_ROW_PENDING,
	 * so UP stops at Delete and NEVER reaches Rename!
	 * AFTER FIX: sworld_open_options resolves the selected pending row on
	 * demand so Rename is enabled and reachable immediately. */
	step_frame(IB_GUI_UP);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_DELETE);
	step_frame(IB_GUI_UP);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_RENAME
		   && "Rename must be enabled when opening World options on a valid pending row");

	/* Close modal with Close/Back button. */
	step_frame(IB_INVENTORY);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);

	/* Finish the remaining budgeted resolve sweep: every row must be opened
	 * EXACTLY ONCE (no double-open of World_18) and 0 rows left pending. */
	int sweep_guard = 0;
	while(screen_sworld_test_pending() > 0 && sweep_guard++ < 64) {
		step_frame(-1);
	}
	assert(screen_sworld_test_pending() == 0);
	assert(screen_sworld_test_archive_opens() == (size_t)(N_VALID + 1)
		   && "on-demand resolve must not double-open the row during budgeted sweep");

	/* --- Case 2: Unreadable world still WORLD_ROW_PENDING when Options opens --- */
	play_session_remember_world("Z_Broken");
	screen_sworld_test_reset(640, 480);
	assert(screen_sworld_test_pending() == (size_t)(N_VALID + 1));

	guard = 0;
	while(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_OPTIONS
		  && guard++ < 12) {
		step_frame(IB_GUI_RIGHT);
	}
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	step_frame(IB_GUI_CLICK);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_BACK);

	/* Walk UP twice: must reach Delete, and must NOT reach Rename! */
	step_frame(IB_GUI_UP);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_DELETE);
	step_frame(IB_GUI_UP);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_DELETE
		   && "Rename must remain disabled for a genuinely unreadable world");

	/* Close modal and finish the sweep: Z_Broken is the alphabetically LAST
	 * row and was already resolved on demand, exercising the done==0,
	 * advanced==true last-row sort boundary with zero double-opens. */
	step_frame(IB_INVENTORY);
	sweep_guard = 0;
	while(screen_sworld_test_pending() > 0 && sweep_guard++ < 64) {
		step_frame(-1);
	}
	assert(screen_sworld_test_pending() == 0);
	assert(screen_sworld_test_archive_opens() == (size_t)(N_VALID + 1));

	/* Clean up fixture */
	for(int i = 1; i <= N_VALID; i++) {
		char dir[256];
		snprintf(dir, sizeof(dir), "%s/World_%02d", saves_root, i);
		remove_world_dir(dir);
	}
	remove_world_dir(broken_dir);
	RMDIR(saves_root);

	puts("PASS test_sworld_options_pending: on-demand pending resolve enables Rename without double-open");
	return 0;
}
