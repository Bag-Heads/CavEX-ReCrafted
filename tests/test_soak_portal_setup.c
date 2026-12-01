/* GPL-3.0-or-later. S3 setup on a source-bound, disposable real-save clone.
 *
 * The renamed application entry is NEVER called: no renderer/window/rig is
 * started. The shipping static S3 phase machine, F1 owner dispatch, client
 * RPC consumers, collision, portal contact/dwell and transfer jobs are used.
 * Link time_get through --wrap=time_get: explicit 50ms frames accelerate
 * timeout math, not physics. This is functional setup proof, not speed proof.
 * Native no-mesher INPUT_READY uses the existing 30s loading-screen fallback.
 * Default stops at actual ACROSS; optional --settle and --bridge-guest
 * continue ordinary physics. The bridge proves guest egress only, without
 * host egress, full route, or Wii PASS claims.
 *
 * Usage: test_soak_portal_setup OWNED_CLONE EXPECTED_SEED NEW_RECEIPT.json [--settle|--bridge-guest]
 */
/* Internal linkage lets -O2 remove the unused application entry and its MP/
 * renderer-only graph before MinGW's PE linker resolves external symbols. */
#define main static soak_unused_program_main
#include "../source/main.c"
#undef main

#include <fcntl.h>
#include <inttypes.h>
#include "entity/combat.h"
#include "network/server_local_state.h"
#include "network/server_local_guest.h"
#include "network/portal_teleporter.h"
#include "soak_terrain_build.h"
#include "soak_portal_setup_slice.h"
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

static struct server_local replay_server;
extern uint32_t g_srv_sim_ticks;
static uint32_t replay_ms;
static int replay_consumer_running;
static unsigned replay_ready_fallbacks;
static unsigned replay_host_markers, replay_guest_ready, replay_landing_arms;
static bool replay_initialized;
static const char* replay_failure;
static double replay_initial[2][3];
struct replay_across_actor {
	int slot, dimension, health, server_dimension, server_health;
	uint32_t generation;
	bool ready, on_ground, portal_contact, client_present, server_present;
	float pos[3], vel[3];
	double server_pos[3];
};
static struct replay_across_actor replay_across[2];
static uint32_t replay_across_ms, replay_across_tick;
static int replay_across_phase, replay_across_host_phase;
static void replay_capture_across(void);

/* Every engine/client read sees this same monotonically increasing clock.
 * time_add_ms does not call time_get; no wrapper recursion. */
ptime_t __wrap_time_get(void) {
	uint32_t ms = __atomic_load_n(&replay_ms, __ATOMIC_ACQUIRE);
	return time_add_ms((ptime_t){.tv_sec = 1000000, .tv_nsec = 0}, ms);
}

static bool replay_integer(const char* s, int64_t* out) {
	char* end;
	errno = 0;
	long long v = strtoll(s, &end, 10);
	if(errno || end == s || *end) return false;
	*out = (int64_t)v;
	return true;
}

static bool replay_marker(const char* clone, int64_t seed) {
	char path[4096], expected[192], got[193];
	int n = snprintf(path, sizeof path, "%s/CWSOAK_OWNED_CLONE", clone);
	if(n < 0 || (size_t)n >= sizeof path) return false;
	n = snprintf(expected, sizeof expected, "CWSOAK_OWNED_CLONE 1 %" PRId64 " %s\n",
		seed, CAVEWII_SOAK_SOURCE_SHA256);
	if(n < 0 || (size_t)n >= sizeof expected) return false;
	FILE* f = fopen(path, "rb");
	if(!f) return false;
	size_t length = fread(got, 1, sizeof got, f);
	bool ok = !ferror(f) && length == (size_t)n && !memcmp(got, expected, length);
	if(fclose(f)) ok = false;
	return ok;
}

static FILE* replay_output(const char* path) {
#ifdef _WIN32
	int fd = _open(path, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
	if(fd < 0) return NULL;
	FILE* f = _fdopen(fd, "wb");
	if(!f) _close(fd);
#else
	int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0666);
	if(fd < 0) return NULL;
	FILE* f = fdopen(fd, "wb");
	if(!f) close(fd);
#endif
	if(!f) remove(path); /* only our exclusively created empty file */
	return f;
}

static void replay_consume_observer(const struct client_rpc* rpc, void* unused) {
	(void)unused;
	if(rpc->type == CRPC_PLAYER_POS && rpc->payload.player_pos.input_epoch)
		replay_host_markers++;
	if(rpc->type == CRPC_LOCAL_GUEST
	   && rpc->payload.local_guest.result == LOCAL_GUEST_GAMEPLAY_READY)
		replay_guest_ready++;
	if(rpc->type == CRPC_LANDING_ARM && !rpc->payload.landing_arm.cancel)
		replay_landing_arms++;
}

