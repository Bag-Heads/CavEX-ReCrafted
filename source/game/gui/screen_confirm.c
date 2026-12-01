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
#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "../../platform/input_owner.h"
#include "../game_state.h"
#include "frontend_presentation.h"
#include "menu_header.h"
#include "screen.h"

/* Beta GuiYesNo [740c583]: dirt background, message1 centered at y=70
 * (0xFFFFFF), message2 at y=90, two 150-wide GuiSmallButtons at
 * (w/2-155, h/6+96) and (w/2-155+160, h/6+96). actionPerformed hands
 * `id == 0` (the yes button) to the parent. Our shape: the OPENER stores
 * a callback; the callback owns the follow-up screen_set (exactly like
 * Beta's deleteWorld -> displayGuiScreen). Input is pointer + d-pad
 * dual-drive per the Wiimote floor rule; IB_INVENTORY/IB_HOME = the no
 * button (a confirm screen never destroys on back-out).
 *
 * DESTRUCTIVE CALLERS (checked 2026-09-21, every screen_confirm_setup in the
 * tree): screen_select_world.c's sworld_delete_selected -- since UI card 01
 * the TYPED opener (screen_confirm_setup_subject: "Delete world" / "Back"),
 * cb = sworld_delete_confirmed, YES erases a world directory; and
 * screen_multiplayer_setup.c's mps_delete_selected -- "Remove" / "Cancel",
 * cb = mps_delete_confirmed, YES removes a saved server AND persists the list.
 * Both put the destruction on YES, and both now SAY SO at the call site by
 * passing SCREEN_CONFIRM_ANSWER_NO as the safe answer. Third caller
 * (IMP-QUIT-UNSAVABLE, 2026-10-21): screen_pause.c's
 * screen_pause_exit_unsavable -- "Quit anyway" / "Try again", YES gives up
 * the named unsavable chunks' unsaved changes, NO (safe) retries the save.
 * The convert-notice-1024 three-line variant (screen_confirm_setup3) was
 * removed by ui-build-1026/T09: the Beta-world question is its own screen now
 * (screen_convert_backup.c), and every dialog here is the Beta two-line
 * GuiYesNo again (tests/test_import_convert_notice.c pins the layout). */

#define CONFIRM_BTN_W 150

static char confirm_msg1[128];
static char confirm_msg2[128];
static char confirm_yes[32];
static char confirm_no[32];
static void (*confirm_cb)(bool yes);
/* UI card 01: the typed dialog (screen_confirm_setup_subject). False for
 * every screen_confirm_setup caller, whose layout is untouched. */
static bool confirm_typed;
static char confirm_title[64];
static char confirm_subject[160]; /* screen_select_world's modal_name size */
static char confirm_consequence[128];
/* Maintainer ruling 2026-11-19 (UI01 r3): the typed opener's explicit
 * destructive flag (screen_confirm_spec.destructive; delete world). Only then
 * does the pointer-must-be-on-it rule apply; every screen_confirm_setup
 * caller keeps b274e235a's Select rule (Sol R-UI01b P1-2). */
static bool confirm_destructive;
/* True when the PREVIOUS frame ended with the pointer valid, the sprite on
 * the destructive answer and Select up (input_held false): one full settled
 * frame, Select released. Written every update, cleared on reset. */
static bool confirm_settled;
/* UI card 12 r2 (Sol R-UI12a P1-2): the typed opener's settled_pointer flag
 * (the shared rule, gutil_settled_activate, menu_focus.h; card 10). */
static bool confirm_settled_pointer;
/* UI card 10 r2: the typed opener's in_game flag (quit-unsavable). */
static bool confirm_in_game;
/* UI card 10 r3: the settled-pointer rule's state (gutil_settled_activate,
 * gui_util.h), used by the typed in-game dialog (quit-unsavable) and by any
 * typed opener with settled_pointer (card 12). Every other front-end opener
 * keeps card 01's rule below. */
static struct gutil_settle confirm_settle;

