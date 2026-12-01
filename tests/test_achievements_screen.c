/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* Approved FINAL-DESIGN/FINAL-NUMBERS, 2026-10-05. Real module queries and
 * screen navigation; no fabricated progress or replacement unlock rules. */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define test_mkdir(d) mkdir(d)
#else
#include <sys/stat.h>
#define test_mkdir(d) mkdir(d, 0755)
#endif

#include "game/game_state.h"
#include "support/test_fixture_dir.h"
/* The dormant seam explicitly supports the engine-owned actor identity. */
#define CW_HAVE_ACTOR_IDENT
#include "block/blocks.h"
#include "game/achievements/achievements_api.h"
#include "game/gui/screen.h"
#include "game/gui/screen_achievements.h"
#include "graphics/gui_util.h"
#include "graphics/render_item.h"
#include "item/items.h"
#include "light_brightness.h"
#include "lodepng/lodepng.h"
#include "platform/gfx.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"

/* Only the graphics boundary is intercepted in headless checks. The same
 * wrappers pass through to real OpenGL in the native capture mode. */
static bool native_capture;
static int draw_min_y, draw_max_y, draw_calls, text_calls, browse_calls,
	back_calls;
static int drawn_requirement, drawn_back;
static int unknown_count_calls, zero_count_calls, retry_calls;
static int earned_count_calls, small_text_calls;
static int menu_cues;
static int approved_padlock_draws, corner_lock_draws, approved_padlock_borders;
static enum menu_sound_event last_cue;
void __real_audio_menu_event(enum menu_sound_event, ptime_t);
void __wrap_audio_menu_event(enum menu_sound_event cue, ptime_t now) {
	menu_cues++;
	last_cue = cue;
	if(native_capture)
		__real_audio_menu_event(cue, now);
}
void __real_gfx_texture(bool);
void __wrap_gfx_texture(bool enabled) {
	if(native_capture)
		__real_gfx_texture(enabled);
}
void __real_gfx_bind_texture(struct tex_gfx*);
void __wrap_gfx_bind_texture(struct tex_gfx* tex) {
	if(native_capture)
		__real_gfx_bind_texture(tex);
}
void __real_gfx_draw_quads(size_t, const int16_t*, const uint8_t*,
						   const uint16_t*);
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	if(native_capture) {
		__real_gfx_draw_quads(n, v, c, uv);
		return;
	}
	draw_calls++;
	if(c[0] == 200 && c[1] == 201 && c[2] == 184)
		approved_padlock_draws++;
	if(c[0] == 32 && c[1] == 32 && c[2] == 32 && v[3] - v[0] == 16
	   && v[7] - v[1] == 16)
		corner_lock_draws++;
	for(size_t i = 0; i < n; i++) {
		if(v[i * 3 + 1] < draw_min_y)
			draw_min_y = v[i * 3 + 1];
		if(v[i * 3 + 1] > draw_max_y)
			draw_max_y = v[i * 3 + 1];
	}
}
void __real_gutil_draw_item_sized(struct item_data*, int, int, int, int);
void __real_gfx_draw_quads_flt(size_t, const float*, const uint8_t*,
							   const float*);
void __wrap_gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* c,
							   const float* uv) {
	if(native_capture) {
		__real_gfx_draw_quads_flt(n, v, c, uv);
		return;
	}
	if(c[0] == 200 && c[1] == 201 && c[2] == 184)
		approved_padlock_draws++;
	if(c[0] == 200 && c[1] == 201 && c[2] == 184 && v[3] - v[0] == 19.5F
	   && v[7] - v[1] == 2.25F)
		approved_padlock_borders++;
	for(size_t i = 0; i < n; i++)
		assert(v[i * 3 + 1] >= draw_min_y && v[i * 3 + 1] <= draw_max_y);
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	if(native_capture)
		__real_gutil_draw_item_sized(item, x, y, size, layer);
}
void __real_gutil_text_rgb(int, int, const char*, int, bool, uint8_t, uint8_t,
						   uint8_t);
static int plain_words, dark_plain_words;
/* UI-HANDSON idea A: a pane's list row may draw a long name at 14 px. */
static bool pane_small_names;
static int needs_calls, pane_count_calls, player_count_calls;
static char first_dark_word[64];
void __wrap_gutil_text_rgb(int x, int y, const char* s, int size, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	if(native_capture) {
		__real_gutil_text_rgb(x, y, s, size, shadow, r, g, b);
		return;
	}
	/* 16 px is the floor; the r20 full screen's tab count line ("Basics 1 of
	 * 3") is the picture's one 14 px line. */
	assert(size >= 16
		   || (size == 14 && (strstr(s, " of ") || !strncmp(s, "Needs: ", 7)
							  || pane_small_names)));
	if(size < 16)
		small_text_calls++;
	if(strstr(s, "of 16 earned"))
		earned_count_calls++;
	text_calls++;
	/* ink_isabella: words drawn as plain ink (no shadow) and how many are dark */
	if(!shadow) {
		plain_words++;
		if(r < 0x80 && g < 0x80 && b < 0x80) {
			if(!dark_plain_words)
				snprintf(first_dark_word, sizeof first_dark_word, "%s", s);
			dark_plain_words++;
		}
	}
	if(!strncmp(s, "Needs: ", 7))
		needs_calls++;
	if(strstr(s, " of ") && !strstr(s, "earned"))
		pane_count_calls++;
	if(!strncmp(s, "Player ", 7) && strstr(s, "of 16 earned"))
		player_count_calls++;
	if(!strcmp(s, "Browse"))
		browse_calls++;
	if(!strcmp(s, "Back"))
		back_calls++;
	if(!strcmp(s, "/16"))
		unknown_count_calls++;
	if(!strcmp(s, "0/16"))
		zero_count_calls++;
	if(!strcmp(s, "Retry"))
		retry_calls++;
	assert(y >= draw_min_y && y + size <= draw_max_y);
}
int __real_gutil_prompt_glyph(int, int, int, int);
int __wrap_gutil_prompt_glyph(int x, int y, int size, int glyph) {
	if(native_capture)
		return __real_gutil_prompt_glyph(x, y, size, glyph);
	if(y == 430 || y == 190 || y == 414) {
		if(x == 351 || x == 361 || x == 254)
			drawn_requirement = glyph;
		if(x == 682 || x == 691 || x == 503 || x == 512)
			drawn_back = glyph;
	}
	return glyph < 0 ? 0 : size;
}

static void rect(struct menu_rect r, int x, int y, int w, int h) {
	assert(r.x == x && r.y == y && r.w == w && r.h == h);
}

static void layout(void) {
	for(int wide = 0; wide < 2; wide++) {
		int w = wide ? 854 : 640, px = wide ? 67 : 32;
		struct achievements_layout l;
		/* The full-screen rectangles are r20's (r20_full below); the pane's
		 * are idea A's (pane_a below). A view under 480 rows is a pane. */
		(void)px;
		screen_achievements_layout(&l, 0, 0, w, 240);
		assert(l.split);
		screen_achievements_layout(&l, 0, 0, w, 480);
		assert(!l.split);
	}
}

