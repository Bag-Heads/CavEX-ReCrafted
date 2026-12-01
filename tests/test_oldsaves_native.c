/* GPL-3.0-or-later. OLDSAVES B1b/B1c/B4. Only operates on runner-owned
 * scratch copies. The Python runner independently checks every decoded byte
 * and all NBT fields; this driver exercises the actual current archive and
 * server open/save paths. No fixture is captured from a personal save. */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "block/blocks.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/entity_archive.h"
#include "network/inventory_logic.h"
#include "network/level_archive.h"
#include "network/region_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_guest.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "network/tile_entities_nbt.h"
#include "network/tile_entities_store.h"
#include "game/achievements/achievements_persist.h"
#include "platform/thread.h"

#define REQUIRE(c) do { if(!(c)) { \
	fprintf(stderr, "OLDSAVES native:%d: %s\n", __LINE__, #c); exit(1); \
} } while(0)

static struct server_local server;
static struct stats_profile stats;

static uint64_t digest(uint64_t h, const void* p, size_t n) {
	return crc32((uLong)h, p, (uInt)n);
}

static void player_dump(FILE* out, const char* label,
						const struct server_player* p) {
	fprintf(out, "%s %.17g %.17g %.17g %.9g %.9g %d %d\n", label,
		p->x, p->y, p->z, (double)p->rx, (double)p->ry, p->dimension,
		(int)p->health);
	for(size_t i = 0; i < p->inventory.capacity; i++) {
		struct item_data it = p->inventory.items[i];
		fprintf(out, "I %s %zu %u %u %u\n", label, i,
			(unsigned)it.id, (unsigned)it.count, (unsigned)it.durability);
	}
}

