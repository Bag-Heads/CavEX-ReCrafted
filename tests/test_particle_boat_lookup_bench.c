/*
	test_particle_boat_lookup_bench -- PERF-PARTICLE-FIX PC micro-bench (not a
	ctest; read its stdout like bench_mesher). particle_update wall time, OLD
	path (test-only force-walk: one full client-entity-list walk per
	nonzero-axis particle move) vs NEW path (one boat snapshot per update),
	same scene from the same RNG state: mob_death bursts + smoke + bubbles
	every tick over E client entities (+ one live boat far away, so the boat
	box is built and tested but never clips).
	The bench main is NDEBUG; the engine objects come from the test pool,
	which keeps asserts on (-UNDEBUG) in both paths alike. PC only: the
	Wii number comes from the CW_PARTICLE_DIAG perf_stress_5m re-measure.
*/
#ifndef NDEBUG
#define NDEBUG
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "block/blocks.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "item/items.h"
#include "particle.h"
#include "platform/watchdog.h"
#include "world.h"

#define WARM 40
#define TICKS 200
#define MAX_E 1000
static struct entity s_ents[MAX_E + 1];

static uint64_t now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void atlas(void) {
	static uint8_t block[TEXAT_MAX], part[TEXAT_MAX];
	tex_atlas_tables_export(block, part);
	memset(part, 0, sizeof part);
	for(unsigned k = 0; k < 8; k++)
		part[TEXAT_PARTICLE_SMOKE_0 + k] = (uint8_t)(10 + k);
	part[TEXAT_PARTICLE_BUBBLE] = 40;
	tex_atlas_tables_import(block, part);
}

static const vec3 EYE = {6.5F, 110.0F, 8.5F};

static void populate(unsigned items, unsigned boats) {
	dict_entity_reset(gstate.entities);
	for(unsigned i = 0; i < items; i++) {
		struct entity* e = &s_ents[i];
		memset(e, 0, sizeof *e);
		e->type = ENTITY_ITEM;
		e->delay_destroy = -1;
		dict_entity_set_at(gstate.entities, 2000 + i, e);
	}
	if(boats) {
		struct entity* e = &s_ents[MAX_E];
		memset(e, 0, sizeof *e);
		entity_boat(9000, e, false, &gstate.world);
		e->pos[0] = 500.0F;
		e->pos[1] = 64.0F;
		e->pos[2] = -500.0F;
		dict_entity_set_at(gstate.entities, 9000, e);
	}
}

static void spawn(int tick) {
	vec3 at = {EYE[0], EYE[1], EYE[2]};
	vec3 v = {0.02F, 0.0F, -0.01F};
	watchdog_phase_main(WDM_CLIENT_TICK);
	for(int k = 0; k < 4; k++) /* four mobs die every tick */
		particle_generate_beta_death(at, 0.6F, 1.8F);
	particle_generate_beta_smoke(at, (vec3) {0}, 1.0F);
	particle_generate_beta_bubble(at, v);
	if(tick % 5 == 0) particle_generate_beta_splash(at, v);
}

static uint64_t hash_state(uint64_t h) {
	size_t n = particle_test_count();
	for(size_t i = 0; i < n; i++) {
		struct particle p;
		particle_test_get(i, &p);
		const unsigned char* b = (const unsigned char*)p.pos;
		for(size_t k = 0; k < sizeof p.pos + sizeof p.pos_old + sizeof p.vel; k++)
			h = (h ^ b[k]) * 1099511628211ull; /* pos, pos_old, vel are adjacent */
	}
	return h;
}

struct result {
	uint64_t ns, hash;
	size_t particles;
	struct entity_particle_boats_test_stats st;
};

static void run(bool old_path, struct result* r) {
	struct random_gen saved = gstate.rand_src;
	entity_particle_boats_test_force_walk(old_path);
	particle_clear_all();
	particle_set_camera((float*)EYE);
	for(int k = 0; k < WARM; k++) {
		spawn(k);
		particle_update();
	}
	struct entity_particle_boats_test_stats junk;
	entity_particle_boats_test_take(&junk);
	memset(r, 0, sizeof *r);
	r->hash = 1469598103934665603ull;
	for(int k = 0; k < TICKS; k++) {
		spawn(WARM + k);
		uint64_t t0 = now_ns();
		particle_update();
		r->ns += now_ns() - t0;
		r->particles += particle_test_count();
		r->hash = hash_state(r->hash);
	}
	entity_particle_boats_test_take(&r->st);
	entity_particle_boats_test_force_walk(false);
	gstate.rand_src = saved;
}

int main(void) {
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	atlas();
	particle_init();
	static const unsigned es[] = {0, 50, 200, 1000};
	printf("test_particle_boat_lookup_bench: %d ticks after %d warm-up, 4 mob deaths "
		   "+ smoke + bubble per tick\n", TICKS, WARM);
	printf("%6s %5s %9s %10s %12s %12s %8s %s\n", "ents", "boat", "avg_parts",
		   "queries", "old_us/upd", "new_us/upd", "speedup", "identical");
	bool all_same = true;
	for(unsigned c = 0; c < sizeof es / sizeof es[0]; c++) {
		for(unsigned boats = 0; boats < 2; boats++) {
			populate(es[c], boats);
			struct result o, n;
			run(true, &o);
			run(false, &n);
			bool same = o.hash == n.hash && o.particles == n.particles
				&& o.st.walk_queries == n.st.snap_queries;
			all_same &= same;
			double ou = (double)o.ns / TICKS / 1000.0;
			double nu = (double)n.ns / TICKS / 1000.0;
			printf("%6u %5u %9zu %10u %12.1f %12.1f %7.1fx %s\n", es[c] + boats,
				   boats, o.particles / TICKS, o.st.walk_queries, ou, nu,
				   nu > 0 ? ou / nu : 0.0, same ? "yes" : "NO");
		}
	}
	printf("%s\n", all_same ? "all configurations identical (hash of pos/pos_old/vel "
		   "per tick, particle counts, query counts)" : "MISMATCH");
	return all_same ? 0 : 1;
}
