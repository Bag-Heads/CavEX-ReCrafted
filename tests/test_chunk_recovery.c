/* fix012-1104 T4. Beta ChunkProvider.prepareChunk:34-65 regenerates a
 * failed load through the ordinary provider and neighbour population path.
 * ../mcb173-retromcp/minecraft/src/net/minecraft/src/ChunkProvider.java. */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>
#include "cNBT/nbt.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "platform/thread.h"
#include "platform/mem2.h"
#include "network/server_weather.h"
#include "game/client_session.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "item/items.h"
#include "entity/combat.h"
#include "tps_observer.h"
#include "network/entity_archive.h"
#include "network/region_archive.h"
#include "network/server_world.h"

static void corrupt_region(const char* dir, int dim, int x, int z) {
	char path[512];
	snprintf(path, sizeof path, "%s%s/region", dir, dim ? "/DIM-1" : "");
	if(dim) {
		char parent[512];
		snprintf(parent, sizeof parent, "%s/DIM-1", dir);
		assert(MKDIR(parent) == 0);
	}
	assert(MKDIR(path) == 0);
	snprintf(path, sizeof path, "%s%s/region/r.%d.%d.mcr", dir,
		dim ? "/DIM-1" : "", x >> 5, z >> 5);
	FILE* f = fopen(path, "wb");
	assert(f);
	uint8_t* bytes = calloc(3, REGION_SECTOR_SIZE);
	assert(bytes);
	size_t slot = (x & 31) + (z & 31) * 32;
	bytes[slot * 4 + 2] = 2;
	bytes[slot * 4 + 3] = 1;
	bytes[8195] = 3; /* length 3, invalid compression version 99 */
	bytes[8196] = 99;
	bytes[8197] = 0xAB;
	bytes[8198] = 0xCD;
	assert(fwrite(bytes, 3 * REGION_SECTOR_SIZE, 1, f) == 1);
	assert(fclose(f) == 0);
	free(bytes);
}

static void archive_faults(int dim, int x, int z) {
	char dir[256], path[512], q[512];
	test_fixture_dir("chunk_recovery_faults", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, dim, x, z);
	snprintf(path, sizeof path, "%s%s/region/r.%d.%d.mcr", dir,
		dim ? "/DIM-1" : "", x >> 5, z >> 5);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, x >> 5, z >> 5,
		dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD));
	struct server_chunk sc = {0};
	const size_t k = (x & 31) + (z & 31) * 32;
	const uint32_t claim = ra.offsets[k];
	for(unsigned fault = 3; fault <= 4; fault++) {
		region_archive_test_recovery_fault(fault);
		assert(!region_archive_get_chunk(&ra, x, z, &sc, NULL, NULL));
		assert(region_archive_result(&ra) == REGION_RESULT_TRANSIENT);
		assert(!region_archive_recover_chunk(&ra, x, z));
		assert(ra.offsets[k] == claim);
	}
	assert(!region_archive_get_chunk(&ra, x, z, &sc, NULL, NULL));
	assert(region_archive_result(&ra) == REGION_RESULT_CORRUPT);
	region_archive_test_recovery_fault(1);
	assert(!region_archive_recover_chunk(&ra, x, z));
	assert(ra.offsets[k] == claim);
	assert(!region_archive_get_chunk(&ra, x, z, &sc, NULL, NULL));
	region_archive_test_recovery_fault(2);
	assert(!region_archive_recover_chunk(&ra, x, z));
	assert(ra.offsets[k] == claim);
	assert(region_archive_destroy(&ra));
	assert(region_archive_create(&ra, name, x >> 5, z >> 5,
		dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD));
	assert(!region_archive_get_chunk(&ra, x, z, &sc, NULL, NULL));
	assert(region_archive_recover_chunk(&ra, x, z));
	assert(ra.offsets[k] == 0);
	assert(region_archive_destroy(&ra));
	snprintf(q, sizeof q, "%s/quarantine/%s/c.%d.%d.0.bin", dir,
		dim ? "DIM-1" : "DIM0", x, z);
	FILE* src = fopen(path, "rb"), *copy = fopen(q, "rb");
	assert(src && copy && fseek(src, 8192, SEEK_SET) == 0);
	for(size_t i = 0; i < 4096; i++) assert(fgetc(src) == fgetc(copy));
	assert(fgetc(copy) == EOF);
	assert(fclose(src) == 0 && fclose(copy) == 0);
	snprintf(q, sizeof q, "%s/quarantine/%s/c.%d.%d.1.bin", dir,
		dim ? "DIM-1" : "DIM0", x, z);
	assert(!fopen(q, "rb") && "verified quarantine must be reused after interruption");
	/* An unrecognised journal is BLOCKED, never guessed corrupt. */
	strcat(path, ".idx");
	FILE* f = fopen(path, "wb");
	assert(f && fputs("unverifiable", f) >= 0 && fclose(f) == 0);
	assert(!region_archive_create(&ra, name, x >> 5, z >> 5,
		dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD));
	assert(region_archive_result(&ra) == REGION_RESULT_BLOCKED);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}

static void content_classification(int dim, unsigned kind) {
	char dir[256], path[512];
	test_fixture_dir("chunk_content_class", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	const int x = -1, z = 32;
	corrupt_region(dir, dim, x, z);
	snprintf(path, sizeof path, "%s%s/region/r.-1.1.mcr", dir, dim ? "/DIM-1" : "");
	uint8_t record[4096] = {0};
	if(kind < 3) {
		record[3] = kind == 0 ? 0 : 3;
		record[4] = kind == 2 ? 2 : 99;
		if(kind == 1) { record[2] = 0x20; record[3] = 0; }
	} else {
		uint8_t nbt[128] = {10, 0, 0, 0};
		size_t n = 4;
		if(kind == 3) { nbt[0] = 255; n = 1; } /* bad NBT tag */
		if(kind >= 5) {
			const uint8_t level[] = {10,0,0,10,0,5,'L','e','v','e','l',0,0};
			memcpy(nbt, level, sizeof level); n = sizeof level;
		}
		if(kind >= 6) {
			/* Blocks present, coordinates disagree: BLOCKED, since Beta
			 * attempts relocation (McRegionChunkLoader.java:27-31). */
			const uint8_t schema[] = {10,0,0,10,0,5,'L','e','v','e','l',
				3,0,4,'x','P','o','s',0,0,0,0,
				3,0,4,'z','P','o','s',0,0,0,32,
				7,0,6,'B','l','o','c','k','s',0,0,0,0,0,0};
			memcpy(nbt, schema, sizeof schema); n = sizeof schema;
		}
		uLongf compressed = sizeof record - 5;
		assert(compress2(record + 5, &compressed, nbt, n, 6) == Z_OK);
		uint32_t len = (uint32_t)compressed + 1;
		record[0] = (uint8_t)(len >> 24); record[1] = (uint8_t)(len >> 16);
		record[2] = (uint8_t)(len >> 8); record[3] = (uint8_t)len; record[4] = 2;
	}
	FILE* f = fopen(path, "rb+");
	assert(f && fseek(f, 8192, SEEK_SET) == 0);
	assert(fwrite(record, sizeof record, 1, f) == 1 && fclose(f) == 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, -1, 1, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD));
	struct server_chunk sc = {0};
	assert(!region_archive_get_chunk(&ra, x, z, &sc, NULL, NULL));
	assert(region_archive_result(&ra) == (kind >= 6 ? REGION_RESULT_BLOCKED : REGION_RESULT_CORRUPT));
	if(kind >= 6) assert(!region_archive_recover_chunk(&ra, x, z));
	else assert(region_archive_recover_chunk(&ra, x, z));
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}

