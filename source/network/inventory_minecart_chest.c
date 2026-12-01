/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Beta ContainerChest.java:8,16,22,27 and Slot.java:26,34 use shared
 * cart/player inventories. Our window mirrors write cargo through after every
 * accepted action and synchronize both viewers; close never replays cargo.
 * Player main/hotbar copies use inventory_chest_player_side_on_destroy.
 * EntityMinecart.java:811-812 permits a live cart within eight blocks only.
 */

#include "../entity/entity.h"
#include "../entity/combat.h"
#include "../entity/entity_minecart.h"
#include "../item/window_container.h"
#include "../network/inventory_logic.h"
#include "client_interface.h"
#include "inventory_achievements.h"
#include "../network/server_local.h"
#include "../network/server_local_state.h" // full server state (split from server_local.h)

static struct entity* find_cart(struct server_local* s, uint32_t entity_id);

static bool inv_pre_action(struct inventory* inv, struct server_player* player, size_t slot, bool right,
						   set_inv_slot_t changes) {
	/* Beta EntityMinecart.canInteractWith:811-812; ContainerChest:32-33.
	 * Recheck at every action, including queued Quick Move, and at tick tail. */
	struct server_local* s = inv->user;
	struct entity* cart = find_cart(s, inv->entity_id);
	struct server_world* world = server_local_world_of(s, player);
	double dx = cart ? player->x - cart->pos[0] : 0;
	/* Server EntityPlayerMP.java:41 uses feet posY; our player.y is eye Y. */
	double dy = cart ? player->y - PLAYER_EYE_HEIGHT - cart->pos[1] : 0;
	double dz = cart ? player->z - cart->pos[2] : 0;
	if(!inv->invalidated && cart
	   && world && world == server_local_entity_world(s, cart)
	   && dx * dx + dy * dy + dz * dz <= 64.0)
		return true;
	inv->invalidated = true;
	return false;
}

static void inv_post_action(struct inventory* inv, struct server_player* player, size_t slot, bool right,
							bool accepted, set_inv_slot_t changes) {
	struct server_local* s = inv->user;
	struct entity* cart = find_cart(s, inv->entity_id);
	if(!accepted || inv->invalidated || !cart) return;
	/* Beta ContainerChest.java:8,16 and Slot.java:26,34 access the cart's
	 * IInventory directly. Commit before the next actor can act, and update
	 * its view too; closing a GUI never commits a stale storage copy. */
	set_inv_slot_push(changes, slot);
	set_inv_slot_push(changes, SPECIAL_SLOT_PICKED_ITEM);
	struct server_player* viewers[] = {&s->player, s->guest_actor};
	set_inv_slot_it_t it;
	for(set_inv_slot_it(it, changes); !set_inv_slot_end_p(it); set_inv_slot_next(it)) {
		size_t changed = *set_inv_slot_ref(it);
		if(changed >= CHEST_SIZE_STORAGE) continue;
		cart->data.minecart.inventory[changed] = inv->items[changed];
		for(size_t k = 0; k < sizeof(viewers) / sizeof(*viewers); k++) {
			struct inventory* peer = viewers[k] ? viewers[k]->active_inventory : NULL;
			if(!peer || peer == inv || peer->invalidated
			   || peer->logic != &inventory_logic_minecart_chest
			   || peer->entity_id != inv->entity_id) continue;
			peer->items[changed] = inv->items[changed];
			server_local_window_reply(peer, &(struct client_rpc){
				.type = CRPC_INVENTORY_SLOT,
				.payload.inventory_slot = {.window = WINDOWC_MINECART_CHEST,
					.slot = (uint8_t)changed, .item = peer->items[changed]},
			});
		}
	}
}

static bool inv_on_collect(struct inventory* inv, struct server_player* player, struct item_data* item) {
	uint8_t priorities[INVENTORY_SIZE_HOTBAR + INVENTORY_SIZE_MAIN];

	for(size_t k = 0; k < INVENTORY_SIZE_HOTBAR; k++)
		priorities[k] = k + CHEST_SLOT_HOTBAR;

	for(size_t k = 0; k < INVENTORY_SIZE_MAIN; k++)
		priorities[k + INVENTORY_SIZE_HOTBAR] = k + CHEST_SLOT_MAIN;

	set_inv_slot_t changes;
	set_inv_slot_init(changes);

	/* Beta RetroMCP EntityItem.java:110-119: save id/count before drain. */
	struct item_data before = *item;
	bool success
		= inventory_collect(inv, item, priorities,
							sizeof(priorities) / sizeof(*priorities), changes);
	server_local_send_inv_changes(changes, inv, WINDOWC_MINECART_CHEST);
	set_inv_slot_clear(changes);

	if(success) inventory_achievement_collected(inv, player, before);
	return success;
}

