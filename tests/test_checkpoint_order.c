/* CKPT-ORDER: the live-world checkpoint is all-or-nothing.
 *
 * Beta writes level.dat (the SP player and inventory) and then the chunks,
 * and swallows a chunk IOException (World.java:278-297,
 * ChunkProviderLoadOrGenerate.java:129-137), so a failed or cut save can
 * leave a picked-up item both in the saved inventory and on the saved
 * ground; writing the chunks first only turns that into a loss. With the
 * undo journal (source/network/ckpt_undo.h) every failure combination ends
 * with the item exactly once:
 *   K1 the pickup's chunk fails        K2 + a later level.dat save
 *   K3 the retry commits               K4 ANOTHER chunk fails (Sol R61)
 *   K4b its retry                      K5 level.dat fails
 *   K6 power cut after the chunks      K7 power cut before level.dat
 *   K8 power cut after level.dat       K9 journal torn in its header
 * Round 2 (Sol R77):
 *   K5 / K5r go through the real level.dat writer (write fails / the
 *       rotation's second rename fails)
 *   R1 the world is RENAMED between the cut and the next load: the level
 *       writer refuses any level.dat rewrite while a journal exists
 *   R2 Save and quit with a second live world (Nether): its chunk records
 *       roll back with the rest; R2b the good pass writes them
 *   R3 the pickup's chunk is a valid type-1 gzip record
 *   R4 the journal cannot be read (EIO): the load is refused, journal kept
 *   T  a torn journal TAIL entry      D  a power cut DURING the restore
 * Round 3 (Sol R81):
 *   X  the Overworld AND the Nether write a chunk at the same (x,z) and the
 *      pass fails: both go back (the journal keys by dimension); Xb the good
 *      pass writes both
 *   P  a TRUE power cut in the middle of the load-side restore: the card
 *      image is copied at every region-file mutation and after every journal
 *      entry (nothing closed, nothing synced, journal still there), plus one
 *      image per record with its payload torn at a mid-record byte; a load
 *      of each image finishes the restore
 *   guest_* (one per process, the real split-screen admission): a guest
 *      travels to the Nether and picks an item up there through the
 *      production entity pass, then
 *        guest_leave      the real Leave RPC commits; cut
 *        guest_leave_cut  a cut inside the Leave, after level.dat
 *        guest_unload     the real Save and quit RPC
 *        guest_unload_fail  ... whose level.dat write fails, then the retry
 *        guest_unload_cut   ... cut before level.dat, the load restores
 *        guest_portal / guest_death  those checkpoint kinds
 *        guest_travel     C80 (Sol R90 P1 a): the guest's OWN A2-T travel
 *                         back to the Overworld commits; cut right after
 *        guest_travel_cut   ... cut inside its commit, before level.dat
 *        guest_travel_fail  ... whose level.dat write fails, then the retry
 *        guest_travel_rev   the pickup in the host's Overworld (same
 *                         dimension as the host), then travel to the Nether
 *        guest_travel_dst_cut  C84 (C80 audit, server_transfer.c:2267): the
 *                         HOST picks the item up in the Overworld, the guest
 *                         travels Nether -> Overworld, cut right after the
 *                         destination checkpoint (before the travel commit)
 *        guest_travel_dst_step_cut   ... cut INSIDE that destination
 *                         checkpoint, before level.dat: the load restores
 *        guest_travel_dst_step_cut4  ... cut inside it after level.dat
 *        guest_travel_deferred_refused  C80 round 2 (Sol R97 P1 #1): with the
 *                         deferred save worker on (g9_save_io_int=1, no undo
 *                         journal) the guest's portal latch is refused before
 *                         any request: no transaction (nor in 20 more ticks),
 *                         the latch tick writes no region op and no level.dat,
 *                         the item exactly once (guest inventory); no base
 *                         card image (this fixture's checkpoint does not
 *                         commit in deferred mode)
 *        guest_travel_dst_deferred_refused  C84 round 2 (Sol R102 P1): with
 *                         the deferred save worker on (g9_save_io_int=1, no
 *                         undo journal) the host picks the item up and
 *                         travels: either actor's travel is refused before
 *                         any write (before the fix: a cut inside the
 *                         destination checkpoint = ground 0, inventories 0)
 *        guest_travel_autosave  C83 (Sol R97 P1 #2): the guest's travel stops
 *                         after its destination checkpoint, the autosave
 *                         interval falls due (deferred: level.dat unchanged),
 *                         the commit is cut before level.dat: item once; the
 *                         autosave runs once the rolled-back travel closes
 *        guest_travel_autosave_commit  ... the travel commits, the autosave
 *                         runs after it
 *        guest_travel_autosave_cap_stuck  ROLLBACK-RESTORE-STUCK: the same
 *                         expiry, and the rolled-back travel's source ring
 *                         never reloads (persistent SOURCE_LOAD): RESTORING
 *                         is bounded (Tier A), autosave and sweep finish, the
 *                         card holds the item exactly once
 *        guest_travel_autosave_cap  C83 r2 (Sol R117 P1 a): held to its cap,
 *                         the stuck travel is rolled back FIRST, then the
 *                         autosave; no commit (nor cut in one) follows; item
 *                         once in play
 *        guest_travel_autosave_sweep  C83 r2 (Sol R117 P1 b): a running sweep
 *                         is paused while the HOST picks a saved stack up under
 *                         the open travel; cuts now and in the commit: once
 *        guest_travel_autosave_move  C83-LAND (Sol R121/R124): ENTITY ONLY, a
 *                         running sweep, the travel open after its destination
 *                         checkpoint, the stack moves from A into clean B;
 *                         cuts under the open travel and inside the commit: once
 *        guest_travel_autosave_move_timeout  ... the travel rolls back with no
 *                         commit; cuts after the rollback and after the resumed
 *                         sweep (A due, B entry-marked): once
 *      and the card (read with no server) holds the item exactly once.
 * CKPT-DEATH (Sol R85), death_* (one per process, the same real admission;
 * the routed world, slot 0, is the Nether and the host stands in it): the
 * host's Nether death save -- the real health writer, the real Respawn RPC,
 * the real update -> server_local_death_world_reload -- is the same
 * all-or-nothing checkpoint for every held world:
 *        death_host        the guest picked an item up in the Overworld; a
 *                          cut right after the death save (Sol's sequence)
 *        death_host_cut    ... a cut inside the death save, before level.dat:
 *                          the load undoes the chunks, then replays the drops
 *        death_host_fail   ... its level.dat write fails, then the retry
 *        death_same_dim    both players in the Nether, the guest's pickup
 *                          there; level.dat fails, then the retry
 *        death_same_chunk  ... the pickup in the death chunk itself; a cut
 *                          between the Respawn press (the drops' durable
 *                          base save) and the death save
 *      With a guest attached the Respawn press checkpoints the whole live
 *      image before that base save, so a cut or failure inside the death save
 *      goes back to an image that already holds the pickup: those cases
 *      judge "whole, the item exactly once", not which image.
 *        death_host_cut4   ... a cut inside the death save AFTER level.dat
 *      Round 2 (Sol R90 P1 (b)): the Respawn press checkpoints solo too.
 *        death_solo        no guest: the host's own pickup in another chunk;
 *                          a cut right after PREPARED, then the death save
 *        death_prepare_cut ... a cut inside the Respawn press's checkpoint
 *        death_solo_damaged{,_cut,_cut4,_cut4_keep,_cut4_keep_oom}  CKPT-DEATH-DAMAGED (Sol R105 P1, R128 P1, R129 P1):
 *                          the host also holds an UNSAVABLE stack (nbt_record
 *                          255 level.dat refuses): the item once, the stack
 *                          dropped once, no soft-lock; cuts inside the press
 *                          before and after level.dat
 *        death_guest_dies  the mirror: the HOST holds an unsaved Nether
 *                          pickup, the guest dies and respawns in the
 *                          Overworld: that path writes nothing
 *        death_portal_refused  the legacy portal (whose destination commit
 *                          writes level.dat outside the journal) refuses
 *                          while a guest is attached
 * Each case also follows a chunk that had never been saved: the old image
 * has no record of it, the new image has one. A real pickup through the
 * production entity pass; "restart" reads only what is on disk. */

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
#else
#include <sys/stat.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

#include <m-lib/m-string.h>
#include <zlib.h>

#include "cNBT/buffer.h"
#include "network/region_archive.h"

#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "item/items.h"
#include "item/item_nbt.h"
#include "network/ckpt_undo.h"
#include "network/death_drop_recovery.h"
#include "network/client_interface.h"
#include "network/inventory_logic.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "network/portal_teleporter.h"
#include "platform/mem2.h"
#include "platform/thread.h"
#include "cNBT/nbt.h"
#include "network/server_transfer.h"
#include "game/test_profiles.h" /* PICKUP-WII-ROW: the hook's arm + constants */
#include "item/window_container.h"
#include "support/owner_swap_harness.h"
#include "support/powercut_snapshot.h"
#include "game/gui/portal_notice.h" /* TRAVEL-FIX: the notice cases */

static char s_fixture_WORLD_ROOT[128];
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

static void remove_world_dirs(const char* root) {
	test_fixture_rm_rf(root);
}

static void make_world(const char* root) {
	char path[256];
	remove_world_dirs(root);
	MKDIR(root);
	snprintf(path, sizeof(path), "%s/region", root);
	MKDIR(path);
	snprintf(path, sizeof(path), "%s/DIM-1", root);
	MKDIR(path);
	snprintf(path, sizeof(path), "%s/DIM-1/region", root);
	MKDIR(path);
	string_t name;
	string_init_set_str(name, root);
	struct level_archive level;
	assert(level_archive_create_new(
		&level, name, 424242, (vec3) {8.5F, 70.0F, 8.5F}));
	level_archive_destroy(&level);
	string_clear(name);
}

/* Same hand-init convention as test_death_screen_env.c's init_server_ex. */
static void init_server(struct server_local* server, const char* root) {
	memset(server, 0, sizeof(*server));
	rand_gen_seed(&server->rand_src);
	server->container_drop_rng.seed = 0x12345678u;
	string_init_set_str(server->level_name, root);
	/* The world-load step (server_local.c): open level.dat, then undo an
	 * interrupted save before anything reads a chunk. */
	assert(ckpt_undo_level_open(&server->level, server->level_name, NULL));
	if(!level_archive_read_death_tx_counter(&server->level,
											&server->death_tx_counter))
		server->death_tx_counter = CAVEWII_DEATH_TX_LEGACY_FLOOR;
	assert(inventory_create(&server->player.inventory, &inventory_logic_player,
							server, &server->player, INVENTORY_SIZE, 0, 0, 0));
	server->player.active_inventory = &server->player.inventory;
	server->player.x = 8.5;
	server->player.y = 70.0;
	server->player.z = 8.5;
	server->player.spawn_x = 8;
	server->player.spawn_y = 70;
	server->player.spawn_z = 8;
	server->player.health = MAX_PLAYER_HEALTH;
	server->player.dimension = WORLD_DIM_OVERWORLD;
	server->player.has_pos = true;
	server->player.finished_loading = true;
	server->player.fire = -PLAYER_FIRE_RESISTANCE;
	server->player.oxygen = MAX_OXYGEN;
	server->world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	if(!server_local_te_tables_init(server))
		abort();
	piston_moving_store_init(&server->piston_moving);
	dict_entity_init(server->entities);
	server->world_populate_scratch = server_world_populate_scratch_create();
	assert(server->world_populate_scratch);
	assert(server_world_create_with_populate_scratch(
		&server->worlds[0], server->level_name, WORLD_DIM_OVERWORLD, 424242, true,
		server->world_populate_scratch));
	server->worlds[0].local = server;
	server->worlds[0].session = server;
	struct server_chunk* chunk = NULL;
	assert(server_world_load_chunk(&server->worlds[0], 0, 0, &chunk) && chunk);
	chunk = NULL;
	assert(server_world_load_chunk(&server->worlds[0], 1, 0, &chunk) && chunk);
}

static void discard_server(struct server_local* server) {
	if(server_world_chunks_ready(&server->worlds[1])) {
		server_world_discard(&server->worlds[1]);
		server->world_slot_state[1] = SERVER_WORLD_SLOT_EMPTY;
	}
	if(server->player.has_pos)
		server_world_discard(&server->worlds[0]);
	server_world_populate_scratch_destroy(server->world_populate_scratch);
	server->world_populate_scratch = NULL;
	piston_moving_store_destroy(&server->piston_moving);
	dict_entity_it_t it;
	dict_entity_it(it, server->entities);
	while(!dict_entity_end_p(it)) {
		free(dict_entity_ref(it)->value);
		dict_entity_next(it);
	}
	dict_entity_clear(server->entities);
	if(server->level.data)
		level_archive_discard(&server->level);
	inventory_destroy(&server->player.inventory, &server->player);
	mem2_free_sized(
		server->entity_tick_keys,
		server->entity_tick_capacity * sizeof(*server->entity_tick_keys));
	server->entity_tick_keys = NULL;
	death_drop_journal_free(server->death_drop_journal);
	server->death_drop_journal = NULL;
	string_clear(server->level_name);
}


#define ITEM_ID 4 /* cobblestone */

static unsigned s_failures;
#define VERDICT(cond, name)                                                   \
	do {                                                                      \
		if(cond)                                                              \
			printf("%s OK\n", name);                                          \
		else {                                                                \
			printf("%s FAIL: the item was duplicated or lost\n", name);       \
			s_failures++;                                                     \
		}                                                                     \
	} while(0)

static unsigned count_items(struct server_local* s) {
	unsigned n = 0;
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		if(s->player.inventory.items[k].id == ITEM_ID)
			n += s->player.inventory.items[k].count;
	dict_entity_it_t it;
	dict_entity_it(it, s->entities);
	while(!dict_entity_end_p(it)) {
		const struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM && e->data.item.item.id == ITEM_ID)
			n += e->data.item.item.count;
		dict_entity_next(it);
	}
	return n;
}

static unsigned count_inventory(struct server_local* s) {
	unsigned n = 0;
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		if(s->player.inventory.items[k].id == ITEM_ID)
			n += s->player.inventory.items[k].count;
	return n;
}

static bool journal_exists_in(const char* root) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", root, CKPT_UNDO_NAME);
	FILE* f = fopen(path, "rb");
	if(f)
		fclose(f);
	return f != NULL;
}
static bool journal_exists(void) { return journal_exists_in(WORLD_ROOT); }

/* "Restart": the live session is gone (discarded, nothing persisted on the
 * way out), and a fresh session goes through the load-side journal recovery
 * (init_server), then reads level.dat's inventory and the chunks' entities
 * from disk, exactly what the next boot sees. *fresh_on_disk: is the chunk
 * that had never been saved before the failed pass (6,6) on the card? */
static unsigned count_fresh(unsigned* in_inventory, bool* fresh_on_disk);
static unsigned count_after_restart(struct server_local* live,
									unsigned* in_inventory,
									bool* fresh_on_disk) {
	server_world_test_unsavable_chunk(false, 0, 0);
	discard_server(live);
	return count_fresh(in_inventory, fresh_on_disk);
}
static unsigned count_fresh(unsigned* in_inventory, bool* fresh_on_disk) {
	struct server_local fresh;
	init_server(&fresh, WORLD_ROOT);
	assert(!journal_exists() && "recovery always resolves the journal");
	if(fresh_on_disk)
		*fresh_on_disk = server_world_disk_has_chunk(&fresh.worlds[0], 6, 6);
	struct server_chunk* chunk = NULL; /* the stack's chunk */
	assert(server_world_load_chunk(&fresh.worlds[0], 2, 2, &chunk) && chunk);
	assert(level_archive_read_inventory(&fresh.level, &fresh.player.inventory));
	unsigned n = count_items(&fresh);
	*in_inventory = count_inventory(&fresh);
	discard_server(&fresh);
	return n;
}

static void pick_up(struct server_local* s) {
	for(int t = 0; t < 8 && count_inventory(s) == 0; t++)
		assert(server_local_test_tick_entities(s));
	for(int t = 0; t < 4; t++) /* let the collected entity retire */
		assert(server_local_test_tick_entities(s));
	if(count_inventory(s) != 1 || count_items(s) != 1)
		fprintf(stderr, "pick_up: inventory %u total %u player (%.2f,%.2f,%.2f)\n",
				count_inventory(s), count_items(s), s->player.x, s->player.y,
				s->player.z);
	assert(count_inventory(s) == 1 && count_items(s) == 1);
}

/* R3: rewrite the stored record of chunk (2,2) as a type-1 (gzip) record,
 * which the format allows and the loader reads. */
static bool s_gzip_ground;
static void store_ground_chunk_as_gzip(struct server_local* server) {
	struct region_archive* ra
		= server_world_chunk_region(&server->worlds[0], 2, 2);
	assert(ra);
	enum region_stored_kind kind = REGION_STORED_ABSENT;
	struct buffer rec = BUFFER_INIT;
	assert(region_archive_read_stored(ra, 2, 2, &kind, &rec));
	assert(kind == REGION_STORED_RAW && rec.len > 5 && rec.data[4] == 2);
	uLongf plain_len = 1u << 20;
	unsigned char* plain = malloc(plain_len);
	assert(plain && uncompress(plain, &plain_len, rec.data + 5,
							   (uLong)(rec.len - 5)) == Z_OK);
	buffer_free(&rec);
	size_t cap = plain_len + 4096;
	unsigned char* framed = malloc(cap + 5);
	assert(framed);
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	assert(deflateInit2(&zs, 6, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY)
		   == Z_OK);
	zs.next_in = plain;
	zs.avail_in = (uInt)plain_len;
	zs.next_out = framed + 5;
	zs.avail_out = (uInt)cap;
	assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
	size_t glen = cap - zs.avail_out;
	deflateEnd(&zs);
	free(plain);
	uint32_t field = (uint32_t)glen + 1;
	framed[0] = (unsigned char)(field >> 24);
	framed[1] = (unsigned char)(field >> 16);
	framed[2] = (unsigned char)(field >> 8);
	framed[3] = (unsigned char)field;
	framed[4] = 1;
	assert(region_archive_restore_stored(ra, 2, 2, framed, glen + 5));
	free(framed);
	assert(server_world_sync_regions(&server->worlds[0]));
	assert(region_archive_read_stored(ra, 2, 2, &kind, &rec));
	assert(kind == REGION_STORED_RAW && rec.data[4] == 1);
	buffer_free(&rec);
}

/* R2: a second live world (the Nether) with one chunk that has never been
 * saved, as a split-screen guest's dimension is held on Save and quit. */
static void add_nether_world_at(struct server_local* server, w_coord_t cx,
								w_coord_t cz) {
	server_world_create(&server->worlds[1], server->level_name,
						WORLD_DIM_NETHER, 424242, true);
	server->worlds[1].session = server;
	server->worlds[1].local = server;
	server->worlds[1].world_index = 1;
	server->world_slot_state[1] = SERVER_WORLD_SLOT_LIVE;
	struct server_chunk* chunk = NULL;
	assert(server_world_load_chunk(&server->worlds[1], cx, cz, &chunk) && chunk);
	(void)server_world_set_block_silent(
		&server->worlds[1], cx * 16 + 4, 69, cz * 16 + 4,
		(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
}
static void add_nether_world(struct server_local* server) {
	add_nether_world_at(server, 1, 1);
}
static bool nether_chunk_on_disk(void) {
	string_t name;
	string_init_set_str(name, WORLD_ROOT);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_NETHER));
	bool exists = false;
	assert(region_archive_contains(&ra, 1, 1, &exists));
	region_archive_destroy(&ra);
	string_clear(name);
	return exists;
}

/* World with one cobblestone item saved on the ground of chunk (2,2) by a
 * good checkpoint, then picked up live. Chunk (6,6) is loaded only after
 * that checkpoint, so it has never been on the card. */
