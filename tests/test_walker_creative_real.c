/* WALKER-CREATIVE -- the menus_dwell WALKER's inventory step in a CREATIVE
 * world, driving the REAL in-game screen and the REAL full-screen Creative
 * picker (screen_ingame.c + screen_creative_picker.c), end to end.
 *
 * Why this exists: on the real Wii (integ-1122 batch 2, run wii/b2_eacr,
 * merge/INTEG-1122-WII-B2.md 3.2) menus_dwell_creative stopped at walker step
 * 60 (STEP_WAIT_INVENTORY): in a Creative world the inventory button opens
 * the Creative item picker (design B), and the walker waited only for the
 * survival inventory screen, timed out after WAIT_MENU and abandoned. The
 * walker's model test (test_menu_autopilot_script) stayed green because its
 * model opened the survival inventory in every world.
 *
 * This test has NO model of either screen. It runs production's armed walker
 * (menu_autopilot_arm + menu_autopilot_frame_tick: its own classification and
 * observations) against:
 *   screen_ingame.update   the inventory button -> screen_set(picker), as
 *                          on the console (config_creative = a Creative world);
 *   screen_creative_picker the shipping full-screen picker (640x480), its
 *                          input through production's walker bridge
 *                          (menu_autopilot_player_frame);
 *   the server half        every SRPC the picker sends goes to the REAL give
 *                          handler (server_creative_handle_give) on a creative
 *                          server inventory, whose replies reach window 0
 *                          through the REAL client_session_window_reply.
 * Nothing here writes a button into a frame: a press exists only as the
 * walker's output (input_pressed -> menu_autopilot_force_button; the picker's
 * frame from menu_autopilot_player_frame).
 *
 * Cases:
 *   C  the Creative leg: the picker opens and is OBSERVED open, one tab
 *      switch, ONE Take that lands in window 0, the Inventory tab, the armour
 *      column focused, Close back to the game; the walker continues to the
 *      container legs (RED on the tip: abandoned at step 60).
 *   S  a Survival run (target_creative=false) that meets the picker fails at
 *      once, by name, at STEP_WAIT_INVENTORY (never a pass).
 *   V  a Creative run whose button opens the survival inventory fails at once,
 *      by name, at STEP_WAIT_INVENTORY.
 *   F  a full inventory (no free slot for the Take): a named failure at the
 *      Take gate, nothing sent.
 *   L  a Take the server never answers: a named failure at the bounded
 *      Take wait.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "game/menu_autopilot.h"
#include "game/menu_autopilot_script.h"
#include "item/inventory.h"
#include "item/items.h"
#include "item/window_container.h"
#include "network/client_interface.h"
#include "network/inventory_logic.h"
#include "network/server_creative.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/menu_sound.h"
#include "platform/time.h"

/* menu_autopilot.c's test seams (CAVEWII_CLIENT_INTERFACE_TEST). */
struct menu_ap_state* menu_autopilot_test_state(void);
void menu_autopilot_test_press(int button);
void menu_autopilot_test_disarm(void);

#define DT (1.0F / 60.0F)
/* The leg is 4 dwells of 3 s plus a dozen presses; 60 s is a stall. */
#define FRAME_BUDGET (60 * 60)

/* The ordinal the walker hands over to after the inventory step: the first
 * container leg (STEP_FURNACE_AIM). On the tip (before WALKER-CREATIVE) the
 * accessor does not exist; its ordinal there is 77 (the hand count in
 * tools/wii_telemetry_server.py: inventory 59..76, containers 77..). */
#ifdef MENU_AP_CPK_WALK_MAX
#define AFTER_INVENTORY menu_ap_script_step_after_creative()
#define WAIT_INVENTORY menu_ap_script_step_wait_inventory()
#else
#define AFTER_INVENTORY 77
#define WAIT_INVENTORY 60
#endif

