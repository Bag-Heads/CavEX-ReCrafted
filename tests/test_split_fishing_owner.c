/* Real Join -> host/guest USE -> spawn publication -> client consumer.
 * Beta RenderFish.java:34 draws a line iff the hook has an angler; online
 * Packet23/type90 constructs an ownerless hook (NetClientHandler:80-82).
 * Geometry/graphics-output coverage lives in test_fish_bobber_render.py. */
#include "support/owner_swap_harness.h"

static unsigned spawns[2];
static uint32_t owners[2];
static uint32_t hook_ids[2];
static void observe(const struct client_rpc* rpc, void* user) {
	consumed(rpc, user);
	if(rpc->type == CRPC_SPAWN_ARROW
	   && rpc->payload.spawn_arrow.item_id == ITEM_FISHING_ROD) {
		unsigned slot = rpc->payload.spawn_arrow.owner_id != 0;
		spawns[slot]++;
		owners[slot] = rpc->payload.spawn_arrow.owner_id;
		hook_ids[slot] = rpc->payload.spawn_arrow.entity_id;
	}
}

int main(void) {
	harness_init();
	struct server_local* s = admitted_fixture();
	clin_test_set_consume_observer(observe, NULL);
	struct server_player* actors[] = {&s->player, s->guest_actor};
	for(unsigned slot = 0; slot < 2; slot++) {
		struct server_player* a = actors[slot];
		inventory_set_hotbar(&a->inventory, 0);
		inventory_set_slot(&a->inventory, INVENTORY_SLOT_HOTBAR,
			(struct item_data) {.id = ITEM_FISHING_ROD, .count = 1});
		struct server_rpc use = {.type = SRPC_USE_ITEM};
		if(slot == 0)
			host_send(s, &use);
		else
			assert(guest_send(s, &use));
		check(a->fish_entity_id != 0, "real USE installed the actor's hook");
		check(spawns[slot] != 0 && hook_ids[slot] == a->fish_entity_id,
			"real hook spawn reached client with its owner");
		uint32_t owner = server_local_actor_wire_id(s, a);
		check(owners[slot] == owner, "spawn owner matches acting body's wire id");
		struct entity** e = dict_entity_get(gstate.entities, a->fish_entity_id);
		check(e && *e && (*e)->data.arrow.item_id == ITEM_FISHING_ROD,
			"real client consumer installed the bobber");
		check(e && *e && (*e)->data.arrow.owner_id == owner,
			"client bobber retains its angler id for line rendering");
		check(gstate.players[slot].local_player->id == owner,
			"published owner resolves to the admitted local body");
	}
	/* Re-publication (visibility/world rebind) uses the same angler, and a
	 * retired guest never falls back to the host's zero wire id. */
	struct entity** hook = dict_entity_get(s->entities, actors[1]->fish_entity_id);
	assert(hook && *hook);
	const struct server_world* w = server_local_world_of(s, actors[1]);
	assert(server_local_try_publish_entity_w(s, w, *hook));
	clin_update_drain();
	struct entity** copy = dict_entity_get(gstate.entities, actors[1]->fish_entity_id);
	check(copy && *copy && (*copy)->data.arrow.owner_id == s->guest_entity_id,
		"real re-publication retains the guest angler");
	(*hook)->data.fish.angler_actor.generation++;
	assert(server_local_try_publish_entity_w(s, w, *hook));
	clin_update_drain();
	copy = dict_entity_get(gstate.entities, actors[1]->fish_entity_id);
	check(copy && *copy && (*copy)->data.arrow.owner_id == UINT32_MAX,
		"retired angler re-publication remains ownerless");
	check(actors[0]->fish_entity_id != actors[1]->fish_entity_id,
		"simultaneous local anglers have distinct hooks");
	teardown(s);
	return harness_result("test_split_fishing_owner", "cast to client");
}
