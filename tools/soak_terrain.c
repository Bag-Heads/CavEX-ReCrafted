/* GPL-3.0-or-later. Offline real-terrain capture for plan_soak_route.py.
 *
 * Uses the SAME production load/population path and pooled engine as
 * tests/test_worldgen_jar_parity.c, including fluid springs, snow and the
 * shared Nether provider RNG. The legacy geometry mode has no simulation
 * ticks or authored blocks. --fixture uses the existing diagnostic portal
 * demo and records its setup ticks; --capture-save retains terrain in an
 * explicitly owned save clone. Both new modes use a full production session.
 *
 * Usage: dump_soak_terrain seed overworld|nether x0 z0 x1 z1
 *                          output.bin manifest.json new_scratch_directory
 * Bounds are inclusive CHUNK coordinates. One terrain/population halo is
 * loaded x-major/z-minor before exporting the interior in the same order.
 * Pending light is drained every 32 loads and at completion, preserving the
 * real provider's finite reservation bound instead of accumulating an entire
 * multi-thousand-chunk world's work without any server light boundary.
 * Nether decorations depend on this history; another load order can differ.
 *
 * Binary v1 (all integers little endian): CWSOAK1\0, i64 seed,
 * i32 dimension,x0,z0,x1,z1, u32 count; then count records:
 * i32 cx,cz, u8 ids[32768] (x<<11|z<<7|y), u8 biomes[256] (x*16+z).
 * Metadata/light/entities are intentionally absent: this is route geometry,
 * not a save exporter. A successful manifest is the completion marker.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include "block/blocks.h"
#include "item/items.h"
#include "item/recipe.h"
#include "entity/combat.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_local_guest.h"
#include "network/server_transfer.h"
#include "network/portal_teleporter.h"
#include "network/server_world.h"
#include "platform/thread.h"
#include "worldgen/worldgen.h"
#include "soak_terrain_build.h"

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

/* A deliberate admission bound, not an approximation: larger domains must
 * be explicitly split by the caller. No output is published for a refusal. */
#define MAX_RESIDENT_CHUNKS 4096
static unsigned resident_budget = MAX_RESIDENT_CHUNKS;
static size_t resident_high_water;
static struct server_local session;
static bool drain_stop;

static void* consume(void* unused) {
	(void)unused;
	while(!__atomic_load_n(&drain_stop, __ATOMIC_ACQUIRE)) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static bool integer(const char* s, int64_t* out) {
	char* end;
	errno = 0;
	long long n = strtoll(s, &end, 10);
	if(errno || end == s || *end)
		return false;
	*out = (int64_t)n;
	return true;
}

/* O_EXCL resolves aliases in the filesystem (including Windows case aliases)
 * and closes the stat/fopen race. Never open an existing capture for writing. */
static FILE* create_output(const char* path) {
#ifdef _WIN32
	int fd = _open(path, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY,
		_S_IREAD | _S_IWRITE);
	if(fd < 0)
		return NULL;
	FILE* f = _fdopen(fd, "wb");
	int saved_errno = errno;
	if(!f)
		_close(fd);
#else
	int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0666);
	if(fd < 0)
		return NULL;
	FILE* f = fdopen(fd, "wb");
	int saved_errno = errno;
	if(!f)
		close(fd);
#endif
	if(!f) {
		(void)remove(path); /* only the empty file this call just created */
		errno = saved_errno;
	}
	return f;
}

static bool bytes(FILE* f, const void* p, size_t n) {
	return fwrite(p, 1, n, f) == n;
}

static bool le32(FILE* f, uint32_t n) {
	uint8_t b[4];
	for(unsigned i = 0; i < 4; i++)
		b[i] = (uint8_t)(n >> (8 * i));
	return bytes(f, b, sizeof b);
}

static bool le64(FILE* f, uint64_t n) {
	return le32(f, (uint32_t)n) && le32(f, (uint32_t)(n >> 32));
}

static bool healthy(struct server_world* w, const char* where, int x, int z) {
	if(!w->light_fault && !w->gen_storage_failed)
		return true;
	fprintf(stderr, "FAIL %s chunk=%d,%d light_fault=%u storage_failed=%u "
		"storage_cause=%u storage_site=%u generation_regions=%zu "
		"generation_peak=%zu seeds=%zu pins=%zu\n", where, x, z,
		(unsigned)w->light_fault_reason, (unsigned)w->gen_storage_failed,
		(unsigned)w->gen_storage_cause, (unsigned)w->gen_storage_site,
		w->generation_light_n, w->generation_light_stat[2],
		w->light_seed_n, w->light_pin_n);
	return false;
}

/* Full-session fixture modes deliberately use production initialization and
 * Save-and-quit. Remaining session-lifetime constructor buffers are reclaimed
 * at one-shot process exit; shutdown() is not a session destructor. */
static uint32_t input_epoch;
static void handoff_observer(const struct client_rpc* rpc, void* unused) {
	(void)unused;
	if(rpc->type == CRPC_PLAYER_POS && rpc->payload.player_pos.input_epoch)
		input_epoch = rpc->payload.player_pos.input_epoch;
}

static bool full_init(struct thread* drain) {
	if(!clin_init() || !svin_init()) return false;
	blocks_init(); items_init(); recipe_init();
	if(!thread_create(drain, consume, NULL, 64)) return false;
	/* Includes TE tables: never call te_tables_init a second time here. */
	server_local_test_create_without_thread(&session, false, false, false,
		false, false, false, false);
	session.far_view_distance = MAX_VIEW_DISTANCE;
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	clin_test_set_rpc_observer(handoff_observer, NULL);
	return session.world_populate_scratch && session.te_grow.kinds;
}

static bool full_stop(struct thread* drain) {
	bool ok = server_local_checkpoint_drain(&session);
	if(!ok) fprintf(stderr, "FAIL shutdown checkpoint drain\n");
	server_local_shutdown(&session);
	clin_test_set_rpc_observer(NULL, NULL);
	__atomic_store_n(&drain_stop, true, __ATOMIC_RELEASE);
	thread_join(drain);
	return ok;
}

static size_t residents(void) {
	size_t n = 0;
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
		if(server_world_chunks_ready(&session.worlds[k]))
			n += dict_server_chunks_size(session.worlds[k].chunks);
	if(n > resident_high_water) resident_high_water = n;
	return n;
}

static bool bounded_load(struct server_world* w, int x, int z,
	struct server_chunk** out) {
	if(residents() >= resident_budget
	   && !dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z))) {
		fprintf(stderr, "FAIL total resident admission bound=%d chunk=%d,%d\n",
			resident_budget, x, z);
		return false;
	}
	return server_world_load_chunk(w, x, z, out) && *out
		&& residents() <= resident_budget && healthy(w, "owned_load", x, z);
}