/* Which answer changes nothing. Astra ruling 2 item 5 asked for it "by
 * meaning, not an unexplained index"; review A6-5 pointed out that a constant
 * inside this screen is not the caller saying so, and a future dialog whose
 * safe answer is YES would silently get the wrong default. It is now the
 * OPENER's word: screen_confirm_setup's safe_answer parameter, declared in
 * screen.h next to enum screen_confirm_answer. */
static enum screen_confirm_answer confirm_safe_answer
	= SCREEN_CONFIRM_ANSWER_NO;
static int selected; /* a screen_confirm_answer */
/* WHO CHOSE the highlight -- see screen_title.c's note (lead ruling R-A).
 * On THIS screen it is what keeps a pointer-armed Delete from being answered
 * by a press over empty space after an IR blip (review A6-1). */
static enum gutil_menu_origin confirm_origin;
/* Astra menu review item 13: hover used to assign `selected` on EVERY update
 * while the pointer was merely VALID, so a resting Wii Remote could pull the
 * selection back onto the DESTRUCTIVE button right after the player stepped
 * off it. Same movement-based arbitration screen_options.c uses.
 *
 * A3 C-1 then found the other half, and round 2 answered it by re-arming the
 * arbitration on every invalid->valid transition. Astra ruling 2 REMOVED that
 * re-arm: a reacquired pointer is deliberately a non-owner (the helper's rule,
 * pinned by tests/test_options_env.c), and what makes the destructive answer
 * safe is now the ACTIVATION rule instead -- the press is decided against what
 * the sprite rests on, so a sprite on Cancel can never answer Delete, with no
 * dependence on IR validity timing at all. */
static struct gutil_menu_focus focus;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;

void screen_confirm_setup(const char* msg1, const char* msg2,
						  const char* yes_label, const char* no_label,
						  enum screen_confirm_answer safe_answer,
						  void (*cb)(bool yes)) {
	assert(msg1 && msg2 && yes_label && no_label && cb);
	snprintf(confirm_msg1, sizeof(confirm_msg1), "%s", msg1);
	snprintf(confirm_msg2, sizeof(confirm_msg2), "%s", msg2);
	snprintf(confirm_yes, sizeof(confirm_yes), "%s", yes_label);
	snprintf(confirm_no, sizeof(confirm_no), "%s", no_label);
	confirm_cb = cb;
	assert(safe_answer == SCREEN_CONFIRM_ANSWER_YES
		   || safe_answer == SCREEN_CONFIRM_ANSWER_NO);
	confirm_safe_answer = safe_answer;
	confirm_typed = false;
	confirm_destructive = false;
	/* UI card 10 r2: a legacy opener is never the in-game dialog. */
	confirm_in_game = false;
	screen_confirm.render_world = screen_confirm.world_hud = false;
	confirm_settled_pointer = false;
}

void screen_confirm_setup_subject(const struct screen_confirm_spec* spec) {
	assert(spec && spec->title && spec->subject && spec->consequence
		   && spec->yes_label && spec->no_label && spec->cb);
	assert(spec->safe_answer == SCREEN_CONFIRM_ANSWER_YES
		   || spec->safe_answer == SCREEN_CONFIRM_ANSWER_NO);
	snprintf(confirm_title, sizeof(confirm_title), "%s", spec->title);
	snprintf(confirm_subject, sizeof(confirm_subject), "%s", spec->subject);
	snprintf(confirm_consequence, sizeof(confirm_consequence), "%s",
			 spec->consequence);
	snprintf(confirm_yes, sizeof(confirm_yes), "%s", spec->yes_label);
	snprintf(confirm_no, sizeof(confirm_no), "%s", spec->no_label);
	/* The legacy line buffers are not drawn by the typed layout; cleared so
	 * nothing stale can be read back as this dialog's text. */
	confirm_msg1[0] = confirm_msg2[0] = '\0';
	confirm_cb = spec->cb;
	confirm_safe_answer = spec->safe_answer;
	confirm_typed = true;
	confirm_destructive = spec->destructive;
	/* UI card 10 r2 (R-UI10a P2-3): only an opener that says it is in game
	 * keeps the paused world and the owner's HUD behind the card; screen.c
	 * dims the world and draws the HUD before this screen's content. */
	confirm_in_game = spec->in_game;
	screen_confirm.render_world = screen_confirm.world_hud = spec->in_game;
	confirm_settled_pointer = spec->settled_pointer;
}

