/* GPL-3.0-or-later. MAPFILL Phase A: replay a real-Beta held-map tape
 * (tests/oracle/mapfill/beta-1.7.3/trace/map_trace.py) through CaveWii's
 * EXISTING provider, in the tape's insertion order, unthrottled, with no map
 * servicer, and diff to the first divergence.
 *
 * Per top-level Beta insertion (ChunkProvider.prepareChunk at depth 0) the
 * harness calls server_world_load_chunk(x, z), the same load-before-generate
 * + current/W/N/NW eligibility entry walking uses, then compares every
 * chunk the tape snapshotted at that boundary. EVERY comparison below is a
 * FAIL condition, not a print:
 *   - block ids, metadata nibbles, height map, populated flag (exact);
 *   - tile entities: dungeon chest rows and their 27 slots (id, count,
 *     damage), mob spawner tile entities and their mob id; no CaveWii chest
 *     row in a snapshotted chunk that Beta does not have;
 *   - residency at every sweep tick: the same number of resident chunks;
 *   - the number of populations run per boundary;
 *   - the generator-side java.util.Random stream, draw for draw (api code,
 *     bound, result bits), classified by the Random INSTANCE that drew
 *     (recorded as System.identityHashCode in the tape): a Random is
 *     generator-side when it is the provider's own (`randoms.generator_rand`)
 *     or its first appearance is at a generator-class site; World.rand draws
 *     are never generator-side. CaveWii's side excludes its world rand and
 *     its java.lang.Math.random emulation (a JDK-internal stream Beta's
 *     recorder cannot hook), both by pointer;
 *   - the generator CONSTRUCTION draw count (boundary 0; both sides build
 *     their noise generators in a different order, so only the count).
 * Sky/block light bytes are counted and reported (0 here) but are not part
 * of the verdict: CaveWii's deferred drain is not Beta's schedule.
 *
 * MAPFILL S2 (--servicer): the SAME tape replayed through the REAL path:
 * a held scale-3 map's sweep (item_map_update_data_w) queues every sampled
 * chunk in Beta's visit order and the server-update tail
 * (server_local_test_map_gen_service, forced admission, one insertion per
 * tick) inserts them. Asserted on top of the control: the insertion ORDER is
 * the tape's, the held map alone drives every insertion (no tape-driven
 * loads after the prewalk), and -- when the tape has >= 16 sweeps after its
 * last insertion -- the final map colours equal Beta's last sweep.
 *
 * Private oracle: the tape holds Mojang-derived bytes and lives outside git.
 * CW_MAPFILL_TAPE is read at RUN time. Unset -> SKIP (77): proves nothing.
 * Set but unreadable, or not the tape pinned in --digests -> FAIL. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "item/items.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_spawner.h"
#include "network/server_world.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "parson/parson.h"
#include "platform/thread.h"
#include "worldgen/java_random.h"
#include "worldgen/worldgen.h"
#include "column_observer.h"
#include "item/items/item_map.h"
#include "network/map_data.h"
#include "network/map_fill.h"
#include "network/region_archive.h"
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#define SNAPSHOT 82176u
#define IDS 32768u
#define EVENT_SIZE 26u /* '<BIBqqI': kind, site, api, arg, result, owner */
enum { EV_ENTER = 1, EV_LEAVE = 2, EV_RNG = 3, EV_SEED = 4 };

static struct server_local session;
/* --servicer: every chunk the provider installed, in order (depth 0 and
 * nested alike; the tape has no nested insertions). */
static int32_t* observed;
static size_t observed_n, observed_cap;
static void observe(struct server_world* w, int32_t x, int32_t z, const struct server_chunk* sc, bool loaded) {
	(void)sc;
	if(!w || !loaded) return;
	if(observed_n == observed_cap) {
		observed_cap = observed_cap ? observed_cap * 2 : 1024;
		observed = realloc(observed, observed_cap * 2 * sizeof *observed);
		assert(observed);
	}
	observed[2 * observed_n] = x;
	observed[2 * observed_n + 1] = z;
	observed_n++;
}
static unsigned char* chunks_bin;
static size_t chunks_len;
static unsigned char* events_bin;
static size_t events_len;