static enum achievements_action press(struct achievements_board* b, int button,
									  bool split) {
	struct input_player_frame f
		= {.connected = true, .category = INPUT_CAT_GAMECUBE};
	if(button >= 0)
		f.pressed[button] = true;
	return screen_achievements_update_owned(b, &f, 0, split ? 240 : 0, 854,
											split ? 240 : 480);
}

static void catalog(void) {
	const int expected[4][6]
		= {{0, 1, 2}, {3, 4, 5, 9, 10, 11}, {6, 7, 8}, {12, 13, 14, 15}};
	const int count[] = {3, 6, 3, 4};
	const char* names[] = {"Basics", "Mining", "Farming", "Combat"};
	for(int t = 0; t < 4; t++) {
		assert(!strcmp(screen_achievements_tab_name(t), names[t]));
		assert(screen_achievements_tab_count(t) == count[t]);
		for(int row = 0; row < count[t]; row++) {
			int id = screen_achievements_tab_id(t, row);
			assert(id == expected[t][row]);
			assert(screen_achievements_tab_of(id) == t);
		}
		assert(screen_achievements_tab_id(t, count[t]) == -1);
	}
	assert(!strcmp(screen_achievements_name(0), "Taking Inventory"));
	assert(!strcmp(screen_achievements_name(15), "When Pigs Fly"));
}

static void award(int id) {
	struct game_event ev = {.kind = GE_REMOTE_STAT,
							.authority = GE_AUTH_PACKET200,
							.who = {.slot = 0, .generation = 17}};
	ev.u.remote.stat_id = CW_ACH_BASE + id;
	ev.u.remote.amount = 1;
	if(id == 0) {
		ev.kind = GE_INVENTORY_OPENED;
		ev.authority = GE_AUTH_CLIENT;
	}
	game_event_emit(&ev);
	achievements_tick();
}

