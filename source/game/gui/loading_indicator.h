/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* Three-block loading activity indicator (design-crit-1010 LT-001, maintainer
 * pick 2026-10-10 option B). Activity, not completion: one block is lit at a
 * time and the lit block steps every 0.4 s of the supplied episode clock, so
 * it is frame-rate independent. Pure layout; the caller draws with fep_fill. */
#ifndef LOADING_INDICATOR_H
#define LOADING_INDICATOR_H

#include <math.h>
#include <stdbool.h>

#define LOADING_INDICATOR_SQUARES 3
#define LOADING_INDICATOR_BORDER 2 /* px, drawn outside each square */
#define LOADING_INDICATOR_BORDER_RGB 0x45413B
#define LOADING_INDICATOR_LIT_RGB 0x80C050
#define LOADING_INDICATOR_UNLIT_RGB 0x20241F
#define LOADING_INDICATOR_STEP_S 0.4F

struct loading_indicator_square {
	int x, y, size;
};

struct loading_indicator {
	struct loading_indicator_square squares[LOADING_INDICATOR_SQUARES];
	int lit; /* 0..LOADING_INDICATOR_SQUARES-1 */
};

static inline void loading_indicator_layout(int width, int height,
	float elapsed_s, struct loading_indicator* out) {
	bool split = height <= 240;
	int size = split ? 12 : 16;
	int pitch = split ? 20 : 28;
	int top = split ? 56 : 208;
	int span = pitch * (LOADING_INDICATOR_SQUARES - 1) + size;
	int left = width / 2 - span / 2;
	for(int k = 0; k < LOADING_INDICATOR_SQUARES; k++) {
		out->squares[k].x = left + k * pitch;
		out->squares[k].y = top;
		out->squares[k].size = size;
	}
	/* Negative, NaN and infinite clocks clamp to the first block. */
	if(!(elapsed_s >= 0.0F) || isinf(elapsed_s)) {
		out->lit = 0;
		return;
	}
	/* Huge finite clocks (FLT_MAX) overflow the quotient to infinity, and
	 * fmodf(inf) is NaN; clamp those too so the int cast stays defined. */
	float quotient = elapsed_s / LOADING_INDICATOR_STEP_S;
	if(isinf(quotient)) {
		out->lit = 0;
		return;
	}
	float steps = floorf(quotient);
	out->lit = (int)fmodf(steps, (float)LOADING_INDICATOR_SQUARES);
}

/* UI card 12 (DESIGN-LOCK 2026-11-18 22:44, bK-*.png): the same three-block
 * activity marker, small, at the left of a loading column's stage line. The
 * lit block uses loading_indicator_layout's clock rule (0.4 s steps, bad
 * clocks clamp to the first block); only the geometry differs. */
#define LOADING_MARKER_SIZE 6
#define LOADING_MARKER_PITCH 10
/* Text after the marker starts this far right of the column (marker span
 * 2*10+6 = 26 px, its 2-px border, then a 10-px gap). */
#define LOADING_MARKER_TEXT_DX 40
static inline void loading_marker_layout(int x, int y, float elapsed_s,
	struct loading_indicator* out) {
	loading_indicator_layout(640, 480, elapsed_s, out); /* the lit block */
	for(int k = 0; k < LOADING_INDICATOR_SQUARES; k++) {
		out->squares[k].x = x + LOADING_INDICATOR_BORDER
			+ k * LOADING_MARKER_PITCH;
		out->squares[k].y = y;
		out->squares[k].size = LOADING_MARKER_SIZE;
	}
}

/* The locked LEFT COLUMN every loading state draws in (world load, portal
 * travel incl. the checkpoint frame, spawn search, the split join panel), in
 * the pane's LOCAL pixels (width x height; a split pane is 640x240).
 * Bounds: x inside the 5% side margin + 16 (48 at 640, as the picture);
 * y inside 24 px from BOTH edges of the pane, which lies inside card 01's
 * menu_safe_rect for the full frame and for both split halves (outer edge 24,
 * seam 12), so the column is the same for P1's and P2's half.
 * Rows top to bottom: the heading icon (40 px, existing art) with the heading
 * (24) and the world name (16) beside it at head_x, then at the column's x
 * the stage line (16; the marker or the measured percent), the bar (12 +
 * 2-px surround) and the tip card. The bar and the tip share x and width (the
 * lock: tip "directly under the bar at the bar's exact width").
 * UI card 12 r2 (lead, P2-4 "follow the lock"): the column is the picture's
 * width, 363 px (bK-*.png: 96..822 at 2x); a tip that needs more than two
 * lines makes the light card TALLER, never wider (loading_tips_layout). The
 * tip rows leave room for a three-line tip (the longest at 363 px, also
 * with a glyph on its last line: 108 px) inside 24 px of the pane's bottom,
 * full frame and split pane alike. */
