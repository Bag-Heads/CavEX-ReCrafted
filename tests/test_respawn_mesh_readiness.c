/*
	GUEST-RESPAWN-STUCK r2 (Astra r1 findings 1 and 2, 2026-11-26): the mesh
	lifecycle the respawn readiness relies on, through the REAL client world
	(world_create + world_set_block), the REAL chunk_check_built dispatch and the
	REAL chunk_mesher worker (harness shape of test_piston_chunk_mesh_env.c).

	  oom      (finding 1) an installed mesh, then two OOM results in a row: the
	           receive path drops the lists, so chunk_mesh_installed is false and
	           world_near_ring_unbuilt counts the chunk again (the respawn
	           readiness waits); a good replacement installs and it stops counting.
	  demote   (finding 2) a never-meshed near chunk is demoted to lod 2 (split
	           render reach, world_update_lod_views) while its first mesh is in
	           flight: the late complete result must NOT be installed (no lists,
	           no mesh block, chunk_mesh_installed false, nothing owed).
	  provisional  the provisional first mesh itself: lod 0, a stale complete
	           result, a rebuild owed, no mesh installed -> installed, the rebuild
	           stays owed and it is not counted as a stale discard; the same in a
	           remote (online) session -> discarded as before.

	One case per process (argv[1]); a failed expectation prints FAIL and the
	process exits 1. No retries of anything measured: the only loops are the
	bounded first-mesh neighbour wait (production chunk_check_built) and the
	bounded wait for the worker's result.
*/

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "block/blocks.h"
#include "block/blocks_data.h"
#include "chunk.h"
#include "chunk_mesher.h"
#include "game/camera.h"
#include "game/game_state.h"
#include "network/client_interface.h"
#include "platform/displaylist.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "world.h"

#define WAIT_TIMEOUT_MS 5000
#define YF 64

static int g_failures;
static void check(bool ok, const char* what) {
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if(!ok)
		g_failures++;
}

