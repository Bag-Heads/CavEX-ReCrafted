/*
	C27 FILEBUF: region-file stdio buffers come from a fixed pool of
	process-lifetime, 64-byte-aligned 32 KiB slots (region_archive.c,
	region_churn_fopen/region_churn_fclose + the exclusive-create fdopen path)
	instead of newlib's per-FILE _memalign_r(64, 32768) (D9 MEM1 cause 1).

	Proves:
	  (a) buffers come from the pool, and the FILE really writes through it;
	  (b) an exhausted pool never fails an open: the stream keeps stdio's own
	      buffer and the miss is counted as fallback;
	  (c) a slot is never handed to a second stream while its FILE is open
	      (fixed checks + a seeded open/close churn), and is reusable only
	      after fclose, which still flushes through it; r2 (R22): a FILE*
	      recycled by libc inside the close window cannot release another
	      stream's slot (deterministic hook), and two threads churning
	      write/read cycles never share a slot;
	  (d) region files written through the real region_archive API (create_new
	      via the exclusive fdopen path, journaled batches, reopen, rewrite)
	      are byte-identical with the pool on and off, and read back equal.
*/

#include <assert.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "network/region_archive.h"
#include "network/server_world.h"
#include "network/tile_entities_nbt.h"
#include "platform/mem2.h"

#define IDS_SIZE (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
#define NIB_SIZE (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2)
#define HM_SIZE (CHUNK_SIZE * CHUNK_SIZE)
#define SLOTS ((int)REGION_FILEBUF_SLOTS)
#define EXTRA 3
#define N_CHUNKS 6

static char s_root[160];

static void counters(uint32_t out[REGION_FILEBUF_COUNTERS]) {
	region_archive_filebuf_counters(out);
	assert(out[4] == REGION_FILEBUF_SLOTS);
}

static const char* raw_path(int k) {
	static char p[4][256];
	static int r;
	r = (r + 1) & 3;
	snprintf(p[r], sizeof p[r], "%s/raw_%02d.bin", s_root, k);
	return p[r];
}

static bool in_pool_slot(const void* b) {
	return b && ((uintptr_t)b & 63u) == 0;
}

/* --- (a) (b) (c): the pool itself ------------------------------------- */
static void test_pool_claims(void) {
	FILE* f[SLOTS + EXTRA];
	const void* buf[SLOTS + EXTRA];
	uint32_t c[REGION_FILEBUF_COUNTERS];
	region_archive_test_filebuf_reset_stats();
	counters(c);
	assert(c[0] == 0 && c[1] == 0 && c[2] == 0);

	for(int k = 0; k < SLOTS; k++) {
		f[k] = region_archive_test_filebuf_fopen(raw_path(k), "wb");
		assert(f[k]);
		buf[k] = region_archive_test_filebuf_of(f[k]);
		assert(in_pool_slot(buf[k]) && "(a) every open within capacity is pooled");
		for(int j = 0; j < k; j++)
			assert(buf[j] != buf[k] && "(c) one slot per open stream");
	}
	counters(c);
	assert(c[0] == (uint32_t)SLOTS && c[1] == 0 && c[2] == (uint32_t)SLOTS
		   && c[3] == (uint32_t)SLOTS);

	/* (a) the stream really buffers in the pool slot: unflushed bytes sit
	 * there, then fclose flushes them to disk through the same slot. */
	char pattern[100];
	for(int i = 0; i < (int)sizeof pattern; i++)
		pattern[i] = (char)('A' + i % 26);
	assert(fwrite(pattern, 1, sizeof pattern, f[0]) == sizeof pattern);
	assert(memcmp(buf[0], pattern, sizeof pattern) == 0
		   && "(a) FILE writes go through the attached pool buffer");

	/* (b) exhausted: the open still succeeds, on stdio's default buffer. */
	for(int k = SLOTS; k < SLOTS + EXTRA; k++) {
		f[k] = region_archive_test_filebuf_fopen(raw_path(k), "wb");
		assert(f[k] && "(b) an empty pool never fails an open");
		assert(!region_archive_test_filebuf_of(f[k]));
		assert(fwrite(pattern, 1, sizeof pattern, f[k]) == sizeof pattern);
	}
	counters(c);
	assert(c[0] == (uint32_t)SLOTS && c[1] == (uint32_t)EXTRA
		   && c[2] == (uint32_t)SLOTS && c[3] == (uint32_t)SLOTS);
	for(int k = SLOTS; k < SLOTS + EXTRA; k++)
		assert(region_archive_test_filebuf_fclose(f[k]) == 0);
	counters(c);
	assert(c[2] == (uint32_t)SLOTS && "(b) closing a fallback frees no slot");

	/* (c) a freed slot returns only after fclose, and is the one reused. */
	assert(region_archive_test_filebuf_fclose(f[7]) == 0);
	counters(c);
	assert(c[2] == (uint32_t)SLOTS - 1);
	FILE* again = region_archive_test_filebuf_fopen(raw_path(99), "wb");
	assert(again && region_archive_test_filebuf_of(again) == buf[7]);
	for(int k = 0; k < SLOTS; k++)
		if(k != 7)
			assert(region_archive_test_filebuf_of(f[k]) == buf[k]);
	assert(region_archive_test_filebuf_fclose(again) == 0);

	for(int k = 0; k < SLOTS; k++)
		if(k != 7)
			assert(region_archive_test_filebuf_fclose(f[k]) == 0);
	counters(c);
	assert(c[2] == 0 && c[3] == (uint32_t)SLOTS);

	/* fclose flushed the pooled bytes before the slot was released. */
	FILE* r = fopen(raw_path(0), "rb");
	char back[sizeof pattern + 1];
	assert(r && fread(back, 1, sizeof back, r) == sizeof pattern);
	assert(memcmp(back, pattern, sizeof pattern) == 0);
	fclose(r);
	printf("ok   (a)(b) %d pooled opens, %d counted fallbacks, slot reuse only "
		   "after fclose\n", SLOTS, EXTRA);
}

