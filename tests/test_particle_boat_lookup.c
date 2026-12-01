/*
	test_particle_boat_lookup -- PERF-PARTICLE-FIX (T1 equivalence).

	particle_update used to walk the WHOLE client entity list for boats on
	every nonzero-axis particle move (entity.c entity_boat_boxes_visit, the
	particle collision body is type 0 = ENTITY_LOCAL_PLAYER). It now takes one
	boat snapshot per update (entity_particle_boats_begin) and the moves visit
	only those boats. This test runs the OLD path (the test-only force-walk
	switch: nothing armed, every query is the full walk) and the NEW path on
	the same scripted scenes from the same RNG state and compares, after EVERY
	tick, every field of every live particle byte for byte (pos, pos_old, vel
	-- velocity carries the onGround outcome: ground zeroes/damps it --, age,
	lifetime, ...), plus the particle count and the cosmetic RNG stream.

	Scenes (300 ticks of per-tick spawns incl. mob_death bursts):
	  A. 300 plain client entities + 6 boats in dict order: under, beside and
	     above the spawn point (in range), two far away, one DEAD
	     (delay_destroy 0, skipped by both paths) right under the spawn;
	  B. overflow: ENTITY_PARTICLE_BOATS_MAX + 6 boats (some near): the new
	     path arms nothing and falls back to the full walk;
	  C. no boats at all;
	  D. (r2) exactly ENTITY_PARTICLE_BOATS_MAX live boats: armed, no overflow;
	  E. (r2) 300 entities + 6 boats but NO particles, and F. only
	     non-colliding particles (torch flame, portal): the lazy walk never
	     runs (0 builds, 0 queries), results identical.
	Reachability: the test counters show the old run answered every query by
	the full walk (armed 0, snap 0) and the new run by the snapshot (armed ==
	ticks, walk 0) with the SAME number of queries; scene A with the near
	boats moved away gives a different result (the boats really clip).
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "item/items.h"
#include "particle.h"
#include "platform/watchdog.h"
#include "world.h"

#ifndef CAVEWII_PARTICLE_TEST
#error "needs the test pool (CAVEWII_PARTICLE_TEST)"
#endif

#define TICKS 300
#define ITEMS 300
#define MAX_BOATS (ENTITY_PARTICLE_BOATS_MAX + 6)
static struct entity s_items[ITEMS];
static struct entity s_boats[MAX_BOATS];
static unsigned s_failures, s_checks;

static void eq(const char* what, uint64_t got, uint64_t want) {
	s_checks++;
	if(got != want) {
		s_failures++;
		printf("FAIL %s: got %llu want %llu\n", what, (unsigned long long)got,
			   (unsigned long long)want);
	} else
		printf("ok   %s = %llu\n", what, (unsigned long long)got);
}

static void atlas(void) {
	static uint8_t block[TEXAT_MAX], part[TEXAT_MAX];
	tex_atlas_tables_export(block, part);
	memset(part, 0, sizeof part);
	for(unsigned k = 0; k < 8; k++)
		part[TEXAT_PARTICLE_SMOKE_0 + k] = (uint8_t)(10 + k);
	part[TEXAT_PARTICLE_SPLASH_0] = 20;
	for(unsigned k = 0; k < 5; k++)
		part[TEXAT_PARTICLE_DROP_TINY_0 + k] = (uint8_t)(30 + k);
	part[TEXAT_PARTICLE_BUBBLE] = 40;
	part[TEXAT_PARTICLE_FLAME] = 41;
	part[TEXAT_PARTICLE_EMBER] = 42;
	part[TEXAT_PARTICLE_NOTE] = 43;
	part[TEXAT_PARTICLE_HEART] = 44;
	tex_atlas_tables_import(block, part);
}

static const vec3 EYE = {6.5F, 110.0F, 8.5F};

/* The client entity list for one scene. Items and boats interleave by id. */
static void populate(unsigned items, unsigned boats, bool near) {
	dict_entity_reset(gstate.entities);
	unsigned id = 1000;
	unsigned b = 0;
	for(unsigned i = 0; i < items || b < boats; i++) {
		if(i < items) {
			struct entity* e = &s_items[i];
			memset(e, 0, sizeof *e);
			e->type = ENTITY_ITEM;
			e->delay_destroy = -1;
			e->pos[0] = EYE[0] + (float)(i % 7);
			e->pos[1] = EYE[1];
			e->pos[2] = EYE[2];
			dict_entity_set_at(gstate.entities, id++, e);
		}
		if(b < boats && (i % 37 == 5 || i >= items)) {
			struct entity* e = &s_boats[b];
			memset(e, 0, sizeof *e);
			entity_boat(id, e, false, &gstate.world);
			/* near: 0 under, 1 beside (+x), 2 above, 5 DEAD under; 3, 4 and
			 * the overflow extras far, except every 9th extra under. */
			float x = 1000.0F + 4.0F * (float)b, y = 64.0F, z = -1000.0F;
			if(near) {
				if(b == 0 || b == 5 || (b > 5 && b % 9 == 0)) {
					x = EYE[0]; y = EYE[1] - 1.0F; z = EYE[2];
				} else if(b == 1) {
					x = EYE[0] + 1.1F; y = EYE[1] - 0.2F; z = EYE[2];
				} else if(b == 2) {
					x = EYE[0]; y = EYE[1] + 1.4F; z = EYE[2] - 0.3F;
				}
			}
			e->pos[0] = x;
			e->pos[1] = y;
			e->pos[2] = z;
			if(b == 5)
				e->delay_destroy = 0; /* dead: both paths skip it */
			dict_entity_set_at(gstate.entities, id++, e);
			b++;
		}
	}
}

