/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * UI CARD 05 -- JOIN A SERVER AND RECOVER FROM FAILURE (DESIGN-LOCK "Join
 * list" Round 4 + "box size kept, the list scrolls"; bA-astra-join-name,
 * bAB2-fable-add, bAB2-astra-add-typing/-saved, bA-fable-connecting /
 * -connect-error).
 *
 * Drives the REAL screen_multiplayer_setup / screen_multiplayer_connect
 * update() handlers through the REAL PLATFORM_WII input.c (the shared
 * test_frontend_no_pointer rig, included whole with its main renamed, like
 * test_menu_one_click_rows) and pins:
 *   S  the saved-server list SCROLLS inside the fixed box: three rows
 *      visible, the selection kept past three entries, -/+ only change tab;
 *   G  the locked rectangles, inside the safe area, hit where they are drawn;
 *   J  A on the selected server joins it; a failed connection shows the
 *      error with its reason; Try again targets the SAME server;
 *   N  the first-time name gate: the name screen opens (the keyboard), Done
 *      returns to THAT join, Back abandons it;
 *   A  Add a server: separate Name and Address fields, an empty address
 *      cannot be saved, the saved row is visible and focused;
 *   R  "Edit server..." opens the Add / Edit form prefilled (no Server options
 *      card); Remove server is a button of that form and goes through card
 *      01's typed, destructive confirmation (Back changes nothing and returns
 *      to the form);
 *   T  (r2) the Join tab draws card 04's SHARED Load / Create / Join strip;
 *   K  (r2, Sol R-UI05a P1) the first-time name keyboard: the frame the
 *      pointer is lost ends on Back, never on the key that starts the join --
 *      the full loss / reacquire sequence;
 *   X  (r2, Sol R-UI05a P2) the pointer's settled state does not cross a page
 *      change: B on a page, then A on the very next frame, does nothing even
 *      where the two pages' Back buttons overlap;
 *   L  (r2, lead) the locked words and pictures: "Save and join", "Edit
 *      server..." -> the form, the status icon beside the server name on the
 *      Connecting / Can't connect cards;
 *   P  THE POINTER RULE CHECKLIST (BRIEF-UI-WAVE2), cases 1-5, at every
 *      interactive page of both screens. (Case 6, split: the front end and
 *      online play are P1 full-screen; there is no second pane.)
 *   B  (r3, Astra R-UI05b) checklist case 4 on the Join LIST: the frame the
 *      pointer is lost ends on Back; A with the Remote lowered and the D-pad
 *      still held never joins; a fresh direction returns to the remembered
 *      server;
 *   H  (r3, Astra R-UI05b) the Connecting card shows Move / Select / Cancel;
 *   M  (r3, maintainer) the server's MOTD is a small grey line under its name,
 *      fitted inside the locked row when the ping result arrives, never per
 *      frame;
 *   F  (r3, maintainer) Refresh: the lowest-priority hint of the Join list's
 *      row (never more than five), by pad and by a settled pointer, without
 *      leaving the tab; refused while a sweep runs.
 * Own sandbox directory so it runs beside the other suites under ctest -j.
 */
#define main frontend_no_pointer_suite_main
#include "test_frontend_no_pointer.c"
#undef main

#define JR_RUN_DIR "tmp_ui_lock_join_route_run"

/* screen_multiplayer_setup.c's target ids (mirrors, like the rig's own). */
enum {
	JR_DIRECT = 1, JR_ADD = 2, JR_EDIT = 3, JR_DELETE = 4, JR_REFRESH = 5,
	JR_BACK = 6, JR_NAME = 7, JR_OPTIONS = 9, JR_TAB_LOAD = 10,
	JR_TAB_CREATE = 11, JR_TAB_JOIN = 12, JR_ROW0 = 15,
};
/* The forms' target ids. */
enum { JR_SUB_COMMIT = 1, JR_SUB_BACK = 2, JR_SUB_FIELD_A = 3, JR_SUB_FIELD_B = 4,
	   JR_SUB_REMOVE = 5 };

/* RED runs against the round 1 product code have no r2 observers: define
 * JR_RED_OLD_PRODUCT to compile the cases that need none (T, K, X, R). */
#ifndef JR_RED_OLD_PRODUCT
const char* screen_mps_test_editor_done_label(void);
const char* screen_mps_test_editor_feed(char c);
bool screen_mps_test_editor_refuses(char c);
int screen_mps_test_join_status_frame(bool failed);
void screen_mps_test_set_row_ping(size_t row, int32_t latency_ms);
void screen_mpc_test_status_layout(struct gutil_button_bounds* icon, int* name_x);
/* wave 2 hooks: weak, so this file also links against the parent (RED: a
 * missing hook is reported as the FAIL it is). */
int screen_mps_test_join_status_layers(bool failed, int frames[2])
	__attribute__((weak));
void screen_mpc_test_card_layout(struct gutil_button_bounds* card, int* reason_y,
								 int* reason_pitch) __attribute__((weak));
#endif

/* r3 seams: a ping result stored through the product's own writer, and how
 * many times a MOTD line was fitted. (The RED runs append the first, as a
 * plain row write, to the round 2 product code -- merge/ui05r3_red.sh -- and
 * define JR_RED_R2_PRODUCT, which leaves out the fit counter.) */
void screen_mps_test_set_row_status(size_t row, int32_t latency_ms,
									const char* motd, int online, int max);
#ifndef JR_RED_R2_PRODUCT
unsigned screen_mps_test_motd_fits(void);
#endif

const char* screen_mpc_test_target_label(void);
bool screen_load_focus_is_join(void);
const char* screen_mpc_test_stage_label(void);

static void jr_name(const char* name) {
	assert(config_set_string(&gstate.config_user, "mp.username", name));
}
static const char* jr_server(void) {
	return config_read_string(&gstate.config_user, "mp.server", "");
}
/* A tap, then the neutral UPDATE the forms and the keyboard re-arm on. */
static void jr_tap(int code) {
	fe_tap(code);
	fe_step();
}
static void jr_open(enum fe_family fam, size_t servers, const char* name) {
	screen_multiplayer_connect = &screen_multiplayer_connect_impl;
	screen_multiplayer_setup = &screen_multiplayer_setup_impl;
	fe_servers(servers);
	jr_name(name);
	fe_attach(fam);
	fe_pointer_off();
	fe_open(&screen_multiplayer_setup_impl);
}
static struct gutil_button_bounds jr_rect(int target) {
	struct gutil_button_bounds b = {0};
	bool live = screen_mps_test_target_rect(target, &b);
	assert(live && "a target this case needs has no rectangle");
	return b;
}
static void jr_aim(struct gutil_button_bounds b) {
	fe_pointer(b.x + b.width / 2.0F, b.y + b.height / 2.0F);
}
/* Rest the pointer on a rectangle: two frames, so it is settled. */
static void jr_rest(struct gutil_button_bounds b) {
	jr_aim(b);
	fe_step();
	fe_step();
}
static struct gutil_button_bounds jr_sub_rect(int target) {
	struct gutil_button_bounds b = {0};
	bool live = screen_mps_test_parent_rect(target, &b);
	assert(live);
	return b;
}
static struct gutil_button_bounds jr_mpc_rect(int target) {
	struct gutil_button_bounds b = {0};
	bool live = screen_mpc_test_target_rect(target, &b);
	assert(live);
	return b;
}

/* ---- S: the list scrolls inside the fixed box ---------------------------- */
static void case_scroll(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	struct gutil_button_bounds b;
	jr_open(fam, 6, "Alex");
	assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_selection() == 0
		   && "the Join list does not open on the selected server");
	assert(screen_mps_test_page() == 0);
	/* Three rows visible, in the locked box; the fourth is not on screen. */
	for(int k = 0; k < 3; k++) {
		b = jr_rect(JR_ROW0 + k);
		assert(b.x == 56 && b.y == 186 + 48 * k && b.width == 528
			   && b.height == 42);
	}
	assert(!screen_mps_test_target_rect(JR_ROW0 + 3, &b)
		   && "more than three server rows are on screen");

	/* DOWN past three entries: the selection follows and stays on screen. */
	for(int k = 1; k <= 3; k++) {
		fe_tap(r.down);
		assert(screen_mps_test_selection() == (size_t)k
			   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD);
	}
	assert(screen_mps_test_page() == 1
		   && "the list did not scroll by one row past the third entry");
	b = jr_rect(JR_ROW0 + 3);
	assert(b.y == 186 + 48 * 2 && "the selected row is not the last visible");
	assert(!screen_mps_test_target_rect(JR_ROW0, &b)
		   && "the first row did not scroll out of the box");

	/* The last server, then the Add row: the selection is KEPT. */
	fe_tap(r.down);
	fe_tap(r.down);
	assert(screen_mps_test_selection() == 5);
	fe_tap(r.down);
	assert(screen_mps_test_focus() == JR_ADD && screen_mps_test_selection() == 5
		   && "DOWN from the last server did not reach the Add row");
	b = jr_rect(JR_ADD);
	assert(b.y == 186 + 48 * 2 && screen_mps_test_page() == 4);
	/* Back up: the list scrolls the other way, one row at a time. */
	fe_tap(r.up);
	assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_selection() == 5);
	for(int k = 4; k >= 0; k--) {
		fe_tap(r.up);
		assert(screen_mps_test_selection() == (size_t)k);
	}
	assert(screen_mps_test_page() == 0);
	fe_tap(r.up);
	assert(screen_mps_test_focus() == JR_NAME
		   && "UP from the first server did not reach the Player name row");
	fe_tap(r.up);
	assert(screen_mps_test_focus() == JR_TAB_JOIN);

	/* -/+ change the TAB and nothing else: no paging, the selection kept. */
	jr_open(fam, 6, "Alex");
	for(int k = 0; k < 4; k++)
		fe_tap(r.down);
	assert(screen_mps_test_selection() == 4);
	fe_tap(r.page);
	assert(fe_screen_last == &screen_select_world
		   && play_session_tab() == PLAY_TAB_LOAD
		   && "+ did not open the Load tab");
	fe_open(&screen_multiplayer_setup_impl);
	assert(screen_mps_test_selection() == 4
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_target_rect(JR_ROW0 + 4, &b)
		   && "coming back to Join lost the selected server or its row");
	fe_tap(r.previous);
	assert(fe_screen_last == &screen_create_world
		   && play_session_tab() == PLAY_TAB_CREATE
		   && "- did not open the Create tab");
}

