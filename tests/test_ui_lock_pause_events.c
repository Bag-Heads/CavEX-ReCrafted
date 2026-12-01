/*
	This file is part of CaveWii_v2 (a CavEX/fCavEX derivative).

	CaveWii_v2 is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CaveWii_v2 is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CaveWii_v2.  If not, see <http://www.gnu.org/licenses/>.
*/

/* UI card 10 -- Pause, controller changes and save dialogs. The production
 * screen_pause.c / local_pause.c / screen_stats_save.c / screen.c /
 * local_menu_host.c run; only the gfx / input / audio / clock / achievements
 * store edge is doubled (target_link_options --wrap).
 *
 * Sections (each prints its own line; UI10_ONLY=<letter> runs one):
 *   B  badge: no pulse on open, exactly one pulse per controller-family
 *      change, none for a lost-and-back same family, hints change on the
 *      same frame; solo and split
 *   G  the locked Pause picture: rows drawn == rows hit, ONE highlight,
 *      nothing on the hearts / hotbar rows, the owner's hearts and hotbar
 *      drawn in a split pane; full screen and both panes, 640 and 854
 *   L  leaving: the exit card opens on the safe answer, Close never
 *      confirms, the card is drawn where it is hit and above the HUD
 *   R  controller card: names the player, waits for neutral input and a
 *      fresh press, Resume drawn == hit, split HUD hidden (11-20)
 *   S  achievements save per owner: pending / failed / retried, ONE save
 *      request per Retry, never per frame; card drawn == hit, HUD kept
 *   W  a world-save failure keeps its own words and its own exits; the
 *      unsavable-chunks box keeps the world and the owner's HUD behind it
 *   P  round 2: the pointer rule on the two destructive answers ("Quit
 *      without saving", "Save and quit") -- pointer on screen: only after
 *      the pointer has rested on the answer a full frame and a fresh Select;
 *      Select over blank space does nothing; pointer off: D-pad + Select
 *   N  round 2: controller notices -- the compact Pause shows one in its
 *      18 px slot; connected / reconnected are the locked light-card toast
 *   H  round 3: gutil_settled_activate (gui_util.h), the shared
 *      settled-pointer helper -- the six cases of the pointer checklist
 *   C  round 3: the pointer checklist AT THE CALL SITES -- the solo Pause,
 *      the split Pause (both owners), the exit card, the achievements save
 *      card, the quit-unsavable box and Resume (split pane + solo modal) */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/game_state.h"
#include "game/achievements/achievements.h"
#include "game/gui/hud_survival_row.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/local_pause.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "game/gui/screen_stats_save.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h" /* section I: the Isabella II fixture sheet */
#include "network/server_interface.h"
#include "platform/controller_events.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_inventory.h"
#include "platform/input_owner.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"
#include "platform/time.h"

/* Test hooks the client pools compile (CAVEWII_CLIENT_INTERFACE_TEST). */
void screen_pause_test_composition(struct menu_composition* c, int width, int height);
int screen_confirm_test_lines(const char* text[3], int y[3], const char** yes_label,
							  const char** no_label, int* safe_answer);
bool screen_confirm_test_typed(void);
int screen_confirm_test_highlight(void);

#ifndef UI10_R2_API
#define UI10_R2_API 1
#endif
static bool hud_hook_published;
/* 0 = only the round-2 checks that compile on round 1's head (the RED run,
 * merge/UI10-r2-red-test.log); 1 adds the checks of the new API. */
static int failures;
static const char* section = "?";
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			if(failures < 80) { \
				printf("  FAIL [%s] %s:%d: ", section, __FILE__, __LINE__); \
				printf(__VA_ARGS__); \
				printf("\n"); \
			} \
			failures++; \
		} \
	} while(0)

/* ---- recorded draw ------------------------------------------------------ */
struct row_draw { struct gutil_button_bounds r; char label[40]; bool enabled, focused; int seq; };
struct card_draw { struct gutil_button_bounds r; int seq; };
struct hud_draw { const struct client_session* owner; int w, h, x, y, seq; };
struct plain_quad { int x, y, w, h, a, seq; };
static struct row_draw rows[16];
static struct card_draw cards[8];
static struct hud_draw huds[8];
static struct plain_quad plain[64];
static char texts[192][96];
static char strips[4][64];
static int nrows, ncards, nhuds, nplain, ntexts, nstrips, npictures, seq;
static int nsilhouettes; /* DESIGN-GAPS-2: 1:1 silhouette quads of the picture sheet */
static int last_picture_x, last_picture_y, last_picture_w, last_picture_h; /* the badge picture */
static struct gutil_hint_row last_hints;
static int hint_rows;
static bool tex_on = true;
static struct input_player_frame frames[2];
static int frame_w = 640, frame_h = 480;
static bool pressed_now[IB_COUNT];
static bool held_now[IB_COUNT]; /* round 3: input_held */
static bool solo_frame_on;      /* round 3: input_player_frame(0) = frames[0] */
static unsigned unloads;
static bool unload_accept;
static bool ptr_on;
static float ptr_x, ptr_y;
static unsigned clock_ms, rpcs;
static ptime_t clock_base;

static int nframes; /* wave 2b: framed pictures drawn (defined below) */
static void clear_draw(void) {
	nrows = ncards = nhuds = nplain = ntexts = nstrips = npictures = seq = hint_rows = 0;
	nsilhouettes = 0;
	/* the suite loads no art: give the picture sheet a body so the kit
	 * draws its silhouette quads (they are recorded, never sampled) */
	static uint8_t sheet_body[4];
	if(!texture_controller_pictures.data) texture_controller_pictures.data = sheet_body;
	memset(&last_hints, 0, sizeof last_hints);
	nframes = 0;
}
static bool text_drawn(const char* s) {
	for(int k = 0; k < ntexts; k++)
		if(!strcmp(texts[k], s)) return true;
	return false;
}
static bool text_has(const char* part) {
	for(int k = 0; k < ntexts; k++)
		if(strstr(texts[k], part)) return true;
	return false;
}
/* each recorded text's colour and shadow flag (gutil_text: white, shadow) */
static uint8_t text_rgb[192][3];
static bool text_plain[192]; /* drawn without a shadow: ink on a face */
/* wave 2b: where and how large each recorded text was drawn (-1: not given) */
static int text_at[192][3];
static int note_x = -1, note_y = -1, note_size = -1;
/* wave 2b: the lost card's framed picture boxes (gutil_picture_frame) */
static struct gutil_button_bounds frames_drawn[4];
static int frame_pictures[4];
static int nframes;
static const int* text_place(const char* s);
void __wrap_gutil_picture_frame(const struct gutil_button_bounds* frame, int picture);
void __wrap_gutil_picture_frame(const struct gutil_button_bounds* frame, int picture) {
	if(nframes < 4) { frames_drawn[nframes] = *frame; frame_pictures[nframes++] = picture; }
}
static void note_text(const char* s) {
	if(ntexts < 192) {
		text_at[ntexts][0] = note_x, text_at[ntexts][1] = note_y, text_at[ntexts][2] = note_size;
		note_x = note_y = note_size = -1;
		text_rgb[ntexts][0] = text_rgb[ntexts][1] = text_rgb[ntexts][2] = 0xFF;
		text_plain[ntexts] = false;
		snprintf(texts[ntexts++], 96, "%s", s);
	}
}

/* DESIGN-GAPS-2: the controller SILHOUETTE is one 1:1 textured quad of the
 * picture sheet (gutil_controller_silhouette); it is counted here as the
 * badge's picture, with its rectangle. */
static const struct tex_gfx* bound_tex;
void __wrap_gfx_bind_texture(struct tex_gfx* t) { bound_tex = t; }
void __wrap_gfx_texture(bool enabled) { tex_on = enabled; }
void __wrap_gfx_blending(enum gfx_blend mode) { (void)mode; }
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
int __wrap_gfx_width(void) { return frame_w; }
int __wrap_gfx_height(void) { return frame_h; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c, const uint16_t* uv) {
	(void)uv;
	if(n != 4) return;
	int minx = v[0], maxx = v[0], miny = v[1], maxy = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < minx) minx = v[3 * k];
		if(v[3 * k] > maxx) maxx = v[3 * k];
		if(v[3 * k + 1] < miny) miny = v[3 * k + 1];
		if(v[3 * k + 1] > maxy) maxy = v[3 * k + 1];
	}
	if(tex_on && bound_tex == &texture_controller_pictures) {
		nsilhouettes++;
		last_picture_x = minx; last_picture_y = miny;
		last_picture_w = maxx - minx; last_picture_h = maxy - miny;
		return;
	}
	if(tex_on || nplain >= 64) return;
	plain[nplain++] = (struct plain_quad) {minx, miny, maxx - minx, maxy - miny, c[3], seq++};
}
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* out) {
	*out = frames[player < 2 ? player : 0];
}
void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) { (void)e; (void)now; }
void __wrap_input_pointer_enable(bool on) { (void)on; }
bool __wrap_input_pressed(enum input_button b) { return b < IB_COUNT && pressed_now[b]; }
bool __wrap_input_held(enum input_button b) { return b < IB_COUNT && (held_now[b] || pressed_now[b]); }
const struct input_player_frame* __real_input_player_frame(unsigned player);
const struct input_player_frame* __wrap_input_player_frame(unsigned player) {
	if(solo_frame_on && player == 0) return &frames[0];
	return __real_input_player_frame(player);
}
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	if(!ptr_on) return false;
	*x = ptr_x; *y = ptr_y; *angle = 0.0F;
	return true;
}
ptime_t __real_time_get(void);
ptime_t __wrap_time_get(void) { return time_add_ms(clock_base, clock_ms); }
bool __wrap_svin_rpc_send(struct server_rpc* call) {
	rpcs++;
	if(call && call->type == SRPC_UNLOAD_WORLD) {
		unloads++;
		unload_accept = call->payload.unload_world.accept_unsaved;
	}
	return true;
}

void __wrap_gutil_text(int x, int y, const char* s, int scale, bool shadow) {
	(void)shadow; note_x = x, note_y = y, note_size = scale; note_text(s);
}
/* DESIGN-BUILD 11-22: an r20 title strip is a well with its title drawn as
 * text inside it (r20_strip): a strip that came without a title takes the
 * first text drawn inside its rectangle. */
static struct gutil_button_bounds strip_rect;
static int strip_open = -1;
void __wrap_gutil_text_rgb(int x, int y, const char* s, int scale, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	note_x = x, note_y = y, note_size = scale;
	note_text(s);
	if(ntexts > 0 && ntexts <= 192 && !strcmp(texts[ntexts - 1], s)) {
		text_rgb[ntexts - 1][0] = r, text_rgb[ntexts - 1][1] = g, text_rgb[ntexts - 1][2] = b;
		text_plain[ntexts - 1] = !shadow;
	}
	if(strip_open >= 0 && x >= strip_rect.x && y >= strip_rect.y
	   && y + scale <= strip_rect.y + strip_rect.height) {
		snprintf(strips[strip_open], 64, "%s", s);
		strip_open = -1;
	}
}
void __wrap_gutil_menu_row_draw(const struct gutil_button_bounds* r, const char* label,
								bool enabled, bool focused) {
	CHECK(r->width % 4 == 0 && r->width <= 400, "row %s width %d", label, r->width);
	if(nrows < 16) {
		rows[nrows] = (struct row_draw) {*r, "", enabled, focused, seq++};
		snprintf(rows[nrows++].label, 40, "%s", label);
	}
}
void __wrap_gutil_light_card(const struct gutil_button_bounds* r) {
	if(ncards < 8) cards[ncards++] = (struct card_draw) {*r, seq++};
}
void __wrap_gutil_title_strip(const struct gutil_button_bounds* r, const char* title) {
	if(nstrips >= 4) return;
	if(title) {
		snprintf(strips[nstrips++], 64, "%s", title);
		return;
	}
	strips[nstrips][0] = 0;
	strip_rect = *r;
	strip_open = nstrips++;
}
void __wrap_gutil_controller_picture(int x, int y, int w, int h, int picture) {
	(void)picture; npictures++;
	last_picture_x = x; last_picture_y = y; last_picture_w = w; last_picture_h = h;
}
void __wrap_gutil_hint_row_draw(const struct gutil_hint_row* row) { last_hints = *row; hint_rows++; }
/* This records the menu HUD REQUEST (owner, pane, order under the dim and the
 * card). SPLITMENU-HUD (maintainer 2026-11-20 late): in a split pane the real
 * hud_menu_draw_hotbar draws nothing for these display-only bars, so a
 * "drawn" pin at h 240 below means "requested"; the pixels (no hearts, no
 * hotbar in the split pane, full screen kept) are proven with the real draw
 * in test_ui_lock_hud_hints section N. */
void __wrap_hud_menu_draw_hotbar(const struct client_session* owner, int w, int h,
								 const struct hud_menu_hotbar* bar) {
	if(nhuds < 8)
		huds[nhuds++] = (struct hud_draw) {owner, w, h, bar ? bar->x : 0, bar ? bar->y : 0, seq++};
	CHECK(!bar || bar->focus == HUD_MENU_FOCUS_HELD, "pause HUD is not the gameplay look");
}
void __wrap_hud_menu_draw_owned(const struct client_session* owner, int w, int h) {
	__wrap_hud_menu_draw_hotbar(owner, w, h, NULL);
}

/* The shared screen code reaches the menu HUD through screen_ingame.menu_hud
 * (round 2); main() points it at this recorder. */
static void menu_hud_recorder(const struct client_session* owner, int w, int h) {
	__wrap_hud_menu_draw_hotbar(owner, w, h, NULL);
}
/* A light card painted INSIDE gui_util.c (not through the wrapped symbol).
 * SPLITINV-MATCH 2026-11-23: a card of GUTIL_CARD_FRAME_MIN (24 px) or more
 * is Beta's container frame -- its outline is a notched silhouette, whose
 * BODY is the one opaque plain quad spanning the card's width on rows
 * y + 6 .. y + h - 7, right after the 2 px row {x, y + 4, w - 2, 2}; a
 * smaller card (the 16..22 px one-line notices) is still one quad at its
 * bounds. card_bounds() gives the card a plain quad belongs to. */
static bool card_bounds(int k, struct plain_quad* out) {
	if(k < 0 || k >= nplain || plain[k].a != 255)
		return false;
	*out = plain[k];
	if(k >= 1 && plain[k - 1].a == 255 && plain[k - 1].x == plain[k].x
	   && plain[k - 1].y == plain[k].y - 2 && plain[k - 1].w == plain[k].w - 2
	   && plain[k - 1].h == 2) {
		out->y -= GUTIL_CARD_FRAME_BODY;
		out->h += 2 * GUTIL_CARD_FRAME_BODY;
		return out->w >= GUTIL_CARD_FRAME_MIN && out->h >= GUTIL_CARD_FRAME_MIN;
	}
	return plain[k].w < GUTIL_CARD_FRAME_MIN || plain[k].h < GUTIL_CARD_FRAME_MIN;
}
/* the first card drawn: its bounds (zero when there is none) */
static struct plain_quad first_card(void) {
	struct plain_quad c = {0};
	for(int k = 0; k < nplain; k++)
		if(plain[k].w >= 40 && card_bounds(k, &c) && c.h >= 16)
			return c;
	return (struct plain_quad) {0};
}
/* First card inside the region. */
static const struct plain_quad* card_quad_in(int x0, int y0, int x1, int y1) {
	static struct plain_quad found;
	for(int k = 0; k < nplain; k++)
		if(plain[k].w >= 40 && card_bounds(k, &found) && found.h >= 16 && found.x >= x0
		   && found.y >= y0 && found.x + found.w <= x1 && found.y + found.h <= y1)
			return &found;
	return NULL;
}

/* the wrapped inventory behind the split recovery gate */
static struct input_inventory devices;
static struct input_device p2_device = {INPUT_DEVICE_WPAD, 1};
static bool p2_bound;
bool __wrap_input_player_device(unsigned player, struct input_device* out) {
	if(player != 1 || !out || !p2_bound) return false;
	*out = p2_device;
	return true;
}
const struct input_inventory* __wrap_input_devices(void) { return &devices; }

/* the achievements store edge */
static bool durable[2], failed[2], busy[2];
static uint32_t serial[2];
static unsigned requests[2], acks[2];
void __wrap_achievements_request_save(uint8_t slot) { requests[slot]++; }
bool __wrap_achievements_save_durable(uint8_t slot) { return durable[slot]; }
uint32_t __wrap_achievements_save_serial(uint8_t slot) { return serial[slot]; }
bool __wrap_achievements_save_busy(uint8_t slot) { return busy[slot]; }
bool __wrap_achievements_slot_save_failed(uint8_t slot) { return failed[slot]; }
void __wrap_achievements_acknowledge_save_error(uint8_t slot) { acks[slot]++; }
bool __wrap_achievements_debug_status(uint8_t slot, struct ach_status* out) {
	(void)slot; (void)out;
	return false;
}

/* ---- helpers ------------------------------------------------------------ */
static struct input_player_frame pad(enum input_category cat) {
	struct input_player_frame f = {.connected = true, .category = cat};
	for(int b = 0; b < IB_COUNT; b++) f.glyphs[b] = 20 + b;
	/* the Select glyph differs by family, as on the real pads */
	f.glyphs[IB_GUI_CLICK] = cat == INPUT_CAT_CLASSIC_CONTROLLER ? 10
		: cat == INPUT_CAT_GAMECUBE ? 32 : 0;
	return f;
}
static int hearts_y(int h) { return screen_ingame_hotbar_top(h, GFX_GUI_SCALE) - 10 * GFX_GUI_SCALE; }
static bool rect_eq(struct gutil_button_bounds a, struct menu_rect b) {
	return a.x == b.x && a.y == b.y && a.width == b.w && a.height == b.h;
}
static int glow_quads(struct menu_rect badge) {
	int n = 0;
	for(int k = 0; k < nplain; k++)
		if(plain[k].x == badge.x && plain[k].y == badge.y && plain[k].w == badge.w
		   && plain[k].h == badge.h && plain[k].a > 0)
			n++;
	return n;
}
static int select_glyph(void) {
	for(int k = 0; k < last_hints.count; k++)
		if(!strcmp(last_hints.cells[k].label, "Select")) return last_hints.cells[k].glyph[0];
	return -99;
}
static void open_solo(void) {
	memset(pressed_now, 0, sizeof pressed_now);
	memset(held_now, 0, sizeof held_now);
	ptr_on = false;
	gstate.players[0].current_screen = &screen_pause;
	screen_pause.reset(&screen_pause, frame_w, frame_h);
}
/* The solo screen's own painter, whether or not screen_set has wrapped it. */
static void render_solo(void) {
	clear_draw();
	void (*paint)(struct screen*, int, int) = screen_pause.render2D_content
		? screen_pause.render2D_content : screen_pause.render2D;
	paint(&screen_pause, frame_w, frame_h);
}