/* ---- the typed layout (UI card 01) ---------------------------------------
 * ONE geometry authority (menu_confirm_layout) for the draw, the pointer
 * hit-test and the test hooks. The front end runs the confirmation
 * full-screen for player 0; a split pane (height < 480) lays out as the top
 * pane at origin 0 -- live per-pane routing is card 10's. */
static void confirm_typed_layout(int width, int height,
								 struct menu_confirm_layout* l) {
	menu_confirm_layout(height >= 480 ? MENU_PANE_FULL : MENU_PANE_TOP, 0, 0,
						width, height, l);
}

static struct gutil_button_bounds confirm_bounds_of(struct menu_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.w, r.h};
}

/* Where the subject is drawn: the larger name (wave 2: 20 px full screen)
 * centred on the layout's 16-px subject line. */
static int confirm_subject_y(const struct menu_confirm_layout* l) {
	int size = l->subject_size ? l->subject_size : l->text_size;
	return l->subject.y - (size - l->text_size) / 2;
}

/* The three lines exactly as drawn: each fitted to its own room with the
 * real font ("..." when cut, never mid-glyph). Caller buffers, no heap. */
static void confirm_typed_lines(const struct menu_confirm_layout* l,
								char title[64], char subject[160],
								char consequence[128]) {
	int e = GFX_GUI_SCALE;
	fep_text_fit(title, 64, confirm_title, l->text_size, l->title.w - 6 * e);
	fep_text_fit(subject, 160, confirm_subject,
				 l->subject_size ? l->subject_size : l->text_size,
				 l->subject.w);
	fep_text_fit(consequence, 128, confirm_consequence, l->text_size,
				 l->consequence.w);
}

/* The hint row: Move (a legend), Select, Back -- the mockup's three, under
 * the locked policy inside the pane's safe rectangle, from the owner's own
 * prompt frame (remaps included). Move shows the bindings that ACTUALLY move
 * the highlight here -- IB_GUI_LEFT and IB_GUI_RIGHT (screen_confirm_update's
 * `navigating`) -- as the owner has them bound: one glyph when both resolve to
 * the same cell (the whole-D-pad glyph), the pair when a remap split them. */
#define CONFIRM_TYPED_LEGENDS (1u << 0) /* Move */

static bool confirm_typed_hint_row(const struct input_player_frame* f,
								   const struct menu_confirm_layout* l,
								   struct gutil_hint_row* row) {
	bool one = f->glyphs[IB_GUI_LEFT] == f->glyphs[IB_GUI_RIGHT];
	const struct gutil_hint_item hints[] = {
		{{IB_GUI_LEFT, IB_GUI_RIGHT}, one ? 1 : 2, "Move", 0, false},
		{{IB_GUI_CLICK}, 1, "Select", 1, false},
		{{IB_INVENTORY}, 1, "Back", 2, true}};
	return gutil_hint_row_layout_locked(
		f, confirm_bounds_of(l->safe), l->pane != MENU_PANE_FULL,
		GUTIL_HINT_ALIGN_CENTRE, hints, (int)(sizeof(hints) / sizeof(hints[0])),
		CONFIRM_TYPED_LEGENDS, row);
}

/* The message lines as the render draws them: text and top y, in draw order.
 * Always the Beta layout: two lines at y=70/90 units. */
static int confirm_lines(const char* text[3], int y[3]) {
	int sc = GFX_GUI_SCALE;
	text[0] = confirm_msg1;
	text[1] = confirm_msg2;
	y[0] = 70 * sc;
	y[1] = 90 * sc;
	return 2;
}

static void confirm_rect(int width, int height, int idx, int* bx, int* by) {
	int s = GFX_GUI_SCALE;
	/* [740c583 GuiYesNo.initGui]: w/2-155 and w/2-155+160, h/6+96 */
	*bx = width / 2 - 155 * s + idx * 160 * s;
	*by = height / 6 + 96 * s;
}