/* ---- G: locked geometry, safe area, hit == drawn rectangle --------------- */
static void case_geometry(void) {
	jr_open(FE_REMOTE, 2, "Alex");
	const struct { int id, x, y, w, h; } want[] = {
		{JR_NAME, 56, 138, 528, 40},   {JR_ROW0, 56, 186, 528, 42},
		{JR_ROW0 + 1, 56, 234, 528, 42}, {JR_ADD, 56, 282, 528, 42},
		/* maintainer call 5 (2026-11-23): Load's button row, y 364 (was 366) */
		{JR_DIRECT, 56, 364, 184, 40}, {JR_OPTIONS, 248, 364, 170, 40},
		{JR_BACK, 426, 364, 158, 40},
	};
	for(size_t k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
		struct gutil_button_bounds b = jr_rect(want[k].id);
		assert(b.x == want[k].x && b.y == want[k].y && b.width == want[k].w
			   && b.height == want[k].h && "a Join control left its locked box");
	}
	/* The tabs: Load, Create, Join, left to right, ending where the box
	 * begins (case_shared_strip pins that they are card 04's strip). */
	int right = 0;
	for(int k = 0; k < 3; k++) {
		struct gutil_button_bounds b = jr_rect(JR_TAB_LOAD + k);
		/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the open Join tab's
		 * face includes its 6 join rows inside the box (90..95) */
		/* DESIGN-GAPS-2: the strip stands on the play tabs' ONE box, the r20
		 * Load box (top row 88; it was the bA box's 90), and a closed word
		 * tab starts 8 rows under the open one (rows 62..87) */
		assert(b.x > right && b.y + b.height == (k == 2 ? 88 + GUTIL_TAB_JOIN : 88) && b.y >= 24);
		assert(b.y == (k == 2 ? 54 : 54 + GUTIL_WORD_TAB_DROP) && GUTIL_WORD_TAB_DROP == 8);
		right = b.x + b.width;
	}
	/* Every control is inside the safe area, and the pointer hits it exactly
	 * where it is drawn: inside its first pixel, not one pixel outside. */
	const int all[] = {JR_TAB_LOAD, JR_TAB_CREATE, JR_TAB_JOIN, JR_NAME, JR_ADD,
		JR_DIRECT, JR_OPTIONS, JR_BACK};
	const size_t count = sizeof(all) / sizeof(all[0]);
	for(size_t k = 0; k < count; k++) {
		int other = all[(k + 3) % count];
		struct gutil_button_bounds b = jr_rect(all[k]);
		assert(b.x >= 32 && b.x + b.width <= 608 && b.y >= 24
			   && b.y + b.height <= 456 && "a control is outside the safe area");
		jr_rest(jr_rect(other));
		assert(screen_mps_test_focus() == other);
		/* SPLITINV-MATCH round 3 (Astra: hit = drawn): a tab's top-left
		 * corner is notched -- ground; its first painted pixel of row 0
		 * is the 5th, its last the 7th from the end */
		if(k < 3) {
			fe_pointer((float)(b.x + 3), (float)b.y);
			fe_step();
			assert(screen_mps_test_focus() == other
				   && "the pointer on a tab's notched left corner highlighted it");
			fe_pointer((float)(b.x + b.width - 6), (float)b.y);
			fe_step();
			assert(screen_mps_test_focus() == other
				   && "the pointer on a tab's notched right corner highlighted it");
		}
		fe_pointer((float)(b.x + (k < 3 ? 4 : 0)), (float)b.y);
		fe_step();
		assert(screen_mps_test_focus() == all[k]
			   && "the pointer on a control's first pixel did not highlight it");
		jr_rest(jr_rect(other));
		fe_pointer((float)(b.x + b.width - 1), (float)(b.y + b.height - 1));
		fe_step();
		assert(screen_mps_test_focus() == all[k]
			   && "the pointer on a control's last pixel did not highlight it");
		jr_rest(jr_rect(other));
		fe_pointer((float)(b.x + b.width - 1), (float)(b.y + b.height));
		fe_step();
		assert(screen_mps_test_focus() == other
			   && "the pointer one pixel below a control highlighted it");
		fe_pointer((float)(b.x + b.width), (float)(b.y + b.height - 1));
		fe_step();
		assert(screen_mps_test_focus() == other
			   && "the pointer one pixel right of a control highlighted it");
	}
	/* A moving pointer never takes the highlight onto a server ROW: a row is
	 * chosen by a press, so crossing the list cannot change which server
	 * "Edit server..." acts on. */
	jr_open(FE_REMOTE, 3, "Alex");
	jr_rest(jr_rect(JR_ROW0 + 2));
	assert(screen_mps_test_selection() == 0
		   && "hovering a server row changed the selected server");
}

/* ---- J: A joins the selected server; failure; Try again ------------------ */
static void case_join_fail_retry(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	jr_open(fam, 3, "Alex");
	fe_tap(r.down);
	assert(screen_mps_test_selection() == 1);
	assert(!screen_mps_focus_is_join()
		   && "the Join observer answered yes on a frame that moved the "
			  "highlight");
	fe_step();
	assert(screen_mps_focus_is_join() && screen_load_focus_is_join()
		   && "the Join observer does not answer for the selected server row");
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && "A on the selected server did not join it");
	assert(!strcmp(jr_server(), "10.0.0.2:25565")
		   && "the join dialled a different server than the selected row");
	/* The rig's transport refuses the request: a REAL failure path. */
	fe_current = &screen_multiplayer_connect_impl;
	assert(screen_mpc_test_state() == FE_MPC_ERROR);
	assert(!strcmp(screen_mpc_test_error_title(), "Can't connect"));
	assert(!strcmp(screen_mpc_test_target_label(), "Server 01"));
	char reason[128];
	assert(screen_mpc_test_reason_line(0, reason, sizeof(reason))
		   && strstr(reason, "10.0.0.2")
		   && "the error page does not show the failure's own reason");
	/* Two buttons, in the card, inside the safe area. */
	struct gutil_button_bounds retry = jr_mpc_rect(0), back = jr_mpc_rect(1);
	assert(retry.x == 104 && retry.y == 292 && retry.width == 212
		   && retry.height == 40 && back.x == 324 && back.y == 292
		   && back.width == 212 && back.height == 40);
	assert(!screen_mpc_test_target_rect(2, &retry)
		   && !screen_mpc_test_target_rect(3, &retry));

	/* Try again: the SAME server is asked again (and fails again here). */
	assert(screen_mpc_test_focus() == 0);
	unsigned sounds = fe_ui_sounds, sets = fe_screen_sets;
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds + 1 && fe_screen_sets == sets
		   && screen_mpc_test_state() == FE_MPC_ERROR
		   && "Try again did not re-enter the connect path");
	assert(!strcmp(jr_server(), "10.0.0.2:25565")
		   && !strcmp(screen_mpc_test_target_label(), "Server 01")
		   && screen_mpc_test_reason_line(0, reason, sizeof(reason))
		   && strstr(reason, "10.0.0.2")
		   && "Try again targeted a different server");
	/* Back leaves to the Join list, on the same server. */
	fe_tap(r.right);
	assert(screen_mpc_test_focus() == 1);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && screen_mps_test_selection() == 1
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "Back did not return to the Join list on the same server");

	/* A row whose saved address has no host (a hand-edited config.json)
	 * never starts a join. */
	jr_open(fam, 1, "Alex");
	struct config_mp_server bad[1] = {{"Broken", ":25565"}};
	assert(config_write_server_list(&gstate.config_user, bad, 1));
	fe_open(&screen_multiplayer_setup_impl);
	assert(!screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN);

	/* Connecting names the real stage as a step of three. */
	fe_open(&screen_multiplayer_connect_impl);
	screen_mpc_test_set_state(FE_MPC_CONNECTING);
	assert(!strncmp(screen_mpc_test_stage_label(), "Step 1 of 3: ", 13));
	struct gutil_button_bounds cancel = jr_mpc_rect(0);
	assert(cancel.x == 104 && cancel.y == 292 && cancel.width == 432
		   && cancel.height == 40 && !screen_mpc_test_target_rect(1, &cancel));
}

/* ---- N: the first-time name gate returns to THAT join -------------------- */
static void case_name_gate(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	char pending[CONFIG_MP_SERVER_ADDRESS_CAP];
	jr_open(fam, 3, "");
	fe_tap(r.down);
	fe_tap(r.down);
	assert(screen_mps_test_selection() == 2);
	assert(!screen_mps_focus_is_join()
		   && "the Join observer answered yes with no player name chosen");
	fe_tap(r.click);
	fe_step();
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_EDIT_NAME
		   && screen_mps_test_pending_join(pending, sizeof(pending))
		   && !strcmp(pending, "10.0.0.3:25565")
		   && "A on a server with no player name did not park THAT join");
	assert(screen_mps_test_editor_open()
		   && "the name screen is not the keyboard itself");
	/* An empty name cannot be saved: Done is not reachable. */
	assert(screen_mps_test_editor_target() == OSK_FRONT_CHAR_FIRST);
	jr_tap(r.click);
	jr_tap(r.click);
	jr_tap(r.click);
	fe_osk_move_down_to(&r, OSK_FRONT_DONE);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && "Done on the name screen did not return to the parked join");
	assert(!strcmp(jr_server(), "10.0.0.3:25565")
		   && !strcmp(config_read_string(&gstate.config_user, "mp.username",
										 ""), "qqq")
		   && "the resumed join is not the one that opened the name screen");

	/* Back abandons the parked join and changes nothing. */
	jr_open(fam, 3, "");
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_test_view() == FE_MPS_EDIT_NAME);
	jr_tap(r.click);
	fe_tap(r.close);
	fe_step();
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && !screen_mps_test_pending_join(pending, sizeof(pending))
		   && !strcmp(config_read_string(&gstate.config_user, "mp.username",
										 ""), "")
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "Back on the name screen kept the join or saved the name");
}

/* ---- A: Add a server ----------------------------------------------------- */
static void case_add_server(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	jr_open(fam, 4, "Alex");
	/* The Add row is the last list row. */
	for(int k = 0; k < 4; k++)
		fe_tap(r.down);
	assert(screen_mps_test_focus() == JR_ADD);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD
		   && !screen_mps_test_editor_open()
		   && screen_mps_test_parent_focus() == JR_SUB_FIELD_A
		   && "Add a server did not open the form on its name field");
	/* Separate Name and Address fields, Save left and Back right. */
	struct gutil_button_bounds a = jr_sub_rect(JR_SUB_FIELD_A),
		b = jr_sub_rect(JR_SUB_FIELD_B), save = jr_sub_rect(JR_SUB_COMMIT),
		back = jr_sub_rect(JR_SUB_BACK);
	assert(a.x == 56 && a.width == 528 && b.x == 56 && b.width == 528
		   && b.y > a.y + a.height && save.y == back.y
		   && save.x + save.width <= back.x && save.y > b.y + b.height
		   && back.x + back.width <= 608 && back.y + back.height <= 456);

	/* Type a name, leave the address EMPTY. */
	jr_tap(r.click);
	assert(screen_mps_test_editor_open() && !screen_mps_test_osk_writes_address());
	jr_tap(r.click);
	fe_osk_move_down_to(&r, OSK_FRONT_DONE);
	jr_tap(r.click);
	assert(!screen_mps_test_editor_open()
		   && screen_mps_test_parent_focus() == JR_SUB_FIELD_A);
	char name[CONFIG_MP_SERVER_NAME_CAP], address[CONFIG_MP_SERVER_ADDRESS_CAP];
	size_t index;
	bool is_new;
	assert(screen_mps_test_edit_target(&index, &is_new, name, sizeof(name),
									   address, sizeof(address))
		   && is_new && !strcmp(name, "q") && !address[0]);
	/* Save is not reachable by the D-pad, and a rested pointer press on it
	 * saves nothing. */
	jr_tap(r.down);
	jr_tap(r.down);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK);
	jr_tap(r.left);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK
		   && "Save server is reachable with an empty address");
	if(fam == FE_REMOTE) {
		jr_rest(save);
		unsigned sounds = fe_ui_sounds;
		jr_tap(r.click);
		assert(fe_ui_sounds == sounds && screen_mps_test_server_count() == 4
			   && screen_mps_view() == SCREEN_MPS_VIEW_ADD
			   && "a server with an empty address was saved");
		fe_pointer_off();
		fe_step();
		fe_step();
	}
	/* Now the address. */
	jr_tap(r.up);
	assert(screen_mps_test_parent_focus() == JR_SUB_FIELD_B);
	jr_tap(r.click);
	assert(screen_mps_test_editor_open() && screen_mps_test_osk_writes_address());
	jr_tap(r.click);
	fe_osk_move_down_to(&r, OSK_FRONT_DONE);
	jr_tap(r.click);
	assert(!screen_mps_test_editor_open());
	jr_tap(r.down);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK);
	jr_tap(r.left);
	assert(screen_mps_test_parent_focus() == JR_SUB_COMMIT
		   && "Save server is not reachable with a valid name and address");
	jr_tap(r.click);
	/* Saved: back on the list, the new row visible and focused. */
	struct gutil_button_bounds row;
	assert(screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && screen_mps_test_server_count() == 5
		   && screen_mps_test_selection() == 4
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_target_rect(JR_ROW0 + 4, &row)
		   && "the saved server is not the focused, visible row");
	assert(screen_mps_test_server(4, name, sizeof(name), address,
								  sizeof(address))
		   && !strcmp(name, "q") && !strcmp(address, "q"));

	/* Back on the form saves nothing. */
	jr_open(fam, 1, "Alex");
	fe_tap(r.down);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD);
	fe_tap(r.close);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && screen_mps_test_server_count() == 1);
}

