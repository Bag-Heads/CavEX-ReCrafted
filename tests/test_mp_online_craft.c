/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later.
 *
 * Milestone 2 #94: Online One-Press "Can make now" Crafting.
 *
 * Verifies the Beta 1.7.3 protocol 14 (Packet102WindowClick +
 * Packet106Transaction) lockstep 1-click-in-flight sequencer, server
 * correction handling, partial-craft cursor/grid recovery, window instance
 * identity, ACK timeouts, and mid-craft UI input lock across both vanilla
 * Beta 1.7.3 and mc173-server behaviors:
 *   1. 2x2 inventory one-press craft (1 log -> 4 planks, 2 planks -> 4 sticks
 *      both with remainder return and exact stack C == k)
 *   2. 3x3 workbench one-press craft (wooden pickaxe multi-source + cake on
 *      both vanilla Beta container-item return and mc173 empty-grid server)
 *   3. NACK + server correction + partial-craft recovery (vanilla 0x68 +
 *      0x67(-1,-1), mc173 0x67-only without 0x68, and recovery-NACK cap)
 *   4. External server slot mutation mid-craft (grid mutation + source slot
 *      occupied -> aborts before stale click, recovers cursor without swapping
 *      and shift-clicks grid back)
 *   5. Stale window / close / replace (instance_id) / disconnect / ACK timeout
 *      + windowc_expire_unanswered guard
 *   6. Mid-craft UI input lock in recipe_station_step (PAGE_SWAP, pointer slot
 *      hover, manual clicks/drops blocked; Close defers cleanly)
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/container_compact.h"
#include "game/gui/recipe_browser.h"
#include "item/inventory.h"
#include "item/inventory_click.h"
#include "item/inventory_sort.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/client_interface.h"
#include "item/window_container.h"
#include "network/inventory_crafting.h"
#include "network/server_interface.h"
#include "network/server_remote.h"
#include "platform/input.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "world.h"

/* ---------------------------------------------------------------- helpers -- */

struct click_log {
	struct server_rpc rpcs[64];
	size_t count;
	size_t window_clicks;
	size_t txn_acks;
	size_t closes;
	size_t drops;
	size_t local_crafts;
	bool refuse_sends;
};

static bool log_send(void* user, struct server_rpc* rpc) {
	struct click_log* log = user;
	if(log->refuse_sends) return false;
	assert(log->count < sizeof(log->rpcs) / sizeof(log->rpcs[0]));
	log->rpcs[log->count++] = *rpc;
	if(rpc->type == SRPC_WINDOW_CLICK) log->window_clicks++;
	else if(rpc->type == SRPC_WINDOW_TRANSACTION) log->txn_acks++;
	else if(rpc->type == SRPC_WINDOW_CLOSE) log->closes++;
	else if(rpc->type == SRPC_WINDOW_DROP) log->drops++;
	else if(rpc->type == SRPC_RECIPE_CRAFT) log->local_crafts++;
	return true;
}

static const struct server_rpc* last_click(const struct click_log* log) {
	for(size_t i = log->count; i > 0; i--)
		if(log->rpcs[i - 1].type == SRPC_WINDOW_CLICK)
			return &log->rpcs[i - 1];
	return NULL;
}

static bool stack_eq(struct item_data a, struct item_data b) {
	return a.id == b.id
		&& (!a.id || (a.count == b.count && a.durability == b.durability));
}

static uint16_t find_shaped_recipe(uint16_t result_id) {
	for(size_t n = 0; n < array_recipe_size(recipes_crafting); n++) {
		const struct recipe* r = array_recipe_cget(recipes_crafting, n);
		if(r->result.id == result_id) return (uint16_t)n;
	}
	assert(!"shaped recipe not found");
	return RECIPE_CRAFT_INDEX_NONE;
}

static unsigned count_player_items(const struct inventory* inv, enum window_type type,
	uint16_t id) {
	size_t main = type == WINDOW_TYPE_WORKBENCH ? CRAFTING_SLOT_MAIN
												: INVENTORY_SLOT_MAIN;
	unsigned total = 0;
	for(size_t k = main; k < main + 36 && k < inv->capacity; k++)
		if(inv->items[k].id == id) total += inv->items[k].count;
	return total;
}

static bool grid_is_empty(const struct inventory* inv, enum window_type type) {
	size_t grid = type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
	if(inv->items[0].id != 0) return false;
	for(size_t k = 1; k <= grid; k++)
		if(inv->items[k].id != 0) return false;
	return true;
}

static void send_ack(struct client_session* s, uint8_t window,
	uint16_t action_id, bool accepted) {
	struct client_rpc reply = {
		.type = CRPC_WINDOW_TRANSACTION,
		.payload.window_transaction = {
			.window = window,
			.action_id = action_id,
			.accepted = accepted,
		},
	};
	assert(client_session_window_reply(s, &reply));
}

static void send_set_slot(struct client_session* s, uint8_t window,
	uint8_t slot, struct item_data item) {
	struct client_rpc reply = {
		.type = CRPC_INVENTORY_SLOT,
		.payload.inventory_slot = {
			.window = window,
			.slot = slot,
			.item = item,
		},
	};
	assert(client_session_window_reply(s, &reply));
}

static void send_window_items(struct client_session* s, uint8_t window,
	const struct inventory* src) {
	struct client_rpc reply = {
		.type = CRPC_WINDOW_ITEMS,
		.payload.window_items = {
			.window = window,
			.count = (uint16_t)src->capacity,
		},
	};
	for(size_t k = 0; k < src->capacity; k++)
		reply.payload.window_items.items[k] = src->items[k];
	assert(client_session_window_reply(s, &reply));
}

/* Miniature server-side container mirror so multi-click tests verify real
 * Beta 1.7.3 Packet102 expected-stack matching end-to-end. */
struct mock_server {
	struct inventory inv;
	enum window_type type;
	uint8_t window;
	bool mc173_no_containers; /* true = mc173 consumes grid without leaving buckets */
};

static void mock_server_init(struct mock_server* srv, enum window_type type,
	uint8_t window, bool mc173_no_containers) {
	size_t cap = type == WINDOW_TYPE_WORKBENCH ? CRAFTING_SIZE : INVENTORY_SIZE;
	memset(srv, 0, sizeof(*srv));
	assert(inventory_create(&srv->inv, NULL, NULL, NULL, cap, 0, 0, 0));
	srv->type = type;
	srv->window = window;
	srv->mc173_no_containers = mc173_no_containers;
}

static void mock_server_destroy(struct mock_server* srv) {
	inventory_destroy(&srv->inv, NULL);
}

static void mock_server_sync_initial(struct mock_server* srv,
	struct client_session* s) {
	send_window_items(s, srv->window, &srv->inv);
	send_set_slot(s, srv->window, SPECIAL_SLOT_PICKED_ITEM, srv->inv.picked_item);
}

/* Independent Beta 1.7.3 Container.func_27280_a (slotClick) server oracle.
 * Audit 2026-12-04 §2: never calls client's inventory_click_predict() so any
 * divergence between client prediction and Beta 1.7.3 server rules causes a
 * real Packet102 expected-stack mismatch. */
static bool mock_can_stack(struct item_data a, struct item_data b) {
	if(!a.id || a.id != b.id)
		return false;
	struct item* def = item_get(&a);
	if(!def || def->max_stack <= 1)
		return false;
	return !def->has_subtypes || a.durability == b.durability;
}

static uint8_t mock_max_stack(struct item_data it) {
	struct item* def = item_get(&it);
	return (def && def->max_stack > 0) ? def->max_stack : 64;
}

