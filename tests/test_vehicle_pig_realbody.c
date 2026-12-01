/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* PIG-REALBODY (CONTRACT-v1.3 4.3, b57_pig1 guest_home_stuck): P2's walk home
 * out of the pig pen, with REAL bodies.
 *
 * Real: P2's body is the product's local player (entity_local_player_walk_
 * owned: Beta walk, block collision, its own entity-push loop against the
 * client's mob copies) on the client world's fixture blocks; the pig is a
 * real server pig (its own tick: AI, block collision, entity push against
 * the server's player bodies); the HOST is a second real local-player body
 * (idle input, so the pig copy's push moves it as it would on the console);
 * both server bodies follow their client bodies and each runs the real
 * per-packet push loop (entity_actor_collide_with_nearby, server_local.c:
 * 17124-17135) once a tick, one accepted movement packet a tick each (R165
 * P2). The route is the script's own
 * planner (vehicle_smoke_guest_route), the creep and the stuck exit are the
 * script's own rules (vehicle_smoke_walk_creep, vehicle_smoke_home_leg_creep,
 * vehicle_smoke_stuck_step).
 *
 * NOT real (said so the result is not over-read): the leg loop below is a
 * copy of vs_guest_home / vs_guest_walk_to (static in the script; no harness
 * drives the whole driver to p1), decision for decision
 * (vehicle_smoke_script.c:3347 the sqrtf distance; :3524-3543 the "never
 * left" test, the 250 ms retry stamped now|1, the no-route deadline from
 * entry and the 20 s walk deadline from the successful plan), but stepped
 * once per 50 ms tick instead of per frame; one movement packet per body per
 * tick is assumed; the client's pig copy is set to the server pig's pose every tick (no
 * network lag or interpolation); the fixture cells are laid by hand from
 * server_local.c vsp_sl_plan (18 cells) on a stone floor; a player body does
 * not push another player's CLIENT body in this code (entity_local_player.c:
 * only ENTITY_MONSTER copies), so the host acts through the pig only. */

#include <assert.h>
#include <math.h>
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

#include "support/test_fixture_dir.h"
#include "support/mob_motion_fixture.h"

#include "block/aabb.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "entity/entity.h"
#include "entity/entity_monster.h"
#include "game/game_state.h"
#include "game/vehicle_smoke_script.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "network/vehicle_smoke_probe.h"
#include "platform/input_owner.h"
#include "platform/thread.h"
#include "world.h"

enum { AX = 8, AZ = 16, FY = 100 }; /* anchor; FY = the top solid block (Y) */
#define FEET ((float)FY + 1.0F)
#define EYE 1.62F

static int s_failures;
#define CHECK(cond, ...) do { \
	if(!(cond)) { \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		s_failures++; \
	} else \
		printf("ok   "); \
	printf(__VA_ARGS__); \
	printf("\n"); \
} while(0)

static char s_fixture[128];
static struct server_local s;
static struct server_player s_guest_body;
static volatile int g_drain_run = 1;
static unsigned s_drain_sleep_ms = 1;

static void* drain_entry(void* arg) {
	(void)arg;
	while(g_drain_run) {
		clin_drain_discard();
		thread_msleep(s_drain_sleep_ms);
	}
	clin_drain_discard();
	return NULL;
}

/* one cell on both sides: the server world and the client world */
static void cell(int dx, int y, int dz, uint8_t type, uint8_t meta) {
	assert(server_world_set_block(&s.worlds[0], AX + dx, y, AZ + dz,
								  (struct block_data) {.type = type,
													   .metadata = meta}));
	world_set_block(&gstate.world, AX + dx, y, AZ + dz,
					(struct block_data) {.type = type, .metadata = meta}, false);
}

/* server_local.c vsp_sl_plan, r10 (non-open-end), Y = FY */
static void lay_fixture(void) {
	for(int x = -14; x <= 14; x++)
		for(int z = -14; z <= 14; z++) {
			cell(x, FY - 1, z, BLOCK_STONE, 0);
			cell(x, FY, z, BLOCK_STONE, 0);
		}
	for(int x = -2; x <= -1; x++)
		for(int z = -1; z <= 0; z++)
			cell(x, FY, z, BLOCK_WATER_STILL, 0);
	cell(-2, FY + 1, 1, BLOCK_DOOR_WOOD, 7);
	cell(-2, FY + 2, 1, BLOCK_DOOR_WOOD, 15);
	cell(-1, FY + 1, 1, BLOCK_FENCE, 0);
	cell(-3, FY + 1, 2, BLOCK_FENCE, 0);
	cell(0, FY + 1, 2, BLOCK_FENCE, 0);
	cell(-3, FY + 1, 3, BLOCK_FENCE, 0);
	for(int x = -2; x <= -1; x++) {
		cell(x, FY + 1, 3, BLOCK_DOOR_WOOD, 7);
		cell(x, FY + 2, 3, BLOCK_DOOR_WOOD, 15);
	}
	cell(0, FY + 1, 3, BLOCK_FENCE, 0);
	cell(0, FY + 1, -1, BLOCK_STONE, 0);
	cell(0, FY + 1, 0, BLOCK_RAIL, 0);
	cell(0, FY + 1, 1, BLOCK_RAIL, 0);
}

