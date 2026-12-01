/*
	test_inventory_drop -- pins C7's Beta-faithful drop-count math
	(inventory_drop_picked), the core behind clicking OUTSIDE a window to drop the
	held cursor item (Beta Container.slotClick slotId == -999):
	  left  (right=false) -> drop the WHOLE held stack, clear the cursor.
	  right (right=true)  -> drop ONE (splitStack(1)); clear the cursor at 0.
	The thrown spawn + the IR "pointer outside the window" trigger are the
	Wii-adapted UX layer (server_local.c / screen_inventory.c); this pins the
	count math that must stay byte-faithful.

	Links inventory.c; item_get is stubbed (test_item_pickup pattern).
*/

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../source/item/inventory.h"
#include "../source/item/items.h"

static struct item stack64 = {.max_stack = 64};
struct item* item_get(struct item_data* item) {
	(void)item;
	return &stack64;
}

int main(void) {
	struct inventory inv;
	memset(&inv, 0, sizeof(inv));
	struct item_data out;

	// empty cursor -> nothing to drop (no spawn).
	assert(!inventory_drop_picked(&inv, false, &out));
	assert(!inventory_drop_picked(&inv, true, &out));

	// LEFT: drop the whole held stack; cursor cleared.
	inventory_set_picked_item(&inv, (struct item_data) {.id = 4, .count = 10});
	assert(inventory_drop_picked(&inv, false, &out));
	assert(out.id == 4 && out.count == 10);
	assert(!inventory_get_picked_item(&inv, NULL));

	// RIGHT, count > 1: drop ONE, keep the rest on the cursor.
	inventory_set_picked_item(&inv, (struct item_data) {.id = 4, .count = 10});
	assert(inventory_drop_picked(&inv, true, &out));
	assert(out.id == 4 && out.count == 1);
	struct item_data left;
	assert(inventory_get_picked_item(&inv, &left));
	assert(left.id == 4 && left.count == 9);

	// RIGHT, count == 1: drop the last one; cursor cleared.
	inventory_set_picked_item(&inv, (struct item_data) {.id = 7, .count = 1});
	assert(inventory_drop_picked(&inv, true, &out));
	assert(out.id == 7 && out.count == 1);
	assert(!inventory_get_picked_item(&inv, NULL));

	// RIGHT repeatedly empties a stack one at a time, then no-ops.
	inventory_set_picked_item(&inv, (struct item_data) {.id = 4, .count = 3});
	assert(inventory_drop_picked(&inv, true, &out) && out.count == 1);
	assert(inventory_drop_picked(&inv, true, &out) && out.count == 1);
	assert(inventory_drop_picked(&inv, true, &out) && out.count == 1);
	assert(!inventory_get_picked_item(&inv, NULL));
	assert(!inventory_drop_picked(&inv, true, &out));

	// preserves durability on a left drop.
	inventory_set_picked_item(&inv,
							  (struct item_data) {.id = 256, .count = 1,
												  .durability = 42});
	assert(inventory_drop_picked(&inv, false, &out));
	assert(out.id == 256 && out.count == 1 && out.durability == 42);

	/* PR-SAVE-B: an imported Count-0 stack is an ordinary Beta stack now.
	 * Right-click on it takes it WHOLE: Container.java:143-144 asks for
	 * (0 + 1) / 2 = 0 and decrStackSize hands over the whole stack when
	 * stackSize <= the request (InventoryPlayer.java:202-207). Splitting it
	 * would leave a second copy in the slot. */
	{
		struct item_data slots[2] = {{.id = 280, .count = 0}, {0}};
		struct inventory zi;
		memset(&zi, 0, sizeof(zi));
		zi.items = slots;
		zi.capacity = 2;
		set_inv_slot_t changes;
		set_inv_slot_init(changes);
		assert(inventory_action(&zi, NULL, 0, true, changes));
		assert(zi.picked_item.id == 280 && zi.picked_item.count == 0);
		assert(slots[0].id == 0);
		/* Placing it in an empty slot moves it (swap). */
		assert(inventory_action(&zi, NULL, 1, false, changes));
		assert(slots[1].id == 280 && slots[1].count == 0 && zi.picked_item.id == 0);
		/* Right-click placing it into an empty slot moves it whole: placing
		 * "one" would wrap the uint8 cursor to 255 (Beta goes to -1, its
		 * negative-stack exploit, which a uint8 cannot hold). */
		assert(inventory_action(&zi, NULL, 1, false, changes));
		assert(zi.picked_item.id == 280 && zi.picked_item.count == 0);
		assert(inventory_action(&zi, NULL, 0, true, changes));
		assert(slots[0].id == 280 && slots[0].count == 0);
		assert(zi.picked_item.id == 0 && zi.picked_item.count == 0);
		/* Right-click merging a Count-0 cursor onto the same stack moves
		 * nothing and never wraps the cursor. */
		slots[1] = (struct item_data) {.id = 280, .count = 5};
		assert(inventory_action(&zi, NULL, 0, false, changes));
		assert(zi.picked_item.id == 280 && zi.picked_item.count == 0);
		inventory_action(&zi, NULL, 1, true, changes);
		assert(slots[1].count == 5 && zi.picked_item.count == 0);
		set_inv_slot_clear(changes);
	}

	puts("test_inventory_drop: OK");
	return 0;
}
