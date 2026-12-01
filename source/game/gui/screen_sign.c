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

#include "../../graphics/gfx_util.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../graphics/texture_atlas.h"
#include "../../network/server_interface.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/controller_events.h"
#include "../../platform/input_glyph.h"
#include "../../platform/menu_sound.h"
#include "../../platform/time.h"
#include "../game_state.h"
#include "menu_header.h"
#include "screen.h"
#include "hud_survival_row.h"
#include "sign_osk_model.h"
#include "widget_osk.h"
#include "r20_paint.h" /* DESIGN-BUILD 11-22 wave 2: the r20 keys of the full editor */
#include "../../graphics/render_block.h" // direct include (was transitive via blocks.h pre-split)

#include <stdio.h>
#include <string.h>

/* APPROVED SIGN EDITOR -- docs/ui_design/approved/menus.html (menu selector ->
 * Sign entry) and specs/menus.md:
 *
 *   "Sign has four lines, at most 15 characters each. The visible keyboard
 *    modes are ABC, abc, 123 and #+=, covering all 95 printable ASCII
 *    characters. Keep stable key rows and Space/Delete placement, with a
 *    reserved 52 px count area so line controls do not shift near the limit.
 *    Clean or reverted Cancel closes directly. Changed text uses discard
 *    confirmation; Back preserves the edit; Discard restores saved content.
 *    Done saves through the real sign transaction. Show one bounded sign
 *    face, not a tiled plank sheet."
 *
 * The four lines, the Beta 15-character ceiling and the four keyboard pages
 * were already true (widget_osk.h; test_osk_env sweeps every printable ASCII
 * character for reachability). This lane adds the four that were missing:
 *   1. the DISCARD workflow, including the real restore transaction;
 *   2. the reserved character-count area (MENU_SIGN_COUNT_RESERVE_W);
 *   3. one BOUNDED sign face instead of a single plank tile stretched 8x4
 *      across the whole panel;
 *   4. the approved cue map (below), which the screen had none of.
 *
 * SOUND -- specs/sound-events.md, "Sign editing": "Typing cue after an
 * inserted/deleted character; scroll when changing selected line; existing
 * confirmation after successfully saving changed text. Unchanged Done and
 * clean Cancel use Back. A cancelled discard prompt uses Back; opening it uses
 * category. Confirmed discard closes with Back, never the successful-save cue.
 * Full lines and deletion of an empty line are silent." A full line and a
 * delete on an empty line both leave the shadow buffer byte-identical, so the
 * single "did the owned buffer actually change" test below is exactly the
 * approved silence rule -- no separate boundary special-case, which is what
 * would have drifted.
 *
 * SIMULATION UNTOUCHED: every character still goes through the same
 * windowc_new_sign_set_action + SRPC_SIGN_SET pair, in the same order, and
 * Done still closes through SRPC_WINDOW_CLOSE (which server_remote turns into
 * Beta's whole-sign Packet130UpdateSign). Discard is not a local undo: it
 * REPLAYS the opened content through that same authoritative path. */

#define SIGN_FACE_W 128
#define SIGN_FACE_H 64
#define SIGN_COLS SIGN_OSK_COLS
#define SIGN_LINES SIGN_OSK_LINES

/* All mutable state belongs to the supplied session. No active-player swap. */
struct sign_context {
 struct client_session* session;
 struct sign_editor* edit;
 const struct input_player_frame* frame;
 unsigned player;
 int width,height;
 bool primary_input;
 container_send_fn send;
 void* user;
};
static bool sign_pressed(const struct sign_context* c,enum input_button key) {
 return c->primary_input ? input_pressed(key) : c->frame&&c->frame->connected&&c->frame->pressed[key];
}
static bool sign_held(const struct sign_context* c,enum input_button key) {
 return c->primary_input ? input_held(key) : c->frame&&c->frame->connected&&c->frame->down[key];
}
static bool sign_typing(const struct sign_context* c) { return c->primary_input&&input_text_active(); }
static bool sign_poll(const struct sign_context* c,char* ch) { return c->primary_input&&input_text_poll(ch); }
static bool sign_pointer(const struct sign_context* c,float* x,float* y,float* angle) {
 if(c->primary_input)return input_pointer(x,y,angle);
 return input_owner_pointer(c->frame,0,0,c->width,c->height,x,y,angle);
}
void screen_sign_set_windowc(uint8_t container) { gstate.players[0].sign.sign_container=container; }

/* ---- layout ------------------------------------------------------------- */

/* UI card 16 (DESIGN-LOCK "Sign = Astra full, Astra calmer split";
 * bD-astra-sign-hb.png, bF-astra-sign-split-hb.png). The owner's hearts and
 * hotbar stay on screen under the editor (maintainer 2026-11-19), so the whole
 * editor ends above the pane's WHOLE survival block (screen_ingame_hud_layout
 * .hearts: hearts + armour + air, rows 345.. full, pane rows 113.. split) and
 * starts inside the safe area (y >= 24; lead ruling R-UI16a: the safe area
 * beats the picture):
 *   FULL   DESIGN-BUILD 11-22 wave 2 (binding ruling 11-22: the r20 keyboard
 *          wins; bD-astra-sign.png: three tabs, "Tab" hint, plain board,
 *          16-px text). One light card (42,24,556,332): title strip
 *          (54,34,532,30) Edit sign | Line n of 4; the plain board
 *          (56,70,234,76) with four 18-px lines of 16-px text; the count at
 *          (312,76) and Prev line / Next line (312 / 448, 104, 132x36) beside
 *          it; then THE r20 keyboard in the chat composer's own frame
 *          (56,150,528): boxed Letters / Numbers / Symbols tabs, 50x34 keys,
 *          the last row ABC | Space | Backspace | Done | Cancel (rows
 *          297..332). The card ends at row 355, as the r20 keyboard box does
 *          (hearts start at 363; a menu HUD draws no air row). -/+ change the
 *          key set from anywhere ("Tab"); the line changes with Prev line /
 *          Next line, which the D-pad reaches by going Up from the tab row,
 *          or by pointing at a board line.
 *   SPLIT  the calmer view inside the owner's half (maintainer ruling
 *          2026-11-22, option B of lane-2 NOTES 40): the board as before
 *          (four 18-px lines, pane rows 24..95) with the count / controller
 *          notice strip under it (rows 96..111); lines change with -/+ or by
 *          pointing at a board line. No title, no dimmed pane.
 *          Beside the board ONE light kit box (256,24,342,128), pane rows
 *          24..151, holds the keyboard: card 03's COMPACT size, four 26-px
 *          rows 4 px apart = 116 px at (262,30,330), pane rows 30..145,
 *          last row Space | Backspace | Done | Cancel, the key sets ABC /
 *          abc / 123 / #+= in the side column. The pane's hearts and hotbar
 *          are hidden while a split menu is open (maintainer 2026-11-20
 *          late), so the box may use the rows the survival block has in
 *          play (113..); it ends above the hint row (196..223).
 * The hint row is the game's own strip (rows 428..455, pane rows 196..223). */
#define SIGN_SPLIT_TOP 24
#define SIGN_SPLIT_BOX_PAD 6 /* box edge -> keys, all four sides */
#define SIGN_SPLIT_BOX_H 128 /* 6 + four 26-px rows 4 apart (116) + 6 */
struct sign_layout {
	struct menu_composition composition;
	int scale;
	struct menu_rect face;
	struct menu_rect keyboard;
 struct menu_rect box; /* the light box around the keys (full: the card) */
 struct menu_rect count;
 struct gutil_button_bounds line[2]; /* Prev line / Next line (full only) */
	int cell_w, cell_h; /* one character cell on the face */
 int line_pad; /* board top -> first text line */
 bool full;
};
#define SIGN_TARGET_PREV 0
#define SIGN_TARGET_NEXT 1
#define SIGN_TARGET_KEYS 4
#define SIGN_TARGET_LINE 5 /* + board line 0..3 */