static bool full_load(const char* path, int64_t seed) {
	string_t name;
	string_init_set_str(name, path);
	input_epoch = 0;
	bool ok = server_local_load_world_impl(&session, name);
	string_clear(name);
	if(!ok) return false;
	int64_t disk_seed = 0;
	int generator = 0;
	if(!level_archive_read(&session.level, LEVEL_RANDOM_SEED, &disk_seed, 0)
	   || !level_archive_read(&session.level, LEVEL_CAVEWII_GENERATOR, &generator, 0)
	   || disk_seed != seed || session.world.seed != seed
	   || generator != CAVEWII_GENERATOR_B173 || session.world.superflat
	   || session.creative_mode) return false;
	for(unsigned tick = 0; tick < 10000; tick++) {
		if(session.player.finished_loading && input_epoch) {
			if(input_epoch != session.input_ack_pending) return false;
			struct server_rpc ack = {.type = SRPC_INPUT_READY,
				.payload.input_ready.epoch = input_epoch};
			server_local_test_process_rpc(&session, &ack);
			session.paused = true;
			return !session.input_ack_pending
				&& session.world_switch_phase == SERVER_WORLD_SWITCH_IDLE;
		}
		session.paused = false;
		server_local_test_update_once(&session);
		session.paused = true;
		if(residents() > resident_budget || !healthy(&session.world, "reload", 0, 0))
			return false;
	}
	fprintf(stderr, "FAIL reload input handoff deadline\n");
	return false;
}

struct actor_pose {
	double x, y, z;
	float rx, ry;
	int dim;
};
static struct actor_pose actor_pose(const struct server_player* p) {
	return (struct actor_pose){p->x, p->y, p->z, p->rx, p->ry, p->dimension};
}
static bool same_actor(const struct server_player* p, const struct actor_pose* a) {
	return p && p->has_pos && p->x == a->x && p->y == a->y && p->z == a->z
		&& p->rx == a->rx && p->ry == a->ry && (int)p->dimension == a->dim;
}

/* Canonical NBT compares every supported TE payload, including chest item
 * Damage/Count and MobSpawner EntityId/Delay. Sorting removes slab-row order
 * from this internal CRC diagnostic; Python seals final files with SHA256. */
static int te_position_compare(const void* a, const void* b) {
	int32_t pa[3], pb[3];
	memcpy(pa, a, sizeof pa); memcpy(pb, b, sizeof pb);
	for(unsigned k = 0; k < 3; k++)
		if(pa[k] != pb[k]) return pa[k] < pb[k] ? -1 : 1;
	return 0;
}
static bool gathered_te_crc(struct chunk_tile_entities te, int x, int z, uint32_t* sum,
	unsigned* chests, unsigned* spawners) {
#define SORT_TE(member, count) do { if(te.count > 1) \
	qsort(te.member, (size_t)te.count, sizeof(*te.member), te_position_compare); } while(0)
	SORT_TE(chests, n_chest); SORT_TE(signs, n_sign);
	SORT_TE(furnaces, n_furnace); SORT_TE(dispensers, n_dispenser);
	SORT_TE(notes, n_note); SORT_TE(record_players, n_record_player);
	SORT_TE(spawners, n_spawner); SORT_TE(piston_movings, n_piston_moving);
#undef SORT_TE
	*chests = (unsigned)te.n_chest; *spawners = (unsigned)te.n_spawner;
	bool ok = true;
	*sum = 0;
	if(tile_entities_any(&te)) {
		void* arena = NULL;
		struct nbt_list* list = tile_entities_build(&te, x, z, &arena);
		if(!list) ok = false;
		else {
			nbt_node node = {.type = TAG_LIST, .name = "TileEntities", .payload.tag_list = list};
			struct buffer dump = nbt_dump_binary(&node);
			ok = errno == NBT_OK && dump.data && dump.len && dump.len <= UINT_MAX;
			if(ok) *sum = (uint32_t)crc32(0, dump.data, (uInt)dump.len);
			buffer_free(&dump);
		}
		tile_entities_build_free(arena);
	}
	return ok;
}

static bool te_crc(struct server_world* w, int x, int z, uint32_t* sum,
	unsigned* chests, unsigned* spawners) {
	struct te_store store = server_world_tile_store(w);
	struct chunk_tile_entities te = {0};
	if(!te_store_gather(&store, x, z, &te)) return false;
	bool ok = gathered_te_crc(te, x, z, sum, chests, spawners);
	tile_entities_parse_free(&te);
	return ok;
}

struct saved_chunk_check {
	int dim, x, z;
	uint32_t ids, metadata, te;
	unsigned chests, spawners;
	bool populated;
};
static bool chunk_check(struct server_world* w, int x, int z,
	struct saved_chunk_check* c) {
	struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
	if(!sc || !sc->ids || !sc->metadata) return false;
	*c = (struct saved_chunk_check){.dim = w->dimension, .x = x, .z = z,
		.ids = (uint32_t)crc32(0, sc->ids, 32768),
		.metadata = (uint32_t)crc32(0, sc->metadata, 16384), .populated = sc->populated};
	/* A placed dungeon block without its payload is a failure, even if both
	 * sides of a save round trip would otherwise agree about the omission. */
	struct te_store store = server_world_tile_store(w);
	for(unsigned i = 0; i < 32768; i++) {
		enum te_kind kind;
		if(sc->ids[i] == BLOCK_CHEST) kind = TE_KIND_CHEST;
		else if(sc->ids[i] == BLOCK_MOB_SPAWNER) kind = TE_KIND_SPAWNER;
		else continue;
		if(te_store_find(&store, kind, x * 16 + (int)(i >> 11), (int)(i & 127),
			z * 16 + (int)((i >> 7) & 15)) < 0) {
			fprintf(stderr, "FAIL missing dungeon TE dim=%d chunk=%d,%d index=%u\n",
				w->dimension, x, z, i);
			return false;
		}
	}
	return te_crc(w, x, z, &c->te, &c->chests, &c->spawners);
}

/* Read the just-closed save before startup can generate or save anything.
 * This also prevents a subsequent evicting save from hiding a missing or
 * damaged original record by writing the resident image back over it. */
static bool disk_chunk_check(const char* path, const struct saved_chunk_check* c) {
	string_t name;
	string_init_set_str(name, path);
	struct region_archive ra;
	bool opened = region_archive_create(&ra, name, CHUNK_REGION_COORD(c->x), CHUNK_REGION_COORD(c->z),
		(enum world_dim)c->dim);
	string_clear(name);
	if(!opened) return false;
	struct server_chunk sc = {0};
	struct chunk_tile_entities te = {0};
	uint32_t sum;
	unsigned chests, spawners;
	bool exists = false;
	bool ok = region_archive_contains(&ra, c->x, c->z, &exists) && exists
		&& region_archive_get_chunk(&ra, c->x, c->z, &sc, &te, NULL)
		&& sc.ids && sc.metadata && sc.persisted_tile_entities_complete
		&& gathered_te_crc(te, c->x, c->z, &sum, &chests, &spawners)
		&& (uint32_t)crc32(0, sc.ids, 32768) == c->ids
		&& (uint32_t)crc32(0, sc.metadata, 16384) == c->metadata
		&& sum == c->te && sc.populated == c->populated
		&& chests == c->chests && spawners == c->spawners;
	tile_entities_parse_free(&te);
	server_world_chunk_destroy(&sc);
	if(!region_archive_destroy(&ra)) ok = false;
	return ok;
}