/* ---- R: Edit server... -> the form; Remove server from the form ---------- */
/* From a server row: RIGHT, RIGHT to "Edit server...", A. The lock shows no
 * Server options card: the Add / Edit form opens, prefilled. */
static void jr_open_edit(const struct fe_roles* r) {
	fe_tap(r->right); /* row -> the bottom row */
	fe_tap(r->right);
	assert(screen_mps_test_focus() == JR_OPTIONS);
	fe_tap(r->click);
	fe_step();
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_EDIT
		   && !screen_mps_test_editor_open()
		   && "Edit server... did not open the Edit server form");
}
static void jr_focus_remove(const struct fe_roles* r) {
	for(int n = 0; screen_mps_test_parent_focus() != JR_SUB_BACK && n < 4; n++)
		jr_tap(r->down);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK);
	jr_tap(r->left);
	assert(screen_mps_test_parent_focus() == JR_SUB_REMOVE
		   && "LEFT from Back did not reach Remove server");
}
static void case_remove_server(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	char name[CONFIG_MP_SERVER_NAME_CAP], address[CONFIG_MP_SERVER_ADDRESS_CAP];
	size_t index;
	bool is_new;
	struct gutil_button_bounds none;
	/* The Add form has no Remove server. */
	jr_open(fam, 3, "Alex");
	for(int k = 0; k < 3; k++)
		fe_tap(r.down);
	assert(screen_mps_test_focus() == JR_ADD);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD
		   && !screen_mps_test_parent_rect(JR_SUB_REMOVE, &none)
		   && "the Add form offers Remove server");

	jr_open(fam, 3, "Alex");
	fe_tap(r.down);
	jr_open_edit(&r);
	/* Prefilled with the selected server, opening on its name field. */
	assert(screen_mps_test_edit_target(&index, &is_new, name, sizeof(name),
									   address, sizeof(address))
		   && !is_new && index == 1 && !strcmp(name, "Server 01")
		   && !strcmp(address, "10.0.0.2:25565")
		   && screen_mps_test_parent_focus() == JR_SUB_FIELD_A
		   && "the Edit server form is not prefilled with the selected server");
	/* Save | Remove server | Back, one row, inside the safe area. */
	struct gutil_button_bounds save = jr_sub_rect(JR_SUB_COMMIT),
		rem = jr_sub_rect(JR_SUB_REMOVE), back = jr_sub_rect(JR_SUB_BACK);
	assert(save.y == 366 && rem.y == 366 && back.y == 366 && save.x == 56
		   && save.x + save.width <= rem.x && rem.x + rem.width <= back.x
		   && back.x + back.width == 584 && back.y + back.height <= 456
		   && gutil_font_width("Remove server", 16) <= rem.width - 8
		   && gutil_font_width("Save server", 16) <= save.width - 8);
	jr_focus_remove(&r);
	jr_tap(r.click);
	assert(fe_screen_last == &screen_confirm
		   && screen_mps_test_delete_index() == 1
		   && "Remove server did not open the confirmation for that server");
	/* The confirmation opens on the safe answer; Close answers it. */
	fe_current = &screen_confirm;
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
	fe_tap(r.close);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && screen_mps_test_server_count() == 3
		   && screen_mps_test_selection() == 1
		   && screen_mps_view() == SCREEN_MPS_VIEW_EDIT
		   && screen_mps_test_parent_focus() == JR_SUB_BACK
		   && screen_mps_test_edit_target(&index, &is_new, name, sizeof(name),
										  address, sizeof(address))
		   && index == 1 && !strcmp(name, "Server 01")
		   && "Back on the confirmation changed the list or left the form");

	/* Walking to Remove server with the D-pad and confirming removes it. */
	fe_current = &screen_multiplayer_setup_impl;
	fe_screen_last = NULL;
	fe_step();
	jr_focus_remove(&r);
	jr_tap(r.click);
	assert(fe_screen_last == &screen_confirm);
	fe_current = &screen_confirm;
	fe_step();
	fe_tap(r.left);
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && screen_mps_test_server_count() == 2
		   && screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && screen_mps_test_server(1, name, sizeof(name), address,
									 sizeof(address))
		   && !strcmp(name, "Server 02")
		   && "confirming did not remove exactly the selected server");

	/* Back / B on the Edit form saves nothing and returns to that row. */
	jr_open(fam, 3, "Alex");
	fe_tap(r.down);
	jr_open_edit(&r);
	fe_tap(r.close);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && screen_mps_test_server_count() == 3
		   && screen_mps_test_selection() == 1
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD);
}

/* ---- T (r2): the Join tab draws card 04's shared strip ------------------- */
static void case_shared_strip(void) {
	jr_open(FE_REMOTE, 2, "Alex");
	struct menu_tab_strip load, join;
	screen_play_tabs_layout(gfx_width(), gfx_height(), 0, &load);
	screen_play_tabs_layout(gfx_width(), gfx_height(), 2, &join);
	/* DESIGN-BUILD 11-22 (P20 tabs): the joined strip -- tabs of label + 34
	 * (82 / 102 / 74), 2 apart, from the box's x + 10, standing on the box's
	 * top edge (row 90): rows 56..89. Was 76 / 96 / 72, 6 apart, rows 60..89.
	 * DESIGN-GAPS-2: the play tabs' ONE box is the r20 Load box (42,88), so
	 * the strip starts at x 52 on rows 54..87 (was 54 / 56..89), and a closed
	 * word tab starts 8 rows under the open one (was 6). */
	const int x[3] = {52, 136, 240}, w[3] = {82, 102, 74};
	for(int k = 0; k < 3; k++) {
		struct gutil_button_bounds b = jr_rect(JR_TAB_LOAD + k);
		/* What Load and Create hit-test (active 0 / 1) and what the Join tab
		 * draws (active 2) are one set of rectangles ... */
		assert(load.tabs[k].x == join.tabs[k].x && load.tabs[k].y == join.tabs[k].y
			   && load.tabs[k].w == join.tabs[k].w
			   && load.tabs[k].h == join.tabs[k].h);
		/* ... and the Join tab's own targets are those tabs' drawn FACES
		 * (review round 2, Astra): the open tab its whole rectangle, a
		 * closed one from its dropped top (6 rows lower), so the pointer
		 * hits what is painted and never the empty rows above a closed tab. */
		int top = k == 2 ? 54 : 54 + GUTIL_WORD_TAB_DROP;
		/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the open tab is
		 * painted 6 rows into the box (rows 90..95) -- part of its face */
		int foot = k == 2 ? 88 + GUTIL_TAB_JOIN : 88;
		assert(join.tabs[k].x == x[k] && join.tabs[k].y == 54
			   && join.tabs[k].w == w[k] && join.tabs[k].h == 34);
		if(!(b.x == x[k] && b.y == top && b.width == w[k]
			 && b.y + b.height == foot)) {
			printf("  FAIL [T] tab %d hit rect %d,%d %dx%d, want %d,%d %dx%d\n",
				   k, b.x, b.y, b.width, b.height, x[k], top, w[k], foot - top);
			fflush(stdout);
			assert(!"T: a play tab's hit rectangle is not its drawn face");
		}
	}
	assert(join.active == 2);
	/* The empty band over a closed tab (rows 56..61) is ground. JOIN screen,
	 * closed Load tab: the pointer there highlights nothing of the tab and A
	 * does not open Load; on the face it does. */
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	fe_pointer(2, 2); fe_step();
	fe_pointer((float)(x[0] + w[0] / 2), 58); fe_step(); fe_step();
	if(screen_mps_test_focus() == JR_TAB_LOAD) {
		printf("  FAIL [T] Join: the pointer in the empty band over the closed "
			   "Load tab (y 58) highlights the tab\n");
		fflush(stdout);
		assert(!"T: band over a closed tab is clickable (Join)");
	}
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last != &screen_select_world
		   && "T: A in the empty band over the closed Load tab opened Load");
	jr_open(FE_REMOTE, 2, "Alex");
	fe_pointer(2, 2); fe_step();
	fe_pointer((float)(x[0] + w[0] / 2), 70); fe_step(); fe_step();
	assert(screen_mps_test_focus() == JR_TAB_LOAD
		   && "T: the pointer on the closed Load tab's face did not highlight it");
	fe_tap(r.click);
	assert(fe_screen_last == &screen_select_world
		   && "T: A on the closed Load tab's face did not open Load");
	/* LOAD screen, closed Create tab: the same band and face. */
	fe_saves(3); fe_attach(FE_REMOTE); fe_pointer_off();
	fe_open(&screen_select_world);
	for(int f = 0; f < 8; f++) fe_step();
	fe_pointer(2, 2); fe_step();
	fe_pointer((float)(x[1] + w[1] / 2), 58); fe_step(); fe_step();
	if(screen_sworld_test_focus() == FE_LW_TAB_CREATE) {
		printf("  FAIL [T] Load: the pointer in the empty band over the closed "
			   "Create tab (y 58) highlights the tab\n");
		fflush(stdout);
		assert(!"T: band over a closed tab is clickable (Load)");
	}
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last != &screen_create_world
		   && "T: A in the empty band over the closed Create tab opened Create");
	fe_saves(3); fe_attach(FE_REMOTE); fe_pointer_off();
	fe_open(&screen_select_world);
	for(int f = 0; f < 8; f++) fe_step();
	fe_pointer(2, 2); fe_step();
	fe_pointer((float)(x[1] + w[1] / 2), 70); fe_step(); fe_step();
	assert(screen_sworld_test_focus() == FE_LW_TAB_CREATE
		   && "T: the pointer on the closed Create tab's face did not highlight it");
	fe_tap(r.click);
	assert(fe_screen_last == &screen_create_world
		   && "T: A on the closed Create tab's face did not open Create");
	fe_pointer_off();
}

