/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

#include "creative_picker_list.h"

#include "../../block/blocks.h"
#include "../../item/items.h" // direct include (was transitive via blocks.h pre-split)

/* The one include-predicate (see the header): registered AND renderable.
 * Every path below -- featured emit, sweep emit, count -- goes through it. */
/* B48-SMALLBUGS 3: technical blocks are never offered -- only what a Beta
 * 1.7.3 player can hold. Beta registers an ItemBlock for every block id
 * (Block.java:571-573), but for these ids survival only ever hands out the
 * ITEM form (all offered by the sweep): Item.java:47 seeds (crops 59),
 * :75 sign (63/68), :76/:82 doors (64/71), :78/:79 water/lava buckets
 * (8-11), :83 redstone (wire 55), :90 reed (83), :106 cake (92), :107 bed
 * (26), :108 redstoneRepeater (93/94). The rest are drop-substituted or
 * dropless world states: BlockStep.java:48-53 (double slab 43 -> slabs),
 * BlockFarmland.java:90 (60 -> dirt), BlockFurnace.java:16 (lit 62 -> 61),
 * BlockRedstoneOre.java:51 (glowing 74; 73 stays), BlockRedstoneTorch.java:123
 * (unlit 75 -> lit 76), BlockPistonExtension.java:66 / BlockPistonMoving.java:57
 * (34/36: no drop; a hand-placed moving piston has no tile entity), fire 51,
 * portal 90, locked chest 95 (self-despawning). */
static bool picker_technical(int id) {
	switch(id) {
		case BLOCK_WATER_FLOW: case BLOCK_WATER_STILL: case BLOCK_LAVA_FLOW:
		case BLOCK_LAVA_STILL: case BLOCK_BED: case BLOCK_PISTON_HEAD:
		case BLOCK_PISTON_MOVING: case BLOCK_DOUBLE_SLAB: case BLOCK_FIRE:
		case BLOCK_REDSTONE_WIRE: case BLOCK_CROPS: case BLOCK_FARMLAND:
		case BLOCK_FURNACE_LIT: case BLOCK_SIGN_POST: case BLOCK_SIGN:
		case BLOCK_DOOR_WOOD: case BLOCK_DOOR_IRON:
		case 74: /* Beta Block.oreRedstoneGlowing (no enum name here) */
		case BLOCK_REDSTONE_TORCH: case BLOCK_REED: case BLOCK_PORTAL:
		case BLOCK_CAKE: case BLOCK_REDSTONE_REPEATER:
		case BLOCK_REDSTONE_REPEATER_LIT: case BLOCK_LOCKED_CHEST:
		case BLOCK_IRON_CHEST: /* non-Beta fork block (maintainer 2026-12-12) */
			return true;
		default: return false;
	}
}

static bool picker_includes(int id) {
	if(id <= 0 || id >= ITEMS_MAX || picker_technical(id))
		return false;
	return items[id] && items[id]->renderItem;
}

/* Featured placeables-first section (amahpour UX borrow, re-implemented):
 * the blocks/tools a build session actually reaches for, hand-ordered.
 * Unregistered entries are skipped by the predicate at enumeration time, so
 * this table can never offer a dead cell. Durability rides the item-damage
 * field exactly like the debug.give kit (dye colors). */
static const struct item_data featured[] = {
	/* build blocks */
	{.id = BLOCK_STONE}, {.id = BLOCK_COBBLESTONE}, {.id = BLOCK_PLANKS},
	{.id = BLOCK_DIRT}, {.id = BLOCK_SAND}, {.id = BLOCK_GRAVEL},
	{.id = BLOCK_LOG}, {.id = BLOCK_LEAVES}, {.id = BLOCK_GLASS},
	{.id = BLOCK_WOOL}, {.id = BLOCK_BRICKS}, {.id = BLOCK_MOSSY_COBBLE},
	{.id = BLOCK_SANDSTONE}, {.id = BLOCK_OBSIDIAN}, {.id = BLOCK_BOOKSHELF},
	{.id = BLOCK_SLAB}, {.id = BLOCK_WOODEN_STAIRS}, {.id = BLOCK_STONE_STAIRS},
	/* light + utility */
	{.id = BLOCK_TORCH}, {.id = BLOCK_LADDER}, {.id = BLOCK_CHEST},
	{.id = BLOCK_WORKBENCH}, {.id = BLOCK_FURNACE}, {.id = BLOCK_TNT},
	/* redstone kit */
	{.id = ITEM_REDSTONE}, {.id = BLOCK_REDSTONE_TORCH_LIT},
	{.id = BLOCK_LEVER}, {.id = ITEM_REDSTONE_REPEATER},
	{.id = BLOCK_STONE_BUTTON}, {.id = BLOCK_STONE_PRESSURE_PLATE},
	{.id = BLOCK_PISTON_BASE}, {.id = BLOCK_PISTON_STICKY},
	{.id = BLOCK_RAIL}, {.id = BLOCK_POWERED_RAIL},
	{.id = BLOCK_DETECTOR_RAIL}, {.id = ITEM_MINECART},
	/* hands */
	{.id = ITEM_FLINT_STEEL}, {.id = ITEM_BUCKET_WATER},
	{.id = ITEM_BUCKET_LAVA}, {.id = ITEM_DIAMOND_PICKAXE},
	{.id = ITEM_IRON_SWORD}, {.id = ITEM_BOW}, {.id = ITEM_ARROW},
	{.id = ITEM_DYE, .durability = 15}, /* bonemeal */
	{.id = ITEM_DYE, .durability = 4},  /* lapis */
};
#define FEATURED_COUNT (sizeof(featured) / sizeof(featured[0]))

