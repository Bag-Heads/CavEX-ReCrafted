/* Copyright (c) 2026 CaveWii_v2 contributors
 * IN-003: client light == server light after the initial generation-light
 * publication (single-player local session, seed 4242, Overworld).
 *
 * Beta 1.7.3 [CFR /c/tmp/mcb173-server-decompile/out/net/minecraft/src/
 * Chunk.java:474 getChunkData]: the chunk payload a client receives is a
 * straight copy of the server chunk's STORED blocks, metadata, skylight and
 * blocklight arrays, and every later stored light change in a watched column
 * is re-sent (World.setLightValue -> markBlockNeedsUpdate). So once loading
 * has settled, every column the client holds carries exactly the server's
 * stored Sky and Block nibbles.
 *
 * This drives the production path end to end: the real local session loads
 * the view-distance square around the player (server load + generation-light
 * drain, both through server_local_update), the real local publication path
 * (CRPC_CHUNK snapshots, settled-light republish) feeds the real client FIFO
 * consumer (clin_update_drain -> clin_process) into gstate.world, and the
 * client's own per-frame lighting driver runs until idle. Then every column
 * resident on both sides is compared cell by cell. On the first difference it
 * prints 'IN-003 RED: chunk (x,z) cell (x,y,z) client=a server=b' and exits 1.
 *
 * IN-004 continues after initial publication with watched edits and an
 * unwatched edit between real retirement and fresh re-admission. The server
 * is paused during initial loading; normal ticks resume for edits/movement. */
#include "support/owner_swap_harness.h"
#include "lighting.h"
#include "stack.h"
#include "world.h"
#include "block/redstone_piston_server.h"
#include <zlib.h>

#define SEED 4242
#define IDX(lx, y, lz) ((size_t)(y) + ((size_t)(lz) + (size_t)(lx) * CHUNK_SIZE) * WORLD_HEIGHT)

/* The client's normal per-frame lighting driver, run until idle. */
static void client_light_idle(void) {
	for(int n = 0; n < 1000000; n++) {
		if(stack_empty(&gstate.world.lighting_updates)
		   && lighting_flood_queue_empty(&gstate.world.lighting_flood_queue))
			return;
		world_update_lighting(&gstate.world);
	}
	assert(!"client lighting never went idle");
}

/* Consume the client FIFO, deferred output included, then relight. */
static void client_pump(void) {
	clin_update_drain();
	for(unsigned n = 0; !clin_rpc_flush_pending(); n++) {
		assert(n < 10000);
		clin_update_drain();
	}
	clin_update_drain();
	client_light_idle();
}

/* Server side settled: no queued generation light, no column owing a
 * republish of a changed sent snapshot. */
static bool server_settled(struct server_local* s) {
	struct server_world* w = &s->worlds[0];
	if(server_world_light_pending(w))
		return false;
	dict_server_chunks_it_t it;
	for(dict_server_chunks_it(it, w->chunks); !dict_server_chunks_end_p(it);
		dict_server_chunks_next(it)) {
		const struct server_chunk* c = &dict_server_chunks_ref(it)->value;
		if(c->sent && c->pub_debt)
			return false;
	}
	return true;
}

/* The whole current near view square is published: every column around the
 * player is server-sent and client-resident. Residency stability alone is not
 * completion -- a deferred near UNLOAD gates the near stream
 * (server_local.c near_unloads_flushed) while resident-but-unsent columns
 * leave the resident count unchanged. */
static bool view_square_published(struct server_local* s) {
	const w_coord_t px = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->player.x));
	const w_coord_t pz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->player.z));
	for(w_coord_t z = pz - MAX_VIEW_DISTANCE; z <= pz + MAX_VIEW_DISTANCE; z++)
		for(w_coord_t x = px - MAX_VIEW_DISTANCE; x <= px + MAX_VIEW_DISTANCE; x++) {
			const struct server_chunk* c
				= dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(x, z));
			if(!c || !c->sent
			   || !world_find_chunk(&gstate.world, x * CHUNK_SIZE, 0, z * CHUNK_SIZE))
				return false;
		}
	return true;
}

/* Setup failures are distinct from a successfully reproduced light mismatch. */
static void require(bool ok, const char* name, const char* reason) {
	if(!ok) {
		fprintf(stderr, "IN-004 SETUP: step %s: %s\n", name, reason);
		exit(2);
	}
}

