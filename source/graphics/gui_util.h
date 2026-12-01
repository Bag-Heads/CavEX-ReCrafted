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

#ifndef GUI_UTIL_H
#define GUI_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../item/item_types.h"
#include "../platform/input.h"
#include "../platform/texture.h"
#include "menu_focus.h"
#include "gfx_settings.h"

struct input_player_frame;
int gutil_prompt_glyph(int x, int y, int size, int glyph);
int gutil_prompt_glyph_gray(int x, int y, int size, int glyph, uint8_t gray);
/* The width gutil_prompt_glyph(_gray) DRAWS for `glyph` at `size` (0 when
 * undrawable): size, 2*size for the wide PC cap (cells 45+46, approved atlas
 * only), a chord size + size/2 + size. Every layout measures with this. */
int gutil_prompt_glyph_width(int glyph, int size);
/* PC caps (10-31): where the key name lands on a cap `cap_w` wide drawn at
 * `size` (relative to the cap's top-left) and its font scale (size/2, or
 * size/4 when wider than the face). False for no label. */
bool gutil_pc_cap_label_rect(const char* label, int cap_w, int size, int* x,
							 int* y, int* w, int* h, int* scale);
/* Classic shoulder keycaps (maintainer 10-31): approved-controls.png cells
 * 22 L, 23 R, 14 ZL, 15 ZR are blank caps; gutil_prompt_glyph(_gray) letters
 * them with the ACTIVE pack font through gutil_text_rgb: size/2 text,
 * (20,20,20) times the glyph's gray, no shadow, the font's own one-unit
 * letter gap (2 px at 32), centred horizontally, vertical centre at 14.1/32
 * of the glyph. Not drawn when the cell comes from the fallback controls.png.
 * _label: the letters of `cell`, or NULL. _rect: where the 7-row letters'
 * ink lands, relative to the glyph's top-left (false when not a keycap). */
const char* gutil_keycap_label(int cell);
bool gutil_keycap_label_rect(int cell, int size, int* x, int* y, int* w,
							 int* h);
/* picture is an enum controller_picture from the detected device. */
int gutil_controller_picture_width(int picture, int height);
void gutil_controller_picture(int x, int y, int width, int height, int picture);
/* DESIGN-GAPS-2: the controller SILHOUETTE of the pictures (r10 pause, r20
 * pause-split, bC lost / lost-split / toast: render_astra.py silhouette()) --
 * the controller picture's outline filled dark (41,43,48) with pale relief
 * dots -- drawn slightly smaller than the pictures (maintainer call 6,
 * 2026-11-23: at most 37 x 28, so it sits fully inside a badge's edge
 * bands; the pictures' art is at most 44 x 33). Each is two white masks in
 * gui/controller-pictures.png (the outline at y 148, its relief dots at
 * y 188; tool: merge/design-gaps-2/make_silhouettes.py), drawn 1:1 as two
 * tinted quads, never scaled. The inks are the pictures' on a light box
 * and, by the kit's ink
 * rule (MENU_MATERIAL_INK_CONTRAST), the pack's ink + the box's colour on a
 * box that is not light enough (Isabella II): gutil_controller_silhouette_inks.
 * _size: the art's width and height (false: no silhouette for `picture`).
 * gutil_controller_silhouette: its top-left corner at x, y.
 * _centred: centred in the box. */
#define GUTIL_SILHOUETTE_R 41
#define GUTIL_SILHOUETTE_G 43
#define GUTIL_SILHOUETTE_B 48
void gutil_controller_silhouette_inks(uint8_t body[3], uint8_t relief[3]);
bool gutil_controller_silhouette_size(int picture, int* width, int* height);
void gutil_controller_silhouette(int x, int y, int picture);
void gutil_controller_silhouette_centred(int x, int y, int width, int height,
										 int picture);
void gutil_menu_hint_owned(const struct input_player_frame* input, int x, int y,
						   enum input_button b, const char* text);
struct controller_card;
struct input_connection_notice;
struct input_inventory;
/* The approved A cell (0 Remote/Nunchuk, 10 Classic, 32 GameCube) of the
 * device the title's "Press A to join" offers: the inventory's join offer, or
 * on handover the first other connected, unassigned, eligible device (Wii
 * Remote channels, then GameCube ports). -1 when no such device is detected:
 * the prompt then draws its text alone, with no glyph and no icon spacing. */
int gutil_join_offer_cell(const struct input_inventory* inventory);
/* Presentation-only: draw join prompts and notice cards from `inventory`
 * instead of input_devices() (NULL restores it). Used by the PC capture
 * override on the title screen and by headless tests; never by gameplay. */
void gutil_join_inventory_override(const struct input_inventory* inventory);
int gutil_connection_notice_width(unsigned player,bool split,bool header);
/* Where an UNMOUNTED controller notice goes (notice-spot-1031). While a
 * screen's content renders, every gutil_text* call (headings, tab and button
 * labels, captions) and every declared keep-out (art such as the title logo)
 * is recorded. gutil_notice_free_spot always answers the fixed top-left anchor
 * (GUTIL_NOTICE_ANCHOR_X, _Y) -- the spot gameplay uses -- nudged DOWN, same
 * left edge, to just below any heading it would touch (4 px margin) while the
 * card stays in the top quarter. It never moves to another corner. Returns
 * false (and the bare anchor) only when no in-band spot clears the content. */
#define GUTIL_NOTICE_ANCHOR_X 24
#define GUTIL_NOTICE_ANCHOR_Y 16
/* Card A (maintainer pick 10-31): the floating notice card is 32 tall, Beta
 * grey 198 with a bevel and a 2 px dark edge OUTSIDE its bounds, text grey 40
 * at 16 px; picture, glyph and battery are 24 px, all on one centre line. */
#define GUTIL_NOTICE_CARD_H 32
#define GUTIL_NOTICE_TEXT 16
#define GUTIL_NOTICE_INK 40
void gutil_text_log_begin(void);
void gutil_text_log_end(void);
void gutil_keepout(int x, int y, int w, int h);
/* Recorded text/keep-out rects a w x h card at x,y would touch (4 px margin). */
int gutil_notice_spot_hits(int x, int y, int w, int h);
bool gutil_notice_free_spot(int width, int height, int card_w, int card_h,
	int* x, int* y);
/* "Pointer out of view - Use stick" is gameplay advice: menus have the
 * D-pad, so it is not shown while a menu is the current screen (#02). */
void gutil_notices_menu_context(bool menu);
/* r20 join-split (DESIGN-BUILD 11-22 lane 3): while Player 2's joining pane
 * is on screen it says "Joining as Player 2" and carries Cancel in its own
 * hint row, so the pre-admission join notice card (JOIN_OFFERED, on Player
 * 1's coordinates) is not drawn. Every other card -- "Could not join", a
 * lost controller, battery -- is unaffected. main.c sets it every frame. */
void gutil_notices_join_pane(bool shown);
void gutil_connection_notices(unsigned player,bool split,int x,int y,int width,int height);
/* Approved 16px recipe/manual strip; coordinates are the exact card bounds. */
void gutil_connection_notices_mini(unsigned player,bool split,int x,int y,int width,int height);
void gutil_connection_notices_in_header(unsigned player,bool split,int x,int y,int width,int height);
/* UI card 10 r2 (lead OK, ADDITIVE -- the notice functions above are
 * byte-identical): the locked light-card toast (bC-fable-toast-connected,
 * bC-fable-reconnected) for the owner's newest live notice, in a height the
 * CALLER gives. 40 px or more and no Join/Retry action: the picture's two
 * lines -- "Player N" in blue, what happened under it ("Controller
 * connected" / "Controller is back", any other notice its own words), the
 * controller picture left, a green tick right for the two connection
 * events; GUTIL_TOAST_W wide at most. Lower heights (down to 16): ONE line
 * -- picture, the notice's own words, its actions -- with every child on
 * the card's centre line. `any_event` false draws only the connected /
 * reconnected toast (gameplay); true draws every notice kind (Pause, whose
 * slot is too low for the legacy cards).
 *   _width: the toast's natural width at `height`, 0 when there is nothing
 *           to draw.
 *   draw:   at (x, y), at most `width` wide (the words are cut with "..."),
 *           exactly `height` tall; false when nothing was drawn.
 *   _top:   the gameplay placement -- centred, GUTIL_TOAST_H tall, at
 *           GUTIL_TOAST_TOP_FULL (a split pane: the pane's 24 px margin);
 *           `out` gets the rectangle; `draw` false only measures. */
