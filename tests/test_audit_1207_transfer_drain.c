/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Deterministic RED->GREEN regression test for docs/audit_2026-12-07.md W10:
	  SERVER_TRANSFER_SOURCE_DRAINING MUST be bounded when an outer source
	  column remains light-pinned (e.g. due to a stuck light fault), rolling
	  the transfer back cleanly with SERVER_TRANSFER_ROLLBACK_DRAIN_TIMEOUT
	  instead of holding the transferring actor forever.
*/

#include "support/owner_swap_harness.h"
#include "network/client_world_payload.h"
#include "network/region_archive.h"
#include "network/server_transfer.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	assert(clin_init() && svin_init());
	assert(clin_world_payloads_set_enabled(true));
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});
	server_transfer_test_set_drain_max_ticks(12u);

	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->player.finished_loading = true;
	s->player.x = 0.5;
	s->player.y = 65.0;
	s->player.z = 0.5;
	s->split_enabled = true;
	s->split_view_radius = 4;

	struct server_world* ow = &s->worlds[0];
	for(w_coord_t cx = -1; cx <= 1; cx++) {
		for(w_coord_t cz = -1; cz <= 1; cz++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(ow, cx, cz, &sc) && sc);
			sc->sent = true;
		}
	}
	assert(server_world_save_batch_end(ow));
	assert(server_world_sync_regions(ow));
	region_archive_io_async_enable(false);

	/* Load & light-pin an outer column (-4, 2) outside the 3x3 collision core
	 * and DO NOT drain light, simulating a stuck light-pin / light fault. */
	struct server_chunk* pin_sc = NULL;
	assert(server_world_load_chunk(ow, -4, 2, &pin_sc) && pin_sc);
	pin_sc->sent = true;
	assert(server_world_set_block(
		ow, -4 * CHUNK_SIZE + 4, 12, 2 * CHUNK_SIZE + 4,
		(struct block_data) {.type = BLOCK_TORCH, .metadata = 5}));
	clin_update_drain();
	assert(server_world_light_pinned(ow, -4, 2));

	server_transfer_budget_tick(s);
	assert(s->transfer_budget_phase == SERVER_TRANSFER_BUDGET_ENFORCED);

	uint32_t tid = 0;
	assert(server_transfer_request(s, &s->player, WORLD_DIM_NETHER, &tid)
		   == SERVER_TRANSFER_OK);

	/* First step sends HOLD and transitions into SOURCE_DRAINING. */
	server_transfer_step(s);
	clin_update_drain();
	assert(server_transfer_state_of(s, tid) == SERVER_TRANSFER_SOURCE_DRAINING);

	/* Step past the 12-tick bound without clearing the light pin. Without the
	 * W10 fix, state stays SERVER_TRANSFER_SOURCE_DRAINING indefinitely. */
	bool left_draining = false;
	for(unsigned i = 0; i < 64u; i++) {
		server_transfer_step(s);
		clin_update_drain();
		enum server_transfer_state st = server_transfer_state_of(s, tid);
		if(st != SERVER_TRANSFER_SOURCE_DRAINING) {
			left_draining = true;
			break;
		}
	}
	assert(left_draining);

	/* Rollback reason must be SERVER_TRANSFER_ROLLBACK_DRAIN_TIMEOUT and the
	 * transaction must finish restoring/rolling back cleanly. */
	assert(s->transfer_rollback_id[ACTOR_SLOT_HOST] == tid);
	assert(s->transfer_rollback_reason[ACTOR_SLOT_HOST]
		   == SERVER_TRANSFER_ROLLBACK_DRAIN_TIMEOUT);

	s->paused = false;
	for(unsigned i = 0; i < 400u && server_transfer_active(s); i++) {
		tick(s);
	}
	assert(server_transfer_state_of(s, tid) == SERVER_TRANSFER_ROLLED_BACK);
	assert(server_local_world_of(s, &s->player) == ow);
	assert(!server_transfer_active(s));

	server_transfer_test_set_drain_max_ticks(0u);
	teardown(s);
	puts("PASS W10: bounded SOURCE_DRAINING rolls back cleanly on stuck light-pin");
	return 0;
}
