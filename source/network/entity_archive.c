/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

#include "entity_archive.h"
#include "../item/item_nbt.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../block/blocks_data.h" // BLOCK_SAND / BLOCK_GRAVEL (Tile validation)
#include "../cNBT/list.h"
#include "../entity/combat.h"
#include "../entity/entity_primed_tnt.h"
#include "../entity/monsters_object.h"

#define ARCHIVED_ITEM_AGE_MAX (5 * 60 * 20)
#define ARCHIVED_ENTITY_AGE_MAX (INT32_MAX / 2)
#define ARCHIVED_DIRECTION_TIME_MAX 59
#define ARCHIVED_JUMP_DELAY_MAX 30
#define ARCHIVED_MINECART_SPEED_MAX 100.0f
#define ARCHIVED_ENTITY_CHILD_MAX 128

/* Exact builder footprints keep the transient Wii MEM1 arena proportional to
 * record kind: a block-backed TNT needs far less state than a monster. Every
 * plain tag added to build_entity costs +1 node and +1 wrap in its kind's row
 * (a vector adds 1 + its element count) -- an undercount makes the build fail,
 * which the M4 animal env test's disk round trip would catch. */
static size_t entity_node_count(enum archived_entity_kind kind) {
	switch(kind) {
	case ARCHIVED_ENTITY_ITEM: return 30;
	/* Wolf adds the three exact Beta tags Angry, Sitting and Owner. Weather
	 * slice adds ONE plain tag: "powered" (creeper charged); the saddle slice adds ONE more:
	 * "Saddle" (pig saddled). MERGE NOTE: both slices edited this switch from
	 * different bases -- 63 is minecart-era 62 + saddle's tag; MINECART stays
	 * at the minecart slice's hand-counted 169. Taking either side wholesale
	 * would silently break chunk eviction for the other entity type. */
	/* java-load-1023: +2 for the Beta-named sheep pair (Color, Sheared);
	 * the slime's single "Size" is the other per-species maximum (1). */
	case ARCHIVED_ENTITY_MONSTER: return 65;
	/* minecart-slice budget, hand-counted against build_entity's actual calls
	 * (verify by re-deriving, never by running the builder -- CODESTYLE.md
	 * S4.2): the pre-existing 28 (6 common Entity tags -> 22 nodes + 6 plain
	 * CaveWiiXxx minecart tags) + 4 new plain tags (Type/PushX/PushZ/Fuel: +4)
	 * + the "Items" TAG_LIST worst case (a full 27-slot chest cart): list
	 * header 2 (the list node + its element-type sentinel node) + 27 * (1
	 * compound node + 4 leaf nodes [Slot/id/Count/Damage]) = 2 + 135 = 137.
	 * Total: 28 + 4 + 137 = 169. */
	case ARCHIVED_ENTITY_MINECART: return 171; /* +1: CaveWiiBlastDamage; +1: Air (SAVE-C) */
	case ARCHIVED_ENTITY_ARROW: return 37; /* +1: Air (SAVE-C) */
	/* Egg = the common Entity block + 2 plain tags (owner, age) -- the same
	 * shape as PrimedTnt's Fuse + ExplosionPending pair. The snowball is the
	 * same record with a different id string. */
	/* SAVE-C: +1 each below for the common Air every non-mob kind now writes
	 * (Entity.java:838). */
	case ARCHIVED_ENTITY_EGG: return 25;
	/* C35: +6 plain tags, EntitySnowball.writeEntityToNBT's xTile/yTile/
	 * zTile/inTile/shake/inGround (EntitySnowball.java:236-244). */
	case ARCHIVED_ENTITY_SNOWBALL: return 31;
	case ARCHIVED_ENTITY_FIREBALL: return 25;
	case ARCHIVED_ENTITY_PRIMED_TNT: return 25;
	/* Common block ONLY -- see ARCHIVED_ENTITY_BOAT's comment for why a
	 * boat has zero kind-specific tags (unlike every other kind above). */
	case ARCHIVED_ENTITY_BOAT: return 24; /* +1: CaveWiiBlastDamage; +1: Air (SAVE-C) */
	/* Painting-slice budget, hand-counted against build_entity's actual calls
	 * (re-derived, never run through the builder -- CODESTYLE.md S4.2): the
	 * common Entity block is 22 nodes (re-verified against TWO existing
	 * rows before trusting the method, per the batch-f landing brief -- the
	 * EGG row's declared 24 = 22 + its own 2 plain tags, and the ARROW row's
	 * declared 36 = 22 + its own 14; ARCHIVED_ENTITY_BOAT's own declared 22
	 * with ZERO kind-specific tags directly confirms the common block is
	 * exactly 22 nodes, independent of the egg/arrow cross-check) + 5 plain
	 * painting tags (Dir/Motive/TileX/TileY/TileZ, 1 node each). Total:
	 * 22 + 5 = 27. */
	case ARCHIVED_ENTITY_PAINTING: return 28; /* +1: Air (SAVE-C) */
	/* Batch I: re-derived against TWO existing rows before trusting the
	 * method (the same discipline PAINTING's own comment above documents):
	 * EGG's declared 24 = 22 + its own 2 plain tags, and BOAT's declared 22
	 * = 22 + 0, both confirm the common Entity block is exactly 22 nodes.
	 * FallingSand writes exactly ONE plain tag ("Tile"). Total: 22 + 1 = 23. */
	case ARCHIVED_ENTITY_FALLING_SAND: return 24; /* +1: Air (SAVE-C) */
	default: return 0;
	}
}

static size_t entity_wrap_count(enum archived_entity_kind kind) {
	switch(kind) {
	case ARCHIVED_ENTITY_ITEM: return 32;
	case ARCHIVED_ENTITY_MONSTER: return 66; /* +1: saddle slice's "Saddle" tag; +2: sheep Color/Sheared */
	/* Mirrors entity_node_count's derivation: pre-existing 29 + 4 new plain
	 * tags (Type/PushX/PushZ/Fuel: +4) + "Items" worst case: list header 2
	 * (sentinel wrap + the link wrapping the list into its parent) + 27 * (2
	 * compound wraps [its own kids-sentinel + its link into the Items
	 * sentinel] + 4 leaf wraps) = 2 + 27*6 = 164. Total: 29 + 4 + 164 = 197. */
	case ARCHIVED_ENTITY_MINECART: return 199; /* +1 wrap: CaveWiiBlastDamage; +1: Air (SAVE-C) */
	/* SAVE-C: +1 wrap each for the common Air (Entity.java:838). */
	case ARCHIVED_ENTITY_ARROW: return 38;
	case ARCHIVED_ENTITY_EGG: return 26;
	case ARCHIVED_ENTITY_SNOWBALL: return 32; /* C35: +6 plain tags */
	case ARCHIVED_ENTITY_FIREBALL: return 26;
	case ARCHIVED_ENTITY_PRIMED_TNT: return 26;
	/* Common block ONLY -- matches entity_node_count's 22 above (23 = the
	 * compound's extra wrap; see build_entity's common-prefix recount in
	 * the node-count comment). */
	case ARCHIVED_ENTITY_BOAT: return 25; /* +1 wrap: CaveWiiBlastDamage; +1: Air */
	/* Mirrors entity_node_count's derivation: common Entity block is 23
	 * wraps (EGG's declared 25 = 23 + 2; ARROW's declared 37 = 23 + 14;
	 * BOAT's own declared 23 with zero kind-specific tags directly confirms
	 * it) + 5 plain painting tags (1 wrap each). Total: 23 + 5 = 28. */
	case ARCHIVED_ENTITY_PAINTING: return 29;
	/* Mirrors entity_node_count's derivation: common Entity block is 23 wraps
	 * (EGG's declared 25 = 23 + 2; BOAT's declared 23 = 23 + 0) + 1 plain tag.
	 * Total: 23 + 1 = 24. */
	case ARCHIVED_ENTITY_FALLING_SAND: return 25;
	default: return 0;
	}
}

struct entity_nbt_arena {
	nbt_node* nodes;
	struct nbt_list* wraps;
	size_t nodes_cap, wraps_cap;
	size_t ni, nw;
};

static nbt_node* node_alloc(struct entity_nbt_arena* a) {
	if(a->ni >= a->nodes_cap)
		return NULL;
	nbt_node* n = &a->nodes[a->ni++];
	memset(n, 0, sizeof(*n));
	return n;
}

static struct nbt_list* wrap_alloc(struct entity_nbt_arena* a) {
	if(a->nw >= a->wraps_cap)
		return NULL;
	struct nbt_list* w = &a->wraps[a->nw++];
	memset(w, 0, sizeof(*w));
	INIT_LIST_HEAD(&w->entry);
	return w;
}

static bool link_child(struct entity_nbt_arena* a, struct nbt_list* parent,
					   nbt_node* node) {
	struct nbt_list* w = wrap_alloc(a);
	if(!parent || !node || !w)
		return false;
	w->data = node;
	list_add_tail(&w->entry, &parent->entry);
	return true;
}

static nbt_node* make_num(struct entity_nbt_arena* a, nbt_type type,
						  const char* name, double value) {
	nbt_node* n = node_alloc(a);
	if(!n)
		return NULL;
	n->type = type;
	n->name = (char*)name;
	switch(type) {
	case TAG_BYTE:
		if(!isfinite(value) || trunc(value) != value || value < INT8_MIN
		   || value > UINT8_MAX)
			return NULL;
		if(value > INT8_MAX)
			value -= (double)UINT8_MAX + 1.0;
		n->payload.tag_byte = (int8_t)value;
		break;
	case TAG_SHORT:
		if(!isfinite(value) || trunc(value) != value || value < INT16_MIN
		   || value > UINT16_MAX)
			return NULL;
		if(value > INT16_MAX)
			value -= (double)UINT16_MAX + 1.0;
		n->payload.tag_short = (int16_t)value;
		break;
	case TAG_INT:
		if(!isfinite(value) || trunc(value) != value || value < INT32_MIN
		   || value > INT32_MAX)
			return NULL;
		n->payload.tag_int = (int32_t)value;
		break;
	case TAG_FLOAT:
		n->payload.tag_float = (float)value;
		if(!isfinite(value) || !isfinite(n->payload.tag_float))
			return NULL;
		break;
	case TAG_DOUBLE:
		if(!isfinite(value))
			return NULL;
		n->payload.tag_double = value;
		break;
	default: return NULL;
	}
	return n;
}

static nbt_node* make_u32(struct entity_nbt_arena* a, const char* name,
						  uint32_t value) {
	nbt_node* n = node_alloc(a);
	if(!n)
		return NULL;
	n->type = TAG_LONG;
	n->name = (char*)name;
	n->payload.tag_long = (int64_t)value;
	return n;
}

static nbt_node* make_string(struct entity_nbt_arena* a, const char* name,
							 const char* value) {
	nbt_node* n = node_alloc(a);
	if(!n)
		return NULL;
	n->type = TAG_STRING;
	n->name = (char*)name;
	n->payload.tag_string = (char*)value;
	return n;
}

static bool add_num(struct entity_nbt_arena* a, struct nbt_list* parent,
					nbt_type type, const char* name, double value) {
	return link_child(a, parent, make_num(a, type, name, value));
}

/* java-load-1023: a Beta-NAMED tag that Beta reads with getShort MUST be
 * written as TAG_SHORT -- NBTTagCompound.getShort casts to NBTTagShort, so a
 * TAG_INT throws ClassCastException in Entity.readFromNBT and vanilla drops
 * every entity of that chunk. Beta writes these with a truncating (short) cast
 * [EntityLiving.java:558-561 setShort("HurtTime"/"DeathTime"/"AttackTime",
 * (short)...), Entity.java:756 setShort("Air", (short)this.air),
 * EntityItem.java:99 setShort("Age", (short)this.age)]. Every runtime value
 * this codec stores is already far inside the short range (Age <= 6000,
 * |Air| <= 300, timers <= 20), so the clamp below is a guard, not a value
 * change: an out-of-range runtime value saturates instead of wrapping (Beta
 * would wrap; saturating keeps the sign and order, and add_num would otherwise
 * reject the value and fail the whole chunk's entity archive). Readers accept
 * TAG_INT too (read_int), so pre-fix CaveWii saves keep loading. */
static bool add_short_clamped(struct entity_nbt_arena* a, struct nbt_list* parent,
							  const char* name, int32_t value) {
	if(value < INT16_MIN)
		value = INT16_MIN;
	else if(value > INT16_MAX)
		value = INT16_MAX;
	return add_num(a, parent, TAG_SHORT, name, (double)value);
}

static bool add_u32(struct entity_nbt_arena* a, struct nbt_list* parent,
					const char* name, uint32_t value) {
	return link_child(a, parent, make_u32(a, name, value));
}

static bool add_string(struct entity_nbt_arena* a, struct nbt_list* parent,
					   const char* name, const char* value) {
	return link_child(a, parent, make_string(a, name, value));
}

static bool add_compound(struct entity_nbt_arena* a, struct nbt_list* parent,
						 const char* name, struct nbt_list** kids_out) {
	nbt_node* n = node_alloc(a);
	struct nbt_list* kids = wrap_alloc(a);
	if(!n || !kids)
		return false;
	n->type = TAG_COMPOUND;
	n->name = (char*)name;
	kids->data = NULL;
	n->payload.tag_compound = kids;
	if(!link_child(a, parent, n))
		return false;
	*kids_out = kids;
	return true;
}

static bool add_vector(struct entity_nbt_arena* a, struct nbt_list* parent,
					   const char* name, nbt_type type, const float* values,
					   size_t count) {
	nbt_node* list = node_alloc(a);
	struct nbt_list* sentinel = wrap_alloc(a);
	nbt_node* elem_type = node_alloc(a);
	if(!list || !sentinel || !elem_type)
		return false;
	elem_type->type = type;
	sentinel->data = elem_type;
	list->type = TAG_LIST;
	list->name = (char*)name;
	list->payload.tag_list = sentinel;
	if(!link_child(a, parent, list))
		return false;
	for(size_t i = 0; i < count; i++)
		if(!link_child(a, sentinel, make_num(a, type, NULL, values[i])))
			return false;
	return true;
}

/* save-enc-1030: add_vector's shape for three exact doubles (Beta
 * newDoubleNBTList) -- the same 5 nodes / 4 wraps, so the per-kind budget
 * is unchanged. */
static bool add_vector_d(struct entity_nbt_arena* a, struct nbt_list* parent,
						 const char* name, const double values[3]) {
	nbt_node* list = node_alloc(a);
	struct nbt_list* sentinel = wrap_alloc(a);
	nbt_node* elem_type = node_alloc(a);
	if(!list || !sentinel || !elem_type)
		return false;
	elem_type->type = TAG_DOUBLE;
	sentinel->data = elem_type;
	list->type = TAG_LIST;
	list->name = (char*)name;
	list->payload.tag_list = sentinel;
	if(!link_child(a, parent, list))
		return false;
	for(size_t i = 0; i < 3; i++)
		if(!link_child(a, sentinel, make_num(a, TAG_DOUBLE, NULL, values[i])))
			return false;
	return true;
}

/* The doubles are the exact source of the float fields only while their float
 * images still equal them; a float written after the doubles (a caller that
 * moved the entity through pos/vel) wins and is widened. */
static bool doubles_current(bool has, const double d[3], const float* f) {
	return has && (float)d[0] == f[0] && (float)d[1] == f[1]
		&& (float)d[2] == f[2];
}

static bool add_item(struct entity_nbt_arena* a, struct nbt_list* parent,
					 const char* name, struct item_data item) {
	if(item.nbt_record) {
		nbt_node* raw = node_alloc(a);
		if(!raw || !item_nbt_emit(raw,&item,-1)) return false;
		raw->name = (char*)name;
		return link_child(a,parent,raw);
	}
	struct nbt_list* kids;
	return add_compound(a, parent, name, &kids)
		&& add_num(a, kids, TAG_SHORT, "id", item.id)
		&& add_num(a, kids, TAG_BYTE, "Count", item.count)
		&& add_num(a, kids, TAG_SHORT, "Damage", item.durability);
}

/* Beta EntityMinecart.writeEntityToNBT's "Items" list [740c583]: an unnamed
 * TAG_COMPOUND per OCCUPIED slot (a slot with id==0 is skipped, exactly like
 * Beta's `if (this.cargoItems[var3] != null)`), each carrying "Slot" (the
 * index, TAG_BYTE) plus the item's own id/Count/Damage (add_item's shape,
 * inlined here since add_item's compound is NAMED and a list element must
 * not be). Mirrors add_vector's TAG_LIST-of-scalars shape, but the sentinel's
 * element-type node is TAG_COMPOUND and each element is itself built through
 * add_compound instead of make_num. entity_node_count/entity_wrap_count size
 * the caller's arena for the WORST CASE (every slot occupied) since the
 * budget is fixed per entity KIND, not per instance. */
static bool add_item_list(struct entity_nbt_arena* a, struct nbt_list* parent,
						  const char* name, const struct item_data* items,
						  size_t count, bool legacy_footprint) {
	nbt_node* list = node_alloc(a);
	struct nbt_list* sentinel = wrap_alloc(a);
	nbt_node* elem_type = node_alloc(a);
	if(!list || !sentinel || !elem_type)
		return false;
	elem_type->type = TAG_COMPOUND;
	sentinel->data = elem_type;
	list->type = TAG_LIST;
	list->name = (char*)name;
	list->payload.tag_list = sentinel;
	if(!link_child(a, parent, list))
		return false;
	for(size_t i = 0; i < count; i++) {
		if(items[i].id == 0 || items[i].count == 0)
			continue;
		if(items[i].nbt_record) {
			nbt_node* raw = node_alloc(a);
			if(!raw || !item_nbt_emit(raw,&items[i],(int)i)
			   || !link_child(a,sentinel,raw)) return false;
			continue;
		}
		struct nbt_list* kids;
		if(!add_compound(a, sentinel, NULL, &kids)
		   || !add_num(a, kids, TAG_BYTE, "Slot", (double)i)
		   || !add_num(a, kids, TAG_SHORT, "id", items[i].id)
		   || !add_num(a, kids, TAG_BYTE, "Count", items[i].count)
		   || !add_num(a, kids, TAG_SHORT, "Damage", items[i].durability))
			return false;
	}
	/* save-enc-1030: Beta NBTTagList.writeTagContents writes element type 1
	 * (TAG_BYTE) for an EMPTY list [McBetaCpp/srcorigjava NBTTagList.java:
	 * 25-31]; cNBT dumps an empty list with its sentinel's type, so an empty
	 * cart inventory points the sentinel at TAG_BYTE. The legacy footprint
	 * (pre-save-enc-1030 records, entity_native_deletion_safe only) keeps
	 * the old TAG_COMPOUND. */
	if(!legacy_footprint && list_empty(&sentinel->entry))
		elem_type->type = TAG_BYTE;
	return true;
}

static const char* entity_name(const struct archived_entity* e) {
	switch(e->kind) {
	case ARCHIVED_ENTITY_ITEM: return "Item";
	case ARCHIVED_ENTITY_MINECART: return "Minecart";
	case ARCHIVED_ENTITY_ARROW: return "Arrow";
	case ARCHIVED_ENTITY_EGG: return "Egg";
	case ARCHIVED_ENTITY_SNOWBALL: return "Snowball";
	case ARCHIVED_ENTITY_FIREBALL: return "Fireball";
	case ARCHIVED_ENTITY_PRIMED_TNT: return "PrimedTnt";
	case ARCHIVED_ENTITY_BOAT: return "Boat"; /* Beta's OWN EntityList
		addMapping(EntityBoat.class, "Boat", 41) [740c583] */
	case ARCHIVED_ENTITY_PAINTING: return "Painting";
	case ARCHIVED_ENTITY_FALLING_SAND: return "FallingSand";
	case ARCHIVED_ENTITY_MONSTER:
		switch(e->data.monster.monster_id) {
		case MONSTER_ZOMBIE: return "Zombie";
		case MONSTER_CREEPER: return "Creeper";
		case MONSTER_SKELETON: return "Skeleton";
		case MONSTER_SPIDER: return "Spider";
		case MONSTER_PIG: return "Pig";
		case MONSTER_COW: return "Cow";
		case MONSTER_CHICKEN: return "Chicken";
		case MONSTER_SHEEP: return "Sheep";
		case MONSTER_SQUID: return "Squid";
		case MONSTER_PIG_ZOMBIE: return "PigZombie"; /* Beta EntityList */
		case MONSTER_GHAST: return "Ghast";
		case MONSTER_WOLF: return "Wolf";
		case MONSTER_GIANT: return "Giant"; /* Beta EntityList id 53 */
		default: return "Slime";
		}
	default: return "CaveWiiUnknown";
	}
}

/* save-enc-1030: `legacy_footprint` reproduces the encoding every CaveWii
 * build wrote before save-enc-1030 -- the wolf/pig/pig-zombie/creeper tags on
 * EVERY monster (the old "fixed builder footprint") and TAG_COMPOUND as the
 * element type of an empty cart "Items" list. It exists only so
 * entity_native_deletion_safe can still byte-prove a record written by those
 * builds; nothing is ever saved with it. */