struct gutil_button_bounds;
/* DESIGN-GAPS-2: the two-line card is bC-fable-toast-connected.png (render_bC
 * card()): 304 x 56, the silhouette centred in a 44 px column 14 px in, the
 * name 20 px at (+70, +9), the words 14 px at (+70, +33), the tick's 16 x 12
 * box at (w - 34, +22). */
#define GUTIL_TOAST_W 304
#define GUTIL_TOAST_H 56
#define GUTIL_TOAST_TEXT_X 70
#define GUTIL_TOAST_NAME_Y 9
#define GUTIL_TOAST_NAME_SIZE 20
#define GUTIL_TOAST_WORDS_Y 33
#define GUTIL_TOAST_WORDS_SIZE 14
#define GUTIL_TOAST_TICK_RIGHT 34
#define GUTIL_TOAST_TICK_Y 22 /* card(): S.tick(x + w - 34, y + 20) paints 2 rows under its y */
#define GUTIL_TOAST_LINE_H 32
#define GUTIL_TOAST_TOP_FULL 30
#define GUTIL_TOAST_TOP_SPLIT 24
int gutil_connection_toast_width(unsigned player,bool split,bool any_event,int height);
bool gutil_connection_toast(unsigned player,bool split,bool any_event,int x,int y,int width,int height);
bool gutil_connection_toast_top(unsigned player,bool split,int width,int height,bool draw,
	struct gutil_button_bounds* out);
int gutil_control_icon_owned(const struct input_player_frame* input, int height,
	int x, enum input_button b, const char* str);
int gutil_control_icon(int x, enum input_button b, const char* str);
// Native menu prompts: explicit position, 16px text at GUI scale 2.
void gutil_menu_hint(int x, int y, enum input_button b, const char* text);
/* critique-1028: player-explicit forms (split panes use their own frame). */
void gutil_menu_hint_player(unsigned player, int x, int y, enum input_button b,
	const char* text);
int gutil_control_icon_player(unsigned player, int x, enum input_button b,
	const char* str);
/* THE CONTEXTUAL NAVIGATION HINT (Astra ruling 6, push-0921 A19): one line of
 * menu text centred in the free 24 px band directly ABOVE a list screen's
 * action strip -- "RIGHT: actions" while the ring is on a list row, "UP: list"
 * while it is on the strip. TEXT ONLY and deliberately so: the approved button
 * glyph is 32 px and does not fit the band, and ruling 6 refused both moving
 * the strip and inventing a half-size glyph. `strip_top` is the y of the
 * strip's FIRST button row in pixels, i.e. the screen's own rect function's
 * answer -- never a literal -- so the hint follows the layout it sits under.
 * A NULL or empty `text` draws nothing, which is how a screen says "hidden"
 * (pointer-owned focus, or a ring position with nothing to point at).
 *
 * _rect returns exactly what _draw would cover, so a headless test can assert
 * the band is clear of both neighbours without calling render2D. Both read
 * the same geometry, so they cannot drift. */
struct gutil_button_bounds gutil_menu_nav_hint_rect(int width, int strip_top,
													const char* text);
void gutil_menu_nav_hint(int width, int strip_top, const char* text);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* THE DRAW OBSERVER (push-0921 A23, review A20-2). The hint's whole
 * deliverable is a visible line of text, and until now the only evidence it
 * was on screen was four PC captures: the suite called the screens' pure
 * hint/rect functions itself, IN PARALLEL with render2D, so deleting the
 * gutil_menu_nav_hint(...) call out of either render2D left every test GREEN.
 *
 * This records what THIS function actually drew -- nothing else can reach it,
 * and it is written after the gutil_text call, so a hint that returns early
 * (no text, empty rect) records nothing. A test renders the real screen and
 * reads it; a deleted draw call then shows up as zero draws.
 *
 * Test builds only (CAVEWII_CLIENT_INTERFACE_TEST), like the screens' own
 * hooks: the shipped .dol carries none of it. */
void gutil_menu_nav_hint_observe_reset(void);
/* How many times gutil_menu_nav_hint DREW since the reset, and what the last
 * one drew (text NUL-terminated into `cap`, rect into `r` when non-NULL). */
unsigned gutil_menu_nav_hint_observed(char* text, size_t cap,
									  struct gutil_button_bounds* r);
#endif
/* The band's height: 12 units, 24 px at GUI scale 2 -- the measured gap
 * between the list viewport's bottom and the strip's first row on
 * screen_select_world / screen_multiplayer_setup. */
#define GUTIL_MENU_NAV_HINT_BAND (12 * GFX_GUI_SCALE)
/* Glyph-to-label gap of an ordinary menu hint (chest footers, Sort, options,
 * video settings, sign controls): 4 px in the approved designs. */
#define GUTIL_MENU_HINT_GAP (2 * GFX_GUI_SCALE)
/* IR jitter threshold of gutil_menu_pointer_focus (Astra ruling 5 D2): a
 * stationary sprite retakes menu focus from directional selection only once
 * it has moved at least this far (4 GUI units) from where it last rested. */
#define GUTIL_MENU_POINTER_JITTER (4 * GFX_GUI_SCALE)
/* The approved inventory/machine footer gap: 3 px, 6 px for Close. */
int gutil_footer_hint_gap(enum input_button b);
/* gutil_menu_hint_owned with an explicit glyph-to-label gap. */
void gutil_menu_hint_gap(const struct input_player_frame* input, int x, int y,
						 enum input_button b, const char* text, int gap);
/* Drawn width of a menu hint (glyph or 80 px chord + gap + label), for the
 * default 4 px gap and for an explicit one. Footers space and centre on it. */
int gutil_menu_hint_width_owned(const struct input_player_frame* input,
								enum input_button b, const char* text);
int gutil_menu_hint_width_gap(const struct input_player_frame* input,
							  enum input_button b, const char* text, int gap);

/* ---- the menu ACTIVATION rule (Astra ruling 2, push-0921 gate 2) --------
 *
 * ONE pure decision for "the player pressed activate; what happens?", shared
 * by every menu that drives a pointer and a directional ring through
 * gutil_menu_pointer_focus. That helper decides who OWNS focus and is
 * deliberately unchanged; this one decides what a PRESS does, and it is the
 * only thing allowed to answer that question -- a caller must not fall
 * through to another activation path after asking (ruling 2 item 1).
 *
 * The rule, with Astra ruling 5 D2's last-input-wins extension:
 *   (1) pointer valid AND hovering a target T
 *         T disabled            -> NOTHING; the press is CONSUMED (never a
 *                                  fallback to some other selected control)
 *         T == selected         -> ACTIVATE(T)
 *         T != selected         -> FOCUS_ONLY(T): the highlight jumps under
 *                                  the sprite, the press is consumed, and the
 *                                  NEXT (fresh) press activates
 *       Astra ruling 5 D2: after directional selection, a stationary sprite
 *       on a DIFFERENT enabled target yields to that ring selection. Moving
 *       past gutil_menu_pointer_focus's 4-GUI-unit threshold reassigns the
 *       selection with POINTER origin and restores the hover rule above.
 *       EXCEPT in a destructive confirmation (`destructive_dialog`, Astra
 *       D2-destructive ruling B): there the mismatch is always
 *       FOCUS_ONLY(T), regardless of origin, so a first A can never fire
 *       either answer while the sprite and the ring disagree.
 *   (2) pointer valid, hovering nothing -- decided by the SELECTION'S
 *       ORIGIN, i.e. WHO CHOSE what is highlighted (lead ruling R-A, which
 *       replaced "does the pointer own focus": ownership is recomputed from
 *       IR validity every frame, and that alone turned review A6-1's
 *       destructive confirm from NOTHING into ACTIVATE), narrowed by R-E
 *         origin DIRECTIONAL        -> ACTIVATE(selected) if it is a real,
 *                                      ENABLED target, else NOTHING
 *         origin POINTER or DEFAULT -> NOTHING. POINTER because what is
 *                                      highlighted is what the pointer itself
 *                                      armed; DEFAULT because a pointer user
 *                                      clicking the BACKGROUND of a
 *                                      sub-editor was firing its default
 *                                      Cancel and discarding the typing
 *                                      (review A9-2)
 *   (3) pointer invalid         -> ACTIVATE(selected) if it is a real,
 *                                   ENABLED target, else NOTHING. A DEFAULT
 *                                   selection does activate here: a Classic,
 *                                   a GameCube, or a Remote pointed away must
 *                                   be able to press A on a freshly opened
 *                                   screen.
 *   R-D, across (2) and (3): a DESTRUCTIVE selection additionally requires
 *        the player to have MEANT that target -- the sprite resting ON it
 *        (pointer valid AND hovered == selected) or a direction press having
 *        put the selection there. So "aim at Delete, lower the Remote (IR
 *        goes invalid), press A" is NOTHING, while a D-pad user who walked to
 *        Delete still deletes with one press (review A9-1, the last live
 *        descendant of C-1). Rule (1) needs no extra guard: a hover on the
 *        destructive target already satisfies it.
 *   R-B: a frame that ALSO carries a navigation edge decides NOTHING and the
 *        press is consumed. It outranks (1), (2) and (3), and it replaces the
 *        "decide against the last DISPLAYED selection" rule, which still
 *        fired the target the player was moving away from -- on a confirm,
 *        the destructive answer (review A6-6).
 *
 * Validity transitions alone never steal focus. A mismatched valid hover
 * consumes the press when the pointer/default owns selection; after a
 * direction press, the highlighted ring target fires while the sprite is
 * stationary. Pointer movement past the focus threshold takes ownership.
 *
 * Three obligations live in the CALLER, because they are about frames and
 * about state this function deliberately does not keep:
 *   - `navigated` must be true on any frame carrying a direction edge this
 *     screen acts on, so R-B can consume the press.
 *   - `selection_origin` must be MAINTAINED: POINTER wherever the screen
 *     assigns the selection from a hover, DIRECTIONAL wherever a direction
 *     press moves it, DEFAULT once on screen/modal entry. It must NEVER
 *     change on a pointer validity transition -- that is the whole point.
 *   - `pressed` must be a FRESH press edge: after a FOCUS_ONLY (and on modal
 *     entry) the activate button has to be released before it can press
 *     again, so one hold can never supply the second press.
 *
 * And one obligation about the REST of the frame (lead ruling R-C): a press
 * this helper CONSUMED -- any FOCUS_ONLY, and any NOTHING returned for a
 * press -- must not reach another handler in that same update. A remap that
 * puts activate and Close on one physical button otherwise turns one press
 * into a focus move AND a Close (review A6-4).
 */

