/* NETHER-DEATH-PROFILE: the split_nether_death_3m lethal hook in
 * server_local.c, on the real server update path (the SDF fixture: slot 0 =
 * the Nether with the host in it, a guest admitted by the real Join).
 *
 *   off      -- never armed (every other profile, normal play): every request
 *               is refused at the door, the host lives through real updates
 *               and no result is ever published; the vehicle-smoke hook stays
 *               disarmed too (vsp_armed false).
 *   applied  -- armed: a request for the WRONG dimension is consumed and
 *               refused (host unharmed); the Nether request runs the
 *               production health writer (health 0); a second request while
 *               the host is dead is refused (state); disarming refuses again.
 * One case per process (the owner-swap admission harness). */
#include "support/owner_swap_harness.h"
#include "network/server_transfer.h"
#include "network/vehicle_smoke_probe.h"
#include "game/split_nether_death_script.h"

#ifdef _WIN32
#include <direct.h>
#define SDF_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define SDF_MKDIR(p) mkdir(p, 0777)
#endif

/* split_fixture + admitted_fixture with slot 0 = the Nether (the same
 * construction as test_checkpoint_order.c's nether_admitted_fixture). */
static struct server_local* nether_admitted(bool far_spawn) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset.dimension = WORLD_DIM_NETHER});
	test_fixture_dir("test_nether_death_hook", split_path, sizeof(split_path));
	SDF_MKDIR(split_path);
	struct server_local* s = calloc(1, sizeof(*s));
	assert(s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	string_t path;
	string_init_set_str(path, split_path);
	assert(level_archive_create_new(&s->level, path, 12345, (vec3) {0, 4, 0}));
	assert(server_world_create_with_populate_scratch(
		&s->worlds[0], path, WORLD_DIM_NETHER, 12345, true,
		s->world_populate_scratch));
	string_clear(path);
	s->worlds[0].local = s; /* the routed slot (the Nether here) */
	s->worlds[0].session = s;
	s->player.has_pos = true;
	s->player.finished_loading = false;
	s->player.x = s->player.z = 0.5;
	s->player.y = 4.0 + PLAYER_EYE_HEIGHT;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->player.dimension = WORLD_DIM_NETHER;
	if(far_spawn) {
		s->player.spawn_x = 2000;
		s->player.spawn_y = 4;
		s->player.spawn_z = 2000;
	} else {
		s->player.spawn_x = 0;
		s->player.spawn_y = 4;
		s->player.spawn_z = 0;
	}
	s->autosave_ticks = 0;
	s->far_view_distance = MAX_VIEW_DISTANCE + 1;
	b1_bind_client_world(&s->worlds[0]);
	s->paused = true;
	s->split_view_radius = 4;
	stream_to_marker(s);
	acknowledge(s);
	s->thread_started = true;
	enable_split(s);
	guest_attach(s);
	guest_body_home(s);
	struct client_session* guest_client = &gstate.players[1];
	assert(client_session_request_local_gameplay(guest_client));
	pump_handshake(s);
	assert(s->guest_gameplay && s->guest_actor
		   && s->guest_actor->finished_loading);
	assert(s->player.has_pos && s->player.finished_loading);
	return s;
}

static void live_tick(struct server_local* s) {
	bool was = s->paused;
	s->paused = false;
	client_acks_marker(s); /* the real client's load-screen acknowledgement */
	tick(s);
	s->paused = was;
}


static void ticks(struct server_local* s, unsigned n) {
	for(unsigned i = 0; i < n; i++)
		live_tick(s);
}