static bool build_entity(struct entity_nbt_arena* a, struct nbt_list* list,
						 const struct archived_entity* e,
						 bool legacy_footprint) {
	struct nbt_list* kids;
	if(!add_compound(a, list, NULL, &kids)
	   || !add_string(a, kids, "id", entity_name(e))
	   || !add_num(a, kids, TAG_INT, "CaveWiiType", e->kind)
	   || !add_u32(a, kids, "CaveWiiRuntimeId", e->source_id)
	   || !(doubles_current(e->has_pos_d, e->pos_d, e->pos)
			? add_vector_d(a, kids, "Pos", e->pos_d)
			: add_vector(a, kids, "Pos", TAG_DOUBLE, e->pos, 3))
	   || !(doubles_current(e->has_vel_d, e->vel_d, e->vel)
			? add_vector_d(a, kids, "Motion", e->vel_d)
			: add_vector(a, kids, "Motion", TAG_DOUBLE, e->vel, 3))
	   || !add_vector(a, kids, "Rotation", TAG_FLOAT, e->orient, 2)
	   || !add_num(a, kids, TAG_FLOAT, "FallDistance", e->fall_distance)
	   || !add_num(a, kids, TAG_BYTE, "OnGround", e->on_ground ? 1 : 0)
	   /* FH-18: [740c583 Entity.writeToNBT]: var1.setShort("Fire",
	    * (short)this.fire) -- the real signed counter, not a derived bool. */
	   || !add_num(a, kids, TAG_SHORT, "Fire", e->fire)
	   /* SAVE-C: Entity.writeToNBT writes Air for EVERY entity
	    * (Entity.java:837-838). Items and mobs write it below in their own
	    * historical position; every other kind now writes it here. Records
	    * saved before this without Air stay deletion-provable (the strip_air
	    * variant in entity_native_deletion_safe). */
	   || (e->kind != ARCHIVED_ENTITY_ITEM && e->kind != ARCHIVED_ENTITY_MONSTER
		   && !add_num(a, kids, TAG_SHORT, "Air", e->air))
	   || !add_num(a, kids, TAG_SHORT, "Health", e->health))
		return false;

	switch(e->kind) {
	case ARCHIVED_ENTITY_ITEM:
		return add_num(a, kids, TAG_SHORT, "Air", e->air)
			&& add_short_clamped(a, kids, "Age", e->data.item.age)
			&& add_u32(a, kids, "CaveWiiDeathTransaction",
					   e->data.item.death_transaction)
			&& add_num(a, kids, TAG_SHORT, "CaveWiiDeathSequence",
					   e->data.item.death_sequence)
			&& add_item(a, kids, "Item", e->data.item.item);
	case ARCHIVED_ENTITY_MONSTER: {
		const struct archived_monster_state* m = &e->data.monster;
		/* save-enc-1030: each Beta-named class tag is written only by its own
		 * class, exactly as Beta [McBetaCpp/srcorigjava]:
		 *   EntityWolf.writeEntityToNBT :56-68   Angry, Sitting (bool), Owner
		 *     (string, "" when there is no owner) -- every wolf;
		 *   EntityPig.writeEntityToNBT :28-32    Saddle (bool) -- every pig;
		 *   EntityPigZombie.writeEntityToNBT :43-47  Anger (short) -- every
		 *     pig zombie;
		 *   EntityCreeper.writeEntityToNBT :29-36  powered (bool) ONLY when
		 *     dataWatcher byte 17 == 1, i.e. only a charged creeper.
		 * They used to be written on every monster to keep a "fixed builder
		 * footprint"; the node budget is a per-kind MAXIMUM, so writing fewer
		 * stays inside it. parse_entity reads each absent tag as its default
		 * (false / "" / 0), the values the other classes carried anyway. */
		bool wolf = legacy_footprint || m->monster_id == MONSTER_WOLF;
		bool pig = legacy_footprint || m->monster_id == MONSTER_PIG;
		bool pig_zombie
			= legacy_footprint || m->monster_id == MONSTER_PIG_ZOMBIE;
		bool powered = legacy_footprint
			|| (m->monster_id == MONSTER_CREEPER && m->charged);
		return add_num(a, kids, TAG_INT, "CaveWiiMonsterId", m->monster_id)
			&& (!wolf
				|| (add_num(a, kids, TAG_BYTE, "Angry", m->wolf_angry ? 1 : 0)
					&& add_num(a, kids, TAG_BYTE, "Sitting",
							   m->wolf_sitting ? 1 : 0)
					&& add_string(a, kids, "Owner", m->wolf_owner)))
			&& add_num(a, kids, TAG_BYTE, "CaveWiiFleeceColor",
						   m->fleece_color)
			/* Beta EntitySheep NBT tag is "Sheared" (with "Color"); the CaveWii-
			 * prefixed name keeps this archive's namespace convention while the
			 * absent->false read migrates every pre-shearing save. */
			&& add_num(a, kids, TAG_BYTE, "CaveWiiSheared",
						   m->sheared ? 1 : 0)
			/* java-load-1023: Beta's OWN sheep tags, sheep only, exactly as
			 * EntitySheep.writeEntityToNBT [EntitySheep.java:57-58]:
			 * setBoolean("Sheared", ...) (a TAG_BYTE) and setByte("Color",
			 * (byte)getFleeceColor()). Without them vanilla's getByte/getBoolean
			 * default to 0 and every CaveWii sheep loads white and woolly. The
			 * CaveWii-prefixed copies above stay (same values): the reader
			 * still falls back to them for pre-fix saves, and fixtures read
			 * them. parse_entity reads the Beta pair first. */
			&& (m->monster_id != MONSTER_SHEEP
				|| (add_num(a, kids, TAG_BYTE, "Sheared", m->sheared ? 1 : 0)
					&& add_num(a, kids, TAG_BYTE, "Color", m->fleece_color)))
			/* java-load-1023: Beta's OWN slime tag [EntitySlime.java:35]:
			 * setInteger("Size", getSlimeSize() - 1). CaveWii encodes the size
			 * in the monster id (1/2/4 -> SMALL/MEDIUM/BIG), so Size is 0/1/3.
			 * Absent, vanilla's getInteger default 0 makes every slime size 1. */
			&& (!monster_is_slime(m->monster_id)
				|| add_num(a, kids, TAG_INT, "Size",
						   slime_beta_size(m->monster_id) - 1))
			/* Beta's OWN tag name: EntityPig.writeEntityToNBT writes
			 * `setBoolean("Saddle", getSaddled())` [740c583] -- unlike Sheared
			 * this field has no CaveWii-only sibling packed into the same
			 * compound, so it uses Beta's literal tag. Pigs only
			 * (save-enc-1030); absent = 0 migrates old saves unsaddled. The
			 * rider relationship is deliberately NOT written here -- Beta
			 * persists no riding relationship for any entity (confirmed by
			 * the minecart slice), so a reload always comes back unridden via
			 * entity_monster()'s constructor default. */
			&& (!pig
				|| add_num(a, kids, TAG_BYTE, "Saddle", m->saddled ? 1 : 0))
			&& add_num(a, kids, TAG_INT, "CaveWiiEggTimer", m->egg_timer)
			/* Beta's OWN tag name: EntityPigZombie writes "Anger" (a short).
			 * Pig zombies only (save-enc-1030); absent = 0 migrates old saves
			 * calm. */
			&& (!pig_zombie
				|| add_num(a, kids, TAG_SHORT, "Anger", m->anger))
			/* Beta's OWN tag name: EntityCreeper writes "powered" (a bool) ONLY
			 * when true [740c583: EntityCreeper.writeEntityToNBT]. Charged
			 * creepers only (save-enc-1030); absent = 0 loads uncharged. */
			&& (!powered
				|| add_num(a, kids, TAG_BYTE, "powered", m->charged ? 1 : 0))
			&& add_num(a, kids, TAG_INT, "CaveWiiAiState", m->ai_state)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiAiTimer", m->ai_timer)
			&& add_vector(a, kids, "CaveWiiDirection", TAG_FLOAT,
						  m->direction, 2)
			&& add_num(a, kids, TAG_INT, "CaveWiiDirectionTime", m->direction_time)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiBodyYaw", m->body_yaw)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiHeadYaw", m->head_yaw)
			&& add_num(a, kids, TAG_INT, "CaveWiiFuse", m->fuse)
			&& add_short_clamped(a, kids, "AttackTime", m->attack_time)
			&& add_num(a, kids, TAG_INT, "CaveWiiAttackWindup", m->attack_windup)
			&& add_num(a, kids, TAG_INT, "CaveWiiFireTime", m->fire_time)
			&& add_short_clamped(a, kids, "HurtTime", m->hurt_time)
			&& add_num(a, kids, TAG_INT, "CaveWiiKnockbackTime", m->knockback_time)
			&& add_num(a, kids, TAG_INT, "CaveWiiAggroTime", m->aggro_time)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiLimbSwing", m->limb_swing)
			&& add_short_clamped(a, kids, "Air", m->air)
			&& add_num(a, kids, TAG_INT, "CaveWiiEntityAge", m->entity_age)
			&& add_short_clamped(a, kids, "DeathTime", m->death_time)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiDeathLootDropped",
						   m->death_loot_dropped ? 1 : 0)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiSkeletonArrow",
						   m->hit_by_skeleton_arrow ? 1 : 0)
			&& add_num(a, kids, TAG_INT, "CaveWiiJumpDelay", m->jump_delay)
			&& add_vector(a, kids, "CaveWiiSwimVec", TAG_FLOAT, m->swim_vec, 3)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiSwimSpeed", m->swim_speed)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiSquidPhase", m->squid_phase)
			&& add_num(a, kids, TAG_FLOAT, "CaveWiiSquidPhaseVel",
						   m->squid_phase_vel);
	}
	case ARCHIVED_ENTITY_MINECART:
		return add_num(a, kids, TAG_FLOAT, "CaveWiiSpeed", e->data.minecart.speed)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiHeadingX", e->data.minecart.hx)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiHeadingZ", e->data.minecart.hz)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiLastRail",
						   e->data.minecart.last_meta)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiOccupied",
						   e->data.minecart.occupied ? 1 : 0)
			&& add_u32(a, kids, "CaveWiiOccupantId",
					   e->data.minecart.occupant_source_id)
			/* Beta's own tag name + type: setInteger("Type", minecartType).
			 * [740c583: EntityMinecart.writeEntityToNBT] */
			&& add_num(a, kids, TAG_INT, "Type", e->data.minecart.minecart_type)
			/* Beta's own tag names + type: setDouble("PushX"/"PushZ", ...).
			 * Our runtime field is float (CODESTYLE.md S2.4); widen on write,
			 * narrow on read (read_float already accepts TAG_DOUBLE). */
			&& add_num(a, kids, TAG_DOUBLE, "PushX",
						   (double)e->data.minecart.push_x)
			&& add_num(a, kids, TAG_DOUBLE, "PushZ",
						   (double)e->data.minecart.push_z)
			/* Beta's own tag name + type: setShort("Fuel", (short)this.fuel).
			 * Beta's runtime `fuel` is an uncapped int (coal is +1200 with no
			 * upper bound -- see MINECART_SLICE_NOTES.md), so Beta's own save
			 * path silently narrows it with a C-style truncating cast. Replicate
			 * that EXACT narrowing ourselves via (int16_t) before handing it to
			 * add_num -- add_num's TAG_SHORT case only accepts
			 * [INT16_MIN, UINT16_MAX] and returns NULL (aborting the WHOLE
			 * chunk's entity archive) outside that, so feeding it a raw
			 * arbitrarily-large int32 fuel value would turn one overfed furnace
			 * cart into a silent save failure for every entity in the chunk --
			 * exactly the undercount-shaped landmine this slice was warned
			 * about, just on value range instead of node/wrap count. */
			&& add_num(a, kids, TAG_SHORT, "Fuel",
						   (double)(int16_t)e->data.minecart.fuel)
			/* Beta's own tag name: "Items" (740c583, chest-cart cargoItems).
			 * Written for every minecart kind (all-empty for type 0/2), the
			 * same fixed-footprint convention entity_node_count's comment
			 * documents. */
			/* CaveWii-only: the explosion break latch (entity_archive.h),
			 * written ONLY inside the break window so an ordinary record
			 * carries no non-Beta tag (the node budget counts it as a max). */
			&& (e->data.minecart.blast_damage <= 40
				|| add_num(a, kids, TAG_SHORT, "CaveWiiBlastDamage",
						   (double)e->data.minecart.blast_damage))
			&& add_item_list(a, kids, "Items", e->data.minecart.inventory,
							 sizeof(e->data.minecart.inventory)
								 / sizeof(e->data.minecart.inventory[0]),
							 legacy_footprint);
	case ARCHIVED_ENTITY_ARROW:
		/* Intentional save-durability deviation: Beta does not serialize
		 * shootingEntity or ticksInAir. CaveWii persists both the owner relation
		 * and flight age so a chunk unload/reload cannot silently discard kill
		 * attribution or restart the five-tick owner-collision grace window. The
		 * live collision/damage rules remain Beta-faithful. */
		return add_u32(a, kids, "CaveWiiOwnerId",
					   e->data.arrow.owner_source_id)
			&& add_num(a, kids, TAG_INT, "CaveWiiAge", e->data.arrow.age)
			&& add_num(a, kids, TAG_SHORT, "CaveWiiItemId", e->data.arrow.item_id)
			&& add_num(a, kids, TAG_SHORT, "CaveWiiDamage", e->data.arrow.damage)
			/* ci-1101/41 item 12: Beta's own names + types
			 * (EntityArrow.writeEntityToNBT, EntityArrow.java:241,243:
			 * setByte("shake"), setBoolean("player")). They take the slots
			 * of the pre-fix CaveWiiFromPlayer (byte) / CaveWiiShakeTicks
			 * (int) tags, so an old record is this encoding with two renamed
			 * tags (arrow_legacy_shape) and the node budget is unchanged. */
			&& add_num(a, kids, TAG_BYTE, "player",
						   e->data.arrow.from_player ? 1 : 0)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiFromSkeleton",
						   e->data.arrow.from_skeleton ? 1 : 0)
			&& add_num(a, kids, TAG_BYTE, "inGround",
						   e->data.arrow.in_ground ? 1 : 0)
			&& add_num(a, kids, TAG_INT, "CaveWiiStuckTicks",
						   e->data.arrow.stuck_ticks)
			&& add_num(a, kids, TAG_BYTE, "shake",
						   e->data.arrow.shake_ticks)
			&& add_num(a, kids, TAG_SHORT, "xTile", e->data.arrow.stuck_block_x)
			&& add_num(a, kids, TAG_SHORT, "yTile", e->data.arrow.stuck_block_y)
			&& add_num(a, kids, TAG_SHORT, "zTile", e->data.arrow.stuck_block_z)
			&& add_num(a, kids, TAG_BYTE, "inTile", e->data.arrow.stuck_block_type)
			&& add_num(a, kids, TAG_BYTE, "inData", e->data.arrow.stuck_block_meta);
	case ARCHIVED_ENTITY_EGG:
	case ARCHIVED_ENTITY_SNOWBALL:
	case ARCHIVED_ENTITY_FIREBALL:
		/* The arrow's owner/age pair minus every arrow-specific field (the egg
		 * has no stick/pickup/damage/shooter-class state). Persisting keeps a
		 * mid-flight egg through an unload/reload boundary, chick roll intact.
		 * The snowball is the identical record under id "Snowball". */
		return add_u32(a, kids, "CaveWiiOwnerId",
					   e->data.egg.owner_source_id)
			&& add_num(a, kids, TAG_INT, "CaveWiiAge", e->data.egg.age)
			/* C35: Beta's own snowball tags (EntitySnowball.java:236-244),
			 * carried by the runtime since r2 (a loaded Beta record may be
			 * stuck or shaking, :124-150). Egg and Fireball keep
			 * their record: Beta's EntityList never names them
			 * (EntityList.java:130-153), so Beta neither writes nor loads
			 * one and there is no Beta shape to follow. */
			&& (e->kind != ARCHIVED_ENTITY_SNOWBALL
				|| (add_num(a, kids, TAG_SHORT, "xTile", e->data.egg.x_tile)
					&& add_num(a, kids, TAG_SHORT, "yTile", e->data.egg.y_tile)
					&& add_num(a, kids, TAG_SHORT, "zTile", e->data.egg.z_tile)
					&& add_num(a, kids, TAG_BYTE, "inTile", e->data.egg.in_tile)
					&& add_num(a, kids, TAG_BYTE, "shake", e->data.egg.shake)
					&& add_num(a, kids, TAG_BYTE, "inGround",
							   e->data.egg.in_ground ? 1 : 0)));
	case ARCHIVED_ENTITY_PRIMED_TNT:
		/* Fuse is Beta's field. The CaveWii bit distinguishes the normal live
		 * fuse-zero interval from a final step already rejected by the Wii cap;
		 * CaveWiiBlockX/Y/Z remain migration-only legacy fields. */
		return add_num(a, kids, TAG_BYTE, "Fuse",
					   e->data.primed_tnt.fuse)
			&& add_num(a, kids, TAG_BYTE, "CaveWiiExplosionPending",
					   e->data.primed_tnt.explosion_pending ? 1 : 0);
	case ARCHIVED_ENTITY_BOAT:
		/* The ONE CaveWii-only tag (the explosion break latch, see
		 * archived_boat_state); shake/rock-direction/occupancy still reset to
		 * constructor defaults on reload as Beta's empty writeEntityToNBT. */
		return e->data.boat.blast_damage <= 40
			|| add_num(a, kids, TAG_SHORT, "CaveWiiBlastDamage",
					   (double)e->data.boat.blast_damage);
	case ARCHIVED_ENTITY_PAINTING:
		/* Beta's OWN tag names [740c583: EntityPainting.writeEntityToNBT] --
		 * note Beta does NOT call super.writeEntityToNBT for this entity, so
		 * the common Pos/Motion/etc. block above (always written by this
		 * framework) is a CaveWii superset, not a Beta tag. */
		return add_num(a, kids, TAG_BYTE, "Dir", e->data.painting.direction)
			&& add_string(a, kids, "Motive", e->data.painting.art_name)
			&& add_num(a, kids, TAG_INT, "TileX", e->data.painting.tile_x)
			&& add_num(a, kids, TAG_INT, "TileY", e->data.painting.tile_y)
			&& add_num(a, kids, TAG_INT, "TileZ", e->data.painting.tile_z);
	case ARCHIVED_ENTITY_FALLING_SAND:
		/* Beta's OWN tag: `setByte("Tile", (byte)this.blockID)`. [740c583
		 * EntityFallingSand.writeEntityToNBT] */
		return add_num(a, kids, TAG_BYTE, "Tile",
					   e->data.falling_sand.block_id);
	default: return false;
	}
}

static struct nbt_list* chunk_entities_build_ex(
	const struct chunk_entities* entities, void** arena_out,
	bool legacy_footprint) {
	if(!arena_out)
		return NULL;
	*arena_out = NULL;
	if(!entities || entities->count == 0)
		return NULL;
	if(!entities->entities
	   || entities->count > CHUNK_ENTITY_ARCHIVE_WRITE_MAX)
		return NULL;

	size_t nodes_cap = 1;
	size_t wraps_cap = 1;
	for(size_t i = 0; i < entities->count; i++) {
		size_t nodes = entity_node_count(entities->entities[i].kind);
		size_t wraps = entity_wrap_count(entities->entities[i].kind);
		if(nodes == 0 || wraps == 0
		   || nodes_cap > SIZE_MAX - nodes
		   || wraps_cap > SIZE_MAX - wraps)
			return NULL;
		nodes_cap += nodes;
		wraps_cap += wraps;
	}
	if(nodes_cap > (SIZE_MAX - sizeof(struct entity_nbt_arena))
				   / sizeof(nbt_node))
		return NULL;
	size_t bytes = sizeof(struct entity_nbt_arena)
		+ nodes_cap * sizeof(nbt_node);
	if(wraps_cap > (SIZE_MAX - bytes) / sizeof(struct nbt_list))
		return NULL;
	bytes += wraps_cap * sizeof(struct nbt_list);
	char* block = calloc(1, bytes);
	if(!block)
		return NULL;
	struct entity_nbt_arena* a = (struct entity_nbt_arena*)block;
	a->nodes = (nbt_node*)(block + sizeof(*a));
	a->wraps = (struct nbt_list*)((char*)a->nodes
									 + nodes_cap * sizeof(nbt_node));
	a->nodes_cap = nodes_cap;
	a->wraps_cap = wraps_cap;

	nbt_node* compound_type = node_alloc(a);
	struct nbt_list* sentinel = wrap_alloc(a);
	if(!compound_type || !sentinel)
		goto fail;
	compound_type->type = TAG_COMPOUND;
	sentinel->data = compound_type;

	for(size_t i = 0; i < entities->count; i++)
		if(!build_entity(a, sentinel, &entities->entities[i], legacy_footprint))
			goto fail;

	*arena_out = block;
	return sentinel;

fail:
	chunk_entities_build_free(block);
	return NULL;
}

struct nbt_list* chunk_entities_build(const struct chunk_entities* entities,
									 void** arena_out) {
	return chunk_entities_build_ex(entities, arena_out, false);
}

void chunk_entities_build_free(void* arena) {
	struct entity_nbt_arena* a = arena;
	if(a) for(size_t k=0;k<a->ni;k++)
		if(a->nodes[k].type == TAG_RAW_COMPOUND)
			free(a->nodes[k].payload.tag_byte_array.data);
	free(arena);
}

static const nbt_node* find_child(const nbt_node* comp, const char* name) {
	if(!comp || comp->type != TAG_COMPOUND || !comp->payload.tag_compound)
		return NULL;
	struct list_head* pos;
	list_for_each(pos, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(pos, struct nbt_list, entry)->data;
		if(n && n->name && strcmp(n->name, name) == 0)
			return n;
	}
	return NULL;
}

static bool read_int(const nbt_node* comp, const char* name, int32_t* out) {
	const nbt_node* n = find_child(comp, name);
	if(!n)
		return false;
	switch(n->type) {
	case TAG_BYTE: *out = n->payload.tag_byte; return true;
	case TAG_SHORT: *out = n->payload.tag_short; return true;
	case TAG_INT: *out = n->payload.tag_int; return true;
	default: return false;
	}
}

static bool read_int_range(const nbt_node* comp, const char* name,
						   int32_t min_value, int32_t max_value,
						   int32_t* out) {
	int32_t value;
	if(!read_int(comp, name, &value) || value < min_value || value > max_value)
		return false;
	*out = value;
	return true;
}

static bool read_u8(const nbt_node* comp, const char* name, uint8_t* out) {
	const nbt_node* n = find_child(comp, name);
	if(!n)
		return false;
	if(n->type == TAG_BYTE) {
		*out = (uint8_t)n->payload.tag_byte;
		return true;
	}
	if(n->type == TAG_SHORT && n->payload.tag_short >= 0
	   && n->payload.tag_short <= UINT8_MAX) {
		*out = (uint8_t)n->payload.tag_short;
		return true;
	}
	if(n->type == TAG_INT && n->payload.tag_int >= 0
	   && n->payload.tag_int <= UINT8_MAX) {
		*out = (uint8_t)n->payload.tag_int;
		return true;
	}
	return false;
}

static bool read_u16(const nbt_node* comp, const char* name, uint16_t* out) {
	const nbt_node* n = find_child(comp, name);
	if(!n)
		return false;
	if(n->type == TAG_SHORT) {
		*out = (uint16_t)n->payload.tag_short;
		return true;
	}
	if(n->type == TAG_INT && n->payload.tag_int >= 0
	   && n->payload.tag_int <= UINT16_MAX) {
		*out = (uint16_t)n->payload.tag_int;
		return true;
	}
	return false;
}

static bool read_u32(const nbt_node* comp, const char* name, uint32_t* out) {
	const nbt_node* n = find_child(comp, name);
	if(!n)
		return false;
	if(n->type == TAG_LONG && n->payload.tag_long >= 0
	   && (uint64_t)n->payload.tag_long <= UINT32_MAX) {
		*out = (uint32_t)n->payload.tag_long;
		return true;
	}
	if(n->type == TAG_INT) {
		/* Legacy archives used TAG_INT. Preserve its 32-bit payload, including
		 * the UINT32_MAX orphan-reference sentinel written as -1. */
		*out = (uint32_t)n->payload.tag_int;
		return true;
	}
	return false;
}

static bool read_float(const nbt_node* comp, const char* name, float* out) {
	const nbt_node* n = find_child(comp, name);
	if(!n)
		return false;
	float value;
	if(n->type == TAG_FLOAT)
		value = n->payload.tag_float;
	else if(n->type == TAG_DOUBLE)
		value = (float)n->payload.tag_double;
	else
		return false;
	if(!isfinite(value))
		return false;
	*out = value;
	return true;
}

