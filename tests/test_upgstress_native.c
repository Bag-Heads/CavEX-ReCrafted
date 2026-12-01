/* GPL-3.0-or-later. UPGSTRESS native leg. Operates only on a runner-owned
 * scratch copy of the "UPG Stress" fixture (tools/upgrade_stress_world.py).
 *
 * Opens the world with the real archive + server code, makes the chunks of a
 * Wii-sized load square resident around every joined player (the Wii's
 * MAX_VIEW_DISTANCE is 5, the PC build's is 10, so the square is loaded here
 * by hand), joins the saved split guest, runs N passes of the production
 * entity / dropped-item / furnace / spawner ticks, checkpoints the guest and
 * leaves through server_local_unload_world_impl (the Save and quit path).
 * tests/test_upgrade_stress.py compares the files before and after.
 *
 * Not run here: the player's own physics (there is no client to report
 * onGround, so server_local_tick_actor_knockback would integrate a free fall
 * into the saved Motion), the world clock, weather, natural
 * spawning and random block ticks. The real-Wii run covers those. */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "block/blocks.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/complex_block_archive.h"
#include "network/entity_archive.h"
#include "network/level_archive.h"
#include "network/map_data.h"
#include "network/map_data_archive.h"
#include "network/map_idcounts.h"
#include "network/region_archive.h"
#include "network/server_furnace.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_guest.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "network/server_transfer.h"
#include "network/tile_entities_nbt.h"
#include "network/tile_entities_store.h"
#include "network/window_registry.h"
#include "network/inventory_logic.h"
#include "game/achievements/achievements_persist.h"
#include "platform/thread.h"

#define REQUIRE(c) do { if(!(c)) { \
	fprintf(stderr, "UPGSTRESS native:%d: %s\n", __LINE__, #c); exit(1); \
} } while(0)

static struct server_local server;

static void* drain(void* arg) {
	(void)arg;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

static int chunk_of(double v) {
	int b = (int)(v < 0 ? v - 1.0 : v);
	return b >= 0 ? b / 16 : -((15 - b) / 16);
}

/* Make the (2r+1)^2 square around the actor resident; returns the count. */
static int load_square(struct server_world* w, const struct server_player* p,
					   int r) {
	int n = 0, pcx = chunk_of(p->x), pcz = chunk_of(p->z);
	for(int cx = pcx - r; cx <= pcx + r; cx++)
		for(int cz = pcz - r; cz <= pcz + r; cz++) {
			struct server_chunk* sc = NULL;
			if(!server_world_is_chunk_loaded(w, cx, cz))
				REQUIRE(server_world_load_chunk(w, cx, cz, &sc));
			n++;
		}
	return n;
}

static int session_main(int argc, char** argv) {
	/* world, private output, ticks, load radius in chunks */
	REQUIRE(argc == 5);
	FILE* out = fopen(argv[2], "w"); REQUIRE(out);
	int ticks = atoi(argv[3]), radius = atoi(argv[4]);
	REQUIRE(ticks >= 0 && radius >= 0 && radius <= 8);
	blocks_init(); items_init();
	string_t root; string_init_set_str(root, argv[1]);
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
	struct server_world* worlds[2] = {
		server_local_world_of(&server, &server.player), NULL};
	REQUIRE(worlds[0]);
	fprintf(out, "HOST dim=%d chunks=%d\n", server.player.dimension,
		load_square(worlds[0], &server.player, radius));
	if(nbt_find_by_path(server.level.data, ".Data.CaveWiiGuest")) {
		struct server_rpc_source source;
		REQUIRE(server_local_guest_create(&server, &source));
		REQUIRE(server.guest_actor);
		struct server_world* gw = server_local_world_of(&server, server.guest_actor);
		REQUIRE(gw);
		fprintf(out, "GUEST dim=%d chunks=%d\n", server.guest_actor->dimension,
			load_square(gw, server.guest_actor, radius));
		if(gw != worlds[0]) worlds[1] = gw;
		server.guest_confirmed = true;
	}
	fprintf(out, "ENTITIES before=%zu\n", (size_t)dict_entity_size(server.entities));
	for(int t = 0; t < ticks; t++) {
		for(int k = 0; k < 2; k++) {
			if(!worlds[k]) continue;
			REQUIRE(server_local_test_tick_entities_w(&server, worlds[k]));
			server_local_test_tick_item_updates_w(&server, worlds[k]);
			furnace_server_tick_w(worlds[k]);
			(void)server_local_test_tick_spawners_w(&server, worlds[k]);
		}
	}
	fprintf(out, "ENTITIES after=%zu ticks=%d\n",
		(size_t)dict_entity_size(server.entities), ticks);
	if(server.guest_actor) REQUIRE(server_local_guest_checkpoint(&server));
	REQUIRE(server_local_unload_world_impl(&server, true));
	REQUIRE(region_save_failure_count() == 0);
	fprintf(out, "SAVED\n");
	string_clear(root); REQUIRE(fclose(out) == 0);
	puts("UPGSTRESS native PASS");
	return 0;
}

/* ===================================================================== *
 * UPGREADER: the #43 "inspect" reader leg (merge/ASTRA-UPGSTRESS-READER-  *
 * PLAN.md). Every sub-mode reads a runner-owned DISPOSABLE copy: the real  *
 * loaders may rename, repair or migrate what they open. Each prints        *
 * versioned JSON Lines (INSPECT_SCHEMA) that tools/upgrade_stress_compare  *
 * .py compares with the authored fixture. A refusal is exit 3 with one     *
 * "INSPECT-FAIL ..." line on stderr naming the file, chunk or profile.     *
 *                                                                          *
 *   inspect census  <world> <plan> <out>   raw region records, both dims   *
 *   inspect sidecar <dir> chest|sign <dim> <out>   one flat archive        *
 *   inspect level   <world> <out>          level.dat alone + inventory     *
 *   inspect stats   <dir> <profile> <resave> <out>  stats_profile_load, *
 *                                          then the game's own re-save     *
 *   inspect map     <world> <id> <out>     map_data_archive_load           *
 *   inspect idcounts <world> <out>         map_idcounts_get_unique_id      *
 *   inspect open    <world> <plan> [w0..w7] <out>   the normal open (the *
 *                                          8 ints: the fixture's saved     *
 *                                          window, probed right after the  *
 *                                          Join for GUESTWIN-CLOSE), join, *
 *                                          both worlds' live holders       *
 * ===================================================================== */
#define INSPECT_SCHEMA 1
#define INSPECT_FAIL(...) do { fprintf(stderr, "INSPECT-FAIL "); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(3); } while(0)

static void json_str(FILE* out, const char* text, size_t len) {
	fputc('"', out);
	for(size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)text[i];
		if(c == '"' || c == '\\') fprintf(out, "\\%c", c);
		else if(c < 0x20 || c >= 0x7f) fprintf(out, "\\u%04x", c);
		else fputc(c, out);
	}
	fputc('"', out);
}

