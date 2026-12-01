/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef MENU_HEADER_H
#define MENU_HEADER_H

#include <stdbool.h>
#include <stddef.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"

/* Shared header / controller-notice composition for the native menus.
 *
 * Design authority: docs/ui_design/approved/menus.html (the menu selector's
 * pause / furnace / dispenser / sign editor / death compositions) and
 * docs/ui_design/approved/specs/menus.md, "Controller events": "Notifications
 * fit within their viewport and do not cover menu actions or the other
 * player's HUD."
 *
 * This module RESOLVES the open decision left by the controller handoff
 * (C:/tmp/cw-l3/docs/ui_design/CONTROLLER_HANDOFF.md: "How should ordinary
 * notices coexist with each native menu header? ... Prefer the approved
 * per-menu header composition over masking a fixed-height strip
 * indiscriminately."). The approved prototype answers it in one line of its
 * own render loop:
 *
 *     const inHeader = state.layout==='split'
 *         && !['playing','death','recipes'].includes(type);
 *     head.innerHTML          = inHeader ? notice : '';
 *     notice-mount.innerHTML  = inHeader ? '' : notice;
 *
 * so: a menu that OWNS a header composes the notice INTO that header (the
 * `.head-notice` span: no card background, ink colour, small text, flexed to
 * the right of the title) whenever the viewport is the compact/split one.
 * Every other case -- full-screen layout, and the headerless death screen --
 * keeps the floating dark card in the reserved `.notice-mount` band
 * (position:absolute; top:8; left/right:24) at the top of the affected
 * viewport.
 *
 * NEITHER placement masks a fixed-height strip over a live menu:
 *   - the header reserves the measured card width beside a fixed title, so a
 *     notice appearing or expiring never shifts a header control; and
 *   - the floating band is space no menu may put an actionable widget in.
 * test_menu_header_notice_composition proves the second half for every
 * menu x layout x controller family by declaring each menu's real actionable
 * rectangles through this API and asserting the resolved notice is disjoint
 * from all of them.
 *
 * Pure geometry: no GL, no gfx state, no allocation, no statics. Every
 * composition lives in the caller's frame (Wii rule: no per-frame heap). */

enum menu_screen_id {
	MENU_SCREEN_PAUSE,
	MENU_SCREEN_FURNACE,
	MENU_SCREEN_DISPENSER,
	MENU_SCREEN_SIGN,
	MENU_SCREEN_CHAT, /* the multiplayer chat composer (screen_chat.c) */
	MENU_SCREEN_DEATH,
	MENU_SCREEN_COUNT
};

enum menu_screen_layout {
	MENU_SCREEN_FULL,   /* single-player / full 640x480 viewport */
	MENU_SCREEN_COMPACT /* split viewport (640x240), the compact composition */
};

struct menu_rect {
	int x, y, w, h;
};

/* The reserved floating-notice band, in PHYSICAL pixels, relative to the
 * affected viewport's own origin. Mirrors `.notice-mount {top:8; left:24;
 * right:24}` plus one `.notice` row at the approved 14 px / min-height 28 px,
 * expressed at this engine's GUI scale. */
#define MENU_NOTICE_BAND_TOP 8
#define MENU_NOTICE_BAND_INSET 24
#define MENU_NOTICE_BAND_H 32 /* card A, 10-31 (was 28) */

/* Legacy paged-container controls end before this right margin. The approved
 * title-only menu headers use measured notice_reserve_w instead. */
#define MENU_HEADER_NOTICE_W 120

/* Enough for the largest declaration in the tree: the compact container's 36
 * carried slots + 9 machine slots + 3 header controls + 5 footer prompts = 53.
 * Kept small on purpose -- a composition is a caller stack frame on a console
 * with a 128 KB main stack, not a heap object. */
#define MENU_ACTION_MAX 64

struct menu_composition {
	enum menu_screen_id menu;
	enum menu_screen_layout layout;
	struct menu_rect view;   /* the affected viewport */
	struct menu_rect window; /* the menu panel (== view for death) */
	struct menu_rect header; /* reserved header band; zero when headerless */
	struct menu_rect notice; /* where a controller notice card composes */
	int notice_reserve_w, notice_gap;
	bool has_header;
	bool notice_in_header;
	struct menu_rect actions[MENU_ACTION_MAX];
	size_t action_count;
	/* Declarations dropped because MENU_ACTION_MAX was reached. Counted, never
	 * silently ignored -- a nonzero value fails the golden. */
	size_t action_overflow;
};