static void mock_recompute_craft_output(struct mock_server* srv) {
	size_t grid_n = srv->type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
	struct item_data grid[9] = {{0}};
	bool empty[9];
	memset(empty, true, sizeof(empty));
	for(size_t k = 0; k < grid_n; k++) {
		size_t idx = (grid_n == 4) ? (k + k / 2) : k;
		if(srv->inv.items[k + 1].id != 0 && srv->inv.items[k + 1].count > 0) {
			grid[idx] = srv->inv.items[k + 1];
			empty[idx] = false;
		}
	}
	struct item_data res = {0};
	if(recipe_match(recipes_crafting, grid, empty, &res)
	   || recipe_match_shapeless(recipes_crafting_shapeless, grid, empty, &res))
		srv->inv.items[0] = res;
	else
		srv->inv.items[0] = (struct item_data){0};
}

static struct item_data mock_server_apply_beta_click(struct mock_server* srv,
	size_t slot, bool right, bool quick) {
	assert(slot < srv->inv.capacity);
	struct item_data prev = srv->inv.items[slot];
	struct item_data* cell = &srv->inv.items[slot];
	struct item_data* cur = &srv->inv.picked_item;
	size_t grid_n = srv->type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
	size_t main_start = srv->type == WINDOW_TYPE_WORKBENCH
		? CRAFTING_SLOT_MAIN : INVENTORY_SLOT_MAIN;
	size_t hotbar_start = main_start + 27;

	/* Quick-move (shift-click): Beta Container.func_27280_a +
	 * ContainerPlayer.java:65-95 / ContainerWorkbench.java:60-90.
	 * - slot < main_start (craft output, grid, or armor 5..8) -> [main_start..main_start+36)
	 *   (reverse order when slot == 0, matching ContainerPlayer:72 / ContainerWorkbench:67).
	 * - main -> hotbar; hotbar -> main.
	 * - Returns {0} if nothing moved (ContainerPlayer:87-89, ContainerWorkbench:82-84).
	 * - On craft output slot == 0, consumes grid ingredients and repeats while
	 *   output refills and shrinks (Container.java:106-108). */
	if(quick) {
		if(!cell->id)
			return (struct item_data){0};
		bool is_craft_out = (slot == 0)
			&& (srv->type == WINDOW_TYPE_INVENTORY || srv->type == WINDOW_TYPE_WORKBENCH);
		size_t dst_lo, dst_hi;
		bool reverse = is_craft_out;
		if(slot < main_start) {
			dst_lo = main_start;
			dst_hi = main_start + 36;
		} else if(slot < hotbar_start) {
			dst_lo = hotbar_start;
			dst_hi = main_start + 36;
		} else {
			dst_lo = main_start;
			dst_hi = hotbar_start;
		}
		bool any_moved = false;
		for(;;) {
			if(!cell->id)
				break;
			uint8_t before_count = cell->count;
			uint8_t lim = mock_max_stack(*cell);
			/* Merge into existing stacks first, then empty slots. */
			for(size_t n = 0; n < dst_hi - dst_lo && cell->count > 0; n++) {
				size_t k = reverse ? (dst_hi - 1 - n) : (dst_lo + n);
				if(mock_can_stack(srv->inv.items[k], *cell)
				   && srv->inv.items[k].count < lim) {
					uint8_t add = (uint8_t)(lim - srv->inv.items[k].count);
					if(add > cell->count)
						add = cell->count;
					srv->inv.items[k].count += add;
					cell->count -= add;
				}
			}
			for(size_t n = 0; n < dst_hi - dst_lo && cell->count > 0; n++) {
				size_t k = reverse ? (dst_hi - 1 - n) : (dst_lo + n);
				if(srv->inv.items[k].id == 0) {
					srv->inv.items[k] = *cell;
					cell->count = 0;
				}
			}
			if(cell->count == before_count)
				break;
			any_moved = true;
			if(cell->count == 0)
				*cell = (struct item_data){0};
			if(is_craft_out) {
				for(size_t g = 1; g <= grid_n; g++) {
					if(!srv->inv.items[g].id)
						continue;
					struct item* def = item_get(&srv->inv.items[g]);
					if(srv->inv.items[g].count > 1)
						srv->inv.items[g].count--;
					else
						srv->inv.items[g] = (struct item_data){0};
					if(def && def->container_item)
						srv->inv.items[g] = (struct item_data){
							.id = def->container_item, .count = 1};
				}
				mock_recompute_craft_output(srv);
				if(!cell->id || cell->count >= before_count)
					break;
			} else {
				if(slot <= grid_n)
					mock_recompute_craft_output(srv);
				break;
			}
		}
		return any_moved ? prev : (struct item_data){0};
	}

	/* Crafting output slot 0: collect whole result onto empty or compatible cursor */
	if(slot == 0 && (srv->type == WINDOW_TYPE_INVENTORY
					 || srv->type == WINDOW_TYPE_WORKBENCH)) {
		if(!cell->id)
			return (struct item_data){0};
		uint8_t lim = mock_max_stack(*cell);
		if(cur->id == 0) {
			*cur = *cell;
		} else if(mock_can_stack(*cur, *cell) && cur->count + cell->count <= lim) {
			cur->count += cell->count;
		} else {
			return prev;
		}
		for(size_t g = 1; g <= grid_n; g++) {
			if(!srv->inv.items[g].id)
				continue;
			struct item* def = item_get(&srv->inv.items[g]);
			if(srv->inv.items[g].count > 1)
				srv->inv.items[g].count--;
			else
				srv->inv.items[g] = (struct item_data){0};
			if(def && def->container_item)
				srv->inv.items[g] = (struct item_data){
					.id = def->container_item, .count = 1};
		}
		mock_recompute_craft_output(srv);
		return prev;
	}

	/* Normal slot left/right click (Beta Container.func_27280_a) */
	if(!cell->id) {
		if(cur->id) {
			uint8_t put = right ? 1 : cur->count;
			*cell = *cur;
			cell->count = put;
			cur->count -= put;
			if(cur->count == 0)
				*cur = (struct item_data){0};
		}
	} else if(!cur->id) {
		uint8_t take = right ? (uint8_t)((cell->count + 1) / 2) : cell->count;
		*cur = *cell;
		cur->count = take;
		cell->count -= take;
		if(cell->count == 0)
			*cell = (struct item_data){0};
	} else if(cell->id == cur->id
			  && (!item_get(cell) || !item_get(cell)->has_subtypes
				  || cell->durability == cur->durability)) {
		/* Beta Container.java:148-164: same item type/meta merges up to
		 * max_stack (0 space for max_stack == 1 -> no-op, never swaps). */
		uint8_t lim = mock_max_stack(*cell);
		if(cell->count < lim) {
			uint8_t want = right ? 1 : cur->count;
			uint8_t space = (uint8_t)(lim - cell->count);
			uint8_t move = want < space ? want : space;
			cell->count += move;
			cur->count -= move;
			if(cur->count == 0)
				*cur = (struct item_data){0};
		}
	} else {
		struct item_data tmp = *cell;
		*cell = *cur;
		*cur = tmp;
	}

	if(slot >= 1 && slot <= grid_n)
		mock_recompute_craft_output(srv);
	return prev;
}

/* Process one SRPC_WINDOW_CLICK against the authoritative mock server and emit
 * the matching Packet106 + SetSlot replies back into `s`. */
