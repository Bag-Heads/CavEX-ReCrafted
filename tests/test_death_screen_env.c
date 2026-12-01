/*
	Deviation-#18 closure: the death->respawn split.

	server_local_set_player_health(lethal) now commits only the DEAD state
	(health<=0, death-position latch, unpaused dwell) and the whole
	drop/journal/respawn transaction runs later in
	server_local_respawn_request (the death screen's Respawn button).

	Drives the real server paths through:
	  S1  alive->dead commit: no drops, no world switch, inventory retained,
	      death position latched, pause cleared;
	  S2  dead is terminal: further lethal writes, heals and hazard damage
	      are all rejected with no armor/i-frame churn
	      [740c583 EntityLiving.attackEntityFrom:312; heal:296];
	  S3  drops spawn at the DEATH position even after the corpse drifted,
	      then the fresh body owns spawn placement + reset state;
	  S4  respawn while alive is a no-op;
	  S5  respawn is gated while a world switch is in flight;
	  S6  bed spawn resolves at RESPAWN time (Beta Minecraft.respawn):
	      a bed destroyed DURING the death-screen dwell diverts to world
	      spawn + clears the bed spawn -- the old death-time resolution
	      would have used the stale bed;
	  S7  the valid-bed half: respawn lands in the bed's first empty cell;
	  S8  quit-while-dead persists health<=0 through the production unload
	      (level.dat round-trip), and a fresh dead load can respawn, with
	      the saved corpse position as the drop-origin fallback.

	The Nether/journal half of the split keeps its own coverage in
	test_death_drop_journal_env.c (every lethal site there now drives
	server_local_respawn_request explicitly). The SRPC_TOGGLE_PAUSE
	dead-guard and the client screen itself are covered by the paused=false
	asserts here plus the visual :8099 capture.
*/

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
#define RMDIR(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define RMDIR(p) rmdir(p)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "entity/combat.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "game/gui/screen_death.h"
#include "graphics/gui_util.h"
#include "network/inventory_logic.h"
#include "network/server_dispenser.h"
#include "network/server_furnace.h"
#include "item/window_container.h"
#include "network/level_archive.h"
#include "cNBT/nbt.h"
#include "item/item_nbt.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h" // full server state (split from server_local.h)
#include "network/server_world.h"
#include "platform/mem2.h"
#include "platform/thread.h"

static char s_fixture_WORLD_ROOT[128]; /* was #define WORLD_ROOT='test_death_screen_env_world' (a literal) */
#define WORLD_ROOT s_fixture_WORLD_ROOT
static volatile int drain_run = 1;
static void* drain_client(void* unused) {
	(void)unused;
	while(drain_run) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static void remove_world_files(const char* root) {
	char path[256];
	const char* files[] = {
		"level.dat",       "level.dat_new", "level.dat_old",
		"death_drops.dat",
		/* Overworld chest/sign archives carry NO dim suffix (unlike the
		 * journal test's Nether chests_dim-1.dat). */
		"chests.dat", "chests.dat_new", "chests.dat_old",
		"signs.dat",  "signs.dat_new",  "signs.dat_old",
		"region/r.0.0.mcr",
	};
	for(size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", root, files[i]);
		remove(path);
	}
}

static void remove_world_dirs(const char* root) {
	char path[256];
	remove_world_files(root);
	snprintf(path, sizeof(path), "%s/region", root);
	RMDIR(path);
	RMDIR(root);
}

static void make_world_dirs(const char* root) {
	char path[256];
	MKDIR(root);
	snprintf(path, sizeof(path), "%s/region", root);
	MKDIR(path);
}

static void create_level_with_hotbar(const char* root, uint16_t item_id) {
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create_new(
		&level, name, 424242, (vec3) {8.5F, 70.0F, 8.5F}));
	level_archive_destroy(&level);
	assert(level_archive_create(&level, name));
	struct item_data items[INVENTORY_SIZE] = {{0}};
	items[INVENTORY_SLOT_HOTBAR]
		= (struct item_data) {.id = item_id, .count = 7};
	struct inventory inventory = {
		.items = items,
		.capacity = INVENTORY_SIZE,
	};
	int16_t health = MAX_PLAYER_HEALTH;
	assert(level_archive_write_player(
		&level, (vec3) {8.5F, 70.0F, 8.5F}, (vec2) {0}, NULL,
		WORLD_DIM_OVERWORLD));
	assert(level_archive_write_inventory(&level, &inventory));
	assert(level_archive_write(&level, LEVEL_PLAYER_HEALTH, &health));
	assert(level_archive_save(&level));
	level_archive_destroy(&level);
	string_clear(name);
}

/* Same hand-init convention as test_death_drop_journal_env.c's init_server,
 * Overworld flavour. read_health_from_level models the production load path
 * (server_local_load_world_impl reads LEVEL_PLAYER_HEALTH verbatim). */
static void init_server_ex(struct server_local* server, const char* root,
						   bool read_health_from_level) {
	memset(server, 0, sizeof(*server));
	rand_gen_seed(&server->rand_src);
	server->container_drop_rng.seed = 0x12345678u;
	string_init_set_str(server->level_name, root);
	assert(level_archive_create(&server->level, server->level_name));
	if(!level_archive_read_death_tx_counter(&server->level,
											&server->death_tx_counter))
		server->death_tx_counter = CAVEWII_DEATH_TX_LEGACY_FLOOR;
	assert(inventory_create(
		&server->player.inventory, &inventory_logic_player, server,
		&server->player,
		INVENTORY_SIZE, 0, 0, 0));
	assert(level_archive_read_inventory(
		&server->level, &server->player.inventory));
	server->player.active_inventory = &server->player.inventory;
	server->player.x = 8.5;
	server->player.y = 70.0;
	server->player.z = 8.5;
	server->player.spawn_x = 8;
	server->player.spawn_y = 70;
	server->player.spawn_z = 8;
	server->player.health = MAX_PLAYER_HEALTH;
	if(read_health_from_level) {
		level_archive_read(&server->level, LEVEL_PLAYER_HEALTH,
						   &server->player.health, 0);
		server->player.has_death_pos = false; /* mirrors the load path */
	}
	server->player.dimension = WORLD_DIM_OVERWORLD;
	server->player.has_pos = true;
	server->player.finished_loading = true;
	server->player.fire = -PLAYER_FIRE_RESISTANCE;
	server->player.oxygen = MAX_OXYGEN;
	server->world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	/* IMP-TE-CAPS: growable tile slabs (all rows free) */
	if(!server_local_te_tables_init(server))
		abort();
	piston_moving_store_init(&server->piston_moving);
	dict_entity_init(server->entities);
	server->world_populate_scratch = server_world_populate_scratch_create();
	assert(server->world_populate_scratch);
	assert(server_world_create_with_populate_scratch(
		&server->world, server->level_name, WORLD_DIM_OVERWORLD, 424242, true,
		server->world_populate_scratch));
	server->world.local = server;
	server->worlds[0].session = server; /* A1a (D1): owning session for services/callbacks */
	assert(!server->death_drop_journal);
	struct server_chunk* chunk = NULL;
	assert(server_world_load_chunk(&server->world, 0, 0, &chunk) && chunk);
}

static void init_server(struct server_local* server, const char* root) {
	init_server_ex(server, root, false);
}

static void free_runtime_entities(struct server_local* server) {
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		free(dict_entity_ref(it)->value);
		dict_entity_next(it);
	}
	dict_entity_clear(server->entities);
}

static void discard_server(struct server_local* server) {
	if(server->player.has_pos)
		server_world_discard(&server->world);
	server_world_populate_scratch_destroy(server->world_populate_scratch);
	server->world_populate_scratch = NULL;
	piston_moving_store_destroy(&server->piston_moving);
	free_runtime_entities(server);
	if(server->level.data)
		level_archive_discard(&server->level);
	if(server->player.active_inventory
	   && server->player.active_inventory != &server->player.inventory)
		inventory_destroy_owned(server->player.active_inventory, &server->player);
	inventory_destroy(&server->player.inventory, &server->player);
	mem2_free_sized(
		server->entity_tick_keys,
		server->entity_tick_capacity * sizeof(*server->entity_tick_keys));
	server->entity_tick_keys = NULL;
	server->entity_tick_count = 0;
	server->entity_tick_capacity = 0;
	server->entity_tick_reserved = 0;
	server->entity_tick_active = false;
	death_drop_journal_free(server->death_drop_journal);
	server->death_drop_journal = NULL;
	string_clear(server->level_name);
}

static size_t count_items_near(struct server_local* server, double x, double y,
							   double z, double radius) {
	size_t count = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && fabs(e->pos[0] - x) <= radius
		   && fabs(e->pos[1] - y) <= radius && fabs(e->pos[2] - z) <= radius)
			count++;
		dict_entity_next(it);
	}
	return count;
}

static size_t count_items_total(struct server_local* server) {
	size_t count = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM)
			count++;
		dict_entity_next(it);
	}
	return count;
}

static void set_fixture_block(struct server_local* server, int x, int y, int z,
							  uint8_t type, uint8_t metadata) {
	/* Fixture-trap note (d12 memory): set_block returns false on an identity
	 * write -- fixture layout must not assert on it. */
	(void)server_world_set_block_silent(
		&server->worlds[0], x, y, z,
		(struct block_data) {.type = type, .metadata = metadata});
}

/* Solid floor at y-1, air at y/y+1 across [x0..x1]x[z0..z1]. */
static void set_fixture_pad(struct server_local* server, int x0, int x1,
							int z0, int z1, int y) {
	for(int x = x0; x <= x1; x++)
		for(int z = z0; z <= z1; z++) {
			set_fixture_block(server, x, y - 1, z, 1 /* stone */, 0);
			set_fixture_block(server, x, y, z, 0 /* air */, 0);
			set_fixture_block(server, x, y + 1, z, 0, 0);
		}
}

