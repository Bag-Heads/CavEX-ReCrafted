/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * test_light_queue_pages -- LIGHT-QUEUE-CARVE-STOP (lead contract 2026-11-26).
 *
 * Wii row r5_ab_b11_dec_fancy_s1205 (perf_stress_5m): a TNT blast asked for a
 * 147,456 B contiguous undo grow while the MEM2 carve had 224 KB free but no
 * free extent above 21,312 B. The strict grow was refused, the world stopped
 * and every later save was refused: all unsaved play was lost.
 *
 * The seam server_world_test_light_alloc_cap(21312) refuses any single
 * gameplay light-buffer allocation above the measured largest extent.
 *
 *   carve_explosion : the test_light_queue_equiv explosion fixture (16x16x6
 *                     dirt, power-4 blast, one prescribed drain) run once
 *                     unconstrained and once under the cap. The capped world
 *                     must not stop; ids, metadata, Sky, Block, heightmap of
 *                     the nine chunks and World.rand equal the unconstrained
 *                     run byte for byte, and the persisted world reloads equal.
 *   chained         : sixteen blasts in ONE tick over all nine chunks (no drain between them, as
 *                     Beta's server queues every blast of a tick until
 *                     MinecraftServer.java:331 drains the light queue), more
 *                     pending light than the reserved floor, under the cap:
 *                     same byte-identity, no stop.
 *   midtick         : a refusal in the middle of a tick (a blast's
 *                     reservation, floor gone, every allocation refused)
 *                     stops the world and saves nothing, exactly as today.
 *   floor_short     : a floor refused at creation never stops the world and
 *                     never saves; it is retried only at episode points and
 *                     restored at the next one; a real mid-tick refusal is
 *                     the old stop and the reload shows the last ordinary save.
 *   hold            : the frontier's delayed trim and its 32-page hold cap.
 *   air_blast       : a drain with no seed still trims grown pages.
 *   loading_trim    : a loading drain releases its held frontier at once.
 *   directory       : the seed directory's sub-table crossing under the cap,
 *                     byte-identical, and its explicit capacity bound.
 *   two_worlds      : each live world holds exactly its own floor.
 *   stack_edges     : the paged stack alone, across page edges.
 *   trial_cap       : a checkpoint trial over the hold cap keeps at most the
 *                     cap, saved or failed; an ordinary checkpoint whose trial
 *                     drain is refused a frontier page fails with the
 *                     existing DRAIN_OOM light stop.
 *   account_refusals: the account equals the real held bytes on refusals.
 *   two_world_episodes: independent short-floor episodes of two live worlds.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "block/redstone_server.h"
#include "entity/combat.h"
#include "game/difficulty.h"
#include "item/items.h"
#include "item/inventory.h"
#include "network/client_interface.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "platform/thread.h"
#include "lighting.h"
#include "stack.h"

#define CARVE_LARGEST_EXTENT 21312u /* carve_first_fail.largest_bytes, r5_ab_b11_dec_fancy */

static int s_fail;
static void check(bool ok, const char* what) {
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	if(!ok) s_fail++;
}

struct buf { uint8_t* p; size_t n, cap; };
static void put(struct buf* b, const void* p, size_t n) {
	if(b->n + n > b->cap) {
		b->cap = (b->n + n) * 2 + 4096;
		b->p = realloc(b->p, b->cap);
		assert(b->p);
	}
	memcpy(b->p + b->n, p, n);
	b->n += n;
}
static bool same(const struct buf* a, const struct buf* b) {
	return a->n == b->n && !memcmp(a->p, b->p, a->n);
}
static void first_diff(const char* tag, const struct buf* a, const struct buf* b) {
	size_t n = a->n < b->n ? a->n : b->n, i = 0;
	while(i < n && a->p[i] == b->p[i]) i++;
	if(i == n && a->n == b->n) return;
	printf("    %s: first difference at byte %zu of %zu/%zu\n", tag, i, a->n, b->n);
}

/* ids, metadata, Sky, Block and heightmap of the 3x3 chunks around (0,0). */
static void planes(struct server_world* w, struct buf* b) {
	b->n = 0;
	for(int cx = -1; cx <= 1; cx++) for(int cz = -1; cz <= 1; cz++) {
		struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
		assert(sc);
		put(b, sc->ids, SERVER_CHUNK_IDS_BYTES);
		put(b, sc->metadata, SERVER_CHUNK_NIBBLE_BYTES);
		put(b, sc->lighting_sky, SERVER_CHUNK_NIBBLE_BYTES);
		put(b, sc->lighting_torch, SERVER_CHUNK_NIBBLE_BYTES);
		put(b, sc->heightmap, SERVER_CHUNK_HEIGHTMAP_BYTES);
	}
}

