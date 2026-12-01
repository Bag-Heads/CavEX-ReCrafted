/*
	C52 VEHICLE robot reach: the host_vehicle_smoke_8m guest must reach and
	aim at a vehicle the way a player 2 would under Beta's pick
	(EntityRenderer.getMouseOver: entity reach min(block hit, 3.0), boxes
	grown by 0.1, nearest box wins -- attack_pick, unchanged here).

	The scenes are the boxes V3-GUESTUI logged on the PC rig (anchor 0,3,0:
	floor y 3, basin x -2..-1 z 0..1, pen fences at y 4, rails (-1,4,2) and
	(0,4,2), stone (-2,4,2)), fed to the REAL attack_pick:
	  - cart (host riding) from the p0 fixture eye: entry 3.14 m -> no hit;
	  - occupied boat: the centre line meets the rider -> pick = host id 0;
	  - empty pig in the pen's far corner: 4.15 m -> no hit;
	  - ridden pig in the pen (rider over the back, fences around).
	GREEN: vehicle_smoke_guest_stand() from the fixture eye gives a stand and
	an aim with which the real pick, from that stand, names the vehicle. RED
	(the fix removed: stay at the fixture spot, aim at the old centre point)
	fails the cart, boat and pig cases.
*/

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "block/aabb.h"
#include "game/attack_assist.h"
#include "game/camera.h"
#include "game/vehicle_smoke_script.h"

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

enum { ID_HOST = 0, ID_GUEST = 1, ID_BOAT = 2, ID_PIG = 3, ID_CART = 4 };

/* ---- the fixture's blocks ------------------------------------------------ */
static uint8_t fx_cell(int x, int y, int z) {
	if(y < 3)
		return VEHICLE_SMOKE_CELL_SOLID;
	if(y == 3)
		return (x == -2 || x == -1) && (z == 0 || z == 1)
			? VEHICLE_SMOKE_CELL_FLUID : VEHICLE_SMOKE_CELL_SOLID;
	/* r3 (vsp_sl_plan): the pen's north-wall cell (A+2, A-1) is an open
	 * wooden door, both halves (read back on the PC run: type 64, meta 7/15) */
	if(x == 2 && z == -1 && (y == 4 || y == 5))
		return VEHICLE_SMOKE_CELL_DOOR;
	if(y == 4) {
		if((x >= 1 && x <= 4 && (z == -1 || z == 2))
		   || ((x == 1 || x == 4) && (z == 0 || z == 1)))
			return VEHICLE_SMOKE_CELL_SOLID; /* fence */
		if((x == -1 || x == 0) && z == 2)
			return VEHICLE_SMOKE_CELL_LOW; /* rail, meta 1 */
		if(x == -2 && z == 2)
			return VEHICLE_SMOKE_CELL_SOLID; /* end stop */
	}
	return VEHICLE_SMOKE_CELL_OPEN;
}

/* r7: the blocks that occlude the server's sight line: every full solid
 * (floor, the stone end stop); a fence does not (los.h: thin decorations
 * pass, as Beta's tiny-AABB miss) */
static bool scene_opaque(void* user, int x, int y, int z) {
	(void)user;
	if(fx_cell(x, y, z) != VEHICLE_SMOKE_CELL_SOLID)
		return false;
	return y <= 3 || (x == -2 && y == 4 && z == 2);
}

static uint8_t scene_cell(void* user, int x, int y, int z) {
	(void)user;
	return fx_cell(x, y, z);
}

/* The client's ray boxes for the same cells (world_block_intersection): a
 * fence's ray box is the full cube, a flat rail 0.125, water none. */
static bool pick_cell(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
					  struct ray* r, enum side* s) {
	(void)user;
	uint8_t c = fx_cell(x, y, z);
	if(c != VEHICLE_SMOKE_CELL_SOLID && c != VEHICLE_SMOKE_CELL_LOW)
		return false;
	struct AABB b = {x, y, z, x + 1,
					 y + (c == VEHICLE_SMOKE_CELL_LOW ? 0.125F : 1.0F), z + 1};
	return aabb_intersection_ray(&b, r, s);
}

/* ---- r10: the re-laid fixture (server_local.c vsp_sl_plan, anchor 0,3,0) ---
 * basin x -2..-1 z -1..0; north-south rails (0,4,0) (0,4,1), stone stop
 * (0,4,-1), the pen's east fence (0,4,2) as the other stop; pen interior
 * x -2..-1, z 2; open doors (panel on the cell's west edge) at (-2,*,1),
 * (-2,*,3) and (-1,*,3); fences (-1,4,1) (-3,4,2) (0,4,2) (-3,4,3) (0,4,3).
 * tests/test_vehicle_smoke_script.c case_fixture reads the same cells back
 * from the real fixture. */
enum { FX2_FENCE = 16, FX2_STONE = 17 };
static int fx2_block(int x, int y, int z) {
	if(y < 3)
		return VEHICLE_SMOKE_CELL_SOLID;
	if(y == 3)
		return (x == -2 || x == -1) && (z == -1 || z == 0)
			? VEHICLE_SMOKE_CELL_FLUID : VEHICLE_SMOKE_CELL_SOLID;
	if((y == 4 || y == 5)
	   && ((x == -2 && (z == 1 || z == 3)) || (x == -1 && z == 3)))
		return VEHICLE_SMOKE_CELL_DOOR;
	if(y == 4) {
		if(((x == -3 || x == 0) && (z == 2 || z == 3)) || (x == -1 && z == 1))
			return FX2_FENCE;
		if(x == 0 && z == -1)
			return FX2_STONE;
		if(x == 0 && (z == 0 || z == 1))
			return VEHICLE_SMOKE_CELL_LOW;
	}
	return VEHICLE_SMOKE_CELL_OPEN;
}

static uint8_t scene_cell2(void* user, int x, int y, int z) {
	(void)user;
	int b = fx2_block(x, y, z);
	return (uint8_t)(b >= FX2_FENCE ? VEHICLE_SMOKE_CELL_SOLID : b);
}

/* the server's sight line: full solids occlude, fences and doors do not */
static bool scene_opaque2(void* user, int x, int y, int z) {
	(void)user;
	int b = fx2_block(x, y, z);
	return b == VEHICLE_SMOKE_CELL_SOLID || b == FX2_STONE;
}

static bool record_opaque2(int x, int y, int z, void* user) {
	return scene_opaque2(user, x, y, z);
}

/* the client's ray boxes: fence and stone full cubes, a flat rail 0.125, an
 * open door its panel (block_door.c state 0: x 0..0.1875), water none */
static bool pick_cell2(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
					   struct ray* r, enum side* s) {
	(void)user;
	int c = fx2_block(x, y, z);
	if(c == VEHICLE_SMOKE_CELL_OPEN || c == VEHICLE_SMOKE_CELL_FLUID)
		return false;
	struct AABB b = {x, y, z,
					 x + (c == VEHICLE_SMOKE_CELL_DOOR ? 0.1875F : 1.0F),
					 y + (c == VEHICLE_SMOKE_CELL_LOW ? 0.125F : 1.0F), z + 1};
	return aabb_intersection_ray(&b, r, s);
}

/* the same boxes, cell-local, for attack_pick's block-vs-entity distance
 * (without them a cell the ray touches counts as its whole cube: a cart on
 * its rail would always lose to the rail's cell) */
static size_t pick_boxes2(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
						  struct AABB* out, size_t cap) {
	(void)user;
	int c = fx2_block(x, y, z);
	if(c == VEHICLE_SMOKE_CELL_OPEN || c == VEHICLE_SMOKE_CELL_FLUID)
		return 0;
	if(cap)
		out[0] = (struct AABB) {0, 0, 0,
								c == VEHICLE_SMOKE_CELL_DOOR ? 0.1875F : 1.0F,
								c == VEHICLE_SMOKE_CELL_LOW ? 0.125F : 1.0F, 1};
	return 1;
}

static bool (*s_pick_cell)(void*, w_coord_t, w_coord_t, w_coord_t, struct ray*,
						   enum side*) = pick_cell;
static attack_cell_boxes_fn s_pick_boxes; /* NULL: the logged old scenes */

/* ---- entities ------------------------------------------------------------ */
#define MAX_E 8
static struct entity ents[MAX_E];
static struct AABB boxes[MAX_E];
static int n_ents;
static dict_entity_t dict;

static size_t fixture_box(const struct entity* e, struct AABB* out) {
	*out = boxes[e - ents];
	return 1;
}

static struct entity* add(uint32_t id, enum entity_type type, const float b[6]) {
	assert(n_ents < MAX_E);
	struct entity* e = &ents[n_ents];
	boxes[n_ents] = (struct AABB) {b[0], b[1], b[2], b[3], b[4], b[5]};
	n_ents++;
	e->id = id;
	e->type = type;
	e->delay_destroy = -1;
	e->health = 20;
	e->getBoundingBox = fixture_box;
	dict_entity_set_at(dict, id, e);
	return e;
}

static const float BOAT[6] = {-2.42F, 4.00F, 0.15F, -0.92F, 4.60F, 1.65F};
static const float PIG_HOME[6] = {2.05F, 4.00F, 0.55F, 2.95F, 4.90F, 1.45F};
static const float CART[6] = {-0.76F, 4.15F, 2.01F, 0.22F, 4.85F, 2.99F};
static const float HOST_COLUMN[6] = {0.2F, 4.0F, 0.2F, 0.8F, 5.8F, 0.8F};
static const float FIXTURE_EYE[3] = {-0.58F, 5.62F, -1.12F};

struct scene {
	const char* name;
	uint32_t target;
	enum vsp_kind kind;
	float boat[6], pig[6], cart[6], host[6];
	float eye[3];       /* where the old robot stood (logged) */
	float old_aim[3];   /* where it aimed (vs_target_point, logged) */
	bool old_expect_id; /* the logged old pick: an entity id ... */
	uint32_t old_id;    /* ... this one; else no entity hit */
};

static struct entity* build(const struct scene* sc, const float guest_eye[3]) {
	dict_entity_reset(dict);
	memset(ents, 0, sizeof(ents));
	n_ents = 0;
	struct entity* host = add(ID_HOST, ENTITY_LOCAL_PLAYER, sc->host);
	const float g[6] = {guest_eye[0] - 0.3F, guest_eye[1] - 1.62F,
						guest_eye[2] - 0.3F, guest_eye[0] + 0.3F,
						guest_eye[1] + 0.18F, guest_eye[2] + 0.3F};
	(void)add(ID_GUEST, ENTITY_LOCAL_PLAYER, g);
	(void)add(ID_BOAT, ENTITY_BOAT, sc->boat);
	(void)add(ID_PIG, ENTITY_MONSTER, sc->pig);
	(void)add(ID_CART, ENTITY_MINECART, sc->cart);
	return host;
}

/* The real pick from `eye` looking at `aim`, the guest pane's view. */
static struct camera_ray_result pick(const struct scene* sc, const float eye[3],
									 const float aim[3]) {
	struct entity* host = build(sc, eye);
	struct camera c;
	memset(&c, 0, sizeof(c));
	c.x = eye[0];
	c.y = eye[1];
	c.z = eye[2];
	float dx = aim[0] - eye[0], dy = aim[1] - eye[1], dz = aim[2] - eye[2];
	c.rx = atan2f(dx, dz); /* vs_aim */
	c.ry = atan2f(sqrtf(dx * dx + dz * dz), dy);
	struct camera_ray_result r;
	memset(&r, 0, sizeof(r));
	attack_pick(&(struct attack_pick_input) {
					.entities = &dict,
					.self = &ents[1],
					.camera = &c,
					.cell = s_pick_cell,
					.cell_user = NULL,
					.cell_boxes = s_pick_boxes,
					.assist_level = ATTACK_ASSIST_OFF,
					.remote_session = false,
					.peer = host,
				},
				&r);
	return r;
}

