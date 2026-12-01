/* This fixture contains only the Overworld; name its slot explicitly. */
/* PARITY-2, authored before production edits. RetroMCP b1.7.3:
 * Entity.java:168-198,543-545; Arrow:87,218; Boat:121,225-242;
 * Egg/Snowball:91,201/188; Fish:124 (before angler/ground exits);
 * Fireball:62,157. Expected Java48 states use independent jr_fwd arithmetic.
 * Width .25/.5/1/1.5/.6 -> 6/11/21/31/13 iterations, pitch2+5*N.
 * No expected state is sampled from the implementation under test. */
#include "entity/entity_fish.h"
#include "network/server_weather.h"

/* Existing test-only seam, also used by the hazard tests. */
extern bool server_local_test_apply_actor_fire_hazards(struct server_local*,
	struct server_player*, bool, bool, bool);
extern bool server_local_test_apply_actor_fire_hazards_split(struct server_local*);

static int water_caller_failures;
static void water_caller_check(const char* label, uint64_t got, uint64_t want) {
	if(got != want) {
		fprintf(stderr, "FAIL PARITY2 %s: got=%llu expected=%llu\n", label,
			(unsigned long long)got, (unsigned long long)want);
		water_caller_failures++;
	}
}

static void water_caller_make(struct entity* e, int k, uint32_t id) {
	memset(e, 0, sizeof(*e));
	switch(k) {
	case 0: entity_arrow(id, e, true, &s.worlds[0], 99999, ITEM_ARROW, 2, false); break;
	case 1: entity_egg(id, e, true, &s.worlds[0], 99999); break;
	case 2: entity_snowball(id, e, true, &s.worlds[0], 99999); break;
	case 3:
		entity_fish(id, e, true, &s.worlds[0]);
		e->data.fish.in_ground = true; /* isolate inherited edge from bite RNG */
		break;
	case 4: entity_boat(id, e, true, &s.worlds[0]); break;
	case 5: entity_fireball(id, e, true, &s.worlds[0], 99999, (float[3]){0,0,0}); break;
	}
}

static void water_caller_pose(struct entity* e, float y) {
	e->pos[0] = e->pos[2] = 5.5F;
	e->pos[1] = y;
	e->y_size = 0;
	e->on_ground = false;
	glm_vec3_zero(e->vel);
}

static void water_caller_fill(int bottom, uint8_t type) {
	for(int x = 3; x <= 8; x++)
		for(int z = 3; z <= 8; z++)
			for(int y = bottom; y < bottom + 4; y++)
				(void)server_world_set_block(&s.worlds[0], x, y, z,
					(struct block_data){.type = type});
}

