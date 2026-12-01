/* GUESTWIN (same-day triage, player lockout): Player 2 could not rejoin a
 * world saved while P2 had a chest window open in the Nether, or far from
 * Player 1. guest_private_read restored the saved window through the chest
 * inv_on_create, which needs the chunk of the chest resident; a Join never
 * loads it, so guest_create failed and the Join was refused on every retry.
 *
 * Beta saves no window: EntityPlayer.<init>:39-40 always starts on the
 * personal Container and InventoryPlayer.writeToNBT:177-199 writes only the
 * main and armor slots. Its logout writes the player data FIRST and closes
 * the containers afterwards: ServerConfigurationManager.playerLoggedOut:95
 * (writePlayerData) then :97 removePlayerForLogoff -> World.removePlayer:756
 * setEntityDead -> EntityPlayer.setEntityDead:499-504 -> Container.
 * onCraftGuiClosed:185-190, which drops the cursor at the player as an item
 * of that world. So in Beta the cursor is never in the player record.
 *
 * Split-screen guests are a CaveWii addition, and the guest record already
 * stores both cursors and the 2x2 grid (CaveWiiPrivate). This card keeps to
 * that: an unbindable saved window is closed at the Join, its cursor goes
 * into the guest inventory, and a part that does not fit stays HELD on the
 * personal cursor (2x2 items stay in the grid). Nothing is ever spawned, so
 * every stack has exactly one durable owner (the guest record, or the chest
 * tile entity) at every instant: no save, crash or eviction between two
 * owners can lose or duplicate it. Compared with Beta the player keeps the
 * stack in hand instead of finding it on the floor.
 *
 * One scenario per process (argv[1]). Every one compares the item multiset
 * (inventory + cursors + grid + chests + dropped items) before and after,
 * across an interrupted save and across a reload from disk. */
#include "support/split_residency_fixture.h"

#include "item/items.h"
#include "item/window_container.h"
#include "network/inventory_chest_shared.h"
#include "network/inventory_logic.h"
#include "network/server_local_guest.h"
#include "network/tile_entities_store.h"
#include "network/window_registry.h"

#include <stdio.h>

#define TX 3
#define TY 10
#define TZ 5
#define FX (TX + 1600) /* chunk 100: never loaded by the fixture */

static void observe(const struct client_rpc* call, void* user) {
	(void)call; (void)user;
	clin_drain_discard();
}
static void noop_reply(const struct client_rpc* call, void* user) {
	(void)call; (void)user;
}

static void load(struct server_world* w, int cx, int cz) {
	struct server_chunk* c = NULL;
	for(unsigned n = 0; n < 200 && !c; n++) {
		server_world_begin_update(w);
		(void)server_world_load_chunk(w, cx, cz, &c);
	}
	assert(c);
}

/* Drop the guest body WITHOUT checkpointing, then reopen the archive from
 * disk so the next Join reads the saved record. */
static void crash_guest(struct server_local* s) {
	struct server_player* g = s->guest_actor;
	assert(g);
	g->inventory.reply = noop_reply;
	if(g->active_inventory != &g->inventory) {
		g->active_inventory->reply = noop_reply;
		inventory_destroy_owned(g->active_inventory, g);
	}
	inventory_destroy(&g->inventory, g);
	free(g);
	s->guest_actor = NULL;
	s->guest_owned = false;
	s->guest_generation = 0;
	s->guest_gameplay = false;
	level_archive_discard(&s->level);
	string_t path;
	string_init_set_str(path, split_path);
	assert(level_archive_create(&s->level, path));
	string_clear(path);
}

#define TALLY_IDS 512
struct tally { unsigned n[TALLY_IDS]; };
static void tally_add(struct tally* t, struct item_data it) {
	if(!it.id) return;
	assert(it.id < TALLY_IDS && it.count);
	t->n[it.id] += it.count;
}
/* Every item the session owns for this test: the stored slots of the guest
 * (never the derived crafting output), both cursors, the main + hotbar copy
 * of an open window, the chest rows and every dropped item. */