/* COMPACT below 480 physical rows, exactly the rule the container views
 * already used; container_layout_for_height now delegates here so there is one
 * authority for "is this the split composition". */
enum menu_screen_layout menu_screen_layout_for(int width, int height);

bool menu_rect_empty(const struct menu_rect* r);
bool menu_rect_overlap(const struct menu_rect* a, const struct menu_rect* b);
bool menu_rect_contains(const struct menu_rect* outer,
						const struct menu_rect* inner);

/* menus.md: "Newly detected devices do not silently take over an occupied
 * player slot", and IMPLEMENTATION.md's open decision: "do not set
 * local_gameplay_ready merely to make a preview appear implemented." The
 * split/compact composition is admitted only once P2 is a real local player
 * WITH explicit body/collision admission; otherwise the owner keeps the
 * single-player composition. */
bool menu_split_composition_admitted(bool second_present, bool second_ready);

/* ---- declaration ------------------------------------------------------- */

void menu_composition_begin(struct menu_composition* c, enum menu_screen_id menu,
							int view_x, int view_y, int view_w, int view_h);
void menu_composition_window(struct menu_composition* c, int x, int y, int w,
							 int h);
/* Declare the header band, then reserve the measured card width with
 * menu_composition_header_notice before sealing the composition. */
void menu_composition_header(struct menu_composition* c, int x, int y, int w,
							 int h);
void menu_composition_header_notice(struct menu_composition*,int desired_width,int title_width);
struct menu_rect
menu_composition_header_content(const struct menu_composition* c);
/* The reserved floating band for a viewport, independent of any declaration --
 * so a menu can keep its widgets out of it before it declares them. */
struct menu_rect menu_notice_band(int view_x, int view_y, int view_w);

void menu_composition_action(struct menu_composition* c, int x, int y, int w,
							 int h);
/* Resolve `notice` / `notice_in_header`. Call once, after every action. */
void menu_composition_seal(struct menu_composition* c);

/* Index of the first declared action the resolved notice would cover, or
 * c->action_count when the composition is clean. */
size_t menu_composition_notice_conflict(const struct menu_composition* c);

/* ---- per-menu geometry (one authority, shared by render and the golden) -- */

/* Pause: `n` is the number of visible actions (2 guest/compact, 3 with
 * Options...). Rows are the approved 200-unit buttons with an 8 px gap. */
#define MENU_PAUSE_BUTTON_UNITS 200
#define MENU_PAUSE_ROW_H (20 * GFX_GUI_SCALE)
#define MENU_PAUSE_ROW_GAP 8
struct menu_rect menu_pause_row(const struct menu_composition* c, int index);
struct menu_rect menu_pause_status(const struct menu_composition* c, int rows);

/* Compact container header: fixed boxes, so the tab row, the Prev/Next
 * prompts and the reserved notice slot cannot collide whatever the tab labels
 * measure under either pack. (wx, wy) is the 640x240 compact content box's
 * top-left in physical pixels. */
#define MENU_CONTAINER_HEADER_Y 8
#define MENU_CONTAINER_HEADER_H 32
struct menu_rect menu_container_header_box(int wx, int wy);
struct menu_rect menu_container_tab_box(int wx, int wy);
struct menu_rect menu_container_prev_box(int wx, int wy);
struct menu_rect menu_container_next_box(int wx, int wy);

/* Sign editor: the reserved character-count area (approved 52 px) sits at the
 * right end of the header CONTENT box, so the line controls never shift as a
 * line approaches the 15-character limit. */
#define MENU_SIGN_COUNT_RESERVE_W 52
struct menu_rect menu_sign_count_box(const struct menu_composition* c);

/* Death: the approved layout puts the actions low in the affected viewport;
 * split stacks them shorter so both fit inside 240 rows. */
#define MENU_DEATH_BUTTON_UNITS 200
struct menu_rect menu_death_row(const struct menu_composition* c, int index);