/* ---- CaveWii RNG stream (jrand_test_hook) ------------------------------ */
struct draw { uint8_t api; int64_t arg; uint64_t result; const char* file; int line; };
static struct draw* draws;
static size_t draws_n, draws_cap;
static const struct java_random* world_rand;
static const struct java_random* math_rand; /* learned at its first draw */
static bool is_file(const char* file, const char* tail) {
	size_t n = file ? strlen(file) : 0, m = strlen(tail);
	return n >= m && strcmp(file + n - m, tail) == 0;
}
static void hook(const struct jrand_test_event* e) {
	if(e->rng == world_rand) return;
	/* Seeding is compared through the draws it produces: Beta's generator
	 * Randoms are `new Random(seed)` (no draw event), CaveWii's are
	 * jrand_set_seed (an api-1 event). */
	if(e->api == JRAND_TEST_SET_SEED) return;
	/* server_local_math_random_next (server_local.c) is the only nextDouble
	 * drawn from server_local.c's own statics during generation: learn the
	 * Math.random emulation's pointer there once, then exclude by pointer. */
	if(!math_rand && e->api == JRAND_TEST_NEXT_DOUBLE && is_file(e->file, "server_local.c"))
		math_rand = e->rng;
	if(e->rng == math_rand) return;
	if(draws_n == draws_cap) {
		draws_cap = draws_cap ? draws_cap * 2 : 65536;
		draws = realloc(draws, draws_cap * sizeof *draws);
		assert(draws);
	}
	draws[draws_n++] = (struct draw) {.api = (uint8_t)e->api, .arg = e->arg, .result = e->result, .file = e->file, .line = e->line};
}

static void* consume(void* unused) {
	(void)unused;
	for(;;) { clin_drain_discard(); thread_msleep(1); }
	return NULL;
}