/* (c) seeded churn: at every open, the new stream's slot is owned by no other
 * open stream, and a fallback happens exactly when every slot is taken. */
static void test_pool_churn(void) {
	enum { HANDLES = SLOTS + 6, STEPS = 4000 };
	FILE* f[HANDLES] = {0};
	const void* b[HANDLES] = {0};
	uint32_t seed = 0xC27u, c[REGION_FILEBUF_COUNTERS];
	int pooled = 0, opens = 0, fallbacks = 0;
	region_archive_test_filebuf_reset_stats();
	for(int s = 0; s < STEPS; s++) {
		seed = seed * 1664525u + 1013904223u;
		int k = (int)((seed >> 8) % HANDLES);
		/* Alternate 500-step phases that mostly open, then mostly close, so
		 * the pool is driven through exhaustion and back to empty. */
		bool filling = (s / 500) % 2 == 0;
		bool keep = ((seed >> 24) & 3u) != 0; /* 3 in 4 */
		if(f[k] && filling && keep)
			continue;
		if(!f[k] && !filling && keep)
			continue;
		if(f[k]) {
			assert(region_archive_test_filebuf_of(f[k]) == b[k]);
			assert(fputc('x', f[k]) == 'x');
			assert(region_archive_test_filebuf_fclose(f[k]) == 0);
			if(b[k])
				pooled--;
			f[k] = NULL;
			b[k] = NULL;
		} else {
			bool full = pooled == SLOTS;
			f[k] = region_archive_test_filebuf_fopen(raw_path(k), "ab");
			assert(f[k]);
			opens++;
			b[k] = region_archive_test_filebuf_of(f[k]);
			assert(full == (b[k] == NULL));
			if(b[k]) {
				pooled++;
				for(int j = 0; j < HANDLES; j++)
					assert(j == k || !f[j] || b[j] != b[k]);
			} else {
				fallbacks++;
			}
		}
		counters(c);
		assert(c[2] == (uint32_t)pooled);
	}
	for(int k = 0; k < HANDLES; k++)
		if(f[k])
			assert(region_archive_test_filebuf_fclose(f[k]) == 0);
	counters(c);
	assert(c[0] == (uint32_t)(opens - fallbacks) && c[1] == (uint32_t)fallbacks);
	assert(c[2] == 0 && c[3] <= (uint32_t)SLOTS);
	assert(fallbacks > 0 && "the churn must reach exhaustion");
	printf("ok   (c) churn: %d opens, %d fallbacks, peak %u, no slot shared\n",
		   opens, fallbacks, c[3]);
}