static void row_begin(FILE* out, const char* src, const char* kind, int dim) {
	fprintf(out, "{\"v\":%d,\"src\":\"%s\",\"k\":\"%s\",\"dim\":%d",
		INSPECT_SCHEMA, src, kind, dim);
}

/* One holder: its non-empty stacks as [slot, id, count, damage] in slot
 * order. An empty holder prints "items":[] -- the empty-holder marker. */
static void holder_items(FILE* out, const char* src, int dim,
						 const char* holder, const struct item_data* items,
						 size_t n, const int* slots) {
	row_begin(out, src, "holder", dim);
	fprintf(out, ",\"holder\":\"%s\",\"items\":[", holder);
	bool first = true;
	for(size_t i = 0; i < n; i++) {
		if(!items[i].id && !items[i].count && !items[i].durability) continue;
		fprintf(out, "%s[%d,%u,%u,%u]", first ? "" : ",",
			slots ? slots[i] : (int)i, (unsigned)items[i].id,
			(unsigned)items[i].count, (unsigned)items[i].durability);
		first = false;
	}
	fputs("]}\n", out);
}

static int te_total(const struct chunk_tile_entities* te) {
	return te->n_chest + te->n_furnace + te->n_dispenser + te->n_sign
		+ te->n_record_player + te->n_note + te->n_spawner + te->n_piston_moving;
}