/* Target ids are opaque: the helper only ever compares them for equality.
 * Every screen numbers its own controls (and list rows) in one id space. */
#define GUTIL_MENU_TARGET_NONE (-1)

enum gutil_menu_activation {
	GUTIL_MENU_NOTHING = 0, /* the press is consumed; nothing activates */
	GUTIL_MENU_FOCUS_ONLY,  /* the press only moves the highlight */
	GUTIL_MENU_ACTIVATE,    /* activate `target` */
};

/* WHO CHOSE the current selection. Sticky: it changes only when the player
 * acts, never when IR validity flips. */
enum gutil_menu_origin {
	GUTIL_MENU_ORIGIN_DEFAULT = 0, /* the screen/modal picked it on entry */
	GUTIL_MENU_ORIGIN_DIRECTIONAL, /* a direction press moved it */
	GUTIL_MENU_ORIGIN_POINTER,     /* a hover assignment or a FOCUS_ONLY */
};

struct gutil_menu_activate_state {
	bool pressed;       /* a FRESH activate edge on this frame */
	bool navigated;     /* a direction edge on this frame (R-B) */
	bool pointer_valid; /* input_pointer() said yes this frame */
	enum gutil_menu_origin selection_origin;
	int hovered; /* target under the sprite, or ..._NONE */
	bool hovered_enabled;
	int selected; /* the HIGHLIGHTED target, or ..._NONE */
	bool selected_enabled;
	/* This selection DESTROYS something if activated -- the caller says so,
	 * because only it knows (R-D). A control that merely OPENS a confirmation
	 * is not destructive: the confirmation is where the destructive answer
	 * lives, and that dialog declares it. */
	bool selected_destructive;
	/* This WHOLE DIALOG is a destructive confirmation -- one whose answers
	 * include ending a session, deleting or overwriting saved data, or
	 * discarding work (split Turn off, Delete world, Remove server, Confirm
	 * save and quit, Discard sign edits). A per-dialog property the caller
	 * declares; it qualifies Astra ruling 5 D2 (Astra D2-destructive ruling,
	 * 2026-09-24, option B): with a valid pointer hovering an enabled
	 * button OTHER than the selected one, the press is ALWAYS FOCUS_ONLY
	 * onto the hovered button, whatever the selection's origin -- it
	 * executes neither answer. The next FRESH press, focus now reconciled
	 * (hovered == selected), activates under rule (1). Without a mismatch
	 * nothing changes: rules (1)-(3), R-D and the dialog's safe default
	 * apply as before. False on every other screen, which keeps D2. */
	bool destructive_dialog;
	/* The HOVERED target is a list row whose activation only SELECTS it --
	 * it never launches, applies, opens or destroys anything (the Load
	 * world list, the Texture packs list). The caller says so, because only
	 * it knows. When the sprite rests on such a row while the selection is
	 * elsewhere, rule (1)'s FOCUS_ONLY is replaced by ACTIVATE(hovered): one
	 * click chooses the row (ui-build-1026 T01, design-hub-1024 REPORT 1-2).
	 * This is safe because "activating" the row is itself only a selection;
	 * the explicit action (Play, Apply) still needs its own fresh press with
	 * the sprite ON it. Everything else is unchanged: the press must be
	 * fresh, R-B still consumes it, a disabled row still consumes it, D2
	 * (a DIRECTIONAL selection with a stationary sprite) still wins, and a
	 * destructive_dialog ignores this flag (ruling B's FOCUS_ONLY stays).
	 * False on every other target, which keeps rule (1) exactly. */
	bool hovered_selects_only;
};

struct gutil_menu_decision {
	enum gutil_menu_activation action;
	int target;   /* ACTIVATE / FOCUS_ONLY: the id. Otherwise ..._NONE. */
	int selected; /* the selection this press leaves behind -- only
				   * FOCUS_ONLY ever changes it. */
	enum gutil_menu_origin selection_origin; /* its origin afterwards; only
											  * FOCUS_ONLY changes it, to
											  * POINTER. */
};

struct gutil_menu_decision
gutil_menu_activate_decide(struct gutil_menu_activate_state in);

/* THE SETTLED-POINTER RULE (UI card 10 r3): struct gutil_settle,
 * gutil_settle_lost and gutil_settled_activate are declared in menu_focus.h
 * (state without renderer dependencies, beside gutil_menu_focus -- owner
 * structs embed it), static inline there: gui_util.c is unchanged. */

// Read-only accessor for the 256-entry glyph ink-width table
// gutil_reset_font() populates from the bound texture_font (glyph pixel
// width, measured off the real texture, scaled to an 8-unit space -- see
// gutil_reset_font's own comment). The SAME table gutil_font_width/
// gutil_text(_rgb) already read internally; exposed so a non-GL/GX consumer
// (render_sign_text_draw.c's world-space sign-text pass) can mirror this
// engine's GUI font metrics without linking a texture/GL context itself.
// Entries are only meaningful once gutil_reset_font has run at least once
// (texture.c's boot font load does this); pre-init entries are zero.
const uint8_t* gutil_font_glyph_widths(void);
void gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy, int width,
					   int height, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int width,
				   int height);
void gutil_texquad_rt(int x, int y, int tx, int ty, int sx, int sy, int width,
					  int height);
void gutil_texquad_rt_any(int x, int y, float angle, int tx, int ty, int sx,
						  int sy, float width, float height);
void gutil_bg(void);
void gutil_reset_font(struct tex_gfx* tex);
int  gutil_font_width(const char* str, int scale);
void gutil_text(int x, int y, const char* str, int scale, bool shadow);
// gutil_text with an explicit BASE color (Beta FontRenderer's color param --
// e.g. GuiButton's 0xE0E0E0 idle / 0xFFFFE0 hover, which the 16-entry chat
// palette cannot express). Section-sign codes still override mid-string,
// exactly like Beta.
void gutil_text_rgb(int x, int y, const char* str, int scale, bool shadow,
					uint8_t r, uint8_t g, uint8_t b);
// gutil_text_rgb with an explicit vertex ALPHA (shadow inherits it, like
// Beta's drawStringWithShadow carrying the packed-color alpha through both
// passes). Caller owns the blending bracket -- alpha < 255 only reads
// correctly with gfx_blending(MODE_BLEND) + gfx_alpha_test(false) active
// (the chat-fade consumer in screen_ingame.c is the precedent).
void gutil_text_rgba(int x, int y, const char* str, int scale, bool shadow,
					 uint8_t r, uint8_t g, uint8_t b, uint8_t a);
