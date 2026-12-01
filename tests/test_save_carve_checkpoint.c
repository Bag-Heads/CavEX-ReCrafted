/* SAVE-ON-CARVE-EMPTY: a COMPLETE world save does not depend on MEM2 carve
 * headroom. One executable, one ctest per mode (CMakeLists.txt):
 *
 *  cold_large_level  A boot that LOADS an existing world (a child process
 *                    made it, so no shared codec/pool slot is warm here), whose
 *                    level.dat carries a preserved unknown subtree and is larger
 *                    than the Wii's largest carve hole uncompressed. Every pool
 *                    request above 21,312 B is refused (r5_ab_b11_dec_fancy).
 *                    Two checkpoints commit; the world reloads through the real
 *                    load path equal (level image, player, chunks) and the
 *                    unknown subtree is byte-identical after BOTH saves.
 *  snapshot_refused  The same, but EVERY fresh carve request is refused during
 *                    the checkpoints: the only one left is the copy of the
 *                    committed level.dat image out of the save reserve (an
 *                    optional no-op baseline since r3), so exactly one refusal
 *                    per checkpoint, and both still commit.
 *  host_guest_map    A real split-screen session (admitted guest), both
 *                    inventories full, a dirty map, the unknown subtree; the
 *                    checkpoint commits under the 21,312 B seam and the card
 *                    holds exactly the live state.
 *  menu_refusal      A fresh process whose carve is full from boot: the
 *                    reserve is refused, the real SRPC_LOAD_WORLD publishes one
 *                    CRPC_LOAD_FAILED with the card's reason, and the load stays
 *                    terminal (the card says to restart; a restart is the
 *                    other modes, which boot and load normally).
 *  level_gzip_bytes  level.dat and map_<id>.dat FILES written through the
 *                    reserve are byte-identical (gzip header included) to the
 *                    same writes with the reserve closed, across chunk/level/
 *                    chunk/level codec switches, after an injected codec-init
 *                    failure and an injected deflate failure.
 *
 * The PC pool allocator (_aligned_malloc / posix_memalign) is link-wrapped. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "cNBT/buffer.h"
#include "cNBT/list.h"
#include "cNBT/nbt.h"
#include "item/item_nbt.h"
#include "item/items/item_map.h"
#include "network/client_interface.h"
#include "network/level_archive.h"
#include "network/map_data.h"
#include "network/map_data_archive.h"
#include "network/region_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "support/owner_swap_harness.h" /* split_fixture, admitted_fixture */

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

/* ---- the carve seam ------------------------------------------------------ */
#define WII_LARGEST_HOLE 21312u
static size_t s_refuse_above; /* 0 = off */
static unsigned s_refusals;
static size_t s_refused_size;
static bool pool_refuses(size_t n) {
	if(!s_refuse_above || n <= s_refuse_above) return false;
	s_refusals++;
	s_refused_size = n;
	return true;
}
#ifdef _WIN32
void* __real__aligned_malloc(size_t, size_t);
static void* pool_storage(size_t n, size_t a) {
	return pool_refuses(n) ? NULL : __real__aligned_malloc(n, a);
}
void* (*__wrap___imp__aligned_malloc)(size_t, size_t) = pool_storage;
void* __wrap__aligned_malloc(size_t n, size_t a) { return pool_storage(n, a); }
#else
#include <errno.h>
int __real_posix_memalign(void**, size_t, size_t);
int __wrap_posix_memalign(void** p, size_t a, size_t n) {
	if(pool_refuses(n)) { *p = NULL; return ENOMEM; }
	return __real_posix_memalign(p, a, n);
}
#endif
enum seam { SEAM_OFF, SEAM_WII_HOLE, SEAM_ALL };
static void carve(enum seam m) {
	s_refuse_above = m == SEAM_WII_HOLE ? WII_LARGEST_HOLE : m == SEAM_ALL ? 1 : 0;
}

/* ---- RPC observer -------------------------------------------------------- */
static char s_failed_reason[64];
static unsigned s_failed_msgs;
static void observe_load_failed(const struct client_rpc* call, void* user) {
	(void)user;
	if(call->type == CRPC_LOAD_FAILED) {
		s_failed_msgs++;
		memcpy(s_failed_reason, call->payload.load_failed_reason,
			   sizeof s_failed_reason);
		s_failed_reason[sizeof s_failed_reason - 1] = 0;
	}
	clin_drain_discard();
}

