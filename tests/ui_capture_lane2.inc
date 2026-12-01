/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22: lane 2's screens for tests/capture_ui_screens.c
 * (keyboard / options / pause / achievements). Owned by lane 2; the harness file is
 * lane 3's and is never edited for these.
 *
 * Each function draws ONE state (c->state) starting with cap_begin(c) and
 * returns false for a state it does not know. Screens (plan R2.1 "must
 * capture", lane 2):
 *   keyboard         letters, numbers, symbols, capitals, limit
 *   worldname        typed            worldname-empty   empty
 *   options          world (Difficulty lit, the picture), title (slider lit),
 *                    split-row (helper lines), done
 *   controls         world, done
 *   options-split    mine, game       (p1 and p2)
 *   pause-split      back, achievements, options, leave, leaving  (p1 and p2)
 *   saving           0, 60, wait
 *   achievements     basics (the picture), mining, mining-end (scrolled, a
 *                    locked row with the longest words), farming, combat
 *                    (all earned), back (the Back button lit), unavailable
 * Wave 2 (the keyboard family; 2x pictures have no in-tool side-by-side, the
 * lane's own sheet script scales them):
 *   rename           typed (Rename lit), empty (the key dark), failed
 *   keymask          default, name20   (a player-name mask on both profiles)
 *   sign             letters, lower, numbers, symbols (the picture's state),
 *                    line (the D-pad on Next line)
 *   sign-split       letters, lower, numbers, symbols   (p1 and p2)
 *   pause-solo       back
 * The picture path is under tmp/jobs/ui-overhaul-1117/. */
#include "game/achievements/achievements_api.h"
#include "game/achievements/game_event.h"
#include "game/gui/chat_composer.h"
#include "game/gui/chat_hud.h"
#include "game/gui/frontend_presentation.h"
#include "game/gui/hud_survival_row.h"
#include "game/gui/local_pause.h"
#include "game/gui/screen_achievements.h"
#include "game/gui/screen_stats_save.h"
#include "game/gui/widget_osk.h"
#include "game/gui/screen_world_editor.h"
#include "platform/thread.h"
#include "platform/time.h"

extern struct screen screen_chat, screen_options, screen_controller_settings,
	screen_pause, screen_title;
#include "game/gui/sign_editor.h"
#include "game/gui/sign_osk_model.h"
void screen_options_set_return(struct screen* s);
void screen_options_test_focus_set(int target);
void screen_controller_settings_test_focus_set(int target);

/* A translucent black quad over the current viewport (the menu dim). */
static void cap_l2_dim(int w, int h, int alpha) {
	gfx_blending(MODE_BLEND);
	gfx_alpha_test(false);
	gfx_texture(false);
	gutil_texquad_col(0, 0, 0, 0, 0, 0, w, h, 0, 0, 0, (uint8_t)alpha);
	gfx_texture(true);
	gfx_blending(MODE_OFF);
	gfx_alpha_test(true);
}

static bool cap_l2_keyboard(const struct cap* c) {
	static const char limit[] = "01234567890123456789012345678901234567890123456789"
		"01234567890123456789012345678901234567890123456789";
	int page = OSK_PAGE_LOWER, row = 3, col = 8;
	bool upper = false;
	const char* text = "I'll bring a torch.";
	if(cap_is(c, "numbers")) page = OSK_PAGE_NUM, row = 1, col = 0, text = "12 torches";
	else if(cap_is(c, "symbols")) page = OSK_PAGE_SYMBOLS, row = 1, col = 0, text = "#1";
	else if(cap_is(c, "capitals")) page = OSK_PAGE_UPPER, upper = true, row = 2, col = 3, text = "HELLO";
	else if(cap_is(c, "limit")) row = 4, col = 3, text = limit;
	else if(!cap_is(c, "letters")) return false;
	cap_session(0);
	gstate.remote_session = true;
	chat_ring_reset(&gstate.chat_ring);
	chat_ring_push(&gstate.chat_ring, "<Alex> anyone near spawn?");
	chat_ring_push(&gstate.chat_ring, "<Steve> on my way");
	screen_chat.reset(&screen_chat, c->width, CAP_H);
	struct chat_composer* ch = &gstate.players[0].chat;
	strcpy(ch->buf, text);
	ch->osk.page = page;
	ch->kb.upper = upper;
	ch->osk.row = row;
	ch->osk.col = col;
	cap_begin(c);
	screen_chat.render2D(&screen_chat, c->width, CAP_H);
	gstate.remote_session = false;
	return true;
}

static bool cap_l2_worldname_draw(const struct cap* c, const char* text) {
	static struct osk_frontend o;
	static char b[36];
	strcpy(b, text);
	osk_frontend_reset(&o, b, sizeof(b), 32, 0, false);
	osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
	o.target = text[0] ? OSK_FRONT_CHAR_FIRST + 2 : OSK_FRONT_CHAR_FIRST + 18;
	cap_begin(c);
	if(!fep_backdrop_at(c->width, CAP_H, 90, 0.0F, false))
		gutil_bg();
	screen_world_editor_draw20(&o, c->width, CAP_H, "World name", "New World",
							   true, NULL, &c->frame);
	return true;
}
static bool cap_l2_worldname(const struct cap* c) {
	return cap_is(c, "typed") && cap_l2_worldname_draw(c, "Lake House");
}
static bool cap_l2_worldname_empty(const struct cap* c) {
	return cap_is(c, "empty") && cap_l2_worldname_draw(c, "");
}

static bool cap_l2_options(const struct cap* c) {
	/* target ids (screen_options.c): 0 Music, 3 Split-screen, 4 Done,
	 * 8 Difficulty */
	bool world = !cap_is(c, "title");
	int focus = cap_is(c, "world") ? 8 : cap_is(c, "title") ? 0
		: cap_is(c, "split-row") ? 3 : cap_is(c, "done") ? 4 : -1;
	if(focus < 0) return false;
	cap_session(0);
	screen_options_set_return(world ? &screen_pause : &screen_title);
	screen_options.reset(&screen_options, c->width, CAP_H);
	screen_options_test_focus_set(focus);
	cap_begin(c);
	screen_options.render2D(&screen_options, c->width, CAP_H);
	return true;
}

static bool cap_l2_controls(const struct cap* c) {
	bool world = cap_is(c, "world");
	if(!world && !cap_is(c, "done")) return false;
	cap_session(0);
	screen_options_set_return(world ? &screen_pause : &screen_title);
	screen_controller_settings.reset(&screen_controller_settings, c->width,
									 CAP_H);
	screen_controller_settings_test_focus_set(world ? 0 : 3);
	cap_begin(c);
	screen_controller_settings.render2D(&screen_controller_settings, c->width,
										CAP_H);
	return true;
}

static bool cap_l2_options_split(const struct cap* c) {
	bool game = cap_is(c, "game");
	if(!game && !cap_is(c, "mine")) return false;
	unsigned owner = cap_player(c);
	int py = cap_pane_y(c);
	cap_session(0);
	cap_session(1);
	screen_owner_options_open(owner);
	struct input_player_frame f = c->frame;
	(void)screen_owner_options_update(owner, &f, 0, py, c->width, CAP_H / 2);
	f.pressed[game ? IB_GUI_PAGE : IB_GUI_DOWN] = true;
	f.down[game ? IB_GUI_PAGE : IB_GUI_DOWN] = true;
	(void)screen_owner_options_update(owner, &f, 0, py, c->width, CAP_H / 2);
	f = c->frame;
	(void)screen_owner_options_update(owner, &f, 0, py, c->width, CAP_H / 2);
	cap_begin(c);
	cap_seam(c);
	cap_view_pane(c);
	cap_l2_dim(c->width, CAP_H / 2, 160);
	screen_owner_options_render(owner, &c->frame, 0, 0, c->width, CAP_H / 2);
	screen_owner_options_close(owner);
	return true;
}

static bool cap_l2_pause_split(const struct cap* c) {
	bool leaving = cap_is(c, "leaving");
	int sel = cap_is(c, "back") ? 0 : cap_is(c, "achievements") ? 1
		: cap_is(c, "options") ? 2 : cap_is(c, "leave") || leaving ? 3 : -1;
	if(sel < 0) return false;
	unsigned player = cap_player(c);
	cap_session(0);
	cap_session(1);
	struct client_session* s = &gstate.players[player];
	local_pause_reset(&s->pause);
	if(!local_pause_open(&s->pause, player == 0)) return false;
	struct input_player_frame f = c->frame;
	local_pause_update(&s->pause, s, &f, 0, cap_pane_y(c), c->width, CAP_H / 2);
	s->pause.selected = sel;
	s->pause.exit_pending = leaving;
	cap_begin(c);
	cap_seam(c);
	cap_view_pane(c);
	local_pause_render(&s->pause, player, &c->frame, 0, 0, c->width, CAP_H / 2);
	local_pause_reset(&s->pause);
	return true;
}

static bool cap_l2_saving(const struct cap* c) {
	bool wait = cap_is(c, "wait");
	float frac = cap_is(c, "0") ? 0.0F : cap_is(c, "60") ? 0.6F : -1.0F;
	if(!wait && frac < 0.0F) return false;
	cap_session(0);
	cap_begin(c);
	cap_l2_dim(c->width, CAP_H, 150);
	struct hud_menu_hotbar bar = {.focus = -1, .hide_item = -1};
	hud_menu_draw_hotbar(&gstate.players[0], c->width, CAP_H, &bar);
	if(wait) {
		/* the wait card of Save and quit, 0.6 s into its busy bar */
		struct stats_exit_dialog d = {.active = true, .mask = 1u,
			.wait_since = time_get()};
		thread_msleep(600);
		stats_exit_render(&d, &c->frame, c->width, CAP_H);
	} else {
		r20_saving_box(c->ox + 110, 132, "Saving", STATS_SAVING_LINE,
					   STATS_SAVING_NOTE, frac, 0);
	}
	return true;
}

/* r20 "achievements" (full screen). Progress comes from the real module in a
 * scratch folder under build-focus and is never saved. */
static unsigned cap_l2_slot; /* the board's owner: Player 2 in pane p2 */
static void cap_l2_award(int id) {
	struct game_event ev = {.kind = GE_REMOTE_STAT,
							.authority = GE_AUTH_PACKET200,
							.who = {.slot = (uint8_t)cap_l2_slot,
									.generation = 17}};
	ev.u.remote.stat_id = CW_ACH_BASE + id;
	ev.u.remote.amount = 1;
	if(id == 0) { /* Taking Inventory is earned by opening the inventory */
		ev.kind = GE_INVENTORY_OPENED;
		ev.authority = GE_AUTH_CLIENT;
	}
	game_event_emit(&ev);
	achievements_tick();
}
static bool cap_l2_achievements(const struct cap* c) {
	static const struct {
		const char* state;
		int earned_to, also, selected;
		bool back;
	} st[] = {{"basics", 0, -1, 0, false},   {"mining", 3, -1, 4, false},
			  {"mining-end", 0, -1, 11, false}, {"farming", 2, 6, 7, false},
			  {"combat", 15, -1, 15, false},  {"back", 0, -1, 0, true}};
	static struct achievements_board board;
	bool bound = !cap_is(c, "unavailable");
	int k = -1;
	for(int i = 0; i < (int)(sizeof(st) / sizeof(st[0])); i++)
		if(cap_is(c, st[i].state))
			k = i;
	if(bound && k < 0)
		return false;
	cap_session(0);
	/* UI-HANDSON: the pane follows the board's owner (Player 2 = bottom). */
	cap_l2_slot = c->pane == CAP_P2 ? 1 : 0;
	if(bound) {
		if(!achievements_init("build-focus")
		   || achievements_bind((uint8_t)cap_l2_slot, 17, "capl2",
								ACH_MODE_REMOTE_SERVER)
			   != ACH_BIND_OK)
			return false;
		for(int id = 0; id <= st[k].earned_to; id++)
			cap_l2_award(id);
		if(st[k].also >= 0)
			cap_l2_award(st[k].also);
	}
	memset(&board, 0, sizeof(board));
	screen_achievements_open(&board, cap_l2_slot);
	if(bound) {
		board.selected = st[k].selected;
		board.back_focus = st[k].back;
	}
	cap_begin(c);
	if(c->pane != CAP_FULL) {
		/* UI-HANDSON (2026-11-23): the SPLIT achievements pane with a bound
		 * board (pair-achievements only shows "unavailable"), for the today
		 * vs new-design pictures. Same progress states as full screen. */
		cap_seam(c);
		cap_view_full(c);
		screen_achievements_render_owned(&board, &c->frame, 0, cap_pane_y(c),
										 c->width, cap_pane_h(c));
	} else {
		screen_achievements_render_owned(&board, &c->frame, 0, 0, c->width,
										 CAP_H);
	}
	if(bound)
		achievements_shutdown_without_save();
	return true;
}

/* ---- wave 2: the keyboard family ----------------------------------------- */
static bool cap_l2_rename(const struct cap* c) {
	bool empty = cap_is(c, "empty"), failed = cap_is(c, "failed");
	if(!empty && !failed && !cap_is(c, "typed")) return false;
	static struct osk_frontend o;
	static char b[36];
	strcpy(b, empty ? "" : "Lake House");
	osk_frontend_reset(&o, b, sizeof(b), 32, 0, false);
	osk_frontend_set_done_label(&o, "Rename");
	osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
	o.target = empty ? OSK_FRONT_CHAR_FIRST + 11 : OSK_FRONT_DONE;
	cap_begin(c);
	if(!fep_backdrop_at(c->width, CAP_H, 90, 0.0F, false))
		gutil_bg();
	screen_world_editor_draw20(&o, c->width, CAP_H, "Rename world", NULL, !empty,
		failed ? "Could not rename this world. Try again." : NULL, &c->frame);
	return true;
}
/* The key mask of a player name (letters, digits, '_') on the default
 * keyboard (what the first-time player name uses today) and on NAME20. */
static bool cap_l2_keymask(const struct cap* c) {
	bool n20 = cap_is(c, "name20");
	if(!n20 && !cap_is(c, "default")) return false;
	static struct osk_frontend o;
	static char b[20];
	struct osk_key_mask m = {{0}};
	osk_key_mask_allow_only(&m,
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
	b[0] = 0;
	osk_frontend_reset(&o, b, sizeof(b), 16, 0, false);
	osk_frontend_set_done_label(&o, "Save and join");
	if(n20) osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
	osk_frontend_set_key_mask(&o, &m);
	cap_begin(c);
	if(!fep_backdrop_at(c->width, CAP_H, 90, 0.0F, false))
		gutil_bg();
	if(n20)
		screen_world_editor_draw20(&o, c->width, CAP_H, "Choose a player name",
			NULL, false, NULL, &c->frame);
	else
		screen_world_editor_draw(&o, c->width, CAP_H, "Choose a player name",
			"Use letters, numbers or an underscore.", NULL, false, &c->frame);
	return true;
}
static bool cap_l2_sign_send(void* user, struct server_rpc* rpc) {
	(void)user;
	(void)rpc;
	return true;
}
static bool cap_l2_sign_draw(const struct cap* c, bool split) {
	static const char* const text[SIGN_OSK_LINES] = {"Lake House", "West path",
		"Cross at dawn", "Bring a torch"};
	static struct window_container wc;
	int page = OSK_PAGE_UPPER, row = 1, col = 0;
	bool line = false;
	if(cap_is(c, "lower")) page = OSK_PAGE_LOWER, row = 2, col = 5;
	else if(cap_is(c, "numbers")) page = OSK_PAGE_NUM, row = 4, col = 0;
	else if(cap_is(c, "symbols")) page = OSK_PAGE_SYMBOLS, row = 1, col = 9;
	else if(cap_is(c, "line")) line = true;
	else if(!cap_is(c, "letters")) return false;
	unsigned p = cap_player(c);
	cap_session(0);
	if(split) cap_session(1);
	struct client_session* s = &gstate.players[p];
	memset(&wc, 0, sizeof(wc));
	if(!windowc_create(&wc, WINDOW_TYPE_SIGN, SIGN_OSK_SIZE)) return false;
	struct inventory* inv = windowc_get_latest(&wc);
	for(unsigned j = 0; j < SIGN_OSK_SIZE; j++)
		inv->items[j] = (struct item_data) {.id = 1, .count = ' '};
	for(size_t l = 0; l < SIGN_OSK_LINES; l++)
		for(size_t j = 0; text[l][j]; j++)
			inv->items[l * SIGN_OSK_COLS + j].count = (uint8_t)text[l][j];
	s->windows[WINDOWC_SIGN] = &wc;
	if(!sign_editor_open(s, WINDOWC_SIGN)) return false;
	int h = cap_pane_h(c), py = cap_pane_y(c);
	struct input_player_frame f = c->frame;
	/* line 3 (the picture's line): two "next line" presses of this layout */
	for(int k = 0; k < 2; k++) {
		if(split) {
			f = c->frame;
			f.pressed[IB_GUI_PAGE] = f.down[IB_GUI_PAGE] = true;
			(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
									 cap_l2_sign_send, NULL);
		} else {
			/* Up from the tab row, then A on Next line */
			s->sign.osk.row = 0;
			f = c->frame;
			(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
									 cap_l2_sign_send, NULL);
			f.pressed[IB_GUI_UP] = f.down[IB_GUI_UP] = true;
			(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
									 cap_l2_sign_send, NULL);
			f = c->frame;
			(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
									 cap_l2_sign_send, NULL);
			f.pressed[IB_GUI_CLICK] = f.down[IB_GUI_CLICK] = true;
			(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
									 cap_l2_sign_send, NULL);
		}
		f = c->frame;
		(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
								 cap_l2_sign_send, NULL);
	}
	if(!line) {
		/* back to the keys, on the state's page and key */
		f = c->frame;
		f.pressed[IB_GUI_DOWN] = f.down[IB_GUI_DOWN] = true;
		(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
								 cap_l2_sign_send, NULL);
		f = c->frame;
		(void)sign_editor_update(s, p, &f, 0, py, c->width, h, .016F,
								 cap_l2_sign_send, NULL);
		s->sign.osk.page = page;
		if(!split)
			s->sign.osk.kb20 = OSK_SIGN20_ON
				| (page == OSK_PAGE_LOWER ? 0 : OSK_SIGN20_UPPER);
		s->sign.osk.row = row;
		s->sign.osk.col = col;
	}
	cap_begin(c);
	if(split) {
		cap_seam(c);
		cap_view_pane(c);
	}
	sign_editor_render(s, p, &c->frame, c->width, h);
	s->windows[WINDOWC_SIGN] = NULL;
	windowc_destroy(&wc);
	return true;
}
static bool cap_l2_sign(const struct cap* c) { return cap_l2_sign_draw(c, false); }
static bool cap_l2_sign_split(const struct cap* c) {
	return (cap_is(c, "letters") || cap_is(c, "lower") || cap_is(c, "numbers")
			|| cap_is(c, "symbols"))
		&& cap_l2_sign_draw(c, true);
}
static bool cap_l2_pause_solo(const struct cap* c) {
	if(!cap_is(c, "back")) return false;
	cap_session(0);
	screen_pause.reset(&screen_pause, c->width, CAP_H);
	cap_begin(c);
	cap_l2_dim(c->width, CAP_H, 120);
	screen_pause.render2D(&screen_pause, c->width, CAP_H);
	struct hud_menu_hotbar bar = {.focus = -1, .hide_item = -1};
	hud_menu_draw_hotbar(&gstate.players[0], c->width, CAP_H, &bar);
	return true;
}

#define UI_CAPTURE_LANE2(X) \
	X("rename", "full", "typed,empty,failed", "", cap_l2_rename) \
	X("keymask", "full", "default,name20", "", cap_l2_keymask) \
	X("sign", "full", "letters,lower,numbers,symbols,line", "", cap_l2_sign) \
	X("sign-split", "split", "letters,lower,numbers,symbols", "", cap_l2_sign_split) \
	X("pause-solo", "full", "back", "", cap_l2_pause_solo) \
	X("keyboard", "full", "letters,numbers,symbols,capitals,limit", \
	  "r20/fable/out/r20-fable-keyboard.png", cap_l2_keyboard) \
	X("worldname", "full", "typed", \
	  "r21/fable/out/r21-fable-worldname.png", cap_l2_worldname) \
	X("worldname-empty", "full", "empty", \
	  "r21/fable/out/r21-fable-worldname-empty.png", cap_l2_worldname_empty) \
	X("options", "full", "world,title,split-row,done", \
	  "r20/fable/out/r20-fable-options.png", cap_l2_options) \
	X("controls", "full", "world,done", \
	  "r20/fable/out/r20-fable-controls.png", cap_l2_controls) \
	X("options-split", "split", "mine,game", \
	  "r20/fable/out/r20-fable-options-split.png", cap_l2_options_split) \
	X("pause-split", "split", "back,achievements,options,leave,leaving", \
	  "r20/fable/out/r20-fable-pause-split.png", cap_l2_pause_split) \
	X("saving", "full", "0,60,wait", \
	  "r20/fable/out/r20-fable-saving.png", cap_l2_saving) \
	X("achievements", "full", \
	  "basics,mining,mining-end,farming,combat,back,unavailable", \
	  "r20/fable/out/r20-fable-achievements.png", cap_l2_achievements) \
	X("achievements-split", "split", "basics,mining,farming,combat", "", \
	  cap_l2_achievements)