static void sign_layout(const struct sign_context* c,struct sign_layout* l,int width,int height){
 menu_composition_begin(&l->composition,MENU_SCREEN_SIGN,0,0,width,height);
 bool full=l->composition.layout==MENU_SCREEN_FULL;int ox=(width-640)/2,oy=(height-(full?480:240))/2;
 l->full=full;l->scale=1;l->cell_w=0;l->cell_h=18;
 if(full){
  menu_composition_window(&l->composition,ox+42,oy+24,556,332);
  struct menu_rect w=l->composition.window;menu_composition_header(&l->composition,w.x+12,w.y+10,w.w-24,30);
  l->face=(struct menu_rect){ox+56,oy+70,234,76};
  l->keyboard=(struct menu_rect){ox+56,oy+150,528,osk_kb_height(OSK_KB_FULL20)};
  l->count=(struct menu_rect){ox+312,oy+70,268,28};
  l->line[0]=(struct gutil_button_bounds){ox+312,oy+104,132,36};
  l->line[1]=(struct gutil_button_bounds){ox+448,oy+104,132,36};
  l->box=l->composition.window;
 } else {
  /* the editor's whole area: the board's left edge to the box's right
   * edge, pane rows 24..151 */
  menu_composition_window(&l->composition,ox+44,oy+SIGN_SPLIT_TOP,554,SIGN_SPLIT_BOX_H);
  /* the strip under the board: the count at its left, a controller notice at
   * its right (compact notices compose into the header, menu_header.h) */
  menu_composition_header(&l->composition,ox+44,oy+SIGN_SPLIT_TOP+72,208,16);
  l->face=(struct menu_rect){ox+44,oy+SIGN_SPLIT_TOP,208,72};
  /* the light box and the 26-px keys inside it, SIGN_SPLIT_BOX_PAD in */
  l->box=(struct menu_rect){ox+256,oy+SIGN_SPLIT_TOP,342,SIGN_SPLIT_BOX_H};
  l->keyboard=(struct menu_rect){l->box.x+SIGN_SPLIT_BOX_PAD,l->box.y+SIGN_SPLIT_BOX_PAD,l->box.w-2*SIGN_SPLIT_BOX_PAD,osk_kb_height(OSK_KB_COMPACT)};
  l->count=(struct menu_rect){ox+44,oy+SIGN_SPLIT_TOP+72,52,16};
  l->line[0]=l->line[1]=(struct gutil_button_bounds){0,0,0,0};
 }
 l->line_pad=(l->face.h-(int)SIGN_LINES*l->cell_h)/2;
 menu_composition_action(&l->composition,l->face.x+8,l->face.y+l->line_pad,l->face.w-16,(int)SIGN_LINES*l->cell_h);
 menu_composition_action(&l->composition,l->keyboard.x,l->keyboard.y,l->keyboard.w,l->keyboard.h);
 for(int k=0;k<2;k++)menu_composition_action(&l->composition,l->line[k].x,l->line[k].y,l->line[k].width,l->line[k].height);
 menu_composition_header_notice(&l->composition,gutil_connection_notice_width(c->player,!c->primary_input,true),full?gutil_font_width("Edit sign",16):l->count.w);
 menu_composition_seal(&l->composition);
}
static struct gutil_button_bounds sign_line_row(const struct sign_layout* l,int line){
 return (struct gutil_button_bounds){l->face.x+8,l->face.y+l->line_pad+line*l->cell_h,l->face.w-16,l->cell_h};
}
/* The editor's hint row, in the game's own strip (screen_ingame_row_band):
 * four shared positions by context -- Type / Tab-or-Line / Done / Cancel --
 * plus the D-pad "Move" legend where the cap allows it (5 full / 4 split).
 * Full screen -/+ always reads "Tab" (r20: they change the key set). In a
 * split pane it reads "Tab" while the highlight is in the key-set selector
 * (there the same buttons change the keys), "Line" everywhere else. Glyphs live only
 * here, and the cells are NOT pointer targets: Done and Cancel are keys of
 * the keyboard's last row (card 03's inline cells). */
static bool sign_hint_row(const struct sign_context* c,const struct sign_layout* l,const struct input_player_frame* owner,struct gutil_hint_row* row){
 bool one=owner->glyphs[IB_GUI_UP]==owner->glyphs[IB_GUI_DOWN]&&owner->glyphs[IB_GUI_UP]==owner->glyphs[IB_GUI_LEFT]&&owner->glyphs[IB_GUI_UP]==owner->glyphs[IB_GUI_RIGHT];
 /* full (r20): -/+ change the key set from anywhere */
 bool tabs=l->full||(c->edit->action_target==SIGN_TARGET_KEYS&&c->edit->osk.row==0);
 const struct gutil_hint_item items[]={
  {{IB_GUI_LEFT,IB_GUI_UP},one?1:2,"Move",0,false},
  {{IB_GUI_CLICK},1,"Type",3,false},{{IB_GUI_PREVIOUS,IB_GUI_PAGE},2,tabs?"Tab":"Line",2,false},
  {{IB_GUI_QUICK_MOVE},1,"Done",1,false},{{IB_INVENTORY},1,"Cancel",0,true}};
 struct menu_rect v=l->composition.view;
 struct gutil_button_bounds band=screen_ingame_row_band(v.w,v.h);band.x+=v.x;band.y+=v.y;
 /* split: the four action positions, no legend (bF-astra-sign-split-hb) */
 return l->full?gutil_hint_row_layout_locked(owner,band,false,GUTIL_HINT_ALIGN_CENTRE,items,5,1u<<0,row)
  :gutil_hint_row_layout_locked(owner,band,true,GUTIL_HINT_ALIGN_CENTRE,items+1,4,0u,row);
}
/* The editor's pointer targets outside the board: Prev line, Next line, and
 * the keyboard's own Done / Cancel cells (drawn == hit; test seam order). */
static void sign_controls(const struct sign_layout* l,struct gutil_button_bounds out[4]){
 out[0]=l->line[0];out[1]=l->line[1];
 out[2]=out[3]=(struct gutil_button_bounds){0,0,0,0};
 struct osk_state inl={.inline_actions=OSK_INLINE_SIGN,.page=OSK_PAGE_UPPER,.kb20=l->full?OSK_SIGN20_ON:0};
 (void)osk_sign_key_bounds_for(&inl,l->keyboard.x,l->keyboard.y,l->keyboard.w,!l->full,4,2,&out[2]);
 (void)osk_sign_key_bounds_for(&inl,l->keyboard.x,l->keyboard.y,l->keyboard.w,!l->full,4,3,&out[3]);
}

/* ---- window <-> shadow -------------------------------------------------- */

static void screen_sign_read_cells(const struct sign_context* c,uint8_t cells[SIGN_OSK_SIZE]) {
	struct inventory* inv
		= windowc_get_latest(c->session->windows[c->edit->sign_container]);
	for(size_t slot = 0; slot < SIGN_OSK_SIZE; slot++) {
		struct item_data chr;
		cells[slot] = inventory_get_slot(inv, slot, &chr) ? chr.count : ' ';
	}
}