static void* replay_consumer(void* unused) {
	(void)unused;
	while(__atomic_load_n(&replay_consumer_running, __ATOMIC_ACQUIRE)) {
		clin_update_drain();
		thread_msleep(1);
	}
	return NULL;
}

/* Keep archives on their creating/server thread. The consumer only applies
 * client RPCs while the bounded server inbox producer may block. Join before
 * reading client state or dispatching any player physics. */
static bool replay_server_update(bool simulation) {
	struct thread consumer;
	__atomic_store_n(&replay_consumer_running, 1, __ATOMIC_RELEASE);
	if(!thread_create(&consumer, replay_consumer, NULL, 64)) {
		replay_failure = "client_consumer_thread_create"; return false;
	}
	replay_server.paused = !simulation;
	server_local_test_update_once(&replay_server);
	__atomic_store_n(&replay_consumer_running, 0, __ATOMIC_RELEASE);
	thread_join(&consumer);
	clin_update_drain();
	return true;
}

static void replay_advance(void) {
	uint32_t ms = __atomic_load_n(&replay_ms, __ATOMIC_RELAXED);
	__atomic_store_n(&replay_ms, ms + 50, __ATOMIC_RELEASE);
}

static void replay_client_pump(void) {
	clin_update_drain();
	/* This is a presentation fallback only. INPUT_READY is still authored by
	 * the real client and processed by the ordinary server mailbox. */
	if(replay_server.input_ack_pending
	   && gstate.players[0].current_screen == &screen_load_world) {
		screen_load_world.update(&screen_load_world, 30.0f);
		replay_ready_fallbacks++;
	}
	clin_update_input_readiness();
	local_transfer_panes_update();
	struct client_session* guest = &gstate.players[1];
	if(guest->local_bound && guest->local_phase == CLIENT_GUEST_ATTACHED
	   && !guest->local_gameplay_ready && !guest->local_pending
	   && !clin_transfer_actor_held(1))
		(void)client_session_request_local_gameplay(guest);
	client_session_flush_local(guest);
	/* These are exactly main.c's guest screen/capture expressions, without
	 * rendering the pinned screen. Menus/recovery are absent in this script. */
	guest->current_screen = (guest->local_gameplay_ready
		|| local_respawn_presentation(guest)) ? &screen_ingame : NULL;
	if(guest->local_player)
		guest->local_player->data.local_player.capture_input = guest->local_gameplay_ready;
}

struct replay_job_watch { uint32_t id; uint64_t rng; bool seen; unsigned slices; };
static struct replay_job_watch replay_jobs[2];
static unsigned replay_find_jobs;
static bool replay_jobs_unchanged(void) {
	for(unsigned owner = 0; owner < 2; owner++) {
		const struct server_transfer_txn* tx = &replay_server.transfer[owner];
		if(!tx->job) continue;
		struct portal_teleporter_test_snapshot snap;
		portal_teleporter_test_snapshot_get(tx->job, &snap);
		struct replay_job_watch* watch = &replay_jobs[owner];
		if(!watch->seen || watch->id != tx->id) {
			watch->seen = true; watch->id = tx->id; watch->rng = snap.rng.seed;
			watch->slices = 0; replay_find_jobs++;
		}
		if(snap.rng.seed != watch->rng) {
			replay_failure = "existing_portal_search_entered_create"; return false;
		}
		watch->slices++;
	}
	return true;
}

static bool replay_health(void) {
	if(replay_server.load_failure_terminal || gstate.world_load_failed) {
		replay_failure = "production_world_load_failed"; return false;
	}
	for(unsigned slot = 0; slot < SERVER_LOCAL_WORLD_SLOTS; slot++) {
		const struct server_world* w = &replay_server.worlds[slot];
		if(w->light_fault || w->gen_storage_failed || w->checkpoint_failed) {
			fprintf(stderr, "FAIL setup world=%u light=%u gen_storage=%u checkpoint=%u\n",
				slot, w->light_fault_reason, w->gen_storage_cause, w->checkpoint_failed);
			replay_failure = "production_world_fault"; return false;
		}
	}
	if((replay_server.player.has_pos && replay_server.player.health <= 0)
	   || (replay_server.guest_actor && replay_server.guest_actor->health <= 0)) {
		replay_failure = "actor_died"; return false;
	}
	struct server_transfer_budget_snapshot budget = {0};
	if(server_transfer_budget_snapshot_get(&budget)
	   && (budget.rollback_id[0] || budget.rollback_id[1])) {
		replay_failure = "portal_transfer_rollback"; return false;
	}
	return replay_jobs_unchanged();
}

