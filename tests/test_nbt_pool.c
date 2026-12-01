/* Original pre-pool compressor is frozen in support/nbt_pool_reference.c. */
#define main size_hint_original_main
#include "test_nbt_buffer_size_hint.c"
#undef main
#include <pthread.h>
#include <sched.h>
#include <zlib.h>
extern struct buffer nbt_pool_reference_compress(const void*, size_t,
    nbt_compression_strategy, int);
static unsigned tracking, ready;
static unsigned large_allocs;
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void* __wrap_malloc(size_t n) {
    if(__atomic_load_n(&tracking, __ATOMIC_RELAXED) && n > 65536) __atomic_add_fetch(&large_allocs, 1, __ATOMIC_RELAXED);
    return __real_malloc(n);
}
void* __wrap_calloc(size_t n, size_t s) {
    if(__atomic_load_n(&tracking, __ATOMIC_RELAXED) && n * s > 65536) __atomic_add_fetch(&large_allocs, 1, __ATOMIC_RELAXED);
    return __real_calloc(n, s);
}
void* __wrap_realloc(void* p, size_t n) {
    if(__atomic_load_n(&tracking, __ATOMIC_RELAXED) && n > 65536) __atomic_add_fetch(&large_allocs, 1, __ATOMIC_RELAXED);
    return __real_realloc(p, n);
}
static void fill_arrays(nbt_node* tree, uint32_t seed, unsigned variant) {
    const char* paths[] = {".Level.Blocks", ".Level.Data", ".Level.SkyLight",
                           ".Level.BlockLight", ".Level.HeightMap"};
    for(unsigned k = 0; k < 5; k++) {
        nbt_node* array = nbt_find_by_path(tree, paths[k]);
        assert(array && array->type == TAG_BYTE_ARRAY);
        for(int32_t j = 0; j < array->payload.tag_byte_array.length; j++) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            array->payload.tag_byte_array.data[j] = variant & 1 ? (uint8_t)seed : (uint8_t)(j % (variant + 1));
        }
    }
}
static void* roundtrips(void* unused) {
    uint32_t seed = 173u + (uint32_t)(uintptr_t)unused;
    nbt_node* tree = build_chunk_shaped_tree();
    fill_arrays(tree, seed, 1); /* Entire payload incompressible, output >64 KiB. */
    for(unsigned i = 0; i < 110; i++) {
        if(i == 10) {
            __atomic_add_fetch(&ready, 1, __ATOMIC_RELEASE);
            while(__atomic_load_n(&ready, __ATOMIC_ACQUIRE) < 2) sched_yield();
            __atomic_store_n(&tracking, 1, __ATOMIC_RELEASE);
        }
        struct buffer zipped = nbt_dump_compressed_hint(tree, STRAT_INFLATE, TEST_HINT);
        assert(zipped.data && zipped.len > 65536);
        nbt_node* decoded = nbt_parse_compressed(zipped.data, zipped.len);
        assert(decoded && nbt_eq(tree, decoded));
        nbt_free(decoded); buffer_free(&zipped);
    }
    nbt_free(tree);
    return NULL;
}
int main(void) {
    tracking = 1;
    void* control = malloc(70000);
    void* zeroed = calloc(1, 70000);
    assert(control && zeroed);
    control = realloc(control, 80000); assert(control);
    free(control); free(zeroed);
    tracking = 0;
    assert(large_allocs == 3); large_allocs = 0;
    nbt_node* tree = build_chunk_shaped_tree();
    for(unsigned variant = 0; variant < 40; variant++) {
        fill_arrays(tree, 173 + variant, variant);
        struct buffer bytes = nbt_dump_binary(tree);
        struct buffer pooled = nbt_dump_binary_pooled(tree, TEST_HINT);
        assert(bytes.len == pooled.len && !memcmp(bytes.data, pooled.data, bytes.len));
        buffer_free(&pooled);
        for(int level = 1; level <= 6; level++) for(int gzip = 0; gzip < 2; gzip++) {
            nbt_compression_strategy strategy = gzip ? STRAT_GZIP : STRAT_INFLATE;
            struct buffer old = nbt_pool_reference_compress(bytes.data, bytes.len, strategy, level);
            struct buffer now = nbt_compress_binary_level(bytes.data, bytes.len, strategy, level);
            assert(old.data && now.data && old.len == now.len && !memcmp(old.data, now.data, old.len));
            nbt_node* decoded = nbt_parse_compressed(now.data, now.len);
            assert(decoded && nbt_eq(tree, decoded));
            nbt_free(decoded); buffer_free(&old); buffer_free(&now);
        }
        buffer_free(&bytes);
    }
    nbt_free(tree);
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, roundtrips, (void*)(uintptr_t)1));
    roundtrips((void*)(uintptr_t)2);
    assert(!pthread_join(worker, NULL));
    __atomic_store_n(&tracking, 0, __ATOMIC_RELEASE);
    assert(!large_allocs);
    /* Deferred records must not occupy working leases. */
    struct buffer pending[32];
    for(unsigned i = 0; i < 32; i++) {
        pending[i] = nbt_compress_binary("record", 6, STRAT_INFLATE);
        assert(pending[i].data);
    }
    for(unsigned i = 0; i < 32; i++) buffer_free(&pending[i]);
    struct buffer leases[8];
    for(unsigned i = 0; i < 8; i++) { leases[i] = buffer_pool_acquire(100); assert(leases[i].data); }
    struct buffer refused = buffer_pool_acquire(100); assert(!refused.data);
    for(unsigned i = 0; i < 8; i++) buffer_free(&leases[i]);
    refused = buffer_pool_acquire(8u * 1024u * 1024u + 1); assert(!refused.data);
    refused = buffer_pool_acquire(100); assert(refused.data); buffer_free(&refused);
    puts("PASS: 480 original/new codec comparisons; 220 main/worker NBT save/load roundtrips; zero tracked >64KiB allocations after warmup; bounded refusal/recovery");
    return 0;
}
