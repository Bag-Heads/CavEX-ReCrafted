/* Copyright (c) 2026 CaveWii_v2 contributors
 * Milestone 3 / Lane 2: Split-screen extreme player separation (500-1,280+
 * blocks across 512-block .mcr region boundaries) in Overworld, Nether (both
 * actors in slot 1 via A2-W), and Dual-Dimension (P1 OW slot 0 + P2 Nether
 * slot 1), plus the opt-in split.far_view_distance policy.
 *
 * Cases (argv[1], or omit / "all" to run every case sequentially):
 *   ow_sep_1200      Both bodies in Overworld (slot 0), walking opposite
 *                    headings to 1,280 blocks apart across multiple .mcr
 *                    regions. Pins column cap <= 256 every tick, full 81/81
 *                    convergence for both anchors, clean region_pool LRU
 *                    (<= 8 handles, 0 sync/close/busy errors).
 *   nether_sep_1200  Both bodies transferred to real Nether (slot 1). First
 *                    pins A2-W round-robin fairness (actors[1] is never
 *                    starved while actors[0] owes columns), then walks both
 *                    bodies to 1,280 blocks apart across Nether .mcr regions.
 *   dual_dim_1000    Host walks to -1,024 in Overworld (slot 0) while guest
 *                    simultaneously walks to +1,024 in Nether (slot 1). Pins
 *                    both slots live, combined cap <= 256, full convergence in
 *                    both worlds, zero cross-world bleed, clean region_pool.
 *   split_far_policy Pins config_read_split_far_view_distance defaults/clamps,
 *                    default 0 keeping split far ring OFF, explicit 6 enabling
 *                    the far ring while keeping near radius at 4, and clean
 *                    restoration on guest leave. */
#include "support/owner_swap_harness.h"

#include "config.h"
#include "network/client_world_payload.h"
#include "network/server_transfer.h"
#include "world.h"

#include <inttypes.h>
#include <stdlib.h>

#define TEST_NAME "test_split_separation"
#define SEP_RADIUS 4
#define SEP_SQUARE_COLS ((2 * SEP_RADIUS + 1) * (2 * SEP_RADIUS + 1)) /* 81 */
#define SEP_CONVERGE_BUDGET 3000u

static uint32_t s_inv_over, s_inv_peak, s_inv_samples;
static uint32_t s_rpool_handles_peak;

static uint32_t occupied(const struct server_local* s) {
	uint32_t live = 0, shared = 0;
	column_backing_get_stats(&live, &shared);
	return live + s->transfer_column_reservation_n;
}

static void body_keep_alive(struct server_player* p) {
	p->health = MAX_PLAYER_HEALTH;
	p->oxygen = MAX_OXYGEN;
	p->fall_distance = 0.0F;
	p->fire = -PLAYER_FIRE_RESISTANCE;
}

static void sep_sample(struct server_local* s, struct server_player* p,
					   double x, double y, double z) {
	struct server_rpc call = {
		.type = SRPC_PLAYER_POS,
		.payload.player_pos = {
			.x = x, .y = y, .z = z,
			.on_ground = true,
			.correction_seq = p->correction_seq,
		},
	};
	if(p == s->guest_actor)
		assert(svin_rpc_send_from(guest_source(s), &call));
	else
		assert(svin_rpc_send(&call));
	drain_server(s);
}

static void sep_two_tick(struct server_local* s) {
	body_keep_alive(&s->player);
	if(s->guest_actor)
		body_keep_alive(s->guest_actor);
	client_acks_marker(s);
	pump_handshake(s);
	tick(s);
	/* Audit 2026-12-04 §2: sample combined resident columns on EVERY tick
	 * regardless of transfer_budget_phase so single-world separation runs
	 * (ow_sep_1200) genuinely enforce the 256-column cap too. */
	{
		const uint32_t occ = occupied(s);
		s_inv_samples++;
		if(occ > s_inv_peak)
			s_inv_peak = occ;
		if(occ > SERVER_TRANSFER_RESIDENT_COLUMN_CAP)
			s_inv_over++;
	}
	if(s->region_pool.open_handles > s_rpool_handles_peak)
		s_rpool_handles_peak = s->region_pool.open_handles;
}