static void module_and_navigation(void) {
	struct achievements_board b = {0}, other = {0};
	struct achievements_data d;
	screen_achievements_open(&b, 0);
	assert(b.open && b.selected == 0 && b.depth == 0);
	screen_achievements_read(0, &d);
	assert(d.state == ACHIEVEMENTS_UNAVAILABLE && d.earned == -1);
	draw_min_y = 10000;
	draw_max_y = -1;
	browse_calls = unknown_count_calls = zero_count_calls = retry_calls = 0;
	earned_count_calls = 0;
	screen_achievements_render_owned(&b, NULL, 0, 0, 640, 480);
	/* No owner frame: the A1 hint row draws nothing (a label naming no
	 * button would be a lie, 10-31), so no Retry/Browse label either.
	 * r20 full screen: an unknown count draws NO "N of 16 earned" word (and
	 * never a zero). */
	assert(unknown_count_calls == 0 && earned_count_calls == 0
		   && zero_count_calls == 0 && retry_calls == 0
		   && browse_calls == 0 && screen_achievements_test_row()->count == 0);
	char dir[256];
	test_fixture_dir("test_achievements_screen_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0);
	assert(achievements_init(dir));
	assert(achievements_bind(0, 17, "screen0", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "screen1", ACH_MODE_LOCAL_WORLD)
		   == ACH_BIND_OK);
	screen_achievements_read(0, &d);
	assert(d.state == ACHIEVEMENTS_READY && d.earned == 0);
	assert(screen_achievements_state(&d, 0) == ACHIEVEMENT_AVAILABLE);
	assert(screen_achievements_state(&d, 1) == ACHIEVEMENT_LOCKED);
	award(0);
	award(1);
	award(2);
	screen_achievements_read(0, &d);
	assert(d.earned == 3
		   && screen_achievements_state(&d, 0) == ACHIEVEMENT_EARNED);
	assert(screen_achievements_state(&d, 3) == ACHIEVEMENT_AVAILABLE);
	assert(screen_achievements_state(&d, 4) == ACHIEVEMENT_LOCKED);
	assert(d.rows[11].special && d.rows[15].special);
	screen_achievements_open(&other, 1);
	struct achievements_board untouched = other;
	press(&b, IB_GUI_PAGE, false);
	assert(b.selected == 3 && !b.detail && last_cue == MENU_SOUND_SECTION);
	press(&b, IB_GUI_DOWN, false);
	assert(b.selected == 4);
	/* r20 full screen: the detail well is not a focus stop, and A on a row
	 * is not an action (the hint row is Move / Tab / Back). */
	press(&b, IB_GUI_RIGHT, false);
	assert(!b.detail && b.selected == 4);
	press(&b, IB_GUI_CLICK, false);
	assert(b.selected == 4 && b.depth == 0);
	/* UI-HANDSON idea A: the pane is the same list. A on a row is not an
	 * action there either (no Requirement step, no back stack). */
	press(&b, IB_GUI_CLICK, true);
	assert(b.selected == 4 && b.depth == 0
		   && "A in the pane still walks to the requirement (the ribbon)");
	assert(press(&b, IB_INVENTORY, false) == ACHIEVEMENTS_BACK && !b.open);
	screen_achievements_open(&b, 0);
	assert(b.selected == 4);
	assert(press(&b, IB_HOME, false) == ACHIEVEMENTS_RESUME);
	screen_achievements_open(&b, 0);
	b.selected = 0;
	int before = menu_cues;
	press(&b, IB_GUI_LEFT, true);
	assert(b.selected == 0
		   && menu_cues == before); /* Left / Right move nothing in the list */
	press(&b, IB_GUI_RIGHT, true);
	assert(b.selected == 0 && menu_cues == before
		   && "Right in the pane still walks the ribbon");
	press(&b, IB_GUI_DOWN, true);
	press(&b, IB_GUI_DOWN, true);
	assert(b.selected == 2);
	before = menu_cues;
	press(&b, IB_GUI_DOWN, true); /* the last row: a pane has no Back button */
	assert(b.selected == 2 && !b.back_focus && menu_cues == before);
	for(int i = 0; i < 3; i++)
		press(&b, IB_GUI_PAGE, true);
	assert(b.selected == 12);
	for(int i = 0; i < 3; i++)
		press(&b, IB_GUI_DOWN, true);
	assert(b.selected == 15);
	assert(screen_achievements_ribbon_first(0) == 0);
	assert(screen_achievements_ribbon_first(8) == 5);
	assert(screen_achievements_ribbon_first(15) == 9);
	assert(!memcmp(&other, &untouched, sizeof other));
	screen_achievements_read(1, &d);
	assert(d.earned == 0); /* selecting/jumping NEVER awards */
	achievements_unbind(1, 18);
	screen_achievements_read(1, &d);
	assert(d.state == ACHIEVEMENTS_UNAVAILABLE && d.earned == -1);
	achievements_shutdown();
	assert(!achievements_init(NULL));
	screen_achievements_read(0, &d);
	assert(d.state == ACHIEVEMENTS_ERROR && d.earned == -1 && d.message[0]);
	assert(press(&b, IB_GUI_CLICK, true)
		   == ACHIEVEMENTS_NONE); /* Retry rereads; no lifecycle side effects */
	assert(press(&b, IB_INVENTORY, true) == ACHIEVEMENTS_BACK);
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
}

static void controllers_and_ir(void) {
	char dir[256];
	test_fixture_dir("test_achievements_controller_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "controller", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	for(int family = INPUT_CAT_NUNCHUK; family <= INPUT_CAT_GAMECUBE;
		family++) {
		struct achievements_board b = {0};
		screen_achievements_open(&b, 0);
		struct input_player_frame f = {.connected = true, .category = family};
		for(int i = 0; i < IB_COUNT; i++)
			f.glyphs[i] = -1;
		int a = family == INPUT_CAT_NUNCHUK		   ? 4 :
			family == INPUT_CAT_CLASSIC_CONTROLLER ? 204 :
													 404;
		int back = family == INPUT_CAT_NUNCHUK	   ? 6 :
			family == INPUT_CAT_CLASSIC_CONTROLLER ? 206 :
													 407;
		f.glyphs[IB_GUI_CLICK] = input_glyph_key(family, a);
		f.glyphs[IB_INVENTORY] = input_glyph_key(family, back);
		/* Browse = the D-pad cell (the hint row names bound roles only). */
		f.glyphs[IB_GUI_UP] = input_glyph_key(family,
			family == INPUT_CAT_NUNCHUK ? 0 :
			family == INPUT_CAT_CLASSIC_CONTROLLER ? 200 : 400);
		f.glyphs[IB_GUI_PREVIOUS]
			= input_glyph_key(family,
							  family == INPUT_CAT_NUNCHUK				 ? 9 :
								  family == INPUT_CAT_CLASSIC_CONTROLLER ? 210 :
																		   409);
		f.glyphs[IB_GUI_PAGE]
			= input_glyph_key(family,
							  family == INPUT_CAT_NUNCHUK				 ? 8 :
								  family == INPUT_CAT_CLASSIC_CONTROLLER ? 211 :
																		   410);
		struct achievements_glyphs glyphs = screen_achievements_glyphs(&f);
		assert(glyphs.requirement
			   == (family == INPUT_CAT_NUNCHUK				  ? 0 :
					   family == INPUT_CAT_CLASSIC_CONTROLLER ? 10 :
																32));
		assert(glyphs.back
			   == (family == INPUT_CAT_NUNCHUK				  ? 2 :
					   family == INPUT_CAT_CLASSIC_CONTROLLER ? 12 :
																35));
		assert(glyphs.previous
			   == (family == INPUT_CAT_NUNCHUK				  ? 6 :
					   family == INPUT_CAT_CLASSIC_CONTROLLER ? 22 :
																37));
		assert(glyphs.next
			   == (family == INPUT_CAT_NUNCHUK				  ? 5 :
					   family == INPUT_CAT_CLASSIC_CONTROLLER ? 23 :
																38));
		draw_min_y = 10000;
		draw_max_y = -1;
		draw_calls = text_calls = browse_calls = back_calls = 0;
		drawn_requirement = drawn_back = -1;
		screen_achievements_render_owned(&b, &f, 0, 240, 854, 240);
		(void)approved_padlock_draws; (void)approved_padlock_borders;
		assert(corner_lock_draws == 0);
		assert(draw_calls > 0 && text_calls > 0 && draw_min_y == 240
			   && draw_max_y == 480);
		/* UI-HANDSON idea A: the pane's hint row is the locked Move / Tab /
		 * Back from the owner's bound glyphs, inside the 240-480 view and
		 * the pane's safe rows (Player 1's pane: 12 rows above the seam). */
		{
			const struct gutil_hint_row* row = screen_achievements_test_row();
			assert(row->count == 3 && row->strip.y >= 240
				   && row->strip.y + row->strip.height <= 480 - 12);
			assert(!strcmp(row->cells[0].label, "Move")
				   && row->cells[0].glyph[0] == glyphs.browse);
			assert(!strcmp(row->cells[1].label, "Tab")
				   && row->cells[1].glyph[0] == glyphs.previous
				   && row->cells[1].glyph[1] == glyphs.next);
			assert(!strcmp(row->cells[2].label, "Back")
				   && row->cells[2].glyph[0] == glyphs.back);
			(void)drawn_requirement; (void)drawn_back;
		}
		f.pressed[IB_GUI_PAGE] = true;
		screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
		assert(b.selected == 3);
		memset(f.pressed, 0, sizeof f.pressed);
		if(family == INPUT_CAT_NUNCHUK) {
			f.pointer_valid = true;
			f.pointer_x = 200; /* r20 list row 0: x 163..432, y 110..153 */
			f.pointer_y = 150;
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			f.pressed[IB_GUI_DOWN] = true;
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			assert(b.selected == 4);
			memset(f.pressed, 0, sizeof f.pressed);
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			assert(b.selected == 4); /* stationary IR cannot steal focus */
			f.pointer_x = 220;
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			assert(b.selected == 3);
			b.selected = 5;
			screen_achievements_open(&b, 0);
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			assert(b.selected == 5
				   && b.depth
					   == 0); /* first stationary report is not hover intent */
			f.pressed[IB_GUI_CLICK] = true;
			screen_achievements_update_owned(&b, &f, 0, 0, 854, 480);
			assert(b.selected == 3
				   && b.depth == 0); /* first click focuses its row, never the
										old row's parent */
			f.pressed[IB_GUI_CLICK] = false;
		}
		f.pressed[IB_INVENTORY] = true;
		assert(screen_achievements_update_owned(&b, &f, 0, 0, 854, 480)
			   == ACHIEVEMENTS_BACK);
	}
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
}

/* DESIGN-BUILD 11-22, lane 2 wave 1 item 4: r20 "achievements"
 * (tmp/jobs/ui-overhaul-1117/r20/fable/out/r20-fable-achievements.png), full
 * screen. Pinned numbers from the renderer that drew the picture
 * (render_r20_fable.py achievements()); the picture's pixels give the tabs.
 * RED on 8c14f1301 (the 576x432 panel with "<" ">" chips), GREEN after. */
static void r20_frame(struct input_player_frame* f, int family) {
	*f = (struct input_player_frame) {.connected = true, .category = family};
	for(int i = 0; i < IB_COUNT; i++)
		f->glyphs[i] = -1;
	int base = family == INPUT_CAT_NUNCHUK ? 0 :
		family == INPUT_CAT_CLASSIC_CONTROLLER ? 200 : 400;
	f->glyphs[IB_GUI_UP] = input_glyph_key(family, base);
	f->glyphs[IB_GUI_CLICK] = input_glyph_key(family, base + 4);
	f->glyphs[IB_INVENTORY] = input_glyph_key(family,
		family == INPUT_CAT_GAMECUBE ? 407 : base + 6);
	f->glyphs[IB_GUI_PREVIOUS] = input_glyph_key(family,
		family == INPUT_CAT_NUNCHUK ? 9 :
		family == INPUT_CAT_CLASSIC_CONTROLLER ? 210 : 409);
	f->glyphs[IB_GUI_PAGE] = input_glyph_key(family,
		family == INPUT_CAT_NUNCHUK ? 8 :
		family == INPUT_CAT_CLASSIC_CONTROLLER ? 211 : 410);
}
static enum achievements_action r20_press(struct achievements_board* b,
										  int button, int w) {
	struct input_player_frame f;
	r20_frame(&f, INPUT_CAT_NUNCHUK);
	if(button >= 0)
		f.pressed[button] = true;
	return screen_achievements_update_owned(b, &f, 0, 0, w, 480);
}
static void r20_full(void) {
	static const int widths[] = {640, 802, 854};
	static const int tab_x[] = {52, 152, 244, 356}, tab_w[] = {98, 90, 110, 102};
	for(int k = 0; k < 3; k++) {
		int w = widths[k], ox = (w - 640) / 2;
		struct achievements_layout l;
		screen_achievements_layout(&l, 0, 0, w, 480);
		assert(l.panel.x == ox + 42 && l.panel.y == 58 && l.panel.w == 556
			   && l.panel.h == 296
			   && "r20 achievements: the box is not {42,58,556,296} in the 640 frame");
		assert(l.header.x == ox + 54 && l.header.y == 70 && l.header.w == 532
			   && l.header.h == 30 && "r20 achievements: title strip {54,70,532,30}");
		for(int i = 0; i < 4; i++)
			assert(l.tabs[i].x == ox + tab_x[i] && l.tabs[i].y == 24
				   && l.tabs[i].w == tab_w[i] && l.tabs[i].h == 34
				   && "r20 achievements: joined tabs on rows 24..57");
		for(int i = 0; i < 4; i++)
			assert(l.rows[i].x == ox + 56 && l.rows[i].y == 110 + 48 * i
				   && l.rows[i].w == 270 && l.rows[i].h == 44
				   && "r20 achievements: list rows {56,110+48k,270,44}");
		assert(l.rows[4].w == 0 && l.rows[5].w == 0
			   && "r20 achievements: four list rows, no fifth");
		assert(l.chips[0].w == 0 && l.chips[1].w == 0 && l.list_header.w == 0
			   && "r20 achievements: no < > chips, no list header");
		assert(l.detail.x == ox + 336 && l.detail.y == 110 && l.detail.w == 248
			   && l.detail.h == 188 && "r20 achievements: detail {336,110,248,188}");
		/* the box ends above the hearts row (363) */
		assert(l.panel.y + l.panel.h <= 363);
#ifdef ACHIEVEMENTS_LIST_ROWS
		assert(l.back_button.x == ox + 56 && l.back_button.y == 300
			   && l.back_button.w == 528 && l.back_button.h == 40);
		assert(l.scroll.x == ox + 328 && l.scroll.y == 110 && l.scroll.w == 6
			   && l.scroll.h == 188);
#endif
	}
	char dir[256];
	test_fixture_dir("test_achievements_r20_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "r20", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	award(0);
	struct achievements_board b = {0};
	struct achievements_data d;
	struct input_player_frame f;
	screen_achievements_open(&b, 0);
	/* The hint row under the box, every controller family, 640 and 802:
	 * Move / Tab (two glyphs) / Back, style B, glyphs on rows 430..453. */
	for(int family = INPUT_CAT_NUNCHUK; family <= INPUT_CAT_GAMECUBE; family++)
		for(int k = 0; k < 2; k++) {
			r20_frame(&f, family);
			draw_min_y = 10000;
			draw_max_y = -1;
			earned_count_calls = small_text_calls = 0;
			screen_achievements_render_owned(&b, &f, 0, 0, widths[k], 480);
			const struct gutil_hint_row* row = screen_achievements_test_row();
			assert(row->count == 3 && !strcmp(row->cells[0].label, "Move")
				   && !strcmp(row->cells[1].label, "Tab")
				   && !strcmp(row->cells[2].label, "Back")
				   && "r20 achievements: the hint row is Move / Tab / Back");
			assert(row->cells[1].glyph_count == 2
				   && row->cells[1].glyph[0] == f.glyphs[IB_GUI_PREVIOUS]
				   && row->cells[1].glyph[1] == f.glyphs[IB_GUI_PAGE]
				   && row->cells[2].glyph[0] == f.glyphs[IB_INVENTORY]);
			/* the kit's full-screen row: glyphs on rows 430..453 */
			assert(row->glyph_y == 430 && row->text_y == 435);
			/* "1 of 16 earned" once in the strip; one 14 px line (tab count) */
			assert(earned_count_calls == 1 && small_text_calls == 1);
		}
	/* Focus: Up / Down walk the tab; Down from the last row is the Back
	 * button; Up returns; -/+ flip tabs; A on a row does nothing. */
	assert(b.selected == 0);
	r20_press(&b, IB_GUI_DOWN, 640);
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.selected == 2 && "r20 achievements: Down walks the open tab");
	r20_press(&b, IB_GUI_RIGHT, 640);
	assert(!b.detail && "r20 achievements: the detail well is not a focus stop");
	r20_press(&b, IB_GUI_CLICK, 640);
	assert(b.selected == 2 && b.depth == 0
		   && "r20 achievements: A on a row is not an action");
#ifdef ACHIEVEMENTS_LIST_ROWS
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.selected == 2 && b.back_focus);
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.back_focus);
	r20_press(&b, IB_GUI_UP, 640);
	assert(b.selected == 2 && !b.back_focus);
	/* Mining has six rows: the window of four follows the selection. */
	r20_press(&b, IB_GUI_PAGE, 640);
	assert(b.selected == 3 && screen_achievements_list_first(&b) == 0);
	for(int i = 0; i < 3; i++)
		r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.selected == 9 && screen_achievements_list_first(&b) == 0);
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.selected == 10 && screen_achievements_list_first(&b) == 1);
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.selected == 11 && screen_achievements_list_first(&b) == 2);
	for(int i = 0; i < 4; i++)
		r20_press(&b, IB_GUI_UP, 640);
	assert(b.selected == 4 && screen_achievements_list_first(&b) == 1);
	r20_press(&b, IB_GUI_UP, 640);
	assert(b.selected == 3 && screen_achievements_list_first(&b) == 0);
	/* Pointer, at 802 (ox 81): a drawn row is the row of the WINDOW; the
	 * tab under the pointer opens on A; the Back button goes back. */
	b.selected = 11;
	b.list_first = 2;
	r20_frame(&f, INPUT_CAT_NUNCHUK);
	f.pointer_valid = true;
	f.pointer_x = 81 + 100;
	f.pointer_y = 130; /* drawn row 0 = Mining row 2 (id 5) */
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	f.pointer_x += 20;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.selected == 5 && screen_achievements_list_first(&b) == 2);
	f.pointer_x = 81 + 400; /* the Combat tab, x 356..457, rows 24..57 */
	/* Combat is a CLOSED tab here (Mining is open): the kit draws its face 6
	 * rows lower, rows 30..57. A click in the empty band above the face
	 * (rows 24..29) opens nothing. */
	f.pointer_y = 26;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	f.pressed[IB_GUI_CLICK] = true;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	if(b.selected != 5) {
		fprintf(stderr, "a click at row 26, above the closed Combat tab's drawn "
				"face (rows 30..57), opened the tab (selected %d)\n", b.selected);
		assert(0 && "the empty band above a closed tab is a hit");
	}
	f.pressed[IB_GUI_CLICK] = false;
	f.pointer_y = 29.5F; /* the band's last row */
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	f.pressed[IB_GUI_CLICK] = true;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.selected == 5 && "row 29 is still the empty band");
	f.pressed[IB_GUI_CLICK] = false;
	/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the closed Combat face
	 * {356,30,102,28} is the frame's top -- on its first row (30) the 4
	 * pixels before x 360 and the 6 from x 452 are notched corners: ground */
	for(int n = 0; n < 2; n++) {
		f.pointer_x = 81 + (n ? 356 + 102 - 6 : 356 + 3);
		f.pointer_y = 30;
		screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
		screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
		f.pressed[IB_GUI_CLICK] = true;
		screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
		assert(b.selected == 5 && "a click on a closed tab's notched corner opened the tab");
		f.pressed[IB_GUI_CLICK] = false;
	}
	f.pointer_x = 81 + 400;
	f.pointer_y = 40;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.selected == 5);
	f.pressed[IB_GUI_CLICK] = true;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.selected == 12 && screen_achievements_list_first(&b) == 0);
	f.pressed[IB_GUI_CLICK] = false;
	/* the OPEN tab (Combat now) keeps its whole rectangle, rows 24..57 */
	f.pointer_y = 26;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	f.pressed[IB_GUI_CLICK] = true;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.selected == 12 && "the open tab's top rows are its own face");
	f.pressed[IB_GUI_CLICK] = false;
	f.pointer_x = 81 + 300; /* the Back button {56,300,528,40} */
	f.pointer_y = 320;
	screen_achievements_update_owned(&b, &f, 0, 0, 802, 480);
	assert(b.back_focus && b.open);
	f.pressed[IB_GUI_CLICK] = true;
	assert(screen_achievements_update_owned(&b, &f, 0, 0, 802, 480)
		   == ACHIEVEMENTS_BACK && !b.open);
	/* D-pad: A on the focused Back button goes back too. */
	screen_achievements_open(&b, 0);
	b.selected = 2;
	r20_press(&b, IB_GUI_DOWN, 640);
	assert(b.back_focus);
	assert(r20_press(&b, IB_GUI_CLICK, 640) == ACHIEVEMENTS_BACK && !b.open);
	/* The detail well's words never run into each other or out of the well:
	 * every achievement, in a fresh board (most are locked: "Requires: ...")
	 * and with everything earned ("Next: ..."). The picture's rows are the
	 * minimums. */
	for(int pass = 0; pass < 2; pass++) {
		if(pass)
			for(int id = 1; id < 16; id++)
				award(id);
		screen_achievements_read(0, &d);
		assert(d.state == ACHIEVEMENTS_READY && d.earned == (pass ? 16 : 1));
		struct achievements_layout l;
		screen_achievements_layout(&l, 0, 0, 640, 480);
		for(int id = 0; id < 16; id++) {
			struct achievements_detail_flow fl;
			assert(screen_achievements_detail_flow(&d, id, &l, &fl));
			assert(fl.name_lines == 1 && fl.state_y == 148 && fl.howto_y == 180);
			assert(fl.howto_lines >= 1 && fl.howto_lines <= 3);
			assert(fl.relation_lines <= 2 && fl.relation_y >= 224
				   && fl.relation_y >= fl.howto_y + 20 * fl.howto_lines);
			assert(fl.count_y >= 266
				   && fl.count_y >= fl.relation_y + 20 * fl.relation_lines);
			assert(fl.count_y + 14 <= l.detail.y + l.detail.h - 2);
			if(id == 0) /* the picture's state: 180 / 224 / 266 */
				assert(fl.howto_lines == 1 && fl.relation_y == 224
					   && fl.relation_lines == 1 && fl.count_y == 266);
			/* drawn in every state, both widths, inside the frame */
			screen_achievements_open(&b, 0);
			b.selected = id;
			r20_frame(&f, INPUT_CAT_NUNCHUK);
			draw_min_y = 10000;
			draw_max_y = -1;
			screen_achievements_render_owned(&b, &f, 0, 0, 802, 480);
			assert(draw_min_y == 0 && draw_max_y == 480);
		}
	}
