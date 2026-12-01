/* NETHER-DEATH-PROFILE: the split_nether_death_3m driver (pure), on synthetic
 * observations. Cases (one per process):
 *   dormant   -- unarmed (no config, or any other profile): zero actions.
 *   happy     -- both in the Nether -> lethal(Nether) -> death screen ->
 *                released grace -> Respawn hold -> respawn -> lethal(spawn)
 *                -> respawn -> tail -> "ok"; rows every second and at every
 *                step; the guest digs faster inside the death windows and its
 *                ~1 s refused gap is reported, not judged here.
 *   frozen    -- the SDF signature: after the first Respawn press the host
 *                stays on the loading screen and the world clock stops ->
 *                "host_never_respawned", sim_stall_max_ms and the guest dig
 *                gap reported in the final row.
 *   stuck2    -- the second death's respawn never comes: "second_death_stuck".
 *   refused   -- the server refuses the first lethal (wrong dimension).
 *   target    -- the dig target chooser: netherrack only, never the floor
 *                under the guest, never next to portal/obsidian/lava. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks_data.h"
#include "game/hw_run.h"
#include "game/split_nether_death_script.h"
#include "game/client_session.h"
#include "item/inventory.h"
#include "item/window_container.h"
#include "network/server_interface.h"

static struct client_session refill_guest;
static struct window_container refill_window;
static struct server_rpc refill_calls[2];
static unsigned refill_call_count;
static bool split_action_send(const struct server_rpc* call) {
	assert(refill_call_count < 2);
	refill_calls[refill_call_count++] = *call;
	return true;
}
#include "snd_refill_slice.h"

static void refill_inventory_init(bool kit) {
	assert(windowc_create(&refill_window, WINDOW_TYPE_INVENTORY, 45));
	refill_guest.windows[WINDOWC_INVENTORY] = &refill_window;
	if(kit)
		windowc_slot_change(&refill_window, INVENTORY_SLOT_HOTBAR,
			(struct item_data) {.id = BLOCK_NETHERRACK, .count = 64});
}

static bool fixture_active;
static unsigned fixture_places;
static bool fixture_attempt(bool apply, bool* target);
static void fixture_init(void);

static unsigned failures;
static void check(bool ok, const char* what) {
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	if(!ok)
		failures++;
}

/* the synthetic world */
static struct snd_obs O;
static struct snd_actions A;
static unsigned rows, lethal_requests, digs_posted, clicks;
static int last_lethal_dim = 99;
static bool server_kills = true;   /* the server applies lethal requests */
static bool server_digs = true;    /* the server applies guest digs */
static bool respawn_works[2] = {true, true};
static enum { H_ALIVE, H_DEAD_SCREEN, H_LOADING } host;
static unsigned host_deaths;
static uint32_t pending_op;
static int pending_dim;
static char last_row[1024];
static uint32_t gap_max_seen;
static enum { DIG_OK, DIG_REFUSED, DIG_NO_TARGET } dig_mode;

/* "key":[a,b] -> a, b */
static void json_pair(const char* row, const char* key, uint32_t out[2]) {
	const char* p = strstr(row, key);
	out[0] = out[1] = 0xFFFFFFFFu;
	if(!p)
		return;
	char* end;
	out[0] = (uint32_t)strtoul(p + strlen(key), &end, 10);
	if(*end == ',')
		out[1] = (uint32_t)strtoul(end + 1, NULL, 10);
}

static uint32_t json_u(const char* row, const char* key) {
	const char* p = strstr(row, key);
	return p ? (uint32_t)strtoul(p + strlen(key), NULL, 10) : 0xFFFFFFFFu;
}

