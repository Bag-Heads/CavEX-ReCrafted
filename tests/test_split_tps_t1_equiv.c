#include "support/test_fixture_dir.h"

#include "block/blocks.h"
#include "network/ckpt_undo.h"
#include "network/entity_archive.h"
#include "network/region_archive.h"
#include "network/server_world.h"
#include "network/tile_entities_nbt.h"

#include <assert.h>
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
#define MKDIR(p) mkdir((p), 0755)
#endif

static void make_world_dirs(const char* root) {
	char path[600];
	MKDIR(root);
	snprintf(path, sizeof(path), "%s/region", root);
	MKDIR(path);
	snprintf(path, sizeof(path), "%s/DIM-1", root);
	MKDIR(path);
	snprintf(path, sizeof(path), "%s/DIM-1/region", root);
	MKDIR(path);
}

static uint32_t fsync_count_now(void) {
	uint32_t stats[24] = {0};
	region_archive_journal_stats(stats);
	return stats[4]; /* RJ_FSYNCS */
}

static uint8_t* read_file_all(const char* path, size_t* out_len) {
	FILE* f = fopen(path, "rb");
	assert(f);
	assert(fseek(f, 0, SEEK_END) == 0);
	long sz = ftell(f);
	assert(sz >= 0);
	assert(fseek(f, 0, SEEK_SET) == 0);
	uint8_t* buf = malloc((size_t)sz + 1u);
	assert(buf);
	if(sz > 0)
		assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
	assert(fclose(f) == 0);
	*out_len = (size_t)sz;
	return buf;
}

