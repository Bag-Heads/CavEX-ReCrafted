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

#ifndef WIDGET_OSK_H
#define WIDGET_OSK_H

#include <stdbool.h>
#include <stddef.h>

#include "../../graphics/menu_focus.h" /* struct gutil_menu_repeat (chat repeat) */

/* On-screen keyboard widget (design: docs/ui_design/osk_create_world_2026-08-15.md).
 *
 * A Wii has no keyboard, so text entry is the SECOND sanctioned carve-out
 * (controller playability): the EDIT SEMANTICS stay Beta's GuiTextField
 * [740c583 GuiTextField.textboxKeyTyped] -- append-only, backspace removes
 * the last char, printable filter, the max-length rule (`len < max || max
 * == 0`) -- while the key SOURCE is adapted. Every edit, whether an OSK
 * cell press or a PC physical keystroke, funnels through osk_feed_char();
 * the two input paths cannot diverge because there is only one mutator.
 *
 * The widget owns no buffer: the embedding screen supplies it and reads it
 * back directly. Embedders call osk_update() once per frame (input +
 * PC-char-queue drain) and osk_render() in their 2D pass. */

enum osk_event {
	OSK_EV_NONE,
	OSK_EV_CHANGED, /* buffer content changed */
	OSK_EV_NEXT,    /* Beta '\t': focus the next field  */
	OSK_EV_DONE,    /* Beta '\r': confirm the dialog    */
	OSK_EV_CANCEL,  /* ESC (27): close the screen [740c583 GuiScreen
					 * keyTyped key 1]. PC keyboard only -- the OSK grid
					 * has no cancel key; embedders map IB_INVENTORY. */
	OSK_EV_RANDOM,  /* frontend Create seed keypad "Random" (T05a): the parent
					 * fills a visible random seed into the DRAFT and rebinds */
};

/* Grid shape: 4 character rows x 10 columns + 1 function row. */
#define OSK_ROWS 4
#define OSK_COLS 10
#define OSK_FN_KEYS 6
#define OSK_PAGES 4

/* Page indices. OSK_PAGE_NUM is the numeric-first seed page
 * (docs/ui_design/create_world_console_2026-09-01.md section 3.2, maintainer
 * decision 4): Beta accepts ANY text in the seed field (the hashCode path),
 * but a seed is a number in practice, so the seed editor OPENS here instead
 * of costing a page switch. It holds the digits and '-' only -- exactly the
 * characters Java 6's Long.parseLong accepts. Shift/Sym leave it for the
 * letter/symbol pages (Shift's `page == 1 ? 0 : 1` lands on UPPER), and the
 * function row is unchanged: no "Num" key is added, because every digit and
 * '-' also live on pages 0/1, so nothing is stranded by the one-way trip
 * (test_osk_env S4 sweeps that reachability). */
#define OSK_PAGE_LOWER 0
#define OSK_PAGE_UPPER 1
#define OSK_PAGE_SYMBOLS 2
#define OSK_PAGE_NUM 3

/* ---- UI card 03 round 2: THE POINTER RULE for keyboard keys --------------
 * (The maintainer's card 01 / 02 rule; Sol R-UI03a P1-1.) With the pointer ON
 * SCREEN, A types ONLY the key the pointer has rested on for one full frame:
 * the pointer was on that same key at the end of the previous frame, and this
 * frame carries a fresh A edge. The D-pad's highlight is never typed while the
 * pointer is on screen; A with the pointer on no key types nothing; the frame
 * the pointer comes back (valid now, not last frame) and the frame it is lost
 * (valid last frame, not now) ignore A. With the pointer off screen for a full
 * frame or more, the D-pad focus + A types as before. A frame that also
 * carries a direction never types (R-B).
 *
 * osk_pointer_rest_step is the rule's memory, called ONCE PER FRAME by every
 * keyboard (frontend, sign, chat): `valid` = the pointer is on screen this
 * frame, `key` = the key under it (>= 0) or -1. It returns the rested key
 * (>= 0), OSK_REST_DPAD (pointer off screen for a full frame: the D-pad focus
 * may be typed) or OSK_REST_NONE (A types nothing this frame). */
#define OSK_REST_NONE (-1)
#define OSK_REST_DPAD (-2)
struct osk_pointer_rest {
	bool valid; /* the pointer was on screen at the end of the last frame */
	int key;	/* ... over this key, or -1 */
};
int osk_pointer_rest_step(struct osk_pointer_rest* r, bool valid, int key);

/* In-world editors' INLINE action cells (UI card 03 r2 -> card 16; amended
 * card 16 contract: the -hb pictures put Done / Cancel, Send / Cancel INTO the
 * Space / Backspace row). Off by default: every keyboard keeps its old row
 * until its caller sets osk_state.inline_actions AFTER its reset. */
enum osk_inline_actions {
	OSK_INLINE_OFF = 0,
	OSK_INLINE_SIGN, /* Done | Cancel */
	OSK_INLINE_CHAT, /* Send | Cancel */
};

