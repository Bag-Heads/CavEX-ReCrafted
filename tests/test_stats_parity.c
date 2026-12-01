/* Copyright (c) 2026 CaveWii_v2 contributors
 * STATS-PARITY (maintainer ruling 2026-11-28 "A"): the walk / swim / dive /
 * climb / fly / fall distance, jump, play-time and mineBlock statistics are
 * counted the way Beta 1.7.3 counts them, through the PRODUCTION producers:
 * the local player's own walk (entity_local_player_walk_owned / the host
 * entity tick) and the server's SRPC_BLOCK_DIG harvest, into the real
 * achievements consumer. Before this card the consumer rules existed
 * (achievements.c) but no producer emitted GE_MOVED / GE_FELL / GE_JUMPED /
 * GE_TICK / GE_BLOCK_HARVESTED, so every one of these counters stayed 0.
 *
 * Beta 1.7.3 (mcb173-retromcp minecraft/src/net/minecraft/src):
 *   EntityPlayer.onUpdate:120          addStat(minutesPlayedStat, 1) per tick
 *   EntityPlayer.jump:717-720          addStat(jumpStat, 1) per jump()
 *   EntityLiving.onLivingUpdate:629-636 jump() only from the ground
 *   EntityPlayer.moveEntityWithHeading:722-728 + addMovementStat:730-760
 *       dive (eye in water) 3-D float chain, swim (isInWater) / walk
 *       (onGround) horizontal float chain if > 0, climb (isOnLadder, dy > 0)
 *       (int)Math.round(dy * 100D), fly horizontal float chain if > 25
 *   EntityPlayer.fall:783-789          fallOneCm if f >= 2.0F,
 *       (int)Math.round((double)f * 100D)
 *   Entity.updateFallState:505-514     landing passes the distance gathered
 *       BEFORE this move; airborne adds -dy only while dy < 0
 *   Entity.onEntityUpdate:167-194 / EntityLiving.moveEntityWithHeading:517
 *       water and ladder zero fallDistance
 *   Block.harvestBlock:521-524 via PlayerControllerSP.sendBlockRemoved:22-41
 *       mineBlock[id] + 1 only when removed AND canHarvestBlock
 *       (InventoryPlayer.canHarvestBlock:270-277: stone needs a pickaxe).
 *
 * The expected centimetres are recomputed HERE from the observed per-tick
 * displacements with Java's own float/double chains, written independently
 * of source/game/stats/stats_beta.c.
 *
 * RED on baf7134b7: every counter delta below is 0 (first failing check is
 * "walk: walkOneCm"). */
#include "support/owner_swap_harness.h"
#include "entity/entity.h"
#include "game/achievements/achievements.h"
#include "game/achievements/achievements_state.h"
#include "game/achievements/game_event.h"
#include "world.h"
#include "entity/mob_motion.h"

/* ---- event capture (who observed it, for which owner) ------------------- */
static unsigned ev_count[GE_KIND_COUNT];
static struct game_event ev_last[GE_KIND_COUNT];
void __real_game_event_emit(const struct game_event*);
void __wrap_game_event_emit(const struct game_event* ev) {
	if(ev->kind < GE_KIND_COUNT) {
		ev_count[ev->kind]++;
		ev_last[ev->kind] = *ev;
	}
	__real_game_event_emit(ev);
}
void __wrap_input_pointer_enable(bool enabled) { (void)enabled; }

/* ---- Java's arithmetic, independent of stats_beta.c --------------------- */
static int32_t java_round_float(float v) { return (int32_t)floorf(v + 0.5F); }
static int32_t java_round_double(double v) { return (int32_t)(int64_t)floor(v + 0.5); }
/* Math.round(MathHelper.sqrt_double(d) * 100.0F): sqrt_double returns
 * (float)Math.sqrt(d) [MathHelper.java:18-20]. */
static int32_t beta_cm(double sq) { return java_round_float((float)sqrt(sq) * 100.0F); }

/* ---- counters ------------------------------------------------------------ */
static uint32_t general(unsigned slot, uint32_t id) {
	const struct stats_profile* p = achievements_debug_profile((uint8_t)slot);
	assert(p);
	int i = stat_general_index(id);
	assert(i >= 0);
	return stats_counter_total(&p->general[i]);
}
static uint32_t mined(unsigned slot, unsigned block) {
	const struct stats_profile* p = achievements_debug_profile((uint8_t)slot);
	assert(p);
	return stats_counter_total(&p->mine[block]);
}
enum { S_TIME = 1100, S_WALK = 2000, S_SWIM = 2001, S_FALL = 2002,
	S_CLIMB = 2003, S_FLY = 2004, S_DIVE = 2005, S_CART = 2006, S_BOAT = 2007,
	S_PIG = 2008, S_JUMP = 2010 };
static const uint32_t s_ids[] = {S_TIME, S_WALK, S_SWIM, S_FALL, S_CLIMB,
	S_FLY, S_DIVE, S_CART, S_BOAT, S_PIG, S_JUMP};
