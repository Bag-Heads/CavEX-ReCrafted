/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Soft-snap melee assist; the contract is in attack_assist.h. */

#include <assert.h>
#include <float.h>
#include <math.h>

#include "../block/aabb.h"
#include "../block/blocks.h"
#include "../entity/entity_painting.h"
#include "../entity/monsters_object.h"
#include "../network/piston_moving_transport.h"
#include "../world.h"
#include "attack_assist.h"

/* Ranking treats angles inside the same 0.1-degree bucket as equal, so the
 * "then distance" tie-break is reachable with float geometry (and two targets
 * a hair apart in angle do not flicker between frames). */
#define ATTACK_ASSIST_ANGLE_BUCKET_DEG 0.1F
/* Distance from the look ray to the hitbox: ternary-search iterations over
 * the ray parameter (the squared distance is convex along the ray). 48
 * iterations shrink [0, 3.0] below 1e-7 blocks. */
#define ATTACK_ASSIST_SEARCH_ITERS 48
/* The corrected ray aims this far inside the hitbox (per axis, capped at the
 * half-extent) so a surface-grazing float ray cannot miss the box it aims at. */
#define ATTACK_ASSIST_AIM_INSET 1e-3F

float attack_assist_half_angle_deg(int level, bool remote_session) {
	if(remote_session)
		return 0.0F;
	switch(level) {
		case ATTACK_ASSIST_LOW: return 3.0F;
		case ATTACK_ASSIST_NORMAL: return 6.0F;
		default: return 0.0F;
	}
}

bool attack_assist_eligible(const struct entity* e) {
	if(!e || e->id == 0 || e->delay_destroy == 0 || e->type != ENTITY_MONSTER
	   || !e->getBoundingBox)
		return false;
	if(e->data.monster.death_time > 0)
		return false;
	switch(e->data.monster.id) {
		case MONSTER_ZOMBIE:
		case MONSTER_CREEPER:
		case MONSTER_SKELETON:
		case MONSTER_SPIDER:
		case MONSTER_SLIME_SMALL:
		case MONSTER_SLIME_MEDIUM:
		case MONSTER_SLIME_BIG:
		case MONSTER_GHAST:
		case MONSTER_GIANT: return true;
		/* Angry neutrals. A wild wolf's ANGRY bit (Beta dataWatcher 16) is
		 * set by a player attack and targets players; a tamed wolf is a pet
		 * whatever its flags say. The pigman bit mirrors anger_level > 0. */
		case MONSTER_WOLF:
			return (e->data.monster.wolf_flags & WOLF_FLAG_ANGRY)
				&& !(e->data.monster.wolf_flags & WOLF_FLAG_TAMED);
		case MONSTER_PIG_ZOMBIE: return e->data.monster.pig_zombie_angry;
		default: return false; /* passive animals, squid */
	}
}

/* Beta canBeCollidedWith() for the client entity kinds [b1.7.3: Entity.java
 * :710 false by default; true in EntityLiving:81 (mobs, players), Minecart
 * :132, Boat:98, Painting:196, TNTPrimed:34, FallingSand:33, Fireball:194].
 * Items, arrows, eggs, snowballs and the fishing bobber keep the default
 * false. A fireball reaches the client as an ENTITY_ARROW display with
 * data.arrow.fireball set. Local player bodies are never collidable here:
 * the own body is the viewer, and the split peer is admitted separately
 * (attack_live_peer). Dead (isDead) = delay_destroy == 0. */
static bool attack_pick_collidable(const struct entity* e) {
	if(!e || e->delay_destroy == 0)
		return false;
	switch(e->type) {
		case ENTITY_MONSTER:
		case ENTITY_REMOTE_PLAYER:
		case ENTITY_MINECART:
		case ENTITY_BOAT:
		case ENTITY_PAINTING:
		case ENTITY_PRIMED_TNT:
		case ENTITY_FALLING_SAND:
		case ENTITY_FIREBALL: return true;
		case ENTITY_ARROW: return e->data.arrow.fireball;
		default: return false;
	}
}