/* ---- the preserved unknown subtree (not a Beta or CaveWii tag) ----------- */
#define UNKNOWN_PATH ".Data.CaveWiiR3Preserved"
#define BLOB_BYTES 24000 /* > 21,312: the uncompressed level.dat exceeds the hole */
static void list_append(nbt_node* compound, nbt_node* child) {
	struct nbt_list* e = calloc(1, sizeof *e);
	assert(e);
	e->data = child;
	list_add_tail(&e->entry, &compound->payload.tag_compound->entry);
}
static nbt_node* node_new(nbt_type type, const char* name) {
	nbt_node* n = calloc(1, sizeof *n);
	assert(n);
	n->type = type;
	n->name = malloc(strlen(name) + 1);
	assert(n->name);
	strcpy(n->name, name);
	if(type == TAG_COMPOUND) {
		n->payload.tag_compound = calloc(1, sizeof(struct nbt_list));
		assert(n->payload.tag_compound);
		INIT_LIST_HEAD(&n->payload.tag_compound->entry);
	}
	return n;
}
static void inject_unknown(struct level_archive* la) {
	nbt_node* data = nbt_find_by_path(la->data, ".Data");
	assert(data && data->type == TAG_COMPOUND);
	nbt_node* top = node_new(TAG_COMPOUND, "CaveWiiR3Preserved");
	nbt_node* blob = node_new(TAG_BYTE_ARRAY, "Blob");
	blob->payload.tag_byte_array.data = malloc(BLOB_BYTES);
	assert(blob->payload.tag_byte_array.data);
	uint32_t r = 0x5eed1234u;
	for(int k = 0; k < BLOB_BYTES; k++) {
		r = r * 1664525u + 1013904223u;
		blob->payload.tag_byte_array.data[k] = (unsigned char)(r >> 24);
	}
	blob->payload.tag_byte_array.length = BLOB_BYTES;
	list_append(top, blob);
	nbt_node* note = node_new(TAG_STRING, "Note");
	note->payload.tag_string = malloc(32);
	assert(note->payload.tag_string);
	strcpy(note->payload.tag_string, "from a future version");
	list_append(top, note);
	nbt_node* nested = node_new(TAG_COMPOUND, "Nested");
	nbt_node* v = node_new(TAG_INT, "Value");
	v->payload.tag_int = -123456;
	list_append(nested, v);
	list_append(top, nested);
	list_append(data, top);
	la->modified = true;
}
static struct buffer unknown_bytes(struct level_archive* la) {
	nbt_node* n = nbt_find_by_path(la->data, UNKNOWN_PATH);
	assert(n && "the unknown subtree survived");
	struct buffer b = nbt_dump_binary(n);
	assert(b.data);
	return b;
}
static void same_bytes(struct buffer a, struct buffer b, const char* what) {
	if(a.len != b.len || memcmp(a.data, b.data, a.len)) {
		printf("MISMATCH: %s (%zu vs %zu bytes)\n", what, a.len, b.len);
		assert(!"bytes differ");
	}
}

/* The uncompressed bytes of a gzip NBT file, as the next load will read. */
static struct buffer gunzip_file(const char* path) {
	gzFile g = gzopen(path, "rb");
	assert(g);
	struct buffer b = {malloc(1u << 20), 0, 1u << 20, 0};
	assert(b.data);
	int n;
	while((n = gzread(g, b.data + b.len, (unsigned)(b.cap - b.len))) > 0)
		b.len += (size_t)n;
	assert(n == 0 && gzclose(g) == Z_OK);
	return b;
}
static struct buffer read_file(const char* path) {
	FILE* f = fopen(path, "rb");
	assert(f);
	struct buffer b = {malloc(1u << 20), 0, 1u << 20, 0};
	assert(b.data);
	b.len = fread(b.data, 1, b.cap, f);
	assert(!ferror(f) && !fclose(f));
	return b;
}
/* What the checkpoint should have committed: the level writer's own exact
 * tree (item_nbt_clone_lossless of the live level), serialized. */
static struct buffer live_level_bytes(struct level_archive* la) {
	nbt_node* exact = item_nbt_clone_lossless(la->data);
	assert(exact);
	struct buffer b = nbt_dump_binary(exact);
	nbt_free(exact);
	assert(b.data);
	return b;
}

