#include <stdio.h>
#include <string.h>
#include "screen_stats_save.h"
#include "screen.h"
#include "menu_header.h"
#include "local_pause.h" /* pause_lock_line */
#include "hud_survival_row.h"
#include "r20_paint.h" /* DESIGN-BUILD 11-22: the saving box */
#include "../game_state.h"
#include "../achievements/achievements.h"
#include "../../platform/input_owner.h"
#include "../../platform/input_glyph.h"
#include "../../platform/gfx.h"
#include "../../platform/texture.h"
#include "../../platform/menu_sound.h"
#include "../../platform/time.h"
#include "../../platform/watchdog.h"
#include "../../platform/hw_telemetry.h"

static struct {
	struct stats_exit_dialog dialog;
	void (*done)(void*, enum stats_exit_result);
	void* user;
} dialogs[2];

static void request(struct stats_exit_dialog* d) {
	d->failed = false;
	d->needed = 0;
	d->wait_since = time_get();
	for(unsigned i = 0; i < 2; i++) {
		if(!(d->mask & (1u << i)) || achievements_save_durable(i)) continue;
		d->needed |= 1u << i;
		d->target[i] = achievements_save_serial(i) + (achievements_save_busy(i) ? 2 : 1);
		achievements_request_save(i);
	}
}
void stats_exit_open(struct stats_exit_dialog* d, unsigned mask) {
	*d = (struct stats_exit_dialog){.active = true, .mask = mask & 3u};
	request(d);
}
/* UI card 10 -- the approved card (bC-astra-save-failed.png): a light card
 * with a title strip, up to three text lines and ONE row of buttons (Back /
 * Retry / Quit without saving). ONE layout for the draw and the pointer.
 * Full screen the card is rows 116..339; in a split pane rows 24..127 -- in
 * both it ends above the hearts and the hotbar, which stay visible. */
void stats_exit_layout(int w, int h, struct stats_exit_layout* l) {
	bool split = h < 480;
	int pw = 524, pad = split ? 8 : 12, bh = split ? 26 : 38, gap = 10;
	static const int bw[3] = {104, 108, 264};
	*l = (struct stats_exit_layout){0};
	l->panel = (struct gutil_button_bounds){(w - pw) / 2, split ? 24 : 116, pw,
		split ? 104 : 224};
	l->strip = (struct gutil_button_bounds){l->panel.x + pad, l->panel.y + (split ? 6 : 10),
		pw - 2 * pad, split ? 20 : 28};
	l->text_x = l->panel.x + pad + 6;
	l->lines = split ? 2 : 3;
	/* Full screen (bC-astra-save-failed.png): the 20 px line at card row 58,
	 * the two 16 px lines at rows 103 and 127. A pane: two 16 px lines. */
	static const int full_y[3] = {20, 65, 89};
	for(int k = 0; k < l->lines; k++)
		l->line_y[k] = l->strip.y + l->strip.height + (split ? 4 + k * 19 : full_y[k]);
	int x = l->panel.x + pad;
	for(int k = 0; k < 3; k++) {
		l->buttons[k] = (struct gutil_button_bounds){x,
			l->panel.y + l->panel.height - pad - bh, bw[k], bh};
		x += bw[k] + gap;
	}
}
static struct gutil_button_bounds button(int w, int h, unsigned i) {
	struct stats_exit_layout l;
	stats_exit_layout(w, h, &l);
	return l.buttons[i < 3 ? i : 0];
}
static bool hint_row(const struct stats_exit_dialog* d,
	const struct input_player_frame* f, int w, int h, struct gutil_hint_row* row) {
	const struct gutil_hint_item items[] = {
		{{IB_INVENTORY}, 1, "Back", 1, true}};
	/* r20 "saving": the full-screen wait has no hint (nothing to choose). */
	if(!stats_exit_answers(d->failed, h))
		return false;
	/* "Save failed" (bC-astra-save-failed.png): Move / Select / Back, the
	 * Game menu's own row (Move is a legend; item STATS_HINT_BACK is Back).
	 * Retry is a button on the card, not a hint. */
	if(d->failed)
		return pause_lock_hints_in(f, pause_lock_hint_safe(0, 0, w, h),
			!pause_lock_full(w, h), IB_INVENTORY, "Back", row);
	return gutil_hint_row_layout(f, 0, 0, w, h, h < 480,
		GUTIL_HINT_ALIGN_CENTRE, items, 1, row);
}
/* The hint cell that is an answer: "Back" (answer 0). In the failed card's
 * row it is item 2 (after Move and Select, which answer nothing). */