/* r10: the HOST's own pick (self = the host body at `eye`; the other player
 * is sc->host's box, the pane's pick peer). */
static struct camera_ray_result pick_host(const struct scene* sc,
										  const float eye[3], const float aim[3]) {
	dict_entity_reset(dict);
	memset(ents, 0, sizeof(ents));
	n_ents = 0;
	const float body[6] = {eye[0] - 0.3F, eye[1] - 1.62F, eye[2] - 0.3F,
						   eye[0] + 0.3F, eye[1] + 0.18F, eye[2] + 0.3F};
	struct entity* self = add(ID_HOST, ENTITY_LOCAL_PLAYER, body);
	struct entity* other = add(ID_GUEST, ENTITY_LOCAL_PLAYER, sc->host);
	(void)add(ID_BOAT, ENTITY_BOAT, sc->boat);
	(void)add(ID_PIG, ENTITY_MONSTER, sc->pig);
	(void)add(ID_CART, ENTITY_MINECART, sc->cart);
	struct camera c;
	memset(&c, 0, sizeof(c));
	c.x = eye[0];
	c.y = eye[1];
	c.z = eye[2];
	float dx = aim[0] - eye[0], dy = aim[1] - eye[1], dz = aim[2] - eye[2];
	c.rx = atan2f(dx, dz);
	c.ry = atan2f(sqrtf(dx * dx + dz * dz), dy);
	struct camera_ray_result r;
	memset(&r, 0, sizeof(r));
	attack_pick(&(struct attack_pick_input) {
					.entities = &dict,
					.self = self,
					.camera = &c,
					.cell = s_pick_cell,
					.cell_user = NULL,
					.cell_boxes = s_pick_boxes,
					.assist_level = ATTACK_ASSIST_OFF,
					.remote_session = false,
					.peer = other,
				},
				&r);
	return r;
}

static void reach_scene(const struct scene* sc,
						struct vehicle_smoke_reach_scene* out) {
	memset(out, 0, sizeof(*out));
	out->kind = (uint8_t)sc->kind;
	const float* t = sc->target == ID_BOAT ? sc->boat
		: sc->target == ID_PIG ? sc->pig : sc->cart;
	memcpy(out->target, t, sizeof(out->target));
	if(sc->target != ID_BOAT)
		memcpy(out->occ[out->n_occ++], sc->boat, sizeof(out->occ[0]));
	if(sc->target != ID_PIG)
		memcpy(out->occ[out->n_occ++], sc->pig, sizeof(out->occ[0]));
	if(sc->target != ID_CART)
		memcpy(out->occ[out->n_occ++], sc->cart, sizeof(out->occ[0]));
	memcpy(out->occ[out->n_occ++], sc->host, sizeof(out->occ[0]));
	out->cell = scene_cell;
}

static void run_scene(const struct scene* sc) {
	/* 1. the logged failure reproduces through the real pick */
	struct camera_ray_result o = pick(sc, sc->eye, sc->old_aim);
	if(sc->old_expect_id)
		CHECK(o.entity_hit && o.entity_id == sc->old_id,
			  "%s: old stand+aim picks id %u (logged), got hit=%d id=%u",
			  sc->name, (unsigned)sc->old_id, o.entity_hit,
			  (unsigned)o.entity_id);
	else
		CHECK(!o.entity_hit, "%s: old stand+aim picks no entity (logged), got "
			  "hit=%d id=%u", sc->name, o.entity_hit, (unsigned)o.entity_id);
	/* 2. the new stand + aim from the same start: the real pick names the
	 * vehicle from the planned stand */
	struct vehicle_smoke_reach_scene rs;
	reach_scene(sc, &rs);
	struct vehicle_smoke_reach r;
	enum vehicle_smoke_reach_code code
		= vehicle_smoke_guest_stand(&rs, sc->eye, &r);
	CHECK(code == VEHICLE_SMOKE_REACH_OK, "%s: a stand is found (code %d)",
		  sc->name, (int)code);
	const float eye2[3] = {r.stand[0], sc->eye[1], r.stand[1]};
	struct camera_ray_result n = pick(sc, eye2, r.aim);
	CHECK(n.entity_hit && n.entity_id == sc->target,
		  "%s: stand (%.2f,%.2f) aim (%.2f,%.2f,%.2f) entry %.2f -> pick "
		  "hit=%d id=%u (want %u)", sc->name, r.stand[0], r.stand[1], r.aim[0],
		  r.aim[1], r.aim[2], r.entry, n.entity_hit, (unsigned)n.entity_id,
		  (unsigned)sc->target);
	CHECK(r.entry <= VEHICLE_SMOKE_GUEST_REACH,
		  "%s: modelled entry %.2f within the robot reach %.2f", sc->name,
		  r.entry, VEHICLE_SMOKE_GUEST_REACH);
	/* 3. the walk: legs end at the stand, and a walk back home exists */
	bool legs = r.n_route == 0 ? (r.stand[0] == sc->eye[0]
								  && r.stand[1] == sc->eye[2])
		: (r.route[r.n_route - 1][0] == r.stand[0]
		   && r.route[r.n_route - 1][1] == r.stand[1]);
	CHECK(legs, "%s: %u legs end at the stand", sc->name, r.n_route);
	const float home[2] = {sc->eye[0], sc->eye[2]};
	struct vehicle_smoke_reach h;
	CHECK(r.n_route == 0
			  || vehicle_smoke_guest_route(&rs, eye2, home, &h)
				  == VEHICLE_SMOKE_REACH_OK,
		  "%s: a walk back to the fixture spot exists", sc->name);
}

static void copy6(float d[6], const float s[6]) {
	memcpy(d, s, 6 * sizeof(float));
}

/* ---- r10: every hop on the re-laid fixture, through the real pick ----------
 * Poses: the boat anywhere it floats in the 2x2 basin (centre x -1.25..-0.75,
 * z -0.25..0.25, bob 3.86..4.0) with its rider's seat 0.4 m to any side
 * (Beta EntityBoat.updateRiderPosition: cos/sin(yaw) * 0.4); the pig anywhere
 * in the 2x1 pen (centre x -1.55..-0.45, z 2.45..2.55); the cart anywhere
 * between its stops (z 0.49..1.51). Seats as measured on the PC tapes: boat
 * box bottom + 1.62, pig y + 2.295, cart y + 1.0. */
enum { FX2_FOOT = 3 };
struct fx2_pose {
	float bx, by, bz; /* boat centre x/z, box bottom y */
	float sx, sz;     /* the boat rider's seat offset */
	float pc, pz;     /* pig centre */
	float cz;         /* cart centre z */
};
static const float FX2_P2[6] = {1.3F, 4.0F, 0.2F, 1.9F, 5.8F, 0.8F};
static const float FX2_HOSTCELL[6] = {0.2F, 4.0F, 0.2F, 0.8F, 5.8F, 0.8F};
static const float FX2_H1_EYE[3] = {1.6F, 5.62F, 0.5F};

static void fx2_boxes(const struct fx2_pose* p, float box[3][6]) {
	const float boat[6] = {p->bx - 0.75F, p->by, p->bz - 0.75F,
						   p->bx + 0.75F, p->by + 0.6F, p->bz + 0.75F};
	const float pig[6] = {p->pc - 0.45F, 4.0F, p->pz - 0.45F,
						  p->pc + 0.45F, 4.9F, p->pz + 0.45F};
	const float cart[6] = {0.01F, 4.15F, p->cz - 0.49F,
						   0.99F, 4.85F, p->cz + 0.49F};
	memcpy(box[VSP_BOAT], boat, sizeof(boat));
	memcpy(box[VSP_PIG], pig, sizeof(pig));
	memcpy(box[VSP_CART], cart, sizeof(cart));
}

static void fx2_eye(const struct fx2_pose* p, int from, float eye[3]) {
	const float e[4][3] = {
		[VSP_BOAT] = {p->bx + p->sx, p->by + 1.62F, p->bz + p->sz},
		[VSP_PIG] = {p->pc, 6.295F, p->pz},
		[VSP_CART] = {0.5F, 5.5F, p->cz},
		[FX2_FOOT] = {0.5F, 5.62F, 0.5F},
	};
	memcpy(eye, e[from], sizeof(e[0]));
}

/* the far end of the server's sight line: the origin, a pig's eye */
static void fx2_origin(const struct fx2_pose* p, int to, float o[3]) {
	const float t[3][3] = {
		[VSP_BOAT] = {p->bx, p->by + 0.3F, p->bz},
		[VSP_PIG] = {p->pc, 4.0F + 0.9F * 0.85F, p->pz},
		[VSP_CART] = {0.5F, 4.5F, p->cz},
	};
	memcpy(o, t[to], sizeof(t[0]));
}

/* one hop in one pose: the robot's host aim, then the real pick from the
 * seat. true = the pick names the target inside VEHICLE_SMOKE_HOST_REACH. */
/* The entry limit of a sweep and its boat seats. The robot steers the boat
 * along +-X only, so its seat sits 0.4 m east or west of the boat's centre
 * (FX2_SO 0..1): those poses must clear VEHICLE_SMOKE_HOST_REACH (2.8 m).
 * A boat turned 90 degrees (seat north or south, FX2_SO 2..3; the robot
 * never steers there) is held to the product's own 3.0 m. */
static float s_fx2_reach = VEHICLE_SMOKE_HOST_REACH;
static int s_fx2_seat0 = 0, s_fx2_seat1 = 1;
static int s_fx2_why; /* 0 ok; 1..5 the model's code; 10 + id the real pick
						* named another entity; 9 it named none */
static bool fx2_hop(const struct fx2_pose* p, int from, int to, float* entry) {
	static const uint32_t ids[3] = {[VSP_BOAT] = ID_BOAT, [VSP_PIG] = ID_PIG,
									[VSP_CART] = ID_CART};
	float box[3][6], eye[3];
	fx2_boxes(p, box);
	fx2_eye(p, from, eye);
	struct vehicle_smoke_reach_scene rs;
	memset(&rs, 0, sizeof(rs));
	rs.kind = (uint8_t)to;
	memcpy(rs.target, box[to], sizeof(box[0]));
	for(int k = 0; k < 3; k++)
		if(k != to)
			memcpy(rs.occ[rs.n_occ++], box[k], sizeof(box[0]));
	memcpy(rs.occ[rs.n_occ++], FX2_P2, sizeof(FX2_P2));
	rs.cell = scene_cell2;
	rs.opaque = scene_opaque2;
	rs.sight = true;
	fx2_origin(p, to, rs.sight_to);
	rs.reach = s_fx2_reach;
	rs.grid = VEHICLE_SMOKE_HOST_GRID;
	struct vehicle_smoke_reach r;
	enum vehicle_smoke_reach_code c = vehicle_smoke_guest_aim(&rs, eye, &r);
	*entry = r.entry;
	s_fx2_why = (int)c;
	if(c != VEHICLE_SMOKE_REACH_OK)
		return false;
	struct scene hs;
	memset(&hs, 0, sizeof(hs));
	memcpy(hs.boat, box[VSP_BOAT], sizeof(box[0]));
	memcpy(hs.pig, box[VSP_PIG], sizeof(box[0]));
	memcpy(hs.cart, box[VSP_CART], sizeof(box[0]));
	memcpy(hs.host, FX2_P2, sizeof(FX2_P2));
	struct camera_ray_result h = pick_host(&hs, eye, r.aim);
	if(h.entity_hit && h.entity_id == ids[to])
		return true;
	s_fx2_why = h.entity_hit ? 10 + (int)h.entity_id : 9;
	return false;
}

