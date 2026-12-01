/* COLSEG section-3 regression tests; initial DS1 witness extended for S2.
 *
 * Spec: C:/tmp/cavex-jobs/fix012-1104/merge/FABLE-MEM2FIX-1110.md section 3
 * ("COLSEG spec for a coder").
 *
 * Test (1) from the spec: taking 162 columns from an empty emulated column
 * pool must reserve 21 carved 8-slot segments (21 x 659,712 = 13,853,952 B),
 * because a segment is only carved when a slab's lowest un-carved segment is
 * needed.  On HEAD the pool still carves four whole segments per grow, so the
 * reservation is 6 slabs x 4 segments x 659,712 = 15,833,088 B and this assert
 * is RED.  Un-carved segments are phantom-set in the bitmap after COLSEG, so
 * the spec's carved-segment count is what the test measures.
 *
 * The #ifdef switch keeps the file compiling against HEAD (macro undefined:
 * count = slabs * segments, i.e. today's behaviour) and against the COLSEG
 * implementation (macro defined: count = mem2_pool_carved_segments()).
 */
#include "platform/mem2.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OBJECT 82176u
#define GUARD 256u
#define STRIDE (OBJECT + GUARD)
#define COLUMNS 162u

struct carve_model {
	size_t free_bytes, largest, last_request;
	unsigned failures, calls, live, returns;
	bool refuse_return;
};

static void* carve(size_t bytes, void* context) {
	struct carve_model* m = context;
	m->last_request = bytes;
	m->calls++;
	if(bytes > m->largest || bytes > m->free_bytes) {
		m->failures++;
		return NULL;
	}
	void* block = malloc(bytes);
	assert(block);
	m->free_bytes -= bytes;
	m->live++;
	return block;
}

static bool give_back(void* const* blocks, unsigned n, void* ctx) {
	struct carve_model* m = ctx;
	if(m->refuse_return) return false;
	for(unsigned k = 0; k < n; k++) {
		free(blocks[k]);
		m->live--;
		m->returns++;
		m->free_bytes += GUARD + 8u * STRIDE;
	}
	return true;
}

static void* take_or_grow(struct mem2_pool* pool) {
	void* slot = mem2_pool_take_lowest(pool);
	#ifdef MEM2_POOL_COLUMN_SEGMENT_GROW
	if(!slot && mem2_pool_grow_segment(pool)) slot = mem2_pool_take_lowest(pool);
#else
	if(!slot && mem2_pool_grow(pool)) slot = mem2_pool_take_lowest(pool);
#endif
	return slot;
}

#ifdef MEM2_POOL_COLUMN_SEGMENT_GROW
static void invariant(const struct mem2_pool* p, const struct carve_model* m) {
	unsigned segments = 0, used = 0;
	const uint8_t* lo = NULL;
	const uint8_t* hi = NULL;
	for(unsigned s = 0; s < p->slabs; s++) {
		used += mem2_pool_slab_used(p, s);
		for(unsigned k = 0; k < 4; k++) {
			const uint8_t* block = mem2_pool_segment_block(p, s, k);
			for(unsigned j = 0; j < 8; j++) {
				void* slot = mem2_pool_slot_at(p, s, k * 8 + j);
				assert((slot != NULL) == (block != NULL));
				if(!block) assert(p->bits[s] & (UINT32_C(1) << (k * 8 + j)));
			}
			if(!block) continue;
			segments++;
			const uint8_t* base = block + GUARD;
			const uint8_t* end = base + 8 * STRIDE;
			if(!lo || (uintptr_t)base < (uintptr_t)lo) lo = base;
			if(!hi || (uintptr_t)end > (uintptr_t)hi) hi = end;
		}
	}
	assert(p->lo == lo && p->hi == hi);
	assert(segments == m->live && segments == mem2_pool_carved_segments(p));
	assert(mem2_pool_slots(p) == 8 * segments && used == p->used);
	assert(mem2_pool_bytes(p) == (size_t)segments * 659712u);
}

static bool shrink_one(struct mem2_pool* p, unsigned keep, unsigned headroom) {
	int s = mem2_pool_shrink_candidate(p, keep, headroom);
	if(s < 0) return false;
	int k = mem2_pool_empty_segment(p, (unsigned)s);
	assert(k >= 0);
	return mem2_pool_return_segment(p, (unsigned)s, (unsigned)k);
}

static void cleanup(struct mem2_pool* p, struct carve_model* m) {
	assert(!p->used);
	while(shrink_one(p, 0, 0)) invariant(p, m);
	assert(!p->slabs && !m->live);
}

