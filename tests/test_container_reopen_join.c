/* CONTAINER-REOPEN (fix012-1104, 2026-11-23): a container player 1 opened
 * and CLOSED in full screen must never come back in player 1's pane when
 * player 2 joins split; a container still OPEN at the join keeps the very same
 * window (no close, no new open) as player 1's pane, and its pane close ends it.
 *
 * Found by the SPLITMENU-PERF robot on the PC (merge/SPLITMENU-PERF-RESULT.md
 * finding 1): the full-screen close sent SRPC_WINDOW_CLOSE and switched the
 * screen, but gstate.players[0].visible_window kept the closed id; the split
 * pass (local_menu_host_frame: "desired = visible_window") then opened that
 * dead mirror as LOCAL_MENU_CONTAINER about 200 ms after the join.
 *
 * Beta: the client drops its open container in the same call that sends the
 * close [EntityClientPlayerMP.java:132-135 closeScreen(): Packet101, then
 * the inherited close; EntityPlayer.java:131-132 resets the open container
 * to the player's own inventory]. A join is not a close: nothing in Beta closes an
 * open GUI because another player appears, so the open window carries over
 * (screen_split_container_base, the existing presentation rebase).
 *
 * Shipping paths only: container_menu_step (the full-screen chest's own close
 * step), screen_split_container_base (the join-time rebase main.c calls) and
 * local_menu_host_frame (main.c's per-player split pass). Only
 * audio_menu_event is wrapped. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/container_menu.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/screen.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "platform/menu_sound.h"

void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) {
	(void)e;
	(void)now;
}

static struct server_rpc sent[16];
static size_t sent_count;
static bool send_fails;
static bool capture(void* user, struct server_rpc* call) {
	(void)user;
	if(send_fails) return false;
	assert(sent_count < sizeof(sent) / sizeof(*sent));
	sent[sent_count++] = *call;
	return true;
}
static size_t closes_sent(uint8_t window) {
	size_t n = 0;
	for(size_t k = 0; k < sent_count; k++)
		if(sent[k].type == SRPC_WINDOW_CLOSE && sent[k].payload.window_close.window == window)
			n++;
	return n;
}

static struct window_container inventory, chest;
static struct entity bodies[2];
static const struct container_slot slots[] = {
	{.x = 0, .y = 0, .slot = 0}, {.x = 36, .y = 0, .slot = 1}, {.x = 72, .y = 0, .slot = 27}};

/* Player 1 alone, full screen, the chest open as clin_show_window leaves it;
 * player 2 not joined yet. The chest holds 5 cobblestone in slot 0. */
static void rig(void) {
	for(unsigned p = 0; p < CLIENT_LOCAL_PLAYERS; p++) local_menu_host_reset(&gstate.players[p]);
	windowc_discard_pending_actions(&chest);
	inventory_clear(windowc_get_latest(&chest));
	windowc_get_latest(&chest)->items[0] = (struct item_data){.id = BLOCK_COBBLESTONE, .count = 5};
	memset(bodies, 0, sizeof(bodies));
	gstate.players[0] = (struct client_session){.current_screen = &screen_chest,
		.local_player = &bodies[0], .visible_window = WINDOWC_CHEST,
		.deferred_reopen_window = -1};
	gstate.players[0].windows[WINDOWC_INVENTORY] = &inventory;
	gstate.players[0].windows[WINDOWC_CHEST] = &chest;
	gstate.players[1] = (struct client_session){.local_player = &bodies[1],
		.visible_window = -1, .deferred_reopen_window = -1};
	gstate.paused = gstate.world_switch_pending = false;
	sent_count = 0;
	send_fails = false;
}

/* Player 2 joins: bound, gameplay ready, body present. */
static void join(void) {
	gstate.players[1].local_bound = true;
	gstate.players[1].local_gameplay_ready = true;
}

/* main.c's split pass for player 1 on an idle frame (nothing pressed). */
static bool pane_frame(const struct input_player_frame* frame) {
	return local_menu_host_frame(&gstate.players[0], 0, frame, 0, 0, 640, 240, .016F,
		capture, NULL);
}