/* ---- doubles ------------------------------------------------------------ */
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
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	*x = *y = *angle = 0;
	return false;
}
void __wrap_input_pointer_enable(bool e) { (void)e; }
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) {
	(void)e, (void)now;
}
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	(void)player;
	*f = (struct input_player_frame) {.connected = true,
									  .category = INPUT_CAT_NUNCHUK};
}

/* ---- the server half ----------------------------------------------------- */
static struct server_local server;
struct wire {
	unsigned gives, closes, clicks, other;
	bool answer; /* false: the server swallows every give (case L) */
};
static struct wire* wire_now;
/* The server inventory's replies go straight to the client's window 0
 * through production's reply handler, as the local server's queue does. */
static void server_reply(const struct client_rpc* call, void* user) {
	(void)user;
	(void)client_session_window_reply(&gstate.players[0], call);
}
static void wire_take(struct server_rpc* rpc, void* user) {
	struct wire* w = user;
	switch(rpc->type) {
		case SRPC_CREATIVE_GIVE:
			w->gives++;
			if(w->answer)
				server_creative_handle_give(&server, rpc);
			break;
		case SRPC_WINDOW_CLOSE: w->closes++; break;
		case SRPC_WINDOW_CLICK: w->clicks++; break;
		default: w->other++; break;
	}
}

/* ---- the rig ------------------------------------------------------------ */
struct rig {
	struct window_container inv;
	struct wire wire;
	struct menu_ap_state* s;
	int frames;
	bool picker_seen; /* the REAL picker was player 1's screen */
};

static struct client_session* p1(void) { return &gstate.players[0]; }

static void rig_open(struct rig* r, bool world_creative, bool target_creative,
					 bool full_inventory) {
	memset(r, 0, sizeof(*r));
	r->wire.answer = true;
	wire_now = &r->wire;
	gstate.config_creative = world_creative;
	gstate.remote_session = false;
	server.creative_mode = world_creative;
	assert(inventory_create(&server.player.inventory, &inventory_logic_player,
							&server, &server.player, INVENTORY_SIZE, 0, 0, 0));
	server.player.active_inventory = &server.player.inventory;
	server.player.inventory.reply = server_reply;
	assert(windowc_create(&r->inv, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	if(full_inventory) {
		struct item_data dirt = {.id = BLOCK_DIRT, .count = 1};
		for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++) {
			inventory_set_slot(&server.player.inventory, k, dirt);
			inventory_set_slot(windowc_get_latest(&r->inv), k, dirt);
		}
	}
	struct client_session* s = p1();
	s->windows[WINDOWC_INVENTORY] = &r->inv;
	s->visible_window = -1;
	s->local_generation++;
	s->current_screen = &screen_ingame;
	assert(menu_autopilot_classify_now() == MENU_AP_SCREEN_INGAME);
	assert(!input_player_frame(0) && "this rig pairs no controller");
	menu_autopilot_arm(target_creative);
	r->s = menu_autopilot_test_state();
	r->s->step = r->s->max_step = menu_ap_script_step_after_sign();
	gstate.stats.dt = DT;
}

static void rig_close(struct rig* r) {
	struct client_session* s = p1();
	menu_autopilot_test_disarm();
	s->current_screen = &screen_ingame;
	s->windows[WINDOWC_INVENTORY] = NULL;
	s->visible_window = -1;
	windowc_destroy(&r->inv);
	struct wire rest = {0};
	svin_rpc_flush_pending();
	svin_process_messages(wire_take, &rest, false);
	inventory_destroy(&server.player.inventory, &server.player);
	gstate.config_creative = false;
}

/* One production frame: the walker ticks on what the screen shows now, the
 * screen then reads the walker's press, then the server answers. */
static void rig_frame(struct rig* r) {
	menu_autopilot_frame_tick();
	struct screen* cur = p1()->current_screen;
	if(cur && cur->update)
		cur->update(cur, DT);
	if(p1()->current_screen == &screen_creative_picker)
		r->picker_seen = true;
	svin_rpc_flush_pending();
	svin_process_messages(wire_take, &r->wire, false);
	r->frames++;
}

static void run(struct rig* r) {
	while(r->frames < FRAME_BUDGET && !r->s->finished
		  && r->s->step != AFTER_INVENTORY)
		rig_frame(r);
}

static int count_window(struct window_container* wc, int id) {
	int n = 0;
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++) {
		struct item_data cur;
		if(inventory_get_slot(windowc_get_latest(wc), k, &cur) && item_get(&cur)
		   && cur.id == id)
			n++;
	}
	return n;
}

