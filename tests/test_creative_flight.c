/* ci-1101/03: creative flight, ruled 912c987; design section 1.
 * Survival trace captured BEFORE the implementation at 93ec04d618.
 * This is a regression/equivalence tape, not a Beta faithfulness oracle. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The engine pool links objects directly. Give this consumer copy private
 * entry points so it can substitute PC's always-false toggle boundary. */
#define entity_local_player flight_test_local_player
#define entity_local_player_block_collide flight_test_block_collide
#define entity_local_player_flight_input flight_test_flight_input
#define entity_local_player_flying flight_test_flying
#define entity_local_player_fly_soak_active flight_test_fly_soak_active
#define entity_local_player_ride_action_eligible flight_test_ride_action_eligible
#define entity_local_player_ride_action_frame flight_test_ride_action_frame
#define entity_local_player_ride_action_frame_end flight_test_ride_action_frame_end
#define entity_local_player_guest_ride_action_frame flight_test_guest_ride_action_frame
#define entity_local_player_walk_owned flight_test_walk_owned
#define local_player_column_present flight_test_column_present
#define local_player_online_dismount flight_test_online_dismount
#define entity_local_player_vehicle_moved flight_test_vehicle_moved /* STATS-PARITY r3 */

#include "block/blocks.h"
#include "entity/entity.h"
#include "entity/entity_local_player.h"
#include "game/game_state.h"
#include "item/items.h"
#include "platform/input_owner.h"
#include "platform/time.h"
#include "platform/input_sneak_toggle.h"
#include "game/hw_run.h" /* the rig's real --cw-set parse path */

/* PC input deliberately has no toggle. Compile the real flight consumer
 * against the pure controller toggle at its query/release boundary. */
static struct input_sneak_toggle sneak_toggle[2];
static bool flight_test_sneak_latched(unsigned slot) {
	return slot < 2 && sneak_toggle[slot].engaged;
}
static void flight_test_sneak_release(unsigned slot) {
	assert(slot < 2);
	sneak_toggle[slot] = (struct input_sneak_toggle){0};
}
#define input_sneak_toggle_latched flight_test_sneak_latched
#define input_sneak_toggle_release flight_test_sneak_release
#include "../source/entity/entity_local_player.c"
#undef input_sneak_toggle_latched
#undef input_sneak_toggle_release

/* Vertical fly speed per tick at the shipped default (3 b/s). */
#define FLY_V (FLY_SPEED_V_BPS_DEFAULT / 20.0F)

static struct entity bodies[2];

static void reset_player(unsigned slot) {
	struct client_session* s = &gstate.players[slot];
	memset(s, 0, sizeof(*s));
	struct entity* e = &bodies[slot];
	memset(e, 0, sizeof(*e));
	entity_local_player(91 + slot, e, &gstate.world);
	s->local_player = e;
	s->local_bound = true;
	s->local_generation = 1;
	s->local_phase = CLIENT_GUEST_ATTACHED;
	s->local_gameplay_ready = true;
	e->health = 160;
	e->pos[0] = e->pos[2] = 8.5F;
	e->pos[1] = 70.0F;
	e->data.local_player.capture_input = true;
}

static void tick(unsigned slot, bool jump, bool sneak, bool forward) {
	struct input_player_frame frame = {.connected = true};
	frame.down[IB_JUMP] = jump;
	frame.down[IB_SNEAK] = sneak;
	frame.down[IB_FORWARD] = forward;
	assert(!entity_local_player_walk_owned(&bodies[slot],
		&gstate.players[slot], &frame));
}

static uint32_t bits(float f) {
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	return u;
}

