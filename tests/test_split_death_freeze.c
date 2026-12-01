/* SPLIT-DEATH-FREEZE, round 0: EVIDENCE ONLY (no product change, no verdict
 * on the product: the checks below are setup checks; everything after the
 * Respawn press is recorded and printed).
 *
 * The real sequence: the routed world (slot 0) is the Nether and the host
 * stands in it (what a solo portal trip, or loading a Nether save, leaves);
 * a guest is admitted by the real Join. The guest then stands in the
 * Overworld (real A2-T transfer) or stays in the Nether. The host dies (the
 * production health writer) and presses Respawn (the real SRPC_RESPAWN).
 * For 400 real server updates, per tick: the host's health / dimension /
 * position / loading state, whether a real host movement sample and a real
 * guest movement sample are applied, whether a real dig by each is applied
 * (ticks 5, 100, 300), the world clock, the death-switch retries. At tick 400
 * the guest sends the real Leave; 400 more ticks show what ends it.
 *
 *   argv[1] other_dim | same_dim
 *   argv[2] far (world spawn 2000 blocks away, test_checkpoint_order's
 *           death_* fixture) | near (world spawn in the region the guest's
 *           Overworld holds open)
 * One case per process (the owner-swap admission harness). */
#include "support/owner_swap_harness.h"
#include "network/server_transfer.h"

#ifdef _WIN32
#include <direct.h>
#define SDF_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define SDF_MKDIR(p) mkdir(p, 0777)
#endif

static unsigned begin_switch_msgs, load_failed_msgs, respawn_retry_msgs,
	respawn_other_msgs, set_health_msgs, world_reset_msgs, fresh_handoffs;
static void sdf_consumed(const struct client_rpc* rpc, void* unused) {
	consumed(rpc, unused);
	if(rpc->type == CRPC_BEGIN_WORLD_SWITCH)
		begin_switch_msgs++;
	if(rpc->type == CRPC_LOAD_FAILED)
		load_failed_msgs++;
	if(rpc->type == CRPC_PLAYER_POS && rpc->payload.player_pos.input_epoch
	   && rpc->payload.player_pos.fresh_body)
		fresh_handoffs++;
	if(rpc->type == CRPC_WORLD_RESET)
		world_reset_msgs++;
	if(rpc->type == CRPC_PLAYER_SET_HEALTH)
		set_health_msgs++;
	if(rpc->type == CRPC_HOST_RESPAWN) {
		if(rpc->payload.host_respawn.result == HOST_RESPAWN_RETRY)
			respawn_retry_msgs++;
		else
			respawn_other_msgs++;
	}
}

/* split_fixture + admitted_fixture with slot 0 = the Nether (the same
 * construction as test_checkpoint_order.c's nether_admitted_fixture). */
static struct server_local* nether_admitted(bool far_spawn) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset.dimension = WORLD_DIM_NETHER});
	test_fixture_dir("test_split_death_freeze", split_path, sizeof(split_path));
	SDF_MKDIR(split_path);
	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	string_t path;
	string_init_set_str(path, split_path);
	assert(level_archive_create_new(&s->level, path, 12345, (vec3) {0, 4, 0}));
	assert(server_world_create_with_populate_scratch(
		&s->worlds[0], path, WORLD_DIM_NETHER, 12345, true,
		s->world_populate_scratch));
	string_clear(path);
	s->worlds[0].local = s; /* the routed slot (the Nether here) */
	s->worlds[0].session = s;
	s->player.has_pos = true;
	s->player.finished_loading = false;
	s->player.x = s->player.z = 0.5;
	s->player.y = 4.0 + PLAYER_EYE_HEIGHT;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->player.dimension = WORLD_DIM_NETHER;
	if(far_spawn) {
		s->player.spawn_x = 2000;
		s->player.spawn_y = 4;
		s->player.spawn_z = 2000;
	} else {
		s->player.spawn_x = 0;
		s->player.spawn_y = 4;
		s->player.spawn_z = 0;
	}
	s->autosave_ticks = 0;
	s->far_view_distance = MAX_VIEW_DISTANCE + 1;
	b1_bind_client_world(&s->worlds[0]);
	s->paused = true;
	s->split_view_radius = 4;
	stream_to_marker(s);
	acknowledge(s);
	s->thread_started = true;
	enable_split(s);
	guest_attach(s);
	guest_body_home(s);
	struct client_session* guest_client = &gstate.players[1];
	assert(client_session_request_local_gameplay(guest_client));
	pump_handshake(s);
	assert(s->guest_gameplay && s->guest_actor
		   && s->guest_actor->finished_loading);
	assert(s->player.has_pos && s->player.finished_loading);
	return s;
}