static void* drain_entry(void* arg) {
	(void)arg;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

/* ---- world-level fixture (test_light_queue_equiv / test_tnt_light_halt) ---- */
static struct server_local S;
static char s_dir[220];

static void fixture_dir(const char* id) {
	test_fixture_dir(id, s_dir, sizeof s_dir);
	MKDIR(s_dir);
	char region[300];
	snprintf(region, sizeof region, "%s/region", s_dir);
	MKDIR(region);
}

static struct server_world* sess_open(void) {
	memset(&S, 0, sizeof S);
	if(!server_local_te_tables_init(&S)) abort();
	dict_entity_init(S.entities);
	clin_server_publication_stop(false);
	struct server_world* w = &S.worlds[0];
	string_t level; string_init_set_str(level, s_dir);
	server_world_create(w, level, WORLD_DIM_OVERWORLD, 4242, true);
	string_clear(level);
	w->session = &S; w->local = &S;
	jrand_set_seed(&w->rand, 4242);
	S.scheduled_tick_budget = 128; S.rand_src.seed = 0x9E11u; S.world_time = 6000;
	server_local_skylight_recompute(&S);
	for(int cx = -1; cx <= 1; cx++) for(int cz = -1; cz <= 1; cz++) {
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(w, cx, cz, &sc) && sc);
	}
	assert(server_world_light_drain(w));
	return w;
}
static void sess_close(bool persist) {
	redstone_server_reset();
	if(persist) server_world_destroy(&S.worlds[0]);
	else server_world_discard(&S.worlds[0]);
	dict_entity_clear(S.entities);
}

/* The 16x16x6 dirt slab of chunk (0,0), left pending (no drain). */
static int dirt_slab_pending(struct server_world* w) {
	uint8_t hh = 0;
	assert(server_world_get_height(w, 8, 8, &hh));
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++)
			for(int y = hh; y < hh + 6; y++)
				(void)server_world_set_block(w, x, y, z,
					(struct block_data) {.type = BLOCK_DIRT});
	return hh;
}
/* wide: the slab spans all nine chunks (x, z in -16..31), else chunk (0,0). */
static int dirt_slab(struct server_world* w, bool wide) {
	uint8_t hh = 0;
	assert(server_world_get_height(w, 8, 8, &hh));
	const int h0 = hh;
	const int lo = wide ? -16 : 0, hi = wide ? 32 : 16;
	for(int x = lo; x < hi; x++)
		for(int z = lo; z < hi; z++)
			for(int y = h0; y < h0 + 6; y++)
				(void)server_world_set_block(w, x, y, z,
					(struct block_data) {.type = BLOCK_DIRT});
	assert(server_world_light_drain(w));
	return h0;
}

/* One arm: slab, `n` blasts in one tick, one prescribed drain. Returns the
 * settled planes + World.rand, and (when persist) the reloaded planes. */
struct arm_out {
	struct buf settled, reloaded;
	uint64_t rand_seed;
	bool halted, drained;
	uint32_t seeds_peak, depth_peak;
	size_t seed_cap, undo_cap, pin_cap; /* capacity before the drain */
	size_t seed_allocs, seed_alloc_max, front_allocs, front_alloc_max;
};
/* blasts > 1: a 4 x 4 grid over the nine-chunk slab, all in ONE tick.
 * page_entries != 0: the frontier restarts with that page size (tiny pages
 * cross page edges on almost every push/pop). Before the cap is armed the
 * frontier is reset to its floor, so the capped drain must really grow it. */
static void run_arm(const char* id, int blasts, size_t cap, size_t page_entries,
	struct arm_out* o) {
	fixture_dir(id);
	struct server_world* w = sess_open();
	jrand_set_seed(&w->rand, 4242);
	const int h0 = dirt_slab(w, blasts > 1);
	lighting_test_drain_page_entries(page_entries);
	server_world_test_light_frontier_reset(w);
	lighting_test_drain_page_entries(0);
	assert(server_world_light_floor_ensure(w));
	server_world_test_light_stats_reset();
	server_world_test_light_alloc_cap(cap);
	for(int k = 0; k < blasts; k++) {
		vec3 c = {8.5f, (float)h0 + 5.5f, 8.5f};
		if(blasts > 1) {
			c[0] = -10.5f + 13.0f * (float)(k % 4);
			c[1] = (float)h0 + (k % 3 ? 5.5f : 2.5f);
			c[2] = -10.5f + 13.0f * (float)(k / 4 % 4);
		}
		server_world_explode(w, c, 4.0f);
		if(k == 0) {
			struct server_world_explosion_cost ec;
			server_world_explosion_last_cost(&ec);
			printf("    blast 0: %u cells (seed reservation %u), %u broken\n",
				ec.cells, 2 * ec.cells, ec.broken);
		}
	}
	o->seed_cap = w->light_seed_cap;
	o->undo_cap = w->light_undo_cap;
	o->pin_cap = w->light_pin_cap;
	struct server_world_light_stats st;
	server_world_light_stats(&st);
	o->seeds_peak = st.seeds_peak;
	printf("    %s: pending seeds %zu/cap %zu, undo %zu/%zu, pins %zu/%zu, halted %d\n", id,
		w->light_seed_n, w->light_seed_cap, w->light_undo_n, w->light_undo_cap,
		w->light_pin_n, w->light_pin_cap, server_world_light_halted(w));
	o->drained = server_world_light_drain(w);
	{
		struct server_world_light_drain_rec r;
		server_world_light_drain_last(&r);
		o->depth_peak = r.depth_peak;
		server_world_test_light_alloc_stats(&o->seed_allocs, &o->seed_alloc_max,
			&o->front_allocs, &o->front_alloc_max);
		printf("    %s: drain pops %u, frontier depth peak %u entries; allocations "
			"seed/undo/pin %zu (max %zu B), frontier %zu (max %zu B)\n", id,
			r.pops, r.depth_peak, o->seed_allocs, o->seed_alloc_max,
			o->front_allocs, o->front_alloc_max);
	}
	server_world_test_light_alloc_cap(0);
	o->halted = server_world_light_halted(w);
	o->rand_seed = (uint64_t)w->rand.seed;
	planes(w, &o->settled);
	sess_close(!o->halted);
	if(!o->halted) {
		w = sess_open();
		planes(w, &o->reloaded);
		sess_close(false);
	}
	test_fixture_dir_cleanup(s_dir);
}