static const float FX2_BX[3] = {-1.25F, -1.0F, -0.75F};
static const float FX2_BZ[3] = {-0.25F, 0.0F, 0.25F};
/* VEH-GAPS (1): 3.86 (was 3.885), under the lowest box bottom of a floating
 * boat at rest, when the script hops and probes (the Wii's
 * guest_dismount_track rows: 3.865..3.903; the real server boat in
 * test_vehicle_smoke_script boat-yaw: 3.865..3.946). 4.0 is the rim top:
 * above it a boat is no longer held by the basin. */
static const float FX2_BY[2] = {3.86F, 4.0F};
/* The turned-boat sweeps keep their r10 bob: a turned seat is outside what
 * the boat does here (it is steered along x only: its z reads az-0.100 and
 * its seat is east or west on every tape and in the PC case). At 3.86 the
 * pen fence hides the far-east pig from a seat 0.4 m north of a boat at the
 * basin's north limit in 15 of 2700 of those poses. */
static const float FX2_BY_TURNED[2] = {3.885F, 4.0F};
static const float* s_fx2_by = FX2_BY;
static const float FX2_SO[4][2] = {{0.4F, 0.0F}, {-0.4F, 0.0F}, {0.0F, 0.4F},
								   {0.0F, -0.4F}};
static const float FX2_PC[5] = {-1.55F, -1.275F, -1.0F, -0.725F, -0.45F};
static const float FX2_PZ[3] = {2.45F, 2.5F, 2.55F};
static const float FX2_CZ[5] = {0.49F, 0.745F, 1.0F, 1.255F, 1.51F};

static void fx2_sweep(int from, int to, const char* name) {
	unsigned n = 0, bad = 0, why[16] = {0};
	float worst = 0.0F, e = 0.0F, first_e = 0.0F;
	struct fx2_pose first;
	memset(&first, 0, sizeof(first));
	const int o0 = from == VSP_BOAT ? s_fx2_seat0 : 0;
	const int o1 = from == VSP_BOAT ? s_fx2_seat1 : 0;
	for(int a = 0; a < 3; a++)
		for(int b = 0; b < 3; b++)
			for(int y = 0; y < 2; y++)
				for(int o = o0; o <= o1; o++)
					for(int c = 0; c < 5; c++)
						for(int z = 0; z < 3; z++)
							for(int k = 0; k < 5; k++) {
								struct fx2_pose p = {FX2_BX[a], s_fx2_by[y], FX2_BZ[b],
													 FX2_SO[o][0], FX2_SO[o][1],
													 FX2_PC[c], FX2_PZ[z], FX2_CZ[k]};
								n++;
								if(!fx2_hop(&p, from, to, &e)) {
									if(!bad) {
										first = p;
										first_e = e;
									}
									why[s_fx2_why & 15]++;
									bad++;
								} else if(e > worst)
									worst = e;
							}
	CHECK(bad == 0 && worst <= s_fx2_reach,
		  "r10 hop %s: %u poses, %u without a clear real pick within %.1f m, "
		  "worst entry %.2f m (first bad: boat %.2f,%.3f,%.2f seat %.1f,%.1f "
		  "pig %.3f,%.2f cart z %.3f entry %.2f; why far %u entity %u block "
		  "%u sight %u, real pick none %u host %u p2 %u boat %u pig %u cart "
		  "%u)", name, n, bad,
		  (double)s_fx2_reach, worst, first.bx, first.by, first.bz,
		  first.sx, first.sz, first.pc, first.pz, first.cz, first_e, why[1],
		  why[2], why[3], why[5], why[9], why[10], why[11], why[12], why[13],
		  why[14]);
}

/* P2 on foot: its scene on the re-laid fixture (the host stands in its cell) */
static void fx2_guest_scene(const struct fx2_pose* p, int to,
							struct vehicle_smoke_reach_scene* rs,
							struct scene* hs) {
	float box[3][6];
	fx2_boxes(p, box);
	memset(rs, 0, sizeof(*rs));
	rs->kind = (uint8_t)to;
	memcpy(rs->target, box[to], sizeof(box[0]));
	if(to == VSP_BOAT)
		rs->solid |= 1u;
	if(to == VSP_PIG)
		rs->soft |= 1u;
	for(int k = 0; k < 3; k++)
		if(k != to) {
			if(k == VSP_BOAT)
				rs->solid |= 2u << rs->n_occ;
			if(k == VSP_PIG)
				rs->soft |= 2u << rs->n_occ;
			memcpy(rs->occ[rs->n_occ++], box[k], sizeof(box[0]));
		}
	memcpy(rs->occ[rs->n_occ++], FX2_HOSTCELL, sizeof(FX2_HOSTCELL));
	rs->cell = scene_cell2;
	rs->opaque = scene_opaque2;
	rs->sight = true;
	fx2_origin(p, to, rs->sight_to);
	memset(hs, 0, sizeof(*hs));
	memcpy(hs->boat, box[VSP_BOAT], sizeof(box[0]));
	memcpy(hs->pig, box[VSP_PIG], sizeof(box[0]));
	memcpy(hs->cart, box[VSP_CART], sizeof(box[0]));
	memcpy(hs->host, FX2_HOSTCELL, sizeof(FX2_HOSTCELL));
}

/* ===== VEH-ROBOT-2: three Wii failures, from their own vehicle_diag rows =====
 * Real pick (attack_pick) on the r10 fixture cells (pick_cell2/pick_boxes2). */
static void body_at(float out[6], float x, float feet, float z) {
	out[0] = x - 0.3F; out[1] = feet; out[2] = z - 0.3F;
	out[3] = x + 0.3F; out[4] = feet + 1.8F; out[5] = z + 0.3F;
}