/* the script's vs_gr_view_cell on the client world */
static uint8_t scene_cell(void* user, int x, int y, int z) {
	(void)user;
	switch(world_get_block(&gstate.world, x, y, z).type) {
		case BLOCK_AIR: return VEHICLE_SMOKE_CELL_OPEN;
		case BLOCK_WATER_STILL:
		case BLOCK_WATER_FLOW:
		case BLOCK_LAVA_STILL:
		case BLOCK_LAVA_FLOW: return VEHICLE_SMOKE_CELL_FLUID;
		case BLOCK_RAIL:
		case BLOCK_POWERED_RAIL:
		case BLOCK_DETECTOR_RAIL: return VEHICLE_SMOKE_CELL_LOW;
		case BLOCK_DOOR_WOOD: return VEHICLE_SMOKE_CELL_DOOR;
		default: return VEHICLE_SMOKE_CELL_SOLID;
	}
}

static struct client_session s_owner, s_host_owner;
static struct entity s_p2;      /* P2's client body */
static struct entity s_host;    /* the host's client body (idle) */
static struct entity s_pig_c;   /* the client's copy of the pig */
static struct entity* s_pig;    /* the server pig */

static void body_box(float out[6], float x, float feet, float z) {
	out[0] = x - 0.3F; out[1] = feet; out[2] = z - 0.3F;
	out[3] = x + 0.3F; out[4] = feet + 1.8F; out[5] = z + 0.3F;
}

static void pig_box(float out[6]) {
	out[0] = s_pig_c.pos[0] - 0.45F; out[1] = s_pig_c.pos[1];
	out[2] = s_pig_c.pos[2] - 0.45F; out[3] = s_pig_c.pos[0] + 0.45F;
	out[4] = s_pig_c.pos[1] + 0.9F; out[5] = s_pig_c.pos[2] + 0.45F;
}

/* the guest's scene as vs_gr_scene builds it for the pig: the pig (soft), the
 * boat (solid) and the cart where a run leaves them, the host body */
static void scene(struct vehicle_smoke_reach_scene* sc, bool host_soft) {
	memset(sc, 0, sizeof(*sc));
	sc->kind = VSP_PIG;
	pig_box(sc->target);
	sc->soft = 1u;
	const float boat[6] = {AX - 2.0F, FEET - 0.115F, AZ - 0.85F,
						   AX - 0.5F, FEET + 0.485F, AZ + 0.65F};
	const float cart[6] = {AX + 0.01F, FEET + 0.15F, AZ + 0.565F,
						   AX + 0.99F, FEET + 0.85F, AZ + 1.545F};
	memcpy(sc->occ[sc->n_occ], boat, sizeof(boat));
	sc->solid |= 2u << sc->n_occ++;
	memcpy(sc->occ[sc->n_occ++], cart, sizeof(cart));
	/* vs_gr_scene_home (this card): the host's body is no obstacle on the
	 * walk home */
	if(host_soft)
		sc->soft |= 2u << sc->n_occ;
	body_box(sc->occ[sc->n_occ++], (float)s.player.x,
			 (float)s.player.y - EYE, (float)s.player.z);
	sc->cell = scene_cell;
}

struct run_cfg {
	float p2[2];     /* P2's start (anchor-relative x, z), on the floor */
	float pig[2];    /* the pig's start */
	float host[2];   /* the host body */
	bool pinned;     /* the pig is held at its start (it presses on a wall) */
	bool old_creep;  /* #38: every leg creeps */
	bool host_soft;  /* this card: the route home may pass the host's body */
	unsigned preroll; /* live pig ticks before P2 starts */
	bool keep_pig;   /* live: the pig stays as its own wandering left it */
	bool verbose;
};

struct run_out {
	int code;        /* 0 home, 1 guest_home_stuck, 2 20 s deadline, 3 no route */
	unsigned ticks, jumps, replans, full_push_ticks;
	float corridor;  /* farthest P2 got from the leg it was walking */
	float lo_y;      /* lowest feet (a fall into the basin would show) */
	float stall_lo, stall_hi; /* x range over the last 3 s of a failed walk */
};

static float seg_dist(float px, float pz, float ax, float az, float bx, float bz) {
	float dx = bx - ax, dz = bz - az, l2 = dx * dx + dz * dz;
	float t = l2 > 1e-9F ? ((px - ax) * dx + (pz - az) * dz) / l2 : 0.0F;
	t = t < 0.0F ? 0.0F : (t > 1.0F ? 1.0F : t);
	const float ex = px - (ax + dx * t), ez = pz - (az + dz * t);
	return sqrtf(ex * ex + ez * ez);
}

static void pig_place(float x, float z) {
	s_pig->pos[0] = AX + x;
	s_pig->pos[1] = FEET;
	s_pig->pos[2] = AZ + z;
	s_pig->vel[0] = s_pig->vel[1] = s_pig->vel[2] = 0.0F;
	test_mob_sync(s_pig);
}