static void arm_free(struct arm_out* o) { free(o->settled.p); free(o->reloaded.p); }

static void compare_arms(const char* what, int blasts, bool over_floor) {
	struct arm_out u = {0}, c = {0}, t = {0};
	char id[64];
	snprintf(id, sizeof id, "test_lqpages_%s_free", what);
	run_arm(id, blasts, 0, 0, &u);
	snprintf(id, sizeof id, "test_lqpages_%s_cap", what);
	run_arm(id, blasts, CARVE_LARGEST_EXTENT, 0, &c);
	snprintf(id, sizeof id, "test_lqpages_%s_tiny", what);
	run_arm(id, blasts, CARVE_LARGEST_EXTENT, 3, &t); /* 3-entry frontier pages */
	printf("  %s: %d blast(s), seeds peak %u/%u (free/capped), halted %d/%d\n",
		what, blasts, u.seeds_peak, c.seeds_peak, u.halted, c.halted);
	check(!u.halted && u.drained, "unconstrained run completes (control)");
	check(!c.halted && c.drained && !t.halted && t.drained,
		"capped runs (no single light allocation above 21,312 B; production and "
		"3-entry frontier pages) never stop the world");
	first_diff("settled planes", &u.settled, &c.settled);
	check(same(&u.settled, &c.settled) && same(&u.settled, &t.settled),
		"ids, metadata, Sky, Block, heightmap of all nine chunks byte-identical to the "
		"unconstrained run (production pages and 3-entry pages)");
	check(u.rand_seed == c.rand_seed && u.rand_seed == t.rand_seed, "World.rand stream identical");
	check(!c.halted && same(&c.reloaded, &c.settled),
		"the capped world saves and reloads equal to its settled state");
	check(c.seed_alloc_max <= 4096 && c.front_alloc_max <= 4096
			&& t.seed_alloc_max <= 4096 && t.front_alloc_max <= 4096,
		"every light allocation under the cap was <= 4 KiB");
	if(over_floor) { /* floors: 1,024 seeds, 168 undo columns, 512 pins, 508 frontier entries */
		check(c.seed_cap > 1024 || c.undo_cap > 168 || c.pin_cap > 512,
			"the tick's pending seeds/undo outgrew their reserved floor (pages under the cap)");
		check(c.depth_peak > 2 * LIGHTING_DRAIN_PAGE_ENTRIES && c.front_allocs > 0,
			"the frontier grew beyond its floor under the cap (page allocations > 0)");
	}
	arm_free(&u); arm_free(&c); arm_free(&t);
}

static void case_carve_explosion(void) { compare_arms("carve_explosion", 1, false); }
static void case_chained(void) { compare_arms("chained", 16, true); }

/* Mid-tick refusal: the blast's reservation fails with the floor gone and
 * every light allocation refused. Today's contract, pinned: the world stops,
 * nothing is saved, the committed save is untouched. */
static void case_midtick(void) {
	fixture_dir("test_lqpages_midtick");
	struct server_world* w = sess_open();
	const int h0 = dirt_slab(w, false);
	struct buf committed = {0}, cur = {0};
	planes(w, &committed);
	sess_close(true); /* the committed save */
	w = sess_open();
	server_world_test_light_floor_drop(w);
	server_world_test_light_alloc_cap(1);
	vec3 c = {8.5f, (float)h0 + 5.5f, 8.5f};
	server_world_explode(w, c, 4.0f);
	server_world_test_light_alloc_cap(0);
	check(server_world_light_halted(w) && w->light_fault
		&& w->light_fault_reason == SERVER_LIGHT_FAULT_RESERVE,
		"a mid-tick reservation refusal stops the world (RESERVE)");
	struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(0, 0));
	sc->modified = true;
	check(!server_world_save_chunk(w, false, 0, 0), "no chunk save of the stopped world");
	sess_close(true); /* persisting teardown must write nothing */
	w = sess_open();
	planes(w, &cur);
	check(same(&cur, &committed), "the committed save is untouched (mid-tick refusal saves nothing)");
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
	free(committed.p); free(cur.p);
}

/* ---- session-level fixture for the post-drain last resort --------------- */
static struct server_local SS;
static void full_open(struct server_local* s, const char* root) {
	clin_test_set_block_pack(false);
	memset(s, 0, sizeof *s);
	server_local_test_create_without_thread(s, false, false, false, false,
		false, true, false);
	string_t level;
	string_init_set_str(level, root);
	assert(level_archive_create_new(&s->level, level, 4242, (vec3) {8, 4, 8}));
	string_set(s->level_name, level);
	assert(server_world_create_with_populate_scratch(&s->worlds[0], level,
		WORLD_DIM_OVERWORLD, 4242, true, s->world_populate_scratch));
	string_clear(level);
	s->worlds[0].local = s;
	s->worlds[0].session = s;
	s->scheduled_tick_budget = 128;
	s->rand_src.seed = 0x9E11u;
	s->world_time = 6000;
	server_local_skylight_recompute(s);
	const int pr = MAX_VIEW_DISTANCE;
	for(int cx = -pr; cx <= pr; cx++)
		for(int cz = -pr; cz <= pr; cz++) {
			struct server_chunk* c = NULL;
			bool done = false;
			for(unsigned n = 0; n < 1000 && !done; n++) {
				server_world_begin_update(&s->worlds[0]);
				done = server_world_ensure_populated(&s->worlds[0], s, cx, cz, &c);
			}
			assert(done);
		}
	uint8_t hh = 0;
	assert(server_world_get_height(&s->worlds[0], 8, 8, &hh));
	s->player.has_pos = true;
	s->player.finished_loading = true;
	s->player.x = 8.5;
	s->player.y = hh + (double)PLAYER_EYE_HEIGHT;
	s->player.z = 8.5;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->render_demo_mob = -1;
	s->autosave_ticks = 100000; /* no autosave inside this case */
	s->autosave_timer = 0;
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	server_local_test_set_last_played(INT64_C(1791532400000));
	server_local_request_difficulty(0);
}
static void full_close(struct server_local* s) {
	server_world_discard(&s->worlds[0]); /* never a save of our own */
	level_archive_destroy(&s->level);
	server_world_populate_scratch_destroy(s->world_populate_scratch);
	inventory_destroy(&s->player.inventory, &s->player);
	dict_entity_clear(s->entities);
	dict_autosave_saved_clear(s->autosave_saved_this_epoch);
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
		dict_autosave_saved_clear(s->autosave_saved_this_epoch_w[k]);
	string_clear(s->level_name);
	if(s->residency) mem2_free(s->residency);
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_NORMAL);
	server_local_test_set_last_played(0);
}