static bool replay_load(const char* clone, int64_t seed) {
	blocks_init(); items_init(); recipe_init();
	if(!clin_init() || !svin_init() || !clin_world_payloads_set_enabled(true)) {
		replay_failure = "client_interfaces_or_payloads_init"; return false;
	}
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	gstate.config_user.root = json_value_init_object();
	if(!gstate.config_user.root) { replay_failure = "config_allocation"; return false; }
	clin_process(&(struct client_rpc){.type = CRPC_WORLD_RESET});
	clin_test_set_consume_observer(replay_consume_observer, NULL);
	server_local_test_create_without_thread(&replay_server, false, false, false,
		false, false, false, false);
	replay_initialized = true;
	replay_server.far_view_distance = MAX_VIEW_DISTANCE;
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	/* Match the shipping S3 profile's unconditional boot request. */
	if(hw_run_profile_forces_peaceful(HW_RUN_PROFILE_SPLIT_DIMS_6M))
		server_local_request_difficulty(DIFFICULTY_PEACEFUL);
	if(!server_local_set_split_enabled(&replay_server, true)) {
		replay_failure = "boot_split_enable"; return false;
	}
	svin_set_local_motion(true);
	replay_server.portal_demo = replay_server.portal_demo_showcase = replay_server.portal_demo_split = true;
	/* Match S3's aim/idle host before its actual return/patrol driver owns it. */
	gstate.autopilot.active = true; gstate.autopilot.mode = 1;
	gstate.autopilot.yaw = 0; gstate.autopilot.pitch = GLM_PI * .5F;
	string_t name;
	string_init_set_str(name, clone);
	/* LOAD can publish more than the bounded inbox: use the same real consumer
	 * as updates, rather than discarding the initial world/player handoff. */
	struct thread consumer;
	__atomic_store_n(&replay_consumer_running, 1, __ATOMIC_RELEASE);
	if(!thread_create(&consumer, replay_consumer, NULL, 64)) {
		string_clear(name); replay_failure = "load_consumer_thread_create"; return false;
	}
	bool loaded = server_local_load_world_impl(&replay_server, name);
	__atomic_store_n(&replay_consumer_running, 0, __ATOMIC_RELEASE);
	thread_join(&consumer); clin_update_drain(); string_clear(name);
	int64_t disk_seed = 0;
	int generator = 0;
	if(!loaded || !level_archive_read(&replay_server.level, LEVEL_RANDOM_SEED, &disk_seed, 0)
	   || !level_archive_read(&replay_server.level, LEVEL_CAVEWII_GENERATOR, &generator, 0)
	   || disk_seed != seed || replay_server.worlds[0].seed != seed
	   || generator != CAVEWII_GENERATOR_B173 || replay_server.worlds[0].superflat
	   || replay_server.creative_mode || replay_server.player.dimension != WORLD_DIM_OVERWORLD) {
		replay_failure = "saved_world_identity"; return false;
	}
	bool requested = false;
	for(unsigned frame = 0; frame < 20000; frame++) {
		replay_client_pump();
		if(!replay_server.input_ack_pending && replay_server.player.finished_loading
		   && client_session_host_gameplay_active(&gstate.players[0]) && !requested) {
			if(!client_session_request_local_join(&gstate.players[1])) {
				replay_failure = "guest_join_request"; return false;
			}
			requested = true;
		}
		if(requested && local_session_gameplay_active(&gstate.players[1], 1)) {
			const struct server_player* actors[2] = {&replay_server.player, replay_server.guest_actor};
			if(!actors[1] || actors[1]->dimension != WORLD_DIM_OVERWORLD) return false;
			for(unsigned owner = 0; owner < 2; owner++) {
				replay_initial[owner][0] = actors[owner]->x;
				replay_initial[owner][1] = actors[owner]->y;
				replay_initial[owner][2] = actors[owner]->z;
			}
			if(memcmp(replay_initial[0], replay_initial[1], sizeof replay_initial[0])) {
				replay_failure = "initial_saved_actor_poses_differ"; return false;
			}
			return true;
		}
		replay_advance();
		/* Startup remains transport/loading only. Demo and ordinary simulation
		 * begin together once both actual bodies have been admitted. */
		if(!replay_server_update(false) || !replay_health()) return false;
	}
	replay_failure = "initial_load_or_guest_admission_deadline";
	return false;
}

struct replay_phase_event { uint32_t ms, server_tick; int phase, host_phase; unsigned legs; };
static struct replay_phase_event replay_events[256];
static unsigned replay_event_count;
static uint32_t replay_setup_start_ms, replay_setup_start_tick;
static void replay_event(void) {
	struct replay_phase_event e = {.ms = replay_ms - replay_setup_start_ms,
		.server_tick = g_srv_sim_ticks - replay_setup_start_tick,
		.phase = s_split_dims_phase, .host_phase = s_split_dims_host_phase,
		.legs = s_split_dims_patrol_legs};
	if(replay_event_count) {
		struct replay_phase_event* last = &replay_events[replay_event_count - 1];
		if(last->phase == e.phase && last->host_phase == e.host_phase && last->legs == e.legs) return;
	}
	if(replay_event_count < sizeof replay_events / sizeof *replay_events)
		replay_events[replay_event_count++] = e;
	else replay_failure = "phase_receipt_overflow";
	printf("SETUP ms=%u tick=%u phase=%s host=%s legs=%u\n", e.ms, e.server_tick,
		split_dims_phase_name(), split_dims_host_phase_name(), e.legs);
}