/* Producer observer sees the real dispatch reply before the drain discards it. */
static unsigned retry_replies,return_replies;
static void respawn_reply_observer(const struct client_rpc* rpc,void* unused) {
	(void)unused;
	if(rpc->type==CRPC_RETURN_INGAME){return_replies++;return;}
	if(rpc->type!=CRPC_HOST_RESPAWN)return;
	assert(rpc->payload.host_respawn.result==HOST_RESPAWN_RETRY);
	assert(rpc->payload.host_respawn.owner==0
		&&rpc->payload.host_respawn.generation==0
		&&rpc->payload.host_respawn.respawn_epoch==0);
	retry_replies++;
}

/* Real reset/return handlers distinguish a handoff midpoint from saving. */
static void test_death_exit_client_settlement(void) {
	world_create(&gstate.world);dict_entity_init(gstate.entities);
	assert(clin_world_payloads_set_enabled(true));
	clin_process(&(struct client_rpc){.type=CRPC_WORLD_RESET});
	struct client_session* host=&gstate.players[0];
	host->death=(struct death_ui){.active=true,.exit_pending=true,
		.commit_pending=DEATH_COMMIT_EXIT};
	host->current_screen=&screen_death;
	struct client_rpc reset={.type=CRPC_WORLD_RESET,
		.payload.world_reset={.local_entity=0,.dimension=WORLD_DIM_OVERWORLD,
			.world_index=0,.world_generation=1}};
	clin_process(&reset);
	printf("S0 stamped result pending=%d active=%d title=%d\n",
		host->death.exit_pending,host->death.active,host->current_screen==&screen_title);fflush(stdout);
	assert(host->death.exit_pending&&host->death.active
		&&host->current_screen!=&screen_title);
	clin_process(&(struct client_rpc){.type=CRPC_RETURN_INGAME});
	assert(!host->death.exit_pending&&host->death.exit_failed
		&&host->death.active&&host->current_screen!=&screen_title);
	/* A later authoritative alive, settled snapshot can own a loading pane
	 * after the refused save. The global poll must release its death gate.
	 * Readiness is fixture-supplied here, not a terrain/mesher speed claim. */
	assert(host->local_player);host->local_player->health=MAX_PLAYER_HEALTH;
	gstate.world_loaded=true;gstate.world_switch_pending=false;
	host->current_screen=&screen_load_world;
	screen_death_host_respawn_poll();
	assert(!host->death.active&&client_session_host_gameplay_active(host));
	host->local_player->health=0;host->death.active=true;
	/* Fixture re-arms the retry; only untagged actual teardown completes it. */
	host->death.exit_pending=true;host->death.commit_pending=DEATH_COMMIT_EXIT;
	reset.payload.world_reset.world_generation=0;
	clin_process(&reset);
	assert(!host->death.exit_pending&&!host->death.active
		&&host->current_screen==&screen_title);
	puts("S0 real client stamped handoff/refusal/untagged death-save settlement OK");
}

/* critique-1028 death redesign (NOTES.md section 4): pure layout of the
 * two hold buttons and the footer. Widths are the 16 px font's 8 px advance
 * x2 per char (an upper bound for this font; exact widths come from
 * gutil_font_width at render time) and the A1 row's 24 px glyph cell. */
static bool rect_inside(struct menu_rect r, int x0, int y0, int x1, int y1) {
	return r.x >= x0 && r.y >= y0 && r.x + r.w <= x1 && r.y + r.h <= y1;
}
static bool rects_overlap(struct menu_rect a, struct menu_rect b) {
	return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h
		&& b.y < a.y + a.h;
}
static int text_w(const char* s) {
	return (int)strlen(s) * 16;
}
static void test_death_layout(void) {
	assert(!strcmp(DEATH_FOOTER_MOVE, "Move"));
	assert(!strcmp(DEATH_FOOTER_HOLD, "Hold to choose"));
	const int sizes[][2] = {{640, 480}, {854, 480}};
	for(int s = 0; s < 2; s++) {
		const int W = sizes[s][0], H = sizes[s][1];
		const int label_w[2] = {text_w("Respawn"), text_w("Save and quit")};
		struct death_screen_layout L;
		const float none[2] = {0.0F, 0.0F};
		screen_death_layout(W, H, label_w, none, 24, 24, text_w("Move"),
			text_w("Hold to choose"), &L);
		/* Buttons: inside the 32 px safe area, no overlap, label centred and
		 * wholly inside its button (no glyph and no "Hold" any more). */
		for(int k = 0; k < 2; k++) {
			assert(rect_inside(L.button[k], 32, 32, W - 32, H - 32));
			int lx = L.label_x[k], lw = label_w[k];
			assert(lx > L.button[k].x && lx + lw < L.button[k].x + L.button[k].w);
			assert(abs((lx - L.button[k].x) - (L.button[k].x + L.button[k].w
				- (lx + lw))) <= 1);
			assert(L.label_y[k] > L.button[k].y
				&& L.label_y[k] + 16 < L.button[k].y + L.button[k].h);
			assert(L.fill[k].w == 0 && L.line[k].w == 0);
		}
		assert(!rects_overlap(L.button[0], L.button[1]));
		/* Footer: [D-pad] Move  [A] Hold to choose -- the A1 hint row
		 * (10-31): 24 px cells, labels 5 px after the cell, 14 px from a
		 * label's end to the next cell, centred, cell row y 430 (2 px into
		 * the 428-456 strip); horizontally inside the 32 px safe area. */
		struct menu_rect dcell = {L.move_cell_x, L.footer_y, 24, 24};
		struct menu_rect acell = {L.hold_cell_x, L.footer_y, 24, 24};
		struct menu_rect mlab = {L.move_label_x, L.footer_y + 5,
			text_w("Move"), 14};
		struct menu_rect hlab = {L.hold_label_x, L.footer_y + 5,
			text_w("Hold to choose"), 14};
		assert(L.footer_y == DEATH_FOOTER_Y_FULL && L.footer_y == 430);
		assert(L.footer_y == H - GUTIL_HINT_BOTTOM_FULL - GUTIL_HINT_STRIP_H
			+ (GUTIL_HINT_STRIP_H - GUTIL_HINT_GLYPH) / 2);
		assert(L.move_label_x == L.move_cell_x + 24 + GUTIL_HINT_LABEL_GAP);
		assert(L.hold_cell_x == L.move_label_x + text_w("Move") + GUTIL_HINT_GAP);
		assert(L.hold_label_x == L.hold_cell_x + 24 + GUTIL_HINT_LABEL_GAP);
		assert(abs((L.footer_x - 0) - (W - (L.footer_x + L.footer_w))) <= 1);
		const struct menu_rect foot[] = {dcell, mlab, acell, hlab};
		for(int i = 0; i < 4; i++) {
			assert(foot[i].x >= 32 && foot[i].x + foot[i].w <= W - 32);
			/* The A1 strip ends at TV-safe 456 (24 px above the bottom). */
			assert(foot[i].y + foot[i].h <= H - GUTIL_HINT_BOTTOM_FULL);
			for(int k = 0; k < 2; k++)
				assert(!rects_overlap(foot[i], L.button[k]));
			for(int j = i + 1; j < 4; j++)
				assert(!rects_overlap(foot[i], foot[j]));
		}
		/* The hold fill: starts at the button's LEFT inner edge, grows
		 * monotonically with progress, full at 1, clamped beyond. */
		for(int k = 0; k < 2; k++) {
			int prev = -1;
			const float steps[] = {0.1F, 0.25F, 0.5F, 0.75F, 1.0F, 1.5F};
			for(size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
				float f[2] = {0, 0};
				f[k] = steps[i];
				struct death_screen_layout F;
				screen_death_layout(W, H, label_w, f, 24, 24, text_w("Move"),
					text_w("Hold to choose"), &F);
				struct menu_rect r = F.button[k], fr = F.fill[k], ln = F.line[k];
				assert(fr.x == r.x + 2 && fr.y == r.y + 2 && fr.h == r.h - 4);
				assert(ln.x == r.x + 2 && ln.y == r.y + r.h - 5 && ln.h == 3
					   && ln.w == fr.w);
				assert(steps[i] <= 1.0F ? fr.w > prev : fr.w == prev);
				if(steps[i] < 1.0F)
					assert(fr.w < r.w - 4);
				else
					assert(fr.w == r.w - 4);
				prev = fr.w;
				assert(F.fill[1 - k].w == 0);
			}
		}
	}
	/* The compact (split) pane keeps its own bar inside the pane. */
	{
		const int label_w[2] = {text_w("Respawn"), text_w("Leave")};
		struct death_screen_layout L;
		screen_death_layout(640, 240, label_w, NULL, 24, 24, text_w("Move"),
			text_w("Hold to choose"), &L);
		assert(L.footer_y == DEATH_FOOTER_Y_COMPACT
			&& L.footer_y + 24 <= 240 - GUTIL_HINT_BOTTOM_SPLIT);
		assert(!rects_overlap(L.button[0], L.button[1]));
		for(int k = 0; k < 2; k++)
			assert(L.button[k].y + L.button[k].h <= L.footer_y);
	}
	printf("death layout: buttons/labels/fill/footer OK at 640x480, 854x480, "
		   "640x240\n");
}


/* GUEST-RESPAWN-STUCK: "Loading..." (the Respawn button while a respawn
 * loads) is wider than "Respawn". At every size and in the split pane it
 * stays centred inside its button, clear of the other button and of the
 * footer row, which does not move. */
