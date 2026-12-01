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

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "stack.h"
#include "platform/hw_telemetry.h"
#include "platform/mem2.h"
#include "cNBT/nbt_pool.h"
#include <stdio.h>

// OOM-dropped pushes: realloc-grow failures that were refused instead of crashing
// (see stack_push). Non-zero means a stack hit a heap limit and some entries were
// dropped -- for a lighting flood that is a bounded relight gap, never the
// memcpy-through-NULL DSI crash it used to be. Surfaced in the watchdog dump.
static uint32_t s_stack_oom_drops = 0;
uint32_t stack_oom_drops(void) {
	return s_stack_oom_drops;
}

void stack_create(struct stack* stk, size_t inital_size, size_t element_size) {
	assert(stk != NULL && inital_size > 0 && element_size > 0);

	stk->element_size = element_size;
	stk->index = 0;
	stk->length = inital_size;
	stk->data = malloc(stk->length * stk->element_size);
	stk->fixed = false;
	stk->mem2 = false;
	stk->client_paged = false;
	assert(stk->data);
}

/* No change to entry order or contents. Bounded exhaustion is returned to
 * the existing lossless park/repair producer, never an unreported drop. */
#ifdef CAVEWII_SERVER_LOCAL_TEST
/* LIGHT-QUEUE-CARVE-STOP: refuse any single strict queue allocation above
 * `cap` bytes (0 = off), the fragmented-carve model. */
static size_t s_stack_test_alloc_cap;
static size_t s_stack_test_alloc_n, s_stack_test_alloc_max, s_stack_test_alloc_attempts;
size_t stack_test_strict_alloc_attempts(void) { return s_stack_test_alloc_attempts; }
void stack_test_strict_alloc_cap(size_t cap) {
	s_stack_test_alloc_cap = cap;
	s_stack_test_alloc_n = s_stack_test_alloc_max = 0;
}
void stack_test_strict_alloc_stats(size_t* n, size_t* max) {
	*n = s_stack_test_alloc_n;
	*max = s_stack_test_alloc_max;
}
#endif
static void* stack_strict_alloc(size_t bytes) {
#ifdef CAVEWII_SERVER_LOCAL_TEST
	s_stack_test_alloc_attempts++;
	if(s_stack_test_alloc_cap && bytes > s_stack_test_alloc_cap)
		return NULL;
	if(s_stack_test_alloc_cap) {
		s_stack_test_alloc_n++;
		if(bytes > s_stack_test_alloc_max) s_stack_test_alloc_max = bytes;
	}
#endif
	return nbt_pool_alloc(bytes);
}
/* Client-only storage. The small owner and every page live in strict MEM2.
 * A cursor keeps sequential push/pop O(1), including page-boundary crossings;
 * random tape reads may walk pages but never allocate or rearrange entries. */
/* Match the original small initial queues; subsequent pages stay bounded.
 * The first page never expands or moves when another page is appended. */
#define STACK_CLIENT_FIRST_ENTRIES 128u
#define STACK_CLIENT_PAGE_ENTRIES 1024u
#define STACK_CLIENT_ENTRY_BYTES 16u
struct stack_client_page {
	struct stack_client_page *prev, *next;
	size_t capacity;
	uint8_t entries[][STACK_CLIENT_ENTRY_BYTES];
};
struct stack_client_pages {
	struct stack_client_page *first, *last, *cursor;
	size_t cursor_page;
};

static void stack_client_pages_free(struct stack_client_page* page) {
	while(page) {
		struct stack_client_page* next = page->next;
		nbt_pool_free(page, sizeof(*page) + page->capacity * STACK_CLIENT_ENTRY_BYTES);
		page = next;
	}
}

/* Entries per page after the first (client: 1024; fixed-page stacks: theirs). */
static size_t stack_paged_entries(const struct stack* stk) {
	return stk->page_entries ? stk->page_entries : STACK_CLIENT_PAGE_ENTRIES;
}