/* ---- UI card 01: the safe area and the "Are you sure?" card -------------
 * DESIGN-LOCK (tmp/jobs/ui-overhaul-1117): safe area 640x480 x 32..607,
 * y 24..455 inclusive; split = two 640x240 halves, each with its own margins.
 * A pane is laid out LOCALLY (origin 0,0) and translated ONCE by its origin,
 * so draw, scissor and pointer all read the same translated rectangles.
 * Side margins are 5% of the width rounded up (32 at 640, the hint row's own
 * gutil_hint_row_margin rule); the outer edge of the TV keeps the full-screen
 * 24 px, and the centre seam keeps MENU_SAFE_SEAM_INSET (the lower Options
 * panel begins at y 252 = 240 + 12). Pure geometry like everything above. */
enum menu_pane {
	MENU_PANE_FULL,  /* the whole 640x480 frame */
	MENU_PANE_TOP,   /* upper split half: outer edge on top, seam below */
	MENU_PANE_BOTTOM /* lower split half: seam on top, outer edge below */
};
#define MENU_SAFE_OUTER_Y 24
#define MENU_SAFE_SEAM_INSET 12
/* menu_safe_rect(pane, x, y, w, h): the pane's safe rectangle in ABSOLUTE
 * pixels (local layout + origin); menu_rect_translate moves a rectangle.
 * menu_confirm_layout fills the confirmation card below. All three are
 * static inline at the end of this header: pure geometry with no link
 * dependency, so every narrow pool that compiles a screen gets them. */


/* The approved confirmation card (bA-astra-confirm-delete.png at 640x480):
 * a light bevelled panel, an inset title strip, the subject (world or server
 * name) and one plain consequence line, then ONE row of two 112-unit buttons
 * (the confirming answer left, the safe answer right). The hint row band is
 * the bottom of the safe rectangle; the panel never reaches it. */
#define MENU_CONFIRM_PANEL_W 480
/* Wave 2 (AUDIT-A "Are you sure?": box 470 drawn vs 484; name at normal
 * size vs larger): the FULL-SCREEN card is 484 wide and its subject line is
 * 20 px (bA-astra-confirm-delete.png: body(subject, 20)). A split pane keeps
 * 480 and 16 (local_pause.c's own box reads MENU_CONFIRM_PANEL_W). */
#define MENU_CONFIRM_PANEL_W_FULL 484
#define MENU_CONFIRM_SUBJECT_SIZE_FULL 20
#define MENU_CONFIRM_PANEL_H_FULL 216
#define MENU_CONFIRM_PANEL_H_SPLIT 140
#define MENU_CONFIRM_BUTTON_UNITS 112
#define MENU_CONFIRM_BUTTON_H (20 * GFX_GUI_SCALE)
#define MENU_CONFIRM_HINT_BAND_H 28
struct menu_confirm_layout {
	enum menu_pane pane;
	struct menu_rect view, safe, panel, title, subject, consequence;
	struct menu_rect buttons[2]; /* [0] left = confirming, [1] right = safe */
	struct menu_rect hints;      /* the bottom hint-row band of `safe` */
	int text_size;               /* font size of every line (16) */
	int subject_size;            /* the size screen_confirm.c draws the
								  * subject at (20 full screen, 16 in a
								  * pane; 0 = text_size for layouts built
								  * elsewhere), centred on `subject`'s rows */
};

/* ---- UI card 01: safe area + confirmation card (static inline, see above) */

static inline struct menu_rect menu_rect_translate(struct menu_rect r, int dx,
												   int dy) {
	r.x += dx;
	r.y += dy;
	return r;
}

/* Local (origin 0,0) safe rectangle of one pane. */
static inline struct menu_rect menu_safe_local(enum menu_pane pane, int w,
											   int h) {
	int side = (w * 5 + 99) / 100; /* gutil_hint_row_margin: 32 at 640 */
	int top = pane == MENU_PANE_BOTTOM ? MENU_SAFE_SEAM_INSET
									   : MENU_SAFE_OUTER_Y;
	int bottom = pane == MENU_PANE_TOP ? MENU_SAFE_SEAM_INSET
									   : MENU_SAFE_OUTER_Y;
	struct menu_rect r = {side, top, w - 2 * side, h - top - bottom};
	if(r.w < 0)
		r.w = 0;
	if(r.h < 0)
		r.h = 0;
	return r;
}