static void emit_tile_entities(FILE* out, const char* src, int dim,
							   const struct chunk_tile_entities* te) {
	char h[96];
	for(int i = 0; i < te->n_chest; i++) {
		const struct te_chest* c = &te->chests[i];
		snprintf(h, sizeof h, "chest@%d,%d,%d", (int)c->x, (int)c->y, (int)c->z);
		holder_items(out, src, dim, h, c->items, TE_CHEST_SLOTS, NULL);
	}
	for(int i = 0; i < te->n_furnace; i++) {
		const struct te_furnace* c = &te->furnaces[i];
		snprintf(h, sizeof h, "furnace@%d,%d,%d", (int)c->x, (int)c->y, (int)c->z);
		holder_items(out, src, dim, h, c->items, TE_FURNACE_SLOTS, NULL);
	}
	for(int i = 0; i < te->n_dispenser; i++) {
		const struct te_dispenser* c = &te->dispensers[i];
		snprintf(h, sizeof h, "dispenser@%d,%d,%d", (int)c->x, (int)c->y, (int)c->z);
		holder_items(out, src, dim, h, c->items, TE_DISPENSER_SLOTS, NULL);
	}
	for(int i = 0; i < te->n_sign; i++) {
		const struct te_sign* c = &te->signs[i];
		row_begin(out, src, "sign", dim);
		fprintf(out, ",\"holder\":\"sign@%d,%d,%d\",\"lines\":[",
			(int)c->x, (int)c->y, (int)c->z);
		for(int k = 0; k < 4; k++) {
			/* tile_entities_nbt.c's own writer rule: a 16-column line,
			 * trailing blanks trimmed, at most TE_SIGN_LINE_MAX chars. */
			const char* col = c->text + k * TE_SIGN_LINE_COLS;
			size_t len = TE_SIGN_LINE_COLS;
			while(len && (col[len - 1] == ' ' || col[len - 1] == '\0')) len--;
			if(len > TE_SIGN_LINE_MAX) len = TE_SIGN_LINE_MAX;
			if(k) fputc(',', out);
			json_str(out, col, len);
		}
		fputs("]}\n", out);
	}
	for(int i = 0; i < te->n_record_player; i++) {
		const struct te_record_player* c = &te->record_players[i];
		row_begin(out, src, "jukebox", dim);
		fprintf(out, ",\"holder\":\"jukebox@%d,%d,%d\",\"record\":%d}\n",
			(int)c->x, (int)c->y, (int)c->z, (int)c->record);
	}
	for(int i = 0; i < te->n_note; i++) {
		const struct te_note* c = &te->notes[i];
		row_begin(out, src, "note", dim);
		fprintf(out, ",\"holder\":\"note@%d,%d,%d\",\"note\":%d}\n",
			(int)c->x, (int)c->y, (int)c->z, (int)c->note);
	}
	for(int i = 0; i < te->n_spawner; i++) {
		const struct te_spawner* c = &te->spawners[i];
		row_begin(out, src, "spawner", dim);
		fprintf(out, ",\"holder\":\"spawner@%d,%d,%d\",\"mob\":",
			(int)c->x, (int)c->y, (int)c->z);
		json_str(out, c->mob_id, strlen(c->mob_id));
		fputs("}\n", out);
	}
}

static void entity_pos(const struct archived_entity* e, double p[3]) {
	for(int k = 0; k < 3; k++)
		p[k] = e->has_pos_d ? e->pos_d[k] : (double)e->pos[k];
}

/* Every decoded entity row (identity = kind + position) plus the two entity
 * kinds that hold items: dropped items and chest carts. */
static void emit_entities(FILE* out, const char* src, int dim,
						  const struct chunk_entities* ents) {
	char h[128];
	for(size_t i = 0; i < ents->count; i++) {
		const struct archived_entity* e = &ents->entities[i];
		double p[3];
		entity_pos(e, p);
		row_begin(out, src, "entity", dim);
		fprintf(out, ",\"kind\":%d,\"pos\":[%.3f,%.3f,%.3f]}\n", (int)e->kind,
			p[0], p[1], p[2]);
		if(e->kind == ARCHIVED_ENTITY_ITEM) {
			snprintf(h, sizeof h, "item@%.3f,%.3f,%.3f", p[0], p[1], p[2]);
			holder_items(out, src, dim, h, &e->data.item.item, 1, NULL);
		} else if(e->kind == ARCHIVED_ENTITY_MINECART
				  && e->data.minecart.minecart_type == 1) {
			snprintf(h, sizeof h, "cart@%.3f,%.3f,%.3f", p[0], p[1], p[2]);
			holder_items(out, src, dim, h, e->data.minecart.inventory, 27, NULL);
		}
	}
}

/* Chunk plan lines "dim rx rz cx cz" (tools/oldsaves.py regions()). */
struct plan_row { int dim, rx, rz, cx, cz; };

static struct plan_row* read_plan(const char* plan, size_t* n) {
	FILE* f = fopen(plan, "r");
	REQUIRE(f);
	size_t cap = 64;
	struct plan_row* rows = malloc(cap * sizeof *rows);
	REQUIRE(rows);
	*n = 0;
	struct plan_row r;
	while(fscanf(f, "%d %d %d %d %d", &r.dim, &r.rx, &r.rz, &r.cx, &r.cz) == 5) {
		if(*n == cap) {
			cap *= 2;
			rows = realloc(rows, cap * sizeof *rows);
			REQUIRE(rows);
		}
		rows[(*n)++] = r;
	}
	REQUIRE(feof(f));
	REQUIRE(fclose(f) == 0);
	return rows;
}

/* Every allocated chunk read raw, BEFORE any server open can repair or
 * regenerate one: a false read (e.g. a tile-entity owner outside its chunk)
 * or a recovered record fails here, naming the chunk. */
