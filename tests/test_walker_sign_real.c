/* WALKER-SIGN-B -- the menus_dwell WALKER's sign leg (menu_autopilot_script.c)
 * driving the REAL sign editor (screen_sign.c + widget_osk.c), end to end.
 *
 * Why this exists: on the real Wii (build 4466e16e2, menus_dwell on both
 * packs) the walker got stuck in the sign editor. Its way out was a fixed
 * press list written for the older keyboard (Up, Up, Right, Right, A). On the
 * rebuilt full-screen editor (the r20 keyboard) Up from the key-set tabs goes
 * to Prev line / Next line, so the "Done" press landed on "Next line": the
 * editor showed "Line 2 of 4" and nothing was saved. The walker's own model
 * test (test_menu_autopilot_script) stayed green, because its hand-written
 * editor model was the old layout too.
 *
 * This test has NO model of the editor. It runs the walker script against:
 *   F  the shipping full-screen screen (screen_sign, 640x480, the r20 keys),
 *      through screen_set / screen_sign.update, the real RPC queue and the
 *      window container's accept path;
 *   S  the shipping split editor, option B (the owner's 640x240 pane, card
 *      03's compact keys), hosted by local_menu_host as in a split game;
 *   W  the walk to Done from EVERY place the highlight can be (every key of
 *      every key set, Prev line / Next line), full and split.
 * The walker is production's armed driver (menu_autopilot_arm +
 * menu_autopilot_frame_tick: its own classification, its own observations),
 * in production's frame order: the walker ticks first, the editor then reads
 * the press.
 *
 * HOW THE PRESS ARRIVES (round 2, Astra r1 blocker). Nothing in this file
 * writes a button into a frame. A press exists only as the armed walker's
 * output and reaches the editor through production's two injection points:
 *   full screen  input_pressed() -> menu_autopilot_force_button (input.c's
 *                hook; this rig's input_pressed double is that one call);
 *   split pane   menu_autopilot_player_frame(0, input_player_frame(0), ..),
 *                the call main.c's split pass makes, handed to
 *                local_menu_host_frame, the call main.c makes next. No
 *                controller is paired (input_player_frame(0) is NULL), as on
 *                the rig.
 * Round 1 filled the split frame by hand, which hid that in production the
 * walker's presses never reached a pane editor at all (RED on 19d523b51: the
 * typing click times out, gate 56).
 *
 * What a pass proves (every WALKER-REAL r2 fact, on the real editor):
 *   - ONE character typed and seen by the walker (one SRPC_SIGN_SET);
 *   - Cancel on the changed text showed the keep / discard prompt, Back kept
 *     the edit;
 *   - the Done press went out with the highlight ON the Done key, the editor
 *     never left line 1, and it closed with exactly ONE save of the typed
 *     text (one SRPC_WINDOW_CLOSE, after the server accepted the write).
 *
 * Doubles: the button / pointer / text-queue globals, gfx size, the menu
 * sound and the prompt frame (the wraps of test_ui_lock_text_routes). The
 * "server" accepts every write one frame after it was sent. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/screen.h"
#include "game/gui/sign_editor.h"
#include "game/gui/widget_osk.h"
#include "game/menu_autopilot.h"
#include "game/menu_autopilot_script.h"
#include "item/window_container.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/menu_sound.h"
#include "platform/time.h"

/* menu_autopilot.c's test seams (CAVEWII_CLIENT_INTERFACE_TEST). */
struct menu_ap_state* menu_autopilot_test_state(void);
void menu_autopilot_test_press(int button);
void menu_autopilot_test_disarm(void);

#define DT (1.0F / 60.0F)
/* The leg is ~3 s + 2 s of dwell and a dozen presses; 60 s is a stall. */
#define FRAME_BUDGET (60 * 60)