/* ---- session helpers ----------------------------------------------------- */
static bool load(struct server_local* s) {
	string_t name;
	string_init_set_str(name, split_path);
	bool ok = server_local_load_world_impl(s, name);
	string_clear(name);
	if(ok) b1_bind_client_world(&s->worlds[0]);
	return ok;
}
static void unload(struct server_local* s) {
	server_world_discard(&s->worlds[0]);
	level_archive_discard(&s->level);
	s->player.has_pos = false;
}
static void fill_inventory(struct inventory* inv, uint16_t base) {
	for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
		inv->items[k] = (struct item_data) {
			.id = (uint16_t)(k % 2 ? base : base + 2),
			.count = (uint8_t)(1 + (k * 7) % 64), .durability = 0};
}
static void same_inventory(const struct item_data* a, const struct item_data* b) {
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		assert(a[k].id == b[k].id && a[k].count == b[k].count
			   && a[k].durability == b[k].durability && "inventory");
}

/* A boot that loads an EXISTING world: the child creates it (warming the
 * shared gzip encoder in the child only) and names it in `path_file`. */
static int create_mode(const char* path_file) {
	struct server_local* s = split_fixture();
	struct server_chunk* c = split_populate(s, 0, 0);
	assert(c);
	c->modified = true;
	assert(server_world_checkpoint_chunks(&s->worlds[0]));
	assert(server_world_sync_regions(&s->worlds[0]));
	inject_unknown(&s->level);
	assert(level_archive_save(&s->level));
	FILE* f = fopen(path_file, "wb");
	assert(f && fputs(split_path, f) >= 0 && !fclose(f));
	return 0; /* the world stays on the card */
}
static void spawn_child_world(const char* self) {
	char path_file[64], cmd[600];
	snprintf(path_file, sizeof path_file, "save_carve_ckpt_%ld.path",
			 (long)TEST_FIXTURE_GETPID());
#ifdef _WIN32 /* cmd.exe /c strips one outer pair of quotes */
	snprintf(cmd, sizeof cmd, "\"\"%s\" create %s\"", self, path_file);
#else
	snprintf(cmd, sizeof cmd, "\"%s\" create %s", self, path_file);
#endif
	assert(system(cmd) == 0 && "the world-creating child");
	FILE* f = fopen(path_file, "rb");
	assert(f && fgets(split_path, sizeof split_path, f) && !fclose(f));
	remove(path_file);
}
static struct server_local* boot(void) {
	struct server_local* s = calloc(1, sizeof *s);
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	s->far_view_distance = MAX_VIEW_DISTANCE + 1;
	return s;
}

#define CHUNKS 3
#define IDS (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
static uint8_t s_expect_ids[CHUNKS][IDS];

/* One checkpoint under `m`; returns the refusals it caused. */
static unsigned checkpoint_under(struct server_local* s, enum seam m) {
	unsigned before = s_refusals;
#ifndef SAVE_RESERVE_RED_BASE
	uint32_t dropped = level_archive_snapshot_dropped_count();
#else
	uint32_t dropped = 0;
#define level_archive_snapshot_dropped_count() 0u
#endif
	carve(m);
	bool committed = server_local_test_checkpoint_live_world(s, "unload");
	carve(SEAM_OFF);
	printf("checkpoint under the %s seam: %s (carve refusals %u, last refused "
		   "%zu B; level.dat committed without a no-op baseline: %u)\n",
		   m == SEAM_ALL ? "refuse-everything" : "21,312 B",
		   committed ? "COMMITTED" : "ROLLED BACK", s_refusals - before,
		   s_refused_size, level_archive_snapshot_dropped_count() - dropped);
	assert(committed && "a complete save must not depend on carve headroom");
	return s_refusals - before;
}

