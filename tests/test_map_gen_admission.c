/* GPL-3.0-or-later. MAPFILL S2 "Full 128": the held-map generation step's
 * admission, prediction, pins, liveness escape and refusal handling at the
 * map_fill_gen_service seam (a bare world, every gate driven explicitly),
 * then the 128-block reach through server_local_test_map_gen_service with
 * admission ON, the saved-chunk path (S2 r3: installed from the IO worker's
 * record, zero stat/open/read on the tick), the deferred-population order
 * (S2 r3: a deferred origin stops the chain, the owed retry restores Beta's
 * order and the shared hellRNG history), the two-world failure cost, and a
 * Bucket A signature (map fill == walking-order control, pinned). The
 * production update body is driven by test_map_gen_live; Beta byte parity by
 * test_map_trace_replay --servicer.
 *
 * RED before S2: the sweep never requested generation (absent chunks stayed
 * MAP_FILL_NEEDS_GENERATION forever), so the reach assertion fails on HEAD.
 * RED on S2 r2 (each named at its section): stat per miss probe; saved heads
 * popped as "saved_left" and never installed; a deferred first origin let the
 * second origin draw hellRNG first; a failed attempt in world 0 let world 1
 * dispatch in the same update; the stall escape reset on an interleaved
 * PREV refusal; 200-update escape counted on. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "block/blocks.h"
#include "column_observer.h"
#include "item/items.h"
#include "item/items/item_map.h"
#include "network/client_interface.h"
#include "network/map_data.h"
#include "network/map_fill.h"
#include "platform/hw_telemetry.h"
#include "platform/hw_tel_ring.h"
#include "network/region_archive.h"
#include "network/region_pool.h"
#include "platform/time.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "platform/thread.h"
#include "support/test_fixture_dir.h"
#include "worldgen/java_random.h"

/* Test-only storage starvation: release the helper for 1 ms every K ticks.
 * Default off; the registered starved run sets K=50. */
static unsigned helper_gate;
static void helper_turn(unsigned tick) {
	if(helper_gate && tick % helper_gate == 0) {
		region_archive_test_io_hold(false);
		thread_msleep(1);
		region_archive_test_io_hold(true);
	}
}
static struct server_local session;
static struct map_data md;
static int32_t last_x, last_z;
static unsigned loads;
/* Loaded PC schedulers can overshoot several injected sleeps in a row. */
enum { TIMING_FIXTURE_ATTEMPTS = 20 };
static bool replay_slow_dispatch;
static int32_t replay_slow_coord;
/* HELD-MAP: one slow install of (cap_slow_x, cap_slow_z), cap_slow_ms long */
static int32_t cap_slow_x, cap_slow_z;
static unsigned cap_slow_ms;
/* every installed chunk in order (any world) */
static int32_t seq[1024][2];
static unsigned seq_n;
static void observe(struct server_world* w, int32_t x, int32_t z, const struct server_chunk* sc, bool loaded) {
	(void)sc;
	if(!w || !loaded) return;
	if(replay_slow_dispatch && x == replay_slow_coord && z == replay_slow_coord) {
		replay_slow_dispatch = false;
		thread_msleep(79); /* measured inside the production insertion */
	}
	if(cap_slow_ms && x == cap_slow_x && z == cap_slow_z) {
		const unsigned ms = cap_slow_ms;
		cap_slow_ms = 0;
		thread_msleep(ms);
	}
	last_x = x;
	last_z = z;
	loads++;
	if(seq_n < 1024) { seq[seq_n][0] = x; seq[seq_n][1] = z; }
	seq_n++;
}
static void* consume(void* unused) {
	(void)unused;
	for(;;) {
		clin_drain_discard();
		thread_msleep(1);
	}
	return NULL;
}
static void sweep(struct server_world* w) {
	map_fill_tick(w);
	item_map_update_data_w(w, &md, 0.5, 0.5);
}
static size_t resident(struct server_world* w) {
	return dict_server_chunks_size(w->chunks);
}
/* WII1 RED survey (Opus CHANGE 2): with CW_WII1_RED_SURVEY=1 a failed WII1
 * check is printed and counted instead of aborting, so one RED run shows
 * the ABSENT head, the SAVED head and the retiring head; main() still fails
 * at the end. Without the variable it is a plain assert. */
static unsigned s_wii1_failures;
static bool s_wii1_survey;
#define WII1_CHECK(cond, msg) \
	do { \
		if(cond) break; \
		if(!s_wii1_survey) assert((cond) && msg); \
		printf("RED: %s\n", msg); \
		s_wii1_failures++; \
	} while(0)
static struct map_fill_gen_stats stats(void) {
	struct map_fill_gen_stats g;
	map_fill_gen_get_stats(&g);
	return g;
}
static bool service(struct server_world* w, const struct map_fill_gen_admission* adm, bool* attempted) {
	bool a = false;
	bool r = map_fill_gen_service(w, adm, &a);
	if(attempted) *attempted = a;
	return r;
}
/* S1's verdict for the head arrives from the worker a tick or two later;
 * keep sweeping until the head is no longer PENDING. */
static bool service_settled(struct server_world* w, struct map_fill_gen_admission* adm) {
	for(unsigned spin = 0; spin < 64; spin++) {
		unsigned pending = stats().idle[MFG_IDLE_PENDING];
		bool r = service(w, adm, NULL);
		if(stats().idle[MFG_IDLE_PENDING] == pending)
			return r;
		thread_msleep(2);
		sweep(w);
	}
	return false;
}
/* FNV-1a over the five arrays + populated flag of one chunk */
static uint64_t fnv(uint64_t h, const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
	return h;
}
static uint64_t chunk_digest(struct server_world* w, int32_t x, int32_t z) {
	struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(x, z));
	if(!sc) return 0;
	uint64_t h = 1469598103934665603ull;
	h = fnv(h, sc->ids, 16 * 16 * 128);
	h = fnv(h, sc->metadata, 16 * 16 * 128 / 2);
	h = fnv(h, sc->heightmap, 256);
	uint8_t pop = sc->populated;
	return fnv(h, &pop, 1);
}
static uint64_t area_digest(struct server_world* w, int cx0, int cz0, int cx1, int cz1) {
	uint64_t h = 1469598103934665603ull;
	for(int cx = cx0; cx <= cx1; cx++)
		for(int cz = cz0; cz <= cz1; cz++) {
			uint64_t d = chunk_digest(w, cx, cz);
			h = fnv(h, &d, sizeof d);
		}
	return h;
}
static void io_counts(uint32_t* stat_n, uint32_t* fopen_n, uint32_t* fread_n) {
	*stat_n = server_world_region_stat_count();
	region_archive_io_stats(fopen_n, fread_n, NULL);
}
static void make_dir(char* dir, size_t n, const char* name) {
	test_fixture_dir(name, dir, n);
	assert(MKDIR(dir) == 0);
}