static const uint32_t survival_golden[48][6] = {
	{0x41080000u, 0x428c0000u, 0x41085048u, 0x00000000u, 0xbda0902eu, 0x3c921cceu},
	{0x41080000u, 0x428bd7dcu, 0x4108e99eu, 0x00000000u, 0xbe1ef523u, 0x3d0b8997u},
	{0x41080000u, 0x428b8861u, 0x4109c570u, 0x00000000u, 0xbe6c0f5du, 0x3d48090du},
	{0x41080000u, 0x428b1259u, 0x410addc1u, 0x00000000u, 0xbe9bcf6au, 0x3d7f16a4u},
	{0x41080000u, 0x428a768au, 0x410c2d20u, 0x00000000u, 0xbec0d5b6u, 0x3d9897e8u},
	{0x41080000u, 0x4289b5b4u, 0x410dae98u, 0x00000000u, 0xbee51e71u, 0x3daf635cu},
	{0x41080000u, 0x4288d096u, 0x410f5da7u, 0x00000000u, 0xbf0456b3u, 0x3dc4219fu},
	{0x41080000u, 0x4287c7e9u, 0x41113632u, 0x00000000u, 0xbf15c326u, 0x3dd701f5u},
	{0x41080000u, 0x42869c63u, 0x4113347eu, 0x00000000u, 0xbf26d663u, 0x3de82f62u},
	{0x41080000u, 0x42854eb6u, 0x41155525u, 0x00000000u, 0xbf379234u, 0x3df7d10bu},
	{0x41080000u, 0x4283df92u, 0x4117950fu, 0x00000000u, 0xbf47f857u, 0x3e030546u},
	{0x41080000u, 0x42833d71u, 0x4119f16cu, 0x00000000u, 0xbda0902eu, 0x3e097e29u},
	{0x41080000u, 0x42833d71u, 0x411da8cdu, 0x00000000u, 0xbda0902eu, 0x3e01dd00u},
	{0x41080000u, 0x42833d71u, 0x412141a9u, 0x00000000u, 0xbda0902eu, 0x3dfb6526u},
	{0x41080000u, 0x42833d71u, 0x4124c9dcu, 0x00000000u, 0xbda0902eu, 0x3df6d89cu},
	{0x41080000u, 0x42833d71u, 0x412848f6u, 0x00000000u, 0xbda0902eu, 0x3df45cc5u},
	{0x41080000u, 0x42833d71u, 0x412bc318u, 0x00000000u, 0xbda0902eu, 0x3df3019au},
	{0x41080000u, 0x42833d71u, 0x412f3a84u, 0x00000000u, 0xbda0902eu, 0x3df2440du},
	{0x41080000u, 0x42833d71u, 0x4132b075u, 0x00000000u, 0xbda0902eu, 0x3df1dc8du},
	{0x41080000u, 0x42833d71u, 0x41362597u, 0x00000000u, 0xbda0902eu, 0x3df1a40bu},
	{0x41080000u, 0x42833d71u, 0x41399a48u, 0x00000000u, 0xbda0902eu, 0x3df18531u},
	{0x41080000u, 0x42833d71u, 0x413d0ebbu, 0x00000000u, 0xbda0902eu, 0x3df17458u},
	{0x41080000u, 0x42833d71u, 0x4140830cu, 0x00000000u, 0xbda0902eu, 0x3df16b25u},
	{0x41080000u, 0x42833d71u, 0x4143f74bu, 0x00000000u, 0xbda0902eu, 0x3df1661fu},
	{0x41080000u, 0x4284147bu, 0x41476b80u, 0x00000000u, 0x3eaa9930u, 0x3df16362u},
	{0x41080000u, 0x4284bf14u, 0x41499e8fu, 0x00000000u, 0x3e7e175du, 0x3e001880u},
	{0x41080000u, 0x42853e20u, 0x414bef39u, 0x00000000u, 0x3e28ba54u, 0x3e06d4c7u},
	{0x41080000u, 0x4285927du, 0x414e5ad4u, 0x00000000u, 0x3daa24b5u, 0x3e0cf5dfu},
	{0x41080000u, 0x4285bd06u, 0x4150def4u, 0x00000000u, 0x3b45aca1u, 0x3e1289bfu},
	{0x41080000u, 0x4285be91u, 0x41537963u, 0x00000000u, 0xbd9a826au, 0x3e179d1du},
	{0x41080000u, 0x428597f0u, 0x41562820u, 0x00000000u, 0xbe1bfdc1u, 0x3e1c3b89u},
	{0x41080000u, 0x428549f1u, 0x4158e956u, 0x00000000u, 0xbe69272bu, 0x3e206f8au},
	{0x41080000u, 0x4284d55du, 0x415bbb5cu, 0x00000000u, 0xbe9a62c2u, 0x3e2442b4u},
	{0x41080000u, 0x42843afau, 0x415e9cafu, 0x00000000u, 0xbebf7059u, 0x3e27bdbeu},
	{0x41080000u, 0x42837b8au, 0x41618beeu, 0x00000000u, 0xbee3c03au, 0x3e2ae897u},
	{0x41080000u, 0x42833d71u, 0x41644fa6u, 0x00000000u, 0xbda0902eu, 0x3e21018au},
	{0x41080000u, 0x42833d71u, 0x41674c18u, 0x00000000u, 0xbda0902eu, 0x3dd0b1a3u},
	{0x41080000u, 0x42833d71u, 0x416965e7u, 0x00000000u, 0xbda0902eu, 0x3d92d27bu},
	{0x41080000u, 0x42833d71u, 0x416b03f8u, 0x00000000u, 0xbda0902eu, 0x3d62149bu},
	{0x41080000u, 0x42833d71u, 0x416c5e79u, 0x00000000u, 0xbda0902eu, 0x3d3d30cau},
	{0x41080000u, 0x42833d71u, 0x416d1baau, 0x00000000u, 0xbda0902eu, 0x3cce989du},
	{0x41080000u, 0x42833d71u, 0x416d82f6u, 0x00000000u, 0xbda0902eu, 0x3c619a5fu},
	{0x41080000u, 0x42833d71u, 0x416dbb5du, 0x00000000u, 0xbda0902eu, 0x3bf65bc8u},
	{0x41080000u, 0x42833d71u, 0x416dda28u, 0x00000000u, 0xbda0902eu, 0x3b868303u},
	{0x41080000u, 0x42833d71u, 0x416deaf8u, 0x00000000u, 0xbda0902eu, 0x3b12e30au},
	{0x41080000u, 0x42833d71u, 0x416df426u, 0x00000000u, 0xbda0902eu, 0x3aa06686u},
	{0x41080000u, 0x42833d71u, 0x416df929u, 0x00000000u, 0xbda0902eu, 0x3a2f2848u},
	{0x41080000u, 0x42833d71u, 0x416dfbe6u, 0x00000000u, 0xbda0902eu, 0x39bf4598u},
};