/* ---- KIT (DESIGN-BUILD 11-22): the design frame and the pane base --------
 * Every menu is laid out in a MENU_FRAME_W x 480 design frame and drawn at
 * ox = menu_frame_ox(width): 0 on a 640 wide 4:3 frame, 81 on the 802 wide
 * 16:9 frame. Boxes keep their shape; nothing is stretched. Only backdrops,
 * dims and the split seam span the whole width.
 * A split pane (640x240 design rows) starts its content at pane row
 * b = menu_pane_base(pane): 24 in the top pane (outer TV edge above), 12 in
 * the bottom pane (the seam above; screen row 252). A box may use rows
 * b .. b + MENU_PANE_BOX_ROWS - 1; the hint row's glyphs are rows
 * b + MENU_PANE_HINT_GLYPH_DY .. +23 and its words start at
 * b + MENU_PANE_HINT_TEXT_DY (the row gutil_hint_row_layout_locked gives for
 * the pane's safe rectangle, style B). Full screen: b = 0. Pure geometry. */
#define MENU_FRAME_W 640
#define MENU_PANE_BOX_ROWS 172
#define MENU_PANE_HINT_GLYPH_DY 178
#define MENU_PANE_HINT_TEXT_DY 182
static inline int menu_frame_ox(int width) {
	return (width - MENU_FRAME_W) / 2;
}
static inline int menu_pane_base(enum menu_pane pane) {
	return pane == MENU_PANE_TOP ? MENU_SAFE_OUTER_Y
		 : pane == MENU_PANE_BOTTOM ? MENU_SAFE_SEAM_INSET : 0;
}

static inline struct menu_rect menu_safe_rect(enum menu_pane pane, int view_x,
											   int view_y, int view_w,
											   int view_h) {
	return menu_rect_translate(menu_safe_local(pane, view_w, view_h), view_x,
							   view_y);
}

static inline void menu_confirm_layout(enum menu_pane pane, int view_x,
									   int view_y, int view_w, int view_h,
									   struct menu_confirm_layout* out) {
	if(!out)
		return;
	struct menu_confirm_layout l = {0};
	bool full = pane == MENU_PANE_FULL;
	/* Everything below is LOCAL; the one translation is at the end. */
	l.pane = pane;
	l.view = (struct menu_rect) {0, 0, view_w, view_h};
	l.safe = menu_safe_local(pane, view_w, view_h);
	l.hints = (struct menu_rect) {l.safe.x,
								  l.safe.y + l.safe.h - MENU_CONFIRM_HINT_BAND_H,
								  l.safe.w, MENU_CONFIRM_HINT_BAND_H};
	l.text_size = 8 * GFX_GUI_SCALE;
	int pad = full ? 10 : 8;
	int strip_h = full ? 28 : 24;
	int subject_gap = full ? 24 : 8;   /* strip bottom -> subject top */
	int line_pitch = full ? 40 : 22;   /* subject top -> consequence top */
	int panel_h = full ? MENU_CONFIRM_PANEL_H_FULL : MENU_CONFIRM_PANEL_H_SPLIT;
	int panel_w = full ? MENU_CONFIRM_PANEL_W_FULL : MENU_CONFIRM_PANEL_W;
	l.subject_size = full ? MENU_CONFIRM_SUBJECT_SIZE_FULL : l.text_size;
	if(panel_w > l.safe.w)
		panel_w = l.safe.w;
	/* Centred in the pane, lifted 8 px (the mockup's y 124 at 480). */
	l.panel = (struct menu_rect) {(view_w - panel_w) / 2,
								  (view_h - panel_h) / 2 - 8, panel_w, panel_h};
	l.title = (struct menu_rect) {l.panel.x + pad, l.panel.y + pad,
								  l.panel.w - 2 * pad, strip_h};
	int text_x = l.panel.x + pad + 10;
	int text_w = l.panel.w - 2 * (pad + 10);
	/* The subject LINE keeps its 16-px rectangle (other users of this
	 * layout draw their own subject there); a drawer that honours
	 * subject_size centres the larger name on that line's rows. */
	l.subject = (struct menu_rect) {text_x, l.title.y + strip_h + subject_gap,
									text_w, l.text_size};
	l.consequence = (struct menu_rect) {text_x,
										l.title.y + strip_h + subject_gap
											+ line_pitch,
										text_w, l.text_size};
	int bw = MENU_CONFIRM_BUTTON_UNITS * GFX_GUI_SCALE;
	int by = l.panel.y + l.panel.h - pad - MENU_CONFIRM_BUTTON_H;
	l.buttons[0] = (struct menu_rect) {l.panel.x + pad, by, bw,
									   MENU_CONFIRM_BUTTON_H};
	l.buttons[1] = (struct menu_rect) {l.panel.x + l.panel.w - pad - bw, by,
									   bw, MENU_CONFIRM_BUTTON_H};
	/* Translate once. */
	struct menu_rect* all[] = {&l.view,	   &l.safe,		   &l.panel,
							   &l.title,   &l.subject,	   &l.consequence,
							   &l.buttons[0], &l.buttons[1], &l.hints};
	for(size_t k = 0; k < sizeof(all) / sizeof(all[0]); k++)
		*all[k] = menu_rect_translate(*all[k], view_x, view_y);
	*out = l;
}