/* Beta getCollisionBorderSize [Entity.java:989-991 0.1F;
 * EntityFireball.java:198-200 1.0F]. */
static float attack_pick_border(const struct entity* e) {
	return e->type == ENTITY_FIREBALL
			|| (e->type == ENTITY_ARROW && e->data.arrow.fireball)
		? 1.0F : 0.1F;
}

/* The entity's pick box, before the growth [EntityRenderer.java:111-112]. Paintings keep
 * their click box in their own placement fields (entity_aabb_intersect_ray's
 * rule: getBoundingBox stays NULL for them on purpose). */
static bool attack_pick_box(const struct entity* e, struct AABB* box) {
	if(e->type == ENTITY_PAINTING) {
		painting_compute_geometry(e->data.painting.art_index,
			e->data.painting.direction, e->data.painting.tile_x,
			e->data.painting.tile_y, e->data.painting.tile_z, NULL, box);
	} else if(!e->getBoundingBox || e->getBoundingBox(e, box) == 0) {
		return false;
	}
	/* C56: the border is grown by the caller, in double (pick_box_rel). */
	return true;
}

/* ---- C56: Beta getMouseOver distances in double, eye-relative ----------
 * Every distance the block-vs-entity decision compares is measured from the
 * eye in double: box coordinates (floats, exact in double) minus the eye
 * (a float, exact in double), so the same geometry gives the same answer at
 * x = 2,097,152 as at spawn (float absolute coordinates there have a 0.25
 * step, which swallowed the 0.1 border and made ties out of gaps). Beta does
 * this math in double too (Vec3D / AxisAlignedBB). */
struct pick_ray_d {
	double o[3]; /* the eye, absolute */
	double d[3]; /* unit look direction */
};

/* Slab clip of an eye-relative box [lo, hi] (the eye is the origin) along
 * the unit d, from 0 to `reach`. *t_in = the entry distance: the largest
 * per-axis entry, clamped at 0 (so 0 when the eye is inside). Returns whether
 * the ray really meets the box within reach. *t_in is written even on a miss
 * (the would-be entry, for callers that already know there is a hit). */
static bool pick_clip_d(const double lo[3], const double hi[3],
						const double d[3], double reach, double* t_in) {
	double tmin = 0.0, tmax = reach;
	bool hit = true;
	for(int a = 0; a < 3; a++) {
		if(fabs(d[a]) < 1e-12) {
			if(0.0 < lo[a] || 0.0 > hi[a])
				hit = false;
			continue;
		}
		double t1 = lo[a] / d[a], t2 = hi[a] / d[a];
		if(t1 > t2) { double s = t1; t1 = t2; t2 = s; }
		if(t1 > tmin) tmin = t1;
		if(t2 < tmax) tmax = t2;
	}
	*t_in = tmin;
	return hit && tmin <= tmax;
}

/* An absolute float box (plus a uniform growth g, applied in double as Beta's
 * AxisAlignedBB.expand does) made eye-relative. */
static void pick_box_rel(const struct pick_ray_d* r, const struct AABB* b,
						 double g, double lo[3], double hi[3]) {
	lo[0] = ((double)b->x1 - g) - r->o[0];
	lo[1] = ((double)b->y1 - g) - r->o[1];
	lo[2] = ((double)b->z1 - g) - r->o[2];
	hi[0] = ((double)b->x2 + g) - r->o[0];
	hi[1] = ((double)b->y2 + g) - r->o[1];
	hi[2] = ((double)b->z2 + g) - r->o[2];
}

/* The look ray in double, from the camera angles (the formula of the 4.0
 * block walk in attack_pick and of camera_get_ray). */
static void pick_ray_from_camera(const struct camera* c, struct pick_ray_d* r) {
	r->o[0] = c->x;
	r->o[1] = c->y;
	r->o[2] = c->z;
	double rx = c->rx, ry = c->ry;
	r->d[0] = sin(rx) * sin(ry);
	r->d[1] = cos(ry);
	r->d[2] = cos(rx) * sin(ry);
}