/* One 16 ms frame of the synthetic console. */
static void frame(void) {
	O.now_ms += 16;
	O.host_alive = host == H_ALIVE;
	O.host_death_screen = host == H_DEAD_SCREEN;
	O.host_loading = host == H_LOADING;
	bool frozen = host == H_LOADING && !respawn_works[host_deaths ? host_deaths - 1 : 0];
	if(!frozen)
		O.sim_ticks += (O.now_ms % 50) < 16 ? 1u : 0u;
	O.guest_pos_ok++;
	snd_frame(&O, &A);
	if(A.row) {
		rows++;
		snprintf(last_row, sizeof last_row, "%s", A.row);
		uint32_t g = json_u(A.row, "\"g_gap_max_ms\":");
		if(g != 0xFFFFFFFFu && g > gap_max_seen)
			gap_max_seen = g;
		snd_row_sent(true);
	}
	if(A.lethal_request) {
		lethal_requests++;
		last_lethal_dim = A.lethal_dim;
		pending_op = A.lethal_op;
		pending_dim = A.lethal_dim;
	}
	if(A.host_click)
		clicks++;
	if(A.guest_dig) {
		digs_posted++;
		if(fixture_active) {
			bool target;
			bool posted = fixture_attempt(server_digs && !frozen, &target);
			snd_dig_posted(posted, target);
		} else {
			/* R2 (Sol R119 tapes): after the first dig every post is refused by
			 * the mailbox, or no target is ever found again */
			const bool later = digs_posted > 1;
			if(later && dig_mode == DIG_REFUSED)
				snd_dig_posted(false, true);
			else if(later && dig_mode == DIG_NO_TARGET)
				snd_dig_posted(false, false);
			else {
				snd_dig_posted(true, true);
				/* the server applies the dig at once unless the switch bars it */
				if(server_digs && !frozen)
					O.guest_digs++;
			}
		}
	}
	/* server: consume the lethal */
	if(pending_op) {
		if(!server_kills || pending_dim != O.srv_dim_host)
			O.lethal = SND_LETHAL_REFUSED_DIM;
		else {
			O.lethal = SND_LETHAL_APPLIED;
			host = H_DEAD_SCREEN;
			host_deaths++;
		}
		O.lethal_op = pending_op;
		pending_op = 0;
	}
	/* the death screen commits on a held click */
	static unsigned held;
	if(host == H_DEAD_SCREEN && A.host_click) {
		if(++held >= 30) { /* the configured hold */
			host = H_LOADING;
			held = 0;
		}
	} else
		held = 0;
	/* the respawn finishes after ~1 s of loading (the guest's dig pauses) */
	static unsigned loading;
	if(host == H_LOADING) {
		bool works = respawn_works[host_deaths - 1];
		if(works && ++loading >= 60) {
			loading = 0;
			host = H_ALIVE;
			O.dim_v0 = O.srv_dim_host = 0;
		}
		server_digs = !works ? false : loading < 1 ? true : false;
	} else
		server_digs = true;
}

static void start_in_nether(void) {
	memset(&O, 0, sizeof O);
	O.now_ms = 1000;
	O.handoff = true;
	O.dim_v0 = O.dim_v1 = O.srv_dim_host = O.srv_dim_guest = -1;
	O.guest_present = true;
	host = H_ALIVE;
	snd_arm_config(&(struct snd_config) {.run_id_len = 8});
}

static void run_until_done(unsigned max_frames) {
	for(unsigned i = 0; i < max_frames && !A.done; i++)
		frame();
}

static int case_dormant(void) {
	snd_reset();
	memset(&O, 0, sizeof O);
	snd_frame(&O, &A);
	check(!snd_armed() && !A.row && !A.lethal_request && !A.guest_dig
			  && !A.host_buttons_armed && !A.done,
		  "dormant: unarmed driver asks for nothing");
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	cfg.enabled = true;
	cfg.split_guest = true;
	cfg.profile = HW_RUN_PROFILE_SPLIT_DIMS_6M;
	snd_arm(&cfg);
	check(!snd_armed(), "dormant: split_dims_6m does not arm it");
	cfg.profile = HW_RUN_PROFILE_HOST_VEHICLE_SMOKE_8M;
	snd_arm(&cfg);
	check(!snd_armed(), "dormant: host_vehicle_smoke_8m does not arm it");
	cfg.profile = HW_RUN_PROFILE_SPLIT_NETHER_DEATH_3M;
	cfg.enabled = false;
	snd_arm(&cfg);
	check(!snd_armed(), "dormant: an unarmed hw_run config does not arm it");
	cfg.enabled = true;
	snd_arm(&cfg);
	check(snd_armed(), "dormant: an armed split_nether_death_3m arms it");
	return 0;
}