static int cold_mode(const char* self, enum seam m) {
	spawn_child_world(self);
	clin_test_set_rpc_observer(observe_load_failed, NULL);
	struct server_local* s = boot();
	assert(load(s));
	struct buffer unknown0 = unknown_bytes(&s->level);
	/* play since the last save */
	for(int k = 0; k < CHUNKS; k++) {
		struct server_chunk* c = split_populate(s, k, 1);
		assert(c);
		for(int i = 0; i < 64; i++)
			(void)server_world_set_block_silent(&s->worlds[0],
				k * 16 + (i % 16), 5 + i / 16, 16 + (i * 7) % 16,
				(struct block_data) {.type = (uint8_t)(i % 2 ? BLOCK_STONE
												   : BLOCK_GLASS)});
	}
	for(int k = 0; k < CHUNKS; k++)
		memcpy(s_expect_ids[k], split_populate(s, k, 1)->ids, IDS);
	s->player.x = 21.5;
	s->player.z = 19.25;
	fill_inventory(&s->player.inventory, 4);

	/* checkpoint 1: the committed image is larger than the hole (or every
	 * request is refused): its baseline copy is refused, the save commits */
	unsigned r1 = checkpoint_under(s, m);
#ifndef SAVE_RESERVE_RED_BASE
	assert(r1 == 1 && "the only carve request is the optional baseline copy");
	assert(s_refused_size > WII_LARGEST_HOLE || m == SEAM_ALL);
#endif
	struct buffer committed1 = gunzip_file(string_get_cstr(s->level.file_name));
	struct buffer live1 = live_level_bytes(&s->level);
	same_bytes(committed1, live1, "checkpoint 1 committed the live level");
	buffer_free(&committed1);
	buffer_free(&live1);

	/* checkpoint 2, right after: no baseline, so it must write (and still
	 * keep the unknown subtree) */
	s->player.x += 3.0;
	s->player.inventory.items[INVENTORY_SLOT_HOTBAR] =
		(struct item_data) {.id = 264, .count = 64};
	unsigned r2 = checkpoint_under(s, m);
	(void)r2;
	struct item_data expect_inv[INVENTORY_SIZE];
	memcpy(expect_inv, s->player.inventory.items, sizeof expect_inv);
	const double ex = s->player.x, ez = s->player.z;
	struct buffer live2 = live_level_bytes(&s->level);

	/* reload through the production load path */
	unload(s);
	assert(load(s));
	struct buffer reloaded = gunzip_file(string_get_cstr(s->level.file_name));
	same_bytes(reloaded, live2, "level.dat reloads as the live level");
	struct buffer unknown2 = unknown_bytes(&s->level);
	same_bytes(unknown2, unknown0, "the unknown subtree after two saves");
	assert(s->player.x == ex && s->player.z == ez && "player position");
	same_inventory(s->player.inventory.items, expect_inv);
	for(int k = 0; k < CHUNKS; k++)
		assert(!memcmp(split_populate(s, k, 1)->ids, s_expect_ids[k], IDS)
			   && "chunk records");
	printf("reload: level.dat (%zu B uncompressed), position, full inventory, "
		   "%d chunks equal; the %zu-byte unknown subtree is byte-identical "
		   "after both saves\n", live2.len, CHUNKS, unknown0.len);
	buffer_free(&reloaded);
	buffer_free(&live2);
	buffer_free(&unknown0);
	buffer_free(&unknown2);
	split_destroy(s);
	printf("PASS test_save_carve_checkpoint %s\n",
		   m == SEAM_ALL ? "snapshot_refused" : "cold_large_level");
	return 0;
}

static int host_guest_map_mode(void) {
	struct server_local* s = admitted_fixture(); /* a real admitted guest */
	assert(s->guest_actor);
	string_set_str(s->level_name, split_path); /* as the other admitted tests do */
	inject_unknown(&s->level);
	struct buffer unknown0 = unknown_bytes(&s->level);
	fill_inventory(&s->player.inventory, 4);
	fill_inventory(&s->guest_actor->inventory, 5);
	struct item_data host_inv[INVENTORY_SIZE], guest_inv[INVENTORY_SIZE];
	memcpy(host_inv, s->player.inventory.items, sizeof host_inv);
	memcpy(guest_inv, s->guest_actor->inventory.items, sizeof guest_inv);
	struct map_data md;
	map_data_set_defaults(&md, 64, -64, 0);
	for(size_t k = 0; k < MAP_DATA_COLORS_SIZE; k++)
		md.colors[k] = (uint8_t)((k * 13) % 56);
	assert(item_map_cache_install(s, 7, &md, true)); /* dirty */

	unsigned r = checkpoint_under(s, SEAM_WII_HOLE);
#ifndef SAVE_RESERVE_RED_BASE
	assert(r <= 1 && "at most the optional baseline copy");
#endif
	(void)r;
	/* the card, read with no server */
	struct buffer card = gunzip_file(string_get_cstr(s->level.file_name));
	struct buffer live = live_level_bytes(&s->level);
	same_bytes(card, live, "level.dat on the card is the live level");
	nbt_node* tree = nbt_parse(card.data, card.len);
	assert(tree);
	struct item_data got[INVENTORY_SIZE];
	memset(got, 0, sizeof got);
	assert(item_nbt_read_list(nbt_find_by_path(tree, ".Data.Player.Inventory"),
							  got, INVENTORY_SIZE, true));
	same_inventory(got, host_inv);
	memset(got, 0, sizeof got);
	nbt_node* g = nbt_find_by_path(tree, ".Data.CaveWiiGuest.Inventory");
	if(!g) g = nbt_find_by_path(tree, ".Data.CaveWiiGuest.Player.Inventory");
	assert(g && "the guest's inventory is in level.dat");
	assert(item_nbt_read_list(g, got, INVENTORY_SIZE, true));
	same_inventory(got, guest_inv);
	nbt_node* u = nbt_find_by_path(tree, UNKNOWN_PATH);
	struct buffer unknown1 = nbt_dump_binary(u);
	same_bytes(unknown1, unknown0, "the unknown subtree on the card");
	nbt_free(tree);
	struct map_data back;
	assert(map_data_archive_load(s->level_name, 7, &back));
	assert(!memcmp(back.colors, md.colors, sizeof md.colors)
		   && back.x_center == 64 && back.z_center == -64 && "the dirty map");
	printf("host + guest full inventories, the unknown subtree and the dirty "
		   "map are on the card exactly\n");
	buffer_free(&card);
	buffer_free(&live);
	buffer_free(&unknown0);
	buffer_free(&unknown1);
	teardown(s);
	printf("PASS test_save_carve_checkpoint host_guest_map\n");
	return 0;
}