/* ---- K (r2): the name keyboard's loss frame ends on Back ----------------- */
static struct gutil_button_bounds jr_key(int target) {
	static char scratch[20];
	struct osk_frontend probe;
	struct gutil_button_bounds b = {0};
	scratch[0] = 0;
	osk_frontend_reset(&probe, scratch, sizeof(scratch), 16, 0, false);
	bool live = osk_frontend_key_bounds(&probe, gfx_width(), gfx_height(), target, &b);
	assert(live);
	return b;
}
static void case_name_loss_frame(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	char pending[CONFIG_MP_SERVER_ADDRESS_CAP];
	jr_open(FE_REMOTE, 3, "");
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_test_view() == FE_MPS_EDIT_NAME
		   && screen_mps_test_pending_join(pending, sizeof(pending)));
	/* A valid name, typed with the Remote lowered: the commit key is live. */
	jr_tap(r.click);
	jr_tap(r.click);
	jr_tap(r.click);
	struct gutil_button_bounds done = jr_key(OSK_FRONT_DONE);
	/* The pointer rests on the commit key: the highlight is there. */
	jr_rest(done);
	assert(screen_mps_test_editor_target() == OSK_FRONT_DONE);
	/* LOSS, nothing else pressed: the highlight ends on Back. */
	fe_pointer_off();
	fe_step();
	assert(screen_mps_test_editor_target() == OSK_FRONT_CANCEL
		   && "the frame the pointer was lost left the highlight on the key "
			  "that starts the join");
	/* REACQUIRE over the commit key with A on that frame: nothing. */
	jr_aim(done);
	fe_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_EDIT_NAME
		   && screen_mps_test_pending_join(pending, sizeof(pending))
		   && "A started the join on the frame the pointer came back");
	/* The pointer came back where it left: the highlight stays on Back until
	 * it MOVES. Move it across the commit key, settle, then LOSS with a D-pad
	 * press on that frame: Back again, whatever the direction would choose. */
	assert(screen_mps_test_editor_target() == OSK_FRONT_CANCEL);
	fe_pointer((float)done.x + 2.0F, (float)done.y + 2.0F);
	fe_step();
	jr_rest(done);
	assert(screen_mps_test_editor_target() == OSK_FRONT_DONE);
	fe_pointer_off();
	fe_tap(r.left);
	assert(screen_mps_test_editor_target() == OSK_FRONT_CANCEL
		   && "a D-pad press on the loss frame chose the highlight");
	/* The Remote is now lowered (a full frame off screen) and the highlight
	 * is Back, which the screen chose: A starts no join and saves no name
	 * (the keyboard's Back discards typing, so it needs a direction press or
	 * B -- the shared rule R-D, as on card 04's Rename). */
	fe_step();
	fe_tap(r.click);
	fe_step();
	assert(fe_screen_last == NULL
		   && !strcmp(config_read_string(&gstate.config_user, "mp.username",
										 ""), "")
		   && "A after the pointer was lost started the join");
	/* B leaves: the join is abandoned. */
	if(screen_mps_test_view() == FE_MPS_EDIT_NAME) {
		fe_tap(r.close);
		fe_step();
	}
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && !screen_mps_test_pending_join(pending, sizeof(pending))
		   && !strcmp(config_read_string(&gstate.config_user, "mp.username",
										 ""), ""));
	/* Pointer off, a D-pad walk to the commit key, A: THAT is a join the
	 * player chose (checklist 5). */
	jr_open(FE_REMOTE, 3, "");
	fe_tap(r.click);
	fe_step();
	jr_tap(r.click);
	jr_tap(r.click);
	jr_tap(r.click);
	fe_osk_move_down_to(&r, OSK_FRONT_DONE);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl);
	/* And the same on a server field's keyboard (Add a server -> name). */
	jr_open(FE_REMOTE, 1, "Alex");
	fe_tap(r.down);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD);
	jr_tap(r.click);
	assert(screen_mps_test_editor_open());
	jr_tap(r.click);
	jr_rest(done);
	assert(screen_mps_test_editor_target() == OSK_FRONT_DONE);
	fe_pointer_off();
	fe_tap(r.up);
	assert(screen_mps_test_editor_target() == OSK_FRONT_CANCEL);
	fe_step();
}

/* ---- X (r2): settled state never crosses a page change ------------------- */
static bool jr_overlap(struct gutil_button_bounds a, struct gutil_button_bounds b,
					   float* x, float* y) {
	int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
	int x1 = a.x + a.width < b.x + b.width ? a.x + a.width : b.x + b.width;
	int y1 = a.y + a.height < b.y + b.height ? a.y + a.height : b.y + b.height;
	*x = (float)(x0 + x1) / 2.0F;
	*y = (float)(y0 + y1) / 2.0F;
	return x1 - x0 >= 2 && y1 - y0 >= 2;
}
/* The Back of whatever page "Edit server..." opened. */
static struct gutil_button_bounds jr_page_back(void) {
	return screen_mps_test_view() == FE_MPS_MAIN ? jr_rect(JR_BACK)
												 : jr_sub_rect(JR_SUB_BACK);
}
static void case_settle_reset(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	float x, y;
	/* Edit server... -> B -> A on the next frame, the pointer resting where
	 * that page's Back and the Join list's Back overlap. */
	jr_open(FE_REMOTE, 3, "Alex");
	struct gutil_button_bounds join_back = jr_rect(JR_BACK);
	fe_tap(r.right);
	fe_tap(r.right);
	assert(screen_mps_test_focus() == JR_OPTIONS);
	fe_tap(r.click);
	fe_step();
	bool overlap = jr_overlap(jr_page_back(), join_back, &x, &y);
	assert(overlap && "the two Back buttons no longer overlap: re-aim this case");
	fe_pointer(x, y);
	fe_step();
	fe_step();
	fe_screen_last = NULL;
	fe_tap(r.close); /* B: back to the Join list */
	fe_tap(r.click); /* A on the very next frame */
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && "B then A on the next frame left the Join tab: the pointer's "
			  "settled state crossed the page change");
	/* One more settled frame and a fresh A: now Back acts. */
	fe_step();
	fe_tap(r.click);
	assert(fe_screen_last == &screen_title);

	/* The same from the Add form and from Direct connect. */
	for(int form = 0; form < 2; form++) {
		jr_open(FE_REMOTE, 1, "Alex");
		if(form == 0)
			fe_tap(r.down);
		else
			fe_tap(r.right);
		assert(screen_mps_test_focus() == (form == 0 ? JR_ADD : JR_DIRECT));
		fe_tap(r.click);
		fe_step();
		assert(screen_mps_test_view() != FE_MPS_MAIN);
		overlap = jr_overlap(jr_sub_rect(JR_SUB_BACK), join_back, &x, &y);
		assert(overlap);
		fe_pointer(x, y);
		fe_step();
		fe_step();
		fe_screen_last = NULL;
		fe_tap(r.close);
		fe_tap(r.click);
		assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN);
	}
	/* List -> form: the pointer rested on "+ Add a server..." (list id 2);
	 * the form opens and A on the next frame must not act on the form control
	 * under the pointer (the address field) or on anything else. */
	jr_open(FE_REMOTE, 1, "Alex");
	jr_rest(jr_rect(JR_ADD));
	fe_tap(r.click);
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD && !screen_mps_test_editor_open()
		   && fe_screen_last == NULL
		   && "A on the frame after the form opened acted on the form");
	fe_pointer_off();
}

#ifndef JR_RED_OLD_PRODUCT
/* ---- L (r2, lead): the locked words and the status icon ------------------ */
static void case_lock_words(enum fe_family fam) {
	struct fe_roles r = fe_roles_for(fam);
	/* First-time name, a join parked behind it: the commit key says "Save
	 * and join" (bA-astra-join-name.png) and the word fits its key. */
	jr_open(fam, 2, "");
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_test_view() == FE_MPS_EDIT_NAME);
	assert(!strcmp(screen_mps_test_editor_done_label(), "Save and join")
		   && "the first-time name commit key does not say Save and join");
	struct gutil_button_bounds done = jr_key(OSK_FRONT_DONE);
	assert(gutil_font_width("Save and join", 16 * gfx_height() / 480)
		   <= done.width - 4 && "Save and join does not fit its key");
	/* MASK (bA-astra-join-name.png "untypable keys darkened"): the name
	 * keyboard takes exactly mp_username_chosen's alphabet; a keystroke of
	 * any other character types nothing (the mutator refuses it too). */
	assert(!screen_mps_test_editor_refuses('a') && !screen_mps_test_editor_refuses('Z')
		   && !screen_mps_test_editor_refuses('0') && !screen_mps_test_editor_refuses('_')
		   && "the player-name keyboard refuses a name character");
	assert(screen_mps_test_editor_refuses(' ') && screen_mps_test_editor_refuses('-')
		   && screen_mps_test_editor_refuses('.') && screen_mps_test_editor_refuses(':')
		   && "the player-name keyboard does not darken an untypable key");
	screen_mps_test_editor_feed('A');
	screen_mps_test_editor_feed('-');
	screen_mps_test_editor_feed(' ');
	assert(!strcmp(screen_mps_test_editor_feed('_'), "A_")
		   && "a refused keystroke reached the player name");
	fe_tap(r.close);
	fe_step();
	/* The Player name row, no join parked: the key keeps "Done". */
	jr_open(fam, 2, "Alex");
	fe_tap(r.up);
	assert(screen_mps_test_focus() == JR_NAME);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_test_view() == FE_MPS_EDIT_NAME
		   && !strcmp(screen_mps_test_editor_done_label(), "Done"));
	assert(screen_mps_test_editor_refuses('-') && !screen_mps_test_editor_refuses('_')
		   && "the Player name row's keyboard is not masked");
	fe_tap(r.close);
	fe_step();
	/* ... and a server field's keyboard opened afterwards is "Done" too. */
	jr_open(fam, 2, "");
	fe_tap(r.click);
	fe_step();
	fe_tap(r.close);
	fe_step();
	fe_tap(r.down);
	fe_tap(r.down);
	assert(screen_mps_test_focus() == JR_ADD);
	fe_tap(r.click);
	fe_step();
	jr_tap(r.click);
	assert(screen_mps_test_editor_open()
		   && !strcmp(screen_mps_test_editor_done_label(), "Done"));
	/* ... and the name mask never leaks into a server field (reset() clears
	 * it): an address needs '.' and ':'. */
	assert(!screen_mps_test_editor_refuses('.') && !screen_mps_test_editor_refuses(':')
		   && !screen_mps_test_editor_refuses(' ')
		   && "the player-name mask leaked into a server field");

	/* The status icon beside the server name (bA-fable-connecting.png,
	 * -connect-error.png): the bars the list measured for the joined row
	 * while connecting, the "no answer" mark once it failed. */
	jr_open(fam, 3, "Alex");
	screen_mps_test_set_ping_cursor(3); /* the sweep is over: nothing re-probes */
	screen_mps_test_set_row_ping(1, 100); /* < 150 ms: five bars, frame 6 */
	fe_tap(r.down);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl);
	assert(screen_mps_test_join_status_frame(false) == 6
		   && "the connect card does not show the joined server's bars");
	assert(screen_mps_test_join_status_frame(true) == 1
		   && "the failed connect card does not show the no-answer mark");
	/* wave 2 (AUDIT-A: "a red X alone, approved: signal bars with a red
	 * X"): the failed card's icon is the sheet's bars, then the X over them;
	 * a live join stays one frame. */
	{
		int layers[2] = {-1, -1};
		if(!screen_mps_test_join_status_layers) {
			printf("FAIL [W2] failed connect icon: one frame (the X alone), "
				   "want the bars frame 2 then the X frame 1\n");
			exit(1);
		}
		int n = screen_mps_test_join_status_layers(true, layers);
		if(n != 2 || layers[0] != 2 || layers[1] != 1) {
			printf("FAIL [W2] failed connect icon: %d layer(s) %d,%d, want "
				   "the bars frame 2 then the X frame 1\n", n, layers[0],
				   layers[1]);
			exit(1);
		}
		assert(screen_mps_test_join_status_layers(false, layers) == 1
			   && layers[0] == 6);
	}
	/* A server the list had not measured: the checking frames, never bars. */
	jr_open(fam, 3, "Alex");
	screen_mps_test_set_ping_cursor(3);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl);
	int frame = screen_mps_test_join_status_frame(false);
	assert((frame == 7 || frame == 8)
		   && "an unmeasured server shows invented bars on the connect card");
	/* Icon left, name right of it, both in the card and on one line. */
	struct gutil_button_bounds icon;
	int name_x;
	screen_mpc_test_status_layout(&icon, &name_x);
	assert(icon.x == 104 && icon.y == 182 && icon.width == 32 && icon.height == 32
		   && name_x >= icon.x + icon.width + 4 && name_x == 144);
}
#endif