static struct tally tally_all(struct server_local* s, const int* rows,
							  size_t row_count) {
	struct tally t = {{0}};
	struct server_player* g = s->guest_actor;
	assert(g);
	struct inventory* act = g->active_inventory;
	for(size_t k = INVENTORY_SLOT_CRAFTING; k < INVENTORY_SIZE; k++) {
		/* an open chest window owns the live copy of main + hotbar */
		if(act != &g->inventory && k >= INVENTORY_SLOT_MAIN) continue;
		tally_add(&t, g->inventory.items[k]);
	}
	tally_add(&t, g->inventory.picked_item);
	if(act != &g->inventory) {
		assert(act->logic == &inventory_logic_chest);
		for(size_t k = CHEST_SLOT_MAIN; k < CHEST_SIZE; k++)
			tally_add(&t, act->items[k]);
		tally_add(&t, act->picked_item);
	}
	for(size_t r = 0; r < row_count; r++)
		for(size_t k = 0; k < CHEST_SIZE_STORAGE; k++)
			tally_add(&t, s->chest_items[rows[r]][k]);
	dict_entity_it_t it;
	for(dict_entity_it(it, s->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		const struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM) tally_add(&t, e->data.item.item);
	}
	return t;
}
static void tally_same(const struct tally* x, const struct tally* y) {
	for(unsigned k = 0; k < TALLY_IDS; k++)
		if(x->n[k] != y->n[k]) {
			fprintf(stderr, "item %u: before %u after %u\n", k, x->n[k], y->n[k]);
			assert(!"item multiset changed");
		}
}
static nbt_node* guest_node(struct server_local* s, const char* leaf) {
	char path[96];
	snprintf(path, sizeof(path), ".Data.CaveWiiGuest.%s", leaf);
	nbt_node* n = nbt_find_by_path(s->level.data, path);
	assert(n);
	return n;
}
static void set_window(struct server_local* s, const int32_t w[8]) {
	nbt_node* n = guest_node(s, "CaveWiiWindow");
	assert(n->type == TAG_BYTE_ARRAY && n->payload.tag_byte_array.length == 32);
	for(size_t k = 0; k < 8; k++)
		for(size_t j = 0; j < 4; j++)
			n->payload.tag_byte_array.data[k*4+j]
				= (unsigned char)((uint32_t)w[k] >> (24 - j*8));
	s->level.modified = true; /* a hand edit: the next save must write it */
}
static void record_copy(struct server_local* s, unsigned char priv[75],
						unsigned char win[32]) {
	nbt_node* p = guest_node(s, "CaveWiiPrivate");
	nbt_node* w = guest_node(s, "CaveWiiWindow");
	assert(p->payload.tag_byte_array.length == 75
		   && w->payload.tag_byte_array.length == 32);
	memcpy(priv, p->payload.tag_byte_array.data, 75);
	memcpy(win, w->payload.tag_byte_array.data, 32);
}

enum fill { FILL_SOME, FILL_FULL };

/* A fresh guest opens the near chest holding `cursor` on the window cursor,
 * checkpoints, the world is saved, and the body is lost. Returns the item
 * multiset at the save. */
static struct tally save_with_chest_window(struct server_local* s,
	struct server_world* a, enum fill fill, struct item_data cursor,
	struct item_data personal_cursor, bool grid_full, const int* rows,
	size_t row_count) {
	struct server_rpc_source src;
	assert(server_local_guest_create(s, &src));
	struct server_player* g = s->guest_actor;
	assert(g && g->active_inventory == &g->inventory);
	if(fill == FILL_FULL) {
		for(size_t k = INVENTORY_SLOT_MAIN; k < INVENTORY_SIZE; k++)
			g->inventory.items[k]
				= (struct item_data) {.id = BLOCK_COBBLESTONE, .count = 64};
	} else {
		g->inventory.items[INVENTORY_SLOT_MAIN]
			= (struct item_data) {.id = BLOCK_DIRT, .count = 13};
		g->inventory.items[INVENTORY_SLOT_MAIN + 5]
			= (struct item_data) {.id = ITEM_STICK, .count = 62};
		g->inventory.items[INVENTORY_SLOT_ARMOR]
			= (struct item_data) {.id = ITEM_IRON_HELMET, .count = 1,
								  .durability = 7};
	}
	/* 2x2 grid items: they must stay exactly where they are */
	for(size_t k = 0; k < (grid_full ? INVENTORY_SIZE_CRAFTING : 1); k++)
		g->inventory.items[INVENTORY_SLOT_CRAFTING + k]
			= (struct item_data) {.id = BLOCK_SAND, .count = 2};
	g->inventory.picked_item = personal_cursor;
	assert(server_local_open_inventory_in(s, a, g, &inventory_logic_chest,
		CHEST_SIZE, TX, TY, TZ, WINDOWC_CHEST, WINDOW_TYPE_CHEST));
	assert(g->active_inventory != &g->inventory);
	g->active_inventory->picked_item = cursor;
	struct tally before = tally_all(s, rows, row_count);
	assert(server_local_guest_checkpoint(s));
	assert(level_archive_save(&s->level));
	crash_guest(s);
	return before;
}

