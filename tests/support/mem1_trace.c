/* GPL-3.0-or-later. Native-only --wrap allocator census. Fixed storage avoids
 * recursion and makes tracker overflow an explicit failure, never lost data.
 * Caller addresses are resolved with addr2line against the exact executable.
 * MEM2's PC malloc calls remain visible as separate callsites, not MEM1. */
#include "mem1_trace.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#endif

#define SLOTS (1u << 19)
#define SITES 8192u
#define DEAD ((void*)(uintptr_t)1)
static struct { void* ptr; size_t size; unsigned site; } live[SLOTS];
static struct { void* pc; size_t bytes, count; } sites[SITES];
static unsigned nsites, mutex;
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
static void lock(void) {
	while(__atomic_exchange_n(&mutex, 1, __ATOMIC_ACQUIRE)) {
#ifdef _WIN32
		Sleep(0);
#else
		sched_yield();
#endif
	}
}
static void unlock(void) { __atomic_store_n(&mutex, 0, __ATOMIC_RELEASE); }
static unsigned slot(void* ptr, int inserting) {
	unsigned at = ((uintptr_t)ptr >> 4) % SLOTS, dead = SLOTS;
	for(unsigned i = 0; i < SLOTS; ++i, at = (at + 1) % SLOTS) {
		if(live[at].ptr == ptr) return at;
		if(live[at].ptr == DEAD && dead == SLOTS) dead = at;
		if(!live[at].ptr) return inserting && dead != SLOTS ? dead : at;
	}
	if(inserting && dead != SLOTS) return dead;
	fputs("mem1_trace pointer table full\n", stderr); abort();
}
static void remove_live(void* ptr) {
	if(!ptr) return;
	unsigned at = slot(ptr, 0);
	if(live[at].ptr != ptr) return; /* DLL-owned/unwrapped allocator */
	sites[live[at].site].bytes -= live[at].size;
	sites[live[at].site].count--;
	live[at].ptr = DEAD;
}
static void add_live(void* ptr, size_t size, void* pc) {
	if(!ptr) return;
	unsigned site = 0;
	while(site < nsites && sites[site].pc != pc) ++site;
	if(site == nsites) {
		if(nsites == SITES) { fputs("mem1_trace site table full\n", stderr); abort(); }
		sites[nsites++].pc = pc;
	}
	unsigned at = slot(ptr, 1);
	live[at].ptr = ptr; live[at].size = size; live[at].site = site;
	sites[site].bytes += size; sites[site].count++;
}
void* __wrap_malloc(size_t size) {
	lock(); void* p = __real_malloc(size);
	add_live(p, size, __builtin_return_address(0)); unlock(); return p;
}
void* __wrap_calloc(size_t n, size_t size) {
	lock(); void* p = __real_calloc(n, size);
	add_live(p, n * size, __builtin_return_address(0)); unlock(); return p;
}
void* __wrap_realloc(void* old, size_t size) {
	lock();
	/* Save the table position before realloc invalidates old. Failure leaves
	 * the original ownership record intact, including realloc(NULL, ...). */
	unsigned at = old ? slot(old, 0) : SLOTS;
	void* p = __real_realloc(old, size);
	if(p || !size) {
		if(at != SLOTS && live[at].ptr == old) {
			sites[live[at].site].bytes -= live[at].size;
			sites[live[at].site].count--; live[at].ptr = DEAD;
		}
		add_live(p, size, __builtin_return_address(0));
	}
	unlock(); return p;
}
void __wrap_free(void* p) {
	lock(); remove_live(p); __real_free(p); unlock();
}
void mem1_trace_sample(unsigned chunks) {
	lock();
	printf("MEMSAMPLE,%u\n", chunks);
	uintptr_t runtime_base = 0;
#ifdef _WIN32
	/* PE's mapped ImageBase may itself be relocated. Record the actual
	 * module base; the decoder reads the preferred base from the disk PE. */
	runtime_base = (uintptr_t)GetModuleHandleA(NULL);
#endif
	printf("MEMBASE,%llx\n", (unsigned long long)runtime_base);
	for(unsigned i = 0; i < nsites; ++i)
		if(sites[i].count)
			printf("MEMTRACE,%u,%llx,%zu,%zu\n", chunks,
				(unsigned long long)(uintptr_t)sites[i].pc,
				sites[i].bytes, sites[i].count);
	fflush(stdout); unlock();
}