static int inspect_census(const char* world, const char* plan, FILE* out) {
	size_t n;
	struct plan_row* rows = read_plan(plan, &n);
	string_t root;
	string_init_set_str(root, world);
	struct region_archive ra;
	int open_dim = 999, open_rx = 0, open_rz = 0;
	for(size_t i = 0; i < n; i++) {
		struct plan_row r = rows[i];
		if(r.dim != open_dim || r.rx != open_rx || r.rz != open_rz) {
			if(open_dim != 999) REQUIRE(region_archive_destroy(&ra));
			if(!region_archive_create(&ra, root, r.rx, r.rz, (enum world_dim)r.dim))
				INSPECT_FAIL("census dim %d region r.%d.%d.mcr: "
					"region_archive_create refused", r.dim, r.rx, r.rz);
			open_dim = r.dim; open_rx = r.rx; open_rz = r.rz;
		}
		struct server_chunk sc = {0};
		struct chunk_tile_entities te = {0};
		struct chunk_entities ents = {0};
		if(!region_archive_get_chunk(&ra, r.cx, r.cz, &sc, &te, &ents))
			INSPECT_FAIL("census dim %d chunk %d,%d: region_archive_get_chunk "
				"refused the record", r.dim, r.cx, r.cz);
		if(region_archive_chunk_recovered(&ra, r.cx, r.cz))
			INSPECT_FAIL("census dim %d chunk %d,%d: the record was recovered",
				r.dim, r.cx, r.cz);
		/* The terrain #43 actually decoded (region_archive.c
		 * region_archive_chunk_from_nbt: nbt_find_by_path, the FIRST tag of
		 * a name wins), hashed as CRC-32 of the Beta-layout arrays. */
		row_begin(out, "census", "chunk", r.dim);
		fprintf(out, ",\"cx\":%d,\"cz\":%d,\"te\":%d,\"entities\":%zu,"
			"\"blocks\":\"%08lx\",\"data\":\"%08lx\",\"height\":\"%08lx\"}\n",
			r.cx, r.cz, te_total(&te), ents.count,
			(unsigned long)crc32(0L, sc.ids, 32768),
			(unsigned long)crc32(0L, sc.metadata, 16384),
			(unsigned long)crc32(0L, sc.heightmap, 256));
		emit_tile_entities(out, "census", r.dim, &te);
		emit_entities(out, "census", r.dim, &ents);
		tile_entities_parse_free(&te);
		chunk_entities_free(&ents);
		server_chunk_arrays_free(&sc);
	}
	if(open_dim != 999) REQUIRE(region_archive_destroy(&ra));
	string_clear(root);
	free(rows);
	return 0;
}

/* One flat archive, isolated by the caller: no `_old` beside it (a backup is
 * probed by putting it under the primary name). */
static int inspect_sidecar(const char* dir, const char* kind, int dim, FILE* out) {
	string_t path;
	string_init_set_str(path, dir);
	const char* src = dim == -1 ? "flat-1" : "flat0";
	if(!strcmp(kind, "chest")) {
		struct complex_block_pos* pos = malloc(MAX_CHESTS * sizeof *pos);
		struct item_data* items = malloc((size_t)MAX_CHESTS * MAX_CHEST_SLOTS * sizeof *items);
		REQUIRE(pos && items);
		if(!chest_archive_read(pos, items, path, (enum world_dim)dim))
			INSPECT_FAIL("sidecar %s chest dim %d: chest_archive_read refused", dir, dim);
		int rows = 0;
		for(int i = 0; i < MAX_CHESTS; i++) {
			if(pos[i].y < 0) continue;
			char h[96];
			snprintf(h, sizeof h, "chest@%d,%d,%d", (int)pos[i].x, (int)pos[i].y,
				(int)pos[i].z);
			holder_items(out, src, dim, h, items + (size_t)i * MAX_CHEST_SLOTS,
				MAX_CHEST_SLOTS, NULL);
			rows++;
		}
		row_begin(out, src, "flat", dim);
		fprintf(out, ",\"kind\":\"chest\",\"rows\":%d}\n", rows);
		free(pos);
		free(items);
	} else if(!strcmp(kind, "sign")) {
		struct complex_block_pos* pos = malloc(MAX_SIGNS * sizeof *pos);
		char* texts = malloc((size_t)MAX_SIGNS * SIGN_SIZE);
		REQUIRE(pos && texts);
		if(!sign_archive_read(pos, texts, path, (enum world_dim)dim))
			INSPECT_FAIL("sidecar %s sign dim %d: sign_archive_read refused", dir, dim);
		int rows = 0;
		for(int i = 0; i < MAX_SIGNS; i++) {
			if(pos[i].y < 0) continue;
			struct te_sign sg = {.x = pos[i].x, .y = pos[i].y, .z = pos[i].z};
			memcpy(sg.text, texts + (size_t)i * SIGN_SIZE, TE_SIGN_SIZE);
			struct chunk_tile_entities te = {.signs = &sg, .n_sign = 1};
			emit_tile_entities(out, src, dim, &te);
			rows++;
		}
		row_begin(out, src, "flat", dim);
		fprintf(out, ",\"kind\":\"sign\",\"rows\":%d}\n", rows);
		free(pos);
		free(texts);
	} else {
		INSPECT_FAIL("sidecar kind %s", kind);
	}
	string_clear(path);
	return 0;
}