static void pig_copy(void) {
	memcpy(s_pig_c.pos, s_pig->pos, sizeof(s_pig_c.pos));
	memcpy(s_pig_c.pos_old, s_pig->pos, sizeof(s_pig_c.pos_old));
}

static void host_place(float x, float z) {
	s_host.pos[0] = AX + x;
	s_host.pos[1] = FEET + EYE;
	s_host.pos[2] = AZ + z;
	s_host.vel[0] = s_host.vel[2] = 0.0F;
	s_host.vel[1] = -0.0784F;
	s_host.on_ground = true;
	s.player.x = s_host.pos[0];
	s.player.y = s_host.pos[1];
	s.player.z = s_host.pos[2];
	s.player.vel_x = s.player.vel_z = 0.0;
}

/* one accepted movement packet's own push loop for a server body at its
 * box (server_local.c:17124-17135; the player's half goes on the packet's
 * motion, which the client-authoritative position replaces) */
static void packet_push(const struct server_player* body) {
	const double h = (double)(0.6F / 2.0F);
	const double feet = body->y - (double)EYE;
	double mx = 0.0, mz = 0.0;
	entity_actor_collide_with_nearby(&s, &s.worlds[0], body, body->x - h, feet,
		body->z - h, body->x + h, feet + (double)1.8F, body->z + h, &mx, &mz);
}

/* the host's tick: its real client body with no input (the pig copy's push
 * moves it), then its server body there */
static void host_client_tick(void) {
	struct input_player_frame idle = {.connected = true};
	(void)entity_local_player_walk_owned(&s_host, &s_host_owner, &idle);
	s.player.x = s_host.pos[0];
	s.player.y = s_host.pos[1];
	s.player.z = s_host.pos[2];
}

/* a tick with P2 away: host body, host packet, pig */
static void idle_tick(void) {
	host_client_tick();
	server_local_refresh_player_membership(&s);
	packet_push(&s.player);
	(void)s_pig->tick_server(s_pig, &s);
	pig_copy();
}