static bool mock_server_handle_click(struct mock_server* srv,
	struct client_session* s, const struct server_rpc* rpc) {
	assert(rpc->type == SRPC_WINDOW_CLICK);
	assert(rpc->payload.window_click.window == srv->window);
	size_t slot = rpc->payload.window_click.slot;
	bool right = rpc->payload.window_click.right_click;
	bool quick = rpc->payload.window_click.quick_move;
	uint16_t action_id = rpc->payload.window_click.action_id;

	struct item_data server_ret = mock_server_apply_beta_click(srv, slot, right, quick);
	bool accepted = stack_eq(server_ret, rpc->payload.window_click.expected);
	if(!accepted) {
		fprintf(stderr,
			"MOCK_MISMATCH win=%u type=%d slot=%zu right=%d quick=%d "
			"srv_ret=(id=%u cnt=%u dur=%u) exp=(id=%u cnt=%u dur=%u) "
			"cur=(id=%u cnt=%u)\n",
			srv->window, (int)srv->type, slot, right, quick,
			server_ret.id, server_ret.count, server_ret.durability,
			rpc->payload.window_click.expected.id,
			rpc->payload.window_click.expected.count,
			rpc->payload.window_click.expected.durability,
			srv->inv.picked_item.id, srv->inv.picked_item.count);
	}
	assert(accepted);

	/* On mc173-server, consuming a craft result clears grid cells instead of
	 * leaving empty buckets behind, sends 0x67 SetSlot for slot 0 and grid
	 * BEFORE 0x6A, and sends 0x67(-1,-1) cursor AFTER 0x6A. */
	bool cleared_grid = false;
	if(srv->mc173_no_containers && slot == 0) {
		size_t grid = srv->type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
		for(size_t g = 1; g <= grid; g++) {
			if(srv->inv.items[g].id != 0) {
				srv->inv.items[g] = (struct item_data){0};
				cleared_grid = true;
			}
		}
	}

	if(srv->mc173_no_containers) {
		send_set_slot(s, srv->window, 0, srv->inv.items[0]);
		if(cleared_grid) {
			size_t grid = srv->type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
			for(size_t g = 1; g <= grid; g++)
				send_set_slot(s, srv->window, (uint8_t)g, srv->inv.items[g]);
		}
		send_ack(s, srv->window, action_id, true);
		send_set_slot(s, srv->window, SPECIAL_SLOT_PICKED_ITEM, srv->inv.picked_item);
	} else {
		send_ack(s, srv->window, action_id, true);
		size_t grid = srv->type == WINDOW_TYPE_WORKBENCH ? 9 : 4;
		if(slot <= grid)
			send_set_slot(s, srv->window, 0, srv->inv.items[0]);
	}
	return accepted;
}

/* ----------------------------------------------------- 1. 2x2 inventory -- */

static void test_2x2_inventory_crafts(void) {
	uint16_t planks_recipe = find_shaped_recipe(BLOCK_PLANKS);
	uint16_t sticks_recipe = find_shaped_recipe(ITEM_STICK);

	/* 1a. 1 log (C == 1, hotbar slot 36) -> 4 planks: exact 3 clicks, lockstep */
	{
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct mock_server srv;
		mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
		srv.inv.items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_LOG, .count = 1};
		mock_server_sync_initial(&srv, &s);

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, planks_recipe, now, log_send, &log));
		assert(s.craft_pending && wc.online_craft_active);
		assert(log.local_crafts == 0 && log.window_clicks == 1);

		/* Click 1: Left-click hotbar slot 36 (expected = Log x1) */
		const struct server_rpc* c1 = last_click(&log);
		assert(c1->payload.window_click.slot == INVENTORY_SLOT_HOTBAR);
		assert(!c1->payload.window_click.right_click);
		assert(!c1->payload.window_click.quick_move);
		assert(c1->payload.window_click.expected.id == BLOCK_LOG
			&& c1->payload.window_click.expected.count == 1);

		/* Lockstep check: stepping before ACK sends ZERO extra clicks */
		now = time_add_ms(now, 50);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 1);

		/* ACK Click 1 + normal server SetSlot (bumps generation, NOT instance_id) */
		uint32_t gen_before = wc.generation;
		mock_server_handle_click(&srv, &s, c1);
		send_set_slot(&s, WINDOWC_INVENTORY, INVENTORY_SLOT_HOTBAR,
			(struct item_data){0});
		assert(wc.generation > gen_before);
		/* Calling recipe_craft_tick after SetSlot must NOT false-abort! */
		client_session_recipe_craft_tick(&s, now);
		assert(s.craft_pending);

		/* Click 2: Left-click grid slot 1 (C == k == 1 -> place all, expected = empty) */
		now = time_add_ms(now, 50);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 2);
		const struct server_rpc* c2 = last_click(&log);
		assert(c2->payload.window_click.slot == INVENTORY_SLOT_CRAFTING);
		assert(!c2->payload.window_click.right_click);
		assert(!c2->payload.window_click.quick_move);
		assert(c2->payload.window_click.expected.id == 0);

		mock_server_handle_click(&srv, &s, c2);

		/* Click 3: Left-click output slot 0 onto cursor (expected = Planks x4) */
		now = time_add_ms(now, 50);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 3);
		const struct server_rpc* c3 = last_click(&log);
		assert(c3->payload.window_click.slot == INVENTORY_SLOT_OUTPUT);
		assert(!c3->payload.window_click.right_click);
		assert(!c3->payload.window_click.quick_move);
		assert(c3->payload.window_click.expected.id == BLOCK_PLANKS
			&& c3->payload.window_click.expected.count == 4);

		mock_server_handle_click(&srv, &s, c3);

		/* Click 4: Left-click empty hotbar slot 36 to place Planks x4 */
		now = time_add_ms(now, 50);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 4);
		const struct server_rpc* c4 = last_click(&log);
		assert(c4->payload.window_click.slot == INVENTORY_SLOT_HOTBAR);
		assert(!c4->payload.window_click.right_click);
		assert(!c4->payload.window_click.quick_move);

		mock_server_handle_click(&srv, &s, c4);

		/* Final step: grid is empty -> completes with RECIPE_CRAFT_OK */
		now = time_add_ms(now, 50);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(!s.craft_pending && !wc.online_craft_active);
		assert(s.craft_reason == RECIPE_CRAFT_OK && s.craft_reply_serial == 1);
		assert(log.window_clicks == 4);

		struct inventory* inv = windowc_get_latest(&wc);
		assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_INVENTORY));
		assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_LOG) == 0);
		assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_PLANKS) == 4);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		mock_server_destroy(&srv);
	}

	/* 1b. 2 planks -> 4 sticks from C == 5 (remainder return: 5 clicks) */
	{
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct mock_server srv;
		mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
		srv.inv.items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_PLANKS, .count = 5};
		mock_server_sync_initial(&srv, &s);

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, sticks_recipe, now, log_send, &log));

		/* Expected 6 clicks: L(36), R(1), R(3), L(36), L(0), L(37) */
		static const struct { size_t slot; bool right; bool quick; } expect[6] = {
			{INVENTORY_SLOT_HOTBAR, false, false},
			{1, true, false},
			{3, true, false},
			{INVENTORY_SLOT_HOTBAR, false, false},
			{0, false, false},
			{INVENTORY_SLOT_HOTBAR + 1, false, false},
		};
		for(size_t i = 0; i < 6; i++) {
			assert(log.window_clicks == i + 1);
			const struct server_rpc* c = last_click(&log);
			assert(c->payload.window_click.slot == expect[i].slot);
			assert(c->payload.window_click.right_click == expect[i].right);
			assert(c->payload.window_click.quick_move == expect[i].quick);
			mock_server_handle_click(&srv, &s, c);
			now = time_add_ms(now, 30);
			client_session_recipe_craft_step(&s, now, log_send, &log);
		}
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_OK);
		assert(log.window_clicks == 6);
		struct inventory* inv = windowc_get_latest(&wc);
		assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_INVENTORY));
		assert(inv->items[INVENTORY_SLOT_HOTBAR].id == BLOCK_PLANKS
			&& inv->items[INVENTORY_SLOT_HOTBAR].count == 3);
		assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, ITEM_STICK) == 4);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		mock_server_destroy(&srv);
	}

	/* 1c. 2 planks -> 4 sticks from exact C == 2 (no remainder return: 4 clicks) */
	{
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct mock_server srv;
		mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
		srv.inv.items[INVENTORY_SLOT_MAIN]
			= (struct item_data){.id = BLOCK_PLANKS, .count = 2};
		mock_server_sync_initial(&srv, &s);

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, sticks_recipe, now, log_send, &log));

		/* Expected 5 clicks: L(9), R(1), L(3) [j == k-1 && C == k], L(0), L(36) */
		static const struct { size_t slot; bool right; bool quick; } expect[5] = {
			{INVENTORY_SLOT_MAIN, false, false},
			{1, true, false},
			{3, false, false},
			{0, false, false},
			{INVENTORY_SLOT_HOTBAR, false, false},
		};
		for(size_t i = 0; i < 5; i++) {
			assert(log.window_clicks == i + 1);
			const struct server_rpc* c = last_click(&log);
			assert(c->payload.window_click.slot == expect[i].slot);
			assert(c->payload.window_click.right_click == expect[i].right);
			assert(c->payload.window_click.quick_move == expect[i].quick);
			mock_server_handle_click(&srv, &s, c);
			now = time_add_ms(now, 30);
			client_session_recipe_craft_step(&s, now, log_send, &log);
		}
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_OK);
		assert(log.window_clicks == 5);
		struct inventory* inv = windowc_get_latest(&wc);
		assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_INVENTORY));
		assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_PLANKS) == 0);
		assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, ITEM_STICK) == 4);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		mock_server_destroy(&srv);
	}
	puts("  1. 2x2 inventory crafts (exact, remainder, lockstep, SetSlot safe): PASS");
}