/* Beta disk slot of a runtime inventory index (item_nbt.c): hotbar 36..44 ->
 * 0..8, main 9..35 -> same, armour 5..8 -> 103..100. */
static int disk_slot(size_t runtime) {
	if(runtime >= INVENTORY_SLOT_HOTBAR) return (int)(runtime - INVENTORY_SLOT_HOTBAR);
	if(runtime >= INVENTORY_SLOT_MAIN) return (int)runtime;
	return (int)(108 - runtime);
}

static void emit_inventory(FILE* out, const char* src, const char* holder,
						   const struct item_data* items) {
	struct item_data saved[INVENTORY_SIZE];
	int slots[INVENTORY_SIZE];
	size_t n = 0;
	for(size_t r = INVENTORY_SLOT_ARMOR; r < INVENTORY_SIZE; r++) {
		saved[n] = items[r];
		slots[n] = disk_slot(r);
		n++;
	}
	for(size_t i = 1; i < n; i++) /* canonical: ascending disk slot */
		for(size_t j = i; j > 0 && slots[j - 1] > slots[j]; j--) {
			int ts = slots[j]; slots[j] = slots[j - 1]; slots[j - 1] = ts;
			struct item_data ti = saved[j]; saved[j] = saved[j - 1]; saved[j - 1] = ti;
		}
	holder_items(out, src, 0, holder, saved, n, slots);
}

static int inspect_level(const char* world, FILE* out) {
	string_t root;
	string_init_set_str(root, world);
	struct level_archive level;
	if(!level_archive_create(&level, root))
		INSPECT_FAIL("level %s/level.dat: level_archive_create refused", world);
	if(level.lossless_blocked)
		INSPECT_FAIL("level %s/level.dat: lossless_blocked", world);
	struct item_data items[INVENTORY_SIZE] = {{0}};
	struct inventory inv = {.items = items, .capacity = INVENTORY_SIZE};
	if(!level_archive_read_inventory(&level, &inv))
		INSPECT_FAIL("level %s/level.dat: level_archive_read_inventory refused", world);
	emit_inventory(out, "level", "host", items);
	level_archive_discard(&level);
	string_clear(root);
	return 0;
}

static const char* stats_status_name(enum stats_load_status st) {
	switch(st) {
		case STATS_LOAD_OK: return "OK";
		case STATS_LOAD_MISSING: return "MISSING";
		case STATS_LOAD_RECOVERED_BAK: return "RECOVERED_BAK";
		case STATS_LOAD_CORRUPT: return "CORRUPT";
		default: return "OTHER";
	}
}

static uint32_t inspect_stats_clock(void) { return 1234567890u; }

/* Load alone, then let the game's own writer re-save what it decoded into
 * `resave` (fixed clock); the caller compares every counter of that file. */
static int inspect_stats(const char* dir, const char* profile,
						 const char* resave, FILE* out) {
	static struct stats_profile prof;
	enum stats_load_status st = STATS_LOAD_CORRUPT;
	stats_profile_load(dir, profile, &prof, &st);
	row_begin(out, "stats", "stats", 0);
	fputs(",\"profile\":", out);
	json_str(out, profile, strlen(profile));
	fprintf(out, ",\"status\":\"%s\",\"code\":%d}\n", stats_status_name(st), (int)st);
	if(st != STATS_LOAD_OK)
		INSPECT_FAIL("stats %s/%s.cwstats: stats_profile_load = STATS_LOAD_%s",
			dir, profile, stats_status_name(st));
	stats_set_clock(inspect_stats_clock);
	if(stats_profile_save(resave, &prof) != STATS_SAVE_OK)
		INSPECT_FAIL("stats %s: stats_profile_save of the decoded profile failed", profile);
	return 0;
}

/* One map alone, through the game's load path: item_map.c's held-map path
 * calls map_data_archive_load and, when it returns false, replaces the map
 * with a fresh blank spawn-centred one (item_map.c:864-880). */
static int inspect_map(const char* world, int id, FILE* out) {
	string_t root;
	string_init_set_str(root, world);
	static struct map_data md;
	memset(&md, 0, sizeof md);
	if(!map_data_archive_load(root, id, &md))
		INSPECT_FAIL("map %s/data/map_%d.dat: map_data_archive_load refused (the "
			"held-map path would replace it with a blank map, item_map.c:864)",
			world, id);
	row_begin(out, "map", "map", (int)md.dimension);
	fprintf(out, ",\"id\":%d,\"xCenter\":%d,\"zCenter\":%d,\"scale\":%d,"
		"\"colors_crc32\":\"%08lx\"}\n", id, (int)md.x_center, (int)md.z_center,
		(int)md.scale, (unsigned long)crc32(0L, md.colors, MAP_DATA_COLORS_SIZE));
	string_clear(root);
	return 0;
}

