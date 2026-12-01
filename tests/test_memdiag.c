#include "platform/mem2_memdiag.h"
#include "platform/hw_tel_ring.h"
#include <assert.h>
#include <stdio.h>
#include <time.h>

static struct cw_tel_ring ring;
static uint32_t heap[16 * 22 + 2];
static uint32_t large_heap[16 * (MEMDIAG_MAX_BLOCKS + 1) + 2];
static unsigned owners;
static uint32_t owner(uintptr_t p) { (void)p; owners++; return MEMDIAG_COLUMN; }
static uint32_t tenant_of(uintptr_t p) { (void)p; return CARVE_LIST; }
int main(void) {
	struct memdiag_rate rate = {0}, zero = {0};
	for(unsigned i = 0; i < 100; i++)
		assert(!memdiag_due(&rate, false, i * 10000u, true, 1, false));
	assert(!memcmp(&rate, &zero, sizeof rate));
	assert(!memdiag_due(&rate, true, 1000, false, 1, false));
	assert(!memdiag_due(&rate, true, 300999, false, 1, false));
	assert(memdiag_due(&rate, true, 301000, false, 1, false));
	assert(!memdiag_due(&rate, true, 400000, false, 1, false));
	assert(!memdiag_due(&rate, true, 400001, false, 3 * 1024 * 1024, false));
	assert(!rate.armed);
	assert(!memdiag_due(&rate, true, 400002, false, 3 * 1024 * 1024 + 1, false));
	assert(!memdiag_due(&rate, true, 400003, false, 1, true));
	assert(rate.armed && rate.skipped == 1);
	assert(memdiag_due(&rate, true, 400004, false, 1, false));
	assert(memdiag_due(&rate, true, 400005, true, 1, false));
	assert(!memdiag_due(&rate, true, 401004, true, 1, false));
	assert(memdiag_due(&rate, true, 401005, true, 1, false));
	assert(rate.skipped == 2);
	/* Twenty alternating physical blocks: ten holes, eight retained. */
	for(unsigned i = 0; i < 20; i++) {
		heap[i * 16 + 1] = 64u | (i % 2);
		heap[(i + 1) * 16] = heap[i * 16 + 1];
	}
	struct memdiag_carve snap = {0};
	assert(memdiag_walk((uintptr_t)heap, (uintptr_t)(heap + 320),
		(uintptr_t)heap, &snap, owner));
	assert(snap.extent_count == 8 && snap.extent_total == 10);
	assert(snap.free_bytes == 640 && snap.largest_bytes == 64 && owners == 15);
	assert(snap.extents[0].below_tag == 0 && snap.extents[0].above_tag == MEMDIAG_COLUMN);
	assert(snap.extents[7].offset == 14 * 64 && snap.extents[7].below_bytes == 64);
	heap[17] = 0xfffffffc;
	assert(!memdiag_walk((uintptr_t)heap, (uintptr_t)(heap + 320), (uintptr_t)heap, &snap, owner));
	heap[17] = 65;
	/* The largest hole lies beyond the first eight: it must still be kept. */
	heap[18*16+1] = 128; heap[20*16] = 128;
	heap[20*16+1] = 65; heap[21*16] = 65;
	owners = 0;
	assert(memdiag_walk((uintptr_t)heap, (uintptr_t)(heap + 336), (uintptr_t)heap, &snap, owner));
	assert(snap.extent_total == 10 && snap.extent_count == 8 && snap.largest_bytes == 128);
	assert(snap.extents[0].offset == 18*64 && snap.extents[0].bytes == 128 && owners <= 16);
	const char* rows[] = {"{\"event\":\"memdiag_pool\",\"v\":1}",
		"{\"event\":\"carve_extents\",\"v\":1}",
		"{\"event\":\"mem1_churn\",\"v\":2,\"up_ms\":1}"};
	for(unsigned i = 0; i < sizeof(rows) / sizeof(*rows); i++) {
		memset(&ring, 0, sizeof ring);
		assert(cw_tel_publish(&ring, "graded"));
		assert(!cw_tel_publish_observer(&ring, rows[i]));
		assert(ring.drops == 0 && ring.diag_skips == 1 && ring.boost_skips == 0);
		cw_tel_pop(&ring);
		assert(cw_tel_publish_observer(&ring, rows[i]));
		assert(!strcmp(cw_tel_peek(&ring), rows[i]));
		cw_tel_pop(&ring);
	}
	for(unsigned i = 0; i < MEMDIAG_MAX_BLOCKS + 1; i++) {
        large_heap[i*16+1] = 64u | (i%2);
        large_heap[(i+1)*16] = large_heap[i*16+1];
    }
    assert(memdiag_walk((uintptr_t)large_heap,
        (uintptr_t)(large_heap + 16*(MEMDIAG_MAX_BLOCKS+1)),
        (uintptr_t)large_heap, &snap, NULL));
    assert(snap.partial == 1 && snap.blocks_walked == MEMDIAG_MAX_BLOCKS);
    assert(memdiag_walk((uintptr_t)large_heap,
        (uintptr_t)(large_heap + 16*MEMDIAG_MAX_BLOCKS),
        (uintptr_t)large_heap, &snap, NULL));
    assert(snap.partial == 0 && snap.blocks_walked == MEMDIAG_MAX_BLOCKS);
    puts("PASS MEMDIAG: dormant state byte identity, trigger/skip boundaries, bounded extent adjacency, diagnostic admission");
	for(unsigned i = 0; i < 8192; i++) {
		large_heap[i * 16 + 1] = 64u | (i % 2);
		large_heap[(i + 1) * 16] = large_heap[i * 16 + 1];
	}
	clock_t began = clock();
	for(unsigned i = 0; i < 1000; i++)
		assert(memdiag_walk((uintptr_t)large_heap, (uintptr_t)(large_heap + 16*8192),
			(uintptr_t)large_heap, &snap, owner));
	assert(snap.extent_total == 4096 && snap.extent_count == MEMDIAG_EXTENTS);
	printf("C15 host raw extent walk: 8192 blocks mean_us=%.3f (1000 captures; excludes libogc validation/lock)\n",
		(double)(clock() - began) * 1000.0 / CLOCKS_PER_SEC);
	/* C44: the bounded owner map. Consecutive keys cluster (adjacent hash
	 * buckets) and exercise backward-shift deletion; a full map refuses and
	 * counts; an unaligned pointer is never stored. */
	static struct memdiag_owner_map map;
	const uintptr_t base = 0x90000000u;
	for(unsigned i = 0; i < MEMDIAG_MAP_LIMIT; i++)
		assert(memdiag_map_insert(&map, base + 32u * i, i % MEM2_T_COUNT));
	assert(map.live == MEMDIAG_MAP_LIMIT && !map.full);
	assert(!memdiag_map_insert(&map, base + 32u * MEMDIAG_MAP_LIMIT, CARVE_LIST));
	assert(map.full == 1 && map.live == MEMDIAG_MAP_LIMIT);
	assert(memdiag_map_lookup(&map, base + 32u * MEMDIAG_MAP_LIMIT) == MEMDIAG_SLOT_UNTAGGED);
	assert(!memdiag_map_insert(&map, base + 33u, CARVE_LIST));
	for(unsigned i = 0; i < MEMDIAG_MAP_LIMIT; i += 2)
		assert(memdiag_map_remove(&map, base + 32u * i));
	assert(!memdiag_map_remove(&map, base));
	for(unsigned i = 0; i < MEMDIAG_MAP_LIMIT; i++)
		assert(memdiag_map_lookup(&map, base + 32u * i)
			== (i % 2 ? i % MEM2_T_COUNT : MEMDIAG_SLOT_UNTAGGED));
	assert(map.live == MEMDIAG_MAP_LIMIT / 2 && map.peak == MEMDIAG_MAP_LIMIT);
	for(unsigned i = 1; i < MEMDIAG_MAP_LIMIT; i += 2)
		assert(memdiag_map_remove(&map, base + 32u * i));
	for(unsigned i = 0; i < MEMDIAG_MAP_SLOTS; i++) assert(!map.key[i]);
	/* The tenant walk: every used block lands in the live table, and the
	 * neighbours of retained holes get a slot (MEMDIAG_SLOTS = none). */
	memset(heap, 0, sizeof heap);
	for(unsigned i = 0; i < 20; i++) {
		heap[i * 16 + 1] = 64u | (i % 2);
		heap[(i + 1) * 16] = heap[i * 16 + 1];
	}
	struct memdiag_carve t = {0};
	assert(memdiag_walk_tenants((uintptr_t)heap, (uintptr_t)(heap + 320),
		(uintptr_t)heap, &t, owner, tenant_of));
	assert(t.tenants_valid && t.live[CARVE_LIST].count == 10
		&& t.live[CARVE_LIST].bytes == 640);
	assert(t.owner[0][0] == MEMDIAG_SLOTS && t.owner[0][1] == CARVE_LIST);
	assert(t.owner[7][0] == CARVE_LIST && t.owner[7][1] == CARVE_LIST);
	struct memdiag_carve plain = {0};
	assert(memdiag_walk((uintptr_t)heap, (uintptr_t)(heap + 320),
		(uintptr_t)heap, &plain, owner) && !plain.tenants_valid);
	puts("PASS C44 owner map: insert/lookup/backward-shift remove, bounded refusal counted, tenant walk");
}
