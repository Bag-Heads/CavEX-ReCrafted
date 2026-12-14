/*
	Copyright (c) 2022 ByteBit/xtreme8000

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

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_inventory.h"
#include "../../platform/time.h"
#include "../../platform/wii_self_restart.h"
#include "../../network/level_archive.h"
#include "../game_state.h"
#include "../seasonal.h" /* SEASONAL-CODE: seasonal splash */
#include "../seasonal_logo_anim.h" /* SEASONAL-EASTER-LOGOS: logo frames */
#include "../update_check.h" /* opt-in update-available title notice */
#include "frontend_presentation.h"
#include "import_convert_notice.h"
#include "loading_notice.h"
#include "loading_tips.h"
#include "play_session.h"
#include "screen.h"

/* THE APPROVED TITLE (design-wiring/title-green; visual authority
 * docs/ui_design/front-end-refined/studio.js `screens.main` + studio.css
 * .studio-wordmark / .studio-splash / .studio-title-button / .studio-footer;
 * contract docs/ui_design/approved/native-play-flow.md):
 *
 *   "A quiet title: one wordmark, one splash, five choices. The scenery
 *    moves; the menu stays still."
 *
 * TITLE-Q (maintainer pick 2026-11-21, tmp/jobs/ui-overhaul-1117/r24-title
 * NOTES.md round 24b option Q: five rows at Beta size and gaps, small plate;
 * round 2 ruling 2026-11-21: the splash STAYS, at Beta's spot with the 176 px
 * room Fable measured for options P/R). Composed on a 640x480 CANVAS scaled by height/480 and centred
 * horizontally (the pack screen's own mapping), in PHYSICAL pixels:
 *   wordmark  approved CAVEX slab (unchanged, Creeper A) + the small
 *             "RECRAFTED" plate (tools/make_title_logo.py: the .wad banner's
 *             column splice of the approved plate, original colours, grown to
 *             185x37 by r24d option 1's repeated twin columns / rows), one
 *             320x148 picture at 1:1, top 28, face centre at width/2; plate
 *             on screen at (228,122), ink ends y 159; absent art keeps
 *             "CavEX", top 37, shadow (3,4)
 *   splash    16 px Beta yellow, -20 degrees, Beta's pulse, anchor (524,134):
 *             right of the slab's lower corner, fitted to 176 px; clears the
 *             slab ink, the RECRAFTED plate and the first row (see below)
 *   rows      FIVE full-width buttons (160, 176 + 48*i, 320, 40), 16 px label:
 *             Beta's 40 px button, 8 px gap and 2x label size;
 *             Play game / Tutorial world / Texture Packs / Options / Quit game
 *             (order and actions from ui-build-1026 T03), last row ends y 408
 *   footer    y 432, h 36: Move / Select / Quit from the DETECTED bindings
 *
 * What is Beta and what is not [740c583 GuiMainMenu]:
 *   KEPT: the splash DATA SOURCE (title/splashes.txt of the active pack,
 *     reservoir-sampled on a private LCG, NO splash without a list, the four
 *     fixed-date overrides, re-rolled per entry) and its DRAW: yellow
 *     16776960, rotated -20 degrees, pulsed by 1.8 - |sin(2 pi t)| * 0.1 with
 *     t the fraction of a second (GuiMainMenu.drawScreen:114-119), shadowed
 *     (drawCenteredString). keyTyped {} (D-pad + pointer is the carve-out), Options ->
 *     GuiOptions, Quit -> shutdown, Mods and Texture Packs -> GuiTexturePacks,
 *     the click-before-action sound, and Beta's button size and spacing
 *     (20 GUI units tall, 24 apart = 40 / 48 px at the Wii's 2x).
 *   APPROVED PRESENTATION (maintainer, September 7 package; TITLE-Q
 *     2026-11-21): the y0 = height/4 + 48 column, the mclogo strips and the
 *     version / copyright lines are replaced by the composition above. The
 *     splash keeps Beta's angle, pulse and colour; only its SIZE differs: Beta
 *     scales it to (w + 32) -> 180 GUI units (huge for short strings), here
 *     it is a fixed 16 px (Beta's 2x font) fitted DOWN to 176 px, never cut.
 *   PLAY: Singleplayer + Multiplayer collapse into ONE "Play game" row that
 *     opens the retained Play session (play_session.h: Load / Create / Join
 *     tabs behind screen_select_world). Beta's session==null Multiplayer
 *     disable therefore moves to the Join tab; every title row is enabled.
 *
 * DEBUG-ONLY STAMP: the CW_BUILD_ID that used to sit top-left on every title
 * frame (so proofs self-identify) is drawn only while gstate.debug_overlay is
 * on, as an 8 px line at canvas y 470. The subtitle is part of the approved
 * title art; there is no copyright line. The project line lives in
 * source / LICENSE.
 *
 * Input is IR-pointer + D-pad dual-drive per the Wiimote floor rule; HOME
 * quits, mirroring the Quit game row (Wii-natural). */

#ifndef CW_BUILD_ID
#define CW_BUILD_ID "unstamped"
#endif
#ifndef CW_APP_VERSION
#define CW_APP_VERSION "0.1.3"
#endif

enum {
	TB_PLAY = 0,
	TB_TUTORIAL,
	TB_PACKS,
	TB_OPTIONS,
	TB_QUIT,
	TB_COUNT,
};

static const char* const title_labels[TB_COUNT] = {
	"Play game",
	"Tutorial",
	"Texture Packs",
	"Options",
	"Quit game",
};

/* The approved composition's canvas numbers (studio.js:48-51, studio.css). */
#define TT_WORDMARK_Y 37
#define TT_WORDMARK_FONT 76
#define TT_WORDMARK_SHADOW_X 3
#define TT_WORDMARK_SHADOW_Y 4
/* TITLE-Q: logo top 28 (ink 28..152), rows from 176 every 48, 40 tall. */
#define TT_LOGO_Y 28
#define TT_LOGO_FACE_CENTRE_X 160
/* THE SPLASH SPOT. Beta [GuiMainMenu.drawScreen:105-119]: the 274-unit logo
 * at (width/2 - 137, 30), 44 tall; the splash translated to
 * (width/2 + 90, 70) -- 47 units in from the logo's right edge, 4 up from
 * its bottom: the logo's LOWER RIGHT -- rotated -20 degrees (up to the right)
 * and drawn centred at (0, -8). Our slab is 320 wide (Beta's would be 548 at
 * 2x), so the same corner is past the slab's right edge (x 480) and just
 * below its ink (y 120). Anchor = the text's bottom centre (gutil_text_rot*):
 * (524,134) puts the text centre near (521,127) (r24d moved r2's 538 to
 * 526 from Fable's one-string raster; 524 keeps EVERY splash -- any shipped
 * font glyph, full 176 px, shadow, pulse -- at ink x <= 607, inside the 5 %
 * safe line, with >= 23 px of air to the 185x37 plate at (228,122)). At the 176 px maximum the band stays above row 0 (y 176),
 * right of the plate (x <= 412) and below the slab ink (y 120) where it
 * crosses x 480. The test proves this from the real glyph quads for every
 * width, colour-coded string and pulse phase. */
#define TT_SPLASH_X 524
#define TT_SPLASH_Y 134
#define TT_SPLASH_FONT 16
#define TT_SPLASH_ANGLE -20.0F
#define TT_SPLASH_MAX_W 176
#define TT_SPLASH_YELLOW_R 0xFF
#define TT_SPLASH_YELLOW_G 0xFF
#define TT_SPLASH_YELLOW_B 0x00
#define TT_ROW_X 160
#define TT_ROW_Y0 176
#define TT_ROW_PITCH 48
#define TT_ROW_W 320
#define TT_ROW_H 40
#define TT_ROW_FONT 16
#define TT_FOOTER_Y 432
#define TT_FOOTER_H 36
#define TT_FOOTER_GAP 24
#define TT_STAMP_Y 470
#define TT_STAMP_FONT 8

static int selected = TB_PLAY;
/* Astra menu review item 13: hover used to assign `selected` on EVERY update
 * while the pointer was merely VALID, so a Wii Remote resting anywhere near a
 * button overwrote directional focus the instant after a D-pad step. This is
 * the movement-based arbitration screen_options.c already uses -- the pointer
 * owns focus only after it actually MOVES, and any directional press takes it
 * back. */
static struct gutil_menu_focus focus;
static bool pointer_available;
/* Whether the POINTER owned focus on the last update. */
static bool pointer_owns_focus_now;
/* WHO CHOSE the highlight (lead ruling R-A, closing review A6-1). It is what
 * rule (2) asks instead of "does the pointer own focus" -- ownership is
 * recomputed from IR validity every frame, so one invalid frame used to turn
 * a press over empty space into an activation of whatever the POINTER had
 * armed. This is sticky: it moves only when the player does. */
static enum gutil_menu_origin title_origin;
/* The inputs the NEXT activate press will be decided against, captured at the
 * END of update -- i.e. the state the frame the renderer draws carries into
 * the next one, with `selected` already being what is on screen. The
 * cross-lane observer re-runs the SAME decision on it (ruling 2 item 7), so
 * it cannot answer with different logic than the press. */
static struct gutil_menu_activate_state title_predict;
static float pointer_x, pointer_y, pointer_angle;
static char splash_text[128];
static uint32_t splash_rng;
/* SEASONAL-EASTER-LOGOS: the rolled splash is a Good Friday / Holy Saturday
 * line, held still (maintainer 2026-11-24); the logo animation's own ms
 * clock (wraps at its loop, never at 128 s). */
static bool splash_still;
static uint32_t logo_anim_ms;
static float logo_anim_frac;
/* Approved update row + pack-panel popup state (GEMINI-UPDATE-UI-BRIEF):
 * completely dormant (0 draw calls, 0 focus changes) unless
 * update_notice_available(). */
enum {
	UM_BTN_PRIMARY = 0,
	UM_BTN_SECONDARY = 1,
	TB_UPDATE = TB_COUNT,
};
static bool s_update_modal_open;
static int s_update_modal_focus = UM_BTN_SECONDARY;
static struct gutil_menu_focus s_modal_focus;
static enum gutil_menu_origin s_modal_origin;
static bool s_update_notice_focused;
static uint32_t s_title_clock_ms;
static float s_title_clock_frac;
static char s_update_found_version[UPDATE_VERSION_STR_MAX];
static uint32_t s_update_found_at_ms;
static uint32_t s_modal_state_ms;
static enum update_apply_state s_update_last_prog_state;

static bool title_button_enabled(int idx) {
	/* Every approved row is enabled. Beta's session==null Multiplayer disable
	 * moved with the Multiplayer path into the Play session's Join tab. */
	return idx >= 0 && idx < TB_COUNT;
}

