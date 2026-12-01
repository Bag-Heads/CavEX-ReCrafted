/* Diagnostic replay, not a newlib fragmentation oracle. Real cNBT load/save
 * paths and unchanged host allocator; pointer bookkeeping is PC-test-only. */
#define main size_hint_original_main
#include "test_nbt_buffer_size_hint.c"
#undef main
#ifdef _WIN32
#include <windows.h>
#endif

static struct { void* p; size_t n; } slots[16384];
static size_t live_bytes, live_count, peak_bytes, acquired;
static bool tracking;
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
static void remember(void* p, size_t n) {
    if(!tracking || !p) return;
    for(unsigned i = 0; i < 16384; i++) if(!slots[i].p) {
        slots[i].p = p; slots[i].n = n;
        live_bytes += n; live_count++; acquired++;
        if(live_bytes > peak_bytes) peak_bytes = live_bytes;
        return;
    }
    assert(!"PC allocation census exhausted");
}
static void forget(void* p) {
    if(!p) return;
    for(unsigned i = 0; i < 16384; i++) if(slots[i].p == p) {
        live_bytes -= slots[i].n; live_count--; slots[i].p = NULL;
        return;
    }
}
void* __wrap_malloc(size_t n) {
    void* p = __real_malloc(n); remember(p, n); return p;
}
void* __wrap_calloc(size_t n, size_t s) {
    void* p = __real_calloc(n, s); remember(p, n * s); return p;
}
void* __wrap_realloc(void* p, size_t n) {
    /* Preserve the original entry on a failed nonzero realloc. */
    void* q = __real_realloc(p, n);
    if(q || !n) { forget(p); remember(q, n); }
    return q;
}
void __wrap_free(void* p) { forget(p); __real_free(p); }

static void heap_sample(unsigned cycle) {
    size_t holes[5] = {0}, bytes[5] = {0};
    bool valid = false;
#ifdef _WIN32
    /* Host heap free extents, including allocator overhead. LFH holes may
     * be hidden by Windows; never equate these bins to Wii dlmalloc bins. */
    HANDLE heaps[64];
    DWORD count = GetProcessHeaps(64, heaps);
    valid = count > 0 && count <= 64;
    for(DWORD i = 0; valid && i < count; i++) {
        if(!HeapLock(heaps[i])) { valid = false; break; }
        PROCESS_HEAP_ENTRY entry = {0};
        while(HeapWalk(heaps[i], &entry)) {
            if(entry.wFlags & (PROCESS_HEAP_ENTRY_BUSY | PROCESS_HEAP_REGION |
                              PROCESS_HEAP_UNCOMMITTED_RANGE)) continue;
            size_t n = entry.cbData;
            unsigned b = n <= 64 ? 0 : n <= 256 ? 1 : n <= 4096 ? 2 : n <= 65536 ? 3 : 4;
            holes[b]++; bytes[b] += n;
        }
        if(GetLastError() != ERROR_NO_MORE_ITEMS) valid = false;
        assert(HeapUnlock(heaps[i]));
    }
#endif
    printf("cycle=%u outstanding=%zu bytes=%zu peak=%zu host_heap_valid=%u holes=",
        cycle, live_count, live_bytes, peak_bytes, valid);
    for(unsigned i = 0; i < 5; i++) printf("%s%zu/%zu", i ? "," : "", holes[i], bytes[i]);
    puts("");
}

static nbt_node* chunk_with_entities(unsigned count) {
    nbt_node* tree = build_chunk_shaped_tree();
    /* Real named Entities list: compound entries with id and three doubles. */
    unsigned char bytes[2048] = {9,0,8,'E','n','t','i','t','i','e','s',10,0,0,0,0};
    bytes[15] = (unsigned char)count;
    size_t n = 16;
    static const unsigned char entity[] = {
        8,0,2,'i','d',0,3,'P','i','g',
        9,0,3,'P','o','s',6,0,0,0,3,
        0,0,0,0,0,0,0,0, 0x40,0x50,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0
    };
    for(unsigned i = 0; i < count; i++) {
        assert(n + sizeof entity <= sizeof bytes);
        memcpy(bytes + n, entity, sizeof entity); n += sizeof entity;
    }
    nbt_node* entities = nbt_parse(bytes, n);
    assert(entities);
    struct nbt_list* entry = malloc(sizeof *entry); assert(entry);
    entry->data = entities;
    nbt_node* level = nbt_find_by_path(tree, ".Level"); assert(level);
    list_add_tail(&entry->entry, &level->payload.tag_compound->entry);
    return tree;
}

