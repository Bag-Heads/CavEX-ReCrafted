/* SAVE-ON-CARVE-EMPTY: saving a chunk must not depend on MEM2 carve headroom.
 *
 * Real Wii r5_ab_b11_dec_fancy (dc911e8_11.25): the display-list carve ran to
 * 224 KB free with its largest hole at 21,312 B; the chunk save's 98,560 B
 * NBT pool request was refused and save_fail_n went 0->2 at stage 13
 * (RSF_COMPRESS). The PC seam CAVEWII_NBT_POOL_FAULT refuses every pool
 * request above that hole, which is exactly that carve as the save sees it.
 *
 * Covered: a NEW chunk saved under the full carve (fails RSF_COMPRESS without
 * the save reserve), its record byte-identical to a free-carve save; a long
 * mixed run (new chunks, read-back re-saves, two dimensions) with the reserve
 * fully returned after every save and every record byte-identical to the
 * free-carve world; saves serialized by one exclusive scope (a second thread
 * is refused and keeps the old path); archive close/reopen; reserve
 * release/retake; the reserve refused at open; and the measured per-save
 * peaks that size REGION_SAVE_RESERVE_BYTES.
 *
 * SAVE_RESERVE_RED_BASE builds the same scenario against the product without
 * the reserve (the RED run): only the first save is attempted. */
#include <assert.h>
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
#include "cNBT/buffer.h"
#include "cNBT/nbt.h"

/* The PC pool allocator (nbt_pool.h: _aligned_malloc / posix_memalign) is
 * link-wrapped, the seam test_nbt_save_retry already uses. Non-zero = every
 * pool request larger than this is refused, as the Wii carve refused it. */