#define NIDS (sizeof(s_ids) / sizeof(*s_ids))
struct snap { uint32_t v[NIDS]; };
static struct snap snap_of(unsigned slot) {
	achievements_tick(); /* apply everything emitted so far first */
	struct snap s;
	for(unsigned i = 0; i < NIDS; i++) s.v[i] = general(slot, s_ids[i]);
	return s;
}
static uint32_t delta(const struct snap* a, const struct snap* b, uint32_t id) {
	for(unsigned i = 0; i < NIDS; i++)
		if(s_ids[i] == id) return b->v[i] - a->v[i];
	assert(0);
	return 0;
}
static void expect(const char* what, uint32_t got, uint32_t want) {
	printf("  %-34s got %u want %u\n", what, got, want);
	check(got == want, what);
}

/* ---- the client walker ---------------------------------------------------- */
static void cfill(int x0, int x1, int y0, int y1, int z0, int z1, uint8_t type,
	uint8_t meta) {
	for(int x = x0; x <= x1; x++)
		for(int y = y0; y <= y1; y++)
			for(int z = z0; z <= z1; z++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data) {.type = type, .metadata = meta}, false);
}
/* Expected counters, accumulated tick by tick from what the body did. */
struct expect_acc { uint32_t walk, swim, dive, climb, fly, fall, ticks; float f; };
static unsigned s_walker_id = 9001;

static void walker_place(struct entity* e, float x, float feet, float z) {
	memset(e, 0, sizeof *e);
	entity_local_player(s_walker_id++, e, &gstate.world);
	e->pos[0] = x;
	e->pos[1] = feet + 1.62F;
	e->pos[2] = z;
	e->data.local_player.capture_input = true;
}

/* One production walk tick for `slot`; the expectation follows Beta's
 * addMovementStat / updateFallState with the classification the setup makes
 * known (`water`: the body box is in water, `eye`: the eye is too, `ladder`:
 * the post-move feet cell is a ladder). */
static void wstep(struct entity* e, unsigned slot, bool fwd, bool jump,
	bool water, bool eye, bool ladder, struct expect_acc* x) {
	struct input_player_frame f = {.connected = true};
	f.down[IB_FORWARD] = fwd;
	f.down[IB_JUMP] = jump;
	double p0[3] = {e->pos[0], e->pos[1], e->pos[2]};
	assert(!entity_local_player_walk_owned(e, &gstate.players[slot], &f));
	double dx = (double)e->pos[0] - p0[0], dy = (double)e->pos[1] - p0[1],
		dz = (double)e->pos[2] - p0[2];
	x->ticks++;
	/* Entity.onEntityUpdate:194: water zeroes the fall before the move. */
	if(water) x->f = 0.0F;
	if(ladder) x->f = 0.0F; /* EntityLiving:517 (the setups keep the pre-
							 * and post-move ladder cell the same) */
	/* Entity.updateFallState:505-514 */
	if(e->on_ground) {
		if(x->f > 0.0F) {
			if(x->f >= 2.0F) x->fall += (uint32_t)java_round_double((double)x->f * 100.0);
			x->f = 0.0F;
		}
	} else if(dy < 0.0) {
		x->f = (float)((double)x->f - dy);
	}
	/* EntityPlayer.addMovementStat:730-760 */
	int32_t h = beta_cm(dx * dx + dz * dz);
	if(eye) {
		int32_t d3 = beta_cm(dx * dx + dy * dy + dz * dz);
		if(d3 > 0) x->dive += (uint32_t)d3;
	} else if(water) {
		if(h > 0) x->swim += (uint32_t)h;
	} else if(ladder) {
		if(dy > 0.0) x->climb += (uint32_t)java_round_double(dy * 100.0);
	} else if(e->on_ground) {
		if(h > 0) x->walk += (uint32_t)h;
	} else if(h > 25) {
		x->fly += (uint32_t)h;
	}
}
static void settle(struct entity* e, unsigned slot, struct expect_acc* x) {
	for(int t = 0; t < 4; t++) wstep(e, slot, false, false, false, false, false, x);
	assert(e->on_ground);
}
static void compare(const char* name, unsigned slot, const struct snap* a,
	const struct expect_acc* x) {
	achievements_tick();
	struct snap b = snap_of(slot);
	char label[64];
#define CMP(id, field) snprintf(label, sizeof label, "%s: " #id, name); \
	expect(label, delta(a, &b, id), x->field)
	CMP(S_WALK, walk); CMP(S_SWIM, swim); CMP(S_DIVE, dive);
	CMP(S_CLIMB, climb); CMP(S_FLY, fly); CMP(S_FALL, fall);
	CMP(S_TIME, ticks);
#undef CMP
}

/* Walk 20 ticks forward on stone: walkOneCm is the sum of Beta's rounded
 * per-tick horizontal centimetres. */