struct osk_state {
	char* buf;      /* caller-owned, NUL-terminated */
	size_t buf_cap; /* total capacity incl. NUL */
	int beta_max;   /* Beta setMaxStringLength: 0 = unbounded (to buf_cap) */
	int page;       /* 0 lower, 1 upper (Shift), 2 symbols */
	int row;        /* 0..OSK_ROWS-1 = grid, OSK_ROWS = function row */
	int col;        /* grid: 0..OSK_COLS-1; function row: 0..OSK_FN_KEYS-1 */
	/* UI card 03 r2 (sign / chat profiles): the pointer rule's memory and the
	 * in-world inline action cells (enum osk_inline_actions). Every reset
	 * clears both; a caller turns inline_actions on after its reset. */
	struct osk_pointer_rest rest;
	int inline_actions;
	/* DESIGN-BUILD 11-22 wave 2: the FULL sign editor on the r20 keyboard
	 * (OSK_SIGN20_* below). 0 = card 03's keyboard, as before. Every reset
	 * clears it; the sign screen sets it after its reset. */
	int kb20;
};

void osk_reset(struct osk_state* o, char* buf, size_t buf_cap, int beta_max);

/* osk_reset, but opening on `page` (an OSK_PAGE_* index) with the cursor
 * parked on that page's first selectable cell. osk_reset is exactly
 * osk_reset_page(..., OSK_PAGE_LOWER). */
void osk_reset_page(struct osk_state* o, char* buf, size_t buf_cap,
					int beta_max, int page);

/* THE single mutator (the unit-test target). Accepts printable ASCII
 * 32..126 (append, subject to the Beta max rule and the buffer), '\b' (8,
 * backspace), '\t' (9, OSK_EV_NEXT), '\r'/'\n' (OSK_EV_DONE). Anything
 * else is ignored. */
enum osk_event osk_feed_char(struct osk_state* o, char c);

/* Per-frame input: IR pointer hover (overrides the d-pad cell, the
 * screen_sign precedence rule), IB_GUI_* cell movement with wraparound,
 * IB_GUI_CLICK presses the cell (only while `allow_click` -- the embedder
 * passes false when the pointer is over one of ITS controls so a shared
 * click edge is consumed exactly once), IB_GUI_CLICK_ALT backspaces from
 * anywhere. Also drains the PC physical-key queue (input_text_poll) into
 * osk_feed_char. (ox, oy) is the widget's top-left in PHYSICAL pixels. */
enum osk_event osk_update(struct osk_state* o, int ox, int oy, bool ptr,
						  float px, float py, bool allow_click);

void osk_render(const struct osk_state* o, int ox, int oy);

/* Same two entry points at an EXPLICIT scale. The approved compact (split)
 * sign editor has 240 rows to fit a header, a bounded sign face and the whole
 * keyboard in, which the fixed GFX_GUI_SCALE grid cannot do; the unscaled
 * calls above are exactly these with scale = GFX_GUI_SCALE, so both layouts
 * drive ONE cell table and ONE mutator (widget_osk.h's opening contract). */
enum osk_event osk_update_scaled(struct osk_state* o, int ox, int oy, int scale,
								 bool ptr, float px, float py,
								 bool allow_click);
void osk_render_scaled(const struct osk_state* o, int ox, int oy, int scale);

/* Widget footprint in LOGICAL units (multiply by GFX_GUI_SCALE). */
int osk_width(void);
int osk_height(void);

/* Page-table accessor (0 = blank cell). The test suite sweeps it to prove
 * every printable ASCII char is REACHABLE through the OSK -- on the Wii
 * there is no keyboard fallback, so a table typo would silently strand a
 * character. */
char osk_page_char(int page, int row, int col);

struct gutil_button_bounds;
struct input_player_frame;

/* ---- chat profile (docs/ui_design/chat-keyboard/SPEC.md) -----------------
 *
 * Astra's binding chat design, section "Keyboard grid and page states". It is
 * a PRESENTATION/NAVIGATION profile over the SAME character table and the SAME
 * single mutator: characters come from osk_sign_page_char and every edit still
 * goes through osk_feed_char. It is NOT a second text editor, and it is
 * strictly chat-scoped: `osk_sign_*` above -- entry points, tables, geometry
 * and every other caller's output -- are untouched by it.
 *
 * Rows: 0 = the three named tabs, 1..3 = the character grid, 4 = the utility
 * row (case / Space / Backspace). SPEC: "Navigation rows are tabs / character
 * rows / utility row; no separate Send/Cancel focus row is introduced." */
#define OSK_CHAT_ROWS 5
#define OSK_CHAT_TABS 3
#define OSK_CHAT_UTILS 3
#define OSK_CHAT_GRID_ROW_FIRST 1
#define OSK_CHAT_GRID_ROW_LAST 3
#define OSK_CHAT_ROW_TABS 0
#define OSK_CHAT_ROW_UTILITY 4
enum {
	OSK_CHAT_TAB_LETTERS = 0,
	OSK_CHAT_TAB_NUMBERS,
	OSK_CHAT_TAB_SYMBOLS,
};
enum {
	OSK_CHAT_UTIL_CASE = 0,
	OSK_CHAT_UTIL_SPACE,
	OSK_CHAT_UTIL_BACK,
	/* UI card 03 r2: present only with osk_state.inline_actions ==
	 * OSK_INLINE_CHAT. A on Send returns OSK_EV_DONE, on Cancel OSK_EV_CANCEL
	 * (the events the chat screen already maps to send / cancel). */
	OSK_CHAT_UTIL_SEND,
	OSK_CHAT_UTIL_CANCEL,
};

