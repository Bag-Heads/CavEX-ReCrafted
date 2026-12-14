/*
	CREATIVE MODE (net-new addition, maintainer exception 2026-08-25;
	docs/creative_mode.md). Drives the real server damage funnel through
	server_local_damage_player_result / server_local_hurt_player /
	server_local_set_player_health / server_local_test_apply_player_hazards:

	  C1  creative ON: flat damage (the arrow/fall/fire/drowning/cactus/
	      explosion/suffocation path) is REJECTED -- health untouched, and
	      the false return means both damage callers roll back i-frame/armor;
	  C2  creative ON: healing still passes (and clamps at MAX);
	  C3  creative ON: a plain (non-void) direct health-decrease write via
	      the PUBLIC server_local_set_player_health is still rejected -- the
	      general damage API stays blocked in creative;
	  C4  creative OFF on the same fixture: the identical damage call lands
	      -- the DEFAULT (survival) path is byte-identical to before this
	      feature existed; the flag only ever adds early rejects;
	  C5  creative ON: mob melee (server_local_hurt_player) is rejected too
	      -- no health loss, no knockback velocity/pop applied;
	  C6  creative ON, maintainer ruling 2026-09-03 (supersedes phase-1's
	      "void included" wording): the ONE exception is the void kill
	      [740c583 Entity.onEntityUpdate: posY < -64 -> kill()] -- driven
	      through the real point-sampled hazard sweep
	      (server_local_test_apply_player_hazards) with the player below
	      VOID_KILL_Y, the ordinary 4-point living hit lands even though
	      creative_mode is still true;
	  C7  creative OFF (survival) equivalence: the identical below-VOID_KILL_Y
	      hazard sweep applies the same living hit in survival.

	The no-consume gates (block place snapshot/restore, bow arrow, egg/
	snowball, boat) live behind static RPC-pump paths that need a full world
	load to drive; they are covered by the Dolphin capture proof
	(creative-mode-*.png on :8099), not here.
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
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "entity/combat.h" // MONSTER_ZOMBIE / mob_melee_damage (C5's attacker)
#include "entity/entity.h" // struct entity (C5's synthetic attacker)
#include "entity/entity_fish.h"
#include "entity/entity_monster.h"
#include "entity/entity_wolf.h"
#include "entity/mob_motion.h"
#include "game/difficulty.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/inventory_logic.h"
#include "network/server_interface.h" /* MAX_PLAYER_HEALTH / VOID_KILL_Y (PLAYER x8 scale) */
#include "network/server_local.h"
#include "network/server_local_state.h" // full server state (split from server_local.h)
#include "network/server_world.h"
#include "platform/thread.h"
#include "support/test_fixture_dir.h"

void server_local_test_set_difficulty(int d);
void server_local_test_process_rpc(struct server_local* s,
								   struct server_rpc* call);

