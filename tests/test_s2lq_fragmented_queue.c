#include "support/s2lq_allocator.h"
#include "lighting.h"
struct block* blocks[256];

static void check_entries(struct stack* q, size_t count) {
	assert(stack_size(q) == count);
	/* Non-monotonic access crosses both sides of the cached page. */
	for(size_t i = 0; i < count; i++) {
		size_t slot = i & 1 ? count - 1 - i / 2 : i / 2;
		struct entry got, want = value(slot);
		stack_at(q, &got, slot);
		assert(!memcmp(&got, &want, sizeof got));
	}
}
int main(int argc, char** argv) {
	(void)argv;
	assert(sizeof(struct entry) == 16);
	if(argc > 1) hole = 1024u * 1024u;
	struct stack q;
	lighting_flood_queue_create(&q);
	size_t accepted = 0;
	for(size_t i = 0; i < 10000; i++) {
		if(!lighting_client_reserve(&q, stack_size(&q) + 5)) break;
		struct entry e = value(i);
		stack_push(&q, &e); accepted++;
	}
	check_entries(&q, accepted);
	if(accepted != 10000) {
		printf("RED accepted=%zu refused_bytes=%zu retained=%zu\n",
			accepted, refused_bytes, stack_size(&q));
		lighting_flood_queue_destroy(&q); assert(!live_bytes); return 1;
	}
	/* Fail the second new page of a multi-page reservation. No committed
	 * capacity, entries, owner pointer or live bytes may change. */
	size_t capacity = q.length, live = live_bytes;
	void* owner = q.data;
	fail_after = 2;
	assert(!lighting_client_reserve(&q, capacity + 2048));
	assert(q.length == capacity && q.data == owner && live_bytes == live);
	check_entries(&q, accepted);
	assert(lighting_client_reserve(&q, capacity + 2048));
	check_entries(&q, accepted);
	uint64_t hash = UINT64_C(1469598103934665603);
	for(size_t n = accepted; n > 0; n--) {
		struct entry got, want = value(n - 1);
		assert(stack_pop(&q, &got)); assert(!memcmp(&got, &want, sizeof got));
		hash = hash_entry(hash, &got);
	}
	assert(hash == UINT64_C(0x0ca9bb50c276f965));
	capacity = q.length; live = live_bytes;
	for(size_t i = 0; i < capacity; i++) {
		struct entry e = value(i); stack_push(&q, &e);
	}
	stack_clear(&q);
	assert(!stack_size(&q) && q.length == capacity && live_bytes == live);
	lighting_flood_queue_destroy(&q); assert(!live_bytes);
	/* Exercise both small first-page sizes and both sides of each boundary. */
	for(size_t initial = 16; initial <= 128; initial *= 8) {
		stack_create_mem2(&q, initial, sizeof(struct entry));
		assert(lighting_client_reserve(&q, initial));
		assert(q.length == initial);
		for(size_t i = 0; i < initial; i++) {
			struct entry e = value(i); stack_push(&q, &e);
		}
		owner = q.data; live = live_bytes; capacity = q.length;
		fail_after = 2;
		assert(!lighting_client_reserve(&q, initial + 2048));
		assert(q.data == owner && q.length == capacity && live_bytes == live);
		check_entries(&q, initial);
		assert(lighting_client_reserve(&q, initial + 2048));
		for(size_t i = initial; i < initial + 2048; i++) {
			struct entry e = value(i); stack_push(&q, &e);
		}
		check_entries(&q, initial + 2048);
		for(size_t n = initial + 2048; n > 0; n--) {
			struct entry got, want = value(n - 1);
			assert(stack_pop(&q, &got) && !memcmp(&got, &want, sizeof got));
		}
		lighting_flood_queue_destroy(&q); assert(!live_bytes);
	}
	/* Refuse owner and first page separately, then retry the same object. */
	for(unsigned nth = 1; nth <= 2; nth++) {
		fail_after = nth;
		lighting_flood_queue_create(&q);
		assert(!q.data && !q.length && !q.index && !live_bytes);
		assert(lighting_flood_seed(&q, 1, 2, 3, true));
		lighting_flood_queue_destroy(&q); assert(!live_bytes);
	}
	/* Legacy/fixed server APIs retain contiguous byte addressing. */
	struct entry fixed[3], e = value(9);
	stack_create_fixed(&q, fixed, 3, sizeof e);
	assert(lighting_client_reserve(&q, 3)); stack_push(&q, &e);
	assert(q.data == fixed && !memcmp(fixed, &e, sizeof e));
	assert(!lighting_client_reserve(&q, 4)); stack_destroy(&q);
	stack_create_mem2(&q, 16, sizeof e); stack_push(&q, &e);
	assert(!memcmp(q.data, &e, sizeof e)); stack_destroy(&q);
	/* Promotion is transactional even when an existing libc client has data. */
	stack_create(&q, 16, sizeof e); stack_push(&q, &e);
	owner = q.data; capacity = q.length; fail_after = 2;
	assert(!lighting_client_reserve(&q, 2048));
	assert(q.data == owner && q.length == capacity && q.index == 1);
	assert(!memcmp(q.data, &e, sizeof e));
	assert(lighting_client_reserve(&q, 2048));
	struct entry got; assert(stack_pop(&q, &got));
	assert(!memcmp(&got, &e, sizeof e)); stack_destroy(&q);
	assert(!live_bytes && !stack_oom_drops());
	printf("PASS accepted=10000 exact_LIFO=%016llx rollback/retry/reset/promotion/teardown max_request=%zu live=0\n",
		(unsigned long long)hash, largest_request);
	return 0;
}