/* Presses are sampled per rendered frame; no physics tick is necessary. */
static void press(unsigned slot, unsigned ms) {
	struct input_player_frame frame = {.connected = true};
	frame.pressed[IB_JUMP] = true;
	entity_local_player_flight_input(slot, &frame,
		time_add_ms((ptime_t){0}, ms));
}

static void arm(unsigned slot) {
	reset_player(slot);
	press(slot, 1000);
	assert(!entity_local_player_flying(slot));
	press(slot, 1200);
	assert(entity_local_player_flying(slot));
}

static void check_toggle(void) {
	gstate.config_creative = true;
	arm(0);
	/* Catch-up ticks and held jump cannot re-consume the press. */
	for(unsigned t = 0; t < 3; t++) {
		tick(0, true, false, false);
		assert(entity_local_player_flying(0));
		assert(bits(bodies[0].vel[1]) == bits(FLY_V));
	}
	press(0, 1400);
	press(0, 1650); /* Inclusive 250 ms boundary. */
	assert(!entity_local_player_flying(0));
	reset_player(0);
	press(0, 1000);
	press(0, 1251);
	assert(!entity_local_player_flying(0));
	reset_player(0);
	bodies[0].on_ground = true;
	press(0, 1000);
	press(0, 1100);
	assert(!entity_local_player_flying(0));
	/* First grounded jump, second airborne edge is the normal entry. */
	reset_player(0);
	bodies[0].on_ground = true;
	press(0, 1000);
	bodies[0].on_ground = false;
	press(0, 1100);
	assert(entity_local_player_flying(0));
	/* Held level without a pressed edge never counts as a tap. */
	reset_player(0);
	struct input_player_frame held = {.connected = true};
	held.down[IB_JUMP] = true;
	for(unsigned ms = 0; ms < 300; ms += 16)
		entity_local_player_flight_input(0, &held,
			time_add_ms((ptime_t){0}, ms));
	assert(!entity_local_player_flying(0));
	/* Pausing or losing capture cancels an unfinished pair. */
	press(0, 1000);
	gstate.paused = true;
	press(0, 1100);
	gstate.paused = false;
	press(0, 1200);
	assert(!entity_local_player_flying(0));
	bodies[0].data.local_player.capture_input = false;
	press(0, 1250);
	bodies[0].data.local_player.capture_input = true;
	press(0, 1300);
	assert(!entity_local_player_flying(0));
	puts("PASS double-tap: frame edges, airborne guard, 250/251 ms, capture");
}

static void check_motion(void) {
	arm(0);
	float y = bodies[0].pos[1];
	tick(0, false, false, false);
	assert(bits(bodies[0].pos[1]) == bits(y));
	assert(bits(bodies[0].vel[1]) == bits(0.0F));
	tick(0, true, false, false);
	assert(bits(bodies[0].pos[1]) == bits(y + FLY_V));
	y = bodies[0].pos[1];
	tick(0, false, true, false);
	assert(bits(bodies[0].pos[1]) == bits(y - FLY_V));
	assert(bits(bodies[0].vel[1]) == bits(-FLY_V));
	y = bodies[0].pos[1];
	tick(0, true, true, false);
	assert(bits(bodies[0].pos[1]) == bits(y));
	assert(bits(bodies[0].vel[1]) == bits(0.0F));
	/* Fluids must not reintroduce swim impulses, sink drag or climb-out. */
	const unsigned media[] = {BLOCK_WATER_STILL, BLOCK_LAVA_STILL};
	for(unsigned m = 0; m < 2; m++) {
		for(int x = 7; x <= 9; x++)
			for(int z = 7; z <= 9; z++)
				for(int h = 67; h <= 72; h++)
					world_set_block(&gstate.world, x, h, z,
						(struct block_data){.type = media[m]}, false);
		arm(0);
		y = bodies[0].pos[1];
		tick(0, false, false, false);
		assert(bits(bodies[0].pos[1]) == bits(y));
		assert(bits(bodies[0].vel[1]) == bits(0.0F));
		tick(0, true, false, false);
		assert(bits(bodies[0].vel[1]) == bits(FLY_V));
		tick(0, false, true, false);
		assert(bits(bodies[0].vel[1]) == bits(-FLY_V));
	}
	for(int x = 7; x <= 9; x++)
		for(int z = 7; z <= 9; z++)
			for(int h = 67; h <= 72; h++)
				world_set_block(&gstate.world, x, h, z,
					(struct block_data){.type = BLOCK_AIR}, false);
	puts("PASS flight: hover, +/-0.05, simultaneous controls, water/lava");
}

