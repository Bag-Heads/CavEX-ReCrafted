/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 * Real screens + real Wii input; only hardware/render/archive dependencies
 * use the existing frontend rig. Rename replaces that rig's unused stub. */
#define screen_rename_world t06_unused_rename
#define screen_rename_world_setup t06_unused_rename_setup
#define main t06_unused_frontend_main
#define gfx_scissor t06_unused_scissor
#define gfx_draw_quads t06_unused_quads
#define loading_notice_draw_strip t06_unused_strip
#define gfx_can_present t06_unused_can_present
#define gfx_clear_buffers t06_unused_clear_buffers
#define tex_init t06_unused_tex_init
#include "test_frontend_no_pointer.c"
#undef gfx_scissor
#undef gfx_draw_quads
#undef loading_notice_draw_strip
#undef gfx_can_present
#undef gfx_clear_buffers
#undef tex_init
#undef main

#undef screen_rename_world
#undef screen_rename_world_setup

static unsigned busy_list_draws, busy_quads, busy_notices;
/* B48-SMALLBUGS 4: the pack-reload frame (screen_texturepacks_reload_frame).
 * On the Wii gfx_clear_buffers only sets the colour of the NEXT copy-clear
 * (wii/gfx.c GX_SetCopyClear), so the reload frame drew its black band on a
 * buffer the previous menu frame had already cleared grey: one grey frame per
 * menu -> reload switch. The frame must paint its own opaque black full-screen
 * background as its FIRST primitive instead of trusting the clear colour. */
static bool rf_present, rf_recording, rf_first_ok;
static unsigned rf_frames, rf_quads;
bool gfx_can_present(void) { return rf_present; }
void gfx_clear_buffers(uint8_t r, uint8_t g, uint8_t b) { (void)r; (void)g; (void)b; }
void screen_texturepacks_reload_frame(void);
/* What main's loader service does every 66 ms while the textures reload. */
static bool rf_pane_switch; /* UI-HANDSON 3: the split pane's switch */
/* SEASONAL leaf lights (round 3, B1): the hold the screen puts around an
 * in-world texture reload, and its value seen by the last reload. */
static bool s_leaf_hold, rf_leaf_hold_seen;
void tex_atlas_leaf_lights_hold(bool on) { s_leaf_hold = on; }
bool tex_init(void) {
	rf_leaf_hold_seen = s_leaf_hold;
	rf_present = rf_recording = true;
	rf_quads = 0;
	rf_first_ok = false;
	screen_texturepacks_reload_frame();
	rf_present = rf_recording = false;
	if(rf_pane_switch) {
		/* the "Loading textures..." box drawn in both panes stays on the TV:
		 * no black activity frame may replace it */
		assert(rf_quads == 0 && "a black reload frame under the pane's box");
		rf_frames++;
		return true;
	}
	assert(rf_quads > 0 && "the reload frame drew nothing");
	assert(rf_first_ok && "reload frame: first primitive is not an opaque black full-screen quad");
	rf_frames++;
	return true;
}
void gfx_scissor(bool enable, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
	(void)x; (void)y; (void)w; (void)h;
	if(enable) busy_list_draws++;
}
void gfx_draw_quads(size_t count, const int16_t* v, const uint8_t* color,
					const uint16_t* uv) {
	(void)uv;
	if(count == 4 && v[0] == 0 && v[1] == 0 && color[3] == 255
	   && v[6] == gfx_width() && v[7] == gfx_height())
		busy_quads++;
	if(rf_recording && rf_quads++ == 0) {
		bool black = true;
		for(int k = 0; k < 4; k++)
			black &= color[k * 4] == 0 && color[k * 4 + 1] == 0
				&& color[k * 4 + 2] == 0 && color[k * 4 + 3] == 255;
		rf_first_ok = count == 4 && black && v[0] == 0 && v[1] == 0
			&& v[6] == gfx_width() && v[7] == gfx_height();
	}
}
void loading_notice_draw_strip(int width, int height, const char* primary) {
	assert(width > 0 && height > 0 && primary[0]);
	busy_notices++;
}
static void assert_busy_takeover(void) {
	assert(screen_texpacks_busy());
	busy_list_draws = busy_quads = busy_notices = 0;
	fe_render(&screen_texturepacks);
	/* No row rectangles are emitted beneath the notice: the list viewport
	 * is never entered, and the frame is an opaque takeover. */
	assert(busy_list_draws == 0 && busy_quads == 1 && busy_notices == 1);
}

#ifdef _WIN32
#include <process.h>
#define GETPID() _getpid()
#else
#include <unistd.h>
#define GETPID() getpid()
#endif

extern struct screen screen_rename_world;
void screen_rename_world_setup(const char*, const char*);
/* Mount the fake SD root at this test's private working directory. */
const char* __wrap_path_from_root(const char* path, char* buf, size_t size) {
	(void)buf; (void)size;
	return !strncmp(path, "sd:/", 4) ? path + 4 : path;
}
static int type_glyph, prompt_count;
int __real_gutil_prompt_glyph(int, int, int, int);
int __wrap_gutil_prompt_glyph(int x, int y, int size, int glyph) {
	if(y == 412) type_glyph = glyph;
	if(glyph >= 0) prompt_count++;
	return __real_gutil_prompt_glyph(x, y, size, glyph);
}
/* 10-31: the rename keyboard's prompts are the OSK's centred A1 hint row
 * (osk_frontend_hint_row); its glyphs are drawn inside gui_util.c, so the
 * row itself is observed: "Type" carries the Remote A cell. */
void __real_gutil_hint_row_draw(const struct gutil_hint_row* row);
void __wrap_gutil_hint_row_draw(const struct gutil_hint_row* row) {
	for(int k = 0; row && k < row->count; k++) {
		if(!strcmp(row->cells[k].label, "Type")) type_glyph = row->cells[k].glyph[0];
		for(int g = 0; g < row->cells[k].glyph_count; g++)
			if(row->cells[k].glyph[g] >= 0) prompt_count++;
	}
	__real_gutil_hint_row_draw(row);
}

static void packs_open(void) {
	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(false);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(3);
}

static void pick_focus(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	packs_open();
	fe_tap(r.down);
	/* This seeded pack does not exist: the switch must preserve the old pack. */
	char old[256];
	snprintf(old, sizeof(old), "%s", config_read_string(&gstate.config_user,
		"paths.texturepack", "assets"));
	/* r20 (P20 packs): A on a row USES it at once -- the deferred switch is
	 * armed by the row press itself; the highlight stays on the row. */
	fe_tap(r.click);
	assert(screen_texpacks_test_pending() == 1);
	assert(screen_texpacks_test_highlight() == FE_TP_ROW(1)
		   && "the highlight left the pack row (there is no Apply button)");
	assert_busy_takeover(); /* armed: before the synchronous reload */
	for(int f = 0; f < 5; f++) fe_step();
	assert(!strcmp(old, config_read_string(&gstate.config_user,
		"paths.texturepack", "assets")));
	assert(screen_texpacks_test_apply_enabled());
	/* WALKER-REAL r2: the press was counted on row 1, but the switch failed,
	 * so the pack IN USE is still row 0 -- what the walker's pack legs read. */
	assert(screen_texpacks_pressed_row() == 1 && screen_texpacks_active_row() == 0
		   && "a failed switch moved the pack in use");
	/* Choosing the pack in use changes nothing and arms nothing. */
	fe_tap(r.up);
	fe_tap(r.click);
	assert(!screen_texpacks_test_apply_enabled());
	assert(!screen_texpacks_busy());
	assert(screen_texpacks_test_highlight() == FE_TP_ROW(0));
	/* WALKER-REAL: that press on the pack in use changed nothing a reader
	 * could see before (same row, same choice, same highlight) -- the
	 * screen's row-press count is what proves it landed. One per press, on
	 * the pressed row; idle frames and a direction press add none. */
	unsigned presses = screen_texpacks_row_presses();
	assert(presses >= 2 && screen_texpacks_pressed_row() == 0);
	for(int f = 0; f < 5; f++) fe_step();
	assert(screen_texpacks_row_presses() == presses && "an idle frame counted a press");
	fe_tap(r.click);
	assert(screen_texpacks_row_presses() == presses + 1
		   && screen_texpacks_pressed_row() == 0
		   && "A on the pack in use was not counted as a row press");
	assert(!screen_texpacks_busy() && screen_texpacks_test_highlight() == FE_TP_ROW(0));
	fe_tap(r.down);
	assert(screen_texpacks_row_presses() == presses + 1 && "a D-pad move counted a press");
	fe_tap(r.up);
}