static void screen_sign_sync_shadow(const struct sign_context* c) {
	struct window_container* wc = c->session->windows[c->edit->sign_container];
	uint8_t cells[SIGN_OSK_SIZE];
	screen_sign_read_cells(c,cells);

	size_t len = sign_osk_shadow_from_cells(cells, c->edit->osk_line, c->edit->shadow_line);

	// [maintainer ruling 2026-08-17]: the OSK's typing gate is Beta's OWN
	// 15-char ceiling, not the grid's 16-column width -- SIGN_COLS still
	// sizes the physical cell grid everywhere else in this file. Passing
	// SIGN_COLS here (both 16) was the bug: it let osk_feed_char's Beta
	// max-rule [740c583 GuiTextField.textboxKeyTyped: `length < max || max
	// == 0`] accept a 16th character GuiEditSign itself would refuse.
	int page=c->edit->osk.page,kb20=c->edit->osk.kb20;osk_sign_reset(&c->edit->osk,c->edit->shadow_line,sizeof c->edit->shadow_line,SIGN_BETA_MAX_CHARS);
 if(page>=0&&page<OSK_PAGES)c->edit->osk.page=page;
 /* the r20 full keyboard and the case its Letters tab remembers (set by
  * sign_kb_mode from the layout; a line change must not forget it) */
 c->edit->osk.kb20=kb20;
 /* UI card 16: Done | Cancel are keys of the last row (card 03's inline cells;
  * every reset clears the flag, so it is set again here). */
 c->edit->osk.inline_actions=OSK_INLINE_SIGN;
	c->edit->selected_slot = c->edit->osk_line * SIGN_COLS
		+ (len < SIGN_COLS ? len : SIGN_COLS - 1);
	c->edit->observed_rejection_serial = wc->rejection_serial;
}

static void screen_sign_select_line(const struct sign_context* c,size_t line) {
	c->edit->osk_line = line & (SIGN_LINES - 1);
	screen_sign_sync_shadow(c);
}


/* Send ONE authoritative character write. Shared by ordinary typing and by
 * Discard's restore, so there is exactly one sign-transaction path. */
static bool screen_sign_send_cell(const struct sign_context* c,size_t slot, uint8_t ch) {
	struct window_container* wc = c->session->windows[c->edit->sign_container];
	struct inventory* backing = windowc_get_latest(wc);
	uint16_t action_id;
	if(!windowc_new_sign_set_action(wc, &action_id, slot, (char)ch))
		return false;
	struct server_rpc rpc = {
		.type = SRPC_SIGN_SET,
		.payload.sign_set.window = c->edit->sign_container,
		.payload.sign_set.slot = slot,
		.payload.sign_set.ch = (char)ch,
		.payload.sign_set.action_id = action_id,
		/* server_local ignores these; server_remote needs them to
		 * compose Beta's whole-sign Packet130UpdateSign on close. */
		.payload.sign_set.x = backing ? backing->x : 0,
		.payload.sign_set.y = backing ? backing->y : 0,
		.payload.sign_set.z = backing ? backing->z : 0,
	};
	if(!c->send(c->user,&rpc)) {
		windowc_cancel_unsent(wc, action_id);
		return false;
	}
	windowc_get_latest(wc)->revision.sent = true;
	return true;
}

static bool screen_sign_apply_shadow(const struct sign_context* c) {
	size_t len = strlen(c->edit->shadow_line);
	uint8_t cells[SIGN_OSK_SIZE];
	struct sign_osk_edit edits[SIGN_OSK_COLS];
	screen_sign_read_cells(c,cells);
	size_t edit_count
		= sign_osk_diff_cells(cells, c->edit->osk_line, c->edit->shadow_line, edits);

	for(size_t k = 0; k < edit_count; k++) {
		if(!screen_sign_send_cell(c,edits[k].slot, (uint8_t)edits[k].ch)) {
			screen_sign_sync_shadow(c);
			return false;
		}
	}

	c->edit->selected_slot = c->edit->osk_line * SIGN_COLS
		+ (len < SIGN_COLS ? len : SIGN_COLS - 1);
	return true;
}

/* ---- discard workflow --------------------------------------------------- */

/* "Clean or reverted Cancel closes directly": both are the same test -- the
 * live content equals the content this editor opened with. A player who typed
 * a character and deleted it again is REVERTED, not changed, so no prompt. */
static bool screen_sign_changed(const struct sign_context* c) {
	uint8_t cells[SIGN_OSK_SIZE];
	screen_sign_read_cells(c,cells);
	return memcmp(cells, c->edit->opened_cells, sizeof(cells)) != 0;
}

/* "Discard restores saved content" -- through the real transaction, not a
 * local revert of the predicted window. */
static bool screen_sign_restore_saved(const struct sign_context* c){
 uint8_t cells[SIGN_OSK_SIZE];screen_sign_read_cells(c,cells);
 for(size_t slot=0;slot<SIGN_OSK_SIZE;slot++)if(cells[slot]!=c->edit->opened_cells[slot])
  if(!screen_sign_send_cell(c,slot,c->edit->opened_cells[slot]))return false;
 return true;
}

/* WALKER-REAL r2: the menus_dwell walker's read-only evidence (screen.h). */
static unsigned s_sign_saves;
static uint32_t s_sign_saved_sig;
/* WALKER-SIGN-B: the view player 1's editor was last updated in (0 x 0 until
 * its first update), for screen_sign_walk_view. */
static int s_sign_view_w,s_sign_view_h;
static uint32_t sign_cells_signature(const uint8_t cells[SIGN_OSK_SIZE]){
 uint32_t h=2166136261u;
 for(size_t k=0;k<SIGN_OSK_SIZE;k++)h=(h^cells[k])*16777619u;
 return h?h:1u;
}
static void sign_begin_exit(const struct sign_context* c,enum sign_exit_kind kind,enum menu_sound_event cue){
 c->edit->pending_exit=kind;c->edit->exit_cue=cue;c->edit->exit_rejection=c->session->windows[c->edit->sign_container]->rejection_serial;
}
static bool sign_exit_tick(const struct sign_context* c){
 if(c->edit->pending_exit==SIGN_EXIT_NONE)return false;
 char ignored;while(sign_poll(c,&ignored)){}
 struct window_container* wc=c->session->windows[c->edit->sign_container];
 if(wc->rejection_serial!=c->edit->exit_rejection){c->edit->pending_exit=SIGN_EXIT_NONE;screen_sign_sync_shadow(c);return true;}
 if(windowc_actions_pending(wc))return true;
 if(c->edit->pending_exit==SIGN_EXIT_DISCARD&&screen_sign_changed(c)){
  if(!screen_sign_restore_saved(c))return true; /* unsent remainder retries after outstanding ACKs */
  return true; /* restore ACKs precede close */
 }
 struct server_rpc close={.type=SRPC_WINDOW_CLOSE,.payload.window_close.window=c->edit->sign_container};
 if(!c->send(c->user,&close))return true;
 /* CONTAINER-REOPEN: the sent close ends this owner's visible sign window */
 client_session_window_close_sent(c->session,c->edit->sign_container,wc);
 /* WALKER-REAL r2 (screen.h screen_sign_saves): every write is accepted (no
  * action pending, no rejection since the exit began) and the close is sent.
  * A Done on changed text is a save; player 1's editor only. */
 if(c->edit->pending_exit==SIGN_EXIT_DONE&&c->edit==&gstate.players[0].sign&&screen_sign_changed(c)){
  uint8_t saved[SIGN_OSK_SIZE];screen_sign_read_cells(c,saved);
  s_sign_saves++;s_sign_saved_sig=sign_cells_signature(saved);
 }
 c->edit->pending_exit=SIGN_EXIT_NONE;c->edit->discard_prompt=false;
 audio_menu_event(c->edit->exit_cue,time_get());c->edit->closed=true;return true;
}