static bool stack_client_grow(struct stack* stk, size_t need) {
	if(need <= stk->length)
		return true;
	/* Arithmetic bound only, not a frontier/work cap. Allocation decides fit. */
	if(need > SIZE_MAX - (STACK_CLIENT_PAGE_ENTRIES - 1)) {
		HW_MEM2_REFUSAL();
		return false;
	}
	struct stack_client_pages* pages = stk->data;
	bool new_owner = pages == NULL;
	if(new_owner) {
		pages = stack_strict_alloc(sizeof(*pages));
		if(!pages) {
			HW_MEM2_REFUSAL();
			return false;
		}
		*pages = (struct stack_client_pages){0};
	}
	struct stack_client_page *first = NULL, *last = NULL;
	size_t capacity = stk->length;
	while(capacity < need) {
		/* Keep 16-entry edit and 128-entry flood starts at their old payload.
		 * A released queue can restart smaller on its first seed. */
		size_t entries = capacity || stk->page_entries ? stack_paged_entries(stk)
			: (need < STACK_CLIENT_FIRST_ENTRIES ? need : STACK_CLIENT_FIRST_ENTRIES);
		struct stack_client_page* page = stack_strict_alloc(sizeof(*page)
			+ entries * STACK_CLIENT_ENTRY_BYTES);
		if(!page) {
			stack_client_pages_free(first);
			if(new_owner) nbt_pool_free(pages, sizeof(*pages));
			HW_MEM2_REFUSAL();
			return false;
		}
		page->capacity = entries;
		page->prev = last;
		page->next = NULL;
		if(last) last->next = page;
		else first = page;
		last = page;
		capacity += entries;
	}
	/* Publish only after every required page has been obtained. */
	first->prev = pages->last;
	if(pages->last) pages->last->next = first;
	else pages->first = first;
	pages->last = last;
	stk->data = pages;
	stk->length = capacity;
	return true;
}

static void* stack_entry(struct stack* stk, size_t index) {
	if(!stk->client_paged)
		return (uint8_t*)stk->data + index * stk->element_size;
	struct stack_client_pages* pages = stk->data;
	size_t first_capacity = pages->first->capacity;
	const size_t per = stack_paged_entries(stk);
	size_t page = index < first_capacity ? 0
		: 1 + (index - first_capacity) / per;
	size_t offset = index < first_capacity ? index
		: (index - first_capacity) % per;
	if(!pages->cursor) {
		pages->cursor = pages->first;
		pages->cursor_page = 0;
	}
	while(pages->cursor_page < page) {
		pages->cursor = pages->cursor->next;
		pages->cursor_page++;
	}
	while(pages->cursor_page > page) {
		pages->cursor = pages->cursor->prev;
		pages->cursor_page--;
	}
	return pages->cursor->entries[offset];
}

void* stack_paged_page(struct stack* stk, size_t index, size_t* base,
	size_t* capacity) {
	assert(stk->client_paged && stk->data && index < stk->length);
	(void)stack_entry(stk, index); /* moves the cursor to that page */
	const struct stack_client_pages* pages = stk->data;
	*base = pages->cursor_page ? pages->first->capacity
		+ (pages->cursor_page - 1) * stack_paged_entries(stk) : 0;
	*capacity = pages->cursor->capacity;
	return pages->cursor->entries[0];
}

size_t stack_paged_page_bytes(size_t page_entries) {
	return sizeof(struct stack_client_page) + page_entries * STACK_CLIENT_ENTRY_BYTES;
}
size_t stack_paged_owner_bytes(void) {
	return sizeof(struct stack_client_pages);
}

void stack_paged_trim(struct stack* stk, size_t keep_entries) {
	assert(stk->client_paged && stk->index <= keep_entries);
	struct stack_client_pages* pages = stk->data;
	if(!pages)
		return;
	while(pages->last && stk->length - pages->last->capacity >= keep_entries) {
		struct stack_client_page* last = pages->last;
		pages->last = last->prev;
		if(pages->last) pages->last->next = NULL;
		else pages->first = NULL;
		stk->length -= last->capacity;
		nbt_pool_free(last, sizeof(*last) + last->capacity * STACK_CLIENT_ENTRY_BYTES);
	}
	pages->cursor = pages->first;
	pages->cursor_page = 0;
	if(!pages->first) {
		nbt_pool_free(pages, sizeof(*pages));
		stk->data = NULL;
		stk->length = 0;
	}
}