static struct input_player_frame idle_frame(void) {
	struct input_player_frame frame = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int b = 0; b < IB_COUNT; b++) frame.glyphs[b] = -1;
	return frame;
}

/* The full-screen chest's own close (container_menu_update's step); the
 * screen then goes ingame, as container_menu_update does on true. */
static void full_screen_close(struct client_session* owner_hint) {
	struct container_menu menu = {0};
	container_menu_sort_layout(&menu, 640, 480, &chest);
	menu.sort_owner = owner_hint; /* NULL: a caller that never set it */
	assert(container_menu_step(&menu, slots, 3, 0, 0, &chest, WINDOWC_CHEST,
		&(struct container_input){.close = true}, .016F, capture, NULL));
	gstate.players[0].current_screen = &screen_ingame;
}

/* RED before the fix: the closed chest's id survived the close and the join's
 * first split frame opened it in player 1's pane. */
static void test_closed_full_screen_never_reopens_on_join(void) {
	struct client_session* const owners[] = {&gstate.players[0], NULL};
	for(unsigned k = 0; k < 2; k++) {
		rig();
		full_screen_close(owners[k]);
		assert(closes_sent(WINDOWC_CHEST) == 1 && sent_count == 1);
		if(gstate.players[0].visible_window != -1) {
			fprintf(stderr, "FAIL CONTAINER-REOPEN: after the full-screen close "
				"players[0].visible_window is still %d (sort_owner %s)\n",
				gstate.players[0].visible_window, owners[k] ? "set" : "unset");
			/* go on: the join below shows what the stale id does */
		}
		join();
		struct input_player_frame frame = idle_frame();
		for(int f = 0; f < 3; f++) {
			assert(!pane_frame(&frame));
			if(local_menu_host_active(&gstate.players[0])) {
				fprintf(stderr, "FAIL CONTAINER-REOPEN: the closed chest reopened "
					"in player 1's pane on the join (mode %d window %u)\n",
					(int)gstate.players[0].menu_host.mode,
					(unsigned)gstate.players[0].menu_host.window);
				exit(1);
			}
		}
		assert(gstate.players[0].visible_window == -1);
		/* nothing more on the wire, the chest mirror and its items untouched */
		assert(sent_count == 1);
		assert(gstate.players[0].windows[WINDOWC_CHEST] == &chest);
		assert(windowc_get_latest(&chest)->items[0].count == 5);
	}
	puts("PASS closed in full screen: one close, visible window cleared (with or "
		 "without sort_owner), no pane menu on the join, nothing more sent");
}

/* Online (a real Beta server): the same close step drops the window, so a
 * later terrain-hold teleport (client_interface.c, CRPC_PLAYER_POS) no longer
 * sends a second Packet101 for the already-closed id. The Beta close itself
 * is unchanged: one close, cursor cleared, the mirror kept for a late resync. */
static void test_remote_close_drops_window(void) {
	rig();
	gstate.remote_session = true;
	full_screen_close(&gstate.players[0]);
	gstate.remote_session = false;
	assert(closes_sent(WINDOWC_CHEST) == 1 && sent_count == 1);
	assert(gstate.players[0].visible_window == -1);
	assert(gstate.players[0].windows[WINDOWC_CHEST] == &chest);
	puts("PASS online close: one Packet101, visible window cleared, mirror kept");
}

/* A refused close never happened: the chest stays the open window. */
static void test_refused_close_keeps_window(void) {
	rig();
	send_fails = true;
	struct container_menu menu = {0};
	container_menu_sort_layout(&menu, 640, 480, &chest);
	menu.sort_owner = &gstate.players[0];
	assert(!container_menu_step(&menu, slots, 3, 0, 0, &chest, WINDOWC_CHEST,
		&(struct container_input){.close = true}, .016F, capture, NULL));
	assert(menu.send_failed && !sent_count);
	assert(gstate.players[0].visible_window == WINDOWC_CHEST);
	puts("PASS refused close: the chest stays player 1's open window");
}