static void screen_confirm_reset(struct screen* s, int width, int height) {
	s->open_serial++; /* round 3: one more opening (screen.h) */
	(void)s;
	(void)width;
	(void)height;
	assert(confirm_cb); /* setup() must precede screen_set */
	input_pointer_enable(true);
	/* MODAL ENTRY selects the non-destructive answer (ruling 2 item 5). This
	 * is the ONLY place it is applied: round 2 also re-applied it on every IR
	 * reacquisition, which silently discarded a directional choice (A3 NEW-4)
	 * and diverged from the rule tests/test_options_env.c pins. Beta has no
	 * d-pad default at all [740c583 GuiYesNo]. */
	selected = confirm_safe_answer;
	confirm_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	focus = (struct gutil_menu_focus) {0};
	pointer_available = false;
	confirm_settled = false;
	confirm_settle = (struct gutil_settle) {0};
}

/* Answer k's button as drawn: the typed layout's, or the Beta GuiYesNo
 * rectangle for the legacy dialog. */
static struct gutil_button_bounds confirm_button_bounds(int width, int height,
														int k) {
	if(confirm_typed) {
		struct menu_confirm_layout l;
		confirm_typed_layout(width, height, &l);
		return confirm_bounds_of(l.buttons[k]);
	}
	int bx, by;
	confirm_rect(width, height, k, &bx, &by);
	return gutil_button_rect(bx, by, CONFIRM_BTN_W);
}

static int confirm_button_at(float x, float y) {
	for(int k = 0; k < 2; k++) {
		struct gutil_button_bounds bounds
			= confirm_button_bounds(gfx_width(), gfx_height(), k);
		if(gutil_button_hit(&bounds, x, y))
			return k;
	}
	return GUTIL_MENU_TARGET_NONE;
}

/* The button the SPRITE rests on, or GUTIL_MENU_TARGET_NONE. Both answers are
 * always enabled on this screen. */
static int confirm_pointer_button(void) {
	if(!pointer_available)
		return GUTIL_MENU_TARGET_NONE;
	return confirm_button_at(pointer_x, pointer_y);
}

