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
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/world_copy.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../util.h"
#include "../game_state.h"
#include "cworld_form_model.h"
#include "frontend_presentation.h"
#include "play_session.h"
#include "screen.h"
#include "widget_osk.h"
#include "menu_header.h" /* UI card 04: safe area, tab strip */
#include "r20_paint.h" /* call 5: Load's title strip */
#include "screen_world_editor.h" /* UI card 04: the shared editor look */

/* Beta GuiCreateWorld, cited from [740c583 GuiCreateWorld]:
 *   initGui: name field (w/2-100, y=60, 200x20, max 32, default
 *     "New World" [selectWorld.newWorld], FOCUSED), seed field (y=116,
 *     empty, maxStringLength 0 = unbounded), Create (h/4+96+12) + Cancel
 *     (h/4+120+12).
 *   keyTyped tail: Create.enabled = name.length() > 0, then
 *     calcSaveDirName() -- BOTH recomputed after every keystroke; '\r'
 *     presses Create; '\t' toggles field focus [GuiTextField -> parent
 *     .selectNextField].
 *   calcSaveDirName: trim(); each char of the 15-entry FORBIDDEN array
 *     (misleadingly NAMED allowedCharactersArray
 *     [740c583 ChatAllowedCharacters]) replaced with '_'; empty ->
 *     "World"; then generateUnusedFolderName appends "-" while a world
 *     with that folder exists.
 *   actionPerformed(0): createClicked latch; seed = Random().nextLong();
 *     if seed text non-empty: Long.parseLong -- on success use the value
 *     UNLESS 0 (0 keeps random); on NumberFormatException ->
 *     (long)text.hashCode(). Then startWorld(folder, RAW typed name, seed)
 *     -- the display name is NOT trimmed, only the folder is.
 *   actionPerformed(1): back to the parent screen.
 *
 * ADAPTED here -- CONSOLE EDITION, carve-out #2, see
 * docs/ui_design/create_world_console_2026-09-01.md (the approved design; it
 * supersedes the layout half of osk_create_world_2026-08-15.md):
 *   - Beta's Tab-toggles-two-fields + mouse-click focus becomes four screen
 *     rows in Beta's visual order (Name -> Seed -> Game mode -> Create
 *     world | Back, wrapping; UI card 04: no New seed / Random key and no
 *     Details card -- a blank seed is Beta's random seed, maintainer ruling
 *     on R-UI04a P2-3) driven by the D-pad -- a Wii
 *     has no Tab key and no mouse (ui-build-1026 T05; see "Screen" below).
 *     The IR pointer focuses the same controls, so pointer and d-pad always
 *     agree on ONE focus.
 *   - text ENTRY is a MODAL OSK opened with A on a text row (design section 4
 *     rule 1 / maintainer decision 3): the form owns the whole 240-unit
 *     height and reads like the Legacy Console Edition, instead of an
 *     always-visible keyboard eating half the screen. B reverts the edit and
 *     closes; the grid's OK key commits.
 *   - the seed editor opens on the OSK's NUMERIC page (design section 3.2 /
 *     decision 4).
 *   - layout y-offsets are the design's section 5 sketch, not Beta's 60/116.
 *   - Ctrl-V paste is DROPPED (no platform clipboard).
 *   - NET-NEW (creative exception, docs/creative_mode.md): the Game Mode
 *     selector row, persisted per world as LEVEL_GAME_MODE. Beta 1.7.3 has
 *     no game mode at all. Survival is ALWAYS the default (maintainer
 *     decision 1) and the mode is fixed at creation (decision 5).
 * Field palette, blink cadence, edit semantics, the Create-enable rule, the
 * folder + seed resolution and the create latch are all the decompile's, and
 * stay byte-exact. Micro-deviation kept from the 08-15 pass: the seed field
 * is capped at 63 chars (Beta unbounded).
 *
 * The focus/selector/modal state machine itself lives in cworld_form_model.c
 * so it is testable with no gfx and no input (tests/test_cworld_form.c). */

/* Layout (logical units; x-column = 200 wide, centered like Beta).
 * Design section 5. */
#define CWORLD_TITLE_Y 8
#define CWORLD_NAME_LABEL_Y 26
#define CWORLD_NAME_FIELD_Y 36
#define CWORLD_FOLDER_LABEL_Y 60
#define CWORLD_MODE_LABEL_Y 74
#define CWORLD_MODE_FIELD_Y 84
#define CWORLD_SEED_LABEL_Y 108
#define CWORLD_SEED_FIELD_Y 118
#define CWORLD_SEED_INFO_Y 142
#define CWORLD_CREATE_BTN_Y 176
#define CWORLD_CANCEL_BTN_Y 200
#define CWORLD_FIELD_H 20
#define CWORLD_COLUMN_W 200

/* ---- Pure Beta-semantics helpers (test targets) ------------------------ */

/* Java String.trim(): strips every char <= 0x20 from BOTH ends
 * [740c583 GuiCreateWorld.calcSaveDirName -> String.trim]. Exported
 * (screen.h): the rename dialog needs the same trim for its enable rule
 * and its SAVED name [740c583 GuiRenameWorld.actionPerformed]. */
void screen_cworld_java_trim(const char* in, char* out, size_t out_cap) {
	const char* s = in;
	const char* e = in + strlen(in);
	while(s < e && (unsigned char)*s <= ' ')
		s++;
	while(e > s && (unsigned char)e[-1] <= ' ')
		e--;
	size_t n = (size_t)(e - s);
	if(n >= out_cap)
		n = out_cap - 1;
	memcpy(out, s, n);
	out[n] = 0;
}

/* The 15-entry forbidden-filename array [740c583 ChatAllowedCharacters
 * .allowedCharactersArray]. '\0' is in Beta's array too but cannot occur
 * inside a C string -- structurally unreachable there as well (the field
 * filter admits printables only). */
static const char cworld_forbidden[] = {'/',  '\n', '\r', '\t', '\f', '`',
										'?',  '*',  '\\', '<',  '>',  '|',
										'"',  ':'};