static void test_death_layout_loading(void) {
	const int sizes[][2] = {{640, 480}, {854, 480}, {640, 240}};
	for(int s = 0; s < 3; s++) {
		const int W = sizes[s][0], H = sizes[s][1];
		const char* exits[2] = {"Save and quit", "Leave game"};
		for(int e = 0; e < 2; e++) {
			const int before_w[2] = {text_w("Respawn"), text_w(exits[e])};
			const int label_w[2] = {text_w("Loading..."), text_w(exits[e])};
			struct death_screen_layout B, L;
			screen_death_layout(W, H, before_w, NULL, 24, 24, text_w("Move"),
				text_w("Hold to choose"), &B);
			screen_death_layout(W, H, label_w, NULL, 24, 24, text_w("Move"),
				text_w("Hold to choose"), &L);
			struct menu_rect r = L.button[0];
			int lx = L.label_x[0], lw = label_w[0];
			assert(lx > r.x && lx + lw < r.x + r.w);
			assert(abs((lx - r.x) - (r.x + r.w - (lx + lw))) <= 1);
			assert(L.label_y[0] > r.y && L.label_y[0] + 16 < r.y + r.h);
			struct menu_rect lab = {lx, L.label_y[0], lw, 16};
			assert(!rects_overlap(lab, L.button[1]));
			/* the buttons and the footer are exactly where they were */
			for(int k = 0; k < 2; k++)
				assert(L.button[k].x == B.button[k].x && L.button[k].y == B.button[k].y
					&& L.button[k].w == B.button[k].w && L.button[k].h == B.button[k].h);
			assert(L.footer_x == B.footer_x && L.footer_y == B.footer_y
				&& L.footer_w == B.footer_w);
			struct menu_rect foot = {L.footer_x, L.footer_y, L.footer_w, 24};
			assert(!rects_overlap(lab, foot));
		}
	}
	printf("death layout: \"Loading...\" fits its button at 640x480, 854x480, "
		   "640x240 (split pane)\n");
}
/* DEATHNBT-2: a pinned record (nbt_record 255) is bound to the saved list it
 * was read from. As a new runtime EntityItem it has no saved scope:
 * item_nbt_emit writes an invalid length and the region save refuses the
 * chunk. Beta's EntityItem saves only ItemStack.writeToNBT's id/Count/Damage
 * (EntityItem.java:119-124, ItemStack.java:95-100), so a spawned item takes
 * the held scalars: the Overworld death (slot scatter via spawn_death_item_w,
 * cursor via spawn_item). Q-drop (C36) drops one per press like Beta and
 * every piece is a plain id/Count/Damage entity (before DEATHNBT Q spawned a
 * pinned copy per press without consuming the stack). Dispense refuses pins already; dispenser break scatter and the
 * destroyed-chest spill build fresh id/Count/Damage pieces. */
static size_t count_pinned_items(struct server_local* server) {
	size_t pinned = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && item_data_pinned(&e->data.item.item))
			pinned++;
		dict_entity_next(it);
	}
	return pinned;
}

static size_t count_item_entities(struct server_local* server, uint16_t id) {
	size_t n = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && e->data.item.item.id == id)
			n++;
		dict_entity_next(it);
	}
	return n;
}

static bool has_item_entity(struct server_local* server, uint16_t id,
							uint8_t count) {
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && e->data.item.item.id == id
		   && e->data.item.item.count == count)
			return true;
		dict_entity_next(it);
	}
	return false;
}

static void test_pinned_item_entities_stay_savable(const char* root) {
	const struct item_data pin = {.nbt_record = UINT8_MAX};
	remove_world_dirs(root);
	make_world_dirs(root);
	create_level_with_hotbar(root, 4);
	struct server_local server;
	init_server(&server, root);
	set_fixture_pad(&server, 0, 15, 0, 15, 70);

	/* 1. Q-drop: Q twice, then Ctrl+Q, on a pinned hotbar stack. */
	struct item_data stick = pin;
	stick.id = ITEM_STICK; stick.count = 3;
	inventory_set_slot(&server.player.inventory, INVENTORY_SLOT_HOTBAR, stick);
	struct server_rpc drop = {.type = SRPC_DROP_ITEM,
		.payload.drop_item = {.all = false}};
	server_local_test_process_rpc(&server, &drop);
	server_local_test_process_rpc(&server, &drop);
	drop.payload.drop_item.all = true;
	server_local_test_process_rpc(&server, &drop);
	size_t q_items = count_item_entities(&server, ITEM_STICK);
	size_t q_pinned = count_pinned_items(&server);
	struct item_data held = {0};
	/* C36: Q, Q, Ctrl+Q took 1 + 1 + the last 1; the slot is empty. */
	bool q_kept = !inventory_get_slot(&server.player.inventory,
									  INVENTORY_SLOT_HOTBAR, &held)
		&& held.id == 0 && held.count == 0 && held.nbt_record == 0;
	/* Fixture only: a pin set at runtime has no level.dat record to keep. */
	inventory_clear_slot(&server.player.inventory, INVENTORY_SLOT_HOTBAR);

	/* 2. Dispense (refused for a pin) + dispenser break scatter. */
	set_fixture_block(&server, 2, 70, 2, BLOCK_DISPENSER, 5);
	assert(dispenser_te_register(&server, 2, 70, 2) >= 0);
	struct dispenser_te* d = dispenser_te_lookup(&server, 2, 70, 2);
	assert(d);
	memset(d->items, 0, sizeof(d->items));
	d->items[0] = pin; d->items[0].id = ITEM_DIAMOND; d->items[0].count = 2;
	d->dispenser_random = (struct random_gen) {.seed = 1};
	server_local_dispenser_dispense(&server, 2, 70, 2, 5);
	bool dispense_refused = count_item_entities(&server, ITEM_DIAMOND) == 0
		&& d->items[0].id == ITEM_DIAMOND && d->items[0].count == 2;
	/* Fixture only: a pin set at runtime has no region record to keep. */
	memset(d->items, 0, sizeof(d->items));
	struct item_data scatter[DISPENSER_TE_SLOTS] = {{0}};
	scatter[4] = pin; scatter[4].id = ITEM_COAL; scatter[4].count = 5;
	server_local_dispenser_scatter_contents(&server, 4, 70, 4, scatter);

	/* 3. Destroyed chest spill (BlockChest.onBlockRemoval). */
	struct item_data chest[CHEST_SIZE_STORAGE] = {{0}};
	chest[7] = pin; chest[7].id = ITEM_BREAD; chest[7].count = 4;
	bool chest_ok = server_local_spawn_destroyed_container_items(
		&server, 6, 70, 6, chest, CHEST_SIZE_STORAGE);
	size_t alive_pinned = count_pinned_items(&server);
	bool alive_saved = server_local_test_checkpoint_live_world(
		&server, "deathnbt_alive");
	printf("DEATHNBT-2 alive: q_items=%zu q_pinned=%zu q_kept=%d"
		   " dispense_refused=%d coal=%zu bread=%d chest_ok=%d pinned=%zu"
		   " checkpoint=%d\n", q_items, q_pinned, (int)q_kept,
		   (int)dispense_refused, count_item_entities(&server, ITEM_COAL),
		   (int)has_item_entity(&server, ITEM_BREAD, 4), (int)chest_ok,
		   alive_pinned, (int)alive_saved);
	fflush(stdout);

	/* 4. Overworld death: slot scatter + cursor drop. */
	size_t before_death = count_pinned_items(&server);
	struct item_data apple = pin;
	apple.id = ITEM_APPLE; apple.count = 6;
	inventory_set_slot(&server.player.inventory, INVENTORY_SLOT_MAIN + 2,
					   apple);
	struct item_data cursor = pin;
	cursor.id = ITEM_FEATHER; cursor.count = 2;
	inventory_set_picked_item(&server.player.inventory, cursor);
	assert(server_local_set_player_health(&server, 0));
	assert(server_local_respawn_request(&server));
	size_t death_pinned = count_pinned_items(&server) - before_death;
	bool death_saved = server_local_test_checkpoint_live_world(
		&server, "deathnbt_death");
	printf("DEATHNBT-2 overworld death: pinned=%zu apple=%d feather=%d"
		   " checkpoint=%d\n", death_pinned,
		   (int)has_item_entity(&server, ITEM_APPLE, 6),
		   (int)has_item_entity(&server, ITEM_FEATHER, 2), (int)death_saved);
	fflush(stdout);

	assert(q_items == 3 && q_pinned == 0 && q_kept);
	assert(dispense_refused && chest_ok);
	assert(count_item_entities(&server, ITEM_COAL) > 0);
	assert(has_item_entity(&server, ITEM_BREAD, 4));
	assert(alive_pinned == 0 && alive_saved);
	assert(death_pinned == 0 && death_saved);
	assert(has_item_entity(&server, ITEM_APPLE, 6));
	assert(has_item_entity(&server, ITEM_FEATHER, 2));
	discard_server(&server);
	remove_world_dirs(root);
	printf("S10 pinned stacks: death drops take Beta id/Count/Damage, Q-drop "
		   "drops one per press unpinned, chunk stays savable OK\n");
}

/* ---- S11 (N1STONE): an unreadable saved inventory record never becomes
 * stone. Fixture modes: 'A' = Player.Inventory is a list of TAG_INT (an
 * unknown shape: no record is placeable, the whole scope is held verbatim);
 * 'B' = a real cobblestone x7 in hotbar 0 plus one record in hotbar 5 whose
 * Count is a TAG_INT (unreadable scalar). Beta cannot load either file
 * (InventoryPlayer.readFromNBT casts every tag to NBTTagCompound and reads
 * Count with getByte). */
static nbt_node* s11_inventory(struct level_archive* la) {
	return nbt_find_by_path(la->data, LEVEL_PLAYER_INVENTORY.name);
}

