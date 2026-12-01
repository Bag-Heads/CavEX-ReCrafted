/* Deterministic fragmented strict-pool model: periodic B9 samples, not a
 * replay of the allocation-time Wii heap. Only allocator calls are wrapped;
 * all stack and lighting operations execute production code. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stack.h"

struct entry { int32_t x, y, z; uint32_t forced; };
static size_t hole = 113888, free_bytes = 4510u * 1024u;
static size_t refused, refused_bytes, largest_request, live_bytes;
static unsigned fail_after;
struct owner { void* p; size_t n; };
static struct owner owners[1024];
#ifdef _WIN32
void* __real__aligned_malloc(size_t, size_t);
void __real__aligned_free(void*);
void* __wrap__aligned_malloc(size_t n, size_t align) {
    if(n > largest_request) largest_request = n;
    if(n > hole || n > free_bytes || (fail_after && --fail_after == 0)) {
        refused++; refused_bytes = n; return NULL;
    }
    void* p = __real__aligned_malloc(n, align);
    assert(p);
    size_t i = 0;
    while(i < 1024 && owners[i].p) i++;
    assert(i < 1024);
    owners[i] = (struct owner){p, n};
    free_bytes -= n; live_bytes += n;
    return p;
}
void __wrap__aligned_free(void* p) {
    if(!p) return;
    size_t i = 0;
    while(i < 1024 && owners[i].p != p) i++;
    assert(i < 1024);
    free_bytes += owners[i].n; live_bytes -= owners[i].n;
    owners[i] = (struct owner){0};
    __real__aligned_free(p);
}
void* (*__wrap___imp__aligned_malloc)(size_t, size_t) = __wrap__aligned_malloc;
void (*__wrap___imp__aligned_free)(void*) = __wrap__aligned_free;

#else
int __real_posix_memalign(void**, size_t, size_t);
void __real_free(void*);
int __wrap_posix_memalign(void** out, size_t align, size_t n) {
	if(n > largest_request) largest_request = n;
	if(n > hole || n > free_bytes || (fail_after && --fail_after == 0)) {
		refused++; refused_bytes = n; return 12;
	}
	int rc = __real_posix_memalign(out, align, n);
	assert(!rc);
	size_t i = 0;
	while(i < 1024 && owners[i].p) i++;
	assert(i < 1024);
	owners[i] = (struct owner){*out, n};
	free_bytes -= n; live_bytes += n;
	return 0;
}
void __wrap_free(void* p) {
	if(!p) return;
	for(size_t i = 0; i < 1024; i++) if(owners[i].p == p) {
		free_bytes += owners[i].n; live_bytes -= owners[i].n;
		owners[i] = (struct owner){0}; break;
	}
	__real_free(p);
}
#endif
static inline struct entry value(size_t i) {
    return (struct entry){(int32_t)i, (int32_t)(i % 128), -(int32_t)i, (uint32_t)(i % 2)};
}
static uint64_t hash_entry(uint64_t h, const struct entry* e) {
    const unsigned char* p = (const unsigned char*)e;
    for(size_t i = 0; i < sizeof *e; i++) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}