static void cworld_derive_folder(const char* name, char* out, size_t out_cap) {
	assert(name && out && out_cap > 6);
	screen_cworld_java_trim(name, out, out_cap);

	for(char* p = out; *p; p++) {
		for(size_t k = 0; k < sizeof(cworld_forbidden); k++) {
			if(*p == cworld_forbidden[k]) {
				*p = '_';
				break;
			}
		}
	}

	/* Keep the folder visible in the save list; the display name stays intact. */
	if(out[0] == '.') out[0] = '_';

	/* MathHelper.stringNullOrLengthZero -> "World"
	 * [740c583 GuiCreateWorld.calcSaveDirName]. */
	if(!out[0])
		memcpy(out, "World", 6);
}

/* Java Long.parseLong(s, 10), strictly: optional '-' sign, >= 1 digit,
 * digits only, full string, int64 range -- Java ACCUMULATES NEGATIVE so
 * that Long.MIN_VALUE parses (the JDK algorithm, mirrored shape). Any
 * deviation (whitespace, partial parse, overflow, a '+' sign -- Java 6's
 * parseLong rejects '+'; the leniency is Java 7+, AFTER Beta) is a
 * NumberFormatException in Java -> returns false here and the caller takes
 * the hashCode path. */
static bool cworld_java_parse_long(const char* s, int64_t* out) {
	if(!*s)
		return false;
	bool neg = false;
	if(*s == '-') {
		neg = true;
		s++;
		if(!*s)
			return false;
	}
	int64_t limit = neg ? INT64_MIN : -INT64_MAX;
	int64_t multmin = limit / 10;
	int64_t result = 0;
	for(; *s; s++) {
		if(*s < '0' || *s > '9')
			return false;
		int digit = *s - '0';
		if(result < multmin)
			return false;
		result *= 10;
		if(result < limit + digit)
			return false;
		result -= digit;
	}
	*out = neg ? result : -result;
	return true;
}

/* Java String.hashCode(): h = 31*h + c over the chars, int32 WRAPAROUND,
 * then sign-extended to long by the (long) cast [740c583 GuiCreateWorld
 * .actionPerformed]. Computed in uint32 (signed overflow is UB in C); the
 * final cast through int32_t is the two's-complement reinterpretation both
 * our targets define. */
static int64_t cworld_java_hash(const char* s) {
	uint32_t h = 0;
	for(; *s; s++)
		h = h * 31u + (uint32_t)(unsigned char)*s;
	return (int64_t)(int32_t)h;
}

/* Beta's seed chain. Returns true with *out set when the text DETERMINES
 * the seed; false = use a random one (empty text, or a parsed numeric 0 --
 * the `!= 0L` gate). A hashCode result of 0 IS used (only the parseLong
 * path is gated) [740c583 GuiCreateWorld.actionPerformed]. */
static bool cworld_resolve_seed(const char* text, int64_t* out) {
	assert(text && out);
	if(!text[0])
		return false;
	int64_t v;
	if(cworld_java_parse_long(text, &v)) {
		if(v == 0)
			return false;
		*out = v;
		return true;
	}
	*out = cworld_java_hash(text);
	return true;
}

/* ---- Screen ------------------------------------------------------------
 * UI card 04 replaced the approved B-create composition (Name / Seed + New
 * seed / two mode buttons / Create world | Details | Cancel, no tab strip)
 * with the LOCKED Create tab described at "THE LOCKED CREATE TAB" below.
 * cworld_form_model.c still owns the text, the mode, the editor and Beta's
 * enable rule; this screen owns the visual order (Name, Seed, Game mode,
 * Create world | Back, with the tab strip above) and the tab sub-focus the
 * model has no row for:
 *     Load / Create / Join tabs   -> tab_focus 0..2 (the model row is kept)
 *     World name                  -> CWORLD_ROW_NAME
 *     Seed (optional)             -> CWORLD_ROW_SEED
 *     Game mode                   -> CWORLD_ROW_MODE
 *     Create world                -> CWORLD_ROW_CREATE
 *     Back                        -> CWORLD_ROW_CANCEL
 * The model's own Up/Down ring (Name, Mode, Seed, ...) is NOT used here:
 * Up/Down walk the SCREEN rows and set the model row with
 * cworld_form_set_focus (which still refuses a disabled Create and is a
 * no-op while editing). */

/* The canvas: 640x480, scaled by height/480 and centred, exactly as the title
 * and the Load tab map theirs. */
struct cworld_canvas {
	int ox, scale_num, scale_den;
};
static struct cworld_canvas cworld_canvas_of(int width, int height) {
	struct cworld_canvas c;
	c.scale_num = height;
	c.scale_den = 480;
	c.ox = (width - 640 * height / 480) / 2;
	return c;
}
static int cw_d(const struct cworld_canvas* c, int v) {
	return v * c->scale_num / c->scale_den;
}
static int cw_x(const struct cworld_canvas* c, int v) {
	return c->ox + cw_d(c, v);
}

/* THE LOCKED CREATE TAB (UI card 04; DESIGN-LOCK "Create = Astra + game-mode
 * cycling (D-pad to row, A switches)", bAB2-astra-create*.png), canvas units:
 *   tabs Load/Create/Join   screen_play_tabs_layout (the Load tab's strip)
 *   light card              42,88 556x330 (the play tabs' one box)
 *   title strip             54,100 532x30 "New world" (Load's strip, call 5)
 *   rows                    56,138 / 56,190 / 56,242, 528x42: World name,
 *                           Seed (optional), Game mode -- label left, value
 *                           right; the focused row is the one blue highlight
 *   two lines               56,300 / 56,322: what the Game mode row does (or
 *                           a failed create, in red)
 *   actions                 56,364 260x40 Create world | 324,364 260x40 Back
 *                           (Load's button row, call 5)
 *   hint row                Move (legend) / A Edit|Switch to X|Select /
 *                           -+ Tab / Back, card 01's locked row
 * A on Game mode switches Survival <-> Creative (cworld_form_cycle_mode);
 * LEFT/RIGHT never change it. "+" is the TAB key now (UI card 04: Plus no
 * longer creates); the Create world button keeps Beta's enable rule
 * (cworld_form_create_enabled) and the createClicked latch. The name / seed
 * editor is card 03's shared keyboard (the Rename look). */