enum spawn_mode { SPAWN_ALL, SPAWN_NONE, SPAWN_NONCOLLIDING };
static enum spawn_mode s_mode;

static void spawn(int tick) {
	vec3 at = {EYE[0], EYE[1], EYE[2]};
	vec3 v = {0.02F, 0.0F, -0.01F};
	vec3 side = {EYE[0] + 0.6F, EYE[1] - 0.3F, EYE[2] + 0.2F};
	watchdog_phase_main(WDM_CLIENT_TICK);
	if(s_mode == SPAWN_NONE)
		return;
	if(s_mode == SPAWN_NONCOLLIDING) {
		particle_generate_torch(at);
		if(tick % 3 == 0) particle_generate_portal(at, v);
		return;
	}
	particle_generate_beta_bubble(at, v);
	if(tick % 2 == 0) particle_generate_beta_smoke(at, (vec3) {0}, 1.0F);
	if(tick % 3 == 0) particle_generate_beta_splash(at, v);
	if(tick % 4 == 0) particle_generate_beta_dust(at);
	if(tick % 5 == 0) particle_generate_beta_lava(at);
	if(tick % 7 == 0) particle_generate_beta_fragment(at, 14);
	if(tick % 13 == 0) particle_generate_explosion_smoke(side, 1.0F);
	if(tick % 30 == 0) particle_generate_beta_water_entry(at, EYE[1], 0.3F, v);
	if(tick % 10 == 0) { /* mob_death bursts, several mobs */
		particle_generate_beta_death(at, 0.6F, 1.8F);
		particle_generate_beta_death(side, 0.3F, 0.9F);
		particle_generate_beta_death(at, 1.4F, 0.9F);
	}
	if(tick % 11 == 0) particle_generate_torch(at);
}

struct trace {
	unsigned char* buf;
	size_t len, cap;
	size_t tick_end[TICKS];
	size_t final_count;
	struct random_gen rng;
	struct entity_particle_boats_test_stats st;
};

static void put(struct trace* t, const void* v, size_t n) {
	if(t->len + n > t->cap) {
		t->cap = (t->cap ? t->cap * 2 : 1u << 20) + n;
		t->buf = realloc(t->buf, t->cap);
		assert(t->buf);
	}
	memcpy(t->buf + t->len, v, n);
	t->len += n;
}