/* ---- B ------------------------------------------------------------------ */
static void section_badge(void) {
	section = "B";
	/* the pure machine */
	struct pause_badge b = {0};
	ptime_t t0 = time_get();
	CHECK(!pause_badge_observe(&b, INPUT_CAT_NUNCHUK, t0) && b.pulses == 0, "pulse on open");
	CHECK(pause_badge_glow(&b, t0) == 0, "glow on open");
	CHECK(!pause_badge_observe(&b, INPUT_CAT_NUNCHUK, t0), "pulse without a change");
	CHECK(!pause_badge_observe(&b, -1, t0) && !pause_badge_observe(&b, INPUT_CAT_NUNCHUK, t0)
		  && b.pulses == 0, "lost and back on the same family pulsed");
	CHECK(pause_badge_observe(&b, INPUT_CAT_CLASSIC_CONTROLLER, t0) && b.pulses == 1, "no pulse on a change");
	CHECK(pause_badge_glow(&b, time_add_ms(t0, 150)) == PAUSE_BADGE_GLOW_MAX / 2, "rise");
	CHECK(pause_badge_glow(&b, time_add_ms(t0, 300)) == PAUSE_BADGE_GLOW_MAX, "peak");
	CHECK(pause_badge_glow(&b, time_add_ms(t0, 450)) == PAUSE_BADGE_GLOW_MAX / 2, "fall");
	CHECK(pause_badge_glow(&b, time_add_ms(t0, 600)) == 0
		  && pause_badge_glow(&b, time_add_ms(t0, 60000)) == 0, "the pulse repeats");
	CHECK(!pause_badge_observe(&b, INPUT_CAT_CLASSIC_CONTROLLER, time_add_ms(t0, 700))
		  && b.pulses == 1, "second pulse for one change");
	CHECK(pause_badge_observe(&b, INPUT_CAT_GAMECUBE, time_add_ms(t0, 900)) && b.pulses == 2, "next change");
	struct input_player_frame none = {0}, kb = {.connected = true, .category = INPUT_CAT_NONE};
	CHECK(pause_badge_category(&none) == -1 && pause_badge_category(&kb) == -1
		  && pause_badge_category(NULL) == -1, "an absent pad is a family");

	/* solo Pause: open is still, one pulse per change, hints follow at once */
	frame_w = 640; frame_h = 480;
	struct menu_rect badge = pause_lock_badge(0, 0, 640, 480);
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	clock_ms = 1000;
	open_solo();
	for(int k = 0; k < 5; k++) {
		clock_ms += 100;
		render_solo();
		CHECK(screen_pause_badge_pulses() == 0 && glow_quads(badge) == 0, "open frame %d pulsed", k);
	}
	CHECK(ncards == 1 && rect_eq(cards[0].r, badge) && nsilhouettes == 2 /* outline + relief dots */ && npictures == 0,
		  "badge not drawn (%d cards, %d silhouettes, %d colour pictures)", ncards, nsilhouettes, npictures);
	/* DESIGN-GAPS-2 (r10-pause-wii-hb.png, render_astra.py controller()): the
	 * solo badge is the picture's box, 64 x 40 at (606 - 64, 25), and carries
	 * the SILHOUETTE at its own size (Remote + Nunchuk 30 x 33) in its
	 * middle -- never the scaled colour picture. It was 62 x 38 at (546,26)
	 * with the colour picture scaled to 32 rows. */
	CHECK(badge.x == 542 && badge.y == 25 && badge.w == 64 && badge.h == 40,
		  "solo badge box %d,%d %dx%d (want 542,25 64x40)", badge.x, badge.y, badge.w, badge.h);
	/* maintainer call 6 (2026-11-23): the art is slightly smaller (25 x 28,
	 * was 30 x 33) and sits fully inside the badge's 6 px edge bands */
	CHECK(last_picture_w == 25 && last_picture_h == 28 && last_picture_x == badge.x + 32 - 12
		  && last_picture_y == badge.y + 6 && last_picture_y + last_picture_h <= badge.y + badge.h - 6,
		  "solo badge: the silhouette is %dx%d at %d,%d (want 25x28 at %d,%d)", last_picture_w,
		  last_picture_h, last_picture_x, last_picture_y, badge.x + 20, badge.y + 6);
	{
		/* a pane's tagged badge (r20 pause-split: 96 x 40 at 510,b): the art
		 * centred on the column 32 px inside the right edge; untagged: middle */
		struct menu_rect pane = {510, 252, 96, 40};
		struct menu_rect art = pause_lock_badge_art(pane, CONTROLLER_PICTURE_NUNCHUK, true);
		CHECK(art.x == 510 + 96 - 32 - 12 && art.y == 252 + 6 && art.w == 25 && art.h == 28,
			  "split badge art %d,%d %dx%d (want 562,258 25x28)", art.x, art.y, art.w, art.h);
		art = pause_lock_badge_art(pane, CONTROLLER_PICTURE_CLASSIC, true);
		CHECK(art.x == 510 + 96 - 32 - 18 && art.y == 252 + 11 && art.w == 37 && art.h == 18,
			  "split badge art, Classic: %d,%d %dx%d", art.x, art.y, art.w, art.h);
		{
			/* call 6: every family's art keeps the pane badge's 6 px bands
			 * clear, and the "P1" / "P2" tag (16 px wide letters from +8) */
			static const int fams[4] = {CONTROLLER_PICTURE_REMOTE, CONTROLLER_PICTURE_NUNCHUK,
				CONTROLLER_PICTURE_CLASSIC, CONTROLLER_PICTURE_GAMECUBE};
			struct menu_rect solo = pause_lock_badge(0, 0, 640, 480);
			for(int k = 0; k < 4; k++)
				for(int tagged = 0; tagged < 2; tagged++) {
					struct menu_rect box = tagged ? pane : solo;
					art = pause_lock_badge_art(box, fams[k], tagged);
					CHECK(art.w > 0 && art.x >= box.x + 6 && art.x + art.w <= box.x + box.w - 6
						  && art.y >= box.y + 6 && art.y + art.h <= box.y + box.h - 6
						  && (!tagged || art.x >= box.x + 8 + 30),
						  "family %d tagged %d: the art %d,%d %dx%d leaves the badge's bands", k, tagged, art.x,
						  art.y, art.w, art.h);
				}
		}
		art = pause_lock_badge_art(pane, CONTROLLER_PICTURE_NONE, true);
		CHECK(art.w == 0, "a badge with no controller draws art");
	}
	CHECK(select_glyph() == 0, "Nunchuk Select glyph %d", select_glyph());
	frames[0] = pad(INPUT_CAT_CLASSIC_CONTROLLER);
	render_solo(); /* the change frame: pulse starts, hints already changed */
	CHECK(screen_pause_badge_pulses() == 1, "family change: %u pulses", screen_pause_badge_pulses());
	CHECK(select_glyph() == 10, "hints did not change on the change frame (%d)", select_glyph());
	clock_ms += 150; render_solo();
	CHECK(glow_quads(badge) == 1 && screen_pause_badge_glow(time_get()) == PAUSE_BADGE_GLOW_MAX / 2,
		  "no tint mid-pulse (%d)", glow_quads(badge));
	int tint_seq = -1;
	for(int k = 0; k < nplain; k++)
		if(plain[k].x == badge.x && plain[k].w == badge.w && plain[k].y == badge.y) tint_seq = plain[k].seq;
	CHECK(tint_seq > cards[0].seq, "the tint is under the badge");
	clock_ms += 500; render_solo();
	CHECK(glow_quads(badge) == 0 && screen_pause_badge_pulses() == 1, "the pulse did not end");
	for(int k = 0; k < 20; k++) { clock_ms += 100; render_solo(); }
	CHECK(screen_pause_badge_pulses() == 1 && glow_quads(badge) == 0, "pulsed again without a change");
	frames[0].connected = false; render_solo();
	frames[0] = pad(INPUT_CAT_CLASSIC_CONTROLLER); render_solo();
	CHECK(screen_pause_badge_pulses() == 1, "lost + same family back pulsed");
	open_solo(); render_solo();
	CHECK(screen_pause_badge_pulses() == 0 && glow_quads(badge) == 0, "re-open pulsed");

	/* owner-local Pause, bottom pane */
	struct client_session* s = &gstate.players[1];
	local_pause_reset(&s->pause);
	CHECK(local_pause_open(&s->pause, false), "open");
	struct input_player_frame f = pad(INPUT_CAT_GAMECUBE);
	struct menu_rect sb = pause_lock_badge_pane(0, 0, 640, 240, MENU_PANE_BOTTOM);
	for(int k = 0; k < 4; k++) {
		clock_ms += 100;
		local_pause_update(&s->pause, s, &f, 0, 240, 640, 240);
		clear_draw(); local_pause_render(&s->pause, 1, &f, 0, 0, 640, 240);
		CHECK(s->pause.badge.pulses == 0 && glow_quads(sb) == 0, "split open frame %d pulsed", k);
	}
	CHECK(text_drawn("P2") && ncards == 1 && rect_eq(cards[0].r, sb), "split badge");
	f = pad(INPUT_CAT_NUNCHUK);
	local_pause_update(&s->pause, s, &f, 0, 240, 640, 240);
	CHECK(s->pause.badge.pulses == 1, "split change: %u pulses", s->pause.badge.pulses);
	clock_ms += 300; clear_draw(); local_pause_render(&s->pause, 1, &f, 0, 0, 640, 240);
	CHECK(glow_quads(sb) == 1 && select_glyph() == 0, "split tint/hints");
	for(int k = 0; k < 10; k++) { clock_ms += 100; local_pause_update(&s->pause, s, &f, 0, 240, 640, 240); }
	clear_draw(); local_pause_render(&s->pause, 1, &f, 0, 0, 640, 240);
	CHECK(s->pause.badge.pulses == 1 && glow_quads(sb) == 0, "split pulse repeated");
	local_pause_reset(&s->pause);
	printf("%s B badge: still on open, one pulse per family change, hints on the same frame\n",
		   failures ? "FAIL" : "PASS");
}

