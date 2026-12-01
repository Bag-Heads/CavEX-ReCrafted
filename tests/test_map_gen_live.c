/* GPL-3.0-or-later. MAPFILL S2 r3: a held map through the PRODUCTION server
 * update (server_local_test_update_once -> server_local_update -> the whole
 * update body: streaming, both evictors, saves, the end-of-update map step).
 * No force flag, no test-only dispatch hook, the deadline at its config
 * default (100 ms), the fixture at the WII radii (single 5 through the test
 * view-radius override, split/secondary 4 in payload mode) so the held map
 * really out-reaches walking and inserts fresh (never saved) chunks.
 * Superflat fixture (the Beta byte parity of what is generated is
 * test_map_trace_replay's job); every scenario is about the MECHANICS:
 *   A  fill + quiescence (Sol B3): a stationary hold at radius 5 inserts
 *      every sampled chunk beyond walking once (units > 0, pins > 0), all
 *      272 are resident, and after 400 more held updates under the near
 *      evictor the map re-requests NOTHING;
 *   B  contention (Sol B2 / Opus B1): the player walks while holding; the
 *      5x5 around the player is resident at EVERY update, the map still
 *      inserts, nothing is refused;
 *   C  refusal order (Sol B5): a storage stop refuses the head >= 3 times
 *      mid-fill; after recovery the insertion sequence equals the
 *      undisturbed run's, entry for entry, and the filled bytes match;
 *   D  Nether a2w eviction with pins (Opus B2): the host in the Nether at
 *      radius 4, the map's z = -5 row beyond the ring stays resident until
 *      settled: no chunk is inserted twice (RED with the a2w_evict hold
 *      hook deleted: the row is evicted, re-requested, re-installed);
 *   E  finite column pool (Sol B4): under CW_TEST_COLUMN_POOL the Wii pool
 *      is emulated and reported; the admission saw a real cap.
 * Not covered here: split two-lane holds (no guest test fixture exists);
 * the superflat fixture has no decoration RNG (the Nether hellRNG order
 * under a deferred population is test_map_gen_admission section 9). */
#include "support/split_residency_fixture.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "column_observer.h"
#include "entity/entity.h"
#include "game/game_state.h"
#include "item/inventory.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/map_fill.h"
#include "network/region_archive.h"
#include "network/server_transfer.h"
#include "platform/thread.h"
#include "worldgen/java_random.h"

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}
static struct map_fill_gen_stats stats(void) {
	struct map_fill_gen_stats g;
	map_fill_gen_get_stats(&g);
	return g;
}
static void print_idle(const char* tag) {
	struct map_fill_gen_stats g;
	map_fill_gen_get_stats(&g);
	printf("%s idle: empty %u blocked %u owed %u prev %u slack %u spacing %u pins %u pool %u light %u failed %u owned %u budget %u pending %u | units %u (fresh %u saved %u sync %u) requests %u attempts %u\n",
		   tag, g.idle[0], g.idle[1], g.idle[2], g.idle[3], g.idle[4], g.idle[5], g.idle[6], g.idle[7], g.idle[8], g.idle[9], g.idle[10], g.idle[11], g.idle[12],
		   g.units, g.fresh, g.saved, g.sync_loads, g.requests, g.attempts);
}
/* LOADRED: every update, wherever it runs (settle_loading, run_fill, the
 * D hold), records the held map's pins: an insertion pinned and released
 * inside settle_loading's last 20 loaded updates was never seen by the old
 * run_fill-only poll (ct4: units 47, ever pinned 46). */
static void poll_pins(struct server_world* w, int32_t cx0, int32_t cz0, int32_t cx1, int32_t cz1);
/* Default off; the starved CTest run delays the Nether helper. Release
 * outside the update so teardown and client draining can still finish. */
