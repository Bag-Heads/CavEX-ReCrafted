/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* host_vehicle_smoke_8m -- the scripted host-vehicle phase driver.
 *
 * CONTRACT: tmp/jobs/vehicle-smoke-1004/CONTRACT-v1.md (FROZEN 2026-10-04),
 * ASTRA-PLAN.md rulings 1-14, ASTRA-CONTRACT-RULING.md. The contract, not this
 * header, is the authority on the phases, events, fields and predicates.
 *
 * WHAT THIS IS. One state-driven, per-frame driver (p0..p5) for ONE vehicle
 * kind per process (--cw-vehicle-kind boat|pig|cart). It drives the REAL host
 * input path (autopilot_script_look + autopilot_script_buttons: button LEVELS
 * read by input_held/input_pressed, consumed by screen_ingame and the death
 * screen exactly as a controller's would be), the real owned GUI frames
 * (local_pause_update for Save and quit, the guest's own pause Leave), real
 * guest frames (screen_ingame_update_owned / entity_local_player_walk_owned)
 * and a small set of DISCLOSED server fixture commands (vehicle_smoke_probe.h:
 * fixture build, one lethal call, one predeclared transfer request, the
 * seeded ACCEPT refusal). It never writes a relation, a death flag, a
 * transaction state, an ACK or a pose.
 *
 * WHAT IT EMITS. Every vehicle_smoke.* line: the script is the main-thread
 * serializer (vehicle_smoke_emit): it pops owner-thread POD records from the
 * probe FIFOs, assigns the contiguous seq, serializes and hands the immutable
 * line to hw_telemetry_emit_observer through the emit hook, retrying the SAME
 * bytes on refusal. It also OBSERVES the records it serializes -- that is how
 * a phase knows the authority applied an action, the checkpoint went durable,
 * the transfer committed -- so a phase can only advance on admitted evidence.
 *
 * INERTNESS. Nothing here runs unless vehicle_smoke_arm() was handed an ARMED
 * hw_run config whose profile is host_vehicle_smoke_8m with a valid kind.
 * Unarmed -- every other profile and normal play -- vehicle_smoke_frame()
 * zeroes its actions and returns, the probe stays disarmed and
 * vehicle_smoke_rig_create_allowed() refuses, so the world-create path in
 * screen_select_world.c cannot be reached. */

#ifndef GAME_VEHICLE_SMOKE_SCRIPT_H
#define GAME_VEHICLE_SMOKE_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../network/vehicle_smoke_probe.h"
#include "../platform/input_owner.h" /* struct input_player_frame */

struct client_session;
struct server_rpc;
struct hw_run_config;

#define VEHICLE_SMOKE_RIG_WORLD VSP_RIG_WORLD
#define VEHICLE_SMOKE_RIG_DISPLAY "Vehicle Rig"

/* CONTRACT-v1 phase ceilings and the global deadline (owner monotonic ms). */
#define VEHICLE_SMOKE_P0_MS 100000u
/* r11: 60 s -> 100 s. Measured on PC (FV10 o04, r10 layout): cart 53.2 and
 * 57.2 s, boat 57.9 s, pig out of time at step 10 with ~14 s of work left
 * (~72 s). No single step is stuck: P1 holds 6 P2 stand walks (pig tape: 11.4,
 * 2.6, 14.7, 2.0, 8.0 s ...), each allowed VS_WALK_MS 20 s on its own. The
 * 480 s total still binds (docs/vehicle_smoke_profile.md). */
#define VEHICLE_SMOKE_P1_MS 100000u
/* Test robot deadlines, selected by run kind. Switch-only pig follows in
 * boat/cart runs retain their original window. */
uint32_t vehicle_smoke_ride_timeout_ms(uint8_t run_kind, uint8_t ride_kind);
uint32_t vehicle_smoke_p1_timeout_ms(uint8_t run_kind);
#define VEHICLE_SMOKE_P2_MS 100000u
#define VEHICLE_SMOKE_P3_MS 60000u
/* O15: the host hop's aim -- the point of a target box (x1,y1,z1,x2,y2,z2)
 * nearest the eye, inset 5 cm into the box. Pure; exported for its test. */
void vehicle_smoke_hull_aim(const float box[6], const float eye[3], float out[3]);
/* r11: the attempt record's `los`: the server's interaction sight line (eye ->
 * entity origin, a pig's eye at 0.9 * 0.85) over the caller's occlusion. */
bool vehicle_smoke_record_los(const float eye[3], const float origin[3],
							  uint8_t kind,
							  bool (*opaque)(int x, int y, int z, void* user),
							  void* user);
/* O25: the boat window's facing -- toward the FARTHER wall of the 2-wide
 * basin (x ax-2..ax), fixed at window start. +pi/2 = +X, -pi/2 = -X. */
float vehicle_smoke_boat_yaw(float boat_x, int32_t anchor_x);
/* VEH-GAPS (1): how long a boat run waits after p1 opens before its first
 * boat mount, so the freshly spawned boat floats at rest. Its spawn bob
 * carries its box bottom above the basin rim top for its first updates
 * (measured on the real server boat, test_vehicle_smoke_script boat-yaw:
 * mounted and steered within 7 updates of rig_ready it rides over the rim,
 * as on four Wii tapes; later it pins on the rim face). 6 s is 120 updates
 * at the 20 a second every Wii tape shows; the test also holds at a third
 * of that. */
#define VEHICLE_SMOKE_BOAT_SETTLE_MS 6000u
/* VEH-GAPS (3): the guest walk's creep: FORWARD released on odd 100 ms slots
 * inside 0.6 m of a leg's end, when the leg creeps at all. */
bool vehicle_smoke_walk_creep(float d, bool creep, uint32_t now_ms);
/* r2: does this leg of P2's walk HOME creep? Always, except a leg that is
 * not the last and ends (x, z) with z inside the pig's box and x within a
 * body half-width of it (NULL: no pig): the b57_pig1 case, a pig standing
 * on the way out of its pen. Such a point is always inside the pen. Stand
 * walks and the p0 walk always creep. */
bool vehicle_smoke_home_leg_creep(bool last_leg, const float end[2],
								  const float* pig_box);
/* VEH-ROBOT-B22 #1: a cart window's throttle -- accelerate until the ride
 * has moved VEHICLE_SMOKE_CART_BRAKE_AT_M, then brake with exactly as many
 * steps as were authored forward, in EITHER rail direction (the client counts
 * steps by their sign along the rail heading). Pure; exported for its test. */
#define VEHICLE_SMOKE_CART_BRAKE_AT_M 0.3F
struct vehicle_smoke_cart_reg {
	uint32_t pos0, neg0; /* client step counters at window open */
	uint32_t budget;     /* brake steps owed (= forward steps authored) */
	bool braking;
	bool fwd_negative; /* the forward steps were counted negative (-Z/-X) */
};
void vehicle_smoke_cart_reg_open(struct vehicle_smoke_cart_reg* r,
								 uint32_t positive_steps,
								 uint32_t negative_steps);
/* +1 hold FORWARD, -1 hold BACKWARD, 0 neither */
int vehicle_smoke_cart_reg_step(struct vehicle_smoke_cart_reg* r,
								uint32_t positive_steps, uint32_t negative_steps,
								float ride_disp_max);
/* VEH-ROBOT-B22 #2: the guest walker's bounded stuck exit. No horizontal
 * progress of VEHICLE_SMOKE_STUCK_PROGRESS_M for VEHICLE_SMOKE_STUCK_MS:
 * first JUMP (held VEHICLE_SMOKE_STUCK_JUMP_MS), next time REPLAN, then FAIL.
 * Each escalation happens at most once per walk. Pure; exported for its test. */
#define VEHICLE_SMOKE_STUCK_MS 3000u
#define VEHICLE_SMOKE_STUCK_JUMP_MS 1000u
#define VEHICLE_SMOKE_STUCK_PROGRESS_M 0.25F
enum vehicle_smoke_stuck_act {
	VEHICLE_SMOKE_STUCK_WALK,
	VEHICLE_SMOKE_STUCK_JUMP,
	VEHICLE_SMOKE_STUCK_REPLAN,
	VEHICLE_SMOKE_STUCK_FAIL,
};
struct vehicle_smoke_stuck {
	float mark[2]; /* x/z of the last progress */
	uint32_t mark_ms, jump_ms;
	uint8_t step; /* escalations spent: 0..3 */
	bool jumping;
};
void vehicle_smoke_stuck_open(struct vehicle_smoke_stuck* s, const float pos[3],
							  uint32_t now_ms);
enum vehicle_smoke_stuck_act vehicle_smoke_stuck_step(
	struct vehicle_smoke_stuck* s, const float pos[3], uint32_t now_ms);
/* VEH-ROBOT-B22 #3: "vehicle_diag" evidence rows -- ungraded, never a
 * vehicle_smoke record (no seq/schema/op_id/origin keys), emitted only by
 * this driver (host_vehicle_smoke_8m) through its retrying observer path.
 * The formatters are pure; each returns the line length, or 0 when the line
 * would not fit in cap (incl. NUL). Non-finite floats are written as null. */
struct vehicle_smoke_diag_pick { /* the guest's camera pick */
	bool entity_hit;
	uint32_t entity_id;
	const char* what; /* boat/pig/cart (a fixture target), host, other, none */
	bool have_box;    /* the picked entity's client box in the guest view */
	float box[6];
	bool block_hit;
	int32_t cell[3];
};
struct vehicle_smoke_diag_probe { /* one row at a guest probe stage timeout */
	const char* what; /* NULL = "probe_timeout"; VEH-ROBOT-2: "guest_press" */
	const char *kind, *probe_kind; /* run kind, probed vehicle kind */
	uint32_t ms, op, dis_op, target;
	unsigned stage;
	int reach_code; /* enum vehicle_smoke_reach_code of the stage's aim */
	float eye[3];
	bool have_box; /* the target's client box (view 1) and its hull aim */
	float box[6], aim[3], d_aim;
	bool have_target; /* the target's client position (view 1) */
	float target_pos[3], d_target;
	bool host_present;
	float host_pos[3], host_eye[3];
	uint32_t host_id;
	struct vehicle_smoke_diag_pick pick;
	bool paced, line_pending;
	uint32_t pending_records, skipped;
	/* VEH-ROBOT-2 guest_press rows: the press count, and what main's guest
	 * action pass answered on the press frame (-1 = not reported) */
	unsigned presses;
	int accepted, admitted;
	/* r2 (Sol R120 P2): guest_press rows only -- the look the script
	 * submitted and the camera ray the action pass picked with */
	float look[2], ray[2];
};
size_t vehicle_smoke_diag_probe_line(const struct vehicle_smoke_diag_probe* d,
									 char* out, size_t cap);
#define VEHICLE_SMOKE_DTRACK_MS 2000u
#define VEHICLE_SMOKE_DTRACK_STEP_MS 100u
#define VEHICLE_SMOKE_DTRACK_N (VEHICLE_SMOKE_DTRACK_MS / VEHICLE_SMOKE_DTRACK_STEP_MS + 1u)
/* r2: the bound on press -> confirmed release; past it the row goes out with
 * no samples and release_dt_ms -1 (the stage timeout is the same 12 s) */
#define VEHICLE_SMOKE_DTRACK_WAIT_MS 12000u
struct vehicle_smoke_diag_track { /* the guest's first 2 s after a get-off */
	const char *kind, *probe_kind;
	uint32_t index, op, dis_op, boat_id, skipped;
	uint32_t press_ms; /* the get-off press */
	uint32_t t0_ms;    /* r2: the CONFIRMED release (the authority's applied
						* guest_dismount result): samples are relative to it */
	bool released;
	int32_t release_dt_ms; /* release - press, -1 = never confirmed */
	int32_t walk_dt_ms; /* the home walk's start after t0, -1 = none seen */
	unsigned n;
	struct {
		uint32_t dt_ms;
		float pos[3], eye_y;
		bool ground, boat; /* boat: the boat's client box exists */
		float boat_y[2];   /* its minY/maxY */
	} s[VEHICLE_SMOKE_DTRACK_N];
};
size_t vehicle_smoke_diag_track_line(const struct vehicle_smoke_diag_track* d,
									 char* out, size_t cap);
/* r2: the track's clock (pure). press opens it, release anchors the 2 s
 * window; due = a sample is owed now; done = the row is complete (full, 2.5 s
 * after the release, or VEHICLE_SMOKE_DTRACK_WAIT_MS after the press with no
 * release). */
void vehicle_smoke_dtrack_press(struct vehicle_smoke_diag_track* t, uint32_t now_ms);
void vehicle_smoke_dtrack_release(struct vehicle_smoke_diag_track* t, uint32_t now_ms);
bool vehicle_smoke_dtrack_due(const struct vehicle_smoke_diag_track* t, uint32_t now_ms);
bool vehicle_smoke_dtrack_done(const struct vehicle_smoke_diag_track* t, uint32_t now_ms);

/* VEH-ROBOT-B22 r2 (Sol R109 P1): P2's body right after its own get-off is
 * GRADED, independent of any later recovery (the stuck exit can jump P2 out
 * of the basin and walk it home). From the confirmed release, while P2 is
 * client-detached and before any walk input, for at most
 * VEHICLE_SMOKE_DISMOUNT_GRADE_MS: a body inside a BOAT's box (the only
 * vehicle a Beta walker collides with and stands on; Beta places the rider at
 * the box top, Entity.mountEntity) deeper than VEHICLE_SMOKE_DISMOUNT_TOL_M
 * latches "guest_dismount_in_hull"; feet below the fixture floor top (the
 * basin) latch "guest_dismount_below_floor". The first fault stays. Pure. */
#define VEHICLE_SMOKE_DISMOUNT_GRADE_MS 2000u
#define VEHICLE_SMOKE_DISMOUNT_TOL_M 0.1F
struct vehicle_smoke_dismount_grade {
	bool open, walked;
	uint32_t t0_ms;
	const char* fault; /* latched; NULL = clean */
	float body[6], vehicle[6]; /* the boxes at the latch */
};
void vehicle_smoke_dismount_grade_open(struct vehicle_smoke_dismount_grade* g,
									   uint32_t now_ms);
const char* vehicle_smoke_dismount_grade_step(
	struct vehicle_smoke_dismount_grade* g, uint32_t now_ms, bool detached,
	bool walk_input, uint8_t kind, const float body[6], bool have_vehicle,
	const float vehicle[6], float floor_top);

/* r2 (Sol R109 P2): vehicle_diag rows never hold completion beyond
 * VEHICLE_SMOKE_DIAG_DRAIN_MS after the run ends (C79 budget); the rest are
 * dropped, counted, and named on stderr. */
#define VEHICLE_SMOKE_DIAG_DRAIN_MS 1000u
uint32_t vehicle_smoke_diag_dropped(void);
/* Queue one vehicle_diag line (the driver's own rows; exported for tests).
 * False when the outbox is full (counted as skipped) or the line is not one
 * vehicle_diag object that fits. */
bool vehicle_smoke_diag_offer(const char* line);

/* VEH-ROBOT-2 (1): the host steps off a vehicle it has just left when its
 * body is within 0.2 m of the vehicle's box in x/z (Beta's get-off leaves it
 * ON the vehicle; a P2 that then rides it has the host's box in every pick
 * line: b49_boat1 st6 pick what=host, FV10 for the cart). true = still on it:
 * walk FORWARD at *yaw. Cart: along the track toward its farther end (r10).
 * Boat: north (-Z) onto the basin's north rim (the basin's south rim carries
 * the pen wall; the boat box is 0.15 m from the north rim). Pure. */
bool vehicle_smoke_host_step_off(uint8_t kind, float hx, float hz,
								 const float box[6], int32_t anchor_z, float* yaw);
#define VEHICLE_SMOKE_HOST_OFF_MS 3000u

/* VEH-ROBOT-2 (2): the gate right before a guest probe's bracket opens. The
 * aim is re-checked from where P2 stands NOW (a wandering pig left reach
 * between the stand and the bracket: b48_cart1 FAR 3.77 m, a fence in the
 * line). Not OK: walk to a new stand (outside the bracket), at most
 * VEHICLE_SMOKE_REAPPROACH_MAX times, then FAIL by name. Pure. */
#define VEHICLE_SMOKE_REAPPROACH_MAX 3u
enum vehicle_smoke_gate {
	VEHICLE_SMOKE_GATE_OPEN,
	VEHICLE_SMOKE_GATE_REAPPROACH,
	VEHICLE_SMOKE_GATE_FAIL,
};
enum vehicle_smoke_gate vehicle_smoke_probe_open_gate(int reach_code,
													  unsigned reapproaches);

/* VEH-ROBOT-2 (3, PIG-ST4-DIAG): P2's ONE press frame is verified from the
 * pick that frame used (the script reads it on the next frame) and from
 * main's guest action pass: on target + accepted = wait for the answer; a
 * pick on nothing / a block = nothing was sent: re-aim and press again (same
 * op), at most VEHICLE_SMOKE_PRESS_MAX presses; a pick on another entity or a
 * press the action pass dropped while on target = a NAMED fail. Pure. */
#define VEHICLE_SMOKE_PRESS_MAX 4u
enum vehicle_smoke_press_verdict {
	VEHICLE_SMOKE_PRESS_ON_TARGET,
	VEHICLE_SMOKE_PRESS_AGAIN,
	VEHICLE_SMOKE_PRESS_OTHER_ENTITY, /* "guest_press_pick_other" */
	VEHICLE_SMOKE_PRESS_DROPPED,      /* "guest_press_dropped" */
	VEHICLE_SMOKE_PRESS_EXHAUSTED,    /* "guest_press_missed" */
	VEHICLE_SMOKE_PRESS_UNREPORTED,   /* "guest_press_unreported" */
};
/* r2 (Sol R120 P1): the action pass's answer is judged FIRST: rejected
 * (accepted 0) = DROPPED and missing (-1) = UNREPORTED, both before any aim
 * retry; only an accepted frame is judged by its pick. */
enum vehicle_smoke_press_verdict vehicle_smoke_press_check(
	bool entity_hit, uint32_t entity_id, uint32_t target, int accepted,
	unsigned presses);
/* r2 (Sol R120 P2): what ONE press submitted and what its action pass saw,
 * snapshotted at the action pass (never re-read on a later frame). */
struct vehicle_smoke_press_snap {
	bool valid; /* main reported this press frame's action pass */
	bool accepted, admitted;
	float aim[3];  /* the aim point the script's look was built from */
	float look[2]; /* the submitted yaw/pitch */
	float eye[3], ray[2]; /* the camera position and yaw/pitch of the pick */
	bool have_box;
	float box[6]; /* the target's client box at the action pass */
	struct vehicle_smoke_diag_pick pick; /* camera_hit at the action pass */
	bool host_present;
	uint32_t host_id;
	float host_pos[3], host_eye[3]; /* the host at the action pass */
};
/* Fill a guest_press row's press fields from the snapshot only. Pure. */
void vehicle_smoke_diag_press_fill(struct vehicle_smoke_diag_probe* d,
								   const struct vehicle_smoke_press_snap* s);
/* main.c, right after the guest action pass of a frame the driver supplied
 * P2's frame for: whether screen_ingame_guest_action_frame took it; on the
 * press frame the driver snapshots `guest`'s camera, pick and target box. */
#if CW_TEST_PROFILES
void vehicle_smoke_note_guest_action(const struct client_session* guest,
									 const struct client_session* host,
									 bool accepted, bool admitted);
#else
/* CW_TEST_PROFILES=0: the real one is a no-op unless the vehicle driver is
 * armed, which this build cannot be (split_offer_piston_2m also sets
 * guest_frame_valid and reaches main's call site). */
static inline void vehicle_smoke_note_guest_action(
	const struct client_session* guest, const struct client_session* host,
	bool accepted, bool admitted) {
	(void)guest; (void)host; (void)accepted; (void)admitted;
}
#endif
/* C52: where the GUEST stands and aims for a P2-style guest probe. The real
 * pick (attack_pick, Beta getMouseOver) reaches entities only to 3.0 m and
 * the nearest grown box wins, so a player 2 must stand near the vehicle and
 * point at a part of its hull no other box (the rider, the host body, another
 * vehicle) or block covers. These pure helpers model exactly that, with the
 * robot's own margins (its reach VEHICLE_SMOKE_GUEST_REACH < 3.0, occluders
 * and blocks grown a little more), and never change the pick itself. */
enum vehicle_smoke_cell {
	VEHICLE_SMOKE_CELL_OPEN,  /* air: passable, no ray box */
	VEHICLE_SMOKE_CELL_FLUID, /* water/lava: no ray box, never a floor */
	VEHICLE_SMOKE_CELL_LOW,   /* rails: ray box <= 0.625 high, passable */
	VEHICLE_SMOKE_CELL_SOLID, /* anything else (fences: full ray cube) */
	VEHICLE_SMOKE_CELL_DOOR,  /* an open fixture door: walked through only on
							   * a route home, and only beside its panel,
							   * the 0.1875 m slab on the cell's west edge
							   * (which is also its ray box) */
};
#define VEHICLE_SMOKE_REACH_OCC 4
#define VEHICLE_SMOKE_GUEST_REACH 2.5F
#define VEHICLE_SMOKE_ROUTE_MAX 16
struct vehicle_smoke_reach_scene {
	uint8_t kind;    /* enum vsp_kind of the target (diagnostics) */
	float target[6]; /* the target's client box x1,y1,z1,x2,y2,z2 */
	float occ[VEHICLE_SMOKE_REACH_OCC][6]; /* every other pickable box */
	unsigned n_occ;
	/* r6: the boxes a walking body collides with and can stand on (bit 0 the
	 * target, bit 1+k occ[k]). In Beta 1.7.3 only EntityBoat returns one
	 * [EntityBoat.java getBoundingBox; World.java getCollidingBoundingBoxes]. */
	unsigned solid;
	/* r10: the boxes a walking body may push through on its way (same bits):
	 * a pig. Beta gives a mob no collision box for a walker [EntityLiving:
	 * no getCollisionBox override]; in the 2x1 pen there is no way round it.
	 * A stand still keeps its berth from every box. */
	unsigned soft;
	/* r7: the SERVER's own gate for every entity use, Beta canEntityBeSeen
	 * [EntityLiving.java:73-75; NetServerHandler.java func_6006_a]: the
	 * straight line from the player's eye to the target's origin (its eye
	 * for a living target) with no occluding block strictly between. When
	 * `sight` is set, an aim is OK only from an eye with that line clear. */
	bool sight;
	float sight_to[3];
	/* does block (x,y,z) occlude that line; NULL = the SOLID cells do */
	bool (*opaque)(void* user, int x, int y, int z);
	/* r10: the entry limit of an OK aim (0 = VEHICLE_SMOKE_GUEST_REACH) and
	 * the hull sample points per axis (0 = 3, at most 9) */
	float reach;
	unsigned grid;
	/* VEH-ROBOT-2 (PIG-ST4-DIAG): among the clear in-reach hull points,
	 * take the one nearest the box CENTRE instead of the nearest entry (a
	 * corner 5 cm inside a moving pig left the crosshair; b49_pig1).
	 * false = the old choice (stand planning, the host). */
	bool prefer_centre;
	/* enum vehicle_smoke_cell of block (x,y,z); NULL = all open air */
	uint8_t (*cell)(void* user, int x, int y, int z);
	void* user;
};
enum vehicle_smoke_reach_code {
	VEHICLE_SMOKE_REACH_OK,
	VEHICLE_SMOKE_REACH_FAR,    /* every clear line enters beyond reach */
	VEHICLE_SMOKE_REACH_ENTITY, /* the in-reach lines meet another box first */
	VEHICLE_SMOKE_REACH_BLOCK,  /* the in-reach lines meet a block first */
	VEHICLE_SMOKE_REACH_NO_STAND, /* no walkable, clear stand in reach */
	VEHICLE_SMOKE_REACH_SIGHT,  /* r7: a block hides the target's origin from
								 * the eye (the server would refuse the use) */
};
struct vehicle_smoke_reach {
	enum vehicle_smoke_reach_code code;
	float aim[3];   /* OK: the point to look at */
	float entry;    /* OK: the aim ray's entry into the 0.1-grown target box;
					 * FAR: the nearest entry seen */
	unsigned occ;   /* ENTITY: index into scene->occ of the first blocker */
	float stand[2]; /* vehicle_smoke_guest_stand: the x/z to stand at */
	/* the walk there: straight legs, the last one ends at `stand`; none
	 * when the current spot is the stand */
	unsigned n_route;
	float route[VEHICLE_SMOKE_ROUTE_MAX][2];
};
/* The aim from `eye`: OK with the in-reach, unoccluded hull point whose ray
 * enters the target nearest (ties: the lower point), else why not. */
enum vehicle_smoke_reach_code vehicle_smoke_guest_aim(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	struct vehicle_smoke_reach* out);
/* r10: where the HOST hop aims. The real pick takes the nearest grown box on
 * the ray and excludes only the viewer [b1.7.3 EntityRenderer.java
 * getMouseOver: getEntitiesWithinAABBExcludingEntity(renderViewEntity)], so
 * the vehicle being ridden, the other vehicles and the other player are all
 * in the way like anything else. Put them in scene->occ: the aim is the hull
 * point whose line reaches the target first (vehicle_smoke_guest_aim); only
 * when no such line exists, the old nearest hull point (false). */
bool vehicle_smoke_host_aim(const struct vehicle_smoke_reach_scene* sc,
							const float eye[3], float out[3]);
#define VEHICLE_SMOKE_HOST_REACH 2.8F /* 0.2 m under ATTACK_ENTITY_REACH */
/* VEH-GAPS (2): P2's stand for every pig probe, relative to the fixture
 * anchor (x, z): on the open ground south of the pen's south wall, x .1 so
 * the walk grid centred on it has a column through each door opening (as
 * VSP_HOME1_DX). From any stop within 0.3 m of it (the walk stops within
 * 0.25 m) the 5-line aim reaches the pig inside
 * VEHICLE_SMOKE_GUEST_REACH wherever the pen lets it stand (centre x
 * ax-1.55..ax-0.45, z az+2.45..az+2.55), ridden by the host or not, and the
 * real pick names it (tests/test_vehicle_guest_reach.c, VEH-GAPS). */
#define VEHICLE_SMOKE_PIG_STAND_DX (-0.9F)
#define VEHICLE_SMOKE_PIG_STAND_DZ 4.9F
#define VEHICLE_SMOKE_PIG_GRID 5u
#define VEHICLE_SMOKE_HOST_GRID 9u    /* hull sample points per axis */
/* The stand: the current spot when its aim is OK, else the floor spot (0.5 m
 * grid around the target) with the shortest walk whose aim is OK, and the
 * walk as straight legs (solid floor under the body centre, open or rail body
 * cells, clear of every box). The eye height is kept. On failure `out` names
 * the nearest walkable spot's reason, else the current spot's with NO_STAND
 * when no spot in reach can be walked to. */
enum vehicle_smoke_reach_code vehicle_smoke_guest_stand(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	struct vehicle_smoke_reach* out);
/* The walk from `eye` to `goal` (x, z) under the same rules: OK + route,
 * else NO_STAND. */
enum vehicle_smoke_reach_code vehicle_smoke_guest_route(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	const float goal[2], struct vehicle_smoke_reach* out);
#define VEHICLE_SMOKE_P4_MS 130000u
#define VEHICLE_SMOKE_P5_MS 20000u
#define VEHICLE_SMOKE_TOTAL_MS 480000u

/* RIDE window floors (CONTRACT-v1 RIDE predicate). */
#define VEHICLE_SMOKE_RIDE_UPDATES 100u
#define VEHICLE_SMOKE_RIDE_DISPLACEMENT 0.25F
/* P2 negative probes observe >= 10 active updates after delivery. */
#define VEHICLE_SMOKE_PROBE_UPDATES 10u
/* PROGRESS: the global pause is held >= 2000 ms. */
#define VEHICLE_SMOKE_PAUSE_MS 2000u

struct vehicle_smoke_hooks {
	/* hw_telemetry_emit_observer(line). May refuse; the SAME bytes are
	 * retried next frame. */
	bool (*emit)(void* user, const char* line);
	/* hw_telemetry_emit_profile_done(status) through main's completion
	 * tail. Called exactly once per run, after run_ok/fail drained. */
	void (*profile_done)(void* user, const char* status);
	/* screen_sworld_create_vehicle_rig(VEHICLE_SMOKE_RIG_DISPLAY, dir, ...) */
	bool (*create_world)(void* user, const char* directory);
	/* ephemeral config "autoload" = directory, then screen_set(select_world) */
	bool (*arm_autoload)(void* user, const char* directory);
	/* NULL while the named-autoload latch is unconsumed, else its value. */
	const char* (*autoload_conflict)(void* user);
	/* svin_rpc_send_from({0,0}, call): the host's own mailbox. */
	bool (*rpc_host)(void* user, struct server_rpc* call);
	/* svin_rpc_send_from({1, guest generation}, call). */
	bool (*rpc_guest)(void* user, struct server_rpc* call);
	/* O22 (nullable): true once the telemetry stream can never accept
	 * another line this session (hw_telemetry_quiesced -- the collector is
	 * gone). The driver observes evidence only as it is emitted, so on a dead
	 * stream it would otherwise wait out an unrelated stage timeout (HW3:
	 * fail:saddle_timeout_st3) instead of naming the cause. */
	bool (*telemetry_lost)(void* user);
	void* user;
};

/* Everything the driver observes about the client, sampled by main. */
struct vehicle_smoke_ctx {
	struct client_session* host;  /* gstate.players[0] */
	struct client_session* guest; /* gstate.players[1] */
	bool world_loaded, world_switch_pending;
	bool at_title, host_death_screen, host_loading_screen;
	unsigned view_count;
	uint32_t epoch;  /* clin_input_epoch() */
	uint32_t now_ms; /* any monotonic ms; the driver rebases it */
	/* Main's count of WORLD_RESET(local_entity 0) consumed by clin_update. */
	uint32_t world_reset_count;
	/* LOS sampling: the block at a view's terrain (false = not resident). */
	bool (*block_at)(unsigned view, int x, int y, int z, uint8_t* type);
};

/* What main must apply this frame. Zeroed when unarmed. */
struct vehicle_smoke_actions {
	/* host: autopilot_script_look + autopilot_script_buttons */
	bool host_look;
	float host_yaw, host_pitch;
	bool host_buttons_armed;
	bool host_buttons[IB_COUNT];
	/* O17 (R07 F3): the host's POINTER is owned by the script this frame:
	 * reported unavailable (a Wiimote pointing off-screen), so the real
	 * death-screen consumer acts on its SELECTED button instead of whatever
	 * the live desktop cursor happens to hover. */
	bool host_pointer_owned;
	/* the host's OWNED GUI frame (pause menu) */
	bool host_frame_valid;
	struct input_player_frame host_frame;
	/* the guest's owned frame: walking, ACTION2, its own pause */
	bool guest_frame_valid;
	struct input_player_frame guest_frame;
	bool guest_look;
	float guest_yaw, guest_pitch;
	bool drive_guest_body; /* run the guest body's physics/actions */
	bool suppress_autojoin;
};

struct vehicle_smoke_config {
	enum vsp_kind kind;
	bool transfer_fixture_request;
	const char* build_id;
	size_t run_id_len; /* hw_telemetry appends ,"run_id":"..." */
	bool seed_set;
	int64_t seed;
};

/* Arm from an ARMED hw_run config (host_vehicle_smoke_8m + kind). Also arms
 * the probe. Refuses any other profile. */
#if CW_TEST_PROFILES
void vehicle_smoke_arm(const struct hw_run_config* cfg,
					   const struct vehicle_smoke_hooks* hooks,
					   const char* build_id, size_t run_id_len);
bool vehicle_smoke_armed(void);
#else
/* CW_TEST_PROFILES=0 (game/test_profiles.h): vehicle_smoke_script.c is not
 * in this build and host_vehicle_smoke_8m is refused at --cw-profile, so the
 * driver can never arm: arming is a no-op and every armed() site folds away. */
static inline void vehicle_smoke_arm(const struct hw_run_config* cfg,
									 const struct vehicle_smoke_hooks* hooks,
									 const char* build_id, size_t run_id_len) {
	(void)cfg; (void)hooks; (void)build_id; (void)run_id_len;
}
static inline bool vehicle_smoke_armed(void) {
	return false;
}
#endif
/* Test entry: arm from an explicit config (no hw_run). */
void vehicle_smoke_arm_config(const struct vehicle_smoke_config* cfg,
							  const struct vehicle_smoke_hooks* hooks);
void vehicle_smoke_frame(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out);
/* Serialize and emit queued records; returns lines emitted this call. Also
 * called by vehicle_smoke_frame; exposed for tests. */
unsigned vehicle_smoke_emit(unsigned max_lines);
/* Fail the run now with a contract fail code (ASCII [A-Za-z0-9_.:-]). */
void vehicle_smoke_fail(const char* code);

/* The gate screen_sworld_create_vehicle_rig() consults: true only while the
 * driver is armed AND `directory` is the fixed rig world. */
bool vehicle_smoke_rig_create_allowed(const char* directory);
/* screen_select_world.c: the authorization the armed driver grants (and its
 * reset revokes), and the create itself (refuses an existing directory and
 * any directory but VEHICLE_SMOKE_RIG_WORLD). */
void screen_sworld_vehicle_rig_authorize(bool on);
/* O19: the rig slot before a create. `rig_path` is the full saves path of
 * VEHICLE_SMOKE_RIG_WORLD. FREE: nothing there. ARCHIVED: an earlier run's
 * consumed rig DIRECTORY was moved aside (never deleted) to
 * "<rig_path>_consumed_NNN"; its path is copied to `archived`. REFUSED:
 * something that is not a directory holds the name, or no archive slot is
 * free, or the move failed -- the create must not proceed. */
enum vehicle_rig_slot {
	VEHICLE_RIG_SLOT_FREE,
	VEHICLE_RIG_SLOT_ARCHIVED,
	VEHICLE_RIG_SLOT_REFUSED,
};
#define VEHICLE_RIG_ARCHIVE_MAX 1000u
enum vehicle_rig_slot vehicle_smoke_rig_prepare_slot(const char* rig_path,
	char* archived, size_t archived_cap);
bool screen_sworld_create_vehicle_rig(const char* display_name,
									  const char* directory, bool seed_set,
									  int64_t seed);

/* Observation for tests and main. */
enum vsp_phase vehicle_smoke_phase_now(void);
unsigned vehicle_smoke_step_now(void);
uint32_t vehicle_smoke_seq_now(void);
const char* vehicle_smoke_fail_code(void);
bool vehicle_smoke_finished(void);
/* Full teardown (tests between cases). */
void vehicle_smoke_reset(void);

#endif