static void refusal_and_phantoms(void) {
	struct carve_model m = {.free_bytes=659712u, .largest=659712u};
	struct mem2_pool p;
	mem2_pool_init_column(&p, GUARD, OBJECT, STRIDE, 9, carve, give_back, &m);
	assert(mem2_pool_grow_segment(&p));
	void* slots[8];
	for(unsigned i = 0; i < 8; i++) {
		slots[i] = mem2_pool_take(&p); assert(slots[i]);
	}
	assert(!mem2_pool_take(&p) && !mem2_pool_take_lowest(&p));
	struct mem2_pool before = p;
	unsigned calls = m.calls, returned = m.returns;
	assert(!mem2_pool_grow_segment(&p));
	assert(!memcmp(&before, &p, sizeof p));
	assert(m.calls == calls + 1 && m.returns == returned && m.failures == 1);
	invariant(&p, &m);
	for(unsigned i = 0; i < 8; i++) {
		assert(mem2_pool_release(&p, slots[i]));
		assert(!mem2_pool_release(&p, slots[i]));
	}
	before = p; m.refuse_return = true;
	assert(!shrink_one(&p, 0, 0));
	assert(!memcmp(&before, &p, sizeof p));
	m.refuse_return = false;
	cleanup(&p, &m);
	puts("PASS: one failed carve, byte-identical pool, no rollback; phantom exhaustion and refused return");
}

/* Lead addendum: reclaim an interior reservation without moving a live tail. */
static void interior_return(void) {
	struct carve_model m = {.free_bytes=64u<<20, .largest=64u<<20};
	struct mem2_pool p;
	mem2_pool_init_column(&p, GUARD, OBJECT, STRIDE, 9, carve, give_back, &m);
	void* slots[168];
	for(unsigned i = 0; i < 168; i++) {
		slots[i] = take_or_grow(&p); assert(slots[i]);
		*(uint32_t*)slots[i] = i;
	}
	for(unsigned i = 128; i < 160; i++) assert(mem2_pool_release(&p, slots[i]));
	assert(p.slabs == 6 && p.used == 136 && mem2_pool_carved_segments(&p) == 21);
	assert(mem2_pool_shrink_candidate(&p, 4, 16) == 4);
	struct mem2_pool refused = p;
	m.refuse_return = true;
	assert(!shrink_one(&p, 4, 16));
	assert(!memcmp(&refused, &p, sizeof p));
	m.refuse_return = false;
	assert(shrink_one(&p, 4, 16));
	assert(shrink_one(&p, 4, 16));
	assert(mem2_pool_carved_segments(&p) == 19 && mem2_pool_slots(&p) - p.used == 16);
	struct mem2_pool before = p;
	assert(!shrink_one(&p, 4, 16)); /* next return would leave only 8 free */
	assert(!memcmp(&before, &p, sizeof p));
	assert(!mem2_pool_segment_block(&p, 4, 2));
	assert(mem2_pool_grow_segment(&p)); /* refill lowest hole, before tail */
	assert(mem2_pool_segment_block(&p, 4, 2));
	assert(!mem2_pool_segment_block(&p, 4, 3));
	for(unsigned i = 0; i < 32; i++) assert(mem2_pool_release(&p, slots[i]));
	while(shrink_one(&p, 4, 16)) invariant(&p, &m);
	assert(p.slabs == 6 && p.bits[4] == UINT32_MAX);
	assert(!mem2_pool_carved_mask(&p, 4)); /* empty interior entry stays put */
	assert(mem2_pool_carved_segments(&p) == 17);
	for(unsigned i = 0; i < 4; i++) assert(mem2_pool_carved_mask(&p, i) == UINT32_MAX);
	assert(mem2_pool_shrink_candidate(&p, 4, 16) == -1); /* boot never returned */
	for(unsigned i = 160; i < 168; i++) {
		assert(slots[i] == mem2_pool_slot_at(&p, 5, i - 160));
		assert(*(uint32_t*)slots[i] == i && mem2_pool_owns(&p, slots[i]));
	}
	assert(mem2_pool_grow_segment(&p));
	assert(mem2_pool_segment_block(&p, 4, 0));
	assert(p.slabs == 6 && p.bits[4] == UINT32_C(0xffffff00));
	invariant(&p, &m);
	for(unsigned i = 32; i < 128; i++) assert(mem2_pool_release(&p, slots[i]));
	for(unsigned i = 160; i < 168; i++) assert(mem2_pool_release(&p, slots[i]));
	cleanup(&p, &m);
	puts("PASS: interior return with live tail, headroom16, boot16 retained, phantom slab and lowest-hole refill");

	/* Segment zero may return while a higher segment in the SAME slab is live. */
	for(unsigned i = 0; i < 160; i++) {
		slots[i] = take_or_grow(&p); assert(slots[i]);
		*(uint32_t*)slots[i] = i;
	}
	for(unsigned i = 0; i < 24; i++) assert(mem2_pool_release(&p, slots[i]));
	for(unsigned i = 128; i < 136; i++) assert(mem2_pool_release(&p, slots[i]));
	assert(mem2_pool_shrink_candidate(&p, 4, 16) == 4);
	assert(shrink_one(&p, 4, 16));
	assert(p.slabs == 5 && !p.block[4] && !p.base[4]);
	assert(mem2_pool_slot_at(&p, 4, 0) == NULL);
	assert(slots[136] == mem2_pool_slot_at(&p, 4, 8));
	assert(*(uint32_t*)slots[136] == 136);
	invariant(&p, &m);
	assert(mem2_pool_grow_segment(&p));
	assert(mem2_pool_slot_at(&p, 4, 0));
	for(unsigned i = 24; i < 128; i++) assert(mem2_pool_release(&p, slots[i]));
	for(unsigned i = 136; i < 160; i++) assert(mem2_pool_release(&p, slots[i]));
	cleanup(&p, &m);
	puts("PASS: segment zero returns and refills below live higher segments in the same slab");
}