static void case_walk(unsigned slot) {
	cfill(200, 216, 100, 100, 190, 230, BLOCK_STONE, 0);
	struct entity e;
	walker_place(&e, 208.5F, 101.0F, 200.5F);
	struct expect_acc x = {0};
	settle(&e, slot, &x);
	struct snap a = snap_of(slot), other = snap_of(slot ^ 1u);
	x = (struct expect_acc) {0};
	unsigned moved_before = ev_count[GE_MOVED];
	double z0 = e.pos[2];
	for(int t = 0; t < 20; t++) wstep(&e, slot, true, false, false, false, false, &x);
	printf("walk slot %u: %.4f blocks, expect %u cm\n", slot,
		(double)e.pos[2] - z0, x.walk);
	check(x.walk > 300 && fabs(((double)e.pos[2] - z0) * 100.0 - x.walk) < 20.0,
		  "walk: the hand-derived total is ~100 x the distance walked");
	compare(slot ? "guest walk" : "walk", slot, &a, &x);
	check(ev_count[GE_MOVED] > moved_before, "walk: GE_MOVED emitted");
	check(ev_last[GE_MOVED].authority == GE_AUTH_CLIENT
		  && ev_last[GE_MOVED].who.slot == slot
		  && ev_last[GE_MOVED].who.generation == gstate.players[slot].achievement_epoch,
		  "walk: client-observed, owned by the walking slot");
	struct snap other_after = snap_of(slot ^ 1u);
	expect(slot ? "guest walk: P1 walkOneCm unchanged" : "walk: P2 walkOneCm unchanged",
		   delta(&other, &other_after, S_WALK), 0);
	expect(slot ? "guest walk: P1 time unchanged" : "walk: P2 time unchanged",
		   delta(&other, &other_after, S_TIME), 0);
}

/* One jump in place: jump +1 (a held jump while airborne is no jump), no
 * horizontal motion so no fly, a ~1.25-block drop so no fall. */
static void case_jump(void) {
	struct entity e;
	walker_place(&e, 204.5F, 101.0F, 220.5F);
	struct expect_acc x = {0};
	settle(&e, 0, &x);
	struct snap a = snap_of(0);
	x = (struct expect_acc) {0};
	wstep(&e, 0, false, true, false, false, false, &x);
	check(!e.on_ground, "jump: airborne after the jump tick");
	for(int t = 0; t < 3; t++) wstep(&e, 0, false, true, false, false, false, &x);
	for(int t = 0; t < 20 && !e.on_ground; t++)
		wstep(&e, 0, false, false, false, false, false, &x);
	wstep(&e, 0, false, false, false, false, false, &x);
	compare("jump", 0, &a, &x);
	struct snap b = snap_of(0);
	expect("jump: jump", delta(&a, &b, S_JUMP), 1);
	/* A running jump: airborne horizontal steps over 25 cm are flyOneCm. */
	a = b;
	x = (struct expect_acc) {0};
	for(int t = 0; t < 12; t++) wstep(&e, 0, true, false, false, false, false, &x);
	wstep(&e, 0, true, true, false, false, false, &x);
	for(int t = 0; t < 20 && !e.on_ground; t++)
		wstep(&e, 0, true, false, false, false, false, &x);
	compare("running jump", 0, &a, &x);
	b = snap_of(0);
	expect("running jump: jump", delta(&a, &b, S_JUMP), 1);
}

/* A drop of 5 blocks onto stone: fallOneCm = round(f * 100) of the distance
 * gathered before the landing move. A 1.5-block drop counts nothing. */
static void case_fall(void) {
	static const float heights[] = {5.0F, 1.5F};
	for(unsigned i = 0; i < 2; i++) {
		struct entity e;
		walker_place(&e, 212.5F, 101.0F + heights[i], 220.5F);
		struct snap a = snap_of(0);
		struct expect_acc x = {0};
		for(int t = 0; t < 40 && !(e.on_ground && x.ticks > 1); t++)
			wstep(&e, 0, false, false, false, false, false, &x);
		wstep(&e, 0, false, false, false, false, false, &x);
		printf("fall %.1f: expect %u cm\n", heights[i], x.fall);
		if(i == 0)
			check(x.fall > 300 && x.fall <= 500, "fall: 5-block drop is 3..5 m");
		else
			check(x.fall == 0, "fall: 1.5-block drop is under 2.0");
		compare(i == 0 ? "fall 5" : "fall 1.5", 0, &a, &x);
	}
}

/* Water: a 1-deep pool (body in water, eye above) swims; a 4-deep pool
 * (eye under) dives. */
static void case_water(void) {
	cfill(230, 250, 100, 100, 190, 230, BLOCK_STONE, 0);
	cfill(231, 235, 101, 101, 191, 229, BLOCK_WATER_STILL, 0); /* shallow */
	cfill(240, 244, 96, 99, 191, 229, BLOCK_AIR, 0);
	cfill(240, 244, 95, 95, 191, 229, BLOCK_STONE, 0);
	cfill(240, 244, 96, 100, 191, 229, BLOCK_WATER_STILL, 0); /* deep */
	struct entity e;
	walker_place(&e, 233.5F, 101.0F, 195.5F);
	struct expect_acc x = {0};
	for(int t = 0; t < 4; t++) wstep(&e, 0, false, false, true, false, false, &x);
	struct snap a = snap_of(0);
	x = (struct expect_acc) {0};
	for(int t = 0; t < 20; t++) wstep(&e, 0, true, false, true, false, false, &x);
	check(x.swim > 0, "swim: the setup swam");
	compare("swim", 0, &a, &x);

	walker_place(&e, 242.5F, 96.0F, 195.5F);
	x = (struct expect_acc) {0};
	for(int t = 0; t < 4; t++) wstep(&e, 0, false, false, true, true, false, &x);
	a = snap_of(0);
	x = (struct expect_acc) {0};
	for(int t = 0; t < 20; t++) wstep(&e, 0, true, false, true, true, false, &x);
	check(x.dive > 0, "dive: the setup dove");
	check(e.pos[1] < 99.5F, "dive: the eye stayed under the surface");
	compare("dive", 0, &a, &x);
}

