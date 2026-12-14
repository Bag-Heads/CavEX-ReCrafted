/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Regression & contract proofs closing Fable Section 15 conditions X1, X2, X5:
	  - X1: Maintainer-approved split-screen steady_pace streaming (slot >= 1):
	        proves byte-identical saved chunk state after settle (pacing ON vs
	        OFF), steady-walk residency cap pinning, and bounded per-tick dirty
	        evictions (<= 2 dirty evicts/tick).
	  - X2a: Deferred-IO (Wii) checkpoint pipeline order
	        (secondary chunks -> primary chunks -> sync both -> level.dat):
	        injects a secondary region_archive_sync failure AFTER primary chunks
	        have been written, proves the pipelined order actually executed, and
	        proves in-process ckpt_undo rollback restores BOTH worlds byte-for-
	        byte to V1 while keeping level.dat at V1 and marking live chunks
	        modified=true.
	  - X2b: Same deferred-IO secondary sync failure after primary chunk write,
	        interrupted by a simulated power cut during rollback
	        (ckpt_undo_test_fault(2)): proves ckpt_undo.dat remains on disk and
	        cold-load ckpt_undo_recover_on_load() restores BOTH worlds to V1.
	  - X5: 32 KiB setvbuf write-buffer grant/fallback counters for ckpt_undo,
	        chests.dat, and signs.dat increment cleanly with zero silent fallback.
*/

#include "support/owner_swap_harness.h"
#include "network/ckpt_undo.h"
#include "network/client_world_payload.h"
#include "network/complex_block_archive.h"
#include "network/inventory_logic.h"
#include "network/region_archive.h"
#include "network/server_transfer.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* read_file_bytes(const char* path, size_t* out_len) {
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

static bool file_exists(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	fclose(f);
	return true;
}

static void drain_chunk_light(struct server_world* w, w_coord_t cx, w_coord_t cz) {
	for(int k = 0; k < 128 && server_world_light_pinned(w, cx, cz); k++)
		server_world_light_drain(w);
	assert(!server_world_light_pinned(w, cx, cz));
}

/* ---- X1: steady_pace settle equivalence + steady-walk residency pin ---- */

struct x1_capture {
	uint8_t nether_blocks[6][CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT];
	uint8_t nether_meta[6][CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2];
	uint8_t ow_blocks[CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT];
	size_t peak_resident;
	uint32_t max_evicts_per_tick;
};