/* Cancel: clean/reverted closes directly with Back; changed opens the prompt
 * with the category cue. */
static void screen_sign_cancel(const struct sign_context* c) {
	if(!screen_sign_changed(c)) {
		sign_begin_exit(c,SIGN_EXIT_CANCEL,MENU_SOUND_BACK);
		return;
	}
	c->edit->discard_prompt = true;
	c->edit->discard_selected = 0; /* Back: the safe answer */
	c->edit->discard_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	c->edit->action_target = SIGN_TARGET_KEYS;
	c->edit->action_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	/* a fresh dialog: the pointer has to settle on an answer again */
	c->edit->discard_settle = (struct gutil_settle) {0};
	audio_menu_event(MENU_SOUND_SECTION, time_get());
}

/* Done: "existing confirmation after successfully saving changed text.
 * Unchanged Done ... use Back." */
static void screen_sign_done(const struct sign_context* c){
 sign_begin_exit(c,SIGN_EXIT_DONE,screen_sign_changed(c)?MENU_SOUND_SELECT:MENU_SOUND_BACK);
}

static void screen_sign_reset_context(const struct sign_context* c,struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;


	if(c->session->local_player)
		c->session->local_player->data.local_player.capture_input = false;

	c->edit->closed=false;
 if(c->edit==&gstate.players[0].sign)s_sign_view_w=s_sign_view_h=0;
 c->edit->window_identity=c->session->windows[c->edit->sign_container];
 c->edit->local_generation=c->session->local_generation;

	c->edit->pointer_available = false;
	c->edit->discard_prompt = false;
	c->edit->discard_selected = 0;
	c->edit->discard_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	c->edit->action_target = SIGN_TARGET_KEYS;
	c->edit->action_origin = GUTIL_MENU_ORIGIN_DEFAULT;
	c->edit->settle = c->edit->discard_settle = (struct gutil_settle) {0};

	c->edit->osk_line=0;c->edit->pending_exit=SIGN_EXIT_NONE;c->edit->osk.page=OSK_PAGE_UPPER;c->edit->osk.kb20=0;c->edit->sign_focus=(struct gutil_menu_focus){.initialized=true};
	screen_sign_sync_shadow(c);
	screen_sign_read_cells(c,c->edit->opened_cells);
}

/* The keep / discard prompt, above the owner's survival block and inside the
 * safe area in both layouts: full rows 170..309, split pane rows 24..111
 * (title strip 30..53, the detail line 56..69, 34-px buttons 72..105). */
static struct menu_rect sign_discard_panel(int width,int height){
 if(height>=480)return (struct menu_rect){width/2-230,height/2-70,460,140};
 return (struct menu_rect){width/2-230,(height-240)/2+SIGN_SPLIT_TOP,460,88};
}
static struct gutil_button_bounds sign_discard_button(int width,int height,int index){
 struct menu_rect p=sign_discard_panel(width,height);bool full=height>=480;
 return (struct gutil_button_bounds){p.x+84+index*152,p.y+p.h-(full?60:40),140,full?40:34};
}
/* Back: the edit is kept and the editor is on screen again. A return from a
 * sub-page is a fresh page for the pointer rule: the editor's own targets AND
 * the keyboard forget where the pointer rested before the prompt, so a
 * pointer still on a key (or on Cancel) has to settle again before A acts. */
static void sign_prompt_keep(const struct sign_context* c){
 c->edit->discard_prompt=false;
 c->edit->settle=(struct gutil_settle){0};
 c->edit->osk.rest=(struct osk_pointer_rest){false,-1};
 audio_menu_event(MENU_SOUND_BACK,time_get());
}
/* UI card 16: the prompt follows THE SETTLED-POINTER RULE (menu_focus.h,
 * gutil_settled_activate). Back (0) is the declared safe answer, Discard (1)
 * throws the edit away: with the pointer on screen only the answer it rested
 * on acts; the frame the pointer is lost ignores A and the D-pad and puts the
 * highlight back on Back; with the pointer off screen a D-pad move and A in
 * one frame never discard. */
static void screen_sign_update_discard(const struct sign_context* c){
 bool back=false,confirm=false,tab=false,queued=false,typing=sign_typing(c);
 char ch;while(sign_poll(c,&ch)){queued=true;back|=ch==27;confirm|=ch==13||ch==10;tab|=ch==9;}
 c->edit->pointer_available=sign_pointer(c,&c->edit->pointer_x,&c->edit->pointer_y,&c->edit->pointer_angle);
 bool lost=gutil_settle_lost(&c->edit->discard_settle,c->edit->pointer_available);
 bool prev=!typing&&!lost&&(sign_pressed(c,IB_GUI_UP)||sign_pressed(c,IB_GUI_LEFT)),next=!typing&&!lost&&(sign_pressed(c,IB_GUI_DOWN)||sign_pressed(c,IB_GUI_RIGHT));
 int before=c->edit->discard_selected;if(tab)c->edit->discard_selected^=1;if(prev)c->edit->discard_selected=0;if(next)c->edit->discard_selected=1;
 bool navigating=prev||next||tab;
 bool pointer=gutil_menu_pointer_focus(&c->edit->sign_focus,c->edit->pointer_available,c->edit->pointer_x,c->edit->pointer_y,navigating);
 int target=-1;if(c->edit->pointer_available)for(int k=0;k<2;k++){struct gutil_button_bounds q=sign_discard_button(c->width,c->height,k);if(gutil_button_hit(&q,c->edit->pointer_x,c->edit->pointer_y)){target=k;if(pointer)c->edit->discard_selected=k;break;}}
 if(!typing)back|=sign_pressed(c,IB_INVENTORY)||sign_pressed(c,IB_HOME);
 if(back){sign_prompt_keep(c);return;}
 bool click=!queued&&sign_pressed(c,IB_GUI_CLICK)
  &&(c->edit->pointer_available||!typing);
 int answer=gutil_settled_activate(&c->edit->discard_settle,c->edit->pointer_available,target,
  &c->edit->discard_selected,click,sign_held(c,IB_GUI_CLICK),0,1u<<1);
 if(before!=c->edit->discard_selected)audio_menu_event(MENU_SOUND_FOCUS,time_get());
 /* the PC keyboard's Enter answers the highlighted button, as before */
 if(answer<0&&confirm&&!lost)answer=c->edit->discard_selected;
 if(answer<0)return;
 if(answer==0){sign_prompt_keep(c);return;}
 sign_begin_exit(c,SIGN_EXIT_DISCARD,MENU_SOUND_BACK);
}

