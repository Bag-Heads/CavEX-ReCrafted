/* Copyright (c) 2026 CaveWii_v2 contributors
 * PR-ACH-MONSTER: the server producers for "Monster Hunter" (killEnemy) and
 * "When Pigs Fly" (flyPig), for BOTH local owners (host slot 0, split guest
 * slot 1), through the production request handlers and the production entity
 * tick. Commit 22be5015b left both with no producer: GE_KILLED and
 * GE_PIG_FELL_WITH_RIDER were never emitted, so neither could unlock.
 *
 * Beta 1.7.3 (McBetaCpp/srcorigjava):
 *   EntityLiving.attackEntityFrom:283-356 -- at health <= 0 it calls
 *       onDeath(entity), reached once: a body already at health <= 0 returns
 *       false at the top;
 *   EntityLiving.onDeath:396-405 -- addToPlayerScore + onKillEntity(attacker);
 *   EntityPlayer.onKillEntity:907-913 -- killEnemy for an EntityMob victim
 *       (the consumer's mob_is_hostile_for_kill_enemy decides that);
 *   EntityPig.fall:109-116 -- the inherited fall, then a fall over 5
 *       with a player riding -> flyPig;
 *   Entity.updateFallState:534-548 -- fall(fallDistance) on the landing move.
 *
 * RED before the fix: no GE_KILLED / GE_PIG_FELL_WITH_RIDER is ever observed
 * (the first expect_one() fails). */
#include "support/owner_swap_harness.h"
#include "game/achievements/achievements.h"
#include "game/achievements/game_event.h"
#include "network/server_local_guest.h"
#include "entity/mob_motion.h"

static unsigned kills, pig_falls;
static struct game_event last_kill, last_pig;

void __real_game_event_emit(const struct game_event*);
void __wrap_game_event_emit(const struct game_event* ev) {
	if(ev->kind == GE_KILLED) {
		kills++;
		last_kill = *ev;
	} else if(ev->kind == GE_PIG_FELL_WITH_RIDER) {
		pig_falls++;
		last_pig = *ev;
	}
	__real_game_event_emit(ev);
}
void __wrap_input_pointer_enable(bool enabled) { (void)enabled; }

static uint64_t epoch_of(struct server_local* s, unsigned owner) {
	return server_local_achievement_epoch(s,
		owner ? s->guest_actor : &s->player);
}

/* A zombie one hit from death, in reach and in sight of `p`. */
static struct entity* weak_zombie_near(struct server_local* s,
	struct server_player* p) {
	struct entity* z = server_local_spawn_monster_at_w(&s->worlds[0],
		(vec3) {(float)p->x + 1.5F, 4.0F, (float)p->z}, MONSTER_ZOMBIE);
	assert(z);
	z->health = 1;
	return z;
}

static void attack(struct server_local* s, unsigned owner, uint32_t id) {
	struct server_rpc call = {.type = SRPC_ENTITY_ATTACK,
		.payload.entity_attack.entity_id = id};
	if(owner)
		assert(guest_send(s, &call));
	else
		host_send(s, &call);
}

static void test_kill(struct server_local* s, unsigned owner) {
	struct server_player* p = owner ? s->guest_actor : &s->player;
	assert(epoch_of(s, owner) != 0);
	struct entity* z = weak_zombie_near(s, p);
	uint32_t id = z->id;
	kills = 0;
	attack(s, owner, id);
	assert(z->health <= 0 && "the hit must be lethal for this case to mean anything");
	printf("kill owner=%u kills=%u\n", owner, kills);
	assert(kills == 1); /* RED before PR-ACH-MONSTER: 0 */
	assert(last_kill.authority == GE_AUTH_SERVER);
	assert(last_kill.sub == MONSTER_ZOMBIE);
	assert(last_kill.who.slot == owner);
	assert(last_kill.who.generation == epoch_of(s, owner));
	/* A second hit on the corpse: Beta returns false before onDeath. */
	struct entity** still = dict_entity_get(s->entities, id);
	if(still && *still)
		attack(s, owner, id);
	assert(kills == 1);
}

