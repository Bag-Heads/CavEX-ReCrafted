/* Copyright (c) 2026 CaveWii_v2 contributors */
/* FIRE-OVERLAY (B48-BUGS-DIAG bug 2): in single player the host's first-person
 * flame overlay reads players[0].local_player->on_fire (main.c's
 * fire_overlay_visible). Beta keeps that flag in step with the authoritative
 * fire counter every tick (Entity.onEntityUpdate:227 sets flag 0 to
 * "fire counter > 0"), and the overlay is drawn when the player is burning
 * (ItemRenderer.java:281), which is the counter > 0 or flag 0 set
 * (Entity:1018-1019). Water clears fire (counter to 0) at
 * Entity.onEntityUpdate:168/196; lava ignites (counter to 600) at :237; the
 * burning box ignites at moveEntity:480-496.
 *
 * Before this fix the solo client copy had ONE writer: the input handoff
 * (login / world switch / dimension / respawn). The per-tick publisher was
 * split-only, so a burn at a portal stuck on forever (even in water) and a
 * real burn in normal play showed no flames at all.
 *
 * Cases (no guest, no split, no portal, no login after the first ack):
 *   (a) server fire set > 0                -> overlay flag on after the tick;
 *   (s) steady burning                      -> ZERO further messages (on change
 *                                              only: no per-tick RPC traffic);
 *   (w) player stands in water              -> the tick that quenches fire also
 *                                              clears the flag;
 *   (l) lava at the feet, no handoff        -> flag on the tick fire goes > 0;
 *   (o) fire burns out                      -> flag off the same tick;
 *   (f) a fire block ignites the player     -> flag on, no handoff;
 *   (h) handoff latched true (portal while burning), server not burning
 *       -> the epoch edge resends, flag off;
 *   (r) remote MP route: the CRPC_LOCAL_PLAYER_FIRE{owner 0} built from our
 *       own Packet40 flag-0 bit (server_remote_protocol.c, test_mp_effects)
 *       installs and clears the same host flag.
 * Non-aborting checks so a RED run lists every failing case. */
#ifndef CAVEWII_SERVER_LOCAL_TEST
#define CAVEWII_SERVER_LOCAL_TEST 1
#endif
#include "support/split_residency_fixture.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "item/items.h"
#include "item/recipe.h"
#include <stdio.h>

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}

static unsigned markers;
static uint32_t update_done;
static unsigned fire_msgs;
static int last_fire = -1;

static void consumed(const struct client_rpc* rpc, void* unused) {
	(void)unused;
	if(rpc->type == CRPC_PLAYER_POS && rpc->payload.player_pos.input_epoch)
		markers++;
	if(rpc->type == CRPC_LOCAL_PLAYER_FIRE
	   && rpc->payload.local_player_fire.owner == 0) {
		fire_msgs++;
		last_fire = rpc->payload.local_player_fire.on_fire;
	}
}
static void* update_server(void* ptr) {
	server_local_test_update_once(ptr);
	__atomic_store_n(&update_done, 1, __ATOMIC_RELEASE);
	return NULL;
}
static void step(struct server_local* s) {
	struct thread worker;
	update_done = 0;
	assert(thread_create(&worker, update_server, s, 64));
	ptime_t start = time_get();
	while(!__atomic_load_n(&update_done, __ATOMIC_ACQUIRE)) {
		clin_update_drain();
		assert(time_diff_s(start, time_get()) < 20);
		thread_msleep(1);
	}
	thread_join(&worker);
	clin_update_drain();
}
static int consumer_running;
static void* consumer_entry(void* unused) {
	(void)unused;
	while(__atomic_load_n(&consumer_running, __ATOMIC_ACQUIRE)) {
		clin_update_drain();
		thread_msleep(1);
	}
	return NULL;
}
/* One PRODUCTION-SHAPED server step (FIRE-OVERLAY r3). The server thread's
 * step is: server_local_update (whose update_body begins with ONE nonblocking
 * clin_rpc_flush_pending, "order 2: deliver last tick's pending output
 * first"), then ONE nonblocking clin_rpc_flush_pending before the inter-tick
 * sleep (server_local.c thread loop); neither flush waits or loops, so an
 * envelope deferred under a full 16-token inbox stays in the ring until a
 * later flush finds a free token. The client (main thread) drains the inbox
 * concurrently with the step (the consumer thread here) and during the sleep
 * (the final drain). Nothing here drains the server-side ring by force, so a
 * real backpressure delay is visible to the checks below. */
