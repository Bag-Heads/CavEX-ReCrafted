/* Host-only link wrappers: strict storage must never enter libc free/realloc,
 * and libc storage must never enter the strict allocator's release. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#endif

static void* owned[16384];
static size_t owned_sizes[16384];
static unsigned char held;
unsigned mem2_guard_fail_next;
unsigned mem2_guard_refused;
size_t mem2_guard_largest = (size_t)-1;
size_t mem2_guard_retained;
static void lock(void) { while(__atomic_test_and_set(&held, __ATOMIC_ACQUIRE)) {} }
static void unlock(void) { __atomic_clear(&held, __ATOMIC_RELEASE); }
static size_t find(void* p) {
    for(size_t i = 0; i < sizeof owned / sizeof *owned; i++) if(owned[i] == p) return i;
    return sizeof owned / sizeof *owned;
}
static void wrong(const char* what) {
    fprintf(stderr, "MEM2_OWNER_GUARD: %s\n", what);
    fflush(stderr);
    /* Avoid Windows crash dialogs while retaining a deterministic failure. */
    _Exit(86);
}
static void remember(void* p, size_t n) {
    if(!p) return;
    lock(); size_t i = find(NULL); assert(i < sizeof owned / sizeof *owned);
    owned[i] = p; owned_sizes[i] = n; mem2_guard_retained += n; unlock();
}
void __real_free(void*);
void* __real_realloc(void*, size_t);
void __wrap_free(void* p) {
    if(p) { lock(); int found = find(p) < sizeof owned / sizeof *owned; unlock();
        if(found) wrong("strict MEM2 block passed to libc free"); }
    __real_free(p);
}
void* __wrap_realloc(void* p, size_t n) {
    if(p) { lock(); int found = find(p) < sizeof owned / sizeof *owned; unlock();
        if(found) wrong("strict MEM2 block passed to libc realloc"); }
    return __real_realloc(p, n);
}
static void forget(void* p) {
    if(!p) return;
    lock(); size_t i = find(p);
    if(i == sizeof owned / sizeof *owned) { unlock(); wrong("libc block passed to MEM2 free"); }
    mem2_guard_retained -= owned_sizes[i]; owned_sizes[i] = 0;
    owned[i] = NULL; unlock();
}
#ifdef _WIN32
void* __real__aligned_malloc(size_t, size_t);
void __real__aligned_free(void*);
void* __wrap__aligned_malloc(size_t n, size_t a) {
    if(n > mem2_guard_largest || (mem2_guard_fail_next && --mem2_guard_fail_next == 0)) {
        mem2_guard_refused++; return NULL;
    }
    void* p = __real__aligned_malloc(n, a); remember(p, n); return p;
}
void __wrap__aligned_free(void* p) { forget(p); __real__aligned_free(p); }
void* (*__wrap___imp__aligned_malloc)(size_t, size_t) = __wrap__aligned_malloc;
void (*__wrap___imp__aligned_free)(void*) = __wrap__aligned_free;
#else
int __real_posix_memalign(void**, size_t, size_t);
int __wrap_posix_memalign(void** p, size_t a, size_t n) {
    if(mem2_guard_fail_next && --mem2_guard_fail_next == 0) {
        mem2_guard_refused++; *p = NULL; return 12;
    }
    int result = __real_posix_memalign(p, a, n);
    if(!result) remember(*p, n);
    return result;
}
/* POSIX has no separate aligned_free; nbt_pool_free calls this wrapper via
 * --wrap=free only in a guarded test, using the tagged owner explicitly. */
void mem2_guard_release(void* p) { forget(p); __real_free(p); }
#endif