// Rotated, horizontally-centered text for the title splash (GuiMainMenu's
// glTranslate/glRotate/glScale transform, which the 2D pass has no matrix
// stack for): the string is centered on the anchor with its top one glyph
// height above it (Beta draws at local (0,-8) inside the scaled space) and
// every glyph quad's corners are pre-rotated as one rigid unit. The shadow
// offset rotates WITH the string, exactly like Beta's in-matrix shadow.
// Section-sign codes are not processed (the splash is a plain string).
void gutil_text_rot(int anchor_x, int anchor_y, const char* str, int scale,
					float angle_deg, bool shadow, uint8_t r, uint8_t g,
					uint8_t b);
void gutil_text_rot_zoom(int anchor_x, int anchor_y, const char* str, int scale,
                        float angle_deg, float zoom, bool shadow,
                        uint8_t r, uint8_t g, uint8_t b);
void gutil_draw_item(struct item_data* item, int x, int y, int layer);
void gutil_draw_item_sized(struct item_data* item, int x, int y, int size, int layer);

// Beta GuiTextField.drawTextBox [740c583]: 0xA0A0A0 border rect, black
// fill, 0xE0E0E0 text at (x+4, y+(h-8)/2), and -- while show_cursor -- the
// trailing '_' blink glyph. (x, y) are PHYSICAL pixels; w_units logical
// (field height is Beta's fixed 20 units). Callers own the blink cadence
// (cursorCounter/6 % 2 at 20 Hz) and focus state.
void gutil_text_field(int x, int y, int w_units, const char* text,
					  bool show_cursor);

/* Shared Beta GuiButton geometry. x/y are physical pixels; width is in
 * logical GUI units, matching the decompile constructors. */
struct gutil_button_bounds {
	int x;
	int y;
	int width;
	int height;
};

struct gutil_button_bounds gutil_button_rect(int x, int y, int w_units);
void gutil_menu_focus_border(const struct gutil_button_bounds* bounds);
bool gutil_button_hit(const struct gutil_button_bounds* bounds, float x,
					  float y);
void gutil_button_draw(int x, int y, int w_units, const char* label,
					   bool enabled, bool hover);

// Pure predicate backing the button half-split guard: true iff w_units
// splits losslessly into the shared draw's two texture halves (half*2 ==
// w_units). [740c583 GuiButton.drawButton] always halves via integer
// width/2; an odd w_units drops a 1-unit seam the old per-screen private
// draws (lw=bw/2, rw=bw-lw) would not have dropped (7a10eb4's recorded
// debt). gutil_button_draw_bg asserts this at the split site; exposed so
// the invariant is unit-testable without a GL context.
bool gutil_button_even_width(int w_units);

// Pure: charged width in PHYSICAL pixels for a dwell/hold-to-confirm fill
// at fill_frac (clamped to [0,1]) of a w_units-wide button -- the
// Wii-controller hold-to-confirm carve-out #2 (Beta's GuiButton has no
// dwell state). Exposed so the fill math is unit-testable without a GL
// context; gutil_button_draw_dwell is its only production caller.
int gutil_button_dwell_fill_px(int w_units, float fill_frac);

// Composes gutil_button's bg+label draw with an optional dwell/hold-to-
// confirm charge-fill overlay in between. fill_frac <= 0 draws no overlay
// -- output is then byte-identical to gutil_button_draw. Otherwise dims
// the button's UNFILLED remainder (black, alpha 110, untextured) between
// the bg and label draws so the label stays legible on top and the
// undimmed portion reads as charge filling left-to-right. See
// screen_death.c (the Respawn / Title-menu hold buttons) for the
// reference caller.
void gutil_button_draw_dwell(int x, int y, int w_units, const char* label,
							 bool enabled, bool hover, float fill_frac);

/* ---- THE HINT ROW (controller UI redesign, maintainer picks 2026-10-31) ---
 * ONE row of button prompts for every menu and the gameplay HUD: no glyph is
 * drawn inside a panel any more. Approved look (tmp/jobs/controller-ui-1031
 * screens.py row_big + WIRING-PLAN Q1): 24 px glyphs, 16 px white menu text,
 * on a black strip at alpha 120 that is 28 px tall (2 px above and below the
 * glyph) and pads its content 8 px left and right. Inside an item a pair of
 * glyphs (L+R "Category") is 4 px apart and the label starts 5 px after the
 * last glyph for A, adjusted for other cells' visible right edge; items are
 * 14 px apart.
 *
 * Placement, inside the frame x,y,width,height the caller hands over (the
 * whole screen, or one split pane):
 *   - the strip's bottom edge is 24 px above the frame's bottom full screen
 *     (TV-safe 456 of 480) and 16 px above it in a split pane (224 of 240);
 *   - LEFT: the strip starts at the TV-safe side edge, 5% of the width rounded
 *     up (41 at 802, 32 at 640); CENTRE: the strip is centred in the frame.
 *   Either way the strip stays between the two side edges.
 *
 * Overflow, in this order, never anything else: (1) the item gap shrinks from
 * 14 to 8; (2) items are dropped, lowest `priority` first (ties: the rightmost
 * first), and the gap is retried at 14 after every drop. An item with `keep`
 * (Close / Back) is never dropped and no label is ever truncated; when only
 * kept items remain and they still do not fit, the row is laid out at gap 8,
 * centred on the frame, and `fits` is false.
 *
 * Glyphs come ONLY from input->glyphs[role] (the owner's bound buttons). A
 * role with no drawable glyph draws nothing; an item none of whose roles has
 * one is left out (a label naming no button would be a lie). A chord draws
 * at gutil_prompt_glyph's own width (modifier + "+" + button, 60 px at 24 px);
 * the older 32 px helpers above are unchanged (their chord stays 80 px).
 *
 * The layout is pure (no gfx call) and the draw reads ONLY the layout, so the
 * pointer hit rectangle of an item is exactly what is drawn for it: the item's
 * glyph-to-label span, the strip's full height. */
#define GUTIL_HINT_ROW_MAX 8
#define GUTIL_HINT_GLYPH 24
#define GUTIL_HINT_TEXT (8 * GFX_GUI_SCALE)
#define GUTIL_HINT_STRIP_H 28
#define GUTIL_HINT_STRIP_ALPHA 120
#define GUTIL_HINT_PAD 8
#define GUTIL_HINT_PAIR_GAP 4
#define GUTIL_HINT_LABEL_GAP 5
/* Cell-to-label gap matching A's visible spacing on the selected sheet. */
int gutil_hint_label_gap(int glyph);
#define GUTIL_HINT_GAP 14
#define GUTIL_HINT_GAP_TIGHT 8
/* SPLITINV-MATCH (2026-11-23): the LOCKED menu hint row's spacing
 * (gutil_hint_row_layout_locked) is the approved pictures' (render_r20_
 * fable.py hint_row, full screen and split): every glyph takes its width + 2
 * (26 px for a 24 px glyph), the word starts 4 px after that pitch (6 px
 * after the last glyph's cell), hints stand 22 px apart, and the row is
 * centred as the picture centres it (start = centre - total / 2). A row
 * that does not fit at 22 falls back to GUTIL_HINT_GAP, then _TIGHT. The
 * legacy entry (gutil_hint_row_layout: the play HUD, title, death) keeps
 * its own gaps and the per-glyph table (gutil_hint_label_gap). */
#define GUTIL_HINT_ROW_PAIR_GAP 2
#define GUTIL_HINT_ROW_WORD_GAP 6
#define GUTIL_HINT_ROW_GAP 22
#define GUTIL_HINT_BOTTOM_FULL 24
#define GUTIL_HINT_BOTTOM_SPLIT 16
/* KIT (DESIGN-BUILD 11-22), hint style B: the black drop shadow's offset
 * (right and down, under words and glyphs), and how far a split pane's words
 * sit above the full-screen centre line (pane base + 182). */
