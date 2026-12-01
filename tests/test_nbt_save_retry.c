/* A real strict slab refusal at the server save boundary must retain dirty
 * data, and a later save must persist those exact arrays. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <m-lib/m-string.h>
#include "support/test_fixture_dir.h"
#include "network/server_world.h"
#include "network/region_archive.h"
#include "cNBT/buffer.h"
#include "platform/mem2.h"
#include "tps_observer.h"
static bool compressing, refuse_codec_buffer;
static unsigned compress_refusals;
static void phase(enum tps_action action, unsigned which) {
    if(which == TPS_REGION_COMPRESS) compressing = action == TPS_ENTER;
}
#ifdef _WIN32
void* __real__aligned_malloc(size_t, size_t);
static void* codec_storage(size_t n, size_t a) {
    if(compressing && refuse_codec_buffer) {
        refuse_codec_buffer = false; compress_refusals++; return NULL;
    }
    return __real__aligned_malloc(n,a);
}
void* (*__wrap___imp__aligned_malloc)(size_t,size_t) = codec_storage;
void* __wrap__aligned_malloc(size_t n,size_t a) { return codec_storage(n,a); }
#else
int __real_posix_memalign(void**,size_t,size_t);
int __wrap_posix_memalign(void** p,size_t a,size_t n) {
    if(compressing && refuse_codec_buffer) {
        refuse_codec_buffer = false; compress_refusals++; *p=NULL; return ENOMEM;
    }
    return __real_posix_memalign(p,a,n);
}
#endif
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p,0777)
#endif
int main(void) {
    char root[160]; test_fixture_dir("nbt_save_retry",root,sizeof root); MKDIR(root);
    string_t dir; string_init_set_str(dir,root);
    struct server_world w = {0};
    server_world_create(&w,dir,WORLD_DIM_OVERWORLD,173,true);
    uint8_t ids[32768], meta[16384], sky[16384], torch[16384], height[256];
    memset(ids,1,sizeof ids); memset(meta,0,sizeof meta); memset(sky,255,sizeof sky);
    memset(torch,0,sizeof torch); memset(height,64,sizeof height);
    struct server_chunk c = {.ids=ids,.metadata=meta,.lighting_sky=sky,
        .lighting_torch=torch,.heightmap=height,.modified=true,.populated=true};
    assert(server_world_save_chunk_obj(&w,false,1,1,&c));
    assert(server_world_sync_regions(&w)); assert(!c.modified);
    ids[1234] = 45; meta[617] = 7; c.modified = true;
    struct buffer held[8];
    for(unsigned i=0;i<8;i++) { held[i]=buffer_pool_acquire(1); assert(held[i].data); }
    uint32_t before = region_save_failure_count();
    assert(!server_world_save_chunk_obj(&w,false,1,1,&c));
    assert(c.modified && ids[1234] == 45 && meta[617] == 7);
    assert(region_save_failure_count() > before);
    for(unsigned i=0;i<8;i++) buffer_free(&held[i]);
    assert(server_world_save_chunk_obj(&w,false,1,1,&c));
    assert(server_world_sync_regions(&w)); assert(!c.modified);
    /* Warm codec/output pools, then refuse the next actual strict allocation
     * inside compression (normally the exact owned compressed record). */
    ids[2345] = 20; c.modified = true;
    __atomic_store_n(&region_tps_observe,phase,__ATOMIC_RELEASE);
    refuse_codec_buffer = true;
    assert(!server_world_save_chunk_obj(&w,false,1,1,&c));
    assert(!refuse_codec_buffer && compress_refusals == 1 && c.modified);
    assert(region_save_failure_stage() == RSF_COMPRESS);
    assert(server_world_save_chunk_obj(&w,false,1,1,&c));
    assert(server_world_sync_regions(&w)); assert(!c.modified);
    __atomic_store_n(&region_tps_observe,NULL,__ATOMIC_RELEASE);
    server_world_destroy(&w);
    struct region_archive ra; assert(region_archive_create(&ra,dir,0,0,WORLD_DIM_OVERWORLD));
    struct server_chunk disk = {0}; assert(region_archive_get_chunk(&ra,1,1,&disk,NULL,NULL));
    assert(!memcmp(disk.ids,ids,sizeof ids) && !memcmp(disk.metadata,meta,sizeof meta));
    assert(!memcmp(disk.lighting_sky,sky,sizeof sky) && !memcmp(disk.lighting_torch,torch,sizeof torch));
    assert(!memcmp(disk.heightmap,height,sizeof height));
    mem2_free(disk.ids); mem2_free(disk.metadata); mem2_free(disk.lighting_sky);
    mem2_free(disk.lighting_torch); mem2_free(disk.heightmap);
    assert(region_archive_destroy(&ra)); string_clear(dir); test_fixture_dir_cleanup(root);
    puts("PASS: strict slab/RSF_COMPRESS refusals kept chunk dirty; retries persisted every byte");
    return 0;
}