static bool picker_is_featured_entry(int id, uint16_t durability) {
	for(size_t k = 0; k < FEATURED_COUNT; k++)
		if(featured[k].id == id && featured[k].durability == durability)
			return true;
	return false;
}

/* Enumerate every entry in display order, invoking `emit` until it returns
 * false. Featured section (predicate-filtered) first, then the ascending-id
 * sweep expanding all Beta 1.7.3 metadata/damage variants (logs, leaves,
 * saplings, wool, slabs, tallgrass/fern, coal/charcoal, dyes) not already
 * emitted in the featured section. */
static bool picker_visit(bool (*emit)(void* user, const struct item_data* it),
						 void* user) {
	for(size_t k = 0; k < FEATURED_COUNT; k++) {
		if(!picker_includes(featured[k].id))
			continue;
		struct item_data it = featured[k];
		it.count = items[it.id]->max_stack;
		if(!emit(user, &it))
			return false;
	}
	for(int id = 1; id < ITEMS_MAX; id++) {
		if(!picker_includes(id))
			continue;
		int dmg_start = 0, dmg_end = 1;
		switch(id) {
			case BLOCK_LOG:
			case BLOCK_LEAVES:
			case BLOCK_SAPLING:
				dmg_start = 0;
				dmg_end = 3; /* Oak, Spruce, Birch */
				break;
			case BLOCK_WOOL:
			case ITEM_DYE:
				dmg_start = 0;
				dmg_end = 16; /* all 16 Beta 1.7.3 colors */
				break;
			case BLOCK_SLAB:
				dmg_start = 0;
				dmg_end = 4; /* Stone, Sandstone, Wood, Cobblestone */
				break;
			case BLOCK_TALL_GRASS:
				dmg_start = 1;
				dmg_end = 3; /* Tall Grass (1), Fern (2); Dead Bush is id 32 */
				break;
			case ITEM_COAL:
				dmg_start = 0;
				dmg_end = 2; /* Coal (0), Charcoal (1) */
				break;
			default: break;
		}
		for(int dmg = dmg_start; dmg < dmg_end; dmg++) {
			if(picker_is_featured_entry(id, (uint16_t)dmg))
				continue;
			struct item_data it = {.id = (uint16_t)id,
								   .durability = (uint16_t)dmg,
								   .count = items[id]->max_stack};
			if(!emit(user, &it))
				return false;
		}
	}
	return true;
}

struct picker_counter {
	size_t n;
};

static bool picker_count_emit(void* user, const struct item_data* it) {
	(void)it;
	((struct picker_counter*)user)->n++;
	return true;
}

size_t creative_picker_count(void) {
	struct picker_counter c = {0};
	picker_visit(picker_count_emit, &c);
	return c.n;
}

struct picker_finder {
	size_t want;
	size_t seen;
	struct item_data* out;
	bool found;
};

static bool picker_find_emit(void* user, const struct item_data* it) {
	struct picker_finder* f = user;
	if(f->seen++ == f->want) {
		*f->out = *it;
		f->found = true;
		return false;
	}
	return true;
}

bool creative_picker_entry(size_t index, struct item_data* out) {
	struct picker_finder f = {.want = index, .out = out};
	picker_visit(picker_find_emit, &f);
	return f.found;
}