static void segment_cap(void) {
	struct carve_model m = {.free_bytes=64u<<20, .largest=64u<<20};
	struct mem2_pool p;
	mem2_pool_init_column(&p, GUARD, OBJECT, STRIDE, 9, carve, give_back, &m);
	void* slots[288];
	for(unsigned i = 0; i < 288; i++) {
		slots[i] = take_or_grow(&p); assert(slots[i]);
		assert(mem2_pool_carved_segments(&p) == (i + 8u) / 8u);
		invariant(&p, &m);
	}
	struct mem2_pool before = p;
	unsigned calls = m.calls;
	assert(!mem2_pool_grow_segment(&p) && !mem2_pool_take_lowest(&p));
	assert(!memcmp(&before, &p, sizeof p) && m.calls == calls);
	assert(!mem2_pool_return_segment(&p, 0, 0)); /* live interior segment */
	assert(!mem2_pool_return_segment(&p, 8, 2)); /* live non-tail segment */
	assert(!mem2_pool_return_segment(&p, 8, 3)); /* live */
	for(unsigned i = 0; i < 288; i++) assert(mem2_pool_release(&p, slots[i]));
	cleanup(&p, &m);
	puts("PASS: segment-by-segment cap288, no carve at cap, invalid/pinned return refused");
}

static uint32_t rng = 0xc015e6u;
static uint32_t random_next(void) {
	rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng;
}

static void fuzz(void) {
	struct carve_model m = {.free_bytes=64u<<20, .largest=64u<<20};
	struct mem2_pool p;
	mem2_pool_init_column(&p, GUARD, OBJECT, STRIDE, 9, carve, give_back, &m);
	void* live[288] = {0};
	for(unsigned n = 0; n < 10000; n++) {
		unsigned i = random_next() % 288;
		if(live[i]) {
			assert(*(uint32_t*)live[i] == i);
			assert(mem2_pool_release(&p, live[i]));
			assert(!mem2_pool_release(&p, live[i]));
			live[i] = NULL;
			(void)shrink_one(&p, 0, 16);
		} else {
			live[i] = take_or_grow(&p); assert(live[i]);
			*(uint32_t*)live[i] = i;
		}
		invariant(&p, &m);
		for(unsigned j = 0; j < 288; j++)
			if(live[j]) {
				assert(mem2_pool_owns(&p, live[j]));
				assert(*(uint32_t*)live[j] == j);
			}
	}
	for(unsigned i = 0; i < 288; i++) if(live[i]) assert(mem2_pool_release(&p, live[i]));
	cleanup(&p, &m);
	puts("PASS: 10000 deterministic take_lowest/release operations; live addresses, contents and span stable");
}
#endif

