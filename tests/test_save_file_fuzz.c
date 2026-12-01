/* Deterministic save-file corruption corpus. No random seed, no live saves.
 * Native parsing/refusal safety, not a claim of exhaustive fuzz coverage. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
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
#include "cNBT/nbt.h"
#include "config.h"
#include "network/level_archive.h"
#include "network/map_data_archive.h"
#include "network/region_archive.h"
#include "network/server_world.h"
#include "game/achievements/achievements_persist.h"

static char root[256];
static unsigned cases;
static struct stats_profile profile;
static const unsigned char valid_nbt[] = {10,0,0,0};
static void path(char* out, const char* tail) {
	int n = snprintf(out, 512, "%s/%s", root, tail);
	assert(n > 0 && n < 512);
}
static void write_bytes(const char* name, const void* data, size_t n) {
	FILE* f = fopen(name, "wb");
	assert(f && fwrite(data, 1, n, f) == n && fclose(f) == 0);
}
static void unchanged(const char* name, const void* data, size_t n) {
	FILE* f = fopen(name, "rb");
	assert(f);
	const unsigned char* expected = data;
	for(size_t i = 0; i < n; i++) assert(fgetc(f) == expected[i]);
	assert(fgetc(f) == EOF && fclose(f) == 0);
}
static void stats_evidence_unchanged(const char* file, const void* bytes, size_t n) {
	/* The stats loader deliberately moves refused content to .bad. That is
	 * retained evidence, not permission to require an unchanged pathname. */
	FILE* f = fopen(file, "rb");
	if(f) { assert(fclose(f) == 0); unchanged(file, bytes, n); }
	else {
		char bad[512];
		assert(stats_profile_path(bad, sizeof bad, root, "fuzz", ".bad"));
		unchanged(bad, bytes, n);
	}
}
/* Every NBT mutation is delivered through a real gzip file to each loader.
 * A player .dat has no standalone native loader: pin its shared cNBT entry
 * point here; player field/schema validation remains a separate coverage gap. */
