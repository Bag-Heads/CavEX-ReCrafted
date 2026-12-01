/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.

	Regression test for the mp_lan_walk_10m spawn-pocket "walker immobility"
	root cause (task_c75a3ed4, PC diagnosis 2026-08-31): a scripted autopilot
	walk can die exactly like a human player (fall/drown/mob damage), and
	Beta's GuiGameOver (screen_death.c) clears local_player.capture_input --
	so once dead, autopilot_force_button's forced FORWARD/JUMP can never
	reach entity_local_player_tick's movement code again. The two real-Wii
	mp_lan_walk_10m runs that motivated this test both pinned ~4 blocks from
	the mc173 spawn for 9+ minutes because of exactly this: a fall shortly
	after MP connect killed the player and nothing ever pressed Respawn.

	This test proves the fix's pure state-machine piece (autopilot.c's
	death_screen_ticks tracking + the release-then-hold IB_GUI_CLICK forcing)
	in isolation, with a minimal zeroed gstate (test_options_env.c's
	test_pause_edges precedent) -- no gfx/world/network bootstrap needed
	since autopilot_tick/autopilot_force_button touch only gstate.autopilot,
	gstate.players[0].current_screen, and (dead code with unstick disarmed)
	gstate.players[0].local_player.
*/

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "game/autopilot.h"
#include "game/hw_run.h"
#include <math.h>
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "block/blocks.h"
#include "support/anchor_seed42_pocket.h"
#include "support/anchor_route_ledges.h"
#include "support/b23_wade_water.h"
#include "support/bf_drown_sea.h"
#include "support/test_fixture_dir.h"
#include "game/soak_world_identity.h"
#include "platform/beta_import_internal.h"
#include "entity/combat.h"
#include "game/soak_waypoint.h"
#include "network/server_interface.h"
#include "network/server_local_state.h"
#include <limits.h>
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#define SOAK_IDENTITY_MKDIR(p) _mkdir(p)
#else
#define SOAK_IDENTITY_MKDIR(p) mkdir(p, 0777)
#endif

static void reset_gstate(void) {
	memset(&gstate, 0, sizeof(gstate));
}

/* death_screen_ticks climbs by exactly 1 every autopilot_tick() call while
 * screen_death is current, and snaps back to 0 the instant it is not --
 * including the very first tick after the death screen closes (no lingering
 * "still counting down" state that could re-arm a stale hold). */
static void test_death_screen_ticks_tracks_screen(void) {
	reset_gstate();
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0; /* walk */

	gstate.players[0].current_screen = &screen_ingame;
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 0);
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 0);

	gstate.players[0].current_screen = &screen_death;
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 1);
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 2);
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 3);

	/* Respawn lands: the screen swaps back to ingame the very next tick
	 * (screen_death_activate -> CRPC_BEGIN_WORLD_SWITCH / the health>0
	 * backstop) -- the counter must not carry over into a later death. */
	gstate.players[0].current_screen = &screen_ingame;
	autopilot_tick();
	assert(gstate.autopilot.death_screen_ticks == 0);

	puts("  autopilot: death_screen_ticks tracks current_screen 1/1");
}

/* IB_GUI_CLICK forcing: unclaimed off the death screen; RELEASED (false) for
 * exactly one tick at tick 1 (arms screen_death.c's fresh-press latch so an
 * already-held click from mid-combat can't insta-confirm) AND at every multiple
 * of AUTOPILOT_DEATH_CLICK_RETRY_TICKS after it (each release produces a fresh
 * press edge on the next tick -- the one at tick 1+P is the first to land after
 * screen_death's entry grace, which swallows the tick-2 edge); HELD (true) on
 * every other tick, until the screen closes, at which point the button is no
 * longer autopilot-owned at all (falls through to real/unheld input). */
static void test_gui_click_release_then_hold(void) {
	reset_gstate();
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0;

	const int P = AUTOPILOT_DEATH_CLICK_RETRY_TICKS;
	bool out;
	gstate.players[0].current_screen = &screen_ingame;
	assert(!autopilot_force_button(IB_GUI_CLICK, &out));

	gstate.players[0].current_screen = &screen_death;

	/* A frame before the first autopilot tick on the screen: released, so the
	 * latch arms even then. */
	gstate.autopilot.death_screen_ticks = 0;
	assert(autopilot_force_button(IB_GUI_CLICK, &out));
	assert(out == false);

	/* The three release ticks of the first two retry periods, and the held
	 * tick right after each of them (the one that carries the press edge). */
	for(int k = 0; k < 3; k++) {
		gstate.autopilot.death_screen_ticks = 1 + k * P;
		assert(autopilot_force_button(IB_GUI_CLICK, &out));
		assert(out == false);

		gstate.autopilot.death_screen_ticks = 2 + k * P;
		assert(autopilot_force_button(IB_GUI_CLICK, &out));
		assert(out == true);
	}

	/* Every other tick across those periods is HELD -- the hold each edge
	 * seeds runs P-1 ticks, uninterrupted, which is what lets it reach the
	 * screen's 750 ms requirement before the next release. */
	for(int t = 1; t <= 1 + 3 * P; t++) {
		gstate.autopilot.death_screen_ticks = t;
		assert(autopilot_force_button(IB_GUI_CLICK, &out));
		assert(out == (((t - 1) % P) != 0));
	}

	/* Screen closes (respawned) -> unclaimed again, regardless of the stale
	 * counter value until the next autopilot_tick() zeroes it. */
	gstate.autopilot.death_screen_ticks = 50;
	gstate.players[0].current_screen = &screen_ingame;
	assert(!autopilot_force_button(IB_GUI_CLICK, &out));

	/* The period must outrun the grace + hold it has to clear (autopilot.h's
	 * derivation): 400 ms grace + 750 ms default hold + 250 ms margin at
	 * 50 ms/tick. Pinned here so a future retune cannot silently go below it. */
	assert(P * 50 > 400 + 750 + 250);
	assert((P - 1) * 50 > 750); /* the seeded hold outlasts what the screen needs */

	puts("  autopilot: IB_GUI_CLICK release/re-press retry on death screen 1/1");
}

/* Regression guard: the existing FORWARD/JUMP forcing (far_walk_6m's proven
 * hardware-evidence trajectory) is untouched by the death-screen branch --
 * same t>20 / t%12==0 pulse contract, and identical whether or not the death
 * screen happens to be current (the new branch only claims IB_GUI_CLICK). */
static void test_forward_jump_contract_unchanged(void) {
	reset_gstate();
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0;

	bool fwd, jmp;
	gstate.autopilot.brake = true; /* inactive route state cannot affect legacy input */
	for(int t = 0; t <= 40; t++) {
		gstate.autopilot.tick = t;

		gstate.players[0].current_screen = &screen_ingame;
		assert(autopilot_force_button(IB_FORWARD, &fwd));
		assert(fwd == (t > 20));
		assert(autopilot_force_button(IB_JUMP, &jmp));
		assert(jmp == ((t > 20) && (t % 12 == 0)));

		/* Same tick, only the screen differs -> identical FORWARD/JUMP
		 * results (the death branch claims IB_GUI_CLICK only). */
		gstate.players[0].current_screen = &screen_death;
		bool fwd2, jmp2;
		assert(autopilot_force_button(IB_FORWARD, &fwd2));
		assert(autopilot_force_button(IB_JUMP, &jmp2));
		assert(fwd2 == fwd);
		assert(jmp2 == jmp);
	}
	puts("  autopilot: FORWARD/JUMP contract unchanged by death branch 1/1");
}

/* Aim mode (debug.autopilot=aim) forces NOTHING, by contract -- including on
 * the death screen. The early return in autopilot_force_button must still
 * win over the new death branch. */
static void test_aim_mode_forces_nothing_on_death_screen(void) {
	reset_gstate();
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 1; /* aim */
	gstate.players[0].current_screen = &screen_death;
	gstate.autopilot.death_screen_ticks = 5;

	bool out;
	assert(!autopilot_force_button(IB_GUI_CLICK, &out));
	assert(!autopilot_force_button(IB_FORWARD, &out));
	assert(!autopilot_force_button(IB_JUMP, &out));

	puts("  autopilot: aim mode forces nothing on death screen 1/1");
}

/* NO AUTOMATIC RESPAWN UNDER THE SCRIPT SEAM (push-0921/B9; Astra gate 1 Lane
   B item 5, docs/mp_play_profile.md section 3: "No automatic respawn is armed
   for this profile"). The walk assertion makes the autopilot ACTIVE in mode 2,
   which is NOT the aim mode's early return above -- so the death-screen Respawn
   script was live underneath a scripted driver whose contract says a death ENDS
   the run. The gate must hold for EVERY death_screen_ticks value (a run that
   died at any tick must not be rescued) and must leave the movement forcing the
   seam exists for completely alone. */
static void test_script_seam_never_respawns(void) {
	reset_gstate();
	const int P = AUTOPILOT_DEATH_CLICK_RETRY_TICKS;
	bool out, fwd, jmp;

	/* The BASELINE, on the very same zeroed state: a config/profile consumer
	   (nothing calls the seam) still gets the Respawn script. Asserted first so
	   the "never forced" below cannot pass by accident on a broken fixture. */
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0;
	gstate.players[0].current_screen = &screen_death;
	gstate.autopilot.death_screen_ticks = 2;
	assert(autopilot_force_button(IB_GUI_CLICK, &out) && out == true);

	/* Seam asserted (walk): the driver owns the walker, the autopilot is active
	   in mode 2 -- and the death click is UNCLAIMED at every tick of three full
	   retry periods, including the release ticks and tick 0. */
	autopilot_script_walk(true, 0);
	assert(gstate.autopilot.active && gstate.autopilot.mode == 2);
	for(int t = 0; t <= 1 + 3 * P; t++) {
		gstate.autopilot.death_screen_ticks = t;
		assert(!autopilot_force_button(IB_GUI_CLICK, &out));
	}

	/* ... and the walk itself is untouched: FORWARD / JUMP are still claimed on
	   the death screen exactly as they are off it, so the gate cannot be mistaken
	   for "the seam stops forcing everything". */
	gstate.autopilot.tick = 21;
	gstate.autopilot.brake = false;
	gstate.autopilot.terrain_safe = false;
	assert(autopilot_force_button(IB_FORWARD, &fwd) && fwd == true);
	assert(autopilot_force_button(IB_JUMP, &jmp));

	/* The AIM half of the seam, asserted ALONE (the walk released first, or the
	   walk branch would be what answers). Mode 1's early return already forces
	   nothing, so this is belt-and-braces -- pinned so a future reorder of that
	   return cannot reopen the hole through the other assertion. */
	autopilot_script_walk(false, 0);
	autopilot_script_aim(true, 0, 35);
	assert(gstate.autopilot.mode == 1);
	gstate.autopilot.death_screen_ticks = 2;
	assert(!autopilot_force_button(IB_GUI_CLICK, &out));
	autopilot_script_aim(false, 0, 0);

	/* RELEASED: the seam hands the pre-seam state back, and with it the Respawn
	   script. This is what keeps every existing consumer byte-identical -- the
	   gate is a property of the seam being held, not a permanent removal. */
	assert(gstate.autopilot.mode == 0 && gstate.autopilot.active);
	gstate.autopilot.death_screen_ticks = 2;
	assert(autopilot_force_button(IB_GUI_CLICK, &out) && out == true);
	gstate.autopilot.death_screen_ticks = 1;
	assert(autopilot_force_button(IB_GUI_CLICK, &out) && out == false);

	puts("  autopilot: script seam never forces the death-screen respawn 1/1");
}

static void route_world(bool pocket, bool lake) {
	reset_gstate();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	static uint8_t ids[32768], nibble[16384], heights[256];
	memset(ids, 0, sizeof(ids));
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++)
			for(int y = 0; y <= (lake ? 62 : 70); y++)
				ids[x * 2048 + z * 128 + y]
					= lake && y > 54 ? BLOCK_WATER_STILL : BLOCK_STONE;
	if(pocket)
		for(int y = 0; y < 7; y++)
			for(int z = 0; z < 7; z++)
				for(int x = 0; x < 8; x++)
					ids[(x + 5) * 2048 + (z + 3) * 128 + y + 70]
						= seed42_pocket[y][z][x];
	assert(world_build_full_section(&gstate.world, 16, 16, ids, nibble,
		nibble, nibble, heights, heights, heights));
	gstate.players[0].current_screen = &screen_ingame;
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 2;
	gstate.autopilot.tick = 21;
	autopilot_keepup_reset(&gstate.autopilot.keepup, true);
}

static void route_world_destroy(void) {
	dict_entity_clear(gstate.entities);
	world_destroy(&gstate.world);
}

static void route_body(struct entity* e, float x, float y, float z, bool safe) {
	memset(e, 0, sizeof(*e));
	entity_local_player(1, e, &gstate.world);
	e->pos[0] = x; e->pos[1] = y; e->pos[2] = z;
	e->data.local_player.capture_input = true;
	e->on_ground = true;
	gstate.players[0].local_player = e;
	dict_entity_set_at(gstate.entities, e->id, e);
	gstate.autopilot.terrain_safe = safe;
	memset(&gstate.autopilot.route, 0, sizeof(gstate.autopilot.route));
}

static uint32_t route_physics_tick(void) {
	autopilot_tick();
	uint32_t buttons = 0;
	const enum input_button keys[] = {IB_FORWARD, IB_JUMP, IB_SNEAK};
	for(unsigned i = 0; i < 3; i++)
		buttons |= (uint32_t)input_held(keys[i]) << i;
	/* Exercise the production dispatch and input_held path. The fixture never
	 * assigns a heading or movement frame on behalf of the route. */
	entities_client_tick(gstate.entities);
	return buttons;
}

static void route_tick(struct entity* e) {
	route_physics_tick();
	camera_attach(&gstate.players[0].camera, e, 1.0F, 0.05F);
}

static void test_route_diagonal_hazards(void) {
	const uint8_t hazards[] = {BLOCK_LAVA_STILL, BLOCK_LAVA_FLOW, BLOCK_FIRE};
	for(unsigned k = 0; k < sizeof(hazards); k++) {
		for(int y = 70; y <= 72; y++) {
			route_world(false, false);
			struct entity e;
			route_body(&e, 24.5F, 72.62F, 24.5F, true);
			world_set_block(&gstate.world, 24, y, 25,
				(struct block_data){.type = hazards[k]}, false);
			autopilot_tick();
			/* Both diagonal destinations are clear, but their swept bodies
			 * cross the cardinal hazard. A safe sideways exit exists. */
			assert(gstate.autopilot.route.has_target);
			assert(gstate.autopilot.route.z <= 24.5F);
			assert(gstate.autopilot.route.x != 24.5F);
			route_world_destroy();
		}
		/* The body clips this corner only before t=0.20 of the diagonal
		 * segment; checks at t=0, .25, .5, .75, 1 all miss it. */
		route_world(false, false);
		struct entity e;
		route_body(&e, 24.99F, 72.62F, 24.69F, true);
		world_set_block(&gstate.world, 25, 71, 25,
			(struct block_data){.type = hazards[k]}, false);
		autopilot_tick();
		assert(gstate.autopilot.route.has_target);
		assert(gstate.autopilot.route.z <= 24.5F);
		route_world_destroy();
	}
	puts("PASS diagonal lava/fire: support, feet, head and between-probe corners");
}

struct route_trace {
	vec3 pos, vel;
	vec2 orient;
	float target[3];
	uint32_t buttons, on_ground, has_target;
};

static void test_route_catchup_equiv(void) {
	static struct route_trace traces[2][600];
	const unsigned batched[] = {3, 1, 2, 0, 3, 2};
	for(unsigned schedule = 0; schedule < 2; schedule++) {
		route_world(true, false);
		struct entity e;
		route_body(&e, 24.3F, 72.62F, 22.7F, true);
		for(unsigned frame = 0, tick = 0; tick < 600; frame++) {
			unsigned count = schedule ? batched[frame % 6] : 1;
			for(unsigned n = 0; n < count && tick < 600; n++, tick++) {
				struct route_trace* out = &traces[schedule][tick];
				out->buttons = route_physics_tick();
				glm_vec3_copy(e.pos, out->pos);
				glm_vec3_copy(e.vel, out->vel);
				glm_vec2_copy(e.orient, out->orient);
				out->target[0] = gstate.autopilot.route.x;
				out->target[1] = gstate.autopilot.route.y;
				out->target[2] = gstate.autopilot.route.z;
				out->on_ground = e.on_ground;
				out->has_target = gstate.autopilot.route.has_target;
			}
			/* Production camera attachment occurs once per rendered frame,
			 * including frames with no physics tick. It must not steer ticks. */
			camera_attach(&gstate.players[0].camera, &e, 0.5F,
				count ? count * 0.05F : 0.01F);
		}
		assert(fabsf(e.pos[0] - 24.3F) + fabsf(e.pos[2] - 22.7F) > 3.0F);
		route_world_destroy();
	}
	for(unsigned t = 0; t < 600; t++) {
		if(memcmp(&traces[0][t], &traces[1][t], sizeof(traces[0][t]))) {
			fprintf(stderr, "route trace diverged at physics tick %u\n", t);
			assert(!"route depends on rendered-frame catch-up schedule");
		}
	}
	puts("PASS 600 route ticks byte-identical: one tick/frame vs 3,1,2,0,3,2 catch-up");
}

static void test_seed42_tree_pocket(void) {
	for(int safe = 0; safe < 2; safe++) {
		route_world(true, false);
		struct entity e;
		route_body(&e, 24.3F, 72.62F, 22.7F, safe);
		int escaped = 0;
		for(int t = 0; t < 1200; t++) {
			route_tick(&e);
			if(e.pos[0] < 23.0F && e.pos[2] < 21.7F) {
				escaped = t + 1;
				break;
			}
		}
		printf("  seed42 tree pocket: safe=%d exit_tick=%d pos=%.2f,%.2f,%.2f\n",
			safe, escaped, e.pos[0], e.pos[1], e.pos[2]);
		assert(safe ? escaped > 0 && escaped < 400 : escaped == 0);
		route_world_destroy();
	}
}

/* A valid one-block lower waypoint is already horizontally close while the
 * body still touches the old ledge. The walker must cross that final edge
 * before waiting for gravity to settle it on the verified lower floor. */
static void test_script_lower_landing_edge(void) {
	route_world(false, false); /* stone through y=70 */
	world_set_block(&gstate.world, 24, 71, 24,
		(struct block_data){.type = BLOCK_LEAVES}, false);
	struct entity e;
	route_body(&e, 25.289F, 73.62F, 24.5F, true); /* eye; feet=72 */
	/* Previously selected from the high cell; the player center crossed into
	 * the lower cell but its left edge still rests on the high leaf. */
	gstate.autopilot.route.has_target = true;
	gstate.autopilot.route.x = 25.5F;
	gstate.autopilot.route.y = 71.0F;
	gstate.autopilot.route.z = 24.5F;
	assert(world_get_block(&gstate.world, 25, 70, 24).type == BLOCK_STONE);
	assert(world_get_block(&gstate.world, 25, 71, 24).type == 0);
	/* The ordinary config walker retains its frozen near-lower-waypoint
	 * braking contract. This same body/target is advanced only when a live
	 * scripted walk owns the route below. */
	autopilot_tick();
	assert(gstate.autopilot.brake && !input_held(IB_FORWARD));
	assert(input_held(IB_SNEAK));
	autopilot_script_walk(true, 90); /* +X toward dry, supported y=71 */
	/* In the air above that same lower landing, wait for gravity rather than
	 * running forward across it. No physics step is needed for this assertion. */
	e.on_ground = false;
	autopilot_tick();
	assert(gstate.autopilot.brake && !input_held(IB_FORWARD));
	e.on_ground = true;
	float start_x = e.pos[0];
	uint32_t first = route_physics_tick();
	assert(!gstate.autopilot.brake && (first & 1u));
	for(int t = 1; t < 40; t++)
		route_physics_tick();
	printf("  lower landing edge: x=%.3f feet=%.3f target=%.2f,%.2f,%.2f brake=%d\n",
		e.pos[0], e.pos[1] - 1.62F, gstate.autopilot.route.x,
		gstate.autopilot.route.y, gstate.autopilot.route.z,
		gstate.autopilot.brake);
	assert(e.pos[0] - start_x > 1.0F);
	assert(e.on_ground);
	assert(e.pos[1] - 1.62F < 71.3F);
	autopilot_script_walk(false, 0);
	route_world_destroy();
}

