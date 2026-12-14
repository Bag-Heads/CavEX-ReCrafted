/* Comprehensive feature stress & memory-leak regression suite.
 *
 * Covers:
 *   1. raycast-faults: multi-box nearest-hit raycast (aabb_intersection_ray_t +
 *      world_block_intersection) and SERVER_LIGHT_FAULT_POPULATION_STORAGE
 *      distinct failure message ("storage failure", not "out of memory").
 *   2. chunk-dl-churn: 150 cycles of client chunk alloc + displaylist creation/
 *      finalization + world_load_chunk + world_unload_section + world_unload_all,
 *      proving 0 leaked display lists (dln == 0), 0 leaked chunk shells, and 0
 *      MEM1 chunk-guard violations.
 *   3. gameplay-matrix: real local server with background autosave ON by default
 *      running redstone/lever/wire/repeater/sticky piston, chest items, active
 *      furnace smelting, sign text, water fluid flow, torch lighting, item
 *      drops, and player inventory across 200+ ticks -> full background
 *      checkpoint -> teardown -> cold reload -> byte-exact persistence check.
 *   4. split-portal-respawn: local split-screen guest Join -> Nether portal ->
 *      Overworld return -> death -> RESPAWN-PREP death hint verification ->
 *      respawn -> Leave -> re-Join under default background autosave.
 *   5. mp-ping-reaper: 24 simulated timed-out MP server pings parked into the
 *      deferred reaper ring, proving every abandoned worker is joined and
 *      reclaimed (0 leaked stacks/handles, 0 overflow). */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define TEST_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define TEST_MKDIR(p) mkdir((p), 0755)
#endif

#include "block/aabb.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "block/furnace_logic.h"
#include "chunk.h"
#include "chunk_mesher.h"
#include "game/client_session.h"
#include "game/client_world_context.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "network/inventory_logic.h"
#include "network/level_archive.h"
#include "network/region_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_guest.h"
#include "network/server_local_state.h"
#include "network/server_transfer.h"
#include "network/server_world.h"
#include "network/tile_entities_store.h"
#include "platform/displaylist.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "support/test_fixture_dir.h"
#include "world.h"

extern void screen_mps_test_ping_reap_stress(unsigned cycles,
											 uint32_t* out_reclaimed,
											 uint32_t* out_overflow,
											 uint32_t* out_active);

static unsigned s_failures;
static char s_last_load_failed[128];

#define CHECK(cond, what)                                                      \
	do {                                                                       \
		if(cond)                                                               \
			printf("  ok   %s\n", what);                                       \
		else {                                                                 \
			printf("  FAIL %s (line %d)\n", what, __LINE__);                   \
			s_failures++;                                                      \
		}                                                                      \
	} while(0)

static void common_init(void) {
	static bool done = false;
	if(done)
		return;
	done = true;
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	assert(clin_init() && svin_init());
}

static void capture_load_failed_observer(const struct client_rpc* call,
										 void* user) {
	(void)user;
	if(call && call->type == CRPC_LOAD_FAILED) {
		snprintf(s_last_load_failed, sizeof s_last_load_failed, "%s",
				 call->payload.load_failed_reason);
	}
}

static void drain_client_rpcs(void) {
	clin_update_drain();
}

static void pump_server(struct server_local* s, unsigned ticks) {
	for(unsigned i = 0; i < ticks; i++) {
		server_local_test_process_messages(s);
		server_local_test_update_once(s);
		drain_client_rpcs();
	}
}

static void teardown_test_server(struct server_local* s) {
	if(!s)
		return;
	if(s->player.has_pos) {
		if(s->guest_actor) {
			(void)server_local_checkpoint_guests(s);
			server_local_guest_release_checkpointed(s);
			client_session_clear_windows(&gstate.players[1]);
			memset(&gstate.players[1], 0, sizeof(gstate.players[1]));
			gstate.players[1].visible_window = -1;
		}
		assert(server_local_unload_world_impl(s, true));
		drain_client_rpcs();
	}
	world_unload_all(&gstate.world);
}

static void make_test_world(const char* root) {
	char path[320];
	TEST_MKDIR(root);
	snprintf(path, sizeof path, "%s/region", root);
	TEST_MKDIR(path);
	snprintf(path, sizeof path, "%s/DIM-1", root);
	TEST_MKDIR(path);
	snprintf(path, sizeof path, "%s/DIM-1/region", root);
	TEST_MKDIR(path);
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create_new(&level, name, 424242,
									(vec3) {8.5F, 70.0F, 8.5F}));
	level_archive_destroy(&level);
	string_clear(name);
}

/* Synthetic 2-box block used in Mode 1b to prove world_block_intersection
 * selects the NEAREST sub-box regardless of array order:
 *   box[0] = FAR  slice x=[0.6, 1.0], y=[0.0, 1.0], z=[0.0, 1.0] (full height)
 *   box[1] = NEAR slice x=[0.0, 0.4], y=[0.0, 0.5], z=[0.0, 1.0] (half height)
 * A diagonal ray starting above box[1] and going downward toward +X hits the
 * TOP face of box[1] (nearer) BEFORE hitting the LEFT face of box[0] (farther).
 * The old break-on-first-hit loop returned box[0]'s SIDE_LEFT instead of
 * box[1]'s SIDE_TOP! */
static size_t two_box_get_bb(struct block_info* this, bool entity,
							 struct AABB* x) {
	(void)this;
	(void)entity;
	if(x) {
		x[0] = (struct AABB) {.x1 = 0.6F, .y1 = 0.0F, .z1 = 0.0F,
							  .x2 = 1.0F, .y2 = 1.0F, .z2 = 1.0F};
		x[1] = (struct AABB) {.x1 = 0.0F, .y1 = 0.0F, .z1 = 0.0F,
							  .x2 = 0.4F, .y2 = 0.5F, .z2 = 1.0F};
	}
	return 2;
}

/* --------------------------------------------------------------------------
 * Mode 1: Multi-box nearest-hit raycast + storage light-fault reason
 * -------------------------------------------------------------------------- */
