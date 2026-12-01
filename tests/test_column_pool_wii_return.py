"""Compile the literal production batch-return helper with the libogc host ABI.
No copied implementation: edits to mem2.c are compiled into this focused test.
This checks allocator semantics, never Broadway timing or hardware acceptance.
"""
import pathlib
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
source = (ROOT / "source/platform/mem2.c").read_text()
start = source.index("static bool mem2_pool_heap_return(")
end = source.index("\nstatic void mem2_pool_note_slab(", start)
helper = source[start:end]
# The allocator diagnostics also depend on the first-refusal latch and heap walk.
failure_state = source[source.index("static struct mem2_first_failure s_first_failure;"):
                       source.index("// Session diagnostics")]
failure_helpers = source[source.index("static bool mem2_carve_walk_free_locked("):
                         source.index("bool mem2_carve_largest_allocatable_bytes(")]
# C15 snapshot has its own actual-function fixture; this return-path test
# leaves diagnostics dormant and retains the unchanged first-failure helper.
lo = failure_helpers.index("/* Two retained records:")
hi = failure_helpers.index("static void mem2_first_failure_locked(", lo)
failure_helpers = failure_helpers[:lo] + failure_helpers[hi:]
diag = source[source.index("enum { MEM2_DIAG_IDLE"):source.index("// The audio PCM region:")]
# Host-width sentinel layout is the sole ABI adaptation of the real validator.
diag = diag.replace("(heap_block*)&mem2_heap.start, (heap_block*)&mem2_heap.final",
                    "__lwp_heap_head(&mem2_heap), __lwp_heap_tail(&mem2_heap)")