static char first_red[256];
static bool compare_light(struct server_local* s, const char* name, bool initial) {
	unsigned columns = 0, stale_columns = 0;
	unsigned long sky_diff = 0, blk_diff = 0;
	bool reported = false;
	dict_server_chunks_it_t it;
	for(dict_server_chunks_it(it, s->worlds[0].chunks); !dict_server_chunks_end_p(it);
		dict_server_chunks_next(it)) {
		struct server_chunk* c = &dict_server_chunks_ref(it)->value;
		int64_t id = dict_server_chunks_ref(it)->key;
		int cx = S_CHUNK_X(id), cz = S_CHUNK_Z(id);
		if(!c->sent || !world_find_chunk(&gstate.world, cx * 16, 0, cz * 16))
			continue;
		columns++;
		bool stale = false;
		for(int lx = 0; lx < 16; lx++) for(int lz = 0; lz < 16; lz++)
			for(int y = 0; y < WORLD_HEIGHT; y++) {
				int x = cx * 16 + lx, z = cz * 16 + lz;
				size_t i = IDX(lx, y, lz);
				struct block_data b = world_get_block(&gstate.world, x, y, z);
				const uint8_t sv_sky = nibble_read(c->lighting_sky, i);
				const uint8_t sv_blk = nibble_read(c->lighting_torch, i);
				const bool ds = b.sky_light != sv_sky, db = b.torch_light != sv_blk;
				if(!ds && !db)
					continue;
				sky_diff += ds;
				blk_diff += db;
				stale = true;
				if(!reported) {
					printf("%s RED: step %s chunk (%d,%d) cell (%d,%d,%d) client=%u server=%u\n",
						initial ? "IN-003" : "IN-004", name, cx, cz, x, y, z,
						ds ? b.sky_light : b.torch_light, ds ? sv_sky : sv_blk);
					if(!first_red[0])
						snprintf(first_red, sizeof(first_red),
							"IN-004 RED: step %s chunk (%d,%d) cell (%d,%d,%d) client=%u server=%u (plane %s)",
							name, cx, cz, x, y, z, ds ? b.sky_light : b.torch_light,
							ds ? sv_sky : sv_blk, ds ? "Sky" : "Block");
					printf("  (plane %s)\n", ds ? "Sky" : "Block");
					reported = true;
				}
			}
		stale_columns += stale;
	}
	const unsigned want = (2 * MAX_VIEW_DISTANCE + 1) * (2 * MAX_VIEW_DISTANCE + 1);
	printf("IN-004: step %s: %u columns compared (view square %u), %u stale; stale cells Sky %lu Block %lu\n",
		name, columns, want, stale_columns, sky_diff, blk_diff);
	/* setup guard: the whole near view square was published and compared */
	require(columns >= want, name, "whole near view square must be compared");
	return reported;
}

/* Drain all four stages after each action, including publication that can
 * enqueue more client work. A stable count alone is insufficient after moving. */
static void settle(struct server_local* s, const char* name) {
	unsigned quiet = 0;
	size_t resident = dict_server_chunks_size(s->worlds[0].chunks);
	for(unsigned n = 0; n < 4000; n++) {
		tick(s); /* archive operations stay on the fixture's owning thread */
		client_pump();
		size_t now = dict_server_chunks_size(s->worlds[0].chunks);
		quiet = server_settled(s) && !s->anchor_near_owed[0]
			&& s->pending_near_unload_count == 0 && view_square_published(s)
			&& now == resident ? quiet + 1 : 0;
		resident = now;
		if(quiet == 8)
			return;
	}
	printf("IN-004 drain state: pending=%d fault=%d reason=%d near-owed=%u resident=%zu\n",
		server_world_light_pending(&s->worlds[0]), s->worlds[0].light_fault,
		s->worlds[0].light_fault_reason, s->anchor_near_owed[0], resident);
	require(false, name, "timeout draining server/publication/transport/client");
}

#define TARGET_CX (-MAX_VIEW_DISTANCE)
#define EDIT_X (TARGET_CX * CHUNK_SIZE + 8)
#define EDIT_Z 8
#define EDIT_Y (WORLD_HEIGHT - 6)

static unsigned target_snapshots, target_unloads;
static void edit_consumed(const struct client_rpc* rpc, void* unused) {
	consumed(rpc, unused);
	if(rpc->type == CRPC_CHUNK
	   && WCOORD_CHUNK_OFFSET(rpc->payload.chunk.x) == TARGET_CX
	   && WCOORD_CHUNK_OFFSET(rpc->payload.chunk.z) == 0)
		target_snapshots++;
	if(rpc->type == CRPC_UNLOAD_CHUNK
	   && rpc->payload.unload_chunk.x == TARGET_CX
	   && rpc->payload.unload_chunk.z == 0)
		target_unloads++;
}

static struct block_data probe(struct server_local* s) {
	struct block_data b;
	require(server_world_get_block(&s->worlds[0], EDIT_X, EDIT_Y - 1,
		EDIT_Z, &b), "probe", "target server cell absent");
	return b;
}