/* ---- the canvas: render and hit test share ONE mapping -------------------- */

/* The pack screen's mapping, kept local and small (no production refactor):
 * the 640x480 composition scaled by height/480 and centred horizontally. */
struct title_canvas {
	int ox;  /* left edge of the centred 640-wide canvas */
	float u; /* pixels per canvas unit */
};

static struct title_canvas title_canvas_of(int width, int height) {
	struct title_canvas c;
	c.u = height > 0 ? (float)height / 480.0F : 1.0F;
	int canvas = (int)(640.0F * c.u + 0.5F);
	c.ox = (width - canvas) / 2;
	if(c.ox < 0)
		c.ox = 0;
	return c;
}

static int tt_d(const struct title_canvas* c, int v) {
	return (int)((float)v * c->u + 0.5F);
}

static int tt_x(const struct title_canvas* c, int v) {
	return c->ox + tt_d(c, v);
}

/* The ONE row rectangle -- what render2D paints and what the pointer is
 * tested against, so an edge pixel cannot be drawn as a row and refused as a
 * press. NOT gutil_button_rect: that places Beta's 20-unit button in GUI
 * units from height/4; this row is the same 40 px height on the title's own
 * 640x480 canvas (TITLE-Q). */
static struct fep_rect title_row_rect(int width, int height, int idx) {
	struct title_canvas c = title_canvas_of(width, height);
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
	if(update_notice_available(NULL, 0)) {
		if(idx == TB_OPTIONS)
			return fep_rect(tt_x(&c, 160), tt_d(&c, 320), tt_d(&c, 156),
							tt_d(&c, TT_ROW_H));
		if(idx == TB_QUIT)
			return fep_rect(tt_x(&c, 324), tt_d(&c, 320), tt_d(&c, 156),
							tt_d(&c, TT_ROW_H));
	}
#endif
	return fep_rect(tt_x(&c, TT_ROW_X), tt_d(&c, TT_ROW_Y0 + TT_ROW_PITCH * idx),
					tt_d(&c, TT_ROW_W), tt_d(&c, TT_ROW_H));
}

static uint32_t splash_next(void) {
	splash_rng = splash_rng * 1664525u + 1013904223u;
	return splash_rng;
}

static void title_load_splash(void) {
	/* Cosmetic-only randomness on a private LCG -- the simulation RNG
	 * streams are never touched from the client. Re-rolled per screen entry,
	 * like Beta's per-construction roll. */
	splash_rng ^= (uint32_t)CLOCK_SEED_TIME() ^ 0x9E3779B9u;
	/* ci-1101/18: no list, no splash. Beta's "missingno" is only ever seen
	 * when its jar's list is unreadable; CavEX ships NO title/splashes.txt
	 * (Beta's is Mojang content), so the default install showed that
	 * fixture-looking word on every boot. title_draw_splash skips an empty
	 * string; the fixed-date greetings below still land, as in initGui. */
	splash_text[0] = 0;
	splash_still = false;

	const char* pack = config_read_path(&gstate.config_user,
										"paths.texturepack", "assets");
	const char* candidates[2] = {pack, "assets"};
	size_t count = strcmp(pack, "assets") == 0 ? 1 : 2;
	for(size_t k = 0; k < count; k++) {
		char path[256];
		snprintf(path, sizeof(path), "%s/title/splashes.txt", candidates[k]);
		FILE* f = fopen(path, "r");
		if(!f)
			continue;
		/* Reservoir-sample one trimmed non-empty line so the whole file
		 * never needs to sit in memory (SD cards carry big splash lists). */
		char line[sizeof(splash_text)];
		size_t seen = 0;
		while(fgets(line, sizeof(line), f)) {
			size_t len = strlen(line);
			while(len > 0
				  && (line[len - 1] == '\n' || line[len - 1] == '\r'
					  || line[len - 1] == ' ' || line[len - 1] == '\t'))
				line[--len] = 0;
			size_t start = 0;
			while(line[start] == ' ' || line[start] == '\t')
				start++;
			if(len <= start)
				continue;
			seen++;
			if(splash_next() % seen == 0)
				memmove(splash_text, line + start, len - start + 1);
		}
		fclose(f);
		if(seen > 0)
			break;
	}

	/* SEASONAL-CODE (approved addition, cosmetic): in a season, one of its
	 * own-words lines replaces the rolled splash. Beta's four fixed-date
	 * greetings below still land after it and win on their days. */
	{
		enum seasonal_season season = seasonal_current();
		const char* seasonal = season == SEASON_NONE
			? NULL : seasonal_splash(season, splash_next());
		if(seasonal) {
			snprintf(splash_text, sizeof(splash_text), "%s", seasonal);
			splash_still
				= seasonal_splash_held_still(seasonal_current_day_class());
		}
	}
	/* The four fixed-date overrides land AFTER the roll, like initGui. */
	time_t now = time(NULL);
	struct tm* lt = localtime(&now);
	if(lt) {
		int month = lt->tm_mon + 1, day = lt->tm_mday;
		if((month == 11 && day == 9) || (month == 6 && day == 1)
		   || (month == 12 && day == 24) || (month == 1 && day == 1))
			splash_still = false;
		if(month == 11 && day == 9)
			strcpy(splash_text, "Happy birthday, ez!");
		else if(month == 6 && day == 1)
			strcpy(splash_text, "Happy birthday, Notch!");
		else if(month == 12 && day == 24)
			strcpy(splash_text, "Merry X-mas!");
		else if(month == 1 && day == 1)
			strcpy(splash_text, "Happy new year!");
	}
}

static void screen_title_reset(struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	input_pointer_enable(true);
	selected = TB_PLAY;
	title_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	/* Same reason as screen_multiplayer_setup.c's: the observer's prediction
	 * must describe THIS visit, not the previous one. */
	title_predict = (struct gutil_menu_activate_state) {
		.pressed = true,
		.hovered = GUTIL_MENU_TARGET_NONE,
		.selection_origin = title_origin,
		.selected = selected,
		.selected_enabled = title_button_enabled(selected),
	};
	focus = (struct gutil_menu_focus) {0};
	pointer_owns_focus_now = false;
	/* SEASONAL-EASTER-LOGOS r2: each title visit starts the logo animation
	 * at its loop start (the first frame shown is the static logo). */
	logo_anim_ms = 0;
	logo_anim_frac = 0.0F;
	s_update_modal_open = false;
	s_update_modal_focus = UM_BTN_SECONDARY;
	s_modal_focus = (struct gutil_menu_focus) {0};
	s_modal_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	s_update_notice_focused = false;
	title_load_splash();
}

/* ---- Tutorial world (ui-build-1026 T03) ----------------------------------
 *
 * The row opens the SHIPPED world (tools/tutorial_world/build_tutorial.py,
 * staged by tools/make_release.sh as saves/CavEX Tutorial/) through the
 * SAME load the Load tab's Play world issues: client creative armed from
 * level.dat, loading_reason_begin(LOAD_SAVE), then the asyncsnd world-entry
 * gate, which sends SRPC_LOAD_WORLD and shows the loading screen. No new
 * tutorial screen or curriculum: the world's own signs and chests teach.
 *
 * RESUME, NOT A FRESH COPY (decided here, T03): the row resumes whatever is
 * in that folder, i.e. the player's tutorial progress. A Wii U-style fresh
 * copy needs a safe directory copy on the SD card, and none exists yet --
 * world_copy.c is ui-build-1026 T07/T08, still unwritten -- so a copy here
 * would be a second, untested copier on the save path. Resume is also what
 * the release notes already promise (docs/release-install.md 3a: progress
 * lives in that folder; a newer release zip replaces it). Revisit once
 * T07/T08's copier is proven.
 *
 * A folder without level.dat is "not on this card": an honest dialog says so
 * and offers Play game (the ordinary world list) or Back -- never a dead row.
 * A Beta-format world that would need the convert notice is not loaded from
 * here; it opens the Load tab with the tutorial selected, so the notice the
 * Load tab owns still asks first (the shipped world is CaveWii save version
 * 5 and never takes this branch). */
static void title_tutorial_missing_answer(bool yes) {
	if(yes) {
		play_session_enter_fresh();
		screen_set(&screen_select_world);
	} else {
		screen_set(&screen_title);
	}
}

/* UI card 04: card 01's typed "Are you sure?" card (bA-astra-confirm-delete
 * pattern): a short title, the subject it is about, one plain consequence
 * line, then Play game | Back opening on Back. NOT destructive: neither
 * answer loses data (Play game opens the ordinary world list, Back returns
 * here). The words are proposed for the maintainer to sign. */
static void title_tutorial_explain(const char* title, const char* consequence) {
	struct screen_confirm_spec spec = {
		.title = title,
		.subject = SCREEN_TITLE_TUTORIAL_DIR,
		.consequence = consequence,
		.yes_label = "Play game",
		.no_label = "Back",
		.safe_answer = SCREEN_CONFIRM_ANSWER_NO,
		.cb = title_tutorial_missing_answer,
		.destructive = false,
	};
	screen_confirm_setup_subject(&spec);
	screen_set(&screen_confirm);
}

static const char* title_tutorial_path(char* out, size_t cap) {
	const char* saves
		= config_read_string(&gstate.config_user, "paths.worlds", "saves");
	const char* directory = SCREEN_TITLE_TUTORIAL_DIR;
	int n = snprintf(out, cap, "%s/%s", saves, directory);
	if(n <= 0 || (size_t)n >= cap)
		return NULL;
	/* 0.1.0 cards retain the old folder. Prefer the new release's world;
	 * an existing but unreadable new world must not resume the old one. */
	struct stat st;
	if(stat(out, &st) != 0 && errno == ENOENT) {
		directory = SCREEN_TITLE_TUTORIAL_LEGACY_DIR;
		n = snprintf(out, cap, "%s/%s", saves, directory);
		if(n <= 0 || (size_t)n >= cap)
			return NULL;
	}
	return directory;
}

static bool title_tutorial_present(const char* path) {
	char probe[600];
	int n = snprintf(probe, sizeof(probe), "%s/level.dat", path);
	if(n <= 0 || (size_t)n >= sizeof(probe))
		return false;
	FILE* f = fopen(probe, "rb");
	if(!f)
		return false;
	fclose(f);
	return true;
}