/* DESIGN-GAPS-2: the play tabs' ONE box is the r20 Load box (42,88 556x330,
 * r20-fable-tabs.png), so nothing moves when the tab changes; the form's own
 * strip, rows, lines and buttons stay at the bAB2 picture's places. */
#define CW_PANEL_X 42
#define CW_PANEL_Y 88
#define CW_PANEL_W 556
#define CW_PANEL_H 330
#define CW_ROW_X 56
#define CW_ROW_W 528
#define CW_ROW_H 42
#define CW_ROW_Y0 138
#define CW_ROW_PITCH 52
#define CW_INFO_Y 300
#define CW_INFO_PITCH 22
/* Maintainer call 5 (2026-11-23, DESIGN-GAPS-2): the strip and the button
 * row are Load's, so nothing moves when the tab changes -- the strip 30 rows
 * (was 28) with its title at (+10,+8), and Load's two-button row: 260 x 40
 * at 56 / 324, y 364 (was 256 wide at 56 / 328, y 366). */
#define CW_STRIP_H 30
#define CW_ACTION_Y 364
#define CW_ACTION_H 40
#define CW_ACTION_W 260
#define CW_CREATE_X 56
#define CW_CANCEL_X 324

/* The target ids. NEW_SEED / DETAILS / DETAILS_BACK are kept only so the
 * observer values (screen.h enum screen_cworld_focus) keep their meaning; the
 * locked form has no such controls (never drawn, hit or focused). The ONE
 * Game mode row reports MODE_SURVIVAL or MODE_CREATIVE by the mode it shows;
 * both ids are the same row. CANCEL is the drawn Back button. */
enum cworld_target {
	CW_T_NAME = 0,
	CW_T_SEED,
	CW_T_NEW_SEED,
	CW_T_MODE_SURVIVAL,
	CW_T_MODE_CREATIVE,
	CW_T_CREATE,
	CW_T_DETAILS,
	CW_T_CANCEL,
	CW_T_DETAILS_BACK,
	CW_T_TAB_LOAD,
	CW_T_TAB_CREATE,
	CW_T_TAB_JOIN,
	CW_T_COUNT
};

static const char* const cworld_target_names[CW_T_COUNT] = {
	"name",	   "seed",	"new_seed",		"survival", "creative", "create",
	"details", "cancel", "details_back", "tab_load", "tab_create", "tab_join",
};

static struct cworld_form form;
static struct osk_frontend osk;
static bool create_latch;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;

/* Screen-only sub-focus the model has no row for: the tab strip (-1 = the
 * ring is on the form, else 0 Load / 1 Create / 2 Join). */
static int tab_focus;
extern bool screen_sworld_last_create_spawn_failed(void);
static bool create_failed; /* the last create attempt failed */
static bool create_spawn_failed; /* failure came from spawn-point search */
static struct gutil_menu_focus pointer_focus;
/* THE POINTER RULE's memory (widget_osk.h osk_pointer_rest_step). */
static struct osk_pointer_rest pointer_rest;

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* What the screen last handed to the create path (test observer only). */
static unsigned test_submits;
static bool test_submit_seed_set;
static int64_t test_submit_seed;
#endif

/* UI card 04: the locked Create tab shows no "Will be saved in" folder line
 * (the Details card that carried it is gone), so the display-only folder
 * preview and its per-keystroke SD probe are gone too. The create path keeps
 * Beta's folder rule and its own TOCTOU-safe reservation
 * (screen_sworld_create_from_dialog). */

/* ---- geometry: ONE rect per control, draw and hit ---------------------- */

static struct fep_rect cworld_target_rect(int width, int height, int target) {
	struct cworld_canvas c = cworld_canvas_of(width, height);
#define CW_R(X, Y, W, H) fep_rect(cw_x(&c, X), cw_d(&c, Y), cw_d(&c, W), cw_d(&c, H))
	switch(target) {
		case CW_T_NAME: return CW_R(CW_ROW_X, CW_ROW_Y0, CW_ROW_W, CW_ROW_H);
		case CW_T_SEED:
			return CW_R(CW_ROW_X, CW_ROW_Y0 + CW_ROW_PITCH, CW_ROW_W, CW_ROW_H);
		case CW_T_MODE_SURVIVAL:
		case CW_T_MODE_CREATIVE:
			return CW_R(CW_ROW_X, CW_ROW_Y0 + 2 * CW_ROW_PITCH, CW_ROW_W, CW_ROW_H);
		case CW_T_CREATE:
			return CW_R(CW_CREATE_X, CW_ACTION_Y, CW_ACTION_W, CW_ACTION_H);
		case CW_T_CANCEL:
			return CW_R(CW_CANCEL_X, CW_ACTION_Y, CW_ACTION_W, CW_ACTION_H);
		case CW_T_TAB_LOAD:
		case CW_T_TAB_CREATE:
		case CW_T_TAB_JOIN: {
			struct menu_tab_strip strip;
			screen_play_tabs_layout(width, height, 1, &strip);
			struct menu_rect t = strip.tabs[target - CW_T_TAB_LOAD];
			/* The drawn FACE (lane 3 review r1): the kit paints a closed tab
			 * GUTIL_WORD_TAB_DROP rows lower and that much shorter, so the rows
			 * above it are empty ground and belong to no target. Create is
			 * the open tab here; Load and Join are closed. The kit's own
			 * rule: gutil_word_tab_face. */
			struct gutil_button_bounds face = gutil_word_tab_face(
				(struct gutil_button_bounds) {t.x, t.y, t.w, t.h},
				target == CW_T_TAB_CREATE);
			return fep_rect(face.x, face.y, face.width, face.height);
		}
		default: return fep_rect(0, 0, 0, 0); /* not on the locked form */
	}
#undef CW_R
}