static void target_present(struct server_local* s, const char* name) {
	struct server_chunk* c = dict_server_chunks_get(s->worlds[0].chunks,
		S_CHUNK_ID(TARGET_CX, 0));
	require(c && c->sent && world_find_chunk(&gstate.world, EDIT_X, 0, EDIT_Z),
		name, "target must be published and present on both sides");
}

static void edit_case(struct server_local* s) {
	acknowledge(s); /* permit normal eviction and publication after loading */
	s->paused = false;
	s->player.y = WORLD_HEIGHT + PLAYER_EYE_HEIGHT; /* keep fixture body out of terrain */
	clin_test_set_consume_observer(edit_consumed, NULL);
	settle(s, "ready");
	target_present(s, "ready");
	compare_light(s, "ready", false);
	struct block_data before = probe(s);
	require(block_at(s, EDIT_X, EDIT_Y, EDIT_Z) == 0
		&& before.type == 0 && before.sky_light == 15 && before.torch_light == 0,
		"ready", "edit and probe cells must be open, sunlit and unlit by blocks");

	put_block(s, EDIT_X, EDIT_Y, EDIT_Z, 1, 0);
	settle(s, "stone");
	target_present(s, "stone");
	struct block_data after = probe(s);
	require(after.sky_light < before.sky_light, "stone", "stone must reduce Sky below it");
	compare_light(s, "stone", false);

	put_block(s, EDIT_X, EDIT_Y, EDIT_Z, 0, 0);
	settle(s, "remove-stone");
	target_present(s, "remove-stone");
	before = probe(s);
	require(before.sky_light > after.sky_light, "remove-stone", "removal must restore Sky");
	compare_light(s, "remove-stone", false);

	/* Wall-mounted torch with a real support; no unsupported fixture block. */
	struct block_data support_before, support_after;
	require(server_world_get_block(&s->worlds[0], EDIT_X + 1, EDIT_Y,
		EDIT_Z, &support_before) && support_before.type == 0,
		"torch-support", "support cell must initially be air");
	put_block(s, EDIT_X + 1, EDIT_Y, EDIT_Z, 1, 0);
	settle(s, "torch-support");
	target_present(s, "torch-support");
	require(server_world_get_block(&s->worlds[0], EDIT_X + 1, EDIT_Y,
		EDIT_Z, &support_after) && support_after.sky_light < support_before.sky_light,
		"torch-support", "support stone must reduce Sky in its cell");
	compare_light(s, "torch-support", false);
	before = probe(s);
	put_block(s, EDIT_X, EDIT_Y, EDIT_Z, 50, 2);
	settle(s, "torch");
	target_present(s, "torch");
	after = probe(s);
	require(after.torch_light > before.torch_light, "torch", "torch must increase Block");
	compare_light(s, "torch", false);

	/* Moving three columns puts this edge column beyond the keep/support ring. */
	s->player.x += 3 * CHUNK_SIZE;
	settle(s, "move-away");
	require(target_unloads > 0 && !world_find_chunk(&gstate.world, EDIT_X, 0, EDIT_Z)
		&& !dict_wsection_get(gstate.world.sections, SECTION_TO_ID(TARGET_CX, 0))
		&& !dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(TARGET_CX, 0)),
		"move-away", "target must really retire on server and client");
	compare_light(s, "move-away", false);
	printf("IN-004: target (%d,0) retired; unloads=%u\n", TARGET_CX, target_unloads);

	/* Server-side edit of the retired column, without adding a client watcher.
	 * Drain before scheduler eviction so the changed probe remains observable. */
	struct server_chunk* c = NULL;
	require(server_world_load_chunk(&s->worlds[0], TARGET_CX, 0, &c)
		&& c && !c->sent, "unwatched-edit", "reload must remain unwatched");
	before = probe(s);
	put_block(s, EDIT_X, EDIT_Y, EDIT_Z, 1, 0); /* removes torch and closes the sky */
	for(unsigned n = 0; server_world_light_pending(&s->worlds[0]); n++) {
		require(n < 4000, "unwatched-edit", "timeout draining unwatched lighting");
		server_world_light_drain(&s->worlds[0]);
	}
	after = probe(s);
	require(after.sky_light < before.sky_light && after.torch_light < before.torch_light,
		"unwatched-edit", "replacement must change both Sky and Block");
	settle(s, "unwatched-edit");
	require(!world_find_chunk(&gstate.world, EDIT_X, 0, EDIT_Z)
		&& !dict_wsection_get(gstate.world.sections, SECTION_TO_ID(TARGET_CX, 0)),
		"unwatched-edit", "editing must not re-admit client target");
	compare_light(s, "unwatched-edit", false);

	unsigned snapshots = target_snapshots;
	s->player.x -= 3 * CHUNK_SIZE;
	settle(s, "re-admit");
	target_present(s, "re-admit");
	require(target_snapshots > snapshots, "re-admit", "fresh CHUNK must reach client");
	struct block_data readmitted = probe(s);
	require(block_at(s, EDIT_X, EDIT_Y, EDIT_Z) == 1
		&& readmitted.sky_light == after.sky_light
		&& readmitted.torch_light == after.torch_light,
		"re-admit", "unwatched edit and its light must survive retirement");
	compare_light(s, "re-admit", false);
	printf("IN-004: target re-admitted with %u fresh snapshots\n", target_snapshots - snapshots);
	puts("IN-004 EDITS-RAN");
}