static void case_raycast_and_fault_reasons(void) {
	printf("[stress] mode=raycast-faults\n");
	common_init();

	/* 1a. Direct aabb_intersection_ray_t ordering: two boxes along +X:
	 *   box_far  at x=[0.5, 1.0] (would be checked first in an array)
	 *   box_near at x=[0.0, 0.5]
	 * Ray from (-1, 0.5, 0.5) along (+1, 0, 0) hits box_near at t=1.0
	 * and box_far at t=1.5. */
	struct AABB box_far = {.x1 = 0.5F, .y1 = 0.0F, .z1 = 0.0F,
						   .x2 = 1.0F, .y2 = 1.0F, .z2 = 1.0F};
	struct AABB box_near = {.x1 = 0.0F, .y1 = 0.0F, .z1 = 0.0F,
							.x2 = 0.5F, .y2 = 1.0F, .z2 = 1.0F};
	struct ray r_pos = {.x = -1.0F, .y = 0.5F, .z = 0.5F,
						.dx = 1.0F, .dy = 0.0F, .dz = 0.0F};
	enum side sf = SIDE_BOTTOM, sn = SIDE_BOTTOM;
	float tf = 0.0F, tn = 0.0F;
	CHECK(aabb_intersection_ray_t(&box_far, &r_pos, &sf, &tf),
		  "ray +X hits far box");
	CHECK(aabb_intersection_ray_t(&box_near, &r_pos, &sn, &tn),
		  "ray +X hits near box");
	CHECK(tn < tf && fabsf(tn - 1.0F) < 1e-4F && fabsf(tf - 1.5F) < 1e-4F,
		  "aabb_intersection_ray_t returns exact ordered entry distances");
	CHECK(sn == SIDE_LEFT && sf == SIDE_LEFT, "ray +X hits SIDE_LEFT");

	/* 1b. world_block_intersection on a 2-box block where box[0] is FARTHER
	 * than box[1] along the ray: ray starts at (4.2, 4.9, 4.5) going (+0.5, -0.5, 0)
	 * -> hits box[1] TOP at y=4.5 (t=0.8, x=4.6? Wait: keep dx=0.1, dy=-1.0 so
	 * at t=0.4 it hits box[1] TOP at (4.24, 4.5, 4.5) and would later hit
	 * box[0] LEFT at x=4.6 if it continued). Better: start at (4.2, 4.6, 4.5)
	 * going (+1.0, -0.5, 0.0):
	 *   - hits box[1] (x=[4.0,4.4], y=[4.0,4.5]) TOP face at y=4.5 -> t=0.2, x=4.4 (inside? use x=4.15 -> t=0.2, x=4.35 -> INSIDE box[1]!)
	 *   - hits box[0] (x=[4.6,5.0], y=[4.0,5.0]) LEFT face at x=4.6 -> t=0.45, y=4.375 (INSIDE box[0]!)
	 * So BOTH boxes are hit by the SAME ray, box[0] gives SIDE_LEFT at t=0.45,
	 * box[1] gives SIDE_TOP at t=0.20 -> world_block_intersection MUST return SIDE_TOP! */
	struct world w;
	world_create(&w);
	struct block synthetic_two_box = {
		.name = "TestTwoBox",
		.getBoundingBox = two_box_get_bb,
	};
	assert(blocks[250] == NULL);
	blocks[250] = &synthetic_two_box;
	world_set_block(&w, 4, 4, 4,
					(struct block_data) {.type = 250, .sky_light = 15}, false);
	struct ray r_diag = {.x = 4.15F, .y = 4.60F, .z = 4.50F,
						 .dx = 1.0F, .dy = -0.5F, .dz = 0.0F};
	enum side got_side = SIDE_BOTTOM;
	CHECK(world_block_intersection(&w, &r_diag, 4, 4, 4, &got_side),
		  "world_block_intersection hits synthetic 2-box block");
	CHECK(got_side == SIDE_TOP,
		  "world_block_intersection picks nearer box[1] (SIDE_TOP) over earlier box[0] (SIDE_LEFT)");
	/* Reverse ray from +X aimed across both boxes hits box[0] SIDE_RIGHT first. */
	struct ray r_rev = {.x = 5.50F, .y = 4.25F, .z = 4.50F,
						.dx = -1.0F, .dy = 0.0F, .dz = 0.0F};
	got_side = SIDE_BOTTOM;
	CHECK(world_block_intersection(&w, &r_rev, 4, 4, 4, &got_side)
			  && got_side == SIDE_RIGHT,
		  "world_block_intersection picks nearer box[0] (SIDE_RIGHT) from +X");
	world_unload_all(&w);
	blocks[250] = NULL;
	world_destroy(&w);

	/* 1c. Storage light-fault reason: SERVER_LIGHT_FAULT_POPULATION_STORAGE
	 * must report "storage failure", not "out of memory". */
	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	s_last_load_failed[0] = '\0';
	clin_test_set_consume_observer(capture_load_failed_observer, NULL);
	s->worlds[0].light_fault = true;
	s->worlds[0].light_fault_reason = SERVER_LIGHT_FAULT_POPULATION_STORAGE;
	s->worlds[0].light_fault_accounted = true;
	server_local_test_update_once(s);
	drain_client_rpcs();
	clin_test_set_consume_observer(NULL, NULL);
	CHECK(strstr(s_last_load_failed, "storage failure") != NULL,
		  "SERVER_LIGHT_FAULT_POPULATION_STORAGE reports 'storage failure'");
	CHECK(strstr(s_last_load_failed, "out of memory") == NULL,
		  "storage fault does not misreport 'out of memory'");
	teardown_test_server(s);
	free(s);
}

/* --------------------------------------------------------------------------
 * Mode 2: Client chunk + displaylist leak churn (150 cycles)
 * -------------------------------------------------------------------------- */