/* Chat-only view state: where the 640-wide composition sits in the raster and
 * the case the Letters tab remembers. SPEC: the case target "retains case
 * across tabs; disabled on Numbers/Symbols" and "Letters restores remembered
 * case", so the case bit cannot live in `page` alone.
 *
 * B1b adds the two pieces of chat-only input state. Both are CHAT-SCOPED: the
 * sign editor and every other osk_sign_* caller stay edge-only and un-re-armed,
 * which tests/test_chat_keyboard.c proves. */
struct osk_chat_view {
	int ox;	   /* 0 at 640 wide, 81 at the Wii's 802-wide 16:9 GUI */
	bool upper; /* remembered Letters case */
	/* Held-direction repeat. SPEC "Motion": "Direction edge moves immediately;
	 * first held repeat at 250 ms, subsequent repeats 80 ms, release/
	 * disconnect/page change resets the timer", and "Never accumulate a burst
	 * of repeats after a slow frame". Same shape as gui_util's
	 * gutil_menu_repeat_step, with SPEC's cadence instead of the shared menus'
	 * 350/100 -- parameterising the shared helper would need gui_util.c and
	 * would retune every other menu. */
	struct gutil_menu_repeat repeat;
	/* Neutral re-arm (SPEC: "require neutral rearming before fresh actions").
	 * One bit per OSK_CHAT_ARM_*: set = that button was already down when the
	 * composer opened, when the owner reconnected or when the controller mode
	 * flipped, so its press edge is ignored until it has been seen neutral. */
	unsigned rearm_mask;
	/* Zero-initialised views behave as connected, so a plain {0} view needs no
	 * priming: only a real connected->disconnected->connected transition
	 * re-blocks. */
	bool owner_was_disconnected;
};

/* Buttons the composer re-arms. The mapping to enum input_button lives in
 * widget_osk.c so this header keeps its small dependency set. */
#define OSK_CHAT_ARM_LEFT 0
#define OSK_CHAT_ARM_RIGHT 1
#define OSK_CHAT_ARM_UP 2
#define OSK_CHAT_ARM_DOWN 3
#define OSK_CHAT_ARM_CLICK 4
#define OSK_CHAT_ARM_BACK 5
#define OSK_CHAT_ARM_PAGE 6
#define OSK_CHAT_ARM_PREVIOUS 7
#define OSK_CHAT_ARM_SEND 8
#define OSK_CHAT_ARM_CANCEL 9
#define OSK_CHAT_ARM_HOME 10
/* The OPENER. On PC IB_CHAT defaults to the 'T' key, and screen_chat's reset
 * drains the character queue once and then arms the GLFW char callback -- so
 * GLFW key-REPEAT characters from the still-held T arrive AFTER that drain and
 * land in the draft. While this bit is set (IB_CHAT has not been seen up since
 * the composer opened) the chat text queue is drained and DISCARDED, which is
 * what makes "the press that opened chat never types" true on PC too. */
#define OSK_CHAT_ARM_CHAT 11
#define OSK_CHAT_ARM_COUNT 12

/* SPEC "Motion", in seconds. */
#define OSK_CHAT_REPEAT_DELAY_S 0.25F
#define OSK_CHAT_REPEAT_RATE_S 0.08F

/* What one chat update did, so the screen can drive the SPEC's timed states
 * (pressed 80 ms, cap flash 120 ms) without re-deriving them from the buffer. */
struct osk_chat_result {
	enum osk_event event;
	bool text_queued; /* the PC text queue produced a character this frame */
	bool activated;	  /* a key was pressed this frame (pressed feedback) */
	bool rejected;	  /* a printable insertion was refused at the cap */
	int press_row, press_col; /* the pressed key, or -1/-1 */
	/* B1b focus cue. SPEC: FOCUS fires "only on the first actual move of a
	 * fresh directional press or a new pointer target, never repeated held
	 * steps", and never when the cursor did not actually move. */
	bool moved;			/* row/col really changed this frame */
	bool moved_repeat;	/* ... and it came from a held repeat step */
	bool page_changed;	/* a tab/page action landed (resets the repeat timer) */
	/* The repeat countdown AS THE STEP DECISION SAW IT this frame: after the
	 * frame's decrement and BEFORE any reload. `chat_repeat_step` steps exactly
	 * when this has run out, so a stepping frame reports <= 0 and a waiting
	 * frame reports what is left -- which is why it cannot be re-derived from
	 * `view->repeat.remaining` afterwards (a step reloads that to the 80 ms
	 * rate, a page change to the 250 ms delay). The scripted mp_chat_login_3m
	 * trace publishes this value rather than a constant, so "never a step while
	 * the countdown is positive" is checked against production's own number
	 * (docs/chat_login_profile.md section 3). Purely reported: nothing in the
	 * widget reads it back. */
	float repeat_seen_s;
};

/* Tab <-> page mapping. Letters resolves to LOWER or UPPER through `upper`;
 * Numbers is OSK_PAGE_NUM and Symbols is OSK_PAGE_SYMBOLS -- the existing
 * tables, in the existing order (SPEC "Keyboard grid and page states"). */