static void* drain(void* arg) {
	(void)arg;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

/* Read EVERY allocated chunk before the server can repair/regenerate one.
 * Plan coordinates come from independently validated region headers. */
static void census(const char* world, const char* plan, FILE* out) {
	FILE* f = fopen(plan, "r"); REQUIRE(f);
	string_t root; string_init_set_str(root, world);
	int dim, rx, rz, cx, cz;
	int prev_dim = 999, prev_rx = 0, prev_rz = 0;
	struct region_archive ra;
	while(fscanf(f, "%d %d %d %d %d", &dim, &rx, &rz, &cx, &cz) == 5) {
		if(dim != prev_dim || rx != prev_rx || rz != prev_rz) {
			if(prev_dim != 999) REQUIRE(region_archive_destroy(&ra));
			REQUIRE(region_archive_create(&ra, root, rx, rz, dim));
			prev_dim = dim; prev_rx = rx; prev_rz = rz;
		}
		struct server_chunk sc = {0};
		struct chunk_tile_entities te = {0};
		struct chunk_entities entities = {0};
		REQUIRE(region_archive_get_chunk(&ra, cx, cz, &sc, &te, &entities));
		REQUIRE(!region_archive_chunk_recovered(&ra, cx, cz));
		uint64_t h = 0;
		h = digest(h, sc.ids, 32768);
		h = digest(h, sc.metadata, 16384);
		h = digest(h, sc.lighting_sky, 16384);
		h = digest(h, sc.lighting_torch, 16384);
		h = digest(h, sc.heightmap, 256);
		fprintf(out, "C %d %d %d %016" PRIx64 " %d %d %zu\n",
			dim, cx, cz, h, te.n_chest, te.n_sign, entities.count);
		tile_entities_parse_free(&te); chunk_entities_free(&entities);
		server_chunk_arrays_free(&sc);
	}
	if(prev_dim != 999) REQUIRE(region_archive_destroy(&ra));
	REQUIRE(feof(f)); REQUIRE(fclose(f) == 0); string_clear(root);
}

static uint32_t stats_clock(void) { return 1234567890u; }

static void golden_live_tiles(void) {
	unsigned chests = 0, signs = 0;
	for(int i = 0; i < server.te_rows[TE_KIND_CHEST]; i++) {
		if(server.chest_pos[i].y < 0) continue;
		REQUIRE(server.chest_pos[i].x == 4 && server.chest_pos[i].y == 65
			&& server.chest_pos[i].z == 4);
		REQUIRE(server.chest_items[i][0].id == 264
			&& server.chest_items[i][0].count == 13);
		REQUIRE(server.chest_items[i][26].id == 257
			&& server.chest_items[i][26].count == 1
			&& server.chest_items[i][26].durability == 42);
		for(size_t k = 1; k < 54; k++)
			if(k != 26) REQUIRE(server.chest_items[i][k].id == 0);
		chests++;
	}
	char expected[64]; memset(expected, ' ', sizeof expected);
	const char* lines[] = {"Old save", "Exact inventory", "Line three", "Forever"};
	for(int k = 0; k < 4; k++) memcpy(expected + 16*k, lines[k], strlen(lines[k]));
	for(int i = 0; i < server.te_rows[TE_KIND_SIGN]; i++) {
		if(server.sign_pos[i].y < 0) continue;
		REQUIRE(server.sign_pos[i].x == 6 && server.sign_pos[i].y == 65
			&& server.sign_pos[i].z == 4);
		REQUIRE(!memcmp(server.sign_texts[i], expected, sizeof expected));
		signs++;
	}
	REQUIRE(chests == (server.guest_actor ? 2u : 1u) && chests == signs);
}

/* PR-SAVE-B "shapes" mode: report whether each imported odd-shape stack loaded
 * as an ordinary (movable) stack, then MOVE them to other slots the way a
 * player would and let the normal unload checkpoint save them. Player disk
 * slots 1..5 are runtime 37..41; they move to disk/runtime 20..23. Chest slots
 * 1..4 move to 10..13; slot 5 (id 0) stays. The Python runner checks the
 * saved files against Beta's reader/writer. */
static void item_shapes_move(FILE* out) {
	struct item_data* inv = server.player.inventory.items;
	for(size_t k = 37; k <= 41; k++)
		fprintf(out, "N P %zu %u %u %u %d\n", k, (unsigned)inv[k].id,
			(unsigned)inv[k].count, (unsigned)inv[k].durability,
			item_data_pinned(&inv[k]) ? 1 : 0);
	for(size_t k = 0; k < 4; k++) {
		REQUIRE(!inv[20 + k].id);
		inv[20 + k] = inv[37 + k];
		inv[37 + k] = (struct item_data) {0};
	}
	unsigned moved = 0;
	for(int i = 0; i < server.te_rows[TE_KIND_CHEST]; i++) {
		if(server.chest_pos[i].y < 0 || server.chest_pos[i].x != 4
		   || server.chest_pos[i].y != 65 || server.chest_pos[i].z != 4)
			continue;
		struct item_data* ch = server.chest_items[i];
		for(size_t k = 1; k <= 5; k++)
			fprintf(out, "N C %d %zu %u %u %u %d\n", i, k, (unsigned)ch[k].id,
				(unsigned)ch[k].count, (unsigned)ch[k].durability,
				item_data_pinned(&ch[k]) ? 1 : 0);
		/* Only the overworld chest (the live chunk below) is moved. */
		if(moved) continue;
		for(size_t k = 0; k < 4; k++) {
			REQUIRE(!ch[10 + k].id);
			ch[10 + k] = ch[1 + k];
			ch[1 + k] = (struct item_data) {0};
		}
		moved++;
	}
	REQUIRE(moved == 1);
	REQUIRE(fflush(out) == 0);
}

static void profile_roundtrip(const char* dir) {
	enum stats_load_status status;
	stats_profile_load(dir, "synthetic", &stats, &status);
	REQUIRE(status == STATS_LOAD_OK);
	REQUIRE(stats.general[stat_general_index(2010)].local == 123);
	REQUIRE(stats.general[stat_general_index(2010)].remote == 456);
	REQUIRE(stats.mine[1].local == 789);
	REQUIRE(stats.mine[1].remote == 12);
	stats_set_clock(stats_clock);
	REQUIRE(stats_profile_save(dir, &stats) == STATS_SAVE_OK);
}

int main(int argc, char** argv) {
	/* world, chunk plan, private output, mode [stats dir]. The caller guards
	 * paths; native stdout may contain level names and is always captured. */
	REQUIRE(argc == 5 || argc == 6);
	FILE* out = fopen(argv[3], "w"); REQUIRE(out);
	blocks_init(); items_init();
	census(argv[1], argv[2], out);
	string_t root; string_init_set_str(root, argv[1]);
	struct level_archive level;
	REQUIRE(level_archive_create(&level, root));
	REQUIRE(!level.lossless_blocked);
	level_archive_discard(&level);
	REQUIRE(clin_init() && svin_init());
	static struct thread consumer;
	REQUIRE(thread_create(&consumer, drain, NULL, 64));
	server_local_test_create_without_thread(&server,
		false, false, false, false, false, false, false);
	server.paused = true;
	REQUIRE(server_local_load_world_impl(&server, root));
	server_local_test_finish_load_inventory(&server);
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	server.player.finished_loading = true;
	player_dump(out, "P", &server.player);
	if(nbt_find_by_path(server.level.data, ".Data.CaveWiiGuest")) {
		struct server_rpc_source source;
		REQUIRE(server_local_guest_create(&server, &source));
		REQUIRE(server.guest_actor);
		player_dump(out, "G", server.guest_actor);
		if(strcmp(argv[4], "roundtrip") != 0) {
			struct server_world* w = server_local_world_of(&server, server.guest_actor);
			struct server_chunk* sc = NULL;
			REQUIRE(w);
			if(!server_world_is_chunk_loaded(w, 0, 0))
				REQUIRE(server_world_load_chunk(w, 0, 0, &sc));
		}
		/* Restore/checkpoint without gameplay ticks or a client UI. */
		server.guest_confirmed = true;
		REQUIRE(server_local_guest_checkpoint(&server));
	}
	bool shapes = strcmp(argv[4], "shapes") == 0;
	if(strcmp(argv[4], "roundtrip") != 0 && !shapes) golden_live_tiles();
	/* Schema test modifies one block, causing a real current-code chunk save.
	 * Corpus runs leave every block untouched. */
	if(strcmp(argv[4], "edit") == 0 || shapes) {
		struct server_chunk* sc = NULL;
		struct server_world* w = server_local_world_of(&server, &server.player);
		REQUIRE(w);
		if(!server_world_is_chunk_loaded(w, 0, 0))
			REQUIRE(server_world_load_chunk(w, 0, 0, &sc));
		else
			sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(0, 0));
		REQUIRE(sc);
		if(shapes) item_shapes_move(out);
		else sc->ids[(12 << 11) | (12 << 7) | 65] = BLOCK_BRICKS;
		sc->modified = true;
	}
	REQUIRE(server_local_unload_world_impl(&server, true));
	REQUIRE(region_save_failure_count() == 0);
	if(argc == 6) profile_roundtrip(argv[5]);
	string_clear(root); REQUIRE(fclose(out) == 0);
	puts("OLDSAVES native PASS");
	return 0;
}
