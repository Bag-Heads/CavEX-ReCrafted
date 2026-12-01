/* Synthetic B9 S3 request-ceiling witness, not a physical heap replay.
 * Same fixture builds against HEAD (RED) and segmented columns (GREEN). */
#include "platform/mem2_pool.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define OBJECT 82176u
#define GUARD 256u
#define STRIDE (OBJECT + GUARD)
#define LIMIT 288u

struct carve_model {
	size_t free_bytes, largest;
	size_t last_request;
	unsigned failures;
	unsigned calls, fail_call, live, returns;
	bool refuse_return;
};

static void* carve(size_t bytes, void* context) {
	struct carve_model* m = context;
	m->last_request = bytes;
	m->calls++;
	if(m->calls == m->fail_call || bytes > m->largest || bytes > m->free_bytes) {
		m->failures++;
		return NULL;
	}
	void* block = malloc(bytes);
	assert(block);
	m->free_bytes -= bytes;
	m->live++;
	memset(block, 0xa5, GUARD);
	return block;
}

#ifdef MEM2_POOL_COLUMN_SEGMENTS
static bool give_back(void* const* blocks, unsigned n, void* ctx) {
	struct carve_model* m = ctx;
	if(m->refuse_return) return false;
	for(unsigned k = 0; k < n; k++) {
		for(unsigned j = 0; j < GUARD; j++) assert(((uint8_t*)blocks[k])[j] == 0xa5);
		free(blocks[k]);
		m->live--;
		m->returns++;
		m->free_bytes += GUARD + 8u * STRIDE;
	}
	return true;
}
#endif
static void init(struct mem2_pool* p, struct carve_model* m) {
#ifdef MEM2_POOL_COLUMN_SEGMENTS
	mem2_pool_init_column(p, GUARD, OBJECT, STRIDE, 9, carve, give_back, m);
#else
	mem2_pool_init(p, GUARD, OBJECT, STRIDE, 9, carve, m);
#endif
}
static void return_slab(struct mem2_pool* p, unsigned s, unsigned keep) {
#ifdef MEM2_POOL_COLUMN_SEGMENTS
	assert(mem2_pool_return_slab(p, s, keep));
#else
	void* block = mem2_pool_shrink(p, s, keep);
	assert(block);
	free(block);
#endif
}
static void cleanup(struct mem2_pool* p) {
	while(p->slabs) {
		p->bits[p->slabs - 1] = 0; /* fixture shutdown only */
		return_slab(p, p->slabs - 1, 0);
	}
}

static void* take_or_grow(struct mem2_pool* pool) {
	void* slot = mem2_pool_take_lowest(pool);
	if(!slot && mem2_pool_grow(pool)) slot = mem2_pool_take_lowest(pool);
	return slot;
}

static void mark(void* slot, unsigned n) {
	memset(slot, (int)(n & 255u), OBJECT);
	memset((unsigned char*)slot + OBJECT, 0xa5, GUARD);
}

static void unchanged(void* slot, unsigned n) {
	unsigned char* p = slot;
	for(size_t k = 0; k < OBJECT; k++) assert(p[k] == (n & 255u));
	for(size_t k = 0; k < GUARD; k++) assert(p[OBJECT + k] == 0xa5);
}

static int fragmented_regrow(void) {
	struct carve_model m = {.free_bytes=64u * 1024u * 1024u, .largest=64u * 1024u * 1024u};
	struct mem2_pool pool;
	void* slots[LIMIT] = {0};
	init(&pool, &m);
	assert(mem2_pool_slab_bytes(&pool) + GUARD == 2638080u);

	/* Initial cross-dimension peak: six logical slabs, 169 live columns. */
	for(unsigned k = 0; k < 169; k++) {
		slots[k] = take_or_grow(&pool);
		assert(slots[k]);
		mark(slots[k], k);
	}
	assert(pool.slabs == 6 && pool.used == 169);

	/* Dimension retirement leaves 81 columns; hand back the two empty slabs. */
	for(unsigned k = 81; k < 169; k++) assert(mem2_pool_release(&pool, slots[k]));
	for(int s; (s = mem2_pool_shrink_candidate(&pool, 4, 16)) >= 0;) {
		return_slab(&pool, (unsigned)s, 4);
	}
	assert(pool.slabs == 4 && pool.used == 81);

	/* Recorded seq=5 permits a fifth slab; all 160 slots are then occupied. */
	m.free_bytes = 15975504u;
	m.largest = 4053440u;
	for(unsigned k = 81; k < 160; k++) {
		slots[k] = take_or_grow(&pool);
		assert(slots[k]);
		mark(slots[k], k);
	}
	assert(pool.slabs == 5 && pool.used == 160);

	/* Recorded seq=6: aggregate free is sufficient, contiguous slab is not. */
	m.free_bytes = 13105488u;
	m.largest = 2533536u;
	void* next = take_or_grow(&pool);
	for(unsigned k = 0; k < 160; k++) unchanged(slots[k], k);
	printf("logical regrow: requested=%zu free=%zu largest=%zu slabs=%u used=%u failures=%u next=%s\n",
		m.last_request, m.free_bytes, m.largest, pool.slabs, pool.used,
		m.failures, next ? "NONNULL" : "NULL");
	int result = next ? 0 : 1;
	puts(next ? "GREEN: logical growth survived the fragmented carve model"
		: "RED: expected logical growth to survive fragmentation; HEAD requires one contiguous slab");
	cleanup(&pool);
	return result;
}