/* ----------------------------------------------------- 2. 3x3 workbench -- */

static void run_cake_variant(bool mc173_no_containers) {
	uint16_t cake_recipe = find_shaped_recipe(ITEM_CAKE);
	struct client_session s = {0};
	s.visible_window = WINDOWC_CRAFTING;
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_WORKBENCH, CRAFTING_SIZE));
	s.windows[WINDOWC_CRAFTING] = &wc;

	struct mock_server srv;
	mock_server_init(&srv, WINDOW_TYPE_WORKBENCH, WINDOWC_CRAFTING,
		mc173_no_containers);
	/* 3 milk buckets (max_stack 1 -> 3 slots), 2 sugar (stack of 5),
	 * 1 egg (stack of 1), 3 wheat (stack of 10). */
	srv.inv.items[CRAFTING_SLOT_HOTBAR + 0]
		= (struct item_data){.id = ITEM_MILK_BUCKET, .count = 1};
	srv.inv.items[CRAFTING_SLOT_HOTBAR + 1]
		= (struct item_data){.id = ITEM_MILK_BUCKET, .count = 1};
	srv.inv.items[CRAFTING_SLOT_HOTBAR + 2]
		= (struct item_data){.id = ITEM_MILK_BUCKET, .count = 1};
	srv.inv.items[CRAFTING_SLOT_HOTBAR + 3]
		= (struct item_data){.id = ITEM_SUGAR, .count = 5};
	srv.inv.items[CRAFTING_SLOT_HOTBAR + 4]
		= (struct item_data){.id = ITEM_EGG, .count = 1};
	srv.inv.items[CRAFTING_SLOT_MAIN + 0]
		= (struct item_data){.id = ITEM_WHEAT, .count = 10};
	mock_server_sync_initial(&srv, &s);

	struct click_log log = {0};
	ptime_t now = time_get();
	assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_CRAFTING,
		cake_recipe, now, log_send, &log));

	size_t clicks_after_output = 0;
	for(unsigned guard = 0; guard < 40 && s.craft_pending; guard++) {
		const struct server_rpc* c = last_click(&log);
		assert(c);
		bool was_output = c->payload.window_click.slot == 0
			&& !c->payload.window_click.quick_move;
		mock_server_handle_click(&srv, &s, c);
		if(was_output) clicks_after_output = log.window_clicks;
		now = time_add_ms(now, 25);
		client_session_recipe_craft_step(&s, now, log_send, &log);
	}
	assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_OK);
	assert(clicks_after_output > 0);
	/* 1 click places cake from cursor; vanilla Beta also leaves 3 empty buckets
	 * (+3 shift-clicks), whereas mc173-server leaves grid empty (+0). */
	if(mc173_no_containers) {
		assert(log.window_clicks == clicks_after_output + 1);
	} else {
		assert(log.window_clicks == clicks_after_output + 1 + 3);
	}
	struct inventory* inv = windowc_get_latest(&wc);
	assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_WORKBENCH));
	assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_CAKE) == 1);
	assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_MILK_BUCKET) == 0);
	assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_SUGAR) == 3);
	assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_EGG) == 0);
	assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_WHEAT) == 7);
	if(!mc173_no_containers)
		assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_BUCKET) == 3);

	s.windows[WINDOWC_CRAFTING] = NULL;
	windowc_destroy(&wc);
	mock_server_destroy(&srv);
}

static void test_3x3_workbench_crafts(void) {
	/* 2a. Wooden pickaxe (multi-source with remainder return on both) */
	uint16_t pick_recipe = find_shaped_recipe(ITEM_WOOD_PICKAXE);
	{
		struct client_session s = {0};
		s.visible_window = WINDOWC_CRAFTING;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_WORKBENCH, CRAFTING_SIZE));
		s.windows[WINDOWC_CRAFTING] = &wc;

		struct mock_server srv;
		mock_server_init(&srv, WINDOW_TYPE_WORKBENCH, WINDOWC_CRAFTING, false);
		srv.inv.items[CRAFTING_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_PLANKS, .count = 10};
		srv.inv.items[CRAFTING_SLOT_MAIN]
			= (struct item_data){.id = ITEM_STICK, .count = 4};
		mock_server_sync_initial(&srv, &s);

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_CRAFTING,
			pick_recipe, now, log_send, &log));

		for(unsigned guard = 0; guard < 20 && s.craft_pending; guard++) {
			const struct server_rpc* c = last_click(&log);
			assert(c);
			mock_server_handle_click(&srv, &s, c);
			now = time_add_ms(now, 25);
			client_session_recipe_craft_step(&s, now, log_send, &log);
		}
		/* 3 planks (L+3R+L = 5) + 2 sticks (L+2R+L = 4) + output L(0)+L(dest) = 11 clicks */
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_OK);
		assert(log.window_clicks == 11);
		struct inventory* inv = windowc_get_latest(&wc);
		assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_WORKBENCH));
		assert(inv->items[CRAFTING_SLOT_HOTBAR].id == BLOCK_PLANKS
			&& inv->items[CRAFTING_SLOT_HOTBAR].count == 7);
		assert(inv->items[CRAFTING_SLOT_MAIN].id == ITEM_STICK
			&& inv->items[CRAFTING_SLOT_MAIN].count == 2);
		assert(count_player_items(inv, WINDOW_TYPE_WORKBENCH, ITEM_WOOD_PICKAXE) == 1);

		s.windows[WINDOWC_CRAFTING] = NULL;
		windowc_destroy(&wc);
		mock_server_destroy(&srv);
	}

	/* 2b. Cake on vanilla Beta 1.7.3 (3 returned empty buckets cleared) */
	run_cake_variant(false);
	/* 2c. Cake on mc173-server (empty grid, 0 container-clear clicks) */
	run_cake_variant(true);

	puts("  2. 3x3 workbench crafts (pickaxe + cake vanilla & mc173): PASS");
}

/* ------------------------------------------- 3. NACK + resync + recovery -- */