static int menu_refusal_mode(const char* self) {
	spawn_child_world(self);
	clin_test_set_rpc_observer(observe_load_failed, NULL);
	carve(SEAM_WII_HOLE); /* full from boot: server_local_init's take fails */
	struct server_local* s = boot();
	struct nbt_save_reserve_stats p;
	assert(nbt_save_reserve_stats(&p) && p.size == 0);
	for(int attempt = 0; attempt < 2; attempt++) {
		struct server_rpc call = {.type = SRPC_LOAD_WORLD};
		string_init_set_str(call.payload.load_world.name, split_path);
		assert(svin_rpc_send(&call));
		server_local_test_process_messages(s);
		clin_drain_discard();
	}
	carve(SEAM_OFF);
	printf("menu load with the reserve refused: %u LOAD_FAILED, reason \"%s\"\n",
		   s_failed_msgs, s_failed_reason);
	/* One card; the retry stays refused: the card says "Restart CavEX to
	 * continue", and a restart is a fresh process (the other modes). */
	assert(s_failed_msgs == 1 && s->load_failure_terminal && !s->player.has_pos);
	/* screen_load_world.c shows it under "Could not open world". */
	assert(!strcmp(s_failed_reason, "Not enough memory to save this world"));
	printf("PASS test_save_carve_checkpoint menu_refusal\n");
	test_fixture_dir_cleanup(split_path);
	return 0;
}

/* ---- level_gzip_bytes ---------------------------------------------------- */
static void small_chunk(struct server_chunk* sc, uint32_t seed) {
	memset(sc, 0, sizeof *sc);
	sc->ids = malloc(IDS);
	sc->metadata = malloc(IDS / 2);
	sc->lighting_sky = malloc(IDS / 2);
	sc->lighting_torch = malloc(IDS / 2);
	sc->heightmap = malloc(256);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
	for(int i = 0; i < IDS; i++) sc->ids[i] = (uint8_t)((i * 31 + seed) % 7);
	for(int i = 0; i < IDS / 2; i++) {
		sc->metadata[i] = (uint8_t)(i + seed);
		sc->lighting_sky[i] = 0xFF;
		sc->lighting_torch[i] = (uint8_t)(i * seed);
	}
	memset(sc->heightmap, 64, 256);
	sc->populated = true;
	sc->modified = true;
}
static void small_chunk_free(struct server_chunk* sc) {
	free(sc->ids); free(sc->metadata); free(sc->lighting_sky);
	free(sc->lighting_torch); free(sc->heightmap);
}
struct gzip_run {
	struct buffer level[4], map, chunk[3];
};
static void file_of(char* out, size_t n, const char* dir, const char* rel) {
	snprintf(out, n, "%s/%s", dir, rel);
}
/* One path through: chunk, level, chunk, level (+ the injected failures on
 * the reserve path), chunk, level, map. */