static void saved_then_picked_up(struct server_local* server) {
	make_world(WORLD_ROOT);
	init_server(server, WORLD_ROOT);
	/* Beta ticks a loaded entity only when every chunk of its +/-32 block box
	 * exists (World.updateEntityWithOptionalForce): the stack sits in chunk
	 * (2,2) and chunks 0..4 x 0..4 are loaded. */
	for(int cx = 0; cx <= 4; cx++)
		for(int cz = 0; cz <= 4; cz++) {
			if(server_world_is_chunk_loaded(&server->worlds[0], cx, cz))
				continue; /* init_server loaded (0,0) and (1,0) */
			struct server_chunk* chunk = NULL;
			bool loaded = server_world_load_chunk(&server->worlds[0], cx, cz, &chunk);
			if(!loaded || !chunk)
				fprintf(stderr, "load chunk (%d,%d) failed\n", cx, cz);
			assert(loaded && chunk);
		}
	server->player.x = 40.5;
	server->player.z = 40.5;
	/* Player and stack both rest on a stone block (player.y is the feet), so
	 * the stack never falls out of Beta's expand(1,0,1) pickup box. */
	(void)server_world_set_block_silent(
		&server->worlds[0], 40, 69, 40,
		(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
	struct item_data stack = {.id = ITEM_ID, .durability = 0, .count = 1};
	struct entity* ground = server_local_spawn_item(
		(vec3) {(float)server->player.x, (float)server->player.y,
				(float)server->player.z},
		&stack, false, server);
	assert(ground);
	ground->teleport(ground, (vec3) {(float)server->player.x,
									 70.0F + ground->y_offset,
									 (float)server->player.z});
	glm_vec3_zero(ground->vel);
	ground->data.item.pickup_delay = 40; /* not yet: save it on the ground */
	assert(server_local_test_checkpoint_live_world(server, "ckpt_order_base"));
	assert(!journal_exists() && "a committed checkpoint leaves no journal");
	assert(count_inventory(server) == 0 && count_items(server) == 1);
	if(s_gzip_ground)
		store_ground_chunk_as_gzip(server);
	ground->data.item.pickup_delay = 0;
	pick_up(server);
	struct server_chunk* late = NULL;
	assert(server_world_load_chunk(&server->worlds[0], 6, 6, &late) && late);
	/* A block edit, so the pass has a reason to write the new chunk. */
	(void)server_world_set_block_silent(
		&server->worlds[0], 6 * 16 + 3, 69, 6 * 16 + 3,
		(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
}

/* ---- Round 3: what is ON THE CARD, read with no server -------------------- */
static int s_stack_id = ITEM_ID; /* death_*: also the host's own stack */
static unsigned nbt_stack_count(nbt_node* stack) {
	nbt_node* id = stack ? nbt_find_by_name(stack, "id") : NULL;
	nbt_node* count = stack ? nbt_find_by_name(stack, "Count") : NULL;
	if(!id || id->type != TAG_SHORT || id->payload.tag_short != s_stack_id
	   || !count || count->type != TAG_BYTE)
		return 0;
	return (unsigned)count->payload.tag_byte;
}
/* An Inventory list, or (entities) a chunk's Entities list: EntityItem keeps
 * its stack in the "Item" compound. */
static unsigned nbt_list_stacks(nbt_node* list, bool entities) {
	unsigned n = 0;
	if(!list || list->type != TAG_LIST)
		return 0;
	for(int k = 0;; k++) {
		nbt_node* e = nbt_list_item(list, k);
		if(!e)
			break;
		n += nbt_stack_count(entities ? nbt_find_by_name(e, "Item") : e);
	}
	return n;
}
/* The stored record of one chunk through an own region handle (the open
 * runs the region's own recovery, as a boot does): the items on its ground,
 * whether it exists, and the crc of its framed bytes. */
static unsigned disk_chunk_items(const char* root, enum world_dim dim,
								 w_coord_t x, w_coord_t z, bool* on_disk,
								 uint32_t* crc) {
	string_t name;
	string_init_set_str(name, root);
	struct region_archive ra;
	w_coord_t rx = CHUNK_REGION_COORD(x), rz = CHUNK_REGION_COORD(z);
	assert(region_archive_create(&ra, name, rx, rz, dim));
	enum region_stored_kind kind = REGION_STORED_ABSENT;
	struct buffer rec = BUFFER_INIT;
	assert(region_archive_read_stored(&ra, x, z, &kind, &rec));
	assert(kind != REGION_STORED_OPAQUE && "a stored record must be readable");
	unsigned n = 0;
	if(on_disk)
		*on_disk = kind == REGION_STORED_RAW;
	if(crc)
		*crc = 0;
	if(kind == REGION_STORED_RAW) {
		if(crc)
			*crc = (uint32_t)crc32(crc32(0, NULL, 0), rec.data, (uInt)rec.len);
		nbt_node* tree = nbt_parse_compressed(rec.data + 5, rec.len - 5);
		assert(tree && "a stored chunk record must parse");
		n = nbt_list_stacks(nbt_find_by_path(tree, ".Level.Entities"), true);
		nbt_free(tree);
	}
	buffer_free(&rec);
	region_archive_destroy(&ra);
	string_clear(name);
	return n;
}
struct disk_image {
	unsigned host_inv, guest_inv; /* level.dat: Player / CaveWiiGuest */
	unsigned ground;			  /* chunk records around (cx,cz) of `dim` */
	bool journal_left;
};
/* "Restart" from a card image: the load-side journal recovery, then
 * level.dat's two inventories and the 3x3 chunk records around (cx,cz)
 * (kept inside the centre chunk's region file). */
static void disk_read(const char* root, enum world_dim dim, w_coord_t cx,
					  w_coord_t cz, struct disk_image* out) {
	memset(out, 0, sizeof(*out));
	string_t dir;
	string_init_set_str(dir, root);
	struct level_archive la;
	bool refused = false;
	bool opened = ckpt_undo_level_open(&la, dir, &refused);
	if(!opened)
		fprintf(stderr, "disk_read %s: load refused (undo %d)\n", root, refused);
	assert(opened && "the load-side recovery must finish");
	out->journal_left = journal_exists_in(root);
	out->host_inv = nbt_list_stacks(
		nbt_find_by_path(la.data, ".Data.Player.Inventory"), false);
	out->guest_inv = nbt_list_stacks(
		nbt_find_by_path(la.data, ".Data.CaveWiiGuest.Inventory"), false);
	level_archive_discard(&la);
	string_clear(dir);
	for(int dx = -1; dx <= 1; dx++)
		for(int dz = -1; dz <= 1; dz++) {
			w_coord_t x = cx + dx, z = cz + dz;
			if(CHUNK_REGION_COORD(x) != CHUNK_REGION_COORD(cx)
			   || CHUNK_REGION_COORD(z) != CHUNK_REGION_COORD(cz))
				continue;
			out->ground += disk_chunk_items(root, dim, x, z, NULL, NULL);
		}
}

/* ---- Round 3, P: a true power cut in the middle of the restore ------------ */
#define CUT_MAX 2048
static struct cut_point {
	int op; /* 0: after a journal entry went back; else a region_trace_op */
	uint64_t a;
	char rel[96];
} s_cut[CUT_MAX];
static unsigned s_cut_count;
static char s_cut_work[160];
/* crc of the stored records of chunks (k,k), k = 0..4, before the cut pass */
static uint32_t s_cut_before[5];
static void cut_dir(char* out, size_t n, unsigned i, bool torn) {
	snprintf(out, n, "%s_cut%04u%s", WORLD_ROOT, i, torn ? "t" : "");
}
/* The card as it is at this instant: nothing is closed or synced for it. */
static void cut_take(int op, const char* path, uint64_t a) {
	unsigned i = __atomic_fetch_add(&s_cut_count, 1, __ATOMIC_SEQ_CST);
	assert(i < CUT_MAX);
	size_t skip = strlen(s_cut_work);
	s_cut[i].op = op;
	s_cut[i].a = a;
	snprintf(s_cut[i].rel, sizeof(s_cut[i].rel), "%s",
			 path && !strncmp(path, s_cut_work, skip) ? path + skip : "");
	char dir[200];
	cut_dir(dir, sizeof(dir), i, false);
	powercut_snapshot_copy_tree(s_cut_work, dir);
}
static void cut_on_entry(uint32_t restored) {
	(void)restored;
	cut_take(0, NULL, 0);
}
static void cut_on_trace(int op, const char* path, uint64_t a, uint64_t b) {
	(void)b;
	cut_take(op, path, a);
}
/* The image was taken right after a record's payload reached the file (the
 * index does not name it yet). Keep the framing and the first half of the
 * payload and destroy the rest: the cut came at that byte. */
static void tear_record(const char* dir, const struct cut_point* c) {
	char path[320];
	snprintf(path, sizeof(path), "%s%s", dir, c->rel);
	FILE* f = fopen(path, "rb");
	assert(f && c->rel[0]);
	assert(!fseek(f, 0, SEEK_END));
	long size = ftell(f);
	assert(size > 0 && !fseek(f, 0, SEEK_SET));
	unsigned char* b = malloc((size_t)size);
	assert(b && fread(b, 1, (size_t)size, f) == (size_t)size);
	fclose(f);
	long start = (long)(c->a >> 8) * 4096;
	long end = start + (long)(c->a & 255) * 4096;
	assert(start >= 8192 && start + 5 < size);
	uint32_t framed = ((uint32_t)b[start] << 24) | ((uint32_t)b[start + 1] << 16)
		| ((uint32_t)b[start + 2] << 8) | (uint32_t)b[start + 3];
	assert(framed > 16 && start + 4 + (long)framed <= size);
	long keep = start + 5 + (long)(framed - 1) / 2;
	if(end >= size)
		size = keep; /* the record was the file's tail: the file ends there */
	else
		memset(b + keep, 0xEE, (size_t)(end - keep));
	f = fopen(path, "wb");
	assert(f && fwrite(b, 1, (size_t)size, f) == (size_t)size && !fclose(f));
	free(b);
}
/* WORLD_ROOT holds a cut save (journal + the pass's chunks). Run the
 * load-side restore on a copy, taking the card image at every step; then
 * "boot" every image. Each must end as the whole old image. */
static void power_cut_sweep(void) {
	snprintf(s_cut_work, sizeof(s_cut_work), "%s_work", WORLD_ROOT);
	test_fixture_rm_rf(s_cut_work);
	powercut_snapshot_copy_tree(WORLD_ROOT, s_cut_work);
	s_cut_count = 0;
	string_t dir;
	string_init_set_str(dir, s_cut_work);
	struct level_archive la;
	bool refused = false;
	ckpt_undo_test_entry_hook(cut_on_entry);
	region_archive_test_trace(cut_on_trace);
	bool opened = ckpt_undo_level_open(&la, dir, &refused);
	region_archive_test_trace(NULL);
	ckpt_undo_test_entry_hook(NULL);
	assert(opened);
	level_archive_discard(&la);
	string_clear(dir);
	unsigned entries = 0, torn_images = 0, images = 0, bad = 0;
	for(unsigned i = 0; i < s_cut_count; i++) {
		char plain[200], torn[200];
		cut_dir(plain, sizeof(plain), i, false);
		cut_dir(torn, sizeof(torn), i, true);
		bool tear = s_cut[i].op == RT_PAYLOAD;
		if(tear) {
			powercut_snapshot_copy_tree(plain, torn);
			tear_record(torn, &s_cut[i]);
			torn_images++;
		}
		if(s_cut[i].op == 0)
			entries++;
		for(int t = 0; t < (tear ? 2 : 1); t++) {
			const char* use = t ? torn : plain;
			bool journal = journal_exists_in(use);
			struct disk_image img;
			bool fresh = true;
			disk_read(use, WORLD_DIM_OVERWORLD, 2, 2, &img);
			(void)disk_chunk_items(use, WORLD_DIM_OVERWORLD, 6, 6, &fresh, NULL);
			bool good = journal && !img.journal_left && img.ground == 1
				&& img.host_inv == 0 && !fresh;
			/* ... and every record the pass replaced is its old bytes again. */
			for(int k = 0; k < 5; k++) {
				bool there = false;
				uint32_t crc = 0;
				(void)disk_chunk_items(use, WORLD_DIM_OVERWORLD, k, k, &there, &crc);
				if(!there || crc != s_cut_before[k])
					good = false;
			}
			if(!good) {
				bad++;
				printf("P cut %u op %d%s: journal %d left %d ground %u "
					   "inventory %u fresh chunk %d\n", i, s_cut[i].op,
					   t ? " torn" : "", journal, img.journal_left, img.ground,
					   img.host_inv, fresh);
			}
			images++;
			test_fixture_rm_rf(use);
		}
	}
	test_fixture_rm_rf(s_cut_work);
	printf("P power cut during the restore: %u card images (%u journal entries, "
		   "%u records torn mid-payload), %u wrong\n", images, entries,
		   torn_images, bad);
	VERDICT(bad == 0 && entries >= 6 && torn_images >= 5, "P images");
}

static uint32_t read_be32_u(const unsigned char* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* M (Code Review 2026-12-11 finding 1): disposable multi-record image where
 * mid-file or ambiguous journal damage must refuse the load, retain the
 * journal, and leave chunks untouched (no partial rollback); restoring the
 * original journal must then roll back all three chunks and item totals
 * cleanly. */
static void corrupt_journal_cases(const uint32_t before_crc[3]) {
	char jpath[256];
	snprintf(jpath, sizeof(jpath), "%s/%s", WORLD_ROOT, CKPT_UNDO_NAME);
	FILE* f = fopen(jpath, "rb");
	assert(f);
	assert(!fseek(f, 0, SEEK_END));
	long jsize = ftell(f);
	assert(jsize > 16 && !fseek(f, 0, SEEK_SET));
	unsigned char* orig = malloc((size_t)jsize);
	assert(orig && fread(orig, 1, (size_t)jsize, f) == (size_t)jsize);
	fclose(f);

	/* Parse every entry offset/length in the journal. */
	size_t rec_off[32], rec_len[32];
	size_t rec_count = 0;
	size_t pos = 16;
	while(pos < (size_t)jsize) {
		assert(pos + 28 <= (size_t)jsize);
		assert(read_be32_u(orig + pos) == 0x434B5545u);
		uint32_t len = read_be32_u(orig + pos + 20);
		assert(pos + 28 + len <= (size_t)jsize);
		assert(rec_count < 32);
		rec_off[rec_count] = pos;
		rec_len[rec_count] = len;
		rec_count++;
		pos += 28 + len;
	}
	assert(rec_count >= 3);

	/* Pick a non-last record with payload bytes (middle record B) and the
	 * final complete record (C). */
	size_t mid = SIZE_MAX;
	for(size_t i = 1; i + 1 < rec_count; i++) {
		if(rec_len[i] > 0) {
			mid = i;
			break;
		}
	}
	assert(mid != SIZE_MAX);
	size_t last = rec_count - 1;

	/* Snapshot post-cut (newer checkpoint) CRCs of chunks (0,0), (1,1), (2,2)
	 * so we can prove a refused load never partially rolls back record A. */
	uint32_t after_crc[3] = {0, 0, 0};
	for(int k = 0; k < 3; k++) {
		bool there = false;
		(void)disk_chunk_items(WORLD_ROOT, WORLD_DIM_OVERWORLD, k, k, &there,
							   &after_crc[k]);
		assert(there && after_crc[k] != before_crc[k]);
	}

	/* Exercise 9 corruption variants on disposable world copies, each of which
	 * must refuse the load, preserve the journal, and mutate zero chunks:
	 *   0: bad CRC in middle record B's payload (last record C stays intact)
	 *   1: bad magic on middle record B
	 *   2: invalid kind on middle record B
	 *   3: invalid length (> UNDO_RECORD_MAX) on middle record B
	 *   4: bad CRC on the complete last record C (all bytes present)
	 *   5: ambiguous non-magic trailing garbage after valid records
	 *   6: mid-file length inflation (valid <= UNDO_RECORD_MAX but swallows C)
	 *   7: corrupt 16-byte journal header with trailing valid records
	 *   8: truncated trailing entry header with valid "CKUE" magic, bad kind
	 */
	const char* names[9] = {
		"M1 mid-payload bad CRC",
		"M2 mid bad magic",
		"M3 mid bad kind",
		"M4 mid bad length",
		"M5 complete-tail bad CRC",
		"M6 trailing garbage magic",
		"M7 mid length inflation",
		"M8 corrupt header with entries",
		"M9 torn tail header bad kind",
	};
	for(int v = 0; v < 9; v++) {
		char copy[200], cjpath[256];
		snprintf(copy, sizeof(copy), "%s_corrupt_%d", WORLD_ROOT, v);
		test_fixture_rm_rf(copy);
		powercut_snapshot_copy_tree(WORLD_ROOT, copy);
		snprintf(cjpath, sizeof(cjpath), "%s/%s", copy, CKPT_UNDO_NAME);

		size_t extra_tail = (v == 5) ? 12u : (v == 8) ? 20u : 0u;
		size_t out_len = (size_t)jsize + extra_tail;
		unsigned char* buf = malloc(out_len);
		assert(buf);
		memcpy(buf, orig, (size_t)jsize);
		if(v == 0) {
			buf[rec_off[mid] + 28 + rec_len[mid] / 2] ^= 0xFFu;
		} else if(v == 1) {
			buf[rec_off[mid]] ^= 0x55u;
		} else if(v == 2) {
			buf[rec_off[mid] + 19] = 99u; /* invalid kind */
		} else if(v == 3) {
			buf[rec_off[mid] + 20] = 0x7Fu; /* len > UNDO_RECORD_MAX */
		} else if(v == 4) {
			if(rec_len[last] > 0)
				buf[rec_off[last] + 28] ^= 0xFFu;
			else
				buf[rec_off[last] + 27] ^= 0xFFu;
		} else if(v == 5) {
			memcpy(buf + jsize, "BAD!12345678", 12);
		} else if(v == 6) {
			/* Inflate B's len by +16384 (<= UNDO_RECORD_MAX, past EOF) so a
			 * naive reader would consume C and misclassify B as a torn tail. */
			buf[rec_off[mid] + 22] |= 0x40u;
		} else if(v == 7) {
			buf[12] ^= 0xFFu; /* corrupt 16-byte header CRC with entries present */
		} else {
			static const unsigned char bad_torn_hdr[20] = {
				'C', 'K', 'U', 'E', 0, 0, 0, 0, 0, 0, 0, 9,
				0, 0, 0, 9, 0, 0, 0, 99};
			memcpy(buf + jsize, bad_torn_hdr, sizeof(bad_torn_hdr));
		}
		FILE* wf = fopen(cjpath, "wb");
		assert(wf && fwrite(buf, 1, out_len, wf) == out_len && !fclose(wf));
		free(buf);

		string_t dir;
		string_init_set_str(dir, copy);
		struct level_archive la;
		bool refused = false;
		bool opened = ckpt_undo_level_open(&la, dir, &refused);
		if(opened)
			level_archive_discard(&la);
		string_clear(dir);

		bool kept = journal_exists_in(copy);
		bool untouched = true;
		for(int k = 0; k < 3; k++) {
			bool there = false;
			uint32_t crc = 0;
			(void)disk_chunk_items(copy, WORLD_DIM_OVERWORLD, k, k, &there, &crc);
			if(!there || crc != after_crc[k])
				untouched = false;
		}
		printf("%s -> opened=%d refused=%d journal_kept=%d chunks_untouched=%d\n",
			   names[v], opened, refused, kept, untouched);
		VERDICT(!opened && refused && kept && untouched, names[v]);
		test_fixture_rm_rf(copy);
	}

	/* M10: a demonstrably incomplete final entry header (valid "CKUE" prefix
	 * truncated at EOF) IS a torn tail and rolls back cleanly. */
	{
		char copy[200], cjpath[256];
		snprintf(copy, sizeof(copy), "%s_torn_head", WORLD_ROOT);
		test_fixture_rm_rf(copy);
		powercut_snapshot_copy_tree(WORLD_ROOT, copy);
		snprintf(cjpath, sizeof(cjpath), "%s/%s", copy, CKPT_UNDO_NAME);
		static const unsigned char torn_hdr[12] = {
			'C', 'K', 'U', 'E', 0, 0, 0, 0, 0, 0, 0, 9};
		FILE* wf = fopen(cjpath, "ab");
		assert(wf && fwrite(torn_hdr, 1, sizeof(torn_hdr), wf) == sizeof(torn_hdr)
			   && !fclose(wf));
		struct disk_image img;
		disk_read(copy, WORLD_DIM_OVERWORLD, 2, 2, &img);
		bool all_old = true;
		for(int k = 0; k < 3; k++) {
			bool there = false;
			uint32_t crc = 0;
			(void)disk_chunk_items(copy, WORLD_DIM_OVERWORLD, k, k, &there, &crc);
			if(!there || crc != before_crc[k])
				all_old = false;
		}
		printf("M10 torn entry header at EOF -> left=%d ground=%u inv=%u all_old=%d\n",
			   img.journal_left, img.ground, img.host_inv, all_old);
		VERDICT(!img.journal_left && img.ground == 1 && img.host_inv == 0
				&& all_old, "M10 torn entry header");
		test_fixture_rm_rf(copy);
	}

	/* Finally, restore the original intact journal on WORLD_ROOT (re-write it
	 * explicitly from `orig` as the review prescribes) and verify an exact
	 * rollback of all three chunks and item totals. */
	FILE* rf = fopen(jpath, "wb");
	assert(rf && fwrite(orig, 1, (size_t)jsize, rf) == (size_t)jsize
		   && !fclose(rf));
	free(orig);
}

static uint32_t live_record_crc(struct server_world* w, w_coord_t x,
								w_coord_t z) {
	struct region_archive* ra = server_world_chunk_region(w, x, z);
	assert(ra);
	enum region_stored_kind kind = REGION_STORED_ABSENT;
	struct buffer rec = BUFFER_INIT;
	assert(region_archive_read_stored(ra, x, z, &kind, &rec));
	assert(kind == REGION_STORED_RAW);
	uint32_t crc = (uint32_t)crc32(crc32(0, NULL, 0), rec.data, (uInt)rec.len);
	buffer_free(&rec);
	return crc;
}

/* ---- Round 3, guest_*: a real guest pickup in the Nether ------------------ */
static unsigned inventory_count_of(const struct server_player* p) {
	unsigned n = 0;
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		if(p->inventory.items[k].id == ITEM_ID)
			n += p->inventory.items[k].count;
	return n;
}
/* TRAVEL-FIX round 2: the fixed schedule (argv[5], see s_fixed_same) and the ordered
 * simulation trace of the equivalence runs.
 * The harness tick() drains the client inbox on a second thread WHILE the
 * server update runs. A client reply to the server (the capacity answer of a
 * travel, an input acknowledgement) therefore lands either before or after
 * the point where that update reads its inbox: the same travel takes N or
 * N + 1 updates from run to run (169/170 seen, notice off). That is thread
 * scheduling in this test harness, not game state: with the fixed schedule
 * below -- the update alone on this thread, THEN one client drain, so every
 * reply is read by the next update -- the count is the same every run.
 * (The client inbox holds one update's messages in these cases; a full
 * inbox would block the update and the test's time limit would name it.) */
static bool s_fixed_schedule;
/* Round 3 (Sol R156): the game itself permits both orders. Main runs
 * clin_update() beside the server with no tick barrier, so a client reply to
 * something an update sent can be read by that update's trailing network
 * drain or by the next update. Both are replayed, each fixed:
 *   argv[5] "fixed_next" (B)  update, client drain: the reply waits for the
 *                             next update;
 *   argv[5] "fixed_same" (A)  update, client drain, then the server reads its
 *                             inbox at once (what the trailing drain of the
 *                             same update does when the reply is already
 *                             there), then the client drains again. */
static bool s_fixed_same;
static FILE* s_guest_trace_file;
static unsigned s_sim_ticks;
static unsigned long long sim_bits(double v) {
	unsigned long long b;
	memcpy(&b, &v, sizeof b);
	return b;
}
/* One line per server update: world time, every session RNG state, each
 * world's population RNG, both bodies (dimension, exact pose bits, items). */
static void sim_trace(struct server_local* s) {
	if(!s_guest_trace_file) return;
	/* One write per line: the region I/O helper thread writes its card
	 * mutation lines to the same file at its own time. */
	char line[1024];
	int n = snprintf(line, sizeof line, "sim %u t %llu rng %u %u %u %u hell", s_sim_ticks++,
		(unsigned long long)s->world_time, (unsigned)s->rand_src.seed,
		(unsigned)s->container_drop_rng.seed, (unsigned)s->dispenser_break_rng.seed,
		(unsigned)s->entity_rng.seed);
	for(unsigned i = 0; i < SERVER_LOCAL_WORLD_SLOTS; i++)
		n += snprintf(line + n, sizeof line - (size_t)n, " %llu",
			(unsigned long long)s->worlds[i].hell_populate_rng.seed);
	const struct server_player* body[2] = {&s->player, s->guest_actor};
	for(unsigned i = 0; i < 2; i++) {
		const struct server_player* p = body[i];
		if(!p) { n += snprintf(line + n, sizeof line - (size_t)n, " | none"); continue; }
		unsigned items = 0;
		for(size_t k = 0; k < INVENTORY_SIZE; k++) items += p->inventory.items[k].count;
		n += snprintf(line + n, sizeof line - (size_t)n, " | %d %llx %llx %llx %u",
			(int)p->dimension, sim_bits(p->x), sim_bits(p->y), sim_bits(p->z), items);
	}
	assert(n > 0 && (size_t)n < sizeof line - 1);
	fprintf(s_guest_trace_file, "%s\n", line);
}
static void guest_tick(struct server_local* s) {
	bool was = s->paused;
	s->paused = false;
	if(s_fixed_schedule) {
		server_local_test_update_once(s);
		clin_update_drain();
		if(s_fixed_same) {
			server_local_test_process_messages(s);
			clin_update_drain();
		}
	} else
		tick(s);
	s->paused = was;
	sim_trace(s);
}
static char s_guest_cut[160];
/* The dimension whose ground holds the item (guest_travel_rev: the Overworld). */
static enum world_dim s_guest_ground_dim = WORLD_DIM_NETHER;
/* The card right now (a power cut here), then a boot of that image. */
static void guest_card(w_coord_t cx, w_coord_t cz, struct disk_image* img) {
	test_fixture_rm_rf(s_guest_cut);
	powercut_snapshot_copy_tree(split_path, s_guest_cut);
	disk_read(s_guest_cut, s_guest_ground_dim, cx, cz, img);
	printf("     card: %s ground %u, guest inventory %u, host inventory %u\n",
		   s_guest_ground_dim == WORLD_DIM_NETHER ? "nether" : "overworld",
		   img->ground, img->guest_inv, img->host_inv);
}
/* C80: region record payloads written while the guest's travel runs (the
 * Wii hitch check's chunk-write count). */
static unsigned s_travel_payloads;
/* guest_travel_dst_cut: stop once the destination chunks are written
 * (server_transfer.c:2267), before the commit. */
static bool s_travel_stop_prepared;
static uint32_t s_travel_id;
/* C80 round 2: every region-file mutation of any kind while traced. */
static unsigned s_travel_region_ops;
static enum server_transfer_rc s_travel_rc;
/* TRAVEL-FIX: optional argv[2] of a guest_* case.
 *   notice       the loading notice is requested, no display answers (each
 *                request waits its full 100 ms: the slow / missing receipt)
 *   notice_fast  a display thread acknowledges and reports fresh frames
 * argv[3] = directory that receives a copy of the whole world before
 * teardown, argv[4] = file that receives every traced card mutation in order
 * (test_travel_notice_equiv.py compares both byte for byte, off against on).
 * Every card mutation of a travel is counted by whether the notice was up. */
static int s_notice_mode;
static const char* s_guest_snapshot;
static unsigned s_notice_on_ops, s_notice_off_ops, s_notice_tokens;
static uint32_t s_notice_last_token, s_notice_display_run;
static struct thread s_notice_display;
static void* notice_display(void* unused) {
	(void)unused;
	while(__atomic_load_n(&s_notice_display_run, __ATOMIC_ACQUIRE)) {
		uint32_t token = portal_notice_active();
		if(token) {
			portal_notice_displayed(token);
			portal_notice_retrace(token); /* every call here is a new frame */
		}
		thread_msleep(1);
	}
	return NULL;
}
static void guest_options(int argc, char** argv) {
	const char* mode = argc > 2 ? argv[2] : "";
	s_notice_mode = !strcmp(mode, "notice") ? 1 : !strcmp(mode, "notice_fast") ? 2 : 0;
	assert(s_notice_mode || !*mode || !strcmp(mode, "off"));
	s_guest_snapshot = argc > 3 ? argv[3] : NULL;
	if(argc > 4) {
		s_guest_trace_file = fopen(argv[4], "wb");
		assert(s_guest_trace_file);
	}
	s_fixed_same = argc > 5 && !strcmp(argv[5], "fixed_same");
	s_fixed_schedule = s_fixed_same || (argc > 5 && !strcmp(argv[5], "fixed_next"));
	assert(argc <= 5 || s_fixed_schedule);
	portal_notice_enable(s_notice_mode != 0);
	if(s_notice_mode == 2) {
		__atomic_store_n(&s_notice_display_run, 1, __ATOMIC_RELEASE);
		assert(thread_create(&s_notice_display, notice_display, NULL, 64));
	}
}
static void guest_options_done(void) {
	if(s_notice_mode == 2) {
		__atomic_store_n(&s_notice_display_run, 0, __ATOMIC_RELEASE);
		thread_join(&s_notice_display);
	}
	portal_notice_enable(false);
	if(s_guest_snapshot) powercut_snapshot_copy_tree(split_path, s_guest_snapshot);
	if(s_guest_trace_file) assert(fclose(s_guest_trace_file) == 0);
}
static void travel_trace(int op, const char* path, uint64_t a, uint64_t b) {
	uint32_t token = portal_notice_active();
	if(token) {
		s_notice_on_ops++;
		if(token != s_notice_last_token) s_notice_tokens++;
		s_notice_last_token = token;
	} else
		s_notice_off_ops++;
	if(s_guest_trace_file) {
		size_t n = strlen(split_path);
		fprintf(s_guest_trace_file, "%d %s %llu %llu\n", op,
			path && !strncmp(path, split_path, n) ? path + n : path ? path : "-",
			(unsigned long long)a, (unsigned long long)b);
	}
	__atomic_fetch_add(&s_travel_region_ops, 1, __ATOMIC_SEQ_CST);
	if(op == RT_PAYLOAD)
		__atomic_fetch_add(&s_travel_payloads, 1, __ATOMIC_SEQ_CST);
}
/* C80 round 2: level.dat on the card, as (length, crc32); 0/0 when absent. */
static void level_dat_sig(const char* world, long* len, uint32_t* crc) {
	char path[300];
	snprintf(path, sizeof(path), "%s/level.dat", world);
	*len = 0;
	*crc = 0;
	FILE* f = fopen(path, "rb");
	if(!f)
		return;
	uLong c = crc32(0, NULL, 0);
	unsigned char buf[4096];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0) {
		c = crc32(c, buf, (uInt)n);
		*len += (long)n;
	}
	fclose(f);
	*crc = (uint32_t)c;
}
/* The guest's own A2-T travel: the real request, then the production update
 * until the transaction is decided. Stops on the tick that decides it (a
 * power cut right after the commit). */
static enum server_transfer_state guest_travel(struct server_local* s,
											   struct server_player* g,
											   enum world_dim to) {
	uint32_t id = 0;
	s_travel_payloads = 0;
	enum server_transfer_rc rc = server_transfer_request(s, g, to, &id);
	s_travel_rc = rc;
	if(rc != SERVER_TRANSFER_OK) {
		printf("     travel request refused: rc %d\n", (int)rc);
		return SERVER_TRANSFER_ROLLED_BACK;
	}
	s_travel_payloads = 0;
	s_travel_id = id;
	s_notice_on_ops = s_notice_off_ops = s_notice_tokens = 0;
	region_archive_test_trace(travel_trace);
	enum server_transfer_state st = server_transfer_state_of(s, id);
	unsigned i = 0;
	for(; i < 4000 && st != SERVER_TRANSFER_COMMITTED
		&& st != SERVER_TRANSFER_ROLLED_BACK
		&& !(s_travel_stop_prepared
			 && (st == SERVER_TRANSFER_CAPACITY || st == SERVER_TRANSFER_LANDING
				 || st == SERVER_TRANSFER_COMMIT_READY)); i++) {
		guest_tick(s);
		st = server_transfer_state_of(s, id);
	}
	region_archive_test_trace(NULL);
	if(s_guest_trace_file)
		fprintf(s_guest_trace_file, "travel %d ticks %u state %d\n", (int)to, i, (int)st);
	if(s_notice_mode)
		printf("     notice: %u card mutations under the notice, %u without, %u notices\n",
			   s_notice_on_ops, s_notice_off_ops, s_notice_tokens);
	printf("     travel to dim %d: %s, %u chunk record writes\n", (int)to,
		   st == SERVER_TRANSFER_COMMITTED ? "COMMITTED"
		   : st == SERVER_TRANSFER_ROLLED_BACK ? "ROLLED BACK" : "undecided",
		   s_travel_payloads);
	return st;
}
/* C84: the rest of a travel that guest_travel stopped after the destination
 * checkpoint, until the transaction is decided. */
static enum server_transfer_state guest_travel_finish(struct server_local* s) {
	enum server_transfer_state st = server_transfer_state_of(s, s_travel_id);
	/* TRAVEL-FIX: the COMMIT's own card mutations, counted by notice state
	 * (only with a notice mode or a trace file: the other cases are as before). */
	bool traced = s_notice_mode || s_guest_trace_file;
	s_notice_on_ops = s_notice_off_ops = s_notice_tokens = 0;
	if(traced) region_archive_test_trace(travel_trace);
	unsigned i = 0;
	for(; i < 4000 && st != SERVER_TRANSFER_COMMITTED
		&& st != SERVER_TRANSFER_ROLLED_BACK; i++) {
		guest_tick(s);
		st = server_transfer_state_of(s, s_travel_id);
	}
	if(traced) region_archive_test_trace(NULL);
	if(s_guest_trace_file)
		fprintf(s_guest_trace_file, "finish ticks %u state %d\n", i, (int)st);
	if(s_notice_mode)
		printf("     notice (commit): %u card mutations under the notice, %u without, %u notices\n",
			   s_notice_on_ops, s_notice_off_ops, s_notice_tokens);
	return st;
}
static bool guest_old_image(const struct disk_image* i) {
	return i->ground == 1 && i->guest_inv == 0 && i->host_inv == 0
		&& !i->journal_left;
}
static bool guest_new_image(const struct disk_image* i) {
	return i->ground == 0 && i->guest_inv == 1 && i->host_inv == 0
		&& !i->journal_left;
}
static bool guest_send_unload(struct server_local* s) {
	struct server_rpc unload = {.type = SRPC_UNLOAD_WORLD};
	host_send(s, &unload);
	return !s->player.has_pos;
}
static int guest_main(const char* which) {
	(void)split_populate;
	/* C80 round 2: experimental.g9_save_io_int=1 (set before any handle). */
	const bool deferred = !strcmp(which, "guest_travel_deferred_refused");
	/* C84 round 2: experimental.g9_save_io_int=1 (set before any handle). */
	const bool defer = !strcmp(which, "guest_travel_dst_deferred_refused");
	if(deferred || defer)
		region_archive_deferred_io_enable(true);
	/* ROLLBACK-RESTORE-STUCK: only a world-payload travel HOLDs its actor and
	 * restores the source ring on rollback (RESTORING); payloads off rolls
	 * back directly. The stuck case runs the same setup with payloads on. */
	const bool payload_init = !strcmp(which, "guest_travel_autosave_cap_stuck");
	if(deferred || payload_init) {
		/* harness_init, with world-bound payloads switched on between
		 * clin_init and the first world context (as at boot, main.c
		 * split.world_payloads=on): the guest's portal dwell runs only with
		 * them, the setting under which a guest can travel at all. */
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
	} else
		harness_init();
	struct server_local* s = admitted_fixture();
	/* TNEQ-PHASE: the setup above (admitted_fixture -> stream_to_marker ->
	 * step) is NOT on the fixed schedule: it repeats paused updates until the
	 * client has consumed the marker, and each of them still advances the
	 * 40-tick save batch window (server_local.c ++s->save_batch_ticks). Under
	 * CPU load the marker lands 1-2 updates later, so the same journaled
	 * publications land 1-2 updates earlier in the trace and the retired
	 * .mcr.idx tail bytes differ (SAVERACE-TRIAGE). Every phase is valid in the
	 * game; the replay pins it so the traced part starts on a window boundary
	 * every run.
	 * The second wall-clock input of the traced updates is the 14 ms
	 * generation budget (server_world.c SERVER_GEN_BUDGET_MS): under load one
	 * deferred unit makes the first travel 171 updates instead of 170, and
	 * every later record differs (TNEQ-PHASE: one forced deferral at update
	 * 12-17, 21 or 25 reproduces such a loaded run byte for byte). The replay
	 * ignores elapsed time, as the fixed clocks already do; the count and
	 * attempt caps still bound each window. The comparison itself is
	 * unchanged: every byte. (guest_* runs one case per process.) */
	if(s_fixed_schedule) {
		s->save_batch_ticks = 0;
		server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
		/* TRAVEL-TPCLOCK: the third wall-clock input is the Teleporter's 8 ms
		 * FIND slice (portal_teleporter.c TP_FIND_BUDGET_MS): under load a slice
		 * scans 1 chunk instead of 4 and the return travel takes 441 updates
		 * instead of 225 (same landing pose), so every later sim line differs
		 * (the reproduced mechanism of the 9003de969 gate's guest_travel line
		 * 400, FLAKES.md TRAVEL-TPCLOCK). The replay drops that clock;
		 * the chunk/coordinate caps still bound each slice. */
		portal_teleporter_test_set_find_ignore_elapsed(true);
	}
	string_set_str(s->level_name, split_path);
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	struct server_player* g = s->guest_actor;
	/* C80 guest_travel_rev: the pickup is in the host's Overworld (host and
	 * guest in the same dimension), then the guest travels to the Nether. */
	const bool rev = !strcmp(which, "guest_travel_rev") || deferred;
	/* guest_travel_dst_cut: the HOST picks the item up in the Overworld while
	 * the guest is in the Nether; then the guest travels into that world. */
	const bool dst = !strncmp(which, "guest_travel_dst_", 17);
	/* C83 round 2 guest_travel_autosave_sweep: the same placement as dst (the
	 * HOST's stack in the Overworld, the guest in the Nether), but the host
	 * picks it up only once the guest's travel is past its destination
	 * checkpoint (Sol R117 P1 b). */
	/* C83-LAND guest_travel_autosave_move*: the same placement; the stack is
	 * never picked up, it moves from its chunk A into chunk B. */
	const bool move_case = !strncmp(which, "guest_travel_autosave_move", 26);
	const bool late = !strcmp(which, "guest_travel_autosave_sweep") || move_case;
	struct server_player* picker = (dst || late) ? &s->player : g;
	struct server_player* other = (dst || late) ? g : &s->player;
	struct server_world* nether = NULL;
	struct server_world* pickup_world = &s->worlds[0];
	if(rev) {
		s_guest_ground_dim = WORLD_DIM_OVERWORLD;
		/* SETUP: the guest stands 6 blocks from the host in the home chunk,
		 * so the host's own pickup box never reaches the stack. */
		body_stand_at(g, s->player.x + 6.0, s->player.z);
	} else {
		/* The guest travels to the Nether; the host stays (A2-T transfer). */
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_NETHER);
		nether = server_local_world_of(s, g);
		/* payload mode: the guest client's echo (its first pose sample on the
		 * fresh correction token) releases the committed body's presentation,
		 * as test_a2_transfer_transaction's guest landing does */
		for(unsigned i = 0; payload_init && i < 400
			&& (s->a2w_guest_presentation || !g->finished_loading); i++) {
			guest_tick(s);
			struct server_rpc echo = pose_sample(g->x, g->y, g->z, true,
												 g->correction_seq);
			(void)svin_rpc_send_from(guest_source(s), &echo);
			drain_server(s);
		}
		if(payload_init)
			printf("     payload mode: guest presentation %d, finished_loading %d\n",
				   (int)s->a2w_guest_presentation, (int)g->finished_loading);
		if(defer) {
			/* C84 with deferred IO unlocked: the guest enters the Nether cleanly
			 * with the undo journal active in deferred region IO mode. */
			check(st == SERVER_TRANSFER_COMMITTED && nether && nether != &s->worlds[0]
					  && nether->dimension == WORLD_DIM_NETHER
					  && server_local_world_of(s, &s->player) == &s->worlds[0],
				  "deferred IO: setup guest reached the Nether, host in Overworld");
		} else
		check(st == SERVER_TRANSFER_COMMITTED && nether && nether != &s->worlds[0]
				  && nether->dimension == WORLD_DIM_NETHER
				  && server_local_world_of(s, &s->player) == &s->worlds[0],
			  "setup: the guest is in the Nether, the host in the Overworld");
		if(failures)
			return harness_result("test_checkpoint_order", which);
		pickup_world = nether;
		if(dst || late) {
			pickup_world = &s->worlds[0];
			s_guest_ground_dim = WORLD_DIM_OVERWORLD;
		}
	}

	/* One cobblestone on the pickup world's ground at the guest's feet, saved
	 * there by a good Save-and-quit-kind checkpoint (the one kind that wrote
	 * the second world before round 3). */
	struct item_data stack = {.id = ITEM_ID, .durability = 0, .count = 1};
	struct entity* ground = server_local_spawn_item_w(
		pickup_world, (vec3) {(float)picker->x,
						(float)(picker->y - PLAYER_EYE_HEIGHT + 0.25),
						(float)picker->z}, &stack, false);
	assert(ground);
	glm_vec3_zero(ground->vel);
	ground->data.item.pickup_delay = 40;
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[0]));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[2]));
	struct disk_image img;
	/* Both sync and deferred IO modes now run the full undo-journaled
	 * live-world checkpoint cleanly. */
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: the base checkpoint commits");
	guest_card(cx, cz, &img);
	check(guest_old_image(&img), "setup: the card has the item on the pickup world's ground");

	/* The real pickup: the production update, the guest's own body.
	 * (late: released mid-travel by its case instead.) */
	ground->data.item.pickup_delay = late ? 1000000 : 0;
	unsigned ticks = 0;
	if(!late) {
	for(; ticks < 200 && inventory_count_of(picker) == 0; ticks++)
		guest_tick(s);
	for(int t = 0; t < 4; t++)
		guest_tick(s);
	printf("     pickup after %u ticks: guest inventory %u host inventory %u\n",
		   ticks, inventory_count_of(g), inventory_count_of(&s->player));
	check(inventory_count_of(picker) == 1 && inventory_count_of(other) == 0,
		  dst ? "the host picked the item up" : "the guest picked the item up");
	}
	if(failures)
		return harness_result("test_checkpoint_order", which);

	struct server_rpc leave = {.type = SRPC_LOCAL_GUEST,
		.payload.local_guest = {.ticket = s->guest_ticket,
			.action = LOCAL_GUEST_LEAVE, .owner = 1,
			.generation = s->guest_generation}};
	bool released = false; /* the session no longer holds a world */
	if(!strcmp(which, "guest_leave")) {
		check(svin_rpc_send_from(guest_source(s), &leave), "the Leave RPC is queued");
		drain_server(s);
		check(!s->guest_actor, "the real Leave committed and released the guest");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), "Leave, cut: the item is exactly once (guest inventory)");
	} else if(!strcmp(which, "guest_leave_cut")) {
		server_local_test_ckpt_fault(4); /* after level.dat, journal not removed */
		check(svin_rpc_send_from(guest_source(s), &leave), "the Leave RPC is queued");
		drain_server(s);
		server_local_test_ckpt_fault(0);
		guest_card(cx, cz, &img);
		check(guest_new_image(&img),
			  "cut inside Leave after level.dat: the new image is whole");
	} else if(!strcmp(which, "guest_unload")) {
		released = guest_send_unload(s);
		check(released && !s->guest_actor, "the real Save and quit committed");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), "Save and quit: the item is exactly once (guest inventory)");
	} else if(!strcmp(which, "guest_unload_fail")) {
		level_archive_test_flush_fault(1);
		check(!guest_send_unload(s) && s->guest_actor,
			  "Save and quit is refused when level.dat cannot be written");
		level_archive_test_flush_fault(0);
		guest_card(cx, cz, &img);
		check(guest_old_image(&img), "refused Save and quit: the old image is whole");
		released = guest_send_unload(s);
		check(released, "the retry commits");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), "retry: the item is exactly once (guest inventory)");
	} else if(!strcmp(which, "guest_unload_cut")) {
		server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
		check(!guest_send_unload(s), "Save and quit is cut before level.dat");
		server_local_test_ckpt_fault(0);
		check(journal_exists_in(split_path), "the cut leaves the journal on the card");
		guest_card(cx, cz, &img);
		check(guest_old_image(&img), "cut Save and quit, load: the old image is whole");
	} else if(deferred) {
		/* C80 with deferred IO unlocked: the guest's portal latch opens the
		 * real transfer and commits cleanly with the undo journal active. */
		check(region_archive_deferred_io_enabled(), "setup: deferred save IO is on");
		g->in_portal = true;
		g->time_in_portal = 0.999F;
		g->time_until_portal = 0;
		server_local_guest_portal_tick(s);
		bool latched = !g->portal_travel_requested && g->time_until_portal > 0;
		check(latched && server_transfer_active(s),
			  "deferred IO: portal latch opened the guest transfer");
		for(unsigned i = 0; i < 600 && server_transfer_active(s); i++)
			guest_tick(s);
		check(!server_transfer_active(s) && g->dimension == WORLD_DIM_NETHER
				  && server_local_world_of(s, g) != &s->worlds[0],
			  "deferred IO: guest transfer committed to the Nether");
		check(inventory_count_of(g) == 1 && inventory_count_of(&s->player) == 0,
			  "the item is exactly once in play (guest inventory)");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img),
			  "deferred IO travel commit: item is exactly once on disk (guest inventory)");
	} else if(!strcmp(which, "guest_travel") || rev) {
		/* C80 (Sol R90 P1 a): the guest's own travel commit, cut right after
		 * it. Before the fix it saved the guest's LIVE inventory into
		 * level.dat without the chunk the stack was picked up from. */
		enum world_dim to = rev ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
		check(guest_travel(s, g, to) == SERVER_TRANSFER_COMMITTED
				  && g->dimension == to,
			  "the guest's travel committed");
		if(s_notice_mode) {
			/* TRAVEL-FIX: destination checkpoint AND guest commit checkpoint
			 * each run under their own loading notice; nothing reaches the
			 * card outside one. */
			check(s_notice_on_ops > 0 && s_notice_off_ops == 0,
				  "notice: every card mutation of the travel ran under the loading notice");
			/* rev: nobody stands in the destination, whose chunk-only step
			 * may have nothing to write; the commit always writes. */
			check(rev ? s_notice_tokens >= 1 : s_notice_tokens == 2,
				  "notice: the destination and the commit checkpoint each had a notice");
			check(portal_notice_active() == 0, "notice: cleared after the commit");
		}
		guest_card(cx, cz, &img);
		check(guest_new_image(&img),
			  "travel commit, cut: the item is exactly once (guest inventory)");
	} else if(!strcmp(which, "guest_travel_cut")) {
		/* C84: the host stands in the destination, so the destination step is
		 * a journaled checkpoint too; the fault is armed after it, for the
		 * COMMIT's own checkpoint. */
		s_travel_stop_prepared = true;
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		s_travel_stop_prepared = false;
		server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
		st = guest_travel_finish(s);
		server_local_test_ckpt_fault(0);
		printf("     after the cut: journal on card %d, guest dim %d\n",
			   journal_exists_in(split_path), (int)g->dimension);
		check(st == SERVER_TRANSFER_ROLLED_BACK
				  && journal_exists_in(split_path),
			  "the travel commit is cut before level.dat: journal on the card");
		if(s_notice_mode) {
			check(s_notice_on_ops > 0 && s_notice_off_ops == 0 && s_notice_tokens == 1,
				  "notice: the cut commit checkpoint ran under one loading notice");
			check(portal_notice_active() == 0, "notice: cleared after the cut commit");
		}
		guest_card(cx, cz, &img);
		/* C84: the image the load restores is the one the destination step
		 * committed -- the pickup saved whole, the guest still in the Nether. */
		check(guest_new_image(&img),
			  "cut travel, load: the destination step's image is whole");
	} else if(!strcmp(which, "guest_travel_fail")) {
		/* C84: as guest_travel_cut, the fault is for the COMMIT's level.dat. */
		s_travel_stop_prepared = true;
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		s_travel_stop_prepared = false;
		level_archive_test_flush_fault(1);
		st = guest_travel_finish(s);
		level_archive_test_flush_fault(0);
		check(st == SERVER_TRANSFER_ROLLED_BACK && g->dimension == WORLD_DIM_NETHER,
			  "the travel rolls back when level.dat cannot be written");
		if(s_notice_mode) {
			check(s_notice_on_ops > 0 && s_notice_off_ops == 0 && s_notice_tokens == 1,
				  "notice: the refused commit checkpoint ran under one loading notice");
			check(portal_notice_active() == 0, "notice: cleared after the refused commit");
		}
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), /* C84: as guest_travel_cut */
			  "refused travel: the destination step's image is whole");
		st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		check(st == SERVER_TRANSFER_COMMITTED && g->dimension == WORLD_DIM_OVERWORLD,
			  "the retried travel commits");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), "retry, cut: the item is exactly once (guest inventory)");
	} else if(defer) {
		/* C84 with deferred IO unlocked: a power cut inside the destination
		 * step's undo-journaled checkpoint (chunks durable, level.dat not
		 * written) rolls back and restores the old image with zero item loss. */
		check(region_archive_deferred_io_enabled(), "setup: deferred save IO is on");
		server_local_test_ckpt_fault(3);
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		server_local_test_ckpt_fault(0);
		check(st == SERVER_TRANSFER_ROLLED_BACK && g->dimension == WORLD_DIM_NETHER
				  && journal_exists_in(split_path),
			  "deferred IO destination cut: rolled back with undo journal on card");
		guest_card(cx, cz, &img);
		check(img.ground + img.guest_inv + img.host_inv == 1 && !img.journal_left,
			  "deferred IO destination cut: item is exactly once after recovery");
		check(guest_old_image(&img),
			  "deferred IO destination cut: old image restored whole");
	} else if(!strcmp(which, "guest_travel_dst_step_cut")
			  || !strcmp(which, "guest_travel_dst_step_cut4")) {
		/* C84: a cut INSIDE the destination step's journaled checkpoint.
		 * 3 = chunks durable, level.dat not written (the load restores the
		 * old image); 4 = after level.dat, journal not removed (new image). */
		const bool after_level = which[strlen(which) - 1] == '4';
		server_local_test_ckpt_fault(after_level ? 4 : 3);
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		server_local_test_ckpt_fault(0);
		printf("     after the cut: journal on card %d, guest dim %d\n",
			   journal_exists_in(split_path), (int)g->dimension);
		check(st == SERVER_TRANSFER_ROLLED_BACK && g->dimension == WORLD_DIM_NETHER
				  && journal_exists_in(split_path),
			  "the destination checkpoint is cut: the travel rolls back, journal on the card");
		guest_card(cx, cz, &img);
		check(img.ground + img.guest_inv + img.host_inv == 1 && !img.journal_left,
			  "cut inside the destination checkpoint: the item is exactly once");
		if(after_level)
			check(img.ground == 0 && img.host_inv == 1,
				  "cut after level.dat: the new image is whole (host inventory)");
		else
			check(guest_old_image(&img),
				  "cut before level.dat, load: the old image is whole");
	} else if(move_case) {
		/* C83-LAND (Sol R121 P1 / R124 integration condition): the combined
		 * ENTITY-ONLY sweep/cut case for C83's sweep pause and PICKUP-CHUNK's
		 * entry mark. The host's saved stack lies in Overworld chunk A; the
		 * guest travels Nether -> Overworld and waits in CAPACITY after its
		 * destination checkpoint (which rewrote the chunks around the
		 * landing; A has unsaved changes again by the arm). A sweep is
		 * already running; the stack then moves from A into B, a clean chunk
		 * saved or loaded < 600 ticks ago (no block edit, no pickup): B is
		 * flagged on entry but not entity-due yet. Cut points:
		 *  c1  under the open travel, after the sweep had time to run
		 *      (without the pause: A is written empty, B is not due = LOSS)
		 *  _move          c2: a cut inside the travel commit before level.dat
		 *      (the journal restores the card as the commit found it: without
		 *      the pause that is the LOSS of c1)
		 *  _move_timeout  the client never answers: the travel rolls back with
		 *      no commit checkpoint (> 600 ticks: B is due; checked); c2 right after the
		 *      rollback, c3 after the paused sweep resumed and finished
		 *      (without B's entry mark: A rewritten empty, B skipped = LOSS). */
		const bool timeout = !strcmp(which, "guest_travel_autosave_move_timeout");
		if(!timeout && strcmp(which, "guest_travel_autosave_move") != 0) {
			fprintf(stderr, "unknown case %s\n", which);
			return 2;
		}
		struct server_world* ow = &s->worlds[0];
		struct server_chunk* ac = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(cx, cz));
		check(ow->dimension == WORLD_DIM_OVERWORLD && ac,
			  "setup: A is a resident Overworld chunk");
		if(failures)
			return harness_result("test_checkpoint_order", which);
		/* No interval falls due in this case: only the sweep armed below runs
		 * (an interval would re-arm and its mark pass would flag B). */
		s->autosave_ticks = 100000;
		s->autosave_timer = 0;
		/* The client never takes the capacity RESERVE (a full inbox): the
		 * travel waits in CAPACITY until it is released below. */
		server_transfer_test_refuse_capacity_sends(100000);
		s_travel_stop_prepared = true;
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		s_travel_stop_prepared = false;
		ac = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(cx, cz));
		assert(ac);
		const uint64_t now0 = s->world_time;
		/* B: the nearest resident chunk that is clean, unflagged, holds no
		 * entity and is not entity-due yet (saved or loaded < 600 ticks ago;
		 * the same filter on every tree, whatever flagged other chunks). */
		w_coord_t bx = cx, bz = cz;
		struct server_chunk* bc = NULL;
		{
			int best = 1 << 30;
			for(int dz = -3; dz <= 3; dz++)
				for(int dx = -3; dx <= 3; dx++) {
					struct server_chunk* q = dict_server_chunks_get(ow->chunks,
						S_CHUNK_ID(cx + dx, cz + dz));
					if((!dx && !dz) || !q || q->modified || q->has_entities
					   || q->persisted_entities_nonempty
					   || now0 >= server_chunk_last_save_time(q)
									  + SERVER_CHUNK_ENTITY_SAVE_TICKS
					   || dx * dx + dz * dz >= best)
						continue;
					best = dx * dx + dz * dz;
					bx = cx + dx;
					bz = cz + dz;
					bc = q;
				}
		}
		check(bc != NULL, "setup: a clean chunk B, not entity-due yet");
		if(failures)
			return harness_result("test_checkpoint_order", which);
		printf("     travel in state %d at world time %llu; A (%d,%d) flagged %d saved "
			   "%llu, B (%d,%d) flagged %d saved %llu\n", (int)st,
			   (unsigned long long)now0, (int)cx, (int)cz, (int)ac->has_entities,
			   (unsigned long long)server_chunk_last_save_time(ac), (int)bx, (int)bz,
			   (int)bc->has_entities,
			   (unsigned long long)server_chunk_last_save_time(bc));
		check(st == SERVER_TRANSFER_CAPACITY,
			  "setup: the travel waits in CAPACITY after its destination checkpoint");
		check(!bc->has_entities
				  && now0 < server_chunk_last_save_time(bc) + SERVER_CHUNK_ENTITY_SAVE_TICKS,
			  "setup: B is clean, unflagged, not entity-due before 600 ticks");
		uint32_t a_crc0 = 0;
		bool a_on = false, b_on = false;
		guest_card(cx, cz, &img);
		unsigned a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, cx, cz,
											&a_on, &a_crc0);
		unsigned b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, bx, bz,
											&b_on, NULL);
		check(a_items == 1 && b_items == 0 && img.host_inv == 0 && img.guest_inv == 0
				  && !img.journal_left,
			  "setup: the card holds the stack once, in A");
		if(failures)
			return harness_result("test_checkpoint_order", which);
		/* A sweep already running (an interval that fired just before the
		 * travel opened), long enough: 12 other resident chunks are dirty. */
		unsigned dirty = 0;
		dict_server_chunks_it_t it;
		for(dict_server_chunks_it(it, ow->chunks);
			!dict_server_chunks_end_p(it) && dirty < 12; dict_server_chunks_next(it)) {
			int64_t id = dict_server_chunks_ref(it)->key;
			if(id == S_CHUNK_ID(cx, cz) || id == S_CHUNK_ID(bx, bz))
				continue;
			dict_server_chunks_ref(it)->value.modified = true;
			dirty++;
		}
		s->autosave_sweep = true;
		printf("     at the arm: A modified %d, B modified %d\n", (int)ac->modified,
			   (int)bc->modified);
		/* The stack moves from A into B: entity only, no block edit. */
		ground->teleport(ground, (vec3) {(float)(bx * 16 + 8.5), ground->pos[1],
										 (float)(bz * 16 + 8.5)});
		glm_vec3_zero(ground->vel);
		/* the sweep's time (13+ chunks, one per tick) + the 40-tick batch */
		for(unsigned t = 0; t < 160; t++)
			guest_tick(s);
		st = server_transfer_state_of(s, s_travel_id);
		bc = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(bx, bz));
		ac = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(cx, cz));
		printf("     160 ticks after the move: transfer state %d, sweep %d, B flagged %d, "
			   "A modified %d\n", (int)st, (int)s->autosave_sweep,
			   bc ? (int)bc->has_entities : -1, ac ? (int)ac->modified : -1);
		check(st == SERVER_TRANSFER_CAPACITY, "setup: the travel is still open");
		check(count_items(s) == 1, "in play the stack is once (on the ground)");
		/* c1: a cut under the open travel */
		guest_card(cx, cz, &img);
		a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, cx, cz, NULL, NULL);
		b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, bx, bz, NULL, NULL);
		printf("     c1 card: A %u B %u, host %u guest %u\n", a_items, b_items,
			   img.host_inv, img.guest_inv);
		check(a_items + b_items + img.host_inv + img.guest_inv == 1 && !img.journal_left,
			  "c1, cut under the open travel (paused sweep): the stack is exactly once");
		if(!timeout) {
			server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
			server_transfer_test_refuse_capacity_sends(0);
			st = guest_travel_finish(s);
			server_local_test_ckpt_fault(0);
			printf("     travel decided: %s, journal on card %d, guest dim %d\n",
				   st == SERVER_TRANSFER_COMMITTED ? "COMMITTED"
				   : st == SERVER_TRANSFER_ROLLED_BACK ? "ROLLED BACK" : "undecided",
				   journal_exists_in(split_path), (int)g->dimension);
			check(st == SERVER_TRANSFER_ROLLED_BACK && journal_exists_in(split_path),
				  "the travel commit is cut before level.dat: journal on the card");
			/* c2: the load restores the card as the commit found it */
			guest_card(cx, cz, &img);
			a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, cx, cz, NULL,
									   NULL);
			b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, bx, bz, NULL,
									   NULL);
			printf("     c2 card: A %u B %u, host %u guest %u\n", a_items, b_items,
				   img.host_inv, img.guest_inv);
			check(a_items + b_items + img.host_inv + img.guest_inv == 1
					  && !img.journal_left,
				  "c2, cut inside the travel commit: the stack is exactly once");
			for(unsigned t = 0; t < 4000 && server_transfer_active(s); t++)
				guest_tick(s);
			check(!server_transfer_active(s), "the cut travel closes");
		} else {
			unsigned open_ticks = 0;
			for(; open_ticks < 2000
				&& server_transfer_state_of(s, s_travel_id) == SERVER_TRANSFER_CAPACITY;
				open_ticks++)
				guest_tick(s);
			server_transfer_test_refuse_capacity_sends(0);
			st = server_transfer_state_of(s, s_travel_id);
			ac = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(cx, cz));
			printf("     after %u more ticks: transfer state %d, %llu ticks after the "
				   "destination checkpoint, A due %d, sweep %d\n", open_ticks, (int)st,
				   (unsigned long long)(s->world_time - now0),
				   ac ? (int)server_chunk_entity_save_due(ac, s->world_time) : -1,
				   (int)s->autosave_sweep);
			check(st == SERVER_TRANSFER_ROLLED_BACK || st == SERVER_TRANSFER_RESTORING,
				  "the client never answers: the travel rolls back (no commit)");
			bc = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(bx, bz));
			check(bc && s->world_time >= server_chunk_last_save_time(bc)
							  + SERVER_CHUNK_ENTITY_SAVE_TICKS,
				  "setup: at the rollback B is past its 600-tick window");
			/* c2: a cut right after the rollback decision */
			guest_card(cx, cz, &img);
			a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, cx, cz, NULL,
									   NULL);
			b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, bx, bz, NULL,
									   NULL);
			printf("     c2 card: A %u B %u, host %u guest %u\n", a_items, b_items,
				   img.host_inv, img.guest_inv);
			check(a_items + b_items + img.host_inv + img.guest_inv == 1
					  && !img.journal_left,
				  "c2, cut after the rollback: the stack is exactly once");
			unsigned sw = 0;
			for(; sw < 4000 && (server_transfer_active(s) || s->autosave_sweep); sw++)
				guest_tick(s);
			for(int k = 0; k < 60; k++) /* the 40-tick save batch publishes */
				guest_tick(s);
			assert(level_archive_save(&s->level));
			printf("     closed and swept after %u more ticks\n", sw);
			check(!server_transfer_active(s) && !s->autosave_sweep,
				  "the rollback closed; the paused sweep resumed and finished");
			/* c3: a cut after the resumed sweep */
			uint32_t a_crc1 = 0;
			guest_card(cx, cz, &img);
			a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, cx, cz, NULL,
									   &a_crc1);
			b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD, bx, bz, &b_on,
									   NULL);
			printf("     c3 card: A %s %u, B %s %u, host %u guest %u\n",
				   a_crc1 != a_crc0 ? "rewritten" : "old", a_items,
				   b_on ? "present" : "absent", b_items, img.host_inv, img.guest_inv);
			check(a_crc1 != a_crc0 && a_items == 0,
				  "A was due again and the resumed sweep rewrote it empty");
			check(a_items + b_items + img.host_inv + img.guest_inv == 1 && b_items == 1
					  && !img.journal_left,
				  "c3, cut after the resumed sweep: the stack is exactly once (in B)");
		}
	} else if(!strncmp(which, "guest_travel_autosave", 21)) {
		/* C83: the guest's travel back to the Overworld stops right after its
		 * destination checkpoint (CAPACITY / LANDING / COMMIT_READY), then:
		 *  guest_travel_autosave  (Sol R97 P1 #2) the interval falls due:
		 *    deferred; the commit is cut before level.dat: item once; the
		 *    autosave runs once the rolled-back travel closes
		 *  _commit  the same, the travel commits, the autosave runs after it
		 *  _cap     (Sol R117 P1 a) the interval has been held to the cap: the
		 *    stuck travel is rolled back FIRST, then the autosave runs; no
		 *    travel commit (or cut inside one) can follow; in play the item is
		 *    once (the card after an ordinary autosave is printed, not graded)
		 *  _sweep   (Sol R117 P1 b) a sweep is already running when the host
		 *    picks a saved stack up under the open travel: paused, so a cut
		 *    now or inside the commit keeps the stack once */
		const bool commit = !strcmp(which, "guest_travel_autosave_commit");
		const bool stuck = !strcmp(which, "guest_travel_autosave_cap_stuck");
		const bool cap = !strcmp(which, "guest_travel_autosave_cap") || stuck;
		/* This fixture runs with autosave off (0); production: 30 s (600
		 * ticks, server_local.c default; main.c sim.autosave_seconds). */
		s->autosave_ticks = 600;
		s->autosave_timer = 0;
		/* cap / sweep: the transport refuses the capacity RESERVE 200 times,
		 * so the travel waits in CAPACITY (a slow client; bounded by
		 * SERVER_TRANSFER_CLIENT_WAIT_TICKS = 600) */
		/* C83-LAND: all cases. Without the hold the travel sometimes stopped
		 * in COMMIT_READY (landing already ready, async loads) and committed
		 * on the due tick itself: "setup: the travel is still open after the
		 * due tick" failed (stopped in transfer state 7, timer 0/600). */
		server_transfer_test_refuse_capacity_sends(200);
		s_travel_stop_prepared = true;
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		s_travel_stop_prepared = false;
		printf("     stopped in transfer state %d\n", (int)st);
		check(st == SERVER_TRANSFER_CAPACITY || st == SERVER_TRANSFER_LANDING
				  || st == SERVER_TRANSFER_COMMIT_READY,
			  "setup: the travel is past its destination checkpoint, not committed");
		if(cap) {
			server_local_test_ckpt_fault(3); /* a cut inside any travel commit */
			/* ROLLBACK-RESTORE-STUCK: the rollback's source ring never reloads */
			if(stuck)
				server_transfer_test_fail_restore(
					SERVER_TRANSFER_RESTORE_FAIL_SOURCE_LOAD, ~0u);
			s->autosave_timer = s->autosave_ticks + 6000u - 1u; /* the cap */
			guest_tick(s);
			st = server_transfer_state_of(s, s_travel_id);
			printf("     hold cap reached: transfer state %d, timer %u, guest dim %d "
				   "inventory %u\n", (int)st, (unsigned)s->autosave_timer,
				   (int)g->dimension, inventory_count_of(g));
			check(st == SERVER_TRANSFER_ROLLED_BACK || st == SERVER_TRANSFER_RESTORING,
				  "the hold expired: the stuck travel is rolled back first");
			check(s->autosave_timer == 0, "then the autosave runs (no starvation)");
			check(g->dimension == WORLD_DIM_NETHER && inventory_count_of(g) == 1,
				  "the guest stays in the Nether with the item");
			struct server_world* gw = server_local_world_of(s, g);
			struct server_chunk* pc = gw ? dict_server_chunks_get(gw->chunks,
				S_CHUNK_ID(cx, cz)) : NULL;
			printf("     pickup chunk (%d,%d) at expiry: resident %d modified %d\n",
				   (int)cx, (int)cz, pc != NULL, pc ? (int)pc->modified : -1);
			unsigned more = 0, peak_stall = 0;
			const unsigned budget = 4000u + (stuck
				? SERVER_TRANSFER_RESTORE_DEGRADE_TICKS
					+ SERVER_TRANSFER_RESTORE_TERMINAL_TICKS : 0u);
			for(; more < budget && (server_transfer_active(s) || s->autosave_sweep)
				&& !s->load_failure_terminal; more++) {
				guest_tick(s);
				if(s->transfer[1].restore_stall_ticks > peak_stall)
					peak_stall = s->transfer[1].restore_stall_ticks;
			}
			server_transfer_test_fail_restore(SERVER_TRANSFER_RESTORE_FAIL_SOURCE_LOAD, 0);
			server_local_test_ckpt_fault(0);
			if(stuck) {
				printf("     stuck restore: peak stall %u, restore radius %u, terminal %d\n",
					   peak_stall, (unsigned)s->transfer[1].restore_radius,
					   (int)s->load_failure_terminal);
				check(peak_stall >= SERVER_TRANSFER_RESTORE_DEGRADE_TICKS
						  && s->transfer[1].restore_radius == 1
						  && !s->load_failure_terminal,
					  "stuck restore: the never-reloading ring is released by Tier A "
					  "(radius 1, play continues)");
			}
			server_transfer_test_refuse_capacity_sends(0);
			st = server_transfer_state_of(s, s_travel_id);
			printf("     after %u more ticks: transfer active %d state %d, sweep %d, "
				   "journal on card %d\n", more, (int)server_transfer_active(s),
				   (int)st, (int)s->autosave_sweep, journal_exists_in(split_path));
			check(!server_transfer_active(s) && !s->autosave_sweep
					  && st != SERVER_TRANSFER_COMMITTED,
				  "the rollback closed, no commit, the autosave sweep finished");
			/* stuck: payload mode joins the host's view (no CAPACITY hold), so
			 * the travel waits in COMMIT_READY and the due tick runs its commit,
			 * cut by fault 3: that cut's own undo journal is on the card, and
			 * its rollback is the RESTORING that never reloads */
			if(!stuck)
				check(!journal_exists_in(split_path),
					  "no travel checkpoint (nor a cut inside one) ran after the expiry");
			check(count_items(s) + inventory_count_of(g) == 1,
				  "in play the item is exactly once (guest inventory, no ground stack)");
			gw = server_local_world_of(s, g);
			pc = gw ? dict_server_chunks_get(gw->chunks, S_CHUNK_ID(cx, cz)) : NULL;
			printf("     pickup chunk after the sweep: resident %d modified %d\n",
				   pc != NULL, pc ? (int)pc->modified : -1);
			/* NOT graded: what the ORDINARY autosave leaves on the card (its
			 * level.dat first, its chunk sweep after; Sol R117: a separate
			 * data-safety card). This card's claim is only that no travel
			 * checkpoint (journal baseline) follows the expired hold. */
			guest_card(cx, cz, &img);
			printf("     (ordinary autosave class, not graded here) card after the "
				   "expired hold's autosave: ground %u + guest %u + host %u\n",
				   img.ground, img.guest_inv, img.host_inv);
			if(stuck)
				check(img.ground + img.guest_inv + img.host_inv == 1 && !img.journal_left,
					  "stuck restore: after autosave and sweep the card holds the item once");
		} else {
			if(late) {
				/* An autosave interval fired just before the travel opened and
				 * its sweep is still running (armed here: nothing saved this
				 * epoch yet). The host picks the saved stack up now. */
				s->autosave_sweep = true;
				ground->data.item.pickup_delay = 0;
				unsigned pt = 0;
				for(; pt < 40 && inventory_count_of(&s->player) == 0; pt++)
					guest_tick(s);
				/* give a running sweep the time to reach that chunk */
				for(unsigned t = 0; t < 100 && s->autosave_sweep; t++)
					guest_tick(s);
				st = server_transfer_state_of(s, s_travel_id);
				printf("     host pickup after %u ticks: host %u guest %u, transfer "
					   "state %d, sweep %d\n", pt, inventory_count_of(&s->player),
					   inventory_count_of(g), (int)st, (int)s->autosave_sweep);
				check(inventory_count_of(&s->player) == 1 && inventory_count_of(g) == 0
						  && (st == SERVER_TRANSFER_CAPACITY
							  || st == SERVER_TRANSFER_LANDING
							  || st == SERVER_TRANSFER_COMMIT_READY),
					  "setup: the host picked the stack up while the travel is open");
				guest_card(cx, cz, &img);
				check(img.ground + img.guest_inv + img.host_inv == 1,
					  "cut under the open travel: the item is exactly once");
				check(s->autosave_sweep, "the running sweep is paused while the travel is open");
			}
			long len0 = 0, len1 = 0;
			uint32_t crc0 = 0, crc1 = 0;
			level_dat_sig(split_path, &len0, &crc0);
			s->autosave_timer = s->autosave_ticks - 1; /* due on the next tick */
			guest_tick(s);
			level_dat_sig(split_path, &len1, &crc1);
			const bool open_after = server_transfer_active(s);
			printf("     autosave due during the travel: transfer open %d, timer %u/%u, "
				   "level.dat %ld/%08x -> %ld/%08x\n",
				   (int)open_after, (unsigned)s->autosave_timer,
				   (unsigned)s->autosave_ticks, len0, (unsigned)crc0, len1,
				   (unsigned)crc1);
			check(open_after, "setup: the travel is still open after the due tick");
			check(s->autosave_timer >= s->autosave_ticks && len0 == len1 && crc0 == crc1,
				  "the due autosave is deferred while the travel is open (level.dat unchanged)");
			if(!commit)
				server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
			/* due and held right before the travel is decided */
			const bool held_before = s->autosave_timer >= s->autosave_ticks;
			for(unsigned i = 0; i < 4000; i++) {
				st = server_transfer_state_of(s, s_travel_id);
				if(st == SERVER_TRANSFER_COMMITTED || st == SERVER_TRANSFER_ROLLED_BACK)
					break;
				guest_tick(s);
			}
			server_local_test_ckpt_fault(0);
			server_transfer_test_refuse_capacity_sends(0);
			printf("     travel decided: %s, journal on card %d, guest dim %d\n",
				   st == SERVER_TRANSFER_COMMITTED ? "COMMITTED"
				   : st == SERVER_TRANSFER_ROLLED_BACK ? "ROLLED BACK" : "undecided",
				   journal_exists_in(split_path), (int)g->dimension);
			guest_card(cx, cz, &img);
			if(commit) {
				check(st == SERVER_TRANSFER_COMMITTED && g->dimension == WORLD_DIM_OVERWORLD,
					  "the travel commits");
				check(guest_new_image(&img),
					  "travel commit, cut: the item is exactly once (guest inventory)");
			} else {
				check(st == SERVER_TRANSFER_ROLLED_BACK && journal_exists_in(split_path),
					  "the travel commit is cut before level.dat: journal on the card");
				check(img.ground + img.guest_inv + img.host_inv == 1,
					  "autosave + cut inside the commit: the item is exactly once");
				/* C83-LAND: C84's destination step is a journaled checkpoint
				 * that already wrote the guest's pickup (as guest_travel_cut),
				 * so the cut commit restores that image; _sweep's host pickup
				 * comes after it, so its card keeps the old image. */
				if(late)
					check(guest_old_image(&img), "cut travel, load: the old image is whole");
				else
					check(guest_new_image(&img),
						  "cut travel, load: the destination step's image is whole");
			}
			/* The autosave resumes once no transaction is open (after the commit,
			 * or once the rollback has finished restoring the source). */
			unsigned close_ticks = 0;
			for(; close_ticks < 4000 && server_transfer_active(s); close_ticks++)
				guest_tick(s);
			const uint32_t timer_closed = s->autosave_timer;
			guest_tick(s);
			printf("     transfer closed after %u more ticks; timer %u -> %u, sweep %d\n",
				   close_ticks, (unsigned)timer_closed, (unsigned)s->autosave_timer,
				   (int)s->autosave_sweep);
			check(!server_transfer_active(s), "the transaction closes");
			/* held (timer >= interval) up to the decision, reset now: the deferred
			 * autosave ran on the first tick with no open transaction */
			check(held_before && s->autosave_timer < s->autosave_ticks,
				  commit ? "the autosave runs after the travel commits"
						 : "the deferred autosave runs once the aborted travel closes");
			if(late) {
				unsigned sw = 0;
				for(; sw < 4000 && s->autosave_sweep; sw++)
					guest_tick(s);
				printf("     sweep finished after %u more ticks\n", sw);
				check(!s->autosave_sweep, "the paused sweep resumes and finishes");
			}
		}
	} else if(dst) {
		/* C84 (C80 audit): server_transfer.c:2267 wrote the destination's
		 * chunks (the host's world, the stack gone from its ground) without
		 * level.dat (the host's inventory); a cut before the commit lost it.
		 * The destination step is now the journaled live-world checkpoint. */
		s_travel_stop_prepared = true;
		enum server_transfer_state st = guest_travel(s, g, WORLD_DIM_OVERWORLD);
		s_travel_stop_prepared = false;
		printf("     stopped in transfer state %d (after the destination checkpoint)\n",
			   (int)st);
		check(st == SERVER_TRANSFER_CAPACITY || st == SERVER_TRANSFER_LANDING
				  || st == SERVER_TRANSFER_COMMIT_READY,
			  "the travel reached the state after the destination checkpoint");
		guest_card(cx, cz, &img);
		check(img.ground + img.guest_inv + img.host_inv == 1 && !img.journal_left,
			  "cut after the destination checkpoint: the item is exactly once");
		check(img.ground == 0 && img.host_inv == 1 && img.guest_inv == 0,
			  "... in the host's saved inventory, with the chunks it left");
		/* finish the transaction so the teardown sees no active transfer */
		st = guest_travel_finish(s);
		check(st == SERVER_TRANSFER_COMMITTED, "the travel then commits");
		guest_card(cx, cz, &img);
		check(img.ground == 0 && img.host_inv == 1 && img.guest_inv == 0
				  && !img.journal_left,
			  "travel commit, cut: the item is still exactly once");
	} else if(!strcmp(which, "guest_portal") || !strcmp(which, "guest_death")) {
		check(server_local_test_checkpoint_live_world(s, which + 6),
			  "the checkpoint kind commits");
		guest_card(cx, cz, &img);
		check(guest_new_image(&img), "that kind, cut: the item is exactly once (guest inventory)");
	} else {
		fprintf(stderr, "unknown case %s\n", which);
		return 2;
	}
	test_fixture_rm_rf(s_guest_cut);
	guest_options_done();
	if(released)
		test_fixture_dir_cleanup(split_path); /* nothing is held any more */
	else
		teardown(s);
	return harness_result("test_checkpoint_order", which);
}