int osk_chat_tab_of_page(int page);
int osk_chat_page_of_tab(int tab, bool upper);
/* "Case label ABC while lower, abc while upper ... disabled on Numbers/Symbols" */
bool osk_chat_case_enabled(int page);
const char* osk_chat_tab_label(int tab);
const char* osk_chat_case_label(bool upper);

/* Cells present in a row: 3 tabs, the page's characters (10/10/10 on Letters,
 * 10/10/1 on Numbers and Symbols), 3 utilities. 0 = an empty row. */
int osk_chat_row_count(int page, int row);
/* Can the cursor land here? Absent cells and the disabled case key cannot. */
bool osk_chat_selectable(int page, int row, int col);

/* The key rects, offset by `ox` (UI card 03: the shared FULL keyboard of
 * osk_kb_*, frame (ox+56, 204, 528)): tabs two columns each at y204 (28 high);
 * the 49/50x28 character cells (left = 56 + 4c + floor(492c/10)) on rows
 * y236/268/300; the utility row at y332: case = column 0, Space = columns 1..4,
 * Backspace = columns 5..9. Was the 10-17 SPEC table (40-px keys, y204..420). */
bool osk_chat_key_bounds(int ox, int row, int col,
						 struct gutil_button_bounds* out);
/* The same three for THIS keyboard: with o->inline_actions == OSK_INLINE_CHAT
 * the utility row has five cells -- case (column 0), Space (1..3), Backspace
 * (4..5), Send (6..7), Cancel (8..9), as bD-astra-chat-hb.png; otherwise they
 * equal the stateless versions. The widget's D-pad, pointer and A use these;
 * the screen draws with them. */
int osk_chat_row_count_for(const struct osk_state* o, int row);
bool osk_chat_selectable_for(const struct osk_state* o, int row, int col);
bool osk_chat_key_bounds_for(const struct osk_state* o, int ox, int row,
							 int col, struct gutil_button_bounds* out);

/* Open the composer's input state: every currently-held chat button is blocked
 * until it has been seen neutral, and the repeat timer is cleared. Call from
 * the screen's reset (B1b input hygiene: "the press that OPENED chat never
 * types or activates a key"). */
void osk_chat_input_reset(struct osk_chat_view* view);

/* Advance the re-arm once per frame: unblock every chat button that is now
 * neutral, and re-block all of them across an owner disconnect. The screen
 * calls this before reading Send/Cancel; osk_chat_update_owned calls it too
 * and the two calls are idempotent. */
void osk_chat_input_tick(struct osk_chat_view* view,
						 const struct input_player_frame* owner);

/* One frame of chat keyboard input. Same shape as osk_sign_update_owned (the
 * pointer overrides the cursor, B backspaces from anywhere, the PC text queue
 * drains through osk_feed_char), plus the tab row, the utility row, the
 * existing IB_GUI_PREVIOUS / IB_GUI_PAGE page actions, held-direction repeat
 * and the neutral re-arm. `dt` is the frame time in seconds. */
void osk_chat_update_owned(struct osk_state* o, struct osk_chat_view* view,
						   float dt, bool ptr, float px, float py,
						   bool allow_click,
						   const struct input_player_frame* owner,
						   bool keyboard, struct osk_chat_result* out);
/* UI card 03 r2: the same frame under THE POINTER RULE (above). `ptr_valid`:
 * the pointer is on screen; `ptr_owner`: it owns the highlight this frame
 * (gutil_menu_pointer_focus). The highlight follows the pointer only while it
 * owns it; A types only the key the pointer rested on, or -- pointer off
 * screen for a full frame -- the D-pad focus. osk_chat_update_owned stays the
 * caller-ROUTED path: its `ptr` press acts at once, for a hint cell the screen
 * already resolved to a key. Both keep the rule's memory. */
void osk_chat_update_ruled(struct osk_state* o, struct osk_chat_view* view,
						   float dt, bool ptr_valid, bool ptr_owner, float px,
						   float py, bool allow_click,
						   const struct input_player_frame* owner,
						   bool keyboard, struct osk_chat_result* out);

/* The Send and Cancel press edges, owner-gated and neutral-re-armed exactly
 * like the keyboard's own buttons, so the screen has one hygiene rule rather
 * than two. Cancel is IB_INVENTORY or IB_HOME, as today. Call at most once per
 * frame: they consume the re-arm state. */
bool osk_chat_send_edge(struct osk_chat_view* view,
						const struct input_player_frame* owner);
bool osk_chat_cancel_edge(struct osk_chat_view* view,
						  const struct input_player_frame* owner);
/* The A and B edges, re-armed the same way. The screen needs them to decide
 * whether a POINTER click lands on its own Send/Cancel targets, and reading
 * them raw from the owner frame would let the press that opened the composer
 * drive those targets. Querying is non-destructive: the widget consumes the
 * same edges itself. */
bool osk_chat_click_edge(struct osk_chat_view* view,
						 const struct input_player_frame* owner);
bool osk_chat_back_edge(struct osk_chat_view* view,
						const struct input_player_frame* owner);