static void run_updates(struct server_local* s, int n) {
	for(int t = 0; t < n; t++) {
		s->player.health = MAX_PLAYER_HEALTH;
		server_local_test_update_once(s);
	}
}
static void reload_planes(struct buf* out) {
	memset(&S, 0, sizeof S);
	if(!server_local_te_tables_init(&S)) abort();
	dict_entity_init(S.entities);
	clin_server_publication_stop(false);
	string_t level; string_init_set_str(level, s_dir);
	server_world_create(&S.worlds[0], level, WORLD_DIM_OVERWORLD, 4242, true);
	string_clear(level);
	S.worlds[0].session = &S; S.worlds[0].local = &S;
	for(int cx = -1; cx <= 1; cx++) for(int cz = -1; cz <= 1; cz++) {
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(&S.worlds[0], cx, cz, &sc) && sc);
	}
	planes(&S.worlds[0], out);
	sess_close(false);
}

/* A short floor NEVER stops the world and never saves (lead scope cut
 * 2026-11-26). The floor is refused at world creation (every light
 * allocation refused); the world needs no light memory, so the session keeps
 * running; the floor is retried only at episode points (no allocation request
 * in between) and restored at the next one once memory returns. Short again:
 * no checkpoint is taken while short. Then a REAL mid-tick refusal -> the old
 * lossless stop; a reload shows the last ORDINARY save. */
static void case_floor_short(void) {
	fixture_dir("test_lqpages_floor_short");
	struct server_local* s = &SS;
	server_local_test_light_floor_retry_every(50); /* episode points every 50 ticks here */
	server_world_test_light_alloc_cap(1); /* the floor is refused at creation */
	full_open(s, s_dir);
	struct server_world* w = &s->worlds[0];
	check(!server_world_light_floor_whole(w), "the world was created with a short floor");
	struct buf saved = {0}, cur = {0};
	run_updates(s, 1); /* episode point 0: one retry, refused */
	const size_t att1 = server_world_test_light_alloc_attempts();
	run_updates(s, 48);
	const size_t att49 = server_world_test_light_alloc_attempts();
	printf("  short floor: allocation requests after tick 1 %zu, after tick 49 %zu\n", att1, att49);
	check(!server_world_light_halted(w) && !s->light_stop_published,
		"49 ticks with a short floor and no light work: no stop");
	check(att49 == att1,
		"between episode points a short floor makes NO allocation request (one honest "
		"refusal per episode point, not one per tick)");
	/* the floor becomes available: restored at the NEXT episode point */
	server_world_test_light_alloc_cap(0);
	run_updates(s, 1); /* short tick 49: not an episode point */
	check(!server_world_light_floor_whole(w) && w->light_floor_short_ticks == 50,
		"memory alone does not restore the floor between episode points");
	run_updates(s, 1); /* short tick 50: the episode point */
	check(server_world_light_floor_whole(w) && w->light_floor_short_ticks == 0,
		"the floor is restored at the next episode point and the episode re-arms");
	/* an ORDINARY save, then short again with a visible change that only a
	 * save could carry to disk */
	assert(server_local_test_checkpoint_live_world(s, "lqpages_ordinary"));
	planes(w, &saved);
	server_world_test_light_floor_drop(w);
	server_world_test_light_alloc_cap(1);
	uint8_t hh = 0;
	assert(server_world_get_height(w, 4, 4, &hh));
	assert(server_world_set_block_silent(w, 2, hh + 3, 2, (struct block_data) {.type = BLOCK_STONE}));
	run_updates(s, 12);
	check(!server_world_light_halted(w) && w->light_floor_short_ticks == 12,
		"short again for 12 ticks: no stop");
	/* a REAL refusal mid-tick: a lit write needs a page, none can be had */
	check(!server_world_set_block(w, 4, hh, 4, (struct block_data) {.type = BLOCK_TORCH})
		&& server_world_light_halted(w) && w->light_fault_reason == SERVER_LIGHT_FAULT_RESERVE,
		"a grow that is really refused mid-tick is the old lossless stop");
	server_world_test_light_alloc_cap(0);
	server_local_test_light_floor_retry_every(0);
	check(server_local_test_light_floor_retry_period() == 600,
		"the default retry cadence is LIGHT_FLOOR_RETRY_TICKS = 600 ticks");
	full_close(s);
	reload_planes(&cur);
	first_diff("reload vs the ordinary save", &saved, &cur);
	check(same(&cur, &saved),
		"the reload shows the last ORDINARY save: no checkpoint was taken while the floor was short");
	test_fixture_dir_cleanup(s_dir);
	free(saved.p); free(cur.p);
}