/* Does the block in cell (x, y, z) have a ray box the double ray enters at
 * a distance <= t_limit (a tie counts: the block wins it)? The boxes come
 * from cell_boxes. Without that hook (test fixtures), or past the box cap,
 * the injected cell test decides whether the cell holds a block on the ray,
 * and the whole cell cube stands for it: no box in the cell is entered
 * earlier, so this can only favour the block. */
#define ATTACK_PICK_MAX_BOXES 16
static bool pick_cell_blocks_by(const struct attack_pick_input* in,
								const struct pick_ray_d* r, w_coord_t x,
								w_coord_t y, w_coord_t z, double t_limit) {
	double lo[3], hi[3], t;
	if(in->cell_boxes) {
		struct AABB boxes[ATTACK_PICK_MAX_BOXES];
		size_t n = in->cell_boxes(in->cell_user, x, y, z, boxes,
								  ATTACK_PICK_MAX_BOXES);
		if(n == 0)
			return false;
		if(n <= ATTACK_PICK_MAX_BOXES) {
			for(size_t k = 0; k < n; k++) {
				const struct AABB* b = boxes + k;
				lo[0] = ((double)x + b->x1) - r->o[0];
				lo[1] = ((double)y + b->y1) - r->o[1];
				lo[2] = ((double)z + b->z1) - r->o[2];
				hi[0] = ((double)x + b->x2) - r->o[0];
				hi[1] = ((double)y + b->y2) - r->o[1];
				hi[2] = ((double)z + b->z2) - r->o[2];
				if(pick_clip_d(lo, hi, r->d, t_limit, &t))
					return true;
			}
			return false;
		}
	} else {
		enum side s = SIDE_BOTTOM;
		struct ray fr = {.x = (float)r->o[0], .y = (float)r->o[1],
						 .z = (float)r->o[2], .dx = (float)r->d[0],
						 .dy = (float)r->d[1], .dz = (float)r->d[2]};
		if(!in->cell(in->cell_user, x, y, z, &fr, &s))
			return false;
	}
	lo[0] = (double)x - r->o[0];
	lo[1] = (double)y - r->o[1];
	lo[2] = (double)z - r->o[2];
	hi[0] = lo[0] + 1.0;
	hi[1] = lo[1] + 1.0;
	hi[2] = lo[2] + 1.0;
	return pick_clip_d(lo, hi, r->d, t_limit, &t);
}

/* Round 2 (Sol R53): Beta's block distance, from a DOUBLE eye-relative cell
 * walk of its own -- never from the float block-selection walk, whose
 * absolute endpoint rounds by up to 0.125 per axis at 2,097,152 and can pass
 * beside a slab the true ray hits. Walks the cells the ray crosses from the
 * eye, visiting every cell whose ENTRY distance is <= t_limit (inclusive),
 * and says whether any block there is entered at <= t_limit. Where the ray
 * leaves a cell exactly through an edge or corner, the edge/corner
 * neighbours are tested too (testing a cell the ray does not cross is
 * harmless: the box clip is exact).
 * Round 3 (Sol R53b): nothing is accumulated. Each axis's next boundary
 * distance is computed afresh from the integer cell boundary,
 * ((double)boundary - eye) / dir -- the same exact eye-relative difference
 * and the same division the box clip (pick_clip_d) uses for a box face on
 * that boundary, and for an entity face at the same place. Equal geometry
 * therefore gives bit-equal distances, and a tie keeps the block. */
static double pick_cell_exit_t(const struct pick_ray_d* r, const long c[3],
							   const int step[3], int a) {
	if(step[a] > 0)
		return ((double)(c[a] + 1) - r->o[a]) / r->d[a];
	if(step[a] < 0)
		return ((double)c[a] - r->o[a]) / r->d[a];
	return HUGE_VAL;
}