/* C40 (BetaFat): Beta reads FallDistance as any float (Entity.java:868
 * getFloat, no range) and writes it back (:836). A boat bobbing on water or a
 * pig zombie floating in a lava sea never lands, so Entity.updateFallState
 * (:534-547) keeps adding to it: a real 1.7.3 server world holds 15,870 on a
 * Boat and 220,377 on a PigZombie. The old 4096 cap left such rows opaque.
 * The cap is now the largest float below 2^31: the runtime carries the float
 * unchanged and its landing damage (int)ceilf(f - 3) (combat.h
 * mob_fall_damage / player_fall_damage_hp) is defined C only below 2^31,
 * where it equals Java's (int)Math.ceil (EntityLiving.java:436); above it Java
 * saturates and C does not, so such a row stays opaque (kept verbatim). */
#define ARCHIVED_FALL_DISTANCE_MAX 2147483520.0f

static bool read_float_range(const nbt_node* comp, const char* name,
							 float min_value, float max_value, float* out) {
	float value;
	if(!read_float(comp, name, &value) || value < min_value || value > max_value)
		return false;
	*out = value;
	return true;
}

static bool read_vector(const nbt_node* comp, const char* name, float* out,
						size_t count) {
	const nbt_node* list = find_child(comp, name);
	if(!list || list->type != TAG_LIST || !list->payload.tag_list)
		return false;
	if(count > 3)
		return false;
	float values[3] = {0};
	size_t i = 0;
	struct list_head* pos;
	list_for_each(pos, &list->payload.tag_list->entry) {
		const nbt_node* n = list_entry(pos, struct nbt_list, entry)->data;
		if(i >= count || !n)
			return false;
		double v;
		if(n->type == TAG_DOUBLE)
			v = n->payload.tag_double;
		else if(n->type == TAG_FLOAT)
			v = n->payload.tag_float;
		else
			return false;
		values[i++] = (float)v;
		if(!isfinite(v) || !isfinite(values[i - 1]))
			return false;
	}
	if(i != count)
		return false;
	memcpy(out, values, count * sizeof(*out));
	return true;
}

/* save-enc-1030: the exact doubles of a three-element TAG_DOUBLE list whose
 * float image is `image` (what read_vector admitted). Anything else (float
 * elements, wrong count) answers false and the float path stays in charge. */
static bool read_vector_d(const nbt_node* comp, const char* name,
						  const float* image, double out[3]) {
	const nbt_node* list = find_child(comp, name);
	if(!list || list->type != TAG_LIST || !list->payload.tag_list)
		return false;
	size_t i = 0;
	struct list_head* pos;
	list_for_each(pos, &list->payload.tag_list->entry) {
		const nbt_node* n = list_entry(pos, struct nbt_list, entry)->data;
		if(i >= 3 || !n || n->type != TAG_DOUBLE
		   || !isfinite(n->payload.tag_double)
		   || (float)n->payload.tag_double != image[i])
			return false;
		out[i++] = n->payload.tag_double;
	}
	return i == 3;
}

static bool read_vector_range(const nbt_node* comp, const char* name, float* out,
							  size_t count, float min_value,
							  float max_value) {
	float values[3];
	if(count > 3 || !read_vector(comp, name, values, count))
		return false;
	for(size_t i = 0; i < count; i++)
		if(values[i] < min_value || values[i] > max_value)
			return false;
	memcpy(out, values, count * sizeof(*out));
	return true;
}

static int monster_id_from_name(const char* id) {
	if(!id)
		return -1;
	if(strcmp(id, "Zombie") == 0) return MONSTER_ZOMBIE;
	if(strcmp(id, "Creeper") == 0) return MONSTER_CREEPER;
	if(strcmp(id, "Skeleton") == 0) return MONSTER_SKELETON;
	if(strcmp(id, "Spider") == 0) return MONSTER_SPIDER;
	if(strcmp(id, "Pig") == 0) return MONSTER_PIG;
	if(strcmp(id, "Cow") == 0) return MONSTER_COW;
	if(strcmp(id, "Chicken") == 0) return MONSTER_CHICKEN;
	if(strcmp(id, "Sheep") == 0) return MONSTER_SHEEP;
	if(strcmp(id, "Squid") == 0) return MONSTER_SQUID;
	if(strcmp(id, "Slime") == 0) return MONSTER_SLIME_SMALL;
	if(strcmp(id, "PigZombie") == 0) return MONSTER_PIG_ZOMBIE;
	if(strcmp(id, "Ghast") == 0) return MONSTER_GHAST;
	if(strcmp(id, "Wolf") == 0) return MONSTER_WOLF;
	if(strcmp(id, "Giant") == 0) return MONSTER_GIANT; /* Beta EntityList 53 */
	return -1;
}

static enum archived_entity_kind kind_from_compound(const nbt_node* comp,
											 int* monster_id) {
	int32_t type;
	if(read_int(comp, "CaveWiiType", &type)
	   && type >= ARCHIVED_ENTITY_ITEM
	   && type <= ARCHIVED_ENTITY_FALLING_SAND)
		return (enum archived_entity_kind)type;
	const nbt_node* id = find_child(comp, "id");
	if(!id || id->type != TAG_STRING || !id->payload.tag_string)
		return 0;
	if(strcmp(id->payload.tag_string, "Item") == 0)
		return ARCHIVED_ENTITY_ITEM;
	if(strcmp(id->payload.tag_string, "Minecart") == 0)
		return ARCHIVED_ENTITY_MINECART;
	if(strcmp(id->payload.tag_string, "Arrow") == 0)
		return ARCHIVED_ENTITY_ARROW;
	if(strcmp(id->payload.tag_string, "Egg") == 0)
		return ARCHIVED_ENTITY_EGG;
	if(strcmp(id->payload.tag_string, "Snowball") == 0)
		return ARCHIVED_ENTITY_SNOWBALL;
	if(strcmp(id->payload.tag_string, "Fireball") == 0)
		return ARCHIVED_ENTITY_FIREBALL;
	if(strcmp(id->payload.tag_string, "PrimedTnt") == 0)
		return ARCHIVED_ENTITY_PRIMED_TNT;
	if(strcmp(id->payload.tag_string, "Boat") == 0)
		return ARCHIVED_ENTITY_BOAT;
	if(strcmp(id->payload.tag_string, "Painting") == 0)
		return ARCHIVED_ENTITY_PAINTING;
	if(strcmp(id->payload.tag_string, "FallingSand") == 0)
		return ARCHIVED_ENTITY_FALLING_SAND;
	*monster_id = monster_id_from_name(id->payload.tag_string);
	return *monster_id >= 0 ? ARCHIVED_ENTITY_MONSTER : 0;
}

/* SAVE-C r2 (R25): the Item compound shapes the import owner can reconcile
 * (beta_item_payload_owned): id a short and Count a byte, each present once;
 * Damage once as a short or an Int, or absent; other keys free. Only such an
 * item may lose its pin -- an unpinned (collectible) stack whose row the owner
 * then refuses would be written to level.dat on pickup while its verbatim
 * entity row stayed in the region: a duplicate. */
static bool beta_item_scalars_reconcilable(const nbt_node* item) {
	if(!item || item->type != TAG_COMPOUND || !item->payload.tag_compound)
		return false;
	unsigned mask = 0;
	struct list_head* p;
	list_for_each(p, &item->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			return false;
		unsigned bit = 0;
		bool ok_type;
		if(!strcmp(n->name, "id")) {
			bit = 1u << 0;
			ok_type = n->type == TAG_SHORT;
		} else if(!strcmp(n->name, "Count")) {
			bit = 1u << 1;
			ok_type = n->type == TAG_BYTE;
		} else if(!strcmp(n->name, "Damage")) {
			bit = 1u << 2;
			ok_type = n->type == TAG_SHORT || n->type == TAG_INT;
		} else
			continue;
		if(!ok_type || (mask & bit))
			return false;
		mask |= bit;
	}
	return (mask & 0x3u) == 0x3u;
}

/* DUPCLASS r3 (R29b #1): *oom is set (never cleared) when the record could
 * not be read for lack of memory; the stack is then pinned for that reason,
 * not for its shape, and an admission decision must not be made from it. */
static bool parse_item(const nbt_node* comp, struct item_data* out, bool* oom) {
	uint16_t id, damage = 0;
	uint8_t count;
	if(!comp || comp->type != TAG_COMPOUND || !read_u16(comp, "id", &id)
	   || !read_u8(comp, "Count", &count))
		return false;
	read_u16(comp, "Damage", &damage);
	if(id == 0 || count == 0)
		return false;
	*out = (struct item_data) {
		.id = id,
		.count = count,
		.durability = damage,
	};
	item_nbt_capture_checked(comp,out,oom);
	/* SAVE-C: an EntityItem is not a saved inventory scope. A record the
	 * template table cannot hold (wrong-type Damage, > 256 B, table full) is
	 * pinned (255) there; a live entity with a pin cannot be written
	 * (item_nbt_emit length -1, region_save stage=compress) or picked up
	 * into a scope. Keep Beta's ItemStack instead -- id/Count/Damage are all
	 * Beta reads and writes (ItemStack.java:95-108, EntityItem.java:119-132).
	 * An unchanged row still keeps its original bytes (retain plan).
	 * SAVE-C r2: only for a shape the owner reconciles; anything else (a
	 * duplicate id/Count/Damage, a wrong-type id/Count) stays pinned, so it
	 * cannot be picked up and its row stays verbatim. */
	if(item_data_pinned(out) && beta_item_scalars_reconcilable(comp))
		out->nbt_record = 0;
	return true;
}

static w_coord_t block_chunk_coord(int32_t value) {
	int32_t q = value / CHUNK_SIZE;
	if(value < 0 && value % CHUNK_SIZE != 0)
		q--;
	return (w_coord_t)q;
}

static bool beta_vector_shape(const nbt_node* n, nbt_type element_type,
							  size_t count);

/* ci-1101/41 item 12: true only for an EXACT Beta 1.7.3 EntityArrow record:
 * Entity.writeToNBT's eight common tags (Entity.java:751-757) plus
 * EntityArrow.writeEntityToNBT's eight (EntityArrow.java:236-243), each once
 * with Beta's type, booleans 0/1 and shake within Beta's 0..7 counter. Any
 * extra/missing/mistyped tag keeps the record opaque (byte-preserved), so an
 * admitted Beta arrow is always fully described by the codec. */
static bool beta_arrow_record_exact(const nbt_node* comp) {
	static const struct { const char* name; nbt_type type; } tags[] = {
		{"id", TAG_STRING}, {"Pos", TAG_LIST}, {"Motion", TAG_LIST},
		{"Rotation", TAG_LIST}, {"FallDistance", TAG_FLOAT},
		{"Fire", TAG_SHORT}, {"Air", TAG_SHORT}, {"OnGround", TAG_BYTE},
		{"xTile", TAG_SHORT}, {"yTile", TAG_SHORT}, {"zTile", TAG_SHORT},
		{"inTile", TAG_BYTE}, {"inData", TAG_BYTE}, {"shake", TAG_BYTE},
		{"inGround", TAG_BYTE}, {"player", TAG_BYTE},
	};
	enum { N = sizeof(tags) / sizeof(tags[0]) };
	unsigned seen = 0;
	struct list_head* p;
	list_for_each(p, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			return false;
		size_t k = 0;
		while(k < N && strcmp(n->name, tags[k].name))
			k++;
		if(k == N || n->type != tags[k].type || (seen & (1u << k)))
			return false;
		seen |= 1u << k;
	}
	if(seen != (1u << N) - 1u)
		return false;
	const nbt_node* id = find_child(comp, "id");
	if(!id->payload.tag_string || strcmp(id->payload.tag_string, "Arrow")
	   || !beta_vector_shape(find_child(comp, "Pos"), TAG_DOUBLE, 3)
	   || !beta_vector_shape(find_child(comp, "Motion"), TAG_DOUBLE, 3)
	   || !beta_vector_shape(find_child(comp, "Rotation"), TAG_FLOAT, 2))
		return false;
	int8_t ground = find_child(comp, "OnGround")->payload.tag_byte;
	int8_t in_ground = find_child(comp, "inGround")->payload.tag_byte;
	int8_t player = find_child(comp, "player")->payload.tag_byte;
	int8_t shake = find_child(comp, "shake")->payload.tag_byte;
	return (ground == 0 || ground == 1) && (in_ground == 0 || in_ground == 1)
		&& (player == 0 || player == 1) && shake >= 0
		&& shake <= ARROW_SHAKE_TICKS;
}

/* C35 r2: Beta 1.7.3 block ids (Block.java:759-854) whose class does NOT
 * override canPlaceBlockAt/canPlaceBlockOnSide, i.e. a falling block of this
 * id lands exactly like sand. Overriding classes (excluded): BlockSapling 6,
 * BlockTallGrass 31, BlockDeadBush 32, BlockFlower 37/38, BlockMushroom
 * 39/40, BlockCrops 59 (all BlockFlower), BlockRail 27/28/66,
 * BlockPistonExtension 34, BlockPistonMoving 36, BlockTorch 50/75/76,
 * BlockFire 51, BlockStairs 53/67, BlockChest 54, BlockRedstoneWire 55,
 * BlockDoor 64/71, BlockLadder 65, BlockLever 69, BlockPressurePlate 70/72,
 * BlockButton 77, BlockSnow 78, BlockCactus 81, BlockReed 83, BlockFence 85,
 * BlockPumpkin 86/91, BlockCake 92, BlockRedstoneRepeater 93/94,
 * BlockLockedChest 95, BlockTrapDoor 96.
 * C41 FALLTEX: all 57 are live again. C35 r4/r5 had hidden 18 of them
 * (2, 8-11, 17, 18, 23, 26, 29, 33, 44, 60-63, 68, 90) while the falling
 * render was a metadata-0 full cube; render_item_falling_block now draws
 * Beta's renderBlockFallingSand (RenderBlocks.java:1793-1845: per-side
 * getBlockTextureFromSide, no tint, the block's static bounds) for every id
 * here (render_item_falling_shape, tests/test_falling_block_render.c). */
static bool beta_default_place_block(uint8_t id) {
	static const uint8_t ids[] = {
		1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13,
		14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,
		26, 29, 30, 33, 35, 41, 42, 43, 44, 45, 46, 47,
		48, 49, 52, 56, 57, 58, 60, 61, 62, 63, 68, 73,
		74, 79, 80, 82, 84, 87, 88, 89, 90,
	};
	for(size_t i = 0; i < sizeof(ids); i++)
		if(ids[i] == id)
			return true;
	return false;
}