int main(void) {
    nbt_mem1_tree_diag_enable(true);
    nbt_node* originals[9];
    struct buffer raws[9], zips[9];
    for(unsigned i = 0; i < 9; i++) {
        originals[i] = chunk_with_entities(i * 2);
        raws[i] = nbt_dump_binary(originals[i]);
        zips[i] = nbt_dump_compressed_hint(originals[i], STRAT_INFLATE, TEST_HINT);
        assert(raws[i].data && zips[i].data);
    }
    struct buffer raw = raws[8], zipped = zips[8];
    /* Warm retained codec/buffer pools (strict MEM2 on Wii). */
    nbt_node* warm = nbt_parse_compressed(zipped.data, zipped.len);
    assert(warm); nbt_free(warm);
    tracking = true;
    heap_sample(0);
    nbt_node* retained[81] = {0};
    for(unsigned cycle = 1; cycle <= 810; cycle++) {
        unsigned slot = (cycle - 1) % 81, variant = (cycle * 7) % 9;
        nbt_node* original = originals[variant];
        raw = raws[variant]; zipped = zips[variant];
        nbt_free(retained[slot]);
        uint32_t before[2], after[2];
        nbt_mem1_parse_stats(before);
        uint32_t freed = nbt_mem1_tree_frees();
        struct buffer image = BUFFER_INIT;
        nbt_node* tree = cycle % 3 == 0
            ? nbt_parse_compressed_borrowed(zipped.data, zipped.len, &image)
            : cycle % 3 == 1 ? nbt_parse_compressed_retained(zipped.data, zipped.len)
            : nbt_parse_compressed(zipped.data, zipped.len);
        assert(tree && nbt_eq(original, tree));
        struct buffer saved = nbt_dump_compressed_hint(tree, STRAT_INFLATE, TEST_HINT);
        assert(saved.data && saved.len == zipped.len && !memcmp(saved.data, zipped.data, saved.len));
        buffer_free(&saved);
        nbt_free(tree); buffer_free(&image);
        nbt_mem1_parse_stats(after);
        assert(after[0] > before[0]);
        assert(after[0] - before[0] == nbt_mem1_tree_frees() - freed);
        retained[slot] = nbt_parse(raw.data, raw.len);
        assert(retained[slot]);
        if(cycle % 81 == 0) heap_sample(cycle);
    }
    for(unsigned i = 0; i < 81; i++) nbt_free(retained[i]);
    assert(live_count == 0 && live_bytes == 0);
    /* Truncated real chunk input exercises partial arrays and nested entities. */
    raw = raws[8];
    for(size_t cut = 0; cut < raw.len; cut += 313) {
        uint32_t before[2], after[2]; nbt_mem1_parse_stats(before);
        uint32_t freed = nbt_mem1_tree_frees();
        nbt_node* tree = nbt_parse(raw.data, cut);
        assert(!tree);
        nbt_mem1_parse_stats(after);
        assert(after[0] - before[0] == nbt_mem1_tree_frees() - freed);
        assert(live_count == 0 && live_bytes == 0);
    }
    heap_sample(811);
    tracking = false;
    for(unsigned i = 0; i < 9; i++) {
        buffer_free(&raws[i]); buffer_free(&zips[i]); nbt_free(originals[i]);
    }
    printf("PASS: 810 real chunk load/save cycles, 81 retained chunks, nine entity-count variants, all parse modes; %zu allocations, zero outstanding libc bytes; truncated cleanup balanced\n", acquired);
    return 0;
}
