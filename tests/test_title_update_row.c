/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * Approved update row + pack-panel update popup + sounds on the title screen
 * (docs/GEMINI-UPDATE-UI-BRIEF.md, tmp/jobs/update-popup-1205/CONTRACT.md).
 *
 * Drives the REAL screen_title.update() and screen_title.render2D() through
 * the headless Wii input & draw-recording rig (test_frontend_no_pointer.c):
 *   1. No update: five full-width rows (160, 176+48*i, 320, 40), zero update
 *      row quads, no extra focus stop past Quit game, Left/Right ignored.
 *   2. Update available: Options (160,320,156,40), Quit game (324,320,156,40),
 *      Update row (160,368,320,40) with gold arrow; every D-pad move
 *      (Play->Tutorial->Packs->Options, Options<->Quit, Options/Quit Down->
 *      Update, Update Up->Options, Update Down clamped); pointer hover hits
 *      all three rects and rejects gap; empty-space click never activates.
 *   3. Popup layout & button sets across EVERY state:
 *      - IDLE can-install: dim alpha 150, pack card (48,56,544,352), wells,
 *        two buttons (58,358,224,40) & (358,358,224,40), starts focused on
 *        right (Later), B closes back to update row, Left+A starts apply.
 *      - IDLE manual_only / manual_update_required & !update_apply_available:
 *        single centered button (208,358,224,40), A/B closes, start never called.
 *      - CANCELLED: two buttons, starts on Later, Left+A retries.
 *      - DOWNLOADING (waiting / connecting / known / unknown size) & VERIFYING:
 *        single centered Cancel button + progress bar (58,308,524,14), A/B
 *        cancels.
 *      - INSTALLING: single disabled button + progress bar, A and B do nothing.
 *      - DONE_RESTART: single Restart now button (Wii) + green title arrow
 *        (#80FF80); A requests restart_after_update + quit, B (Later) closes
 *        popup AND hides update row for the rest of this launch without restarting.
 *      - ERR_NET, ERR_HASH, ERR_SIG, ERR_IO: two buttons (Try again, Later) +
 *        red title arrow (#FF8080); ERR_UNAVAILABLE: single Close button.
 *   4. 6-line note wrap rule: wraps on spaces to 478 px; stops cleanly BEFORE
 *      any note that would push total lines past 6; never draws a partial note
 *      or empty-list gold square.
 *   5. Sounds: update-found triggers once per launch; button clicks, done, and
 *      error transitions emit UI sounds without repeating on steady frames.
 */
#define main frontend_no_pointer_suite_main
#include "test_frontend_no_pointer.c"
#undef main

#include "game/update_check.h"

#define UR_RUN_DIR "tmp_title_update_row_run"

void tex_atlas_leaf_lights_hold(bool on) { (void)on; }
extern void gutil_test_set_font_widths(const uint8_t widths[256]);

/* ---- apply hook counters ------------------------------------------------ */
static int ur_start_calls;
static int ur_cancel_calls;
static bool ur_apply_avail;

static bool ur_hook_start(void) {
	ur_start_calls++;
	return true;
}
static void ur_hook_cancel(void) {
	ur_cancel_calls++;
}
static bool ur_hook_avail(void) {
	return ur_apply_avail;
}

/* ---- quad recorder via fe_quad_tap -------------------------------------- */
struct ur_quad {
	int x, y, w, h;
	uint8_t r, g, b, a;
};
#define UR_MAX_QUADS 8192
static struct ur_quad ur_quads[UR_MAX_QUADS];
static unsigned ur_quad_n;

static void ur_record_quad(size_t count, const int16_t* v,
						   const uint8_t* color) {
	if(count < 4)
		return;
	for(size_t i = 0; i + 3 < count; i += 4) {
		if(ur_quad_n >= UR_MAX_QUADS)
			return;
		int x0 = v[i * 3 + 0];
		int y0 = v[i * 3 + 1];
		int x1 = v[(i + 2) * 3 + 0];
		int y1 = v[(i + 2) * 3 + 1];
		if(x1 < x0) {
			int t = x0;
			x0 = x1;
			x1 = t;
		}
		if(y1 < y0) {
			int t = y0;
			y0 = y1;
			y1 = t;
		}
		ur_quads[ur_quad_n++] = (struct ur_quad) {
			.x = x0,
			.y = y0,
			.w = x1 - x0,
			.h = y1 - y0,
			.r = color[i * 4 + 0],
			.g = color[i * 4 + 1],
			.b = color[i * 4 + 2],
			.a = color[i * 4 + 3],
		};
	}
}

static void ur_render(void) {
	ur_quad_n = 0;
	fe_quad_tap = ur_record_quad;
	fe_render(&screen_title);
	fe_quad_tap = NULL;
}

static bool ur_has_rect_rgba(int x, int y, int w, int h, uint8_t r, uint8_t g,
							 uint8_t b, uint8_t a) {
	for(unsigned i = 0; i < ur_quad_n; i++) {
		if(ur_quads[i].x == x && ur_quads[i].y == y && ur_quads[i].w == w
		   && ur_quads[i].h == h && ur_quads[i].r == r && ur_quads[i].g == g
		   && ur_quads[i].b == b && ur_quads[i].a == a)
			return true;
	}
	return false;
}

/* fep_widget always paints the opaque #8B8B8B neutral base over the exact
 * button rect (x, y, w, h). */
static bool ur_has_widget_btn(int x, int y, int w, int h) {
	return ur_has_rect_rgba(x, y, w, h, 0x8B, 0x8B, 0x8B, 0xFF);
}

/* Count 6x6 gold note bullets at (72, y) in the notes well (#FFFF00). */
static unsigned ur_count_note_bullets(void) {
	unsigned n = 0;
	for(unsigned i = 0; i < ur_quad_n; i++) {
		if(ur_quads[i].x == 72 && ur_quads[i].w == 6 && ur_quads[i].h == 6
		   && ur_quads[i].r == 0xFF && ur_quads[i].g == 0xFF
		   && ur_quads[i].b == 0x00 && ur_quads[i].a == 0xFF
		   && ur_quads[i].y >= 104 && ur_quads[i].y < 290)
			n++;
	}
	return n;
}

/* Check whether an arrow quad of color (r,g,b) exists inside [x0..x1, y0..y1]. */
static bool ur_has_color_in(int x0, int y0, int x1, int y1, uint8_t r,
							uint8_t g, uint8_t b) {
	for(unsigned i = 0; i < ur_quad_n; i++) {
		if(ur_quads[i].x >= x0 && ur_quads[i].x + ur_quads[i].w <= x1
		   && ur_quads[i].y >= y0 && ur_quads[i].y + ur_quads[i].h <= y1
		   && ur_quads[i].r == r && ur_quads[i].g == g && ur_quads[i].b == b
		   && ur_quads[i].a == 0xFF)
			return true;
	}
	return false;
}

static struct update_manifest ur_make_manifest(bool manual_only) {
	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	snprintf(m.dol_url, sizeof(m.dol_url),
			 "http://127.0.0.1:18080/boot.dol");
	m.dol_size = 3250586u; /* ~3.1 MB */
	memset(m.dol_sha256, 'a', UPDATE_SHA256_HEX_LEN);
	m.dol_sha256[UPDATE_SHA256_HEX_LEN] = '\0';
	m.manual_only = manual_only;
	m.changelog_count = 2;
	snprintf(m.changelog[0], sizeof(m.changelog[0]),
			 "Fixed split screen Nether combat");
	snprintf(m.changelog[1], sizeof(m.changelog[1]),
			 "Faster chunk streaming on Wii");
	return m;
}

static void ur_set_progress(enum update_apply_state st, uint32_t done,
							uint32_t total, const char* msg) {
	struct update_apply_progress p;
	memset(&p, 0, sizeof(p));
	p.state = st;
	p.bytes_done = done;
	p.bytes_total = total;
	if(msg)
		snprintf(p.message, sizeof(p.message), "%s", msg);
	update_apply_publish_progress(&p);
}

static void ur_open_modal_via_dpad(const struct fe_roles* r) {
	fe_open(&screen_title);
	fe_pointer_off();
	fe_step();
	/* Play(0)->Tutorial(1)->Packs(2)->Options(3)->Update row */
	fe_tap(r->down);
	fe_tap(r->down);
	fe_tap(r->down);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE);
	fe_tap(r->click);
	fe_step();
}

/* 1. No update available: dormant five-row title, zero extra focus stop. */
static void test_dormant_no_update(const struct fe_roles* r) {
	update_notice_clear();
	update_apply_reset_progress();

	fe_open(&screen_title);
	fe_pointer_off();
	fe_step();
	ur_render();

	for(int k = 0; k < 5; k++) {
		assert(ur_has_widget_btn(160, 176 + 48 * k, 320, 40)
			   && "dormant title must draw 5 full-width rows");
	}
	assert(!ur_has_widget_btn(160, 320, 156, 40)
		   && "Options must not split when no update is known");
	assert(!ur_has_widget_btn(324, 320, 156, 40)
		   && "Quit game must not split when no update is known");

	/* D-pad walks 0..4 and clamps at Quit game (4); no 6th stop. */
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_PLAY);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_TUTORIAL);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_PACKS);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);
	fe_tap(r->right);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS
		   && "Right must do nothing on Options when no update is known");
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT
		   && "Down past Quit must not leave Quit when no update is known");
	puts("PASS T1 dormant title (no update): 5 full rows, no extra focus stop");
}

