/* GPL-3.0-or-later. S7 (CAUSE-B8): the dawn/dusk phase transition is a no-op.
 *
 * Beta 1.7.3 has no per-block day/night callback. World.tick
 * (minecraft_server/src/net/minecraft/src/World.java:1489-1527, client
 * World.java:1739-1777) only recomputes skylightSubtracted via
 * calculateSkylightSubtracted(1.0F) and advances the world time; Block.java
 * declares no onDay/onNight-style hook (its World-taking methods are
 * updateTick, randomDisplayTick, onNeighborBlockChange, onBlockAdded, ...).
 * CaveWii's server_world_run_phase_transition walked every loaded chunk x
 * 16x16x128 at each edge looking for a block with onDay/onNight; none exists,
 * so on the Wii it was ~290 ms of dead work per edge (B8 WT spikes).
 *
 * Proof (T1, byte-identical simulation):
 *   1. no registered block has the callback (block_any_day_night_callback()
 *      is false), so a future callback breaks this test loudly;
 *   2. a seed-12345 world ticked across world_time 13000, 24000, 37000 and
 *      48000 with the scan FORCED ON (a counting no-op onDay/onNight installed
 *      on bedrock, which the generated world contains, so the scan really walks
 *      and dispatches) equals the same world with the new skip: every loaded
 *      block id/metadata/sky/block light, the scheduled-tick ring, the world and
 *      session RNG state, and the server->client RPC stream (type sequence plus
 *      CRPC_SET_BLOCK coordinates/blocks);
 *   3. timing: the skip-mode edge tick costs well under half the forced-scan
 *      edge tick (RED before the fix: both modes walked the volume). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <m-lib/m-string.h>
#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "platform/thread.h"
#include "platform/time.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#define RADIUS 5 /* chunks -5..4 x -5..4 = 100 loaded chunks */

static struct server_local session;

static void* consume(void* unused) {
	(void)unused;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

static uint64_t fnv(uint64_t h, const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t i = 0; i < n; i++) { h ^= b[i]; h *= UINT64_C(0x100000001b3); }
	return h;
}
#define FNV0 UINT64_C(0xcbf29ce484222325)
#define MIX(h, v) do { __typeof__(v) mix_v_ = (v); h = fnv(h, &mix_v_, sizeof mix_v_); } while(0)

static uint64_t rpc_hash;
static unsigned long rpc_count;
static void observe(const struct client_rpc* call, void* user) {
	(void)user;
	int32_t t = (int32_t)call->type;
	MIX(rpc_hash, t);
	MIX(rpc_hash, call->world_index);
	if(call->type == CRPC_SET_BLOCK) {
		MIX(rpc_hash, (int32_t)call->payload.set_block.x);
		MIX(rpc_hash, (int32_t)call->payload.set_block.y);
		MIX(rpc_hash, (int32_t)call->payload.set_block.z);
		MIX(rpc_hash, call->payload.set_block.block.type);
		MIX(rpc_hash, (uint8_t)call->payload.set_block.block.metadata);
	}
	rpc_count++;
}

static unsigned long cb_day, cb_night;
static void count_day(struct server_local* s, struct block_info* info) {
	(void)s; (void)info; cb_day++;
}
static void count_night(struct server_local* s, struct block_info* info) {
	(void)s; (void)info; cb_night++;
}

struct digest {
	uint64_t blocks, ticks, rng, rpc;
	unsigned long rpc_count, chunks, block_cells;
	uint64_t edge_us[4], plain_us; /* edge ticks; fastest plain tick */
	size_t tick_count, tick_head, tick_kept, tick_cap;
	struct scheduled_tick ring[4096];
};

