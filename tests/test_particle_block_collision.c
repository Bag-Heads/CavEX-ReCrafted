/*
	test_particle_block_collision -- PFX-BLOCK (T1 equivalence).

	entity_clip_axis used to walk the block cells of its swept box for EACH
	of a particle's three axis moves (count + fill getBoundingBox per solid
	cell). particle.c now brackets each particle move with
	entity_particle_blocks_begin/end: the block boxes of the union swept box
	are gathered once per move, and each axis clip whose cell range lies
	inside visits only the gathered boxes of its own range (same boxes, same
	order, same per-box rules). This test runs the OLD path (the test-only
	force-walk switch: nothing armed, every axis walks its cells) and the NEW
	path and compares byte for byte.

	Part 1, particles: the same scripted emitters from the same RNG state over
	varied terrain (stairs, slabs, fences, water, cobwebs, ladders, snow
	layers, trapdoors, cactus, soul sand, farmland, beds, cakes, glass,
	leaves, and unloaded columns at the chunk edges, which read as stone),
	mob_death bursts, explosion smoke, splashes, bubbles in water, lava,
	dust, fragments, water entry, smoke. After EVERY tick every field of every
	live particle, the count and the cosmetic RNG stream must be identical.

	Part 2, the shared entity_try_move (players, mobs, items, boats and the
	particle box): random positions over the same terrain and random moves
	from tiny to huge (past the cell and box caps), the OLD call sequence (no
	bracket, as every non-particle caller makes it) vs the NEW one (bracketed):
	pos, vel and both collision flags byte-identical for every sample. Plus:
	an unbracketed mover while another mover is armed reads nothing cached,
	and a server mover is never armed.

	Reachability: the counters show the old run armed nothing and the new run
	answered axis clips from the gathered boxes (cached_axes), with the
	not-armed / overflow / uncovered fallbacks exercised in part 2.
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

#define TICKS 400
#define FLOOR 60 /* first air layer; stone at FLOOR - 1 */
#define SIZE 32	 /* x, z in [0, SIZE): chunks 0 and 1; -1 and SIZE unloaded */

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

static uint32_t s_lcg = 12345u;
static uint32_t lcg(void) {
	s_lcg = s_lcg * 1664525u + 1013904223u;
	return s_lcg >> 8;
}
static float frand(float lo, float hi) {
	return lo + (hi - lo) * (float)(lcg() & 0xFFFF) / 65535.0F;
}

static void put_block(int x, int y, int z, uint8_t type, uint8_t meta) {
	world_set_block(&gstate.world, x, y, z,
					(struct block_data) {.type = type, .metadata = meta},
					false);
}

/* Air from FLOOR-11 to FLOOR+19 (creates the chunks), a stone floor, then
 * per column a feature from a fixed pseudo-random pick; a water pool at
 * x,z in [20, 26). */
static void terrain(void) {
	for(int x = 0; x < SIZE; x++)
		for(int z = 0; z < SIZE; z++) {
			for(int y = FLOOR - 11; y < FLOOR + 20; y++)
				put_block(x, y, z, BLOCK_AIR, 0);
			put_block(x, FLOOR - 1, z, BLOCK_STONE, 0);
		}
	s_lcg = 777u;
	for(int x = 0; x < SIZE; x++)
		for(int z = 0; z < SIZE; z++) {
			if(x >= 20 && x < 26 && z >= 20 && z < 26) {
				put_block(x, FLOOR, z, BLOCK_WATER_STILL, 0);
				put_block(x, FLOOR + 1, z, BLOCK_WATER_STILL, 0);
				continue;
			}
			uint32_t r = lcg();
			uint8_t m = (uint8_t)((r >> 5) & 7);
			switch(r % 20) {
				case 0: put_block(x, FLOOR, z, BLOCK_WOODEN_STAIRS, m & 3); break;
				case 1: put_block(x, FLOOR, z, BLOCK_STONE_STAIRS, m & 3);
					put_block(x, FLOOR + 1, z, BLOCK_STONE_STAIRS, (m + 1) & 3);
					break;
				case 2: put_block(x, FLOOR, z, BLOCK_SLAB, m & 3); break;
				case 3: put_block(x, FLOOR, z, BLOCK_FENCE, 0);
					if(m & 1) put_block(x, FLOOR + 1, z, BLOCK_FENCE, 0);
					break;
				case 4: put_block(x, FLOOR, z, BLOCK_COBWEB, 0);
					put_block(x, FLOOR + 1, z, BLOCK_COBWEB, 0);
					break;
				case 5: put_block(x, FLOOR, z, BLOCK_LADDER, (uint8_t)(2 + (m & 3)));
					put_block(x, FLOOR + 1, z, BLOCK_LADDER, (uint8_t)(2 + (m & 3)));
					break;
				case 6: put_block(x, FLOOR, z, BLOCK_SNOW, m); break;
				case 7: put_block(x, FLOOR, z, BLOCK_TRAP_DOOR, m); break;
				case 8: put_block(x, FLOOR, z, BLOCK_CACTUS, 0); break;
				case 9: put_block(x, FLOOR, z, BLOCK_SOULSAND, 0); break;
				case 10: put_block(x, FLOOR, z, BLOCK_FARMLAND, 0); break;
				case 11: put_block(x, FLOOR, z, BLOCK_BED, m); break;
				case 12: put_block(x, FLOOR, z, BLOCK_CAKE, m % 6); break;
				case 13: put_block(x, FLOOR, z, BLOCK_GLASS, 0);
					put_block(x, FLOOR + 1, z, BLOCK_STONE, 0);
					put_block(x, FLOOR + 3, z, BLOCK_LEAVES, 0);
					break;
				case 14: put_block(x, FLOOR + 2, z, BLOCK_SLAB, m & 3); break;
				case 15: put_block(x, FLOOR, z, BLOCK_WATER_STILL, 0); break;
				default: break; /* air */
			}
		}
}

