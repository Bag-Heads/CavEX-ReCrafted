/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Pure-T1 contract & byte-equivalence proof for REGION_IO_THREAD_PRIORITY:
	  1. Priority ladder invariants (Wii libogc/Tuxedo strict priority):
	     - REGION_IO_THREAD_PRIORITY > SERVER_THREAD_PRIORITY (64 > 63):
	       prevents Starlet/SDHC DMA starvation behind multi-chunk server
	       compression/worldgen bursts.
	     - REGION_IO_THREAD_PRIORITY <= 64 (== main/render): cooperative
	       with main (no equal-priority timeslicing in libogc), never
	       preempting a running frame.
	     - SERVER_THREAD_PRIORITY == 63 (unchanged for g9_priority_lease).
	  2. Byte-identical dual-dimension split-screen checkpoint output:
	     runs the exact same Overworld + Nether split-screen checkpoint
	     under synchronous IO (deferred=false) and deferred IO
	     (deferred=true) with pinned clocks and asserts byte-for-byte
	     identical region/r.0.0.mcr, DIM-1/region/r.0.0.mcr, and level.dat.
*/

#include "support/split_residency_fixture.h"
#include "block/blocks.h"
#include "game/game_state.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "network/inventory_logic.h"
#include "network/region_archive.h"
#include "network/server_interface.h"
#include "network/server_tick_pacing.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIXED_REGION_STAMP 0x5F5E1234u
#define FIXED_LAST_PLAYED_MS 1700000000000LL

static uint8_t* read_all_bytes(const char* path, size_t* out_len) {
	FILE* f = fopen(path, "rb");
	assert(f);
	assert(fseek(f, 0, SEEK_END) == 0);
	long sz = ftell(f);
	assert(sz >= 0);
	assert(fseek(f, 0, SEEK_SET) == 0);
	uint8_t* buf = malloc((size_t)sz + 1u);
	assert(buf);
	if(sz > 0)
		assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
	assert(fclose(f) == 0);
	*out_len = (size_t)sz;
	return buf;
}

static void drain_light(struct server_world* w, w_coord_t cx, w_coord_t cz) {
	for(int k = 0; k < 128 && server_world_light_pinned(w, cx, cz); k++)
		server_world_light_drain(w);
	assert(!server_world_light_pinned(w, cx, cz));
}

struct arm_bytes {
	uint8_t* ow_mcr;
	size_t ow_mcr_len;
	uint8_t* nether_mcr;
	size_t nether_mcr_len;
	uint8_t* level_dat;
	size_t level_dat_len;
	uint32_t rio_writes;
	uint32_t rio_publishes;
	uint32_t rio_syncs;
};

static void free_arm_bytes(struct arm_bytes* b) {
	free(b->ow_mcr);
	free(b->nether_mcr);
	free(b->level_dat);
	memset(b, 0, sizeof(*b));
}