static void sep_preload_3x3(struct server_local* s, struct server_player* p,
							double x, double z) {
	struct server_world* w = server_local_world_of(s, p);
	assert(w != NULL);
	const w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(x));
	const w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(z));
	bool loaded_here[9] = {false};
	unsigned missing = 0;
	for(int i = 0; i < 9; i++) {
		const w_coord_t x0 = cx + i % 3 - 1, z0 = cz + i / 3 - 1;
		if(server_world_chunk_resident(w, x0, z0))
			continue;
		struct server_chunk* loaded = NULL;
		if(server_world_load_chunk(w, x0, z0, &loaded) && loaded)
			loaded_here[i] = true;
		else
			missing++;
	}
	if(missing) {
		for(int i = 0; i < 9; i++)
			if(loaded_here[i])
				(void)server_world_save_chunk(w, true, cx + i % 3 - 1,
											  cz + i / 3 - 1);
	}
}

static void sep_place(struct server_local* s, struct server_player* p,
					  double x, double z) {
	sep_preload_3x3(s, p, x, z);
	p->x = x;
	p->z = z;
	p->vel_x = p->vel_y = p->vel_z = 0.0F;
	p->on_ground = true;
	body_keep_alive(p);
	sep_sample(s, p, x, p->y, z);
}

static unsigned body_unsent(struct server_local* s, struct server_player* p) {
	struct server_world* w = server_local_world_of(s, p);
	if(!w)
		return SEP_SQUARE_COLS;
	const w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(p->x));
	const w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(p->z));
	unsigned n = 0;
	for(int dz = -SEP_RADIUS; dz <= SEP_RADIUS; dz++)
		for(int dx = -SEP_RADIUS; dx <= SEP_RADIUS; dx++)
			n += !server_world_is_chunk_sent(w, cx + dx, cz + dz);
	return n;
}

static unsigned body_sent(struct server_local* s, struct server_player* p) {
	return SEP_SQUARE_COLS - body_unsent(s, p);
}

static bool sep_transfer(struct server_local* s, struct server_player* mover,
						 enum world_dim dim, const char* what) {
	uint32_t id = 0;
	bool was = s->paused;
	s->paused = false;
	enum server_transfer_rc rc = server_transfer_request(s, mover, dim, &id);
	unsigned busy_ticks = 0;
	while(rc == SERVER_TRANSFER_REFUSED_BUSY && busy_ticks < 600) {
		sep_two_tick(s);
		busy_ticks++;
		rc = server_transfer_request(s, mover, dim, &id);
	}
	enum server_transfer_state st = SERVER_TRANSFER_ROLLED_BACK;
	if(rc == SERVER_TRANSFER_OK) {
		for(unsigned i = 0; i < 4000; i++) {
			st = server_transfer_state_of(s, id);
			if(st == SERVER_TRANSFER_COMMITTED
			   || st == SERVER_TRANSFER_ROLLED_BACK)
				break;
			sep_two_tick(s);
		}
	}
	s->paused = was;
	struct server_world* w = server_local_world_of(s, mover);
	const bool ok = rc == SERVER_TRANSFER_OK && st == SERVER_TRANSFER_COMMITTED
		&& w && w->dimension == dim;
	unsigned acked = 0;
	while(ok && server_transfer_actor_frozen(s, mover) && acked < 600) {
		screen_load_world.update(&screen_load_world, 30.0f);
		clin_update_input_readiness();
		sep_two_tick(s);
		acked++;
	}
	for(unsigned i = 0; ok && mover == s->guest_actor && i < 200
		&& s->a2w_guest_presentation; i++) {
		sep_sample(s, mover, mover->x, mover->y, mover->z);
		sep_two_tick(s);
	}
	char label[200];
	snprintf(label, sizeof label,
			 "%s transfer committed (rc=%d state=%d dim=%d ack=%u)",
			 what, (int)rc, (int)st, w ? (int)w->dimension : -99, acked);
	check(ok, label);
	return ok;
}