static unsigned roundtrip_chunks, roundtrip_chests, roundtrip_spawners;
static bool save_roundtrip(const char* path, int64_t seed) {
	size_t count = residents();
	if(!count || count > resident_budget || !session.guest_actor) return false;
	struct saved_chunk_check* checks = calloc(count, sizeof(*checks));
	if(!checks) return false;
	struct actor_pose host = actor_pose(&session.player);
	struct actor_pose guest = actor_pose(session.guest_actor);
	size_t n = 0;
	bool ok = true;
	roundtrip_chests = roundtrip_spawners = 0;
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS && ok; k++) {
		struct server_world* w = &session.worlds[k];
		if(!server_world_chunks_ready(w)) continue;
		if(!server_world_light_drain(w) || !healthy(w, "checkpoint", 0, 0)) { ok = false; break; }
		dict_server_chunks_it_t it;
		for(dict_server_chunks_it(it, w->chunks); !dict_server_chunks_end_p(it); dict_server_chunks_next(it)) {
			int64_t id = dict_server_chunks_ref(it)->key;
			if(n >= count || !chunk_check(w, S_CHUNK_X(id), S_CHUNK_Z(id), &checks[n])) { ok = false; break; }
			roundtrip_chests += checks[n].chests;
			roundtrip_spawners += checks[n].spawners;
			n++;
		}
	}
	/* true is mandatory with an owned guest: this is production Save-and-quit,
	 * which checkpoints secondary worlds FIRST and releases no owners on fail. */
	if(ok) ok = server_local_unload_world_impl(&session, true);
	if(ok) ok = server_local_checkpoint_drain(&session);
	if(ok && residents() != 0) {
		fprintf(stderr, "FAIL saved payload roundtrip unload retained residents\n");
		ok = false;
	}
	for(size_t i = 0; i < n && ok; i++) {
		ok = disk_chunk_check(path, &checks[i]);
		if(!ok) fprintf(stderr, "FAIL saved payload original_disk dim=%d chunk=%d,%d\n",
			checks[i].dim, checks[i].x, checks[i].z);
	}
	if(ok) ok = full_load(path, seed);
	struct server_rpc_source source;
	if(ok) ok = server_local_guest_create(&session, &source)
		&& same_actor(&session.player, &host) && same_actor(session.guest_actor, &guest);
	for(size_t i = 0; i < n && ok; i++) {
		struct saved_chunk_check* c = &checks[i], got;
		struct server_world* w = server_local_world_admit(&session, (enum world_dim)c->dim);
		struct server_chunk* sc = NULL;
		/* full_load restores the player's near ring before returning. A load
		 * request for those residents returns false, not their existing pointer.
		 * Evict through production, drain publication, and prove absence before
		 * requesting a fresh disk load; never count resident bytes as a reload. */
		bool was_resident = w && server_world_is_chunk_loaded(w, c->x, c->z);
		if(was_resident && (!server_world_save_chunk(w, true, c->x, c->z)
			|| !server_world_save_batch_end(w)
			|| !server_world_sync_regions(w)
			|| server_world_is_chunk_loaded(w, c->x, c->z))) {
			fprintf(stderr, "FAIL saved payload roundtrip resident_eviction dim=%d chunk=%d,%d\n",
				c->dim, c->x, c->z);
			ok = false;
			break;
		}
		if(!w || !server_world_disk_has_chunk(w, c->x, c->z)) {
			fprintf(stderr, "FAIL saved payload roundtrip disk_chunk_missing dim=%d chunk=%d,%d\n",
				c->dim, c->x, c->z);
			ok = false;
			break;
		}
		ok = w && bounded_load(w, c->x, c->z, &sc)
			&& sc->persisted_tile_entities_complete && chunk_check(w, c->x, c->z, &got)
			&& got.ids == c->ids && got.metadata == c->metadata && got.te == c->te
			&& got.populated == c->populated && got.chests == c->chests && got.spawners == c->spawners;
		if(ok) fprintf(stdout, "PASS saved payload disk comparison dim=%d chunk=%d,%d evicted=%d\n",
			c->dim, c->x, c->z, was_resident);
		if(!ok) fprintf(stderr, "FAIL saved payload roundtrip dim=%d chunk=%d,%d\n", c->dim, c->x, c->z);
	}
	roundtrip_chunks = (unsigned)n;
	free(checks);
	return ok && n == count;
}

struct portal_receipt {
	struct portal_teleporter_pose pose;
	int x, y, z;
	unsigned steps;
	bool rng_unchanged;
	uint64_t rng_before, rng_after;
};

static bool portal_job(struct server_world* w,
	const struct portal_teleporter_pose* start, int64_t seed, bool find_only,
	struct portal_receipt* out) {
	struct java_random rng;
	jrand_set_seed(&rng, seed);
	struct portal_teleporter_job* job = portal_teleporter_begin_w(&session, w, start, &rng);
	if(!job) return false;
	struct portal_teleporter_test_snapshot snap;
	portal_teleporter_test_snapshot_get(job, &snap);
	uint64_t before = snap.rng.seed;
	bool ok = false, unchanged = true;
	unsigned n;
	for(n = 1; n <= 100000; n++) {
		enum portal_teleporter_result result = portal_teleporter_step(&session, job);
		portal_teleporter_test_snapshot_get(job, &snap);
		unchanged = unchanged && snap.rng.seed == before;
		if((find_only && !unchanged) || residents() > resident_budget
		   || !healthy(w, "teleporter", 0, 0)) break;
		if(result == PORTAL_TELEPORTER_FAILED) break;
		if(result == PORTAL_TELEPORTER_DONE) {
			*out = (struct portal_receipt){.pose = *portal_teleporter_job_pose(job),
				.x = snap.best_x, .y = snap.best_y, .z = snap.best_z,
				.steps = n, .rng_unchanged = unchanged};
			out->rng_before = before; out->rng_after = snap.rng.seed;
			ok = server_world_light_drain(w) && healthy(w, "teleporter_drain", 0, 0);
			break;
		}
	}
	portal_teleporter_destroy(job);
	if(!ok) fprintf(stderr, "FAIL teleporter dim=%d find_only=%u steps=%u rng_unchanged=%u\n",
		w->dimension, find_only, n, unchanged);
	return ok;
}

static bool block_is(struct server_world* w, int x, int y, int z, int id) {
	struct block_data b;
	return server_world_get_block(w, x, y, z, &b) && b.type == id;
}
static bool frame(struct server_world* w, int x, int y, int z, bool lit) {
	for(int i = -1; i <= 2; i++)
		for(int j = -1; j <= 3; j++) {
			if((i == -1 || i == 2) && (j == -1 || j == 3)) continue;
			bool border = i == -1 || i == 2 || j == -1 || j == 3;
			if(!block_is(w, x + i, y + j, z,
				border ? BLOCK_OBSIDIAN : lit ? BLOCK_PORTAL : BLOCK_AIR)) return false;
		}
	return true;
}
static bool host_frame_light(int x, int y, int z, bool light) {
	struct server_world* w = &session.world;
	if(light) {
		if(!server_world_set_block(w, x + 1, y, z, (struct block_data){.type = BLOCK_FIRE}))
			return false;
	} else {
		/* Production removal may recursively clear the other pane cells. */
		for(int i = 0; i < 2; i++) for(int j = 0; j < 3; j++)
			if(!block_is(w, x + i, y + j, z, BLOCK_AIR)
			   && !server_world_set_block(w, x + i, y + j, z,
				(struct block_data){.type = BLOCK_AIR})) return false;
	}
	return frame(w, x, y, z, light);
}

