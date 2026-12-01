"""Execute the actual Wii diagnostic/allocator helpers against libogc's host heap.
No hardware timing claim. Dormant runs compare complete heap and address traces.
"""
import argparse
import ast
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser()
ap.add_argument('--cc', required=True)
ap.add_argument('--red', choices=('failure', 'low_water', 'tenant'))
args = ap.parse_args()
src = (ROOT / 'source/platform/mem2.c').read_text()
fixture = ast.parse((ROOT / 'tests/test_column_pool_wii_return.py').read_text())
prelude = next(ast.literal_eval(n.value) for n in fixture.body
               if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id == 'prelude' for t in n.targets))
start = prelude.index('static void mem2_memdiag_failure_locked(')
end = prelude.index('static uintptr_t LWP_GetSelf', start)
prelude = prelude[:start] + prelude[end:]
prelude = prelude.replace('static uint64_t gettime(void) { static uint64_t t; return ++t; }',
    'static uint64_t clock_us; static uint64_t gettime(void) { return clock_us++; }\n'
    'static uint64_t ticks_to_millisecs(uint64_t t) { return t / 1000; }')
prelude += r'''
#include <limits.h> /* UINT_MAX in the copied mem2.c code; glibc has no transitive include */
#include "platform/hw_tel_diag.h"
static struct mem2_pool s_pool_far, s_pool_view, s_pool_column;
static unsigned depth, emitted, formatted;
static bool refuse, staged;
static struct memdiag_carve received;
static void mem2_lock(void) { assert(!depth++); }
static void mem2_unlock(void) { assert(depth-- == 1); }
size_t hw_telemetry_format_carve_extents(char* dst, size_t n, const struct memdiag_carve* s) {
    assert(!depth); formatted++; received = *s;
    return snprintf(dst, n, "{\"event\":\"carve_extents\",\"v\":1}");
}
bool hw_telemetry_diag_pending(enum hw_tel_diag_kind kind) { assert(kind == HW_DIAG_CARVE); return staged; }
bool hw_telemetry_diag_stage(enum hw_tel_diag_kind kind, const char* s) {
    assert(kind == HW_DIAG_CARVE); (void)s; assert(!depth); emitted++;
    if(refuse) return false;
    staged = true; return true;
}
'''
state = src[src.index('static struct mem2_first_failure s_first_failure;'):src.index('// Session diagnostics')]
diag = src[src.index('enum { MEM2_DIAG_IDLE'):src.index('// The audio PCM region:')]
diag = diag.replace('(heap_block*)&mem2_heap.start, (heap_block*)&mem2_heap.final',
                    '__lwp_heap_head(&mem2_heap), __lwp_heap_tail(&mem2_heap)')
if args.red == 'failure':
    diag = diag.replace('\tif(!p && __atomic_load_n(&s_memdiag_active, __ATOMIC_RELAXED))\n'
                        '\t\tmem2_memdiag_failure_locked(bytes, op);\n', '')
helpers = src[src.index('static bool mem2_carve_walk_free_locked('):src.index('// Derived from the primitive above')]
if args.red == 'low_water':
    start = helpers.index('\tif(ok && __atomic_load_n(&s_memdiag_active,')
    end = helpers.index('\n\tmem2_unlock();', start)
    helpers = helpers[:start] + helpers[end:]
if args.red == 'tenant':
    # C44 RED: the allocation path never records its tenant.
    marker = 'if(!memdiag_map_insert(&s_owner_map, (uintptr_t)p, tenant))'
    assert helpers.count(marker) == 1
    helpers = helpers.replace(marker, 'if(1)')
helpers = helpers.replace('struct memdiag_carve* out = &s_memdiag_snap[slot];',
    'assert(depth == 1); struct memdiag_carve* out = &s_memdiag_snap[slot];')
def call_text(text, name, start):
    at = text.index(name, start)
    depth, i = 0, text.index('(', at)
    while True:
        depth += {'(': 1, ')': -1}.get(text[i], 0)
        if depth == 0:
            return text[at:i + 1]
        i += 1