/* Presentation constants the chat SCREEN draws with. They live here beside the
 * key rects they decorate, but the drawing itself is screen_chat.c's: this
 * widget must not acquire a dependency on gutil_prompt_glyph /
 * gutil_menu_focus_border, because the frozen sign test links widget_osk.c on
 * its own with a minimal set of boundary doubles.
 *
 * "Previous-page glyph (24 pixels) ... inside the first/last tabs as shortcut
 * hints, NOT extra click targets" -- since UI card 03 the tabs are the shared
 * keyboard's (28 high, columns 0..5), so the glyphs sit at (60,206) and
 * (343,206) and the active tab's 2-px underline at y228, inside the tab. Plus
 * the widget-sheet rows from "Art, typography and states". */
#define OSK_CHAT_PAGE_HINT_Y 206
#define OSK_CHAT_PREV_HINT_X 60
#define OSK_CHAT_NEXT_HINT_X 343
#define OSK_CHAT_TAB_UNDERLINE_Y 228
#define OSK_CHAT_TAB_UNDERLINE_INSET 8
#define OSK_CHAT_TAB_UNDERLINE_H 2
#define OSK_CHAT_TEX_DISABLED 46
#define OSK_CHAT_TEX_NORMAL 66
#define OSK_CHAT_TEX_SELECTED 86
#define OSK_CHAT_BORDER 2

/* ---- UI card 03: ONE keyboard in two sizes (DESIGN-LOCK "Keyboard (shared)
 * = Astra full + Fable split"; bD-astra-keyboard*.png, bD-fable-keyboard-
 * split.png) ------------------------------------------------------------------
 *
 * Every key rectangle of the name/address (frontend), sign and chat editors
 * comes from these few functions, so the editors put the same key in the same
 * place and the pointer hits exactly what is drawn. Only PIXELS are shared:
 * each editor keeps its own focus topology (row/col indices, target values,
 * characters per page, opening focus) and its own text rules and events.
 *
 * The frame is the keyboard's box: (x, y) its top-left, w its width, in the
 * caller's pixels. One backbone of ten key columns, 4 px apart:
 *     left(c)  = gx + 4c + floor(span * c / 10)
 *     right(c) = gx + 4c + floor(span * (c + 1) / 10),   span = gw - 36
 * and every other key (tab, utility, Done/Cancel) spans whole columns, so all
 * key edges sit on the same lines in every editor.
 *   FULL: the grid is 528 wide (span 492, the chat SPEC's table) centred in
 *     the frame; rows are 28 high, 4 apart: the key-set tabs (two columns
 *     each), three character rows, the utility row -- 156 px in all.
 *   COMPACT (a 640x240 split half): rows 26 high, 4 apart: three character
 *     rows and the utility row (116 px); the key sets are a SIDE column at the
 *     right, one tab beside each row; the grid fills the rest of the frame.
 *     The split sign editor uses it in a 330-px frame inside its light box
 *     (maintainer ruling 2026-11-22, option B). The 19-px COMPACT_SMALL size
 *     of UI card 16 r3 (2026-11-20, "keys ~75% so the pane's hearts stay
 *     visible") is gone: a split menu hides the pane's hearts and hotbar
 *     (2026-11-20 late), so nothing uses it.
 */
#define OSK_KB_COLUMNS 10
#define OSK_KB_GAP 4
#define OSK_KB_FULL_GRID_W 528
#define OSK_KB_FULL_KEY_H 28
#define OSK_KB_COMPACT_KEY_H 26
#define OSK_KB_TABS_MAX 4
#define OSK_KB_ACTION_GAP 28 /* keyboard bottom -> Done/Cancel row (full) */
#define OSK_KB_ACTION_H 40
/* DESIGN-BUILD 11-22 (r20 "keyboard", r21 "worldname"): the r20 FULL keyboard,
 * OSK_KB_FULL20, used by the chat composer and the Create world-name editor.
 * Frame (x, y, w): the grid is 527 wide (10 keys of 50, 3 apart) centred in w.
 *   key-set tabs  104 x 26 at gx + 108k, y            (boxed wells, 4 apart)
 *   characters    50 x 34 at gx + 53c, y + 32 + 37r   (r 0..2)
 *   utility row   y + 147, 36 high, 3 apart, sized by its WORDS, not columns:
 *                 ABC 62 | Space 153 | Backspace 132 | Send/Done 78 | Cancel 90
 *                 (without the case key Space takes its place: 218)
 * 183 px in all. In the 640x480 frame at (56,150,528): tabs y150, keys from
 * (56,182), utility y297..332. The sign editor and the other name/address
 * editors keep OSK_KB_FULL until their wave-2 cards. */
#define OSK_KB20_GRID_W 527
#define OSK_KB20_KEY_W 50
#define OSK_KB20_KEY_H 34
#define OSK_KB20_KEY_GAP 3
#define OSK_KB20_ROW_STEP 37
#define OSK_KB20_TAB_W 104
#define OSK_KB20_TAB_H 26
#define OSK_KB20_TAB_PITCH 108
#define OSK_KB20_ROWS_DY 32
#define OSK_KB20_UTIL_DY 147
#define OSK_KB20_UTIL_H 36
#define OSK_KB20_CASE_W 62
#define OSK_KB20_BACK_W 132
#define OSK_KB20_ACCEPT_W 78
#define OSK_KB20_CANCEL_W 90
enum osk_kb_size { OSK_KB_FULL, OSK_KB_COMPACT, OSK_KB_FULL20 };
struct osk_kb_frame {
	int x, y, w;
	int size; /* enum osk_kb_size */
};
/* Height of the keyboard box: 156 full, 116 compact, 88 compact small, 183
 * full20. */