#endif
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
}

static void capture_frame(const char* name, const struct achievements_board* b,
						  const struct input_player_frame* f, bool split) {
	int view_y = split && b->owner == 1 ? 240 : 0, other_y = view_y ? 0 : 240;
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(80, 110, 128);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	if(split) {
		/* Deliberately different lower pane; byte comparison below proves that
		 * the real board renderer did not touch it. This is a native-render
		 * fixture, not evidence of an admitted second player or a live gameplay
		 * session. */
		gfx_texture(false);
		gutil_texquad_col(0, other_y, 0, 0, 0, 0, 854, 240, 30, 65, 120, 255);
		gfx_texture(true);
		gutil_text(24, other_y + 24,
				   view_y ? "Player 1: untouched native capture fixture" :
							"Player 2: untouched native capture fixture",
				   16, true);
	}
	uint8_t *before = malloc(854 * 480 * 4), *after = malloc(854 * 480 * 4);
	assert(before && after);
	size_t w, h;
	gfx_copy_framebuffer(before, &w, &h);
	assert(w == 854 && h == 480);
	/* The app already scissors each view before painting menus. Exercise that
	 * same boundary, including an IR cursor which straddles the pane edge. */
	gfx_scissor(true, 0, view_y, 854, split ? 240 : 480);
	screen_achievements_render_owned(b, f, 0, view_y, 854, split ? 240 : 480);
	gfx_scissor(false, 0, 0, 0, 0);
	gfx_copy_framebuffer(after, &w, &h);
	if(split)
		assert(!memcmp(before + 854 * other_y * 4, after + 854 * other_y * 4,
					   854 * 240 * 4));
	assert(lodepng_encode32_file(name, after, (unsigned)w, (unsigned)h) == 0);
	free(before);
	free(after);
}
static void native_icon_equivalence(void) {
	uint8_t *normal = malloc(854 * 480 * 4), *gray = malloc(854 * 480 * 4);
	assert(normal && gray);
	struct achievements_data d;
	screen_achievements_read(0, &d);
	assert(d.state == ACHIEVEMENTS_READY);
	for(int id = 0; id < 16; id++)
		for(int size = 16; size <= 32; size += 8) {
			for(int locked = 0; locked < 2; locked++) {
				gfx_write_buffers(true, true, true);
				gfx_clear_buffers(211, 17, 203);
				glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
				gfx_matrix_texture(false, NULL);
				gfx_mode_gui();
				gfx_texture(true);
				screen_achievements_test_icon(d.rows[id].icon_item, locked, 64,
											  80, size);
				size_t w, h;
				gfx_copy_framebuffer(locked ? gray : normal, &w, &h);
				assert(w == 854 && h == 480);
			}
			int mismatch = 0, pixels = 0;
			for(int i = 0; i < 854 * 480; i++) {
				bool n = normal[i * 4] != 211 || normal[i * 4 + 1] != 17
					|| normal[i * 4 + 2] != 203;
				bool g = gray[i * 4] != 211 || gray[i * 4 + 1] != 17
					|| gray[i * 4 + 2] != 203;
				mismatch += n != g;
				pixels += n;
			}
			if(mismatch)
				fprintf(stderr,
						"native icon silhouette mismatch id=%d item=%u size=%d "
						"pixels=%d\n",
						id, d.rows[id].icon_item, size, mismatch);
			assert(pixels > 0 && mismatch == 0);
		}
	free(normal);
	free(gray);
	puts("PASS native grayscale silhouettes: all 16 real catalog icons at "
		 "16/24/32 match the normal inventory renderer");
}
static int captures(const char* pack, const char* out) {
	native_capture = true;
	gstate.config_user.root = json_value_init_object();
	assert(json_object_dotset_string(
			   json_value_get_object(gstate.config_user.root),
			   "paths.texturepack", pack)
		   == JSONSuccess);
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), 854, 480);
	glfwPollEvents();
	assert(tex_init());
	blocks_init();
	items_init();
	render_item_init();
	gfx_update_light(1.0F, 0.0F, 0.0F, light_lookup_overworld);
	char dir[256];
	test_fixture_dir("test_achievements_capture_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0);
	assert(achievements_init(dir));
	assert(achievements_bind(0, 17, "capture", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "capture2", ACH_MODE_LOCAL_WORLD)
		   == ACH_BIND_OK);
	native_icon_equivalence();
	award(0);
	award(1);
	award(2);
	award(3);
	award(4);
	award(9);
	struct achievements_board b = {0};
	screen_achievements_open(&b, 0);
	struct input_player_frame f
		= {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int i = 0; i < IB_COUNT; i++)
		f.glyphs[i] = -1;
	f.glyphs[IB_GUI_UP] = input_glyph_key(INPUT_CAT_NUNCHUK, 900);
	f.glyphs[IB_GUI_CLICK] = input_glyph_key(INPUT_CAT_NUNCHUK, 4);
	f.glyphs[IB_INVENTORY] = input_glyph_key(INPUT_CAT_NUNCHUK, 6);
	f.glyphs[IB_GUI_PREVIOUS] = input_glyph_key(INPUT_CAT_NUNCHUK, 9);
	f.glyphs[IB_GUI_PAGE] = input_glyph_key(INPUT_CAT_NUNCHUK, 8);
	char file[1024];
	b.selected = 3;
	snprintf(file, sizeof file, "%s/native-full-854.png", out);
	capture_frame(file, &b, &f, false);
	b.selected = 8;
	snprintf(file, sizeof file, "%s/native-split-854.png", out);
	capture_frame(file, &b, &f, true);
	b.pointer_available = true;
	b.pointer_x = 80;
	b.pointer_y = 239;
	b.pointer_angle = 45;
	snprintf(file, sizeof file, "%s/native-split-edge-pointer-854.png", out);
	capture_frame(file, &b, &f, true);
	b.pointer_available = false;
	struct achievements_board second = {0};
	screen_achievements_open(&second, 1);
	second.selected = 8;
	snprintf(file, sizeof file, "%s/native-split-owner2-854.png", out);
	capture_frame(file, &second, &f, true);
	achievements_unbind(0, 17);
	snprintf(file, sizeof file, "%s/native-unavailable-854.png", out);
	capture_frame(file, &b, &f, false);
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
	puts("PASS native OpenGL captures: real API fixtures P1 6/16 and P2 0/16; "
		 "other 854x240 RGBA pane untouched for each opener and edge cursor; "
		 "unavailable honest");
	return 0;
}