static void run_x1_scenario(bool steady_pace_on, struct x1_capture* out) {
	memset(out, 0, sizeof(*out));
	server_transfer_test_set_steady_pace_enabled(steady_pace_on);
	region_archive_deferred_io_enable(true);

	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->player.finished_loading = true;
	s->player.has_pos = true;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.x = 0.5;
	s->player.y = 65.0;
	s->player.z = 0.5;
	s->split_enabled = true;
	s->split_view_radius = 2;
	s->paused = false;

	struct server_world* ow = &s->worlds[0];
	struct server_chunk* owc = NULL;
	assert(server_world_load_chunk(ow, 0, 0, &owc) && owc);
	assert(server_world_set_block(
		ow, 3, 64, 3, (struct block_data) {.type = BLOCK_BRICKS, .metadata = 0}));
	drain_chunk_light(ow, 0, 0);
	owc->modified = true;

	struct server_world* nw = server_local_world_admit(s, WORLD_DIM_NETHER);
	assert(nw && nw == &s->worlds[1]);
	assert(s->world_slot_state[1] == SERVER_WORLD_SLOT_LIVE);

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
	s->a2w_stream_on[1] = true;

	/* Pre-populate and dirty 6 Nether chunks across cx = 0..5, cz = 0 so
	 * walking east forces eviction of trailing dirty columns behind guest. */
	for(int cx = 0; cx < 6; cx++) {
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(nw, cx, 0, &sc) && sc);
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 4, 64, 4,
			(struct block_data) {.type = BLOCK_OBSIDIAN, .metadata = 0}));
		assert(server_world_set_block(
			nw, cx * CHUNK_SIZE + 5, 64, 4,
			(struct block_data) {.type = BLOCK_WOOL, .metadata = (uint8_t)(cx + 1)}));
		drain_chunk_light(nw, cx, 0);
		sc->modified = true;
	}

	/* Steady walk east across chunks 0..6 in slot 1. */
	for(int step = 0; step < 6; step++) {
		guest.x = (double)(step * CHUNK_SIZE + 8);
		/* Keep 8 dirty trailing chunks behind guest on step 4 to exercise
		 * the 2 dirty-evicts/tick steady_pace cap directly. */
		if(step == 4) {
			for(int dz = -1; dz <= 1; dz++) {
				for(int dx = -4; dx <= -3; dx++) {
					struct server_chunk* extra = NULL;
					assert(server_world_load_chunk(nw, dx, dz, &extra) && extra);
					drain_chunk_light(nw, dx, dz);
					extra->modified = true;
				}
			}
		}
		for(int t = 0; t < 8; t++) {
			uint32_t ev_before = s->a2w_evicted[1];
			server_transfer_stream_step(s);
			uint32_t ev_delta = s->a2w_evicted[1] - ev_before;
			if(ev_delta > out->max_evicts_per_tick)
				out->max_evicts_per_tick = ev_delta;
			size_t res = server_transfer_resident_columns(s);
			if(res > out->peak_resident)
				out->peak_resident = res;
		}
	}

	/* Settle all streaming & checkpoint cleanly to disk. */
	for(int t = 0; t < 24; t++)
		server_transfer_stream_step(s);
	assert(server_local_test_checkpoint_live_world(s, "x1_settle"));
	region_archive_io_barrier_all();

	/* Reload every edited chunk cleanly from disk and capture raw bytes. */
	assert(server_world_sync_regions(ow));
	assert(server_world_sync_regions(nw));
	for(int cx = 0; cx < 6; cx++) {
		struct server_chunk* cur = dict_server_chunks_get(nw->chunks, S_CHUNK_ID(cx, 0));
		if(cur)
			assert(server_world_save_chunk(nw, true, cx, 0));
		struct server_chunk* rel = NULL;
		assert(server_world_load_chunk(nw, cx, 0, &rel) && rel);
		memcpy(out->nether_blocks[cx], rel->ids, sizeof(out->nether_blocks[cx]));
		memcpy(out->nether_meta[cx], rel->metadata, sizeof(out->nether_meta[cx]));
		struct block_data b0 = {0}, b1 = {0};
		assert(server_world_get_block(nw, cx * CHUNK_SIZE + 4, 64, 4, &b0));
		assert(server_world_get_block(nw, cx * CHUNK_SIZE + 5, 64, 4, &b1));
		assert(b0.type == BLOCK_OBSIDIAN && b1.type == BLOCK_WOOL
			   && b1.metadata == (uint8_t)(cx + 1));
	}
	{
		struct server_chunk* cur = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(0, 0));
		if(cur)
			assert(server_world_save_chunk(ow, true, 0, 0));
		struct server_chunk* rel = NULL;
		assert(server_world_load_chunk(ow, 0, 0, &rel) && rel);
		memcpy(out->ow_blocks, rel->ids, sizeof(out->ow_blocks));
	}

	s->guest_actor = NULL;
	s->guest_owned = false;
	inventory_destroy(&guest.inventory, &guest);
	split_destroy(s);
	region_archive_deferred_io_enable(false);
	server_transfer_test_set_steady_pace_enabled(true);
}

static void test_x1_steady_pace_settle_and_residency(void) {
	struct x1_capture* on = calloc(1, sizeof(*on));
	struct x1_capture* off = calloc(1, sizeof(*off));
	assert(on && off);

	run_x1_scenario(true, on);
	run_x1_scenario(false, off);

	/* 1. Identical saved world bytes after settle (pacing ON vs OFF). */
	assert(memcmp(on->ow_blocks, off->ow_blocks, sizeof(on->ow_blocks)) == 0);
	for(int cx = 0; cx < 6; cx++) {
		assert(memcmp(on->nether_blocks[cx], off->nether_blocks[cx],
					  sizeof(on->nether_blocks[cx])) == 0);
		assert(memcmp(on->nether_meta[cx], off->nether_meta[cx],
					  sizeof(on->nether_meta[cx])) == 0);
	}

	/* 2. Steady-walk residency stays bounded and dirty evicts stay <= 2/tick
	 *    when pacing is ON (vs > 2/tick burst when pacing is OFF). */
	assert(on->peak_resident <= 176);
	assert(on->max_evicts_per_tick <= 2);
	assert(off->max_evicts_per_tick > 2);
	printf("PASS X1: settle bytes identical (ON vs OFF); peak_res=%zu max_evict_on=%u max_evict_off=%u\n",
		   on->peak_resident, (unsigned)on->max_evicts_per_tick,
		   (unsigned)off->max_evicts_per_tick);

	free(on);
	free(off);
}

/* ---- X2a/X2b: Deferred-IO secondary sync fail AFTER primary chunk write ---- */

static struct {
	bool saw_nether_payload;
	bool saw_ow_payload;
	bool nether_before_ow;
	bool armed_sync_fail;
} s_x2_trace;