/* ---- CKPT-DEATH: the host's Nether death save with a guest attached ------- */
/* split_fixture + admitted_fixture (support/, the same real admission) with
 * ONE difference: the routed world (slot 0) is the Nether and the host stands
 * in it -- what a solo portal trip, or loading a save made in the Nether,
 * leaves before the guest joins. (The legacy portal itself is not run here.)
 * guest == false (death_solo, death_prepare_cut): the same world and host,
 * split screen never enabled, no guest. */
static struct server_local* nether_admitted_fixture(bool guest) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset.dimension = WORLD_DIM_NETHER});
	test_fixture_dir("test_ckpt_death", split_path, sizeof(split_path));
	MKDIR(split_path);
	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	string_t path;
	string_init_set_str(path, split_path);
	assert(level_archive_create_new(&s->level, path, 12345, (vec3) {0, 4, 0}));
	/* Slot 0, the routed world, named explicitly: here it is the Nether. */
	assert(server_world_create_with_populate_scratch(
		&s->worlds[0], path, WORLD_DIM_NETHER, 12345, true,
		s->world_populate_scratch));
	string_clear(path);
	s->worlds[0].local = s;
	s->worlds[0].session = s;
	s->player.has_pos = true;
	s->player.finished_loading = false;
	s->player.x = s->player.z = 0.5;
	s->player.y = 4.0 + PLAYER_EYE_HEIGHT;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->player.dimension = WORLD_DIM_NETHER;
	/* The world spawn is far from the portal, in a region the guest's
	 * Overworld does not hold open: while the routed world is the Nether the
	 * respawn plan reads the spawn column from the archive, and on this PC
	 * build that read is refused for a region a live world has open (the
	 * Respawn press then answers RETRY and no death save runs at all). */
	s->player.spawn_x = 2000;
	s->player.spawn_y = 4;
	s->player.spawn_z = 2000;
	s->autosave_ticks = 0;
	s->far_view_distance = MAX_VIEW_DISTANCE + 1;
	b1_bind_client_world(&s->worlds[0]);
	s->paused = true;
	s->split_view_radius = 4;
	stream_to_marker(s);
	acknowledge(s);
	s->thread_started = true;
	if(!guest) {
		assert(s->player.has_pos && s->player.finished_loading && !s->guest_actor);
		return s;
	}
	enable_split(s);
	guest_attach(s);
	guest_body_home(s);
	struct client_session* guest_client = &gstate.players[1];
	assert(client_session_request_local_gameplay(guest_client));
	pump_handshake(s);
	assert(s->guest_gameplay && guest_client->local_gameplay_ready);
	assert(s->guest_actor && s->guest_actor->finished_loading);
	assert(s->player.has_pos && s->player.finished_loading);
	return s;
}
static unsigned region_items(const char* root, enum world_dim dim, w_coord_t cx,
							 w_coord_t cz) {
	unsigned n = 0;
	for(int dx = -1; dx <= 1; dx++)
		for(int dz = -1; dz <= 1; dz++) {
			w_coord_t x = cx + dx, z = cz + dz;
			if(CHUNK_REGION_COORD(x) == CHUNK_REGION_COORD(cx)
			   && CHUNK_REGION_COORD(z) == CHUNK_REGION_COORD(cz))
				n += disk_chunk_items(root, dim, x, z, NULL, NULL);
		}
	return n;
}
/* CKPT-DEATH-DAMAGED r2 (Sol R128 P1): an imported player record of more
 * than 256 bytes (nbt_record 255, its bytes retained) is SAVABLE while its
 * slot is unchanged: written back verbatim. Its tag.display.Name is 300 'K'. */