/* ---- DESIGN-BUILD 11-22: the r20 composition (P20 packs / packs-sounds /
 * packs-in-world), pinned: rectangles at 640 and 802, title side and in a
 * world, the hint words, the status sentence, the tab keys. RED on
 * 2463bcf24 (the gate 2 composition). ---- */
bool screen_texpacks_test_button_rect(int button, int width, int height,
									  int* x, int* y, int* w, int* h);
bool screen_texpacks_test_row_rect(size_t row, int width, int height, int* x,
								   int* y, int* w, int* h);
void screen_texpacks_test_panel_rect(int width, int height, int* x, int* y,
									 int* w, int* h);
const char* screen_texpacks_test_hint_words(void);
const char* screen_texpacks_test_status(void);
static int r20_fail;
#define R20(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [r20] " __VA_ARGS__); \
			printf("\n"); \
			r20_fail++; \
		} \
	} while(0)
static void r20_rect(const char* what, int x, int y, int w, int h, int ex,
					 int ey, int ew, int eh) {
	R20(x == ex && y == ey && w == ew && h == eh,
		"%s at %d,%d %dx%d, want %d,%d %dx%d", what, x, y, w, h, ex, ey, ew, eh);
}
static void r20_layout(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	int x, y, w, h;

	/* --- title side, with a jar ------------------------------------------- */
	screen_texpacks_test_import_override = 1;
	packs_open(); /* default + 3 seeded packs */
	R20(screen_texpacks_test_list_bottom() == 284,
		"list bottom %d, want 284 (three 48 px rows from 140)",
		screen_texpacks_test_list_bottom());
	bool drawn = screen_texpacks_test_button_rect(FE_TP_BTN_IMPORT, 640, 480, &x,
												  &y, &w, &h);
	R20(drawn, "the Import button has no rectangle");
	r20_rect("Import button (640)", x, y, w, h, 56, 364, 260, 40);
	(void)screen_texpacks_test_button_rect(FE_TP_BTN_DONE, 640, 480, &x, &y, &w,
										   &h);
	r20_rect("Back button (640)", x, y, w, h, 324, 364, 260, 40);
	(void)screen_texpacks_test_button_rect(FE_TP_BTN_DONE, 802, 480, &x, &y, &w,
										   &h);
	r20_rect("Back button (802: frame at x 81)", x, y, w, h, 405, 364, 260, 40);
	screen_texpacks_test_panel_rect(640, 480, &x, &y, &w, &h);
	r20_rect("box (640)", x, y, w, h, 42, 88, 556, 330);
	screen_texpacks_test_panel_rect(802, 480, &x, &y, &w, &h);
	r20_rect("box (802)", x, y, w, h, 123, 88, 556, 330);
	{
		/* DESIGN-GAPS-2: the title strip is the picture's (U.strip): the
		 * well 12 in from the box's left / top / right, 30 rows tall --
		 * 54,100 532x30 (it was 54,98 532x28: 2 rows higher and shorter) */
		extern void screen_texpacks_test_strip_rect(int width, int height, int r[4]);
		int st[4];
		screen_texpacks_test_strip_rect(640, 480, st);
		r20_rect("title strip (640)", st[0], st[1], st[2], st[3], 54, 100, 532, 30);
		screen_texpacks_test_strip_rect(802, 480, st);
		r20_rect("title strip (802)", st[0], st[1], st[2], st[3], 135, 100, 532, 30);
	}
	for(size_t k = 0; k < 3; k++) {
		char what[32];
		snprintf(what, sizeof(what), "row %u (640)", (unsigned)k);
		bool in = screen_texpacks_test_row_rect(k, 640, 480, &x, &y, &w, &h);
		R20(in, "%s is outside the viewport", what);
		r20_rect(what, x, y, w, h, 56, 140 + 48 * (int)k, 528, 44);
	}
	R20(!screen_texpacks_test_row_rect(3, 640, 480, &x, &y, &w, &h),
		"a 4th row is inside the three-row viewport");
	(void)screen_texpacks_test_row_rect(1, 802, 480, &x, &y, &w, &h);
	r20_rect("row 1 (802)", x, y, w, h, 137, 188, 528, 44);
	/* The tabs stand on the box: rows 54..87, from the box's x + 10
	 * (DESIGN-GAPS-2: the pictures' _draw_tabs; it was x + 12), 2 apart; the
	 * closed one is the CATEGORY control's rectangle. */
	int tx[2], tw[2];
	for(int k = 0; k < 2; k++) {
		screen_texpacks_test_tab_rect(k, 640, 480, &x, &y, &w, &h);
		R20(y == 54 && h == 34, "tab %d rows %d..%d, want 54..87", k, y,
			y + h - 1);
		tx[k] = x;
		tw[k] = w;
	}
	R20(tx[0] == 52 && tx[1] == tx[0] + tw[0] + 2 && tw[0] >= 34 && tw[1] >= 34,
		"tabs at x %d (w %d) and %d (w %d), want 52 and 2 apart", tx[0], tw[0],
		tx[1], tw[1]);
	(void)screen_texpacks_test_button_rect(FE_TP_BTN_CATEGORY, 640, 480, &x, &y,
										   &w, &h);
	R20(x == tx[1] && w == tw[1],
		"on Textures the tab control is not the closed Sounds tab");
	/* review round 2 (Astra): the control is the closed tab's drawn FACE,
	 * never the empty rows above it. DESIGN-GAPS-2: a closed WORD tab starts
	 * 8 rows under the open one (the pictures' _draw_tabs): rows 62..87
	 * (it was 60..87) */
	R20(y == 62 && h == 26,
		"closed tab's hit rows %d..%d, want its drawn face 62..87", y,
		y + h - 1);
	{
		/* the kit's word-tab rule itself: a joined strip WITH labels drops
		 * its closed tabs GUTIL_WORD_TAB_DROP (8); an icon strip keeps 6 */
		static const char* const words[2] = {"Textures", "Sounds"};
		struct gutil_button_bounds two[2] = {{10, 54, 70, 34}, {82, 54, 70, 34}}, f;
		struct gutil_tab_strip word = {.count = 2, .active = 0, .focus = -1,
			.tabs = two, .labels = words, .joined = true};
		struct gutil_tab_strip icon = word;
		icon.labels = NULL;
		R20(GUTIL_WORD_TAB_DROP == 8 && gutil_tab_drop(&word, 1) == 8
			&& gutil_tab_drop(&word, 0) == 0 && gutil_tab_drop(&icon, 1) == GUTIL_TAB_DROP,
			"word tab drop %d (icon strip %d)", gutil_tab_drop(&word, 1), gutil_tab_drop(&icon, 1));
		f = gutil_tab_strip_face(&word, 1);
		R20(f.y == 62 && f.height == 26, "closed word tab face rows %d..%d", f.y, f.y + f.height - 1);
		f = gutil_word_tab_face(two[1], false);
		R20(f.x == 82 && f.y == 62 && f.width == 70 && f.height == 26, "gutil_word_tab_face(closed)");
		f = gutil_word_tab_face(two[0], true);
		R20(f.y == 54 && f.height == 34 + GUTIL_TAB_JOIN, "gutil_word_tab_face(open)");
	}
	{
		/* the kit's face rule itself */
		struct gutil_button_bounds t = {10, 54, 70, 34}, f;
		f = gutil_tab_face(t, false);
		R20(f.x == 10 && f.y == 60 && f.width == 70 && f.height == 28,
			"gutil_tab_face(closed) = %d,%d %dx%d", f.x, f.y, f.width, f.height);
		f = gutil_tab_face(t, true);
		R20(f.y == 54 && f.height == 34, "gutil_tab_face(open) moved");
		t.height = 20; /* a small boxed page tab does not drop */
		f = gutil_tab_face(t, false);
		R20(f.y == 54 && f.height == 20, "gutil_tab_face(small) moved");
		struct gutil_button_bounds two[2] = {{10, 54, 70, 34}, {82, 54, 70, 34}};
		struct gutil_tab_strip strip = {.count = 2, .active = 0, .focus = -1,
			.tabs = two, .joined = true};
		f = gutil_tab_strip_face(&strip, 1);
		R20(f.y == 54 + gutil_tab_drop(&strip, 1) && f.y + f.height == 88
			&& gutil_tab_drop(&strip, 1) == GUTIL_TAB_DROP,
			"gutil_tab_strip_face(closed) rows %d..%d", f.y, f.y + f.height - 1);
		f = gutil_tab_strip_face(&strip, 0);
		/* SPLITINV-MATCH round 3 (Astra: hit = drawn): a joined strip's open
		 * tab is painted 6 rows into the box -- part of its face */
		R20(f.y == 54 && f.height == 34 + GUTIL_TAB_JOIN, "gutil_tab_strip_face(open) moved");
		f = gutil_tab_face_joined(two[0], true);
		R20(f.y == 54 && f.height == 40, "gutil_tab_face_joined(open) moved");
		/* the closed Sounds tab: only its painted pixels are the control */
		f = gutil_tab_strip_face(&strip, 1);
		R20(!gutil_tab_face_hit(f, f.x + 3, f.y) && gutil_tab_face_hit(f, f.x + 4, f.y)
			&& gutil_tab_face_hit(f, f.x + f.width - 7, f.y) && !gutil_tab_face_hit(f, f.x + f.width - 6, f.y)
			&& gutil_tab_face_hit(f, f.x, f.y + 6) && !gutil_tab_face_hit(f, f.x, f.y + f.height),
			"a closed tab's notched corners / foot are hit");
	}
	{
		int cx = tx[1] + tw[1] / 2;
		fe_pointer(2, 2); fe_step();
		fe_pointer((float)cx, 61); fe_step(); fe_step();
		R20(screen_texpacks_test_highlight() != FE_TP_BTN_CATEGORY,
			"the pointer in the empty band over the closed Sounds tab (y 61) "
			"highlights the tab");
		fe_tap(r.click);
		for(int f = 0; f < 5; f++) fe_step();
		R20(screen_texpacks_test_category() == FE_TP_CAT_TEXTURES,
			"A in the empty band over the closed Sounds tab opened Sounds");
		fe_pointer_off();
		packs_open();
		/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the closed tab's
		 * face starts on row 62; its first 4 and last 6 pixels of that row
		 * are the frame's notched corners -- ground */
		fe_pointer(2, 2); fe_step();
		fe_pointer((float)(tx[1] + 3), 62); fe_step(); fe_step();
		R20(screen_texpacks_test_highlight() != FE_TP_BTN_CATEGORY,
			"the pointer on the closed tab's notched left corner highlights it");
		fe_pointer(2, 2); fe_step();
		fe_pointer((float)(tx[1] + tw[1] - 6), 62); fe_step(); fe_step();
		R20(screen_texpacks_test_highlight() != FE_TP_BTN_CATEGORY,
			"the pointer on the closed tab's notched right corner highlights it");
		fe_pointer(2, 2); fe_step();
		fe_pointer((float)(tx[1] + 4), 62); fe_step(); fe_step();
		R20(screen_texpacks_test_highlight() == FE_TP_BTN_CATEGORY,
			"the pointer on the closed tab's first painted pixel does not highlight it");
		fe_pointer(2, 2); fe_step();
		fe_pointer((float)cx, 70); fe_step(); fe_step();
		R20(screen_texpacks_test_highlight() == FE_TP_BTN_CATEGORY,
			"the pointer on the closed Sounds tab's face does not highlight it "
			"(highlight %d)", screen_texpacks_test_highlight());
		fe_tap(r.click);
		R20(screen_texpacks_test_category() == FE_TP_CAT_SOUNDS,
			"A on the closed Sounds tab's face did not open Sounds");
		fe_pointer_off();
		packs_open();
	}
	R20(!strcmp(screen_texpacks_test_hint_words(), "Move|Use pack|Tab|Back"),
		"hint row \"%s\", want Move|Use pack|Tab|Back",
		screen_texpacks_test_hint_words());
	R20(!strcmp(screen_texpacks_test_status(),
				"Choosing a pack switches to it right away."),
		"status at rest: \"%s\"", screen_texpacks_test_status());
	/* On a button the A hint says Select; -/+ switch the tab from there. */
	for(int k = 0; k < 4; k++)
		fe_tap(r.down);
	R20(screen_texpacks_test_highlight() == FE_TP_BTN_IMPORT,
		"DOWN past the last row: highlight %d, want Import",
		screen_texpacks_test_highlight());
	R20(!strcmp(screen_texpacks_test_hint_words(), "Move|Select|Tab|Back"),
		"hint row on a button \"%s\"", screen_texpacks_test_hint_words());
	fe_tap(r.page);
	R20(screen_texpacks_test_category() == FE_TP_CAT_SOUNDS,
		"+ did not open the Sounds tab");
	(void)screen_texpacks_test_button_rect(FE_TP_BTN_CATEGORY, 640, 480, &x, &y,
										   &w, &h);
	R20(x == tx[0] && w == tw[0],
		"on Sounds the tab control is not the closed Textures tab");
	fe_render(&screen_texturepacks);
	fe_tap(r.previous);
	R20(screen_texpacks_test_category() == FE_TP_CAT_TEXTURES,
		"- did not come back to Textures");
	fe_render(&screen_texturepacks);

	/* --- without a jar: Import is drawn but disabled, never a stop --------- */
	screen_texpacks_test_import_override = 0;
	packs_open();
	for(int k = 0; k < 4; k++)
		fe_tap(r.down);
	R20(screen_texpacks_test_highlight() == FE_TP_BTN_DONE,
		"no jar: DOWN past the last row: highlight %d, want Back",
		screen_texpacks_test_highlight());
	fe_render(&screen_texturepacks);
	R20(screen_texpacks_no_jar_message_drawn(),
		"no jar: the line that says where the jar goes was not drawn");

	/* --- in a world: the box 30 rows up, one Back, no Tab hint ------------- */
	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(true);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(3);
	screen_texpacks_test_panel_rect(640, 480, &x, &y, &w, &h);
	r20_rect("box in a world", x, y, w, h, 42, 58, 556, 300);
	(void)screen_texpacks_test_row_rect(0, 640, 480, &x, &y, &w, &h);
	r20_rect("row 0 in a world", x, y, w, h, 56, 110, 528, 44);
	(void)screen_texpacks_test_button_rect(FE_TP_BTN_DONE, 640, 480, &x, &y, &w,
										   &h);
	r20_rect("Back in a world", x, y, w, h, 56, 304, 528, 40);
	R20(!screen_texpacks_test_button_rect(FE_TP_BTN_IMPORT, 640, 480, &x, &y, &w,
										  &h),
		"Import has a rectangle in a world");
	screen_texpacks_test_tab_rect(0, 640, 480, &x, &y, &w, &h);
	R20(y == 24 && h == 34, "tabs in a world rows %d..%d, want 24..57", y,
		y + h - 1);
	R20(!strcmp(screen_texpacks_test_hint_words(), "Move|Use pack|Back"),
		"hint row in a world \"%s\", want Move|Use pack|Back",
		screen_texpacks_test_hint_words());
	fe_render(&screen_texturepacks);
	screen_texturepacks_set_ingame(false);
	screen_texpacks_test_import_override = -1;
	if(r20_fail) {
		printf("r20 layout: %d FAIL\n", r20_fail);
		fflush(stdout);
		assert(!"r20 layout (see FAIL [r20] lines)");
	}
	puts("PASS r20 packs: box, tabs, rows, buttons at 640 and 802; in a world; "
		 "hint words; A uses the pack; -/+ are the tab keys");
}

