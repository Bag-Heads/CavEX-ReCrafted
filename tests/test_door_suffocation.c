/* DOORSUFF, authored before the fix. Beta b1.7.3 RetroMCP client:
 * BlockDoor.getCollisionBoundingBoxFromPool/setBlockBoundsBasedOnState ->
 * setDoorRotation(getState(meta)): 3/16 slab, upper bit irrelevant.
 * blockActivated/onPoweredBlockChange change metadata, never actor position.
 * Entity.isEntityInsideOpaqueBlock:851-863: eight eye samples; EntityPlayer
 * getEyeHeight:349 = .12F, resetHeight:354 yOffset = 1.62F, width = .6F.
 * Expected coordinates follow those rules, not observed CaveWii output.
 */
#include <math.h>
#include <stdio.h>
#include "support/split_residency_fixture.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "item/items.h"
#include "network/inventory_logic.h"

void server_local_test_apply_guest_hazards(struct server_local* s);
static unsigned failures, walks, toggles, escapes, first_hits;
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

/* Every fixture here is an Overworld door (no portal, no dimension change), so
 * the cells are named on the Overworld world explicitly: &s->worlds[0]. */
static void put(struct server_local* s, int x, int y, int z, int type, int meta) {
	/* The setter returns false for an unchanged id/metadata. Verify stored
	 * contents, so clearing an already-air cell is a valid fixture write. */
	(void)server_world_set_block_silent(&s->worlds[0], x, y, z,
		(struct block_data){.type = type, .metadata = meta});
	struct block_data actual;
	assert(server_world_get_block(&s->worlds[0], x, y, z, &actual));
	assert(actual.type == type && actual.metadata == meta);
	world_set_block(&gstate.world, x, y, z,
		(struct block_data){.type = type, .metadata = meta}, false);
}

static void doorway(struct server_local* s, int type, int facing, bool open) {
	/* Closed facings 0/2 obstruct X travel, 1/3 obstruct Z travel. */
	for(int x = cx - 3; x <= cx + 3; x++)
		for(int z = cz - 3; z <= cz + 3; z++)
			for(int y = cy - 1; y <= cy + 2; y++) {
				bool wall = (facing & 1) ? x != cx : z != cz;
				put(s, x, y, z, y == cy - 1 || y == cy + 2 || wall
					? BLOCK_STONE : BLOCK_AIR, 0);
			}
	put(s, cx, cy, cz, type, facing | (open ? 4 : 0));
	put(s, cx, cy + 1, cz, type, facing | (open ? 4 : 0) | 8);
}

static void reset_actor(struct server_player* p, double x, double z) {
	p->x = x; p->y = cy + (double)PLAYER_EYE_HEIGHT; p->z = z;
	p->has_pos = p->finished_loading = true;
	p->health = MAX_PLAYER_HEALTH;
	p->hurt_resist_time = p->last_damage = p->damage_remainder = 0;
	p->oxygen = MAX_OXYGEN;
	p->fire = -PLAYER_FIRE_RESISTANCE;
}

/* Independent Beta sampler for evidence. Health assertions run the production
 * host/guest hazard hooks below, not this copy of the sampling formula. */
static bool first_sample(struct server_local* s, struct server_player* p,
	const char* phase, int type, int facing, int state, int owner) {
	for(int i = 0; i < 8; i++) {
		float dx = ((float)((i >> 0) % 2) - .5F) * .6F * .9F;
		float dy = ((float)((i >> 1) % 2) - .5F) * .1F;
		float dz = ((float)((i >> 2) % 2) - .5F) * .6F * .9F;
		int x = (int)floor(p->x + (double)dx);
		int y = (int)floor(p->y + (double).12F + (double)dy);
		int z = (int)floor(p->z + (double)dz);
		struct block_data b;
		assert(server_world_get_block(&s->worlds[0], x, y, z, &b));
		if(block_is_normal_cube(b.type)) {
			printf("SAMPLE %s owner=%d door=%d facing=%d state=%d i=%d "
				"cell=(%d,%d,%d) block=%d pos/eye=(%.9f,%.9f,%.9f) "
				"feet=%.9f sampleY=%.9f\n", phase, owner, type, facing,
				state, i, x, y, z, b.type, p->x, p->y, p->z,
				p->y - (double)PLAYER_EYE_HEIGHT,
				p->y + (double).12F + (double)dy);
			first_hits++;
			return true;
		}
	}
	return false;
}