#ifdef MEM2_POOL_COLUMN_SEGMENT_GROW
static void allocator_integration(void) {
#ifdef _WIN32
	assert(!_putenv("CW_TEST_COLUMN_POOL=lowest"));
#else
	assert(!setenv("CW_TEST_COLUMN_POOL", "lowest", 1));
#endif
	void* slots[COLUMNS];
	struct mem2_pool_stat st;
	for(unsigned i = 0; i < COLUMNS; i++) {
		slots[i] = mem2_alloc_pooled(OBJECT, MEM2_POOL_COLUMN); assert(slots[i]);
		*(uint32_t*)slots[i] = i;
	}
	mem2_pool_column_stats(&st);
	assert(st.used == 162 && st.segments == 21 && st.bytes == 13853952u);
	for(unsigned i = COLUMNS; i-- > 130;) mem2_free(slots[i]);
	mem2_pool_column_stats(&st);
	assert(st.used == 130 && st.segments == 19 && st.bytes == 19u * 659712u);
	for(unsigned i = 0; i < 130; i++) {
		int slab = -1, slot = -1;
		assert(*(uint32_t*)slots[i] == i);
		assert(mem2_pool_column_locate(slots[i], &slab, &slot));
		assert(slab == (int)(i / 32) && slot == (int)(i % 32));
		mem2_free(slots[i]);
	}
	mem2_pool_column_stats(&st);
	assert(st.slabs == 4 && st.segments == 16 && !st.used);
	assert(mem2_pool_column_release_idle() == 4); /* existing remote-session exception */
	mem2_pool_column_restore_boot();
	mem2_test_column_carve_refuse(1);
	void* first = mem2_alloc_pooled(OBJECT, MEM2_POOL_COLUMN);
	assert(first && !mem2_pool_column_restore_pending());
	mem2_pool_column_stats(&st);
	assert(st.slabs == 1 && st.segments == 1 && st.used == 1);
	mem2_pool_column_restore_boot();
	void* second = mem2_alloc_pooled(OBJECT, MEM2_POOL_COLUMN);
	assert(second && first != second);
	mem2_pool_column_stats(&st);
	assert(st.slabs == 4 && st.segments == 16 && st.used == 2);
	mem2_free(first); mem2_free(second);
	assert(mem2_pool_column_release_idle() == 4);
	puts("PASS: production PC emulation 162->130, exact reservation census, stable live slots, deferred/refused/partial restore");
}
#endif

int main(void) {
	struct carve_model m = {.free_bytes=64u << 20, .largest=64u << 20};
	struct mem2_pool pool;
	mem2_pool_init_column(&pool, GUARD, OBJECT, STRIDE, 9, carve, give_back, &m);
	assert(mem2_pool_request_bytes(&pool) == 659712u);

	void* slots[COLUMNS];
	for(unsigned i = 0; i < COLUMNS; i++) {
		slots[i] = take_or_grow(&pool);
		assert(slots[i]);
	}
	assert(pool.used == COLUMNS);

#ifdef MEM2_POOL_COLUMN_SEGMENT_GROW
	unsigned carved = mem2_pool_carved_segments(&pool);
#else
	unsigned carved = pool.slabs * mem2_pool_segments(&pool);
#endif
	size_t reserved = (size_t)carved * mem2_pool_request_bytes(&pool);
	printf("COLSEG test(1): columns=%u slabs=%u carved_segments=%u "
		   "request_bytes=%zu reserved_bytes=%zu expected=%zu\n",
		   COLUMNS, pool.slabs, carved, mem2_pool_request_bytes(&pool),
		   reserved, (size_t)21 * 659712u);
	fflush(stdout);
	assert(carved == 21u);
	assert(reserved == 13853952u);
	puts("GREEN: 162 columns reserve 21 carved segments (COLSEG)");
#ifdef MEM2_POOL_COLUMN_SEGMENT_GROW
	assert(mem2_pool_bytes(&pool) == reserved);
	invariant(&pool, &m);
	for(unsigned i = COLUMNS; i-- > 130;) {
		assert(mem2_pool_release(&pool, slots[i]));
		assert(!mem2_pool_release(&pool, slots[i]));
		(void)shrink_one(&pool, 4, 16);
		for(unsigned j = 0; j < 130; j++) {
			assert(slots[j] == mem2_pool_slot_at(&pool, j / 32, j % 32));
			assert(mem2_pool_owns(&pool, slots[j]));
		}
		invariant(&pool, &m);
	}
	while(shrink_one(&pool, 4, 16)) invariant(&pool, &m);
	assert(pool.used == 130 && mem2_pool_carved_segments(&pool) == 19);
	assert(mem2_pool_slots(&pool) - pool.used == 22);
	assert(!shrink_one(&pool, 4, 16)); /* 18 segments would leave only 14 free */
	for(unsigned i = 130; i-- > 0;) {
		assert(mem2_pool_release(&pool, slots[i]));
		(void)shrink_one(&pool, 4, 16);
	}
	while(shrink_one(&pool, 4, 16)) {}
	assert(pool.slabs == 4 && mem2_pool_carved_segments(&pool) == 16);
	assert(!shrink_one(&pool, 4, 16)); /* boot floor */
	cleanup(&pool, &m);
	puts("PASS: release to130 keeps19 segments/22 free; next return violates headroom16; boot16 retained");
	refusal_and_phantoms();
	interior_return();
	segment_cap();
	fuzz();
	allocator_integration();
#endif
	return 0;
}