static volatile int drain_run = 1;
static void* drain_client(void* unused) {
	(void)unused;
	while(drain_run) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

int main(void) {
	blocks_init();
	items_init();
	assert(clin_init());
	assert(svin_init());

	struct thread drain;
	thread_create(&drain, drain_client, NULL, 64);

	struct server_local server;
	memset(&server, 0, sizeof(server));
	rand_gen_seed(&server.rand_src);
	server.player.health = MAX_PLAYER_HEALTH;
	server.player.has_pos = true;
	server.player.finished_loading = true;

	/* C1: creative rejects flat damage. damage_player_result returns
	 * "survived" (true here) with accepted=false -- the hit was never
	 * committed -- and health is untouched across repeated hits (the
	 * false return from set_player_health makes the caller roll back
	 * i-frame/armor state, so no i-frame drift either). */
	server.creative_mode = true;
	for(int i = 0; i < 3; i++) {
		bool accepted = true;
		/* 8 = half a heart in PLAYER x8 scale (legal damage is a multiple of
		 * HEALTH_PER_HEART/2 -- see server_local_apply_player_armor). */
		assert(server_local_damage_player_result(&server, 8, 0.0f, 0.0f,
												 &accepted));
		assert(!accepted);
		assert(server.player.health == MAX_PLAYER_HEALTH);
	}

	/* C2: healing (a non-decrease) still passes and clamps at MAX. */
	assert(server_local_set_player_health(&server, MAX_PLAYER_HEALTH + 5));
	assert(server.player.health == MAX_PLAYER_HEALTH);

	/* C3: a plain (non-void) direct health-decrease write through the PUBLIC
	 * API is rejected too -- creative blocks the general damage surface,
	 * not just the two wrapper functions above. */
	assert(!server_local_set_player_health(&server, 0));
	assert(server.player.health == MAX_PLAYER_HEALTH);

	/* C4: same fixture, creative OFF -> the identical call lands, accepted
	 * and survived (default survival path unchanged; zeroed armor gives
	 * unmitigated damage). */
	server.creative_mode = false;
	bool accepted = false;
	assert(server_local_damage_player_result(&server, 8, 0.0f, 0.0f,
											 &accepted));
	assert(accepted);
	assert(server.player.health == MAX_PLAYER_HEALTH - 8);
	server.player.health = MAX_PLAYER_HEALTH; // reset for the remaining cases
	server.creative_mode = true;

	/* C5: mob melee (server_local_hurt_player) is rejected in creative too --
	 * no health loss AND no knockback (the false return from
	 * set_player_health_ex makes hurt_player roll back i-frame state and
	 * return before ever reaching the knockback tail). */
	{
		struct entity attacker;
		memset(&attacker, 0, sizeof(attacker));
		attacker.data.monster.id = MONSTER_ZOMBIE; // 40 dmg [combat.h]
		attacker.pos[0] = server.player.x + 1.0f;
		attacker.pos[1] = (float)server.player.y;
		attacker.pos[2] = (float)server.player.z;
		double px = server.player.x, py = server.player.y, pz = server.player.z;
		float pvx = server.player.vel_x, pvz = server.player.vel_z;
		server_local_hurt_player(&server, &attacker);
		assert(server.player.health == MAX_PLAYER_HEALTH);
		assert(server.player.x == px && server.player.y == py
			   && server.player.z == pz);
		assert(server.player.vel_x == pvx && server.player.vel_z == pvz);
	}

	/* C6: the creative exception still uses Beta's LIVING override:
	 * Entity.onEntityUpdate's strict posY < -64 calls virtual kill(), while
	 * EntityLiving.kill calls attackEntityFrom(null, 4). The retained fallback
	 * decompile has these at Entity.java:228-251 and EntityLiving.java:815-818;
	 * independent mcp_spout 790e9eff agrees at 287-308 and 913-916. */
	server.player.hurt_resist_time = server.player.last_damage = 0;
	server.player.damage_remainder = 0;
	server.player.y = VOID_KILL_Y - 1.0;
	assert(server_local_test_apply_player_hazards(
		&server, false, false, false, false));
	assert(server.player.health == MAX_PLAYER_HEALTH - 2 * HEALTH_PER_HEART);
	short creative_void_health = server.player.health;
	assert(server_local_test_apply_player_hazards(
		&server, false, false, false, false));
	assert(server.player.health == creative_void_health);

	/* C7: survival equivalence for the same living void-damage path. Reset the
	 * resistance state so the identical raw four-point hit can land. */
	server.creative_mode = false;
	server.player.health = MAX_PLAYER_HEALTH;
	server.player.hurt_resist_time = server.player.last_damage = 0;
	server.player.damage_remainder = 0;
	server.player.y = VOID_KILL_Y - 1.0;
	assert(server_local_test_apply_player_hazards(
		&server, false, false, false, false));
	assert(server.player.health == MAX_PLAYER_HEALTH - 2 * HEALTH_PER_HEART);

	/* --- C8..C12: Peaceful mobs & undisturbed sleep in Creative mode --------
	 * Minimal superflat stone world at midnight (DIFFICULTY_NORMAL) matching
	 * test_sleep_spawn_golden so real performSleepSpawning and real
	 * server_tick_monster run end-to-end. */
	{
		char fixture[128];
		test_fixture_dir("test_creative_mode_env_tmp", fixture, sizeof(fixture));
		MKDIR(fixture);
		MKDIR(test_fixture_join(fixture, "/region"));
		remove(test_fixture_join(fixture, "/region/r.0.0.mcr"));
		remove(test_fixture_join(fixture, "/region/r.-1.0.mcr"));
		remove(test_fixture_join(fixture, "/region/r.0.-1.mcr"));
		remove(test_fixture_join(fixture, "/region/r.-1.-1.mcr"));

		string_t level;
		string_init_set_str(level, fixture);
		static struct server_local sw;
		memset(&sw, 0, sizeof(sw));
		server_world_create(&sw.worlds[0], level, WORLD_DIM_OVERWORLD, 4242, true);
		sw.worlds[0].session = &sw;
		sw.scheduled_tick_budget = 0;
		dict_entity_init(sw.entities);
		assert(inventory_create(&sw.player.inventory, &inventory_logic_player,
								&sw, &sw.player, INVENTORY_SIZE, 0, 0, 0));
		sw.player.active_inventory = &sw.player.inventory;
		for(int cx = -3; cx <= 2; cx++)
			for(int cz = -3; cz <= 2; cz++) {
				struct server_chunk* sc = NULL;
				assert(server_world_load_chunk(&sw.worlds[0], cx, cz, &sc) && sc);
			}
		const int Y = 70;
		for(int x = -32; x <= 32; x++)
			for(int z = -32; z <= 32; z++)
				server_world_set_block(&sw.worlds[0], x, Y - 1, z,
									   (struct block_data){.type = BLOCK_STONE});
		server_world_set_block(&sw.worlds[0], 0, Y, -1,
							   (struct block_data){.type = BLOCK_BED, .metadata = 0});
		server_world_set_block(&sw.worlds[0], 0, Y, 0,
							   (struct block_data){.type = BLOCK_BED, .metadata = 8});
		sw.player.has_pos = true;
		sw.player.finished_loading = true;
		sw.player.health = MAX_PLAYER_HEALTH;
		server_local_test_set_difficulty(DIFFICULTY_NORMAL);

		/* C8: Sleeping Creative player is NOT woken by non-void hits (melee
		 * or flat damage/arrow), while Survival sleeper IS woken. */
		sw.creative_mode = true;
		sw.world_time = 18000;
		server_local_begin_sleep(&sw, 0, Y, 0);
		sw.player.sleep_timer = 40;
		assert(sw.player.sleeping);
		{
			struct entity z;
			memset(&z, 0, sizeof(z));
			z.type = ENTITY_MONSTER;
			z.data.monster.id = MONSTER_ZOMBIE;
			z.pos[0] = (float)sw.player.x + 1.0f;
			z.pos[1] = (float)Y;
			z.pos[2] = (float)sw.player.z;
			server_local_hurt_player(&sw, &z);
			assert(sw.player.sleeping);
			assert(sw.player.sleep_timer == 40);
			assert(sw.player.health == MAX_PLAYER_HEALTH);
			bool acc = true;
			assert(server_local_damage_player_result(&sw, 8, 0.0f, 0.0f, &acc));
			assert(!acc);
			assert(sw.player.sleeping);
			assert(sw.player.sleep_timer == 40);
		}
		/* Void damage STILL wakes (and hurts) a sleeping Creative player. */
		{
			double saved_y = sw.player.y;
			sw.player.y = VOID_KILL_Y - 1.0;
			assert(server_local_test_apply_player_hazards(
				&sw, false, false, false, false));
			assert(!sw.player.sleeping);
			assert(sw.player.health == MAX_PLAYER_HEALTH - 2 * HEALTH_PER_HEART);
			sw.player.y = saved_y;
			sw.player.health = MAX_PLAYER_HEALTH;
			sw.player.hurt_resist_time = sw.player.last_damage = 0;
			sw.player.damage_remainder = 0;
		}
		/* Survival control: identical mob hit AND flat damage wake sleeper. */
		sw.creative_mode = false;
		server_local_begin_sleep(&sw, 0, Y, 0);
		sw.player.sleep_timer = 40;
		assert(sw.player.sleeping);
		{
			struct entity z;
			memset(&z, 0, sizeof(z));
			z.type = ENTITY_MONSTER;
			z.data.monster.id = MONSTER_ZOMBIE;
			z.pos[0] = (float)sw.player.x + 1.0f;
			z.pos[1] = (float)Y;
			z.pos[2] = (float)sw.player.z;
			server_local_hurt_player(&sw, &z);
			assert(!sw.player.sleeping);
		}
		sw.player.health = MAX_PLAYER_HEALTH;
		sw.player.hurt_resist_time = 0;
		server_local_begin_sleep(&sw, 0, Y, 0);
		sw.player.sleep_timer = 40;
		assert(sw.player.sleeping);
		{
			bool acc = false;
			assert(server_local_damage_player_result(&sw, 8, 0.0f, 0.0f, &acc));
			assert(acc);
			assert(!sw.player.sleeping);
		}
		sw.player.health = MAX_PLAYER_HEALTH;
		sw.player.hurt_resist_time = 0;

		/* C9: Exposed dark bed at midnight in Creative never runs
		 * performSleepSpawning (0 monsters, skips to dawn, sets bed spawn). */
		sw.creative_mode = true;
		for(uint32_t seed = 1; seed <= 25; seed++) {
			sw.world_time = 18000;
			sw.player.has_bed_spawn = false;
			server_local_begin_sleep(&sw, 0, Y, 0);
			sw.player.sleep_timer = 99;
			sw.rand_src.seed = seed * 7919u;
			sw.rand_src.has_next_gaussian = false;
			uint32_t seed_before = sw.rand_src.seed;
			server_local_sleep_tick(&sw);
			assert(dict_entity_size(sw.entities) == 0);
			assert(sw.rand_src.seed == seed_before);
			assert(sw.world_time == 24001);
			assert(!sw.player.sleeping);
			assert(sw.player.has_bed_spawn);
		}
		/* Survival control: at least one of those 25 seeds spawns a monster. */
		sw.creative_mode = false;
		int surv_spawns = 0;
		for(uint32_t seed = 1; seed <= 25; seed++) {
			dict_entity_it_t it;
			for(dict_entity_it(it, sw.entities); !dict_entity_end_p(it);
				dict_entity_next(it))
				free(dict_entity_ref(it)->value);
			dict_entity_reset(sw.entities);
			sw.world_time = 18000;
			sw.player.has_bed_spawn = false;
			server_local_begin_sleep(&sw, 0, Y, 0);
			sw.player.sleep_timer = 99;
			sw.rand_src.seed = seed * 7919u;
			sw.rand_src.has_next_gaussian = false;
			server_local_sleep_tick(&sw);
			if(dict_entity_size(sw.entities) > 0) {
				surv_spawns++;
				break;
			}
		}
		assert(surv_spawns > 0);
		{
			dict_entity_it_t it;
			for(dict_entity_it(it, sw.entities); !dict_entity_end_p(it);
				dict_entity_next(it))
				free(dict_entity_ref(it)->value);
			dict_entity_reset(sw.entities);
		}

		/* C10: Hostile mobs stay peaceful in Creative (Zombie, Skeleton,
		 * Creeper, Spider, Ghast, Slime, pre-angry Pig Zombie & Wild Wolf):
		 * no aggro, no arrows, no fireballs, no fuse; pre-existing anger clears. */
		sw.player.x = 0.5;
		sw.player.y = (double)Y + PLAYER_EYE_HEIGHT;
		sw.player.z = 0.5;
		sw.player.sleeping = false;
		sw.world_time = 18000;

		sw.creative_mode = true;
		struct entity* z = calloc(1, sizeof(*z));
		struct entity* sk = calloc(1, sizeof(*sk));
		struct entity* cr = calloc(1, sizeof(*cr));
		struct entity* sp = calloc(1, sizeof(*sp));
		struct entity* gh = calloc(1, sizeof(*gh));
		struct entity* sl = calloc(1, sizeof(*sl));
		struct entity* pz0 = calloc(1, sizeof(*pz0));
		struct entity* aw = calloc(1, sizeof(*aw));
		assert(z && sk && cr && sp && gh && sl && pz0 && aw);
		entity_monster(101, z, true, &sw.worlds[0], MONSTER_ZOMBIE);
		entity_monster(102, sk, true, &sw.worlds[0], MONSTER_SKELETON);
		entity_monster(103, cr, true, &sw.worlds[0], MONSTER_CREEPER);
		entity_monster(104, gh, true, &sw.worlds[0], MONSTER_GHAST);
		entity_monster(105, sl, true, &sw.worlds[0], MONSTER_SLIME_BIG);
		entity_monster(106, sp, true, &sw.worlds[0], MONSTER_SPIDER);
		entity_monster(107, pz0, true, &sw.worlds[0], MONSTER_PIG_ZOMBIE);
		entity_monster(108, aw, true, &sw.worlds[0], MONSTER_WOLF);
		mob_motion_seed(z,   &z->data.monster.motion_d,    3.5, (double)Y,       0.5, 0, 0, 0);
		mob_motion_seed(sk,  &sk->data.monster.motion_d,  -4.5, (double)Y,       0.5, 0, 0, 0);
		mob_motion_seed(cr,  &cr->data.monster.motion_d,   0.5, (double)Y,       2.0, 0, 0, 0);
		mob_motion_seed(gh,  &gh->data.monster.motion_d,   0.5, (double)Y + 8.0, -10.0, 0, 0, 0);
		mob_motion_seed(sl,  &sl->data.monster.motion_d,   1.2, (double)Y,       0.5, 0, 0, 0);
		mob_motion_seed(sp,  &sp->data.monster.motion_d,   0.5, (double)Y,      -3.5, 0, 0, 0);
		mob_motion_seed(pz0, &pz0->data.monster.motion_d,  4.5, (double)Y,       3.5, 0, 0, 0);
		mob_motion_seed(aw,  &aw->data.monster.motion_d,  -3.5, (double)Y,       3.5, 0, 0, 0);
		/* Pre-arm creeper, pig zombie, and wild wolf to verify Creative clears them. */
		cr->data.monster.aggro_time = 60;
		cr->data.monster.fuse = 10;
		cr->data.monster.creeper_state = 1;
		pz0->data.monster.anger_level = 500;
		pz0->data.monster.anger_sound_delay = 10;
		pz0->data.monster.aggro_time = 60;
		wolf_flag_set(&aw->data.monster.wolf_flags, WOLF_FLAG_ANGRY, true);
		aw->data.monster.wolf_target_id = 0;
		aw->data.monster.aggro_time = 60;
		dict_entity_set_at(sw.entities, z->id, z);
		dict_entity_set_at(sw.entities, sk->id, sk);
		dict_entity_set_at(sw.entities, cr->id, cr);
		dict_entity_set_at(sw.entities, gh->id, gh);
		dict_entity_set_at(sw.entities, sl->id, sl);
		dict_entity_set_at(sw.entities, sp->id, sp);
		dict_entity_set_at(sw.entities, pz0->id, pz0);
		dict_entity_set_at(sw.entities, aw->id, aw);
		for(int t = 0; t < 40; t++) {
			z->tick_server(z, &sw);
			sk->tick_server(sk, &sw);
			cr->tick_server(cr, &sw);
			gh->tick_server(gh, &sw);
			sl->tick_server(sl, &sw);
			sp->tick_server(sp, &sw);
			pz0->tick_server(pz0, &sw);
			aw->tick_server(aw, &sw);
		}
		assert(z->data.monster.aggro_time == 0 && z->ai_state == AI_IDLE);
		assert(sk->data.monster.aggro_time == 0 && sk->ai_state == AI_IDLE);
		assert(cr->data.monster.aggro_time == 0 && cr->data.monster.fuse == -1
			   && cr->data.monster.creeper_state == -1);
		assert(gh->data.monster.ghast_attack_counter <= 0
			   && !gh->data.monster.ghast_attacking);
		assert(sl->data.monster.aggro_time == 0);
		assert(sp->data.monster.aggro_time == 0 && sp->ai_state == AI_IDLE);
		assert(pz0->data.monster.anger_level == 0
			   && pz0->data.monster.anger_sound_delay == 0
			   && pz0->data.monster.aggro_time == 0);
		assert(!wolf_flag_get(aw->data.monster.wolf_flags, WOLF_FLAG_ANGRY)
			   && aw->data.monster.wolf_target_id == UINT32_MAX
			   && aw->data.monster.aggro_time == 0);
		/* No arrows or fireballs queued/spawned in Creative. */
		assert(sw.pending_arrow_count == 0);
		assert(dict_entity_size(sw.entities) == 8);

		/* Survival control on same mobs: zombie, spider, and skeleton acquire & shoot. */
		sw.creative_mode = false;
		mob_motion_seed(z,  &z->data.monster.motion_d,   3.5, (double)Y,  0.5, 0, 0, 0);
		mob_motion_seed(sk, &sk->data.monster.motion_d, -4.5, (double)Y,  0.5, 0, 0, 0);
		mob_motion_seed(sp, &sp->data.monster.motion_d,  0.5, (double)Y, -3.5, 0, 0, 0);
		sk->ai_timer = 0.0f;
		for(int t = 0; t < 5; t++) {
			z->tick_server(z, &sw);
			sk->tick_server(sk, &sw);
			sp->tick_server(sp, &sw);
		}
		assert(z->data.monster.aggro_time > 0);
		assert(sk->data.monster.aggro_time > 0);
		assert(sp->data.monster.aggro_time > 0);
		assert(sw.pending_arrow_count > 0 || dict_entity_size(sw.entities) > 8);

		/* C11: Pig Zombie pack anger & Wild Wolf retaliation suppressed in Creative. */
		{
			dict_entity_it_t it;
			for(dict_entity_it(it, sw.entities); !dict_entity_end_p(it);
				dict_entity_next(it))
				free(dict_entity_ref(it)->value);
			dict_entity_reset(sw.entities);
		}
		sw.creative_mode = true;
		struct entity* pz1 = calloc(1, sizeof(*pz1));
		struct entity* pz2 = calloc(1, sizeof(*pz2));
		struct entity* w1 = calloc(1, sizeof(*w1));
		struct entity* w2 = calloc(1, sizeof(*w2));
		assert(pz1 && pz2 && w1 && w2);
		entity_monster(201, pz1, true, &sw.worlds[0], MONSTER_PIG_ZOMBIE);
		entity_monster(202, pz2, true, &sw.worlds[0], MONSTER_PIG_ZOMBIE);
		entity_monster(203, w1, true, &sw.worlds[0], MONSTER_WOLF);
		entity_monster(204, w2, true, &sw.worlds[0], MONSTER_WOLF);
		pz1->pos[0] = 3.0f; pz1->pos[1] = (float)Y; pz1->pos[2] = 0.5f;
		pz2->pos[0] = 6.0f; pz2->pos[1] = (float)Y; pz2->pos[2] = 0.5f;
		w1->pos[0] = -3.0f; w1->pos[1] = (float)Y;  w1->pos[2] = 0.5f;
		w2->pos[0] = -5.0f; w2->pos[1] = (float)Y;  w2->pos[2] = 0.5f;
		dict_entity_set_at(sw.entities, pz1->id, pz1);
		dict_entity_set_at(sw.entities, pz2->id, pz2);
		dict_entity_set_at(sw.entities, w1->id, w1);
		dict_entity_set_at(sw.entities, w2->id, w2);

		server_local_pig_zombie_pack_anger(&sw, pz1, ACTOR_IDENT_HOST);
		assert(pz1->data.monster.anger_level == 0 && pz1->data.monster.aggro_time == 0);
		assert(pz2->data.monster.anger_level == 0 && pz2->data.monster.aggro_time == 0);

		(void)entity_wolf_attack_from(w1, &sw, 2, 0, true, false, false, ACTOR_IDENT_HOST);
		assert(!wolf_flag_get(w1->data.monster.wolf_flags, WOLF_FLAG_ANGRY));
		assert(w1->data.monster.wolf_target_id == UINT32_MAX);
		assert(!wolf_flag_get(w2->data.monster.wolf_flags, WOLF_FLAG_ANGRY));
		assert(w2->data.monster.wolf_target_id == UINT32_MAX);

		/* Non-player mob attacker on a wolf STILL triggers wolf retaliation in Creative. */
		w1->data.monster.hurt_resist_time = 0;
		(void)entity_wolf_attack_from(w1, &sw, 2, 999, false, false, false, ACTOR_IDENT_HOST);
		assert(w2->data.monster.wolf_target_id == 999 && w2->data.monster.aggro_time > 0);
		w2->data.monster.wolf_target_id = UINT32_MAX;
		w2->data.monster.aggro_time = 0;

		/* Direct player melee, arrow, egg, and fishing-bobber hits on a hostile
		 * mob do NOT arm aggro_time in Creative, and DO arm it in Survival. */
		struct entity* zret = calloc(1, sizeof(*zret));
		assert(zret);
		entity_monster(210, zret, true, &sw.worlds[0], MONSTER_ZOMBIE);
		mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
		dict_entity_set_at(sw.entities, zret->id, zret);
		/* Melee (SRPC_ENTITY_ATTACK) */
		{
			struct server_rpc atk = {.type = SRPC_ENTITY_ATTACK,
									 .payload.entity_attack.entity_id = zret->id};
			server_local_test_process_rpc(&sw, &atk);
			assert(zret->data.monster.aggro_time == 0);
		}
		/* Player arrow */
		{
			zret->data.monster.hurt_resist_time = 0;
			mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
			struct entity arr;
			memset(&arr, 0, sizeof(arr));
			entity_arrow(211, &arr, true, &sw.worlds[0], 0, ITEM_ARROW, 4, true);
			arr.pos[0] = 1.9f; arr.pos[1] = (float)Y + 0.9f; arr.pos[2] = 0.5f;
			arr.vel[0] = 1.2f; arr.vel[1] = 0.0f; arr.vel[2] = 0.0f;
			(void)arr.tick_server(&arr, &sw);
			assert(zret->data.monster.aggro_time == 0);
		}
		/* Player egg */
		{
			zret->data.monster.hurt_resist_time = 0;
			mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
			struct entity egg;
			memset(&egg, 0, sizeof(egg));
			entity_egg(212, &egg, true, &sw.worlds[0], 0);
			egg.pos[0] = 1.9f; egg.pos[1] = (float)Y + 0.9f; egg.pos[2] = 0.5f;
			egg.vel[0] = 1.2f; egg.vel[1] = 0.0f; egg.vel[2] = 0.0f;
			(void)egg.tick_server(&egg, &sw);
			assert(zret->data.monster.aggro_time == 0);
		}
		/* Player fishing bobber (hold a rod so the hook stays live & latches!) */
		{
			inventory_set_slot(&sw.player.inventory, INVENTORY_SLOT_HOTBAR,
							   (struct item_data){.id = ITEM_FISHING_ROD, .count = 1});
			zret->data.monster.hurt_resist_time = 0;
			mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
			struct entity bob;
			memset(&bob, 0, sizeof(bob));
			entity_fish(213, &bob, true, &sw.worlds[0]);
			bob.pos[0] = 1.9f; bob.pos[1] = (float)Y + 0.9f; bob.pos[2] = 0.5f;
			bob.vel[0] = 1.2f; bob.vel[1] = 0.0f; bob.vel[2] = 0.0f;
			(void)bob.tick_server(&bob, &sw);
			assert(bob.data.fish.bobber_hooked && bob.data.fish.bobber_id == zret->id);
			assert(zret->data.monster.aggro_time == 0);
		}

		/* Survival controls: melee, arrow, egg, bobber, pig zombie & wolf DO retaliate. */
		sw.creative_mode = false;
		zret->health = 100;
		zret->data.monster.hurt_resist_time = 0;
		mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
		{
			struct server_rpc atk = {.type = SRPC_ENTITY_ATTACK,
									 .payload.entity_attack.entity_id = zret->id};
			server_local_test_process_rpc(&sw, &atk);
			assert(zret->data.monster.aggro_time > 0);
		}
		zret->data.monster.aggro_time = 0;
		zret->data.monster.hurt_resist_time = 0;
		mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
		{
			struct entity arr;
			memset(&arr, 0, sizeof(arr));
			entity_arrow(214, &arr, true, &sw.worlds[0], 0, ITEM_ARROW, 4, true);
			arr.pos[0] = 1.9f; arr.pos[1] = (float)Y + 0.9f; arr.pos[2] = 0.5f;
			arr.vel[0] = 1.2f; arr.vel[1] = 0.0f; arr.vel[2] = 0.0f;
			(void)arr.tick_server(&arr, &sw);
			assert(zret->data.monster.aggro_time > 0);
		}
		zret->data.monster.aggro_time = 0;
		zret->data.monster.hurt_resist_time = 0;
		mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
		{
			struct entity egg;
			memset(&egg, 0, sizeof(egg));
			entity_egg(215, &egg, true, &sw.worlds[0], 0);
			egg.pos[0] = 1.9f; egg.pos[1] = (float)Y + 0.9f; egg.pos[2] = 0.5f;
			egg.vel[0] = 1.2f; egg.vel[1] = 0.0f; egg.vel[2] = 0.0f;
			(void)egg.tick_server(&egg, &sw);
			assert(zret->data.monster.aggro_time > 0);
		}
		zret->data.monster.aggro_time = 0;
		zret->data.monster.hurt_resist_time = 0;
		mob_motion_seed(zret, &zret->data.monster.motion_d, 2.5, (double)Y, 0.5, 0, 0, 0);
		{
			struct entity bob;
			memset(&bob, 0, sizeof(bob));
			entity_fish(216, &bob, true, &sw.worlds[0]);
			bob.pos[0] = 1.9f; bob.pos[1] = (float)Y + 0.9f; bob.pos[2] = 0.5f;
			bob.vel[0] = 1.2f; bob.vel[1] = 0.0f; bob.vel[2] = 0.0f;
			(void)bob.tick_server(&bob, &sw);
			assert(bob.data.fish.bobber_hooked && bob.data.fish.bobber_id == zret->id);
			assert(zret->data.monster.aggro_time > 0);
		}
		server_local_pig_zombie_pack_anger(&sw, pz1, ACTOR_IDENT_HOST);
		assert(pz1->data.monster.anger_level >= 400 && pz1->data.monster.aggro_time > 0);
		assert(pz2->data.monster.anger_level >= 400 && pz2->data.monster.aggro_time > 0);
		w1->data.monster.hurt_resist_time = 0;
		(void)entity_wolf_attack_from(w1, &sw, 2, 0, true, false, false, ACTOR_IDENT_HOST);
		assert(wolf_flag_get(w1->data.monster.wolf_flags, WOLF_FLAG_ANGRY));
		assert(wolf_flag_get(w2->data.monster.wolf_flags, WOLF_FLAG_ANGRY));

		/* C12: Tamed wolf STILL follows its Creative owner. */
		sw.creative_mode = true;
		struct entity* pet = calloc(1, sizeof(*pet));
		assert(pet);
		entity_monster(205, pet, true, &sw.worlds[0], MONSTER_WOLF);
		mob_motion_seed(pet, &pet->data.monster.motion_d, 8.5, (double)Y, 0.5, 0, 0, 0);
		wolf_flag_set(&pet->data.monster.wolf_flags, WOLF_FLAG_TAMED, true);
		snprintf(pet->data.monster.wolf_owner,
				 sizeof(pet->data.monster.wolf_owner), "%s",
				 WOLF_LOCAL_PLAYER_NAME);
		dict_entity_set_at(sw.entities, pet->id, pet);
		pet->tick_server(pet, &sw);
		assert(pet->data.monster.wolf_target_id == 0);
		assert(pet->data.monster.aggro_time > 0);

		{
			dict_entity_it_t it;
			for(dict_entity_it(it, sw.entities); !dict_entity_end_p(it);
				dict_entity_next(it))
				free(dict_entity_ref(it)->value);
			dict_entity_clear(sw.entities);
		}
		inventory_destroy(&sw.player.inventory, &sw.player);
		server_world_destroy(&sw.worlds[0]);
		string_clear(level);
		test_fixture_dir_cleanup(fixture);
	}

	drain_run = 0;
	thread_join(&drain);
	printf("test_creative_mode_env: PASS\n");
	return 0;
}