/* A ladder in a 1x1 stone shaft, forward held into the wall: climbOneCm is
 * (int)Math.round(dy * 100D) for each rising tick. */
static void case_ladder(void) {
	cfill(219, 221, 100, 110, 239, 241, BLOCK_STONE, 0);
	cfill(220, 220, 101, 108, 240, 240, BLOCK_LADDER, 2);
	struct entity e;
	walker_place(&e, 220.5F, 101.0F, 240.5F);
	struct expect_acc x = {0};
	for(int t = 0; t < 4; t++) wstep(&e, 0, false, false, false, false, true, &x);
	struct snap a = snap_of(0);
	x = (struct expect_acc) {0};
	for(int t = 0; t < 12; t++) wstep(&e, 0, true, false, false, false, true, &x);
	printf("ladder: feet %.3f, expect %u cm\n", e.pos[1] - 1.62F, x.climb);
	check(x.climb > 100, "climb: the setup climbed");
	compare("climb", 0, &a, &x);
}

/* The host entity tick while asleep: no move, but playOneMinute still counts
 * (EntityPlayer.onUpdate:120 runs whatever the sleep state). */
static void case_sleep_tick(void) {
	struct entity e;
	walker_place(&e, 206.5F, 101.0F, 226.5F);
	struct snap a = snap_of(0);
	gstate.players[0].sleeping = true;
	for(int t = 0; t < 20; t++) assert(!e.tick_client(&e));
	gstate.players[0].sleeping = false;
	achievements_tick();
	struct snap b = snap_of(0);
	expect("sleep: playOneMinute (20 ticks)", delta(&a, &b, S_TIME), 20);
	expect("sleep: walkOneCm", delta(&a, &b, S_WALK), 0);
}

/* Online: the same client producers run (Beta's client counts these stats
 * itself: StatList.java:21-31 func_27082_h, EntityClientPlayerMP.addStat:
 * 148-155); nothing new is sent to the server. */
static void case_remote_emits(void) {
	struct entity e;
	walker_place(&e, 210.5F, 101.0F, 205.5F);
	struct expect_acc x = {0};
	settle(&e, 0, &x);
	unsigned moved = ev_count[GE_MOVED], ticks = ev_count[GE_TICK];
	gstate.remote_session = true;
	wstep(&e, 0, true, false, false, false, false, &x);
	gstate.remote_session = false;
	check(ev_count[GE_MOVED] == moved + 1 && ev_count[GE_TICK] == ticks + 1,
		  "remote: GE_MOVED + GE_TICK still emitted client-side");
	achievements_tick();
}

/* ---- STATS-PARITY r2 ------------------------------------------------------ */
static void hold(struct server_player* p, uint16_t id);
static void dig(struct server_local* s, unsigned owner, int x, int y, int z);

/* The swim/dive boundary: Beta's eye is posY + 0.12F [EntityPlayer.java:
 * 348-350, Entity.java:548]. posY 100.90 under a full water surface at 101:
 * the eye (101.02) is above it, so the move is swimOneCm, not diveOneCm.
 * RED on 5f493937a (eye sampled at posY: counted as dive). */
static void case_surface(void) {
	cfill(260, 270, 98, 98, 190, 200, BLOCK_STONE, 0);
	cfill(260, 270, 99, 100, 190, 200, BLOCK_WATER_STILL, 0);
	struct entity e;
	walker_place(&e, 265.5F, 100.90F - 1.62F, 195.5F);
	e.pos[1] = 100.90F; /* posY exactly */
	struct snap a = snap_of(0);
	struct expect_acc x = {0};
	wstep(&e, 0, true, false, true, false, false, &x);
	printf("surface: posY %.4f, swim expect %u\n", e.pos[1], x.swim);
	check(fabsf(e.pos[1] - 100.90F) < 1e-4F, "surface: posY stayed 100.90");
	check(x.swim > 0, "surface: the setup moved");
	compare("surface (posY 100.90, water to 101)", 0, &a, &x);
}

/* Mounted distance [EntityPlayer.java:762-778]: pigOneCm, boatOneCm, and
 * minecartOneCm also ONLINE (client-owned, StatList.java:28-30). RED on
 * 5f493937a: pig/boat had no producer and the online cart was suppressed. */