#define GUTIL_HINT_SHADOW 2
#define GUTIL_HINT_SPLIT_TEXT_UP 1
enum gutil_hint_align { GUTIL_HINT_ALIGN_LEFT, GUTIL_HINT_ALIGN_CENTRE };
struct gutil_hint_item {
	enum input_button roles[2];
	int role_count;    /* 1 or 2; 0 reads as 1 */
	const char* label; /* never truncated */
	int priority;      /* higher stays longer when the row overflows */
	bool keep;         /* Close / Back: never dropped */
};
struct gutil_hint_cell {
	int item; /* index into the caller's items[] */
	/* Pointer hit area == drawn extent: glyph(s) to label end, strip height. */
	struct gutil_button_bounds rect;
	int glyph_count;
	int glyph[2], glyph_x[2], glyph_w[2]; /* glyph codes from input->glyphs */
	const char* label;
	int label_x, label_w;
	/* UI card 01: a LEGEND (the D-pad "Move") is drawn like any hint but
	 * names no action, so gutil_hint_row_hit never returns it. Only the
	 * locked layout sets it; legacy rows never do. */
	bool legend;
};
struct gutil_hint_row {
	struct gutil_button_bounds strip; /* width 0: nothing to draw */
	int glyph_y, text_y, gap;
	bool fits;
	/* Locked policy only: the reserved cells did not fit with their labels,
	 * so they are drawn glyph-only (legends first, then every reserved
	 * cell). Always false for the legacy row. */
	bool labels_dropped;
	int count;
	struct gutil_hint_cell cells[GUTIL_HINT_ROW_MAX];
	/* Caller item indices NOT drawn (no glyph, over the cap, or no room), in
	 * caller order. The action stays bound and reachable; the row only stops
	 * advertising it. Reported, never silent. */
	int omitted_count;
	int omitted[GUTIL_HINT_ROW_MAX];
};
/* Returns the TV-safe side margin used for `width`: ceil(width * 5 / 100). */
int gutil_hint_row_margin(int width);
/* Lays out at most GUTIL_HINT_ROW_MAX items (more are ignored). Returns true
 * when at least one item is laid out. */
bool gutil_hint_row_layout(const struct input_player_frame* input, int x,
						   int y, int width, int height, bool split,
						   enum gutil_hint_align align,
						   const struct gutil_hint_item* items, int count,
						   struct gutil_hint_row* out);
/* The caller's item index under (px, py), or -1. A legend cell is never hit. */
int gutil_hint_row_hit(const struct gutil_hint_row* row, float px, float py);
void gutil_hint_row_draw(const struct gutil_hint_row* row);

/* UI card 01 -- THE LOCKED HINT POLICY (DESIGN-LOCK: "max 5 hints full / 4
 * split", D-pad "Move" shown, Close/Back always). OPT-IN: legacy screens keep
 * gutil_hint_row_layout above, byte-identical. Differences from it:
 *   - at most GUTIL_HINT_CAP_FULL (5) cells full-screen, GUTIL_HINT_CAP_SPLIT
 *     (4) in a split pane;
 *   - `keep` items AND legends (bit k of `legends` set = items[k] is a
 *     legend, e.g. the D-pad "Move") are RESERVED: chosen before any
 *     optional hint and never dropped, by the cap or by width; a legend cell
 *     is drawn but never hit;
 *   - the row lives inside `safe` (the pane's safe rectangle, menu_safe_rect):
 *     the strip's bottom edge is safe's bottom, it is centred on safe (LEFT:
 *     starts at safe.x), and the room is safe's width less the strip pads;
 *   - reserved items COUNT toward the cap. When the reserved cells alone do
 *     not fit (over the cap, or wider than the room even at the tight gap),
 *     the row fails SAFE: first the legends, then every reserved cell, are
 *     drawn glyph-only (labels_dropped); if that still does not fit, or the
 *     safe rectangle is shorter than one strip, NO row is returned (false,
 *     count 0, every item reported omitted). A returned row is therefore
 *     always inside `safe` and never over the cap.
 * Widths are measured exactly as above: the real pack font at
 * GUTIL_HINT_TEXT and the owner's own glyphs/chords from `input`. */
#define GUTIL_HINT_CAP_FULL 5
#define GUTIL_HINT_CAP_SPLIT 4
bool gutil_hint_row_layout_locked(const struct input_player_frame* input,
								  struct gutil_button_bounds safe, bool split,
								  enum gutil_hint_align align,
								  const struct gutil_hint_item* items,
								  int count, unsigned legends,
								  struct gutil_hint_row* out);
/* The same policy with an explicit cell cap (1..GUTIL_HINT_ROW_MAX; anything
 * else = the policy's own 5 / 4). GC-X-MANUAL-CRAFTING (maintainer
 * 2026-11-26, "keep Tab shown"): ONLY the split crafting station's recipe
 * row passes 5 (Move / Craft / Tab / Manual grid / Close); every other row
 * keeps gutil_hint_row_layout_locked. */
bool gutil_hint_row_layout_locked_cap(const struct input_player_frame* input,
									  struct gutil_button_bounds safe, bool split,
									  enum gutil_hint_align align,
									  const struct gutil_hint_item* items,
									  int count, unsigned legends, int cap,
									  struct gutil_hint_row* out);

/* ---- KIT (DESIGN-BUILD 11-22): the menu material ------------------------
 * The colours of the round-4 box: every shared painter below (light card,
 * well, title strip, name strip, tab strip) reads them from ONE material
 * instead of constants, so a texture pack can carry its own menu look.
 * 27 bytes, no texture, no heap, no file. The NEUTRAL set is Beta's own
 * container inks (panel 0xC6, light 0xFF, shadow 0x55, outline 0x00, strip
 * 0x8B, strip edge 0x37): until someone sets another material every painter
 * draws exactly what it drew before the kit.
 * API FROZEN after the kit commit (plan C/D: later changes need the lead). */
struct menu_material {
	uint8_t panel[3];      /* box fill */
	uint8_t light[3];      /* top/left bevel, the well's bottom/right edge */
	uint8_t shadow[3];     /* bottom/right bevel */
	uint8_t outline[3];    /* the box outline */
	uint8_t strip[3];      /* well / title strip / name strip fill */
	uint8_t strip_edge[3]; /* the well's dark top/left edge */
	uint8_t tab_open[3];   /* the open tab's fill (the panel colour) */
	uint8_t tab_closed[3]; /* a closed tab's fill */
	uint8_t ink[3];        /* dark text on the panel and the open tab */
};
void menu_material_neutral(struct menu_material* out);
/* The material the painters use now (never NULL). */
const struct menu_material* menu_material_get(void);
/* Sets it (copied); NULL restores the neutral set. Main thread, between
 * frames (a pack load). */
void menu_material_set(const struct menu_material* m);
/* Dark text on the box or on the open tab, as the three colour arguments of
 * gutil_text_rgb: the material's ink (Beta's 0x404040 on a light box, white
 * on a pack whose box is dark). */
/* Review round 2 (Astra): a caller that kept its OWN literal dark ink on a
 * kit box or on the pack's paper (53, 0x30, ...) asks here: on a box whose
 * ink is Beta's (0x40 -- every Beta-coloured pack, the neutral material) the
 * caller's literal comes back, so those frames stay byte-identical; on any
 * other box (Isabella II's dark panel -> white ink) the material's ink. */
static inline void gutil_card_ink(uint8_t beta_literal, uint8_t out[3]);
#define GUTIL_INK_RGB \
	menu_material_get()->ink[0], menu_material_get()->ink[1], \
		menu_material_get()->ink[2]
static inline void gutil_card_ink(uint8_t beta_literal, uint8_t out[3]) {
	const struct menu_material* m = menu_material_get();
	bool beta = m->ink[0] == 0x40 && m->ink[1] == 0x40 && m->ink[2] == 0x40;
	for(int k = 0; k < 3; k++)
		out[k] = beta ? beta_literal : m->ink[k];
}

/* PACK MATERIAL (plan R2.3 / R3.2; maintainer Q5 = A, each pack's own art;
 * all of it lives in graphics/menu_material.c, which depends on nothing).
 * The loader samples six texels of the active pack's gui/crafting.png --
 * menu_material_sample_at[k] = {x, y} on Beta's 256 grid (an HD sheet is
 * sampled at the scaled place) -- and builds the material from them:
 *   - every sample goes through the Wii's RGB5 round trip (menu_material_rgb5;
 *     on PC too, so both platforms agree);
 *   - a sample whose canonical form equals the canonical form of the neutral
 *     constant takes the constant itself (a genuine Beta sheet = today's
 *     menus, byte for byte); any other value is used in canonical form;
 *   - an invalid sample, or one that is not in the opaque RGB5 form
 *     (menu_material_opaque), leaves that field neutral;
 *   - the open tab is the box fill, a closed tab the fill * 0x71 / 0xC6;
 *   - ink stays Beta's 0x40 unless the box is less than
 *     MENU_MATERIAL_INK_CONTRAST luma above it; then it is white. */