static int case_happy(void) {
	start_in_nether();
	run_until_done(20000);
	check(A.done && !strcmp(A.done, "ok"), "happy: verdict ok");
	check(lethal_requests == 2, "happy: exactly two lethal requests");
	check(host_deaths == 2, "happy: two real deaths");
	check(last_lethal_dim == 0, "happy: the second lethal targets the Overworld");
	check(clicks > 0, "happy: the Respawn hold was pressed");
	check(strstr(last_row, "\"verdict\":\"ok\"") != NULL
			  && strstr(last_row, "\"deaths\":2") && strstr(last_row, "\"respawns\":2"),
		  "happy: the final row carries 2 deaths, 2 respawns and ok");
	check(json_u(last_row, "\"d2r_ms\":[") < SND_RESPAWN_BOUND_MS,
		  "happy: death->respawn time quoted");
	check(rows >= 20, "happy: rows every second");
	check(gap_max_seen > 0 && gap_max_seen < 3000,
		  "happy: the guest's ~1 s dig gap is measured and reported");
	check(digs_posted > 10, "happy: the guest kept digging");
	uint32_t wd[2], wn[2], wp[2], wa[2];
	json_pair(last_row, "\"w_digs\":[", wd);
	json_pair(last_row, "\"w_none\":[", wn);
	json_pair(last_row, "\"w_pos\":[", wp);
	json_pair(last_row, "\"w_attempts\":[", wa);
	check(wd[0] > 0 && wd[1] > 0 && wa[0] > 0 && wa[1] > 0,
		  "happy: accepted digs in BOTH death windows");
	check(wn[0] == 0 && wn[1] == 0, "happy: no missing target in a window");
	check(wp[0] > 0 && wp[1] > 0, "happy: accepted moves in both windows");
	printf("happy: %u rows, %u digs, gap_max %u ms, final %s\n", rows,
		   digs_posted, gap_max_seen, last_row);
	return 0;
}

static int case_frozen(void) {
	respawn_works[0] = false;
	start_in_nether();
	run_until_done(20000);
	check(A.done && !strcmp(A.done, "host_never_respawned"),
		  "frozen: verdict host_never_respawned");
	check(json_u(last_row, "\"sim_stall_max_ms\":") >= 20000,
		  "frozen: the stopped world clock is in the final row");
	check(json_u(last_row, "\"g_gap_max_ms\":") >= 20000,
		  "frozen: the refused guest digs are in the final row");
	printf("frozen: final %s\n", last_row);
	return 0;
}

static int case_stuck2(void) {
	respawn_works[1] = false;
	start_in_nether();
	run_until_done(20000);
	check(A.done && !strcmp(A.done, "second_death_stuck"),
		  "stuck2: verdict second_death_stuck");
	check(strstr(last_row, "\"respawns\":1") != NULL,
		  "stuck2: the first respawn is still counted");
	/* NETHER-RESPAWN: a refused Respawn is named on the row (the host
	 * client's refusal record and the server's transaction phase). */
	snd_reset();
	start_in_nether();
	O.respawn_failure_serial = 7;
	O.respawn_failure = 1;      /* RESPAWN_FAILURE_RETRY */
	O.host_respawn_phase = 1;   /* HOST_RESPAWN_PHASE_PREPARED */
	last_row[0] = '\0';
	for(unsigned i = 0; i < 200 && !last_row[0]; i++)
		frame();
	check(json_u(last_row, "\"respawn_failure_serial\":") == 7
			  && json_u(last_row, "\"respawn_failure\":") == 1
			  && json_u(last_row, "\"host_respawn_phase\":") == 1,
		  "stuck2: the row carries respawn_failure_serial/respawn_failure/"
		  "host_respawn_phase");
	return 0;
}

/* Sol R119 tape 1: one dig lands while settling, then every post is refused
 * by the mailbox through both deaths. The driver must report it as a gap
 * (not silence) and with zero accepted digs per window. */