static void nbt_files_refuse(const unsigned char* bytes, size_t n) {
	char file[512];
	string_t directory;
	string_init_set_str(directory, root);
	path(file, "level.dat"); write_bytes(file, bytes, n);
	struct level_archive level;
	assert(!level_archive_create(&level, directory));
	unchanged(file, bytes, n);
	path(file, "player.dat"); write_bytes(file, bytes, n);
	nbt_node* player = nbt_parse_path(file);
	assert(!player);
	unchanged(file, bytes, n);
	path(file, "data/map_1.dat"); write_bytes(file, bytes, n);
	struct map_data map, before;
	memset(&map, 0xA5, sizeof map); memcpy(&before, &map, sizeof map);
	assert(!map_data_archive_load(directory, 1, &map));
	assert(memcmp(&before, &map, sizeof map) == 0);
	unchanged(file, bytes, n);
	string_clear(directory);
	cases += 3;
}
static void nbt_mutations(void) {
	/* Valid envelope control, then each proper prefix and every single-bit
	 * change in its gzip CRC32/ISIZE trailer. Each is a checksum refusal. */
	struct buffer good = nbt_compress_binary(valid_nbt, sizeof valid_nbt, STRAT_GZIP);
	assert(good.data && good.len > 18);
	nbt_node* control = nbt_parse_compressed(good.data, good.len);
	assert(control); nbt_free(control);
	for(size_t n = 0; n < good.len; n++) nbt_files_refuse((unsigned char*)good.data, n);
	unsigned char* flipped = malloc(good.len); assert(flipped);
	for(size_t i = good.len - 8; i < good.len; i++) {
		for(unsigned bit = 0; bit < 8; bit++) {
			memcpy(flipped, good.data, good.len); flipped[i] ^= 1u << bit;
			nbt_files_refuse(flipped, good.len);
		}
	}
	free(flipped); buffer_free(&good);
	/* Wrong tag types; impossible string/array/list lengths; huge counts;
	 * invalid list element type; truncated scalar payload. Valid gzip checksums
	 * deliberately exercise NBT decoding beyond the compression layer. */
	static const unsigned char bad[][24] = {
		{255,0,0},
		{10,0,0,7,0,1,'x',0x7f,0xff,0xff,0xff,0},
		{10,0,0,9,0,1,'x',1,0x7f,0xff,0xff,0xff,0},
		{10,0,0,8,0,1,'x',0x7f,0xff,0},
		{10,0,0,9,0,1,'x',255,0,0,0,1,0},
		{10,0,0,7,0,1,'x',0xff,0xff,0xff,0xff,0},
		{10,0,0,3,0,1,'x'},
	};
	static const size_t lengths[] = {3,12,13,10,13,12,7};
	for(unsigned i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
		struct buffer b = nbt_compress_binary(bad[i], lengths[i], STRAT_GZIP);
		assert(b.data); nbt_files_refuse((unsigned char*)b.data, b.len); buffer_free(&b);
	}
	puts("PASS C8 NBT: level/map loaders + standalone player shared parser; truncation, CRC bits, bad types/lengths/counts");
}
static void region_mutations(void) {
	char file[512]; path(file, "region/r.0.0.mcr");
	unsigned char bytes[16384] = {0};
	/* Slot0 points at sector2; an unrelated slot1 + record is a preservation
	 * witness. Neither recovery nor saving is authorized by these reads. */
	bytes[2] = 2; bytes[3] = 1; bytes[6] = 3; bytes[7] = 1;
	memset(bytes + 12288, 0x5A, 4096);
	string_t dir; string_init_set_str(dir, root);
	for(unsigned i = 0; i < 20; i++) {
		memset(bytes + 8192, 0, 4096);
		bytes[8195] = 3; bytes[8196] = 99; /* invalid codec */
		if(i < 8) bytes[8192 + i % 4] ^= (unsigned char)(1u << (i % 8));
		else if(i < 16) { bytes[8196] = 2; bytes[8197] = 1u << (i % 8); }
		else { bytes[8192] = 0x7F; bytes[8193] = bytes[8194] = bytes[8195] = 0xFF; }
		write_bytes(file, bytes, sizeof bytes);
		struct region_archive region;
		assert(region_archive_create(&region, dir, 0, 0, WORLD_DIM_OVERWORLD));
		struct server_chunk chunk = {0};
		assert(!region_archive_get_chunk(&region, 0, 0, &chunk, NULL, NULL));
		assert(region_archive_result(&region) != REGION_RESULT_OK);
		assert(region_archive_destroy(&region));
		unchanged(file, bytes, sizeof bytes);
		cases++;
	}
	/* Partial header and truncated claimed record. */
	const size_t cuts[] = {1, 4095, 8191, 8192, 8196, 8200};
	for(unsigned i = 0; i < sizeof cuts / sizeof cuts[0]; i++) {
		write_bytes(file, bytes, cuts[i]);
		struct region_archive region;
		if(region_archive_create(&region, dir, 0, 0, WORLD_DIM_OVERWORLD)) {
			struct server_chunk chunk = {0};
			assert(!region_archive_get_chunk(&region, 0, 0, &chunk, NULL, NULL));
			assert(region_archive_destroy(&region));
		}
		/* A claim beyond EOF is safely repaired in the header by the
		 * existing T4 policy. No payload byte or file length may change. */
		FILE* check = fopen(file, "rb"); assert(check);
		assert(fseek(check, 0, SEEK_END) == 0 && ftell(check) == (long)cuts[i]);
		if(cuts[i] > 8192) {
			assert(fseek(check, 8192, SEEK_SET) == 0);
			for(size_t k = 8192; k < cuts[i]; k++) assert(fgetc(check) == bytes[k]);
		}
		assert(fclose(check) == 0); cases++;
	}
	string_clear(dir);
	puts("PASS C8 region: codec, lengths, flips, truncation; intact inputs/neighbour unchanged; torn header repair preserves payload/length");
}
static void text_mutations(void) {
	char file[512]; path(file, "config.json");
	const char* json[] = {"", "{", "[]", "null", "{\"x\":", "{\"x\":1e99999}", "{\"x\":NaN}"};
	for(unsigned i = 0; i < sizeof json / sizeof json[0]; i++) {
		write_bytes(file, json[i], strlen(json[i]));
		struct config config;
		assert(!config_create(&config, file));
		unchanged(file, json[i], strlen(json[i])); cases++;
	}
	const char* typed = "{\"paths\":[],\"game\":{\"difficulty\":\"bad\"},\"n\":null}";
	write_bytes(file, typed, strlen(typed));
	struct config config; assert(config_create(&config, file));
	assert(config_read_int(&config, "game.difficulty", 2) == 2);
	assert(!strcmp(config_read_string(&config, "paths.worlds", "saves"), "saves"));
	config_destroy(&config); unchanged(file, typed, strlen(typed)); cases++;
	/* Stats text is checksummed. Every proper prefix must refuse rather than
	 * present an apparently healthy reset profile; input remains available. */
	stats_profile_reset(&profile, "fuzz");
	profile.general[0].local = 123;
	assert(stats_profile_save(root, &profile) == STATS_SAVE_OK);
	enum stats_load_status control_status;
	stats_profile_load(root, "fuzz", &profile, &control_status);
	assert(control_status == STATS_LOAD_OK && profile.general[0].local == 123);
	assert(stats_profile_path(file, sizeof file, root, "fuzz", ""));
	FILE* f = fopen(file, "rb"); assert(f);
	unsigned char bytes[4096]; size_t n = fread(bytes, 1, sizeof bytes, f);
	assert(n > 0 && n < sizeof bytes && fclose(f) == 0);
	for(size_t cut = 0; cut < n; cut++) {
		write_bytes(file, bytes, cut);
		enum stats_load_status status;
		stats_profile_load(root, "fuzz", &profile, &status);
		if(status == STATS_LOAD_OK) {
			/* Removing only a final line terminator leaves complete checked
			 * content. It is a valid text control, not corruption. */
			for(size_t i = cut; i < n; i++) assert(bytes[i] == '\r' || bytes[i] == '\n');
			assert(profile.general[0].local == 123);
		} else {
			if(status != STATS_LOAD_CORRUPT)
				fprintf(stderr, "stats prefix cut=%zu/%zu status=%d\n", cut, n, (int)status);
			assert(status == STATS_LOAD_CORRUPT);
		}
		stats_evidence_unchanged(file, bytes, cut); cases++;
	}
	const char* bad[] = {"CWSTATS 1\nprofile fuzz\ns 2147483647 42949672959999 1\nend 2147483647 00000000\n",
		"CWSTATS 999999999999999999999\n", "CWSTATS 1\nprofile fuzz\nend -1 ffffffff\n"};
	for(unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		write_bytes(file, bad[i], strlen(bad[i]));
		enum stats_load_status status;
		stats_profile_load(root, "fuzz", &profile, &status);
		assert(status != STATS_LOAD_OK && status != STATS_LOAD_MISSING);
		stats_evidence_unchanged(file, bad[i], strlen(bad[i])); cases++;
	}
	char backup[512];
	assert(stats_profile_path(backup, sizeof backup, root, "fuzz", ".bak"));
	write_bytes(backup, bytes, n);
	write_bytes(file, bytes, n/2);
	enum stats_load_status status;
	stats_profile_load(root, "fuzz", &profile, &status);
	assert(status == STATS_LOAD_RECOVERED_BAK && profile.general[0].local == 123);
	stats_evidence_unchanged(file, bytes, n/2); unchanged(backup, bytes, n); cases++;
	puts("PASS C8 config/stats: wrong types, broken JSON, truncated checksums, huge values/counts; input retained, good backup recovered");
}
static void good_controls(void) {
	string_t dir; string_init_set_str(dir, root);
	struct level_archive level;
	assert(level_archive_create_new(&level, dir, 12345, (vec3){0,64,0}));
	assert(level_archive_write_player(&level, (vec3){1,65,2},
		(vec2){0,0}, (vec3){0,0,0}, WORLD_DIM_OVERWORLD));
	assert(level_archive_save(&level));
	level_archive_discard(&level);
	assert(level_archive_create(&level, dir));
	int64_t seed = 0;
	assert(level_archive_read(&level, LEVEL_RANDOM_SEED, &seed, 0) && seed == 12345);
	vec3 pos, velocity; vec2 rotation; enum world_dim dimension;
	assert(level_archive_read_player(&level, pos, rotation, velocity, &dimension));
	assert(pos[0] == 1 && pos[1] == 65 && pos[2] == 2);
	char file[512]; path(file, "player.dat");
	nbt_node* player = nbt_find_by_path(level.data, ".Data.Player");
	assert(player);
	FILE* f = fopen(file, "wb");
	assert(f && nbt_dump_file(player, f, STRAT_GZIP) == NBT_OK && fclose(f) == 0);
	nbt_node* parsed = nbt_parse_path(file); assert(parsed); nbt_free(parsed);
	level_archive_discard(&level);
	struct map_data map, loaded;
	map_data_set_defaults(&map, 12, -34, WORLD_DIM_NETHER);
	assert(map_data_archive_save(dir, 1, &map));
	assert(map_data_archive_load(dir, 1, &loaded));
	assert(loaded.dimension == -1 && loaded.x_center == 12 && loaded.z_center == -34);
	string_clear(dir);
	puts("PASS C8 valid controls: level/player fields + standalone NBT, map");
}