/* ---- C: the Creative leg on the real picker ------------------------------ */
static void c_creative_leg(void) {
	struct rig r;
	rig_open(&r, true, true, false);
	run(&r);
	bool ok = !r.s->finished && r.s->step == AFTER_INVENTORY
		&& p1()->current_screen == &screen_ingame;
	if(!ok) {
		fprintf(stderr,
			"FAIL [creative leg] the walker did not walk the REAL Creative "
			"picker: walker step %d (wait-inventory %d, after %d), max %d, "
			"finished %d, walk_failed_step %d, map_fail %d, stalled %d; "
			"screen %s (picker seen %d); gives %u, closes %u, frames %d\n",
			r.s->step, WAIT_INVENTORY, AFTER_INVENTORY, r.s->max_step,
			(int)r.s->finished, r.s->walk_failed_step, r.s->map_fail,
			(int)r.s->stalled,
			p1()->current_screen == &screen_creative_picker ? "creative picker"
			: p1()->current_screen == &screen_ingame		? "in-game"
															: "other",
			(int)r.picker_seen, r.wire.gives, r.wire.closes, r.frames);
#ifdef MENU_AP_CPK_WALK_MAX
		struct menu_ap_observation o;
		memset(&o, 0, sizeof(o));
		menu_autopilot_observe_picker(&o);
		fprintf(stderr,
			"  picker now: tab %d/%d cell %d item %d slot %d (%d,%d w%d) "
			"armour (%d,%d %dx%d) takes %u take_id %d free %d item_slots %d "
			"take_slots %d\n",
			o.picker_tab, o.picker_tabs, o.picker_cell, o.picker_item,
			o.picker_slot, o.picker_slot_x, o.picker_slot_y, o.picker_slot_w,
			o.picker_armour_x, o.picker_armour_y, o.picker_armour_w,
			o.picker_armour_h, o.picker_takes, o.picker_take_id,
			o.picker_free_slots, o.picker_item_slots, o.picker_take_slots);
#endif
		exit(1);
	}
#ifdef MENU_AP_CPK_WALK_MAX
	assert(r.picker_seen);
	assert(r.s->cpk_tab_seen && "no tab switch was observed");
	assert(r.s->cpk_take_seen && "the Take was not observed in window 0");
	assert(r.s->cpk_armour_seen && "the armour column was never focused");
	assert(r.s->cpk_leg_done);
	assert(r.s->max_step >= menu_ap_script_step_creative_last());
	/* exactly ONE give on the wire, and it is in BOTH halves of window 0 */
	assert(r.wire.gives == 1 && "not exactly one Take");
	int id = r.s->cpk_take_item;
	assert(id > 0 && count_window(&r.inv, id) == 1);
	struct item_data got;
	size_t on_server = 0;
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
		on_server += inventory_get_slot(&server.player.inventory, k, &got)
			&& item_get(&got) && got.id == id;
	assert(on_server == 1);
	/* the Inventory tab was used (focus moves only), so the close went out
	 * as the survival inventory's: one close, no slot click at all */
	assert(r.wire.closes == 1 && r.wire.clicks == 0 && "a slot was clicked");
#endif
	printf("[creative leg] PASS: picker observed, tab switched, one Take "
		   "landed in window 0, armour focused, closed; step %d in %d frames "
		   "(gives %u, closes %u)\n",
		   r.s->step, r.frames, r.wire.gives, r.wire.closes);
	rig_close(&r);
}