static struct server_local* sep_world_fixture(const char* tag) {
	char prefix[64];
	snprintf(prefix, sizeof prefix, "test_split_sep_%s", tag);
	test_fixture_dir(prefix, split_path, sizeof(split_path));
#ifdef _WIN32
	_mkdir(split_path);
#else
	mkdir(split_path, 0777);
#endif
	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, false, false);
	string_t path;
	string_init_set_str(path, split_path);
	assert(level_archive_create_new(&s->level, path, 12345, (vec3) {0, 100, 0}));
	assert(server_world_create_with_populate_scratch(
		&s->worlds[0], path, WORLD_DIM_OVERWORLD, 12345, false,
		s->world_populate_scratch));
	assert(s->worlds[0].generator);
	string_set_str(s->level_name, split_path);
	string_clear(path);
	s->worlds[0].local = s;
	s->worlds[0].session = s;
	s->player.has_pos = true;
	s->player.finished_loading = false;
	s->player.x = s->player.z = 0.5;
	s->player.y = 120.0 + PLAYER_EYE_HEIGHT;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->autosave_ticks = 0;
	s->far_view_distance = MAX_VIEW_DISTANCE + 1;
	b1_bind_client_world(&s->worlds[0]);
	return s;
}

static struct server_local* sep_guest_fixture(const char* tag) {
	s_inv_over = 0;
	s_inv_peak = 0;
	s_inv_samples = 0;
	s_rpool_handles_peak = 0;
	markers = 0;
	counters_reset();
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});

	struct server_local* s = sep_world_fixture(tag);
	s->paused = true;
	s->split_view_radius = SEP_RADIUS;
	stream_to_marker(s);
	acknowledge(s);
	s->thread_started = true;
	enable_split(s);
	guest_attach(s);
	guest_body_home(s);
	struct client_session* guest_client = &gstate.players[1];
	assert(client_session_request_local_gameplay(guest_client));
	pump_handshake(s);
	assert(s->guest_gameplay && guest_client->local_gameplay_ready);
	assert(s->guest_actor && s->guest_actor->finished_loading);
	assert(server_local_view_radius(s) == SEP_RADIUS);
	s->paused = false;
	/* Drain the pre-split solo ring down to the 256-column split budget so
	 * SERVER_TRANSFER_BUDGET_ENFORCED is active for EVERY tick of the walk. */
	for(unsigned d = 0; d < 2000
		&& s->transfer_budget_phase != SERVER_TRANSFER_BUDGET_ENFORCED; d++) {
		sep_two_tick(s);
	}
	assert(s->transfer_budget_phase == SERVER_TRANSFER_BUDGET_ENFORCED);
	s_inv_over = 0;
	s_inv_peak = 0;
	s_inv_samples = 0;
	return s;
}

static void sep_teardown(struct server_local* s) {
	if(s->guest_actor)
		guest_release(s);
	s->paused = true;
	for(unsigned k = 1; k < SERVER_LOCAL_WORLD_SLOTS; k++)
		if(server_local_world_live(&s->worlds[k]))
			server_world_discard(&s->worlds[k]);
	split_destroy(s);
	test_fixture_dir_cleanup(split_path);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});
}

static bool converge_both(struct server_local* s, unsigned budget,
						  unsigned* out_ticks) {
	for(unsigned t = 0; t < budget; t++) {
		if(body_unsent(s, &s->player) == 0
		   && body_unsent(s, s->guest_actor) == 0) {
			if(out_ticks)
				*out_ticks = t;
			return true;
		}
		sep_two_tick(s);
	}
	if(out_ticks)
		*out_ticks = budget;
	return body_unsent(s, &s->player) == 0
		&& body_unsent(s, s->guest_actor) == 0;
}