static void veh_robot2_cases(void) {
	s_pick_cell = pick_cell2;
	s_pick_boxes = pick_boxes2;
	struct scene sc;
	/* ---- (1) b49_boat1 st6: P2 rides the boat, the host stands on it ---- */
	{
		const float boat[6] = {-2.0F, 3.88F, -0.85F, -0.5F, 4.48F, 0.65F};
		const float host[6] = {-1.55F, 4.479F, -0.4F, -0.95F, 6.279F, 0.2F};
		const float pen_pig[6] = {-1.95F, 4.0F, 2.0F, -1.05F, 4.9F, 2.9F};
		const float cart[6] = {0.01F, 4.15F, 1.02F, 0.99F, 4.85F, 2.0F};
		const float eye[3] = {-0.85F, 5.5F, -0.1F};
		const float aim[3] = {-0.85F, 4.43F, -0.1F};
		memset(&sc, 0, sizeof(sc));
		copy6(sc.boat, boat);
		copy6(sc.host, host);
		copy6(sc.pig, pen_pig);
		copy6(sc.cart, cart);
		struct camera_ray_result r = pick(&sc, eye, aim);
		CHECK(r.entity_hit && r.entity_id == ID_HOST,
			  "veh2 boat: the recorded b49_boat1 pick names the host (hit=%d id=%u)",
			  r.entity_hit, (unsigned)r.entity_id);
		/* the host walks off with the script's own rule (0.05 m per tick) */
		unsigned poses = 0, good = 0;
		for(int a = 0; a < 3; a++)
			for(int b = 0; b < 3; b++) {
				const float bx = FX2_BX[a], bz = FX2_BZ[b];
				float bb[6] = {bx - 0.75F, 3.88F, bz - 0.75F, bx + 0.75F, 4.48F,
							   bz + 0.75F};
				float hx = bx, hz = bz, yaw = 0.0F;
				unsigned ticks = 0;
				while(vehicle_smoke_host_step_off(VSP_BOAT, hx, hz, bb, 0, &yaw)
					  && ticks < 200u) {
					hx += 0.05F * sinf(yaw);
					hz += 0.05F * cosf(yaw);
					ticks++;
				}
				float hb[6];
				body_at(hb, hx, 4.0F, hz);
				copy6(sc.boat, bb);
				copy6(sc.host, hb);
				const float e[3] = {bx + 0.4F, 5.5F, bz};
				float a2[3];
				vehicle_smoke_hull_aim(bb, e, a2);
				struct camera_ray_result r2 = pick(&sc, e, a2);
				/* off the boat and over the north rim (z < -1), not the water */
				bool ok = ticks < 200u && hz - 0.3F < -1.0F
					&& r2.entity_hit && r2.entity_id == ID_BOAT;
				poses++;
				if(ok)
					good++;
				else
					printf("     boat (%.2f,%.2f): host (%.2f,%.2f) after %u ticks, "
						   "pick hit=%d id=%u\n", bx, bz, hx, hz, ticks,
						   r2.entity_hit, (unsigned)r2.entity_id);
			}
		CHECK(good == poses, "veh2 boat: after the host steps off north, P2's "
			  "get-off pick names the boat in %u of %u boat poses", good, poses);
		float yaw = 1.0F;
		const float cartbox[6] = {0.01F, 4.15F, 0.0F, 0.99F, 4.85F, 0.98F};
		CHECK(vehicle_smoke_host_step_off(VSP_CART, 0.5F, 0.49F, cartbox, 0, &yaw)
				  && yaw == 0.0F
				  && !vehicle_smoke_host_step_off(VSP_PIG, -1.5F, 2.5F, pen_pig, 0,
												  &yaw),
			  "veh2 boat: the cart rule is unchanged (+Z from the -Z stop); a pig "
			  "is never stepped off");
	}
	/* ---- (2) b48_cart1 pig probe: the pig wandered out of reach ---- */
	{
		const float pig[6] = {-1.95F, 4.0F, 2.0F, -1.05F, 4.9F, 2.9F};
		const float host[6] = {0.2F, 4.0F, 0.0F, 0.8F, 5.8F, 0.6F};
		const float boat[6] = {-2.0F, 3.88F, -0.85F, -0.5F, 4.48F, 0.65F};
		const float cart[6] = {0.01F, 4.15F, 1.02F, 0.99F, 4.85F, 2.0F};
		const float eye[3] = {1.6F, 5.62F, 1.058F};
		const float aim[3] = {-1.1F, 4.85F, 2.05F};
		memset(&sc, 0, sizeof(sc));
		copy6(sc.boat, boat);
		copy6(sc.host, host);
		copy6(sc.pig, pig);
		copy6(sc.cart, cart);
		struct camera_ray_result r = pick(&sc, eye, aim);
		CHECK(!r.entity_hit && r.hit && r.x == -1 && r.y == 4 && r.z == 1,
			  "veh2 approach: the recorded b48_cart1 pick hits the fence (-1,4,1), "
			  "no entity (hit=%d id=%u cell %d,%d,%d)", r.entity_hit,
			  (unsigned)r.entity_id, (int)r.x, (int)r.y, (int)r.z);
		struct vehicle_smoke_reach_scene rs;
		memset(&rs, 0, sizeof(rs));
		rs.kind = VSP_PIG;
		copy6(rs.target, pig);
		rs.soft = 1u;
		copy6(rs.occ[rs.n_occ++], boat);
		rs.solid |= 2u;
		copy6(rs.occ[rs.n_occ++], cart);
		copy6(rs.occ[rs.n_occ++], host);
		rs.cell = scene_cell2;
		rs.opaque = scene_opaque2;
		rs.sight = true;
		rs.sight_to[0] = -1.5F;
		rs.sight_to[1] = 4.0F + 0.9F * 0.85F;
		rs.sight_to[2] = 2.45F;
		struct vehicle_smoke_reach a;
		enum vehicle_smoke_reach_code c = vehicle_smoke_guest_aim(&rs, eye, &a);
		CHECK(c != VEHICLE_SMOKE_REACH_OK
				  && vehicle_smoke_probe_open_gate((int)c, 0)
						 == VEHICLE_SMOKE_GATE_REAPPROACH,
			  "veh2 approach: from the recorded eye the aim is not OK (code %d, "
			  "Wii: 1 far) -> the gate re-approaches instead of opening", (int)c);
		struct vehicle_smoke_reach st;
		c = vehicle_smoke_guest_stand(&rs, eye, &st);
		const float e2[3] = {st.stand[0], eye[1], st.stand[1]};
		rs.prefer_centre = true;
		struct vehicle_smoke_reach a2;
		enum vehicle_smoke_reach_code c2 = vehicle_smoke_guest_aim(&rs, e2, &a2);
		struct camera_ray_result r2 = pick(&sc, e2, a2.aim);
		CHECK(c == VEHICLE_SMOKE_REACH_OK && c2 == VEHICLE_SMOKE_REACH_OK
				  && vehicle_smoke_probe_open_gate((int)c2, 1)
						 == VEHICLE_SMOKE_GATE_OPEN
				  && r2.entity_hit && r2.entity_id == ID_PIG,
			  "veh2 approach: re-approached to (%.2f,%.2f) (%u legs), the gate "
			  "opens and the real pick names the pig (hit=%d id=%u)", st.stand[0],
			  st.stand[1], st.n_route, r2.entity_hit, (unsigned)r2.entity_id);
		CHECK(vehicle_smoke_probe_open_gate(VEHICLE_SMOKE_REACH_FAR,
											VEHICLE_SMOKE_REAPPROACH_MAX)
				  == VEHICLE_SMOKE_GATE_FAIL,
			  "veh2 approach: bounded: after %u re-approaches the gate fails by name",
			  VEHICLE_SMOKE_REAPPROACH_MAX);
	}
	/* ---- (3) b49_pig1 st4: the press frame on a MOVING pig ---- */
	{
		/* P2 eye and the client pig at the bracket (PIG-ST4-DIAG table); the
		 * server was 0.159 m west / 0.084 m north and the client follows it:
		 * the press frame sees the pig moved by that much */
		const float eye[3] = {1.6F, 5.62F, 3.72F};
		const float pig0[6] = {-0.95F, 4.0F, 2.1F, -0.05F, 4.9F, 3.0F};
		float pig1[6];
		copy6(pig1, pig0);
		for(int k = 0; k < 6; k += 3) {
			pig1[k] -= 0.159F;
			pig1[k + 2] -= 0.084F;
		}
		float rider[6];
		body_at(rider, -0.5F, 4.495F, 2.55F); /* the host rides it */
		const float boat[6] = {-2.0F, 3.88F, -0.85F, -0.5F, 4.48F, 0.65F};
		const float cart[6] = {0.01F, 4.15F, 1.02F, 0.99F, 4.85F, 2.0F};
		struct vehicle_smoke_reach_scene rs;
		memset(&rs, 0, sizeof(rs));
		rs.kind = VSP_PIG;
		copy6(rs.target, pig0);
		rs.soft = 1u;
		copy6(rs.occ[rs.n_occ++], boat);
		rs.solid |= 2u;
		copy6(rs.occ[rs.n_occ++], cart);
		copy6(rs.occ[rs.n_occ++], rider);
		rs.cell = scene_cell2;
		rs.opaque = scene_opaque2;
		rs.sight = true;
		rs.sight_to[0] = -0.5F;
		rs.sight_to[1] = 4.0F + 0.9F * 0.85F;
		rs.sight_to[2] = 2.55F;
		struct vehicle_smoke_reach old_a, new_a;
		enum vehicle_smoke_reach_code co = vehicle_smoke_guest_aim(&rs, eye, &old_a);
		rs.prefer_centre = true;
		enum vehicle_smoke_reach_code cn = vehicle_smoke_guest_aim(&rs, eye, &new_a);
		memset(&sc, 0, sizeof(sc));
		copy6(sc.boat, boat);
		copy6(sc.cart, cart);
		copy6(sc.host, rider);
		copy6(sc.pig, pig1); /* the press frame: the pig has moved */
		struct camera_ray_result ro = pick(&sc, eye, old_a.aim);
		struct camera_ray_result rn = pick(&sc, eye, new_a.aim);
		printf("     old aim (%.3f,%.3f,%.3f) -> hit=%d id=%u; centre aim "
			   "(%.3f,%.3f,%.3f) -> hit=%d id=%u\n", old_a.aim[0], old_a.aim[1],
			   old_a.aim[2], ro.entity_hit, (unsigned)ro.entity_id, new_a.aim[0],
			   new_a.aim[1], new_a.aim[2], rn.entity_hit, (unsigned)rn.entity_id);
		CHECK(co == VEHICLE_SMOKE_REACH_OK && cn == VEHICLE_SMOKE_REACH_OK
				  && rn.entity_hit && rn.entity_id == ID_PIG,
			  "veh2 press: the centre-preferring aim still names the pig after it "
			  "moved 0.18 m on the press frame");
		/* Measured here, not assumed: with the host riding the pig only one
		 * hull point is clear from P2's eye, so the old and the new aim are the
		 * same point and both still name the moved pig. The diag's "5 cm
		 * corner" was vehicle_smoke_hull_aim (the row's own aim field), not the
		 * planner's stage-2 aim; what the b49 press frame picked is unknown --
		 * the guest_press row now records it. */
		CHECK(ro.entity_hit && ro.entity_id == ID_PIG
				  && old_a.aim[0] == new_a.aim[0] && old_a.aim[2] == new_a.aim[2],
			  "veh2 press: with the rider on the pig the old aim is the same clear "
			  "point and also names the moved pig (the b49 miss is NOT reproduced "
			  "by aim choice alone)");
		/* where the centre is clear, the new choice is the centre, the old one
		 * the nearest corner sample */
		rs.n_occ = 2; /* no rider */
		rs.prefer_centre = false;
		(void)vehicle_smoke_guest_aim(&rs, eye, &old_a);
		rs.prefer_centre = true;
		(void)vehicle_smoke_guest_aim(&rs, eye, &new_a);
		const float cx = (pig0[0] + pig0[3]) * 0.5F, cy = (pig0[1] + pig0[4]) * 0.5F;
		const float cz = (pig0[2] + pig0[5]) * 0.5F;
		float dn = (new_a.aim[0] - cx) * (new_a.aim[0] - cx)
			+ (new_a.aim[1] - cy) * (new_a.aim[1] - cy)
			+ (new_a.aim[2] - cz) * (new_a.aim[2] - cz);
		float dold = (old_a.aim[0] - cx) * (old_a.aim[0] - cx)
			+ (old_a.aim[1] - cy) * (old_a.aim[1] - cy)
			+ (old_a.aim[2] - cz) * (old_a.aim[2] - cz);
		CHECK(new_a.code == VEHICLE_SMOKE_REACH_OK && dn < dold,
			  "veh2 press: an unridden pig is aimed at the clear point nearest its "
			  "centre (%.3f,%.3f,%.3f, %.2f m off centre), not the old nearest-entry "
			  "sample (%.3f,%.3f,%.3f, %.2f m)", new_a.aim[0], new_a.aim[1],
			  new_a.aim[2], sqrtf(dn), old_a.aim[0], old_a.aim[1], old_a.aim[2],
			  sqrtf(dold));
		/* the press verdicts */
		/* r2 (Sol R120 P1): a REJECTED frame with an empty pick is a named
		 * fail, never an aim retry a later good press could hide; a missing
		 * report fails closed */
		CHECK(vehicle_smoke_press_check(false, 0, ID_PIG, 0, 1)
				  == VEHICLE_SMOKE_PRESS_DROPPED
			  && vehicle_smoke_press_check(false, 0, ID_PIG, -1, 1)
				  == VEHICLE_SMOKE_PRESS_UNREPORTED
			  && vehicle_smoke_press_check(true, ID_PIG, ID_PIG, -1, 1)
				  == VEHICLE_SMOKE_PRESS_UNREPORTED
			  && vehicle_smoke_press_check(true, ID_HOST, ID_PIG, 0, 1)
				  == VEHICLE_SMOKE_PRESS_DROPPED,
			  "veh2 press r2: rejected (any pick) -> guest_press_dropped and "
			  "unreported -> guest_press_unreported, both before any re-aim");
		CHECK(vehicle_smoke_press_check(false, 0, ID_PIG, 1, 1)
				  == VEHICLE_SMOKE_PRESS_AGAIN
			  && vehicle_smoke_press_check(true, ID_PIG, ID_PIG, 1, 1)
				  == VEHICLE_SMOKE_PRESS_ON_TARGET
			  && vehicle_smoke_press_check(true, ID_PIG, ID_PIG, 0, 1)
				  == VEHICLE_SMOKE_PRESS_DROPPED
			  && vehicle_smoke_press_check(true, ID_HOST, ID_PIG, 1, 1)
				  == VEHICLE_SMOKE_PRESS_OTHER_ENTITY
			  && vehicle_smoke_press_check(false, 0, ID_PIG, 1,
										   VEHICLE_SMOKE_PRESS_MAX)
				  == VEHICLE_SMOKE_PRESS_EXHAUSTED,
			  "veh2 press: miss -> press again (bounded, then guest_press_missed); "
			  "on target + accepted -> wait; on target + dropped -> "
			  "guest_press_dropped; another entity -> guest_press_pick_other");
	}
}

/* ===== VEH-GAPS (2026-11-16): the pig stand and two Wii failures ============
 * Real pick (attack_pick) on the r10 fixture cells, the script's own aim and
 * route planner. Host: 0 = in its own cell, 1 = riding the pig (eye at pig y
 * + 2.295 as on the tapes, feet 4.675), 2 = standing on the pen floor. */
static void gaps_scene(float pc, float pz, int host, float hx, float hz,
					   unsigned grid, struct vehicle_smoke_reach_scene* rs,
					   struct scene* hs) {
	struct fx2_pose p = {-1.25F, 3.885F, -0.1F, 0.4F, 0.0F, pc, pz, 1.355F};
	fx2_guest_scene(&p, VSP_PIG, rs, hs);
	float* hb = rs->occ[rs->n_occ - 1];
	if(host == 1)
		body_at(hb, pc, 4.675F, pz);
	else if(host == 2)
		body_at(hb, hx, 4.0F, hz);
	memcpy(hs->host, hb, sizeof(hs->host));
	rs->grid = grid;
	rs->prefer_centre = true; /* the probe's own aim */
}

/* the probe's aim from `e`, then the real pick along it */
static bool gaps_reach(float pc, float pz, int host, float hx, float hz,
					   const float e[3], float* entry) {
	struct vehicle_smoke_reach_scene rs;
	struct scene hs;
	gaps_scene(pc, pz, host, hx, hz, VEHICLE_SMOKE_PIG_GRID, &rs, &hs);
	struct vehicle_smoke_reach r;
	if(vehicle_smoke_guest_aim(&rs, e, &r) != VEHICLE_SMOKE_REACH_OK)
		return false;
	if(entry)
		*entry = r.entry;
	struct camera_ray_result h = pick(&hs, e, r.aim);
	return h.entity_hit && h.entity_id == ID_PIG
		&& r.entry <= VEHICLE_SMOKE_GUEST_REACH;
}