static int case_dig_refused(void) {
	dig_mode = DIG_REFUSED;
	start_in_nether();
	run_until_done(20000);
	uint32_t wd[2], wa[2];
	json_pair(last_row, "\"w_digs\":[", wd);
	json_pair(last_row, "\"w_attempts\":[", wa);
	check(json_u(last_row, "\"g_gap_max_ms\":") > 20000,
		  "dig_refused: refused posts are timed from the first attempt");
	check(wd[0] == 0 && wd[1] == 0 && wa[0] > 0 && wa[1] > 0,
		  "dig_refused: zero accepted digs in both windows, attempts counted");
	check(json_u(last_row, "\"g_dig_refused\":") > 10,
		  "dig_refused: refusals counted");
	printf("dig_refused: final %s\n", last_row);
	return 0;
}

/* Sol R119 tape 2: no dig target after the first one. */
static int case_dig_no_target(void) {
	dig_mode = DIG_NO_TARGET;
	start_in_nether();
	run_until_done(20000);
	uint32_t wd[2], wn[2];
	json_pair(last_row, "\"w_digs\":[", wd);
	json_pair(last_row, "\"w_none\":[", wn);
	check(json_u(last_row, "\"g_gap_max_ms\":") > 20000,
		  "dig_no_target: missing targets are timed from the first attempt");
	check(wn[0] > 0 && wn[1] > 0 && wd[0] == 0 && wd[1] == 0,
		  "dig_no_target: missing targets counted per window");
	printf("dig_no_target: final %s\n", last_row);
	return 0;
}

/* R3 (b50_nd4): the guest's crossing rolls back (18 = CLIENT_NO_MEM1) while
 * the driver waits for the Nether: a named verdict at once, with the leg
 * evidence in the rows, never a 120 s nether_handoff_timeout. */
static int case_travel(void) {
	memset(&O, 0, sizeof O);
	O.now_ms = 1000;
	O.dim_v0 = O.dim_v1 = O.srv_dim_host = O.srv_dim_guest = 0;
	O.guest_present = true;
	O.host_alive = true;
	O.dims_phase = "hold";
	O.host_phase = "wait";
	snd_arm_config(&(struct snd_config) {.run_id_len = 8});
	unsigned legs_rows = 0;
	for(unsigned i = 0; i < 2000 && !A.done; i++) {
		O.now_ms += 16;
		if(i == 100)
			O.transfer_state = 4, O.transfer_actor = 1;
		if(i == 600) {
			O.transfer_state = 0, O.transfer_actor = 255;
			O.guest_rb_id = 1, O.guest_rb_reason = 18;
		}
		snd_frame(&O, &A);
		if(A.row) {
			if(strstr(A.row, "\"legs\":{\"phase\":\"hold\""))
				legs_rows++;
			snprintf(last_row, sizeof last_row, "%s", A.row);
			snd_row_sent(true);
		}
	}
	check(A.done && !strcmp(A.done, "guest_cross_rolled_back_18"),
		  "travel: the rolled-back crossing is the verdict");
	check(json_u(last_row, "\"ms\":") < 15000,
		  "travel: named at once, not after the 120 s wait");
	check(strstr(last_row, "\"g_rb\":[1,18]") != NULL
			  && strstr(last_row, "\"tx\":[255,0]") != NULL,
		  "travel: the rollback id/reason and transfer state are in the row");
	check(legs_rows >= 3, "travel: rows at each leg change");
	printf("travel: final %s\n", last_row);
	return 0;
}

static int case_refused(void) {
	server_kills = false;
	start_in_nether();
	run_until_done(20000);
	check(A.done && !strcmp(A.done, "lethal1_refused_dim"),
		  "refused: verdict lethal1_refused_dim");
	check(host_deaths == 0, "refused: nobody died");
	return 0;
}

/* a 16x16x16 grid at the origin: floor of obsidian under (8,4,8), netherrack
 * elsewhere below y 5, portal at (8,5..7,8) */
static uint8_t grid[16][16][16];
static bool grid_at(void* user, int x, int y, int z, uint8_t* t) {
	(void)user;
	if(x < 0 || y < 0 || z < 0 || x > 15 || y > 15 || z > 15)
		return false;
	*t = grid[x][y][z];
	return true;
}