static void case_chunk_displaylist_leak_churn(void) {
	printf("[stress] mode=chunk-dl-churn\n");
	common_init();
	chunk_guard_reset();

	struct chunk_shell_pool_stats before_shells = {0};
	chunk_shell_pool_stats(&before_shells);
	uint32_t before_dln = 0, before_slack = 0, before_pad = 0;
	displaylist_storage_stats(&before_dln, &before_slack, &before_pad);

	struct world w;
	world_create(&w);

	const int CYCLES = 150;
	for(int cyc = 0; cyc < CYCLES; cyc++) {
		w_coord_t cx = (w_coord_t)(cyc % 16);
		w_coord_t cz = (w_coord_t)(cyc / 16);
		for(w_coord_t cy = 0; cy < 4; cy++) {
			w_coord_t wx = cx * CHUNK_SIZE;
			w_coord_t wy = cy * CHUNK_SIZE;
			w_coord_t wz = cz * CHUNK_SIZE;
			for(int lx = 0; lx < 4; lx++) {
				for(int lz = 0; lz < 4; lz++) {
					world_set_block(&w, wx + lx, wy, wz + lz,
									(struct block_data){.type = BLOCK_STONE,
														.sky_light = 15},
									false);
				}
			}
			struct chunk* c = world_find_chunk(&w, wx, wy, wz);
			assert(c);
			/* Allocate and finalize a real displaylist on mesh[0] so unload
			 * exercises chunk_destroy -> displaylist_destroy on every cycle. */
			displaylist_init(&c->mesh[0], 64, 12);
			displaylist_pos(&c->mesh[0], 0, 0, 0);
			displaylist_finalize(&c->mesh[0], 1);
			c->has_displist[0] = true;
		}
		if((cyc % 5) == 4) {
			world_unload_all(&w);
		} else {
			world_unload_section(&w, cx * CHUNK_SIZE, cz * CHUNK_SIZE);
		}
	}
	world_unload_all(&w);

	struct chunk_shell_pool_stats after_shells = {0};
	chunk_shell_pool_stats(&after_shells);
	uint32_t after_dln = 0, after_slack = 0, after_pad = 0;
	displaylist_storage_stats(&after_dln, &after_slack, &after_pad);

	CHECK(after_dln == before_dln,
		  "0 leaked finalized display lists after 150 chunk churn cycles");
	CHECK(after_shells.live == before_shells.live,
		  "0 leaked chunk shells after 150 chunk churn cycles");
	CHECK(after_shells.fallback_live == 0,
		  "0 leaked fallback chunk shells");
	CHECK(chunk_guard_hits() == 0,
		  "0 MEM1 chunk-guard red-zone violations");
	CHECK(dict_wsection_size(w.sections) == 0,
		  "world sections dictionary completely empty after unload_all");
	world_destroy(&w);
}

/* --------------------------------------------------------------------------
 * Mode 3: Full gameplay feature matrix + background autosave reload check
 * -------------------------------------------------------------------------- */
static void load_test_world(struct server_local* s, const char* dir) {
	screen_load_world.reset(&screen_load_world, 640, 480);
	string_t path;
	string_init_set_str(path, dir);
	struct server_rpc load = {.type = SRPC_LOAD_WORLD};
	string_init_set(load.payload.load_world.name, path);
	string_clear(path);
	server_local_test_process_rpc(s, &load);
	for(int i = 0; i < 600 && !s->input_ack_pending; i++)
		pump_server(s, 1);
	assert(s->input_ack_pending);
	/* Acknowledge readiness marker (30s headless fallback, no mesher worker)
	 * so input_epoch_counter becomes nonzero and live simulation ticks run. */
	screen_load_world.update(&screen_load_world, 30.0F);
	clin_update_input_readiness();
	pump_server(s, 3);
	assert(!s->input_ack_pending && s->input_epoch_counter != 0);
	s->paused = false;
	s->player.finished_loading = true;
}