/* The exact stored state of a guest with no window: every slot + cursor. */
struct held {
	struct item_data items[INVENTORY_SIZE];
	struct item_data cursor;
};
static struct held held_of(struct server_local* s) {
	struct held h;
	memset(&h, 0, sizeof(h));
	struct server_player* g = s->guest_actor;
	assert(g && g->active_inventory == &g->inventory);
	for(size_t k = INVENTORY_SLOT_CRAFTING; k < INVENTORY_SIZE; k++) {
		h.items[k].id = g->inventory.items[k].id;
		h.items[k].durability = g->inventory.items[k].durability;
		h.items[k].count = g->inventory.items[k].count;
	}
	h.cursor.id = g->inventory.picked_item.id;
	h.cursor.durability = g->inventory.picked_item.durability;
	h.cursor.count = g->inventory.picked_item.count;
	return h;
}
static unsigned item_entities(struct server_local* s) {
	unsigned n = 0;
	dict_entity_it_t it;
	for(dict_entity_it(it, s->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		const struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ITEM) n++;
	}
	return n;
}

/* After a Join that closed the window: nothing was spawned and nothing is
 * pending; then
 *  (1) INTERRUPTED SAVE: the guest record is written (checkpoint, in
 *      memory) but the process dies before level.dat reaches the disk. The
 *      disk still holds the old record with the open window; the next Join
 *      closes it again and lands on the identical state;
 *  (2) RELOAD FROM DISK: checkpoint + level.dat save right after the Join,
 *      body lost, archive reopened from disk, Join: every slot, the cursor
 *      and the grid are exactly as held, and the saved window is zero.
 * No chunk write takes part: the path spawns no entity and never touches the
 * chest tile entity, so there is no guest-record/chunk pair to tear. */
static void survive_saves(struct server_local* s, const struct tally* before,
						  const int* rows, bool in_play_ticks) {
	struct server_rpc_source src;
	struct held first = held_of(s);
	struct tally t = tally_all(s, rows, 2);
	tally_same(before, &t);
	assert(!item_entities(s));
	if(in_play_ticks) {
		/* in play on a resident chunk: still nothing is dropped, ever */
		s->guest_gameplay = true;
		s->guest_actor->finished_loading = true;
		for(unsigned k = 0; k < 5; k++)
			server_local_guest_join_capacity_tick(s);
		struct held again = held_of(s);
		assert(!memcmp(&first, &again, sizeof(first)) && !item_entities(s));
	}
	/* (1) interrupted save */
	assert(server_local_guest_checkpoint(s));
	crash_guest(s); /* level.dat never written: disk has the old record */
	unsigned char priv[75], win[32], zero[32] = {0};
	record_copy(s, priv, win);
	assert(memcmp(win, zero, 32) && "disk record still carries the window");
	assert(server_local_guest_create(s, &src));
	struct held second = held_of(s);
	assert(!memcmp(&first, &second, sizeof(first)));
	t = tally_all(s, rows, 2);
	tally_same(before, &t);
	assert(!item_entities(s));
	/* (2) reload from disk */
	assert(server_local_guest_checkpoint(s));
	assert(level_archive_save(&s->level));
	crash_guest(s);
	record_copy(s, priv, win);
	assert(!memcmp(win, zero, 32) && "the new save carries no window");
	assert(server_local_guest_create(s, &src));
	struct held third = held_of(s);
	assert(!memcmp(&first, &third, sizeof(first)));
	t = tally_all(s, rows, 2);
	tally_same(before, &t);
	assert(!item_entities(s));
}

static void* fail_chest_alloc(size_t size) {
	if(size == sizeof(struct item_data) * CHEST_SIZE) return NULL;
	return malloc(size);
}