static void fixture_init(void) {
	memset(grid, BLOCK_AIR, sizeof grid);
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++) {
			grid[x][0][z] = BLOCK_BEDROCK;
			grid[x][1][z] = grid[x][2][z] = BLOCK_DIRT;
			grid[x][3][z] = BLOCK_GRASS;
		}
	for(int x = 6; x <= 9; x++)
		for(int y = 3; y <= 7; y++)
			grid[x][y][8] = x == 6 || x == 9 || y == 3 || y == 7
				? BLOCK_OBSIDIAN : BLOCK_PORTAL;
}

/* Real scan + main.c adapter; only the server's application is modelled. */
static bool fixture_attempt(bool apply, bool* target) {
	int cell[3];
	*target = snd_dig_target(8, 4, 8.5F, grid_at, NULL, cell);
	if(*target) {
		if(apply) {
			grid[cell[0]][cell[1]][cell[2]] = BLOCK_AIR;
			O.guest_digs++;
		}
		return true;
	}
	refill_call_count = 0;
	if(snd_place_target(8, 4, 8.5F, grid_at, NULL, cell))
		*target = snd_refill(&refill_guest, cell);
	if(*target && apply) {
		assert(refill_call_count == 2);
		assert(refill_calls[0].type == SRPC_HOTBAR_SLOT);
		assert(refill_calls[1].type == SRPC_BLOCK_PLACE);
		assert(refill_calls[1].payload.block_place.x == cell[0]
			&& refill_calls[1].payload.block_place.y == cell[1] - 1
			&& refill_calls[1].payload.block_place.z == cell[2]
			&& refill_calls[1].payload.block_place.side == SIDE_TOP);
		unsigned slot = INVENTORY_SLOT_HOTBAR
			+ refill_calls[0].payload.hotbar_slot.slot;
		struct item_data item = windowc_get_latest(&refill_window)->items[slot];
		assert(item.count > 0 && item.id == BLOCK_NETHERRACK);
		grid[cell[0]][cell[1]][cell[2]] = item.id;
		item.count--;
		windowc_slot_change(&refill_window, slot, item);
		fixture_places++;
	}
	return false; /* placement is never an applied dig */
}

static int case_refill(bool kit) {
	fixture_init();
	int cell[3];
	while(snd_dig_target(8, 4, 8.5F, grid_at, NULL, cell))
		grid[cell[0]][cell[1]][cell[2]] = BLOCK_AIR;
	check(snd_place_target(8, 4, 8.5F, grid_at, NULL, cell),
		  "refill: depleted fixture still has a safe placement target");
	refill_inventory_init(kit);
	refill_call_count = 0;
	check(snd_refill(&refill_guest, cell) == kit,
		  "refill: actual adapter fails on empty hotbar, succeeds with kit");
	check(refill_call_count == (kit ? 2u : 0u),
		  "refill: empty inventory posts nothing; kit posts select then place");
	check(windowc_get_latest(&refill_window)->items[INVENTORY_SLOT_HOTBAR].count
			  == (kit ? 64u : 0u), "refill: adapter never mutates inventory");
	fixture_active = true;
	start_in_nether();
	run_until_done(20000);
	uint32_t wn[2], wd[2];
	json_pair(last_row, "\"w_none\":[", wn);
	json_pair(last_row, "\"w_digs\":[", wd);
	check(A.done && !strcmp(A.done, "ok"), "refill: both death windows completed");
	check(kit ? wn[0] == 0 && wn[1] == 0 : wn[0] > 0 && wn[1] > 0,
		  "refill: empty hotbar reports missing targets in both windows; kit w_none stays zero");
	check(kit ? fixture_places > 0 && wd[0] > 0 && wd[1] > 0
			  : fixture_places == 0 && wd[0] == 0 && wd[1] == 0,
		  "refill: only kit supplies placements and later applied digs");
	check(kit ? json_u(last_row, "\"g_dig_refused\":") >= fixture_places
			  : json_u(last_row, "\"g_dig_refused\":") == 0,
		  "refill: posted refills use g_dig_refused, never applied-dig count");
	printf("refill kit=%u: %u placements, final %s\n", kit, fixture_places, last_row);
	windowc_destroy(&refill_window);
	return 0;
}