/* ---- UI card 02: tabs (DESIGN-LOCK "Tabs and slots") ---------------------
 * FROZEN after card 02. Pure geometry, static inline like the card 01
 * helpers above (no link dependency).
 *
 * menu_tab_step: the IB_GUI_PREVIOUS / IB_GUI_PAGE press edges of ONE frame
 * -> the new active tab. One press changes one tab and wraps at the ends;
 * both or neither pressed, or a screen with one page, changes nothing.
 *
 * menu_tab_strip_layout: tabs of the caller's widths, `gap` apart, from the
 * left of `box` (after the "<" arrow when there is one). With more than one
 * page and MENU_TAB_ARROWS, "<" and ">" sit at the two ends of the box; with
 * MENU_TAB_DOTS one page dot per page sits right-aligned before ">". A
 * one-page strip has neither, whatever the flags. A tab that does not fit
 * gets width 0 (not drawn, not hit) and `fits` is false. Every rectangle is
 * BOTH the drawn and the hit rectangle (gutil_tab_strip_draw paints them,
 * menu_tab_strip_hit tests them); dots are never hit.
 *
 * Round 2 (Sol R-UI02a P2-4):
 *   - `count` is the number of PAGES, up to MENU_TAB_STRIP_MAX (12: the
 *     crafting table has 9, r13-table-wii-hb2.png). More than that is
 *     REFUSED whole: the function returns false and `out` is an empty strip
 *     (count 0, fits false: nothing drawn, nothing hit). Never a silent cut
 *     to the first few. Raising the maximum is a card 02 change.
 *   - widths[k] == 0 means "page k has no tab on screen" (a window of 5
 *     shown tabs over 9 pages): it takes no room, is not drawn or hit, and
 *     is NOT an overflow -- its page dot stays. Only a tab that was asked
 *     for and does not fit clears `fits`.
 * Returns true when the strip was laid out (even if `fits` is false). */
#define MENU_TAB_STRIP_MAX 12
#define MENU_TAB_ARROWS 1u
#define MENU_TAB_DOTS 2u
#define MENU_TAB_ARROW_W 24
#define MENU_TAB_DOT 6
#define MENU_TAB_DOT_GAP 4
#define MENU_TAB_HIT_NONE (-1)
#define MENU_TAB_HIT_PREV (-2)
#define MENU_TAB_HIT_NEXT (-3)
struct menu_tab_strip {
	int count, active, dot_count;
	bool arrows, fits;
	struct menu_rect tabs[MENU_TAB_STRIP_MAX];
	struct menu_rect dots[MENU_TAB_STRIP_MAX];
	struct menu_rect prev, next;
};

static inline unsigned menu_tab_step(unsigned active, unsigned count,
									 bool previous, bool next) {
	if(count <= 1)
		return 0;
	if(active >= count)
		active = count - 1;
	if(previous == next)
		return active;
	return previous ? (active + count - 1) % count : (active + 1) % count;
}