static void test_route_water_and_cliff(void) {
	route_world(false, true);
	struct entity e;
	route_body(&e, 24.5F, 58.62F, 24.5F, true);
	/* Stay above the same lake bottom: ordinary jump input must surface the
	 * body before its normal air reserve expires, no coordinate correction. */
	for(int t = 0; t < 160 && e.pos[1] < 63.0F; t++)
		route_tick(&e);
	assert(e.pos[1] >= 63.0F);
	route_world_destroy();
	/* A submerged shaft has no horizontal waypoint. Braking must not cancel
	 * the independent swim input and drain the player's oxygen in place. */
	route_world(false, true);
	for(int x = 23; x <= 25; x++)
		for(int z = 23; z <= 25; z++)
			if(x != 24 || z != 24)
				for(int y = 55; y <= 62; y++)
					world_set_block(&gstate.world, x, y, z,
						(struct block_data){.type = BLOCK_STONE}, false);
	route_body(&e, 24.5F, 58.62F, 24.5F, true);
	for(int t = 0; t < 160 && e.pos[1] < 63.0F; t++)
		route_tick(&e);
	assert(e.pos[1] >= 63.0F);
	route_world_destroy();
	route_world(false, false);
	for(int x = 16; x < 32; x++)
		for(int z = 27; z < 32; z++)
			for(int y = 65; y <= 70; y++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data){.type = BLOCK_AIR}, false);
	route_body(&e, 24.5F, 72.62F, 25.5F, true);
	for(int t = 0; t < 200; t++) {
		route_tick(&e);
		assert(e.pos[1] >= 72.6F);
	}
	/* Unknown columns use stone as a collision fallback. They must still
	 * brake the route, rather than masquerading as installed support. */
	route_body(&e, 24.5F, 72.62F, 31.0F, true);
	autopilot_keepup_reset(&gstate.autopilot.keepup, true);
	autopilot_tick();
	assert(!gstate.autopilot.route.has_target || gstate.autopilot.route.z < 32.0F);
	route_world_destroy();
	puts("PASS anchor route swims with jump, brakes cliffs and unknown terrain");
}

/* ---- the seam keeps the scripted walker OUT OF THE WATER (push-0921/B11) --
 *
 * autopilot_route_landing accepts a column whose footing cell is WATER (the
 * `|| !autopilot_water(...)` arm): for the config walkers that is deliberate --
 * a far_walk_6m run that refused to swim would pin itself on the first shore.
 * For a SCRIPTED driver it is the opposite of what is wanted. Run
 * pc_mp_play_20260921_144523 walked into a lake and stayed there: cycles 5-9
 * all skipped "in water" (block 9 under the feet) for 250 s, and the leg that
 * finally ran died on "crosshair never on the dig cell" because a floating body
 * cannot hold a crosshair on the cell beneath it. The run before it dug FROM
 * water and the server refused the break outright.
 *
 * So while -- and only while -- the seam asserts the walk, a column is
 * unwalkable if its FOOTING or either BODY cell is a fluid. A dry candidate is
 * preferred; if every candidate is wet the probe takes no target, which brakes,
 * and the core's own no-progress rule then turns the heading 90 degrees. */
static void wet_ring(int cy) {
	for(int dx = -1; dx <= 1; dx++)
		for(int dz = -1; dz <= 1; dz++)
			if(dx || dz)
				world_set_block(&gstate.world, 24 + dx, cy, 24 + dz,
								(struct block_data) {.type = BLOCK_WATER_STILL},
								false);
}

static void test_script_seam_avoids_water(void) {
	struct entity e;

	/* (a) EVERY neighbour wet -> no target, and the probe brakes. The body's
	 * own column stays dry stone, so this is purely about where it may GO. */
	route_world(false, false);
	route_body(&e, 24.5F, 72.62F, 24.5F, true);
	wet_ring(70); /* the footing cell of all eight neighbours */
	autopilot_script_walk(true, 0);
	autopilot_tick();
	assert(!gstate.autopilot.route.has_target);
	assert(gstate.autopilot.brake);
	autopilot_script_walk(false, 0);
	route_world_destroy();

	/* (b) OFF THE SEAM, the identical world answers exactly as it always has:
	 * the water-footing arm accepts a candidate and the walker swims. This is
	 * the byte-identity half -- the rule is a property of the seam being
	 * asserted, not a change to the probe. */
	route_world(false, false);
	route_body(&e, 24.5F, 72.62F, 24.5F, true);
	wet_ring(70);
	autopilot_tick();
	assert(gstate.autopilot.route.has_target);
	route_world_destroy();

	/* (c) ONE dry neighbour among eight: the seam must PREFER it rather than
	 * brake, even though it is not the candidate the requested heading points
	 * at. Heading 0 is +Z; the dry cell is due -Z, the worst-aligned of the
	 * eight, so a probe that merely re-ranked candidates without rejecting the
	 * wet ones would still pick a wet cell here. */
	route_world(false, false);
	route_body(&e, 24.5F, 72.62F, 24.5F, true);
	wet_ring(70);
	world_set_block(&gstate.world, 24, 70, 23,
					(struct block_data) {.type = BLOCK_STONE}, false);
	autopilot_script_walk(true, 0);
	autopilot_tick();
	assert(gstate.autopilot.route.has_target);
	assert((int)floorf(gstate.autopilot.route.x) == 24);
	assert((int)floorf(gstate.autopilot.route.z) == 23);
	assert(!gstate.autopilot.brake);
	autopilot_script_walk(false, 0);
	route_world_destroy();

	/* (d) A column whose footing is solid but whose BODY cell is a fluid is
	 * wet too -- standing chest-deep is what produced the "in water" skips.
	 * Here the footing (y=70) is stone and the fluid sits at the feet cell
	 * (y=71), which the footing test alone would miss. */
	route_world(false, false);
	route_body(&e, 24.5F, 72.62F, 24.5F, true);
	wet_ring(71);
	autopilot_script_walk(true, 0);
	autopilot_tick();
	assert(!gstate.autopilot.route.has_target);
	assert(gstate.autopilot.brake);
	autopilot_script_walk(false, 0);
	route_world_destroy();

	/* (e) A BODY ALREADY IN THE WATER MUST STILL GET OUT. The rule above is
	 * about not ENTERING a fluid; applied to a body that is already swimming it
	 * would reject all eight neighbours, brake, and hold it there -- and
	 * braking mid-lake is worse than the behaviour being fixed, because turning
	 * the heading 90 degrees does not help when every heading is wet. A fall or
	 * a push can put the body in a lake whatever the probe prefers, so the
	 * escape has to exist. Same lake and same body as the config-path
	 * swim-out case above, with the seam asserted. */
	route_world(false, true); /* stone to y=54, water 55..62 */
	route_body(&e, 24.5F, 58.62F, 24.5F, true);
	autopilot_script_walk(true, 0);
	for(int t = 0; t < 160 && e.pos[1] < 63.0F; t++)
		route_tick(&e);
	assert(gstate.autopilot.water); /* it really was swimming */
	assert(e.pos[1] >= 63.0F);		/* and it really did surface */
	autopilot_script_walk(false, 0);
	route_world_destroy();

	/* (f) AND IT MUST GET OUT SIDEWAYS, which is the escape the runs actually
	 * need. (e) only proves the body rises: route_jump follows
	 * gstate.autopilot.water, so the vertical escape never depended on the
	 * probe. Horizontal movement DOES -- FORWARD is gated on !brake -- so a
	 * body dropped in a pond with every neighbour wet would bob in place
	 * forever. A 5x5 pond in the middle of dry land: the shore is three cells
	 * away, and all eight of the body's neighbours are water. */
	route_world(false, false); /* stone to y=70, dry land everywhere */
	for(int px = 22; px <= 26; px++)
		for(int pz = 22; pz <= 26; pz++)
			world_set_block(&gstate.world, px, 70, pz,
							(struct block_data) {.type = BLOCK_WATER_STILL},
							false);
	route_body(&e, 24.5F, 71.62F, 24.5F, true);
	autopilot_script_walk(true, 0);
	{
		bool escaped = false;
		for(int t = 0; t < 600 && !escaped; t++) {
			route_tick(&e);
			int bx = (int)floorf(e.pos[0]), bz = (int)floorf(e.pos[2]);
			escaped = (bx < 22 || bx > 26 || bz < 22 || bz > 26);
		}
		if(!escaped)
			printf("  -- pond trap: pos=%.2f,%.2f,%.2f water=%d brake=%d "
				   "has_target=%d\n",
				   (double)e.pos[0], (double)e.pos[1], (double)e.pos[2],
				   (int)gstate.autopilot.water, (int)gstate.autopilot.brake,
				   (int)gstate.autopilot.route.has_target);
		assert(escaped && "a scripted body dropped in a pond never got out");
	}
	autopilot_script_walk(false, 0);
	route_world_destroy();

	puts("PASS seam water avoidance: all-wet brakes, a dry candidate wins over "
		 "the heading, a flooded body cell counts as wet, a body already in the "
		 "water gets out both upwards and sideways, and the config path still "
		 "swims");
}

static void test_route_ledge_recovery(void) {
	for(unsigned f = 0; f < sizeof(route_ledge_fixtures)/sizeof(route_ledge_fixtures[0]); f++) {
		route_world(false, false);
		int x0 = route_ledge_fixtures[f].x, y0 = route_ledge_fixtures[f].y;
		int z0 = route_ledge_fixtures[f].z;
		static uint8_t ids[32768], nibble[16384], heights[256];
		for(int cx = WCOORD_CHUNK_OFFSET(x0); cx <= WCOORD_CHUNK_OFFSET(x0+8); cx++)
			for(int cz = WCOORD_CHUNK_OFFSET(z0); cz <= WCOORD_CHUNK_OFFSET(z0+8); cz++) {
				memset(ids, 0, sizeof(ids));
				for(int x = 0; x < 16; x++) for(int z = 0; z < 16; z++)
					for(int y = 0; y < y0; y++)
						ids[x*2048+z*128+y] = BLOCK_STONE;
				assert(world_build_full_section(&gstate.world, cx*16, cz*16,
					ids, nibble, nibble, nibble, heights, heights, heights));
			}
		for(int y = 0; y < 9; y++) for(int z = 0; z < 9; z++) for(int x = 0; x < 9; x++)
			world_set_block(&gstate.world, x0+x, y0+y, z0+z,
				(struct block_data){.type=route_ledge_fixtures[f].blocks[y][z][x]}, false);
		struct entity e;
		route_body(&e, route_ledge_fixtures[f].sx, route_ledge_fixtures[f].sy,
			route_ledge_fixtures[f].sz, true);
		float fall = 0;
		int escaped = 0;
		for(int t = 0; t < 400; t++) {
			float old_y = e.pos[1];
			route_tick(&e);
			if(e.pos[1] < old_y) fall += old_y - e.pos[1];
			if(e.on_ground) { assert(fall < 3.0F); fall = 0; }
			float dx = e.pos[0]-route_ledge_fixtures[f].sx;
			float dz = e.pos[2]-route_ledge_fixtures[f].sz;
			if(dx*dx+dz*dz > 9.0F) { escaped = t+1; break; }
		}
		printf("  observed ledge %u: safe exit_tick=%d\n", f, escaped);
		assert(escaped > 0);
		route_world_destroy();
	}
}

/* REL-11-seam: OPEN_INVENTORY / INVENTORY / GUI_QUICK_MOVE are script-owned
   presses. Unarmed they are NOT claimed (input resolves them normally); armed
   they follow the script level and, through the caller-owned edge latch input.c
   uses, read as exactly one rising edge per press. */
static void test_script_inventory_presses(void) {
	reset_gstate();
	const enum input_button btn[] = {IB_OPEN_INVENTORY, IB_INVENTORY, IB_GUI_QUICK_MOVE};
	bool out = true, prev[IB_COUNT] = {0}, levels[IB_COUNT] = {0};
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0;
	for(int i = 0; i < 3; i++)
		assert(!autopilot_force_button(btn[i], &out));
	/* Arming with no level set claims the button LOW; unarmed with a level
	   array still claims nothing. */
	for(int i = 0; i < 3; i++) levels[btn[i]] = true;
	autopilot_script_buttons(false, levels);
	for(int i = 0; i < 3; i++)
		assert(!autopilot_force_button(btn[i], &out));
	for(int i = 0; i < 3; i++) {
		memset(levels, 0, sizeof(levels));
		autopilot_script_buttons(true, levels);
		assert(autopilot_force_button(btn[i], &out) && !out);
		levels[btn[i]] = true;
		autopilot_script_buttons(true, levels);
		int edges = 0;
		for(int frame = 0; frame < 3; frame++) {
			assert(autopilot_force_button(btn[i], &out) && out);
			if(autopilot_force_edge_pressed(prev, btn[i], out)) edges++;
			autopilot_force_edge_advance(prev, btn[i], out);
		}
		assert(edges == 1);
		autopilot_script_buttons(true, (bool[IB_COUNT]){0});
		assert(autopilot_force_button(btn[i], &out) && !out);
		autopilot_force_edge_advance(prev, btn[i], out);
	}
	autopilot_script_buttons(false, NULL);
	for(int i = 0; i < 3; i++)
		assert(!autopilot_force_button(btn[i], &out));
	puts("  autopilot: script inventory presses no-op unarmed, one edge armed 1/1");
}

static void soak_arm(const char* profile) {
	struct hw_run_config cfg;
	char err[128];
	char* args[] = {"t", "--cw-tel-host", "pull", "--cw-profile",
		(char*)profile, "--cw-soak-minutes", "11"};
	assert(hw_run_parse_args(&cfg, 7, args, err, sizeof err));
	autopilot_soak_reset();
}

static void soak_flat_section(struct world* w, int cx, int cz) {
	if(world_find_chunk(w, cx*16, 70, cz*16)) return;
	static uint8_t ids[32768], nibble[16384], heights[256];
	memset(ids, 0, sizeof ids);
	for(int x = 0; x < 16; x++) for(int z = 0; z < 16; z++)
		for(int y = 0; y <= 70; y++) ids[x*2048+z*128+y] = BLOCK_STONE;
	assert(world_build_full_section(w, cx*16, cz*16, ids, nibble,
		nibble, nibble, heights, heights, heights));
}

/* Authored UNIT geometry, not generated-terrain, streaming, memory or hardware
 * stress proof. Fake wall time accelerates eleven minutes while ordinary
 * owned-player movement/collision executes every tick. The fixture never
 * assigns body position or velocity in-loop. */
#define SOAK_UNIT_PREFIX ".test_autopilot_planned_unit"
#define SOAK_UNIT_BUILD "unit_11.05"
#define SOAK_UNIT_SECONDS 660u
#define SOAK_UNIT_POINTS 1605u

static void soak_unit_path_dimension(unsigned player, int dimension) {
	char path[128];
	snprintf(path, sizeof path, "%s.p%u.route", SOAK_UNIT_PREFIX, player);
	FILE* existing = fopen(path, "rb");
	if(existing) { fclose(existing); assert(!"refusing to overwrite leftover unit route"); }
	FILE* file = fopen(path, "wb");
	assert(file);
	assert(fprintf(file, "CWSOAK_ROUTE 1 %s 12345 %u %d %u %u\n",
		SOAK_UNIT_BUILD, player, dimension,
		SOAK_UNIT_SECONDS, SOAK_UNIT_POINTS) > 0);
	unsigned count = 0;
	for(int z = 24; z <= 40; z++, count++) assert(fprintf(file, "24 71 %d\n", z) > 0);
	for(int x = 25; x <= 30; x++, count++) assert(fprintf(file, "%d 71 40\n", x) > 0);
	for(int z = 41; z <= 56; z++, count++) assert(fprintf(file, "30 71 %d\n", z) > 0);
	for(int x = 29; x >= 24; x--, count++) assert(fprintf(file, "%d 71 56\n", x) > 0);
	for(int z = 57; z <= 1616; z++, count++) assert(fprintf(file, "24 71 %d\n", z) > 0);
	assert(count == SOAK_UNIT_POINTS);
	assert(fclose(file) == 0);
}

static void soak_unit_path(unsigned player) {
	soak_unit_path_dimension(player, player ? -1 : 0);
}

static void soak_unit_cleanup(void) {
	autopilot_soak_reset(); /* Close readers before unlinking on Windows. */
	assert(remove(SOAK_UNIT_PREFIX ".p0.route") == 0);
	assert(remove(SOAK_UNIT_PREFIX ".p1.route") == 0);
}

/* NEW soak fixtures model an admitted healthy gameplay body. The low-level
 * entity_local_player/entity_default_init constructors deliberately do not
 * initialize replicated health; the legacy route_body tests never needed
 * this controller admission. Do not change that generic helper or heal during
 * movement: explicit dead-body negatives must still reach walker_died. */
static void soak_unit_body(unsigned player, struct entity* e, float x, float y, float z) {
	assert(player < 2);
	route_body(e, x, y, z, true);
	e->health = MAX_PLAYER_HEALTH;
	gstate.world_loaded = true;
	if(player) gstate.players[0].local_player = NULL;
	struct client_session* session = &gstate.players[player];
	session->local_player = e;
	session->current_screen = &screen_ingame;
	session->oxygen = MAX_OXYGEN;
	if(player) {
		session->local_bound = true;
		session->local_generation = 1;
		session->local_phase = CLIENT_GUEST_ATTACHED;
		session->local_gameplay_ready = true;
	}
	assert(player ? client_session_local_gameplay_active(session)
		: client_session_host_gameplay_active(session));
}

static struct autopilot_soak_input soak_unit_physics(unsigned player, struct entity* e, uint32_t ms) {
	struct autopilot_soak_input step;
	assert(autopilot_soak_step_ms(player, e, ms, &step));
	struct input_player_frame frame = {.connected=true};
	frame.down[IB_FORWARD] = step.forward;
	frame.down[IB_JUMP] = step.jump;
	frame.down[IB_SNEAK] = step.sneak;
	/* Entity tick return is "remove this entity", not "movement succeeded". */
	assert(!entity_local_player_walk_owned(e, &gstate.players[player], &frame));
	return step;
}

/* Dry per-tick observer, no merged-packet reconstruction. Beta1.7.3 client
 * Entity.updateFallState:505-513 (src_original Entity.java SHA256f38bd3d1bab495d9b340c0a6a308040f575b5c620cb5bc7f9ba401013cf86614)
 * bills the existing scalar ON GROUND before clearing it. Only the airborne
 * branch adds resolved downward motion, double subtraction then float assign.
 * The body supplies float eye endpoints here; this predicts damage and does
 * not execute the authoritative server health-application path. Geometric
 * descent coverage is measured separately, including the landing displacement.
 * EntityLiving.fall:440-444 and player_fall_damage_hp retain strict ceil(fall-3). */
static int soak_dry_fall_account(float* airborne, float previous_y, float current_y, bool grounded) {
    if(grounded) {
        int damage=player_fall_damage_hp(*airborne,false);
        *airborne=0.0F;
        return damage;
    }
    if(current_y<previous_y)
        *airborne=(float)((double)*airborne+((double)previous_y-(double)current_y));
    return 0;
}

static void soak_fall_observation(const char* event, unsigned player, uint32_t ms,
    const float before[3], const float velocity_before[3], bool ground_before,
    const struct entity* e, const struct autopilot_soak_input* input,
    float airborne_before, float airborne_after, int damage, double geometric,
    float old_full_drop, unsigned waypoint) {
    printf("{\"event\":\"%s\",\"test_only\":true,\"actor\":%u,\"observed_ms\":%u,\"before\":[%.9f,%.9f,%.9f],\"after\":[%.9f,%.9f,%.9f],\"feet_before\":%.9f,\"feet_after\":%.9f,\"velocity_before\":[%.9f,%.9f,%.9f],\"velocity_after\":[%.9f,%.9f,%.9f],\"ground_before\":%s,\"ground_after\":%s,\"input\":[%s,%s,%s],\"airborne_before\":%.9f,\"airborne_after\":%.9f,\"billed_damage_hp\":%d,\"geometric_drop\":%.9f,\"legacy_full_drop\":%.9f,\"legacy_damage_hp\":%d,\"health\":%d,\"waypoint\":%u}\n",
        event,player,ms,before[0],before[1],before[2],e->pos[0],e->pos[1],e->pos[2],
        before[1]-1.62F,e->pos[1]-1.62F,velocity_before[0],velocity_before[1],velocity_before[2],
        e->vel[0],e->vel[1],e->vel[2],ground_before?"true":"false",e->on_ground?"true":"false",
        input->forward?"true":"false",input->jump?"true":"false",input->sneak?"true":"false",
        airborne_before,airborne_after,damage,geometric,old_full_drop,
        e->on_ground?player_fall_damage_hp(old_full_drop,false):0,e->health,waypoint);
    fflush(stdout);
}

/* Admission allows a small offset from a block center (including an integer
 * portal-pane midpoint). Center through real input before following the path;
 * the unit never supplies a corrected position or a movement velocity. */
static void test_soak_off_center_initial_waypoint(void) {
	const float starts[] = {24.15F, 24.0F};
	for(unsigned i = 0; i < sizeof starts/sizeof starts[0]; i++) {
		route_world(false, false);
		struct entity e;
		soak_unit_body(0, &e, starts[i], 72.62F, 24.5F);
		soak_arm("far_walk_6m");
		soak_unit_path(0);
		soak_unit_path(1);
		assert(autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
			12345, SOAK_UNIT_SECONDS, false));
		bool centered = false, followed = false;
		uint32_t finished_tick = 0;
		for(uint32_t tick = 0; tick <= 100 && !followed; tick++) {
			soak_unit_physics(0, &e, tick*50u);
			if(hypotf(e.pos[0]-24.5F, e.pos[2]-24.5F) < 0.12F && e.on_ground)
				centered = true;
			if(e.pos[2] > 26.2F && fabsf(e.pos[0]-24.5F) < 0.2F) {
				followed = true;
				finished_tick = tick;
			}
			assert(e.health > 0 && fabsf(e.pos[1]-72.62F) < 0.05F);
		}
		printf("  planned centering UNIT: start_x=%.2f centered=%d followed=%d tick=%u pos=%.3f,%.3f\n",
			starts[i], centered, followed, finished_tick, e.pos[0], e.pos[2]);
		assert(centered && followed && "offset admission must center through physics then follow points");
		soak_unit_cleanup();
		route_world_destroy();
		struct hw_run_config cfg;
		hw_run_config_init(&cfg);
	}
	puts("PASS off-center initial waypoint uses ordinary movement then follows path UNIT");
}