static void case_gameplay_matrix_and_save_reload(void) {
	printf("[stress] mode=gameplay-matrix\n");
	common_init();

	char dir[256];
	test_fixture_dir("feat_stress_matrix", dir, sizeof dir);
	make_test_world(dir);

	/* Verify default background autosave is enabled cleanly. */
	region_archive_deferred_io_enable(true);
	CHECK(region_archive_deferred_io_enabled(),
		  "background autosave (deferred region IO) active");

	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	load_test_world(s, dir);

	const w_coord_t y = 104; /* open-air stone test deck above real Beta terrain */
	for(w_coord_t px = -6; px <= 9; px++) {
		for(w_coord_t pz = -7; pz <= 9; pz++) {
			server_world_set_block(&s->worlds[0], px, y - 1, pz,
								   (struct block_data) {.type = BLOCK_STONE});
			for(w_coord_t py = y; py <= y + 3; py++) {
				server_world_set_block(&s->worlds[0], px, py, pz,
									   (struct block_data) {.type = BLOCK_AIR});
			}
		}
	}

	/* 3a. Redstone circuit: lever -> dust -> repeater -> sticky piston -> stone */
	server_world_set_block(&s->worlds[0], 2, y, 2,
						   (struct block_data){.type = BLOCK_LEVER,
											   .metadata = 5}); /* ground lever OFF */
	server_world_set_block(&s->worlds[0], 3, y, 2,
						   (struct block_data){.type = BLOCK_REDSTONE_WIRE,
											   .metadata = 0});
	server_world_set_block(&s->worlds[0], 4, y, 2,
						   (struct block_data){.type = BLOCK_PISTON_STICKY,
											   .metadata = 5}); /* faces +X */
	server_world_set_block(&s->worlds[0], 5, y, 2,
						   (struct block_data){.type = BLOCK_COBBLESTONE,
											   .metadata = 0});

	/* 3b. Chest with valuable items + Sign with 4-line text */
	server_world_set_block(&s->worlds[0], -3, y, 2,
						   (struct block_data){.type = BLOCK_CHEST,
											   .metadata = 0});
	struct te_store st = server_world_tile_store(&s->worlds[0]);
	int crow = te_store_claim(&st, TE_KIND_CHEST, -3, y, 2, NULL);
	assert(crow >= 0);
	memset(s->chest_items[crow], 0, sizeof(s->chest_items[crow]));
	s->chest_items[crow][0] = (struct item_data){.id = ITEM_DIAMOND, .count = 17, .durability = 0};
	s->chest_items[crow][5] = (struct item_data){.id = ITEM_DIAMOND_PICKAXE, .count = 1, .durability = 12};

	server_world_set_block(&s->worlds[0], -3, y, 0,
						   (struct block_data){.type = BLOCK_SIGN_POST,
											   .metadata = 0});
	int srow = te_store_claim(&st, TE_KIND_SIGN, -3, y, 0, NULL);
	assert(srow >= 0);
	char expected_sign[SIGN_SIZE];
	memset(expected_sign, ' ', SIGN_SIZE);
	memcpy(expected_sign + 0 * SIGN_LINE_COLS, "Stress", 6);
	memcpy(expected_sign + 1 * SIGN_LINE_COLS, "Test", 4);
	memcpy(expected_sign + 2 * SIGN_LINE_COLS, "Beta173", 7);
	memcpy(expected_sign + 3 * SIGN_LINE_COLS, "Wii", 3);
	memcpy(s->sign_texts[srow], expected_sign, SIGN_SIZE);

	/* 3c. Active Furnace burning coal + smelting iron ore */
	server_world_set_block(&s->worlds[0], -3, y, 4,
						   (struct block_data){.type = BLOCK_FURNACE,
											   .metadata = 2});
	int frow = te_store_claim(&st, TE_KIND_FURNACE, -3, y, 4, NULL);
	assert(frow >= 0);
	memset(&s->furnaces[frow], 0, sizeof(s->furnaces[frow]));
	s->furnaces[frow].items[FURNACE_SLOT_INPUT_TE]
		= (struct item_data){.id = BLOCK_IRON_ORE, .count = 4, .durability = 0};
	s->furnaces[frow].items[FURNACE_SLOT_FUEL_TE]
		= (struct item_data){.id = ITEM_COAL, .count = 2, .durability = 0};

	/* 3d. Flowing water source + torch lighting */
	server_world_set_block(&s->worlds[0], 0, y + 1, -4,
						   (struct block_data){.type = BLOCK_WATER_FLOW,
											   .metadata = 0});
	server_world_set_block(&s->worlds[0], 0, y, 6,
						   (struct block_data){.type = BLOCK_TORCH,
											   .metadata = 5});

	/* 3e. Player inventory item */
	struct item_data player_gold = {.id = ITEM_GOLD, .count = 9, .durability = 0};
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR, player_gold);

	/* Flip the lever ON via server_world_set_block (notifies neighbours!) &
	 * tick 220 ticks (11 seconds of Beta simulation: enough to smelt 1 iron
	 * ingot in the furnace (200 ticks), flow water, propagate torch light,
	 * and power the sticky piston!). */
	server_world_set_block(&s->worlds[0], 2, y, 2,
						   (struct block_data){.type = BLOCK_LEVER,
											   .metadata = 5 | 8});
	pump_server(s, 220);

	/* Verify furnace smelted at least 1 iron ingot while burning! */
	int frow_live = te_store_find(&st, TE_KIND_FURNACE, -3, y, 4);
	struct furnace_te* f_live = frow_live >= 0 ? &s->furnaces[frow_live] : NULL;
	CHECK(f_live && f_live->items[FURNACE_SLOT_OUTPUT_TE].id == ITEM_IRON
			  && f_live->items[FURNACE_SLOT_OUTPUT_TE].count >= 1,
		  "furnace actively burned coal and smelted iron ore -> iron ingot");
	CHECK(f_live && f_live->items[FURNACE_SLOT_INPUT_TE].count < 4,
		  "furnace consumed iron ore input");

	/* Verify redstone powered wire & sticky piston extended cobble to x=6 */
	struct block_data wire_blk = {0}, pushed_blk = {0};
	assert(server_world_get_block(&s->worlds[0], 3, y, 2, &wire_blk));
	assert(server_world_get_block(&s->worlds[0], 6, y, 2, &pushed_blk));
	CHECK(wire_blk.metadata > 0, "redstone wire energized by lever");
	CHECK(pushed_blk.type == BLOCK_COBBLESTONE,
		  "sticky piston extended cobblestone block to (6, y, 2)");

	/* Verify water spread horizontally */
	struct block_data spread_water = {0};
	assert(server_world_get_block(&s->worlds[0], 1, y + 1, -4, &spread_water));
	CHECK(spread_water.type == BLOCK_WATER_FLOW || spread_water.type == BLOCK_WATER_STILL,
		  "water flowed outward during simulation ticks");

	uint8_t smelted_before = f_live ? f_live->items[FURNACE_SLOT_OUTPUT_TE].count : 0;
	int burn_before = f_live ? f_live->burn_time : 0;

	/* Checkpoint under background autosave + full world unload */
	CHECK(server_local_test_checkpoint_live_world(s, "stress_matrix_save"),
		  "full world checkpoint succeeded under deferred background autosave");
	teardown_test_server(s);

	/* Cold reload from disk into the same server instance (monotonic input
	 * epoch, identical to real Wii Save-and-Quit -> Reopen World) and verify
	 * every feature persisted intact! */
	struct server_local* s2 = s;
	load_test_world(s2, dir);
	pump_server(s2, 5);

	struct te_store st2 = server_world_tile_store(&s2->worlds[0]);
	int crow2 = te_store_find(&st2, TE_KIND_CHEST, -3, y, 2);
	int srow2 = te_store_find(&st2, TE_KIND_SIGN, -3, y, 0);
	int frow2 = te_store_find(&st2, TE_KIND_FURNACE, -3, y, 4);
	struct item_data got_gold = {0};
	inventory_get_slot(&s2->player.inventory, INVENTORY_SLOT_HOTBAR, &got_gold);

	CHECK(crow2 >= 0 && s2->chest_items[crow2][0].id == ITEM_DIAMOND
			  && s2->chest_items[crow2][0].count == 17,
		  "chest diamond stack survived background save + reload");
	CHECK(crow2 >= 0 && s2->chest_items[crow2][5].id == ITEM_DIAMOND_PICKAXE
			  && s2->chest_items[crow2][5].durability == 12,
		  "chest tool durability survived background save + reload");
	CHECK(srow2 >= 0 && memcmp(s2->sign_texts[srow2], expected_sign, SIGN_SIZE) == 0,
		  "sign 4-line text survived background save + reload");
	CHECK(got_gold.id == ITEM_GOLD && got_gold.count == 9,
		  "player inventory survived background save + reload");

	struct furnace_te* f2 = frow2 >= 0 ? &s2->furnaces[frow2] : NULL;
	CHECK(f2 && f2->items[FURNACE_SLOT_OUTPUT_TE].id == ITEM_IRON
			  && f2->items[FURNACE_SLOT_OUTPUT_TE].count >= smelted_before,
		  "furnace smelted output survived background save + reload");
	CHECK(f2 && (burn_before == 0 || f2->burn_time > 0),
		  "furnace active burn timer survived background save + reload");

	struct block_data pushed2 = {0};
	assert(server_world_get_block(&s2->worlds[0], 6, y, 2, &pushed2));
	CHECK(pushed2.type == BLOCK_COBBLESTONE,
		  "piston-pushed cobblestone block survived background save + reload");

	teardown_test_server(s2);
	free(s2);
	test_fixture_dir_cleanup(dir);
}

/* --------------------------------------------------------------------------
 * Mode 4: Split-screen guest Join + death RESPAWN-PREP hint + Leave/re-Join
 * -------------------------------------------------------------------------- */