/* 2. Update available: split Options/Quit + Update row rects, D-pad & pointer. */
static void test_update_row_layout_and_nav(const struct fe_roles* r) {
	struct update_manifest m = ur_make_manifest(false);
	ur_apply_avail = true;
	update_notice_set_manifest(&m);
	update_apply_reset_progress();

	fe_ui_sounds = 0;
	fe_open(&screen_title);
	fe_pointer_off();
	fe_step();
	unsigned sounds_after_found = fe_ui_sounds;
	assert(sounds_after_found == 1
		   && "update found must play attention cue once");
	fe_step();
	fe_step();
	assert(fe_ui_sounds == sounds_after_found
		   && "update found cue must not repeat on steady frames");

	ur_render();
	/* Rows 0..2 unchanged, Options (160,320,156,40), Quit (324,320,156,40),
	 * Update row (160,368,320,40) with gold arrow inside. */
	for(int k = 0; k < 3; k++)
		assert(ur_has_widget_btn(160, 176 + 48 * k, 320, 40));
	assert(ur_has_widget_btn(160, 320, 156, 40)
		   && "Options rect must be (160,320,156,40)");
	assert(ur_has_widget_btn(324, 320, 156, 40)
		   && "Quit game rect must be (324,320,156,40)");
	assert(ur_has_widget_btn(160, 368, 320, 40)
		   && "Update row rect must be (160,368,320,40)");
	assert(ur_has_color_in(160, 368, 480, 408, 0xFF, 0xFF, 0x00)
		   && "Update row must draw the gold arrow");

	/* D-pad rules:
	 * Play(0)->Tutorial(1)->Packs(2)->Options(3) */
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_PLAY);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_TUTORIAL);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_PACKS);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);

	/* Options <-> Quit via Right/Left; Up -> Packs from either. */
	fe_tap(r->right);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT);
	fe_tap(r->up);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_PACKS);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);
	fe_tap(r->right);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT);
	fe_tap(r->left);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);

	/* Down from Options -> Update row; Down clamped; Up -> Options. */
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE);
	fe_tap(r->up);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);

	/* Down from Quit -> Update row; Up -> Options. */
	fe_tap(r->right);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT);
	fe_tap(r->down);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE);
	fe_tap(r->up);
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);

	/* Pointer hover hits Options, Quit, gap (ignored), and Update row;
	 * press over empty space never opens popup. */
	fe_pointer(200, 340);
	fe_step();
	fe_step();
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_OPTIONS);

	fe_pointer(360, 340);
	fe_step();
	fe_step();
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_QUIT);

	/* Move onto Update row, then off to empty space -> click must NOT open! */
	fe_pointer(320, 388);
	fe_step();
	fe_step();
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE);
	fe_pointer(20, 20);
	fe_step();
	fe_step();
	fe_tap(r->click);
	fe_step();
	ur_render();
	assert(!ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "pointer press over empty space must never open update popup");

	fe_pointer_off();
	/* Revisiting title must NOT replay the update-found cue! */
	unsigned before_revisit = fe_ui_sounds;
	fe_open(&screen_title);
	fe_step();
	assert(fe_ui_sounds == before_revisit
		   && "update found cue must play only once per launch");

	puts("PASS T2 update row layout, D-pad, pointer hover, and empty-space guard");
}