static void s11_write_fixture(const char* root, char mode) {
	create_level_with_hotbar(root, 4 /* cobblestone x7 in hotbar 0 */);
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create(&level, name));
	nbt_node* inv = s11_inventory(&level);
	assert(inv && inv->type == TAG_LIST);
	if(mode == 'A') {
		nbt_node* l = calloc(1, sizeof(*l));
		assert(l);
		l->type = TAG_LIST;
		l->payload.tag_list = calloc(1, sizeof(struct nbt_list));
		assert(l->payload.tag_list);
		INIT_LIST_HEAD(&l->payload.tag_list->entry);
		l->payload.tag_list->data = calloc(1, sizeof(nbt_node));
		assert(l->payload.tag_list->data);
		l->payload.tag_list->data->type = TAG_INT;
		nbt_node* v = calloc(1, sizeof(*v));
		struct nbt_list* w = malloc(sizeof(*w));
		assert(v && w);
		v->type = TAG_INT;
		v->payload.tag_int = 42;
		w->data = v;
		list_add_tail(&w->entry, &l->payload.tag_list->entry);
		nbt_node old = *inv;
		old.name = NULL;
		char* keep = inv->name;
		*inv = *l;
		inv->name = keep;
		free(l);
		nbt_node* oldp = malloc(sizeof(*oldp));
		assert(oldp);
		*oldp = old;
		nbt_free(oldp);
	} else {
		nbt_node fields[3] = {
			{.type = TAG_BYTE, .name = "Slot", .payload.tag_byte = 5},
			{.type = TAG_SHORT, .name = "id", .payload.tag_short = 4},
			{.type = TAG_INT, .name = "Count", .payload.tag_int = 3},
		};
		struct nbt_list wraps[3];
		struct nbt_list sentinel = {.data = NULL};
		INIT_LIST_HEAD(&sentinel.entry);
		for(int k = 0; k < 3; k++) {
			wraps[k].data = &fields[k];
			list_add_tail(&wraps[k].entry, &sentinel.entry);
		}
		nbt_node* c = nbt_clone(&(nbt_node) {
			.type = TAG_COMPOUND, .payload.tag_compound = &sentinel});
		struct nbt_list* e = malloc(sizeof(*e));
		assert(c && e);
		e->data = c;
		list_add_tail(&e->entry, &inv->payload.tag_list->entry);
	}
	level.modified = true;
	assert(level_archive_save(&level));
	level_archive_destroy(&level);
	string_clear(name);
}

/* The saved Inventory value, dumped (lossless form, name included). */
static struct buffer s11_saved_inventory(const char* root) {
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create(&level, name));
	nbt_node* inv = item_nbt_clone_lossless(s11_inventory(&level));
	assert(inv);
	struct buffer b = nbt_dump_binary(inv);
	assert(b.data);
	nbt_free(inv);
	level_archive_destroy(&level);
	string_clear(name);
	return b;
}

/* Saved records, and how many still carry the TAG_INT Count (hdr 03 00 05). */
static size_t s11_saved_records(const char* root, size_t* unreadable) {
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create(&level, name));
	nbt_node* inv = item_nbt_clone_lossless(s11_inventory(&level));
	assert(inv && inv->type == TAG_LIST);
	size_t n = 0;
	*unreadable = 0;
	struct list_head* p;
	list_for_each(p, &inv->payload.tag_list->entry) {
		nbt_node* r = list_entry(p, struct nbt_list, entry)->data;
		n++;
		if(!r || r->type != TAG_RAW_COMPOUND) continue;
		const unsigned char* d = r->payload.tag_byte_array.data;
		static const unsigned char hdr[] = {TAG_INT, 0, 5, 'C', 'o', 'u', 'n', 't'};
		for(int32_t i = 0; i + (int32_t)sizeof(hdr) <= r->payload.tag_byte_array.length; i++)
			if(!memcmp(d + i, hdr, sizeof(hdr)))
				(*unreadable)++;
	}
	nbt_free(inv);
	level_archive_destroy(&level);
	string_clear(name);
	return n;
}

static size_t s11_inventory_stone_items(struct server_local* server,
										size_t* placeholders) {
	size_t items = 0;
	*placeholders = 0;
	for(size_t k = 0; k < INVENTORY_SIZE; k++) {
		struct item_data it = server->player.inventory.items[k];
		if(it.id != 1)
			continue;
		/* A pinned stone is an unreadable record's placeholder; any count it
		 * carries is stone the player could use (Count 0 = holds nothing,
		 * item_data_placeholder). */
		if(item_data_pinned(&it))
			(*placeholders)++;
		items += it.count;
	}
	return items;
}

/* Stone item entities (a Count-0 entity counts as one: it still exists). */
static size_t s11_stone_entity_items(struct server_local* server) {
	size_t n = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && e->data.item.item.id == 1)
			n += e->data.item.item.count ? e->data.item.item.count : 1;
		dict_entity_next(it);
	}
	return n;
}

/* Every check is printed and S11 fails after both modes, so a RED run shows
 * all three load/die/reload cycles of each. */
static bool s11_failed;
#define S11_CHECK(c) do { if(!(c)) { \
	printf("N1STONE CHECK FAILED line %d: %s\n", __LINE__, #c); \
	fflush(stdout); s11_failed = true; } } while(0)

static void test_unreadable_inventory_never_makes_stone(const char* root,
														char mode) {
	remove_world_dirs(root);
	make_world_dirs(root);
	s11_write_fixture(root, mode);
	struct buffer saved = s11_saved_inventory(root);
	size_t first_placeholders = 0;
	for(int cycle = 0; cycle < 3; cycle++) {
		struct server_local server;
		init_server(&server, root);
		size_t placeholders = 0;
		size_t inv_stone = s11_inventory_stone_items(&server, &placeholders);
		size_t loaded_stone = s11_stone_entity_items(&server);
		if(cycle == 0)
			first_placeholders = placeholders;
		struct item_data hb0 = server.player.inventory.items[INVENTORY_SLOT_HOTBAR];
		struct item_data hb5
			= server.player.inventory.items[INVENTORY_SLOT_HOTBAR + 5];
		/* The fixture pad's floor is stone BLOCKS; only items are counted. */
		set_fixture_pad(&server, 0, 15, 0, 15, 70);
		bool placed_stone = false;
		size_t q_stone = 0;
		if(cycle == 0) {
			/* Hold the placeholder (A: hotbar 0, B: hotbar 5), place, Q. */
			server.player.inventory.hotbar_slot = mode == 'A' ? 0 : 5;
			struct server_rpc place = {.type = SRPC_BLOCK_PLACE,
				.payload.block_place = {.x = 6, .y = 69, .z = 6,
										.side = SIDE_TOP}};
			server_local_test_process_rpc(&server, &place);
			struct block_data b = {0};
			placed_stone
				= server_world_get_block(&server.worlds[0], 6, 70, 6, &b)
				&& b.type == 1;
			struct server_rpc drop = {.type = SRPC_DROP_ITEM,
				.payload.drop_item = {.all = true}};
			server_local_test_process_rpc(&server, &drop);
			q_stone = s11_stone_entity_items(&server);
			server.player.inventory.hotbar_slot = 0;
		}
		assert(server_local_set_player_health(&server, 0));
		assert(server_local_respawn_request(&server));
		size_t death_stone = s11_stone_entity_items(&server);
		bool cobble_dropped = has_item_entity(&server, 4, 7);
		size_t after_placeholders = 0;
		size_t after_inv_stone
			= s11_inventory_stone_items(&server, &after_placeholders);
		bool saved_ok
			= server_local_test_checkpoint_live_world(&server, "n1stone");
		printf("N1STONE %c cycle %d: inv_stone=%zu placeholders=%zu"
			   " hb0=%u/%u/%u hb5=%u/%u/%u loaded_stone=%zu placed_stone=%d"
			   " q_stone=%zu death_stone=%zu after_placeholders=%zu"
			   " after_inv_stone=%zu cobble_dropped=%d checkpoint=%d\n",
			   mode, cycle, inv_stone, placeholders, hb0.id, hb0.count,
			   hb0.nbt_record, hb5.id, hb5.count, hb5.nbt_record, loaded_stone,
			   (int)placed_stone, q_stone, death_stone, after_placeholders,
			   after_inv_stone, (int)cobble_dropped, (int)saved_ok);
		fflush(stdout);
		discard_server(&server);
		size_t unreadable = 0;
		size_t records = s11_saved_records(root, &unreadable);
		struct buffer now = s11_saved_inventory(root);
		bool verbatim = now.len == saved.len
			&& !memcmp(now.data, saved.data, now.len);
		printf("N1STONE %c cycle %d: saved records=%zu unreadable_kept=%zu"
			   " verbatim=%d\n", mode, cycle, records, unreadable,
			   (int)verbatim);
		fflush(stdout);
		buffer_free(&now);
		/* No stone from nothing: none held, placed, Q-dropped, dropped at
		 * death or reloaded from the region. */
		S11_CHECK(inv_stone == 0 && after_inv_stone == 0);
		S11_CHECK(!placed_stone && q_stone == 0);
		S11_CHECK(death_stone == 0 && loaded_stone == 0);
		/* The placeholders stay put through the death and never grow. */
		S11_CHECK(placeholders == (mode == 'A' ? (size_t)40 : (size_t)1));
		S11_CHECK(placeholders == first_placeholders
			   && after_placeholders == placeholders);
		/* A real item still drops like Beta (EntityPlayer.onDeath). */
		if(mode == 'B' && cycle == 0)
			S11_CHECK(hb0.id == 4 && hb0.count == 7 && cobble_dropped);
		S11_CHECK(saved_ok);
		/* The unreadable value is still on disk: A byte-for-byte; B keeps
		 * the unreadable record (the dropped cobblestone left the list). */
		if(mode == 'A')
			S11_CHECK(verbatim);
		else
			S11_CHECK(records == 1 && unreadable == 1);
	}
	buffer_free(&saved);
	remove_world_dirs(root);
	printf("S11 N1STONE %c: %s\n", mode, s11_failed ? "FAILED"
		   : "unreadable inventory record never makes stone, kept verbatim OK");
}