/* Is this target reachable RIGHT NOW? Create is Beta's `name.length() > 0`
 * rule [GuiCreateWorld.keyTyped l.107]; the retired ids never are. */
static bool cworld_target_enabled(int target) {
	switch(target) {
		case CW_T_NAME:
		case CW_T_SEED:
		case CW_T_MODE_SURVIVAL:
		case CW_T_MODE_CREATIVE:
		case CW_T_CANCEL:
		case CW_T_TAB_LOAD:
		case CW_T_TAB_CREATE:
		case CW_T_TAB_JOIN: return true;
		case CW_T_CREATE: return cworld_form_create_enabled(&form);
		default: return false;
	}
}

/* The target the highlight is on, DERIVED from the model row plus the tab
 * sub-focus -- never stored twice. */
static int cworld_focus_target(void) {
	if(tab_focus >= 0)
		return CW_T_TAB_LOAD + tab_focus;
	switch(form.focus) {
		case CWORLD_ROW_NAME: return CW_T_NAME;
		case CWORLD_ROW_SEED: return CW_T_SEED;
		case CWORLD_ROW_MODE:
			return form.mode == CWORLD_MODE_CREATIVE ? CW_T_MODE_CREATIVE
													 : CW_T_MODE_SURVIVAL;
		case CWORLD_ROW_CREATE: return CW_T_CREATE;
		default: return CW_T_CANCEL;
	}
}

/* Put the highlight ON a target. The model's set_focus is the only thing that
 * moves a form row (it refuses a disabled Create and is a no-op while
 * editing); the tab sub-focus is the screen's. */
static void cworld_focus_set_target(int target) {
	if(target >= CW_T_TAB_LOAD && target <= CW_T_TAB_JOIN) {
		tab_focus = target - CW_T_TAB_LOAD;
		return;
	}
	int row = -1;
	switch(target) {
		case CW_T_NAME: row = CWORLD_ROW_NAME; break;
		case CW_T_SEED: row = CWORLD_ROW_SEED; break;
		case CW_T_MODE_SURVIVAL:
		case CW_T_MODE_CREATIVE: row = CWORLD_ROW_MODE; break;
		case CW_T_CREATE: row = CWORLD_ROW_CREATE; break;
		case CW_T_CANCEL: row = CWORLD_ROW_CANCEL; break;
		default: return;
	}
	cworld_form_set_focus(&form, row);
	if(form.focus == row)
		tab_focus = -1;
}

/* The SCREEN rows, top to bottom: -1 tabs, 0 name, 1 seed, 2 mode,
 * 3 Create world | Back. */
static int cworld_row_of(int target) {
	switch(target) {
		case CW_T_TAB_LOAD:
		case CW_T_TAB_CREATE:
		case CW_T_TAB_JOIN: return -1;
		case CW_T_NAME: return 0;
		case CW_T_SEED: return 1;
		case CW_T_MODE_SURVIVAL:
		case CW_T_MODE_CREATIVE: return 2;
		default: return 3;
	}
}

/* Up/Down: the entry target of a screen row. The tab row lands on the active
 * Create tab; the action row on Create world, or Back while Create is
 * disabled. */
static int cworld_row_entry(int row) {
	switch(row) {
		case -1: return CW_T_TAB_CREATE;
		case 0: return CW_T_NAME;
		case 1: return CW_T_SEED;
		case 2: return CW_T_MODE_SURVIVAL;
		default:
			return cworld_form_create_enabled(&form) ? CW_T_CREATE : CW_T_CANCEL;
	}
}

/* The control under the sprite: only what the form draws. */
static int cworld_pointer_target(int width, int height) {
	if(!pointer_available)
		return GUTIL_MENU_TARGET_NONE;
	static const int drawn[] = {CW_T_TAB_LOAD, CW_T_TAB_CREATE, CW_T_TAB_JOIN,
								CW_T_NAME,	   CW_T_SEED,		CW_T_MODE_SURVIVAL,
								CW_T_CREATE,   CW_T_CANCEL};
	for(size_t k = 0; k < sizeof(drawn) / sizeof(drawn[0]); k++) {
		int t = drawn[k];
		if(!cworld_target_enabled(t))
			continue;
		/* The Game mode row is ONE target for the pointer (CW_T_MODE_SURVIVAL
		 * whatever the mode), so A switching the mode does not "move" the
		 * pointer off it for the rest rule. */
		struct fep_rect tr = cworld_target_rect(width, height, t);
		/* round 3: a tab is hit only on its painted pixels */
		bool is_tab = t == CW_T_TAB_LOAD || t == CW_T_TAB_CREATE || t == CW_T_TAB_JOIN;
		if(is_tab ? gutil_tab_face_hit((struct gutil_button_bounds) {tr.x, tr.y, tr.w, tr.h},
					   pointer_x, pointer_y)
				  : fep_rect_hit(tr, pointer_x, pointer_y))
			return t;
	}
	return GUTIL_MENU_TARGET_NONE;
}

/* ---- editor plumbing (semantics unchanged) ----------------------------- */

/* Bind card 03's shared keyboard to the field the editor just opened: the
 * name on Letters, the seed on Numbers (design section 3.2). */
static void cworld_bind_editor(void) {
	assert(form.editing);
	osk_frontend_reset(&osk, cworld_form_edit_buffer(&form),
		cworld_form_edit_cap(&form), cworld_form_edit_max(&form),
		form.edit_row == CWORLD_ROW_SEED ? 1 : 0, false);
	/* DESIGN-BUILD 11-22 (r21 "worldname"): the NAME is typed on the picked
	 * chat keyboard. The seed editor has no r20 / r21 picture and keeps the
	 * locked card 03 keyboard. */
	if(form.edit_row == CWORLD_ROW_NAME)
		osk_frontend_set_profile(&osk, OSK_FRONT_PROFILE_NAME20);
	/* The PC physical keyboard owns the screen only while the editor is up;
	 * on the form the same keys are the menu action aliases (input.h). */
	input_text_enable(true);
}