static inline bool menu_tab_strip_layout(struct menu_rect box,
										 const int* widths, int count,
										 int active, int gap, unsigned flags,
										 struct menu_tab_strip* out) {
	if(!out)
		return false;
	struct menu_tab_strip s = {0};
	if(count < 0 || !widths)
		count = 0;
	if(count > MENU_TAB_STRIP_MAX) {
		*out = s; /* refused: an empty strip, fits == false */
		return false;
	}
	s.count = count;
	s.active = active < 0 ? 0
		: active >= count ? (count ? count - 1 : 0) : active;
	s.fits = true;
	int left = box.x, right = box.x + box.w;
	if(count > 1 && (flags & MENU_TAB_ARROWS)) {
		s.arrows = true;
		s.prev = (struct menu_rect) {box.x, box.y, MENU_TAB_ARROW_W, box.h};
		s.next = (struct menu_rect) {right - MENU_TAB_ARROW_W, box.y,
									 MENU_TAB_ARROW_W, box.h};
		left += MENU_TAB_ARROW_W + gap;
		right -= MENU_TAB_ARROW_W + gap;
	}
	if(count > 1 && (flags & MENU_TAB_DOTS)) {
		int total = count * MENU_TAB_DOT + (count - 1) * MENU_TAB_DOT_GAP;
		s.dot_count = count;
		for(int k = 0; k < count; k++)
			s.dots[k] = (struct menu_rect) {
				right - total + k * (MENU_TAB_DOT + MENU_TAB_DOT_GAP),
				box.y + (box.h - MENU_TAB_DOT) / 2, MENU_TAB_DOT,
				MENU_TAB_DOT};
		right -= total + gap;
	}
	int x = left;
	for(int k = 0; k < count; k++) {
		int w = widths[k] > 0 ? widths[k] : 0;
		if(!w || x + w > right) {
			if(w)
				s.fits = false; /* asked for, no room */
			s.tabs[k] = (struct menu_rect) {x, box.y, 0, box.h};
			continue;
		}
		s.tabs[k] = (struct menu_rect) {x, box.y, w, box.h};
		x += w + gap;
	}
	*out = s;
	return true;
}

static inline bool menu_tab_rect_hit(struct menu_rect r, float px, float py) {
	return r.w > 0 && r.h > 0 && px >= r.x && px < r.x + r.w && py >= r.y
		&& py < r.y + r.h;
}

/* The tab index under (px, py), MENU_TAB_HIT_PREV / _NEXT on an arrow, or
 * MENU_TAB_HIT_NONE. */
static inline int menu_tab_strip_hit(const struct menu_tab_strip* s, float px,
									 float py) {
	if(!s)
		return MENU_TAB_HIT_NONE;
	if(s->arrows && menu_tab_rect_hit(s->prev, px, py))
		return MENU_TAB_HIT_PREV;
	if(s->arrows && menu_tab_rect_hit(s->next, px, py))
		return MENU_TAB_HIT_NEXT;
	for(int k = 0; k < s->count; k++)
		if(menu_tab_rect_hit(s->tabs[k], px, py))
			return k;
	return MENU_TAB_HIT_NONE;
}

/* SPLITINV-MATCH round 3: the same, for a strip of kit frame-top tabs whose
 * rectangles are their painted FACES (gutil_tab_face / _joined): a tab is
 * hit only on its painted pixels (gutil_tab_face_hit: the two notched top
 * corners belong to no tab). Arrows are plain rectangles. A later tab wins
 * where two faces overlap is impossible: faces never overlap. */
static inline int menu_tab_strip_hit_faces(const struct menu_tab_strip* s,
										   float px, float py) {
	if(!s)
		return MENU_TAB_HIT_NONE;
	if(s->arrows && menu_tab_rect_hit(s->prev, px, py))
		return MENU_TAB_HIT_PREV;
	if(s->arrows && menu_tab_rect_hit(s->next, px, py))
		return MENU_TAB_HIT_NEXT;
	for(int k = 0; k < s->count; k++)
		if(gutil_tab_face_hit((struct gutil_button_bounds) {s->tabs[k].x,
			   s->tabs[k].y, s->tabs[k].w, s->tabs[k].h}, px, py))
			return k;
	return MENU_TAB_HIT_NONE;
}

#endif