/* ---- S12 (N1STONE R1): a pinned stack with Count >= 1 is never spent, so
 * using it would make items from nothing (inventory_consume never takes from
 * a pin). Every use of a pinned held stack/ammo is refused, like Q (D2).
 * Pins are set at runtime here (fixture only: no level.dat record to keep;
 * the slots are cleared again before the world is discarded). */
static size_t s12_entities(struct server_local* server, enum entity_type type) {
	size_t n = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == type)
			n++;
		dict_entity_next(it);
	}
	return n;
}

static size_t s12_blocks(struct server_local* server, uint8_t type) {
	size_t n = 0;
	for(int x = 0; x < 16; x++)
		for(int z = 0; z < 16; z++) {
			struct block_data b = {0};
			if(server_world_get_block(&server->worlds[0], x, 70, z, &b)
			   && b.type == type)
				n++;
		}
	return n;
}

static void s12_hold(struct server_local* server, struct item_data it) {
	server->player.inventory.hotbar_slot = 0;
	server->player.inventory.items[INVENTORY_SLOT_HOTBAR] = it;
}

static void test_pinned_stacks_are_never_spent(const char* root) {
	remove_world_dirs(root);
	make_world_dirs(root);
	create_level_with_hotbar(root, 4);
	struct server_local server;
	init_server(&server, root);
	set_fixture_pad(&server, 0, 15, 0, 15, 70);
	server.player.rx = 0.0f;
	server.player.ry = 0.0f;
	struct inventory* inv = &server.player.inventory;
	const uint8_t pin = UINT8_MAX;
	bool ok = true;

	/* 1. Block place: a pinned cobblestone x3, three placements. */
	s12_hold(&server, (struct item_data) {.id = 4, .count = 3, .nbt_record = pin});
	const int spots[3][2] = {{3, 3}, {5, 3}, {3, 12}};
	for(int k = 0; k < 3; k++) {
		struct server_rpc place = {.type = SRPC_BLOCK_PLACE,
			.payload.block_place = {.x = spots[k][0], .y = 69,
									.z = spots[k][1], .side = SIDE_TOP}};
		server_local_test_process_rpc(&server, &place);
	}
	size_t placed = s12_blocks(&server, 4);
	struct item_data h = inv->items[INVENTORY_SLOT_HOTBAR];
	printf("N1STONE R1 place: cobble_blocks=%zu held=%u/%u/%u\n", placed, h.id,
		   h.count, h.nbt_record);
	ok = ok && placed == 0 && h.id == 4 && h.count == 3 && h.nbt_record == pin;

	/* Control: the same stack unpinned places and is spent (Beta). */
	s12_hold(&server, (struct item_data) {.id = 4, .count = 3});
	struct server_rpc place = {.type = SRPC_BLOCK_PLACE,
		.payload.block_place = {.x = 12, .y = 69, .z = 12, .side = SIDE_TOP}};
	server_local_test_process_rpc(&server, &place);
	h = inv->items[INVENTORY_SLOT_HOTBAR];
	size_t control = s12_blocks(&server, 4) - placed;
	printf("N1STONE R1 place control: cobble_blocks=%zu held=%u/%u\n", control,
		   h.id, h.count);
	assert(control == 1 && h.count == 2);

	/* 2./3. Snowball and egg: three throws each from a pinned x2 stack. */
	struct server_rpc use = {.type = SRPC_USE_ITEM,
		.payload.use_item.charge = 1.0f};
	const uint16_t thrown[2] = {ITEM_SNOW_BALL, ITEM_EGG};
	const enum entity_type kinds[2] = {ENTITY_SNOWBALL, ENTITY_EGG};
	for(int t = 0; t < 2; t++) {
		s12_hold(&server, (struct item_data) {.id = thrown[t], .count = 2,
			.nbt_record = pin});
		for(int k = 0; k < 3; k++)
			server_local_test_process_rpc(&server, &use);
		size_t n = s12_entities(&server, kinds[t]);
		h = inv->items[INVENTORY_SLOT_HOTBAR];
		printf("N1STONE R1 throw %u: entities=%zu held=%u/%u/%u\n", thrown[t],
			   n, h.id, h.count, h.nbt_record);
		ok = ok && n == 0 && h.count == 2 && h.nbt_record == pin;
	}

	/* 4. Bow: pinned arrows x2 in main slot 0, one plain arrow in main 5.
	 * Three shots: only the plain arrow may fire; the pinned stack stays. */
	s12_hold(&server, (struct item_data) {.id = ITEM_BOW, .count = 1});
	inv->items[INVENTORY_SLOT_MAIN]
		= (struct item_data) {.id = ITEM_ARROW, .count = 2, .nbt_record = pin};
	inv->items[INVENTORY_SLOT_MAIN + 5]
		= (struct item_data) {.id = ITEM_ARROW, .count = 1};
	unsigned arrows_before = server.pending_arrow_count;
	for(int k = 0; k < 3; k++)
		server_local_test_process_rpc(&server, &use);
	unsigned shots = server.pending_arrow_count - arrows_before;
	struct item_data pa = inv->items[INVENTORY_SLOT_MAIN];
	struct item_data plain = inv->items[INVENTORY_SLOT_MAIN + 5];
	printf("N1STONE R1 bow: shots=%u pinned_arrows=%u/%u plain_arrows=%u\n",
		   shots, pa.count, pa.nbt_record, plain.count);
	ok = ok && shots == 1 && pa.count == 2 && pa.nbt_record == pin
		&& plain.id == 0;
	inv->items[INVENTORY_SLOT_MAIN] = (struct item_data) {0};

	/* 5. Food: pinned bread x2 eaten three times at half health. */
	server.player.health = 10;
	s12_hold(&server, (struct item_data) {.id = ITEM_BREAD, .count = 2,
		.nbt_record = pin});
	for(int k = 0; k < 3; k++)
		server_local_test_process_rpc(&server, &use);
	h = inv->items[INVENTORY_SLOT_HOTBAR];
	printf("N1STONE R1 eat: health=%d held=%u/%u/%u\n",
		   (int)server.player.health, h.id, h.count, h.nbt_record);
	ok = ok && server.player.health == 10 && h.count == 2
		&& h.nbt_record == pin;

	inv->items[INVENTORY_SLOT_HOTBAR] = (struct item_data) {0};
	discard_server(&server);
	remove_world_dirs(root);
	printf("S12 N1STONE R1: %s\n", ok ? "pinned stacks are never spent OK"
										 : "FAILED");
	fflush(stdout);
	assert(ok);
}

/* ---- S13 (N1STONE r2, Sol R27): a pinned stack never changes in place.
 * (1) a click with a plain cursor on a pinned furnace output (a Count-0
 * placeholder) must not take/clear it; (2) reeling a pinned fishing rod
 * from land, (3) damage to pinned worn armor and (4) a pinned sword hit go
 * through item_stack_damage and must not wear it. Fixture pins are set at
 * runtime and cleared before the world is discarded. */