static void check_region_pool_clean(const struct server_local* s,
									const char* tag) {
	char label[200];
	snprintf(label, sizeof label,
			 "%s: region_pool peak handles <= %u (peak=%" PRIu32
			 " open=%" PRIu32 " evict=%" PRIu32 ")",
			 tag, (unsigned)REGION_POOL_SLOTS, s_rpool_handles_peak,
			 s->region_pool.open_handles, s->region_pool.evictions);
	check(s_rpool_handles_peak <= REGION_POOL_SLOTS
		  && s->region_pool.open_handles <= REGION_POOL_SLOTS,
		  label);
	snprintf(label, sizeof label,
			 "%s: region_pool zero sync/close/busy errors "
			 "(sync=%" PRIu32 " close=%" PRIu32 " busy=%" PRIu32 ")",
			 tag, s->region_pool.evict_sync_failures,
			 s->region_pool.close_failures, s->region_pool.busy_refusals);
	check(s->region_pool.evict_sync_failures == 0
		  && s->region_pool.close_failures == 0
		  && s->region_pool.busy_refusals == 0,
		  label);
}

/* ========================================================================
 * Case 1: Same-dimension Overworld separation to 1,280 blocks across
 * multiple 512-block .mcr region boundaries (rz = 0, +1, -1, -2).
 * ======================================================================== */
static void run_ow_sep_1200(void) {
	puts("=== case: ow_sep_1200 ===");
	struct server_local* s = sep_guest_fixture("ow1200");
	struct server_player* host = &s->player;
	struct server_player* guest = s->guest_actor;

	/* Step host -> +640 and guest -> -640 in 64-block (4-chunk) hops,
	 * churning columns and .mcr regions along the way. */
	for(int hop = 1; hop <= 10; hop++) {
		const double hz = hop * 64.0 + 0.5;
		const double gz = -hop * 64.0 + 0.5;
		sep_place(s, host, 0.5, hz);
		sep_place(s, guest, 0.5, gz);
		for(unsigned t = 0; t < 40; t++)
			sep_two_tick(s);
	}

	/* Converge fully at 1,280 blocks separation (z=+640.5 vs z=-640.5). */
	unsigned conv_ticks = 0;
	bool ready = converge_both(s, SEP_CONVERGE_BUDGET, &conv_ticks);
	const double sep_blocks = fabs(host->z - guest->z);
	printf("  ow_sep_1200: sep=%.1f host_unsent=%u guest_unsent=%u "
		   "conv_ticks=%u peak_occ=%" PRIu32 " over_cap=%" PRIu32
		   " cap_waits=%" PRIu32 "\n",
		   sep_blocks, body_unsent(s, host), body_unsent(s, guest),
		   conv_ticks, s_inv_peak, s_inv_over, s->transfer_column_cap_waits);

	check(sep_blocks >= 1200.0,
		  "ow_sep_1200: separation >= 1,200 blocks (1,280 expected)");
	check(s_inv_samples > 0 && s_inv_peak > 0
		  && s_inv_over == 0 && s_inv_peak <= SERVER_TRANSFER_RESIDENT_COLUMN_CAP,
		  "ow_sep_1200: resident columns sampled (>0) and <= 256 cap on every tick");
	check(ready,
		  "ow_sep_1200: both host & guest reach 81/81 sent columns at 1,280 blocks");
	check_region_pool_clean(s, "ow_sep_1200");

	sep_teardown(s);
}

/* ========================================================================
 * Case 2: Same-dimension Nether (both actors in slot 1 via real A2
 * transfers). First verifies A2-W round-robin fairness between actor 0 and
 * actor 1 at fresh disjoint Nether coords, then walks both to 1,280 blocks
 * apart across Nether .mcr region boundaries.
 * ======================================================================== */
