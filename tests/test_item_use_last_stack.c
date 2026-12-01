/* Beta 1.7.3 ItemPainting/ItemRecord.onItemUse consume one item;
 * NetServerHandler.handlePlace:342-343 clears the exhausted current slot.
 * Exercise the real place RPC, including its creative snapshot restore. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include "block/blocks.h"
#include "entity/entity.h"
#include "item/inventory.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/inventory_logic.h"
#include "network/server_interface.h"
#include "network/server_jukebox.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "platform/thread.h"
#include "support/test_fixture_dir.h"
#include "util.h"

static struct server_local s;
static atomic_bool drain_run = true;
static size_t slot;
#define Y 100

static void* drain_entry(void* arg) {
	(void)arg;
	while(atomic_load(&drain_run)) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static void set(int x, int z, int type) {
	assert(server_world_set_block(&s.worlds[0], x, Y, z,
		(struct block_data) {.type = type}));
}

static void click(int x, int z) {
	s.player.x = x + 0.5;
	s.player.y = Y;
	s.player.z = z + 2.5;
	struct server_rpc call = {
		.type = SRPC_BLOCK_PLACE,
		.payload.block_place = {.x = x, .y = Y, .z = z, .side = SIDE_BACK},
	};
	server_local_test_process_rpc(&s, &call);
}

static unsigned paintings(void) {
	unsigned count = 0;
	dict_entity_it_t it;
	for(dict_entity_it(it, s.entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_PAINTING)
			count++;
	}
	return count;
}

static void expect_held(struct item_data expected) {
	struct item_data held = s.player.inventory.items[slot];
	assert(held.id == expected.id);
	assert(held.count == expected.count);
	assert(held.durability == expected.durability);
}

static void expect_record(int x, int expected) {
	int32_t* record = jukebox_te_lookup(&s, x, Y, 20);
	assert(record && *record == expected);
	struct block_data block;
	assert(server_world_get_block(&s.worlds[0], x, Y, 20, &block));
	assert(block.type == BLOCK_JUKEBOX);
	assert(block.metadata == (expected != 0));
}

static void test_painting(bool creative, int x) {
	s.creative_mode = creative;
	/* One backing block admits only a 1x1 painting. Separate targets ensure
	 * the second click could succeed if an exhausted stack reached the hook. */
	set(x, 8, BLOCK_STONE);
	set(x + 5, 8, BLOCK_STONE);
	struct item_data initial = {.id = ITEM_PAINTING, .count = 1,
		.durability = 7};
	s.player.inventory.items[slot] = initial;
	unsigned before = paintings();
	click(x, 8);
	assert(paintings() == before + 1);
	expect_held(creative ? initial : (struct item_data) {0});
	click(x + 5, 8);
	assert(paintings() == before + (creative ? 2 : 1));
	expect_held(creative ? initial : (struct item_data) {0});
	if(!creative) {
		/* Backstop: a stale occupied zero-count slot must never use an item. */
		initial.count = 0;
		s.player.inventory.items[slot] = initial;
		click(x + 5, 8);
		assert(paintings() == before + 1);
		expect_held(initial);
	}
	printf("PASS painting %s: last stack, second click, %s\n",
		creative ? "creative" : "survival",
		creative ? "stack restored" : "empty slot and stale-zero backstop");
}

static void test_record(bool creative, int x, int id) {
	s.creative_mode = creative;
	set(x, 20, BLOCK_JUKEBOX);
	set(x + 4, 20, BLOCK_JUKEBOX);
	assert(jukebox_te_register(&s, x, Y, 20) >= 0);
	assert(jukebox_te_register(&s, x + 4, Y, 20) >= 0);
	struct item_data initial = {.id = id, .count = 1, .durability = 7};
	s.player.inventory.items[slot] = initial;
	click(x, 20);
	expect_record(x, id);
	expect_held(creative ? initial : (struct item_data) {0});
	click(x + 4, 20);
	expect_record(x, id);
	expect_record(x + 4, creative ? id : 0);
	expect_held(creative ? initial : (struct item_data) {0});
	if(!creative) {
		initial.count = 0;
		s.player.inventory.items[slot] = initial;
		click(x + 4, 20);
		expect_record(x + 4, 0);
		expect_held(initial);
	}
	printf("PASS record %d %s: last stack, second jukebox, %s\n", id,
		creative ? "creative" : "survival",
		creative ? "stack restored" : "empty slot and stale-zero backstop");
}

int main(void) {
	char root[128];
	test_fixture_dir("test_item_use_last_stack_tmp", root, sizeof(root));
	assert(clin_init());
	assert(svin_init());
	blocks_init();
	items_init();
	MKDIR(root);
	MKDIR(test_fixture_join(root, "/region"));
	string_t level;
	string_init_set_str(level, root);
	assert(server_local_te_tables_init(&s));
	server_world_create(&s.worlds[0], level, WORLD_DIM_OVERWORLD, 4242, true);
	string_clear(level);
	s.worlds[0].session = &s;
	s.worlds[0].local = &s;
	s.scheduled_tick_budget = 0;
	rand_gen_seed(&s.rand_src);
	dict_entity_init(s.entities);
	assert(inventory_create(&s.player.inventory, &inventory_logic_player,
		&s, &s.player, INVENTORY_SIZE, 0, 0, 0));
	s.player.active_inventory = &s.player.inventory;
	s.player.health = MAX_PLAYER_HEALTH;
	s.player.has_pos = true;
	s.player.finished_loading = true;
	slot = INVENTORY_SLOT_HOTBAR + inventory_get_hotbar(&s.player.inventory);
	struct thread drain;
	assert(thread_create(&drain, drain_entry, NULL, 64));
	for(int cz = 0; cz <= 1; cz++)
		for(int cx = 0; cx <= 3; cx++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(&s.worlds[0], cx, cz, &sc) && sc);
		}
	test_painting(false, 8);
	test_painting(true, 24);
	test_record(false, 8, ITEM_RECORD_13);
	test_record(true, 24, ITEM_RECORD_13);
	test_record(false, 40, ITEM_RECORD_CAT);
	test_record(true, 52, ITEM_RECORD_CAT);
	atomic_store(&drain_run, false);
	thread_join(&drain);
	test_fixture_dir_cleanup(root);
	puts("PASS test_item_use_last_stack");
	return 0;
}
