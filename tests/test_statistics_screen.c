/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* STATS-SCREEN (maintainer 2026-11-28: "add a statistics screen like Beta",
 * option B, merge/STATS-SCREEN-DESIGN/option-B.png).
 *
 * RED on baf7134b7: the Game menu has no Statistics button (5 rows full
 * screen, 4 in a pane) and source/game/gui/screen_statistics.h does not
 * exist, so this file compiles there with the screen sections left out, says
 * so, and fails. GREEN after: Beta's formats, the three tabs, the "> 0" row
 * filter, "-" cells, Beta's sort cycle and comparator, pages (9 / 6 lines,
 * 4 / 3 rows), both Pause menus' entry, both layouts, the hint rows, and
 * that looking changes no counter.
 *
 * `test_statistics_screen --capture <pack dir> <out dir>` renders each tab
 * (full screen and both split panes) with the real PC renderer. */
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
#define CW_HAVE_ACTOR_IDENT
#include "block/blocks.h"
#include "game/achievements/achievements_api.h"
#include "game/gui/local_pause.h"
#include "game/gui/screen.h"
#if defined(__has_include)
#if __has_include("game/gui/screen_statistics.h")
#include "game/gui/screen_statistics.h"
#define HAVE_STATISTICS 1
#endif
#endif
#include "graphics/gui_util.h"
#include "graphics/render_item.h"
#include "item/items.h"
#include "light_brightness.h"
#include "lodepng/lodepng.h"
#include "platform/gfx.h"
#include "platform/input_glyph.h"
#include "platform/menu_sound.h"

static int fails;
#define CHECK(cond, ...)                                                       \
	do {                                                                       \
		if(!(cond)) {                                                          \
			fails++;                                                           \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
			printf(__VA_ARGS__);                                               \
			printf("  [%s]\n", #cond);                                         \
		}                                                                      \
	} while(0)

/* ---- the graphics boundary (as test_achievements_screen) ----------------- */
static bool native_capture;
#define WORDS_MAX 160
static struct word {
	int x, y, size;
	bool shadow;
	uint8_t r, g, b;
	char s[40];
} words[WORDS_MAX];
static int word_count, item_draws, last_item_size, menu_cues;
static uint16_t item_ids[16];
void __real_audio_menu_event(enum menu_sound_event, ptime_t);
void __wrap_audio_menu_event(enum menu_sound_event cue, ptime_t now) {
	menu_cues++;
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
	if(native_capture)
		__real_gfx_draw_quads(n, v, c, uv);
}
void __real_gfx_draw_quads_flt(size_t, const float*, const uint8_t*,
							   const float*);
void __wrap_gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* c,
							   const float* uv) {
	if(native_capture)
		__real_gfx_draw_quads_flt(n, v, c, uv);
}
void __real_gutil_draw_item_sized(struct item_data*, int, int, int, int);
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	if(native_capture) {
		__real_gutil_draw_item_sized(item, x, y, size, layer);
		return;
	}
	if(item_draws < 16)
		item_ids[item_draws] = item->id;
	item_draws++;
	last_item_size = size;
}
void __real_gutil_text_rgb(int, int, const char*, int, bool, uint8_t, uint8_t,
						   uint8_t);
void __wrap_gutil_text_rgb(int x, int y, const char* s, int size, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	if(native_capture) {
		__real_gutil_text_rgb(x, y, s, size, shadow, r, g, b);
		return;
	}
	if(word_count < WORDS_MAX) {
		struct word* w = &words[word_count++];
		*w = (struct word) {x, y, size, shadow, r, g, b, ""};
		snprintf(w->s, sizeof w->s, "%s", s);
	}
}
int __real_gutil_prompt_glyph(int, int, int, int);
int __wrap_gutil_prompt_glyph(int x, int y, int size, int glyph) {
	if(native_capture)
		return __real_gutil_prompt_glyph(x, y, size, glyph);
	return glyph < 0 ? 0 : size;
}
static const struct word* word(const char* s) {
	for(int i = 0; i < word_count; i++)
		if(!strcmp(words[i].s, s))
			return &words[i];
	return NULL;
}
static int word_times(const char* s) {
	int n = 0;
	for(int i = 0; i < word_count; i++)
		n += !strcmp(words[i].s, s);
	return n;
}

static void frame(struct input_player_frame* f, int family) {
	*f = (struct input_player_frame) {.connected = true, .category = family};
	for(int i = 0; i < IB_COUNT; i++)
		f->glyphs[i] = -1;
	int base = family == INPUT_CAT_NUNCHUK ? 0 :
		family == INPUT_CAT_CLASSIC_CONTROLLER ? 200 :
												 400;
	f->glyphs[IB_GUI_UP] = input_glyph_key(family, base);
	f->glyphs[IB_GUI_DOWN] = f->glyphs[IB_GUI_UP];
	f->glyphs[IB_GUI_CLICK] = input_glyph_key(family, base + 4);
	f->glyphs[IB_HOME] = input_glyph_key(family, base + 5);
	f->glyphs[IB_INVENTORY] = input_glyph_key(
		family, family == INPUT_CAT_GAMECUBE ? 407 : base + 6);
	f->glyphs[IB_GUI_PREVIOUS] = input_glyph_key(
		family, family == INPUT_CAT_NUNCHUK ? 9 :
			family == INPUT_CAT_CLASSIC_CONTROLLER ? 210 :
													 409);
	f->glyphs[IB_GUI_PAGE] = input_glyph_key(
		family, family == INPUT_CAT_NUNCHUK ? 8 :
			family == INPUT_CAT_CLASSIC_CONTROLLER ? 211 :
													 410);
}
#ifdef HAVE_STATISTICS
/* A label of the hint row the last render drew (the kit paints the row's
 * words inside gui_util.c, where the text wrapper above does not see them). */
static bool hint(const char* label) {
	const struct gutil_hint_row* row = screen_statistics_test_row();
	for(int k = 0; k < row->count; k++)
		if(row->cells[k].label && !strcmp(row->cells[k].label, label))
			return true;
	return false;
}
#endif
static bool rect_is(struct menu_rect r, int x, int y, int w, int h) {
	return r.x == x && r.y == y && r.w == w && r.h == h;
}

