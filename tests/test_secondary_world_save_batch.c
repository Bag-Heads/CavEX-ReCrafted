/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Deterministic RED->GREEN T1 regression test for the real-Wii split_dims_6m
	TPS FAIL (`18.49 < 19.0`, `region_journal` site[3]=178 blocking RP_IMMEDIATE
	saves on secondary world slot 1 during 30s autosave sweeps):
	  1. Proves that during a periodic autosave sweep on a live secondary world
	     (`s->worlds[1]`, Nether) with deferred region IO enabled, chunks are
	     saved inside a save batch (`save_batch_open == true`, 0 RP_IMMEDIATE
	     blocking publishes, >0 RP_BATCH_END publishes once SAVE_BATCH_MAX_TICKS
	     completes).
	  2. Proves T1 byte-exact persistence: reloading the saved Nether chunks
	     after sync produces the exact same block IDs and metadata written.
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

	/* Enable deferred region IO (the real-Wii default since 82b7b326b). */
	region_archive_deferred_io_enable(true);

	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->player.finished_loading = true;
	s->player.has_pos = true;
	s->player.x = 0.5;
	s->player.y = 65.0;
	s->player.z = 0.5;
	s->split_enabled = true;
	s->split_view_radius = 2;

	/* Open a live secondary world in slot 1 (Nether) and place an active guest
	 * actor in it so slot 1 stays occupied (steady-state dual-dim split_dims_6m),
	 * with its batch initially closed. */
	struct server_world* nw = server_local_world_admit(s, WORLD_DIM_NETHER);
	assert(nw && nw == &s->worlds[1]);
	assert(s->world_slot_state[1] == SERVER_WORLD_SLOT_LIVE);
	struct server_player guest = {0};
	guest.has_pos = true;
	guest.finished_loading = true;
	guest.x = 8.0;
	guest.y = 65.0;
	guest.z = 8.0;
	guest.world_slot = 1;
	guest.chunk_world_slot = 1;
	s->guest_actor = &guest;
	s->a2w_stream_on[1] = true;

	/* Populate & modify 6 Nether chunks inside guest's keep radius ([-1..1] x [0..1])
	 * in the same region so all 6 stay resident for the autosave sweep. */
	static const w_coord_t coords[6][2] = {
		{-1, 0}, {0, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1},
	};
	for(int i = 0; i < 6; i++) {
		w_coord_t cx = coords[i][0], cz = coords[i][1];
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(nw, cx, cz, &sc) && sc);
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 3, 64, cz * CHUNK_SIZE + 3,
			(struct block_data) {.type = BLOCK_OBSIDIAN, .metadata = 0}));
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 4, 64, cz * CHUNK_SIZE + 3,
			(struct block_data) {.type = BLOCK_WOOL, .metadata = (uint8_t)(i & 0xF)}));
		/* Clear light pins so every chunk is immediately autosave-eligible. */
		for(int k = 0; k < 64 && server_world_light_pinned(nw, cx, cz); k++)
			server_world_light_drain(nw);
		assert(!server_world_light_pinned(nw, cx, cz));
		sc->modified = true;
	}

	/* Ensure any prior batch on slot 1 is closed before measuring the sweep. */
	assert(server_world_save_batch_end(nw));
	assert(server_world_sync_regions(nw));
	s->a2w_batch_owned[1] = false;
	assert(!nw->save_batch_open);

	/* Arm an autosave sweep directly (same state as the 30s interval trigger). */
	s->autosave_ticks = 30u * 20u;
	s->autosave_timer = 0;
	s->autosave_sweep = true;
	dict_autosave_saved_reset(s->autosave_saved_this_epoch);
	dict_autosave_saved_reset(s->autosave_saved_this_epoch_w[1]);
	s->save_batch_ticks = 0;

	uint32_t j_before[24] = {0};
	region_archive_journal_stats(j_before);

	/* Tick across SAVE_BATCH_MAX_TICKS + margin so the sweep saves all 6
	 * Nether chunks AND the periodic batch window closes once. */
	s->paused = false;
	bool saw_nw_batch_open = false;
	for(unsigned t = 0; t < SAVE_BATCH_MAX_TICKS + 4u; t++) {
		tick(s);
		if(nw->save_batch_open)
			saw_nw_batch_open = true;
	}

	/* Wait for background IO worker to settle the batch-end publication. */
	region_archive_io_barrier_all();

	uint32_t j_after[24] = {0};
	region_archive_journal_stats(j_after);

	uint32_t d_batch_end = j_after[5] - j_before[5];
	uint32_t d_immediate = j_after[8] - j_before[8];
	printf("secondary autosave stats: batch_end=%u immediate=%u saw_open=%d\n",
		   (unsigned)d_batch_end, (unsigned)d_immediate,
		   saw_nw_batch_open ? 1 : 0);

	/* BEFORE FIX: worlds[1] never opens a save batch in server_local_update(),
	 * so saw_nw_batch_open==false and d_immediate>=6 (blocking sync per chunk!).
	 * AFTER FIX: worlds[1] joins the SAVE_BATCH_MAX_TICKS window, yielding
	 * d_immediate==0 and d_batch_end>=1! */
	assert(saw_nw_batch_open
		   && "secondary live world must open a save batch during server_local_update");
	assert(d_immediate == 0
		   && "secondary world autosave must not issue unbatched blocking RP_IMMEDIATE publishes");
	assert(d_batch_end >= 1
		   && "secondary world autosave must publish through RP_BATCH_END");

	/* T1 persistence equivalence: sync, evict/re-read every saved Nether chunk
	 * from disk, and verify exact block types & metadata survived intact. */
	assert(server_world_sync_regions(nw));
	for(int i = 0; i < 6; i++) {
		w_coord_t cx = coords[i][0], cz = coords[i][1];
		struct server_chunk* sc = dict_server_chunks_get(
			nw->chunks, S_CHUNK_ID(cx, cz));
		assert(sc && !sc->modified
			   && "every modified secondary chunk must have been persisted by sweep");
		/* Force disk reload by evicting clean chunk and loading back. */
		assert(server_world_save_chunk(nw, true, cx, cz));
		assert(!server_world_chunk_resident(nw, cx, cz));
		struct server_chunk* reloaded = NULL;
		assert(server_world_load_chunk(nw, cx, cz, &reloaded) && reloaded);
		struct block_data b0 = {0}, b1 = {0};
		assert(server_world_get_block(nw, cx * CHUNK_SIZE + 3, 64, cz * CHUNK_SIZE + 3, &b0));
		assert(server_world_get_block(nw, cx * CHUNK_SIZE + 4, 64, cz * CHUNK_SIZE + 3, &b1));
		assert(b0.type == BLOCK_OBSIDIAN && b0.metadata == 0);
		assert(b1.type == BLOCK_WOOL && b1.metadata == (uint8_t)(i & 0xF));
	}

	/* Case 2: Checkpoint slot 1 (matching post-portal-commit state), vacate it,
	 * and verify server_local_retire_vacant_world() flushes any owned batch and
	 * drains cleanly with 0 RP_IMMEDIATE publishes and closed batch state. */
	assert(server_world_checkpoint_chunks(nw));
	assert(server_world_sync_regions(nw));
	s->guest_actor = NULL;
	s->a2w_stream_on[1] = false;
	uint32_t j_vac_before[24] = {0};
	region_archive_journal_stats(j_vac_before);
	for(unsigned t = 0; t < 16u && dict_server_chunks_size(nw->chunks) > 0; t++) {
		tick(s);
	}
	region_archive_io_barrier_all();
	uint32_t j_vac_after[24] = {0};
	region_archive_journal_stats(j_vac_after);
	uint32_t d_vac_imm = j_vac_after[8] - j_vac_before[8];
	uint32_t d_vac_be = j_vac_after[5] - j_vac_before[5];
	printf("vacant secondary drain stats: batch_end=%u immediate=%u remaining=%zu\n",
		   (unsigned)d_vac_be, (unsigned)d_vac_imm,
		   dict_server_chunks_size(nw->chunks));
	assert(dict_server_chunks_size(nw->chunks) == 0);
	assert(d_vac_imm == 0
		   && "vacant secondary world retirement must not emit blocking RP_IMMEDIATE publishes");
	assert(!nw->save_batch_open
		   && "retired secondary world must leave its save batch closed");

	teardown(s);
	region_archive_deferred_io_enable(false);
	puts("PASS test_secondary_world_save_batch: slot-1 autosave batched (0 RP_IMMEDIATE), clean retire & byte-exact");
	return 0;
}