/* UI-HANDSON 4 (maintainer ruling 2026-11-23: idea A, both panes): the split
 * achievements pane is the r20 screen at pane size
 * (merge/ui-handson/out/ach-split-A-p1.png, -p2.png). RED on 04216c0a8 (the
 * ribbon of seven tiles with Browse / Requirement / Back), GREEN after. */
static void pane_a(void) {
#ifndef ACHIEVEMENTS_PANE_API
	assert(!"UI-HANDSON 4: the split achievements pane is still the ribbon "
			"(no r20 pane layout)");
#else
	/* geometry, 640 and 802, both panes; pane-local rows (y = 0) */
	for(int wide = 0; wide < 2; wide++) {
		int w = wide ? 802 : 640, ox = wide ? 81 : 0;
		for(int owner = 0; owner < 2; owner++) {
			enum menu_pane pane = owner ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
			int b = owner ? 12 : 24;
			struct achievements_layout l;
			screen_achievements_layout_pane(&l, pane, 0, 0, w, 240);
			assert(l.split && l.pane == pane && l.list_rows == 3);
			rect(l.tabs[0], ox + 52, b, 98, 28);
			rect(l.tabs[1], ox + 152, b, 90, 28);
			rect(l.tabs[2], ox + 244, b, 110, 28);
			rect(l.tabs[3], ox + 356, b, 102, 28);
			rect(l.panel, ox + 42, b + 28, 556, 144);
			rect(l.header, ox + 54, b + 36, 532, 24);
			for(int k = 0; k < 3; k++)
				rect(l.rows[k], ox + 56, b + 64 + 34 * k, 270, 32);
			rect(l.scroll, ox + 328, b + 64, 6, 100);
			rect(l.detail, ox + 336, b + 64, 248, 100);
			/* inside the pane's box rows b .. b+171 and the 640 frame's
			 * safe columns; no Back button in the box */
			assert(l.tabs[0].y >= b && l.panel.y + l.panel.h <= b + 172);
			assert(l.panel.x >= ox + 32 && l.panel.x + l.panel.w <= ox + 608);
			assert(l.back_button.w == 0);
			assert(l.rows[2].y + l.rows[2].h <= l.panel.y + l.panel.h - 8);
			assert(l.detail.y + l.detail.h <= l.panel.y + l.panel.h - 8);
		}
	}
	char dir[256];
	test_fixture_dir("test_achievements_pane_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "pane0", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "pane1", ACH_MODE_LOCAL_WORLD)
		   == ACH_BIND_OK);
	award(0);
	for(unsigned owner = 0; owner < 2; owner++) {
		int base = owner ? 12 : 24;
		struct achievements_board b = {0};
		struct input_player_frame f;
		r20_frame(&f, INPUT_CAT_NUNCHUK);
		screen_achievements_open(&b, owner);
		struct achievements_layout l;
		screen_achievements_layout_pane(
			&l, owner ? MENU_PANE_BOTTOM : MENU_PANE_TOP, 0, 0, 640, 240);
		/* D-pad: Down walks the open tab; the last row is the end (no Back
		 * button in a pane); -/+ turn the tab; the window follows. */
#define PANE_PRESS(BTN)                                                       \
	do {                                                                      \
		memset(f.pressed, 0, sizeof f.pressed);                               \
		f.pressed[BTN] = true;                                                \
		assert(screen_achievements_update_owned(&b, &f, 0, 0, 640, 240)       \
			   == ACHIEVEMENTS_NONE);                                         \
		memset(f.pressed, 0, sizeof f.pressed);                               \
	} while(0)
		PANE_PRESS(IB_GUI_DOWN);
		PANE_PRESS(IB_GUI_DOWN);
		assert(b.selected == 2);
		PANE_PRESS(IB_GUI_DOWN);
		assert(b.selected == 2 && !b.back_focus);
		PANE_PRESS(IB_GUI_PAGE);
		assert(b.selected == 3 && b.list_first == 0);
		for(int k = 0; k < 3; k++)
			PANE_PRESS(IB_GUI_DOWN);
		assert(b.selected == 9 && b.list_first == 1
			   && "the pane's three-row window does not follow the highlight");
		for(int k = 0; k < 2; k++)
			PANE_PRESS(IB_GUI_DOWN);
		assert(b.selected == 11 && b.list_first == 3);
		PANE_PRESS(IB_GUI_CLICK); /* A is not an action */
		assert(b.selected == 11 && b.depth == 0);
		PANE_PRESS(IB_GUI_PREVIOUS);
		assert(b.selected == 0);
		/* hit = drawn: the pointer resting, then moving, on the third row
		 * lights it; on the Combat tab's face + A opens Combat; just above a
		 * closed tab's face (its empty rows) nothing. */
		screen_achievements_open(&b, owner);
		f.pointer_valid = true;
		f.pointer_normalized = false;
		f.pointer_x = l.rows[2].x + 100;
		f.pointer_y = l.rows[2].y + 16;
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		assert(b.selected == 0); /* a first stationary report is not intent */
		f.pointer_x += 20;
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		assert(b.selected == 2 && "the drawn third row is not its hit rect");
		f.pointer_x = l.tabs[3].x + 50;
		f.pointer_y = l.tabs[3].y + 3; /* above the closed tab's face */
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		assert(b.pointer_target == -1);
		f.pointer_y = l.tabs[3].y + 16; /* on the face */
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		f.pressed[IB_GUI_CLICK] = true;
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		memset(f.pressed, 0, sizeof f.pressed);
		assert(b.selected == 12 && "A on the Combat tab's face did not open it");
		f.pointer_valid = false;
		screen_achievements_update_owned(&b, &f, 0, 0, 640, 240);
		/* the picture's words, inside the pane's rows */
		screen_achievements_open(&b, owner);
		b.selected = 0;
		draw_min_y = 0;
		draw_max_y = 240;
		draw_calls = text_calls = browse_calls = back_calls = 0;
		needs_calls = pane_count_calls = player_count_calls = 0;
		earned_count_calls = 0;
		pane_small_names = true;
		screen_achievements_render_owned(&b, &f, 0, 0, 640, 240);
		assert(draw_calls > 0 && browse_calls == 0);
		assert(player_count_calls == 1 && earned_count_calls == 1
			   && "the strip does not say \"Player N   n of 16 earned\"");
		assert(pane_count_calls == 1 && needs_calls == 0
			   && "an available / earned achievement does not show the page "
				  "count line");
		const struct gutil_hint_row* row = screen_achievements_test_row();
		assert(row->count == 3 && !strcmp(row->cells[0].label, "Move")
			   && !strcmp(row->cells[1].label, "Tab")
			   && !strcmp(row->cells[2].label, "Back"));
		/* the hint row stands in the pane's safe rows, under the box */
		(void)base;
		assert(row->strip.y >= l.panel.y + l.panel.h
			   && row->strip.y + row->strip.height <= (owner ? 240 - 24 : 240 - 12));
		/* a locked achievement names what it needs instead */
		b.selected = 1;
		struct achievements_data d;
		screen_achievements_read(owner, &d);
		if(screen_achievements_state(&d, 1) == ACHIEVEMENT_LOCKED) {
			needs_calls = pane_count_calls = 0;
			screen_achievements_render_owned(&b, &f, 0, 0, 640, 240);
			assert(needs_calls == 1 && pane_count_calls == 0);
		} else
			assert(owner == 0); /* Player 1 earned Taking Inventory above */
		pane_small_names = false;
		/* the detail flow: every achievement's lines stay inside the well */
		for(int id = 0; id < 16; id++) {
			struct achievements_pane_flow fl;
			assert(screen_achievements_pane_flow(&d, id, &l, &fl));
			int end = fl.howto_y + 20 * fl.howto_lines;
			if(fl.last_y >= 0)
				end = fl.last_y + 14;
			assert(fl.howto_lines >= 1 && fl.howto_lines <= 3);
			assert(fl.state_y >= l.detail.y + 6
				   && end <= l.detail.y + l.detail.h - 4
				   && "a pane detail line leaves the well");
			assert(fl.name_y < 0 || fl.name_y + 20 == fl.state_y);
		}
#undef PANE_PRESS
	}
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
	puts("PASS UI-HANDSON idea A: the split achievements pane (both panes, "
		 "640 + 802, D-pad, pointer hit = drawn, words, detail flow)");
#endif
}