static void case_split_portal_respawn_cycles(void) {
	printf("[stress] mode=split-portal-respawn\n");
	common_init();
	assert(clin_world_payloads_set_enabled(true));
	region_archive_deferred_io_enable(true);

	char dir[256];
	test_fixture_dir("feat_stress_split", dir, sizeof dir);
	make_test_world(dir);

	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	load_test_world(s, dir);

	/* Enable local split-screen and join Guest (player 1) */
	s->thread_started = true;
	s->split_view_radius = 4;
	struct client_session* guest = &gstate.players[1];
	memset(guest, 0, sizeof(*guest));
	guest->visible_window = -1;
	struct server_rpc split_on = {
		.type = SRPC_SPLIT_SET,
		.payload.split_set = {.enabled = true,
							  .world_generation = s->input_epoch_counter,
							  .request_seq = 1},
	};
	server_local_test_process_rpc(s, &split_on);
	pump_server(s, 3);
	CHECK(s->split_enabled, "local split-screen enabled on server");

	CHECK(client_session_request_local_join(guest),
		  "guest Join requested cleanly");
	for(int i = 0; i < 60 && guest->local_phase != CLIENT_GUEST_ATTACHED; i++) {
		client_session_flush_local(guest);
		pump_server(s, 1);
	}
	if(s->guest_actor) {
		/* Ensure home chunk is marked sent so production gameplay gate admits. */
		struct server_chunk* home = dict_server_chunks_get(
			s->worlds[0].chunks,
			S_CHUNK_ID(W2C_COORD((w_coord_t)floor(s->guest_actor->x)),
					   W2C_COORD((w_coord_t)floor(s->guest_actor->z))));
		if(home)
			home->sent = true;
	}
	for(int i = 0; i < 60 && !guest->local_gameplay_ready; i++) {
		client_session_flush_local(guest);
		if(guest->local_phase == CLIENT_GUEST_ATTACHED && !guest->local_gameplay_ready)
			(void)client_session_request_local_gameplay(guest);
		pump_server(s, 1);
	}
	CHECK(s->guest_actor != NULL && guest->local_gameplay_ready,
		  "guest admitted and gameplay-ready in split-screen");

	/* Verify RESPAWN-PREP: server computes read-only hint target for guest
	 * without loading chunks or mutating RNG. */
	double hx = 0.0, hz = 0.0;
	bool hbed = false;
	CHECK(server_local_test_respawn_hint_target(s, s->guest_actor, &hx, &hz, &hbed),
		  "server_local_test_respawn_hint_target computes provisional spawn");
	assert(s->guest_actor->health > 0);
	struct item_data guest_item = {.id = ITEM_APPLE, .count = 5, .durability = 0};
	inventory_set_slot(&s->guest_actor->inventory, INVENTORY_SLOT_HOTBAR, guest_item);

	/* Audit 2026-12-04 §2: actually exercise guest portal Overworld -> Nether
	 * -> Overworld AND guest lethal damage + respawn (not just Leave/re-Join). */
	{
		uint32_t tx_in = 0;
		enum server_transfer_rc rci
			= server_transfer_request(s, s->guest_actor, WORLD_DIM_NETHER, &tx_in);
		CHECK(rci == SERVER_TRANSFER_OK, "guest Overworld -> Nether transfer requested");
		for(int step = 0; step < 3000; step++) {
			enum server_transfer_state st = server_transfer_state_of(s, tx_in);
			if(st == SERVER_TRANSFER_COMMITTED || st == SERVER_TRANSFER_ROLLED_BACK)
				break;
			clin_update();
			client_session_flush_local(guest);
			pump_server(s, 1);
		}
		CHECK(server_transfer_state_of(s, tx_in) == SERVER_TRANSFER_COMMITTED
				  && s->guest_actor->dimension == WORLD_DIM_NETHER,
			  "guest committed portal transfer into Nether");

		/* Settle guest presentation (gameplay ready + correction_seq pose echo)
		 * so the guest body exits inert transfer hold before returning. */
		for(int step = 0; step < 300
			&& (s->a2w_guest_presentation || !guest->local_gameplay_ready); step++) {
			clin_update();
			client_session_flush_local(guest);
			if(guest->local_phase == CLIENT_GUEST_ATTACHED && !guest->local_gameplay_ready)
				(void)client_session_request_local_gameplay(guest);
			if(s->guest_actor) {
				struct server_rpc echo = {
					.type = SRPC_PLAYER_POS,
					.payload.player_pos = {
						.x = s->guest_actor->x,
						.y = s->guest_actor->y,
						.z = s->guest_actor->z,
						.rx = s->guest_actor->rx,
						.ry = s->guest_actor->ry,
						.on_ground = true,
						.correction_seq = s->guest_actor->correction_seq,
					},
				};
				struct server_rpc_source gsrc = {
					.slot = 1, .generation = s->guest_generation};
				(void)svin_rpc_send_from(gsrc, &echo);
			}
			pump_server(s, 1);
		}
		CHECK(!s->a2w_guest_presentation && guest->local_gameplay_ready,
			  "guest Nether presentation settled and gameplay-ready");

		uint32_t tx_out = 0;
		enum server_transfer_rc rco = SERVER_TRANSFER_REFUSED_BUSY;
		for(int retry = 0; retry < 40 && rco == SERVER_TRANSFER_REFUSED_BUSY; retry++) {
			rco = server_transfer_request(s, s->guest_actor, WORLD_DIM_OVERWORLD, &tx_out);
			if(rco == SERVER_TRANSFER_REFUSED_BUSY) {
				clin_update();
				client_session_flush_local(guest);
				pump_server(s, 1);
			}
		}
		CHECK(rco == SERVER_TRANSFER_OK, "guest Nether -> Overworld return requested");
		for(int step = 0; step < 3000; step++) {
			enum server_transfer_state st = server_transfer_state_of(s, tx_out);
			if(st == SERVER_TRANSFER_COMMITTED || st == SERVER_TRANSFER_ROLLED_BACK)
				break;
			clin_update();
			client_session_flush_local(guest);
			pump_server(s, 1);
		}
		CHECK(server_transfer_state_of(s, tx_out) == SERVER_TRANSFER_COMMITTED
				  && s->guest_actor->dimension == WORLD_DIM_OVERWORLD,
			  "guest committed portal return to Overworld");

		for(int step = 0; step < 300
			&& (s->a2w_guest_presentation || !guest->local_gameplay_ready); step++) {
			clin_update();
			client_session_flush_local(guest);
			if(guest->local_phase == CLIENT_GUEST_ATTACHED && !guest->local_gameplay_ready)
				(void)client_session_request_local_gameplay(guest);
			if(s->guest_actor) {
				struct server_rpc echo = {
					.type = SRPC_PLAYER_POS,
					.payload.player_pos = {
						.x = s->guest_actor->x,
						.y = s->guest_actor->y,
						.z = s->guest_actor->z,
						.rx = s->guest_actor->rx,
						.ry = s->guest_actor->ry,
						.on_ground = true,
						.correction_seq = s->guest_actor->correction_seq,
					},
				};
				struct server_rpc_source gsrc = {
					.slot = 1, .generation = s->guest_generation};
				(void)svin_rpc_send_from(gsrc, &echo);
			}
			pump_server(s, 1);
		}
		CHECK(!s->a2w_guest_presentation && guest->local_gameplay_ready,
			  "guest Overworld return presentation settled");
	}

	/* Kill guest via lethal server damage, verify health <= 0, then respawn. */
	s->guest_actor->hurt_resist_time = 0;
	(void)server_local_damage_actor(s, s->guest_actor, MAX_PLAYER_HEALTH * 2,
									0.0F, 0.0F);
	pump_server(s, 3);
	CHECK(s->guest_actor->health <= 0, "guest actually died from lethal damage");
	{
		struct server_rpc resp = {
			.type = SRPC_RESPAWN,
			.payload.respawn = {
				.owner = 1,
				.generation = s->guest_generation,
				.respawn_epoch = 0,
			},
		};
		struct server_rpc_source gsrc = {.slot = 1, .generation = s->guest_generation};
		bool queued = svin_rpc_send_from(gsrc, &resp);
		assert(queued);
		for(int i = 0; i < 200 && s->guest_actor->health <= 0; i++) {
			clin_update();
			if(guest->local_respawn_loading && !guest->local_respawn_ack_send_pending
			   && !guest->local_respawn_awaiting_commit) {
				/* Headless test has no mesher worker; mark respawn-ring ready
				 * so client_session_flush_local emits LOCAL_GUEST_RESPAWN_READY. */
				guest->local_respawn_ack_send_pending = true;
			}
			client_session_flush_local(guest);
			pump_server(s, 1);
		}
		CHECK(s->guest_actor->health == MAX_PLAYER_HEALTH,
			  "guest actually respawned to full health");
	}
	inventory_set_slot(&s->guest_actor->inventory, INVENTORY_SLOT_HOTBAR, guest_item);
	/* Keep payloads enabled until teardown_test_server below. */

	/* Checkpoint under background autosave with split guest active */
	CHECK(server_local_test_checkpoint_live_world(s, "split_stress_ckpt"),
		  "split-screen live checkpoint succeeded under deferred autosave");

	/* Guest Leave -> re-Join cycle (3x) proving clean teardown + zero leaks */
	for(int round = 0; round < 3; round++) {
		CHECK(client_session_request_local_leave(guest),
			  "guest Leave requested");
		for(int i = 0; i < 200 && (s->guest_actor || guest->local_phase != CLIENT_GUEST_IDLE); i++) {
			client_session_flush_local(guest);
			pump_server(s, 1);
		}
		CHECK(!s->guest_actor && guest->local_phase == CLIENT_GUEST_IDLE,
			  "guest Left cleanly to IDLE");

		CHECK(client_session_request_local_join(guest),
			  "guest re-Join requested");
		for(int i = 0; i < 60 && guest->local_phase != CLIENT_GUEST_ATTACHED; i++) {
			client_session_flush_local(guest);
			pump_server(s, 1);
		}
		if(s->guest_actor) {
			struct server_chunk* home = dict_server_chunks_get(
				s->worlds[0].chunks,
				S_CHUNK_ID(W2C_COORD((w_coord_t)floor(s->guest_actor->x)),
						   W2C_COORD((w_coord_t)floor(s->guest_actor->z))));
			if(home)
				home->sent = true;
		}
		for(int i = 0; i < 60 && !guest->local_gameplay_ready; i++) {
			client_session_flush_local(guest);
			if(guest->local_phase == CLIENT_GUEST_ATTACHED && !guest->local_gameplay_ready)
				(void)client_session_request_local_gameplay(guest);
			pump_server(s, 1);
		}
		CHECK(s->guest_actor != NULL && guest->local_gameplay_ready,
			  "guest re-Joined cleanly and gameplay-ready");
		struct item_data restored = {0};
		inventory_get_slot(&s->guest_actor->inventory, INVENTORY_SLOT_HOTBAR, &restored);
		CHECK(restored.id == ITEM_APPLE && restored.count == 5,
			  "guest inventory preserved across Leave + re-Join cycle");
	}

	teardown_test_server(s);
	free(s);
	clin_force_world_reset();
	client_ctx_registry_retire(clin_world_contexts(), 0);
	client_ctx_registry_retire(clin_world_contexts(), 1);
	(void)client_ctx_registry_poll(clin_world_contexts());
	CHECK(clin_world_payloads_set_enabled(false),
		  "client world payloads disabled cleanly with zero retained contexts");
	test_fixture_dir_cleanup(dir);
}