void stack_create_client(struct stack* stk, size_t initial_size, size_t element_size) {
	assert(stk && element_size == STACK_CLIENT_ENTRY_BYTES);
	*stk = (struct stack){.element_size = element_size, .mem2 = true,
		.client_paged = true};
	(void)stack_client_grow(stk, initial_size);
}

bool stack_reserve_client(struct stack* stk, size_t need) {
	if(stk->client_paged) return stack_client_grow(stk, need);
	if(stk->fixed) return stack_reserve_mem2(stk, need);
	assert(stk->element_size == STACK_CLIENT_ENTRY_BYTES);
	struct stack paged = {.element_size = stk->element_size, .mem2 = true,
		.client_paged = true};
	if(!stack_client_grow(&paged, need > stk->length ? need : stk->length))
		return false;
	for(size_t i = 0; i < stk->index; i++)
		memcpy(stack_entry(&paged, i), stack_entry(stk, i), stk->element_size);
	paged.index = stk->index;
	stack_storage_free(stk);
	*stk = paged;
	return true;
}

size_t stack_storage_bytes(const struct stack* stk) {
	if(!stk->data) return 0;
	if(stk->client_paged) {
		const struct stack_client_pages* pages = stk->data;
		size_t count = 1 + (stk->length - pages->first->capacity)
			/ stack_paged_entries(stk);
		return sizeof(*pages) + count * sizeof(struct stack_client_page)
			+ stk->length * STACK_CLIENT_ENTRY_BYTES;
	}
	return stk->length * stk->element_size;
}

void stack_storage_free(struct stack* stk) {
	if(stk->fixed) return;
	if(stk->client_paged) {
		struct stack_client_pages* pages = stk->data;
		if(pages) {
			stack_client_pages_free(pages->first);
			nbt_pool_free(pages, sizeof(*pages));
		}
		stk->data = NULL;
		stk->length = stk->index = 0;
		return;
	}
	if(stk->mem2) { nbt_pool_free(stk->data, stk->length * stk->element_size); return; }
	free(stk->data);
}
bool stack_reserve_mem2(struct stack* stk, size_t need) {
	if(stk->fixed) {
		if(stk->data && need <= stk->length) return true;
		HW_MEM2_REFUSAL();
		fprintf(stderr, "[light] fixed queue promotion refused (%zu entries)\n", need);
		return false;
	}
	if(stk->mem2) return stack_reserve(stk, need);
	/* Use the physical carve ceiling, not a smaller simulation cap. */
	const size_t limit = MEM2_HEAP_SIZE;
	if(!stk->element_size || need > limit / stk->element_size) {
		HW_MEM2_REFUSAL();
		fprintf(stderr, "[light] strict promotion bound refused (%zu entries)\n", need);
		return false;
	}
	size_t capacity = need > stk->length ? need : stk->length;
	if(capacity > limit / stk->element_size) {
		HW_MEM2_REFUSAL();
		fprintf(stderr, "[light] strict promotion capacity refused (%zu entries)\n", capacity);
		return false;
	}
	void* data = stack_strict_alloc(capacity * stk->element_size);
	if(!data) {
		HW_MEM2_REFUSAL();
		fprintf(stderr, "[light] strict MEM2 queue promotion refused; no heap fallback\n");
		return false;
	}
	if(stk->index) memcpy(data, stk->data, stk->index * stk->element_size);
	free(stk->data);
	stk->data = data; stk->length = capacity; stk->mem2 = true;
	return true;
}
void stack_create_mem2(struct stack* stk, size_t initial_size, size_t element_size) {
	*stk = (struct stack){.element_size = element_size, .mem2 = true};
	(void)stack_reserve(stk, initial_size);
}

void stack_create_fixed(struct stack* stk, void* buffer, size_t capacity,
						size_t element_size) {
	assert(stk != NULL && buffer != NULL && capacity > 0 && element_size > 0);

	stk->element_size = element_size;
	stk->index = 0;
	stk->length = capacity;
	stk->data = buffer;
	stk->fixed = true;
	stk->mem2 = false;
	stk->client_paged = false;
}