#ifdef MEM2_POOL_COLUMN_SEGMENTS
static void boundaries_rollback_return(void) {
	struct carve_model m = {.free_bytes=64u<<20, .largest=64u<<20};
	struct mem2_pool p;
	init(&p, &m);
	assert(mem2_pool_request_bytes(&p) == 659712u);
	assert(mem2_pool_reservation_bytes(&p) == 2638848u);
	assert(mem2_pool_grow(&p));
	assert(!mem2_pool_slot_at(&p, 1, 0) && !mem2_pool_slot_at(&p, 0, 32));
	void* slots[LIMIT];
	for(unsigned i = 0; i < 32; i++) {
		slots[i] = mem2_pool_take_lowest(&p);
		assert(slots[i] && mem2_pool_slot_of(&p, 0, slots[i]) == (int)i);
		assert(slots[i] == mem2_pool_slot_at(&p, 0, i));
		mark(slots[i], i);
	}
	/* All four carve positions fail in turn. State and every live byte stay
	 * exact; acquired segments return before the single-column fallback. */
	for(unsigned fail = 1; fail <= 4; fail++) {
		struct mem2_pool before = p;
		size_t free_before = m.free_bytes;
		unsigned returned = m.returns;
		m.fail_call = m.calls + fail;
		assert(!mem2_pool_grow(&p));
		assert(!memcmp(&before, &p, sizeof p));
		assert(m.free_bytes == free_before && m.live == 4);
		assert(m.returns - returned == fail - 1);
		for(unsigned i = 0; i < 32; i++) unchanged(slots[i], i);
		void* fallback = carve(STRIDE, &m);
		assert(fallback); /* caller's existing one-column fallback still fits */
		free(fallback); m.live--; m.free_bytes += STRIDE;
	}
	m.fail_call = 0;
	for(unsigned i = 32; i < LIMIT; i++) {
		slots[i] = take_or_grow(&p);
		assert(slots[i]); mark(slots[i], i);
		assert(mem2_pool_slab_of(&p, slots[i]) == (int)(i / 32));
		assert(mem2_pool_slot_of(&p, i / 32, slots[i]) == (int)(i % 32));
		assert(!mem2_pool_owns(&p, (uint8_t*)slots[i] + 1));
		assert(!mem2_pool_release(&p, (uint8_t*)slots[i] + 1));
		assert(!mem2_pool_owns(&p, (uint8_t*)slots[i] + OBJECT));
	}
	assert(p.slabs == 9 && p.used == LIMIT && m.live == 36);
	assert(!take_or_grow(&p));
	for(unsigned s = 0; s < 9; s++) {
		for(unsigned k = 0; k < 4; k++)
			assert(!mem2_pool_owns(&p, mem2_pool_segment_block(&p, s, k)));
	}
	/* Return an interior logical slab, shifting only indices of pinned slabs. */
	for(unsigned i = 4 * 32; i < 5 * 32; i++) {
		assert(mem2_pool_release(&p, slots[i]));
		assert(!mem2_pool_release(&p, slots[i]));
	}
	struct mem2_pool before = p;
	m.refuse_return = true;
	assert(!mem2_pool_return_slab(&p, 4, 4));
	assert(!memcmp(&before, &p, sizeof p) && m.live == 36);
	m.refuse_return = false;
	assert(!mem2_pool_return_slab(&p, 3, 4)); /* protected boot slab */
	assert(!mem2_pool_return_slab(&p, 5, 4)); /* pinned */
	assert(!mem2_pool_return_slab(&p, 99, 4));
	return_slab(&p, 4, 4);
	assert(p.slabs == 8 && m.live == 32);
	for(unsigned i = 0; i < LIMIT; i++) {
		if(i / 32 == 4) { assert(!mem2_pool_owns(&p, slots[i])); continue; }
		unchanged(slots[i], i);
		assert(mem2_pool_slab_of(&p, slots[i]) == (int)(i / 32 - (i / 32 > 4)));
	}
	cleanup(&p);
	assert(m.live == 0);
	puts("PASS: boundaries 7/8 15/16 23/24, capacity288, rollback1..4, byte/guard identity, ownership and atomic refused/successful return");
}
#endif
int main(void) {
	int result = fragmented_regrow();
	if(result) return result;
#ifdef MEM2_POOL_COLUMN_SEGMENTS
	boundaries_rollback_return();
#endif
	return 0;
}