#define LOADING_COLUMN_WIDTH_MAX 363
#define LOADING_COLUMN_EDGE_Y 24
/* The heading icon: 40 px, 4 px in from the column; the heading and the
 * world name start 59 px in (bK-*.png: icon 52..92, text 107 at 640). */
#define LOADING_COLUMN_ICON_SIZE 40
#define LOADING_COLUMN_ICON_DX 4
#define LOADING_COLUMN_HEAD_DX 59
struct loading_column {
	int x, width;		/* the column: bar and tip share both */
	int head_x;			/* heading + world name, right of the icon */
	int icon_x, icon_y;	/* the heading icon's top-left */
	int heading_y, name_y, stage_y, bar_y;
	int tip_y, bottom;	/* tip top; the lowest y anything may reach */
	int heading_size, text_size;
};
static inline void loading_column_layout(int width, int height,
	struct loading_column* out) {
	bool split = height <= 240;
	int side = (width * 5 + 99) / 100; /* menu_safe_local's side margin */
	out->x = side + 16;
	out->width = width - 2 * out->x;
	if(out->width > LOADING_COLUMN_WIDTH_MAX)
		out->width = LOADING_COLUMN_WIDTH_MAX;
	if(out->width < 0)
		out->width = 0;
	out->head_x = out->x + LOADING_COLUMN_HEAD_DX;
	out->heading_size = 24;
	out->text_size = 16;
	out->heading_y = split ? 24 : 216;
	out->name_y = split ? 50 : 246;
	out->stage_y = split ? 70 : 290;
	out->bar_y = split ? 92 : 314;
	out->tip_y = split ? 108 : 346;
	out->icon_x = out->x + LOADING_COLUMN_ICON_DX;
	out->icon_y = out->heading_y + (split ? 2 : 4);
	out->bottom = height - LOADING_COLUMN_EDGE_Y;
}

/* ---- Player 2's joining pane (DESIGN-BUILD 11-22 lane 3; r20 join-split,
 * maintainer pick 2026-11-20, binding by the 11-22 ruling) -----------------
 * "Player 2's half is a real loading pane from the first frame; the Cancel
 * hint sits in that pane's hint row, not in a chip on Player 1's
 * coordinates." Pure geometry and a pure decision; main.c owns the frame.
 *
 * The column, in the pane's LOCAL pixels (a split pane is width x 240; the
 * 640-wide design frame is drawn at ox = (width - 640) / 2, plan frame rule
 * 1). b is the pane's first content row (plan frame rule 2 / menu_header.h
 * menu_pane_base): 24 in the top pane, 12 in the bottom one -- Player 2's.
 * Rows, from the renderer that drew the picked picture
 * (r20/fable/render_r20_fable.py join_split): the emblem 40 px at
 * (ox + 51, b + 7), the heading 24 px at (ox + 108, b + 4), the world name
 * b + 34, the stage line b + 66 (marker at ox + 48, words 40 px right), the
 * tip card at (ox + 48, b + 96), 363 wide. The pane's own hint row has its
 * glyphs on rows b + 178 .. b + 201 (words from b + 182, style B), so the tip
 * card must end by b + 176: a card of one line (56 rows) or two (80 rows)
 * fits; a taller tip is not shown in this pane (loading_tips_layout). */
#define LOADING_JOIN_PANE_TOP_B 24
#define LOADING_JOIN_PANE_BOTTOM_B 12
#define LOADING_JOIN_PANE_HINT_GLYPH_DY 178
#define LOADING_JOIN_PANE_HINT_TEXT_DY 182
static inline void loading_join_pane_layout(int width, bool bottom_pane,
	struct loading_column* out) {
	int ox = (width - 640) / 2;
	int b = bottom_pane ? LOADING_JOIN_PANE_BOTTOM_B : LOADING_JOIN_PANE_TOP_B;
	if(ox < 0)
		ox = 0;
	out->x = ox + 48;
	out->width = LOADING_COLUMN_WIDTH_MAX;
	out->head_x = ox + 108;
	out->icon_x = ox + 51;
	out->icon_y = b + 7;
	out->heading_size = 24;
	out->text_size = 16;
	out->heading_y = b + 4;
	out->name_y = b + 34;
	out->stage_y = b + 66;
	out->bar_y = b + 88; /* never drawn: a join has no measured fraction */
	out->tip_y = b + 96;
	out->bottom = b + LOADING_JOIN_PANE_HINT_GLYPH_DY - 2;
}