static unsigned helper_gate, helper_tick;
static bool inject_map_defer;
static uint32_t attempts_before_update;
static void tick(struct server_local* s) {
	const uint32_t pending_before = stats().idle[MFG_IDLE_PENDING];
	if(helper_gate && s->player.world_slot == 1) {
		if(helper_tick++ % helper_gate == 0) {
			region_archive_test_io_hold(false);
			thread_msleep(1);
		}
		region_archive_test_io_hold(true);
	}
	attempts_before_update = stats().attempts;
	server_local_test_update_once(s);
	if(helper_gate) region_archive_test_io_hold(false);
	if(s->player.world_slot == 1)
		poll_pins(&s->worlds[1], -8, -8, 8, 8);
	clin_update_drain();
	world_pre_render_clear(&gstate.world);
	world_render_completed(&gstate.world, false);
	/* A direct update loop can burn 200 pending updates before the helper
	 * gets CPU: the production 10-second liveness escape then force-drops
	 * pins within milliseconds. On an ordinary Nether pending update, give
	 * the helper the nominal 50-ms update period, outside the measured body.
	 * The explicit starvation variant supplies its own gated yield. */
	if(!helper_gate && s->player.world_slot == 1 && stats().idle[MFG_IDLE_PENDING] != pending_before)
		thread_msleep(50);
}
/* insertion order of chunks beyond walking's reach (radius 6 of the hold) */
static int32_t order[2][600][2];
static unsigned order_n[2], order_slot;
static int32_t hold_cx, hold_cz;
static unsigned twice; /* a coordinate inserted a second time (world 1) */
static int32_t seen[600][2];
static unsigned seen_n;
static void observe(struct server_world* w, int32_t x, int32_t z, const struct server_chunk* sc, bool loaded) {
	(void)sc;
	if(!w || !loaded)
		return;
	if(inject_map_defer && w->world_index == 1 && stats().attempts > attempts_before_update) {
		/* F: inject only at an eligible MAP provider call. A fixed warmup
		 * could finish the map before arming, or leave walking's old cascade
		 * to consume the global injection instead (no map obligation). The
		 * observer runs after insertion, before provider population. */
		static const int offsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
		for(unsigned k = 0; k < 4; k++) {
			int32_t px = x + offsets[k][0], pz = z + offsets[k][1];
			struct server_chunk* origin = dict_server_chunks_get(w->chunks, S_CHUNK_ID(px, pz));
			if(!origin || origin->populated)
				continue;
			bool ready = true;
			for(int dz = 0; dz < 2; dz++)
				for(int dx = 0; dx < 2; dx++)
					ready &= server_world_is_chunk_loaded(w, px + dx, pz + dz)
						&& !server_world_light_pinned(w, px + dx, pz + dz);
			if(ready) {
				server_world_test_populate_defer_multi_once();
				inject_map_defer = false;
				break;
			}
		}
	}
	if(w->world_index == 1) {
		for(unsigned k = 0; k < seen_n; k++)
			if(seen[k][0] == x && seen[k][1] == z) { twice++; return; }
		if(seen_n < 600) { seen[seen_n][0] = x; seen[seen_n][1] = z; seen_n++; }
		return;
	}
	if(abs(x - hold_cx) <= 6 && abs(z - hold_cz) <= 6)
		return;
	if(order_n[order_slot] < 600) {
		order[order_slot][order_n[order_slot]][0] = x;
		order[order_slot][order_n[order_slot]][1] = z;
	}
	order_n[order_slot]++;
}
static void hold_map(struct server_local* s) {
	inventory_set_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR,
		(struct item_data) {.id = ITEM_MAP, .durability = 0, .count = 1});
	inventory_set_hotbar(&s->player.inventory, 0);
}
static void settle_loading(struct server_local* s) {
	s->input_ack_pending = 1;
	s->input_epoch_counter = 1;
	s->player.finished_loading = true;
	for(unsigned n = 0; n < 120; n++)
		tick(s);
	s->input_ack_pending = 0; /* loaded: the evictors run */
	for(unsigned n = 0; n < 20; n++)
		tick(s);
}
static unsigned resident_in(struct server_world* w, int32_t cx0, int32_t cz0, int32_t cx1, int32_t cz1) {
	unsigned n = 0;
	for(int32_t x = cx0; x <= cx1; x++)
		for(int32_t z = cz0; z <= cz1; z++)
			n += server_world_is_chunk_loaded(w, x, z);
	return n;
}
static unsigned ring_misses;
/* resident, or saved on disk (the near/a2w evictor saves a settled
 * insertion and frees its column: the production memory model, Beta's
 * client keeps everything resident) */
