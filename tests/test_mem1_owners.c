/* GPL-3.0-or-later. Actual allocation owners must return to their entry
 * census on success, failed archive open, and complete release. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "block/blocks.h"
#include "chunk.h"
#include "column_view.h"
#include "network/region_archive.h"
#include "platform/mem2.h"
#include "world.h"
#include "network/region_pool.h"
#include "support/test_fixture_dir.h"
#ifdef _WIN32
#include <direct.h>
#define FRAG_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define FRAG_MKDIR(p) mkdir(p, 0777)
#endif

static bool churn_io_call(void* ctx) {
	(*(unsigned*)ctx)++;
	return true;
}

int main(void) {
	mem1_churn_diag_enable(true);
	uint32_t before[MEM1_OWNERS], live[MEM1_OWNERS];
	mem1_owner_snapshot(before);
	struct mem1_churn start[MEM1_CHURN_SITES], end[MEM1_CHURN_SITES];
	mem1_churn_snapshot(start);
	mem1_churn_acquire(MEM1_CHURN_MESH, NULL, 42);
	mem1_churn_release(MEM1_CHURN_MESH, NULL);
	mem1_churn_snapshot(end);
	assert(!memcmp(start, end, sizeof start));
	static struct world world;
	uint8_t heightmap[256] = {0}, top_id[256] = {0};
	for(unsigned i = 0; i < 512; i++) {
		struct chunk* c = i & 1 ? chunk_alloc() : chunk_alloc_far_skin();
		assert(c);
		if(i & 1) chunk_init(c, &world, i * 16, 0, 0);
		else chunk_init_far_skin(c, &world, i * 16, 0, 0, heightmap, top_id, 0);
		chunk_ref(c);
		mem1_owner_snapshot(live);
		assert(live[MEM1_CHUNK] > before[MEM1_CHUNK]);
		chunk_unref(c);
		struct column_light_publication* p = column_light_publication_alloc();
		assert(p);
		mem1_owner_snapshot(live);
		assert(live[MEM1_PUBLICATION] == before[MEM1_PUBLICATION] + sizeof *p);
		column_light_publication_release(p);
		/* Failure occurs after both general-heap index arrays were acquired. */
		string_t missing;
		string_init_set_str(missing, "MEMLEAK-NONEXISTENT-PARENT/no-world");
		struct region_archive ra = {0};
		assert(!region_archive_create(&ra, missing, i, 0, WORLD_DIM_OVERWORLD));
		string_clear(missing);
		mem1_owner_snapshot(live);
		/* MEM1FIX: shells come from slabs that are kept for reuse; their bytes are the only
		 * chunk-owner bytes allowed to remain after a complete release. */
		struct chunk_shell_pool_stats pool;
		chunk_shell_pool_stats(&pool);
		assert(pool.live == 0 && pool.fallback_live == 0);
		live[MEM1_CHUNK] -= pool.slab_bytes;
		assert(!memcmp(before, live, sizeof live));
	}
	mem1_churn_snapshot(end);
	assert(end[MEM1_CHUNK].allocs - start[MEM1_CHUNK].allocs == 768);
	assert(end[MEM1_REGION].allocs - start[MEM1_REGION].allocs == 1024);
	assert(end[MEM1_PUBLICATION].allocs - start[MEM1_PUBLICATION].allocs == 512);
	for(unsigned i = 0; i < MEM1_OWNERS; i++) {
		assert(end[i].allocs - start[i].allocs == end[i].frees - start[i].frees);
		if(end[i].allocs != start[i].allocs) assert(end[i].requested != start[i].requested);
	}
	/* Real async envelopes and unused checkpoint reservations must balance. */
	region_archive_deferred_io_enable(true);
	unsigned completed = 0;
	for(unsigned i = 0; i < 32; i++) {
		struct region_io_call* call = region_archive_io_call_submit(churn_io_call, &completed);
		assert(call && region_archive_io_call_wait(call));
	}
	assert(completed == 32);
	assert(region_archive_checkpoint_reserve(1));
	region_archive_checkpoint_unreserve();
	region_archive_deferred_io_enable(false);
	mem1_churn_snapshot(end);
	assert(end[MEM1_CHURN_IO].allocs - start[MEM1_CHURN_IO].allocs == 36);
	assert(end[MEM1_CHURN_IO].frees - start[MEM1_CHURN_IO].frees == 36);
	assert(end[MEM1_CHURN_IO].requested > start[MEM1_CHURN_IO].requested);
    /* Eight retained handles account for sixteen indexes, then all return.
     * The B14 +10 indexes are exactly three -> eight cached handles. */
    char directory[128];
    test_fixture_dir("frag2_region_cache", directory, sizeof directory);
    FRAG_MKDIR(directory);
    FRAG_MKDIR(test_fixture_join(directory, "/region"));
    string_t directory_string; string_init_set_str(directory_string, directory);
    struct region_archive regions[REGION_POOL_SLOTS] = {0};
    struct mem1_churn region_before[MEM1_CHURN_SITES];
    mem1_churn_snapshot(region_before);
    for(unsigned i = 0; i < REGION_POOL_SLOTS; i++) {
        assert(region_archive_create_new(&regions[i], directory_string, i, 0, WORLD_DIM_OVERWORLD));
        mem1_churn_snapshot(end);
        assert(end[MEM1_REGION].allocs - region_before[MEM1_REGION].allocs == 2 * (i + 1));
        assert(end[MEM1_REGION].frees == region_before[MEM1_REGION].frees);
    }
    for(unsigned i = 0; i < REGION_POOL_SLOTS; i++) assert(region_archive_destroy(&regions[i]));
    mem1_churn_snapshot(end);
    assert(end[MEM1_REGION].allocs - region_before[MEM1_REGION].allocs ==
        end[MEM1_REGION].frees - region_before[MEM1_REGION].frees);
    assert(end[MEM1_CHURN_REGION_FILE].allocs > region_before[MEM1_CHURN_REGION_FILE].allocs);
    assert(end[MEM1_CHURN_REGION_FILE].allocs - region_before[MEM1_CHURN_REGION_FILE].allocs ==
        end[MEM1_CHURN_REGION_FILE].frees - region_before[MEM1_CHURN_REGION_FILE].frees);
    mem1_owner_snapshot(live);
    {   /* MEM1FIX: kept shell slabs are the only chunk bytes left (see above). */
        struct chunk_shell_pool_stats pool; chunk_shell_pool_stats(&pool);
        live[MEM1_CHUNK] -= pool.slab_bytes;
    }
    assert(!memcmp(before, live, sizeof live));
    string_clear(directory_string); test_fixture_dir_cleanup(directory);
    puts("PASS eight retained regions: sixteen indexes; complete teardown returns all indexes and FILE handles");
	/* Bounded diagnostic counters wrap without losing outstanding count. */
	int sentinel;
	mem1_churn_acquire(MEM1_CHURN_MESH, &sentinel, UINT32_MAX);
	mem1_churn_acquire(MEM1_CHURN_MESH, &sentinel, 2);
	mem1_churn_release(MEM1_CHURN_MESH, &sentinel);
	mem1_churn_release(MEM1_CHURN_MESH, &sentinel);
	mem1_churn_snapshot(end);
	assert(end[MEM1_CHURN_MESH].requested - start[MEM1_CHURN_MESH].requested == 1);
	assert(end[MEM1_CHURN_MESH].allocs - start[MEM1_CHURN_MESH].allocs == 2);
	assert(end[MEM1_CHURN_MESH].frees - start[MEM1_CHURN_MESH].frees == 2);
	puts("PASS 512 real shell/skin/publication/failed-region lifetimes; exact churn and balanced releases");
	return 0;
}
