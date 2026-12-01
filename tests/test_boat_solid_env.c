/*
	test_boat_solid_env -- BOAT-SOLID (C60). A boat is solid to a moving body.

	Spec (Beta 1.7.3, ../mcb173-retromcp/minecraft/src/net/minecraft/src):
	  EntityBoat.java:40-42   getBoundingBox() returns this.boundingBox
	  Entity.java:517-519     every other entity: null (EntityMinecart.java:49-51 too)
	  World.java:973-986      getCollidingBoundingBoxes adds, after the block
	      boxes, each nearby entity's getBoundingBox() that intersects the query
	  EntityBoat.<init>       width 1.5F, height 0.6F
	  EntityLiving.<init>:67  stepHeight = 0.5F (a 0.6 boat side is not stepped)

	Through the real local-player walk (the body the host, the split-screen
	guest and online prediction all use) on a client world, with a real client
	boat entity in the view's entity list:
	  1. stand: feet on the boat top (Beta's dismount spot) stay there;
	  2. side: walking into a boat's side stops at its face, feet unchanged;
	  3. walk off: the body leaves the boat over its edge and lands on the floor;
	  4. inside: a body already inside the boat box is not frozen by it;
	  5. no boat in the list: the same walks are free (the guards are not vacuous).
	  6. r2, two dimensions (world-bound payloads ON, slot 0 = the host's
	     payload and the default world view, slot 1 = the other): a body is
	     held only by a boat of its OWN world's entity list, whichever view
	     scope is current -- the guest walks outside a guest view scope
	     (main.c guest tick dispatch). Both directions.
	  7. r3, client prediction: a client boat fully under water (it gains
	     +0.007 a tick) is ticked through its own tick_client under a local
	     body standing on it: its top never passes the feet, and the body
	     then still stands on it. Control: with no body it rises.

	RED on the base (measured): 1 falls to the floor, 2 walks through the boat.
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "block/aabb.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "entity/entity.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "item/items.h"
#include "network/client_world_payload.h"
#include "network/server_local_state.h" /* MAX_OXYGEN */
#include "platform/input_owner.h"
#include "world.h"

#define FLOOR 101 /* floor top; the cells below are stone */
#define BOAT_ID 7

static int s_checks, s_failures;
static struct client_session s_owner;
static struct entity s_boat;
/* The world the body walks in, and the entity list the boat is put in. */
static struct world* s_world;
static struct dict_entity_s* s_boat_list;
static struct dict_entity_s* s_boat_listed_in;

static void near_f(const char* what, float got, float want, float tol) {
	s_checks++;
	if(!(fabsf(got - want) <= tol)) {
		s_failures++;
		fprintf(stderr, "FAIL %s: got %.7f want %.7f (tol %.4f)\n", what,
				(double)got, (double)want, (double)tol);
	}
}