static bool resident_or_saved(struct server_world* w, int32_t cx, int32_t cz) {
	if(server_world_is_chunk_loaded(w, cx, cz))
		return true;
	for(size_t k = 0; k < server_world_region_count(w); k++) {
		bool exists = false;
		struct region_archive* ra = server_world_region_at(w, k);
		if(ra && ra->x == (cx >> 5) && ra->z == (cz >> 5)
		   && region_archive_contains(ra, cx, cz, &exists))
			return exists;
	}
	return false;
}
/* every chunk that was ever pinned by the held map (polled per update) */
static int32_t pinned_ever[600][2];
static unsigned pinned_ever_n;
static void poll_pins(struct server_world* w, int32_t cx0, int32_t cz0, int32_t cx1, int32_t cz1) {
	for(int32_t x = cx0; x <= cx1; x++)
		for(int32_t z = cz0; z <= cz1; z++) {
			if(!map_fill_gen_pinned(w, x, z))
				continue;
			bool known = false;
			for(unsigned k = 0; k < pinned_ever_n && !known; k++)
				known = pinned_ever[k][0] == x && pinned_ever[k][1] == z;
			if(!known && pinned_ever_n < 600) {
				pinned_ever[pinned_ever_n][0] = x;
				pinned_ever[pinned_ever_n][1] = z;
				pinned_ever_n++;
			}
		}
}
/* run until the queue stayed empty for 60 updates (or the cap); with walk,
 * the 5x5 around the player is checked at EVERY update */
static unsigned run_fill(struct server_local* s, unsigned cap, bool walk, unsigned stop_at, unsigned stop_for) {
	unsigned t = 0, empty_streak = 0, stopped = 0;
	for(; t < cap; t++) {
		if(walk && t < 240)
			s->player.x += 0.25;
		if(stop_at && t == stop_at) {
			s->worlds[0].gen_storage_failed = true;
			stopped = 1;
		}
		if(stopped && t == stop_at + stop_for) {
			s->worlds[0].gen_storage_failed = false;
			stopped = 0;
		}
		tick(s); /* pins polled inside tick() */
		if(walk) {
			int32_t pcx = (int32_t)floor(s->player.x / 16.0), pcz = (int32_t)floor(s->player.z / 16.0);
			if(resident_in(&s->worlds[0], pcx - 2, pcz - 2, pcx + 2, pcz + 2) != 25)
				ring_misses++;
		}
		struct map_fill_gen_stats g = stats();
		empty_streak = (g.queue == 0 && g.owed == g.owed_done + g.owed_abandoned) ? empty_streak + 1 : 0;
		if(t > 40 && empty_streak >= 60 && !stopped)
			break;
	}
	return t;
}
static uint64_t fnv(uint64_t h, const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
	return h;
}
static uint64_t area_digest(struct server_world* w, int cx0, int cz0, int cx1, int cz1) {
	uint64_t h = 1469598103934665603ull;
	for(int cx = cx0; cx <= cx1; cx++)
		for(int cz = cz0; cz <= cz1; cz++) {
			struct server_chunk* sc = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
			uint8_t pop = sc ? sc->populated : 2;
			h = fnv(h, &pop, 1);
			if(sc) {
				h = fnv(h, sc->ids, 16 * 16 * 128);
				h = fnv(h, sc->heightmap, 256);
			}
		}
	return h;
}
static struct server_local* fresh2(bool nether, bool nether_real) {
	struct server_local* s = split_fixture();
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	if(!map_fill_active())
		assert(map_fill_reset());
	/* the deadline stays at its config default (100 ms); K = 1 so the fill
	 * is fast enough for a test, the pin cap at its default */
	server_local_map_gen_set_config(1, 128, 0);
	/* the Wii's single-player radius (5), and no far ring (the far
	 * streamer would generate + save the chunks the map must find FRESH) */
	server_local_test_view_radius_override = 5;
	s->far_view_distance = 5;
	/* r3c (Astra B5): the fixture OWNS its map storage (map ids, map_<id>.dat
	 * under <level>/data); an unset level_name would write /data (C:/data) */
	string_set_str(s->level_name, split_path);
	if(nether) {
		/* payload mode: the host in the Nether has view radius 4, so the
		 * a2w evictor (worlds[1]) has real pressure against the map's
		 * 64-block Nether reach (z = -5 row lies outside the 4-ring) and
		 * the transfer column budget is ENFORCED (256 cap). */
		char ndir[300], nreg[320];
		snprintf(ndir, sizeof ndir, "%s_nether", split_path);
		snprintf(nreg, sizeof nreg, "%s/region", ndir);
#ifdef _WIN32
		_mkdir(ndir);
		_mkdir(nreg);
#else
		mkdir(ndir, 0777);
		mkdir(nreg, 0777);
#endif
		string_t level;
		string_init_set_str(level, ndir);
		server_world_create(&s->worlds[1], level, WORLD_DIM_NETHER, 4242, !nether_real);
		jrand_set_seed(&s->worlds[1].rand, 4242);
		string_clear(level);
		s->worlds[1].session = s;
		s->worlds[1].local = s;
		s->worlds[1].world_index = 1;
		s->world_slot_state[1] = SERVER_WORLD_SLOT_LIVE;
		s->a2w_stream_on[1] = true; /* the secondary-world stream + evictor run */
		s->player.world_slot = 1;
		/* radius 2 (the dial's floor): the map's 64-block Nether reach is
		 * then two rows beyond the ring, so the outer insertions' pins WAIT
		 * for later ones while the a2w evictor is working the band between */
		s->split_view_radius = 2;
	}
	hold_map(s);
	return s;
}
static struct server_local* fresh(bool nether) { return fresh2(nether, false); }
static void io_counts(uint32_t* stat_n, uint32_t* fopen_n, uint32_t* fread_n) {
	*stat_n = server_world_region_stat_count();
	region_archive_io_stats(fopen_n, fread_n, NULL);
}