/* idcounts.dat alone. Its only load path is map_idcounts_get_unique_id: it
 * reads the table (an unreadable one silently restarts the "map" key at 1,
 * map_idcounts.c:213-243 and 361-372), reserves the next id and writes the
 * table. The caller compares the reserved id with the fixture's "map" + 1. */
static int inspect_idcounts(const char* world, FILE* out) {
	string_t root;
	string_init_set_str(root, world);
	int32_t next = -1;
	if(!map_idcounts_get_unique_id(root, "map", &next))
		INSPECT_FAIL("idcounts %s/data/idcounts.dat: map_idcounts_get_unique_id "
			"could not reserve an id", world);
	row_begin(out, "idcounts", "idcounts", 0);
	fprintf(out, ",\"next_map\":%d}\n", (int)next);
	string_clear(root);
	return 0;
}

/* The loaded actor's pose, world spawn and bed spawn exactly as the loader
 * left them (round-trip exact). */
static void emit_pose(FILE* out, const char* who, const struct server_player* p) {
	row_begin(out, "open", "pose", (int)p->dimension);
	fprintf(out, ",\"who\":\"%s\",\"pos\":[%.17g,%.17g,%.17g],\"rot\":[%.9g,%.9g],"
		"\"spawn\":[%d,%d,%d],", who, p->x, p->y, p->z, (double)p->rx,
		(double)p->ry, (int)p->spawn_x, (int)p->spawn_y, (int)p->spawn_z);
	if(p->has_bed_spawn)
		fprintf(out, "\"bed\":[%d,%d,%d]}\n", (int)p->bed_spawn_x,
			(int)p->bed_spawn_y, (int)p->bed_spawn_z);
	else
		fputs("\"bed\":null}\n", out);
}

/* The guest exactly as guest_private_write / guest_checkpoint_record_at
 * would save it (read-only here): the inventory (main/hotbar taken from an
 * open window that maps them), the 15 private stacks, hotbar, window ints. */
static void emit_guest(FILE* out, struct server_player* p) {
	struct inventory* active = p->active_inventory;
	const struct window_desc* desc = active && active != &p->inventory
		? window_registry_find(active->logic) : NULL;
	struct item_data items[INVENTORY_SIZE];
	memcpy(items, p->inventory.items, sizeof items);
	if(desc && desc->main_slot >= 0 && desc->hotbar_slot >= 0) {
		memcpy(items + INVENTORY_SLOT_MAIN, active->items + desc->main_slot,
			INVENTORY_SIZE_MAIN * sizeof *items);
		memcpy(items + INVENTORY_SLOT_HOTBAR, active->items + desc->hotbar_slot,
			INVENTORY_SIZE_HOTBAR * sizeof *items);
	}
	emit_inventory(out, "open", "guest", items);
	struct item_data priv[15];
	memset(priv, 0, sizeof priv);
	memcpy(priv, p->inventory.items + INVENTORY_SLOT_CRAFTING,
		INVENTORY_SIZE_CRAFTING * sizeof *priv);
	priv[4] = p->inventory.picked_item;
	int32_t w[8] = {0};
	if(desc) {
		priv[5] = active->picked_item;
		if(active->logic == &inventory_logic_crafting)
			memcpy(priv + 6, active->items + CRAFTING_SLOT_INPUT,
				CRAFTING_SIZE_INPUT * sizeof *priv);
		if(desc->key == WINDOW_KEY_BLOCK) {
			w[0] = desc->windowc; w[1] = (int32_t)desc->wire_type;
			w[2] = active->x; w[3] = active->y; w[4] = active->z;
			w[5] = active->x2; w[6] = active->y2; w[7] = active->z2;
		}
	}
	holder_items(out, "open", 0, "guest.private", priv, 15, NULL);
	row_begin(out, "open", "guest", (int)p->dimension);
	fprintf(out, ",\"hotbar\":%d,\"window\":[%d,%d,%d,%d,%d,%d,%d,%d]}\n",
		p->inventory.hotbar_slot, (int)w[0], (int)w[1], (int)w[2], (int)w[3],
		(int)w[4], (int)w[5], (int)w[6], (int)w[7]);
}

/* The saved guest record's Dimension and CaveWiiWindow ints, so the known
 * #43 refusal (GUESTWIN) is named exactly when the guest create fails. */
static bool saved_guest_window(int32_t w[8], int* dim) {
	nbt_node* win = nbt_find_by_path(server.level.data, ".Data.CaveWiiGuest.CaveWiiWindow");
	nbt_node* d = nbt_find_by_path(server.level.data, ".Data.CaveWiiGuest.Dimension");
	memset(w, 0, 8 * sizeof *w);
	*dim = d && d->type == TAG_INT ? d->payload.tag_int : 0;
	if(!win || win->type != TAG_BYTE_ARRAY || win->payload.tag_byte_array.length != 32
	   || !win->payload.tag_byte_array.data)
		return false;
	const unsigned char* b = win->payload.tag_byte_array.data;
	for(int k = 0; k < 8; k++)
		w[k] = (int32_t)(((uint32_t)b[k*4] << 24) | ((uint32_t)b[k*4+1] << 16)
			| ((uint32_t)b[k*4+2] << 8) | b[k*4+3]);
	return true;
}

