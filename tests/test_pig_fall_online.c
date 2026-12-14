/* Copyright (c) 2026 CaveWii_v2 contributors */
/*
 * #97 STATS-PARITY-PIGFALL-ONLINE (Bucket A parity):
 * Verify that in remote_session == true, a ridden pig falling onto solid
 * ground credits the local rider's fallOneCm statistic exactly like Beta 1.7.3:
 *   - EntityLiving.onLivingUpdate:642 -> Entity.updateFallState:505-514
 *   - EntityPig.fall:71-72 -> Entity.fall:527-530 -> EntityPlayer.fall:783-789
 *     (f >= 2.0F -> (int)Math.round((double)f * 100.0D))
 *   - Water resets fallDistance to 0.
 *   - Dismounting mid-fall or switching mount resets fall tracking (credits 0).
 *   - Local mode (remote_session == false) does NOT fire the client path
 *     (the local server already fires GE_PIG_FELL_WITH_RIDER).
 */
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#include "support/test_fixture_dir.h"

#include "block/blocks.h"
#include "entity/entity.h"
#include "entity/entity_local_player.h"
#include "entity/entity_monster.h"
#include "game/achievements/achievements.h"
#include "game/achievements/achievements_state.h"
#include "game/game_state.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "platform/input.h"
#include "world.h"

#define STAT_FALL_ONE_CM 2002u

static void fill_blocks(int x0, int x1, int y0, int y1, int z0, int z1,
						uint8_t type, uint8_t meta) {
	for(int x = x0; x <= x1; x++)
		for(int y = y0; y <= y1; y++)
			for(int z = z0; z <= z1; z++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data) {.type = type, .metadata = meta},
					false);
}

static uint32_t read_fall_cm(void) {
	achievements_tick();
	const struct stats_profile* p = achievements_debug_profile(0);
	assert(p);
	int idx = stat_general_index(STAT_FALL_ONE_CM);
	assert(idx >= 0);
	return stats_counter_total(&p->general[idx]);
}

static struct entity* spawn_client_pig(uint32_t id, float x, float y, float z,
									   uint32_t rider_id, bool ridden) {
	struct entity* pig = calloc(1, sizeof(*pig));
	assert(pig);
	entity_monster(id, pig, false, &gstate.world, MONSTER_PIG);
	pig->data.monster.saddled = true;
	pig->data.monster.pig_ridden = ridden;
	pig->data.monster.pig_rider_id = rider_id;
	vec3 pos = {x, y, z};
	pig->teleport(pig, pos);
	dict_entity_set_at(gstate.entities, id, pig);
	return pig;
}

static void destroy_client_entity(uint32_t id) {
	struct entity** pp = dict_entity_get(gstate.entities, id);
	if(pp && *pp) {
		struct entity* e = *pp;
		dict_entity_erase(gstate.entities, id);
		free(e);
	}
}

/* Drive a client pig smoothly down to target_y via network_pos / increments,
 * ticking both the pig and the local player seat follow each tick. */