static void test_soak_planned_waypoint_physics(void) {
	/* Isolated S1 host, S3 Nether guest, S2 actual Overworld guest units. */
	for(unsigned scenario = 0; scenario < 3; scenario++) {
		unsigned player = scenario ? 1 : 0;
		int dimension = scenario == 1 ? -1 : 0;
		route_world(false, false);
		struct entity e;
		soak_unit_body(player, &e, 24.5F, 72.62F, 24.5F);
		soak_arm(scenario == 2 ? "split_anchor_6m" : player ? "split_dims_6m" : "far_walk_6m");
		soak_unit_path(0);
		soak_unit_path_dimension(1, scenario == 2 ? 0 : -1);
		if(scenario == 2)
			assert(autopilot_soak_load_players(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
				12345, SOAK_UNIT_SECONDS, 2, false));
		else
			assert(autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
				12345, SOAK_UNIT_SECONDS, player != 0));
		if(player) {
			gstate.world.dimension = dimension;
			gstate.players[0].local_player = NULL;
			gstate.players[1].local_player = &e;
			gstate.players[1].current_screen = &screen_ingame;
			struct autopilot_soak_input step;
			vec3 start;
			glm_vec3_copy(e.pos, start);
			assert(autopilot_soak_step_ms(1, &e, 0, &step));
			assert(!step.forward && !step.jump && !step.sneak);
			assert(memcmp(start, e.pos, sizeof start) == 0);
			autopilot_soak_enable(1); /* S2 readiness / S3 across owns admission. */
		}
		float before = 0;
		int old_cx = 1, old_cz = 1, new_wall_z = 0;
		bool passed_initial_wall = false, passed_new_wall = false;
		for(uint32_t tick = 0; tick <= SOAK_UNIT_SECONDS*20; tick++) {
			int cx = (int)floorf(e.pos[0]/16), cz = (int)floorf(e.pos[2]/16);
			if(cx != old_cx || cz != old_cz || tick == 0) {
				for(int x = cx-1; x <= cx+1; x++) for(int z = cz-1; z <= cz+1; z++)
					soak_flat_section(&gstate.world, x, z);
				for(int x = old_cx-1; x <= old_cx+1; x++) for(int z = old_cz-1; z <= old_cz+1; z++)
					if(abs(x-cx) > 1 || abs(z-cz) > 1)
						world_unload_section(&gstate.world, x, z);
				old_cx = cx; old_cz = cz;
			}
			if(tick == 0) {
				/* The planned eastward bend is necessary: straight +Z collides. */
				for(int x = 21; x <= 28; x++) for(int y = 71; y <= 75; y++)
					world_set_block(&gstate.world, x, y, 44,
						(struct block_data){.type=BLOCK_STONE}, false);
			}
			if(tick == 6001) {
				new_wall_z = (int)floorf(e.pos[2])+3;
				for(int x = 22; x <= 26; x++) for(int y = 71; y <= 75; y++)
					world_set_block(&gstate.world, x, y, new_wall_z,
						(struct block_data){.type=BLOCK_STONE}, false);
			}
			soak_unit_physics(player, &e, tick*50u);
			assert(e.health > 0 && e.pos[1] > 72.4F && e.pos[1] < 72.8F);
			if(e.pos[2] > 43.5F && e.pos[2] < 45.5F) {
				assert(e.pos[0] > 29.0F);
				passed_initial_wall = true;
			}
			if(new_wall_z && e.pos[2] > new_wall_z+2 && fabsf(e.pos[0]-24.5F) < 0.6F)
				passed_new_wall = true;
			if(tick == 7201) assert(passed_new_wall && "local replan failed to rejoin within60s");
			if(tick && tick % 6000 == 0) {
				float radius = hypotf(e.pos[0]-24.5F, e.pos[2]-24.5F);
				printf("  planned UNIT player%u minute%u radius=%.2f progress=%.2f\n",
					player, tick/1200, radius, radius-before);
				assert(radius-before >= 600.0F);
				before = radius;
			}
		}
		printf("  planned UNIT player%u dimension%d final=%.2f,%.2f,%.2f\n", player,
			dimension, e.pos[0], e.pos[1], e.pos[2]);
		assert(passed_initial_wall && passed_new_wall);
		assert(e.pos[2]-24.5F >= 2.0F*SOAK_UNIT_SECONDS);
		soak_unit_cleanup();
		route_world_destroy();
		struct hw_run_config cfg;
		hw_run_config_init(&cfg);
	}
	puts("PASS planned11-minute host/Nether-guest/Overworld-guest collision UNIT; no stress claim");
}

static void test_soak_planned_admission_and_unarmed(void) {
	route_world(false, false);
	struct entity e;
	soak_unit_body(0, &e, 24.5F, 72.62F, 24.5F);
	struct autopilot_soak_input step;
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	vec3 start;
	glm_vec3_copy(e.pos, start);
	assert(!autopilot_soak_step_ms(0, &e, 0, &step));
	assert(memcmp(start, e.pos, sizeof start) == 0);
	soak_arm("far_walk_6m");
	soak_unit_path(0);
	soak_unit_path(1);
	assert(!autopilot_soak_load(SOAK_UNIT_PREFIX, "wrong_build", 12345, SOAK_UNIT_SECONDS, false));
	assert(!autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD, 54321, SOAK_UNIT_SECONDS, false));
	/* S2 admits two Overworld companions, not a valid-but-Nether p1 route. */
	assert(!autopilot_soak_load_players(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
		12345, SOAK_UNIT_SECONDS, 2, false));
	assert(remove(SOAK_UNIT_PREFIX ".p1.route") == 0);
	soak_unit_path_dimension(1, 0);
	assert(autopilot_soak_load_players(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
		12345, SOAK_UNIT_SECONDS, 2, false));
	assert(autopilot_soak_step_ms(1, &e, 0, &step));
	assert(!step.forward && !step.jump && !step.sneak);
	assert(memcmp(start, e.pos, sizeof start) == 0);
	assert(autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD, 12345, SOAK_UNIT_SECONDS, false));
	/* Unknown terrain is a brake, never a teleport/forward claim. */
	world_unload_all(&gstate.world);
	assert(autopilot_soak_step_ms(0, &e, 0, &step));
	assert(!step.forward && !step.jump);
	assert(memcmp(start, e.pos, sizeof start) == 0);
	struct autopilot_soak_status status;
	assert(autopilot_soak_get_status(0, &status) && !status.failed);
	/* Deliberate dead input is a separate negative, not a constructor default
	 * accidentally shared by the positive movement/unknown-terrain fixtures. */
	e.health = 0;
	assert(autopilot_soak_step_ms(0, &e, 50, &step));
	assert(!step.forward && !step.jump);
	assert(autopilot_soak_get_status(0, &status) && status.failed);
	assert(status.error && !strcmp(status.error, "walker_died"));
	assert(memcmp(start, e.pos, sizeof start) == 0);
	soak_unit_cleanup();
	assert(autopilot_soak_step_ms(0, &e, 1000, &step));
	assert(!step.forward && !step.jump && !step.sneak);
	route_world_destroy();
	hw_run_config_init(&cfg);
	puts("PASS planned route identity, unknown terrain brake, unarmed/reset inertness UNIT");
}

/* Positive ordinary-physics control for the SOAK driver, separate from the
 * legacy normal-route ledge tests. Only the first ascent/drop are exercised;
 * the declared paced tail prevents an artificial long pause between edges.
 * This is not a completed route, elapsed soak or server/hardware proof. */
static void test_soak_planned_ascent_and_safe_drop(void) {
	const char* prefix = ".test_autopilot_ascent_unit";
	const char* path = ".test_autopilot_ascent_unit.p0.route";
	route_world(false, false);
	struct entity e;
	soak_unit_body(0, &e, 24.5F, 72.62F, 24.5F);
	soak_arm("far_walk_6m");
	FILE* existing = fopen(path, "rb");
	if(existing) { fclose(existing); assert(!"refusing to overwrite leftover ascent unit route"); }
	FILE* file = fopen(path, "wb");
	assert(file);
	assert(fprintf(file, "CWSOAK_ROUTE 1 %s 12345 0 0 %u %u\n24 71 24\n24 72 25\n",
		SOAK_UNIT_BUILD, SOAK_UNIT_SECONDS, SOAK_UNIT_POINTS) > 0);
	for(unsigned i = 2; i < SOAK_UNIT_POINTS; i++)
		assert(fprintf(file, "24 69 %u\n", 24+i) > 0);
	assert(fclose(file) == 0);
	assert(autopilot_soak_load(prefix, SOAK_UNIT_BUILD, 12345, SOAK_UNIT_SECONDS, false));
	world_set_block(&gstate.world, 24, 71, 25,
		(struct block_data){.type=BLOCK_STONE}, false);
	/* Landing terrace: floor68, feet69; exactly three below the raised floor.
	 * Adjacent columns are clear so the player's0.6-wide body can land. */
	for(int x = 23; x <= 25; x++) for(int z = 26; z <= 31; z++)
		for(int y = 69; y <= 71; y++)
			world_set_block(&gstate.world, x, y, z,
				(struct block_data){.type=BLOCK_AIR}, false);
	int start_health = e.health;
	bool climbed = false, landed = false;
	float upper_feet = 0, actual_drop = 0;
	uint32_t landed_tick = 0;
	for(uint32_t tick = 0; tick <= 200 && !landed; tick++) {
		soak_unit_physics(0, &e, tick*50u);
		float feet = e.pos[1]-1.62F;
		assert(e.health == start_health);
		if(e.on_ground && feet >= 71.9F && feet <= 72.1F
		   && e.pos[2] >= 25.2F && e.pos[2] <= 25.8F) {
			climbed = true;
			upper_feet = feet;
		}
		if(climbed && e.on_ground && feet >= 68.9F && feet <= 69.1F && e.pos[2] >= 26.2F) {
			landed = true;
			actual_drop = upper_feet-feet;
			landed_tick = tick;
			assert(actual_drop >= 2.9F && actual_drop <= 3.0F);
			assert(player_fall_damage_hp(actual_drop, false) == 0);
		}
	}
	printf("  planned ascent/drop UNIT: climbed=%d landed=%d tick=%u feet=%.5f drop=%.5f health=%d\n",
		climbed, landed, landed_tick, e.pos[1]-1.62F, actual_drop, e.health);
	assert(climbed && landed && "soak driver must physically climb+1 then safely land-3");
	autopilot_soak_reset();
	assert(remove(path) == 0);
	route_world_destroy();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	puts("PASS soak driver physical+1 ascent/-3 safe drop UNIT; long route remains unproven");
}

/* The return leg revisits real, previously walked cells. Keep ordinary input
 * and collision on every tick; a stale history preference must not steer the
 * guest away from the exact next waypoint or force an eight-second recovery. */
static void test_soak_planned_return_prefers_waypoint(void) {
	static const int path[][2] = {
		{24,24}, {25,24}, {26,24}, {27,24}, {28,24},
		{28,25}, {28,26}, {27,26}, {26,26}, {26,25}, {26,24}
	};
	route_world(false, false);
	gstate.world.dimension = -1;
	struct entity e;
	soak_unit_body(1, &e, 24.5F, 72.62F, 24.5F);
	soak_arm("split_dims_6m");
	soak_unit_path(0);
	FILE* file = fopen(SOAK_UNIT_PREFIX ".p1.route", "wb");
	assert(file);
	assert(fprintf(file, "CWSOAK_ROUTE 1 %s 12345 1 -1 660 %u\n",
		SOAK_UNIT_BUILD, (unsigned)(sizeof path/sizeof path[0])) > 0);
	for(unsigned i = 0; i < sizeof path/sizeof path[0]; i++)
		assert(fprintf(file, "%d 71 %d\n", path[i][0], path[i][1]) > 0);
	assert(fprintf(file, "LOOP_START 2\n") > 0);
	assert(fclose(file) == 0);
	assert(autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD,
		12345, SOAK_UNIT_SECONDS, true));
	autopilot_soak_enable(1);
	struct autopilot_soak_status status = {0};
	unsigned laps = 0, previous = 0, ticks = 0;
	for(unsigned tick = 0; tick < 1200 && laps < 2; tick++) {
		soak_unit_physics(1, &e, tick*50u);
		assert(autopilot_soak_get_status(1, &status));
		if(previous == sizeof path/sizeof path[0] && status.waypoint == 4)
			laps++;
		previous = status.waypoint;
		ticks = tick;
		if(status.failed) break;
	}
	printf("  planned return UNIT: laps=%u replans=%u waypoint=%u tick=%u failure=%s\n",
		laps, status.recoveries, status.waypoint, ticks,
		status.error ? status.error : "none");
	assert(laps == 2 && status.recoveries == 0 && !status.failed);
	assert(e.health > 0 && e.on_ground && fabsf(e.pos[1]-72.62F) < 0.05F);
	soak_unit_cleanup();
	route_world_destroy();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
}

/* Beta soul sand supports a grounded body 2/16 below the nominal block top.
 * Walk onto three real soul cells, then climb one nominal block onto stone.
 * Every position is produced by owned-player input/collision, never assigned. */
static void test_soak_soul_support_and_exit(void) {
	static const int path[][3] = {
		{24,71,24}, {25,71,24}, {26,71,24}, {27,71,24},
		{28,72,24}, {28,72,25}, {27,72,25}, {26,72,25},
		{25,72,25}, {24,71,25}, {24,71,24}
	};
	route_world(false, false);
	gstate.world.dimension = -1;
	for(int x = 25; x <= 27; x++)
		world_set_block(&gstate.world,x,70,24,
			(struct block_data){.type=BLOCK_SOULSAND},false);
	world_set_block(&gstate.world,28,71,24,
		(struct block_data){.type=BLOCK_STONE},false);
	for(int x = 25; x <= 28; x++)
		world_set_block(&gstate.world,x,71,25,
			(struct block_data){.type=BLOCK_STONE},false);
	struct entity e;
	soak_unit_body(1,&e,24.5F,72.62F,24.5F);
	soak_arm("split_dims_6m");
	soak_unit_path(0);
	FILE* existing=fopen(SOAK_UNIT_PREFIX ".p1.route","rb");
	if(existing) { fclose(existing); assert(!"refusing leftover soul unit route"); }
	FILE* file=fopen(SOAK_UNIT_PREFIX ".p1.route","wb");
	assert(file);
	assert(fprintf(file,"CWSOAK_ROUTE 1 %s 12345 1 -1 660 %u\n",
		SOAK_UNIT_BUILD,(unsigned)(sizeof path/sizeof path[0]))>0);
	for(unsigned i=0; i<sizeof path/sizeof path[0]; i++)
		assert(fprintf(file,"%d %d %d\n",path[i][0],path[i][1],path[i][2])>0);
	assert(fclose(file)==0);
	assert(autopilot_soak_load(SOAK_UNIT_PREFIX,SOAK_UNIT_BUILD,
		12345,SOAK_UNIT_SECONDS,true));
	autopilot_soak_enable(1);
	unsigned soul_mask=0;
	bool exit=false;
	unsigned ticks=0;
	struct autopilot_soak_status status={0};
	for(unsigned tick=0; tick<600 && !exit; tick++) {
		soak_unit_physics(1,&e,tick*50u);
		assert(autopilot_soak_get_status(1,&status));
		float feet=e.pos[1]-1.62F;
		int cell=(int)floorf(e.pos[0]);
		if(e.on_ground && cell>=25 && cell<=27
		   && fabsf(e.pos[2]-24.5F)<0.2F
		   && fabsf(feet-(71.0F-0.125F))<0.03F)
			soul_mask |= 1u << (cell-25);
		if(e.on_ground && fabsf(e.pos[0]-28.5F)<0.2F
		   && fabsf(e.pos[2]-24.5F)<0.2F && fabsf(feet-72.0F)<0.03F)
			exit=true;
		ticks=tick;
		if(status.failed) break;
	}
	printf("  soul passage UNIT: soul_mask=%u raised_exit=%d replans=%u waypoint=%u tick=%u failure=%s\n",
		soul_mask,exit,status.recoveries,status.waypoint,ticks,
		status.error ? status.error : "none");
	soak_unit_cleanup();
	route_world_destroy();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	assert(soul_mask==7 && exit && status.recoveries==0 && !status.failed);
}

/* Safe ordinary-physics accounting regression. RED26 archived the unchanged
 * old meter's false positive on this exact66->63->60 approach. Beta1.7.3 client Entity.java:505-513
 * (mcb173-retromcp/minecraft/src_original, SHA256f38bd3d1bab495d9b340c0a6a308040f575b5c620cb5bc7f9ba401013cf86614)
 * bills the existing float scalar onGround; only its airborne else-if adds
 * resolved downward movement. EntityLiving.java:440-444 retains ceil(fall-3).
 * Retain the old meter only as a diagnostic beside the corrected common helper.
 * Authored66->63->60 terrain is not generated-world, soak or health-path proof. */
static int test_soak_fall_accounting_safe(void) {
    const char* prefix=".test_soak_fall_accounting_red";
    const char* path=".test_soak_fall_accounting_red.p0.route";
    route_world(false,false);
    for(int x=23; x<=29; x++) for(int z=23; z<=25; z++) {
        int feet=x<=24 ? 66 : x==25 ? 63 : 60;
        for(int y=feet; y<=70; y++)
            world_set_block(&gstate.world,x,y,z,(struct block_data){.type=BLOCK_AIR},false);
    }
    struct entity e;
    soak_unit_body(0,&e,24.5F,67.62F,24.5F);
    soak_arm("far_walk_6m");
    FILE* existing=fopen(path,"rb");
    if(existing) { fclose(existing); assert(!"refusing leftover fall-accounting RED route"); }
    FILE* file=fopen(path,"wb"); assert(file);
    assert(fprintf(file,"CWSOAK_ROUTE 1 %s 12345 0 0 660 %u\n24 66 24\n25 63 24\n",
        SOAK_UNIT_BUILD,SOAK_UNIT_POINTS)>0);
    /* The unvisited declared tail keeps real first-edge pacing. No clock
     * fast-forward, body assignment or extra controller call occurs in-loop. */
    for(unsigned i=2; i<SOAK_UNIT_POINTS; i++)
        assert(fprintf(file,"%u 60 24\n",24+i)>0);
    assert(fclose(file)==0);
    assert(autopilot_soak_load(prefix,SOAK_UNIT_BUILD,12345,660,false));
    const int initial_health=e.health;
    float old_meter=0.0F, beta_order_meter=0.0F, corrected_airborne=0.0F;
    double geometric=0.0;
    bool first_landing=false, second_landing=false, discrepancy=false, safe_passed=false;
    struct autopilot_soak_status status={0};
    unsigned ticks=0;
    for(unsigned tick=1; tick<=240 && !second_landing; tick++) {
        uint32_t now=tick*50u;
        float before[3]={e.pos[0],e.pos[1],e.pos[2]};
        float before_velocity[3]={e.vel[0],e.vel[1],e.vel[2]};
        bool before_ground=e.on_ground;
        float old_before=old_meter, beta_before=beta_order_meter;
        float corrected_before=corrected_airborne;
        struct autopilot_soak_input step;
        assert(autopilot_soak_step_ms(0,&e,now,&step));
        struct input_player_frame frame={.connected=true};
        frame.down[IB_FORWARD]=step.forward;
        frame.down[IB_JUMP]=step.jump;
        frame.down[IB_SNEAK]=step.sneak;
        /* Exactly one ordinary owned movement/collision call per50ms tick. */
        assert(!entity_local_player_walk_owned(&e,&gstate.players[0],&frame));
        int corrected_damage=soak_dry_fall_account(&corrected_airborne,before[1],e.pos[1],e.on_ground);
        assert(autopilot_soak_get_status(0,&status));
        ticks=tick;
        int old_damage=-1,beta_damage=-1;
        double drop=(double)before[1]-(double)e.pos[1];
        if(drop>0) geometric+=drop;
        /* OLD full-drop ordering survives as diagnostic only, never a gate. */
        if(e.pos[1]<before[1]) old_meter+=before[1]-e.pos[1];
        float old_billed=old_meter,beta_billed=beta_order_meter;
        if(e.on_ground) {
            old_damage=player_fall_damage_hp(old_meter,false);
            beta_damage=player_fall_damage_hp(beta_order_meter,false);
            old_meter=beta_order_meter=0.0F;
        } else if(drop>0) {
            beta_order_meter=(float)((double)beta_order_meter+drop);
        }
        assert(corrected_airborne==beta_order_meter);
        if(e.on_ground) {
            assert(corrected_damage==beta_damage);
            assert(corrected_damage==0 && "every safe fixture landing must remain non-damaging");
        }
        if(before_ground!=e.on_ground || (e.on_ground && geometric>0))
            soak_fall_observation("safe_fall_transition",0,now,before,before_velocity,before_ground,
                &e,&step,corrected_before,corrected_airborne,corrected_damage,geometric,old_billed,status.waypoint);
        printf("{\"event\":\"fall_accounting_safe_tick\",\"authored_unit\":true,\"tick\":%u,\"ms\":%u,\"physics_calls\":%u,\"before\":[%.9f,%.9f,%.9f],\"after\":[%.9f,%.9f,%.9f],\"before_feet\":%.9f,\"after_feet\":%.9f,\"velocity_before\":[%.9f,%.9f,%.9f],\"velocity_after\":[%.9f,%.9f,%.9f],\"ground_before\":%s,\"ground_after\":%s,\"input\":[%s,%s,%s],\"old_before\":%.9f,\"old_after\":%.9f,\"old_billed\":%.9f,\"beta_before\":%.9f,\"beta_after\":%.9f,\"beta_billed\":%.9f,\"geometric_drop\":%.9f,\"old_damage\":%d,\"beta_damage\":%d,\"health\":%d,\"waypoint\":%u,\"recoveries\":%u}\n",
            tick,now,tick,before[0],before[1],before[2],e.pos[0],e.pos[1],e.pos[2],
            before[1]-1.62F,e.pos[1]-1.62F,before_velocity[0],before_velocity[1],before_velocity[2],
            e.vel[0],e.vel[1],e.vel[2],before_ground?"true":"false",e.on_ground?"true":"false",
            step.forward?"true":"false",step.jump?"true":"false",step.sneak?"true":"false",
            old_before,old_meter,old_billed,beta_before,beta_order_meter,beta_billed,geometric,
            old_damage,beta_damage,e.health,status.waypoint,status.recoveries);
        fflush(stdout);
        assert(!status.failed && !status.ended && status.recoveries==0);
        assert(e.health==initial_health && "client movement observer is not health-application proof");
        if(e.on_ground) {
            float feet=e.pos[1]-1.62F;
            if(fabsf(feet-63.0F)<0.05F && geometric>2.9) first_landing=true;
            if(first_landing && fabsf(feet-60.0F)<0.05F && geometric>2.9) {
                second_landing=true;
                safe_passed=beta_damage==0 && corrected_damage==0 && geometric>2.9 && geometric<3.01;
                discrepancy=old_damage>0 && beta_damage==0;
                printf("{\"event\":\"fall_accounting_safe_landing\",\"geometric_drop\":%.9f,\"old_scalar\":%.9f,\"beta_scalar\":%.9f,\"old_damage\":%d,\"beta_damage\":%d,\"legacy_discrepancy\":%s}\n",
                    geometric,old_billed,beta_billed,old_damage,beta_damage,discrepancy?"true":"false");
            }
            geometric=0.0;
        }
    }
    autopilot_soak_reset(); assert(remove(path)==0); route_world_destroy();
    struct hw_run_config cfg; hw_run_config_init(&cfg);
    printf("{\"event\":\"fall_accounting_safe_result\",\"first63_landing\":%s,\"second60_landing\":%s,\"legacy_discrepancy\":%s,\"physics_calls\":%u,\"status\":\"%s\"}\n",
        first_landing?"true":"false",second_landing?"true":"false",discrepancy?"true":"false",ticks,
        safe_passed?"PASS":"FAIL"); fflush(stdout);
    return safe_passed ? 0 : 1;
}