/* Delayed frontier trim (LIGHT_FRONTIER_HOLD_TICKS = 40): after a drain that
 * needed frontier pages beyond the 8 KiB floor, those pages stay with the
 * world and are released after 40 quiet world ticks (one
 * server_world_light_boundary per tick); a small drain within the floor does
 * not restart the hold, a big one does. Prints the held bytes per tick. */
static size_t front_bytes(const struct server_world* w) {
	return lighting_drain_queue_bytes(&w->light_frontier);
}
static void case_hold(void) {
	fixture_dir("test_lqpages_hold");
	struct server_world* w = sess_open();
	const int h0 = dirt_slab(w, true); /* the big drain: 13,824 lit writes */
	assert(server_world_light_boundary(w, false)); /* tick -1: its boundary */
	const size_t big = front_bytes(w);
	size_t series[100];
	for(int t = 0; t < 100; t++) {
		if(t == 20) /* small: a dirt cell inside the slab, a tiny flood */
			assert(server_world_set_block(w, 4, h0 + 2, 4,
				(struct block_data) {.type = BLOCK_STONE}));
		if(t == 60) /* big again: sixteen blasts in one tick */
			for(int k = 0; k < 16; k++) {
				vec3 c = {-10.5f + 13.0f * (float)(k % 4), (float)h0 + (k % 3 ? 5.5f : 2.5f),
					-10.5f + 13.0f * (float)(k / 4 % 4)};
				server_world_explode(w, c, 4.0f);
			}
		assert(server_world_light_drain(w));
		assert(server_world_light_boundary(w, false));
		series[t] = front_bytes(w);
	}
	printf("  held frontier bytes: after the slab drain %zu; per tick 0..99:", big);
	for(int t = 0; t < 100; t++) printf("%s%zu", t % 10 ? " " : "\n   ", series[t]);
	printf("\n");
	const size_t page = LIGHTING_DRAIN_PAGE_ENTRIES * 16u, floor = 2 * page;
	check(big == floor + 32 * page,
		"a 1.1 MB slab flood keeps at most the hold cap: floor + 32 pages = 138,176 B");
	check(series[38] == big,
		"after a big drain its frontier pages stay held through 39 quiet ticks (a small drain at tick 20 included)");
	check(series[39] == floor && series[59] == floor,
		"released to the 2-page floor (8,128 B) at the 40th quiet tick, then the floor stays");
	check(series[60] > floor && series[99] == series[60],
		"a later big drain holds again (its own 40 quiet ticks not yet over at tick 99)");
	check(!server_world_light_halted(w), "held pages never stop the world");
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
}

/* A blast entirely in air reserves seeds/undo/pins but writes nothing: the
 * drain finds no seed; its grown pages still go back to the floor. */
static void case_air_blast(void) {
	fixture_dir("test_lqpages_air_blast");
	struct server_world* w = sess_open();
	vec3 c = {8.5f, 100.5f, 8.5f};
	server_world_explode(w, c, 4.0f);
	struct server_world_explosion_cost ec;
	server_world_explosion_last_cost(&ec);
	printf("  air blast: %u cells, %u broken; caps after the blast seeds %zu undo %zu pins %zu\n",
		ec.cells, ec.broken, w->light_seed_cap, w->light_undo_cap, w->light_pin_cap);
	check(ec.broken == 0 && !server_world_light_pending(w) && 2 * ec.cells > 1024
		&& w->light_seed_cap > 1024,
		"the air blast's reservation grew the seed pages beyond the floor, and queued nothing");
	assert(server_world_light_drain(w));
	check(w->light_seed_cap == 1024 && w->light_undo_cap == 168 && w->light_pin_cap == 512,
		"a drain with no seed still trims the grown pages back to the floor");
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
}

/* Drains outside the tick loop (loading) have no tick boundary: their held
 * frontier pages are released right after the drain. */
static void case_loading_trim(void) {
	fixture_dir("test_lqpages_loading_trim");
	struct server_local* s = &SS;
	full_open(s, s_dir);
	struct server_world* w = &s->worlds[0];
	run_updates(s, 2);
	s->player.finished_loading = false; /* the loading phase: no World.tick */
	(void)dirt_slab_pending(w);
	run_updates(s, 1);
	const size_t front = lighting_drain_queue_bytes(&w->light_frontier);
	struct server_world_light_drain_rec r;
	server_world_light_drain_last(&r);
	printf("  loading drain: depth peak %u entries, frontier held after it %zu B\n",
		r.depth_peak, front);
	check(!server_world_light_pending(w) && r.depth_peak > 2 * LIGHTING_DRAIN_PAGE_ENTRIES
		&& front == 2 * LIGHTING_DRAIN_PAGE_ENTRIES * 16u,
		"the loading drain grew the frontier, and released it to the floor at once");
	s->player.finished_loading = true;
	full_close(s);
	test_fixture_dir_cleanup(s_dir);
}

/* 18,432 lit writes in ONE tick (a 48 x 48 x 8 dirt slab, no drain between):
 * 72 seed pages, so the seed directory crosses into its second 64-page
 * sub-table. Returns the settled planes. */