static bool parse_entity(const nbt_node* comp, w_coord_t chunk_x,
						 w_coord_t chunk_z, struct archived_entity* out,
						 bool* oom) {
	memset(out, 0, sizeof(*out));
	if(!comp || comp->type != TAG_COMPOUND || !comp->payload.tag_compound)
		return false;
	size_t child_count = 0;
	struct list_head* child;
	list_for_each(child, &comp->payload.tag_compound->entry)
		if(++child_count > ARCHIVED_ENTITY_CHILD_MAX)
			return false;
	int inferred_monster = -1;
	out->kind = kind_from_compound(comp, &inferred_monster);
	if(!out->kind || !read_vector(comp, "Pos", out->pos, 3)
	   || !read_vector(comp, "Motion", out->vel, 3))
		return false;
	/* save-enc-1030: a monster's runtime keeps double Pos/Motion
	 * (mob_motion), and its record stores them exactly; keep the doubles so
	 * a re-encode of the decoded record (the deletion proof) is byte-exact. */
	if(out->kind == ARCHIVED_ENTITY_MONSTER) {
		out->has_pos_d = read_vector_d(comp, "Pos", out->pos, out->pos_d);
		out->has_vel_d = read_vector_d(comp, "Motion", out->vel, out->vel_d);
	}

	/* Rotation is required for CaveWii records but optional in foreign Beta NBT. */
	if(!read_vector(comp, "Rotation", out->orient, 2)) {
		out->orient[0] = 0.0f;
		out->orient[1] = 0.0f;
	}

	/* One released CaveWii build serialized a stationary primed-TNT block
	 * with explicit integer coordinates. Presence and conversion are distinct:
	 * a present wrong-type tag is malformed legacy data, not an absent extension
	 * on a modern moving entity. Legacy ownership follows the exact block triple;
	 * modern PrimedTnt ownership follows its live floating-point position. */
	bool legacy_tnt = false;
	if(out->kind == ARCHIVED_ENTITY_PRIMED_TNT) {
		struct archived_primed_tnt_state* t = &out->data.primed_tnt;
		bool tag_x = find_child(comp, "CaveWiiBlockX") != NULL;
		bool tag_y = find_child(comp, "CaveWiiBlockY") != NULL;
		bool tag_z = find_child(comp, "CaveWiiBlockZ") != NULL;
		if(tag_x || tag_y || tag_z) {
			if(!(tag_x && tag_y && tag_z)
			   || !read_int(comp, "CaveWiiBlockX", &t->x)
			   || !read_int(comp, "CaveWiiBlockY", &t->y)
			   || !read_int(comp, "CaveWiiBlockZ", &t->z)
			   || t->y < 0 || t->y >= WORLD_HEIGHT
			   || block_chunk_coord(t->x) != chunk_x
			   || block_chunk_coord(t->z) != chunk_z)
				return false;
			t->legacy_block_backed = true;
			legacy_tnt = true;
		}
	}
	if(fabsf(out->pos[0]) > 30000000.0f || fabsf(out->pos[1]) > 4096.0f
	   || fabsf(out->pos[2]) > 30000000.0f || fabsf(out->vel[0]) > 10000.0f
	   || fabsf(out->vel[1]) > 10000.0f || fabsf(out->vel[2]) > 10000.0f
	   || (!legacy_tnt
		   && ((w_coord_t)floorf(out->pos[0] / CHUNK_SIZE) != chunk_x
			   || (w_coord_t)floorf(out->pos[2] / CHUNK_SIZE) != chunk_z)))
		return false;

	int32_t v;
	uint32_t u32;
	/* Beta Entity constructor default. Every exact Beta record carries Air as a
	 * SHORT; keeping the default here also preserves older CaveWii records that
	 * predate the common tag. */
	out->air = 300;
	if(read_u32(comp, "CaveWiiRuntimeId", &u32))
		out->source_id = u32;
	if(read_int(comp, "OnGround", &v))
		out->on_ground = v != 0;
	/* FH-18: [740c583 Entity.readFromNBT]: this.fire = var1.getShort("Fire").
	 * Beta narrows through a Java (short) cast on write (never on read, but
	 * the write side already guarantees the stored value fits); an NBT_INT
	 * read here is defensive against a hostile/malformed oversized payload
	 * (see entity_archive.h's own hostile-input framing), mirroring the
	 * existing Health clamp immediately below. Migration note (the fork-hack
	 * audit's "silent reinterpret" trap): an OLD save's Fire tag only ever
	 * held 0 or 1 (this port's prior bool encoding). Both values remain
	 * correct under the new reading -- 0 stays "not on fire", and 1 still
	 * satisfies `fire > 0` ("currently on fire", Beta's own isBurning()
	 * condition) -- so no explicit migration/sentinel is needed: the only
	 * kind this port ever actually ignites (monsters) already carries its
	 * OWN authoritative counter under the separate "CaveWiiFireTime" tag
	 * (see server_local.c's restore path), which this common tag was never
	 * the source of truth for. */
	if(read_int(comp, "Fire", &v))
		out->fire = (int16_t)(v < INT16_MIN ? INT16_MIN
										: (v > INT16_MAX ? INT16_MAX : v));
	if(read_int(comp, "Air", &v))
		out->air = (int16_t)(v < INT16_MIN ? INT16_MIN
									   : (v > INT16_MAX ? INT16_MAX : v));
	/* Entity.readFromNBT owns this common tag. It is optional for older
	 * CaveWii non-living records; malformed/out-of-range input sanitizes to the
	 * constructor default of zero. A legacy monster's existing tag is the same
	 * Beta field and therefore migrates through this common read. */
	read_float_range(comp, "FallDistance", 0.0f, ARCHIVED_FALL_DISTANCE_MAX,
				 &out->fall_distance);
	bool have_health = read_int(comp, "Health", &v);
	if(have_health)
		out->health = (int16_t)(v < INT16_MIN ? INT16_MIN
										: (v > INT16_MAX ? INT16_MAX : v));

	switch(out->kind) {
	case ARCHIVED_ENTITY_ITEM: {
		const nbt_node* item = find_child(comp, "Item");
		if(!parse_item(item, &out->data.item.item, oom))
			return false;
		if(read_int_range(comp, "Age", 0, ARCHIVED_ITEM_AGE_MAX, &v))
			out->data.item.age = v;
		/* Both tags form one identity. A foreign/older item with neither (or a
		 * malformed half-pair) remains an ordinary untagged EntityItem. */
		uint32_t transaction;
		uint16_t sequence;
		if(read_u32(comp, "CaveWiiDeathTransaction", &transaction)
		   && read_u16(comp, "CaveWiiDeathSequence", &sequence)
		   && transaction != 0) {
			out->data.item.death_transaction = transaction;
			out->data.item.death_sequence = sequence;
		}
		return true;
	}
	case ARCHIVED_ENTITY_MONSTER: {
		int32_t mid = inferred_monster;
		read_int(comp, "CaveWiiMonsterId", &mid);
		/* java-load-1023: Beta's "Size" [EntitySlime.java:40 setSlimeSize(
		 * getInteger("Size") + 1)] is authoritative for a slime; the
		 * CaveWiiMonsterId / bare-"Slime" inference above is the fallback for
		 * pre-fix CaveWii saves. Sizes other than Beta's 1/2/4 have no CaveWii
		 * slime id and keep the fallback. */
		if(monster_is_slime(mid) && read_int(comp, "Size", &v)) {
			if(v == 0) mid = MONSTER_SLIME_SMALL;
			else if(v == 1) mid = MONSTER_SLIME_MEDIUM;
			else if(v == 3) mid = MONSTER_SLIME_BIG;
		}
		if(mid < 0 || mid >= MONSTER_COUNT || !have_health)
			return false;
		struct archived_monster_state* m = &out->data.monster;
		m->monster_id = mid;
		/* Foreign Beta records have only the common signed Fire tag. CaveWii's
		 * extension, when present, remains authoritative below. */
		m->fire_time = out->fire >= -1 && out->fire <= MOB_LAVA_FIRE_TICKS
			? out->fire : 0;
		if(read_int(comp, "Angry", &v)) m->wolf_angry = v != 0;
		if(read_int(comp, "Sitting", &v)) m->wolf_sitting = v != 0;
		const nbt_node* owner = find_child(comp, "Owner");
		if(owner && owner->type == TAG_STRING && owner->payload.tag_string) {
			strncpy(m->wolf_owner, owner->payload.tag_string,
				sizeof(m->wolf_owner) - 1);
			m->wolf_owner[sizeof(m->wolf_owner) - 1] = '\0';
		}
		/* java-load-1023: Beta's own "Color"/"Sheared" [EntitySheep.java:
		 * 62-64] win; the CaveWii-prefixed names are the fallback for pre-fix
		 * CaveWii saves, which carry only those. */
		m->fleece_color = (uint8_t)sheep_fleece_color(out->source_id);
		if(read_int(comp, "CaveWiiFleeceColor", &v) && v >= 0 && v <= 15)
			m->fleece_color = (uint8_t)v;
		if(read_int(comp, "Color", &v) && v >= 0 && v <= 15)
			m->fleece_color = (uint8_t)v;
		/* Absent = false: every pre-shearing save loads woolly (legacy). */
		if(read_int(comp, "CaveWiiSheared", &v))
			m->sheared = v != 0;
		if(read_int(comp, "Sheared", &v))
			m->sheared = v != 0;
		/* Absent = false: every pre-saddle save loads unsaddled, matching
		 * Beta's own dataWatcher default (EntityPig.entityInit adds byte 16
		 * as 0). Beta's own tag name -- see the build_entity comment. */
		if(read_int(comp, "Saddle", &v))
			m->saddled = v != 0;
		/* Absent/malformed = 0: the chicken tick re-rolls Beta's 6000..11999 on
		 * the first server tick (the documented unrolled sentinel). */
		read_int_range(comp, "CaveWiiEggTimer", 0, 11999, &m->egg_timer);
		/* Absent = 0 (calm). 0..799 covers Beta's 400+rand(400) arming range;
		 * b1.7.3 never decrements it, so any nonzero value means angry. */
		read_int_range(comp, "Anger", 0, 799, &m->anger);
		/* Absent = false (uncharged): every pre-weather save loads unpowered. */
		if(read_int(comp, "powered", &v)) m->charged = v != 0;
		if(read_int(comp, "CaveWiiAiState", &v)) m->ai_state = v;
		read_float_range(comp, "CaveWiiAiTimer", 0.0f,
					 SKELETON_ARROW_COOLDOWN_TICKS, &m->ai_timer);
		read_vector_range(comp, "CaveWiiDirection", m->direction, 2, -1.0f,
					  1.0f);
		read_int_range(comp, "CaveWiiDirectionTime", 0,
					   ARCHIVED_DIRECTION_TIME_MAX, &m->direction_time);
		read_float(comp, "CaveWiiBodyYaw", &m->body_yaw);
		read_float(comp, "CaveWiiHeadYaw", &m->head_yaw);
		m->fuse = -1;
		read_int_range(comp, "CaveWiiFuse", -1, CREEPER_FUSE_TICKS, &m->fuse);
		/* No CaveWiiCreeperState counterpart, deliberately: unlike the v2
		 * "CaveWiiFuse" continuity extension above, `creeper_state` (Beta's
		 * creeperState DataWatcher byte, the hysteresis SELECTOR -- see entity.h)
		 * is never persisted in real Beta either, so it always resets to
		 * entityInit's -1 default on load, exactly like a fresh spawn (the
		 * entity_monster() call in server_local.c's restore path already sets it;
		 * `struct archived_monster_state` intentionally carries no field for it).
		 * A reloaded mid-swell creeper simply re-evaluates the hysteresis selector
		 * fresh on its next tick -- the ramp/flash the player sees is untouched,
		 * only which re-arm bubble (3 vs 7 blocks) applies next tick.
		 * [740c583: EntityCreeper -- no creeperState entry in writeEntityToNBT] */
		read_int_range(comp, "AttackTime", 0, MOB_ATTACK_COOLDOWN_TICKS,
					   &m->attack_time);
		m->attack_windup = MOB_ATTACK_WINDUP_TICKS;
		read_int_range(comp, "CaveWiiAttackWindup", 0,
					   MOB_ATTACK_WINDUP_TICKS, &m->attack_windup);
		/* Beta Entity.writeToNBT/readFromNBT:755,786 stores signed Fire;
		 * moveEntity:489-495 may set -fireResistance (-1 for mobs). */
		read_int_range(comp, "CaveWiiFireTime", -1, MOB_LAVA_FIRE_TICKS,
						   &m->fire_time);
		read_int_range(comp, "HurtTime", 0, MOB_HURT_ANIMATION_TICKS,
					   &m->hurt_time);
		read_int_range(comp, "CaveWiiKnockbackTime", 0, MOB_KNOCKBACK_TICKS,
					   &m->knockback_time);
		read_int_range(comp, "CaveWiiAggroTime", 0, ARCHIVED_ENTITY_AGE_MAX,
					   &m->aggro_time);
		read_float(comp, "CaveWiiLimbSwing", &m->limb_swing);
		m->air = MOB_AIR_MAX;
		read_int_range(comp, "Air", MOB_DROWN_AIR_THRESHOLD, MOB_AIR_MAX,
						   &m->air);
		read_int_range(comp, "CaveWiiEntityAge", 0, ARCHIVED_ENTITY_AGE_MAX,
					   &m->entity_age);
		read_int_range(comp, "DeathTime", 0, MOB_DEATH_TIME_MAX, &m->death_time);
		/* Old records with a positive death clock necessarily ran onDeath. The
		 * explicit bit preserves the exact late-kill state deathTime=0/onDeath=true. */
		m->death_loot_dropped = m->death_time > 0;
		if(read_int(comp, "CaveWiiDeathLootDropped", &v))
			m->death_loot_dropped = v != 0;
		if(read_int(comp, "CaveWiiSkeletonArrow", &v))
			m->hit_by_skeleton_arrow = v != 0;
		read_int_range(comp, "CaveWiiJumpDelay", 0, ARCHIVED_JUMP_DELAY_MAX,
					   &m->jump_delay);
		read_vector_range(comp, "CaveWiiSwimVec", m->swim_vec, 3, -1.0f,
					  1.0f);
		read_float_range(comp, "CaveWiiSwimSpeed", 0.0f, 1.0f,
					 &m->swim_speed);
		read_float_range(comp, "CaveWiiSquidPhase", 0.0f,
					 2.0f * (float)M_PI, &m->squid_phase);
		m->squid_phase_vel = 0.15f;
		read_float_range(comp, "CaveWiiSquidPhaseVel", 0.0f, 1.0f,
					 &m->squid_phase_vel);
		return true;
	}
	case ARCHIVED_ENTITY_MINECART: {
		read_float_range(comp, "CaveWiiSpeed", -ARCHIVED_MINECART_SPEED_MAX,
					 ARCHIVED_MINECART_SPEED_MAX, &out->data.minecart.speed);
		if(read_int_range(comp, "CaveWiiHeadingX", -1, 1, &v))
			out->data.minecart.hx = (int8_t)v;
		if(read_int_range(comp, "CaveWiiHeadingZ", -1, 1, &v))
			out->data.minecart.hz = (int8_t)v;
		read_u8(comp, "CaveWiiLastRail", &out->data.minecart.last_meta);
		if(read_int(comp, "CaveWiiOccupied", &v)) out->data.minecart.occupied = v != 0;
		read_u32(comp, "CaveWiiOccupantId",
				 &out->data.minecart.occupant_source_id);
		/* Absent (a pre-minecart-slice or foreign-Beta record) -> 0: rideable,
		 * matching the constructor default and every pre-existing save. */
		if(read_int_range(comp, "Type", 0, 2, &v))
			out->data.minecart.minecart_type = (uint8_t)v;
		read_float(comp, "PushX", &out->data.minecart.push_x);
		read_float(comp, "PushZ", &out->data.minecart.push_z);
		/* The writer already narrowed to a valid int16 (see build_entity); the
		 * bound here is the round-trip range, not a fresh cap. */
		if(read_int_range(comp, "Fuel", INT16_MIN, INT16_MAX, &v))
			out->data.minecart.fuel = v;
		/* Clamped read: a negative would heal a vehicle past its counter;
		 * absent or out of range -> 0 (pre-tag records, foreign saves). */
		if(read_int_range(comp, "CaveWiiBlastDamage", 0, INT16_MAX, &v))
			out->data.minecart.blast_damage = (int16_t)v;
		const nbt_node* items_list = find_child(comp, "Items");
		if(!item_nbt_read_list_checked(items_list,out->data.minecart.inventory,
			sizeof(out->data.minecart.inventory)/sizeof(out->data.minecart.inventory[0]),false,oom))
			return false;
		return true;
	}
	case ARCHIVED_ENTITY_ARROW:
		if(!find_child(comp, "CaveWiiItemId")) {
			/* ci-1101/41 item 12: a pure-Beta Arrow (never written by
			 * CaveWii) is admitted only in its exact Beta shape; anything
			 * else stays runtime-opaque and byte-preserved as before. */
			if(!beta_arrow_record_exact(comp))
				return false;
			/* EntityArrow.readEntityFromNBT (EntityArrow.java:246-254)
			 * restores only the tile, shake, inGround and player fields:
			 * shootingEntity is not persisted (null owner, never the host's
			 * reserved id 0), ticksInAir/ticksInGround restart at 0, and
			 * every Beta arrow is the bow arrow (item 262, 4 damage ->
			 * ARROW_DAMAGE on the player scale). A null shooter applies no
			 * skeleton scaling (from_skeleton false). */
			out->data.arrow.owner_source_id = UINT32_MAX;
			out->data.arrow.item_id = ITEM_ARROW;
			out->data.arrow.damage = ARROW_DAMAGE;
			read_int(comp, "player", &v);
			out->data.arrow.from_player = v != 0;
			read_int(comp, "shake", &v);
			out->data.arrow.shake_ticks = v & 255;
			read_int(comp, "inGround", &v);
			out->data.arrow.in_ground = v == 1;
			read_int(comp, "xTile", &v); out->data.arrow.stuck_block_x = (int16_t)v;
			read_int(comp, "yTile", &v); out->data.arrow.stuck_block_y = (int16_t)v;
			read_int(comp, "zTile", &v); out->data.arrow.stuck_block_z = (int16_t)v;
			read_int(comp, "inTile", &v); out->data.arrow.stuck_block_type = (uint8_t)v;
			read_int(comp, "inData", &v); out->data.arrow.stuck_block_meta = (uint8_t)v;
			return true;
		}
		read_u32(comp, "CaveWiiOwnerId", &out->data.arrow.owner_source_id);
		read_int_range(comp, "CaveWiiAge", 0, INT32_MAX,
					   &out->data.arrow.age);
		read_u16(comp, "CaveWiiItemId", &out->data.arrow.item_id);
		if(read_int_range(comp, "CaveWiiDamage", INT16_MIN, INT16_MAX, &v))
			out->data.arrow.damage = (int16_t)v;
		/* ci-1101/41 item 12: Beta's "player" wins; the pre-fix
		 * CaveWiiFromPlayer is read only when it is absent (old saves). */
		if(read_int(comp, "player", &v)
		   || read_int(comp, "CaveWiiFromPlayer", &v))
			out->data.arrow.from_player = v != 0;
		if(read_int(comp, "CaveWiiFromSkeleton", &v)) out->data.arrow.from_skeleton = v != 0;
		if(read_int(comp, "inGround", &v)) out->data.arrow.in_ground = v != 0;
		read_int_range(comp, "CaveWiiStuckTicks", 0,
					   ARROW_STUCK_DESPAWN_TICKS, &out->data.arrow.stuck_ticks);
		if(!read_int_range(comp, "shake", 0, ARROW_SHAKE_TICKS,
						   &out->data.arrow.shake_ticks))
			read_int_range(comp, "CaveWiiShakeTicks", 0, ARROW_SHAKE_TICKS,
						   &out->data.arrow.shake_ticks);
		if(read_int_range(comp, "xTile", INT16_MIN, INT16_MAX, &v)) out->data.arrow.stuck_block_x = (int16_t)v;
		if(read_int_range(comp, "yTile", INT16_MIN, INT16_MAX, &v)) out->data.arrow.stuck_block_y = (int16_t)v;
		if(read_int_range(comp, "zTile", INT16_MIN, INT16_MAX, &v)) out->data.arrow.stuck_block_z = (int16_t)v;
		if(read_int_range(comp, "inTile", -128, 255, &v)) out->data.arrow.stuck_block_type = (uint8_t)v;
		if(read_int_range(comp, "inData", -128, 255, &v)) out->data.arrow.stuck_block_meta = (uint8_t)v;
		return out->data.arrow.item_id != 0;
	case ARCHIVED_ENTITY_EGG:
	case ARCHIVED_ENTITY_SNOWBALL:
	case ARCHIVED_ENTITY_FIREBALL:
		/* C35: a record with no CaveWii owner is a Beta one, whose thrower
		 * is not persisted (EntitySnowball.java:236-254): a null thrower,
		 * never the host's reserved id 0 (the arrow's precedent above). */
		out->data.egg.owner_source_id = UINT32_MAX;
		read_u32(comp, "CaveWiiOwnerId", &out->data.egg.owner_source_id);
		/* C35 r2: EntitySnowball.readEntityFromNBT (:246-254): getShort
		 * tiles, getByte & 0xff for inTile/shake, inGround == 1; absent
		 * tags keep the constructor values (:18-27). */
		out->data.egg.x_tile = out->data.egg.y_tile = out->data.egg.z_tile = -1;
		if(read_int_range(comp, "xTile", INT16_MIN, INT16_MAX, &v))
			out->data.egg.x_tile = (int16_t)v;
		if(read_int_range(comp, "yTile", INT16_MIN, INT16_MAX, &v))
			out->data.egg.y_tile = (int16_t)v;
		if(read_int_range(comp, "zTile", INT16_MIN, INT16_MAX, &v))
			out->data.egg.z_tile = (int16_t)v;
		if(read_int(comp, "inTile", &v))
			out->data.egg.in_tile = (uint8_t)(v & 0xff);
		if(read_int(comp, "shake", &v))
			out->data.egg.shake = (uint8_t)(v & 0xff);
		if(read_int(comp, "inGround", &v))
			out->data.egg.in_ground = v == 1;
		read_int_range(comp, "CaveWiiAge", 0, INT32_MAX,
					   &out->data.egg.age);
		return true;
	case ARCHIVED_ENTITY_PRIMED_TNT: {
		struct archived_primed_tnt_state* t = &out->data.primed_tnt;
		/* C35: Beta reads the signed byte as is (EntityTNTPrimed.java:96)
		 * and `fuse-- <= 0` (:67) explodes on the first tick for 0 and for
		 * every negative value alike, so a negative Fuse loads as 0 (the
		 * same behaviour; an unticked row still keeps its own bytes through
		 * the retain plan). r2: any positive byte, 1..127, counts down
		 * (server_entity_archive_kind archives Beta's byte range). */
		if(!read_int(comp, "Fuse", &v) || v < INT8_MIN || v > INT8_MAX)
			return false;
		t->fuse = (uint16_t)(v < 0 ? 0 : v);
		if(read_int(comp, "CaveWiiExplosionPending", &v))
			t->explosion_pending = v != 0;
		if(t->explosion_pending
		   && (t->fuse != 0 || t->legacy_block_backed))
			return false;
		return true;
	}
	case ARCHIVED_ENTITY_BOAT: {
		int bd;
		if(read_int_range(comp, "CaveWiiBlastDamage", 0, INT16_MAX, &bd))
			out->data.boat.blast_damage = (int16_t)bd;
		return true;
	}
	case ARCHIVED_ENTITY_FALLING_SAND: {
		/* Beta reads `this.blockID = var1.getByte("Tile") & 255;`
		 * unconditionally -- but this port's own entity_falling_sand()
		 * constructor contract only ever expects BLOCK_SAND/BLOCK_GRAVEL
		 * (the render/dig/drop paths all key off one of those two), so a
		 * malformed or hostile save carrying any other id is rejected here
		 * rather than reviving an entity no live code path can otherwise
		 * construct. [740c583 EntityFallingSand.readEntityFromNBT] */
		/* C35 r2: `blockID = getByte("Tile") & 0xff` (EntityFallingSand.
		 * java:101). Tile 0 dies on its first update (:55-59). Any block
		 * whose class keeps Block's default placement rule
		 * (beta_default_place_block) falls, lands and places or drops it
		 * exactly as sand does (:76-90), so it is admitted; a block with
		 * its own canPlaceBlockAt/canPlaceBlockOnSide, or an id naming no
		 * block (Beta NPEs: RenderFallingSand.java:28-31 / World.canBlockBePlacedAt),
		 * stays rejected and opaque. */
		if(!read_int(comp, "Tile", &v))
			return false;
		uint8_t tile = (uint8_t)(v & 0xff);
		if(tile != 0 && !beta_default_place_block(tile))
			return false;
		out->data.falling_sand.block_id = tile;
		return true;
	}
	case ARCHIVED_ENTITY_PAINTING: {
		struct archived_painting_state* p = &out->data.painting;
		if(!read_int_range(comp, "TileX", -30000000, 30000000, &p->tile_x)
		   || !read_int_range(comp, "TileY", 0, WORLD_HEIGHT - 1, &p->tile_y)
		   || !read_int_range(comp, "TileZ", -30000000, 30000000, &p->tile_z)
		   || !read_int_range(comp, "Dir", 0, 3, &p->direction))
			return false;
		const nbt_node* motive = find_child(comp, "Motive");
		if(motive && motive->type == TAG_STRING && motive->payload.tag_string) {
			strncpy(p->art_name, motive->payload.tag_string,
				sizeof(p->art_name) - 1);
			p->art_name[sizeof(p->art_name) - 1] = '\0';
		}
		/* [740c583: EntityPainting.readEntityFromNBT] `if (this.art == null)
		 * this.art = EnumArt.Kebab;` -- an absent/unmatched Motive still
		 * loads (as Kebab), it does not reject the whole record. */
		return true;
	}
	default: return false;
	}
}

bool chunk_entities_nbt_list_nonempty(const nbt_node* entities_list) {
	return entities_list && entities_list->type == TAG_LIST
		&& entities_list->payload.tag_list
		&& !list_empty(&entities_list->payload.tag_list->entry);
}

static bool entity_beta_import_owned(const nbt_node* comp, w_coord_t x,
									 w_coord_t z,
									 struct archived_entity* decoded,
									 bool* oom);
static bool entity_has_legacy_provenance(
	const nbt_node* comp, const struct archived_entity* decoded);

/* DUPCLASS (FABLE-DUPCLASS-1111) -- THE ADMISSION INVARIANT:
 *   A pure-foreign entity row (no CaveWii* key) is live iff
 *   entity_beta_import_owned() accepts it; a row carrying a CaveWii* key is
 *   live iff it carries CaveWii's own writer pair (entity_has_cavewii_pair:
 *   CaveWiiType + CaveWiiRuntimeId, build_entity), so a lone foreign
 *   CaveWiiFoo key (R25b #2) proves nothing. A row that is not live is never
 *   regenerated and never refuses: like a parse-rejected row it is kept
 *   verbatim by chunk_entities_preserve. Therefore no live object can diverge
 *   from a verbatim row, and nothing taken from a live object (a pickup, a
 *   kill's drops, a cart's cargo) can come back after a refused save.
 * Before this, an admitted-but-unowned row made its chunk refuse every save
 * (CEP_IMPORT_COHORT / CEP_IMPORTED_UNMATCHED) while its items could still be
 * taken: "Quit anyway" + reload duplicated them (R25b #2/#3). A record Beta
 * itself cannot load (wrong-type scalar, no Pos) is not shown but never lost.
 */
enum entity_row_admission { ROW_REJECTED, ROW_LIVE, ROW_OPAQUE, ROW_OOM };
static bool beta_art_title(const char* title);
static bool s_deletion_proof_oom;
static bool entity_native_deletion_safe_oom(const nbt_node* old,
	struct archived_entity* decoded, bool* oom);

/* DUPCLASS 2/2: Beta's own reading of an entity record, applied before the
 * ownership test (McBetaCpp/srcorigjava):
 *  - a repeated compound key: the LAST one wins. NBTTagCompound.
 *    readTagContents puts every tag into a HashMap in stream order
 *    (NBTTagCompound.java:35-41; setTag/put :53-56), so a later key replaces
 *    an earlier one. Applied to the entity, its EntityItem "Item" and each
 *    chest-cart "Items" element.
 *  - chest-cart cargo: Slot = getByte("Slot") & 0xff, kept only when
 *    0 <= Slot < 27, and a later element for the same slot replaces the
 *    earlier one (EntityMinecart.java:691-700).
 *  - painting: a Motive string that names no EnumArt title, or no Motive at
 *    all (getString -> ""), loads as Kebab (EntityPainting.java:255-270).
 * A wrong-type tag is NOT normalised: Beta's cast throws, the row stays
 * opaque. Returns true when the record differs from Beta's reading; with
 * `apply` the given (scratch) record is rewritten into that reading. */
