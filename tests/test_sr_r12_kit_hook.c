/* ROBOT-R12KIT: the split_recovery robot's one-shot GUEST kit in
 * server_local.c (server_local_sr_r12_kit_arm), on the real server update
 * path with a guest admitted by the real Join (owner-swap harness).
 *
 *   off       -- never armed (debug.sr_r12_kit=0, an unarmed robot, normal
 *                play), and armed-then-disarmed: 40 real updates leave the
 *                guest's inventory completely empty and the host's untouched.
 *   on        -- armed in the rig world (save directory cw_recovery_rig): the
 *                first update with an admitted guest sets EXACTLY the r20
 *                picture's items (SPLIT_RECOVERY_R12_KIT: slots 9..13 and
 *                36..42, hotbar 7 and 8 empty, every other slot empty) in the
 *                server's guest inventory, echoed slot for slot to the guest
 *                CLIENT inventory; the host's inventory is untouched; and it
 *                is one-shot -- an emptied slot, or a wholly emptied
 *                inventory (what a rejoin / reload could look like), is never
 *                refilled.
 *   nonempty  -- armed with a guest that already holds a stack: nothing is
 *                written, the arm is consumed, and emptying the inventory
 *                afterwards still gives nothing.
 *   otherworld -- r2 (Astra blocker): armed while ANY OTHER world is loaded
 *                (the fixture's own directory, and a look-alike name): the
 *                admitted, empty-handed guest gets NOTHING, the pending kit
 *                is cancelled by that first update, and it stays cancelled
 *                even if the rig world's name shows up later.
 * One case per process (the owner-swap admission harness). */
#include "support/owner_swap_harness.h"
#include "block/blocks_data.h"
#include "game/split_recovery_script.h"
#include "item/item_types.h"

static const struct {
	size_t slot;
	uint16_t id;
	uint8_t count;
} kit[] = {
#define KIT_ROW(slot_, id_, count_) {(slot_), (id_), (count_)},
	SPLIT_RECOVERY_R12_KIT(KIT_ROW)
#undef KIT_ROW
};
#define KIT_ROWS (sizeof(kit) / sizeof(kit[0]))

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

static unsigned used_slots(const struct item_data* items) {
	unsigned used = 0;
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		used += items[k].count != 0;
	return used;
}

/* `items` holds exactly the kit: every kit slot exact (durability 0), every
 * other slot empty. */
static bool is_exact_kit(const struct item_data* items) {
	struct item_data want[INVENTORY_SIZE];
	memset(want, 0, sizeof want);
	for(size_t k = 0; k < KIT_ROWS; k++) {
		want[kit[k].slot].id = kit[k].id;
		want[kit[k].slot].count = kit[k].count;
	}
	for(size_t k = 0; k < INVENTORY_SIZE; k++) {
		if(items[k].count != want[k].count)
			return false;
		if(want[k].count
		   && (items[k].id != want[k].id || items[k].durability != 0))
			return false;
	}
	return true;
}

