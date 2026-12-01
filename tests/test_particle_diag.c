/*
	test_particle_diag -- C82 PERF-PARTICLE-DIAG (telemetry only).

	A scripted client scene: M client entities (B live boats far away, so no
	box ever intersects, plus plain items) in the primary payload's entity
	list, and N particles of known types/emitters spawned through the real
	generators near the camera. One particle_update with the diagnostic on:
	  1. scan calls == the nonzero-axis moves of the collision-path particles
	     (entity_try_move skips a zero axis before the scan), entity visits ==
	     one lazy list walk (M, PERF-PARTICLE-FIX r2) + calls x B (the boat
	     snapshot), live boats met == calls x B, longest list == M; an update
	     with no colliding particle walks and counts nothing;
	  2. particle-ticks by type and admitted spawns by emitter are exact,
	     nested generators count under the OUTERMOST emitter, the RPC drain
	     phase splits bubble/smoke emitters, a culled spawn is counted;
	  3. the collision-path particle-ticks by emitter sum to the collision
	     updates; the scan hook is cleared after particle_update (a local
	     player move afterwards is not counted);
	  4. T1: the same scene with the diagnostic OFF and ON (same RNG state)
	     leaves every particle field identical after 6 updates, and the off
	     run counts nothing.
	  5. (round 2) calibration: with a fake clock that advances exactly
	     CLOCK_STEP ns per read, the empty pairs count PFX_CAL_PAIRS per
	     particle_update at one step each, every scan interval is one step
	     and every collision interval is one step plus two per nested scan,
	     so the report's subtraction (tools/pfx_report.py) leaves exactly 0
	     instrumentation in the calibrated values;
	  6. (round 2) T1 long: 240 ticks of per-tick spawns with a live boat
	     IN RANGE under the falling particles (proven in range: removing the
	     boat changes the result), diagnostic OFF vs ON: the per-tick state
	     hash, the final particle fields and the cosmetic RNG are identical.
	Built only with CW_PARTICLE_DIAG=1 (CMake test pools).
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "block/blocks.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "item/items.h"
#include "particle.h"
#include "particle_diag.h"
#include "platform/watchdog.h"
#include "world.h"

#if !CW_PARTICLE_DIAG
#error "test_particle_diag needs CW_PARTICLE_DIAG=1 (CMake test pools define it)"
#endif

/* The injected diagnostic clock: a fake that advances CLOCK_STEP ns per read
 * (deterministic calibration) and counts its reads. */
#define CLOCK_STEP 1000u
static uint64_t s_fake_ns, s_clock_reads;
static uint64_t fake_clock(void) {
	s_clock_reads++;
	return s_fake_ns += CLOCK_STEP;
}

#define M_ITEMS 4
#define B_BOATS 3
static struct entity s_ents[M_ITEMS + B_BOATS];
static unsigned s_failures, s_checks;