/* A planned route correctly refuses a four-block edge. This negative control
 * instead supplies ordinary FORWARD directly on an authored dry cliff, with
 * only the initial pose/yaw initialized. It proves the observer still predicts
 * genuine airborne damage; client movement does not apply server health here. */
static int test_soak_fall_accounting_unsafe(void) {
    route_world(false,false);
    for(int x=23; x<=25; x++) for(int z=23; z<=29; z++) {
        int feet=z<=24 ? 66 : 62;
        for(int y=feet; y<=70; y++)
            world_set_block(&gstate.world,x,y,z,(struct block_data){.type=BLOCK_AIR},false);
    }
    struct entity e;
    soak_unit_body(0,&e,24.5F,67.62F,24.5F);
    e.orient[0]=0.0F; /* Initial yaw0, ordinary forward+Z. */
    const int initial_health=e.health;
    float airborne=0.0F; double geometric=0.0;
    bool air_seen=false, landed=false;
    unsigned ticks=0; int landing_damage=0; float billed=0.0F;
    for(unsigned tick=1; tick<=160 && !landed; tick++) {
        float before[3]={e.pos[0],e.pos[1],e.pos[2]};
        float velocity[3]={e.vel[0],e.vel[1],e.vel[2]};
        bool ground_before=e.on_ground;
        float air_before=airborne;
        const struct autopilot_soak_input input={.forward=true,.jump=false,.sneak=false};
        struct input_player_frame frame={.connected=true}; frame.down[IB_FORWARD]=true;
        assert(!entity_local_player_walk_owned(&e,&gstate.players[0],&frame));
        ticks=tick;
        double drop=(double)before[1]-(double)e.pos[1];
        if(drop>0) geometric+=drop;
        int damage=soak_dry_fall_account(&airborne,before[1],e.pos[1],e.on_ground);
        if(!e.on_ground) air_seen=true;
        if(ground_before!=e.on_ground || (e.on_ground && geometric>0))
            soak_fall_observation("unsafe_fall_transition",0,tick*50u,before,velocity,ground_before,
                &e,&input,air_before,airborne,damage,geometric,(float)geometric,0);
        assert(e.health==initial_health && "observer does not claim authoritative health application");
        if(e.on_ground) {
            if(air_seen && fabsf(e.pos[1]-1.62F-62.0F)<0.05F) {
                landed=true; billed=air_before; landing_damage=damage;
                assert(geometric>3.9 && geometric<4.1);
                assert(air_before>3.0F && damage>0);
                assert(damage==player_fall_damage_hp(air_before,false));
            }
            geometric=0.0;
        }
    }
    assert(air_seen && landed && landing_damage>0);
    route_world_destroy(); struct hw_run_config cfg; hw_run_config_init(&cfg);
    printf("{\"event\":\"fall_accounting_unsafe_result\",\"status\":\"PASS\",\"physics_calls\":%u,\"airborne_billed\":%.9f,\"damage_hp\":%d,\"health_application_proven\":false}\n",
        ticks,billed,landing_damage); fflush(stdout);
    return 0;
}

/* Authored ordinary-physics UNIT, not generated-terrain/soak proof. Models the
 * diagnostic13 first-drop phase: target distance~.208 while still grounded,
 * with the body's rear0.3 extent barely overlapping the upper ledge. Beta
 * Entity.moveEntity:276-297 clamps grounded sneak at this edge; releasing
 * sneak for a verified descent changes INPUT only, never player physics. */
static void test_soak_planned_grounded_descent(void) {
	const char* prefix=".test_autopilot_descent_unit";
	const char* path=".test_autopilot_descent_unit.p0.route";
	bool covered_band[3]={false};
	for(unsigned drop=1; drop<=3; drop++) for(int phase=-11; phase<=11; phase++) {
		float start_z=24.5F+(float)phase*0.01F;
		printf("BEGIN soak descent ordinary-physics UNIT drop=%u phase=%d start_z=%.6f\n",
			drop,phase,start_z); fflush(stdout);
		route_world(false,false);
		struct entity e;
		/* All23 valid offsets are within.11 of the initial center. Sample the
		 * actual approach phases instead of assuming an acceleration endpoint.
		 * No body position or velocity is assigned after this initialization. */
		soak_unit_body(0,&e,24.5F,72.62F,start_z);
		soak_arm("far_walk_6m");
		FILE* existing=fopen(path,"rb");
		if(existing) { fclose(existing); assert(!"refusing to overwrite leftover descent unit route"); }
		FILE* file=fopen(path,"wb"); assert(file);
		unsigned landing=71-drop;
		assert(fprintf(file,"CWSOAK_ROUTE 1 %s 12345 0 0 660 3\n24 71 24\n24 %u 25\n24 %u 26\n",
			SOAK_UNIT_BUILD,landing,landing)>0 && fclose(file)==0);
		/* Broad dry lower terrace: the full0.6-wide body has a landing after
		 * leaving the upper cell. Only fixture construction writes these blocks. */
		for(int x=23; x<=25; x++) for(int z=25; z<=29; z++)
			for(int y=(int)landing; y<=70; y++)
				world_set_block(&gstate.world,x,y,z,(struct block_data){.type=BLOCK_AIR},false);
		assert(autopilot_soak_load(prefix,SOAK_UNIT_BUILD,12345,660,false));
		int initial_health=e.health;
		bool reached=false,near_grounded=false,clamp_band=false;
		float first_near_z=0,near_z=0,airborne=0; double falling=0,maximum_fall=0;
		uint32_t now=0;
		struct autopilot_soak_status status={0};
		for(unsigned tick=1; tick<160 && !reached; tick++) {
			now=tick*50u;
			float feet=e.pos[1]-1.62F;
			float distance=hypotf(e.pos[0]-24.5F,e.pos[2]-25.5F);
			if(e.on_ground && fabsf(feet-71.0F)<0.05F && distance<0.25F && distance>=0.12F) {
				if(!near_grounded) first_near_z=e.pos[2];
				near_grounded=true; near_z=e.pos[2];
				/* Ground can remain latched for the first move beyond an edge.
				 * Require real upper-support overlap, not just that stale flag. */
				if(e.pos[2]-0.3F<25.0F) clamp_band=covered_band[drop-1]=true;
			}
			float before[3]={e.pos[0],e.pos[1],e.pos[2]};
			float velocity[3]={e.vel[0],e.vel[1],e.vel[2]};
			bool ground_before=e.on_ground;
			float air_before=airborne,old_y=e.pos[1];
			struct autopilot_soak_input input=soak_unit_physics(0,&e,now);
			if(e.pos[1]<old_y) falling+=(double)old_y-(double)e.pos[1];
			int damage=soak_dry_fall_account(&airborne,old_y,e.pos[1],e.on_ground);
			assert(autopilot_soak_get_status(0,&status) && !status.failed && !status.ended);
			if(ground_before!=e.on_ground || (e.on_ground && falling>0))
				soak_fall_observation("matrix_fall_transition",0,now,before,velocity,ground_before,
					&e,&input,air_before,airborne,damage,falling,(float)falling,status.waypoint);
			if(e.on_ground) {
				if(falling>maximum_fall) maximum_fall=falling;
				assert(damage==0);
				falling=0;
			}
			assert(e.health==initial_health && e.health>0);
			assert(status.recoveries==0 && "safe descent must not spend a recovery");
			reached=e.on_ground && fabsf(e.pos[1]-1.62F-(float)landing)<0.05F
				&& hypotf(e.pos[0]-24.5F,e.pos[2]-25.5F)<0.12F;
		}
		printf("  soak descent UNIT: drop=%u phase=%d start_z=%.6f reached=%d ms=%u near_grounded=%d first_near_z=%.6f last_near_z=%.6f clamp_band=%d pos=%.6f,%.6f,%.6f grounded=%d waypoint=%u recoveries=%u fall=%.6f health=%d\n",
			drop,phase,start_z,reached,now,near_grounded,first_near_z,near_z,clamp_band,e.pos[0],e.pos[1],e.pos[2],e.on_ground,
			status.waypoint,status.recoveries,maximum_fall,e.health); fflush(stdout);
		assert(reached && "soak descent must reach lower center without recovery");
		assert(now<8000 && status.waypoint==2 && maximum_fall>=(double)drop-0.01
			&& maximum_fall<=(double)drop+0.001);
		autopilot_soak_reset(); assert(remove(path)==0); route_world_destroy();
		struct hw_run_config cfg; hw_run_config_init(&cfg);
	}
	for(unsigned drop=1; drop<=3; drop++)
		assert(covered_band[drop-1] && "phase range must exercise real grounded upper-ledge overlap");
	/* Preserve the other input cases while removing only grounded-descent
	 * sneak. These do not replace the physical ascent/canopy/flat-route tests. */
	const struct { float feet,z; bool grounded,jump,sneak; } controls[] = {
		{71,25.29F,true,false,true}, {70,25.29F,true,true,true},
		{72,25.29F,false,false,true}, {72,24.0F,false,false,true},
		{71,24.0F,false,false,false},
	};
	for(unsigned i=0; i<sizeof controls/sizeof controls[0]; i++) {
		struct soak_waypoint point={.x=24,.y=71,.z=25,.dimension=0,.started=true,
			.count=3,.index=2,.seconds=660,.best_distance=10};
		float yaw; bool forward,jump,sneak,recover;
		assert(soak_waypoint_target(&point,0,24.5F,controls[i].feet,controls[i].z,50,
			controls[i].grounded,&yaw,&forward,&jump,&sneak,&recover));
		assert(forward && jump==controls[i].jump && sneak==controls[i].sneak && !recover);
	}
	puts("PASS soak dry1/2/3-block descents reach lower center through ordinary physics UNIT");
}

/* Geometry may change after capture OR after a local edge was cached. A roof
 * at start-feet+3 is above the ordinary raised-floor body's head, but inside
 * Beta's jump apex (EntityLiving.jump .42, gravity .08, drag .98; body1.8).
 * Other exits are blocked so this fixture must stop/fail, not claim progress.
 * This is a bounded input/collision unit, not completed-route or soak proof. */
static void test_soak_changed_jump_canopy(void) {
	const char* prefix = ".test_autopilot_canopy_unit";
	const char* path = ".test_autopilot_canopy_unit.p0.route";
	for(unsigned cached = 0; cached < 2; cached++) {
		route_world(false, false);
		struct entity e;
		soak_unit_body(0, &e, 24.5F, 72.62F, 24.5F);
		soak_arm("far_walk_6m");
		FILE* existing = fopen(path, "rb");
		if(existing) { fclose(existing); assert(!"refusing to overwrite leftover canopy unit route"); }
		FILE* file = fopen(path, "wb");
		assert(file);
		assert(fprintf(file, "CWSOAK_ROUTE 1 %s 12345 0 0 %u 2\n24 71 24\n24 72 25\n",
			SOAK_UNIT_BUILD, SOAK_UNIT_SECONDS) > 0);
		assert(fclose(file) == 0);
		assert(autopilot_soak_load(prefix, SOAK_UNIT_BUILD, 12345, SOAK_UNIT_SECONDS, false));
		world_set_block(&gstate.world, 24, 71, 25,
			(struct block_data){.type=BLOCK_STONE}, false);
		const int walls[][2] = {{23,24}, {25,24}, {24,23}};
		for(unsigned i = 0; i < sizeof walls/sizeof walls[0]; i++)
			for(int y = 71; y <= 75; y++)
				world_set_block(&gstate.world, walls[i][0], y, walls[i][1],
					(struct block_data){.type=BLOCK_STONE}, false);
		struct autopilot_soak_input step;
		if(cached) {
			/* Positive control: without the added roof, the exact same live
			 * one-block ascent requests ordinary forward+jump toward +Z. */
			assert(autopilot_soak_step_ms(0, &e, 0, &step));
			assert(step.forward && step.jump && cosf(step.yaw) > 0.99F);
		}
		world_set_block(&gstate.world, 24, 74, 24,
			(struct block_data){.type=BLOCK_STONE}, false);
		for(uint32_t tick = cached ? 1u : 0u; tick <= 200; tick++) {
			assert(autopilot_soak_step_ms(0, &e, tick*50u, &step));
			assert(!step.forward && !step.jump && "changed canopy must reject the jump edge");
			struct input_player_frame frame = {.connected=true};
			frame.down[IB_FORWARD] = step.forward;
			frame.down[IB_JUMP] = step.jump;
			frame.down[IB_SNEAK] = step.sneak;
			assert(!entity_local_player_walk_owned(&e, &gstate.players[0], &frame));
			assert(fabsf(e.pos[0]-24.5F) < 0.01F && fabsf(e.pos[2]-24.5F) < 0.01F);
			assert(fabsf(e.pos[1]-72.62F) < 0.05F && e.health > 0);
		}
		autopilot_soak_reset();
		assert(remove(path) == 0);
		route_world_destroy();
		struct hw_run_config cfg;
		hw_run_config_init(&cfg);
	}
	puts("PASS changed canopy rejects fresh/cached unsafe jump edges UNIT; walking progress unproven");
}

/* Minimal real gzip NBT, written by the production serializer. These stack
 * nodes are borrowed by nbt_dump_file; do not pass them to nbt_free. */
static void soak_identity_write(const char* path, nbt_type seed_type, int64_t value) {
	struct nbt_list data_head = {.data=NULL}, root_head = {.data=NULL};
	INIT_LIST_HEAD(&data_head.entry);
	INIT_LIST_HEAD(&root_head.entry);
	nbt_node seed = {.type=seed_type, .name="RandomSeed"};
	if(seed_type == TAG_LONG) seed.payload.tag_long = value;
	if(seed_type == TAG_INT) seed.payload.tag_int = (int32_t)value;
	struct nbt_list seed_entry = {.data=&seed};
	if(seed_type != TAG_INVALID) list_add_tail(&seed_entry.entry, &data_head.entry);
	nbt_node data = {.type=TAG_COMPOUND, .name="Data", .payload.tag_compound=&data_head};
	struct nbt_list data_entry = {.data=&data};
	list_add_tail(&data_entry.entry, &root_head.entry);
	nbt_node root = {.type=TAG_COMPOUND, .name="", .payload.tag_compound=&root_head};
	FILE* file = fopen(path, "wb");
	assert(file);
	assert(nbt_dump_file(&root, file, STRAT_GZIP) == NBT_OK);
	assert(fclose(file) == 0);
}

static size_t soak_identity_bytes(const char* path, unsigned char bytes[4096]) {
	FILE* file = fopen(path, "rb");
	assert(file);
	size_t size = fread(bytes, 1, 4096, file);
	assert(size < 4096 && !ferror(file) && feof(file));
	assert(fclose(file) == 0);
	return size;
}

static void soak_identity_unchanged(const char* path, const unsigned char* before, size_t size) {
	unsigned char after[4096];
	assert(soak_identity_bytes(path, after) == size);
	assert(memcmp(before, after, size) == 0);
}

static unsigned soak_identity_entry_count(const char* path) {
	DIR* dir = opendir(path);
	assert(dir);
	unsigned count = 0;
	struct dirent* entry;
	while((entry = readdir(dir)))
		if(strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) count++;
	assert(closedir(dir) == 0);
	return count;
}

static void test_soak_named_save_identity_readonly(void) {
	char dir[128], primary[160], old[160];
	snprintf(dir, sizeof dir, ".test_soak_identity_%ld", TEST_FIXTURE_GETPID());
	assert(SOAK_IDENTITY_MKDIR(dir) == 0); /* Refuse existing fixtures, retain failures. */
	snprintf(primary, sizeof primary, "%s/level.dat", dir);
	snprintf(old, sizeof old, "%s/level.dat_old", dir);
	const int64_t seed = INT64_C(0x0123456789ABCDEF);
	unsigned char old_bytes[4096], primary_bytes[4096];
	soak_identity_write(old, TAG_LONG, seed);
	size_t old_size = soak_identity_bytes(old, old_bytes);
	soak_identity_write(primary, TAG_LONG, seed);
	size_t primary_size = soak_identity_bytes(primary, primary_bytes);
	assert(soak_world_seed_check(primary, seed) == SOAK_WORLD_MATCH);
	soak_identity_unchanged(primary, primary_bytes, primary_size);
	soak_identity_unchanged(old, old_bytes, old_size);
	soak_identity_write(primary, TAG_LONG, seed+1); /* Healthy _old still matches expected. */
	primary_size = soak_identity_bytes(primary, primary_bytes);
	assert(soak_world_seed_check(primary, seed) == SOAK_WORLD_SEED_MISMATCH);
	soak_identity_unchanged(primary, primary_bytes, primary_size);
	soak_identity_unchanged(old, old_bytes, old_size);
	assert(soak_identity_entry_count(dir) == 2);

	assert(remove(primary) == 0);
	assert(soak_world_seed_check(primary, seed) == SOAK_WORLD_PRIMARY_UNREADABLE);
	errno = 0;
	FILE* missing = fopen(primary, "rb");
	assert(!missing && errno == ENOENT); /* Healthy _old must not be promoted. */
	soak_identity_unchanged(old, old_bytes, old_size);
	assert(soak_identity_entry_count(dir) == 1);

	FILE* corrupt = fopen(primary, "wb");
	assert(corrupt);
	const unsigned char damage[] = {0x1f, 0x8b, 0x08, 0xff, 0x00, 0x9a};
	assert(fwrite(damage, 1, sizeof damage, corrupt) == sizeof damage);
	assert(fclose(corrupt) == 0);
	primary_size = soak_identity_bytes(primary, primary_bytes);
	assert(soak_world_seed_check(primary, seed) == SOAK_WORLD_PRIMARY_UNREADABLE);
	soak_identity_unchanged(primary, primary_bytes, primary_size);
	soak_identity_unchanged(old, old_bytes, old_size);
	assert(soak_identity_entry_count(dir) == 2); /* No quarantine/rename side effects. */

	const nbt_type invalid_types[] = {TAG_INVALID, TAG_INT};
	for(unsigned i = 0; i < sizeof invalid_types/sizeof invalid_types[0]; i++) {
		soak_identity_write(primary, invalid_types[i], 12345);
		primary_size = soak_identity_bytes(primary, primary_bytes);
		assert(soak_world_seed_check(primary, 12345) == SOAK_WORLD_SEED_MISSING);
		soak_identity_unchanged(primary, primary_bytes, primary_size);
		soak_identity_unchanged(old, old_bytes, old_size);
		assert(soak_identity_entry_count(dir) == 2);
	}
	assert(remove(primary) == 0 && remove(old) == 0);
	assert(TEST_FIXTURE_RMDIR(dir) == 0);
	puts("PASS named soak save identity checks real gzip NBT and preserves all refused bytes UNIT");
}