static void title_start_tutorial(void) {
	char path[512] = {0};
	const char* directory = title_tutorial_path(path, sizeof(path));
	if(!directory || !title_tutorial_present(path)) {
		fprintf(stderr, "[title] tutorial world not found: %s/level.dat\n",
				path);
		title_tutorial_explain("Tutorial not found",
							   "Reinstall CavEX to get it back.");
		return;
	}
	/* A fresh Play session that REMEMBERS the tutorial, so a Back or a failed
	 * load returns to the Load tab with it selected. */
	play_session_enter_fresh();
	(void)play_session_remember_world(directory);

	/* The Load tab's creative arming (sworld_arm_client_creative): always
	 * assigned, so a creative world cannot leak its mode into this one. */
	gstate.config_creative = false;
	bool needs_convert = false;
	string_t probe;
	string_init_set_str(probe, path);
	struct level_archive la;
	if(level_archive_create(&la, probe)) {
		gstate.config_creative = level_archive_is_creative(&la);
		needs_convert = import_convert_notice_needed(&la);
		level_archive_destroy(&la);
	}
	string_clear(probe);
	if(needs_convert) {
		screen_set(&screen_select_world);
		return;
	}

	loading_reason_begin(0, LOAD_SAVE);
	if(!loading_notice_gate_load_world(path, &screen_select_world)) {
		loading_reason_end(0);
		fprintf(stderr, "[title] tutorial world load request refused: %s\n",
				path);
		title_tutorial_explain("Tutorial didn't start",
							   "Try it again from Play game.");
	}
}

static void title_activate(int idx) {
	if(!title_button_enabled(idx))
		return;
	/* Beta plays "random.click" 1.0F/1.0F for an enabled button BEFORE the
	 * action runs [740c583: GuiScreen.mouseClicked:57-59]. */
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	switch(idx) {
		case TB_PLAY:
			/* FRESH ENTRY (GATE3-PLAY-PLAN.md item 5): the title is the ONE
			 * reset point of the retained Play session -- world identity,
			 * remembered server and draft go, the Load tab is selected -- and
			 * then the Load tab (Select World) opens. Tab switches inside the
			 * session resume; only this row starts over. */
			play_session_enter_fresh();
			screen_set(&screen_select_world);
			break;
		case TB_TUTORIAL: title_start_tutorial(); break;
		case TB_PACKS: /* id 3 -> GuiTexturePacks */
			screen_texturepacks_set_return(&screen_title);
			screen_set(&screen_texturepacks);
			break;
		case TB_OPTIONS: /* id 0 -> GuiOptions */
			screen_options_set_return(&screen_title);
			screen_set(&screen_options);
			break;
		case TB_QUIT: /* id 4 -> mc.shutdown() */
			gstate.quit = true;
			break;
		default: break;
	}
}

/* The row the SPRITE rests on, enabled or not (all are, today) -- a disabled
 * one would still be a hover, because ruling 2 makes it CONSUME the press
 * rather than fall through to whatever is selected. GUTIL_MENU_TARGET_NONE
 * when the pointer is absent or resting on no row at all. Same rect as the
 * render. */
static int title_pointer_button(void) {
	if(!pointer_available)
		return GUTIL_MENU_TARGET_NONE;
	for(int k = 0; k < TB_COUNT; k++) {
		struct fep_rect r = title_row_rect(gfx_width(), gfx_height(), k);
		if(fep_rect_hit(r, pointer_x, pointer_y))
			return k;
	}
	return GUTIL_MENU_TARGET_NONE;
}

static float menu_motion_time;

#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
static struct fep_rect title_update_row_rect(int width, int height) {
	struct title_canvas c = title_canvas_of(width, height);
	return fep_rect(tt_x(&c, TT_ROW_X), tt_d(&c, 368), tt_d(&c, TT_ROW_W),
					tt_d(&c, TT_ROW_H));
}

/* 10x10 download arrow bitmap (2x2 canvas px cells = 20x20), drawn as 6
 * contiguous spans: shadow pass at (+2, +2) in #202020, then body in (r,g,b).
 * When `hop` is true, rows 0..6 move down +2 canvas px; the tray (rows 8..9)
 * stays put. */
static void title_draw_update_arrow(const struct title_canvas* c, int px,
									int py, uint8_t r, uint8_t g, uint8_t b,
									bool hop) {
	static const struct {
		int col, row, w, h;
		bool hops;
	} spans[6] = {
		{3, 0, 4, 3, true},
		{1, 3, 8, 1, true},
		{2, 4, 6, 1, true},
		{3, 5, 4, 1, true},
		{4, 6, 2, 1, true},
		{0, 8, 10, 2, false},
	};
	for(int pass = 0; pass < 2; pass++) {
		int ox = pass == 0 ? 2 : 0;
		int oy = pass == 0 ? 2 : 0;
		uint8_t cr = pass == 0 ? 0x20 : r;
		uint8_t cg = pass == 0 ? 0x20 : g;
		uint8_t cb = pass == 0 ? 0x20 : b;
		for(int i = 0; i < 6; i++) {
			int dy = (hop && spans[i].hops) ? 2 : 0;
			int x0 = px + tt_d(c, spans[i].col * 2 + ox);
			int x1 = px + tt_d(c, (spans[i].col + spans[i].w) * 2 + ox);
			int y0 = py + tt_d(c, spans[i].row * 2 + dy + oy);
			int y1 = py + tt_d(c, (spans[i].row + spans[i].h) * 2 + dy + oy);
			fep_fill(fep_rect(x0, y0, x1 - x0, y1 - y0), cr, cg, cb, 0xFF);
		}
	}
}

/* Word-wrap `src` on ASCII spaces to fit `max_px` at `font`. Writes up to
 * `cap_lines` lines into `out[i][line_cap]`. Returns total line count needed
 * (may exceed `cap_lines` so callers can detect overflow before drawing). */
static int title_wrap_lines(const char* src, int font, int max_px,
							char out[][96], int cap_lines) {
	int count = 0;
	char cur[96] = {0};
	size_t cur_len = 0;
	const char* p = src ? src : "";
	while(*p == ' ')
		p++;
	while(*p) {
		const char* ws = p;
		while(*p && *p != ' ')
			p++;
		size_t wlen = (size_t)(p - ws);
		while(*p == ' ')
			p++;
		if(wlen == 0)
			continue;
		if(wlen >= sizeof(cur))
			wlen = sizeof(cur) - 1u;

		char cand[96];
		size_t cand_len = 0;
		if(cur_len > 0) {
			if(cur_len + 1u + wlen < sizeof(cand)) {
				memcpy(cand, cur, cur_len);
				cand[cur_len] = ' ';
				memcpy(cand + cur_len + 1u, ws, wlen);
				cand_len = cur_len + 1u + wlen;
				cand[cand_len] = '\0';
			} else {
				cand_len = 0; /* force flush of current line */
			}
		} else {
			memcpy(cand, ws, wlen);
			cand_len = wlen;
			cand[cand_len] = '\0';
		}

		if(cur_len > 0 && cand_len > 0
		   && gutil_font_width(cand, font) <= max_px) {
			memcpy(cur, cand, cand_len + 1u);
			cur_len = cand_len;
		} else if(cur_len == 0) {
			memcpy(cur, cand, cand_len + 1u);
			cur_len = cand_len;
		} else {
			if(count < cap_lines)
				memcpy(out[count], cur, cur_len + 1u);
			count++;
			memcpy(cur, ws, wlen);
			cur[wlen] = '\0';
			cur_len = wlen;
		}
	}
	if(cur_len > 0) {
		if(count < cap_lines)
			memcpy(out[count], cur, cur_len + 1u);
		count++;
	}
	return count;
}

struct title_modal_info {
	bool two_btns;
	bool can_start;
	bool busy_cancel;
	bool installing;
	bool can_close;
	bool done_dismiss;
	bool done_restart;
	bool has_bar;
	bool left_arrow;
	const char* left_label;
	const char* right_label;
	const char* hint_back_label;
};

static struct title_modal_info
title_update_modal_info(const struct update_apply_progress* prog) {
	struct title_modal_info info;
	memset(&info, 0, sizeof(info));
	bool apply_avail = update_apply_available();
	switch(prog->state) {
		case UPDATE_APPLY_DOWNLOADING:
		case UPDATE_APPLY_VERIFYING:
			info.busy_cancel = true;
			info.has_bar = true;
			info.right_label = "Cancel";
			info.hint_back_label = "Cancel";
			break;
		case UPDATE_APPLY_INSTALLING:
			info.installing = true;
			info.has_bar = true;
			info.right_label = "Please wait";
			info.hint_back_label = NULL;
			break;
		case UPDATE_APPLY_DONE_RESTART:
			info.can_close = true;
			info.done_dismiss = true;
			if(wii_self_restart_supported()) {
				info.done_restart = true;
				info.right_label = "Restart now";
				info.hint_back_label = "Later";
			} else {
				info.right_label = "OK";
				info.hint_back_label = "Close";
			}
			break;
		case UPDATE_APPLY_ERR_NET:
		case UPDATE_APPLY_ERR_HASH:
		case UPDATE_APPLY_ERR_SIG:
		case UPDATE_APPLY_ERR_IO:
			info.can_close = true;
			if(apply_avail) {
				info.two_btns = true;
				info.can_start = true;
				info.left_arrow = true;
				info.left_label = "Try again";
				info.right_label = "Later";
				info.hint_back_label = "Later";
			} else {
				info.right_label = "Close";
				info.hint_back_label = "Close";
			}
			break;
		case UPDATE_APPLY_ERR_UNAVAILABLE:
			info.can_close = true;
			info.right_label = "Close";
			info.hint_back_label = "Close";
			break;
		case UPDATE_APPLY_IDLE:
		case UPDATE_APPLY_CANCELLED:
		default:
			info.can_close = true;
			if(apply_avail) {
				info.two_btns = true;
				info.can_start = true;
				info.left_arrow = true;
				info.left_label = "Update now";
				info.right_label = "Later";
				info.hint_back_label = "Later";
			} else {
				info.right_label = "Close";
				info.hint_back_label = "Close";
			}
			break;
	}
	return info;
}

static struct fep_rect title_update_modal_btn_rect(int width, int height,
												   bool two_btns, int btn) {
	struct title_canvas c = title_canvas_of(width, height);
	if(!two_btns)
		return fep_rect(tt_x(&c, 208), tt_d(&c, 358), tt_d(&c, 224),
						tt_d(&c, 40));
	int x = (btn == UM_BTN_PRIMARY) ? 58 : 358;
	return fep_rect(tt_x(&c, x), tt_d(&c, 358), tt_d(&c, 224), tt_d(&c, 40));
}

static void title_update_modal_open_now(void) {
	s_update_modal_open = true;
	s_modal_state_ms = 0;
	/* Always default to safe secondary answer ("Later"/"Close"). */
	s_update_modal_focus = UM_BTN_SECONDARY;
	s_modal_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	s_modal_focus = (struct gutil_menu_focus) {0};
	if(pointer_available)
		(void)gutil_menu_pointer_focus(&s_modal_focus, true, pointer_x,
									   pointer_y, true);
}