static struct entity* vehicle(uint32_t id, int type, float x, float y, float z,
	uint32_t rider) {
	struct entity* v = calloc(1, sizeof *v);
	assert(v);
	/* The common Entity constructor binds the client world explicitly. */
	entity_default_init(v, false, &gstate.world);
	v->id = id;
	v->type = type;
	v->pos[0] = v->pos_old[0] = x;
	v->pos[1] = v->pos_old[1] = y;
	v->pos[2] = v->pos_old[2] = z;
	if(type == ENTITY_MONSTER) {
		v->data.monster.id = MONSTER_PIG;
		v->data.monster.pig_ridden = true;
		v->data.monster.pig_rider_id = rider;
	} else if(type == ENTITY_BOAT) {
		v->data.boat.occupied = true;
		v->data.boat.occupant_id = rider;
	} else {
		v->data.minecart.occupied = true;
		v->data.minecart.occupant_id = rider;
	}
	dict_entity_set_at(gstate.entities, id, v);
	return v;
}
static void case_mounted(void) {
	static const struct { const char* name; int type; uint32_t id; bool remote; }
	cases[] = {
		{"pig", ENTITY_MONSTER, 7701, false},
		{"boat", ENTITY_BOAT, 7702, false},
		{"minecart online", ENTITY_MINECART, 7703, true},
	};
	for(unsigned c = 0; c < 3; c++) {
		struct entity e;
		walker_place(&e, 250.5F, 101.0F, 250.5F);
		struct entity* v = vehicle(cases[c].id, cases[c].type, 250.5F, 101.0F,
			250.5F, e.id);
		struct input_player_frame f = {.connected = true};
		/* Mount tick, then a ride of 6 ticks. */
		assert(!entity_local_player_walk_owned(&e, &gstate.players[0], &f));
		struct snap a = snap_of(0);
		uint32_t want = 0, ticks = 0;
		unsigned moved = ev_count[GE_MOVED];
		gstate.remote_session = cases[c].remote;
		for(int t = 0; t < 6; t++) {
			glm_vec3_copy(v->pos, v->pos_old);
			v->pos[0] += 0.3F;
			v->pos[2] += 0.1F;
			double p0[3] = {e.pos[0], e.pos[1], e.pos[2]};
			assert(!entity_local_player_walk_owned(&e, &gstate.players[0], &f));
			double dx = e.pos[0] - p0[0], dy = e.pos[1] - p0[1], dz = e.pos[2] - p0[2];
			int32_t cm = beta_cm(dx * dx + dy * dy + dz * dz);
			if(cm > 0) want += (uint32_t)cm;
			ticks++;
		}
		gstate.remote_session = false;
		struct snap b = snap_of(0);
		uint32_t id = cases[c].type == ENTITY_MONSTER ? S_PIG
			: cases[c].type == ENTITY_BOAT ? S_BOAT : S_CART;
		char label[64];
		check(want > 150, "ride: the setup moved the seat");
		snprintf(label, sizeof label, "ride %s: distance", cases[c].name);
		expect(label, delta(&a, &b, id), want);
		snprintf(label, sizeof label, "ride %s: no walk/fly", cases[c].name);
		expect(label, delta(&a, &b, S_WALK) + delta(&a, &b, S_FLY), 0);
		check(ev_count[GE_MOVED] == moved, "ride: no GE_MOVED while seated");
		expect("ride: play time", delta(&a, &b, S_TIME), ticks);
		dict_entity_erase(gstate.entities, cases[c].id);
		free(v);
		struct input_player_frame idle = {.connected = true};
		assert(!entity_local_player_walk_owned(&e, &gstate.players[0], &idle));
	}
}

/* A ridden pig's landing reaches the rider's fallOneCm [EntityPig.fall:
 * 71-72 -> EntityLiving.fall:440-441 -> Entity.fall:528-530 ->
 * EntityPlayer.fall:783-785], for both owners; 3 blocks counts the fall and
 * awards no flyPig (> 5F), 8 blocks counts too. RED on 5f493937a: no
 * fallOneCm, and no landing fact at all below 5 blocks. */