static void digest_world(struct server_world* w, struct digest* d) {
	uint64_t h = FNV0;
	unsigned long chunks = 0, cells = 0;
	for(int cx = -RADIUS; cx < RADIUS; cx++)
		for(int cz = -RADIUS; cz < RADIUS; cz++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
			assert(sc);
			chunks++;
			for(int x = 0; x < CHUNK_SIZE; x++)
				for(int z = 0; z < CHUNK_SIZE; z++)
					for(int y = 0; y < WORLD_HEIGHT; y++) {
						struct block_data b = {0};
						bool ok = server_world_get_block(w, cx * CHUNK_SIZE + x, y,
														 cz * CHUNK_SIZE + z, &b);
						MIX(h, (uint8_t)ok);
						MIX(h, b.type);
						MIX(h, (uint8_t)b.metadata);
						MIX(h, (uint8_t)b.sky_light);
						MIX(h, (uint8_t)b.torch_light);
						cells++;
					}
		}
	d->blocks = h;
	d->chunks = chunks;
	d->block_cells = cells;
	h = FNV0;
	MIX(h, (uint64_t)w->scheduled_tick_count);
	MIX(h, (uint64_t)w->scheduled_tick_kept);
	MIX(h, w->scheduled_tick_drops);
	/* the live window, in queue order (slots outside it are stale storage) */
	for(size_t i = 0; i < w->scheduled_tick_count; i++) {
		const struct scheduled_tick* t
			= &w->scheduled_ticks[(w->scheduled_tick_head + i) % w->scheduled_tick_capacity];
		MIX(h, (int32_t)t->x); MIX(h, (int32_t)t->y); MIX(h, (int32_t)t->z);
		MIX(h, t->fire_at_tick); MIX(h, t->block_type); MIX(h, t->queue_flags);
	}
	d->ticks = h;
	d->tick_count = w->scheduled_tick_count;
	d->tick_head = w->scheduled_tick_head;
	d->tick_kept = w->scheduled_tick_kept;
	d->tick_cap = w->scheduled_tick_capacity;
	for(size_t i = 0; i < w->scheduled_tick_count && i < 4096; i++)
		d->ring[i] = w->scheduled_ticks[(w->scheduled_tick_head + i) % w->scheduled_tick_capacity];
	h = FNV0;
	MIX(h, w->rand.seed);
	MIX(h, session.rand_src.seed);
	MIX(h, w->current_tick);
	MIX(h, (uint8_t)w->is_day_phase);
	d->rng = h;
	d->rpc = rpc_hash;
	d->rpc_count = rpc_count;
}

static uint64_t timed_tick(struct server_world* w, uint64_t t) {
	session.world_time = t;
	ptime_t a = time_get();
	/* the production block-tick service: server_world_tick (clock, phase
	 * edge, scheduled ticks) then the anchored random pass around (0,0) */
	(void)server_local_world_block_ticks_w(&session, w, true, 0, 0);
	return time_diff_us(a, time_get());
}

/* edges at 13000 (dusk), 24000 (dawn), 37000 (dusk), 48000 (dawn) */
static const uint64_t edges[4] = {13000, 24000, 37000, 48000};

static void run(bool forced, struct digest* d) {
	struct block* bedrock = blocks[BLOCK_BEDROCK];
	assert(bedrock && !bedrock->onDay && !bedrock->onNight);
	if(forced) {
		bedrock->onDay = count_day;
		bedrock->onNight = count_night;
	}
	blocks_rebuild_callback_tables();
	assert(block_any_day_night_callback() == forced);

	char dir[256];
	test_fixture_dir(forced ? "day_night_noop_forced" : "day_night_noop_skip", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	memset(&session, 0, sizeof session);
	dict_entity_init(session.entities);
	assert(server_local_te_tables_init_heap(&session));
	string_t level;
	string_init_set_str(level, dir);
	struct server_world* w = &session.worlds[0];
	server_world_create(w, level, WORLD_DIM_OVERWORLD, 12345, false);
	string_clear(level);
	w->session = w->local = &session;
	jrand_set_seed(&w->rand, 12345);
	session.scheduled_tick_budget = 128;
	session.rand_src.seed = 0x9E11u;
	session.world_time = 12900;
	server_local_skylight_recompute(&session);
	for(int cx = -RADIUS; cx < RADIUS; cx++)
		for(int cz = -RADIUS; cz < RADIUS; cz++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(w, cx, cz, &sc) && sc);
		}

	rpc_hash = FNV0;
	rpc_count = 0;
	cb_day = cb_night = 0;
	clin_test_set_rpc_observer(observe, NULL);
	const uint64_t rand0 = session.rand_src.seed, wrand0 = w->rand.seed;
	uint64_t plain_min = UINT64_MAX;
	for(int e = 0; e < 4; e++) {
		for(uint64_t t = edges[e] - 40; t < edges[e] + 40; t++) {
			uint64_t us = timed_tick(w, t);
			if(t == edges[e]) d->edge_us[e] = us;
			else if(us < plain_min) plain_min = us;
		}
	}
	clin_test_set_rpc_observer(NULL, NULL);
	d->plain_us = plain_min;
	digest_world(w, d);
	/* the simulation really ran (random pass drew; world RNG state recorded) */
	printf("  %s: random-tick RNG %s, world RNG %s, %zu scheduled ticks pending\n",
		   forced ? "forced" : "skip", session.rand_src.seed != rand0 ? "advanced" : "UNCHANGED",
		   w->rand.seed != wrand0 ? "advanced" : "unchanged", w->scheduled_tick_count);
	assert(session.rand_src.seed != rand0);

	if(forced) {
		/* the forced scan really ran: every edge dispatched on bedrock */
		printf("  forced scan dispatched onDay %lu, onNight %lu times\n", cb_day, cb_night);
		assert(cb_day > 0 && cb_night > 0);
		bedrock->onDay = NULL;
		bedrock->onNight = NULL;
		blocks_rebuild_callback_tables();
	} else {
		assert(cb_day == 0 && cb_night == 0);
	}
	assert(!block_any_day_night_callback());

	server_world_discard(w);
	dict_entity_clear(session.entities);
	te_grow_ctx_free(&session.te_grow);
	test_fixture_dir_cleanup(dir);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init() && svin_init());
	blocks_init();
	items_init();

	/* 1. Beta has no per-block day/night hook; neither may CaveWii. */
	int with_cb = 0;
	for(int k = 0; k < 256; k++)
		if(block_has_day_night_callback((uint8_t)k)) {
			printf("FAIL: block %d registers onDay/onNight\n", k);
			with_cb++;
		}
	if(with_cb || block_any_day_night_callback()) {
		puts("FAIL: a block has a day/night callback (Beta 1.7.3 has none)");
		return 1;
	}

	struct thread drain;
	assert(thread_create(&drain, consume, NULL, 64));
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);

	/* CW_S7_CONTROL=1: both runs skip (a determinism control for diagnosis) */
	const char* control = getenv("CW_S7_CONTROL");
	bool control_mode = control && control[0] == '1';
	static struct digest forced, skip;
	run(!control_mode, &forced);
	run(false, &skip);
	printf("  ring: forced count %zu head %zu kept %zu cap %zu; skip count %zu head %zu kept %zu cap %zu\n",
		   forced.tick_count, forced.tick_head, forced.tick_kept, forced.tick_cap,
		   skip.tick_count, skip.tick_head, skip.tick_kept, skip.tick_cap);
	for(size_t i = 0; i < forced.tick_count && i < skip.tick_count && i < 4096; i++) {
		const struct scheduled_tick *a = &forced.ring[i], *b = &skip.ring[i];
		if(a->x != b->x || a->y != b->y || a->z != b->z || a->fire_at_tick != b->fire_at_tick
		   || a->block_type != b->block_type || a->queue_flags != b->queue_flags) {
			printf("  first live-ring diff at %zu: forced (%d,%d,%d) at %u id %u f%u; skip (%d,%d,%d) at %u id %u f%u\n",
				   i, a->x, a->y, a->z, a->fire_at_tick, a->block_type, a->queue_flags,
				   b->x, b->y, b->z, b->fire_at_tick, b->block_type, b->queue_flags);
			break;
		}
	}

	int bad = 0;