/* Offline admission UNIT fixtures. Hashes bind opaque save bytes; these tests
 * do not certify natural terrain or authorize arbitrary-tree manifest emission. */
struct soak_provenance_fixture {
	char root[160], save_dir[256], prefix[256], manifest[272], leaf[64];
	char** paths;
	unsigned count, actors;
	int64_t seed;
};
#define SOAK_PROVENANCE_BUILD "provenance_11.05"

static void soak_provenance_hex(const void* data, size_t length, char* out) {
	const unsigned char* bytes = data;
	static const char digits[] = "0123456789abcdef";
	for(size_t i=0; i<length; i++) {
		out[2*i]=digits[bytes[i]>>4]; out[2*i+1]=digits[bytes[i]&15];
	}
	out[2*length]=0;
}

static void soak_provenance_hash(const char* path, char hex[65], uint64_t* size) {
	FILE* file=fopen(path,"rb"); assert(file);
	bi_sha256 sha; bi_sha256_init(&sha);
	unsigned char buffer[8192]; size_t n; *size=0;
	while((n=fread(buffer,1,sizeof buffer,file))) { bi_sha256_update(&sha,buffer,n); *size+=n; }
	assert(!ferror(file) && fclose(file)==0);
	unsigned char digest[32]; bi_sha256_final(&sha,digest);
	soak_provenance_hex(digest,sizeof digest,hex);
}

static void test_soak_provenance_sha_vectors(void) {
	const struct { const char* input; const char* hash; } vectors[] = {
		{"","e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
		{"abc","ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
		{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
		 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
		{"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
		 "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"},
	};
	for(unsigned v=0; v<sizeof vectors/sizeof vectors[0]; v++)
		for(unsigned mode=0; mode<3; mode++) {
			bi_sha256 sha; bi_sha256_init(&sha);
			size_t length=strlen(vectors[v].input), at=0;
			while(at<length) {
				size_t take=mode==0 ? length : mode==1 ? 1 : (at%67)+1;
				if(take>length-at) take=length-at;
				bi_sha256_update(&sha,vectors[v].input+at,take); at+=take;
			}
			unsigned char digest[32]; char hex[65];
			bi_sha256_final(&sha,digest); soak_provenance_hex(digest,sizeof digest,hex);
			assert(!strcmp(hex,vectors[v].hash));
		}
	puts("PASS soak provenance existing SHA empty/abc/padding/multiblock and streaming vectors UNIT");
}

static void soak_provenance_join(char* out, size_t capacity, const char* a, const char* b) {
	int n=snprintf(out,capacity,"%s/%s",a,b);
	assert(n>=0 && (size_t)n<capacity);
}

static void soak_provenance_text(const char* path, const void* bytes, size_t length) {
	FILE* file=fopen(path,"wb"); assert(file);
	assert(fwrite(bytes,1,length,file)==length && fclose(file)==0);
}

static void soak_provenance_add(struct soak_provenance_fixture* f, const char* relative,
	const void* bytes, size_t length) {
	char path[1024]; soak_provenance_join(path,sizeof path,f->save_dir,relative);
	for(char* p=path+strlen(f->save_dir)+1; *p; p++) if(*p=='/') {
		*p=0;
		if(SOAK_IDENTITY_MKDIR(path)) { struct stat st; assert(errno==EEXIST && !stat(path,&st) && S_ISDIR(st.st_mode)); }
		*p='/';
	}
	soak_provenance_text(path,bytes,length);
	char** grown=realloc(f->paths,(f->count+1)*sizeof(*f->paths)); assert(grown); f->paths=grown;
	f->paths[f->count]=malloc(strlen(relative)+1); assert(f->paths[f->count]);
	strcpy(f->paths[f->count++],relative);
}

static int soak_provenance_name_cmp(const void* a, const void* b) {
	const unsigned char* x=(const unsigned char*)*(const char* const*)a;
	const unsigned char* y=(const unsigned char*)*(const char* const*)b;
	for(; *x && *y; x++,y++) {
		unsigned cx=*x>='A' && *x<='Z' ? *x+32 : *x;
		unsigned cy=*y>='A' && *y<='Z' ? *y+32 : *y;
		if(cx!=cy) return cx<cy ? -1 : 1;
	}
	return (*x!=0)-(*y!=0);
}

static void soak_provenance_manifest(struct soak_provenance_fixture* f) {
	qsort(f->paths,f->count,sizeof(*f->paths),soak_provenance_name_cmp);
	FILE* file=fopen(f->manifest,"wb"); assert(file);
	char hex[1025]; soak_provenance_hex(f->leaf,strlen(f->leaf),hex);
	assert(fprintf(file,"CWSOAK_WORLD 1 %s %lld %s %u %u\n",SOAK_PROVENANCE_BUILD,
		(long long)f->seed,hex,f->actors,f->count)>0);
	for(unsigned actor=0; actor<f->actors; actor++) {
		char path[272], digest[65]; uint64_t size;
		snprintf(path,sizeof path,"%s.p%u.route",f->prefix,actor);
		soak_provenance_hash(path,digest,&size);
		assert(fprintf(file,"%u %s\n",actor,digest)>0);
	}
	for(unsigned i=0; i<f->count; i++) {
		char path[1024], digest[65]; uint64_t size;
		soak_provenance_join(path,sizeof path,f->save_dir,f->paths[i]);
		soak_provenance_hash(path,digest,&size);
		soak_provenance_hex(f->paths[i],strlen(f->paths[i]),hex);
		assert(fprintf(file,"%s %llu %s\n",hex,(unsigned long long)size,digest)>0);
	}
	assert(fclose(file)==0);
}

static void soak_provenance_fixture(struct soak_provenance_fixture* f, const char* leaf,
	unsigned actors, int64_t seed) {
	static unsigned serial;
	memset(f,0,sizeof(*f)); f->actors=actors; f->seed=seed;
	assert(strlen(leaf)<sizeof f->leaf); strcpy(f->leaf,leaf);
	snprintf(f->root,sizeof f->root,".test_soak_provenance_%ld_%u",TEST_FIXTURE_GETPID(),serial++);
	assert(SOAK_IDENTITY_MKDIR(f->root)==0); /* Never adopt a previous failed fixture. */
	soak_provenance_join(f->save_dir,sizeof f->save_dir,f->root,leaf);
	assert(SOAK_IDENTITY_MKDIR(f->save_dir)==0);
	soak_provenance_join(f->prefix,sizeof f->prefix,f->root,"route");
	snprintf(f->manifest,sizeof f->manifest,"%s.world",f->prefix);
	soak_provenance_add(f,"level.dat","",0);
	char primary[512]; soak_provenance_join(primary,sizeof primary,f->save_dir,"level.dat");
	soak_identity_write(primary,TAG_LONG,seed);
	for(unsigned actor=0; actor<actors; actor++) {
		char path[272], text[256];
		snprintf(path,sizeof path,"%s.p%u.route",f->prefix,actor);
		int n=snprintf(text,sizeof text,"CWSOAK_ROUTE 1 %s %lld %u 0 660 2\n24 71 24\n24 71 25\n",
			SOAK_PROVENANCE_BUILD,(long long)seed,actor);
		assert(n>0 && (size_t)n<sizeof text); soak_provenance_text(path,text,(size_t)n);
	}
}

/* Independent before/after snapshot of the ENTIRE owned fixture, including
 * companion, routes, backup payloads and link metadata. Never follow a link. */
static void soak_provenance_snapshot_tree(const char* path, bi_sha256* sha, unsigned depth) {
	assert(depth<=64);
	bi_sha256_update(sha,path,strlen(path)+1);
	struct stat st;
#ifdef _WIN32
	DWORD attrs=GetFileAttributesA(path); assert(attrs!=INVALID_FILE_ATTRIBUTES);
	if(attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
		unsigned char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]; DWORD used;
		HANDLE h=CreateFileA(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,
			OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,NULL);
		assert(h!=INVALID_HANDLE_VALUE);
		assert(DeviceIoControl(h,FSCTL_GET_REPARSE_POINT,NULL,0,data,sizeof data,&used,NULL));
		bi_sha256_update(sha,"L",1); bi_sha256_update(sha,data,used); assert(CloseHandle(h)); return;
	}
	assert(stat(path,&st)==0);
#else
	assert(lstat(path,&st)==0);
	if(S_ISLNK(st.st_mode)) {
		char target[1024]; ssize_t n=readlink(path,target,sizeof target); assert(n>=0 && (size_t)n<sizeof target);
		bi_sha256_update(sha,"L",1); bi_sha256_update(sha,target,(size_t)n); return;
	}
#endif
	if(S_ISREG(st.st_mode)) {
		char hash[65]; uint64_t size; soak_provenance_hash(path,hash,&size);
		bi_sha256_update(sha,"F",1); bi_sha256_update(sha,&size,sizeof size); bi_sha256_update(sha,hash,64); return;
	}
	if(!S_ISDIR(st.st_mode)) { bi_sha256_update(sha,"S",1); bi_sha256_update(sha,&st.st_mode,sizeof st.st_mode); return; }
	bi_sha256_update(sha,"D",1);
	DIR* dir=opendir(path); assert(dir); char** names=NULL; unsigned count=0; struct dirent* e;
	while((e=readdir(dir))) {
		if(!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
		char** grown=realloc(names,(count+1)*sizeof(*names)); assert(grown); names=grown;
		names[count]=malloc(strlen(e->d_name)+1); assert(names[count]); strcpy(names[count++],e->d_name);
	}
	assert(closedir(dir)==0);
	/* Snapshot order need only be stable, independently of manifest ordering. */
	for(unsigned i=0; i<count; i++) for(unsigned j=i+1; j<count; j++)
		if(strcmp(names[i],names[j])>0) { char* swap=names[i]; names[i]=names[j]; names[j]=swap; }
	for(unsigned i=0; i<count; i++) {
		char next[1024]; soak_provenance_join(next,sizeof next,path,names[i]);
		soak_provenance_snapshot_tree(next,sha,depth+1); free(names[i]);
	}
	free(names);
}

static void soak_provenance_expect_at(struct soak_provenance_fixture* f, const char* label,
	const char* world, const char* prefix, const char* build, int64_t seed,
	unsigned actors, const char* leaf, bool allowed) {
	bi_sha256 before_sha, after_sha; unsigned char before[32],after[32];
	bi_sha256_init(&before_sha); soak_provenance_snapshot_tree(f->root,&before_sha,0); bi_sha256_final(&before_sha,before);
	enum soak_world_identity result=soak_world_provenance_check(world,prefix,build,seed,actors,leaf);
	bi_sha256_init(&after_sha); soak_provenance_snapshot_tree(f->root,&after_sha,0); bi_sha256_final(&after_sha,after);
	if((result==SOAK_WORLD_MATCH)!=allowed || memcmp(before,after,sizeof before))
		fprintf(stderr,"provenance UNIT case=%s expected_match=%d result=%u snapshot_unchanged=%d\n",
			label,allowed,(unsigned)result,!memcmp(before,after,sizeof before));
	assert(memcmp(before,after,sizeof before)==0 && "admission must not change any fixture bytes or names");
	assert((result==SOAK_WORLD_MATCH)==allowed);
}

static void soak_provenance_expect(struct soak_provenance_fixture* f, const char* label, bool allowed) {
	soak_provenance_expect_at(f,label,f->save_dir,f->prefix,SOAK_PROVENANCE_BUILD,f->seed,f->actors,f->leaf,allowed);
}

static char* soak_provenance_read(const char* path, size_t* size) {
	FILE* file=fopen(path,"rb"); assert(file);
	assert(fseek(file,0,SEEK_END)==0); long n=ftell(file); assert(n>=0);
	assert(fseek(file,0,SEEK_SET)==0); char* bytes=malloc((size_t)n+1); assert(bytes);
	assert(fread(bytes,1,(size_t)n,file)==(size_t)n && fclose(file)==0);
	bytes[n]=0; *size=(size_t)n; return bytes;
}

static void soak_provenance_replace(struct soak_provenance_fixture* f, const char* original,
	const char* needle, const char* replacement) {
	const char* at=strstr(original,needle); assert(at);
	size_t prefix=(size_t)(at-original), suffix=strlen(at+strlen(needle));
	FILE* file=fopen(f->manifest,"wb"); assert(file);
	assert(fwrite(original,1,prefix,file)==prefix);
	assert(fwrite(replacement,1,strlen(replacement),file)==strlen(replacement));
	assert(fwrite(at+strlen(needle),1,suffix,file)==suffix && fclose(file)==0);
}

static void soak_provenance_cleanup(struct soak_provenance_fixture* f) {
	for(unsigned i=0; i<f->count; i++) free(f->paths[i]); free(f->paths);
	test_fixture_dir_cleanup(f->root);
	struct stat st; assert(stat(f->root,&st)!=0 && errno==ENOENT);
}

static void soak_provenance_flip(const char* path) {
	FILE* file=fopen(path,"r+b"); assert(file);
	int first=fgetc(file); assert(first!=EOF && fseek(file,0,SEEK_SET)==0);
	assert(fputc(first^0x80,file)!=EOF && fclose(file)==0);
}

static void test_soak_world_provenance_bindings_and_payloads(void) {
	struct soak_provenance_fixture f;
	soak_provenance_fixture(&f,"natural",2,12345);
	const struct { const char* path; const char* bytes; } payloads[] = {
		{"level.dat_old","backup seed metadata"},
		{"region/r.0.0.mcr","Overworld geometry plus chest/furnace TE bytes"},
		{"DIM-1/region/r.-1.2.mcr","Nether geometry plus spawner TE bytes"},
		{"players/guest.dat","guest position, inventory and health"},
		{"data/map_7.dat","map center, dimension and pixels"},
		{"CWSOAK_OWNED_CLONE","owned-clone marker is sealed payload too"},
		{"alpha/z.dat","directory walk order differs from global path sort"},
		{"alpha.dat","this sorts before alpha/z.dat"},
	};
	for(unsigned i=0; i<sizeof payloads/sizeof payloads[0]; i++)
		soak_provenance_add(&f,payloads[i].path,payloads[i].bytes,strlen(payloads[i].bytes));
	char primary[512],backup[512];
	soak_provenance_join(primary,sizeof primary,f.save_dir,"level.dat");
	soak_provenance_join(backup,sizeof backup,f.save_dir,"level.dat_old");
	soak_identity_write(backup,TAG_LONG,f.seed);
	soak_provenance_manifest(&f);
	soak_provenance_expect(&f,"complete both-dimension/backup/guest/sidecar/marker set",true);
	soak_provenance_expect_at(&f,"wrong build",f.save_dir,f.prefix,"wrong_build",f.seed,2,f.leaf,false);
	soak_provenance_expect_at(&f,"wrong seed",f.save_dir,f.prefix,SOAK_PROVENANCE_BUILD,f.seed+1,2,f.leaf,false);
	soak_provenance_expect_at(&f,"wrong selected directory",f.save_dir,f.prefix,SOAK_PROVENANCE_BUILD,f.seed,2,"other",false);
	soak_provenance_expect_at(&f,"wrong actor count",f.save_dir,f.prefix,SOAK_PROVENANCE_BUILD,f.seed,1,f.leaf,false);
	soak_provenance_expect_at(&f,"zero actors",f.save_dir,f.prefix,SOAK_PROVENANCE_BUILD,f.seed,0,f.leaf,false);
	soak_provenance_expect_at(&f,"too many actors",f.save_dir,f.prefix,SOAK_PROVENANCE_BUILD,f.seed,3,f.leaf,false);
	for(unsigned i=0; i<f.count; i++) {
		char path[1024]; soak_provenance_join(path,sizeof path,f.save_dir,f.paths[i]);
		soak_provenance_flip(path);
		soak_provenance_expect(&f,f.paths[i],false); /* Each payload class, same byte size. */
		soak_provenance_flip(path);
	}
	/* Model the old/debug-flat identity hole with opaque region bytes, without
	 * claiming generated-flat geometry proof: healthy same-seed NBT alone
	 * cannot identify saved terrain; the complete payload binding must reject. */
	assert(soak_world_seed_check(primary,f.seed)==SOAK_WORLD_MATCH);
	char region[512]; soak_provenance_join(region,sizeof region,f.save_dir,"region/r.0.0.mcr");
	soak_provenance_flip(region);
	assert(soak_world_seed_check(primary,f.seed)==SOAK_WORLD_MATCH);
	soak_provenance_expect(&f,"same-seed arbitrary saved payload substitution",false);
	soak_provenance_flip(region);
	for(unsigned actor=0; actor<2; actor++) {
		char route[272]; snprintf(route,sizeof route,"%s.p%u.route",f.prefix,actor);
		soak_provenance_flip(route); soak_provenance_expect(&f,"changed actor route",false); soak_provenance_flip(route);
	}
	char held[512]; soak_provenance_join(held,sizeof held,f.root,"held-primary");
	assert(rename(primary,held)==0);
	soak_provenance_expect(&f,"missing primary with healthy backup never promotes",false);
	assert(rename(held,primary)==0);
	char extra[512]; soak_provenance_join(extra,sizeof extra,f.save_dir,"extra-sidecar");
	soak_provenance_text(extra,"extra",5); soak_provenance_expect(&f,"extra regular file",false); assert(remove(extra)==0);
	assert(rename(f.manifest,held)==0);
	soak_provenance_expect(&f,"missing companion",false); assert(rename(held,f.manifest)==0);
	char route[272]; snprintf(route,sizeof route,"%s.p1.route",f.prefix);
	assert(rename(route,held)==0);
	soak_provenance_expect(&f,"missing guest route",false); assert(rename(held,route)==0);
	soak_provenance_expect(&f,"all restored payloads",true);
	soak_provenance_cleanup(&f);
	/* A fresh-empty receipt's runtime representation is one real level.dat;
	 * only the offline emitter is authorized to establish its natural chain. */
	soak_provenance_fixture(&f,"fresh",1,INT64_MIN);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"fresh one-file signed seed minimum",true);
	soak_provenance_cleanup(&f);
	char longest_leaf[64]; memset(longest_leaf,'n',63); longest_leaf[63]=0;
	soak_provenance_fixture(&f,longest_leaf,1,INT64_MAX);
	char empty_dir[512]; soak_provenance_join(empty_dir,sizeof empty_dir,f.save_dir,"empty"); assert(SOAK_IDENTITY_MKDIR(empty_dir)==0);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"63-byte leaf/maximum seed/empty directory",true);
	soak_provenance_cleanup(&f);
	puts("PASS world provenance complete payload/actor/build/seed/directory bindings preserve bytes UNIT");
}

static void test_soak_world_provenance_parser(void) {
	struct soak_provenance_fixture f; soak_provenance_fixture(&f,"natural",2,12345);
	soak_provenance_add(&f,"alpha.dat","one",3);
	soak_provenance_add(&f,"alpha/z.dat","two",3);
	soak_provenance_manifest(&f);
	size_t size; char* good=soak_provenance_read(f.manifest,&size);
	char old_header[256], normal_count[16];
	snprintf(normal_count,sizeof normal_count,"%u",f.count);
	snprintf(old_header,sizeof old_header,"CWSOAK_WORLD 1 %s 12345 6e61747572616c 2 %u\n",SOAK_PROVENANCE_BUILD,f.count);
	const struct { const char* version; const char* seed; const char* leaf; const char* actors; const char* count; } headers[] = {
		{"2","12345","6e61747572616c","2",NULL},
		{"1","9223372036854775808","6e61747572616c","2",NULL},
		{"1","-9223372036854775809","6e61747572616c","2",NULL},
		{"1","+3e20","6e61747572616c","2",NULL},
		{"1","12345","6E61747572616c","2",NULL}, /* Noncanonical uppercase hex. */
		{"1","12345","6e6","2",NULL},
		{"1","12345","00","2",NULL},
		{"1","12345","2e2e","2",NULL},
		{"1","12345","6e2f61","2",NULL},
		{"1","12345","6e5c61","2",NULL},
		{"1","12345","6e61747572616c","0",NULL},
		{"1","12345","6e61747572616c","3",NULL},
		{"1","12345","6e61747572616c","4294967296",NULL},
		{"1","12345","6e61747572616c","2","0"},
		{"1","12345","6e61747572616c","2","4097"},
		{"1","12345","6e61747572616c","2","18446744073709551616"},
	};
	for(unsigned i=0; i<sizeof headers/sizeof headers[0]; i++) {
		char header[512]; snprintf(header,sizeof header,"CWSOAK_WORLD %s %s %s %s %s %s\n",
			headers[i].version,SOAK_PROVENANCE_BUILD,headers[i].seed,headers[i].leaf,headers[i].actors,
			headers[i].count ? headers[i].count : normal_count);
		soak_provenance_replace(&f,good,old_header,header); soak_provenance_expect(&f,"malformed/overflow header",false);
	}
	char leaf64[65],leaf_hex[129],header[512]; memset(leaf64,'n',64); leaf64[64]=0;
	soak_provenance_hex(leaf64,64,leaf_hex);
	snprintf(header,sizeof header,"CWSOAK_WORLD 1 %s 12345 %s 2 %u\n",SOAK_PROVENANCE_BUILD,leaf_hex,f.count);
	soak_provenance_replace(&f,good,old_header,header); soak_provenance_expect(&f,"64-byte decoded leaf",false);
	soak_provenance_replace(&f,good,"CWSOAK_WORLD","WRONG_MAGIC"); soak_provenance_expect(&f,"bad magic",false);
	/* Trusted fixture parsing is independent of the runtime parser under test. */
	const char* actor0=strchr(good,'\n')+1;
	const char* actor1=strchr(actor0,'\n')+1;
	const char* rows=strchr(actor1,'\n')+1;
	const char* row1=strchr(rows,'\n')+1;
	const char* row2=strchr(row1,'\n')+1;
	char first[1200],second[1200],pair[2400],swapped[2400],actors[256],swapped_actors[256];
	size_t n0=(size_t)(row1-rows),n1=(size_t)(row2-row1),a0=(size_t)(actor1-actor0),a1=(size_t)(rows-actor1);
	assert(n0<sizeof first && n1<sizeof second && a0+a1<sizeof actors);
	memcpy(first,rows,n0); first[n0]=0; memcpy(second,row1,n1); second[n1]=0;
	snprintf(pair,sizeof pair,"%s%s",first,second); snprintf(swapped,sizeof swapped,"%s%s",second,first);
	soak_provenance_replace(&f,good,pair,swapped); soak_provenance_expect(&f,"out-of-order decoded paths",false);
	soak_provenance_replace(&f,good,second,first); soak_provenance_expect(&f,"duplicate decoded paths",false);
	soak_provenance_replace(&f,good,first,""); soak_provenance_expect(&f,"missing declared record",false);
	memcpy(actors,actor0,a0+a1); actors[a0+a1]=0;
	memcpy(swapped_actors,actor1,a1); memcpy(swapped_actors+a1,actor0,a0); swapped_actors[a0+a1]=0;
	soak_provenance_replace(&f,good,actors,swapped_actors); soak_provenance_expect(&f,"actor order",false);
	char route0[128]; memcpy(route0,actor0,a0); route0[a0]=0;
	char bad_route[128]; strcpy(bad_route,route0); bad_route[0]='1';
	soak_provenance_replace(&f,good,route0,bad_route); soak_provenance_expect(&f,"actor index duplicate",false);
	strcpy(bad_route,route0); bad_route[2]='g';
	soak_provenance_replace(&f,good,route0,bad_route); soak_provenance_expect(&f,"invalid route digest",false);
	char relative[1025],hash[65]; unsigned long long bytes;
	assert(sscanf(first,"%1024s %llu %64s",relative,&bytes,hash)==3);
	const char* bad_sizes[]={"-1","+3e20","18446744073709551616","18446744073709551615"};
	for(unsigned i=0; i<sizeof bad_sizes/sizeof bad_sizes[0]; i++) {
		char record[1200]; snprintf(record,sizeof record,"%s %s %s\n",relative,bad_sizes[i],hash);
		soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"invalid/overflow/wrong size",false);
	}
	const char* invalid_paths[]={"../level.dat","/level.dat","alpha//z.dat","./alpha.dat",
		"alpha/../alpha.dat","alpha\\z.dat","alpha:stream","alpha.dat.","CON.dat","aux/z.dat",
		"alpha/","Alpha.dat","ALPHA/z.dat","alpha\x01.dat","\xc3\xa9.dat"};
	for(unsigned i=0; i<sizeof invalid_paths/sizeof invalid_paths[0]; i++) {
		char encoded[1025],record[1200]; soak_provenance_hex(invalid_paths[i],strlen(invalid_paths[i]),encoded);
		snprintf(record,sizeof record,"%s %llu %s\n",encoded,bytes,hash);
		soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"unsafe/nonportable/case-aliased relative path",false);
	}
	char too_long[513],encoded[1025],record[1200]; memset(too_long,'a',512); too_long[512]=0;
	soak_provenance_hex(too_long,512,encoded);
	snprintf(record,sizeof record,"%s %llu %s\n",encoded,bytes,hash);
	soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"512-byte decoded path",false);
	snprintf(record,sizeof record,"00 %llu %s\n",bytes,hash);
	soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"NUL decoded relative path",false);
	snprintf(record,sizeof record,"%s %llu g%s\n",relative,bytes,hash+1);
	soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"bad payload digest",false);
	snprintf(record,sizeof record,"%s %llu %.63s\n",relative,bytes,hash);
	soak_provenance_replace(&f,good,first,record); soak_provenance_expect(&f,"short payload digest",false);
	/* Truncate actual digest text, not merely its optional final newline. */
	soak_provenance_text(f.manifest,good,size-3); soak_provenance_expect(&f,"truncated final digest",false);
	soak_provenance_text(f.manifest,good,size);
	FILE* file=fopen(f.manifest,"ab"); assert(file); assert(fputs("\n \t\r",file)>=0 && fclose(file)==0);
	soak_provenance_expect(&f,"trailing whitespace",true);
	file=fopen(f.manifest,"ab"); assert(file); assert(fputc(0,file)!=EOF && fclose(file)==0);
	soak_provenance_expect(&f,"embedded raw NUL is not trailing whitespace",false);
	soak_provenance_text(f.manifest,good,size);
	file=fopen(f.manifest,"ab"); assert(file); assert(fputs("unexpected",file)>=0 && fclose(file)==0);
	soak_provenance_expect(&f,"trailing non-whitespace",false);
	free(good); soak_provenance_cleanup(&f);
	puts("PASS world provenance parser malformed/overflow/path/order/route/trailing refusals preserve bytes UNIT");
}