chunk_src = (ROOT / 'source/chunk.c').read_text()
chunk_call = call_text(chunk_src, 'mem2_alloc_pooled_tagged(',
                       chunk_src.index('static struct chunk* chunk_alloc_voxel('))
pool_by_id = src[src.index('static struct mem2_pool* mem2_pool_by_id('):
                 src.index('static struct mem2_pool* mem2_pool_holding(')]
allocate_pooled = src[src.index('static void* mem2_allocate_pooled('):
                      src.index('void mem2_cost_take(')]
pooled = r'''
/* C44 r2: host stubs for the parts of mem2_allocate_pooled that are not pool
 * or owner policy (counters, canary, observer, column grow events). */
#include "platform/mem2_pool_evq.h"
#include "chunk_defs.h"
#define MEM2_GUARD 256
carve_callback mem2_carve_observe;
static size_t s_mem2_alloc_calls, s_mem2_alloc_bytes, s_mem2_carve_spill, s_mem2_oom;
static uint32_t s_mem2_last_spill_bytes;
static bool s_column_restore_pending, s_st_armed, s_st_rotating;
static unsigned s_column_grow_fail_segments;
static struct mem2_pool_evq s_column_evq;
static unsigned mem2_pool_column_restore_locked(void) { return 0; }
static void mem2_pool_selftest_note_take_locked(struct mem2_pool* q, void* x) { (void)q; (void)x; }
static void mem2_pool_note_segment(const struct mem2_pool* q, const void* b) { (void)q; (void)b; }
static void mem2_pool_note_slab(const struct mem2_pool* q, const void* b) { (void)q; (void)b; }
static void mem2_canary_fill(void* x, size_t n) { (void)x; (void)n; }
static void mem2_cost_note_locked(unsigned k, uint64_t t) { (void)k; (void)t; }
void mem1_churn_diag_acquire(unsigned site, const void* x, size_t n) { (void)site; (void)x; (void)n; }
#define memalign(a, n) (assert(!"C44 test: carve must not spill"), (void*)0)
''' + pool_by_id + allocate_pooled + r'''
static void* far_carve(size_t n, void* ctx) {
    (void)ctx; return mem2_diag_allocate_locked(n, MEM2_DIAG_POOL);
}
#define mem2_alloc_pooled_tagged(n, pool, t) mem2_allocate_pooled(n, true, pool, t)
static void* chunk_blocks(enum mem2_pool_id pool) { return ''' + chunk_call + r'''; }
static bool chunk_blocks_refused(void) {
    mem2_lock(); mem2_owner_request_locked(CARVE_VOXEL);
    void* x = mem2_diag_allocate_locked(sizeof arena, MEM2_DIAG_ALLOC);
    mem2_owner_note_locked(x, CARVE_VOXEL); mem2_unlock(); return x != NULL;
}
#undef mem2_alloc_pooled_tagged
'''
wrappers = pooled + r'''
static void* allocate(size_t n, uint32_t op) {
    mem2_lock(); void* p = mem2_diag_allocate_locked(n, op); mem2_unlock(); return p;
}
static void release(void* p, uint32_t op) {
    mem2_lock(); mem2_owner_forget_locked(p); mem2_diag_free_locked(p, op); mem2_unlock();
}
/* C44: the same begin/note pair mem2_allocate_pooled runs under its lock. */
static void* tagged(size_t n, unsigned tenant) {
    mem2_lock(); mem2_owner_request_locked(tenant);
    void* p = mem2_diag_allocate_locked(n, MEM2_DIAG_ALLOC);
    mem2_owner_note_locked(p, tenant); mem2_unlock(); return p;
}
'''
body = r'''
static unsigned char image[sizeof arena];
static uintptr_t trace[128];
static void reset(void) {
    memset(arena, 0, sizeof arena); memset(&mem2_heap, 0, sizeof mem2_heap);
    assert(__lwp_heap_init(&mem2_heap, arena, sizeof arena, 32));
    memset(&s_memdiag_rate, 0, sizeof s_memdiag_rate);
    memset(s_memdiag_snap, 0, sizeof s_memdiag_snap);
    memset(s_memdiag_pending, 0, sizeof s_memdiag_pending);
    memset(&s_memdiag_copy, 0, sizeof s_memdiag_copy);
    memset(&s_owner_map, 0, sizeof s_owner_map); s_req_tenant = MEM2_T_UNTAGGED;
    memset(&s_pool_column, 0, sizeof s_pool_column);
    s_memdiag_active = s_diag_bad = s_first_failure_ready = 0;
    depth = emitted = formatted = 0; clock_us = 0; refuse = staged = false;
}
static void dormant(unsigned pass) {
    reset();
    void* p[64];
    for(unsigned i = 0; i < 64; i++) {
        if(pass) mem2_memdiag_poll(false);
        p[i] = mem2_diag_allocate_locked(1024 + 32*i, MEM2_DIAG_ALLOC);
        assert(p[i]); memset(p[i], i, 1024 + 32*i);
        uintptr_t off = (uintptr_t)p[i] - (uintptr_t)arena;
        if(pass) assert(trace[i] == off); else trace[i] = off;
    }
    for(unsigned i = 0; i < 64; i += 2) mem2_diag_free_locked(p[i], MEM2_DIAG_FREE);
    assert(!mem2_diag_allocate_locked(sizeof arena, MEM2_DIAG_POOL));
    struct memdiag_rate zero = {0};
    assert(!memcmp(&zero, &s_memdiag_rate, sizeof zero));
    assert(!emitted && !formatted && !s_memdiag_pending[0] && !s_memdiag_pending[1]);
    if(pass) assert(!memcmp(image, arena, sizeof arena));
    else memcpy(image, arena, sizeof arena);
}
int main(void) {
    dormant(0); dormant(1);
    puts("PASS dormant actual Wii helpers: 8 MiB heap byte identity, 64 address/size records, zero diagnostic work");
    reset(); mem2_memdiag_poll(true);
    /* Pin large blocks around a hole. Validate pool-owner identity from
       existing segment addresses; general blocks have no stored owner. */
    void* a = mem2_diag_allocate_locked(1024, MEM2_DIAG_ALLOC);
    void* hole = mem2_diag_allocate_locked(4096, MEM2_DIAG_ALLOC);
    void* b = mem2_diag_allocate_locked(1024, MEM2_DIAG_ALLOC);
    assert(a && hole && b);
    uintptr_t hole_offset = (uintptr_t)__lwp_heap_usrblockat(hole) - (uintptr_t)arena;
    s_pool_column.slabs = 1; s_pool_column.block[0] = a;
    mem2_diag_free_locked(hole, MEM2_DIAG_FREE);
    assert(!mem2_diag_allocate_locked(sizeof arena, MEM2_DIAG_POOL));
    assert(s_memdiag_pending[0]);
    assert(!mem2_diag_allocate_locked(sizeof arena, MEM2_DIAG_POOL));
    assert(s_memdiag_rate.skipped == 1);
    refuse = true; mem2_memdiag_poll(true);
    assert(s_memdiag_pending[0] && received.valid && received.tag == MEM2_DIAG_POOL);
    assert(received.requested_bytes == sizeof arena && received.extent_count >= 1);
    /* libogc allocates from the high end: b is below the freed hole, a
       above it; the untouched large base extent precedes this hole. */
    unsigned at = 0;
    while(at < received.extent_count && received.extents[at].offset != hole_offset) at++;
    assert(at < received.extent_count);
    assert(received.extents[at].below_tag == MEMDIAG_OTHER);
    assert(received.extents[at].above_tag == MEMDIAG_COLUMN);
    assert(received.walk_us > 0 && received.skipped == 1);
    refuse = false; mem2_memdiag_poll(true); assert(!s_memdiag_pending[0]);
    staged = false;
    /* Only the main heartbeat probe captures/re-arms; checkpoint probe is pure. */
    void* bulk = mem2_diag_allocate_locked(7u << 20, MEM2_DIAG_ALLOC); assert(bulk);
    clock_us = 299999000; uint32_t largest;
    assert(mem2_carve_largest_probe(&largest));
    assert(!s_memdiag_pending[1]);
    clock_us = 300000000;
    size_t checkpoint_largest;
    for(unsigned i = 0; i < 10; i++)
        assert(mem2_carve_largest_allocatable_bytes(&checkpoint_largest));
    assert(!s_memdiag_pending[1]);
    assert(mem2_carve_largest_probe(&largest));
    assert(s_memdiag_pending[1]);
    mem2_memdiag_poll(true); assert(received.trigger == 1 && received.requested_bytes == 0);
    staged = false;
    assert(mem2_carve_largest_probe(&largest) && !s_memdiag_pending[1]);
    mem2_diag_free_locked(bulk, MEM2_DIAG_FREE);
    assert(mem2_carve_largest_allocatable_bytes(&checkpoint_largest));
    assert(!s_memdiag_rate.armed);
    assert(mem2_carve_largest_probe(&largest) && s_memdiag_rate.armed);
    bulk = mem2_diag_allocate_locked(7u << 20, MEM2_DIAG_ALLOC); assert(bulk);
    assert(mem2_carve_largest_probe(&largest) && s_memdiag_pending[1]);
    mem2_memdiag_poll(false); unsigned before = emitted;
    assert(!mem2_diag_allocate_locked(sizeof arena, MEM2_DIAG_POOL));
    mem2_memdiag_poll(false); assert(emitted == before);
    puts("PASS actual Wii helpers: failure capture, rate/retention skips, pool neighbors, warm-up/rearm, outside-lock emission");
    /* C44 MEM2OWNER: tagged blocks name their tenant beside every listed
       hole and in the live table; an untagged block reports "untagged";
       the refused request carries its own tenant. libogc allocates from
       the high end, so each later block sits BELOW the previous one. */
    reset(); mem2_memdiag_poll(true);
    void* pool_slab = tagged(1024, MEM2_T_UNTAGGED);
    void* list = tagged(2048, CARVE_LIST);
    void* hole1 = tagged(8192, MEM2_T_REGION);
    void* plain = allocate(1024, MEM2_DIAG_ALLOC);
    void* hole2 = tagged(8192, CARVE_LIST);
    void* section = tagged(3072, MEM2_T_SECTION);
    assert(pool_slab && list && hole1 && plain && hole2 && section);
    s_pool_column.slabs = 1; s_pool_column.block[0] = pool_slab;
    assert(s_owner_map.live == 4); /* untagged + pool slab never stored */
    uintptr_t off1 = (uintptr_t)__lwp_heap_usrblockat(hole1) - (uintptr_t)arena;
    uintptr_t off2 = (uintptr_t)__lwp_heap_usrblockat(hole2) - (uintptr_t)arena;
    release(hole1, MEM2_DIAG_FREE); release(hole2, MEM2_DIAG_FREE);
    assert(s_owner_map.live == 2 && s_owner_map.peak == 4);
    assert(!tagged(sizeof arena, MEM2_T_SECTION));
    assert(s_req_tenant == MEM2_T_UNTAGGED && s_memdiag_pending[0]);
    mem2_memdiag_poll(true);
    assert(received.valid && received.tenants_valid && received.trigger == 0);
    assert(received.req_tenant == MEM2_T_SECTION);
    unsigned i1 = 99, i2 = 99;
    for(unsigned i = 0; i < received.extent_count; i++) {
        if(received.extents[i].offset == off1) i1 = i;
        if(received.extents[i].offset == off2) i2 = i;
    }
    assert(i1 < 8 && i2 < 8);
    /* hole1: list above, untagged block below; hole2: untagged above,
       section below. The pre-C44 numeric owner tuple is unchanged. */
    assert(received.owner[i1][1] == CARVE_LIST);
    assert(received.owner[i1][0] == MEMDIAG_SLOT_UNTAGGED);
    assert(received.owner[i2][1] == MEMDIAG_SLOT_UNTAGGED);
    assert(received.owner[i2][0] == MEM2_T_SECTION);
    assert(received.extents[i1].above_tag == MEMDIAG_OTHER
        && received.extents[i1].below_tag == MEMDIAG_OTHER);
    assert(received.live[CARVE_LIST].count == 1
        && received.live[CARVE_LIST].bytes >= 2048);
    assert(received.live[MEM2_T_SECTION].count == 1
        && received.live[MEM2_T_SECTION].bytes >= 3072);
    assert(received.live[MEM2_T_REGION].count == 0);
    assert(received.live[MEMDIAG_SLOT_UNTAGGED].count == 1
        && received.live[MEMDIAG_SLOT_UNTAGGED].bytes >= 1024
        && received.live[MEMDIAG_SLOT_UNTAGGED].bytes < 2048);
    assert(received.live[MEMDIAG_SLOT_POOL_COLUMN].count == 1);
    assert(received.map_live == 2 && received.map_peak == 4 && !received.map_full);
    assert(!strcmp(memdiag_tenant_name(CARVE_LIST), "list"));
    assert(!strcmp(memdiag_tenant_name(MEMDIAG_SLOT_UNTAGGED), "untagged"));
    /* A low-water capture names no request. */
    staged = false;
    void* bulk2 = allocate(7u << 20, MEM2_DIAG_ALLOC); assert(bulk2);
    clock_us = 300000000;
    assert(mem2_carve_largest_probe(&largest) && s_memdiag_pending[1]);
    mem2_memdiag_poll(true);
    assert(received.trigger == 1 && received.req_tenant == MEMDIAG_SLOTS);
    assert(received.live[CARVE_LIST].count == 1);
    puts("PASS C44 MEM2OWNER: hole neighbours and live table name tagged tenants, untagged stays untagged, refused request carries its tenant");
    /* C44 r2 (Sol R39): chunk.c's far-voxel block buffer through the REAL
       mem2_allocate_pooled. The FAR pool is filled to its slab cap, so the
       next far request is an overflow carve from the shared heap: it must be
       recorded as far (its tenant at the point of allocation), not voxel. A
       near chunk (no pool) stays voxel; the slab itself reads pool_far. */
    reset(); mem2_memdiag_poll(true);
    mem2_pool_init(&s_pool_far, 256u, MEM2_POOL_FAR_OBJECT,
        MEM2_POOL_FAR_OBJECT + MEM2_GUARD, 1u, far_carve, NULL);
    for(unsigned i = 0; i < MEM2_POOL_SLAB_SLOTS; i++) {
        void* slot = chunk_blocks(MEM2_POOL_FAR);
        assert(slot && mem2_pool_owns(&s_pool_far, slot));
    }
    assert(mem2_pool_slabs(&s_pool_far) == mem2_pool_slabs_max(&s_pool_far));
    assert(s_owner_map.live == 0); /* pool slots are never map entries */
    void* overflow = chunk_blocks(MEM2_POOL_FAR);
    assert(overflow && !mem2_pool_owns(&s_pool_far, overflow));
    void* near = chunk_blocks(MEM2_POOL_NONE);
    assert(near);
    printf("C44 r2 far overflow tenant: %s\n",
        memdiag_tenant_name(memdiag_map_lookup(&s_owner_map, (uintptr_t)overflow)));
    assert(memdiag_map_lookup(&s_owner_map, (uintptr_t)overflow) == CARVE_FAR);
    assert(memdiag_map_lookup(&s_owner_map, (uintptr_t)near) == CARVE_VOXEL);
    assert(!chunk_blocks_refused());
    mem2_memdiag_poll(true);
    assert(received.valid && received.tenants_valid && received.trigger == 0);
    assert(received.req_tenant == CARVE_VOXEL);
    assert(received.live[CARVE_FAR].count == 1 && received.live[CARVE_VOXEL].count == 1);
    assert(received.live[MEMDIAG_SLOT_POOL_FAR].count == 1);
    puts("PASS C44 r2: FAR pool full -> overflow carve recorded far at allocation; near voxel stays voxel");
}
'''
with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    body = body.replace('mem2_diag_allocate_locked(', 'allocate(').replace('mem2_diag_free_locked(', 'release(')
    (work / 'memdiag.c').write_text(prelude + state + diag + helpers + wrappers + body)
    exe = work / 'memdiag.exe'
    subprocess.run([args.cc, '-std=gnu99', '-O2', '-UNDEBUG', '-fno-strict-aliasing',
        '-Wno-pointer-to-int-cast', '-I'+str(ROOT / 'source'),
        '-I'+str(ROOT / 'tests'), str(work / 'memdiag.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