static void hazard(struct server_local* s, int owner) {
	if(owner) server_local_test_apply_guest_hazards(s);
	else (void)server_local_test_apply_player_hazards(s, false, false, false, false);
}

static void walk_case(struct server_local* s, int owner, int type, int facing,
	bool open, int direction) {
	doorway(s, type, facing, open);
	struct server_player* p = owner ? &guest : &s->player;
	struct entity e = {0};
	entity_local_player(91 + owner, &e, &gstate.world);
	int axis = (facing & 1) ? 2 : 0;
	e.pos[0] = cx + .5F; e.pos[1] = cy + PLAYER_EYE_HEIGHT;
	e.pos[2] = cz + .5F;
	e.pos[axis] -= direction * 1.5F;
	e.orient[0] = axis == 2 ? (direction > 0 ? 0 : GLM_PI)
		: (direction > 0 ? GLM_PI_2 : -GLM_PI_2);
	e.on_ground = true;
	e.data.local_player.capture_input = true;
	struct client_session session = {0};
	session.local_player = &e; session.oxygen = MAX_OXYGEN;
	reset_actor(p, e.pos[0], e.pos[2]);
	struct input_player_frame frame = {.connected = true};
	frame.down[IB_FORWARD] = true;
	for(int tick = 0; tick < 18; tick++) {
		(void)entity_local_player_walk_owned(&e, &session, &frame);
		p->x = e.pos[0]; p->y = e.pos[1]; p->z = e.pos[2];
		bool sample = first_sample(s, p, "walk", type, facing, open, owner);
		hazard(s, owner);
		if(sample || p->health != MAX_PLAYER_HEALTH) {
			printf("FAIL walk tick=%d health=%d\n", tick, p->health);
			failures++;
			break;
		}
	}
	float progress = direction * (e.pos[axis] - (axis == 0 ? cx : cz) - .5F);
	/* A closed slab near the far edge permits centre+.0125 (13/16-.3-.5)
	 * before contact; it must still prevent traversal to the other cell. */
	if((open && progress < .8F) || (!open && progress > .05F)) {
		printf("FAIL passage owner=%d type=%d facing=%d open=%d dir=%d "
			"progress=%f\n", owner, type, facing, open, direction, progress);
		failures++;
	}
	walks++;
}