static void truth(const char* what, bool got) {
	s_checks++;
	if(!got) {
		s_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* The local player's box bottom relative to its eye (entity_local_player). */
static float box_lo_y(void) {
	volatile float lo = -(1.8F / 2.0F);
	lo += 1.8F / 2.0F - 1.62F;
	return lo;
}

static float feet_of(const struct entity* e) {
	return e->pos[1] + box_lo_y();
}

static void level(void) {
	for(int x = 2; x <= 10; x++)
		for(int z = 2; z <= 14; z++) {
			for(int y = FLOOR; y <= FLOOR + 5; y++)
				world_set_block(s_world, x, y, z,
								(struct block_data) {.type = BLOCK_AIR},
								false);
			world_set_block(s_world, x, FLOOR - 1, z,
							(struct block_data) {.type = BLOCK_STONE}, false);
		}
}

/* A client boat whose box is [x-0.75, bottom, z-0.75]..[x+0.75, bottom+0.6,
 * z+0.75], in the view's entity list (or not, for the control runs). */
static struct AABB boat_at(float x, float bottom, float z, bool listed) {
	if(s_boat_listed_in)
		dict_entity_erase(s_boat_listed_in, BOAT_ID);
	s_boat_listed_in = NULL;
	memset(&s_boat, 0, sizeof s_boat);
	entity_boat(BOAT_ID, &s_boat, false, s_world);
	s_boat.pos[0] = x;
	s_boat.pos[1] = bottom;
	s_boat.pos[2] = z;
	struct AABB b;
	entity_make_world_bbox(&s_boat, &b);
	s_boat.pos[1] += bottom - b.y1;
	entity_make_world_bbox(&s_boat, &b);
	if(listed) {
		dict_entity_set_at(s_boat_list, BOAT_ID, &s_boat);
		s_boat_listed_in = s_boat_list;
	}
	return b;
}

static void player_at(struct entity* e, float x, float feet, float z) {
	memset(e, 0, sizeof *e);
	entity_local_player(91, e, s_world);
	e->pos[0] = x;
	e->pos[1] = feet - box_lo_y();
	e->pos[2] = z;
	e->orient[1] = GLM_PI_2;
	e->on_ground = true;
	e->data.local_player.capture_input = true;
	memset(&s_owner, 0, sizeof s_owner);
	s_owner.local_player = e;
	s_owner.oxygen = MAX_OXYGEN;
	e->vel[1] = -0.0784F;
}

static void ticks(struct entity* e, int n, float vz) {
	struct input_player_frame frame = {.connected = true};
	for(int i = 0; i < n; i++) {
		e->vel[0] = 0.0F;
		e->vel[2] = vz;
		(void)entity_local_player_walk_owned(e, &s_owner, &frame);
	}
}

static void stand(bool listed) {
	level();
	struct AABB b = boat_at(6.5F, (float)FLOOR + 1.0F, 8.5F, listed);
	struct entity e;
	player_at(&e, 6.5F, b.y2, 8.5F);
	ticks(&e, 20, 0.0F);
	if(listed) {
		near_f("stand: feet stay on the boat top for 20 ticks", feet_of(&e),
			   b.y2, 1.0e-4F);
		truth("stand: on ground", e.on_ground);
	} else {
		near_f("control stand (no boat listed): falls to the floor",
			   feet_of(&e), (float)FLOOR, 1.0e-4F);
	}
}

static void side(bool listed) {
	level();
	struct AABB b = boat_at(6.5F, (float)FLOOR, 9.0F, listed);
	struct entity e;
	player_at(&e, 6.5F, (float)FLOOR, 7.65F); /* box front 7.95 */
	ticks(&e, 10, 0.2F);
	if(listed) {
		near_f("side: box front stops at the boat's face", e.pos[2] + 0.3F,
			   b.z1, 1.0e-4F);
		near_f("side: feet unchanged (0.6 is above stepHeight 0.5)",
			   feet_of(&e), (float)FLOOR, 1.0e-4F);
	} else {
		(void)b;
		truth("control side (no boat listed): walks through",
			  e.pos[2] > 9.0F /* the boat's centre */);
	}
}

static void walk_off(void) {
	level();
	struct AABB b = boat_at(6.5F, (float)FLOOR + 1.0F, 8.5F, true);
	struct entity e;
	player_at(&e, 6.5F, b.y2, 8.5F);
	ticks(&e, 20, 0.2F); /* ends at z 12.5, still over the floor */
	truth("walk off: past the boat's edge", e.pos[2] - 0.3F > b.z2);
	near_f("walk off: lands on the floor", feet_of(&e), (float)FLOOR,
		   1.0e-4F);
}

static void inside(void) {
	level();
	(void)boat_at(6.5F, (float)FLOOR + 1.0F, 8.5F, true);
	struct entity e;
	player_at(&e, 6.5F, (float)FLOOR, 8.5F); /* box 101..102.8 around the boat */
	const float z = e.pos[2];
	ticks(&e, 1, 0.2F);
	near_f("inside: a body inside the boat box still moves", e.pos[2],
		   z + 0.2F, 1.0e-5F);
}

/* One stand run: the body in `body`'s world, the boat in `boat`'s list. */
static void xdim_stand(const char* what, const struct clin_world_payload* body,
					   const struct clin_world_payload* boat, bool held) {
	s_world = body->terrain;
	s_boat_list = boat->entities;
	level();
	struct AABB b = boat_at(6.5F, (float)FLOOR + 1.0F, 8.5F, true);
	struct entity e;
	player_at(&e, 6.5F, b.y2, 8.5F);
	ticks(&e, 20, 0.0F);
	near_f(what, feet_of(&e), held ? b.y2 : (float)FLOOR, 1.0e-4F);
}

static void xdim(void) {
	assert(clin_world_payloads_set_enabled(true));
	struct clin_world_payload host, other;
	assert(clin_world_payload_of_slot(0, &host)
		   && clin_world_payload_of_slot(1, &other));
	assert(host.terrain != other.terrain && host.entities != other.entities);
	/* No view scope is entered: the default view is the host's payload. */
	assert(world_view_entities() == host.entities);
	xdim_stand("xdim: guest body, boat only in the HOST's world: not held",
			   &other, &host, false);
	xdim_stand("xdim: guest body, boat in its own world: held", &other,
			   &other, true);
	xdim_stand("xdim: host body, boat only in the GUEST's world: not held",
			   &host, &other, false);
	xdim_stand("xdim: host body, boat in its own world: held", &host, &host,
			   true);
	(void)boat_at(0.0F, 0.0F, 0.0F, false); /* unlist the boat */
	s_world = &gstate.world;
	s_boat_list = gstate.entities;
}

static void predicted(bool with_body) {
	level();
	for(int x = 2; x <= 10; x++)
		for(int z = 2; z <= 14; z++)
			for(int y = FLOOR; y <= FLOOR + 2; y++)
				world_set_block(s_world, x, y, z,
								(struct block_data) {.type = BLOCK_WATER_STILL},
								false);
	struct AABB b = boat_at(6.5F, (float)FLOOR + 1.0F, 8.5F, true);
	const float feet = b.y2;
	struct entity e;
	player_at(&e, 6.5F, feet, 8.5F);
	gstate.players[0].local_player = with_body ? &e : NULL;
	float top_max = b.y2;
	for(int t = 0; t < 40; t++) {
		(void)s_boat.tick_client(&s_boat);
		entity_make_world_bbox(&s_boat, &b);
		if(b.y2 > top_max)
			top_max = b.y2;
	}
	gstate.players[0].local_player = NULL;
	if(with_body) {
		truth("predicted: the client boat never rises into the body",
			  top_max <= feet + 0.005F);
		if(!(top_max <= feet + 0.005F))
			fprintf(stderr, "  feet %.6f top max %.6f\n", (double)feet,
					(double)top_max);
	} else {
		truth("control predicted (no body): the client boat rises",
			  top_max > feet + 0.05F);
	}
	(void)boat_at(0.0F, 0.0F, 0.0F, false);
	level();
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	memset(&gstate, 0, sizeof(gstate));
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	s_world = &gstate.world;
	s_boat_list = gstate.entities;

	stand(false);
	side(false);
	stand(true);
	side(true);
	walk_off();
	inside();
	predicted(false);
	predicted(true);
	xdim();

	if(s_failures) {
		fprintf(stderr, "test_boat_solid_env: %d of %d checks FAILED\n",
				s_failures, s_checks);
		return 1;
	}
	printf("PASS test_boat_solid_env (%d checks)\n", s_checks);
	return 0;
}