static void run_nack_recovery(bool vanilla_window_items) {
	uint16_t sticks_recipe = find_shaped_recipe(ITEM_STICK);
	struct client_session s = {0};
	s.visible_window = -1;
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s.windows[WINDOWC_INVENTORY] = &wc;

	struct mock_server srv;
	mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
	srv.inv.items[INVENTORY_SLOT_HOTBAR]
		= (struct item_data){.id = BLOCK_PLANKS, .count = 5};
	mock_server_sync_initial(&srv, &s);

	struct click_log log = {0};
	ptime_t now = time_get();
	assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_INVENTORY,
		sticks_recipe, now, log_send, &log));

	/* Click 1 (pick 5 planks) -> ACK */
	mock_server_handle_click(&srv, &s, last_click(&log));
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	/* Click 2 (place 1 plank in slot 1) -> ACK */
	mock_server_handle_click(&srv, &s, last_click(&log));
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);

	/* Click 3 (place 1 plank in slot 3) -> SERVER NACK! */
	assert(log.window_clicks == 3);
	uint16_t nacked_action = last_click(&log)->payload.window_click.action_id;
	send_ack(&s, WINDOWC_INVENTORY, nacked_action, false);
	assert(s.craft_pending && s.online_craft.phase == ONLINE_CRAFT_RESYNC_WAIT);
	assert(wc.correction_pending);

	/* Stepping before correction finishes must send ZERO clicks! */
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	assert(log.window_clicks == 3);

	if(vanilla_window_items) {
		/* Vanilla Beta sends 0x68 WindowItems first, then 0x67(-1,-1) cursor */
		send_window_items(&s, WINDOWC_INVENTORY, &srv.inv);
		assert(wc.correction_pending);
		now = time_add_ms(now, 30);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 3); /* still waiting for cursor 0x67(-1,-1)! */
		send_set_slot(&s, WINDOWC_INVENTORY, SPECIAL_SLOT_PICKED_ITEM,
			srv.inv.picked_item);
	} else {
		/* mc173-server sends changed slot 0x67 + cursor 0x67(-1,-1), NO 0x68 */
		send_set_slot(&s, WINDOWC_INVENTORY, 3, srv.inv.items[3]);
		send_set_slot(&s, WINDOWC_INVENTORY, SPECIAL_SLOT_PICKED_ITEM,
			srv.inv.picked_item);
	}
	assert(!wc.correction_pending);

	/* Next step enters RECOVER_CURSOR: left-clicks original source slot 36 */
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	assert(log.window_clicks == 4);
	const struct server_rpc* rec1 = last_click(&log);
	assert(rec1->payload.window_click.slot == INVENTORY_SLOT_HOTBAR);
	assert(!rec1->payload.window_click.right_click
		&& !rec1->payload.window_click.quick_move);
	mock_server_handle_click(&srv, &s, rec1);

	/* Next step enters RECOVER_GRID: shift-clicks grid slot 1 back to inv */
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	assert(log.window_clicks == 5);
	const struct server_rpc* rec2 = last_click(&log);
	assert(rec2->payload.window_click.slot == 1
		&& rec2->payload.window_click.quick_move);
	mock_server_handle_click(&srv, &s, rec2);

	/* Final step finishes recovery cleanly with honest failure reason */
	now = time_add_ms(now, 30);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	assert(!s.craft_pending && !wc.online_craft_active);
	assert(s.craft_reason == RECIPE_CRAFT_NOT_ONE_BATCH);
	assert(s.craft_reply_serial == 1);
	struct inventory* inv = windowc_get_latest(&wc);
	assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_INVENTORY));
	assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_PLANKS) == 5);

	s.windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&wc);
	mock_server_destroy(&srv);
}

static void test_nack_and_recovery(void) {
	run_nack_recovery(true);  /* vanilla Beta 0x68 + 0x67(-1,-1) */
	run_nack_recovery(false); /* mc173 0x67-only without 0x68 */

	/* 3c. Recovery click NACKed again -> stops cleanly with zero infinite loop */
	{
		uint16_t sticks_recipe = find_shaped_recipe(ITEM_STICK);
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct mock_server srv;
		mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
		srv.inv.items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_PLANKS, .count = 5};
		mock_server_sync_initial(&srv, &s);

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, sticks_recipe, now, log_send, &log));
		mock_server_handle_click(&srv, &s, last_click(&log));
		now = time_add_ms(now, 20);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		/* NACK click 2 */
		send_ack(&s, WINDOWC_INVENTORY,
			last_click(&log)->payload.window_click.action_id, false);
		send_set_slot(&s, WINDOWC_INVENTORY, SPECIAL_SLOT_PICKED_ITEM,
			srv.inv.picked_item);
		now = time_add_ms(now, 20);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 3); /* recovery click sent */
		/* NACK the recovery click too -> must immediately stop, zero more clicks */
		send_ack(&s, WINDOWC_INVENTORY,
			last_click(&log)->payload.window_click.action_id, false);
		assert(!s.craft_pending && !wc.online_craft_active);
		assert(s.craft_reason == RECIPE_CRAFT_NOT_ONE_BATCH);
		now = time_add_ms(now, 20);
		client_session_recipe_craft_step(&s, now, log_send, &log);
		assert(log.window_clicks == 3);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
		mock_server_destroy(&srv);
	}
	puts("  3. NACK + server correction + recovery (vanilla, mc173, double-NACK): PASS");
}

/* --------------------------------------- 4. External server slot mutation -- */

static void test_external_server_mutation(void) {
	uint16_t sticks_recipe = find_shaped_recipe(ITEM_STICK);
	struct client_session s = {0};
	s.visible_window = -1;
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s.windows[WINDOWC_INVENTORY] = &wc;

	struct mock_server srv;
	mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
	srv.inv.items[INVENTORY_SLOT_HOTBAR]
		= (struct item_data){.id = BLOCK_PLANKS, .count = 5};
	mock_server_sync_initial(&srv, &s);

	struct click_log log = {0};
	ptime_t now = time_get();
	assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_INVENTORY,
		sticks_recipe, now, log_send, &log));

	/* Click 1 (pick 5 planks) -> ACK; Click 2 (place 1 in slot 1) -> ACK */
	mock_server_handle_click(&srv, &s, last_click(&log));
	now = time_add_ms(now, 20);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	mock_server_handle_click(&srv, &s, last_click(&log));

	/* External server mutations before Click 3:
	 *  - slot 3 (target grid cell) suddenly gets Cobblestone x1
	 *  - slot 36 (original source slot) suddenly gets Dirt x1 (picked up item!) */
	struct item_data cobble = {.id = BLOCK_COBBLESTONE, .count = 1};
	struct item_data dirt = {.id = BLOCK_DIRT, .count = 1};
	srv.inv.items[3] = cobble;
	srv.inv.items[INVENTORY_SLOT_HOTBAR] = dirt;
	send_set_slot(&s, WINDOWC_INVENTORY, 3, cobble);
	send_set_slot(&s, WINDOWC_INVENTORY, INVENTORY_SLOT_HOTBAR, dirt);

	/* Next step must detect the mismatch BEFORE sending Click 3 on slot 3,
	 * enter RECOVER_CURSOR, skip occupied slot 36 (no swap with Dirt!), and
	 * place cursor Planks x4 into empty hotbar slot 37! */
	now = time_add_ms(now, 20);
	client_session_recipe_craft_step(&s, now, log_send, &log);
	assert(s.online_craft.phase == ONLINE_CRAFT_RECOVER_CURSOR);
	assert(log.window_clicks == 3);
	const struct server_rpc* c3 = last_click(&log);
	assert(c3->payload.window_click.slot == INVENTORY_SLOT_HOTBAR + 1);
	assert(!c3->payload.window_click.right_click
		&& !c3->payload.window_click.quick_move);

	/* Drive recovery to completion */
	for(unsigned guard = 0; guard < 10 && s.craft_pending; guard++) {
		mock_server_handle_click(&srv, &s, last_click(&log));
		now = time_add_ms(now, 20);
		client_session_recipe_craft_step(&s, now, log_send, &log);
	}
	assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_NOT_ONE_BATCH);
	struct inventory* inv = windowc_get_latest(&wc);
	assert(inv->picked_item.id == 0 && grid_is_empty(inv, WINDOW_TYPE_INVENTORY));
	assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_PLANKS) == 5);
	assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_DIRT) == 1);
	assert(count_player_items(inv, WINDOW_TYPE_INVENTORY, BLOCK_COBBLESTONE) == 1);

	s.windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&wc);
	mock_server_destroy(&srv);
	puts("  4. External server slot mutation mid-craft -> clean recovery: PASS");
}

