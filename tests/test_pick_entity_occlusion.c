/*
	C56 CART-DISMOUNT (Beta getMouseOver pick): attack_pick and the assist's
	line check pick an entity over a block only when the entity's entry
	distance is strictly below the selected block's hit distance (a tie keeps
	the block), both measured in double from the eye, so the same geometry
	gives the same answer at x = 2,097,152 as at spawn (general knowledge of
	Beta EntityRenderer.getMouseOver, not re-cited). The pick before C56
	cleared the eye -> entity segment with camera_ray_walk, whose per-cell
	test is an UNBOUNDED ray: a segment that merely ENDED in a partial block's
	cell counted that block even when it lay beyond the entity
	(V4-CARTDISMOUNT: the rail under a ridden cart).

	All cases run the REAL attack_pick with ray boxes like
	world_block_intersection's: stone full cube, flat rail 0.125 high, torch
	0.2 x 0.6 x 0.2 centred, bottom slab 0.5 high (the cell test AND, when
	the contract has it, the same boxes through cell_boxes).
	Copied from pickclone f7e846bb6 (C53 rounds 1-3, 32 cases):
	    cart_rider_down, mob_on_rail, torch_past_entry, assist_on_rail;
	    guards stone_between, torch_before, slab_before, slab_under_pass;
	    tie_slab_side (Sol R51), tie_stone_negx, near_miss_slab,
	    near_miss_slab_z262144 (Sol R51b); far_cases at five offsets.
	far_cases (C56): r3 built them from float literals (ox + 1.1F), which
	the 0.25 float step at 2,097,152 rounds to DIFFERENT geometry (1.1 ->
	1.0), so its far "tie" was a real (double) gap there. Here every far
	number is a multiple of 0.25 and each far case is exactly its spawn
	twin: the ties use a fireball (border 1.0, exact), the gaps a zombie at
	quarter-block edges. Offsets: 0, +-262144 and +-2097152 on X, +262144
	and +2097152 on Z.
	New in C56: r51c_slab at every offset and r51c_far_slab verbatim (Sol
	R51c: O = 2097152, eye (O+.5, 1.75, .5), rx pi/2, ry 2.1, bottom slab
	(O,1,0), zombie (O+1.25,1,.2)-(O+1.75,2.8,.8): the slab is hit first and
	wins); far_border_gap (the zombie's 0.1 border is the whole gap to the
	slab: a float border vanishes at 2,097,152, a double one does not).
	Round 2 (Sol R53 BLOCK on 0c1cc91e1): r53_slab at every offset (the
	float block-selection walk misses a slab the double ray hits first at
	2,097,152; the zombie behind it must lose) and fine_border_gap at 0,
	+-262144 X and +262144 Z (a 0.00625 gap below the 1/32 float step there:
	fails on the base cc6fac6ee, like far_border_gap does at 2,097,152).
	Round 3 (Sol R53b BLOCK on 339c5590e): r53b_far_tie at every offset (a
	slab and a fireball face tied at t ~2.5, three cells out: the double
	walk's accumulated boundary skipped the slab's cell).
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "block/aabb.h"
#include "cglm/cglm.h"
#include "entity/monsters_object.h"
#include "game/attack_assist.h"
#include "game/camera.h"

static int failures;
#define CHECK(cond, ...) do { \
	if(!(cond)) { \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
		failures++; \
	} else { \
		printf("ok   "); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while(0)

/* ---- blocks: cell -> local ray box ------------------------------------- */
enum kind { K_STONE, K_RAIL, K_TORCH, K_SLAB };
struct blk {
	int x, y, z;
	enum kind k;
};
#define MAX_B 8
static struct blk blks[MAX_B];
static int n_blks;

static void add_block(int x, int y, int z, enum kind k) {
	assert(n_blks < MAX_B);
	blks[n_blks++] = (struct blk) {x, y, z, k};
}

static struct AABB local_box(enum kind k) {
	switch(k) {
		case K_RAIL: return (struct AABB) {0, 0, 0, 1, 0.125F, 1};
		case K_TORCH: return (struct AABB) {0.4F, 0, 0.4F, 0.6F, 0.6F, 0.6F};
		case K_SLAB: return (struct AABB) {0, 0, 0, 1, 0.5F, 1};
		default: return (struct AABB) {0, 0, 0, 1, 1, 1};
	}
}