static void veh_gaps_cases(void) {
	s_pick_cell = pick_cell2;
	s_pick_boxes = pick_boxes2;
	const float S[2] = {VEHICLE_SMOKE_PIG_STAND_DX, VEHICLE_SMOKE_PIG_STAND_DZ};
	/* ---- (2a) b51_cart1: the recorded stand, the pig in the west corner -- */
	{
		struct vehicle_smoke_reach_scene rs;
		struct scene hs;
		const float eye[3] = {1.599F, 5.62F, 1.71F};
		struct vehicle_smoke_reach r;
		gaps_scene(-1.55F, 2.45F, 1, 0, 0, 0, &rs, &hs); /* the #38 3-line aim */
		enum vehicle_smoke_reach_code c = vehicle_smoke_guest_aim(&rs, eye, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_FAR && fabsf(r.entry - 2.70F) < 0.03F,
			  "gaps pig: the b51_cart1 stand (1.599, 1.71) and the ridden pig "
			  "in the west corner give FAR at 2.70 m, as on the Wii (code %d, "
			  "entry %.3f)", (int)c, r.entry);
		gaps_scene(-1.55F, 2.45F, 1, 0, 0, VEHICLE_SMOKE_PIG_GRID, &rs, &hs);
		c = vehicle_smoke_guest_aim(&rs, eye, &r);
		CHECK(c != VEHICLE_SMOKE_REACH_OK,
			  "gaps pig: more aim lines do not rescue that stand (code %d, "
			  "entry %.3f): P2 has to stand elsewhere", (int)c, r.entry);
		/* the pig on the east side, where the b51 press at 50.7 s worked */
		gaps_scene(-1.116F, 2.55F, 1, 0, 0, 0, &rs, &hs);
		c = vehicle_smoke_guest_aim(&rs, eye, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_OK,
			  "gaps pig: the same stand reaches the pig at x -1.116 (the "
			  "press before the failure; code %d, entry %.3f)", (int)c, r.entry);
	}
	/* ---- (2b) the pig stand: every stop, every pig pose, ridden or not --- */
	{
		unsigned n = 0, bad = 0, stops = 0;
		float worst = 0.0F, bx = 0, bz = 0, bp = 0, bq = 0;
		int bh = 0;
		for(int i = -6; i <= 6; i++)
			for(int j = -6; j <= 6; j++) {
				const float ox = 0.05F * (float)i, oz = 0.05F * (float)j;
				if(ox * ox + oz * oz > 0.3F * 0.3F + 1e-6F)
					continue;
				stops++;
				const float e[3] = {S[0] + ox, 5.62F, S[1] + oz};
				for(int host = 0; host < 2; host++)
					for(int c = 0; c <= 22; c++)
						for(int z3 = 0; z3 < 3; z3++) {
							const float pc = -1.55F + 0.05F * (float)c;
							float entry = 99.0F;
							n++;
							if(gaps_reach(pc, FX2_PZ[z3], host, 0, 0, e, &entry)) {
								if(entry > worst)
									worst = entry;
							} else if(!bad++) {
								bx = e[0];
								bz = e[2];
								bp = pc;
								bq = FX2_PZ[z3];
								bh = host;
							}
						}
			}
		CHECK(bad == 0, "gaps pig: from the pig stand (%.2f, %.2f) the aim is "
			  "OK and the real pick names the pig in %u of %u cases (%u stops "
			  "within 0.30 m x 23 pig x x 3 pig z x ridden/unridden; farthest "
			  "entry %.3f m of %.1f; first bad: stop (%.2f, %.2f) pig (%.2f, "
			  "%.2f) host %d)", S[0], S[1], n - bad, n, stops, worst,
			  VEHICLE_SMOKE_GUEST_REACH, bx, bz, bp, bq, bh);
	}
	/* ---- (2c) the ways there and back ---------------------------------- */
	{
		const float home[2] = {FX2_H1_EYE[0], FX2_H1_EYE[2]};
		unsigned n = 0, bad = 0;
		float longest = 0.0F;
		for(int from = 0; from < 3; from++)
			for(int c = 0; c <= 22; c += 2)
				for(int k = 0; k < 5; k += 2)
					for(int host = 0; host < 2; host++) {
						const float pc = -1.55F + 0.05F * (float)c;
						struct fx2_pose p = {-1.25F, 3.885F, -0.1F, 0.4F, 0.0F,
											 pc, 2.5F, FX2_CZ[k]};
						struct vehicle_smoke_reach_scene rs;
						struct scene hs;
						fx2_guest_scene(&p, VSP_PIG, &rs, &hs);
						if(host)
							body_at(rs.occ[rs.n_occ - 1], pc, 4.675F, 2.5F);
						/* from home; from the pig's spot in the pen (P2's own
						 * get-off, host not on the pig); from the stand home */
						if(from == 1 && host)
							continue;
						const float e[3] = {from == 0 ? home[0]
												: from == 1 ? pc : S[0], 5.62F,
											from == 0 ? home[1]
												: from == 1 ? 2.5F : S[1]};
						struct vehicle_smoke_reach r;
						enum vehicle_smoke_reach_code code
							= vehicle_smoke_guest_route(&rs, e,
														from == 2 ? home : S, &r);
						float len = 0.0F, ax = e[0], az = e[2];
						for(unsigned i = 0; i < r.n_route; i++) {
							len += hypotf(r.route[i][0] - ax, r.route[i][1] - az);
							ax = r.route[i][0];
							az = r.route[i][1];
						}
						if(len > longest)
							longest = len;
						n++;
						if(code != VEHICLE_SMOKE_REACH_OK || !r.n_route) {
							if(!bad++)
								printf("     first bad route: from %d pig x %.2f "
									   "cart z %.2f host %d code %d\n", from,
									   pc, FX2_CZ[k], host, (int)code);
						}
					}
		CHECK(bad == 0, "gaps pig: home -> stand, pen -> stand and stand -> "
			  "home are walkable in %u of %u poses (longest %.2f m; a 20 s "
			  "walk at 4.3 m/s is 86 m)", n - bad, n, longest);
		struct vehicle_smoke_reach_scene rs;
		struct scene hs;
		gaps_scene(-1.0F, 2.5F, 0, 0, 0, 0, &rs, &hs);
		const float at[3] = {S[0] + 0.1F, 5.62F, S[1] - 0.1F};
		struct vehicle_smoke_reach r;
		enum vehicle_smoke_reach_code code
			= vehicle_smoke_guest_route(&rs, at, S, &r);
		CHECK(code == VEHICLE_SMOKE_REACH_OK,
			  "gaps pig: a re-approach from 0.14 m beside the stand plans "
			  "(code %d, %u legs)", (int)code, r.n_route);
	}
	/* ---- (2d) pig runs: the host on foot in the pen (P2's own mounts) ---- */
	{
		unsigned n = 0, stand_ok = 0, fallback_ok = 0;
		for(int h5 = 0; h5 < 5; h5++)
			for(int hz2 = 0; hz2 < 2; hz2++)
				for(int c = 0; c <= 22; c += 2) {
					const float pc = -1.55F + 0.05F * (float)c;
					const float hx = -1.7F + 0.35F * (float)h5;
					const float hz = hz2 ? 2.7F : 2.3F;
					const float e[3] = {S[0], 5.62F, S[1]};
					n++;
					if(gaps_reach(pc, 2.5F, 2, hx, hz, e, NULL)) {
						stand_ok++;
						continue;
					}
					/* the script falls back to its nearest-stand search */
					struct vehicle_smoke_reach_scene rs;
					struct scene hs;
					gaps_scene(pc, 2.5F, 2, hx, hz, VEHICLE_SMOKE_PIG_GRID, &rs,
							   &hs);
					rs.prefer_centre = false;
					struct vehicle_smoke_reach r;
					if(vehicle_smoke_guest_stand(&rs, e, &r)
					   == VEHICLE_SMOKE_REACH_OK) {
						const float se[3] = {r.stand[0], 5.62F, r.stand[1]};
						struct camera_ray_result h = pick(&hs, se, r.aim);
						if(h.entity_hit && h.entity_id == ID_PIG)
							fallback_ok++;
					}
				}
		CHECK(stand_ok + fallback_ok == n,
			  "gaps pig: the host on foot in the pen (10 spots) x 12 pig x: "
			  "the pig stand reaches the pig in %u of %u, the nearest-stand "
			  "fallback in %u more", stand_ok, n, fallback_ok);
	}
	/* ---- (3) b57_pig1: the creep against an entity push ------------------ */
	{
		CHECK(vehicle_smoke_walk_creep(0.5F, true, 100u)
				  && !vehicle_smoke_walk_creep(0.5F, true, 200u)
				  && !vehicle_smoke_walk_creep(0.61F, true, 100u)
				  && !vehicle_smoke_walk_creep(0.5F, false, 100u),
			  "gaps walk: the creep is the odd 100 ms slots inside 0.6 m of a "
			  "creeping leg's end");
		const float pig_e[6] = {-0.9F, 4.0F, 2.1F, 0.0F, 4.9F, 3.0F};
		const float b57_end[2] = {-0.4F, 2.5F}, out_end[2] = {-0.4F, 4.5F};
		CHECK(!vehicle_smoke_home_leg_creep(false, b57_end, pig_e)
				  && vehicle_smoke_home_leg_creep(true, b57_end, pig_e)
				  && vehicle_smoke_home_leg_creep(false, out_end, pig_e)
				  && vehicle_smoke_home_leg_creep(false, b57_end, NULL),
			  "gaps walk: only a home leg that is not the last and ends on the "
			  "pig walks in at full push (the b57 leg); the last leg, a leg "
			  "clear of the pig and a walk with no pig creep as before");
		/* where the rule can fire at all: every planned way home out of the
		 * pen, every pig pose. Each full-push leg must end INSIDE the pen,
		 * where the fences and door frames hold a 0.6 m body to x -1.7..-0.3,
		 * z 2.3..2.7 whatever its speed. */
		const float home[2] = {FX2_H1_EYE[0], FX2_H1_EYE[2]};
		unsigned routes = 0, fired = 0, outside = 0, b57_fired = 0;
		for(int c = 0; c <= 22; c++)
			for(int q = 0; q <= 22; q++)
				for(int z3 = 0; z3 < 3; z3++) {
					const float pc = -1.55F + 0.05F * (float)c;
					const float px = -1.55F + 0.05F * (float)q;
					struct fx2_pose p = {-1.25F, 3.885F, -0.1F, 0.4F, 0.0F, pc,
										 FX2_PZ[z3], 1.0F};
					struct vehicle_smoke_reach_scene rs;
					struct scene hs;
					fx2_guest_scene(&p, VSP_PIG, &rs, &hs);
					/* P2 anywhere along the pen (its get-off drifts, b57) */
					const float e[3] = {px, 5.62F, 2.5F};
					struct vehicle_smoke_reach r;
					if(vehicle_smoke_guest_route(&rs, e, home, &r)
					   != VEHICLE_SMOKE_REACH_OK)
						continue;
					routes++;
					for(unsigned i = 0; i < r.n_route; i++) {
						if(vehicle_smoke_home_leg_creep(i + 1u >= r.n_route,
														r.route[i], rs.target))
							continue;
						fired++;
						if(r.route[i][0] < -1.7F - 0.001F
						   || r.route[i][0] > -0.3F + 0.001F
						   || r.route[i][1] < 2.3F - 0.001F
						   || r.route[i][1] > 2.7F + 0.001F)
							outside++;
						if(fabsf(r.route[i][0] + 0.4F) < 0.001F
						   && fabsf(r.route[i][1] - 2.5F) < 0.001F)
							b57_fired++;
					}
				}
		CHECK(routes > 0u && fired > 0u && b57_fired > 0u && outside == 0u,
			  "gaps walk: over %u planned ways home out of the pen the rule "
			  "fires on %u legs (%u of them the b57 leg end (-0.4, 2.5)), %u "
			  "ending outside the pen's walls", routes, fired, b57_fired,
			  outside);
		/* A 1-D kinematic MODEL, not the game's body and not proof of the
		 * cause: Beta ground walk [EntityLiving.moveEntityWithHeading: +0.098
		 * a tick, x0.546] toward the b57 leg end from the tape's x -1.7,
		 * against a constant 0.05-a-tick push [Entity.java:668-691] met from
		 * x -1.4 on. 20 ticks a second. */
		float lo = 9.0F, hi = -9.0F;
		int arrive[2] = {-1, -1};
		for(int mode = 0; mode < 2; mode++) {
			float x = -1.7F, v = 0.0F;
			for(int t = 0; t < 200 && arrive[mode] < 0; t++) {
				float d = hypotf(-0.4F - x, 2.5F - 2.3F);
				if(d < 0.25F) {
					arrive[mode] = t;
					break;
				}
				if(!vehicle_smoke_walk_creep(d, mode == 0, (uint32_t)t * 50u))
					v += 0.098F;
				if(x + 0.3F > -1.1F)
					v -= 0.05F;
				x += v;
				v *= 0.546F;
				if(mode == 0 && t >= 40) {
					if(x < lo)
						lo = x;
					if(x > hi)
						hi = x;
				}
			}
		}
		CHECK(arrive[0] < 0 && lo > -1.4F && hi < -0.65F && arrive[1] >= 0,
			  "gaps walk (MODEL only): creeping, P2 never arrives in 10 s and "
			  "swings in x [%.2f, %.2f] (b57_pig1 tape: [-1.12, -0.95] for "
			  "9 s); at full push it arrives in %d ticks", lo, hi, arrive[1]);
	}
}

