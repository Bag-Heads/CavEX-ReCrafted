/*
	Copyright (c) 2022 ByteBit/xtreme8000

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef STACK_H
#define STACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct stack {
	size_t length;
	size_t index;
	size_t element_size;
	void* data;
	// When true, `data` is a caller-owned fixed-capacity buffer (e.g. carved
	// from an arena). stack_push will not grow it (overflow asserts) and
	// stack_destroy will not free it. Set by stack_create_fixed.
	bool fixed;
	bool mem2; /* strict MEM2 relight scratch, never libc fallback */
	/* Paged storage (strict MEM2, entries never move). Client relight queues
	 * (page_entries 0: a 128-entry first page, then 1024-entry pages) and the
	 * server drain frontier (lighting_drain_queue_init: fixed 254-entry, <= 4 KiB
	 * pages, LIGHT-QUEUE-CARVE-STOP). */
	bool client_paged;
	size_t page_entries; /* paged: entries per page; 0 = the client layout */
};

void stack_create(struct stack* stk, size_t inital_size, size_t element_size);

// Wrap a caller-provided buffer of `capacity` elements. The buffer must
// outlive the stack and is never grown or freed by the stack — push past
// `capacity` asserts. Use when the worst-case depth is known up front and
// the backing memory comes from somewhere other than malloc (e.g. an arena),
// to avoid a malloc/free pair per use.
void stack_create_mem2(struct stack* stk, size_t initial_size, size_t element_size);
bool stack_reserve_mem2(struct stack* stk, size_t need);

/* Client entries are exactly 16 bytes. The first strict-MEM2 page holds up
 * to 128 entries (the requested initial capacity); later pages hold 1024.
 * Reserve is transactional, including promotion of an existing client queue.
 * Fixed buffers keep their existing representation and capacity. */
void stack_create_client(struct stack* stk, size_t initial_size, size_t element_size);
bool stack_reserve_client(struct stack* stk, size_t need);
size_t stack_storage_bytes(const struct stack* stk);
/* Paged stacks only. The entries of the page holding `index` (< length), its
 * first index and its capacity; O(1) from the neighbouring page (cursor). */
void* stack_paged_page(struct stack* stk, size_t index, size_t* base,
	size_t* capacity);
/* Paged stacks only, at depth <= keep_entries: free whole pages from the end
 * while at least keep_entries of capacity remain. */
void stack_paged_trim(struct stack* stk, size_t keep_entries);
/* The requested bytes of one page of `page_entries` entries (header
 * included) and of a paged stack's owner block (planners, accounting). The
 * page list is linked (no table): growth is one page allocation each. */
size_t stack_paged_page_bytes(size_t page_entries);
size_t stack_paged_owner_bytes(void);

void stack_create_fixed(struct stack* stk, void* buffer, size_t capacity,
						size_t element_size);

void stack_push(struct stack* stk, void* obj);

// Ensure room for `need` elements in total. Returns false (stack unchanged,
// nothing dropped) when the grow fails or the stack is fixed and too small.
bool stack_reserve(struct stack* stk, size_t need);

bool stack_empty(struct stack* stk);

size_t stack_size(struct stack* stk);

void stack_at(struct stack* stk, void* obj, size_t index);

bool stack_pop(struct stack* stk, void* obj);

void stack_clear(struct stack* stk);

void stack_destroy(struct stack* stk);
/* Release owned backing storage with its allocator. Fixed buffers are borrowed. */
void stack_storage_free(struct stack* stk);
#ifdef CAVEWII_SERVER_LOCAL_TEST
/* Refuse any single strict queue allocation above `cap` bytes (0 = off). */
void stack_test_strict_alloc_cap(size_t cap);
/* Strict allocations served while a cap was armed, and the largest. */
void stack_test_strict_alloc_stats(size_t* n, size_t* max);
/* Every strict allocation request since boot (served or refused). */
size_t stack_test_strict_alloc_attempts(void);
#endif

// Count of grow-pushes refused because realloc OOM'd (the push was DROPPED, not
// crashed). 0 in healthy operation; non-zero flags heap exhaustion / a runaway
// producer. Surfaced in the watchdog hang report.
uint32_t stack_oom_drops(void);

#endif