/* r21 "worldname-empty": an empty name field shows "New World" in grey, "the
 * name used if you press Done now" -- so committing an EMPTY name writes
 * Beta's default name [740c583 GuiCreateWorld.initGui: selectWorld.newWorld]
 * instead of leaving a nameless form whose Create button is disabled. The
 * model and its rules are untouched; only this editor's commit fills it. */
#define CWORLD_DEFAULT_NAME "New World"
static void cworld_name_default_if_empty(void) {
	if(!form.editing || form.edit_row != CWORLD_ROW_NAME)
		return;
	char* buf = cworld_form_edit_buffer(&form);
	if(!buf[0] && cworld_form_edit_cap(&form) > sizeof(CWORLD_DEFAULT_NAME))
		memcpy(buf, CWORLD_DEFAULT_NAME, sizeof(CWORLD_DEFAULT_NAME));
}

static void cworld_close_editor(bool commit) {
	if(commit)
		cworld_name_default_if_empty();
	if(commit)
		cworld_form_commit_editor(&form);
	else
		cworld_form_revert_editor(&form);
	input_text_enable(false);
}

/* ---- the session seam -------------------------------------------------- */

static void screen_cworld_reset(struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;
	input_pointer_enable(true);
	/* Text input is armed only while the editor is open. */
	input_text_enable(false);

	/* RESUME, then FRESH. A retained draft is restored verbatim; with no
	 * draft this is Beta's initGui: default name, empty seed, NAME focused
	 * [GuiCreateWorld.initGui l.28-31]. */
	if(!play_session_restore_draft(&form))
		cworld_form_reset(&form);
	form.editing = false;

	tab_focus = -1;
	create_latch = false;
	create_failed = false;
	create_spawn_failed = false;
	pointer_available = false;
	pointer_focus = (struct gutil_menu_focus) {0};
	pointer_rest = (struct osk_pointer_rest) {false, -1};
}

/* LEAVE to the Load tab: commit the form to the session first. Nothing is
 * discarded -- the draft outlives the screen. */
static void cworld_leave_to_load(void) {
	input_text_enable(false);
	play_session_store_draft(&form);
	play_session_set_tab(PLAY_TAB_LOAD);
	screen_set(&screen_select_world);
}

/* The Join tab: the same hand-off, the draft kept. */
static void cworld_leave_to_join(void) {
	if(!screen_multiplayer_setup)
		return;
	input_text_enable(false);
	play_session_store_draft(&form);
	play_session_set_tab(PLAY_TAB_JOIN);
	screen_set(screen_multiplayer_setup);
}

static void cworld_try_create(void) {
	/* Beta's enable rule guards the button, plus the createClicked latch
	 * [GuiCreateWorld.actionPerformed l.65-74, keyTyped l.107]. */
	if(create_latch || !cworld_form_create_enabled(&form))
		return;
	create_latch = true; /* createClicked */

	char folder_base[96];
	cworld_derive_folder(form.name, folder_base, sizeof(folder_base));

	int64_t seed = 0;
	bool seed_set = cworld_resolve_seed(form.seed, &seed);
	bool creative = form.mode == CWORLD_MODE_CREATIVE;
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	test_submits++;
	test_submit_seed_set = seed_set;
	test_submit_seed = seed;
#endif

	/* The display name is the RAW typed text (Beta does not trim it,
	 * l.89 startWorld(folderName, textboxWorldName.getText(), seed)). */
	if(screen_sworld_create_from_dialog(form.name, folder_base, seed_set, seed,
										creative)) {
		input_text_enable(false);
		play_session_clear_draft();
		create_failed = false;
		create_spawn_failed = false;
	} else {
		fprintf(stderr, "[cworld] create failed for '%s'\n", folder_base);
		create_latch = false; /* stay on the form, retryable */
		create_failed = true; /* and SAY so on the card */
		create_spawn_failed = screen_sworld_last_create_spawn_failed();
	}
}

/* A on a target. */
static void cworld_activate(int target) {
	if(target == CW_T_TAB_CREATE)
		return; /* the ACTIVE tab is not an action */
	audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
	switch(target) {
		case CW_T_NAME:
		case CW_T_SEED:
			if(cworld_form_open_editor(&form))
				cworld_bind_editor();
			return;
		case CW_T_MODE_SURVIVAL:
		case CW_T_MODE_CREATIVE:
			/* The locked Game mode row: A switches to the other mode (the
			 * model's one-press cycle stays the only mutator). */
			(void)cworld_form_cycle_mode(&form, 1);
			return;
		case CW_T_CREATE: cworld_try_create(); return;
		case CW_T_CANCEL:
		case CW_T_TAB_LOAD: cworld_leave_to_load(); return;
		case CW_T_TAB_JOIN: cworld_leave_to_join(); return;
		default: return;
	}
}

/* ---- update ------------------------------------------------------------ */

/* The editor frame: the keyboard owns the d-pad, A, the backspace
 * accelerator and (on PC) the physical keyboard. */
static void cworld_update_modal(int width) {
	struct input_player_frame scratch;
	enum osk_event ev = osk_frontend_update_owned(&osk, width, gfx_height(),
		osk_frontend_input_frame(&scratch), true, pointer_available, pointer_x, pointer_y,
		true, true);

	switch(ev) {
		case OSK_EV_CHANGED:
			/* The draft changed; Create's enable rule is derived live. */
			return;
		case OSK_EV_DONE: /* field Done: keep the text, close; never create */
			cworld_close_editor(true);
			return;
		case OSK_EV_NEXT: /* physical Tab: commit + selectNextField [l.130] */
			cworld_name_default_if_empty();
			cworld_form_commit_editor(&form);
			cworld_form_set_focus(&form, form.focus == CWORLD_ROW_NAME
				? CWORLD_ROW_SEED : CWORLD_ROW_NAME);
			if(cworld_form_open_editor(&form))
				cworld_bind_editor();
			return;
		case OSK_EV_CANCEL:
			cworld_close_editor(false);
			return;
		default: break;
	}
}

/* Directional navigation on the form. Returns true when a direction edge was
 * consumed (even if the focus could not move). */