int osk_kb_height(int size);
/* The grid's own box inside the frame (full: centred 528; compact: the frame
 * less the side column). */
void osk_kb_grid_box(const struct osk_kb_frame* f, int* gx, int* gw);
/* Key spanning columns c0..c1 (inclusive) of band row `band`: 0..2 = the
 * character rows, 3 = the utility row. */
bool osk_kb_span_bounds(const struct osk_kb_frame* f, int band, int c0, int c1,
						struct gutil_button_bounds* out);
/* Key-set tab k (0..OSK_KB_TABS_MAX-1): full = columns 2k..2k+1 of the tab
 * row above the grid; compact = the side column beside band row k. */
bool osk_kb_tab_bounds(const struct osk_kb_frame* f, int k,
					   struct gutil_button_bounds* out);
/* The Done / Back row UNDER a FULL keyboard, for the editors outside a world
 * (Rename, Multiplayer; bD-astra-keyboard.png): side 0 = columns 0..4 (Done),
 * side 1 = columns 5..9 (Back). Compact has none. The in-world keyboards put
 * their actions INSIDE the utility row instead (osk_kb_inline_bounds). */
bool osk_kb_action_bounds(const struct osk_kb_frame* f, int side,
						  struct gutil_button_bounds* out);
/* UI card 03 r2 -> card 16: the IN-WORLD keyboards' utility row with its
 * INLINE action cells (amended card 16 contract; bD-astra-sign-hb.png,
 * bD-astra-chat-hb.png; compact = the same row in the split keyboard), on the
 * utility band of the same frame, whole columns:
 *   with_case (full chat):  ABC 0 | Space 1-3 | Backspace 4-5 | Send 6-7 |
 *                           Cancel 8-9
 *   otherwise (sign full and compact; compact chat, whose ABC is a side tab):
 *                           Space 0-2 | Backspace 3-5 | Done/Send 6-7 |
 *                           Cancel 8-9
 * `cell` is an OSK_KB_CELL_*; CASE exists only with with_case on a FULL frame.
 * The keyboards draw and hit-test these when osk_state.inline_actions is on;
 * card 16 wires its screens to them. */
enum {
	OSK_KB_CELL_CASE,
	OSK_KB_CELL_SPACE,
	OSK_KB_CELL_BACK,
	OSK_KB_CELL_ACCEPT, /* Done (sign) / Send (chat) */
	OSK_KB_CELL_CANCEL,
	OSK_KB_CELL_COUNT
};
bool osk_kb_inline_bounds(const struct osk_kb_frame* f, bool with_case,
						  int cell, struct gutil_button_bounds* out);
/* The cell's word for an OSK_INLINE_* kind: "Done" / "Send" / "Cancel" ... */
const char* osk_kb_inline_label(int kind, int cell);

/* Approved sign profile; other text editors retain the legacy keyboard. */
struct gutil_button_bounds;
void osk_sign_reset(struct osk_state*,char*,size_t,int);
char osk_sign_page_char(int page,int row,int col);
bool osk_sign_key_bounds(int x,int y,int width,bool compact,int row,int col,struct gutil_button_bounds*);
enum osk_event osk_sign_update(struct osk_state*,int x,int y,int width,bool compact,bool pointer,float px,float py,bool allow_click,bool* text_queued);
struct input_player_frame;
enum osk_event osk_sign_update_owned(struct osk_state*,int,int,int,bool,bool,float,float,bool,bool*,const struct input_player_frame*,bool keyboard);
void osk_sign_render(const struct osk_state*,int x,int y,int width,bool compact);
/* UI card 03 -> card 16: the in-world editors' (sign, compact chat) layout.
 * Rows (unchanged topology): 0 = the four key sets ABC/abc/123/#+= (full:
 * tabs above the grid; compact: the side column), 1..3 = characters, 4 = the
 * UTILITY ROW: col 0 Space (columns 0..4), col 1 Backspace (columns 5..9).
 * D-pad: full keeps the wrapping row/col walk; compact moves to the nearest
 * key in the pressed direction (the side column sits beside the rows).
 *
 * KEY-SET ROUTING (-/+, Classic/GC L/R): one key set per press, stopping at
 * the ends, in the tab order. osk_sign_keyset_step always changes the set (and
 * keeps the highlight on the set's tab when focus is on the tab row);
 * osk_sign_route_keyset changes it ONLY while focus is on the key-set tabs and
 * otherwise returns false so the caller keeps the press (the sign's line
 * group). Both return true when they consumed the press. */
bool osk_sign_keyset_step(struct osk_state*, int dir);
bool osk_sign_route_keyset(struct osk_state*, int dir);
/* UI card 03 r2: with o->inline_actions on, row 4 has four cells -- Space,
 * Backspace, Done (Send for OSK_INLINE_CHAT), Cancel (osk_kb_inline_bounds);
 * A on Done/Send returns OSK_EV_DONE, on Cancel OSK_EV_CANCEL. Bounds of THIS
 * keyboard (inline-aware; otherwise osk_sign_key_bounds): */