static void replay_cameras(const struct hw_run_config* cfg) {
	struct client_session* host = &gstate.players[0];
	if(host->local_player && client_session_host_gameplay_active(host))
		camera_attach(&host->camera, host->local_player, 1.0F, .05F);
	struct client_session* guest = &gstate.players[1];
	if(guest->local_player && local_session_gameplay_active(guest, 1)) {
		struct camera_player_view owner = {.world = view_terrain(1), .ride = &guest->ride,
			.sleeping = guest->sleeping,
			.yaw = glm_rad((float)(cfg->split_guest_yaw_deg + s_guest_heading_extra_deg)),
			.pitch = guest->camera.ry};
		camera_attach_owned(&guest->camera, guest->local_player, 1.0F, .05F, &owner);
	}
}

static bool replay_setup(void) {
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	hw_run_apply_profile(&cfg, HW_RUN_PROFILE_SPLIT_DIMS_6M);
	cfg.enabled = true;
	/* The setup's script policy is identical before ACROSS in short/long S3.
	 * Long-route enabling is deliberately outside this setup-only executable. */
	s_split_dims_armed = true;
	replay_setup_start_ms = replay_ms;
	replay_setup_start_tick = g_srv_sim_ticks;
	for(unsigned frame = 0; frame < 12000 && !replay_failure; frame++) {
		replay_client_pump();
		unsigned slots[2];
		unsigned n = clin_world_live_slots(slots);
		bool host = game_state_client_entities_active(&gstate);
		bool guest_only = !host && local_frame_loading_policy().guest_continues;
		int guest_slot = guest_only ? clin_world_view_slot(1) : -1;
		if(host) split_dims_host_return_pre_tick();
		if(host && gstate.autopilot.active) autopilot_tick();
		if(host || guest_only)
			main_client_host_tick_dispatch(slots, n, host, guest_only, guest_slot);
		if(local_session_gameplay_active(&gstate.players[1], 1)) {
			struct input_player_frame input = replay_guest_input(cfg);
			replay_event();
			if(s_split_dims_phase == SPLIT_DIMS_ACROSS) {
				struct hw_split_dims_evidence evidence = {0};
				split_dims_fill(&evidence);
				if(evidence.host_commits != 2 || evidence.guest_commits != 1
				   || s_split_dims_patrol_legs != 61 || !evidence.rel_rx
				   || evidence.dim_v0 != 0 || evidence.dim_v1 != -1
				   || !evidence.dims_active || replay_find_jobs != 3
				   || !local_session_gameplay_active(&gstate.players[0], 0)
				   || !gstate.players[0].local_player || !gstate.players[1].local_player
				   || gstate.players[0].local_player->world != view_terrain(0)
				   || gstate.players[1].local_player->world != view_terrain(1)) {
					replay_failure = "across_missing_actual_setup_receipts"; return false;
				}
				replay_capture_across();
				return replay_health();
			}
			main_client_guest_tick_dispatch(&input);
		}
		replay_cameras(&cfg);
		if(s_split_dims_phase == SPLIT_DIMS_TIMEOUT
		   || s_split_dims_host_phase == SPLIT_DIMS_HOST_TIMEOUT) {
			replay_failure = "shipping_setup_phase_timeout_or_unsafe_return"; return false;
		}
		replay_advance();
		if(!replay_server_update(true) || !replay_health()) return false;
	}
	if(!replay_failure) replay_failure = "total_setup_deadline";
	return false;
}

/* Diagnostic continuation: ordinary 20 Hz client/server physics after the
 * accepted ACROSS receipt, with both scripted movement inputs neutral. */
static bool replay_settle(void) {
	gstate.autopilot.active = false;
	for(unsigned frame = 0; frame < 120; frame++) {
		replay_client_pump();
		unsigned slots[2];
		unsigned n = clin_world_live_slots(slots);
		bool host = game_state_client_entities_active(&gstate);
		bool guest_only = !host && local_frame_loading_policy().guest_continues;
		main_client_host_tick_dispatch(slots, n, host, guest_only,
			guest_only ? clin_world_view_slot(1) : -1);
		if(local_session_gameplay_active(&gstate.players[1], 1)) {
			struct input_player_frame input = {0};
			input.connected = true;
			main_client_guest_tick_dispatch(&input);
		}
		replay_advance();
		if(!replay_server_update(true) || !replay_health()) return false;
		if(frame % 20 == 19) {
			const struct entity* g = gstate.players[1].local_player;
			printf("SETTLE frame=%u guest=(%.6f,%.6f,%.6f) vel=(%.6f,%.6f,%.6f) ground=%d transfer=%d\n",
				frame + 1, g->pos[0], g->pos[1], g->pos[2],
				g->vel[0], g->vel[1], g->vel[2], g->on_ground,
				replay_server.transfer[1].job != NULL);
		}
	}
	return true;
}