static void check_lifecycle(void) {
	arm(0);
	bodies[0].pos[1] = 65.63F; /* Feet just above the stone floor. */
	tick(0, false, true, false);
	assert(bodies[0].on_ground);
	assert(!entity_local_player_flying(0));
	bodies[0].on_ground = false;
	press(0, 1250);
	assert(!entity_local_player_flying(0)); /* no stale pair after landing */
	arm(0);
	bodies[0].health = 0;
	assert(!entity_local_player_flying(0));
	arm(0);
	gstate.players[0].death.active = true;
	assert(!entity_local_player_flying(0));
	arm(0);
	gstate.world.dimension = WORLD_DIM_NETHER;
	assert(!entity_local_player_flying(0));
	gstate.world.dimension = WORLD_DIM_OVERWORLD;
	arm(0);
	gstate.world_switch_pending = true;
	assert(!entity_local_player_flying(0));
	gstate.world_switch_pending = false;
	arm(0);
	tick(0, true, false, false);
	gstate.config_creative = false;
	assert(!entity_local_player_flying(0));
	assert(bits(bodies[0].vel[1]) == bits(0.0F));
	gstate.config_creative = true;
	arm(0);
	gstate.players[0].sleeping = true;
	assert(!entity_local_player_flying(0));
	arm(0);
	gstate.players[0].host_respawn_loading = true;
	assert(!entity_local_player_flying(0));
	arm(0);
	reset_player(0); /* allocator reuses the exact same body address */
	assert(!entity_local_player_flying(0));
	arm(0);
	gstate.world_loaded = false;
	assert(!entity_local_player_flying(0));
	gstate.world_loaded = true;
	puts("PASS landing/death/dimension/mode/sleep/respawn/reload reset");
}

static void check_split(void) {
	reset_player(0);
	reset_player(1);
	press(0, 1000);
	press(1, 1100);
	assert(!entity_local_player_flying(0));
	assert(!entity_local_player_flying(1));
	press(1, 1200);
	assert(entity_local_player_flying(1));
	assert(!entity_local_player_flying(0));
	/* Host portal/loading state cannot drop a guest in another live world. */
	gstate.world_switch_pending = true;
	gstate.world_loaded = false;
	assert(entity_local_player_flying(1));
	tick(1, false, true, false);
	assert(bits(bodies[1].vel[1]) == bits(-FLY_V));
	gstate.world_switch_pending = false;
	gstate.world_loaded = true;
	gstate.players[1].local_generation++;
	assert(!entity_local_player_flying(1));
	arm(1);
	gstate.players[1].local_gameplay_ready = false;
	assert(!entity_local_player_flying(1));
	puts("PASS independent split-screen gesture, motion and lifetime");
}

static void sneak_tap(unsigned slot) {
	input_sneak_toggle_step(&sneak_toggle[slot], false, true, false, false);
	input_sneak_toggle_step(&sneak_toggle[slot], true, true, false, false);
	input_sneak_toggle_step(&sneak_toggle[slot], false, true, false, false);
}