/* Check the actual corners-included production Nether frame, rather than
 * treating a successful job result as proof that a portal was persisted. */
static bool created_frame(struct server_world* w, const struct portal_receipt* r,
	int out[5]) {
	int x = r->x, y = r->y, z = r->z, dx = 0, dz = 0;
	if(block_is(w, x - 1, y, z, BLOCK_PORTAL)) { x--; dx = 1; }
	else if(block_is(w, x + 1, y, z, BLOCK_PORTAL)) dx = 1;
	else if(block_is(w, x, y, z - 1, BLOCK_PORTAL)) { z--; dz = 1; }
	else if(block_is(w, x, y, z + 1, BLOCK_PORTAL)) dz = 1;
	else return false;
	for(int i = -1; i <= 2; i++) for(int j = -1; j <= 3; j++) {
		bool border = i == -1 || i == 2 || j == -1 || j == 3;
		if(!block_is(w, x + i * dx, y + j, z + i * dz,
			border ? BLOCK_OBSIDIAN : BLOCK_PORTAL)) return false;
	}
	out[0] = x; out[1] = y; out[2] = z; out[3] = dx; out[4] = dz;
	return true;
}

/* Conservative flat natural setup lane: no excavation or manufactured path.
 * This stricter admission avoids claiming unexecuted jump/ledge handling in
 * the CLEAR/SEEK controller. The production demo itself supplies pane floors. */
static bool setup_lane(int x, int y, int z, bool after_demo) {
	for(int bz = z; bz <= z + 5; bz++) {
		struct block_data floor;
		if(!server_world_get_block(&session.world, x, y - 1, bz, &floor)
		   || !block_is_normal_cube(floor.type) || floor.type == BLOCK_CACTUS
		   || floor.type == BLOCK_LAVA_FLOW || floor.type == BLOCK_LAVA_STILL) return false;
		for(int by = y; by <= y + 2; by++) {
			struct block_data b;
			if(!server_world_get_block(&session.world, x, by, bz, &b)) return false;
			/* Snow/plants require ordinary movement proof; this admission keeps
			 * a full dry empty body and jump envelope. */
			if(b.type != BLOCK_AIR
			   && !(after_demo && bz == z + 5 && b.type == BLOCK_PORTAL)) return false;
		}
	}
	return true;
}

/* Each corner runs the entire production search. The two OW frames have
 * identical X-axis shape/height, translated five blocks in Z, so their nearest
 * frame distance difference is affine in Z (shared X/Y terms cancel). Both
 * remain inside the production scan throughout this small contact envelope.
 * Nether has one created frame. Columns of ONE frame may win differently but
 * tp_place_at returns the same center; compare that actual placement. */
static bool stable_portal(struct server_world* w, const double box[6], int64_t rng,
	struct portal_receipt* center) {
	struct portal_teleporter_pose p = {.x = (box[0] + box[3]) / 2,
		.y = (box[1] + box[4]) / 2, .z = (box[2] + box[5]) / 2};
	if(!portal_job(w, &p, rng, true, center)) return false;
	for(unsigned corner = 0; corner < 8; corner++) {
		p.x = box[(corner & 1) ? 3 : 0];
		p.y = box[(corner & 2) ? 4 : 1];
		p.z = box[(corner & 4) ? 5 : 2];
		struct portal_receipt r;
		bool found = portal_job(w, &p, rng, true, &r);
		if(!found
		   || r.pose.x != center->pose.x || r.pose.y != center->pose.y
		   || r.pose.z != center->pose.z) {
			fprintf(stderr, "FAIL unstable portal dim=%d corner=%u found=%u "
				"box=[%.17g,%.17g,%.17g,%.17g,%.17g,%.17g] "
				"query=(%.17g,%.17g,%.17g) center_winner=(%d,%d,%d) "
				"center_placement=(%.17g,%.17g,%.17g) "
				"corner_winner=(%d,%d,%d) corner_placement=(%.17g,%.17g,%.17g)\n",
				w->dimension, corner, found, box[0], box[1], box[2], box[3], box[4], box[5],
				p.x, p.y, p.z, center->x, center->y, center->z,
				center->pose.x, center->pose.y, center->pose.z,
				found ? r.x : INT_MIN, found ? r.y : INT_MIN, found ? r.z : INT_MIN,
				found ? r.pose.x : NAN, found ? r.pose.y : NAN, found ? r.pose.z : NAN);
			return false;
		}
	}
	return true;
}

static bool write_pose(FILE* f, const struct portal_teleporter_pose* p) {
	return fprintf(f, "{\"x\":%.17g,\"eye_y\":%.17g,\"feet_y\":%.17g,\"z\":%.17g,\"rx\":%.9g,\"ry\":%.9g}",
		p->x, p->y, p->y - PLAYER_EYE_HEIGHT, p->z, p->rx, p->ry) > 0;
}
static bool write_portal(FILE* f, const struct portal_receipt* r, const double box[6]) {
	return fprintf(f, "{\"winner\":[%d,%d,%d],\"find_steps\":%u,\"find_rng_unchanged\":true,\"contact_destination_box\":[%.17g,%.17g,%.17g,%.17g,%.17g,%.17g],\"placement\":",
		r->x, r->y, r->z, r->steps, box[0], box[1], box[2], box[3], box[4], box[5]) > 0
		&& write_pose(f, &r->pose) && fputs("}", f) != EOF;
}