static void x2_trace_hook(int op, const char* path, uint64_t a, uint64_t b) {
	(void)a;
	(void)b;
	if(op != RT_PAYLOAD || !path)
		return;
	bool is_nether = strstr(path, "DIM-1") != NULL;
	if(is_nether) {
		s_x2_trace.saw_nether_payload = true;
	} else {
		if(s_x2_trace.saw_nether_payload && !s_x2_trace.saw_ow_payload)
			s_x2_trace.nether_before_ow = true;
		s_x2_trace.saw_ow_payload = true;
		if(!s_x2_trace.armed_sync_fail) {
			s_x2_trace.armed_sync_fail = true;
			/* Next region_archive_sync is server_local_worlds_sync_secondary(s)
			 * right after server_world_checkpoint_chunks_batched(&s->world)! */
			region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_SYNC);
		}
	}
}

static uint8_t read_disk_block_type(const char* world_dir, enum world_dim dim,
									w_coord_t cx, w_coord_t cz,
									int lx, int ly, int lz) {
	string_t wpath;
	string_init_set_str(wpath, world_dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, wpath, 0, 0, dim));
	struct server_chunk sc = {0};
	sc.ids = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT, 1);
	sc.metadata = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc.lighting_sky = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc.lighting_torch = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc.heightmap = calloc(CHUNK_SIZE * CHUNK_SIZE, 1);
	assert(sc.ids && sc.metadata && sc.lighting_sky && sc.lighting_torch && sc.heightmap);
	assert(region_archive_get_blocks(&ra, cx, cz, &sc, NULL));
	uint8_t b = sc.ids[(lx * CHUNK_SIZE + lz) * WORLD_HEIGHT + ly];
	free(sc.ids);
	free(sc.metadata);
	free(sc.lighting_sky);
	free(sc.lighting_torch);
	free(sc.heightmap);
	region_archive_destroy(&ra);
	string_clear(wpath);
	return b;
}