static void test_soak_world_provenance_bounds(void) {
	/* Isolate the decoded relative-path limit without requiring the host OS
	 * to create a511-byte path. Components themselves remain portable/short. */
	char path_limit[513]; size_t at=0;
	for(unsigned part=0; part<16; part++) {
		if(part) path_limit[at++]='/';
		memset(path_limit+at,'a',31); at+=31;
	}
	assert(at==511); path_limit[at]=0; assert(soak_world_relative(path_limit));
	path_limit[at++]='a'; path_limit[at]=0; assert(!soak_world_relative(path_limit));
	struct soak_provenance_fixture f; soak_provenance_fixture(&f,"natural",1,12345);
	soak_provenance_manifest(&f);
	const size_t limit=8u*1024u*1024u;
	FILE* file=fopen(f.manifest,"ab"); assert(file);
	assert(fseek(file,0,SEEK_END)==0);
	long initial=ftell(file); assert(initial>=0 && (size_t)initial<limit);
	char spaces[8192]; memset(spaces,' ',sizeof spaces);
	for(size_t at=(size_t)initial; at<limit;) {
		size_t n=limit-at<sizeof spaces ? limit-at : sizeof spaces;
		assert(fwrite(spaces,1,n,file)==n); at+=n;
	}
	assert(fclose(file)==0);
	soak_provenance_expect(&f,"exact8MiB companion with trailing whitespace",true);
	file=fopen(f.manifest,"ab"); assert(file); assert(fputc(' ',file)!=EOF && fclose(file)==0);
	soak_provenance_expect(&f,"8MiB plus1byte companion",false);
	soak_provenance_cleanup(&f);

	soak_provenance_fixture(&f,"natural",1,12345);
	/* Balanced directories keep exact-component lookups bounded in practice,
	 * while exercising every record at the real4096-file admission boundary. */
	for(unsigned i=0; i<4095; i++) {
		char relative[64]; snprintf(relative,sizeof relative,"b%02u/f%02u.bin",i/64,i%64);
		soak_provenance_add(&f,relative,"",0);
	}
	assert(f.count==4096); soak_provenance_manifest(&f);
	soak_provenance_expect(&f,"exact4096 actual regular files",true);
	soak_provenance_add(&f,"b63/f63.bin","",0); assert(f.count==4097);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"4097 actual and declared files",false);
	soak_provenance_cleanup(&f);

	soak_provenance_fixture(&f,"natural",1,12345);
	char relative[128]="";
	for(unsigned i=0; i<32; i++) strcat(relative,"d/");
	strcat(relative,"deep.dat"); soak_provenance_add(&f,relative,"deep",4);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"exact32 directory levels",true);
	relative[0]=0; for(unsigned i=0; i<33; i++) strcat(relative,"d/");
	strcat(relative,"too-deep.dat"); soak_provenance_add(&f,relative,"deep",4);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"33 directory levels",false);
	/* The shared fixture cleanup deliberately stops at16 levels. Remove these
	 * explicitly owned deep files/directories from the bottom before using it. */
	for(unsigned i=0; i<f.count; i++) if(strchr(f.paths[i],'/')) {
		char path[512]; soak_provenance_join(path,sizeof path,f.save_dir,f.paths[i]); assert(remove(path)==0);
	}
	char deepest[512]; soak_provenance_join(deepest,sizeof deepest,f.save_dir,relative);
	char* slash=strrchr(deepest,'/'); assert(slash); *slash=0;
	while(strlen(deepest)>strlen(f.save_dir)) {
		assert(TEST_FIXTURE_RMDIR(deepest)==0); slash=strrchr(deepest,'/'); assert(slash); *slash=0;
	}
	soak_provenance_cleanup(&f);

	soak_provenance_fixture(&f,"natural",1,12345); soak_provenance_manifest(&f);
	/*64 group directories +8128 empty children +level.dat =8193 actual entries.
	 * No other gate is exceeded: one file, two levels, portable short names. */
	for(unsigned group=0; group<64; group++) {
		char parent[512],name[64]; snprintf(name,sizeof name,"entry%02u",group);
		soak_provenance_join(parent,sizeof parent,f.save_dir,name); assert(SOAK_IDENTITY_MKDIR(parent)==0);
		for(unsigned child=0; child<127; child++) {
			char path[512]; snprintf(name,sizeof name,"empty%03u",child);
			soak_provenance_join(path,sizeof path,parent,name); assert(SOAK_IDENTITY_MKDIR(path)==0);
		}
	}
	soak_provenance_expect(&f,"8193 visited actual entries",false);
	soak_provenance_cleanup(&f);
	puts("PASS world provenance8MiB/4096files/32depth/8192entries boundary admission/refusal UNIT");
}

static void soak_provenance_directory_link(const char* alias, const char* target) {
#ifdef _WIN32
	/* A directory junction needs no symlink privilege. Set a mount-point
	 * reparse buffer directly; do not invoke a shell or depend on DeveloperMode. */
	WCHAR relative[512],absolute[512]; size_t length=strlen(target); assert(length<512);
	for(size_t i=0; i<=length; i++) relative[i]=(unsigned char)target[i];
	DWORD used=GetFullPathNameW(relative,512,absolute,NULL); assert(used && used<512);
	assert(2*used+6<=1024); /* Substitute and print names both fit the buffer. */
	for(DWORD i=0; i<used; i++) if(absolute[i]=='/') absolute[i]='\\';
	struct {
		DWORD tag; WORD length,reserved,sub_offset,sub_length,print_offset,print_length;
		WCHAR path[1024];
	} data={0};
	data.tag=IO_REPARSE_TAG_MOUNT_POINT;
	data.path[0]='\\'; data.path[1]='?'; data.path[2]='?'; data.path[3]='\\';
	memcpy(data.path+4,absolute,(used+1)*sizeof(WCHAR));
	unsigned sub_chars=used+4,print_at=sub_chars+1;
	memcpy(data.path+print_at,absolute,(used+1)*sizeof(WCHAR));
	data.sub_length=(WORD)(sub_chars*sizeof(WCHAR));
	data.print_offset=(WORD)(print_at*sizeof(WCHAR)); data.print_length=(WORD)(used*sizeof(WCHAR));
	data.length=(WORD)(8+(print_at+used+1)*sizeof(WCHAR));
	assert(CreateDirectoryA(alias,NULL));
	HANDLE h=CreateFileA(alias,GENERIC_WRITE,0,NULL,OPEN_EXISTING,
		FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,NULL);
	assert(h!=INVALID_HANDLE_VALUE);
	BOOL linked=DeviceIoControl(h,FSCTL_SET_REPARSE_POINT,&data,8+data.length,NULL,0,&used,NULL);
	if(!linked) fprintf(stderr,"junction fixture setup failed: %lu\n",GetLastError());
	assert(linked && CloseHandle(h));
#else
	char cwd[512],absolute[1024]; assert(getcwd(cwd,sizeof cwd));
	soak_provenance_join(absolute,sizeof absolute,cwd,target); assert(symlink(absolute,alias)==0);
#endif
}

static void soak_provenance_unlink_directory(const char* alias) {
#ifdef _WIN32
	assert(RemoveDirectoryA(alias));
#else
	assert(unlink(alias)==0);
#endif
}

static void test_soak_world_provenance_aliases(void) {
	struct soak_provenance_fixture f; soak_provenance_fixture(&f,"natural",1,12345);
	soak_provenance_add(&f,"A/x","same",4); soak_provenance_add(&f,"A/y","same",4);
	soak_provenance_manifest(&f); soak_provenance_expect(&f,"exact component spelling",true);
	size_t size; char* good=soak_provenance_read(f.manifest,&size);
	soak_provenance_replace(&f,good,"412f79 ","612f79 ");
	soak_provenance_expect(&f,"directory case alias A/x versus a/y",false);
	soak_provenance_replace(&f,good,"412f79 ","612f78 ");
	soak_provenance_expect(&f,"casefold duplicate files A/x versus a/x",false);
	soak_provenance_text(f.manifest,good,size); free(good);
#ifndef _WIN32
	char lower[512]; soak_provenance_join(lower,sizeof lower,f.save_dir,"a"); assert(SOAK_IDENTITY_MKDIR(lower)==0);
	soak_provenance_expect(&f,"actual empty directory case alias",false); assert(rmdir(lower)==0);
	char special[512]; soak_provenance_join(special,sizeof special,f.save_dir,"fifo"); assert(mkfifo(special,0600)==0);
	soak_provenance_expect(&f,"special file is never hashed as payload",false); assert(unlink(special)==0);
#endif
	char alias[512],target[512]; soak_provenance_join(alias,sizeof alias,f.root,"hardlink");
	for(unsigned i=0; i<3; i++) {
		if(i==0) soak_provenance_join(target,sizeof target,f.save_dir,"level.dat");
		else if(i==1) snprintf(target,sizeof target,"%s",f.manifest);
		else snprintf(target,sizeof target,"%s.p0.route",f.prefix);
#ifdef _WIN32
		assert(CreateHardLinkA(alias,target,NULL));
#else
		assert(link(target,alias)==0);
#endif
		soak_provenance_expect(&f,"payload/companion/route hardlink",false); assert(remove(alias)==0);
	}
	soak_provenance_join(alias,sizeof alias,f.root,"ancestor");
	soak_provenance_directory_link(alias,f.root);
	char aliased_world[768],aliased_prefix[768];
	soak_provenance_join(aliased_world,sizeof aliased_world,alias,f.leaf);
	soak_provenance_join(aliased_prefix,sizeof aliased_prefix,alias,"route");
	soak_provenance_expect_at(&f,"world ancestor junction",aliased_world,f.prefix,
		SOAK_PROVENANCE_BUILD,f.seed,1,f.leaf,false);
	soak_provenance_expect_at(&f,"companion/route ancestor junction",f.save_dir,aliased_prefix,
		SOAK_PROVENANCE_BUILD,f.seed,1,f.leaf,false);
	soak_provenance_unlink_directory(alias);
	soak_provenance_join(target,sizeof target,f.root,"empty-external"); assert(SOAK_IDENTITY_MKDIR(target)==0);
	soak_provenance_join(alias,sizeof alias,f.save_dir,"empty-alias");
	soak_provenance_directory_link(alias,target);
	soak_provenance_expect(&f,"empty descendant junction cannot hide behind equal file count",false);
	soak_provenance_unlink_directory(alias);
	soak_provenance_expect(&f,"restored unlinked fixture",true);
	/* A companion is a sibling artifact, never save payload. This malformed
	 * placement must refuse without deleting any of the extra owned files. */
	char nested_prefix[512],nested_manifest[544],nested_route[544],route[272];
	soak_provenance_join(nested_prefix,sizeof nested_prefix,f.save_dir,"nested");
	snprintf(nested_manifest,sizeof nested_manifest,"%s.world",nested_prefix);
	snprintf(nested_route,sizeof nested_route,"%s.p0.route",nested_prefix);
	good=soak_provenance_read(f.manifest,&size); soak_provenance_text(nested_manifest,good,size); free(good);
	snprintf(route,sizeof route,"%s.p0.route",f.prefix);
	good=soak_provenance_read(route,&size); soak_provenance_text(nested_route,good,size); free(good);
	soak_provenance_expect_at(&f,"companion inside save tree",f.save_dir,nested_prefix,
		SOAK_PROVENANCE_BUILD,f.seed,1,f.leaf,false);
	assert(remove(nested_manifest)==0 && remove(nested_route)==0);
	soak_provenance_cleanup(&f);
	puts("PASS world provenance exact-case/ancestor/descendant/hardlink/type refusals preserve bytes UNIT");
}


static void test_soak_walker_does_not_curve(void) {
 struct hw_run_config cfg; char err[128];
 char* args[]={"t","--cw-tel-host","pull","--cw-profile","far_walk_6m","--cw-soak-minutes","30"};
 assert(hw_run_parse_args(&cfg,7,args,err,sizeof err));
 reset_gstate();
 gstate.players[0].current_screen = &screen_ingame;
 gstate.autopilot.active = true;
 gstate.autopilot.mode = 2;
 for(int i=0;i<1000;i++) autopilot_tick();
 assert(fabsf(gstate.autopilot.yaw)<0.001F);
 hw_run_config_init(&cfg);
 reset_gstate();
 gstate.players[0].current_screen = &screen_ingame;
 gstate.autopilot.active = true;
 gstate.autopilot.mode = 0;
 for(int i=0;i<1000;i++) autopilot_tick();
 assert(fabsf(gstate.autopilot.yaw-5.0F)<0.001F);
 puts("PASS soak fixed heading through1000 real autopilot ticks; default curve preserved");
}

/* Optional CLI replay of captured GENERATED geometry. No flat fallback, world
 * generation, server, mesher or renderer runs here. Only the initial pose is
 * installed from the route's admitted start; every later move uses real input
 * and collision. This proof does not cover metadata/light/entities absent from
 * CWSOAK1, runtime population order, Broadway speed, or a real portal transfer. */
struct soak_generated_capture {
	FILE* file;
	int x0, z0, x1, z1, dimension;
	int64_t seed;
	unsigned chunks, loaded, evicted;
};

static bool soak_capture_u32(FILE* file, uint32_t* out) {
	unsigned char b[4];
	if(fread(b, 1, 4, file) != 4) return false;
	*out = (uint32_t)b[0] | (uint32_t)b[1]<<8 | (uint32_t)b[2]<<16 | (uint32_t)b[3]<<24;
	return true;
}

static bool soak_capture_open(struct soak_generated_capture* capture, const char* path,
	int64_t expected) {
	memset(capture, 0, sizeof(*capture));
	capture->file = fopen(path, "rb");
	if(!capture->file) return false;
	char magic[8];
	uint32_t low, high, dim, x0, z0, x1, z1, count;
	if(fread(magic, 1, 8, capture->file) != 8 || memcmp(magic, "CWSOAK1\0", 8)
	   || !soak_capture_u32(capture->file, &low) || !soak_capture_u32(capture->file, &high)
	   || !soak_capture_u32(capture->file, &dim) || !soak_capture_u32(capture->file, &x0)
	   || !soak_capture_u32(capture->file, &z0) || !soak_capture_u32(capture->file, &x1)
	   || !soak_capture_u32(capture->file, &z1) || !soak_capture_u32(capture->file, &count)) return false;
	uint64_t seed_bits = (uint64_t)low | (uint64_t)high<<32;
	memcpy(&capture->seed, &seed_bits, sizeof seed_bits);
	capture->dimension = (int32_t)dim;
	capture->x0 = (int32_t)x0; capture->z0 = (int32_t)z0;
	capture->x1 = (int32_t)x1; capture->z1 = (int32_t)z1;
	capture->chunks = count;
	/* Match the exporter admission bound, with all records actually present.
	 * Dimension identity comes from the capture, never from coordinates. */
	int64_t nx = (int64_t)capture->x1-capture->x0+1;
	int64_t nz = (int64_t)capture->z1-capture->z0+1;
	if(capture->seed != expected || (capture->dimension != 0 && capture->dimension != -1) || nx <= 0 || nz <= 0
	   || count == 0 || count > 16384 || nx > 16384 || nz > 16384 || nx*nz != count
	   || fseek(capture->file, 0, SEEK_END)) return false;
	return ftell(capture->file) == 40L+(long)count*33032L;
}

static void soak_capture_fixture_u32(FILE* file, uint32_t value) {
	unsigned char bytes[4] = {value, value>>8, value>>16, value>>24};
	assert(fwrite(bytes, 1, sizeof bytes, file) == sizeof bytes);
}