/* Drive the live split parent, with main's absolute input pane and local GUI
 * projection. The board is real; only graphics/audio boundaries are wrapped. */
static void split_pause_entry(void) {
	/* Recovery can expand this owner-local menu to a full-height pane. */
	/* UI card 10: the locked column; the status line stays above the hearts. */
	struct menu_composition expanded;
		/* STATS-SCREEN: five actions (the last, Statistics, shares row 1) */
	local_pause_compose(&expanded, 0, 0, 640, 480, 0, LOCAL_PAUSE_MENU_ROWS);
	struct menu_rect status = pause_lock_status(0, 0, 640, 480);
	assert(expanded.action_count == 5
		   && status.y >= expanded.actions[3].y + expanded.actions[3].h
		   && status.y + status.h <= 363);
	char dir[256];
	test_fixture_dir("test_achievements_split_pause_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "split0", ACH_MODE_LOCAL_WORLD) == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "split1", ACH_MODE_LOCAL_WORLD) == ACH_BIND_OK);
	for(unsigned owner = 0; owner < 2; owner++) {
		struct client_session* s = &gstate.players[owner];
		local_pause_reset(&s->pause);
		struct achievements_board* b = screen_achievements_owner(owner);
		*b = (struct achievements_board){0};
		assert(local_pause_open(&s->pause, owner == 0));
		for(int width = 640; width <= 854; width += 214) {
			struct menu_composition c;
						local_pause_compose_pane(&c, 0, owner * 240, width, 240, 80,
				LOCAL_PAUSE_MENU_ROWS,
				owner ? MENU_PANE_BOTTOM : MENU_PANE_TOP);
			assert(c.action_count == 5 && c.notice_in_header);
			/* STATS-SCREEN (option-B.png): three rows of 38, 8 apart, from
			 * pane row b+42 (b = 24 top, 12 bottom); Achievements is the
			 * left 200 px cell of the second row */
			const struct menu_rect expected = {
				width == 640 ? 116 : 223,
				owner * 240 + (owner ? 12 : 24) + 42 + 46, 200, 38};
			assert(!memcmp(&c.actions[1], &expected, sizeof expected));
			for(int k = 0; k < 5; k++)
				assert(menu_rect_contains(&c.view, &c.actions[k]));
		}
		struct input_player_frame f = {.connected = true,
			.category = INPUT_CAT_GAMECUBE};
				/* STATS-SCREEN: Achievements is under the wide "Back to game" row */
		f.pressed[IB_GUI_DOWN] = true;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240);
		f.pressed[IB_GUI_DOWN] = false;
		f.pressed[IB_GUI_CLICK] = true;
		assert(local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240)
			   == LOCAL_PAUSE_NONE);
		assert(b->open && b->owner == owner && b->selected == 0);
		assert(s->pause.open && !s->pause.exit_pending);
		f.pressed[IB_GUI_CLICK] = false;
		f.pressed[IB_GUI_DOWN] = true; /* idea A: Down walks the pane's list */
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240);
		assert(b->selected == 1);
		f.pressed[IB_GUI_DOWN] = false;
		f.pointer_valid = true;
		f.pointer_x = 400;
		f.pointer_y = owner * 240 + 60;
		struct input_player_frame original = f;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240);
		assert(b->pointer_available && b->pointer_x == 400 && b->pointer_y == 60);
		assert(!memcmp(&f, &original, sizeof f));
		f.pointer_valid = false;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240);
		draw_min_y = 10000; draw_max_y = -1;
		local_pause_render(&s->pause, owner, &f, 0, 0, 854, 240);
		assert(draw_min_y == 0 && draw_max_y == 240);
		f.pressed[IB_INVENTORY] = true;
		assert(local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240)
			   == LOCAL_PAUSE_NONE);
		assert(s->pause.page == LOCAL_PAUSE_MENU && s->pause.selected == 1
			   && s->pause.open && !b->open);
		f.pressed[IB_INVENTORY] = false;
		f.pressed[IB_GUI_CLICK] = true;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240);
		assert(b->open && b->selected == 1);
		f.pressed[IB_GUI_CLICK] = false;
		f.pressed[IB_HOME] = true;
		assert(local_pause_update(&s->pause, s, &f, 0, owner * 240, 854, 240)
			   == LOCAL_PAUSE_BACK);
		assert(!s->pause.open && !b->open && !s->pause.exit_pending);
	}
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
	puts("PASS real split Pause -> Achievements: both owners, local projection, Back cell 1, remembered selection, Home resume");
}

