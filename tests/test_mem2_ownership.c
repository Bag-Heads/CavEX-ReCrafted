#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0777)
#endif
#include <m-lib/m-string.h>
#include "support/test_fixture_dir.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "../source/lighting.c"
#include "stack.h"
#include "cNBT/nbt_pool.h"
#include "platform/mem2.h"
struct block* blocks[256];
extern unsigned mem2_guard_fail_next, mem2_guard_refused;
extern size_t mem2_guard_largest;
extern size_t mem2_guard_retained;

void inventory_clear(struct inventory* inv) {
    for(size_t i = 0; i < inv->capacity; i++) inv->items[i] = (struct item_data){0};
    inv->picked_item = (struct item_data){0}; inv->hotbar_slot = 0;
}
static int refuse_rename;
int __real_rename(const char*, const char*);
int __wrap_rename(const char* a, const char* b) {
    if(refuse_rename) { refuse_rename = 0; errno = EACCES; return -1; }
    return __real_rename(a,b);
}
static unsigned marks;
static void mark(void* p, w_coord_t x, w_coord_t z) { (void)p; (void)x; (void)z; marks++; }
static void archive(const char* mode) {
    char root[128]; test_fixture_dir("mem2_owner", root, sizeof root); MKDIR(root);
    string_t dir; string_init_set_str(dir, root);
    struct level_archive la;
    assert(level_archive_create_new(&la, dir, 173, (vec3){0,70,0}));
    /* Prepare disk without replacing a snapshot: the failure-mode regression
     * must reach the failed rotation before the first successful install. */
    FILE* f = fopen(string_get_cstr(la.file_name),"wb"); assert(f);
    assert(nbt_dump_file(la.data,f,STRAT_GZIP) == NBT_OK); assert(!fclose(f));
    level_archive_destroy(&la);
    assert(level_archive_create(&la, dir));
    for(int i = 0; i < 2; i++) {
        int32_t x = 10+i; assert(level_archive_write(&la, LEVEL_WORLD_SPAWNX, &x));
        if(!strcmp(mode,"level-fail")) {
            refuse_rename = 1;
            assert(!level_archive_save(&la)); assert(la.modified);
        }
        assert(level_archive_save(&la));
    }
    level_archive_destroy(&la);
    assert(level_archive_create(&la, dir));
    int32_t x = 0; assert(level_archive_read(&la, LEVEL_WORLD_SPAWNX, &x, 0)); assert(x == 11);
    level_archive_destroy(&la); string_clear(dir);
    remove(test_fixture_join(root,"/level.dat")); remove(test_fixture_join(root,"/level.dat_old"));
}
int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "all";
    if(!strcmp(mode,"bad-free")) { void* p = nbt_pool_alloc(64); assert(p); free(p); return 1; }
    if(!strcmp(mode,"bad-realloc")) { void* p = nbt_pool_alloc(64); assert(p); p = realloc(p,128); return p != NULL; }
    if(!strcmp(mode,"bad-mem2-free")) { void* p = malloc(64); assert(p); nbt_pool_free(p,64); return 1; }
    if(!strcmp(mode,"carve-leases")) {
        assert(mem2_guard_retained == 0); /* no boot reservation */
        struct buffer held[8];
        unsigned char* reserved[8];
        for(unsigned i = 0; i < 8; i++) {
            held[i] = buffer_pool_acquire(96u * 1024u);
            assert(held[i].data && held[i].cap == 96u * 1024u);
            reserved[i] = held[i].data;
        }
        for(unsigned i = 0; i < 8; i++) buffer_free(&held[i]);
        assert(mem2_guard_retained == 8u * 96u * 1024u);
        mem2_guard_largest = 66432;
        for(unsigned i = 0; i < 8; i++) {
            held[i] = buffer_pool_acquire(96u * 1024u);
            assert(held[i].data == reserved[i]);
        }
        assert(!mem2_guard_refused);
        /* A refused growth releases its lease; the other seven stay valid. */
        assert(buffer_reserve(&held[0], 300u * 1024u));
        assert(mem2_guard_refused == 1 && !held[0].data);
        mem2_guard_largest = (size_t)-1;
        held[0] = buffer_pool_acquire(300u * 1024u); assert(held[0].data);
        for(unsigned i = 0; i < 8; i++) buffer_free(&held[i]);
        assert(mem2_guard_retained == 7u * 96u * 1024u);
        puts("PASS: lazy leases reused at 66432-byte limit; refused growth/retry; >256KiB released");
        return 0;
    }
    if(!strcmp(mode,"codec-oom")) {
        size_t n = 65536 + 7;
        unsigned char* raw = calloc(1,n); assert(raw);
        raw[0] = TAG_BYTE_ARRAY; raw[4] = 1;
        struct buffer zipped = nbt_compress_binary(raw,n,STRAT_INFLATE); assert(zipped.data);
        /* Decoder state, grown output slab, then the lazy inflate window. */
        mem2_guard_fail_next = 3;
        nbt_node* tree = nbt_parse_compressed(zipped.data,zipped.len);
        assert(!tree && errno == NBT_EMEM && mem2_guard_refused == 1 && !mem2_guard_fail_next);
        tree = nbt_parse_compressed(zipped.data,zipped.len); assert(tree);
        assert(tree->type == TAG_BYTE_ARRAY && tree->payload.tag_byte_array.length == 65536);
        nbt_free(tree); buffer_free(&zipped); free(raw);
        struct buffer too_large = {.len=8u*1024u*1024u+1};
        struct buffer refused = buffer_clone_exact(&too_large); assert(!refused.data);
        struct stack q = {.element_size=16};
        assert(!stack_reserve_mem2(&q,MEM2_HEAP_SIZE/16+1));
        q.length = MEM2_HEAP_SIZE/16+1;
        assert(!stack_reserve_mem2(&q,1));
        puts("PASS: lazy inflate window refusal/retry and exact-buffer/stack bounds");
    }
    if(!strcmp(mode,"all")) { archive("level-success"); archive("level-fail"); }
    else if(!strncmp(mode,"level-",6)) archive(mode);
    if(!strcmp(mode,"all") || !strcmp(mode,"light-spill")) {
        struct stack q; stack_create_mem2(&q,16,sizeof(struct lighting_update_entry));
        struct lighting_update_entry e = {0}; stack_push(&q,&e);
        assert(lighting_flood_queue_spill(&q,mark,NULL,16) == 1);
        assert(marks && !q.data && !q.length && q.mem2);
        stack_push(&q,&e); stack_destroy(&q);
    }
    puts("PASS: strict MEM2 allocator ownership"); return 0;
}