/* server_local_guest.c test seam (CAVEWII_SERVER_LOCAL_TEST): the game's own
 * window-restore step alone -- guest_restore_window, i.e. inventory_create
 * and the container's on_create (find_chest & co. on RESIDENT chunks only). */
bool server_local_guest_test_restore_window(struct server_local* s,
	struct server_player* p, const int32_t window[8], struct inventory** out);

/* GUESTWIN-CLOSE evidence: is the window the fixture saved bindable for the
 * joined guest RIGHT AFTER the Join, before this reader loads any chunk?
 * Runs after the guest rows are emitted; a bound probe window is destroyed. */
static void probe_saved_window(FILE* out, const int32_t probe[8]) {
	struct inventory* win = NULL;
	struct server_player* p = server.guest_actor;
	struct server_world_handle prior = p->window_world;
	bool bindable = server_local_guest_test_restore_window(&server, p, probe, &win);
	if(win) {
		inventory_destroy(win, p);
		free(win);
	}
	p->window_world = prior;
	row_begin(out, "open", "guestwin", (int)p->dimension);
	fprintf(out, ",\"probe\":[%d,%d,%d,%d,%d,%d,%d,%d],\"bindable\":%s}\n",
		(int)probe[0], (int)probe[1], (int)probe[2], (int)probe[3], (int)probe[4],
		(int)probe[5], (int)probe[6], (int)probe[7], bindable ? "true" : "false");
}

static int inspect_open(const char* world, const char* plan, FILE* out,
						const int32_t* probe) {
	size_t n;
	struct plan_row* rows = read_plan(plan, &n);
	string_t root;
	string_init_set_str(root, world);
	REQUIRE(clin_init() && svin_init());
	static struct thread consumer;
	REQUIRE(thread_create(&consumer, drain, NULL, 64));
	server_local_test_create_without_thread(&server,
		false, false, false, false, false, false, false);
	server.paused = true;
	if(!server_local_load_world_impl(&server, root))
		INSPECT_FAIL("open %s: server_local_load_world_impl refused", world);
	server_local_test_finish_load_inventory(&server);
	server.world_switch_phase = SERVER_WORLD_SWITCH_IDLE;
	server.player.finished_loading = true;
	emit_inventory(out, "open", "host", server.player.inventory.items);
	row_begin(out, "open", "host", (int)server.player.dimension);
	fprintf(out, ",\"hotbar\":%d}\n", server.player.inventory.hotbar_slot);
	emit_pose(out, "host", &server.player);
	/* P2 joins a host who is already playing: the host's resident square
	 * is loaded first, as at a real Join. The Wii square (server_local_
	 * state.h:102 MAX_VIEW_DISTANCE 5) is used on every build -- a PC build
	 * would keep 10 -- so the GUESTWIN-CLOSE probe below sees the Wii's
	 * resident set. Only chunks of the plan (that exist on disk) load. */
	{
		struct server_world* hw = server_local_world_of(&server, &server.player);
		if(!hw) INSPECT_FAIL("open %s: the host has no live world", world);
		int hcx = chunk_of(server.player.x), hcz = chunk_of(server.player.z);
		for(size_t i = 0; i < n; i++) {
			struct server_chunk* sc = NULL;
			if(rows[i].dim != (int)server.player.dimension
			   || abs(rows[i].cx - hcx) > 5 || abs(rows[i].cz - hcz) > 5
			   || server_world_is_chunk_loaded(hw, rows[i].cx, rows[i].cz))
				continue;
			if(!server_world_load_chunk(hw, rows[i].cx, rows[i].cz, &sc))
				INSPECT_FAIL("open %s: host square chunk %d,%d refused", world,
					rows[i].cx, rows[i].cz);
		}
	}
	if(nbt_find_by_path(server.level.data, ".Data.CaveWiiGuest")) {
		int32_t w[8];
		int gdim;
		bool has_window = saved_guest_window(w, &gdim);
		struct server_rpc_source source;
		if(!server_local_guest_create(&server, &source) || !server.guest_actor) {
			/* Known #43 refusal, reported as such and never worked around
			 * (no chunk is pre-loaded to make the restore succeed). */
			if(has_window && w[0] && gdim != (int)server.player.dimension)
				INSPECT_FAIL("open %s: EXPECTED-43-FAIL GUESTWIN: "
					"server_local_guest_create refused the saved guest "
					"(Dimension %d, host in %d, saved block window windowc=%d "
					"type=%d at %d,%d,%d): #43 guest_private_read -> "
					"guest_restore_window -> chest inv_on_create -> find_chest "
					"needs the chest's chunk resident and the freshly admitted "
					"dimension has none (merge/GUESTWIN-DIAG.md); the record is "
					"kept, Player 2 cannot join", world, gdim,
					(int)server.player.dimension, (int)w[0], (int)w[1],
					(int)w[2], (int)w[3], (int)w[4]);
			INSPECT_FAIL("open %s: server_local_guest_create refused the saved "
				"guest (Dimension %d, window windowc=%d)", world, gdim,
				has_window ? (int)w[0] : 0);
		}
		server.guest_confirmed = true;
		emit_guest(out, server.guest_actor);
		emit_pose(out, "guest", server.guest_actor);
		if(probe && probe[0]) probe_saved_window(out, probe);
	}
	/* Both worlds live, every allocated chunk of the plan resident, then
	 * the live holders exactly as a chunk save would gather them. */
	for(int d = 0; d >= -1; d--) {
		struct server_world* w = server_local_world_admit(&server, (enum world_dim)d);
		if(!w)
			INSPECT_FAIL("open %s: server_local_world_admit(dim %d) refused", world, d);
		for(size_t i = 0; i < n; i++) {
			if(rows[i].dim != d) continue;
			struct server_chunk* sc = NULL;
			if(!server_world_is_chunk_loaded(w, rows[i].cx, rows[i].cz)
			   && !server_world_load_chunk(w, rows[i].cx, rows[i].cz, &sc))
				INSPECT_FAIL("open %s: server_world_load_chunk dim %d chunk %d,%d "
					"refused", world, d, rows[i].cx, rows[i].cz);
		}
		const char* src = d ? "live-1" : "live0";
		struct te_store st = server_world_tile_store(w);
		for(size_t i = 0; i < n; i++) {
			if(rows[i].dim != d) continue;
			struct chunk_tile_entities te = {0};
			struct chunk_entities ents = {0};
			if(!te_store_gather(&st, rows[i].cx, rows[i].cz, &te)
			   || !server_local_gather_chunk_entities_w(&server, w, rows[i].cx,
					rows[i].cz, &ents))
				INSPECT_FAIL("open %s: live gather dim %d chunk %d,%d failed",
					world, d, rows[i].cx, rows[i].cz);
			row_begin(out, src, "chunk", d);
			fprintf(out, ",\"cx\":%d,\"cz\":%d,\"te\":%d,\"entities\":%zu}\n",
				rows[i].cx, rows[i].cz, te_total(&te), ents.count);
			emit_tile_entities(out, src, d, &te);
			emit_entities(out, src, d, &ents);
			tile_entities_parse_free(&te);
			chunk_entities_free(&ents);
		}
	}
	/* No unload: nothing is written back. The caller hashes the copy. */
	string_clear(root);
	free(rows);
	return 0;
}