/* Replay the actual IN-004 load failure captured at (175,10,99): flowing
 * lava 10/meta0/Sky0/Block0 -> still lava 11/meta0/Sky0/Block0. Starve the
 * east support column instead of relying on the streaming thread's timing.
 * Beta MetadataChunkBlock.func_4127_a/doChunksNearChunkExist(x,0,z,1) skips
 * this boundary until that neighbor exists; BlockFlowing.func_30003_j still
 * publishes the ID conversion. Both citations: mcb173-retromcp client tree.
 * Keep the full-column comparison, including the six affected Block cells. */
static void starved_fluid_case(struct server_local* s) {
	struct block_data old = world_get_block(&gstate.world, 175, 10, 99);
	require(old.type == 10 && old.metadata == 0 && old.sky_light == 0
		&& old.torch_light == 0, "starved-fluid", "captured input differs");
	struct world_section* east = dict_wsection_get(gstate.world.sections,
		SECTION_TO_ID(11, 6));
	require(!east || east->is_far_lod, "starved-fluid",
		"east client neighbor must not be full");
	require(server_world_save_chunk(&s->worlds[0], true, 11, 6)
		&& !server_world_is_chunk_loaded(&s->worlds[0], 11, 6),
		"starved-fluid", "east server support must really retire");
	require(server_world_set_block_quiet(&s->worlds[0], 175, 10, 99,
		(struct block_data) {.type = 11}), "starved-fluid", "quiet conversion failed");
	require(server_world_light_drain(&s->worlds[0])
		&& !server_world_light_pending(&s->worlds[0]),
		"starved-fluid", "server lighting must drain");
	struct block_data live;
	require(server_world_get_block(&s->worlds[0], 175, 10, 99, &live)
		&& live.type == 11 && live.metadata == 0 && live.sky_light == 0
		&& live.torch_light == 0, "starved-fluid", "captured output differs");
	client_pump();
	struct block_data after = world_get_block(&gstate.world, 175, 10, 99);
	require(after.type == live.type && after.metadata == live.metadata,
		"starved-fluid", "actual consumer must install the phase update");
	compare_light(s, "starved-fluid", false);
}

static unsigned starved_sky_deltas;
static void starved_sky_consumed(const struct client_rpc* rpc, void* user) {
	consumed(rpc, user);
	if(rpc->type == CRPC_SET_BLOCK && rpc->payload.set_block.x == -119
		&& rpc->payload.set_block.y == 77 && rpc->payload.set_block.z == 112)
		starved_sky_deltas++;
}

/* Delay the neighbor's re-admission on unmodified seed-4242 terrain. The
 * captured AIR-delta class then reproduces ct12's exact (-119,68,111)
 * client=14/server=13 cell, without relying on scheduler timing. This is a
 * controlled publication schedule, not a recovered ct12 packet transcript. */