#define OVERSIZE_NAME_LEN 300
static nbt_node* oversize_record(uint8_t disk_slot) {
	static const uint8_t head[] = {
		0x0A, 0x00, 0x00,
		0x01, 0x00, 0x04, 'S', 'l', 'o', 't', 0x00, /* [10] = Slot */
		0x02, 0x00, 0x02, 'i', 'd', 0x01, 0x04, /* 260 apple */
		0x01, 0x00, 0x05, 'C', 'o', 'u', 'n', 't', 0x02,
		0x02, 0x00, 0x06, 'D', 'a', 'm', 'a', 'g', 'e', 0x00, 0x00,
		0x0A, 0x00, 0x03, 't', 'a', 'g',
		0x0A, 0x00, 0x07, 'd', 'i', 's', 'p', 'l', 'a', 'y',
		0x08, 0x00, 0x04, 'N', 'a', 'm', 'e',
		(uint8_t)(OVERSIZE_NAME_LEN >> 8), (uint8_t)(OVERSIZE_NAME_LEN & 0xFF),
	};
	uint8_t raw[sizeof(head) + OVERSIZE_NAME_LEN + 3];
	memcpy(raw, head, sizeof(head));
	raw[10] = disk_slot;
	memset(raw + sizeof(head), 'K', OVERSIZE_NAME_LEN);
	memset(raw + sizeof(head) + OVERSIZE_NAME_LEN, 0, 3); /* display, tag, root */
	nbt_node* n = nbt_parse(raw, sizeof(raw));
	assert(n);
	return n;
}
static bool oversize_record_in(nbt_node* list) {
	if(!list)
		return false;
	struct buffer b = nbt_dump_binary(list);
	bool found = false;
	for(size_t i = 0; b.data && i + OVERSIZE_NAME_LEN <= b.len && !found; i++) {
		size_t k = 0;
		while(k < OVERSIZE_NAME_LEN && ((const uint8_t*)b.data)[i + k] == 'K')
			k++;
		found = k == OVERSIZE_NAME_LEN;
	}
	buffer_free(&b);
	return found;
}
struct death_card {
	unsigned ground;			  /* cobblestone in the chunk records asked for */
	unsigned host_inv, guest_inv; /* cobblestone in level.dat */
	unsigned bread_host, bread_nether; /* the host's own stack: kept / dropped */
	unsigned diamond_host, diamond_nether; /* death_solo_damaged*: its stack */
	bool oversize_kept; /* _keep: the imported >256 B record, byte-exact */
	bool undo_was, undo_left;
};
/* The card right now (a power cut here), then what the world load does with
 * that image: undo an interrupted checkpoint first, then replay a PREPARED
 * death (server_local.c's load order). */