static void quarantine_failure(unsigned point, int dim) {
	char dir[256];
	test_fixture_dir("quarantine_failure", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, dim, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD));
	struct server_chunk sc = {0};
	assert(!region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
	uint32_t claim = ra.offsets[0];
	region_archive_test_recovery_fault(point);
	assert(!region_archive_recover_chunk(&ra, 0, 0));
	assert(region_archive_result(&ra) == REGION_RESULT_TRANSIENT && ra.offsets[0] == claim);
	assert(!region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
	assert(region_archive_recover_chunk(&ra, 0, 0));
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}

/* R1: repeated failed copies must not turn retries into disk exhaustion. */
static unsigned quarantine_files(const char* dir) {
	char path[512];
	snprintf(path, sizeof path, "%s/quarantine/DIM0", dir);
	DIR* d = opendir(path);
	if(!d) {
		assert(errno == ENOENT);
		return 0;
	}
	unsigned n = 0;
	struct dirent* e;
	while((e = readdir(d)))
		if(strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			n++;
	assert(closedir(d) == 0);
	return n;
}
static void retry_debris(void) {
	char dir[256];
	test_fixture_dir("recovery_r1_debris", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	for(unsigned point = 6; point <= 10; point++)
		for(unsigned i = 0; i < 32; i++) {
			struct server_chunk sc = {0};
			assert(!region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
			region_archive_test_recovery_fault(point);
			assert(!region_archive_recover_chunk(&ra, 0, 0));
			assert(ra.offsets[0] == 0x201);
			assert(quarantine_files(dir) == 0
				   && "failed quarantine attempt must remove ALL its files");
		}
	for(unsigned barrier = 1; barrier <= 3; barrier++) {
		struct server_chunk sc = {0};
		assert(!region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
		region_archive_test_fsync_fail_after(
			barrier + 1); /* sync, then bin/header/meta */
		assert(!region_archive_recover_chunk(&ra, 0, 0));
		assert(quarantine_files(dir) == 0 && ra.offsets[0] == 0x201);
	}
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts(
		"R1 repeated copy/flush/close/verify/allocation failures: zero debris");
}
static void absent_extent(void) {
	char dir[256], path[512];
	test_fixture_dir("recovery_r1_absent", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	snprintf(path, sizeof path, "%s/region/r.0.0.mcr", dir);
	FILE* f = fopen(path, "rb+");
	assert(f);
	const unsigned char claim[] = {0, 0, 4, 1};
	assert(fwrite(claim, 4, 1, f) == 1 && fclose(f) == 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	region_archive_test_recovery_fault(1);
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD)
		   && "past-EOF absent payload must not require quarantine storage");
	assert(ra.offsets[0] == 0 && quarantine_files(dir) == 0);
	region_archive_test_recovery_fault(0);
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}
static void failure_latches(void) {
	char dir[256];
	test_fixture_dir("recovery_r1_latches", dir, sizeof dir);
	bool deferred = region_archive_deferred_io_enabled();
	region_archive_deferred_io_enable(true);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	assert(region_archive_sync(&ra)); /* Start/drain the actual I/O worker. */
	for(unsigned i = 0; i < 2; i++) {
		if(i)
			ra.io_failed = true;
		else
			ra.rio_error_seen = true;
		assert(!region_archive_quarantine(&ra, 0, 0, "corrupt"));
		assert((i ? ra.io_failed : ra.rio_error_seen)
			   && "load recovery must retain earlier save failure");
		assert(!region_archive_sync(&ra)
			   && "checkpoint must still report earlier failure");
		assert(region_archive_sync(&ra));
	}
	assert(region_archive_destroy(&ra));
	region_archive_deferred_io_enable(deferred);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}
static void shortened_copy(void) {
	char dir[256], path[512];
	test_fixture_dir("recovery_r1_shortened", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	snprintf(path, sizeof path, "%s/region/r.0.0.mcr", dir);
	FILE* f = fopen(path, "rb+");
	assert(f);
#ifdef _WIN32
	assert(_chsize(_fileno(f), 8199) == 0);
#else
	assert(ftruncate(fileno(f), 8199) == 0);
#endif
	assert(fclose(f) == 0);
	assert(!region_archive_quarantine(&ra, 0, 0, "copy_shrank")
		   && "short copy of a previously complete indexed allocation is not "
			  "verified evidence");
	assert(ra.offsets[0] == 0x201 && quarantine_files(dir) == 0);
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
}

static void discard_refusal_notices(struct server_local* s) {
	while(s->chunk_load_notices) {
		struct server_chunk_load_notice* next = s->chunk_load_notices->next;
		free(s->chunk_load_notices);
		s->chunk_load_notices = next;
	}
}
/* World unload retains session storage for the next load. These fixtures
 * instead retire the server, and may initialize the same storage again. */
static void discard_test_session(struct server_local* s) {
	assert(!s->thread_started && !s->player.has_pos);
	server_local_shutdown(s);
	discard_refusal_notices(s);
	region_pool_destroy(&s->region_pool);
	server_world_populate_scratch_destroy(s->world_populate_scratch);
	s->world_populate_scratch = NULL;
	inventory_destroy(&s->player.inventory, &s->player);
	server_local_entity_sections_reset(s);
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++) {
		if(s->entity_sections_ready[k]) {
			dict_entity_sections_clear(s->entity_sections[k]);
			s->entity_sections_ready[k] = false;
		}
		dict_autosave_saved_clear(s->autosave_saved_this_epoch_w[k]);
	}
	dict_entity_clear(s->entities);
	dict_autosave_saved_clear(s->autosave_saved_this_epoch);
	mem2_free(s->entity_tick_keys);
	mem2_free(s->entity_query_refs);
	mem2_free(s->residency);
	server_weather_bolts_destroy(s);
	piston_moving_store_destroy(&s->piston_moving);
	te_grow_ctx_free(&s->te_grow);
	string_clear(s->level_name);
}
static unsigned failures;
static unsigned refused_notices;
static bool observe_initial_reset, initial_reset_seen;
static bool transition_begin_seen;
static unsigned failures_before_reset;
static char failure_reason[128];
static void failure_observer(const struct client_rpc* call, void* unused) {
	(void)unused;
	if(call->type == CRPC_BEGIN_WORLD_SWITCH) transition_begin_seen = true;
	if(observe_initial_reset && call->type == CRPC_WORLD_RESET) {
		initial_reset_seen = true;
		return;
	}
	if(call->type == CRPC_HUD_MESSAGE) {
		assert(!strcmp(call->payload.hud_message,
			"A damaged chunk could not load; it was kept safe"));
		refused_notices++;
	}
	if(call->type != CRPC_LOAD_FAILED)
		return;
	if(observe_initial_reset && !initial_reset_seen) {
		failures_before_reset++;
		return;
	}
	failures++;
	snprintf(failure_reason, sizeof failure_reason, "%s",
			 call->payload.load_failed_reason);
}
/* R2: refusals belong to a dimension/coordinate, never the whole session. */
static void bounded_load_failure(unsigned point, bool opening,
	bool initial, bool secondary) {
	char dir[256], path[512];
	test_fixture_dir("recovery_r2_bounded", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	snprintf(path, sizeof path, "%s/region/r.0.0.mcr", dir);
	if(opening) {
		FILE* f = fopen(path, "rb+");
		assert(f && fwrite((unsigned char[]) {0, 0, 2, 2}, 4, 1, f) == 1
			   && fclose(f) == 0);
	}
	static struct server_local local;
	memset(&local, 0, sizeof local);
	local.player.finished_loading = !initial;
	/* A later portal/respawn can clear finished_loading again. */
	local.input_epoch_counter = initial ? 0 : 1;
	local.world_entry_pending = initial;
	local.world_entry_reset_queued = initial;
	if(!initial && opening) local.player.finished_loading = false;
	string_t name;
	string_init_set_str(name, dir);
	struct server_world w;
	server_world_create(&w, name, WORLD_DIM_OVERWORLD, 42, false);
	w.session = &local;
	w.world_index = secondary ? 1 : 0;
	bool terminal_allowed = initial && !secondary;
	failures = 0;
	refused_notices = 0;
	failure_reason[0] = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned i = 0; i < 8; i++) {
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(point);
		assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc) && !sc);
		assert(!local.load_failure_terminal && "one bad chunk must not stop the session");
		assert(failures == (!terminal_allowed || point == 14 || i < 2 ? 0u : 1u)
			&& "runtime/secondary refusals must never send the terminal client RPC");
		assert(refused_notices == (initial || point == 14 || i < 2 ? 0u : 1u)
			&& "one runtime warning per refused chunk, never transient errors");
		/* Keep the same session attached even AFTER the reason card. */
		region_archive_test_recovery_fault(0);
		assert(server_world_test_load_structural_chunk(&w, (opening ? 32 : 1) + (int)i, 0, &sc) && sc);
		w.current_tick += 72000;
	}
	if(point != 14 && terminal_allowed) {
		assert(strstr(failure_reason, "quarantine_io"));
		assert(strstr(failure_reason, point == 12 ? strerror(EROFS) : strerror(ENOSPC)));
	}
	assert(!server_world_is_chunk_loaded(&w, 0, 0) && quarantine_files(dir) == 0);
	FILE* f = fopen(path, "rb");
	unsigned char claim[4];
	assert(f && fread(claim, 4, 1, f) == 1 && claim[2] == 2
		   && claim[3] == (opening ? 2 : 1) && fclose(f) == 0);
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	server_world_discard(&w);
	discard_refusal_notices(&local);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	printf("R2 %s point=%u: 8 refusals, %u card(s), neighbours load, original retained\n",
		   opening ? "open" : "record", point, failures);
}
static void transient_load_failures(void) {
	char dir[256];
	test_fixture_dir("recovery_r2_oom", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct server_world w;
	server_world_create(&w, name, WORLD_DIM_OVERWORLD, 42, false);
	static struct server_local local;
	memset(&local, 0, sizeof local);
	local.player.finished_loading = true;
	w.session = &local;
	struct region_archive* ra = server_world_chunk_region(&w, 0, 0);
	assert(ra);
	failures = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned i = 0; i < 5; i++) {
		/* Inject ENOMEM at the real record allocation seam, across chunks
		 * and hours of session time, interspersed with successful loads. */
		ra->offsets[i] = 0x201;
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(4);
		assert(!server_world_test_load_structural_chunk(&w, (int)i, 0, &sc) && !sc);
		assert(!failures && !local.load_failure_terminal);
		assert(server_world_test_load_structural_chunk(&w, 16 + (int)i, 0, &sc) && sc);
		w.current_tick += 72000;
	}
	/* OOM inside quarantine must also remain transient. */
	for(unsigned i = 0; i < 5; i++) {
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(9);
		assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc) && !sc);
		assert(!failures && !local.load_failure_terminal);
	}
	/* Ordinary read I/O also never spends the preservation budget. */
	for(unsigned i = 0; i < 5; i++) {
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(3);
		assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc) && !sc);
		assert(!failures && !local.load_failure_terminal);
	}
	region_archive_test_recovery_fault(0);
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	server_world_discard(&w);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts("R2 5 OOM across chunks/time + 5 quarantine OOM + 5 read I/O: no card, session retries");
}
static void refusal_isolation(void) {
	char dir[256];
	test_fixture_dir("recovery_r2_isolation", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	corrupt_region(dir, 1, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct server_world worlds[2];
	static struct server_local local;
	memset(&local, 0, sizeof local);
	local.world_entry_pending = true;
	local.world_entry_reset_queued = true;
	for(unsigned dim = 0; dim < 2; dim++) {
		server_world_create(&worlds[dim], name,
			dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD, 42, false);
		worlds[dim].session = &local;
		struct region_archive* ra = server_world_chunk_region(&worlds[dim], 0, 0);
		assert(ra);
		ra->offsets[1] = ra->offsets[0];
	}
	failures = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned attempt = 0; attempt < 3; attempt++) {
		for(unsigned dim = 0; dim < 2; dim++) for(int x = 0; x < 2; x++) {
			struct server_chunk* sc = NULL;
			region_archive_test_recovery_fault(12);
			assert(!server_world_test_load_structural_chunk(&worlds[dim], x, 0, &sc));
			assert(failures == (attempt < 2 ? 0u : dim * 2 + (unsigned)x + 1));
			assert(!local.load_failure_terminal);
		}
	}
	region_archive_test_recovery_fault(0);
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	for(unsigned dim = 0; dim < 2; dim++) server_world_discard(&worlds[dim]);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts("R2 2 coordinates x 2 dimensions: independent 3-refusal budgets/cards");
}
static void refusal_reset(bool disk_success, bool runtime) {
	char dir[256];
	test_fixture_dir("recovery_r2_reset", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct server_world w;
	server_world_create(&w, name, WORLD_DIM_OVERWORLD, 42, false);
	static struct server_local local;
	memset(&local, 0, sizeof local);
	local.world_entry_pending = !runtime;
	local.world_entry_reset_queued = !runtime;
	local.player.finished_loading = runtime;
	local.input_epoch_counter = runtime ? 1 : 0;
	w.session = &local;
	failures = refused_notices = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned cycle = 0; cycle < 2; cycle++) {
		for(unsigned i = 0; i < 2; i++) {
			struct server_chunk* sc = NULL;
			region_archive_test_recovery_fault(12);
			assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc) && !sc);
			assert(failures == 0 && "successful load/generation resets this chunk's budget");
		}
		region_archive_test_recovery_fault(0);
		struct region_archive* ra = server_world_chunk_region(&w, 0, 0);
		assert(ra);
		if(disk_success) {
			struct server_chunk good = {0};
			assert(server_chunk_arrays_alloc(&good));
			memset(good.ids, 1, 32768);
			memset(good.metadata, 0, 16384);
			memset(good.lighting_sky, 0, 16384);
			memset(good.lighting_torch, 0, 16384);
			memset(good.heightmap, 0, 256);
			struct chunk_tile_entities te = {.legacy_flat_complete = true};
			struct chunk_entities entities = {0};
			assert(region_archive_set_chunk(ra, 0, 0, &good, &te, &entities));
			server_chunk_arrays_free(&good);
		}
		struct server_chunk* sc = NULL;
		assert(server_world_test_load_structural_chunk(&w, 0, 0, &sc) && sc);
		/* A later refusal at the SAME coordinates starts fresh. Select the
		 * retained original extent and evict only this test's resident copy. */
		server_world_chunk_destroy(sc);
		server_world_chunk_cache_invalidate(&w);
		dict_server_chunks_erase(w.chunks, S_CHUNK_ID(0, 0));
		ra->offsets[0] = 0x201;
		ra->recovered[0] &= ~UINT32_C(1);
		/* This is newly damaged content, not the already verified evidence
		 * which legitimately remains reusable even on a read-only card. */
		assert(fseek(ra->file, 8198, SEEK_SET) == 0);
		assert(fputc(0xD0 + (int)cycle, ra->file) != EOF && fflush(ra->file) == 0);
	}
	for(unsigned i = 0; i < 3; i++) {
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(12);
		assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc));
		assert(failures == (!runtime && i == 2 ? 1u : 0u));
		assert(refused_notices == (runtime && i == 2 ? 1u : 0u));
	}
	/* Repair after an already-published card must recover and start fresh too. */
	region_archive_test_recovery_fault(0);
	struct server_chunk* recovered = NULL;
	assert(server_world_test_load_structural_chunk(&w, 0, 0, &recovered) && recovered);
	server_world_chunk_destroy(recovered);
	server_world_chunk_cache_invalidate(&w);
	dict_server_chunks_erase(w.chunks, S_CHUNK_ID(0, 0));
	struct region_archive* ra = server_world_chunk_region(&w, 0, 0);
	ra->offsets[0] = 0x201;
	ra->recovered[0] &= ~UINT32_C(1);
	assert(fseek(ra->file, 8198, SEEK_SET) == 0);
	assert(fputc(0xD2, ra->file) != EOF && fflush(ra->file) == 0);
	for(unsigned i = 0; i < 3; i++) {
		struct server_chunk* sc = NULL;
		region_archive_test_recovery_fault(12);
		assert(!server_world_test_load_structural_chunk(&w, 0, 0, &sc));
		assert(failures == (runtime ? 0u : i == 2 ? 2u : 1u));
		assert(refused_notices == (runtime ? 1u : 0u)
			&& "successful recovery must not repeat a chunk/session warning");
	}
	region_archive_test_recovery_fault(0);
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	server_world_discard(&w);
	discard_refusal_notices(&local);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	printf("R2 writable again: successful %s resets budget before/after card; next cards at 3\n",
		   disk_success ? "disk load" : "generation");
}
static void runtime_notice_session(void) {
	char dir[256];
	test_fixture_dir("recovery_notice_session", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	corrupt_region(dir, 1, 0, 0);
	static struct server_local local;
	memset(&local, 0, sizeof local);
	local.player.finished_loading = true;
	local.input_epoch_counter = 1;
	string_t name;
	string_init_set_str(name, dir);
	failures = refused_notices = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned pass = 0; pass < 4; pass++) {
		struct server_world w;
		server_world_create(&w, name,
			pass < 2 ? WORLD_DIM_OVERWORLD : WORLD_DIM_NETHER, 42, false);
		w.session = &local;
		struct region_archive* ra = server_world_chunk_region(&w, 0, 0);
		assert(ra);
		ra->offsets[1] = ra->offsets[0];
		for(int x = 0; x < 2; x++) {
			for(unsigned attempt = 0; attempt < 5; attempt++) {
				region_archive_test_recovery_fault(12);
				struct server_chunk* sc = NULL;
				assert(!server_world_test_load_structural_chunk(&w, x, 0, &sc) && !sc);
			}
			assert(!failures);
			assert(refused_notices == (pass == 0 ? (unsigned)x + 1
				: pass == 1 ? 2u : pass == 2 ? (unsigned)x + 3 : 4u));
		}
		region_archive_test_recovery_fault(0);
		clin_drain_discard();
		server_world_discard(&w);
	}
	clin_test_set_rpc_observer(NULL, NULL);
	discard_refusal_notices(&local);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts("PASS runtime warnings: one per coordinate/dimension/session across world recreation");
}
static void incomplete_limits(void) {
	region_archive_recovery_session_begin();
	char dir[256], q[512];
	test_fixture_dir("recovery_r1_limits", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	snprintf(q, sizeof q, "%s/quarantine", dir);
	assert(MKDIR(q) == 0);
	snprintf(q, sizeof q, "%s/quarantine/DIM0", dir);
	assert(MKDIR(q) == 0);
	/* Orphan companions and non-contiguous indices must count too. */
	snprintf(q, sizeof q, "%s/quarantine/DIM0/c.0.0.7.bin.header", dir);
	FILE* f = fopen(q, "wb");
	assert(f && fputs("orphan", f) >= 0 && fclose(f) == 0);
	snprintf(q, sizeof q, "%s/quarantine/DIM0/c.0.0.19.bin", dir);
	f = fopen(q, "wb");
	assert(f && fputs("partial", f) >= 0 && fclose(f) == 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	for(unsigned i = 0; i < 24; i++) {
		assert(!region_archive_quarantine(&ra, 0, 0, "incomplete"));
		assert(quarantine_files(dir) == 2 && ra.offsets[0] == 0x201);
	}
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	region_archive_recovery_session_begin();
	char kept[256];
	test_fixture_dir("recovery_r1_reuse_at_limit", kept, sizeof kept);
	assert(MKDIR(kept) == 0);
	corrupt_region(kept, 0, 0, 0);
	string_init_set_str(name, kept);
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	assert(region_archive_quarantine(&ra, 0, 0, "verified"));
	assert(region_archive_destroy(&ra));
	string_clear(name);
	/* A single debris set per DIFFERENT chunk consumes the session budget. */
	for(unsigned i = 0; i < 16; i++) {
		test_fixture_dir("recovery_r1_session", dir, sizeof dir);
		assert(MKDIR(dir) == 0);
		corrupt_region(dir, 0, 0, 0);
		snprintf(q, sizeof q, "%s/quarantine", dir);
		assert(MKDIR(q) == 0);
		snprintf(q, sizeof q, "%s/quarantine/DIM0", dir);
		assert(MKDIR(q) == 0);
		snprintf(q, sizeof q, "%s/quarantine/DIM0/c.0.0.9.bin", dir);
		f = fopen(q, "wb");
		assert(f && fputs("partial", f) >= 0 && fclose(f) == 0);
		string_init_set_str(name, dir);
		assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
		bool ok = region_archive_quarantine(&ra, 0, 0, "session_limit");
		assert(ok == (i < 15));
		assert(quarantine_files(dir) == (i < 15 ? 4u : 1u));
		assert(region_archive_destroy(&ra));
		string_clear(name);
		test_fixture_dir_cleanup(dir);
	}
	/* The exhausted session still reuses verified immutable evidence. */
	string_init_set_str(name, kept);
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	assert(region_archive_quarantine(&ra, 0, 0, "verified"));
	assert(quarantine_files(kept) == 3);
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(kept);
	region_archive_recovery_session_begin();
	puts("R1 incomplete evidence: chunk/session limits refuse with no new "
		 "files");
}
static uint32_t after_sync_claim;
static void healthy_after_sync(struct region_archive* ra) {
	/* Model publication reconciliation choosing the previous good record. Both
	 * on-disk payloads are real; only the selected in-memory claim changes. */
	ra->offsets[0] = after_sync_claim;
	region_archive_test_recovery_synced = NULL;
}
static void recheck_after_sync(void) {
	char dir[256];
	test_fixture_dir("recovery_r1_recheck", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	struct server_chunk good = {0};
	assert(server_chunk_arrays_alloc(&good));
	memset(good.ids, 1, 32768);
	memset(good.metadata, 0, 16384);
	memset(good.lighting_sky, 0, 16384);
	memset(good.lighting_torch, 0, 16384);
	memset(good.heightmap, 0, 256);
	/* A real journalled replacement leaves the old raw extent untouched. */
	struct chunk_tile_entities te = {.legacy_flat_complete = true};
	struct chunk_entities entities = {0};
	assert(region_archive_set_chunk(&ra, 0, 0, &good, &te, &entities));
	after_sync_claim = ra.offsets[0];
	ra.offsets[0] = 0x201;
	struct server_chunk sc = {0};
	assert(!region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
	region_archive_test_recovery_synced = healthy_after_sync;
	assert(!region_archive_recover_chunk(&ra, 0, 0));
	assert(ra.offsets[0] == after_sync_claim
		   && region_archive_result(&ra) == REGION_RESULT_OK);
	assert(region_archive_get_chunk(&ra, 0, 0, &sc, NULL, NULL));
	server_world_chunk_destroy(&sc);
	server_chunk_arrays_free(&good);
	assert(region_archive_destroy(&ra));
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts("R1 post-sync current slot re-read: healthy record retained");
}
static void zero_record_save(void) {
	char dir[256], path[512];
	test_fixture_dir("recovery_r1_zero", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	corrupt_region(dir, 0, 0, 0);
	snprintf(path, sizeof path, "%s/region/r.0.0.mcr", dir);
	FILE* f = fopen(path, "rb+");
	assert(f);
	unsigned char zero[4096] = {0};
	assert(fseek(f, 8192, SEEK_SET) == 0 && fwrite(zero, sizeof zero, 1, f) == 1
		   && fclose(f) == 0);
	string_t name;
	string_init_set_str(name, dir);
	struct server_world w;
	server_world_create(&w, name, WORLD_DIM_OVERWORLD, 42, false);
	assert(!w.local);
	struct region_archive ra;
	assert(region_archive_create(&ra, name, 0, 0, WORLD_DIM_OVERWORLD));
	struct server_chunk good = {0};
	assert(server_chunk_arrays_alloc(&good));
	memset(good.ids, 1, 32768);
	memset(good.metadata, 0, 16384);
	memset(good.lighting_sky, 0, 16384);
	memset(good.lighting_torch, 0, 16384);
	memset(good.heightmap, 0, 256);
	assert(region_archive_set_chunk(&ra, 0, 0, &good, NULL, NULL));
	assert(quarantine_files(dir) == 0 && !ra.last_save_recovered);
	struct server_chunk back = {0};
	assert(region_archive_get_chunk(&ra, 0, 0, &back, NULL, NULL));
	assert(back.ids[0] == 1);
	server_world_chunk_destroy(&back);
	server_chunk_arrays_free(&good);
	assert(region_archive_destroy(&ra));
	server_world_discard(&w);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	puts("R1 all-zero reserved record without local snapshot: save/readback "
		 "PASS, no quarantine");
}
static unsigned notices;
static char notice[128];
static void notice_observer(const struct client_rpc* call, void* unused) {
	(void)unused;
	if(call->type != CRPC_HUD_MESSAGE) return;
	notices++;
	memcpy(notice, call->payload.hud_message, sizeof notice);
}
static void notice_test(void) {
	static struct server_local s;
	s.player.has_pos = s.player.finished_loading = true;
	s.worlds[0].chunks_ready = s.worlds[1].chunks_ready = true;
	s.worlds[0].current_tick = 100;
	s.worlds[0].recovery_last_tick = 60;
	s.worlds[0].recovery_rebuilt = 3;
	clin_test_set_rpc_observer(notice_observer, NULL);
	server_local_recovery_notice(&s);
	assert(notices == 1 && !strcmp(notice,
		"3 damaged chunks were rebuilt; copies kept in quarantine"));
	server_local_recovery_notice(&s);
	assert(notices == 1);
	s.worlds[0].recovery_rebuilt++;
	s.worlds[0].current_tick = s.worlds[0].recovery_last_tick = 101;
	server_local_recovery_notice(&s);
	assert(notices == 1);
	s.worlds[0].current_tick = 121;
	server_local_recovery_notice(&s);
	assert(notices == 2 && !strcmp(notice,
		"1 damaged chunks were rebuilt; copies kept in quarantine"));
	assert(sizeof(((struct client_session*)0)->hud_message) == sizeof notice);
	assert(sizeof(((struct client_session*)0)->hud_queue[0]) == sizeof notice);
	assert(sizeof(((struct client_session*)0)->local_admit.hud[0]) == sizeof notice);
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
}

static struct server_local oracle_session;
static int load_test_drain;
static void* load_test_consume(void* unused) {
	(void)unused;
	while(__atomic_load_n(&load_test_drain, __ATOMIC_SEQ_CST)) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}
static void second_world_load(bool spawn_probe) {
	static struct server_local sessions[2];
	struct server_local* s = &sessions[spawn_probe ? 1 : 0];
	char good[128], damaged[128];
	test_fixture_dir("recovery_second_good", good, sizeof good);
	test_fixture_dir("recovery_second_damaged", damaged, sizeof damaged);
	assert(MKDIR(good) == 0 && MKDIR(damaged) == 0);
	server_local_test_create_without_thread(s, false, false, false, false,
		false, true, false);
	struct thread drain;
	__atomic_store_n(&load_test_drain, 1, __ATOMIC_SEQ_CST);
	assert(thread_create(&drain, load_test_consume, NULL, 64));
	string_t name;
	string_init(name);
	for(unsigned world = 0; world < 2; world++) {
		string_set_str(name, world ? damaged : good);
		struct level_archive la;
		assert(level_archive_create_new(&la, name, 4242,
			(vec3) {8.5f, 4.0f + PLAYER_EYE_HEIGHT, 8.5f}));
		/* Saved-player entry: no first-join spawn probe loads the centre
		 * before this test owns its three streaming refusals-> */
		assert(level_archive_write_player(&la,
			(vec3) {8.5f, 4.0f + PLAYER_EYE_HEIGHT, 8.5f},
			(vec2) {0, 0}, NULL, WORLD_DIM_OVERWORLD));
		int64_t played = world && spawn_probe ? 0 : 1;
		assert(level_archive_write(&la, LEVEL_LAST_PLAYED, &played));
		level_archive_destroy(&la);
		if(world) corrupt_region(damaged, 0, 0, 0);
		if(world && spawn_probe) {
			/* A real, persistent refusal through the synchronous first-join
			 * probe: quarantine cannot be a directory while this file exists. */
			char blocked[256];
			snprintf(blocked, sizeof blocked, "%s/quarantine", damaged);
			FILE* f = fopen(blocked, "wb");
			assert(f && fputs("blocked quarantine", f) >= 0 && fclose(f) == 0);
			observe_initial_reset = true;
			initial_reset_seen = false;
			failures = failures_before_reset = refused_notices = 0;
			clin_test_set_rpc_observer(failure_observer, NULL);
		}
		assert(server_local_load_world_impl(s, name));
		if(world && spawn_probe) {
			assert(initial_reset_seen);
			assert(failures_before_reset == 0
				&& "first-join failure must follow WORLD_RESET, which clears earlier cards");
		}
		if(!world) {
			for(unsigned tick = 0; tick < 512 && !s->player.finished_loading; tick++) {
				server_local_test_update_once(s);
				/* Match test_portal_travel's real-load harness: production
				 * gives the client a drain window between server ticks-> */
				for(unsigned waited = 0; !clin_rpc_headroom(1); waited++) {
					assert(waited < 5000 && "first-load client drain stalled");
					thread_msleep(1);
				}
			}
			if(!s->player.finished_loading) {
				size_t sent = 0;
				dict_server_chunks_it_t it;
				dict_server_chunks_it(it, s->worlds[0].chunks);
				while(!dict_server_chunks_end_p(it)) {
					sent += dict_server_chunks_cref(it)->value.sent;
					dict_server_chunks_next(it);
				}
				fprintf(stderr, "first-load diagnostic: ticks=%d chunks=%zu sent=%zu center=%d light=%d headroom=%d epoch=%u pending=%u\n",
					s->load_wait_ticks, dict_server_chunks_size(s->worlds[0].chunks), sent,
					server_world_is_chunk_sent(&s->worlds[0], 0, 0),
					server_world_light_pending(&s->worlds[0]), clin_rpc_headroom(1),
					s->input_epoch_counter, s->input_ack_pending);
			}
			assert(s->player.finished_loading && s->input_epoch_counter != 0);
			assert(!s->world_entry_pending && "first input handoff closes entry");
			printf("first-load handoff: ticks=%d epoch=%u headroom=%d\n",
				s->load_wait_ticks, s->input_epoch_counter, clin_rpc_headroom(1));
			struct server_rpc ack = {.type = SRPC_INPUT_READY,
				.payload.input_ready.epoch = s->input_epoch_counter};
			server_local_test_process_rpc(s, &ack);
			assert(s->input_ack_pending == 0);
			assert(server_local_unload_world_impl(s, false));
			continue;
		}
		/* Same initialized server, nonzero boot-wide counter, fresh menu load.
		 * Slot 0 is the explicitly created Overworld fixture above.
		 * The real refusal decision must send its card at attempt 3. */
		assert(s->input_epoch_counter != 0 && !s->player.finished_loading);
		if(!spawn_probe) {
			failures = refused_notices = 0;
			clin_test_set_rpc_observer(failure_observer, NULL);
		}
		for(unsigned attempt = 0; attempt < 3; attempt++) {
			if(!spawn_probe) region_archive_test_recovery_fault(12);
			struct server_chunk* sc = NULL;
			assert(!server_world_test_load_structural_chunk(&s->worlds[0], 0, 0, &sc) && !sc);
			assert(failures == (spawn_probe || attempt == 2 ? 1u : 0u)
				&& "second world must fail fast instead of waiting for watchdog");
		}
		assert(refused_notices == 0 && s->load_wait_ticks < 20);
		clin_test_set_rpc_observer(NULL, NULL);
		observe_initial_reset = false;
		region_archive_test_recovery_fault(0);
		assert(server_local_unload_world_impl(s, false));
	}
	string_clear(name);
	__atomic_store_n(&load_test_drain, 0, __ATOMIC_SEQ_CST);
	thread_join(&drain);
	discard_test_session(s);
	test_fixture_dir_cleanup(good);
	test_fixture_dir_cleanup(damaged);
	printf("PASS second world in one boot: %s centre refusal sends LOAD_FAILED after WORLD_RESET, within 3 streaming attempts\n",
		spawn_probe ? "first-join probe" : "saved-player");
}
static void* consume(void* unused) {
	(void)unused;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}
static void oracle_compare(gzFile f, struct server_world* w, int x, int z) {
	static uint8_t raw[82176];
	assert(gzread(f, raw, sizeof raw) == sizeof raw);
	struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
	if(!sc) printf("recovery oracle missing lookup dim=%d chunk=(%d,%d) size=%zu\n",
		(int)w->dimension, x, z, dict_server_chunks_size(w->chunks));
	if(sc) for(size_t i = 0; i < 49152; i++) {
		uint8_t got = i < 32768 ? sc->ids[i] : sc->metadata[i - 32768];
		if(got != raw[i]) {
			printf("recovery oracle first difference dim=%d chunk=(%d,%d) byte=%zu got=%u expected=%u\n",
				(int)w->dimension, x, z, i, got, raw[i]);
			break;
		}
	}
	assert(sc && !memcmp(sc->ids, raw, 32768) && !memcmp(sc->metadata, raw + 32768, 16384)
		&& "recovery/missing load + population must match original Beta jar fixture");
}
static void recovery_oracle(const char* fixture) {
	/* Same seed/order as test_worldgen_jar_parity and the external JNI capture.
	 * The missing-chunk arm already has a matched Beta fixture; replace its
	 * (-1,-1) disk input with corruption and compare EVERY load/populate phase. */
	gzFile ref = gzopen(fixture, "rb");
	assert(ref);
	struct thread drain;
	assert(thread_create(&drain, consume, NULL, 64));
	for(int dim = 0; dim < 2; dim++) {
		char dir[256];
		test_fixture_dir("chunk_recovery_jar", dir, sizeof dir);
		assert(MKDIR(dir) == 0);
		corrupt_region(dir, dim, -1, -1);
		memset(&oracle_session, 0, sizeof oracle_session);
		dict_entity_init(oracle_session.entities);
		string_t name;
		string_init_set_str(name, dir);
		struct server_world* w = &oracle_session.worlds[0];
		server_world_create(w, name, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD, 4242, false);
		w->session = w->local = &oracle_session;
		jrand_set_seed(&w->rand, 4242);
		for(int x = -9; x <= 13; x++) for(int z = -9; z <= 13; z++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(w, x, z, &sc) && sc);
			oracle_compare(ref, w, x, z);
		}
		for(int phase = 1; phase <= 2; phase++) {
			if(phase == 2) assert(server_world_light_drain(w));
			for(int x = -9; x <= 13; x++) for(int z = -9; z <= 13; z++)
				oracle_compare(ref, w, x, z);
		}
		assert(w->recovery_rebuilt == 1);
		server_world_discard(w);
		dict_entity_clear(oracle_session.entities);
		string_clear(name);
		test_fixture_dir_cleanup(dir);
	}
	assert(gzclose(ref) == Z_OK);
	puts("recovery oracle: Beta IDs + metadata identical, 3174 matched snapshots");
}

/* C1: run actual archive refusal and terminal-load policy at attempt 3, with
 * gameplay's entry flag already retired. Save data must remain untouched. */
extern bool server_local_test_poll_center_load_failure(struct server_local* s);
extern bool server_local_test_poll_ready_center_load_failure(struct server_local* s);
extern void server_local_test_begin_load_transition(struct server_local* s,
	enum server_world_switch_phase phase);
static void transition_refusal(void) {
	for(unsigned route = 0; route < 2; route++) {
		char dir[256];
		test_fixture_dir("sweep_transition", dir, sizeof dir);
		assert(MKDIR(dir) == 0);
		corrupt_region(dir, 0, 0, 0);
		char original_path[512];
		snprintf(original_path, sizeof original_path, "%s/region/r.0.0.mcr", dir);
		unsigned char before[12288], after[12288];
		FILE* original = fopen(original_path, "rb");
		assert(original && fread(before, sizeof before, 1, original) == 1);
		assert(fclose(original) == 0);
		string_t name;
		string_init_set_str(name, dir);
		static struct server_local local;
		memset(&local, 0, sizeof local);
		server_world_create(&local.worlds[0], name, WORLD_DIM_OVERWORLD, 42, false);
		local.worlds[0].session = &local;
		local.world_switch_phase = route == 0 ? SERVER_WORLD_SWITCH_PORTAL
			: SERVER_WORLD_SWITCH_DEATH;
		local.player.has_pos = true;
		local.input_epoch_counter = 9;
		failures = 0;
		clin_test_set_rpc_observer(failure_observer, NULL);
		for(unsigned i = 0; i < 3; i++) {
			struct server_chunk* sc = NULL;
			region_archive_test_recovery_fault(12);
			assert(!server_world_test_load_structural_chunk(&local.worlds[0], 0, 0, &sc));
			local.load_wait_ticks = i + 1;
			if(i == 2) {
				local.player.x = 32.5; /* a refused neighbour cannot fail the centre */
				assert(!server_local_test_poll_center_load_failure(&local));
				local.player.x = 0;
				local.player.finished_loading = true;
				assert(!server_local_test_poll_center_load_failure(&local));
				local.player.finished_loading = false;
				local.world_entry_pending = true;
				assert(!server_local_test_poll_center_load_failure(&local));
				local.world_entry_pending = false;
				assert(!server_local_test_poll_ready_center_load_failure(&local));
				server_world_create(&local.worlds[1], name, WORLD_DIM_NETHER, 42, false);
				local.worlds[1].session = &local;
				local.player.world_slot = 1;
				assert(!server_local_test_poll_center_load_failure(&local));
				local.player.world_slot = 0;
				server_world_discard(&local.worlds[1]);
			}
			bool stopped = server_local_test_poll_center_load_failure(&local);
			assert(stopped == (i == 2));
			assert(failures == (i == 2 ? 1u : 0u));
		}
		assert(local.load_failure_terminal && quarantine_files(dir) == 0);
		assert(strstr(failure_reason, "Dimension 0 chunk (0,0): quarantine_io"));
		assert(server_local_test_poll_center_load_failure(&local) && failures == 1);
		original = fopen(original_path, "rb");
		assert(original && fread(after, sizeof after, 1, original) == 1);
		assert(fgetc(original) == EOF && fclose(original) == 0);
		assert(memcmp(before, after, sizeof before) == 0);
		clin_test_set_rpc_observer(NULL, NULL);
		clin_drain_discard();
		server_world_discard(&local.worlds[0]);
		discard_refusal_notices(&local);
		string_clear(name);
		test_fixture_dir_cleanup(dir);
	}
	puts("PASS C1: legacy death/portal centre policy fails after 3 attempts; original bytes retained");
}

/* Integration of the real BEGIN -> load/WORLD_RESET -> streaming-update
 * caller at a nonzero destination. Full travel selection/portal placement
 * and the split-host transaction have their own suites, not this fixture. */
static void transition_update_refusal(void) {
	for(unsigned route = 0; route < 2; route++) {
		char dir[256], file[512], blocker[512];
		test_fixture_dir("sweep_transition_update", dir, sizeof dir);
		assert(MKDIR(dir) == 0);
		string_t name; string_init_set_str(name, dir);
		enum world_dim dim = route == 0 ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
		struct level_archive level;
		vec3 destination = {32.5f, 65.0f, -16.5f};
		assert(level_archive_create_new(&level, name, 42, destination));
		assert(level_archive_write_player(&level, destination, (vec2){0,0}, NULL, dim));
		int64_t played = 1;
		assert(level_archive_write(&level, LEVEL_LAST_PLAYED, &played));
		assert(level_archive_save(&level)); level_archive_discard(&level);
		corrupt_region(dir, dim == WORLD_DIM_NETHER, 2, -2);
		snprintf(file, sizeof file, "%s%s/region/r.0.-1.mcr", dir,
			dim == WORLD_DIM_NETHER ? "/DIM-1" : "");
		unsigned char before[12288], after[12288];
		FILE* f = fopen(file, "rb");
		assert(f && fread(before, sizeof before, 1, f) == 1 && fclose(f) == 0);
		snprintf(blocker, sizeof blocker, "%s/quarantine", dir);
		f = fopen(blocker, "wb");
		assert(f && fputs("refuse recovery directory", f) >= 0 && fclose(f) == 0);
		static struct server_local local;
		server_local_test_create_without_thread(&local, false, false, false,
			false, false, true, false);
		local.input_epoch_counter = 9;
		failures = failures_before_reset = 0;
		observe_initial_reset = true; initial_reset_seen = transition_begin_seen = false;
		clin_test_set_rpc_observer(failure_observer, NULL);
		struct thread drain;
		__atomic_store_n(&load_test_drain, 1, __ATOMIC_SEQ_CST);
		assert(thread_create(&drain, load_test_consume, NULL, 64));
		server_local_test_begin_load_transition(&local,
			route == 0 ? SERVER_WORLD_SWITCH_PORTAL : SERVER_WORLD_SWITCH_DEATH);
		assert(server_local_load_world_impl(&local, name));
		assert(transition_begin_seen && initial_reset_seen && failures_before_reset == 0);
		assert(!local.world_entry_pending && !local.player.finished_loading);
		unsigned ticks = 0;
		for(; ticks < 256 && !local.load_failure_terminal; ticks++) {
			server_local_test_update_once(&local);
			for(unsigned wait = 0; !clin_rpc_headroom(1); wait++) {
				assert(wait < 5000); thread_msleep(1);
			}
		}
		if(!local.load_failure_terminal)
			fprintf(stderr, "C1 route=%u ticks=%u wait=%d failures=%u center=%d\n",
				route, ticks, local.load_wait_ticks, failures,
				server_world_is_chunk_sent(&local.worlds[0], 2, -2));
		assert(local.load_failure_terminal && failures == 1 && failures_before_reset == 0);
		assert(!local.player.finished_loading && ticks < 256);
		char expected[64];
		snprintf(expected, sizeof expected, "Dimension %d chunk (2,-2): quarantine_io", (int)dim);
		assert(strstr(failure_reason, expected));
		server_local_test_update_once(&local); assert(failures == 1);
		f = fopen(file, "rb");
		assert(f && fread(after, sizeof after, 1, f) == 1);
		assert(fgetc(f) == EOF && fclose(f) == 0 && !memcmp(before, after, sizeof before));
		clin_test_set_rpc_observer(NULL, NULL); observe_initial_reset = false;
		assert(server_local_unload_world_impl(&local, false));
		__atomic_store_n(&load_test_drain, 0, __ATOMIC_SEQ_CST); thread_join(&drain);
		discard_test_session(&local);
		string_clear(name); test_fixture_dir_cleanup(dir);
		printf("PASS C1 streaming caller route=%u dim=%d centre=(2,-2): BEGIN/reset before failure, %u updates, source retained\n",
			route, (int)dim, ticks);
	}
}


/* C1SPLIT: real corrupt archive + an unwritable quarantine, not a fabricated
 * refusal counter. Beta ChunkProvider.loadChunk:34-65 (1.7.3-LTS server
 * decompile) regenerates failed loads through the ordinary provider; T4
 * preserves corrupt bytes first. Split barriers must observe that same IO
 * refusal budget at the destination, never at the corpse/partner centre. */
static unsigned split_retry_loads;
static void split_retry_load_observer(enum tps_action action, unsigned part) {
	if(action == TPS_ENTER && part == TPS_LOAD) split_retry_loads++;
}

static void split_transition_refusal(unsigned route, bool blocked_retry) {
	char dir[256], path[512];
	test_fixture_dir("split_transition_refusal", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	assert(route <= 6);
	const bool portal = route >= 2 && route < 6;
	const bool guest = (route & 1) || route == 6;
	const int slot = portal ? 1 : 0;
	const enum world_dim dim = portal ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
	corrupt_region(dir, portal, 2, -2);
	snprintf(path, sizeof path, "%s/quarantine", dir);
	FILE* f = fopen(path, "wb");
	assert(f && fputs("refuse recovery directory", f) >= 0 && fclose(f) == 0);
	string_t name; string_init_set_str(name, dir);
	static struct server_local local;
	memset(&local, 0, sizeof local);
	server_local_test_create_without_thread(&local, false, false, false,
		false, false, true, false);
	server_world_create(&local.worlds[0], name, WORLD_DIM_OVERWORLD, 42, false);
	local.worlds[0].session = &local;
	if(portal) {
		server_world_create(&local.worlds[1], name, dim, 42, false);
		local.worlds[1].session = &local;
		local.worlds[1].world_index = 1;
	}
	static struct server_player partner;
	memset(&partner, 0, sizeof partner);
	local.guest_actor = &partner;
	local.guest_owned = local.guest_confirmed = local.guest_gameplay = true;
	local.guest_generation = 7;
	local.input_epoch_counter = 9;
	local.player.finished_loading = true;
	local.player.x = partner.x = 128.5; /* corpse/partner != destination */
	local.player.has_pos = partner.has_pos = true;
	local.player.health = partner.health = MAX_PLAYER_HEALTH;
	local.player.y = partner.y = 65.0;
	partner.finished_loading = true;
	local.input_ack_pending = 1; /* no ordinary simulation while testing barrier */
	if(!portal && !guest) {
		local.player.health = 0;
		local.host_respawn_phase = HOST_RESPAWN_PHASE_LOADING;
		local.host_respawn_anchor = true;
		local.host_respawn_x = 32.5; local.host_respawn_z = -16.5;
	} else if(!portal) {
		partner.health = 0;
		local.guest_respawn_phase = GUEST_RESPAWN_LOADING;
		local.guest_respawn_generation = local.guest_generation;
		local.guest_respawn_anchor = true;
		local.guest_respawn_target = server_world_handle_of(&local.worlds[0]);
		local.guest_respawn_x = 32.5; local.guest_respawn_z = -16.5;
		partner.finished_loading = false;
		if(route == 6) {
			local.guest_respawn_phase = GUEST_RESPAWN_PREPARED;
			local.guest_respawn_cap.reserved = true;
			local.guest_respawn_cap.landing_armed = true;
		}
	} else if(route < 4) {
		/* The real split portal transaction owns its staged destination before
		 * COMMIT. The source body and the partner still occupy slot zero. */
		local.transfer[guest].open = true;
		local.transfer[guest].actor_slot = guest;
		local.transfer[guest].actor_generation = guest ? local.guest_generation : 0;
		local.transfer[guest].dst_slot = slot;
		local.transfer[guest].state = SERVER_TRANSFER_PREPARING;
		local.transfer[guest].pose.x = 32.5;
		local.transfer[guest].pose.z = -16.5;
	} else {
		struct server_player* p = guest ? &partner : &local.player;
		p->world_slot = slot; p->dimension = dim;
		p->x = 32.5; p->z = -16.5;
		if(guest) {
			local.a2w_guest_presentation = true;
			p->finished_loading = false;
		} else local.a2w_host_marker_pending = true;
	}
	failures = 0;
	clin_test_set_rpc_observer(failure_observer, NULL);
	for(unsigned attempt = 1; attempt <= 3; attempt++) {
		struct server_chunk* sc = NULL;
		assert(!server_world_test_load_structural_chunk(&local.worlds[slot], 2, -2, &sc));
		assert(!sc);
		/* A ready legacy centre must not suppress a split destination error. */
		bool stopped = server_local_test_poll_ready_center_load_failure(&local);
		if(stopped != (attempt == 3))
			fprintf(stderr, "C1SPLIT route=%u attempt=%u terminal=%d failures=%u reason=%s\n",
				route, attempt, stopped, failures,
				server_world_load_refusal(&local.worlds[slot], 2, -2));
		assert(stopped == (attempt == 3));
		assert(failures == (attempt == 3 ? 1u : 0u));
		clin_drain_discard();
	}
	assert(local.load_wait_ticks == 0 && local.load_failure_terminal);
	char expected[80];
	snprintf(expected, sizeof expected, "Dimension %d chunk (2,-2): quarantine_io", (int)dim);
	assert(strstr(failure_reason, expected));
	assert(local.player.x == (route == 4 ? 32.5 : 128.5));
	assert(partner.x == (route == 5 ? 32.5 : 128.5));
	assert(server_local_test_poll_center_load_failure(&local) && failures == 1);
	/* Exercise the real update entry too: the persistent archive refusal
	 * must stop before a split transaction/marker can consume its timer. */
	local.load_failure_terminal = false; failures = 0;
	server_local_test_update_once(&local);
	assert(local.load_failure_terminal && failures == 1);
	server_local_test_update_once(&local);
	assert(failures == 1);
	clin_drain_discard();
	/* No recovery may consume the corrupt source while quarantine is refused. */
	snprintf(path, sizeof path, "%s%s/region/r.0.-1.mcr", dir, portal ? "/DIM-1" : "");
	f = fopen(path, "rb");
	assert(f && fseek(f, 8196, SEEK_SET) == 0 && fgetc(f) == 99 && fclose(f) == 0);
	/* Exercise the actual failure-card input, never clear the refusal/latch or
	 * call the loader ourselves. Count real provider entries via its observer. */
	struct server_rpc retry = {.type = SRPC_INPUT_READY,
		.payload.input_ready = {.epoch = 1, .retry = true}};
	if(blocked_retry) {
		split_retry_loads = 0;
		world_tps_observe = split_retry_load_observer;
		server_local_test_process_rpc(&local, &retry);
		server_local_test_update_once(&local);
		world_tps_observe = NULL;
		fprintf(stderr, "C1RETRY blocked route=%u loads=%u terminal=%d failures=%u\n",
			route, split_retry_loads, local.load_failure_terminal, failures);
		assert(split_retry_loads == 1);
		assert(local.load_failure_terminal && failures == 2);
		assert(strstr(failure_reason, expected));
		assert(!server_world_is_chunk_loaded(&local.worlds[slot], 2, -2));
		server_local_test_update_once(&local);
		assert(failures == 2);
		/* The returned card must still accept its matching Retry token. */
		assert(local.input_ack_pending == retry.payload.input_ready.epoch);
		clin_drain_discard();
	}
	/* Writable quarantine must make Retry load this destination, release the
	 * terminal barrier and retain the damaged sector through the T4 provider. */
	snprintf(path, sizeof path, "%s/quarantine", dir);
	assert(remove(path) == 0);
	split_retry_loads = 0;
	world_tps_observe = split_retry_load_observer;
	server_local_test_process_rpc(&local, &retry);
	server_local_test_update_once(&local);
	world_tps_observe = NULL;
	fprintf(stderr, "C1RETRY loadable route=%u loads=%u terminal=%d rebuilt=%u\n",
		route, split_retry_loads, local.load_failure_terminal,
		local.worlds[slot].recovery_rebuilt);
	assert(split_retry_loads >= 1);
	assert(server_world_is_chunk_loaded(&local.worlds[slot], 2, -2));
	assert(!local.load_failure_terminal && local.worlds[slot].recovery_rebuilt == 1);
	assert(!server_world_load_refusal(&local.worlds[slot], 2, -2));
	assert(!server_local_test_poll_ready_center_load_failure(&local));
	assert(failures == (blocked_retry ? 2u : 1u));
	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	snprintf(path, sizeof path, "%s/quarantine/%s/c.2.-2.0.bin", dir,
		portal ? "DIM-1" : "DIM0");
	f = fopen(path, "rb");
	assert(f && fseek(f, 4, SEEK_SET) == 0 && fgetc(f) == 99);
	assert(fgetc(f) == 0xAB && fgetc(f) == 0xCD && fclose(f) == 0);
	if(portal) server_world_discard(&local.worlds[1]);
	server_world_discard(&local.worlds[0]);
	discard_refusal_notices(&local);
	region_pool_destroy(&local.region_pool);
	server_world_populate_scratch_destroy(local.world_populate_scratch);
	inventory_destroy(&local.player.inventory, &local.player);
	dict_entity_clear(local.entities);
	dict_autosave_saved_clear(local.autosave_saved_this_epoch);
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
		dict_autosave_saved_clear(local.autosave_saved_this_epoch_w[k]);
	string_clear(local.level_name);
	string_clear(name);
	test_fixture_dir_cleanup(dir);
	printf("PASS C1SPLIT route=%u %s %s centre=(2,-2) refused at attempt=3, wait=0, source retained, retry rebuilt=1\n",
		route, guest ? "guest" : "host", portal ? "portal" : "death");
}

int main(int argc, char** argv) {
	if(argc == 2 && !strncmp(argv[1], "--split-refusal-", 16)) {
		assert(clin_init() && svin_init());
		blocks_init(); items_init();
		server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
		split_transition_refusal((unsigned)atoi(argv[1] + 16), false);
		return 0;
	}
	if(argc == 2 && !strncmp(argv[1], "--split-retry-blocked-", 22)) {
		assert(clin_init() && svin_init());
		blocks_init(); items_init();
		server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
		split_transition_refusal((unsigned)atoi(argv[1] + 22), true);
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--sweep-transition")) {
		assert(clin_init() && svin_init());
		transition_refusal();
		transition_update_refusal();
		return 0;
	}
	if(argc == 2 && !strncmp(argv[1], "--r2-", 5)) {
		assert(clin_init() && svin_init());
		if(!strcmp(argv[1], "--r2-oom")) transient_load_failures();
		else if(!strcmp(argv[1], "--r2-storage")) {
			bounded_load_failure(12, false, false, false);
			bounded_load_failure(12, true, false, false);
			bounded_load_failure(12, false, true, true);
			bounded_load_failure(12, false, true, false);
		}
		else if(!strcmp(argv[1], "--r2-isolation")) refusal_isolation();
		else if(!strcmp(argv[1], "--r2-second")) {
			blocks_init(); items_init(); second_world_load(false);
		}
		else if(!strcmp(argv[1], "--r2-second-probe")) {
			blocks_init(); items_init(); second_world_load(true);
		}
		else if(!strcmp(argv[1], "--r2-notices")) {
			refusal_reset(false, true); refusal_reset(true, true); runtime_notice_session();
		}
		else { refusal_reset(false, false); refusal_reset(true, false); }
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--r1-debris")) {
		retry_debris();
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--r1-absent")) {
		absent_extent();
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--r1-latches")) {
		failure_latches();
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--r1-shortened")) {
		shortened_copy();
		return 0;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init() && svin_init());
	transition_refusal();
	transition_update_refusal();
	transient_load_failures();
	refusal_isolation();
	refusal_reset(false, false);
	refusal_reset(true, false);
	refusal_reset(false, true);
	refusal_reset(true, true);
	runtime_notice_session();
	retry_debris();
	absent_extent();
	failure_latches();
	shortened_copy();
	incomplete_limits();
	zero_record_save();
	recheck_after_sync();
	for(unsigned point = 12; point <= 14; point++) {
		bounded_load_failure(point, false, false, false);
		bounded_load_failure(point, true, false, false);
		bounded_load_failure(point, false, true, true);
		bounded_load_failure(point, false, true, false);
	}
	notice_test();
	blocks_init();
	items_init();
	second_world_load(false);
	second_world_load(true);
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	for(int dim = 0; dim < 2; dim++) {
		for(unsigned point = 6; point <= 10; point++) quarantine_failure(point, dim);
		for(unsigned kind = 0; kind < 7; kind++) content_classification(dim, kind);
		archive_faults(dim, -32, 31);
		archive_faults(dim, 31, -33);
		char dir[256], empty[256];
		test_fixture_dir("chunk_recovery", dir, sizeof dir);
		test_fixture_dir("chunk_recovery_absent", empty, sizeof empty);
		assert(MKDIR(dir) == 0 && MKDIR(empty) == 0);
		const int x = -32, z = 31;
		corrupt_region(dir, dim, x, z);
		string_t name;
		string_init_set_str(name, dir);
		struct server_world damaged, missing;
		server_world_create(&damaged, name, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD, 4242, false);
		string_set_str(name, empty);
		server_world_create(&missing, name, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD, 4242, false);
		struct server_chunk *a = NULL, *b = NULL;
		assert(server_world_load_chunk(&missing, x, z, &b) && b);
		assert(server_world_load_chunk(&damaged, x, z, &a) && a
			&& "confirmed corrupt record must quarantine and regenerate");
		assert(!memcmp(a->ids, b->ids, 32768));
		assert(!memcmp(a->metadata, b->metadata, 16384));
		assert(a->populated == b->populated);
		char q[512];
		snprintf(q, sizeof q, "%s/quarantine/%s/c.%d.%d.0.bin", dir,
			dim ? "DIM-1" : "DIM0", x, z);
		FILE* f = fopen(q, "rb");
		assert(f && "raw corrupt bytes must be retained before regeneration");
		uint8_t bytes[7];
		assert(fread(bytes, sizeof bytes, 1, f) == 1);
		assert(bytes[3] == 3 && bytes[4] == 99 && bytes[5] == 0xAB && bytes[6] == 0xCD);
		assert(fclose(f) == 0);
		server_world_discard(&damaged);
		server_world_discard(&missing);
		string_clear(name);
		test_fixture_dir_cleanup(dir);
		test_fixture_dir_cleanup(empty);
	}
	if(argc == 2) recovery_oracle(argv[1]);
	puts("test_chunk_recovery: PASS");
	return 0;
}