static void starved_sky_case(struct server_local* s) {
	struct server_world* w = &s->worlds[0];
	struct server_chunk* source = dict_server_chunks_get(w->chunks, S_CHUNK_ID(-8, 7));
	struct block_data air, expected;
	require(source && source->sent && server_world_get_block(w, -119, 77, 112, &air)
		&& air.type == 0 && air.metadata == 0,
		"starved-sky", "source must be real published air");
	require(server_world_get_block(w, -119, 68, 111, &expected)
		&& expected.sky_light == 13, "starved-sky", "original server input differs");
	struct chunk_rpc_slot* slot = clin_chunk_slot_acquire();
	/* Production copies after any older delta, never before it. This test
	 * pre-copies only because the delta below restores byte-identical state. */
	clin_chunk_slot_copy_local(slot, source);
	memset(slot->grass_i, 0, sizeof(slot->grass_i));
	memset(slot->grass_j, 0, sizeof(slot->grass_j));
	slot->piston_moving.count = 0;
	clin_test_set_consume_observer(starved_sky_consumed, NULL);
	clin_process(&(struct client_rpc) {.type = CRPC_UNLOAD_CHUNK,
		.payload.unload_chunk = {.x = -8, .z = 7}});
	source->sent = false;
	require(!dict_wsection_get(gstate.world.sections, SECTION_TO_ID(-8, 7)),
		"starved-sky", "source must really retire before the delta");
	/* Prime metadata quietly, then restore it through the real raw publisher:
	 * an identical write correctly emits nothing. The resulting AIR delta is
	 * the captured 0/0-light tuple; final IDs/metadata and all stored server
	 * light remain unchanged, with no simulation while CHUNK is withheld. */
	require(server_world_set_block_metadata_quiet(w, -119, 77, 112, 1),
		"starved-sky", "quiet metadata priming failed");
	require(server_world_set_block_silent(w, -119, 77, 112, (struct block_data) {0}),
		"starved-sky", "AIR publication failed");
	client_pump();
	check(starved_sky_deltas == 1, "actual local AIR envelope reaches the consumer");
	check(!dict_wsection_get(gstate.world.sections, SECTION_TO_ID(-8, 7)),
		"unwatched AIR delta creates no partial column");
	clin_process(&(struct client_rpc) {.type = CRPC_CHUNK,
		.payload.chunk = {.x = -8 * CHUNK_SIZE, .z = 7 * CHUNK_SIZE,
			.sx = CHUNK_SIZE, .sy = WORLD_HEIGHT, .sz = CHUNK_SIZE, .slot = slot}});
	source->sent = true;
	client_pump();
	struct block_data observed = world_get_block(&gstate.world, -119, 68, 111);
	printf("SKYRED original cell (-119,68,111): client=%u server=%u\n",
		observed.sky_light, expected.sky_light);
	check(observed.sky_light == expected.sky_light, "reported Sky cell matches server");
	compare_light(s, "starved-sky", false);
}

static struct client_rpc piston_replay_rpc;
static unsigned piston_replay_count;
static void piston_replay_consumed(const struct client_rpc* rpc, void* user) {
	consumed(rpc, user);
	if(rpc->type == CRPC_PISTON_MOVING) {
		piston_replay_rpc = *rpc;
		piston_replay_count++;
	}
}

static void piston_replay_install(struct server_local* s,
	struct server_chunk* c, int cx, int cz) {
	struct chunk_rpc_slot* slot = clin_chunk_slot_acquire();
	require(slot != NULL, "starved-piston", "snapshot slot unavailable");
	clin_chunk_slot_copy_local(slot, c);
	memset(slot->grass_i, 0, sizeof(slot->grass_i));
	memset(slot->grass_j, 0, sizeof(slot->grass_j));
	require(piston_moving_server_snapshot(s, cx, cz, &slot->piston_moving),
		"starved-piston", "moving snapshot failed");
	clin_process(&(struct client_rpc) {.type = CRPC_CHUNK,
		.payload.chunk = {.x = cx * CHUNK_SIZE, .z = cz * CHUNK_SIZE,
			.sx = CHUNK_SIZE, .sy = WORLD_HEIGHT, .sz = CHUNK_SIZE, .slot = slot}});
}

/* Replay an actual server extension envelope, with all of its settled server
 * planes. Beta ChunkProviderClient.provideChunk / EmptyChunk setters store
 * nothing outside loaded columns. Full local CHUNKs carry the moving sidecar,
 * so skipping the earlier delta must not lose the admitted piston state. */