static void death_card(enum world_dim dim, w_coord_t cx, w_coord_t cz,
					   w_coord_t hx, w_coord_t hz, struct death_card* c) {
	memset(c, 0, sizeof(*c));
	test_fixture_rm_rf(s_guest_cut);
	powercut_snapshot_copy_tree(split_path, s_guest_cut);
	c->undo_was = journal_exists_in(s_guest_cut);
	string_t dir;
	string_init_set_str(dir, s_guest_cut);
	struct level_archive la;
	bool refused = false;
	bool opened = ckpt_undo_level_open(&la, dir, &refused);
	assert(opened && "the load-side undo must finish");
	bool replayed = death_drop_recover_if_needed(dir, &la);
	assert(replayed && "the load-side death replay must finish");
	c->undo_left = journal_exists_in(s_guest_cut);
	nbt_node* host = nbt_find_by_path(la.data, ".Data.Player.Inventory");
	nbt_node* guest = nbt_find_by_path(la.data, ".Data.CaveWiiGuest.Inventory");
	c->host_inv = nbt_list_stacks(host, false);
	c->guest_inv = nbt_list_stacks(guest, false);
	s_stack_id = ITEM_BREAD;
	c->bread_host = nbt_list_stacks(host, false);
	s_stack_id = ITEM_DIAMOND;
	c->diamond_host = nbt_list_stacks(host, false);
	c->oversize_kept = oversize_record_in(host);
	level_archive_discard(&la);
	string_clear(dir);
	c->diamond_nether = region_items(s_guest_cut, WORLD_DIM_NETHER, hx, hz);
	s_stack_id = ITEM_BREAD;
	c->bread_nether = region_items(s_guest_cut, WORLD_DIM_NETHER, hx, hz);
	s_stack_id = ITEM_ID;
	c->ground = region_items(s_guest_cut, dim, cx, cz);
	printf("     card: %s ground %u, guest inventory %u, host inventory %u; "
		   "host's bread: inventory %u, nether ground %u; undo journal %d -> %d\n",
		   dim == WORLD_DIM_NETHER ? "nether" : "overworld", c->ground,
		   c->guest_inv, c->host_inv, c->bread_host, c->bread_nether,
		   c->undo_was, c->undo_left);
	if(c->diamond_host || c->diamond_nether)
		printf("     card: unsavable stack (diamond): host inventory %u, nether ground %u\n",
			   c->diamond_host, c->diamond_nether);
}
static bool death_old_image(const struct death_card* c) {
	return c->ground == 1 && c->guest_inv == 0 && c->host_inv == 0
		&& !c->undo_left;
}
/* Whole, the item exactly once: which image depends on whether the Respawn
 * press already committed the pickup (it does while a guest is attached). */
static bool death_once_image(const struct death_card* c) {
	return c->ground + c->guest_inv == 1 && c->host_inv == 0 && !c->undo_left;
}
static bool death_new_image(const struct death_card* c) {
	return c->ground == 0 && c->guest_inv == 1 && c->host_inv == 0
		&& !c->undo_left;
}
/* Beta EntityPlayer.onDeath -> dropAllItems, unchanged: the dead host's stack
 * is on the Nether ground exactly once and nowhere else. */
static bool death_drops_once(const struct death_card* c) {
	return c->bread_host == 0 && c->bread_nether == 1;
}
static uint32_t level_file_crc(const struct server_local* s) {
	uint32_t crc = 0;
	bool missing = false;
	bool read = ckpt_undo_file_crc(string_get_cstr(s->level.file_name), &crc,
								   &missing);
	assert(read && "level.dat is on the card");
	return crc;
}
/* Sol accepted "the legacy portal rejects an attached guest" as the reason
 * its destination commit (level.dat outside the journal) cannot publish a
 * guest's pickup. Pin it: the real dwell, the real update. */
static int death_portal_refused(const char* which) {
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	check(!clin_world_payloads_enabled() && s->guest_actor
			  && server_local_world_of(s, &s->player) == &s->worlds[0],
		  "setup: a guest is attached, the host is in the routed world, "
		  "world-bound payloads are off (the legacy portal route)");
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: level.dat is on the card");
	uint32_t before = level_file_crc(s);
	uint32_t generation = s->worlds[0].generation;
	counters_reset();
	s->player.portal_travel_requested = true; /* the portal dwell completed */
	guest_tick(s); /* the real update -> server_local_portal_travel */
	check(hud_msgs >= 1 && strstr(last_hud, "Player 2 must leave first") != NULL,
		  "the portal is refused with its toast");
	check(!s->portal_job && !s->portal_origin.valid
			  && s->world_switch_phase == SERVER_WORLD_SWITCH_IDLE
			  && !server_transfer_active(s) && !s->player.portal_travel_requested,
		  "no legacy switch started: no portal job, no origin record, no transfer");
	check(s->player.has_pos && s->guest_actor
			  && s->worlds[0].generation == generation
			  && s->player.dimension == WORLD_DIM_OVERWORLD,
		  "both players keep the source world");
	check(level_file_crc(s) == before && !journal_exists_in(split_path),
		  "level.dat is untouched and no journal was started");
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}
/* CKPT-DEATH round 2 (Sol R90 P1 (b)): a SOLO Nether death. The host picks
 * an item up in chunk (2,2) (saved on its ground), walks back to chunk (0,0)
 * and dies there. The Respawn press's base save writes only the death chunk,
 * and the PREPARED records hold the live inventory with the item: without
 * the Respawn press's own checkpoint, a cut right after PREPARED leaves the
 * item on (2,2)'s saved ground AND in the replayed drops (2).
 *   death_solo         cut right after the Respawn press (PREPARED), then
 *                      the death save commits
 *   death_prepare_cut  a cut inside the Respawn press's checkpoint, before
 *                      level.dat: the press is refused, the load undoes;
 *                      the retried press then commits
 * CKPT-DEATH-DAMAGED (Sol R105 P1): the same, and before the death the host
 * also holds an UNSAVABLE stack (nbt_record 255 in a slot with no saved
 * record: what an unreadable record or a capture OOM leaves; level.dat
 * refuses to write it, as in test_death_drop_journal_env's DEATHNBT
 * fixture). The Respawn press's checkpoint is refused in "level state"; it
 * used to go on WITHOUT a checkpoint, so a cut right after PREPARED left the
 * pickup on (2,2)'s saved ground AND in the replayed drops (2 = DUP).
 *   death_solo_damaged       cut right after PREPARED, then the death save:
 *                            the item once, the unsavable stack dropped once
 *                            (DEATHNBT: as its entity form), the respawn
 *                            completes (no soft-lock)
 *   death_solo_damaged_cut   a cut inside the press's checkpoint, before
 *                            level.dat: refused, the load undoes (old image)
 *   death_solo_damaged_cut4  a cut inside it AFTER level.dat, before
 *                            PREPARED: the image is the committed live one
 *                            (item and stack in the inventory, nothing
 *                            dropped, nothing lost); the retried press then
 *                            commits
 *   death_solo_damaged_cut4_keep  r2 (Sol R128 P1): the same, and hotbar
 *                            slot 2 holds an unchanged imported record over
 *                            256 B (pinned, SAVABLE: on the card before the
 *                            death): after the cut its bytes are still on the
 *                            card (only the unsavable stack took its drop
 *                            form)
 *   death_solo_damaged_cut4_keep_oom  r3 (Sol R129 P1): the same, and the
 *                            imported record's FIRST record-read allocation
 *                            (its materialize) fails inside the drop-form
 *                            pass's classification read, later ones succeed:
 *                            the pass is refused (nothing written, the old
 *                            image whole, the record byte-exact); the retried
 *                            press then runs the _cut4_keep sequence */
void server_local_test_drop_form_read_fault(int k); /* server_local.c seam */
/* The allocation number (1-based) of the oversize record's first record-read
 * allocation in an item_nbt_read_list_checked of `list`: the first k whose
 * failure leaves exactly that slot empty while every other slot reads. */
static int oversize_first_alloc(nbt_node* list, size_t slot) {
	struct item_data good[INVENTORY_SIZE];
	bool oom = false;
	assert(item_nbt_read_list_checked(list, good, INVENTORY_SIZE, true, &oom)
		   && !oom && item_data_pinned(&good[slot]));
	for(int k = 1; k < 64; k++) {
		struct item_data got[INVENTORY_SIZE];
		oom = false;
		(void)item_nbt_test_fail_alloc_at(k);
		bool read = item_nbt_read_list_checked(list, got, INVENTORY_SIZE, true,
											   &oom);
		int pending = item_nbt_test_fail_alloc_at(0);
		if(pending > 0)
			break; /* fewer than k allocations: never reached */
		bool others = true;
		for(size_t i = 0; i < INVENTORY_SIZE; i++)
			if(i != slot && memcmp(&got[i], &good[i], sizeof(got[i])))
				others = false;
		if(read && oom && got[slot].id == 0 && others)
			return k;
	}
	return 0;
}
static void solo_card(struct death_card* c) {
	/* chunks (0..2, 0..2): the pickup's chunk and the death chunk */
	death_card(WORLD_DIM_NETHER, 1, 1, 0, 0, c);
}
static int death_solo(const char* which) {
	bool damaged = !strncmp(which, "death_solo_damaged", 18);
	bool keep_oom = !strcmp(which, "death_solo_damaged_cut4_keep_oom");
	bool keep = keep_oom || !strcmp(which, "death_solo_damaged_cut4_keep");
	bool cut4 = keep || !strcmp(which, "death_solo_damaged_cut4");
	bool cut = cut4 || !strcmp(which, "death_prepare_cut")
		|| !strcmp(which, "death_solo_damaged_cut");
	struct server_local* s = nether_admitted_fixture(false);
	string_set_str(s->level_name, split_path);
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	struct server_player* h = &s->player;
	struct server_world* nether = &s->worlds[0];
	check(!s->guest_actor && nether->dimension == WORLD_DIM_NETHER
			  && server_local_world_of(s, h) == nether,
		  "setup: solo, the host is in the Nether (slot 0)");
	/* The entity pass ticks an entity only with its +-32 block box resident. */
	for(int x = 0; x <= 4; x++)
		for(int z = 0; z <= 4; z++)
			if(!server_world_is_chunk_loaded(nether, x, z)) {
				struct server_chunk* loaded = NULL;
				assert(server_world_load_chunk(nether, x, z, &loaded) && loaded);
			}
	/* Setup writes (as body_stand_at): the host carries one bread and stands
	 * in chunk (2,2) over one cobblestone saved on the ground there. */
	h->inventory.items[INVENTORY_SLOT_HOTBAR]
		= (struct item_data) {.id = ITEM_BREAD, .durability = 0, .count = 1};
	double home_x = h->x, home_z = h->z;
	body_stand_at(h, 40.5, 40.5);
	struct item_data stack = {.id = ITEM_ID, .durability = 0, .count = 1};
	struct entity* ground = server_local_spawn_item_w(
		nether, (vec3) {(float)h->x, (float)(h->y - PLAYER_EYE_HEIGHT + 0.25),
						(float)h->z}, &stack, false);
	assert(ground);
	glm_vec3_zero(ground->vel);
	ground->data.item.pickup_delay = 40;
	check(WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[0])) == 2
			  && WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[2])) == 2,
		  "setup: the item is in chunk (2,2)");
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: the base checkpoint commits");
	struct death_card c;
	solo_card(&c);
	check(death_old_image(&c) && c.bread_host == 1 && c.bread_nether == 0,
		  "setup: the card has the item on the ground");
	if(keep) {
		/* Setup write: the imported record in level.dat's list and the stack
		 * it loads as in hotbar slot 2 (what a world load leaves). */
		nbt_node* rec = oversize_record(2);
		struct item_data a = {.id = ITEM_APPLE, .count = 2, .durability = 0};
		item_nbt_capture(rec, &a);
		check(item_data_pinned(&a) && a.count == 2,
			  "setup: the imported record is pinned (over 256 B)");
		free(rec->name);
		rec->name = NULL;
		nbt_node* list = nbt_find_by_path(s->level.data, ".Data.Player.Inventory");
		assert(list && list->type == TAG_LIST && list->payload.tag_list);
		struct nbt_list* w = calloc(1, sizeof(*w));
		assert(w);
		w->data = rec;
		list_add_tail(&w->entry, &list->payload.tag_list->entry);
		list->payload.tag_list->data->type = TAG_COMPOUND;
		h->inventory.items[INVENTORY_SLOT_HOTBAR + 2] = a;
		check(server_local_test_checkpoint_live_world(s, "unload"),
			  "setup: the imported pinned record alone is savable (a checkpoint commits)");
		solo_card(&c);
		check(c.oversize_kept && death_old_image(&c),
			  "setup: its bytes are on the card");
	}
	ground->data.item.pickup_delay = 0;
	unsigned ticks = 0;
	for(; ticks < 200 && inventory_count_of(h) == 0; ticks++)
		guest_tick(s);
	for(int t = 0; t < 4; t++)
		guest_tick(s);
	printf("     pickup after %u ticks: host inventory %u\n", ticks,
		   inventory_count_of(h));
	check(inventory_count_of(h) == 1, "the host picked the item up in chunk (2,2)");
	body_stand_at(h, home_x, home_z);
	check(WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->x)) == 0
			  && WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->z)) == 0,
		  "setup: the host is back in chunk (0,0)");
	if(damaged) {
		/* Setup write (as test_death_drop_journal_env's DEATHNBT fixture): a
		 * pinned stack in a slot level.dat has no record for. */
		h->inventory.items[INVENTORY_SLOT_MAIN + 4] = (struct item_data) {
			.id = ITEM_DIAMOND, .count = 3, .nbt_record = UINT8_MAX};
		check(!server_local_test_checkpoint_live_world(s, "unload"),
			  "setup: the stack is unsavable (a checkpoint is refused)");
		solo_card(&c);
		check(death_old_image(&c) && c.bread_host == 1 && c.diamond_host == 0
				  && c.diamond_nether == 0,
			  "setup: the refused checkpoint left the card as it was");
	}
	if(failures)
		return harness_result("test_checkpoint_order", which);

	check(server_local_set_player_health(s, 0) && h->health <= 0,
		  "the host dies in the Nether");
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	if(keep_oom) {
		nbt_node* list = nbt_find_by_path(s->level.data, ".Data.Player.Inventory");
		int k = oversize_first_alloc(list, INVENTORY_SLOT_HOTBAR + 2);
		printf("     the imported record's first read allocation: #%d\n", k);
		check(k > 0, "setup: that allocation is found (the read leaves only "
					 "its slot empty and reports out of memory)");
		if(failures)
			return harness_result("test_checkpoint_order", which);
		server_local_test_drop_form_read_fault(k);
		server_local_test_ckpt_fault(4); /* taken only if level.dat commits */
		host_send(s, &respawn);
		server_local_test_ckpt_fault(0);
		server_local_test_drop_form_read_fault(0);
		check(!s->death_drop_active && h->health <= 0
				  && h->dimension == WORLD_DIM_NETHER
				  && !journal_exists_in(split_path),
			  "the classification read ran out of memory: the press is "
			  "refused before anything is written");
		solo_card(&c);
		check(!c.undo_was && death_old_image(&c) && c.oversize_kept
				  && c.diamond_host == 0 && c.diamond_nether == 0,
			  "... the card keeps the old image whole, the imported record "
			  "byte-exact (never rewritten in drop form)");
	}
	if(cut) {
		/* 3: chunks durable, level.dat not written; 4: after level.dat. */
		server_local_test_ckpt_fault(cut4 ? 4 : 3);
		host_send(s, &respawn);
		server_local_test_ckpt_fault(0);
		check(!s->death_drop_active && h->health <= 0
				  && h->dimension == WORLD_DIM_NETHER
				  && journal_exists_in(split_path),
			  "the Respawn press is cut inside its checkpoint: refused, the "
			  "undo journal is on the card");
		solo_card(&c);
		if(cut4) {
			check(c.undo_was && c.ground == 0 && c.host_inv == 1
					  && !c.undo_left && c.bread_host == 1
					  && c.bread_nether == 0,
				  "cut after the press's level.dat, before PREPARED, load: the "
				  "committed live image (item in the inventory once, no drops)");
			check(c.diamond_host == 3 && c.diamond_nether == 0,
				  "... and the unsavable stack is in the inventory once (its "
				  "drop form), not lost");
			if(keep)
				check(c.oversize_kept,
					  "... and the savable imported record is still byte-exact "
					  "on the card (not rewritten in drop form)");
		} else {
			check(c.undo_was && death_old_image(&c) && c.bread_host == 1
					  && c.bread_nether == 0,
				  "cut inside the Respawn press's checkpoint, load: the old image "
				  "is whole (item on the ground once, no drops)");
		}
	}
	host_send(s, &respawn);
	check(s->death_world_evict && s->death_drop_active
			  && h->dimension == WORLD_DIM_OVERWORLD,
		  cut ? "the retried Respawn press: journaled Nether death"
			  : "the real Respawn RPC: journaled Nether death, world switch latched");
	if(failures)
		return harness_result("test_checkpoint_order", which);
	solo_card(&c);
	check(c.ground == 1 && c.host_inv == 0 && !c.undo_left,
		  "cut right after the Respawn press (PREPARED), load: the item is "
		  "exactly once (dropped)");
	check(death_drops_once(&c), "... and the load replays the host's death drops exactly once");
	if(damaged)
		check(c.diamond_host == 0 && c.diamond_nether == 3,
			  "... and the unsavable stack is dropped exactly once");
	for(unsigned k = 0; k < 60 && s->death_drop_active; k++)
		guest_tick(s);
	check(!s->death_drop_active && !journal_exists_in(split_path),
		  "the death save commits");
	solo_card(&c);
	check(c.ground == 1 && c.host_inv == 0 && !c.undo_left,
		  "death save, cut: the item is exactly once (dropped)");
	check(death_drops_once(&c), "... and the host's death drops exactly once");
	if(damaged)
		check(c.diamond_host == 0 && c.diamond_nether == 3,
			  "... and the unsavable stack is dropped exactly once");
	test_fixture_rm_rf(s_guest_cut);
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}
/* NETHER-DEATH-CKPT (Sol R131/R132 P1b): the host dies in a Nether that lives
 * in a SECONDARY world slot (slot 0 stays the Overworld: the A2-T portal legs
 * of split_dims order 1) and presses Respawn (the real SRPC_RESPAWN). The four
 * diamonds it carries are on the card in level.dat (a good checkpoint before
 * the death). Beta EntityPlayer.onDeath -> dropAllItems: they drop ONCE, in the
 * death world. The death column then reaches the card (the vacant Nether's
 * drain, or, with the guest still holding it, the column save its eviction
 * makes), and the power is cut. The card must hold the diamonds exactly once.
 *   death_slot1_nether  the guest stays in the slot-1 Nether
 *   death_slot1_ow      the guest went back to the Overworld before the death
 *   death_slot1_solo    the guest left before the death (host alone)
 * Cut points of the transaction (guest in the Nether unless named):
 *   (every case) a cut right after the press: PREPARED replays once
 *   death_slot1_prepare_cut  a cut inside the press's prepare checkpoint
 *                       before level.dat: refused, the old image; the retried
 *                       press then commits
 *   death_slot1_cut     a cut inside the deferred death checkpoint before
 *                       level.dat: undo, then the replay; the retry commits
 *   death_slot1_cut4    ... after level.dat, before the journal removal
 *   death_slot1_damaged the host also holds an UNSAVABLE stack (nbt_record
 *                       255; CKPT-DEATH-DAMAGED): dropped once, no soft-lock
 *   death_slot1_resume  PREPARED is published but its committed-name sync
 *                       fails (RECOVERY_REQUIRED): nothing moves, the host
 *                       stays dead; the deferred step re-stores it durably,
 *                       then runs the transfer and the commit
 *   death_slot1_resume_terminal  ... and every re-store fails: the bounded
 *                       retries end at the load-failure terminal
 *   death_slot1_twice   (guest in the Nether) after the first respawn the
 *                       host travels back to the slot-1 Nether and dies
 *                       again with 2 more diamonds at the first death spot:
 *                       a second transaction, 6 on the ground, none held
 *   death_slot1_prepare_refused  R2 (Sol R136 P2): the press's prepare
 *                       checkpoint is refused on EVERY attempt (persistent
 *                       storage failure; the player keeps pressing): the
 *                       bounded retries end at the load-failure terminal, the
 *                       card keeps the old image
 *   death_slot1_plan_refused  ... the respawn plan is refused every time
 *   death_slot1_keep    R2 (CKPT-DEATH-DAMAGED rules in slot 1): the unsavable
 *                       stack AND an unchanged imported record over 256 B
 *                       (pinned, SAVABLE); the press is cut inside its
 *                       drop-form pass AFTER level.dat: the imported record is
 *                       still byte-exact on the card, the unsavable stack is in
 *                       the inventory once (drop form); the automatic retry
 *                       then commits
 *   death_slot1_keep_oom  ... the imported record's first read allocation
 *                       fails inside the drop-form classification: refused
 *                       before anything is written (old image, record
 *                       byte-exact); the automatic retry then commits
 *   death_slot1_container R2: the host dies with a Nether chest window open
 *                       and a stack held on its cursor: the chest keeps its
 *                       storage, the cursor stack drops once (the replay too)
 *   death_slot1_terminal  the death checkpoint fails on every attempt: after
 *                       the bounded retries the session stops with the
 *                       load-failure terminal and saves nothing more (Save and
 *                       quit included); the card replays the death once
 * Every case also judges the respawn itself: a fresh full-health body in the
 * Overworld, the death world still resident, the guest (if any) playing on. */