static volatile int g_drain_run = 1;
static void* drain_entry(void* arg) {
	(void)arg;
	while(g_drain_run) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static struct world w;

/* A stone floor with bumps over one 16x16 column footprint (chunk cy = 4). */
static struct chunk* scene_at(w_coord_t X0, w_coord_t Z0) {
	for(w_coord_t x = X0; x < X0 + CHUNK_SIZE; x++)
		for(w_coord_t z = Z0; z < Z0 + CHUNK_SIZE; z++) {
			world_set_block(&w, x, YF, z,
				(struct block_data) {.type = BLOCK_STONE, .sky_light = 15}, false);
			if(((x + z) & 3) == 0)
				world_set_block(&w, x, YF + 1, z,
					(struct block_data) {.type = BLOCK_STONE, .sky_light = 15},
					false);
		}
	struct chunk* c = world_find_chunk(&w, X0 + 8, YF, Z0 + 8);
	assert(c);
	return c;
}

static bool wait_for_mesh(struct chunk* c) {
	ptime_t t0 = time_get();
	while(c->mesh_in_flight) {
		chunk_mesher_receive();
		if(c->mesh_in_flight) {
			if(time_diff_ms(t0, time_get()) > WAIT_TIMEOUT_MS)
				return false;
			thread_msleep(1);
		}
	}
	return true;
}

/* The production dispatch: chunk_check_built, including its bounded
 * first-mesh neighbour wait (CHUNK_NEIGHBOUR_WAIT_MAX checks). */
static bool dispatch(struct chunk* c) {
	c->rebuild_displist = true;
	for(int i = 0; i < 256 && !c->mesh_in_flight; i++)
		(void)chunk_check_built(c);
	return c->mesh_in_flight;
}

static bool any_list(const struct chunk* c) {
	for(int k = 0; k < CHUNK_MESH_LISTS; k++)
		if(c->has_displist[k])
			return true;
	return false;
}

static int unbuilt_at(const struct chunk* c) {
	int missing = -1, unbuilt = -1;
	world_near_ring_unbuilt(&w, WCOORD_CHUNK_OFFSET(c->x),
		WCOORD_CHUNK_OFFSET(c->z), 0, true, &missing, &unbuilt);
	assert(missing == 0);
	return unbuilt;
}

static void cooldown(struct chunk* c, uint8_t checks) {
	assert(c->mesh_retry_skip_checks == checks);
	for(uint8_t n = 0; n < checks; n++)
		assert(!chunk_check_built(c));
}

/* Finding 1: installed -> OOM -> OOM (lists dropped) -> readiness refused ->
 * good replacement -> ready. */
static void case_oom(void) {
	struct chunk* c = scene_at(0, 0);
	c->lod = 0;
	check(dispatch(c) && wait_for_mesh(c), "oom: the first mesh is built");
	check(chunk_mesh_installed(c) && any_list(c) && !c->rebuild_displist
		&& unbuilt_at(c) == 0,
		"oom: an installed mesh -> the chunk is not unbuilt (respawn may pass)");

	uint32_t trunc0 = g_mesh_truncations;
	chunk_mark_dirty(c);
	displaylist_test_fail_malloc_after(1);
	check(dispatch(c) && wait_for_mesh(c), "oom: the first failing re-mesh lands");
	check(g_mesh_truncations == trunc0 + 1 && c->mesh_oom_streak == 1
		&& c->rebuild_displist,
		"oom: the first OOM result is a truncation and schedules a retry");
	check(chunk_mesh_installed(c) && any_list(c) && unbuilt_at(c) == 0,
		"oom: the first OOM keeps the old mesh (still drawn, still installed)");
	cooldown(c, 8);

	displaylist_test_fail_malloc_after(1);
	check(dispatch(c) && wait_for_mesh(c), "oom: the second failing re-mesh lands");
	check(g_mesh_truncations == trunc0 + 2 && c->mesh_oom_streak == 2
		&& c->rebuild_displist && !any_list(c) && c->mesh_block == NULL,
		"oom: the second OOM in a row drops every list and the mesh block");
	check(!chunk_mesh_installed(c),
		"oom: with its lists dropped the chunk no longer reports a mesh installed");
	check(unbuilt_at(c) == 1,
		"oom: world_near_ring_unbuilt counts it again (respawn readiness refuses)");
	cooldown(c, 16);

	check(dispatch(c) && wait_for_mesh(c), "oom: the replacement lands");
	check(chunk_mesh_installed(c) && any_list(c) && !c->rebuild_displist
		&& c->mesh_oom_streak == 0
		&& c->mesh_installed_generation == c->dirty_generation
		&& unbuilt_at(c) == 0,
		"oom: a good replacement installs and the chunk is ready again");
}

/* Finding 2: demotion to lod 2 while the first mesh is in flight. */
static void case_demote(void) {
	struct chunk* c = scene_at(0, 0);
	c->lod = 0;
	uint32_t discards = mesh_stale_discards;
	check(dispatch(c), "demote: a never-meshed near chunk's first mesh is in flight");
	check(!chunk_mesh_installed(c) && !any_list(c), "demote: nothing is installed yet");
	/* The real demotion: two cameras, split render reach 1, both cameras far
	 * from the chunk (world_update_lod_views). */
	world_set_split_render_reach(1);
	struct camera a = {0}, b = {0};
	a.x = b.x = 40.0F * CHUNK_SIZE;
	a.z = 0; b.z = 8.0F * CHUNK_SIZE;
	a.y = b.y = 80;
	struct camera* cams[2] = {&a, &b};
	world_update_lod_views(&w, cams, 2);
	check(c->lod == 2 && !c->rebuild_displist && c->mesh_in_flight,
		"demote: the chunk went dormant (lod 2) with its result still in flight");
	check(wait_for_mesh(c), "demote: the late result lands");
	check(!any_list(c), "demote: the late result installs no display list");
	check(c->mesh_block == NULL, "demote: the late result holds no mesh block");
	check(!chunk_mesh_installed(c), "demote: the dormant chunk reports no mesh installed");
	check(!c->rebuild_displist && mesh_stale_discards == discards + 1,
		"demote: the result is discarded as stale and nothing is owed");
	world_set_split_render_reach(0);
}

/* The provisional first mesh: local installs, remote discards. */
static void case_provisional(void) {
	struct chunk* c = scene_at(0, 0);
	c->lod = 0;
	gstate.remote_session = false;
	uint32_t discards = mesh_stale_discards;
	check(dispatch(c), "provisional: the first mesh is in flight (local session)");
	uint32_t sent_gen = c->dirty_generation;
	/* a block change while the worker owns the snapshot */
	world_set_block(&w, 3, YF + 2, 3,
		(struct block_data) {.type = BLOCK_STONE, .sky_light = 15}, false);
	check(c->rebuild_displist && c->dirty_generation != sent_gen,
		"provisional: the chunk changed in flight (a rebuild is owed)");
	check(wait_for_mesh(c), "provisional: the stale result lands");
	printf("provisional: installed=%d lists=%d block_mode=%d block=%p installed_gen=%u sent_gen=%u\n",
		(int)chunk_mesh_installed(c), (int)any_list(c), (int)displaylist_block_mode(),
		c->mesh_block, (unsigned)c->mesh_installed_generation, (unsigned)sent_gen);
	check(chunk_mesh_installed(c) && any_list(c)
		&& (c->mesh_block != NULL) == displaylist_block_mode()
		&& c->mesh_installed_generation == sent_gen,
		"provisional: lod 0, stale, owed, no mesh -> the result IS installed");
	check(c->rebuild_displist && mesh_stale_discards == discards,
		"provisional: the rebuild stays owed and it is not a stale discard");
	check(dispatch(c) && wait_for_mesh(c)
		&& c->mesh_installed_generation == c->dirty_generation
		&& !c->rebuild_displist,
		"provisional: the next current result replaces it");

	/* remote (online) session: a stale first mesh is discarded as before */
	struct chunk* r = scene_at(4 * CHUNK_SIZE, 0);
	r->lod = 0;
	gstate.remote_session = true;
	discards = mesh_stale_discards;
	check(dispatch(r), "provisional: the first mesh is in flight (remote session)");
	world_set_block(&w, 4 * CHUNK_SIZE + 3, YF + 2, 3,
		(struct block_data) {.type = BLOCK_STONE, .sky_light = 15}, false);
	check(wait_for_mesh(r), "provisional: the remote stale result lands");
	check(!chunk_mesh_installed(r) && !any_list(r) && r->mesh_block == NULL
		&& r->rebuild_displist && mesh_stale_discards == discards + 1,
		"provisional: a remote session keeps discarding a stale first mesh");
	gstate.remote_session = false;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	if(argc < 2) {
		fprintf(stderr, "usage: %s oom|demote|provisional\n", argv[0]);
		return 2;
	}
	clin_init();
	struct thread drain;
	thread_create(&drain, drain_entry, NULL, 64);
	blocks_init();
	assert(chunk_mesher_init());
	world_create(&w);

	if(!strcmp(argv[1], "oom"))
		case_oom();
	else if(!strcmp(argv[1], "demote"))
		case_demote();
	else if(!strcmp(argv[1], "provisional"))
		case_provisional();
	else {
		fprintf(stderr, "unknown case %s\n", argv[1]);
		return 2;
	}

	g_drain_run = 0;
	thread_join(&drain);
	world_destroy(&w);
	printf("test_respawn_mesh_readiness %s: %s (%d failed)\n", argv[1],
		g_failures ? "FAIL" : "PASS", g_failures);
	return g_failures ? 1 : 0;
}