static bool cworld_navigate(void) {
	bool up = input_pressed(IB_GUI_UP), down = input_pressed(IB_GUI_DOWN);
	bool left = input_pressed(IB_GUI_LEFT), right = input_pressed(IB_GUI_RIGHT);
	if(!(up || down || left || right))
		return false;

	int at = cworld_focus_target();
	int row = cworld_row_of(at);
	if(up != down) {
		/* -1 tabs .. 3 actions, ONE ring: DOWN from the actions wraps to the
		 * tabs, UP from the tabs to the actions. */
		int next = down ? (row >= 3 ? -1 : row + 1) : (row <= -1 ? 3 : row - 1);
		cworld_focus_set_target(cworld_row_entry(next));
		return true;
	}
	if(left == right)
		return true;
	if(row == -1) {
		/* The tab strip: focus moves, wrapping; A (or -/+) switches. */
		tab_focus = (tab_focus + (right ? 1 : 2)) % 3;
	} else if(row == 3) {
		/* Create world | Back, no wrap; a disabled Create is refused. */
		cworld_focus_set_target(right ? CW_T_CANCEL : CW_T_CREATE);
	}
	/* LEFT/RIGHT on Name, Seed and Game mode do nothing: A switches the mode
	 * (the locked rule). */
	return true;
}

static float menu_motion_time;

static void screen_cworld_update(struct screen* s, float dt) {
	(void)s;
	if(dt > 0.0F && !form.editing)
		menu_motion_time = fmodf(menu_motion_time + dt, 128.0F);
	int width = gfx_width();
	int height = gfx_height();

	pointer_available = input_pointer(&pointer_x, &pointer_y, &pointer_angle);

	/* THE EDITOR IS FIRST AND TOTAL: no form control exists while it is up.
	 * Its own keys follow the pointer rule (card 03). The form's memory is
	 * cleared, so the first form frame after it is a "return" frame. */
	if(form.editing) {
		pointer_rest = (struct osk_pointer_rest) {false, -1};
		cworld_update_modal(width);
		return;
	}

	bool was_valid = pointer_rest.valid;
	bool navigated = cworld_navigate();

	/* The highlight follows the pointer when it MOVES onto an enabled
	 * control (one highlight); THE POINTER RULE decides what A acts on. */
	int hovered = cworld_pointer_target(width, height);
	int rest = osk_pointer_rest_step(&pointer_rest, pointer_available,
									 hovered == GUTIL_MENU_TARGET_NONE ? -1
																	  : hovered);
	bool pointer_owner = gutil_menu_pointer_focus(&pointer_focus,
		pointer_available, pointer_x, pointer_y, navigated);
	if(pointer_owner && hovered != GUTIL_MENU_TARGET_NONE
	   && cworld_target_enabled(hovered))
		cworld_focus_set_target(hovered);
	if(was_valid && !pointer_available) {
		/* The loss frame ENDS on the safe answer, Back, whatever else this
		 * frame carried (a D-pad press included) -- as the World options
		 * card (R-UI04a P2-2; checklist case 4). */
		cworld_focus_set_target(CW_T_CANCEL);
	}

	if(input_pressed(IB_GUI_CLICK)) {
		/* Consumed whatever happens (R-C); never together with a direction
		 * (R-B). Pointer on screen: only the rested target; off screen for a
		 * full frame: the D-pad focus. */
		if(navigated)
			return;
		int target = rest >= 0 ? rest
			: rest == OSK_REST_DPAD ? cworld_focus_target()
									: GUTIL_MENU_TARGET_NONE;
		if(target != GUTIL_MENU_TARGET_NONE && cworld_target_enabled(target)) {
			cworld_focus_set_target(target);
			cworld_activate(target);
		}
		return;
	}

	/* -/+ are the play-session TAB keys (card 02's menu_tab_step from the
	 * active Create tab): "-" opens Load, "+" opens Join. Never a create. */
	bool tab_prev = input_pressed(IB_GUI_PREVIOUS);
	bool tab_next = input_pressed(IB_GUI_PAGE);
	if(!navigated && tab_prev != tab_next) {
		unsigned to = menu_tab_step(1, 3, tab_prev, tab_next);
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
		if(to == 0)
			cworld_leave_to_load();
		else if(to == 2)
			cworld_leave_to_join();
		return;
	}

	/* Back: stores the draft and returns to the Load tab. */
	if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME)) {
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
		cworld_leave_to_load();
		return;
	}
}

/* ---- render ------------------------------------------------------------ */

/* The A hint's word for the focused control (bAB2-astra-create*.png). */
static const char* cworld_a_label(int focus) {
	switch(focus) {
		case CW_T_NAME:
		case CW_T_SEED: return "Edit";
		case CW_T_MODE_SURVIVAL: return "Switch to Creative";
		case CW_T_MODE_CREATIVE: return "Switch to Survival";
		default: return "Select";
	}
}

/* The two lines under the rows: what the Game mode row does, or the failed
 * create (red). Fills `line` (2 entries) and returns true when line 0 is the
 * failure. */
static bool cworld_info_lines(const char* line[2]) {
	line[1] = "You can change mode until you create the world.";
	if(create_failed) {
		line[0] = create_spawn_failed
			? "Couldn't find a spawn point - try another seed."
			: "Couldn't create that world - try another name.";
		return true;
	}
	int focus = cworld_focus_target();
	if(focus == CW_T_MODE_CREATIVE)
		line[0] = "Creative gives you unlimited blocks.";
	else if(focus == CW_T_MODE_SURVIVAL)
		line[0] = "Survival is the Beta game: gather, build, survive.";
	else
		line[0] = form.mode == CWORLD_MODE_CREATIVE
			? "Select the Game mode row to switch to Survival."
			: "Select the Game mode row to switch to Creative.";
	return false;
}

