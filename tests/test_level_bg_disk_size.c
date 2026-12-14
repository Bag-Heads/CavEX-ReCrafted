/* Audit 2026-12-07 S1: verify level_archive_save_background_disk_size()
 * computes SizeOnDisk on the deferred IO worker in strict FIFO order and
 * matches synchronous level_archive_disk_size() byte-for-byte both in memory
 * and in the reloaded level.dat — INCLUDING when an open region_archive has
 * queued deferred writes inside an active fflush()-only save batch! Also
 * verifies unchanged-image skipping, explicit LEVEL_DISK_SIZE precedence, and
 * synchronous fallback when deferred IO is disabled. */
#include "support/test_fixture_dir.h"

#include "network/level_archive.h"
#include "network/region_archive.h"
#include "network/server_world.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif

static void write_file_bytes(const char* path, size_t nbytes, uint8_t fill) {
	FILE* f = fopen(path, "wb");
	assert(f != NULL);
	uint8_t buf[512];
	memset(buf, fill, sizeof(buf));
	size_t rem = nbytes;
	while(rem > 0) {
		size_t chunk = rem < sizeof(buf) ? rem : sizeof(buf);
		assert(fwrite(buf, 1, chunk, f) == chunk);
		rem -= chunk;
	}
	assert(fclose(f) == 0);
}

static int64_t read_disk_size_from_disk(const char* world_dir) {
	struct level_archive verify;
	string_t dir;
	string_init_set_str(dir, world_dir);
	bool ok = level_archive_create(&verify, dir);
	string_clear(dir);
	assert(ok);
	int64_t sz = -1;
	assert(level_archive_read(&verify, LEVEL_DISK_SIZE, &sz, 0));
	level_archive_discard(&verify);
	return sz;
}

