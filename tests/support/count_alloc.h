#ifndef TEST_COUNT_ALLOC_H
#define TEST_COUNT_ALLOC_H

/*
	Counting allocator for a test target (ARMOUR-PEAK,
	tests/test_armour_outline_peak.c).

	Force-included into every source of the target (CMake: -include), so each
	malloc / calloc / realloc / free the engine code and LodePNG make goes to
	the test's cw_count_* functions, which track live and peak bytes. The C
	library's own functions stay declared: a source that #undefs the names
	(parson.c does) simply keeps using the real allocator, uncounted, for
	both its allocations and its frees.
*/

#include <stddef.h>
#include <stdlib.h>

void* cw_count_malloc(size_t n);
void* cw_count_calloc(size_t count, size_t size);
void* cw_count_realloc(void* ptr, size_t n);
void cw_count_free(void* ptr);

#define malloc cw_count_malloc
#define calloc cw_count_calloc
#define realloc cw_count_realloc
#define free cw_count_free

#endif