static void check_flight_sneak_release(void) {
	for(unsigned slot = 0; slot < 2; slot++) {
		arm(slot);
		sneak_tap(slot);
		float y = bodies[slot].pos[1];
		tick(slot, false, flight_test_sneak_latched(slot), false);
		assert(bits(bodies[slot].pos[1]) == bits(y - FLY_V));
		assert(flight_test_sneak_latched(slot)); /* Keep descending. */
		bodies[slot].pos[1] = 65.63F;
		tick(slot, false, flight_test_sneak_latched(slot), false);
		assert(bodies[slot].on_ground);
		assert(!flight_test_sneak_latched(slot));
		assert(!entity_local_player_flying(slot));

		/* A ground latch belongs to the player, not the flight. */
		reset_player(slot);
		sneak_tap(slot);
		press(slot, 1000);
		press(slot, 1200);
		assert(entity_local_player_flying(slot));
		bodies[slot].pos[1] = 65.63F;
		tick(slot, false, flight_test_sneak_latched(slot), false);
		assert(bodies[slot].on_ground);
		assert(flight_test_sneak_latched(slot));
		/* Switching that latch off and back on in flight transfers it to
		 * flight, so the new descent latch must be released. */
		bodies[slot].on_ground = false;
		press(slot, 1400);
		press(slot, 1600);
		assert(entity_local_player_flying(slot));
		sneak_tap(slot);
		assert(!flight_test_sneak_latched(slot));
		assert(entity_local_player_flying(slot));
		sneak_tap(slot);
		tick(slot, false, flight_test_sneak_latched(slot), false);
		assert(bodies[slot].on_ground);
		assert(!flight_test_sneak_latched(slot));
		flight_test_sneak_release(slot);

		/* Representative flight clears must also release their latch. */
		for(unsigned clear = 0; clear < 6; clear++) {
			arm(slot);
			sneak_tap(slot);
			switch(clear) {
			case 0: bodies[slot].on_ground = true; break;
			case 1: bodies[slot].health = 0; break;
			case 2: gstate.players[slot].local_generation++; break;
			case 3:
				press(slot, 1400);
				press(slot, 1600);
				break;
			case 4: gstate.config_creative = false; break;
			case 5: reset_player(slot); break;
			}
			assert(!entity_local_player_flying(slot));
			assert(!flight_test_sneak_latched(slot));
			gstate.config_creative = true;
		}
	}
	puts("PASS flight-only sneak latch released on landing; ground latch preserved");
}

static void survival_trace(bool remote, bool creative) {
	gstate.remote_session = remote;
	gstate.config_creative = creative;
	reset_player(0);
	for(unsigned t = 0; t < 48; t++) {
		press(0, 1000 + t * 50); /* Repeated double taps stay inert. */
		tick(0, t >= 24 && t < 27, t >= 35, t < 40);
		assert(!entity_local_player_flying(0));
		const float* vectors[] = {bodies[0].pos, bodies[0].vel};
		for(unsigned v = 0; v < 2; v++)
			for(unsigned axis = 0; axis < 3; axis++) {
				uint32_t got = bits(vectors[v][axis]);
				uint32_t want = survival_golden[t][v * 3 + axis];
				if(got != want)
					fprintf(stderr, "FAIL remote=%d creative=%d tick=%u component=%u: %08x != %08x\n",
						remote, creative, t, v * 3 + axis, got, want);
				assert(got == want);
			}
	}
	printf("PASS 48-tick pre-edit position/velocity tape remote=%d creative=%d\n",
		remote, creative);
}

/* Steady horizontal displacement per tick for an accel a on the airborne
 * chain: 0.98*a*(1 + 0.91/0.09). Measured over the last tick of a long hold. */
static float fly_steady_step(float accel) {
	return accel * FLY_STEADY_TICKS_PER_ACCEL;
}

/* Displacement on the n-th held tick from rest on the airborne chain
 * (d_n = v_{n-1} + 0.98a, v_n = 0.91 d_n): steady * (1 - 0.91^n). */
static float fly_step_after(float accel, unsigned n) {
	return fly_steady_step(accel) * (1.0F - powf(0.91F, (float)n));
}

static void expect_step(float step, float want, const char* what) {
	if(fabsf(step - want) >= 1e-3F)
		fprintf(stderr, "FAIL %s: measured %f, expected %f\n", what, step, want);
	assert(fabsf(step - want) < 1e-3F);
}

static float hold_forward_and_measure(unsigned slot, unsigned ticks) {
	float last = 0.0F;
	for(unsigned t = 0; t < ticks; t++) {
		float x0 = bodies[slot].pos[0], z0 = bodies[slot].pos[2];
		tick(slot, false, false, true);
		float dx = bodies[slot].pos[0] - x0, dz = bodies[slot].pos[2] - z0;
		last = sqrtf(dx * dx + dz * dz);
	}
	return last;
}