/* --------------------- 5. Stale window / close / replace / timeout / guard -- */

static void test_stale_close_replace_timeout(void) {
	uint16_t planks_recipe = find_shaped_recipe(BLOCK_PLANKS);

	/* 5a. Window replaced on same slot (new instance_id) */
	{
		struct client_session s = {0};
		s.visible_window = WINDOWC_CRAFTING;
		struct window_container wc1, wc2;
		assert(windowc_create(&wc1, WINDOW_TYPE_WORKBENCH, CRAFTING_SIZE));
		assert(windowc_create(&wc2, WINDOW_TYPE_WORKBENCH, CRAFTING_SIZE));
		assert(wc2.instance_id != wc1.instance_id);
		windowc_get_latest(&wc1)->items[CRAFTING_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_LOG, .count = 1};
		s.windows[WINDOWC_CRAFTING] = &wc1;

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_CRAFTING,
			planks_recipe, now, log_send, &log));
		assert(log.window_clicks == 1 && wc1.online_craft_active);

		/* Server replaces window 1 with a fresh container */
		s.windows[WINDOWC_CRAFTING] = &wc2;
		client_session_recipe_craft_step(&s, time_add_ms(now, 10), log_send, &log);
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_TIMED_OUT);
		assert(s.craft_reply_serial == 1 && log.window_clicks == 1);
		assert(!wc2.online_craft_active);

		s.windows[WINDOWC_CRAFTING] = NULL;
		windowc_destroy(&wc1);
		windowc_destroy(&wc2);
	}

	/* 5b. Server closes window (windows[1] == NULL) */
	{
		struct client_session s = {0};
		s.visible_window = WINDOWC_CRAFTING;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_WORKBENCH, CRAFTING_SIZE));
		windowc_get_latest(&wc)->items[CRAFTING_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_LOG, .count = 1};
		s.windows[WINDOWC_CRAFTING] = &wc;

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0, WINDOWC_CRAFTING,
			planks_recipe, now, log_send, &log));
		s.windows[WINDOWC_CRAFTING] = NULL;
		client_session_recipe_craft_step(&s, time_add_ms(now, 10), log_send, &log);
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_TIMED_OUT);
		assert(log.window_clicks == 1);
		windowc_destroy(&wc);
	}

	/* 5c. Disconnect / handoff (windowc_discard_pending_actions bumps instance_id) */
	{
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		windowc_get_latest(&wc)->items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_LOG, .count = 1};
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct click_log log = {0};
		ptime_t now = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, planks_recipe, now, log_send, &log));
		uint32_t id_before = wc.instance_id;
		windowc_discard_pending_actions(&wc);
		assert(wc.instance_id != id_before && !wc.online_craft_active);
		client_session_recipe_craft_tick(&s, time_add_ms(now, 10));
		assert(!s.craft_pending && s.craft_reason == RECIPE_CRAFT_TIMED_OUT);
		assert(log.window_clicks == 1);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
	}

	/* 5d. ACK timeout (3500 ms) AND windowc_expire_unanswered guard (5000 ms) */
	{
		struct client_session s = {0};
		s.visible_window = -1;
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		windowc_get_latest(&wc)->items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data){.id = BLOCK_LOG, .count = 1};
		s.windows[WINDOWC_INVENTORY] = &wc;

		struct click_log log = {0};
		ptime_t t0 = time_get();
		assert(client_session_recipe_craft_start_online(&s, 0,
			WINDOWC_INVENTORY, planks_recipe, t0, log_send, &log));
		assert(wc.online_craft_active && windowc_actions_pending(&wc));

		/* Even past 5000 ms, windowc_expire_unanswered must NOT silently commit
		 * while online_craft_active is true! */
		assert(!windowc_expire_unanswered(&wc, t0));
		assert(!windowc_expire_unanswered(&wc, time_add_ms(t0, 6000)));
		assert(windowc_actions_pending(&wc));

		/* Just before 3500 ms: still pending */
		client_session_recipe_craft_step(&s,
			time_add_ms(t0, CLIENT_ONLINE_CRAFT_ACK_TIMEOUT_MS - 1),
			log_send, &log);
		assert(s.craft_pending && wc.online_craft_active);
		assert(log.window_clicks == 1);

		/* At 3500 ms: aborts cleanly with zero extra clicks */
		client_session_recipe_craft_step(&s,
			time_add_ms(t0, CLIENT_ONLINE_CRAFT_ACK_TIMEOUT_MS),
			log_send, &log);
		assert(!s.craft_pending && !wc.online_craft_active);
		assert(s.craft_reason == RECIPE_CRAFT_TIMED_OUT);
		assert(s.craft_reply_serial == 1 && log.window_clicks == 1);

		s.windows[WINDOWC_INVENTORY] = NULL;
		windowc_destroy(&wc);
	}
	puts("  5. Stale window / close / replace / disconnect / ACK timeout: PASS");
}

/* ------------------------------------------- 6. Mid-craft UI input lock -- */

static void test_mid_craft_ui_input_lock(void) {
	struct client_session* s = &gstate.players[0];
	memset(s, 0, sizeof(*s));
	s->visible_window = -1;
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s->windows[WINDOWC_INVENTORY] = &wc;

	struct mock_server srv;
	mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
	srv.inv.items[INVENTORY_SLOT_MAIN]
		= (struct item_data){.id = BLOCK_LOG, .count = 1};
	srv.inv.items[INVENTORY_SLOT_MAIN + 1]
		= (struct item_data){.id = BLOCK_COBBLESTONE, .count = 8};
	mock_server_sync_initial(&srv, s);

	gstate.remote_session = true;
	struct recipe_browser* b = &s->recipes;
	assert(recipe_station_open(b, WINDOWC_INVENTORY, &wc, 0, 640, 480));
	for(int k = 0; k < 64 && !b->station.cache_valid; k++)
		recipe_station_refresh(b, &wc);
	assert(b->station.cache_valid && b->station.list_count >= 1);
	b->station.slots_focus = false;

	struct input_player_frame frame = {.connected = true,
		.category = INPUT_CAT_NUNCHUK};
	for(int k = 0; k < IB_COUNT; k++) frame.glyphs[k] = -1;
	struct container_glyphs glyphs;
	container_compact_player_glyphs(&glyphs, &frame);

	struct click_log log = {0};
	/* Press A on recipe -> initiates online craft (Click 1 sent) */
	struct container_input in = {.pick = true};
	assert(recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F,
		log_send, &log) == RECIPE_STATION_NONE);
	assert(b->pending && s->craft_pending);
	assert(log.local_crafts == 0 && log.window_clicks == 1);

	/* Try PAGE_SWAP while crafting -> locked out! */
	in = (struct container_input){.page_swap = true};
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	assert(!b->station.slots_focus && log.window_clicks == 1);

	/* Find a bag slot's coordinates and try pointer hover + pick/split/quick/drop */
	const struct container_slot* bag = NULL;
	for(size_t k = 0; k < b->station.slot_count; k++) {
		if(b->station.slots[k].slot == INVENTORY_SLOT_MAIN + 1) {
			bag = &b->station.slots[k];
			break;
		}
	}
	assert(bag);
	float bx = bag->x + 16.0F, by = bag->y + 16.0F;
	in = (struct container_input){.pointer_valid = true, .pointer_x = bx,
		.pointer_y = by};
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	assert(!b->station.slots_focus); /* hover did NOT steal focus to slots */
	in.pick = true;
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	in.pick = false; in.split = true;
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	in.split = false; in.quick_move = true;
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	in.quick_move = false; in.drop = true;
	recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F, log_send, &log);
	assert(!b->station.slots_focus && log.window_clicks == 1 && log.drops == 0);

	/* Pressing Close while crafting sets close_after_craft without sending Close yet */
	in = (struct container_input){.close = true};
	assert(recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F,
		log_send, &log) == RECIPE_STATION_NONE);
	assert(b->close_after_craft && log.closes == 0);

	/* ACK remaining 3 clicks -> craft completes AND deferred Close fires! */
	enum recipe_station_result res = RECIPE_STATION_NONE;
	for(unsigned guard = 0; guard < 10 && res != RECIPE_STATION_CLOSED; guard++) {
		if(s->craft_pending && s->online_craft.in_flight)
			mock_server_handle_click(&srv, s, last_click(&log));
		in = (struct container_input){0};
		res = recipe_station_step(b, s, 0, &wc, &in, &glyphs, 0.016F,
			log_send, &log);
	}
	assert(!b->pending && !s->craft_pending && s->craft_reason == RECIPE_CRAFT_OK);
	assert(res == RECIPE_STATION_CLOSED && log.closes == 1);
	assert(count_player_items(windowc_get_latest(&wc), WINDOW_TYPE_INVENTORY,
		BLOCK_PLANKS) == 4);

	gstate.remote_session = false;
	s->windows[WINDOWC_INVENTORY] = NULL;
	windowc_destroy(&wc);
	mock_server_destroy(&srv);
	puts("  6. Mid-craft UI input lock + deferred Close: PASS");
}

