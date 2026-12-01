/* Real region_archive_set_blocks/get_chunk, with native allocator census. */
#define main region_original_main
#include "test_region_multichunk_read_equiv.c"
#undef main
#include "item/item_nbt.h"
static unsigned root_checks;
static size_t root_bytes_saved;
nbt_node* __real_nbt_parse_compressed(const void*, size_t);
nbt_node* __wrap_nbt_parse_compressed(const void* bytes, size_t length) {
    nbt_node* tree = __real_nbt_parse_compressed(bytes, length);
    if(tree) {
        const unsigned char* image = NULL; size_t image_len = 0;
        assert(!item_nbt_scope_image(tree, &image, &image_len)
               && "ordinary region loads must retain zero root RAW bytes");
        struct buffer dump = nbt_dump_binary_pooled(tree, 96u * 1024u);
        assert(dump.data);
        nbt_node* retained = nbt_parse_retained(dump.data, dump.len);
        assert(retained && item_nbt_scope_image(retained, &image, &image_len));
        assert(image_len == dump.len && !memcmp(image, dump.data, image_len));
        nbt_free(retained);
        root_checks++; root_bytes_saved = sizeof(nbt_node) + dump.len;
        buffer_free(&dump);
    }
    return tree;
}
static unsigned tracking;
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

int main(void) {
    tracking = 1;
    void* control = malloc(70000);
    void* zeroed = calloc(1, 70000);
    assert(control && zeroed);
    control = realloc(control, 80000); assert(control);
    free(control); free(zeroed);
    tracking = 0;
    assert(large_allocs == 3); large_allocs = 0;
    for(unsigned i = 0; i < 12; i++) {
        tracking = i >= 2;
        assert(region_original_main() == 0);
    }
    tracking = 0;
    assert(root_checks == 12 * N_CHUNKS);
    printf("RETAINRAW: %u real region loads, root RAW bytes=0; avoided %zu bytes/chunk (host node size=%zu)\n",
           root_checks, root_bytes_saved, sizeof(nbt_node));
    printf("region pool warm census: %u allocations >64KiB\n", large_allocs);
    assert(!large_allocs);
    puts("PASS: 50 real region saves + 50 real region loads after warmup, zero general-heap requests >64KiB");
    return 0;
}