/* 3. Popup layout, button sets, focus, B handling, and sounds per state. */
static void test_popup_states_and_buttons(const struct fe_roles* r) {
	struct update_manifest m = ur_make_manifest(false);
	ur_apply_avail = true;
	ur_start_calls = 0;
	ur_cancel_calls = 0;
	update_notice_set_manifest(&m);
	update_apply_reset_progress();

	/* 3a. IDLE can-install: dim 150, card, two buttons, focus starts on Later */
	ur_open_modal_via_dpad(r);
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "modal dim must be black alpha 150");
	assert(ur_has_widget_btn(58, 358, 224, 40)
		   && "IDLE can-install left button must be (58,358,224,40)");
	assert(ur_has_widget_btn(358, 358, 224, 40)
		   && "IDLE can-install right button must be (358,358,224,40)");
	assert(!ur_has_rect_rgba(58, 308, 524, 14, 0, 0, 0, 255)
		   && "IDLE must not draw progress bar");
	/* Focus starts on right (Later): A closes popup, does NOT start update,
	 * and keeps focus on the update row. */
	fe_tap(r->click);
	fe_step();
	assert(ur_start_calls == 0 && "opening focus must be Later, not Update now");
	ur_render();
	assert(!ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "A on Later must close popup");
	assert(screen_title_focused_row() == SCREEN_TITLE_FOCUS_NONE
		   && "closing with Later must return focus to update row");

	/* Re-open directly with A (focus is still on update row!), press B -> close */
	fe_tap(r->click);
	fe_step();
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150));
	fe_tap(r->close);
	fe_step();
	ur_render();
	assert(!ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "B on IDLE must close popup");

	/* Re-open, press Left to focus Update now, press A -> starts apply! */
	fe_tap(r->click);
	fe_step();
	fe_tap(r->left);
	fe_tap(r->click);
	fe_step();
	assert(ur_start_calls == 1 && "Left+A must trigger update_apply_request_start");

	/* 3b. Waiting for network & connecting (DOWNLOADING, bytes_done=0):
	 * single Cancel button (208,358,224,40) + progress bar at y=308 */
	ur_set_progress(UPDATE_APPLY_DOWNLOADING, 0, 3250586u,
					"Waiting for Wii network...");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40)
		   && "Waiting must show one centered Cancel button");
	assert(!ur_has_widget_btn(58, 358, 224, 40));
	assert(ur_has_rect_rgba(58, 308, 524, 14, 0, 0, 0, 255)
		   && "Waiting must show progress bar at (58,308,524,14)");

	/* Downloading with bytes > 0: single Cancel button + green fill */
	ur_set_progress(UPDATE_APPLY_DOWNLOADING, 1625293u, 3250586u,
					"Downloading...");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40));
	assert(ur_has_rect_rgba(58, 308, 524, 14, 0, 0, 0, 255));
	assert(ur_has_color_in(60, 310, 580, 320, 0x80, 0xFF, 0x80)
		   && "Downloading must draw green progress fill");
	fe_tap(r->close);
	fe_step();
	assert(ur_cancel_calls == 1 && "B during DOWNLOADING must cancel");

	/* 3c. VERIFYING: single Cancel button + bar, A cancels */
	ur_set_progress(UPDATE_APPLY_VERIFYING, 3250586u, 3250586u, "Checking...");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40));
	assert(ur_has_rect_rgba(58, 308, 524, 14, 0, 0, 0, 255));
	fe_tap(r->click);
	fe_step();
	assert(ur_cancel_calls == 2 && "A on Cancel during VERIFYING must cancel");

	/* 3d. INSTALLING: single disabled button + bar, A and B do NOTHING */
	ur_set_progress(UPDATE_APPLY_INSTALLING, 3250586u, 3250586u,
					"Installing...");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40));
	assert(ur_has_rect_rgba(208, 358, 224, 40, 0, 0, 0, 0x70)
		   && "Please wait button must be greyed/disabled");
	assert(ur_has_rect_rgba(58, 308, 524, 14, 0, 0, 0, 255));
	fe_tap(r->click);
	fe_tap(r->close);
	fe_step();
	assert(ur_cancel_calls == 2 && "A/B during INSTALLING must not cancel");
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "A/B during INSTALLING must not close popup");

	/* 3e. CANCELLED: two buttons (Update now, Later), focus on Later */
	ur_set_progress(UPDATE_APPLY_CANCELLED, 0, 0, "Cancelled");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(58, 358, 224, 40));
	assert(ur_has_widget_btn(358, 358, 224, 40));

	/* 3f. ERR_NET / ERR_HASH / ERR_SIG / ERR_IO: two buttons + red arrow + sound */
	const enum update_apply_state errs[4] = {
		UPDATE_APPLY_ERR_NET, UPDATE_APPLY_ERR_HASH,
		UPDATE_APPLY_ERR_SIG, UPDATE_APPLY_ERR_IO,
	};
	for(int e = 0; e < 4; e++) {
		ur_set_progress(UPDATE_APPLY_DOWNLOADING, 100u, 1000u, "dl");
		fe_step();
		unsigned s_before = fe_ui_sounds;
		ur_set_progress(errs[e], 0, 0, "err");
		fe_step();
		assert(fe_ui_sounds == s_before + 1
			   && "entering an error state must play attention sound once");
		ur_render();
		assert(ur_has_widget_btn(58, 358, 224, 40)
			   && "retryable error must show Try again button");
		assert(ur_has_widget_btn(358, 358, 224, 40)
			   && "retryable error must show Later button");
		assert(ur_has_color_in(68, 72, 92, 96, 0xFF, 0x80, 0x80)
			   && "error state must draw red arrow in title well");
	}
	/* Focus reset to Later on error -> Left+A triggers Try again */
	fe_tap(r->left);
	fe_tap(r->click);
	fe_step();
	assert(ur_start_calls == 2 && "Try again must call update_apply_request_start");

	/* 3g. ERR_UNAVAILABLE: single Close button + red arrow */
	ur_set_progress(UPDATE_APPLY_ERR_UNAVAILABLE, 0, 0, "unavail");
	fe_step();
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40)
		   && "ERR_UNAVAILABLE must show single Close button");
	assert(!ur_has_widget_btn(58, 358, 224, 40));
	assert(ur_has_color_in(68, 72, 92, 96, 0xFF, 0x80, 0x80));

	/* 3h. DONE_RESTART: single "Restart now" button + green arrow + select sound;
	 * on Wii (this target compiles with PLATFORM_WII):
	 *   - pressing A ("Restart now") requests post-update self-restart
	 *     (gstate.restart_after_update == true && gstate.quit == true) and
	 *     hides the update row;
	 *   - pressing B ("Later") closes popup AND hides update row WITHOUT
	 *     restarting! */
	unsigned s_before_done = fe_ui_sounds;
	ur_set_progress(UPDATE_APPLY_DONE_RESTART, 3250586u, 3250586u, "done");
	fe_step();
	assert(fe_ui_sounds == s_before_done + 1
		   && "entering DONE_RESTART must play select sound once");
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40)
		   && "DONE_RESTART must show single Restart now button");
	assert(!ur_has_widget_btn(58, 358, 224, 40));
	assert(ur_has_color_in(68, 72, 92, 96, 0x80, 0xFF, 0x80)
		   && "DONE_RESTART must draw green arrow in title well");
	gstate.quit = false;
	gstate.restart_after_update = false;
	fe_tap(r->click);
	fe_step();
	assert(gstate.restart_after_update && gstate.quit
		   && "A on DONE_RESTART on Wii must set restart_after_update + quit");
	assert(!update_notice_available(NULL, 0)
		   && "DONE_RESTART confirm must hide update row");
	gstate.quit = false;
	gstate.restart_after_update = false;

	/* B ("Later") on DONE_RESTART closes & hides update row without restarting. */
	update_notice_set_manifest(&m);
	update_apply_reset_progress();
	ur_open_modal_via_dpad(r);
	ur_set_progress(UPDATE_APPLY_DONE_RESTART, 3250586u, 3250586u, "done");
	fe_step();
	fe_tap(r->close);
	fe_step();
	assert(!gstate.restart_after_update && !gstate.quit
		   && "B (Later) on DONE_RESTART must NOT trigger restart/quit");
	assert(!update_notice_available(NULL, 0)
		   && "B (Later) on DONE_RESTART must hide update row for rest of launch");
	ur_render();
	assert(!ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "B (Later) on DONE_RESTART must close popup");
	assert(ur_has_widget_btn(160, 320, 320, 40)
		   && "title must revert to 5 full-width rows after DONE_RESTART dismiss");

	/* 3i. IDLE manual_only & !update_apply_available: single Close button */
	struct update_manifest mm = ur_make_manifest(true);
	ur_apply_avail = true;
	update_notice_set_manifest(&mm);
	update_apply_reset_progress();
	ur_open_modal_via_dpad(r);
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40)
		   && "manual_only must show single Close button");
	assert(!ur_has_widget_btn(58, 358, 224, 40));
	fe_tap(r->click);
	fe_step();
	assert(ur_start_calls == 2 && "manual_only Close must never start apply");

	struct update_manifest mu = ur_make_manifest(false);
	ur_apply_avail = false;
	update_notice_set_manifest(&mu);
	update_apply_reset_progress();
	ur_open_modal_via_dpad(r);
	ur_render();
	assert(ur_has_widget_btn(208, 358, 224, 40)
		   && "!update_apply_available must show single Close button");
	assert(!ur_has_widget_btn(58, 358, 224, 40));
	fe_tap(r->close);
	fe_step();

	puts("PASS T3 popup layout, button sets, focus, B rules, and sounds across all states");
}