#ifdef ATTACK_PICK_HAS_CELL_BOXES
static size_t pick_boxes(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
						 struct AABB* out, size_t cap) {
	(void)user;
	for(int i = 0; i < n_blks; i++) {
		if(blks[i].x != x || blks[i].y != y || blks[i].z != z)
			continue;
		if(cap >= 1)
			out[0] = local_box(blks[i].k);
		return 1;
	}
	return 0;
}
#endif

static bool pick_cell(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
					  struct ray* r, enum side* s) {
	(void)user;
	for(int i = 0; i < n_blks; i++) {
		if(blks[i].x != x || blks[i].y != y || blks[i].z != z)
			continue;
		struct AABB b = local_box(blks[i].k);
		aabb_translate(&b, x, y, z);
		return aabb_intersection_ray(&b, r, s);
	}
	return false;
}

/* ---- entities ------------------------------------------------------------ */
#define MAX_E 4
static struct entity ents[MAX_E];
static struct AABB boxes[MAX_E];
static int n_ents;
static dict_entity_t dict;

static size_t fixture_box(const struct entity* e, struct AABB* out) {
	*out = boxes[e - ents];
	return 1;
}

static void reset(void) {
	dict_entity_reset(dict);
	memset(ents, 0, sizeof(ents));
	n_ents = 0;
	n_blks = 0;
}

static struct entity* add(uint32_t id, enum entity_type type, int monster_id,
						  struct AABB box) {
	assert(n_ents < MAX_E);
	struct entity* e = &ents[n_ents];
	boxes[n_ents] = box;
	n_ents++;
	e->id = id;
	e->type = type;
	e->delay_destroy = -1;
	e->health = 20;
	e->getBoundingBox = fixture_box;
	if(type == ENTITY_MONSTER)
		e->data.monster.id = monster_id;
	dict_entity_set_at(dict, id, e);
	return e;
}

static struct camera_ray_result pick(const struct entity* self, float ex,
									 float ey, float ez, float rx, float ry,
									 int assist) {
	struct camera c;
	memset(&c, 0, sizeof(c));
	c.x = ex;
	c.y = ey;
	c.z = ez;
	c.rx = rx;
	c.ry = ry;
	struct camera_ray_result r;
	memset(&r, 0, sizeof(r));
	attack_pick(&(struct attack_pick_input) {
					.entities = &dict,
					.self = self,
					.camera = &c,
					.cell = pick_cell,
					.cell_user = NULL,
#ifdef ATTACK_PICK_HAS_CELL_BOXES
					.cell_boxes = pick_boxes,
#endif
					.assist_level = assist,
					.remote_session = false,
					.peer = NULL,
				},
				&r);
	return r;
}

#define ID_SELF 0
#define ID_MOB 7

static struct entity* add_self(float ex, float ey, float ez) {
	return add(ID_SELF, ENTITY_LOCAL_PLAYER, 0,
			   (struct AABB) {ex - 0.3F, ey - 1.62F, ez - 0.3F, ex + 0.3F,
							  ey + 0.18F, ez + 0.3F});
}

static void expect_entity(const char* name, struct camera_ray_result r,
						  uint32_t id) {
	CHECK(r.entity_hit && r.entity_id == id && !r.hit,
		  "%s: picks entity %u (got entity_hit=%d id=%u block hit=%d)", name,
		  (unsigned)id, r.entity_hit, (unsigned)r.entity_id, r.hit);
}

static void expect_block(const char* name, struct camera_ray_result r, int x,
						 int y, int z) {
	CHECK(!r.entity_hit && r.hit && r.x == x && r.y == y && r.z == z,
		  "%s: block (%d,%d,%d) wins (got entity_hit=%d id=%u hit=%d at "
		  "%d,%d,%d)", name, x, y, z, r.entity_hit, (unsigned)r.entity_id,
		  r.hit, (int)r.x, (int)r.y, (int)r.z);
}

static void expect_no_entity(const char* name, struct camera_ray_result r) {
	CHECK(!r.entity_hit && r.entity_id == 0,
		  "%s: no entity picked (got entity_hit=%d id=%u hit=%d at %d,%d,%d)",
		  name, r.entity_hit, (unsigned)r.entity_id, r.hit, (int)r.x,
		  (int)r.y, (int)r.z);
}

