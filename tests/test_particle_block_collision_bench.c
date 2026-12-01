/*
	test_particle_block_collision_bench -- PFX-BLOCK PC micro-bench (not a
	ctest; read its stdout like bench_mesher). particle_update wall time, OLD
	path (test-only force-walk: every axis clip walks its own block cells, two
	getBoundingBox calls per solid cell) vs NEW path (one block gather per
	particle move), same scene from the same RNG state: mob_death bursts +
	smoke + explosion smoke every tick, over three grounds: open floor (mostly
	air), a stair/slab/fence field, and inside unloaded columns (all stone).
	The bench main is NDEBUG; the engine objects come from the test pool,
	which keeps asserts on (-UNDEBUG) in both paths alike. PC only: the Wii
	number comes from the CW_PARTICLE_DIAG perf_stress_5m re-measure.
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
#define FLOOR 60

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

static void put_block(int x, int y, int z, uint8_t type, uint8_t meta) {
	world_set_block(&gstate.world, x, y, z,
					(struct block_data) {.type = type, .metadata = meta},
					false);
}

/* x, z in [0, 32): open floor for x < 16, a stair/slab/fence field for
 * x >= 16. Columns outside are unloaded (read as stone). */
static void terrain(void) {
	for(int x = 0; x < 32; x++)
		for(int z = 0; z < 32; z++) {
			for(int y = FLOOR - 11; y < FLOOR + 20; y++)
				put_block(x, y, z, BLOCK_AIR, 0);
			put_block(x, FLOOR - 1, z, BLOCK_STONE, 0);
			if(x >= 16) {
				static const uint8_t T[] = {BLOCK_STONE_STAIRS, BLOCK_SLAB,
											BLOCK_FENCE, BLOCK_WOODEN_STAIRS};
				put_block(x, FLOOR, z, T[(x + z) & 3], (uint8_t)((x * 3 + z) & 3));
			}
		}
}

static const struct {
	const char* name;
	float at[3];
} GROUNDS[] = {
	{"open floor", {8.5F, FLOOR + 1.0F, 8.5F}},
	{"stairs/slabs/fences", {24.5F, FLOOR + 1.5F, 16.5F}},
	{"unloaded (stone)", {-40.5F, FLOOR + 1.0F, -40.5F}},
};

static unsigned s_ground;

static void spawn(int tick) {
	vec3 at = {GROUNDS[s_ground].at[0], GROUNDS[s_ground].at[1],
			   GROUNDS[s_ground].at[2]};
	watchdog_phase_main(WDM_CLIENT_TICK);
	for(int k = 0; k < 4; k++) /* four mobs die every tick */
		particle_generate_beta_death(at, 0.6F, 1.8F);
	particle_generate_beta_smoke(at, (vec3) {0}, 1.0F);
	if(tick % 4 == 0) particle_generate_explosion_smoke(at, 1.0F);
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
	struct entity_particle_blocks_test_stats st;
};

static void run(bool old_path, struct result* r) {
	struct random_gen saved = gstate.rand_src;
	entity_particle_blocks_test_force_walk(old_path);
	particle_clear_all();
	particle_set_camera((vec3) {GROUNDS[s_ground].at[0], GROUNDS[s_ground].at[1],
								GROUNDS[s_ground].at[2]});
	for(int k = 0; k < WARM; k++) {
		spawn(k);
		particle_update();
	}
	struct entity_particle_blocks_test_stats junk;
	entity_particle_blocks_test_take(&junk);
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
	entity_particle_blocks_test_take(&r->st);
	entity_particle_blocks_test_force_walk(false);
	gstate.rand_src = saved;
}

int main(void) {
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	atlas();
	particle_init();
	terrain();
	printf("test_particle_block_collision_bench: %d ticks after %d warm-up, 4 mob "
		   "deaths + smoke (+ explosion smoke every 4th) per tick\n", TICKS, WARM);
	printf("%-20s %9s %10s %11s %12s %12s %8s %s\n", "ground", "avg_parts",
		   "moves", "cached_ax", "old_us/upd", "new_us/upd", "speedup",
		   "identical");
	bool all_same = true;
	for(unsigned g = 0; g < sizeof GROUNDS / sizeof GROUNDS[0]; g++) {
		s_ground = g;
		struct result o, n;
		run(true, &o);
		run(false, &n);
		bool same = o.hash == n.hash && o.particles == n.particles;
		all_same &= same;
		double ou = (double)o.ns / TICKS / 1000.0;
		double nu = (double)n.ns / TICKS / 1000.0;
		printf("%-20s %9zu %10u %11u %12.1f %12.1f %7.2fx %s\n", GROUNDS[g].name,
			   o.particles / TICKS, n.st.armed, n.st.cached_axes, ou, nu,
			   nu > 0 ? ou / nu : 0.0, same ? "yes" : "NO");
	}
	printf("%s\n", all_same ? "all grounds identical (hash of pos/pos_old/vel per "
		   "tick, particle counts)" : "MISMATCH");
	return all_same ? 0 : 1;
}