/* The death column's diamonds on the card now (read from a copy: this PC
 * build refuses a second handle on a region a live world holds open). */
static unsigned slot1_card_diamonds(w_coord_t hx, w_coord_t hz) {
	test_fixture_rm_rf(s_guest_cut);
	powercut_snapshot_copy_tree(split_path, s_guest_cut);
	s_stack_id = ITEM_DIAMOND;
	unsigned n = region_items(s_guest_cut, WORLD_DIM_NETHER, hx, hz);
	s_stack_id = ITEM_ID;
	return n;
}
static int s_container_row = -1;
static int death_slot1(const char* which) {
	const bool guest_ow = !strcmp(which, "death_slot1_ow");
	const bool solo = !strcmp(which, "death_slot1_solo");
	const bool prepare_cut = !strcmp(which, "death_slot1_prepare_cut");
	const bool cut4 = !strcmp(which, "death_slot1_cut4");
	const bool cut = cut4 || !strcmp(which, "death_slot1_cut");
	const bool damaged = !strcmp(which, "death_slot1_damaged");
	const bool resume_terminal = !strcmp(which, "death_slot1_resume_terminal");
	const bool resume = resume_terminal || !strcmp(which, "death_slot1_resume");
	const bool terminal = !strcmp(which, "death_slot1_terminal");
	const bool twice = !strcmp(which, "death_slot1_twice");
	const bool plan_refused = !strcmp(which, "death_slot1_plan_refused");
	const bool prepare_refused = !strcmp(which, "death_slot1_prepare_refused");
	const bool keep_oom = !strcmp(which, "death_slot1_keep_oom");
	const bool keep = keep_oom || !strcmp(which, "death_slot1_keep");
	const bool container = !strcmp(which, "death_slot1_container");
	/* the press is refused and retried automatically (R2) */
	const bool auto_retry = prepare_cut || keep;
	/* the second stack (bread) that must drop exactly once */
	const bool bread = damaged || keep || container;
	if(!guest_ow && !solo && !prepare_cut && !cut && !damaged && !terminal
	   && !keep && !container
	   && !resume && !twice && !plan_refused && !prepare_refused
	   && strcmp(which, "death_slot1_nether")) {
		fprintf(stderr, "unknown case %s\n", which);
		return 2;
	}
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	check(guest_travel(s, g, WORLD_DIM_NETHER) == SERVER_TRANSFER_COMMITTED,
		  "setup: the guest's Nether trip committed");
	check(guest_travel(s, h, WORLD_DIM_NETHER) == SERVER_TRANSFER_COMMITTED,
		  "setup: the host's Nether trip committed");
	struct server_world* nether = server_local_world_of(s, h);
	check(nether && nether != &s->worlds[0]
			  && nether->dimension == WORLD_DIM_NETHER
			  && s->worlds[0].dimension == WORLD_DIM_OVERWORLD,
		  "setup: slot 0 is the Overworld, the host is in the slot-1 Nether");
	if(failures)
		return harness_result("test_checkpoint_order", which);
	if(guest_ow)
		check(guest_travel(s, g, WORLD_DIM_OVERWORLD) == SERVER_TRANSFER_COMMITTED
				  && server_local_world_of(s, g) == &s->worlds[0],
			  "setup: the guest travelled back to the slot-0 Overworld");
	if(solo) {
		guest_release(s);
		g = NULL;
		check(!s->guest_actor, "setup: the guest left");
	}
	for(int t = 0; t < 10; t++)
		guest_tick(s);
	h->inventory.items[INVENTORY_SLOT_MAIN]
		= (struct item_data) {.id = ITEM_DIAMOND, .durability = 0, .count = 4};
	h->has_bed_spawn = false;
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: the diamonds are saved (level.dat)");
	w_coord_t hx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->x));
	w_coord_t hz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->z));
	struct death_card c;
	death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
	check(c.diamond_host == 4 && c.diamond_nether == 0,
		  "setup: the card holds the diamonds in the host's inventory");
	if(keep) {
		/* Setup write (death_solo_damaged_cut4_keep): the imported record in
		 * level.dat's list and the stack it loads as in hotbar slot 2. */
		nbt_node* rec = oversize_record(2);
		struct item_data a = {.id = ITEM_APPLE, .count = 2, .durability = 0};
		item_nbt_capture(rec, &a);
		check(item_data_pinned(&a) && a.count == 2,
			  "setup: the imported record is pinned (over 256 B)");
		free(rec->name);
		rec->name = NULL;
		nbt_node* list = nbt_find_by_path(s->level.data, ".Data.Player.Inventory");
		assert(list && list->type == TAG_LIST && list->payload.tag_list);
		struct nbt_list* w = calloc(1, sizeof(*w));
		assert(w);
		w->data = rec;
		list_add_tail(&w->entry, &list->payload.tag_list->entry);
		list->payload.tag_list->data->type = TAG_COMPOUND;
		h->inventory.items[INVENTORY_SLOT_HOTBAR + 2] = a;
		check(server_local_test_checkpoint_live_world(s, "unload"),
			  "setup: the imported pinned record alone is savable");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.oversize_kept && c.diamond_host == 4,
			  "setup: its bytes are on the card");
	}
	if(damaged || keep) {
		/* Setup write (test_death_drop_journal_env's DEATHNBT fixture): a
		 * pinned stack in a slot level.dat has no record for. */
		h->inventory.items[INVENTORY_SLOT_MAIN + 4] = (struct item_data) {
			.id = ITEM_BREAD, .count = 2, .nbt_record = UINT8_MAX};
		check(!server_local_test_checkpoint_live_world(s, "unload"),
			  "setup: the bread stack is unsavable (a checkpoint is refused)");
	}
	if(failures)
		return harness_result("test_checkpoint_order", which);

	check(server_local_set_player_health(s, 0) && h->health <= 0,
		  "the host dies in the slot-1 Nether");
	for(int t = 0; t < 3; t++)
		guest_tick(s); /* the death-screen dwell */
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	if(container) {
		/* Setup writes (test_chest_break_two_dims): a Nether chest beside
		 * the corpse holding 8 gravel, its window open, 2 bread on the
		 * window's cursor. */
		int bx = (int)floor(h->x) + 2, bz = (int)floor(h->z);
		int by = (int)floor(h->y - PLAYER_EYE_HEIGHT);
		(void)server_world_set_block_silent(nether, bx, by, bz,
			(struct block_data) {.type = BLOCK_CHEST, .metadata = 0});
		struct te_store st = server_world_tile_store(nether);
		int row = te_store_claim(&st, TE_KIND_CHEST, bx, by, bz, NULL);
		assert(row >= 0);
		memset(s->chest_items[row], 0, sizeof(s->chest_items[row]));
		s->chest_items[row][0] = (struct item_data) {.id = BLOCK_GRAVEL, .count = 8};
		check(server_local_open_inventory_in(s, nether, h, &inventory_logic_chest,
				  CHEST_SIZE, bx, by, bz, WINDOWC_CHEST, WINDOW_TYPE_CHEST)
				  && h->active_inventory != &h->inventory,
			  "setup: the host has the Nether chest window open");
		h->active_inventory->picked_item
			= (struct item_data) {.id = ITEM_BREAD, .count = 2};
		s_container_row = row;
	}
	if(keep) {
		if(keep_oom) {
			nbt_node* list = nbt_find_by_path(s->level.data, ".Data.Player.Inventory");
			int k = oversize_first_alloc(list, INVENTORY_SLOT_HOTBAR + 2);
			check(k > 0, "setup: the imported record's first read allocation is found");
			server_local_test_drop_form_read_fault(k);
		}
		server_local_test_ckpt_fault(4); /* taken only if level.dat commits */
		host_send(s, &respawn);
		server_local_test_ckpt_fault(0);
		server_local_test_drop_form_read_fault(0);
		check(h->health <= 0 && !s->death_drop_active && s->death_world_evict,
			  "the press is refused (an automatic retry pending)");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		if(keep_oom)
			check(!c.undo_was && !c.undo_left && c.oversize_kept
					  && c.diamond_host == 4 && c.bread_host == 0
					  && c.diamond_nether == 0 && c.bread_nether == 0,
				  "classification out of memory: refused before anything is "
				  "written (old image, the imported record byte-exact)");
		else
			check(c.undo_was && !c.undo_left && c.oversize_kept
					  && c.diamond_host == 4 && c.bread_host == 2
					  && c.diamond_nether == 0 && c.bread_nether == 0,
				  "cut after the drop-form pass's level.dat, load: the imported "
				  "record byte-exact, the unsavable stack in the inventory once");
		for(int k = 0; k < 40 && h->health <= 0; k++)
			guest_tick(s);
		check(h->health > 0 && !s->load_failure_terminal,
			  "R2: the automatic retry prepared and committed the death");
	}
	if(prepare_cut) {
		server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
		host_send(s, &respawn);
		server_local_test_ckpt_fault(0);
		check(h->health <= 0 && !s->death_drop_active
				  && server_local_world_of(s, h) == nether
				  && journal_exists_in(split_path),
			  "the press is cut inside its prepare checkpoint: refused, the "
			  "undo journal is on the card");
		check(s->death_world_evict,
			  "R2: the refused preparation is retried automatically (bounded)");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.undo_was && !c.undo_left && c.diamond_host == 4
				  && c.diamond_nether == 0,
			  "cut inside the prepare checkpoint, load: the old image (diamonds "
			  "in the inventory once, nothing dropped)");
		/* R2: no second press is needed: the deferred step retries the
		 * preparation, then runs the transfer and the death checkpoint. */
		for(int k = 0; k < 40 && h->health <= 0; k++)
			guest_tick(s);
		check(h->health > 0 && !s->load_failure_terminal,
			  "R2: the automatic retry prepared and committed the death");
	}
	if(plan_refused || prepare_refused) {
		unsigned k = 0;
		for(; k < 400 && !s->load_failure_terminal && h->health <= 0; k++) {
			if(plan_refused)
				server_local_test_fail_next_host_respawn_plan();
			else
				server_local_test_ckpt_fault(3);
			if(k % 25 == 0) { /* the player presses Respawn again */
				host_send(s, &respawn);
				if(plan_refused)
					server_local_test_fail_next_host_respawn_plan();
				else
					server_local_test_ckpt_fault(3);
			}
			guest_tick(s);
		}
		server_local_test_ckpt_fault(0);
		printf("     after %u ticks: host health %d, load_failure_terminal %d, "
			   "stopped %d\n", k, (int)h->health, (int)s->load_failure_terminal,
			   (int)server_local_light_stopped(s));
		check(h->health <= 0 && s->load_failure_terminal
				  && server_local_light_stopped(s),
			  plan_refused
				  ? "a respawn plan refused every time: the bounded retries end at "
					"the load-failure terminal (no endless RETRY)"
				  : "a prepare checkpoint refused every time: the bounded retries "
					"end at the load-failure terminal (no endless RETRY)");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(!c.undo_left && c.diamond_host == 4 && c.diamond_nether == 0,
			  "terminal, load: the old image (diamonds in the inventory once, "
			  "nothing dropped)");
		test_fixture_rm_rf(s_guest_cut);
		return harness_result("test_checkpoint_order", which);
	}
	if(resume) /* the 1st committed sync is PREPARING's, the 2nd PREPARED's */
		death_drop_journal_test_fail_after(
			DEATH_DROP_JOURNAL_TEST_FAIL_COMMITTED_SYNC, 2);
	host_send(s, &respawn);
	if(resume) {
		check(s->death_drop_active && s->death_world_evict
				  && h->health <= 0 && h->inventory.items[INVENTORY_SLOT_MAIN].count == 4
				  && journal_exists_in(split_path) == false,
			  "unsynced PREPARED: nothing moved (host dead, diamonds held), the "
			  "deferred re-store is armed");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.diamond_host + c.diamond_nether == 4 && !c.undo_left,
			  "cut while PREPARED is unproven, load: the diamonds exactly once");
		if(resume_terminal) {
			unsigned k = 0;
			for(; k < 400 && !s->load_failure_terminal; k++) {
				death_drop_journal_test_fail_after(
					DEATH_DROP_JOURNAL_TEST_FAIL_COMMITTED_SYNC, 1);
				guest_tick(s);
			}
			death_drop_journal_test_fail_after(
				DEATH_DROP_JOURNAL_TEST_FAIL_COMMITTED_SYNC, 0);
			printf("     terminal after %u ticks\n", k);
			check(s->load_failure_terminal && server_local_light_stopped(s)
					  && h->health <= 0,
				  "every re-store fails: the bounded retries end at the "
				  "load-failure terminal (the host never revived)");
			death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
			check(c.diamond_host == 0 && c.diamond_nether == 4 && !c.undo_left,
				  "terminal, load: the published PREPARED replays the death once");
			test_fixture_rm_rf(s_guest_cut);
			return harness_result("test_checkpoint_order", which);
		}
		guest_tick(s);
		check(h->health > 0 && h->inventory.items[INVENTORY_SLOT_MAIN].id == 0,
			  "the deferred step re-stored PREPARED durably and ran the transfer");
	} else if(!auto_retry)
		check(s->death_drop_active && s->death_world_evict && h->health > 0
				  && server_local_world_of(s, h) == nether && !h->finished_loading,
			  "the press: a journaled slot-1 death (PREPARED), the fresh body held "
			  "in the death world until the deferred commit");
	death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
	check(c.diamond_host == 0 && c.diamond_nether == 4 && !c.undo_left,
		  auto_retry ? "after the automatic retry, load: the diamonds exactly "
						"once, in the Nether"
					  : "cut right after the press (PREPARED), load: the replay "
						"drops the diamonds exactly once, in the Nether");
	if(bread)
		check(c.bread_host == 0 && c.bread_nether == 2,
			  "... and the second (unsavable / cursor) stack is dropped exactly once");
	if(cut) {
		server_local_test_ckpt_fault(cut4 ? 4 : 3);
		guest_tick(s);
		server_local_test_ckpt_fault(0);
		check(s->death_drop_active && journal_exists_in(split_path)
				  && h->health > 0 && !h->finished_loading,
			  cut4 ? "the death checkpoint is cut after level.dat: retried, "
					 "the undo journal is on the card"
				   : "the death checkpoint is cut before level.dat: retried, "
					 "the undo journal is on the card");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.undo_was && !c.undo_left && c.diamond_host == 0
				  && c.diamond_nether == 4,
			  "cut inside the death checkpoint, load: undo, then the replay: "
			  "the diamonds exactly once, in the Nether");
	}
	if(terminal) {
		uint32_t crc = 0;
		unsigned k = 0;
		for(; k < 400 && !s->load_failure_terminal; k++) {
			server_local_test_ckpt_fault(3);
			guest_tick(s);
		}
		server_local_test_ckpt_fault(0);
		printf("     terminal after %u ticks: load_failure_terminal %d, stopped "
			   "%d\n", k, (int)s->load_failure_terminal,
			   (int)server_local_light_stopped(s));
		check(s->load_failure_terminal && server_local_light_stopped(s)
				  && !s->death_world_evict,
			  "every death checkpoint fails: after the bounded retries the "
			  "session ends at the load-failure terminal");
		crc = level_file_crc(s);
		/* Round 3 guard (Sol R138's rollback-card finding): after the terminal
		 * an autosave falls due on every tick; nothing reaches the card. */
		s->autosave_ticks = 1;
		s->autosave_timer = 0;
		s_travel_region_ops = 0;
		region_archive_test_trace(travel_trace);
		for(int q = 0; q < 30; q++)
			guest_tick(s);
		region_archive_test_trace(NULL);
		printf("     after the terminal, 30 autosave-due ticks: region ops %u\n",
			   s_travel_region_ops);
		check(s_travel_region_ops == 0 && level_file_crc(s) == crc,
			  "after the terminal, autosave-due ticks write nothing (no region "
			  "op, level.dat unchanged)");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.diamond_host == 0 && c.diamond_nether == 4 && !c.undo_left,
			  "terminal, load: the card replays the death, diamonds exactly once");
		struct server_rpc unload = {.type = SRPC_UNLOAD_WORLD};
		host_send(s, &unload);
		for(int q = 0; q < 5; q++)
			guest_tick(s);
		check(level_file_crc(s) == crc,
			  "Save and quit after the terminal writes no level.dat");
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		check(c.diamond_host == 0 && c.diamond_nether == 4 && !c.undo_left,
			  "... and the card still replays the death exactly once");
		test_fixture_rm_rf(s_guest_cut);
		printf("     teardown: guest attached %d, host has_pos %d\n",
			   s->guest_actor != NULL, (int)h->has_pos);
		if(!h->has_pos && !s->guest_actor)
			test_fixture_dir_cleanup(split_path); /* nothing is held any more */
		return harness_result("test_checkpoint_order", which);
	}
	unsigned t = 0;
	for(; t < 200 && !(h->health > 0 && !s->death_drop_active
					   && !s->death_world_evict); t++) {
		if(h->health <= 0 && t && t % 50 == 0)
			host_send(s, &respawn);
		guest_tick(s);
	}
	struct server_world* hw = server_local_world_of(s, h);
	printf("     respawn after %u ticks: host health %d slot %d dim %d, "
		   "journal active %d, nether live %d\n", t, (int)h->health,
		   hw ? (int)hw->world_index : -1, (int)h->dimension,
		   (int)s->death_drop_active, (int)server_local_world_live(nether));
	check(h->health == MAX_PLAYER_HEALTH && hw && hw->dimension == WORLD_DIM_OVERWORLD
			  && h->dimension == WORLD_DIM_OVERWORLD,
		  "the press respawns the host: a fresh body in the Overworld");
	check(server_local_world_live(nether) && server_local_world_live(&s->worlds[0]),
		  "both worlds stay resident (the death world is never torn down)");
	if(g)
		check(g == s->guest_actor && g->health > 0
				  && server_local_world_of(s, g)
					  == (guest_ow ? &s->worlds[0] : nether),
			  "the guest plays on in its own world");

	/* The death column reaches the card: the vacant Nether's drain writes it;
	 * a guest still in the Nether keeps it resident, so save it as its
	 * eviction would (the coherent column save, then the region barrier). */
	for(unsigned k = 0; k < 400 && slot1_card_diamonds(hx, hz) == 0; k += 20)
		for(int q = 0; q < 20; q++)
			guest_tick(s);
	if(slot1_card_diamonds(hx, hz) == 0)
		for(int dx = -1; dx <= 1; dx++)
			for(int dz = -1; dz <= 1; dz++)
				if(server_world_is_chunk_loaded(nether, hx + dx, hz + dz)) {
					(void)server_world_save_chunk_coherent(nether, hx + dx,
														   hz + dz);
					(void)server_world_sync_regions(nether);
				}
	check(slot1_card_diamonds(hx, hz) > 0,
		  "setup: the death column (with its drops) is on the card");
	death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
	printf("     cut: diamonds host inventory %u, nether ground %u\n",
		   c.diamond_host, c.diamond_nether);
	check(c.diamond_host + c.diamond_nether == 4,
		  "cut after the death column persisted: the diamonds are exactly once");
	check(c.diamond_host == 0 && c.diamond_nether == 4 && !c.undo_left,
		  "... dropped once, in the Nether (Beta dropAllItems), image whole");
	if(twice && !failures) {
		/* The fresh body's handoff: the real client load screen acknowledges
		 * the host marker once the near ring is in. */
		unsigned q = 0;
		for(; q < 400 && (s->input_ack_pending || s->a2w_host_presentation
						  || s->a2w_host_marker_pending
						  || !h->finished_loading); q++) {
			client_acks_marker(s);
			guest_tick(s);
		}
		check(!s->input_ack_pending && !s->a2w_host_presentation
				  && h->finished_loading,
			  "the respawned host is released (fresh-body handoff acknowledged)");
		check(guest_travel(s, h, WORLD_DIM_NETHER) == SERVER_TRANSFER_COMMITTED
				  && server_local_world_of(s, h) == nether,
			  "setup: the host travelled back to the slot-1 Nether");
		/* Setup write (as body_stand_at): the first death's column. */
		body_stand_at(h, hx * 16 + 8.5, hz * 16 + 8.5);
		for(int q = 0; q < 10; q++)
			guest_tick(s);
		h->inventory.items[INVENTORY_SLOT_MAIN]
			= (struct item_data) {.id = ITEM_DIAMOND, .durability = 0, .count = 2};
		check(server_local_test_checkpoint_live_world(s, "unload"),
			  "setup: the 2 new diamonds are saved (level.dat)");
		check(server_local_set_player_health(s, 0) && h->health <= 0,
			  "the host dies again in the slot-1 Nether");
		for(int q = 0; q < 3; q++)
			guest_tick(s);
		host_send(s, &respawn);
		for(t = 0; t < 200 && !(h->health > 0 && !s->death_drop_active
								&& !s->death_world_evict); t++)
			guest_tick(s);
		hw = server_local_world_of(s, h);
		check(h->health == MAX_PLAYER_HEALTH && hw == &s->worlds[0]
				  && !s->load_failure_terminal,
			  "the second press respawns the host in the slot-0 Overworld");
		for(int dx = -1; dx <= 1; dx++)
			for(int dz = -1; dz <= 1; dz++)
				if(server_world_is_chunk_loaded(nether, hx + dx, hz + dz)) {
					(void)server_world_save_chunk_coherent(nether, hx + dx,
														   hz + dz);
					(void)server_world_sync_regions(nether);
				}
		death_card(WORLD_DIM_NETHER, hx, hz, hx, hz, &c);
		printf("     second cut: diamonds host inventory %u, nether ground %u\n",
			   c.diamond_host, c.diamond_nether);
		check(c.diamond_host == 0 && c.diamond_nether == 6 && !c.undo_left,
			  "second death, cut: 4 + 2 diamonds on the Nether ground, each once");
	}
	if(bread)
		check(c.bread_host == 0 && c.bread_nether == 2,
			  "... and the second (unsavable / cursor) stack is dropped exactly once");
	if(container)
		check(h->active_inventory == &h->inventory
				  && s->chest_items[s_container_row][0].id == BLOCK_GRAVEL
				  && s->chest_items[s_container_row][0].count == 8,
			  "the chest window closed; the chest keeps its 8 gravel");
	if(keep)
		check(!c.oversize_kept,
			  "the imported record dropped with the death (its slot is empty)");
	test_fixture_rm_rf(s_guest_cut);
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}