static void screen_sign_update_context(const struct sign_context* c,struct screen* s,float dt){
 (void)s;(void)dt;struct window_container* wc=c->session->windows[c->edit->sign_container];
 if(c->edit==&gstate.players[0].sign){s_sign_view_w=c->width;s_sign_view_h=c->height;}
 if(c->edit->observed_rejection_serial!=wc->rejection_serial)screen_sign_sync_shadow(c);
 if(sign_exit_tick(c))return;
 if(c->edit->discard_prompt){screen_sign_update_discard(c);return;}
 struct sign_layout l;sign_layout(c,&l,c->width,c->height);
 bool compact=!l.full,typing=sign_typing(c);
 osk_sign20_set(&c->edit->osk,l.full); /* r20 keys full screen, card 03's in a pane */
 bool nav=!typing&&(sign_pressed(c,IB_GUI_LEFT)||sign_pressed(c,IB_GUI_RIGHT)||sign_pressed(c,IB_GUI_UP)||sign_pressed(c,IB_GUI_DOWN)||sign_pressed(c,IB_GUI_PREVIOUS)||sign_pressed(c,IB_GUI_PAGE));
 c->edit->pointer_available=sign_pointer(c,&c->edit->pointer_x,&c->edit->pointer_y,&c->edit->pointer_angle);
 bool pointer=gutil_menu_pointer_focus(&c->edit->sign_focus,c->edit->pointer_available,c->edit->pointer_x,c->edit->pointer_y,nav);
 /* The ONE highlight: the D-pad's is always a key; Prev / Next line and the
  * board lines are pointer targets, so with the pointer off screen (and on a
  * direction press) the highlight is the keyboard's. */
 /* r20 full: Prev line / Next line are also the D-pad's, one row above the
  * key-set tabs (-/+ are the key sets there, so the pad needs another way to
  * the line). While the highlight is on one of them with the pointer off
  * screen, the D-pad moves between the two (Left / Right, never onto a greyed
  * one) or back down to the tabs, A presses it, and the keyboard keeps its
  * place and types nothing. */
 bool line_focus=l.full&&!c->edit->pointer_available&&!typing
  &&(c->edit->action_target==SIGN_TARGET_PREV||c->edit->action_target==SIGN_TARGET_NEXT);
 bool can_prev=c->edit->osk_line>0,can_next=c->edit->osk_line+1<SIGN_LINES;
 int keep_row=c->edit->osk.row,keep_col=c->edit->osk.col;
 if(line_focus){
  if(sign_pressed(c,IB_GUI_DOWN))c->edit->action_target=SIGN_TARGET_KEYS;
  else if(sign_pressed(c,IB_GUI_LEFT)&&can_prev)c->edit->action_target=SIGN_TARGET_PREV;
  else if(sign_pressed(c,IB_GUI_RIGHT)&&can_next)c->edit->action_target=SIGN_TARGET_NEXT;
 } else if(l.full&&!c->edit->pointer_available&&!typing&&c->edit->action_target==SIGN_TARGET_KEYS
   &&c->edit->osk.row==0&&sign_pressed(c,IB_GUI_UP)&&!sign_pressed(c,IB_GUI_DOWN)){
  /* Up from the tab row: the line button above (Prev over Letters, Next
   * over the others), or the one that can act */
  bool want_prev=c->edit->osk.col==0;
  c->edit->action_target=(want_prev?can_prev:!can_next)?SIGN_TARGET_PREV:SIGN_TARGET_NEXT;
  line_focus=true;
 } else if(nav||!c->edit->pointer_available)c->edit->action_target=SIGN_TARGET_KEYS;
 bool backspace=sign_pressed(c,IB_GUI_CLICK_ALT);
 bool click=sign_pressed(c,IB_GUI_CLICK)&&!backspace,done=false,cancel=false;size_t line_before=c->edit->osk_line;
 bool prev=!typing&&sign_pressed(c,IB_GUI_PREVIOUS),next=!typing&&sign_pressed(c,IB_GUI_PAGE);
 if(!typing){done=sign_pressed(c,IB_GUI_QUICK_MOVE);cancel=sign_pressed(c,IB_INVENTORY)||sign_pressed(c,IB_HOME);}
 int hovered=GUTIL_SETTLE_NONE;
 if(c->edit->pointer_available){
  for(int k=0;k<2;k++)if(gutil_button_hit(&l.line[k],c->edit->pointer_x,c->edit->pointer_y)){hovered=k;break;}
  if(hovered<0)for(int line=0;line<(int)SIGN_LINES;line++){struct gutil_button_bounds row=sign_line_row(&l,line);if(gutil_button_hit(&row,c->edit->pointer_x,c->edit->pointer_y)){hovered=SIGN_TARGET_LINE+line;break;}}
  if(hovered<0){struct gutil_button_bounds keys={l.keyboard.x,l.keyboard.y,l.keyboard.w,l.keyboard.h};if(gutil_button_hit(&keys,c->edit->pointer_x,c->edit->pointer_y))hovered=SIGN_TARGET_KEYS;}
 }
 /* The highlight follows the pointer only while the pointer owns it. */
 if(pointer&&hovered>=0)c->edit->action_target=hovered;
 /* UI card 16 (R-UI03b note 4): the editor's own targets follow THE
  * SETTLED-POINTER RULE (gutil_settled_activate, menu_focus.h) -- A acts only
  * on the target the pointer already rested on (never on arrival, never over
  * blank, never the D-pad's key). The keyboard target (4) is the widget's:
  * its keys, Done and Cancel included, follow the same rule inside
  * osk_sign_update_ruled, so a 4 from here is not an action. */
 int act=gutil_settled_activate(&c->edit->settle,c->edit->pointer_available,hovered,
  &c->edit->action_target,click,sign_held(c,IB_GUI_CLICK),SIGN_TARGET_KEYS,0u);
 bool pprev=act==SIGN_TARGET_PREV,pnext=act==SIGN_TARGET_NEXT;
 int pline=act>=SIGN_TARGET_LINE?act-SIGN_TARGET_LINE:-1;
 char before[SIGN_COLS+1];memcpy(before,c->edit->shadow_line,sizeof before);int page_before=c->edit->osk.page;bool queued=false;
 /* -/+ (Classic / GameCube L / R): inside the key-set selector they change
  * the key set, one per press (card 03's osk_sign_route_keyset); everywhere
  * else they stay the sign's line group. */
 if(l.full){
  /* r20: -/+ are the key sets from anywhere ("Tab"), never the line */
  if(prev)(void)osk_sign_keyset_step(&c->edit->osk,-1);
  if(next)(void)osk_sign_keyset_step(&c->edit->osk,1);
  if(line_focus){keep_row=c->edit->osk.row;keep_col=c->edit->osk.col;}
  prev=next=false;
 }
 if(prev&&c->edit->action_target==SIGN_TARGET_KEYS&&osk_sign_route_keyset(&c->edit->osk,-1))prev=false;
 if(next&&c->edit->action_target==SIGN_TARGET_KEYS&&osk_sign_route_keyset(&c->edit->osk,1))next=false;
 /* UI card 03 r2 (Sol R-UI03a P1-1): the keyboard gets the pointer's VALIDITY
  * as well as its ownership, so THE POINTER RULE (widget_osk.h) holds: with the
  * pointer on screen A types only the key it rested on, never the D-pad focus. */
 enum osk_event ev=osk_sign_update_ruled(&c->edit->osk,l.keyboard.x,l.keyboard.y,l.keyboard.w,compact,c->edit->pointer_available,pointer,c->edit->pointer_x,c->edit->pointer_y,!done&&!cancel&&!line_focus,&queued,c->primary_input?NULL:c->frame,c->primary_input);
 if(line_focus){
  /* the keyboard keeps its place under a line button; B still deletes */
  c->edit->osk.row=keep_row;c->edit->osk.col=keep_col;
  if(backspace&&!queued&&!done&&!cancel){enum osk_event e=osk_feed_char(&c->edit->osk,'\b');if(e)ev=e;}
 }
 /* Commit this line before rebinding the shadow to a different line. */
 if(strcmp(before,c->edit->shadow_line)!=0){if(screen_sign_apply_shadow(c))audio_menu_event(MENU_SOUND_TYPE,time_get());}
 else if(c->edit->osk.page!=page_before)audio_menu_event(MENU_SOUND_SECTION,time_get());
 if(!queued){prev|=pprev;next|=pnext;if(pline>=0&&(size_t)pline!=c->edit->osk_line)screen_sign_select_line(c,(size_t)pline);}
 if(prev&&c->edit->osk_line>0)screen_sign_select_line(c,c->edit->osk_line-1);
 if(next&&c->edit->osk_line+1<SIGN_LINES)screen_sign_select_line(c,c->edit->osk_line+1);
 /* a line change rebinds the keyboard to the new line (first key); under a
  * line button it keeps its place on the tab row, one Down away */
 if(line_focus){c->edit->osk.row=keep_row;c->edit->osk.col=keep_col;}
 /* a line button that greyed under the D-pad's highlight hands it to the other */
 if(line_focus&&c->edit->action_target==SIGN_TARGET_PREV&&c->edit->osk_line==0)c->edit->action_target=SIGN_TARGET_NEXT;
 if(line_focus&&c->edit->action_target==SIGN_TARGET_NEXT&&c->edit->osk_line+1>=SIGN_LINES)c->edit->action_target=SIGN_TARGET_PREV;
 if(ev==OSK_EV_NEXT&&c->edit->osk_line+1<SIGN_LINES)screen_sign_select_line(c,c->edit->osk_line+1);
 if(c->edit->osk_line!=line_before)audio_menu_event(MENU_SOUND_FOCUS,time_get());
 if(cancel||ev==OSK_EV_CANCEL){screen_sign_cancel(c);return;}
 if(done||ev==OSK_EV_DONE){screen_sign_done(c);return;}
}