static void big_tick(const char* id, size_t cap, size_t max_pages, struct arm_out* o,
	size_t* subs, bool* stopped) {
	fixture_dir(id);
	struct server_world* w = sess_open();
	jrand_set_seed(&w->rand, 4242);
	uint8_t hh = 0;
	assert(server_world_get_height(w, 8, 8, &hh));
	server_world_test_light_alloc_cap(cap);
	server_world_test_light_max_pages(max_pages);
	for(int x = -16; x < 32; x++)
		for(int z = -16; z < 32; z++)
			for(int y = hh; y < hh + 8; y++)
				if(!server_world_set_block(w, x, y, z, (struct block_data) {.type = BLOCK_DIRT}))
					goto out;
out:
	*subs = w->light_seeds.subs;
	*stopped = server_world_light_halted(w);
	printf("    %s: %zu seeds pending, %zu seed pages in %zu sub-tables, stopped %d, reason %u\n",
		id, w->light_seed_n, w->light_seeds.pages, w->light_seeds.subs, *stopped,
		(unsigned)w->light_fault_reason);
	if(!*stopped) {
		o->drained = server_world_light_drain(w);
		server_world_test_light_alloc_stats(&o->seed_allocs, &o->seed_alloc_max,
			&o->front_allocs, &o->front_alloc_max);
	} else {
		check(w->light_fault_reason == SERVER_LIGHT_FAULT_RESERVE
			&& w->light_seeds.pages <= max_pages && w->light_seed_n <= max_pages * SERVER_LIGHT_SEEDS_PER_PAGE,
			"past the directory capacity the grow is refused: the lossless RESERVE stop, "
			"no page beyond the bound, no overflow");
	}
	server_world_test_light_alloc_cap(0);
	server_world_test_light_max_pages(0);
	o->halted = server_world_light_halted(w);
	o->rand_seed = (uint64_t)w->rand.seed;
	planes(w, &o->settled);
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
}
static void case_directory(void) {
	struct arm_out u = {0}, c = {0}, b = {0};
	size_t su = 0, sc = 0, sb = 0;
	bool xu, xc, xb;
	big_tick("test_lqpages_dir_free", 0, 0, &u, &su, &xu);
	big_tick("test_lqpages_dir_cap", CARVE_LARGEST_EXTENT, 0, &c, &sc, &xc);
	check(!xu && !xc && su == 2 && sc == 2 && u.drained && c.drained,
		"18,432 seeds in one tick: the seed directory uses 2 sub-tables, capped and uncapped, no stop");
	check(c.seed_alloc_max <= 4096 && c.front_alloc_max <= 4096,
		"every allocation under the 21,312 B cap was <= 4 KiB (pages and sub-tables)");
	first_diff("directory planes", &u.settled, &c.settled);
	check(same(&u.settled, &c.settled) && u.rand_seed == c.rand_seed,
		"crossing a directory sub-table boundary under the cap is byte-identical to uncapped");
	/* the capacity bound, lowered to 70 pages (17,920 seeds) by the seam */
	big_tick("test_lqpages_dir_bound", 0, 70, &b, &sb, &xb);
	check(xb, "the directory capacity bound is reached and refused explicitly");
	arm_free(&u); arm_free(&c); arm_free(&b);
}

/* Each live world holds its own floor: two worlds hold exactly twice it. */
static void case_two_worlds(void) {
	fixture_dir("test_lqpages_two_worlds");
	struct server_world* w = sess_open();
	string_t level; string_init_set_str(level, s_dir);
	server_world_create_owned(&S.worlds[1], level, WORLD_DIM_NETHER, 4242, true, &S, 1);
	string_clear(level);
	S.worlds[1].local = &S;
	const size_t a = server_world_light_held_bytes(w), b = server_world_light_held_bytes(&S.worlds[1]);
	struct server_world_light_hb hb;
	server_world_light_hb(&hb);
	printf("  two worlds at rest: %zu B + %zu B = %zu B (heartbeat slots %u / %u B)\n",
		a, b, a + b, hb.bytes[0], hb.bytes[1]);
	check(a == b && hb.bytes[0] == a && hb.bytes[1] == b
		&& (sizeof(void*) != 8 || (a == 42512 && a + b == 85024)),
		"each live world holds exactly its own floor (PC 42,512 B), two worlds 85,024 B; "
		"the account is refreshed at creation");
	server_world_discard(&S.worlds[1]);
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
}

/* The paged stack alone (lighting_drain_queue_init with 4-entry pages),
 * independent of the goldens: push at a page end, pop at index 0 of a page,
 * depth an exact multiple of the page size, push right after a pop across an
 * edge, page list growth, trim to keep. */