/* ---- P: THE POINTER RULE CHECKLIST --------------------------------------- */
static void case_pointer_list(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	/* 1. Pointer resting on X (Direct connect), the D-pad moves the highlight
	 *    to Y (the next server): A does nothing to Y; only X acts. */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_DIRECT));
	fe_tap(r.up);
	fe_tap(r.down);
	assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_selection() == 1);
	assert(!screen_mps_focus_is_join()
		   && "the observer promised a join the pointer rule refuses");
	fe_tap(r.click);
	fe_step();
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_DIRECT
		   && "with the pointer resting on a button, A acted on the D-pad's "
			  "highlight (or on nothing)");

	/* 2. The pointer arrives on X and A is pressed in the SAME frame. */
	jr_open(FE_REMOTE, 4, "Alex");
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	jr_aim(jr_rect(JR_ROW0));
	fe_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && "A joined on the frame the pointer reached the row");
	/* ... also when the pointer comes back from off screen that frame. */
	fe_pointer_off();
	fe_step();
	fe_step();
	jr_aim(jr_rect(JR_ROW0));
	fe_tap(r.click);
	assert(fe_screen_last == NULL);
	/* r3: the loss frame moved the highlight to Back, so the row is not the
	 * highlighted control: one settled, fresh press selects it again ... */
	fe_step();
	assert(!screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == NULL
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD);
	/* ... and the next fresh press on the highlighted row joins. */
	fe_step();
	assert(screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && !strcmp(jr_server(), "10.0.0.1:25565"));
	/* A rested press on a row that is NOT the highlighted one only selects
	 * it; the next fresh press joins it. */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_ROW0 + 2));
	assert(!screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_test_selection() == 2
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "the first press on another row did not just select it");
	fe_step();
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && !strcmp(jr_server(), "10.0.0.3:25565"));

	/* 3. Blank space, the hint row, the box background, the title strip: A
	 *    does nothing, though the highlight is on a joinable server. */
	const float blank[][2] = {{5, 5}, {320, 444}, {320, 344}, {120, 114},
							  {600, 250}};
	for(size_t k = 0; k < sizeof(blank) / sizeof(blank[0]); k++) {
		jr_open(FE_REMOTE, 4, "Alex");
		fe_pointer(blank[k][0], blank[k][1]);
		fe_step();
		fe_step();
		assert(!screen_mps_focus_is_join());
		unsigned sounds = fe_ui_sounds;
		fe_tap(r.click);
		assert(fe_screen_last == NULL && fe_ui_sounds == sounds
			   && screen_mps_test_view() == FE_MPS_MAIN
			   && "A acted with the pointer on no control");
		/* ... and after a D-pad move as well: no directional fallback. */
		fe_tap(r.down);
		fe_tap(r.click);
		assert(fe_screen_last == NULL && fe_ui_sounds == sounds);
	}

	/* 4. The pointer is lost for one frame with the D-pad pressed that
	 *    frame, then comes back over a server row with A. (The highlight the
	 *    loss frame ends on, and A with the Remote left lowered: case B.) */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_ROW0));
	fe_pointer_off();
	fe_tap(r.down);
	assert(screen_mps_test_selection() == 0
		   && "the D-pad moved the highlight on the frame the pointer was lost");
	jr_aim(jr_rect(JR_ROW0));
	fe_tap(r.click);
	assert(fe_screen_last == NULL
		   && "A joined on the frame the pointer came back");

	/* 5. Pointer off screen: D-pad + A, unchanged (the Remote lowered). */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_BACK));
	fe_pointer_off();
	fe_step();
	fe_step();
	fe_tap(r.up);
	fe_tap(r.down);
	fe_step();
	assert(screen_mps_test_selection() == 1 && screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && !strcmp(jr_server(), "10.0.0.2:25565"));
}
/* ---- B: checklist case 4 on the Join list (r3, Astra R-UI05b P2) ---------- */
static void case_list_loss_frame(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	/* The player picks the third server with the pointer (a rested press only
	 * selects it), so the highlight is on a joinable row the D-pad never
	 * chose. Then the pointer is lost, with the D-pad pressed that frame. */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_ROW0 + 2));
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_test_selection() == 2
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_focus_is_join());
	fe_pointer_off();
	fe_hold(r.down);
	fe_current->update(fe_current, FE_DT);
	assert(screen_mps_test_focus() == JR_BACK
		   && "the frame the pointer was lost left the highlight on a server "
			  "row (it must end on Back)");
	assert(screen_mps_test_selection() == 2
		   && "the loss frame forgot (or moved) the selected server");
	assert(!screen_mps_focus_is_join()
		   && "the observer still promises a join after the pointer was lost");
	/* The Remote stays lowered and the D-pad is STILL HELD (no fresh edge):
	 * A must not join. It presses Back, the highlighted safe answer. */
	int both[2] = {r.down, r.click};
	fe_poll_with(both, 2);
	fe_current->update(fe_current, FE_DT);
	fe_idle();
	assert(fe_screen_last != &screen_multiplayer_connect_impl
		   && strcmp(jr_server(), "10.0.0.3:25565") != 0
		   && "A joined after the pointer was lost, with no fresh direction");
	assert(fe_screen_last == &screen_title
		   && "A on the loss frame's Back did not just leave");

	/* A FRESH direction returns to the remembered server, and then A joins
	 * it: the selection was kept, only the highlight moved. */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_ROW0 + 2));
	fe_tap(r.click);
	fe_step();
	fe_pointer_off();
	fe_step();
	assert(screen_mps_test_focus() == JR_BACK);
	fe_step();
	fe_tap(r.up);
	assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && screen_mps_test_selection() == 2
		   && "UP from Back did not return to the remembered server");
	fe_step();
	assert(screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && !strcmp(jr_server(), "10.0.0.3:25565"));

	/* The pointer coming back SETTLED on the row is the other way to arm it:
	 * the arrival frame does nothing, the next fresh press joins. */
	jr_open(FE_REMOTE, 4, "Alex");
	jr_rest(jr_rect(JR_ROW0));
	fe_pointer_off();
	fe_step();
	assert(screen_mps_test_focus() == JR_BACK);
	jr_aim(jr_rect(JR_ROW0));
	fe_tap(r.click);
	assert(fe_screen_last == NULL && "A acted on the frame the pointer came back");
	/* Settled: the first fresh press only takes the highlight back onto the
	 * row (it is not the highlighted control any more), the next one joins. */
	fe_step();
	assert(!screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == NULL
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "the first press after the pointer came back joined at once");
	fe_step();
	assert(screen_mps_focus_is_join());
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_connect_impl
		   && !strcmp(jr_server(), "10.0.0.1:25565"));

	/* Classic / GameCube (no pointer, so no loss frame): the list still
	 * opens on the remembered server and A joins it. */
	for(int fam = FE_CLASSIC; fam < FE_FAMILY_COUNT; fam++) {
		struct fe_roles p = fe_roles_for((enum fe_family)fam);
		jr_open((enum fe_family)fam, 4, "Alex");
		assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
			   && screen_mps_focus_is_join());
		fe_tap(p.click);
		assert(fe_screen_last == &screen_multiplayer_connect_impl);
	}
	fe_pointer_off();
}

/* ---- r3: DRAW EVIDENCE --------------------------------------------------
 * The target links with --wrap=gutil_hint_row_draw / gutil_text_rgb (CMake),
 * so what a case asserts about the hint row and the MOTD line is what the
 * screen's REAL render2D handed to the draw calls -- not a second opinion
 * from a layout function. It also makes the r3 RED runs behavioural on the
 * round 2 product code, which has no r3 observer. */
static char jr_hint_text[160];
static int jr_hint_count;
struct jr_drawn { char s[128]; int x, y, size; uint8_t r, g, b; };
static struct jr_drawn jr_texts[128];
static int jr_text_count;
void __real_gutil_hint_row_draw(const struct gutil_hint_row* row);
void __wrap_gutil_hint_row_draw(const struct gutil_hint_row* row) {
	jr_hint_count = row->count;
	jr_hint_text[0] = 0;
	for(int k = 0; k < row->count; k++) {
		size_t at = strlen(jr_hint_text);
		snprintf(jr_hint_text + at, sizeof(jr_hint_text) - at, "%s%s",
				 k ? "|" : "", row->cells[k].label ? row->cells[k].label : "");
	}
	__real_gutil_hint_row_draw(row);
}
void __real_gutil_text_rgb(int x, int y, const char* str, int scale,
						   bool shadow, uint8_t r, uint8_t g, uint8_t b);
void __wrap_gutil_text_rgb(int x, int y, const char* str, int scale,
						   bool shadow, uint8_t r, uint8_t g, uint8_t b) {
	if(jr_text_count < (int)(sizeof(jr_texts) / sizeof(jr_texts[0]))) {
		struct jr_drawn* d = &jr_texts[jr_text_count++];
		snprintf(d->s, sizeof(d->s), "%s", str ? str : "");
		d->x = x; d->y = y; d->size = scale; d->r = r; d->g = g; d->b = b;
	}
	__real_gutil_text_rgb(x, y, str, scale, shadow, r, g, b);
}
/* Render one real frame; returns the hint row it drew ("" when none). */
static const char* jr_draw(struct screen* s) {
	jr_hint_count = 0;
	jr_hint_text[0] = 0;
	jr_text_count = 0;
	fe_render(s);
	return jr_hint_text;
}
/* The text the last frame drew at exactly this string, or NULL. */
static const struct jr_drawn* jr_drawn_text(const char* str) {
	for(int k = 0; k < jr_text_count; k++)
		if(!strcmp(jr_texts[k].s, str))
			return &jr_texts[k];
	return NULL;
}
/* The small (12 px) line the last frame drew inside this row, or NULL. */
static const struct jr_drawn* jr_drawn_small(struct gutil_button_bounds row) {
	for(int k = 0; k < jr_text_count; k++)
		if(jr_texts[k].size == 12 && jr_texts[k].y >= row.y
		   && jr_texts[k].y < row.y + row.height)
			return &jr_texts[k];
	return NULL;
}

/* ---- W2: the connect card's box and the two-line reason (wave 2) ---------
 * bA-fable-connect-error.png: small("Can't connect", 212) = 90,134 460x212;
 * "The server did not answer." at y+90 and "It may be off, or the address is
 * wrong." at y+114. */