/* ---- rendering ---------------------------------------------------------- */

static void sign_rect(int x, int y, int w, int h, uint8_t r, uint8_t g,
					  uint8_t b, uint8_t a) {
	gfx_texture(false);
	gutil_texquad_col(x, y, 0, 0, 0, 0, w, h, r, g, b, a);
	gfx_texture(true);
}

/* The approved flat board uses the pack's median plank color. Coordinates
 * map the same 48x24 pixel artwork into the full or compact face. */
static void sign_board_rect(const struct menu_rect* face,int x,int y,int w,int h,unsigned percent) {
 unsigned rgb[3];for(int k=0;k<3;k++){rgb[k]=(texture_sign_color[k]*percent+50)/100;if(rgb[k]>255)rgb[k]=255;}
 int left=x*face->w/48,top=y*face->h/24;
 sign_rect(face->x+left,face->y+top,(x+w)*face->w/48-left,(y+h)*face->h/24-top,rgb[0],rgb[1],rgb[2],255);
}
static void sign_draw_face(const struct menu_rect* face) {
 sign_board_rect(face,0,0,48,24,100);
 sign_board_rect(face,0,23,48,1,65);sign_board_rect(face,47,1,1,22,65);
 sign_board_rect(face,0,0,48,1,112);sign_board_rect(face,0,1,1,22,112);
 static const int grain[6][3]={{3,4,14},{29,4,13},{13,9,29},{2,14,18},{27,17,17},{9,21,20}};
 for(int k=0;k<6;k++)sign_board_rect(face,grain[k][0],grain[k][1],grain[k][2],1,92);
}

static void sign_draw_discard_prompt(const struct sign_context* c,int width,int height);

/* The r20 keyboard of the full editor, drawn from the widget's own rects
 * (drawn == hit): boxed tabs with the open one lit, key caps with the ONE
 * highlight as the hover row, the case key dark off Letters. */
static void sign_draw_keys20(const struct osk_state* o,const struct menu_rect* kb){
 int tab=osk_sign20_tab(o);
 for(int row=0;row<5;row++)for(int col=0;col<osk_sign_row_count_for(o,row);col++){
  struct gutil_button_bounds q;char one[2]={0};
  if(!osk_sign_key_bounds_for(o,kb->x,kb->y,kb->w,false,row,col,&q))continue;
  const char* label=osk_sign_key_label_for(o,row,col,one);
  bool enabled=osk_sign_key_enabled_for(o,row,col),hot=enabled&&o->row==row&&o->col==col;
  if(row==0)r20_boxtab(&q,label,col==tab,hot);
  else r20_keycap(&q,label,16,enabled,hot,0);
 }
}

void screen_menu_panel_draw(const struct menu_rect* q){
 gfx_bind_texture(&texture_gui_crafting);
 for(int y=6;y<q->h-6;y+=32)for(int x=6;x<q->w-6;x+=32){int w=q->w-6-x<32?q->w-6-x:32,h=q->h-6-y<32?q->h-6-y:32;gutil_texquad(q->x+x,q->y+y,150,62,(w+1)/2,(h+1)/2,w,h);}
 gutil_texquad(q->x,q->y,0,0,3,3,6,6);gutil_texquad(q->x+6,q->y,3,0,170,3,q->w-12,6);
 gutil_texquad(q->x+q->w-6,q->y,173,0,3,3,6,6);gutil_texquad(q->x,q->y+6,0,3,3,160,6,q->h-12);
 gutil_texquad(q->x+q->w-6,q->y+6,173,3,3,160,6,q->h-12);gutil_texquad(q->x,q->y+q->h-6,0,163,3,3,6,6);
 gutil_texquad(q->x+6,q->y+q->h-6,3,163,170,3,q->w-12,6);gutil_texquad(q->x+q->w-6,q->y+q->h-6,173,163,3,3,6,6);
}
static void sign_draw_discard_prompt(const struct sign_context* c,int width,int height){
 sign_rect(0,0,width,height,0,0,0,153);
 struct menu_rect p=sign_discard_panel(width,height);bool full=height>=480;
 struct gutil_button_bounds card={p.x,p.y,p.w,p.h},strip={p.x+12,p.y+(full?8:6),p.w-24,24};
 gutil_light_card(&card);gutil_title_strip(&strip,"Discard sign changes?");
 const char* detail="Unsaved text will be lost.";
 gutil_text_rgb((width-gutil_font_width(detail,14))/2,p.y+(full?46:32),detail,14,false,GUTIL_INK_RGB);
 struct input_player_frame owner;owner=*c->frame;
 for(int k=0;k<2;k++){struct gutil_button_bounds q=sign_discard_button(width,height,k);
  gutil_menu_row_draw(&q,k?"Discard":"Back",true,c->edit->discard_selected==k);
 }
 /* No glyph inside the buttons: the game's hint strip names the buttons. */
 bool one=owner.glyphs[IB_GUI_UP]==owner.glyphs[IB_GUI_DOWN]&&owner.glyphs[IB_GUI_UP]==owner.glyphs[IB_GUI_LEFT]&&owner.glyphs[IB_GUI_UP]==owner.glyphs[IB_GUI_RIGHT];
 const struct gutil_hint_item items[]={
  {{IB_GUI_LEFT,IB_GUI_UP},one?1:2,"Move",0,false},{{IB_GUI_CLICK},1,"Select",1,false},{{IB_INVENTORY},1,"Back",0,true}};
 struct gutil_hint_row row;struct gutil_button_bounds band=screen_ingame_row_band(width,height);
 if(gutil_hint_row_layout_locked(&owner,band,!full,GUTIL_HINT_ALIGN_CENTRE,items,3,1u<<0,&row))
  gutil_hint_row_draw(&row);
}

/* UI card 16: the owner's hearts and hotbar at their gameplay places, drawn
 * ONCE per editor frame -- under the editor and under the discard prompt
 * alike. Display only: no menu highlight ever lands on it and the held-slot
 * frame is hidden while the editor is open (focus -1, hud_survival_row.h). */