static void pointer_handoff(bool load) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	if(load) {
		fe_saves(3); fe_attach(FE_REMOTE); fe_open(&screen_select_world);
		for(int f = 0; f < 8; f++) fe_step();
		fe_lw_right_to_options(&r); /* directional World options, through Play (call 2) */
		assert(screen_sworld_test_focus() == FE_LW_OPTIONS);
	} else {
		/* r20: D-pad + A on row 1 uses it; the highlight stays on that row
		 * (the switch fails here and is drained). */
		packs_open(); fe_tap(r.down); fe_tap(r.click);
		for(int f = 0; f < 5; f++) fe_step();
		assert(screen_texpacks_test_highlight() == FE_TP_ROW(1));
	}
	/* Establish a pointer sample off the rows, then deliberately MOVE it.
	 * A validity transition alone must not steal directional focus. */
	fe_pointer(620, 470); fe_step();
	float x = load ? fe_load_cx(FE_LW_ROW(2)) : 320;
	float y = load ? fe_load_cy(FE_LW_ROW(2))
		: FE_TP_ROW_TOP_PX(2) + FE_TP_ROW_ACTION_PX / 2;
	unsigned presses = screen_texpacks_row_presses();
	fe_pointer(x, y); fe_step(); fe_step();
	if(load) {
		/* UI card 04 (the pointer rule): the MOVED sprite selected row 2;
		 * A with it rested there plays row 2 -- never the D-pad's World
		 * options. */
		assert(screen_sworld_test_list_selection() == 2
			   && screen_sworld_test_focus() == FE_LW_ROW(2));
		fe_tap(r.click);
		assert(fe_screen_last == &screen_load_world
			   && "A with the sprite rested on row 2 did not play it");
		fe_pointer_off();
		return;
	}
	fe_tap(r.click);
	assert(fe_screen_sets == 0 && "row press launched Play");
	/* r20: the MOVED sprite's row (2) is the one A uses, never the D-pad's
	 * row 1; the highlight is on it. */
	assert(screen_texpacks_test_pending() == 2
		   && "A used the D-pad's row, not the row under the sprite");
	assert(screen_texpacks_test_highlight() == FE_TP_ROW(2));
	/* WALKER-REAL: the hover alone counted nothing; the click is ONE press on
	 * the row under the sprite. */
	assert(screen_texpacks_row_presses() == presses + 1
		   && screen_texpacks_pressed_row() == 2
		   && "the pointer click on row 2 is not one counted row press");
	for(int f = 0; f < 5; f++) fe_step();
	assert(fe_screen_sets == 0 && screen_texpacks_test_pending() == 2);
	fe_pointer_off();
}