/* Every field, no padding bytes. */
static void put_particle(struct trace* t, const struct particle* p) {
	put(t, p->pos, sizeof p->pos);
	put(t, p->pos_old, sizeof p->pos_old);
	put(t, p->vel, sizeof p->vel);
	put(t, p->tex_uv, sizeof p->tex_uv);
	put(t, &p->size, sizeof p->size);
	put(t, &p->age, sizeof p->age);
	put(t, &p->lifetime, sizeof p->lifetime);
	put(t, &p->tex, sizeof p->tex);
	put(t, &p->gravity, sizeof p->gravity);
	put(t, &p->r, sizeof p->r);
	put(t, &p->g, sizeof p->g);
	put(t, &p->b, sizeof p->b);
	put(t, &p->ignore_light, sizeof p->ignore_light);
	put(t, &p->bubble, sizeof p->bubble);
	put(t, &p->portal, sizeof p->portal);
	put(t, &p->portal_y, sizeof p->portal_y);
	uint32_t bits = (uint32_t)p->atlas | (uint32_t)p->extra_fx << 2
		| (uint32_t)p->lava_emit << 5 | (uint32_t)p->dust << 6
		| (uint32_t)p->spawner_fx << 7;
	put(t, &bits, sizeof bits);
}

static void run(struct trace* t, bool old_path) {
	memset(t, 0, sizeof *t);
	struct random_gen saved = gstate.rand_src;
	entity_particle_boats_test_force_walk(old_path);
	struct entity_particle_boats_test_stats junk;
	entity_particle_boats_test_take(&junk);
	particle_clear_all();
	particle_set_camera((float*)EYE);
	for(int k = 0; k < TICKS; k++) {
		spawn(k);
		particle_update();
		size_t n = particle_test_count();
		put(t, &n, sizeof n);
		for(size_t i = 0; i < n; i++) {
			struct particle p;
			bool got = particle_test_get(i, &p);
			assert(got);
			(void)got;
			put_particle(t, &p);
		}
		t->tick_end[k] = t->len;
	}
	t->final_count = particle_test_count();
	entity_particle_boats_test_take(&t->st);
	entity_particle_boats_test_force_walk(false);
	t->rng = gstate.rand_src;
	gstate.rand_src = saved;
}

static int first_diff_tick(const struct trace* a, const struct trace* b) {
	for(int k = 0; k < TICKS; k++) {
		size_t s = k ? a->tick_end[k - 1] : 0;
		if(a->tick_end[k] != b->tick_end[k]
		   || memcmp(a->buf + s, b->buf + s, a->tick_end[k] - s))
			return k;
	}
	return -1;
}