/* The player's own label on a kit box ("Player N" on the controller toast
 * and cards; lead request 2026-11-22, the rule lane 2 uses for its badge in
 * local_pause.h): Beta-blue (30,70,140) while the pack's box is at least
 * MENU_MATERIAL_INK_CONTRAST luma above it -- the neutral material and every
 * light pack, byte-identical frames -- and the pack's ink on a box that is
 * not (Isabella II's dark box, where the blue was dim: white). */
#define GUTIL_PLAYER_LABEL_R 30
#define GUTIL_PLAYER_LABEL_G 70
#define GUTIL_PLAYER_LABEL_B 140
static inline void gutil_player_label_rgb(uint8_t out[3]);
enum menu_material_sample {
	MENU_MATERIAL_SAMPLE_PANEL,
	MENU_MATERIAL_SAMPLE_LIGHT,
	MENU_MATERIAL_SAMPLE_SHADOW,
	MENU_MATERIAL_SAMPLE_OUTLINE,
	MENU_MATERIAL_SAMPLE_STRIP,
	MENU_MATERIAL_SAMPLE_STRIP_EDGE,
	MENU_MATERIAL_SAMPLES,
};
#define MENU_MATERIAL_INK_CONTRAST 96
static inline void gutil_player_label_rgb(uint8_t out[3]) {
	const struct menu_material* m = menu_material_get();
	out[0] = GUTIL_PLAYER_LABEL_R;
	out[1] = GUTIL_PLAYER_LABEL_G;
	out[2] = GUTIL_PLAYER_LABEL_B;
	int box = (299 * m->panel[0] + 587 * m->panel[1] + 114 * m->panel[2]) / 1000;
	int word = (299 * out[0] + 587 * out[1] + 114 * out[2]) / 1000;
	if(box - word < MENU_MATERIAL_INK_CONTRAST)
		for(int k = 0; k < 3; k++)
			out[k] = m->ink[k];
}
extern const uint8_t menu_material_sample_at[MENU_MATERIAL_SAMPLES][2];
uint8_t menu_material_rgb5(uint8_t v);
bool menu_material_opaque(uint8_t alpha);
void menu_material_from_samples(const uint8_t rgba[MENU_MATERIAL_SAMPLES][4],
								const bool valid[MENU_MATERIAL_SAMPLES],
								struct menu_material* out);
/* The armour outline source (lead ruling 2026-11-22): NULL (the default) =
 * the active pack's own items.png column 15; otherwise a 16x64 strip cut
 * from the BUNDLED pack's items.png (helmet, chest, legs, boots top to
 * bottom), which the loader installs when the active pack has no outline
 * art. gutil_armour_outline reads it; the caller's call does not change. */
void menu_armour_outline_set_strip(struct tex_gfx* strip);
struct tex_gfx* menu_armour_outline_strip(void);

/* UI card 01 -- shared paint (DESIGN-LOCK "Round 4 look"). All draw a fixed
 * number of untextured quads plus the existing font; no texture, no heap. */
/* The light bevelled card: dark outline, white top/left, Beta-grey fill,
 * dark bottom/right; each edge one GUI unit. */
void gutil_light_card(const struct gutil_button_bounds* r);
/* SPLITINV-MATCH: gutil_light_card draws Beta's container frame (notched
 * 1-unit outline, 2-unit light band top / left, 2-unit shadow band bottom /
 * right) on any card at least this wide and tall; a smaller card keeps one
 * unit per edge. The frame's body -- the one outline quad that spans the
 * card's full width -- is {x, y + GUTIL_CARD_FRAME_BODY, w,
 * h - 2 * GUTIL_CARD_FRAME_BODY}. */
#define GUTIL_CARD_FRAME_MIN (12 * GFX_GUI_SCALE)
#define GUTIL_CARD_FRAME_BODY (3 * GFX_GUI_SCALE)
/* SPLITINV-MATCH: one raised tab of the split tab wheel -- the top of the
 * light card's frame, sides to the last row, no bottom edge; closed = under
 * a 65-alpha veil. */
void gutil_light_tab(const struct gutil_button_bounds* r, bool open);
/* The inset title strip: dark top/left, white bottom/right, mid-grey fill,
 * `title` white with shadow, 3 units in, vertically centred. The caller fits
 * the title (fep_text_fit) to r->width - 6 units. */
void gutil_title_strip(const struct gutil_button_bounds* r, const char* title);
/* KIT: the inset well alone (the title strip's box, list wells): dark
 * top/left, light bottom/right, strip fill; each edge one GUI unit. */
void gutil_well(const struct gutil_button_bounds* r);
/* KIT: the name strip of the split boxes (P20 chest-split: {40,b+121,270,30}):
 * a well, `name` white with shadow GUTIL_NAME_STRIP_PAD in from the left,
 * `right` (e.g. "x 64", "1 of 6"; NULL = none) pale and right-aligned the
 * same pad in from the right, both on one line (text top = y + 8 in a 30 px
 * strip). The caller fits `name` to the room left of `right`. */
#define GUTIL_NAME_STRIP_PAD 8
#define GUTIL_PALE 214
void gutil_name_strip(const struct gutil_button_bounds* r, const char* name,
					  const char* right);
/* KIT: one EMPTY armour slot's outline (rule: every box with armour slots
 * shows all four, never a blank slot): Beta's own slot outlines, items.png
 * column 15, row `piece` (0 helmet, 1 chest, 2 legs, 3 boots), drawn dark
 * inside the slot at (x, y) of side `extent` with a 3 px inset. One textured
 * quad. `items` is &texture_items (passed in, so link pools that never draw
 * armour need no items texture). A pack with no outline art there draws the
 * bundled pack's outlines instead (menu_armour_outline_strip, above). */
void gutil_armour_outline(struct tex_gfx* items, int x, int y, int extent,
						  int piece);
/* ONE highlight: the pack's own Beta button rows ([740c583 GuiButton]: idle
 * 66, hover 86, disabled 46) stretched to `r` (width an even number of GUI
 * units, at most 200 units; any height), label centred. Focused = the blue
 * hover row with Beta's hover ink 0xFFFFA0 (yellow); otherwise 0xE0E0E0, or
 * 0xA0A0A0 disabled. Draw it at the SAME bounds the pointer hit-tests. The
 * caller fits the label. */
void gutil_menu_row_draw(const struct gutil_button_bounds* r, const char* label,
						 bool enabled, bool focused);

/* critique-1028 restored CavEX hint row (rules in screen_ingame.c; drawn with gutil_control_icon_owned). */
#define SCREEN_INGAME_HINT_MAX 8
enum screen_ingame_hint_target {
	SCREEN_INGAME_HINT_NONE, SCREEN_INGAME_HINT_BLOCK, SCREEN_INGAME_HINT_ENTITY
};
enum screen_ingame_held {
	SCREEN_INGAME_HELD_NONE, SCREEN_INGAME_HELD_BLOCK, SCREEN_INGAME_HELD_FOOD,
	SCREEN_INGAME_HELD_AIR_USE, SCREEN_INGAME_HELD_OTHER
};
struct screen_ingame_hint_ctx {
	enum screen_ingame_hint_target target;
	const char* entity_left; /* the entity's leftClickText, or NULL */
	const char* entity_right;
	bool block_usable; /* the targeted block has onRightClick */
	enum screen_ingame_held held;
};
struct screen_ingame_hint {
	int button; /* enum input_button */
	const char* label;
};
/* hint-audit-1030: ONE table, gameplay ACTION -> the input ROLE the gameplay
 * code polls for it. The hint row names its buttons ONLY through this table,
 * and screen_ingame / local_menu_host poll the open and pause edges through
 * it too, so a label can never name a different role than the one that acts.
 * The per-device BUTTON comes from that role's binding (input_glyph_frame
 * over the same input_map the poller reads), so docs/controls_sheet.md ->
 * config_wii.json -> glyph is one chain; test_ui_geometry pins it per family.
 * (2026-10-30 real-Wii bug: the row used IB_INVENTORY, the menu CLOSE role,
 * and drew Remote "1" for Inventory; the open is A.) */
enum screen_ingame_action {
	SCREEN_INGAME_ACT_OPEN_INVENTORY,
	SCREEN_INGAME_ACT_JUMP,
	SCREEN_INGAME_ACT_BREAK, /* Mine / Punch / an entity's left-click text */
	SCREEN_INGAME_ACT_USE, /* Place / Use / Eat / an entity's right-click */
	SCREEN_INGAME_ACT_PAUSE,
	SCREEN_INGAME_ACT_COUNT
};
extern const enum input_button
	screen_ingame_action_role[SCREEN_INGAME_ACT_COUNT];