static unsigned replay_bridge_ticks;
static bool replay_bridge_proven;
static int replay_bridge_first[3], replay_bridge_exit[3];
static bool replay_bridge_host_portal, replay_bridge_guest_portal;
static bool replay_portal_overlap(struct world* w, float px, float feet, float pz) {
	for(int x = (int)floorf(px - .3F + .001F);
	    x <= (int)floorf(px + .3F - .001F); x++)
		for(int y = (int)floorf(feet + .001F);
		    y <= (int)floorf(feet + 1.8F - .001F); y++)
			for(int z = (int)floorf(pz - .3F + .001F);
			    z <= (int)floorf(pz + .3F - .001F); z++)
				if(world_get_block(w, x, y, z).type == BLOCK_PORTAL) return true;
	return false;
}
static bool replay_guest_in_portal(const struct entity* e) {
	return replay_portal_overlap(e->world, e->pos[0],
		e->pos[1] - PLAYER_EYE_HEIGHT, e->pos[2]);
}
static void replay_capture_across(void) {
	replay_across_ms = replay_ms - replay_setup_start_ms;
	replay_across_tick = g_srv_sim_ticks - replay_setup_start_tick;
	replay_across_phase = s_split_dims_phase;
	replay_across_host_phase = s_split_dims_host_phase;
	for(unsigned actor = 0; actor < 2; actor++) {
		struct replay_across_actor* out = &replay_across[actor];
		const struct entity* body = gstate.players[actor].local_player;
		const struct server_player* player = actor ? replay_server.guest_actor : &replay_server.player;
		out->slot = clin_world_view_slot(actor);
		const struct client_world_context* ctx = out->slot >= 0
			? client_ctx_registry_current(clin_world_contexts(), (unsigned)out->slot) : NULL;
		out->generation = ctx ? ctx->server_generation : 0;
		out->ready = local_session_gameplay_active(&gstate.players[actor], actor);
		out->client_present = body != NULL;
		if(body) {
			const struct world* world = body->world;
			out->dimension = world ? world->dimension : -128;
			memcpy(out->pos, body->pos, sizeof out->pos);
			memcpy(out->vel, body->vel, sizeof out->vel);
			out->on_ground = body->on_ground;
			out->health = body->health;
			out->portal_contact = world && replay_guest_in_portal(body);
		}
		out->server_present = player && player->has_pos;
		if(out->server_present) {
			out->server_pos[0] = player->x;
			out->server_pos[1] = player->y;
			out->server_pos[2] = player->z;
			out->server_dimension = player->dimension;
			out->server_health = player->health;
		}
	}
}

static bool replay_bridge_cell_safe(struct world* w, int x, int y, int z) {
	float tx = x + .5F, tz = z + .5F;
	struct AABB floor = {tx - .25F, y - .1F, tz - .25F,
		tx + .25F, (float)y, tz + .25F};
	struct AABB body = {tx - .299F, y + .01F, tz - .299F,
		tx + .299F, y + 1.799F, tz + .299F};
	for(int yy = y - 1; yy <= y + 1; yy++) {
		int type = world_get_block(w, x, yy, z).type;
		if(type == BLOCK_WATER_FLOW || type == BLOCK_WATER_STILL
		   || type == BLOCK_LAVA_FLOW || type == BLOCK_LAVA_STILL
		   || type == BLOCK_FIRE || type == BLOCK_CACTUS) return false;
	}
	return world_find_chunk(w, x, y - 1, z)
		&& world_aabb_intersection(w, &floor)
		&& !world_aabb_intersection(w, &body);
}

/* Verify the route controller's first center is reachable from the actual
 * settled portal arrival using ordinary guest input and live collision. */