/* --- (d) byte identity through the real region_archive API ------------- */
static void fill_chunk(struct server_chunk* sc, uint32_t seed) {
	sc->ids = malloc(IDS_SIZE);
	sc->metadata = malloc(NIB_SIZE);
	sc->lighting_sky = malloc(NIB_SIZE);
	sc->lighting_torch = malloc(NIB_SIZE);
	sc->heightmap = malloc(HM_SIZE);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
	for(int i = 0; i < IDS_SIZE; i++)
		sc->ids[i] = (uint8_t)((i * 7 + 3 + seed * 17) % 50);
	for(int i = 0; i < NIB_SIZE; i++) {
		sc->metadata[i] = (uint8_t)(i * 5 + 1 + seed * 11);
		sc->lighting_sky[i] = (uint8_t)(i * 11 + 2 + seed * 13);
		sc->lighting_torch[i] = (uint8_t)(i * 13 + 4 + seed * 19);
	}
	for(int i = 0; i < HM_SIZE; i++)
		sc->heightmap[i] = (uint8_t)(i + 64 + seed);
	sc->modified = true;
	sc->populated = true;
}
static void free_chunk(struct server_chunk* sc, bool mem2) {
	void (*rel)(void*) = mem2 ? mem2_free : free;
	rel(sc->ids);
	rel(sc->metadata);
	rel(sc->lighting_sky);
	rel(sc->lighting_torch);
	rel(sc->heightmap);
}

static void write_world(const char* world, struct server_chunk* chunks) {
	char p[256];
	MKDIR(world);
	snprintf(p, sizeof p, "%s/region", world);
	MKDIR(p);
	string_t level;
	string_init_set_str(level, world);
	struct region_archive ra;
	const struct chunk_tile_entities no_te = {0};
	/* create_new: the O_EXCL + fdopen stream. */
	assert(region_archive_create_new(&ra, level, 0, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	for(int k = 0; k < N_CHUNKS / 2; k++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)(k * 5),
			(w_coord_t)(k * 3), &chunks[k], &no_te));
	assert(region_archive_batch_end(&ra));
	region_archive_test_publish_wait(&ra);
	assert(region_archive_destroy(&ra));
	/* Reopen (region + journal streams), add and rewrite records. */
	assert(region_archive_create(&ra, level, 0, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	for(int k = N_CHUNKS / 2; k < N_CHUNKS; k++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)(k * 5),
			(w_coord_t)(31 - k), &chunks[k], &no_te));
	assert(region_archive_set_blocks(&ra, 0, 0, &chunks[N_CHUNKS - 1], &no_te));
	assert(region_archive_batch_end(&ra));
	region_archive_test_publish_wait(&ra);
	assert(region_archive_destroy(&ra));
	string_clear(level);
}

static unsigned char* slurp(const char* path, size_t* len) {
	FILE* f = fopen(path, "rb");
	assert(f);
	assert(fseek(f, 0, SEEK_END) == 0);
	long n = ftell(f);
	assert(n >= 0 && fseek(f, 0, SEEK_SET) == 0);
	unsigned char* d = malloc((size_t)n + 1);
	assert(d && fread(d, 1, (size_t)n, f) == (size_t)n);
	fclose(f);
	*len = (size_t)n;
	return d;
}

/* Every file in a/region must exist in b/region with identical bytes. */
static int compare_region_dirs(const char* a, const char* b) {
	char da[256], pa[512], pb[512];
	snprintf(da, sizeof da, "%s/region", a);
	DIR* d = opendir(da);
	assert(d);
	int files = 0;
	struct dirent* e;
	while((e = readdir(d))) {
		if(e->d_name[0] == '.')
			continue;
		snprintf(pa, sizeof pa, "%s/region/%s", a, e->d_name);
		snprintf(pb, sizeof pb, "%s/region/%s", b, e->d_name);
		size_t la, lb;
		unsigned char* xa = slurp(pa, &la);
		unsigned char* xb = slurp(pb, &lb);
		assert(la == lb && memcmp(xa, xb, la) == 0
			   && "(d) region bytes must not depend on the buffer pool");
		free(xa);
		free(xb);
		files++;
	}
	closedir(d);
	return files;
}