/* ---- G ------------------------------------------------------------------ */
static void check_menu_pane(unsigned player, int w) {
	struct client_session* s = &gstate.players[player];
	local_pause_reset(&s->pause);
	CHECK(local_pause_open(&s->pause, player == 0), "open");
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	int oy = (int)player * 240;
	local_pause_update(&s->pause, s, &f, 0, oy, w, 240);
	clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, w, 240);
	enum menu_pane pane = player ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
	int base = player ? 12 : 24;
	/* STATS-SCREEN: five actions; the last (4) is Statistics */
	struct menu_composition c; local_pause_compose_pane(&c, 0, 0, w, 240, 0, LOCAL_PAUSE_MENU_ROWS, pane);
	CHECK(nrows == 5 && !strcmp(rows[4].label, "Statistics"), "P%u w%d: %d rows", player + 1, w, nrows);
	int focused = 0;
	for(int k = 0; k < nrows && k < 5; k++) {
		CHECK(rect_eq(rows[k].r, c.actions[k]), "P%u row %d drawn off its hit rectangle", player + 1, k);
		/* r20 (and SPLITMENU-HUD, 11-20 late: a split menu hides the hearts
		 * and the hotbar): the rows use the pane's box rows b .. b+171. */
		CHECK(rows[k].r.y >= base && rows[k].r.y + rows[k].r.height <= base + 172,
			  "P%u row %d outside the pane's box rows", player + 1, k);
		focused += rows[k].focused;
	}
	CHECK(focused == 1 && rows[0].focused, "P%u: %d highlights", player + 1, focused);
	/* UI card 06 (integrated after card 10): the guest's Options cell is a real
	 * cell (the player's own options page), drawn enabled in both panes. */
	CHECK(rows[2].enabled, "P%u Options cell not enabled", player + 1);
	CHECK(!strcmp(rows[3].label, player ? "Leave game" : "Save and quit"), "exit label %s", rows[3].label);
	CHECK(nhuds == 1 && huds[0].owner == s && huds[0].w == w && huds[0].h == 240
		  && huds[0].x == 0 && huds[0].y == 0, "P%u hearts/hotbar not drawn for the pane's player", player + 1);
	CHECK(nplain > 0 && plain[0].w == w && plain[0].h == 240 && huds[0].seq > plain[0].seq,
		  "the HUD is under the dim");
	/* r20 + kit (hint style B): the row ends on the pane's safe bottom -- 12
	 * rows above the seam in the top pane, 24 above the screen edge in the
	 * bottom one -- so its glyph rows are b+178..b+201. */
	struct menu_rect pane_safe = menu_safe_local(pane, w, 240);
	CHECK(hint_rows == 1 && last_hints.count == 3 && last_hints.count <= GUTIL_HINT_CAP_SPLIT
		  && last_hints.strip.y + last_hints.strip.height == pane_safe.y + pane_safe.h
		  && last_hints.strip.y >= base + 172,
		  "hint row (%d cells) strip %d..%d", last_hints.count, last_hints.strip.y,
		  last_hints.strip.y + last_hints.strip.height);
	CHECK(text_drawn("Game menu") && !text_has("World continues"), "title / no status line (r20)");
	/* a pane whose player has no controller frame draws no hint row */
	clear_draw(); local_pause_render(&s->pause, player, NULL, 0, 0, w, 240);
	CHECK(hint_rows == 0 && nrows == 5 && nhuds == 1, "no-frame pane: %d hint rows", hint_rows);
	clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, w, 240);
		/* the pointer hits what is drawn */
	for(int k = 0; k < 5; k++) {
		f.pointer_valid = true;
		f.pointer_x = rows[k].r.x + rows[k].r.width / 2.0F;
		f.pointer_y = oy + rows[k].r.y + rows[k].r.height / 2.0F;
		local_pause_update(&s->pause, s, &f, 0, oy, w, 240);
		f.pointer_x += 2;
		local_pause_update(&s->pause, s, &f, 0, oy, w, 240);
		CHECK(s->pause.pointer_target == k, "P%u pointer on drawn row %d hit %d", player + 1, k, s->pause.pointer_target);
	}
	local_pause_reset(&s->pause);
}
static void section_geometry(void) {
	section = "G";
	int before = failures;
	CHECK(hearts_y(480) == 363 && hearts_y(240) == 131, "HUD anchors moved (%d, %d)", hearts_y(480), hearts_y(240));
	for(unsigned p = 0; p < 2; p++)
		for(int w = 640; w <= 854; w += 214) check_menu_pane(p, w);
	/* solo, full screen */
	frame_w = 640; frame_h = 480;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	open_solo(); render_solo();
	struct menu_composition c; screen_pause_test_composition(&c, 640, 480);
		/* STATS-SCREEN: six actions; the last (5) is Statistics, right of Achievements */
	CHECK(nrows == 6 && c.action_count == 6, "solo: %d rows", nrows);
	static const char* labels[6] = {"Back to game", "Achievements", "Options...", "Texture packs...", "Save and quit",
		"Statistics"};
	int focused = 0;
	for(int k = 0; k < nrows && k < 6; k++) {
		CHECK(rect_eq(rows[k].r, c.actions[k]) && !strcmp(rows[k].label, labels[k]), "solo row %d", k);
		CHECK(rows[k].r.y + rows[k].r.height <= hearts_y(480) && rows[k].r.x >= 32
			  && rows[k].r.x + rows[k].r.width <= 608, "solo row %d out of place", k);
		focused += rows[k].focused;
	}
	CHECK(focused == 1 && rows[0].focused, "solo: %d highlights", focused);
		CHECK(rows[1].r.y - rows[0].r.y == 46 && rows[0].r.height == 38 && rows[0].r.width == 308
		  && rows[0].r.y == 115 && rows[1].r.width == 152 && rows[5].r.width == 152
		  && rows[5].r.y == rows[1].r.y && rows[5].r.x == rows[1].r.x + 156, "measured spacing");
	CHECK(hint_rows == 1 && last_hints.count == 3 && !strcmp(last_hints.cells[2].label, "Close")
		  && last_hints.cells[0].legend && last_hints.strip.y + last_hints.strip.height <= 456,
		  "solo hint row");
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_BACK, "opening focus");
		static const int focus_of[6] = {SCREEN_PAUSE_FOCUS_BACK, SCREEN_PAUSE_FOCUS_ACHIEVEMENTS,
		SCREEN_PAUSE_FOCUS_OPTIONS, SCREEN_PAUSE_FOCUS_TEXPACKS, SCREEN_PAUSE_FOCUS_EXIT,
		SCREEN_PAUSE_FOCUS_STATISTICS};
	for(int k = 0; k < 6; k++) {
		ptr_on = true;
		ptr_x = rows[k].r.x + rows[k].r.width / 2.0F; ptr_y = rows[k].r.y + rows[k].r.height / 2.0F;
		screen_pause.update(&screen_pause, 0.016F);
		ptr_x += 2; screen_pause.update(&screen_pause, 0.016F);
		CHECK(screen_pause_focused_action() == focus_of[k], "solo pointer on drawn row %d", k);
	}
	/* D-pad order unchanged (autopilot: Back -> Achievements -> Options) */
	open_solo();
	pressed_now[IB_GUI_DOWN] = true;
	screen_pause.update(&screen_pause, 0.016F);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_ACHIEVEMENTS, "DOWN 1");
	screen_pause.update(&screen_pause, 0.016F);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_OPTIONS, "DOWN 2");
	pressed_now[IB_GUI_DOWN] = false;
	float px, py, pa;
	ptr_on = true; ptr_x = 100; ptr_y = 400; screen_pause.update(&screen_pause, 0.016F);
	CHECK(screen_pause_pointer(&px, &py, &pa) && px == 100 && py == 400, "pointer hand-off");
	ptr_on = false; screen_pause.update(&screen_pause, 0.016F);
	CHECK(!screen_pause_pointer(&px, &py, &pa), "pointer hand-off off");
	printf("%s G locked Pause: rows drawn == hit, one highlight, HUD rows free, both panes + solo\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- L ------------------------------------------------------------------ */
static enum local_pause_result tap(struct client_session* s, int button, int oy, int h) {
	struct input_player_frame f = pad(INPUT_CAT_GAMECUBE);
	if(button >= 0) f.pressed[button] = true;
	return local_pause_update(&s->pause, s, &f, 0, oy, 640, h);
}
static void section_leave(void) {
	section = "L";
	int before = failures;
	for(int h = 240; h <= 480; h += 240) {
		struct client_session* s = &gstate.players[0];
		local_pause_reset(&s->pause);
		local_pause_open(&s->pause, true);
		/* walk to the exit row and press it */
		if(h < 480) { tap(s, IB_GUI_DOWN, 0, h); tap(s, IB_GUI_DOWN, 0, h); tap(s, IB_GUI_RIGHT, 0, h); }
		else for(int k = 0; k < 3; k++) tap(s, IB_GUI_DOWN, 0, h);
		CHECK(s->pause.selected == 3, "h%d: exit row not reached (%d)", h, s->pause.selected);
		CHECK(tap(s, IB_GUI_CLICK, 0, h) == LOCAL_PAUSE_NONE
			  && s->pause.page == LOCAL_PAUSE_HOST_CONFIRM, "h%d: no confirmation", h);
		CHECK(s->pause.selected == 0, "h%d: the card opened on the confirming answer", h);
		struct input_player_frame f = pad(INPUT_CAT_GAMECUBE);
		clear_draw(); local_pause_render(&s->pause, 0, &f, 0, 0, 640, h);
		struct menu_confirm_layout l; local_pause_confirm_layout(0, 0, 640, h, &l);
		CHECK(ncards == 1 && rect_eq(cards[0].r, l.panel) && nstrips == 1
			  && !strcmp(strips[0], "Save and quit?"), "h%d: card", h);
		CHECK(cards[0].r.y >= 24 && cards[0].r.y + cards[0].r.height <= hearts_y(h),
			  "h%d: the card covers the hearts (%d..%d)", h, cards[0].r.y, cards[0].r.y + cards[0].r.height);
		CHECK(nrows == 2 && !strcmp(rows[0].label, "Back") && rect_eq(rows[0].r, l.buttons[1])
			  && !strcmp(rows[1].label, "Save and quit") && rect_eq(rows[1].r, l.buttons[0]),
			  "h%d: answers", h);
		CHECK(rows[0].focused && !rows[1].focused && rows[1].r.x < rows[0].r.x, "h%d: highlight", h);
		CHECK(nhuds == 1 && huds[0].owner == s, "h%d: hearts/hotbar missing on the exit card", h);
		CHECK(hint_rows == 1 && !strcmp(last_hints.cells[last_hints.count - 1].label, "Back"), "h%d: hints", h);
		/* pointer on each drawn answer */
		for(int k = 0; k < 2; k++) {
			f.pointer_valid = true;
			f.pointer_x = rows[k].r.x + 8; f.pointer_y = rows[k].r.y + 8;
			local_pause_update(&s->pause, s, &f, 0, 0, 640, h);
			CHECK(s->pause.pointer_target == k, "h%d: drawn answer %d hit %d", h, k, s->pause.pointer_target);
		}
		f.pointer_valid = false; local_pause_update(&s->pause, s, &f, 0, 0, 640, h);
		/* Close / Home never confirm; Select on the opening focus goes back */
		CHECK(tap(s, IB_INVENTORY, 0, h) == LOCAL_PAUSE_NONE && s->pause.page == LOCAL_PAUSE_MENU
			  && !s->pause.exit_pending && s->pause.selected == 3, "h%d: Close confirmed", h);
		tap(s, IB_GUI_CLICK, 0, h);
		CHECK(s->pause.page == LOCAL_PAUSE_HOST_CONFIRM && s->pause.selected == 0, "h%d: reopen", h);
		CHECK(tap(s, IB_GUI_CLICK, 0, h) == LOCAL_PAUSE_NONE && s->pause.page == LOCAL_PAUSE_MENU
			  && !s->pause.exit_pending, "h%d: Select on open confirmed", h);
		tap(s, IB_GUI_CLICK, 0, h);
		tap(s, IB_GUI_LEFT, 0, h);
		CHECK(s->pause.selected == 1, "h%d: Left did not reach Save and quit", h);
		tap(s, IB_GUI_RIGHT, 0, h);
		CHECK(s->pause.selected == 0, "h%d: Right did not return to Back", h);
		tap(s, IB_GUI_LEFT, 0, h);
		CHECK(tap(s, IB_GUI_CLICK, 0, h) == LOCAL_PAUSE_HOST_EXIT && s->pause.exit_pending, "h%d: confirm", h);
		CHECK(tap(s, IB_GUI_CLICK, 0, h) == LOCAL_PAUSE_NONE, "h%d: second exit request", h);
		local_pause_reset(&s->pause);
	}
	printf("%s L leaving: the exit card opens on Back, Close never confirms, drawn == hit, above the HUD\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- R ------------------------------------------------------------------ */
static void section_recovery(void) {
	section = "R";
	int before = failures;
	/* pure layout, every phase, full and split */
	struct controller_recovery_card lost = {"Controller disconnected", "Press 1 and 2 on the Wii Remote.",
		"Game paused", "", CONTROLLER_PICTURE_NUNCHUK};
	struct controller_recovery_card ready = {"Controller reconnected", "GameCube controller", "World continues",
		"Resume", CONTROLLER_PICTURE_GAMECUBE};
	{
		/* DESIGN-GAPS-2 round 2 (Astra, blocking): the lost card's framed
		 * art is REALLY drawn for every family, full screen and in both
		 * panes -- the real gutil_picture_frame emits the two silhouette
		 * quads at the layout's picture rectangle, inside the frame. (This
		 * suite wraps gutil_picture_frame and used to count calls only;
		 * the 44 px Classic and GameCube art was refused by the fit rule
		 * and their card showed an empty box.) */
		extern void __real_gutil_picture_frame(const struct gutil_button_bounds* frame, int picture);
		static const struct { int picture, w, h; const char* name; } fam[4] = {
			{CONTROLLER_PICTURE_REMOTE, 9, 26, "Remote"}, {CONTROLLER_PICTURE_NUNCHUK, 25, 28, "Remote + Nunchuk"},
			{CONTROLLER_PICTURE_CLASSIC, 37, 18, "Classic"}, {CONTROLLER_PICTURE_GAMECUBE, 37, 26, "GameCube"}};
		for(int k = 0; k < 4; k++)
			for(int mode = 0; mode < 3; mode++) { /* full, upper pane, lower pane */
				struct controller_recovery_card c = {"Controller disconnected", "Plug the controller back in.",
					"Game paused", "", fam[k].picture};
				struct recovery_lock_layout l;
				recovery_lock_layout_in(0, 0, 640, mode ? 240 : 480, mode != 0, mode == 2, &c, false, 0, &l);
				CHECK(l.frame.width == GUTIL_PICTURE_FRAME_W && l.picture.width == fam[k].w
					  && l.picture.height == fam[k].h
					  && l.picture.x == l.frame.x + (GUTIL_PICTURE_FRAME_W - fam[k].w) / 2
					  && l.picture.y == l.frame.y + (GUTIL_PICTURE_FRAME_H - fam[k].h) / 2,
					  "%s mode %d: the card lays out no art (%d,%d %dx%d in frame %d,%d)", fam[k].name, mode,
					  l.picture.x, l.picture.y, l.picture.width, l.picture.height, l.frame.x, l.frame.y);
				clear_draw();
				__real_gutil_picture_frame(&l.frame, fam[k].picture);
				CHECK(nsilhouettes == 2 && last_picture_x == l.picture.x && last_picture_y == l.picture.y
					  && last_picture_w == fam[k].w && last_picture_h == fam[k].h
					  /* call 6: inside the frame's 6 px edge bands, every side */
					  && last_picture_x >= l.frame.x + 6
					  && last_picture_x + last_picture_w <= l.frame.x + l.frame.width - 6
					  && last_picture_y >= l.frame.y + 6
					  && last_picture_y + last_picture_h <= l.frame.y + l.frame.height - 6,
					  "%s mode %d: the frame drew %d art quad(s) at %d,%d %dx%d (want 2 at %d,%d %dx%d)", fam[k].name,
					  mode, nsilhouettes, last_picture_x, last_picture_y, last_picture_w, last_picture_h,
					  l.picture.x, l.picture.y, fam[k].w, fam[k].h);
			}
		clear_draw();
	}
	for(int w = 640; w <= 854; w += 214)
		for(int split = 0; split < 2; split++) {
			int h = split ? 240 : 480;
			struct recovery_lock_layout l;
			/* wave 2b: the words the card really carries (controller_events) */
			snprintf(lost.detail, sizeof lost.detail, "%s", controller_reconnect_words(INPUT_CAT_NUNCHUK, split));
			recovery_lock_layout(0, 0, w, h, split, &lost, false, 0, &l);
			/* DESIGN-GAPS-2: the lost card IS the pictures (draw_batch_c.py
			 * recovery(): {87,133,466,180}; hb_split.py lost_split():
			 * {87,b,466,117}), b = 24 in the upper pane and the picture's 12
			 * in the lower one. Full screen it stays above the hearts; a
			 * split pane's card owns its pane (SPLITHUD-S r2: no hearts and
			 * no hotbar under it), and in the lower pane it still ends above
			 * that pane's hearts row as the picture draws it. Before: 460 x
			 * 176 at (90,134) and 460 x 104 at (90,24). */
			struct recovery_lock_layout lo;
			recovery_lock_layout_in(0, 0, w, h, split, true, &lost, false, 0, &lo);
			CHECK(!l.has_button && l.card.x == (w - 466) / 2 && l.card.width == 466
				  && l.card.y == (split ? 24 : 133) && l.card.height == (split ? 117 : 180)
				  && (split || l.card.y + l.card.height <= hearts_y(h))
				  && l.card.x >= 32 && l.card.x + l.card.width <= w - 32, "lost card w%d split%d: %d,%d %dx%d", w,
				  split, l.card.x, l.card.y, l.card.width, l.card.height);
			if(split)
				CHECK(lo.card.y == 12 && lo.card.height == 117 && lo.card.y + lo.card.height <= hearts_y(h)
					  && lo.frame.y == l.frame.y - 12 && lo.name_y == l.name_y - 12 && lo.strip.y == l.strip.y - 12
					  && lo.line_y[0] == l.line_y[0] - 12 && lo.line_y[1] == l.line_y[1] - 12 && lo.card.x == l.card.x,
					  "lost card w%d, lower pane: rows %d..%d", w, lo.card.y, lo.card.y + lo.card.height - 1);
			else
				CHECK(!memcmp(&lo, &l, sizeof l), "full screen: the pane flag changed the card");
			CHECK(l.strip.x == l.card.x + 12 && l.strip.y == l.card.y + 12 && l.strip.width == 466 - 24
				  && l.strip.height == 30, "w%d split%d: lost strip %d,%d %dx%d (want +12,+12 442x30)", w, split,
				  l.strip.x, l.strip.y, l.strip.width, l.strip.height);
			CHECK(l.line_y[1] + 16 <= l.card.y + l.card.height && l.picture.x > l.card.x
				  && l.text_x >= l.picture.x + l.picture.width + 12
				  && l.line1_x + gutil_font_width(lost.detail, 16) <= l.card.x + l.card.width - 10, "lost text");
			/* wave 2b (bC-astra-lost.png / -lost-split-hb.png): the picture in
			 * the kit's framed box, "Player N" 24 px in the pane too, full
			 * screen the instruction on the card's bottom line under the box */
			struct gutil_button_bounds inner = gutil_picture_frame_inner(&l.frame, lost.picture);
			CHECK(l.frame.x == l.card.x + 20 && l.frame.y == l.card.y + (split ? 46 : 57)
				  && inner.width == 25 && inner.height == 28 /* the silhouette, its own size (call 6) */
				  && l.frame.width == GUTIL_PICTURE_FRAME_W && l.frame.height == GUTIL_PICTURE_FRAME_H
				  && inner.width > 0 && !memcmp(&l.picture, &inner, sizeof inner)
				  && l.frame.y + l.frame.height <= l.card.y + l.card.height - 8,
				  "w%d split%d: lost picture frame %d,%d %dx%d (card %d,%d), picture %d,%d %dx%d", w, split,
				  l.frame.x, l.frame.y, l.frame.width, l.frame.height, l.card.x, l.card.y,
				  l.picture.x, l.picture.y, l.picture.width, l.picture.height);
			CHECK(l.name_size == 24 && l.text_x == l.frame.x + 70
				  && l.name_y == (split ? l.frame.y - 1 : l.frame.y)
				  && l.name_y >= l.strip.y + l.strip.height && l.name_y + 24 <= l.line_y[0] + 8,
				  "w%d split%d: lost name %d px at %d,%d, first line %d", w, split, l.name_size, l.text_x,
				  l.name_y, l.line_y[0]);
			if(split)
				CHECK(l.line1_x == l.text_x && l.line_y[0] == l.frame.y + 29 && l.line_y[1] == l.frame.y + 49,
					  "w%d split: lost lines x %d rows %d,%d", w, l.line1_x, l.line_y[0], l.line_y[1]);
			else
				CHECK(l.line1_x == l.frame.x && l.line_y[0] == l.frame.y + 32
					  && l.line_y[1] == l.card.y + l.card.height - 29
					  && l.line_y[1] >= l.frame.y + l.frame.height,
					  "w%d full: lost lines x %d rows %d,%d (frame ends %d)", w, l.line1_x, l.line_y[0],
					  l.line_y[1], l.frame.y + l.frame.height);
			struct recovery_card_layout old;
			recovery_card_layout(0, 0, w, h, split, &ready, true, 0, &old);
			recovery_lock_layout(0, 0, w, h, split, &ready, true, 0, &l);
			/* wave 2b: the Resume card is not re-laid: bare picture, old sizes */
			CHECK(l.frame.width == 0 && l.line1_x == l.text_x && l.name_size == (split ? 16 : 24),
				  "w%d split%d: the Resume card changed (frame %d, name %d px)", w, split, l.frame.width, l.name_size);
			float cx = old.button.x + old.button.width / 2.0F, cy = old.button.y + old.button.height / 2.0F;
			/* full screen: Resume stays where the earlier card had it; in a
			 * split pane it moved INTO rows 24..128 (round 2, R-UI10a P2-2) */
			if(!split) CHECK(l.has_button && gutil_button_hit(&l.button, cx, cy), "Resume moved off the place players aim at");
			CHECK(l.has_button && l.button.width % 4 == 0 && l.button.x > l.card.x
				  && l.button.x + l.button.width < l.card.x + l.card.width
				  && l.button.y >= l.line_y[0] + 16
				  && l.button.y + l.button.height < l.card.y + l.card.height, "Resume outside its card");
			if(!split) CHECK(l.button.y >= l.line_y[1] + 16, "full Resume on the second line");
			CHECK(l.card.y >= 24 && l.card.y + l.card.height <= hearts_y(h),
				  "w%d split%d: the Resume card covers the hearts (%d..%d, hearts %d)", w, split,
				  l.card.y, l.card.y + l.card.height, hearts_y(h));
			CHECK(l.button.x >= l.picture.x + l.picture.width || l.button.y >= l.picture.y + l.picture.height,
				  "Resume on the picture");
		}
	/* the split gate: lost -> back but not neutral -> neutral -> fresh press */
	memset(&devices, 0, sizeof devices);
	p2_bound = true;
	struct input_device_status* st = (struct input_device_status*)input_inventory_device(&devices, p2_device);
	CHECK(st != NULL, "inventory slot");
	struct client_session* s = &gstate.players[1];
	memset(&s->menu_host, 0, sizeof s->menu_host);
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	if(st) {
		st->observed = st->published = (struct input_identity) {true, INPUT_CAT_NUNCHUK};
		st->armed = true;
		CHECK(!local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240), "gated with a healthy pad");
		st->observed.connected = st->published.connected = false; st->armed = false;
		f.connected = false;
		CHECK(local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240)
			  && s->menu_host.recovery.phase == CONTROLLER_RECOVERY_LOST, "loss not gated");
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		CHECK(ncards == 1 && nstrips == 1 && !strcmp(strips[0], "Controller disconnected"), "lost card");
		CHECK(text_drawn("Player 2") && text_drawn("Player 1 can keep playing.")
			  && text_drawn("Press 1 and 2 on the Wii Remote.") && !text_has("1+2"), "lost card words");
		{
			/* wave 2b: drawn == laid out; the Remote's own "1 2 Reconnect" */
			struct controller_recovery_card lc; struct recovery_lock_layout ll;
			CHECK(controller_recovery_card(&s->menu_host.recovery, INPUT_CAT_NUNCHUK, true, &lc), "lost card");
			recovery_lock_layout_in(0, 0, 640, 240, true, true, &lc, false, 0, &ll); /* player 2: the lower pane */
			CHECK(nframes == 1 && !memcmp(&frames_drawn[0], &ll.frame, sizeof ll.frame)
				  && frame_pictures[0] == (int)lc.picture && npictures == 0,
				  "split lost card: %d framed picture(s), %d bare", nframes, npictures);
			const int* at = text_place("Player 2");
			CHECK(at && at[0] == ll.text_x && at[1] == ll.name_y && at[2] == 24,
				  "split lost card: \"Player 2\" at %d,%d %d px", at ? at[0] : -1, at ? at[1] : -1, at ? at[2] : -1);
			at = text_place("Press 1 and 2 on the Wii Remote.");
			CHECK(at && at[0] == ll.line1_x && at[1] == ll.line_y[1] && at[2] == 16,
				  "split lost card: the instruction at %d,%d %d px", at ? at[0] : -1, at ? at[1] : -1, at ? at[2] : -1);
			CHECK(hint_rows == 1 && last_hints.count == 1 && !strcmp(last_hints.cells[0].label, "Reconnect")
				  && last_hints.cells[0].glyph_count == 2 && last_hints.cells[0].glyph[0] == GUTIL_GLYPH_REMOTE_1
				  && last_hints.cells[0].glyph[1] == GUTIL_GLYPH_REMOTE_2 && last_hints.cells[0].legend
				  && last_hints.strip.y >= ll.card.y + ll.card.height
				  && last_hints.strip.y + last_hints.strip.height <= 240,
				  "split lost card: hint rows %d cells %d \"%s\" strip %d..%d", hint_rows, last_hints.count,
				  last_hints.count ? last_hints.cells[0].label : "", last_hints.strip.y,
				  last_hints.strip.y + last_hints.strip.height);
			/* a GameCube controller is plugged back in: its words, no 1 2 row */
			struct input_player_frame gc = pad(INPUT_CAT_GAMECUBE); gc.connected = false;
			clear_draw(); local_menu_host_recovery_render(s, &gc, 640, 240);
			CHECK(text_drawn("Plug the controller back in.") && hint_rows == 0 && nframes == 1,
				  "split lost card, GameCube: hint rows %d frames %d", hint_rows, nframes);
		}
		/* DESIGN-GAPS-2: player 2's card is the picture's rows 12..128 of the
		 * lower pane (bC-astra-lost-split-hb.png: 252..368), above the hearts */
		CHECK(nrows == 0 && cards[0].r.y == 12 && cards[0].r.height == 117
			  && cards[0].r.y + cards[0].r.height <= hearts_y(240),
			  "lost card covers the hearts or offers Resume");
		/* SPLITHUD-S r2 (maintainer 2026-11-20 late, "in split they should
		 * only hide in menus"): the split lost card owns its pane like a
		 * menu -- no hearts / hotbar under it (was: kept, 11-19 rule). */
		CHECK(nhuds == 0 && nplain > 0, "hearts/hotbar drawn under the split lost card");
		/* back, a button still held: not neutral -> no Resume, presses ignored */
		st->observed.connected = st->published.connected = true;
		f = pad(INPUT_CAT_NUNCHUK); f.down[IB_GUI_CLICK] = f.pressed[IB_GUI_CLICK] = true;
		for(int k = 0; k < 3; k++)
			CHECK(local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240)
				  && s->menu_host.recovery.phase == CONTROLLER_RECOVERY_NEUTRAL, "resumed without neutral input");
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		CHECK(nrows == 0 && text_drawn("Player 2"), "Resume offered before neutral");
		/* neutral: Resume appears; the HELD press does not take it */
		st->armed = true;
		f.pressed[IB_GUI_CLICK] = false;
		CHECK(local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240)
			  && s->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY, "not ready after neutral");
		CHECK(local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240)
			  && s->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY, "a held button resumed");
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		struct controller_recovery_card card; struct recovery_lock_layout l;
		CHECK(controller_recovery_card(&s->menu_host.recovery, f.category, true, &card), "card");
		recovery_lock_layout(0, 0, 640, 240, true, &card, true, f.glyphs[IB_GUI_CLICK], &l);
		CHECK(nrows == 1 && !strcmp(rows[0].label, "Resume") && rows[0].focused
			  && !memcmp(&rows[0].r, &l.button, sizeof l.button), "Resume drawn off its hit rectangle");
		CHECK(hint_rows == 1 && last_hints.count == 1 && !strcmp(last_hints.cells[0].label, "Resume"), "Resume hint");
		CHECK(ncards == 1 && cards[0].r.y >= 24 && cards[0].r.y + cards[0].r.height <= hearts_y(240)
			  && rows[0].r.y + rows[0].r.height <= hearts_y(240),
			  "the drawn Resume card covers the hearts / hotbar (%d..%d)", cards[0].r.y,
			  cards[0].r.y + cards[0].r.height);
		CHECK(nhuds == 0 && text_drawn("Player 2")
			  && text_drawn("Player 1 can keep playing."), "Resume card: no HUD / words");
		/* a pointer press beside Resume does nothing; on it, it resumes */
		f.down[IB_GUI_CLICK] = false;
		f.pointer_valid = true; f.pointer_x = 12; f.pointer_y = 250;
		local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
		f.pointer_x = 24; f.pressed[IB_GUI_CLICK] = true;
		local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
		CHECK(s->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY, "a press beside Resume resumed");
		f.pressed[IB_GUI_CLICK] = false;
		f.pointer_x = rows[0].r.x + 6; f.pointer_y = 240 + rows[0].r.y + 6;
		local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
		f.pointer_x += 3; f.pressed[IB_GUI_CLICK] = true;
		local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
		CHECK(s->menu_host.recovery.phase == CONTROLLER_RECOVERY_NONE, "a fresh press on the drawn Resume did not resume");
	}
	p2_bound = false;
	memset(&s->menu_host, 0, sizeof s->menu_host);
	printf("%s R controller card: names the player, neutral gate + fresh press, Resume drawn == hit, split HUD hidden (11-20)\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- S ------------------------------------------------------------------ */
static int done_calls[2];
static enum stats_exit_result done_result[2];
static void save_done(void* user, enum stats_exit_result result) {
	int owner = (int)(intptr_t)user;
	done_calls[owner]++; done_result[owner] = result;
}
static void save_frame(unsigned owner, int button, int w, int h) {
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	if(button >= 0) f.pressed[button] = true;
	CHECK(screen_stats_save_update(owner, &f, 0, (int)owner * 240, w, h) || done_calls[owner],
		  "dialog %u not modal", owner);
}
static void section_save(void) {
	section = "S";
	int before = failures;
	for(unsigned owner = 0; owner < 2; owner++)
		for(int h = 240; h <= 480; h += 240) {
			int w = 640;
			memset(requests, 0, sizeof requests); memset(acks, 0, sizeof acks);
			memset(done_calls, 0, sizeof done_calls);
			durable[0] = durable[1] = true; failed[0] = failed[1] = false;
			durable[owner] = false; serial[owner] = 7; busy[owner] = false;
			unsigned mask = owner ? 2u : 3u;
			screen_stats_save_open(owner, mask, save_done, (void*)(intptr_t)owner);
			CHECK(screen_stats_save_active(owner) && !screen_stats_save_active(1 - owner), "owner %u dialog", owner);
			CHECK(requests[owner] == 1 && requests[1 - owner] == 0, "open: %u/%u requests", requests[0], requests[1]);
			/* pending: shown, and never a request per frame */
			for(int k = 0; k < 30; k++) save_frame(owner, -1, w, h);
			CHECK(requests[owner] == 1 && !done_calls[owner], "pending: %u requests", requests[owner]);
			struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
			clear_draw(); screen_stats_save_render(owner, &f, w, h);
			/* a pane keeps its card with the one Back row; full screen it is
			 * the r20 saving box: the words, the bar, no button, no hints */
			if(h < 480)
				CHECK(nstrips == 1 && !strcmp(strips[0], "Saving") && text_drawn("Saving achievements...")
					  && nrows == 1 && !strcmp(rows[0].label, "Back"), "pending card");
			else
				CHECK(nstrips == 1 && !strcmp(strips[0], "Saving") && text_drawn("Saving your world...")
					  && text_drawn("Please don't turn off the Wii.") && nrows == 0 && hint_rows == 0
					  && ncards == 1 && cards[0].r.x == 110 && cards[0].r.y == 132
					  && cards[0].r.width == 420 && cards[0].r.height == 150, "r20 saving box");
			/* B48-SMALLBUGS 2: the normal wait is not a failure. "Progress
			 * remains in memory" belongs to the failed card only. */
			CHECK(!text_has("remains in memory") && !text_has("lose") && !text_has("untouched"),
				  "pending card speaks of a failure");
			CHECK(nhuds == 1 && huds[0].owner == &gstate.players[owner] && huds[0].seq < cards[0].seq,
				  "hearts/hotbar missing while saving");
			/* failed: names the achievements loss, opens on Back */
			failed[owner] = true;
			save_frame(owner, -1, w, h); save_frame(owner, -1, w, h);
			clear_draw(); screen_stats_save_render(owner, &f, w, h);
			struct stats_exit_layout l; stats_exit_layout(w, h, &l);
			CHECK(ncards == 1 && !memcmp(&cards[0].r, &l.panel, sizeof l.panel)
				  && cards[0].r.y >= 24 && cards[0].r.y + cards[0].r.height <= hearts_y(h), "failed card place");
			/* Wave 2 (bC-astra-save-failed.png): the approved words. Owner 0
			 * waits on BOTH profiles (mask 3) and only Player 1's failed, so
			 * the first line names that player; owner 1 (mask 2) gets the
			 * picture's sentence. A pane has two lines, full screen three. */
			CHECK(!strcmp(strips[0], "Save failed")
				  && text_drawn(owner ? "Achievements couldn't be saved."
									  : "Player 1's achievements couldn't be saved.")
				  && (h < 480 ? text_drawn("If you quit now, you may lose your progress.")
							  : text_drawn("If you quit now, you may lose your latest")
								  && text_drawn("achievement progress."))
				  && !text_has("remains in memory") && !text_has("could not save"),
				  "the failure does not use the approved words");
			CHECK(hint_rows == 1 && last_hints.count == 3 && !strcmp(last_hints.cells[0].label, "Move")
				  && !strcmp(last_hints.cells[1].label, "Select") && !strcmp(last_hints.cells[2].label, "Back"),
				  "Save failed hints are not Move / Select / Back");
			CHECK(!text_has("world") && !text_has("chunk"), "achievements failure speaks of the world");
			CHECK(nrows == 3 && rows[0].focused && !rows[1].focused && !rows[2].focused
				  && !strcmp(rows[1].label, "Retry") && !strcmp(rows[2].label, "Quit without saving"), "three answers, Back first");
			for(int k = 0; k < 3 && k < nrows; k++)
				CHECK(!memcmp(&rows[k].r, &l.buttons[k], sizeof l.buttons[k]), "answer %d drawn off its hit rectangle", k);
			CHECK(requests[owner] == 1, "a failure re-requested the save");
			for(int k = 0; k < 20; k++) save_frame(owner, -1, w, h);
			CHECK(requests[owner] == 1, "failed: %u requests while waiting", requests[owner]);
			/* Retry: ONE request, pending again; then it saves */
			save_frame(owner, IB_GUI_RIGHT, w, h);
			failed[owner] = false;
			save_frame(owner, IB_GUI_CLICK, w, h);
			CHECK(requests[owner] == 2 && !done_calls[owner] && screen_stats_save_active(owner),
				  "Retry: %u requests", requests[owner]);
			for(int k = 0; k < 20; k++) save_frame(owner, -1, w, h);
			CHECK(requests[owner] == 2, "after Retry: %u requests", requests[owner]);
			clear_draw(); screen_stats_save_render(owner, &f, w, h);
			CHECK(!strcmp(strips[0], "Saving") && nrows == (h < 480 ? 1 : 0), "Retry did not return to Saving");
			CHECK(!text_has("remains in memory"), "Retry's wait card still speaks of the failure");
			serial[owner] = 8;
			save_frame(owner, -1, w, h);
			CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_SAVED
				  && !screen_stats_save_active(owner), "saved after Retry");
			CHECK(requests[1 - owner] == 0 && done_calls[1 - owner] == 0, "the other owner was touched");
			/* fail again: Back is the safe exit and acknowledges, no quit */
			durable[owner] = false; done_calls[owner] = 0;
			screen_stats_save_open(owner, mask, save_done, (void*)(intptr_t)owner);
			failed[owner] = true;
			save_frame(owner, -1, w, h); save_frame(owner, -1, w, h);
			save_frame(owner, IB_GUI_CLICK, w, h);
			CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_BACK, "Select on open is not Back");
			failed[owner] = false; durable[owner] = true;
		}
	printf("%s S achievements save: pending / failed / retried per owner, one request per Retry, card drawn == hit, HUD kept\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- W ------------------------------------------------------------------ */
bool screen_confirm_test_answer(bool yes);
static void front_answer(bool yes) { (void)yes; }
static void section_world(void) {
	section = "W";
	int before = failures;
	frame_w = 640; frame_h = 480;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	durable[0] = durable[1] = true; failed[0] = failed[1] = false;
	gstate.remote_session = false; gstate.paused = true;
	open_solo();
	rpcs = 0;
	screen_pause_recovery_quit(); /* Save and quit: achievements durable -> unload asked once */
	CHECK(screen_pause_exit_pending() && rpcs == 2, "unload not pending (%u rpcs)", rpcs);
	render_solo();
	/* r20-fable-saving.png: the Game menu gives way to the saving box */
	CHECK(text_drawn("Saving your world...") && text_drawn("Please don't turn off the Wii."),
		  "no saving box while the unload is pending");
	CHECK(nstrips == 1 && !strcmp(strips[0], "Saving") && nrows == 0 && hint_rows == 0
		  && ncards == 1 && cards[0].r.x == 110 && cards[0].r.y == 132 && cards[0].r.width == 420
		  && cards[0].r.height == 150, "the pending Pause is not the r20 saving box");
	screen_pause.update(&screen_pause, 0.016F);
	CHECK(rpcs == 2, "the frozen Pause sent something");
	snprintf(gstate.players[0].hud_message, sizeof gstate.players[0].hud_message, "Save failed: region file");
	screen_pause_exit_settled(false);
	CHECK(!screen_pause_exit_pending() && gstate.paused, "failed unload did not re-pause");
	render_solo();
	CHECK(text_drawn("Save failed: region file"), "the world-save error lost its own reason");
	CHECK(!text_has("Achievements") && nstrips == 0, "world-save error shown as an achievements failure");
	/* the unsavable-chunks box: the typed card, Try again is safe */
	rpcs = 0;
	screen_pause_recovery_quit();
	CHECK(screen_pause_exit_pending(), "second unload");
	screen_pause_exit_unsavable(3, -2, 1);
	CHECK(gstate.players[0].current_screen == &screen_confirm && screen_confirm_test_typed(), "no typed box");
	const char* text[3]; int ys[3]; const char* yes; const char* no; int safe;
	CHECK(screen_confirm_test_lines(text, ys, &yes, &no, &safe) == 3, "typed lines");
	CHECK(!strcmp(text[0], "Couldn't save part of the world") && !strcmp(text[1], "Chunk 3, -2"), "its own words: %s / %s", text[0], text[1]);
	CHECK(!strcmp(yes, "Quit anyway") && !strcmp(no, "Try again") && safe == SCREEN_CONFIRM_ANSWER_NO
		  && screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO && screen_confirm_focus_is_safe(),
		  "its own exits / safe default");
	/* round 2 (R-UI10a P2-3): an in-game dialog -- the paused world and the
	 * owner's hearts / hotbar stay visible behind the box */
	CHECK(screen_confirm.render_world, "the unsavable box drops the world behind it");
	if(screen_confirm.render_world) {
		clear_draw();
		void (*paint)(struct screen*, int, int) = gstate.players[0].current_screen->render2D;
		paint(gstate.players[0].current_screen, 640, 480);
		CHECK(nhuds == 1 && huds[0].owner == &gstate.players[0] && huds[0].w == 640 && huds[0].h == 480,
			  "the unsavable box drops the hearts / hotbar (%d HUD draws)", nhuds);
		CHECK(ncards == 1 && cards[0].r.y >= 24 && cards[0].r.y + cards[0].r.height <= hearts_y(480),
			  "the unsavable box covers the HUD rows");
		CHECK(nplain > 0 && plain[0].w == 640 && plain[0].h == 480 && plain[0].a == 180
			  && nhuds == 1 && huds[0].seq > plain[0].seq && huds[0].seq < cards[0].seq,
			  "the box is not dim -> HUD -> card");
		CHECK(nrows == 2 && !strcmp(rows[0].label, "Quit anyway") && !strcmp(rows[1].label, "Try again")
			  && rows[1].focused && !rows[0].focused, "box answers");
	}
	/* a front-end opener of the same card keeps card 01's screen: no world */
	screen_confirm_test_answer(false);
	gstate.paused = false;
	screen_confirm_setup_subject(&(struct screen_confirm_spec) {
		.title = "Delete world?", .subject = "Lake House", .consequence = "You can't get this world back.",
		.yes_label = "Delete world", .no_label = "Back", .safe_answer = SCREEN_CONFIRM_ANSWER_NO,
		.cb = front_answer, .destructive = true});
	CHECK(!screen_confirm.render_world, "a front-end confirmation renders the world");
	screen_confirm_setup("a", "b", "Yes", "No", SCREEN_CONFIRM_ANSWER_NO, front_answer);
	CHECK(!screen_confirm.render_world, "a legacy confirmation renders the world");
	gstate.players[0].current_screen = &screen_pause;
	gstate.players[0].hud_message[0] = '\0';
	gstate.paused = false;
	printf("%s W world-save failure: own status words, own typed box over the world + HUD, Try again safe; no extra request\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- P (round 2, R-UI10a P1-1) ------------------------------------------ */
static struct input_player_frame aim(bool on, float x, float y, bool press, bool held) {
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	f.pointer_valid = on; f.pointer_x = x; f.pointer_y = y;
	f.pressed[IB_GUI_CLICK] = press; f.down[IB_GUI_CLICK] = press || held;
	return f;
}
static struct input_player_frame nav(bool on, float x, float y, int button) {
	struct input_player_frame f = aim(on, x, y, false, false);
	f.pressed[button] = true;
	return f;
}
static void stats_failed_open(unsigned owner, int w, int h) {
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	if(screen_stats_save_active(owner)) {
		f.pressed[IB_INVENTORY] = true;
		screen_stats_save_update(owner, &f, 0, (int)owner * 240, w, h);
		f.pressed[IB_INVENTORY] = false;
	}
	memset(done_calls, 0, sizeof done_calls);
	done_result[0] = done_result[1] = STATS_EXIT_NONE;
	durable[0] = durable[1] = true; failed[0] = failed[1] = false;
	durable[owner] = false; failed[owner] = true;
	screen_stats_save_error(owner, owner ? 2u : 3u, save_done, (void*)(intptr_t)owner);
	screen_stats_save_update(owner, &f, 0, (int)owner * 240, w, h); /* the neutral frame arms it */
	CHECK(screen_stats_save_active(owner) && !done_calls[owner], "failed dialog %u not open", owner);
}
static void stats_step(unsigned owner, struct input_player_frame f, int w, int h) {
	if(screen_stats_save_active(owner)) screen_stats_save_update(owner, &f, 0, (int)owner * 240, w, h);
}
static bool confirm_open(struct client_session* s, int h) {
	local_pause_reset(&s->pause);
	local_pause_open(&s->pause, true);
	if(h < 480) { tap(s, IB_GUI_DOWN, 0, h); tap(s, IB_GUI_DOWN, 0, h); tap(s, IB_GUI_RIGHT, 0, h); }
	else for(int k = 0; k < 3; k++) tap(s, IB_GUI_DOWN, 0, h);
	tap(s, IB_GUI_CLICK, 0, h);
	return s->pause.page == LOCAL_PAUSE_HOST_CONFIRM && s->pause.selected == 0;
}
static void section_pointer_rule(void) {
	section = "P";
	int before = failures;
	/* "Quit without saving" (the achievements save card), each owner */
	for(unsigned owner = 0; owner < 2; owner++) {
		int w = 640, h = owner ? 240 : 480, oy = (int)owner * 240;
		struct stats_exit_layout l; stats_exit_layout(w, h, &l);
		float qx = l.buttons[2].x + l.buttons[2].width / 2.0F, qy = oy + l.buttons[2].y + l.buttons[2].height / 2.0F;
		float bx = 5, by = oy + 5; /* blank: no button, no hint cell */
		/* (a) moving onto it and Select on the SAME frame does nothing */
		stats_failed_open(owner, w, h);
		stats_step(owner, aim(true, bx, by, false, false), w, h);
		stats_step(owner, aim(true, qx, qy, true, false), w, h);
		CHECK(!done_calls[owner] && screen_stats_save_active(owner),
			  "owner %u: Quit without saving fired on the frame the pointer arrived", owner);
		/* still held: nothing; rested a full frame with Select up, then a
		 * fresh press: it answers */
		stats_step(owner, aim(true, qx, qy, false, true), w, h);
		stats_step(owner, aim(true, qx, qy, true, true), w, h);
		CHECK(!done_calls[owner], "owner %u: fired without a released Select", owner);
		stats_step(owner, aim(true, qx, qy, false, false), w, h);
		CHECK(!done_calls[owner], "owner %u: fired with no press", owner);
		stats_step(owner, aim(true, qx, qy, true, false), w, h);
		CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_WITHOUT_SAVE,
			  "owner %u: rested pointer + fresh Select did not answer (%d)", owner, done_calls[owner]);
		/* (b) chosen with the D-pad, pointer over blank space: nothing */
		stats_failed_open(owner, w, h);
		stats_step(owner, aim(true, bx, by, false, false), w, h);
		stats_step(owner, nav(true, bx, by, IB_GUI_RIGHT), w, h);
		stats_step(owner, nav(true, bx, by, IB_GUI_RIGHT), w, h);
		stats_step(owner, aim(true, bx, by, true, false), w, h);
		CHECK(!done_calls[owner] && screen_stats_save_active(owner),
			  "owner %u: Quit without saving fired with the pointer over blank space", owner);
		/* round 3 (R-UI10b P2-4): the pointer goes off screen -- that LOSS
		 * frame ignores the D-pad and puts the highlight back on Back, so a
		 * Select after it is Back, never the answer chosen before the loss */
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		{
			struct input_player_frame lf = pad(INPUT_CAT_NUNCHUK);
			clear_draw(); screen_stats_save_render(owner, &lf, w, h);
			CHECK(nrows == 3 && rows[0].focused && !rows[2].focused && !done_calls[owner],
				  "owner %u: the loss frame kept the destructive highlight", owner);
		}
		/* pointer off screen: D-pad, then a FRESH Select */
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		stats_step(owner, aim(false, 0, 0, true, false), w, h);
		CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_WITHOUT_SAVE,
			  "owner %u: pointer off: D-pad + Select did not answer", owner);
		/* (c) the pointer comes back over it on the press frame: nothing */
		stats_failed_open(owner, w, h);
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		stats_step(owner, aim(true, qx, qy, true, false), w, h);
		CHECK(!done_calls[owner], "owner %u: fired on the frame the pointer came back", owner);
		/* (d) the safe answers are untouched: Retry by D-pad, Back on open */
		stats_failed_open(owner, w, h);
		memset(requests, 0, sizeof requests);
		stats_step(owner, nav(false, 0, 0, IB_GUI_RIGHT), w, h);
		stats_step(owner, aim(false, 0, 0, true, false), w, h);
		CHECK(requests[owner] == 1 && !done_calls[owner], "owner %u: Retry lost (%u)", owner, requests[owner]);
		/* round 3 (R-UI10b P1-2): Select over blank space is NOT Back while
		 * the pointer is on screen; pointer off (Select released across the
		 * loss), a fresh Select on the opening highlight is Back */
		stats_failed_open(owner, w, h);
		stats_step(owner, aim(true, bx, by, false, false), w, h);
		stats_step(owner, aim(true, bx, by, true, false), w, h);
		CHECK(!done_calls[owner] && screen_stats_save_active(owner), "owner %u: Select over blank space answered Back", owner);
		stats_step(owner, aim(false, 0, 0, false, true), w, h); /* lost, Select still down */
		stats_step(owner, aim(false, 0, 0, true, true), w, h);
		CHECK(!done_calls[owner], "owner %u: a Select not released since the loss answered", owner);
		stats_step(owner, aim(false, 0, 0, false, false), w, h);
		stats_step(owner, aim(false, 0, 0, true, false), w, h);
		CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_BACK, "owner %u: Back on open lost", owner);
		durable[owner] = true; failed[owner] = false;
	}
	/* "Save and quit" (the split host's exit card), pane and full screen */
	for(int h = 240; h <= 480; h += 240) {
		struct client_session* s = &gstate.players[0];
		struct menu_confirm_layout l; local_pause_confirm_layout(0, 0, 640, h, &l);
		float qx = l.buttons[0].x + l.buttons[0].w / 2.0F, qy = l.buttons[0].y + l.buttons[0].h / 2.0F;
		float bx = 5, by = 5;
		struct input_player_frame f;
#define STEP(frame) (f = (frame), local_pause_update(&s->pause, s, &f, 0, 0, 640, h))
		/* (a) arrive + Select on the same frame */
		CHECK(confirm_open(s, h), "h%d: exit card", h);
		STEP(aim(true, bx, by, false, false));
		CHECK(STEP(aim(true, qx, qy, true, false)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending,
			  "h%d: Save and quit fired on the frame the pointer arrived", h);
		CHECK(s->pause.page == LOCAL_PAUSE_HOST_CONFIRM, "h%d: the blocked press left the card", h);
		STEP(aim(true, qx, qy, false, true));
		CHECK(STEP(aim(true, qx, qy, true, true)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending,
			  "h%d: fired without a released Select", h);
		STEP(aim(true, qx, qy, false, false));
		CHECK(STEP(aim(true, qx, qy, true, false)) == LOCAL_PAUSE_HOST_EXIT && s->pause.exit_pending,
			  "h%d: rested pointer + fresh Select did not confirm", h);
		/* (b) D-pad choice, pointer over blank space */
		CHECK(confirm_open(s, h), "h%d: exit card", h);
		STEP(aim(true, bx, by, false, false));
		STEP(nav(true, bx, by, IB_GUI_LEFT));
		CHECK(s->pause.selected == 1, "h%d: Left", h);
		CHECK(STEP(aim(true, bx, by, true, false)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending
			  && s->pause.page == LOCAL_PAUSE_HOST_CONFIRM,
			  "h%d: Save and quit fired with the pointer over blank space", h);
		/* round 3 (R-UI10b P2-4): the loss frame (with a D-pad press on it)
		 * ends on Back; Save and quit then needs the D-pad again and a
		 * fresh Select */
		STEP(nav(false, 0, 0, IB_GUI_LEFT));
		CHECK(s->pause.selected == 0 && !s->pause.exit_pending, "h%d: the loss frame kept Save and quit highlighted", h);
		STEP(nav(false, 0, 0, IB_GUI_LEFT));
		CHECK(s->pause.selected == 1, "h%d: Left after the loss", h);
		CHECK(STEP(aim(false, 0, 0, true, false)) == LOCAL_PAUSE_HOST_EXIT && s->pause.exit_pending,
			  "h%d: pointer off: D-pad + Select did not confirm", h);
		/* (c) the pointer comes back over it on the press frame */
		CHECK(confirm_open(s, h), "h%d: exit card", h);
		STEP(nav(false, 0, 0, IB_GUI_LEFT));
		CHECK(STEP(aim(true, qx, qy, true, false)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending,
			  "h%d: fired on the frame the pointer came back", h);
		/* (d) entering the card never carries a settle from the menu page */
		CHECK(confirm_open(s, h), "h%d: exit card", h);
		STEP(aim(true, qx, qy, false, false));
		STEP(aim(true, qx + 9, qy, false, false));
		CHECK(STEP(aim(true, qx + 9, qy, true, false)) == LOCAL_PAUSE_HOST_EXIT, "h%d: rested answer", h);
#undef STEP
		local_pause_reset(&s->pause);
	}
	printf("%s P pointer rule: both destructive answers need a rested pointer + fresh Select; blank space does nothing; pointer off = D-pad\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- H (round 3): gutil_settled_activate, the six checklist cases -------- */
#define SAFE 0
#define DESTRUCTIVE (1u << 2)
static bool settle_follow = true; /* the highlight follows the pointer, as a moved pointer makes it */
static int settle_step(struct gutil_settle* s, bool on, int hovered, int* focus, bool press, bool held) {
	if(settle_follow && on && hovered >= 0) *focus = hovered;
	return gutil_settled_activate(s, on, hovered, focus, press, press || held, SAFE, DESTRUCTIVE);
}
static void section_helper(void) {
	section = "H";
	int before = failures;
	struct gutil_settle s = {0};
	int focus = 0;
	/* 1: the pointer rests on X (1), the D-pad moves the highlight to Y (2),
	 * Select: only X acts, never Y */
	CHECK(settle_step(&s, true, 1, &focus, false, false) == -1, "1: a resting pointer activated");
	settle_follow = false;
	focus = 2;
	CHECK(settle_step(&s, true, 1, &focus, true, false) == -1 && focus == 1,
		  "1: Select under a resting pointer ran a row, or left the highlight on the D-pad row (focus %d)", focus);
	CHECK(settle_step(&s, true, 1, &focus, false, true) == -1 && settle_step(&s, true, 1, &focus, false, false) == -1, "1: idle");
	CHECK(settle_step(&s, true, 1, &focus, true, false) == 1 && focus == 1, "1: the next fresh Select did not act on X");
	/* ... and an UNSETTLED X does not hand the press to Y either */
	s = (struct gutil_settle) {0}; focus = 2;
	CHECK(settle_step(&s, true, 1, &focus, true, false) == -1 && focus == 2, "1: the D-pad row acted under the pointer");
	settle_follow = true;
	/* 2: entering X and Select on the same frame: nothing; still held:
	 * nothing; one full frame with Select up, then a fresh press: X */
	s = (struct gutil_settle) {0}; focus = 0;
	CHECK(settle_step(&s, true, -1, &focus, false, false) == -1, "2: blank");
	CHECK(settle_step(&s, true, 1, &focus, true, false) == -1, "2: fired on the frame the pointer arrived");
	CHECK(settle_step(&s, true, 1, &focus, false, true) == -1, "2: fired while Select was held");
	CHECK(settle_step(&s, true, 1, &focus, true, true) == -1, "2: fired without a released Select");
	CHECK(settle_step(&s, true, 1, &focus, false, false) == -1, "2: fired with no press");
	CHECK(settle_step(&s, true, 1, &focus, true, false) == 1, "2: rested pointer + fresh Select did not act");
	/* moving from a settled X onto Z with Select on the same frame: nothing */
	s = (struct gutil_settle) {0};
	settle_step(&s, true, 1, &focus, false, false);
	CHECK(settle_step(&s, true, 3, &focus, true, false) == -1, "2: X's settle carried to Z");
	settle_step(&s, true, 3, &focus, false, false);
	CHECK(settle_step(&s, true, 3, &focus, true, false) == 3, "2: Z after its own settle");
	/* 3: pointer on screen over no target: never, whatever is highlighted */
	for(int f0 = 0; f0 <= 2; f0++) {
		s = (struct gutil_settle) {0}; focus = f0;
		for(int k = 0; k < 4; k++) {
			CHECK(settle_step(&s, true, -1, &focus, false, false) == -1, "3: idle");
			CHECK(settle_step(&s, true, -1, &focus, true, false) == -1 && focus == f0,
				  "3: Select over blank space activated the highlight %d", f0);
		}
	}
	/* 4: lost for one frame (D-pad + Select on that frame), reacquired over
	 * the destructive target, Select: nothing; the highlight ends the loss
	 * frame on the safe answer */
	s = (struct gutil_settle) {0}; focus = 2;
	settle_step(&s, true, 2, &focus, false, false);
	CHECK(!gutil_settle_lost(&s, true) && gutil_settle_lost(&s, false), "4: the loss frame is not reported");
	focus = 1; /* a caller that applied the D-pad anyway */
	CHECK(settle_step(&s, false, -1, &focus, true, false) == -1 && focus == SAFE,
		  "4: the loss frame acted or kept the highlight (%d)", focus);
	CHECK(!gutil_settle_lost(&s, false), "4: a second loss frame");
	focus = 2;
	CHECK(settle_step(&s, true, 2, &focus, true, false) == -1, "4: fired on the frame the pointer came back");
	CHECK(settle_step(&s, true, 2, &focus, false, true) == -1 && settle_step(&s, true, 2, &focus, true, true) == -1,
		  "4: fired without a released Select after the loss");
	CHECK(settle_step(&s, true, 2, &focus, false, false) == -1, "4: idle");
	CHECK(settle_step(&s, true, 2, &focus, true, false) == 2, "4: settled again + fresh Select did not act");
	/* Select held across the loss: nothing until it has been seen up */
	s = (struct gutil_settle) {0}; focus = 1;
	settle_step(&s, true, 1, &focus, false, false);
	CHECK(settle_step(&s, false, -1, &focus, false, true) == -1 && focus == SAFE, "4: held loss frame");
	CHECK(settle_step(&s, false, -1, &focus, true, true) == -1, "4: a press not released since the loss acted");
	CHECK(settle_step(&s, false, -1, &focus, false, false) == -1, "4: idle");
	CHECK(settle_step(&s, false, -1, &focus, true, false) == SAFE, "4: pointer off after the loss: Select on the safe answer");
	/* no declared safe answer (-1): the highlight is kept */
	s = (struct gutil_settle) {0}; focus = 1;
	gutil_settled_activate(&s, true, 1, &focus, false, false, -1, 0u);
	CHECK(gutil_settled_activate(&s, false, -1, &focus, true, true, -1, 0u) == -1 && focus == 1, "4: safe -1 moved the highlight");
	/* 5: pointer off screen (Remote lowered, Classic, GameCube): D-pad +
	 * Select; a destructive target also needs its own fresh press */
	s = (struct gutil_settle) {0}; focus = 1;
	CHECK(settle_step(&s, false, -1, &focus, true, false) == 1, "5: D-pad + Select did not act");
	s = (struct gutil_settle) {0}; focus = 2;
	CHECK(settle_step(&s, false, -1, &focus, true, false) == -1, "5: destructive on the first frame");
	s = (struct gutil_settle) {0}; focus = 1;
	settle_step(&s, false, -1, &focus, false, false);
	focus = 2;
	CHECK(settle_step(&s, false, -1, &focus, true, false) == -1, "5: D-pad onto destructive + Select in one frame acted");
	CHECK(settle_step(&s, false, -1, &focus, false, true) == -1 && settle_step(&s, false, -1, &focus, true, true) == -1,
		  "5: destructive without a released Select");
	CHECK(settle_step(&s, false, -1, &focus, false, false) == -1, "5: idle");
	CHECK(settle_step(&s, false, -1, &focus, true, false) == 2, "5: destructive after its own fresh press");
	/* 6: per-owner state: one owner's settle or loss is never the other's */
	struct gutil_settle a = {0}, b = {0};
	int fa = 0, fb = 0;
	settle_step(&a, true, 1, &fa, false, false);
	CHECK(settle_step(&b, true, 1, &fb, true, false) == -1, "6: owner B used owner A's settle");
	settle_step(&b, false, -1, &fb, false, false); /* B loses its pointer */
	CHECK(fb == SAFE && settle_step(&a, true, 1, &fa, true, false) == 1 && fa == 1, "6: owner B's loss reached owner A");
	CHECK(gutil_settled_activate(NULL, true, 1, &fa, true, false, 0, 0u) == -1 && !gutil_settle_lost(NULL, false), "NULL state");
	printf("%s H settled-pointer helper: the six checklist cases\n", failures == before ? "PASS" : "FAIL");
}
#undef SAFE
#undef DESTRUCTIVE

/* ---- C (round 3, Sol R-UI10b): the pointer checklist at the call sites --- */
static struct input_player_frame frm(enum input_category cat, bool on, float x, float y, int nav,
									 bool press, bool held) {
	struct input_player_frame f = pad(cat);
	f.pointer_valid = on; f.pointer_x = x; f.pointer_y = y;
	if(nav >= 0) f.pressed[nav] = f.down[nav] = true;
	f.pressed[IB_GUI_CLICK] = press; f.down[IB_GUI_CLICK] = press || held;
	return f;
}
static void solo_input(bool on, float x, float y, int nav, bool press, bool held) {
	memset(pressed_now, 0, sizeof pressed_now);
	memset(held_now, 0, sizeof held_now);
	ptr_on = on; ptr_x = x; ptr_y = y;
	if(nav >= 0) pressed_now[nav] = true;
	pressed_now[IB_GUI_CLICK] = press; held_now[IB_GUI_CLICK] = press || held;
	frames[0].pointer_valid = on; frames[0].pointer_x = x; frames[0].pointer_y = y;
	memset(frames[0].pressed, 0, sizeof frames[0].pressed);
	memset(frames[0].down, 0, sizeof frames[0].down);
	if(nav >= 0) frames[0].pressed[nav] = frames[0].down[nav] = true;
	frames[0].pressed[IB_GUI_CLICK] = press; frames[0].down[IB_GUI_CLICK] = press || held;
}
static bool on_pause(void) { return gstate.players[0].current_screen == &screen_pause; }
static void pause_step(bool on, float x, float y, int nav, bool press, bool held) {
	solo_input(on, x, y, nav, press, held);
	if(on_pause()) screen_pause.update(&screen_pause, 0.016F);
}
static const enum input_category off_pads[3] = {INPUT_CAT_NUNCHUK, INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};

/* the ordinary solo Pause (screen_pause.c). The two sub-screens a row opens
 * are entered with an empty reset here: their own reset uploads textures,
 * which needs a GL context this test does not have. */
static void no_reset(struct screen* s, int w, int h) { (void)s; (void)w; (void)h; }
static void checklist_solo_pause(void) {
	void (*ach_reset)(struct screen*, int, int) = screen_achievements.reset;
	void (*opt_reset)(struct screen*, int, int) = screen_options.reset;
	void (*tex_reset)(struct screen*, int, int) = screen_texturepacks.reset;
	screen_achievements.reset = no_reset; screen_options.reset = no_reset;
	screen_texturepacks.reset = no_reset;
	frame_w = 640; frame_h = 480;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	gstate.remote_session = false; gstate.paused = true;
	durable[0] = durable[1] = true; failed[0] = failed[1] = false;
	struct menu_composition c; screen_pause_test_composition(&c, 640, 480);
	float xx = c.actions[1].x + c.actions[1].w / 2.0F, xy = c.actions[1].y + c.actions[1].h / 2.0F; /* X: Achievements */
	float ex = c.actions[4].x + c.actions[4].w / 2.0F, ey = c.actions[4].y + c.actions[4].h / 2.0F; /* Save and quit */
	/* 1: pointer resting on X, the D-pad moves the highlight to Y, Select:
	 * Y (Options) never opens; X may */
	open_solo();
	pause_step(true, xx, xy, -1, false, false);
	pause_step(true, xx + 2, xy, -1, false, false);
	pause_step(true, xx + 2, xy, IB_GUI_DOWN, false, false);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_OPTIONS, "solo 1: the D-pad did not move the highlight");
	pause_step(true, xx + 2, xy, -1, true, false);
	CHECK(on_pause(), "solo 1: Select opened a row while the highlight was not under the pointer");
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_ACHIEVEMENTS, "solo 1: the highlight did not come back under the pointer");
	pause_step(true, xx + 2, xy, -1, false, false);
	pause_step(true, xx + 2, xy, -1, true, false);
	CHECK(gstate.players[0].current_screen == &screen_achievements, "solo 1: the rested row did not open on the next fresh Select");
	/* 2: the pointer arrives on X and Select on the same frame: nothing */
	open_solo();
	pause_step(false, 0, 0, IB_GUI_DOWN, false, false);
	pause_step(false, 0, 0, IB_GUI_DOWN, false, false);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_OPTIONS, "solo 2: setup");
	pause_step(true, xx, xy, -1, true, false);
	CHECK(on_pause(), "solo 2: a row opened on the frame the pointer arrived");
	pause_step(true, xx, xy, -1, false, true);
	pause_step(true, xx, xy, -1, true, true);
	CHECK(on_pause(), "solo 2: opened without a released Select");
	pause_step(true, xx + 12, xy, -1, false, false);
	pause_step(true, xx + 12, xy, -1, true, false);
	CHECK(gstate.players[0].current_screen == &screen_achievements, "solo 2: rested pointer + fresh Select did not open X");
	/* 3: Select over blank space, the title, the badge, the hint row and the
	 * Move legend never opens the highlighted row */
	open_solo(); render_solo();
	struct menu_rect badge = pause_lock_badge(0, 0, 640, 480);
	float spots[5][2] = {{5, 5}, {320, 70}, {badge.x + badge.w / 2.0F, badge.y + badge.h / 2.0F},
		{last_hints.cells[1].rect.x + 3.0F, last_hints.cells[1].rect.y + 3.0F},
		{last_hints.cells[0].rect.x + 3.0F, last_hints.cells[0].rect.y + 3.0F}};
	CHECK(last_hints.count == 3 && last_hints.cells[0].legend, "solo 3: hint row");
	pause_step(false, 0, 0, IB_GUI_DOWN, false, false);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_ACHIEVEMENTS, "solo 3: setup");
	for(int k = 0; k < 5; k++) {
		pause_step(true, spots[k][0], spots[k][1], -1, false, false);
		pause_step(true, spots[k][0], spots[k][1], -1, true, false);
		CHECK(on_pause(), "solo 3: Select over spot %d opened the highlighted row", k);
		pause_step(true, spots[k][0], spots[k][1], -1, false, false);
	}
	/* 4: the pointer rests on Save and quit, is lost for one frame (D-pad +
	 * Select on it), comes back over it, Select: nothing; the loss frame
	 * ends on "Back to game" */
	open_solo(); rpcs = 0;
	pause_step(true, ex, ey, -1, false, false);
	pause_step(true, ex + 2, ey, -1, false, false);
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_EXIT, "solo 4: setup");
	pause_step(false, 0, 0, IB_GUI_UP, true, false);
	CHECK(on_pause() && rpcs == 0 && !screen_pause_exit_pending(), "solo 4: the loss frame acted");
	CHECK(screen_pause_focused_action() == SCREEN_PAUSE_FOCUS_BACK,
		  "solo 4: the loss frame did not end on Back to game (%d)", screen_pause_focused_action());
	pause_step(true, ex, ey, -1, true, false);
	CHECK(on_pause() && rpcs == 0 && !screen_pause_exit_pending(), "solo 4: Save and quit fired on the frame the pointer came back");
	pause_step(true, ex, ey, -1, false, true);
	pause_step(true, ex, ey, -1, true, true);
	CHECK(rpcs == 0 && !screen_pause_exit_pending(), "solo 4: fired without a released Select");
	pause_step(true, ex + 12, ey, -1, false, false);
	pause_step(true, ex + 12, ey, -1, true, false);
	CHECK(screen_pause_exit_pending(), "solo 4: settled again + fresh Select did not save and quit");
	screen_pause_exit_settled(false);
	/* 5: pointer off screen, every pad family: D-pad + Select */
	for(int k = 0; k < 3; k++) {
		frames[0] = pad(off_pads[k]);
		open_solo();
		pause_step(false, 0, 0, IB_GUI_DOWN, false, false);
		pause_step(false, 0, 0, -1, false, false);
		pause_step(false, 0, 0, -1, true, false);
		CHECK(gstate.players[0].current_screen == &screen_achievements, "solo 5: pad %d: D-pad + Select did not open the row", k);
	}
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	gstate.players[0].current_screen = &screen_pause;
	gstate.players[0].hud_message[0] = '\0';
	gstate.paused = false;
	solo_input(false, 0, 0, -1, false, false);
	screen_achievements.reset = ach_reset; screen_options.reset = opt_reset;
	screen_texturepacks.reset = tex_reset;
}

/* the owner-local Pause of a split pane (local_pause.c), both owners */
static bool y_acted(const struct client_session* s) {
	return s->pause.page != LOCAL_PAUSE_MENU || s->pause.exit_pending || s->pause.exit_failed;
}
static void checklist_split_pause(void) {
	durable[0] = durable[1] = true; failed[0] = failed[1] = false;
	for(unsigned p = 0; p < 2; p++) {
		struct client_session* s = &gstate.players[p];
		int oy = (int)p * 240;
		enum menu_pane pane = p ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
		struct menu_composition c; local_pause_compose_pane(&c, 0, 0, 640, 240, 0, LOCAL_PAUSE_MENU_ROWS, pane);
		float xx = c.actions[0].x + c.actions[0].w / 2.0F, xy = oy + c.actions[0].y + c.actions[0].h / 2.0F; /* X: Back to game */
		float jx = c.actions[3].x + c.actions[3].w / 2.0F, jy = oy + c.actions[3].y + c.actions[3].h / 2.0F; /* Y: the exit row */
		struct input_player_frame f;
		enum local_pause_result r;
#define NUN INPUT_CAT_NUNCHUK
#define STEP(frame) (f = (frame), local_pause_update(&s->pause, s, &f, 0, oy, 640, 240))
#define REOPEN() (local_pause_reset(&s->pause), local_pause_open(&s->pause, p == 0))
		/* 1 */
		REOPEN();
		STEP(frm(NUN, true, xx, xy, -1, false, false));
		STEP(frm(NUN, true, xx + 3, xy, -1, false, false));
				STEP(frm(NUN, true, xx + 3, xy, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, true, xx + 3, xy, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, true, xx + 3, xy, IB_GUI_RIGHT, false, false));
		CHECK(s->pause.selected == 3, "P%u 1: the D-pad did not reach the exit row (%d)", p + 1, s->pause.selected);
		r = STEP(frm(NUN, true, xx + 3, xy, -1, true, false));
		CHECK(!y_acted(s), "P%u 1: Select ran the D-pad row under a resting pointer", p + 1);
		CHECK(r == LOCAL_PAUSE_NONE && s->pause.open && s->pause.selected == 0,
			  "P%u 1: the highlight did not come back under the pointer (%d)", p + 1, s->pause.selected);
		STEP(frm(NUN, true, xx + 3, xy, -1, false, false));
		CHECK(STEP(frm(NUN, true, xx + 3, xy, -1, true, false)) == LOCAL_PAUSE_BACK,
			  "P%u 1: the rested row did not act on the next fresh Select", p + 1);
		/* 2 */
		REOPEN();
				STEP(frm(NUN, false, 0, 0, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, false, 0, 0, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, false, 0, 0, IB_GUI_RIGHT, false, false));
		r = STEP(frm(NUN, true, xx, xy, -1, true, false));
		CHECK(r == LOCAL_PAUSE_NONE && s->pause.open && !y_acted(s), "P%u 2: acted on the frame the pointer arrived", p + 1);
		STEP(frm(NUN, true, xx, xy, -1, false, true));
		r = STEP(frm(NUN, true, xx, xy, -1, true, true));
		CHECK(r == LOCAL_PAUSE_NONE && s->pause.open && !y_acted(s), "P%u 2: acted without a released Select", p + 1);
		STEP(frm(NUN, true, xx + 12, xy, -1, false, false));
		CHECK(STEP(frm(NUN, true, xx + 12, xy, -1, true, false)) == LOCAL_PAUSE_BACK, "P%u 2: rested pointer + fresh Select", p + 1);
		/* 3 */
		REOPEN();
		f = pad(NUN);
		clear_draw(); local_pause_render(&s->pause, p, &f, 0, 0, 640, 240);
		struct menu_rect badge = pause_lock_badge_pane(0, 0, 640, 240, pane);
		float spots[5][2] = {{5, 5}, {320, 28}, {badge.x + badge.w / 2.0F, badge.y + badge.h / 2.0F},
			{last_hints.cells[1].rect.x + 3.0F, last_hints.cells[1].rect.y + 3.0F},
			{last_hints.cells[0].rect.x + 3.0F, last_hints.cells[0].rect.y + 3.0F}};
		CHECK(last_hints.count == 3 && last_hints.cells[0].legend, "P%u 3: hint row", p + 1);
				STEP(frm(NUN, false, 0, 0, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, false, 0, 0, IB_GUI_DOWN, false, false));
		STEP(frm(NUN, false, 0, 0, IB_GUI_RIGHT, false, false));
		CHECK(s->pause.selected == 3, "P%u 3: setup", p + 1);
		for(int k = 0; k < 5; k++) {
			STEP(frm(NUN, true, spots[k][0], oy + spots[k][1], -1, false, false));
			r = STEP(frm(NUN, true, spots[k][0], oy + spots[k][1], -1, true, false));
			CHECK(r == LOCAL_PAUSE_NONE && s->pause.open && !y_acted(s),
				  "P%u 3: Select over spot %d ran the highlighted row", p + 1, k);
			STEP(frm(NUN, true, spots[k][0], oy + spots[k][1], -1, false, false));
		}
		/* 4 */
		REOPEN();
		STEP(frm(NUN, true, jx, jy, -1, false, false));
		STEP(frm(NUN, true, jx + 12, jy, -1, false, false));
		CHECK(s->pause.selected == 3, "P%u 4: setup", p + 1);
		r = STEP(frm(NUN, false, 0, 0, IB_GUI_UP, true, false));
		CHECK(r == LOCAL_PAUSE_NONE && s->pause.open && !y_acted(s), "P%u 4: the loss frame acted", p + 1);
		CHECK(s->pause.selected == 0, "P%u 4: the loss frame did not end on Back to game (%d)", p + 1, s->pause.selected);
		STEP(frm(NUN, true, jx, jy, -1, true, false));
		CHECK(s->pause.open && !y_acted(s), "P%u 4: the exit row ran on the frame the pointer came back", p + 1);
		STEP(frm(NUN, true, jx, jy, -1, false, true));
		STEP(frm(NUN, true, jx, jy, -1, true, true));
		CHECK(!y_acted(s), "P%u 4: ran without a released Select", p + 1);
		STEP(frm(NUN, true, jx + 12, jy, -1, false, false));
		STEP(frm(NUN, true, jx + 12, jy, -1, true, false));
		CHECK(y_acted(s), "P%u 4: settled again + fresh Select did not run the exit row", p + 1);
		/* 5 */
		for(int k = 0; k < 3; k++) {
			REOPEN();
						STEP(frm(off_pads[k], false, 0, 0, IB_GUI_DOWN, false, false));
			STEP(frm(off_pads[k], false, 0, 0, IB_GUI_DOWN, false, false));
			STEP(frm(off_pads[k], false, 0, 0, IB_GUI_RIGHT, false, false));
			STEP(frm(off_pads[k], false, 0, 0, -1, true, false));
			CHECK(y_acted(s), "P%u 5: pad %d: D-pad + Select did not run the row", p + 1, k);
		}
		local_pause_reset(&s->pause);
#undef STEP
#undef REOPEN
	}
	/* 6: each owner's input acts only in its own pane */
	struct client_session* a = &gstate.players[0];
	struct client_session* b = &gstate.players[1];
	local_pause_reset(&a->pause); local_pause_reset(&b->pause);
	local_pause_open(&a->pause, true); local_pause_open(&b->pause, false);
	struct menu_composition c; local_pause_compose_pane(&c, 0, 0, 640, 240, 0, 4, MENU_PANE_TOP);
	float xx = c.actions[0].x + c.actions[0].w / 2.0F, xy = c.actions[0].y + c.actions[0].h / 2.0F;
	struct input_player_frame fa = frm(NUN, true, xx, xy, -1, false, false), fb;
	local_pause_update(&a->pause, a, &fa, 0, 0, 640, 240); /* owner A settles on its Back to game */
	fb = frm(NUN, true, xx, 240 + xy, -1, true, false); /* owner B arrives on its own with Select */
	CHECK(local_pause_update(&b->pause, b, &fb, 0, 240, 640, 240) == LOCAL_PAUSE_NONE && b->pause.open,
		  "6: owner B acted on owner A's settle");
	fb = frm(NUN, false, 0, 0, -1, false, false);
	local_pause_update(&b->pause, b, &fb, 0, 240, 640, 240); /* owner B loses its pointer */
	CHECK(a->pause.open && a->pause.page == LOCAL_PAUSE_MENU, "6: owner B's input reached owner A's pane");
	fa = frm(NUN, true, xx, xy, -1, true, false);
	CHECK(local_pause_update(&a->pause, a, &fa, 0, 0, 640, 240) == LOCAL_PAUSE_BACK && b->pause.open,
		  "6: owner B's loss cleared owner A's settle, or A's Select closed B's Pause");
	/* a pointer in the OTHER pane is not this owner's pointer */
	local_pause_reset(&a->pause); local_pause_open(&a->pause, true);
	fa = frm(NUN, true, xx, 240 + xy, -1, false, false);
	local_pause_update(&a->pause, a, &fa, 0, 0, 640, 240);
	CHECK(!a->pause.pointer_available && a->pause.pointer_target == -1, "6: owner A hovered a row of the other pane");
	local_pause_reset(&a->pause); local_pause_reset(&b->pause);
#undef NUN
}

/* the split host's exit card and the achievements save card: Select over
 * blank space never answers "Back", and the loss frame restores it */
static void checklist_dialogs(void) {
	for(int h = 240; h <= 480; h += 240) {
		struct client_session* s = &gstate.players[0];
		struct menu_confirm_layout l; local_pause_confirm_layout(0, 0, 640, h, &l);
		float qx = l.buttons[0].x + l.buttons[0].w / 2.0F, qy = l.buttons[0].y + l.buttons[0].h / 2.0F;
		float kx = l.buttons[1].x + l.buttons[1].w / 2.0F, ky = l.buttons[1].y + l.buttons[1].h / 2.0F;
		struct input_player_frame f;
#define STEP(frame) (f = (frame), local_pause_update(&s->pause, s, &f, 0, 0, 640, h))
		/* blank space, the card and the hint row: "Back" is not answered */
		CHECK(confirm_open(s, h), "exit h%d: card", h);
		f = pad(INPUT_CAT_NUNCHUK);
		clear_draw(); local_pause_render(&s->pause, 0, &f, 0, 0, 640, h);
		float spots[4][2] = {{5, 5}, {l.panel.x + l.panel.w / 2.0F, l.title.y + 4.0F},
			{last_hints.cells[1].rect.x + 3.0F, last_hints.cells[1].rect.y + 3.0F},
			{last_hints.cells[0].rect.x + 3.0F, last_hints.cells[0].rect.y + 3.0F}};
		STEP(nav(false, 0, 0, IB_GUI_LEFT));
		STEP(nav(false, 0, 0, IB_GUI_RIGHT)); /* the D-pad chose Back */
		for(int k = 0; k < 4; k++) {
			STEP(aim(true, spots[k][0], spots[k][1], false, false));
			STEP(aim(true, spots[k][0], spots[k][1], true, false));
			CHECK(s->pause.page == LOCAL_PAUSE_HOST_CONFIRM && s->pause.selected == 0 && !s->pause.exit_pending,
				  "exit h%d: Select over spot %d answered Back", h, k);
			STEP(aim(true, spots[k][0], spots[k][1], false, false));
		}
		/* the pointer arrives on Back with Select: nothing; rested: Back */
		STEP(aim(true, kx, ky, true, false));
		CHECK(s->pause.page == LOCAL_PAUSE_HOST_CONFIRM, "exit h%d: Back answered on the frame the pointer arrived", h);
		STEP(aim(true, kx, ky, false, false));
		STEP(aim(true, kx, ky, true, false));
		CHECK(s->pause.page == LOCAL_PAUSE_MENU && !s->pause.exit_pending, "exit h%d: rested Back", h);
		/* resting on Back, the D-pad chooses Save and quit, Select: never it */
		CHECK(confirm_open(s, h), "exit h%d: card", h);
		STEP(aim(true, kx, ky, false, false));
		STEP(nav(true, kx, ky, IB_GUI_LEFT));
		CHECK(s->pause.selected == 1, "exit h%d: Left", h);
		CHECK(STEP(aim(true, kx, ky, true, false)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending,
			  "exit h%d: Save and quit fired under a pointer resting on Back", h);
		/* loss frame with Left + Select: Back restored, nothing answered */
		CHECK(confirm_open(s, h), "exit h%d: card", h);
		STEP(aim(true, qx, qy, false, false));
		STEP(aim(true, qx + 12, qy, false, false));
		CHECK(s->pause.selected == 1, "exit h%d: pointer on Save and quit", h);
		f = nav(false, 0, 0, IB_GUI_LEFT); f.pressed[IB_GUI_CLICK] = f.down[IB_GUI_CLICK] = true;
		CHECK(local_pause_update(&s->pause, s, &f, 0, 0, 640, h) == LOCAL_PAUSE_NONE && !s->pause.exit_pending
			  && s->pause.page == LOCAL_PAUSE_HOST_CONFIRM, "exit h%d: the loss frame answered", h);
		CHECK(s->pause.selected == 0, "exit h%d: the loss frame did not restore Back (%d)", h, s->pause.selected);
		CHECK(STEP(aim(true, qx, qy, true, false)) != LOCAL_PAUSE_HOST_EXIT && !s->pause.exit_pending,
			  "exit h%d: fired on the frame the pointer came back", h);
		STEP(aim(true, qx, qy, false, true));
		CHECK(STEP(aim(true, qx, qy, true, true)) != LOCAL_PAUSE_HOST_EXIT, "exit h%d: fired without a released Select", h);
		STEP(aim(true, qx + 12, qy, false, false));
		CHECK(STEP(aim(true, qx + 12, qy, true, false)) == LOCAL_PAUSE_HOST_EXIT, "exit h%d: settled again", h);
		/* pointer off, a D-pad move and Select in ONE frame: nothing */
		CHECK(confirm_open(s, h), "exit h%d: card", h);
		f = nav(false, 0, 0, IB_GUI_LEFT); f.pressed[IB_GUI_CLICK] = f.down[IB_GUI_CLICK] = true;
		CHECK(local_pause_update(&s->pause, s, &f, 0, 0, 640, h) == LOCAL_PAUSE_NONE && !s->pause.exit_pending,
			  "exit h%d: Left + Select in one frame confirmed", h);
#undef STEP
		local_pause_reset(&s->pause);
	}
	for(unsigned owner = 0; owner < 2; owner++) {
		int w = 640, h = owner ? 240 : 480, oy = (int)owner * 240;
		struct stats_exit_layout l; stats_exit_layout(w, h, &l);
		float qx = l.buttons[2].x + l.buttons[2].width / 2.0F, qy = oy + l.buttons[2].y + l.buttons[2].height / 2.0F;
		float rx = l.buttons[1].x + l.buttons[1].width / 2.0F, ry = oy + l.buttons[1].y + l.buttons[1].height / 2.0F;
		float kx = l.buttons[0].x + l.buttons[0].width / 2.0F, ky = oy + l.buttons[0].y + l.buttons[0].height / 2.0F;
		float spots[3][2] = {{5, oy + 5.0F}, {l.strip.x + 20.0F, oy + l.strip.y + 4.0F},
			{l.text_x + 4.0F, oy + l.line_y[0] + 4.0F}};
		/* blank space, the title strip, a text line: "Back" is not answered */
		stats_failed_open(owner, w, h);
		for(int k = 0; k < 3; k++) {
			stats_step(owner, aim(true, spots[k][0], spots[k][1], false, false), w, h);
			stats_step(owner, aim(true, spots[k][0], spots[k][1], true, false), w, h);
			CHECK(!done_calls[owner] && screen_stats_save_active(owner),
				  "save %u: Select over spot %d answered Back", owner, k);
			stats_step(owner, aim(true, spots[k][0], spots[k][1], false, false), w, h);
		}
		/* resting on Back; the D-pad chooses Quit without saving; Select:
		 * only Back may answer */
		stats_step(owner, aim(true, kx, ky, false, false), w, h);
		stats_step(owner, nav(true, kx, ky, IB_GUI_LEFT), w, h);
		stats_step(owner, aim(true, kx, ky, true, false), w, h);
		CHECK(!done_calls[owner] && screen_stats_save_active(owner),
			  "save %u: Select answered while the highlight was not under the pointer (%d)", owner, (int)done_result[owner]);
		stats_step(owner, aim(true, kx, ky, false, false), w, h);
		stats_step(owner, aim(true, kx, ky, true, false), w, h);
		CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_BACK,
			  "save %u: the rested Back did not answer on the next fresh Select (%d)", owner, (int)done_result[owner]);
		/* Retry: arriving with Select does nothing; rested + fresh: ONE request */
		stats_failed_open(owner, w, h);
		memset(requests, 0, sizeof requests);
		stats_step(owner, aim(true, 5, oy + 5.0F, false, false), w, h);
		stats_step(owner, aim(true, rx, ry, true, false), w, h);
		CHECK(requests[owner] == 0 && !done_calls[owner], "save %u: Retry ran on the frame the pointer arrived", owner);
		stats_step(owner, aim(true, rx + 12, ry, false, false), w, h);
		stats_step(owner, aim(true, rx + 12, ry, true, false), w, h);
		CHECK(requests[owner] == 1 && !done_calls[owner] && screen_stats_save_active(owner), "save %u: rested Retry (%u)", owner, requests[owner]);
		/* loss frame with Right + Select: Back restored, nothing answered;
		 * the pointer back over Quit without saving + Select: nothing */
		stats_failed_open(owner, w, h);
		memset(requests, 0, sizeof requests);
		stats_step(owner, aim(true, qx, qy, false, false), w, h);
		stats_step(owner, aim(true, qx + 3, qy, false, false), w, h);
		{
			struct input_player_frame f = nav(false, 0, 0, IB_GUI_LEFT);
			f.pressed[IB_GUI_CLICK] = f.down[IB_GUI_CLICK] = true;
			stats_step(owner, f, w, h);
			CHECK(!done_calls[owner] && requests[owner] == 0 && screen_stats_save_active(owner), "save %u: the loss frame answered", owner);
			clear_draw(); screen_stats_save_render(owner, &f, w, h);
			CHECK(nrows == 3 && rows[0].focused && !rows[1].focused && !rows[2].focused,
				  "save %u: the loss frame did not restore Back", owner);
		}
		stats_step(owner, aim(true, qx, qy, true, false), w, h);
		CHECK(!done_calls[owner], "save %u: fired on the frame the pointer came back", owner);
		stats_step(owner, aim(true, qx, qy, false, true), w, h);
		stats_step(owner, aim(true, qx, qy, true, true), w, h);
		CHECK(!done_calls[owner], "save %u: fired without a released Select", owner);
		stats_step(owner, aim(true, qx + 12, qy, false, false), w, h);
		stats_step(owner, aim(true, qx + 12, qy, true, false), w, h);
		CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_WITHOUT_SAVE, "save %u: settled again", owner);
		/* pointer off, every family: Select on open is Back */
		for(int k = 0; k < 3; k++) {
			stats_failed_open(owner, w, h);
			stats_step(owner, frm(off_pads[k], false, 0, 0, -1, false, false), w, h);
			stats_step(owner, frm(off_pads[k], false, 0, 0, -1, false, false), w, h);
			stats_step(owner, frm(off_pads[k], false, 0, 0, -1, true, false), w, h);
			CHECK(done_calls[owner] == 1 && done_result[owner] == STATS_EXIT_BACK, "save %u: pad %d: Select on open", owner, k);
		}
		durable[owner] = true; failed[owner] = false;
	}
}