void stack_push(struct stack* stk, void* obj) {
	assert(stk != NULL && obj != NULL);

	// Grow when full, OR when data is NULL (a malloc-failed stack_create -- its
	// assert is a NDEBUG no-op, so we must self-heal here rather than memcpy to NULL).
	if(stk->index >= stk->length || stk->data == NULL) {
		assert(!stk->fixed);
		if(!stack_reserve(stk, stk->index + 1)) {
			s_stack_oom_drops++;
			return;
		}
	}

	memcpy(stack_entry(stk, stk->index++), obj,
		   stk->element_size);
}

/* Grow the backing store so it holds at least `need` elements. Unlike
 * stack_push, a failure is REPORTED (false) and nothing is lost: the stack is
 * unchanged. A lossless producer (the G9 server light drain) reserves before
 * it pops, so its pushes can never be dropped. A fixed stack never grows. */
bool stack_reserve(struct stack* stk, size_t need) {
	assert(stk != NULL);
	if(stk->client_paged) return stack_client_grow(stk, need);
	if(need <= stk->length && stk->data != NULL)
		return true;
	if(stk->fixed)
		return false;
	if(stk->mem2) {
		/* Use the physical carve ceiling, not a smaller simulation cap. */
		const size_t limit = MEM2_HEAP_SIZE;
		if(!stk->element_size || need > limit / stk->element_size) {
			HW_MEM2_REFUSAL();
			fprintf(stderr, "[light] strict queue bound refused (%zu entries)\n", need);
			return false;
		}
		size_t capacity = stk->length ? stk->length : 16;
		while(capacity < need) capacity *= 2;
		if(capacity > limit / stk->element_size) {
			HW_MEM2_REFUSAL();
			fprintf(stderr, "[light] strict queue capacity bound refused (%zu entries)\n", capacity);
			return false;
		}
		size_t bytes = capacity * stk->element_size;
		void* data = stack_strict_alloc(capacity * stk->element_size);
		if(!data) {
			HW_MEM2_REFUSAL();
			fprintf(stderr, "[light] strict MEM2 queue grow refused (%zu bytes); no heap fallback\n", bytes);
			return false;
		}
		if(stk->index) memcpy(data, stk->data, stk->index * stk->element_size);
		stack_storage_free(stk);
		stk->data = data; stk->length = capacity;
		return true;
	}
	size_t new_length = stk->length > 0 ? stk->length : 16;
	while(new_length < need)
		new_length *= 2;
	void* nd = realloc(stk->data, new_length * stk->element_size);
	if(!nd)
		return false;
	stk->data = nd;
	stk->length = new_length;
	return true;
}

bool stack_empty(struct stack* stk) {
	assert(stk != NULL);

	return stk->index == 0;
}

size_t stack_size(struct stack* stk) {
	assert(stk != NULL);

	return stk->index;
}

void stack_at(struct stack* stk, void* obj, size_t index) {
	assert(stk != NULL && obj != NULL);

	if(index < stk->index)
		memcpy(obj, stack_entry(stk, index),
			   stk->element_size);
}

bool stack_pop(struct stack* stk, void* obj) {
	assert(stk != NULL && obj != NULL);

	if(stack_empty(stk))
		return false;

	memcpy(obj, stack_entry(stk, --stk->index),
		   stk->element_size);

	/*if(stk->index * 4 <= stk->length) {
		stk->length /= 2;
		stk->data = realloc(stk->data, stk->length * stk->element_size);
		assert(stk->data);
	}*/

	return true;
}

void stack_clear(struct stack* stk) {
	assert(stk != NULL);

	stk->index = 0;
	if(stk->client_paged && stk->data) {
		struct stack_client_pages* pages = stk->data;
		pages->cursor = pages->first;
		pages->cursor_page = 0;
	}
}

void stack_destroy(struct stack* stk) {
	assert(stk != NULL);

	// Fixed stacks borrow their buffer from the caller (arena/static) — the
	// owner frees it, not us.
	if(!stk->fixed && stk->data)
		stack_storage_free(stk);
}