static void soak_capture_sparse_fixture(const char* path, unsigned nx, unsigned nz,
	unsigned count, int size_delta) {
	FILE* file = fopen(path, "w+b");
	assert(file);
#ifdef _WIN32
	/* Explicitly sparse: seeking541MB must not allocate/write541MB of zeros. */
	DWORD returned;
	BOOL sparse = DeviceIoControl((HANDLE)_get_osfhandle(_fileno(file)),
		FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &returned, NULL);
	if(!sparse) fprintf(stderr, "capture fixture sparse-file support failed: %lu\n", GetLastError());
	assert(sparse);
#endif
	assert(fwrite("CWSOAK1\0", 1, 8, file) == 8);
	soak_capture_fixture_u32(file, 42);
	soak_capture_fixture_u32(file, 0);
	soak_capture_fixture_u32(file, 0);
	soak_capture_fixture_u32(file, (uint32_t)-12);
	soak_capture_fixture_u32(file, (uint32_t)-13);
	soak_capture_fixture_u32(file, (uint32_t)(-12+(int)nx-1));
	soak_capture_fixture_u32(file, (uint32_t)(-13+(int)nz-1));
	soak_capture_fixture_u32(file, count);
	int64_t length = 40+(int64_t)count*33032+size_delta;
	assert(length >= 40 && length <= LONG_MAX);
	assert(fseek(file, (long)length-1, SEEK_SET) == 0);
	assert(fputc(0, file) != EOF);
	assert(fclose(file) == 0);
}

static void test_soak_generated_capture_admission(void) {
	/* Header/size admission only: sparse record bytes are intentionally not
	 * legal terrain or record-order proof. Actual streaming still checks each
	 * record coordinate before loading its bytes into the3x3 client world. */
	const struct { unsigned nx, nz, count; int size_delta; bool allowed; } cases[] = {
		{1,4097,4097,0,true},
		{128,128,16384,0,true},
		{1,16384,16384,0,true},
		{16384,1,16384,0,true},
		{1,16385,16385,0,false},
		{129,128,16384,0,false},
		{128,128,16384,-1,false},
		{128,128,16384,1,false},
	};
	char path[256];
	test_fixture_dir("test_soak_capture_admission.tmp", path, sizeof path);
	for(unsigned i=0; i<sizeof cases/sizeof cases[0]; i++) {
		soak_capture_sparse_fixture(path, cases[i].nx, cases[i].nz,
			cases[i].count, cases[i].size_delta);
		struct soak_generated_capture capture;
		assert(soak_capture_open(&capture, path, 42) == cases[i].allowed);
		assert(capture.file && fclose(capture.file) == 0);
		assert(!soak_capture_open(&capture, path, 43));
		assert(capture.file && fclose(capture.file) == 0);
		assert(remove(path) == 0);
	}
	puts("PASS generated capture sparse header/size admission through16384 chunks UNIT");
}

static bool soak_capture_section(struct soak_generated_capture* capture, int cx, int cz) {
	if(cx < capture->x0 || cx > capture->x1 || cz < capture->z0 || cz > capture->z1) {
		fprintf(stderr, "[generated_walk] missing captured column=%d,%d\n", cx, cz);
		return false;
	}
	if(world_find_chunk(&gstate.world, cx*16, 70, cz*16)) return true;
	long index = (long)(cx-capture->x0)*(capture->z1-capture->z0+1)+(cz-capture->z0);
	if(fseek(capture->file, 40L+index*33032L, SEEK_SET)) return false;
	uint32_t actual_x, actual_z;
	static uint8_t ids[32768], biomes[256], nibble[16384], heights[256];
	if(!soak_capture_u32(capture->file, &actual_x) || !soak_capture_u32(capture->file, &actual_z)
	   || (int32_t)actual_x != cx || (int32_t)actual_z != cz
	   || fread(ids, 1, sizeof ids, capture->file) != sizeof ids
	   || fread(biomes, 1, sizeof biomes, capture->file) != sizeof biomes) return false;
	if(!world_build_full_section(&gstate.world, cx*16, cz*16, ids, nibble,
		nibble, nibble, heights, heights, heights)) return false;
	capture->loaded++;
	return true;
}

static bool soak_generated_radial_stall(uint32_t now, float radius,
	uint32_t* progress_ms, float* progress_radius) {
	/* An overdue sample fails even when that same sample finally moves1block.
	 * Check the interval before crediting its progress, as the Python judge does. */
	if(now-*progress_ms > 60000u) return true;
	if(radius >= *progress_radius+1) { *progress_radius=radius; *progress_ms=now; }
	return false;
}

static void test_soak_generated_radial_stall_boundary(void) {
	uint32_t ms = 0;
	float radius = 0;
	assert(!soak_generated_radial_stall(60000, 0.99F, &ms, &radius));
	assert(ms == 0 && radius == 0);
	assert(soak_generated_radial_stall(60050, 1, &ms, &radius));
	assert(ms == 0 && radius == 0 && "late progress must not erase an overdue stall");
	assert(!soak_generated_radial_stall(60000, 1, &ms, &radius));
	assert(ms == 60000 && radius == 1 && "exact60s progress is within the declared limit");
	assert(!soak_generated_radial_stall(120000, 1.99F, &ms, &radius));
	assert(soak_generated_radial_stall(120050, 2, &ms, &radius));
	assert(ms == 60000 && radius == 1);
	puts("PASS generated radial stall checks overdue interval before late progress UNIT");
}

static void soak_generated_body_trace(const char* event, unsigned actor, int dimension,
	uint32_t now, const struct entity* e, float radius, unsigned measured_calls,
	unsigned terminal_calls) {
	/* Test-only observation. A pre-physics terrain refusal can occur at the
	 * next attempted time; physics_observed_ms identifies the actual body age. */
	struct autopilot_soak_status status = {0};
	bool available = autopilot_soak_get_status(actor, &status);
	printf("{\"event\":\"%s\",\"test_only\":true,\"actor\":%u,\"dimension\":%d,\"observed_ms\":%u,\"physics_observed_ms\":%u,\"physics_calls\":%u,\"measured_physics_calls\":%u,\"terminal_physics_calls\":%u,\"x\":%.6f,\"y\":%.6f,\"z\":%.6f,\"on_ground\":%s,\"velocity\":[%.6f,%.6f,%.6f],\"radial_blocks\":%.6f,\"controller_status_available\":%s,\"waypoint\":%u,\"replans\":%u}\n",
		event, actor, dimension, now, (measured_calls+terminal_calls)*50u,
		measured_calls+terminal_calls, measured_calls, terminal_calls,
		e->pos[0], e->pos[1], e->pos[2], e->on_ground ? "true" : "false",
		e->vel[0], e->vel[1], e->vel[2], radius, available ? "true" : "false",
		status.waypoint, status.recoveries);
}

static int test_soak_generated_walk(const char* capture_path, const char* prefix,
	const char* seed_arg, const char* seconds_arg, const char* actor_arg) {
	char* end;
	errno = 0;
	long long parsed_seed = strtoll(seed_arg, &end, 10);
	if(errno || end == seed_arg || *end) return 2;
	errno = 0;
	unsigned long parsed_seconds = strtoul(seconds_arg, &end, 10);
	if(errno || end == seconds_arg || *end || parsed_seconds < 660 || parsed_seconds > 10800
	   || parsed_seconds%60) return 2;
	unsigned seconds = (unsigned)parsed_seconds;
	errno = 0;
	unsigned long parsed_actor = strtoul(actor_arg, &end, 10);
	if(errno || end == actor_arg || *end || parsed_actor > 1) return 2;
	unsigned actor = (unsigned)parsed_actor;
	struct soak_generated_capture capture;
	if(!soak_capture_open(&capture, capture_path, (int64_t)parsed_seed)) {
		fprintf(stderr, "[generated_walk] FAIL capture identity/bounds/order/size\n");
		if(capture.file) fclose(capture.file);
		return 1;
	}
	/* Production route admission fixes p0 to Overworld. Refuse an unsupported
	 * p0/Nether request instead of relabelling the actor or its owning world. */
	if(actor == 0 && capture.dimension != 0) {
		fprintf(stderr, "[generated_walk] FAIL actor0 route admission requires Overworld\n");
		fclose(capture.file);
		return 1;
	}
	char route_path[256];
	int n = snprintf(route_path, sizeof route_path, "%s.p%u.route", prefix, actor);
	struct soak_waypoint start;
	if(n < 0 || (size_t)n >= sizeof route_path
	   || !soak_waypoint_open(&start, route_path, "walkerfix-native-proof",
		(int64_t)parsed_seed, actor, capture.dimension, seconds)) {
		fprintf(stderr, "[generated_walk] FAIL route identity/geometry admission\n");
		fclose(capture.file);
		return 1;
	}
	float start_x = start.x+0.5F, start_y = start.y+1.62F, start_z = start.z+0.5F;
	soak_waypoint_close(&start);
	char minutes[16], parse_error[128];
	snprintf(minutes, sizeof minutes, "%u", seconds/60);
	char* profile = actor ? (capture.dimension == -1 ? "split_dims_6m" : "split_anchor_6m") : "far_walk_6m";
	char* args[] = {"generated-walk", "--cw-tel-host", "pull", "--cw-profile",
		profile, "--cw-soak-minutes", minutes, "--cw-seed", (char*)seed_arg};
	struct hw_run_config config;
	if(!hw_run_parse_args(&config, 9, args, parse_error, sizeof parse_error)
	   || !config.seed_set || config.seed != (int64_t)parsed_seed) {
		fprintf(stderr, "[generated_walk] FAIL config: %s\n", parse_error);
		fclose(capture.file);
		return 1;
	}
	blocks_init();
	reset_gstate();
	world_create(&gstate.world);
	gstate.world.dimension = capture.dimension;
	dict_entity_init(gstate.entities);
	gstate.players[0].current_screen = &screen_ingame;
	struct entity e;
	soak_unit_body(actor, &e, start_x, start_y, start_z);
	if(actor == 1) {
		gstate.players[0].local_player = NULL;
		gstate.players[1].local_player = &e;
		gstate.players[1].current_screen = &screen_ingame;
	}
	const char* failure = NULL;
	/* Actor1 requires BOTH production companions: p0/Overworld plus p1 in
	 * this capture's dimension. Only the selected body is actually replayed. */
	if(!autopilot_soak_load_players(prefix, "walkerfix-native-proof", (int64_t)parsed_seed,
		seconds, actor ? 2u : 1u, capture.dimension == -1))
		failure = "route_load_failed";
	else if(actor == 1) autopilot_soak_enable(1);
	struct autopilot_soak_status status = {0};
	int old_cx = INT_MAX, old_cz = INT_MAX;
	float maximum = 0, radius = 0, measured_radius = 0, before = 0, progress_radius = 0;
	float airborne = 0, legacy_full_drop = 0;
	double geometric_drop = 0;
	uint32_t progress_ms = 0, now = 0, measured_ms = 0, first_controller_ms = 0;
	uint32_t last_body_sample_ms = 0;
	unsigned completed_windows = 0, measured_calls = 0, terminal_calls = 0;
	const uint32_t measured_ticks = seconds*20u;
	/* t0 is the admitted untouched body, not a physics step whose movement
	 * would otherwise receive zero elapsed time. Tick1 first advances50ms;
	 * the controller pacing origin is therefore conservatively50ms later than
	 * t0 and first_controller_ms reports it without an extra movement tick. */
	assert(e.pos[0] == start_x && e.pos[1] == start_y && e.pos[2] == start_z);
	soak_generated_body_trace("generated_walk_initial", actor, capture.dimension,
		0, &e, 0, 0, 0);
	/* At most2s of separately reported terminal observation may let an
	 * admitted final edge settle. It earns zero extra window/radial credit. */
	for(uint32_t tick = 1; tick <= measured_ticks+40u && !failure; tick++) {
		if(tick > measured_ticks && status.ended) break;
		now = tick*50u;
		int cx = (int)floorf(e.pos[0]/16), cz = (int)floorf(e.pos[2]/16);
		if(cx != old_cx || cz != old_cz) {
			for(int x = cx-1; x <= cx+1 && !failure; x++)
				for(int z = cz-1; z <= cz+1; z++)
					if(!soak_capture_section(&capture, x, z)) { failure="captured_3x3_unavailable"; break; }
			if(old_cx != INT_MAX)
				for(int x = old_cx-1; x <= old_cx+1; x++)
					for(int z = old_cz-1; z <= old_cz+1; z++)
						if(abs(x-cx) > 1 || abs(z-cz) > 1) {
							world_unload_section(&gstate.world, x, z);
							capture.evicted++;
						}
			old_cx = cx; old_cz = cz;
		}
		if(failure) break;
		float body_before[3] = {e.pos[0], e.pos[1], e.pos[2]};
		float velocity_before[3] = {e.vel[0], e.vel[1], e.vel[2]};
		bool ground_before = e.on_ground;
		float airborne_before = airborne;
		if(measured_calls == 0) first_controller_ms=now;
		struct autopilot_soak_input input = soak_unit_physics(actor, &e, now);
		if(tick <= measured_ticks) { measured_ms=now; measured_calls++; }
		else terminal_calls++;
		if(!autopilot_soak_get_status(actor, &status)) failure="controller_status_unavailable";
		else if(status.failed) failure=status.error ? status.error : "controller_failed_without_cause";
		if(e.pos[1] < body_before[1]) {
			geometric_drop += (double)body_before[1]-(double)e.pos[1];
			/* Archived meter is diagnostic only; it cannot fail this replay. */
			legacy_full_drop += body_before[1]-e.pos[1];
		}
		int damage = soak_dry_fall_account(&airborne, body_before[1], e.pos[1], e.on_ground);
		if(ground_before != e.on_ground || (e.on_ground && geometric_drop > 0))
			soak_fall_observation("generated_walk_fall_transition", actor, now,
				body_before, velocity_before, ground_before, &e, &input,
				airborne_before, airborne, damage, geometric_drop, legacy_full_drop, status.waypoint);
		if(e.on_ground) {
			if(damage > 0 && !failure) failure="damaging_landing";
			geometric_drop=0; legacy_full_drop=0;
		}
		if(e.health <= 0 && !failure) failure="walker_died";
		radius = hypotf(e.pos[0]-start_x, e.pos[2]-start_z);
		if(tick <= measured_ticks) {
			measured_radius=radius;
			maximum=fmaxf(maximum, radius);
			if(soak_generated_radial_stall(now, radius, &progress_ms, &progress_radius)
			   && !failure) failure="radial_stall_over60s";
		}
		if(tick && tick <= measured_ticks && tick%6000u == 0) {
			printf("{\"event\":\"generated_walk_window\",\"actor\":%u,\"dimension\":%d,\"end_seconds\":%u,\"progress_blocks\":%.6f,\"required_blocks\":600}\n",
				actor, capture.dimension, now/1000, radius-before);
			if(radius-before < 600 && !failure) failure="radial_window_below600";
			before=radius; completed_windows++;
		}
		if(tick == measured_ticks) {
			bool exact_boundary = measured_calls == measured_ticks && terminal_calls == 0
				&& measured_ms == seconds*1000u;
			assert(exact_boundary && "measurement must contain exactly20 physics calls per second");
			if(!exact_boundary && !failure) failure="measurement_boundary_mismatch";
			printf("{\"event\":\"generated_walk_measurement_boundary\",\"actor\":%u,\"dimension\":%d,\"observed_ms\":%u,\"measured_physics_calls\":%u,\"expected_physics_calls\":%u,\"terminal_physics_calls\":%u,\"end_radial_blocks\":%.6f}\n",
				actor, capture.dimension, measured_ms, measured_calls, measured_ticks, terminal_calls, measured_radius);
		}
		if(tick <= measured_ticks && tick%20u == 0) {
			soak_generated_body_trace("generated_walk_sample", actor, capture.dimension,
				now, &e, radius, measured_calls, terminal_calls);
			last_body_sample_ms=now;
		}
	}
	if(!failure && (measured_calls != measured_ticks || measured_ms != seconds*1000u))
		failure="incomplete_measurement";
	if(!failure && seconds%300 && measured_radius-before < 2.0F*(seconds%300)) failure="radial_final_tail_below2bps";
	if(!failure && !status.ended) failure="route_not_completed_by_terminal_deadline";
	if(failure && last_body_sample_ms != now)
		soak_generated_body_trace("generated_walk_failure_pose", actor, capture.dimension,
			now, &e, radius, measured_calls, terminal_calls);
	printf("{\"event\":\"generated_walk_result\",\"status\":\"%s\",\"actor\":%u,\"dimension\":%d,\"seed\":%lld,\"observed_ms\":%u,\"requested_seconds\":%u,\"measured_ticks\":%u,\"measured_physics_calls\":%u,\"first_controller_ms\":%u,\"terminal_ticks\":%u,\"terminal_observed_ms\":%u,\"max_radial_blocks\":%.6f,\"end_radial_blocks\":%.6f,\"terminal_end_radial_blocks\":%.6f,\"windows\":%u,\"waypoint\":%u,\"replans\":%u,\"controller_ended\":%s,\"failure\":\"%s\",\"loaded_columns\":%u,\"evicted_columns\":%u}\n",
		failure ? "FAIL" : "PASS", actor, capture.dimension, parsed_seed, measured_ms, seconds,
		measured_ms/50u, measured_calls, first_controller_ms, terminal_calls, now,
		maximum, measured_radius, radius, completed_windows, status.waypoint, status.recoveries,
		status.ended ? "true" : "false", failure ? failure : "", capture.loaded, capture.evicted);
	autopilot_soak_reset();
	route_world_destroy();
	fclose(capture.file);
	hw_run_config_init(&config);
	return failure ? 1 : 0;
}

/* ROBOTWADE (B23 far_walk_6m / split_anchor_6m, build #6): the REAL failing
 * input. On PlannedSoak42 a spring at (116,78,2623) flows a run-dependent
 * distance; in B23 it reached planned waypoints 2526-2531 and left shallow
 * still water 9:1..9:4 on the sand at feet level (y 66), air above. The soak
 * walker refused every wet column, each local replan found no path, and the
 * run ended too_many_local_replans at x 115. Terrain below is the pulled world
 * verbatim (tests/support/b23_wade_water.h); only the outside of the extracted
 * box is a flat sand filler. The route is the planned route's own waypoints
 * 2523-2545 plus a straight dry tail that only sets the pacing radius.
 * Ordinary owned-player input/collision/Beta water movement every tick; the
 * fixture never writes position or velocity. deep=true turns the crossing
 * into a 2-deep band across every loaded column: the walker must refuse it and
 * fail honestly, never swim and never put its eyes under water. */
#define WADE_PREFIX ".test_autopilot_wade_b23"
static void wade_world(bool deep) {
	reset_gstate();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	static uint8_t ids[32768], nibble[16384], heights[256];
	memset(ids, 0, sizeof ids);
	for(int x = 0; x < 16; x++) for(int z = 0; z < 16; z++)
		for(int y = 0; y <= 65; y++)
			ids[x*2048+z*128+y] = y == 65 ? BLOCK_SAND : BLOCK_STONE;
	for(int cx = 6; cx <= 8; cx++) for(int cz = 164; cz <= 165; cz++)
		assert(world_build_full_section(&gstate.world, cx*16, cz*16, ids,
			nibble, nibble, nibble, heights, heights, heights));
	for(int y = 0; y < B23_WADE_NY; y++) for(int z = 0; z < B23_WADE_NZ; z++)
		for(int x = 0; x < B23_WADE_NX; x++) {
			uint16_t c = b23_wade_cells[y][z][x];
			world_set_block(&gstate.world, B23_WADE_X0+x, B23_WADE_Y0+y,
				B23_WADE_Z0+z, (struct block_data){.type=(uint8_t)(c & 255),
				.metadata=(uint8_t)(c >> 8)}, false);
		}
	if(deep)
		for(int x = 116; x <= 119; x++) for(int z = 164*16; z < 166*16; z++) {
			world_set_block(&gstate.world, x, 65, z,
				(struct block_data){.type=BLOCK_SAND}, false);
			for(int y = 66; y <= 67; y++)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data){.type=BLOCK_WATER_STILL}, false);
		}
	gstate.players[0].current_screen = &screen_ingame;
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 2;
	gstate.autopilot.tick = 21;
	autopilot_keepup_reset(&gstate.autopilot.keepup, true);
}

static bool wade_water_at(float x, float y, float z) {
	struct block_data b = world_get_block(&gstate.world, (int)floorf(x),
		(int)floorf(y), (int)floorf(z));
	return b.type == BLOCK_WATER_STILL || b.type == BLOCK_WATER_FLOW;
}