static void title_update_modal_close(bool done_dismiss) {
	s_update_modal_open = false;
	s_modal_focus = (struct gutil_menu_focus) {0};
	s_modal_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	if(done_dismiss) {
		update_notice_clear();
		update_apply_reset_progress();
		s_update_notice_focused = false;
		s_update_found_version[0] = '\0';
		s_update_last_prog_state = UPDATE_APPLY_IDLE;
		selected = TB_PLAY;
		title_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	} else {
		/* Closing with Later/Close clears terminal error/cancelled status so
		 * re-opening returns to the release notes, and puts focus back on the
		 * update row. */
		struct update_apply_progress prog;
		update_apply_get_progress(&prog);
		if(prog.state == UPDATE_APPLY_CANCELLED
		   || prog.state >= UPDATE_APPLY_ERR_NET) {
			update_apply_reset_progress();
			s_update_last_prog_state = UPDATE_APPLY_IDLE;
		}
		s_update_notice_focused = true;
		if(pointer_available)
			(void)gutil_menu_pointer_focus(&focus, true, pointer_x, pointer_y,
										   true);
	}
}

static void title_update_poll_transitions(void) {
	struct update_apply_progress prog;
	update_apply_get_progress(&prog);
	enum update_apply_state prev = s_update_last_prog_state;
	if(prog.state != prev) {
		s_update_last_prog_state = prog.state;
		s_modal_state_ms = 0;
		struct title_modal_info info = title_update_modal_info(&prog);
		if(info.two_btns) {
			s_update_modal_focus = UM_BTN_SECONDARY;
			s_modal_origin = GUTIL_MENU_ORIGIN_DEFAULT;
			s_modal_focus = (struct gutil_menu_focus) {0};
			if(pointer_available)
				(void)gutil_menu_pointer_focus(&s_modal_focus, true, pointer_x,
											   pointer_y, true);
		}
		if(prog.state == UPDATE_APPLY_DONE_RESTART) {
			audio_play_ui(SOUND_MENU_SELECT, 1.0F, 1.0F);
		} else if(prog.state >= UPDATE_APPLY_ERR_NET
				  && prev < UPDATE_APPLY_ERR_NET) {
			audio_play_ui(SOUND_MENU_ATTENTION, 1.0F, 1.0F);
		}
	}
}

static void title_update_modal_step(void) {
	struct update_apply_progress prog;
	update_apply_get_progress(&prog);
	struct title_modal_info info = title_update_modal_info(&prog);

	if(!info.two_btns)
		s_update_modal_focus = UM_BTN_SECONDARY;

	if(info.installing)
		return; /* A and B do nothing while installing */

	bool navigating = input_pressed(IB_GUI_LEFT) || input_pressed(IB_GUI_RIGHT)
		|| input_pressed(IB_GUI_UP) || input_pressed(IB_GUI_DOWN);
	bool ptr_owner = gutil_menu_pointer_focus(&s_modal_focus, pointer_available,
											  pointer_x, pointer_y, navigating);

	int hovered = GUTIL_MENU_TARGET_NONE;
	bool hovered_enabled = false;
	if(pointer_available) {
		int gw = gfx_width();
		int gh = gfx_height();
		if(info.two_btns
		   && fep_rect_hit(title_update_modal_btn_rect(gw, gh, true,
													   UM_BTN_PRIMARY),
						   pointer_x, pointer_y)) {
			hovered = UM_BTN_PRIMARY;
			hovered_enabled = info.can_start;
		} else if(fep_rect_hit(title_update_modal_btn_rect(gw, gh,
														   info.two_btns,
														   UM_BTN_SECONDARY),
							   pointer_x, pointer_y)) {
			hovered = UM_BTN_SECONDARY;
			hovered_enabled = info.can_close || info.busy_cancel;
		}
	}

	if(ptr_owner && hovered_enabled) {
		s_update_modal_focus = hovered;
		s_modal_origin = GUTIL_MENU_ORIGIN_POINTER;
	}

	if(navigating) {
		if(info.two_btns && info.can_close) {
			s_update_modal_focus = (s_update_modal_focus == UM_BTN_PRIMARY)
				? UM_BTN_SECONDARY
				: UM_BTN_PRIMARY;
		} else {
			s_update_modal_focus = UM_BTN_SECONDARY;
		}
		s_modal_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}

	bool activate_pressed = input_pressed(IB_GUI_CLICK);
	bool selected_enabled = (s_update_modal_focus == UM_BTN_PRIMARY)
		? info.can_start
		: (info.can_close || info.busy_cancel);
	struct gutil_menu_decision decision
		= gutil_menu_activate_decide((struct gutil_menu_activate_state) {
			.pressed = activate_pressed,
			.navigated = navigating,
			.pointer_valid = pointer_available,
			.selection_origin = s_modal_origin,
			.hovered = hovered,
			.hovered_enabled = hovered_enabled,
			.selected = s_update_modal_focus,
			.selected_enabled = selected_enabled,
			.selected_destructive = false,
		});
	if(decision.action == GUTIL_MENU_FOCUS_ONLY)
		s_update_modal_focus = decision.selected;
	s_modal_origin = decision.selection_origin;
	if(decision.action == GUTIL_MENU_ACTIVATE) {
		if(decision.target == UM_BTN_PRIMARY && info.can_start) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			(void)update_apply_request_start();
			s_update_modal_focus = UM_BTN_SECONDARY;
			s_modal_origin = GUTIL_MENU_ORIGIN_DEFAULT;
		} else if(decision.target == UM_BTN_SECONDARY && info.busy_cancel) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			update_apply_request_cancel();
		} else if(decision.target == UM_BTN_SECONDARY && info.can_close) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			title_update_modal_close(info.done_dismiss);
			if(info.done_restart) {
				gstate.restart_after_update = true;
				gstate.quit = true;
			}
		}
		return;
	}
	if(activate_pressed)
		return; /* R-C: consumed activate must not also trigger Back */

	if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME)) {
		if(info.busy_cancel) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			update_apply_request_cancel();
		} else if(info.can_close) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			title_update_modal_close(info.done_dismiss);
		}
	}
}

static void title_draw_modal_button(const struct title_canvas* c,
									struct fep_rect r, const char* label,
									bool enabled, bool focused,
									bool with_arrow) {
	fep_widget(r, focused);
	int border = tt_d(c, 1);
	fep_outline(r, border > 0 ? border : 1, 0x00, 0x00, 0x00, 0x60);
	if(focused)
		fep_outline(r, GFX_GUI_SCALE, 0xFF, 0xFF, 0xA0, 0xFF);
	if(!enabled)
		fep_fill(r, 0, 0, 0, 0x70);

	int font = tt_d(c, TT_ROW_FONT);
	if(font < 1)
		font = 1;
	uint8_t ir = enabled ? (focused ? 0xFF : 0xF4) : 0xA0;
	uint8_t ig = enabled ? (focused ? 0xFF : 0xF4) : 0xA0;
	uint8_t ib = enabled ? (focused ? 0xA0 : 0xED) : 0xA0;
	int tw = gutil_font_width(label, font);
	if(with_arrow) {
		int aw = tt_d(c, 20);
		int gap = tt_d(c, 10);
		int gw = aw + gap + tw;
		int x0 = r.x + (r.w - gw) / 2;
		title_draw_update_arrow(c, x0, r.y + tt_d(c, 10), 0xFF, 0xFF,
								focused ? 0xA0 : 0x00, false);
		gutil_text_rgb(x0 + aw + gap, r.y + (r.h - font) / 2, label, font, true,
					   ir, ig, ib);
	} else {
		gutil_text_rgb(r.x + (r.w - tw) / 2, r.y + (r.h - font) / 2, label,
					   font, true, ir, ig, ib);
	}
}

static void title_draw_update_modal_hints(const struct title_canvas* c,
										  const struct title_modal_info* info) {
	if(info->installing || !info->hint_back_label)
		return;
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	struct gutil_hint_item items[3];
	int count = 0;
	if(info->two_btns) {
		bool one = prompts.glyphs[IB_GUI_LEFT] == prompts.glyphs[IB_GUI_RIGHT];
		items[count++] = (struct gutil_hint_item) {
			{IB_GUI_LEFT, IB_GUI_RIGHT}, one ? 1 : 2, "Move", 3, false};
	}
	items[count++] = (struct gutil_hint_item) {
		{IB_GUI_CLICK}, 1, "Select", 2, false};
	items[count++] = (struct gutil_hint_item) {
		{IB_INVENTORY}, 1, info->hint_back_label, 1, true};
	struct gutil_hint_row row;
	if(gutil_hint_row_layout(&prompts, tt_x(c, 0), 0, tt_d(c, 640),
							 tt_d(c, 480), false, GUTIL_HINT_ALIGN_CENTRE,
							 items, count, &row))
		gutil_hint_row_draw(&row);
}