static void screen_confirm_update(struct screen* s, float dt) {
	(void)s;
	(void)dt;

	pointer_available = input_pointer(&pointer_x, &pointer_y, &pointer_angle);

	/* UI01 r2, review R-UI01a P1-1 (data loss): POINTER LOSS RETURNS THE
	 * HIGHLIGHT TO THE SAFE ANSWER. Without this, "hover Delete, IR lost for
	 * one frame, reacquired over Delete, fresh A" activated Delete: the old
	 * highlight survived the loss, so hovered == selected on the first frame
	 * back and the ruling-B FOCUS_ONLY step never ran. Resetting on the
	 * valid -> invalid edge (focus.pointer_valid is last frame's validity,
	 * written only by gutil_menu_pointer_focus below) means the reacquired
	 * sprite must FIRST re-arm Delete (a FOCUS_ONLY press, or a real move
	 * onto it) before any later press can answer it. A directional choice is
	 * reset too: a reacquired sprite over Delete would otherwise activate it
	 * the same way. Applies to every opener of this screen (typed and legacy
	 * -- remove-server, quit-unsavable, title tutorial, storage note); only
	 * state changes, no render code. A D-pad-only player whose pointer never
	 * becomes valid never sees an edge, so toggling is unaffected. */
	/* UI01 r3 (Sol R-UI01b P1-1): the loss frame ENDS on the safe answer
	 * whatever was pressed -- a Left/Right on that same frame used to toggle
	 * the fresh reset straight back onto Delete (origin DIRECTIONAL), and a
	 * sprite reacquired over Delete then answered it with its first Select.
	 * So the direction is ignored on the loss frame (it moves nothing and is
	 * not a navigation for the activation rule either). */
	if(confirm_typed && (confirm_in_game || confirm_settled_pointer)) {
		/* UI card 10 r3 (Sol R-UI10b P1-2): the in-game typed dialog follows
		 * the shared settled-pointer rule. Pointer on screen: Select answers
		 * only the button the pointer has rested on for a full frame, on a
		 * fresh press; over the card, the hint row or the world it does
		 * nothing -- not even the safe answer (Close/Home are the safe
		 * answer). The loss frame ignores Left/Right and Select and ends on
		 * the safe answer. Pointer off screen: D-pad + Select; the answer
		 * that loses data also needs its own fresh press. UI card 12 r2 (Sol
		 * R-UI12a P1-2): a typed opener with settled_pointer (the front-end
		 * note) uses this same block; it keeps its backdrop (render_world and
		 * world_hud stay keyed on in_game only). */
		bool lost = gutil_settle_lost(&confirm_settle, pointer_available);
		bool nav = !lost
			&& (input_pressed(IB_GUI_LEFT) || input_pressed(IB_GUI_RIGHT));
		bool owner = gutil_menu_pointer_focus(&focus, pointer_available,
											  pointer_x, pointer_y, nav);
		int over = confirm_pointer_button();
		if(owner && over != GUTIL_MENU_TARGET_NONE) {
			selected = over;
			confirm_origin = GUTIL_MENU_ORIGIN_POINTER;
		}
		if(nav) {
			selected = 1 - selected;
			confirm_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
		}
		bool press = input_pressed(IB_GUI_CLICK);
		int highlight = selected;
		int answer = gutil_settled_activate(&confirm_settle, pointer_available,
			over, &highlight, press && !nav,
			press || input_held(IB_GUI_CLICK), (int)confirm_safe_answer,
			confirm_destructive ? 1u << (1 - (int)confirm_safe_answer) : 0u);
		if(highlight == 0 || highlight == 1)
			selected = highlight;
		if(lost)
			confirm_origin = GUTIL_MENU_ORIGIN_DEFAULT;
		if(answer == 0 || answer == 1) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			void (*cb)(bool) = confirm_cb;
			confirm_cb = NULL;
			cb(answer == SCREEN_CONFIRM_ANSWER_YES);
			return;
		}
		if(press)
			return;
		if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME)) {
			void (*cb)(bool) = confirm_cb;
			confirm_cb = NULL;
			cb(false);
		}
		return;
	}

	bool pointer_lost = focus.pointer_valid && !pointer_available;
	if(pointer_lost) {
		selected = confirm_safe_answer;
		confirm_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	}

	bool navigating = !pointer_lost
		&& (input_pressed(IB_GUI_LEFT) || input_pressed(IB_GUI_RIGHT));
	bool pointer_owner = gutil_menu_pointer_focus(&focus, pointer_available,
												  pointer_x, pointer_y,
												  navigating);
	int hovered = confirm_pointer_button();
	/* The destructive answer's settle state (typed destructive opener only
	 * reads it): `settled_before` = the previous frame ended valid, on it,
	 * Select up; this frame's value is stored for the next. */
	int destructive_answer = 1 - (int)confirm_safe_answer;
	bool settled_before = confirm_settled;
	confirm_settled = pointer_available && hovered == destructive_answer
		&& !input_held(IB_GUI_CLICK);
	if(pointer_owner && hovered != GUTIL_MENU_TARGET_NONE) {
		selected = hovered;
		confirm_origin = GUTIL_MENU_ORIGIN_POINTER;
	}

	if(navigating) {
		selected = 1 - selected;
		confirm_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}

	/* D1 (Astra ruling 5, closing review A16-1). R-E made the FIRST A on a
	 * fresh confirmation a no-op for the commonest Wii posture -- Remote in
	 * hand, pointed at the TV, sprite over empty space, D-pad for navigation
	 * -- because the ring opens ORIGIN_DEFAULT. The only navigation this
	 * screen has is LEFT/RIGHT and it TOGGLES, so the natural recovery from a
	 * dead button moved the highlight onto the DESTRUCTIVE answer and stamped
	 * it DIRECTIONAL; the next A deleted. Measured on a real world by the
	 * reviewer: A (nothing), RIGHT, A -> world gone.
	 *
	 * So while the SELECTION IS THE OPENER'S DECLARED SAFE ANSWER, this
	 * screen hands the helper DIRECTIONAL: the safe answer is the screen's
	 * own declared intent and is non-destructive by construction, so A
	 * dismisses the dialog and only a deliberate toggle can arm the other
	 * one. The exception is by MEANING, never by index, and it is NEVER
	 * transferred to the destructive answer -- the moment `selected` is not
	 * the safe answer the real sticky origin applies and R-D guards it, which
	 * is why this is computed per frame rather than stored. */
	enum gutil_menu_origin decide_origin = selected == (int)confirm_safe_answer
		? GUTIL_MENU_ORIGIN_DIRECTIONAL
		: confirm_origin;

	/* The ONE activation path (ruling 2 item 1); see screen_title.c for why
	 * input_pressed alone satisfies the fresh-press requirement. */
	bool activate_pressed = input_pressed(IB_GUI_CLICK);
	struct gutil_menu_decision decision
		= gutil_menu_activate_decide((struct gutil_menu_activate_state) {
			.pressed = activate_pressed,
			.navigated = navigating,
			.pointer_valid = pointer_available,
			.selection_origin = decide_origin,
			.hovered = hovered,
			.hovered_enabled = hovered != GUTIL_MENU_TARGET_NONE,
			.selected = selected,
			.selected_enabled = true,
			/* R-D: the answer that is NOT the declared safe one performs
			 * whatever the dialog is asking about. It activates only if the
			 * sprite is resting on it or a direction press chose it -- so
			 * "aim at Delete, lower the Remote, press A" does nothing
			 * (review A9-1). */
			.selected_destructive = selected != (int)confirm_safe_answer,
			/* Every opener of this screen is a destructive confirmation
			 * (the caller list above: Delete world, Remove server), so a
			 * sprite/ring mismatch only moves focus (Astra D2-destructive
			 * ruling B). */
			.destructive_dialog = true,
		});
	/* Maintainer ruling 2026-11-19 (UI01 r2 P1-2, narrowed in r3 by Sol
	 * R-UI01b P1-2): ONLY on the typed opener flagged destructive (delete
	 * world), while the pointer is on screen, the destructive answer fires
	 * only with the sprite on it -- and settled there: the previous frame
	 * already ended with the pointer valid over it and Select up, so a
	 * reacquire frame (after any loss, or a first acquisition) never answers
	 * it, and Select must be released and pressed fresh while it rests
	 * there. A press over a hint cell (the Move legend included), the card,
	 * the gap or the backdrop does nothing. With the pointer OFF screen the
	 * D-pad + A still confirms (R-D). The safe answer is untouched (D1).
	 * Legacy screen_confirm_setup openers (remove server, quit-unsavable,
	 * title tutorial, storage note) and a typed opener not flagged
	 * destructive keep b274e235a's Select exactly; they keep only the
	 * pointer-loss reset above. */
	if(confirm_typed && confirm_destructive
	   && decision.action == GUTIL_MENU_ACTIVATE
	   && decision.target == destructive_answer && pointer_available
	   && (hovered != decision.target || !settled_before))
		decision.action = GUTIL_MENU_NOTHING;
	if(decision.action == GUTIL_MENU_FOCUS_ONLY) {
		selected = decision.selected;
		/* The helper changes the origin in exactly ONE case -- the pointer
		 * FOCUS_ONLY branch, which stamps POINTER because the sprite chose
		 * the new selection (gui_util.c:325-332); everywhere else it echoes
		 * what it was given. Writing it back only here is therefore identical
		 * to the previous unconditional write-back for every input, and it is
		 * what keeps D1's per-frame exception above out of the STICKY origin:
		 * the exception must never travel with the player to the destructive
		 * answer. */
		confirm_origin = decision.selection_origin;
	}
	if(decision.action == GUTIL_MENU_ACTIVATE) {
		/* Beta GuiScreen.mouseClicked plays the click for an enabled
		 * button before the action. */
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
		void (*cb)(bool) = confirm_cb;
		confirm_cb = NULL;
		cb(decision.target == SCREEN_CONFIRM_ANSWER_YES);
		return;
	}

	/* R-C: a press the rule CONSUMED reaches nothing else this frame -- on a
	 * table where activate shares a button with Close, it would otherwise
	 * ANSWER this dialog on a frame the player meant as a navigation. */
	if(activate_pressed)
		return;

	/* Back-out = the no button (never the destructive path). */
	if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME)) {
		void (*cb)(bool) = confirm_cb;
		confirm_cb = NULL;
		cb(false);
	}
}