/* ---- the Pause menus: where the button is (base APIs only) --------------- */
static void pause_entry(void) {
	int id = -99;
	const char* label = "";
	size_t full = screen_pause_test_button_count(true);
	size_t pane = screen_pause_test_button_count(false);
	CHECK(full == 6, "full-screen Game menu has %d buttons, want 6 "
		  "(no Statistics button)\n", (int)full);
	CHECK(pane == 5, "compact Game menu has %d buttons, want 5 "
		  "(no Statistics button)\n", (int)pane);
	bool found = false;
	for(size_t k = 0; k < full; k++)
		if(screen_pause_test_button(k, true, true, &id, &label)
		   && !strcmp(label, "Statistics")) {
			found = true;
			/* Beta's id 6 (GuiIngameMenu.java:19); the LAST action, so the
			 * older rows keep their index */
			CHECK(id == 6 && k == full - 1, "Statistics is action %d id %d\n",
				  (int)k, id);
		}
	CHECK(found, "no \"Statistics\" button in the Game menu\n");
	if(!found)
		return;
	/* older rows unchanged: 0 Back, 1 Achievements, 2 Options, 3 packs, 4 exit */
	CHECK(screen_pause_test_button(1, true, true, &id, &label) && id == 5
		  && !strcmp(label, "Achievements"), "row 1 is %s\n", label);
	CHECK(screen_pause_test_button(4, true, true, &id, &label) && id == 1
		  && !strcmp(label, "Save and quit"), "row 4 is %s\n", label);
	for(int wide = 0; wide < 2; wide++) {
		int width = wide ? 802 : 640, x0 = (width - 308) / 2;
		struct menu_composition c;
		screen_pause_test_composition(&c, width, 480);
		CHECK(c.action_count == 6, "full composition %d\n",
			  (int)c.action_count);
		/* option-B.png: rows 308 x 38, 46 apart from y 115; row 1 is two
		 * 152 px halves 4 apart, Achievements | Statistics */
		CHECK(rect_is(c.actions[0], x0, 115, 308, 38), "Back to game row\n");
		CHECK(rect_is(c.actions[1], x0, 161, 152, 38), "Achievements half\n");
		CHECK(rect_is(c.actions[5], x0 + 156, 161, 152, 38),
			  "Statistics half at %d,%d %dx%d\n", c.actions[5].x,
			  c.actions[5].y, c.actions[5].w, c.actions[5].h);
		for(int k = 2; k < 5; k++)
			CHECK(rect_is(c.actions[k], x0, 115 + 46 * k, 308, 38),
				  "row %d\n", k);
		/* nothing reaches the hearts (363) */
		CHECK(c.actions[4].y + c.actions[4].h <= 344, "rows end above 344\n");
		CHECK(gutil_font_width("Achievements", 16) <= 152 - 12
			  && gutil_font_width("Statistics", 16) <= 152 - 12,
			  "labels fit their halves\n");
				/* below 480 rows: three rows of 38, 8 apart, from b+42 (b = 24),
		 * under the badge: Back to game (400 px, the kit's widest button) /
		 * Achievements | Statistics / Options | exit */
		int g = (width - 408) / 2;
		screen_pause_test_composition(&c, width, 240);
		CHECK(c.action_count == 5, "compact composition %d\n",
			  (int)c.action_count);
		CHECK(rect_is(c.actions[0], g + 4, 66, 400, 38), "compact Back to game\n");
		CHECK(rect_is(c.actions[1], g, 112, 200, 38), "compact Achievements\n");
		CHECK(rect_is(c.actions[4], g + 208, 112, 200, 38),
			  "compact Statistics\n");
		CHECK(rect_is(c.actions[2], g, 158, 200, 38), "compact Options\n");
		CHECK(rect_is(c.actions[3], g + 208, 158, 200, 38), "compact exit\n");
		/* clear of the pane badge (510,24,96,40 in the 640 frame) and inside
		 * the pane's box rows b .. b+171 */
		CHECK(c.actions[0].y >= 24 + 40 && c.actions[3].y + c.actions[3].h <= 24 + 172,
			  "compact rows between the badge and the hint row\n");
	}
#ifdef LOCAL_PAUSE_MENU_ROWS
	/* the D-pad over the picture; Up / Down walk the OLD rows */
	static const int down_full[6] = {1, 2, 3, 4, 4, 2};
	static const int up_full[6] = {0, 0, 1, 2, 3, 0};
	for(int k = 0; k < 6; k++) {
		CHECK(pause_lock_stats_nav(true, 6, k, 0, 1) == down_full[k],
			  "full Down from %d\n", k);
		CHECK(pause_lock_stats_nav(true, 6, k, 0, -1) == up_full[k],
			  "full Up from %d\n", k);
	}
	CHECK(pause_lock_stats_nav(true, 6, 1, 1, 0) == 5
		  && pause_lock_stats_nav(true, 6, 5, -1, 0) == 1
		  && pause_lock_stats_nav(true, 6, 0, 1, 0) == 0
		  && pause_lock_stats_nav(true, 6, 2, 1, 0) == 2,
		  "full Left / Right only inside the pair\n");
	static const int down_pane[5] = {1, 2, 2, 3, 3};
	static const int up_pane[5] = {0, 0, 1, 4, 0};
	static const int right_pane[5] = {0, 4, 3, 3, 4};
	static const int left_pane[5] = {0, 1, 2, 2, 1};
	for(int k = 0; k < 5; k++) {
		CHECK(pause_lock_stats_nav(false, 5, k, 0, 1) == down_pane[k],
			  "pane Down from %d\n", k);
		CHECK(pause_lock_stats_nav(false, 5, k, 0, -1) == up_pane[k],
			  "pane Up from %d\n", k);
		CHECK(pause_lock_stats_nav(false, 5, k, 1, 0) == right_pane[k],
			  "pane Right from %d\n", k);
		CHECK(pause_lock_stats_nav(false, 5, k, -1, 0) == left_pane[k],
			  "pane Left from %d\n", k);
	}
#endif
}

#ifdef HAVE_STATISTICS
/* The owner the helper events are for: slot 0 (generation 17) or 1 (18). */
static uint8_t ev_slot;
static void remote_stat(uint32_t stat_id, int amount) {
	struct game_event ev = {.kind = GE_REMOTE_STAT,
							.authority = GE_AUTH_PACKET200,
							.who = {.slot = ev_slot,
									.generation = 17u + ev_slot}};
	ev.u.remote.stat_id = (int32_t)stat_id;
	ev.u.remote.amount = amount;
	game_event_emit(&ev);
	achievements_tick();
}
static void client_event(enum game_event_kind kind, uint8_t sub, uint32_t cm) {
	struct game_event ev = {.kind = kind,
							.authority = GE_AUTH_CLIENT,
							.sub = sub,
							.who = {.slot = ev_slot,
									.generation = 17u + ev_slot}};
	if(kind == GE_MOVED)
		ev.u.move.cm = cm;
	game_event_emit(&ev);
	achievements_tick();
}
static enum statistics_action press(struct statistics_board* b, int button,
									int w, int h) {
	struct input_player_frame f;
	frame(&f, INPUT_CAT_NUNCHUK);
	if(button >= 0)
		f.pressed[button] = true;
	return screen_statistics_update_owned(b, &f, 0, 0, w, h);
}
static enum statistics_action point(struct statistics_board* b,
									struct menu_rect r, bool click, int w,
									int h) {
	struct input_player_frame f;
	frame(&f, INPUT_CAT_NUNCHUK);
	f.pointer_valid = true;
	f.pointer_x = r.x + r.w / 2;
	f.pointer_y = r.y + r.h / 2;
	f.pressed[IB_GUI_CLICK] = click;
	return screen_statistics_update_owned(b, &f, 0, 0, w, h);
}
static void fmt(int type, uint32_t v, const char* want) {
	char buf[CW_STAT_VALUE_MAX];
	CHECK(stats_format_value((uint8_t)type, v, buf, sizeof buf)
		  && !strcmp(buf, want), "format %u -> \"%s\", want \"%s\"\n", v, buf,
		  want);
}

