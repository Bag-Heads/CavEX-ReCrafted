/* BEDDOOR (C25, players 11-10: PR-BED-SUFFOCATE + PR-DOOR-DAMAGE), authored
 * before the fix. Beta b1.7.3 (McBetaCpp/srcorigjava):
 *   EntityPlayer.isEntityInsideOpaqueBlock:590-592: false while sleeping,
 *       otherwise the inherited test.
 *   EntityPlayer.sleepInBedAt:616-648: setSize(.2F,.2F), yOffset .2F,
 *       setPosition(i + f, j + .9375F, k + f1) with f/f1 .1/.5/.9 by direction.
 *   Entity.isEntityInsideOpaqueBlock:942-956: eight samples at
 *       posY + getEyeHeight() (.12F) +- .05, x/z +- width * .9 / 2,
 *       World.isBlockNormalCube (doors/beds are not normal cubes).
 *   EntityLiving.onEntityUpdate:107-110: inside -> attackEntityFrom(null, 1).
 * BED: a sleeper (host and guest, all 4 facings) in open air, against a wall,
 * in a 1-wide nook, and under a 1-high roof must take NO suffocation damage;
 * the same body awake in the same spot under stone must (control).
 * DOOR: a body standing anywhere its 0.6 x 1.8 box fits (it may overlap the
 * door's own slab; Beta lets a door close on you) in a framed doorway or a
 * free-standing door, wood + iron, open + closed, every facing, eye in the
 * upper half (feet on the floor, and at the jump apex under the lintel) or in
 * the lower half (feet in a pit under the door), must take no damage.
 */
#include <math.h>
#include <stdio.h>
#include "support/split_residency_fixture.h"
#include "block/bed_meta.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "item/items.h"
#include "network/inventory_logic.h"
#include "network/server_local_guest.h"

void server_local_test_apply_guest_hazards(struct server_local* s);
static unsigned failures, bed_cases, bed_hits, door_positions, door_hits;
static int drain_running;
static struct server_player guest;
static const int cx = 8, cy = 60, cz = 8;