static void test_region_bytes_identical(void) {
	struct server_chunk chunks[N_CHUNKS];
	for(int k = 0; k < N_CHUNKS; k++) {
		memset(&chunks[k], 0, sizeof chunks[k]);
		fill_chunk(&chunks[k], 0x51u + (uint32_t)k);
	}
	region_archive_test_clock(0x5F000000u);
	char on[256], off[256];
	snprintf(on, sizeof on, "%s/world_pool", s_root);
	snprintf(off, sizeof off, "%s/world_plain", s_root);

	uint32_t c0[REGION_FILEBUF_COUNTERS], c1[REGION_FILEBUF_COUNTERS];
	region_archive_test_filebuf_reset_stats();
	region_archive_test_filebuf_enable(false);
	write_world(off, chunks);
	counters(c0);
	assert(c0[0] == 0 && c0[1] == 0 && "pool off = the pre-C27 path");
	region_archive_test_filebuf_enable(true);
	write_world(on, chunks);
	counters(c1);
	assert(c1[0] >= 4 && c1[1] == 0 && c1[2] == 0
		   && "region/journal/temp streams pooled, all returned");

	int files_on = compare_region_dirs(on, off);
	int files_off = compare_region_dirs(off, on);
	assert(files_on == files_off && files_on >= 1);

	/* Read back through pooled streams: same chunks. */
	string_t level;
	string_init_set_str(level, on);
	struct region_archive ra;
	assert(region_archive_create(&ra, level, 0, 0, WORLD_DIM_OVERWORLD));
	for(int k = 0; k < N_CHUNKS; k++) {
		w_coord_t x = (w_coord_t)(k * 5);
		w_coord_t z = (w_coord_t)(k < N_CHUNKS / 2 ? k * 3 : 31 - k);
		const struct server_chunk* want = (x == 0 && z == 0)
			? &chunks[N_CHUNKS - 1] : &chunks[k];
		struct server_chunk got = {0};
		struct chunk_tile_entities te = {0};
		assert(region_archive_get_chunk(&ra, x, z, &got, &te, NULL));
		assert(memcmp(got.ids, want->ids, IDS_SIZE) == 0);
		assert(memcmp(got.metadata, want->metadata, NIB_SIZE) == 0);
		assert(memcmp(got.lighting_sky, want->lighting_sky, NIB_SIZE) == 0);
		assert(memcmp(got.lighting_torch, want->lighting_torch, NIB_SIZE) == 0);
		free_chunk(&got, true);
		tile_entities_parse_free(&te);
	}
	assert(region_archive_destroy(&ra));
	string_clear(level);
	counters(c1);
	assert(c1[1] == 0 && c1[2] == 0);
	region_archive_test_clock(0);
	for(int k = 0; k < N_CHUNKS; k++)
		free_chunk(&chunks[k], false);
	printf("ok   (d) %d region-dir files byte-identical pool on/off; %u pooled "
		   "opens, 0 fallback\n", files_on, c1[0]);
}

/* --- (c) r2, R22: a FILE* recycled inside the close window ------------- *
 * libc may hand the closing stream's FILE* address to a new open after fclose
 * and before the pool releases the old slot (the I/O helper and the server
 * thread race exactly there). The hook opens, writes and closes a second
 * stream in that window. A pool that still maps the old slot to that address
 * lets the second close find and release the OLD slot: the second stream's
 * slot then leaks claimed, the old slot is released twice, and a later open
 * can share a live stream's buffer. RED on e9fadfcfa (+hook). */
static FILE* s_win_closed;
static const void* s_win_closed_buf;
static FILE* s_win_reopened;
static char s_win_path[256];
static void reopen_in_close_window(void) {
	region_archive_test_filebuf_after_fclose(NULL); /* one shot */
	FILE* y = region_archive_test_filebuf_fopen(s_win_path, "wb");
	assert(y);
	s_win_reopened = y;
	const void* yb = region_archive_test_filebuf_of(y);
	assert(yb && yb != s_win_closed_buf
		   && "the closing stream's slot stays leased through its fclose");
	assert(fputs("second", y) >= 0);
	assert(region_archive_test_filebuf_fclose(y) == 0);
}

static void expect_file(const char* path, const char* want) {
	char got[64] = {0};
	FILE* r = fopen(path, "rb");
	assert(r);
	size_t n = fread(got, 1, sizeof got - 1, r);
	fclose(r);
	assert(n == strlen(want) && memcmp(got, want, n) == 0);
}