int main(void) {
	helper_gate = getenv("CW_DIAG_GATE") ? (unsigned)atoi(getenv("CW_DIAG_GATE")) : 0;
	setvbuf(stdout, NULL, _IONBF, 0);
	s_wii1_survey = getenv("CW_WII1_RED_SURVEY") && *getenv("CW_WII1_RED_SURVEY") == '1';
	assert(clin_init() && svin_init());
	blocks_init();
	items_init();
	struct thread drain;
	assert(thread_create(&drain, consume, NULL, 64));
	char dir[256];
	make_dir(dir, sizeof dir, "map_gen_admission");
	memset(&session, 0, sizeof session);
	dict_entity_init(session.entities);
	assert(server_local_te_tables_init_heap(&session));
	string_t level;
	string_init_set_str(level, dir);
	struct server_world* w = &session.worlds[0];
	server_world_create(w, level, WORLD_DIM_OVERWORLD, 42, false);
	string_clear(level);
	w->session = w->local = &session;
	jrand_set_seed(&w->rand, 42); /* World.rand pinned: the fluid/tick randomness is Beta's World.rand, seeded per process otherwise */
	server_column_observe_chunk = observe;

	map_data_set_defaults(&md, 0, 0, 0);
	md.scale = 3; /* Beta: 128 / (1 << 3) = 16 pixels = 128 blocks of reach */
	assert(map_fill_reset());
	map_fill_gen_configure(3, 128, 100);
	assert(server_world_evict_hold != NULL && server_world_save_observe != NULL);

	/* ---- 1. Admission: every gate refuses before the first insertion. The
	 * deadline is the maintainer's 100 ms step (11-07); an unmeasured part
	 * is priced at walking's measured maximum, else a quarter of the
	 * deadline (25) -- r3b, so a cold multi-population head is admitted. ---- */
	sweep(w);
	struct map_fill_gen_stats g = stats();
	assert(g.requests > 0 && g.queue == g.requests && resident(w) == 0);
	printf("sweep 1 queued %u chunks (first stripes of Beta's visit order)\n", g.requests);
	const struct map_fill_gen_admission ok = {.deadline_ms = 100, .pool_free = UINT32_MAX};
	struct map_fill_gen_admission adm;
	adm = ok; adm.blocked = true;
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_BLOCKED] == 1);
	adm = ok; adm.ticks_owed = 1;
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_OWED] == 1);
	adm = ok; adm.prev_update_ms = 101;
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_PREV] == 1);
	adm = ok; adm.pool_free = 0;
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_POOL] == 1);
	adm = ok; adm.budget_cap = 256; adm.budget_occupied = 256 - 9 - 18 + 1;
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_BUDGET] == 1);
	adm = ok; adm.elapsed_ms = 76; /* 76 + the 25 ms prior (a quarter of the deadline: no walking cost measured here) > 100 */
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_SLACK] == 1);
	assert(resident(w) == 0 && stats().attempts == 0);
	uint32_t stat0, fopen0, fread0;
	io_counts(&stat0, &fopen0, &fread0);
	adm = ok;
	bool attempted = false;
	for(unsigned spin = 0; spin < 64 && resident(w) == 0; spin++) {
		if(service(w, &adm, &attempted)) break;
		thread_msleep(2);
		sweep(w);
	}
	assert(resident(w) == 1 && stats().units == 1 && stats().fresh == 1 && attempted);
	/* K-tick spacing (3): the next two updates refuse, the third inserts. */
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_SPACING] == 1);
	assert(!service_settled(w, &adm) && stats().idle[MFG_IDLE_SPACING] == 2);
	{
		/* HELD-MAP-3 Commit A (map_stages): the insertion below is one unit of
		 * one "update" [u0, u1]; its row splits it per provider stage and
		 * names the rest of the update (before / tail). Diagnostic only. */
		char row[1880];
		/* the units above ran with telemetry off: their update end folds none */
		assert(!hw_telemetry_active());
		map_fill_stages_update_end(time_get(), time_get());
		assert(map_fill_stages_format(row, sizeof row) == 0 && "telemetry off folds no unit");
		struct hw_telemetry_config tcfg = {.enabled = true, .host = "127.0.0.1",
			.port = 39018, .run_id = "c81a", .profile = "far_walk_6m"};
		assert(hw_telemetry_init(&tcfg) && hw_telemetry_active());
		/* hold the MAPOB mailbox so update_end folds but cannot stage */
		assert(hw_telemetry_diag_stage(HW_DIAG_MAPOB, "{\"event\":\"map_overbudget\",\"test\":1}"));
		const ptime_t u0 = time_get();
		assert(service_settled(w, &adm) && resident(w) == 2);
		const ptime_t u1 = time_get();
		map_fill_stages_update_end(u0, u1);
		map_fill_stages_update_end(u0, u1); /* a second update end without a unit folds nothing */
		hw_telemetry_shutdown(); /* the rest of this test runs telemetry-off as before */
		const size_t n = map_fill_stages_format(row, sizeof row);
		printf("map_stages: %s\n", row);
		assert(n > 0 && n < sizeof row && row[n - 1] == '}');
		assert(strstr(row, "\"event\":\"map_stages\"") && strstr(row, "\"units\":1,"));
		assert(strstr(row, "\"lost_stages\":0,\"unended\":0,"));
		assert(strstr(row, "\"terrain\":[1,") && strstr(row, "\"terrain_light\":[1,"));
		/* the worst unit's own stage list names its terrain stage (a zero-us
		 * load_miss note may precede it) */
		assert(strstr(row, "\"stages\":[[") && strstr(strstr(row, "\"stages\":[["), "[\"terrain\",")
			   && strstr(row, "\"deadline_us\":100000"));
		unsigned before = 0, unit = 0, tail = 0, update = 0;
		const char* wst = strstr(row, "\"worst\":{");
		assert(wst && sscanf(strstr(wst, "\"before_us\":"), "\"before_us\":%u,\"unit_us\":%u,\"tail_us\":%u,\"update_us\":%u",
							 &before, &unit, &tail, &update) == 4);
		assert(unit > 0 && before + unit + tail <= update + 2 && update <= (unsigned)time_diff_us(u0, u1) + 1);
		/* R99 P1: the row is a classified diagnostic. A full FIFO (3 occupied
		 * slots) refuses it into diag_skips, never drops / tel_drop; with ONE
		 * occupied slot it still leaves the slots other producers keep. */
		static struct cw_tel_ring ring;
		assert(cw_tel_is_memdiag(row) && !cw_tel_is_boost_sample(row));
		for(unsigned occupied = 1; occupied <= 3; occupied += 2) {
			memset(&ring, 0, sizeof ring);
			for(unsigned k = 0; k < occupied; k++)
				assert(cw_tel_publish(&ring, "{\"event\":\"filler\"}"));
			assert(!cw_tel_publish_observer(&ring, row));
			printf("map_stages vs %u occupied slots: drops %u diag_skips %u\n", occupied,
				   ring.drops, ring.diag_skips);
			assert(ring.drops == 0 && ring.diag_skips == 1 && ring.boost_skips == 0);
		}
		memset(&ring, 0, sizeof ring);
		assert(cw_tel_publish_observer(&ring, row) && ring.drops == 0 && ring.diag_skips == 0);
	}
	g = stats();
	printf("admission: units %u, prediction terrain %u ms / population %u ms (measured), idle blocked/owed/prev/pool/budget/slack/spacing = %u/%u/%u/%u/%u/%u/%u\n",
		   g.units, g.pred_terrain_ms, g.pred_pop_ms, g.idle[MFG_IDLE_BLOCKED], g.idle[MFG_IDLE_OWED], g.idle[MFG_IDLE_PREV],
		   g.idle[MFG_IDLE_POOL], g.idle[MFG_IDLE_BUDGET], g.idle[MFG_IDLE_SLACK], g.idle[MFG_IDLE_SPACING]);
	assert(g.unit_max_us > 0 && g.pred_terrain_ms > 0);
	/* the deadline: an update already at it never admits */
	adm = ok; adm.elapsed_ms = 100;
	for(unsigned t = 0; t < 10; t++) assert(!service_settled(w, &adm));
	assert(stats().units == 2 && "no starvation grant: the deadline is never crossed on purpose");
	/* S2 r3: the ABSENT verdict reached the loader: no stat / open / read */
	uint32_t stat1, fopen1, fread1;
	io_counts(&stat1, &fopen1, &fread1);
	printf("fresh insertions: stat %u open %u read %u (deltas), probe hints %u\n",
		   stat1 - stat0, fopen1 - fopen0, fread1 - fread0, server_world_probe_hint_skips());
	assert(stat1 == stat0 && fopen1 == fopen0 && fread1 == fread0 && "RED on r2: the loader stat()ed the missing region on every miss");
	assert(server_world_probe_hint_skips() == 2);

	/* ---- 2. The evictor never picks a pinned insertion. ---- */
	w_coord_t ex, ez;
	assert(stats().pins == 2);
	bool picked = server_world_furthest_chunk(w, 0, -1, -1, -1, 100, 100, &ex, &ez);
	assert(!picked && "both resident chunks are pinned insertions");

	/* ---- 3. A refused head keeps its place (strict FIFO): at least THREE
	 * refusals (r1 discarded a head after three), then the SAME head is the
	 * next insertion and the sequence continues in Beta's order. ---- */
	map_fill_gen_configure(1, 128, 100);
	adm = ok;
	w->gen_storage_failed = true;
	unsigned loads_before = loads;
	for(unsigned t = 0; t < 70; t++) (void)service_settled(w, &adm);
	g = stats();
	printf("refusal: %u refusals (storage stop), attempts %u, dropped %u, units %u\n", g.failed, g.attempts, g.dropped, g.units);
	assert(g.failed >= 3 && g.dropped == 0 && g.units == 2 && loads == loads_before);
	assert(g.attempts == 2 + g.failed && "every refused attempt counted as an attempt (budget)");
	w->gen_storage_failed = false;
	for(unsigned t = 0; t < 40 && loads == loads_before; t++) (void)service_settled(w, &adm);
	g = stats();
	assert(loads == loads_before + 1 && g.units == 3 && g.dropped == 0);
	printf("refusal: then the SAME head (%d,%d) inserted next; dropped %u\n", last_x, last_z, g.dropped);
	/* the head after refusal is Beta's next chunk: (-8,-9),(-8,-8),(-8,-7) is the start of the visit order */
	assert(seq[0][0] == -8 && seq[0][1] == -9 && seq[1][0] == -8 && seq[1][1] == -8 && last_x == -8 && last_z == -7);

	/* ---- 4. Liveness escape: a cap-shaped refusal that never clears drops
	 * the oldest pins after 200 such updates instead of wedging -- and an
	 * interleaved PREV refusal (Opus r2 N3) does not restart the count. ---- */
	{
		unsigned t = 0;
		for(; t < 260 && stats().stalls == 0; t++) {
			adm = ok;
			adm.pool_free = 0;
			if(t % 50 == 49) adm.prev_update_ms = 101; /* one slow update every 50 */
			(void)service_settled(w, &adm);
		}
		g = stats();
		printf("stall: pool refused with a PREV every 50th update: escape after %u updates, stalls %u, force_drops %u, pins %u, idle prev %u\n",
			   t, g.stalls, g.pin_force_drops, g.pins, g.idle[MFG_IDLE_PREV]);
		assert(g.stalls == 1 && g.pin_force_drops == 2 && g.pins == 1);
		assert(t > 200 && t <= 210 && "RED on r2: the PREV refusal reset the stall count, the escape never fired");
		picked = server_world_furthest_chunk(w, 0, -1, -1, -1, 100, 100, &ex, &ez);
		assert(picked && "a force-dropped pin is evictable");
	}

	/* ---- 5. Full 128 through the real update tail (admission on, K = 1):
	 * every sampled chunk of a stationary scale-3 hold at (0,0) becomes
	 * resident: 16 x 17 chunk columns (-8..7) x (-9..7), nothing beyond. No
	 * stat / open / read on any tick (fresh world: every head is ABSENT). ---- */
	io_counts(&stat0, &fopen0, &fread0);
	unsigned ticks = 0;
	/* LOADRED: each head waits for its S1 verdict from the storage helper
	 * THREAD, so the ticks a fill takes = the helper's wall-clock latency /
	 * the cost of one test tick (a loaded PC or the Wii runs the helper later
	 * per tick). Bound the loop by progress in wall time, never by a tick
	 * count: a real stall (no insertion for 10 s) still ends it and the
	 * reach / units asserts below fail. */
	ptime_t prog_t = time_get();
	uint32_t prog_units = 0;
	if(helper_gate) region_archive_test_io_hold(true);
	for(;; ticks++) {
		helper_turn(ticks);
		sweep(w);
		server_local_test_map_gen_service(&session, false);
		g = stats();
		if(ticks > 32 && g.queue == 0 && g.idle[MFG_IDLE_EMPTY] > 16)
			break;
		if(g.units != prog_units) {
			prog_units = g.units;
			prog_t = time_get();
		} else if(time_diff_ms(prog_t, time_get()) > 10000) {
			printf("STALL: no insertion for 10 s at tick %u (units %u, pending %u)\n", ticks, g.units, g.idle[MFG_IDLE_PENDING]);
			break;
		}
	}
	if(helper_gate) region_archive_test_io_hold(false);
	g = stats();
	io_counts(&stat1, &fopen1, &fread1);
	printf("fill: %u ticks, units %u (fresh %u saved %u sync %u), queue peak %u, pins peak %u, releases %u, unit max %u us, fill_ticks %u, idle slack %u pending %u, scan max %u us; stat/open/read deltas %u/%u/%u\n",
		   ticks, g.units, g.fresh, g.saved, g.sync_loads, g.queue_peak, g.pins_peak, g.pin_releases, g.unit_max_us, g.fill_ticks,
		   g.idle[MFG_IDLE_SLACK], g.idle[MFG_IDLE_PENDING], g.scan_max_us, stat1 - stat0, fopen1 - fopen0, fread1 - fread0);
	size_t missing = 0;
	for(int cx = -8; cx <= 7; cx++)
		for(int cz = -9; cz <= 7; cz++)
			if(!server_world_is_chunk_loaded(w, cx, cz)) {
				if(!missing) printf("MISSING first: chunk (%d,%d)\n", cx, cz);
				missing++;
			}
	printf("reach: %zu of 272 sampled chunks resident, %zu resident in all\n", 272 - missing, resident(w));
	assert(missing == 0 && "the held map must reach 128 blocks (Beta ItemMap radius) in every direction");
	assert(!server_world_is_chunk_loaded(w, 8, 0) && !server_world_is_chunk_loaded(w, 0, 8)
		   && !server_world_is_chunk_loaded(w, -9, 0) && !server_world_is_chunk_loaded(w, 0, -10)
		   && "no chunk beyond Beta's reach is generated");
	assert(g.dropped == 0 && g.sync_loads == 0 && g.saved == 0);
	assert(stat1 == stat0 && fopen1 == fopen0 && fread1 == fread0 && "no SD probe or read on the tick for a fresh hold");
	size_t unpopulated = 0;
	for(int cx = -8; cx <= 6; cx++)
		for(int cz = -9; cz <= 6; cz++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
			if(!sc || !sc->populated) unpopulated++;
		}
	printf("population: %zu interior origins unpopulated, owed %u done %u, population stops %u\n", unpopulated, g.owed, g.owed_done, server_world_population_stops());
	assert(unpopulated == 0);
	int32_t px = 64 + 120 / 8, pz = 64;
	for(int t = 0; t < 16; t++) sweep(w);
	assert(md.colors[px + pz * MAP_DATA_DIM] != 0 && md.colors[64 + (64 + 15) * MAP_DATA_DIM] != 0);
	const uint64_t map_digest = area_digest(w, -8, -9, 7, 7);
	const unsigned map_seq_n = seq_n;
	printf("signature: map-filled area digest %016llx over %u insertions\n", (unsigned long long)map_digest, map_seq_n);

	/* ---- 6. Pins drain once settled (<= 2 per update, insertion order). ---- */
	unsigned held = 0;
	for(; held < 400 && stats().pins; held++) {
		sweep(w);
		server_local_test_map_gen_service(&session, false);
	}
	g = stats();
	printf("pins: %u left after %u held updates (peak %u, released %u, dropped %u, force %u)\n", g.pins, held, g.pins_peak, g.pin_releases, g.pin_drops, g.pin_force_drops);
	assert(g.pins == 0 && g.pins_peak > 0 && g.pin_releases > 0);
	picked = server_world_furthest_chunk(w, 0, -1, -1, -1, 100, 100, &ex, &ez);
	assert(picked && "with no pins left the evictor can pick again");

	/* ---- 7. Bucket A signature: the same 272 chunks loaded by the ORDINARY
	 * provider (walking's loader) in the same order, in the same session
	 * slot, give the same bytes; the value is pinned (seed 42, hold (0,0),
	 * scale 3; a self-golden of the generator -- Beta parity is
	 * test_map_trace_replay's tape). ---- */
	{
		static uint64_t map_chunk[16][17];
		for(int cx = -8; cx <= 7; cx++)
			for(int cz = -9; cz <= 7; cz++)
				map_chunk[cx + 8][cz + 9] = chunk_digest(w, cx, cz);
		server_column_observe_chunk = NULL;
		map_fill_shutdown();
		server_world_discard(w);
		test_fixture_dir_cleanup(dir);
		char cdir[256];
		make_dir(cdir, sizeof cdir, "map_gen_admission_ctrl");
		string_init_set_str(level, cdir);
		server_world_create(w, level, WORLD_DIM_OVERWORLD, 42, false);
		string_clear(level);
		w->session = w->local = &session;
	jrand_set_seed(&w->rand, 42); /* World.rand pinned: the fluid/tick randomness is Beta's World.rand, seeded per process otherwise */
		assert(map_seq_n <= 1024);
		for(unsigned k = 0; k < map_seq_n; k++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(w, seq[k][0], seq[k][1], &sc) && sc);
		}
		const uint64_t ctrl_digest = area_digest(w, -8, -9, 7, 7);
		unsigned diffs = 0;
		for(int cx = -8; cx <= 7; cx++)
			for(int cz = -9; cz <= 7; cz++)
				if(map_chunk[cx + 8][cz + 9] != chunk_digest(w, cx, cz)) {
					if(diffs < 8) printf("signature DIFF chunk (%d,%d)\n", cx, cz);
					diffs++;
				}
		printf("signature: control (ordinary loader, same order, same slot) digest %016llx; %u of 272 chunks differ\n", (unsigned long long)ctrl_digest, diffs);
		assert(ctrl_digest == map_digest && "the map's insertions are the ordinary provider's bytes (no-map vs map play identical)");
		assert(map_digest == 0x2ac79d6e0d275e44ull || (printf("PIN: new signature %016llx (update the pin only with a Beta-cited reason)\n", (unsigned long long)map_digest), 0));
		server_world_discard(w);
		test_fixture_dir_cleanup(cdir);
	}

	/* ---- 8. Saved chunks (S2 r3, Sol r2 N1): a head that is SAVED is
	 * installed from the IO worker's record copy, through the ordinary
	 * loader, in order, with its populations -- zero stat/open/read on the
	 * tick -- and a chunk saved with TerrainPopulated=0 gets its population
	 * when its quadrant completes. RED on r2: "saved_left", never resident. */
	{
		make_dir(dir, sizeof dir, "map_gen_admission_saved");
		string_init_set_str(level, dir);
		server_world_create(w, level, WORLD_DIM_OVERWORLD, 42, false);
		string_clear(level);
		w->session = w->local = &session;
	jrand_set_seed(&w->rand, 42); /* World.rand pinned: the fluid/tick randomness is Beta's World.rand, seeded per process otherwise */
		/* a 3x3 block at the start of Beta's visit order, plus the lone
		 * (-6,-6) whose quadrants stay incomplete (TerrainPopulated = 0) */
		static const int32_t pre[][2] = {{-8, -9}, {-8, -8}, {-8, -7}, {-7, -9}, {-7, -8}, {-7, -7}, {-6, -9}, {-6, -8}, {-6, -7}, {-6, -6}};
		const unsigned npre = sizeof pre / sizeof *pre;
		uint64_t pre_digest[16];
		bool pre_populated[16];
		for(unsigned k = 0; k < npre; k++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(w, pre[k][0], pre[k][1], &sc) && sc);
		}
		for(unsigned k = 0; k < npre; k++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(pre[k][0], pre[k][1]));
			pre_digest[k] = chunk_digest(w, pre[k][0], pre[k][1]);
			pre_populated[k] = sc->populated;
		}
		assert(pre_populated[0] && pre_populated[4] && !pre_populated[9] && "(-6,-6) owes its population: saved TerrainPopulated=0");
		for(unsigned k = 0; k < npre; k++)
			assert(server_world_save_chunk(w, true, pre[k][0], pre[k][1]));
		assert(resident(w) == 0);
		/* r3b (Astra B1 cold_region): the region handles are CLOSED before
		 * the hold -- the saved heads must still install with no stat, no
		 * fopen and no index read on the tick (served record, no handle) */
		assert(region_pool_release_world(server_world_region_pool(w), w));
		assert(server_world_region_count(w) == 0);
		seq_n = 0;
		server_column_observe_chunk = observe;
		map_data_set_defaults(&md, 0, 0, 0);
		md.scale = 3;
		assert(map_fill_reset());
		map_fill_gen_configure(1, 128, 100);
		io_counts(&stat0, &fopen0, &fread0);
		const uint32_t served0 = region_archive_served_records();
		/* LOADRED: progress-bounded in wall time like section 5 (a starved
		 * helper made 6000 ticks too few: units 121 of 272 in ct4). */
		prog_t = time_get();
		prog_units = 0;
		if(helper_gate) region_archive_test_io_hold(true);
		for(ticks = 0;; ticks++) {
			helper_turn(ticks);
			sweep(w);
			server_local_test_map_gen_service(&session, false);
			g = stats();
			if(ticks > 32 && g.queue == 0 && g.idle[MFG_IDLE_EMPTY] > 16)
				break;
			if(g.units != prog_units) {
				prog_units = g.units;
				prog_t = time_get();
			} else if(time_diff_ms(prog_t, time_get()) > 10000) {
				printf("STALL: no insertion for 10 s at tick %u (units %u, pending %u)\n", ticks, g.units, g.idle[MFG_IDLE_PENDING]);
				break;
			}
		}
		if(helper_gate) region_archive_test_io_hold(false);
		g = stats();
		io_counts(&stat1, &fopen1, &fread1);
		printf("saved: %u ticks, units %u (fresh %u saved %u sync %u), refreshes %u stale %u record_misses %u, served records %u; stat/open/read deltas %u/%u/%u\n",
			   ticks, g.units, g.fresh, g.saved, g.sync_loads, g.refreshes, g.stale_verdicts, g.record_misses,
			   region_archive_served_records() - served0, stat1 - stat0, fopen1 - fopen0, fread1 - fread0);
		missing = 0;
		for(int cx = -8; cx <= 7; cx++)
			for(int cz = -9; cz <= 7; cz++)
				missing += !server_world_is_chunk_loaded(w, cx, cz);
		assert(missing == 0 && "every saved head was installed (RED on r2: saved_left, never resident)");
		assert(g.saved == npre && g.fresh == 272 - npre && g.sync_loads == 0 && g.units == 272);
		assert(region_archive_served_records() - served0 == npre);
		assert(stat1 == stat0 && fopen1 == fopen0 && fread1 == fread0 && "saved heads (region closed): no stat / open / read on the tick (RED on r3: 0/1/9)");
		assert(g.sync_opens == 0 && "the sync_opens counter would name any region fopen inside a map attempt");
		/* Beta order: the saved 3x3 block is the START of the visit order and
		 * was inserted first, as saved chunks, before any fresh one */
		assert(seq[0][0] == -8 && seq[0][1] == -9 && seq[1][0] == -8 && seq[1][1] == -8 && seq[2][0] == -8 && seq[2][1] == -7);
		for(unsigned k = 0; k < npre; k++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(pre[k][0], pre[k][1]));
			assert(sc && sc->populated && "every saved chunk is populated after the fill (TerrainPopulated=0 included)");
			if(pre_populated[k])
				assert(chunk_digest(w, pre[k][0], pre[k][1]) == pre_digest[k] && "a saved populated chunk came back byte-identical");
			else
				assert(chunk_digest(w, pre[k][0], pre[k][1]) != pre_digest[k] && "the TerrainPopulated=0 chunk was populated by the map's insertion of its neighbour");
		}
		unpopulated = 0;
		for(int cx = -8; cx <= 6; cx++)
			for(int cz = -9; cz <= 6; cz++) {
				struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
				if(!sc || !sc->populated) unpopulated++;
			}
		assert(unpopulated == 0);
		/* a save of the head's chunk ages its verdict (the observer) */
		assert(g.stale_verdicts == 0);
	}

	/* ---- 9. Deferred population order (S2 r3, Sol r2 B6): Nether, an
	 * insertion with TWO eligible origins (N then NW), the first deferred by
	 * injection: the second does NOT run first (no hellRNG draw ahead of
	 * Beta's order); the owed retry runs them in order and the world ends
	 * byte- and RNG-identical to an undisturbed control. RED on r2: the
	 * provider ran NW ahead of the deferred N. ---- */
	{
		char ndir[2][256];
		struct server_world nw[2];
		uint64_t digest[2];
		struct java_random rng[2];
		for(unsigned run = 0; run < 2; run++) {
			make_dir(ndir[run], sizeof ndir[run], run ? "map_gen_admission_nether_inject" : "map_gen_admission_nether_ctrl");
			struct server_world* n = &nw[run];
			memset(n, 0, sizeof *n);
			string_init_set_str(level, ndir[run]);
			server_world_create(n, level, WORLD_DIM_NETHER, 4242, false);
			string_clear(level);
			n->session = n->local = &session;
			jrand_set_seed(&n->rand, 4242);
			n->world_index = 1;
			static const int32_t set[][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {2, 1}};
			for(unsigned k = 0; k < 5; k++) {
				struct server_chunk* sc = NULL;
				assert(server_world_load_chunk(n, set[k][0], set[k][1], &sc) && sc);
			}
			struct server_chunk* o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
			struct server_chunk* o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
			assert(o10 && o00 && !o10->populated && !o00->populated);
			if(!run) {
				/* control: the ordinary provider, one insertion, both populations */
				struct server_chunk* sc = NULL;
				assert(server_world_load_chunk(n, 1, 1, &sc) && sc);
				o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
				o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
				assert(o10->populated && o00->populated && "control: both origins populated by the one insertion (N then NW)");
			} else {
				/* the held map's own insertion of (1,1) through the service
				 * (unthrottled: no admission gate, the real head/verdict/owed
				 * path), with N deferred by injection */
				server_world_test_populate_defer_once(1, 0);
				const struct map_fill_gen_admission free_adm = {.deadline_ms = 100, .pool_free = UINT32_MAX, .unthrottled = true};
				g = stats();
				const uint32_t units0 = g.units, owed_done0 = g.owed_done;
				map_fill_window(n, 1, -2, -2, 4, 4);
				map_fill_request(n, 1, 1, 1);
				unsigned spin = 0;
				for(; spin < 200 && stats().units == units0; spin++) {
					map_fill_window(n, 1, -2, -2, 4, 4); /* the sweep renews the window every tick */
					map_fill_tick(n);
					(void)service(n, &free_adm, NULL);
					thread_msleep(2);
				}
				assert(stats().units == units0 + 1 && "the map inserted (1,1)");
				assert(server_world_test_populate_defer_hits() == 1);
				o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
				o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
				assert(!o10->populated && "injected: N deferred");
				assert(!o00->populated && "RED on r2: NW populated ahead of the deferred N (hellRNG drawn out of Beta's order)");
				/* r3c (Astra B4 owed_escape_order): 101 services with the
				 * whole deadline already spent (SLACK on every one): the owed
				 * front must NOT move -- no escape, no abandon, no population */
				{
					const struct map_fill_gen_admission spent = {.deadline_ms = 100, .pool_free = UINT32_MAX, .elapsed_ms = 100};
					const uint32_t abandoned0 = stats().owed_abandoned;
					for(unsigned q = 0; q < 101; q++) {
						map_fill_window(n, 1, -2, -2, 4, 4);
						map_fill_tick(n);
						(void)service(n, &spent, NULL);
					}
					o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
					o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
					g = stats();
					printf("deferred: 101 slack-only updates: owed_done %u (was %u), abandoned %u (was %u), N=%d NW=%d, owed_hold_max %u\n",
						   g.owed_done, owed_done0, g.owed_abandoned, abandoned0, o10->populated, o00->populated, g.owed_hold_max);
					assert(g.owed_done == owed_done0 && g.owed_abandoned == abandoned0 && !o10->populated && !o00->populated
						   && "RED on r3b: the owed front was escaped after 100 refusals (NW then ran before N)");
					assert(g.owed_hold_max >= 101);
				}
				/* the owed FIFO retries N first, then NW, one per update */
				for(spin = 0; spin < 20 && stats().owed_done < owed_done0 + 2; spin++) {
					map_fill_window(n, 1, -2, -2, 4, 4);
					map_fill_tick(n);
					(void)service(n, &free_adm, NULL);
					o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
					o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
					if(o00->populated) assert(o10->populated && "owed order: N before NW");
				}
				o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
				o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
				assert(o10->populated && o00->populated && stats().owed_done == owed_done0 + 2);
			}
			digest[run] = area_digest(n, 0, 0, 2, 1);
			rng[run] = n->hell_populate_rng;
		}
		printf("deferred: control digest %016llx, injected+retried digest %016llx, population stops %u\n",
			   (unsigned long long)digest[0], (unsigned long long)digest[1], server_world_population_stops());
		assert(digest[0] == digest[1] && "retry in order gives Beta's bytes");
		assert(memcmp(&rng[0], &rng[1], sizeof rng[0]) == 0 && "the shared hellRNG history is the undisturbed one");
		assert(server_world_population_stops() >= 1);
		for(unsigned run = 0; run < 2; run++) {
			server_world_discard(&nw[run]);
			test_fixture_dir_cleanup(ndir[run]);
		}
	}

	/* ---- 9c. A DEAD obligation (Astra B4, the only escape): the owed front's
	 * quadrant loses a chunk (evicted + saved); the front is abandoned (walking
	 * completes that quadrant later, Beta's rule), the FIFO moves on, the
	 * order hook no longer holds anyone. ---- */
	{
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_dead_owed");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_NETHER, 4242, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		jrand_set_seed(&n->rand, 4242);
		static const int32_t set[][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {2, 1}};
		for(unsigned k = 0; k < 5; k++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(n, set[k][0], set[k][1], &sc) && sc);
		}
		server_world_test_populate_defer_once(1, 0);
		const struct map_fill_gen_admission free_adm = {.deadline_ms = 100, .pool_free = UINT32_MAX, .unthrottled = true};
		g = stats();
		const uint32_t units0 = g.units, abandoned0 = g.owed_abandoned, done0 = g.owed_done;
		for(unsigned spin = 0; spin < 200 && stats().units == units0; spin++) {
			map_fill_window(n, 1, -2, -2, 4, 4);
			map_fill_request(n, 1, 1, 1);
			map_fill_tick(n);
			(void)service(n, &free_adm, NULL);
			thread_msleep(2);
		}
		assert(stats().units == units0 + 1 && stats().owed >= 2);
		/* kill the front's quadrant: (2,1) is in N=(1,0)'s 2x2 but not in NW=(0,0)'s */
		assert(server_world_save_chunk(n, true, 2, 1));
		/* another owner asks for (5,5): the dead N is abandoned (never run),
		 * the live NW is run first, then the caller may go on (false) */
		const bool held = server_world_populate_order_hold ? server_world_populate_order_hold(n, 5, 5) : true;
		struct server_chunk* o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
		struct server_chunk* o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
		g = stats();
		printf("dead owed: abandoned %u -> %u, done %u -> %u, N=%d NW=%d, (5,5) held: %d, owed left %u\n",
			   abandoned0, g.owed_abandoned, done0, g.owed_done, o10 ? o10->populated : -1, o00 ? o00->populated : -1,
			   held, g.owed - g.owed_done - g.owed_abandoned);
		assert(g.owed_abandoned == abandoned0 + 1 && "the dead front (quadrant chunk gone) was abandoned, nothing else");
		assert(o00 && o00->populated && g.owed_done == done0 + 1 && "the FIFO moved on: NW ran first, by the asking owner");
		assert(!held && o10 && !o10->populated && "the caller goes on; the dead N was never run out of order");
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}

	/* ---- 9d. Walking between (Astra B2 walking_between): the same injected
	 * history, then ordinary WALKING asks for (0,0) before the map's tail
	 * runs: it runs the owed N FIRST itself (the order hook), then its own
	 * NW. Order is the claim here, not bytes: walking's ensure also generates
	 * the neighbour terrain its other quadrants need (each Nether terrain
	 * reseeds hellRNG), which Beta would never have done between N and NW
	 * because Beta never defers. ---- */
	{
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_walking_between");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_NETHER, 4242, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		jrand_set_seed(&n->rand, 4242);
		static const int32_t set[][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {2, 1}};
		for(unsigned k = 0; k < 5; k++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(n, set[k][0], set[k][1], &sc) && sc);
		}
		server_world_test_populate_defer_once(1, 0);
		const struct map_fill_gen_admission free_adm = {.deadline_ms = 100, .pool_free = UINT32_MAX, .unthrottled = true};
		g = stats();
		const uint32_t units0 = g.units;
		for(unsigned spin = 0; spin < 200 && stats().units == units0; spin++) {
			map_fill_window(n, 1, -2, -2, 4, 4);
			map_fill_request(n, 1, 1, 1);
			map_fill_tick(n);
			(void)service(n, &free_adm, NULL);
			thread_msleep(2);
		}
		assert(stats().units == units0 + 1);
		struct server_chunk* o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
		struct server_chunk* o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
		assert(!o10->populated && !o00->populated);
		/* r3b/r3c (Astra B2 walking_between): ordinary WALKING asks for
		 * (0,0) before the map's tail runs again: it must run the owed
		 * N FIRST itself (the order hook), then its own NW -- Beta's
		 * order, nobody waits */
		{
			const unsigned pops0 = server_world_test_population_calls;
			const uint32_t holds0 = stats().order_holds;
			struct server_chunk* walked = NULL;
			(void)server_world_ensure_populated(n, &session, 0, 0, &walked);
			o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
			o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
			w_coord_t ax = 0, az = 0, bx = 0, bz = 0;
			bool la = server_world_test_population_log(pops0, &ax, &az), lb = server_world_test_population_log(pops0 + 1, &bx, &bz);
			g = stats();
			printf("deferred: walking before the tail: N=%d NW=%d, populations run by it %u: first (%d,%d) then (%d,%d); order holds %u -> %u, runs by other owners %u\n",
				   o10->populated, o00->populated, server_world_test_population_calls - pops0, (int)ax, (int)az, (int)bx, (int)bz,
				   holds0, g.order_holds, g.order_runs);
			assert(o10->populated && "RED on r3: walking populated NW ahead of the owed N (N still unpopulated)");
			assert(la && ax == 1 && az == 0 && "the first population walking ran was the owed N");
			assert(lb && bx == 0 && bz == 0 && o00->populated && "then its own NW: nobody waited");
			assert(g.order_holds > holds0 && g.order_runs >= 1 && "walking met the owed front and ran it first");
		}
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}

	/* ---- 10. Two-world failure cost (S2 r3, Sol r2 N2): world 0's refused
	 * attempt (storage stop) ends the update's map step; world 1 (the
	 * Nether, its own held queue) is not serviced in the same update, and
	 * is serviced in the next one (world 0 is in its back-off). RED on r2:
	 * the loop continued to world 1 after the failed attempt. ---- */
	{
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_two_worlds");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_NETHER, 4242, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		/* world 0: fresh hold elsewhere (a window far from the filled area) */
		map_fill_window(w, 0, 40, 40, 44, 44);
		map_fill_request(w, 0, 41, 41);
		map_fill_window(n, 1, 40, 40, 44, 44);
		map_fill_request(n, 1, 41, 41);
		/* both verdicts in (the sweep renews the windows every tick) */
		for(unsigned t = 0; t < 40; t++) {
			map_fill_window(w, 0, 40, 40, 44, 44);
			map_fill_window(n, 1, 40, 40, 44, 44);
			map_fill_tick(w);
			map_fill_tick(n);
			thread_msleep(2);
		}
		w->gen_storage_failed = true;
		g = stats();
		const uint32_t units0 = g.units, failed0 = g.failed, attempts0 = g.attempts;
		server_local_test_map_gen_service(&session, false);
		g = stats();
		printf("two worlds: after world 0's refused attempt: failed %u -> %u, attempts %u -> %u, units %u -> %u, Nether (41,41) resident %d\n",
			   failed0, g.failed, attempts0, g.attempts, units0, g.units, server_world_is_chunk_loaded(n, 41, 41));
		assert(g.failed == failed0 + 1 && g.attempts == attempts0 + 1 && g.units == units0);
		assert(!server_world_is_chunk_loaded(n, 41, 41) && "RED on r2: world 1 dispatched in the update world 0's attempt failed in");
		unsigned t = 0;
		for(; t < 10 && !server_world_is_chunk_loaded(n, 41, 41); t++) {
			map_fill_window(w, 0, 40, 40, 44, 44);
			map_fill_window(n, 1, 40, 40, 44, 44);
			map_fill_tick(w);
			map_fill_tick(n);
			server_local_test_map_gen_service(&session, false);
			thread_msleep(2);
		}
		assert(server_world_is_chunk_loaded(n, 41, 41) && "world 1 inserted in a later update while world 0 backs off");
		printf("two worlds: Nether inserted after %u more updates\n", t + 1);
		w->gen_storage_failed = false;
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}

	/* ---- 11. Liveness under ADMISSION (Opus r3 N1 / Astra B3 admission_on):
	 * the cold first head with TWO populations, every part unmeasured, with
	 * the deadline gate on (no unthrottled seam): it must be admitted (the
	 * priors come from walking's measured costs, else a quarter of the
	 * deadline each), not refused for good. RED on r3: 50+50+50 > 100 forever. */
	{
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_liveness");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_NETHER, 4242, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		jrand_set_seed(&n->rand, 4242);
		static const int32_t set[][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {2, 1}};
		for(unsigned k = 0; k < 5; k++) {
			struct server_chunk* sc = NULL;
			assert(server_world_load_chunk(n, set[k][0], set[k][1], &sc) && sc);
		}
		/* a COLD map cache: no part of any world measured yet (Astra's probe
		 * ran this as the first Nether dispatch of the process) */
		map_fill_shutdown();
		assert(map_fill_reset());
		map_fill_gen_configure(1, 128, 100);
		const struct map_fill_gen_admission gate = {.deadline_ms = 100, .pool_free = UINT32_MAX};
		g = stats();
		const uint32_t units0 = g.units, slack0 = g.idle[MFG_IDLE_SLACK];
		unsigned spin = 0;
		for(; spin < 200 && stats().units == units0; spin++) {
			map_fill_window(n, 1, -2, -2, 4, 4);
			map_fill_request(n, 1, 1, 1);
			map_fill_tick(n);
			(void)service(n, &gate, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("liveness: cold two-population head under admission: inserted after %u updates (slack refusals %u, agings %u, hol waits %u, pred terrain %u / pop %u ms)\n",
			   spin, g.idle[MFG_IDLE_SLACK] - slack0, g.agings, g.hol_waits, g.pred_terrain_ms, g.pred_pop_ms);
		assert(g.units == units0 + 1 && "RED on r3 (Astra admission_on): the head was refused for ever");
		struct server_chunk* o10 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(1, 0));
		struct server_chunk* o00 = dict_server_chunks_get(n->chunks, S_CHUNK_ID(0, 0));
		assert(o10 && o00 && o10->populated && o00->populated);
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}
	/* ---- 12. A stale worst sample ages out (Opus N1): a 150 ms terrain
	 * sample with 20 ms already elapsed refuses the head; four refusals age
	 * the sample, the head is admitted once the aged prediction fits, and
	 * every refusal was counted (idle slack, hol_waits). The dispatch itself
	 * is never admitted over the deadline. ---- */
	{
		map_fill_test_note_part(0, 0, 150);
		map_fill_window(w, 0, 60, 60, 64, 64);
		map_fill_request(w, 0, 61, 61);
		struct map_fill_gen_admission late = {.deadline_ms = 100, .pool_free = UINT32_MAX, .elapsed_ms = 20};
		g = stats();
		const uint32_t units0 = g.units, slack0 = g.idle[MFG_IDLE_SLACK], agings0 = g.agings;
		unsigned spin = 0;
		for(; spin < 200 && stats().units == units0; spin++) {
			map_fill_window(w, 0, 60, 60, 64, 64);
			map_fill_tick(w);
			(void)service(w, &late, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("aging: 150 ms sample + 20 ms elapsed: inserted after %u updates, slack refusals %u, agings %u, pred terrain now %u ms\n",
			   spin, g.idle[MFG_IDLE_SLACK] - slack0, g.agings - agings0, g.pred_terrain_ms);
		assert(g.units == units0 + 1 && server_world_is_chunk_loaded(w, 61, 61));
		assert(g.idle[MFG_IDLE_SLACK] - slack0 >= 4 && g.agings - agings0 >= 1 && "the refusals were counted and aged the sample");
	}

	/* ---- 13. WII1: the real-Wii b6 step (217 ms standing / 142 ms walking)
	 * replayed: the evictor's publication of the head's region file is IN
	 * FLIGHT (the IO worker held) when the map dispatches. Every public
	 * region_archive entry (contains, get_chunk) waits for that write first,
	 * so the r3c loader paid the SD write on the tick inside its index probe
	 * ("load_miss" 181 ms + io_wait 181 ms in update_worst window 26). Now
	 * the map's verdict is never re-checked against the handle: ABSENT
	 * generates with no handle, EXISTS decodes the worker's record. ---- */
	{
		region_archive_io_async_enable(true);
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_wii1");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_OVERWORLD, 42, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		jrand_set_seed(&n->rand, 42);
		/* the region file + handle: generate A and D, save + free them */
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(n, 50, 50, &sc) && sc);
		assert(server_world_load_chunk(n, 53, 50, &sc) && sc);
		assert(server_world_save_chunk(n, true, 50, 50) && server_world_save_chunk(n, true, 53, 50));
		for(unsigned spin = 0; spin < 500 && region_archive_test_io_incomplete(); spin++) thread_msleep(2);
		assert(region_archive_test_io_incomplete() == 0 && "the saves of A and D published");
		assert(server_world_region_count(n) == 1 && "the region handle stays open (resident in the LRU)");
		const struct map_fill_gen_admission gate = {.deadline_ms = 100, .pool_free = UINT32_MAX};
		for(unsigned kind = 0; kind < 2; kind++) {
			const int32_t hx = kind ? 53 : 52; /* 52 = ABSENT head, 53 = SAVED head (record) */
			/* the head's verdict (and record) first, with the worker free */
			map_fill_window(n, 1, 48, 48, 56, 52);
			map_fill_request(n, 1, hx, 50);
			g = stats();
			const uint32_t units0 = g.units, waits0 = g.io_waits;
			bool verdict = false;
			for(unsigned spin = 0; spin < 200 && !verdict; spin++) {
				map_fill_window(n, 1, 48, 48, 56, 52);
				map_fill_tick(n);
				thread_msleep(2);
				verdict = map_fill_ready(n, 1, hx, 50) == (kind ? MAP_FILL_READY : MAP_FILL_NEEDS_GENERATION);
			}
			assert(verdict && "the worker's verdict for the head is in");
			for(unsigned spin = 0; spin < 20; spin++) { map_fill_window(n, 1, 48, 48, 56, 52); map_fill_tick(n); thread_msleep(2); }
			/* the in-flight publication of the head's region file (the b6
			 * evictor saves): the handle is busy for 400 ms, exactly as while
			 * the helper writes it (PC publications are synchronous in this
			 * rig, so the seam stands in for the held worker) */
			assert(server_world_region_count(n) == 1);
			assert(region_archive_test_handle_busy(server_world_region_at(n, 0), 400));
			/* the map's attempt, timed: it must not wait for that write */
			ptime_t begin = time_get();
			struct map_fill_gen_admission adm = gate;
			bool attempted = false, ran = false;
			unsigned spins = 0;
			for(; spins < 50 && !ran; spins++) {
				map_fill_window(n, 1, 48, 48, 56, 52);
				ran = service(n, &adm, &attempted);
			}
			uint64_t took_ms = time_diff_ms(begin, time_get());
			thread_msleep(450); /* the seam settles the handle */
			g = stats();
			printf("wii1 %s head: inserted %d in %llu ms over %u service calls, io_waits %u -> %u (max %u us, site %s), units %u -> %u (fresh %u saved %u)\n",
				   kind ? "SAVED" : "ABSENT", ran, (unsigned long long)took_ms, spins, waits0, g.io_waits, g.io_wait_max_us, region_archive_map_attempt_wait_site(), units0, g.units, g.fresh, g.saved);
			assert(ran && g.units == units0 + 1 && server_world_is_chunk_loaded(n, hx, 50));
			WII1_CHECK(g.io_waits == waits0, "RED on r3c: the attempt waited for the in-flight publication (region_io_wait inside the loader)");
			WII1_CHECK(took_ms < 300, "the step never waited for the SD write");
		}
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}

	/* ---- 14. WII1 (Opus CHANGE 1, liveness): the head's own record is
	 * RETIRING (evicted + saved inside a batch, the publication went to the
	 * helper at batch end) and the player stands still: no further save,
	 * so no batch seam ever runs server_world_reconcile_retiring. The map
	 * must still fill: once the publication is DURABLE the head releases
	 * its entry on the tick (never waiting for the handle) and installs
	 * from the worker's re-read. RED (r3c/WII1 before the change): the head
	 * idles PENDING until the next autosave. ---- */
	{
		char ndir[256];
		make_dir(ndir, sizeof ndir, "map_gen_admission_wii1_retire");
		struct server_world* n = &session.worlds[1];
		memset(n, 0, sizeof *n);
		string_init_set_str(level, ndir);
		server_world_create(n, level, WORLD_DIM_OVERWORLD, 42, false);
		string_clear(level);
		n->session = n->local = &session;
		n->world_index = 1;
		jrand_set_seed(&n->rand, 42);
		struct server_chunk* sc = NULL;
		assert(server_world_load_chunk(n, 53, 50, &sc) && sc);
		server_world_save_batch_begin(n);
		assert(server_world_save_chunk(n, true, 53, 50) && "the eviction is admitted");
		assert(!server_world_is_chunk_loaded(n, 53, 50));
		assert(server_world_retiring_active(n) == 1 && "the record is retained until published");
		(void)server_world_save_batch_end(n); /* the publication goes to the helper */
		for(unsigned spin = 0; spin < 500 && region_archive_test_io_incomplete(); spin++) thread_msleep(2);
		assert(region_archive_test_io_incomplete() == 0 && "the helper finished the write");
		const size_t retiring_after_write = server_world_retiring_active(n);
		/* the standing player: map window over D, no save, no seam */
		const struct map_fill_gen_admission gate = {.deadline_ms = 100, .pool_free = UINT32_MAX};
		map_fill_window(n, 1, 52, 49, 54, 51);
		map_fill_request(n, 1, 53, 50);
		g = stats();
		const uint32_t waits0 = g.retiring_waits, released0 = g.retiring_released, io0 = g.io_waits;
		ptime_t begin = time_get();
		unsigned calls = 0;
		for(; calls < 400 && !server_world_is_chunk_loaded(n, 53, 50); calls++) {
			map_fill_window(n, 1, 52, 49, 54, 51);
			map_fill_tick(n);
			struct map_fill_gen_admission adm = gate;
			(void)service(n, &adm, NULL);
			thread_msleep(2);
		}
		uint64_t took_ms = time_diff_ms(begin, time_get());
		g = stats();
		printf("wii1 RETIRING head: retiring after the write %u, loaded %d after %u service calls / %llu ms, retiring_waits +%u released +%u, io_waits +%u, retiring now %u\n",
			   (unsigned)retiring_after_write, server_world_is_chunk_loaded(n, 53, 50), calls, (unsigned long long)took_ms,
			   g.retiring_waits - waits0, g.retiring_released - released0, g.io_waits - io0, (unsigned)server_world_retiring_active(n));
		assert(retiring_after_write == 1 && "without a seam the DURABLE entry is still retained (the stall this case covers)");
		WII1_CHECK(server_world_is_chunk_loaded(n, 53, 50), "RED: a standing player with a retiring head never fills it (no batch seam releases the entry)");
		WII1_CHECK(g.retiring_released > released0 && server_world_retiring_active(n) == 0, "the head released its DURABLE entry on the tick");
		WII1_CHECK(g.io_waits == io0, "no publication wait inside the step");
		server_world_discard(n);
		test_fixture_dir_cleanup(ndir);
	}
	/* ---- 15. WII2 (real-Wii c6_walk, update_worst seq 3801/4601): whole
	 * updates of 102.9 / 103.1 ms around a <=55 ms map step with io_waits
	 * 0. The r3c admission summed TRUNCATED milliseconds to exactly the
	 * deadline (45 + 55 <= 100) and charged nothing for what it cannot see
	 * (the sub-millisecond it dropped, the span before s_update_t0, the
	 * epilogue after the step). Now: microseconds plus the measured outside
	 * reserve. Priors: terrain 55 ms (the c6 step); elapsed 45.6 ms;
	 * reserve 3 ms -> refused (SLACK) on the first decision; 10 ms elapsed
	 * -> admitted, and the admission tuple is recorded; a 103.127 ms
	 * overbudget update freezes that tuple for the telemetry. ---- */
	{
		map_fill_test_note_part(0, 0, 55);
		map_fill_window(w, 0, 80, 80, 84, 84);
		map_fill_request(w, 0, 81, 81);
		g = stats();
		const uint32_t units0 = g.units, slack0 = g.idle[MFG_IDLE_SLACK], ob0 = g.overbudget;
		/* the c6 admission: 45.6 ms into the update, the 55 ms prior just "fits" in milliseconds */
		struct map_fill_gen_admission tight = {.deadline_ms = 100, .pool_free = UINT32_MAX,
			.elapsed_ms = 45, .elapsed_us = 45600, .reserve_us = 3000};
		unsigned spin = 0;
		for(; spin < 200 && stats().idle[MFG_IDLE_SLACK] == slack0 && stats().units == units0; spin++) {
			map_fill_window(w, 0, 80, 80, 84, 84);
			map_fill_tick(w);
			(void)service(w, &tight, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("wii2 tight admission (45.6 ms elapsed + 55 ms prior + 3 ms reserve vs 100 ms): after %u calls slack refusals +%u, units %u -> %u\n",
			   spin, g.idle[MFG_IDLE_SLACK] - slack0, units0, g.units);
		WII1_CHECK(g.units == units0 && g.idle[MFG_IDLE_SLACK] > slack0,
				   "RED on r3c: the truncated-millisecond admission let the step through (45 + 55 <= 100) and the update ran 103 ms");
		/* the same head, early in an update: admitted, tuple recorded */
		struct map_fill_gen_admission early = {.deadline_ms = 100, .pool_free = UINT32_MAX,
			.elapsed_ms = 10, .elapsed_us = 10000, .reserve_us = 3000};
		for(spin = 0; spin < 200 && stats().units == units0; spin++) {
			map_fill_window(w, 0, 80, 80, 84, 84);
			map_fill_tick(w);
			(void)service(w, &early, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("wii2 early admission: units %u -> %u, tuple elapsed %u us pred %u us reserve %u us actual %u us (short_max %u us)\n",
			   units0, g.units, g.adm_elapsed_us, g.adm_pred_us, g.adm_reserve_us, g.adm_actual_us, g.short_max_us);
		assert(g.units == units0 + 1 && server_world_is_chunk_loaded(w, 81, 81));
		assert(g.adm_elapsed_us == 10000 && g.adm_reserve_us == 3000 && g.adm_pred_us >= 55000 && "the admitted step's tuple is recorded");
		assert(g.adm_actual_us == g.unit_last_us && g.adm_actual_us > 0);
		/* the overbudget witness freezes the worst update's tuple (words 21-24) */
		map_fill_gen_note_overbudget(103127);
		g = stats();
		assert(g.overbudget == ob0 + 1 && g.ob_update_us == 103127 && g.ob_elapsed_us == 10000
			   && g.ob_pred_us == g.adm_pred_us && g.ob_actual_us == g.adm_actual_us);
		map_fill_gen_note_overbudget(90000); /* a smaller one never replaces the worst */
		assert(stats().ob_update_us == 103127 && stats().overbudget == ob0 + 2);
	}
	assert(s_wii1_failures == 0 && "WII1 RED survey: see the RED: lines above");
	/* ---- 16. A measured composite insertion survives cheaper terrain samples.
	 * The observer delays one real provider dispatch, inside its measured
	 * interval. Three preloaded neighbors make one population eligible. A
	 * prior 60 ms terrain estimate attributes the remainder to population;
	 * four real zero-population insertions replace that estimate.
	 * The next one-population admission must retain the composite floor. ---- */
	for(unsigned attempt = 0; attempt < TIMING_FIXTURE_ATTEMPTS; attempt++) {
		/* Retry only an overshot timing fixture, never a behavioral failure.
		 * Fresh coordinates keep prior installs/population out of the retry. */
		const int32_t offset = (int32_t)attempt * 1000;
		const int near[3][3][2] = {{{91, 90}, {90, 91}, {91, 91}},
									 {{101, 100}, {100, 101}, {101, 101}},
									 {{201, 200}, {200, 201}, {201, 201}}};
		for(unsigned group = 0; group < 3; group++)
			for(unsigned i = 0; i < 3; i++) {
				struct server_chunk* sc = NULL;
				assert(server_world_load_chunk(w, near[group][i][0] + offset, near[group][i][1] + offset, &sc) && sc);
			}
		assert(map_fill_reset());
		map_fill_gen_configure(1, 128, 100);
		map_fill_test_note_part(0, 0, 60);
		replay_slow_dispatch = true;
		replay_slow_coord = 90 + offset;
		const struct map_fill_gen_admission early = {.deadline_ms = 100, .pool_free = UINT32_MAX};
		g = stats();
		const uint32_t units0 = g.units;
		map_fill_request(w, 0, 90 + offset, 90 + offset);
		for(unsigned spin = 0; spin < 100 && stats().units == units0; spin++) {
			map_fill_window(w, 0, 89 + offset, 89 + offset, 92 + offset, 92 + offset);
			map_fill_tick(w);
			(void)service(w, &early, NULL);
			thread_msleep(2);
		}
		g = stats();
		assert(g.units == units0 + 1 && !replay_slow_dispatch && g.unit_last_us >= 79000);
		const uint32_t composite_us = g.unit_last_us;
		/* Above 100 ms the floor may not fit the early 100 ms admission.
		 * The intended 79..100 ms sample still refuses the late 75 ms gate. */
		if(composite_us > 100000) {
			fprintf(stderr, "composite timing fixture attempt %u/%u: %u us exceeds 100000 us\n",
					attempt + 1, TIMING_FIXTURE_ATTEMPTS, composite_us);
			assert(attempt + 1 < TIMING_FIXTURE_ATTEMPTS && "composite timing fixture overshot on every bounded attempt");
			continue;
		}
		struct map_fill_gen_admission late = early;
		late.elapsed_ms = 25;
		for(unsigned i = 0; i < 4; i++) {
			const int32_t x = 120 + offset + (int32_t)i * 10;
			const uint32_t before = stats().units;
			const uint32_t cheap_slack = stats().idle[MFG_IDLE_SLACK];
			map_fill_request(w, 0, x, 120 + offset);
			for(unsigned spin = 0; spin < 100 && stats().units == before; spin++) {
				map_fill_window(w, 0, x - 1, 119 + offset, x + 2, 122 + offset);
				map_fill_tick(w);
				(void)service(w, &late, NULL);
				thread_msleep(2);
			}
			assert(stats().units == before + 1 && stats().idle[MFG_IDLE_SLACK] == cheap_slack
				   && "zero-population class admits without borrowing the composite floor");
		}
		map_fill_request(w, 0, 100 + offset, 100 + offset);
		g = stats();
		const uint32_t slack0 = g.idle[MFG_IDLE_SLACK];
		for(unsigned spin = 0; spin < 100 && stats().idle[MFG_IDLE_SLACK] == slack0
									&& stats().units == units0 + 5; spin++) {
			map_fill_window(w, 0, 99 + offset, 99 + offset, 102 + offset, 102 + offset);
			map_fill_tick(w);
			(void)service(w, &late, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("whole-dispatch replay: measured %u us, late units %u, slack +%u\n",
			   composite_us, g.units, g.idle[MFG_IDLE_SLACK] - slack0);
		assert(g.units == units0 + 5 && g.idle[MFG_IDLE_SLACK] > slack0
			   && "measured whole insertion was erased by cheaper part samples");
		for(unsigned spin = 0; spin < 100 && stats().units == units0 + 5; spin++) {
			map_fill_window(w, 0, 99 + offset, 99 + offset, 102 + offset, 102 + offset);
			map_fill_tick(w);
			(void)service(w, &early, NULL);
			thread_msleep(2);
		}
		assert(stats().units == units0 + 6);
		/* A stale composite floor also ages on repeated refusals, preserving
		 * the existing eventual-admission rule for a held head. */
		const uint32_t age_slack = stats().idle[MFG_IDLE_SLACK];
		const uint32_t age_count = stats().agings;
		map_fill_request(w, 0, 200 + offset, 200 + offset);
		for(unsigned spin = 0; spin < 200 && stats().units == units0 + 6; spin++) {
			map_fill_window(w, 0, 199 + offset, 199 + offset, 202 + offset, 202 + offset);
			map_fill_tick(w);
			(void)service(w, &late, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("whole-dispatch aging: slack +%u, agings +%u, units %u\n",
			   g.idle[MFG_IDLE_SLACK] - age_slack, g.agings - age_count, g.units);
		assert(g.units == units0 + 7 && g.idle[MFG_IDLE_SLACK] - age_slack >= 12
			   && g.agings - age_count >= 3 && "stale composite floor ages and the head progresses");
		break;
	}

	/* ---- HELD-MAP (real Wii B41 / B24: 101.78 / 105.2 ms map updates): the
	 * server's tick boost was on at admission and its 60 ms cap fired INSIDE
	 * a fresh unit admitted with ~3 ms slack. A boosted unit whose predicted
	 * end crosses the boost cap is refused with its own reason (CAP), the
	 * predictor is NOT aged, the head keeps its place; after
	 * MAP_FILL_GEN_CAP_HOLD consecutive CAP refusals the head is admitted
	 * across the cap (liveness), priced with its class's measured post-cap
	 * surcharge once one exists. The boost is a fake clock (the admission's
	 * boost fields); boost OFF is every earlier section, unchanged.
	 * RED before HELD-MAP: the straddling unit (30 + 40 ms > the 60 ms cap,
	 * 30 + 40 <= the 100 ms slack) is admitted at once. ---- */
	for(unsigned attempt = 0; attempt < TIMING_FIXTURE_ATTEMPTS; attempt++) {
		const int32_t offset = (int32_t)attempt * 1000;
		assert(map_fill_reset());
		map_fill_gen_configure(1, 128, 100);
		map_fill_test_note_part(0, 0, 40); /* fresh terrain priced 40 ms */
		const struct map_fill_gen_admission off
			= {.deadline_ms = 100, .elapsed_ms = 30, .pool_free = UINT32_MAX};
		struct map_fill_gen_admission straddle = off;
		straddle.boost_on = true;
		straddle.boost_elapsed_us = 30000;
		straddle.boost_cap_us = 60000;
		/* (a) the straddling head is refused (CAP), not aged, not popped */
		g = stats();
		const uint32_t u0 = g.units, ag0 = g.agings, sl0 = g.idle[MFG_IDLE_SLACK], cap0 = g.idle[MFG_IDLE_CAP];
		map_fill_request(w, 0, 300 + offset, 300 + offset);
		for(unsigned spin = 0; spin < 200 && stats().idle[MFG_IDLE_CAP] < cap0 + 3 && stats().units == u0; spin++) {
			map_fill_window(w, 0, 299 + offset, 299 + offset, 302 + offset, 302 + offset);
			map_fill_tick(w);
			(void)service(w, &straddle, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("held-map cap: units +%u, cap refusals +%u, slack +%u, agings +%u, terrain %u ms, streak max %u\n",
			   g.units - u0, g.idle[MFG_IDLE_CAP] - cap0, g.idle[MFG_IDLE_SLACK] - sl0, g.agings - ag0,
			   g.pred_terrain_ms, g.cap_streak_max);
		assert(g.units == u0 && "a boosted unit whose predicted end crosses the boost cap was admitted");
		assert(g.idle[MFG_IDLE_CAP] == cap0 + 3 && g.idle[MFG_IDLE_SLACK] == sl0 && g.agings == ag0
			   && g.pred_terrain_ms == 40 && g.cap_streak_max == 3 && g.cap_fallbacks == 0);
		/* (b) the same head, boost early enough (10 + 40 <= 60): admitted */
		struct map_fill_gen_admission early_boost = straddle;
		early_boost.boost_elapsed_us = 10000;
		for(unsigned spin = 0; spin < 100 && stats().units == u0; spin++) {
			map_fill_window(w, 0, 299 + offset, 299 + offset, 302 + offset, 302 + offset);
			map_fill_tick(w);
			(void)service(w, &early_boost, NULL);
			thread_msleep(2);
		}
		assert(stats().units == u0 + 1 && last_x == 300 + offset && last_z == 300 + offset && stats().idle[MFG_IDLE_CAP] == cap0 + 3);
		/* (c) boost OFF, and a cap that already fired, never refuse for the cap */
		struct map_fill_gen_admission capped = straddle;
		capped.boost_elapsed_us = 61000;
		const struct map_fill_gen_admission* plain[2] = {&off, &capped};
		for(unsigned k = 0; k < 2; k++) {
			const int32_t x = 310 + offset + (int32_t)k * 10;
			const uint32_t before = stats().units;
			map_fill_request(w, 0, x, x);
			for(unsigned spin = 0; spin < 100 && stats().units == before; spin++) {
				map_fill_window(w, 0, x - 1, x - 1, x + 2, x + 2);
				map_fill_tick(w);
				(void)service(w, plain[k], NULL);
				thread_msleep(2);
			}
			assert(stats().units == before + 1 && last_x == x && stats().idle[MFG_IDLE_CAP] == cap0 + 3);
		}
		/* (d) liveness: a head held MAP_FILL_GEN_CAP_HOLD times in a row is
		 * admitted across the cap (class unmeasured: the plain slack test
		 * only), and that straddling unit's overrun is measured (a slow
		 * install: >= 75 ms against the 40 ms prediction) */
		map_fill_test_note_part(0, 0, 40); /* keep the 40 ms price in the window */
		g = stats();
		const uint32_t u1 = g.units, cap1 = g.idle[MFG_IDLE_CAP];
		cap_slow_x = cap_slow_z = 330 + offset;
		cap_slow_ms = 75;
		map_fill_request(w, 0, 330 + offset, 330 + offset);
		for(unsigned spin = 0; spin < 200 && stats().units == u1; spin++) {
			map_fill_window(w, 0, 329 + offset, 329 + offset, 332 + offset, 332 + offset);
			map_fill_tick(w);
			(void)service(w, &straddle, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("held-map liveness: cap refusals +%u before the fallback, fallbacks %u, streak max %u, unit %u us\n",
			   g.idle[MFG_IDLE_CAP] - cap1, g.cap_fallbacks, g.cap_streak_max, g.unit_last_us);
		assert(g.units == u1 + 1 && last_x == 330 + offset && cap_slow_ms == 0 && g.unit_last_us >= 75000);
		assert(g.idle[MFG_IDLE_CAP] - cap1 == MAP_FILL_GEN_CAP_HOLD && g.cap_fallbacks == 1
			   && g.cap_streak_max == MAP_FILL_GEN_CAP_HOLD && g.agings == ag0);
		/* Its ceil-to-ms terrain price must remain in the asserted [75,100]
		 * window. Rebuild the cap fixture if the injected sleep overshot. */
		if(g.unit_last_us > 100000) {
			fprintf(stderr, "cap timing fixture attempt %u/%u: %u us exceeds 100000 us\n",
					attempt + 1, TIMING_FIXTURE_ATTEMPTS, g.unit_last_us);
			assert(attempt + 1 < TIMING_FIXTURE_ATTEMPTS && "cap timing fixture overshot on every bounded attempt");
			continue;
		}
		/* (e) C72 r2 (Sol R70): the next fresh head of that class, BOOST
		 * STAYING ON (now priced ~76+ ms): the plain slack test fits (0 + ~76
		 * <= 100) but, past the hold, the outlier's surcharge (>= 35 ms) does
		 * not; the surcharge halves per refusal and from 2 x HOLD refusals on
		 * only the plain slack test applies, so the head is admitted within
		 * 2 x HOLD updates, inside the 100 ms gate. */
		struct map_fill_gen_admission held = straddle;
		held.elapsed_ms = 0;
		held.boost_elapsed_us = 1000;
		g = stats();
		const uint32_t u2 = g.units, cap2 = g.idle[MFG_IDLE_CAP], fb2 = g.cap_fallbacks;
		map_fill_request(w, 0, 340 + offset, 340 + offset);
		for(unsigned spin = 0; spin < 200 && stats().units == u2; spin++) {
			map_fill_window(w, 0, 339 + offset, 339 + offset, 342 + offset, 342 + offset);
			map_fill_tick(w);
			(void)service(w, &held, NULL);
			thread_msleep(2);
		}
		g = stats();
		printf("held-map surcharge: terrain %u ms, cap refusals +%u, fallbacks +%u, units +%u, slack +%u\n",
			   g.pred_terrain_ms, g.idle[MFG_IDLE_CAP] - cap2, g.cap_fallbacks - fb2, g.units - u2,
			   g.idle[MFG_IDLE_SLACK] - sl0);
		assert(g.pred_terrain_ms >= 75 && g.pred_terrain_ms <= 100 && "the slow straddling unit was measured");
		assert(g.units == u2 + 1 && last_x == 340 + offset && "boost on: the held head starved after an outlier");
		assert(g.idle[MFG_IDLE_CAP] - cap2 > MAP_FILL_GEN_CAP_HOLD
			   && g.idle[MFG_IDLE_CAP] - cap2 <= 2u * MAP_FILL_GEN_CAP_HOLD
			   && g.cap_fallbacks == fb2 + 1 && g.idle[MFG_IDLE_SLACK] == sl0 && g.agings == ag0
			   && "the outlier's surcharge held the head past the hold, but only boundedly");
		assert((uint64_t)g.adm_elapsed_us + g.adm_pred_us + g.adm_reserve_us <= 100000u
			   && "the bounded admission still fits the 100 ms gate");
		break;
	}

	server_column_observe_chunk = NULL;
	map_fill_shutdown();
	assert(server_world_evict_hold == NULL && server_world_save_observe == NULL && server_world_populate_order_hold == NULL);
	server_world_discard(w);
	dict_entity_clear(session.entities);
	te_grow_ctx_free(&session.te_grow);
	test_fixture_dir_cleanup(dir);
	puts("PASS: held map reaches 128 blocks; admission to the deadline, spacing, refusal order, liveness escape, pins, evictor hold, saved-record installs (region closed), deferred-population order (walking held), two-world budget, the Bucket A signature, cold-head liveness, sample aging and the boost-cap hold (HELD-MAP) behave");
	return 0;
}