/* ---- 7. Live real mc173-server.exe proof (--live-mc173 HOST PORT) -------- */

static int run_live_mc173(const char* host, uint16_t port) {
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	assert(svin_init() && clin_init());
	gstate.remote_session = true;
	gstate.config_creative = false;

	struct server_remote remote = {0};
	assert(server_remote_init(&remote));
	if(!server_remote_start(&remote, host, port, "CraftBot")) {
		fprintf(stderr, "LIVE MC173 FAIL: server_remote_start(%s:%u)\n", host, port);
		return 1;
	}

	ptime_t t0 = time_get();
	struct server_remote_status st;
	while(time_diff_ms(t0, time_get()) < 15000) {
		server_remote_pump(&remote);
		clin_update();
		server_remote_get_status(&remote, &st);
		if(st.state == REMOTE_PLAY && gstate.world_loaded
		   && gstate.players[0].windows[WINDOWC_INVENTORY])
			break;
		if(st.state == REMOTE_CLOSING || st.state == REMOTE_KICKED)
			break;
		thread_msleep(2);
	}
	server_remote_get_status(&remote, &st);
	struct client_session* s = &gstate.players[0];
	struct window_container* wc = s->windows[WINDOWC_INVENTORY];
	if(st.state != REMOTE_PLAY || !wc) {
		fprintf(stderr, "LIVE MC173 FAIL: login state=%d reason=%s\n", st.state, st.reason);
		server_remote_cancel(&remote);
		server_remote_destroy(&remote);
		return 1;
	}
	printf("LIVE MC173 LOGIN OK entity=%d\n", st.entity_id);

	/* Give 4 oak logs (block 17) via mc173-server /give command */
	assert(server_remote_send_chat(&remote, "/give 17 4"));
	ptime_t give_t0 = time_get();
	while(time_diff_ms(give_t0, time_get()) < 5000) {
		server_remote_pump(&remote);
		clin_update();
		if(count_player_items(windowc_get_latest(wc), WINDOW_TYPE_INVENTORY, BLOCK_LOG) >= 4)
			break;
		thread_msleep(2);
	}
	unsigned logs0 = count_player_items(windowc_get_latest(wc), WINDOW_TYPE_INVENTORY, BLOCK_LOG);
	if(logs0 < 4) {
		fprintf(stderr, "LIVE MC173 FAIL: /give 17 4 delivered only %u logs\n", logs0);
		server_remote_cancel(&remote);
		server_remote_destroy(&remote);
		return 1;
	}
	printf("LIVE MC173 /give OK: logs=%u\n", logs0);

	/* Drive real production recipe_station_open + recipe_station_step + container_menu_send */
	struct recipe_browser* b = &s->recipes;
	memset(b, 0, sizeof(*b));
	struct input_player_frame pf = {.category = INPUT_CAT_CLASSIC_CONTROLLER};
	for(size_t k = 0; k < sizeof(pf.glyphs) / sizeof(pf.glyphs[0]); k++) pf.glyphs[k] = -1;
	struct container_glyphs glyphs;
	container_compact_player_glyphs(&glyphs, &pf);
	assert(recipe_station_open(b, WINDOWC_INVENTORY, wc, 0, 640, 480));

	/* 3 live online one-press crafts:
	 *   1) 1 Log -> 4 Planks
	 *   2) 2 Planks -> 4 Sticks
	 *   3) 1 Log -> 4 Planks, then 4 Planks -> 1 Crafting Table */
	static const struct { uint16_t want_id; unsigned min_count; const char* label; } steps[4] = {
		{BLOCK_PLANKS, 4, "1 Log -> 4 Planks"},
		{ITEM_STICK, 4, "2 Planks -> 4 Sticks"},
		{BLOCK_PLANKS, 6, "2nd Log -> 6 Planks"},
		{BLOCK_WORKBENCH, 1, "4 Planks -> 1 Crafting Table"},
	};

	for(size_t step_i = 0; step_i < 4; step_i++) {
		/* Refresh "Can make now" until target recipe is listed */
		uint16_t target_idx = find_shaped_recipe(steps[step_i].want_id);
		assert(target_idx != RECIPE_CRAFT_INDEX_NONE);
		struct container_input idle = {0};
		for(unsigned f = 0; f < 40; f++) {
			server_remote_pump(&remote);
			clin_update();
			recipe_station_step(b, s, 0, wc, &idle, &glyphs, 0.016F, container_menu_send, NULL);
			thread_msleep(2);
		}
		/* Select target recipe in the station */
		bool found = false;
		for(unsigned k = 0; k < b->station.list_count; k++) {
			b->station.cell = k;
			if(recipe_station_recipe(b) == target_idx) { found = true; break; }
		}
		if(!found) {
			fprintf(stderr, "LIVE MC173 FAIL: recipe %s not in Can Make Now\n", steps[step_i].label);
			server_remote_cancel(&remote);
			server_remote_destroy(&remote);
			return 1;
		}
		b->station.slots_focus = false;
		/* One press A! */
		struct container_input pick = {.pick = true};
		recipe_station_step(b, s, 0, wc, &pick, &glyphs, 0.016F, container_menu_send, NULL);
		if(!b->pending || !s->craft_pending) {
			fprintf(stderr, "LIVE MC173 FAIL: %s did not start pending\n", steps[step_i].label);
			server_remote_cancel(&remote);
			server_remote_destroy(&remote);
			return 1;
		}
		ptime_t ct0 = time_get();
		while((b->pending || s->craft_pending) && time_diff_ms(ct0, time_get()) < 8000) {
			server_remote_pump(&remote);
			clin_update();
			recipe_station_step(b, s, 0, wc, &idle, &glyphs, 0.016F, container_menu_send, NULL);
			server_remote_get_status(&remote, &st);
			if(st.state != REMOTE_PLAY) break;
			thread_msleep(2);
		}
		server_remote_get_status(&remote, &st);
		struct inventory* inv = windowc_get_latest(wc);
		unsigned got = count_player_items(inv, WINDOW_TYPE_INVENTORY, steps[step_i].want_id);
		if(st.state != REMOTE_PLAY || b->pending || s->craft_pending
		   || s->craft_reason != RECIPE_CRAFT_OK || inv->picked_item.id != 0
		   || !grid_is_empty(inv, WINDOW_TYPE_INVENTORY) || got < steps[step_i].min_count) {
			fprintf(stderr, "LIVE MC173 FAIL on %s: state=%d pending=%d reason=%d got=%u cursor=%u\n",
				steps[step_i].label, st.state, b->pending, s->craft_reason, got, inv->picked_item.id);
			for(size_t k = 0; k < inv->capacity; k++) {
				if(inv->items[k].id)
					fprintf(stderr, "  slot[%zu] = id=%u count=%u dmg=%u\n",
						k, inv->items[k].id, inv->items[k].count, inv->items[k].durability);
			}
			server_remote_cancel(&remote);
			server_remote_destroy(&remote);
			return 1;
		}
		printf("  LIVE CRAFT %zu/4 PASS (%s): have=%u, cursor=0, grid=empty, kicks=0\n",
			step_i + 1, steps[step_i].label, got);
	}

	/* Verify live online Inventory Sort (#66) against mc173-server as well! */
	assert(server_remote_send_chat(&remote, "/give 4 3"));
	assert(server_remote_send_chat(&remote, "/give 3 2"));
	ptime_t st0 = time_get();
	while(time_diff_ms(st0, time_get()) < 2000) {
		server_remote_pump(&remote);
		clin_update();
		thread_msleep(5);
	}
	bool sort_ok = client_session_sort_request(s, WINDOWC_INVENTORY,
		INVENTORY_SORT_MAIN_GROUP, true, time_get(), container_menu_send, NULL);
	if(sort_ok && wc->sort.status == WINDOW_SORT_RUNNING) {
		ptime_t st1 = time_get();
		while(wc->sort.status == WINDOW_SORT_RUNNING && time_diff_ms(st1, time_get()) < 8000) {
			server_remote_pump(&remote);
			clin_update();
			client_session_sort_tick(s, WINDOWC_INVENTORY, time_get(), container_menu_send, NULL);
			thread_msleep(2);
		}
	}
	server_remote_get_status(&remote, &st);
	struct inventory* sinv = windowc_get_latest(wc);
	printf("  LIVE ONLINE SORT: started=%d status=%d state=%d (0 kicks)\n",
		sort_ok, (int)wc->sort.status, (int)st.state);
	assert(st.state == REMOTE_PLAY);
	assert(sort_ok);
	assert(wc->sort.status == WINDOW_SORT_COMPLETE || wc->sort.status == WINDOW_SORT_IDLE);
	assert(sinv->picked_item.id == 0);
	/* Verify main inventory [9..35] is non-empty and compacted with no gaps
	 * before filled slots (exact canonical ordering is verified in
	 * test_online_inventory_sort below). */
	{
		bool saw_empty = false;
		size_t filled = 0;
		for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SLOT_MAIN + 27; k++) {
			if(sinv->items[k].id == 0) {
				saw_empty = true;
			} else {
				assert(!saw_empty && "live online sort left gap before item");
				filled++;
			}
		}
		assert(filled > 0 && "live online sort inventory unexpectedly empty");
	}

	gstate.remote_session = false;
	server_remote_cancel(&remote);
	server_remote_destroy(&remote);
	puts("LIVE_MC173_ONLINE_CRAFT_PASS");
	return 0;
}