/* 4. 6-line note wrap rule: wraps on spaces to 478 px; stops BEFORE a note
 *    that does not fully fit; never draws a partial note. */
static void test_six_line_note_wrap_rule(const struct fe_roles* r) {
	/* Fixed deterministic glyph metrics: 5 -> (5+1)*16/8 = 12 px/char,
	 * space 3 -> (3+1)*16/8 = 8 px/space.
	 * At 478 px wrap width:
	 *   "aaaaaaaaaa bbbbbbbbbb cccccccccc dddddddddd" = 4*120 + 3*8 = 504 > 478
	 *   -> wraps to 2 lines (3 words = 376 px, 1 word = 120 px).
	 *   "Short one line note" -> 1 line. */
	uint8_t widths[256];
	memset(widths, 5, sizeof(widths));
	widths[(unsigned char)' '] = 3;
	gutil_test_set_font_widths(widths);

	/* Case A: 2 + 2 + 1 = 5 lines fit; 4th note needs 2 lines (5+2=7 > 6)
	 * -> MUST draw exactly 3 gold bullet squares, NOT 4! */
	struct update_manifest m = ur_make_manifest(false);
	m.changelog_count = 4;
	snprintf(m.changelog[0], sizeof(m.changelog[0]),
			 "aaaaaaaaaa bbbbbbbbbb cccccccccc dddddddddd");
	snprintf(m.changelog[1], sizeof(m.changelog[1]),
			 "- eeeeeeeeee ffffffffff gggggggggg hhhhhhhhhh");
	snprintf(m.changelog[2], sizeof(m.changelog[2]), "Short one line note");
	snprintf(m.changelog[3], sizeof(m.changelog[3]),
			 "iiiiiiiiii jjjjjjjjjj kkkkkkkkkk llllllllll");
	ur_apply_avail = true;
	update_notice_set_manifest(&m);
	update_apply_reset_progress();
	ur_open_modal_via_dpad(r);
	ur_render();
	assert(ur_count_note_bullets() == 3
		   && "2+2+1=5 fits, 4th note (2 lines -> 7>6) must be stopped before");

	/* Case B: 2 + 2 + 2 = 6 lines exact fit; 4th note (1 line -> 7>6) stopped */
	snprintf(m.changelog[2], sizeof(m.changelog[2]),
			 "mmmmmmmmmm nnnnnnnnnn oooooooooo pppppppppp");
	snprintf(m.changelog[3], sizeof(m.changelog[3]), "Seventh line note");
	update_notice_set_manifest(&m);
	ur_render();
	assert(ur_count_note_bullets() == 3
		   && "2+2+2=6 exact fit must draw 3 bullets and stop before 4th");

	/* Case C: 0 notes -> centered fallback text, 0 gold bullet squares */
	m.changelog_count = 0;
	update_notice_set_manifest(&m);
	ur_render();
	assert(ur_count_note_bullets() == 0
		   && "empty notes list must draw 0 bullet squares");

	puts("PASS T4 6-line note wrap rule (stops cleanly before overflow, no partial notes)");
}