static void case_connect_card_w2(void) {
	struct gutil_button_bounds card = {92, 135, 456, 208}; /* the parent's */
	int y = 220, pitch = 22;
	if(screen_mpc_test_card_layout)
		screen_mpc_test_card_layout(&card, &y, &pitch);
	if(card.x != 90 || card.y != 134 || card.width != 460 || card.height != 212
	   || y != 224 || pitch != 24) {
		printf("FAIL [W2] connect card %d,%d %dx%d reason y %d pitch %d, want "
			   "90,134 460x212, 224, 24\n", card.x, card.y, card.width,
			   card.height, y, pitch);
		exit(1);
	}
	/* the buttons stay inside the box, under the third reason row */
	struct gutil_button_bounds b0 = jr_mpc_rect(0);
	assert(y + 2 * pitch + 16 <= 292 && card.y + card.height >= 292 + 40 + 8);
	(void)b0;
	jr_open(FE_REMOTE, 1, "Alex");
	fe_mp_live = true;
	memset(&fe_mp_status, 0, sizeof(fe_mp_status));
	fe_open(&screen_multiplayer_connect_impl);
	fe_mp_status.generation = 1;
	fe_mp_status.state = REMOTE_DISCONNECTED;
	fe_mp_status.mp_end = 4;
	snprintf(fe_mp_status.reason, sizeof(fe_mp_status.reason), "%s",
			 "connect -116 to 192.168.4.27:25599");
	fe_step();
	fe_mp_live = false;
	char l0[256] = "", l1[256] = "", l2[256] = "";
	bool has0 = screen_mpc_test_reason_line(0, l0, sizeof(l0));
	bool has1 = screen_mpc_test_reason_line(1, l1, sizeof(l1));
	bool has2 = screen_mpc_test_reason_line(2, l2, sizeof(l2));
	if(!has0 || !has1 || has2 || strcmp(l0, "The server did not answer.")
	   || strcmp(l1, "It may be off, or the address is wrong.")) {
		printf("FAIL [W2] no-answer words: \"%s\" / \"%s\"%s, want \"The "
			   "server did not answer.\" / \"It may be off, or the address is "
			   "wrong.\"\n", l0, l1, has2 ? " + a third line" : "");
		exit(1);
	}
	/* the hint row is drawn on the error page (AUDIT-A saw none) */
	const char* drawn = jr_draw(&screen_multiplayer_connect_impl);
	assert(jr_hint_count == 3 && !strcmp(drawn, "Move|Select|Back"));
}

/* ---- H: the Connecting card's hint row (r3, Astra R-UI05b P2) ------------- */
static void case_connect_hints(enum fe_family fam) {
	jr_open(fam, 1, "Alex");
	fe_open(&screen_multiplayer_connect_impl);
	screen_mpc_test_set_state(FE_MPC_CONNECTING);
	const char* drawn = jr_draw(&screen_multiplayer_connect_impl);
	if(strcmp(drawn, "Move|Select|Cancel"))
		fprintf(stderr, "connecting hints (family %d): \"%s\"\n", (int)fam, drawn);
	assert(jr_hint_count == 3 && !strcmp(drawn, "Move|Select|Cancel")
		   && "the Connecting card does not draw Move / Select / Cancel");
	screen_mpc_test_set_state(FE_MPC_ERROR);
	drawn = jr_draw(&screen_multiplayer_connect_impl);
	assert(jr_hint_count == 3 && !strcmp(drawn, "Move|Select|Back")
		   && "the error page's hint row changed");
}

/* ---- E: plain player words on the error page (UI05-ERRWORDS) ------------
 * Real Wii (J/wii/UIINTEG2W-RESULT.md row uiw2d_cf): a connect to an address
 * with no listener showed "connect -116 to 192.168.4.27:25599" as the reason.
 * The page shows short plain words chosen by the failure's KIND (mp_end: 1 =
 * the server's kick text, anything else = our own transport text); the raw
 * text stays in the log and the heartbeat's mp_end_reason only.
 * Pre-play failures enter through the screen's REAL outcome poll (the rig's
 * opt-in fake transport, fe_mp_live); mid-play ones through the real latch.
 * Every mismatch is printed, then counted, so a RED run names them all. */
#ifdef MPC_DISCONNECT_LOCAL
#define JR_LOCAL MPC_DISCONNECT_LOCAL
#define JR_DISCONNECT(raw, kind) \
	screen_multiplayer_connect_show_disconnected((raw), (kind))
#else /* RED against the parent: the latch carried no kind */
#define JR_LOCAL 0x100u
#define JR_DISCONNECT(raw, kind) \
	((void)(kind), screen_multiplayer_connect_show_disconnected((raw)))
#endif
static int jr_word_fails;
static void jr_page_text(char* all, size_t cap) {
	char line[256];
	all[0] = '\0';
	for(size_t i = 0; screen_mpc_test_reason_line(i, line, sizeof(line)); i++) {
		if(all[0]) strncat(all, " ", cap - strlen(all) - 1);
		strncat(all, line, cap - strlen(all) - 1);
	}
}
static void jr_check(const char* raw, unsigned kind, const char* want,
					 const char* title) {
	char all[600];
	jr_page_text(all, sizeof(all));
	/* Compared without spaces: a long unbroken kick wraps into lines. */
	char a[600], w[600];
	size_t na = 0, nw = 0;
	for(const char* p = all; *p; p++) if(*p != ' ') a[na++] = *p;
	for(const char* p = want; *p && nw + 1 < sizeof(w); p++) if(*p != ' ') w[nw++] = *p;
	a[na] = w[nw] = ' ';
	bool ok = screen_mpc_test_state() == FE_MPC_ERROR && !strcmp(a, w)
		&& !strcmp(screen_mpc_test_error_title(), title);
	if(!ok) {
		fprintf(stderr, "WORDS MISMATCH raw \"%s\" kind %u: shown \"%s\" / %s,"
				" want \"%s\" / %s\n", raw, kind, all,
				screen_mpc_test_error_title(), want, title);
		jr_word_fails++;
	}
}
/* Before the world: the screen polls the status the transport published. */
static void jr_remote(unsigned mp_end, const char* raw, const char* want) {
	fe_mp_live = true;
	memset(&fe_mp_status, 0, sizeof(fe_mp_status));
	fe_open(&screen_multiplayer_connect_impl);
	assert(screen_mpc_test_state() == FE_MPC_CONNECTING);
	fe_mp_status.generation = 1;
	fe_mp_status.state = REMOTE_DISCONNECTED;
	fe_mp_status.mp_end = mp_end;
	snprintf(fe_mp_status.reason, sizeof(fe_mp_status.reason), "%s", raw);
	fe_step();
	jr_check(raw, mp_end, want, "Can't connect");
	fe_mp_live = false;
}
/* In the world: main.c's teardown seam hands over the text and its kind. */
static void jr_play(unsigned kind, const char* raw, const char* want) {
	fe_open(&screen_multiplayer_connect_impl);
	JR_DISCONNECT(raw, kind);
	fe_current = &screen_multiplayer_connect_impl;
	fe_step();
	jr_check(raw, kind, want, "Disconnected");
}
static void case_err_words(void) {
	/* wave 2: the locked two lines (jr_page_text joins lines with a space) */
	const char* no_answer = "The server did not answer. It may be off, or "
							"the address is wrong.";
	const char* refused = "The server refused the connection.";
	const char* no_address = "Can't find that server address.";
	const char* generic = "Couldn't connect to the server.";
	const char* closed = "The server closed the connection.";
	const char* lost = "The connection to the server was lost.";
	char longkick[256], bounded[128];
	memset(longkick, 'k', 250);
	longkick[250] = '\0';
	memset(bounded, 'k', 100);
	bounded[100] = '\0';
	jr_word_fails = 0;
	jr_open(FE_REMOTE, 1, "Alex");

	/* Transport kinds: plain mapped lines (the real-Wii line first). */
	jr_remote(4, "connect -116 to 192.168.4.27:25599", no_answer);
	jr_remote(4, "connect -111 to 10.0.0.2:25565", refused);
	jr_remote(4, "connect -118 to 10.0.0.2:25565", no_address);
	jr_remote(4, "connect -114 to 10.0.0.2:25565", no_address);
	jr_remote(4, "connect -117 to 10.0.0.2:25565", no_address);
	jr_remote(4, "hostname lookup failed", no_address);
	jr_remote(4, "connect failed or timed out", no_answer);
	jr_remote(2, "remote closed the socket, login, rx=5, gen=2", closed);
	jr_remote(6, "online-mode authentication is unsupported",
			  "This server needs an online account login, which isn't "
			  "supported.");
	jr_remote(5, "this server's world does not fit this console (900 "
			  "columns, 4096 KB backing)",
			  "This server's world is too big for the Wii.");
	/* Unknown codes and diagnostics: the generic line, never the raw text. */
	jr_remote(4, "connect -22 to 10.0.0.2:25565", generic);
	jr_remote(3, "socket read failed (-104), handshake, rx=0, gen=3", generic);
	jr_remote(6, "remote Packet51 zlib failure", generic);
	jr_remote(6, "decoder parked in phase 7 on packet 0x33", generic);
	jr_remote(0, "", generic);
	/* Kick kind: the server's own words whatever they start with (the
	 * collision cases), control bytes cleaned, bounded to Beta's 100. */
	jr_remote(1, "The server is full!", "The server is full!");
	jr_remote(1, "socket closed by admin: you are banned",
			  "socket closed by admin: you are banned");
	jr_remote(1, "remote login refused: not whitelisted",
			  "remote login refused: not whitelisted");
	jr_remote(1, "connect 5 times too fast\x01", "connect 5 times too fast");
	jr_remote(1, "kicked by the server (no reason given)", closed);
	jr_remote(1, "invalid disconnect reason encoding", closed);
	jr_remote(1, longkick, bounded);

	/* Wii network bring-up failure and a dropped request. */
	fe_net_state = NET_BRINGUP_FAILED;
	snprintf(fe_net_error, sizeof(fe_net_error), "if_config failed (-6), "
			 "attempt 3/3");
	fe_open(&screen_multiplayer_connect_impl);
	fe_step();
	jr_check(fe_net_error, 0, "The Wii couldn't connect to the network.",
			 "Can't connect");
	fe_net_state = NET_BRINGUP_READY;
	fe_net_error[0] = '\0';
	fe_mp_live = true;
	memset(&fe_mp_status, 0, sizeof(fe_mp_status));
	fe_open(&screen_multiplayer_connect_impl);
	/* After the connect is queued (reset discards a stale notice). */
	snprintf(fe_mp_drop, sizeof(fe_mp_drop), "Busy: local workers still "
			 "retiring");
	fe_step();
	jr_check("Busy: local workers still retiring", 0, generic, "Can't connect");
	fe_mp_live = false;
	fe_mp_drop[0] = '\0';

	/* Mid-play, the kind travels with the latch. */
	jr_play(1, "socket closed by admin: you are banned",
			"socket closed by admin: you are banned");
	jr_play(1, "remote login refused: not whitelisted",
			"remote login refused: not whitelisted");
	jr_play(1, "Flying is not enabled on this server",
			"Flying is not enabled on this server");
	jr_play(1, longkick, bounded);
	jr_play(3, "socket read failed (-104), play, rx=99, gen=4", lost);
	jr_play(2, "remote closed the socket, play, rx=99, gen=4", closed);
	jr_play(4, "connect -116 to 10.0.0.2:25565", no_answer);
	jr_play(0, "decoder parked in phase 7 on packet 0x33", lost);
	jr_play(JR_LOCAL, "Connection stalled", "Connection stalled");

	/* Try again from plain words still re-enters the connect path. */
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	jr_remote(4, "connect -116 to 192.168.4.27:25599", no_answer);
	unsigned sets = fe_screen_sets;
	fe_tap(r.click);
	assert(fe_screen_sets == sets && screen_mpc_test_state() == FE_MPC_ERROR
		   && "Try again did not re-enter the connect path");

	if(jr_word_fails)
		fprintf(stderr, "%d error-page word mismatches\n", jr_word_fails);
	assert(jr_word_fails == 0 && "the error page does not show plain words");
}