static void scene(const char* name, unsigned items, unsigned boats,
				  bool expect_armed, bool check_boat_effect, enum spawn_mode mode) {
	printf("== scene %s: %u entities + %u boats\n", name, items, boats);
	s_mode = mode;
	static struct trace old_t, new_t, far_t;
	populate(items, boats, true);
	run(&old_t, true);
	run(&new_t, false);
	char what[160];
	snprintf(what, sizeof what, "%s: first tick differing old vs new (-1 = none)", name);
	eq(what, (uint64_t)(int64_t)first_diff_tick(&old_t, &new_t), (uint64_t)(int64_t)-1);
	snprintf(what, sizeof what, "%s: trace bytes old == new", name);
	eq(what, new_t.len, old_t.len);
	snprintf(what, sizeof what, "%s: final particle count old == new", name);
	eq(what, new_t.final_count, old_t.final_count);
	snprintf(what, sizeof what, "%s: cosmetic RNG stream identical", name);
	eq(what, (uint64_t)!memcmp(&old_t.rng, &new_t.rng, sizeof old_t.rng), 1);
	if(mode == SPAWN_NONE || mode == SPAWN_NONCOLLIDING) {
		snprintf(what, sizeof what, "%s: particles alive (none / some)", name);
		eq(what, (uint64_t)(old_t.final_count > 0), mode == SPAWN_NONCOLLIDING);
		snprintf(what, sizeof what, "%s: OLD full-walk queries", name);
		eq(what, old_t.st.walk_queries, 0);
		snprintf(what, sizeof what, "%s: NEW armed once per tick", name);
		eq(what, new_t.st.armed, TICKS);
		snprintf(what, sizeof what, "%s: NEW lazy list walks (none)", name);
		eq(what, new_t.st.builds, 0);
		snprintf(what, sizeof what, "%s: NEW queries (none)", name);
		eq(what, (uint64_t)new_t.st.snap_queries + new_t.st.walk_queries, 0);
		goto done;
	}
	snprintf(what, sizeof what, "%s: scene keeps particles alive (>40)", name);
	eq(what, (uint64_t)(old_t.final_count > 40), 1);
	/* Reachability: which path answered. */
	snprintf(what, sizeof what, "%s: OLD run armed snapshots", name);
	eq(what, old_t.st.armed, 0);
	snprintf(what, sizeof what, "%s: OLD run snapshot queries", name);
	eq(what, old_t.st.snap_queries, 0);
	snprintf(what, sizeof what, "%s: OLD run full-walk queries > 1000", name);
	eq(what, (uint64_t)(old_t.st.walk_queries > 1000), 1);
	printf("     OLD full-walk queries %u (each walks %u entities)\n",
		   old_t.st.walk_queries, items + boats);
	if(expect_armed) {
		snprintf(what, sizeof what, "%s: NEW run armed once per tick", name);
		eq(what, new_t.st.armed, TICKS);
		snprintf(what, sizeof what, "%s: NEW one lazy list walk per tick", name);
		eq(what, new_t.st.builds, TICKS);
		snprintf(what, sizeof what, "%s: NEW overflows", name);
		eq(what, new_t.st.overflows, 0);
		snprintf(what, sizeof what, "%s: NEW snapshot queries == OLD walk queries", name);
		eq(what, new_t.st.snap_queries, old_t.st.walk_queries);
		snprintf(what, sizeof what, "%s: NEW run full-walk queries", name);
		eq(what, new_t.st.walk_queries, 0);
	} else {
		snprintf(what, sizeof what, "%s: NEW run overflowed once per tick", name);
		eq(what, new_t.st.overflows, TICKS);
		snprintf(what, sizeof what, "%s: NEW completed list walks", name);
		eq(what, new_t.st.builds, 0);
		snprintf(what, sizeof what, "%s: NEW falls back to the full walk, same queries", name);
		eq(what, new_t.st.walk_queries, old_t.st.walk_queries);
	}
	if(check_boat_effect) {
		populate(items, boats, false);
		run(&far_t, false);
		int d = first_diff_tick(&old_t, &far_t);
		printf("     boats moved away: first differing tick %d\n", d);
		snprintf(what, sizeof what, "%s: the near boats change the outcome (in range)", name);
		eq(what, (uint64_t)(d >= 0), 1);
	}
done:
	free(old_t.buf);
	free(new_t.buf);
	free(far_t.buf);
	memset(&far_t, 0, sizeof far_t);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	atlas();
	particle_init();
	scene("A boats near+far+dead", ITEMS, 6, true, true, SPAWN_ALL);
	scene("B overflow", 40, MAX_BOATS, false, true, SPAWN_ALL);
	scene("C no boats", ITEMS, 0, true, false, SPAWN_ALL);
	/* D: 64 live boats + boat 5 dead = ENTITY_PARTICLE_BOATS_MAX + 1 boats. */
	scene("D exactly 64 live boats", 40, ENTITY_PARTICLE_BOATS_MAX + 1, true,
		  false, SPAWN_ALL);
	scene("E no particles", ITEMS, 6, true, false, SPAWN_NONE);
	scene("F only flame/portal", ITEMS, 6, true, false, SPAWN_NONCOLLIDING);
	printf("%s test_particle_boat_lookup: %u checks, %u failures\n",
		   s_failures ? "FAIL" : "PASS", s_checks, s_failures);
	return s_failures ? 1 : 0;
}