/* the quit-unsavable box (screen_confirm.c, typed in-game path) */
static int front_calls;
static bool front_yes;
static void front_record(bool yes) { front_calls++; front_yes = yes; }
static bool on_confirm(void) { return gstate.players[0].current_screen == &screen_confirm; }
static void unsavable_open(void) {
	if(on_confirm()) screen_confirm_test_answer(false);
	if(screen_pause_exit_pending()) screen_pause_exit_settled(false);
	frame_w = 640; frame_h = 480;
	gstate.remote_session = false; gstate.paused = true;
	durable[0] = durable[1] = true; failed[0] = failed[1] = false;
	open_solo();
	screen_pause_recovery_quit();
	screen_pause_exit_unsavable(3, -2, 1);
	solo_input(false, 0, 0, -1, false, false);
	unloads = 0; unload_accept = false;
	CHECK(on_confirm() && screen_confirm_test_typed() && screen_confirm_focus_is_safe(), "unsavable box not open");
}
static void box_step(bool on, float x, float y, int nav_button, bool press, bool held) {
	solo_input(on, x, y, nav_button, press, held);
	if(on_confirm()) screen_confirm.update(&screen_confirm, 0.016F);
}
bool screen_confirm_test_typed_layout(int width, int height, struct menu_confirm_layout* l, struct gutil_hint_row* row);
struct gutil_button_bounds screen_confirm_test_button(int k);
static void checklist_unsavable(void) {
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	unsavable_open();
	struct gutil_button_bounds quit = screen_confirm_test_button(SCREEN_CONFIRM_ANSWER_YES);
	struct gutil_button_bounds again = screen_confirm_test_button(SCREEN_CONFIRM_ANSWER_NO);
	float qx = quit.x + quit.width / 2.0F, qy = quit.y + quit.height / 2.0F;
	float tx = again.x + again.width / 2.0F, ty = again.y + again.height / 2.0F;
	struct menu_confirm_layout l; struct gutil_hint_row row;
	CHECK(screen_confirm_test_typed_layout(640, 480, &l, &row) && row.count == 3, "box hint row");
	float spots[5][2] = {{5, 5}, {l.panel.x + l.panel.w / 2.0F, l.title.y + 4.0F},
		{(quit.x + quit.width + again.x) / 2.0F, qy},
		{row.cells[1].rect.x + 3.0F, row.cells[1].rect.y + 3.0F},
		{row.cells[0].rect.x + 3.0F, row.cells[0].rect.y + 3.0F}};
	/* 3: Select over blank space / the card / the gap / the hint row / the
	 * Move legend answers nothing -- not even "Try again" */
	for(int k = 0; k < 5; k++) {
		box_step(true, spots[k][0], spots[k][1], -1, false, false);
		box_step(true, spots[k][0], spots[k][1], -1, true, false);
		CHECK(on_confirm() && unloads == 0, "box 3: Select over spot %d answered the box", k);
		box_step(true, spots[k][0], spots[k][1], -1, false, false);
	}
	/* 2: the pointer arrives on "Try again" with Select: nothing */
	unsavable_open();
	box_step(true, 5, 5, -1, false, false);
	box_step(true, tx, ty, -1, true, false);
	CHECK(on_confirm() && unloads == 0, "box 2: Try again answered on the frame the pointer arrived");
	box_step(true, tx, ty, -1, false, true);
	box_step(true, tx, ty, -1, true, true);
	CHECK(on_confirm() && unloads == 0, "box 2: answered without a released Select");
	box_step(true, tx, ty, -1, false, false);
	box_step(true, tx, ty, -1, true, false);
	CHECK(!on_confirm() && unloads == 1 && !unload_accept, "box 2: rested Try again did not retry the save (%u)", unloads);
	/* 1: resting on "Try again", the D-pad chooses "Quit anyway", Select:
	 * the changes are never given up */
	unsavable_open();
	box_step(true, tx, ty, -1, false, false);
	box_step(true, tx + 3, ty, -1, false, false);
	box_step(true, tx + 3, ty, IB_GUI_LEFT, false, false);
	CHECK(!screen_confirm_focus_is_safe(), "box 1: the D-pad did not move the highlight");
	box_step(true, tx + 3, ty, -1, true, false);
	CHECK(on_confirm() && unloads == 0, "box 1: Select answered while the highlight was not under the pointer");
	CHECK(screen_confirm_focus_is_safe(), "box 1: the highlight did not come back under the pointer");
	box_step(true, tx + 3, ty, -1, false, false);
	box_step(true, tx + 3, ty, -1, true, false);
	CHECK(!on_confirm() && unloads == 1 && !unload_accept, "box 1: the rested answer did not act on the next fresh Select");
	/* 4: resting on "Quit anyway", lost for one frame (Left + Select on it),
	 * back over it, Select: nothing; the loss frame ends on "Try again" */
	unsavable_open();
	box_step(true, qx, qy, -1, false, false);
	box_step(true, qx + 3, qy, -1, false, false);
	CHECK(!screen_confirm_focus_is_safe(), "box 4: setup");
	box_step(false, 0, 0, IB_GUI_LEFT, true, false);
	CHECK(on_confirm() && unloads == 0, "box 4: the loss frame answered");
	CHECK(screen_confirm_focus_is_safe(), "box 4: the loss frame did not end on Try again");
	box_step(true, qx, qy, -1, true, false);
	CHECK(on_confirm() && unloads == 0, "box 4: Quit anyway fired on the frame the pointer came back");
	box_step(true, qx, qy, -1, false, true);
	box_step(true, qx, qy, -1, true, true);
	CHECK(on_confirm() && unloads == 0, "box 4: fired without a released Select");
	box_step(true, qx + 12, qy, -1, false, false);
	box_step(true, qx + 12, qy, -1, true, false);
	CHECK(!on_confirm() && unloads == 1 && unload_accept, "box 4: settled again + fresh Select did not quit anyway");
	/* 5: pointer off, every family: Select on open = Try again; Left, then a
	 * fresh Select = Quit anyway; Left + Select in ONE frame = nothing */
	for(int k = 0; k < 3; k++) {
		frames[0] = pad(off_pads[k]);
		unsavable_open();
		box_step(false, 0, 0, -1, true, false);
		CHECK(!on_confirm() && unloads == 1 && !unload_accept, "box 5: pad %d: Select on open is not Try again", k);
		unsavable_open();
		box_step(false, 0, 0, IB_GUI_LEFT, true, false);
		CHECK(on_confirm() && unloads == 0, "box 5: pad %d: Left + Select in one frame answered", k);
		box_step(false, 0, 0, -1, false, false);
		box_step(false, 0, 0, -1, true, false);
		CHECK(!on_confirm() && unloads == 1 && unload_accept, "box 5: pad %d: Left then Select did not quit anyway", k);
	}
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	if(screen_pause_exit_pending()) screen_pause_exit_settled(false);
	/* card 01's front-end confirmation keeps its own rule: Select over blank
	 * space with the safe answer highlighted still dismisses it (D1) */
	gstate.paused = false;
	front_calls = 0;
	screen_confirm_setup_subject(&(struct screen_confirm_spec) {
		.title = "Delete world?", .subject = "Lake House", .consequence = "You can't get this world back.",
		.yes_label = "Delete world", .no_label = "Back", .safe_answer = SCREEN_CONFIRM_ANSWER_NO,
		.cb = front_record, .destructive = true});
	screen_set(&screen_confirm);
	box_step(true, 5, 5, -1, false, false);
	box_step(true, 5, 5, -1, true, false);
	CHECK(front_calls == 1 && !front_yes, "card 01's front-end confirmation changed (%d calls)", front_calls);
	if(front_calls == 0) screen_confirm_test_answer(false);
	gstate.players[0].current_screen = &screen_pause;
	gstate.players[0].hud_message[0] = '\0';
	solo_input(false, 0, 0, -1, false, false);
}