/* The id names a NEWER container (an OPEN replaced the mirror at the same
 * id): a late close of the old identity must not hide the new one. */
static void test_close_of_old_identity_keeps_new_window(void) {
	rig();
	struct window_container newer;
	assert(windowc_create(&newer, WINDOW_TYPE_CHEST, 63));
	gstate.players[0].windows[WINDOWC_CHEST] = &newer;
	full_screen_close(&gstate.players[0]);
	assert(closes_sent(WINDOWC_CHEST) == 1);
	assert(gstate.players[0].visible_window == WINDOWC_CHEST);
	gstate.players[0].windows[WINDOWC_CHEST] = &chest;
	windowc_destroy(&newer);
	puts("PASS identity: a close for an older container at the same id keeps the newer one");
}

/* Still OPEN at the join: the same window (identity, generation, items, held
 * stack) becomes player 1's pane; nothing is closed or opened on the wire.
 * Closing the pane then sends exactly one close and the window stays gone. */
static void test_open_at_join_carries_over_then_closes_once(void) {
	rig();
	struct inventory* items = windowc_get_latest(&chest);
	items->picked_item = (struct item_data){.id = BLOCK_DIRT, .count = 3};
	uint32_t generation = chest.generation;
	join();
	assert(lworld_admit_gameplay());
	assert(screen_split_container_base(WINDOWC_CHEST, 640, 240));
	struct client_session* p1 = &gstate.players[0];
	assert(local_menu_host_active(p1) && p1->menu_host.mode == LOCAL_MENU_CONTAINER);
	assert(p1->menu_host.window == WINDOWC_CHEST && p1->menu_host.window_identity == &chest);
	assert(p1->visible_window == WINDOWC_CHEST && p1->current_screen == &screen_ingame);
	assert(chest.generation == generation && items->items[0].count == 5
		   && items->picked_item.count == 3);
	assert(!sent_count);
	struct input_player_frame frame = idle_frame();
	assert(pane_frame(&frame) && local_menu_host_active(p1) && !sent_count);
	/* Close in the pane. The held stack is first returned by an ordinary
	 * click (the existing safe close), acknowledged, then the close goes. */
	frame.pressed[IB_INVENTORY] = true;
	assert(pane_frame(&frame));
	frame.pressed[IB_INVENTORY] = false;
	for(int f = 0; f < 8 && !closes_sent(WINDOWC_CHEST); f++) {
		for(size_t k = 0; k < sent_count; k++)
			if(sent[k].type == SRPC_WINDOW_CLICK)
				windowc_action_apply_result(&chest, sent[k].payload.window_click.action_id, true);
		(void)pane_frame(&frame);
	}
	assert(closes_sent(WINDOWC_CHEST) == 1);
	assert(p1->visible_window == -1 && !local_menu_host_active(p1));
	items = windowc_get_latest(&chest); /* the return click layered a new snapshot */
	assert(!items->picked_item.id);
	size_t before = sent_count;
	for(int f = 0; f < 3; f++) assert(!pane_frame(&frame));
	assert(!local_menu_host_active(p1) && sent_count == before);
	puts("PASS open at join: same window carried into the pane with no wire traffic; "
		 "its pane close sends one close and it never comes back");
}

int main(void) {
	blocks_init();
	items_init();
	gstate.world_loaded = true;
	assert(windowc_create(&inventory, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	assert(windowc_create(&chest, WINDOW_TYPE_CHEST, 63));
	test_closed_full_screen_never_reopens_on_join();
	test_remote_close_drops_window();
	test_refused_close_keeps_window();
	test_close_of_old_identity_keeps_new_window();
	test_open_at_join_carries_over_then_closes_once();
	for(unsigned p = 0; p < CLIENT_LOCAL_PLAYERS; p++) {
		local_menu_host_reset(&gstate.players[p]);
		memset(gstate.players[p].windows, 0, sizeof(gstate.players[p].windows));
	}
	windowc_destroy(&chest);
	windowc_destroy(&inventory);
	puts("PASS test_container_reopen_join");
	return 0;
}