static void apply_success(void) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	assert(fe_mkdir("assets") == 0 || errno == EEXIST);
	config_set_string(&gstate.config_user, "paths.texturepack", "texturepacks/pack00");
	packs_open();
	/* WALKER-REAL r2: the pack in use is not row 0 before the switch... */
	assert(screen_texpacks_active_row() != 0);
	/* r20: ONE A on the row switches to it (no second press on a button). */
	fe_tap(r.up); fe_tap(r.click);
	for(int f = 0; f < 5; f++) fe_step();
	assert(!strcmp(config_read_string(&gstate.config_user,
		"paths.texturepack", ""), "assets"));
	/* ...and is row 0 once the switch finished, with the screen idle. */
	assert(screen_texpacks_active_row() == 0 && !screen_texpacks_busy()
		   && screen_texpacks_pressed_row() == 0);
	assert(!screen_texpacks_test_apply_enabled());
	assert(screen_texpacks_test_highlight() == FE_TP_ROW(0));
	assert(!strcmp(screen_texpacks_test_status(), "Texture pack applied.")
		   || !strcmp(screen_texpacks_test_status(),
					  "Choosing a pack switches to it right away."));
	fe_tap(r.up); fe_tap(r.click); fe_tap(r.click);
	assert(!screen_texpacks_test_apply_enabled() && fe_screen_sets == 0);
	assert(!screen_texpacks_busy() && "A on the pack in use armed a reload");
	fe_rmdir("assets");
}

static void rename_glyphs(bool attached) {
	fe_attach(FE_REMOTE);
	/* Replace the Nunchuk report with a bare Remote hardware report. */
	input_init();
	fe_wpad[0].type = WPAD_EXP_NONE;
	for(int k = 0; k < 4; k++) {
		WPADData data = {.err = WPAD_ERR_NONE,
			.data_present = WPAD_DATA_BUTTONS | WPAD_DATA_EXPANSION,
			.exp = {.type = WPAD_EXP_NONE},
			.btns_h = attached && k == 1 ? WPAD_BUTTON_A : 0};
		fe_wpad[0].queue[fe_wpad[0].count++] = data;
		fe_now += 16; input_poll();
	}
	if(attached) assert(input_devices()->devices[0].published.category == INPUT_CAT_WIIMOTE);
	else { fe_wpad[0].attached = false; input_init(); input_poll();
		assert(!input_player_frame(0)); }
	screen_rename_world_setup("unused-world", "Before");
	screen_rename_world.reset(&screen_rename_world, 640, 480);
	/* Poll the same bare hardware, then drive the actual screen. */
	screen_rename_world.update(&screen_rename_world, .016F);
	type_glyph = -1; prompt_count = 0;
	fe_render(&screen_rename_world);
	assert(type_glyph == 0 && "Rename Type must show Remote A");
	/* UI card 03 r2 (lead ruling on Sol R-UI03a P2-4): the locked row is
	 * Move / Type / Tab / Back (bD-astra-keyboard.png, no Delete): Type 1 +
	 * Tab 2 + Back 1 glyphs, plus Move's when the pad has a D-pad glyph. */
	assert(prompt_count >= 4 && "Rename keyboard action glyphs missing");
}


/* ---- BG-BAKE-1028/3: the pack screen's backdrop job, through fake hooks ---- */
#include "game/gui/backdrop_bake.h"
void screen_texturepacks_set_backdrop_hooks(const struct backdrop_job_hooks* h);
void screen_texturepacks_backdrop_service(bool at_title_idle);
int screen_texturepacks_test_backdrop_job(void);
const char* screen_texturepacks_test_backdrop_reason(void);
void screen_texturepacks_test_backdrop_reset(void);
enum { BJ_IDLE, BJ_QUEUED, BJ_BAKING, BJ_FAILED };

