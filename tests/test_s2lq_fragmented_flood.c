#include "support/s2lq_allocator.h"
#include "lighting.h"
struct block* blocks[256];
#define WIDTH 16
static struct block_data cells[WIDTH][WIDTH][WIDTH];
static uint64_t writes_hash = UINT64_C(1469598103934665603);
static unsigned writes;
static FILE* trace;
static bool get(void* user, w_coord_t x, w_coord_t y, w_coord_t z,
                struct block_data* b, uint8_t* height) {
    (void)user;
    if(x < 0 || y < 0 || z < 0 || x >= WIDTH || y >= WIDTH || z >= WIDTH) return false;
    if(b) *b = cells[x][y][z];
    if(height) *height = 0;
    return true;
}
static void set(void* user, w_coord_t x, w_coord_t y, w_coord_t z, uint8_t light) {
    (void)user;
    cells[x][y][z].sky_light = light & 15;
    cells[x][y][z].torch_light = light >> 4;
    struct entry e = {x, y, z, light};
    assert(fwrite(&e, sizeof e, 1, trace) == 1);
    writes_hash = hash_entry(writes_hash, &e); writes++;
}
int main(int argc, char** argv) {
    assert(argc == 4);
    trace = fopen(argv[2], "wb"); assert(trace);
    if(!strcmp(argv[1], "contiguous-control")) hole = 1024u * 1024u;
    struct stack q;
    lighting_flood_queue_create(&q);
    assert(lighting_flood_seed(&q, 0, 0, 0, true));
    size_t total = 0, calls = 0, depth_peak = 0;
    while(!lighting_flood_queue_empty(&q)) {
        size_t n = lighting_flood_resume(&q, false, 256, get, set, NULL);
        assert(n <= 256);
        total += n; calls++;
        if(stack_size(&q) > depth_peak) depth_peak = stack_size(&q);
        if(lighting_flood_last_status() != LIGHTING_DRAIN_DONE) break;
        assert(calls < 10000);
    }
    bool ok = lighting_flood_queue_empty(&q);
    size_t lit = 0;
    for(int x=0; x<WIDTH; x++) for(int y=0; y<WIDTH; y++) for(int z=0; z<WIDTH; z++) {
        assert(!cells[x][y][z].torch_light);
        if(cells[x][y][z].sky_light == 15) lit++;
    }
    if(ok) {
        assert(lit == WIDTH*WIDTH*WIDTH);
        assert(total == 23041 && calls == 91 && writes == 4096);
        assert(writes_hash == UINT64_C(0x2b06703ac1e30383));
    }
    printf("%s flood: pops=%zu calls=%zu lit=%zu writes=%u write_hash=%016llx "
           "cfceil=%u coom=%u max_request=%zu refused_bytes=%zu frontier=%zu peak=%zu\n",
           ok ? "PASS" : "RED", total, calls, lit, writes, (unsigned long long)writes_hash,
           lighting_client_ceiling_parks(), lighting_client_oom_parks(), largest_request,
           refused_bytes, stack_size(&q), depth_peak);
    assert(lighting_client_ceiling_parks() == 0);
    assert(lighting_client_oom_parks() == (ok ? 0u : 1u));
    assert(stack_oom_drops() == 0);
    assert(!fclose(trace));
    FILE* field = fopen(argv[3], "wb"); assert(field);
    assert(fwrite(cells, sizeof cells, 1, field) == 1); assert(!fclose(field));
    lighting_flood_queue_destroy(&q); assert(live_bytes == 0);
    return ok ? 0 : 1;
}