static void check_speed(void) {
	/* Default: 7.6 b/s -> 0.38 blocks per tick steady; tick 60 of a hold
	 * from rest is steady * (1 - 0.91^60) on Beta's airborne chain. */
	gstate.config_creative = true;
	arm(0);
	float accel = fly_accel_from_bps(FLY_SPEED_H_BPS_DEFAULT);
	float step = hold_forward_and_measure(0, 60);
	expect_step(step, fly_step_after(accel, 60), "default 7.6 b/s, tick 60");
	assert(fabsf(fly_steady_step(accel) - 0.38F) < 0.002F);
	assert(bits(bodies[0].vel[1]) == bits(0.0F)); /* level */

	/* END TO END through the rig's own path: stage_wii_dol.ps1 forwards
	 * `-Set creative.fly_speed_h_tenths=109` as `--cw-set key=109`
	 * (integer regex), hw_run_parse_args stores the int, main.c applies it
	 * with config_set_int (its hw_run_config_set_int wrapper = config_set_int
	 * + config_mark_ephemeral), and the flight bind reads it back with
	 * config_read_int. 109 -> 10.9 b/s (MC 1.0), 60 -> 6 b/s vertical. */
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	char err[256] = {0};
	char* argv[] = {"CaveWii_v2", "--cw-set", "creative.fly_speed_h_tenths=109",
					"--cw-set", "creative.fly_speed_v_tenths=60"};
	assert(hw_run_parse_args(&cfg, 5, argv, err, sizeof err));
	assert(cfg.cw_set_n == 2 && cfg.cw_set_malformed == 0);
	assert(strcmp(cfg.cw_set[0].key, FLY_SPEED_H_KEY) == 0 && cfg.cw_set[0].value == 109);
	assert(strcmp(cfg.cw_set[1].key, FLY_SPEED_V_KEY) == 0 && cfg.cw_set[1].value == 60);
	gstate.config_user.root = json_value_init_object();
	for(int i = 0; i < cfg.cw_set_n; i++)
		assert(config_set_int(&gstate.config_user, cfg.cw_set[i].key, cfg.cw_set[i].value));
	assert(config_read_int(&gstate.config_user, FLY_SPEED_H_KEY, -1) == 109);
	arm(0); /* reset_player rebinds the flight -> re-reads the keys */
	accel = fly_accel_from_bps(10.9F);
	step = hold_forward_and_measure(0, 60);
	expect_step(step, fly_step_after(accel, 60), "10.9 b/s key, tick 60");
	assert(fabsf(fly_steady_step(accel) - 0.545F) < 0.002F);
	tick(0, true, false, false);
	assert(bits(bodies[0].vel[1]) == bits(6.0F / 20.0F));

	/* The rig's regex refuses "7.6" and "7.6abc" before launch; a JSON
	 * string that somehow lands in config is not a number -> default. */
	assert(config_set_string(&gstate.config_user, FLY_SPEED_H_KEY, "7.6abc"));
	arm(0);
	step = hold_forward_and_measure(0, 60);
	expect_step(step, fly_step_after(fly_accel_from_bps(FLY_SPEED_H_BPS_DEFAULT), 60),
				"string key falls back to 7.6 b/s, tick 60");
	/* Out of range (300 tenths = 30 b/s > 20 cap; 0; negative) -> default. */
	const int bad[] = {300, 0, -5, 9};
	for(unsigned k = 0; k < 4; k++) {
		assert(config_set_int(&gstate.config_user, FLY_SPEED_H_KEY, bad[k]));
		arm(0);
		step = hold_forward_and_measure(0, 60);
		expect_step(step, fly_step_after(fly_accel_from_bps(FLY_SPEED_H_BPS_DEFAULT), 60),
					"out-of-range key falls back to 7.6 b/s, tick 60");
	}
	/* In-range edges are honoured: 10 (1.0 b/s) and 200 (20 b/s). */
	assert(config_set_int(&gstate.config_user, FLY_SPEED_H_KEY, 200));
	arm(0);
	step = hold_forward_and_measure(0, 60);
	expect_step(step, fly_step_after(fly_accel_from_bps(20.0F), 60), "200 tenths, tick 60");
	/* Online never reads the tunables: no flight at all. */
	gstate.remote_session = true;
	reset_player(0);
	press(0, 1000); press(0, 1200);
	assert(!entity_local_player_flying(0));
	gstate.remote_session = false;
	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	puts("PASS speed: 76 tenths default, --cw-set 109/60 end to end, junk/range fallback, no online");
}

/* Fake wall clock for the soak (the hold's duration, reports and chunk_wait
 * are wall time; tests must not sleep). */
static ptime_t s_fake_now;
static ptime_t fake_clock(void) { return s_fake_now; }
static void fake_advance_ms(unsigned ms) { s_fake_now = time_add_ms(s_fake_now, ms); }
/* One host tick that goes through entity_tick (the column gate) with the
 * clock advanced one 50 ms frame. */
static void host_tick_50ms(void) {
	fake_advance_ms(50);
	assert(!entity_tick(&bodies[0]));
}