static void case_pig_fall(struct server_local* s) {
	static const float heights[] = {3.0F, 8.0F};
	for(unsigned owner = 0; owner < 2; owner++)
		for(unsigned h = 0; h < 2; h++) {
			struct server_player* p = owner ? s->guest_actor : &s->player;
			struct entity* pig = server_local_spawn_monster_at_w(&s->worlds[0],
				(vec3) {(float)p->x + 1.0F, 4.0F, (float)p->z}, MONSTER_PIG);
			assert(pig);
			pig->data.monster.saddled = true;
			struct server_rpc use = {.type = SRPC_ENTITY_USE,
				.payload.entity_use.entity_id = pig->id};
			if(owner) assert(guest_send(s, &use));
			else host_send(s, &use);
			assert(pig->data.monster.pig_ridden);
			achievements_tick();
			uint32_t fall0 = general(owner, S_FALL), other0 = general(owner ^ 1u, S_FALL);
			uint32_t fly0 = stats_counter_total(&achievements_debug_profile((uint8_t)owner)->ach[15]);
			unsigned falls = ev_count[GE_PIG_FELL_WITH_RIDER];
			s->paused = false;
			mob_motion_set_position(pig, &pig->data.monster.motion_d,
				pig->data.monster.motion_d.pos[0], 4.0 + heights[h],
				pig->data.monster.motion_d.pos[2]);
			pig->on_ground = false;
			pig->data.monster.fall_distance = 0.0F;
			for(int t = 0; t < 80 && !pig->on_ground; t++) tick(s);
			for(int t = 0; t < 2; t++) tick(s);
			s->paused = true;
			achievements_tick();
			check(ev_count[GE_PIG_FELL_WITH_RIDER] == falls + 1,
				  "pig fall: one landing fact for the rider");
			float f = ev_last[GE_PIG_FELL_WITH_RIDER].u.fall.f;
			uint32_t want = ev_count[GE_PIG_FELL_WITH_RIDER] == falls + 1
				? (uint32_t)java_round_double((double)f * 100.0)
				: (uint32_t)java_round_double((double)heights[h] * 100.0);
			printf("pig fall owner=%u height=%.1f f=%.4f want %u cm\n", owner,
				(double)heights[h], (double)f, want);
			char label[64];
			snprintf(label, sizeof label, "pig fall o%u h%.0f: rider fallOneCm", owner,
				(double)heights[h]);
			expect(label, general(owner, S_FALL) - fall0, want);
			check(want > (uint32_t)(heights[h] * 100.0F) - 100u
				  && want <= (uint32_t)(heights[h] * 100.0F),
				  "pig fall: the counted fall is the drop");
			expect("pig fall: other owner fallOneCm", general(owner ^ 1u, S_FALL) - other0, 0);
			/* flyPig itself is parent-gated (killCow, locked in this
			 * fixture) and owned by test_achievements_core; here only "a
			 * counted fall below 5 blocks awards nothing" is pinned. */
			uint32_t fly1 = stats_counter_total(&achievements_debug_profile((uint8_t)owner)->ach[15]);
			if(heights[h] <= 5.0F)
				expect("pig fall: no flyPig at <= 5 blocks", fly1 - fly0, 0);
			struct entity** alive = dict_entity_get(s->entities, pig->id);
			if(alive && *alive && (*alive)->data.monster.pig_ridden) {
				if(owner) (void)guest_send(s, &use);
				else host_send(s, &use);
			}
		}
}

/* mineBlock only for a REAL removal [PlayerControllerSP.java:25-37]: the
 * setter itself refuses (its pending-light reservation fails,
 * server_world.c server_world_set_block_history_impl -> light_reserve, via
 * the existing server_world_test_light_fail_after hook) -> the block stays
 * and nothing counts. RED on 5f493937a (counted anyway). Runs LAST on the
 * server: the refusal stops that world's simulation by design. */
static void case_refused_removal(struct server_local* s) {
	put_block(s, 5, 4, 0, BLOCK_STONE, 0);
	hold(&s->player, ITEM_WOOD_PICKAXE);
	achievements_tick();
	uint32_t mine0 = mined(0, BLOCK_STONE);
	unsigned harvests = ev_count[GE_BLOCK_HARVESTED];
	server_world_test_light_fail_after(0);
	dig(s, 0, 5, 4, 0);
	server_world_test_light_fail_after(-1);
	achievements_tick();
	check(block_at(s, 5, 4, 0) == BLOCK_STONE, "refused: the setter kept the block");
	expect("refused removal: mineBlock[1]", mined(0, BLOCK_STONE) - mine0, 0);
	check(ev_count[GE_BLOCK_HARVESTED] == harvests, "refused: no GE_BLOCK_HARVESTED");
}

/* ---- STATS-PARITY r3 ------------------------------------------------------
 * A boat or minecart landing reaches its rider's fallOneCm: the vehicle's own
 * moveEntity runs updateFallState [Entity.java:419, 505-514] and the landing
 * calls Entity.fall -> riddenByEntity.fall(f) [:528-530] -> EntityPlayer.fall
 * [:783-785]. Driven through the production client ticks of real client
 * copies (CRPC spawn), ridden by each owner's real body. Online: a minecart
 * past its interpolation runs that physics (EntityMinecart.java:174-197,439)
 * and counts; a boat only interpolates (EntityBoat.java:149-181) and does
 * not. RED on b89910e8c: no fallOneCm from any vehicle landing. */