int main(void) {
	helper_gate = getenv("CW_DIAG_GATE") ? (unsigned)atoi(getenv("CW_DIAG_GATE")) : 0;
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_map_gen_live");
	/* E: the emulated Wii column pool for the whole process (first pooled
	 * allocation reads it); PC stats are zero without it. */
#ifdef _WIN32
	_putenv("CW_TEST_COLUMN_POOL=lowest");
#else
	setenv("CW_TEST_COLUMN_POOL", "lowest", 1);
#endif
	assert(clin_init() && svin_init());
	/* payload mode (A2-W two-world client storage) is a between-sessions
	 * switch: flip it before any client context exists */
	assert(clin_world_payloads_set_enabled(true));
	blocks_init();
	items_init();
	recipe_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {
		.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = WORLD_DIM_OVERWORLD, .local_entity = 0},
	});
	server_column_observe_chunk = observe;
	uint64_t digest_a = 0, digest_c = 0;

	/* ---- A: Overworld stationary hold at radius 5: real fresh insertions
	 * beyond walking, the full reach, quiescence under the near evictor ---- */
	{
		struct server_local* s = fresh(false);
		struct server_world* w = &s->worlds[0];
		order_slot = 0;
		order_n[0] = 0;
		settle_loading(s);
		const unsigned ring = resident_in(w, -5, -5, 5, 5);
		uint32_t stat0, fopen0, fread0, stat1, fopen1, fread1;
		io_counts(&stat0, &fopen0, &fread0);
		unsigned t = run_fill(s, 4000, false, 0, 0);
		io_counts(&stat1, &fopen1, &fread1);
		struct map_fill_gen_stats g = stats();
		print_idle("A");
		printf("A fill: %u updates, view radius %d (ring %u/121 resident before), requests %u units %u (fresh %u saved %u sync %u) failed %u dropped %u queue_peak %u pins_peak %u "
			   "releases %u force_drops %u owed %u/%u settled_skips %u unit_max %u us overbudget %u scan_max %u us, insertions beyond radius 6: %u; resident %zu; whole-process stat/open/read deltas %u/%u/%u\n",
			   t, server_local_view_radius(s), ring, g.requests, g.units, g.fresh, g.saved, g.sync_loads, g.failed, g.dropped, g.queue_peak, g.pins_peak, g.pin_releases,
			   g.pin_force_drops, g.owed_done, g.owed, g.settled_skips, g.unit_max_us, g.overbudget, g.scan_max_us, order_n[0], dict_server_chunks_size(w->chunks),
			   stat1 - stat0, fopen1 - fopen0, fread1 - fread0);
		check(server_local_view_radius(s) == 5, "A: the fixture runs at the Wii single-player radius (5)");
		check(g.queue == 0 && t < 4000, "A: the held map's queue drained");
		/* 121 ring + the 48 of walking's own 2x2 population band (13x13),
		 * which the near evictor saved and freed: those 48 are the map's
		 * SAVED heads (installed from the worker's record), the other 103 of
		 * the 272 are fresh generation */
		check(g.units == g.requests && g.units == 151, "A: the map inserted every sampled non-resident chunk exactly once (151 = 272 - the 11x11 ring)");
		check(g.fresh == 103 && g.saved == 48 && g.sync_loads == 0, "A: 103 FRESH generations beyond walking + 48 saved heads from the worker's record, no sync load");
		check(g.pins_peak > 0 && g.pin_releases > 0, "A: insertions were pinned and released as settled");
		check(order_n[0] > 100, "A: insertions observed beyond radius 6 of the hold (out of walking's reach)");
		unsigned missing = 0, resident = 0;
		for(int cx = -8; cx <= 7; cx++)
			for(int cz = -9; cz <= 7; cz++) {
				missing += !resident_or_saved(w, cx, cz);
				resident += server_world_is_chunk_loaded(w, cx, cz);
			}
		printf("A reach: %u of 272 sampled chunks neither resident nor saved; %u resident (the near evictor saves + frees settled insertions outside the ring)\n", missing, resident);
		check(missing == 0, "A: all 272 sampled chunks (128 blocks, Beta ItemMap radius) exist: resident or saved");
		check(g.failed == 0, "A: no refusal");
		{
			float last_ms = 0, max_ms = 0;
			server_local_tick_stats(&last_ms, &max_ms);
			printf("A tick witness: last update %.2f ms, max %.2f ms (written by the test update seam)\n", last_ms, max_ms);
			check(max_ms > 0.0f, "A: the whole-update witness (prev_update / overbudget source) is written for test-driven updates (RED on r3: never written, overbudget vacuous)");
		}
		check(g.overbudget == 0, "A: no update that carried a map step missed the 100 ms deadline on this host");
		digest_a = area_digest(w, -8, -9, 7, 7);
		uint32_t req0 = g.requests, units0 = g.units;
		for(unsigned n = 0; n < 400; n++)
			tick(s);
		g = stats();
		printf("A hold: resident %zu; requests %u -> %u, units %u -> %u, settled_skips %u, pins %u\n",
			   dict_server_chunks_size(w->chunks), req0, g.requests, units0, g.units, g.settled_skips, g.pins);
		check(g.units == units0, "A: quiescent: no chunk re-inserted while the map stays held (settled survives eviction)");
		check(g.requests == req0, "A: quiescent: no chunk re-requested (settled slots)");
		split_destroy(s);
	}
	/* ---- B: contention: walking while holding (Overworld, radius 5): the
	 * 5x5 around the player is whole at every update, the map inserts ---- */
	{
		struct server_local* s = fresh(false);
		struct server_world* w = &s->worlds[0];
		settle_loading(s);
		order_slot = 1;
		order_n[1] = 0;
		ring_misses = 0;
		unsigned t = run_fill(s, 3000, true, 0, 0);
		struct map_fill_gen_stats g = stats();
		int32_t pcx = (int32_t)floor(s->player.x / 16.0), pcz = (int32_t)floor(s->player.z / 16.0);
		print_idle("B");
		printf("B walk: player now at chunk (%d,%d), %u updates, view radius %d, units %u failed %u dropped (window moved) %u, 5x5 misses %u, idle owned %u\n",
			   pcx, pcz, t, server_local_view_radius(s), g.units, g.failed, g.dropped, ring_misses, g.idle[MFG_IDLE_OWNED]);
		check(t < 3000, "B: the walk's fill loop finished");
		check(ring_misses == 0, "B: walking's 5x5 around the player was resident at EVERY update (walking never starved)");
		check(resident_in(w, pcx - 2, pcz - 2, pcx + 2, pcz + 2) == 25, "B: ... and at the end");
		check(g.units > 0 && g.pins_peak > 0, "B: the map inserted under contention");
		check(g.failed == 0, "B: nothing refused under contention");
		split_destroy(s);
	}
	/* ---- C: refusal order: a storage stop refuses the head >= 3 times
	 * mid-fill; the recovered run's sequence equals A's, entry for entry ---- */
	{
		struct server_local* s = fresh(false);
		struct server_world* w = &s->worlds[0];
		order_slot = 1;
		order_n[1] = 0;
		settle_loading(s);
		struct map_fill_gen_stats g0 = stats();
		unsigned t = run_fill(s, 5000, false, 40, 80);
		struct map_fill_gen_stats g = stats();
		print_idle("C");
		unsigned first_diff = 0;
		bool same = order_n[0] == order_n[1];
		for(unsigned k = 0; k < order_n[0] && k < order_n[1] && k < 600; k++)
			if(order[0][k][0] != order[1][k][0] || order[0][k][1] != order[1][k][1]) {
				if(same) first_diff = k + 1;
				same = false;
				break;
			}
		digest_c = area_digest(w, -8, -9, 7, 7);
		printf("C refusal: %u updates, refusals %u (attempts %u), dropped %u, units %u; sequence A %u vs C %u entries, first difference at %u (0 = none); digests %016llx / %016llx\n",
			   t, g.failed - g0.failed, g.attempts - g0.attempts, g.dropped, g.units - g0.units, order_n[0], order_n[1], first_diff,
			   (unsigned long long)digest_a, (unsigned long long)digest_c);
		check(g.failed - g0.failed >= 3, "C: the head was refused at least three times (storage stop)");
		check(g.dropped == 0, "C: no refused head was dropped (strict FIFO)");
		check(same && order_n[1] > 100, "C: after recovery the insertion sequence equals the undisturbed run's, entry for entry");
		check(digest_c == digest_a, "C: the filled area's bytes equal the undisturbed run's");
		split_destroy(s);
	}
	/* ---- D: Nether hold through the production update with the a2w
	 * stream + evictor: the map's row beyond the ring is held until settled,
	 * never evicted and re-inserted (Opus B2: RED without the hook) ---- */
	{
		struct server_local* s = fresh(true);
		struct server_world* w = &s->worlds[1];
		seen_n = 0;
		twice = 0;
		settle_loading(s);
		unsigned t = run_fill(s, 4000, false, 0, 0);
		struct map_fill_gen_stats g = stats();
		print_idle("D");
		printf("D fill: %u updates, requests %u units %u (fresh %u saved %u sync %u) failed %u dropped %u queue_peak %u pins_peak %u "
			   "releases %u force_drops %u settled_skips %u; budget phase %d, view radius %d, resident %zu, a2w_evicted %u, inserted twice %u\n",
			   t, g.requests, g.units, g.fresh, g.saved, g.sync_loads, g.failed, g.dropped, g.queue_peak, g.pins_peak, g.pin_releases,
			   g.pin_force_drops, g.settled_skips, (int)s->transfer_budget_phase, server_local_view_radius(s), dict_server_chunks_size(w->chunks), s->a2w_evicted[1], twice);
		check(server_local_view_radius(s) == 2, "D: the Nether host runs at the split/secondary dial's floor (2)");
		check(g.queue == 0 && t < 4000, "D: the held map's queue drained");
		check(g.units > 0 && g.pins_peak > 0, "D: the map inserted the row beyond the ring (pinned)");
		check(g.pin_force_drops == 0, "D: the fixture did not trigger the separate 10-second liveness escape");
		check(g.sync_loads == 0, "D: no synchronous SD load on the tick");
		check(s->transfer_budget_phase == SERVER_TRANSFER_BUDGET_ENFORCED, "D: the transfer column budget was enforced (preflight + reserve gate live)");
		check(g.failed == 0 && g.dropped == 0, "D: no refusal, nothing dropped");
		uint32_t req0 = g.requests, units0 = g.units, ev0 = s->a2w_evicted[1];
		for(unsigned n = 0; n < 300; n++)
			tick(s);
		g = stats();
		printf("D hold: a2w_evicted %u -> %u, resident %zu; requests %u -> %u, units %u -> %u, settled_skips %u, pins %u, ever pinned %u, pin_drops %u, world-1 re-insertions (stream churn) %u\n",
			   ev0, s->a2w_evicted[1], dict_server_chunks_size(w->chunks), req0, g.requests, units0, g.units, g.settled_skips, g.pins, pinned_ever_n, g.pin_drops, twice);
		check(s->a2w_evicted[1] > 0, "D: the secondary-world evictor was evicting throughout (pressure was real)");
		check(pinned_ever_n > 0 && g.units == pinned_ever_n + g.pin_drops, "D: every pinned insertion was inserted exactly once: never evicted before it settled (RED with the a2w_evict hold hook deleted: evicted, re-requested, re-installed)");
		check(g.units == units0 && g.requests == req0, "D: quiescent after the fill");
		split_destroy(s);
	}
	/* ---- F: deferred Nether population order THROUGH THE PRODUCTION BODY
	 * (Astra r3 B2): a REAL Nether (decoration draws the shared hellRNG),
	 * the host at radius 2 with the map; the next map insertion's first
	 * eligible origin is deferred by injection (the map now OWES it, first
	 * in Beta's order); walking's own ensure_populated runs in every later
	 * update body before the map's tail: NO other Nether population may run
	 * while that owed origin is still unpopulated (the order-hold hook), and
	 * the owed origin is populated in the end. ---- */
	{
		struct server_local* s = fresh2(true, true);
		struct server_world* w = &s->worlds[1];
		seen_n = 0;
		twice = 0;
		settle_loading(s);
		/* the landing core already generated + saved everything the map
		 * samples here: walk 12 chunks east, where the radius-2 ring leaves
		 * the map's 4-chunk reach FRESH (eligible origins exist) */
		s->player.x += 192.0;
		inject_map_defer = true;
		w_coord_t fx = 0, fz = 0, sx = 0, sz = 0;
		bool chosen = false, done = false, lost = false;
		unsigned t = 0, pops_at_defer = 0, done_at = 0, owed_at_defer = 0, holds0 = stats().order_holds;
		bool jumped = false;
		w_coord_t first_x = 0, first_z = 0;
		bool first_seen = false;
		for(; t < 3000 && !done; t++) {
			/* r3c: keep WALKING contending: the host keeps moving east, so its
			 * ring needs Nether populations in every update body, before the
			 * map's tail runs */
			if(chosen && !jumped) {
				/* right after the deferral, BEFORE the map's next tail: the
				 * host steps one chunk north so walking's ring needs fresh
				 * Nether populations in this update body -- contention --
				 * while the owed origin stays inside the evictor's keep ring */
				s->player.z += 16.0;
				jumped = true;
			} else if(chosen)
				s->player.x += 1.0;
			tick(s);
			if(!chosen) {
				chosen = server_world_test_populate_defer_pair(&fx, &fz, &sx, &sz);
				if(chosen) {
					pops_at_defer = server_world_test_population_calls;
					owed_at_defer = stats().owed;
					printf("F: injected deferral at update %u: owed origin (%d,%d), populations so far %u\n", t, (int)fx, (int)fz, pops_at_defer);
				}
				continue;
			}
			if(!first_seen && server_world_test_population_calls > pops_at_defer) {
				first_seen = server_world_test_population_log(pops_at_defer, &first_x, &first_z);
			}
			struct server_chunk* a = dict_server_chunks_get(w->chunks, S_CHUNK_ID(fx, fz));
			if(!a) { lost = true; break; } /* evicted: walking completes it later (Beta's rule) */
			if(a->populated) { done = true; done_at = t; }
		}
		struct map_fill_gen_stats g = stats();
		print_idle("F");
		printf("F order: %u updates, deferral chosen %d, owed origin (%d,%d) populated at %u (lost %d), populations since the deferral %u, FIRST population after it (%d,%d), order holds %u -> %u (runs by other owners %u), owed done %u abandoned %u, owed_hold_max %u, population stops %u\n",
			   t, chosen, (int)fx, (int)fz, done_at, lost, server_world_test_population_calls - pops_at_defer, (int)first_x, (int)first_z,
			   holds0, g.order_holds, g.order_runs, g.owed_done, g.owed_abandoned, g.owed_hold_max, server_world_population_stops());
		inject_map_defer = false;
		check(owed_at_defer > 0, "F: the deferred population belongs to the map (owed > 0), not walking");
		check(chosen, "F: the injection deferred a map insertion's first eligible origin (scenario engaged)");
		check(g.order_holds > holds0 && g.order_runs >= 1, "F: walking contended: it asked for another Nether population while the map owed one and ran the owed front first (order_holds > 0, order_runs > 0)");
		check(first_seen && first_x == fx && first_z == fz, "F: the FIRST population after the deferral was the owed origin, run first by whoever came (RED with the order-hold hook unregistered: walking's own origin came first)");
		check(done, "F: the owed origin was populated in the end");
		check(g.sync_loads == 0, "F: no synchronous SD load on the tick");
		split_destroy(s);
	}
	/* ---- G (TAIL): the admission reserve counts the epilogue AFTER the map
	 * step, and only this update's. (1) a 30 ms epilogue (test seam, end of
	 * server_local_update) raises the reserve and the next admission charges
	 * it -- RED on ed6e3d6af: the tail stamp was never set, so the epilogue
	 * counted 0. (2) an update that returns before the map step (pause-held)
	 * charges only its own prologue, never the gap since an EARLIER update's
	 * step -- RED on the 11-07 draft (stamp set, never cleared): a 172 ms
	 * stale span after the fixture change slack-refused arm C's first 64
	 * updates, eating its storage-stop window. ---- */
	{
		struct server_local* s = fresh(false);
		settle_loading(s);
		for(unsigned n = 0; n < 130; n++) /* both 64-update windows refreshed */
			tick(s);
		const uint32_t r0 = server_local_test_map_gen_reserve_us();
		server_local_test_set_epilogue_delay_ms(30);
		for(unsigned n = 0; n < 3; n++)
			tick(s);
		server_local_test_set_epilogue_delay_ms(0);
		const uint32_t r1 = server_local_test_map_gen_reserve_us();
		struct map_fill_gen_stats g0 = stats();
		unsigned k = 0;
		for(; k < 60 && stats().units == g0.units; k++)
			tick(s);
		struct map_fill_gen_stats g = stats();
		for(unsigned n = 0; n < 130; n++) /* the slow epilogue ages out */
			tick(s);
		const uint32_t r2 = server_local_test_map_gen_reserve_us();
		s->paused = true;
		thread_msleep(200); /* the gap since the previous update's map step */
		tick(s); /* pause-held: returns before the map step */
		s->paused = false;
		const uint32_t r3 = server_local_test_map_gen_reserve_us();
		printf("G reserve: before %u us, after a 30 ms epilogue %u us, next admission (after %u updates) units %u -> %u reserve %u us; aged %u us, after a pause-held update 200 ms after the last step %u us\n",
			   r0, r1, k, g0.units, g.units, g.adm_reserve_us, r2, r3);
		check(r0 < 30000, "G: precondition: the reserve is below 30 ms before the slow epilogue");
		check(r1 >= 30000, "G: a 30 ms epilogue after the map step raises the reserve to >= 30 ms (RED on ed6e3d6af: tail stamp never set, epilogue charged 0)");
		check(g.units > g0.units && g.adm_reserve_us >= 30000, "G: the next admitted map step was charged that reserve");
		check(r2 < 30000, "G: the slow epilogue ages out after two 64-update windows");
		check(r3 < 30000, "G: a pause-held update charges only its own prologue, not the 200 ms since an earlier update's map step (RED on the stamp-without-clear draft)");
		split_destroy(s);
	}
	/* ---- E: the emulated pool's numbers ---- */
	{
		struct mem2_pool_stat pool;
		mem2_pool_column_stats(&pool);
		struct map_fill_gen_stats g = stats();
		printf("E pool: cap %u used %u peak %u slabs %u/%u carve_fail %u; map idle pool %u stalls %u force_drops %u\n",
			   pool.slots, pool.used, pool.peak, pool.slabs, pool.slabs_max, pool.carve_fail,
			   g.idle[MFG_IDLE_POOL], g.stalls, g.pin_force_drops);
		check(pool.slots > 0, "E: the column pool is emulated and reported (the admission saw a real cap)");
	}
	server_column_observe_chunk = NULL;
	map_fill_shutdown();
	if(failures) {
		printf("FAIL: %u checks failed\n", failures);
		return 1;
	}
	puts("PASS: held map through the production update at the Wii radii: fresh fill + quiescence, walking contention (5x5 every update), refusal order, Nether a2w eviction with pins, deferred order under walking, pool");
	return 0;
}