/* the controller card's Resume: a split pane (local_menu_host.c) and the solo
 * modal (screen.c) */
static struct entity solo_entity;
static bool split_ready(struct client_session* s, struct input_device_status* st) {
	memset(&s->menu_host, 0, sizeof s->menu_host);
	struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
	st->observed = st->published = (struct input_identity) {true, INPUT_CAT_NUNCHUK};
	st->armed = true;
	local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
	st->observed.connected = st->published.connected = false; st->armed = false;
	f.connected = false;
	local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
	st->observed.connected = st->published.connected = true; st->armed = true;
	f = pad(INPUT_CAT_NUNCHUK);
	local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240);
	return s->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY;
}
static bool solo_ready(void) {
	gstate.players[1].local_player = NULL;
	gstate.players[0].current_screen = &screen_pause;
	gstate.remote_session = false; gstate.paused = false;
	solo_frame_on = true;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	solo_input(false, 0, 0, -1, false, false);
	gstate.players[0].local_player = NULL; /* drops any earlier record */
	(void)screen_controller_recovery();
	gstate.players[0].local_player = &solo_entity;
	(void)screen_controller_recovery();
	frames[0].connected = false;
	(void)screen_controller_recovery();
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	for(int k = 0; k < 3 && screen_controller_recovery_state()->phase != CONTROLLER_RECOVERY_READY; k++)
		(void)screen_controller_recovery();
	return screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_READY;
}
static bool solo_is_ready(void) { return screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_READY; }
static void solo_rec(enum input_category cat, bool on, float x, float y, int nav_button, bool press, bool held) {
	frames[0] = pad(cat);
	solo_input(on, x, y, nav_button, press, held);
	(void)screen_controller_recovery();
}
static void checklist_recovery(void) {
	/* ---- split pane, owner 2 ---- */
	memset(&devices, 0, sizeof devices);
	p2_bound = true;
	struct input_device_status* st = (struct input_device_status*)input_inventory_device(&devices, p2_device);
	struct client_session* s = &gstate.players[1];
	struct client_session* other = &gstate.players[0];
	memset(&other->menu_host, 0, sizeof other->menu_host);
	CHECK(st != NULL, "inventory slot");
	if(st) {
		struct input_player_frame f;
#define NUN INPUT_CAT_NUNCHUK
#define REC(frame) (f = (frame), local_menu_host_recovery_frame(s, 1, &f, 0, 240, 640, 240))
#define READY (s->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY)
#define RESUMED (s->menu_host.recovery.phase == CONTROLLER_RECOVERY_NONE)
		CHECK(split_ready(s, st), "split: not ready");
		struct controller_recovery_card card; struct recovery_lock_layout l;
		controller_recovery_card(&s->menu_host.recovery, NUN, true, &card);
		recovery_lock_layout(0, 0, 640, 240, true, &card, true, 0, &l);
		float bx = l.button.x + l.button.width / 2.0F, by = 240 + l.button.y + l.button.height / 2.0F;
		f = pad(NUN);
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		float spots[4][2] = {{12, 250}, {l.card.x + 20.0F, 240 + l.strip.y + 4.0F},
			{l.card.x + l.card.width - 12.0F, 240 + l.card.y + l.card.height - 8.0F},
			{last_hints.count ? last_hints.cells[0].rect.x + 3.0F : 320.0F,
			 240 + (last_hints.count ? last_hints.cells[0].rect.y + 3.0F : 220.0F)}};
		/* 3 (and 1): the pointer in the pane but not on Resume, Select (a
		 * D-pad press before it changes nothing): no resume */
		for(int k = 0; k < 4; k++) {
			REC(frm(NUN, true, spots[k][0], spots[k][1], -1, false, false));
			REC(frm(NUN, true, spots[k][0], spots[k][1], IB_GUI_DOWN, false, false));
			REC(frm(NUN, true, spots[k][0], spots[k][1], -1, true, false));
			CHECK(READY, "split 3: Select with the pointer on spot %d resumed", k);
			if(!READY) CHECK(split_ready(s, st), "split: not ready");
			REC(frm(NUN, true, spots[k][0], spots[k][1], -1, false, false));
		}
		/* the highlight is honest: Resume is not highlighted while the
		 * pointer is elsewhere in the pane, and is when it is on it or off */
		f = frm(NUN, true, 12, 250, -1, false, false); REC(f);
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		CHECK(nrows == 1 && !rows[0].focused, "split: Resume highlighted with the pointer elsewhere");
		f = frm(NUN, false, 0, 0, -1, false, false); REC(f);
		clear_draw(); local_menu_host_recovery_render(s, &f, 640, 240);
		CHECK(nrows == 1 && rows[0].focused, "split: Resume not highlighted with the pointer off");
		/* 2: the pointer arrives on Resume with Select: no resume */
		CHECK(split_ready(s, st), "split: not ready");
		REC(frm(NUN, true, 12, 250, -1, false, false));
		REC(frm(NUN, true, bx, by, -1, true, false));
		CHECK(READY, "split 2: resumed on the frame the pointer arrived");
		if(!READY) CHECK(split_ready(s, st), "split: not ready");
		REC(frm(NUN, true, bx, by, -1, false, true));
		REC(frm(NUN, true, bx, by, -1, true, true));
		CHECK(READY, "split 2: resumed without a released Select");
		if(!READY) CHECK(split_ready(s, st), "split: not ready");
		/* 4: resting on Resume, lost for one frame (D-pad + Select), back
		 * over it with Select: no resume; settled again + fresh: resume */
		REC(frm(NUN, true, bx, by, -1, false, false));
		REC(frm(NUN, true, bx, by, -1, false, false));
		REC(frm(NUN, false, 0, 0, IB_GUI_DOWN, true, false));
		CHECK(READY, "split 4: the loss frame resumed");
		if(!READY) CHECK(split_ready(s, st), "split: not ready");
		REC(frm(NUN, true, bx, by, -1, true, false));
		CHECK(READY, "split 4: resumed on the frame the pointer came back");
		if(!READY) CHECK(split_ready(s, st), "split: not ready");
		REC(frm(NUN, true, bx, by, -1, false, false));
		REC(frm(NUN, true, bx, by, -1, true, false));
		CHECK(RESUMED, "split 4: settled pointer + fresh Select did not resume");
		/* 5: pointer off, every family: Select resumes; a direction and
		 * Select in one frame does not */
		for(int k = 0; k < 3; k++) {
			CHECK(split_ready(s, st), "split: not ready");
			REC(frm(off_pads[k], false, 0, 0, IB_GUI_DOWN, true, false));
			CHECK(READY, "split 5: pad %d: a direction + Select resumed", k);
			if(!READY) CHECK(split_ready(s, st), "split: not ready");
			REC(frm(off_pads[k], false, 0, 0, -1, false, false));
			REC(frm(off_pads[k], false, 0, 0, -1, true, false));
			CHECK(RESUMED, "split 5: pad %d: Select did not resume", k);
		}
		/* 6: the other owner's session was never touched */
		CHECK(other->menu_host.recovery.phase == CONTROLLER_RECOVERY_NONE && !other->menu_host.recovery_pointer,
			  "split 6: the other owner's recovery state changed");
#undef REC
#undef READY
#undef RESUMED
#undef NUN
	}
	p2_bound = false;
	memset(&s->menu_host, 0, sizeof s->menu_host);
	memset(&devices, 0, sizeof devices);
	/* ---- wave 2b: the solo lost card, as screen.c draws it ---- */
	for(int wide = 0; wide < 2; wide++)
		for(int gcpad = 0; gcpad < 2; gcpad++) {
			int w = wide ? 802 : 640;
			enum input_category cat = gcpad ? INPUT_CAT_GAMECUBE : INPUT_CAT_NUNCHUK;
			frame_w = w; frame_h = 480;
			gstate.players[1].local_player = NULL;
			gstate.players[0].current_screen = &screen_pause;
			gstate.remote_session = false; gstate.paused = false;
			solo_frame_on = true;
			frames[0] = pad(cat);
			solo_input(false, 0, 0, -1, false, false);
			gstate.players[0].local_player = NULL;
			(void)screen_controller_recovery();
			gstate.players[0].local_player = &solo_entity;
			(void)screen_controller_recovery();
			frames[0].connected = false;
			(void)screen_controller_recovery();
			CHECK(screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_LOST, "solo lost: phase %d",
				  (int)screen_controller_recovery_state()->phase);
			struct controller_recovery_card lc; struct recovery_lock_layout ll;
			CHECK(controller_recovery_card(screen_controller_recovery_state(), cat, false, &lc), "solo lost: card");
			recovery_lock_layout(0, 0, w, 480, false, &lc, false, 0, &ll);
			clear_draw(); screen_controller_recovery_render(w, 480);
			const char* words = gcpad ? "Plug the controller back in." : "Press 1 and 2 together on the Wii Remote.";
			const int* at = text_place(words);
			CHECK(nframes == 1 && !memcmp(&frames_drawn[0], &ll.frame, sizeof ll.frame) && npictures == 0 && nrows == 0,
				  "solo lost w%d pad%d: %d framed picture(s), %d bare, %d rows", w, gcpad, nframes, npictures, nrows);
			CHECK(at && at[0] == ll.frame.x && at[1] == ll.card.y + ll.card.height - 29 && at[2] == 16,
				  "solo lost w%d pad%d: the instruction at %d,%d %d px (want %d,%d 16)", w, gcpad,
				  at ? at[0] : -1, at ? at[1] : -1, at ? at[2] : -1, ll.frame.x, ll.card.y + ll.card.height - 29);
			at = text_place("Player 1");
			CHECK(at && at[0] == ll.text_x && at[1] == ll.frame.y && at[2] == 24, "solo lost w%d pad%d: the name", w, gcpad);
			if(gcpad)
				CHECK(hint_rows == 0, "solo lost w%d: a GameCube card drew a hint row", w);
			else
				CHECK(hint_rows == 1 && last_hints.count == 1 && !strcmp(last_hints.cells[0].label, "Reconnect")
					  && last_hints.cells[0].glyph[0] == GUTIL_GLYPH_REMOTE_1
					  && last_hints.cells[0].glyph[1] == GUTIL_GLYPH_REMOTE_2
					  && last_hints.strip.y >= ll.card.y + ll.card.height
					  && last_hints.cells[0].rect.x >= 0
					  && last_hints.cells[0].rect.x + last_hints.cells[0].rect.width <= w,
					  "solo lost w%d: hint rows %d cells %d strip y %d (card ends %d)", w, hint_rows,
					  last_hints.count, last_hints.strip.y, ll.card.y + ll.card.height);
		}
	/* ---- solo modal ---- */
	frame_w = 640; frame_h = 480;
	CHECK(solo_ready(), "solo recovery: not ready (%d)", (int)screen_controller_recovery_state()->phase);
	if(solo_is_ready()) {
		struct controller_recovery_card card; struct recovery_lock_layout l;
		controller_recovery_card(screen_controller_recovery_state(), INPUT_CAT_NUNCHUK, false, &card);
		recovery_lock_layout(0, 0, 640, 480, false, &card, true, frames[0].glyphs[IB_GUI_CLICK], &l);
		float bx = l.button.x + l.button.width / 2.0F, by = l.button.y + l.button.height / 2.0F;
		CHECK(l.has_button, "solo recovery: no Resume");
		float spots[3][2] = {{12, 12}, {l.card.x + 20.0F, l.strip.y + 4.0F}, {l.card.x + 24.0F, l.card.y + l.card.height - 6.0F}};
		enum input_category nun = INPUT_CAT_NUNCHUK;
		/* 3 (and 1) */
		for(int k = 0; k < 3; k++) {
			solo_rec(nun, true, spots[k][0], spots[k][1], -1, false, false);
			solo_rec(nun, true, spots[k][0], spots[k][1], IB_GUI_DOWN, false, false);
			solo_rec(nun, true, spots[k][0], spots[k][1], -1, true, false);
			CHECK(solo_is_ready() && gstate.paused, "solo recovery 3: Select with the pointer on spot %d resumed", k);
			if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
			solo_rec(nun, true, spots[k][0], spots[k][1], -1, false, false);
		}
		clear_draw(); screen_controller_recovery_render(640, 480);
		CHECK(nrows == 1 && !rows[0].focused, "solo recovery: Resume highlighted with the pointer elsewhere");
		/* 2 */
		solo_rec(nun, true, bx, by, -1, true, false);
		CHECK(solo_is_ready(), "solo recovery 2: resumed on the frame the pointer arrived");
		if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
		solo_rec(nun, true, bx, by, -1, false, true);
		solo_rec(nun, true, bx, by, -1, true, true);
		CHECK(solo_is_ready(), "solo recovery 2: resumed without a released Select");
		if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
		/* 4 */
		solo_rec(nun, true, bx, by, -1, false, false);
		solo_rec(nun, true, bx, by, -1, false, false);
		clear_draw(); screen_controller_recovery_render(640, 480);
		CHECK(nrows == 1 && rows[0].focused, "solo recovery: Resume not highlighted under the pointer");
		solo_rec(nun, false, 0, 0, IB_GUI_DOWN, true, false);
		CHECK(solo_is_ready(), "solo recovery 4: the loss frame resumed");
		if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
		solo_rec(nun, true, bx, by, -1, true, false);
		CHECK(solo_is_ready(), "solo recovery 4: resumed on the frame the pointer came back");
		if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
		solo_rec(nun, true, bx, by, -1, false, false);
		solo_rec(nun, true, bx, by, -1, true, false);
		CHECK(screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_NONE && !gstate.paused,
			  "solo recovery 4: settled pointer + fresh Select did not resume");
		/* 5 */
		for(int k = 0; k < 3; k++) {
			CHECK(solo_ready(), "solo recovery: not ready");
			solo_rec(off_pads[k], false, 0, 0, IB_GUI_DOWN, true, false);
			CHECK(solo_is_ready(), "solo recovery 5: pad %d: a direction + Select resumed", k);
			if(!solo_is_ready()) CHECK(solo_ready(), "solo recovery: not ready");
			solo_rec(off_pads[k], false, 0, 0, -1, false, false);
			solo_rec(off_pads[k], false, 0, 0, -1, true, false);
			CHECK(screen_controller_recovery_state()->phase == CONTROLLER_RECOVERY_NONE && !gstate.paused,
				  "solo recovery 5: pad %d: Select did not resume", k);
		}
	}
	/* leave the machine idle */
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	solo_input(false, 0, 0, -1, false, false);
	gstate.players[0].local_player = NULL;
	(void)screen_controller_recovery();
	solo_frame_on = false;
	gstate.paused = false;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
}
static void section_checklist(void) {
	section = "C";
	int before = failures;
	checklist_solo_pause();
	checklist_split_pause();
	checklist_dialogs();
	checklist_unsavable();
	checklist_recovery();
	printf("%s C pointer checklist at the call sites: solo + split Pause, exit card, save card, unsavable box, Resume (split + solo)\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- V: LEAVE-CONFIRM (maintainer ruling 2026-11-23) ---------------------
 * The REAL Pause and the REAL confirm screen on a remote session: the Leave
 * game row opens "Leave game?" (bA-astra-confirm-leave.png) and sends
 * nothing; the box opens on "Back"; LEFT reaches "Leave game" and the
 * robots' observer says so; Back (the Close role) and "Back" return to the
 * Pause with the session alive; drawn == hit for both answers; Select over
 * blank space answers nothing. The teardown behind "Leave game" itself is
 * test_pause_approved_actions' (it needs the client stubs). */
int screen_confirm_test_hit(float x, float y);
static void section_leave_confirm(void) {
	section = "V";
	int before = failures;
	frame_w = 640; frame_h = 480;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	solo_frame_on = true;
	gstate.players[1].local_player = NULL;
	gstate.remote_session = true; gstate.paused = false;
	snprintf(gstate.mp_server_label, sizeof gstate.mp_server_label, "Friends server");
	for(int how = 0; how < 3; how++) {
		open_solo(); rpcs = 0; unloads = 0;
		struct menu_composition c; screen_pause_test_composition(&c, 640, 480);
		for(size_t k = 1; k < c.action_count; k++)
			pause_step(false, 0, 0, IB_GUI_DOWN, false, false);
		CHECK(screen_pause_focus_is_leave(), "V: the D-pad did not reach Leave game");
		CHECK(screen_pause_leave_confirm() == SCREEN_PAUSE_LEAVE_CONFIRM_NONE, "V: a box before the row");
		pause_step(false, 0, 0, -1, true, false);
		CHECK(on_confirm() && screen_confirm_test_typed() && screen_confirm_focus_is_safe()
			  && screen_pause_leave_confirm() == SCREEN_PAUSE_LEAVE_CONFIRM_SAFE,
			  "V: the Leave game row did not open the box on its safe answer");
		CHECK(gstate.remote_session && rpcs == 0 && unloads == 0 && !screen_pause_exit_pending(),
			  "V: the row sent something (%u rpcs) before the answer", rpcs);
		if(!on_confirm()) break;
		const char* text[3]; int ys[3]; const char *yes, *no; int safe;
		CHECK(screen_confirm_test_lines(text, ys, &yes, &no, &safe) == 3
			  && !strcmp(text[0], "Leave game?") && !strcmp(text[1], "Friends server")
			  && !strcmp(text[2], "You'll disconnect from this server.")
			  && !strcmp(yes, "Leave game") && !strcmp(no, "Back") && safe == SCREEN_CONFIRM_ANSWER_NO,
			  "V: the box's words");
		CHECK(screen_confirm.render_world, "V: the box hides the world behind it");
		struct gutil_button_bounds leave = screen_confirm_test_button(SCREEN_CONFIRM_ANSWER_YES);
		struct gutil_button_bounds back = screen_confirm_test_button(SCREEN_CONFIRM_ANSWER_NO);
		CHECK(leave.width > 0 && back.width > 0 && leave.x + leave.width <= back.x
			  && screen_confirm_test_hit(leave.x + 1.0F, leave.y + 1.0F) == SCREEN_CONFIRM_ANSWER_YES
			  && screen_confirm_test_hit(back.x + back.width - 1.0F, back.y + back.height - 1.0F) == SCREEN_CONFIRM_ANSWER_NO
			  && screen_confirm_test_hit(leave.x - 2.0F, leave.y + 1.0F) < 0,
			  "V: an answer's hit rectangle is not its drawn one");
		/* LEFT: "Leave game"; RIGHT: "Back" again (what the robots read) */
		box_step(false, 0, 0, IB_GUI_LEFT, false, false);
		CHECK(!screen_confirm_focus_is_safe()
			  && screen_pause_leave_confirm() == SCREEN_PAUSE_LEAVE_CONFIRM_LEAVE,
			  "V: LEFT did not reach Leave game");
		box_step(false, 0, 0, IB_GUI_RIGHT, false, false);
		CHECK(screen_pause_leave_confirm() == SCREEN_PAUSE_LEAVE_CONFIRM_SAFE, "V: RIGHT did not return to Back");
		if(how == 0) {
			/* Select on "Back" */
			box_step(false, 0, 0, -1, true, false);
		} else if(how == 1) {
			/* the Close role, with the highlight on Leave game: still Back */
			box_step(false, 0, 0, IB_GUI_LEFT, false, false);
			box_step(false, 0, 0, IB_INVENTORY, false, false);
		} else {
			/* the pointer over blank space + Select answers nothing; then Back */
			box_step(true, 12, 12, -1, false, false);
			box_step(true, 12, 12, -1, true, false);
			CHECK(on_confirm() && gstate.remote_session, "V: Select over blank space answered the box");
			box_step(true, 12, 12, -1, false, false);
			box_step(false, 0, 0, -1, false, false);
			box_step(false, 0, 0, -1, true, false);
		}
		CHECK(on_pause() && gstate.remote_session && rpcs == 0 && unloads == 0
			  && !screen_pause_exit_pending()
			  && screen_pause_leave_confirm() == SCREEN_PAUSE_LEAVE_CONFIRM_NONE,
			  "V: way %d back did not return to the Pause with the session alive", how);
	}
	if(on_confirm()) screen_confirm_test_answer(false);
	gstate.remote_session = false; gstate.paused = false;
	solo_frame_on = false;
	printf("%s V Leave game?: the remote row opens the box (server named, Back safe), LEFT reaches Leave game, three ways back keep the session, drawn == hit\n",
		   failures == before ? "PASS" : "FAIL");
}
/* ---- N (round 2, R-UI10a P2-4) ------------------------------------------ */
#if UI10_R2_API
struct gutil_test_toast_draw { int x, y, w, h; bool two_line, tick; char name[16], words[48];
	int text_x, name_y, name_size, words_y, words_size; };
extern struct gutil_test_toast_draw gutil_test_last_toast;
#endif
static void notice_for(unsigned player, enum controller_event event) {
	memset(&devices, 0, sizeof devices);
	struct input_device dev = {INPUT_DEVICE_WPAD, (uint8_t)player};
	struct input_device_status* st = (struct input_device_status*)input_inventory_device(&devices, dev);
	if(st) {
		st->observed = st->published = (struct input_identity) {true, INPUT_CAT_NUNCHUK};
		st->published_assigned = true; st->published_player = (uint8_t)player; st->armed = true;
	}
	if(event == CONTROLLER_EVENT_NONE) return;
	devices.notices[0] = (struct input_connection_notice) {
		.expires = time_add_ms(time_get(), 60000), .kind = INPUT_DEVICE_WPAD,
		.channel = (uint8_t)player, .player = (uint8_t)player, .event = (uint8_t)event,
		.category = INPUT_CAT_NUNCHUK, .previous_category = INPUT_CAT_NUNCHUK, .active = 1,
		.assigned = 1, .connected = event != CONTROLLER_EVENT_DISCONNECTED};
}
#if UI10_R2_API
static char* slurp(const char* path) {
	FILE* fp = fopen(path, "rb");
	if(!fp) return NULL;
	fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
	char* b = malloc((size_t)n + 1);
	if(b) { n = (long)fread(b, 1, (size_t)n, fp); b[n] = 0; }
	fclose(fp);
	return b;
}
/* The additive gui_util wrapper itself (the round-1 head has no such API). */
static void section_notices_api(void) {
	/* the locked picture: two lines, 300 x 52, both connection events */
	static const struct { enum controller_event e; const char* words; } locked[2] = {
		{CONTROLLER_EVENT_CONNECTED, "Controller connected"},
		{CONTROLLER_EVENT_RECONNECTED, "Controller is back"}};
	for(int k = 0; k < 2; k++)
		for(unsigned player = 0; player < 2; player++)
			for(int split = 0; split < 2; split++) {
				int w = 640, h = split ? 240 : 480;
				notice_for(player, locked[k].e);
				struct gutil_button_bounds r, m;
				clear_draw();
				memset(&gutil_test_last_toast, 0, sizeof gutil_test_last_toast);
				const struct gutil_test_toast_draw* t = &gutil_test_last_toast;
				CHECK(gutil_connection_toast_top(player, split, w, h, true, &r), "no toast for event %d", (int)locked[k].e);
				CHECK(r.width == GUTIL_TOAST_W && r.height == GUTIL_TOAST_H && r.x == (w - r.width) / 2
					  && r.y == (split ? 24 : 30) && r.y >= 24, "toast place %d,%d %dx%d", r.x, r.y, r.width, r.height);
				struct plain_quad fc = first_card();
				CHECK(nplain >= 4 && fc.x == r.x && fc.y == r.y && fc.w == r.width
					  && fc.h == r.height && fc.a == 255
					  && t->x == r.x && t->y == r.y && t->w == r.width && t->h == r.height,
					  "the toast is not the light card at its rectangle");
				CHECK(t->two_line && !strcmp(t->name, player ? "Player 2" : "Player 1")
					  && !strcmp(t->words, locked[k].words), "toast words: %s / %s", t->name, t->words);
				int green = 0;
				for(int q = 4; q < nplain; q++)
					/* DESIGN-GAPS-2 (bC-fable-toast-connected.png, card()): the
					 * tick's 16 x 12 box at (w - 34, +22) */
					if(plain[q].x >= r.x + r.width - 34 && plain[q].x + plain[q].w <= r.x + r.width - 34 + 16
					   && plain[q].y >= r.y + 22 && plain[q].y + plain[q].h <= r.y + 22 + 12) green++;
				CHECK(t->tick && green == 7, "the tick (%d quads)", green);
				{
					/* the picture's card: 304 x 56; the silhouette centred in
					 * the 44 px column 14 px in; "Player N" 20 px at (+70, +9)
					 * and the words 14 px at (+70, +33). It was 300 x 52 with
					 * the scaled colour picture, 16 px + 12 px words. */
					CHECK(GUTIL_TOAST_W == 304 && GUTIL_TOAST_H == 56 && t->text_x == r.x + 70
						  && t->name_y == r.y + 9 && t->name_size == 20 && t->words_y == r.y + 33
						  && t->words_size == 14, "toast words at %d: %d (%d px) / %d (%d px)", t->text_x,
						  t->name_y, t->name_size, t->words_y, t->words_size);
					CHECK(nsilhouettes == 2 && npictures == 0 && last_picture_w > 0
						  && last_picture_x == r.x + 14 + (44 - last_picture_w) / 2
						  && last_picture_y == r.y + (56 - last_picture_h) / 2,
						  "toast art: %d silhouette(s) at %d,%d %dx%d", nsilhouettes, last_picture_x,
						  last_picture_y, last_picture_w, last_picture_h);
				}
				CHECK(r.y + r.height < hearts_y(h), "toast on the HUD");
				clear_draw();
				CHECK(gutil_connection_toast_top(player, split, w, h, false, &m) && !memcmp(&m, &r, sizeof r)
					  && nplain == 0, "measuring drew or disagreed");
				/* the other player's view shows nothing */
				CHECK(!gutil_connection_toast_top(1 - player, split, w, h, true, &m) && m.width == 0, "wrong owner");
			}
	/* gameplay keeps every OTHER notice on its own card */
	static const enum controller_event other[] = {CONTROLLER_EVENT_DISCONNECTED, CONTROLLER_EVENT_LOW_BATTERY,
		CONTROLLER_EVENT_ATTACHMENT_MISSING, CONTROLLER_EVENT_DETECTED, CONTROLLER_EVENT_JOIN_FAILED};
	for(size_t e = 0; e < sizeof other / sizeof other[0]; e++) {
		notice_for(1, other[e]);
		clear_draw();
		CHECK(!gutil_connection_toast_top(1, true, 640, 240, true, NULL) && nplain == 0
			  && gutil_connection_toast_width(1, true, false, GUTIL_TOAST_H) == 0, "event %d taken by the toast", (int)other[e]);
	}
	/* a caller-given height: one line from 16 px up, exactly that tall, cut
	 * to the width it is given, never drawn when even the fixed parts miss */
	notice_for(1, CONTROLLER_EVENT_CONNECTED);
	for(int h = 16; h <= 36; h += 2) {
		int w = gutil_connection_toast_width(1, true, true, h);
		clear_draw();
		CHECK(w > 0 && gutil_connection_toast(1, true, true, 100, 50, w, h), "h%d: no toast", h);
		const struct gutil_test_toast_draw* t = &gutil_test_last_toast;
		struct plain_quad fc = first_card();
		CHECK(nplain >= 4 && fc.x == 100 && fc.y == 50 && fc.w == w && fc.h == h
			  && t->w == w && t->h == h, "h%d: card %dx%d for %dx%d", h, fc.w, fc.h, w, h);
		/* the frame from 24 px up, one unit per edge below (the words' room) */
		CHECK((plain[0].h == h) == (h < GUTIL_CARD_FRAME_MIN), "h%d: first quad %d rows", h, plain[0].h);
		CHECK(!strcmp(t->words, "Player 2 Connected") && !t->two_line && !t->name[0],
			  "h%d: one line of the notice's own words (%s)", h, t->words);
		int cut = gutil_font_width("Player 2 Connected", h >= 24 ? 16 : 12) / 2;
		clear_draw();
		bool cut_drawn = gutil_connection_toast(1, true, true, 100, 50, w - cut, h);
		fc = first_card();
		CHECK(cut_drawn && fc.w > 0 && fc.w <= w - cut
			  && fc.h == h && strstr(t->words, "...") && strlen(t->words) < 18, "h%d: not cut to its room (%s)", h, t->words);
		clear_draw();
		CHECK(!gutil_connection_toast(1, true, true, 100, 50, 10, h) && nplain == 0, "h%d: drawn without room", h);
	}
	clear_draw();
	CHECK(!gutil_connection_toast(1, true, true, 0, 0, 400, 15) && nplain == 0
		  && gutil_connection_toast_width(1, true, true, 15) == 0, "below 16 px");
	notice_for(1, CONTROLLER_EVENT_NONE);
	CHECK(gutil_connection_toast_width(1, true, true, 18) == 0 && !gutil_connection_toast(1, true, true, 0, 0, 400, 52),
		  "a toast without a notice");
	/* the solo Pause, full screen: one 32 px line at the top-left of the
	 * safe area, clear of the title row and the badge (screen.c) */
	frame_w = 640; frame_h = 480;
	frames[0] = pad(INPUT_CAT_NUNCHUK);
	notice_for(0, CONTROLLER_EVENT_RECONNECTED);
	gstate.paused = true;
	screen_set(&screen_pause);
	clear_draw();
	screen_pause.render2D(&screen_pause, 640, 480);
	struct menu_rect badge = pause_lock_badge(0, 0, 640, 480);
	const struct plain_quad* toast = card_quad_in(0, 0, 640, PAUSE_LOCK_FULL_TITLE_Y);
	CHECK(toast && toast->x == 32 && toast->y == 24 && toast->h == GUTIL_TOAST_LINE_H
		  && toast->x + toast->w <= badge.x - 8, "solo Pause toast");
	CHECK(!strcmp(gutil_test_last_toast.words, "Player 1 reconnected"), "solo Pause toast words (%s)",
		  gutil_test_last_toast.words);
	CHECK(nhuds == 1 && nrows == 6, "solo Pause under the toast (%d HUD, %d rows)", nhuds, nrows);
	gstate.paused = false;
	notice_for(0, CONTROLLER_EVENT_NONE);
	/* source pins: gameplay asks the toast first; the legacy painters are
	 * still there for every other notice */
	char* src = slurp("source/game/gui/screen_ingame.c");
	CHECK(src != NULL, "screen_ingame.c");
	if(src) {
		const char* a = strstr(src, "if(!gutil_connection_toast_top(owner == &gstate.players[1] ? 1 : 0,");
		const char* b = a ? strstr(a, "gutil_connection_notices(owner == &gstate.players[1] ? 1 : 0,") : NULL;
		CHECK(a && b && b - a < 400, "gameplay does not draw the toast before the legacy card");
		free(src);
	}
	/* no link dependency: the shared screen code reaches the HUD only
	 * through screen_ingame.menu_hud */
	src = slurp("source/game/gui/screen.c");
	CHECK(src && !strstr(src, "hud_menu_draw_owned(") && strstr(src, "screen_ingame.menu_hud("),
		  "screen.c links the gameplay HUD directly");
	free(src);
	CHECK(hud_hook_published, "screen_ingame does not publish its menu HUD");
	src = slurp("source/game/gui/screen_pause.c");
	CHECK(src && !strstr(src, "screen_confirm_setup_subject(") && strstr(src, "screen_confirm.setup_typed(&spec)")
		  && screen_confirm.setup_typed == screen_confirm_setup_subject,
		  "screen_pause.c links the typed opener directly");
	free(src);
}
#endif
static void section_notices(void) {
	section = "N";
	int before = failures;
	static const enum controller_event events[] = {CONTROLLER_EVENT_CONNECTED,
		CONTROLLER_EVENT_RECONNECTED, CONTROLLER_EVENT_DISCONNECTED, CONTROLLER_EVENT_LOW_BATTERY};
	/* the compact Pause: every notice kind is DRAWN in the 18 px slot */
	for(size_t e = 0; e < sizeof events / sizeof events[0]; e++)
		for(unsigned player = 0; player < 2; player++) {
			struct client_session* s = &gstate.players[player];
			notice_for(player, events[e]);
			local_pause_reset(&s->pause);
			local_pause_open(&s->pause, player == 0);
			struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
			local_pause_update(&s->pause, s, &f, 0, (int)player * 240, 640, 240);
			clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, 640, 240);
			enum menu_pane pane = player ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
			struct menu_rect badge = pause_lock_badge_pane(0, 0, 640, 240, pane);
			int title_right = (640 + gutil_font_width("Game menu", PAUSE_LOCK_SPLIT_TITLE)) / 2;
			int title_y = pause_lock_title_y_pane(0, 640, 240, pane);
			/* the notice card inside its slot: right of the centred title,
			 * left of the badge, the title band's rows (b+4 .. b+23) */
			const struct plain_quad* toast = card_quad_in(title_right, title_y, badge.x,
				title_y + PAUSE_LOCK_SPLIT_NOTICE_H);
			CHECK(toast != NULL, "event %d P%u: the compact Pause drew no notice in its slot",
				  (int)events[e], player + 1);
#if UI10_R2_API
			CHECK(toast && gutil_test_last_toast.w == toast->w && gutil_test_last_toast.h == PAUSE_LOCK_SPLIT_NOTICE_H
				  && gutil_test_last_toast.x == toast->x && gutil_test_last_toast.y == toast->y
				  && !gutil_test_last_toast.two_line, "event %d: not the one-line toast", (int)events[e]);
			CHECK(strstr(gutil_test_last_toast.words, player ? "Player 2" : "Player 1")
				  || events[e] == CONTROLLER_EVENT_LOW_BATTERY,
				  "event %d: the notice does not name the player (%s)", (int)events[e], gutil_test_last_toast.words);
			memset(&gutil_test_last_toast, 0, sizeof gutil_test_last_toast);
#endif
			CHECK(nrows == 5 && nhuds == 1 && ncards == 1, "the notice changed the Pause (%d rows)", nrows);
			local_pause_reset(&s->pause);
		}
	/* no notice: nothing but the badge */
	notice_for(1, CONTROLLER_EVENT_NONE);
	{
		struct client_session* s = &gstate.players[1];
		local_pause_open(&s->pause, false);
		struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
		clear_draw(); local_pause_render(&s->pause, 1, &f, 0, 0, 640, 240);
		CHECK(ncards == 1 && !card_quad_in(0, 0, 640, PAUSE_LOCK_SPLIT_ROW_Y), "a notice card without a notice");
		local_pause_reset(&s->pause);
	}
#if UI10_R2_API
	section_notices_api();
#endif
	memset(&devices, 0, sizeof devices);
	printf("%s N notices: the compact Pause shows them in 18 px; connected / reconnected are the light-card toast\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- R20: DESIGN-BUILD 11-22, r20-fable-pause-split(-p1).png and
 * r20-fable-saving.png. GEOMETRY pins; numbers from render_r20_fable.py
 * pause_split() / saving(). RED on 8c14f1301 (the pane forms and the saving
 * box do not exist there). ------------------------------------------------ */
#if defined(__has_include)
#if __has_include("game/gui/r20_paint.h")
#include "game/gui/r20_paint.h"
#endif
#endif
static void section_r20(void) {
	section = "R20";
	int before = failures;
#if !defined(PAUSE_LOCK_SPLIT_BADGE_X) || !defined(R20_SAVING_W)
	CHECK(false, "r20 split Pause (pane base) / saving box are not built");
#else
	for(int width = 640; width <= 802; width += 162) {
		int ox = (width - 640) / 2;
		for(unsigned player = 0; player < 2; player++) {
			enum menu_pane pane = player ? MENU_PANE_BOTTOM : MENU_PANE_TOP;
			int b = player ? 12 : 24; /* pane-local rows */
						/* STATS-SCREEN (option-B.png): three rows of 38, 8 apart, from
			 * b+42: Back to game (400 px, x 120) / Achievements (116) |
			 * Statistics (324, action 4) / Options (116) | exit (324) */
			static const struct menu_rect want_rows[5] = {{120, 42, 400, 38}, {116, 88, 200, 38},
				{116, 134, 200, 38}, {324, 134, 200, 38}, {324, 88, 200, 38}};
			for(int k = 0; k < 5; k++) {
				struct menu_rect r = pause_lock_stats_row_pane(0, 0, width, 240, pane, k, 5);
				CHECK(r.x == ox + want_rows[k].x && r.y == b + want_rows[k].y
					  && r.w == want_rows[k].w && r.h == want_rows[k].h, "P%u w%d row %d at (%d,%d,%d,%d)",
					  player + 1, width, k, r.x, r.y, r.w, r.h);
			}
			CHECK(pause_lock_title_y_pane(0, width, 240, pane) == b + 4
				  && PAUSE_LOCK_SPLIT_TITLE == 20, "P%u title row", player + 1);
			struct menu_rect badge = pause_lock_badge_pane(0, 0, width, 240, pane);
			CHECK(badge.x == ox + 510 && badge.y == b && badge.w == 96 && badge.h == 40,
				  "P%u badge at (%d,%d,%d,%d)", player + 1, badge.x, badge.y, badge.w, badge.h);
			/* drawn == composed == hit, no "World continues" line */
			struct client_session* s = &gstate.players[player];
			local_pause_reset(&s->pause);
			CHECK(local_pause_open(&s->pause, player == 0), "open");
			struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
			local_pause_update(&s->pause, s, &f, 0, (int)player * 240, width, 240);
			clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, width, 240);
			struct menu_composition c;
						local_pause_compose_pane(&c, 0, 0, width, 240, 0, LOCAL_PAUSE_MENU_ROWS, pane);
			CHECK(nrows == 5, "P%u: %d rows drawn", player + 1, nrows);
			for(int k = 0; k < nrows && k < 5; k++) {
				struct menu_rect want = pause_lock_stats_row_pane(0, 0, width, 240, pane, k, 5);
				CHECK(rect_eq(rows[k].r, c.actions[k]) && rect_eq(rows[k].r, want),
					  "P%u row %d drawn off the picture", player + 1, k);
			}
			CHECK(text_drawn("Game menu") && !text_has("World continues"),
				  "P%u: the pane still says World continues", player + 1);
			CHECK(ncards == 1 && rect_eq(cards[0].r, badge), "P%u badge card", player + 1);
			CHECK(hint_rows == 1 && last_hints.count == 3
				  && !strcmp(last_hints.cells[0].label, "Move")
				  && !strcmp(last_hints.cells[1].label, "Select")
				  && !strcmp(last_hints.cells[2].label, "Close"), "P%u hints", player + 1);
						/* the pointer hits what is drawn */
			for(int k = 0; k < 5; k++) {
				f.pointer_valid = true;
				f.pointer_x = rows[k].r.x + rows[k].r.width / 2.0F;
				f.pointer_y = (int)player * 240 + rows[k].r.y + rows[k].r.height / 2.0F;
				local_pause_update(&s->pause, s, &f, 0, (int)player * 240, width, 240);
				f.pointer_x += 2;
				local_pause_update(&s->pause, s, &f, 0, (int)player * 240, width, 240);
				CHECK(s->pause.pointer_target == k, "P%u pointer on row %d hit %d",
					  player + 1, k, s->pause.pointer_target);
			}
			/* Wave 2 "leaving": a pending exit is the r20 saving box in the
			 * pane (420x150, centred, pane row b + 11): no greyed menu, no
			 * "World continues - ..." line, no button, no hint row. The
			 * guest leaves ("Leaving" / "Leaving the game..."); the host
			 * saves ("Saving" / "Saving your world..." + the power line). */
			s->pause.exit_pending = true;
			clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, width, 240);
			int lb = pane == MENU_PANE_TOP ? 24 : 12;
			CHECK(ncards == 1 && cards[0].r.x == (width - 420) / 2 && cards[0].r.y == lb + 11
				  && cards[0].r.width == 420 && cards[0].r.height == 150,
				  "P%u leaving: the r20 box is not in the pane (wave 2 not built)", player + 1);
			CHECK(cards[0].r.y + cards[0].r.height <= lb + 172, "P%u leaving box leaves the pane rows", player + 1);
			CHECK(nrows == 0 && hint_rows == 0 && !text_has("World continues") && !text_drawn("Game menu"),
				  "P%u leaving: the greyed menu is still drawn", player + 1);
			CHECK(player == 0 ? text_drawn("Saving") && text_drawn("Saving your world...")
									&& text_drawn("Please don't turn off the Wii.")
							  : text_drawn("Leaving") && text_drawn("Leaving the game...")
									&& !text_has("turn off"),
				  "P%u leaving words", player + 1);
			/* a failed leave is the menu again, with its retry words */
			s->pause.exit_pending = false; s->pause.exit_failed = true;
			clear_draw(); local_pause_render(&s->pause, player, &f, 0, 0, width, 240);
			CHECK(nrows == 5 && text_has("failed; retry"), "P%u failed leave lost its menu", player + 1);
			local_pause_reset(&s->pause);
		}
	}
	/* The saving box's bar: a fraction fills from the left; a negative
	 * fraction is the busy block, always inside the 376-px track. */
	int x0, bw;
	r20_saving_bar_fill(0.0F, 0, &x0, &bw);
	CHECK(x0 == 0 && bw == 0, "0%% bar");
	r20_saving_bar_fill(0.6F, 0, &x0, &bw);
	CHECK(x0 == 0 && bw == 225, "60%% bar is %d px", bw);
	r20_saving_bar_fill(1.0F, 0, &x0, &bw);
	CHECK(x0 == 0 && bw == 376, "100%% bar");
	bool moved = false;
	int first = -1;
	for(int ms = 0; ms < 2 * R20_SAVING_SWEEP_MS; ms += 50) {
		r20_saving_bar_fill(-1.0F, ms, &x0, &bw);
		CHECK(x0 >= 0 && bw >= 0 && x0 + bw <= 376 && bw <= 94, "busy block out of the track");
		if(first < 0) first = x0 + bw;
		moved |= x0 + bw != first;
	}
	CHECK(moved, "the busy bar does not move");
	CHECK(stats_exit_answers(false, 480) == 0 && stats_exit_answers(false, 240) == 1
		  && stats_exit_answers(true, 480) == 3 && stats_exit_answers(true, 240) == 3,
		  "saving box answers");
#endif
	printf("%s R20 + STATS-SCREEN split Pause (three rows of 38 from b+42: Back to game 400 / Achievements | Statistics / Options | exit, title b+4, badge "
		   "(510,b,96,40), no World continues; 640 + 802, both panes) + saving bar\n",
		   failures == before ? "PASS" : "FAIL");
}

/* ---- I: lane 2's boxes in the Isabella II material (lead, 2026-11-22: pack
 * material plan A makes Isabella's box DARK, so literal dark ink on it is
 * unreadable). The material is built from the repo's own sheet
 * (packs/isabella-ii/gui/crafting.png) exactly as the loader does (the six
 * sample texels -> menu_material_from_samples). Then lane 2's light-card
 * screens are rendered through the shipping code and every word drawn as
 * plain ink (no shadow) must be the material's ink, never a dark literal:
 * the split Save and quit? card, the full-screen card, the split Game menu's
 * status words. The same frames under the neutral material keep Beta's
 * 0x404040 (today's look, byte for byte). */
static int dark_plain_words(const char** which) {
	int n = 0;
	for(int k = 0; k < ntexts; k++)
		if(text_plain[k] && text_rgb[k][0] < 0x80 && text_rgb[k][1] < 0x80
		   && text_rgb[k][2] < 0x80) {
			if(!n && which) *which = texts[k];
			n++;
		}
	return n;
}
static int plain_words(void) {
	int n = 0;
	for(int k = 0; k < ntexts; k++) n += text_plain[k];
	return n;
}
static void section_isabella(void) {
	section = "I";
	unsigned char* rgba = NULL;
	unsigned w = 0, h = 0;
	CHECK(lodepng_decode32_file(&rgba, &w, &h, "packs/isabella-ii/gui/crafting.png") == 0
		  && w >= 256 && h >= 256, "the Isabella II fixture sheet did not load");
	if(!rgba) return;
	uint8_t px[MENU_MATERIAL_SAMPLES][4];
	bool valid[MENU_MATERIAL_SAMPLES];
	int scale = (int)w / 256;
	for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
		int x = menu_material_sample_at[f][0] * scale, y = menu_material_sample_at[f][1] * scale;
		memcpy(px[f], rgba + ((size_t)y * w + (size_t)x) * 4, 4);
		valid[f] = true;
	}
	free(rgba);
	struct menu_material isa, neutral;
	menu_material_from_samples(px, valid, &isa);
	menu_material_neutral(&neutral);
	CHECK(isa.ink[0] >= 0xC0 && isa.ink[1] >= 0xC0 && isa.ink[2] >= 0xC0
		  && isa.panel[0] < 0x90, "Isabella II: panel %d ink %d (want a dark box, light ink)",
		  isa.panel[0], isa.ink[0]);
	CHECK(neutral.ink[0] == 0x40, "the neutral ink is not Beta's 0x40");
	for(int pass = 0; pass < 2; pass++) {
		menu_material_set(pass ? &isa : NULL);
		const struct menu_material* m = menu_material_get();
		for(int hh = 240; hh <= 480; hh += 240) {
			struct client_session* s = &gstate.players[0];
			frames[0] = pad(INPUT_CAT_NUNCHUK);
			CHECK(confirm_open(s, hh), "I: the Save and quit? card did not open (h %d)", hh);
			struct input_player_frame f = pad(INPUT_CAT_NUNCHUK);
			clear_draw();
			local_pause_render(&s->pause, 0, &f, 0, 0, 640, hh);
			const char* which = "";
			int dark = dark_plain_words(&which), plain = plain_words();
			CHECK(plain >= 1, "I: h %d: the card drew no plain words (%d texts)", hh, ntexts);
			if(pass)
				CHECK(dark == 0, "I: Isabella II, h %d: %d dark word(s) on the dark box, first \"%s\"",
					  hh, dark, which);
			else
				CHECK(dark == plain, "I: neutral, h %d: %d of %d plain words are Beta's dark ink",
					  hh, dark, plain);
			for(int k = 0; k < ntexts; k++)
				if(text_plain[k])
					CHECK(text_rgb[k][0] == m->ink[0] && text_rgb[k][1] == m->ink[1]
						  && text_rgb[k][2] == m->ink[2],
						  "I: pass %d h %d: \"%s\" is %02X%02X%02X, not the material's ink", pass, hh,
						  texts[k], text_rgb[k][0], text_rgb[k][1], text_rgb[k][2]);
			local_pause_reset(&s->pause);
		}
	}
	menu_material_set(NULL);
}
/* ---- J: the player's own label in every pack (Astra review r1 of lane 2,
 * 2026-11-22: local_pause.h's fixed blue (30,70,140) for "P1" / "P2" in the
 * split badge and "Player N" on the controller card is dim on Isabella II's
 * dark box). Each material is built from the repo's own sheet the way the
 * loader does; the shipping painters (pause_lock_badge_draw,
 * recovery_lock_draw) then draw the label, and the label must stand at least
 * MENU_MATERIAL_INK_CONTRAST luma off the box it is on -- the kit's own
 * readable-ink rule. Beta's neutral material keeps the blue, byte for byte. */