/* ---- M: the MOTD line under the server name (r3, maintainer) -------------- */
static void case_motd(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	struct gutil_button_bounds row;
	const struct jr_drawn* d;
	jr_open(FE_REMOTE, 6, "Alex");
	jr_draw(&screen_multiplayer_setup_impl);
	row = jr_rect(JR_ROW0);
	d = jr_drawn_text("Server 00");
	assert(d && d->y == row.y + 13 && !jr_drawn_small(row)
		   && "a row with no ping answer is not the locked single line");
	/* A ping result with a MOTD: the line is drawn as is, small and grey,
	 * under the name (which moves up) and inside the locked 42-px row. */
	screen_mps_test_set_row_status(0, 40, "A Minecraft Server", 3, 20);
	screen_mps_test_set_row_status(1, 40, "Second line", 3, 20);
	jr_draw(&screen_multiplayer_setup_impl);
	d = jr_drawn_text("A Minecraft Server");
	assert(d && "the Join row does not draw the server's MOTD");
	assert(d->x == 112 && d->y == row.y + 24 && d->size == 12
		   && d->y + d->size <= row.y + row.height
		   && "the MOTD is not the small line under the name, inside the row");
	assert(d->r == d->g && d->g == d->b && d->r >= 0xA0 && d->r < 0xE0
		   && "the MOTD line is not grey");
	d = jr_drawn_text("Server 00");
	assert(d && d->y == row.y + 5 && d->size == 16
		   && "the server name did not move up to make room for the MOTD");
	d = jr_drawn_text("Second line"); /* a row that is not highlighted */
	assert(d && d->r == 0xA0 && d->g == 0xA0 && d->b == 0xA0);
	assert(jr_drawn_text("3 of 20 players"));
	/* A long one never runs into the right-hand status text: what is drawn
	 * is the MOTD itself or a prefix of it ending in "..." (fep_text_fit, the
	 * shared fitter; this rig's font is one pixel a character, so the cut
	 * itself cannot be forced here). */
	const char* longer = "Welcome to the oldest Beta 1.7.3 survival town on the "
		"whole wide network - no griefing, be kind, have fun!";
	screen_mps_test_set_row_status(1, 40, longer, 3, 20);
	jr_draw(&screen_multiplayer_setup_impl);
	d = jr_drawn_small(jr_rect(JR_ROW0 + 1));
	assert(d);
	size_t len = strlen(d->s);
	assert((!strcmp(d->s, longer)
			|| (len > 3 && len < strlen(longer) && !strcmp(d->s + len - 3, "...")
				&& !strncmp(d->s, longer, len - 3)))
		   && "the drawn MOTD is neither the MOTD nor an ellipsised prefix");
	assert(d->x + gutil_font_width(d->s, 12)
			   <= 572 - 12 - gutil_font_width("3 of 20 players", 16)
		   && "the MOTD line runs into the row's status text");
#ifndef JR_RED_R2_PRODUCT
	/* Fitted when the result arrives -- never by a frame. */
	unsigned fits = screen_mps_test_motd_fits();
	for(int k = 0; k < 240; k++) {
		fe_step();
		fe_render(&screen_multiplayer_setup_impl);
	}
	fe_tap(r.down);
	fe_tap(r.up);
	fe_render(&screen_multiplayer_setup_impl);
	assert(screen_mps_test_motd_fits() == fits
		   && "the MOTD line is fitted again on idle frames");
#endif
	/* No answer, an answer without a status (a server with no 0xFE reply) and
	 * a blank MOTD keep the locked single-line row. */
	screen_mps_test_set_row_status(2, -1, NULL, -1, -1);
	jr_draw(&screen_multiplayer_setup_impl);
	d = jr_drawn_text("Server 02");
	row = jr_rect(JR_ROW0 + 2);
	assert(d && d->y == row.y + 13 && !jr_drawn_small(row));
	screen_mps_test_set_row_status(2, 55, NULL, -1, -1);
	jr_draw(&screen_multiplayer_setup_impl);
	assert(!jr_drawn_small(row) && jr_drawn_text("55 ms"));
	screen_mps_test_set_row_status(2, 55, "   ", 1, 8);
	jr_draw(&screen_multiplayer_setup_impl);
	assert(!jr_drawn_small(row));
	/* The line follows its row when the list scrolls. */
	for(int k = 0; k < 3; k++)
		fe_tap(r.down);
	assert(screen_mps_test_page() == 1);
	jr_draw(&screen_multiplayer_setup_impl);
	row = jr_rect(JR_ROW0 + 1);
	d = jr_drawn_small(row);
	assert(row.y == 186 && d && d->y == row.y + 24
		   && !jr_drawn_text("A Minecraft Server"));
	/* Re-opening the tab restarts the sweep: the old line is forgotten until
	 * the new answer comes. */
	fe_open(&screen_multiplayer_setup_impl);
	jr_draw(&screen_multiplayer_setup_impl);
	struct gutil_button_bounds list = {56, 186, 528, 48 * 2 + 42};
	assert(!jr_drawn_text("A Minecraft Server") && !jr_drawn_small(list)
		   && "a stale MOTD survived the restart of the ping sweep");
}

/* ---- F: Refresh, the hint row's action (r3, maintainer) ------------------- */
static void case_refresh(enum fe_family fam, bool remapped) {
	struct fe_roles r = fe_roles_for(fam);
	/* gui_drop: the shipped table's code, else input.c's own default. */
	int drop = fe_code_for(fam, "gui_drop");
	if(drop < 0)
		drop = fam == FE_REMOTE ? 7 : fam == FE_CLASSIC ? 213 : 408;

	/* The hint row as DRAWN: five, Refresh the fourth, Move and Back kept. */
	jr_open(fam, 3, "Alex");
	const char* drawn = jr_draw(&screen_multiplayer_setup_impl);
	if(strcmp(drawn, "Move|Join|Tab|Refresh|Back"))
		fprintf(stderr, "join hints (family %d): %d \"%s\"\n", (int)fam,
				jr_hint_count, drawn);
	assert(jr_hint_count == 5 && !strcmp(drawn, "Move|Join|Tab|Refresh|Back")
		   && "the Join list's hint row is not Move / Join / Tab / Refresh / Back");
	fe_tap(r.right);
	drawn = jr_draw(&screen_multiplayer_setup_impl);
	assert(jr_hint_count == 5 && !strcmp(drawn, "Move|Select|Tab|Refresh|Back"));
	/* Nothing to ping: no Refresh hint. */
	jr_open(fam, 0, "Alex");
	drawn = jr_draw(&screen_multiplayer_setup_impl);
	assert(jr_hint_count == 4 && !strcmp(drawn, "Move|Select|Tab|Back")
		   && "Refresh is advertised with no saved server");

	/* One press never does two things: where a remap puts Refresh on a tab
	 * key, the tab key wins and nothing is refreshed. */
	if(drop == r.page || drop == r.previous || drop == r.close) {
		assert(remapped && "the shipped table binds Refresh to another Join role");
		jr_open(fam, 3, "Alex");
		screen_mps_test_set_ping_cursor(3);
		fe_tap(drop);
		assert(fe_screen_last != NULL
			   && fe_screen_last != &screen_multiplayer_connect_impl);
		return;
	}

	/* By pad. While the sweep is still running the press is refused (0.1.1's
	 * rule); once it has finished the press restarts it, on this tab. */
	jr_open(fam, 3, "Alex");
	fe_tap(r.down);
	screen_mps_test_set_row_status(0, 40, "Hello", 1, 20);
	assert(!screen_mps_test_refresh_enabled());
	unsigned sounds = fe_ui_sounds;
	fe_tap(drop);
	jr_draw(&screen_multiplayer_setup_impl);
	assert(fe_ui_sounds == sounds && fe_screen_last == NULL
		   && jr_drawn_text("1 of 20 players")
		   && "Refresh acted while a sweep was still running");
	screen_mps_test_set_ping_cursor(3); /* the sweep has finished */
	assert(screen_mps_test_refresh_enabled());
	fe_tap(drop);
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && "Refresh left the Join tab");
	jr_draw(&screen_multiplayer_setup_impl);
	assert(!screen_mps_test_refresh_enabled()
		   && !jr_drawn_text("1 of 20 players") && !jr_drawn_text("Hello")
		   && fe_ui_sounds == sounds + 1
		   && "the Refresh button did not restart the ping sweep");
	assert(screen_mps_test_selection() == 1
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "Refresh moved the selection or the highlight");
	fe_step();
	assert(screen_mps_focus_is_join());
}
static void case_refresh_pointer(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	jr_open(FE_REMOTE, 3, "Alex");
	screen_mps_test_set_row_status(0, 40, "Hello", 1, 20);
	screen_mps_test_set_ping_cursor(3);
	struct gutil_button_bounds cell = jr_rect(JR_REFRESH);
	struct gutil_button_bounds back = jr_rect(JR_BACK);
	assert(cell.x >= 32 && cell.x + cell.width <= 608 && cell.y >= 24
		   && cell.y + cell.height <= 456 && cell.y >= back.y + back.height
		   && "the Refresh hint is outside the safe area or over the card");
	/* 2. The pointer arrives on Refresh and A is pressed that frame. */
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	jr_aim(cell);
	fe_tap(r.click);
	assert(screen_mps_test_refresh_enabled() && fe_screen_last == NULL
		   && "A refreshed on the frame the pointer reached the hint");
	/* 1. Settled on Refresh, the highlight on a joinable server: the fresh
	 *    press refreshes -- it never joins, and the highlight does not move. */
	fe_step();
	assert(screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "the pointer on the Refresh hint took the highlight");
	assert(!screen_mps_focus_is_join());
	unsigned sounds = fe_ui_sounds;
	fe_tap(r.click);
	jr_draw(&screen_multiplayer_setup_impl);
	assert(fe_screen_last == NULL && screen_mps_test_view() == FE_MPS_MAIN
		   && !screen_mps_test_refresh_enabled() && !jr_drawn_text("Hello")
		   && fe_ui_sounds == sounds + 1
		   && screen_mps_test_focus() == MPS_FOCUS_LIST_ORD
		   && "a settled, fresh press on the Refresh hint did not refresh");
	/* While that sweep runs, the same settled press does nothing. */
	fe_step();
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds + 1 && fe_screen_last == NULL);
	/* 3. The rest of the hint row stays dead: the cells left and right of
	 *    Refresh (Tab, Back) and the Move legend at the row's left end. */
	screen_mps_test_set_ping_cursor(3);
	const float dead[][2] = {
		{cell.x - 24.0F, cell.y + cell.height / 2.0F},
		{cell.x + cell.width + 24.0F, cell.y + cell.height / 2.0F},
		{110.0F, cell.y + cell.height / 2.0F}};
	for(size_t k = 0; k < sizeof(dead) / sizeof(dead[0]); k++) {
		fe_pointer(dead[k][0], dead[k][1]);
		fe_step();
		fe_step();
		fe_tap(r.click);
		assert(fe_ui_sounds == sounds + 1 && fe_screen_last == NULL
			   && screen_mps_test_refresh_enabled()
			   && "A acted with the pointer on another part of the hint row");
	}
	/* 4. Lost for one frame (+ D-pad), back over Refresh with A: nothing. */
	jr_rest(cell);
	fe_pointer_off();
	fe_tap(r.down);
	jr_aim(cell);
	fe_tap(r.click);
	assert(screen_mps_test_refresh_enabled() && fe_ui_sounds == sounds + 1
		   && fe_screen_last == NULL);
	fe_pointer_off();
}