#define ATTACK_PICK_MAX_CELLS 64
static bool pick_blocked_before(const struct attack_pick_input* in,
								const struct pick_ray_d* r, double t_limit) {
	long c[3];
	int step[3];
	for(int a = 0; a < 3; a++) {
		c[a] = (long)floor(r->o[a]);
		step[a] = r->d[a] > 1e-12 ? 1 : (r->d[a] < -1e-12 ? -1 : 0);
	}
	for(int i = 0; i < ATTACK_PICK_MAX_CELLS; i++) {
		if(pick_cell_blocks_by(in, r, (w_coord_t)c[0], (w_coord_t)c[1],
							   (w_coord_t)c[2], t_limit))
			return true;
		double tx[3];
		for(int a = 0; a < 3; a++)
			tx[a] = pick_cell_exit_t(r, c, step, a);
		double tn = fmin(tx[0], fmin(tx[1], tx[2]));
		/* tn = the next cell's entry; visited while <= t_limit. */
		if(tn > t_limit)
			return false;
		int mask = 0;
		for(int a = 0; a < 3; a++)
			if(tx[a] == tn)
				mask |= 1 << a;
		/* Edge/corner exit: the neighbours across a proper subset of the
		 * tied axes. */
		for(int sub = (mask - 1) & mask; sub > 0; sub = (sub - 1) & mask) {
			long n[3] = {c[0], c[1], c[2]};
			for(int a = 0; a < 3; a++)
				if(sub & (1 << a))
					n[a] += step[a];
			if(pick_cell_blocks_by(in, r, (w_coord_t)n[0], (w_coord_t)n[1],
								   (w_coord_t)n[2], t_limit))
				return true;
		}
		for(int a = 0; a < 3; a++)
			if(mask & (1 << a))
				c[a] += step[a];
	}
	return true; /* never reached within 3.0 blocks; fail toward the block */
}

/* [EntityRenderer.java:113-125]: an eye inside the grown box picks it at
 * distance 0 (isVecInside); otherwise the slab clip's entry point within
 * `reach` of the eye. r->d is unit length, so t is a distance. C56: in
 * double, eye-relative; the border is grown in double (Beta expands its
 * double box by the float border). */
static bool attack_pick_ray(const struct entity* e, const struct pick_ray_d* r,
							double reach, double* out_t) {
	struct AABB b;
	if(!attack_pick_box(e, &b))
		return false;
	double lo[3], hi[3];
	pick_box_rel(r, &b, (double)attack_pick_border(e), lo, hi);
	if(0.0 > lo[0] && 0.0 < hi[0] && 0.0 > lo[1] && 0.0 < hi[1]
	   && 0.0 > lo[2] && 0.0 < hi[2]) {
		*out_t = 0.0;
		return true;
	}
	return pick_clip_d(lo, hi, r->d, reach, out_t);
}

/* Never ray targets and never occluders: this pane's body and every entity
 * Beta's pick ignores (not canBeCollidedWith). */
static bool attack_ray_skips(const struct entity* e,
							 const struct entity* self) {
	return !e || e == self || !attack_pick_collidable(e);
}

/* The local split peer body, when it may take part in this pick (see
 * attack_pick_input.peer): present in this pane's entity view under its own
 * id, not this pane's body, alive, and boxed. */
static const struct entity* attack_live_peer(const struct attack_pick_input* in) {
	const struct entity* ent = in->peer;
	const struct entity* e = in->self;
	if(!ent || ent == e)
		return NULL;
	/* Membership first: only a body this view really holds is dereferenced. */
	struct entity** slot = dict_entity_get(*in->entities, ent->id);
	if(!slot || *slot != ent)
		return NULL;
	if(e && ent->world && e->world && ent->world != e->world)
		return NULL;
	return ent->health > 0 && ent->getBoundingBox ? ent : NULL;
}