static bool replay_bridge(void) {
	struct entity* body = gstate.players[0].local_player;
	struct entity* e = gstate.players[1].local_player;
	if(!body || !e
	   || ((struct world*)body->world)->dimension != WORLD_DIM_OVERWORLD
	   || ((struct world*)e->world)->dimension != WORLD_DIM_NETHER) {
		replay_failure = "settled_actors_missing_dimensions"; return false;
	}
	replay_bridge_host_portal = replay_guest_in_portal(body);
	replay_bridge_guest_portal = replay_guest_in_portal(e);
	printf("BRIDGE_START host_portal=%d guest_portal=%d host=(%.6f,%.6f) guest=(%.6f,%.6f)\n",
		replay_bridge_host_portal, replay_bridge_guest_portal,
		body->pos[0], body->pos[2], e->pos[0], e->pos[2]);
	static const int directions[4][2] = {{0,1},{0,-1},{1,0},{-1,0}};
	int x = (int)floorf(e->pos[0]), z = (int)floorf(e->pos[2]);
	int y = (int)floorf(e->pos[1] - PLAYER_EYE_HEIGHT + .05F);
	float tx = x + .5F, tz = z + .5F;
	replay_bridge_first[0] = x; replay_bridge_first[1] = y; replay_bridge_first[2] = z;
	if(!replay_bridge_cell_safe(e->world, x, y, z)) {
		replay_failure = "first_route_cell_unsafe"; return false;
	}
	int exit_x = 0, exit_z = 0;
	bool found_exit = false;
	for(unsigned i = 0; i < 4 && !found_exit; i++) {
		int nx = x + directions[i][0], nz = z + directions[i][1];
		if(replay_bridge_cell_safe(e->world, nx, y, nz)
		   && !replay_portal_overlap(e->world, nx + .5F, y, nz + .5F)) {
			exit_x = nx; exit_z = nz; found_exit = true;
		}
	}
	if(!found_exit) {
		replay_failure = "no_adjacent_dry_portal_exit"; return false;
	}
	replay_bridge_exit[0] = exit_x; replay_bridge_exit[1] = y; replay_bridge_exit[2] = exit_z;
	printf("BRIDGE_EXIT first=(%d,%d,%d) exit=(%d,%d,%d)\n",
		x,y,z,exit_x,y,exit_z);
	bool first_center_reached = false;
	unsigned stable_ticks = 0;
	for(unsigned frame = 0; frame < 160; frame++) {
		replay_client_pump();
		unsigned slots[2];
		unsigned n = clin_world_live_slots(slots);
		bool host = game_state_client_entities_active(&gstate);
		bool guest_only = !host && local_frame_loading_policy().guest_continues;
		main_client_host_tick_dispatch(slots, n, host, guest_only,
			guest_only ? clin_world_view_slot(1) : -1);
		if(!first_center_reached && hypotf(tx - e->pos[0], tz - e->pos[2]) < .12F) {
			first_center_reached = true;
			tx = exit_x + .5F; tz = exit_z + .5F;
		}
		float dx = tx - e->pos[0], dz = tz - e->pos[2];
		float distance = hypotf(dx, dz);
		struct input_player_frame input = {.connected = true};
		input.down[IB_FORWARD] = distance >= .12F;
		input.down[IB_SNEAK] = distance < .25F;
		if(input.down[IB_FORWARD]) e->orient[0] = atan2f(dx, dz);
		main_client_guest_tick_dispatch(&input);
		replay_advance();
		if(!replay_server_update(true) || !replay_health()) return false;
		replay_bridge_ticks++;
		if(((struct world*)body->world)->dimension != WORLD_DIM_OVERWORLD
		   || ((struct world*)e->world)->dimension != WORLD_DIM_NETHER
		   || !replay_server.guest_actor || replay_server.guest_actor->dimension != WORLD_DIM_NETHER
		   || replay_server.transfer[0].job || replay_server.transfer[1].job) {
			replay_failure = "bridge_lost_safe_nether_body"; return false;
		}
		if(hypotf(tx - e->pos[0], tz - e->pos[2]) < .12F
		   && body->on_ground && e->on_ground
		   && !replay_guest_in_portal(e)) {
			if(replay_server.player.dimension != WORLD_DIM_OVERWORLD
			   || fabs(replay_server.player.x - body->pos[0]) > .75
			   || fabs(replay_server.player.z - body->pos[2]) > .75
			   || fabs(replay_server.player.y - body->pos[1]) > .5
			   || fabs(replay_server.guest_actor->x - e->pos[0]) > .75
			   || fabs(replay_server.guest_actor->z - e->pos[2]) > .75
			   || fabs(replay_server.guest_actor->y - e->pos[1]) > .5) {
				replay_failure = "bridge_server_client_pose_diverged"; return false;
			}
			if(++stable_ticks < 20) continue;
			replay_bridge_proven = true;
			replay_bridge_host_portal = replay_guest_in_portal(body);
			replay_bridge_guest_portal = replay_guest_in_portal(e);
			printf("BRIDGE guest=(%.6f,%.6f,%.6f) target=(%.1f,%d,%.1f) ticks=%u\n",
				e->pos[0], e->pos[1] - PLAYER_EYE_HEIGHT, e->pos[2],
				tx, y, tz, replay_bridge_ticks);
			return true;
		} else stable_ticks = 0;
	}
	replay_bridge_host_portal = replay_guest_in_portal(body);
	replay_bridge_guest_portal = replay_guest_in_portal(e);
	printf("BRIDGE_END host_portal=%d guest_portal=%d guest=(%.6f,%.6f) target=(%.6f,%.6f)\n",
		replay_bridge_host_portal, replay_bridge_guest_portal,
		e->pos[0], e->pos[2], tx, tz);
	replay_failure = "first_route_center_not_reached";
	return false;
}