static void test_recycled_file_close(void) {
	uint32_t c[REGION_FILEBUF_COUNTERS];
	region_archive_test_filebuf_reset_stats();
	assert(region_archive_test_filebuf_claimed() == 0);
	FILE* x = region_archive_test_filebuf_fopen(raw_path(40), "wb");
	assert(x);
	s_win_closed = x;
	s_win_closed_buf = region_archive_test_filebuf_of(x);
	assert(s_win_closed_buf);
	assert(fputs("first", x) >= 0);
	snprintf(s_win_path, sizeof s_win_path, "%s", raw_path(41));
	region_archive_test_filebuf_after_fclose(reopen_in_close_window);
	assert(region_archive_test_filebuf_fclose(x) == 0);
	assert(s_win_reopened == s_win_closed
		   && "precondition: libc recycled the FILE* inside the close window");
	counters(c);
	assert(c[2] == 0 && region_archive_test_filebuf_claimed() == 0
		   && "every slot back exactly once, none leaked");
	assert(c[0] == 2 && c[1] == 0);

	/* The whole pool is usable again, one distinct slot per stream. */
	FILE* f[SLOTS];
	const void* b[SLOTS];
	for(int k = 0; k < SLOTS; k++) {
		f[k] = region_archive_test_filebuf_fopen(raw_path(k), "wb");
		b[k] = region_archive_test_filebuf_of(f[k]);
		assert(f[k] && b[k]);
		for(int j = 0; j < k; j++)
			assert(b[j] != b[k]);
	}
	for(int k = 0; k < SLOTS; k++)
		assert(region_archive_test_filebuf_fclose(f[k]) == 0);
	counters(c);
	assert(c[1] == 0 && c[2] == 0 && region_archive_test_filebuf_claimed() == 0);
	expect_file(raw_path(40), "first");
	expect_file(raw_path(41), "second");
	printf("ok   (c) FILE* recycled inside the close window: no stale release, "
		   "pool whole\n");
}

/* --- (c) r2: two threads churning opens/closes ------------------------- *
 * Each thread writes a thread/iteration pattern (smaller than the buffer, so
 * it sits in the pool slot until fclose), closes, and reads the file back. A
 * slot shared by two live streams mixes the patterns. */
#define CHURN_THREADS 2
#define CHURN_ITERS 400
#define CHURN_BYTES 3000
static void* churn_thread(void* arg) {
	int t = (int)(intptr_t)arg;
	unsigned char want[CHURN_BYTES], got[CHURN_BYTES + 1];
	char path[256];
	for(int i = 0; i < CHURN_ITERS; i++) {
		snprintf(path, sizeof path, "%s/thr_%d_%d.bin", s_root, t, i & 3);
		for(int k = 0; k < CHURN_BYTES; k++)
			want[k] = (unsigned char)(t * 101 + i * 7 + k);
		FILE* f = region_archive_test_filebuf_fopen(path, "wb");
		assert(f);
		assert(fwrite(want, 1, CHURN_BYTES / 2, f) == CHURN_BYTES / 2);
		sched_yield();
		assert(fwrite(want + CHURN_BYTES / 2, 1, CHURN_BYTES - CHURN_BYTES / 2, f)
			   == CHURN_BYTES - CHURN_BYTES / 2);
		assert(region_archive_test_filebuf_fclose(f) == 0);
		FILE* r = region_archive_test_filebuf_fopen(path, "rb");
		assert(r);
		assert(fread(got, 1, sizeof got, r) == CHURN_BYTES);
		assert(region_archive_test_filebuf_fclose(r) == 0);
		assert(memcmp(got, want, CHURN_BYTES) == 0
			   && "a pool slot was shared by two live streams");
	}
	return NULL;
}

static void test_two_thread_churn(void) {
	uint32_t c[REGION_FILEBUF_COUNTERS];
	region_archive_test_filebuf_reset_stats();
	pthread_t th[CHURN_THREADS];
	for(int t = 0; t < CHURN_THREADS; t++)
		assert(pthread_create(&th[t], NULL, churn_thread, (void*)(intptr_t)t) == 0);
	for(int t = 0; t < CHURN_THREADS; t++)
		assert(pthread_join(th[t], NULL) == 0);
	counters(c);
	assert(c[0] == CHURN_THREADS * CHURN_ITERS * 2 && c[1] == 0 && c[2] == 0);
	assert(region_archive_test_filebuf_claimed() == 0);
	printf("ok   (c) %d threads x %d write/read cycles, patterns intact, "
		   "peak %u\n", CHURN_THREADS, CHURN_ITERS, c[3]);
}