/* ---- UI card 14: the six groups (a partition of the list above) ---------- */
enum creative_group creative_picker_group(const struct item_data* it) {
	int id = it ? it->id : 0;
	switch(id) {
		case BLOCK_SAPLING: case BLOCK_LEAVES: case BLOCK_TALL_GRASS:
		case BLOCK_DEADBUSH: case BLOCK_FLOWER: case BLOCK_ROSE:
		case BLOCK_BROWM_MUSHROOM: case BLOCK_RED_MUSHROOM: case BLOCK_CACTUS:
		case BLOCK_REED: case BLOCK_CROPS: case BLOCK_PUMPKIN:
		case ITEM_SEED: case ITEM_WHEAT: case ITEM_REED:
			return CREATIVE_GROUP_PLANTS;
		case BLOCK_DISPENSER: case BLOCK_NOTEBLOCK: case BLOCK_POWERED_RAIL:
		case BLOCK_DETECTOR_RAIL: case BLOCK_PISTON_STICKY:
		case BLOCK_PISTON_BASE: case BLOCK_REDSTONE_WIRE: case BLOCK_DOOR_WOOD:
		case BLOCK_RAIL: case BLOCK_LEVER: case BLOCK_STONE_PRESSURE_PLATE:
		case BLOCK_DOOR_IRON: case BLOCK_WOOD_PRESSURE_PLATE:
		case BLOCK_REDSTONE_TORCH: case BLOCK_REDSTONE_TORCH_LIT:
		case BLOCK_STONE_BUTTON: case BLOCK_REDSTONE_REPEATER:
		case BLOCK_REDSTONE_REPEATER_LIT: case BLOCK_TRAP_DOOR:
		case ITEM_REDSTONE: case ITEM_REDSTONE_REPEATER: case ITEM_DOOR_WOOD:
		case ITEM_DOOR_IRON: case ITEM_MINECART: case ITEM_MINECART_CHEST:
		case ITEM_MINECART_FURNACE:
			return CREATIVE_GROUP_REDSTONE;
		case ITEM_APPLE: case ITEM_MUSHROOM_STEW: case ITEM_BREAD:
		case ITEM_PORKCHOP: case ITEM_PORKCHOP_COOKED: case ITEM_APPLE_GOLDEN:
		case ITEM_MILK_BUCKET: case ITEM_FISH: case ITEM_FISH_COOKED:
		case ITEM_SUGAR: case ITEM_CAKE: case ITEM_COOKIE: case ITEM_EGG:
			return CREATIVE_GROUP_FOOD;
		case ITEM_FLINT_STEEL: case ITEM_BOW: case ITEM_ARROW:
		case ITEM_BUCKET: case ITEM_BUCKET_WATER: case ITEM_BUCKET_LAVA:
		case ITEM_SADDLE: case ITEM_BOAT: case ITEM_COMPASS:
		case ITEM_FISHING_ROD: case ITEM_CLOCK: case ITEM_MAP:
		case ITEM_SHEARS:
			return CREATIVE_GROUP_TOOLS;
		default: break;
	}
	if(id > 0 && id < 256)
		return CREATIVE_GROUP_BLOCKS;
	/* Beta's tool, sword, hoe and armour id runs (item_types.h). */
	if((id >= ITEM_IRON_SHOVEL && id <= ITEM_IRON_AXE)
	   || (id >= ITEM_IRON_SWORD && id <= ITEM_DIAMOND_AXE)
	   || (id >= ITEM_GOLD_SWORD && id <= ITEM_GOLD_AXE)
	   || (id >= ITEM_WOOD_HOE && id <= ITEM_GOLD_HOE)
	   || (id >= ITEM_LEATHER_HELMET && id <= ITEM_GOLD_BOOTS))
		return CREATIVE_GROUP_TOOLS;
	return CREATIVE_GROUP_MISC;
}

const char* creative_picker_group_name(enum creative_group group) {
	static const char* const names[CREATIVE_GROUP_COUNT]
		= {"Blocks", "Plants", "Redstone", "Tools", "Food", "Other"};
	return (unsigned)group < CREATIVE_GROUP_COUNT ? names[group] : "";
}

struct item_data creative_picker_group_icon(enum creative_group group) {
	static const uint16_t icons[CREATIVE_GROUP_COUNT]
		= {BLOCK_GRASS, BLOCK_ROSE, ITEM_REDSTONE, ITEM_IRON_PICKAXE,
		   ITEM_APPLE, ITEM_BUCKET};
	return (struct item_data) {
		.id = (unsigned)group < CREATIVE_GROUP_COUNT ? icons[group] : 0,
		.count = 1};
}

struct picker_group_walk {
	enum creative_group group;
	size_t first, cap, seen, list_index, written;
	struct item_data* out;
	uint16_t* index;
};

static bool picker_group_emit(void* user, const struct item_data* it) {
	struct picker_group_walk* w = user;
	size_t at = w->list_index++;
	if(creative_picker_group(it) != w->group)
		return true;
	size_t k = w->seen++;
	if(!w->out)
		return true; /* counting */
	if(k < w->first)
		return true;
	w->out[w->written] = *it;
	if(w->index)
		w->index[w->written] = (uint16_t)at;
	return ++w->written < w->cap;
}

size_t creative_picker_group_count(enum creative_group group) {
	struct picker_group_walk w = {.group = group};
	picker_visit(picker_group_emit, &w);
	return w.seen;
}

size_t creative_picker_group_page(enum creative_group group, size_t first,
	struct item_data* out, uint16_t* index, size_t cap) {
	if(!out || !cap)
		return 0;
	struct picker_group_walk w = {.group = group, .first = first, .cap = cap,
		.out = out, .index = index};
	picker_visit(picker_group_emit, &w);
	return w.written;
}
