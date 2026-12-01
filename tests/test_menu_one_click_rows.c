/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * ONE POINTER CLICK CHOOSES A LIST ROW (ui-build-1026 T01; evidence
 * tmp/jobs/design-hub-1024/investigate/REPORT.md items 1-2).
 *
 * Before T01 a Wii Remote pointer press on an unselected row of the Load world
 * list or the Texture packs list was a FOCUS_ONLY: the first click only moved
 * the highlight, a second click chose the row. This suite drives the REAL
 * screen_select_world / screen_texturepacks update() handlers through the REAL
 * PLATFORM_WII input.c with real IR pointer reports (the shared
 * test_frontend_no_pointer rig, included whole so every fixture, geometry
 * constant and observation hook is the one that suite already pins) and
 * asserts:
 *   1. Load (re-pinned by UI card 04, the locked Load tab has no Play
 *      button: A on the selected world plays it): the sprite MOVING onto a
 *      row selects it (the one highlight); A on the frame it arrives does
 *      nothing; ONE A once it has rested there plays THAT row.
 *   2. Packs: ONE click on a row selects it AND records it as the pending
 *      pick (Apply becomes live), and applies nothing; a second click
 *      applies nothing either.
 * The rig's own main() is renamed away; this file has its own sandbox
 * directory so it can run beside test_frontend_no_pointer under ctest -j.
 */
#define main frontend_no_pointer_suite_main
#include "test_frontend_no_pointer.c"
#undef main

#define OC_RUN_DIR "tmp_menu_one_click_rows_run"

static void case_load_one_click(bool remapped) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	const size_t rows = 3;
	fe_saves(rows);
	fe_attach(FE_REMOTE);
	fe_open(&screen_select_world);
	for(int f = 0; f < 8; f++)
		fe_step();
	assert(screen_sworld_test_row_count() == rows);
	size_t before = screen_sworld_test_list_selection();
	assert(before != 2 && "the fixture already selects row 2");

	/* The sprite arrives on row 2 with A on that same frame: the row is
	 * selected (the highlight follows the moving sprite), nothing plays. */
	fe_pointer(fe_load_cx(FE_LW_ROW(2)), fe_load_cy(FE_LW_ROW(2)));
	fe_tap(r.click);
	assert(fe_screen_sets == 0
		   && "A on the sprite's arrival frame played a world");
	fe_step();
	assert(screen_sworld_test_list_selection() == 2
		   && screen_sworld_test_focus() == FE_LW_ROW(2)
		   && "the sprite moving onto a Load row did not select it");

	/* Rested: ONE A plays row 2. */
	const char* dir2;
	assert(screen_sworld_test_row(2, NULL, &dir2, NULL, NULL, NULL) == FE_LW_ROW_OK);
	fe_tap(r.click);
	if(fe_screen_last != &screen_load_world)
		fprintf(stderr, "[load %s] rested on row 2, ONE A: sets %u focus %d\n",
				remapped ? "remapped" : "shipped", fe_screen_sets,
				screen_sworld_test_focus());
	assert(fe_screen_last == &screen_load_world
		   && !strcmp(play_session_world_dir(), dir2)
		   && "ONE A with the sprite rested on a Load row did not play it");
	fe_pointer_off();
	printf("PASS load (%s bindings): the sprite selects the row it moves "
		   "onto; A on the arrival frame does nothing; one A once rested "
		   "plays that row\n", remapped ? "remapped" : "shipped");
}