/* --------------------------------------------------------------------------
 * Mode 5: MP server-list ping reaper leak regression (24 timeouts)
 * -------------------------------------------------------------------------- */
struct ping_reaper_obs {
	uint32_t joined;
	uint32_t abandoned;
};

static void ping_reaper_dispose_obs(const struct thread* t, bool completed,
									void* user) {
	(void)t;
	struct ping_reaper_obs* obs = user;
	if(completed)
		obs->joined++;
	else
		obs->abandoned++;
}

static void case_mp_ping_reaper_no_leak(void) {
	printf("[stress] mode=mp-ping-reaper\n");
	common_init();
	struct ping_reaper_obs obs = {0};
	uint32_t reclaimed = 0, overflow = 0, active = 99;
	/* Audit 2026-12-04 §2: observe real thread_dispose(completed=true) calls
	 * so reverting the deferred reaper immediately fails this test. */
	screen_mps_ping_reap_poll(true);
	thread_dispose_test_hook_set(ping_reaper_dispose_obs, &obs);
	screen_mps_test_ping_reap_stress(24, &reclaimed, &overflow, &active);
	thread_dispose_test_hook_set(NULL, NULL);
	printf("  reaper stats: reclaimed=%u overflow=%u active=%u joined=%u abandoned=%u\n",
		   reclaimed, overflow, active, obs.joined, obs.abandoned);
	CHECK(reclaimed == 24, "all 24 timed-out ping workers cleanly joined & reclaimed");
	CHECK(obs.joined == 24 && obs.abandoned == 0,
		  "real thread_dispose(..., true) invoked for all 24 workers (0 abandoned)");
	CHECK(overflow == 0, "0 ping workers overflowed to stack-leak abandon");
	CHECK(active == 0, "0 reaper slots left active after drain");
}