/* --- (e) F2b (merge/SPLIT-MEMORY-REPORT-1202.md rank 2) ----------------- *
 * The 20 x 32 KiB slots are ONE block from the MEM2 allocator (mem2_alloc;
 * PC: the ordinary heap), not a static array of the image: every pooled
 * buffer lies inside that block, 64-byte aligned, one 32 KiB stride apart.
 * The allocator is asked exactly once, for 655,360 + 64 B (round-up slack for any 16-, 32- or 64-aligned allocator). Region files
 * written through it are byte-identical to the pre-C27 path and read back
 * equal (streaming: create_new, journaled batches, reopen, rewrite).
 * Memory pressure: when the block cannot be had at all the pool is empty --
 * every open still succeeds on stdio's own buffer, counted as a fallback,
 * and save + reload is byte-identical. RED (static MEM1 array, today):
 * the allocator is never asked and where is not heap/mem2. */
static unsigned s_f2b_calls;
static size_t s_f2b_last;
static void* s_f2b_block;
static void* f2b_counting_alloc(size_t n) {
	s_f2b_calls++;
	s_f2b_last = n;
	s_f2b_block = malloc(n);
	return s_f2b_block;
}
static void* f2b_refusing_alloc(size_t n) {
	s_f2b_calls++;
	s_f2b_last = n;
	return NULL; /* MEM2 carve AND the heap fallback both short */
}

static void f2b_read_back(const char* world, const struct server_chunk* chunks) {
	string_t level;
	string_init_set_str(level, world);
	struct region_archive ra;
	assert(region_archive_create(&ra, level, 0, 0, WORLD_DIM_OVERWORLD));
	for(int k = 0; k < N_CHUNKS; k++) {
		w_coord_t x = (w_coord_t)(k * 5);
		w_coord_t z = (w_coord_t)(k < N_CHUNKS / 2 ? k * 3 : 31 - k);
		const struct server_chunk* want = (x == 0 && z == 0)
			? &chunks[N_CHUNKS - 1] : &chunks[k];
		struct server_chunk got = {0};
		struct chunk_tile_entities te = {0};
		assert(region_archive_get_chunk(&ra, x, z, &got, &te, NULL));
		assert(memcmp(got.ids, want->ids, IDS_SIZE) == 0);
		assert(memcmp(got.metadata, want->metadata, NIB_SIZE) == 0);
		assert(memcmp(got.lighting_sky, want->lighting_sky, NIB_SIZE) == 0);
		assert(memcmp(got.lighting_torch, want->lighting_torch, NIB_SIZE) == 0);
		free_chunk(&got, true);
		tile_entities_parse_free(&te);
	}
	assert(region_archive_destroy(&ra));
	string_clear(level);
}