static void eq(const char* what, uint32_t got, uint32_t want) {
	s_checks++;
	if(got != want) {
		s_failures++;
		printf("FAIL %s: got %u want %u\n", what, got, want);
	} else
		printf("ok   %s = %u\n", what, got);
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

static void entities(void) {
	for(unsigned i = 0; i < M_ITEMS + B_BOATS; i++) {
		struct entity* e = &s_ents[i];
		memset(e, 0, sizeof *e);
		if(i < B_BOATS) {
			entity_boat(500 + i, e, false, &gstate.world);
			e->pos[0] = 1000.0F + 10.0F * (float)i; /* never near a particle */
			e->pos[1] = 64.0F;
			e->pos[2] = -1000.0F;
		} else {
			e->type = ENTITY_ITEM;
			e->delay_destroy = -1;
		}
		dict_entity_set_at(gstate.entities, 500 + i, e);
	}
}

static const vec3 EYE = {6.5F, 110.0F, 8.5F};

/* The scripted spawns. Returns the expected admitted spawns per emitter. */
static void scene(uint32_t es[PDE_COUNT]) {
	memset(es, 0, sizeof(uint32_t) * PDE_COUNT);
	particle_clear_all();
	particle_set_camera((float*)EYE);
	size_t n0;
#define SPAWN(emitter, call)                                                    \
	do {                                                                        \
		n0 = particle_test_count();                                             \
		call;                                                                   \
		es[emitter] += (uint32_t)(particle_test_count() - n0);                 \
	} while(0)
	vec3 at = {EYE[0], EYE[1], EYE[2]};
	vec3 v = {0.05F, 0.0F, -0.03F};
	watchdog_phase_main(WDM_CLIENT_TICK);
	for(int i = 0; i < 3; i++)
		SPAWN(PDE_BUBBLE_TICK, particle_generate_beta_bubble(at, v));
	SPAWN(PDE_SMOKE_TICK, particle_generate_beta_smoke(at, (vec3) {0}, 1.0F));
	SPAWN(PDE_SMOKE_TICK, particle_generate_beta_smoke(at, (vec3) {0}, 2.5F));
	SPAWN(PDE_LAVA_POP, particle_generate_beta_lava(at));
	SPAWN(PDE_MOB_DEATH, particle_generate_beta_death(at, 0.3F, 0.9F));
	SPAWN(PDE_WATER_ENTRY, particle_generate_beta_water_entry(at, EYE[1], 0.3F, v));
	SPAWN(PDE_TORCH, particle_generate_torch(at));
	SPAWN(PDE_PORTAL, particle_generate_portal(at, v));
	SPAWN(PDE_FURNACE_SPAWNER, particle_generate_spawner(at));
	SPAWN(PDE_DUST, particle_generate_beta_dust(at));
	SPAWN(PDE_SNOWBALL, particle_generate_beta_fragment(at, 14));
	SPAWN(PDE_EXPLOSION, particle_generate_explosion_smoke(at, 1.0F));
	SPAWN(PDE_NOTE, particle_add(at, v, 43, 0.16F, 6.0F, false, 255, 255, 255,
								 false, TEXTURE_ATLAS_PARTICLES));
	SPAWN(PDE_RAIN, particle_add(at, v, 32, 0.01F, 8.0F, true, 255, 255, 255,
								 false, TEXTURE_ATLAS_PARTICLES));
	watchdog_phase_main(WDM_CLIN_UPDATE);
	for(int i = 0; i < 2; i++)
		SPAWN(PDE_BUBBLE_RPC, particle_generate_beta_bubble(at, v));
	SPAWN(PDE_SPLASH_RPC, particle_generate_beta_splash(at, v));
	SPAWN(PDE_EXTERNAL, particle_add(at, v, 12, 0.15F, 20.0F, false, 180, 180,
									 180, false, TEXTURE_ATLAS_PARTICLES));
	/* culled: 40 blocks away (no guest view) */
	vec3 far = {EYE[0] + 40.0F, EYE[1], EYE[2]};
	particle_generate_beta_bubble(far, v);
	watchdog_phase_main(WDM_CLIENT_TICK);
#undef SPAWN
}

/* What particle_update_one_impl does to the velocity right before the moves. */
static unsigned expect_scan_calls(const struct particle* p) {
	if(!(p->spawner_fx || p->extra_fx) || p->spawner_fx == 2 || p->portal)
		return 0;
	float vy = p->vel[1];
	if(p->extra_fx == 5) vy += .002F;
	else if(p->extra_fx == 1) vy -= .03F;
	else if(p->extra_fx == 2 || p->extra_fx == 4) vy -= .04F;
	else if(!p->dust) vy += .004F;
	return (vy != 0.0F) + (p->vel[0] != 0.0F) + (p->vel[2] != 0.0F);
}

static unsigned classify(const struct particle* p) {
	if(p->portal) return PDT_PORTAL;
	if(p->atlas == TEXTURE_ATLAS_TERRAIN) return PDT_TERRAIN;
	if(p->spawner_fx == 2) return PDT_SPAWNER_FLAME;
	if(p->spawner_fx == 1) return p->dust ? PDT_REDDUST : PDT_BETA_SMOKE;
	if(p->extra_fx) return (unsigned[]) {0, PDT_LAVA, PDT_SPLASH, PDT_EXPLODE,
		PDT_ITEM_CRACK, PDT_BUBBLE}[p->extra_fx];
	if(p->bubble) return PDT_DROWN_BUBBLE;
	switch(p->tex) {
		case 41: return PDT_FLAME;
		case 42: return PDT_EMBER;
		case 44: return PDT_HEART;
		case 43: return PDT_NOTE;
		case 20: return PDT_WOLF_SPLASH;
		default: break;
	}
	if(p->tex >= 30 && p->tex <= 34) return PDT_RAIN_DROP;
	if(p->tex >= 10 && p->tex <= 17) return PDT_SMOKE_PLAIN;
	return PDT_OTHER;
}

static void test_counters(void) {
	struct random_gen saved = gstate.rand_src;
	particle_diag_enable(true, fake_clock);
	uint32_t es[PDE_COUNT];
	scene(es);
	size_t n = particle_test_count();
	assert(n > 40 && n < 4000);
	uint32_t calls = 0, coll = 0, t[PDT_COUNT] = {0}, lava_emit = 0;
	for(size_t i = 0; i < n; i++) {
		struct particle p;
		assert(particle_test_get(i, &p));
		calls += expect_scan_calls(&p);
		coll += (p.spawner_fx == 1 || p.extra_fx) && p.spawner_fx != 2 && !p.portal;
		t[classify(&p)]++;
		lava_emit += p.extra_fx == 1;
	}
	s_clock_reads = 0;
	particle_update();
	struct particle_diag_window w;
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	/* A lava particle may emit one trail smoke that is updated in the same
	 * tick (EffectRenderer.updateEffects); it takes the collision path too. */
	uint32_t trail = w.es[PDE_LAVA_TRAIL];
	assert(trail <= lava_emit);
	eq("collision-path particle updates", w.s[PDS_COLL_UPDATES] - trail, coll);
	uint32_t trail_calls = w.s[PDS_SCAN_CALLS] - calls;
	eq("scan calls == nonzero-axis moves of collision-path particles (+3 per trail smoke)",
	   trail_calls, 3u * trail);
	/* PERF-PARTICLE-FIX r2: the update walks the whole list (M) exactly once,
	 * lazily inside its first scan call, then each scan visits the boat
	 * snapshot (B). */
	eq("entity visits == one list walk (M) + scan calls x B", w.s[PDS_SCAN_VISITS],
	   (M_ITEMS + B_BOATS) + w.s[PDS_SCAN_CALLS] * B_BOATS);
	eq("live boats met == scan calls x B", w.s[PDS_SCAN_BOATS],
	   w.s[PDS_SCAN_CALLS] * B_BOATS);
	eq("longest list == M (the counted list walk)", w.s[PDS_SCAN_MAX_LIST],
	   M_ITEMS + B_BOATS);
	eq("particle-ticks == live particles (+ trail)", w.s[PDS_PARTICLE_TICKS],
	   (uint32_t)n + trail);
	for(unsigned k = 0; k < PDT_COUNT; k++) {
		char what[64];
		snprintf(what, sizeof what, "particle-ticks type %u", k);
		eq(what, w.t[k], t[k] + (k == PDT_BETA_SMOKE ? trail : 0u));
	}
	for(unsigned k = 0; k < PDE_COUNT; k++) {
		if(k == PDE_LAVA_TRAIL)
			continue;
		char what[64];
		snprintf(what, sizeof what, "admitted spawns emitter %u", k);
		eq(what, w.es[k], es[k]);
	}
	uint32_t ec = 0;
	for(unsigned k = 0; k < PDE_COUNT; k++)
		ec += w.ec[k];
	eq("collision ticks by emitter sum to collision updates", ec,
	   w.s[PDS_COLL_UPDATES]);
	eq("water entry: its bubbles and splashes collide under WATER_ENTRY",
	   w.ec[PDE_WATER_ENTRY], es[PDE_WATER_ENTRY]);
	eq("torch flames never reach the collision path", w.ec[PDE_TORCH], 0);
	eq("one spawn culled by the 16-block admission", w.s[PDS_SPAWN_CULLED], 1);
	s_checks++;
	if(!(w.s[PDS_SCAN_US] <= w.s[PDS_COLL_US])) {
		s_failures++;
		puts("FAIL scan us is part of collision us");
	}
	/* Round 2 calibration, exact with the fake clock (1 step = 1 us). */
	eq("calibration pairs == PFX_CAL_PAIRS per particle_update",
	   w.s[PDS_CAL_PAIRS], PFX_CAL_PAIRS);
	eq("calibration ns == one clock step per empty pair", w.s[PDS_CAL_NS],
	   PFX_CAL_PAIRS * CLOCK_STEP);
	eq("scan us == one clock step per scan (calibrated scan us == 0)",
	   w.s[PDS_SCAN_US], w.s[PDS_SCAN_CALLS] * CLOCK_STEP / 1000u);
	eq("collision us == one step per update + two per nested scan "
	   "(calibrated block us == 0)", w.s[PDS_COLL_US],
	   (w.s[PDS_COLL_UPDATES] + 2u * w.s[PDS_SCAN_CALLS]) * CLOCK_STEP / 1000u);
	eq("clock reads in particle_update == 2 x (pairs + collision updates + scans)",
	   (uint32_t)s_clock_reads,
	   2u * (w.s[PDS_CAL_PAIRS] + w.s[PDS_COLL_UPDATES] + w.s[PDS_SCAN_CALLS]));
	/* The hook is off outside particle_update: a local player move. */
	struct entity body;
	memset(&body, 0, sizeof body);
	entity_local_player(91, &body, &gstate.world);
	body.pos[0] = EYE[0];
	body.pos[1] = EYE[1];
	body.pos[2] = EYE[2];
	struct AABB box = {-0.3F, -1.62F, -0.3F, 0.3F, 0.18F, 0.3F};
	bool hz = false, gr = false;
	vec3 vel = {0.1F, -0.1F, 0.1F};
	uint64_t reads_before = s_clock_reads;
	entity_try_move(&body, body.pos, vel, &box, 1, &hz, &gr);
	eq("a local player move after particle_update reads no clock",
	   (uint32_t)(s_clock_reads - reads_before), 0);
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	eq("a local player move after particle_update is not counted",
	   w.s[PDS_SCAN_CALLS], 0);
	/* PERF-PARTICLE-FIX r2 (lazy walk): an update with no live particle walks
	 * no list at all, so nothing is counted and no clock is read in a scan;
	 * one with only non-colliding particles (torch flame, portal) likewise.
	 * One colliding spawn: the walk is counted once, inside a scan call. */
	particle_clear_all();
	particle_update();
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	eq("no particles: scan calls (no list walk)", w.s[PDS_SCAN_CALLS], 0);
	eq("no particles: entity visits (no list walk)", w.s[PDS_SCAN_VISITS], 0);
	vec3 at0 = {EYE[0], EYE[1], EYE[2]};
	particle_generate_torch(at0);
	particle_generate_portal(at0, (vec3) {0.05F, 0.0F, -0.03F});
	assert(particle_test_count() > 0);
	particle_update();
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	eq("only flame/portal particles: entity visits (no list walk)",
	   w.s[PDS_SCAN_VISITS], 0);
	particle_clear_all();
	particle_generate_beta_bubble(at0, (vec3) {0.05F, 0.0F, -0.03F});
	particle_update();
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	eq("bubbles: scan calls > 0", (uint32_t)(w.s[PDS_SCAN_CALLS] > 0), 1);
	eq("bubbles: visits == one counted list walk (M) + calls x B",
	   w.s[PDS_SCAN_VISITS], (M_ITEMS + B_BOATS) + w.s[PDS_SCAN_CALLS] * B_BOATS);
	eq("bubbles: scan us == one clock step per scan (walk inside a scan interval)",
	   w.s[PDS_SCAN_US], w.s[PDS_SCAN_CALLS] * CLOCK_STEP / 1000u);
	particle_clear_all();
	particle_diag_enable(false, NULL);
	gstate.rand_src = saved;
}

static bool same(const struct particle* a, const struct particle* b) {
	return !memcmp(a->pos, b->pos, sizeof a->pos)
		&& !memcmp(a->pos_old, b->pos_old, sizeof a->pos_old)
		&& !memcmp(a->vel, b->vel, sizeof a->vel)
		&& !memcmp(a->tex_uv, b->tex_uv, sizeof a->tex_uv)
		&& a->size == b->size && a->age == b->age && a->lifetime == b->lifetime
		&& a->tex == b->tex && a->gravity == b->gravity && a->r == b->r
		&& a->g == b->g && a->b == b->b && a->ignore_light == b->ignore_light
		&& a->bubble == b->bubble && a->portal == b->portal
		&& a->portal_y == b->portal_y && a->atlas == b->atlas
		&& a->extra_fx == b->extra_fx && a->lava_emit == b->lava_emit
		&& a->dust == b->dust && a->spawner_fx == b->spawner_fx;
}

#define T1_UPDATES 6
static size_t run(bool on, struct particle* out, size_t cap, struct random_gen* rng_out) {
	struct random_gen saved = gstate.rand_src;
	particle_diag_enable(on, on ? fake_clock : NULL);
	uint32_t es[PDE_COUNT];
	scene(es);
	for(int i = 0; i < T1_UPDATES; i++)
		particle_update();
	size_t n = particle_test_count();
	assert(n <= cap);
	for(size_t i = 0; i < n; i++)
		assert(particle_test_get(i, &out[i]));
	struct particle_diag_window w;
	memset(&w, 0, sizeof w);
	particle_diag_take(&w);
	if(!on) {
		uint32_t any = 0;
		for(unsigned k = 0; k < PDS_COUNT; k++) any |= w.s[k];
		for(unsigned k = 0; k < PDT_COUNT; k++) any |= w.t[k];
		for(unsigned k = 0; k < PDE_COUNT; k++) any |= w.es[k] | w.ec[k];
		eq("diagnostic off: nothing counted", any, 0);
	}
	particle_diag_enable(false, NULL);
	*rng_out = gstate.rand_src;
	gstate.rand_src = saved;
	return n;
}

static void test_t1_identity(void) {
	static struct particle off[4000], on[4000];
	struct random_gen r_off, r_on;
	size_t n_off = run(false, off, 4000, &r_off);
	size_t n_on = run(true, on, 4000, &r_on);
	eq("T1: same particle count after 6 updates", (uint32_t)n_on, (uint32_t)n_off);
	unsigned diff = 0;
	for(size_t i = 0; i < n_off && i < n_on; i++)
		diff += !same(&off[i], &on[i]);
	eq("T1: particle fields differing (diag on vs off)", diff, 0);
	eq("T1: cosmetic RNG stream identical",
	   (uint32_t)!memcmp(&r_off, &r_on, sizeof r_off), 1);
	eq("T1: the scene keeps particles alive", (uint32_t)(n_off > 20), 1);
}

/* Round 2: T1 over 240 ticks with a live boat in range. */
#define T1_LONG_TICKS 240
static uint64_t hash_bytes(uint64_t h, const void* v, size_t n) {
	const unsigned char* b = v;
	for(size_t i = 0; i < n; i++)
		h = (h ^ b[i]) * 1099511628211ull;
	return h;
}

static uint64_t hash_particle(uint64_t h, const struct particle* p) {
	h = hash_bytes(h, p->pos, sizeof p->pos);
	h = hash_bytes(h, p->pos_old, sizeof p->pos_old);
	h = hash_bytes(h, p->vel, sizeof p->vel);
	h = hash_bytes(h, p->tex_uv, sizeof p->tex_uv);
	h = hash_bytes(h, &p->size, sizeof p->size);
	h = hash_bytes(h, &p->age, sizeof p->age);
	h = hash_bytes(h, &p->lifetime, sizeof p->lifetime);
	h = hash_bytes(h, &p->tex, sizeof p->tex);
	h = hash_bytes(h, &p->gravity, sizeof p->gravity);
	h = hash_bytes(h, &p->r, sizeof p->r);
	h = hash_bytes(h, &p->g, sizeof p->g);
	h = hash_bytes(h, &p->b, sizeof p->b);
	h = hash_bytes(h, &p->portal_y, sizeof p->portal_y);
	uint32_t bits = (uint32_t)p->ignore_light | (uint32_t)p->bubble << 1
		| (uint32_t)p->portal << 2 | (uint32_t)p->atlas << 3
		| (uint32_t)p->extra_fx << 6 | (uint32_t)p->lava_emit << 10
		| (uint32_t)p->dust << 11 | (uint32_t)p->spawner_fx << 12;
	return hash_bytes(h, &bits, sizeof bits);
}

static void t1_spawn(int tick) {
	vec3 at = {EYE[0], EYE[1], EYE[2]};
	vec3 v = {0.02F, 0.0F, -0.01F};
	watchdog_phase_main(WDM_CLIENT_TICK);
	particle_generate_beta_bubble(at, v);
	if(tick % 2 == 0) particle_generate_beta_smoke(at, (vec3) {0}, 1.0F);
	if(tick % 3 == 0) particle_generate_beta_splash(at, v);
	if(tick % 4 == 0) particle_generate_beta_dust(at);
	if(tick % 5 == 0) particle_generate_beta_lava(at);
	if(tick % 7 == 0) particle_generate_beta_fragment(at, 14);
	if(tick % 30 == 0) particle_generate_beta_water_entry(at, EYE[1], 0.3F, v);
	if(tick % 40 == 0) particle_generate_beta_death(at, 0.3F, 0.9F);
	if(tick % 11 == 0) particle_generate_torch(at);
}

/* Runs the long scene; returns the particle count, fills the per-tick hash. */
static size_t t1_long(bool on, bool boat_near, uint64_t* hashes,
					  struct particle* out, size_t cap, struct random_gen* rng_out,
					  uint32_t* scan_boats) {
	struct random_gen saved = gstate.rand_src;
	struct entity* boat = &s_ents[0];
	float boat_pos[3] = {boat->pos[0], boat->pos[1], boat->pos[2]};
	if(boat_near) { /* top face below the spawn point: falling particles land */
		boat->pos[0] = EYE[0];
		boat->pos[1] = EYE[1] - 1.0F;
		boat->pos[2] = EYE[2];
	}
	particle_diag_enable(on, on ? fake_clock : NULL);
	particle_clear_all();
	particle_set_camera((float*)EYE);
	struct particle_diag_window w;
	memset(&w, 0, sizeof w);
	for(int t = 0; t < T1_LONG_TICKS; t++) {
		t1_spawn(t);
		particle_update();
		size_t n = particle_test_count();
		uint64_t h = hash_bytes(1469598103934665603ull, &n, sizeof n);
		for(size_t i = 0; i < n; i++) {
			struct particle p;
			assert(particle_test_get(i, &p));
			h = hash_particle(h, &p);
		}
		hashes[t] = h;
		particle_diag_take(&w);
	}
	size_t n = particle_test_count();
	assert(n <= cap);
	for(size_t i = 0; i < n; i++)
		assert(particle_test_get(i, &out[i]));
	*scan_boats = w.s[PDS_SCAN_BOATS];
	particle_diag_enable(false, NULL);
	*rng_out = gstate.rand_src;
	gstate.rand_src = saved;
	boat->pos[0] = boat_pos[0];
	boat->pos[1] = boat_pos[1];
	boat->pos[2] = boat_pos[2];
	return n;
}

static void test_t1_long(void) {
	static uint64_t h_off[T1_LONG_TICKS], h_on[T1_LONG_TICKS], h_far[T1_LONG_TICKS];
	static struct particle off[4000], on[4000], far[4000];
	struct random_gen r_off, r_on, r_far;
	uint32_t b_off = 0, b_on = 0, b_far = 0;
	size_t n_off = t1_long(false, true, h_off, off, 4000, &r_off, &b_off);
	size_t n_on = t1_long(true, true, h_on, on, 4000, &r_on, &b_on);
	(void)t1_long(false, false, h_far, far, 4000, &r_far, &b_far);
	unsigned tick_diff = 0, boat_effect = 0;
	for(int t = 0; t < T1_LONG_TICKS; t++) {
		tick_diff += h_off[t] != h_on[t];
		boat_effect += h_off[t] != h_far[t];
	}
	printf("T1 long: %d ticks, %zu particles at the end, boat changed %u of the "
		   "tick states, live boats met by scans (diag on) %u\n",
		   T1_LONG_TICKS, n_on, boat_effect, b_on);
	eq("T1 long: the near boat is in range (it changes the outcome)",
	   (uint32_t)(boat_effect > 0), 1);
	eq("T1 long: scans met the live boats (diag on)", (uint32_t)(b_on > 0), 1);
	eq("T1 long: per-tick state hash differing ticks (diag on vs off)", tick_diff, 0);
	eq("T1 long: same particle count at the end", (uint32_t)n_on, (uint32_t)n_off);
	unsigned diff = 0;
	for(size_t i = 0; i < n_off && i < n_on; i++)
		diff += !same(&off[i], &on[i]);
	eq("T1 long: final particle fields differing", diff, 0);
	eq("T1 long: cosmetic RNG stream identical",
	   (uint32_t)!memcmp(&r_off, &r_on, sizeof r_off), 1);
	eq("T1 long: the scene keeps particles alive", (uint32_t)(n_off > 40), 1);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	atlas();
	entities();
	particle_init();
	test_counters();
	test_t1_identity();
	test_t1_long();
	printf("%s test_particle_diag: %u checks, %u failures\n",
		   s_failures ? "FAIL" : "PASS", s_checks, s_failures);
	return s_failures ? 1 : 0;
}