diag = diag.replace("__lwp_heap_free(&mem2_heap, p)", "test_free(p)")
prelude = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "platform/mem2.h"
#include "support/libogc_heap/host.h"
#include "platform/wii/mem2_heap_validate.h"
static uint8_t arena[8u<<20] __attribute__((aligned(32)));
static heap_cntrl mem2_heap;
static bool mem2_ready = true;
static uint8_t* mem2_base = arena;
static size_t mem2_carve_size = sizeof arena;
static unsigned free_calls, carve_calls, fail_carve, fail_free, integrity_events;
static bool corrupt_carve, corrupt_free;
static char last_event[128];
static uint64_t gettime(void) { static uint64_t t; return ++t; }
static uint64_t ticks_to_microsecs(uint64_t t) { return t; }
static void mem2_memdiag_failure_locked(size_t bytes, uint32_t op) {
    (void)bytes; (void)op; assert(!"inactive telemetry ran a snapshot");
}
static uintptr_t LWP_GetSelf(void) { return 1; }
static bool hw_telemetry_emit_watchdog_start(const char* line) {
    integrity_events++; snprintf(last_event, sizeof last_event, "%s", line);
    return true;
}
static bool test_free(void* p) {
    if(++free_calls == fail_free) {
        if(corrupt_free) mem2_heap.final->front_flag = 0;
        return false;
    }
    return __lwp_heap_free(&mem2_heap, p);
}
"""
body = r"""
static void reset(void) {
    memset(&mem2_heap, 0, sizeof mem2_heap);
    assert(__lwp_heap_init(&mem2_heap, arena, sizeof arena, 32));
    free_calls = carve_calls = fail_carve = fail_free = integrity_events = 0;
    corrupt_carve = corrupt_free = false;
    s_diag_bad = s_diag_bad_addr = s_diag_reported = 0; last_event[0] = 0;
}
static void* carve(size_t bytes, void* ctx) {
    (void)ctx;
    if(++carve_calls == fail_carve) {
        if(corrupt_carve) mem2_heap.final->front_flag = 0;
        return NULL;
    }
    return mem2_diag_allocate_locked(bytes, MEM2_DIAG_POOL);
}
static void unchanged(const void* block, unsigned byte) {
    for(unsigned j = 0; j < 1024; j++) assert(((const uint8_t*)block)[j] == byte);
}
static void batch_tests(void) {
    reset();
    void* blocks[4]; void* pins[4];
    for(unsigned k = 0; k < 4; k++) {
        blocks[k] = carve(659712u, NULL); pins[k] = carve(1024u, NULL);
        assert(blocks[k] && pins[k]); memset(pins[k], 32+k, 1024);
    }
    assert(mem2_diag_validate_locked());
    void* saved = blocks[3];
    blocks[3] = blocks[0];
    assert(!mem2_pool_heap_return(blocks, 4, NULL) && !free_calls);
    blocks[3] = saved;
    assert(!mem2_pool_heap_return(blocks, 0, NULL) && !free_calls);
    assert(!mem2_pool_heap_return(blocks, 5, NULL) && !free_calls);
    u32 offset = ((u32*)blocks[3])[-1];
    ((u32*)blocks[3])[-1] = UINT32_MAX;
    assert(!mem2_pool_heap_return(blocks, 4, NULL) && !free_calls);
    ((u32*)blocks[3])[-1] = offset;
    /* A forged interior aligned address cannot pass physical membership. */
    blocks[3] = (uint8_t*)saved + 64;
    ((u32*)blocks[3])[-1] = 0;
    assert(!mem2_pool_heap_return(blocks, 4, NULL) && !free_calls);
    ((u32*)blocks[3])[-1] = offset + 64;
    assert(!mem2_pool_heap_return(blocks, 4, NULL) && !free_calls);
    blocks[3] = saved;
    assert(mem2_pool_heap_return(blocks, 4, NULL) && free_calls == 4);
    assert(mem2_diag_validate_locked());
    for(unsigned k = 0; k < 4; k++) {
        unchanged(pins[k], 32+k); assert(__lwp_heap_free(&mem2_heap, pins[k]));
    }
    heap_iblock info; assert(!__lwp_heap_getinfo(&mem2_heap, &info));
    assert(info.free_blocks == 1 && info.used_blocks == 1);
    /* Already-freed segment: refuse before returning any still-live member. */
    reset();
    for(unsigned k = 0; k < 4; k++) { blocks[k] = carve(659712u, NULL); assert(blocks[k]); }
    assert(__lwp_heap_free(&mem2_heap, blocks[2]));
    assert(!mem2_pool_heap_return(blocks, 4, NULL) && !free_calls);
    assert(__lwp_heap_free(&mem2_heap, blocks[0]));
    assert(__lwp_heap_free(&mem2_heap, blocks[1]));
    assert(__lwp_heap_free(&mem2_heap, blocks[3]));
    assert(mem2_diag_validate_locked());
}
static void rollback_tests(void) {
    for(unsigned fail = 1; fail <= 4; fail++) {
        reset();
        struct mem2_pool p;
        mem2_pool_init_column(&p, 256, 82176, 82432, 9, carve, mem2_pool_heap_return, NULL);
        assert(mem2_pool_grow(&p));
        void* live = mem2_pool_take_lowest(&p); memset(live, 91, 1024);
        struct mem2_pool before = p;
        fail_carve = carve_calls + fail;
        assert(!mem2_pool_grow(&p));
        assert(!memcmp(&before, &p, sizeof p) && free_calls == fail-1);
        unchanged(live, 91); assert(mem2_diag_validate_locked());
        assert(mem2_pool_release(&p, live));
        assert(mem2_pool_return_slab(&p, 0, 0));
        heap_iblock info; assert(!__lwp_heap_getinfo(&mem2_heap, &info));
        assert(info.free_blocks == 1 && info.used_blocks == 1);
    }
}
static void reported_degraded(void) {
    assert(mem2_diag_bad());
    mem2_diag_emit_bad(); mem2_diag_emit_bad();
    assert(integrity_events == 1 && strstr(last_event, "\"event\":\"mem2_integrity\""));
    char expected[64];
    snprintf(expected, sizeof expected, "\"bad\":%u,\"addr\":%u", s_diag_bad, s_diag_bad_addr);
    assert(strstr(last_event, expected));
    assert(!mem2_diag_allocate_locked(1024, MEM2_DIAG_POOL));
}
static void corrupt_rollback_tests(void) {
    for(unsigned fail = 2; fail <= 4; fail++) {
        reset();
        struct mem2_pool p;
        mem2_pool_init_column(&p, 256, 82176, 82432, 9, carve, mem2_pool_heap_return, NULL);
        assert(mem2_pool_grow(&p));
        void* live = mem2_pool_take_lowest(&p); memset(live, 91, 82176);
        struct mem2_pool before = p;
        fail_carve = carve_calls + fail; corrupt_carve = true;
        assert(!mem2_pool_grow(&p));
        assert(!memcmp(&before, &p, sizeof p) && !free_calls);
        assert(s_diag_bad == MEM2_HEAP_FINAL_TAG);
        assert(s_diag_bad_addr == (uint32_t)(uintptr_t)mem2_heap.final);
        for(unsigned j = 0; j < 82176; j++) assert(((uint8_t*)live)[j] == 91);
        reported_degraded();
    }
    puts("PASS: corrupt-heap rollback2..4: no abort, mem2_integrity reported once, prior pool and live bytes intact");
}
static void post_preflight_tests(void) {
    for(unsigned corrupt = 0; corrupt <= 1; corrupt++) {
        for(unsigned fail = 1; fail <= 4; fail++) {
            reset();
            struct mem2_pool p;
            mem2_pool_init_column(&p, 256, 82176, 82432, 9, carve, mem2_pool_heap_return, NULL);
            assert(mem2_pool_grow(&p));
            void* live = mem2_pool_take_lowest(&p); memset(live, 91, 82176);
            assert(mem2_pool_grow(&p));
            struct mem2_pool before = p;
            fail_free = fail; corrupt_free = corrupt;
            assert(!mem2_pool_return_slab(&p, 1, 0));
            assert(!memcmp(&before, &p, sizeof p) && free_calls == fail);
            assert(s_diag_bad == (corrupt ? MEM2_HEAP_FINAL_TAG : MEM2_HEAP_CONTROL));
            for(unsigned j = 0; j < 82176; j++) assert(((uint8_t*)live)[j] == 91);
            reported_degraded();
            assert(!mem2_pool_return_slab(&p, 1, 0) && free_calls == fail);
        }
    }
    puts("PASS: post-preflight free refusal1..4: no abort, mem2_integrity, prior pool retained, further heap use refused");
}
int main(void) {
    batch_tests(); rollback_tests();
    puts("RUN: corrupt-heap rollback after partial grow (actual final-tag corruption)"); fflush(stdout);
    corrupt_rollback_tests(); post_preflight_tests();
    puts("PASS: literal Wii batch return + libogc host ABI, preflight refusal/physical membership/coalescing, rollback1..4, pinned bytes unchanged");
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix="s3mem-return-") as td:
    td = pathlib.Path(td)
    c = td / "return.c"
    exe = td / "return.exe"
    c.write_text(prelude + failure_state + diag + failure_helpers + helper + body)
    cc = shutil.which("gcc")
    assert cc, "gcc required for literal production-helper test"
    subprocess.run([cc, "-std=gnu99", "-O2", "-UNDEBUG", "-fno-strict-aliasing",
                    "-Wno-pointer-to-int-cast", "-I" + str(ROOT / "source"),
                    "-I" + str(ROOT / "tests"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
