/* LIGHTCEIL: replay a captured production Nether drain against the original
 * Beta 1.7.3 JAR, SHA256 ebb4ba06f6288c147865ff2d3a76bf9034f07dc3f2792335fe22dd41d3c8d7b7.
 * MetadataChunkBlock.func_4107_a (RetroMCP server:41-62) skips a column
 * unless doChunksNearChunkExist(x, 0, z, 1). The old runtime flood entered
 * the missing-neighbour boundary and woke unrelated dark generated lava.
 * Fixture provenance and independent expected bytes accompany the inputs. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "block/blocks.h"
#include "item/items.h"
#include "lighting.h"
#include "network/server_world.h"
#include "support/test_fixture_dir.h"

static struct server_world world;
static const char* fixture_dir;
static struct {
	uint8_t ids[32768], sky[16384], torch[16384], height[256];
} record;

static void read_exact(gzFile f, void* p, unsigned n) {
	assert(gzread(f, p, n) == (int)n);
}

static uint32_t read_u32(gzFile f) {
	uint8_t b[4];
	read_exact(f, b, sizeof b);
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
		| (uint32_t)b[3] << 24;
}

static int32_t read_i32(gzFile f) {
	uint32_t v = read_u32(f);
	return v <= INT32_MAX ? (int32_t)v : -1 - (int32_t)(UINT32_MAX - v);
}

static gzFile open_fixture(const char* leaf, uint32_t* count) {
	char path[1024], magic[4];
	snprintf(path, sizeof path, "%s/%s", fixture_dir, leaf);
	gzFile f = gzopen(path, "rb");
	assert(f);
	read_exact(f, magic, sizeof magic);
	assert(!memcmp(magic, "LC01", 4));
	*count = read_u32(f);
	assert(*count == 59);
	assert(read_i32(f) == 86 && read_i32(f) == 32 && read_i32(f) == -16);
	return f;
}

int main(int argc, char** argv) {
	assert(argc == 2);
	fixture_dir = argv[1];
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	char path[256];
	test_fixture_dir("test_lightceil", path, sizeof path);
	assert(MKDIR(path) == 0);
	string_t dir;
	string_init_set_str(dir, path);
	struct server_world* w = &world;
	/* The loader supplies storage only. Every field used by the drain below
	 * is restored from the real seed-12345, 59-column production capture. */
	server_world_create(w, dir, WORLD_DIM_NETHER, 12345, true);
	string_clear(dir);
	uint32_t count;
	gzFile f = open_fixture("initial.gz", &count);
	for(uint32_t i = 0; i < count; i++) {
		int32_t x = read_i32(f), z = read_i32(f);
		read_exact(f, &record, sizeof record);
		struct server_chunk* c = NULL;
		assert(server_world_load_chunk(w, x, z, &c) && c);
		memcpy(c->ids, record.ids, sizeof record.ids);
		memcpy(c->lighting_sky, record.sky, sizeof record.sky);
		memcpy(c->lighting_torch, record.torch, sizeof record.torch);
		memcpy(c->heightmap, record.height, sizeof record.height);
	}
	assert(gzgetc(f) == -1 && gzclose(f) == Z_OK);
	assert(w->generation_light_n == 0);
	assert(w->light_seed_cap >= 1); /* the reserved page floor */
	*server_world_light_seed_at(w, 0) = (struct world_modification_entry){.x = 86, .y = 32, .z = -16};
	w->light_seed_n = 1;
	/* Exercise the ordinary pending-drain entry, its original ceiling, and
	 * its frontier construction. No test ceiling override or pacing. */
	bool ok = server_world_light_drain(w);
	struct server_world_light_drain_rec r;
	server_world_light_drain_last(&r);
	printf("LIGHTCEIL drained=%d reason=%u pops=%u frontier=%zu\n", ok,
		(unsigned)w->light_fault_reason, r.pops, w->light_frontier.index);
	assert(ok && !w->light_fault && !w->simulation_stopped);
	assert(!w->light_frontier_live && !w->light_seed_n && !w->light_frontier.index);
	f = open_fixture("beta-final.gz", &count);
	for(uint32_t i = 0; i < count; i++) {
		int32_t x = read_i32(f), z = read_i32(f);
		read_exact(f, &record, sizeof record);
		const struct server_chunk* c = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
		assert(c);
		assert(!memcmp(c->ids, record.ids, sizeof record.ids));
		assert(!memcmp(c->lighting_sky, record.sky, sizeof record.sky));
		assert(!memcmp(c->lighting_torch, record.torch, sizeof record.torch));
		assert(!memcmp(c->heightmap, record.height, sizeof record.height));
	}
	assert(gzgetc(f) == -1 && gzclose(f) == Z_OK);
	server_world_discard(w);
	test_fixture_dir_cleanup(path);
	printf("PASS LIGHTCEIL: all 59 columns match the original Beta JAR\n");
	return 0;
}
