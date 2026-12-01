/* Copyright (c) 2026 CaveWii_v2 contributors
 * PR-CAKE (player report 2026-11-10: "cake cannot be eaten").
 *
 * Beta 1.7.3 BlockCake (McBetaCpp/srcorigjava/BlockCake.java:100-126):
 *     activating the block eats a slice and reports success;
 *     a slice is eaten only below full health (20): heal 3, meta + 1,
 *     and the 6th bite removes the block.
 * So a player at FULL health right-clicks a cake and nothing happens -- and,
 * because blockActivated returns true, the held block is NOT placed either.
 * Below full health every click eats one slice.
 *
 * This test drives the PRODUCTION host request path (SRPC_BLOCK_PLACE through
 * server_local_test_process_rpc, the slot-0 owner handler the real transport
 * calls), holding an ordinary block so a fall-through placement would be
 * visible. CaveWii's health scale is 8x (MAX_PLAYER_HEALTH 160): Beta health
 * 19 is 152, heal(3) is 24.
 *
 * Outcome of the triage: CaveWii already matches Beta (block_cake.c
 * onRightClick); the report is the Beta full-health refusal. No code change;
 * this test pins the behaviour as a guard. Mutation check: deleting the
 * `actor->health >= MAX_PLAYER_HEALTH` gate in block_cake.c fails step 1. */
#include "support/split_residency_fixture.h"
#include "item/items.h"
#include <assert.h>
#include <stdio.h>

#define GROUND_Y 3 /* superflat fixture: grass at y 3 */
#define CX 2
#define CY (GROUND_Y + 1)
#define CZ 0
#define LOAD_TICKS 400u

/* The superflat split fixture is single-player and Overworld-only, so the
 * cake always lives in slot 0: name it &s->worlds[0] explicitly (never the
 * deprecated s->world alias; test_world_alias_gate). */
static struct server_world* overworld(struct server_local* s) {
	return &s->worlds[0];
}

static uint8_t type_at(struct server_local* s, int x, int y, int z) {
	struct block_data blk;
	assert(server_world_get_block(overworld(s), x, y, z, &blk));
	return blk.type;
}

static uint8_t meta_at(struct server_local* s, int x, int y, int z) {
	struct block_data blk;
	assert(server_world_get_block(overworld(s), x, y, z, &blk));
	return blk.metadata;
}

static void hold(struct server_local* s, uint16_t id, uint8_t count) {
	inventory_set_hotbar(&s->player.inventory, 0);
	if(count)
		inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR,
						   (struct item_data) {.id = id, .count = count});
	else
		inventory_clear_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR);
}

static uint8_t held_count(struct server_local* s) {
	struct item_data it;
	return inventory_get_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR, &it)
		? it.count : 0;
}

/* Right-click the cake's TOP face, exactly as the client's USE press does. */
static void click_cake(struct server_local* s) {
	struct server_rpc call = {.type = SRPC_BLOCK_PLACE,
		.payload.block_place = {.x = CX, .y = CY, .z = CZ, .side = SIDE_TOP}};
	server_local_test_process_rpc(s, &call);
	server_local_test_update_once(s);
	clin_drain_discard();
}

int main(void) {
	assert(clin_init());
	blocks_init();
	items_init();

	struct server_local* s = split_fixture();
	s->player.active_inventory = &s->player.inventory;
	s->input_ack_pending = 1;
	s->player.finished_loading = true;
	for(unsigned t = 0; t < LOAD_TICKS; t++) {
		server_local_test_update_once(s);
		clin_drain_discard();
	}
	s->input_ack_pending = 0;
	assert(type_at(s, CX, GROUND_Y, CZ) == BLOCK_GRASS);
	server_world_set_block(overworld(s), CX, CY, CZ,
		(struct block_data) {.type = BLOCK_CAKE, .metadata = 0});
	assert(type_at(s, CX, CY, CZ) == BLOCK_CAKE);

	/* 1. Full health (Beta 20): the click is consumed and refused -- no
	 *    heal, no bite, and the held dirt is NOT placed on the cake. */
	assert(server_local_set_player_health(s, MAX_PLAYER_HEALTH));
	hold(s, BLOCK_DIRT, 5);
	click_cake(s);
	assert(s->player.health == MAX_PLAYER_HEALTH);
	assert(type_at(s, CX, CY, CZ) == BLOCK_CAKE && meta_at(s, CX, CY, CZ) == 0
		   && "Beta eatCakeSlice: health < 20 gate -- full health eats nothing");
	assert(type_at(s, CX, CY + 1, CZ) == BLOCK_AIR && held_count(s) == 5
		   && "Beta blockActivated returns true: the held block is not placed");
	printf("  full health: refused, nothing placed OK\n");

	/* 2. Beta health 19 (152): eats one slice, heal(3) = 24 clamps to 160. */
	assert(server_local_set_player_health(s, 152));
	click_cake(s);
	assert(s->player.health == MAX_PLAYER_HEALTH);
	assert(meta_at(s, CX, CY, CZ) == 1);
	assert(type_at(s, CX, CY + 1, CZ) == BLOCK_AIR && held_count(s) == 5);
	printf("  health 19: one slice, healed to full OK\n");

	/* 3. Half health, empty hand: heal 24 exactly, next bite. */
	hold(s, 0, 0);
	assert(server_local_set_player_health(s, MAX_PLAYER_HEALTH / 2));
	click_cake(s);
	assert(s->player.health == MAX_PLAYER_HEALTH / 2 + 24);
	assert(meta_at(s, CX, CY, CZ) == 2);
	printf("  half health: +24 (Beta heal 3), bite 2 OK\n");

	/* 4. Bites 3..5 then the 6th removes the cake (Beta l >= 6). */
	for(int bite = 3; bite <= 6; bite++) {
		assert(server_local_set_player_health(s, 40));
		click_cake(s);
		if(bite < 6)
			assert(type_at(s, CX, CY, CZ) == BLOCK_CAKE
				   && meta_at(s, CX, CY, CZ) == bite);
	}
	assert(type_at(s, CX, CY, CZ) == BLOCK_AIR);
	printf("  sixth bite removes the cake OK\n");

	split_destroy(s);
	printf("test_cake_eat_beta_gate: OK (Beta BlockCake.eatCakeSlice health<20 "
		   "gate pinned on the production SRPC_BLOCK_PLACE path)\n");
	return 0;
}