static bool replay_write_actor(FILE* f, unsigned actor) {
	const struct entity* body = gstate.players[actor].local_player;
	const struct server_player* p = actor ? replay_server.guest_actor : &replay_server.player;
	int slot = clin_world_view_slot(actor);
	const struct client_world_context* ctx = slot >= 0
		? client_ctx_registry_current(clin_world_contexts(), (unsigned)slot) : NULL;
	const struct world* world = body ? body->world : NULL;
	if(fprintf(f, "{\"actor\":%u,\"slot\":%d,\"generation\":%u,\"dimension\":%d,\"gameplay_ready\":%s,\"initial_saved_pose\":[%.17g,%.17g,%.17g],\"client\":",
		actor, slot, ctx ? ctx->server_generation : 0, world ? world->dimension : -128,
		local_session_gameplay_active(&gstate.players[actor], actor) ? "true" : "false",
		replay_initial[actor][0], replay_initial[actor][1], replay_initial[actor][2]) < 0) return false;
	if(body) {
		if(fprintf(f, "{\"x\":%.9g,\"eye_y\":%.9g,\"feet_y\":%.9g,\"z\":%.9g,\"velocity\":[%.9g,%.9g,%.9g],\"on_ground\":%s,\"health\":%d}",
			body->pos[0], body->pos[1], body->pos[1] - PLAYER_EYE_HEIGHT, body->pos[2],
			body->vel[0], body->vel[1], body->vel[2], body->on_ground ? "true" : "false", body->health) < 0) return false;
	} else if(fputs("null", f) == EOF) return false;
	if(fputs(",\"server\":", f) == EOF) return false;
	if(p && p->has_pos) {
		if(fprintf(f, "{\"x\":%.17g,\"eye_y\":%.17g,\"z\":%.17g,\"dimension\":%d,\"health\":%d}",
			p->x, p->y, p->z, p->dimension, p->health) < 0) return false;
	} else if(fputs("null", f) == EOF) return false;
	return fputs("}", f) != EOF;
}

static bool replay_write_across_actor(FILE* f, unsigned actor) {
	const struct replay_across_actor* a = &replay_across[actor];
	if(fprintf(f, "{\"actor\":%u,\"slot\":%d,\"generation\":%u,\"dimension\":%d,\"gameplay_ready\":%s,\"client\":",
		actor, a->slot, a->generation, a->dimension, a->ready ? "true" : "false") < 0) return false;
	if(a->client_present) {
		if(fprintf(f, "{\"x\":%.9g,\"eye_y\":%.9g,\"feet_y\":%.9g,\"z\":%.9g,\"velocity\":[%.9g,%.9g,%.9g],\"on_ground\":%s,\"health\":%d,\"portal_contact\":%s}",
			a->pos[0], a->pos[1], a->pos[1] - PLAYER_EYE_HEIGHT, a->pos[2],
			a->vel[0], a->vel[1], a->vel[2], a->on_ground ? "true" : "false",
			a->health, a->portal_contact ? "true" : "false") < 0) return false;
	} else if(fputs("null", f) == EOF) return false;
	if(fputs(",\"server\":", f) == EOF) return false;
	if(a->server_present) {
		if(fprintf(f, "{\"x\":%.17g,\"eye_y\":%.17g,\"z\":%.17g,\"dimension\":%d,\"health\":%d}",
			a->server_pos[0], a->server_pos[1], a->server_pos[2],
			a->server_dimension, a->server_health) < 0) return false;
	} else if(fputs("null", f) == EOF) return false;
	return fputs("}", f) != EOF;
}