static int inspect_main(int argc, char** argv) {
	if(argc < 4) {
		fprintf(stderr, "INSPECT-FAIL usage: inspect census|sidecar|level|stats|open ...\n");
		return 2;
	}
	const char* mode = argv[2];
	FILE* out = fopen(argv[argc - 1], "w");
	REQUIRE(out);
	setvbuf(out, NULL, _IONBF, 0); /* rows before a refusal stay on disk */
	blocks_init();
	items_init();
	int rc;
	if(!strcmp(mode, "census") && argc == 6)
		rc = inspect_census(argv[3], argv[4], out);
	else if(!strcmp(mode, "sidecar") && argc == 7)
		rc = inspect_sidecar(argv[3], argv[4], atoi(argv[5]), out);
	else if(!strcmp(mode, "level") && argc == 5)
		rc = inspect_level(argv[3], out);
	else if(!strcmp(mode, "stats") && argc == 7)
		rc = inspect_stats(argv[3], argv[4], argv[5], out);
	else if(!strcmp(mode, "map") && argc == 6)
		rc = inspect_map(argv[3], atoi(argv[4]), out);
	else if(!strcmp(mode, "idcounts") && argc == 5)
		rc = inspect_idcounts(argv[3], out);
	else if(!strcmp(mode, "open") && argc == 6)
		rc = inspect_open(argv[3], argv[4], out, NULL);
	else if(!strcmp(mode, "open") && argc == 14) {
		/* open <world> <plan> <saved window w0..w7> <out> */
		int32_t probe[8];
		for(int k = 0; k < 8; k++) probe[k] = (int32_t)atol(argv[5 + k]);
		rc = inspect_open(argv[3], argv[4], out, probe);
	}
	else {
		fprintf(stderr, "INSPECT-FAIL usage: inspect census|sidecar|level|stats|open ...\n");
		return 2;
	}
	REQUIRE(fclose(out) == 0);
	if(!rc) puts("UPGSTRESS inspect PASS");
	return rc;
}

int main(int argc, char** argv) {
	if(argc >= 2 && !strcmp(argv[1], "inspect"))
		return inspect_main(argc, argv);
	return session_main(argc, argv);
}
