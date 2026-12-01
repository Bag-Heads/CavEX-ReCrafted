/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 * Independent decompile-derived vectors: tests/oracle/mapfill/beta-1.7.3.
 * ItemMap.java:40-207; manifest pins source hashes and fixture formulas. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define MAP_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MAP_MKDIR(p) mkdir(p, 0777)
#endif

#include "block/blocks.h"
#include "item/items/item_map.h"
#include "network/map_data.h"
#include "network/map_fill.h"
#include "network/region_archive.h"
#include "network/server_world.h"
#include "oracle/mapfill/beta-1.7.3/checkpoints.h"
#include "platform/thread.h"
#include "support/test_fixture_dir.h"

static struct server_world w;
static struct map_data md;
static const double positions[3][2]
	= {{.25, .75}, {19.75, -17.25}, {-23.25, 25.75}};

static void fixture(struct server_chunk* sc, int cx, int cz) {
	server_chunk_init(sc);
	assert(server_chunk_arrays_alloc(sc));
	memset(sc->metadata, 0, SERVER_CHUNK_NIBBLE_BYTES);
	memset(sc->lighting_sky, 0, SERVER_CHUNK_NIBBLE_BYTES);
	memset(sc->lighting_torch, 0, SERVER_CHUNK_NIBBLE_BYTES);
	for(unsigned lx = 0; lx < 16; lx++)
		for(unsigned lz = 0; lz < 16; lz++) {
			int x = cx * 16 + (int)lx, z = cz * 16 + (int)lz;
			int g = 40 + (((uint32_t)x ^ ((uint32_t)z * 3u)) & 15u);
			unsigned kind = ((uint32_t)cx + (uint32_t)cz * 2u) & 7u;
			int d = 1 + (((uint32_t)x + (uint32_t)z) & 7u);
			int h = g + 1;
			if(kind == 2)
				h = g + d + 1;
			if(kind == 4 || kind == 7)
				h = g + 2;
			if(kind == 6)
				h = g - 3;
			sc->heightmap[lx + lz * 16] = (uint8_t)h;
			for(int y = 0; y < 128; y++) {
				uint8_t id = 0;
				if(y == 0)
					id = 7;
				else if(y < g)
					id = 1;
				else if(y == g) {
					const uint8_t top[8]
						= {1, 2, 12, 3, 1, ((x + z) & 1) ? 5 : 1, 12, 3};
					id = top[kind];
				} else if(kind == 2 && y <= g + d)
					id = 9;
				else if(y == g + 1) {
					if(kind == 3)
						id = 78;
					if(kind == 4)
						id = 50;
					if(kind == 7)
						id = 20;
				}
				sc->ids[lx * 2048 + lz * 128 + (unsigned)y] = id;
			}
		}
	sc->populated = true;
}
static void install_fixture(void) {
	for(int cx = -14; cx <= 8; cx++)
		for(int cz = -14; cz <= 8; cz++) {
			struct server_chunk sc;
			fixture(&sc, cx, cz);
			dict_server_chunks_set_at(w.chunks, S_CHUNK_ID(cx, cz), sc);
		}
}
static void remove_far(bool save) {
	server_world_save_batch_begin(&w);
	/* Player starts in chunk(-3,-4); Wii MAX_VIEW_DISTANCE=5. */
	for(int cx = -14; cx <= 8; cx++)
		for(int cz = -14; cz <= 8; cz++) {
			if(abs(cx + 3) <= 5 && abs(cz + 4) <= 5)
				continue;
			int64_t key = S_CHUNK_ID(cx, cz);
			struct server_chunk* sc = dict_server_chunks_get(w.chunks, key);
			assert(sc);
			if(save) {
				struct region_archive* ra
					= server_world_chunk_region_create(&w, cx, cz);
				assert(ra
					   && region_archive_set_chunk(ra, cx, cz, sc, NULL, NULL));
			}
			server_world_chunk_destroy(sc);
			dict_server_chunks_erase(w.chunks, key);
		}
	assert(server_world_save_batch_end(&w));
	assert(server_world_sync_regions(&w));
	assert(dict_server_chunks_size(w.chunks) == 121);
}
static void initialize_map(int scale, enum world_dim dimension) {
	map_data_set_defaults(&md, -37, -53, dimension);
	md.scale = (int8_t)scale;
	for(unsigned i = 0; i < sizeof(md.colors); i++)
		md.colors[i] = (uint8_t)(17u * i + 3u);
}
static void compare_golden(int scale, bool nether, const char* mode) {
	char path[256];
	snprintf(path, sizeof(path),
			 "tests/oracle/mapfill/beta-1.7.3/%s-scale%d.bin",
			 nether ? "nether" : "overworld", scale);
	FILE* f = fopen(path, "rb");
	assert(f);
	for(unsigned i = 0; i < sizeof(md.colors); i++) {
		int expected = fgetc(f);
		if(expected < 0 || md.colors[i] != expected) {
			fprintf(
				stderr,
				"FAIL %s scale%d first divergence x=%u z=%u got=%u Beta=%d\n",
				mode, scale, i % 128, i / 128, md.colors[i], expected);
			fflush(stderr);
			abort();
		}
	}
	assert(fgetc(f) == EOF);
	assert(fclose(f) == 0);
	printf("PASS %s scale%d: all16384 map bytes identical to Beta-derived "
		   "golden\n",
		   mode, scale);
}
static uint64_t color_hash(void) {
	uint64_t hash = UINT64_C(14695981039346656037);
	for(size_t k = 0; k < sizeof(md.colors); k++)
		hash = (hash ^ md.colors[k]) * UINT64_C(1099511628211);
	return hash;
}
static void scan_path(int scale, bool nether, bool cold) {
	initialize_map(scale, nether ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD);
	for(unsigned p = 0; p < 3; p++) {
		unsigned cycles = 0;
		/* Cold I/O availability is deliberately outside the exact-timing claim.
		 * Complete full 16-stripe sweeps until every dependency is ready, then
		 * one all-ready sweep. Static world + same ordered path must converge
		 * to the same bytes; no rendering/terrain generation surrogate. */
		for(;;) {
			struct map_fill_stats before, after;
			map_fill_get_stats(&before);
			for(unsigned tick = 0; tick < 16; tick++) {
				map_fill_tick(&w);
				(void)item_map_update_data_w(&w, &md, -37 + positions[p][0],
											 -53 + positions[p][1]);
				if(cold)
					thread_msleep(1);
			}
			map_fill_get_stats(&after);
			cycles++;
			if(!cold || before.deferred_columns == after.deferred_columns)
				break;
			assert(cycles < 300 && !after.errors && !after.absent);
		}
		printf("path%u scale%d cold=%u sweeps=%u hash=%016llx\n", p, scale,
			   cold, cycles, (unsigned long long)color_hash());
		assert(color_hash() == mapfill_beta_checkpoint[nether ? 5 : scale][p]);
	}
	compare_golden(scale, nether,
				   cold ? "saved beyond Wii radius5" : "all resident");
}
static void wait_ready(unsigned lane, int cx, int cz) {
	for(unsigned n = 0; n < 10000; n++) {
		map_fill_tick(&w);
		if(map_fill_ready(&w, lane, cx, cz) == MAP_FILL_READY)
			return;
		thread_msleep(1);
	}
	assert(!"map cache completion timeout");
}
static void cache_lifetimes(void) {
	const int cx = -10, cz = -10;
	assert(map_fill_reset());
	assert(server_world_sync_regions(&w));
	struct region_archive* refused_ra
		= server_world_chunk_region_create(&w, cx, cz);
	assert(refused_ra);
	region_archive_test_io_hold(true);
	assert(!region_archive_test_io_incomplete());
	/* No jobs remain and the worker is held: this handle has no worker
	 * references. Force the real submit path to see non-IDLE, without a
	 * timed helper thread or a new production fail-injection seam. */
	uint8_t idle_state = refused_ra->io_state;
	refused_ra->io_state = UINT8_MAX;
	map_fill_tick(&w);
	assert(map_fill_ready(&w, 0, cx, cz) == MAP_FILL_PENDING);
	struct map_fill_stats before, stats;
	map_fill_get_stats(&before);
	refused_ra->io_state = idle_state;
	assert(!before.requests && !before.completed && !before.errors);
	assert(!region_archive_test_io_incomplete());
	/* A refused attempt uses this tick's budget, but owns no snapshot. */
	assert(map_fill_ready(&w, 0, cx, cz) == MAP_FILL_PENDING);
	map_fill_get_stats(&before);
	assert(!before.requests);
	/* The IO queue uses try-lock admission. Even with execution held, its
	 * mutex may briefly be owned by the waking worker. Drive later ticks
	 * until ONE job is admitted before testing in-flight invalidation. */
	unsigned attempts;
	for(attempts = 0; attempts < 10000; attempts++) {
		map_fill_tick(&w);
		assert(map_fill_ready(&w, 0, cx, cz) == MAP_FILL_PENDING);
		map_fill_get_stats(&before);
		if(before.requests)
			break;
		thread_msleep(1);
	}
	if(!before.requests)
		fprintf(stderr, "map admission timeout: attempts=%u requests=%u "
				"completed=%u errors=%u incomplete=%u\n", attempts,
				before.requests, before.completed, before.errors,
				region_archive_test_io_incomplete());
	assert(before.requests == 1);
	assert(!before.completed && !before.errors);
	assert(region_archive_test_io_incomplete() == 1);
	assert(map_fill_ready(&w, 0, cx, cz) == MAP_FILL_PENDING);
	map_fill_get_stats(&stats);
	assert(stats.requests == 1);
	printf("PASS forced submit refusal: requests=0; later admission: "
		   "requests=1 pending=1 after %u attempts\n", attempts + 1);
	struct server_chunk edited;
	fixture(&edited, cx, cz);
	edited.ids[100] = 5;
	edited.heightmap[0] = 101;
	dict_server_chunks_set_at(w.chunks, S_CHUNK_ID(cx, cz), edited);
	struct map_fill_column sample;
	assert(map_fill_read(&w, 0, cx * 16, cz * 16, &sample));
	assert(sample.id == 5 && sample.y == 101); /* live edit outranks pending */
	struct region_archive* ra = server_world_chunk_region_create(&w, cx, cz);
	assert(ra && region_archive_set_chunk(ra, cx, cz, &edited, NULL, NULL));
	struct server_chunk* installed
		= dict_server_chunks_get(w.chunks, S_CHUNK_ID(cx, cz));
	server_world_chunk_destroy(installed);
	dict_server_chunks_erase(w.chunks, S_CHUNK_ID(cx, cz));
	region_archive_test_io_hold(false);
	wait_ready(0, cx, cz);
	map_fill_get_stats(&stats);
	assert(stats.stale == 1); /* old pinned completion never overwrote edit */
	assert(map_fill_read(&w, 0, cx * 16, cz * 16, &sample));
	assert(sample.id == 5 && sample.y == 101);
	puts("PASS in-flight invalidation, live edit, save/evict, newest summary");

	/* Retiring data is authoritative even if the archive index rolled back.

	 * * The archive test separately injects publication failure; this drives
	 * the
	 * actual cache selection with the surviving retry source. */
	fixture(&edited, cx, cz);
	edited.ids[103] = 12;
	edited.heightmap[0] = 104;
	struct buffer retained = BUFFER_INIT;
	assert(region_archive_set_chunk_retain(ra, cx, cz, &edited, NULL, NULL,
										   &retained));
	server_world_chunk_destroy(&edited);
	assert(retained.data);
	/* Make the durable fallback distinguishable: ignoring the retained ring

	 * * would now return planks5/Y101 instead of sand12/Y104. */
	fixture(&edited, cx, cz);
	edited.ids[100] = 5;
	edited.heightmap[0] = 101;
	assert(region_archive_set_chunk(ra, cx, cz, &edited, NULL, NULL));
	server_world_chunk_destroy(&edited);
	wait_ready(0, cx, cz);
	assert(map_fill_read(&w, 0, cx * 16, cz * 16, &sample));
	assert(sample.id == 5 && sample.y == 101);
	w.retiring[0]
		= (struct server_world_retiring) {.active = true,
										  .id = S_CHUNK_ID(cx, cz),
										  .save_job = UINT64_C(987654321),
										  .record = retained};
	wait_ready(0, cx, cz);
	assert(map_fill_read(&w, 0, cx * 16, cz * 16, &sample));
	assert(sample.id == 12 && sample.y == 104);
	w.retiring[0].active = false;
	buffer_free(&w.retiring[0].record);
	puts("PASS retained retirement source wins at map cache selection");

	/* Two collisions 18 chunks apart keep the host continuously cold. The
	 *
	 * guest's fixed request must progress despite host-first dispatch. */
	assert(map_fill_reset());
	bool guest_ready = false;
	for(unsigned n = 0; n < 128; n++) {
		map_fill_tick(&w);
		map_fill_get_stats(&before);
		(void)map_fill_ready(&w, 0, -13, -13);
		(void)map_fill_ready(&w, 0, 5, -13);
		guest_ready = map_fill_ready(&w, 1, -12, -13) == MAP_FILL_READY;
		map_fill_get_stats(&stats);
		assert(stats.requests - before.requests <= 1);
		if(guest_ready) {
			printf(
				"PASS host-first fairness guest ready after%u opportunities\n",
				n + 1);
			break;
		}
		thread_msleep(1);
	}
	assert(guest_ready);
	/* Reusing a world slot/generation cannot reuse its old summary. */
	uint32_t old_generation = w.generation;
	w.generation++;
	assert(!map_fill_read(&w, 1, -12 * 16, -13 * 16, &sample));
	wait_ready(1, -12, -13);
	assert(map_fill_read(&w, 1, -12 * 16, -13 * 16, &sample));
	w.generation = old_generation;
	assert(!map_fill_read(&w, 1, -12 * 16, -13 * 16, &sample));
	puts("PASS world-generation replacement refuses stale keyed summary");
	/* Reset and shutdown own an outstanding worker until it completes. They

	 * * are lifecycle operations; the gameplay polls above never wait. */
	for(unsigned n = 0; n < 8; n++) {
		assert(map_fill_reset());
		map_fill_tick(&w);
		(void)map_fill_ready(&w, 0, -11, -13);
	}
	assert(map_fill_reset());
	map_fill_get_stats(&stats);
	assert(!stats.requests && !stats.completed);
	puts("PASS repeated lifecycle reset with pending work; bounded singleton");
}
int main(int argc, char** argv) {
	bool absent_only = argc > 1 && !strcmp(argv[1], "absent");
	char root[256];
	test_fixture_dir("map_fill", root, sizeof(root));
	assert(MAP_MKDIR(root) == 0);
	string_t name;
	string_init_set_str(name, root);
	blocks_init();
	server_world_create(&w, name, WORLD_DIM_OVERWORLD, 42, true);
	install_fixture();
	if(absent_only) {
		remove_far(false);
		assert(map_fill_reset());
		initialize_map(3, WORLD_DIM_OVERWORLD);
		uint8_t old[MAP_DATA_COLORS_SIZE];
		memcpy(old, md.colors, sizeof(old));
		for(unsigned n = 0; n < 32; n++) {
			map_fill_tick(&w);
			item_map_update_data_w(&w, &md, -36.75, -52.25);
			thread_msleep(1);
		}
		struct map_fill_stats stats;
		map_fill_get_stats(&stats);
		assert(stats.absent && stats.deferred_columns);
		assert(map_fill_ready(&w, 0, -10, -11) != MAP_FILL_READY);
		/* x=78 worldX=80 (>radius5) must retain its original pixel. */
		assert(md.colors[78 + 64 * 128] == old[78 + 64 * 128]);
		assert(md.colors[64 + 64 * 128]
			   != old[64 + 64 * 128]); /* live center still paints */
		printf("PASS fresh absent terrain explicit NEEDS_GENERATION: "
			   "absent=%u, pixels retained; G3 remains unproven\n",
			   stats.absent);
	} else {
		for(int scale = 0; scale <= 4; scale++)
			scan_path(scale, false, false);
		w.dimension = WORLD_DIM_NETHER;
		scan_path(3, true, false);
		w.dimension = WORLD_DIM_OVERWORLD;
		remove_far(true);
		assert(map_fill_reset());
		for(int scale = 0; scale <= 4; scale++)
			scan_path(scale, false, true);
		struct map_fill_stats stats;
		map_fill_get_stats(&stats);
		assert(stats.completed > 100 && stats.cache_bytes < 768u * 1024u);
		assert(stats.total_limit_bytes < 2u * 1024u * 1024u);
		printf("BUDGET cache=%zu snapshot=%zu total_limit=%zu bytes "
			   "requests=%u completed=%u stale=%u max "
			   "submit/poll/copy=%u/%u/%u us, completion=%u us (HOST ONLY)\n",
			   stats.cache_bytes, stats.snapshot_bytes, stats.total_limit_bytes,
			   stats.requests, stats.completed, stats.stale,
			   stats.submit_max_us, stats.poll_max_us, stats.copy_max_us,
			   stats.completion_max_us);
		cache_lifetimes();
	}
	map_fill_shutdown();
	server_world_discard(&w);
	string_clear(name);
	test_fixture_dir_cleanup(root);
	return 0;
}