static bool sheet_material(const char* path, struct menu_material* out) {
	unsigned char* rgba = NULL;
	unsigned w = 0, h = 0;
	if(lodepng_decode32_file(&rgba, &w, &h, path) != 0 || w < 256 || h < 256) {
		free(rgba);
		return false;
	}
	uint8_t px[MENU_MATERIAL_SAMPLES][4];
	bool valid[MENU_MATERIAL_SAMPLES];
	int scale = (int)w / 256;
	for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
		int x = menu_material_sample_at[f][0] * scale, y = menu_material_sample_at[f][1] * scale;
		memcpy(px[f], rgba + ((size_t)y * w + (size_t)x) * 4, 4);
		valid[f] = true;
	}
	free(rgba);
	menu_material_from_samples(px, valid, out);
	return true;
}
static int luma_of(const uint8_t c[3]) { return (299 * c[0] + 587 * c[1] + 114 * c[2]) / 1000; }
static const int* text_place(const char* s) {
	for(int k = 0; k < ntexts; k++)
		if(!strcmp(texts[k], s)) return text_at[k];
	return NULL;
}
static const uint8_t* text_colour(const char* s) {
	for(int k = 0; k < ntexts; k++)
		if(!strcmp(texts[k], s)) return text_rgb[k];
	return NULL;
}
static void section_labels(void) {
	section = "J";
	static const struct { const char* name; const char* sheet; bool dark; } packs[3] = {
		{"Beta (neutral)", NULL, false},
		{"Earth & Ash (bundled)", "assets/gui/crafting.png", false},
		{"Isabella II", "packs/isabella-ii/gui/crafting.png", true}};
	struct controller_recovery_card lost = {"Controller disconnected", "Press 1 and 2 on the Wii Remote.",
		"Game paused", "", CONTROLLER_PICTURE_NUNCHUK};
	for(int p = 0; p < 3; p++) {
		struct menu_material m;
		menu_material_neutral(&m);
		if(packs[p].sheet)
			CHECK(sheet_material(packs[p].sheet, &m), "J: %s: the fixture sheet did not load", packs[p].name);
		menu_material_set(packs[p].sheet ? &m : NULL);
		int box = luma_of(m.panel);
		CHECK((box < 0x90) == packs[p].dark, "J: %s: box luma %d (the fixture is not the pack this test names)",
			  packs[p].name, box);
		for(int split = 0; split < 2; split++) {
			int h = split ? 240 : 480;
			/* the split badge's tag, both players */
			if(split)
				for(unsigned player = 0; player < 2; player++) {
					const char* tag = player ? "P2" : "P1";
					clear_draw();
					pause_lock_badge_draw(pause_lock_badge_pane(0, 0, 640, h, player ? MENU_PANE_BOTTOM : MENU_PANE_TOP),
										  CONTROLLER_PICTURE_NUNCHUK, tag, 0);
					const uint8_t* c = text_colour(tag);
					CHECK(c != NULL, "J: %s: the badge drew no \"%s\"", packs[p].name, tag);
					if(!c) continue;
					int d = luma_of(c) - box;
					CHECK((d < 0 ? -d : d) >= MENU_MATERIAL_INK_CONTRAST,
						  "J: %s: \"%s\" is %02X%02X%02X (luma %d) on a box of luma %d: dim",
						  packs[p].name, tag, c[0], c[1], c[2], luma_of(c), box);
					if(!packs[p].dark)
						CHECK(c[0] == 30 && c[1] == 70 && c[2] == 140,
							  "J: %s: the tag on a light box is no longer the blue (30,70,140)", packs[p].name);
					else
						CHECK(!memcmp(c, m.ink, 3), "J: %s: the tag is not the pack's ink", packs[p].name);
				}
			/* the controller card's "Player N" */
			for(unsigned player = 0; player < 2; player++) {
				struct recovery_lock_layout l;
				recovery_lock_layout(0, 0, 640, h, split, &lost, false, 0, &l);
				const char* name = player ? "Player 2" : "Player 1";
				clear_draw();
				recovery_lock_draw(&l, &lost, player, "Player 1 can keep playing.", lost.detail, false);
				const uint8_t* c = text_colour(name);
				CHECK(c != NULL, "J: %s: the card drew no \"%s\"", packs[p].name, name);
				if(!c) continue;
				int d = luma_of(c) - box;
				CHECK((d < 0 ? -d : d) >= MENU_MATERIAL_INK_CONTRAST,
					  "J: %s, h %d: \"%s\" is %02X%02X%02X (luma %d) on a box of luma %d: dim",
					  packs[p].name, h, name, c[0], c[1], c[2], luma_of(c), box);
				if(!packs[p].dark)
					CHECK(c[0] == 30 && c[1] == 70 && c[2] == 140,
						  "J: %s: the name on a light box is no longer the blue (30,70,140)", packs[p].name);
			}
		}
	}
	menu_material_set(NULL);
}
/* ---- K: Create world in the Isabella II material (lead, lane 3
 * review r1, 2026-11-22: screen_create_world.c still drew fixed dark ink on
 * the kit box). The shipping screen is reset and rendered full screen under
 * the material built from the repo's Isabella II sheet: no word drawn as
 * plain ink may be dark. Under the neutral material Create's two help lines
 * are Beta's 0x404040, as before. (This test file has the text recorder; the
 * screen's own lock test links no draw doubles. Skins' "Saved on this Wii"
 * line got the same ink, but its screen draws a 3D model, which this
 * recorder cannot run, and the capture harness has no Skins entry: that one
 * line has no test and no picture.) */
