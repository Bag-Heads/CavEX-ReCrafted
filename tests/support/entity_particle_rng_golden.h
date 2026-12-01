/* This fixture contains only the Overworld; name its slot explicitly. */
/* PARITY-1 goldens, authored before port. RetroMCP Beta 1.7.3:
 * Entity.onEntityUpdate:168-198: pitch(2), ceil(1+width*20) bubbles(3),
 * then the same number of splashes(2), all Entity.rand.nextFloat.
 * EntitySlime.onUpdate:43-65: AFTER super, landing size*8 angle/radius
 * pairs, then size>2 pitch(2), including death movement and wet landings.
 * Expected state uses java.util.Random's LCG, never engine output. */
#include "mob_motion_fixture.h"

static int particle_rng_failures;
static void particle_rng_check(const char* label, uint64_t got, uint64_t want) {
	if(got != want) {
		fprintf(stderr, "FAIL %s: got=%llu expected=%llu\n", label,
			(unsigned long long)got, (unsigned long long)want);
		particle_rng_failures++;
	}
}

static uint64_t particle_rng_advance(uint64_t state, int n) {
	while(n-- > 0) state = jr_fwd(state);
	return state;
}

static int test_entity_particle_rng(float feet) {
	/* Hard-coded iteration counts derived from Java float loop bound;
	 * 0.51F deliberately distinguishes ceil from floor/round. */
	const float widths[] = {0.25F, 0.6F, 1.5F, 0.51F};
	const int particles[] = {6, 13, 31, 12};
	const uint64_t seed = UINT64_C(0x123456789abc);
	for(int distant = 0; distant < 2; distant++) {
		for(int k = 0; k < 4; k++) {
			struct entity e = {0};
			e.world = &s.worlds[0];
			e.on_server = true;
			e.width = widths[k];
			e.pos[0] = e.pos[2] = distant ? 100.5F : 8.5F;
			e.pos[1] = feet;
			e.vel[1] = -1.0F;
			e.gameplay_rng.seed = seed;
			e.gameplay_rng.have_next_gaussian = true;
			e.gameplay_rng.next_gaussian_cached = 0.125;
			bool wet = true; /* first-update guard */
			server_local_splash_edge(&s, &e, true, &wet);
			particle_rng_check("spawn wet unchanged", e.gameplay_rng.seed, seed);
			server_local_splash_edge(&s, &e, false, &wet);
			snd_reset();
			server_local_splash_edge(&s, &e, true, &wet);
			uint64_t expected = particle_rng_advance(seed, 2 + 5 * particles[k]);
			particle_rng_check("water pitch+bubbles+splashes", e.gameplay_rng.seed, expected);
			particle_rng_check("water audible count", g_snd_by_id[SOUND_RANDOM_SPLASH], !distant);
			if(!distant) {
				float a = jr_float_at(jr_fwd(seed));
				float b = jr_float_at(particle_rng_advance(seed, 2));
				particle_rng_check("water pitch precedes particles",
					g_snd_pitch_by_id[SOUND_RANDOM_SPLASH] == 1.0F + (a-b)*0.4F, 1);
			}
			server_local_splash_edge(&s, &e, true, &wet);
			particle_rng_check("latched wet unchanged", e.gameplay_rng.seed, expected);
			particle_rng_check("gaussian cache intact", e.gameplay_rng.have_next_gaussian
				&& e.gameplay_rng.next_gaussian_cached == 0.125, 1);
		}
	}
	/* Dead-but-moving slimes isolate the landing sequence: super draws
	 * nextInt(1000) (EntityLiving.onEntityUpdate) then zero movement-input
	 * RNG; EntitySlime still runs its post-super landing block. No fall
	 * distance is needed: onGround && !oldOnGround is the entire gate. */
	const int ids[] = {MONSTER_SLIME_SMALL, MONSTER_SLIME_MEDIUM, MONSTER_SLIME_BIG};
	for(int scenario = 0; scenario < 3; scenario++) {
	for(int k = 0; k < 3; k++) {
		bool water = scenario == 1;
		(void)server_world_set_block(&s.worlds[0], 5, (int)feet, 5,
			(struct block_data){.type = water ? BLOCK_WATER_STILL : BLOCK_AIR});
		struct block_data cell;
		assert(server_world_get_block(&s.worlds[0], 5, (int)feet, 5, &cell));
		assert(cell.type == (water ? BLOCK_WATER_STILL : BLOCK_AIR));
		s.player.x = scenario == 2 ? 100.5 : 8.5;
		struct entity* e = server_local_spawn_monster_at(
			(vec3){5.5F, feet + 0.1F, 5.5F}, ids[k], &s);
		assert(e);
		e->health = 0;
		e->delay_destroy = 19;
		e->data.monster.death_time = 1;
		e->data.monster.death_loot_dropped = true;
		e->data.monster.living_sound_time = -1000;
		e->data.monster.fall_distance = 0;
		e->data.monster.was_in_water = false;
		e->on_ground = false;
		e->vel[1] = -0.2F;
		test_mob_sync(e);
		e->gameplay_rng.seed = seed;
		snd_reset();
		watch_arm(&e->gameplay_rng, SOUND_RANDOM_SPLASH, SOUND_RANDOM_SPLASH);
		(void)e->tick_server(e, &s);
		g_watch_rng = NULL;
		particle_rng_check("slime landed", e->on_ground, 1);
		int size = 1 << k;
		int water_draws = water ? 2 + 5*(1+12*size) : 0;
		uint64_t expected = particle_rng_advance(seed, water_draws + 1 + size*16 + (size>2 ? 2 : 0));
		if(water)
			particle_rng_check("splash precedes living-sound roll", g_watch_seed_at_emit,
				particle_rng_advance(seed, 2));
		particle_rng_check("slime landing draw count", e->gameplay_rng.seed, expected);
		particle_rng_check("slime landing sound gate", g_snd_by_id[SOUND_MOB_SLIME], size>2);
		if(size > 2) {
			uint64_t pitch_state = particle_rng_advance(seed, water_draws + 1 + size*16);
			float a = jr_float_at(jr_fwd(pitch_state));
			float b = jr_float_at(particle_rng_advance(pitch_state, 2));
			particle_rng_check("slime particle draws precede pitch",
				g_snd_pitch_by_id[SOUND_MOB_SLIME] == ((a-b)*0.2F+1.0F)/0.8F, 1);
		}
		uint64_t settled = e->gameplay_rng.seed;
		snd_reset();
		(void)e->tick_server(e, &s);
		particle_rng_check("grounded tick has only living roll",
			e->gameplay_rng.seed, jr_fwd(settled));
		particle_rng_check("grounded tick has no landing sound",
			g_snd_by_id[SOUND_MOB_SLIME], 0);
		mob_discard(e);
	}
	}
	s.player.x = 8.5;
	printf("PARITY1 entity particle RNG: %d failures\n", particle_rng_failures);
	return particle_rng_failures ? 1 : 0;
}