int screen_ingame_hint_row(const struct screen_ingame_hint_ctx* c,
	struct screen_ingame_hint out[SCREEN_INGAME_HINT_MAX]);
/* A2 (10-31): the gameplay HUD per pane. A pane at most
 * SCREEN_INGAME_SPLIT_PANE_H tall is a split pane (the 240 half of 480). */
#define SCREEN_INGAME_SPLIT_PANE_H 240
#define SCREEN_INGAME_ROW_HOTBAR_GAP 1
bool screen_ingame_split_pane(int height);
/* The hint row's band in a width x height pane: y/height are the strip's,
 * x/width the TV-safe span it may use. */
struct gutil_button_bounds screen_ingame_row_band(int width, int height);
int screen_ingame_hotbar_top(int height, int scale);
/* A pane whose disconnect card is up (its own split recovery, or the
 * single-player modal in P1's view) draws no gameplay HUD under the card. */
bool screen_ingame_card_hides_hud(bool pane_recovery, bool primary_recovery);
/* Every gameplay HUD rectangle of a pane, pane-local, for menus that must
 * keep clear of them (Q3: split panels end above the hearts). */
struct screen_ingame_hud_layout {
	struct gutil_button_bounds row;    /* the hint row band */
	struct gutil_button_bounds hotbar; /* bar + selection frame overhang */
	struct gutil_button_bounds hearts; /* hearts + armour + air block */
};
void screen_ingame_hud_layout(int width, int height,
	struct screen_ingame_hud_layout* out);
/* SPLITHUD-S (maintainer-approved design S, r23 NOTES.md + HAND-CROSSHAIR.md
 * F3): split PLAY draws the Beta HUD at GUI scale 1 in the normal Beta
 * layout, one scale for everything, no backings. Numbers for a 640x240 half:
 * hotbar 182x22 at (229,171), items 16x16 at (232+20k,174), selection frame
 * 24x24 at (228+20k,170), hearts 9x9 at (229+8k,161), hint glyph cells (24
 * px) from x 32 at y 194, words (8 px font) at y 202, crosshair 16x16 at
 * Beta's (w/2-7, h/2-7) = (313,113). Everything is anchored to the pane's
 * own width/height (bottom-up), so player 2's half uses the same numbers.
 * Full screen and the split MENUS keep screen_ingame_hud_layout above. */
#define SCREEN_INGAME_SPLIT_S_SCALE 1
#define SCREEN_INGAME_SPLIT_S_HOTBAR_UP 69 /* hotbar top = height - 69 */
#define SCREEN_INGAME_SPLIT_S_GLYPH_UP 46  /* hint glyph top = height - 46 */
#define SCREEN_INGAME_SPLIT_S_TEXT 8       /* hint words: Beta font at 1x */
#define SCREEN_INGAME_SPLIT_S_LABEL_GAP 2  /* glyph cell -> word */
#define SCREEN_INGAME_SPLIT_S_HINT_GAP 14  /* word -> next glyph */
struct screen_ingame_split_hud {
	struct gutil_button_bounds hotbar;    /* the 182x22 bar body */
	struct gutil_button_bounds selection; /* slot 0's 24x24 frame */
	struct gutil_button_bounds item;      /* slot 0's 16x16 icon */
	int slot_step;                        /* 20: slot k = slot 0 + 20k */
	int heart_x, heart_y;                 /* first heart; heart k at +8k */
	int hint_x, hint_glyph_y, hint_text_y, hint_room;
	struct gutil_button_bounds crosshair; /* 16x16 */
};
void screen_ingame_split_hud_layout(int width, int height,
	struct screen_ingame_split_hud* out);
/* r2 (Fable N2): a pane shorter than the screen is a split pane for the PLAY
 * HUD -- the settled 240-row half AND every frame of the 0.35 s join/leave
 * slide (split_layout.h), so the HUD never draws at scale 2 mid-slide and
 * snaps to S on the last frame. Full screen (height == gfx_height()) is not. */
bool screen_ingame_split_play_pane(int height);
/* The design-S hint row: at most `cap` cells, glyph cells GUTIL_HINT_GLYPH
 * (24) px from x at glyph_y, each word SCREEN_INGAME_SPLIT_S_TEXT px tall
 * starting SCREEN_INGAME_SPLIT_S_LABEL_GAP after its glyph, cells
 * SCREEN_INGAME_SPLIT_S_HINT_GAP apart, left-aligned. Overflow (count over
 * cap, or wider than `room`) drops the lowest `priority` non-keep item first
 * (ties: the rightmost); kept items are never dropped (`fits` false then).
 * Glyphs come only from input->glyphs (same rule as gutil_hint_row_layout).
 * strip = the drawn span, cell rects = glyph-to-word span x 24 rows. */
bool gutil_hint_row_layout_split_s(const struct input_player_frame* input,
	int x, int glyph_y, int room, int cap, const struct gutil_hint_item* items,
	int count, struct gutil_hint_row* out);
/* Draws a design-S row: per cell a hard black (+1,+1) shadow under the glyph
 * and the word, then the glyph and the white word. No backing. */
void gutil_hint_row_draw_split_s(const struct gutil_hint_row* row);
void screen_ingame_hint_items(const struct screen_ingame_hint* hints, int n,
	struct gutil_hint_item* items);
/* A5 (maintainer 10-31): the player's block coordinates and the frame rate,
 * always on in game outside F3, top-left of every pane just UNDER the notice
 * card area (card 32 tall at 24,16 plus its 2 px edge), so they never move
 * whether a card is up or not: "X: 123  Y: 64  Z: -45" then "60 FPS", 16 px
 * pack-font text with the usual shadow. ui.show_coordinates and ui.show_fps
 * (JSON true/false or 1/0, default true) switch each line. Pane-local. */
#define SCREEN_INGAME_COORDS_X GUTIL_NOTICE_ANCHOR_X
#define SCREEN_INGAME_COORDS_Y (GUTIL_NOTICE_ANCHOR_Y + GUTIL_NOTICE_CARD_H + 4)
#define SCREEN_INGAME_COORDS_PITCH 18
/* Line 0 = coords (when shown), then FPS right under it; a hidden line takes
 * no space. Height covers the text and its shadow (16 + 2). Returns lines. */
int screen_ingame_coords_layout(bool coords, int coords_w, bool fps, int fps_w,
	struct gutil_button_bounds out[2]);
struct config;
bool screen_ingame_ui_flag(struct config* c, const char* key);
/* The block position the F3 overlay uses: floor of the feet position. */
void screen_ingame_block_pos(const float pos[3], int out[3]);
void screen_ingame_leave_bed_layout(int width, int height, int glyph_w,
	int label_w, struct gutil_button_bounds* cell,
	struct gutil_button_bounds* label);

/* ---- THE DISCONNECT CARD (controller UI redesign A4, maintainer pick 10-31:
 * opus_variants.py disc_card, "small centre card") ---------------------------
 * ONE pure layout for the single-player modal (screen.c) and every split
 * pane's local recovery (local_menu_host.c): a Beta-grey card centred in the
 * frame over the dimmed game. Full screen: pad 14, a 64 px controller
 * picture and 16 px text rows 20 apart beside it (title, detail, status);
 * split: pad 10, a 48 px picture. In READY the Resume button (the owner's
 * [A] glyph at 24 px + "Resume", 32 tall) sits under the body, centred. The
 * pointer hit rectangle of Resume IS the drawn button rectangle (`button`),
 * and both update paths hit-test exactly that. */
struct controller_recovery_card;
struct recovery_card_layout {
 struct gutil_button_bounds card,picture,button;
 int text_x,row_y[3],rows,glyph_x,glyph_y,glyph_w,label_x,label_y;
 bool has_button;
};
void recovery_card_layout(int x,int y,int width,int height,bool split,
 const struct controller_recovery_card* c,bool resume,int glyph,
 struct recovery_card_layout* out);
void recovery_card_draw(const struct recovery_card_layout* l,
 const struct controller_recovery_card* c,int glyph,bool focus);