static void case_pointer_remove(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	/* 1. Pointer on Back, D-pad to Remove server: A leaves, never removes. */
	jr_open(FE_REMOTE, 3, "Alex");
	jr_open_edit(&r);
	jr_rest(jr_sub_rect(JR_SUB_BACK));
	jr_focus_remove(&r);
	jr_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && screen_mps_test_server_count() == 3
		   && "A opened Remove server while the pointer rested on Back");
	/* 2 + 3. Blank space, and the arrival frame. */
	jr_open(FE_REMOTE, 3, "Alex");
	jr_open_edit(&r);
	jr_focus_remove(&r);
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	jr_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_EDIT
		   && "A acted on the highlight with the pointer on blank space");
	jr_aim(jr_sub_rect(JR_SUB_REMOVE));
	jr_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_EDIT
		   && "A acted on the frame the pointer reached Remove server");
	/* 4. Lost for one frame (+ D-pad): the highlight ends on Back; coming
	 *    back over Remove server with A does nothing. */
	fe_step();
	fe_step();
	assert(screen_mps_test_parent_focus() == JR_SUB_REMOVE);
	fe_pointer_off();
	fe_tap(r.left);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK
		   && "the frame the pointer was lost did not end on Back");
	jr_aim(jr_sub_rect(JR_SUB_REMOVE));
	fe_tap(r.click);
	assert(fe_screen_last == NULL && screen_mps_view() == SCREEN_MPS_VIEW_EDIT);
	/* Settled, fresh press: the confirmation opens (it removes nothing). */
	fe_step();
	fe_step();
	fe_tap(r.click);
	assert(fe_screen_last == &screen_confirm
		   && screen_mps_test_server_count() == 3);
	/* The typed opener is DESTRUCTIVE: with the pointer on screen and off
	 * both answers, A removes nothing -- not even after the D-pad walks to
	 * "Remove server". */
	fe_current = &screen_confirm;
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	fe_tap(r.left);
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	fe_tap(r.click);
	assert(fe_screen_last == &screen_confirm
		   && screen_mps_test_server_count() == 3
		   && "the D-pad's Remove server fired with the pointer on screen");
	fe_tap(r.close);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && screen_mps_test_server_count() == 3);
	fe_pointer_off();
}
static void case_pointer_forms(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	/* Add a server. 3: blank space -- the form opens on its name field, so a
	 * directional fallback would open the keyboard. */
	jr_open(FE_REMOTE, 1, "Alex");
	fe_tap(r.down);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_ADD
		   && screen_mps_test_parent_focus() == JR_SUB_FIELD_A);
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	jr_tap(r.click);
	assert(!screen_mps_test_editor_open()
		   && screen_mps_view() == SCREEN_MPS_VIEW_ADD
		   && "A typed into the highlighted field with the pointer on blank");
	/* 2: the pointer reaches the address field and A arrives that frame. */
	jr_aim(jr_sub_rect(JR_SUB_FIELD_B));
	jr_tap(r.click);
	assert(!screen_mps_test_editor_open());
	/* 1: pointer rests on Back, D-pad to the name field: A leaves. */
	jr_rest(jr_sub_rect(JR_SUB_BACK));
	jr_tap(r.up);
	jr_tap(r.up);
	assert(screen_mps_test_parent_focus() == JR_SUB_FIELD_A);
	jr_tap(r.click);
	assert(screen_mps_view() == SCREEN_MPS_VIEW_MAIN
		   && !screen_mps_test_editor_open()
		   && "A opened the D-pad's field while the pointer rested on Back");

	/* Direct connect. 4: the loss frame ends on Back; the pointer coming
	 * back over the field with A does nothing. 5: then D-pad + A works. */
	jr_open(FE_REMOTE, 1, "Alex");
	fe_tap(r.right);
	assert(screen_mps_test_focus() == JR_DIRECT);
	fe_tap(r.click);
	fe_step();
	assert(screen_mps_view() == SCREEN_MPS_VIEW_DIRECT);
	jr_rest(jr_sub_rect(JR_SUB_FIELD_A));
	fe_pointer_off();
	jr_tap(r.up);
	assert(screen_mps_test_parent_focus() == JR_SUB_BACK
		   && "the frame the pointer was lost did not end on Back");
	jr_aim(jr_sub_rect(JR_SUB_FIELD_A));
	jr_tap(r.click);
	assert(!screen_mps_test_editor_open()
		   && screen_mps_view() == SCREEN_MPS_VIEW_DIRECT);
	fe_pointer_off();
	fe_step();
	fe_step();
	jr_tap(r.up);
	assert(screen_mps_test_parent_focus() == JR_SUB_FIELD_A);
	jr_tap(r.click);
	assert(screen_mps_test_editor_open()
		   && "with the pointer off screen, D-pad + A did not open the field");
}
static void case_pointer_connect(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	/* Connecting. The rig has no transport, so an idle CONNECTING frame
	 * falls to the error page; the pointer is therefore settled first and the
	 * page set for the frame of the press. (200, 312) is inside Cancel -- and
	 * inside Try again, the same button id, on the error page.)
	 * 3: blank space does not cancel. 2: nor the arrival frame. */
	jr_open(FE_REMOTE, 1, "Alex");
	fe_open(&screen_multiplayer_connect_impl);
	fe_pointer(5.0F, 5.0F);
	fe_step();
	fe_step();
	screen_mpc_test_set_state(FE_MPC_CONNECTING);
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last == NULL
		   && screen_mpc_test_state() == FE_MPC_CONNECTING
		   && "A cancelled the connection with the pointer on blank space");
	fe_pointer(200.0F, 312.0F);
	fe_tap(r.click);
	assert(fe_screen_last == NULL
		   && screen_mpc_test_state() == FE_MPC_CONNECTING
		   && "A cancelled on the frame the pointer reached Cancel");
	/* Settled on that button, a fresh press cancels. */
	fe_open(&screen_multiplayer_connect_impl);
	fe_pointer(200.0F, 312.0F);
	fe_step();
	fe_step();
	screen_mpc_test_set_state(FE_MPC_CONNECTING);
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && "a settled, fresh press on Cancel did not cancel");
	/* 5: pointer off screen, A cancels. */
	fe_pointer_off();
	fe_open(&screen_multiplayer_connect_impl);
	screen_mpc_test_set_state(FE_MPC_CONNECTING);
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_setup_impl);

	/* The error page (the rig's transport refuses the request). */
	/* 1: pointer rests on Back, D-pad to Try again: A leaves, no retry. */
	fe_open(&screen_multiplayer_connect_impl);
	assert(screen_mpc_test_state() == FE_MPC_ERROR);
	jr_rest(jr_mpc_rect(1));
	fe_tap(r.left);
	assert(screen_mpc_test_focus() == 0);
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_screen_last == &screen_multiplayer_setup_impl
		   && "A retried while the pointer rested on Back");
	/* 3: blank space and the hint row. */
	fe_open(&screen_multiplayer_connect_impl);
	fe_pointer(320.0F, 444.0F);
	fe_step();
	fe_step();
	unsigned sounds = fe_ui_sounds;
	fe_screen_last = NULL;
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds && fe_screen_last == NULL
		   && screen_mpc_test_state() == FE_MPC_ERROR
		   && "A retried with the pointer on the hint row");
	/* 2: the arrival frame on Try again. */
	jr_aim(jr_mpc_rect(0));
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds && "A retried on the pointer's arrival frame");
	/* 4: lost for one frame (+ D-pad): ends on Back; back over Try again
	 *    with A: nothing. Then settled + fresh: it retries. */
	fe_step();
	fe_step();
	fe_pointer_off();
	fe_tap(r.left);
	assert(screen_mpc_test_focus() == 1
		   && "the frame the pointer was lost did not end on Back");
	jr_aim(jr_mpc_rect(0));
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds && fe_screen_last == NULL);
	fe_step();
	fe_tap(r.click);
	assert(fe_ui_sounds == sounds + 1
		   && screen_mpc_test_state() == FE_MPC_ERROR && fe_screen_last == NULL
		   && "a settled, fresh press on Try again did not retry");
	fe_pointer_off();
}

int main(int argc, char** argv) {
	/* An optional case name runs that r2 case alone (the RED logs). */
	const char* only = argc > 1 ? argv[1] : NULL;
	remove(JR_RUN_DIR "/config.json");
	remove(JR_RUN_DIR "/config_wii.json");
	remove(JR_RUN_DIR "/" FE_REMAP_CONFIG);
	fe_rmdir(JR_RUN_DIR "/" FE_SAVES_DIR);
	fe_rmdir(JR_RUN_DIR);
	assert((fe_mkdir(JR_RUN_DIR) == 0 || errno == EEXIST)
		   && "could not create the scratch run directory");
	fe_copy_file("config_wii.json", JR_RUN_DIR "/config_wii.json");
	assert(fe_chdir(JR_RUN_DIR) == 0 && "could not enter the scratch run dir");

	for(int remapped = 0; remapped < 2; remapped++) {
		fe_config_open(remapped != 0);
		fe_saves(0);
		if(only) {
			if(!strcmp(only, "strip")) case_shared_strip();
			else if(!strcmp(only, "name-loss")) case_name_loss_frame();
			else if(!strcmp(only, "settle")) case_settle_reset();
			else if(!strcmp(only, "edit-form")) case_remove_server(FE_REMOTE);
			else if(!strcmp(only, "list-loss")) case_list_loss_frame();
			else if(!strcmp(only, "connect-hints")) case_connect_hints(FE_REMOTE);
			else if(!strcmp(only, "motd")) case_motd();
			else if(!strcmp(only, "refresh-hint")) case_refresh(FE_REMOTE, remapped != 0);
			else if(!strcmp(only, "refresh-pointer")) case_refresh_pointer();
			else if(!strcmp(only, "err-words")) case_err_words();
			else if(!strcmp(only, "connect-card")) case_connect_card_w2();
			else assert(!"unknown case name");
			printf("PASS %s\n", only);
			continue;
		}
		/* Checklist 5 as well: every case below runs on the Classic and the
		 * GameCube pad (no pointer) and on the Remote with it lowered. */
		for(int fam = 0; fam < FE_FAMILY_COUNT; fam++) {
			case_scroll((enum fe_family)fam);
			puts("PASS S scroll");
			case_join_fail_retry((enum fe_family)fam);
			puts("PASS J join / fail / retry");
			case_name_gate((enum fe_family)fam);
			puts("PASS N name gate");
			case_add_server((enum fe_family)fam);
			puts("PASS A add server");
			case_remove_server((enum fe_family)fam);
			puts("PASS R remove server");
		}
		case_geometry();
		puts("PASS G geometry");
		case_connect_card_w2();
		puts("PASS W2 connect card 90,134 460x212, two reason lines, bars + X");
		case_pointer_list();
		puts("PASS P list");
		case_pointer_remove();
		puts("PASS P edit form / remove");
		case_shared_strip();
		puts("PASS T shared strip");
		case_name_loss_frame();
		puts("PASS K name keyboard loss frame");
		case_settle_reset();
		puts("PASS X settle reset");
#ifndef JR_RED_OLD_PRODUCT
		for(int fam = 0; fam < FE_FAMILY_COUNT; fam++)
			case_lock_words((enum fe_family)fam);
		puts("PASS L locked words / status icon");
#endif
		case_pointer_forms();
		puts("PASS P forms");
		case_pointer_connect();
		puts("PASS P connect");
		case_list_loss_frame();
		puts("PASS B list loss frame");
		for(int fam = 0; fam < FE_FAMILY_COUNT; fam++) {
			case_connect_hints((enum fe_family)fam);
			case_refresh((enum fe_family)fam, remapped != 0);
		}
		puts("PASS H connecting hints");
		case_motd();
		puts("PASS M motd line");
		case_refresh_pointer();
		puts("PASS F refresh");
		case_err_words();
		puts("PASS E plain error words");
	}

	screen_multiplayer_connect = NULL;
	screen_multiplayer_setup = NULL;
	fe_saves(0);
	fe_rmdir(FE_SAVES_DIR);
	remove(FE_REMAP_CONFIG);
	remove("config_wii.json");
	remove("config.json");
	config_destroy(&gstate.config_user);
	assert(fe_chdir("..") == 0);
	fe_rmdir(JR_RUN_DIR);
	puts("PASS ui lock join route");
	return 0;
}