/* Emitter spots: over every feature kind, in the pool, and hugging the
 * unloaded edges x = -1 / z = -1 / x = SIZE (stone walls). */
static const float SPOTS[][3] = {
	{4.5F, FLOOR + 1.2F, 4.5F},	  {9.3F, FLOOR + 0.6F, 13.7F},
	{15.9F, FLOOR + 2.1F, 7.2F},  {22.5F, FLOOR + 1.5F, 22.5F},
	{24.1F, FLOOR + 0.4F, 21.3F}, {0.3F, FLOOR + 1.0F, 6.6F},
	{11.4F, FLOOR + 1.3F, 0.2F},  {31.7F, FLOOR + 0.9F, 17.5F},
	{17.0F, FLOOR + 3.5F, 17.0F}, {28.2F, FLOOR + 0.2F, 3.9F},
};
#define NSPOTS (sizeof SPOTS / sizeof SPOTS[0])
static unsigned s_spot_base;

static void spawn(int tick) {
	watchdog_phase_main(WDM_CLIENT_TICK);
	for(unsigned s = 0; s < 3; s++) {
		const float* q = SPOTS[(s_spot_base + (unsigned)tick + s * 3) % NSPOTS];
		vec3 at = {q[0], q[1], q[2]};
		vec3 v = {0.03F * (float)((tick % 5) - 2), 0.05F, -0.02F};
		if(tick % 2 == 0) particle_generate_beta_smoke(at, (vec3) {0}, 1.0F);
		if(tick % 3 == 0) particle_generate_beta_splash(at, v);
		if(tick % 4 == 0) particle_generate_beta_dust(at);
		if(tick % 5 == 0) particle_generate_beta_lava(at);
		if(tick % 7 == 0) particle_generate_beta_fragment(at, 14);
		if(tick % 9 == 0) particle_generate_explosion_smoke(at, 1.0F);
		if(tick % 10 == s) { /* mob_death bursts, several mobs */
			particle_generate_beta_death(at, 0.6F, 1.8F);
			particle_generate_beta_death(at, 1.4F, 0.9F);
			particle_generate_beta_death(at, 0.3F, 0.7F);
		}
	}
	/* In the pool: bubbles and a water entry. */
	vec3 pool = {21.0F + 0.37F * (float)(tick % 11), FLOOR + 0.8F,
				 20.5F + 0.41F * (float)(tick % 13)};
	particle_generate_beta_bubble(pool, (vec3) {0.01F, 0.0F, -0.01F});
	if(tick % 25 == 0)
		particle_generate_beta_water_entry(pool, FLOOR + 1.2F, 0.6F,
										   (vec3) {0.1F, -0.4F, 0.05F});
}