static void live_tick(struct server_local* s) {
	bool was = s->paused;
	s->paused = false;
	client_acks_marker(s); /* the real client's load-screen acknowledgement */
	tick(s);
	s->paused = was;
}

/* A real movement sample (+0.05 on x, echoing the body's token).
 * 1 applied, 0 dropped, -1 the queue refused it. */
static int try_move(struct server_local* s, struct server_player* p) {
	double before = p->x;
	struct server_rpc call = pose_sample(p->x + 0.05, p->y, p->z, true,
										 p->correction_seq);
	if(p == &s->player) {
		if(!svin_rpc_send(&call))
			return -1;
	} else if(!svin_rpc_send_from(guest_source(s), &call))
		return -1;
	drain_server(s);
	return p->x != before;
}

/* A real finished dig of the first solid block under/next to the body in its
 * own world. 1 the block is gone, 0 it is still there, -1 nothing to dig
 * (no world / unloaded column) or the queue refused the call. */
static int try_dig(struct server_local* s, struct server_player* p,
				   unsigned k) {
	struct server_world* w = server_local_world_of(s, p);
	if(!w)
		return -1;
	int x = (int)floor(p->x) + 1 + (int)(k % 3);
	int z = (int)floor(p->z) + 1 + (int)(k / 3);
	int feet = (int)floor(p->y - PLAYER_EYE_HEIGHT);
	struct block_data b = {0};
	int y = feet;
	bool found = false;
	for(; y >= feet - 3 && y >= 0; y--)
		if(server_world_get_block(w, x, y, z, &b) && b.type != BLOCK_AIR) {
			found = true;
			break;
		}
	if(!found)
		return -1;
	struct server_rpc dig = {.type = SRPC_BLOCK_DIG,
		.payload.block_dig = {.finished = true, .x = x, .y = y, .z = z,
			.side = SIDE_TOP}};
	if(p == &s->player) {
		if(!svin_rpc_send(&dig))
			return -1;
	} else if(!svin_rpc_send_from(guest_source(s), &dig))
		return -1;
	drain_server(s);
	return server_world_get_block(w, x, y, z, &b) && b.type == BLOCK_AIR;
}

static void state_row(const char* tag, unsigned t, struct server_local* s) {
	const struct server_player* h = &s->player;
	const struct server_player* g = s->guest_actor;
	printf("%s t=%3u host: health %d dim %d pos %.1f %.1f %.1f has_pos %d "
		   "loading_done %d | slot0 dim %d | switch_phase %d death_pending %d "
		   "retry_delay %d ack_pending %u | world_time %llu | guest: %s health %d "
		   "pos %.2f %.2f\n",
		   tag, t, (int)h->health, (int)h->dimension, h->x, h->y, h->z,
		   (int)h->has_pos, (int)h->finished_loading,
		   h->has_pos ? (int)s->worlds[0].dimension : 99,
		   (int)s->world_switch_phase, (int)s->death_world_evict,
		   (int)s->death_world_retry_delay, (unsigned)s->input_ack_pending,
		   (unsigned long long)s->world_time, g ? "attached" : "gone",
		   g ? (int)g->health : 0, g ? g->x : 0.0, g ? g->z : 0.0);
}