static void run_dual_dim_arm(bool deferred_io, struct arm_bytes* out) {
	memset(out, 0, sizeof(*out));
	region_archive_test_clock(FIXED_REGION_STAMP);
	server_local_test_set_last_played(FIXED_LAST_PLAYED_MS);
	region_archive_deferred_io_enable(deferred_io);

	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->world_time = 1437;
	s->player.finished_loading = true;
	s->player.has_pos = true;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.x = 4.5;
	s->player.y = 65.0;
	s->player.z = 4.5;
	s->split_enabled = true;
	s->split_view_radius = 2;
	s->paused = false;

	struct server_world* ow = &s->worlds[0];
	for(int cx = 0; cx < 3; cx++) {
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(ow, cx, 0, &sc) && sc);
		assert(server_world_set_block(
			ow, cx * CHUNK_SIZE + 2, 64, 2,
			(struct block_data) {.type = BLOCK_BRICKS, .metadata = 0}));
		drain_light(ow, cx, 0);
		sc->modified = true;
	}

	struct server_world* nw = server_local_world_admit(s, WORLD_DIM_NETHER);
	assert(nw && nw == &s->worlds[1]);

	struct server_player guest = {0};
	assert(inventory_init(&guest.inventory, &inventory_logic_player, s, &guest,
						  INVENTORY_SIZE, 0, 0, 0));
	guest.active_inventory = &guest.inventory;
	guest.has_pos = true;
	guest.finished_loading = true;
	guest.health = MAX_PLAYER_HEALTH;
	guest.x = 8.0;
	guest.y = 65.0;
	guest.z = 8.0;
	guest.world_slot = 1;
	guest.chunk_world_slot = 1;
	s->guest_actor = &guest;
	s->guest_owned = true;

	for(int cx = 0; cx < 4; cx++) {
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(nw, cx, 0, &sc) && sc);
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 3, 64, 3,
			(struct block_data) {.type = BLOCK_OBSIDIAN, .metadata = 0}));
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 4, 64, 3,
			(struct block_data) {.type = BLOCK_GLOWSTONE, .metadata = 0}));
		drain_light(nw, cx, 0);
		sc->modified = true;
	}

	uint32_t rio_before[REGION_DEFERRED_STATS] = {0},
			 rio_after[REGION_DEFERRED_STATS] = {0};
	region_archive_deferred_stats(rio_before);

	assert(server_local_test_checkpoint_live_world(s, "guest_travel"));
	region_archive_io_barrier_all();

	region_archive_deferred_stats(rio_after);
	out->rio_writes = rio_after[1] - rio_before[1];
	out->rio_publishes = rio_after[2] - rio_before[2];
	out->rio_syncs = rio_after[3] - rio_before[3];

	char p_ow[512], p_nw[512], p_lvl[512];
	snprintf(p_ow, sizeof(p_ow), "%s/region/r.0.0.mcr", split_path);
	snprintf(p_nw, sizeof(p_nw), "%s/DIM-1/region/r.0.0.mcr", split_path);
	snprintf(p_lvl, sizeof(p_lvl), "%s/level.dat", split_path);

	out->ow_mcr = read_all_bytes(p_ow, &out->ow_mcr_len);
	out->nether_mcr = read_all_bytes(p_nw, &out->nether_mcr_len);
	out->level_dat = read_all_bytes(p_lvl, &out->level_dat_len);

	s->guest_actor = NULL;
	s->guest_owned = false;
	inventory_destroy(&guest.inventory, &guest);
	split_destroy(s);

	region_archive_deferred_io_enable(false);
	server_local_test_set_last_played(0);
	region_archive_test_clock(0);
}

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

	/* 1. Wii LWP priority ladder contract (pure-T1 overlap without frame
	 *    preemption). */
	assert(SERVER_THREAD_PRIORITY == 63);
	assert(REGION_IO_THREAD_PRIORITY > SERVER_THREAD_PRIORITY);
	assert(REGION_IO_THREAD_PRIORITY <= 64);

	/* 2. Byte-exact equivalence: synchronous vs deferred dual-dimension
	 *    split-screen checkpoint. */
	struct arm_bytes sync_arm = {0}, deferred_arm = {0};
	run_dual_dim_arm(false, &sync_arm);
	run_dual_dim_arm(true, &deferred_arm);

	/* Ensure deferred IO actually executed on the worker (never vacuously
	 * comparing sync vs sync). */
	assert(sync_arm.rio_writes == 0 && sync_arm.rio_publishes == 0
		   && sync_arm.rio_syncs == 0);
	assert(deferred_arm.rio_writes >= 7);
	assert(deferred_arm.rio_publishes >= 2);
	assert(deferred_arm.rio_syncs >= 2);

	assert(sync_arm.ow_mcr_len > 8192);
	assert(sync_arm.nether_mcr_len > 8192);
	assert(sync_arm.level_dat_len > 0);
	assert(sync_arm.ow_mcr_len == deferred_arm.ow_mcr_len);
	assert(memcmp(sync_arm.ow_mcr, deferred_arm.ow_mcr, sync_arm.ow_mcr_len) == 0);
	assert(sync_arm.nether_mcr_len == deferred_arm.nether_mcr_len);
	assert(memcmp(sync_arm.nether_mcr, deferred_arm.nether_mcr, sync_arm.nether_mcr_len) == 0);
	assert(sync_arm.level_dat_len == deferred_arm.level_dat_len);
	assert(memcmp(sync_arm.level_dat, deferred_arm.level_dat, sync_arm.level_dat_len) == 0);

	printf("PASS test_region_io_priority_equiv: prio=%d>%d<=64; rio(w=%u,p=%u,s=%u); ow=%zuB nether=%zuB level=%zuB byte-identical\n",
		   (int)REGION_IO_THREAD_PRIORITY, (int)SERVER_THREAD_PRIORITY,
		   (unsigned)deferred_arm.rio_writes, (unsigned)deferred_arm.rio_publishes,
		   (unsigned)deferred_arm.rio_syncs,
		   sync_arm.ow_mcr_len, sync_arm.nether_mcr_len, sync_arm.level_dat_len);

	free_arm_bytes(&sync_arm);
	free_arm_bytes(&deferred_arm);
	return 0;
}