/* Audit 2026-12-04 §2: CTest-executed online inventory sort proof against the
 * independent Beta 1.7.3 mock server (verifies actual stack merging, slot
 * compaction/reordering, item conservation, hotbar untouched, empty cursor). */
static void test_online_inventory_sort(void) {
	struct client_session s = {0};
	struct entity dummy_player = {0};
	s.local_player = &dummy_player;
	s.visible_window = WINDOWC_INVENTORY;
	struct window_container wc;
	assert(windowc_create(&wc, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	s.windows[WINDOWC_INVENTORY] = &wc;

	struct mock_server srv;
	mock_server_init(&srv, WINDOW_TYPE_INVENTORY, WINDOWC_INVENTORY, false);
	/* Deliberately fragmented & out-of-order main inventory [9..35] + hotbar */
	srv.inv.items[INVENTORY_SLOT_MAIN + 2]
		= (struct item_data){.id = BLOCK_COBBLESTONE, .count = 5};
	srv.inv.items[INVENTORY_SLOT_MAIN + 5]
		= (struct item_data){.id = ITEM_STICK, .count = 3};
	srv.inv.items[INVENTORY_SLOT_MAIN + 7]
		= (struct item_data){.id = BLOCK_DIRT, .count = 4};
	srv.inv.items[INVENTORY_SLOT_MAIN + 12]
		= (struct item_data){.id = BLOCK_COBBLESTONE, .count = 8};
	srv.inv.items[INVENTORY_SLOT_MAIN + 19]
		= (struct item_data){.id = BLOCK_DIRT, .count = 6};
	srv.inv.items[INVENTORY_SLOT_HOTBAR + 0]
		= (struct item_data){.id = ITEM_DIAMOND_SWORD, .count = 1};
	mock_server_sync_initial(&srv, &s);

	struct click_log log = {0};
	ptime_t now = time_get();
	assert(client_session_sort_request(&s, WINDOWC_INVENTORY,
		INVENTORY_SORT_MAIN_GROUP, true, now, log_send, &log));
	assert(wc.sort.status == WINDOW_SORT_RUNNING);

	size_t processed = 0;
	for(unsigned step = 0; step < 64 && wc.sort.status == WINDOW_SORT_RUNNING; step++) {
		client_session_sort_tick(&s, WINDOWC_INVENTORY, now, log_send, &log);
		while(processed < log.count) {
			if(log.rpcs[processed].type == SRPC_WINDOW_CLICK)
				assert(mock_server_handle_click(&srv, &s, &log.rpcs[processed]));
			processed++;
		}
		now = time_add_ms(now, 20);
	}
	client_session_sort_tick(&s, WINDOWC_INVENTORY, now, log_send, &log);
	assert(wc.sort.status == WINDOW_SORT_COMPLETE);
	assert(log.window_clicks >= 2);

	/* Verify BOTH client and authoritative mock server match the EXACT
	 * canonical sorted slot order: Blocks (DIRT id=3 x10, COBBLESTONE id=4 x13)
	 * then Items (STICK id=280 x3), slots [3..26] empty, cursor empty, hotbar untouched! */
	struct inventory* cinv = windowc_get_latest(&wc);
	assert(cinv->picked_item.id == 0 && srv.inv.picked_item.id == 0);
	assert(srv.inv.items[INVENTORY_SLOT_HOTBAR + 0].id == ITEM_DIAMOND_SWORD);
	const struct item_data expected[3] = {
		{.id = BLOCK_DIRT, .count = 10},
		{.id = BLOCK_COBBLESTONE, .count = 13},
		{.id = ITEM_STICK, .count = 3},
	};
	for(size_t k = 0; k < 27; k++) {
		assert(stack_eq(cinv->items[INVENTORY_SLOT_MAIN + k],
						srv.inv.items[INVENTORY_SLOT_MAIN + k]));
		if(k < 3)
			assert(stack_eq(srv.inv.items[INVENTORY_SLOT_MAIN + k], expected[k]));
		else
			assert(srv.inv.items[INVENTORY_SLOT_MAIN + k].id == 0);
	}

	windowc_destroy(&wc);
	mock_server_destroy(&srv);
	puts("  PASS test_online_inventory_sort (independent Beta server, merged & packed)");
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	if(argc == 4 && strcmp(argv[1], "--live-mc173") == 0) {
		return run_live_mc173(argv[2], (uint16_t)atoi(argv[3]));
	}
	puts("test_mp_online_craft: online one-press crafting & sort sequencer (#94/#66)");
	test_2x2_inventory_crafts();
	test_3x3_workbench_crafts();
	test_nack_and_recovery();
	test_external_server_mutation();
	test_stale_close_replace_timeout();
	test_mid_craft_ui_input_lock();
	test_online_inventory_sort();
	puts("PASS test_mp_online_craft");
	return 0;
}