int main(int argc, char** argv) {
	(void)split_populate;
	(void)split_fixture;
	const char* which = argc > 1 ? argv[1] : "";
	const char* spawn = argc > 2 ? argv[2] : "";
	/* SDF r2 modes: "second" = after the first respawn, the host dies again
	 * at the Overworld spawn (it now lives in a secondary Overworld slot);
	 * "refused" = the Overworld cannot be admitted (carve headroom 0) until
	 * t=200, then headroom returns. */
	const char* mode = argc > 3 ? argv[3] : "";
	bool same = !strcmp(which, "same_dim");
	bool far_spawn = !strcmp(spawn, "far");
	bool second = !strcmp(mode, "second");
	bool refused = !strcmp(mode, "refused");
	if((!same && strcmp(which, "other_dim"))
	   || (!far_spawn && strcmp(spawn, "near"))
	   || (*mode && !second && !refused) || (refused && !same)) {
		fprintf(stderr, "usage: %s other_dim|same_dim far|near [second|refused]\n",
				argv[0]);
		return 2;
	}
	harness_init();
	clin_test_set_consume_observer(sdf_consumed, NULL);
	struct server_local* s = nether_admitted(far_spawn);
	string_set_str(s->level_name, split_path);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	if(same) {
		body_stand_at(g, h->x + 8.0, h->z);
	} else {
		uint32_t id = 0;
		assert(server_transfer_request(s, g, WORLD_DIM_OVERWORLD, &id)
			   == SERVER_TRANSFER_OK);
		enum server_transfer_state st = server_transfer_state_of(s, id);
		for(unsigned i = 0; i < 4000 && st != SERVER_TRANSFER_COMMITTED
			&& st != SERVER_TRANSFER_ROLLED_BACK; i++) {
			live_tick(s);
			st = server_transfer_state_of(s, id);
		}
		check(st == SERVER_TRANSFER_COMMITTED, "setup: the guest's transfer committed");
	}
	struct server_world* gw = server_local_world_of(s, g);
	check(s->worlds[0].dimension == WORLD_DIM_NETHER
			  && server_local_world_of(s, h) == &s->worlds[0] && gw
			  && (same ? gw == &s->worlds[0]
					   : gw != &s->worlds[0] && gw->dimension == WORLD_DIM_OVERWORLD),
		  same ? "setup: host and guest both in the Nether (slot 0)"
			   : "setup: host in the Nether (slot 0), guest in the Overworld");
	if(failures)
		return harness_result("test_split_death_freeze", which);

	/* Baseline, both alive: the same probes work. */
	for(int t = 0; t < 5; t++)
		live_tick(s);
	uint64_t time0 = s->world_time;
	int bh_move = try_move(s, h), bg_move = try_move(s, g);
	int bh_dig = try_dig(s, h, 0), bg_dig = try_dig(s, g, 0);
	for(int t = 0; t < 20; t++)
		live_tick(s);
	printf("BASELINE (both alive, 20 ticks): host move %d dig %d | guest move %d "
		   "dig %d | world_time +%llu\n", bh_move, bh_dig, bg_move, bg_dig,
		   (unsigned long long)(s->world_time - time0));
	check(bh_move == 1 && bg_move == 1 && s->world_time - time0 >= 20,
		  "setup: before the death both bodies move and the clock runs");

	/* The death and the Respawn press. */
	if(refused)
		server_transfer_test_set_carve_free(0); /* below the 1 MiB headroom */
	check(server_local_set_player_health(s, 0) && h->health <= 0,
		  "setup: the host dies in the Nether");
	for(int t = 0; t < 3; t++)
		live_tick(s); /* the death-screen dwell */
	counters_reset();
	begin_switch_msgs = load_failed_msgs = respawn_retry_msgs
		= respawn_other_msgs = set_health_msgs = world_reset_msgs
		= fresh_handoffs = 0;
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	host_send(s, &respawn);
	state_row("AFTER-RESPAWN-PRESS", 0, s);

	enum { TICKS = 400, AFTER = 400 };
	unsigned h_moved = 0, h_dropped = 0, g_moved = 0, g_dropped = 0,
		retries = 0, time_ticks = 0, presses = 1, respawned_at = 0,
		slot0_ow_at = 0, loaded_at = 0, h_first_move = 0;
	int h_dig[3] = {-2, -2, -2}, g_dig[3] = {-2, -2, -2};
	int prev_delay = s->death_world_retry_delay;
	bool prev_pending = s->death_world_evict;
	const unsigned last_tick = second ? TICKS : TICKS + AFTER;
	for(unsigned t = 1; t <= last_tick; t++) {
		if(refused && t == 200)
			server_transfer_test_set_carve_free(SIZE_MAX); /* headroom returns */
		if(t == TICKS + 1 && s->guest_actor) {
			/* What ends it? The guest's real Leave. */
			struct server_rpc leave = {.type = SRPC_LOCAL_GUEST,
				.payload.local_guest = {.ticket = s->guest_ticket,
					.action = LOCAL_GUEST_LEAVE, .owner = 1,
					.generation = s->guest_generation}};
			bool queued = svin_rpc_send_from(guest_source(s), &leave);
			drain_server(s);
			printf("LEAVE at t=%u: queued %d, guest %s\n", t, (int)queued,
				   s->guest_actor ? "STILL ATTACHED" : "released");
			g = s->guest_actor;
			if(!g) {
				client_session_clear_windows(&gstate.players[1]);
				memset(&gstate.players[1], 0, sizeof(gstate.players[1]));
				gstate.players[1].visible_window = -1;
			}
			state_row("AFTER-LEAVE", t, s);
		}
		/* A dead host presses Respawn again every 50 ticks (a player would). */
		if(h->health <= 0 && t % 50 == 0) {
			host_send(s, &respawn);
			presses++;
		}
		uint64_t before = s->world_time;
		if(h->has_pos) {
			int m = try_move(s, h);
			if(t <= TICKS) {
				h_moved += m == 1;
				h_dropped += m != 1;
				if(m == 1 && !h_first_move)
					h_first_move = t;
			}
		} else if(t <= TICKS)
			h_dropped++;
		if(g && t <= TICKS) {
			int m = try_move(s, g);
			g_moved += m == 1;
			g_dropped += m != 1;
		}
		if(t == 5 || t == 100 || t == 300) {
			int k = t == 5 ? 0 : t == 100 ? 1 : 2;
			h_dig[k] = h->has_pos ? try_dig(s, h, 3 + (unsigned)k) : -1;
			g_dig[k] = g ? try_dig(s, g, 3 + (unsigned)k) : -1;
		}
		live_tick(s);
		if(t <= TICKS && s->world_time != before)
			time_ticks++;
		if(t <= TICKS && (s->death_world_retry_delay > prev_delay
						  || (s->death_world_evict && !prev_pending)))
			retries++;
		prev_delay = s->death_world_retry_delay;
		prev_pending = s->death_world_evict;
		if(!respawned_at && h->health > 0)
			respawned_at = t;
		if(!slot0_ow_at && h->has_pos
		   && s->worlds[0].dimension == WORLD_DIM_OVERWORLD)
			slot0_ow_at = t;
		if(!loaded_at && h->has_pos && h->finished_loading && h->health > 0
		   && !s->death_world_evict && !s->input_ack_pending
		   && !s->a2w_host_presentation
		   && s->world_switch_phase == SERVER_WORLD_SWITCH_IDLE)
			loaded_at = t;
		if(t == 1 || t == 2 || t == 21 || t == 22 || t % 100 == 0
		   || t == TICKS + 1 || t == TICKS + 2 || t == TICKS + 25)
			state_row("TICK", t, s);
	}
	printf("SUMMARY %s spawn=%s, ticks 1..%d after the Respawn press, guest attached:\n",
		   which, spawn, (int)TICKS);
	printf("  host body: fresh health at t=%u (0 = never); host movement samples "
		   "applied %u / dropped %u (first applied at t=%u); host digs "
		   "(t=5,100,300) %d %d %d\n", respawned_at, h_moved, h_dropped,
		   h_first_move, h_dig[0], h_dig[1], h_dig[2]);
	printf("  guest: movement samples applied %u / dropped %u; digs %d %d %d\n",
		   g_moved, g_dropped, g_dig[0], g_dig[1], g_dig[2]);
	printf("  world clock advanced on %u of %d ticks; death-switch retries %u; "
		   "Respawn presses %u\n", time_ticks, (int)TICKS, retries, presses);
	printf("  to the host's screen: BEGIN_WORLD_SWITCH %u, WORLD_RESET %u, "
		   "SET_HEALTH %u, HOST_RESPAWN retry %u / other %u, LOAD_FAILED %u, "
		   "HUD toasts %u (last '%s')\n", begin_switch_msgs, world_reset_msgs,
		   set_health_msgs, respawn_retry_msgs, respawn_other_msgs,
		   load_failed_msgs, hud_msgs, last_hud);
	printf("  after the guest's Leave at t=%d: slot 0 is the Overworld at t=%u, "
		   "host playable (loaded, switch idle) at t=%u (0 = never within %d)\n",
		   (int)TICKS + 1, slot0_ow_at, loaded_at, (int)(TICKS + AFTER));
	state_row("END", TICKS + AFTER, s);
	/* SDF fix judgments (ticks 1..400, the guest attached the whole time).
	 * The world never stops for the guest: the clock advances on every tick
	 * but the Respawn-press/rehome boundary (bound: >= 395 of 400), every
	 * guest movement sample and dig is applied. The host respawns into the
	 * live Overworld and is playable (a host movement sample applied; loaded,
	 * switch idle, no input ACK or presentation pending) within SDF_HOST_BOUND
	 * ticks, and its later digs apply. other_dim+near is the separate
	 * respawn-plan refusal (the guest's live Overworld holds the spawn region;
	 * the plan's archive read fails, the host stays dead while the world keeps
	 * running): only the no-freeze half is judged there. */
	enum { SDF_HOST_BOUND = 100 };
	check(time_ticks >= TICKS - 5,
		  "SDF: the world clock keeps running (>= 395 of 400 ticks)");
	check(g_dig[0] == 1 && g_dig[1] == 1 && g_dig[2] == 1,
		  "SDF: every guest dig is applied while the host respawns");
	check(g_moved == TICKS, "SDF: every guest movement sample is applied");
	if(refused) {
		/* The refused presses (t=0..150) change nothing; the press at t=200,
		 * once headroom is back, respawns the host within the bound. */
		/* (A dead body's corpse samples still apply -- Beta corpse physics --
		 * so "playable" is loaded_at: alive, loaded, switch idle, no ACK or
		 * presentation pending.) */
		check(respawned_at >= 200 && loaded_at > 200
				  && loaded_at <= 200 + SDF_HOST_BOUND,
			  "SDF r2: refused admission keeps the host dead, the press after "
			  "headroom returns respawns it within 100 ticks");
		check(respawn_retry_msgs >= 4,
			  "SDF r2: each refused press is answered RETRY");
		check(h_dig[2] == 1, "SDF: the respawned host's digs apply");
		check(retries == 0, "SDF: no death-switch retry");
		check(fresh_handoffs == 1,
			  "SDF: exactly one fresh-body input handoff reaches the host's client");
	} else {
		check(respawned_at == 1 && h_first_move && h_first_move <= SDF_HOST_BOUND
				  && loaded_at && loaded_at <= SDF_HOST_BOUND,
			  "SDF: the host respawns and plays within 100 ticks, guest attached");
		check(h_dig[1] == 1 && h_dig[2] == 1,
			  "SDF: the respawned host's digs apply");
		check(retries == 0, "SDF: no death-switch retry");
		check(fresh_handoffs == 1,
			  "SDF: exactly one fresh-body input handoff reaches the host's client");
		check(slot0_ow_at == 0 && s->worlds[0].dimension == WORLD_DIM_NETHER,
			  "SDF: the death world stays live (slot 0 is still the Nether)");
	}
	if(second && !failures) {
		/* The second death: the host lives in the secondary Overworld slot,
		 * slot 0 is still the Nether, the guest is still attached. */
		struct server_world* ow1 = server_local_world_of(s, h);
		check(ow1 && ow1 != &s->worlds[0] && ow1->dimension == WORLD_DIM_OVERWORLD,
			  "setup: after the first respawn the host is in a secondary Overworld slot");
		/* SDF r3: the host travels 160 blocks from the spawn first, so the
		 * spawn's near ring must stream again after the Respawn press and the
		 * marker (the fresh-body handoff) is delivered late. */
		body_stand_at(h, h->x + 160.0, h->z);
		for(int t = 0; t < 80; t++) {
			(void)try_move(s, h);
			live_tick(s);
		}
		check(server_local_set_player_health(s, 0) && h->health <= 0,
			  "setup: the host dies again, away from the Overworld spawn");
		for(int t = 0; t < 3; t++)
			live_tick(s);
		respawn_retry_msgs = fresh_handoffs = 0;
		host_send(s, &respawn);
		state_row("SECOND-RESPAWN-PRESS", 0, s);
		unsigned t2_resp = 0, t2_move = 0, t2_time = 0, t2_gmoved = 0,
			t2_gap = 0, t2_exposed = 0;
		int t2_gdig[2] = {-2, -2};
		for(unsigned t = 1; t <= 200; t++) {
			if(h->health <= 0 && t % 50 == 0)
				host_send(s, &respawn);
			uint64_t before = s->world_time;
			if(try_move(s, h) == 1 && !t2_move)
				t2_move = t;
			t2_gmoved += try_move(s, g) == 1;
			if(t == 50 || t == 150)
				t2_gdig[t == 150] = try_dig(s, g, 6 + (t == 150));
			live_tick(s);
			t2_time += s->world_time != before;
			if(!t2_resp && h->health > 0)
				t2_resp = t;
			/* The real client's death-screen revive backstop
			 * (screen_death_update_viewport): alive, world loaded, no switch
			 * pending, no same-world respawn transaction live (r3b: the
			 * server's LOADING answer, host_respawn_loading). Before the fresh-body
			 * handoff it would show gameplay at the corpse's pose. */
			struct client_session* c0 = &gstate.players[0];
			if(h->health > 0 && !fresh_handoffs) {
				t2_gap++;
				if(c0->local_player && c0->local_player->health > 0
				   && !c0->host_respawn_loading && gstate.world_loaded
				   && !gstate.world_switch_pending)
					t2_exposed++;
			}
			if(t == 1 || t == 50 || t == 200)
				state_row("SECOND", t, s);
		}
		struct server_world* hw2 = server_local_world_of(s, h);
		printf("SECOND DEATH: fresh health at t=%u, first host move at t=%u, clock "
			   "%u/200, guest moves %u/200 digs %d %d, RETRY %u, fresh handoffs %u, "
			   "host slot %d dim %d; ticks before the handoff %u, of them gameplay "
			   "exposed on the client %u\n", t2_resp, t2_move, t2_time, t2_gmoved,
			   t2_gdig[0], t2_gdig[1], respawn_retry_msgs, fresh_handoffs,
			   hw2 ? (int)hw2->world_index : -1, hw2 ? (int)hw2->dimension : 99,
			   t2_gap, t2_exposed);
		/* other_dim: the guest stands at the spawn, so its ring never leaves
		 * and the handoff cannot be late; the barrier check still holds. */
		check(!same || t2_gap >= 2,
			  "setup: the fresh-body handoff is delivered late (the spawn ring streams)");
		check(t2_exposed == 0,
			  "SDF r3: the client stays behind a barrier until the fresh-body handoff");
		check(t2_resp == 1 && t2_move && t2_move <= SDF_HOST_BOUND,
			  "SDF r2: the second death respawns and plays within 100 ticks");
		check(hw2 == ow1 && h->dimension == WORLD_DIM_OVERWORLD,
			  "SDF r2: the fresh body is bound to the slot that holds the Overworld");
		check(t2_time >= 195 && t2_gmoved == 200 && t2_gdig[0] == 1
				  && t2_gdig[1] == 1,
			  "SDF r2: the world keeps running for the guest");
		check(fresh_handoffs == 1,
			  "SDF r2: exactly one fresh-body input handoff after the second death");
	}
	/* Nothing is torn down (the RED base may still be mid-switch). */
	test_fixture_dir_cleanup(split_path);
	return harness_result("test_split_death_freeze", which);
}