static void sign_draw_hud(const struct sign_context* c,int width,int height){
 /* A controller-lost card over this editor dims the pane and draws the
  * owner's HUD itself, after the dim (screen.c for player 1,
  * local_menu_host.c for a split owner): never two HUD draws in one frame. */
 if(c->primary_input?screen_controller_recovery_state()->phase!=CONTROLLER_RECOVERY_NONE
  :c->session->menu_host.recovery.phase!=CONTROLLER_RECOVERY_NONE)return;
 struct hud_menu_hotbar bar={.focus=-1,.hide_item=-1};
 hud_menu_draw_hotbar(c->session,width,height,&bar);
}

static const char* const sign_count_words[SIGN_BETA_MAX_CHARS+1]={"0 / 15","1 / 15","2 / 15","3 / 15","4 / 15","5 / 15","6 / 15","7 / 15","8 / 15","9 / 15","10 / 15","11 / 15","12 / 15","13 / 15","14 / 15","15 / 15"};
static void screen_sign_render2D_context(const struct sign_context* c,struct screen* s,int width,int height){
 (void)s;
 struct sign_layout l;sign_layout(c,&l,width,height);bool compact=!l.full;
 struct input_player_frame owner;owner=*c->frame;
 size_t len=strlen(c->edit->shadow_line);
 if(l.full){
  struct gutil_button_bounds card={l.composition.window.x,l.composition.window.y,l.composition.window.w,l.composition.window.h};
  struct gutil_button_bounds strip={l.composition.header.x,l.composition.header.y,l.composition.header.w,l.composition.header.h};
  /* fixed words, no per-frame formatting */
  static const char* const line_words[SIGN_LINES]={"Line 1 of 4","Line 2 of 4","Line 3 of 4","Line 4 of 4"};
  gutil_light_card(&card);
  r20_strip(&strip,"Edit sign",line_words[c->edit->osk_line&(SIGN_LINES-1)],R20_PALE,R20_PALE,R20_PALE);
  r20_text_ink(l.count.x,l.count.y+6,sign_count_words[len<=SIGN_BETA_MAX_CHARS?len:SIGN_BETA_MAX_CHARS],16);
  r20_text_ink(l.count.x+gutil_font_width("15 / 15 ",16),l.count.y+6,"characters",16);
  /* Prev line / Next line: pointer targets (the D-pad's highlight is always a
   * key; -/+ change the line), greyed at the first / last line. */
  gutil_menu_row_draw(&l.line[0],"Prev line",c->edit->osk_line>0,!c->edit->discard_prompt&&c->edit->action_target==SIGN_TARGET_PREV);
  gutil_menu_row_draw(&l.line[1],"Next line",c->edit->osk_line+1<SIGN_LINES,!c->edit->discard_prompt&&c->edit->action_target==SIGN_TARGET_NEXT);
 } else {
  /* calmer split (option B): ONE light kit box under the keys only; the
   * pane stays live around it and the board stands beside it as before */
  struct gutil_button_bounds box={l.box.x,l.box.y,l.box.w,l.box.h};
  gutil_light_card(&box);
  if(len>=12)gutil_text(l.count.x,l.count.y+2,sign_count_words[len<=SIGN_BETA_MAX_CHARS?len:SIGN_BETA_MAX_CHARS],12,true);
 }
 sign_draw_face(&l.face);uint8_t cells[SIGN_OSK_SIZE];screen_sign_read_cells(c,cells);
 for(size_t line=0;line<SIGN_LINES;line++){struct gutil_button_bounds row=sign_line_row(&l,(int)line);
  /* full (bD-astra-sign.png): a plain board, 16-px text, the "_" cursor
   * alone marks the edited line; a pane keeps its light band and 14 px */
  int fs=l.full?16:14;
  if(!l.full&&line==c->edit->osk_line)sign_rect(row.x,row.y,row.width,row.height,255,255,255,85);
  char shown[SIGN_COLS+2];size_t n=sign_osk_shadow_from_cells(cells,line,shown);
  int tw=gutil_font_width(shown,fs);
  /* the selected line carries the caret, drawn after the text so the text
   * does not shift when the line changes */
  int ty=row.y+(l.cell_h-fs)/2;
  gutil_text_rgb(l.face.x+(l.face.w-tw)/2,ty,shown,fs,false,32,27,20);
  if(line==c->edit->osk_line&&n<SIGN_BETA_MAX_CHARS)gutil_text_rgb(l.face.x+(l.face.w-tw)/2+tw,ty,"_",fs,false,32,27,20);
  if(!c->edit->discard_prompt&&c->edit->action_target==SIGN_TARGET_LINE+(int)line&&line!=c->edit->osk_line)gutil_menu_focus_border(&row);
 }
 /* ONE highlight: while it is on Prev / Next line or a board line the
  * keyboard shows no focused key. */
 struct osk_state keys=c->edit->osk;
 osk_sign20_set(&keys,l.full); /* a frame drawn before the first update */
 if(c->edit->action_target!=SIGN_TARGET_KEYS||c->edit->discard_prompt)keys.row=keys.col=-1;
 if(l.full)sign_draw_keys20(&keys,&l.keyboard);
 else osk_sign_render(&keys,l.keyboard.x,l.keyboard.y,l.keyboard.w,compact);
 if(c->primary_input)screen_notice_compose(l.composition.notice.x,l.composition.notice.y,l.composition.notice.w,l.composition.notice.h,l.composition.notice_in_header);
 else gutil_connection_notices_in_header(c->player,true,l.composition.notice.x,l.composition.notice.y,l.composition.notice.w,l.composition.notice.h);
 if(c->edit->discard_prompt)sign_draw_discard_prompt(c,width,height);
 else {struct gutil_hint_row row;if(sign_hint_row(c,&l,&owner,&row))gutil_hint_row_draw(&row);}
 sign_draw_hud(c,width,height);
 if(c->edit->pointer_available){gfx_bind_texture(&texture_pointer);gutil_texquad_rt_any(c->edit->pointer_x,c->edit->pointer_y,glm_rad(c->edit->pointer_angle),0,0,256,256,48,48);}
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
bool screen_sign_test_discard_open(void) {
	return gstate.players[0].sign.discard_prompt;
}
void screen_sign_test_layout(int width, int height, struct menu_composition* out,
							 struct menu_rect* face, struct menu_rect* keyboard) {
	struct sign_layout layout;
	struct sign_context context={.session=&gstate.players[0],.edit=&gstate.players[0].sign,.primary_input=true};
	sign_layout(&context,&layout, width, height);
	if(out)
		*out = layout.composition;
	if(face)
		*face = layout.face;
	if(keyboard)
		*keyboard = layout.keyboard;
}
/* The four pointer targets (Prev line, Next line, Done, Cancel) of `player`'s
 * owned editor in a width x height view -- Done / Cancel are the keyboard's
 * inline cells (UI card 16); Prev / Next line are empty in the split view. */
void screen_sign_test_controls(unsigned player, const struct input_player_frame* frame,
							   int width, int height, struct gutil_button_bounds out[4]) {
	struct sign_layout layout;
	struct sign_context context={.player=player,.frame=frame,.width=width,.height=height};
	sign_layout(&context,&layout,width,height);
	sign_controls(&layout,out);
}
#endif

static bool sign_primary_send(void* user,struct server_rpc* rpc) { (void)user;return svin_rpc_send(rpc); }
static struct sign_context sign_primary_context(struct input_player_frame* frame,int width,int height) {
 input_prompt_frame(0,frame);
 return (struct sign_context){.session=&gstate.players[0],.edit=&gstate.players[0].sign,.frame=frame,.width=width,.height=height,.primary_input=true,.send=sign_primary_send};
}
static bool sign_window_valid(struct client_session* s) {
 struct window_container* wc=s?s->windows[s->sign.sign_container]:NULL;
 return wc&&wc==s->sign.window_identity&&s->local_generation==s->sign.local_generation
  &&wc->type==WINDOW_TYPE_SIGN&&wc->slot_count==SIGN_OSK_SIZE;
}
bool sign_editor_open(struct client_session* s,uint8_t window) {
 if(!s||!s->windows[window]||s->windows[window]->type!=WINDOW_TYPE_SIGN||s->windows[window]->slot_count!=SIGN_OSK_SIZE)return false;
 s->sign=(struct sign_editor){.sign_container=window};
 struct sign_context c={.session=s,.edit=&s->sign};
 screen_sign_reset_context(&c,NULL,0,0);return true;
}
bool sign_editor_update(struct client_session* s,unsigned player,const struct input_player_frame* frame,int x,int y,int width,int height,float dt,container_send_fn send,void* user) {
 if(!sign_window_valid(s)||!frame||!frame->connected||!send||player>=CLIENT_LOCAL_PLAYERS||width<640||height<240||s->local_reply_failed)return false;
 if(s->sign.closed)return true;
 struct input_player_frame local=*frame;
 local.pointer_valid=input_owner_pointer(frame,x,y,width,height,&local.pointer_x,&local.pointer_y,&local.pointer_angle);
 local.pointer_normalized=false;
 struct sign_context c={.session=s,.edit=&s->sign,.frame=&local,.player=player,.width=width,.height=height,.send=send,.user=user};
 screen_sign_update_context(&c,NULL,dt);return s->sign.closed;
}
void sign_editor_render(struct client_session* s,unsigned player,const struct input_player_frame* frame,int width,int height) {
 if(!sign_window_valid(s)||!frame||player>=CLIENT_LOCAL_PLAYERS||width<640||height<240)return;
 struct sign_context c={.session=s,.edit=&s->sign,.frame=frame,.player=player,.width=width,.height=height};
 screen_sign_render2D_context(&c,NULL,width,height);
}
/* WALKER-REAL r2: observers (screen.h). Player 1's editor, reads only. */
static bool sign_observed_cells(uint8_t cells[SIGN_OSK_SIZE]){
 struct client_session* s=&gstate.players[0];
 if(!sign_window_valid(s)||s->sign.closed)return false;
 struct sign_context c={.session=s,.edit=&s->sign};
 screen_sign_read_cells(&c,cells);return true;
}
uint32_t screen_sign_text_signature(void){
 uint8_t cells[SIGN_OSK_SIZE];
 return sign_observed_cells(cells)?sign_cells_signature(cells):0u;
}
int screen_sign_text_cells(void){
 uint8_t cells[SIGN_OSK_SIZE];int n=0;
 if(!sign_observed_cells(cells))return -1;
 for(size_t k=0;k<SIGN_OSK_SIZE;k++)n+=cells[k]!=' ';
 return n;
}
bool screen_sign_prompt_open(void){
 struct client_session* s=&gstate.players[0];
 return sign_window_valid(s)&&!s->sign.closed&&s->sign.discard_prompt;
}
unsigned screen_sign_saves(void){return s_sign_saves;}
/* WALKER-SIGN-B (screen.h): the highlight and the Done key, from the layout
 * and the key rectangles this editor draws and hit-tests. Reads only. */
bool screen_sign_walk_view(struct screen_sign_walk_view* out){
 if(!out)return false;
 *out=(struct screen_sign_walk_view){0};
 struct client_session* s=&gstate.players[0];
 if(!sign_window_valid(s)||s->sign.closed||s_sign_view_w<640||s_sign_view_h<240)return false;
 const struct sign_editor* e=&s->sign;
 struct sign_context c={.session=s,.edit=&s->sign,.width=s_sign_view_w,.height=s_sign_view_h};
 struct sign_layout l;sign_layout(&c,&l,c.width,c.height);
 struct osk_state keys=e->osk;osk_sign20_set(&keys,l.full); /* as the renderer */
 const char* word=osk_kb_inline_label(keys.inline_actions,OSK_KB_CELL_ACCEPT);
 int done_row=-1,done_col=-1;
 for(int row=0;row<5&&done_row<0;row++)for(int col=0;col<osk_sign_row_count_for(&keys,row);col++){
  char one[2]={0};struct gutil_button_bounds q;
  if(!osk_sign_key_enabled_for(&keys,row,col)||strcmp(osk_sign_key_label_for(&keys,row,col,one),word)!=0
   ||!osk_sign_key_bounds_for(&keys,l.keyboard.x,l.keyboard.y,l.keyboard.w,!l.full,row,col,&q))continue;
  done_row=row;done_col=col;
  out->done_x=q.x;out->done_y=q.y;out->done_w=q.width;out->done_h=q.height;break;
 }
 if(e->discard_prompt||e->pending_exit!=SIGN_EXIT_NONE)return true; /* no highlight on the editor */
 struct gutil_button_bounds f={0,0,0,0};int kind=SCREEN_SIGN_FOCUS_NONE;
 if(e->action_target==SIGN_TARGET_PREV||e->action_target==SIGN_TARGET_NEXT){
  f=l.line[e->action_target];kind=SCREEN_SIGN_FOCUS_LINE;
 } else if(e->action_target>=SIGN_TARGET_LINE&&e->action_target<SIGN_TARGET_LINE+(int)SIGN_LINES){
  f=sign_line_row(&l,e->action_target-SIGN_TARGET_LINE);kind=SCREEN_SIGN_FOCUS_BOARD;
 } else if(osk_sign_key_enabled_for(&keys,keys.row,keys.col)
   &&osk_sign_key_bounds_for(&keys,l.keyboard.x,l.keyboard.y,l.keyboard.w,!l.full,keys.row,keys.col,&f)){
  kind=keys.row==done_row&&keys.col==done_col?SCREEN_SIGN_FOCUS_DONE
   :keys.row>=1&&keys.row<=3&&osk_sign_page_char(keys.page,keys.row,keys.col)?SCREEN_SIGN_FOCUS_CHAR
   :SCREEN_SIGN_FOCUS_KEY;
 }
 if(kind==SCREEN_SIGN_FOCUS_NONE||f.width<=0||f.height<=0)return true;
 out->focus_kind=kind;out->focus_x=f.x;out->focus_y=f.y;out->focus_w=f.width;out->focus_h=f.height;
 return true;
}
uint32_t screen_sign_saved_signature(void){return s_sign_saved_sig;}
static void screen_sign_reset(struct screen* screen,int width,int height) {
 input_pointer_enable(true);input_text_enable(true);screen->render3D=screen_ingame.render3D;
 struct input_player_frame frame;struct sign_context c=sign_primary_context(&frame,width,height);
 if(!sign_window_valid(c.session)||c.edit->closed)screen_sign_reset_context(&c,screen,width,height);
}
static void screen_sign_update(struct screen* screen,float dt) {
 struct input_player_frame frame;struct sign_context c=sign_primary_context(&frame,gfx_width(),gfx_height());
 if(!sign_window_valid(c.session))return;
 screen_sign_update_context(&c,screen,dt);
 if(c.edit->closed){input_text_enable(false);screen_set(&screen_ingame);}
}
static void screen_sign_render2D(struct screen* screen,int width,int height) {
 struct input_player_frame frame;struct sign_context c=sign_primary_context(&frame,width,height);
 if(sign_window_valid(c.session))screen_sign_render2D_context(&c,screen,width,height);
}

struct screen screen_sign = {
	.reset = screen_sign_reset,
	.update = screen_sign_update,
	.render2D = screen_sign_render2D,
	.render3D = NULL,
	.render_world = true,
};