static unsigned char* read_file(const char* path, size_t* len) {
	FILE* f = fopen(path, "rb");
	if(!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	unsigned char* out = malloc((size_t)n + 1);
	assert(out && fread(out, 1, (size_t)n, f) == (size_t)n);
	fclose(f);
	*len = (size_t)n;
	return out;
}

static bool snapshot_bytes(JSON_Object* index, const char* sha, unsigned char out[SNAPSHOT]) {
	JSON_Array* loc = json_object_get_array(index, sha);
	if(!loc) return false;
	size_t off = (size_t)json_array_get_number(loc, 0), zlen = (size_t)json_array_get_number(loc, 1);
	assert(off + zlen <= chunks_len);
	uLongf n = SNAPSHOT;
	int rc = uncompress(out, &n, chunks_bin + off, (uLong)zlen);
	assert(rc == Z_OK && n == SNAPSHOT);
	return true;
}

struct totals {
	unsigned long long ids, meta, height, light, populated, chunks, boundaries, rng, tiles, residency, loads, pops, construction;
};
static struct totals tot;
static int tape_dim; /* provenance.dim: 0 Overworld, -1 Nether */
static bool first_reported, first_rng_reported, first_tile_reported;

/* ---- Beta-side Random classification by instance ---------------------- */
static uint32_t* gen_owners;
static size_t gen_owners_n, gen_owners_cap;
static uint32_t beta_world_rand, beta_generator_rand;
static bool owner_is_generator(uint32_t owner) {
	for(size_t i = 0; i < gen_owners_n; i++)
		if(gen_owners[i] == owner) return true;
	return false;
}
static void owner_add(uint32_t owner) {
	if(owner_is_generator(owner)) return;
	if(gen_owners_n == gen_owners_cap) {
		gen_owners_cap = gen_owners_cap ? gen_owners_cap * 2 : 256;
		gen_owners = realloc(gen_owners, gen_owners_cap * sizeof *gen_owners);
		assert(gen_owners);
	}
	gen_owners[gen_owners_n++] = owner;
}
static bool generator_site(const char* label) {
	static const char* const prefixes[] = {"net/minecraft/src/ChunkProviderGenerate", "net/minecraft/src/ChunkProviderHell",
		"net/minecraft/src/NoiseGenerator", "net/minecraft/src/MapGen", "net/minecraft/src/WorldGen",
		"net/minecraft/src/BiomeGen", "net/minecraft/src/WorldChunkManager"};
	for(size_t i = 0; i < sizeof prefixes / sizeof *prefixes; i++)
		if(strncmp(label, prefixes[i], strlen(prefixes[i])) == 0) return true;
	return false;
}
/* A Beta event counts when its Random INSTANCE is generator-side. The set
 * is built in event order: the provider's rand from the tape's registry,
 * plus every instance whose first appearance (seed or draw) is at a
 * generator-class site. World.rand never joins. */
static bool beta_event_counts(const unsigned char* e, JSON_Array* labels) {
	uint32_t site, owner;
	memcpy(&site, e + 1, 4);
	memcpy(&owner, e + 22, 4);
	if(owner == beta_world_rand) return false;
	if(!owner_is_generator(owner)) {
		static uint32_t* seen; static size_t seen_n, seen_cap;
		bool first = true;
		for(size_t i = 0; i < seen_n; i++) if(seen[i] == owner) { first = false; break; }
		if(first) {
			if(seen_n == seen_cap) { seen_cap = seen_cap ? seen_cap * 2 : 256; seen = realloc(seen, seen_cap * sizeof *seen); assert(seen); }
			seen[seen_n++] = owner;
			if(generator_site(json_array_get_string(labels, site))) owner_add(owner);
		}
	}
	return owner_is_generator(owner);
}

static void compare_chunk(struct server_world* w, JSON_Object* index, int boundary, const char* key, JSON_Object* rec) {
	int x, z;
	assert(sscanf(key, "%d,%d", &x, &z) == 2);
	struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
	static unsigned char raw[SNAPSHOT];
	const char* sha = json_object_get_string(rec, "sha");
	assert(sha && snapshot_bytes(index, sha, raw));
	bool beta_pop = json_object_get_boolean(rec, "populated") == 1;
	tot.chunks++;
	if(!sc) {
		printf("DIFF boundary=%d chunk=(%d,%d): resident in Beta, ABSENT in CaveWii\n", boundary, x, z);
		tot.ids += IDS;
		first_reported = true;
		return;
	}
	unsigned ids = 0, meta = 0, height = 0, light = 0;
	long first = -1;
	for(unsigned i = 0; i < IDS; i++) {
		unsigned a = (sc->metadata[i / 2] >> ((i & 1) * 4)) & 15;
		unsigned b = (raw[IDS + i / 2] >> ((i & 1) * 4)) & 15;
		bool id_bad = sc->ids[i] != raw[i];
		ids += id_bad;
		meta += a != b;
		if(first < 0 && (id_bad || a != b)) first = (long)i;
	}
	for(unsigned i = 0; i < IDS / 2; i++) {
		light += sc->lighting_sky[i] != raw[IDS + IDS / 2 + i];
		light += sc->lighting_torch[i] != raw[IDS * 2 + i];
	}
	for(unsigned i = 0; i < 256; i++)
		height += sc->heightmap[i] != raw[SNAPSHOT - 256 + i];
	bool pop_bad = beta_pop != (sc->populated != 0);
	tot.ids += ids;
	tot.meta += meta;
	tot.height += height;
	tot.light += light;
	tot.populated += pop_bad;
	if((ids || meta || height || pop_bad) && !first_reported) {
		first_reported = true;
		printf("FIRST DIVERGENCE boundary=%d chunk=(%d,%d) ids=%u meta=%u height=%u populated cw=%d beta=%d",
			   boundary, x, z, ids, meta, height, sc->populated != 0, beta_pop);
		if(first >= 0) /* Beta index = x << 11 | z << 7 | y */
			printf(" first=(%ld,%ld,%ld) cw=%u:%u beta=%u:%u", first >> 11, first & 127, (first >> 7) & 15,
				   sc->ids[first], (sc->metadata[first / 2] >> ((first & 1) * 4)) & 15, raw[first],
				   (raw[IDS + first / 2] >> ((first & 1) * 4)) & 15);
		printf("\n");
	} else if(ids || meta || height || pop_bad)
		printf("DIFF boundary=%d chunk=(%d,%d) ids=%u meta=%u height=%u populated cw=%d beta=%d\n",
			   boundary, x, z, ids, meta, height, sc->populated != 0, beta_pop);

	/* ---- tile entities ------------------------------------------------ */
	JSON_Array* tiles = json_object_get_array(rec, "tiles");
	struct te_store st = server_world_tile_store(w);
	unsigned tile_bad = 0;
	char why[256] = "";
	for(size_t i = 0; tiles && i < json_array_get_count(tiles); i++) {
		JSON_Object* te = json_array_get_object(tiles, i);
		int tx = (int)json_object_get_number(te, "x"), ty = (int)json_object_get_number(te, "y"), tz = (int)json_object_get_number(te, "z");
		const char* kind = json_object_get_string(te, "kind");
		if(strcmp(kind, "chest") == 0) {
			int row = te_store_find(&st, TE_KIND_CHEST, tx, ty, tz);
			if(row < 0) {
				tile_bad++;
				if(!why[0]) snprintf(why, sizeof why, "Beta chest (%d,%d,%d) has no CaveWii chest row", tx, ty, tz);
				continue;
			}
			const struct item_data* items = st.chest_items + (size_t)row * (size_t)st.chest_slots;
			JSON_Array* slots = json_object_get_array(te, "slots");
			bool present[27] = {false};
			for(size_t k = 0; k < json_array_get_count(slots); k++) {
				JSON_Array* s = json_array_get_array(slots, k);
				int slot = (int)json_array_get_number(s, 0), id = (int)json_array_get_number(s, 1);
				int count = (int)json_array_get_number(s, 2), damage = (int)json_array_get_number(s, 3);
				if(slot < 0 || slot >= 27) { tile_bad++; continue; }
				present[slot] = true;
				const struct item_data* it = &items[slot];
				if(it->id != id || it->count != count || it->durability != damage) {
					tile_bad++;
					if(!why[0]) snprintf(why, sizeof why, "chest (%d,%d,%d) slot %d: cw id=%u count=%u dmg=%u beta id=%d count=%d dmg=%d",
										 tx, ty, tz, slot, it->id, it->count, it->durability, id, count, damage);
				}
			}
			for(int slot = 0; slot < 27 && slot < st.chest_slots; slot++)
				if(!present[slot] && items[slot].id != 0 && items[slot].count != 0) {
					tile_bad++;
					if(!why[0]) snprintf(why, sizeof why, "chest (%d,%d,%d) slot %d: cw id=%u count=%u, Beta empty", tx, ty, tz, slot, items[slot].id, items[slot].count);
				}
		} else if(strcmp(kind, "spawner") == 0) {
			struct spawner_te* sp = spawner_te_lookup_w(w, tx, ty, tz);
			const char* mob = json_object_get_string(te, "mob");
			if(!sp || strcmp(sp->mob_id, mob) != 0) {
				tile_bad++;
				if(!why[0]) snprintf(why, sizeof why, "spawner (%d,%d,%d): cw %s beta %s", tx, ty, tz, sp ? sp->mob_id : "(none)", mob);
			}
		} else {
			tile_bad++;
			if(!why[0]) snprintf(why, sizeof why, "Beta tile entity kind %s at (%d,%d,%d) not compared", kind, tx, ty, tz);
		}
	}
	/* CaveWii chest rows inside this chunk that Beta does not have. */
	for(int row = 0; row < st.max_chest; row++) {
		const struct te_pos* p = &st.chest_pos[row];
		if(p->y < 0 || (p->x >> 4) != x || (p->z >> 4) != z) continue;
		bool known = false;
		for(size_t i = 0; tiles && i < json_array_get_count(tiles); i++) {
			JSON_Object* te = json_array_get_object(tiles, i);
			if(strcmp(json_object_get_string(te, "kind"), "chest") == 0 && (int)json_object_get_number(te, "x") == p->x
			   && (int)json_object_get_number(te, "y") == p->y && (int)json_object_get_number(te, "z") == p->z)
				known = true;
		}
		if(!known) {
			tile_bad++;
			if(!why[0]) snprintf(why, sizeof why, "CaveWii chest row (%d,%d,%d) that Beta does not have", p->x, p->y, p->z);
		}
	}
	/* Every mob-spawner BLOCK in this chunk must carry a CaveWii TE (blocks
	 * already match, so Beta has a spawner tile entity there). */
	for(unsigned i = 0; i < IDS; i++)
		if(sc->ids[i] == BLOCK_MOB_SPAWNER) {
			int bx = x * 16 + (int)(i >> 11), by = (int)(i & 127), bz = z * 16 + (int)((i >> 7) & 15);
			if(!spawner_te_lookup_w(w, bx, by, bz)) {
				tile_bad++;
				if(!why[0]) snprintf(why, sizeof why, "spawner block (%d,%d,%d) has no CaveWii spawner TE", bx, by, bz);
			}
		}
	tot.tiles += tile_bad;
	if(tile_bad) {
		/* Every DISTINCT reason once: a chest is re-snapshotted at every
		 * sweep tick, so one slot would otherwise print ~40 times. */
		static char seen[64][256];
		static int seen_n;
		bool dup = false;
		for(int i = 0; i < seen_n; i++)
			if(strcmp(seen[i], why) == 0) dup = true;
		if(!dup) {
			if(seen_n < 64) strcpy(seen[seen_n++], why);
			printf("TILE %sDIVERGENCE boundary=%d chunk=(%d,%d): %s\n", first_tile_reported ? "" : "FIRST ", boundary, x, z, why);
			first_tile_reported = true;
		}
	}
}

/* Beta's generator-side draws in [from, to) vs CaveWii's since the previous
 * boundary. Result bits: Beta int/bool results are i2l-extended, floats are
 * floatToRawIntBits via i2l; CaveWii keeps 32-bit patterns zero extended,
 * so the low 32 bits are compared for those apis. */
static void compare_rng(int boundary, size_t from, size_t to, JSON_Array* labels) {
	size_t cw = 0;
	size_t beta_n = 0;
	for(size_t i = from; i < to; i++) {
		const unsigned char* e = events_bin + i * EVENT_SIZE;
		if(e[0] != EV_RNG && e[0] != EV_SEED) continue;
		if(!beta_event_counts(e, labels)) continue;
		uint32_t site; uint8_t code; int64_t arg, result;
		memcpy(&site, e + 1, 4); code = e[5]; memcpy(&arg, e + 6, 8); memcpy(&result, e + 14, 8);
		if(e[0] == EV_SEED || code == 1) continue; /* seeding: see hook() */
		beta_n++;
		if(boundary == 0) continue; /* construction: count only (see header) */
		if(cw >= draws_n) {
			if(!first_rng_reported) {
				first_rng_reported = true;
				printf("RNG FIRST DIVERGENCE boundary=%d: Beta draw #%zu (%s api=%u) has no CaveWii draw\n",
					   boundary, beta_n, json_array_get_string(labels, site), code);
			}
			tot.rng++;
			continue;
		}
		const struct draw* d = &draws[cw++];
		bool wide = code == 4 || code == 6;
		uint64_t a = wide ? (uint64_t)result : (uint64_t)result & 0xffffffffu;
		uint64_t b = wide ? d->result : d->result & 0xffffffffu;
		bool same = d->api == code && (code != 3 || d->arg == arg) && a == b;
		if(!same) {
			tot.rng++;
			if(!first_rng_reported) {
				first_rng_reported = true;
				printf("RNG FIRST DIVERGENCE boundary=%d draw #%zu: Beta %s api=%u arg=%lld result=%016llx | CaveWii %s:%d api=%u arg=%lld result=%016llx\n",
					   boundary, beta_n, json_array_get_string(labels, site), code, (long long)arg,
					   (unsigned long long)result, d->file ? d->file : "?", d->line, d->api, (long long)d->arg,
					   (unsigned long long)d->result);
			}
		}
	}
	if(boundary == 0) {
		printf("construction draws: Beta %zu, CaveWii %zu%s\n", beta_n, draws_n,
			   tape_dim ? " (Nether: count not compared -- CaveWii builds its Overworld noise at world creation on"
						  " non-hellRNG Randoms; Beta's ChunkProviderHell draws on hellRNG, a state only a disk-loaded"
						  " chunk populated before any terrain generation could observe: worldgen_hell_initial_rng)"
					   : "");
		if(beta_n != draws_n && !tape_dim) tot.construction++;
	} else if(cw != draws_n) {
		tot.rng += draws_n - cw;
		if(!first_rng_reported) {
			first_rng_reported = true;
			printf("RNG FIRST DIVERGENCE boundary=%d: CaveWii drew %zu more values than Beta's %zu (first extra at %s:%d api=%u)\n",
				   boundary, draws_n - cw, beta_n, draws[cw].file ? draws[cw].file : "?", draws[cw].line, draws[cw].api);
		}
	}
	draws_n = 0;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	const char* digests_path = NULL, *digest_key = "tape", *tape_env = "CW_MAPFILL_TAPE";
	bool servicer = false, no_dispatch = false;
	for(int i = 1; i < argc; i++) {
		if(strcmp(argv[i], "--digests") == 0 && i + 1 < argc) digests_path = argv[++i];
		else if(strcmp(argv[i], "--digest-key") == 0 && i + 1 < argc) digest_key = argv[++i];
		else if(strcmp(argv[i], "--tape-env") == 0 && i + 1 < argc) tape_env = argv[++i];
		else if(strcmp(argv[i], "--servicer") == 0) servicer = true;
		else if(strcmp(argv[i], "--no-dispatch") == 0) no_dispatch = true; /* RED control: sweep without the update tail */
	}
	const char* tape_dir = getenv(tape_env);
	if(argc > 1 && argv[1][0] != '-') tape_dir = argv[1];
	if(!tape_dir || !*tape_dir) {
		printf("SKIP: no Beta map tape (%s unset); this run proves nothing\n", tape_env);
		return 77;
	}
	char path[1024];
	snprintf(path, sizeof path, "%s/tape.json", tape_dir);
	JSON_Value* root = json_parse_file(path);
	if(!root) {
		printf("FAIL: CW_MAPFILL_TAPE is set but %s is unreadable\n", path);
		return 1;
	}
	JSON_Object* tape = json_value_get_object(root);
	JSON_Object* prov = json_object_get_object(tape, "provenance");
	const char* record = json_object_get_string(tape, "event_record");
	if(!record || strcmp(record, "<BIBqqI") != 0) {
		printf("FAIL: tape event record %s is not <BIBqqI (re-record with the current recorder)\n", record ? record : "(none)");
		return 1;
	}
	if(digests_path) {
		JSON_Value* dv = json_parse_file(digests_path);
		JSON_Object* d = dv ? json_object_get_object(json_value_get_object(dv), digest_key) : NULL;
		const char* pinned = d ? json_object_get_string(d, "final_sha256") : NULL;
		const char* actual = json_object_get_string(tape, "final_sha256");
		if(!pinned || !actual || strcmp(pinned, actual) != 0) {
			printf("FAIL: tape final_sha256 %s is not the pinned %s (%s)\n", actual ? actual : "(none)", pinned ? pinned : "(none)", digests_path);
			return 1;
		}
	}
	snprintf(path, sizeof path, "%s/chunks.bin", tape_dir);
	chunks_bin = read_file(path, &chunks_len);
	snprintf(path, sizeof path, "%s/events.bin", tape_dir);
	events_bin = read_file(path, &events_len);
	if(!chunks_bin || !events_bin || events_len % EVENT_SIZE != 0) {
		printf("FAIL: chunks.bin/events.bin unreadable or malformed under %s\n", tape_dir);
		return 1;
	}
	int64_t seed = (int64_t)json_object_get_number(prov, "seed");
	int dim = (int)json_object_get_number(prov, "dim");
	tape_dim = dim;
	JSON_Array* boundaries = json_object_get_array(tape, "boundaries");
	JSON_Object* index = json_object_get_object(tape, "chunk_index");
	JSON_Array* labels = json_object_get_array(tape, "labels");
	JSON_Object* randoms = json_object_get_object(tape, "randoms");
	beta_world_rand = (uint32_t)json_object_get_number(randoms, "world_rand");
	beta_generator_rand = (uint32_t)json_object_get_number(randoms, "generator_rand");
	owner_add(beta_generator_rand);
	printf("tape: owned jar md5 %s, seed %lld, dim %d, centre (%d,%d), %zu boundaries, %zu events\n",
		   json_object_get_string(prov, "owned_jar_md5"), (long long)seed, dim,
		   (int)json_array_get_number(json_object_get_array(prov, "center"), 0),
		   (int)json_array_get_number(json_object_get_array(prov, "center"), 1),
		   json_array_get_count(boundaries), events_len / EVENT_SIZE);

	assert(clin_init() && svin_init());
	blocks_init();
	items_init();
	struct thread drain;
	assert(thread_create(&drain, consume, NULL, 64));
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	char dir[256];
	test_fixture_dir("map_trace_replay", dir, sizeof dir);
	assert(MKDIR(dir) == 0);
	memset(&session, 0, sizeof session);
	dict_entity_init(session.entities);
	/* The tile tables (dungeon chest rows, spawner TEs) grow through the
	 * session's te_grow context; a bare memset session has none and
	 * quad_apply_chest/_spawner would drop every dungeon TE. */
	assert(server_local_te_tables_init_heap(&session));
	string_t level;
	string_init_set_str(level, dir);
	struct server_world* w = &session.worlds[0];
	world_rand = &w->rand;
	jrand_test_hook = hook; /* armed before the generator's own construction draws */
	server_world_create(w, level, dim ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD, seed, false);
	string_clear(level);
	w->session = w->local = &session;
	jrand_set_seed(&w->rand, seed); /* the recorder seeds Beta's World.rand the same way */
	JSON_Array* centre = json_object_get_array(prov, "center");
	const int32_t hold_x = (int32_t)json_array_get_number(centre, 0), hold_z = (int32_t)json_array_get_number(centre, 1);
	const int tape_ticks = (int)json_object_get_number(prov, "ticks");
	struct map_data md;
	memset(&md, 0, sizeof md);
	unsigned order_divergences = 0, unexpected_loads = 0, hold_inserts = 0, unloaded_total = 0;
	if(servicer) {
		/* MapData("map_0") as the recorder builds it: scale 3, the hold point
		 * as centre, the tape's dimension, blank colours. */
		map_data_set_defaults(&md, hold_x, hold_z, (int8_t)dim);
		md.scale = (int8_t)json_object_get_number(prov, "scale");
		assert(map_fill_reset());
		map_fill_gen_configure(1, MAP_FILL_GEN_PIN_CAP, 50);
		server_column_observe_chunk = observe;
	}
	const double hold_ex = hold_x + 0.5, hold_ez = hold_z + 0.5;
	uint32_t stat_at_hold = 0, fopen_at_hold = 0, fread_at_hold = 0, hold_fopen_delta = 0, hold_fread_delta = 0;

	size_t event_from = 0;
	unsigned nested = 0;
	for(size_t b = 0; b < json_array_get_count(boundaries); b++) {
		JSON_Object* rec = json_array_get_object(boundaries, b);
		const char* kind = json_object_get_string(rec, "kind");
		size_t event_to = (size_t)json_object_get_number(rec, "event_end");
		JSON_Array* inserts = json_object_get_array(rec, "inserts");
		JSON_Array* pops = json_object_get_array(rec, "populates");
		unsigned beta_runs = 0;
		for(size_t i = 0; i < json_array_get_count(pops); i++)
			beta_runs += strcmp(json_array_get_string(json_array_get_array(pops, i), 0), "run") == 0;
		unsigned pops_before = server_world_test_population_calls;
		if(strcmp(kind, "insert") == 0 && servicer && strcmp(json_object_get_string(rec, "phase"), "hold") == 0) {
			/* The real path: sweep (requests in Beta's visit order), then the
			 * update tail's one forced insertion per tick, until the provider
			 * installs something. The installed chunk must be THIS boundary's. */
			int x = (int)json_object_get_number(rec, "x"), z = (int)json_object_get_number(rec, "z");
			size_t before = observed_n;
			unsigned spins = 0;
			if(!hold_inserts) {
				stat_at_hold = server_world_region_stat_count();
				region_archive_io_stats(&fopen_at_hold, &fread_at_hold, NULL);
			}
			while(observed_n == before && spins < 400) {
				map_fill_tick(w);
				item_map_update_data_w(w, &md, hold_ex, hold_ez);
				if(!no_dispatch) server_local_test_map_gen_service(&session, true);
				spins++;
				if(observed_n == before) thread_msleep(1); /* the worker's verdict */
			}
			{
				uint32_t fo, fr;
				region_archive_io_stats(&fo, &fr, NULL);
				hold_fopen_delta = fo - fopen_at_hold;
				hold_fread_delta = fr - fread_at_hold;
			}
			hold_inserts++;
			if(observed_n == before) {
				tot.loads++;
				printf("LOAD DIVERGENCE boundary=%zu: the held map never inserted (%d,%d) in 400 ticks\n", b, x, z);
			} else {
				if(observed_n - before != 1) {
					unexpected_loads += (unsigned)(observed_n - before - 1);
					printf("ORDER DIVERGENCE boundary=%zu: one tick installed %zu chunks, Beta one\n", b, observed_n - before);
				}
				if(observed[2 * before] != x || observed[2 * before + 1] != z) {
					order_divergences++;
					if(order_divergences == 1)
						printf("ORDER FIRST DIVERGENCE boundary=%zu: Beta inserted (%d,%d), the held map inserted (%d,%d)\n",
							   b, x, z, observed[2 * before], observed[2 * before + 1]);
				}
			}
		} else if(strcmp(kind, "insert") == 0) {
			int x = (int)json_object_get_number(rec, "x"), z = (int)json_object_get_number(rec, "z");
			for(size_t i = 0; i < json_array_get_count(inserts); i++)
				nested += json_array_get_number(json_array_get_array(inserts, i), 2) > 0;
			struct server_chunk* sc = NULL;
			bool ok = server_world_load_chunk(w, x, z, &sc);
			if(!ok || !sc) {
				tot.loads++;
				printf("LOAD DIVERGENCE boundary=%zu: CaveWii load_chunk(%d,%d) returned %d\n", b, x, z, ok);
			}
		} else if(strcmp(kind, "prewalk") == 0) {
			for(size_t i = 0; i < json_array_get_count(inserts); i++) {
				JSON_Array* ins = json_array_get_array(inserts, i);
				if(json_array_get_number(ins, 2) > 0) { nested++; continue; }
				struct server_chunk* sc = NULL;
				if(!server_world_load_chunk(w, (int)json_array_get_number(ins, 0), (int)json_array_get_number(ins, 1), &sc) || !sc)
					tot.loads++;
			}
		} else if(strcmp(kind, "unload") == 0) {
			/* MAPFILL S2 r3 (--unload-prewalk): Beta saved every prewalk
			 * chunk through its ChunkLoader and dropped it; CaveWii saves +
			 * erases its resident set the same way (the evictor's path), so
			 * the hold's insertions are a MIXED saved/fresh history. */
			size_t n = dict_server_chunks_size(w->chunks), k = 0;
			uint64_t* ids = malloc((n ? n : 1) * sizeof *ids);
			assert(ids);
			dict_server_chunks_it_t it;
			for(dict_server_chunks_it(it, w->chunks); !dict_server_chunks_end_p(it); dict_server_chunks_next(it))
				ids[k++] = dict_server_chunks_ref(it)->key;
			for(k = 0; k < n; k++)
				if(!server_world_save_chunk(w, true, S_CHUNK_X(ids[k]), S_CHUNK_Z(ids[k])))
					tot.loads++;
			free(ids);
			unloaded_total += (unsigned)n;
			printf("unload: %zu chunks saved and dropped (resident now %zu)\n", n, dict_server_chunks_size(w->chunks));
		}
		unsigned cw_runs = server_world_test_population_calls - pops_before;
		if(cw_runs != beta_runs) {
			tot.pops++;
			if(tot.pops == 1)
				printf("POPULATE FIRST DIVERGENCE boundary=%zu (%s): Beta ran %u populations, CaveWii %u\n",
					   b, kind, beta_runs, cw_runs);
		}
		JSON_Object* snaps = json_object_get_object(rec, "snapshots");
		for(size_t i = 0; i < json_object_get_count(snaps); i++)
			compare_chunk(w, index, (int)b, json_object_get_name(snaps, i), json_value_get_object(json_object_get_value_at(snaps, i)));
		if(strcmp(kind, "tick") == 0 || strcmp(kind, "init") == 0 || strcmp(kind, "prewalk") == 0 || strcmp(kind, "unload") == 0) {
			/* full-residency boundary: the same resident set size */
			size_t beta_resident = json_object_get_count(snaps), cw_resident = dict_server_chunks_size(w->chunks);
			if(beta_resident != cw_resident) {
				tot.residency++;
				if(tot.residency == 1)
					printf("RESIDENCY FIRST DIVERGENCE boundary=%zu: Beta %zu resident, CaveWii %zu\n", b, beta_resident, cw_resident);
			}
		}
		compare_rng((int)b, event_from, event_to, labels);
		event_from = event_to;
		tot.boundaries++;
	}
	jrand_test_hook = NULL;
	unsigned colour_diffs = 0;
	bool colours_checked = false;
	if(servicer) {
		server_column_observe_chunk = NULL;
		/* Beta's last sweep painted every column from the finished world only
		 * when >= 16 sweeps followed its last insertion (insertions end by
		 * sweep 16). Then our map, swept 16 more times over the same finished
		 * world, must show the same 16384 colours. */
		struct map_fill_gen_stats gs;
		map_fill_gen_get_stats(&gs);
		printf("servicer: hold insertions %u, units %u (fresh %u saved-from-record %u sync %u failed %u dropped %u), queue peak %u, pins peak %u, releases %u, unit max %u us; unloaded before the hold %u, stat/open/read on the hold's ticks %u/%u/%u\n",
			   hold_inserts, gs.units, gs.fresh, gs.saved, gs.sync_loads, gs.failed, gs.dropped, gs.queue_peak, gs.pins_peak, gs.pin_releases, gs.unit_max_us,
			   unloaded_total, server_world_region_stat_count() - stat_at_hold, hold_fopen_delta, hold_fread_delta);
		if(unloaded_total && gs.saved == 0) {
			printf("FAIL: the hold loaded saved chunks but none came through the worker's record (sync %u)\n", gs.sync_loads);
			unexpected_loads++;
		}
		if(stat_at_hold != server_world_region_stat_count() || hold_fread_delta) {
			printf("FAIL: the hold's ticks issued %u stat and %u fread calls (no SD read on the tick)\n",
				   server_world_region_stat_count() - stat_at_hold, hold_fread_delta);
			unexpected_loads++;
		}
		printf("servicer idle: empty %u blocked %u owed %u prev %u slack %u spacing %u pins %u pool %u light %u failed %u owned %u budget %u pending %u\n", gs.idle[0], gs.idle[1], gs.idle[2], gs.idle[3], gs.idle[4], gs.idle[5], gs.idle[6], gs.idle[7], gs.idle[8], gs.idle[9], gs.idle[10], gs.idle[11], gs.idle[12]);
		if(tape_ticks >= 32) {
			for(int t = 0; t < 16; t++) {
				map_fill_tick(w);
				item_map_update_data_w(w, &md, hold_ex, hold_ez);
			}
			snprintf(path, sizeof path, "%s/colors.bin", tape_dir);
			size_t colors_len = 0;
			unsigned char* colors = read_file(path, &colors_len);
			if(!colors || colors_len < (size_t)tape_ticks * MAP_DATA_COLORS_SIZE) {
				printf("FAIL: %s unreadable or short\n", path);
				colour_diffs = 1;
			} else {
				const unsigned char* last = colors + (size_t)(tape_ticks - 1) * MAP_DATA_COLORS_SIZE;
				for(unsigned i = 0; i < MAP_DATA_COLORS_SIZE; i++)
					if(last[i] != md.colors[i]) {
						if(!colour_diffs)
							printf("COLOUR FIRST DIVERGENCE pixel (%u,%u): Beta %u, CaveWii %u\n", i % MAP_DATA_DIM, i / MAP_DATA_DIM, last[i], md.colors[i]);
						colour_diffs++;
					}
				colours_checked = true;
				printf("colours vs Beta sweep %d: %u differing pixels of %u\n", tape_ticks, colour_diffs, (unsigned)MAP_DATA_COLORS_SIZE);
			}
			free(colors);
		}
		map_fill_shutdown();
	}
	printf("TOTAL boundaries=%llu chunks=%llu ids=%llu meta=%llu height=%llu populated=%llu tiles=%llu residency=%llu loads=%llu "
		   "populate_count=%llu construction_count=%llu rng=%llu light(informational)=%llu nested_beta_insertions=%u generator_randoms=%zu\n",
		   tot.boundaries, tot.chunks, tot.ids, tot.meta, tot.height, tot.populated, tot.tiles, tot.residency, tot.loads,
		   tot.pops, tot.construction, tot.rng, tot.light, nested, gen_owners_n);
	printf("tape digest: final_sha256=%s\n", json_object_get_string(tape, "final_sha256"));
	server_world_discard(w);
	dict_entity_clear(session.entities);
	te_grow_ctx_free(&session.te_grow);
	test_fixture_dir_cleanup(dir);
	if(tot.ids || tot.meta || tot.height || tot.populated || tot.tiles || tot.residency || tot.loads || tot.pops
	   || tot.construction || tot.rng || order_divergences || unexpected_loads || colour_diffs) {
		printf("FAIL: CaveWii diverges from the real Beta 1.7.3 jar under map-order insertion (see FIRST DIVERGENCE lines)%s\n",
			   servicer ? " [servicer: held map through the real sweep + update tail]" : "");
		return 1;
	}
	printf("PASS: blocks, metadata, heights, populated flags, tile entities, residency, population counts, construction draw "
		   "count and the generator RNG stream match the Beta tape at every boundary%s%s\n",
		   servicer ? "; the held map alone inserted every chunk in Beta's order" : "",
		   colours_checked ? "; final colours equal Beta's last sweep" : "");
	return 0;
}