static struct {
	int state;           /* texture.c tex_backdrop_state: 2 cached, 3 missing */
	int starts, releases, publishes, reloads, frees;
	enum backdrop_bake_state poll;
	enum backdrop_bake_error error;
	int publish_result;
	int scenes_remaining;
	bool uploaded, retired;
	bool reload_uploads; /* UI-HANDSON: a reload at the title fills the slot */
	int keep_on, keep_off; /* UI-HANDSON r2: keep_previous(true/false) calls */
	bool keep_now, reload_saw_keep;
	bool defer_second;
	int sounds;
	uint8_t px[4];
} fj;
static int fj_state(void) {
	return fj.defer_second && fj.publishes == 1 ? 2 : fj.state;
}
static bool fj_start(void) { fj.starts++; fj.poll = BACKDROP_BAKE_TERRAIN; return true; }
static enum backdrop_bake_state fj_poll(void) { return fj.poll; }
static enum backdrop_bake_error fj_error(void) { return fj.error; }
static uint8_t* fj_take(void) { return fj.px; }
static void fj_release(void) { fj.releases++; }
static void fj_free(uint8_t* p) { assert(p == fj.px); fj.frees++; }
static int fj_publish(const uint8_t* p) {
	assert(p == fj.px);
	fj.publishes++;
	if(fj.publish_result == 0) fj.state = --fj.scenes_remaining > 0 ? 3 : 2;
	return fj.publish_result;
}
static const char* fj_reason(int r) { return r ? "SD card is locked or full." : "ok"; }
static void fj_keep(bool on) {
	if(on) fj.keep_on++; else fj.keep_off++;
	fj.keep_now = on;
}
static void fj_reload(void) {
	fj.reloads++;
	if(fj.keep_now) fj.reload_saw_keep = true;
	if(fj.reload_uploads) fj.uploaded = true;
}
static bool fj_uploaded(void) { return fj.uploaded; }
static bool fj_retired(void) { return fj.retired; }
static int fj_sounds(void) { return fj.sounds; }
static const char* fj_sounds_reason(void) { return "Required sound unavailable: menu.test"; }
static bool fj_sounds_retry(void) { fj.sounds = AUDIO_REGISTRY_READY; return true; }
static const struct backdrop_job_hooks fj_hooks = {
	fj_state, fj_start, fj_poll, fj_error, fj_take, fj_release, fj_free,
	fj_publish, fj_reason, fj_reload, fj_uploaded, fj_retired, fj_sounds,
	fj_sounds_reason, fj_sounds_retry, NULL,
#ifdef BACKDROP_JOB_KEEP_API
	fj_keep,
#endif
};
static void fj_reset(int state) {
	memset(&fj, 0, sizeof(fj));
	fj.state = state;
	fj.scenes_remaining = 1;
	fj.uploaded = fj.retired = true;
	fj.sounds = AUDIO_REGISTRY_READY;
	screen_texturepacks_test_backdrop_reset();
	screen_texturepacks_set_backdrop_hooks(&fj_hooks);
}
static void fj_frames(bool title, int n) {
	for(int k = 0; k < n; k++) screen_texturepacks_backdrop_service(title);
}

/* Apply a real pack through the real screen (in-game or at the title). */
static void fj_apply_assets(bool ingame) {
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	assert(fe_mkdir("assets") == 0 || errno == EEXIST);
	config_set_string(&gstate.config_user, "paths.texturepack", "texturepacks/pack00");
	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(ingame);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(3);
	fe_tap(r.up); fe_tap(r.click); /* r20: A on the row uses it */
	for(int f = 0; f < 5; f++) fe_step();
	assert(!strcmp(config_read_string(&gstate.config_user, "paths.texturepack", ""), "assets"));
	screen_texturepacks_set_ingame(false);
}