static void step_pig_to_y(struct entity* pig, struct entity* player,
						  float target_y, uint8_t increments) {
	struct input_player_frame idle = {.connected = true};
	pig->network_pos[0] = pig->pos[0];
	pig->network_pos[1] = target_y;
	pig->network_pos[2] = pig->pos[2];
	pig->network_increments = increments;
	unsigned steps = increments ? increments : 1u;
	for(unsigned i = 0; i < steps; i++) {
		assert(!pig->tick_client(pig));
		assert(!entity_local_player_walk_owned(player, &gstate.players[0],
											   &idle));
	}
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	char stats_dir[128];
	test_fixture_dir("test_pig_fall_online", stats_dir, sizeof(stats_dir));
#ifdef _WIN32
	(void)_mkdir(stats_dir);
#else
	(void)mkdir(stats_dir, 0755);
#endif

	blocks_init();
	items_init();
	assert(clin_init() && svin_init());
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	world_view_set(&gstate.world, gstate.entities);

	assert(achievements_init(stats_dir));
	assert(achievements_bind(0, 1u, "pigfall_p1", ACH_MODE_REMOTE_SERVER)
		   == ACH_BIND_OK);

	gstate.world_loaded = true;
	gstate.players[0].achievement_epoch = 1u;
	struct entity player;
	memset(&player, 0, sizeof(player));
	entity_local_player(0, &player, &gstate.world);
	player.pos[0] = 20.5f;
	player.pos[1] = 102.62f;
	player.pos[2] = 20.5f;
	gstate.players[0].local_player = &player;

	/* Solid stone floor at y=100 (top face at y=101.0) + clear air above. */
	fill_blocks(10, 40, 100, 100, 10, 40, BLOCK_STONE, 0);
	fill_blocks(10, 40, 101, 110, 10, 40, BLOCK_AIR, 0);
	/* Water pool at x=30..35, y=101 over stone at y=100. */
	fill_blocks(30, 35, 101, 101, 15, 25, BLOCK_WATER_STILL, 0);

	/* Case 1: Ridden pig drops 3.5 blocks onto solid ground in remote_session.
	 * Expected: fallOneCm increases by exactly 350 cm, and resting ticks do
	 * not double-credit. */
	{
		gstate.remote_session = true;
		uint32_t before = read_fall_cm();
		struct entity* pig = spawn_client_pig(101, 20.5f, 104.5f, 20.5f,
											  player.id, true);
		step_pig_to_y(pig, &player, 103.5f, 2);
		step_pig_to_y(pig, &player, 102.5f, 2);
		step_pig_to_y(pig, &player, 101.5f, 2);
		step_pig_to_y(pig, &player, 101.0f, 2);
		/* Extra resting ticks on ground must not re-fire. */
		step_pig_to_y(pig, &player, 101.0f, 0);
		step_pig_to_y(pig, &player, 101.0f, 0);
		uint32_t delta = read_fall_cm() - before;
		printf("case 1 (3.5-block remote drop): got %u cm, want 350 cm\n",
			   (unsigned)delta);
		assert(delta == 350u);
		destroy_client_entity(101);
	}

	/* Case 2: Ridden pig drops 1.5 blocks (< 2.0F threshold) in remote_session.
	 * Expected: credits 0 cm. */
	{
		gstate.remote_session = true;
		uint32_t before = read_fall_cm();
		struct entity* pig = spawn_client_pig(102, 20.5f, 102.5f, 20.5f,
											  player.id, true);
		step_pig_to_y(pig, &player, 101.5f, 2);
		step_pig_to_y(pig, &player, 101.0f, 2);
		uint32_t delta = read_fall_cm() - before;
		printf("case 2 (1.5-block remote drop): got %u cm, want 0 cm\n",
			   (unsigned)delta);
		assert(delta == 0u);
		destroy_client_entity(102);
	}

	/* Case 3: Ridden pig drops 3.5 blocks into water in remote_session.
	 * Expected: water resets fall_distance to 0 and credits 0 cm, even if the
	 * pig subsequently steps onto dry stone. */
	{
		gstate.remote_session = true;
		uint32_t before = read_fall_cm();
		struct entity* pig = spawn_client_pig(103, 32.5f, 104.5f, 20.5f,
											  player.id, true);
		step_pig_to_y(pig, &player, 103.5f, 2);
		step_pig_to_y(pig, &player, 102.5f, 2);
		step_pig_to_y(pig, &player, 101.0f, 3);
		assert(pig->fall_distance == 0.0f);
		/* Move horizontally onto dry stone at y=101.0 -- still 0. */
		pig->network_pos[0] = 20.5f;
		pig->network_pos[1] = 101.0f;
		pig->network_pos[2] = 20.5f;
		pig->network_increments = 1;
		assert(!pig->tick_client(pig));
		uint32_t delta = read_fall_cm() - before;
		printf("case 3 (3.5-block drop into water): got %u cm, want 0 cm\n",
			   (unsigned)delta);
		assert(delta == 0u);
		destroy_client_entity(103);
	}

	/* Case 4: Dismounting mid-fall in remote_session resets and credits 0. */
	{
		gstate.remote_session = true;
		uint32_t before = read_fall_cm();
		struct entity* pig = spawn_client_pig(104, 20.5f, 104.5f, 20.5f,
											  player.id, true);
		step_pig_to_y(pig, &player, 102.5f, 2);
		/* Dismount mid-fall before landing. */
		pig->data.monster.pig_ridden = false;
		step_pig_to_y(pig, &player, 101.0f, 2);
		assert(pig->fall_distance == 0.0f);
		uint32_t delta = read_fall_cm() - before;
		printf("case 4 (dismount mid-fall): got %u cm, want 0 cm\n",
			   (unsigned)delta);
		assert(delta == 0u);
		destroy_client_entity(104);
	}

	/* Case 5: Switching mount mid-fall (Pig A -> Pig B) resets and credits 0
	 * when Pig B only falls 1.5 blocks after mounting. */
	{
		gstate.remote_session = true;
		uint32_t before = read_fall_cm();
		struct entity* pig_a = spawn_client_pig(105, 20.5f, 104.5f, 20.5f,
												player.id, true);
		struct entity* pig_b = spawn_client_pig(106, 22.5f, 102.5f, 20.5f,
												player.id, false);
		step_pig_to_y(pig_a, &player, 102.5f, 2);
		/* Switch mount from Pig A to Pig B at y=102.5. */
		pig_a->data.monster.pig_ridden = false;
		pig_b->data.monster.pig_ridden = true;
		step_pig_to_y(pig_a, &player, 101.0f, 2);
		step_pig_to_y(pig_b, &player, 101.0f, 2);
		uint32_t delta = read_fall_cm() - before;
		printf("case 5 (switch mount mid-fall): got %u cm, want 0 cm\n",
			   (unsigned)delta);
		assert(delta == 0u);
		destroy_client_entity(105);
		destroy_client_entity(106);
	}

	/* Case 6: Local mode (remote_session == false) must NOT fire the client
	 * path (avoids double-crediting with local server GE_PIG_FELL_WITH_RIDER). */
	{
		gstate.remote_session = false;
		uint32_t before = read_fall_cm();
		struct entity* pig = spawn_client_pig(107, 20.5f, 104.5f, 20.5f,
											  player.id, true);
		step_pig_to_y(pig, &player, 103.5f, 2);
		step_pig_to_y(pig, &player, 102.5f, 2);
		step_pig_to_y(pig, &player, 101.5f, 2);
		step_pig_to_y(pig, &player, 101.0f, 2);
		uint32_t delta = read_fall_cm() - before;
		printf("case 6 (local mode no client fire): got %u cm, want 0 cm\n",
			   (unsigned)delta);
		assert(delta == 0u);
		destroy_client_entity(107);
	}

	gstate.players[0].local_player = NULL;
	gstate.players[0].achievement_epoch = 0;
	assert(achievements_unbind(0, 1u));
	assert(achievements_shutdown());
	dict_entity_clear(gstate.entities);
	world_destroy(&gstate.world);
	test_fixture_dir_cleanup(stats_dir);
	puts("PASS test_pig_fall_online");
	return 0;
}