int main(void) {
	dict_entity_init(dict);
	struct scene sc;

	/* cart (host riding): EntityMinecart mounted offset -0.3 puts the
	 * rider's feet 0.3 below the cart's posY (box y1 4.15 + 0.35). */
	memset(&sc, 0, sizeof(sc));
	sc.name = "cart_occupied";
	sc.target = ID_CART;
	sc.kind = VSP_CART;
	copy6(sc.boat, BOAT);
	copy6(sc.pig, PIG_HOME);
	copy6(sc.cart, CART);
	{
		const float rider[6] = {-0.57F, 4.20F, 2.20F, 0.03F, 6.00F, 2.80F};
		copy6(sc.host, rider);
	}
	memcpy(sc.eye, FIXTURE_EYE, sizeof(sc.eye));
	{
		const float a[3] = {-0.27F, 4.65F, 2.50F};
		memcpy(sc.old_aim, a, sizeof(a));
	}
	run_scene(&sc);

	/* cart empty, host back at its column */
	sc.name = "cart_empty";
	copy6(sc.host, HOST_COLUMN);
	run_scene(&sc);

	/* boat occupied: the rider (host, id 0) on the centre line */
	memset(&sc, 0, sizeof(sc));
	sc.name = "boat_occupied";
	sc.target = ID_BOAT;
	sc.kind = VSP_BOAT;
	copy6(sc.boat, BOAT);
	copy6(sc.pig, PIG_HOME);
	copy6(sc.cart, CART);
	{
		const float rider[6] = {-1.57F, 4.00F, 0.60F, -0.97F, 5.80F, 1.20F};
		copy6(sc.host, rider);
	}
	memcpy(sc.eye, FIXTURE_EYE, sizeof(sc.eye));
	{
		const float a[3] = {-1.67F, 4.60F, 0.90F};
		memcpy(sc.old_aim, a, sizeof(a));
	}
	sc.old_expect_id = true;
	sc.old_id = ID_HOST;
	run_scene(&sc);

	/* pig empty in the pen's far corner (logged entry 4.15 m) */
	memset(&sc, 0, sizeof(sc));
	sc.name = "pig_far_corner";
	sc.target = ID_PIG;
	sc.kind = VSP_PIG;
	copy6(sc.boat, BOAT);
	copy6(sc.cart, CART);
	copy6(sc.host, HOST_COLUMN);
	{
		const float p[6] = {3.05F, 4.00F, 1.10F, 3.95F, 4.90F, 2.00F};
		copy6(sc.pig, p);
		const float e[3] = {-0.46F, 5.62F, -0.94F};
		memcpy(sc.eye, e, sizeof(e));
		const float a[3] = {3.50F, 4.45F, 1.55F};
		memcpy(sc.old_aim, a, sizeof(a));
	}
	run_scene(&sc);

	/* pig ridden in the middle of the pen: EntityPig mounted offset
	 * 0.9 * 0.75 puts the rider's box from y 4.675, over the pig's back */
	sc.name = "pig_occupied";
	{
		const float p[6] = {2.55F, 4.00F, 0.55F, 3.45F, 4.90F, 1.45F};
		copy6(sc.pig, p);
		const float rider[6] = {2.70F, 4.675F, 0.70F, 3.30F, 6.475F, 1.30F};
		copy6(sc.host, rider);
		const float a[3] = {3.00F, 4.45F, 1.00F};
		memcpy(sc.old_aim, a, sizeof(a));
	}
	run_scene(&sc);

	/* the named reasons: from the fixture eye the cart is FAR (distance),
	 * and with no walkable floor there is NO_STAND */
	{
		struct vehicle_smoke_reach_scene rs;
		memset(&sc, 0, sizeof(sc));
		sc.target = ID_CART;
		sc.kind = VSP_CART;
		copy6(sc.boat, BOAT);
		copy6(sc.pig, PIG_HOME);
		copy6(sc.cart, CART);
		copy6(sc.host, HOST_COLUMN);
		reach_scene(&sc, &rs);
		struct vehicle_smoke_reach r;
		enum vehicle_smoke_reach_code c
			= vehicle_smoke_guest_aim(&rs, FIXTURE_EYE, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_FAR && r.entry > 3.0F && r.entry < 3.3F,
			  "cart from the fixture eye: FAR, entry %.2f (code %d)", r.entry,
			  (int)c);
		rs.cell = NULL; /* all open air: no floor anywhere */
		c = vehicle_smoke_guest_stand(&rs, FIXTURE_EYE, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_NO_STAND, "no floor: NO_STAND (code %d)",
			  (int)c);
	}

	/* r5 (C54 candidate, reviewed): P2 just got off the saddled pig inside
	 * the pen. Beta's mountEntity toggle-off leaves it on the pig's spot
	 * [Entity.mountEntity: setLocationAndAngles(posX, minY + height, posZ)],
	 * inside the pig's box once it has dropped to the floor (PC run
	 * vs_pc_pig_20261112_125900: the pig against the pen's south fence). A
	 * pig has no collision box for a walking player (EntityLiving: no
	 * getCollisionBox override), so P2 walks out of it; the way out of the
	 * pen is the open door. */
	{
		struct vehicle_smoke_reach_scene rs;
		memset(&sc, 0, sizeof(sc));
		sc.target = ID_PIG;
		sc.kind = VSP_PIG;
		copy6(sc.boat, BOAT);
		copy6(sc.cart, CART);
		copy6(sc.host, HOST_COLUMN);
		const float p[6] = {2.52F, 4.00F, 1.10F, 3.42F, 4.90F, 2.00F};
		copy6(sc.pig, p);
		reach_scene(&sc, &rs);
		const float e[3] = {2.965F, 5.62F, 1.55F};
		/* r10: x -0.4 (not the logged -0.58): the walk grid centred on home
		 * then has a column (2.6) through the middle of the door's opening;
		 * the door's panel is a wall for the body now */
		const float home[2] = {-0.4F, FIXTURE_EYE[2]};
		struct vehicle_smoke_reach r;
		enum vehicle_smoke_reach_code c
			= vehicle_smoke_guest_route(&rs, e, home, &r);
		/* the walked polyline (the shortened legs need no waypoint inside
		 * the door cell) must cross the door cell x 2..3, z -1..0 */
		bool via_door = false;
		float ax = e[0], az = e[2];
		for(unsigned i = 0; c == VEHICLE_SMOKE_REACH_OK && i < r.n_route; i++) {
			for(int k = 0; k <= 200; k++) {
				float f = (float)k / 200.0F;
				float x = ax + (r.route[i][0] - ax) * f;
				float z = az + (r.route[i][1] - az) * f;
				if(x > 2.0F && x < 3.0F && z > -1.0F && z < 0.0F)
					via_door = true;
			}
			ax = r.route[i][0];
			az = r.route[i][1];
		}
		CHECK(c == VEHICLE_SMOKE_REACH_OK && r.n_route > 0 && via_door,
			  "pig get-off: route home out of the pen through the door "
			  "(code %d, %u legs, crosses the door %d)", (int)c, r.n_route,
			  (int)via_door);
		/* the next probe's stand from the same spot: out through the door
		 * to a stand outside the pen (never on the door cell) */
		c = vehicle_smoke_guest_stand(&rs, e, &r);
		bool outside = r.stand[0] < 0.7F || r.stand[1] < -1.3F
			|| r.stand[0] > 4.3F || r.stand[1] > 2.3F;
		CHECK(c == VEHICLE_SMOKE_REACH_OK && (r.n_route == 0 || outside),
			  "pig get-off: next stand (%.2f, %.2f) code %d, %u legs",
			  r.stand[0], r.stand[1], (int)c, r.n_route);
		/* from outside, a stand walk never enters the pen by the door */
		c = vehicle_smoke_guest_stand(&rs, FIXTURE_EYE, &r);
		bool in_pen = false;
		for(unsigned i = 0; i < r.n_route; i++)
			if(r.route[i][0] > 1.0F && r.route[i][0] < 4.0F
			   && r.route[i][1] > -1.0F && r.route[i][1] < 2.0F)
				in_pen = true;
		CHECK(c == VEHICLE_SMOKE_REACH_OK && !in_pen,
			  "pig from the fixture eye: stand walk stays outside the pen "
			  "(code %d, %u legs)", (int)c, r.n_route);
	}

	/* r6 (VEHICLE robot r6): P2 got off the empty boat it had mounted. Beta
	 * leaves it at the boat's centre, feet on the box top [Entity.java
	 * mountEntity: setLocationAndAngles(posX, boundingBox.minY + height,
	 * posZ)], and since BOAT-SOLID the boat holds it up there, over the
	 * basin's water [World.java getCollidingBoundingBoxes adds
	 * EntityBoat.getBoundingBox() as a plain box: a body on top walks off
	 * its edge]. The scenes are the V5 PC logs (vs_pc_pig_20261113_001337,
	 * vs_pc_boat_20261113_001441). On the r5 planner there is no route: the
	 * floor under the start is water. */
	{
		struct vehicle_smoke_reach_scene rs;
		memset(&sc, 0, sizeof(sc));
		sc.target = ID_BOAT;
		sc.kind = VSP_BOAT;
		const float boat[6] = {-1.650F, 3.885F, 0.150F, -0.150F, 4.485F, 1.650F};
		const float pig[6] = {2.000F, 4.000F, 1.100F, 2.900F, 4.900F, 2.000F};
		const float cart[6] = {-1.000F, 4.150F, 2.010F, -0.020F, 4.850F, 2.990F};
		const float host[6] = {3.400F, 4.000F, 1.400F, 4.000F, 5.800F, 2.000F};
		copy6(sc.boat, boat);
		copy6(sc.pig, pig);
		copy6(sc.cart, cart);
		copy6(sc.host, host);
		reach_scene(&sc, &rs);
		rs.solid = 1u; /* the target is the boat */
		const float e[3] = {-0.900F, 6.105F, 0.900F};
		const float home[2] = {FIXTURE_EYE[0], FIXTURE_EYE[2]};
		struct vehicle_smoke_reach r;
		enum vehicle_smoke_reach_code c
			= vehicle_smoke_guest_route(&rs, e, home, &r);
		/* every point of the walk is held up: by the boat (the footprint
		 * still over its top) or by solid floor under the body centre; once
		 * off the boat it never goes back on (it cannot step up 0.485+) */
		bool held = true, back_on = false, off = false;
		float ax = e[0], az = e[2];
		for(unsigned i = 0; c == VEHICLE_SMOKE_REACH_OK && i < r.n_route; i++) {
			for(int k = 0; k <= 200; k++) {
				float f = (float)k / 200.0F;
				float x = ax + (r.route[i][0] - ax) * f;
				float z = az + (r.route[i][1] - az) * f;
				bool on = x + 0.3F > boat[0] && x - 0.3F < boat[3]
					&& z + 0.3F > boat[2] && z - 0.3F < boat[5];
				if(on && off)
					back_on = true;
				if(!on) {
					off = true;
					if(fx_cell((int)floorf(x), 3, (int)floorf(z))
					   != VEHICLE_SMOKE_CELL_SOLID)
						held = false;
				}
			}
			ax = r.route[i][0];
			az = r.route[i][1];
		}
		CHECK(c == VEHICLE_SMOKE_REACH_OK && r.n_route > 0 && held && off
			  && !back_on && fabsf(ax - home[0]) < 0.01F
			  && fabsf(az - home[1]) < 0.01F,
			  "boat top: route home off the boat (code %d, %u legs, held %d, "
			  "off %d, back on %d, ends %.2f,%.2f)", (int)c, r.n_route,
			  (int)held, (int)off, (int)back_on, ax, az);
		/* a boat that is NOT marked solid holds nobody up: no route (the
		 * floor under the start is water) */
		rs.solid = 0;
		c = vehicle_smoke_guest_route(&rs, e, home, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_NO_STAND && r.n_route == 0,
			  "boat top, box not solid: no route (code %d)", (int)c);
		/* from the floor beside the basin a walk never crosses the boat */
		rs.solid = 1u;
		const float e_floor[3] = {-0.90F, 5.62F, -0.60F};
		const float south[2] = {-0.90F, 3.40F};
		c = vehicle_smoke_guest_route(&rs, e_floor, south, &r);
		bool over = false;
		ax = e_floor[0];
		az = e_floor[2];
		for(unsigned i = 0; c == VEHICLE_SMOKE_REACH_OK && i < r.n_route; i++) {
			for(int k = 0; k <= 200; k++) {
				float f = (float)k / 200.0F;
				float x = ax + (r.route[i][0] - ax) * f;
				float z = az + (r.route[i][1] - az) * f;
				if(x + 0.3F > boat[0] && x - 0.3F < boat[3]
				   && z + 0.3F > boat[2] && z - 0.3F < boat[5])
					over = true;
			}
			ax = r.route[i][0];
			az = r.route[i][1];
		}
		CHECK(c == VEHICLE_SMOKE_REACH_OK && r.n_route > 0 && !over,
			  "floor start: the walk goes round the boat, never over it "
			  "(code %d, %u legs)", (int)c, r.n_route);

		/* the occupied boat (the boat run): the host rides it, P2 still
		 * stands on its top inside the rider's box; the next probe's stand
		 * is on the floor beside the basin, and the real pick from there
		 * (eye at floor height) names the boat */
		const float boat2[6] = {-2.415F, 4.000F, 0.150F, -0.915F, 4.600F, 1.650F};
		const float pig2[6] = {2.050F, 4.000F, 1.100F, 2.950F, 4.900F, 2.000F};
		const float cart2[6] = {-0.990F, 4.150F, 2.010F, -0.010F, 4.850F, 2.990F};
		const float rider[6] = {-1.965F, 4.600F, 0.600F, -1.365F, 6.400F, 1.200F};
		copy6(sc.boat, boat2);
		copy6(sc.pig, pig2);
		copy6(sc.cart, cart2);
		copy6(sc.host, rider);
		reach_scene(&sc, &rs);
		rs.solid = 1u;
		const float e2[3] = {-1.665F, 6.220F, 0.900F};
		c = vehicle_smoke_guest_stand(&rs, e2, &r);
		bool beside = !(r.stand[0] + 0.3F > boat2[0] && r.stand[0] - 0.3F < boat2[3]
						&& r.stand[1] + 0.3F > boat2[2]
						&& r.stand[1] - 0.3F < boat2[5]);
		bool floor_ok = fx_cell((int)floorf(r.stand[0]), 3,
								(int)floorf(r.stand[1])) == VEHICLE_SMOKE_CELL_SOLID;
		CHECK(c == VEHICLE_SMOKE_REACH_OK && r.n_route > 0 && beside && floor_ok,
			  "occupied boat, P2 on its top: stand (%.2f, %.2f) on the floor "
			  "beside it (code %d, %u legs)", r.stand[0], r.stand[1], (int)c,
			  r.n_route);
		if(c == VEHICLE_SMOKE_REACH_OK) {
			const float se[3] = {r.stand[0], 5.62F, r.stand[1]};
			struct camera_ray_result h = pick(&sc, se, r.aim);
			CHECK(h.entity_hit && h.entity_id == ID_BOAT,
				  "occupied boat: the real pick from the floor stand names the "
				  "boat (hit=%d id=%u)", h.entity_hit, (unsigned)h.entity_id);
		}
	}

	/* r7 (VEHICLE robot r7): the server's own gate. Every entity use is
	 * refused unless the straight line from the player's eye to the target's
	 * origin has no occluding block strictly between (Beta canEntityBeSeen,
	 * EntityLiving.java:73-75, called by NetServerHandler.java func_6006_a).
	 * V6 cart runs 015222/015248: P2 at home, eye (-2.71, 5.62, 0.94), the
	 * empty cart resting at (-0.51, 4.5, 2.5); the camera ray picks the
	 * cart's box, but the line to its origin crosses the stone end stop
	 * (-2,4,2): the server refused with no_line_of_sight. */
	{
		struct vehicle_smoke_reach_scene rs;
		memset(&sc, 0, sizeof(sc));
		sc.target = ID_CART;
		sc.kind = VSP_CART;
		const float boat[6] = {-1.650F, 3.885F, 0.150F, -0.150F, 4.485F, 1.650F};
		const float pig[6] = {2.000F, 4.000F, 1.100F, 2.900F, 4.900F, 2.000F};
		const float cart[6] = {-1.000F, 4.150F, 2.010F, -0.020F, 4.850F, 2.990F};
		const float host[6] = {3.400F, 4.000F, 1.400F, 4.000F, 5.800F, 2.000F};
		copy6(sc.boat, boat);
		copy6(sc.pig, pig);
		copy6(sc.cart, cart);
		copy6(sc.host, host);
		reach_scene(&sc, &rs);
		rs.solid = 2u; /* occ[0] is the boat */
		const float origin[3] = {-0.51F, 4.5F, 2.5F};
		const float e[3] = {-2.71F, 5.62F, 0.94F};
		struct vehicle_smoke_reach r;
		/* without the server's line the old aim is content at home */
		enum vehicle_smoke_reach_code c = vehicle_smoke_guest_aim(&rs, e, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_OK,
			  "cart from home, pick only: aim OK (code %d) -- the logged press",
			  (int)c);
		rs.sight = true;
		memcpy(rs.sight_to, origin, sizeof(origin));
		rs.opaque = scene_opaque;
		c = vehicle_smoke_guest_aim(&rs, e, &r);
		CHECK(c == VEHICLE_SMOKE_REACH_SIGHT,
			  "cart from home: the end stop hides its origin, aim is NOT OK "
			  "(code %d, want %d)", (int)c, (int)VEHICLE_SMOKE_REACH_SIGHT);
		c = vehicle_smoke_guest_stand(&rs, e, &r);
		/* an independent walk of the stand's line: no opaque cell strictly
		 * between the eye's cell and the origin's cell */
		const float se[3] = {r.stand[0], 5.62F, r.stand[1]};
		bool clear = true;
		int ex = (int)floorf(se[0]), ey = (int)floorf(se[1]),
			ez = (int)floorf(se[2]);
		int ox = (int)floorf(origin[0]), oy = (int)floorf(origin[1]),
			oz = (int)floorf(origin[2]);
		for(int k = 1; k < 2000; k++) {
			float f = (float)k / 2000.0F;
			int x = (int)floorf(se[0] + (origin[0] - se[0]) * f);
			int y = (int)floorf(se[1] + (origin[1] - se[1]) * f);
			int z = (int)floorf(se[2] + (origin[2] - se[2]) * f);
			if((x == ex && y == ey && z == ez) || (x == ox && y == oy && z == oz))
				continue;
			if(scene_opaque(NULL, x, y, z))
				clear = false;
		}
		CHECK(c == VEHICLE_SMOKE_REACH_OK && r.n_route > 0 && clear,
			  "cart from home: walks to a stand (%.2f, %.2f) that sees its "
			  "origin (code %d, %u legs, clear %d)", r.stand[0], r.stand[1],
			  (int)c, r.n_route, (int)clear);
		if(c == VEHICLE_SMOKE_REACH_OK) {
			struct camera_ray_result h = pick(&sc, se, r.aim);
			CHECK(h.entity_hit && h.entity_id == ID_CART,
				  "cart: the real pick from that stand names the cart "
				  "(hit=%d id=%u)", h.entity_hit, (unsigned)h.entity_id);
		}
	}

	/* r10 (VEHICLE robot r10): the HOST's hop aim. FV9 run
	 * vs_pc_cart_20261113_022852: the host rides the cart, eye
	 * (-0.51, 5.5, 2.5), and aims at the boat's nearest hull point 1.377 m
	 * away; the line enters the ridden cart's own box first, so the real
	 * pick named the cart on 14726 of 14726 frames (Beta getMouseOver
	 * excludes only the viewer). vehicle_smoke_host_aim takes the hull point
	 * whose line reaches the boat first. */
	{
		struct scene hs;
		memset(&hs, 0, sizeof(hs));
		const float boat[6] = {-1.650F, 3.907F, 0.150F, -0.150F, 4.507F, 1.650F};
		const float pig[6] = {2.000F, 4.000F, 1.100F, 2.900F, 4.900F, 2.000F};
		const float cart[6] = {-1.000F, 4.150F, 2.010F, -0.020F, 4.850F, 2.990F};
		const float p2[6] = {-0.880F, 4.000F, -1.420F, -0.280F, 5.800F, -0.820F};
		copy6(hs.boat, boat);
		copy6(hs.pig, pig);
		copy6(hs.cart, cart);
		copy6(hs.host, p2); /* the OTHER player's body, here P2's */
		const float e[3] = {-0.51F, 5.5F, 2.5F};
		float a[3];
		vehicle_smoke_hull_aim(boat, e, a);
		struct camera_ray_result h = pick_host(&hs, e, a);
		CHECK(h.entity_hit && h.entity_id == ID_CART,
			  "host on the cart, nearest hull point of the boat: the real pick "
			  "names the ridden cart (logged) (hit=%d id=%u)", h.entity_hit,
			  (unsigned)h.entity_id);
		struct vehicle_smoke_reach_scene rs;
		memset(&rs, 0, sizeof(rs));
		rs.kind = VSP_BOAT;
		copy6(rs.target, boat);
		copy6(rs.occ[rs.n_occ++], cart);
		copy6(rs.occ[rs.n_occ++], pig);
		copy6(rs.occ[rs.n_occ++], p2);
		rs.cell = scene_cell;
		rs.reach = VEHICLE_SMOKE_HOST_REACH;
		rs.grid = VEHICLE_SMOKE_HOST_GRID;
		bool model = vehicle_smoke_host_aim(&rs, e, a);
		h = pick_host(&hs, e, a);
		CHECK(model && h.entity_hit && h.entity_id == ID_BOAT,
			  "host on the cart: the host aim clears the ridden cart, the real "
			  "pick names the boat (model %d hit=%d id=%u)", (int)model,
			  h.entity_hit, (unsigned)h.entity_id);
	}

	/* r10 (VEHICLE robot r10, the re-laid fixture). First the reason: on the
	 * OLD layout the mounted pig -> boat hop cannot be picked even in its
	 * best pose (FV9 vs_pc_pig_20261113_023054: the pig against the west
	 * fence, eye (2.450, 6.295, 0.450); the boat against the east wall, hull
	 * point (-0.200, 4.431, 0.450), 3.24 m: 14418 of 14419 frames no hit). */
	{
		struct scene hs;
		memset(&hs, 0, sizeof(hs));
		const float boat[6] = {-1.650F, 3.881F, 0.150F, -0.150F, 4.481F, 1.650F};
		const float pig[6] = {2.000F, 4.000F, 0.000F, 2.900F, 4.900F, 0.900F};
		const float cart[6] = {-1.000F, 4.150F, 2.010F, -0.020F, 4.850F, 2.990F};
		const float p2[6] = {-0.880F, 4.000F, -1.420F, -0.280F, 5.800F, -0.820F};
		copy6(hs.boat, boat);
		copy6(hs.pig, pig);
		copy6(hs.cart, cart);
		copy6(hs.host, p2);
		const float e[3] = {2.450F, 6.295F, 0.450F};
		struct vehicle_smoke_reach_scene rs;
		memset(&rs, 0, sizeof(rs));
		rs.kind = VSP_BOAT;
		copy6(rs.target, boat);
		copy6(rs.occ[rs.n_occ++], pig);
		copy6(rs.occ[rs.n_occ++], cart);
		copy6(rs.occ[rs.n_occ++], p2);
		rs.cell = scene_cell;
		rs.reach = 3.0F; /* the product's own limit, no robot margin */
		rs.grid = VEHICLE_SMOKE_HOST_GRID;
		float a[3];
		bool model = vehicle_smoke_host_aim(&rs, e, a);
		struct camera_ray_result h = pick_host(&hs, e, a);
		CHECK(!model && !h.entity_hit,
			  "OLD layout, pig -> boat in its best pose: no line within the "
			  "3.0 m pick (model %d, real pick hit=%d id=%u)", (int)model,
			  h.entity_hit, (unsigned)h.entity_id);
	}

	/* the re-laid fixture: every mounted switch hop and every on-foot host
	 * hop, in every pose, through the robot's aim and the real pick */
	s_pick_cell = pick_cell2;
	s_pick_boxes = pick_boxes2;
	/* r11: the attempt record's `los` is the server's sight line. An open
	 * door on the line does not hide the pig (FV10 boat tape ops 11/22-25:
	 * the old record read the door as a wall, vehicle_action_reach); the
	 * stone stop on the line to the cart does. */
	{
		const float eye_n[3] = {-1.7F, 5.62F, 0.2F}; /* north of the pen door */
		const float pig_o[3] = {-1.7F, 4.0F, 2.5F};
		const float eye_s[3] = {0.5F, 4.8F, -1.9F}; /* behind the stone stop */
		const float cart_o[3] = {0.5F, 4.5F, 0.49F};
		const float eye_h[3] = {1.6F, 5.62F, 0.5F}; /* P2's home */
		bool door_on_line = fx2_block(-2, 5, 1) == VEHICLE_SMOKE_CELL_DOOR
			&& fx2_block(-2, 4, 1) == VEHICLE_SMOKE_CELL_DOOR
			&& fx2_block(0, 4, -1) == FX2_STONE;
		bool through_door = vehicle_smoke_record_los(eye_n, pig_o, VSP_PIG,
													 record_opaque2, NULL);
		bool behind_stone = vehicle_smoke_record_los(eye_s, cart_o, VSP_CART,
													 record_opaque2, NULL);
		bool from_home = vehicle_smoke_record_los(eye_h, cart_o, VSP_CART,
												  record_opaque2, NULL);
		printf("  record los (r11): through the open door %d, behind the "
			   "stone stop %d, home -> cart %d\n", through_door, behind_stone,
			   from_home);
		if(!door_on_line || !through_door || behind_stone || !from_home) {
			printf("FAIL record los: an open door must not hide the pig, the "
				   "stone stop must hide the cart\n");
			failures++;
		}
	}
	fx2_sweep(VSP_BOAT, VSP_PIG, "boat -> pig");
	fx2_sweep(VSP_BOAT, VSP_CART, "boat -> cart");
	fx2_sweep(VSP_PIG, VSP_BOAT, "pig -> boat");
	fx2_sweep(VSP_PIG, VSP_CART, "pig -> cart");
	fx2_sweep(VSP_CART, VSP_BOAT, "cart -> boat");
	fx2_sweep(VSP_CART, VSP_PIG, "cart -> pig");
	fx2_sweep(FX2_FOOT, VSP_BOAT, "host cell -> boat");
	fx2_sweep(FX2_FOOT, VSP_PIG, "host cell -> pig");
	fx2_sweep(FX2_FOOT, VSP_CART, "host cell -> cart");
	s_fx2_reach = 3.0F;
	s_fx2_by = FX2_BY_TURNED;
	s_fx2_seat0 = 2;
	s_fx2_seat1 = 3;
	fx2_sweep(VSP_BOAT, VSP_PIG, "boat turned 90 deg -> pig (3.0 m)");
	fx2_sweep(VSP_BOAT, VSP_CART, "boat turned 90 deg -> cart (3.0 m)");
	s_fx2_reach = VEHICLE_SMOKE_HOST_REACH;
	s_fx2_by = FX2_BY;
	s_fx2_seat0 = 0;
	s_fx2_seat1 = 1;

	/* P2 on the re-laid fixture: from its home cell (east of the host and
	 * the track) a stand and an aim the real pick confirms, for each target
	 * wherever it is; the way home out of the pen (through a door) and off
	 * the boat's top */
	{
		unsigned n = 0, bad = 0, first_to = 0;
		float first_v = 0.0F;
		int first_code = 0;
		for(int to = 0; to < 3; to++)
			for(int k = 0; k < 5; k++) {
				struct fx2_pose p = {-1.0F, 4.0F, 0.0F, 0.4F, 0.0F,
									 -1.0F, 2.5F, 1.0F};
				float v;
				if(to == VSP_BOAT) {
					if(k >= 3)
						continue;
					p.bx = v = FX2_BX[k];
				} else if(to == VSP_PIG)
					p.pc = v = FX2_PC[k];
				else
					p.cz = v = FX2_CZ[k];
				struct vehicle_smoke_reach_scene rs;
				struct scene hs;
				fx2_guest_scene(&p, to, &rs, &hs);
				struct vehicle_smoke_reach r;
				enum vehicle_smoke_reach_code c
					= vehicle_smoke_guest_stand(&rs, FX2_H1_EYE, &r);
				bool ok = c == VEHICLE_SMOKE_REACH_OK;
				if(ok) {
					static const uint32_t ids[3] = {[VSP_BOAT] = ID_BOAT,
													[VSP_PIG] = ID_PIG,
													[VSP_CART] = ID_CART};
					const float se[3] = {r.stand[0], 5.62F, r.stand[1]};
					struct camera_ray_result h = pick(&hs, se, r.aim);
					ok = h.entity_hit && h.entity_id == ids[to];
				}
				n++;
				if(!ok && !bad++) {
					first_to = (unsigned)to;
					first_v = v;
					first_code = (int)c;
				}
			}
		CHECK(bad == 0, "r10 P2 from home: stand + aim, real pick names the "
			  "target in %u of %u poses (first bad: kind %u at %.3f, code %d)",
			  n - bad, n, first_to, first_v, first_code);

		const float home[2] = {FX2_H1_EYE[0], FX2_H1_EYE[2]};
		n = bad = 0;
		unsigned no_door = 0, panel = 0;
		for(int c5 = 0; c5 < 5; c5++)
			for(int k = 0; k < 5; k += 2) {
				struct fx2_pose p = {-1.0F, 4.0F, 0.0F, 0.4F, 0.0F,
									 FX2_PC[c5], 2.5F, FX2_CZ[k]};
				struct vehicle_smoke_reach_scene rs;
				struct scene hs;
				fx2_guest_scene(&p, VSP_PIG, &rs, &hs);
				/* P2 just got off the pig: on its spot, feet on the floor */
				const float e[3] = {p.pc, 5.62F, p.pz};
				struct vehicle_smoke_reach r;
				enum vehicle_smoke_reach_code c
					= vehicle_smoke_guest_route(&rs, e, home, &r);
				bool door = false;
				float ax = e[0], az = e[2];
				for(unsigned i = 0; c == VEHICLE_SMOKE_REACH_OK && i < r.n_route;
					i++) {
					for(int s = 0; s <= 200; s++) {
						float f = (float)s / 200.0F;
						float x = ax + (r.route[i][0] - ax) * f;
						float z = az + (r.route[i][1] - az) * f;
						int cx = (int)floorf(x), cz = (int)floorf(z);
						if(fx2_block(cx, 4, cz) == VEHICLE_SMOKE_CELL_DOOR) {
							door = true;
							/* beside the panel (x 0..0.1875 of the cell) */
							if(x - 0.3F < (float)cx + 0.1875F)
								panel++;
						}
					}
					ax = r.route[i][0];
					az = r.route[i][1];
				}
				n++;
				if(c != VEHICLE_SMOKE_REACH_OK || !r.n_route
				   || fabsf(ax - home[0]) > 0.01F || fabsf(az - home[1]) > 0.01F)
					bad++;
				else if(!door)
					no_door++;
			}
		CHECK(bad == 0 && no_door == 0 && panel == 0,
			  "r10 P2 off the pig, in the pen: route home through a door, "
			  "beside its panel, in %u of %u poses (%u routes met no door, "
			  "%u samples across a panel)", n - bad, n, no_door, panel);

		n = bad = 0;
		for(int a = 0; a < 3; a++)
			for(int b = 0; b < 3; b++) {
				struct fx2_pose p = {FX2_BX[a], 4.0F, FX2_BZ[b], 0.4F, 0.0F,
									 -1.0F, 2.5F, 1.0F};
				struct vehicle_smoke_reach_scene rs;
				struct scene hs;
				fx2_guest_scene(&p, VSP_BOAT, &rs, &hs);
				/* P2 just got off the boat: on its top (box top + 1.62) */
				const float e[3] = {p.bx, p.by + 0.6F + 1.62F, p.bz};
				struct vehicle_smoke_reach r;
				n++;
				if(vehicle_smoke_guest_route(&rs, e, home, &r)
				   != VEHICLE_SMOKE_REACH_OK || !r.n_route) {
					if(!bad)
						printf("     first bad boat-top pose: boat %.2f, %.2f\n",
							   p.bx, p.bz);
					bad++;
				}
			}
		CHECK(bad == 0, "r10 P2 off the boat, on its top: route home in %u of "
			  "%u poses", n - bad, n);
	}

	veh_robot2_cases();
	veh_gaps_cases();

	printf("%s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