/* Beta's three formatters, at their unit boundaries. */
static void formats(void) {
	/* StatTypeDistance.java:4-8: km above 0.5 km, m above 0.5 m, else cm */
	fmt(CW_STAT_TYPE_DISTANCE, 0u, "0 cm");
	fmt(CW_STAT_TYPE_DISTANCE, 50u, "50 cm");
	fmt(CW_STAT_TYPE_DISTANCE, 51u, "0.51 m");
	fmt(CW_STAT_TYPE_DISTANCE, 12400u, "124.00 m");
	fmt(CW_STAT_TYPE_DISTANCE, 50000u, "500.00 m");
	fmt(CW_STAT_TYPE_DISTANCE, 50001u, "0.50 km");
	fmt(CW_STAT_TYPE_DISTANCE, 832000u, "8.32 km");
	/* StatTypeTime.java:13-20, ticks: s, then m / h / d / y above 0.5. The
	 * m / h / d / y forms go through DecimalFormat("########0.00"); the
	 * seconds form does NOT -- line 19 appends " s" to the plain double
	 * value, so Java prints Double.toString: "0.0 s",
	 * "0.5 s", "1.25 s", "30.0 s" (never "0.00 s"). */
	fmt(CW_STAT_TYPE_TIME, 10u, "0.5 s");
	fmt(CW_STAT_TYPE_TIME, 20u, "1.0 s");
	fmt(CW_STAT_TYPE_TIME, 25u, "1.25 s");
	fmt(CW_STAT_TYPE_TIME, 0u, "0.0 s");
	fmt(CW_STAT_TYPE_TIME, 600u, "30.0 s");
	fmt(CW_STAT_TYPE_TIME, 601u, "0.50 m");
	fmt(CW_STAT_TYPE_TIME, 36000u, "30.00 m");
	fmt(CW_STAT_TYPE_TIME, 36001u, "0.50 h");
	fmt(CW_STAT_TYPE_TIME, 172800u, "2.40 h");
	fmt(CW_STAT_TYPE_TIME, 864000u, "12.00 h");
	fmt(CW_STAT_TYPE_TIME, 864001u, "0.50 d");
	fmt(CW_STAT_TYPE_TIME, 315360001u, "0.50 y");
	/* StatTypeSimple: US thousands separators */
	fmt(CW_STAT_TYPE_SIMPLE, 0u, "0");
	fmt(CW_STAT_TYPE_SIMPLE, 1204u, "1,204");
	{
		/* NumberFormat.getIntegerInstance(Locale.US) (StatBase.java:13): the
		 * group separator is the comma byte 0x2C, never a dot. (A pack font
		 * whose comma looks like a dot -- Earth & Ash -- draws this same
		 * string; the Beta font draws a comma.) */
		char buf[CW_STAT_VALUE_MAX];
		CHECK(stats_format_value(CW_STAT_TYPE_SIMPLE, 1204u, buf, sizeof buf)
			  && buf[1] == 0x2C && !strchr(buf, '.') && strlen(buf) == 5,
			  "thousands separator in \"%s\"\n", buf);
	}
	fmt(CW_STAT_TYPE_SIMPLE, 1234567u, "1,234,567");
}

static void layouts(void) {
	for(int wide = 0; wide < 2; wide++) {
		int w = wide ? 802 : 640, ox = wide ? 81 : 0;
		struct statistics_layout l;
		screen_statistics_layout(&l, MENU_PANE_FULL, 0, 0, w, 480);
		/* option-B.png, full screen: the Achievements box, its strip and
		 * its button place; three joined tabs on rows 24..57 */
		CHECK(!l.split && rect_is(l.panel, ox + 42, 58, 556, 296)
			  && rect_is(l.header, ox + 54, 70, 532, 30), "full box\n");
		CHECK(rect_is(l.tabs[0], ox + 52, 24, 112, 34)
			  && rect_is(l.tabs[1], ox + 166, 24, 98, 34)
			  && rect_is(l.tabs[2], ox + 266, 24, 86, 34), "full tabs\n");
		CHECK(rect_is(l.list, ox + 56, 110, 528, 188)
			  && rect_is(l.done, ox + 56, 300, 528, 40), "full list / Done\n");
		CHECK(l.general_rows == 9 && l.list_rows == 4 && l.line_pitch == 20,
			  "full page sizes\n");
		for(int k = 0; k < 4; k++)
			CHECK(rect_is(l.rows[k], ox + 56, 132 + 42 * k, 528, 40),
				  "full row %d\n", k);
		CHECK(l.head_edge[0] == ox + 362 && l.head_edge[1] == ox + 466
			  && l.head_edge[2] == ox + 570 && l.heads_y == 112,
			  "full column edges\n");
		/* the box ends above the hearts (363); 9 lines fit the well */
		CHECK(l.panel.y + l.panel.h <= 363
			  && 4 + 9 * l.line_pitch <= l.list.h, "full fits\n");
		for(int owner = 0; owner < 2; owner++) {
			enum menu_pane pane = owner ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
			int b = owner ? 12 : 24;
			screen_statistics_layout(&l, pane, 0, 0, w, 240);
			/* option-B.png, split: tabs (b, 34), box {42,b+34,556,138},
			 * no strip, no Done button */
			CHECK(l.split && l.pane == pane
				  && rect_is(l.panel, ox + 42, b + 34, 556, 138)
				  && l.header.w == 0 && l.done.w == 0, "pane box\n");
			CHECK(rect_is(l.tabs[0], ox + 52, b, 112, 34)
				  && rect_is(l.tabs[2], ox + 266, b, 86, 34), "pane tabs\n");
			CHECK(rect_is(l.list, ox + 50, b + 42, 540, 122), "pane list\n");
			CHECK(l.general_rows == 6 && l.list_rows == 3
				  && l.line_pitch == 19, "pane page sizes\n");
			for(int k = 0; k < 3; k++)
				CHECK(rect_is(l.rows[k], ox + 50, b + 65 + 33 * k, 540, 32),
					  "pane row %d\n", k);
			CHECK(l.head_edge[2] == ox + 576 && l.title_right == ox + 586
				  && l.title_y == b + 12, "pane edges\n");
			/* inside the pane's box rows b .. b+171 */
			CHECK(l.panel.y + l.panel.h <= b + 172
				  && l.rows[2].y + l.rows[2].h <= l.panel.y + l.panel.h - 6
				  && 4 + 6 * l.line_pitch <= l.list.h, "pane fits\n");
		}
	}
}

static void render(const struct statistics_board* b, int family, int w,
				   int h) {
	struct input_player_frame f;
	frame(&f, family);
	word_count = item_draws = 0;
	screen_statistics_render_owned(b, &f, 0, 0, w, h);
}

