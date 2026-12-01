/* Storage only: Wii never falls back to the libc heap. PC emulates the
 * separate MEM2 allocator with aligned storage, outside the general-heap
 * malloc/calloc/realloc census. No engine linkage for focused cNBT tests. */
#ifndef NBT_POOL_H
#define NBT_POOL_H
#include <stdlib.h>
#include "../platform/hw_telemetry.h"
#ifdef PLATFORM_WII
#include "../platform/mem2.h"
#define nbt_pool_alloc(n) mem2_alloc_strict_tagged(n, MEM2_T_NBT)
#define nbt_pool_free(p, n) mem2_free_sized(p, n)
#elif defined(_WIN32)
#include <malloc.h>
#define nbt_pool_alloc(n) _aligned_malloc(n, 32)
#define nbt_pool_free(p, n) _aligned_free(p)
#else
/* POSIX declaration is hidden by strict C99 feature-test modes. */
extern int posix_memalign(void**, size_t, size_t);
static inline void* nbt_pool_alloc(size_t n) {
    void* p = NULL;
    return posix_memalign(&p, 32, n) ? NULL : p;
}
#define nbt_pool_free(p, n) free(p)
#endif
#endif