static void run_x2_deferred_sync_fail(bool simulate_powercut_during_restore) {
	region_archive_deferred_io_enable(true);

	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->player.finished_loading = true;
	s->player.has_pos = true;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.x = 2.5;
	s->player.y = 65.0;
	s->player.z = 2.5;
	s->split_enabled = true;
	s->split_view_radius = 2;

	struct server_world* ow = &s->worlds[0];
	struct server_chunk* owc = NULL;
	assert(server_world_load_chunk(ow, 0, 0, &owc) && owc);
	assert(server_world_set_block(
		ow, 2, 64, 2, (struct block_data) {.type = BLOCK_IRON_ORE, .metadata = 0}));
	drain_chunk_light(ow, 0, 0);
	owc->modified = true;

	struct server_world* nw = server_local_world_admit(s, WORLD_DIM_NETHER);
	assert(nw && nw == &s->worlds[1]);
	struct server_player guest = {0};
	assert(inventory_init(&guest.inventory, &inventory_logic_player, s, &guest,
						  INVENTORY_SIZE, 0, 0, 0));
	guest.active_inventory = &guest.inventory;
	guest.has_pos = true;
	guest.finished_loading = true;
	guest.health = MAX_PLAYER_HEALTH;
	guest.x = 2.5;
	guest.y = 65.0;
	guest.z = 2.5;
	guest.world_slot = 1;
	guest.chunk_world_slot = 1;
	s->guest_actor = &guest;
	s->guest_owned = true;
	s->a2w_stream_on[1] = true;

	struct server_chunk* nwc = NULL;
	assert(server_world_load_chunk(nw, 0, 0, &nwc) && nwc);
	assert(server_world_set_block(
		nw, 2, 64, 2, (struct block_data) {.type = BLOCK_GOLD_ORE, .metadata = 0}));
	drain_chunk_light(nw, 0, 0);
	nwc->modified = true;

	/* Commit baseline V1 cleanly to disk (level.dat + Overworld + Nether). */
	assert(server_local_test_checkpoint_live_world(s, "x2_baseline_v1"));
	region_archive_io_barrier_all();

	char level_path[256], undo_path[256];
	snprintf(level_path, sizeof(level_path), "%s/level.dat", split_path);
	snprintf(undo_path, sizeof(undo_path), "%s/%s", split_path, CKPT_UNDO_NAME);

	size_t lvl_v1_len = 0;
	uint8_t* lvl_v1 = read_file_bytes(level_path, &lvl_v1_len);
	assert(lvl_v1_len > 0);
	assert(!file_exists(undo_path));

	/* Now mutate BOTH Overworld and Nether chunks + player pose to V2. */
	assert(server_world_set_block(
		ow, 2, 64, 2, (struct block_data) {.type = BLOCK_DIAMOND_ORE, .metadata = 0}));
	drain_chunk_light(ow, 0, 0);
	owc->modified = true;

	assert(server_world_set_block(
		nw, 2, 64, 2, (struct block_data) {.type = BLOCK_OBSIDIAN, .metadata = 0}));
	drain_chunk_light(nw, 0, 0);
	nwc->modified = true;

	s->player.x = 11.5;

	/* Arm trace to verify deferred-IO pipelined order (Nether -> Overworld)
	 * and fail secondary sync AFTER primary chunk payload was written. */
	memset(&s_x2_trace, 0, sizeof(s_x2_trace));
	region_archive_test_trace(x2_trace_hook);
	if(simulate_powercut_during_restore)
		ckpt_undo_test_fault(2);

	bool ckpt_ok = server_local_test_checkpoint_live_world(s, "x2_sync_fail");
	region_archive_test_trace(NULL);
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_NONE);
	ckpt_undo_test_fault(0);

	assert(!ckpt_ok && "checkpoint MUST fail when secondary sync fails");
	assert(s_x2_trace.saw_nether_payload && s_x2_trace.saw_ow_payload
		   && s_x2_trace.nether_before_ow && s_x2_trace.armed_sync_fail
		   && "deferred-IO pipelined order (Nether before Overworld) must have executed");

	/* level.dat on disk MUST remain byte-identical to V1. */
	size_t lvl_after_len = 0;
	uint8_t* lvl_after = read_file_bytes(level_path, &lvl_after_len);
	assert(lvl_after_len == lvl_v1_len
		   && memcmp(lvl_after, lvl_v1, lvl_v1_len) == 0);
	free(lvl_after);

	if(!simulate_powercut_during_restore) {
		/* X2a: immediate in-process ckpt_undo rollback restored BOTH worlds
		 * and re-dirtied live chunks. */
		assert(!file_exists(undo_path) && "ckpt_undo.dat must be removed after clean rollback");
		assert(owc->modified && nwc->modified
			   && "restored live chunks must be marked modified=true for next save");
		region_archive_io_barrier_all();

		/* Close handles cleanly without saving, then read raw disk chunks. */
		char saved_dir[128];
		snprintf(saved_dir, sizeof(saved_dir), "%s", split_path);
		s->guest_actor = NULL;
		inventory_destroy(&guest.inventory, &guest);
		for(unsigned k = 1; k < SERVER_LOCAL_WORLD_SLOTS; k++)
			if(server_world_chunks_ready(&s->worlds[k]))
				server_world_discard(&s->worlds[k]);
		server_world_discard(&s->worlds[0]);
		region_pool_destroy(&s->region_pool);
		region_archive_deferred_io_enable(false);

		uint8_t ow_b = read_disk_block_type(saved_dir, WORLD_DIM_OVERWORLD, 0, 0, 2, 64, 2);
		uint8_t nw_b = read_disk_block_type(saved_dir, WORLD_DIM_NETHER, 0, 0, 2, 64, 2);
		assert(ow_b == BLOCK_IRON_ORE
			   && "Overworld chunk must be restored to V1 after secondary sync fail");
		assert(nw_b == BLOCK_GOLD_ORE
			   && "Nether chunk must be restored to V1 after secondary sync fail");

		level_archive_discard(&s->level);
		server_world_populate_scratch_destroy(s->world_populate_scratch);
		inventory_destroy(&s->player.inventory, &s->player);
		dict_entity_clear(s->entities);
		dict_autosave_saved_clear(s->autosave_saved_this_epoch);
		for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
			dict_autosave_saved_clear(s->autosave_saved_this_epoch_w[k]);
		string_clear(s->level_name);
		if(s->residency)
			mem2_free(s->residency);
		free(s);
		test_fixture_dir_cleanup(saved_dir);
		printf("PASS X2a: deferred secondary sync fail after primary write -> in-process rollback restored BOTH worlds to V1\n");
	} else {
		/* X2b: simulated power cut interrupted restore mid-way -> journal
		 * stays on disk and cold-load ckpt_undo_recover_on_load recovers both. */
		assert(file_exists(undo_path) && "ckpt_undo.dat must survive interrupted restore");
		region_archive_io_barrier_all();

		char saved_dir[128];
		snprintf(saved_dir, sizeof(saved_dir), "%s", split_path);
		s->guest_actor = NULL;
		inventory_destroy(&guest.inventory, &guest);
		for(unsigned k = 1; k < SERVER_LOCAL_WORLD_SLOTS; k++)
			if(server_world_chunks_ready(&s->worlds[k]))
				server_world_discard(&s->worlds[k]);
		server_world_discard(&s->worlds[0]);
		region_pool_destroy(&s->region_pool);
		region_archive_deferred_io_enable(false);

		/* Cold-boot recovery on next load. */
		string_t wdir;
		string_init_set_str(wdir, saved_dir);
		assert(ckpt_undo_recover_on_load(wdir, level_path));
		string_clear(wdir);
		assert(!file_exists(undo_path) && "ckpt_undo.dat must be removed after cold-load recovery");

		uint8_t ow_b = read_disk_block_type(saved_dir, WORLD_DIM_OVERWORLD, 0, 0, 2, 64, 2);
		uint8_t nw_b = read_disk_block_type(saved_dir, WORLD_DIM_NETHER, 0, 0, 2, 64, 2);
		assert(ow_b == BLOCK_IRON_ORE
			   && "Overworld chunk must recover to V1 on cold load");
		assert(nw_b == BLOCK_GOLD_ORE
			   && "Nether chunk must recover to V1 on cold load");

		level_archive_discard(&s->level);
		server_world_populate_scratch_destroy(s->world_populate_scratch);
		inventory_destroy(&s->player.inventory, &s->player);
		dict_entity_clear(s->entities);
		dict_autosave_saved_clear(s->autosave_saved_this_epoch);
		for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
			dict_autosave_saved_clear(s->autosave_saved_this_epoch_w[k]);
		string_clear(s->level_name);
		if(s->residency)
			mem2_free(s->residency);
		free(s);
		test_fixture_dir_cleanup(saved_dir);
		printf("PASS X2b: interrupted rollback -> cold-load ckpt_undo_recover_on_load restored BOTH worlds to V1\n");
	}

	free(lvl_v1);
}