int main(int argc, char** argv) {
	assert(argc == 2);
	const char* mode = argv[1];
	assert(clin_init());
	blocks_init();
	items_init();
	struct server_local* s = split_fixture();
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	string_set_str(s->level_name, split_path); /* the session save root */
	struct server_world* a = &s->worlds[0];
	load(a, 0, 0);
	s->player.finished_loading = true;
	clin_test_set_rpc_observer(observe, NULL);

	/* A chest next to the host, and one in a chunk that is never loaded
	 * (its tile row is known, its block is not readable). */
	assert(server_world_set_block_silent(a, TX, TY, TZ,
		(struct block_data) {.type = BLOCK_CHEST}));
	struct te_store sa = server_world_tile_store(a);
	int rows[2];
	rows[0] = te_store_claim(&sa, TE_KIND_CHEST, TX, TY, TZ, NULL);
	rows[1] = te_store_claim(&sa, TE_KIND_CHEST, FX, TY, TZ, NULL);
	assert(rows[0] >= 0 && rows[1] >= 0 && rows[0] != rows[1]);
	memset(s->chest_items[rows[0]], 0, sizeof(s->chest_items[rows[0]]));
	memset(s->chest_items[rows[1]], 0, sizeof(s->chest_items[rows[1]]));
	s->chest_items[rows[0]][0] = (struct item_data) {.id = ITEM_COAL, .count = 33};
	s->chest_items[rows[1]][4] = (struct item_data) {.id = ITEM_COAL, .count = 7};
	assert(!server_world_chunk_resident(a, 100, 0));

	const struct item_data none = {0};
	const struct item_data sticks = {.id = ITEM_STICK, .count = 3};
	const struct item_data gems = {.id = ITEM_DIAMOND, .count = 5};
	const int32_t far_win[8]
		= {WINDOWC_CHEST, WINDOW_TYPE_CHEST, FX, TY, TZ, 0, 0, 0};
	struct server_rpc_source src;
	struct server_player* g;

	if(!strcmp(mode, "adjacent") || !strcmp(mode, "oom")) {
		struct tally before = save_with_chest_window(s, a, FILL_SOME, sticks,
			none, false, rows, 2);
		if(!strcmp(mode, "oom")) {
			/* Out of memory is NOT "container gone": a bindable chest
			 * window is never closed for it. The Join is refused and the
			 * record is byte-identical; the retry restores the window. */
			unsigned char priv[75], win[32], priv2[75], win2[32];
			record_copy(s, priv, win);
			inventory_test_set_alloc_hook(fail_chest_alloc);
			assert(!server_local_guest_create(s, &src) && !s->guest_actor);
			inventory_test_set_alloc_hook(NULL);
			record_copy(s, priv2, win2);
			assert(!memcmp(priv, priv2, 75) && !memcmp(win, win2, 32));
		}
		/* The ordinary restore is unchanged: the window comes back open. */
		assert(server_local_guest_create(s, &src));
		g = s->guest_actor;
		struct inventory* inv = g->active_inventory;
		assert(inv != &g->inventory && inv->logic == &inventory_logic_chest);
		assert(inv->picked_item.id == ITEM_STICK && inv->picked_item.count == 3);
		assert(inv->items[CHEST_SLOT_STORAGE].id == ITEM_COAL
			   && inv->items[CHEST_SLOT_STORAGE].count == 33);
		assert(inv->items[CHEST_SLOT_MAIN + 5].count == 62);
		assert(!g->inventory.picked_item.id);
		assert(g->inventory.items[INVENTORY_SLOT_CRAFTING].id == BLOCK_SAND
			   && g->inventory.items[INVENTORY_SLOT_CRAFTING].count == 2);
		struct tally after = tally_all(s, rows, 2);
		tally_same(&before, &after);
		assert(!item_entities(s));
		printf("PASS %s: bindable chest window restored open, nothing moved\n",
			   mode);
	} else if(!strcmp(mode, "far") || !strcmp(mode, "gone")
			  || !strcmp(mode, "nether")) {
		struct tally before = save_with_chest_window(s, a, FILL_SOME, sticks,
			none, false, rows, 2);
		if(!strcmp(mode, "far")) {
			set_window(s, far_win);
		} else if(!strcmp(mode, "gone")) {
			/* the chest block was destroyed while the guest was away */
			assert(server_world_set_block_silent(a, TX, TY, TZ,
				(struct block_data) {.type = BLOCK_AIR}));
		} else {
			/* the UPGSTRESS fixture record: a Nether guest whose chest
			 * window is 3,0,15,64,2,0,0,0; the host stays in the Overworld */
			const int32_t nether_win[8] = {3, 0, 15, 64, 2, 0, 0, 0};
			set_window(s, nether_win);
			nbt_node* dim = guest_node(s, "Dimension");
			assert(dim->type == TAG_INT && dim->payload.tag_int == 0);
			dim->payload.tag_int = -1;
			s->level.modified = true;
			/* the Nether record must be the one on disk as well */
			assert(level_archive_save(&s->level));
			assert(s->player.dimension == WORLD_DIM_OVERWORLD);
		}
		if(!strcmp(mode, "far"))
			assert(level_archive_save(&s->level)); /* the far record, on disk */
		assert(server_local_guest_create(s, &src)
			   && "a saved open window must never block the Join");
		g = s->guest_actor;
		assert(g && g->active_inventory == &g->inventory);
		struct server_world* gw = server_local_world_of(s, g);
		assert(gw);
		if(!strcmp(mode, "nether"))
			assert(g->dimension == WORLD_DIM_NETHER && gw != a
				   && gw->dimension == WORLD_DIM_NETHER);
		else
			assert(gw == a);
		/* the window cursor went back into the inventory: 62 + 3 sticks */
		assert(!g->inventory.picked_item.id);
		assert(g->inventory.items[INVENTORY_SLOT_MAIN + 5].id == ITEM_STICK
			   && g->inventory.items[INVENTORY_SLOT_MAIN + 5].count == 64);
		assert(g->inventory.items[INVENTORY_SLOT_MAIN].count == 13
			   && g->inventory.items[INVENTORY_SLOT_ARMOR].durability == 7);
		/* the 2x2 grid item stayed in the grid */
		assert(g->inventory.items[INVENTORY_SLOT_CRAFTING].id == BLOCK_SAND
			   && g->inventory.items[INVENTORY_SLOT_CRAFTING].count == 2);
		struct tally after = tally_all(s, rows, 2);
		assert(after.n[ITEM_STICK] == 65 && after.n[ITEM_COAL] == 40
			   && after.n[BLOCK_SAND] == 2);
		survive_saves(s, &before, rows, !strcmp(mode, "far"));
		printf("PASS %s chest window: Join succeeds, window closed, cursor "
			   "in the inventory, grid kept; identical after an interrupted "
			   "save and after a reload from disk\n", mode);
	} else if(!strcmp(mode, "full")) {
		/* No room: the stack stays HELD on the personal cursor. It is never
		 * dropped, in play or not, and it survives every save exactly. */
		struct tally before = save_with_chest_window(s, a, FILL_FULL, gems,
			none, false, rows, 2);
		set_window(s, far_win);
		assert(level_archive_save(&s->level)); /* the far record, on disk */
		assert(server_local_guest_create(s, &src)
			   && "a saved open window must never block the Join");
		g = s->guest_actor;
		assert(g && g->active_inventory == &g->inventory);
		assert(g->inventory.picked_item.id == ITEM_DIAMOND
			   && g->inventory.picked_item.count == 5);
		assert(g->inventory.items[INVENTORY_SLOT_CRAFTING].id == BLOCK_SAND
			   && g->inventory.items[INVENTORY_SLOT_CRAFTING].count == 2);
		assert(!server_local_guest_settled(s)); /* a held cursor, as always */
		survive_saves(s, &before, rows, true);
		g = s->guest_actor;
		assert(g->inventory.picked_item.id == ITEM_DIAMOND
			   && g->inventory.picked_item.count == 5 && !item_entities(s));
		struct tally after = tally_all(s, rows, 2);
		assert(after.n[BLOCK_COBBLESTONE] == 36 * 64 && after.n[ITEM_DIAMOND] == 5
			   && after.n[BLOCK_SAND] == 2);
		puts("PASS full inventory: Join succeeds, the cursor stays held on "
			 "the personal cursor, nothing is ever dropped; identical after "
			 "an interrupted save and after a reload from disk");
	} else if(!strcmp(mode, "noroom")) {
		/* Inventory, personal cursor and 2x2 grid all occupied by other
		 * items: the one case with nowhere to keep the stack. The Join is
		 * still refused losslessly (record byte-identical). */
		(void)save_with_chest_window(s, a, FILL_FULL, gems,
			(struct item_data) {.id = ITEM_COAL, .count = 2}, true, rows, 2);
		set_window(s, far_win);
		unsigned char priv[75], win[32], priv2[75], win2[32];
		record_copy(s, priv, win);
		assert(!server_local_guest_create(s, &src) && !s->guest_actor);
		record_copy(s, priv2, win2);
		assert(!memcmp(priv, priv2, 75) && !memcmp(win, win2, 32));
		assert(s->chest_items[rows[1]][4].count == 7 && !item_entities(s));
		puts("PASS no room anywhere: refused losslessly, record intact");
	} else {
		assert(!"unknown mode");
	}

	clin_test_set_rpc_observer(NULL, NULL);
	clin_drain_discard();
	if(s->guest_actor) crash_guest(s);
	split_destroy(s);
	puts("GUESTWIN restore: all checks passed");
	return 0;
}