static size_t nbt_pool_fault_refuse_above;
static unsigned nbt_pool_fault_refusals;
static bool pool_refuses(size_t n) {
	if(!nbt_pool_fault_refuse_above || n <= nbt_pool_fault_refuse_above)
		return false;
	nbt_pool_fault_refusals++;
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

#define IDS_SIZE (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
#define NIB_SIZE (IDS_SIZE / 2)
#define HM_SIZE (CHUNK_SIZE * CHUNK_SIZE)
#define WII_LARGEST_HOLE 21312u /* carve_first_fail.largest_bytes */
#define MAX_CHESTS 256

struct chunk_case {
	struct server_chunk sc;
	struct te_chest chests[MAX_CHESTS];
	struct chunk_tile_entities te;
};

static uint32_t s_rng;
static uint32_t rnd(void) {
	s_rng = s_rng * 1664525u + 1013904223u;
	return s_rng >> 8;
}

/* noisy: every byte random -- the incompressible worst case for the dump,
 * the deflate output and the exact record copy. */
static void chunk_fill(struct chunk_case* c, w_coord_t x, w_coord_t z,
	uint32_t seed, bool noisy, int n_chest) {
	memset(c, 0, sizeof *c);
	struct server_chunk* sc = &c->sc;
	sc->ids = malloc(IDS_SIZE);
	sc->metadata = malloc(NIB_SIZE);
	sc->lighting_sky = malloc(NIB_SIZE);
	sc->lighting_torch = malloc(NIB_SIZE);
	sc->heightmap = malloc(HM_SIZE);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
	s_rng = seed * 2654435761u + 7u;
	for(int i = 0; i < IDS_SIZE; i++)
		sc->ids[i] = noisy ? (uint8_t)rnd() : (uint8_t)(i / 4096 ? 1 : 7);
	for(int i = 0; i < NIB_SIZE; i++) {
		sc->metadata[i] = noisy ? (uint8_t)rnd() : 0;
		sc->lighting_sky[i] = noisy ? (uint8_t)rnd() : 0xFF;
		sc->lighting_torch[i] = noisy ? (uint8_t)rnd() : 0;
	}
	for(int i = 0; i < HM_SIZE; i++)
		sc->heightmap[i] = (uint8_t)(noisy ? rnd() : 64);
	sc->modified = true;
	sc->populated = true;
	assert(n_chest <= MAX_CHESTS);
	for(int k = 0; k < n_chest; k++) {
		/* Every slot full, random id/count/damage: a stocked storage room. */
		struct te_chest* ch = &c->chests[k];
		ch->x = x * CHUNK_SIZE + (k % 16);
		ch->y = 2 + k / 16;
		ch->z = z * CHUNK_SIZE + ((k / 16) % 16);
		for(int s = 0; s < 27; s++) /* a Beta chest TE holds 27 slots */
			ch->items[s] = (struct item_data) {
				.id = (uint16_t)(1 + rnd() % 350),
				.durability = (uint16_t)(rnd() % 1562),
				.count = (uint8_t)(1 + rnd() % 64)};
	}
	c->te = (struct chunk_tile_entities) {.chests = c->chests, .n_chest = n_chest};
}

static void chunk_free(struct chunk_case* c) {
	free(c->sc.ids);
	free(c->sc.metadata);
	free(c->sc.lighting_sky);
	free(c->sc.lighting_torch);
	free(c->sc.heightmap);
}

struct test_world {
	char dir[200];
	string_t name;
	struct region_archive ra[2]; /* [0] overworld r.0.0, [1] Nether r.0.0 */
};

static void world_open(struct test_world* w, const char* tag, bool fresh) {
	if(fresh) { /* a reopen keeps the directory (and its regions) as it is */
		test_fixture_dir(tag, w->dir, sizeof w->dir);
		MKDIR(w->dir);
		MKDIR(test_fixture_join(w->dir, "/region"));
		MKDIR(test_fixture_join(w->dir, "/DIM-1"));
		MKDIR(test_fixture_join(w->dir, "/DIM-1/region"));
	}
	string_init_set_str(w->name, w->dir);
	bool (*open)(struct region_archive*, string_t, w_coord_t, w_coord_t,
		enum world_dim) = fresh ? region_archive_create_new : region_archive_create;
	assert(open(&w->ra[0], w->name, 0, 0, WORLD_DIM_OVERWORLD));
	assert(open(&w->ra[1], w->name, 0, 0, WORLD_DIM_NETHER));
}

static void world_close(struct test_world* w) {
	assert(region_archive_destroy(&w->ra[0]));
	assert(region_archive_destroy(&w->ra[1]));
	string_clear(w->name);
}

/* The stored compressed payload of chunk (x,z) -- what Beta would read. */
static struct buffer stored(struct region_archive* ra, w_coord_t x, w_coord_t z) {
	uint32_t entry = ra->offsets[(x & 31) + (z & 31) * 32];
	uint32_t sectors = entry & 255;
	assert((entry >> 8) >= 2 && sectors);
	assert(!fseek(ra->file, (long)(entry >> 8) * REGION_SECTOR_SIZE, SEEK_SET));
	uint8_t h[5];
	assert(fread(h, 1, 5, ra->file) == 5 && h[4] == 2);
	size_t n = ((size_t)h[0] << 24) | ((size_t)h[1] << 16)
		| ((size_t)h[2] << 8) | h[3];
	assert(n > 1 && n + 4 <= sectors * REGION_SECTOR_SIZE);
	struct buffer b = {malloc(n - 1), n - 1, n - 1, 0};
	assert(b.data && fread(b.data, 1, b.len, ra->file) == b.len);
	return b;
}

static void same_record(struct region_archive* a, struct region_archive* b,
	w_coord_t x, w_coord_t z) {
	struct buffer ra = stored(a, x, z), rb = stored(b, x, z);
	assert(ra.len == rb.len && !memcmp(ra.data, rb.data, ra.len)
		   && "a reserve save must store the free-carve record byte for byte");
	buffer_free(&ra);
	buffer_free(&rb);
}

static void carve_full(bool full) {
	nbt_pool_fault_refuse_above = full ? WII_LARGEST_HOLE : 0;
}

/* One save; on failure print what the heartbeat would carry. */
static bool save(struct region_archive* ra, struct chunk_case* c, w_coord_t x,
	w_coord_t z) {
	uint32_t before = region_save_failure_count();
	bool ok = region_archive_set_chunk(ra, x, z, &c->sc, &c->te, NULL);
	if(!ok)
		printf("save (%d,%d) FAILED: save_fail_n %u -> %u, stage %u (%s), "
			   "carve refusals so far %u\n",
			   (int)x, (int)z, before, region_save_failure_count(),
			   (unsigned)region_save_failure_stage(),
			   region_save_failure_stage_name(region_save_failure_stage()),
			   nbt_pool_fault_refusals);
	return ok;
}

#ifndef SAVE_RESERVE_RED_BASE
/* The save thread's own (live) view; the published one is tested below. */
static struct nbt_save_reserve_stats stats(void) {
	struct nbt_save_reserve_stats s;
	nbt_save_reserve_stats_live(&s);
	return s;
}

static uint32_t s_expected_fallbacks;
/* After any save: nothing of it is left in the reserve. */
static void reserve_returned(void) {
	struct nbt_save_reserve_stats s = stats();
	assert(s.size == REGION_SAVE_RESERVE_BYTES);
	assert(s.used == s.fixed && "a save left bytes in the reserve");
	assert(s.leaks == 0 && s.fallbacks == s_expected_fallbacks);
}

/* THE NO-RESERVE REFERENCE: the same save through the original allocator and
 * codec path -- the reserve closed (so no scope, the shared pool slots and
 * codec slots, buffer_clone_exact), the carve free -- then the reserve
 * reopened for the next protected save. */
static bool save_plain(struct region_archive* ra, struct chunk_case* c,
	w_coord_t x, w_coord_t z) {
	carve_full(false);
	nbt_save_reserve_close();
	assert(!nbt_save_scope_begin() && "the reference must not use the reserve");
	bool ok = save(ra, c, x, z);
	assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	return ok;
}
/* The same pair for the retained (evicting, open-batch) record. */
static void retained_pair(struct test_world* a, struct test_world* b,
	struct chunk_case* c, w_coord_t x, w_coord_t z) {
	struct buffer ra = BUFFER_INIT, rb = BUFFER_INIT;
	/* Free carve: the retained copy out of the reserve is one exact carve
	 * block (the residual dependency, reported), so this pair proves bytes. */
	region_archive_batch_begin(&a->ra[0]);
	assert(region_archive_set_chunk_retain(&a->ra[0], x, z, &c->sc, &c->te,
		NULL, &ra));
	assert(region_archive_batch_end(&a->ra[0]));
	assert(region_archive_sync(&a->ra[0])); /* publish before reading */
	assert(ra.data && !nbt_save_reserve_owns(ra.data)
		   && "a retained record never stays in the reserve");
	reserve_returned();
	nbt_save_reserve_close();
	region_archive_batch_begin(&b->ra[0]);
	assert(region_archive_set_chunk_retain(&b->ra[0], x, z, &c->sc, &c->te,
		NULL, &rb));
	assert(region_archive_batch_end(&b->ra[0]));
	assert(region_archive_sync(&b->ra[0])); /* publish before reading */
	assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	assert(ra.len == rb.len && !memcmp(ra.data, rb.data, ra.len)
		   && "the retained record equals the no-reserve one");
	same_record(&a->ra[0], &b->ra[0], x, z);
	buffer_free(&ra);
	buffer_free(&rb);
}

static void* other_thread(void* arg) {
	bool* granted = arg;
	*granted = nbt_save_scope_begin();
	if(*granted) nbt_save_scope_end();
	return NULL;
}

/* The heartbeat's reader: hammers the published snapshot while saves run.
 * Every publication happens at a quiescent point (open, peak reset, the end
 * of a save), where used == fixed and the size is 0 or the reserve size, and
 * the save count only grows. A torn read mixing two publications would break
 * those relations; a consistent copy is what the reader must always get. */
static int s_reader_run; /* atomic: __atomic_load_n / __atomic_store_n */
static unsigned long s_reader_reads, s_reader_misses;
static void* published_reader(void* unused) {
	(void)unused;
	uint32_t last_scopes = 0;
	while(__atomic_load_n(&s_reader_run, __ATOMIC_ACQUIRE)) {
		struct nbt_save_reserve_stats p;
		if(!nbt_save_reserve_stats(&p)) { s_reader_misses++; continue; }
		s_reader_reads++;
		assert(p.size == 0 || p.size == REGION_SAVE_RESERVE_BYTES);
		assert(p.used == p.fixed && "a published copy is from a quiescent point");
		assert(p.size == 0 || (p.used <= p.size && p.scope_peak <= p.size));
		assert(p.scopes >= last_scopes && "a torn or stale-after-new copy");
		last_scopes = p.scopes;
		sched_yield(); /* sample, do not starve the saver */
	}
	return NULL;
}
#endif

/* The reserve refused at open, in a fresh process (no pool slot or codec
 * state retained yet, like a Wii boot): without it the old dependency is
 * back -- the product refuses the world load instead of reaching this. */
static int refusal_mode(void) {
	struct test_world a;
	world_open(&a, "test_save_carve_reserve_refusal", true);
	carve_full(true);
#ifndef SAVE_RESERVE_RED_BASE
	assert(!nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES)
		   && "a full carve must refuse the reserve at open, visibly");
	struct nbt_save_reserve_stats p;
	assert(nbt_save_reserve_stats(&p) && p.size == 0);
#endif
	struct chunk_case c;
	chunk_fill(&c, 20, 20, 77, true, 0);
	uint32_t before = region_save_failure_count();
	assert(!save(&a.ra[0], &c, 20, 20));
	assert(region_save_failure_count() == before + 1
		   && region_save_failure_stage() == RSF_COMPRESS);
	carve_full(false);
	chunk_free(&c);
	world_close(&a);
	test_fixture_dir_cleanup(a.dir);
	printf("PASS test_save_carve_reserve refusal\n");
	return 0;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0); /* evidence survives an assert */
	if(argc > 1 && !strcmp(argv[1], "refusal"))
		return refusal_mode();
	uint32_t fail0 = region_save_failure_count();
	struct test_world a, b;

	/* ---- 1. world open, then the carve fills; save a NEW chunk ---------- */