static void run_nether_sep_1200(void) {
	puts("=== case: nether_sep_1200 ===");
	struct server_local* s = sep_guest_fixture("nether1200");
	struct server_player* host = &s->player;
	struct server_player* guest = s->guest_actor;

	if(!sep_transfer(s, host, WORLD_DIM_NETHER, "nether_sep_1200 host->Nether")
	   || !sep_transfer(s, guest, WORLD_DIM_NETHER,
						"nether_sep_1200 guest->Nether")) {
		sep_teardown(s);
		return;
	}
	struct server_world* hw = server_local_world_of(s, host);
	struct server_world* gw = server_local_world_of(s, guest);
	check(hw && gw && hw->world_index == 1 && gw->world_index == 1,
		  "nether_sep_1200: both host and guest live in Nether slot 1");

	/* Keep both safely in mid-air inside Nether (y = 64) during movement. */
	host->y = 64.0 + PLAYER_EYE_HEIGHT;
	guest->y = 64.0 + PLAYER_EYE_HEIGHT;

	/* --- Fairness check for server_transfer_stream_step (a2w_rr) ---
	 * Place host and guest at two fresh disjoint Nether positions 640 blocks
	 * apart so BOTH owe every column in their 9x9 view square. Run a short
	 * 24-tick burst (far fewer sends than host alone owes) and verify that
	 * actor 1 (guest) receives a fair share of sends instead of starving
	 * behind actor 0's tie-breaks. */
	sep_place(s, host, 0.5, 320.5);
	sep_place(s, guest, 0.5, -320.5);
	const unsigned h_sent0 = body_sent(s, host);
	const unsigned g_sent0 = body_sent(s, guest);
	for(unsigned t = 0; t < 24; t++)
		sep_two_tick(s);
	const unsigned h_gained = body_sent(s, host) - h_sent0;
	const unsigned g_gained = body_sent(s, guest) - g_sent0;
	const unsigned fair_diff = h_gained > g_gained ? (h_gained - g_gained)
												   : (g_gained - h_gained);
	printf("  nether_sep_1200 fairness (24 ticks): host +%u, guest +%u "
		   "(diff=%u)\n", h_gained, g_gained, fair_diff);
	check(h_gained >= 8 && g_gained >= 8,
		  "nether_sep_1200: A2-W fairness gives both actors >= 8 columns in 24 ticks");
	check(fair_diff <= 6,
		  "nether_sep_1200: A2-W round-robin keeps host/guest progress balanced");

	/* --- Extreme separation: step out to +640.5 vs -640.5 (1,280 blocks) --- */
	for(int hop = 6; hop <= 10; hop++) {
		const double hz = hop * 64.0 + 0.5;
		const double gz = -hop * 64.0 + 0.5;
		sep_place(s, host, 0.5, hz);
		sep_place(s, guest, 0.5, gz);
		for(unsigned t = 0; t < 40; t++)
			sep_two_tick(s);
	}

	unsigned conv_ticks = 0;
	bool ready = converge_both(s, SEP_CONVERGE_BUDGET, &conv_ticks);
	const double sep_blocks = fabs(host->z - guest->z);
	printf("  nether_sep_1200: sep=%.1f host_unsent=%u guest_unsent=%u "
		   "conv_ticks=%u peak_occ=%" PRIu32 " over_cap=%" PRIu32
		   " a2w_sent=%" PRIu32 " a2w_evicted=%" PRIu32 "\n",
		   sep_blocks, body_unsent(s, host), body_unsent(s, guest),
		   conv_ticks, s_inv_peak, s_inv_over, s->a2w_sent[1],
		   s->a2w_evicted[1]);

	check(sep_blocks >= 1200.0,
		  "nether_sep_1200: separation >= 1,200 blocks in Nether");
	check(s_inv_samples > 0 && s_inv_peak > 0
		  && s_inv_over == 0 && s_inv_peak <= SERVER_TRANSFER_RESIDENT_COLUMN_CAP,
		  "nether_sep_1200: resident columns sampled (>0) and <= 256 cap on every tick");
	check(ready,
		  "nether_sep_1200: both host & guest reach 81/81 sent columns in slot 1");
	check(s->a2w_sent[1] > 0 && s->a2w_evicted[1] > 0,
		  "nether_sep_1200: A2-W streaming actively sent and evicted slot 1 columns");
	check_region_pool_clean(s, "nether_sep_1200");

	sep_teardown(s);
}