static void test_soak_wades_b23_spring(bool deep, unsigned seconds) {
	static const int head[][3] = {
		{112,67,2640}, {113,67,2640}, {114,67,2640}, {115,66,2640},
		{116,66,2640}, {117,66,2640}, {118,66,2640}, {118,66,2639}
	};
	const unsigned n_head = sizeof head / sizeof head[0];
	wade_world(deep);
	/* The fixture really holds the B23 water on the planned cells. */
	assert(world_get_block(&gstate.world,116,66,2640).type == BLOCK_WATER_STILL);
	assert(world_get_block(&gstate.world,116,66,2640).metadata == (deep ? 0 : 2));
	assert(world_get_block(&gstate.world,116,65,2640).type == BLOCK_SAND);
	struct entity e;
	soak_unit_body(0, &e, 112.5F, 68.62F, 2640.5F); /* feet 67 on grass */
	soak_arm("far_walk_6m");
	FILE* existing = fopen(WADE_PREFIX ".p0.route", "rb");
	if(existing) { fclose(existing); assert(!"refusing leftover wade unit route"); }
	FILE* file = fopen(WADE_PREFIX ".p0.route", "wb");
	assert(file);
	assert(fprintf(file, "CWSOAK_ROUTE 1 %s 12345 0 0 %u %u\n",
		SOAK_UNIT_BUILD, seconds, SOAK_UNIT_POINTS) > 0);
	for(unsigned i = 0; i < n_head; i++)
		assert(fprintf(file, "%d %d %d\n", head[i][0], head[i][1], head[i][2]) > 0);
	for(unsigned i = n_head; i < SOAK_UNIT_POINTS; i++) /* 119.. along z 2639 */
		assert(fprintf(file, "%u 66 2639\n", 119u + (i - n_head)) > 0);
	assert(fclose(file) == 0);
	assert(autopilot_soak_load(WADE_PREFIX, SOAK_UNIT_BUILD, 12345,
		seconds, false));
	const int start_health = e.health;
	struct autopilot_soak_status status = {0};
	unsigned wade_ticks = 0, tick = 0;
	float max_x = e.pos[0];
	for(tick = 0; tick < 2400; tick++) {
		soak_unit_physics(0, &e, tick*50u);
		assert(autopilot_soak_get_status(0, &status));
		float feet = e.pos[1] - 1.62F;
		/* Never a swim: eyes stay dry and standing water is at most the
		 * feet cell (the cell above the feet is never water). */
		assert(!wade_water_at(e.pos[0], e.pos[1], e.pos[2]));
		assert(!wade_water_at(e.pos[0], feet + 1.05F, e.pos[2]));
		assert(e.health == start_health);
		if(e.on_ground && wade_water_at(e.pos[0], feet + 0.05F, e.pos[2]))
			wade_ticks++;
		if(e.pos[0] > max_x) max_x = e.pos[0];
		if(status.failed || status.waypoint >= 17u) break; /* (126,66,2639) reached */
	}
	printf("  B23 wade UNIT (%s, %us): waypoint=%u replans=%u wade_ticks=%u max_x=%.3f "
		"tick=%u pos=(%.3f,%.3f,%.3f) failure=%s\n", deep ? "deep" : "shallow",
		seconds, status.waypoint, status.recoveries, wade_ticks, max_x, tick,
		e.pos[0], e.pos[1], e.pos[2], status.error ? status.error : "none");
	autopilot_soak_reset();
	assert(remove(WADE_PREFIX ".p0.route") == 0);
	route_world_destroy();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	if(deep) {
		/* Truly stuck: refuse, never enter, and fail by the route's own rule. */
		assert(status.failed && status.error
			&& !strcmp(status.error, "too_many_local_replans"));
		assert(max_x < 116.0F); /* never entered the 2-deep band x 116..119 */
	} else {
		/* Crossed on the route itself: no recovery spent on the water. */
		assert(!status.failed && status.waypoint >= 17u && status.recoveries == 0);
		assert(wade_ticks > 0 && "the B23 crossing must really be waded");
	}
}

/* ROBOT-DROWN (b29_bf, build #8, BetaFat far_walk_6m): the REAL failing input.
 * far_walk_6m's config walker (mode 0: drifting yaw t*0.005, forced FORWARD,
 * a one-tick JUMP pulse every 12 ticks) waded off the BetaFat shore into the
 * sea at x 33..38, z -22..-16, sank onto the floor (feet y 60, water to y 63)
 * and drowned twice, 2 hp/s after ~15 s under. The terrain is the BetaFat
 * source save verbatim (tests/support/bf_drown_sea.h); only the outside of
 * the extracted box is a sea filler (stone .. 58, dirt 59, still water
 * 60..63). The body starts at heartbeat 162's position (38.95, eye 62.62,
 * -16.0: wading on the sand shelf, eyes dry) with the run's own walker tick
 * 2061 (rx_deg 590.43 = 2061 x 0.005 rad), so the heading is the real one.
 * Ordinary input_held/entities_client_tick movement every tick; the fixture
 * never writes position or velocity. Beta air is 300 ticks
 * (Entity.air, EntityLiving.onEntityUpdate: drowning damage once air
 * reaches -20), so a 300-tick run with the eyes in water empties the bar:
 * RED is the body resting on the floor with its eyes under for >= 300
 * ticks; GREEN is no such run in 60 s and the eyes reaching air. */
static void drown_world(void) {
	reset_gstate();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	static uint8_t ids[32768], nibble[16384], heights[256];
	memset(ids, 0, sizeof ids);
	for(int x = 0; x < 16; x++) for(int z = 0; z < 16; z++)
		for(int y = 0; y <= 63; y++)
			ids[x*2048+z*128+y] = y <= 58 ? BLOCK_STONE : y == 59 ? BLOCK_DIRT
				: BLOCK_WATER_STILL;
	for(int cx = -1; cx <= 4; cx++) for(int cz = -5; cz <= 1; cz++)
		assert(world_build_full_section(&gstate.world, cx*16, cz*16, ids,
			nibble, nibble, nibble, heights, heights, heights));
	for(int y = 0; y < BF_DROWN_NY; y++) for(int z = 0; z < BF_DROWN_NZ; z++)
		for(int x = 0; x < BF_DROWN_NX; x++) {
			uint16_t c = bf_drown_cells[y][z][x];
			world_set_block(&gstate.world, BF_DROWN_X0+x, BF_DROWN_Y0+y,
				BF_DROWN_Z0+z, (struct block_data){.type=(uint8_t)(c & 255),
				.metadata=(uint8_t)(c >> 8)}, false);
		}
	gstate.players[0].current_screen = &screen_ingame;
	gstate.autopilot.active = true;
	gstate.autopilot.mode = 0; /* far_walk_6m: hw_run autopilot_walk */
	gstate.autopilot.terrain_safe = false;
}

static void test_far_walk_swims_bf_sea(void) {
	drown_world();
	/* The fixture really holds the b29_bf death column. */
	assert(world_get_block(&gstate.world,33,59,-22).type == BLOCK_DIRT);
	for(int y = 60; y <= 63; y++)
		assert(world_get_block(&gstate.world,33,y,-22).type == BLOCK_WATER_STILL);
	assert(world_get_block(&gstate.world,33,64,-22).type == BLOCK_AIR);
	struct entity e;
	route_body(&e, 38.95F, 62.62F, -16.0F, false);
	e.health = MAX_PLAYER_HEALTH;
	gstate.autopilot.tick = 2061;
	unsigned run = 0, max_run = 0, floor_under = 0, dry_eye_ticks = 0, tick;
	float min_feet = e.pos[1] - 1.62F;
	for(tick = 0; tick < 1200; tick++) {
		route_tick(&e);
		float feet = e.pos[1] - 1.62F;
		bool eyes_wet = wade_water_at(e.pos[0], e.pos[1], e.pos[2]);
		run = eyes_wet ? run + 1 : 0;
		if(run > max_run) max_run = run;
		if(!eyes_wet) dry_eye_ticks++;
		if(eyes_wet && feet < 60.2F) floor_under++;
		if(feet < min_feet) min_feet = feet;
	}
	printf("  b29_bf drown REAL: max_eyes_under=%u ticks (air 300) floor_under=%u "
		"dry_eye_ticks=%u min_feet=%.3f end=(%.3f,%.3f,%.3f)\n", max_run,
		floor_under, dry_eye_ticks, min_feet, e.pos[0], e.pos[1] - 1.62F, e.pos[2]);
	route_world_destroy();
	assert(max_run < 300 && "eyes under water for Beta's whole air supply");
	assert(dry_eye_ticks > 0);
}

/* ANCHOR-REPLAN diag (b31_s2, build #9): the soak replan records WHY it ended
 * and which live landing check rejected which cell. Real recoveries on
 * authored unit geometry: the body is held still (no physics) so the route's
 * own 8 s no-progress rule requests the recovery; route choice and limits
 * are untouched. The b31 shape: leaves (18) in the headroom of the waypoint
 * column (guest waypoint 453 had leaves at y72 over feet 71). */
static void replan_world(void) {
	route_world(false, false);
	for(int cx = 0; cx <= 3; cx++) for(int cz = 0; cz <= 4; cz++)
		soak_flat_section(&gstate.world, cx*16, cz*16);
}

static struct autopilot_replan_diag replan_case(const char* label,
	void (*shape)(void), float bx, float bz, bool grounded, int wp_z, bool* found) {
	soak_arm("far_walk_6m");
	replan_world();
	if(shape) shape();
	soak_unit_path(0);
	soak_unit_path(1);
	assert(autopilot_soak_load(SOAK_UNIT_PREFIX, SOAK_UNIT_BUILD, 12345,
		SOAK_UNIT_SECONDS, false));
	struct entity e;
	/* bx/bz within 0.75 of waypoint 0's center: started; at its center the
	 * route advances to waypoint 1, off center it stays on waypoint 0. */
	soak_unit_body(0, &e, bx, 72.62F, bz);
	struct autopilot_soak_input in;
	struct autopilot_replan_diag d;
	assert(autopilot_soak_step_ms(0, &e, 0, &in));
	assert(!autopilot_soak_replan_diag(0, &d)); /* nothing recorded yet */
	e.pos[0] = bx; e.pos[1] = 72.62F; e.pos[2] = bz; /* held still */
	e.vel[0] = e.vel[1] = e.vel[2] = 0.0F;
	e.on_ground = grounded;
	assert(autopilot_soak_step_ms(0, &e, 8000, &in)); /* 8 s, no progress */
	struct autopilot_soak_status st;
	assert(autopilot_soak_get_status(0, &st) && st.recoveries == 1 && !st.failed);
	assert(autopilot_soak_replan_diag(0, &d));
	*found = d.exit == AUTOPILOT_REPLAN_FOUND;
	char obj[768];
	size_t n = autopilot_replan_diag_format(&d, obj, sizeof obj);
	printf("  replan diag %-12s %s\n", label, obj);
	assert(n > 0 && n < sizeof obj && n == strlen(obj));
	char want[64];
	snprintf(want, sizeof want, "\"exit\":\"%s\"", autopilot_replan_exit_name(d.exit));
	assert(strstr(obj, want));
	assert(d.waypoint[0] == 24 && d.waypoint[1] == 71 && d.waypoint[2] == wp_z);
	assert(d.start[0] == (int)floorf(bx) && d.start[1] == 71
		&& d.start[2] == (int)floorf(bz));
	assert(d.grounded == grounded);
	/* A collision/apex rejection always names a real colliding block. */
	for(unsigned i = 0; i < d.cell_count; i++)
		if(d.cells[i].reason == AUTOPILOT_REJECT_COLLISION
		   || d.cells[i].reason == AUTOPILOT_REJECT_APEX)
			assert(d.cells[i].block > 0);
	soak_unit_cleanup();
	route_world_destroy();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	return d;
}

static void leaves_over_route(int from_z) {
	for(int z = from_z; z <= 41; z++) /* every searchable later target */
		world_set_block(&gstate.world, 24, 72, z,
			(struct block_data){.type=BLOCK_LEAVES}, false);
}
static void leaves_from_25(void) { leaves_over_route(25); }
/* R46 (Sol): a fence in the FOOTING cell of the waypoint column rises to
 * y 71.5, into a body standing at feet 71. Its collision comes from the cell
 * below the body, which a feet-up scan missed (reported air at the corner). */
static void fence_under_waypoint(void) {
	world_set_block(&gstate.world, 24, 70, 25,
		(struct block_data){.type=BLOCK_FENCE}, false);
}
/* Three walkable layers (feet 71 surface, 68 and 65 tunnels) joined by two
 * drop holes beside the start: more than 512 cells inside the +-8 box. */
static void three_layers(void) {
	for(int x = 12; x <= 36; x++) for(int z = 12; z <= 36; z++)
		for(int y = 65; y <= 69; y++)
			if(y != 67)
				world_set_block(&gstate.world, x, y, z,
					(struct block_data){.type=BLOCK_AIR}, false);
	world_set_block(&gstate.world, 25, 70, 24, (struct block_data){.type=BLOCK_AIR}, false);
	world_set_block(&gstate.world, 25, 67, 25, (struct block_data){.type=BLOCK_AIR}, false);
}

static void test_soak_replan_diag_exits(void) {
	bool found;
	/* found: open ground, the next waypoint is one step away. */
	struct autopilot_replan_diag d = replan_case("found", NULL, 24.5F, 24.5F,
		true, 25, &found);
	assert(found && d.exit == AUTOPILOT_REPLAN_FOUND && d.goal_depth >= 1
		&& d.goal_target >= 0 && d.nodes > 1 && d.targets == 17);
	/* not_grounded: the search never runs in the air (the b31 branch D15
	 * could not tell apart). */
	d = replan_case("not_grounded", NULL, 24.5F, 24.5F, false, 25, &found);
	assert(!found && d.exit == AUTOPILOT_REPLAN_NOT_GROUNDED && !d.grounded
		&& d.nodes == 0 && d.goal_depth == -1 && d.cell_count == 0);
	/* exhausted: leaves in the headroom of every later waypoint (b31 shape);
	 * the nearest rejected cell names the leaf and the collision check. */
	d = replan_case("exhausted", leaves_from_25, 24.5F, 24.5F, true, 25, &found);
	assert(!found && d.exit == AUTOPILOT_REPLAN_EXHAUSTED && d.goal_depth == -1);
	assert(d.nodes > 200 && d.nodes < 512 && d.depth_capped > 0
		&& d.range_skipped > 0);
	assert(d.rejects[AUTOPILOT_REJECT_COLLISION] > 0 && d.cell_count > 0);
	assert(d.cells[0].x == 24 && d.cells[0].y == 72 && d.cells[0].z == 25
		&& d.cells[0].block == BLOCK_LEAVES
		&& d.cells[0].reason == AUTOPILOT_REJECT_COLLISION);
	/* fence: the rejecting cell is the fence below the feet, never air. */
	d = replan_case("fence", fence_under_waypoint, 24.5F, 24.5F, true, 25, &found);
	assert(d.cell_count > 0 && d.cells[0].x == 24 && d.cells[0].y == 70
		&& d.cells[0].z == 25 && d.cells[0].block == BLOCK_FENCE
		&& d.cells[0].reason == AUTOPILOT_REJECT_COLLISION);
	assert(d.rejects[AUTOPILOT_REJECT_COLLISION] > 0);
	/* at_start: the body stands off center in the current waypoint's cell
	 * (waypoint 0) and every later one is blocked: only depth 0 reaches a
	 * target. */
	d = replan_case("at_start", leaves_from_25, 24.85F, 24.5F, true, 24, &found);
	assert(!found && d.exit == AUTOPILOT_REPLAN_AT_START && d.goal_depth == 0
		&& d.goal_target == 0);
	/* node_cap: three walkable layers fill the 512-node queue. */
	d = replan_case("node_cap", three_layers, 24.5F, 24.5F, true, 25, &found);
	assert(!found && d.exit == AUTOPILOT_REPLAN_NODE_CAP && d.nodes == 512);
	assert(d.rejects[AUTOPILOT_REJECT_FOOTING] + d.rejects[AUTOPILOT_REJECT_COLLISION] > 0);
	/* Saturated values stay inside the row budget (observer limit 2303 B,
	 * soak_route line buffer 1024 B with the < 256 B prefix). */
	struct autopilot_replan_diag big;
	memset(&big, 0, sizeof big);
	big.exit = AUTOPILOT_REPLAN_NOT_GROUNDED;
	for(int i = 0; i < 3; i++) big.start[i] = big.waypoint[i] = INT_MIN;
	big.targets = big.nodes = big.depth_capped = big.range_skipped = UINT_MAX;
	big.goal_target = big.goal_depth = INT_MIN;
	for(int i = 0; i < AUTOPILOT_REJECT_COUNT; i++) big.rejects[i] = UINT_MAX;
	big.cell_count = AUTOPILOT_REPLAN_DIAG_CELLS;
	for(int i = 0; i < AUTOPILOT_REPLAN_DIAG_CELLS; i++)
		big.cells[i] = (struct autopilot_replan_cell){INT_MIN, INT_MIN, INT_MIN,
			INT_MIN, AUTOPILOT_REJECT_COLLISION};
	char obj[768];
	size_t n = autopilot_replan_diag_format(&big, obj, sizeof obj);
	printf("  replan diag saturated %u B\n", (unsigned)n);
	assert(n == 684 && n < sizeof obj);
	assert(autopilot_replan_diag_format(&big, obj, 64) == 0 && obj[0] == '\0');
	puts("PASS soak replan diag names the exit and the rejecting cells");
}

int main(int argc, char** argv) {
    if(argc==2 && !strcmp(argv[1],"--fall-accounting-safe-unit")) {
        setvbuf(stdout,NULL,_IONBF,0); blocks_init();
        return test_soak_fall_accounting_safe();
    }
    if(argc==2 && !strcmp(argv[1],"--fall-accounting-unsafe-unit")) {
        setvbuf(stdout,NULL,_IONBF,0); blocks_init();
        return test_soak_fall_accounting_unsafe();
    }
	if(argc==2 && !strcmp(argv[1],"--soak-descent-unit")) {
		setvbuf(stdout,NULL,_IONBF,0); blocks_init();
		test_soak_planned_grounded_descent(); return 0;
	}
	if(argc==2 && !strcmp(argv[1],"--soak-soul-unit")) {
		setvbuf(stdout,NULL,_IONBF,0); blocks_init();
		test_soak_soul_support_and_exit(); return 0;
	}
	if(argc==2 && !strcmp(argv[1],"--bf-drown-unit")) {
		setvbuf(stdout,NULL,_IONBF,0); blocks_init();
		test_far_walk_swims_bf_sea();
		puts("PASS far_walk walker swims up from the b29_bf sea floor");
		return 0;
	}
	if(argc==2 && !strcmp(argv[1],"--replan-diag-unit")) {
		setvbuf(stdout,NULL,_IONBF,0); blocks_init();
		test_soak_replan_diag_exits(); return 0;
	}
	if(argc==2 && !strcmp(argv[1],"--soak-wade-unit")) {
		setvbuf(stdout,NULL,_IONBF,0); blocks_init();
		test_soak_wades_b23_spring(false, SOAK_UNIT_SECONDS);
		test_soak_wades_b23_spring(false, 3600u); /* slow pace: holds IN the flow */
		test_soak_wades_b23_spring(true, SOAK_UNIT_SECONDS);
		puts("PASS soak walker wades the B23 spring's shallow water, refuses 2-deep water and fails honestly");
		return 0;
	}
	if((argc == 6 || argc == 7) && !strcmp(argv[1], "--generated-walk")) {
		setvbuf(stdout, NULL, _IONBF, 0);
		return test_soak_generated_walk(argv[2], argv[3], argv[4], argv[5], argc == 7 ? argv[6] : "0");
	}
	if(argc != 1) { fprintf(stderr, "usage: %s [--soak-descent-unit | --soak-wade-unit | --fall-accounting-safe-unit | --fall-accounting-unsafe-unit | --generated-walk CAPTURE ROUTE_PREFIX SEED SECONDS [ACTOR]]\n", argv[0]); return 2; }
 test_soak_walker_does_not_curve();
	setvbuf(stdout, NULL, _IONBF, 0);
	test_death_screen_ticks_tracks_screen();
	test_gui_click_release_then_hold();
	test_forward_jump_contract_unchanged();
	test_aim_mode_forces_nothing_on_death_screen();
	test_script_seam_never_respawns();
	test_script_inventory_presses();
	blocks_init();
	test_route_diagonal_hazards();
	test_route_catchup_equiv();
	test_seed42_tree_pocket();
	test_script_lower_landing_edge();
	test_route_water_and_cliff();
	test_script_seam_avoids_water();
	test_route_ledge_recovery();
	test_far_walk_swims_bf_sea();
	test_soak_replan_diag_exits();
	test_soak_planned_admission_and_unarmed();
	test_soak_off_center_initial_waypoint();
	test_soak_planned_return_prefers_waypoint();
	test_soak_soul_support_and_exit();
	test_soak_wades_b23_spring(false, SOAK_UNIT_SECONDS);
	test_soak_wades_b23_spring(false, 3600u);
	test_soak_wades_b23_spring(true, SOAK_UNIT_SECONDS);
	test_soak_planned_ascent_and_safe_drop();
	test_soak_planned_grounded_descent();
	assert(test_soak_fall_accounting_safe()==0);
	assert(test_soak_fall_accounting_unsafe()==0);
	test_soak_changed_jump_canopy();
	test_soak_named_save_identity_readonly();
	test_soak_provenance_sha_vectors();
	test_soak_world_provenance_bindings_and_payloads();
	test_soak_world_provenance_parser();
	test_soak_world_provenance_bounds();
	test_soak_world_provenance_aliases();
	test_soak_planned_waypoint_physics();
	test_soak_generated_capture_admission();
	test_soak_generated_radial_stall_boundary();
	puts("test_autopilot_death_recovery: all tests passed");
	return 0;
}