int main(int argc, char** argv) {
	(void)split_populate;
	const char* which = argc > 1 ? argv[1] : "";
	const bool off = !strcmp(which, "off");
	const bool on = !strcmp(which, "on");
	const bool nonempty = !strcmp(which, "nonempty");
	const bool otherworld = !strcmp(which, "otherworld");
	if(!off && !on && !nonempty && !otherworld) {
		fprintf(stderr, "usage: %s off|on|nonempty|otherworld\n", argv[0]);
		return 2;
	}
	harness_init();
	/* The r20 picture itself, pinned (SPLITINV-MATCH; render_r20_fable.py
	 * craft_split bag + HOT): 12 stacks, row 1 = 9..13, hotbar 0..6, hotbar
	 * 7 and 8 empty. */
	check(KIT_ROWS == 12, "kit: 12 stacks");
	{
		static const struct {
			size_t slot;
			uint16_t id;
			uint8_t count;
		} picture[] = {
			{9, BLOCK_LOG, 3}, {10, BLOCK_PLANKS, 8}, {11, ITEM_STICK, 16},
			{12, ITEM_COAL, 4}, {13, BLOCK_STONE, 64},
			{36, BLOCK_STONE, 1}, {37, BLOCK_PLANKS, 12},
			{38, BLOCK_GLASS, 1}, {39, BLOCK_TORCH, 1},
			{40, ITEM_IRON_PICKAXE, 1}, {41, ITEM_BUCKET, 1},
			{42, ITEM_BREAD, 1}};
		check(SPLIT_RECOVERY_R12_KIT_DIRT_SLOT
				  == INVENTORY_SLOT_HOTBAR + SPLIT_RECOVERY_R12_KIT_DIRT_HOTBAR,
			  "kit: the dirt slot is hotbar 7's wire slot");
		bool same = KIT_ROWS == sizeof(picture) / sizeof(picture[0]);
		for(size_t k = 0; same && k < KIT_ROWS; k++)
			same = kit[k].slot == picture[k].slot && kit[k].id == picture[k].id
				&& kit[k].count == picture[k].count;
		check(same, "kit: the r20 picture's slots, ids and counts");
	}
	struct server_local* s = admitted_fixture();
	/* The fixture's world lives in its own test directory: NOT the rig world.
	 * `on` / `nonempty` / `off` rename it to the rig world's directory. */
	char rig_path[160];
	snprintf(rig_path, sizeof rig_path, "%s/%s", split_path,
			 SPLIT_RECOVERY_RIG_WORLD);
	if(!otherworld)
		string_set_str(s->level_name, rig_path);
	if(on || nonempty || otherworld)
		server_local_sr_r12_kit_arm(true);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct item_data host_before[INVENTORY_SIZE];
	memcpy(host_before, h->inventory.items, sizeof host_before);
	check(!used_slots(g->inventory.items),
		  "setup: the admitted guest starts with an empty inventory");
	struct inventory* client_inv = windowc_get_latest(
		gstate.players[1].windows[WINDOWC_INVENTORY]);
	check(client_inv != NULL, "setup: the guest client has its inventory");

	if(off) {
		ticks(s, 20);
		check(!used_slots(g->inventory.items),
			  "off: never armed, 20 real updates give the guest nothing");
		server_local_sr_r12_kit_arm(true);
		server_local_sr_r12_kit_arm(false);
		ticks(s, 20);
		check(!used_slots(g->inventory.items),
			  "off: armed then disarmed, 20 more updates give nothing");
		check(client_inv && !used_slots(client_inv->items),
			  "off: the guest client inventory is empty too");
		check(!memcmp(host_before, h->inventory.items, sizeof host_before),
			  "off: host inventory untouched");
		return harness_result("test_sr_r12_kit_hook", which);
	}

	if(otherworld) {
		ticks(s, 3);
		check(!used_slots(g->inventory.items),
			  "otherworld: armed in a world that is not the rig world, the "
			  "admitted empty-handed guest gets NO kit");
		check(client_inv && !used_slots(client_inv->items),
			  "otherworld: nothing reached the guest client either");
		string_set_str(s->level_name, rig_path);
		ticks(s, 3);
		check(!used_slots(g->inventory.items),
			  "otherworld: the pending kit was CANCELLED by that update -- "
			  "the rig world's name appearing later gives nothing");
		/* look-alike names are not the rig world */
		static const char* const lookalike[] = {
			"saves/cw_recovery_rig2", "saves/my_cw_recovery_rig",
			"cw_recovery_rig/inner", "saves/CW_RECOVERY_RIG", ""};
		for(size_t k = 0; k < sizeof(lookalike) / sizeof(lookalike[0]); k++) {
			string_set_str(s->level_name, lookalike[k]);
			server_local_sr_r12_kit_arm(true);
			ticks(s, 2);
			check(!used_slots(g->inventory.items),
				  "otherworld: a look-alike world name gets no kit");
		}
		/* ... and the exact directory, with a trailing separator, is it */
		string_set_str(s->level_name, "saves\\cw_recovery_rig\\");
		server_local_sr_r12_kit_arm(true);
		ticks(s, 1);
		check(is_exact_kit(g->inventory.items),
			  "otherworld: control -- re-armed in the rig world (backslash "
			  "path, trailing separator) the same guest does get the kit");
		check(!memcmp(host_before, h->inventory.items, sizeof host_before),
			  "otherworld: host inventory untouched");
		return harness_result("test_sr_r12_kit_hook", which);
	}

	if(nonempty) {
		struct item_data held = {.id = BLOCK_DIRT, .count = 2};
		inventory_set_slot(&g->inventory, INVENTORY_SLOT_HOTBAR, held);
		ticks(s, 3);
		check(used_slots(g->inventory.items) == 1
				  && g->inventory.items[INVENTORY_SLOT_HOTBAR].id == BLOCK_DIRT
				  && g->inventory.items[INVENTORY_SLOT_HOTBAR].count == 2,
			  "nonempty: a guest that already holds a stack is left exactly "
			  "as it is");
		inventory_set_slot(&g->inventory, INVENTORY_SLOT_HOTBAR,
						   (struct item_data) {0});
		ticks(s, 3);
		check(!used_slots(g->inventory.items),
			  "nonempty: the arm was consumed -- emptying the inventory "
			  "afterwards still gives nothing");
		check(!memcmp(host_before, h->inventory.items, sizeof host_before),
			  "nonempty: host inventory untouched");
		return harness_result("test_sr_r12_kit_hook", which);
	}

	ticks(s, 1);
	check(is_exact_kit(g->inventory.items),
		  "on: the first update with an admitted guest sets exactly the r20 "
		  "kit in the server's guest inventory (12 stacks, all else empty)");
	check(g->inventory.items[INVENTORY_SLOT_HOTBAR].id == BLOCK_STONE
			  && !g->inventory.items[INVENTORY_SLOT_HOTBAR + 7].count
			  && !g->inventory.items[INVENTORY_SLOT_HOTBAR + 8].count,
		  "on: hotbar 0 holds the picture's stone, hotbar 7 and 8 stay EMPTY");
	{
		/* where the robot's dug dirt goes: a pickup through the guest's own
		 * inventory takes the first empty hotbar slot, 7 (wire 43) */
		struct item_data dirt = {.id = BLOCK_DIRT, .count = 1};
		check(g->inventory.logic->on_collect(&g->inventory, g, &dirt)
				  && g->inventory.items[SPLIT_RECOVERY_R12_KIT_DIRT_SLOT].id
						 == BLOCK_DIRT
				  && g->inventory.items[SPLIT_RECOVERY_R12_KIT_DIRT_SLOT].count
						 == 1,
			  "on: a picked-up dirt lands in hotbar 7 (slot 43)");
		g->inventory.items[SPLIT_RECOVERY_R12_KIT_DIRT_SLOT]
			= (struct item_data) {0};
	}
	check(client_inv && is_exact_kit(client_inv->items),
		  "on: the owner-stamped per-slot echo puts exactly the kit in the "
		  "guest CLIENT inventory");
	check(!memcmp(host_before, h->inventory.items, sizeof host_before),
		  "on: host inventory untouched");
	struct inventory* host_client = windowc_get_latest(
		gstate.players[0].windows[WINDOWC_INVENTORY]);
	check(host_client && used_slots(host_client->items)
			  == used_slots(host_before),
		  "on: no kit slot reached the host client inventory");
	inventory_set_slot(&g->inventory, 13, (struct item_data) {0});
	ticks(s, 2);
	check(!g->inventory.items[13].count,
		  "on: one-shot -- an emptied kit slot is never refilled");
	for(size_t k = 0; k < INVENTORY_SIZE; k++)
		inventory_set_slot(&g->inventory, k, (struct item_data) {0});
	ticks(s, 3);
	check(!used_slots(g->inventory.items),
		  "on: one-shot -- a wholly emptied inventory is never re-kitted");
	return harness_result("test_sr_r12_kit_hook", which);
}