int main(int argc, char** argv) {
	int64_t seed;
	bool bridge = argc == 5 && !strcmp(argv[4], "--bridge-guest");
	bool settle = bridge || (argc == 5 && !strcmp(argv[4], "--settle"));
	if((argc != 4 && !settle) || !replay_integer(argv[2], &seed) || !replay_marker(argv[1], seed)) {
		fprintf(stderr, "FAIL usage/owned clone: %s OWNED_CLONE EXPECTED_SEED NEW_RECEIPT.json [--settle|--bridge-guest]\n", argv[0]); return 2;
	}
	FILE* receipt = replay_output(argv[3]);
	if(!receipt) { fprintf(stderr, "FAIL exclusive receipt open errno=%d\n", errno); return 2; }
	setvbuf(stdout, NULL, _IONBF, 0);
	bool passed = replay_load(argv[1], seed) && replay_setup();
	if(passed && settle) passed = replay_settle();
	if(passed && bridge) passed = replay_bridge();
	if(!passed && !replay_failure) replay_failure = "initial_guest_dimension_or_missing_body";
	/* Diagnose durability before writing the result; no PASS receipt may
	 * survive a later failed pending-checkpoint drain. */
	if(replay_initialized && !server_local_checkpoint_drain(&replay_server)) {
		replay_failure = "final_checkpoint_drain"; passed = false;
	}
	struct hw_split_dims_evidence d = {0};
	if(replay_initialized) split_dims_fill(&d);
	bool written = fprintf(receipt, "{\"schema\":\"CWSOAK_SETUP1\",\"seal\":\"UNSEALED\",\"passed\":%s,\"cause\":\"%s\",\"seed\":%" PRId64
		",\"clock\":\"explicit-20Hz-50ms\",\"profile_forces_peaceful\":true,\"native_no_mesher_readiness_fallback\":true,\"readiness_fallback_calls\":%u,"
		"\"setup_ms\":%u,\"setup_server_ticks\":%u,\"phase\":\"%s\",\"host_phase\":\"%s\",\"patrol_legs\":%u,"
		"\"host_commits\":%u,\"guest_commits\":%u,\"release_applied\":%u,\"host_markers\":%u,\"guest_ready_messages\":%u,"
		"\"landing_arms\":%u,\"existing_find_jobs\":%u,\"egress_scope\":\"guest_only\",\"guest_settled_egress_proven\":%s,"
		"\"host_egress_proven\":false,\"settled_egress_proven\":false,\"bridge_ticks\":%u,"
		"\"bridge_first_cell\":[%d,%d,%d],\"bridge_exit_cell\":[%d,%d,%d],"
		"\"bridge_host_portal_contact\":%s,\"bridge_guest_portal_contact\":%s,\"full_route_replay\":false,\"actors\":[",
		passed ? "true" : "false", replay_failure ? replay_failure : "ok", seed,
		replay_ready_fallbacks, replay_ms - replay_setup_start_ms, g_srv_sim_ticks - replay_setup_start_tick,
		split_dims_phase_name(), split_dims_host_phase_name(), s_split_dims_patrol_legs,
		d.host_commits, d.guest_commits, d.rel_rx, replay_host_markers, replay_guest_ready,
		replay_landing_arms, replay_find_jobs,
		replay_bridge_proven ? "true" : "false", replay_bridge_ticks,
		replay_bridge_first[0], replay_bridge_first[1], replay_bridge_first[2],
		replay_bridge_exit[0], replay_bridge_exit[1], replay_bridge_exit[2],
		replay_bridge_host_portal ? "true" : "false",
		replay_bridge_guest_portal ? "true" : "false") > 0;
	written = written && replay_write_actor(receipt, 0) && fputs(",", receipt) != EOF
		&& replay_write_actor(receipt, 1)
		&& fprintf(receipt, "],\"across_ms\":%u,\"across_server_ticks\":%u,\"across_phase\":%d,\"across_host_phase\":%d,\"across_actors\":[",
			replay_across_ms, replay_across_tick, replay_across_phase, replay_across_host_phase) > 0
		&& replay_write_across_actor(receipt, 0) && fputs(",", receipt) != EOF
		&& replay_write_across_actor(receipt, 1) && fputs("],\"events\":[", receipt) != EOF;
	for(unsigned i = 0; i < replay_event_count && written; i++) {
		struct replay_phase_event* e = &replay_events[i];
		written = fprintf(receipt, "%s{\"ms\":%u,\"server_tick\":%u,\"phase\":%d,\"host_phase\":%d,\"patrol_legs\":%u}",
			i ? "," : "", e->ms, e->server_tick, e->phase, e->host_phase, e->legs) > 0;
	}
	written = written && fprintf(receipt, "],\"generator_source_sha256\":\"%s\",\"build_utc\":\"%s\",\"compiler\":\"%s\"}\n",
		CAVEWII_SOAK_SOURCE_SHA256, CAVEWII_SOAK_BUILD_UTC, __VERSION__) > 0;
	if(fclose(receipt)) written = false;
	/* This disposable clone may contain ordinary autosaves. Never stage it as
	 * an initial fixture: final player poses belong only in the replay receipt. */
	clin_test_set_consume_observer(NULL, NULL);
	printf("%s S3 setup cause=%s phase=%s host=%s legs=%u\n",
		passed && written ? "PASS" : "FAIL", replay_failure ? replay_failure : written ? "ok" : "receipt_write",
		split_dims_phase_name(), split_dims_host_phase_name(), s_split_dims_patrol_legs);
	return passed && written ? 0 : 1;
}