struct pe { int32_t x, y, z; bool f; };
static void case_stack_edges(void) {
	struct stack q;
	lighting_test_drain_page_entries(4);
	lighting_drain_queue_init(&q);
	lighting_test_drain_page_entries(0);
	bool ok = q.client_paged && q.page_entries == 4 && sizeof(struct pe) == q.element_size;
	for(int i = 0; i < 12; i++) { /* 3 full pages: depth a multiple of 4 */
		struct pe e = {i, -i, 3 * i, (i & 1) != 0};
		stack_push(&q, &e);
	}
	size_t base = 0, cap = 0;
	struct pe* pg = stack_paged_page(&q, 11, &base, &cap);
	ok = ok && stack_size(&q) == 12 && q.length == 12 && base == 8 && cap == 4 && pg[3].x == 11;
	struct pe e = {12, -12, 36, false};
	stack_push(&q, &e); /* at a page end: a 4th page */
	ok = ok && q.length == 16 && stack_size(&q) == 13;
	for(int i = 12; i >= 8; i--) { /* pops cross the edge back to page 2 */
		struct pe g = {0};
		ok = ok && stack_pop(&q, &g) && g.x == i && g.y == -i && g.z == 3 * i;
	}
	ok = ok && stack_size(&q) == 8; /* index 0 of page 3 */
	struct pe h = {100, 0, 0, true};
	stack_push(&q, &h); /* push right after the edge-crossing pop */
	struct pe r = {0};
	stack_at(&q, &r, 8);
	ok = ok && r.x == 100 && r.f && stack_size(&q) == 9;
	for(int i = 8; i >= 0; i--) {
		struct pe g = {0};
		ok = ok && stack_pop(&q, &g) && g.x == (i == 8 ? 100 : i);
	}
	ok = ok && stack_empty(&q);
	const size_t full = stack_storage_bytes(&q);
	stack_paged_trim(&q, 4);
	ok = ok && q.length == 4
		&& stack_storage_bytes(&q) == stack_paged_owner_bytes() + stack_paged_page_bytes(4)
		&& full == stack_paged_owner_bytes() + 4 * stack_paged_page_bytes(4);
	stack_paged_trim(&q, 0);
	ok = ok && q.length == 0 && q.data == NULL;
	stack_destroy(&q);
	check(ok, "paged stack: page-end push, index-0 pop, exact page multiples, push after an "
		"edge-crossing pop, growth and trim-to-keep all keep order and contents");
}

/* G: a checkpoint trial whose flood exceeds floor + 32 frontier pages: the
 * retained frontier is capped after the trial, saved or failed, and a world
 * that is not ticked afterwards stays within the cap. */
static void case_trial_cap(void) {
	const size_t cap = (2 + 32) * LIGHTING_DRAIN_PAGE_ENTRIES;
	{ /* first, in a clean process state (a stopped trial below raises the publication stop) */
		/* KEPT behaviour (server_world.c trial path): the ORDINARY checkpoint
		 * helper, ordinary reason, with pending light whose trial drain is
		 * refused a frontier page -> the checkpoint fails, the world is halted,
		 * fault reason DRAIN_OOM (the pre-existing stop, unchanged). */
		fixture_dir("test_lqpages_trial_cap_oom");
		struct server_local* s = &SS;
		full_open(s, s_dir);
		struct server_world* w = &s->worlds[0];
		run_updates(s, 2);
		uint8_t hh = 0;
		assert(server_world_get_height(w, 4, 4, &hh));
		assert(server_world_set_block(w, 4, hh, 4, (struct block_data) {.type = BLOCK_TORCH}));
		server_world_test_light_frontier_reset(w); /* the trial must grow the frontier */
		server_world_test_light_alloc_cap(1);       /* ... and cannot */
		const bool saved = server_local_test_checkpoint_live_world(s, "lqpages_ordinary");
		server_world_test_light_alloc_cap(0);
		printf("  ordinary checkpoint, pending light, frontier refused: saved %d, halted %d, reason %u\n",
			saved, server_world_light_halted(w), (unsigned)w->light_fault_reason);
		check(!saved, "the ordinary checkpoint whose trial drain is refused a frontier page fails");
		check(server_world_light_halted(w), "... and the world is halted");
		check(w->light_fault_reason == SERVER_LIGHT_FAULT_DRAIN_OOM,
			"... with fault reason SERVER_LIGHT_FAULT_DRAIN_OOM (the existing stop)");
		full_close(s);
		test_fixture_dir_cleanup(s_dir);
	}
	for(int fail = 0; fail < 2; fail++) {
		fixture_dir(fail ? "test_lqpages_trial_cap_fail" : "test_lqpages_trial_cap");
		struct server_world* w = sess_open();
		(void)dirt_slab_pending(w); /* 1,536 writes pending: a big flood */
		for(int x = -16; x < 32; x++)
			for(int z = -16; z < 32; z++)
				(void)server_world_set_block(w, x, 120, z, (struct block_data) {.type = BLOCK_STONE});
		if(fail)
			lighting_test_drain_fail_reserve_after(60); /* mid-flood */
		const bool saved = server_world_checkpoint_chunks(w);
		lighting_test_drain_fail_reserve_after(-1);
		struct server_world_light_drain_rec r;
		server_world_light_drain_last(&r);
		const size_t len = w->light_frontier.length, used = stack_size(&w->light_frontier);
		printf("  trial (%s): saved %d, flood depth peak %u entries, frontier kept %zu entries "
			   "(%zu in use), cap %zu\n", fail ? "fault" : "clean", saved, r.depth_peak, len, used, cap);
		check(r.depth_peak > cap && (fail ? !saved : saved)
			&& len <= (used > cap ? used + LIGHTING_DRAIN_PAGE_ENTRIES : cap),
			fail ? "a FAILED trial with a flood over the cap keeps at most its retained "
				   "entries' pages or the cap"
				 : "a saved trial with a flood over the cap keeps at most floor + 32 frontier pages");
		check(w->light_frontier.length == len, "with no further tick the world stays within the cap");
		sess_close(false);
		test_fixture_dir_cleanup(s_dir);
	}
}

/* 5: the account is refreshed on every exit: a growth that took a sub-table
 * and was then refused a page; a world created in slot 1 with its floor
 * refused shows its own bytes, not slot 0's. */