/* ---- X5: 32 KiB setvbuf write-buffer grant/fallback counters ---- */

static void test_x5_write_buf_counters(void) {
	char dir[128];
	test_fixture_dir("test_x5_buf_stats", dir, sizeof(dir));
#ifdef _WIN32
	_mkdir(dir);
#else
	mkdir(dir, 0777);
#endif
	string_t wdir;
	string_init_set_str(wdir, dir);

	uint32_t u_before[2] = {0}, u_after[2] = {0};
	uint32_t c_before[4] = {0}, c_after[4] = {0};
	ckpt_undo_buf_stats(u_before);
	complex_block_archive_buf_stats(c_before);

	assert(ckpt_undo_begin(wdir, 0x12345678u));
	ckpt_undo_commit(wdir);

	struct complex_block_pos* cpos = calloc(MAX_CHESTS, sizeof(*cpos));
	struct item_data* citems = calloc(MAX_CHESTS * MAX_CHEST_SLOTS, sizeof(*citems));
	struct complex_block_pos* spos = calloc(MAX_SIGNS, sizeof(*spos));
	char* stexts = calloc(MAX_SIGNS * SIGN_SIZE, 1);
	assert(cpos && citems && spos && stexts);
	memset(cpos, -1, MAX_CHESTS * sizeof(*cpos));
	memset(spos, -1, MAX_SIGNS * sizeof(*spos));
	memset(stexts, ' ', MAX_SIGNS * SIGN_SIZE);

	assert(chest_archive_write(cpos, citems, wdir, WORLD_DIM_OVERWORLD));
	assert(sign_archive_write(spos, stexts, wdir, WORLD_DIM_OVERWORLD));

	ckpt_undo_buf_stats(u_after);
	complex_block_archive_buf_stats(c_after);

	assert(u_after[0] == u_before[0] + 1u && u_after[1] == u_before[1]);
	assert(c_after[0] == c_before[0] + 1u && c_after[1] == c_before[1]);
	assert(c_after[2] == c_before[2] + 1u && c_after[3] == c_before[3]);

	printf("PASS X5: write-buf grants undo=%u/%u chest=%u/%u sign=%u/%u\n",
		   (unsigned)u_after[0], (unsigned)u_after[1],
		   (unsigned)c_after[0], (unsigned)c_after[1],
		   (unsigned)c_after[2], (unsigned)c_after[3]);

	free(cpos);
	free(citems);
	free(spos);
	free(stexts);
	string_clear(wdir);
	test_fixture_dir_cleanup(dir);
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

	test_x1_steady_pace_settle_and_residency();
	run_x2_deferred_sync_fail(false);
	run_x2_deferred_sync_fail(true);
	test_x5_write_buf_counters();

	printf("ALL X1/X2/X5 TESTS PASSED\n");
	return 0;
}
