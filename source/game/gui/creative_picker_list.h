/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

#ifndef GUI_CREATIVE_PICKER_LIST_H
#define GUI_CREATIVE_PICKER_LIST_H

#include <stdbool.h>
#include <stddef.h>

#include "../../item/item_types.h"

/* Creative phase-2 item picker LIST (docs/creative_mode.md phase 2) -- the
 * enumeration behind screen_creative_picker.c. NET-NEW addition (creative is
 * the sanctioned 2026-08-25 maintainer exception; Beta 1.7.3 has no creative
 * mode), so there is no decompile to be faithful to -- the design borrows
 * amahpour's creative-inventory IDEAS, re-implemented from scratch:
 * - ONE include-predicate shared by count()/entry() so they can never
 *   disagree (a cell either renders as a real item or is not offered).
 * - "Featured placeables first": a hand-curated build-blocks section leads,
 *   then every remaining registered item follows in ascending id order.
 *
 * Durability variants: the ascending sweep expands ITEM_DYE into its 16
 * Beta damage colors (the dye icon/behaviour is durability-driven, proven by
 * the debug.give kit's lapis/bonemeal entries). Wool stays a single white
 * entry: Beta 1.7.3 colors wool via BLOCK METADATA (dye-on-sheep/crafting),
 * and our block placement does not map item durability onto metadata --
 * offering 16 wool cells would grant stacks that all place white. Colored
 * wool in creative therefore still comes from dyes + crafting, like
 * survival; a meta-aware placement path is a documented follow-up. */

/* Number of entries the picker offers. */
size_t creative_picker_count(void);

/* Entry `index` (featured section first, then the ascending sweep) as a
 * grantable stack: id + durability set, count = the item's max_stack.
 * Returns false when index is out of range. */
bool creative_picker_entry(size_t index, struct item_data* out);

/* UI card 14 (r11-creative-wii-hb2.png): the six icon tabs. A group is a
 * PARTITION of the list above -- every entry is in exactly one group, and a
 * group shows its entries in the list's own order (featured first, then the
 * ascending sweep). No entry is added, removed or re-ordered; the catalogue
 * index of an entry never changes. */
enum creative_group {
	CREATIVE_GROUP_BLOCKS,
	CREATIVE_GROUP_PLANTS,
	CREATIVE_GROUP_REDSTONE,
	CREATIVE_GROUP_TOOLS,
	CREATIVE_GROUP_FOOD,
	CREATIVE_GROUP_MISC,
	CREATIVE_GROUP_COUNT
};
/* The group of an item (by id only: every dye colour is in one group). */
enum creative_group creative_picker_group(const struct item_data* it);
/* "Blocks", "Plants", "Redstone", "Tools", "Food", "Other". */
const char* creative_picker_group_name(enum creative_group group);
/* The item drawn in the group's tab. */
struct item_data creative_picker_group_icon(enum creative_group group);
size_t creative_picker_group_count(enum creative_group group);
/* Up to `cap` consecutive entries of `group` starting at in-group position
 * `first`, in ONE pass over the list: out[k] the grantable stack,
 * index[k] (may be NULL) its catalogue index. Returns how many were
 * written (fewer than cap at the group's end). */
size_t creative_picker_group_page(enum creative_group group, size_t first,
	struct item_data* out, uint16_t* index, size_t cap);

#endif