/* ---- doubles ------------------------------------------------------------ */
static int view_h = 480;
/* input.c's own hook, and nothing else: the walker's press or no press. */
static bool walker_forces(enum input_button b) {
	bool v = false;
	return menu_autopilot_force_button(b, &v) && v;
}
bool __wrap_input_text_active(void) { return false; }
bool __wrap_input_text_mouse_pressed(enum input_button b) {
	(void)b;
	return false;
}
bool __wrap_input_text_poll(char* out) {
	(void)out;
	return false;
}
bool __wrap_input_held(enum input_button b) { return walker_forces(b); }
bool __wrap_input_pressed(enum input_button b) { return walker_forces(b); }
/* The walker owns the pointer and reports it off screen. */
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	*x = *y = *angle = 0;
	return false;
}
void __wrap_input_pointer_enable(bool e) { (void)e; }
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return view_h; }
void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) {
	(void)e, (void)now;
}
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	(void)player;
	*f = (struct input_player_frame) {.connected = true,
									  .category = INPUT_CAT_NUNCHUK};
}

/* ---- the "server": every RPC the editor sent, accepted a frame later ----- */
#define MAX_SETS 64
struct wire {
	unsigned sets, closes;
	uint16_t pending[MAX_SETS];
	unsigned pending_count;
	unsigned last_slot;
	char last_ch;
	char order[MAX_SETS + 8];
	unsigned order_count;
};
static void wire_take(struct server_rpc* rpc, void* user) {
	struct wire* w = user;
	if(rpc->type == SRPC_SIGN_SET) {
		assert(w->pending_count < MAX_SETS);
		w->pending[w->pending_count++] = rpc->payload.sign_set.action_id;
		w->last_slot = (unsigned)rpc->payload.sign_set.slot;
		w->last_ch = rpc->payload.sign_set.ch;
		w->sets++;
		if(w->order_count < sizeof(w->order) - 1) w->order[w->order_count++] = 's';
	}
	if(rpc->type == SRPC_WINDOW_CLOSE) {
		w->closes++;
		if(w->order_count < sizeof(w->order) - 1) w->order[w->order_count++] = 'c';
	}
}
static bool wire_send(void* user, struct server_rpc* rpc) {
	wire_take(rpc, user);
	return true;
}

/* ---- the rig ------------------------------------------------------------ */
struct rig {
	bool split;
	struct window_container sign, inv;
	struct wire wire;
	struct menu_ap_state* s; /* production's armed walker (menu_autopilot.c) */
	int frames;
	int max_line;	   /* the highest line the editor was ever on (0 = line 1) */
	int clicks;		   /* A presses the walker issued in the leave step */
	int done_clicks;   /* ... of which with the highlight observed on Done */
	int wrong_click_kind; /* the highlight under the first other A press */
	int presses[IB_COUNT];
	unsigned saves_base;
	bool prompt_shown; /* the editor itself had the prompt up */
};

static struct client_session* p1(void) { return &gstate.players[0]; }