static void model_and_screen(void) {
	char dir[256], buf[CW_STAT_VALUE_MAX];
	const char* name = NULL;
	struct statistics_board b = {0};
	/* nothing bound: an honest message, no numbers, General only */
	screen_statistics_open(&b, 0);
	CHECK(b.open && b.tab == STATISTICS_GENERAL
		  && !screen_statistics_ready(0, buf, sizeof buf) && buf[0],
		  "unbound profile reads as not ready\n");
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(word("Statistics unavailable for this player.")
		  && !word("Times played") && !word("Page 1 of 3"),
		  "unbound: message only\n");
	press(&b, IB_GUI_PAGE, 640, 480);
	CHECK(b.tab == STATISTICS_GENERAL, "unbound: no other tab\n");

	test_fixture_dir("test_statistics_screen_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "stats0", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "stats1", ACH_MODE_LOCAL_WORLD)
		   == ACH_BIND_OK);

	/* ---- General: 23 lines, Beta's names, order and formats ---- */
	static const char* const names[]
		= {"Times played", "Worlds played", "Saves loaded",
		   "Multiplayer joins", "Games quit", "Minutes Played",
		   "Distance Walked", "Distance Swum", "Distance Fallen",
		   "Distance Climbed", "Distance Flown", "Distance Dove",
		   "Distance by Minecart", "Distance by Boat", "Distance by Pig",
		   "Jumps", "Items Dropped", "Damage Dealt", "Damage Taken",
		   "Number of Deaths", "Mob Kills", "Player Kills", "Fish Caught"};
	screen_statistics_open(&b, 0);
	CHECK(screen_statistics_ready(0, NULL, 0)
		  && screen_statistics_rows(&b, STATISTICS_GENERAL) == 23,
		  "General has 23 lines\n");
	for(int i = 0; i < 23; i++)
		CHECK(screen_statistics_general(0, i, &name, buf, sizeof buf)
			  && !strcmp(name, names[i]), "General line %d is \"%s\"\n", i,
			  name ? name : "?");
	CHECK(!screen_statistics_general(0, 23, &name, buf, sizeof buf),
		  "no 24th line\n");
	/* a fresh profile: Beta's zeros per type */
	screen_statistics_general(0, 5, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "0.0 s"), "fresh Minutes Played \"%s\"\n", buf);
	screen_statistics_general(0, 6, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "0 cm"), "fresh Distance Walked \"%s\"\n", buf);
	/* empty Blocks / Items: skipped by - / + (Beta disables the buttons) */
	CHECK(screen_statistics_rows(&b, STATISTICS_BLOCKS) == 0
		  && screen_statistics_rows(&b, STATISTICS_ITEMS) == 0,
		  "fresh profile: no rows\n");
	press(&b, IB_GUI_PAGE, 640, 480);
	CHECK(b.tab == STATISTICS_GENERAL, "empty tabs are skipped\n");

	client_event(GE_MOVED, GE_MOVE_WALK, 50001u);
	client_event(GE_JUMPED, 0, 0);
	for(int i = 0; i < 601; i++)
		client_event(GE_TICK, GE_TICK_NOT_RIDING, 0);
	remote_stat(2022u, 2); /* deaths: server-owned, Packet 200 */
	screen_statistics_general(0, 6, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "0.50 km"), "Distance Walked \"%s\"\n", buf);
	screen_statistics_general(0, 5, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "0.50 m"), "Minutes Played \"%s\"\n", buf);
	screen_statistics_general(0, 15, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "1"), "Jumps \"%s\"\n", buf);
	screen_statistics_general(0, 19, &name, buf, sizeof buf);
	CHECK(!strcmp(buf, "2"), "Number of Deaths \"%s\"\n", buf);

	/* ---- pages: 9 + 9 + 5 full screen, 6 + 6 + 6 + 5 in a pane ---- */
	CHECK(screen_statistics_page_rows(STATISTICS_GENERAL, false) == 9
		  && screen_statistics_page_rows(STATISTICS_GENERAL, true) == 6
		  && screen_statistics_page_rows(STATISTICS_BLOCKS, false) == 4
		  && screen_statistics_page_rows(STATISTICS_ITEMS, true) == 3,
		  "page sizes\n");
	CHECK(screen_statistics_pages(&b, STATISTICS_GENERAL, false) == 3
		  && screen_statistics_pages(&b, STATISTICS_GENERAL, true) == 4,
		  "General pages\n");
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(word("Statistics") && word("Page 1 of 3") && word("Done"),
		  "full General: title, page, Done\n");
	CHECK(word("Times played") && word("Distance Fallen")
		  && !word("Distance Climbed"), "page 1 = lines 1..9\n");
	{
		const struct word* n = word("Distance Walked");
		const struct word* v = word("0.50 km");
		struct statistics_layout l;
		screen_statistics_layout(&l, MENU_PANE_FULL, 0, 0, 640, 480);
		CHECK(n && v && n->x == l.list.x + 12 && n->y == l.list.y + 5 + 6 * 20
			  && v->y == n->y && n->size == 16 && n->shadow && n->r == 255
			  && v->x + gutil_font_width("0.50 km", 16) == l.list.x + l.list.w - 12,
			  "General line: name left, value right-aligned\n");
	}
	/* hint row: Page / Tab / Done, glyphs only there */
	CHECK(hint("Page") && hint("Tab") && hint("Done") && !hint("Sort")
		  && !hint("Move") && word_times("Done") == 1, "General hints\n");
	CHECK(screen_statistics_test_row()->count == 3, "General hint cells\n");
	CHECK(press(&b, IB_GUI_UP, 640, 480) == STATISTICS_NONE
		  && b.page[STATISTICS_GENERAL] == 0, "Up on page 1 stays\n");
	press(&b, IB_GUI_DOWN, 640, 480);
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(b.page[0] == 1 && word("Page 2 of 3") && word("Distance Climbed")
		  && word("Damage Dealt") && !word("Damage Taken"),
		  "page 2 = lines 10..18\n");
	press(&b, IB_GUI_DOWN, 640, 480);
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(b.page[0] == 2 && word("Page 3 of 3") && word("Fish Caught")
		  && word("Damage Taken") && !b.done_focus, "page 3 = lines 19..23\n");
	/* Down past the last page: the Done button; Up comes back */
	press(&b, IB_GUI_DOWN, 640, 480);
	CHECK(b.page[0] == 2 && b.done_focus, "Down past the end -> Done\n");
	press(&b, IB_GUI_UP, 640, 480);
	CHECK(b.page[0] == 2 && !b.done_focus, "Up leaves Done\n");
	press(&b, IB_GUI_DOWN, 640, 480);
	CHECK(press(&b, IB_GUI_CLICK, 640, 480) == STATISTICS_BACK && !b.open,
		  "Select on Done closes\n");
	/* a split pane: 6 lines a page, no Done button, title on the tab line */
	screen_statistics_open(&b, 0);
	render(&b, INPUT_CAT_NUNCHUK, 640, 240);
	CHECK(word("Statistics") && word("1 of 4") && !word("Page 1 of 3")
		  && !word("Done") && hint("Done") && word("Minutes Played")
		  && !word("Distance Walked"), "pane General page 1 = 6 lines\n");
	{
		const struct word* t = word("Statistics");
		const struct word* p = word("1 of 4");
		CHECK(t && p && p->y == 24 + 12 && t->y == p->y
			  && p->x + gutil_font_width("1 of 4", 16) == 586
			  && t->x + gutil_font_width("Statistics", 16) == p->x - 14,
			  "pane title words on the tab line\n");
	}
	for(int i = 0; i < 5; i++)
		press(&b, IB_GUI_DOWN, 640, 240);
	render(&b, INPUT_CAT_NUNCHUK, 640, 240);
	CHECK(b.page[0] == 3 && !b.done_focus && word("4 of 4")
		  && word("Fish Caught") && word("Damage Taken")
		  && !word("Damage Dealt"), "pane last page = 5 lines, no Done\n");

	/* ---- Blocks / Items ---- */
	remote_stat(CW_STAT_MINE_BASE + 1u, 1204);	/* stone */
	remote_stat(CW_STAT_CRAFT_BASE + 1u, 64);
	remote_stat(CW_STAT_USE_BASE + 1u, 12);
	remote_stat(CW_STAT_MINE_BASE + 3u, 1500);	/* dirt: no craft counter */
	remote_stat(CW_STAT_USE_BASE + 3u, 64);
	remote_stat(CW_STAT_MINE_BASE + 5u, 14);	/* planks */
	remote_stat(CW_STAT_CRAFT_BASE + 5u, 256);
	remote_stat(CW_STAT_USE_BASE + 5u, 88);
	remote_stat(CW_STAT_MINE_BASE + 17u, 96);	/* wood: no craft counter */
	remote_stat(CW_STAT_USE_BASE + 17u, 12);
	remote_stat(CW_STAT_USE_BASE + 20u, 24);	/* glass: used only */
	remote_stat(CW_STAT_USE_BASE + 270u, 5);	/* wooden pickaxe */
	remote_stat(CW_STAT_BREAK_BASE + 270u, 2);
	remote_stat(CW_STAT_CRAFT_BASE + 270u, 3);
	remote_stat(CW_STAT_USE_BASE + 297u, 7);	/* bread: never depleted */
	remote_stat(CW_STAT_CRAFT_BASE + 297u, 1);
	const struct stats_profile* profile = achievements_debug_profile(0);
	struct stats_profile* before = malloc(sizeof *before);
	assert(profile && before);
	memcpy(before, profile, sizeof *before);

	screen_statistics_open(&b, 0);
	/* Beta's list: blocks with their own mine counter whose Mined, Used or
	 * Crafted count is above 0, in id order (GuiSlotStatsBlock:233-250) */
	CHECK(screen_statistics_rows(&b, STATISTICS_BLOCKS) == 5,
		  "Blocks rows %d\n", screen_statistics_rows(&b, STATISTICS_BLOCKS));
	static const uint16_t by_id[5] = {1, 3, 5, 17, 20};
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i) == by_id[i],
			  "Blocks row %d is %u\n", i,
			  screen_statistics_row_id(&b, STATISTICS_BLOCKS, i));
	CHECK(screen_statistics_rows(&b, STATISTICS_ITEMS) == 2
		  && screen_statistics_row_id(&b, STATISTICS_ITEMS, 0) == 270
		  && screen_statistics_row_id(&b, STATISTICS_ITEMS, 1) == 297,
		  "Items rows\n");
	CHECK(!strcmp(screen_statistics_head(STATISTICS_BLOCKS, 0), "Crafted")
		  && !strcmp(screen_statistics_head(STATISTICS_BLOCKS, 1), "Used")
		  && !strcmp(screen_statistics_head(STATISTICS_BLOCKS, 2), "Mined")
		  && !strcmp(screen_statistics_head(STATISTICS_ITEMS, 0), "Depleted")
		  && !strcmp(screen_statistics_head(STATISTICS_ITEMS, 1), "Crafted")
		  && !strcmp(screen_statistics_head(STATISTICS_ITEMS, 2), "Used"),
		  "column heads (GuiSlotStatsBlock:287, GuiSlotStatsItem:67)\n");
	/* cells: a number where Beta keeps a counter, "-" where it keeps none */
	CHECK(screen_statistics_cell(0, STATISTICS_BLOCKS, 1, 2, buf, sizeof buf)
		  && !strcmp(buf, "1,204"), "stone mined \"%s\"\n", buf);
	CHECK(screen_statistics_cell(0, STATISTICS_BLOCKS, 1, 0, buf, sizeof buf)
		  && !strcmp(buf, "64"), "stone crafted \"%s\"\n", buf);
	CHECK(!screen_statistics_cell(0, STATISTICS_BLOCKS, 3, 0, buf, sizeof buf)
		  && !strcmp(buf, "-"), "dirt crafted \"%s\" (no counter)\n", buf);
	CHECK(screen_statistics_cell(0, STATISTICS_BLOCKS, 20, 2, buf, sizeof buf)
		  && !strcmp(buf, "0"), "glass mined \"%s\" (a counter at 0)\n", buf);
	CHECK(screen_statistics_cell(0, STATISTICS_ITEMS, 270, 0, buf, sizeof buf)
		  && !strcmp(buf, "2"), "pickaxe depleted \"%s\"\n", buf);
	CHECK(!screen_statistics_cell(0, STATISTICS_ITEMS, 297, 0, buf, sizeof buf)
		  && !strcmp(buf, "-"), "bread depleted \"%s\" (no counter)\n", buf);
	CHECK(screen_statistics_cell(0, STATISTICS_ITEMS, 297, 2, buf, sizeof buf)
		  && !strcmp(buf, "7"), "bread used \"%s\"\n", buf);
	CHECK(stats_counter_exists(CW_STAT_ARRAY_MINE, 1)
		  && !stats_counter_exists(CW_STAT_ARRAY_MINE, 7)
		  && !stats_counter_exists(CW_STAT_ARRAY_CRAFT, 3)
		  && stats_counter_exists(CW_STAT_ARRAY_USE, 3)
		  && !stats_counter_exists(CW_STAT_ARRAY_BREAK, 3)
		  && stats_counter_exists(CW_STAT_ARRAY_BREAK, 270)
		  && !stats_counter_exists(CW_STAT_ARRAY_BREAK, 297),
		  "stats_counter_exists\n");
	CHECK(!strcmp(screen_statistics_row_name(1), "Stone")
		  && !strcmp(screen_statistics_row_name(5), "Wooden Planks")
		  && !strcmp(screen_statistics_row_name(297), "Bread"),
		  "row names are Beta's\n");
	/* the lists never outgrow their fixed arrays */
	{
		int blocks = 0, items = 0;
		for(unsigned id = 1; id < 256; id++)
			blocks += stat_canonical_block((uint16_t)id) == id;
		for(unsigned id = 256; id < ITEMS_MAX; id++) {
			struct item_data stack = {.id = (uint16_t)id, .count = 1};
			items += stats_counter_exists(CW_STAT_ARRAY_USE, (uint16_t)id)
				&& item_get(&stack) != NULL;
		}
		printf("Beta list sizes: %d blocks, %d items (cap %d)\n", blocks,
			   items, STATISTICS_LIST_CAP);
		CHECK(blocks > 0 && blocks <= STATISTICS_LIST_CAP && items > 0
			  && items <= STATISTICS_LIST_CAP, "list cap\n");
	}

	/* - / + walk the tabs and clamp at the ends */
	press(&b, IB_GUI_PAGE, 640, 480);
	CHECK(b.tab == STATISTICS_BLOCKS, "+ opens Blocks\n");
	press(&b, IB_GUI_PAGE, 640, 480);
	CHECK(b.tab == STATISTICS_ITEMS, "+ opens Items\n");
	press(&b, IB_GUI_PAGE, 640, 480);
	CHECK(b.tab == STATISTICS_ITEMS, "+ clamps on Items\n");
	press(&b, IB_GUI_PREVIOUS, 640, 480);
	press(&b, IB_GUI_PREVIOUS, 640, 480);
	press(&b, IB_GUI_PREVIOUS, 640, 480);
	CHECK(b.tab == STATISTICS_GENERAL, "- clamps on General\n");
	press(&b, IB_GUI_PAGE, 640, 480);

	/* Blocks, full screen: 4 rows a page, names written, word heads */
	CHECK(screen_statistics_pages(&b, STATISTICS_BLOCKS, false) == 2
		  && screen_statistics_pages(&b, STATISTICS_BLOCKS, true) == 2
		  && screen_statistics_pages(&b, STATISTICS_ITEMS, false) == 1,
		  "list pages\n");
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(word("Page 1 of 2") && word("Block") && word("Crafted")
		  && word("Used") && word("Mined") && word("Stone") && word("Dirt")
		  && word("Wooden Planks") && word("Wood") && !word("Glass"),
		  "Blocks page 1: heads and four named rows\n");
	CHECK(item_draws == 4 && item_ids[0] == 1 && item_ids[3] == 17
		  && last_item_size == 32, "four 32 px icons\n");
	{
		struct statistics_layout l;
		screen_statistics_layout(&l, MENU_PANE_FULL, 0, 0, 640, 480);
		const struct word* nm = word("Stone");
		const struct word* v = word("1,204");
		const struct word* dash = word("-");
		const struct word* head = word("Mined");
		const struct word* blk = word("Block");
		CHECK(nm && nm->x == l.rows[0].x + 50 && nm->y == l.rows[0].y + 12
			  && nm->r == 255 && nm->shadow, "row name place\n");
		CHECK(v && v->y == l.rows[0].y + 12
			  && v->x + gutil_font_width("1,204", 16) == l.head_edge[2],
			  "numbers right-aligned on the column edge\n");
		CHECK(dash && dash->r == GUTIL_PALE
			  && dash->x + gutil_font_width("-", 16) == l.head_edge[0]
			  && dash->y == l.rows[1].y + 12 && word_times("-") == 2,
			  "\"-\" cells are pale (dirt and wood crafted)\n");
		CHECK(head && head->y == l.heads_y && head->r == 255 && head->b == 255
			  && head->x + gutil_font_width("Mined", 16) == l.head_edge[2],
			  "head word, not sorted: white\n");
		CHECK(blk && !blk->shadow && blk->x == l.list.x + 4
			  && blk->y == l.heads_y, "\"Block\" in the box ink\n");
	}
	/* hint row: Move / Sort / Tab / Done */
	CHECK(hint("Move") && hint("Sort") && hint("Tab") && hint("Done")
		  && !hint("Page") && screen_statistics_test_row()->count == 4,
		  "Blocks hints\n");
	/* Move is the owner's D-pad glyph: the cross (cell 24) for the Wii
	 * Remote's D-pad key, as in the picture; a legend, not a target */
	CHECK(input_glyph_key(INPUT_CAT_NUNCHUK, 0) == 24
		  && screen_statistics_test_row()->cells[0].glyph[0] == 24
		  && screen_statistics_test_row()->cells[0].legend,
		  "Move glyph %d\n", screen_statistics_test_row()->cells[0].glyph[0]);
	/* the same row on the other pads; a pane keeps its four hints */
	render(&b, INPUT_CAT_CLASSIC_CONTROLLER, 640, 480);
	CHECK(screen_statistics_test_row()->count == 4, "Classic hints\n");
	render(&b, INPUT_CAT_GAMECUBE, 640, 240);
	CHECK(screen_statistics_test_row()->count == 4 && hint("Sort")
		  && hint("Done") && !word("Done"), "GameCube pane hints\n");
	CHECK(item_draws == 3 && last_item_size == 26 && word("1 of 2")
		  && !word("Wood"), "pane Blocks: three rows, 26 px icons\n");

	/* Beta's sort cycle on a head (GuiSlotStats.func_27266_c) with Beta's
	 * comparator (SorterStatsBlock): most first, least first, off */
	CHECK(b.cursor[STATISTICS_BLOCKS] == 2 && b.sort_col[STATISTICS_BLOCKS] == -1,
		  "opens unsorted, cursor on the last column\n");
	press(&b, IB_GUI_CLICK, 640, 480); /* Mined, most first */
	static const uint16_t mined_most[5] = {3, 1, 17, 5, 20};
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i)
			  == mined_most[i], "Mined most first, row %d is %u\n", i,
			  screen_statistics_row_id(&b, STATISTICS_BLOCKS, i));
	CHECK(b.sort_col[1] == 2 && b.sort_dir[1] == -1, "sort state 1\n");
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	{
		const struct word* head = word("Mined");
		CHECK(head && head->r == 255 && head->g == 255 && head->b == 0xA0,
			  "the sorted head is yellow\n");
	}
	press(&b, IB_GUI_CLICK, 640, 480); /* least first */
	static const uint16_t mined_least[5] = {20, 5, 17, 1, 3};
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i)
			  == mined_least[i], "Mined least first, row %d is %u\n", i,
			  screen_statistics_row_id(&b, STATISTICS_BLOCKS, i));
	press(&b, IB_GUI_CLICK, 640, 480); /* off: id order */
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i) == by_id[i],
			  "sort off, row %d\n", i);
	CHECK(b.sort_col[1] == -1 && b.sort_dir[1] == 0, "sort state off\n");
	/* Left moves the column cursor; a missing counter sorts after every
	 * existing one in BOTH directions (SorterStatsBlock.java:99-106) */
	press(&b, IB_GUI_RIGHT, 640, 480);
	CHECK(b.cursor[1] == 2, "Right clamps\n");
	press(&b, IB_GUI_LEFT, 640, 480);
	press(&b, IB_GUI_LEFT, 640, 480);
	press(&b, IB_GUI_LEFT, 640, 480);
	CHECK(b.cursor[1] == 0, "Left to Crafted, clamps\n");
	press(&b, IB_GUI_CLICK, 640, 480);
	/* crafted: planks 256, stone 64, glass 0 (a counter), then dirt and
	 * wood (no counter) by id */
	static const uint16_t crafted_most[5] = {5, 1, 20, 3, 17};
	static const uint16_t crafted_least[5] = {20, 1, 5, 3, 17};
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i)
			  == crafted_most[i], "Crafted most first, row %d is %u\n", i,
			  screen_statistics_row_id(&b, STATISTICS_BLOCKS, i));
	press(&b, IB_GUI_CLICK, 640, 480);
	for(int i = 0; i < 5; i++)
		CHECK(screen_statistics_row_id(&b, STATISTICS_BLOCKS, i)
			  == crafted_least[i], "Crafted least first, row %d is %u\n", i,
			  screen_statistics_row_id(&b, STATISTICS_BLOCKS, i));
	/* another head starts its own cycle at most first */
	press(&b, IB_GUI_RIGHT, 640, 480);
	press(&b, IB_GUI_CLICK, 640, 480);
	CHECK(b.sort_col[1] == 1 && b.sort_dir[1] == -1
		  && screen_statistics_row_id(&b, STATISTICS_BLOCKS, 0) == 5,
		  "Used most first: planks 88\n");
	/* pages of the list; a sort goes back to page 1 */
	press(&b, IB_GUI_DOWN, 640, 480);
	CHECK(b.page[1] == 1, "Blocks page 2\n");
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(word("Page 2 of 2") && item_draws == 1, "one row on page 2\n");
	press(&b, IB_GUI_CLICK, 640, 480);
	CHECK(b.page[1] == 0, "sorting returns to page 1\n");

	/* Items: Depleted / Crafted / Used, "Item" */
	press(&b, IB_GUI_PAGE, 640, 480);
	render(&b, INPUT_CAT_NUNCHUK, 640, 480);
	CHECK(b.tab == STATISTICS_ITEMS && word("Item") && word("Depleted")
		  && word("Wooden Pickaxe") && word("Bread") && word_times("-") == 1
		  && word("Page 1 of 1") && item_draws == 2, "Items tab\n");
	press(&b, IB_GUI_CLICK, 640, 480); /* cursor on Used: most first */
	CHECK(screen_statistics_row_id(&b, STATISTICS_ITEMS, 0) == 297,
		  "Items sorted by Used: bread 7 first\n");
	press(&b, IB_GUI_LEFT, 640, 480);
	press(&b, IB_GUI_LEFT, 640, 480);
	press(&b, IB_GUI_CLICK, 640, 480); /* Depleted: bread has no counter */
	press(&b, IB_GUI_CLICK, 640, 480); /* least first: still after */
	CHECK(screen_statistics_row_id(&b, STATISTICS_ITEMS, 0) == 270
		  && screen_statistics_row_id(&b, STATISTICS_ITEMS, 1) == 297,
		  "a row without the counter stays last\n");

	/* the pointer: tabs, heads and Done */
	{
		struct statistics_layout l;
		screen_statistics_layout(&l, MENU_PANE_FULL, 0, 0, 640, 480);
		screen_statistics_open(&b, 0);
		point(&b, l.tabs[1], true, 640, 480);
		CHECK(b.tab == STATISTICS_BLOCKS, "pointer opens the Blocks tab\n");
		int tw = gutil_font_width("Crafted", 16);
		struct menu_rect head = {l.head_edge[0] - tw, l.heads_y, tw, 16};
		point(&b, head, true, 640, 480);
		CHECK(b.cursor[1] == 0 && b.sort_col[1] == 0 && b.sort_dir[1] == -1,
			  "pointer sorts the head it is on\n");
		/* over blank space Select does nothing (not even the cursor's
		 * column); after a D-pad press the D-pad's choice is back */
		struct menu_rect blank = {l.list.x + 200, l.heads_y, 2, 2};
		point(&b, blank, true, 640, 480);
		CHECK(b.sort_col[1] == 0 && b.sort_dir[1] == -1 && b.open,
			  "Select over blank space sorted\n");
		press(&b, IB_GUI_RIGHT, 640, 480);
		press(&b, IB_GUI_CLICK, 640, 480);
		CHECK(b.cursor[1] == 1 && b.sort_col[1] == 1,
			  "the D-pad's column after a D-pad press\n");
		/* the pointer comes back and moves onto Done: the press is its again */
		struct menu_rect done2 = l.done;
		done2.x += 12;
		point(&b, l.done, false, 640, 480);
		CHECK(point(&b, done2, true, 640, 480) == STATISTICS_BACK && !b.open,
			  "pointer on Done closes\n");
	}
	/* Back and Home */
	screen_statistics_open(&b, 0);
	CHECK(press(&b, IB_INVENTORY, 640, 480) == STATISTICS_BACK && !b.open,
		  "Back closes\n");
	screen_statistics_open(&b, 0);
	CHECK(press(&b, IB_HOME, 640, 480) == STATISTICS_RESUME && !b.open,
		  "Home resumes\n");
	/* each owner reads their own profile */
	struct statistics_board second = {0};
	screen_statistics_open(&second, 1);
	CHECK(screen_statistics_rows(&second, STATISTICS_BLOCKS) == 0
		  && screen_statistics_general(1, 15, &name, buf, sizeof buf)
		  && !strcmp(buf, "0"), "Player 2 sees Player 2's counters\n");
	/* looking changed nothing */
	CHECK(!memcmp(before, achievements_debug_profile(0), sizeof *before),
		  "the screen is read-only\n");
	free(before);

	/* ---- entry from both Pause menus ---- */
	screen_set(&screen_pause);
	screen_pause_test_activate_row(5);
	CHECK(gstate.players[0].current_screen == &screen_statistics
		  && screen_statistics_owner(0)->open, "Pause -> Statistics\n");
	screen_statistics_return_pause();
	CHECK(gstate.players[0].current_screen == &screen_pause
		  && screen_pause_statistics_focused()
		  && screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_STATISTICS,
		  "back on the Statistics button\n");
	for(unsigned owner = 0; owner < 2; owner++) {
		struct client_session* s = &gstate.players[owner];
		struct statistics_board* sb = screen_statistics_owner(owner);
		struct input_player_frame f;
		local_pause_reset(&s->pause);
		*sb = (struct statistics_board) {0};
		assert(local_pause_open(&s->pause, owner == 0));
		struct menu_composition c;
		local_pause_compose_pane(&c, 0, owner * 240, 640, 240, 0,
								 LOCAL_PAUSE_MENU_ROWS,
								 owner ? MENU_PANE_BOTTOM : MENU_PANE_TOP);
				int by = owner * 240 + (owner ? 12 : 24) + 42;
		CHECK(c.action_count == 5 && rect_is(c.actions[0], 120, by, 400, 38)
			  && rect_is(c.actions[1], 116, by + 46, 200, 38)
			  && rect_is(c.actions[4], 324, by + 46, 200, 38)
			  && rect_is(c.actions[2], 116, by + 92, 200, 38)
			  && rect_is(c.actions[3], 324, by + 92, 200, 38),
			  "split Game menu: three rows\n");
		/* inside the pane's box rows, above its hint row (b + 178) */
		CHECK(c.actions[3].y + c.actions[3].h <= by - 42 + 172,
			  "split rows end above the hint row\n");
		frame(&f, INPUT_CAT_NUNCHUK);
		f.pressed[IB_GUI_DOWN] = true;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240);
		CHECK(s->pause.selected == 1, "Down: Achievements\n");
		f.pressed[IB_GUI_DOWN] = false;
		f.pressed[IB_GUI_RIGHT] = true;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240);
		CHECK(s->pause.selected == LOCAL_PAUSE_ROW_STATISTICS,
			  "Right: Statistics\n");
		
		f.pressed[IB_GUI_RIGHT] = false;
		f.pressed[IB_GUI_CLICK] = true;
		CHECK(local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240)
			  == LOCAL_PAUSE_NONE && s->pause.page == LOCAL_PAUSE_STATISTICS
			  && sb->open && sb->owner == owner, "split Statistics opens\n");
		word_count = 0;
		local_pause_render(&s->pause, owner, &f, 0, 0, 640, 240);
		CHECK(word("Statistics") && word("Times played") && word("1 of 4"),
			  "the pane shows the owner's Statistics\n");
		f.pressed[IB_GUI_CLICK] = false;
		f.pressed[IB_INVENTORY] = true;
		CHECK(local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240)
			  == LOCAL_PAUSE_NONE && s->pause.page == LOCAL_PAUSE_MENU
			  && s->pause.selected == LOCAL_PAUSE_ROW_STATISTICS && !sb->open,
			  "Back returns to the Statistics cell\n");
		f.pressed[IB_INVENTORY] = false;
		f.pressed[IB_GUI_CLICK] = true;
		local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240);
		f.pressed[IB_GUI_CLICK] = false;
		f.pressed[IB_HOME] = true;
		CHECK(local_pause_update(&s->pause, s, &f, 0, owner * 240, 640, 240)
			  == LOCAL_PAUSE_BACK && !s->pause.open && !sb->open,
			  "Home from Statistics resumes\n");
		/* the rig robots' walk (Down + Right held together until the exit
		 * row, split_recovery_script.c / vehicle_smoke_script.c) still
		 * reaches row 3, in a pane and in a full-height pane */
		for(int tall = 0; tall < 2; tall++) {
			int h = tall ? 480 : 240, presses = 0;
			local_pause_reset(&s->pause);
			assert(local_pause_open(&s->pause, owner == 0));
			frame(&f, INPUT_CAT_NUNCHUK);
			f.pressed[IB_GUI_DOWN] = f.pressed[IB_GUI_RIGHT] = true;
			while(s->pause.selected != 3 && presses < 6) {
				local_pause_update(&s->pause, s, &f, 0, 0, 640, h);
				presses++;
			}
			CHECK(s->pause.selected == 3 && presses <= 3,
				  "Down+Right reaches the exit row (h %d: %d presses)\n", h,
				  presses);
		}
		local_pause_reset(&s->pause);
	}
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
}