static void starved_piston_case(struct server_local* s) {
	struct server_world* w = &s->worlds[0];
	clin_test_set_consume_observer(piston_replay_consumed, NULL);
	require(server_world_set_block_quiet(w, -120, 99, 113,
		(struct block_data) {.type = BLOCK_STONE}),
		"starved-piston", "torch support setup failed");
	require(server_world_set_block_quiet(w, -120, 100, 112,
		(struct block_data) {.type = BLOCK_PISTON_BASE, .metadata = 5})
		&& server_world_set_block_quiet(w, -120, 100, 113,
			(struct block_data) {.type = BLOCK_REDSTONE_TORCH_LIT, .metadata = 5}),
		"starved-piston", "real piston circuit setup failed");
	piston_server_neighbour_change(s,
		&(struct block_info) {.x = -120, .y = 100, .z = 112});
	require(server_world_light_drain(w), "starved-piston", "server light drain failed");
	client_pump();
	printf("SKYRED real piston envelopes=%u last=(%d,%d,%d)\n", piston_replay_count,
		piston_replay_rpc.payload.piston_moving.x, piston_replay_rpc.payload.piston_moving.y,
		piston_replay_rpc.payload.piston_moving.z);
	require(piston_replay_count == 1 && piston_replay_rpc.payload.piston_moving.x == -119
		&& piston_replay_rpc.payload.piston_moving.y == 100
		&& piston_replay_rpc.payload.piston_moving.z == 112,
		"starved-piston", "real extension must emit exactly the expected head");
	struct piston_moving_state emitted;
	require(piston_moving_wire_decode(&piston_replay_rpc.payload.piston_moving.state,
		&emitted) && emitted.stored_id == BLOCK_PISTON_HEAD && emitted.stored_meta == 5
		&& emitted.facing == 5 && emitted.flags == PISTON_MOVING_FLAG_EXTENDING
		&& emitted.current_progress == 0.0F && emitted.last_progress == 0.0F,
		"starved-piston", "real extension state differs");
	clin_test_set_consume_observer(NULL, NULL);
	for(unsigned far = 0; far < 2; far++) {
		/* Copy AFTER the real delta. Refresh every comparison column so this
		 * replay isolates consumer admission from unrelated publication timing. */
		dict_server_chunks_it_t it;
		for(dict_server_chunks_it(it, w->chunks); !dict_server_chunks_end_p(it);
			dict_server_chunks_next(it)) {
			struct server_chunk* c = &dict_server_chunks_ref(it)->value;
			int64_t id = dict_server_chunks_ref(it)->key;
			if(c->sent)
				piston_replay_install(s, c, S_CHUNK_X(id), S_CHUNK_Z(id));
		}
		client_pump();
		clin_process(&(struct client_rpc) {.type = CRPC_UNLOAD_CHUNK,
			.payload.unload_chunk = {.x = -8, .z = 7}});
		struct server_chunk* source = dict_server_chunks_get(w->chunks, S_CHUNK_ID(-8, 7));
		if(far) {
			uint8_t skin[CHUNK_SIZE * CHUNK_SIZE], top[CHUNK_SIZE * CHUNK_SIZE];
			uint8_t tint[CHUNK_SIZE * CHUNK_SIZE] = {0};
			for(int lx = 0; lx < CHUNK_SIZE; lx++) for(int lz = 0; lz < CHUNK_SIZE; lz++) {
				unsigned i = lx + lz * CHUNK_SIZE;
				skin[i] = source->heightmap[i] ? source->heightmap[i] - 1 : UINT8_MAX;
				top[i] = source->heightmap[i] ? source->ids[IDX(lx, skin[i], lz)] : 0;
			}
			require(world_build_far_section(&gstate.world, -8 * CHUNK_SIZE,
				7 * CHUNK_SIZE, skin, top, tint, tint), "starved-piston", "far setup failed");
		}
		require(!client_piston_moving_query(-119, 100, 112, NULL),
			"starved-piston", "unload must remove prior sidecar");
		size_t pending = stack_size(&gstate.world.lighting_updates);
		clin_process(&piston_replay_rpc);
		check(stack_size(&gstate.world.lighting_updates) == pending,
			"unadmitted piston adds no lighting seed");
		struct world_section* section = dict_wsection_get(gstate.world.sections, SECTION_TO_ID(-8, 7));
		check(far ? section && section->is_far_lod : section == NULL,
			"unadmitted piston creates no partial column or promotion");
		check(!client_piston_moving_query(-119, 100, 112, NULL),
			"unadmitted piston creates no sidecar");
		client_pump();
		piston_replay_install(s, source, -8, 7);
		client_pump();
		struct piston_moving_state moving;
		struct piston_moving_wire_state wire;
		check(client_piston_moving_query(-119, 100, 112, &moving)
			&& piston_moving_wire_encode(&wire, &moving)
			&& !memcmp(&wire, &piston_replay_rpc.payload.piston_moving.state, sizeof(wire)),
			"full admission restores the exact moving-piston sidecar");
		struct block_data admitted = world_get_block(&gstate.world, -119, 100, 112);
		check(admitted.type == BLOCK_PISTON_MOVING
			&& admitted.metadata == emitted.stored_meta,
			"full admission restores the moving-piston voxel");
		compare_light(s, far ? "piston-replay-far" : "piston-replay-absent", false);
	}
}

/* Retained seed-4242 server planes from witness-matrix-4, repeat-away-7,
 * plus its actual AIR delta (185,77,-124). The server's stored bytes are
 * the expected publication [Beta Chunk.getChunkData]; they are deliberately
 * not replaced with a client-computed fixed point. Delay the source CHUNK
 * while applying that delta, then admit the complete column. Before SKYRED,
 * the absent-column replay leaves 57 stale Sky cells in neighboring columns.
 * The far variant also covers a queued delta surviving skin promotion. */