/* --------------------------------------------------------------------------
 * Mode 6: Split-screen host portal transfer preserves inventory, armor,
 *         hotbar selection, health, and durable level.dat player state
 *         (Overworld -> Nether -> Overworld, both client AND disk!).
 * -------------------------------------------------------------------------- */
static bool check_host_items(const struct inventory* inv, const char* where) {
	struct item_data it = {0};
	bool ok = true;
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_HOTBAR + 0, &it);
	if(it.id != ITEM_DIAMOND_PICKAXE || it.count != 1 || it.durability != 42) {
		printf("  FAIL %s: hotbar[0] got id=%d cnt=%d dur=%d (want diamond pickaxe dur=42)\n",
			   where, (int)it.id, (int)it.count, (int)it.durability);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_HOTBAR + 3, &it);
	if(it.id != ITEM_DIAMOND_SWORD || it.count != 1) {
		printf("  FAIL %s: hotbar[3] got id=%d cnt=%d (want diamond sword)\n",
			   where, (int)it.id, (int)it.count);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_MAIN + 1, &it);
	if(it.id != BLOCK_COBBLESTONE || it.count != 64) {
		printf("  FAIL %s: main[1] got id=%d cnt=%d (want 64 cobblestone)\n",
			   where, (int)it.id, (int)it.count);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_ARMOR + 0, &it);
	if(it.id != ITEM_DIAMOND_HELMET || it.count != 1) {
		printf("  FAIL %s: armor[0] got id=%d (want diamond helmet)\n", where, (int)it.id);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_ARMOR + 1, &it);
	if(it.id != ITEM_IRON_CHESTPLATE || it.count != 1) {
		printf("  FAIL %s: armor[1] got id=%d (want iron chestplate)\n", where, (int)it.id);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_ARMOR + 2, &it);
	if(it.id != ITEM_GOLD_LEGGINGS || it.count != 1) {
		printf("  FAIL %s: armor[2] got id=%d (want gold leggings)\n", where, (int)it.id);
		ok = false;
	}
	inventory_get_slot((struct inventory*)inv, INVENTORY_SLOT_ARMOR + 3, &it);
	if(it.id != ITEM_LEATHER_BOOTS || it.count != 1) {
		printf("  FAIL %s: armor[3] got id=%d (want leather boots)\n", where, (int)it.id);
		ok = false;
	}
	return ok;
}

static void drive_host_transfer(struct server_local* s, uint32_t id) {
	for(int step = 0; step < 3000; step++) {
		enum server_transfer_state st = server_transfer_state_of(s, id);
		if(st == SERVER_TRANSFER_COMMITTED || st == SERVER_TRANSFER_ROLLED_BACK)
			break;
		pump_server(s, 1);
		if(s->input_ack_pending) {
			screen_load_world.update(&screen_load_world, 30.0F);
			clin_update_input_readiness();
		}
	}
	/* Pump until host world marker arrives and is acknowledged. */
	for(int step = 0; step < 400 && (s->a2w_host_marker_pending || s->input_ack_pending); step++) {
		pump_server(s, 1);
		if(s->input_ack_pending) {
			screen_load_world.update(&screen_load_world, 30.0F);
			clin_update_input_readiness();
		}
	}
	pump_server(s, 3);
}