static int fixture(int argc, char** argv) {
	int64_t seed, cell[3], rng_seed;
	if(argc != 9 || !integer(argv[2], &seed) || !integer(argv[6], &rng_seed)) {
		fprintf(stderr, "usage: %s --fixture seed cellX feetY cellZ rngSeed NEW_WORLD NEW_MANIFEST\n", argv[0]);
		return 2;
	}
	for(unsigned i = 0; i < 3; i++)
		if(!integer(argv[i + 3], &cell[i]) || cell[i] < -30000000 || cell[i] > 30000000) return 2;
	if(cell[1] < 4 || cell[1] > 123) return 2;
	FILE* receipt = create_output(argv[8]);
	if(!receipt) { fprintf(stderr, "FAIL fixture receipt exists/open errno=%d\n", errno); return 2; }
	if(MKDIR(argv[7]) != 0) {
		fclose(receipt); remove(argv[8]);
		fprintf(stderr, "FAIL fixture directory must be new errno=%d\n", errno); return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	struct thread drain;
	if(!full_init(&drain)) { fclose(receipt); remove(argv[8]); return 1; }
	const char* stage = "archive_create";
	bool ok = false;
	int x = (int)cell[0], y = (int)cell[1], z = (int)cell[2];
	unsigned ticks = 0;
	struct actor_pose initial = {x + .5, y + PLAYER_EYE_HEIGHT, z + .5, 0, 0, WORLD_DIM_OVERWORLD};
	struct portal_receipt created, host_out, host_back, guest_out;
	int nether_frame[5];
	double boxes[3][6];
#define FIXTURE_REQUIRE(expr, label) do { stage = label; if(!(expr)) goto fixture_done; } while(0)
	string_set_str(session.level_name, argv[7]);
	FIXTURE_REQUIRE(level_archive_create_new(&session.level, session.level_name, seed,
		(vec3){(float)x, (float)y, (float)z}), "archive_create");
	FIXTURE_REQUIRE(server_world_create_owned_with_populate_scratch(&session.world,
		session.level_name, WORLD_DIM_OVERWORLD, seed, false, session.world_populate_scratch,
		&session, 0), "owned_world_create");
	session.world.local = &session;
	session.world_slot_state[0] = SERVER_WORLD_SLOT_LIVE;
	session.player.x = initial.x; session.player.y = initial.y; session.player.z = initial.z;
	session.player.rx = session.player.ry = 0;
	session.player.vel_x = session.player.vel_y = session.player.vel_z = session.player.old_vel_y = 0;
	session.player.fall_distance = 0;
	session.player.has_pos = session.player.finished_loading = session.player.on_ground = true;
	session.player.dimension = WORLD_DIM_OVERWORLD; session.player.world_slot = 0;
	session.player.health = MAX_PLAYER_HEALTH; session.player.oxygen = MAX_OXYGEN;
	session.creative_mode = false;
	/* Populate the complete production near-load square plus a halo BEFORE
	 * the first tick. A subsequent ordinary reload must not finish new edge
	 * population around the saved frames while checking their payloads. */
	unsigned setup_loads = 0;
	for(int cx = WCOORD_CHUNK_OFFSET(x) - MAX_VIEW_DISTANCE - 1;
		cx <= WCOORD_CHUNK_OFFSET(x + 2) + MAX_VIEW_DISTANCE + 1; cx++)
		for(int cz = WCOORD_CHUNK_OFFSET(z) - MAX_VIEW_DISTANCE - 1;
			cz <= WCOORD_CHUNK_OFFSET(z + 6) + MAX_VIEW_DISTANCE + 1; cz++) {
			struct server_chunk* sc = NULL;
			FIXTURE_REQUIRE(bounded_load(&session.world, cx, cz, &sc), "setup_chunk_load");
			if(++setup_loads % 32 == 0)
				FIXTURE_REQUIRE(server_world_light_drain(&session.world), "setup_light_drain");
		}
	FIXTURE_REQUIRE(server_world_light_drain(&session.world) && setup_lane(x, y, z, false), "natural_clear_seek_lane");
	struct server_rpc_source source;
	FIXTURE_REQUIRE(server_local_guest_create(&session, &source), "real_guest_create");
	session.portal_demo = session.portal_demo_showcase = session.portal_demo_split = true;
	session.portal_demo_defer = 1;
	while(session.portal_demo_defer && ticks < 10000) {
		session.paused = false;
		server_local_test_update_once(&session);
		session.paused = true;
		ticks++;
		FIXTURE_REQUIRE(residents() <= resident_budget && healthy(&session.world, "demo", x, z), "demo_tick");
	}
	session.portal_demo = session.portal_demo_split = false;
	FIXTURE_REQUIRE(!session.portal_demo_defer && frame(&session.world, x, y, z, false)
		&& frame(&session.world, x, y, z + 5, true) && setup_lane(x, y, z, true)
		&& same_actor(&session.player, &initial) && same_actor(session.guest_actor, &initial), "demo_frames_and_initial_poses");
	struct server_world* nether = server_local_world_admit(&session, WORLD_DIM_NETHER);
	FIXTURE_REQUIRE(nether, "nether_admit");
	struct portal_teleporter_pose outbound = {.x = initial.x / 8, .y = initial.y, .z = initial.z / 8};
	FIXTURE_REQUIRE(portal_job(nether, &outbound, rng_seed, false, &created), "nether_portal_create");
	FIXTURE_REQUIRE(!created.rng_unchanged && created_frame(nether, &created, nether_frame), "actual_created_nether_frame");
	FIXTURE_REQUIRE(host_frame_light(x, y, z, true), "temporary_host_ignition");
	/* OW contact envelopes cover the two pane columns and jump/settling
	 * height. Return covers ALL possible body-center contact with the actual
	 * oriented Nether pane: two cells along, one perpendicular, plus Beta's
	 * .3 body half-width. The .1 patrol endpoint stop is NOT a bound on the
	 * intermediate trajectory/residual velocity, so it cannot shrink this
	 * envelope. Ordinary61-leg replay remains a separate mandatory gate. */
	for(unsigned trip = 0; trip < 3; trip++) {
		double* b = boxes[trip];
		if(trip == 1) {
			double cx = nether_frame[0] + .5 + .5 * nether_frame[3];
			double cz = nether_frame[2] + .5 + .5 * nether_frame[4];
			double hx = .8 + .5 * nether_frame[3];
			double hz = .8 + .5 * nether_frame[4];
			b[0] = (cx - hx) * 8; b[3] = (cx + hx) * 8;
			b[2] = (cz - hz) * 8; b[5] = (cz + hz) * 8;
			b[1] = nether_frame[1] + PLAYER_EYE_HEIGHT; b[4] = b[1] + 1.3;
			/* Both OW frames share X/Y geometry and differ by five Z cells.
			 * Their distance-squared difference is affine in queryZ, with
			 * bisector z+3. Print the actual candidate margin; production FIND
			 * still decides every corner, including ties and scan ordering. */
			fprintf(stdout, "PORTAL_RETURN frame=(%d,%d,%d) axis=(%d,%d) "
				"center=(%.17g,%.17g) halfwidth=(%.17g,%.17g) "
				"scaled_z=(%.17g,%.17g) ow_bisector=%d center_distance=%.17g required_halfspan=%.17g\n",
				nether_frame[0], nether_frame[1], nether_frame[2], nether_frame[3], nether_frame[4],
				cx, cz, hx, hz, b[2], b[5], z + 3, fabs(cz * 8 - (z + 3)), hz * 8);
		} else {
			int pane_z = z + (trip == 2 ? 5 : 0);
			b[0] = (x - .3) / 8; b[3] = (x + 2.3) / 8;
			b[2] = (pane_z - .3) / 8; b[5] = (pane_z + 1.3) / 8;
			b[1] = y + PLAYER_EYE_HEIGHT; b[4] = b[1] + 1.3;
		}
	}
	FIXTURE_REQUIRE(stable_portal(nether, boxes[0], rng_seed, &host_out), "stable_host_outbound");
	FIXTURE_REQUIRE(stable_portal(&session.world, boxes[1], rng_seed, &host_back), "stable_host_return");
	FIXTURE_REQUIRE(stable_portal(nether, boxes[2], rng_seed, &guest_out), "stable_guest_outbound");
	FIXTURE_REQUIRE(host_frame_light(x, y, z, false), "restore_initial_unlit_host");
	FIXTURE_REQUIRE(save_roundtrip(argv[7], seed), "production_save_reload_payloads");
	FIXTURE_REQUIRE(frame(&session.world, x, y, z, false) && frame(&session.world, x, y, z + 5, true), "reloaded_frames");
	FIXTURE_REQUIRE(host_frame_light(x, y, z, true), "reload_temporary_ignition");
	nether = server_local_world_admit(&session, WORLD_DIM_NETHER);
	int reloaded_nether_frame[5];
	FIXTURE_REQUIRE(nether && created_frame(nether, &created, reloaded_nether_frame)
		&& !memcmp(nether_frame, reloaded_nether_frame, sizeof nether_frame), "reloaded_nether_frame");
	struct portal_receipt replay[3];
	FIXTURE_REQUIRE(nether && stable_portal(nether, boxes[0], rng_seed, &replay[0])
		&& stable_portal(&session.world, boxes[1], rng_seed, &replay[1])
		&& stable_portal(nether, boxes[2], rng_seed, &replay[2]), "reloaded_existing_find_only");
	FIXTURE_REQUIRE(replay[0].x == host_out.x && replay[0].y == host_out.y && replay[0].z == host_out.z
		&& replay[1].x == host_back.x && replay[1].y == host_back.y && replay[1].z == host_back.z
		&& replay[2].x == guest_out.x && replay[2].y == guest_out.y && replay[2].z == guest_out.z,
		"reloaded_portal_winners");
	FIXTURE_REQUIRE(host_frame_light(x, y, z, false) && server_local_unload_world_impl(&session, true), "final_save_close");
	FIXTURE_REQUIRE(server_local_checkpoint_drain(&session), "final_checkpoint_drain");
	ok = fprintf(receipt, "{\n\"schema\":\"CWSOAK_FIXTURE1\",\"seal\":\"UNSEALED\",\"seed\":%" PRId64
		",\"natural\":true,\"survival\":true,\"fixture_rng_seed\":%" PRId64
		",\"clock_seed\":%u,\"setup_ticks\":%u,\"far_view_distance\":%u,"
		"\"resident_budget\":%u,\"resident_high_water\":%zu,"
		"\"tile_entity_tables_initialized\":true,\"tile_entities_exported\":false,"
		"\"save_payloads_persisted\":true,\"roundtrip_chunks\":%u,\"roundtrip_chests\":%u,\"roundtrip_spawners\":%u,"
		"\"initial_frame\":[%d,%d,%d],\"showcase_frame\":[%d,%d,%d],\"initial_actors\":[",
		seed, rng_seed, rand_test_seed(), ticks, MAX_VIEW_DISTANCE, resident_budget,
		resident_high_water, roundtrip_chunks,
		roundtrip_chests, roundtrip_spawners, x, y, z, x, y, z + 5) > 0;
	struct portal_teleporter_pose initial_p = {.x = initial.x, .y = initial.y, .z = initial.z};
	for(unsigned i = 0; i < 2 && ok; i++)
		ok = (!i || fputs(",", receipt) != EOF) && fprintf(receipt, "{\"actor\":%u,\"dimension\":0,\"pose\":", i) > 0
			&& write_pose(receipt, &initial_p) && fputs("}", receipt) != EOF;
	ok = ok && fprintf(receipt, "],\"nether_frame\":[%d,%d,%d,%d,%d],\"portal_creation_steps\":%u,\"portal_creation_rng_before\":%" PRIu64 ",\"portal_creation_rng_after\":%" PRIu64 ",\"portal_creation\":",
		nether_frame[0], nether_frame[1], nether_frame[2], nether_frame[3], nether_frame[4],
		created.steps, created.rng_before, created.rng_after) > 0 && write_pose(receipt, &created.pose)
		&& fputs(",\"host_outbound\":", receipt) != EOF && write_portal(receipt, &host_out, boxes[0])
		&& fputs(",\"host_return\":", receipt) != EOF && write_portal(receipt, &host_back, boxes[1])
		&& fputs(",\"guest_outbound\":", receipt) != EOF && write_portal(receipt, &guest_out, boxes[2])
		&& fprintf(receipt, ",\"ordinary_physics_replay\":false,\"generator_source_sha256\":\"%s\",\"build_utc\":\"%s\",\"compiler\":\"%s\"}\n",
			CAVEWII_SOAK_SOURCE_SHA256, CAVEWII_SOAK_BUILD_UTC, __VERSION__) > 0;
fixture_done:
#undef FIXTURE_REQUIRE
	if(fclose(receipt) != 0) ok = false;
	if(!ok) { remove(argv[8]); fprintf(stderr, "FAIL fixture stage=%s (owned partial world retained)\n", stage); }
	if(!full_stop(&drain)) { ok = false; remove(argv[8]); }
	if(ok) printf("PASS fixture UNSEALED chunks=%u chests=%u spawners=%u ticks=%u\n",
		roundtrip_chunks, roundtrip_chests, roundtrip_spawners, ticks);
	return ok ? 0 : 1;
}

/* Climate-only reconnaissance ranks headings for a FIXED seed. It is not
 * populated geometry, a route, or movement proof. Never feed it as a capture. */
static int survey(int argc, char** argv) {
	int64_t seed, radius, stride;
	if(argc != 6 || !integer(argv[2], &seed) || !integer(argv[3], &radius)
	   || !integer(argv[4], &stride) || radius < 1 || radius > 16384
	   || stride < 1 || stride > radius
	   || (2 * radius / stride + 1) * (2 * radius / stride + 1) > 262144) {
		fprintf(stderr, "usage: %s --survey seed radius_blocks stride_blocks out.json "
			"(max 262144 samples)\n", argv[0]);
		return 2;
	}
	struct stat st;
	if(stat(argv[5], &st) == 0) {
		fprintf(stderr, "FAIL survey output exists\n");
		return 2;
	}
	struct worldgen* wg = worldgen_create(seed, WORLD_DIM_OVERWORLD);
	if(!wg) {
		fprintf(stderr, "FAIL survey generator allocation\n");
		return 1;
	}
	FILE* f = create_output(argv[5]);
	if(!f) {
		worldgen_destroy(wg);
		fprintf(stderr, "FAIL survey output open errno=%d\n", errno);
		return 1;
	}
	bool ok = fprintf(f, "{\"schema\":\"CWSOAK_SURVEY1\",\"seed\":%" PRId64
		",\"radius\":%" PRId64 ",\"stride\":%" PRId64
		",\"population\":false,\"generator_source_sha256\":\"%s\",\"resident_budget\":%u,\"resident_high_water\":0,\"samples\":[\n",
		seed, radius, stride, CAVEWII_SOAK_SOURCE_SHA256, resident_budget) > 0;
	unsigned n = 0;
	for(int x = -(int)radius; x <= radius && ok; x += (int)stride)
		for(int z = -(int)radius; z <= radius && ok; z += (int)stride) {
			ok = fprintf(f, "%s[%d,%d,%u]", n ? ",\n" : "", x, z,
				(unsigned)worldgen_biome_at(wg, x, z)) > 0;
			n++;
		}
	if(fputs("\n]}\n", f) == EOF)
		ok = false;
	if(fclose(f) != 0)
		ok = false;
	worldgen_destroy(wg);
	if(!ok) {
		(void)remove(argv[5]);
		fprintf(stderr, "FAIL survey output write\n");
		return 1;
	}
	printf("PASS climate-only survey samples=%u populated=false\n", n);
	return 0;
}

static int capture_loaded(struct server_world* w, int64_t seed, enum world_dim dim,
	int x0, int z0, int x1, int z1, const char* binary_path,
	const char* manifest_path, const char* persisted_path) {
	int64_t nx = (int64_t)x1 - x0 + 1, nz = (int64_t)z1 - z0 + 1;
	int result = 1;
	unsigned loads = 0;
	for(int x = x0 - 1; x <= x1 + 1; x++) {
		for(int z = z0 - 1; z <= z1 + 1; z++) {
			struct server_chunk* sc = NULL;
			bool loaded = persisted_path ? bounded_load(w, x, z, &sc) : server_world_load_chunk(w, x, z, &sc);
			bool world_ok = healthy(w, "load", x, z) && residents() <= resident_budget;
			if(!loaded || !sc || !world_ok) {
				fprintf(stderr, "FAIL load chunk=%d,%d loaded=%u resident=%u\n",
					x, z, (unsigned)loaded, (unsigned)(sc != NULL));
				goto done;
			}
			/* server_world.h's drain contract and server_beta_light.inc:
			 * processes light arrays/queues, without entity/block ticks or
			 * population RNG draws. Later population may READ settled light;
			 * this declared boundary schedule is part of capture provenance. */
			if(++loads % 32 == 0 && !server_world_light_drain(w)) {
				(void)healthy(w, "periodic_light_drain", x, z);
				fprintf(stderr, "FAIL periodic light drain after %u loads\n", loads);
				goto done;
			}
		}
		printf("LOAD x=%d chunks=%zu\n", x, dict_server_chunks_size(w->chunks));
	}
	if(!server_world_light_drain(w) || !healthy(w, "light_drain", 0, 0)) {
		fprintf(stderr, "FAIL light_drain reason=%u\n", w->light_fault_reason);
		goto done;
	}
	/* Each exported cell receives writes from four quadrant origins. The halo
	 * must have completed ALL four; do not quietly export raw terrain. */
	for(int x = x0 - 1; x <= x1; x++)
		for(int z = z0 - 1; z <= z1; z++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
			if(!sc || !sc->populated) {
				fprintf(stderr, "FAIL incomplete population origin=%d,%d\n", x, z);
				goto done;
			}
		}
	FILE* f = create_output(binary_path);
	if(!f) {
		fprintf(stderr, "FAIL open binary errno=%d\n", errno);
		goto done;
	}
	/* Reserve BOTH names before writing either: binary/manifest aliases must
	 * fail without replacing the binary with JSON or truncating prior bytes. */
	FILE* manifest = create_output(manifest_path);
	if(!manifest) {
		int saved_errno = errno;
		(void)fclose(f);
		(void)remove(binary_path); /* our newly-created, still-empty binary */
		fprintf(stderr, "FAIL exclusive manifest/alias reservation errno=%d\n", saved_errno);
		goto done;
	}
	bool ok = bytes(f, "CWSOAK1\0", 8) && le64(f, (uint64_t)seed)
		&& le32(f, (uint32_t)(int32_t)dim) && le32(f, (uint32_t)x0)
		&& le32(f, (uint32_t)z0) && le32(f, (uint32_t)x1)
		&& le32(f, (uint32_t)z1) && le32(f, (uint32_t)(nx * nz));
	for(int x = x0; x <= x1 && ok; x++)
		for(int z = z0; z <= z1 && ok; z++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
			uint8_t biomes[256];
			for(int lx = 0; lx < 16; lx++)
				for(int lz = 0; lz < 16; lz++)
					biomes[lx * 16 + lz] = dim == WORLD_DIM_NETHER
						? BIOME_HELL : worldgen_biome_at(w->generator, x * 16 + lx, z * 16 + lz);
			ok = sc && sc->ids && le32(f, (uint32_t)x) && le32(f, (uint32_t)z)
				&& bytes(f, sc->ids, 32768) && bytes(f, biomes, sizeof biomes);
		}
	if(fclose(f) != 0)
		ok = false;
	if(!ok) {
		fprintf(stderr, "FAIL binary write errno=%d\n", errno);
		(void)fclose(manifest);
		(void)remove(manifest_path);
		goto done;
	}
	if(persisted_path && !save_roundtrip(persisted_path, seed)) {
		fprintf(stderr, "FAIL capture save/reload payload verification\n");
		fclose(manifest); remove(manifest_path); goto done;
	}
	if(persisted_path && !server_local_unload_world_impl(&session, true)) {
		fprintf(stderr, "FAIL capture final save/close\n");
		fclose(manifest); remove(manifest_path); goto done;
	}
	if(persisted_path && !server_local_checkpoint_drain(&session)) {
		fprintf(stderr, "FAIL capture final checkpoint drain\n");
		fclose(manifest); remove(manifest_path); goto done;
	}
	f = manifest;
	ok = fprintf(f, "{\n  \"schema\": \"CWSOAK1\",\n"
		"  \"seed\": %" PRId64 ", \"dimension\": %d,\n"
		"  \"bounds\": [%d, %d, %d, %d], \"chunks\": %" PRId64 ",\n"
		"  \"halo\": 1, \"load_order\": \"x-major,z-minor\",\n"
		"  \"population\": \"server_world_load_chunk automatic 2x2 quadrants\",\n"
		"  \"light_drain\": true, \"drain_schedule\": \"every32loads-and-final\",\n"
		"  \"simulation_ticks\": 0, \"tile_entities_exported\": false,\n"
		"  \"tile_entity_tables_initialized\": true,\n"
		"  \"block_order\": \"x<<11|z<<7|y\", \"biome_order\": \"x*16+z\",\n"
		"  \"generator_source_sha256\": \"%s\",\n"
		"  \"build_utc\": \"%s\", \"compiler\": \"%s\",\n"
		"  \"seal\": \"UNSEALED\", \"save_payloads_persisted\": %s,\n"
		"  \"roundtrip_chunks\": %u, \"roundtrip_chests\": %u, \"roundtrip_spawners\": %u,\n"
		"  \"resident_budget\": %u, \"resident_high_water\": %zu\n}\n",
		seed, (int)dim, x0, z0, x1, z1, nx * nz,
		CAVEWII_SOAK_SOURCE_SHA256, CAVEWII_SOAK_BUILD_UTC, __VERSION__,
		persisted_path ? "true" : "false", persisted_path ? roundtrip_chunks : 0,
		persisted_path ? roundtrip_chests : 0, persisted_path ? roundtrip_spawners : 0,
		resident_budget, resident_high_water) > 0;
	if(fclose(f) != 0)
		ok = false;
	if(!ok) {
		fprintf(stderr, "FAIL manifest write errno=%d\n", errno);
		(void)remove(manifest_path);
		goto done;
	}
	printf("PASS chunks=%" PRId64 " dimension=%d populated=true\n", nx * nz, dim);
	result = 0;
done:
	return result;
}

static bool owned_clone_marker(const char* path, int64_t seed) {
	char marker_path[4096], expected[192], got[193];
	int len = snprintf(marker_path, sizeof marker_path, "%s/CWSOAK_OWNED_CLONE", path);
	if(len < 0 || (size_t)len >= sizeof marker_path) return false;
	len = snprintf(expected, sizeof expected, "CWSOAK_OWNED_CLONE 1 %" PRId64 " %s\n",
		seed, CAVEWII_SOAK_SOURCE_SHA256);
	if(len < 0 || (size_t)len >= sizeof expected) return false;
	FILE* f = fopen(marker_path, "rb");
	if(!f) return false;
	size_t n = fread(got, 1, sizeof got, f);
	bool ok = !ferror(f) && n == (size_t)len && !memcmp(got, expected, n);
	if(fclose(f)) ok = false;
	return ok;
}

static int capture_save(int argc, char** argv) {
	int64_t seed, bounds[4];
	enum world_dim dim;
	if(argc != 11 || !integer(argv[3], &seed)) {
		fprintf(stderr, "usage: %s --capture-save OWNED_CLONE seed DIM x0 z0 x1 z1 NEW_BIN NEW_MANIFEST\n", argv[0]);
		return 2;
	}
	if(!strcmp(argv[4], "overworld") || !strcmp(argv[4], "0")) dim = WORLD_DIM_OVERWORLD;
	else if(!strcmp(argv[4], "nether") || !strcmp(argv[4], "-1")) dim = WORLD_DIM_NETHER;
	else return 2;
	for(unsigned i = 0; i < 4; i++)
		if(!integer(argv[5 + i], &bounds[i]) || bounds[i] < INT_MIN / 16 + 4
		   || bounds[i] > INT_MAX / 16 - 4) return 2;
	int64_t nx = bounds[2] - bounds[0] + 1, nz = bounds[3] - bounds[1] + 1;
	if(nx < 1 || nz < 1 || (nx + 2) * (nz + 2) > resident_budget) return 2;
	struct stat st;
	if(stat(argv[9], &st) == 0 || stat(argv[10], &st) == 0
	   || !owned_clone_marker(argv[2], seed)) {
		fprintf(stderr, "FAIL capture-save requires new outputs and exact source/seed owned-clone marker\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	struct thread drain;
	if(!full_init(&drain)) return 1;
	bool ok = full_load(argv[2], seed);
	struct server_rpc_source source;
	if(ok) ok = session.player.dimension == WORLD_DIM_OVERWORLD
		&& server_local_guest_create(&session, &source)
		&& session.guest_actor->dimension == WORLD_DIM_OVERWORLD;
	struct server_world* w = ok ? server_local_world_admit(&session, dim) : NULL;
	int result = w ? capture_loaded(w, seed, dim, (int)bounds[0], (int)bounds[1],
		(int)bounds[2], (int)bounds[3], argv[9], argv[10], argv[2]) : 1;
	if(!w) fprintf(stderr, "FAIL capture-save production load/guest/dimension admission\n");
	if(!full_stop(&drain)) { result = 1; remove(argv[10]); }
	return result;
}

int main(int argc, char** argv) {
	/* The common prefix is parsed before ANY output or world operation. */
	if(argc > 1 && !strcmp(argv[1], "--resident-budget")) {
		int64_t budget;
		if(argc < 4 || !integer(argv[2], &budget) || budget < 1 || budget > 16384) {
			fprintf(stderr, "FAIL resident budget must be 1..16384\n"); return 2;
		}
		resident_budget = (unsigned)budget;
		argv[2] = argv[0]; argv += 2; argc -= 2;
	}
	for(int i = 1; i < argc; i++)
		if(!strcmp(argv[i], "--resident-budget")) {
			fprintf(stderr, "FAIL resident budget must occur once as common prefix\n"); return 2;
		}
	if(argc > 1 && !strcmp(argv[1], "--survey"))
		return survey(argc, argv);
	if(argc > 1 && !strcmp(argv[1], "--fixture")) return fixture(argc, argv);
	if(argc > 1 && !strcmp(argv[1], "--capture-save")) return capture_save(argc, argv);
	int64_t seed, bounds[4];
	if(argc != 10 || !integer(argv[1], &seed)) {
		fprintf(stderr, "usage: %s seed overworld|nether x0 z0 x1 z1 "
			"output.bin manifest.json new_scratch_directory\n", argv[0]);
		return 2;
	}
	enum world_dim dim;
	if(!strcmp(argv[2], "overworld") || !strcmp(argv[2], "0"))
		dim = WORLD_DIM_OVERWORLD;
	else if(!strcmp(argv[2], "nether") || !strcmp(argv[2], "-1"))
		dim = WORLD_DIM_NETHER;
	else {
		fprintf(stderr, "FAIL invalid dimension\n");
		return 2;
	}
	for(int i = 0; i < 4; i++) {
		/* Keep halo block origins and all population offsets inside int32. */
		if(!integer(argv[i + 3], &bounds[i])
		   || bounds[i] < INT_MIN / 16 + 4 || bounds[i] > INT_MAX / 16 - 4) {
			fprintf(stderr, "FAIL invalid chunk bound\n");
			return 2;
		}
	}
	int x0 = (int)bounds[0], z0 = (int)bounds[1];
	int x1 = (int)bounds[2], z1 = (int)bounds[3];
	int64_t nx = bounds[2] - bounds[0] + 1;
	int64_t nz = bounds[3] - bounds[1] + 1;
	if(nx < 1 || nz < 1 || (nx + 2) * (nz + 2) > resident_budget) {
		fprintf(stderr, "FAIL inverted bounds or halo exceeds %d chunks\n",
			resident_budget);
		return 2;
	}
	/* Never adopt an old scratch world or overwrite an existing capture. */
	struct stat st;
	if(!strcmp(argv[7], argv[8]) || stat(argv[7], &st) == 0
	   || stat(argv[8], &st) == 0 || MKDIR(argv[9]) != 0) {
		fprintf(stderr, "FAIL output exists, duplicate output paths, or scratch "
			"directory is not new (errno=%d)\n", errno);
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	if(!clin_init() || !svin_init()) {
		fprintf(stderr, "FAIL interface initialization\n");
		return 1;
	}
	blocks_init();
	items_init();
	if(!server_local_te_tables_init(&session)) {
		fprintf(stderr, "FAIL tile-entity table initialization: out of memory\n");
		return 1;
	}
	struct thread drain;
	if(!thread_create(&drain, consume, NULL, 64)) {
		fprintf(stderr, "FAIL drain thread creation\n");
		te_grow_ctx_free(&session.te_grow);
		return 1;
	}
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	dict_entity_init(session.entities);
	string_t level;
	string_init_set_str(level, argv[9]);
	struct server_world* w = &session.worlds[0];
	server_world_create(w, level, dim, seed, false);
	string_clear(level);
	w->session = w->local = &session;
	jrand_set_seed(&w->rand, seed);
	int result = capture_loaded(w, seed, dim, x0, z0, x1, z1, argv[7], argv[8], NULL);
	server_world_discard(w);
	dict_entity_clear(session.entities);
	__atomic_store_n(&drain_stop, true, __ATOMIC_RELEASE);
	thread_join(&drain);
	te_grow_ctx_free(&session.te_grow);
	return result;
}