static void backdrop_job(void) {
	/* Boot: an already-selected uncached pack bakes once at the title. */
	fj_reset(3);
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_LOADING);
	fj_frames(false, 5);
	assert(fj.starts == 0 && screen_texturepacks_test_backdrop_job() == BJ_IDLE);
	fj_frames(true, 1);
	assert(fj.starts == 1 && screen_texturepacks_test_backdrop_job() == BJ_BAKING);
	fj.poll = BACKDROP_BAKE_DONE;
	fj_frames(true, 1);
	assert(fj.publishes == 1 && fj.frees == 1 && fj.releases == 1 && fj.reloads == 1);
	assert(screen_texturepacks_test_backdrop_job() == BJ_IDLE);
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
	fj.retired = false;
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_LOADING);
	fj.retired = true;
	fj.uploaded = false;
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_FAILED);
	assert(screen_texturepacks_backdrop_failure_reason()[0]);
	screen_texturepacks_backdrop_retry();
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_LOADING);
	fj.uploaded = true;
	fj_frames(true, 1);
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
	fj_frames(true, 50); /* warm: never bakes again */
	assert(fj.starts == 1);

 /* Boot exposes only the beach; optional Nether becomes eligible on title. */
 fj_reset(3); fj.scenes_remaining = 2;
 fj.defer_second = true;
 fj_frames(true, 1); assert(fj.starts == 1);
 fj.poll = BACKDROP_BAKE_DONE; fj_frames(true, 1);
 assert(screen_texturepacks_test_backdrop_job() == BJ_IDLE);
 assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
 fj_frames(true, 3); assert(fj.starts == 1);
 fj.defer_second = false; /* title admitted */
 fj.retired = false; fj_frames(true, 3); assert(fj.starts == 1);
 assert(screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
 fj.retired = true; fj_frames(false, 3); assert(fj.starts == 1);
 fj_frames(true, 1); assert(fj.starts == 2);
 /* Even a completed frame is discarded if the player starts/loads first. */
 fj.poll = BACKDROP_BAKE_DONE; fj_frames(false, 1);
 assert(fj.publishes == 1 && fj.releases == 2);
 assert(screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
 fj_frames(false, 3); assert(fj.starts == 2);
 fj.retired = false; fj_frames(true, 3); assert(fj.starts == 2);
 fj.retired = true; fj_frames(true, 1); assert(fj.starts == 3);
 fj.poll = BACKDROP_BAKE_DONE; fj_frames(true, 1);
 assert(fj.publishes == 2 && fj.releases == 3);
 assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
 fj_frames(true, 10); assert(fj.starts == 3); /* cached once per pack */

	/* Author art / verified cache: no bake at all. */
	fj_reset(1); fj_frames(true, 10); assert(fj.starts == 0);
	fj_reset(2); fj_frames(true, 10); assert(fj.starts == 0);

	/* In-game Apply defers to the title. */
	fj_reset(2);
	fj_frames(true, 1); /* boot check: cached */
	fj.state = 3;
	fj_apply_assets(true);
	assert(rf_leaf_hold_seen && !s_leaf_hold
		   && "B1: an in-game Apply must hold the leaf lights during the reload, then release");
	assert(screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
	fj_frames(false, 20);
	assert(fj.starts == 0);
	fj_frames(true, 1);
	assert(fj.starts == 1);
	/* UI-HANDSON 2026-11-23 (maintainer hands-on on 48fde32: "switching
	 * packs: the menu background reverts to dirt"). An in-game Apply reloads
	 * every texture with a world resident. The new pack HAS a backdrop
	 * (cache state 2), but its upload did not survive that reload (on the
	 * console the 1024x576 PNG needs ~7.1 MB of MEM1 to decode, hw1028c). The
	 * job saw "cached" and went idle, so the slot stayed empty: dirt on every
	 * menu until the next boot. Now the empty slot is loaded again at the
	 * title -- once, no bake, never inside the world. */
#ifndef BACKDROP_JOB_RELOAD_PENDING_API /* RED against the parent 48fde32 */
	assert(!"UI-HANDSON: a backdrop lost by an in-game pack switch is never "
			"loaded again (no reload-at-title step)");
#else
	fj_reset(2);
	fj_frames(true, 1); /* boot check: cached, uploaded */
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
	fj.uploaded = false; /* what the in-world reload left behind */
	fj_apply_assets(true);
	assert(fj.starts == 0 && fj.reloads == 0);
	assert(screen_texturepacks_backdrop_reload_pending()
		   && "a pack with a backdrop lost it in the world and nothing will "
			  "load it again");
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_LOADING
		   && "a backdrop that is only waiting for the title is not a failure");
	fj_frames(false, 20); /* still in the world: nothing is decoded there */
	assert(fj.reloads == 0 && fj.starts == 0);
	fj.reload_uploads = true;
	fj_frames(true, 1); /* the title, no world alive */
	assert(fj.reloads == 1 && fj.starts == 0 && fj.uploaded
		   && "the title did not load the pack's backdrop again");
	assert(!screen_texturepacks_backdrop_reload_pending());
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);
	fj_frames(true, 20);
	assert(fj.reloads == 1 && "the backdrop was reloaded more than once");
	/* ... and a reload that fails at the title too stops with the reason the
	 * pack screen shows (Apply Pack retries): one attempt, no loop. */
	fj_reset(2);
	fj_frames(true, 1);
	fj.uploaded = false;
	fj_apply_assets(true);
	fj_frames(true, 1);
	assert(fj.reloads == 1
		   && screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_FAILED
		   && screen_texturepacks_backdrop_failure_reason()[0]);
	fj_frames(true, 20);
	assert(fj.reloads == 1);
	/* UI-HANDSON r2: the in-game Apply brackets its reload with
	 * keep_previous(true) .. (false), so the picture on screen stays where
	 * the new one cannot be shown (texture.c); the title Apply never asks.
	 * A pack with NO backdrop yet (3) whose slot still holds the old
	 * picture is reloaded at the title FIRST (the truth: its own dirt),
	 * then baked as before. */
	(void)fj_keep;
#ifndef BACKDROP_JOB_KEEP_API /* RED against 72af07421 */
	assert(!"UI-HANDSON r2: the in-game Apply does not ask texture.c to keep "
			"the picture on screen (no keep_previous hook)");
#else
	fj_reset(2);
	fj_frames(true, 1);
	fj_apply_assets(true);
	assert(fj.keep_on == 1 && fj.keep_off == 1 && !fj.keep_now
		   && "the in-game Apply did not bracket its reload with keep");
	fj_reset(2);
	fj_frames(true, 1);
	fj_apply_assets(false);
	assert(!rf_leaf_hold_seen && !s_leaf_hold
		   && "B1: a title-screen Apply must not hold the leaf lights");
	assert(fj.keep_on == 0 && "the title Apply kept another pack's picture");
	fj_reset(2);
	fj_frames(true, 1);
	fj.state = 3; fj.uploaded = false; /* kept old picture: not this pack's */
	fj_apply_assets(true);
	assert(screen_texturepacks_backdrop_reload_pending()
		   && screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
	fj_frames(false, 10);
	assert(fj.reloads == 0 && fj.starts == 0);
	fj_frames(true, 1); /* the title: the slot is put right, keep off */
	assert(fj.reloads == 1 && !fj.reload_saw_keep
		   && screen_texturepacks_test_backdrop_job() != BJ_FAILED);
	fj_frames(true, 2);
	assert(fj.starts == 1 && "the bake did not follow the reload");
#endif
	/* The same pack kept its upload: nothing is pending, nothing reloads. */
	fj_reset(2);
	fj_frames(true, 1);
	fj_apply_assets(true);
	assert(!screen_texturepacks_backdrop_reload_pending());
	fj_frames(true, 5);
	assert(fj.reloads == 0);
#endif

	/* In-game Apply of a pack with no backdrop yet, as before. */
	fj_reset(2);
	fj_frames(true, 1);
	fj.state = 3;
	fj_apply_assets(true);
	fj_frames(false, 20);
	fj_frames(true, 1);
	assert(fj.starts == 1);
	/* Leaving the title mid-bake (world-alive refusal) resumes there. */
	fj.poll = BACKDROP_BAKE_FAILED; fj.error = BACKDROP_BAKE_ERR_WORLD_ALIVE;
	fj_frames(false, 1);
	assert(screen_texturepacks_test_backdrop_job() == BJ_QUEUED && fj.releases == 1);
	fj_frames(true, 1);
	assert(fj.starts == 2);

	/* Publish failure: visible reason, no automatic retry, explicit retry. */
	fj.poll = BACKDROP_BAKE_DONE; fj.publish_result = 5;
	fj_frames(true, 1);
	assert(screen_texturepacks_test_backdrop_job() == BJ_FAILED);
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_FAILED);
	assert(!strcmp(screen_texturepacks_test_backdrop_reason(), "SD card is locked or full."));
	fj_frames(true, 200);
	assert(fj.starts == 2 && "no automatic retry loop");
	/* A on the active pack is the retry (r20: there is no Apply button). */
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	fe_open(&screen_texturepacks);
	screen_texpacks_test_seed(3);
	assert(strstr(screen_texpacks_test_status(), "Choose the pack again to retry.")
		   && "the failed backdrop does not say how to retry");
	unsigned retry_presses = screen_texpacks_row_presses();
	fe_tap(r.up); fe_tap(r.click);
	/* WALKER-REAL: the menus_dwell pick presses the pack in use. On a card
	 * whose backdrop failed that press is THIS retry: the screen is busy on
	 * the frame after it (the deferred apply is armed), which the walker
	 * reads as its named PICK_WAIT failure -- it never waits on it. */
	assert(screen_texpacks_busy()
		   && "the retry press left no busy frame for the walker to fail on");
	assert(screen_texpacks_row_presses() == retry_presses + 1
		   && screen_texpacks_pressed_row() == 0);
	for(int f = 0; f < 5; f++) fe_step();
	/* pack-lag-1030: the retry no longer holds the pack screen; the bake
	 * is queued and runs at the title. */
	assert(!screen_texpacks_busy());
	assert(screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
	fj.publish_result = 0;
	fj_frames(true, 1);
	assert(fj.starts == 3 && screen_texturepacks_test_backdrop_job() == BJ_BAKING);
	fj.poll = BACKDROP_BAKE_DONE;
	fj_frames(true, 1);
	assert(screen_texturepacks_test_backdrop_job() == BJ_IDLE && fj.state == 2);
	assert(!screen_texpacks_test_apply_enabled()); /* nothing left to retry */
	assert(!screen_texpacks_busy());

	/* pack-lag-1030: the real Apply stays opaque/busy while SOUNDS load (they
	 * belong to the apply), then releases the screen at once. The menu
	 * backdrop bake is deferred to the title (it was ~36 s of black screen on
	 * the console). Phases still never reorder: no bake before sounds. */
	fj_reset(3);
	fj.sounds = AUDIO_REGISTRY_LOADING;
	unsigned rf_before = rf_frames;
	fj_apply_assets(false);
	assert(rf_frames > rf_before && "the title apply presented no reload frame");
	assert(screen_texpacks_busy() && fj.starts == 0);
	assert_busy_takeover(); /* audio readiness */
	fj_frames(true, 2); /* even an external service cannot reorder phases */
	assert(fj.starts == 0);
	fj.sounds = AUDIO_REGISTRY_READY;
	fe_step();
	assert(!screen_texpacks_busy() && "the bake no longer holds Apply");
	assert(fj.starts == 0 && screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
	fj_frames(false, 10); /* still on the pack screen: no bake */
	assert(fj.starts == 0);
	fj_frames(true, 1); /* back at the title: the bake runs there */
	assert(fj.starts == 1);
	fj.retired = false; fj.poll = BACKDROP_BAKE_DONE;
	fj_frames(true, 1);
	assert(fj.publishes == 1);
	fj.retired = true;
	fj_frames(true, 1);

	/* A completed degraded audio load must not strand Apply or the bake. */
	fj_reset(3);
	fj.sounds = AUDIO_REGISTRY_DISABLED;
	fj_apply_assets(false);
	assert(!screen_texpacks_busy() && "a degraded audio load does not strand Apply");
	fj_frames(true, 1);
	assert(fj.starts == 1);
	fj.poll = BACKDROP_BAKE_DONE;
	fj_frames(true, 1);
	assert(fj.publishes == 1);
	assert(screen_texturepacks_backdrop_ready_state() == BACKDROP_JOB_READY);

	/* A bake failure (not a world refusal) also stops with a reason. */
	fj_reset(3);
	fj_frames(true, 1);
	fj.poll = BACKDROP_BAKE_FAILED; fj.error = BACKDROP_BAKE_ERR_NOT_READY;
	fj_frames(true, 1);
	assert(screen_texturepacks_test_backdrop_job() == BJ_FAILED);
	assert(screen_texturepacks_test_backdrop_reason()[0]);
	fj_frames(true, 100);
	assert(fj.starts == 1);

	/* The pack changes under a running bake: cancelled and re-queued. */
	fj_reset(3);
	fj_frames(true, 1);
	assert(fj.starts == 1);
	config_set_string(&gstate.config_user, "paths.texturepack", "texturepacks/pack01");
	fj_frames(false, 1);
	assert(fj.releases == 1 && screen_texturepacks_test_backdrop_job() == BJ_QUEUED);
	fj.retired = false;
	fj_frames(true, 2);
	assert(fj.starts == 1 && "replacement waits for the old scratch world");
	fj.retired = true;
	fj_frames(true, 1);
	assert(fj.starts == 2);
	screen_texturepacks_set_backdrop_hooks(NULL);
	screen_texturepacks_test_backdrop_reset();
	fe_rmdir("assets");
	puts("PASS backdrop job: boot service, warm/author skip, in-game deferral, "
		 "world-refusal resume, failure reason + no auto-retry + explicit retry, "
		 "pack change cancels");
}

extern const char* screen_texpacks_test_pack_name(size_t);
extern const char* screen_texpacks_test_pack_note(size_t);
static void downloaded_pack_rows(void) {
	assert(fe_mkdir("texturepacks") == 0);
	assert(fe_mkdir("texturepacks/__MACOSX") == 0);
	assert(fe_mkdir("texturepacks/Unpacked.zip") == 0);
	FILE* f = fopen("texturepacks/Download.ZIP", "wb"); assert(f); fclose(f);
	fe_attach(FE_REMOTE);
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(false);
	fe_open(&screen_texturepacks);
	assert(screen_texpacks_test_pack_count() == 3);
	assert(!strcmp(screen_texpacks_test_pack_name(1), "Download.ZIP"));
	assert(!strcmp(screen_texpacks_test_pack_note(1), "Unzip this pack on a PC first"));
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	fe_tap(r.down); fe_tap(r.click);
	assert(!screen_texpacks_test_apply_enabled());
	assert(screen_texpacks_test_pending() >= screen_texpacks_test_pack_count());
	assert(!screen_texpacks_busy() && "A on a zipped pack armed a switch");
	fe_render(&screen_texturepacks);
	/* r20: A would USE the row, so "usable" is read from the row itself. */
	fe_tap(r.down);
	assert(screen_texpacks_test_selection() == 2
		   && strcmp(screen_texpacks_test_pack_note(2), "Unzip this pack on a PC first")
		   && "an extracted .zip folder is usable");
	remove("texturepacks/Download.ZIP");
	fe_rmdir("texturepacks/__MACOSX");
	fe_rmdir("texturepacks/Unpacked.zip");
	char path[96];
	for(int i = 0; i < 130; i++) {
		snprintf(path, sizeof(path), "texturepacks/Pack%03d", i); assert(fe_mkdir(path) == 0);
	}
	fe_open(&screen_texturepacks);
	assert(screen_texpacks_test_pack_count() == 128);
	assert(!strcmp(screen_texpacks_test_pack_name(127), "More packs: list limit reached"));
	assert(!strcmp(screen_texpacks_test_pack_note(127), "Remove packs to see remaining entries"));
	for(int i = 0; i < 130; i++) {
		snprintf(path, sizeof(path), "texturepacks/Pack%03d", i); assert(fe_rmdir(path) == 0);
	}
	assert(fe_rmdir("texturepacks") == 0);
	puts("PASS downloaded pack UI: disabled zip, raised cap and visible overflow row");
}

/* ---- UI-HANDSON 3 (maintainer ruling 2026-11-23, idea 1): texture packs
 * from split play -- the list in Player 1's pane, the box over both panes,
 * the in-game switch. RED on 266e4dd03 (no pane list; the Game options cell
 * was never usable), GREEN after. */
#ifdef SCREEN_PACKS_PANE_API
int screen_packs_pane_test_selected(void);
int screen_packs_pane_test_first(void);
int screen_packs_pane_test_count(void);
int screen_packs_pane_test_active(void);
bool screen_packs_pane_test_failed(void);
void screen_packs_pane_test_reseed(void);
const struct gutil_hint_row* screen_packs_pane_test_hints(void);
static enum packs_pane_result pp_press(int button) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_NUNCHUK};
	for(int i = 0; i < IB_COUNT; i++)
		f.glyphs[i] = i;
	if(button >= 0)
		f.pressed[button] = true;
	return screen_packs_pane_update(&f, 0, 0, 640, 240);
}
static void pp_rect(struct menu_rect r, int x, int y, int w, int h) {
	assert(r.x == x && r.y == y && r.w == w && r.h == h);
}
#endif
static void pane_packs(void) {
#ifndef SCREEN_PACKS_PANE_API
	assert(!"UI-HANDSON 3: there is no texture pack list in a split pane");
#else
	/* geometry: Player 1's pane (top, base 24), 640 and 802 */
	for(int wide = 0; wide < 2; wide++) {
		int w = wide ? 802 : 640, ox = wide ? 81 : 0;
		struct packs_pane_layout l;
		screen_packs_pane_layout(&l, MENU_PANE_TOP, 0, 0, w, 240);
		pp_rect(l.box, ox + 42, 26, 556, 168);
		pp_rect(l.strip, ox + 54, 36, 532, 28);
		for(int k = 0; k < 3; k++)
			pp_rect(l.rows[k], ox + 56, 72 + 38 * k, 528, 34);
		assert(l.box.y >= 24 && l.box.y + l.box.h <= 24 + 172);
		assert(l.rows[2].y + l.rows[2].h <= l.box.y + l.box.h - 8);
		/* the box over both panes: screen rows 160..309, each pane draws it
		 * in its own rows; its words keep clear of the seam (rows 239-240):
		 * strip 172..201 and the 20-px line 218..237 above, bar 252.. below */
		struct menu_rect top = screen_packs_pane_switch_box(0, w);
		struct menu_rect bottom = screen_packs_pane_switch_box(1, w);
		pp_rect(top, ox + 110, 160, 420, 150);
		pp_rect(bottom, ox + 110, 160 - 240, 420, 150);
		assert(top.y + 58 + 20 <= 239 && top.y + 92 >= 241);
	}
	struct fe_roles r = fe_roles_for(FE_REMOTE);
	(void)r;
	fe_attach(FE_REMOTE);
	assert(fe_mkdir("assets") == 0 || errno == EEXIST);
	fj_reset(2);
	fj_frames(true, 1);
	config_set_string(&gstate.config_user, "paths.texturepack",
					  "texturepacks/pack00");
	assert(!screen_packs_pane_active() && !screen_packs_pane_switching());
	assert(screen_packs_pane_open() && screen_packs_pane_active());
	screen_texpacks_test_seed(3); /* pack00..02 beside the bundled default */
	screen_packs_pane_test_reseed();
	assert(screen_packs_pane_test_count() == 4
		   && screen_packs_pane_test_active() == 1
		   && screen_packs_pane_test_selected() == 1
		   && "the list does not open on the pack in use");
	/* D-pad: the three-row window follows the highlight; ends do not wrap */
	assert(pp_press(IB_GUI_DOWN) == PACKS_PANE_STAY
		   && pp_press(IB_GUI_DOWN) == PACKS_PANE_STAY);
	assert(screen_packs_pane_test_selected() == 3
		   && screen_packs_pane_test_first() == 1);
	pp_press(IB_GUI_DOWN);
	assert(screen_packs_pane_test_selected() == 3);
	for(int k = 0; k < 4; k++)
		pp_press(IB_GUI_UP);
	assert(screen_packs_pane_test_selected() == 0
		   && screen_packs_pane_test_first() == 0);
	/* A on the pack in use: nothing */
	pp_press(IB_GUI_DOWN);
	assert(pp_press(IB_GUI_CLICK) == PACKS_PANE_STAY
		   && !screen_packs_pane_switching());
	/* the hint row of the picture, inside the pane's safe rows */
	{
		struct input_player_frame f = {.connected = true,
			.category = INPUT_CAT_NUNCHUK};
		for(int i = 0; i < IB_COUNT; i++)
			f.glyphs[i] = i;
		screen_packs_pane_render(&f, 0, 0, 640, 240);
		const struct gutil_hint_row* row = screen_packs_pane_test_hints();
		assert(row->count == 3 && !strcmp(row->cells[0].label, "Move")
			   && !strcmp(row->cells[1].label, "Use pack")
			   && !strcmp(row->cells[2].label, "Back"));
		assert(row->strip.y >= 26 + 168
			   && row->strip.y + row->strip.height <= 240 - 12);
	}
	/* A on another pack: the box goes up in BOTH panes first (two frames),
	 * nothing has changed yet, and no input moves anything meanwhile */
	pp_press(IB_GUI_UP);
	unsigned reloads_before = rf_frames;
	assert(pp_press(IB_GUI_CLICK) == PACKS_PANE_STAY
		   && screen_packs_pane_switching());
	assert(!strcmp(config_read_string(&gstate.config_user,
									  "paths.texturepack", ""),
				   "texturepacks/pack00")
		   && rf_frames == reloads_before);
	assert(pp_press(IB_GUI_DOWN) == PACKS_PANE_STAY
		   && screen_packs_pane_switching()
		   && screen_packs_pane_test_selected() == 0
		   && rf_frames == reloads_before
		   && "the switch ran before the box was shown for two frames");
	/* then the switch: the in-game Apply (textures reloaded once, the
	 * backdrop kept, no black frame over the box), the list stays open */
	rf_pane_switch = true;
	assert(pp_press(-1) == PACKS_PANE_STAY);
	rf_pane_switch = false;
	assert(rf_leaf_hold_seen && !s_leaf_hold
		   && "B1: the split pane switch must hold the leaf lights during the reload");
	assert(!screen_packs_pane_switching() && screen_packs_pane_active());
	assert(rf_frames == reloads_before + 1 && "the textures did not reload");
	assert(!strcmp(config_read_string(&gstate.config_user,
									  "paths.texturepack", ""), "assets"));
	assert(screen_packs_pane_test_active() == 0
		   && !screen_packs_pane_test_failed());
	assert(fj.keep_on == 1 && fj.keep_off == 1
		   && "the pane's switch is not the in-game Apply (backdrop kept)");
	assert(fj.starts == 0 && "a bake started inside the world");
	/* a pack that cannot load: said in the strip, nothing switched */
	pp_press(IB_GUI_DOWN);
	pp_press(IB_GUI_DOWN);
	assert(pp_press(IB_GUI_CLICK) == PACKS_PANE_STAY
		   && screen_packs_pane_switching());
	pp_press(-1);
	rf_pane_switch = true;
	pp_press(-1);
	rf_pane_switch = false;
	assert(!screen_packs_pane_switching() && screen_packs_pane_test_failed()
		   && screen_packs_pane_test_active() == 0);
	assert(!strcmp(config_read_string(&gstate.config_user,
									  "paths.texturepack", ""), "assets"));
	/* Back leaves the list */
	assert(pp_press(IB_INVENTORY) == PACKS_PANE_BACK
		   && !screen_packs_pane_active());
	screen_texturepacks_set_backdrop_hooks(NULL);
	screen_texturepacks_test_backdrop_reset();
	fe_rmdir("assets");
	puts("PASS UI-HANDSON 3: pack list in Player 1's pane (640 + 802), box "
		 "over both panes for two frames, the in-game switch, failure, Back");
#endif
}