int main(void) {
	char root[256];
	test_fixture_dir("test_level_bg_disk_size_tmp", root, sizeof(root));
	assert(MKDIR(root) == 0);
	char region_dir[300], dim_dir[300], dim_region_dir[300];
	char mcr_ow[340], mcr_ne[340];
	snprintf(region_dir, sizeof(region_dir), "%s/region", root);
	snprintf(dim_dir, sizeof(dim_dir), "%s/DIM-1", root);
	snprintf(dim_region_dir, sizeof(dim_region_dir), "%s/DIM-1/region", root);
	snprintf(mcr_ow, sizeof(mcr_ow), "%s/region/r.1.0.mcr", root);
	snprintf(mcr_ne, sizeof(mcr_ne), "%s/DIM-1/region/r.0.0.mcr", root);
	assert(MKDIR(region_dir) == 0);
	assert(MKDIR(dim_dir) == 0);
	assert(MKDIR(dim_region_dir) == 0);

	string_t wdir;
	string_init_set_str(wdir, root);
	struct level_archive la;
	assert(level_archive_create_new(&la, wdir, 12345, (vec3){0.5f, 65.0f, 0.5f}));
	int64_t t0 = 100;
	assert(level_archive_write(&la, LEVEL_TIME, &t0));
	assert(level_archive_save(&la));

	/* Seed both Overworld (closed r.1.0.mcr) and Nether region files. */
	write_file_bytes(mcr_ow, 8192, 0x11);
	write_file_bytes(mcr_ne, 4096, 0x22);

	/* 1. Deferred IO worker enabled + REAL open region_archive with queued
	 *    deferred writes inside an active fflush()-only save batch: the
	 *    immutable logical-size snapshot must match synchronous
	 *    level_archive_disk_size() byte-for-byte even before batch_end/fsync. */
	region_archive_deferred_io_enable(true);
	struct region_archive ra;
	assert(region_archive_create_new(&ra, wdir, 0, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	struct server_chunk* sc = calloc(1, sizeof(*sc));
	assert(sc != NULL);
	sc->ids = calloc(1, 32768);
	sc->metadata = calloc(1, 16384);
	sc->lighting_sky = calloc(1, 16384);
	sc->lighting_torch = calloc(1, 16384);
	sc->heightmap = calloc(1, 256);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch && sc->heightmap);
	memset(sc->ids, 1, 4096);
	assert(region_archive_set_chunk(&ra, 0, 0, sc, NULL, NULL));
	memset(sc->ids, 2, 4096);
	assert(region_archive_set_chunk(&ra, 1, 0, sc, NULL, NULL));

	int64_t expected1 = level_archive_disk_size(&la);
	assert(expected1 > 12288);

	int64_t t1 = 200;
	assert(level_archive_write(&la, LEVEL_TIME, &t1));
	assert(level_archive_save_background_disk_size(&la));
	level_archive_settle_pending(&la);

	int64_t in_mem1 = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem1, 0));
	int64_t on_disk1 = read_disk_size_from_disk(root);
	assert(in_mem1 == expected1);
	assert(on_disk1 == expected1);

	/* Close the batch and destroy the region handle cleanly. */
	assert(region_archive_batch_end(&ra));
	assert(region_archive_destroy(&ra));
	free(sc->ids);
	free(sc->metadata);
	free(sc->lighting_sky);
	free(sc->lighting_torch);
	free(sc->heightmap);
	free(sc);

	/* 2. Region file grows: background disk_size picks up exact new size. */
	write_file_bytes(mcr_ow, 16384, 0x33);
	int64_t expected2 = level_archive_disk_size(&la);
	assert(expected2 > expected1);

	int64_t t2 = 300;
	assert(level_archive_write(&la, LEVEL_TIME, &t2));
	assert(level_archive_save_background_disk_size(&la));
	level_archive_settle_pending(&la);

	int64_t in_mem2 = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem2, 0));
	int64_t on_disk2 = read_disk_size_from_disk(root);
	assert(in_mem2 == expected2);
	assert(on_disk2 == expected2);

	/* 3. Unchanged world: once level.dat/_old sizes settle, a repeat save
	 *    matches retained_copy cleanly and skips rewriting level.dat. */
	int64_t expected3 = level_archive_disk_size(&la);
	assert(level_archive_save_background_disk_size(&la));
	level_archive_settle_pending(&la);
	int64_t in_mem3 = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem3, 0));
	assert(in_mem3 == expected3);

	int64_t expected3b = level_archive_disk_size(&la);
	assert(level_archive_save_background_disk_size(&la));
	level_archive_settle_pending(&la);
	int64_t in_mem3b = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem3b, 0));
	assert(in_mem3b == expected3b);
	assert(!la.modified);

	/* 4. Explicit LEVEL_DISK_SIZE write while background save is pending
	 *    must not be clobbered when the older job settles. */
	int64_t t3 = 400;
	assert(level_archive_write(&la, LEVEL_TIME, &t3));
	assert(level_archive_save_background_disk_size(&la));
	int64_t explicit_sz = 987654321LL;
	assert(level_archive_write(&la, LEVEL_DISK_SIZE, &explicit_sz));
	level_archive_settle_pending(&la);
	int64_t in_mem4 = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem4, 0));
	assert(in_mem4 == explicit_sz);

	/* 5. Synchronous fallback when deferred IO is disabled. */
	region_archive_deferred_io_enable(false);
	int64_t expected5 = level_archive_disk_size(&la);
	assert(level_archive_save_background_disk_size(&la));
	int64_t in_mem5 = -1;
	assert(level_archive_read(&la, LEVEL_DISK_SIZE, &in_mem5, 0));
	int64_t on_disk5 = read_disk_size_from_disk(root);
	assert(in_mem5 == expected5);
	assert(on_disk5 == expected5);

	level_archive_destroy(&la);
	string_clear(wdir);
	test_fixture_dir_cleanup(root);
	printf("test_level_bg_disk_size: PASS\n");
	return 0;
}