static char* entity_strdup(const char* text) {
	size_t len = strlen(text) + 1;
	char* copy = malloc(len);
	if(copy)
		memcpy(copy, text, len);
	return copy;
}
static bool nbt_compound_last_wins(nbt_node* comp, bool apply) {
	if(!comp || comp->type != TAG_COMPOUND || !comp->payload.tag_compound)
		return false;
	bool changed = false;
	struct list_head *p, *next;
	list_for_each_safe(p, next, &comp->payload.tag_compound->entry) {
		struct nbt_list* w = list_entry(p, struct nbt_list, entry);
		if(!w->data || !w->data->name)
			continue;
		bool later = false;
		for(struct list_head* q = p->flink;
			q != &comp->payload.tag_compound->entry; q = q->flink) {
			const nbt_node* o = list_entry(q, struct nbt_list, entry)->data;
			if(o && o->name && !strcmp(o->name, w->data->name)) {
				later = true;
				break;
			}
		}
		if(!later)
			continue;
		changed = true;
		if(!apply)
			return true;
		list_del(p);
		nbt_free(w->data);
		free(w);
	}
	/* DUPCLASS r2 (R29 #3): nbt_parse keeps an item-shaped compound's
	 * original bytes as its sentinel image (nbt_parsing.c), and
	 * item_nbt_capture / payload() read THAT image. After a key was dropped
	 * the image still holds the repeated key, which pinned the stack and hid
	 * the cart; drop it so the record is read from the deduplicated tree. */
	nbt_node* image = comp->payload.tag_compound->data;
	if(changed && image && image->type == TAG_BYTE_ARRAY) {
		comp->payload.tag_compound->data = NULL;
		nbt_free_scope_sentinel(image);
	}
	return changed;
}
static bool entity_beta_normalise(nbt_node* comp, bool apply, bool* oom) {
	bool changed = nbt_compound_last_wins(comp, apply);
	if(changed && !apply)
		return true;
	if(oom)
		*oom = false;
	const nbt_node* idn = find_child(comp, "id");
	const char* id = idn && idn->type == TAG_STRING ? idn->payload.tag_string : NULL;
	if(!id)
		return changed;
	if(!strcmp(id, "Item")) {
		nbt_node* item = (nbt_node*)find_child(comp, "Item");
		if(nbt_compound_last_wins(item, apply))
			changed = true;
		return changed;
	}
	if(!strcmp(id, "Painting")) {
		nbt_node* motive = (nbt_node*)find_child(comp, "Motive");
		if(motive && (motive->type != TAG_STRING || !motive->payload.tag_string))
			return changed; /* getString on another type throws */
		if(motive && beta_art_title(motive->payload.tag_string))
			return changed;
		if(!apply)
			return true;
		char* kebab = entity_strdup("Kebab");
		if(!kebab) {
			*oom = true; /* scratch OOM: the caller fails closed */
			return changed;
		}
		if(motive) {
			free(motive->payload.tag_string);
			motive->payload.tag_string = kebab;
			return true;
		}
		nbt_node* n = calloc(1, sizeof(*n));
		struct nbt_list* w = calloc(1, sizeof(*w));
		char* name = entity_strdup("Motive");
		if(!n || !w || !name) {
			free(n); free(w); free(name); free(kebab);
			*oom = true;
			return changed;
		}
		n->type = TAG_STRING;
		n->name = name;
		n->payload.tag_string = kebab;
		w->data = n;
		list_add_tail(&w->entry, &comp->payload.tag_compound->entry);
		return true;
	}
	if(strcmp(id, "Minecart"))
		return changed;
	nbt_node* items = (nbt_node*)find_child(comp, "Items");
	if(!items || items->type != TAG_LIST || !items->payload.tag_list)
		return changed;
	struct list_head *p, *next;
	list_for_each(p, &items->payload.tag_list->entry) {
		nbt_node* el = list_entry(p, struct nbt_list, entry)->data;
		if(nbt_compound_last_wins(el, apply)) {
			changed = true;
			if(!apply)
				return true;
		}
	}
	list_for_each_safe(p, next, &items->payload.tag_list->entry) {
		struct nbt_list* w = list_entry(p, struct nbt_list, entry);
		const nbt_node* el = w->data;
		if(!el || el->type != TAG_COMPOUND)
			continue;
		const nbt_node* slot = find_child(el, "Slot");
		if(!slot || slot->type != TAG_BYTE)
			continue; /* absent/wrong type: not this rule (stays as read) */
		int j = slot->payload.tag_byte & 0xff;
		bool drop = j >= 27;
		for(struct list_head* q = p->flink;
			!drop && q != &items->payload.tag_list->entry; q = q->flink) {
			const nbt_node* o = list_entry(q, struct nbt_list, entry)->data;
			const nbt_node* os = o && o->type == TAG_COMPOUND
				? find_child(o, "Slot") : NULL;
			if(os && os->type == TAG_BYTE && (os->payload.tag_byte & 0xff) == j)
				drop = true;
		}
		if(!drop)
			continue;
		changed = true;
		if(!apply)
			return true;
		list_del(p);
		nbt_free(w->data);
		free(w);
	}
	return changed;
}
/* A Beta-normalised scratch copy of a pure-foreign record in *out, or NULL
 * there when the record already is Beta's reading. Returns false when the copy
 * could not be made (DUPCLASS r2, R29 #1): the caller then fails closed --
 * load refuses the chunk, save refuses with CEP_ALLOC -- so whether a row is
 * live never depends on an allocation succeeding. */
#ifdef CAVEWII_PRESERVE_TEST
static int s_test_fail_normalise;
void chunk_entities_test_fail_normalise(int n) { s_test_fail_normalise = n; }
#endif
static bool entity_row_beta_normalised(const nbt_node* comp, nbt_node** out) {
	*out = NULL;
	if(!entity_beta_normalise((nbt_node*)comp, false, NULL))
		return true;
#ifdef CAVEWII_PRESERVE_TEST
	if(s_test_fail_normalise > 0) {
		s_test_fail_normalise--;
		return false;
	}
#endif
	nbt_node* copy = nbt_clone((nbt_node*)comp);
	if(!copy)
		return false;
	bool oom = false;
	entity_beta_normalise(copy, true, &oom);
	if(oom) {
		nbt_free(copy);
		return false;
	}
	*out = copy;
	return true;
}
static bool entity_row_has_cavewii_key(const nbt_node* comp) {
	struct list_head* p;
	list_for_each(p, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(n && n->name && !strncmp(n->name, "CaveWii", 7))
			return true;
	}
	return false;
}
/* The pair build_entity writes on EVERY record it emits (CaveWiiType = the
 * kind, CaveWiiRuntimeId = source_id), each once. Unlike
 * entity_has_legacy_provenance this admits runtime id 0: CaveWii writes it
 * for a record that has no runtime identity yet (a death-journal drop, an
 * imported entity regenerated before it got one). */
static bool entity_has_cavewii_pair(const nbt_node* comp,
									const struct archived_entity* decoded) {
	const nbt_node *type = NULL, *runtime_id = NULL;
	struct list_head* p;
	list_for_each(p, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			continue;
		if(!strcmp(n->name, "CaveWiiType")) {
			if(type)
				return false;
			type = n;
		} else if(!strcmp(n->name, "CaveWiiRuntimeId")) {
			if(runtime_id)
				return false;
			runtime_id = n;
		}
	}
	uint32_t value;
	return type && type->type == TAG_INT
		&& type->payload.tag_int == (int32_t)decoded->kind && runtime_id
		&& read_u32(comp, "CaveWiiRuntimeId", &value)
		&& value == decoded->source_id;
}
static enum entity_row_admission entity_row_admit_exact(const nbt_node* comp,
	w_coord_t x, w_coord_t z, struct archived_entity* out) {
	/* DUPCLASS r3 (R29b #1): every allocation this probe makes -- the item
	 * record reads of an EntityItem's Item and a cart's cargo (twice for a
	 * pure-foreign row: decode, then the owned certificate), the deletion
	 * proof of a runtime-id-0 row, the Beta-normalisation copy in
	 * entity_row_admit -- surfaces as ROW_OOM: the load fails, the save fails
	 * with CEP_ALLOC. A failed read pins the stack, and a pin decided
	 * live/opaque before: skip-then-delete (or keep-and-append) on a guess. */
	bool oom = false;
	bool parsed = parse_entity(comp, x, z, out, &oom);
	if(oom)
		return ROW_OOM;
	if(!parsed)
		return ROW_REJECTED;
	if(entity_row_has_cavewii_key(comp)) {
		if(!entity_has_cavewii_pair(comp, out))
			return ROW_OPAQUE;
		if(out->source_id)
			return ROW_LIVE; /* paired legacy provenance: runtime-id owner */
		/* DUPCLASS r2 (R29 #2): runtime id 0 (a death-journal drop,
		 * death_drop_recovery.c) has no runtime identity for the save to
		 * match, so it is live only when the codec re-derives it byte for
		 * byte -- exactly the set-path ownership chunk_entities_preserve
		 * applies to it. Otherwise it stays opaque and verbatim. */
		if(out->kind == ARCHIVED_ENTITY_PRIMED_TNT
		   && out->data.primed_tnt.legacy_block_backed)
			return ROW_LIVE; /* released legacy schema: owned by its block
			                  * triple, unchanged by DUPCLASS (residual) */
		bool safe = entity_native_deletion_safe_oom(comp, out, &oom);
		return oom ? ROW_OOM : safe ? ROW_LIVE : ROW_OPAQUE;
	}
	struct archived_entity probe;
	bool owned = entity_beta_import_owned(comp, x, z, &probe, &oom);
	return oom ? ROW_OOM : owned ? ROW_LIVE : ROW_OPAQUE;
}
/* Same bytes in, same answer out: the loader and the save-side preserve both
 * judge a pure-foreign row by its Beta reading (entity_row_beta_normalised). */
static enum entity_row_admission entity_row_admit(const nbt_node* comp,
	w_coord_t x, w_coord_t z, struct archived_entity* out) {
	if(comp && comp->type == TAG_COMPOUND && comp->payload.tag_compound
	   && !entity_row_has_cavewii_key(comp)) {
		nbt_node* norm;
		if(!entity_row_beta_normalised(comp, &norm))
			return ROW_OOM;
		if(norm) {
			enum entity_row_admission a = entity_row_admit_exact(norm, x, z, out);
			nbt_free(norm);
			return a;
		}
	}
	return entity_row_admit_exact(comp, x, z, out);
}

bool chunk_entities_parse(const nbt_node* entities_list, w_coord_t chunk_x,
							  w_coord_t chunk_z, struct chunk_entities* out) {
	if(!out)
		return false;
	memset(out, 0, sizeof(*out));
	if(!entities_list)
		return true;
	if(entities_list->type != TAG_LIST || !entities_list->payload.tag_list)
		return true; /* malformed optional list must not make terrain unreadable */

	size_t candidates = 0;
	struct list_head* pos;
	list_for_each(pos, &entities_list->payload.tag_list->entry) {
		const nbt_node* entry = list_entry(pos, struct nbt_list, entry)->data;
		/* Only TAG_COMPOUND entries can be entities (Beta's writer emits nothing
		 * else), and parse_entity below rejects and skips every non-compound
		 * anyway. Not counting them bounds the candidate calloc by the size of
		 * the already-parsed compound subtree instead of the raw list length,
		 * so a corrupt/hostile list of tiny scalar entries can no longer
		 * amplify into a multi-MB transient allocation on the 24MB-MEM1 Wii
		 * (bug-hunt D2). The >=MAX fail-closed guard stays: too many REAL
		 * compounds still refuses the chunk rather than truncating. */
		if(!entry || entry->type != TAG_COMPOUND)
			continue;
		if(candidates >= CHUNK_ENTITY_ARCHIVE_READ_MAX)
			return false; /* fail closed: truncation would erase the unseen tail */
		candidates++;
	}
	if(candidates == 0)
		return true;
	out->entities = calloc(candidates, sizeof(*out->entities));
	if(!out->entities)
		return false;

	size_t opaque = 0;
	const char* opaque_id = NULL;
	list_for_each(pos, &entities_list->payload.tag_list->entry) {
		const nbt_node* comp = list_entry(pos, struct nbt_list, entry)->data;
		/* Mirror the counting skip so allocated slots always cover successes. */
		if(!comp || comp->type != TAG_COMPOUND)
			continue;
		/* DUPCLASS: admitted live iff CaveWii can write it back (see
		 * entity_row_admit); an unwritable row stays opaque and verbatim. */
		enum entity_row_admission a = entity_row_admit(comp, chunk_x, chunk_z,
			&out->entities[out->count]);
		if(a == ROW_OOM) { /* R29 #1: never admit or skip on a guess */
			free(out->entities);
			out->entities = NULL;
			out->count = 0;
			return false;
		}
		if(a == ROW_LIVE) {
			out->count++;
		} else if(a == ROW_OPAQUE) {
			if(!opaque++) {
				const nbt_node* id = find_child(comp, "id");
				opaque_id = id && id->type == TAG_STRING ? id->payload.tag_string : NULL;
			}
			memset(&out->entities[out->count], 0, sizeof(out->entities[0]));
		}
	}
	if(opaque) /* one line per chunk, counted */
		fprintf(stderr, "[entity_import] skipped unwritable rows=%zu id=%s chunk=(%d,%d)\n",
				opaque, opaque_id ? opaque_id : "?", (int)chunk_x, (int)chunk_z);
	if(out->count == 0) {
		free(out->entities);
		out->entities = NULL;
	}
	return true;
}

void chunk_entities_free(struct chunk_entities* entities) {
	if(!entities)
		return;
	free(entities->entities);
	entities->entities = NULL;
	entities->count = 0;
}

/* lava-aabb-0924/H3: the saved runtime identity of a record, exactly as the
 * parser admits it (read_u32: the CURRENT writer's TAG_LONG -- make_u32 has
 * emitted TAG_LONG since 34e50899, so every card on disk carries LONG -- and
 * the legacy TAG_INT of older archives). Zero / absent / out-of-range = no
 * identity, and the owner match falls back to Pos bytes. Before H3 the owner
 * comparison below honoured TAG_INT only, so against every real record the
 * runtime-id branch was dead: two entities at one exact position (an item
 * sink, same-tick death drops) made the chunk save fail closed (DUP_OWNER)
 * whenever the codec-complete fast path was defeated -- that chunk never
 * saved again. The ONE shared reader for both the linear reference scan and
 * the H2 owner index, so the two stay identical by construction. */
static bool owner_runtime_id(const nbt_node* rec, uint32_t* out) {
	uint32_t value;
	/* H5 (Opus H3 nit): read_u32 maps a legacy TAG_INT -1 to UINT32_MAX, the
	 * orphan-reference sentinel of the relation fields. A record carrying it
	 * as its OWN id has no identity either -- two such records must match by
	 * position, never collapse into one owner (DUP_OWNER). */
	if(!read_u32(rec, "CaveWiiRuntimeId", &value) || value == 0
	   || value == UINT32_MAX)
		return false;
	*out = value;
	return true;
}

/* IMP-ENTITY-PRESERVE: the position identity key is the FLOAT image of Pos.
 * Beta writes posX/posY/posZ as doubles [740c583 Entity.java:751
 * newDoubleNBTList], but archived_entity.pos (and the runtime) is float, so a
 * generated record carries (double)(float)saved. Comparing the raw double
 * bytes meant an imported Beta position a float cannot hold exactly (e.g.
 * 123.456789012) never found its own unchanged owner and the whole chunk save
 * failed closed (CEP_IMPORTED_UNMATCHED). Keying both sides by (float)value is
 * exactly the precision parse_entity admits, and is byte-identical to the old
 * key for every CaveWii-written (float-exact) record. Records whose Pos is not
 * three finite numbers have no key and never match by position, as before
 * (parse_entity rejects them anyway). */
#define OWNER_POS_KEY_BYTES 12
static bool owner_pos_key(const nbt_node* rec, uint8_t out[OWNER_POS_KEY_BYTES]) {
	const nbt_node* list = find_child(rec, "Pos");
	if(!list || list->type != TAG_LIST || !list->payload.tag_list)
		return false;
	size_t i = 0;
	struct list_head* p;
	list_for_each(p, &list->payload.tag_list->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(i >= 3 || !n)
			return false;
		double v;
		if(n->type == TAG_DOUBLE)
			v = n->payload.tag_double;
		else if(n->type == TAG_FLOAT)
			v = n->payload.tag_float;
		else
			return false;
		float f = (float)v;
		if(!isfinite(v) || !isfinite(f))
			return false;
		memcpy(out + 4 * i, &f, 4);
		i++;
	}
	return i == 3;
}

static bool entity_same_saved_owner(const nbt_node* a,const nbt_node* b) {
	const nbt_node* ai=find_child(a,"id"), *bi=find_child(b,"id");
	if(!ai || !bi || ai->type!=TAG_STRING || bi->type!=TAG_STRING
	   || strcmp(ai->payload.tag_string,bi->payload.tag_string)) return false;
	uint32_t ar, br;
	if(owner_runtime_id(a, &ar) && owner_runtime_id(b, &br)) return ar == br;
	uint8_t ka[OWNER_POS_KEY_BYTES], kb[OWNER_POS_KEY_BYTES];
	return owner_pos_key(a, ka) && owner_pos_key(b, kb)
		&& !memcmp(ka, kb, sizeof(ka));
}

/* IMP-ENTITY-PRESERVE: a generated double that is the float image of the
 * saved one is the codec's rendering of the SAME value; keep the saved bytes
 * so an unchanged imported entity keeps Beta's exact double. Lists (Pos,
 * Motion) qualify only when every element does. */
static bool double_value(const nbt_node* n, double* out) {
	if(!n || n->type != TAG_DOUBLE)
		return false;
	*out = n->payload.tag_double;
	return true;
}
static bool saved_double_is_image(const nbt_node* saved,
								  const nbt_node* generated) {
	double s, g;
	if(double_value(saved, &s) && double_value(generated, &g))
		return isfinite(s) && (double)(float)s == g;
	if(!saved || !generated || saved->type != TAG_LIST
	   || generated->type != TAG_LIST || !saved->payload.tag_list
	   || !generated->payload.tag_list)
		return false;
	struct list_head* ps = saved->payload.tag_list->entry.flink;
	struct list_head* pg = generated->payload.tag_list->entry.flink;
	size_t n = 0;
	while(ps != &saved->payload.tag_list->entry
		  && pg != &generated->payload.tag_list->entry) {
		if(!double_value(list_entry(ps, struct nbt_list, entry)->data, &s)
		   || !double_value(list_entry(pg, struct nbt_list, entry)->data, &g)
		   || !isfinite(s) || (double)(float)s != g)
			return false;
		ps = ps->flink;
		pg = pg->flink;
		n++;
	}
	return n > 0 && ps == &saved->payload.tag_list->entry
		&& pg == &generated->payload.tag_list->entry;
}

static bool beta_vector_shape(const nbt_node* n, nbt_type element_type,
							  size_t count) {
	if(!n || n->type != TAG_LIST || !n->payload.tag_list
	   || !n->payload.tag_list->data
	   || n->payload.tag_list->data->type != element_type)
		return false;
	size_t seen = 0;
	struct list_head* p;
	list_for_each(p, &n->payload.tag_list->entry) {
		const nbt_node* element = list_entry(p, struct nbt_list, entry)->data;
		if(!element || element->type != element_type || ++seen > count)
			return false;
	}
	return seen == count;
}

/* SAVE-C: an EntityItem's stack is owned whenever Beta's ItemStack reads it:
 * id (short) and Count (byte) present, Damage a short or absent (getShort ->
 * 0, ItemStack.java:103-108, NBTTagCompound.java:124-133). Extra keys (a
 * later version's "tag"/"ench", a Bukkit key) do not block it: Beta drops
 * them, CaveWii keeps them as an import template (item_nbt_capture) while the
 * stack fits one, and an unchanged row keeps its bytes. Damage stored as an
 * Int is a deliberate, signed-off difference: Beta's getShort cast throws
 * (ClassCastException) and the whole chunk fails to load; CaveWii reads the
 * Int's value and writes it back as Beta's Short (least loss, no crash). */
static bool beta_item_payload_owned(const nbt_node* item,
								struct item_data* decoded, bool* oom) {
	return beta_item_scalars_reconcilable(item) && parse_item(item, decoded, oom)
		&& !item_data_pinned(decoded);
}

/* IMP-ENTITY-PRESERVE: Beta EnumArt titles [740c583 EnumArt.java], kept
 * here (not entity_painting.c's table) so this codec stays free of live
 * entity code, like the rest of this file's hand-mirrored shapes. An unknown
 * title loads as Kebab in Beta and here, so it is NOT owned: the record keeps
 * its exact bytes through the preserving merge instead of being rewritten. */
static bool beta_art_title(const char* title) {
	static const char* const titles[] = {
		"Kebab", "Aztec", "Alban", "Aztec2", "Bomb", "Plant", "Wasteland",
		"Pool", "Courbet", "Sea", "Sunset", "Creebet", "Wanderer", "Graham",
		"Match", "Bust", "Stage", "Void", "SkullAndRoses", "Fighters",
		"Pointer", "Pigscene", "BurningSkull", "Skeleton", "DonkeyKong",
	};
	for(size_t i = 0; i < sizeof(titles) / sizeof(titles[0]); i++)
		if(!strcmp(title, titles[i]))
			return true;
	return false;
}

/* Chest-cart cargo [740c583 EntityMinecart.java:604-616]: one compound per
 * non-empty slot, `Slot` byte plus ItemStack.writeToNBT (id/Count/Damage).
 * Owned only when every element decoded to the canonical plain record
 * (nbt_record == 0: byte-identical to the codec's own encoding) in a unique
 * slot and no decoded slot lacks its element. */
static bool beta_cart_items_owned(const nbt_node* list,
								  const struct item_data* inventory,
								  size_t slots) {
	if(!list || list->type != TAG_LIST || !list->payload.tag_list)
		return false;
	bool seen[27] = {false};
	if(slots > sizeof(seen) / sizeof(seen[0]))
		return false;
	size_t elements = 0;
	struct list_head* p;
	list_for_each(p, &list->payload.tag_list->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || n->type != TAG_COMPOUND)
			return false;
		const nbt_node* slot = find_child(n, "Slot");
		if(!slot || slot->type != TAG_BYTE || slot->payload.tag_byte < 0
		   || (size_t)slot->payload.tag_byte >= slots
		   || seen[slot->payload.tag_byte])
			return false;
		const struct item_data* it = &inventory[slot->payload.tag_byte];
		if(!it->id || !it->count || item_data_pinned(it))
			return false;
		seen[slot->payload.tag_byte] = true;
		elements++;
	}
	size_t occupied = 0;
	for(size_t i = 0; i < slots; i++)
		occupied += inventory[i].id != 0 || inventory[i].count != 0;
	return occupied == elements;
}

/* IMP-ENTITY-PRESERVE: exact pure-Beta painting / minecart / boat records.
 * These are not EntityLiving: Beta never changes their Air from the
 * constructor value 300 (only EntityLiving.onEntityUpdate touches air
 * [740c583 Entity.java:57, EntityLiving.java:123-139]), and the codec's
 * canonical record omits Air for them, so any other value is not owned.
 * Health is not a Beta tag for these kinds. */
static bool beta_nonliving_owned(const nbt_node* comp, const char* id,
								 unsigned specific,
								 const struct archived_entity* decoded) {
	const nbt_node* air = find_child(comp, "Air");
	const nbt_node* fire = find_child(comp, "Fire");
	if(air->payload.tag_short != 300 || decoded->air != 300
	   || fire->payload.tag_short != decoded->fire)
		return false;
	if(decoded->kind == ARCHIVED_ENTITY_BOAT)
		return !strcmp(id, "Boat") && specific == 0
			&& decoded->data.boat.blast_damage == 0;
	if(decoded->kind == ARCHIVED_ENTITY_PAINTING) {
		const unsigned want = (1u << 13) | (1u << 14) | (1u << 15)
			| (1u << 16) | (1u << 17);
		if(strcmp(id, "Painting") || specific != want)
			return false;
		const struct archived_painting_state* ps = &decoded->data.painting;
		const nbt_node* motive = find_child(comp, "Motive");
		return find_child(comp, "Dir")->payload.tag_byte == ps->direction
			&& find_child(comp, "TileX")->payload.tag_int == ps->tile_x
			&& find_child(comp, "TileY")->payload.tag_int == ps->tile_y
			&& find_child(comp, "TileZ")->payload.tag_int == ps->tile_z
			&& motive->payload.tag_string
			&& strlen(motive->payload.tag_string) < sizeof(ps->art_name)
			&& !strcmp(motive->payload.tag_string, ps->art_name)
			&& beta_art_title(ps->art_name);
	}
	const struct archived_minecart_state* mc = &decoded->data.minecart;
	if(strcmp(id, "Minecart") || !(specific & (1u << 18)))
		return false;
	int32_t type = find_child(comp, "Type")->payload.tag_int;
	if(type < 0 || type > 2 || (uint8_t)type != mc->minecart_type
	   || mc->speed != 0.0f || mc->hx || mc->hz || mc->last_meta
	   || mc->occupied || mc->occupant_source_id || mc->blast_damage)
		return false;
	const size_t slots = sizeof(mc->inventory) / sizeof(mc->inventory[0]);
	if(type == 0) {
		for(size_t i = 0; i < slots; i++)
			if(mc->inventory[i].id || mc->inventory[i].count)
				return false;
		return specific == (1u << 18) && mc->push_x == 0.0f
			&& mc->push_z == 0.0f && mc->fuel == 0;
	}
	if(type == 1)
		return specific == ((1u << 18) | (1u << 22)) && mc->push_x == 0.0f
			&& mc->push_z == 0.0f && mc->fuel == 0
			&& beta_cart_items_owned(find_child(comp, "Items"),
									 mc->inventory, slots);
	/* Furnace cart: PushX/PushZ doubles narrowed to the float runtime field
	 * (the same admitted precision as Pos/Motion), Fuel short. */
	const nbt_node* px = find_child(comp, "PushX");
	const nbt_node* pz = find_child(comp, "PushZ");
	if(specific != ((1u << 18) | (1u << 19) | (1u << 20) | (1u << 21))
	   || !isfinite(px->payload.tag_double) || !isfinite(pz->payload.tag_double)
	   || (float)px->payload.tag_double != mc->push_x
	   || (float)pz->payload.tag_double != mc->push_z
	   || find_child(comp, "Fuel")->payload.tag_short != mc->fuel)
		return false;
	for(size_t i = 0; i < slots; i++)
		if(mc->inventory[i].id || mc->inventory[i].count)
			return false;
	return true;
}

