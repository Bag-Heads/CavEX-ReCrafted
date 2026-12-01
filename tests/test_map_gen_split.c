/* GPL-3.0-or-later. MAPFILL S2 r3b: TWO held maps in split-screen through the
 * PRODUCTION update body (owner_swap_harness: the REAL guest admission, split
 * radius 4, host lane 0 and guest lane 1 in the same world, independent map
 * windows 16 chunks apart, the transfer column budget live).
 *   1. both lanes fill: every chunk either map samples is resident or saved;
 *   2. cancel: the guest switches to an empty hotbar slot mid-fill: its
 *      lane's queued requests are dropped (the window is gone), the host's
 *      lane keeps filling;
 *   3. recovery: the guest holds the map again: its lane completes;
 *   4. the host's 9x9 ring is resident at every update (walking wins);
 *   5. no synchronous SD load on any tick.
 * Beta byte parity is the tapes' job (test_map_trace_replay --servicer). */
#include "support/owner_swap_harness.h"
#include "column_observer.h"
#include "item/items/item_map.h"
#include "network/map_data.h"
#include "network/map_data_archive.h"
#include "network/map_fill.h"
#include "network/region_archive.h"
#include "network/server_transfer.h"

static struct map_fill_gen_stats stats(void) {
	struct map_fill_gen_stats g;
	map_fill_gen_get_stats(&g);
	return g;
}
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
static unsigned missing_in(struct server_world* w, int cx0, int cz0, int cx1, int cz1) {
	unsigned n = 0;
	for(int cx = cx0; cx <= cx1; cx++)
		for(int cz = cz0; cz <= cz1; cz++)
			n += !resident_or_saved(w, cx, cz);
	return n;
}
static unsigned resident_in(struct server_world* w, int cx0, int cz0, int cx1, int cz1) {
	unsigned n = 0;
	for(int cx = cx0; cx <= cx1; cx++)
		for(int cz = cz0; cz <= cz1; cz++)
			n += server_world_is_chunk_loaded(w, cx, cz);
	return n;
}
static void hold(struct server_player* p, uint16_t id, bool held) {
	inventory_set_slot(&p->inventory, INVENTORY_SLOT_HOTBAR,
		(struct item_data) {.id = ITEM_MAP, .durability = id, .count = 1});
	inventory_set_hotbar(&p->inventory, held ? 0 : 8);
}
/* run updates until the queue stayed empty for 60 (cap), checking the ring */
static unsigned ring_misses;
static unsigned run_fill(struct server_local* s, unsigned cap) {
	unsigned t = 0, empty = 0;
	for(; t < cap; t++) {
		tick(s);
		if(resident_in(&s->worlds[0], -4, -4, 4, 4) != 81)
			ring_misses++;
		struct map_fill_gen_stats g = stats();
		empty = (g.queue == 0 && g.owed == g.owed_done + g.owed_abandoned) ? empty + 1 : 0;
		if(t > 40 && empty >= 60)
			break;
	}
	return t;
}