/* Standalone player data is imported by another lane's beta_import loader.
 * Exercise the shared parser AND the actual local player-field reader by
 * borrowing its Player compound under the level's Data wrapper. */
static bool read_standalone_player(nbt_node* player) {
	struct nbt_list data_children = {0}, root_children = {0};
	INIT_LIST_HEAD(&data_children.entry);
	INIT_LIST_HEAD(&root_children.entry);
	struct nbt_list child = {.data = player};
	list_add_tail(&child.entry, &data_children.entry);
	nbt_node data = {.type = TAG_COMPOUND, .name = "Data",
		.payload.tag_compound = &data_children};
	struct nbt_list outer = {.data = &data};
	list_add_tail(&outer.entry, &root_children.entry);
	nbt_node root_node = {.type = TAG_COMPOUND, .name = "",
		.payload.tag_compound = &root_children};
	struct level_archive level = {.data = &root_node};
	vec3 pos, vel; vec2 rot; enum world_dim dim;
	return level_archive_read_player(&level, pos, rot, vel, &dim);
}

static void saved_copy_refuses(unsigned kind, const void* bytes, size_t n) {
	const char* names[] = {"level.dat", "player.dat", "data/map_1.dat"};
	char file[512]; path(file, names[kind]); write_bytes(file, bytes, n);
	string_t dir; string_init_set_str(dir, root);
	if(kind == 0) {
		struct level_archive level;
		if(level_archive_create(&level, dir)) {
			vec3 pos = {11,12,13}, vel = {14,15,16}; vec2 rot = {17,18};
			enum world_dim dim = WORLD_DIM_NETHER;
			assert(!level_archive_read_player(&level, pos, rot, vel, &dim));
			assert(pos[0] == 11 && pos[1] == 12 && pos[2] == 13);
			assert(vel[0] == 14 && vel[1] == 15 && vel[2] == 16);
			assert(rot[0] == 17 && rot[1] == 18 && dim == WORLD_DIM_NETHER);
			level_archive_discard(&level);
		}
	} else if(kind == 1) {
		nbt_node* player = nbt_parse_path(file);
		if(player) { assert(!read_standalone_player(player)); nbt_free(player); }
	} else {
		struct map_data map, before;
		memset(&map, 0xA5, sizeof map); memcpy(&before, &map, sizeof map);
		assert(!map_data_archive_load(dir, 1, &map));
		assert(memcmp(&before, &map, sizeof map) == 0);
	}
	string_clear(dir);
	unchanged(file, bytes, n); cases++;
}