static void test_pinned_stacks_never_change(const char* root) {
	remove_world_dirs(root);
	make_world_dirs(root);
	create_level_with_hotbar(root, 4);
	struct server_local server;
	init_server(&server, root);
	set_fixture_pad(&server, 0, 15, 0, 15, 70);
	struct inventory* inv = &server.player.inventory;
	const struct item_data placeholder
		= {.id = 1, .count = 0, .nbt_record = UINT8_MAX};
	bool ok = true;

	/* (1) A plain cursor clicked on a pinned furnace output: case 0 the
	 * Count-0 placeholder + Stone x1 (r2), case 1 pinned iron x1 + iron x1
	 * (R27b). The CLIENT prediction runs too (the real window_container
	 * path the client uses, windowc_new_action -> inventory_click_predict)
	 * and must end where the server ends, or a ghost count survives the ack
	 * (the server accepts the matching pre-click stack, no correction). */
	set_fixture_block(&server, 10, 70, 10, BLOCK_FURNACE, 2);
	assert(furnace_te_register(&server, 10, 70, 10) >= 0);
	for(int c = 0; c < 2; c++) {
		const struct item_data pinned_out = c == 0 ? placeholder
			: (struct item_data) {.id = ITEM_IRON, .count = 1,
								  .nbt_record = UINT8_MAX};
		const struct item_data cursor0 = c == 0
			? (struct item_data) {.id = 1, .count = 1}
			: (struct item_data) {.id = ITEM_IRON, .count = 1};
		struct furnace_te* f = furnace_te_lookup(&server, 10, 70, 10);
		assert(f);
		memset(f->items, 0, sizeof(f->items));
		f->items[FURNACE_SLOT_OUTPUT] = pinned_out;
		assert(server_local_open_inventory(&server, &inventory_logic_furnace,
			FURNACE_SIZE, 10, 70, 10, WINDOWC_FURNACE, WINDOW_TYPE_FURNACE));
		struct inventory* win = server.player.active_inventory;
		assert(win && win != inv);
		win->picked_item = cursor0;
		/* Client mirror of the same window, then its predicted click. */
		struct window_container wc;
		assert(windowc_create(&wc, WINDOW_TYPE_FURNACE, FURNACE_SIZE));
		for(size_t k = 0; k < FURNACE_SIZE; k++)
			windowc_slot_change(&wc, k, win->items[k]);
		windowc_slot_change(&wc, SPECIAL_SLOT_PICKED_ITEM, cursor0);
		uint16_t action_id = 0;
		assert(windowc_new_action(&wc, &action_id, false, FURNACE_SLOT_OUTPUT));
		struct inventory* predicted = windowc_get_latest(&wc);
		struct item_data p_out = predicted->items[FURNACE_SLOT_OUTPUT];
		struct item_data p_cur = predicted->picked_item;
		windowc_destroy(&wc);
		struct server_rpc click = {.type = SRPC_WINDOW_CLICK,
			.payload.window_click = {.window = WINDOWC_FURNACE,
				.slot = FURNACE_SLOT_OUTPUT, .action_id = action_id,
				.expected = win->items[FURNACE_SLOT_OUTPUT]}};
		server_local_test_process_rpc(&server, &click);
		f = furnace_te_lookup(&server, 10, 70, 10);
		struct item_data out = f ? f->items[FURNACE_SLOT_OUTPUT] : (struct item_data) {0};
		struct item_data w_out = win->items[FURNACE_SLOT_OUTPUT];
		struct item_data cur = server.player.active_inventory->picked_item;
		printf("N1STONE r2/r3 furnace case %d: te_output=%u/%u/%u"
			   " window_output=%u/%u/%u cursor=%u/%u predicted_output=%u/%u/%u"
			   " predicted_cursor=%u/%u\n", c, out.id, out.count,
			   out.nbt_record, w_out.id, w_out.count, w_out.nbt_record, cur.id,
			   cur.count, p_out.id, p_out.count, p_out.nbt_record, p_cur.id,
			   p_cur.count);
		ok = ok && out.id == pinned_out.id && out.count == pinned_out.count
			&& item_data_pinned(&out) && item_data_pinned(&w_out)
			&& cur.id == cursor0.id && cur.count == cursor0.count;
		/* The client predicts exactly what the server did. */
		ok = ok && p_out.id == w_out.id && p_out.count == w_out.count
			&& p_out.nbt_record == w_out.nbt_record && p_cur.id == cur.id
			&& p_cur.count == cur.count;
		win->picked_item = (struct item_data) {0};
		if(f)
			memset(f->items, 0, sizeof(f->items));
		memset(win->items, 0, win->capacity * sizeof(*win->items));
		inventory_destroy_owned(win, &server.player);
		server.player.active_inventory = inv;
	}

	/* (2) Pinned fishing rod: cast, the bobber is in the ground, reel. */
	server.player.rx = 0.0f;
	server.player.ry = 0.0f;
	s12_hold(&server, (struct item_data) {.id = ITEM_FISHING_ROD, .count = 1,
		.nbt_record = UINT8_MAX});
	struct server_rpc use = {.type = SRPC_USE_ITEM,
		.payload.use_item.charge = 1.0f};
	server_local_test_process_rpc(&server, &use);
	struct entity** fp = server.player.fish_entity_id
		? dict_entity_get(server.entities, server.player.fish_entity_id) : NULL;
	bool cast = fp && *fp;
	if(cast)
		(*fp)->data.fish.in_ground = true;
	server_local_test_process_rpc(&server, &use);
	struct item_data rod = inv->items[INVENTORY_SLOT_HOTBAR];
	printf("N1STONE r2 rod: cast=%d rod=%u/%u/dmg%u/%u\n", (int)cast, rod.id,
		   rod.count, rod.durability, rod.nbt_record);
	ok = ok && cast && rod.id == ITEM_FISHING_ROD && rod.count == 1
		&& rod.durability == 0 && item_data_pinned(&rod);
	inv->items[INVENTORY_SLOT_HOTBAR] = (struct item_data) {0};

	/* (3) Pinned iron chestplate worn, the player takes a hit. */
	struct item_data* chest = &inv->items[INVENTORY_SLOT_ARMOR + 1];
	*chest = (struct item_data) {.id = ITEM_IRON_CHESTPLATE, .count = 1,
		.nbt_record = UINT8_MAX};
	server.player.hurt_resist_time = 0;
	bool accepted = false;
	(void)server_local_damage_player_result(&server, 32, 0.0f, 0.0f, &accepted); /* 2 hearts: wears 4 */
	printf("N1STONE r2 armor: accepted=%d health=%d chest=%u/%u/dmg%u/%u\n",
		   (int)accepted, (int)server.player.health, chest->id, chest->count,
		   chest->durability, chest->nbt_record);
	ok = ok && accepted && chest->id == ITEM_IRON_CHESTPLATE
		&& chest->count == 1 && chest->durability == 0
		&& item_data_pinned(chest);
	*chest = (struct item_data) {0};

	/* (4) The shared wear helper: a pinned sword is never worn; the same
	 * sword unpinned is (control). */
	struct item_data sword = {.id = ITEM_IRON_SWORD, .count = 1,
		.nbt_record = UINT8_MAX};
	(void)item_stack_damage(&sword, 1);
	struct item_data plain_sword = {.id = ITEM_IRON_SWORD, .count = 1};
	(void)item_stack_damage(&plain_sword, 1);
	printf("N1STONE r2 wear: pinned_dmg=%u plain_dmg=%u\n", sword.durability,
		   plain_sword.durability);
	ok = ok && sword.durability == 0 && plain_sword.durability == 1;

	discard_server(&server);
	remove_world_dirs(root);
	printf("S13 N1STONE r2: %s\n", ok ? "pinned stacks never change OK"
										 : "FAILED");
	fflush(stdout);
	assert(ok);
}

/* ---- S14 (C36 QDROPPIN, maintainer 11-11 sign-off item 2 "A"): Q on a
 * pinned held stack drops ONE item like Beta. EntityPlayer.dropCurrentItem
 * (EntityPlayer.java:271-274) = dropPlayerItemWithRandomChoice(inventory.
 * decrStackSize(currentItem, 1), false); InventoryPlayer.decrStackSize
 * (InventoryPlayer.java:192-217) hands over the whole stack when stackSize
 * <= 1 and otherwise ItemStack.splitStack (ItemStack.java:59-63): the
 * remainder keeps itemID/stackSize-1/itemDamage, the piece is a new
 * ItemStack(itemID, 1, itemDamage). A Beta ItemStack holds nothing else
 * (readFromNBT/writeToNBT ItemStack.java:95-108 read and write only
 * id/Count/Damage), so the remainder is written as id/Count/Damage, as is the
 * EntityItem (EntityItem.java:119-124). Fixture: hotbar 0 cobblestone x7
 * (unpinned control), hotbar 1 a stick x3 record with an extra 300-byte tag
 * (too long to intern: a real pinned stack, Count 3), hotbar 5 a Count
 * TAG_INT record (the unreadable Count-0 placeholder, which holds nothing:
 * Q drops nothing). */
static bool s14_failed;
#define S14_CHECK(c) do { if(!(c)) { \
	printf("C36 CHECK FAILED line %d: %s\n", __LINE__, #c); \
	fflush(stdout); s14_failed = true; } } while(0)

static void s14_append_record(nbt_node* inv, nbt_node* fields, int n) {
	struct nbt_list wraps[8];
	struct nbt_list sentinel = {.data = NULL};
	INIT_LIST_HEAD(&sentinel.entry);
	assert(n <= 8);
	for(int k = 0; k < n; k++) {
		wraps[k].data = &fields[k];
		list_add_tail(&wraps[k].entry, &sentinel.entry);
	}
	nbt_node* c = nbt_clone(&(nbt_node) {
		.type = TAG_COMPOUND, .payload.tag_compound = &sentinel});
	struct nbt_list* e = malloc(sizeof(*e));
	assert(c && e);
	e->data = c;
	list_add_tail(&e->entry, &inv->payload.tag_list->entry);
}

static void s14_write_fixture(const char* root) {
	create_level_with_hotbar(root, 4 /* cobblestone x7 in hotbar 0 */);
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create(&level, name));
	nbt_node* inv = s11_inventory(&level);
	assert(inv && inv->type == TAG_LIST);
	static unsigned char extra[300];
	for(size_t k = 0; k < sizeof(extra); k++)
		extra[k] = (unsigned char)(k * 7u + 1u);
	nbt_node pinned[5] = {
		{.type = TAG_BYTE, .name = "Slot", .payload.tag_byte = 1},
		{.type = TAG_SHORT, .name = "id", .payload.tag_short = ITEM_STICK},
		{.type = TAG_BYTE, .name = "Count", .payload.tag_byte = 3},
		{.type = TAG_SHORT, .name = "Damage", .payload.tag_short = 0},
		{.type = TAG_BYTE_ARRAY, .name = "CaveWiiC36Extra",
		 .payload.tag_byte_array = {extra, (int32_t)sizeof(extra)}},
	};
	s14_append_record(inv, pinned, 5);
	nbt_node placeholder[3] = {
		{.type = TAG_BYTE, .name = "Slot", .payload.tag_byte = 5},
		{.type = TAG_SHORT, .name = "id", .payload.tag_short = 4},
		{.type = TAG_INT, .name = "Count", .payload.tag_int = 3},
	};
	s14_append_record(inv, placeholder, 3);
	level.modified = true;
	assert(level_archive_save(&level));
	level_archive_destroy(&level);
	string_clear(name);
}

/* Item entities of `id`; `bad` counts any that is not Beta's id/Count 1/
 * Damage 0 scalar form (pinned, or another count/damage). */
static size_t s14_entities(struct server_local* server, uint16_t id,
						   size_t* bad) {
	size_t n = 0;
	*bad = 0;
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && e->data.item.item.id == id) {
			const struct item_data* d = &e->data.item.item;
			n++;
			if(d->count != 1 || d->durability != 0 || d->nbt_record != 0)
				(*bad)++;
		}
		dict_entity_next(it);
	}
	return n;
}

static void s14_q(struct server_local* server, size_t hotbar) {
	server->player.inventory.hotbar_slot = hotbar;
	struct server_rpc drop = {.type = SRPC_DROP_ITEM,
		.payload.drop_item = {.all = false}};
	server_local_test_process_rpc(server, &drop);
}