static void title_draw_update_modal(const struct title_canvas* c) {
	char upd_ver[UPDATE_VERSION_STR_MAX];
	if(!update_notice_available(upd_ver, sizeof(upd_ver)))
		return;
	struct update_manifest manifest;
	bool has_manifest = update_notice_get_manifest(&manifest);
	struct update_apply_progress prog;
	update_apply_get_progress(&prog);
	struct title_modal_info info = title_update_modal_info(&prog);

	const char* old_ver = CW_APP_VERSION;
	int font = tt_d(c, TT_ROW_FONT);
	if(font < 1)
		font = 1;

	/* Dim whole screen (black, alpha 150) then pack panel (48, 56, 544, 352). */
	fep_fill(fep_rect(0, 0, gfx_width(), gfx_height()), 0, 0, 0, 150);
	struct gutil_button_bounds panel = {
		tt_x(c, 48), tt_d(c, 56), tt_d(c, 544), tt_d(c, 352)};
	gutil_light_card(&panel);

	/* ---- Title well: (58, 66, 524, 32) ---- */
	struct gutil_button_bounds title_well = {
		tt_x(c, 58), tt_d(c, 66), tt_d(c, 524), tt_d(c, 32)};
	gutil_well(&title_well);

	bool is_err = (prog.state >= UPDATE_APPLY_ERR_NET);
	bool is_done = (prog.state == UPDATE_APPLY_DONE_RESTART);
	bool is_busy = info.has_bar;
	uint8_t ar = is_done ? 0x80 : 0xFF;
	uint8_t ag = is_err ? 0x80 : 0xFF;
	uint8_t ab = (is_done || is_err) ? 0x80 : 0x00;
	bool title_hop = is_busy && (((s_modal_state_ms / 400u) % 2u) != 0u);
	title_draw_update_arrow(c, tt_x(c, 68), tt_d(c, 72), ar, ag, ab, title_hop);

	char title_str[64];
	char right_str[64];
	if(is_done) {
		snprintf(title_str, sizeof(title_str), "Update installed");
		snprintf(right_str, sizeof(right_str), "You now have %s", upd_ver);
	} else if(is_err) {
		snprintf(title_str, sizeof(title_str), "Update failed");
		snprintf(right_str, sizeof(right_str), "You have %s", old_ver);
	} else if(is_busy) {
		snprintf(title_str, sizeof(title_str), "Updating to %s", upd_ver);
		snprintf(right_str, sizeof(right_str), "You have %s", old_ver);
	} else {
		snprintf(title_str, sizeof(title_str), "Update to %s", upd_ver);
		snprintf(right_str, sizeof(right_str), "You have %s", old_ver);
	}
	gutil_text_rgb(tt_x(c, 98), tt_d(c, 75), title_str, font, true, 0xFF, 0xFF,
				   0xFF);
	int rw = gutil_font_width(right_str, font);
	gutil_text_rgb(tt_x(c, 570) - rw, tt_d(c, 75), right_str, font, true, 0xD6,
				   0xD6, 0xD6);

	/* ---- Notes well: (58, 104, 524, 164 while bar shows else 186) ---- */
	int notes_h = is_busy ? 164 : 186;
	struct gutil_button_bounds notes_well = {
		tt_x(c, 58), tt_d(c, 104), tt_d(c, 524), tt_d(c, notes_h)};
	gutil_well(&notes_well);

	bool show_notes = (prog.state == UPDATE_APPLY_IDLE
					   || prog.state == UPDATE_APPLY_CANCELLED);
	bool is_waiting = (prog.state == UPDATE_APPLY_DOWNLOADING
					   && prog.bytes_done == 0
					   && strstr(prog.message, "Waiting") != NULL);
	bool is_connecting = (prog.state == UPDATE_APPLY_DOWNLOADING
						  && prog.bytes_done == 0 && !is_waiting);

	if(show_notes) {
		int lines_drawn = 0;
		if(has_manifest && manifest.changelog_count > 0) {
			int line_y = 104 + 12;
			int wrap_w = tt_d(c, 478);
			for(uint8_t i = 0;
				i < manifest.changelog_count && i < UPDATE_MAX_SUMMARY_LINES;
				i++) {
				const char* note = manifest.changelog[i];
				if(note[0] == '-' && note[1] == ' ')
					note += 2;
				char wrapped[7][96];
				int nlines = title_wrap_lines(note, font, wrap_w, wrapped, 6);
				if(nlines <= 0)
					continue;
				if(lines_drawn + nlines > 6)
					break; /* Never draw a partial note or "..." mid-list */
				fep_fill(fep_rect(tt_x(c, 74), tt_d(c, line_y + 7), tt_d(c, 6),
								  tt_d(c, 6)),
						 0x40, 0x40, 0x00, 0xFF);
				fep_fill(fep_rect(tt_x(c, 72), tt_d(c, line_y + 5), tt_d(c, 6),
								  tt_d(c, 6)),
						 0xFF, 0xFF, 0x00, 0xFF);
				for(int l = 0; l < nlines; l++) {
					char fit[96];
					fep_text_fit(fit, sizeof(fit), wrapped[l], font, wrap_w);
					gutil_text_rgb(tt_x(c, 88), tt_d(c, line_y), fit, font,
								   true, 0xFF, 0xFF, 0xFF);
					line_y += 24;
					lines_drawn++;
				}
			}
		}
		if(lines_drawn == 0) {
			const char* fallback = "A newer CavEX is ready.";
			int fw = gutil_font_width(fallback, font);
			gutil_text_rgb(tt_x(c, 320) - fw / 2, tt_d(c, 104 + 36), fallback,
						   font, true, 0xFF, 0xFF, 0xFF);
		}
	} else {
		const char* head = "";
		char body0[128] = {0};
		const char* body1 = NULL;
		if(is_waiting || is_connecting) {
			head = "Getting ready.";
			snprintf(body0, sizeof(body0),
					 "Your worlds and settings are not touched.");
		} else if(prog.state == UPDATE_APPLY_DOWNLOADING) {
			head = "Step 1 of 3: Download";
			snprintf(body0, sizeof(body0),
					 "Your worlds and settings are not touched.");
			body1 = "You can cancel at any time.";
		} else if(prog.state == UPDATE_APPLY_VERIFYING) {
			head = "Step 2 of 3: Check";
			snprintf(body0, sizeof(body0),
					 "Making sure the download is the real one.");
		} else if(prog.state == UPDATE_APPLY_INSTALLING) {
			head = "Step 3 of 3: Install";
			snprintf(body0, sizeof(body0),
					 "Do not turn off the Wii or take out the SD card.");
		} else if(prog.state == UPDATE_APPLY_DONE_RESTART) {
			head = "All done!";
			if(info.done_restart) {
				snprintf(body0, sizeof(body0),
						 "Restart now to play the new version.");
			} else {
				snprintf(body0, sizeof(body0),
						 "Quit and start CavEX again to play the new version.");
			}
		} else if(prog.state == UPDATE_APPLY_ERR_NET) {
			head = "Nothing changed.";
			snprintf(body0, sizeof(body0),
					 "You are still on %s. Check the Wii's internet and try "
					 "again.",
					 old_ver);
		} else if(prog.state == UPDATE_APPLY_ERR_HASH
				  || prog.state == UPDATE_APPLY_ERR_SIG) {
			head = "Nothing changed.";
			snprintf(body0, sizeof(body0),
					 "You are still on %s. The file was thrown away. You can "
					 "try again.",
					 old_ver);
		} else if(prog.state == UPDATE_APPLY_ERR_IO) {
			head = "Nothing changed.";
			snprintf(body0, sizeof(body0),
					 "You are still on %s. Check the SD card is not locked or "
					 "full.",
					 old_ver);
		} else {
			head = "Nothing changed.";
			snprintf(body0, sizeof(body0), "You are still on %s.", old_ver);
		}
		int cy = 104 + 36;
		if(head[0]) {
			int hw = gutil_font_width(head, font);
			gutil_text_rgb(tt_x(c, 320) - hw / 2, tt_d(c, cy), head, font, true,
						   0xFF, 0xFF, 0xFF);
			cy += 32;
		}
		const char* paras[2] = {body0, body1};
		int body_max = tt_d(c, 500);
		for(int p = 0; p < 2; p++) {
			if(!paras[p] || !paras[p][0])
				continue;
			char lines[4][96];
			int nl = title_wrap_lines(paras[p], font, body_max, lines, 4);
			if(nl > 4)
				nl = 4;
			for(int l = 0; l < nl; l++) {
				int lw = gutil_font_width(lines[l], font);
				gutil_text_rgb(tt_x(c, 320) - lw / 2, tt_d(c, cy), lines[l],
							   font, true, 0xD6, 0xD6, 0xD6);
				cy += 24;
			}
		}
	}

	/* ---- Status well: (58, 104 + notes_h + 6, 524, 28) ---- */
	int status_y = 104 + notes_h + 6;
	struct gutil_button_bounds status_well = {
		tt_x(c, 58), tt_d(c, status_y), tt_d(c, 524), tt_d(c, 28)};
	gutil_well(&status_well);

	char status_str[96] = {0};
	uint8_t sr = 0xFF, sg = 0xFF, sb = 0xFF;
	if(prog.state == UPDATE_APPLY_IDLE) {
		sr = sg = sb = 0xC8;
		if(has_manifest
		   && (manifest.manual_only || manifest.manual_update_required)) {
			snprintf(status_str, sizeof(status_str),
					 "Use a computer to put it on the SD card.");
		} else if(!update_apply_available()) {
			snprintf(status_str, sizeof(status_str),
					 "This copy can't update itself. Use a computer.");
		} else if(has_manifest && manifest.dol_size > 0) {
			double mb = (double)manifest.dol_size / 1048576.0;
			snprintf(status_str, sizeof(status_str),
					 "%.1f MB. Your worlds stay safe.", mb);
		} else {
			snprintf(status_str, sizeof(status_str), "Your worlds stay safe.");
		}
	} else if(prog.state == UPDATE_APPLY_CANCELLED) {
		snprintf(status_str, sizeof(status_str),
				 "Update cancelled. Nothing changed.");
	} else if(is_waiting) {
		snprintf(status_str, sizeof(status_str),
				 "Waiting for the Wii network...");
	} else if(is_connecting) {
		snprintf(status_str, sizeof(status_str),
				 "Connecting to the update server...");
	} else if(prog.state == UPDATE_APPLY_DOWNLOADING) {
		double done_mb = (double)prog.bytes_done / 1048576.0;
		if(prog.bytes_total > 0) {
			double tot_mb = (double)prog.bytes_total / 1048576.0;
			snprintf(status_str, sizeof(status_str),
					 "Downloading...  %.1f of %.1f MB", done_mb, tot_mb);
		} else {
			snprintf(status_str, sizeof(status_str),
					 "Downloading...  %.1f MB so far", done_mb);
		}
	} else if(prog.state == UPDATE_APPLY_VERIFYING) {
		snprintf(status_str, sizeof(status_str), "Checking the download...");
	} else if(prog.state == UPDATE_APPLY_INSTALLING) {
		snprintf(status_str, sizeof(status_str),
				 "Installing... a few seconds.");
	} else if(prog.state == UPDATE_APPLY_DONE_RESTART) {
		sr = 0x80;
		sg = 0xFF;
		sb = 0x80;
		snprintf(status_str, sizeof(status_str), "Installed %s.", upd_ver);
	} else {
		sr = 0xFF;
		sg = 0x80;
		sb = 0x80;
		if(prog.state == UPDATE_APPLY_ERR_NET)
			snprintf(status_str, sizeof(status_str),
					 "Could not reach the update server.");
		else if(prog.state == UPDATE_APPLY_ERR_HASH
				|| prog.state == UPDATE_APPLY_ERR_SIG)
			snprintf(status_str, sizeof(status_str),
					 "The download was damaged.");
		else if(prog.state == UPDATE_APPLY_ERR_IO)
			snprintf(status_str, sizeof(status_str),
					 "Could not write to the SD card.");
		else
			snprintf(status_str, sizeof(status_str),
					 "This copy can't update itself. Use a computer.");
	}
	char status_fit[96];
	fep_text_fit(status_fit, sizeof(status_fit), status_str, font,
				 tt_d(c, 500));
	int stw = gutil_font_width(status_fit, font);
	gutil_text_rgb(tt_x(c, 320) - stw / 2, tt_d(c, status_y + 7), status_fit,
				   font, true, sr, sg, sb);

	/* ---- Progress bar (only while busy): (58, status_y + 34, 524, 14) ---- */
	if(is_busy) {
		int bar_y = status_y + 34;
		fep_fill(fep_rect(tt_x(c, 58), tt_d(c, bar_y), tt_d(c, 524),
						  tt_d(c, 14)),
				 0, 0, 0, 0xFF);
		int tx = tt_x(c, 60);
		int ty = tt_d(c, bar_y + 2);
		int tw = tt_d(c, 520);
		int th = tt_d(c, 10);
		fep_fill(fep_rect(tx, ty, tw, th), 0x50, 0x50, 0x50, 0xFF);
		if(prog.state == UPDATE_APPLY_DOWNLOADING && prog.bytes_done > 0
		   && prog.bytes_total > 0) {
			uint32_t done = prog.bytes_done;
			if(done > prog.bytes_total)
				done = prog.bytes_total;
			int fill_w = (int)((uint64_t)tw * (uint64_t)done
							   / (uint64_t)prog.bytes_total);
			if(fill_w < 1 && tw > 0)
				fill_w = 1;
			if(fill_w > 0)
				fep_fill(fep_rect(tx, ty, fill_w, th), 0x80, 0xFF, 0x80, 0xFF);
		} else {
			int blk = tw / 4;
			if(blk < 1)
				blk = 1;
			uint32_t phase = s_modal_state_ms % 1500u;
			int at = (int)((uint64_t)phase * (uint64_t)(tw + blk) / 1500u)
				- blk;
			int a = at < 0 ? 0 : at;
			int b = (at + blk) > tw ? tw : (at + blk);
			if(b > a)
				fep_fill(fep_rect(tx + a, ty, b - a, th), 0x80, 0xFF, 0x80,
						 0xFF);
		}
	}

	/* ---- Buttons: y=358, 224x40 ---- */
	if(info.two_btns) {
		struct fep_rect r0
			= title_update_modal_btn_rect(gfx_width(), gfx_height(), true,
										  UM_BTN_PRIMARY);
		struct fep_rect r1
			= title_update_modal_btn_rect(gfx_width(), gfx_height(), true,
										  UM_BTN_SECONDARY);
		title_draw_modal_button(c, r0, info.left_label, true,
								s_update_modal_focus == UM_BTN_PRIMARY,
								info.left_arrow);
		title_draw_modal_button(c, r1, info.right_label, true,
								s_update_modal_focus == UM_BTN_SECONDARY,
								false);
	} else {
		struct fep_rect r1
			= title_update_modal_btn_rect(gfx_width(), gfx_height(), false,
										  UM_BTN_SECONDARY);
		bool en = !info.installing;
		title_draw_modal_button(c, r1, info.right_label, en,
								en && s_update_modal_focus == UM_BTN_SECONDARY,
								false);
	}

	title_draw_update_modal_hints(c, &info);
}