static int test_entity_water_callers(float feet) {
	const struct server_player saved_player = s.player;
	const uint64_t seed = UINT64_C(0x123456789abc);
	const char* names[] = {"arrow", "egg", "snowball", "fish", "boat", "fireball"};
	const int counts[] = {11,6,6,6,31,21};
	const int bottom = (int)feet + 4;
	struct item_data old_held = *hotbar_slot(0);
	*hotbar_slot(0) = (struct item_data){.id = ITEM_FISHING_ROD, .count = 1};
	s.player.x = s.player.z = 8.5;
	for(int distant = 0; distant < 2; distant++) {
	for(int k = 0; k < 6; k++) {
		struct entity e;
		water_caller_make(&e, k, 91000 + k);
		if(k == 4 || k == 5)
			water_caller_check("new caller lifetime RNG initialized", e.gameplay_rng.seed != 0, 1);
		e.gameplay_rng.seed = seed;
		e.gameplay_rng.have_next_gaussian = true;
		e.gameplay_rng.next_gaussian_cached = 0.125;
		water_caller_fill(bottom, BLOCK_WATER_STILL);
		water_caller_pose(&e, bottom + 1.5F);
		snd_reset();
		(void)e.tick_server(&e, &s);
		water_caller_check("first wet update suppresses RNG", e.gameplay_rng.seed, seed);
		water_caller_check("first wet update suppresses sound", g_snd_by_id[SOUND_RANDOM_SPLASH], 0);
		water_caller_fill(bottom, BLOCK_AIR);
		water_caller_pose(&e, bottom + 1.5F);
		(void)e.tick_server(&e, &s);
		water_caller_check("dry update has no entry draws", e.gameplay_rng.seed, seed);
		water_caller_fill(bottom, BLOCK_WATER_STILL);
		water_caller_pose(&e, bottom + 1.5F);
		/* distant fish intentionally exits on invalid angler distance AFTER
		 * super.onUpdate; no early return may bypass the inherited RNG. */
		s.player.x = distant ? 100.5 : 8.5;
		snd_reset();
		watch_arm(&e.gameplay_rng, SOUND_RANDOM_SPLASH, SOUND_RANDOM_SPLASH);
		(void)e.tick_server(&e, &s);
		g_watch_rng = NULL;
		uint64_t want = particle_rng_advance(seed, 2 + 5*counts[k]);
		water_caller_check(names[k], e.gameplay_rng.seed, want);
		water_caller_check("entry sound earshot", g_snd_by_id[SOUND_RANDOM_SPLASH], !distant);
		if(!distant)
			water_caller_check("pitch before particle draws and subclass", g_watch_seed_at_emit,
				particle_rng_advance(seed, 2));
		water_caller_check("entry keeps Gaussian cache", e.gameplay_rng.have_next_gaussian
			&& e.gameplay_rng.next_gaussian_cached == 0.125, 1);
		s.player.x = 8.5;
		water_caller_pose(&e, bottom + 1.5F);
		(void)e.tick_server(&e, &s);
		water_caller_check("wet latch avoids repeated entry", e.gameplay_rng.seed, want);
	}
	}
	/* Corner contact while the centre cell is dry: Entity.java:543-545
	 * tests the contracted box, not floor(pos). Every base caller uses it. */
	for(int k = 0; k < 6; k++) {
		struct entity e;
		water_caller_make(&e, k, 91500+k);
		water_caller_fill(bottom, BLOCK_AIR);
		water_caller_pose(&e, bottom+1.5F);
		(void)e.tick_server(&e, &s);
		e.gameplay_rng.seed = seed;
		(void)server_world_set_block(&s.worlds[0], 4, bottom+1, 5,
			(struct block_data){.type=BLOCK_WATER_STILL});
		water_caller_pose(&e, bottom+1.5F);
		e.pos[0] = 5.1F; /* even .25F width reaches cell4 */
		(void)e.tick_server(&e, &s);
		water_caller_check("corner AABB entry", e.gameplay_rng.seed,
			particle_rng_advance(seed, 2+5*counts[k]));
	}
	/* BlockFluid.java:91-116 -> World.java:1445-1449: a level plane with
	 * metadata increasing in +X gives unit +X flow, hence +.014D ONCE.
	 * A hooked/grounded fish still gets the push, without moving itself. */
	for(int k = 0; k < 6; k++) {
		water_caller_fill(bottom, BLOCK_AIR);
		for(int x = 3; x <= 8; x++)
		for(int z = 3; z <= 8; z++)
			(void)server_world_set_block(&s.worlds[0], x, bottom+1, z,
				(struct block_data){.type=BLOCK_WATER_FLOW,.metadata=(uint8_t)(x-3)});
		struct entity e;
		water_caller_make(&e, k, 91700+k);
		water_caller_pose(&e, bottom+1.5F);
		(void)e.tick_server(&e, &s);
		float expected_v = k == 3 ? (float)0.014
			: k == 4 ? (float)0.014 * 0.99F : (float)0.014 * 0.8F;
		water_caller_check("pre-update flow applied exactly once",
			fabsf(e.vel[0]-expected_v) < 1.0e-8F, 1);
		water_caller_check("flow precedes movement",
			fabsf(e.pos[0] - (k == 3 ? 5.5F : 5.5F+(float)0.014)) < 1.0e-6F, 1);
	}
	/* EntityArrow.super runs even when inGround; its later unembed draws
	 * must follow the complete splash sequence. EntityArrow:87,118-120. */
	{
		struct entity e;
		water_caller_make(&e, 0, 92000);
		water_caller_fill(bottom, BLOCK_AIR);
		water_caller_pose(&e, bottom + 1.5F);
		(void)e.tick_server(&e, &s);
		e.gameplay_rng.seed = seed;
		e.data.arrow.in_ground = true;
		e.data.arrow.stuck_block_x = 5;
		e.data.arrow.stuck_block_y = bottom + 1;
		e.data.arrow.stuck_block_z = 5;
		e.data.arrow.stuck_block_type = BLOCK_STONE; /* replaced by water */
		water_caller_fill(bottom, BLOCK_WATER_STILL);
		water_caller_pose(&e, bottom + 1.5F);
		(void)e.tick_server(&e, &s);
		water_caller_check("embedded arrow base before unembed3", e.gameplay_rng.seed,
			particle_rng_advance(seed, 2 + 5*11 + 3));
	}
	/* Pre-move water verdict: start in water, travel to dry air. Drag must
	 * still be .8F and the entry RNG must already have run. */
	for(int k = 0; k < 6; k++) {
		if(k == 3 || k == 4) continue;
		struct entity e;
		water_caller_make(&e, k, 93000+k);
		water_caller_fill(bottom, BLOCK_AIR);
		water_caller_pose(&e, bottom + 1.5F);
		(void)e.tick_server(&e, &s);
		e.gameplay_rng.seed = seed;
		(void)server_world_set_block(&s.worlds[0], 5, bottom+1, 5,
			(struct block_data){.type = BLOCK_WATER_STILL});
		water_caller_pose(&e, bottom + 1.5F);
		e.vel[0] = 2.0F;
		(void)e.tick_server(&e, &s);
		water_caller_check("pre-move entry RNG", e.gameplay_rng.seed,
			particle_rng_advance(seed, 2+5*counts[k]));
		water_caller_check("cached pre-move water drag", e.vel[0] == 2.0F*0.8F, 1);
	}
	/* Boat:225-242 wake is float,nextInt(2),nextBoolean per iteration,
	 * after movement, whether or not there is water or a listener. */
	water_caller_fill(bottom, BLOCK_AIR);
	const float speeds[] = {0.14F,0.16F,0.4F};
	const int wakes[] = {0,11,26};
	for(int k = 0; k < 3; k++) {
		struct entity e;
		water_caller_make(&e, 4, 94000+k);
		e.gameplay_rng.seed = seed;
		water_caller_pose(&e, bottom+1.5F);
		e.vel[0] = speeds[k];
		(void)e.tick_server(&e, &s);
		water_caller_check("boat wake3 draws per particle", e.gameplay_rng.seed,
			particle_rng_advance(seed, 3*wakes[k]));
	}
	/* Host AND admitted guest: inherited edge owns Entity.rand, and never
	 * consumes the cosmetic stream instead. Drive the actual actor base phase. */
	for(int guest = 0; guest < 2; guest++) {
		struct server_player copy = s.player;
		struct server_player* p = guest ? &copy : &s.player;
		p->was_in_water = true;
		p->entity_rand.seeded = true;
		p->entity_rand.r.seed = seed;
		p->fire = 0;
		p->vel_y = -1.0F;
		(void)server_local_test_apply_actor_fire_hazards(&s, p, true, false, false);
		water_caller_check("player first wet guard", p->entity_rand.r.seed, seed);
		(void)server_local_test_apply_actor_fire_hazards(&s, p, false, false, false);
		(void)server_local_test_apply_actor_fire_hazards(&s, p, true, false, false);
		water_caller_check("player body stream entry67", p->entity_rand.r.seed,
			particle_rng_advance(seed, 67));
		(void)server_local_test_apply_actor_fire_hazards(&s, p, true, false, false);
		water_caller_check("player wet latch", p->entity_rand.r.seed,
			particle_rng_advance(seed, 67));
	}
	/* Drive the actual production split phase, not just its contact helper:
	 * dead players still inherit Entity.onEntityUpdate (Living.java:107).
	 * The guest's presence/world are real; host and guest streams stay disjoint. */
	{
		struct server_player copy = s.player;
		struct server_player* old_guest = s.guest_actor;
		bool old_gameplay = s.guest_gameplay;
		s.guest_actor = &copy;
		s.guest_gameplay = true;
		for(int dead = 0; dead < 2; dead++) {
			for(int guest = 0; guest < 2; guest++) {
				struct server_player* p = guest ? &copy : &s.player;
				p->x = p->z = 5.5;
				p->y = bottom+1.5+PLAYER_EYE_HEIGHT;
				p->health = dead ? 0 : MAX_PLAYER_HEALTH;
				p->was_in_water = true;
				p->entity_rand.seeded = true;
				p->entity_rand.r.seed = seed;
				p->fire = 0;
			}
			water_caller_fill(bottom, BLOCK_AIR);
			(void)server_local_test_apply_actor_fire_hazards_split(&s);
			water_caller_fill(bottom, BLOCK_WATER_STILL);
			(void)server_local_test_apply_actor_fire_hazards_split(&s);
			water_caller_check("production host live/corpse entry", s.player.entity_rand.r.seed,
				particle_rng_advance(seed,67));
			water_caller_check("production guest live/corpse entry", copy.entity_rand.r.seed,
				particle_rng_advance(seed,67));
		}
		s.guest_actor = old_guest;
		s.guest_gameplay = old_gameplay;
	}
	/* Lightning:37 inherited water precedes state/restrike RNG. Artificial
	 * flooding is a legitimate transition even for a stationary weather entity. */
	{
		water_caller_fill(bottom, BLOCK_AIR);
		world_lightning_bolt_spawn(&s, 5, bottom+1, 5);
		assert(s.weather.active_bolts_count > 0);
		struct active_lightning_bolt* b = &s.weather.active_bolts[s.weather.active_bolts_count-1];
		b->lightning_state = 1;
		b->gameplay_rng.seed = seed;
		server_weather_tick_lightning_bolts(&s); /* dry, state1->0 */
		water_caller_fill(bottom, BLOCK_WATER_STILL);
		b->lightning_state = 1; /* avoid unrelated restrike branch in this edge fixture */
		server_weather_tick_lightning_bolts(&s);
		water_caller_check("lightning inherited entry67", b->gameplay_rng.seed,
			particle_rng_advance(seed,67));
		s.weather.active_bolts_count = 0;
	}
	water_caller_fill(bottom, BLOCK_AIR);
	*hotbar_slot(0) = old_held;
	s.player = saved_player;
	printf("PARITY2 water callers: %d failures\n", water_caller_failures);
	return water_caller_failures ? 1 : 0;
}