static void tick_client(struct server_local* s, bool client_drains) {
	struct thread consumer;
	if(client_drains) {
		__atomic_store_n(&consumer_running, 1, __ATOMIC_RELEASE);
		assert(thread_create(&consumer, consumer_entry, NULL, 64));
	}
	server_local_test_update_once(s);
	(void)clin_rpc_flush_pending(); /* order 2: before the inter-tick sleep */
	if(client_drains) {
		__atomic_store_n(&consumer_running, 0, __ATOMIC_RELEASE);
		thread_join(&consumer);
		clin_update_drain(); /* client frames during the inter-tick sleep */
	}
}
static void tick(struct server_local* s) {
	tick_client(s, true);
}
static void stream_to_marker(struct server_local* s) {
	unsigned before = markers;
	for(unsigned i = 0; i < 2000 && markers == before; i++)
		step(s);
	assert(markers == before + 1 && s->input_ack_pending);
}
static void acknowledge(struct server_local* s) {
	screen_load_world.update(&screen_load_world, 30.0f);
	clin_update_input_readiness();
	step(s);
	assert(!s->input_ack_pending && !s->stream_recovery_epoch);
	assert(s->input_epoch_counter != 0);
}

/* A sealed pocket at the host's column (feet y=4, head y=5, column 0,0). */
static void set_cell(struct server_local* s, int y, uint8_t type) {
	(void)server_world_set_block(
		&s->worlds[0], 0, y, 0, (struct block_data) {.type = type});
}
static void seal_pocket(struct server_local* s) {
	const struct block_data stone = {.type = BLOCK_STONE};
	for(int y = 4; y <= 5; y++) {
		set_cell(s, y, BLOCK_AIR);
		(void)server_world_set_block(&s->worlds[0], 1, y, 0, stone);
		(void)server_world_set_block(&s->worlds[0], -1, y, 0, stone);
		(void)server_world_set_block(&s->worlds[0], 0, y, 1, stone);
		(void)server_world_set_block(&s->worlds[0], 0, y, -1, stone);
	}
	(void)server_world_set_block(&s->worlds[0], 0, 3, 0, stone);
	(void)server_world_set_block(&s->worlds[0], 0, 6, 0, stone);
}
static bool host_flag(void) {
	return gstate.players[0].local_player
		&& gstate.players[0].local_player->on_fire;
}
/* Stated delivery bound, in server steps AFTER the step whose tick changed the
 * fire state, while the client keeps draining: an envelope deferred in step N
 * leaves at the latest at step N+1's opening order-2 flush (the client drained
 * the inbox during N's sleep), so 1. Each extra step is a production-shaped
 * step with the simulation paused (the flushes and the client drain still
 * run), so the fire state cannot move while the flag is being awaited; the
 * flag is read after EVERY step. */