static void rig_open(struct rig* r, bool split) {
	memset(r, 0, sizeof(*r));
	r->split = split;
	r->wrong_click_kind = -1;
	view_h = split ? 240 : 480;
	assert(windowc_create(&r->sign, WINDOW_TYPE_SIGN, SIGN_OSK_SIZE));
	struct inventory* cells = windowc_get_latest(&r->sign);
	for(unsigned k = 0; k < SIGN_OSK_SIZE; k++)
		cells->items[k] = (struct item_data) {.id = 1, .count = ' '};
	assert(windowc_create(&r->inv, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	struct client_session* s = p1();
	s->windows[WINDOWC_INVENTORY] = &r->inv;
	s->windows[WINDOWC_SIGN] = &r->sign;
	s->visible_window = WINDOWC_SIGN;
	s->local_generation++;
	r->saves_base = screen_sign_saves();
	if(split) {
		/* screen_split_container_base's own three steps (it also needs a
		 * bound second player and a loaded world, which this rig has not). */
		assert(local_menu_host_open(s, 0, WINDOWC_SIGN, 640, 240));
		s->menu_host.split_owned = true;
		s->current_screen = &screen_ingame;
	} else {
		screen_sign_set_windowc(WINDOWC_SIGN);
		screen_set(&screen_sign);
		assert(s->current_screen == &screen_sign);
	}
	assert(menu_autopilot_classify_now() == MENU_AP_SCREEN_SIGN
		   && "the walker does not see the open editor as the sign screen");
	assert(!input_player_frame(0) && "this rig pairs no controller");
	menu_autopilot_arm(/*target_creative=*/false);
	r->s = menu_autopilot_test_state();
	r->s->step = r->s->max_step = menu_ap_script_step_awaiting_sign();
	gstate.stats.dt = DT;
}

static void rig_close(struct rig* r) {
	struct client_session* s = p1();
	menu_autopilot_test_disarm();
	local_menu_host_reset(s);
	s->menu_host.split_owned = false;
	s->current_screen = &screen_ingame;
	s->windows[WINDOWC_SIGN] = NULL;
	s->windows[WINDOWC_INVENTORY] = NULL;
	s->visible_window = -1;
	windowc_destroy(&r->sign);
	windowc_destroy(&r->inv);
	struct wire rest = {0};
	svin_process_messages(wire_take, &rest, false);
}

static void rig_line0(struct rig* r, char out[SIGN_OSK_COLS + 1]) {
	struct inventory* inv = windowc_get_latest(&r->sign);
	size_t n = 0;
	for(size_t c = 0; c < SIGN_OSK_COLS; c++)
		out[n++] = (char)inv->items[c].count;
	while(n && out[n - 1] == ' ') n--;
	out[n] = 0;
}

/* The editor's half of one frame. The only press there can be is the armed
 * walker's (see the header): this function passes no button anywhere. */
static void rig_editor_frame(struct rig* r) {
	struct client_session* s = p1();
	/* the server's answers to last frame's writes arrive first */
	for(unsigned k = 0; k < r->wire.pending_count; k++)
		windowc_action_apply_result(&r->sign, r->wire.pending[k], true);
	r->wire.pending_count = 0;
	if(r->split) {
		/* main.c's split pass for player 1: the owned frame, the walker's
		 * bridge, then the pane host */
		static struct input_player_frame walker_frame;
		const struct input_player_frame* frame = menu_autopilot_player_frame(
			0, input_player_frame(0), &walker_frame);
		(void)local_menu_host_frame(s, 0, frame, 0, 0, 640, 240, DT, wire_send,
									&r->wire);
	} else {
		if(s->current_screen == &screen_sign)
			screen_sign.update(&screen_sign, DT);
		svin_process_messages(wire_take, &r->wire, false);
	}
	if(s->sign.osk_line > (size_t)r->max_line && !s->sign.closed)
		r->max_line = (int)s->sign.osk_line;
	if(screen_sign_prompt_open()) r->prompt_shown = true;
}

/* One production frame: the walker ticks on what the editor shows now, the
 * editor then reads the walker's press. */
static void rig_frame(struct rig* r) {
	struct menu_ap_observation obs;
	memset(&obs, 0, sizeof(obs));
	menu_autopilot_observe_sign(&obs); /* what the tick below reads */
	int step = r->s->step;
	menu_autopilot_frame_tick();
	for(int b = 0; b < IB_COUNT; b++) {
		if(!walker_forces((enum input_button)b)) continue;
		r->presses[b]++;
		if(b == IB_GUI_CLICK && step == menu_ap_script_step_sign_leave()) {
			r->clicks++;
			if(obs.sign_focus_kind == MENU_AP_SIGN_FOCUS_DONE) r->done_clicks++;
			else if(r->wrong_click_kind < 0) r->wrong_click_kind = obs.sign_focus_kind;
		}
	}
	rig_editor_frame(r);
	r->frames++;
}

static const char* kind_name(int k) {
	static const char* const names[] = {"nothing", "a character key",
		"the Done key", "another key", "Prev line / Next line", "a board line"};
	return k >= 0 && k < 6 ? names[k] : "?";
}

/* ---- F / S: the whole sign leg ------------------------------------------- */
static void leg(bool split) {
	const char* name = split ? "split pane (option B)" : "full screen (r20 keys)";
	struct rig r;
	rig_open(&r, split);
	while(r.frames < FRAME_BUDGET && !r.s->finished
		  && r.s->step != menu_ap_script_step_after_sign())
		rig_frame(&r);

	char line0[SIGN_OSK_COLS + 1];
	rig_line0(&r, line0);
	unsigned saves = screen_sign_saves() - r.saves_base;
	bool still_open = menu_autopilot_classify_now() == MENU_AP_SCREEN_SIGN;
	bool ok = !r.s->finished && r.s->step == menu_ap_script_step_after_sign()
		&& !still_open && r.max_line == 0 && saves == 1
		&& r.clicks == 1 && r.done_clicks == 1;
	if(!ok) {
		fprintf(stderr,
			"FAIL [leg, %s] the walker did not leave the REAL sign editor "
			"through Done: the editor %s and shows \"Line %d of 4\" (text "
			"\"%s\"); the walker's \"Done\" press went out with the highlight "
			"on %s (%d A presses in the leave step, %d on Done); saves %u, "
			"writes %u, closes %u; walker step %d (leave %d, saved %d, after "
			"%d), finished %d, failed gate %d, stalled %d, frames %d\n",
			name, still_open ? "is STILL OPEN" : "closed",
			still_open ? (int)p1()->sign.osk_line + 1 : r.max_line + 1, line0,
			kind_name(r.wrong_click_kind), r.clicks, r.done_clicks, saves,
			r.wire.sets, r.wire.closes, r.s->step,
			menu_ap_script_step_sign_leave(), menu_ap_script_step_sign_saved(),
			menu_ap_script_step_after_sign(), (int)r.s->finished,
			r.s->walk_failed_step, (int)r.s->stalled, r.frames);
		exit(1);
	}
	/* every WALKER-REAL r2 proof, on the real editor and the wire */
	assert(r.s->sign_reached);
	assert(r.s->sign_edit_seen && "the typed character was not observed");
	assert(r.s->sign_prompt_seen && r.prompt_shown
		   && "the keep / discard prompt was not shown and seen");
	assert(r.s->sign_save_seen && r.s->sign_done_issued);
	assert(strlen(line0) == 1 && "not exactly ONE typed character");
	assert(r.wire.sets == 1 && r.wire.closes == 1
		   && !strcmp(r.wire.order, "sc")
		   && "the wire is not one write, then one close");
	assert(r.wire.last_slot == 0 && r.wire.last_ch == line0[0]);
	/* CONTAINER-REOPEN: the sent close ends the visible sign window in both
	 * presentations; a stale id reopened the closed editor in player 1's
	 * pane on the next split join. */
	assert(p1()->visible_window == -1
		   && "the closed sign is still player 1's visible window");
	assert(screen_sign_saved_signature() == r.s->sign_edit_sig
		   && "the save is not the text the walker typed");
	/* no Discard, no clean Cancel, never the quick Done shortcut */
	assert(r.presses[IB_INVENTORY] == 2 && !r.presses[IB_GUI_QUICK_MOVE]
		   && !r.presses[IB_GUI_CLICK_ALT] && !r.presses[IB_HOME]);
	assert(r.presses[IB_GUI_CLICK] == 2 && "type + Done, nothing else");
	if(!split) assert(p1()->current_screen == &screen_ingame);
	printf("[leg, %s] PASS: typed \"%s\", prompt seen, Back kept it, Done "
		   "found by the editor's own rectangles (D %d R %d U %d L %d), one "
		   "save; step %d reached in %d frames\n",
		   name, line0, r.presses[IB_GUI_DOWN], r.presses[IB_GUI_RIGHT],
		   r.presses[IB_GUI_UP], r.presses[IB_GUI_LEFT], r.s->step, r.frames);
	rig_close(&r);
}
static void f_full_leg(void) { leg(false); }
static void s_split_leg(void) { leg(true); }

/* ---- W: the walk to Done from everywhere --------------------------------- */
/* Put the highlight on a place, then follow menu_ap_sign_done_button on the
 * real editor until it says Done is reached. Never a typed character, never a
 * line change, never more than the walker's own press budget. */
static void walk_from(struct rig* r, int page, int row, int col, int target,
					  const char* what) {
	struct sign_editor* e = &p1()->sign;
	if(page >= 0) {
		e->osk.page = page;
		osk_sign20_set(&e->osk, false);
		osk_sign20_set(&e->osk, !r->split);
		e->osk.page = page;
	}
	e->osk.row = row, e->osk.col = col;
	e->action_target = target;
	menu_autopilot_test_press(-1);
	rig_editor_frame(r); /* the editor settles its own state */
	if(target != 4 /* SIGN_TARGET_KEYS */) e->action_target = target;
	int presses = 0;
	for(;;) {
		struct menu_ap_observation obs;
		memset(&obs, 0, sizeof(obs));
		menu_autopilot_observe_sign(&obs);
		int b = menu_ap_sign_done_button(&obs);
		if(b == MENU_AP_SIGN_DONE_REACHED) break;
		if(b == MENU_AP_SIGN_DONE_BLIND || presses >= MENU_AP_SIGN_DONE_WALK_MAX) {
			fprintf(stderr, "FAIL [walk, %s] from %s (page %d row %d col %d): "
				"%s after %d presses; highlight on %s at (%d,%d %dx%d), Done "
				"at (%d,%d %dx%d)\n", r->split ? "split" : "full", what, page,
				row, col, b == MENU_AP_SIGN_DONE_BLIND ? "no focus model"
				: "Done not reached", presses, kind_name(obs.sign_focus_kind),
				obs.sign_focus_x, obs.sign_focus_y, obs.sign_focus_w,
				obs.sign_focus_h, obs.sign_done_x, obs.sign_done_y,
				obs.sign_done_w, obs.sign_done_h);
			exit(1);
		}
		menu_autopilot_test_press(b); /* as the walker issues it */
		rig_editor_frame(r);
		menu_autopilot_test_press(-1);
		rig_editor_frame(r);
		presses++;
	}
	assert(!r->wire.sets && !r->wire.closes && r->max_line == 0
		   && "a walk to Done typed, closed or changed the line");
	assert(e->action_target == 4 && "Done reached, but the highlight is not a key");
}
static void walk_everywhere(bool split) {
	struct rig r;
	rig_open(&r, split);
	rig_editor_frame(&r);
	static const int pages[] = {OSK_PAGE_UPPER, OSK_PAGE_LOWER, OSK_PAGE_NUM,
								OSK_PAGE_SYMBOLS};
	int walks = 0;
	for(unsigned p = 0; p < 4; p++) {
		for(int row = 0; row < 5; row++) {
			struct osk_state probe = p1()->sign.osk;
			probe.page = pages[p];
			osk_sign20_set(&probe, false);
			osk_sign20_set(&probe, !split);
			probe.page = pages[p];
			for(int col = 0; col < osk_sign_row_count_for(&probe, row); col++) {
				if(!osk_sign_key_enabled_for(&probe, row, col)) continue;
				walk_from(&r, pages[p], row, col, 4, "a key");
				walks++;
			}
		}
	}
	if(!split) { /* Prev line / Next line exist full screen only */
		walk_from(&r, OSK_PAGE_UPPER, 0, 0, 1 /* SIGN_TARGET_NEXT */, "Next line");
		walks++;
	}
	assert(walks > 100);
	printf("[walk, %s] PASS: Done reached from %d places within %d presses, "
		   "nothing typed\n", split ? "split" : "full", walks,
		   MENU_AP_SIGN_DONE_WALK_MAX);
	rig_close(&r);
}
static void w_full_walks(void) { walk_everywhere(false); }
static void w_split_walks(void) { walk_everywhere(true); }

/* ---- N: no editor, no model ---------------------------------------------- */
static void n_no_editor(void) {
	struct menu_ap_observation obs;
	memset(&obs, 0xFF, sizeof(obs));
	menu_autopilot_observe_sign(&obs);
	assert(obs.sign_focus_kind == MENU_AP_SIGN_FOCUS_NONE && !obs.sign_done_w
		   && !obs.sign_focus_w && obs.sign_text_sig == 0
		   && obs.sign_text_cells == -1 && !obs.sign_prompt_open);
	assert(menu_ap_sign_done_button(&obs) == MENU_AP_SIGN_DONE_BLIND);
	assert(menu_autopilot_classify_now() != MENU_AP_SCREEN_SIGN);
	puts("[no editor] PASS: no focus model is reported, the walk is blind");
}

static int only_argc;
static char** only_argv;
#define RUN(f) do { if(only_argc < 2 || !strcmp(only_argv[1], #f)) f(); } while(0)
int main(int argc, char** argv) {
	only_argc = argc, only_argv = argv;
	assert(svin_init());
	memset(&gstate, 0, sizeof(gstate));
	gstate.config_user.root = json_parse_string("{}");
	assert(gstate.config_user.root);
	world_create(&gstate.world);
	gstate.world_loaded = true;
	gstate.players[0].current_screen = &screen_ingame;
	gstate.players[0].visible_window = -1;
	RUN(n_no_editor);
	RUN(f_full_leg);
	RUN(s_split_leg);
	RUN(w_full_walks);
	RUN(w_split_walks);
	puts("PASS test_walker_sign_real");
	return 0;
}
