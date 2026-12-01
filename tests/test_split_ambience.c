/* SPLIT-SOUND item 3: the client randomDisplayTick sampler (torch flames,
 * fire/water/portal ambience sounds) runs around EVERY split pane of a world,
 * not only the first one, and never samples the same cell twice in one tick.
 * One pane stays byte-identical (same RNG stream, same emits).
 *
 * Observed through torch-flame particles: they come out of the very same
 * sample loop as the fire/water/portal sounds (client_display_tick.c), and
 * the particle ring is countable headless, while this test target's audio
 * is headless (no voices).
 *
 * RED on trees without client_display_tick_set_views: the shim is a no-op
 * (today's sampler only ever samples around the first pane's camera). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "particle.h"
#include "game/game_state.h"
#include "block/blocks.h"
#include "game/client_display_tick.h"
#include "network/client_interface.h"
#include "parson/parson.h"

#ifndef CLIENT_DISPLAY_TICK_VIEWS
#define TREE "pre-change (RED expected)"
static void client_display_tick_set_views(unsigned views) { (void)views; }
#else
#define TREE "per-pane sampler"
#endif

/* client_display_tick.c: 1000 on PC, 250 under FCAVEX_PROFILE_WII_LOW. */
#ifdef FCAVEX_PROFILE_WII_LOW
#define DISPLAY_TICK_SAMPLES_TEST 250
#else
#define DISPLAY_TICK_SAMPLES_TEST 1000
#endif

static void torches_around(int cx, int cy, int cz) {
	for(int x = cx - 15; x <= cx + 15; x++)
		for(int y = cy - 15; y <= cy + 15; y++)
			for(int z = cz - 15; z <= cz + 15; z++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data) {.type = BLOCK_TORCH, .metadata = 5}, false);
}

static size_t tick_count(unsigned views, uint64_t seed) {
	particle_clear_all();
	gstate.rand_src.seed = seed;
	client_display_tick_set_views(views);
	client_display_tick();
	return particle_test_count();
}

static void place(unsigned v, float x, float y, float z) {
	gstate.players[v].camera.x = x;
	gstate.players[v].camera.y = y;
	gstate.players[v].camera.z = z;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("tree: %s\n", TREE);
	blocks_init();
	world_create(&gstate.world);
	particle_init();
	dict_entity_init(gstate.entities);
	assert(clin_init());
	gstate.config_user.root = json_value_init_object();
	gstate.world_loaded = true;
	int reds = 0;

	/* 1. P2 far away (300 blocks) beside torches; P1 in bare terrain.
	 * Particle spawn-cull camera at P2 so only the sampler decides. */
	torches_around(300, 64, 0);
	place(0, 0.0F, 64.0F, 0.0F);
	place(1, 300.0F, 64.0F, 0.0F);
	particle_set_camera((vec3) {300.0F, 64.0F, 0.0F});
	size_t one = tick_count(1, 4242);
	assert(one == 0); /* full screen: sampled around P1 only, as before */
	size_t two = tick_count(2, 4242);
	printf("far P2: 1-pane emits=%zu, 2-pane emits=%zu\n", one, two);
	if(two == 0) {
		puts("RED: P2's surroundings never sampled (no flame/ambience emits)");
		reds++;
	}

	/* 2. Same spot: the second pane samples only cells OUTSIDE the first
	 * pane's +-15 cube, so with both players on one block nothing is
	 * emitted twice -- the 2-pane count equals the 1-pane count. */
	torches_around(0, 64, 0);
	place(1, 0.0F, 64.0F, 0.0F);
	particle_set_camera((vec3) {0.0F, 64.0F, 0.0F});
	size_t a1 = tick_count(1, 777), a2 = tick_count(2, 777);
	printf("same spot: 1-pane emits=%zu, 2-pane emits=%zu\n", a1, a2);
	assert(a1 > 0);
	if(a2 != a1) {
		puts("RED: a source was sampled twice in one tick");
		reds++;
	}

	/* 3. One pane is byte-identical: the same seed gives the same emits as
	 * a second 1-pane run (no state leaks from a 2-pane tick). */
	size_t b1 = tick_count(1, 777);
	assert(b1 == a1);

	/* 4. Cost note (PC wall-clock: a RELATIVE figure only, never Wii proof;
	 * the Wii number comes from FXS_DISPLAY on a split_* run). Per tick:
	 * 1 pane, 2 panes far apart over empty chunks (pure extra sampling:
	 * RNG draws + world_get_block), 2 panes with P2 in the torch field. */
	{
		const int T = 400;
		struct { const char* what; unsigned views; float x2; } cfg[3] = {
			{"1 pane", 1, 0.0F},
			{"2 panes, P2 over empty terrain", 2, 600.0F},
			{"2 panes, P2 in torch field", 2, 300.0F},
		};
		place(0, -600.0F, 64.0F, 0.0F); /* P1 over empty terrain */
		double us[3];
		for(int c = 0; c < 3; c++) {
			place(1, cfg[c].x2, 64.0F, 0.0F);
			client_display_tick_set_views(cfg[c].views);
			clock_t t0 = clock();
			for(int i = 0; i < T; i++) {
				particle_clear_all();
				client_display_tick();
			}
			us[c] = 1e6 * (double)(clock() - t0) / CLOCKS_PER_SEC / T;
			printf("cost PC %-32s %8.1f us/tick\n", cfg[c].what, us[c]);
		}
		printf("cost PC extra pane: %.1f us/tick for %d extra samples = %.1f ns/sample\n",
			   us[1] - us[0], DISPLAY_TICK_SAMPLES_TEST,
			   1e3 * (us[1] - us[0]) / DISPLAY_TICK_SAMPLES_TEST);
		client_display_tick_set_views(1);
	}

	if(reds) {
		printf("RED sections: %d\n", reds);
		return 1;
	}
	puts("PASS split ambience: far P2 sampled, overlap emitted once, 1 pane unchanged");
	return 0;
}