/* The tie, gap and cart cases at a world offset (ox, oz), every number a
 * multiple of 0.25 so the geometry is the same at every offset. */
static void far_cases(float ox, float oz) {
	char name[64];
	int cx = (int)ox, cz = (int)oz;

	/* far_tie_slab: slab (cx+1,1,cz) side at x ox+1 (t 0.5); a fireball
	 * (border 1.0) whose grown box starts at x ox+2-1 = ox+1: a tie, the
	 * block wins. */
	reset();
	add_block(cx + 1, 1, cz, K_SLAB);
	struct entity* self = add_self(ox + 0.5F, 1.4375F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_FIREBALL, 0,
			  (struct AABB) {ox + 2.0F, 1.5F, oz + 0.25F, ox + 2.5F, 2.5F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "far_tie_slab(%d,%d)", cx, cz);
	expect_block(name, pick(self, ox + 0.5F, 1.4375F, oz + 0.5F, GLM_PI_2f,
							GLM_PI_2f, ATTACK_ASSIST_OFF), cx + 1, 1, cz);

	/* far_tie_stone_negx: stone (cx,1,cz) face x ox+1; the fireball's grown
	 * box ends at x ox+0+1 = ox+1; eye x ox+1.5 looking -X: both t 0.5. */
	reset();
	add_block(cx, 1, cz, K_STONE);
	self = add_self(ox + 1.5F, 1.5F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_FIREBALL, 0,
			  (struct AABB) {ox - 0.5F, 1.0F, oz + 0.25F, ox + 0.0F, 2.0F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "far_tie_stone_negx(%d,%d)", cx, cz);
	expect_block(name, pick(self, ox + 1.5F, 1.5F, oz + 0.5F, -GLM_PI_2f,
							GLM_PI_2f, ATTACK_ASSIST_OFF), cx, 1, cz);

	/* far_gap_slab: the slab side at t 0.5, the zombie's grown box entered at
	 * x ox+0.75-0.1 (t 0.15): the mob is picked. */
	reset();
	add_block(cx + 1, 1, cz, K_SLAB);
	self = add_self(ox + 0.5F, 1.4375F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {ox + 0.75F, 1.5F, oz + 0.25F, ox + 1.25F, 3.25F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "far_gap_slab(%d,%d)", cx, cz);
	expect_entity(name, pick(self, ox + 0.5F, 1.4375F, oz + 0.5F, GLM_PI_2f,
							 GLM_PI_2f, ATTACK_ASSIST_OFF), ID_MOB);

	/* far_border_gap: the zombie's box starts ON the slab face (x ox+1); only
	 * its 0.1 border makes it nearer (t 0.4 < 0.5): the mob is picked. */
	reset();
	add_block(cx + 1, 1, cz, K_SLAB);
	self = add_self(ox + 0.5F, 1.4375F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {ox + 1.0F, 1.5F, oz + 0.25F, ox + 1.5F, 3.25F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "far_border_gap(%d,%d)", cx, cz);
	expect_entity(name, pick(self, ox + 0.5F, 1.4375F, oz + 0.5F, GLM_PI_2f,
							 GLM_PI_2f, ATTACK_ASSIST_OFF), ID_MOB);

	/* far_cart_rider_down (Sol: eye X 2097152.5): the rider looks down
	 * (pitch 3.0) into its own railed cart: grown top 4.95 -> t 0.556, the
	 * rail under it at t ~1.39. */
	reset();
	add_block(cx, 4, cz + 2, K_RAIL);
	self = add_self(ox + 0.5F, 5.5F, oz + 2.5F);
	(void)add(4, ENTITY_MINECART, 0,
			  (struct AABB) {ox + 0.0F, 4.15F, oz + 2.0F, ox + 1.0F, 4.85F,
							 oz + 3.0F});
	snprintf(name, sizeof(name), "far_cart_rider_down(%d,%d)", cx, cz);
	expect_entity(name, pick(self, ox + 0.5F, 5.5F, oz + 2.5F, 0.0F, 3.0F,
							 ATTACK_ASSIST_OFF), 4);

	/* r51c_slab (Sol R51c geometry, here at every offset): the eye is in the
	 * bottom slab's cell above it, looking +X and down (ry 2.1): the slab top
	 * is hit at t ~0.495, the zombie's grown box at t ~0.75: the slab wins. */
	reset();
	add_block(cx, 1, cz, K_SLAB);
	self = add_self(ox + 0.5F, 1.75F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {ox + 1.25F, 1.0F, oz + 0.25F, ox + 1.75F, 2.75F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "r51c_slab(%d,%d)", cx, cz);
	expect_block(name, pick(self, ox + 0.5F, 1.75F, oz + 0.5F, GLM_PI_2f,
							2.1F, ATTACK_ASSIST_OFF), cx, 1, cz);

	/* r53_slab (Sol R53, round 2): eye (ox+.5, 1.875, oz+.5) looking +X and
	 * down (ry 1.82047534): the double ray enters the slab (cx+1,1,cz) top at
	 * t 1.517648, the zombie's grown box at t 1.702801. At 2,097,152 the
	 * FLOAT block-selection walk passes beside the slab; the entity must
	 * still lose. At spawn the walk selects the slab. */
	reset();
	add_block(cx + 1, 1, cz, K_SLAB);
	self = add_self(ox + 0.5F, 1.875F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {ox + 2.25F, 1.0F, oz + 0.25F, ox + 2.75F, 2.75F,
							 oz + 0.75F});
	snprintf(name, sizeof(name), "r53_slab(%d,%d)", cx, cz);
	{
		struct camera_ray_result r = pick(self, ox + 0.5F, 1.875F, oz + 0.5F,
										  GLM_PI_2f, 1.82047534F,
										  ATTACK_ASSIST_OFF);
		if(cx == 0 && cz == 0)
			expect_block(name, r, 1, 1, 0);
		else
			expect_no_entity(name, r);
	}

	/* r53b_far_tie (Sol R53b, round 3): eye (ox+.5, 1.4375, oz+.5) looking
	 * +X; slab (cx+3,1,cz) side at x ox+3; a fireball (border 1.0) box
	 * (ox+4,1.5,oz)-(ox+5,2.5,oz+1), grown face at x ox+3: both entered at
	 * the same t (~2.5). An ACCUMULATED cell boundary drifted past that t and
	 * the walk stopped before the slab's cell; the tie must keep the block. */
	reset();
	add_block(cx + 3, 1, cz, K_SLAB);
	self = add_self(ox + 0.5F, 1.4375F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_FIREBALL, 0,
			  (struct AABB) {ox + 4.0F, 1.5F, oz + 0.0F, ox + 5.0F, 2.5F,
							 oz + 1.0F});
	snprintf(name, sizeof(name), "r53b_far_tie(%d,%d)", cx, cz);
	expect_block(name, pick(self, ox + 0.5F, 1.4375F, oz + 0.5F, GLM_PI_2f,
							GLM_PI_2f, ATTACK_ASSIST_OFF), cx + 3, 1, cz);
}

/* Round 2: a gap smaller than the float step at +-262144 (1/32) but real in
 * double: the zombie's box starts 3/32 past the slab face, so its 0.1F
 * border puts its entry 0.00625 in FRONT of the slab: the mob is picked.
 * A float border rounds the entry onto the face (a tie, block). Every
 * number is a multiple of 1/32, exact at these offsets. */
static void fine_cases(float ox, float oz) {
	char name[64];
	int cx = (int)ox, cz = (int)oz;
	reset();
	add_block(cx + 1, 1, cz, K_SLAB);
	struct entity* self = add_self(ox + 0.5F, 1.4375F, oz + 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {ox + 1.09375F, 1.5F, oz + 0.25F, ox + 1.59375F,
							 3.25F, oz + 0.75F});
	snprintf(name, sizeof(name), "fine_border_gap(%d,%d)", cx, cz);
	expect_entity(name, pick(self, ox + 0.5F, 1.4375F, oz + 0.5F, GLM_PI_2f,
							 GLM_PI_2f, ATTACK_ASSIST_OFF), ID_MOB);
}

int main(void) {
	dict_entity_init(dict);

	/* cart_rider_down (V4): rails (-1,4,2), (0,4,2); the rider (self = the
	 * host) looks at pitch 3.0 into its own cart. Grown cart top 4.95 ->
	 * t 0.556; the rail under it is hit at t ~1.39. */
	reset();
	add_block(-1, 4, 2, K_RAIL);
	add_block(0, 4, 2, K_RAIL);
	struct entity* host = add_self(-0.341F, 5.5F, 2.5F);
	(void)add(4, ENTITY_MINECART, 0,
			  (struct AABB) {-0.831F, 4.15F, 2.01F, 0.149F, 4.85F, 2.99F});
	expect_entity("cart_rider_down", pick(host, -0.341F, 5.5F, 2.5F, 0.0F,
										  3.0F, ATTACK_ASSIST_OFF), 4);

	/* mob_on_rail: zombie standing on a rail at (0,1,2), eye above-front;
	 * the box is entered at y ~1.81 (rail cell), the rail at t ~2.83. */
	reset();
	add_block(0, 1, 2, K_RAIL);
	struct entity* self = add_self(0.5F, 3.5F, 1.0F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.125F, 2.2F, 0.8F, 2.925F, 2.8F});
	expect_entity("mob_on_rail", pick(self, 0.5F, 3.5F, 1.0F, 0.0F,
									  atan2f(1.5F, -2.3F), ATTACK_ASSIST_OFF),
				  ID_MOB);

	/* torch_past_entry: torch (0,1,2) z 2.4-2.6; the mob's grown box is
	 * entered at z 2.1 (same cell, t 1.6), the torch at t 1.9. */
	reset();
	add_block(0, 1, 2, K_TORCH);
	self = add_self(0.5F, 1.3F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.0F, 2.2F, 0.8F, 2.8F, 2.8F});
	expect_entity("torch_past_entry", pick(self, 0.5F, 1.3F, 0.5F, 0.0F,
										   GLM_PI_2f, ATTACK_ASSIST_OFF),
				  ID_MOB);

	/* torch_before: the same torch, the mob farther (grown entry z 2.7). */
	reset();
	add_block(0, 1, 2, K_TORCH);
	self = add_self(0.5F, 1.3F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.0F, 2.8F, 0.8F, 2.8F, 3.4F});
	expect_block("torch_before", pick(self, 0.5F, 1.3F, 0.5F, 0.0F,
									  GLM_PI_2f, ATTACK_ASSIST_OFF), 0, 1, 2);

	/* stone_between: a full cube at (0,1,1) between eye and mob. */
	reset();
	add_block(0, 1, 1, K_STONE);
	self = add_self(0.5F, 1.5F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.0F, 2.2F, 0.8F, 2.8F, 2.8F});
	expect_block("stone_between", pick(self, 0.5F, 1.5F, 0.5F, 0.0F,
									   GLM_PI_2f, ATTACK_ASSIST_OFF), 0, 1, 1);

	/* slab_before: eye ray at y 1.25 hits the slab's side at z 2 (t 1.5);
	 * the mob's grown box is entered at z 2.8. */
	reset();
	add_block(0, 1, 2, K_SLAB);
	self = add_self(0.5F, 1.25F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.0F, 2.9F, 0.8F, 2.8F, 3.5F});
	expect_block("slab_before", pick(self, 0.5F, 1.25F, 0.5F, 0.0F,
									 GLM_PI_2f, ATTACK_ASSIST_OFF), 0, 1, 2);

	/* slab_under_pass: the same at y 1.75, over the slab's top. */
	reset();
	add_block(0, 1, 2, K_SLAB);
	self = add_self(0.5F, 1.75F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.2F, 1.0F, 2.9F, 0.8F, 2.8F, 3.5F});
	expect_entity("slab_under_pass", pick(self, 0.5F, 1.75F, 0.5F, 0.0F,
										  GLM_PI_2f, ATTACK_ASSIST_OFF),
				  ID_MOB);

	/* tie_slab_side (Sol R51): slab (1,1,0) side at x 1.0; the zombie's
	 * grown box starts at x 1.1F - 0.1F == 1.0F; eye x 0.5 looking +X: both
	 * at t 0.5. Beta keeps the block. */
	reset();
	add_block(1, 1, 0, K_SLAB);
	self = add_self(0.5F, 1.4375F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {1.1F, 1.5F, 0.2F, 1.7F, 3.3F, 0.8F});
	expect_block("tie_slab_side", pick(self, 0.5F, 1.4375F, 0.5F, GLM_PI_2f,
									   GLM_PI_2f, ATTACK_ASSIST_OFF), 1, 1, 0);

	/* tie_stone_negx: stone (0,1,0), face x 1.0; the mob's grown box ends at
	 * x 0.9F + 0.1F == 1.0F; eye x 1.5 looking -X: both at t 0.5. */
	reset();
	add_block(0, 1, 0, K_STONE);
	self = add_self(1.5F, 1.5F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {0.3F, 1.0F, 0.2F, 0.9F, 2.8F, 0.8F});
	expect_block("tie_stone_negx", pick(self, 1.5F, 1.5F, 0.5F, -GLM_PI_2f,
										GLM_PI_2f, ATTACK_ASSIST_OFF), 0, 1, 0);

	/* near_miss_slab: Sol's slab, the zombie 0.05 nearer (grown entry
	 * x 0.95, t 0.45 < 0.5): the mob is picked. */
	reset();
	add_block(1, 1, 0, K_SLAB);
	self = add_self(0.5F, 1.4375F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {1.05F, 1.5F, 0.2F, 1.65F, 3.3F, 0.8F});
	expect_entity("near_miss_slab", pick(self, 0.5F, 1.4375F, 0.5F, GLM_PI_2f,
										 GLM_PI_2f, ATTACK_ASSIST_OFF),
				  ID_MOB);

	/* Sol R51b: near_miss_slab moved +262144 on Z (entry t 0.45, slab 0.5). */
	reset();
	add_block(1, 1, 262144, K_SLAB);
	self = add_self(0.5F, 1.4375F, 262144.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {1.05F, 1.5F, 262144.2F, 1.65F, 3.3F, 262144.8F});
	expect_entity("near_miss_slab_z262144",
				  pick(self, 0.5F, 1.4375F, 262144.5F, GLM_PI_2f, GLM_PI_2f,
					   ATTACK_ASSIST_OFF), ID_MOB);

	far_cases(0.0F, 0.0F);
	far_cases(262144.0F, 0.0F);
	far_cases(-262144.0F, 0.0F);
	far_cases(0.0F, 262144.0F);
	far_cases(2097152.0F, 0.0F);
	far_cases(-2097152.0F, 0.0F);
	far_cases(0.0F, 2097152.0F);
	fine_cases(0.0F, 0.0F);
	fine_cases(262144.0F, 0.0F);
	fine_cases(-262144.0F, 0.0F);
	fine_cases(0.0F, 262144.0F);

	/* Sol R51c, verbatim: O = 2097152 (z .2F/.8F only decide that the ray
	 * passes inside the box). */
	reset();
	add_block(2097152, 1, 0, K_SLAB);
	self = add_self(2097152.5F, 1.75F, 0.5F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_ZOMBIE,
			  (struct AABB) {2097153.25F, 1.0F, 0.2F, 2097153.75F, 2.8F, 0.8F});
	expect_block("r51c_far_slab", pick(self, 2097152.5F, 1.75F, 0.5F,
									   GLM_PI_2f, 2.1F, ATTACK_ASSIST_OFF),
				 2097152, 1, 0);

	/* assist_on_rail: a small slime on a rail at (0,0,2); the direct ray
	 * (rx 8 deg, ry 135 deg) misses it and every block within 4.0; the
	 * nearest box point is ~3.0 deg off (Normal = 6). The corrected ray ends
	 * inside the slime, in the rail's cell, and would go on into the rail:
	 * the rail lies beyond the slime's entry point. */
	reset();
	add_block(0, 0, 2, K_RAIL);
	self = add_self(0.525F, 2.2F, 1.0F);
	(void)add(ID_MOB, ENTITY_MONSTER, MONSTER_SLIME_SMALL,
			  (struct AABB) {0.4F, 0.125F, 2.5F, 0.65F, 0.375F, 2.75F});
	struct camera_ray_result a
		= pick(self, 0.525F, 2.2F, 1.0F, glm_rad(8.0F), glm_rad(135.0F),
			   ATTACK_ASSIST_NORMAL);
	CHECK(!a.entity_hit && !a.hit && a.assist_hit && a.assist_entity_id == ID_MOB,
		  "assist_on_rail: assist names the slime (got entity_hit=%d hit=%d "
		  "assist_hit=%d id=%u)", a.entity_hit, a.hit, a.assist_hit,
		  (unsigned)a.assist_entity_id);

	dict_entity_clear(dict);
	printf("test_pick_entity_occlusion: %s (%d failure%s)\n",
		   failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
