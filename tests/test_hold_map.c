/* GPL-3.0-or-later. HOLDMAP: the debug.autopilot_hold_map setting (the Wii
 * rig cannot make a player hold a map). Through the PRODUCTION update body
 * (server_local_test_update_once, superflat split fixture at the Wii radius):
 *   off  -> the hotbar slot stays empty, the held-map step never fills;
 *   on   -> the host holds a FRESH map (a new id, centred where it stands,
 *           ItemMap.onCreated) in the chosen slot, the slot is kept selected,
 *           and the map step starts filling through the real update
 *           (units > 0, pins > 0);
 *   Nether (_hold_map_dim = -1) -> no map while the host is in the Overworld;
 *           with the host in the Nether a map of THAT dimension is created
 *           and the Nether fill starts.
 * RED before the setting existed: with the mode ignored, "on" equals "off". */
#include "support/split_residency_fixture.h"
#include <stdio.h>
#include <stdlib.h>
#include "entity/entity.h"
#include "game/game_state.h"
#include "item/inventory.h"
#include "item/items.h"
#include "item/items/item_map.h"
#include "item/recipe.h"
#include "network/map_data.h"
#include "network/map_fill.h"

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
static void tick(struct server_local* s) {
	server_local_test_update_once(s);
	clin_update_drain();
	world_pre_render_clear(&gstate.world);
	world_render_completed(&gstate.world, false);
}
static void settle_loading(struct server_local* s) {
	s->input_ack_pending = 1;
	s->input_epoch_counter = 1;
	s->player.finished_loading = true;
	for(unsigned n = 0; n < 120; n++)
		tick(s);
	s->input_ack_pending = 0;
	for(unsigned n = 0; n < 20; n++)
		tick(s);
}
static struct server_local* fresh(bool nether) {
	struct server_local* s = split_fixture();
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	if(!map_fill_active())
		assert(map_fill_reset());
	server_local_map_gen_set_config(1, 128, 0);
	server_local_test_view_radius_override = 5;
	s->far_view_distance = 5;
	string_set_str(s->level_name, split_path); /* the fixture owns map ids + map_<id>.dat */
	if(nether) {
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
		server_world_create(&s->worlds[1], level, WORLD_DIM_NETHER, 4242, true);
		string_clear(level);
		s->worlds[1].session = s;
		s->worlds[1].local = s;
		s->worlds[1].world_index = 1;
		s->world_slot_state[1] = SERVER_WORLD_SLOT_LIVE;
		s->a2w_stream_on[1] = true;
		s->player.world_slot = 1;
		s->player.dimension = WORLD_DIM_NETHER;
	}
	return s;
}
static bool held_map(struct server_local* s, size_t slot, struct item_data* out) {
	struct item_data it;
	if(!inventory_get_slot(&s->player.inventory, INVENTORY_SLOT_HOTBAR + slot, &it))
		return false;
	if(out) *out = it;
	return it.id == ITEM_MAP && it.count == 1;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_hold_map");
	assert(clin_init() && svin_init());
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

	/* ---- OFF (the default): nothing touched ---- */
	{
		server_local_hold_map_set_config(0, 0, 0);
		struct server_local* s = fresh(false);
		settle_loading(s);
		for(unsigned n = 0; n < 200; n++)
			tick(s);
		struct map_fill_gen_stats g = stats();
		uint32_t created = 0, kept = 0;
		server_local_hold_map_stats(&created, &kept);
		printf("off: hotbar slot 0 map %d, created %u kept %u, map units %u requests %u\n",
			   held_map(s, 0, NULL), created, kept, g.units, g.requests);
		check(!held_map(s, 0, NULL) && created == 0 && kept == 0, "off: no map was created or held");
		check(g.units == 0 && g.requests == 0, "off: the held-map step never requested or inserted anything");
		split_destroy(s);
	}
	/* ---- ON, Overworld, slot 3: a fresh map, held, the fill runs ---- */
	{
		server_local_hold_map_set_config(1, 0, 3);
		struct server_local* s = fresh(false);
		inventory_set_hotbar(&s->player.inventory, 0);
		settle_loading(s);
		unsigned t = 0;
		for(; t < 1500 && stats().units < 20; t++)
			tick(s);
		struct item_data it = {0};
		bool have = held_map(s, 3, &it);
		struct map_data* md = have ? item_map_cache_resident(s, (int16_t)it.durability) : NULL;
		struct map_fill_gen_stats g = stats();
		uint32_t created = 0, kept = 0;
		server_local_hold_map_stats(&created, &kept);
		printf("on: after %u updates: slot 3 map %d id %d centre (%d,%d) dim %d, hotbar %zu, created %u kept %u; map units %u (fresh %u) requests %u pins_peak %u\n",
			   t, have, have ? (int)(int16_t)it.durability : -1, md ? md->x_center : 0, md ? md->z_center : 0, md ? md->dimension : 99,
			   inventory_get_hotbar(&s->player.inventory), created, kept, g.units, g.fresh, g.requests, g.pins_peak);
		check(have && created == 1, "on: a fresh map was created once and put in hotbar slot 3 (RED: the setting ignored)");
		check(md && md->x_center == 0 && md->z_center == 0 && md->dimension == (int8_t)WORLD_DIM_OVERWORLD, "on: centred where the host stands (ItemMap.onCreated), Overworld");
		check(inventory_get_hotbar(&s->player.inventory) == 3, "on: the slot is kept selected (the map is HELD)");
		check(g.units >= 20 && g.requests > 0 && g.pins_peak > 0, "on: the held-map fill is running through the real update (units > 0, pins > 0)");
		split_destroy(s);
	}
	/* ---- ON for the NETHER (_hold_map_dim -1): nothing in the Overworld,
	 * a Nether map once the host is in the Nether ---- */
	{
		server_local_hold_map_set_config(1, -1, 0);
		struct server_local* s = fresh(false);
		settle_loading(s);
		for(unsigned n = 0; n < 100; n++)
			tick(s);
		uint32_t created = 0, kept = 0;
		server_local_hold_map_stats(&created, &kept);
		check(!held_map(s, 0, NULL) && created == 1, "nether setting: no map while the host is in the Overworld");
		split_destroy(s);
		s = fresh(true);
		settle_loading(s);
		unsigned t = 0;
		for(; t < 1500 && stats().units < 1; t++)
			tick(s);
		struct item_data it = {0};
		bool have = held_map(s, 0, &it);
		struct map_data* md = have ? item_map_cache_resident(s, (int16_t)it.durability) : NULL;
		struct map_fill_gen_stats g = stats();
		server_local_hold_map_stats(&created, &kept);
		printf("nether: after %u updates: slot 0 map %d id %d dim %d, created %u, map units %u requests %u\n",
			   t, have, have ? (int)(int16_t)it.durability : -1, md ? md->dimension : 99, created, g.units, g.requests);
		check(have && md && md->dimension == (int8_t)WORLD_DIM_NETHER && created == 2, "nether: a NETHER map was created and held once the host is in the Nether");
		check(g.units >= 1, "nether: the Nether fill started through the real update");
		split_destroy(s);
	}
	server_local_hold_map_set_config(0, 0, 0);
	map_fill_shutdown();
	if(failures) {
		printf("FAIL: %u checks failed\n", failures);
		return 1;
	}
	puts("PASS: debug.autopilot_hold_map off = untouched; on = a fresh held map and a running fill (Overworld, Nether)");
	return 0;
}