/* ---- KIT, wave 2: the lost-controller card's two pieces -----------------
 * (bC-astra-lost.png / bC-astra-lost-split-hb.png; AUDIT-A "Controller lost,
 * split": no framed box around the picture, no "1 2 Reconnect" hint.)
 * The card itself is laid out by its owners (local_pause.h recovery_lock_*,
 * called by screen.c and local_menu_host.c); they only CALL these.
 *
 * gutil_picture_frame: the picture's own small raised box -- the kit's light
 * card, GUTIL_PICTURE_FRAME_W x _H in the picture -- with the controller
 * SILHOUETTE centred in it at its own size (DESIGN-GAPS-2: the pictures'
 * badge(); it was the scaled colour picture). A frame too small for it
 * draws the box only.
 *
 * gutil_reconnect_hint_layout: the card's hint row, the Wii Remote's own 1
 * and 2 buttons + "Reconnect" (style B, the pane's hint row place). The two
 * glyphs are the Remote's fixed buttons, not the owner's bindings: syncing a
 * Remote is always 1 + 2. A legend: drawn, never hit. False (no row) for a
 * GameCube controller, which is plugged back in. */
#define GUTIL_PICTURE_FRAME_W 54
#define GUTIL_PICTURE_FRAME_H 48
#define GUTIL_PICTURE_FRAME_INSET 8
#define GUTIL_GLYPH_REMOTE_1 2
#define GUTIL_GLYPH_REMOTE_2 3
void gutil_picture_frame(const struct gutil_button_bounds* frame, int picture);
/* Where gutil_picture_frame puts the picture inside `frame` (width 0: none). */
struct gutil_button_bounds gutil_picture_frame_inner(
	const struct gutil_button_bounds* frame, int picture);
bool gutil_reconnect_hint_layout(enum input_category family,
								 struct gutil_button_bounds safe, bool split,
								 struct gutil_hint_row* out);

/* UI card 02 -- the slot highlight and the tab strip (DESIGN-LOCK "Tabs and
 * slots"). FROZEN after card 02: cards 03-16 only call these.
 *
 * ONE highlight on a slot: the pack's own hotbar selector (gui.png 0,22
 * 24x24) scaled to 24/18 of the slot -- 48 px on a 36 px slot, as the locked
 * pictures draw it -- centred on the slot. Never yellow. (x, y) is the
 * slot's top-left, `extent` its side. One textured quad, no new texture.
 * gutil_slot_frame_bounds is the rectangle it paints. A LIVE hotbar cell is
 * not framed with this: the HUD draws its own 48 px gameplay selector there
 * (hud_menu_draw_hotbar, hud_survival_row.h). */
struct gutil_button_bounds gutil_slot_frame_bounds(int x, int y, int extent);
void gutil_slot_frame(int x, int y, int extent);
/* A tab strip painted from rectangles the caller laid out
 * (menu_tab_strip_layout, menu_header.h) -- the SAME rectangles the pointer
 * hit-tests. The ACTIVE page (light card, ink label) is separate from FOCUS
 * (a white 1-unit outline on tab `focus`, -1 = none); an inactive tab is the
 * same card, shaded. `labels` or `labels[k]` may be NULL (the caller draws
 * an icon in the tab). A tab or arrow of width 0 is not drawn; "<" / ">" are
 * plain ink arrows; page dots are one dark square for the active page and
 * grey ones for the others. */
struct gutil_tab_strip {
	int count, active, focus;
	const struct gutil_button_bounds* tabs;
	const char* const* labels;
	struct gutil_button_bounds prev, next;
	const struct gutil_button_bounds* dots;
	int dot_count;
	/* KIT (DESIGN-BUILD 11-22, P20 tabs) -- both default to 0, which keeps
	 * every older caller's rectangles as they are:
	 * joined: the tabs STAND ON the box (tab bottom == box top) and the
	 *   strip is drawn AFTER the box; the open tab then also paints 2 GUI
	 *   units below its rectangle, over the box's outline and light edge, so
	 *   no line is left under it.
	 * drop: rows a closed tab starts lower than the open one (0 = the default:
	 *   GUTIL_TAB_DROP for a tab at least GUTIL_TAB_JOIN_MIN_H rows tall, and
	 *   no drop for the small boxed page tabs inside a panel). An icon the
	 *   caller draws in tab k moves down by gutil_tab_drop(strip, k) too. */
	bool joined;
	int drop;
};
/* The ONE tab look: open = panel colour over the whole rectangle, dark ink,
 * no bottom edge; closed = darker, gutil_tab_drop() rows lower, light label.
 * gutil_tab_drop: the rows tab k is drawn lower (0 for the open tab).
 * THE FACE (review round 2, Astra): a closed tab is painted only from its
 * dropped top, so the rows above it are empty ground. The pointer hit
 * rectangle and the focus ring of a tab are its drawn FACE, never the layout
 * rectangle: gutil_tab_strip_face(strip, k) for a strip, gutil_tab_face(rect,
 * open) for a caller that keeps its own rectangles (default drop only).
 * gutil_tab_strip_draw rings the face; every caller hit-tests the face. */
#define GUTIL_TAB_DROP 6
#define GUTIL_TAB_JOIN_MIN_H 24
/* DESIGN-GAPS-2: a JOINED strip of WORD tabs (labels given: Load / Create /
 * Join, Textures / Sounds, the Achievements pages) is the pictures'
 * _draw_tabs (creative-disc-1111/render_r2.py): a closed tab is the frame's
 * top 28 rows drawn 8 rows under the open tab's top, its word 18 rows under
 * it (the open word 12). Icon strips keep GUTIL_TAB_DROP. gutil_tab_drop()
 * applies it; gutil_word_tab_face() is the face of such a tab for a caller
 * that keeps its own rectangles. */
#define GUTIL_WORD_TAB_DROP 8
int gutil_tab_drop(const struct gutil_tab_strip* strip, int k);
struct gutil_button_bounds gutil_tab_strip_face(
	const struct gutil_tab_strip* strip, int k);
static inline struct gutil_button_bounds gutil_tab_face(
	struct gutil_button_bounds tab, bool open) {
	if(!open && tab.height >= GUTIL_TAB_JOIN_MIN_H) {
		tab.y += GUTIL_TAB_DROP;
		tab.height -= GUTIL_TAB_DROP;
	}
	return tab;
}
/* SPLITINV-MATCH round 3 (Astra: hit = drawn). A kit tab at least
 * GUTIL_TAB_JOIN_MIN_H rows tall is the TOP of the box's frame, so what is
 * painted is not its whole rectangle:
 *  - JOIN: the open tab of a JOINED strip is painted GUTIL_TAB_JOIN rows
 *    below its layout rectangle, over the box's outline and light band.
 *    gutil_tab_face_joined() is that painted face -- the rectangle to
 *    hit-test and to ring; gutil_tab_strip_face() returns it for a joined
 *    strip's open tab.
 *  - NOTCHES: the frame's two top corners are not painted (3 units top-left:
 *    2 + 1; 6 units top-right: 3 + 2 + 1). gutil_tab_face_hit() is true
 *    exactly on the painted pixels of a face: inside it and outside those
 *    corners. Every pointer test of such a tab goes through it. */
#define GUTIL_TAB_JOIN (3 * GFX_GUI_SCALE)
static inline struct gutil_button_bounds gutil_tab_face_joined(
	struct gutil_button_bounds tab, bool open) {
	bool tall = tab.height >= GUTIL_TAB_JOIN_MIN_H;
	tab = gutil_tab_face(tab, open);
	if(open && tall)
		tab.height += GUTIL_TAB_JOIN;
	return tab;
}
static inline struct gutil_button_bounds gutil_word_tab_face(
	struct gutil_button_bounds tab, bool open) {
	bool tall = tab.height >= GUTIL_TAB_JOIN_MIN_H;
	if(!open && tall) {
		tab.y += GUTIL_WORD_TAB_DROP;
		tab.height -= GUTIL_WORD_TAB_DROP;
	}
	if(open && tall)
		tab.height += GUTIL_TAB_JOIN;
	return tab;
}
static inline bool gutil_tab_face_hit(struct gutil_button_bounds face, float px,
									  float py) {
	int e = GFX_GUI_SCALE;
	if(face.width <= 0 || face.height <= 0 || px < face.x
	   || px >= face.x + face.width || py < face.y
	   || py >= face.y + face.height)
		return false;
	if(face.width < 8 * e)
		return true; /* too narrow for the frame's top: a plain card */
	int row = ((int)py - face.y) / e;
	float left = px - face.x, right = face.x + face.width - px; /* right > 0 */
	if(row == 0)
		return left >= 2 * e && right > 3 * e;
	if(row == 1)
		return left >= e && right > 2 * e;
	if(row == 2)
		return right > e;
	return true;
}
void gutil_tab_strip_draw(const struct gutil_tab_strip* strip);

#endif