static void pause_entry(void) {
	int id;
	const char* label;
	for(int wide = 0; wide < 2; wide++) {
		int width = wide ? 854 : 640, pw = wide ? 720 : 576;
		struct menu_composition c;
		screen_pause_test_composition(&c, width, 480);
				assert(c.action_count == 6);
		/* STATS-SCREEN (option-B.png): the column of rows 46 apart from y
		 * 115, 308 wide; row 1 is Achievements | Statistics (152 px halves,
		 * 4 apart; Statistics is the last action). */
		(void)pw;
		for(int i = 0; i < 5; i++)
			rect(c.actions[i], (width - 308) / 2, 115 + i * 46,
				 i == 1 ? 152 : 308, 38);
		rect(c.actions[5], (width - 308) / 2 + 156, 161, 152, 38);
		screen_pause_test_composition(&c, width, 240);
		assert(c.action_count == 5);
		/* three rows of 38, 8 apart, from pane row b+42 (b = 24) */
		rect(c.actions[0], (width - 408) / 2 + 4, 66, 400, 38);
		rect(c.actions[1], (width - 408) / 2, 112, 200, 38);
		rect(c.actions[4], (width - 408) / 2 + 208, 112, 200, 38);
		rect(c.actions[2], (width - 408) / 2, 158, 200, 38);
		rect(c.actions[3], (width - 408) / 2 + 208, 158, 200, 38);
	}
	assert(screen_pause_test_button_count(true) == 6);
	assert(screen_pause_test_button_count(false) == 5);
	assert(screen_pause_test_button(1, true, true, &id, &label));
	assert(id == 5 && !strcmp(label, "Achievements"));
	assert(screen_pause_test_button(2, false, true, &id, &label));
	assert(id == 0 && !strcmp(label, "Options..."));
	assert(screen_pause_test_button(1, false, true, &id, &label));
	assert(id == 5 && !strcmp(label, "Achievements"));
	screen_set(&screen_pause);
	screen_pause_test_activate_row(1);
	assert(gstate.players[0].current_screen == &screen_achievements);
	screen_achievements_return_pause();
	assert(gstate.players[0].current_screen == &screen_pause
		   && screen_pause_achievements_focused());
}