bool osk_sign_key_bounds_for(const struct osk_state*, int x, int y, int width,
							 bool compact, int row, int col,
							 struct gutil_button_bounds*);
/* One frame under THE POINTER RULE (osk_pointer_rest_step): ptr_valid = the
 * pointer is on screen, ptr_owner = it owns the highlight this frame. The
 * other arguments are osk_sign_update_owned's; that function stays the
 * caller-ROUTED path (its pointer press acts at once). Both keep the memory. */
enum osk_event osk_sign_update_ruled(struct osk_state*, int x, int y,
	int width, bool compact, bool ptr_valid, bool ptr_owner, float px,
	float py, bool allow_click, bool* text_queued,
	const struct input_player_frame*, bool keyboard);
/* The key-set tab index (0..3) that shows `page`. */
int osk_sign_keyset_of_page(int page);
/* DESIGN-BUILD 11-22 wave 2 (r20 "keyboard" for the FULL sign editor;
 * bD-astra-sign.png: three tabs, "Tab" hint). osk_state.kb20 with
 * OSK_SIGN20_ON turns the sign profile's FULL layout into the r20 keyboard
 * (OSK_KB_FULL20, the chat composer's rects in the same frame):
 *   row 0     three boxed tabs: Letters | Numbers | Symbols
 *   rows 1..3 the same characters (50x34 keys)
 *   row 4     col 0 Space, 1 Backspace, 2 Done/Send, 3 Cancel (the indices the
 *             inline row always had) and col 4 = the ABC / abc case key, which
 *             is DRAWN FIRST: ABC 62 | Space 153 | Backspace 132 | Done 78 |
 *             Cancel 90. It exists only on Letters (dark and stepped over on
 *             Numbers / Symbols, as in chat).
 * OSK_SIGN20_UPPER is the case Letters remembers. The D-pad moves to the
 * nearest key in the pressed direction and stops at the edges (the compact
 * rule), so the caller can put its own targets above the tab row. A caller
 * sets kb20 only for a FULL layout and calls osk_sign20_set() when the layout
 * changes. The widget does not draw this keyboard (r20_paint.h belongs to the
 * screens): the caller draws each key from the accessors below. */
#define OSK_SIGN20_ON 1
#define OSK_SIGN20_UPPER 2
/* Turn the r20 full keyboard on or off, keeping the page and moving the
 * highlight to the same key (or the nearest one that exists). Idempotent. */
void osk_sign20_set(struct osk_state*, bool on);
int osk_sign_row_count_for(const struct osk_state*, int row);
bool osk_sign_key_enabled_for(const struct osk_state*, int row, int col);
/* The key's word; a character key's is written into `one`. */
const char* osk_sign_key_label_for(const struct osk_state*, int row, int col,
								   char one[2]);
/* The open tab (0..2) of an r20 sign keyboard. */
int osk_sign20_tab(const struct osk_state*);

/* Opt-in FRONTEND editor only (approved front-end-refined/editor.js).
 * Existing append-only, sign and chat profiles remain unchanged. Mid-string
 * editing is an explicit frontend/controller adaptation; limits and events
 * retain the legacy contract. No range selection is advertised or simulated. */