/* Strict ownership for the exact pure-Beta records admitted from the recovered
 * world. Every admitted scalar is represented by archived_entity; duplicate or
 * wrong-type Beta tags remain outside this destructive set path.
 * SAVE-C: a tag Beta does not know (CraftBukkit's WorldUUIDMost/Least and
 * UUIDMost/Least, Bukkit.*, Dimension, MCEdit keys) does not block ownership.
 * Beta's Entity.readFromNBT reads only its own keys (Entity.java:843-874) and
 * ChunkLoader writes every entity as a fresh compound from writeToNBT
 * (ChunkLoader.java:150-165, Entity.java:829-841), so Beta drops them at the
 * first save. CaveWii keeps an unchanged row byte-for-byte (the retain plan)
 * and regenerates a changed one, as Beta does. CaveWii* keys are never
 * unknown: they are provenance and keep the legacy paths. */
static bool entity_beta_import_owned(const nbt_node* comp, w_coord_t x,
									 w_coord_t z,
									 struct archived_entity* decoded,
									 bool* oom) {
	if(!parse_entity(comp, x, z, decoded, oom) || decoded->source_id != 0)
		return false;
	const char* id = NULL;
	unsigned common = 0, specific = 0;
	/* DUPCLASS: EntityPigZombie's "Anger" (setShort, EntityPigZombie.java:
	 * 43-53) and EntitySlime's "Size" (setInteger, EntitySlime.java:48-58)
	 * are Beta keys only for those two classes; for any other id Beta
	 * ignores them like any unknown key. */
	const nbt_node* id_node = find_child(comp, "id");
	const char* pre_id = id_node && id_node->type == TAG_STRING
		? id_node->payload.tag_string : NULL;
	bool pig_zombie = pre_id && !strcmp(pre_id, "PigZombie");
	bool slime = pre_id && !strcmp(pre_id, "Slime");
	/* C35: EntityTNTPrimed's "Fuse" (setByte, EntityTNTPrimed.java:89-92)
	 * and EntityFallingSand's "Tile" (setByte, EntityFallingSand.java:94-97)
	 * are Beta keys only for those two classes. */
	bool tnt = pre_id && !strcmp(pre_id, "PrimedTnt");
	bool sand = pre_id && !strcmp(pre_id, "FallingSand");
	bool class_tag = false;
	struct list_head* p;
	list_for_each(p, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			return false;
		if((tnt && !strcmp(n->name, "Fuse"))
		   || (sand && !strcmp(n->name, "Tile"))) {
			if(n->type != TAG_BYTE || class_tag)
				return false;
			class_tag = true;
			continue;
		}
		unsigned bit = 0;
		nbt_type type = TAG_INVALID;
		if(!strcmp(n->name, "id")) { bit = 1u << 0; type = TAG_STRING; }
		else if(!strcmp(n->name, "Pos")) { bit = 1u << 1; type = TAG_LIST; }
		else if(!strcmp(n->name, "Motion")) { bit = 1u << 2; type = TAG_LIST; }
		else if(!strcmp(n->name, "Rotation")) { bit = 1u << 3; type = TAG_LIST; }
		else if(!strcmp(n->name, "FallDistance")) { bit = 1u << 4; type = TAG_FLOAT; }
		else if(!strcmp(n->name, "Fire")) { bit = 1u << 5; type = TAG_SHORT; }
		else if(!strcmp(n->name, "Air")) { bit = 1u << 6; type = TAG_SHORT; }
		else if(!strcmp(n->name, "OnGround")) { bit = 1u << 7; type = TAG_BYTE; }
		if(bit) {
			if(n->type != type || (common & bit))
				return false;
			common |= bit;
			if(bit == (1u << 0))
				id = n->payload.tag_string;
			continue;
		}

		bit = 0;
		if(!strcmp(n->name, "Health")) { bit = 1u << 0; type = TAG_SHORT; }
		else if(!strcmp(n->name, "Age")) { bit = 1u << 1; type = TAG_SHORT; }
		else if(!strcmp(n->name, "Item")) { bit = 1u << 2; type = TAG_COMPOUND; }
		else if(!strcmp(n->name, "HurtTime")) { bit = 1u << 3; type = TAG_SHORT; }
		else if(!strcmp(n->name, "DeathTime")) { bit = 1u << 4; type = TAG_SHORT; }
		else if(!strcmp(n->name, "AttackTime")) { bit = 1u << 5; type = TAG_SHORT; }
		else if(!strcmp(n->name, "powered")) { bit = 1u << 6; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Saddle")) { bit = 1u << 7; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Color")) { bit = 1u << 8; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Sheared")) { bit = 1u << 9; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Angry")) { bit = 1u << 10; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Sitting")) { bit = 1u << 11; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Owner")) { bit = 1u << 12; type = TAG_STRING; }
		/* IMP-ENTITY-PRESERVE: EntityPainting.writeEntityToNBT [740c583
		 * EntityPainting.java:210-216] and EntityMinecart.writeEntityToNBT
		 * [740c583 EntityMinecart.java:598-617]. EntityBoat writes none
		 * [740c583 EntityBoat.java:326]. */
		else if(!strcmp(n->name, "Dir")) { bit = 1u << 13; type = TAG_BYTE; }
		else if(!strcmp(n->name, "Motive")) { bit = 1u << 14; type = TAG_STRING; }
		else if(!strcmp(n->name, "TileX")) { bit = 1u << 15; type = TAG_INT; }
		else if(!strcmp(n->name, "TileY")) { bit = 1u << 16; type = TAG_INT; }
		else if(!strcmp(n->name, "TileZ")) { bit = 1u << 17; type = TAG_INT; }
		else if(!strcmp(n->name, "Type")) { bit = 1u << 18; type = TAG_INT; }
		else if(!strcmp(n->name, "PushX")) { bit = 1u << 19; type = TAG_DOUBLE; }
		else if(!strcmp(n->name, "PushZ")) { bit = 1u << 20; type = TAG_DOUBLE; }
		else if(!strcmp(n->name, "Fuel")) { bit = 1u << 21; type = TAG_SHORT; }
		else if(!strcmp(n->name, "Items")) { bit = 1u << 22; type = TAG_LIST; }
		/* ci-1101/41 item 12: EntityArrow.writeEntityToNBT
		 * (EntityArrow.java:236-243). */
		else if(!strcmp(n->name, "xTile")) { bit = 1u << 23; type = TAG_SHORT; }
		else if(!strcmp(n->name, "yTile")) { bit = 1u << 24; type = TAG_SHORT; }
		else if(!strcmp(n->name, "zTile")) { bit = 1u << 25; type = TAG_SHORT; }
		else if(!strcmp(n->name, "inTile")) { bit = 1u << 26; type = TAG_BYTE; }
		else if(!strcmp(n->name, "inData")) { bit = 1u << 27; type = TAG_BYTE; }
		else if(!strcmp(n->name, "shake")) { bit = 1u << 28; type = TAG_BYTE; }
		else if(!strcmp(n->name, "inGround")) { bit = 1u << 29; type = TAG_BYTE; }
		else if(!strcmp(n->name, "player")) { bit = 1u << 30; type = TAG_BYTE; }
		else if(pig_zombie && !strcmp(n->name, "Anger")) { bit = 1u << 31; type = TAG_SHORT; }
		else if(slime && !strcmp(n->name, "Size")) { bit = 1u << 31; type = TAG_INT; }
		else if(!strncmp(n->name, "CaveWii", 7)) return false;
		else continue; /* SAVE-C: a key Beta ignores (see above) */
		if(n->type != type || (specific & bit))
			return false;
		specific |= bit;
	}
	if(common != 0xffu || !id || !beta_vector_shape(find_child(comp, "Pos"), TAG_DOUBLE, 3)
	   || !beta_vector_shape(find_child(comp, "Motion"), TAG_DOUBLE, 3)
	   || !beta_vector_shape(find_child(comp, "Rotation"), TAG_FLOAT, 2))
		return false;
	const nbt_node* on_ground = find_child(comp, "OnGround");
	if(on_ground->payload.tag_byte != 0 && on_ground->payload.tag_byte != 1)
		return false;
	const nbt_node* fall = find_child(comp, "FallDistance");
	if(!isfinite(fall->payload.tag_float) || fall->payload.tag_float < 0.0f
	   || fall->payload.tag_float > ARCHIVED_FALL_DISTANCE_MAX
	   || fall->payload.tag_float != decoded->fall_distance)
		return false;

	if(decoded->kind == ARCHIVED_ENTITY_ITEM) {
		if(strcmp(id, "Item") || specific != 0x7u)
			return false;
		const nbt_node* health = find_child(comp, "Health");
		const nbt_node* age = find_child(comp, "Age");
		if(health->payload.tag_short <= 0 || health->payload.tag_short > 5
		   || health->payload.tag_short != decoded->health
		   || age->payload.tag_short < 0
		   || age->payload.tag_short > ARCHIVED_ITEM_AGE_MAX
		   || age->payload.tag_short != decoded->data.item.age)
			return false;
		struct item_data exact;
		return beta_item_payload_owned(find_child(comp, "Item"), &exact, oom);
	}
	if(decoded->kind == ARCHIVED_ENTITY_PAINTING
	   || decoded->kind == ARCHIVED_ENTITY_MINECART
	   || decoded->kind == ARCHIVED_ENTITY_BOAT)
		return beta_nonliving_owned(comp, id, specific, decoded);
	/* ci-1101/41 item 12: parse_entity admits a CaveWii-tag-free arrow only
	 * through beta_arrow_record_exact, which already proves every value
	 * decodes losslessly; the certificate re-checks the exact tag set. */
	if(decoded->kind == ARCHIVED_ENTITY_ARROW)
		return !strcmp(id, "Arrow") && specific == 0x7f800000u
			&& beta_arrow_record_exact(comp);
	/* C35 IMPPROJ: exact pure-Beta PrimedTnt / FallingSand / Snowball. The
	 * common Fire/Air travel through the runtime unchanged (SAVE-C, the
	 * carts' and arrows' rule). Entity.readFromNBT zeroes a Motion
	 * component above 10 (Entity.java:851-862) where the runtime would keep
	 * it, so such a row is not owned (kept verbatim). */
	if(decoded->kind == ARCHIVED_ENTITY_PRIMED_TNT
	   || decoded->kind == ARCHIVED_ENTITY_FALLING_SAND
	   || decoded->kind == ARCHIVED_ENTITY_SNOWBALL) {
		const nbt_node* motion = find_child(comp, "Motion");
		struct list_head* q;
		list_for_each(q, &motion->payload.tag_list->entry) {
			double m = list_entry(q, struct nbt_list, entry)->data
				->payload.tag_double;
			if(!(fabs(m) <= 10.0))
				return false;
		}
	}
	if(decoded->kind == ARCHIVED_ENTITY_PRIMED_TNT) {
		/* Fuse -128..80 (parse_entity); a negative byte is its Beta
		 * reading 0 (EntityTNTPrimed.java:67,96). */
		const struct archived_primed_tnt_state* t = &decoded->data.primed_tnt;
		int8_t fuse = find_child(comp, "Fuse")->payload.tag_byte;
		return tnt && specific == 0 && class_tag && !t->explosion_pending
			&& !t->legacy_block_backed && (fuse < 0 ? 0 : fuse) == t->fuse;
	}
	if(decoded->kind == ARCHIVED_ENTITY_FALLING_SAND)
		/* parse_entity admits Tile 0 (dies on its first update,
		 * EntityFallingSand.java:55-59) and the default-placement blocks
		 * (beta_default_place_block); the byte reads & 0xff (:101). */
		return sand && specific == 0 && class_tag
			&& (uint8_t)find_child(comp, "Tile")->payload.tag_byte
				== decoded->data.falling_sand.block_id;
	if(decoded->kind == ARCHIVED_ENTITY_SNOWBALL) {
		/* xTile/yTile/zTile/inTile/shake/inGround (bits 23-26, 28, 29),
		 * EntitySnowball.java:236-244; since r2 any stuck (inGround 1) or
		 * shaking state is carried by the runtime (:124-150).
		 */
		if(strcmp(id, "Snowball") || specific != 0x37800000u
		   || decoded->data.egg.owner_source_id != UINT32_MAX
		   || decoded->data.egg.age != 0)
			return false;
		/* r2: any values, carried by the runtime; an inGround byte other
		 * than 0/1 (Beta reads `== 1`) would be rewritten, so it is not
		 * owned. */
		const struct archived_egg_state* g = &decoded->data.egg;
		int8_t ground = find_child(comp, "inGround")->payload.tag_byte;
		return find_child(comp, "xTile")->payload.tag_short == g->x_tile
			&& find_child(comp, "yTile")->payload.tag_short == g->y_tile
			&& find_child(comp, "zTile")->payload.tag_short == g->z_tile
			&& (uint8_t)find_child(comp, "inTile")->payload.tag_byte == g->in_tile
			&& (uint8_t)find_child(comp, "shake")->payload.tag_byte == g->shake
			&& (ground == 0 || ground == 1) && (ground == 1) == g->in_ground;
	}
	if(decoded->kind != ARCHIVED_ENTITY_MONSTER
	   || (strcmp(id, "Creeper") && strcmp(id, "Zombie")
		   && strcmp(id, "Skeleton") && strcmp(id, "Chicken")
		   && strcmp(id, "Spider") && strcmp(id, "Cow")
		   && strcmp(id, "Squid") && strcmp(id, "Pig")
		   && strcmp(id, "Sheep") && strcmp(id, "Wolf")
		   /* DUPCLASS: the rest of Beta's living mobs; Ghast and Giant write
		    * only EntityLiving's tags (EntityGhast.java, EntityGiantZombie.java
		    * have no writeEntityToNBT). */
		   && strcmp(id, "PigZombie") && strcmp(id, "Slime")
		   && strcmp(id, "Ghast") && strcmp(id, "Giant")))
		return false;
	unsigned required = (1u << 0) | (1u << 3) | (1u << 4) | (1u << 5);
	bool creeper = !strcmp(id, "Creeper");
	unsigned expected = required;
	if(!strcmp(id, "Pig"))
		expected |= 1u << 7;
	else if(!strcmp(id, "Sheep"))
		expected |= (1u << 8) | (1u << 9);
	else if(!strcmp(id, "Wolf"))
		expected |= (1u << 10) | (1u << 11) | (1u << 12);
	else if(!strcmp(id, "PigZombie") || !strcmp(id, "Slime"))
		expected |= 1u << 31;
	if((creeper && specific != expected
		&& specific != (expected | (1u << 6)))
	   || (!creeper && specific != expected))
		return false;
	const nbt_node* fire = find_child(comp, "Fire");
	const nbt_node* air = find_child(comp, "Air");
	const nbt_node* hurt = find_child(comp, "HurtTime");
	const nbt_node* death = find_child(comp, "DeathTime");
	const nbt_node* attack = find_child(comp, "AttackTime");
	if(fire->payload.tag_short < -1
	   || fire->payload.tag_short > MOB_LAVA_FIRE_TICKS
	   || fire->payload.tag_short != decoded->data.monster.fire_time
	   || air->payload.tag_short < MOB_DROWN_AIR_THRESHOLD
	   || air->payload.tag_short > MOB_AIR_MAX
	   || air->payload.tag_short != decoded->data.monster.air
	   || hurt->payload.tag_short != decoded->data.monster.hurt_time
	   || death->payload.tag_short != decoded->data.monster.death_time
	   || attack->payload.tag_short != decoded->data.monster.attack_time)
		return false;
	if(creeper) {
		const nbt_node* powered = find_child(comp, "powered");
		return !powered || powered->payload.tag_byte == 0
			|| powered->payload.tag_byte == 1;
	}
	if(!strcmp(id, "Pig")) {
		const nbt_node* saddle = find_child(comp, "Saddle");
		return (saddle->payload.tag_byte == 0 || saddle->payload.tag_byte == 1)
			&& decoded->data.monster.saddled
				== (saddle->payload.tag_byte != 0);
	}
	if(!strcmp(id, "Sheep")) {
		const nbt_node* color = find_child(comp, "Color");
		const nbt_node* sheared = find_child(comp, "Sheared");
		return color->payload.tag_byte >= 0 && color->payload.tag_byte <= 15
			&& (sheared->payload.tag_byte == 0 || sheared->payload.tag_byte == 1)
			&& decoded->data.monster.fleece_color
				== (uint8_t)color->payload.tag_byte
			&& decoded->data.monster.sheared
				== (sheared->payload.tag_byte != 0);
	}
	if(!strcmp(id, "Wolf")) {
		const nbt_node* angry = find_child(comp, "Angry");
		const nbt_node* sitting = find_child(comp, "Sitting");
		const nbt_node* owner = find_child(comp, "Owner");
		return (angry->payload.tag_byte == 0 || angry->payload.tag_byte == 1)
			&& (sitting->payload.tag_byte == 0
				|| sitting->payload.tag_byte == 1)
			&& owner->payload.tag_string
			&& strlen(owner->payload.tag_string)
				< sizeof(decoded->data.monster.wolf_owner)
			&& decoded->data.monster.wolf_angry
				== (angry->payload.tag_byte != 0)
			&& decoded->data.monster.wolf_sitting
				== (sitting->payload.tag_byte != 0)
			&& !strcmp(decoded->data.monster.wolf_owner,
				owner->payload.tag_string);
	}
	if(!strcmp(id, "PigZombie"))
		return find_child(comp, "Anger")->payload.tag_short
			== decoded->data.monster.anger;
	if(!strcmp(id, "Slime")) {
		/* parse_entity maps Size 0/1/3 to the three CaveWii slime ids;
		 * any other size has no exact runtime form. */
		int32_t size = find_child(comp, "Size")->payload.tag_int;
		int32_t mid = decoded->data.monster.monster_id;
		return (size == 0 && mid == MONSTER_SLIME_SMALL)
			|| (size == 1 && mid == MONSTER_SLIME_MEDIUM)
			|| (size == 3 && mid == MONSTER_SLIME_BIG);
	}
	return specific == required;
}

/* CaveWiiType and CaveWiiRuntimeId were introduced together by the original
 * archive writer (34e50899). Only that exact pair is provenance: an arbitrary
 * CaveWii-prefixed field must not let malformed imported state escape the
 * strict recovery classifier. */
static bool entity_has_legacy_provenance(
	const nbt_node* comp, const struct archived_entity* decoded) {
	if(!decoded || decoded->source_id == 0)
		return false;
	const nbt_node *type = NULL, *runtime_id = NULL;
	struct list_head* p;
	list_for_each(p, &comp->payload.tag_compound->entry) {
		const nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			continue;
		if(!strcmp(n->name, "CaveWiiType")) {
			if(type)
				return false;
			type = n;
		} else if(!strcmp(n->name, "CaveWiiRuntimeId")) {
			if(runtime_id)
				return false;
			runtime_id = n;
		}
	}
	if(!type || type->type != TAG_INT
	   || type->payload.tag_int != (int32_t)decoded->kind || !runtime_id)
		return false;
	uint32_t value;
	return read_u32(comp, "CaveWiiRuntimeId", &value)
		&& value != 0 && value == decoded->source_id;
}

/* Deleting a native record is safe only when the runtime codec accounts for
 * every byte. Otherwise absence might hide unknown state or a lost identity. */
/* java-load-1023: the Beta-named short tags that pre-fix CaveWii writers
 * emitted as TAG_INT (see add_short_clamped). Item: Age. Monster: AttackTime,
 * HurtTime, Air, DeathTime. A legacy record differs from today's encoding ONLY
 * in those tags' type byte (same names, order and value). */
static bool legacy_int_tag(enum archived_entity_kind kind, const char* name) {
	if(kind == ARCHIVED_ENTITY_ITEM)
		return !strcmp(name, "Age");
	if(kind == ARCHIVED_ENTITY_MONSTER)
		return !strcmp(name, "AttackTime") || !strcmp(name, "HurtTime")
			|| !strcmp(name, "Air") || !strcmp(name, "DeathTime");
	return false;
}

/* Rewrite a lossless clone of a fresh encoding into a historical shape:
 * int_tags turns legacy_int_tag()s back into TAG_INT with the same value;
 * strip_air removes the item's common Air scalar. int_tags also drops the
 * monster's Beta sheep/slime tags (Sheared, Color, Size) that pre-fix
 * records never had. */
static void legacy_shape(nbt_node* rec, enum archived_entity_kind kind,
						 bool int_tags, bool strip_air) {
	struct list_head *p, *next;
	list_for_each_safe(p, next, &rec->payload.tag_compound->entry) {
		struct nbt_list* w = list_entry(p, struct nbt_list, entry);
		nbt_node* n = w->data;
		if(!n || !n->name)
			continue;
		if((strip_air && !strcmp(n->name, "Air"))
		   || (int_tags && kind == ARCHIVED_ENTITY_MONSTER
			   && (!strcmp(n->name, "Sheared") || !strcmp(n->name, "Color")
				   || !strcmp(n->name, "Size")))) {
			list_del(p); nbt_free(n); free(w); continue;
		}
		if(int_tags && n->type == TAG_SHORT && legacy_int_tag(kind, n->name)) {
			int32_t v = n->payload.tag_short;
			n->type = TAG_INT;
			n->payload.tag_int = v;
		}
	}
}