static struct entity* client_vehicle(int type, uint32_t id, float x, float y,
	float z, uint32_t rider) {
	struct client_rpc rpc = {0};
	if(type == ENTITY_BOAT) {
		rpc.type = CRPC_SPAWN_BOAT;
		rpc.payload.spawn_boat.entity_id = id;
		rpc.payload.spawn_boat.pos[0] = x;
		rpc.payload.spawn_boat.pos[1] = y;
		rpc.payload.spawn_boat.pos[2] = z;
		rpc.payload.spawn_boat.shake_dir = 1;
	} else {
		rpc.type = CRPC_SPAWN_MINECART;
		rpc.payload.spawn_minecart.entity_id = id;
		rpc.payload.spawn_minecart.pos[0] = x;
		rpc.payload.spawn_minecart.pos[1] = y;
		rpc.payload.spawn_minecart.pos[2] = z;
		rpc.payload.spawn_minecart.hz = 1;
	}
	clin_process(&rpc);
	struct entity** pp = dict_entity_get(gstate.entities, id);
	assert(pp && *pp && (*pp)->type == type);
	struct entity* v = *pp;
	/* The rider link as the occupancy writers leave it (a spawn refuses an
	 * occupied cart without a ride epoch, so it is set after). */
	if(type == ENTITY_BOAT) {
		v->data.boat.occupied = true;
		v->data.boat.occupant_id = rider;
	} else {
		v->data.minecart.occupied = true;
		v->data.minecart.occupant_id = rider;
	}
	return v;
}
static void case_vehicle_fall(void) {
	cfill(280, 300, 100, 100, 270, 300, BLOCK_STONE, 0);
	static const struct { const char* name; int type; unsigned owner; bool remote;
		bool counts; } cases[] = {
		{"boat host", ENTITY_BOAT, 0, false, true},
		{"boat guest", ENTITY_BOAT, 1, false, true},
		{"minecart host", ENTITY_MINECART, 0, false, true},
		{"minecart guest", ENTITY_MINECART, 1, false, true},
		{"minecart online (past interpolation)", ENTITY_MINECART, 0, true, true},
		{"boat online (interpolation only)", ENTITY_BOAT, 0, true, false},
	};
	for(unsigned c = 0; c < sizeof(cases) / sizeof(*cases); c++) {
		unsigned owner = cases[c].owner;
		struct entity* body = gstate.players[owner].local_player;
		assert(body);
		uint32_t id = 7801 + c;
		float x = 282.5F + (float)c * 2.0F;
		struct entity* v = client_vehicle(cases[c].type, id, x, 106.0F, 285.5F,
			body->id);
		struct snap a = snap_of(owner), other = snap_of(owner ^ 1u);
		gstate.remote_session = cases[c].remote;
		if(cases[c].remote && cases[c].type == ENTITY_BOAT) {
			/* A remote boat moves only by its network approach: 6 blocks
			 * down over 12 increments, then it rests on the floor. */
			v->network_pos[0] = v->pos[0];
			v->network_pos[1] = 101.0F;
			v->network_pos[2] = v->pos[2];
			v->network_increments = 12;
		}
		float f = 0.0F;
		uint32_t want = 0;
		int t;
		for(t = 0; t < 60; t++) {
			assert(!v->tick_client(v));
			double dy = (double)v->pos[1] - (double)v->pos_old[1];
			if(cases[c].remote && cases[c].type == ENTITY_BOAT)
				continue; /* setPosition only: Beta runs no updateFallState */
			if(v->on_ground) {
				if(f > 0.0F) {
					if(f >= 2.0F)
						want += (uint32_t)java_round_double((double)f * 100.0);
					f = 0.0F;
					break;
				}
			} else if(dy < 0.0) {
				f = (float)((double)f - dy);
			}
		}
		gstate.remote_session = false;
		struct snap b = snap_of(owner), other_b = snap_of(owner ^ 1u);
		printf("vehicle %s: landed after %d ticks at y=%.3f, want %u cm\n",
			cases[c].name, t, (double)v->pos[1], want);
		char label[80];
		if(cases[c].counts)
			check(want > 300 && want <= 600, "vehicle fall: the setup dropped ~4-6 blocks");
		else
			check(v->pos[1] < 102.0F, "vehicle fall: the online boat came down");
		snprintf(label, sizeof label, "vehicle %s: rider fallOneCm", cases[c].name);
		expect(label, delta(&a, &b, S_FALL), want);
		snprintf(label, sizeof label, "vehicle %s: other owner fallOneCm", cases[c].name);
		expect(label, delta(&other, &other_b, S_FALL), 0);
		clin_process(&(struct client_rpc) {.type = CRPC_ENTITY_DESTROY,
			.payload.entity_destroy.entity_id = id});
	}
}