#define FLAG_BOUND_STEPS 1u
static unsigned delay_hist[FLAG_BOUND_STEPS + 2];
static unsigned flag_delay(struct server_local* s, bool want) {
	unsigned extra = 0;
	while(host_flag() != want && extra <= FLAG_BOUND_STEPS) {
		const bool was = s->paused;
		s->paused = true;
		tick(s);
		s->paused = was;
		extra++;
	}
	if(host_flag() != want)
		extra = FLAG_BOUND_STEPS + 1; /* not delivered within the bound */
	delay_hist[extra]++;
	return extra;
}
static void check_flag(struct server_local* s, bool want, const char* label) {
	const unsigned d = flag_delay(s, want);
	printf("     delay %u step(s): %s\n", d, label);
	check(d <= FLAG_BOUND_STEPS, label);
}
static void reset_host(struct server_local* s) {
	s->player.x = s->player.z = 0.5;
	s->player.y = 4.0 + PLAYER_EYE_HEIGHT;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.fire = -PLAYER_FIRE_RESISTANCE;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	assert(clin_init() && svin_init());
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});
	clin_test_set_consume_observer(consumed, NULL);

	struct server_local* s = split_fixture();
	s->paused = true;
	stream_to_marker(s);
	acknowledge(s);
	s->thread_started = true;
	assert(!s->guest_actor && !s->guest_gameplay && !s->split_enabled);
	assert(gstate.players[0].local_player);
	struct server_player* host = &s->player;
	assert(host->finished_loading);
	const uint64_t epoch0 = s->input_epoch_counter;

	seal_pocket(s);
	reset_host(s);
	s->paused = false;
	for(unsigned i = 0; i < 3; i++)
		tick(s);
	check_flag(s, false, "baseline: solo host not burning -> flag off");

	/* (a) */
	host->fire = 600;
	fire_msgs = 0;
	tick(s);
	check(host->fire > 0, "(a) fixture: server fire > 0");
	check_flag(s, true, "(a) solo host set on fire -> overlay flag on");
	check(fire_msgs == 1, "(a) exactly one CRPC_LOCAL_PLAYER_FIRE");

	/* (s) */
	fire_msgs = 0;
	for(unsigned i = 0; i < 10; i++)
		tick(s);
	check(host_flag() && fire_msgs == 0,
		"(s) steady burning -> flag stays on, ZERO messages over 10 ticks");

	/* (w) water at feet and head quenches on the next tick. */
	check(host_flag(), "(w) precondition: flag on before entering water");
	set_cell(s, 4, BLOCK_WATER_STILL);
	set_cell(s, 5, BLOCK_WATER_STILL);
	tick(s);
	check(host->fire <= 0, "(w) fixture: water quenched the server fire");
	check_flag(s, false, "(w) in water -> flag off once the quench is published");
	set_cell(s, 4, BLOCK_AIR);
	set_cell(s, 5, BLOCK_AIR);
	reset_host(s);
	tick(s);

	/* (l) lava at the feet, no portal / login / respawn. */
	set_cell(s, 4, BLOCK_LAVA_STILL);
	bool lit = false;
	for(unsigned i = 0; i < 5 && !lit; i++) {
		tick(s);
		lit = host->fire > 0;
	}
	if(lit)
		check_flag(s, true, "(l) lava burn without any handoff -> flag on");
	set_cell(s, 4, BLOCK_AIR);
	check(lit, "(l) fixture: lava set the server fire > 0");
	check(s->input_epoch_counter == epoch0,
		"(l) no input handoff happened (epoch unchanged)");

	/* (o) burns out. */
	check(host_flag(), "(o) precondition: flag on before the burn-out");
	host->fire = 1;
	host->health = MAX_PLAYER_HEALTH;
	tick(s);
	check(host->fire <= 0, "(o) fixture: server fire burned out");
	check_flag(s, false, "(o) fire ends -> flag off");

	/* (f) a fire block in the burning box (moveEntity:480-496). */
	reset_host(s);
	set_cell(s, 4, BLOCK_FIRE);
	lit = false;
	for(unsigned i = 0; i < 60 && !lit; i++) {
		struct block_data b;
		if(server_world_get_block(&s->worlds[0], 0, 4, 0, &b)
		   && b.type != BLOCK_FIRE)
			set_cell(s, 4, BLOCK_FIRE);
		host->health = MAX_PLAYER_HEALTH;
		tick(s);
		lit = host->fire > 0;
	}
	if(lit)
		check_flag(s, true, "(f) fire-block burn -> flag on, no handoff");
	set_cell(s, 4, BLOCK_AIR);
	check(lit, "(f) fixture: a fire block ignited the server fire");

	/* (h) the original #48 symptom: the handoff latched true (portal while
	 * burning), the server body is not burning -> must clear. */
	reset_host(s);
	tick(s);
	check_flag(s, false, "(h) setup: flag off");
	gstate.players[0].local_player->on_fire = true;
	s->input_epoch_counter++;
	tick(s);
	check_flag(s, false,
		"(h) handoff-latched flame + non-burning server -> flag off");

	/* (bp) FIRE-OVERLAY r3: deterministic backpressure. The 16 inbox tokens
	 * are used up (zero-velocity filler envelopes the client has not drained:
	 * a stalled main thread), the fire state changes, and the step that
	 * publishes it runs with NO client drain, so the publish must take the
	 * deferred ring. The flag is read after that step, after the client
	 * catches up (its frames during the sleep), and after every following
	 * production-shaped step. Bound: visible after at most FLAG_BOUND_STEPS
	 * steps after the stalled one; never lost, never duplicated, never left
	 * wrong. Both edges: ignite, then extinguish (burn-out). */
	reset_host(s);
	tick(s);
	check_flag(s, false, "(bp) setup: flag off");
	unsigned bp_delay[2] = {99u, 99u};
	for(unsigned edge = 0; edge < 2; edge++) {
		const bool want = edge == 0;
		uint32_t pending = 0, exhausted0 = 0, exhausted1 = 0, prev = 0;
		clin_rpc_pending_stats(NULL, NULL, NULL, &exhausted0);
		unsigned fillers = 0;
		for(;;) {
			clin_rpc_pending_stats(&prev, NULL, NULL, NULL);
			clin_rpc_send(&(struct client_rpc) {
				.type = CRPC_LOCAL_PLAYER_VELOCITY,
				.payload.local_player_velocity = {.owner = 0, .add = true}});
			fillers++;
			clin_rpc_pending_stats(&pending, NULL, NULL, NULL);
			if(pending == prev + 1)
				break; /* deferred with nothing delivered: no free token */
			assert(fillers < 64);
		}
		printf("     (bp) edge %u: %u filler envelope(s) until the inbox "
			"was full; ring %u\n", edge, fillers, pending);
		fire_msgs = 0;
		host->health = MAX_PLAYER_HEALTH;
		host->fire = want ? 600 : 1; /* 1 -> burns out this tick */
		s->paused = false;
		tick_client(s, false); /* the publishing step, client stalled */
		check(want ? host->fire > 0 : host->fire <= 0,
			want ? "(bp) fixture: server ignited" : "(bp) fixture: burned out");
		clin_rpc_pending_stats(&pending, NULL, NULL, &exhausted1);
		check(host_flag() == !want && fire_msgs == 0 && pending > 0,
			"(bp) stalled step: the publish is deferred, flag still old");
		clin_update_drain(); /* the client catches up during the sleep */
		check(host_flag() == !want && fire_msgs == 0,
			"(bp) client caught up: the publish is still in the server ring "
			"(no step has flushed it yet)");
		unsigned steps = 0;
		s->paused = true; /* hold the fire state while awaiting the flag */
		while(host_flag() != want && steps < 5) {
			tick(s);
			steps++;
			printf("     (bp) edge %u: after step %u flag %d\n", edge, steps,
				host_flag());
		}
		bp_delay[edge] = steps;
		check(host_flag() == want && steps <= FLAG_BOUND_STEPS,
			want ? "(bp) ignite under backpressure -> flag on within the bound"
				 : "(bp) burn-out under backpressure -> flag off within the "
				   "bound");
		for(unsigned i = 0; i < 5; i++)
			tick(s);
		check(host_flag() == want && fire_msgs == 1,
			"(bp) exactly one publish delivered, final flag correct");
		check(exhausted1 == exhausted0,
			"(bp) no exhaustion wait (the ring absorbed the stall)");
		s->paused = false;
	}
	printf("     MEASURED (bp): flag visible %u server step(s) after the "
		"publishing step under a full inbox (ignite), %u (extinguish)\n",
		bp_delay[0], bp_delay[1]);
	printf("     MEASURED (normal checks): delay histogram 0 steps: %u, "
		"1 step: %u, beyond bound: %u\n", delay_hist[0], delay_hist[1],
		delay_hist[2]);

	/* (r) remote route consumer: the owner-0 RPC built from Packet40 bit 0. */
	clin_process(&(struct client_rpc) {.type = CRPC_LOCAL_PLAYER_FIRE,
		.payload.local_player_fire = {.owner = 0, .on_fire = true}});
	check(host_flag(), "(r) remote metadata flag 0 bit 0 set -> flag on");
	clin_process(&(struct client_rpc) {.type = CRPC_LOCAL_PLAYER_FIRE,
		.payload.local_player_fire = {.owner = 0, .on_fire = false}});
	check(!host_flag(), "(r) remote metadata flag 0 bit 0 clear -> flag off");

	s->paused = true;
	split_destroy(s);
	if(failures) {
		printf("test_solo_fire_flag: %u FAILED\n", failures);
		return 1;
	}
	puts("test_solo_fire_flag: PASS");
	return 0;
}