static void run(const struct run_cfg* c, struct run_out* o) {
	memset(o, 0, sizeof(*o));
	o->lo_y = 999.0F;
	o->stall_lo = 99.0F;
	o->stall_hi = -99.0F;
	const float home[2] = {AX + VSP_HOME1_DX, AZ + VSP_HOME1_DZ};
	/* bodies */
	if(!c->keep_pig) /* live: the host too stays as the wandering left it */
		host_place(c->host[0], c->host[1]);
	s_guest_body.x = AX + c->p2[0];
	s_guest_body.y = FEET + EYE;
	s_guest_body.z = AZ + c->p2[1];
	server_local_refresh_player_membership(&s);
	if(!c->keep_pig) {
		pig_place(c->pig[0], c->pig[1]);
		s_pig->data.monster.path.length = 0;
	}
	for(unsigned i = 0; i < c->preroll; i++)
		idle_tick();
	pig_copy();
	s_p2.pos[0] = AX + c->p2[0];
	s_p2.pos[1] = FEET + EYE;
	s_p2.pos[2] = AZ + c->p2[1];
	s_p2.vel[0] = s_p2.vel[2] = 0.0F;
	s_p2.vel[1] = -0.0784F;
	s_p2.on_ground = true;

	struct vehicle_smoke_reach plan;
	struct vehicle_smoke_reach_scene sc;
	struct vehicle_smoke_stuck stuck;
	unsigned leg = 0;
	bool have = false, sub8 = false;
	float from[2] = {s_p2.pos[0], s_p2.pos[2]};
	uint32_t plan_ms = 0, start_ms = 0, walk_ms = 0;
	/* up to the no-route deadline plus the walk deadline */
	for(unsigned t = 0; t < 820u; t++) {
		const uint32_t now = t * 50u;
		struct input_player_frame f = {.connected = true};
		o->ticks = t;
		float eye[3] = {s_p2.pos[0], s_p2.pos[1], s_p2.pos[2]};
		if(!have) { /* vs_guest_home, g->sub != 9 (script.c:3524-3543) */
			float hx = home[0] - s_p2.pos[0], hz = home[1] - s_p2.pos[2];
			if(hx * hx + hz * hz < 0.25F * 0.25F) {
				o->code = 0; /* never left */
				return;
			}
			bool plan_now = true;
			if(!sub8) {
				sub8 = true;
				start_ms = now;
			} else if(now - plan_ms < 250u)
				plan_now = false;
			if(plan_now) {
				plan_ms = now | 1u;
				scene(&sc, c->host_soft);
				if(vehicle_smoke_guest_route(&sc, eye, home, &plan)
					   != VEHICLE_SMOKE_REACH_OK || !plan.n_route) {
					if(now - start_ms > 20000u) { /* VS_WALK_MS */
						o->code = 3; /* guest_home_no_route */
						return;
					}
				} else {
					have = true;
					leg = 0;
					walk_ms = now;
					from[0] = eye[0];
					from[1] = eye[2];
					vehicle_smoke_stuck_open(&stuck, s_p2.pos, now);
				}
			}
		}
		if(have) { /* vs_guest_walk_to (script.c:3339-3361), then the stuck exit */
			const float* goal = plan.route[leg];
			float dx = goal[0] - s_p2.pos[0], dz = goal[1] - s_p2.pos[2];
			float d = sqrtf(dx * dx + dz * dz);
			s_p2.orient[0] = atan2f(dx, dz);
			if(d < 0.25F) {
				from[0] = goal[0];
				from[1] = goal[1];
				if(++leg >= plan.n_route) {
					o->code = 0;
					return;
				}
			} else if(now - walk_ms > 20000u) { /* VS_WALK_MS from the plan */
				o->code = 2; /* guest_home_walk_timeout */
				return;
			} else {
				float pb[6];
				pig_box(pb);
				const bool creep = c->old_creep
					|| vehicle_smoke_home_leg_creep(leg + 1u >= plan.n_route,
													goal, pb);
				f.down[IB_FORWARD] = !vehicle_smoke_walk_creep(d, creep, now);
				if(!creep && d < 0.6F)
					o->full_push_ticks++;
				switch(vehicle_smoke_stuck_step(&stuck, s_p2.pos, now)) {
					case VEHICLE_SMOKE_STUCK_JUMP:
						f.down[IB_FORWARD] = true;
						f.down[IB_JUMP] = true;
						o->jumps++;
						break;
					case VEHICLE_SMOKE_STUCK_REPLAN: {
						struct vehicle_smoke_reach r;
						o->replans++;
						scene(&sc, c->host_soft);
						if(vehicle_smoke_guest_route(&sc, eye, home, &r)
							   == VEHICLE_SMOKE_REACH_OK && r.n_route) {
							plan = r;
							leg = 0;
							from[0] = eye[0];
							from[1] = eye[2];
						}
						break;
					}
					case VEHICLE_SMOKE_STUCK_FAIL:
						o->code = 1; /* guest_home_stuck */
						return;
					default:
						break;
				}
				float cd = seg_dist(s_p2.pos[0], s_p2.pos[2], from[0], from[1],
									plan.route[leg][0], plan.route[leg][1]);
				if(cd > o->corridor)
					o->corridor = cd;
			}
		}
		/* client: P2's real body, this tick */
		(void)entity_local_player_walk_owned(&s_p2, &s_owner, &f);
		if(s_p2.pos[1] - EYE < o->lo_y)
			o->lo_y = s_p2.pos[1] - EYE;
		if(t >= 60u) { /* the swing of a walk that ends stuck */
			float x = s_p2.pos[0] - AX;
			if(x < o->stall_lo) o->stall_lo = x;
			if(x > o->stall_hi) o->stall_hi = x;
		}
		/* the host's real client body, idle */
		host_client_tick();
		/* server: both bodies where their clients put them, each one's
		 * packet push loop (host first, slot order), then the pig's own
		 * tick; the client copy follows */
		s_guest_body.x = s_p2.pos[0];
		s_guest_body.y = s_p2.pos[1];
		s_guest_body.z = s_p2.pos[2];
		server_local_refresh_player_membership(&s);
		packet_push(&s.player);
		packet_push(&s_guest_body);
		if(c->pinned)
			pig_place(c->pig[0], c->pig[1]);
		else
			(void)s_pig->tick_server(s_pig, &s);
		pig_copy();
		if(c->verbose && t % 2u == 0u)
			printf("  t %3u p2 (%.3f, %.3f) y %.2f fwd %d leg %u/%u goal (%.2f, %.2f) "
				   "pig (%.3f, %.3f)\n", t, s_p2.pos[0] - AX, s_p2.pos[2] - AZ,
				   s_p2.pos[1] - EYE - FEET, (int)f.down[IB_FORWARD], leg,
				   have ? plan.n_route : 0u,
				   have ? plan.route[leg][0] - AX : 0.0F,
				   have ? plan.route[leg][1] - AZ : 0.0F, s_pig->pos[0] - AX,
				   s_pig->pos[2] - AZ);
	}
	o->code = have ? 2 : 3;
}

struct tally {
	unsigned n, home, stuck, late, noroute, escal, slowest;
	float corridor, lo_y;
};

static void tally_add(struct tally* y, const struct run_out* o) {
	y->n++;
	if(o->code == 0) y->home++;
	if(o->code == 1) y->stuck++;
	if(o->code == 2) y->late++;
	if(o->code == 3) y->noroute++;
	if(o->jumps || o->replans) y->escal++;
	if(o->code == 0 && o->ticks > y->slowest) y->slowest = o->ticks;
	if(o->corridor > y->corridor) y->corridor = o->corridor;
	if(o->lo_y < y->lo_y) y->lo_y = o->lo_y;
}

static const struct tally TALLY0 = {.lo_y = 999.0F};

/* PIGWIN / GEOMETRY-REVIEW-B40 5.2: real pig AI, same seed/stream numbering
 * and pen as that measurement. PC geometry proxy only: 20 ticks/s, no rider,
 * no lag. Sample maximum displacement from each window's own opening pose.
 * Keep the 24 s comparison so the former intermittent shortfall is visible. */