/* The split board sits on the pack's own box art (gui/crafting.png tiles), so
 * on Isabella II the box is dark (lead, lane 3 review r1, 2026-11-22: literal
 * dark ink on a dark box cannot be read). With the material built from the
 * repo's Isabella II sheet the way the loader does, no plain word of the
 * split board may be dark, for every selected achievement; with the neutral
 * material the board still has Beta's dark words. */
static void ink_isabella(void) {
	unsigned char* rgba = NULL;
	unsigned w = 0, h = 0;
	/* ctest runs this test in the build folder: look upward for the repo */
	static const char* const sheets[3] = {"packs/isabella-ii/gui/crafting.png",
		"../packs/isabella-ii/gui/crafting.png",
		"../../packs/isabella-ii/gui/crafting.png"};
	for(int k = 0; k < 3 && !rgba; k++)
		if(lodepng_decode32_file(&rgba, &w, &h, sheets[k]) != 0) {
			free(rgba);
			rgba = NULL;
		}
	assert(rgba && w >= 256 && h >= 256 && "the Isabella II fixture sheet");
	uint8_t px[MENU_MATERIAL_SAMPLES][4];
	bool valid[MENU_MATERIAL_SAMPLES];
	int scale = (int)w / 256;
	for(int k = 0; k < MENU_MATERIAL_SAMPLES; k++) {
		int x = menu_material_sample_at[k][0] * scale,
			y = menu_material_sample_at[k][1] * scale;
		memcpy(px[k], rgba + ((size_t)y * w + (size_t)x) * 4, 4);
		valid[k] = true;
	}
	free(rgba);
	struct menu_material isa;
	menu_material_from_samples(px, valid, &isa);
	assert(isa.ink[0] >= 0xC0 && isa.panel[0] < 0x90 && "Isabella II: dark box, light ink");
	char dir[256];
	test_fixture_dir("test_achievements_ink_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "ink", ACH_MODE_LOCAL_WORLD) == ACH_BIND_OK);
	struct input_player_frame f = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int i = 0; i < IB_COUNT; i++)
		f.glyphs[i] = -1;
	int checked = 0;
	for(int pass = 0; pass < 2; pass++) {
		menu_material_set(pass ? &isa : NULL);
		for(int id = 0; id < 16; id++) {
			struct achievements_board b = {0};
			screen_achievements_open(&b, 0);
			b.selected = id;
			draw_min_y = 10000;
			draw_max_y = -1;
			plain_words = dark_plain_words = 0;
			first_dark_word[0] = 0;
			screen_achievements_render_owned(&b, &f, 0, 240, 854, 240);
			/* UI-HANDSON idea A: every word the pane itself draws stands
			 * in a well (white / pale / green with shadow), so it draws no
			 * plain word on the box's own colour in any pack; the open
			 * tab's label is the kit's (pack ink, test_ui_lock_pack_material). */
			assert(plain_words == 0
				   && "the pane drew a plain word on the box's colour");
			if(pass && dark_plain_words) {
				fprintf(stderr, "Isabella II, split board, achievement %d: %d dark "
						"word(s) on the dark box, first \"%s\"\n", id,
						dark_plain_words, first_dark_word);
				assert(0 && "a dark word on Isabella II's dark achievements box");
			}
			checked++;
		}
	}
	menu_material_set(NULL);
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
	printf("PASS ink: split Achievements board, %d frames, no dark word on "
		   "Isabella II's box\n", checked);
}

int main(int argc, char** argv) {
	if(argc == 4 && !strcmp(argv[1], "--capture"))
		return captures(argv[2], argv[3]);
	layout();
	catalog();
	module_and_navigation();
	controllers_and_ir();
	r20_full();
	pane_a();
	split_pause_entry();
	pause_entry();
	ink_isabella();
	puts("PASS approved achievements: exact layouts, branches, real owner "
		 "data, states, back stack, controller glyphs, deliberate IR, owner "
		 "isolation, pause entry/focus");
	return 0;
}