#define SAME(f) do { if(forced.f != skip.f) { \
		printf("DIFF %s: forced %llx skip %llx\n", #f, \
			   (unsigned long long)forced.f, (unsigned long long)skip.f); bad++; } } while(0)
	SAME(blocks); SAME(ticks); SAME(rng); SAME(rpc); SAME(rpc_count);
	SAME(chunks); SAME(block_cells);
#undef SAME
	printf("  %lu chunks, %lu cells, %lu RPCs, blocks %016llx ticks %016llx rng %016llx rpc %016llx\n",
		   skip.chunks, skip.block_cells, skip.rpc_count,
		   (unsigned long long)skip.blocks, (unsigned long long)skip.ticks,
		   (unsigned long long)skip.rng, (unsigned long long)skip.rpc);

	/* 3. timing (PC): the edge tick no longer walks the loaded volume */
	uint64_t fsum = 0, ssum = 0;
	for(int e = 0; e < 4; e++) {
		printf("  edge %llu: forced-scan tick %llu us, skip tick %llu us\n",
			   (unsigned long long)edges[e], (unsigned long long)forced.edge_us[e],
			   (unsigned long long)skip.edge_us[e]);
		fsum += forced.edge_us[e];
		ssum += skip.edge_us[e];
	}
	printf("  fastest plain tick: forced run %llu us, skip run %llu us\n",
		   (unsigned long long)forced.plain_us, (unsigned long long)skip.plain_us);
	printf("  edge tick sum: forced-scan %llu us, skip %llu us\n",
		   (unsigned long long)fsum, (unsigned long long)ssum);
	if(!(ssum * 2 < fsum)) {
		printf("FAIL: skip-mode edge ticks (%llu us) are not under half the forced scan (%llu us): "
			   "the phase transition still walks the loaded volume\n",
			   (unsigned long long)ssum, (unsigned long long)fsum);
		bad++;
	}
	if(bad) {
		printf("FAIL: %d check(s)\n", bad);
		return 1;
	}
	puts("PASS: no block has a day/night callback; seed 12345 across 13000/24000/37000/48000 is "
		 "byte-identical with the scan forced on vs skipped; the edge tick no longer scans");
	return 0;
}