static void toggle_case(struct server_local* s, int owner, int type,
	int facing, bool open, bool powered, bool top) {
	doorway(s, type, facing, open);
	struct server_player* p = owner ? &guest : &s->player;
	/* Overlap the NEW slab's inner face, clear of frame-wall eye samples. */
	int newmeta = facing | (open ? 0 : 4);
	int state = (newmeta & 4) ? newmeta & 3 : (newmeta - 1) & 3;
	double x = cx + .5, z = cz + .5;
	if(state == 0) z = cz + .31;
	if(state == 1) x = cx + .69;
	if(state == 2) z = cz + .69;
	if(state == 3) x = cx + .31;
	reset_actor(p, x, z);
	if(owner) reset_actor(&s->player, cx - 2.0, cz - 2.0);
	assert(!first_sample(s, p, "before-toggle", type, facing, open, owner));
	int bx = cx, by = cy + (top ? 1 : 0), bz = cz;
	if(powered) {
		bx += (facing & 1) ? 0 : 1;
		bz += (facing & 1) ? 1 : 0;
		by = cy;
		put(s, bx, by, bz, BLOCK_LEVER, 5 | (open ? 8 : 0));
	}
	struct block_data b;
	assert(server_world_get_block(&s->worlds[0], bx, by, bz, &b));
	struct block_info info = {.x = bx, .y = by, .z = bz, .block = &b};
	blocks[b.type]->onRightClick(s, p, NULL, &info, &info, SIDE_TOP);
	struct block_data bottom, upper;
	assert(server_world_get_block(&s->worlds[0], cx, cy, cz, &bottom));
	assert(server_world_get_block(&s->worlds[0], cx, cy + 1, cz, &upper));
	assert(bottom.metadata == newmeta && upper.metadata == (newmeta | 8));
	bool sample = first_sample(s, p, powered ? "power-toggle" : "hand-toggle",
		type, facing, open, owner);
	hazard(s, owner);
	if(sample || p->health != MAX_PLAYER_HEALTH || p->x != x || p->z != z) {
		printf("FAIL toggle owner=%d door=%d facing=%d was_open=%d "
			"power=%d top=%d before=(%.9f,%.9f) after=(%.9f,%.9f) health=%d\n",
			owner, type, facing, open, powered, top, x, z, p->x, p->z, p->health);
		failures++;
	} else {
		/* Beta permits a door to overlap the body. Existing collision code
		 * must let it walk out without a server-side teleport into a wall. */
		put(s, cx, cy, cz, type, newmeta);
		put(s, cx, cy + 1, cz, type, newmeta | 8);
		if(powered) put(s, bx, by, bz, BLOCK_AIR, 0);
		struct entity e = {0};
		entity_local_player(91 + owner, &e, &gstate.world);
		e.pos[0] = p->x; e.pos[1] = p->y; e.pos[2] = p->z;
		int axis = (facing & 1) ? 2 : 0;
		int direction = state == 1 || state == 2 ? -1 : 1;
		e.orient[0] = axis == 2 ? (direction > 0 ? 0 : GLM_PI)
			: (direction > 0 ? GLM_PI_2 : -GLM_PI_2);
		e.on_ground = true;
		e.data.local_player.capture_input = true;
		struct client_session session = {0};
		session.local_player = &e; session.oxygen = MAX_OXYGEN;
		struct input_player_frame frame = {.connected = true};
		frame.down[IB_FORWARD] = true;
		float start = e.pos[axis];
		for(int tick = 0; tick < 10; tick++) {
			(void)entity_local_player_walk_owned(&e, &session, &frame);
			p->x = e.pos[0]; p->y = e.pos[1]; p->z = e.pos[2];
			bool hit = first_sample(s, p, "escape", type, facing, !open, owner);
			hazard(s, owner);
			if(hit || p->health != MAX_PLAYER_HEALTH) {
				printf("FAIL escape tick=%d health=%d\n", tick, p->health);
				failures++;
				break;
			}
		}
		if(direction * (e.pos[axis] - start) < .8F) {
			printf("FAIL escape trapped owner=%d door=%d facing=%d state=%d\n",
				owner, type, facing, newmeta);
			failures++;
		}
		escapes++;
	}
	toggles++;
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
		for(int t = 0; t < 2; t++)
			for(int facing = 0; facing < 4; facing++)
				for(int open = 0; open < 2; open++) {
					int type = t ? BLOCK_DOOR_IRON : BLOCK_DOOR_WOOD;
					walk_case(s, owner, type, facing, open, -1);
					walk_case(s, owner, type, facing, open, 1);
					toggle_case(s, owner, type, facing, open, true, false);
					if(!t) {
						toggle_case(s, owner, type, facing, open, false, false);
						toggle_case(s, owner, type, facing, open, false, true);
					}
				}
	/* Positive controls: both production damage paths must remain live. */
	for(int owner = 0; owner < 2; owner++) {
		doorway(s, BLOCK_DOOR_WOOD, 0, false);
		put(s, cx, cy + 1, cz, BLOCK_STONE, 0);
		struct server_player* p = owner ? &guest : &s->player;
		reset_actor(p, cx + .5, cz + .5);
		assert(first_sample(s, p, "stone-control", 0, 0, 0, owner));
		hazard(s, owner);
		assert(p->health == MAX_PLAYER_HEALTH - HEALTH_PER_HEART / 2);
	}
	s->guest_actor = NULL; s->guest_gameplay = false;
	inventory_destroy(&guest.inventory, &guest);
	split_destroy(s);
	__atomic_store_n(&drain_running, 0, __ATOMIC_RELEASE);
	thread_join(&drain);
	printf("DOORSUFF: walks=%u toggles=%u escapes=%u sample_hits=%u failures=%u\n",
		walks, toggles, escapes, first_hits, failures);
	return failures ? 1 : 0;
}