static void title_draw_update_row(const struct title_canvas* c) {
	char upd_ver[UPDATE_VERSION_STR_MAX];
	if(!update_notice_available(upd_ver, sizeof(upd_ver)))
		return;
	struct fep_rect r = title_update_row_rect(gfx_width(), gfx_height());
	bool focused = s_update_notice_focused && !s_update_modal_open;
	fep_widget(r, focused);
	int border = tt_d(c, 1);
	fep_outline(r, border > 0 ? border : 1, 0x00, 0x00, 0x00, 0x60);
	if(focused)
		fep_outline(r, GFX_GUI_SCALE, 0xFF, 0xFF, 0xA0, 0xFF);

	int font = tt_d(c, TT_ROW_FONT);
	if(font < 1)
		font = 1;
	int aw = tt_d(c, 20);
	int gap = tt_d(c, 10);
	char raw[64];
	snprintf(raw, sizeof(raw), "Update to %s", upd_ver);
	char text[64];
	int max_tw = r.w - aw - gap - 2 * GFX_GUI_SCALE;
	fep_text_fit(text, sizeof(text), raw, font, max_tw > 0 ? max_tw : r.w);
	int tw = gutil_font_width(text, font);
	int x0 = r.x + (r.w - (aw + gap + tw)) / 2;

	uint32_t age = s_title_clock_ms - s_update_found_at_ms;
	bool hop = !focused && age < 3000u && (((age / 500u) % 2u) == 0u);
	title_draw_update_arrow(c, x0, r.y + tt_d(c, 10), 0xFF, 0xFF,
							focused ? 0xA0 : 0x00, hop);
	gutil_text_rgb(x0 + aw + gap, r.y + (r.h - font) / 2, text, font, true,
				   focused ? 0xFF : 0xF4, focused ? 0xFF : 0xF4,
				   focused ? 0xA0 : 0xED);
}
#endif

static void screen_title_update(struct screen* s, float dt) {
	if(dt > 0.0F) {
		menu_motion_time = fmodf(menu_motion_time + dt, 128.0F);
		s_title_clock_frac += dt * 1000.0F;
		if(s_title_clock_frac >= 1.0F) {
			uint32_t adv = (uint32_t)s_title_clock_frac;
			s_title_clock_frac -= (float)adv;
			s_title_clock_ms += adv;
			s_modal_state_ms += adv;
		}
	}
	seasonal_logo_anim_advance(&logo_anim_ms, &logo_anim_frac, dt,
							   seasonal_logo_anim_loop_ms(seasonal_current_day_class()));
	(void)s;

	pointer_available = input_pointer(&pointer_x, &pointer_y, &pointer_angle);
	bool has_upd_notice = false;
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
	{
		char upd_ver[UPDATE_VERSION_STR_MAX];
		has_upd_notice = update_notice_available(upd_ver, sizeof(upd_ver));
		if(!has_upd_notice) {
			s_update_modal_open = false;
			s_update_notice_focused = false;
			s_update_found_version[0] = '\0';
			s_update_last_prog_state = UPDATE_APPLY_IDLE;
		} else {
			if(strcmp(upd_ver, s_update_found_version) != 0) {
				snprintf(s_update_found_version, sizeof(s_update_found_version),
						 "%s", upd_ver);
				s_update_found_at_ms = s_title_clock_ms;
				audio_play_ui(SOUND_MENU_ATTENTION, 0.65F, 1.0F);
			}
			title_update_poll_transitions();
			if(s_update_modal_open) {
				title_update_modal_step();
				return;
			}
		}
	}
#endif

	bool nav_up = input_pressed(IB_GUI_UP);
	bool nav_down = input_pressed(IB_GUI_DOWN);
	bool on_split_row = has_upd_notice && !s_update_notice_focused
		&& (selected == TB_OPTIONS || selected == TB_QUIT);
	bool nav_left = on_split_row && input_pressed(IB_GUI_LEFT);
	bool nav_right = on_split_row && input_pressed(IB_GUI_RIGHT);
	bool navigating = nav_up || nav_down || nav_left || nav_right;
	bool pointer_owner = gutil_menu_pointer_focus(&focus, pointer_available,
												  pointer_x, pointer_y,
												  navigating);
	pointer_owns_focus_now = pointer_owner;
	bool hovered_notice = false;
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
	hovered_notice = has_upd_notice && pointer_available
		&& fep_rect_hit(title_update_row_rect(gfx_width(), gfx_height()),
						pointer_x, pointer_y);
#endif
	int hovered = hovered_notice ? TB_UPDATE : title_pointer_button();
	bool hovered_enabled = (hovered == TB_UPDATE)
		? has_upd_notice
		: (hovered != GUTIL_MENU_TARGET_NONE && title_button_enabled(hovered));
	/* The highlight FOLLOWS the sprite while the pointer owns focus -- the
	 * unchanged Options arbitration. A disabled button is not followed onto;
	 * it is simply never a selection. */
	if(pointer_owner && hovered_enabled) {
		if(hovered == TB_UPDATE) {
			s_update_notice_focused = true;
		} else {
			s_update_notice_focused = false;
			selected = hovered;
		}
		title_origin = GUTIL_MENU_ORIGIN_POINTER;
	}
	/* D-pad steps through the ENABLED rows in visual order (a carve-out
	 * addition -- Beta's menu is mouse-only; keyTyped is an empty override).
	 * When an update is known, Options & Quit share row 4 (Left/Right swap,
	 * Up -> Texture Packs, Down -> Update row; Update row Up -> Options,
	 * Down clamped). When no update is known, 5 rows clamped at both ends. */
	if(navigating) {
		if(has_upd_notice) {
			if(s_update_notice_focused) {
				if(nav_up) {
					s_update_notice_focused = false;
					selected = TB_OPTIONS;
				}
			} else if(selected == TB_OPTIONS || selected == TB_QUIT) {
				if(nav_right) {
					selected = TB_QUIT;
				} else if(nav_left) {
					selected = TB_OPTIONS;
				} else if(nav_up) {
					selected = TB_PACKS;
				} else if(nav_down) {
					s_update_notice_focused = true;
				}
			} else {
				if(nav_down) {
					selected = (selected + 1 < TB_COUNT) ? selected + 1
														 : selected;
				} else if(nav_up && selected > 0) {
					selected--;
				}
			}
		} else {
			int dir = nav_down ? 1 : -1;
			int k = selected;
			do
				k += dir;
			while(k >= 0 && k < TB_COUNT && !title_button_enabled(k));
			if(k >= 0 && k < TB_COUNT)
				selected = k;
		}
		title_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}

	/* The ONE activation path on this screen (ruling 2 item 1: a caller must
	 * not fall through to another one). The Update row is target TB_UPDATE so
	 * D-pad/pointer arbitration, mismatch FOCUS_ONLY, D2, and empty-space
	 * safety apply identically across all rows. */
	bool activate_pressed = input_pressed(IB_GUI_CLICK);
	int row_selected = (has_upd_notice && s_update_notice_focused)
		? TB_UPDATE
		: selected;
	bool row_selected_enabled = (row_selected == TB_UPDATE)
		? has_upd_notice
		: title_button_enabled(selected);
	struct gutil_menu_decision decision
		= gutil_menu_activate_decide((struct gutil_menu_activate_state) {
			.pressed = activate_pressed,
			.navigated = navigating,
			.pointer_valid = pointer_available,
			.selection_origin = title_origin,
			.hovered = hovered,
			.hovered_enabled = hovered_enabled,
			.selected = row_selected,
			.selected_enabled = row_selected_enabled,
			.selected_destructive = false,
		});
	if(decision.action == GUTIL_MENU_FOCUS_ONLY) {
		if(decision.selected == TB_UPDATE) {
			s_update_notice_focused = true;
		} else {
			s_update_notice_focused = false;
			selected = decision.selected;
		}
	}
	title_origin = decision.selection_origin;
	title_predict = (struct gutil_menu_activate_state) {
		.pressed = true, /* the observer asks "IF a press arrived" */
		.navigated = false,
		.pointer_valid = pointer_available,
		.selection_origin = title_origin,
		.hovered = hovered,
		.hovered_enabled = hovered_enabled,
		.selected = (has_upd_notice && s_update_notice_focused)
			? TB_UPDATE
			: selected,
		.selected_enabled = (has_upd_notice && s_update_notice_focused)
			? has_upd_notice
			: title_button_enabled(selected),
	};
	if(decision.action == GUTIL_MENU_ACTIVATE) {
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
		if(decision.target == TB_UPDATE && has_upd_notice) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			title_update_modal_open_now();
			return;
		}
#endif
		title_activate(decision.target);
		return;
	}
	/* Test-only ("debug.title_press":"tutorial", default off): one press of the
	 * Tutorial row through the real activation path, 8 s after the title first
	 * shows, so an unattended real-Wii run proves the button (ci-1101/78). */
	static int s_dbg_press = -1; /* -1 unread, 0 off/done, 1 armed */
	static float s_dbg_press_t;
	if(s_dbg_press < 0)
		s_dbg_press = strcmp(config_read_string(&gstate.config_user,
												"debug.title_press", "off"),
							 "tutorial")
			== 0;
	if(s_dbg_press == 1) {
		s_dbg_press_t += dt;
		if(s_dbg_press_t >= 8.0F) {
			s_dbg_press = 0;
			fprintf(stderr, "[title] debug.title_press: Tutorial\n");
			title_activate(TB_TUTORIAL);
			return;
		}
	}
	/* R-C: a press the rule CONSUMED reaches nothing else this frame. Under a
	 * remap that puts activate and Close on one physical button, the press
	 * below would otherwise be both a focus move and a quit (review A6-4). */
	if(activate_pressed)
		return;

	if(input_pressed(IB_HOME))
		gstate.quit = true; /* Wii-natural mirror of the Quit game row */
}