/* ci-1101/41 item 12: the pre-fix CaveWii arrow tag pair <-> Beta's.
 * to_legacy: player (byte) -> CaveWiiFromPlayer (byte), shake (byte) ->
 * CaveWiiShakeTicks (int); otherwise the reverse. Same position, same value.
 * Returns false only on OOM (the record may then be half-renamed and must be
 * discarded by the caller). */
static bool arrow_rename_tags(nbt_node* rec, bool to_legacy) {
	struct list_head* p;
	list_for_each(p, &rec->payload.tag_compound->entry) {
		nbt_node* n = list_entry(p, struct nbt_list, entry)->data;
		if(!n || !n->name)
			continue;
		const char* to = NULL;
		nbt_type type = n->type;
		int32_t value = 0;
		if(to_legacy && !strcmp(n->name, "player") && n->type == TAG_BYTE) {
			to = "CaveWiiFromPlayer";
			value = n->payload.tag_byte;
		} else if(to_legacy && !strcmp(n->name, "shake")
				  && n->type == TAG_BYTE) {
			to = "CaveWiiShakeTicks";
			type = TAG_INT;
			value = n->payload.tag_byte;
		} else if(!to_legacy && !strcmp(n->name, "CaveWiiFromPlayer")
				  && n->type == TAG_BYTE) {
			to = "player";
			value = n->payload.tag_byte;
		} else if(!to_legacy && !strcmp(n->name, "CaveWiiShakeTicks")
				  && n->type == TAG_INT) {
			to = "shake";
			type = TAG_BYTE;
			value = n->payload.tag_int < 0 ? 0
				: (n->payload.tag_int > ARROW_SHAKE_TICKS ? ARROW_SHAKE_TICKS
														  : n->payload.tag_int);
		}
		if(!to)
			continue;
		size_t len = strlen(to) + 1;
		char* name = malloc(len);
		if(!name)
			return false;
		memcpy(name, to, len);
		free(n->name);
		n->name = name;
		n->type = type;
		if(type == TAG_INT)
			n->payload.tag_int = value;
		else
			n->payload.tag_byte = (int8_t)value;
	}
	return true;
}

static bool entity_native_deletion_safe_oom(const nbt_node* old,
	struct archived_entity* decoded, bool* oom) {
	struct chunk_entities one={.entities=decoded,.count=1};
	void* arena=NULL;
	struct nbt_list* list=chunk_entities_build(&one,&arena);
	nbt_node* exact=item_nbt_clone_lossless(old);
	if(!list || !exact) *oom = true;
	bool same=list && exact && !list_empty(&list->entry)
		&& item_nbt_equal_checked(exact,list_entry(list->entry.flink,struct nbt_list,entry)->data, oom);
	/* save-enc-1030: every build before it wrote the legacy footprint (the
	 * wolf/pig/pig-zombie/creeper tags on every monster, an empty cart Items
	 * list typed TAG_COMPOUND). Those records are still byte-proven against
	 * that exact encoding, and the historical variants below are rewrites of
	 * it -- they all predate save-enc-1030. Kinds the footprint does not
	 * touch encode identically either way and reuse `list`. */
	void* legacy_arena=NULL;
	struct nbt_list* base=list;
	bool footprint_kind = decoded->kind == ARCHIVED_ENTITY_MONSTER
		|| decoded->kind == ARCHIVED_ENTITY_MINECART;
	if(!same && list && footprint_kind) {
		base=chunk_entities_build_ex(&one,&legacy_arena,true);
		if(!base) *oom = true;
		same=base && exact && !list_empty(&base->entry)
			&& item_nbt_equal_checked(exact,list_entry(base->entry.flink,struct nbt_list,entry)->data, oom);
	}
	/* Released native schemas that predate the current encoding, each proven
	 * by rewriting a freshly encoded clone into that exact historical shape; no
	 * other mismatch is deletion-safe:
	 *  - pre-java-load-1023 records wrote the legacy_int_tag()s as TAG_INT and
	 *    had no Beta sheep "Sheared"/"Color" or slime "Size" (CaveWii* copies
	 *    and the monster id carried that state);
	 *  - one released Item schema (int Age) predates the common Air scalar.
	 *    The no-Air check is also kept for a short Age (the pre-existing
	 *    "current encoding minus Air" proof the preserve/storm tests pin). */
	bool item = decoded->kind == ARCHIVED_ENTITY_ITEM;
	bool monster = decoded->kind == ARCHIVED_ENTITY_MONSTER;
	/* SAVE-C: every non-mob kind gained the common Air scalar (items before,
	 * carts/boats/paintings/arrows/throwables with SAVE-C); a record written
	 * without it is proven by the strip_air variant below. */
	bool legacy_kind = true;
	/* The variants run over BOTH encodings: the legacy footprint is the true
	 * historical base, and the current one keeps every pre-existing proof
	 * (fixtures that rewrite the current encoding into an old shape). Either
	 * way the whole record is still re-derived from `decoded` byte for byte,
	 * so no unaccounted state can be deleted. */
	struct nbt_list* bases[2] = {list, base != list ? base : NULL};
	for(int b = 0; !same && b < 2; b++)
	for(int variant = 0; !same && legacy_kind && bases[b]
		&& !list_empty(&bases[b]->entry) && variant < 3; variant++) {
		bool int_tags = variant != 1;
		bool strip_air = variant != 0;
		if(strip_air && (monster || find_child(old, "Air")))
			continue;
		if(!strip_air && !item && !monster)
			continue; /* int_tags rewrites only item/mob tags */
		nbt_node* legacy = item_nbt_clone_lossless(
			list_entry(bases[b]->entry.flink, struct nbt_list, entry)->data);
		if(!legacy) { *oom = true; break; }
		legacy_shape(legacy, decoded->kind, int_tags, strip_air);
		same = item_nbt_equal_checked(old, legacy, oom);
		nbt_free(legacy);
	}
	/* ci-1101/41 item 12: the arrow schema before Beta's player/shake names
	 * (CaveWiiFromPlayer byte, CaveWiiShakeTicks int, same positions). */
	if(!same && list && !list_empty(&list->entry)
	   && decoded->kind == ARCHIVED_ENTITY_ARROW) {
		nbt_node* legacy = item_nbt_clone_lossless(
			list_entry(list->entry.flink, struct nbt_list, entry)->data);
		if(legacy) {
			if(arrow_rename_tags(legacy, true)) {
				/* SAVE-C: that schema also predates the common Air. */
				if(!find_child(old, "Air"))
					legacy_shape(legacy, decoded->kind, false, true);
				same = item_nbt_equal_checked(old, legacy, oom);
			} else *oom = true;
			nbt_free(legacy);
		} else *oom = true;
	}
	/* C35: the snowball schema before Beta's six tile tags (and, before
	 * SAVE-C, the common Air), otherwise this exact encoding. */
	if(!same && list && !list_empty(&list->entry)
	   && decoded->kind == ARCHIVED_ENTITY_SNOWBALL) {
		nbt_node* legacy = item_nbt_clone_lossless(
			list_entry(list->entry.flink, struct nbt_list, entry)->data);
		if(legacy) {
			static const char* const beta_tile_tags[] = {
				"xTile", "yTile", "zTile", "inTile", "shake", "inGround",
			};
			struct list_head *p, *next;
			list_for_each_safe(p, next, &legacy->payload.tag_compound->entry) {
				struct nbt_list* w = list_entry(p, struct nbt_list, entry);
				for(size_t k = 0; w->data && w->data->name && k < 6; k++)
					if(!strcmp(w->data->name, beta_tile_tags[k])) {
						list_del(p); nbt_free(w->data); free(w);
						break;
					}
			}
			if(!find_child(old, "Air"))
				legacy_shape(legacy, decoded->kind, false, true);
			same = item_nbt_equal_checked(old, legacy, oom);
			nbt_free(legacy);
		} else *oom = true;
	}
	nbt_free(exact);chunk_entities_build_free(arena);
	chunk_entities_build_free(legacy_arena);
	return same;
}

static bool entity_native_deletion_safe(const nbt_node* old,
	struct archived_entity* decoded) {
	return entity_native_deletion_safe_oom(old, decoded, &s_deletion_proof_oom);
}

/* lava-aabb-0924/H1: last fail-closed exit taken (see the header). Written on
 * the saving (server) thread, read on main by the heartbeat: relaxed atomic. */
static uint32_t s_preserve_last_fail = CEP_NONE;
enum chunk_entities_preserve_fail chunk_entities_preserve_last_fail(void) {
	return (enum chunk_entities_preserve_fail)__atomic_load_n(
		&s_preserve_last_fail, __ATOMIC_RELAXED);
}
static void preserve_note_fail(enum chunk_entities_preserve_fail why) {
	__atomic_store_n(&s_preserve_last_fail, (uint32_t)why, __ATOMIC_RELAXED);
}
#define PRESERVE_FAIL(why) do { preserve_note_fail(why); goto fail; } while(0)

/* ---- lava-aabb-0924/H2: O(n log n) owner search for the preserving merge ----
 *
 * The merge below used to find each old record's generated owner by scanning
 * the WHOLE generated list with entity_same_saved_owner (two nbt_dump_binary
 * mallocs per pair): O(n_old * n_generated) pairs, measured 3.7 s for a 4096-
 * record chunk on PC (tests/test_autosave_entity_storm.c) -- the autosave
 * stall candidate. This index reproduces entity_same_saved_owner EXACTLY:
 *   match(a, n) := id strings equal
 *                  && (both carry a nonzero CaveWiiRuntimeId (owner_runtime_id:
 *                      TAG_LONG or legacy TAG_INT, H3)
 *                        ? the ids are equal
 *                        : owner_pos_key(a) == owner_pos_key(n), both
 *                          present -- the float image of Pos, IMP-ENTITY-
 *                          PRESERVE)
 * Every generated record contributes up to two keys: a RID key when it has a
 * nonzero runtime id, and a POS key (FNV-1a 64 of its 12-byte float Pos key,
 * flagged with whether the record ALSO has a runtime id). An old record probes
 * the RID range when it has a runtime id, then the POS range restricted to
 * records WITHOUT one (or, without a runtime id of its own, the whole POS
 * range); every POS hash hit is verified byte-for-byte before it counts, so a
 * hash collision can only cost a verify, never a false match. The search stops
 * at the second confirmed match: the merge fails closed there anyway.
 *
 * Scratch: ONE malloc of (2 * generated count) keys, 40 bytes each (5.2 MB at
 * CHUNK_ENTITY_ARCHIVE_WRITE_MAX, freed before the merge returns); nothing is
 * retained across saves. If that malloc fails the merge falls back to the
 * linear reference scan (identical output, only slower) -- no new failure
 * mode. tests/test_entity_preserve_equiv.c proves the two paths emit identical
 * bytes and identical fail sub-codes on randomized and adversarial input. */
enum { OWNER_KEY_RID = 0, OWNER_KEY_POS = 1 };
struct owner_key {
	const nbt_node* node; /* the generated record */
	const char* id;       /* its id string (TAG_STRING payload, non-NULL) */
	uint64_t hash;        /* POS: FNV-1a 64 of owner_pos_key */
	uint32_t len;         /* POS: OWNER_POS_KEY_BYTES */
	uint32_t rid;         /* RID: the nonzero CaveWiiRuntimeId (owner_runtime_id) */
	uint32_t gen_index;   /* position in `generated` == current->entities[] */
	uint8_t kind;         /* OWNER_KEY_RID / OWNER_KEY_POS */
	uint8_t has_rid;      /* POS: the record ALSO carries a nonzero runtime id */
};
struct owner_index {
	struct owner_key* keys;
	size_t count;
	bool reference; /* no index: the linear entity_same_saved_owner scan */
};
struct owner_match {
	size_t count; /* confirmed owners found, saturates at 2 */
	size_t index; /* generated index of the FIRST confirmed owner */
	const nbt_node* node;
};

#ifdef CAVEWII_PRESERVE_TEST
/* Review fix (3): with this set every POS key hashes to one constant, so every
 * probe walks the whole equal-range and is decided by the byte verify alone --
 * the collision path the equivalence test must also prove. */
static bool s_preserve_test_constant_hash;
void chunk_entities_preserve_test_constant_hash(bool on) {
	s_preserve_test_constant_hash = on;
}
#endif
/* Review fix (4): index scratch mallocs that failed and fell back to the
 * linear reference scan (identical output, quadratic time). Heartbeat
 * "save_idx_fb"; relaxed atomic, saving thread writes, main reads. */