enum osk_frontend_target {
	OSK_FRONT_PREV, OSK_FRONT_LETTERS, OSK_FRONT_NUMBERS, OSK_FRONT_SYMBOLS,
	OSK_FRONT_NEXT, OSK_FRONT_CHAR_FIRST,
	OSK_FRONT_CASE = OSK_FRONT_CHAR_FIRST + 30,
	OSK_FRONT_SPACE, OSK_FRONT_LEFT, OSK_FRONT_RIGHT, OSK_FRONT_BACK,
	OSK_FRONT_CANCEL, OSK_FRONT_DONE,
	/* Create-only targets (T05a), appended so no existing ordinal moves. They
	 * have no bounds and are disabled in OSK_FRONT_PROFILE_DEFAULT. */
	OSK_FRONT_RANDOM, OSK_FRONT_DIGIT_FIRST, /* name grid's digit row, 10 */
	OSK_FRONT_TARGET_COUNT = OSK_FRONT_DIGIT_FIRST + 10
};
enum osk_frontend_profile {
	OSK_FRONT_PROFILE_DEFAULT,     /* every existing screen, unchanged */
	OSK_FRONT_PROFILE_CREATE_NAME, /* opus-B name OSK: digit row + letters */
	OSK_FRONT_PROFILE_CREATE_SEED, /* opus-B seed keypad: 1-9 - 0 abc Random */
	/* DESIGN-BUILD 11-22 (r21 "worldname"): the picked chat keyboard for a
	 * NAME -- OSK_KB_FULL20 at (56,150,528), the utility row ABC | Space |
	 * Backspace | Done | Cancel, no caret keys and no second button row (the
	 * text is edited at its end, as Beta's field is with a pad), and capitals
	 * for the first letter of an empty name (auto_caps). Appended, so no
	 * existing ordinal moves. */
	OSK_FRONT_PROFILE_NAME20
};
/* A set of printable ASCII characters (32..126), one bit each. */
struct osk_key_mask {
	unsigned bits[4];
};
/* Refuse everything printable EXCEPT the characters of `allowed`. */
void osk_key_mask_allow_only(struct osk_key_mask* mask, const char* allowed);
/* True when `c` is printable and the mask refuses it; NULL refuses nothing. */
bool osk_key_mask_refuses(const struct osk_key_mask* mask, char c);
struct osk_frontend {
	struct osk_state edit;
	size_t caret, reveal_start;
	int layout, target, origin;
	bool upper, address, input_seen, was_connected;
	int category;
	unsigned blocked, previous_down;
	int prompt_glyphs[5]; /* Previous, Next, Backspace, Cancel, Done; original art */
	struct gutil_menu_focus pointer;
	int profile; /* enum osk_frontend_profile; reset() sets DEFAULT */
	struct osk_pointer_rest rest; /* UI card 03 r2: the pointer rule */
	/* UI card 04 r2: the commit key's word, caller-provided (Rename's locked
	 * picture says "Rename"); NULL = "Done". reset() clears it. */
	const char* done_label;
	/* OSK_FRONT_PROFILE_NAME20 only: the keys show capitals because the text
	 * is empty (set when the text is or becomes empty; the first character
	 * typed, or the player's own ABC press, clears it). */
	bool auto_caps;
	/* DESIGN-BUILD 11-22 wave 2 (bA-astra-join-name.png: "untypable keys
	 * darkened"): the field's key mask, osk_frontend_set_key_mask(). */
	bool masked;
	struct osk_key_mask mask;
};
/* The key mask: `mask` names every character the caller's field refuses (a
 * player name takes letters, digits and '_' only). NULL = no mask, which is
 * what reset() restores. With a mask set, in EVERY profile:
 *   - a character key whose character is refused is drawn dark, takes no
 *     highlight (the D-pad steps over it, the pointer does not light it) and
 *     types nothing; Space is such a key when ' ' is refused;
 *   - Backspace is dark while there is nothing before the caret to delete;
 *   - the ONE mutator refuses the character too, so a PC keystroke and an
 *     on-screen key cannot differ (a refused keystroke returns OSK_EV_NONE).
 * The mask never changes what is already in the buffer, and the caller's own
 * validation still decides whether Done is enabled. The mask is COPIED. */
void osk_frontend_set_key_mask(struct osk_frontend*,
	const struct osk_key_mask* mask);
/* The commit (OSK_FRONT_DONE) key's word: `label` (a static string the
 * caller keeps alive), or NULL for the default "Done". Call after reset();
 * every reset() goes back to "Done". Draw-only: events are unchanged. */
void osk_frontend_set_done_label(struct osk_frontend*, const char* label);
const char* osk_frontend_done_label(const struct osk_frontend*);
/* Create World only: choose the opus-B geometry; sets layout/target.
 * OSK_FRONT_PROFILE_NAME20 keeps the layout and arms auto_caps on empty text. */
void osk_frontend_set_profile(struct osk_frontend*, int profile);
void osk_frontend_reset(struct osk_frontend*, char*, size_t, int beta_max,
	int layout, bool address);
/* Rebind after the parent changes fields; preserves layout and focus while
 * placing the insertion point at the new field's end. */
void osk_frontend_bind(struct osk_frontend*, char*, size_t, int beta_max);
/* Preserve an assigned host, including disconnection. Only an unbound PC
 * uses the ordinary keyboard/mouse mask in scratch. */
const struct input_player_frame* osk_frontend_input_frame(
	struct input_player_frame* scratch);
enum osk_event osk_frontend_feed_char(struct osk_frontend*, char);
char osk_frontend_char(const struct osk_frontend*, int index);
bool osk_frontend_enabled(const struct osk_frontend*, int target, bool done);
bool osk_frontend_key_bounds(const struct osk_frontend*, int width, int height,
	int target, struct gutil_button_bounds*);
enum osk_event osk_frontend_update_owned(struct osk_frontend*, int width,
	int height, const struct input_player_frame*, bool keyboard_allowed,
	bool pointer, float px, float py, bool allow_click, bool done_enabled);
/* Includes Cancel/Done targets, which emit events and never act on the parent. */
void osk_frontend_render(const struct osk_frontend*, int width, int height,
	bool done_enabled);
/* The keyboard's centred hint row (10-31): Type / Done / Delete / Keys /
 * Cancel from `owner`'s bound glyphs, between the Cancel and Done keys. */
void osk_frontend_hint_row(const struct osk_frontend*,
	const struct input_player_frame* owner, int width, int height);
/* OSK_FRONT_PROFILE_NAME20's row, laid out without drawing (r21 "worldname"):
 * Move / Type / Tab / Done / Cancel in the safe rectangle. False when the
 * row cannot be laid out. */
struct gutil_hint_row;
bool osk_frontend_hint_row_layout20(const struct osk_frontend*,
	const struct input_player_frame* owner, int width, int height,
	struct gutil_hint_row* row);
/* Field renderer measures/renders from this byte index; keep room for a caret.
 * This function never changes text or insertion position. */
size_t osk_frontend_reveal(struct osk_frontend*, int font_size, int room);
#endif