#ifdef MENU_AP_CPK_WALK_MAX
static void expect_named_fail(struct rig* r, int step, const char* what) {
	run(r);
	if(!r->s->finished || r->s->walk_failed_step != step
	   || r->s->max_step >= AFTER_INVENTORY) {
		fprintf(stderr,
			"FAIL [%s] expected a named failure at step %d: step %d, finished "
			"%d, walk_failed_step %d, max %d, frames %d\n",
			what, step, r->s->step, (int)r->s->finished,
			r->s->walk_failed_step, r->s->max_step, r->frames);
		exit(1);
	}
	printf("[%s] PASS: named failure at step %d after %d frames (gives %u)\n",
		   what, step, r->frames, r->wire.gives);
}

/* ---- S: a Survival run that meets the picker ----------------------------- */
static void s_survival_meets_picker(void) {
	struct rig r;
	rig_open(&r, /*world*/ true, /*target*/ false, false);
	expect_named_fail(&r, menu_ap_script_step_wait_inventory(),
					  "survival run, picker opened");
	assert(r.frames < 10 && "not an immediate failure");
	rig_close(&r);
}

/* ---- V: a Creative run that meets the survival inventory ----------------- */
static void v_creative_meets_inventory(void) {
	struct rig r;
	rig_open(&r, /*world*/ false, /*target*/ true, false);
	expect_named_fail(&r, menu_ap_script_step_wait_inventory(),
					  "creative run, survival inventory opened");
	assert(r.frames < 10 && "not an immediate failure");
	rig_close(&r);
}

/* ---- F: no free slot for the Take ---------------------------------------- */
static void f_full_inventory(void) {
	struct rig r;
	rig_open(&r, true, true, /*full*/ true);
	/* STEP_CPK_TAKE: the 5th step of the leg (DWELL, TAB, WAIT_TAB, TAB_DWELL, TAKE) */
	expect_named_fail(&r, menu_ap_script_step_creative_first() + 4,
					  "full inventory, Take refused");
	assert(r.wire.gives == 0 && "a Take went out with no free slot");
	rig_close(&r);
}

/* ---- L: the server never answers the Take -------------------------------- */
static void l_take_lost(void) {
	struct rig r;
	rig_open(&r, true, true, false);
	r.wire.answer = false;
	/* STEP_CPK_WAIT_TAKE, the 6th */
	expect_named_fail(&r, menu_ap_script_step_creative_first() + 5,
					  "Take never landed");
	assert(r.wire.gives == 1);
	rig_close(&r);
}
#endif

static int only_argc;
static char** only_argv;
#define RUN(f) do { if(only_argc < 2 || !strcmp(only_argv[1], #f)) f(); } while(0)
int main(int argc, char** argv) {
	only_argc = argc, only_argv = argv;
	blocks_init();
	items_init();
	assert(svin_init());
	assert(clin_init());
	memset(&gstate, 0, sizeof(gstate));
	gstate.config_user.root = json_parse_string("{}");
	assert(gstate.config_user.root);
	world_create(&gstate.world);
	gstate.world_loaded = true;
	gstate.players[0].current_screen = &screen_ingame;
	gstate.players[0].visible_window = -1;
	RUN(c_creative_leg);
#ifdef MENU_AP_CPK_WALK_MAX
	/* the same leg again: the picker reopens on the tab it was closed on
	 * (the Inventory tab), as a second open in one boot would */
	RUN(c_creative_leg);
	RUN(s_survival_meets_picker);
	RUN(v_creative_meets_inventory);
	RUN(f_full_inventory);
	RUN(l_take_lost);
#endif
	puts("PASS test_walker_creative_real");
	return 0;
}