static void* drain_entry(void* arg) {
	(void)arg;
	while(__atomic_load_n(&drain_running, __ATOMIC_ACQUIRE)) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static void put(struct server_local* s, int x, int y, int z, int type, int meta) {
	(void)server_world_set_block_silent(&s->worlds[0], x, y, z,
		(struct block_data){.type = type, .metadata = meta});
	struct block_data actual;
	assert(server_world_get_block(&s->worlds[0], x, y, z, &actual));
	assert(actual.type == type && actual.metadata == meta);
	world_set_block(&gstate.world, x, y, z,
		(struct block_data){.type = type, .metadata = meta}, false);
}

static int cell(struct server_local* s, int x, int y, int z) {
	struct block_data b;
	assert(server_world_get_block(&s->worlds[0], x, y, z, &b));
	return b.type;
}

static void clear_box(struct server_local* s) {
	for(int x = cx - 3; x <= cx + 3; x++)
		for(int z = cz - 3; z <= cz + 3; z++)
			for(int y = cy - 2; y <= cy + 3; y++)
				put(s, x, y, z, y <= cy - 1 ? BLOCK_STONE : BLOCK_AIR, 0);
}

static void reset_actor(struct server_local* s, struct server_player* p,
	double x, double eye_y, double z) {
	p->x = x; p->y = eye_y; p->z = z;
	p->has_pos = p->finished_loading = true;
	p->health = MAX_PLAYER_HEALTH;
	p->hurt_resist_time = p->last_damage = p->damage_remainder = 0;
	p->oxygen = MAX_OXYGEN;
	p->fire = -PLAYER_FIRE_RESISTANCE;
	p->sleeping = false;
	p->sleep_timer = 0;
	if(p != &s->player) {
		/* Park the host in a fixture corner for guest cases. */
		s->player.x = cx - 2.5; s->player.z = cz - 2.5;
		s->player.y = cy + (double)PLAYER_EYE_HEIGHT;
	}
}

static void hazard(struct server_local* s, int owner) {
	if(owner) server_local_test_apply_guest_hazards(s);
	else (void)server_local_test_apply_player_hazards(s, false, false, false, false);
}

/* ---- BED ---------------------------------------------------------------- */
enum { BED_OPEN, BED_WALL, BED_NOOK, BED_ROOF, BED_ENVS };
static const char* bed_env_name[BED_ENVS] = {"open", "wall", "nook", "roof"};

static void bed_case(struct server_local* s, int owner, int dir, int env) {
	clear_box(s);
	int dx, dz;
	float ox, oz;
	bed_sleep_body_offset((uint8_t)(dir | BED_META_HEAD), &ox, &oz, &dx, &dz);
	const int hx = cx, hz = cz, fx = cx - dx, fz = cz - dz;
	put(s, fx, cy, fz, BLOCK_BED, dir);
	put(s, hx, cy, hz, BLOCK_BED, dir | BED_META_HEAD);
	if(env == BED_WALL) /* bed pushed against a wall behind the pillow */
		for(int y = cy; y <= cy + 2; y++)
			put(s, hx + dx, y, hz + dz, BLOCK_STONE, 0);
	if(env == BED_NOOK) /* 1-wide nook: stone all round at cy..cy+2 except the
						   bed, the air above it and one walk-in cell */
		for(int x = cx - 2; x <= cx + 2; x++)
			for(int z = cz - 2; z <= cz + 2; z++)
				for(int y = cy; y <= cy + 2; y++) {
					bool bed = (x == hx && z == hz) || (x == fx && z == fz);
					bool walk = x == fx + dz && z == fz + dx && y <= cy + 1;
					if(!(bed && y <= cy + 1) && !walk)
						put(s, x, y, z, BLOCK_STONE, 0);
				}
	if(env == BED_ROOF) /* a 1-high gap: stone directly on top of the bed */
		for(int x = cx - 2; x <= cx + 2; x++)
			for(int z = cz - 2; z <= cz + 2; z++)
				put(s, x, cy + 1, z, BLOCK_STONE, 0);
	struct server_player* p = owner ? &guest : &s->player;
	/* Stand beside the bed, then use the production sleep entry. */
	reset_actor(s, p, fx + dz + .5, cy + (double)PLAYER_EYE_HEIGHT,
		fz + dx + .5);
	server_local_begin_sleep_for(s, p, hx, cy, hz);
	assert(p->sleeping);
	assert(fabs(p->x - (hx + (double)ox)) < 1e-6
		&& fabs(p->y - (cy + .9375)) < 1e-9
		&& fabs(p->z - (hz + (double)oz)) < 1e-6);
	/* Beta wakes a sleeper on any hit (EntityPlayer.attackEntityFrom), and the
	 * wake steps the body out, so keep the in-bed pose for the control. */
	const double sx = p->x, sy = p->y, sz = p->z;
	int hits = 0;
	for(int tick = 0; tick < 40; tick++) {
		p->hurt_resist_time = 0; /* every tick may hit */
		int before = p->health;
		hazard(s, owner);
		if(p->health != before)
			hits++;
	}
	bed_cases++;
	if(hits) {
		bed_hits++;
		failures++;
		printf("FAIL bed owner=%d dir=%d env=%s sleeping=%d pos=(%.4f,%.4f,%.4f) "
			"hits=%d health=%d cell_above_head=%d cell_behind_head=%d\n",
			owner, dir, bed_env_name[env], p->sleeping, p->x, p->y, p->z, hits,
			p->health, cell(s, hx, cy + 1, hz), cell(s, hx + dx, cy + 1, hz + dz));
	}
	/* Control: the same body AWAKE in the same spot under a roof suffocates
	 * (only the sleeping flag exempts it, as in Beta). */
	if(env == BED_ROOF || env == BED_WALL) {
		reset_actor(s, p, sx, sy, sz);
		hazard(s, owner);
		if(p->health != MAX_PLAYER_HEALTH - HEALTH_PER_HEART / 2) {
			printf("FAIL bed-control owner=%d dir=%d env=%s health=%d\n", owner,
				dir, bed_env_name[env], p->health);
			failures++;
		}
	}
	p->sleeping = false;
}

/* ---- DOOR --------------------------------------------------------------- */
enum { LV_FLOOR, LV_APEX, LV_PIT, LV_COUNT };
static const char* lv_name[LV_COUNT] = {"floor", "apex", "pit"};

static bool box_hits_stone(struct server_local* s, double x, double feet,
	double z) {
	const double x0 = x - .3, x1 = x + .3, z0 = z - .3, z1 = z + .3;
	const double y0 = feet, y1 = feet + 1.8;
	for(int bx = (int)floor(x0); bx <= (int)floor(x1); bx++)
		for(int by = (int)floor(y0); by <= (int)floor(y1); by++)
			for(int bz = (int)floor(z0); bz <= (int)floor(z1); bz++)
				if(cell(s, bx, by, bz) == BLOCK_STONE
				   && x0 < bx + 1 && x1 > bx && y0 < by + 1 && y1 > by
				   && z0 < bz + 1 && z1 > bz)
					return true;
	return false;
}

static void door_case(struct server_local* s, int owner, int type, int facing,
	bool open, bool framed, int level) {
	clear_box(s);
	if(framed) /* 1-thick wall with a 1x2 doorway and a lintel */
		for(int x = cx - 3; x <= cx + 3; x++)
			for(int z = cz - 3; z <= cz + 3; z++)
				for(int y = cy; y <= cy + 2; y++) {
					bool wall = (facing & 1) ? x == cx : z == cz;
					bool hole = x == cx && z == cz && y <= cy + 1;
					if(wall && !hole)
						put(s, x, y, z, BLOCK_STONE, 0);
				}
	if(level == LV_PIT) /* a 1x1 pit under the door: eye in the LOWER half */
		put(s, cx, cy - 1, cz, BLOCK_AIR, 0);
	put(s, cx, cy, cz, type, facing | (open ? 4 : 0));
	put(s, cx, cy + 1, cz, type, facing | (open ? 4 : 0) | 8);
	const double feet = level == LV_FLOOR ? cy : level == LV_APEX
		? cy + .19999 : cy - 1;
	struct server_player* p = owner ? &guest : &s->player;
	for(int ix = 0; ix <= 30; ix++)
		for(int iz = 0; iz <= 30; iz++) {
			double x = cx - 1.0 + ix * .1, z = cz - 1.0 + iz * .1;
			/* the box must touch the door's own cell */
			if(x + .3 <= cx || x - .3 >= cx + 1 || z + .3 <= cz
			   || z - .3 >= cz + 1)
				continue;
			if(box_hits_stone(s, x, feet, z))
				continue;
			reset_actor(s, p, x, feet + (double)PLAYER_EYE_HEIGHT, z);
			hazard(s, owner);
			door_positions++;
			if(p->health != MAX_PLAYER_HEALTH) {
				if(door_hits < 8)
					printf("FAIL door owner=%d type=%d facing=%d open=%d "
						"framed=%d level=%s pos=(%.3f,%.5f,%.3f) health=%d\n",
						owner, type, facing, open, framed, lv_name[level],
						x, feet, z, p->health);
				door_hits++;
				failures++;
			}
		}
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init());
	blocks_init(); items_init(); world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	struct thread drain;
	__atomic_store_n(&drain_running, 1, __ATOMIC_RELEASE);
	assert(thread_create(&drain, drain_entry, NULL, 64));
	struct server_local* s = split_fixture();
	struct server_chunk* chunk = NULL;
	assert(server_world_load_chunk(&s->worlds[0], 0, 0, &chunk));
	assert(inventory_create(&guest.inventory, &inventory_logic_player, s,
		&guest, INVENTORY_SIZE, 0, 0, 0));
	guest.active_inventory = &guest.inventory;
	s->guest_actor = &guest; s->guest_gameplay = true;
	for(int owner = 0; owner < 2; owner++)
		for(int dir = 0; dir < 4; dir++)
			for(int env = 0; env < BED_ENVS; env++)
				bed_case(s, owner, dir, env);
	for(int owner = 0; owner < 2; owner++)
		for(int t = 0; t < 2; t++)
			for(int facing = 0; facing < 4; facing++)
				for(int open = 0; open < 2; open++)
					for(int framed = 0; framed < 2; framed++)
						for(int lv = 0; lv < LV_COUNT; lv++)
							door_case(s, owner,
								t ? BLOCK_DOOR_IRON : BLOCK_DOOR_WOOD, facing,
								open, framed, lv);
	/* Door positive control: stone in the upper door cell still suffocates. */
	for(int owner = 0; owner < 2; owner++) {
		clear_box(s);
		put(s, cx, cy, cz, BLOCK_DOOR_WOOD, 0);
		put(s, cx, cy + 1, cz, BLOCK_STONE, 0);
		struct server_player* p = owner ? &guest : &s->player;
		reset_actor(s, p, cx + .5, cy + (double)PLAYER_EYE_HEIGHT, cz + .5);
		hazard(s, owner);
		assert(p->health == MAX_PLAYER_HEALTH - HEALTH_PER_HEART / 2);
	}
	s->guest_actor = NULL; s->guest_gameplay = false;
	inventory_destroy(&guest.inventory, &guest);
	split_destroy(s);
	__atomic_store_n(&drain_running, 0, __ATOMIC_RELEASE);
	thread_join(&drain);
	printf("BEDDOOR: bed_cases=%u bed_hits=%u door_positions=%u door_hits=%u "
		"failures=%u\n", bed_cases, bed_hits, door_positions, door_hits,
		failures);
	return failures ? 1 : 0;
}