static void case_packs_one_click(bool remapped) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	char active_before[128];
	snprintf(active_before, sizeof(active_before), "%s",
			 config_read_string(&gstate.config_user, "paths.texturepack", ""));

	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(false);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(FE_LONG_LIST);
	assert(screen_texpacks_test_selection() == 0);
	assert(screen_texpacks_test_scroll() == 0);
	size_t pending_before = screen_texpacks_test_pending();
	assert(pending_before != 1 && "the fixture already picks row 1");

	fe_pointer(320.0F, (float)(FE_TP_ROW_TOP_PX(1) + FE_TP_ROW_ACTION_PX / 2));
	fe_step();
	fe_step();
	fe_tap(r.click);
	if(screen_texpacks_test_pending() != 1)
		fprintf(stderr, "[packs %s] after ONE click: selection %zu pending "
				"%zu\n", remapped ? "remapped" : "shipped",
				screen_texpacks_test_selection(),
				screen_texpacks_test_pending());
	assert(fe_screen_last == NULL && "a pack row click left the screen");
	/* r20 (DESIGN-BUILD 11-22): ONE click chooses the row AND uses the pack
	 * (the deferred switch is armed; there is no Apply button). */
	assert(screen_texpacks_test_selection() == 1
		   && screen_texpacks_test_pending() == 1
		   && "ONE pointer click on a pack row did not choose it");
	assert(screen_texpacks_busy()
		   && "ONE pointer click on a pack row did not start the pack switch");
	/* The switch fails headless (no host has the seeded folder): the pack in
	 * force is untouched and the screen comes back. */
	for(int f = 0; f < 5; f++)
		fe_step();
	assert(!screen_texpacks_busy());
	assert(!strcmp(config_read_string(&gstate.config_user, "paths.texturepack",
									  ""),
				   active_before)
		   && "a failed pack switch changed the pack in force");
	fe_pointer_off();
	fe_step();
	fe_tap(r.down);
	assert(screen_texpacks_test_selection() == 2
		   && "the screen stayed frozen after the pack switch ended");
	printf("PASS packs (%s bindings): one click chooses the pack and uses it "
		   "at once\n",
		   remapped ? "remapped" : "shipped");
}

/* POINTER-FOCUS, re-pinned by UI card 04 to THE POINTER RULE: the D-pad
 * moved the ring while the Remote was pointed AWAY; the player then aims at a
 * row. The arrival frame acts on nothing; once rested, A plays the row under
 * the sprite -- never the D-pad's row. A sprite that RESTED on row 2 while the
 * D-pad moved the ring to row 0 (checklist 1) still plays row 2. */
static void oc_load_ring_on_play(struct fe_roles r, size_t rows) {
	fe_saves(rows);
	fe_attach(FE_REMOTE);
	fe_open(&screen_select_world);
	for(int f = 0; f < 8; f++)
		fe_step();
	assert(screen_sworld_test_row_count() == rows);
	(void)r;
}

static void case_load_dpad_then_pointer_row(bool remapped) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	const size_t rows = 3;
	const char* dir2;

	/* Remote away, D-pad to row 1, aim at row 2: arrival A = nothing,
	 * rested A = row 2. */
	oc_load_ring_on_play(r, rows);
	fe_pointer_off();
	fe_step();
	fe_tap(r.down);
	assert(screen_sworld_test_focus() == FE_LW_ROW(1));
	fe_pointer(fe_load_cx(FE_LW_ROW(2)), fe_load_cy(FE_LW_ROW(2)));
	fe_tap(r.click);
	assert(fe_screen_sets == 0
		   && "A on the sprite's arrival frame acted (D-pad row or sprite row)");
	fe_tap(r.click);
	assert(screen_sworld_test_row(2, NULL, &dir2, NULL, NULL, NULL) == FE_LW_ROW_OK);
	assert(fe_screen_last == &screen_load_world
		   && !strcmp(play_session_world_dir(), dir2)
		   && "the rested sprite's row 2 did not play");
	fe_pointer_off();

	/* Checklist 1: the sprite RESTS on row 2, the D-pad moves the ring to
	 * row 1; A plays row 2 (only the rested target may act). An IR dropout
	 * on the way is a fresh return: the first A after it does nothing. */
	oc_load_ring_on_play(r, rows);
	fe_pointer(fe_load_cx(FE_LW_ROW(2)), fe_load_cy(FE_LW_ROW(2)));
	fe_step();
	fe_step();
	fe_tap(r.up);
	assert(screen_sworld_test_focus() == FE_LW_ROW(1));
	fe_flicker(3, true, fe_load_cx(FE_LW_ROW(2)), fe_load_cy(FE_LW_ROW(2)));
	fe_step();
	fe_tap(r.click);
	assert(fe_screen_last == &screen_load_world
		   && !strcmp(play_session_world_dir(), dir2)
		   && "A did not answer the rested sprite's row");
	fe_pointer_off();

	/* D-pad alone (no pointer at all): A plays the D-pad's row. */
	oc_load_ring_on_play(r, rows);
	fe_pointer_off();
	fe_step();
	fe_tap(r.down);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_load_world
		   && "the D-pad's row did not play without a pointer");
	printf("PASS load (%s bindings): after D-pad use the sprite's arrival "
		   "frame acts on nothing and the rested sprite's row plays; D-pad "
		   "alone plays the D-pad's row\n",
		   remapped ? "remapped" : "shipped");
}