/* CROSS-LANE OBSERVER (push-0921 A5, Astra ruling 2 item 7; consumer: lane
 * B's mp_play_10m walker through main.c's mpp_hook_menu_focus). The contract
 * lives on the prototype in screen.h. READ-ONLY: it presses nothing, consumes
 * nothing and advances no state -- it asks the SAME gutil_menu_activate_decide
 * the press asks, on the inputs the last update left behind, with `pressed`
 * set because the question IS "if a press arrived". It is TRUE when the
 * pointer owns focus and rests on Play game (the press really opens it) and
 * FALSE when the sprite rests elsewhere (the mismatch rule consumes that
 * press), when the activate button is still held, or when another screen is
 * live.
 *
 * ROW ORDER + REACHABILITY (VISUAL-COORDINATION.md section 6 item 1): the
 * rows are Play game / Tutorial world / Texture packs / Options / Quit game,
 * top to bottom, and
 * the title OPENS with the highlight on Play game -- so from the opening focus
 * the Play row is reached by ZERO GUI_DOWN steps; a core that navigates by
 * GUI_DOWN + re-ask finds this true before its first step, and UP from any
 * lower row walks back onto it. */
int screen_title_focused_row(void) {
	if(gstate.players[0].current_screen != &screen_title
	   || s_update_modal_open || s_update_notice_focused)
		return SCREEN_TITLE_FOCUS_NONE;
	switch(selected) {
		case TB_PLAY: return SCREEN_TITLE_FOCUS_PLAY;
		case TB_TUTORIAL: return SCREEN_TITLE_FOCUS_TUTORIAL;
		case TB_PACKS: return SCREEN_TITLE_FOCUS_PACKS;
		case TB_OPTIONS: return SCREEN_TITLE_FOCUS_OPTIONS;
		case TB_QUIT: return SCREEN_TITLE_FOCUS_QUIT;
		default: return SCREEN_TITLE_FOCUS_NONE;
	}
}

bool screen_title_focus_is_play(void) {
	/* Another screen or update overlay is live: it owns the press. */
	if(gstate.players[0].current_screen != &screen_title
	   || s_update_modal_open || s_update_notice_focused)
		return false;
	/* Not yet re-armed: the activate button is still DOWN from a press whose
	 * edge has already been consumed, so no fresh edge can arrive. */
	if(input_held(IB_GUI_CLICK) && !input_pressed(IB_GUI_CLICK))
		return false;
	struct gutil_menu_decision decision
		= gutil_menu_activate_decide(title_predict);
	return decision.action == GUTIL_MENU_ACTIVATE
		&& decision.target == TB_PLAY && title_button_enabled(TB_PLAY);
}

/* TRANSITION ALIAS: the legacy Multiplayer query, kept DEFINED so main.c's
 * mpp_hook_menu_focus links unchanged until Fable's joint seam commit (section
 * 6 item 4: Load-tab phase + retire the alias) lands together with this title.
 * The standalone Multiplayer row no longer exists; the multiplayer path is now
 * Play game -> Join tab, so "focus rests on the row whose press opens the
 * multiplayer path" IS the Play row. One line, no second implementation. */
bool screen_title_focus_is_multiplayer(void) { return screen_title_focus_is_play(); }

/* ---- the approved presentation ------------------------------------------ */

/* The approved footer: Move / Select / Quit from the ORIGINAL gutil prompt
 * helper and the DETECTED bindings, measured then centred on the canvas (the
 * pack screen's accepted footer drawing, kept local). No glyph art is drawn
 * here; the helper draws the real prompt glyphs. */
#define TT_FOOTER_HINTS 3
static const enum input_button title_footer_button[TT_FOOTER_HINTS] = {
	IB_GUI_UP, IB_GUI_CLICK, IB_HOME,
};
static const char* const title_footer_label[TT_FOOTER_HINTS] = {
	"Move", "Select", "Quit",
};

#ifdef PLATFORM_PC
/* Capture-only (PC, "debug.join_proof"; absent = off). The Wii-only join
 * prompt cannot occur on a PC, which always owns a keyboard, so a capture
 * presents it through a presentation inventory read by the same gui_util draw
 * path as the console. Input, ownership and the real inventory are untouched.
 *   "wiimote" | "classic" | "gamecube": FIRST-PLAYER state -- nobody holds a
 *     controller; ONE detected, unassigned device of that family with its live
 *     "New controller" notice; player 1's footer is the join prompt.
 *   "p2-wiimote" | "p2-classic" | "p2-gamecube": P2-OFFER state -- player 1
 *     holds a Wii Remote + Nunchuk (Remote 1) and its footer shows that
 *     controller's prompts; a SECOND device of the named family (Remote 2, or
 *     GameCube port 1) is detected and offered "Join P2".
 *   "none": no device at all. */
static struct input_inventory title_join_proof;

static void title_join_proof_device(struct input_device device,
									enum input_category family, bool p1) {
	struct input_device_status* status = (struct input_device_status*)
		input_inventory_device(&title_join_proof, device);
	if(!status)
		return;
	status->initialized = true;
	status->published = status->observed
		= (struct input_identity) {true, family};
	status->published_usable = status->ever_usable = true;
	status->published_assigned = p1;
	status->published_player = 0;
	status->last_event = p1 ? CONTROLLER_EVENT_CONNECTED :
		CONTROLLER_EVENT_DETECTED;
}

static bool title_join_proof_apply(struct input_player_frame* prompts) {
	const char* proof = config_read_string(&gstate.config_user,
										   "debug.join_proof", "off");
	bool p2 = !strncmp(proof, "p2-", 3);
	const char* fam = p2 ? proof + 3 : proof;
	bool wiimote = !strcmp(fam, "wiimote"), classic = !strcmp(fam, "classic");
	bool gamecube = !strcmp(fam, "gamecube");
	bool none = !p2 && !strcmp(fam, "none");
	if(!wiimote && !classic && !gamecube && !none)
		return false;
	memset(&title_join_proof, 0, sizeof(title_join_proof));
	if(p2)
		title_join_proof_device((struct input_device) {INPUT_DEVICE_WPAD, 0},
								INPUT_CAT_NUNCHUK, true);
	if(!none) {
		struct input_device device = {
			gamecube ? INPUT_DEVICE_GAMECUBE : INPUT_DEVICE_WPAD,
			p2 && !gamecube ? 1 : 0};
		enum input_category family = gamecube ? INPUT_CAT_GAMECUBE :
			classic ? INPUT_CAT_CLASSIC_CONTROLLER : INPUT_CAT_NUNCHUK;
		title_join_proof_device(device, family, false);
		title_join_proof.join.state = INPUT_JOIN_OFFERED;
		title_join_proof.join.device = device;
		title_join_proof.notices[0] = (struct input_connection_notice) {
			.expires = time_add_ms(time_get(), INPUT_NOTICE_MS),
			.kind = (uint8_t)device.kind, .channel = (uint8_t)device.channel,
			.player = 0, .event = CONTROLLER_EVENT_DETECTED,
			.category = (uint8_t)family, .previous_category = INPUT_CAT_NONE,
			.active = 1, .connected = 1};
	}
	gutil_join_inventory_override(&title_join_proof);
	*prompts = (struct input_player_frame) {.category = INPUT_CAT_NONE,
											.join_prompt = !p2};
	for(int b = 0; b < IB_COUNT; b++)
		prompts->glyphs[b] = -1;
	if(p2) {
		/* Player 1's Remote + Nunchuk footer, from the shipped Wii bindings
		 * (config_wii.json: gui_up 0, gui_click 4, open_menu 10). */
		prompts->connected = true;
		prompts->category = INPUT_CAT_NUNCHUK;
		prompts->glyphs[IB_GUI_UP] = input_glyph_key(INPUT_CAT_NUNCHUK, 0);
		prompts->glyphs[IB_GUI_CLICK] = input_glyph_key(INPUT_CAT_NUNCHUK, 4);
		prompts->glyphs[IB_HOME] = input_glyph_key(INPUT_CAT_NUNCHUK, 10);
	}
	return true;
}
#endif

static void title_draw_footer(const struct title_canvas* c) {
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
#ifdef PLATFORM_PC
	(void)title_join_proof_apply(&prompts);
#endif
	/* The centred hint row (controller UI redesign 10-31, A1 helper), in the
	 * title canvas's frame. */
	struct gutil_hint_item items[TT_FOOTER_HINTS];
	for(int k = 0; k < TT_FOOTER_HINTS; k++)
		items[k] = (struct gutil_hint_item) {
			{title_footer_button[k]}, 1, title_footer_label[k],
			TT_FOOTER_HINTS - k, false};
	struct gutil_hint_row row;
	if(gutil_hint_row_layout(&prompts, tt_x(c, 0), 0, tt_d(c, 640),
							 tt_d(c, 480), false, GUTIL_HINT_ALIGN_CENTRE,
							 items, TT_FOOTER_HINTS, &row))
		gutil_hint_row_draw(&row);
}