static void test_q_drops_one_from_pinned_stack(const char* root) {
	remove_world_dirs(root);
	make_world_dirs(root);
	s14_write_fixture(root);
	size_t saved_total = 0;
	for(int cycle = 0; cycle < 3; cycle++) {
		struct server_local server;
		init_server(&server, root);
		set_fixture_pad(&server, 0, 15, 0, 15, 70);
		struct item_data* items = server.player.inventory.items;
		const size_t h0 = INVENTORY_SLOT_HOTBAR, h1 = h0 + 1, h5 = h0 + 5;
		const struct item_data l0 = items[h0], l1 = items[h1], l5 = items[h5];
		size_t bad = 0;
		const size_t loaded_total = count_items_total(&server);
		const size_t loaded_sticks = s14_entities(&server, ITEM_STICK, &bad);
		const size_t loaded_bad = bad;
		size_t sticks_after_q = 0, sticks_bad = 0, total_after_q = 0;
		struct item_data q1 = {0}, q5 = {0}, q0 = {0};
		if(cycle == 0) {
			/* The fixture loads as Beta reads it: control x7, pinned x3,
			 * placeholder Count 0. */
			S14_CHECK(l0.id == 4 && l0.count == 7 && l0.nbt_record == 0);
			S14_CHECK(l1.id == ITEM_STICK && l1.count == 3
				   && item_data_pinned(&l1));
			S14_CHECK(item_data_placeholder(&l5));
			s14_q(&server, 1);
			q1 = items[h1];
			sticks_after_q = s14_entities(&server, ITEM_STICK, &sticks_bad);
			/* Placeholder: a 0-size stack drops nothing. */
			size_t before_placeholder_q = count_items_total(&server);
			s14_q(&server, 5);
			q5 = items[h5];
			S14_CHECK(count_items_total(&server) == before_placeholder_q);
			S14_CHECK(q5.id == l5.id && q5.count == 0
				   && item_data_placeholder(&q5));
			/* Unpinned control: Beta decrStackSize(slot, 1). */
			s14_q(&server, 0);
			q0 = items[h0];
			S14_CHECK(q0.id == 4 && q0.count == 6 && q0.nbt_record == 0);
			S14_CHECK(has_item_entity(&server, 4, 1));
			/* One stick x1 in Beta's form; the slot keeps stick x2, now a
			 * plain Beta stack (id/Count/Damage, nothing pinned). */
			S14_CHECK(sticks_after_q == 1 && sticks_bad == 0);
			S14_CHECK(q1.id == ITEM_STICK && q1.count == 2
				   && q1.durability == 0 && q1.nbt_record == 0);
		} else if(cycle == 1) {
			/* Save and quit + reload: inventory and entities match. */
			S14_CHECK(l0.id == 4 && l0.count == 6 && l0.nbt_record == 0);
			S14_CHECK(l1.id == ITEM_STICK && l1.count == 2
				   && l1.durability == 0 && l1.nbt_record == 0);
			S14_CHECK(item_data_placeholder(&l5));
			S14_CHECK(loaded_total == saved_total);
			S14_CHECK(loaded_sticks == 1 && loaded_bad == 0);
			/* Q until empty: one per press. */
			s14_q(&server, 1);
			S14_CHECK(items[h1].id == ITEM_STICK && items[h1].count == 1);
			s14_q(&server, 1);
			q1 = items[h1];
			S14_CHECK(q1.id == 0 && q1.count == 0 && q1.nbt_record == 0);
			s14_q(&server, 1); /* empty hand: no-op */
			sticks_after_q = s14_entities(&server, ITEM_STICK, &sticks_bad);
			S14_CHECK(sticks_after_q == 3 && sticks_bad == 0);
		} else {
			S14_CHECK(l0.id == 4 && l0.count == 6);
			S14_CHECK(l1.id == 0 && l1.count == 0);
			S14_CHECK(item_data_placeholder(&l5));
			S14_CHECK(loaded_total == saved_total);
			S14_CHECK(loaded_sticks == 3 && loaded_bad == 0);
		}
		total_after_q = count_items_total(&server);
		bool saved_ok = server_local_test_checkpoint_live_world(&server, "c36");
		saved_total = total_after_q;
		printf("C36 cycle %d: loaded hb0=%u/%u/%u hb1=%u/%u/%u hb5=%u/%u/%u"
			   " loaded_items=%zu loaded_sticks=%zu loaded_bad=%zu |"
			   " after Q hb1=%u/%u/%u hb5=%u/%u/%u hb0=%u/%u/%u sticks=%zu"
			   " sticks_bad=%zu items=%zu checkpoint=%d\n", cycle,
			   l0.id, l0.count, l0.nbt_record, l1.id, l1.count, l1.nbt_record,
			   l5.id, l5.count, l5.nbt_record, loaded_total, loaded_sticks,
			   loaded_bad, q1.id, q1.count, q1.nbt_record, q5.id, q5.count,
			   q5.nbt_record, q0.id, q0.count, q0.nbt_record, sticks_after_q,
			   sticks_bad, total_after_q, (int)saved_ok);
		fflush(stdout);
		S14_CHECK(saved_ok);
		discard_server(&server);
		/* The unreadable placeholder record stays on disk verbatim. */
		size_t unreadable = 0;
		s11_saved_records(root, &unreadable);
		S14_CHECK(unreadable == 1);
	}
	remove_world_dirs(root);
	printf("S14 C36 QDROPPIN: %s\n", s14_failed ? "FAILED"
		   : "Q drops one from a pinned stack like Beta, save+reload match OK");
	fflush(stdout);
	assert(!s14_failed);
}