struct trace {
	unsigned char* buf;
	size_t len, cap;
	size_t tick_end[TICKS];
	size_t final_count;
	struct random_gen rng;
	struct entity_particle_blocks_test_stats st;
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
	entity_particle_blocks_test_force_walk(old_path);
	struct entity_particle_blocks_test_stats junk;
	entity_particle_blocks_test_take(&junk);
	particle_clear_all();
	particle_set_camera((vec3) {16.0F, FLOOR + 2.0F, 16.0F});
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
	entity_particle_blocks_test_take(&t->st);
	entity_particle_blocks_test_force_walk(false);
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

static void particle_scene(const char* name, unsigned spot_base) {
	printf("== particles %s\n", name);
	s_spot_base = spot_base;
	static struct trace old_t, new_t;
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
	snprintf(what, sizeof what, "%s: scene keeps particles alive (>40)", name);
	eq(what, (uint64_t)(old_t.final_count > 40), 1);
	snprintf(what, sizeof what, "%s: OLD run armed / cached axes", name);
	eq(what, (uint64_t)old_t.st.armed + old_t.st.cached_axes, 0);
	snprintf(what, sizeof what, "%s: NEW run armed moves > 10000", name);
	eq(what, (uint64_t)(new_t.st.armed > 10000), 1);
	snprintf(what, sizeof what, "%s: NEW axis clips answered from the gather > 20000", name);
	eq(what, (uint64_t)(new_t.st.cached_axes > 20000), 1);
	snprintf(what, sizeof what, "%s: NEW boxes gathered > 0", name);
	eq(what, (uint64_t)(new_t.st.boxes > 0), 1);
	printf("     NEW armed %u not_armed %u gathers %u boxes %u cached_axes %u "
		   "uncovered %u overflow %u walk_axes %u\n",
		   new_t.st.armed, new_t.st.not_armed, new_t.st.gathers, new_t.st.boxes,
		   new_t.st.cached_axes, new_t.st.uncovered_axes, new_t.st.overflows,
		   new_t.st.walk_axes);
	free(old_t.buf);
	free(new_t.buf);
}

/* ---- part 2: the shared entity_try_move ---- */

struct kind {
	const char* name;
	enum entity_type type;
	struct AABB box; /* local, as the callers build it */
};

static const struct kind KINDS[] = {
	{"particle", ENTITY_LOCAL_PLAYER, {-0.1F, -0.1F, -0.1F, 0.1F, 0.1F, 0.1F}},
	{"player", ENTITY_LOCAL_PLAYER, {-0.3F, -1.62F, -0.3F, 0.3F, 0.18F, 0.3F}},
	{"mob (spider box)", ENTITY_MONSTER, {-0.7F, 0.0F, -0.7F, 0.7F, 0.9F, 0.7F}},
	{"mob (zombie box)", ENTITY_MONSTER, {-0.3F, 0.0F, -0.3F, 0.3F, 1.8F, 0.3F}},
	{"item", ENTITY_ITEM, {-0.125F, 0.0F, -0.125F, 0.125F, 0.25F, 0.125F}},
	{"boat", ENTITY_BOAT, {-0.75F, 0.0F, -0.75F, 0.75F, 0.6F, 0.75F}},
};
#define NKINDS (sizeof KINDS / sizeof KINDS[0])
#define SAMPLES 30000

struct outcome {
	vec3 pos, vel;
	bool horizontal, ground;
};

static void move3(struct entity* e, const struct AABB* box, struct outcome* o,
				  bool bracket) {
	struct AABB b = *box;
	if(bracket)
		entity_particle_blocks_begin(e, o->pos, o->vel, &b);
	for(int k = 0; k < 3; k++)
		entity_try_move(e, o->pos, o->vel, &b, (size_t[]) {1, 0, 2}[k],
						&o->horizontal, &o->ground);
	if(bracket)
		entity_particle_blocks_end();
}

static bool same(const struct outcome* a, const struct outcome* b) {
	return !memcmp(a->pos, b->pos, sizeof a->pos)
		&& !memcmp(a->vel, b->vel, sizeof a->vel)
		&& a->horizontal == b->horizontal && a->ground == b->ground;
}

static void shared_moves(void) {
	printf("== shared entity_try_move: %d samples per kind\n", SAMPLES);
	static struct entity e;
	struct entity_particle_blocks_test_stats st, total;
	memset(&total, 0, sizeof total);
	entity_particle_blocks_test_take(&st);
	s_lcg = 4242u;
	for(unsigned k = 0; k < NKINDS; k++) {
		memset(&e, 0, sizeof e);
		e.type = KINDS[k].type;
		e.on_server = false;
		e.delay_destroy = -1;
		entity_bind_world(&e, &gstate.world);
		unsigned diffs = 0, clipped = 0;
		for(int i = 0; i < SAMPLES; i++) {
			struct outcome in;
			memset(&in, 0, sizeof in);
			in.pos[0] = frand(-1.5F, SIZE + 1.5F);
			in.pos[1] = frand(FLOOR - 0.5F, FLOOR + 4.0F)
				- (KINDS[k].box.y1 < -1.0F ? KINDS[k].box.y1 : 0.0F);
			in.pos[2] = frand(-1.5F, SIZE + 1.5F);
			/* Scales: tiny, particle-like, walking, fast, past the caps. */
			static const float SCALE[] = {0.01F, 0.1F, 0.4F, 1.5F, 6.0F};
			float s = SCALE[lcg() % 5];
			for(int a = 0; a < 3; a++)
				in.vel[a] = (lcg() % 7 == 0) ? 0.0F : frand(-s, s);
			if(i % 97 == 0) /* exactly on a block face */
				in.pos[1] = (float)FLOOR - KINDS[k].box.y1;
			in.horizontal = (i & 1) != 0;
			in.ground = (i & 2) != 0;
			struct outcome o_old = in, o_new = in;
			move3(&e, &KINDS[k].box, &o_old, false);
			move3(&e, &KINDS[k].box, &o_new, true);
			if(!same(&o_old, &o_new)) {
				if(diffs < 5)
					printf("DIFF %s sample %d pos (%.9g %.9g %.9g) vel (%.9g "
						   "%.9g %.9g)\n",
						   KINDS[k].name, i, (double)in.pos[0], (double)in.pos[1],
						   (double)in.pos[2], (double)in.vel[0], (double)in.vel[1],
						   (double)in.vel[2]);
				diffs++;
			}
			for(int a = 0; a < 3; a++)
				if(o_old.pos[a] != in.pos[a] + in.vel[a])
					clipped++;
		}
		entity_particle_blocks_test_take(&st);
		char what[160];
		snprintf(what, sizeof what, "%s: samples differing old vs new", KINDS[k].name);
		eq(what, diffs, 0);
		snprintf(what, sizeof what, "%s: the terrain clips (> %d axis clips)",
				 KINDS[k].name, SAMPLES / 10);
		eq(what, (uint64_t)(clipped > SAMPLES / 10), 1);
		printf("     %s: armed %u not_armed %u gathers %u boxes %u cached_axes %u "
			   "uncovered %u overflow %u walk_axes %u\n",
			   KINDS[k].name, st.armed, st.not_armed, st.gathers, st.boxes,
			   st.cached_axes, st.uncovered_axes, st.overflows, st.walk_axes);
		total.armed += st.armed;
		total.not_armed += st.not_armed;
		total.cached_axes += st.cached_axes;
		total.overflows += st.overflows;
		total.walk_axes += st.walk_axes;
		total.uncovered_axes += st.uncovered_axes;
	}
	/* The fallbacks are reached (and stay identical, above). */
	eq("shared: cached axis clips > 0", (uint64_t)(total.cached_axes > 0), 1);
	eq("shared: not armed (past the cell cap) > 0", (uint64_t)(total.not_armed > 0), 1);
	eq("shared: gather overflow (past the box cap) > 0", (uint64_t)(total.overflows > 0), 1);
	eq("shared: overflowed axes took the walk > 0", (uint64_t)(total.walk_axes > 0), 1);
	printf("     uncovered axes (float edge, old walk) total %u\n",
		   total.uncovered_axes);

	/* Gate: a different mover while one is armed reads nothing cached. */
	static struct entity p, q;
	memset(&p, 0, sizeof p);
	memset(&q, 0, sizeof q);
	p.type = q.type = ENTITY_LOCAL_PLAYER;
	entity_bind_world(&p, &gstate.world);
	entity_bind_world(&q, &gstate.world);
	unsigned gate_diffs = 0;
	entity_particle_blocks_test_take(&st);
	for(int i = 0; i < 2000; i++) {
		struct outcome in;
		memset(&in, 0, sizeof in);
		in.pos[0] = frand(0.0F, SIZE);
		in.pos[1] = frand(FLOOR + 1.7F, FLOOR + 4.0F);
		in.pos[2] = frand(0.0F, SIZE);
		for(int a = 0; a < 3; a++)
			in.vel[a] = frand(-0.5F, 0.5F);
		struct outcome o_old = in, o_q = in;
		move3(&q, &KINDS[1].box, &o_old, false);
		vec3 ppos = {in.pos[0] + 3.0F, in.pos[1], in.pos[2] - 2.0F};
		entity_particle_blocks_begin(&p, ppos, in.vel, &KINDS[0].box);
		move3(&q, &KINDS[1].box, &o_q, false);
		entity_particle_blocks_end();
		if(!same(&o_old, &o_q))
			gate_diffs++;
	}
	entity_particle_blocks_test_take(&st);
	eq("gate: other mover while armed, samples differing", gate_diffs, 0);
	eq("gate: other mover read the cache (cached axes)", st.cached_axes, 0);
	eq("gate: other mover gathered", st.gathers, 0);

	/* A server mover is never armed. */
	static struct entity srv;
	memset(&srv, 0, sizeof srv);
	srv.on_server = true;
	entity_particle_blocks_begin(&srv, (vec3) {1.0F, 61.0F, 1.0F},
								 (vec3) {0.1F, -0.1F, 0.1F}, &KINDS[0].box);
	entity_particle_blocks_end();
	entity_particle_blocks_test_take(&st);
	eq("server mover armed", st.armed, 0);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	atlas();
	particle_init();
	terrain();
	particle_scene("spots 0", 0);
	particle_scene("spots 5", 5);
	shared_moves();
	printf("%s test_particle_block_collision: %u checks, %u failures\n",
		   s_failures ? "FAIL" : "PASS", s_checks, s_failures);
	return s_failures ? 1 : 0;
}