static uint32_t s_preserve_index_fallback_n;
uint32_t chunk_entities_preserve_index_fallbacks(void) {
	return __atomic_load_n(&s_preserve_index_fallback_n, __ATOMIC_RELAXED);
}
static uint64_t owner_fnv1a(const uint8_t* p, size_t n) {
#ifdef CAVEWII_PRESERVE_TEST
	if(s_preserve_test_constant_hash)
		return UINT64_C(0x5eed5eed5eed5eed);
#endif
	uint64_t h = UINT64_C(14695981039346656037);
	for(size_t i = 0; i < n; i++) {
		h ^= p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}
/* The id string exactly as entity_same_saved_owner reads it; NULL never
 * matches anything (that function returns false for a non-string id). */
static const char* owner_id_string(const nbt_node* rec) {
	const nbt_node* id = find_child(rec, "id");
	return id && id->type == TAG_STRING ? id->payload.tag_string : NULL;
}
/* The same nonzero-runtime-id gate entity_same_saved_owner applies (H3: one
 * shared reader, TAG_LONG or legacy TAG_INT). */
static bool owner_rid(const nbt_node* rec, uint32_t* out) {
	return owner_runtime_id(rec, out);
}
/* Key order without the has_rid tail: an equal-range probe over this order
 * finds every candidate; has_rid is filtered while walking the range. */
static int owner_key_core_cmp(const struct owner_key* a,
							  const struct owner_key* b) {
	int c = strcmp(a->id, b->id);
	if(c)
		return c;
	if(a->kind != b->kind)
		return a->kind < b->kind ? -1 : 1;
	if(a->kind == OWNER_KEY_RID)
		return a->rid < b->rid ? -1 : a->rid > b->rid;
	if(a->len != b->len)
		return a->len < b->len ? -1 : 1;
	if(a->hash != b->hash)
		return a->hash < b->hash ? -1 : 1;
	return 0;
}
static int owner_key_qsort_cmp(const void* x, const void* y) {
	const struct owner_key *a = x, *b = y;
	int c = owner_key_core_cmp(a, b);
	if(c)
		return c;
	if(a->has_rid != b->has_rid)
		return a->has_rid < b->has_rid ? -1 : 1;
	return a->gen_index < b->gen_index ? -1 : a->gen_index > b->gen_index;
}
static bool owner_index_build(struct owner_index* idx,
							  const nbt_node* generated) {
	idx->keys = NULL;
	idx->count = 0;
	idx->reference = false;
	size_t n = 0;
	struct list_head* q;
	list_for_each(q, &generated->payload.tag_list->entry)
		n++;
	if(!n)
		return true;
	if(n > SIZE_MAX / (2 * sizeof(*idx->keys)))
		return false;
	idx->keys = malloc(2 * n * sizeof(*idx->keys));
	if(!idx->keys)
		return false;
	uint32_t gi = 0;
	list_for_each(q, &generated->payload.tag_list->entry) {
		const nbt_node* rec = list_entry(q, struct nbt_list, entry)->data;
		const char* id = owner_id_string(rec);
		if(id) {
			uint32_t rid = 0;
			bool has = owner_rid(rec, &rid);
			if(has)
				idx->keys[idx->count++] = (struct owner_key) {
					.node = rec, .id = id, .rid = rid, .gen_index = gi,
					.kind = OWNER_KEY_RID,
				};
			/* A record without a float Pos key never matches by position in
			 * entity_same_saved_owner either: no key. */
			uint8_t key[OWNER_POS_KEY_BYTES];
			if(owner_pos_key(rec, key))
				idx->keys[idx->count++] = (struct owner_key) {
					.node = rec, .id = id, .gen_index = gi,
					.kind = OWNER_KEY_POS, .has_rid = has,
					.len = OWNER_POS_KEY_BYTES,
					.hash = owner_fnv1a(key, sizeof(key)),
				};
		}
		gi++;
	}
	qsort(idx->keys, idx->count, sizeof(*idx->keys), owner_key_qsort_cmp);
	return true;
}
static void owner_index_free(struct owner_index* idx) {
	free(idx->keys);
	idx->keys = NULL;
	idx->count = 0;
}
/* First key whose core order is >= probe (lower bound). */
static size_t owner_index_lower(const struct owner_index* idx,
								const struct owner_key* probe) {
	size_t lo = 0, hi = idx->count;
	while(lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if(owner_key_core_cmp(&idx->keys[mid], probe) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}
static void owner_match_add(struct owner_match* m, size_t index,
							const nbt_node* node) {
	if(m->count == 0) {
		m->index = index;
		m->node = node;
	}
	if(m->count < 2)
		m->count++;
}
/* Owners of `old` among `generated` -- count (saturating at 2) and the first
 * one. The reference path is the pre-H2 scan, kept verbatim as the oracle. */
static void owner_search(const struct owner_index* idx, const nbt_node* old,
						 const nbt_node* generated, struct owner_match* m) {
	m->count = 0;
	m->index = 0;
	m->node = NULL;
	if(idx->reference) {
		struct list_head* q;
		size_t index = 0;
		list_for_each(q, &generated->payload.tag_list->entry) {
			const nbt_node* n = list_entry(q, struct nbt_list, entry)->data;
			if(entity_same_saved_owner(old, n)) {
				owner_match_add(m, index, n);
				if(m->count >= 2)
					return;
			}
			index++;
		}
		return;
	}
	const char* id = owner_id_string(old);
	if(!id)
		return;
	uint32_t rid = 0;
	bool has = owner_rid(old, &rid);
	if(has) {
		struct owner_key probe = {.id = id, .kind = OWNER_KEY_RID, .rid = rid};
		for(size_t k = owner_index_lower(idx, &probe); k < idx->count; k++) {
			const struct owner_key* e = &idx->keys[k];
			if(owner_key_core_cmp(e, &probe) != 0)
				break;
			owner_match_add(m, e->gen_index, e->node); /* exact key */
			if(m->count >= 2)
				return;
		}
	}
	uint8_t key[OWNER_POS_KEY_BYTES];
	if(!owner_pos_key(old, key))
		return;
	struct owner_key probe = {.id = id, .kind = OWNER_KEY_POS,
							  .len = OWNER_POS_KEY_BYTES,
							  .hash = owner_fnv1a(key, sizeof(key))};
	for(size_t k = owner_index_lower(idx, &probe); k < idx->count; k++) {
		const struct owner_key* e = &idx->keys[k];
		if(owner_key_core_cmp(e, &probe) != 0)
			break;
		/* Both sides carry a runtime id: entity_same_saved_owner decides by
		 * the ids alone (already probed above), never by position. */
		if(has && e->has_rid)
			continue;
		uint8_t g[OWNER_POS_KEY_BYTES];
		if(!owner_pos_key(e->node, g) || memcmp(g, key, sizeof(g)))
			continue; /* hash collision: verified, not counted */
		owner_match_add(m, e->gen_index, e->node);
		if(m->count >= 2)
			break;
	}
}

/* ---- IMP-ENTITY-PRESERVE: keep unchanged pure-Beta rows byte-for-byte ----
 *
 * The imported SET path below replaces every owned Beta row with the codec's
 * canonical record. That is correct but not lossless: the codec holds Pos,
 * Motion and PushX/PushZ as float, so an untouched imported entity would have
 * Beta's exact doubles rounded on its first save. Here an old pure-Beta row
 * is KEPT verbatim when some generated record is the codec's own encoding of
 * that row's decode: build(decode(old)) == build(current[i]) byte-for-byte,
 * with the runtime id zeroed on both sides (an imported row has none). The
 * owned certificate (entity_beta_import_owned) already proves decode(old)
 * captures every tag of old up to that admitted float precision, so reloading
 * the kept row yields exactly current[i]'s persisted state -- with Beta's
 * doubles intact. A current entity that another current record names as a
 * relation (arrow/egg owner, cart occupant) is never retained, because the
 * kept row carries no runtime id for that relation to resolve against.
 * Each pairing consumes one generated record, so identical duplicates pair
 * one-to-one. Any allocation failure just skips retention (the plain set
 * rewrite is still correct): no new failure mode. */
struct retain_key {
	uint64_t hash;
	struct buffer bytes;
	size_t gen_index;
	bool taken;
};
static int retain_key_cmp(const void* x, const void* y) {
	const struct retain_key *a = x, *b = y;
	if(a->hash != b->hash)
		return a->hash < b->hash ? -1 : 1;
	if(a->bytes.len != b->bytes.len)
		return a->bytes.len < b->bytes.len ? -1 : 1;
	return a->gen_index < b->gen_index ? -1 : a->gen_index > b->gen_index;
}
static int u32_cmp(const void* x, const void* y) {
	uint32_t a = *(const uint32_t*)x, b = *(const uint32_t*)y;
	return a < b ? -1 : a > b;
}
static bool retain_kind(enum archived_entity_kind kind) {
	return kind == ARCHIVED_ENTITY_ITEM || kind == ARCHIVED_ENTITY_MONSTER
		|| kind == ARCHIVED_ENTITY_MINECART || kind == ARCHIVED_ENTITY_BOAT
		|| kind == ARCHIVED_ENTITY_PAINTING
		/* C35: an imported TNT/faller/snowball not yet ticked (and so
		 * re-encoding identically) keeps its exact Beta bytes too. */
		|| kind == ARCHIVED_ENTITY_PRIMED_TNT
		|| kind == ARCHIVED_ENTITY_FALLING_SAND
		|| kind == ARCHIVED_ENTITY_SNOWBALL;
}
/* Canonical bytes of one record with its runtime id zeroed. */
static struct buffer retain_encode(const struct archived_entity* e) {
	struct buffer out = {0};
	struct archived_entity copy = *e;
	copy.source_id = 0;
	/* save-enc-1030: this compares a decoded saved row against the runtime
	 * at the float precision both share (an imported Beta double is only
	 * admitted to the runtime as its float image); exact doubles would make
	 * an unchanged Beta row look moved. */
	copy.has_pos_d = copy.has_vel_d = false;
	struct chunk_entities one = {.entities = &copy, .count = 1};
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(&one, &arena);
	if(list && !list_empty(&list->entry))
		out = nbt_dump_binary(
			list_entry(list->entry.flink, struct nbt_list, entry)->data);
	chunk_entities_build_free(arena);
	return out;
}
/* keep[j] = true for each old row j (in `rows` order) to keep verbatim;
 * matched[i] = true for each generated record it stands for. */
static void imported_retain_plan(const nbt_node* rows,
	const struct chunk_entities* current, w_coord_t x, w_coord_t z,
	bool* keep, bool* matched) {
	size_t m = current->count;
	if(!m)
		return;
	uint32_t* refs = malloc(3 * m * sizeof(*refs));
	struct retain_key* keys = calloc(m, sizeof(*keys));
	size_t nrefs = 0, nkeys = 0;
	if(!refs || !keys)
		goto done;
	for(size_t i = 0; i < m; i++) {
		const struct archived_entity* e = &current->entities[i];
		if(e->kind == ARCHIVED_ENTITY_ARROW && e->data.arrow.owner_source_id)
			refs[nrefs++] = e->data.arrow.owner_source_id;
		if((e->kind == ARCHIVED_ENTITY_EGG || e->kind == ARCHIVED_ENTITY_SNOWBALL
			|| e->kind == ARCHIVED_ENTITY_FIREBALL)
		   && e->data.egg.owner_source_id)
			refs[nrefs++] = e->data.egg.owner_source_id;
		if(e->kind == ARCHIVED_ENTITY_MINECART
		   && e->data.minecart.occupant_source_id)
			refs[nrefs++] = e->data.minecart.occupant_source_id;
	}
	qsort(refs, nrefs, sizeof(*refs), u32_cmp);
	for(size_t i = 0; i < m; i++) {
		const struct archived_entity* e = &current->entities[i];
		if(!retain_kind(e->kind) || matched[i]
		   || (e->source_id && nrefs
			   && bsearch(&e->source_id, refs, nrefs, sizeof(*refs), u32_cmp)))
			continue;
		struct buffer b = retain_encode(e);
		if(!b.data)
			continue;
		keys[nkeys++] = (struct retain_key) {
			.hash = owner_fnv1a(b.data, b.len), .bytes = b, .gen_index = i,
		};
	}
	qsort(keys, nkeys, sizeof(*keys), retain_key_cmp);
	size_t j = 0;
	struct list_head* p;
	list_for_each(p, &rows->payload.tag_list->entry) {
		const nbt_node* old = list_entry(p, struct nbt_list, entry)->data;
		struct archived_entity decoded;
		size_t row = j++;
		/* A read that failed for lack of memory only skips retention (the
		 * row is regenerated from its live entity, as when `keep` itself
		 * could not be allocated); it never decides live/opaque here. */
		bool oom = false;
		if(!parse_entity(old, x, z, &decoded, &oom) || !retain_kind(decoded.kind)
		   || !entity_beta_import_owned(old, x, z, &decoded, &oom) || oom)
			continue;
		struct buffer b = retain_encode(&decoded);
		if(!b.data)
			continue;
		uint64_t h = owner_fnv1a(b.data, b.len);
		size_t lo = 0, hi = nkeys;
		while(lo < hi) { /* first key with (hash, len) >= (h, b.len) */
			size_t mid = lo + (hi - lo) / 2;
			if(keys[mid].hash < h
			   || (keys[mid].hash == h && keys[mid].bytes.len < b.len))
				lo = mid + 1;
			else
				hi = mid;
		}
		for(size_t k = lo; k < nkeys && keys[k].hash == h
			&& keys[k].bytes.len == b.len; k++) {
			if(keys[k].taken || memcmp(keys[k].bytes.data, b.data, b.len))
				continue;
			keys[k].taken = true;
			keep[row] = true;
			matched[keys[k].gen_index] = true;
			break;
		}
		buffer_free(&b);
	}
done:
	for(size_t k = 0; keys && k < nkeys; k++)
		buffer_free(&keys[k].bytes);
	free(keys);
	free(refs);
}

static nbt_node* chunk_entities_preserve_impl(const nbt_node* original,
	const nbt_node* generated,const struct chunk_entities* current,
	bool native, w_coord_t x, w_coord_t z, bool reference) {
	/* Review fix (7): the sub-code describes THIS call (CEP_NONE on success),
	 * and the no-original clone reports its own OOM. */
	preserve_note_fail(CEP_NONE);
	s_deletion_proof_oom = false;
	if(!original) {
		nbt_node* fresh = nbt_clone((nbt_node*)generated);
		if(!fresh) preserve_note_fail(CEP_CLONE);
		return fresh;
	}
	if(original->type!=TAG_LIST || generated->type!=TAG_LIST) {
		preserve_note_fail(CEP_LIST_TYPE); return NULL;
	}
	if(current) {
		size_t count = 0;
		struct list_head* row;
		list_for_each(row, &generated->payload.tag_list->entry) count++;
		if(count != current->count) {
			preserve_note_fail(CEP_COUNT_MISMATCH); return NULL;
		}
	}
	if(native && current) {
		/* Native runtime IDs can be remapped at reload, and journal drops can
			 * share a position. Regenerate only after byte-proving that every old
			 * record is fully described by the codec. Unknown fields fail this
			 * proof and take the preserving merge below. The enclosing chunk
			 * still performs its whole-record no-op comparison. */
		bool complete=true;
		struct list_head* p;
		list_for_each(p,&original->payload.tag_list->entry) {
			const nbt_node* old=list_entry(p,struct nbt_list,entry)->data;
			struct archived_entity decoded;
			enum entity_row_admission a = entity_row_admit(old,x,z,&decoded);
			if(a == ROW_OOM) { preserve_note_fail(CEP_ALLOC); return NULL; }
			if(a != ROW_LIVE || !entity_native_deletion_safe(old,&decoded)) {
				complete=false;break;
			}
		}
		/* save-enc-1030: an empty list that stays empty keeps its stored bytes
		 * verbatim (an unchanged chunk is never re-encoded); only a list that
		 * changes takes the Beta empty-list type 1. */
		if(complete) return nbt_clone((nbt_node*)(list_empty(&original->payload.tag_list->entry)
			&& list_empty(&generated->payload.tag_list->entry) ? original : generated));
	}
	/* Destructive import reconciliation is all-or-nothing for runtime-admitted
	 * originals. Mixing owned and unowned rows would let an unowned Pos match
	 * consume an owned row's generated entity. Rows that are not live
	 * (parse-rejected, or DUPCLASS-opaque: unwritable, entity_row_admit) never
	 * reached the runtime; they coexist and stay verbatim. A live pure-foreign
	 * row is owned by construction, so the old fail-closed import cohort
	 * (CEP_IMPORT_COHORT) can no longer arise. */
	bool imported_set = !native && current;
	if(imported_set) {
		struct list_head* p;
		list_for_each(p, &original->payload.tag_list->entry) {
			const nbt_node* old = list_entry(p, struct nbt_list, entry)->data;
			struct archived_entity decoded;
			enum entity_row_admission a = entity_row_admit(old, x, z, &decoded);
			if(a == ROW_OOM) { preserve_note_fail(CEP_ALLOC); return NULL; }
			if(a != ROW_LIVE)
				continue;
			if(!entity_row_has_cavewii_key(old))
				continue; /* DUPCLASS invariant: live + pure foreign == owned
				           * (of its Beta reading, entity_row_admit) */
			/* Imported chunks retain their foreign chunk-level marker after the
			 * first save, but their admitted rows are now canonical CaveWii NBT.
			 * Admit those rows to the same set only after exact byte proof; this
			 * gives cold saves convergence without discarding legacy extensions. */
			/* R29 #2: the same pair predicate admission uses (a live id-0
			 * row is byte-provable by construction, see entity_row_admit). */
			if(entity_has_cavewii_pair(old, &decoded)
			   && entity_native_deletion_safe(old, &decoded))
				continue;
			imported_set = false;
			break;
		}
	}
	if(s_deletion_proof_oom) { preserve_note_fail(CEP_ALLOC); return NULL; }
	nbt_node* out=nbt_clone((nbt_node*)original);
	if(!out) { preserve_note_fail(CEP_CLONE); return NULL; }
	bool* matched = NULL;
	bool* keep = NULL; /* IMP-ENTITY-PRESERVE: imported rows kept verbatim */
	/* H2: the owner index (one scratch block, freed on every exit below). A
	 * failed scratch malloc degrades to the linear reference scan -- same
	 * output, no new failure mode. */
	struct owner_index idx = {0};
	if(reference || !owner_index_build(&idx, generated)) {
		owner_index_free(&idx);
		if(!reference) /* review fix (4): the fallback is counted, not silent */
			__atomic_fetch_add(&s_preserve_index_fallback_n, 1u, __ATOMIC_RELAXED);
		idx.reference = true;
	}
	if(current) {
		size_t generated_count = 0;
		struct list_head* count_pos;
		list_for_each(count_pos, &generated->payload.tag_list->entry)
			generated_count++;
		if(generated_count != current->count)
			PRESERVE_FAIL(CEP_COUNT_MISMATCH);
		if(current->count) {
			matched = calloc(current->count, sizeof(*matched));
			if(!matched)
				PRESERVE_FAIL(CEP_ALLOC);
		}
	}
	if(imported_set && matched) {
		size_t rows = 0;
		struct list_head* r;
		list_for_each(r, &out->payload.tag_list->entry)
			rows++;
		keep = rows ? calloc(rows, sizeof(*keep)) : NULL;
		if(keep) /* allocation failure only skips retention */
			imported_retain_plan(out, current, x, z, keep, matched);
	}
	size_t row_index = 0;
	struct list_head *p,*next;
	list_for_each_safe(p,next,&out->payload.tag_list->entry) {
		struct nbt_list* owner=list_entry(p,struct nbt_list,entry);
		nbt_node* old=owner->data;
		size_t row = row_index++;
		struct archived_entity decoded;
		/* DUPCLASS: only a live row can be claimed; an opaque one (never
		 * admitted) is kept byte-for-byte below like a parse-rejected one. */
		enum entity_row_admission admitted = entity_row_admit(old, x, z, &decoded);
		if(admitted == ROW_OOM)
			PRESERVE_FAIL(CEP_ALLOC);
		bool parsed = admitted == ROW_LIVE;
		if(parsed && !native && !entity_row_has_cavewii_key(old)) {
			/* DUPCLASS 2/2: a live row stored with a shape Beta reads
			 * differently (repeated key, superseded cargo slot, unknown
			 * Motive) is its Beta reading from here on; it was never kept by
			 * the retain plan (not owned as stored), so the set path
			 * regenerates it like Beta's fresh ChunkLoader compound. */
			nbt_node* norm;
			if(!entity_row_beta_normalised(old, &norm))
				PRESERVE_FAIL(CEP_ALLOC);
			if(norm) {
				nbt_free(old);
				owner->data = old = norm;
			}
		}
		if(imported_set && parsed && keep && keep[row])
			continue; /* unchanged pure-Beta row: exact bytes, exact doubles */
		if(imported_set && parsed) {
			/* The complete current snapshot owns this exact Beta record as part
			 * of a SET. Position is not identity: movement, pickup/death and two
			 * identical-position items all remove the old rows here. */
			list_del(p); nbt_free(old); free(owner); continue;
		}
		/* Unknown/unparseable/unwritable records were never admitted to
		 * runtime. Preserve their bytes and never let a coincident position
		 * claim them. */
		if(!parsed)
			continue;
		/* DUPCLASS r3 (R29b #2): a live runtime-id-0 CaveWii row (a
		 * death-journal drop) was admitted ONLY because the codec re-derives
		 * it byte for byte (entity_row_admit), so the complete snapshot owns
		 * it on its own, exactly as the imported set (above) and the native
		 * path (entity_native_deletion_safe) do: its row is removed and, if
		 * its entity still exists, the snapshot's record is appended below
		 * (unmatched). This no longer depends on every OTHER row allowing
		 * the set: before, a second CaveWii row with a runtime id and an
		 * extra key turned the set off and a collected drop refused the save
		 * (CEP_IMPORTED_UNMATCHED), and drops sharing a spot (a death
		 * scatters several) hit DUP_OWNER: with no runtime id it could only
		 * be matched by position, which is not identity. Legacy block-backed
		 * primed TNT is not byte-proven and keeps its owner match (unchanged
		 * residual). */
		if(!native && current && decoded.source_id == 0
		   && entity_row_has_cavewii_key(old)
		   && !(decoded.kind == ARCHIVED_ENTITY_PRIMED_TNT
				&& decoded.data.primed_tnt.legacy_block_backed)) {
			list_del(p); nbt_free(old); free(owner); continue;
		}
		/* H2: indexed owner search (see owner_search). The pre-H2 scan failed
		 * DUP_OWNER at the second owner, or at the FIRST one when there is no
		 * current snapshot; generated count == current->count was checked
		 * above, so a found index always addresses current->entities[]. */
		struct owner_match m;
		owner_search(&idx, old, generated, &m);
		if(m.count && (!current || m.count > 1))
			PRESERVE_FAIL(CEP_DUP_OWNER);
		const nbt_node* candidate = m.count ? m.node : NULL;
		const struct archived_entity* runtime
			= m.count ? &current->entities[m.index] : NULL;
		size_t candidate_index = m.index;
		struct list_head* q;
		if(!candidate) {
			if(native && current) {
				if(!entity_native_deletion_safe(old,&decoded))
					PRESERVE_FAIL(s_deletion_proof_oom ? CEP_ALLOC : CEP_NATIVE_UNSAFE);
				/* An explicit native snapshot authoritatively removes known
				 * departed/dead owners. Unknown owners remain byte-preserved. */
				list_del(p); nbt_free(old); free(owner); continue;
			}
			/* A parse-admitted imported record with unaccounted fields may have
			 * moved. Keeping it and appending the current record would duplicate
			 * one owner; deleting it could lose unknown state. Fail closed. */
			PRESERVE_FAIL(CEP_IMPORTED_UNMATCHED);
		}
		if(matched[candidate_index]) PRESERVE_FAIL(CEP_DUP_OWNER);
		matched[candidate_index]=true;
		/* java-load-1023 (review r1): a legacy native CaveWii monster gets its
		 * Beta-named sheep/slime tags (Sheared/Color/Size) in the SAME rewrite
		 * that turns its legacy int timers into shorts, inserted at the codec's
		 * own position (after the candidate's preceding sibling). The record
		 * thereby becomes exactly the current encoding; skipping them would
		 * leave a mixed shape that neither entity_native_deletion_safe proof
		 * admits, so a later death/departure would fail the save closed
		 * (CEP_NATIVE_UNSAFE). Foreign (imported) records keep their schema. */
		bool inject_beta = parsed && runtime->kind == ARCHIVED_ENTITY_MONSTER
			&& entity_has_legacy_provenance(old, &decoded);
		/* ci-1101/41 item 12: OUR pre-fix arrow record takes Beta's
		 * player/shake names in place first, so the value refresh below
		 * reaches them (it only rewrites tags the candidate also has). */
		if(parsed && runtime->kind == ARCHIVED_ENTITY_ARROW
		   && entity_has_legacy_provenance(old, &decoded)
		   && !arrow_rename_tags(old, false))
			PRESERVE_FAIL(CEP_ALLOC);
		const char* prev_name = NULL;
		list_for_each(q,&candidate->payload.tag_compound->entry) {
			nbt_node* n=list_entry(q,struct nbt_list,entry)->data;
			const char* this_prev = prev_name;
			prev_name = n->name;
			const nbt_node* saved=find_child(old,n->name);
			if(!saved && inject_beta && n->name
			   && (!strcmp(n->name, "Sheared") || !strcmp(n->name, "Color")
				   || !strcmp(n->name, "Size"))) {
				struct list_head* after = &old->payload.tag_compound->entry;
				struct list_head* r;
				list_for_each(r, &old->payload.tag_compound->entry) {
					nbt_node* o = list_entry(r, struct nbt_list, entry)->data;
					if(this_prev && o && o->name && !strcmp(o->name, this_prev)) {
						after = r;
						break;
					}
				}
				struct nbt_list* w = malloc(sizeof(*w));
				if(!w) PRESERVE_FAIL(CEP_ALLOC);
				w->data = nbt_clone(n);
				if(!w->data) { free(w); PRESERVE_FAIL(CEP_ALLOC); }
				if(after == &old->payload.tag_compound->entry)
					list_add_tail(&w->entry, after);
				else
					list_add_head(&w->entry, after);
				continue;
			}
			/* Imported entities keep their existing schema; CaveWii-only
			 * bookkeeping is not injected during a lossless rewrite. */
			if(!saved) continue;
			nbt_node* replacement=NULL;
			if(!strcmp(n->name,"Items") && runtime->kind==ARCHIVED_ENTITY_MINECART)
				replacement=item_nbt_write_list(saved,runtime->data.minecart.inventory,27,false);
			else if(!strcmp(n->name,"Item") && runtime->kind==ARCHIVED_ENTITY_ITEM) {
				struct item_data before;
				bool before_oom = false; /* only id/Count/Damage are read below */
				if(!parse_item(saved,&before,&before_oom)) PRESERVE_FAIL(CEP_ITEM_PARSE);
				if(item_data_pinned(&runtime->data.item.item)) {
					if(before.id!=runtime->data.item.item.id || before.count!=runtime->data.item.item.count
					   || before.durability!=runtime->data.item.item.durability)
						PRESERVE_FAIL(CEP_PINNED_MISMATCH);
					replacement=item_nbt_clone_lossless(saved);
				} else {
					replacement=calloc(1,sizeof(*replacement));
					if(replacement && !item_nbt_emit(replacement,&runtime->data.item.item,-1)) {
						free(replacement); replacement=NULL;
					}
				}
			} else if(saved_double_is_image(saved,n)) {
				continue; /* IMP-ENTITY-PRESERVE: keep Beta's exact double */
			} else replacement=nbt_clone(n);
			/* save-enc-1030: an empty list of OUR record is written the Beta
			 * way, element type 1 (NBTTagList.java:25-31); item_nbt_write_list
			 * keeps the saved sentinel type, which pre-save-enc-1030 records
			 * had as TAG_COMPOUND. Imported records keep their own bytes. */
			if(replacement && replacement->type == TAG_LIST
			   && replacement->payload.tag_list
			   && replacement->payload.tag_list->data
			   && list_empty(&replacement->payload.tag_list->entry)
			   && entity_has_legacy_provenance(old, &decoded))
				replacement->payload.tag_list->data->type = TAG_BYTE;
			if(!item_nbt_replace(old,n->name,replacement)) PRESERVE_FAIL(CEP_REPLACE);
		}
		/* save-enc-1030: a pre-save-enc-1030 native monster record carries
		 * the old fixed footprint (Angry/Sitting/Owner/Saddle/Anger/powered on
		 * every monster). The loop above only rewrites tags the candidate
		 * has, so drop each of those six the current encoding no longer
		 * writes for this monster -- otherwise a stale "powered"/"Saddle"
		 * would survive and a non-wolf would keep wolf tags forever. Only
		 * OUR records (paired legacy provenance) are touched; imported ones
		 * keep their schema. */
		if(parsed && runtime->kind == ARCHIVED_ENTITY_MONSTER
		   && entity_has_legacy_provenance(old, &decoded)) {
			static const char* const footprint[] = {
				"Angry", "Sitting", "Owner", "Saddle", "Anger", "powered",
			};
			for(size_t k = 0; k < sizeof(footprint) / sizeof(*footprint); k++) {
				if(find_child(candidate, footprint[k]))
					continue;
				struct list_head *r, *rn;
				list_for_each_safe(r, rn, &old->payload.tag_compound->entry) {
					struct nbt_list* w = list_entry(r, struct nbt_list, entry);
					if(w->data && w->data->name
					   && !strcmp(w->data->name, footprint[k])) {
						list_del(r); nbt_free(w->data); free(w);
					}
				}
			}
		}
	}
	size_t generated_index=0;
	list_for_each(p,&generated->payload.tag_list->entry) {
		nbt_node* n=list_entry(p,struct nbt_list,entry)->data;
		bool found=current ? matched[generated_index] : false;
		if(!found) {
			struct nbt_list* w=malloc(sizeof(*w));
			if(!w) PRESERVE_FAIL(CEP_ALLOC);
			w->data=nbt_clone(n);
			if(!w->data) { free(w); PRESERVE_FAIL(CEP_ALLOC); }
			list_add_tail(&w->entry,&out->payload.tag_list->entry);
		}
		generated_index++;
	}
	/* save-enc-1030: an EMPTY Entities list is written with element type 1,
	 * as Beta's NBTTagList.writeTagContents does for every empty list
	 * [McBetaCpp/srcorigjava NBTTagList.java:25-31] -- including the list a
	 * chunk is left with after every entity departed from a typed list. */
	if(!list_empty(&out->payload.tag_list->entry)) out->payload.tag_list->data->type=TAG_COMPOUND;
	else if(out->payload.tag_list->data
		&& !list_empty(&original->payload.tag_list->entry)) out->payload.tag_list->data->type=TAG_BYTE;
	free(matched);
	free(keep);
	owner_index_free(&idx);
	return out;
fail:
	free(matched); free(keep); owner_index_free(&idx); nbt_free(out); return NULL;
}

bool chunk_entities_fresh_valid(const nbt_node* generated,
	const struct chunk_entities* current, w_coord_t x, w_coord_t z) {
	if(!current || (current->count && !current->entities)) return false;
	nbt_node named = *generated;
	named.name = "Entities";
	struct buffer bytes = nbt_dump_binary(&named);
	if(!bytes.data) return false;
	nbt_node* tree = nbt_parse(bytes.data, bytes.len);
	buffer_free(&bytes);
	if(!tree) return false;
	struct chunk_entities back = {0};
	bool ok = chunk_entities_parse(tree, x, z, &back) && back.count == current->count;
	for(size_t i = 0; ok && i < current->count; i++) {
		const struct archived_entity *a = &current->entities[i], *b = &back.entities[i];
		ok = a->kind == b->kind && a->source_id == b->source_id
			&& !memcmp(a->pos, b->pos, sizeof a->pos);
		if(ok && a->kind == ARCHIVED_ENTITY_ITEM)
			ok = !item_data_pinned(&a->data.item.item)
				&& a->data.item.item.id == b->data.item.item.id
				&& a->data.item.item.count == b->data.item.item.count
				&& a->data.item.item.durability == b->data.item.item.durability
				&& a->data.item.item.nbt_record == b->data.item.item.nbt_record;
		if(ok && a->kind == ARCHIVED_ENTITY_MINECART)
			for(size_t j = 0; ok && j < 27; j++) {
				const struct item_data *aa = &a->data.minecart.inventory[j],
					*bb = &b->data.minecart.inventory[j];
				ok = !item_data_pinned(aa) && aa->id == bb->id
					&& aa->count == bb->count && aa->durability == bb->durability
					&& aa->nbt_record == bb->nbt_record;
			}
	}
	chunk_entities_free(&back);
	nbt_free(tree);
	return ok;
}

nbt_node* chunk_entities_preserve(const nbt_node* original,
	const nbt_node* generated, const struct chunk_entities* current,
	bool native, w_coord_t x, w_coord_t z) {
	return chunk_entities_preserve_impl(original, generated, current, native,
										x, z, false);
}
nbt_node* chunk_entities_preserve_reference(const nbt_node* original,
	const nbt_node* generated, const struct chunk_entities* current,
	bool native, w_coord_t x, w_coord_t z) {
	return chunk_entities_preserve_impl(original, generated, current, native,
										x, z, true);
}
void chunk_entities_preserve_test_reset_fail(void) {
	preserve_note_fail(CEP_NONE);
}