static float clampf(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static float ray_box_dist2(const vec3 o, const vec3 d, float s,
						   const struct AABB* b, vec3 on_box) {
	vec3 q = {o[0] + d[0] * s, o[1] + d[1] * s, o[2] + d[2] * s};
	on_box[0] = clampf(q[0], b->x1, b->x2);
	on_box[1] = clampf(q[1], b->y1, b->y2);
	on_box[2] = clampf(q[2], b->z1, b->z2);
	return glm_vec3_distance2(q, on_box);
}

/* The hitbox point nearest the look ray over [0, reach]. Among equally near
 * points the search keeps the one nearest the eye (the larger, conservative
 * angle). */
static void nearest_box_point(const vec3 o, const vec3 d, float reach,
							  const struct AABB* b, vec3 out) {
	float lo = 0.0F, hi = reach;
	vec3 tmp;
	for(int i = 0; i < ATTACK_ASSIST_SEARCH_ITERS; i++) {
		float m1 = lo + (hi - lo) / 3.0F;
		float m2 = hi - (hi - lo) / 3.0F;
		if(ray_box_dist2(o, d, m1, b, tmp) <= ray_box_dist2(o, d, m2, b, tmp))
			hi = m2;
		else
			lo = m1;
	}
	ray_box_dist2(o, d, lo, b, out);
}

static float inset_axis(float v, float lo, float hi) {
	float half = (hi - lo) * 0.5F;
	float inset = half < ATTACK_ASSIST_AIM_INSET ? half : ATTACK_ASSIST_AIM_INSET;
	return clampf(v, lo + inset, hi - inset);
}

struct assist_candidate {
	const struct entity* e;
	int bucket;
	float dist;
};

static bool candidate_better(const struct assist_candidate* a,
							 const struct assist_candidate* b) {
	if(!b->e)
		return true;
	if(a->bucket != b->bucket)
		return a->bucket < b->bucket;
	if(a->dist != b->dist)
		return a->dist < b->dist;
	return a->e->id < b->e->id;
}

/* Is no block hit before `target` along the corrected ray, and is no other
 * ray-targetable entity hit before it? C56: a block occludes only when the
 * ray enters it no farther than the target's entry (getMouseOver's rule; a
 * tie keeps the block), both in double from the eye, found by the same
 * double cell walk as the direct pick (round 2: no float walk). A rail or
 * slab beyond the target's entry no longer hides it. */
static bool assist_line_clear(const struct attack_pick_input* in,
							  const struct entity* target, const vec3 o,
							  const vec3 aim, const vec3 dir, float t_target) {
	(void)aim; /* the corrected direction already points at it */
	struct pick_ray_d r = {.o = {o[0], o[1], o[2]},
						   .d = {dir[0], dir[1], dir[2]}};
	double n = sqrt(r.d[0] * r.d[0] + r.d[1] * r.d[1] + r.d[2] * r.d[2]);
	struct AABB tb;
	if(!(n > 0.0) || target->getBoundingBox(target, &tb) == 0)
		return false;
	for(int a = 0; a < 3; a++)
		r.d[a] /= n;
	double lo[3], hi[3], t_entry;
	pick_box_rel(&r, &tb, 0.0, lo, hi);
	pick_clip_d(lo, hi, r.d, HUGE_VAL, &t_entry);
	if(pick_blocked_before(in, &r, t_entry))
		return false;
	dict_entity_it_t it;
	for(dict_entity_it(it, *in->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		const struct entity* e = dict_entity_cref(it)->value;
		if(e == target || attack_ray_skips(e, in->self))
			continue;
		float t;
		if(entity_aabb_intersect_ray(o, dir, e, &t) && t >= 0.0F
		   && t <= t_target)
			return false;
	}
	/* The split peer body occludes like any other ray-targetable entity. */
	const struct entity* peer = attack_live_peer(in);
	float tp;
	if(peer && peer != target && entity_aabb_intersect_ray(o, dir, peer, &tp)
	   && tp >= 0.0F && tp <= t_target)
		return false;
	return true;
}

static const struct entity* assist_find(const struct attack_pick_input* in,
										const vec3 o, const vec3 d,
										float half_angle_deg) {
	const float cos_limit = cosf(glm_rad(half_angle_deg));
	struct assist_candidate best = {0};
	dict_entity_it_t it;
	for(dict_entity_it(it, *in->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		const struct entity* e = dict_entity_cref(it)->value;
		if(attack_ray_skips(e, in->self) || !attack_assist_eligible(e))
			continue;
		struct AABB box;
		if(e->getBoundingBox(e, &box) == 0)
			continue;
		vec3 p, v;
		nearest_box_point(o, d, ATTACK_ENTITY_REACH, &box, p);
		glm_vec3_sub(p, (float*)o, v);
		float dist = glm_vec3_norm(v);
		if(!(dist > 1e-6F) || dist > ATTACK_ENTITY_REACH)
			continue;
		float cosang = glm_vec3_dot(v, (float*)d) / dist;
		if(cosang < cos_limit)
			continue;
		/* The corrected ray must really hit the unchanged hitbox in reach. */
		vec3 aim = {inset_axis(p[0], box.x1, box.x2),
					inset_axis(p[1], box.y1, box.y2),
					inset_axis(p[2], box.z1, box.z2)};
		vec3 dir;
		glm_vec3_sub(aim, (float*)o, dir);
		glm_vec3_normalize(dir);
		float t;
		if(!entity_aabb_intersect_ray(o, dir, e, &t) || t < 0.0F
		   || t > ATTACK_ENTITY_REACH)
			continue;
		if(!assist_line_clear(in, e, o, aim, dir, t))
			continue;
		float deg = glm_deg(acosf(clampf(cosang, -1.0F, 1.0F)));
		struct assist_candidate cand = {
			.e = e,
			.bucket = (int)floorf(deg / ATTACK_ASSIST_ANGLE_BUCKET_DEG),
			.dist = dist,
		};
		if(candidate_better(&cand, &best))
			best = cand;
	}
	return best.e;
}

void attack_pick(const struct attack_pick_input* in,
				 struct camera_ray_result* res) {
	assert(in && in->entities && in->camera && in->cell && res);
	const struct camera* c = in->camera;
	vec3 origin, dir;
	camera_get_ray(c, origin, dir);
	/* ---- Beta EntityRenderer.getMouseOver [b1.7.3 EntityRenderer.java:
	 * 80-131] ----
	 *  :83-84  the BLOCK ray first, Beta reach 4.0 (ATTACK_PICK_REACH);
	 *  :85-99  entity reach = min(block-hit distance, 3.0) (survival; the
	 *          32.0 branch is PlayerControllerTest, Beta's debug controller,
	 *          not a game mode -- our creative keeps the survival rule);
	 *  :105    every entity except the viewer (renderViewEntity);
	 *  :110    only canBeCollidedWith() ones (attack_pick_collidable);
	 *  :111-112 each box grown by getCollisionBorderSize (0.1, fireball 1.0);
	 *  :114-118 an eye inside a grown box picks it at distance 0;
	 *  :119-125 else the nearest clip within reach;
	 *  :129-131 a picked entity replaces the block result.
	 * C56: the min(block, 3.0) clamp is a distance comparison, as in Beta:
	 * the nearest entity wins only when no block's box is entered at or
	 * before its entry distance (a tie keeps the block). The blocks come from
	 * a double, eye-relative cell walk up to that distance (round 2, Sol
	 * R53: the float 4.0 walk below stays the player's block selection, but
	 * its miss never lets an entity through by itself).
	 * Eye inside a grown box (t == 0): kept as before C56 -- the entity loses
	 * when the eye's own cell holds a block the forward ray hits (the
	 * test_attack_assist reference model pins it; Beta would pick the
	 * entity). */
	res->assist_hit = false;
	res->assist_entity_id = 0;
	res->entity_hit = false;
	res->entity_id = 0;
	camera_ray_walk(c->x, c->y, c->z,
					c->x + sinf(c->rx) * sinf(c->ry) * ATTACK_PICK_REACH,
					c->y + cosf(c->ry) * ATTACK_PICK_REACH,
					c->z + cosf(c->rx) * sinf(c->ry) * ATTACK_PICK_REACH, in->cell,
					in->cell_user, res);
	struct pick_ray_d ray;
	pick_ray_from_camera(c, &ray);
	const struct entity* peer = attack_live_peer(in);
	const struct entity* best = NULL;
	double best_t = 0.0;
	dict_entity_it_t it;
	for(dict_entity_it(it, *in->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		const struct entity* e = dict_entity_cref(it)->value;
		if(!e || e == in->self || e->delay_destroy == 0)
			continue;
		if(e != peer && !attack_pick_collidable(e))
			continue;
		double t;
		if(!attack_pick_ray(e, &ray, ATTACK_ENTITY_REACH, &t))
			continue;
		if(!best || t < best_t) {
			best = e;
			best_t = t;
		}
	}
	if(best) {
		bool entity_wins;
		if(best_t == 0.0) {
			struct camera_ray_result blk = {0};
			camera_ray_walk(origin[0], origin[1], origin[2], origin[0],
							origin[1], origin[2], in->cell, in->cell_user,
							&blk);
			entity_wins = !blk.hit;
		} else {
			entity_wins = !pick_blocked_before(in, &ray, best_t);
		}
		if(entity_wins) {
			res->entity_hit = true;
			res->entity_id = best->id;
			res->hit = false;
			return;
		}
	}
	/* ---- the assist: a complete miss only ---- */
	if(res->hit)
		return;
	float half_angle
		= attack_assist_half_angle_deg(in->assist_level, in->remote_session);
	if(half_angle <= 0.0F)
		return;
	const struct entity* target = assist_find(in, origin, dir, half_angle);
	if(target) {
		res->assist_hit = true;
		res->assist_entity_id = target->id;
	}
}

static bool attack_pick_world_cell(void* user, w_coord_t x, w_coord_t y,
								   w_coord_t z, struct ray* r, enum side* s) {
	return world_block_intersection((struct world*)user, r, x, y, z, s);
}

/* world_block_intersection's own boxes (same block_info, ray boxes =
 * getBoundingBox(..., false, ...)), cell-local, for the C56 distance. */
static bool attack_pick_world_piston(void* ctx, w_coord_t x, w_coord_t y,
									 w_coord_t z,
									 struct piston_moving_state* out) {
	(void)ctx;
	return client_piston_moving_query(x, y, z, out);
}

static size_t attack_pick_world_boxes(void* user, w_coord_t x, w_coord_t y,
									  w_coord_t z, struct AABB* out,
									  size_t cap) {
	struct block_data blk = world_get_block((struct world*)user, x, y, z);
	if(!blocks[blk.type])
		return 0;
	struct block_info info = (struct block_info) {
		.block = &blk,
		.x = x,
		.y = y,
		.z = z,
		.get_piston_moving = attack_pick_world_piston,
	};
	size_t n = blocks[blk.type]->getBoundingBox(&info, false, NULL);
	if(n > 0 && n <= cap)
		blocks[blk.type]->getBoundingBox(&info, false, out);
	return n;
}

void attack_pick_world(dict_entity_t* entities, const struct entity* self,
					   const struct entity* peer,
					   const struct camera* camera, struct world* w,
					   int assist_level, bool remote_session,
					   struct camera_ray_result* res) {
	assert(w && res);
	attack_pick(&(struct attack_pick_input) {
					.entities = entities,
					.self = self,
					.camera = camera,
					.peer = peer,
					.cell = attack_pick_world_cell,
					.cell_user = w,
					.cell_boxes = attack_pick_world_boxes,
					.assist_level = assist_level,
					.remote_session = remote_session,
				},
				res);
}