static void check_fly_soak(void) {
	/* debug.fly_soak_minutes=1 arms flight on the host without a double tap,
	 * climbs to y >= 112, holds FORWARD level for one WALL minute, reports
	 * every 10 s, counts chunk waits, names a FAIL after a >5 s wait, and
	 * never arms twice in one process. */
	s_fly_clock = fake_clock;
	s_fake_now = time_add_ms((ptime_t){0}, 1000);
	gstate.config_creative = true;
	gstate.config_user.root = json_value_init_object();
	assert(config_set_int(&gstate.config_user, FLY_SOAK_KEY, 1));
	/* Vertical 20 b/s (1 b/tick) so the 42-block climb fits the fixture. */
	assert(config_set_int(&gstate.config_user, FLY_SPEED_V_KEY, 200));
	/* Nether: refused by name, consumed, no flight. */
	s_fly_soak_consumed = false;
	gstate.world.dimension = WORLD_DIM_NETHER;
	reset_player(0);
	tick(0, false, false, false);
	assert(!entity_local_player_flying(0) && s_fly_soak_consumed);
	assert(!s_flight[0].soak_active);
	gstate.world.dimension = WORLD_DIM_OVERWORLD;
	/* Overworld: arms, climbs, levels, moves, no stall. */
	s_fly_soak_consumed = false;
	reset_player(0);
	bodies[0].pos[0] = bodies[0].pos[2] = 96.5F; /* centre of the fixture */
	float x0 = bodies[0].pos[0], z0 = bodies[0].pos[2];
	fake_advance_ms(50);
	tick(0, false, false, false);
	assert(entity_local_player_flying(0) && s_flight[0].soak_active);
	assert(bits(bodies[0].vel[1]) == bits(1.0F)); /* climbing */
	unsigned t = 1;
	for(; t < 100 && bodies[0].pos[1] < FLY_SOAK_ALTITUDE; t++) {
		fake_advance_ms(50);
		tick(0, false, false, false);
	}
	assert(t >= 40 && t < 50);
	assert(bodies[0].pos[1] >= FLY_SOAK_ALTITUDE);
	fake_advance_ms(50);
	tick(0, false, false, false); t++;
	assert(bits(bodies[0].vel[1]) == bits(0.0F)); /* level from here on */
	float dx = bodies[0].pos[0] - x0, dz = bodies[0].pos[2] - z0;
	assert(sqrtf(dx * dx + dz * dz) > 8.0F); /* flew straight meanwhile (ramping) */
	assert(s_flight[0].soak_stalled_ticks == 0 && s_flight[0].soak_stalls == 0);
	for(unsigned k = 0; k < 60; k++, t++) {
		fake_advance_ms(50);
		tick(0, false, false, false);
	}
	assert(s_flight[0].soak_stalls == 0 && s_flight[0].wait_count == 0);
	assert(s_flight[0].soak_active && entity_local_player_flying(0));
	/* 10 s report: elapsed crosses 10 s on the next tick. */
	assert(s_flight[0].soak_reports == 0);
	fake_advance_ms(10000);
	tick(0, false, false, false);
	assert(s_flight[0].soak_reports == 1);
	float keep_x = bodies[0].pos[0], keep_z = bodies[0].pos[2];
	/* Displacement check (from 20 s wall time on): the expectation is built
	 * from SIMULATED level hold ticks (chunk waits and slow ticks do not
	 * count): ~104 hold ticks so far, ~42 of them climbing, minus the 20-tick
	 * ramp -> 0.8 x 0.38 x ~42 = ~13 blocks. A body that IS at least that far
	 * out passes; one back near the arm point (a circle) FAILs. The body is
	 * placed for both cases. */
	assert(s_flight[0].soak_displacement_fails == 0); /* only early reports so far */
	{
		float yaw = s_flight[0].soak_yaw;
		/* Engine forward for yaw rx is (sin rx, cos rx) in (x, z) (Beta's
		 * (-sin yaw, cos yaw) with yaw = -rx). */
		bodies[0].pos[0] = s_flight[0].soak_start_x + sinf(yaw) * 140.0F;
		bodies[0].pos[2] = s_flight[0].soak_start_z + cosf(yaw) * 140.0F;
		unsigned reports = s_flight[0].soak_reports;
		fake_advance_ms(10000); /* next report */
		tick(0, false, false, false);
		assert(s_flight[0].soak_reports == reports + 1);
		assert(s_flight[0].soak_displacement_fails == 0); /* 140 >= expected */
		/* Back at the arm point (what the Wii circle looked like): FAIL. */
		bodies[0].pos[0] = s_flight[0].soak_start_x + 3.0F;
		bodies[0].pos[2] = s_flight[0].soak_start_z;
		fake_advance_ms(10000);
		tick(0, false, false, false);
		assert(s_flight[0].soak_reports == reports + 2);
		assert(s_flight[0].soak_displacement_fails == 1);
		bodies[0].pos[0] = keep_x; bodies[0].pos[2] = keep_z;
	}
	/* FORCED UNLOADED COLUMN: park the body outside the fixture (x = -100,
	 * no chunk) and run the real entity_tick: the column gate holds it,
	 * chunk_wait starts, and after >5 s of wall time a FAIL is named. */
	bodies[0].pos[0] = -100.5F;
	host_tick_50ms();
	assert(s_flight[0].wait_active && !s_flight[0].wait_fail_reported);
	for(unsigned k = 0; k < 100; k++) /* 5.0 s of gated frames */
		host_tick_50ms();
	assert(s_flight[0].wait_active && !s_flight[0].wait_fail_reported);
	host_tick_50ms(); /* > 5 s */
	assert(s_flight[0].wait_fail_reported);
	for(unsigned k = 0; k < 20; k++)
		host_tick_50ms(); /* 6.1 s total: still one wait, reported once */
	assert(s_flight[0].wait_count == 0 && s_flight[0].soak_active);
	assert(bits(bodies[0].pos[0]) == bits(-100.5F)); /* the walk never ran */
	/* Chunks arrive: the body is back on loaded terrain, the walk runs and
	 * closes the wait with its wall duration. */
	bodies[0].pos[0] = keep_x; bodies[0].pos[2] = keep_z;
	fake_advance_ms(50);
	tick(0, false, false, false);
	assert(!s_flight[0].wait_active);
	assert(s_flight[0].wait_count == 1);
	assert(s_flight[0].wait_total_ms >= 6100 && s_flight[0].wait_total_ms <= 6200);
	assert(s_flight[0].wait_longest_ms == s_flight[0].wait_total_ms);
	/* A short second wait (1 s) counts but never FAILs. */
	bodies[0].pos[0] = -100.5F;
	for(unsigned k = 0; k < 20; k++)
		host_tick_50ms();
	assert(s_flight[0].wait_active && !s_flight[0].wait_fail_reported);
	bodies[0].pos[0] = keep_x;
	fake_advance_ms(50);
	tick(0, false, false, false);
	assert(s_flight[0].wait_count == 2 && s_flight[0].wait_longest_ms < s_flight[0].wait_total_ms);
	/* The minute ends on the wall clock, with the final report (which also
	 * FAILs displacement: the body is back near the arm point). */
	fake_advance_ms(60000);
	tick(0, false, false, false);
	assert(!s_flight[0].soak_active);
	/* Only the placed "circle" report failed: the chunk waits added no
	 * simulated level ticks, so the body's ~30 real blocks stayed above the
	 * ~13 expected on every later report, incl. the final one. */
	assert(s_flight[0].soak_displacement_fails == 1);
	assert(entity_local_player_flying(0)); /* flight itself stays on */
	tick(0, false, false, false);
	assert(bits(bodies[0].vel[1]) == bits(0.0F)); /* no held input any more */
	/* Consumed: no second arm. */
	reset_player(0);
	tick(0, false, false, false);
	assert(!entity_local_player_flying(0));
	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	s_fly_clock = time_get;
	/* Stall detector: fires exactly once after 100 near-zero steps (5 s),
	 * resets on any real step, and never fires on a moving flight. */
	uint32_t stalled = 0;
	for(unsigned k = 0; k < 99; k++)
		assert(!fly_soak_observe_step(&stalled, 0.01F));
	assert(fly_soak_observe_step(&stalled, 0.01F));
	for(unsigned k = 0; k < 50; k++)
		assert(!fly_soak_observe_step(&stalled, 0.0F)); /* reported once */
	assert(!fly_soak_observe_step(&stalled, 0.38F) && stalled == 0);
	for(unsigned k = 0; k < 500; k++)
		assert(!fly_soak_observe_step(&stalled, 0.3F));
	puts("PASS fly soak: Nether refused, climbs to y>=112, wall-clock minute, 10 s report, "
		 "chunk_wait counted + FAIL >5 s, stall detector");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	/* 192 x 192 columns: the speed checks hold FORWARD for 60 ticks (~23
	 * blocks) from (8.5, 8.5), and the fly-soak check climbs for ~280 ticks
	 * (~100 blocks) from the centre; both must stay inside loaded terrain. */
	for(int x = 0; x < 192; x++)
		for(int z = 0; z < 192; z++)
			for(int y = 63; y < 124; y++) /* air to 123: the soak climbs to 112 */
				world_set_block(&gstate.world, x, y, z,
					(struct block_data){.type = y == 63 ? BLOCK_STONE : BLOCK_AIR}, false);
	gstate.world_loaded = true;
	survival_trace(false, false);
	survival_trace(true, false);
	survival_trace(true, true); /* Stale creative bit must never enable MP. */
	gstate.remote_session = false;
	check_toggle();
	check_motion();
	check_speed();
	check_fly_soak();
	check_lifecycle();
	check_split();
	check_flight_sneak_release();
	puts("PASS test_creative_flight");
	return 0;
}