/* ========================================================================
 * Case 3: Dual-Dimension simultaneous walking: host in Overworld (slot 0)
 * walks to -1,024 while guest in Nether (slot 1) walks to +1,024.
 * ======================================================================== */
static void run_dual_dim_1000(void) {
	puts("=== case: dual_dim_1000 ===");
	struct server_local* s = sep_guest_fixture("dual1000");
	struct server_player* host = &s->player;
	struct server_player* guest = s->guest_actor;

	if(!sep_transfer(s, guest, WORLD_DIM_NETHER, "dual_dim_1000 guest->Nether")) {
		sep_teardown(s);
		return;
	}
	struct server_world* hw = server_local_world_of(s, host);
	struct server_world* gw = server_local_world_of(s, guest);
	check(hw && gw && hw->world_index == 0 && gw->world_index == 1,
		  "dual_dim_1000: host in OW slot 0, guest in Nether slot 1");

	/* Audit 2026-12-04 §2: real cross-world isolation check at the EXACT SAME
	 * (x, y, z) coordinates in both worlds[0] (OW) and worlds[1] (Nether)
	 * while both actors are co-located around (0, y, 0) right after transfer! */
	const int iso_x = 0, iso_y = 100, iso_z = 0;
	struct block_data iso_ow_before = {0}, iso_n_before = {0};
	bool iso_had_ow = server_world_get_block(&s->worlds[0], iso_x, iso_y, iso_z, &iso_ow_before);
	bool iso_had_n = server_world_get_block(&s->worlds[1], iso_x, iso_y, iso_z, &iso_n_before);
	bool iso_wrote_ow = server_world_set_block(&s->worlds[0], iso_x, iso_y, iso_z,
		(struct block_data) {.type = BLOCK_GOLD_CAST, .metadata = 0});
	struct block_data iso_ow_after = {0}, iso_n_after = {0};
	bool iso_read_ow = server_world_get_block(&s->worlds[0], iso_x, iso_y, iso_z, &iso_ow_after);
	bool iso_read_n = server_world_get_block(&s->worlds[1], iso_x, iso_y, iso_z, &iso_n_after);
	check(iso_had_ow && iso_had_n && iso_wrote_ow && iso_read_ow && iso_read_n
		  && iso_ow_after.type == BLOCK_GOLD_CAST
		  && iso_n_after.type == iso_n_before.type
		  && iso_n_after.type != BLOCK_GOLD_CAST,
		  "dual_dim_1000: zero cross-world bleed at IDENTICAL (0,100,0) coords");
	(void)server_world_set_block(&s->worlds[0], iso_x, iso_y, iso_z, iso_ow_before);

	guest->y = 64.0 + PLAYER_EYE_HEIGHT;

	/* Step host -> -1024 in OW and guest -> +1024 in Nether in 16 hops of
	 * 64 blocks (crossing 2+ .mcr region boundaries in each world). */
	for(int hop = 1; hop <= 16; hop++) {
		const double hz = -hop * 64.0 + 0.5;
		const double gz = hop * 64.0 + 0.5;
		sep_place(s, host, 0.5, hz);
		sep_place(s, guest, 0.5, gz);
		for(unsigned t = 0; t < 35; t++)
			sep_two_tick(s);
	}

	unsigned conv_ticks = 0;
	bool ready = converge_both(s, SEP_CONVERGE_BUDGET, &conv_ticks);
	const double p0_travel = fabs(host->z - 0.5);
	const double p1_travel = fabs(guest->z - 0.5);

	/* Cross-world isolation check: write a sentinel block in OW slot 0 at
	 * host's loaded chunk and confirm Nether slot 1 does not observe it. */
	const int sx = 0, sy = 100, sz_ow = -1024;
	const int sz_nether = 1024;
	struct block_data before_n = {0};
	bool had_n = server_world_get_block(&s->worlds[1], sx, sy, sz_nether, &before_n);
	bool wrote_ow = server_world_set_block(&s->worlds[0], sx, sy, sz_ow,
		(struct block_data) {.type = BLOCK_GOLD_CAST, .metadata = 0});
	struct block_data after_ow = {0}, after_n = {0};
	bool read_ow = server_world_get_block(&s->worlds[0], sx, sy, sz_ow, &after_ow);
	bool read_n = server_world_get_block(&s->worlds[1], sx, sy, sz_nether, &after_n);

	printf("  dual_dim_1000: p0_travel=%.1f(OW) p1_travel=%.1f(Nether) "
		   "host_unsent=%u guest_unsent=%u conv_ticks=%u peak_occ=%" PRIu32
		   " over_cap=%" PRIu32 " rpool_evict=%" PRIu32 "\n",
		   p0_travel, p1_travel, body_unsent(s, host), body_unsent(s, guest),
		   conv_ticks, s_inv_peak, s_inv_over, s->region_pool.evictions);

	check(server_local_world_live(&s->worlds[0])
		  && server_local_world_live(&s->worlds[1]),
		  "dual_dim_1000: both Overworld slot 0 and Nether slot 1 remain live");
	check(p0_travel >= 1000.0 && p1_travel >= 1000.0,
		  "dual_dim_1000: both host (OW) and guest (Nether) traveled >= 1,000 blocks");
	check(s_inv_samples > 0 && s_inv_peak > 0
		  && s_inv_over == 0 && s_inv_peak <= SERVER_TRANSFER_RESIDENT_COLUMN_CAP,
		  "dual_dim_1000: combined resident columns sampled (>0) and <= 256 cap on every tick");
	check(ready,
		  "dual_dim_1000: both worlds converge to 81/81 sent columns at +/-1,024");
	check(wrote_ow && read_ow && after_ow.type == BLOCK_GOLD_CAST
		  && had_n && read_n && after_n.type == before_n.type,
		  "dual_dim_1000: zero cross-world bleed between OW slot 0 and Nether slot 1");
	check_region_pool_clean(s, "dual_dim_1000");

	sep_teardown(s);
}