int main(void) {
	test_fixture_dir("test_death_screen_env_world", s_fixture_WORLD_ROOT, sizeof s_fixture_WORLD_ROOT);
	assert(clin_init());
	assert(svin_init());
	blocks_init();
	items_init();
	test_death_exit_client_settlement();
	test_death_layout();
	test_death_layout_loading();
	struct thread drain;
	thread_create(&drain, drain_client, NULL, 64);

	remove_world_dirs(WORLD_ROOT);
	make_world_dirs(WORLD_ROOT);
	create_level_with_hotbar(WORLD_ROOT, 4 /* cobblestone */);

	struct server_local server;
	init_server(&server, WORLD_ROOT);

	/* ---- S1: alive->dead commits ONLY the dead state ------------------- */
	/* Die AWAY from world spawn so the death point, the corpse drift and the
	 * respawn placement are three pairwise-distinct positions. */
	server.player.x = 5.5;
	server.player.z = 6.5;
	server.paused = true; /* a queued HOME toggle preceded the hit */
	assert(server_local_set_player_health(&server, 0));
	assert(server.player.health <= 0);
	assert(server.player.has_death_pos);
	assert(server.player.death_x == 5.5 && server.player.death_y == 70.0
		   && server.player.death_z == 6.5);
	assert(!server.paused); /* doesGuiPauseGame()==false: the dwell ticks */
	assert(server.world_switch_phase == SERVER_WORLD_SWITCH_IDLE);
	assert(count_items_total(&server) == 0); /* no drops at death */
	{
		struct item_data held;
		assert(inventory_get_slot(&server.player.inventory,
								  INVENTORY_SLOT_HOTBAR, &held)
			   && held.id == 4 && held.count == 7); /* inventory retained */
	}
	printf("S1 dead-state commit OK\n");

	/* ---- S2: dead is terminal ------------------------------------------ */
	assert(!server_local_set_player_health(&server, 0));  /* void re-kill */
	assert(!server_local_set_player_health(&server, 10)); /* heal rejected */
	assert(server.player.health <= 0);
	{
		bool accepted = true;
		short before_resist = server.player.hurt_resist_time;
		assert(server_local_damage_player_result(&server, 8, 0.0f, 0.0f,
												 &accepted));
		assert(!accepted); /* corpse hit shaped like an i-frame absorb */
		assert(server.player.hurt_resist_time == before_resist);
		assert(server.player.health <= 0);
	}
	printf("S2 dead-terminal OK\n");

	/* ---- S3: corpse drift; drops belong to the death position ---------- */
	server.player.x = 12.5; /* the dead body slid (client corpse physics) */
	server.player.z = 13.5;
	assert(server_local_respawn_request(&server));
	assert(server.player.health == MAX_PLAYER_HEALTH);
	/* fresh body at world spawn (+0.5 centering, eye height) */
	assert(server.player.x == 8.5 && server.player.z == 8.5
		   && server.player.y == 70 + PLAYER_EYE_HEIGHT);
	assert(!server.player.has_death_pos); /* latch consumed */
	assert(server.reject_player_pos_this_update);
	assert(server.player.finished_loading == false); /* loading epoch */
	assert(server.world_switch_phase == SERVER_WORLD_SWITCH_DEATH);
	/* the hotbar stack materialized at the DEATH point -- not the corpse's
	 * drifted position, not the spawn */
	/* G6: Beta spawns the death drop at posY - 0.3F + getEyeHeight() 0.12F
	 * [EntityPlayer.java:296]; posY is the eye basis (70.0 here). */
	const double drop_y = 70.0 - (double)0.3F + (double)0.12F;
	assert(count_items_near(&server, 5.5, drop_y, 6.5, 0.01) == 1);
	assert(count_items_near(&server, 12.5, drop_y, 13.5, 0.01) == 0);
	assert(count_items_near(&server, 8.5, drop_y, 8.5, 0.01) == 0);
	{
		struct item_data held;
		bool has = inventory_get_slot(&server.player.inventory,
									  INVENTORY_SLOT_HOTBAR, &held);
		assert(!has || held.id == 0); /* slot cleared by the transaction */
	}
	printf("S3 drops-at-death-position OK\n");

	/* ---- S4: respawn while alive is a no-op ---------------------------- */
	server.player.finished_loading = true;
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	assert(!server_local_respawn_request(&server));
	assert(server.player.health == MAX_PLAYER_HEALTH);
	printf("S4 stale-respawn OK\n");

	/* ---- S5: respawn gated while a switch is in flight ----------------- */
	/* Harness-only: the phase is forced by hand here to isolate the gate;
	 * production only ever enters a phase through world_switch_begin. */
	assert(server_local_set_player_health(&server, 0));
	server.world_switch_phase = SERVER_WORLD_SWITCH_PORTAL;
	assert(!server_local_respawn_request(&server));
	assert(server.player.health <= 0);
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	assert(server_local_respawn_request(&server));
	assert(server.player.health == MAX_PLAYER_HEALTH);
	server.player.finished_loading = true;
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	printf("S5 switch-gate OK\n");

	/* ---- S6: bed resolves at RESPAWN time (the marquee) ----------------- */
	/* A valid bed head at (12,70,12) on a stone pad. */
	set_fixture_pad(&server, 11, 13, 11, 13, 70);
	set_fixture_block(&server, 12, 70, 12, BLOCK_BED, 0);
	server.player.has_bed_spawn = true;
	server.player.bed_spawn_x = 12;
	server.player.bed_spawn_y = 70;
	server.player.bed_spawn_z = 12;
	assert(server_local_set_player_health(&server, 0));
	/* The house burns down while the death screen is up: */
	set_fixture_block(&server, 12, 70, 12, 0, 0);
	assert(server_local_respawn_request(&server));
	assert(server.player.health == MAX_PLAYER_HEALTH);
	/* Beta Minecraft.respawn resolves NOW: invalid -> world spawn, bed
	 * spawn permanently cleared (Minecraft.java:1436-1463). The old
	 * death-time resolution would have landed at the stale bed pad. */
	assert(server.player.x == 8.5 && server.player.z == 8.5);
	assert(!server.player.has_bed_spawn);
	server.player.finished_loading = true;
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	printf("S6 bed-at-respawn (stale bed diverts) OK\n");

	/* ---- S7: the valid-bed half ---------------------------------------- */
	set_fixture_block(&server, 12, 70, 12, BLOCK_BED, 0);
	server.player.has_bed_spawn = true;
	server.player.bed_spawn_x = 12;
	server.player.bed_spawn_y = 70;
	server.player.bed_spawn_z = 12;
	assert(server_local_set_player_health(&server, 0));
	assert(server_local_respawn_request(&server));
	/* BlockBed.getNearestEmptyChunkCoordinates head-centered 3x3, x outer,
	 * z inner: first candidate (11,70,11) is solid-below + air + air. */
	assert(server.player.x == 11.5 && server.player.z == 11.5);
	assert(server.player.has_bed_spawn); /* valid bed spawn is retained */
	server.player.finished_loading = true;
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	server.player.has_bed_spawn = false;
	printf("S7 bed-valid-cell OK\n");

	/* ---- S8: quit-while-dead persists; a dead load can respawn ---------- */
	inventory_set_slot(&server.player.inventory, INVENTORY_SLOT_HOTBAR,
					   (struct item_data) {.id = 4, .count = 3});
	server.player.x = 9.5; /* die away from spawn so origins differ */
	server.player.y = 70.0;
	server.player.z = 10.5;
	assert(server_local_set_player_health(&server, 0));
	server_local_unload_world_impl(&server, true); /* Title menu / quit */
	{
		/* level.dat carries the dead state (Beta: health<=0 round-trips;
		 * runTick reopens GuiGameOver on the next load). */
		string_t name;
		string_init_set_str(name, WORLD_ROOT);
		struct level_archive level;
		assert(level_archive_create(&level, name));
		int16_t disk_health = 99;
		assert(level_archive_read(&level, LEVEL_PLAYER_HEALTH, &disk_health,
								  0));
		assert(disk_health <= 0);
		level_archive_destroy(&level);
		string_clear(name);
	}
	discard_server(&server);

	struct server_local reloaded;
	init_server_ex(&reloaded, WORLD_ROOT, true);
	assert(reloaded.player.health <= 0); /* loads dead */
	assert(!reloaded.player.has_death_pos);
	/* The production load restores the saved corpse position; the hand-init
	 * stands in for it here. The latch is empty, so the respawn falls back
	 * to this live position as the drop origin (the documented
	 * quit-while-dead approximation). */
	reloaded.player.x = 9.5;
	reloaded.player.y = 70.0;
	reloaded.player.z = 10.5;
	assert(server_local_respawn_request(&reloaded));
	assert(reloaded.player.health == MAX_PLAYER_HEALTH);
	assert(reloaded.player.x == 8.5 && reloaded.player.z == 8.5);
	assert(count_items_near(&reloaded, 9.5, 70.0 - (double)0.3F + (double)0.12F,
							10.5, 0.01) == 1); /* G6: Beta drop spawn y */
	printf("S8 quit-while-dead round-trip OK\n");

	discard_server(&reloaded);

	/* S9: dispatch a real solo precommit failure; preserve the corpse and
	 * crafting owner so its death UI can retry Respawn or Save and quit. */
	remove_world_dirs(WORLD_ROOT);make_world_dirs(WORLD_ROOT);
	create_level_with_hotbar(WORLD_ROOT,4);
	struct server_local refused;
	init_server(&refused,WORLD_ROOT);
	assert(server_local_set_player_health(&refused,0));
	inventory_set_slot(&refused.player.inventory,INVENTORY_SLOT_CRAFTING,
		(struct item_data){.id=4,.count=2});
	struct server_rpc respawn={.type=SRPC_RESPAWN,
		.payload.respawn={.owner=0,.generation=0,.respawn_epoch=0}};
	clin_test_set_rpc_observer(respawn_reply_observer,NULL);
	server_local_test_fail_next_entity_alloc();
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==1);
	assert(refused.player.health==0&&refused.player.has_pos
		&&refused.player.finished_loading
		&&refused.world_switch_phase==SERVER_WORLD_SWITCH_IDLE);
	struct item_data retained;
	assert(inventory_get_slot(&refused.player.inventory,INVENTORY_SLOT_CRAFTING,&retained)
		&&retained.id==4&&retained.count==2);
	assert(!count_items_total(&refused));
	/* A portal barrier refuses the initial request without silently owning
	 * it. Both menus can retry when the authoritative handoff ends. */
	refused.world_switch_phase=SERVER_WORLD_SWITCH_PORTAL;
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==2&&refused.player.health==0);
	struct server_rpc unload={.type=SRPC_UNLOAD_WORLD};
	server_local_test_process_rpc(&refused,&unload);
	assert(return_replies==1&&refused.player.has_pos
		&&refused.world_switch_phase==SERVER_WORLD_SWITCH_PORTAL);
	assert(inventory_get_slot(&refused.player.inventory,INVENTORY_SLOT_CRAFTING,&retained)
		&&retained.id==4&&retained.count==2&&!count_items_total(&refused));
	/* Invalid/stale request identities do not manufacture retry replies. */
	struct server_rpc invalid=respawn;invalid.payload.respawn.owner=1;
	server_local_test_process_rpc(&refused,&invalid);
	invalid=respawn;invalid.payload.respawn.generation=1;
	server_local_test_process_rpc(&refused,&invalid);
	invalid=respawn;invalid.payload.respawn.respawn_epoch=1;
	server_local_test_process_rpc(&refused,&invalid);
	assert(retry_replies==2);
	refused.world_switch_phase=SERVER_WORLD_SWITCH_IDLE;
	refused.player.finished_loading=false;
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==3&&refused.player.health==0);
	refused.player.finished_loading=true;
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==3&&refused.player.health==MAX_PLAYER_HEALTH
		&&refused.world_switch_phase==SERVER_WORLD_SWITCH_DEATH);
	/* The accepted death handoff owes completion, not a refusal: a stale
	 * duplicate must not retire the original request's UI owner. */
	refused.player.health=0;
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==3);
	refused.world_switch_phase=SERVER_WORLD_SWITCH_IDLE;
	refused.death_world_evict=true;
	server_local_test_process_rpc(&refused,&respawn);assert(retry_replies==3);
	refused.death_world_evict=false;refused.host_respawn_phase=HOST_RESPAWN_PHASE_LOADING;
	server_local_test_process_rpc(&refused,&respawn);assert(retry_replies==3);
	refused.host_respawn_phase=HOST_RESPAWN_PHASE_IDLE;
	refused.player.health=MAX_PLAYER_HEALTH;
	/* An already alive/stale press never reports a failure. */
	refused.player.finished_loading=true;
	refused.world_switch_phase=SERVER_WORLD_SWITCH_IDLE;
	server_local_test_process_rpc(&refused,&respawn);
	assert(retry_replies==3&&refused.player.health==MAX_PLAYER_HEALTH);
	clin_test_set_rpc_observer(NULL,NULL);
	discard_server(&refused);
	printf("S9 solo dispatch refusal acknowledgement, retained crafting, retry and stale press OK\n");
	remove_world_dirs(WORLD_ROOT);
	test_pinned_item_entities_stay_savable(WORLD_ROOT);
	test_unreadable_inventory_never_makes_stone(WORLD_ROOT, 'A');
	test_unreadable_inventory_never_makes_stone(WORLD_ROOT, 'B');
	assert(!s11_failed);
	test_pinned_stacks_are_never_spent(WORLD_ROOT);
	test_pinned_stacks_never_change(WORLD_ROOT);
	test_q_drops_one_from_pinned_stack(WORLD_ROOT);

	drain_run = 0;
	thread_join(&drain);
	printf("test_death_screen_env: ALL OK\n");
	return 0;
}