/* ---- native PC renders (the proof pictures) ------------------------------ */
static void capture_frame(const char* name, const struct statistics_board* b,
						  const struct input_player_frame* f, bool split) {
	int view_y = split && b->owner == 1 ? 240 : 0;
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(88, 120, 150);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	if(split) {
		gfx_texture(false);
		gutil_texquad_col(0, 239, 0, 0, 0, 0, 640, 2, 0, 0, 0, 255);
		gfx_texture(true);
	}
	gfx_scissor(true, 0, view_y, 640, split ? 240 : 480);
	screen_statistics_render_owned(b, f, 0, view_y, 640, split ? 240 : 480);
	gfx_scissor(false, 0, 0, 0, 0);
	uint8_t* rgba = malloc(640 * 480 * 4);
	size_t w, h;
	assert(rgba);
	gfx_copy_framebuffer(rgba, &w, &h);
	assert(w == 640 && h == 480);
	assert(lodepng_encode32_file(name, rgba, (unsigned)w, (unsigned)h) == 0);
	free(rgba);
	printf("wrote %s\n", name);
}
/* The picture's sample numbers, for the owner in ev_slot (client-owned general
 * statistics count from events, the rest from Packet 200). */
static void capture_samples(void) {
	client_event(GE_MOVED, GE_MOVE_WALK, 832000u);
	client_event(GE_MOVED, GE_MOVE_SWIM, 12400u);
	for(int i = 0; i < 1432; i++)
		client_event(GE_JUMPED, 0, 0);
	remote_stat(2020u, 168);
	remote_stat(2021u, 42);
	remote_stat(2022u, 2);
	remote_stat(2023u, 21);
	remote_stat(2025u, 4);
	static const struct {
		uint16_t id;
		int crafted, used, mined;
	} blocks_s[] = {{1, 64, 12, 1204}, {3, 0, 64, 182}, {17, 0, 12, 96},
					{12, 0, 6, 52},	   {4, 0, 96, 38},	{16, 0, 0, 31},
					{5, 256, 88, 14},  {58, 2, 2, 1},	{61, 3, 3, 1},
					{20, 32, 24, 0}};
	for(size_t i = 0; i < sizeof blocks_s / sizeof blocks_s[0]; i++) {
		if(blocks_s[i].crafted)
			remote_stat(CW_STAT_CRAFT_BASE + blocks_s[i].id,
						blocks_s[i].crafted);
		if(blocks_s[i].used)
			remote_stat(CW_STAT_USE_BASE + blocks_s[i].id, blocks_s[i].used);
		if(blocks_s[i].mined)
			remote_stat(CW_STAT_MINE_BASE + blocks_s[i].id, blocks_s[i].mined);
	}
	static const struct {
		uint16_t id;
		int depleted, crafted, used;
	} items_s[] = {{257, 1, 2, 1248}, {274, 4, 5, 312}, {270, 1, 1, 48},
				   {297, 0, 12, 8},	  {265, 0, 36, 0},	{346, 0, 1, 17}};
	for(size_t i = 0; i < sizeof items_s / sizeof items_s[0]; i++) {
		if(items_s[i].depleted)
			remote_stat(CW_STAT_BREAK_BASE + items_s[i].id,
						items_s[i].depleted);
		if(items_s[i].crafted)
			remote_stat(CW_STAT_CRAFT_BASE + items_s[i].id, items_s[i].crafted);
		if(items_s[i].used)
			remote_stat(CW_STAT_USE_BASE + items_s[i].id, items_s[i].used);
	}
}
static int captures(const char* pack, const char* out) {
	native_capture = true;
	printf("texture pack: %s\n", pack);
	gstate.config_user.root = json_value_init_object();
	assert(json_object_dotset_string(
			   json_value_get_object(gstate.config_user.root),
			   "paths.texturepack", pack)
		   == JSONSuccess);
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), 640, 480);
	glfwPollEvents();
	assert(tex_init());
	blocks_init();
	items_init();
	render_item_init();
	gfx_update_light(1.0F, 0.0F, 0.0F, light_lookup_overworld);
	char dir[256], file[1024];
	test_fixture_dir("test_statistics_capture_tmp", dir, sizeof dir);
	assert(test_mkdir(dir) == 0 && achievements_init(dir));
	assert(achievements_bind(0, 17, "capture", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	assert(achievements_bind(1, 18, "capture2", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);
	for(ev_slot = 0; ev_slot < 2; ev_slot++)
		capture_samples();
	ev_slot = 0;
	struct input_player_frame f
		= {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int i = 0; i < IB_COUNT; i++)
		f.glyphs[i] = -1;
	/* the shipped Wii binding's first gui_up key is the D-pad (config_wii.json
	 * "gui_up": [0, ...]): the D-pad cross, as the game draws it */
	f.glyphs[IB_GUI_UP] = input_glyph_key(INPUT_CAT_NUNCHUK, 0);
	f.glyphs[IB_GUI_DOWN] = input_glyph_key(INPUT_CAT_NUNCHUK, 1);
	f.glyphs[IB_GUI_CLICK] = input_glyph_key(INPUT_CAT_NUNCHUK, 4);
	f.glyphs[IB_INVENTORY] = input_glyph_key(INPUT_CAT_NUNCHUK, 6);
	f.glyphs[IB_GUI_PREVIOUS] = input_glyph_key(INPUT_CAT_NUNCHUK, 9);
	f.glyphs[IB_GUI_PAGE] = input_glyph_key(INPUT_CAT_NUNCHUK, 8);
	static const char* const tab_file[3] = {"general", "blocks", "items"};
	/* full screen (Player 1), then each player's own pane */
	for(int view = 0; view < 3; view++)
		for(int tab = 0; tab < 3; tab++) {
			struct statistics_board b = {0};
			screen_statistics_open(&b, view == 2 ? 1 : 0);
			b.tab = tab;
			if(tab != STATISTICS_GENERAL)
				screen_statistics_sort(&b, 2); /* the picture: most first */
			snprintf(file, sizeof file, "%s/statsui-%s-%s.png", out,
					 view == 0 ? "full" : view == 1 ? "split-p1" : "split-p2",
					 tab_file[tab]);
			capture_frame(file, &b, &f, view != 0);
		}
	struct statistics_board b = {0};
	screen_statistics_open(&b, 0);
	b.page[0] = 1;
	snprintf(file, sizeof file, "%s/statsui-full-general-page2.png", out);
	capture_frame(file, &b, &f, false);
	/* a player whose profile is not bound: the honest message */
	achievements_unbind(1, 18);
	struct statistics_board gone = {0};
	screen_statistics_open(&gone, 1);
	snprintf(file, sizeof file, "%s/statsui-split-p2-unavailable.png", out);
	capture_frame(file, &gone, &f, true);
	achievements_shutdown();
	test_fixture_dir_cleanup(dir);
	puts("PASS native PC renders of the Statistics screen");
	return 0;
}
#endif /* HAVE_STATISTICS */

int main(int argc, char** argv) {
#ifdef HAVE_STATISTICS
	if(argc == 4 && !strcmp(argv[1], "--capture"))
		return captures(argv[2], argv[3]);
#else
	(void)argc;
	(void)argv;
	fails++;
	puts("FAIL: source/game/gui/screen_statistics.h is absent: there is no "
		 "Statistics screen (formats, tabs, sort, pages, \"-\" cells and the "
		 "split page are not there to test)");
#endif
	pause_entry();
#ifdef HAVE_STATISTICS
	/* the item registry: which ids are items, and Beta's names */
	blocks_init();
	items_init();
	formats();
	layouts();
	model_and_screen();
#endif
	if(fails) {
		printf("FAILED test_statistics_screen: %d check(s)\n", fails);
		return 1;
	}
	puts("PASS Statistics screen: Beta formats, three tabs, row filter, \"-\" "
		 "cells, Beta sort cycle and order, pages 9/6 and 4/3, both layouts, "
		 "hint rows, pointer, both Pause entries, read-only");
	return 0;
}