#define STATS_HINT_BACK 2
static enum stats_exit_result finish(struct stats_exit_dialog* d, enum stats_exit_result result) {
	if(d->failed && (result == STATS_EXIT_BACK || result == STATS_EXIT_WITHOUT_SAVE))
		for(unsigned i = 0; i < 2; i++) if(d->mask & (1u << i)) achievements_acknowledge_save_error(i);
	d->active = false;
	return result;
}
enum stats_exit_result stats_exit_update(struct stats_exit_dialog* d,
	const struct input_player_frame* f, int x, int y, int w, int h) {
	if(!d || !d->active) return STATS_EXIT_NONE;
	if(!d->failed) {
		bool complete = true;
		for(unsigned i = 0; i < 2; i++) {
			if(!(d->needed & (1u << i))) continue;
			if(achievements_slot_save_failed(i)) d->failed = true;
			if(achievements_save_serial(i) < d->target[i] && !achievements_save_durable(i)) complete = false;
		}
		if(complete) return finish(d, STATS_EXIT_SAVED);
	}
	if(!f || !f->connected) { d->armed = false; d->settle = (struct gutil_settle){0}; return STATS_EXIT_NONE; }
	if(!d->category_seen || d->category != f->category) {
		d->armed = false;
		d->category = f->category;
		d->category_seen = true;
	}
	/* Entry/handover cannot carry a held A into a destructive choice. The
	 * pointer must also settle again afterwards (r3). */
	if(!d->armed) {
		bool neutral = true;
		for(int b = 0; b < IB_COUNT; b++) neutral &= !f->down[b] && !f->pressed[b];
		d->armed = neutral;
		d->settle = (struct gutil_settle){0};
		return STATS_EXIT_NONE;
	}
	if(f->pressed[IB_INVENTORY] || f->pressed[IB_HOME]) {
		audio_menu_event(MENU_SOUND_BACK, time_get());
		return finish(d, STATS_EXIT_BACK);
	}
	unsigned previous = d->selected;
	/* The three answers are one row: Left/Right walk it, and Up/Down keep
	 * working as before the card (Down = next, Up = previous, wrapping). */
	d->pointer_available = input_owner_pointer(f, x, y, w, h, &d->px, &d->py, &d->angle);
	/* UI card 10 r3 (Sol R-UI10b P1-2): the shared settled-pointer rule
	 * (gutil_settled_activate, gui_util.h). The frame the pointer is lost
	 * ignores the D-pad and Select and puts the highlight back on Back. */
	bool lost = gutil_settle_lost(&d->settle, d->pointer_available);
	bool forward = !lost && (f->pressed[IB_GUI_DOWN] || f->pressed[IB_GUI_RIGHT]);
	bool navigating = forward || (!lost && (f->pressed[IB_GUI_UP] || f->pressed[IB_GUI_LEFT]));
	bool pointer_owner = gutil_menu_pointer_focus(&d->focus, d->pointer_available, d->px, d->py, navigating);
	int hovered = GUTIL_MENU_TARGET_NONE;
	unsigned answers = stats_exit_answers(d->failed, h);
	for(unsigned i = 0; i < answers; i++) {
		struct gutil_button_bounds r = button(w, h, i);
		if(d->pointer_available && gutil_button_hit(&r, d->px, d->py)) hovered = i;
	}
	/* A hint cell is the same answer as its button ("Back", "Retry"): a
	 * target the pointer can rest on, under the same rule. */
	struct gutil_hint_row row;
	if(d->pointer_available && hint_row(d, f, w, h, &row)) {
		int item = gutil_hint_row_hit(&row, d->px, d->py);
		if(item == (d->failed ? STATS_HINT_BACK : 0)) hovered = 0;
	}
	if(pointer_owner && hovered >= 0) { d->selected = hovered; d->origin = GUTIL_MENU_ORIGIN_POINTER; }
	if(navigating && d->failed) {
		d->selected = (d->selected + (forward ? 1 : 2)) % 3;
		d->origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	}
	/* Pointer on screen: Select answers only what the pointer has rested on
	 * for a full frame, on a fresh press -- over the card, a text line or
	 * blank space it does nothing (not even Back; Close/Home are Back).
	 * Pointer off screen: D-pad + Select; "Quit without saving" (answer 2)
	 * loses progress, so it also needs its own fresh press. A frame that
	 * moved the highlight does not also answer (R-B, as before). */
	int focus = (int)d->selected;
	int target = gutil_settled_activate(&d->settle, d->pointer_available, hovered, &focus,
		f->pressed[IB_GUI_CLICK] && !navigating,
		f->pressed[IB_GUI_CLICK] || f->down[IB_GUI_CLICK], 0, 1u << 2);
	if(focus >= 0 && focus < (int)answers) d->selected = (unsigned)focus;
	if(lost) d->origin = GUTIL_MENU_ORIGIN_DEFAULT;
	if(d->selected != previous) audio_menu_event(MENU_SOUND_FOCUS, time_get());
	if(target < 0 || target >= (int)answers) return STATS_EXIT_NONE;
	audio_menu_event(target == 0 ? MENU_SOUND_BACK : MENU_SOUND_SELECT, time_get());
	if(target == 0) return finish(d, STATS_EXIT_BACK);
	if(target == 1) { request(d); d->selected = 0; d->armed = false; d->settle = (struct gutil_settle){0}; return STATS_EXIT_NONE; }
	return finish(d, STATS_EXIT_WITHOUT_SAVE);
}
void stats_exit_render(const struct stats_exit_dialog* d, const struct input_player_frame* f, int w, int h) {
	if(!d || !d->active) return;
	if(!stats_exit_answers(d->failed, h)) {
		/* r20 "saving": the first half of Save and quit (the profiles being
		 * written) looks exactly like the second (the world), so the player
		 * sees ONE box from the press to the title screen. The bar is the
		 * busy bar: there is no honest percentage for either write. */
		r20_saving_box((w - R20_SAVING_W) / 2, (h - 480) / 2 + 132, "Saving",
					   STATS_SAVING_LINE, STATS_SAVING_NOTE, -1.0F,
					   (int)time_diff_ms(d->wait_since, time_get()));
		return;
	}
	struct stats_exit_layout l;
	stats_exit_layout(w, h, &l);
	gutil_light_card(&l.panel);
	/* The achievements save names ITS loss; a world-save error is never
	 * shown here (the Pause status line and the quit-unsavable box own it). */
	gutil_title_strip(&l.strip, d->failed ? "Save failed" : "Saving");
	/* The approved words (bC-astra-save-failed.png): "Achievements couldn't
	 * be saved." (20 px full screen) and "If you quit now, you may lose your
	 * latest achievement progress." on two 16 px lines. Two states the
	 * picture does not draw keep what they must say: when BOTH players'
	 * profiles were being written and only one failed, the first line names
	 * that player; a file this build refuses to overwrite says so in place
	 * of the first loss line. A split pane has room for two lines. */
	const char* title = d->failed ? "Achievements couldn't be saved." : "Saving achievements...";
	if(d->failed && d->mask == 3u && achievements_slot_save_failed(0) != achievements_slot_save_failed(1))
		title = achievements_slot_save_failed(0) ? "Player 1's achievements couldn't be saved."
			: "Player 2's achievements couldn't be saved.";
	const char* refused = NULL;
	for(unsigned i = 0; i < 2; i++) {
		struct ach_status st;
		if(!(d->mask & (1u << i)) || !achievements_debug_status(i, &st)) continue;
		if(st.last_save_error == STATS_SAVE_REFUSED_NEWER) refused = "File needs a newer build; it is untouched.";
		else if(st.last_save_error == STATS_SAVE_REFUSED_FOREIGN) refused = "File has unsupported progress; it is untouched.";
	}
	/* B48-SMALLBUGS 2: the loss lines belong to a FAILED write; the normal
	 * wait card says only "Saving achievements..." (it closes by itself once
	 * the write is durable; a failure flips d->failed). */
	const char* lines[3] = {title, NULL, NULL};
	if(d->failed && l.lines >= 3) {
		lines[1] = refused ? refused : "If you quit now, you may lose your latest";
		lines[2] = refused ? "If you quit now, you may lose your progress."
			: "achievement progress.";
	} else if(d->failed)
		lines[1] = refused ? refused : "If you quit now, you may lose your progress.";
	int right = l.panel.x + l.panel.width - 10;
	for(int k = 0; k < l.lines; k++) {
		if(!lines[k]) continue;
		if(k == 0 && l.lines >= 3) {
			/* the 20 px line, made smaller only if a long name needs it */
			const struct menu_material* m = menu_material_get();
			int size = 20;
			while(size > 14 && l.text_x + gutil_font_width(lines[0], size) > right) size -= 2;
			gutil_text_rgb(l.text_x, l.line_y[0], lines[0], size, false, m->ink[0], m->ink[1], m->ink[2]);
		} else
			pause_lock_line(l.text_x, l.line_y[k], right, lines[k]);
	}
	const char* labels[] = {"Back", "Retry", "Quit without saving"};
	for(unsigned i = 0; i < (d->failed ? 3u : 1u); i++)
		gutil_menu_row_draw(&l.buttons[i], labels[i], true, d->selected == i);
	if(f) {
		/* The same cells drive pointer hits and drawing, including split. */
		struct gutil_hint_row row;
		if(hint_row(d, f, w, h, &row))
			gutil_hint_row_draw(&row);
	}
	if(d->pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(d->px, d->py, glm_rad(d->angle), 0, 0, 256, 256, 48, 48);
	}
}
void screen_stats_save_open(unsigned owner, unsigned mask, void (*done)(void*, enum stats_exit_result), void* user) {
	if(owner >= 2 || dialogs[owner].dialog.active) return;
	bool durable = true;
	for(unsigned i = 0; i < 2; i++)
		if(mask & (1u << i)) durable &= achievements_save_durable(i);
	if(durable) { if(done) done(user, STATS_EXIT_SAVED); return; }
	dialogs[owner].done = done; dialogs[owner].user = user;
	stats_exit_open(&dialogs[owner].dialog, mask);
	input_pointer_enable(true);
}
bool screen_stats_save_active(unsigned owner) { return owner < 2 && dialogs[owner].dialog.active; }
void screen_stats_save_error(unsigned owner, unsigned mask, void (*done)(void*, enum stats_exit_result), void* user) {
	if(owner >= 2 || dialogs[owner].dialog.active) return;
	dialogs[owner].done = done; dialogs[owner].user = user;
	dialogs[owner].dialog = (struct stats_exit_dialog){.active = true, .failed = true, .mask = mask & 3u,
		.wait_since = time_get()};
	input_pointer_enable(true);
}
bool screen_stats_save_update(unsigned owner, const struct input_player_frame* f, int x, int y, int w, int h) {
	if(!screen_stats_save_active(owner)) return false;
	enum stats_exit_result result = stats_exit_update(&dialogs[owner].dialog, f, x, y, w, h);
	if(result != STATS_EXIT_NONE && dialogs[owner].done) {
		/* Every held/pressed parent action is fenced after the modal answer. */
		if(f) for(int b = 0; b < IB_COUNT; b++) if(f->down[b] || f->pressed[b]) input_player_block(owner, b);
		dialogs[owner].done(dialogs[owner].user, result);
	}
	return true;
}
void screen_stats_save_render(unsigned owner, const struct input_player_frame* f, int w, int h) {
	if(owner >= 2 || !dialogs[owner].dialog.active) return;
	/* In game: dim the pane, then the owner's hearts and hotbar at their
	 * gameplay places (the card ends above them), then the card. A split
	 * pane gets no hearts / hotbar (SPLITMENU-HUD: hud_menu_draw_owned
	 * draws nothing there). */
	gfx_blending(MODE_BLEND);
	gfx_texture(false);
	gutil_texquad_col(0, 0, 0, 0, 0, 0, w, h, 0, 0, 0, 180);
	gfx_texture(true);
	hud_menu_draw_owned(&gstate.players[owner], w, h);
	stats_exit_render(&dialogs[owner].dialog, f, w, h);
}
static void quit_failure_log(const char* cause, unsigned retry) {
 char line[192];
 snprintf(line, sizeof(line), "achievements_quit failure=%s retry=%u p1=%u p2=%u\n",
  cause, retry, achievements_slot_save_failed(0), achievements_slot_save_failed(1));
 fprintf(stderr, "[achievements] %s", line);
 (void)hw_telemetry_emit_observer(line);
}
static bool quit_without_save(void) {
 for(unsigned i = 0; i < 2; i++) {
  bool saved = achievements_rescue_unsaved(i);
  if(!saved) fprintf(stderr, "[achievements] Player %u .cwstats.unsaved attempt failed\n", i + 1);
 }
 achievements_shutdown_without_save();
 return true;
}
bool screen_stats_save_quit(bool unattended) {
	/* Process Quit supersedes a pending Leave. Retire its callback as Back,
	 * so canceling this quit cannot later dispatch a stale world/guest exit. */
	for(unsigned i = 0; i < 2; i++) {
		if(!dialogs[i].dialog.active) continue;
		dialogs[i].dialog.active = false;
		if(dialogs[i].done) dialogs[i].done(dialogs[i].user, STATS_EXIT_BACK);
	}
	/* Providers have joined, but their final facts may still be queued.
	 * Resolve those before deciding whether the profiles are durable. */
	achievements_tick();
	input_pointer_enable(true);
	struct stats_exit_dialog d;
	stats_exit_open(&d, 3u);
	struct { bool armed, connected; enum input_category category; } owners[2] = {{0}};
	unsigned selected_owner = 0, retries = 0, polls = 0;
	for(;;) {
		watchdog_heartbeat();
		achievements_tick();
		input_poll();
		polls++;
		const struct input_player_frame* frames[2] = {input_player_frame(0), input_player_frame(1)};
		for(unsigned p = 0; p < 2; p++) {
		 const struct input_player_frame* f = frames[p];
		 if(!f || !f->connected) { owners[p].armed = owners[p].connected = false; continue; }
		 if(!owners[p].connected || owners[p].category != f->category) owners[p].armed = false;
		 owners[p].connected = true; owners[p].category = f->category;
		 bool neutral = true;
		 for(int b = 0; b < IB_COUNT; b++) neutral &= !f->down[b] && !f->pressed[b];
		 if(neutral) owners[p].armed = true;
		}
		if(!owners[selected_owner].connected) selected_owner = owners[0].connected ? 0 : 1;
		/* Either player's deliberate action can take focus, including Remote
		 * A/1/HOME and D-pad. Each controller must first have been neutral. */
		for(unsigned p = 0; p < 2; p++) {
		 if(!owners[p].connected || !owners[p].armed) continue;
		 bool action = false;
		 for(int b = 0; b < IB_COUNT; b++) action |= frames[p]->pressed[b];
		 if(action) {
		  /* A focus-taking press is consumed; release before choosing. */
		  if(selected_owner != p) owners[p].armed = false;
		  selected_owner = p;
		  break;
		 }
		}
		const struct input_player_frame* f = frames[selected_owner];
		d.armed = owners[selected_owner].armed;
		d.category_seen = f && f->connected;
		if(f) d.category = f->category;
		enum stats_exit_result result = stats_exit_update(&d, unattended ? NULL : f,
			0, 0, gfx_width(), gfx_height());
		owners[selected_owner].armed = d.armed;
		if(result == STATS_EXIT_BACK) return false;
		if(result == STATS_EXIT_WITHOUT_SAVE) return quit_without_save();
		if(result == STATS_EXIT_SAVED) {
			if(achievements_shutdown()) return true;
			/* A clean profile does not prove that the lifecycle route quiesced.
			 * Never reopen a zero-needed "Saved" dialog in a tight loop. */
			d = (struct stats_exit_dialog){.active = true, .failed = true, .mask = 3u};
		}
		if(unattended && (d.failed || polls >= STATS_QUIT_MAX_POLLS)) {
			quit_failure_log(d.failed ? "save_or_shutdown" : "poll_budget", retries);
			if(retries >= 2 || polls >= STATS_QUIT_MAX_POLLS) return quit_without_save();
			retries++;
			stats_exit_open(&d, 3u);
		}
		gfx_clear_buffers(24, 24, 24);
		gfx_mode_gui();
		stats_exit_render(&d, f, gfx_width(), gfx_height());
		gfx_finish(true); /* includes the PC window event pump */
	}
}