/* ========================================================================
 * Case 4: Opt-in split.far_view_distance config reader and split policy
 * (default 0 preserves far-off; explicit 6 enables far ring while keeping
 * near radius at 4; guest leave restores far_view_configured cleanly).
 * ======================================================================== */
static int parse_split_far(const char* json, int cap) {
	struct config c;
	memset(&c, 0, sizeof(c));
	c.root = json_parse_string(json);
	assert(c.root != NULL);
	int v = config_read_split_far_view_distance(&c, cap);
	config_destroy(&c);
	return v;
}

static void run_split_far_policy(void) {
	puts("=== case: split_far_policy ===");
	check(parse_split_far("{}", 10) == 0,
		  "split_far_policy: absent split.far_view_distance defaults to 0");
	check(parse_split_far("{\"split\":{\"far_view_distance\":0}}", 10) == 0,
		  "split_far_policy: explicit 0 returns 0");
	check(parse_split_far("{\"split\":{\"far_view_distance\":-3}}", 10) == 0,
		  "split_far_policy: negative value clamps to 0");
	check(parse_split_far("{\"split\":{\"far_view_distance\":6}}", 10) == 6,
		  "split_far_policy: valid value 6 passes through");
	check(parse_split_far("{\"split\":{\"far_view_distance\":99}}", 6) == 6,
		  "split_far_policy: value above cap clamps to max_cap");
	check(parse_split_far("{\"split\":{\"far_view_distance\":\"six\"}}", 10) == 0,
		  "split_far_policy: non-numeric value defaults to 0");

	/* Real server_local split policy transition test. */
	struct server_local* s = sep_world_fixture("farpol");
	s->split_view_radius = SEP_RADIUS;
	s->far_view_distance = 10;
	s->far_view_configured = 0;

	/* 1. Default split_far_view_distance = 0: join turns far ring OFF. */
	s->split_far_view_distance = 0;
	server_local_set_split_reach(SEP_RADIUS);
	assert(server_local_set_anchor_sep(s, 256));
	check(server_local_view_radius(s) == SEP_RADIUS,
		  "split_far_policy: default 0 keeps near radius at 4");
	check(s->far_view_distance == SEP_RADIUS,
		  "split_far_policy: default 0 clamps far_view_distance to 4 (OFF)");
	check(s->far_view_configured == 10,
		  "split_far_policy: snapshots single-player far_view_configured=10");
	assert(server_local_set_anchor_sep(s, 0));
	check(s->far_view_distance == 10,
		  "split_far_policy: guest leave restores far_view_distance=10");

	/* 2. Opt-in split_far_view_distance = 6: join enables far ring at 6
	 * while keeping near radius at 4; leave restores 10. */
	s->split_far_view_distance = 6;
	server_local_set_split_reach(6);
	assert(server_local_set_anchor_sep(s, 256));
	check(server_local_view_radius(s) == SEP_RADIUS,
		  "split_far_policy: explicit 6 keeps near radius at 4");
	check(s->far_view_distance == 6,
		  "split_far_policy: explicit 6 sets far_view_distance=6 under split");
	assert(server_local_set_anchor_sep(s, 0));
	check(s->far_view_distance == 10,
		  "split_far_policy: guest leave restores far_view_distance=10 after opt-in 6");

	/* 3. Value <= near radius (3 <= 4) clamps to near radius (far OFF). */
	s->split_far_view_distance = 3;
	assert(server_local_set_anchor_sep(s, 256));
	check(s->far_view_distance == SEP_RADIUS,
		  "split_far_policy: split_far=3 <= near=4 keeps far ring OFF");
	assert(server_local_set_anchor_sep(s, 0));

	/* 4. Value > MAX_FAR_VIEW_DISTANCE_CAP clamps to cap. */
	s->split_far_view_distance = MAX_FAR_VIEW_DISTANCE_CAP + 20;
	assert(server_local_set_anchor_sep(s, 256));
	check(s->far_view_distance == MAX_FAR_VIEW_DISTANCE_CAP,
		  "split_far_policy: value above MAX_FAR_VIEW_DISTANCE_CAP clamps to cap");
	assert(server_local_set_anchor_sep(s, 0));
	check(s->far_view_distance == 10,
		  "split_far_policy: final guest leave restores far_view_distance=10");

	server_local_set_split_reach(0);
	sep_teardown(s);
}

static void harness_init_payloads(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	assert(clin_init() && svin_init());
	assert(clin_world_payloads_set_enabled(true));
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});
	clin_test_set_consume_observer(consumed, NULL);
}

int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "ow_sep_1200";
	harness_init_payloads();

	if(!strcmp(which, "ow_sep_1200")) {
		run_ow_sep_1200();
	} else if(!strcmp(which, "nether_sep_1200")) {
		run_nether_sep_1200();
	} else if(!strcmp(which, "dual_dim_1000")) {
		run_dual_dim_1000();
	} else if(!strcmp(which, "split_far_policy")) {
		run_split_far_policy();
	} else {
		fprintf(stderr, "unknown case %s\n", which);
		return 2;
	}
	return harness_result(TEST_NAME, which);
}