#define REPLAY_CELLS (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
struct replay_column {
	int32_t x, z;
	uint8_t ids[REPLAY_CELLS], metadata[REPLAY_CELLS / 2];
	uint8_t sky[REPLAY_CELLS / 2], torch[REPLAY_CELLS / 2];
	uint8_t height[CHUNK_SIZE * CHUNK_SIZE];
};

static void replay_read(gzFile file, void* data, unsigned size) {
	require(gzread(file, data, size) == (int)size, "sky-replay", "truncated capture");
}

static uint32_t replay_u32(gzFile file) {
	uint8_t p[4];
	replay_read(file, p, sizeof(p));
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
		| (uint32_t)p[3] << 24;
}

static void replay_install(const struct replay_column* c) {
	struct chunk_rpc_slot* slot = clin_chunk_slot_acquire();
	assert(slot && !slot->backing);
	memcpy(slot->ids, c->ids, sizeof(c->ids));
	memcpy(slot->metadata, c->metadata, sizeof(c->metadata));
	memcpy(slot->lighting_sky, c->sky, sizeof(c->sky));
	memcpy(slot->lighting_torch, c->torch, sizeof(c->torch));
	memcpy(slot->heightmap, c->height, sizeof(c->height));
	memset(slot->grass_i, 0, sizeof(slot->grass_i));
	memset(slot->grass_j, 0, sizeof(slot->grass_j));
	slot->piston_moving.count = 0;
	clin_process(&(struct client_rpc) {.type = CRPC_CHUNK,
		.payload.chunk = {.x = c->x * CHUNK_SIZE, .z = c->z * CHUNK_SIZE,
			.sx = CHUNK_SIZE, .sy = WORLD_HEIGHT, .sz = CHUNK_SIZE, .slot = slot}});
}

static int sky_replay(const char* path, bool far) {
	gzFile file = gzopen(path, "rb");
	require(file != NULL, "sky-replay", "capture open failed");
	char magic[8];
	replay_read(file, magic, sizeof(magic));
	require(!memcmp(magic, "SKYR0001", sizeof(magic)), "sky-replay", "capture version");
	int32_t x = (int32_t)replay_u32(file), y = (int32_t)replay_u32(file);
	int32_t z = (int32_t)replay_u32(file);
	uint8_t delta[4];
	replay_read(file, delta, sizeof(delta));
	unsigned count = replay_u32(file);
	require(count == 25, "sky-replay", "capture must contain all 25 columns");
	struct replay_column* columns = calloc(count, sizeof(*columns));
	require(columns != NULL, "sky-replay", "capture allocation failed");
	struct replay_column* late = NULL;
	for(unsigned k = 0; k < count; k++) {
		struct replay_column* c = &columns[k];
		c->x = (int32_t)replay_u32(file);
		c->z = (int32_t)replay_u32(file);
		replay_read(file, c->ids, sizeof(c->ids));
		replay_read(file, c->metadata, sizeof(c->metadata));
		replay_read(file, c->sky, sizeof(c->sky));
		replay_read(file, c->torch, sizeof(c->torch));
		replay_read(file, c->height, sizeof(c->height));
		if(c->x == WCOORD_CHUNK_OFFSET(x) && c->z == WCOORD_CHUNK_OFFSET(z))
			late = c;
		else
			replay_install(c);
	}
	uint8_t extra;
	require(gzread(file, &extra, 1) == 0 && gzclose(file) == Z_OK,
		"sky-replay", "capture tail or close failed");
	require(late != NULL, "sky-replay", "deferred column missing from capture");
	if(far) {
		uint8_t skin[CHUNK_SIZE * CHUNK_SIZE], top[CHUNK_SIZE * CHUNK_SIZE];
		for(int lx = 0; lx < CHUNK_SIZE; lx++) for(int lz = 0; lz < CHUNK_SIZE; lz++) {
			unsigned i = lx + lz * CHUNK_SIZE;
			skin[i] = late->height[i] ? late->height[i] - 1 : UINT8_MAX;
			top[i] = late->height[i] ? late->ids[IDX(lx, skin[i], lz)] : 0;
		}
		uint8_t tint[CHUNK_SIZE * CHUNK_SIZE] = {0};
		require(world_build_far_section(&gstate.world, late->x * CHUNK_SIZE,
			late->z * CHUNK_SIZE, skin, top, tint, tint), "sky-replay", "far setup failed");
	}
	size_t pending = stack_size(&gstate.world.lighting_updates);
	clin_process(&(struct client_rpc) {.type = CRPC_SET_BLOCK,
		.payload.set_block = {.x = x, .y = y, .z = z,
			.block = {.type = delta[0], .metadata = delta[1],
				.sky_light = delta[2], .torch_light = delta[3]}}});
	check(stack_size(&gstate.world.lighting_updates) == pending,
		"local delta before full admission adds no lighting seed");
	struct world_section* section = dict_wsection_get(gstate.world.sections,
		SECTION_TO_ID(late->x, late->z));
	check(far ? section && section->is_far_lod : section == NULL,
		"local delta does not create or promote a voxel column");
	if(!far)
		client_pump(); /* old code spreads bogus light before the full snapshot */
	replay_install(late);
	client_pump();
	unsigned sky = 0, torch = 0, blocks = 0;
	for(unsigned k = 0; k < count; k++) {
		const struct replay_column* c = &columns[k];
		for(int lx = 0; lx < CHUNK_SIZE; lx++) for(int lz = 0; lz < CHUNK_SIZE; lz++)
			for(int ly = 0; ly < WORLD_HEIGHT; ly++) {
				size_t i = IDX(lx, ly, lz);
				struct block_data b = world_get_block(&gstate.world,
					c->x * CHUNK_SIZE + lx, ly, c->z * CHUNK_SIZE + lz);
				if(b.sky_light != nibble_read(c->sky, i)) {
					if(!sky)
						printf("SKYRED REPLAY RED cell (%d,%d,%d) client=%u server=%u (Sky)\n",
							c->x * CHUNK_SIZE + lx, ly, c->z * CHUNK_SIZE + lz,
							b.sky_light, nibble_read(c->sky, i));
					sky++;
				}
				torch += b.torch_light != nibble_read(c->torch, i);
				blocks += b.type != c->ids[i] || b.metadata != nibble_read(c->metadata, i);
			}
	}
	printf("SKYRED REPLAY %s: %u columns compared; Sky %u Block %u blocks/metadata %u\n",
		far ? "far" : "absent", count, sky, torch, blocks);
	check(!world_light_repair_pending(&gstate.world), "replay has no parked light repair");
	free(columns);
	return sky || torch || blocks || failures ? 1 : 0;
}