/* Resolve only a live storage cart; a retained dead dictionary entry
 * cannot authorize a queued action or a new window. */
static struct entity* find_cart(struct server_local* s, uint32_t entity_id) {
	struct entity** pp = dict_entity_get(s->entities, entity_id);
	struct entity* e = pp ? *pp : NULL;
	if(!e || e->type != ENTITY_MINECART || e->delay_destroy == 0
	   || e->data.minecart.minecart_type != 1)
		return NULL;
	return e;
}

static bool inv_on_create(struct inventory* inv, struct server_player* player) {
	struct server_local* s = inv->user;
	struct entity* cart = find_cart(s, inv->entity_id);
	if(!cart)
		return false;

	for(size_t k = 0; k < INVENTORY_SIZE_HOTBAR; k++)
		inv->items[k + CHEST_SLOT_HOTBAR]
			= player->inventory.items[k + INVENTORY_SLOT_HOTBAR];

	for(size_t k = 0; k < INVENTORY_SIZE_MAIN; k++)
		inv->items[k + CHEST_SLOT_MAIN]
			= player->inventory.items[k + INVENTORY_SLOT_MAIN];

	for(size_t k = 0; k < CHEST_SIZE_STORAGE; k++)
		inv->items[k + CHEST_SLOT_STORAGE] = cart->data.minecart.inventory[k];
	/* Beta has one player cursor (InventoryPlayer.itemStack), shared by
	 * containers. Move it into this view so a detached checkpoint can put it
	 * back into the player's private cursor without retaining a cart id. */
	inv->picked_item = player->inventory.picked_item;
	inventory_clear_picked_item(&player->inventory);
	return true;
}

static bool inv_on_close(struct inventory* inv, struct server_player* player) {
	struct server_local* s = inv->user;
	struct item_data picked_item;
	bool has_picked_item = inventory_get_picked_item(inv, &picked_item);
	/* Beta EntityMinecart.java:136-163 already drained cargo on death.
	 * Container.java:154-160 drops only the player's cursor when closing,
	 * whether or not the cart still exists. Keep the sourced transfer for
	 * journaled deaths as on an ordinary close. */
	if(has_picked_item) {
		struct death_drop_provenance source = {
			.kind = DEATH_DROP_OWNER_ACTIVE_CURSOR,
			.window = WINDOWC_MINECART_CHEST,
			.slot = SPECIAL_SLOT_PICKED_ITEM,
			.owner_x = inv->x, .owner_y = inv->y, .owner_z = inv->z,
		};
		if(!server_local_spawn_sourced_item_batch_for(
			   (vec3) {player->x, player->y, player->z}, &picked_item,
			   &source, 1, true, false, s, player))
			return false;
	}

	set_inv_slot_t changes;
	set_inv_slot_init(changes);

	for(size_t k = 0; k < CHEST_SIZE_STORAGE; k++) {
		if(inv->items[k + CHEST_SLOT_STORAGE].id != 0) {
			inventory_clear_slot(inv, k + CHEST_SLOT_STORAGE);
			set_inv_slot_push(changes, k + CHEST_SLOT_STORAGE);
		}
	}

	if(has_picked_item) {
		inventory_clear_picked_item(inv);
		set_inv_slot_push(changes, SPECIAL_SLOT_PICKED_ITEM);
	}

	server_local_send_inv_changes(changes, inv, WINDOWC_MINECART_CHEST);
	set_inv_slot_clear(changes);

	inventory_destroy_owned(inv, player);
	return true;
}

struct inventory_logic inventory_logic_minecart_chest = {
	.pre_action = inv_pre_action,
	.post_action = inv_post_action,
	.on_collect = inv_on_collect,
	.on_create = inv_on_create,
	.on_destroy = inventory_chest_player_side_on_destroy,
	.on_close = inv_on_close,
};