/* ---- server: Block.harvestBlock --------------------------------------- */
static void hold(struct server_player* p, uint16_t id) {
	size_t slot = INVENTORY_SLOT_HOTBAR + inventory_get_hotbar(&p->inventory);
	p->inventory.items[slot] = id
		? (struct item_data) {.id = id, .count = 1, .durability = 0}
		: (struct item_data) {0};
}
static void dig(struct server_local* s, unsigned owner, int x, int y, int z) {
	struct server_rpc call = {.type = SRPC_BLOCK_DIG,
		.payload.block_dig = {.finished = true, .x = x, .y = y, .z = z,
			.side = SIDE_TOP}};
	if(owner) assert(guest_send(s, &call));
	else host_send(s, &call);
}
static void case_harvest(struct server_local* s) {
	struct {
		const char* name; unsigned owner; uint8_t block; uint16_t tool;
		int x; uint32_t want;
	} cases[] = {
		{"stone + wooden pickaxe -> mineBlock[1] +1", 0, BLOCK_STONE, ITEM_WOOD_PICKAXE, 2, 1},
		{"stone + hand -> mineBlock[1] +0", 0, BLOCK_STONE, 0, 3, 0},
		{"guest stone + pickaxe -> guest mineBlock[1] +1", 1, BLOCK_STONE, ITEM_STONE_PICKAXE, -2, 1},
		{"dirt + hand -> mineBlock[3] +1", 0, BLOCK_DIRT, 0, 4, 1},
	};
	for(unsigned c = 0; c < sizeof(cases) / sizeof(*cases); c++) {
		struct server_player* p = cases[c].owner ? s->guest_actor : &s->player;
		put_block(s, cases[c].x, 4, 0, cases[c].block, 0);
		hold(p, cases[c].tool);
		achievements_tick();
		uint32_t mine0 = mined(cases[c].owner, cases[c].block);
		uint32_t other0 = mined(cases[c].owner ^ 1u, cases[c].block);
		unsigned harvests = ev_count[GE_BLOCK_HARVESTED];
		dig(s, cases[c].owner, cases[c].x, 4, 0);
		check(block_at(s, cases[c].x, 4, 0) == BLOCK_AIR, "harvest: the dig removed the block");
		achievements_tick();
		expect(cases[c].name, mined(cases[c].owner, cases[c].block) - mine0, cases[c].want);
		expect("harvest: the other owner unchanged",
			   mined(cases[c].owner ^ 1u, cases[c].block) - other0, 0);
		if(cases[c].want) {
			check(ev_count[GE_BLOCK_HARVESTED] == harvests + 1
				  && ev_last[GE_BLOCK_HARVESTED].authority == GE_AUTH_SERVER
				  && ev_last[GE_BLOCK_HARVESTED].who.slot == cases[c].owner
				  && ev_last[GE_BLOCK_HARVESTED].u.item.id == cases[c].block,
				  "harvest: one server-observed GE_BLOCK_HARVESTED for the digger");
		} else {
			check(ev_count[GE_BLOCK_HARVESTED] == harvests,
				  "harvest: no GE_BLOCK_HARVESTED without canHarvestBlock");
		}
	}
}

static char stats_dir[128];

int main(void) {
	test_fixture_dir("test_stats_parity", stats_dir, sizeof(stats_dir));
#ifdef _WIN32
	(void)_mkdir(stats_dir);
#else
	(void)mkdir(stats_dir, 0755);
#endif
	assert(achievements_init(stats_dir));
	assert(achievements_set_profiles("parity1", "parity2"));
	harness_init();
	struct server_local* s = admitted_fixture();
	achievements_tick();
	client_session_achievements_sync(&gstate.players[0], 0);
	client_session_achievements_sync(&gstate.players[1], 1);
	assert(gstate.players[0].achievement_epoch && gstate.players[1].achievement_epoch);
	assert(achievements_debug_profile(0) && achievements_debug_profile(1));

	case_harvest(s);
	puts(failures ? "RED  harvest" : "PASS harvest (Block.harvestBlock:521-524, canHarvestBlock gate)");
	unsigned f0 = failures;
	case_pig_fall(s);
	puts(failures == f0 ? "PASS r2 ridden pig landing -> rider fallOneCm (both owners)" : "RED  r2 pig fall");
	f0 = failures;
	case_refused_removal(s);
	puts(failures == f0 ? "PASS r2 refused removal counts nothing" : "RED  r2 refused removal");
	f0 = failures;
	case_walk(0);
	case_walk(1);
	puts(failures == f0 ? "PASS walk + per-owner (P2 never counts into P1)" : "RED  walk");
	f0 = failures;
	case_jump();
	puts(failures == f0 ? "PASS jump (a running jump's airborne steps stay under the 25 cm fly gate)" : "RED  jump");
	f0 = failures;
	case_fall();
	puts(failures == f0 ? "PASS fall" : "RED  fall");
	f0 = failures;
	case_water();
	puts(failures == f0 ? "PASS swim + dive" : "RED  swim/dive");
	f0 = failures;
	case_ladder();
	puts(failures == f0 ? "PASS climb" : "RED  climb");
	f0 = failures;
	case_sleep_tick();
	case_remote_emits();
	puts(failures == f0 ? "PASS play time (incl. asleep) + remote emits" : "RED  play time/remote");
	f0 = failures;
	case_surface();
	puts(failures == f0 ? "PASS r2 swim/dive boundary at eye = posY + 0.12F" : "RED  r2 surface");
	f0 = failures;
	case_mounted();
	puts(failures == f0 ? "PASS r2 pig/boat distance + online minecart distance" : "RED  r2 mounted");
	f0 = failures;
	case_vehicle_fall();
	puts(failures == f0 ? "PASS r3 boat/minecart landing -> rider fallOneCm (both owners; online cart yes, online boat no)" : "RED  r3 vehicle fall");

	assert(achievements_shutdown());
	teardown(s);
	test_fixture_dir_cleanup(stats_dir);
	return harness_result("test_stats_parity", "all");
}