/* WHEN the pane is up. Every input is something main.c already has this
 * frame; nothing here changes admission, residency or the server.
 * The pane belongs to a join that is still TRYING (the guest session's phase
 * REQUESTED, INSTALLING, CONFIRMING or ATTACHED) and has no body yet. It ends
 * the frame the body is admitted (the second view takes the same half), the
 * join fails or is refused (the "Could not join" card speaks), the guest
 * leaves, or Player 1's frame stops being the in-game one (a full-screen
 * menu, Pause, a world switch, a failed load: those keep the whole screen,
 * as before -- the join itself goes on behind them and the join notice card
 * is shown again). A frame under 480 rows has no room for two panes. */
struct loading_join_pane_in {
	bool local_world;   /* local-authority session, not a remote server */
	bool world_ready;   /* world loaded, no switch pending, host has a body */
	bool host_ingame;   /* Player 1's screen is the in-game screen */
	bool paused, failed;
	bool tall;          /* the frame is at least 480 rows */
	bool joining;       /* guest phase REQUESTED .. ATTACHED */
	bool admitted;      /* the guest's body is in (local_gameplay_ready) */
	bool join_failed;   /* the bounded Join terrain wait failed */
	bool two_views;     /* this frame already draws two views */
};
static inline bool loading_join_pane_wanted(
	const struct loading_join_pane_in* in) {
	return in && in->local_world && in->world_ready && in->host_ingame
		&& !in->paused && !in->failed && in->tall && in->joining
		&& !in->admitted && !in->join_failed && !in->two_views;
}

/* One step per frame, AFTER the split layout has moved (pane_height is the
 * lower pane's height this frame, 0 .. 240 on a 480-row frame).
 *  - strip: the pane is still sliding in (under 240 rows). Text is never
 *    squeezed into an arriving strip (the split rule): a plain fill.
 *  - full: the whole pane, with its own "Cancel" hint row.
 *  - hide_notice: the "Joining as Player 2 [Cancel]" card on Player 1's
 *    coordinates is not drawn while the pane (or its strip) says the same:
 *    from the opening frame on (the layout needs a frame or more before the
 *    strip has a row), and again shown if the pane later has no rows (the
 *    layout folded it away: Player 2's controller lost past the grace).
 *  - cancel: Player 2 pressed Back on a frame AFTER the hint row was first
 *    drawn (never on the frame the pane opens, so a press that was already
 *    down when the pane arrived cannot cancel what the player has not seen),
 *    and only while the pane is whole. One frame; the caller then leaves.
 *  - elapsed_s: the pane's own clock (marker), 0 on its first frame.
 *  - opened / closed: the edges (the tip episode begins / ends). */
struct loading_join_pane_state {
	bool open;            /* wanted on the previous step */
	bool had_rows;        /* the pane has had at least one row since opening */
	unsigned full_frames; /* frames the whole pane was drawn, saturating */
	float elapsed_s;
};
struct loading_join_pane_out {
	bool wanted, strip, full, hide_notice, cancel, opened, closed;
	float elapsed_s;
};
static inline void loading_join_pane_step(struct loading_join_pane_state* s,
	bool wanted, int pane_height, bool back_pressed, float dt,
	struct loading_join_pane_out* out) {
	struct loading_join_pane_out o = {0};
	if(!(dt >= 0.0F) || isinf(dt))
		dt = 0.0F;
	o.wanted = wanted;
	o.opened = wanted && !s->open;
	o.closed = !wanted && s->open;
	if(!wanted) {
		*s = (struct loading_join_pane_state) {0};
		*out = o;
		return;
	}
	if(o.opened) {
		s->full_frames = 0;
		s->had_rows = false;
		s->elapsed_s = 0.0F;
	} else
		s->elapsed_s += dt;
	s->open = true;
	o.elapsed_s = s->elapsed_s;
	if(pane_height > 0)
		s->had_rows = true;
	o.hide_notice = pane_height > 0 || !s->had_rows;
	o.full = pane_height >= 240;
	o.strip = pane_height > 0 && !o.full;
	o.cancel = o.full && s->full_frames >= 1 && back_pressed;
	if(o.full) {
		if(s->full_frames < 1000000u)
			s->full_frames++;
	} else
		s->full_frames = 0;
	*out = o;
}

#endif