int main(void) {
	puts("test_map_gen_split");
	assert(clin_world_payloads_set_enabled(true));
	harness_init();
	struct server_local* s = admitted_fixture();
	struct server_world* w = &s->worlds[0];
	if(!map_fill_active())
		assert(map_fill_reset());
	server_local_map_gen_set_config(1, 128, 0); /* K = 1, deadline at its default 100 */
	s->far_view_distance = 4;
	s->paused = false;
	/* r3c (Astra B5): the fixture OWNS its map storage: level_name is the
	 * fixture dir, and the two maps have DISTINCT ids with their own centres
	 * saved there first (host map 0 at (0,0), guest map 2 at (256,0)) -- no
	 * allocation from a shared /data id counter, no id collision */
	string_set_str(s->level_name, split_path);
	{
		struct map_data md;
		map_data_set_defaults(&md, 0, 0, (int8_t)WORLD_DIM_OVERWORLD);
		assert(map_data_archive_save(s->level_name, 0, &md));
		map_data_set_defaults(&md, 256, 0, (int8_t)WORLD_DIM_OVERWORLD);
		assert(map_data_archive_save(s->level_name, 2, &md));
	}
	/* the guest 16 chunks east: its own ring and its own map window */
	struct server_player* guest = s->guest_actor;
	guest->x = 256.5;
	guest->z = 0.5;
	guest->spawn_x = 256;
	guest->spawn_z = 0;
	hold(&s->player, 0, true);
	hold(guest, 2, true);
	for(unsigned n = 0; n < 60; n++)
		tick(s);
	check(server_local_view_radius(s) == 4, "split: the server radius is the split dial (4)");
	check(s->split_enabled && s->guest_gameplay && s->guest_actor, "split: host + admitted guest with gameplay");
	{
		struct map_data* h = item_map_cache_resident(s, 0);
		struct map_data* gm = item_map_cache_resident(s, 2);
		printf("maps: host id 0 centre (%d,%d), guest id 2 centre (%d,%d)\n", h ? h->x_center : -1, h ? h->z_center : -1, gm ? gm->x_center : -1, gm ? gm->z_center : -1);
		check(h && gm && h != gm && h->x_center == 0 && gm->x_center == 256, "split: two distinct maps with independent centres (windows) in the fixture's own storage");
	}

	/* ---- 1. both lanes fill, with a CANCEL mid-fill: the guest puts its map
	 * away while its lane still has queued requests ---- */
	unsigned t = 0;
	for(; t < 2000 && stats().units < 80; t++)
		tick(s);
	struct map_fill_gen_stats g = stats();
	uint32_t dropped0 = g.dropped, queue_before = g.queue, units_before = g.units;
	check(queue_before > 0, "2: both lanes still had queued requests when the guest cancelled");
	hold(guest, 2, false); /* the map is in the inventory but not held */
	for(unsigned n = 0; n < 80; n++)
		tick(s);
	g = stats();
	printf("cancel: queue %u -> %u, dropped %u -> %u, units %u -> %u\n", queue_before, g.queue, dropped0, g.dropped, units_before, g.units);
	check(g.dropped > dropped0, "2: the guest's queued requests were dropped once its window expired (cancel is lossless: nothing inserted for it, nothing stuck)");
	hold(guest, 2, true); /* recovery: held again */
	t += run_fill(s, 4000);
	g = stats();
	unsigned host_missing = missing_in(w, -8, -9, 7, 7), guest_missing = missing_in(w, 8, -9, 23, 7);
	printf("fill: %u updates, requests %u units %u (fresh %u saved %u sync %u) failed %u dropped %u queue_peak %u pins_peak %u force_drops %u; "
		   "host window missing %u/272, guest window missing %u/272; budget phase %d resident %zu; hol waits %u agings %u overbudget %u unit_max %u us; verdict_errors %u record_misses %u stale %u refreshes %u sync_opens %u\n",
		   t, g.requests, g.units, g.fresh, g.saved, g.sync_loads, g.failed, g.dropped, g.queue_peak, g.pins_peak, g.pin_force_drops,
		   host_missing, guest_missing, (int)s->transfer_budget_phase, dict_server_chunks_size(w->chunks), g.hol_waits, g.agings, g.overbudget, g.unit_max_us,
		   g.verdict_errors, g.record_misses, g.stale_verdicts, g.refreshes, g.sync_opens);
	printf("fill: retiring installs (publication in flight, served from memory) %u\n", g.retiring_installs);
	check(t < 4000 && g.queue == 0, "1: both lanes' queues drained");
	check(g.units > 200, "1: the two maps inserted > 200 chunks between them");
	check(host_missing == 0, "1: every chunk the HOST's map samples is resident or saved");
	check(guest_missing == 0, "1: every chunk the GUEST's map samples is resident or saved (lane 1, its own window)");
	check(g.sync_loads == 0 && g.sync_opens == 0, "1: no synchronous SD load or region open on any tick");
	check(ring_misses == 0, "4: the host's 9x9 ring was resident at every update");

	unsigned guest2_missing = missing_in(w, 8, -9, 23, 7);
	printf("recovery: guest window missing %u/272 after cancel + re-hold, failed %u, pins %u\n", guest2_missing, g.failed, g.pins);
	check(guest2_missing == 0, "3: the guest's window is complete after the cancel + re-hold (recovery)");
	check(g.failed == 0, "3: no refusal");
	check(g.sync_loads == 0 && g.sync_opens == 0, "5: no synchronous SD load or region open on any tick");
	map_fill_shutdown();
	teardown(s);
	return harness_result("test_map_gen_split", "two_lanes");
}