static void gzip_run(const char* tag, bool reserve, struct gzip_run* out) {
	char dir[200], path[260];
	test_fixture_dir(tag, dir, sizeof dir);
	MKDIR(dir);
	snprintf(path, sizeof path, "%s/region", dir);
	MKDIR(path);
	if(reserve) assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	else {
		nbt_save_reserve_close();
		assert(!nbt_save_scope_begin() && "the reference path has no reserve");
	}
	string_t name;
	string_init_set_str(name, dir);
	struct level_archive la;
	assert(level_archive_create_new(&la, name, 4242, (vec3) {8.5F, 70.0F, 8.5F}));
	struct region_archive ra;
	assert(region_archive_create_new(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	file_of(path, sizeof path, dir, "level.dat");
	struct server_chunk sc;
	int64_t t = 1000;
	for(int step = 0; step < 3; step++) {
		small_chunk(&sc, (uint32_t)(step + 1));
		assert(region_archive_set_chunk(&ra, step, 0, &sc, NULL, NULL));
		small_chunk_free(&sc);
		t += 1000;
		assert(level_archive_write(&la, LEVEL_TIME, &t));
#ifndef SAVE_RESERVE_RED_BASE
		if(reserve && step == 1) {
			/* a codec-init failure (the gzip state cannot be placed) */
			nbt_save_codec_test_faults(1, 0);
			assert(!level_archive_save(&la) && "injected init failure");
		}
		if(reserve && step == 2) {
			/* a deflate failure mid-stream */
			nbt_save_codec_test_faults(0, 1);
			assert(!level_archive_save(&la) && "injected deflate failure");
		}
#endif
		assert(level_archive_save(&la));
		out->level[step] = read_file(path);
	}
	assert(region_archive_sync(&ra));
	for(int step = 0; step < 3; step++) {
		uint32_t entry = ra.offsets[step];
		assert(!fseek(ra.file, (long)(entry >> 8) * REGION_SECTOR_SIZE, SEEK_SET));
		size_t n = (entry & 255) * REGION_SECTOR_SIZE;
		out->chunk[step] = (struct buffer) {malloc(n), n, n, 0};
		assert(fread(out->chunk[step].data, 1, n, ra.file) == n);
	}
	struct map_data md;
	map_data_set_defaults(&md, 0, 0, 0);
	for(size_t k = 0; k < MAP_DATA_COLORS_SIZE; k++)
		md.colors[k] = (uint8_t)((k * 7) % 56);
	assert(map_data_archive_save(name, 3, &md));
	file_of(path, sizeof path, dir, "data/map_3.dat");
	out->map = read_file(path);
	assert(region_archive_destroy(&ra));
	level_archive_destroy(&la);
	string_clear(name);
	if(!reserve) assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	struct nbt_save_reserve_stats st;
	nbt_save_reserve_stats_live(&st);
	assert(st.used == st.fixed && st.leaks == 0);
	test_fixture_dir_cleanup(dir);
}
static int level_gzip_mode(void) {
#ifdef SAVE_RESERVE_RED_BASE
	return 2;
#endif
	struct gzip_run a, b;
	gzip_run("save_carve_gzip_reserve", true, &a);
	gzip_run("save_carve_gzip_plain", false, &b);
	for(int k = 0; k < 3; k++) {
		same_bytes(a.level[k], b.level[k], "level.dat file");
		same_bytes(a.chunk[k], b.chunk[k], "chunk record");
	}
	same_bytes(a.map, b.map, "map_3.dat file");
	assert(a.level[0].len > 10 && a.level[0].data[0] == 0x1f
		   && a.level[0].data[1] == 0x8b && a.level[0].data[3] == 0
		   && !memcmp(a.level[0].data + 4, "\0\0\0\0", 4)
		   && a.level[0].data[9] == 0 && "gzip header: no flags, MTIME 0, OS 0");
	printf("level.dat x3 (chunk/level/chunk/level/chunk/level, after an injected "
		   "codec-init failure and a deflate failure), 3 chunk records and "
		   "map_3.dat: byte-identical to the reserve-closed path\n");
	printf("PASS test_save_carve_checkpoint level_gzip_bytes\n");
	return 0;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	harness_init(); /* blocks, items, recipes, client + server inboxes */
	if(argc > 2 && !strcmp(argv[1], "create"))
		return create_mode(argv[2]);
	const char* mode = argc > 1 ? argv[1] : "cold_large_level";
	if(!strcmp(mode, "cold_large_level")) return cold_mode(argv[0], SEAM_WII_HOLE);
	if(!strcmp(mode, "snapshot_refused")) return cold_mode(argv[0], SEAM_ALL);
	if(!strcmp(mode, "host_guest_map")) return host_guest_map_mode();
	if(!strcmp(mode, "menu_refusal")) return menu_refusal_mode(argv[0]);
	if(!strcmp(mode, "level_gzip_bytes")) return level_gzip_mode();
	fprintf(stderr, "unknown mode %s\n", mode);
	return 2;
}