int main(int argc, char** argv) {
	/* Under the system temp dir, never the repo (legal hook, 10-30). */
	char scratch[512], config_path[600];
	const char* tmp = getenv("TMP");
	if(argc == 3 && !strcmp(argv[1], "--build-dir")) { tmp = argv[2]; argc = 1; }
	if(!tmp || !tmp[0]) tmp = getenv("TEMP");
	if(!tmp || !tmp[0]) tmp = "/tmp";
	snprintf(scratch, sizeof(scratch), "%s/cw_texturepacks_screen_run_%ld", tmp, (long)GETPID());
	snprintf(config_path, sizeof(config_path), "%s/config_wii.json", scratch);
	assert(fe_mkdir(scratch) == 0 || errno == EEXIST);
	fe_copy_file("config_wii.json", config_path);
	assert(fe_chdir(scratch) == 0);
	fe_config_open(false);
	downloaded_pack_rows();
	if(argc == 1 || !strcmp(argv[1], "r20")) r20_layout();
	if(argc == 1 || !strcmp(argv[1], "pick")) pick_focus();
	if(argc == 1 || !strcmp(argv[1], "success")) apply_success();
	if(argc == 1 || !strcmp(argv[1], "load")) pointer_handoff(true);
	if(argc == 1 || !strcmp(argv[1], "packs")) pointer_handoff(false);
	if(argc == 1 || !strcmp(argv[1], "rename")) rename_glyphs(true);
	if(argc == 1 || !strcmp(argv[1], "unassigned")) rename_glyphs(false);
	if(argc == 1 || !strcmp(argv[1], "backdrop")) backdrop_job();
	if(argc == 1 || !strcmp(argv[1], "pane")) pane_packs();
	fe_saves(0); config_destroy(&gstate.config_user);
	remove("config.json"); remove("config_wii.json");
	assert(fe_chdir("..") == 0);
	assert(fe_rmdir(scratch) == 0 && "sandbox left behind");
	puts("PASS texturepacks, row pointer handoff and Rename glyphs");
	return 0;
}