static int death_main(const char* which) {
	(void)split_populate;
	harness_init();
	if(!strncmp(which, "death_slot1", 11))
		return death_slot1(which);
	if(!strcmp(which, "death_portal_refused"))
		return death_portal_refused(which);
	if(!strcmp(which, "death_solo") || !strcmp(which, "death_prepare_cut")
	   || !strncmp(which, "death_solo_damaged", 18))
		return death_solo(which);
	bool cut4 = !strcmp(which, "death_host_cut4");
	bool cut = cut4 || !strcmp(which, "death_host_cut");
	bool chunk = !strcmp(which, "death_same_chunk");
	bool same = chunk || !strcmp(which, "death_same_dim");
	bool fail = !strcmp(which, "death_same_dim")
		|| !strcmp(which, "death_host_fail");
	bool mirror = !strcmp(which, "death_guest_dies");
	if(!cut && !fail && !mirror && !chunk && strcmp(which, "death_host")) {
		fprintf(stderr, "unknown case %s\n", which);
		return 2;
	}
	struct server_local* s = nether_admitted_fixture(true);
	string_set_str(s->level_name, split_path);
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct server_world* nether = &s->worlds[0];
	struct server_world* ow = NULL;
	if(same) {
		/* Apart, so only the guest reaches the item (setup write, as
		 * guest_body_home): in the next chunk, or (death_same_chunk) in the
		 * host's own chunk, the one the death's base save writes. */
		body_stand_at(g, h->x + (chunk ? 8.0 : 24.0), h->z);
		check(server_local_world_of(s, g) == nether
				  && nether->dimension == WORLD_DIM_NETHER,
			  "setup: both players are in the Nether (slot 0)");
	} else {
		/* The guest travels to the Overworld; the host stays (A2-T). */
		uint32_t id = 0;
		assert(server_transfer_request(s, g, WORLD_DIM_OVERWORLD, &id)
			   == SERVER_TRANSFER_OK);
		enum server_transfer_state st = server_transfer_state_of(s, id);
		for(unsigned i = 0; i < 4000 && st != SERVER_TRANSFER_COMMITTED
			&& st != SERVER_TRANSFER_ROLLED_BACK; i++) {
			guest_tick(s);
			st = server_transfer_state_of(s, id);
		}
		ow = server_local_world_of(s, g);
		check(st == SERVER_TRANSFER_COMMITTED && ow && ow != nether
				  && ow->dimension == WORLD_DIM_OVERWORLD
				  && nether->dimension == WORLD_DIM_NETHER
				  && server_local_world_of(s, h) == nether,
			  "setup: the host is in the Nether (slot 0), the guest in the Overworld");
	}
	if(failures)
		return harness_result("test_checkpoint_order", which);

	/* One cobblestone on the ground at the picker's feet, saved there by a
	 * good checkpoint; the host carries one bread (not in the mirror case). */
	struct server_player* picker = mirror ? h : g;
	struct server_player* other = mirror ? g : h;
	struct server_world* pw = (mirror || same) ? nether : ow;
	if(!mirror)
		h->inventory.items[INVENTORY_SLOT_HOTBAR]
			= (struct item_data) {.id = ITEM_BREAD, .durability = 0, .count = 1};
	struct item_data stack = {.id = ITEM_ID, .durability = 0, .count = 1};
	struct entity* ground = server_local_spawn_item_w(
		pw, (vec3) {(float)picker->x,
					(float)(picker->y - PLAYER_EYE_HEIGHT + 0.25),
					(float)picker->z}, &stack, false);
	assert(ground);
	glm_vec3_zero(ground->vel);
	ground->data.item.pickup_delay = 40;
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[0]));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[2]));
	w_coord_t hx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->x));
	w_coord_t hz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(h->z));
	enum world_dim dim = pw->dimension;
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: the base checkpoint commits");
	struct death_card c;
	death_card(dim, cx, cz, hx, hz, &c);
	check(death_old_image(&c) && c.bread_host == (mirror ? 0u : 1u)
			  && c.bread_nether == 0,
		  "setup: the card has the item on the ground");
	ground->data.item.pickup_delay = 0;
	unsigned ticks = 0;
	for(; ticks < 200 && inventory_count_of(picker) == 0; ticks++)
		guest_tick(s);
	for(int t = 0; t < 4; t++)
		guest_tick(s);
	printf("     pickup after %u ticks: guest inventory %u host inventory %u\n",
		   ticks, inventory_count_of(g), inventory_count_of(h));
	check(inventory_count_of(picker) == 1 && inventory_count_of(other) == 0,
		  mirror ? "the host picked the item up in the Nether"
				 : "the guest picked the item up");
	if(failures)
		return harness_result("test_checkpoint_order", which);

	if(mirror) {
		/* The guest dies and respawns in the Overworld through its real
		 * RPCs. Nothing of it is a save: the card keeps the old image whole
		 * (the host's pickup reaches it with the next checkpoint). */
		uint32_t before = level_file_crc(s);
		bool accepted = false;
		g->health = 8;
		g->hurt_resist_time = 0;
		check(!server_local_damage_actor_result(s, g, 8, 0, 0, &accepted)
				  && accepted && g->health <= 0,
			  "the guest dies in the Overworld (production damage entry)");
		struct server_rpc respawn = {.type = SRPC_RESPAWN,
			.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
		for(int k = 0; k < 4 && s->guest_respawn_phase != GUEST_RESPAWN_LOADING;
			k++) {
			assert(svin_rpc_send_from(guest_source(s), &respawn));
			drain_server(s);
		}
		check(s->guest_respawn_phase == GUEST_RESPAWN_LOADING,
			  "the real guest Respawn RPC reached LOADING");
		/* The landing column, published to the guest's view (the setup write
		 * guest_body_home and the owner-swap respawn cases make: this rig has
		 * no client that streams and acknowledges a far column). */
		w_coord_t rcx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
		w_coord_t rcz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
		struct server_chunk* landing = NULL;
		if(!server_world_is_chunk_loaded(ow, rcx, rcz))
			assert(server_world_load_chunk(ow, rcx, rcz, &landing));
		landing = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(rcx, rcz));
		assert(landing);
		landing->sent = true;
		for(unsigned k = 0; k < 400 && g->health <= 0; k++) {
			struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
				.payload.local_guest = {.ticket = s->guest_ticket, .owner = 1,
					.generation = s->guest_generation,
					.action = LOCAL_GUEST_RESPAWN_READY,
					.respawn_epoch = s->guest_respawn_epoch}};
			if(s->guest_respawn_phase == GUEST_RESPAWN_LOADING
			   && svin_rpc_send_from(guest_source(s), &ready))
				drain_server(s);
			guest_tick(s);
		}
		check(g->health > 0 && server_local_world_of(s, g) == ow,
			  "the guest respawned in the Overworld");
		check(level_file_crc(s) == before && !journal_exists_in(split_path),
			  "the guest's death and respawn wrote no level.dat");
		death_card(dim, cx, cz, hx, hz, &c);
		check(c.ground == 1 && c.host_inv == 0 && c.guest_inv == 0
				  && !c.undo_was && inventory_count_of(h) == 1,
			  "guest death, cut: the card keeps the old image whole (item once)");
		test_fixture_rm_rf(s_guest_cut);
		teardown(s);
		return harness_result("test_checkpoint_order", which);
	}

	/* The host dies in the Nether and presses Respawn: the production health
	 * writer, the real RPC (journaled death drops, the world switch latched),
	 * then the real update runs server_local_death_world_reload. */
	check(server_local_set_player_health(s, 0) && h->health <= 0,
		  "the host dies in the Nether");
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	host_send(s, &respawn);
	check(s->death_world_evict && s->death_drop_active
			  && h->dimension == WORLD_DIM_OVERWORLD
			  && inventory_count_of(g) == 1,
		  "the real Respawn RPC: journaled Nether death, world switch latched");
	if(failures)
		return harness_result("test_checkpoint_order", which);
	if(chunk) {
		/* The Respawn press saved the death chunk as the drops' durable base
		 * (PREPARED) before the death save runs: a cut HERE. */
		check(cx == hx && cz == hz, "setup: the pickup is in the death chunk");
		death_card(dim, cx, cz, hx, hz, &c);
		check(death_once_image(&c),
			  "cut between the Respawn press and the death save: the item is exactly once");
		check(death_drops_once(&c), "... and the load replays the host's death drops exactly once");
	}
	if(cut4)
		server_local_test_ckpt_fault(4); /* after level.dat, journal not removed */
	else if(cut)
		server_local_test_ckpt_fault(3); /* chunks durable, level.dat not written */
	if(fail)
		level_archive_test_flush_fault(1);
	guest_tick(s);
	server_local_test_ckpt_fault(0);
	level_archive_test_flush_fault(0);
	if(cut) {
		check(s->death_drop_active && journal_exists_in(split_path),
			  cut4 ? "the death save is cut after level.dat; the journal is on the card"
				   : "the death save is cut before level.dat; the journal is on the card");
		death_card(dim, cx, cz, hx, hz, &c);
		check(c.undo_was && death_once_image(&c),
			  "cut inside the death save, load: the image is whole, the item once");
		check(death_drops_once(&c),
			  "... and the load replays the host's death drops exactly once");
	} else {
		if(fail) {
			check(s->death_drop_active && !journal_exists_in(split_path),
				  "the death save is refused when level.dat cannot be written");
			death_card(dim, cx, cz, hx, hz, &c);
			check(death_once_image(&c),
				  "refused death save, cut: the image is whole, the item once");
			check(death_drops_once(&c), "... and the host's death drops exactly once");
			for(unsigned k = 0; k < 60 && s->death_drop_active; k++)
				guest_tick(s); /* the production retry cadence */
		}
		check(!s->death_drop_active && !journal_exists_in(split_path),
			  fail ? "the retry commits the death save"
				   : "the death save commits");
		death_card(dim, cx, cz, hx, hz, &c);
		check(death_new_image(&c),
			  "death save, cut: the item is exactly once (guest inventory)");
		check(death_drops_once(&c), "... and the host's death drops exactly once");
		/* Observed, not judged (pre-existing A0 rule): the release after the
		 * save is refused while the guest is attached. */
		printf("     after the save: host has_pos %d, death switch pending %d, "
			   "guest attached %d\n", (int)h->has_pos, (int)s->death_world_evict,
			   s->guest_actor != NULL);
	}
	test_fixture_rm_rf(s_guest_cut);
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}

/* ---- PICKUP-CHUNK: the ORDINARY autosave and an entity-only chunk -------- */
/* Beta (mcb173-retromcp minecraft/src): removing an entity never dirties its
 * chunk (Chunk.java:381-390), but the sticky hasEntities (Chunk.java:353)
 * makes needsSaving(false) true once worldTime >= lastSaveTime + 600
 * (Chunk.java:540), so saveChunks(false) rewrites the chunk with no block
 * change. Same real admission as guest_* (host + guest in the Overworld).
 *   autosave_pickup   Sol R118: the stack is saved on the ground, the HOST
 *                     picks it up (no block edit), the ordinary autosave runs
 *                     >= 600 ticks after the chunk's last save: the card
 *                     holds the item exactly once (was ground 1 + host 1)
 *   autosave_cadence  the stack stays on the ground, nothing edits its chunk,
 *                     autosave every 100 ticks: the chunk is rewritten, and
 *                     never sooner than 600 ticks after its previous save */
static unsigned s_autosave_payloads;
static void autosave_trace(int op, const char* path, uint64_t a, uint64_t b) {
	(void)path; (void)a; (void)b;
	if(op == RT_PAYLOAD)
		__atomic_fetch_add(&s_autosave_payloads, 1, __ATOMIC_SEQ_CST);
}
static int autosave_main(const char* which) {
	const bool pickup = !strcmp(which, "autosave_pickup");
	const bool move = !strcmp(which, "autosave_move");
	if(!pickup && !move && strcmp(which, "autosave_cadence") != 0) {
		fprintf(stderr, "unknown case %s\n", which);
		return 2;
	}
	harness_init();
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	s_guest_ground_dim = WORLD_DIM_OVERWORLD;
	struct server_player* g = s->guest_actor;
	/* SETUP: the guest stands 6 blocks east of the host; the stack lies at
	 * the host's feet (pickup) or 6 blocks west of the host (cadence), out
	 * of both pickup boxes. */
	body_stand_at(g, s->player.x + 6.0, s->player.z);
	const double sx = pickup ? s->player.x : s->player.x - 6.0;
	struct item_data stack = {.id = ITEM_ID, .durability = 0, .count = 1};
	struct entity* ground = server_local_spawn_item_w(
		&s->worlds[0], (vec3) {(float)sx,
			(float)(s->player.y - PLAYER_EYE_HEIGHT + 0.25),
			(float)s->player.z}, &stack, false);
	assert(ground);
	glm_vec3_zero(ground->vel);
	ground->data.item.pickup_delay = 40;
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[0]));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(ground->pos[2]));
	struct disk_image img;
	check(server_local_test_checkpoint_live_world(s, "unload"),
		  "setup: the base checkpoint commits");
	guest_card(cx, cz, &img);
	check(guest_old_image(&img), "setup: the card has the item on the ground");
	struct server_chunk* sc = dict_server_chunks_get(s->worlds[0].chunks,
		S_CHUNK_ID(cx, cz));
	assert(sc);
	const uint64_t base_time = s->world_time;
	uint32_t crc = live_record_crc(&s->worlds[0], cx, cz);
	printf("     stack chunk (%d,%d) saved at world time %llu\n", (int)cx,
		   (int)cz, (unsigned long long)base_time);
	if(failures)
		return harness_result("test_checkpoint_order", which);

	if(pickup) {
		ground->data.item.pickup_delay = 0;
		unsigned ticks = 0;
		for(; ticks < 200 && inventory_count_of(&s->player) == 0; ticks++)
			guest_tick(s);
		for(int t = 0; t < 4; t++)
			guest_tick(s);
		check(inventory_count_of(&s->player) == 1 && inventory_count_of(g) == 0,
			  "the host picked the item up");
		sc = dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(cx, cz));
		assert(sc);
		printf("     pickup after %u ticks: chunk modified %d (Beta: removal "
			   "never dirties)\n", ticks, (int)sc->modified);
		if(failures)
			return harness_result("test_checkpoint_order", which);
		/* The ordinary autosave, 200-tick interval. The first intervals fall
		 * inside Beta's 600-tick window (printed, not graded); the grade is
		 * the card after the sweep of the first interval armed >= 600 ticks
		 * after the chunk's last save. */
		s->autosave_ticks = 200;
		s->autosave_timer = 0;
		bool late = false;
		unsigned t = 0;
		for(; t < 2000 && !(late && !s->autosave_sweep); t++) {
			guest_tick(s);
			if(s->autosave_timer == 0) {
				const bool due = s->world_time >= base_time + 600;
				guest_card(cx, cz, &img);
				printf("     autosave armed at world time +%llu (%s)\n",
					   (unsigned long long)(s->world_time - base_time),
					   due ? "the chunk is due" : "inside Beta's 600-tick window");
				late |= due;
			}
		}
		/* The save batch publishes region headers every SAVE_BATCH_MAX_TICKS
		 * (server_local_state.h): let the production update close it. */
		for(int k = 0; k < 60; k++)
			guest_tick(s);
		/* level.dat goes through level_archive_save_background: barrier. */
		assert(level_archive_save(&s->level));
		printf("     sweep of the due interval done after %u ticks\n", t);
		check(late && !s->autosave_sweep, "a due autosave interval ran and its sweep finished");
		guest_card(cx, cz, &img);
		check(img.ground == 0 && img.host_inv == 1 && img.guest_inv == 0
				  && !img.journal_left,
			  "ordinary autosave >= 600 ticks after the pickup: the item is exactly once (host inventory)");
	} else if(move) {
		/* Sol R121 P1: the stack moves from A (saved with it) into the clean,
		 * entity-free chunk B AFTER the sweep is armed and before A is due,
		 * so A is rewritten (empty) by this same sweep. Only B's entry mark
		 * (Beta Chunk.addEntity, Chunk.java:353) makes B save-eligible; an
		 * interval-only mark left B skipped and the reload lost the stack. */
		const w_coord_t bx = cx - 1, bz = cz;
		struct server_chunk* bc = dict_server_chunks_get(s->worlds[0].chunks,
			S_CHUNK_ID(bx, bz));
		assert(bc);
		s->autosave_ticks = 0; /* no autosave until the setup below */
		while(s->world_time < base_time + 597)
			guest_tick(s);
		/* A sweep that lasts: up to 12 other resident chunks are dirty. */
		unsigned dirty = 0;
		dict_server_chunks_it_t it;
		for(dict_server_chunks_it(it, s->worlds[0].chunks);
			!dict_server_chunks_end_p(it) && dirty < 12;
			dict_server_chunks_next(it)) {
			int64_t id = dict_server_chunks_ref(it)->key;
			if(id == S_CHUNK_ID(cx, cz) || id == S_CHUNK_ID(bx, bz))
				continue;
			dict_server_chunks_ref(it)->value.modified = true;
			dirty++;
		}
		s->autosave_ticks = 100000;
		s->autosave_timer = 100000 - 1; /* arms on the next tick */
		guest_tick(s);
		const uint64_t armed_at = s->world_time - base_time;
		check(s->autosave_sweep, "setup: the sweep is armed and still running");
		sc = dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(cx, cz));
		bc = dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(bx, bz));
		printf("     armed at +%llu with %u dirty chunks: A (%d,%d) flagged %d, "
			   "B (%d,%d) flagged %d\n", (unsigned long long)armed_at, dirty,
			   (int)cx, (int)cz, (int)sc->has_entities, (int)bx, (int)bz,
			   (int)bc->has_entities);
		check(sc->has_entities && !bc->has_entities && armed_at < 600,
			  "setup: at the arm A holds the stack and is not yet due, B is clean");
		ground->teleport(ground, (vec3) {(float)(bx * 16 + 8.5), ground->pos[1],
										 (float)(bz * 16 + 8.5)});
		glm_vec3_zero(ground->vel);
		unsigned t = 0;
		for(; t < 400 && s->autosave_sweep; t++)
			guest_tick(s);
		bc = dict_server_chunks_get(s->worlds[0].chunks, S_CHUNK_ID(bx, bz));
		printf("     sweep done %u ticks after the move (+%llu); B flagged %d\n",
			   t, (unsigned long long)(s->world_time - base_time),
			   (int)bc->has_entities);
		check(!s->autosave_sweep && s->world_time >= base_time + 600,
			  "the sweep ran past A's due time and finished");
		/* The save batch publishes region headers every SAVE_BATCH_MAX_TICKS
		 * (server_local_state.h): let the production update close it. */
		for(int k = 0; k < 60; k++)
			guest_tick(s);
		assert(level_archive_save(&s->level));
		guest_card(cx, cz, &img);
		uint32_t a_crc = 0;
		bool a_on = false, b_on = false;
		unsigned a_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD,
											cx, cz, &a_on, &a_crc);
		unsigned b_items = disk_chunk_items(s_guest_cut, WORLD_DIM_OVERWORLD,
											bx, bz, &b_on, NULL);
		printf("     card: A record %s items %u, B record %s items %u\n",
			   a_crc != crc ? "rewritten" : "old", a_items,
			   b_on ? "present" : "absent", b_items);
		check(a_crc != crc && a_items == 0,
			  "A was rewritten by this sweep after the stack left");
		check(a_items + b_items == 1 && b_items == 1 && img.host_inv == 0
				  && img.guest_inv == 0 && !img.journal_left,
			  "the moved stack is exactly once on the card (in B)");
	} else {
		s->autosave_ticks = 100;
		s->autosave_timer = 0;
		s_autosave_payloads = 0;
		region_archive_test_trace(autosave_trace);
		uint64_t last = base_time, min_gap = UINT64_MAX, max_gap = 0;
		unsigned rewrites = 0, intervals = 0;
		for(unsigned t = 0; t < 1400; t++) {
			guest_tick(s);
			if(s->autosave_timer == 0)
				intervals++;
			uint32_t now = live_record_crc(&s->worlds[0], cx, cz);
			if(now != crc) {
				const uint64_t gap = s->world_time - last;
				sc = dict_server_chunks_get(s->worlds[0].chunks,
					S_CHUNK_ID(cx, cz));
				printf("     chunk rewritten at +%llu, %llu ticks after its "
					   "previous save (modified now %d)\n",
					   (unsigned long long)(s->world_time - base_time),
					   (unsigned long long)gap, sc ? (int)sc->modified : -1);
				rewrites++;
				if(gap < min_gap) min_gap = gap;
				if(gap > max_gap) max_gap = gap;
				last = s->world_time;
				crc = now;
			}
		}
		region_archive_test_trace(NULL);
		printf("     %u rewrites of the stack chunk in 1400 ticks; %u chunk "
			   "record writes over %u autosave intervals\n", rewrites,
			   s_autosave_payloads, intervals);
		check(rewrites >= 1, "the entity-only chunk is rewritten by the ordinary autosave");
		check(rewrites <= 2 && (rewrites == 0 || min_gap >= 600),
			  "never sooner than Beta's 600 ticks after its previous save");
		check(rewrites == 0 || max_gap <= 600 + 100 + 20,
			  "at the first interval after it is due (600 + interval + sweep)");
		guest_card(cx, cz, &img);
		check(guest_old_image(&img), "the card still holds the stack once on the ground");
	}
	test_fixture_rm_rf(s_guest_cut);
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}

/* ---- PICKUP-WII-ROW: pickup_reload_3m's device half, run on the PC ------ */
/* The test-profile hook in server_local.c (server_local_pickup_row),
 * armed exactly as main arms it, on a world shaped like the Wii's fresh "+new"
 * one (world time 0, every resident chunk generated: modified, never saved),
 * through the production update and the production autosave:
 *   autosave_pickup_row  one stack of PICKUP_ROW_N lies at the standing host
 *                        and is HELD on the ground until the host's chunk was
 *                        saved with it; then the production pickup takes it
 *                        (no block edit); a later sweep writes that chunk
 *                        entity-only; the "pickup_row" lines say all of it.
 * The rows are read back from stdout (the PC observer transport), in the
 * exact format tools/pickup_reload_evidence.py grades. */