/* See screen.h. `selected` is exactly what screen_confirm_render2D draws
 * hovered and what the activation decision reads, so this is a naming of the
 * live highlight, never a second opinion about it. */
bool screen_confirm_focus_is_safe(void) {
	return gstate.players[0].current_screen == &screen_confirm
		&& selected == (int)confirm_safe_answer;
}

/* UI card 01: the approved card (bA-astra-confirm-delete.png). */
static void confirm_render_typed(int width, int height) {
	int e = GFX_GUI_SCALE;
	/* In game the paused world, its dim and the owner's hearts and hotbar
	 * are already on screen (screen.c, world_hud): no backdrop over them. */
	if(!confirm_in_game && !fep_backdrop(width, height, FEP_BACKDROP_WASH_MENU))
		gutil_bg();
	struct menu_confirm_layout l;
	confirm_typed_layout(width, height, &l);
	struct gutil_button_bounds panel = confirm_bounds_of(l.panel);
	gutil_light_card(&panel);
	char title[64], subject[160], consequence[128];
	confirm_typed_lines(&l, title, subject, consequence);
	struct gutil_button_bounds strip = confirm_bounds_of(l.title);
	gutil_title_strip(&strip, title);
	/* Ink on the light card: Beta's container-title grey 0x404040. */
	gutil_text_rgb(l.subject.x, confirm_subject_y(&l), subject,
				   l.subject_size ? l.subject_size : l.text_size, false,
				   GUTIL_INK_RGB);
	gutil_text_rgb(l.consequence.x, l.consequence.y, consequence,
				   l.text_size, false, GUTIL_INK_RGB);
	const char* labels[2] = {confirm_yes, confirm_no};
	for(int k = 0; k < 2; k++) {
		char label[32];
		fep_text_fit(label, sizeof(label), labels[k], l.text_size,
					 l.buttons[k].w - 4 * e);
		struct gutil_button_bounds b = confirm_bounds_of(l.buttons[k]);
		gutil_menu_row_draw(&b, label, true, selected == k);
	}
	struct input_player_frame hint_f;
	input_prompt_frame(0, &hint_f);
	struct gutil_hint_row hint_row;
	if(confirm_typed_hint_row(&hint_f, &l, &hint_row))
		gutil_hint_row_draw(&hint_row);
}