static void case_packs_dpad_then_pointer_row(bool remapped) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	char active_before[128];
	snprintf(active_before, sizeof(active_before), "%s",
			 config_read_string(&gstate.config_user, "paths.texturepack", ""));
	float row2_y = (float)(FE_TP_ROW_TOP_PX(2) + FE_TP_ROW_ACTION_PX / 2);

	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(false);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(FE_LONG_LIST);
	fe_pointer_off();
	fe_step();
	/* D-pad only: row 1, A uses it; the highlight stays on the row (r20:
	 * there is no Apply button to take it). */
	fe_tap(r.down);
	fe_tap(r.click);
	assert(screen_texpacks_test_selection() == 1
		   && screen_texpacks_test_pending() == 1);
	assert(screen_texpacks_test_highlight() == FE_TP_ROW(1)
		   && "choosing a pack with the D-pad moved the highlight off its row");
	for(int f = 0; f < 5; f++)
		fe_step();

	/* THE POINTER-FOCUS CASE: aim at row 2, ONE click chooses THAT row. */
	fe_pointer(320.0F, row2_y);
	fe_step();
	fe_step();
	fe_tap(r.click);
	if(screen_texpacks_test_pending() != 2)
		fprintf(stderr, "[packs %s] D-pad on row 1, sprite arrives on row 2, "
				"ONE click: selection %zu pending %zu highlight %d (want 2 / "
				"2)\n", remapped ? "remapped" : "shipped",
				screen_texpacks_test_selection(),
				screen_texpacks_test_pending(),
				screen_texpacks_test_highlight());
	assert(screen_texpacks_test_selection() == 2
		   && screen_texpacks_test_pending() == 2
		   && "a click on a pack row the sprite just arrived on used the "
			  "D-pad's row instead of the row under the sprite");
	assert(fe_screen_last == NULL);
	for(int f = 0; f < 5; f++)
		fe_step();
	fe_pointer_off();
	fe_step();
	fe_tap(r.down);
	assert(screen_texpacks_test_selection() == 3
		   && "the screen stayed frozen after the pack switch ended");
	assert(!strcmp(config_read_string(&gstate.config_user, "paths.texturepack",
									  ""),
				   active_before)
		   && "a failed pack switch changed the pack in force");
	printf("PASS packs (%s bindings): after D-pad use a sprite arriving on a "
		   "row is chosen by one click\n",
		   remapped ? "remapped" : "shipped");
}

int main(int argc, char** argv) {
	/* --packs-arrival: only the packs POINTER-FOCUS case (its RED is otherwise
	 * hidden behind the Load case's abort). */
	bool only_packs_arrival = argc > 1 && !strcmp(argv[1], "--packs-arrival");
	remove(OC_RUN_DIR "/config.json");
	remove(OC_RUN_DIR "/config_wii.json");
	remove(OC_RUN_DIR "/" FE_REMAP_CONFIG);
	for(size_t k = 0; k < 32; k++) {
		char path[192];
		snprintf(path, sizeof(path), OC_RUN_DIR "/" FE_SAVES_DIR "/world%02zu",
				 k);
		fe_rmdir(path);
	}
	fe_rmdir(OC_RUN_DIR "/" FE_SAVES_DIR);
	fe_rmdir(OC_RUN_DIR);
	assert((fe_mkdir(OC_RUN_DIR) == 0 || errno == EEXIST)
		   && "could not create the scratch run directory");
	fe_copy_file("config_wii.json", OC_RUN_DIR "/config_wii.json");
	assert(fe_chdir(OC_RUN_DIR) == 0 && "could not enter the scratch run dir");

	for(int remapped = 0; remapped < 2; remapped++) {
		fe_config_open(remapped != 0);
		if(!only_packs_arrival) {
			case_load_one_click(remapped != 0);
			case_packs_one_click(remapped != 0);
			case_load_dpad_then_pointer_row(remapped != 0);
		}
		case_packs_dpad_then_pointer_row(remapped != 0);
	}

	fe_saves(0);
	remove(FE_REMAP_CONFIG);
	remove("config_wii.json");
	remove("config.json");
	config_destroy(&gstate.config_user);
	assert(fe_chdir("..") == 0);
	fe_rmdir(OC_RUN_DIR);
	puts("PASS menu one-click rows");
	return 0;
}