static void fill_chunk(struct server_chunk* sc, uint8_t block_id, uint8_t tag) {
	memset(sc->ids, 0, CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT);
	memset(sc->metadata, 0, CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memset(sc->lighting_sky, 0xFF, CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memset(sc->lighting_torch, 0, CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memset(sc->heightmap, 64, CHUNK_SIZE * CHUNK_SIZE);
	for(size_t i = 0; i < 4096; i++)
		sc->ids[i] = (i & 31u) == 0 ? tag : block_id;
	sc->populated = true;
	sc->modified = true;
}

static void alloc_chunk(struct server_chunk* sc) {
	memset(sc, 0, sizeof(*sc));
	sc->ids = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT, 1);
	sc->metadata = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc->lighting_sky = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc->lighting_torch = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2, 1);
	sc->heightmap = calloc(CHUNK_SIZE * CHUNK_SIZE, 1);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
}

static void free_chunk(struct server_chunk* sc) {
	free(sc->ids);
	free(sc->metadata);
	free(sc->lighting_sky);
	free(sc->lighting_torch);
	free(sc->heightmap);
	memset(sc, 0, sizeof(*sc));
}

static void write_dummy_level(const char* root, uint8_t byte_val) {
	char path[600];
	snprintf(path, sizeof(path), "%s/level.dat", root);
	FILE* f = fopen(path, "wb");
	assert(f);
	uint8_t data[16];
	memset(data, byte_val, sizeof(data));
	assert(fwrite(data, 1, sizeof(data), f) == sizeof(data));
	assert(fclose(f) == 0);
}

/* 1. Confirm V2/V3 fsync elision is completely backed out: region_archive_sync
 * ALWAYS executes its durability barrier in both sync and deferred IO modes. */
static void test_sync_always_fsyncs(bool deferred_io) {
	char root[512];
	test_fixture_dir(deferred_io ? "test_split_t1_noskip_rio"
								 : "test_split_t1_noskip_sync",
					 root, sizeof(root));
	make_world_dirs(root);
	region_archive_deferred_io_enable(deferred_io);

	string_t world_dir;
	string_init_set_str(world_dir, root);

	struct region_archive ra = {0};
	assert(region_archive_create_new(&ra, world_dir, 0, 0, WORLD_DIM_OVERWORLD));
	uint32_t f0 = fsync_count_now();
	assert(region_archive_sync(&ra));
	uint32_t f1 = fsync_count_now();
	assert(f1 > f0);
	assert(region_archive_sync(&ra));
	uint32_t f2 = fsync_count_now();
	assert(f2 > f1);

	assert(region_archive_destroy(&ra));
	assert(ra.rio_read_file == NULL);
	string_clear(world_dir);
	region_archive_deferred_io_enable(false);
	test_fixture_dir_cleanup(root);
}

/* 2. Run identical multi-chunk checkpoint + ckpt_undo workloads in sync mode
 * (baseline) and deferred-IO mode (cached rio_read_file + s_undo_framed +
 * 32 KiB setvbuf), verifying:
 *   - ra.rio_read_file is reused across consecutive concurrent reads while
 *     s_rio writes are held in flight (no per-chunk fopen/fclose thrash),
 *   - ra.rio_read_file is closed cleanly after sync / publish reconcile / destroy,
 *   - ckpt_undo.dat bytes are bit-for-bit identical between sync and deferred,
 *   - post-publish growth reopens rio_read_file cleanly past old rio_read_file_bytes,
 *   - ckpt_undo_recover_on_load restores every chunk byte-for-byte after a
 *     simulated cut before level.dat. */
static uint8_t* run_undo_arm(const char* name, bool deferred_io,
							 size_t* out_undo_len, unsigned* out_reuses) {
	char root[512];
	test_fixture_dir(name, root, sizeof(root));
	make_world_dirs(root);
	write_dummy_level(root, 0xA5);
	region_archive_deferred_io_enable(deferred_io);

	string_t world_dir;
	string_init_set_str(world_dir, root);

	struct region_archive ra = {0};
	assert(region_archive_create_new(&ra, world_dir, 0, 0, WORLD_DIM_OVERWORLD));

	struct server_chunk sc;
	alloc_chunk(&sc);

	struct chunk_tile_entities te_empty = {0};
	te_empty.legacy_flat_complete = true;
	struct chunk_entities ent_empty = {0};
	ent_empty.has_world_time = true;
	ent_empty.world_time = 100;

	/* Seed 8 chunks: even chunks canonical (te+ent complete & empty), odd
	 * chunks non-canonical (te=NULL -> forces read-back preservation path). */
	region_archive_batch_begin(&ra);
	for(int i = 0; i < 8; i++) {
		fill_chunk(&sc, BLOCK_STONE, (uint8_t)(BLOCK_DIRT + i));
		if((i & 1) == 0)
			assert(region_archive_set_chunk(&ra, i, 0, &sc, &te_empty, &ent_empty));
		else
			assert(region_archive_set_chunk(&ra, i, 0, &sc, NULL, NULL));
	}
	assert(region_archive_batch_end_inline(&ra));
	assert(region_archive_sync(&ra));
	assert(ra.rio_read_file == NULL);

	/* Capture level.dat CRC and begin ckpt_undo (32 KiB buffered). */
	char level_path[600];
	snprintf(level_path, sizeof(level_path), "%s/level.dat", root);
	uint32_t level_crc = 0;
	bool missing = false;
	assert(ckpt_undo_file_crc(level_path, &level_crc, &missing) && !missing);
	assert(ckpt_undo_begin(world_dir, level_crc));

	/* Hold deferred IO worker so chunk 0's write keeps ra.rio_incomplete > 0
	 * while chunks 1..7 run undo_before_write + read-back! */
	if(deferred_io)
		region_archive_test_io_hold(true);

	FILE* seen_rf = NULL;
	unsigned reuses = 0;
	uint32_t fb_before[REGION_FILEBUF_COUNTERS] = {0};
	region_archive_filebuf_counters(fb_before);
	ent_empty.world_time = 200;
	region_archive_batch_begin(&ra);
	for(int i = 0; i < 8; i++) {
		fill_chunk(&sc, BLOCK_COBBLESTONE, (uint8_t)(BLOCK_SAND + i));
		if((i & 1) == 0)
			assert(region_archive_set_chunk(&ra, i, 0, &sc, &te_empty, &ent_empty));
		else
			assert(region_archive_set_chunk(&ra, i, 0, &sc, NULL, NULL));
		if(deferred_io && i >= 1) {
			if(ra.rio_read_file) {
				/* Unbuffered rio_read_file MUST NOT consume REGION_FILEBUF_SLOTS. */
				uint32_t fb_now[REGION_FILEBUF_COUNTERS] = {0};
				region_archive_filebuf_counters(fb_now);
				assert(fb_now[2] <= fb_before[2]);
				if(!seen_rf)
					seen_rf = ra.rio_read_file;
				else if(ra.rio_read_file == seen_rf)
					reuses++;
			}
		}
	}
	if(deferred_io) {
		assert(seen_rf != NULL);
		assert(reuses >= 5u);
		region_archive_test_io_hold(false);
	}
	assert(region_archive_batch_end_inline(&ra));
	assert(region_archive_sync(&ra));
	/* Sync barrier MUST have closed the cached read-only handle. */
	assert(ra.rio_read_file == NULL);

	/* Snapshot ckpt_undo.dat before suspending/recovering (simulating cut). */
	ckpt_undo_suspend();
	char undo_path[600];
	snprintf(undo_path, sizeof(undo_path), "%s/%s", root, CKPT_UNDO_NAME);
	uint8_t* undo_bytes = read_file_all(undo_path, out_undo_len);

	/* Close archive, run cold-boot undo recovery (level.dat unchanged =>
	 * MUST restore all 8 chunks to their pre-checkpoint stone/dirt state!). */
	assert(region_archive_destroy(&ra));
	assert(ckpt_undo_recover_on_load(world_dir, level_path));

	memset(&ra, 0, sizeof(ra));
	assert(region_archive_create(&ra, world_dir, 0, 0, WORLD_DIM_OVERWORLD));
	for(int i = 0; i < 8; i++) {
		memset(sc.ids, 0, CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT);
		assert(region_archive_get_blocks(&ra, i, 0, &sc, NULL));
		assert(sc.ids[0] == (uint8_t)(BLOCK_DIRT + i));
		assert(sc.ids[1] == BLOCK_STONE);
	}

	/* 3. Post-publish extent growth check (deferred IO): open rio_read_file at
	 * initial extent, append chunk 9 past old EOF, publish+sync (must close old
	 * rio_read_file), then hold IO again and read chunk 9 via fresh rio_read_file. */
	if(deferred_io) {
		region_archive_test_io_hold(true);
		region_archive_batch_begin(&ra);
		fill_chunk(&sc, BLOCK_BRICKS, BLOCK_GOLD_ORE);
		assert(region_archive_set_chunk(&ra, 9, 0, &sc, &te_empty, &ent_empty));
		/* Trigger rio_read_file on an existing chunk while chunk 9 is in flight. */
		enum region_stored_kind k = REGION_STORED_ABSENT;
		struct buffer tmp = BUFFER_INIT;
		assert(region_archive_read_stored(&ra, 0, 0, &k, &tmp));
		assert(k == REGION_STORED_RAW && tmp.data);
		buffer_free(&tmp);
		assert(ra.rio_read_file != NULL);
		region_archive_test_io_hold(false);
		assert(region_archive_batch_end_inline(&ra));
		assert(region_archive_sync(&ra));
		assert(ra.rio_read_file == NULL);

		/* Now chunk 9 is published past the old extent. Hold IO on chunk 0
		 * and read chunk 9 back via rio_record_file! */
		region_archive_test_io_hold(true);
		region_archive_batch_begin(&ra);
		fill_chunk(&sc, BLOCK_IRON_ORE, BLOCK_DIAMOND_ORE);
		assert(region_archive_set_chunk(&ra, 0, 0, &sc, &te_empty, &ent_empty));
		assert(region_archive_get_blocks(&ra, 9, 0, &sc, NULL));
		assert(sc.ids[0] == BLOCK_GOLD_ORE && sc.ids[1] == BLOCK_BRICKS);
		assert(ra.rio_read_file != NULL);
		region_archive_test_io_hold(false);
		assert(region_archive_batch_end_inline(&ra));
		assert(region_archive_sync(&ra));
		assert(ra.rio_read_file == NULL);
	}

	free_chunk(&sc);
	assert(region_archive_destroy(&ra));
	assert(ra.rio_read_file == NULL);
	string_clear(world_dir);
	region_archive_deferred_io_enable(false);
	test_fixture_dir_cleanup(root);
	*out_reuses = reuses;
	return undo_bytes;
}

int main(void) {
	test_sync_always_fsyncs(false);
	test_sync_always_fsyncs(true);

	size_t len_sync = 0, len_rio = 0;
	unsigned reuses_sync = 0, reuses_rio = 0;
	uint8_t* undo_sync = run_undo_arm("test_split_t1_undo_sync", false,
									  &len_sync, &reuses_sync);
	uint8_t* undo_rio = run_undo_arm("test_split_t1_undo_rio", true,
									 &len_rio, &reuses_rio);
	assert(len_sync > 0 && len_sync == len_rio);
	assert(memcmp(undo_sync, undo_rio, len_sync) == 0);
	free(undo_sync);
	free(undo_rio);

	printf("test_split_tps_t1_equiv: PASS (undo_bytes=%zu rio_read_file_reuses=%u)\n",
		   len_rio, reuses_rio);
	return 0;
}