#define CWORLD_HINT_LEGENDS (1u << 0)
static bool cworld_hint_row(int width, int height, struct gutil_hint_row* row) {
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	bool one = prompts.glyphs[IB_GUI_UP] == prompts.glyphs[IB_GUI_DOWN];
	const struct gutil_hint_item items[] = {
		{{IB_GUI_UP, IB_GUI_DOWN}, one ? 1 : 2, "Move", 0, false},
		{{IB_GUI_CLICK}, 1, cworld_a_label(cworld_focus_target()), 2, false},
		{{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Tab", 1, false},
		{{IB_INVENTORY}, 1, "Back", 3, true}};
	struct menu_rect safe = menu_safe_rect(MENU_PANE_FULL, 0, 0, width, height);
	return gutil_hint_row_layout_locked(
		&prompts, (struct gutil_button_bounds) {safe.x, safe.y, safe.w, safe.h},
		false, GUTIL_HINT_ALIGN_CENTRE, items,
		(int)(sizeof(items) / sizeof(items[0])), CWORLD_HINT_LEGENDS, row);
}

/* One form row: label left, value right, the blue highlight when focused. */
static void cworld_draw_row(struct fep_rect r, const char* label,
							const char* value, bool focused, bool value_dim) {
	screen_world_form_row(r.x, r.y, r.w, r.h, focused);
	int f = 8 * GFX_GUI_SCALE;
	int pad = 7 * GFX_GUI_SCALE;
	int ty = r.y + (r.h - f) / 2;
	uint8_t ink = focused ? 0xFF : 0xE0, ink_b = focused ? 0xA0 : 0xE0;
	char fl[64], fv[96];
	fep_text_fit(fl, sizeof(fl), label, f, r.w / 2 - pad);
	gutil_text_rgb(r.x + pad, ty, fl, f, true, ink, ink, ink_b);
	fep_text_fit(fv, sizeof(fv), value, f, r.w / 2 - pad);
	uint8_t vi = value_dim && !focused ? 0xC0 : ink;
	gutil_text_rgb(r.x + r.w - pad - gutil_font_width(fv, f), ty, fv, f, true, vi,
				   vi, value_dim && !focused ? 0xC0 : ink_b);
}

#define CWORLD_INFO2_SIZE 14
static void cworld_render_form(int width, int height) {
	struct cworld_canvas c = cworld_canvas_of(width, height);
	int focus = cworld_focus_target();


	struct gutil_button_bounds panel = {cw_x(&c, CW_PANEL_X), cw_d(&c, CW_PANEL_Y),
										 cw_d(&c, CW_PANEL_W), cw_d(&c, CW_PANEL_H)};
	gutil_light_card(&panel);
	/* The kit's joined tabs stand on the panel and are drawn AFTER it, so
	 * the open tab leaves no line under itself (LANE3-KIT-READY note). */
	struct menu_tab_strip strip;
	screen_play_tabs_layout(width, height, 1, &strip);
	screen_play_tabs_draw(&strip, tab_focus);
	{
		struct gutil_button_bounds title_strip = {cw_x(&c, 54), cw_d(&c, 100),
												  cw_d(&c, 532), cw_d(&c, CW_STRIP_H)};
		r20_strip(&title_strip, "New world", NULL, 0, 0, 0);
	}

	cworld_draw_row(cworld_target_rect(width, height, CW_T_NAME), "World name",
					form.name, focus == CW_T_NAME, false);
	cworld_draw_row(cworld_target_rect(width, height, CW_T_SEED),
					"Seed (optional)", form.seed[0] ? form.seed : "Random",
					focus == CW_T_SEED, form.seed[0] == '\0');
	cworld_draw_row(cworld_target_rect(width, height, CW_T_MODE_SURVIVAL),
					"Game mode", cworld_form_mode_label(form.mode),
					focus == CW_T_MODE_SURVIVAL || focus == CW_T_MODE_CREATIVE,
					false);

	const char* line[2];
	bool failed = cworld_info_lines(line);
	int f = 8 * GFX_GUI_SCALE;
	for(int k = 0; k < 2; k++) {
		/* The second help line is the quieter one: 14 px under the 16 px
		 * first line (bAB2-astra-create.png), 1 px lower so the two lines
		 * keep their pitch. */
		int size = k ? CWORLD_INFO2_SIZE : f;
		char fitted[96];
		fep_text_fit(fitted, sizeof(fitted), line[k], size, cw_d(&c, CW_ROW_W - 16));
		/* On the box: the pack's ink (Beta's 0x40 on a light box, white on
		 * Isabella II's dark one). The failure line is dark red only where
		 * the box can carry a dark word; on a dark box it is the ink too. */
		const struct menu_material* mat = menu_material_get();
		bool red = failed && k == 0 && mat->ink[0] < 0x80;
		gutil_text_rgb(cw_x(&c, CW_ROW_X + 8),
					   cw_d(&c, CW_INFO_Y + CW_INFO_PITCH * k) + (f - size) / 2,
					   fitted, size, false, red ? 0xA0 : mat->ink[0],
					   red ? 0x20 : mat->ink[1], red ? 0x20 : mat->ink[2]);
	}

	bool can_create = cworld_form_create_enabled(&form);
	struct fep_rect cr = cworld_target_rect(width, height, CW_T_CREATE);
	gutil_menu_row_draw(&(struct gutil_button_bounds) {cr.x, cr.y, cr.w, cr.h},
						"Create world", can_create, can_create && focus == CW_T_CREATE);
	struct fep_rect br = cworld_target_rect(width, height, CW_T_CANCEL);
	gutil_menu_row_draw(&(struct gutil_button_bounds) {br.x, br.y, br.w, br.h},
						"Back", true, focus == CW_T_CANCEL);

	struct gutil_hint_row row;
	if(cworld_hint_row(width, height, &row))
		gutil_hint_row_draw(&row);
}

static void screen_cworld_render2D(struct screen* s, int width, int height) {
	(void)s;
	int sc = GFX_GUI_SCALE;

	/* The scenic backdrop the whole front end shares, with the tiled-dirt
	 * fallback disclosed when the active pack ships no menu background. */
	if(!fep_backdrop_at(width, height, FEP_BACKDROP_WASH_MENU, menu_motion_time, !form.editing))
		gutil_bg();

	if(form.editing) {
		/* The name / seed editor: the Rename look on card 03's keyboard. */
		struct input_player_frame prompts;
		input_prompt_frame(0, &prompts);
		if(form.edit_row == CWORLD_ROW_NAME)
			screen_world_editor_draw20(&osk, width, height, "World name",
									   CWORLD_DEFAULT_NAME, true, NULL, &prompts);
		else
			screen_world_editor_draw(&osk, width, height, "Seed (optional)",
				"Leave empty for a random seed. Letters work too.", NULL, true,
				&prompts);
	} else {
		cworld_render_form(width, height);
	}

	if(pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(pointer_x, pointer_y, glm_rad(pointer_angle), 0, 0,
							 256, 256, 48 * sc, 48 * sc);
	}
}

// menus_dwell hardware profile (menu_autopilot.c): see screen.h's doc
// comment. Reads the SAME `form.mode` the render/submit code already uses.
bool screen_cworld_mode_is_survival(void) {
	return form.mode == CWORLD_MODE_SURVIVAL;
}

// menus_dwell walker observers (menus-dwell-walker-1026): see screen.h.
bool screen_cworld_editing(void) {
	return form.editing;
}

bool screen_cworld_create_ready(void) {
	return !form.editing && cworld_focus_target() == CW_T_CREATE
		&& cworld_target_enabled(CW_T_CREATE);
}

/* ui-build-1026 T15: menus_dwell walker observers (screen.h). Reads only. */
_Static_assert((int)SCREEN_CWORLD_FOCUS_NAME == (int)CW_T_NAME
				   && (int)SCREEN_CWORLD_FOCUS_SEED == (int)CW_T_SEED
				   && (int)SCREEN_CWORLD_FOCUS_NEW_SEED == (int)CW_T_NEW_SEED
				   && (int)SCREEN_CWORLD_FOCUS_MODE_SURVIVAL == (int)CW_T_MODE_SURVIVAL
				   && (int)SCREEN_CWORLD_FOCUS_MODE_CREATIVE == (int)CW_T_MODE_CREATIVE
				   && (int)SCREEN_CWORLD_FOCUS_CREATE == (int)CW_T_CREATE
				   && (int)SCREEN_CWORLD_FOCUS_DETAILS == (int)CW_T_DETAILS
				   && (int)SCREEN_CWORLD_FOCUS_CANCEL == (int)CW_T_CANCEL
				   && (int)SCREEN_CWORLD_FOCUS_DETAILS_BACK == (int)CW_T_DETAILS_BACK
				   && (int)SCREEN_CWORLD_FOCUS_TAB_LOAD == (int)CW_T_TAB_LOAD
				   && (int)SCREEN_CWORLD_FOCUS_TAB_CREATE == (int)CW_T_TAB_CREATE
				   && (int)SCREEN_CWORLD_FOCUS_TAB_JOIN == (int)CW_T_TAB_JOIN,
			   "screen_cworld_focus drifted from cworld_target");
int screen_cworld_focus_target(void) { return cworld_focus_target(); }
/* UI card 04: the locked Create tab has no Details card; always false. */
bool screen_cworld_details_open(void) { return false; }
int screen_cworld_osk_profile(void) { return form.editing ? osk.profile : -1; }
int screen_cworld_osk_target(void) { return form.editing ? osk.target : -1; }
unsigned screen_cworld_text_signature(void) {
	unsigned h = 2166136261u;
	for(const char* p = form.name; *p; p++)
		h = (h ^ (unsigned char)*p) * 16777619u;
	h = (h ^ 0u) * 16777619u;
	for(const char* p = form.seed; *p; p++)
		h = (h ^ (unsigned char)*p) * 16777619u;
	return h;
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
void screen_cworld_test_derive_folder(const char* name, char* out,
									  size_t out_cap) {
	cworld_derive_folder(name, out, out_cap);
}

bool screen_cworld_test_resolve_seed(const char* text, int64_t* out) {
	return cworld_resolve_seed(text, out);
}

/* Read-only observers. Nothing outside a CAVEWII_CLIENT_INTERFACE_TEST build
 * can see them, and none of them sets state. */
struct cworld_form screen_cworld_test_snapshot(bool* details_is_open) {
	if(details_is_open)
		*details_is_open = false; /* UI card 04: no Details card */
	return form;
}

const char* screen_cworld_test_focus_name(void) {
	return cworld_target_names[cworld_focus_target()];
}

unsigned screen_cworld_test_last_submit(bool* seed_set, int64_t* seed) {
	if(seed_set)
		*seed_set = test_submit_seed_set;
	if(seed)
		*seed = test_submit_seed;
	return test_submits;
}

/* UI card 04: the two lines under the rows and the A hint's word, exactly
 * as render2D draws them. Returns true when line 0 is the failed create. */
bool screen_cworld_test_info(const char* line[2], const char** a_label) {
	if(a_label)
		*a_label = cworld_a_label(cworld_focus_target());
	return cworld_info_lines(line);
}

/* The drawn rect of a target id (enum screen_cworld_focus values), the SAME
 * rect the pointer hit-tests; false (empty) for a retired id. */
bool screen_cworld_test_target_rect(int target, int width, int height, int* x,
									int* y, int* w, int* h) {
	struct fep_rect r = cworld_target_rect(width, height, target);
	if(x) *x = r.x;
	if(y) *y = r.y;
	if(w) *w = r.w;
	if(h) *h = r.h;
	return r.w > 0 && r.h > 0;
}

/* The hint row as render2D lays it out (labels in draw order). */
int screen_cworld_test_hint_labels(int width, int height, const char** labels,
								   int cap) {
	struct gutil_hint_row row;
	if(!cworld_hint_row(width, height, &row))
		return 0;
	int n = 0;
	for(int k = 0; k < row.count && n < cap; k++)
		labels[n++] = row.cells[k].label;
	return n;
}
#endif

struct screen screen_create_world = {
	.reset = screen_cworld_reset,
	.update = screen_cworld_update,
	.render2D = screen_cworld_render2D,
	.render3D = NULL,
};