static void title_draw_wordmark(const struct title_canvas* c, int width) {
	if(texture_title_logo.data) {
		/* gutil_texquad uses fixed 1/256 UV units. This 320x148 image needs
		 * normalized UVs, as the existing backdrop does. No rescaling. */
		/* Canvas units like every other title element: 1:1 at 480 lines
		 * (the Wii), integer-scaled with the canvas on a taller PC window. */
		(void)width;
		int x = tt_x(c, 320 - TT_LOGO_FACE_CENTRE_X);
		int y = tt_d(c, TT_LOGO_Y);
		int w = tt_d(c, (int)texture_title_logo.width);
		int h = tt_d(c, (int)texture_title_logo.height);
		gutil_keepout(x, y, w, h); /* toast-1030: the art heading */
		/* SEASONAL-EASTER-LOGOS: an animated class draws its resident
		 * precomposited frames: `base` fully, then at most ONE more quad of
		 * `over` at alpha weight/255 on the same rectangle (alpha test off
		 * for that quad only, so a faint weight is not cut at 16/255). With
		 * one frame -- every static class, Off, or a failed frame set --
		 * this is the parent's single draw of texture_title_logo. */
		struct seasonal_logo_pose pose = seasonal_logo_anim_eval(
			seasonal_current_day_class(), logo_anim_ms,
			tex_title_logo_frame_count());
		const struct tex_gfx* base = tex_title_logo_frame(pose.base);
		gfx_bind_texture(base ? (struct tex_gfx*)base : &texture_title_logo);
		gfx_draw_quads_flt(
			4,
			(float[]) {x, y, -2, x + w, y, -2, x + w, y + h, -2,
					   x, y + h, -2},
			(uint8_t[]) {255, 255, 255, 255, 255, 255, 255, 255,
						 255, 255, 255, 255, 255, 255, 255, 255},
			(float[]) {0, 0, 1, 0, 1, 1, 0, 1});
		const struct tex_gfx* over = pose.weight
			? tex_title_logo_frame(pose.over) : NULL;
		if(over) {
			uint8_t a = pose.weight;
			gfx_alpha_test(false);
			gfx_bind_texture((struct tex_gfx*)over);
			gfx_draw_quads_flt(
				4,
				(float[]) {x, y, -2, x + w, y, -2, x + w, y + h, -2,
						   x, y + h, -2},
				(uint8_t[]) {255, 255, 255, a, 255, 255, 255, a,
							 255, 255, 255, a, 255, 255, 255, a},
				(float[]) {0, 0, 1, 0, 1, 1, 0, 1});
			gfx_alpha_test(true);
		}
		return;
	}

	/* The wordmark: the pack's own font at 76 px, centred, top 37, with the
	 * approved EXPLICIT (3,4) shadow. gutil_text's built-in shadow scales with
	 * the glyph (scale/8 -> 9 px at 76), which is not the approved offset, so
	 * the dark pass is drawn by hand first and the white face over it, both
	 * with shadow OFF. */
	{
		int font = tt_d(c, TT_WORDMARK_FONT);
		const char* mark = "CavEX";
		int x = tt_x(c, 0) + (tt_d(c, 640) - gutil_font_width(mark, font)) / 2;
		int y = tt_d(c, TT_WORDMARK_Y);
		gutil_text_rgb(x + tt_d(c, TT_WORDMARK_SHADOW_X),
					   y + tt_d(c, TT_WORDMARK_SHADOW_Y), mark, font, false,
					   0x3F, 0x3F, 0x3F);
		gutil_text_rgb(x, y, mark, font, false, 0xFF, 0xFF, 0xFF);
	}
}

/* Beta's pulse, or 1 (held still) on Good Friday / Holy Saturday lines
 * (SEASONAL-EASTER-LOGOS, maintainer 2026-11-24). */
static float title_splash_pulse(float t) {
	if(splash_still)
		return 1.0F;
	return 1.0F - fabsf(sinf(t * 2.0F * 3.141592654F)) * 0.1F / 1.8F;
}

static void title_draw_splash(const struct title_canvas* c) {
	/* The splash: the loaded / date-overridden text (never a fixture) at
	 * Beta's lower-right-of-the-logo spot, rotated -20 degrees, Beta yellow
	 * with shadow. gutil_text_rot_zoom centres the string on its anchor with
	 * its top one glyph above it. Like Beta GuiMainMenu, a long splash is
	 * scaled down to fit, never cut with an ellipsis. Beta's pulse
	 * (1.8 - |sin(2 pi t)| * 0.1, t = ms % 1000 / 1000) relative to its 1.8
	 * base: 1 - |sin(2 pi t)| / 18. menu_motion_time wraps at 128 s, a whole
	 * number of the 0.5 s |sin| periods, so the wrap is seamless. */
	if(!splash_text[0])
		return;
	int font = tt_d(c, TT_SPLASH_FONT);
	int max_w = tt_d(c, TT_SPLASH_MAX_W);
	int w = gutil_font_width(splash_text, font);
	float fit = w > max_w ? (float)max_w / (float)w : 1.0F;
	float pulse = title_splash_pulse(menu_motion_time);
	gutil_text_rot_zoom(tt_x(c, TT_SPLASH_X), tt_d(c, TT_SPLASH_Y), splash_text,
						font, TT_SPLASH_ANGLE, fit * pulse, true,
						TT_SPLASH_YELLOW_R, TT_SPLASH_YELLOW_G,
						TT_SPLASH_YELLOW_B);
}

static void screen_title_render2D(struct screen* s, int width, int height) {
	(void)s;
	struct title_canvas c = title_canvas_of(width, height);

	/* The scenic backdrop (the pack's optional gui/menu-background.png under
	 * the composition's wash); without it, the ordinary tiled-dirt menu
	 * background -- disclosed, not faked. */
	if(!fep_backdrop_at(width, height, 90, menu_motion_time, true))
		gutil_bg();

	title_draw_wordmark(&c, width);
	title_draw_splash(&c);

	/* The five rows: the pack's own widget material (idle / focus rows) and the
	 * bright focus ring on the highlighted one. `selected` is literally what
	 * the activation decision reads (A3 NEW-7).
	 *
	 * NO fep_bevel. The widget atlas already draws this button's edge, so the
	 * extra highlight/shadow pair was a second edge on top of the art -- the
	 * native/Beta+Earth comparison caught it. What remains is the approved
	 * pack-style button border: ONE thin dark line, 1 canvas px scaled through
	 * the title canvas, inside the rect. Geometry is untouched, so the drawn
	 * extent still equals the hit rect (title_row_rect is the single source).
	 *
	 * INK is the shared high-contrast pair: idle #f4f4ed, focused #ffffa0 (the
	 * pack-style.css default), disabled the muted grey. This is a deliberate
	 * NATIVE ADAPTATION of the prototype: the HTML studio let each pack nudge
	 * its label ink a shade, which on a TV at Wii distance reads as noise and
	 * would need a per-pack theme table this screen has no business inventing.
	 * The pack still supplies the MATERIAL -- widget atlas and font -- and the
	 * one ink pair rides on top of all of them. No pack-name detection. */
	for(int k = 0; k < TB_COUNT; k++) {
		struct fep_rect r = title_row_rect(width, height, k);
		bool enabled = title_button_enabled(k);
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
		bool focused = enabled && selected == k && !s_update_notice_focused
			&& !s_update_modal_open;
#else
		bool focused = enabled && selected == k;
#endif
		fep_widget(r, focused);
		int border = tt_d(&c, 1);
		fep_outline(r, border > 0 ? border : 1, 0x00, 0x00, 0x00, 0x60);
		if(focused)
			fep_outline(r, GFX_GUI_SCALE, 0xFF, 0xFF, 0xA0, 0xFF);
		if(!enabled)
			fep_fill(r, 0, 0, 0, 0x70);
		int font = tt_d(&c, TT_ROW_FONT);
		char text[32];
		fep_text_fit(text, sizeof(text), title_labels[k], font,
					 r.w - 2 * GFX_GUI_SCALE);
		int tw = gutil_font_width(text, font);
		uint8_t ir = enabled ? (focused ? 0xFF : 0xF4) : 0xA0;
		uint8_t ig = enabled ? (focused ? 0xFF : 0xF4) : 0xA0;
		uint8_t ib = enabled ? (focused ? 0xA0 : 0xED) : 0xA0;
		gutil_text_rgb(r.x + (r.w - tw) / 2, r.y + (r.h - font) / 2, text, font,
					   true, ir, ig, ib);
	}

#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
	title_draw_update_row(&c);
	if(!s_update_modal_open)
		title_draw_footer(&c);
#else
	title_draw_footer(&c);
#endif

	/* Draw the pack-panel update popup & dim backdrop ABOVE the title rows,
	 * below the debug build stamp and Wii pointer sprite. */
#if defined(PLATFORM_PC) || defined(PLATFORM_WII)
	if(s_update_modal_open)
		title_draw_update_modal(&c);
#endif

	/* DEBUG-ONLY build stamp (the native oracle's self-identification): only
	 * with the F3-style overlay on, as an 8 px line at canvas y 470. Drawn
	 * above the modal dim so gallery proof stamps stay crisp. */
	if(gstate.debug_overlay) {
		char ver[96];
		snprintf(ver, sizeof(ver), "CavEX Beta 1.7.3 %s", CW_BUILD_ID);
		int font = tt_d(&c, TT_STAMP_FONT);
		gutil_text_rgb(tt_x(&c, 2), tt_d(&c, TT_STAMP_Y), ver, font, true, 0xA0,
					   0xA0, 0xA0);
	}

	if(pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(pointer_x, pointer_y, glm_rad(pointer_angle), 0,
							 0, 256, 256, 48 * GFX_GUI_SCALE,
							 48 * GFX_GUI_SCALE);
	}
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* The row screen_title_render2D draws HOVERED. It is literally `selected`,
 * the same variable the activation decision reads, so "what is highlighted is
 * what fires" is structural here rather than two parallel expressions that
 * could drift (A3 NEW-7). Exposed so a headless case can assert the highlight
 * without calling render2D. */
int screen_title_test_highlight(void) {
	return selected;
}
/* The splash text the last reset rolled ("" = none drawn). */
const char* screen_title_test_splash(void) {
	return splash_text;
}
/* The splash scale factor the renderer applies at menu time t (1 = still). */
float screen_title_test_splash_pulse(float t) {
	return title_splash_pulse(t);
}
/* The logo pose the renderer would draw now, and the title's logo clock. */
struct seasonal_logo_pose screen_title_test_logo_pose(void) {
	return seasonal_logo_anim_eval(seasonal_current_day_class(), logo_anim_ms,
								   tex_title_logo_frame_count());
}
uint32_t screen_title_test_logo_ms(void) {
	return logo_anim_ms;
}
#endif

struct screen screen_title = {
	.reset = screen_title_reset,
	.update = screen_title_update,
	.render2D = screen_title_render2D,
	.render3D = NULL,
	.render_world = false,
};