static void section_forms_ink(void) {
	section = "K";
	struct menu_material isa;
	CHECK(sheet_material("packs/isabella-ii/gui/crafting.png", &isa),
		  "K: the Isabella II fixture sheet did not load");
	static struct screen* const screens[1] = {&screen_create_world};
	static const char* const names[1] = {"Create world"};
	frame_w = 640; frame_h = 480;
	for(int k = 0; k < 1; k++)
		for(int pass = 0; pass < 2; pass++) {
			menu_material_set(pass ? &isa : NULL);
			frames[0] = pad(INPUT_CAT_NUNCHUK);
			if(screens[k]->reset) screens[k]->reset(screens[k], 640, 480);
			clear_draw();
			screens[k]->render2D(screens[k], 640, 480);
			const char* which = "";
			int dark = dark_plain_words(&which), plain = plain_words();
			CHECK(ntexts < 192, "K: %s drew more words than the recorder holds", names[k]);
			if(pass)
				CHECK(dark == 0, "K: Isabella II, %s: %d dark word(s) on the dark box, first \"%s\"",
					  names[k], dark, which);
			else if(k == 0)
				CHECK(plain >= 2 && dark >= 2,
					  "K: neutral, Create world: %d plain words, %d dark (the two help lines)",
					  plain, dark);
		}
	menu_material_set(NULL);
}
int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0); /* a hang still leaves its log */
	clock_base = __real_time_get();
#if UI10_R2_API
	hud_hook_published = screen_ingame.menu_hud != NULL;
	screen_ingame.menu_hud = menu_hud_recorder;
#endif
	const char* only = getenv("UI10_ONLY");
	static const struct { char id; void (*run)(void); } sections[] = {
		{'B', section_badge}, {'G', section_geometry}, {'L', section_leave},
		{'R', section_recovery}, {'S', section_save}, {'W', section_world},
		{'P', section_pointer_rule}, {'N', section_notices},
		{'H', section_helper}, {'C', section_checklist},
		{'Z', section_r20}, {'V', section_leave_confirm}, {'I', section_isabella}, {'J', section_labels},
		{'K', section_forms_ink}};
	for(size_t k = 0; k < sizeof sections / sizeof sections[0]; k++)
		if(!only || !only[0] || only[0] == sections[k].id) sections[k].run();
	if(failures) {
		printf("test_ui_lock_pause_events: %d FAILED\n", failures);
		return 1;
	}
	puts("test_ui_lock_pause_events: all sections PASS");
	return 0;
}