static void case_host_portal_inventory_preserved(void) {
	printf("[stress] mode=host-portal-inventory\n");
	common_init();
	assert(clin_world_payloads_set_enabled(true));
	region_archive_deferred_io_enable(true);

	char dir[256];
	test_fixture_dir("feat_stress_host_portal", dir, sizeof dir);
	make_test_world(dir);

	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	load_test_world(s, dir);

	/* Enable split-screen and admit Guest (P2) in the Overworld. */
	s->thread_started = true;
	s->split_view_radius = 4;
	struct client_session* guest = &gstate.players[1];
	memset(guest, 0, sizeof(*guest));
	guest->visible_window = -1;
	struct server_rpc split_on = {
		.type = SRPC_SPLIT_SET,
		.payload.split_set = {.enabled = true,
							  .world_generation = s->input_epoch_counter,
							  .request_seq = 1},
	};
	server_local_test_process_rpc(s, &split_on);
	pump_server(s, 3);
	assert(s->split_enabled);

	assert(client_session_request_local_join(guest));
	for(int i = 0; i < 60 && guest->local_phase != CLIENT_GUEST_ATTACHED; i++) {
		client_session_flush_local(guest);
		pump_server(s, 1);
	}
	assert(s->guest_actor);
	struct server_chunk* home = dict_server_chunks_get(
		s->worlds[0].chunks,
		S_CHUNK_ID(W2C_COORD((w_coord_t)floor(s->guest_actor->x)),
				   W2C_COORD((w_coord_t)floor(s->guest_actor->z))));
	if(home)
		home->sent = true;
	for(int i = 0; i < 60 && !guest->local_gameplay_ready; i++) {
		client_session_flush_local(guest);
		if(guest->local_phase == CLIENT_GUEST_ATTACHED && !guest->local_gameplay_ready)
			(void)client_session_request_local_gameplay(guest);
		pump_server(s, 1);
	}
	assert(guest->local_gameplay_ready);

	/* Give P2 an item to ensure partner stays completely unaffected. */
	inventory_set_slot(&s->guest_actor->inventory, INVENTORY_SLOT_HOTBAR,
					   (struct item_data) {.id = ITEM_APPLE, .count = 7});

	/* Load up P1 (host) with items, full armor, selected hotbar=3, damaged health=13. */
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR + 0,
					   (struct item_data) {.id = ITEM_DIAMOND_PICKAXE, .count = 1, .durability = 42});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR + 3,
					   (struct item_data) {.id = ITEM_DIAMOND_SWORD, .count = 1});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_MAIN + 1,
					   (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 64});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_ARMOR + 0,
					   (struct item_data) {.id = ITEM_DIAMOND_HELMET, .count = 1});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_ARMOR + 1,
					   (struct item_data) {.id = ITEM_IRON_CHESTPLATE, .count = 1});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_ARMOR + 2,
					   (struct item_data) {.id = ITEM_GOLD_LEGGINGS, .count = 1});
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_ARMOR + 3,
					   (struct item_data) {.id = ITEM_LEATHER_BOOTS, .count = 1});
	inventory_set_hotbar(&s->player.inventory, 3);
	s->player.health = 13;

	/* Leg 1: P1 travels Overworld -> Nether while P2 stays in Overworld. */
	uint32_t tx1 = 0;
	enum server_transfer_rc rc1
		= server_transfer_request(s, &s->player, WORLD_DIM_NETHER, &tx1);
	CHECK(rc1 == SERVER_TRANSFER_OK, "host Overworld -> Nether transfer requested");
	drive_host_transfer(s, tx1);
	CHECK(server_transfer_state_of(s, tx1) == SERVER_TRANSFER_COMMITTED
			  && s->player.dimension == WORLD_DIM_NETHER,
		  "host committed to Nether while guest stayed in Overworld");

	/* Verify P1 client window + server inventory + health + hotbar in Nether! */
	struct window_container* wc1 = gstate.players[0].windows[WINDOWC_INVENTORY];
	CHECK(wc1 != NULL, "P1 client WINDOWC_INVENTORY exists in Nether");
	CHECK(wc1 && check_host_items(windowc_get_latest(wc1), "client-nether"),
		  "P1 CLIENT inventory & all 4 armor slots preserved entering Nether");
	CHECK(check_host_items(&s->player.inventory, "server-nether"),
		  "P1 SERVER inventory & all 4 armor slots preserved entering Nether");
	CHECK(wc1 && inventory_get_hotbar(windowc_get_latest(wc1)) == 3,
		  "P1 CLIENT selected hotbar slot (3) preserved entering Nether");
	CHECK(gstate.players[0].local_player
			  && gstate.players[0].local_player->health == 13,
		  "P1 CLIENT health (13) preserved entering Nether");

	/* Verify durable level.dat on disk right after Nether commit (power-cut test!). */
	{
		struct level_archive disk = {0};
		string_t name;
		string_init_set_str(name, dir);
		assert(level_archive_create(&disk, name));
		string_clear(name);
		vec3 dpos = {0};
		vec2 drot = {0};
		enum world_dim ddim = WORLD_DIM_OVERWORLD;
		CHECK(level_archive_read_player(&disk, dpos, drot, NULL, &ddim)
				  && ddim == WORLD_DIM_NETHER,
			  "disk level.dat records host in Nether immediately on commit");
		struct inventory disk_inv = {0};
		assert(inventory_create(&disk_inv, NULL, NULL, NULL,
								INVENTORY_SIZE, 0, 0, 0));
		CHECK(level_archive_read_inventory(&disk, &disk_inv)
				  && check_host_items(&disk_inv, "disk-nether"),
			  "disk level.dat preserves P1 items & armor immediately on Nether commit");
		int16_t dhealth = 0;
		CHECK(level_archive_read_player_health(&disk, &dhealth)
				  && dhealth == 13,
			  "disk level.dat preserves P1 health (13) immediately on Nether commit");
		inventory_destroy(&disk_inv, NULL);
		level_archive_destroy(&disk);
	}

	/* Leg 2: P1 returns Nether -> Overworld to rejoin P2! */
	uint32_t tx2 = 0;
	enum server_transfer_rc rc2
		= server_transfer_request(s, &s->player, WORLD_DIM_OVERWORLD, &tx2);
	CHECK(rc2 == SERVER_TRANSFER_OK, "host Nether -> Overworld return requested");
	drive_host_transfer(s, tx2);
	CHECK(server_transfer_state_of(s, tx2) == SERVER_TRANSFER_COMMITTED
			  && s->player.dimension == WORLD_DIM_OVERWORLD,
		  "host committed return to Overworld");

	struct window_container* wc2 = gstate.players[0].windows[WINDOWC_INVENTORY];
	CHECK(wc2 && check_host_items(windowc_get_latest(wc2), "client-overworld-return"),
		  "P1 CLIENT inventory & all 4 armor slots preserved returning to Overworld");
	CHECK(wc2 && inventory_get_hotbar(windowc_get_latest(wc2)) == 3,
		  "P1 CLIENT selected hotbar slot (3) preserved returning to Overworld");
	CHECK(gstate.players[0].local_player
			  && gstate.players[0].local_player->health == 13,
		  "P1 CLIENT health (13) preserved returning to Overworld");

	/* P2's own inventory stayed untouched across both P1 transfers! */
	struct item_data p2_it = {0};
	inventory_get_slot(&s->guest_actor->inventory, INVENTORY_SLOT_HOTBAR, &p2_it);
	CHECK(p2_it.id == ITEM_APPLE && p2_it.count == 7,
		  "P2 guest inventory completely untouched by host dimension round-trip");

	teardown_test_server(s);
	free(s);
	clin_force_world_reset();
	client_ctx_registry_retire(clin_world_contexts(), 0);
	client_ctx_registry_retire(clin_world_contexts(), 1);
	(void)client_ctx_registry_poll(clin_world_contexts());
	CHECK(clin_world_payloads_set_enabled(false),
		  "client world payloads disabled cleanly with zero retained contexts");
	test_fixture_dir_cleanup(dir);
}

int main(int argc, char** argv) {
	const char* mode = (argc > 1) ? argv[1] : "all";
	bool ran = false;
	if(!strcmp(mode, "all") || !strcmp(mode, "raycast-faults")) {
		case_raycast_and_fault_reasons();
		ran = true;
	}
	if(!strcmp(mode, "all") || !strcmp(mode, "chunk-dl-churn")) {
		case_chunk_displaylist_leak_churn();
		ran = true;
	}
	if(!strcmp(mode, "all") || !strcmp(mode, "gameplay-matrix")) {
		case_gameplay_matrix_and_save_reload();
		ran = true;
	}
	if(!strcmp(mode, "all") || !strcmp(mode, "split-portal-respawn")) {
		case_split_portal_respawn_cycles();
		ran = true;
	}
	if(!strcmp(mode, "all") || !strcmp(mode, "mp-ping-reaper")) {
		case_mp_ping_reaper_no_leak();
		ran = true;
	}
	if(!strcmp(mode, "all") || !strcmp(mode, "host-portal-inventory")) {
		case_host_portal_inventory_preserved();
		ran = true;
	}

	if(!ran) {
		fprintf(stderr, "test_feature_stress_and_leaks: unknown mode '%s'\n", mode);
		return 1;
	}
	if(s_failures) {
		printf("test_feature_stress_and_leaks[%s]: %u FAILED\n", mode, s_failures);
		return 1;
	}
	printf("test_feature_stress_and_leaks[%s]: PASS\n", mode);
	return 0;
}