static int case_target(void) {
	memset(grid, BLOCK_AIR, sizeof grid);
	int c[3];
	check(!snd_dig_target(8, 5, 8, grid_at, NULL, c),
		  "target: no diggable block -> no target");
	check(!snd_place_target(8, 5, 8, grid_at, NULL, c),
		  "refill: empty world has no support, never places into void");
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++)
			for(int y = 0; y < 5; y++)
				grid[x][y][z] = BLOCK_NETHERRACK;
	for(int x = 7; x <= 9; x++)
		for(int z = 7; z <= 9; z++)
			grid[x][4][z] = BLOCK_OBSIDIAN;
	grid[8][5][8] = grid[8][6][8] = BLOCK_PORTAL;
	check(snd_dig_target(8, 5, 8, grid_at, NULL, c),
		  "target: netherrack around the guest is found");
	check(!(c[0] >= 7 && c[0] <= 9 && c[2] >= 7 && c[2] <= 9 && c[1] <= 6),
		  "target: never under the guest's 3x3 floor");
	uint8_t t = BLOCK_AIR;
	(void)grid_at(NULL, c[0], c[1], c[2], &t);
	check(t == BLOCK_NETHERRACK, "target: a netherrack cell");
	static const int nb[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
								 {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
	bool clean = true;
	for(int k = 0; k < 6; k++) {
		uint8_t n;
		if(grid_at(NULL, c[0] + nb[k][0], c[1] + nb[k][1], c[2] + nb[k][2], &n)
		   && (n == BLOCK_LAVA_STILL || n == BLOCK_LAVA_FLOW))
			clean = false;
	}
	check(clean, "target: no lava neighbour (intact frame neighbours are safe)");
	/* lava next to every candidate in reach -> no target */
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++)
			grid[x][3][z] = BLOCK_LAVA_STILL;
	int d[3];
	bool any = snd_dig_target(8, 5, 8, grid_at, NULL, d);
	check(!any || d[1] < 2 || d[1] > 4,
		  "target: cells touching lava are never chosen");
	/* b54_nd1 retained DIM-1 save: y0 bedrock, y1..2 dirt, y3
	 * grass; portal x[-2,1], z0, y3..7. Tape gx=0, gy=5.62,
	 * gz=.5 (feet y4); offset x/z by 8 into this fixture. */
	fixture_init();
	refill_inventory_init(true);
	unsigned applied[2] = {0, 0}, no_target = 0, refills = 0;
	/* Include settling and tail attempts, not just one lucky pick. */
	for(unsigned i = 0; i < 160; i++) {
		int target[3];
		const float feet_y = i % 3 == 0 ? 5.2F : 4.0F;
		if(!snd_dig_target(8, feet_y, 8.5F, grid_at, NULL, target)) {
			if(snd_place_target(8, feet_y, 8.5F, grid_at, NULL, target)) {
				refill_call_count = 0;
				if(!snd_refill(&refill_guest, target)) {
					no_target++;
					continue;
				}
				check(grid[target[0]][target[1]][target[2]] == BLOCK_AIR,
					  "refill: only replaces air");
				check(grid[target[0]][target[1] - 1][target[2]] != BLOCK_AIR,
					  "refill: destination has solid backing");
				check(target[0] + 1 <= 7.7F || target[0] >= 8.3F
					  || target[2] + 1 <= 8.2F || target[2] >= 8.8F,
					  "refill: destination never overlaps guest body columns");
				struct item_data item = windowc_get_latest(&refill_window)
					->items[INVENTORY_SLOT_HOTBAR];
				grid[target[0]][target[1]][target[2]] = item.id;
				item.count--;
				windowc_slot_change(&refill_window, INVENTORY_SLOT_HOTBAR, item);
				refills++;
			} else
				no_target++;
			continue;
		}
		uint8_t type = grid[target[0]][target[1]][target[2]];
		check(type == BLOCK_GRASS || type == BLOCK_DIRT || type == BLOCK_NETHERRACK,
			  "Wii fixture: target is terrain, never frame/portal/bedrock");
		check(grid[target[0]][target[1] - 1][target[2]] != BLOCK_AIR,
			  "Wii fixture: target has backing, never a void drop");
		float ax = target[0] > 8 ? target[0] + .01F
			: target[0] < 8 ? target[0] + .99F : 8;
		float az = target[2] > 8 ? target[2] + .01F
			: target[2] < 8 ? target[2] + .99F : 8.5F;
		float ey = feet_y + 1.62F - (target[1] + .999F);
		check((ax - 8) * (ax - 8) + (az - 8.5F) * (az - 8.5F)
			  + ey * ey <= 16.0F,
			  "Wii fixture: re-aim stays inside four-block eye reach");
		if(i >= 2 && i < 24) applied[0]++;
		if(i >= 24 && i < 39) applied[1]++;
		grid[target[0]][target[1]][target[2]] = BLOCK_AIR;
	}
	printf("Wii fixture: applied digs [%u,%u]\n", applied[0], applied[1]);
	check(applied[0] > 0 && applied[1] > 0,
		  "Wii fixture: successive real targets in BOTH death windows");
	printf("Wii fixture: exhausted terrain, %u no-target attempts\n", no_target);
	check(refills > 0, "Wii fixture: exhausted terrain exercises refill then later dig");
	check(no_target == 0,
		  "Wii fixture: depleted reachable terrain never leaves an attempt without a target");
	windowc_destroy(&refill_window);
	/* Safety controls: no mining a suspended island or a lava ceiling,
	 * and never selecting terrain behind an occluding frame/wall. */
	memset(grid, BLOCK_AIR, sizeof grid);
	grid[10][3][8] = BLOCK_DIRT;
	check(!snd_dig_target(8, 4, 8.5F, grid_at, NULL, c),
		  "target: suspended terrain cannot open a void drop");
	grid[10][2][8] = BLOCK_LAVA_STILL;
	check(!snd_dig_target(8, 4, 8.5F, grid_at, NULL, c),
		  "target: lava below the candidate is refused");
	grid[10][2][8] = BLOCK_BEDROCK;
	check(snd_dig_target(8, 4, 8.5F, grid_at, NULL, c),
		  "target: backed terrain beside the guest is reachable");
	grid[9][4][8] = grid[9][5][8] = BLOCK_OBSIDIAN;
	check(!snd_dig_target(8, 4, 8.5F, grid_at, NULL, c),
		  "target: frame occludes the aim, never mined through");
	grid[9][4][8] = grid[9][5][8] = BLOCK_AIR;
	grid[10][3][8] = BLOCK_BEDROCK;
	check(!snd_dig_target(8, 4, 8.5F, grid_at, NULL, c),
		  "target: bedrock is never a dig target");
	memset(grid, BLOCK_LAVA_STILL, sizeof grid);
	grid[10][3][8] = grid[10][4][8] = BLOCK_AIR;
	check(!snd_place_target(8, 4, 8.5F, grid_at, NULL, c),
		  "refill: lava backing and neighbours are refused");
	printf("target: (%d,%d,%d)\n", c[0], c[1], c[2]);
	return 0;
}

int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "";
	if(!strcmp(which, "dormant")) case_dormant();
	else if(!strcmp(which, "happy")) case_happy();
	else if(!strcmp(which, "frozen")) case_frozen();
	else if(!strcmp(which, "stuck2")) case_stuck2();
	else if(!strcmp(which, "refused")) case_refused();
	else if(!strcmp(which, "target")) case_target();
	else if(!strcmp(which, "refill_empty")) case_refill(false);
	else if(!strcmp(which, "refill_kit")) case_refill(true);
	else if(!strcmp(which, "dig_refused")) case_dig_refused();
	else if(!strcmp(which, "travel")) case_travel();
	else if(!strcmp(which, "dig_no_target")) case_dig_no_target();
	else {
		fprintf(stderr, "usage: %s dormant|happy|frozen|stuck2|refused|target|dig_refused|dig_no_target\n",
				argv[0]);
		return 2;
	}
	printf("%s: %s\n", which, failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