struct pickup_row {
	unsigned wt, sp, inv, gnd, he, mod, lst, ew, pw, us;
};
static int pickup_row_main(const char* which) {
	harness_init();
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	body_stand_at(s->guest_actor, s->player.x + 6.0, s->player.z);
	printf("     fixture world time %llu, finished_loading %d, has_pos %d\n",
		   (unsigned long long)s->world_time, (int)s->player.finished_loading,
		   (int)s->player.has_pos);
	s->world_time = 0;
	unsigned resident = 0;
	dict_server_chunks_it_t it;
	for(dict_server_chunks_it(it, s->worlds[0].chunks);
		!dict_server_chunks_end_p(it); dict_server_chunks_next(it)) {
		struct server_chunk* c = &dict_server_chunks_ref(it)->value;
		c->modified = true;
		c->has_entities = false;
		server_chunk_note_save_time(c, 0);
		resident++;
	}
	s->autosave_ticks = 200;
	s->autosave_timer = 0;
	char tape[200];
	snprintf(tape, sizeof tape, "%s_pickup_rows.txt", split_path);
	fflush(stdout);
	int saved_out = dup(fileno(stdout));
	assert(saved_out >= 0 && freopen(tape, "w", stdout));
	server_local_pickup_row_arm(true);
	/* R143 P1: the hold must outlast the WRITE of the record and end only
	 * once the region index names it. Every tick with the stack on the
	 * ground: while the host chunk is dirty, unsaved or its save is still
	 * pending publication the stack must not be collectable; the card is
	 * read (a power cut there) at the first written-but-pending tick and at
	 * the first durable tick, where the hold ends. */
	snprintf(s_guest_cut, sizeof(s_guest_cut), "%s_cut", split_path);
	s_guest_ground_dim = WORLD_DIM_OVERWORLD;
	s_stack_id = PICKUP_ROW_ID;
	const w_coord_t cx = s->player.chunk_coord_x, cz = s->player.chunk_coord_z;
	unsigned pending_ticks = 0, hold_broken = 0, release_tick = 0;
	int card_pending = -1, card_release = -1;
	unsigned held = 0, picked_tick = 0;
	for(unsigned t = 0; t < 2600; t++) {
		guest_tick(s);
		const struct server_chunk* hc = dict_server_chunks_get(
			s->worlds[0].chunks, S_CHUNK_ID(cx, cz));
		const struct entity* stack_e = NULL;
		dict_entity_it_t eit;
		for(dict_entity_it(eit, s->entities); !dict_entity_end_p(eit);
			dict_entity_next(eit)) {
			const struct entity* e = dict_entity_ref(eit)->value;
			if(e && e->type == ENTITY_ITEM
			   && e->data.item.item.id == PICKUP_ROW_ID)
				stack_e = e;
		}
		if(hc && stack_e && !release_tick) {
			const bool written = server_chunk_last_save_time(hc) >= 2
				&& !hc->modified;
			if(!written || hc->save_pending) {
				if(stack_e->data.item.pickup_delay < 99)
					hold_broken++;
				if(written) {
					bool on = false;
					if(!pending_ticks++) {
						powercut_snapshot_copy_tree(split_path, s_guest_cut);
						card_pending = (int)disk_chunk_items(s_guest_cut,
							WORLD_DIM_OVERWORLD, cx, cz, &on, NULL);
					}
				}
			} else {
				bool on = false;
				release_tick = t + 1;
				powercut_snapshot_copy_tree(split_path, s_guest_cut);
				card_release = (int)disk_chunk_items(s_guest_cut,
					WORLD_DIM_OVERWORLD, cx, cz, &on, NULL);
			}
		}
		unsigned inv = 0;
		for(int k = 0; k < INVENTORY_SIZE; k++)
			if(s->player.inventory.items[k].id == PICKUP_ROW_ID)
				inv += s->player.inventory.items[k].count;
		if(!inv)
			held = t + 1;
		else if(!picked_tick)
			picked_tick = t + 1;
		if(picked_tick && t > picked_tick + 1400)
			break;
	}
	server_local_pickup_row_arm(false);
	for(int k = 0; k < 90; k++) /* unarmed: no further row */
		guest_tick(s);
	const unsigned end_time = (unsigned)s->world_time;
	assert(level_archive_save(&s->level)); /* level.dat is background IO */
	struct disk_image final_card;
	guest_card(cx, cz, &final_card);
	fflush(stdout);
	assert(dup2(saved_out, fileno(stdout)) >= 0);
	close(saved_out);

	struct pickup_row first = {0}, saved = {0}, picked = {0}, last = {0};
	unsigned rows = 0, bad = 0, ground_rows = 0;
	bool has_saved = false, has_picked = false, lvl_ok = true;
	FILE* f = fopen(tape, "r");
	assert(f);
	char line[512];
	while(fgets(line, sizeof line, f)) {
		struct pickup_row r;
		if(strncmp(line, "{\"event\":\"pickup_row\"", 21) != 0)
			continue;
		if(sscanf(line, "{\"event\":\"pickup_row\",\"v\":[%u,%u,%u,%u,%u,%u,"
				  "%u,%u,%u,%u],\"lvl\":\"",
				  &r.wt, &r.sp, &r.inv, &r.gnd, &r.he, &r.mod, &r.lst, &r.ew,
				  &r.pw, &r.us) != 10) {
			bad++;
			continue;
		}
		lvl_ok &= strstr(line, split_path) != NULL;
		printf("     %s", line);
		if(!rows++)
			first = r;
		if(r.sp != first.sp || (rows > 1 && r.wt != last.wt + 32))
			bad++;
		if(r.inv == 0 && r.gnd == PICKUP_ROW_N) {
			ground_rows++;
			if(has_picked)
				bad++;
			if(!has_saved && !r.mod && r.lst >= r.sp) {
				saved = r;
				has_saved = true;
			}
		} else if(r.inv == PICKUP_ROW_N && r.gnd == 0) {
			if(!has_picked) {
				picked = r;
				has_picked = true;
			}
			if(r.mod & 1u) /* bit 1 = a save pending publication */
				bad++;
		} else
			bad++;
		last = r;
	}
	fclose(f);
	remove(tape);
	printf("     %u resident chunks; %u rows (%u malformed/out of contract), "
		   "%u with the stack on the ground\n", resident, rows, bad,
		   ground_rows);
	printf("     spawn at world time %u; saved on the ground row wt %u (lst %u);"
		   " held %u ticks; picked row wt %u; last row wt %u pw %u ew %u "
		   "us %u he %u lst %u; world time at the end %u\n",
		   first.sp ? first.sp - 1 : 0, saved.wt, saved.lst, held, picked.wt,
		   last.wt, last.pw, last.ew, last.us, last.he, last.lst, end_time);
	check(rows >= 20 && bad == 0 && lvl_ok,
		  "one well-formed pickup_row every 32 ticks, naming the world");
	check(first.sp > 0 && first.sp <= 3 && first.inv == 0
			  && first.gnd == PICKUP_ROW_N && first.mod == 1,
		  "a fresh world gets ONE stack at the host, on the ground, chunk not yet saved");
	check(has_saved && has_picked && saved.wt < picked.wt
			  && saved.wt >= 200 && held > 200,
		  "the stack is held until the chunk was saved with it, then picked up");
	check(picked.pw == 0 && last.pw >= 1 && last.ew >= last.pw
			  && last.lst >= picked.wt + 400 && last.mod == 0,
		  "after the pickup the clean chunk is written entity-only by a later sweep");
	printf("     hold: %u tick(s) written-but-pending, card then holds %d; "
		   "released at tick %u, card then holds %d; %u tick(s) collectable "
		   "too early; final card ground %u host %u\n", pending_ticks,
		   card_pending, release_tick, card_release, hold_broken,
		   final_card.ground, final_card.host_inv);
	check(pending_ticks > 0 && hold_broken == 0 && release_tick > 0
			  && card_release == PICKUP_ROW_N && picked_tick > release_tick,
		  "R143: held through the pending publication; at release the card holds the stack");
	check(final_card.ground == 0 && final_card.host_inv == PICKUP_ROW_N,
		  "the card after the entity-only write: the stack exactly once (host inventory)");
	unsigned guest_has = 0;
	for(int k = 0; k < INVENTORY_SIZE; k++)
		if(s->guest_actor->inventory.items[k].id == PICKUP_ROW_ID)
			guest_has += s->guest_actor->inventory.items[k].count;
	check(guest_has == 0 && last.wt + 122 > end_time
			  && last.wt + 32 <= end_time,
		  "the guest took nothing; disarmed, the hook sends no further row");
	test_fixture_rm_rf(s_guest_cut);
	teardown(s);
	return harness_result("test_checkpoint_order", which);
}

int main(int argc, char** argv) {
	if(argc > 1 && !strcmp(argv[1], "autosave_pickup_row"))
		return pickup_row_main(argv[1]);
	if(argc > 1 && !strncmp(argv[1], "autosave_", 9))
		return autosave_main(argv[1]);
	if(argc > 1 && !strncmp(argv[1], "death_", 6))
		return death_main(argv[1]);
	if(argc > 1 && !strncmp(argv[1], "guest_", 6)) {
		guest_options(argc, argv);
		return guest_main(argv[1]);
	}
	/* "noundo": the same cases with the journal switched off (chunks first,
	 * level.dat last only). They must then FAIL: ctest runs this as
	 * test_checkpoint_order__needs_undo with WILL_FAIL. */
	bool noundo = argc > 1 && !strcmp(argv[1], "noundo");
	test_fixture_dir(noundo ? "test_checkpoint_order_noundo_world"
							: "test_checkpoint_order_world",
					 s_fixture_WORLD_ROOT, sizeof s_fixture_WORLD_ROOT);
	assert(clin_init());
	assert(svin_init());
	blocks_init();
	items_init();
	server_local_test_ckpt_undo_off(noundo);
	struct thread drain;
	thread_create(&drain, drain_client, NULL, 64);
	struct server_local server;
	unsigned inv = 0, n = 0;
	bool fresh = false;

	/* K1: the write of the pickup's own chunk fails. */
	saved_then_picked_up(&server);
	server_world_test_unsavable_chunk(true, 2, 2);
	assert(!server_local_test_checkpoint_live_world(&server, "k1"));
	server_world_test_unsavable_chunk(false, 2, 2);
	n = count_after_restart(&server, &inv, &fresh);
	printf("K1 pickup chunk fails -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K1");

	/* K2: another path flushing level.dat must not publish what the failed
	 * checkpoint staged. */
	saved_then_picked_up(&server);
	server_world_test_unsavable_chunk(true, 2, 2);
	assert(!server_local_test_checkpoint_live_world(&server, "k2"));
	server_world_test_unsavable_chunk(false, 2, 2);
	assert(level_archive_save(&server.level));
	n = count_after_restart(&server, &inv, NULL);
	printf("K2 failed checkpoint, later level.dat save -> restart: items %u (inventory %u)\n", n, inv);
	VERDICT(n == 1 && inv == 0, "K2");

	/* K3: the retry after the cause clears commits the whole new image. */
	saved_then_picked_up(&server);
	server_world_test_unsavable_chunk(true, 2, 2);
	assert(!server_local_test_checkpoint_live_world(&server, "k3"));
	server_world_test_unsavable_chunk(false, 2, 2);
	assert(server_local_test_checkpoint_live_world(&server, "k3_retry"));
	n = count_after_restart(&server, &inv, &fresh);
	printf("K3 retry -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 1 && fresh, "K3");

	/* K4 (Sol R61): the pickup's chunk IS written, ANOTHER chunk fails. */
	saved_then_picked_up(&server);
	server_world_test_unsavable_chunk(true, 0, 0);
	assert(!server_local_test_checkpoint_live_world(&server, "k4"));
	assert(noundo || !journal_exists());
	n = count_after_restart(&server, &inv, &fresh);
	printf("K4 another chunk fails -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K4");

	/* K4b: ... and the retry writes the put-back chunks again. */
	saved_then_picked_up(&server);
	server_world_test_unsavable_chunk(true, 0, 0);
	assert(!server_local_test_checkpoint_live_world(&server, "k4b"));
	server_world_test_unsavable_chunk(false, 0, 0);
	assert(server_local_test_checkpoint_live_world(&server, "k4b_retry"));
	n = count_after_restart(&server, &inv, &fresh);
	printf("K4b another chunk fails, retry -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 1 && fresh, "K4b");

	/* K5: every chunk is written, the real level.dat writer fails to write
	 * level.dat_new. */
	saved_then_picked_up(&server);
	level_archive_test_flush_fault(1);
	assert(!server_local_test_checkpoint_live_world(&server, "k5"));
	level_archive_test_flush_fault(0);
	assert(noundo || !journal_exists());
	n = count_after_restart(&server, &inv, &fresh);
	printf("K5 level.dat write fails -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K5");

	/* K5r: the rotation fails at its second rename (the writer puts the old
	 * level.dat back). */
	saved_then_picked_up(&server);
	level_archive_test_flush_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "k5r"));
	level_archive_test_flush_fault(0);
	n = count_after_restart(&server, &inv, &fresh);
	printf("K5r level.dat rotation fails -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K5r");

	/* K6: power cut after the chunk pass (no rollback ran; the load does). */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "k6"));
	assert(noundo || journal_exists());
	n = count_after_restart(&server, &inv, &fresh);
	printf("K6 power cut after the chunks -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K6");

	/* K7: power cut after the region barrier, before level.dat. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(3);
	assert(!server_local_test_checkpoint_live_world(&server, "k7"));
	n = count_after_restart(&server, &inv, &fresh);
	printf("K7 power cut before level.dat -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "K7");

	/* K8: power cut after level.dat, journal not yet removed: the new image
	 * is whole and the stale journal must NOT be applied. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(4);
	assert(!server_local_test_checkpoint_live_world(&server, "k8"));
	assert(noundo || journal_exists());
	n = count_after_restart(&server, &inv, &fresh);
	printf("K8 power cut after level.dat -> restart: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 1 && fresh, "K8");

	/* K9: a journal torn inside its header (cut while it was created: nothing
	 * was written behind it) is removed and changes nothing. */
	saved_then_picked_up(&server);
	assert(server_local_test_checkpoint_live_world(&server, "k9"));
	{
		char path[256];
		snprintf(path, sizeof(path), "%s/%s", WORLD_ROOT, CKPT_UNDO_NAME);
		FILE* f = fopen(path, "wb");
		assert(f && fwrite("CVXUN", 1, 5, f) == 5 && !fclose(f));
	}
	n = count_after_restart(&server, &inv, &fresh);
	printf("K9 torn journal header -> restart: items %u (inventory %u)\n", n, inv);
	VERDICT(n == 1 && inv == 1 && fresh, "K9");

	string_t dir;
	string_init_set_str(dir, WORLD_ROOT);
	struct level_archive la;
	bool refused = false;

	/* R1: cut before level.dat, then the world is RENAMED before it is ever
	 * loaded -- screen_rename_world.c's own sequence (create, write
	 * LevelName, save). The level writer refuses to replace level.dat while
	 * the journal exists (the rename does not happen; it works after the
	 * next load), so the journal's key survives. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "r1"));
	discard_server(&server);
	assert(level_archive_create(&la, dir));
	assert(level_archive_write(&la, LEVEL_NAME, "renamed"));
	bool wrote = level_archive_save(&la);
	level_archive_discard(&la);
	assert(noundo || (!wrote && journal_exists()));
	n = count_fresh(&inv, &fresh);
	printf("R1 cut, rename (%s), load: items %u (inventory %u)\n", wrote ? "written" : "refused", n, inv);
	VERDICT(n == 1 && inv == 0 && !fresh, "R1");

	/* R2: Save and quit with a second live world; the PRIMARY pass fails
	 * after the Nether was written. Its never-saved chunk must be gone. */
	saved_then_picked_up(&server);
	add_nether_world(&server);
	server_world_test_unsavable_chunk(true, 0, 0);
	assert(!server_local_test_checkpoint_live_world(&server, "unload"));
	n = count_after_restart(&server, &inv, &fresh);
	bool nether = nether_chunk_on_disk();
	printf("R2 second world saved, primary chunk fails -> restart: items %u (inventory %u) nether chunk on disk %d\n", n, inv, nether);
	VERDICT(n == 1 && inv == 0 && !fresh && !nether, "R2");

	/* R2b: the good Save and quit writes it (R2 is not vacuous). */
	saved_then_picked_up(&server);
	add_nether_world(&server);
	assert(server_local_test_checkpoint_live_world(&server, "unload"));
	n = count_after_restart(&server, &inv, &fresh);
	nether = nether_chunk_on_disk();
	printf("R2b second world, good pass -> restart: items %u (inventory %u) nether chunk on disk %d\n", n, inv, nether);
	VERDICT(n == 1 && inv == 1 && fresh && nether, "R2b");

	/* R3: the pickup's chunk is stored as a valid type-1 gzip record; it is
	 * written by the pass, another chunk fails. */
	s_gzip_ground = true;
	saved_then_picked_up(&server);
	s_gzip_ground = false;
	server_world_test_unsavable_chunk(true, 0, 0);
	assert(!server_local_test_checkpoint_live_world(&server, "r3"));
	n = count_after_restart(&server, &inv, &fresh);
	printf("R3 gzip record, another chunk fails -> restart: items %u (inventory %u)\n", n, inv);
	VERDICT(n == 1 && inv == 0 && !fresh, "R3");

	/* R4: the journal cannot be read (EIO, not ENOENT): the load is refused
	 * and the journal kept; the next load undoes the save. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "r4"));
	discard_server(&server);
	ckpt_undo_test_fault(1);
	assert(!ckpt_undo_level_open(&la, dir, &refused) && refused);
	assert(noundo || journal_exists());
	n = count_fresh(&inv, &fresh);
	printf("R4 journal EIO -> load refused, next load: items %u (inventory %u)\n", n, inv);
	VERDICT(n == 1 && inv == 0 && !fresh, "R4");

	/* T: a torn TAIL entry (cut while a before-image was appended: its chunk
	 * was never published). Every whole entry is still put back. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "t"));
	discard_server(&server);
	if(!noundo) {
		char path[256];
		snprintf(path, sizeof(path), "%s/%s", WORLD_ROOT, CKPT_UNDO_NAME);
		FILE* f = fopen(path, "ab");
		static const unsigned char torn[] = {
			'C', 'K', 'U', 'E', 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 3,
			0, 0, 0, 1, 0, 0, 0, 100, 1, 2, 3, 4, 0, 0, 0, 96, 2, 9};
		assert(f && fwrite(torn, 1, sizeof(torn), f) == sizeof(torn)
			   && !fclose(f));
	}
	n = count_fresh(&inv, &fresh);
	printf("T torn journal tail -> load: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "T");

	/* D: a power cut DURING the restore (one entry back, nothing synced,
	 * journal kept); the next load runs the whole restore again. */
	saved_then_picked_up(&server);
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "d"));
	discard_server(&server);
	ckpt_undo_test_fault(2);
	refused = false;
	if(ckpt_undo_level_open(&la, dir, &refused))
		level_archive_discard(&la);
	ckpt_undo_test_fault(0);
	assert(noundo || (refused && journal_exists()));
	n = count_fresh(&inv, &fresh);
	printf("D cut during the restore -> next load: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "D");
	string_clear(dir);

	/* X (Sol R81): the Overworld and the Nether both write chunk (2,2) in one
	 * pass (the Nether's first) and the pass fails: BOTH before-images go
	 * back. Keyed by (x,z) alone the Nether's capture hid the Overworld's and
	 * the pickup was lost. Xb: the good pass writes both. */
	for(int good = 0; good < 2; good++) {
		saved_then_picked_up(&server);
		add_nether_world_at(&server, 2, 2);
		assert(server_world_checkpoint_chunks(&server.worlds[1])
			   && server_world_sync_regions(&server.worlds[1]));
		uint32_t before = live_record_crc(&server.worlds[1], 2, 2), after = 0;
		(void)server_world_set_block_silent(
			&server.worlds[1], 2 * 16 + 5, 69, 2 * 16 + 5,
			(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
		struct server_chunk* twin = dict_server_chunks_get(
			server.worlds[1].chunks, S_CHUNK_ID(2, 2));
		assert(twin);
		twin->modified = true;
		if(!good)
			server_world_test_unsavable_chunk(true, 0, 0);
		bool passed = server_local_test_checkpoint_live_world(&server, "unload");
		assert(passed == (good != 0));
		n = count_after_restart(&server, &inv, &fresh);
		bool twin_on_disk = false;
		(void)disk_chunk_items(WORLD_ROOT, WORLD_DIM_NETHER, 2, 2, &twin_on_disk,
							   &after);
		printf("%s same (x,z) in both dimensions, %s -> restart: items %u (inventory %u) fresh chunk on disk %d nether record %s\n",
			   good ? "Xb" : "X", good ? "good pass" : "another chunk fails", n,
			   inv, fresh, !twin_on_disk ? "MISSING" : after == before ? "old" : "new");
		if(good)
			VERDICT(n == 1 && inv == 1 && fresh && twin_on_disk && after != before, "Xb");
		else
			VERDICT(n == 1 && inv == 0 && !fresh && twin_on_disk && after == before, "X");
	}

	/* P: a true power cut in the middle of the load-side restore, swept over
	 * every step of it (power_cut_sweep), then the real loader on the save
	 * itself. */
	saved_then_picked_up(&server);
	/* Four more written chunks: the journal holds five stored records of one
	 * region file and one chunk that had none. */
	for(int k = 0; k < 5; k++) {
		s_cut_before[k] = live_record_crc(&server.worlds[0], k, k);
		if(k == 2)
			continue;
		(void)server_world_set_block_silent(
			&server.worlds[0], k * 16 + 3, 69, k * 16 + 3,
			(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
		struct server_chunk* edited = dict_server_chunks_get(
			server.worlds[0].chunks, S_CHUNK_ID(k, k));
		assert(edited);
		edited->modified = true;
	}
	server_local_test_ckpt_fault(2);
	assert(!server_local_test_checkpoint_live_world(&server, "p"));
	discard_server(&server);
	if(!noundo)
		power_cut_sweep();
	n = count_fresh(&inv, &fresh);
	printf("P the cut save itself -> load: items %u (inventory %u) fresh chunk on disk %d\n", n, inv, fresh);
	VERDICT(n == 1 && inv == 0 && !fresh, "P");

	/* M: three-record cut save; damage middle payload while keeping last
	 * record complete -> load refused, journal kept, zero partial rollback;
	 * restoring original journal rolls back all three chunks + item totals. */
	if(!noundo) {
		saved_then_picked_up(&server);
		uint32_t before3[3];
		for(int k = 0; k < 3; k++) {
			before3[k] = live_record_crc(&server.worlds[0], k, k);
			if(k == 2)
				continue; /* (2,2) already modified by pick_up */
			(void)server_world_set_block_silent(
				&server.worlds[0], k * 16 + 3, 69, k * 16 + 3,
				(struct block_data) {.type = BLOCK_STONE, .metadata = 0});
			struct server_chunk* edited = dict_server_chunks_get(
				server.worlds[0].chunks, S_CHUNK_ID(k, k));
			assert(edited);
			edited->modified = true;
		}
		server_local_test_ckpt_fault(2);
		assert(!server_local_test_checkpoint_live_world(&server, "m"));
		discard_server(&server);
		corrupt_journal_cases(before3);
		n = count_fresh(&inv, &fresh);
		bool all_restored = true;
		for(int k = 0; k < 3; k++) {
			bool there = false;
			uint32_t crc = 0;
			(void)disk_chunk_items(WORLD_ROOT, WORLD_DIM_OVERWORLD, k, k,
								   &there, &crc);
			if(!there || crc != before3[k])
				all_restored = false;
		}
		printf("M restored original journal -> items %u (inventory %u) fresh=%d all3=%d journal=%d\n",
			   n, inv, fresh, all_restored, journal_exists());
		VERDICT(n == 1 && inv == 0 && !fresh && all_restored
				&& !journal_exists(), "M original restore");
	}

	test_fixture_dir_cleanup(WORLD_ROOT);
	drain_run = 0;
	thread_join(&drain);
	if(s_failures) {
		printf("test_checkpoint_order%s: %u case(s) FAILED\n",
			   noundo ? " (noundo)" : "", s_failures);
		return 1;
	}
	printf("test_checkpoint_order: ALL OK\n");
	return 0;
}