static void ride_windows(void) {
	const struct entity pristine = *s_pig;
	float pos[4000][2];
	for(unsigned floor = 0; floor < 2; floor++) {
		/* Stone is already laid. The setter returns false for identical
		 * cells; change only the grass control, preserving the basin. */
		if(floor)
			for(int x = -14; x <= 14; x++)
				for(int z = -14; z <= 14; z++)
					if(!(x >= -2 && x <= -1 && z >= -1 && z <= 0))
						cell(x, FY, z, BLOCK_GRASS, 0);
		printf("PIGWIN %s: starting 200 streams x 4000 ticks\n", floor ? "grass" : "stone");
		unsigned n = 0, short24 = 0, short90 = 0, escaped = 0;
		for(unsigned id = 1; id <= 200; id++) {
			*s_pig = pristine;
			entity_lifetime_rng_seed(&s_pig->gameplay_rng, 12345, 0, id);
			pig_place(-1.1F, 2.5F);
			s_pig->data.monster.path.length = 0;
			host_place(0.5F, 0.5F);
			s_guest_body.x = AX + 1.6; s_guest_body.y = FEET + EYE;
			s_guest_body.z = AZ + 0.5;
			server_local_refresh_player_membership(&s);
			for(unsigned t = 0; t < 4000; t++) {
				(void)s_pig->tick_server(s_pig, &s);
				pos[t][0] = s_pig->pos[0] - AX;
				pos[t][1] = s_pig->pos[2] - AZ;
				if(pos[t][0] < -1.551F || pos[t][0] > -0.449F
				   || pos[t][1] < 2.449F || pos[t][1] > 2.551F)
					escaped++;
			}
			/* 82 overlapping starts per stream, after 7.5 s warm-up. */
			for(unsigned start = 150; start + 1800 < 4000; start += 25) {
				float max24 = 0, max90 = 0;
				for(unsigned dt = 1; dt <= 1800; dt++) {
					float dx = pos[start + dt][0] - pos[start][0];
					float dz = pos[start + dt][1] - pos[start][1];
					float d2 = dx * dx + dz * dz;
					if(dt <= 480 && d2 > max24) max24 = d2;
					if(d2 > max90) max90 = d2;
				}
				n++;
				if(max24 < 0.25F * 0.25F) short24++;
				if(max90 < 0.25F * 0.25F) {
					short90++;
					printf("PIGWIN short90 %s: stream=%u start_tick=%u max_m=%.6f\n",
						   floor ? "grass" : "stone", id, start, (double)sqrtf(max90));
				}
			}
			if(id % 50u == 0)
				printf("PIGWIN %s: completed %u/200 streams\n", floor ? "grass" : "stone", id);
		}
		printf("PIGWIN %s: 24s below 0.25m %u/%u (%.4f%%); "
			   "90s below 0.25m %u/%u (%.4f%%); escapes %u/800000 ticks\n",
			   floor ? "grass" : "stone", short24, n, 100.0 * short24 / n,
			   short90, n, 100.0 * short90 / n, escaped);
		CHECK(escaped == 0, "PIGWIN: real pig stays inside the pen");
		/* The brief asks for the fraction (~0), not a universal guarantee.
		 * Keep every short window visible; do not hide rare quiet AI streams. */
		CHECK(short24 > 0 && short90 < short24,
			  "PIGWIN: report the remaining fraction; 90 seconds reduces shortfalls");
	}
	*s_pig = pristine;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	const bool trace = argc > 1 && !strcmp(argv[1], "trace");
	test_fixture_dir("test_vehicle_pig_realbody_tmp", s_fixture, sizeof s_fixture);
	assert(clin_init());
	blocks_init();
	items_init();
	memset(&gstate, 0, sizeof(gstate));
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	MKDIR(s_fixture);
	MKDIR(test_fixture_join(s_fixture, "/region"));
	remove(test_fixture_join(s_fixture, "/region/r.0.0.mcr"));
	string_t level;
	string_init_set_str(level, s_fixture);
	memset(&s, 0, sizeof(s));
	if(!server_local_te_tables_init(&s))
		abort();
	piston_moving_store_init(&s.piston_moving);
	server_world_create(&s.worlds[0], level, WORLD_DIM_OVERWORLD, 12345, true);
	s.worlds[0].session = &s;
	s.worlds[0].local = &s;
	s.scheduled_tick_budget = 128;
	s.rand_src.seed = 0x51DEB002u;
	s.entity_rng.seed = 0x13579BDFu;
	dict_entity_init(s.entities);
	/* The million-tick sampling mode yields without a 1 ms sleep: on
	 * Windows that sleep serializes the bounded RPC inbox behind host timer
	 * granularity. Discarded RPC bytes never affect this server-only sample. */
	if(argc > 1 && !strcmp(argv[1], "ride-windows"))
		s_drain_sleep_ms = 0;
	struct thread drain;
	assert(thread_create(&drain, drain_entry, NULL, 64));
	struct server_chunk* sc = NULL;
	for(w_coord_t cx = -2; cx <= 2; cx++)
		for(w_coord_t cz = -1; cz <= 3; cz++)
			assert(server_world_load_chunk(&s.worlds[0], cx, cz, &sc) && sc);
	lay_fixture();

	/* the two server player bodies */
	s.player.has_pos = true;
	s.player.finished_loading = true;
	s.player.health = MAX_PLAYER_HEALTH;
	memset(&s_guest_body, 0, sizeof(s_guest_body));
	s_guest_body.has_pos = true;
	s_guest_body.finished_loading = true;
	s_guest_body.health = MAX_PLAYER_HEALTH;
	s.guest_actor = &s_guest_body;
	s.guest_gameplay = true;
	/* the real server pig (the fixture's own spawn point), its client copy */
	vec3 pp = {AX - 1.1F, FEET, AZ + 2.5F};
	s_pig = server_local_spawn_monster(pp, MONSTER_PIG, &s);
	assert(s_pig && s_pig->tick_server);
	memset(&s_pig_c, 0, sizeof(s_pig_c));
	entity_monster(950, &s_pig_c, false, &gstate.world, MONSTER_PIG);
	s_pig_c.delay_destroy = -1;
	*dict_entity_safe_get(gstate.entities, 950) = &s_pig_c;
	/* P2's client body, settled on the floor like the golden tests do */
	memset(&s_p2, 0, sizeof(s_p2));
	entity_local_player(91, &s_p2, &gstate.world);
	s_p2.pos[0] = AX + 1.6F;
	s_p2.pos[1] = FEET + EYE;
	s_p2.pos[2] = AZ + 6.5F;
	s_p2.orient[1] = GLM_PI_2;
	s_p2.on_ground = true;
	s_p2.data.local_player.capture_input = true;
	memset(&s_owner, 0, sizeof(s_owner));
	s_owner.local_player = &s_p2;
	s_owner.oxygen = MAX_OXYGEN;
	memset(&s_host, 0, sizeof(s_host));
	entity_local_player(92, &s_host, &gstate.world);
	s_host.orient[1] = GLM_PI_2;
	s_host.data.local_player.capture_input = true;
	memset(&s_host_owner, 0, sizeof(s_host_owner));
	s_host_owner.local_player = &s_host;
	s_host_owner.oxygen = MAX_OXYGEN;
	host_place(0.5F, 0.5F);
	pig_place(-1.1F, 2.5F);
	pig_copy();
	{
		struct input_player_frame settle = {.connected = true};
		for(int t = 0; t < 4; t++)
			(void)entity_local_player_walk_owned(&s_p2, &s_owner, &settle);
		assert(s_p2.on_ground && fabsf(s_p2.pos[1] - EYE - FEET) < 0.01F);
	}

	if(argc > 1 && !strcmp(argv[1], "ride-windows")) {
		ride_windows();
		return s_failures ? 1 : 0;
	}

	if(argc > 8 && !strcmp(argv[1], "one")) { /* one <hx> <hz> <pigx> <p2x> <mode 0..2> <pinned 0|1> v */
		struct run_cfg c = {.p2 = {(float)atof(argv[5]), 2.55F},
			.pig = {(float)atof(argv[4]), 2.5F},
			.host = {(float)atof(argv[2]), (float)atof(argv[3])},
			.pinned = atoi(argv[7]) != 0, .old_creep = atoi(argv[6]) == 0,
			.host_soft = atoi(argv[6]) == 2, .verbose = true};
		struct run_out r;
		run(&c, &r);
		printf("one: code %d ticks %u jumps %u replans %u corridor %.2f\n", r.code,
			   r.ticks, r.jumps, r.replans, r.corridor);
		return 0;
	}
	(void)trace;
	/* The three robots: 0 = #38 (every leg creeps), 1 = #39 (full push on the
	 * home leg that ends on the pig), 2 = this card (#39 + the host's body is
	 * no obstacle on the route home). */
	static const char* const NAME[3] = {"#38", "#39", "new"};
	struct run_out o;
	/* ---- 1. b57_pig1: P2 on the floor at (-1.70, 2.55) (dismount track
	 * index 2, 400-500 ms), the host on foot at (-1.70, 2.30). The tape has
	 * no pig position: the pig held at every place the pen allows. -------- */
	{
		struct tally y[3] = {TALLY0, TALLY0, TALLY0};
		unsigned old_stuck_east = 0, east = 0;
		float swing_lo = 99.0F, swing_hi = -99.0F;
		for(int q = 0; q <= 22; q++) {
			const float px = -1.549F + (1.098F / 22.0F) * (float)q;
			for(int mode = 0; mode < 3; mode++) {
				struct run_cfg c = {.p2 = {-1.7F, 2.55F}, .pig = {px, 2.55F},
									.host = {-1.7F, 2.3F}, .pinned = true,
									.old_creep = mode == 0,
									.host_soft = mode == 2};
				run(&c, &o);
				tally_add(&y[mode], &o);
				if(o.code)
					printf("b57 held pig x %.2f %s: code %d ticks %u swing "
						   "[%.2f, %.2f]\n", px, NAME[mode], o.code, o.ticks,
						   o.stall_lo, o.stall_hi);
				if(!mode && px > -0.951F) {
					east++;
					if(o.code == 1) {
						old_stuck_east++;
						if(o.stall_lo < swing_lo) swing_lo = o.stall_lo;
						if(o.stall_hi > swing_hi) swing_hi = o.stall_hi;
					}
				}
			}
		}
		for(int m = 0; m < 3; m++)
			printf("b57 %s: home %u/%u stuck %u late %u slowest %u ticks off-leg "
				   "%.2f m\n", NAME[m], y[m].home, y[m].n, y[m].stuck, y[m].late,
				   y[m].slowest, y[m].corridor);
		CHECK(old_stuck_east > 0u,
			  "b57: #38, real bodies, the pig held at the pen's east end: P2 "
			  "ends guest_home_stuck in %u of the %u eastern pig places, "
			  "swinging in x [%.2f, %.2f] (Wii tape: [-1.12, -0.95])",
			  old_stuck_east, east, swing_lo, swing_hi);
		CHECK(y[1].home == y[1].n && y[2].home == y[2].n && y[2].escal == 0u,
			  "b57: #39 gets P2 home in %u of %u pig places and this card in "
			  "%u of %u, no jump or re-plan, slowest %.1f s of 20",
			  y[1].home, y[1].n, y[2].home, y[2].n,
			  (double)y[2].slowest * 0.05);
	}
	/* ---- 2. the pig HELD at a door column (where its own paths press it),
	 * P2 anywhere along the pen, the host on the track cell (boat and cart
	 * runs) or on foot at four places in the pen (pig runs) -------------- */
	{
		static const float hosts[5][2] = {{0.5F, 0.5F}, {-1.7F, 2.3F},
										  {-1.0F, 2.7F}, {-0.5F, 2.3F},
										  {-0.45F, 2.7F}};
		static const float hold[6] = {-1.549F, -1.5F, -1.45F, -0.55F, -0.5F,
									  -0.451F};
		struct tally y[3] = {TALLY0, TALLY0, TALLY0};
		for(int h = 0; h < 5; h++)
			for(int q = 0; q < 6; q++)
				for(int g = 0; g <= 22; g += 2)
					for(int mode = 0; mode < 3; mode++) {
						struct run_cfg c = {
							.p2 = {-1.549F + (1.098F / 22.0F) * (float)g, 2.55F},
							.pig = {hold[q], 2.5F},
							.host = {hosts[h][0], hosts[h][1]}, .pinned = true,
							.old_creep = mode == 0, .host_soft = mode == 2};
						run(&c, &o);
						tally_add(&y[mode], &o);
						if(mode == 2 && o.code)
							printf("held new BAD: host %d pig %.2f p2 %.2f code "
								   "%d ticks %u\n", h, c.pig[0], c.p2[0], o.code,
								   o.ticks);
					}
		for(int m = 0; m < 3; m++)
			printf("held %s: home %u/%u stuck %u late %u no-route %u, %u with a "
				   "jump or re-plan, slowest %u ticks, off-leg %.2f m\n", NAME[m],
				   y[m].home, y[m].n, y[m].stuck, y[m].late, y[m].noroute,
				   y[m].escal, y[m].slowest, y[m].corridor);
		CHECK(y[2].home == y[2].n && y[2].slowest < 400u,
			  "pig held at a door column: this card gets P2 home in %u of %u "
			  "cases (5 host places x 6 pig x x 12 P2 x), slowest %.1f s of "
			  "20, %u with a jump or re-plan (#38: %u stuck; #39: %u stuck)",
			  y[2].home, y[2].n, (double)y[2].slowest * 0.05, y[2].escal,
			  y[0].stuck, y[1].stuck);
		CHECK(y[2].lo_y > FEET - 0.01F,
			  "pig held: P2's feet never go below the floor (no fall into the "
			  "basin); the pig's push takes it up to %.2f m off its planned "
			  "leg (it then leaves by the other door)", (double)y[2].corridor);
	}
	/* ---- 3. the pig LIVE (its own AI and collision, pushed by both server
	 * bodies): sampled every 20 ticks of 600 of its own wandering; each
	 * robot starts from the same saved pig ------------------------------- */
	{
		static const float hosts[3][2] = {{0.5F, 0.5F}, {-1.7F, 2.3F},
										  {-0.5F, 2.3F}};
		struct tally y[3] = {TALLY0, TALLY0, TALLY0};
		unsigned escaped = 0, b57_like = 0;
		float host_drift = 0.0F;
		unsigned host_out = 0, host_n = 0;
		float hb[5] = {9, -9, 9, -9, 999};
		for(int h = 0; h < 3; h++)
			for(int q = 0; q <= 22; q += 11) {
				pig_place(-1.549F + (1.098F / 22.0F) * (float)q, 2.5F);
				s_pig->data.monster.path.length = 0;
				host_place(hosts[h][0], hosts[h][1]);
				for(unsigned pre = 0; pre <= 600u; pre += 20u) {
					/* the pig wanders with the host there and P2 away */
					s_guest_body.x = AX + 1.6;
					s_guest_body.z = AZ + 6.5;
					for(unsigned i = 0; pre && i < 20u; i++)
						idle_tick();
					const struct entity saved = *s_pig;
					const struct entity saved_host = s_host;
					if(h) { /* a host on foot in the pen */
						const float hx = s_host.pos[0] - AX;
						const float hz = s_host.pos[2] - AZ;
						if(hx < hb[0]) hb[0] = hx;
						if(hx > hb[1]) hb[1] = hx;
						if(hz < hb[2]) hb[2] = hz;
						if(hz > hb[3]) hb[3] = hz;
						if(s_host.pos[1] - EYE < hb[4]) hb[4] = s_host.pos[1] - EYE;
						host_n++;
						if(hx < -1.71F || hx > -0.29F || hz < 2.29F || hz > 2.71F)
							host_out++;
					}
					host_drift = fmaxf(host_drift,
						sqrtf((s_host.pos[0] - AX - hosts[h][0])
								  * (s_host.pos[0] - AX - hosts[h][0])
							  + (s_host.pos[2] - AZ - hosts[h][1])
									* (s_host.pos[2] - AZ - hosts[h][1])));
					const float px = s_pig->pos[0] - AX, pz = s_pig->pos[2] - AZ;
					if(px < -1.56F || px > -0.44F || pz < 2.44F || pz > 2.56F)
						escaped++;
					for(int start = 0; start < 2; start++)
						for(int mode = 0; mode < 3; mode++) {
							/* P2 on the pig's spot (its get-off), or pushed
							 * to the west end as on the b57 tape */
							struct run_cfg c = {
								.p2 = {start ? -1.7F : px, 2.55F},
								.pig = {px, pz},
								.host = {hosts[h][0], hosts[h][1]},
								.old_creep = mode == 0, .host_soft = mode == 2,
								.keep_pig = true};
							*s_pig = saved;
							s_host = saved_host;
							s.player.x = s_host.pos[0];
							s.player.z = s_host.pos[2];
							run(&c, &o);
							tally_add(&y[mode], &o);
							if(!mode && o.code == 1 && h == 1 && px > -0.95F)
								b57_like++;
							if(mode == 2 && o.code)
								printf("live new BAD: host %d pig (%.3f, %.3f) "
									   "pre %u p2 %.2f code %d ticks %u\n", h, px,
									   pz, pre, c.p2[0], o.code, o.ticks);
						}
					*s_pig = saved;
					s_host = saved_host;
					s.player.x = s_host.pos[0];
					s.player.z = s_host.pos[2];
				}
			}
		printf("live: the pig moved the idle host up to %.2f m from where it "
			   "stood\n", (double)host_drift);
		for(int m = 0; m < 3; m++)
			printf("live %s: home %u/%u stuck %u late %u no-route %u, %u with a "
				   "jump or re-plan, slowest %u ticks, off-leg %.2f m\n", NAME[m],
				   y[m].home, y[m].n, y[m].stuck, y[m].late, y[m].noroute,
				   y[m].escal, y[m].slowest, y[m].corridor);
		CHECK(escaped == 0u, "live pig: the pig is inside the pen at every start");
		/* reported, not graded: an idle 0.6 m host fits the 0.81 m door
		 * openings the pig does not, and the pig's push can walk it out */
		printf("live: the idle host on foot was outside the pen interior at %u "
			   "of %u starts; its range x %.2f..%.2f z %.2f..%.2f, lowest "
			   "feet %.2f above the floor\n", host_out, host_n, hb[0], hb[1], hb[2],
			   hb[3], hb[4] - FEET);
		CHECK(hb[4] > FEET - 0.01F,
			  "live pig: the pushed host never drops below the floor (not "
			  "into the basin); farthest push %.2f m", (double)host_drift);
		CHECK(b57_like > 0u,
			  "live pig: #38 ends guest_home_stuck in %u cases with the host "
			  "put at (-1.70, 2.30), P2 at the west end and the live pig on "
			  "the east side: the b57 case with nothing held", b57_like);
		CHECK(y[2].home == y[2].n && y[2].slowest < 400u,
			  "live pig: this card gets P2 home in %u of %u cases (3 host "
			  "places x 3 pig starts x 31 wander times x 2 P2 starts), slowest "
			  "%.1f s of 20, %u with a jump or re-plan (#38: %u stuck, %u "
			  "late; #39: %u stuck, %u late)", y[2].home, y[2].n,
			  (double)y[2].slowest * 0.05, y[2].escal, y[0].stuck, y[0].late,
			  y[1].stuck, y[1].late);
	}

	g_drain_run = 0;
	thread_join(&drain);
	printf("%s test_vehicle_pig_realbody (%d failures)\n",
		   s_failures ? "FAIL" : "PASS", s_failures);
	return s_failures ? 1 : 0;
}
