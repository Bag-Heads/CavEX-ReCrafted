#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lighting.h"
#include "world.h"

static struct world worlds[2];
static unsigned marked[2];
static void mark(void* user, w_coord_t x, w_coord_t z) {
	(void)x;
	(void)z;
	marked[*(unsigned*)user]++;
}
static struct world_modification_entry entry(unsigned owner, unsigned i) {
	return (struct world_modification_entry){.x = (w_coord_t)(i + owner * 20000),
		.y = 64, .z = -(w_coord_t)i, .blk = {.type = 1}};
}
static void check(unsigned owner, unsigned count) {
	struct stack* q = &worlds[owner].lighting_updates;
	assert(q->index == count && q->client_paged);
	for(unsigned i = 0; i < count; i++) {
		struct world_modification_entry got, want = entry(owner, i);
		stack_at(q, &got, i);
		assert(got.x == want.x && got.y == want.y && got.z == want.z);
		assert(got.blk.type == want.blk.type);
	}
}
int main(void) {
	for(unsigned v = 0; v < 2; v++) {
		world_create(&worlds[v]);
		assert(worlds[v].lighting_updates.length == 16);
		assert(worlds[v].lighting_flood_queue.length == 128);
		struct world_memory memory;
		world_memory_usage(&worlds[v], &memory);
		size_t bytes = stack_storage_bytes(&worlds[v].lighting_updates)
			+ stack_storage_bytes(&worlds[v].lighting_flood_queue);
		assert(memory.mem2_bytes == bytes);
		assert(bytes == 2304 + 14 * sizeof(void*));
		printf("idle world%u: MEM2 queue_bytes=%zu edit_capacity=16 flood_capacity=128\n", v, bytes);
	}
	for(unsigned i = 0; i < 5000; i++) for(unsigned v = 0; v < 2; v++) {
		struct stack* q = &worlds[v].lighting_updates;
		assert(lighting_client_reserve(q, i + 1));
		struct world_modification_entry e = entry(v, i);
		stack_push(q, &e);
		assert(lighting_flood_seed(&worlds[v].lighting_flood_queue, e.x, e.y, e.z, true));
	}
	for(unsigned v = 0; v < 2; v++) {
		check(v, 5000);
		struct world_memory memory;
		world_memory_usage(&worlds[v], &memory);
		size_t expected = stack_storage_bytes(&worlds[v].lighting_updates)
			+ stack_storage_bytes(&worlds[v].lighting_flood_queue);
		printf("world%u census: MEM2=%zu queue_bytes=%zu MEM1=%zu dictionary=%zu\n",
			v, memory.mem2_bytes, expected, memory.mem1_bytes, memory.dict_bytes);
		/* Empty worlds still own dictionary storage in MEM1. Queue pages
		 * and their owner must account entirely to the MEM2 component. */
		assert(memory.mem2_bytes == expected);
		assert(memory.mem1_bytes == memory.dict_bytes);
		/* Page headers and the owner must be counted as well as payload. */
		assert(expected > 2 * 5 * 1024 * 16);
	}
	/* Partial spill retains all capacity and cannot touch the other world. */
	struct stack* flood = &worlds[0].lighting_flood_queue;
	size_t before = stack_storage_bytes(flood);
	unsigned owner = 0;
	assert(lighting_flood_queue_spill(flood, mark, &owner, 777) == 777);
	assert(flood->index == 4223 && stack_storage_bytes(flood) == before);
	check(1, 5000);
	assert(worlds[1].lighting_flood_queue.index == 5000);
	while(!stack_empty(flood)) lighting_flood_queue_spill(flood, mark, &owner, 777);
	assert(marked[0] && !marked[1]);
	assert(!flood->data && !flood->length && !stack_storage_bytes(flood));
	assert(flood->client_paged && lighting_flood_seed(flood, 3, 64, 8, true));
	assert(flood->length == 1);
	assert(stack_storage_bytes(flood) == 16 + 7 * sizeof(void*));
	world_unload_all(&worlds[0]);
	assert(!worlds[0].lighting_updates.index && !flood->index);
	check(1, 5000);
	world_destroy(&worlds[0]);
	assert(!worlds[0].lighting_updates.data && !flood->data);
	check(1, 5000);
	/* Reset and teardown are independent of which world grew/spilled first. */
	world_create(&worlds[0]);
	assert(lighting_flood_seed(&worlds[0].lighting_flood_queue, -1, 3, 1, false));
	world_destroy(&worlds[1]);
	assert(worlds[0].lighting_flood_queue.index == 1);
	world_destroy(&worlds[0]);
	assert(!stack_oom_drops());
	puts("PASS two real client worlds: independent queues, census, partial/full spill, recreate, reset, teardown");
	return 0;
}