int main(int argc, char** argv) {
	(void)split_populate;
	(void)split_fixture;
	const char* which = argc > 1 ? argv[1] : "";
	const bool off = !strcmp(which, "off");
	if(!off && strcmp(which, "applied")) {
		fprintf(stderr, "usage: %s off|applied\n", argv[0]);
		return 2;
	}
	harness_init();
	struct server_local* s = nether_admitted(true);
	string_set_str(s->level_name, split_path);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct item_data host_before = h->inventory.items[INVENTORY_SLOT_HOTBAR];
	check(!g->inventory.items[INVENTORY_SLOT_HOTBAR].count,
		  "setup: guest starts with an empty hotbar");
	ticks(s, 5);
	check(h->health == MAX_PLAYER_HEALTH && h->dimension == WORLD_DIM_NETHER,
		  "setup: the host stands alive in the Nether");
	uint32_t op = 99;
	if(off) {
		check(!server_local_nether_death_armed() && !vsp_armed(),
			  "off: neither test-only lethal hook is armed");
		check(!server_local_nether_death_request(1, WORLD_DIM_NETHER),
			  "off: a Nether request is refused at the door");
		check(!server_local_nether_death_request(2, WORLD_DIM_OVERWORLD),
			  "off: an Overworld request is refused at the door");
		ticks(s, 40);
		check(!g->inventory.items[INVENTORY_SLOT_HOTBAR].count,
			  "off: ordinary play never grants a guest kit");
		check(h->health == MAX_PLAYER_HEALTH,
			  "off: the host lives through 40 real updates");
		check(server_local_nether_death_result(&op) == SND_LETHAL_NONE
				  && op == 0,
			  "off: no result was ever published");
		return harness_result("test_nether_death_hook", which);
	}
	server_local_nether_death_arm(true);
	ticks(s, 1);
	struct item_data kit = g->inventory.items[INVENTORY_SLOT_HOTBAR];
	check(kit.id == BLOCK_NETHERRACK && kit.count == 64,
		  "kit: armed profile grants one netherrack stack after guest admission");
	struct inventory* client_inv = windowc_get_latest(
		gstate.players[1].windows[WINDOWC_INVENTORY]);
	struct item_data echoed = client_inv->items[INVENTORY_SLOT_HOTBAR];
	check(echoed.id == kit.id && echoed.count == kit.count && kit.count == 64,
		  "kit: normal owner-stamped inventory echo reaches guest client");
	check(!memcmp(&host_before, &h->inventory.items[INVENTORY_SLOT_HOTBAR],
				  sizeof host_before), "kit: host inventory untouched");
	inventory_set_slot(&g->inventory, INVENTORY_SLOT_HOTBAR,
		(struct item_data) {.id = BLOCK_NETHERRACK, .count = 63});
	ticks(s, 2);
	check(g->inventory.items[INVENTORY_SLOT_HOTBAR].count == 63,
		  "kit: subsequent updates never replenish the stack");
	check(server_local_nether_death_armed() && !vsp_armed(),
		  "applied: only the nether death hook is armed");
	check(!server_local_nether_death_request(0, WORLD_DIM_NETHER),
		  "applied: op 0 is refused");
	check(server_local_nether_death_request(5, WORLD_DIM_OVERWORLD),
		  "applied: an Overworld request is taken");
	check(!server_local_nether_death_request(6, WORLD_DIM_NETHER),
		  "applied: a second request while one is pending is refused");
	ticks(s, 3);
	check(server_local_nether_death_result(&op) == SND_LETHAL_REFUSED_DIM
			  && op == 5 && h->health == MAX_PLAYER_HEALTH,
		  "applied: the wrong-dimension request is consumed, refused, harmless");
	check(server_local_nether_death_request(7, WORLD_DIM_NETHER),
		  "applied: the Nether request is taken");
	ticks(s, 3);
	check(server_local_nether_death_result(&op) == SND_LETHAL_APPLIED && op == 7
			  && h->health <= 0,
		  "applied: the production health writer killed the host in the Nether");
	check(server_local_nether_death_request(8, WORLD_DIM_NETHER),
		  "applied: a request on the dead host is taken");
	ticks(s, 3);
	check(server_local_nether_death_result(&op) == SND_LETHAL_REFUSED_STATE
			  && op == 8,
		  "applied: ... and refused (already dead), one death only");
	server_local_nether_death_arm(false);
	check(!server_local_nether_death_request(9, WORLD_DIM_NETHER)
			  && server_local_nether_death_result(&op) == SND_LETHAL_NONE,
		  "applied: disarmed again, requests are refused and the result cleared");
	return harness_result("test_nether_death_hook", which);
}