/* Find a named wire tag in a fixture produced above, then mutate its exact
 * type/payload bytes. The gzip checksum is recomputed so schema mutations
 * reach the readers instead of being rejected only by the envelope. */
static size_t wire_tag(const struct buffer* b, unsigned type, const char* name) {
	size_t n = strlen(name);
	const unsigned char* p = (const unsigned char*)b->data;
	for(size_t i = 0; i + n + 3 < b->len; i++)
		if(p[i] == type && p[i+1] == 0 && p[i+2] == n
		   && !memcmp(p+i+3, name, n)) return i;
	assert(!"named fixture tag missing"); return 0;
}

static void region_saved_copy_mutations(void) {
	char file[512]; path(file, "region/r.0.0.mcr");
	string_t dir; string_init_set_str(dir, root);
	struct region_archive region;
	assert(region_archive_create_new(&region, dir, 0, 0, WORLD_DIM_OVERWORLD));
	struct server_chunk good = {0};
	assert(server_chunk_arrays_alloc(&good));
	memset(good.ids, 1, 32768); memset(good.metadata, 0, 16384);
	memset(good.lighting_sky, 0, 16384); memset(good.lighting_torch, 0, 16384);
	memset(good.heightmap, 0, 256);
	assert(region_archive_set_chunk(&region, 0, 0, &good, NULL, NULL));
	memset(good.ids, 3, 32768);
	assert(region_archive_set_chunk(&region, 1, 0, &good, NULL, NULL));
	server_chunk_arrays_free(&good);
	size_t offset = (region.offsets[0] >> 8) * 4096u;
	size_t allocation = (region.offsets[0] & 255u) * 4096u;
	assert(region_archive_destroy(&region));
	FILE* f = fopen(file, "rb"); assert(f && fseek(f, 0, SEEK_END) == 0);
	long length = ftell(f); assert(length > 8192 && length < 65536);
	size_t n = (size_t)length;
	unsigned char* bytes = malloc(n), *changed = malloc(n); assert(bytes && changed);
	assert(fseek(f, 0, SEEK_SET) == 0 && fread(bytes, n, 1, f) == 1 && fclose(f) == 0);
	assert(offset + allocation <= n);
	uint32_t record_length = ((uint32_t)bytes[offset] << 24)
		| ((uint32_t)bytes[offset+1] << 16) | ((uint32_t)bytes[offset+2] << 8) | bytes[offset+3];
	assert(record_length > 1 && record_length <= allocation-4);
	nbt_node* control = nbt_parse_compressed(bytes+offset+5, record_length-1);
	assert(control);
	struct buffer raw = nbt_dump_binary(control); assert(raw.data); nbt_free(control);
	unsigned char* changed_raw = malloc(raw.len); assert(changed_raw);
	for(unsigned mutation = 0; mutation < 8; mutation++) {
		memcpy(changed, bytes, n);
		if(mutation < 4) {
			const uint32_t lengths[] = {0, 1, 0x7fffffff, 0xffffffff};
			uint32_t value = lengths[mutation];
			for(unsigned i = 0; i < 4; i++) changed[offset+i] = (uint8_t)(value >> (24-i*8));
		} else if(mutation == 4) changed[offset+4] = 99;
		else if(mutation == 5) changed[offset+5] ^= 0x80;
		else {
			memcpy(changed_raw, raw.data, raw.len);
			size_t blocks = wire_tag(&raw, TAG_BYTE_ARRAY, "Blocks");
			if(mutation == 6) changed_raw[blocks] = 255;
			else { changed_raw[blocks+9] = 0x7f; memset(changed_raw+blocks+10, 0xff, 3); }
			struct buffer b = nbt_compress_binary(changed_raw, raw.len, STRAT_INFLATE);
			assert(b.data && b.len+5 <= allocation);
			uint32_t value = (uint32_t)b.len+1;
			for(unsigned i = 0; i < 4; i++) changed[offset+i] = (uint8_t)(value >> (24-i*8));
			memcpy(changed+offset+5, b.data, b.len); buffer_free(&b);
		}
		write_bytes(file, changed, n);
		assert(region_archive_create(&region, dir, 0, 0, WORLD_DIM_OVERWORLD));
		struct server_chunk bad = {0}, neighbour = {0};
		assert(!region_archive_get_chunk(&region, 0, 0, &bad, NULL, NULL));
		assert(region_archive_result(&region) != REGION_RESULT_OK);
		assert(region_archive_get_chunk(&region, 1, 0, &neighbour, NULL, NULL));
		for(unsigned i = 0; i < 32768; i++) assert(neighbour.ids[i] == 3);
		server_world_chunk_destroy(&neighbour);
		assert(region_archive_destroy(&region)); unchanged(file, changed, n); cases++;
	}
	free(changed_raw); buffer_free(&raw); free(bytes); free(changed); string_clear(dir);
	puts("PASS C8 actual region copies: bad lengths/codec/checksum/NBT/array counts refused; neighbouring IDs and whole file bytes preserved");
}

