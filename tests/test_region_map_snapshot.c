/* Independent NBT bytes pin the Beta ChunkLoader Blocks/HeightMap contract.
 * Source: RetroMCP b1.7.3 server ChunkLoader.java:155,159 / ItemMap.java:85.
 * The saved heights deliberately differ from a recomputation of these IDs. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "network/region_archive.h"
#include "cNBT/buffer.h"
#include "platform/mem2.h"
#include "platform/thread.h"
#include "support/test_fixture_dir.h"

static void append(struct buffer* b, const void* p, size_t n) {
	assert(!buffer_append(b, p, n));
}
static void u8(struct buffer* b, uint8_t v) { append(b, &v, 1); }
static void u32(struct buffer* b, uint32_t v) {
	uint8_t bytes[] = {v >> 24, v >> 16, v >> 8, v};
	append(b, bytes, sizeof(bytes));
}
static void tag(struct buffer* b, uint8_t type, const char* name) {
	u8(b, type); u8(b, 0); u8(b, (uint8_t)strlen(name));
	append(b, name, strlen(name));
}
static struct buffer record(w_coord_t x, w_coord_t z, uint8_t id, bool height) {
	struct buffer b = BUFFER_INIT;
	tag(&b, 10, ""); tag(&b, 10, "Level");
	tag(&b, 3, "xPos"); u32(&b, (uint32_t)x);
	tag(&b, 3, "zPos"); u32(&b, (uint32_t)z);
	tag(&b, 7, "Blocks"); u32(&b, 32768);
	for(size_t k = 0; k < 32768; k++) u8(&b, (uint8_t)(id + k % 3));
	if(height) {
		tag(&b, 7, "HeightMap"); u32(&b, 256);
		for(size_t k = 0; k < 256; k++) u8(&b, (uint8_t)(17 + k % 91));
	}
	u8(&b, 0); u8(&b, 0);
	uLongf n = compressBound(b.len);
	struct buffer out = {malloc(n), 0, n};
	assert(out.data && compress2(out.data, &n, b.data, b.len, 6) == Z_OK);
	out.len = n; buffer_free(&b);
	return out;
}
struct expected { uint8_t id; unsigned calls; };
static void check(const uint8_t* ids, const uint8_t* heights, void* ctx) {
	struct expected* e = ctx;
	for(size_t k = 0; k < 32768; k++) assert(ids[k] == (uint8_t)(e->id + k % 3));
	for(size_t k = 0; k < 256; k++) assert(heights[k] == (uint8_t)(17 + k % 91));
	e->calls++;
}
static enum region_archive_read_result finish(struct region_map_snapshot* s) {
	enum region_archive_read_result result;
	for(unsigned k = 0; k < 5000; k++) {
		if(region_archive_map_snapshot_poll(s, &result)) return result;
		thread_msleep(1);
	}
	assert(!"map snapshot worker timed out");
	return REGION_ARCHIVE_READ_ERROR;
}
static bool submit(struct region_map_snapshot* s, struct region_archive* ra,
	const char* path, w_coord_t x, w_coord_t z, const struct buffer* b,
	struct expected* e) {
	/* Admission may decline a contended queue mutex; it never waits for it. */
	for(unsigned k = 0; k < 1000; k++) {
		if(region_archive_map_snapshot_submit(s, ra, path, x, z, b, check, e))
			return true;
		thread_msleep(1);
	}
	return false;
}
static unsigned invalidations;
static uint32_t expected_hash;
static void invalidated(uint32_t hash, w_coord_t x, w_coord_t z) {
	assert(hash == expected_hash && x == -1 && z == 0);
	invalidations++;
}
static void write_region(const char* path, const struct buffer* b) {
	FILE* f = fopen(path, "wb"); assert(f);
	uint8_t* image = calloc(1, 12288); assert(image);
	/* Slot (31,0), offset 2, one sector. */
	image[31 * 4 + 2] = 2; image[31 * 4 + 3] = 1;
	uint32_t n = (uint32_t)b->len + 1;
	image[8192] = n >> 24; image[8193] = n >> 16;
	image[8194] = n >> 8; image[8195] = n; image[8196] = 2;
	assert(b->len < 4091); memcpy(image + 8197, b->data, b->len);
	assert(fwrite(image, 1, 12288, f) == 12288 && !fclose(f)); free(image);
}
int main(void) {
	mem2_init();
	region_archive_io_async_enable(false);
	region_archive_deferred_io_enable(false);
	struct region_map_snapshot* s = region_archive_map_snapshot_create();
	assert(s && !region_archive_map_snapshot_create());
	struct buffer a = record(-1, 0, 11, true), b = record(-1, 0, 21, true);
	struct expected e = {11, 0};
	assert(!region_archive_map_snapshot_submit(s, NULL, "unused", -1, 0,
		&a, check, &e)); /* no lazy thread creation */
	assert(region_archive_map_snapshot_warmup());
	region_archive_test_io_hold(true);
	region_archive_io_stats_reset();
	assert(submit(s, NULL, "unused", -1, 0, &a, &e));
	buffer_free(&a); /* worker must own its copy */
	for(unsigned k = 0; k < 10000; k++) {
		assert(!region_archive_map_snapshot_poll(s, NULL));
		assert(!region_archive_map_snapshot_release(s));
	}
	assert(!region_archive_map_snapshot_submit(s, NULL, "unused", -1, 0,
		&b, check, &e));
	uint32_t opens, reads; uint64_t bytes;
	region_archive_io_stats(&opens, &reads, &bytes);
	assert(!opens && !reads && !bytes && !e.calls);
	region_archive_test_io_hold(false);
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 1);
	assert(region_archive_map_snapshot_release(s));
	struct buffer bad = record(-1, 0, 11, false);
	assert(submit(s, NULL, "unused", -1, 0, &bad, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 1);
	assert(region_archive_map_snapshot_release(s)); buffer_free(&bad);
	assert(submit(s, NULL, "unused", -2, 0, &b, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 1);
	assert(region_archive_map_snapshot_release(s));

	char world[256], path[512];
	test_fixture_dir("test_region_map_snapshot", world, sizeof(world));
	MKDIR(world); MKDIR(test_fixture_join(world, "/region"));
	snprintf(path, sizeof(path), "%s/region/r.-1.0.mcr", world);
	a = record(-1, 0, 11, true); write_region(path, &a);
	string_t level; string_init_set_str(level, world);
	struct region_archive ra;
	assert(region_archive_create(&ra, level, -1, 0, WORLD_DIM_OVERWORLD));
	assert(!region_archive_map_snapshot_submit(s, NULL, path, -1, 0,
		NULL, check, &e)); /* disk index cannot supersede live owner */
	expected_hash = region_archive_map_path_hash(path);
	region_archive_map_snapshot_observe(invalidated);
	region_archive_test_io_hold(true);
	assert(submit(s, &ra, NULL, -1, 0, NULL, &e));
	uint32_t pinned = ra.offsets[31];
	for(unsigned k = 0; k < 4; k++) {
		assert(region_archive_recommit_record(&ra, -1, 0, &b));
		assert(ra.offsets[31] != pinned); /* cannot reuse snapshot sectors */
	}
	assert(invalidations == 4);
	assert(region_archive_destroy(&ra)); /* independent worker path lifetime */
	region_archive_test_io_hold(false);
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 2);
	assert(region_archive_map_snapshot_release(s));
	e.id = 21;
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 3);
	assert(region_archive_map_snapshot_release(s));
	assert(submit(s, NULL, path, -2, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ABSENT && e.calls == 3);
	assert(region_archive_map_snapshot_release(s));
	assert(submit(s, NULL, "missing-map-snapshot-region", 0, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ABSENT);
	assert(region_archive_map_snapshot_release(s));
	/* Ordinary terrain open/close must not wait on a cold map request. The
	 * request's source epoch is cancelled instead, before callback/cache use. */
	region_archive_test_io_hold(true);
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(region_archive_create(&ra, level, -1, 0, WORLD_DIM_OVERWORLD));
	assert(!region_archive_map_snapshot_poll(s, NULL));
	assert(region_archive_destroy(&ra));
	region_archive_test_io_hold(false);
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 3);
	assert(region_archive_map_snapshot_release(s));
	char sidecar[520]; snprintf(sidecar, sizeof(sidecar), "%s.idx", path);
	FILE* f = fopen(sidecar, "wb"); assert(f && !fclose(f));
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR);
	assert(region_archive_map_snapshot_release(s));
	/* Healthy retired sidecars are readable without replaying or deleting. */
	struct buffer journal = BUFFER_INIT;
	append(&journal, "CWIDX003", 8); u32(&journal, 7); u32(&journal, ~7u);
	append(&journal, "CWRC", 4); u32(&journal, 1); u32(&journal, 7);
	f = fopen(sidecar, "wb"); assert(f);
	assert(fwrite(journal.data, 1, journal.len, f) == journal.len && !fclose(f));
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 4);
	assert(region_archive_map_snapshot_release(s));
	journal.data[27] = 8; /* newer than published: owner recovery required */
	f = fopen(sidecar, "wb"); assert(f);
	assert(fwrite(journal.data, 1, journal.len, f) == journal.len && !fclose(f));
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 4);
	assert(region_archive_map_snapshot_release(s));
	buffer_free(&journal); assert(!remove(sidecar));
	f = fopen(path, "r+b"); assert(f);
	uint8_t conflict[] = {0, 0, (uint8_t)(pinned >> 8), (uint8_t)pinned};
	/* Match the latest live claim, not the original pinned range. */
	assert(!fseek(f, 31 * 4, SEEK_SET) && fread(conflict, 1, 4, f) == 4);
	assert(!fseek(f, 30 * 4, SEEK_SET) && fwrite(conflict, 1, 4, f) == 4
		&& !fclose(f));
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 4);
	assert(region_archive_map_snapshot_release(s));
	f = fopen(path, "r+b"); assert(f); memset(conflict, 0, sizeof(conflict));
	assert(!fseek(f, 30 * 4, SEEK_SET) && fwrite(conflict, 1, 4, f) == 4
		&& !fclose(f));

	/* Newest queued payload is copied before a later write can replace it. */
	region_archive_deferred_io_enable(true);
	assert(region_archive_create(&ra, level, -1, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra); region_archive_test_io_hold(true);
	assert(region_archive_recommit_record(&ra, -1, 0, &a));
	e.id = 11;
	assert(submit(s, &ra, NULL, -1, 0, NULL, &e));
	assert(region_archive_recommit_record(&ra, -1, 0, &b));
	assert(region_archive_batch_end(&ra));
	region_archive_test_io_hold(false);
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 5);
	assert(region_archive_map_snapshot_release(s));
	region_archive_test_publish_wait(&ra);
	/* A failed publication must not replace retained latest authority with
	 * the old durable picture. Its failure stays visible to normal barriers. */
	region_archive_batch_begin(&ra);
	assert(region_archive_recommit_record(&ra, -1, 0, &a));
	uint64_t failed_job = ra.last_join_job;
	region_archive_test_rio_fail_next(2);
	assert(region_archive_batch_end(&ra));
	region_archive_test_publish_wait(&ra);
	assert(region_archive_save_state(&ra, failed_job) == REGION_SAVE_FAILED);
	assert(submit(s, &ra, NULL, -1, 0, &a, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_OK && e.calls == 6);
	assert(region_archive_map_snapshot_release(s));
	assert(!region_archive_sync(&ra)); /* failure is never swallowed by map IO */
	assert(region_archive_destroy(&ra));
	region_archive_deferred_io_enable(false);
	/* Legacy helper rollback cannot invoke an owner-only cache callback. */
	region_archive_io_async_enable(true);
	assert(region_archive_create(&ra, level, -1, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	assert(region_archive_recommit_record(&ra, -1, 0, &a));
	uint32_t epoch = region_archive_map_snapshot_epoch();
	unsigned before_rollback = invalidations;
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_INDEX_WRITE);
	assert(region_archive_batch_end(&ra));
	region_archive_test_publish_wait(&ra);
	assert(region_archive_map_snapshot_epoch() != epoch);
	assert(invalidations == before_rollback);
	assert(!region_archive_sync(&ra));
	assert(region_archive_destroy(&ra));
	region_archive_io_async_enable(false);
	region_archive_map_snapshot_observe(NULL);
	/* Damaged disk bytes refuse without publishing a partial callback. */
	f = fopen(path, "wb"); assert(f);
	assert(fwrite("bad", 1, 3, f) == 3 && !fclose(f));
	assert(submit(s, NULL, path, -1, 0, NULL, &e));
	assert(finish(s) == REGION_ARCHIVE_READ_ERROR && e.calls == 6);
	assert(region_archive_map_snapshot_release(s));
	/* Lifecycle destroy covers pending worker ownership. */
	assert(submit(s, NULL, "unused", -1, 0, &a, &e));
	region_archive_map_snapshot_destroy(s); assert(e.calls == 7);
	s = region_archive_map_snapshot_create(); assert(s);
	region_archive_map_snapshot_destroy(s);
	buffer_free(&a); buffer_free(&b); string_clear(level);
	test_fixture_dir_cleanup(world);
	puts("PASS region_map_snapshot: pending/lifetime/height/queue/pin/cold/error");
	return 0;
}