int main(int argc, char** argv) {
	harness_init();
	if(argc == 4 && !strcmp(argv[1], "sky-replay"))
		return sky_replay(argv[2], !strcmp(argv[3], "far"));
	struct server_local* s = split_fixture();
	/* real terrain, seed 4242 (the fixture's own world is superflat) */
	server_world_discard(&s->worlds[0]);
	string_t path;
	string_init_set_str(path, split_path);
	assert(server_world_create_with_populate_scratch(&s->worlds[0], path,
		WORLD_DIM_OVERWORLD, SEED, false, s->world_populate_scratch));
	string_clear(path);
	s->worlds[0].local = s;
	s->worlds[0].session = s;
	b1_bind_client_world(&s->worlds[0]);
	/* the session's own stamped WORLD_RESET (server_local.c session start) */
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset.dimension = WORLD_DIM_OVERWORLD,
		.payload.world_reset.world_index = s->worlds[0].world_index,
		.payload.world_reset.world_generation = s->worlds[0].generation});
	s->paused = true; /* transport only: the load stream, no simulation */

	/* 1. the production load: stream the view square until the input-handoff
	 *    marker reaches the client */
	stream_to_marker(s);
	/* 2. let the rest of the load stream (far ring generation lighting across
	 *    into sent columns), generation light and its republish settle; still
	 *    the loading phase. Settled = no light queued, no republish owed, and
	 *    no new column admitted, for 8 consecutive updates. */
	unsigned updates = 0, quiet = 0;
	size_t resident = dict_server_chunks_size(s->worlds[0].chunks);
	while(quiet < 8) {
		step(s);
		size_t now = dict_server_chunks_size(s->worlds[0].chunks);
		quiet = server_settled(s) && now == resident ? quiet + 1 : 0;
		resident = now;
		assert(++updates < 4000 && "server load never settled");
	}
	client_pump();
	printf("IN-003: seed %d loaded; %u settle updates after the marker, %zu server columns\n",
		SEED, updates, resident);

	bool initial_red = compare_light(s, "initial", true);
	if(!initial_red)
		puts("IN-003 PASS: every client column's Sky and Block equal the server's stored light");
	if(argc == 2 && !strcmp(argv[1], "starved-fluid"))
		starved_fluid_case(s);
	else if(argc == 2 && !strcmp(argv[1], "starved-sky")) {
		starved_sky_case(s);
		starved_piston_case(s);
	} else if(argc == 2 && !strcmp(argv[1], "starved-piston"))
		starved_piston_case(s);
	else
		edit_case(s);
	clin_test_set_consume_observer(NULL, NULL);
	teardown(s);
	if(first_red[0] || failures) {
		if(first_red[0])
			puts(first_red);
		return 1;
	}
	puts("IN-004 PASS");
	return 0;
}