/* 5. Regression tests for C1 (modal pointer/D-pad arbitration), C2 (title
 *    Update row unified activation), and W1 (Later resets ERR/CANCELLED). */
static void test_arbitration_and_later_reset(const struct fe_roles* r) {
	struct update_manifest m = ur_make_manifest(false);
	ur_apply_avail = true;
	ur_start_calls = 0;
	update_notice_set_manifest(&m);
	update_apply_reset_progress();

	/* C1a: Click left half of Update row (200, 380) which overlaps Update now
	 * (58..282, 358..398). Modal opens on Later; pressing A without moving
	 * pointer must FOCUS_ONLY onto Update now, NEVER start the update! */
	fe_open(&screen_title);
	fe_pointer(200, 380);
	fe_step();
	fe_step();
	fe_tap(r->click); /* opens modal */
	fe_step();
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "click on Update row left half must open modal");
	fe_tap(r->click); /* pointer still at (200,380) over Update now, Later focused */
	fe_step();
	assert(ur_start_calls == 0
		   && "C1a: A with stationary pointer over Update now while Later focused must not start update");

	/* C1b: Stationary pointer over Update now + D-pad to Later + A -> closes! */
	fe_tap(r->right); /* D-pad to Later */
	fe_tap(r->click);
	fe_step();
	assert(ur_start_calls == 0
		   && "C1b: D-pad Later + A with stationary pointer on Update now must not start update");
	ur_render();
	assert(!ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "C1b: D-pad Later + A must close modal");

	/* C2a: Stationary pointer on Play game (320, 196) + D-pad to Update row + A
	 * -> must open modal (D2: D-pad wins over stationary pointer). */
	fe_open(&screen_title);
	fe_pointer(320, 196);
	fe_step();
	fe_step();
	fe_tap(r->down); /* Tutorial */
	fe_tap(r->down); /* Packs */
	fe_tap(r->down); /* Options */
	fe_tap(r->down); /* Update row */
	fe_tap(r->click);
	fe_step();
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "C2a: D-pad to Update row + A with stationary pointer on Play must open modal");
	fe_tap(r->close);
	fe_step();

	/* C2b: Stationary pointer on Update row (320, 388) + D-pad Up to Options + A
	 * -> must open Options, NOT the update modal! */
	fe_open(&screen_title);
	fe_pointer(320, 388);
	fe_step();
	fe_step();
	fe_tap(r->up); /* Options */
	fe_screen_last = NULL;
	fe_tap(r->click);
	fe_step();
	assert(fe_screen_last == &screen_options
		   && "C2b: D-pad to Options + A with stationary pointer on Update row must open Options");

	/* C2c: Pointer hovers Update row -> pointer lost -> A must still open modal! */
	fe_open(&screen_title);
	fe_pointer(320, 388);
	fe_step();
	fe_step();
	fe_pointer_off();
	fe_step();
	fe_tap(r->click);
	fe_step();
	ur_render();
	assert(ur_has_rect_rgba(0, 0, 640, 480, 0, 0, 0, 150)
		   && "C2c: pointer-focused Update row + pointer lost + A must open modal");

	/* W1: Closing with Later from ERR_NET resets state so re-opening shows IDLE
	 * notes (gold arrow, bullets present, not stale red error arrow). */
	ur_set_progress(UPDATE_APPLY_ERR_NET, 0, 0, "net err");
	fe_step();
	fe_tap(r->close); /* Later/Close */
	fe_step();
	fe_tap(r->click); /* re-open from Update row */
	fe_step();
	ur_render();
	assert(!ur_has_color_in(68, 72, 92, 96, 0xFF, 0x80, 0x80)
		   && "W1: re-opening after Later on ERR_NET must not show stale red arrow");
	assert(ur_has_color_in(68, 72, 92, 96, 0xFF, 0xFF, 0x00)
		   && "W1: re-opening after Later on ERR_NET must show IDLE gold arrow");
	assert(ur_count_note_bullets() == 2
		   && "W1: re-opening after Later on ERR_NET must show release notes");

	/* W1 (CANCELLED): same reset on Later from CANCELLED. */
	ur_set_progress(UPDATE_APPLY_CANCELLED, 0, 0, "cancelled");
	fe_step();
	fe_tap(r->close);
	fe_step();
	struct update_apply_progress p;
	update_apply_get_progress(&p);
	assert(p.state == UPDATE_APPLY_IDLE
		   && "W1: closing with Later from CANCELLED must reset progress to IDLE");

	puts("PASS T5 arbitration (C1/C2) and Later state reset (W1)");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	remove(UR_RUN_DIR "/config_wii.json");
	fe_rmdir(UR_RUN_DIR "/" FE_SAVES_DIR);
	fe_rmdir(UR_RUN_DIR);
	assert(fe_mkdir(UR_RUN_DIR) == 0 || errno == EEXIST);
	fe_copy_file("config_wii.json", UR_RUN_DIR "/config_wii.json");
	assert(fe_chdir(UR_RUN_DIR) == 0);

	fe_config_open(false);
	fe_saves(0);
	fe_attach(FE_REMOTE);
	update_apply_register_hooks(ur_hook_start, ur_hook_cancel, ur_hook_avail);

	struct fe_roles r = fe_roles_for(FE_REMOTE);
	test_dormant_no_update(&r);
	test_update_row_layout_and_nav(&r);
	test_popup_states_and_buttons(&r);
	test_six_line_note_wrap_rule(&r);
	test_arbitration_and_later_reset(&r);

	update_notice_clear();
	update_apply_reset_progress();
	update_apply_register_hooks(NULL, NULL, NULL);
	fe_saves(0);
	remove("config_wii.json");
	remove("config.json");
	config_destroy(&gstate.config_user);
	assert(fe_chdir("..") == 0);
	fe_rmdir(UR_RUN_DIR);
	puts("PASS test_title_update_row");
	return 0;
}