/* Ride a saddled pig through the production SRPC_ENTITY_USE, lift it, and let
 * the production entity tick drop it `height` blocks. */
static void test_pig_fall(struct server_local* s, unsigned owner, float height,
	bool expect) {
	struct server_player* p = owner ? s->guest_actor : &s->player;
	struct entity* pig = server_local_spawn_monster_at_w(&s->worlds[0],
		(vec3) {(float)p->x + 1.0F, 4.0F, (float)p->z}, MONSTER_PIG);
	assert(pig);
	pig->data.monster.saddled = true;
	struct server_rpc use = {.type = SRPC_ENTITY_USE,
		.payload.entity_use.entity_id = pig->id};
	if(owner)
		assert(guest_send(s, &use));
	else
		host_send(s, &use);
	assert(pig->data.monster.pig_ridden && "production mount failed");
	pig_falls = 0;
	s->paused = false;
	mob_motion_set_position(pig, &pig->data.monster.motion_d,
		pig->data.monster.motion_d.pos[0], 4.0 + height,
		pig->data.monster.motion_d.pos[2]);
	pig->on_ground = false;
	pig->data.monster.fall_distance = 0.0F;
	for(int t = 0; t < 80 && !pig->on_ground; t++)
		tick(s);
	for(int t = 0; t < 2; t++)
		tick(s);
	s->paused = true;
	printf("pig owner=%u height=%.1f falls=%u f=%.3f\n", owner, height,
		   pig_falls, pig_falls ? last_pig.u.fall.f : 0.0F);
	if(!expect) {
		/* STATS-PARITY r2: a landing from 2.0F is a fact for the rider's
		 * fallOneCm (Entity.fall:528-530 -> EntityPlayer.fall:783-785), so
		 * the 4-block fall now emits ONE event -- with f <= 5, which the
		 * consumer's flyPig test (EntityPig.java:73) does not award. */
		assert(pig_falls == 1);
		assert(!(last_pig.u.fall.f > 5.0F));
		assert(last_pig.who.slot == owner);
	} else {
		assert(pig_falls == 1); /* RED before PR-ACH-MONSTER: 0 */
		assert(last_pig.authority == GE_AUTH_SERVER);
		assert(last_pig.u.fall.f > 5.0F);
		assert(last_pig.who.slot == owner);
		assert(last_pig.who.generation == epoch_of(s, owner));
	}
	/* Leave the pig: the same production toggle dismounts. */
	struct entity** alive = dict_entity_get(s->entities, pig->id);
	if(alive && *alive && (*alive)->data.monster.pig_ridden) {
		if(owner)
			(void)guest_send(s, &use);
		else
			host_send(s, &use);
	}
}

static char stats_dir[128];

int main(void) {
	/* The producer epochs come from the consumer's session counter, so the
	 * module is live exactly as in the game (test_achievement_producers). */
	test_fixture_dir("test_achievement_kill_pig_producers", stats_dir,
					 sizeof(stats_dir));
#ifdef _WIN32
	(void)_mkdir(stats_dir);
#else
	(void)mkdir(stats_dir, 0755);
#endif
	assert(achievements_init(stats_dir));
	assert(achievements_set_profiles("killpig1", "killpig2"));
	harness_init();
	struct server_local* s = admitted_fixture();
	achievements_tick();
	test_kill(s, 0);
	test_kill(s, 1);
	puts("PASS Monster Hunter producer: lethal melee hit -> one GE_KILLED for "
		 "the attacking owner (host and guest)");
	test_pig_fall(s, 0, 4.0F, false);
	test_pig_fall(s, 0, 8.0F, true);
	test_pig_fall(s, 1, 8.0F, true);
	puts("PASS When Pigs Fly producer: ridden pig landing > 5 blocks -> one "
		 "GE_PIG_FELL_WITH_RIDER for its rider (host and guest); 4 blocks: one fact, f <= 5 (no flyPig)");
	assert(achievements_shutdown());
	teardown(s);
	test_fixture_dir_cleanup(stats_dir);
	return harness_result("test_achievement_kill_pig_producers", "all");
}