static void screen_confirm_render2D(struct screen* s, int width, int height) {
	(void)s;
	int sc = GFX_GUI_SCALE;

	if(confirm_typed) {
		confirm_render_typed(width, height);
		goto pointer;
	}

	gutil_bg(); /* drawDefaultBackground */

	/* messages at y=70 / y=90, centered, 0xFFFFFF [740c583 GuiYesNo
	 * .drawScreen] (confirm_lines). */
	const char* lines[3];
	int line_y[3];
	int line_count = confirm_lines(lines, line_y);
	for(int k = 0; k < line_count; k++)
		gutil_text((width - gutil_font_width(lines[k], 8 * sc)) / 2,
				   line_y[k], lines[k], 8 * sc, true);

	const char* labels[2] = {confirm_yes, confirm_no};
	for(int k = 0; k < 2; k++) {
		int bx, by;
		confirm_rect(width, height, k, &bx, &by);
		bool hover = selected == k;
		gutil_button_draw(bx, by, CONFIRM_BTN_W, labels[k], true, hover);
	}

	/* The centred hint row (controller UI redesign 10-31, A1 helper). */
	{
		struct input_player_frame hint_f;
		input_prompt_frame(0, &hint_f);
		const struct gutil_hint_item hint_items[] = {
			{{IB_GUI_LEFT}, 1, "Switch", 0, false},
			{{IB_GUI_CLICK}, 1, "Confirm", 1, false},
			{{IB_INVENTORY}, 1, "Back", 2, true}};
		struct gutil_hint_row hint_row;
		if(gutil_hint_row_layout(&hint_f, 0, 0, width, height, false,
				GUTIL_HINT_ALIGN_CENTRE, hint_items, 3, &hint_row))
			gutil_hint_row_draw(&hint_row);
	}

pointer:
	if(pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(pointer_x, pointer_y, glm_rad(pointer_angle), 0,
							 0, 256, 256, 48 * sc, 48 * sc);
	}
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* The answer screen_confirm_render2D draws HOVERED -- literally `selected`,
 * the same variable the decision reads (A3 NEW-7). */
int screen_confirm_test_highlight(void) {
	return selected;
}

/* The message lines exactly as screen_confirm_render2D draws them (the same
 * confirm_lines call), plus the button labels and the declared safe answer.
 * Read-only. Returns the line count. */
int screen_confirm_test_lines(const char* text[3], int y[3],
							  const char** yes_label, const char** no_label,
							  int* safe_answer) {
	const char* t[3] = {NULL, NULL, NULL};
	int ys[3] = {0, 0, 0};
	int n;
	if(confirm_typed) {
		/* The typed lines as drawn at the live frame size: title, subject,
		 * consequence, each already fitted. */
		static char title[64], subject[160], consequence[128];
		struct menu_confirm_layout l;
		confirm_typed_layout(gfx_width(), gfx_height(), &l);
		confirm_typed_lines(&l, title, subject, consequence);
		t[0] = title;
		t[1] = subject;
		t[2] = consequence;
		ys[0] = l.title.y + (l.title.h - l.text_size) / 2;
		ys[1] = confirm_subject_y(&l);
		ys[2] = l.consequence.y;
		n = 3;
	} else {
		n = confirm_lines(t, ys);
	}
	for(int k = 0; k < 3; k++) {
		if(text)
			text[k] = t[k];
		if(y)
			y[k] = ys[k];
	}
	if(yes_label)
		*yes_label = confirm_yes;
	if(no_label)
		*no_label = confirm_no;
	if(safe_answer)
		*safe_answer = (int)confirm_safe_answer;
	return n;
}

/* UI card 01 hooks: whether the typed layout is live, answer k's button as
 * the pointer hit-tests it, the answer under (x, y), and the typed layout +
 * hint row exactly as screen_confirm_render2D computes them. */
bool screen_confirm_test_typed(void) {
	return confirm_typed;
}

struct gutil_button_bounds screen_confirm_test_button(int k) {
	return confirm_button_bounds(gfx_width(), gfx_height(), k);
}

int screen_confirm_test_hit(float x, float y) {
	return confirm_button_at(x, y);
}

bool screen_confirm_test_typed_layout(int width, int height,
									  struct menu_confirm_layout* l,
									  struct gutil_hint_row* row) {
	confirm_typed_layout(width, height, l);
	struct input_player_frame f;
	input_prompt_frame(0, &f);
	return confirm_typed_hint_row(&f, l, row);
}

/* Answer the live dialog exactly as an activation does (the stored callback,
 * fired once). Returns false when no answer is armed. */
bool screen_confirm_test_answer(bool yes) {
	void (*cb)(bool) = confirm_cb;
	if(!cb)
		return false;
	confirm_cb = NULL;
	cb(yes);
	return true;
}
#endif

struct screen screen_confirm = {
	.reset = screen_confirm_reset,
	.update = screen_confirm_update,
	.render2D = screen_confirm_render2D,
	.render3D = NULL,
	.render_world = false,
	/* UI card 10 r2: how screen_pause.c reaches the typed opener (screen.h). */
	.setup_typed = screen_confirm_setup_subject,
	.focus_is_safe = screen_confirm_focus_is_safe, /* LEAVE-CONFIRM */
};