static void test_f2b_storage(void) {
	struct region_filebuf_boot b;
	uint32_t c[REGION_FILEBUF_COUNTERS];
	const size_t total = (size_t)REGION_FILEBUF_SLOTS * REGION_FILEBUF_BYTES;
	assert(total == 655360u);

	/* (e1) the block comes from the allocator, once, 655,360 + 64 B */
	s_f2b_calls = 0;
	region_archive_test_filebuf_storage_reset(f2b_counting_alloc, free);
	bool have = region_archive_filebuf_boot_info(&b);
	printf("F2b storage: where %u lazy %d base %p align4k %u bytes %zu calls %u "
		   "request %zu\n", b.where, (int)b.lazy, b.base, (unsigned)b.align,
		b.bytes, s_f2b_calls, s_f2b_last);
	if(!(have && b.where == REGION_FILEBUF_WHERE_HEAP && s_f2b_calls == 1
		 && s_f2b_last == total + 64u && b.bytes == total && b.base
		 && ((uintptr_t)b.base & 63u) == 0 && b.align % 64u == 0
		 && (const unsigned char*)b.base >= (const unsigned char*)s_f2b_block
		 && (const unsigned char*)b.base + total
			<= (const unsigned char*)s_f2b_block + total + 64u)) {
		printf("FAIL (e1) F2b: the slots are not one allocator block "
			   "(RED: static MEM1 array)\n");
		exit(1);
	}
	/* every pooled stream's buffer lies in that block, on a slot boundary */
	region_archive_test_filebuf_reset_stats();
	FILE* f[SLOTS];
	for(int k = 0; k < SLOTS; k++) {
		f[k] = region_archive_test_filebuf_fopen(raw_path(k), "wb");
		const unsigned char* p = region_archive_test_filebuf_of(f[k]);
		assert(f[k] && p && in_pool_slot(p));
		assert(p >= (const unsigned char*)b.base
			   && p < (const unsigned char*)b.base + total
			   && (size_t)(p - (const unsigned char*)b.base) % REGION_FILEBUF_BYTES == 0);
	}
	for(int k = 0; k < SLOTS; k++)
		assert(region_archive_test_filebuf_fclose(f[k]) == 0);
	counters(c);
	assert(c[0] == (uint32_t)SLOTS && c[1] == 0 && c[2] == 0);
	printf("ok   (e1) F2b slots = one allocator block of 655,360 B (+64 for "
		   "64-byte alignment), asked once, %d slots inside it\n", SLOTS);

	/* (e2) streaming save + reload through the allocated slots: identical
	 * bytes to the pre-C27 path, equal read-back */
	struct server_chunk chunks[N_CHUNKS];
	for(int k = 0; k < N_CHUNKS; k++) {
		memset(&chunks[k], 0, sizeof chunks[k]);
		fill_chunk(&chunks[k], 0x7Au + (uint32_t)k);
	}
	region_archive_test_clock(0x5F000100u);
	char plain[256], pooled[256], pressed[256];
	snprintf(plain, sizeof plain, "%s/f2b_plain", s_root);
	snprintf(pooled, sizeof pooled, "%s/f2b_pooled", s_root);
	snprintf(pressed, sizeof pressed, "%s/f2b_pressure", s_root);
	region_archive_test_filebuf_enable(false);
	write_world(plain, chunks);
	region_archive_test_filebuf_enable(true);
	region_archive_test_filebuf_reset_stats();
	write_world(pooled, chunks);
	counters(c);
	assert(c[0] >= 4 && c[1] == 0 && c[2] == 0);
	int n1 = compare_region_dirs(pooled, plain);
	assert(n1 == compare_region_dirs(plain, pooled) && n1 >= 1);
	f2b_read_back(pooled, chunks);
	printf("ok   (e2) F2b save through the allocated slots: %d region-dir files "
		   "byte-identical, read back equal, %u pooled opens\n", n1, c[0]);

	/* (e3) memory pressure: no block at all -> UNAVAILABLE; every open still
	 * succeeds (stdio's own buffer), counted; bytes identical; reload equal */
	s_f2b_calls = 0;
	region_archive_test_filebuf_storage_reset(f2b_refusing_alloc, NULL);
	assert(region_archive_filebuf_boot_info(&b));
	assert(b.where == REGION_FILEBUF_WHERE_UNAVAILABLE && !b.base
		   && s_f2b_calls == 1);
	region_archive_test_filebuf_reset_stats();
	FILE* g = region_archive_test_filebuf_fopen(raw_path(0), "wb");
	assert(g && !region_archive_test_filebuf_of(g));
	assert(fwrite("F2b", 1, 3, g) == 3);
	assert(region_archive_test_filebuf_fclose(g) == 0);
	write_world(pressed, chunks);
	counters(c);
	assert(c[0] == 0 && c[1] >= 5 && c[2] == 0);
	int n2 = compare_region_dirs(pressed, plain);
	assert(n2 == n1 && compare_region_dirs(plain, pressed) == n1);
	f2b_read_back(pressed, chunks);
	printf("ok   (e3) F2b no block (memory pressure): opens never fail, %u counted "
		   "fallbacks, %d files byte-identical, reload equal\n", c[1], n2);

	/* back to production storage for the rest of the run */
	region_archive_test_filebuf_storage_reset(NULL, NULL);
	assert(region_archive_filebuf_boot_info(&b)
		   && b.where == REGION_FILEBUF_WHERE_HEAP && b.base);
	region_archive_test_clock(0);
	for(int k = 0; k < N_CHUNKS; k++)
		free_chunk(&chunks[k], false);
}

int main(void) {
	test_fixture_dir("test_region_filebuf_pool_tmp", s_root, sizeof s_root);
	MKDIR(s_root);
	test_pool_claims();
	test_pool_churn();
	test_recycled_file_close();
	test_two_thread_churn();
	test_region_bytes_identical();
	test_f2b_storage();
	test_fixture_dir_cleanup(s_root);
	puts("PASS test_region_filebuf_pool");
	return 0;
}
