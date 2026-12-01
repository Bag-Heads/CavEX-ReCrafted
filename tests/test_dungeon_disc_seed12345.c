/* GPL-3.0-or-later. Dungeon chests can hold music discs, like Beta.
 *
 * Beta WorldGenDungeons.pickCheckLootItem (WorldGenDungeons.java:107-110):
 * an eleven-way roll; case 9 with a further 1-in-10 draw yields one disc,
 * record13's item id plus a 0..1 draw -- record "13" (Item.java:112, id 2000+256 = 2256) or "cat" (:113, 2257),
 * stack size 1 (ItemRecord.java:9 maxStackSize = 1), damage 0. The chest is
 * filled by 8 rolls, each non-null stack stored at
 * `nextInt(getSizeInventory())` = nextInt(27) (WorldGenDungeons.java:84-88,
 * TileEntityChest.java:6), later rolls overwriting earlier slots.
 *
 * Until 2026-11-06 source/worldgen/populate.c consumed the disc roll's RNG
 * but stored no item ("unrepresentable"), so CaveWii dungeon chests never
 * held a disc: a Bucket A world difference found by the real-Beta map trace
 * (mapfill/ORACLE-RESULT.md): seed 12345, chest (29,33,-2), slot 9 = 2256.
 *
 * This test pins that chest (and its neighbour) from the engine's own
 * provider on seed 12345: the quadrant (1,-1) dungeon's RNG is seeded per
 * chunk, so the loot does not depend on how the surrounding chunks arrived.
 * Expected slots are the real Beta 1.7.3 jar's (tape ow-seed12345-c0_0-s3-t48,
 * TAPE-DIGESTS.json), transcribed here so no tape is needed. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "item/items.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "platform/thread.h"
#include "worldgen/worldgen.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

static struct server_local session;

static void* consume(void* unused) {
	(void)unused;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

struct slot { int slot, id, count, damage; };
/* Beta 1.7.3, seed 12345, quadrant (1,-1): two dungeon chests. */
static const struct slot chest_a[] = {{0, 331, 3, 0}, {2, 351, 1, 3}, {3, 329, 1, 0}, {4, 329, 1, 0}, {6, 331, 3, 0}, {9, 2256, 1, 0}};
static const struct slot chest_b[] = {{0, 351, 1, 3}, {5, 325, 1, 0}, {12, 265, 1, 0}, {15, 297, 1, 0}, {17, 296, 1, 0}, {18, 351, 1, 3}};

static int check_chest(struct server_world* w, int x, int y, int z, const struct slot* want, size_t n) {
	struct te_store st = server_world_tile_store(w);
	int row = te_store_find(&st, TE_KIND_CHEST, x, y, z);
	if(row < 0) {
		printf("FAIL: no chest row at (%d,%d,%d)\n", x, y, z);
		return 1;
	}
	const struct item_data* items = st.chest_items + (size_t)row * (size_t)st.chest_slots;
	int bad = 0;
	for(int s = 0; s < 27; s++) {
		const struct slot* exp = NULL;
		for(size_t i = 0; i < n; i++) if(want[i].slot == s) exp = &want[i];
		int id = exp ? exp->id : 0, count = exp ? exp->count : 0, damage = exp ? exp->damage : 0;
		if(items[s].id != id || items[s].count != count || items[s].durability != damage) {
			bad++;
			printf("DIFF chest (%d,%d,%d) slot %d: cw id=%u count=%u dmg=%u, Beta id=%d count=%d dmg=%d\n",
				   x, y, z, s, items[s].id, items[s].count, items[s].durability, id, count, damage);
		}
	}
	return bad;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init() && svin_init());
	blocks_init();
	items_init();
	assert(items[ITEM_RECORD_13] && items[ITEM_RECORD_CAT]); /* registered items */
	assert(items[ITEM_RECORD_13]->max_stack == 1 && items[ITEM_RECORD_CAT]->max_stack == 1);
	struct thread drain;
	assert(thread_create(&drain, consume, NULL, 64));
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	char dir[256];
	test_fixture_dir("dungeon_disc_seed12345", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	memset(&session, 0, sizeof session);
	dict_entity_init(session.entities);
	assert(server_local_te_tables_init_heap(&session));
	string_t level;
	string_init_set_str(level, dir);
	struct server_world* w = &session.worlds[0];
	server_world_create(w, level, WORLD_DIM_OVERWORLD, 12345, false);
	string_clear(level);
	w->session = w->local = &session;
	jrand_set_seed(&w->rand, 12345);
	/* Quadrant (1,-1) populates once its 2x2 is resident (Beta
	 * ChunkProvider.java:52-66 eligibility); load a 4x4 around it. */
	for(int x = 0; x <= 3; x++)
		for(int z = -2; z <= 1; z++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(w, x, z, &sc) && sc);
		}
	struct server_chunk* origin = dict_server_chunks_get(w->chunks, S_CHUNK_ID(1, -1));
	assert(origin && origin->populated);
	int bad = check_chest(w, 29, 33, -2, chest_a, sizeof chest_a / sizeof *chest_a);
	bad += check_chest(w, 30, 33, -3, chest_b, sizeof chest_b / sizeof *chest_b);
	server_world_discard(w);
	dict_entity_clear(session.entities);
	te_grow_ctx_free(&session.te_grow);
	test_fixture_dir_cleanup(dir);
	if(bad) {
		printf("FAIL: %d dungeon chest slot(s) differ from Beta 1.7.3 (seed 12345, quadrant (1,-1))\n", bad);
		return 1;
	}
	puts("PASS: seed 12345 dungeon chests (29,33,-2) and (30,33,-3) match Beta slot for slot, music disc 2256 included");
	return 0;
}