static void case_account_refusals(void) {
	fixture_dir("test_lqpages_account");
	struct server_world* w = sess_open();
	server_world_test_light_floor_drop(w);
	server_world_test_light_alloc_cap(SERVER_LIGHT_SUB_PAGES * sizeof(void*)); /* sub-tables only */
	uint8_t hh = 0;
	assert(server_world_get_height(w, 8, 8, &hh));
	const bool wrote = server_world_set_block(w, 3, hh, 3, (struct block_data) {.type = BLOCK_STONE});
	server_world_test_light_alloc_cap(0);
	struct server_world_light_hb hb;
	server_world_light_hb(&hb);
	printf("  partial growth refused: wrote %d, held %zu B (sub-tables %zu), account %u B\n",
		wrote, server_world_light_held_bytes(w), w->light_seeds.subs, hb.bytes[0]);
	check(!wrote && w->light_seeds.subs == 1 && w->light_seeds.pages == 0
		&& hb.bytes[0] == server_world_light_held_bytes(w),
		"a refused growth that kept a sub-table: the account equals the real held bytes");
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
	/* slot 1 created with its floor refused */
	fixture_dir("test_lqpages_account2");
	w = sess_open();
	string_t level; string_init_set_str(level, s_dir);
	server_world_test_light_alloc_cap(1);
	server_world_create_owned(&S.worlds[1], level, WORLD_DIM_NETHER, 4242, true, &S, 1);
	server_world_test_light_alloc_cap(0);
	string_clear(level);
	server_world_light_hb(&hb);
	printf("  slot 1 created short: held %zu B, account slot 1 %u B, slot 0 %u B\n",
		server_world_light_held_bytes(&S.worlds[1]), hb.bytes[1], hb.bytes[0]);
	check(hb.bytes[1] == server_world_light_held_bytes(&S.worlds[1])
		&& hb.bytes[0] == server_world_light_held_bytes(w),
		"a failed creation accounts that world's own real bytes (slot 1), slot 0 unchanged");
	server_world_discard(&S.worlds[1]);
	sess_close(false);
	test_fixture_dir_cleanup(s_dir);
}

/* 6b: two live worlds (Overworld + Nether), the secondary world really
 * ticked: independent shortfall episodes and retries, no stop. */
static void case_two_world_episodes(void) {
	fixture_dir("test_lqpages_two_episodes");
	struct server_local* s = &SS;
	full_open(s, s_dir);
	server_world_create_owned(&s->worlds[1], s->level_name, WORLD_DIM_NETHER, 4242, true, s, 1);
	s->worlds[1].local = s;
	s->world_slot_state[1] = SERVER_WORLD_SLOT_LIVE;
	struct server_chunk* c = NULL;
	assert(server_world_load_chunk(&s->worlds[1], 0, 0, &c) && c);
	server_local_test_light_floor_retry_every(20);
	run_updates(s, 2);
	const bool live1 = server_local_world_live(&s->worlds[1]);
	/* both worlds short, world 1 ten ticks later than world 0 */
	server_world_test_light_alloc_cap(1);
	server_world_test_light_floor_drop(&s->worlds[0]);
	run_updates(s, 10);
	const size_t att_a = server_world_test_light_alloc_attempts();
	server_world_test_light_floor_drop(&s->worlds[1]);
	run_updates(s, 10);
	const size_t att_b = server_world_test_light_alloc_attempts();
	printf("  two worlds: secondary live %d; short ticks %u / %u; allocation requests in the "
		"second 10 ticks %zu\n", live1, s->worlds[0].light_floor_short_ticks,
		s->worlds[1].light_floor_short_ticks, att_b - att_a);
	check(live1 && s->worlds[0].light_floor_short_ticks == 20
		&& s->worlds[1].light_floor_short_ticks == 10 && att_b - att_a == 1
		&& !server_world_light_halted(&s->worlds[0]) && !server_world_light_halted(&s->worlds[1]),
		"each world counts its own episode (20 / 10 short ticks; the secondary world's "
		"boundary really ticked and retried at its own episode point); no stop");
	server_world_test_light_alloc_cap(0);
	server_local_test_light_floor_retry_every(0);
	server_world_discard(&s->worlds[1]);
	s->world_slot_state[1] = 0;
	full_close(s);
	test_fixture_dir_cleanup(s_dir);
}

struct test_case { const char* name; void (*run)(void); };
static const struct test_case cases[] = {
	{"carve_explosion", case_carve_explosion},
	{"chained", case_chained},
	{"midtick", case_midtick},
	{"floor_short", case_floor_short},
	{"hold", case_hold},
	{"air_blast", case_air_blast},
	{"loading_trim", case_loading_trim},
	{"directory", case_directory},
	{"two_worlds", case_two_worlds},
	{"stack_edges", case_stack_edges},
	{"trial_cap", case_trial_cap},
	{"account_refusals", case_account_refusals},
	{"two_world_episodes", case_two_world_episodes},
};

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init());
	assert(svin_init());
	struct thread drain;
	assert(thread_create(&drain, drain_entry, NULL, 64));
	blocks_init();
	items_init();
	int ran = 0;
	for(size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		if(argc > 1 && strcmp(argv[1], cases[i].name)) continue;
		printf("case %s\n", cases[i].name);
		cases[i].run();
		ran++;
	}
	assert(ran > 0 && "unknown case");
	if(s_fail) {
		printf("test_light_queue_pages: %d FAIL\n", s_fail);
		return 1;
	}
	printf("test_light_queue_pages: PASS\n");
	return 0;
}