static void saved_copy_mutations(void) {
	const char* names[] = {"level.dat", "player.dat", "data/map_1.dat"};
	for(unsigned kind = 0; kind < 3; kind++) {
		char file[512]; path(file, names[kind]);
		FILE* f = fopen(file, "rb"); assert(f);
		unsigned char bytes[4096]; size_t n = fread(bytes, 1, sizeof bytes, f);
		assert(n > 18 && n < sizeof bytes && fclose(f) == 0);
		nbt_node* control = nbt_parse_compressed(bytes, n); assert(control);
		if(kind == 1) assert(read_standalone_player(control));
		struct buffer raw = nbt_dump_binary(control); assert(raw.data);
		nbt_free(control);
		for(size_t cut = 0; cut < n; cut++) saved_copy_refuses(kind, bytes, cut);
		for(unsigned bit = 0; bit < 8; bit++) {
			bytes[n-8] ^= 1u << bit;
			saved_copy_refuses(kind, bytes, n);
			bytes[n-8] ^= 1u << bit;
		}
		unsigned char* changed = malloc(raw.len); assert(changed);
		for(unsigned mutation = 0; mutation < 4; mutation++) {
			memcpy(changed, raw.data, raw.len);
			if(kind < 2) {
				size_t pos = wire_tag(&raw, TAG_LIST, "Pos");
				size_t payload = pos + 6;
				if(mutation == 0) changed[pos] = TAG_BYTE_ARRAY;
				if(mutation == 1) { /* huge list count */
					changed[payload+1] = 0x7f;
					memset(changed+payload+2, 0xff, 3);
				}
				if(mutation == 2) { /* NaN position */
					changed[payload+5] = 0x7f; changed[payload+6] = 0xf8;
					memset(changed+payload+7, 0, 6);
				}
				if(mutation == 3) { /* int-sized, wrong dimension type */
					size_t dim = wire_tag(&raw, TAG_INT, "Dimension");
					changed[dim] = TAG_FLOAT;
				}
			} else {
				size_t colors = wire_tag(&raw, TAG_BYTE_ARRAY, "colors");
				if(mutation == 0) changed[wire_tag(&raw, TAG_BYTE, "dimension")] = 255;
				if(mutation == 1) { changed[colors+9] = 0x7f; memset(changed+colors+10, 0xff, 3); }
				if(mutation == 2) { changed[colors+9] = 0xff; memset(changed+colors+10, 0xff, 3); }
				if(mutation == 3) changed[wire_tag(&raw, TAG_SHORT, "width")+9] = 1;
			}
			struct buffer damaged = nbt_compress_binary(changed, raw.len, STRAT_GZIP);
			assert(damaged.data); saved_copy_refuses(kind, damaged.data, damaged.len);
			buffer_free(&damaged);
		}
		free(changed); buffer_free(&raw);
	}
	puts("PASS C8 actual saved copies: level/player/map prefixes, flips, wrong schema, huge lengths and nonfinite pose; inputs retained");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	test_fixture_dir("save_file_fuzz", root, sizeof root);
	assert(MKDIR(root) == 0);
	char p[512]; path(p, "data"); assert(MKDIR(p) == 0);
	path(p, "region"); assert(MKDIR(p) == 0);
	good_controls(); saved_copy_mutations();
	region_saved_copy_mutations();
	nbt_mutations(); region_mutations(); text_mutations();
	printf("PASS deterministic save-file corpus: %u cases\n", cases);
	test_fixture_dir_cleanup(root);
	return 0;
}