#ifndef SAVE_RESERVE_RED_BASE
	assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	struct nbt_save_reserve_stats s0 = stats();
	printf("reserve held: %zu B (resident save codec state %zu B)\n",
		   s0.size, s0.fixed);
#endif
	world_open(&a, "test_save_carve_reserve_a", true);
	struct chunk_case c;
	chunk_fill(&c, 0, 0, 1, true, 8);
	carve_full(true);
	bool ok = save(&a.ra[0], &c, 0, 0);
	assert(ok && "a chunk save failed because the carve is full");
	assert(region_save_failure_count() == fail0);
	assert(nbt_pool_fault_refusals == 0
		   && "the save asked the full carve for memory");
#ifdef SAVE_RESERVE_RED_BASE
	return 0;
#else
	reserve_returned();
	__atomic_store_n(&s_reader_run, 1, __ATOMIC_RELEASE);
	pthread_t reader;
	assert(!pthread_create(&reader, NULL, published_reader, NULL));

	/* ---- 2. the same save through the ORIGINAL path: identical record --- */
	world_open(&b, "test_save_carve_reserve_b", true);
	assert(save_plain(&b.ra[0], &c, 0, 0));
	same_record(&a.ra[0], &b.ra[0], 0, 0);
	chunk_free(&c);

	/* ---- 3. a long run: new chunks, read-back re-saves, two dimensions,
	 * every configured compression level, each record against the
	 * no-reserve path ----------------------------------------------------- */
	static const int levels[] = {6, 1, 3, 6};
	for(int round = 0; round < 48; round++) {
		int dim = round % 2;
		region_archive_save_zlib_level_configure(levels[(round / 12) % 4]);
		w_coord_t x = (w_coord_t)(round % 7), z = (w_coord_t)(round % 5);
		bool noisy = round % 3 != 2;
		chunk_fill(&c, x, z, 100u + (uint32_t)round, noisy, (round * 5) % 24);
		carve_full(true);
		assert(save(&a.ra[dim], &c, x, z));
		reserve_returned();
		assert(save_plain(&b.ra[dim], &c, x, z));
		same_record(&a.ra[dim], &b.ra[dim], x, z);
		chunk_free(&c);
	}
	region_archive_save_zlib_level_configure(6);
	assert(region_save_failure_count() == fail0);
	assert(nbt_pool_fault_refusals == 0);
	printf("48 saves under the full carve (new + read-back, overworld + Nether, "
		   "zlib levels 6/1/3/6): byte-identical to the no-reserve path, "
		   "reserve returned each time\n");

	/* ---- 3b. retained records (an evicting save inside an open batch) ---- */
	for(int k = 0; k < 4; k++) {
		chunk_fill(&c, 15, (w_coord_t)k, 300u + (uint32_t)k, k != 1, k * 6);
		retained_pair(&a, &b, &c, 15, (w_coord_t)k); /* new */
		chunk_free(&c);
		chunk_fill(&c, 15, (w_coord_t)k, 310u + (uint32_t)k, true, k * 3);
		retained_pair(&a, &b, &c, 15, (w_coord_t)k); /* read-back re-save */
		chunk_free(&c);
	}
	printf("8 retained (evicting, open-batch) records: equal to the "
		   "no-reserve path, out of the reserve\n");

	/* ---- 3c. deferred I/O (G9 R19): records the write worker queues ------ */
	world_close(&a);
	world_close(&b);
	region_archive_deferred_io_enable(true);
	region_archive_io_async_enable(true);
	world_open(&a, "test_save_carve_reserve_a", false);
	world_open(&b, "test_save_carve_reserve_b", false);
	for(int k = 0; k < 6; k++) {
		w_coord_t x = 20, z = (w_coord_t)(k % 3); /* new, then re-saves */
		chunk_fill(&c, x, z, 700u + (uint32_t)k, k % 2 == 0, k * 4);
		carve_full(true);
		assert(save(&a.ra[0], &c, x, z));
		carve_full(false);
		assert(region_archive_sync(&a.ra[0]));
		reserve_returned();
		assert(save_plain(&b.ra[0], &c, x, z));
		assert(region_archive_sync(&b.ra[0]));
		same_record(&a.ra[0], &b.ra[0], x, z);
		chunk_free(&c);
	}
	world_close(&a);
	world_close(&b);
	region_archive_deferred_io_enable(false);
	region_archive_io_async_enable(false);
	world_open(&a, "test_save_carve_reserve_a", false);
	world_open(&b, "test_save_carve_reserve_b", false);
	printf("6 deferred-I/O saves: equal to the no-reserve path\n");

	/* ---- 4. saving is serialized: one exclusive scope ------------------- */
	assert(nbt_save_scope_begin());
	bool granted = true;
	pthread_t t;
	assert(!pthread_create(&t, NULL, other_thread, &granted));
	assert(!pthread_join(t, NULL));
	assert(!granted && "a second saver must not share the reserve");
	nbt_save_scope_end();
	{
		bool after = false;
		assert(!pthread_create(&t, NULL, other_thread, &after));
		assert(!pthread_join(t, NULL));
		assert(after && "the scope is free again once the save ended");
	}
	reserve_returned();

	/* ---- 5. world close/reopen and reserve release/retake --------------- */
	world_close(&a);
	reserve_returned();
	world_open(&a, "test_save_carve_reserve_a", false);
	chunk_fill(&c, 3, 3, 900, true, 16);
	carve_full(true);
	assert(save(&a.ra[0], &c, 3, 3)); /* read-back re-save after reopen */
	reserve_returned();
	carve_full(false);
	nbt_save_reserve_close();
	assert(stats().size == 0 && stats().used == 0);
	assert(!nbt_save_scope_begin() && "no reserve, no scope");
	assert(nbt_save_reserve_open(REGION_SAVE_RESERVE_BYTES));
	assert(stats().fixed == s0.fixed);
	carve_full(true);
	assert(save(&a.ra[0], &c, 3, 3));
	reserve_returned();
	assert(save_plain(&b.ra[0], &c, 3, 3));
	same_record(&a.ra[0], &b.ra[0], 3, 3);
	chunk_free(&c);

	/* ---- 6. measured per-save peaks (the reserve's sizing evidence) ----- */
	static const struct {
		const char* what;
		bool noisy;
		int chests;
	} peaks[] = {
		{"plain terrain, no tile entities", false, 0},
		{"incompressible blocks/light, no tile entities", true, 0},
		{"incompressible + 32 full chests", true, 32},
		{"incompressible + 64 full chests", true, 64},
		{"incompressible + 128 full chests (3,456 stacks)", true, 128},
	};
	size_t worst = 0;
	for(unsigned k = 0; k < sizeof peaks / sizeof *peaks; k++) {
		for(int pass = 0; pass < 2; pass++) { /* new, then read-back re-save */
			nbt_save_reserve_stats_reset_peak();
			chunk_fill(&c, 9, 9 + (w_coord_t)k, 500u + k + (uint32_t)pass,
				peaks[k].noisy, peaks[k].chests);
			carve_full(true);
			assert(save(&a.ra[0], &c, 9, 9 + (w_coord_t)k));
			carve_full(false);
			struct nbt_save_reserve_stats s = stats();
			printf("per-save peak above codec state: %7zu B  (%s, %s)\n",
				   s.scope_peak, peaks[k].what,
				   pass ? "re-save with read-back" : "new chunk");
			if(s.scope_peak > worst) worst = s.scope_peak;
			reserve_returned();
			chunk_free(&c);
		}
	}
	printf("worst measured per-save peak %zu B + resident codec %zu B = %zu B "
		   "of the %u B reserve\n", worst, s0.fixed, worst + s0.fixed,
		   (unsigned)REGION_SAVE_RESERVE_BYTES);
	assert(worst + s0.fixed <= REGION_SAVE_RESERVE_BYTES);

	/* ---- 6b. a chunk beyond the reserve's sizing ------------------------
	 * 256 full chests: the reserve cannot hold it, so the save takes the
	 * carve for the overflow (counted) -- the pre-reserve behaviour, never a
	 * worse one -- and still returns the reserve whole. */
	chunk_fill(&c, 12, 12, 4242, true, 256);
	struct nbt_save_reserve_stats before6 = stats();
	assert(save(&a.ra[0], &c, 12, 12));
	assert(stats().fallbacks > before6.fallbacks);
	s_expected_fallbacks = stats().fallbacks;
	reserve_returned();
	printf("256-chest chunk (beyond the sizing): saved, %u request(s) went to "
		   "the carve, reserve returned\n",
		   (unsigned)(s_expected_fallbacks - before6.fallbacks));
	chunk_free(&c);

	/* ---- 7. the published snapshot the heartbeat reads ------------------ */
	__atomic_store_n(&s_reader_run, 0, __ATOMIC_RELEASE);
	assert(!pthread_join(reader, NULL));
	{
		struct nbt_save_reserve_stats p, l = stats();
		assert(nbt_save_reserve_stats(&p));
		assert(p.size == l.size && p.used == l.used && p.fixed == l.fixed
			   && p.scope_peak == l.scope_peak && p.scopes == l.scopes
			   && p.fallbacks == l.fallbacks && p.leaks == l.leaks
			   && "after the last save the published copy equals the live one");
	}
	printf("published stats: %lu consistent reads during the saves (%lu "
		   "retry-bound misses), equal to the live values at rest\n",
		   s_reader_reads, s_reader_misses);
	assert(s_reader_reads > 0);


	world_close(&a);
	world_close(&b);
	test_fixture_dir_cleanup(a.dir);
	test_fixture_dir_cleanup(b.dir);
	printf("PASS test_save_carve_reserve\n");
	return 0;
#endif
}
