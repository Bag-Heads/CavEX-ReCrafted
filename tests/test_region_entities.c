/* Full Level.Entities .mcr round trip for every runtime entity kind. */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "cNBT/list.h"
#include "entity/combat.h"
#include "entity/monsters_object.h"
#include "item/item_nbt.h"
#include "network/entity_archive.h"
#include "network/region_archive.h"
#include "network/server_world.h"
#include "network/tile_entities_nbt.h"
#include "platform/mem2.h"

static char s_fixture_TMP_WORLD[128]; /* was #define TMP_WORLD='test_region_entities_tmp' (a literal) */
#define TMP_WORLD s_fixture_TMP_WORLD
#define IDS_SIZE (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
#define NIB_SIZE (IDS_SIZE / 2)
#define HM_SIZE (CHUNK_SIZE * CHUNK_SIZE)

static int feq(float a, float b) {
	return fabsf(a - b) < 1.0e-5f;
}

static nbt_node* child_named(nbt_node* comp, const char* name) {
	assert(comp && comp->type == TAG_COMPOUND);
	struct list_head* pos;
	list_for_each(pos, &comp->payload.tag_compound->entry) {
		nbt_node* child = list_entry(pos, struct nbt_list, entry)->data;
		if(child && child->name && strcmp(child->name, name) == 0)
			return child;
	}
	return NULL;
}

static size_t child_named_count(nbt_node* comp, const char* name) {
	assert(comp && comp->type == TAG_COMPOUND);
	size_t count = 0;
	struct list_head* pos;
	list_for_each(pos, &comp->payload.tag_compound->entry) {
		nbt_node* child = list_entry(pos, struct nbt_list, entry)->data;
		if(child && child->name && strcmp(child->name, name) == 0)
			count++;
	}
	return count;
}

static nbt_node* list_compound_at(struct nbt_list* list, size_t index) {
	size_t current = 0;
	struct list_head* pos;
	list_for_each(pos, &list->entry) {
		if(current++ == index)
			return list_entry(pos, struct nbt_list, entry)->data;
	}
	return NULL;
}

static size_t nbt_list_count(const nbt_node* list) {
	assert(list && list->type == TAG_LIST && list->payload.tag_list);
	size_t count = 0;
	struct list_head* pos;
	list_for_each(pos, &list->payload.tag_list->entry)
		count++;
	return count;
}

static bool beta_common_name(const char* name) {
	return !strcmp(name, "id") || !strcmp(name, "Pos")
		|| !strcmp(name, "Motion") || !strcmp(name, "Rotation")
		|| !strcmp(name, "FallDistance") || !strcmp(name, "Fire")
		|| !strcmp(name, "Air") || !strcmp(name, "OnGround");
}

/* Convert this codec's record into the exact pure-Beta shapes present in the
 * recovered world. The arena still owns removed links/nodes; this test only
 * changes which links are reachable from the compound. */
static void make_beta_record(nbt_node* compound, bool item) {
	assert(compound && compound->type == TAG_COMPOUND);
	const char* id = child_named(compound, "id")->payload.tag_string;
	/* java-load-1023: the codec now writes Beta's own sheep "Color"/"Sheared"
	 * beside the CaveWii* copies; the keep-filter below drops the copies. */
	if(!item && !strcmp(id, "Sheep"))
		assert(child_named(compound, "Color")
			&& child_named(compound, "Sheared"));
	/* Reuse a CaveWii-only scalar as Beta Entity.Air before dropping the other
	 * extensions, avoiding test-only heap ownership beside the builder arena. */
	nbt_node* air = child_named(compound, "Air");
	if(!air)
		air = child_named(compound, "CaveWiiType");
	assert(air);
	air->name = "Air";
	air->type = TAG_SHORT;
	air->payload.tag_short = 300;

	struct list_head *pos, *next;
	list_for_each_safe(pos, next, &compound->payload.tag_compound->entry) {
		nbt_node* child = list_entry(pos, struct nbt_list, entry)->data;
		bool keep = child && child->name && beta_common_name(child->name);
		if(item)
			keep = keep || !strcmp(child->name, "Health")
				|| !strcmp(child->name, "Age")
				|| !strcmp(child->name, "Item");
		else
			keep = keep || !strcmp(child->name, "Health")
				|| !strcmp(child->name, "HurtTime")
				|| !strcmp(child->name, "DeathTime")
				|| !strcmp(child->name, "AttackTime")
				|| (!strcmp(id, "Pig") && !strcmp(child->name, "Saddle"))
				|| (!strcmp(id, "Sheep")
					&& (!strcmp(child->name, "Color")
						|| !strcmp(child->name, "Sheared")))
				|| (!strcmp(id, "Wolf")
					&& (!strcmp(child->name, "Angry")
						|| !strcmp(child->name, "Sitting")
						|| !strcmp(child->name, "Owner")));
		if(!keep)
			list_del(pos);
	}

	child_named(compound, "Fire")->payload.tag_short = -1;
	if(item) {
		nbt_node* age = child_named(compound, "Age");
		assert(age);
		age->type = TAG_SHORT;
		age->payload.tag_short = 101;
	} else {
		const char* names[] = {"HurtTime", "DeathTime", "AttackTime"};
		for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			nbt_node* timer = child_named(compound, names[i]);
			assert(timer);
			timer->type = TAG_SHORT;
		}
	}
}

/* DUPCLASS (FABLE-DUPCLASS-1111): a row CaveWii cannot write back is never
 * admitted to the runtime (entity_archive.c entity_row_admit). The loader
 * leaves it out, and a save keeps it byte-for-byte next to every admitted
 * row and never refuses -- so nothing can be taken from it and come back.
 * (Before DUPCLASS such a row was admitted and every save of its chunk
 * failed closed: the root of the R25b duplication class.) */
static void assert_unwritable_opaque(nbt_node* old_node, nbt_node* row) {
	size_t rows = nbt_list_count(old_node);
	struct chunk_entities live = {0};
	assert(chunk_entities_parse(old_node, 0, 0, &live));
	assert(live.count == rows - 1);
	void* arena = NULL;
	/* chunk_entities_build has no empty form: an empty Entities list. */
	nbt_node elem = {.type = TAG_COMPOUND};
	struct nbt_list empty = {.data = &elem};
	INIT_LIST_HEAD(&empty.entry);
	struct nbt_list* gen = live.count ? chunk_entities_build(&live, &arena) : &empty;
	assert(gen);
	nbt_node gen_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = gen,
	};
	nbt_node* exact = item_nbt_clone_lossless(row);
	assert(exact);
	nbt_node* merged = chunk_entities_preserve(
		old_node, &gen_node, &live, false, 0, 0);
	assert(merged && nbt_list_count(merged) == rows);
	bool found = false;
	for(size_t i = 0; i < rows; i++)
		found = found || item_nbt_equal(
			list_compound_at(merged->payload.tag_list, i), exact);
	assert(found);
	nbt_free(merged);
	nbt_free(exact);
	chunk_entities_build_free(arena);
	chunk_entities_free(&live);
}

/* DUPCLASS 2/2: a repeated key loads as Beta reads it -- the LAST one wins
 * (NBTTagCompound.java:35-41, HashMap put in stream order) -- and the saved
 * list is Beta-shaped: no row in it repeats a key. Returns the live set. */
static void assert_beta_last_wins(nbt_node* old_node,
								  struct chunk_entities* live) {
	size_t rows = nbt_list_count(old_node);
	assert(chunk_entities_parse(old_node, 0, 0, live));
	assert(live->count == rows);
	void* arena = NULL;
	struct nbt_list* gen = chunk_entities_build(live, &arena);
	assert(gen);
	nbt_node gen_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = gen,
	};
	nbt_node* merged = chunk_entities_preserve(
		old_node, &gen_node, live, false, 0, 0);
	assert(merged && nbt_list_count(merged) == rows);
	for(size_t i = 0; i < rows; i++) {
		nbt_node* c = list_compound_at(merged->payload.tag_list, i);
		struct list_head *a, *b;
		list_for_each(a, &c->payload.tag_compound->entry)
			for(b = a->flink; b != &c->payload.tag_compound->entry; b = b->flink)
				assert(strcmp(list_entry(a, struct nbt_list, entry)->data->name,
							  list_entry(b, struct nbt_list, entry)->data->name));
	}
	nbt_free(merged);
	chunk_entities_build_free(arena);
}

/* DUPCLASS r2 (R29 #1): whether a row is live must not depend on whether an
 * allocation succeeded. A pure-Beta sheep with a repeated OnGround is live
 * (Beta's last-key reading). With its normalisation copy failing, the load
 * must fail (no runtime is built from a guess) and so must the save, instead
 * of skipping it at load and then deleting its row at a later save. */
static void test_normalise_oom_never_reclassifies(void) {
	struct archived_entity sheep = {0};
	sheep.kind = ARCHIVED_ENTITY_MONSTER;
	sheep.source_id = 5;
	sheep.health = 8;
	sheep.fire = -1;
	sheep.air = 300;
	glm_vec3_copy((vec3) {2.25f, 65.0f, 2.25f}, sheep.pos);
	sheep.data.monster = (struct archived_monster_state) {
		.monster_id = MONSTER_SHEEP, .fire_time = -1, .air = 300, .fuse = -1,
	};
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &sheep, .count = 1}, &arena);
	assert(list);
	nbt_node* row = list_compound_at(list, 0);
	make_beta_record(row, false);
	nbt_node dup = {.type = TAG_BYTE, .name = "OnGround", .payload.tag_byte = 1};
	struct nbt_list dup_wrap = {.data = &dup};
	INIT_LIST_HEAD(&dup_wrap.entry);
	list_add_tail(&dup_wrap.entry, &row->payload.tag_compound->entry);
	nbt_node node = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = list};
	nbt_node* exact = item_nbt_clone_lossless(row);
	assert(exact);

	struct chunk_entities live = {0};
	chunk_entities_test_fail_normalise(1);
	assert(!chunk_entities_parse(&node, 0, 0, &live)); /* load fails closed */
	chunk_entities_test_fail_normalise(0);
	assert(chunk_entities_parse(&node, 0, 0, &live) && live.count == 1);
	chunk_entities_free(&live);

	/* A save that cannot classify the row fails closed and keeps it. */
	nbt_node elem = {.type = TAG_COMPOUND};
	struct nbt_list empty = {.data = &elem};
	INIT_LIST_HEAD(&empty.entry);
	nbt_node gen = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = &empty};
	struct chunk_entities none = {0};
	chunk_entities_test_fail_normalise(1000);
	nbt_node* merged = chunk_entities_preserve(&node, &gen, &none, false, 0, 0);
	chunk_entities_test_fail_normalise(0);
	assert(!merged || (nbt_list_count(merged) == 1 && item_nbt_equal(
		list_compound_at(merged->payload.tag_list, 0), exact)));
	nbt_free(merged);
	nbt_free(exact);
	list_del(&dup_wrap.entry);
	chunk_entities_build_free(arena);
}

/* DUPCLASS r2 (R29 #2): a CaveWii record with runtime id 0 (a death-journal
 * drop, death_drop_recovery.c) in an IMPORTED chunk is judged by the same
 * predicate at load and at save: byte-provable -> live and owned by the set
 * (moving it saves); not provable -> opaque and verbatim. */
static void test_runtime_id_zero_row_in_imported_chunk(void) {
	struct archived_entity rows[2] = {0};
	for(int i = 0; i < 2; i++) {
		rows[i].kind = ARCHIVED_ENTITY_ITEM;
		rows[i].health = 5;
		rows[i].fire = -1;
		rows[i].data.item.item = (struct item_data) {.id = 264, .count = 3};
		glm_vec3_copy((vec3) {3.25f + (float)i * 4.0f, 65.0f, 3.25f}, rows[i].pos);
	}
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = rows, .count = 2}, &arena);
	assert(list);
	make_beta_record(list_compound_at(list, 1), true); /* row 1: pure Beta */
	nbt_node node = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = list};
	struct chunk_entities live = {0};
	assert(chunk_entities_parse(&node, 0, 0, &live) && live.count == 2);
	/* The id-0 drop moved (it got a runtime id), the Beta item stayed. */
	live.entities[0].source_id = 41;
	live.entities[0].pos[0] += 0.5f;
	void* gen_arena = NULL;
	struct nbt_list* gen = chunk_entities_build(&live, &gen_arena);
	assert(gen);
	nbt_node gen_node = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = gen};
	nbt_node* merged = chunk_entities_preserve(&node, &gen_node, &live, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 2);
	nbt_free(merged);
	chunk_entities_build_free(gen_arena);
	chunk_entities_free(&live);

	/* Not byte-provable (an extra key): opaque, verbatim, never refuses. */
	nbt_node extra = {.type = TAG_INT, .name = "ModState", .payload.tag_int = 3};
	struct nbt_list extra_wrap = {.data = &extra};
	INIT_LIST_HEAD(&extra_wrap.entry);
	list_add_tail(&extra_wrap.entry,
		&list_compound_at(list, 0)->payload.tag_compound->entry);
	assert_unwritable_opaque(&node, list_compound_at(list, 0));
	list_del(&extra_wrap.entry);
	chunk_entities_build_free(arena);
}

/* DUPCLASS r3 helpers: write an Entities list to bytes and parse it back, as
 * a region load does (item compounds then carry nbt_parse's byte image). The
 * returned root owns everything; its "Entities" child is the loaded list. */
static nbt_node* reparse_entities(struct nbt_list* list) {
	nbt_node lnode = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = list};
	struct nbt_list head = {.data = NULL};
	INIT_LIST_HEAD(&head.entry);
	struct nbt_list w = {.data = &lnode};
	list_add_tail(&w.entry, &head.entry);
	nbt_node root = {.type = TAG_COMPOUND, .name = "", .payload.tag_compound = &head};
	struct buffer b = nbt_dump_binary(&root);
	assert(b.data);
	nbt_node* tree = nbt_parse(b.data, b.len);
	buffer_free(&b);
	assert(tree && child_named(tree, "Entities"));
	return tree;
}
/* Keep only what Beta's EntityMinecart.writeEntityToNBT writes for a chest
 * cart (Entity.writeToNBT's eight tags + Type + Items, EntityMinecart.java:
 * 598-617). */
static void make_beta_chest_cart(nbt_node* compound) {
	struct list_head *pos, *next;
	list_for_each_safe(pos, next, &compound->payload.tag_compound->entry) {
		nbt_node* c = list_entry(pos, struct nbt_list, entry)->data;
		if(!(c && c->name && (beta_common_name(c->name)
			 || !strcmp(c->name, "Type") || !strcmp(c->name, "Items"))))
			list_del(pos);
	}
}
/* Both r3 tests report every failing case before the run fails. */
static int s_r3_fail;
#define R3_CHECK(cond, ...) do { if(!(cond)) { s_r3_fail++; \
	fprintf(stderr, "R3 FAIL: " __VA_ARGS__); fputc('\n', stderr); } } while(0)
static size_t rows_with_id(const nbt_node* list, const char* id) {
	size_t n = 0;
	for(size_t i = 0; i < nbt_list_count(list); i++) {
		nbt_node* id_node = child_named(list_compound_at(list->payload.tag_list, i), "id");
		n += id_node && id_node->type == TAG_STRING && !strcmp(id_node->payload.tag_string, id);
	}
	return n;
}

/* DUPCLASS r3 (R29b #1): EVERY allocation inside the admission/ownership
 * probe -- here the record reads of a chest cart's cargo and of an
 * EntityItem's Item (item_nbt_capture, item_nbt_read_list) -- must fail the
 * load (and the save) when it fails, never turn a live row opaque (load
 * skips it, a later save deletes it) or an opaque row live. Each k fails the
 * k-th record-read allocation of one load / one save, until none is left. */
static void test_capture_oom_never_reclassifies(void) {
	struct archived_entity e[2] = {0};
	e[0].kind = ARCHIVED_ENTITY_MINECART;
	e[0].air = 300;
	glm_vec3_copy((vec3) {4.5f, 65.0f, 4.5f}, e[0].pos);
	e[0].data.minecart.minecart_type = 1;
	e[0].data.minecart.inventory[0] = (struct item_data) {.id = 264, .count = 3};
	e[0].data.minecart.inventory[4] = (struct item_data) {.id = 1, .count = 64};
	e[1].kind = ARCHIVED_ENTITY_ITEM;
	e[1].health = 5;
	e[1].fire = -1;
	e[1].data.item.item = (struct item_data) {.id = 264, .count = 3};
	glm_vec3_copy((vec3) {9.25f, 65.0f, 3.25f}, e[1].pos);
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = e, .count = 2}, &arena);
	assert(list);
	make_beta_chest_cart(list_compound_at(list, 0));
	make_beta_record(list_compound_at(list, 1), true);
	nbt_node* tree = reparse_entities(list);
	chunk_entities_build_free(arena);
	nbt_node* ents = child_named(tree, "Entities");
	struct chunk_entities live = {0};
	assert(chunk_entities_parse(ents, 0, 0, &live) && live.count == 2);
	assert(live.entities[0].kind == ARCHIVED_ENTITY_MINECART
		&& live.entities[0].data.minecart.inventory[4].count == 64);

	int k;
	for(k = 1;; k++) { /* load */
		struct chunk_entities got = {0};
		item_nbt_test_fail_alloc_at(k);
		bool ok = chunk_entities_parse(ents, 0, 0, &got);
		bool fired = item_nbt_test_fail_alloc_at(0) == 0;
		if(!fired) {
			assert(ok && got.count == 2);
			chunk_entities_free(&got);
			break;
		}
		/* fail closed: no runtime built from a guess */
		R3_CHECK(!ok, "#1 load k=%d: load succeeded, %zu of 2 rows live%s", k,
				 got.count, got.count == 2 && got.entities[0].kind == ARCHIVED_ENTITY_MINECART
				 && (item_data_pinned(&got.entities[0].data.minecart.inventory[0])
					 || item_data_pinned(&got.entities[0].data.minecart.inventory[4]))
				 ? " (cart live with an OOM-pinned slot)" : "");
		chunk_entities_free(&got);
	}
	assert(k > 4); /* the cargo reads ran (2 slots) at least twice */

	void* gen_arena = NULL;
	struct nbt_list* gen = chunk_entities_build(&live, &gen_arena);
	assert(gen);
	nbt_node gen_node = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = gen};
	for(k = 1;; k++) { /* save of the unchanged chunk */
		item_nbt_test_fail_alloc_at(k);
		nbt_node* merged = chunk_entities_preserve(ents, &gen_node, &live, false, 0, 0);
		bool fired = item_nbt_test_fail_alloc_at(0) == 0;
		R3_CHECK(!merged || (nbt_list_count(merged) == 2
			&& rows_with_id(merged, "Minecart") == 1),
			"#1 save k=%d: %zu rows, %zu carts (want refusal or 2 rows, 1 cart)",
			k, merged ? nbt_list_count(merged) : 0,
			merged ? rows_with_id(merged, "Minecart") : 0);
		nbt_free(merged);
		if(!fired)
			break;
	}
	chunk_entities_build_free(gen_arena);
	chunk_entities_free(&live);
	nbt_free(tree);
}

/* MEM1-HEADROOM R126 P1: the item-NBT template table is allocated (boot MEM2
 * block, else a lazy heap table). When neither exists, capturing a valid
 * non-canonical Item is a lack of memory: *oom must be set so the entity
 * admission probe fails closed (ROW_OOM), the stack stays pinned and no
 * saturation exhaustion is counted. A canonical Item needs no table. */
static void test_template_table_unavailable_is_oom(void) {
	static const unsigned char extra[] = {
		0x0A, 0x00, 0x00,
		0x01, 0x00, 0x04, 'S', 'l', 'o', 't', 0x00,
		0x02, 0x00, 0x02, 'i', 'd', 0x00, 0x05,
		0x01, 0x00, 0x05, 'C', 'o', 'u', 'n', 't', 0x08,
		0x02, 0x00, 0x06, 'D', 'a', 'm', 'a', 'g', 'e', 0x00, 0x00,
		0x03, 0x00, 0x09, 'R', '1', '2', '6', 'E', 'x', 't', 'r', 'a',
		0x12, 0x34, 0x56, 0x78,
		0x00,
	};
	nbt_node* n = nbt_parse(extra, sizeof extra);
	assert(n);
	const unsigned exhausted = item_nbt_exhaustions();
	item_nbt_test_table_unavailable(true);
	bool oom = false;
	struct item_data it = {.id = 5, .count = 8};
	item_nbt_capture_checked(n, &it, &oom);
	assert(oom && item_data_pinned(&it));
	assert(item_nbt_exhaustions() == exhausted);
	/* canonical {Slot,id,Count,Damage}: handle 0, no table, no OOM */
	struct item_data canon = {.id = 5, .count = 8};
	nbt_node emitted;
	assert(item_nbt_emit(&emitted, &canon, 0));
	oom = false;
	item_nbt_capture_checked(&emitted, &canon, &oom);
	assert(!oom && canon.nbt_record == 0);
	free(emitted.payload.tag_byte_array.data);
	item_nbt_test_table_unavailable(false);
	/* the table back: the same Item interns, no OOM */
	oom = false;
	it = (struct item_data) {.id = 5, .count = 8};
	item_nbt_capture_checked(n, &it, &oom);
	assert(!oom && !item_data_pinned(&it) && it.nbt_record != 0);
	nbt_free(n);
	printf("PASS template table unavailable -> oom (R126)\n");
}

/* DUPCLASS r3 (R29b #2): a byte-provable runtime-id-0 CaveWii row (a
 * death-journal drop) is owned by the snapshot on its own, whether or not
 * another row (here a CaveWii record with a runtime id and an extra ModState
 * key, which is not byte-provable) disables the imported set: collecting the
 * drop and saving must not refuse (CEP_IMPORTED_UNMATCHED) and must keep the
 * opaque neighbour verbatim; two drops sharing a position must not collapse
 * into one owner. */
static void test_runtime_id_zero_row_without_imported_set(void) {
	struct archived_entity e[4] = {0};
	for(int i = 0; i < 4; i++) {
		e[i].kind = ARCHIVED_ENTITY_ITEM;
		e[i].health = 5;
		e[i].fire = -1;
		e[i].data.item.item = (struct item_data) {.id = (uint16_t)(264 + i), .count = 3};
		glm_vec3_copy((vec3) {3.25f + (float)i * 4.0f, 65.0f, 3.25f}, e[i].pos);
	}
	glm_vec3_copy(e[0].pos, e[3].pos); /* row 3: a second drop at row 0's spot */
	e[1].source_id = 7;
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = e, .count = 4}, &arena);
	assert(list);
	nbt_node mod = {.type = TAG_INT, .name = "ModState", .payload.tag_int = 3};
	struct nbt_list mod_wrap = {.data = &mod};
	INIT_LIST_HEAD(&mod_wrap.entry);
	list_add_tail(&mod_wrap.entry, &list_compound_at(list, 1)->payload.tag_compound->entry);
	make_beta_record(list_compound_at(list, 2), true);
	child_named(list_compound_at(list, 2), "OnGround")->payload.tag_byte = 2; /* opaque */
	nbt_node* tree = reparse_entities(list);
	list_del(&mod_wrap.entry);
	chunk_entities_build_free(arena);
	nbt_node* ents = child_named(tree, "Entities");
	nbt_node* opaque = item_nbt_clone_lossless(list_compound_at(ents->payload.tag_list, 2));
	assert(opaque);

	struct chunk_entities live = {0};
	assert(chunk_entities_parse(ents, 0, 0, &live) && live.count == 3);
	assert(live.entities[0].source_id == 0 && live.entities[1].source_id == 7
		&& live.entities[2].source_id == 0);
	for(int scene = 0; scene < 2; scene++) {
		struct chunk_entities cur = live;
		struct archived_entity keep[3];
		memcpy(keep, live.entities, sizeof(keep));
		if(scene == 0) { /* drop 0 collected; drop 3 moved and got an id */
			keep[0] = keep[1];
			keep[1] = keep[2];
			keep[1].source_id = 42;
			keep[1].pos[0] += 0.5f;
			cur.count = 2;
		} else { /* both drops still lie on their shared spot, now with ids */
			keep[0].source_id = 41;
			keep[2].source_id = 42;
		}
		cur.entities = keep;
		void* gen_arena = NULL;
		struct nbt_list* gen = chunk_entities_build(&cur, &gen_arena);
		assert(gen);
		nbt_node gen_node = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = gen};
		nbt_node* merged = chunk_entities_preserve(ents, &gen_node, &cur, false, 0, 0);
		R3_CHECK(merged && nbt_list_count(merged) == cur.count + 1,
			"#2 scene %d: preserve %s, sub %d", scene, merged ? "wrong count" : "refused",
			(int)chunk_entities_preserve_last_fail());
		if(!merged) {
			chunk_entities_build_free(gen_arena);
			continue;
		}
		bool found = false, mod_kept = false;
		for(size_t i = 0; i < nbt_list_count(merged); i++) {
			nbt_node* c = list_compound_at(merged->payload.tag_list, i);
			found = found || item_nbt_equal(c, opaque);
			mod_kept = mod_kept || child_named(c, "ModState");
		}
		assert(found && mod_kept);
		/* Reload what was saved (from bytes, as the region read does): every
		 * live entity once, the opaque row still not loaded. */
		nbt_node* saved = reparse_entities(merged->payload.tag_list);
		struct chunk_entities back = {0};
		R3_CHECK(chunk_entities_parse(child_named(saved, "Entities"), 0, 0, &back)
			&& back.count == cur.count, "#2 scene %d: reload has %zu of %zu live",
			scene, back.count, cur.count);
		chunk_entities_free(&back);
		nbt_free(saved);
		nbt_free(merged);
		chunk_entities_build_free(gen_arena);
	}
	chunk_entities_free(&live);
	nbt_free(opaque);
	nbt_free(tree);
}

static void test_beta_supported_species_set(void) {
	const int ids[] = {
		MONSTER_SPIDER, MONSTER_COW, MONSTER_SQUID,
		MONSTER_PIG, MONSTER_SHEEP, MONSTER_WOLF,
	};
	struct archived_entity old[6] = {0}, current[6] = {0};
	for(size_t i = 0; i < 6; i++) {
		old[i].kind = ARCHIVED_ENTITY_MONSTER;
		old[i].source_id = (uint32_t)i + 1;
		old[i].health = ids[i] == MONSTER_WOLF ? 8 : 10;
		old[i].fire = -1;
		old[i].air = 300;
		glm_vec3_copy((vec3) {(float)i + 1.25f, 65.0f, 8.25f}, old[i].pos);
		old[i].data.monster = (struct archived_monster_state) {
			.monster_id = ids[i], .fire_time = -1, .air = 300, .fuse = -1,
		};
	}
	old[3].data.monster.saddled = true;
	old[4].data.monster.fleece_color = 12;
	old[4].data.monster.sheared = true;
	old[5].data.monster.wolf_angry = true;
	old[5].data.monster.wolf_sitting = false;
	strcpy(old[5].data.monster.wolf_owner, "BetaOwner");
	memcpy(current, old, sizeof(current));
	for(size_t i = 0; i < 6; i++) {
		current[i].source_id += 100;
		current[i].pos[2] += 0.5f;
	}
	void *old_arena = NULL, *new_arena = NULL;
	struct nbt_list* old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = old, .count = 6}, &old_arena);
	struct nbt_list* new_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = current, .count = 6}, &new_arena);
	assert(old_list && new_list);
	for(size_t i = 0; i < 6; i++)
		make_beta_record(list_compound_at(old_list, i), false);
	nbt_node old_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = old_list,
	};
	nbt_node new_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = new_list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&old_node, 0, 0, &parsed));
	assert(parsed.count == 6);
	assert(parsed.entities[3].data.monster.saddled);
	assert(parsed.entities[4].data.monster.fleece_color == 12);
	assert(parsed.entities[4].data.monster.sheared);
	assert(parsed.entities[5].data.monster.wolf_angry);
	assert(!parsed.entities[5].data.monster.wolf_sitting);
	assert(!strcmp(parsed.entities[5].data.monster.wolf_owner, "BetaOwner"));
	chunk_entities_free(&parsed);
	struct chunk_entities snapshot = {.entities = current, .count = 6};
	nbt_node* merged = chunk_entities_preserve(
		&old_node, &new_node, &snapshot, false, 0, 0);
	assert(merged && item_nbt_equal(merged, &new_node));
	nbt_free(merged);
	void* stationary_arena = NULL;
	struct nbt_list* stationary_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = old, .count = 6},
		&stationary_arena);
	assert(stationary_list);
	nbt_node stationary_node = {
		.type = TAG_LIST, .name = "Entities",
		.payload.tag_list = stationary_list,
	};
	struct chunk_entities stationary = {.entities = old, .count = 6};

	/* Every species-specific scalar is part of the exact-owned certificate.
	 * An invalid value makes the row unwritable: DUPCLASS keeps it out of the
	 * runtime and byte-exact on disk, never normalized away or deleted. */
	nbt_node* saddle = child_named(list_compound_at(old_list, 3), "Saddle");
	assert(saddle);
	saddle->payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 3));
	/* Arbitrary, partial, or malformed CaveWii markers are not provenance and
	 * cannot let an invalid Beta scalar reach the normalizing Pos rewrite. */
	nbt_node marker = {
		.type = TAG_INT, .name = "CaveWiiFoo", .payload.tag_int = 1,
	};
	struct nbt_list marker_wrap = {.data = &marker};
	INIT_LIST_HEAD(&marker_wrap.entry);
	list_add_tail(&marker_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 3));
	list_del(&marker_wrap.entry);

	marker.name = "CaveWiiRuntimeId";
	marker.type = TAG_LONG;
	marker.payload.tag_long = 1234;
	list_add_tail(&marker_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 3));
	list_del(&marker_wrap.entry);

	nbt_node runtime_marker = {
		.type = TAG_LONG, .name = "CaveWiiRuntimeId", .payload.tag_long = 1234,
	};
	struct nbt_list runtime_wrap = {.data = &runtime_marker};
	INIT_LIST_HEAD(&runtime_wrap.entry);
	marker.name = "CaveWiiType";
	marker.type = TAG_INT;
	marker.payload.tag_int = ARCHIVED_ENTITY_ITEM; /* conflicts with id=Pig */
	list_add_tail(&marker_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	list_add_tail(&runtime_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	/* The conflicting type makes this supported-ID row parse-rejected, so it
	 * never entered runtime. It remains byte-exact and the current snapshot
	 * contains only the five rows that were actually admitted. */
	struct archived_entity admitted[5];
	for(size_t src = 0, dst = 0; src < 6; src++)
		if(src != 3)
			admitted[dst++] = old[src];
	void* admitted_arena = NULL;
	struct nbt_list* admitted_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = admitted, .count = 5},
		&admitted_arena);
	assert(admitted_list);
	nbt_node admitted_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = admitted_list,
	};
	nbt_node* opaque_exact = item_nbt_clone_lossless(
		list_compound_at(old_list, 3));
	assert(opaque_exact);
	struct chunk_entities admitted_snapshot = {
		.entities = admitted, .count = 5,
	};
	merged = chunk_entities_preserve(
		&old_node, &admitted_node, &admitted_snapshot, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 6);
	assert(item_nbt_equal(
		list_compound_at(merged->payload.tag_list, 0), opaque_exact));
	nbt_free(opaque_exact);
	nbt_free(merged);
	chunk_entities_build_free(admitted_arena);
	list_del(&runtime_wrap.entry);
	list_del(&marker_wrap.entry);

	runtime_marker.type = TAG_STRING;
	runtime_marker.payload.tag_string = "1234";
	list_add_tail(&runtime_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 3));
	list_del(&runtime_wrap.entry);
	saddle->payload.tag_byte = 1;

	nbt_node* color = child_named(list_compound_at(old_list, 4), "Color");
	nbt_node* sheared = child_named(list_compound_at(old_list, 4), "Sheared");
	assert(color && sheared);
	color->payload.tag_byte = 16;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 4));
	color->payload.tag_byte = 12;
	sheared->payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 4));
	sheared->payload.tag_byte = 1;

	nbt_node* angry = child_named(list_compound_at(old_list, 5), "Angry");
	nbt_node* sitting = child_named(list_compound_at(old_list, 5), "Sitting");
	nbt_node* owner = child_named(list_compound_at(old_list, 5), "Owner");
	assert(angry && sitting && owner);
	angry->payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 5));
	angry->payload.tag_byte = 1;
	sitting->payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 5));
	sitting->payload.tag_byte = 0;
	char* saved_owner = owner->payload.tag_string;
	owner->payload.tag_string =
		"owner-name-that-does-not-fit-the-runtime-wolf-owner-buffer";
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 5));
	owner->payload.tag_string = saved_owner;

	/* A duplicate species tag is not an exact schema even when both values are
	 * individually valid. */
	nbt_node duplicate_saddle = {
		.type = TAG_BYTE, .name = "Saddle", .payload.tag_byte = 0,
	};
	struct nbt_list duplicate_wrap = {.data = &duplicate_saddle};
	INIT_LIST_HEAD(&duplicate_wrap.entry);
	list_add_tail(&duplicate_wrap.entry,
		&list_compound_at(old_list, 3)->payload.tag_compound->entry);
	/* DUPCLASS 2/2: Beta keeps the last Saddle (0): an unsaddled pig. */
	struct chunk_entities last = {0};
	assert_beta_last_wins(&old_node, &last);
	assert(!last.entities[3].data.monster.saddled);
	chunk_entities_free(&last);
	/* A repeated key whose LAST value is invalid stays unwritable. */
	duplicate_saddle.payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, list_compound_at(old_list, 3));
	list_del(&duplicate_wrap.entry);
	chunk_entities_build_free(stationary_arena);
	chunk_entities_build_free(new_arena);
	chunk_entities_build_free(old_arena);
}

static void make_beta_arrow(nbt_node* compound) {
	assert(compound && compound->type == TAG_COMPOUND);
	struct {
		const char* from;
		const char* to;
		nbt_type type;
		int value;
	} fields[] = {
		{"CaveWiiType", "Air", TAG_SHORT, 300},
		{"xTile", "xTile", TAG_SHORT, 3},
		{"yTile", "yTile", TAG_SHORT, 64},
		{"zTile", "zTile", TAG_SHORT, 4},
		{"inTile", "inTile", TAG_BYTE, 1},
		{"inData", "inData", TAG_BYTE, 0},
		{"shake", "shake", TAG_BYTE, 5},
		{"player", "player", TAG_BYTE, 0},
	};
	/* SAVE-C: the codec now writes Beta's common Air for arrows itself
	 * (Entity.java:838); set that one instead of renaming CaveWiiType. */
	if(child_named(compound, "Air"))
		fields[0].from = "Air";
	for(size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
		nbt_node* n = child_named(compound, fields[i].from);
		assert(n);
		n->name = (char*)fields[i].to;
		n->type = fields[i].type;
		if(fields[i].type == TAG_BYTE)
			n->payload.tag_byte = (int8_t)fields[i].value;
		else
			n->payload.tag_short = (int16_t)fields[i].value;
	}
	const char* keep[] = {
		"id", "Pos", "Motion", "Rotation", "FallDistance", "Fire", "Air",
		"OnGround", "xTile", "yTile", "zTile", "inTile", "inData", "shake",
		"inGround", "player",
	};
	struct list_head *pos, *next;
	list_for_each_safe(pos, next, &compound->payload.tag_compound->entry) {
		nbt_node* n = list_entry(pos, struct nbt_list, entry)->data;
		bool retain = false;
		for(size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++)
			retain = retain || (n && n->name && !strcmp(n->name, keep[i]));
		if(!retain)
			list_del(pos);
	}
	child_named(compound, "Fire")->payload.tag_short = 0;
}

static void test_beta_owned_set_reconciliation(void) {
	/* Two identical-position imported items cannot be paired by Pos. The
	 * authoritative current set moved both; preservation must remove the whole
	 * proven-owned old set and append the current set exactly once. */
	struct archived_entity old_records[2] = {0};
	for(size_t i = 0; i < 2; i++) {
		old_records[i].kind = ARCHIVED_ENTITY_ITEM;
		old_records[i].source_id = (uint32_t)i + 1;
		glm_vec3_copy((vec3) {4.25f, 65.0f, 4.25f}, old_records[i].pos);
		old_records[i].fire = -1;
		old_records[i].health = 5;
		old_records[i].data.item.item
			= (struct item_data) {.id = 287, .count = 1};
		old_records[i].data.item.age = 101;
	}
	struct archived_entity current_records[2];
	memcpy(current_records, old_records, sizeof(current_records));
	current_records[0].source_id = 101;
	current_records[1].source_id = 102;
	current_records[0].pos[0] = 5.0f;
	current_records[1].pos[0] = 5.5f;

	void *old_arena = NULL, *new_arena = NULL;
	struct nbt_list* old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = old_records, .count = 2},
		&old_arena);
	struct nbt_list* new_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = current_records, .count = 2},
		&new_arena);
	assert(old_list && new_list);
	make_beta_record(list_compound_at(old_list, 0), true);
	make_beta_record(list_compound_at(old_list, 1), true);
	nbt_node old_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = old_list,
	};
	nbt_node new_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = new_list,
	};
	struct chunk_entities current = {
		.entities = current_records, .count = 2,
	};
	nbt_node* merged = chunk_entities_preserve(
		&old_node, &new_node, &current, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 2);
	assert(item_nbt_equal(merged, &new_node));
	nbt_free(merged);

	/* Pickup/death and a cross-chunk departure are the same source-chunk set
	 * transition: an empty complete snapshot removes the owned old rows. */
	struct nbt_list empty_list = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
	INIT_LIST_HEAD(&empty_list.entry);
	nbt_node empty_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = &empty_list,
	};
	struct chunk_entities empty = {0};
	merged = chunk_entities_preserve(
		&old_node, &empty_node, &empty, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 0);
	nbt_free(merged);

	chunk_entities_build_free(new_arena);
	chunk_entities_build_free(old_arena);
}

static void test_beta_mob_fire_and_unowned_fail_closed(void) {
	struct archived_entity old_mob = {0};
	old_mob.kind = ARCHIVED_ENTITY_MONSTER;
	old_mob.source_id = 7;
	old_mob.health = 18;
	old_mob.fire = -1;
	glm_vec3_copy((vec3) {3.25f, 65.0f, 3.25f}, old_mob.pos);
	old_mob.data.monster = (struct archived_monster_state) {
		.monster_id = MONSTER_ZOMBIE,
		.fire_time = -1,
		.fuse = -1,
		.air = 300,
	};
	struct archived_entity current_mob = old_mob;
	current_mob.source_id = 77;
	current_mob.pos[0] = 4.0f;

	void *old_arena = NULL, *new_arena = NULL;
	struct nbt_list* old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &old_mob, .count = 1},
		&old_arena);
	struct nbt_list* new_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &current_mob, .count = 1},
		&new_arena);
	assert(old_list && new_list);
	make_beta_record(list_compound_at(old_list, 0), false);
	nbt_node old_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = old_list,
	};
	nbt_node new_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = new_list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&old_node, 0, 0, &parsed));
	assert(parsed.count == 1);
	/* Pure Beta has no CaveWiiFireTime. Its common signed Fire counter is the
	 * authoritative monster counter and must seed the runtime mirror. */
	assert(parsed.entities[0].data.monster.fire_time == -1);
	chunk_entities_free(&parsed);
	struct chunk_entities current = {
		.entities = &current_mob, .count = 1,
	};
	nbt_node* merged = chunk_entities_preserve(
		&old_node, &new_node, &current, false, 0, 0);
	assert(merged && item_nbt_equal(merged, &new_node));
	nbt_free(merged);
	/* SAVE-C: a moved pure-Beta mob carrying a key Beta does not know (a
	 * plugin/server field) saves exactly like Beta: Entity.readFromNBT never
	 * reads it (Entity.java:843-874) and ChunkLoader writes a fresh compound
	 * (ChunkLoader.java:150-165), so the moved row is regenerated without it.
	 * (Before SAVE-C this refused the whole chunk save.) */
	nbt_node mob_unknown = {
		.type = TAG_INT, .name = "ModState", .payload.tag_int = 77,
	};
	struct nbt_list mob_unknown_wrap = {.data = &mob_unknown};
	INIT_LIST_HEAD(&mob_unknown_wrap.entry);
	list_add_tail(&mob_unknown_wrap.entry,
		&list_compound_at(old_list, 0)->payload.tag_compound->entry);
	merged = chunk_entities_preserve(
		&old_node, &new_node, &current, false, 0, 0);
	assert(merged && item_nbt_equal(merged, &new_node));
	nbt_free(merged);
	list_del(&mob_unknown_wrap.entry);
	const char* required_timers[] = {"HurtTime", "DeathTime", "AttackTime"};
	for(size_t i = 0; i < sizeof(required_timers) / sizeof(required_timers[0]); i++) {
		struct nbt_list* removed = NULL;
		struct list_head* pos;
		list_for_each(pos,
			&list_compound_at(old_list, 0)->payload.tag_compound->entry) {
			struct nbt_list* wrap = list_entry(pos, struct nbt_list, entry);
			if(wrap->data && wrap->data->name
			   && !strcmp(wrap->data->name, required_timers[i])) {
				removed = wrap;
				break;
			}
		}
		assert(removed);
		list_del(&removed->entry);
		assert_unwritable_opaque(&old_node, list_compound_at(old_list, 0));
		list_add_tail(&removed->entry,
			&list_compound_at(old_list, 0)->payload.tag_compound->entry);
	}
	chunk_entities_build_free(new_arena);
	chunk_entities_build_free(old_arena);

	/* SAVE-C: a parseable known row with an unknown outer field (a Bukkit
	 * WorldUUID, a plugin key) is owned like Beta owns it: Beta never reads
	 * the key (Entity.java:843-874) and rewrites the entity fresh
	 * (ChunkLoader.java:150-165). Once it moves, the row is regenerated from
	 * the live entity -- no ghost, no second copy, no refused checkpoint. */
	struct archived_entity old_item = {0};
	old_item.kind = ARCHIVED_ENTITY_ITEM;
	old_item.source_id = 8;
	old_item.health = 5;
	old_item.fire = -1;
	glm_vec3_copy((vec3) {6.25f, 65.0f, 6.25f}, old_item.pos);
	old_item.data.item.item
		= (struct item_data) {.id = 289, .count = 1};
	old_item.data.item.age = 250;
	struct archived_entity moved_item = old_item;
	moved_item.source_id = 88;
	moved_item.pos[0] = 7.0f;
	old_arena = new_arena = NULL;
	old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &old_item, .count = 1},
		&old_arena);
	new_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &moved_item, .count = 1},
		&new_arena);
	assert(old_list && new_list);
	nbt_node* old_compound = list_compound_at(old_list, 0);
	make_beta_record(old_compound, true);
	nbt_node unknown = {
		.type = TAG_INT, .name = "ModState", .payload.tag_int = 1234,
	};
	struct nbt_list unknown_wrap = {.data = &unknown};
	INIT_LIST_HEAD(&unknown_wrap.entry);
	list_add_tail(&unknown_wrap.entry,
		&old_compound->payload.tag_compound->entry);
	old_node.payload.tag_list = old_list;
	new_node.payload.tag_list = new_list;
	current = (struct chunk_entities) {
		.entities = &moved_item, .count = 1,
	};
	merged = chunk_entities_preserve(
		&old_node, &new_node, &current, false, 0, 0);
	assert(merged && item_nbt_equal(merged, &new_node));
	nbt_free(merged);
	/* A duplicate known name loads as Beta reads it (last wins). */
	unknown.name = "Age";
	unknown.type = TAG_SHORT;
	unknown.payload.tag_short = 300;
	/* DUPCLASS 2/2: Beta keeps the last Age (300) and saves it fresh. */
	struct chunk_entities last = {0};
	assert_beta_last_wins(&old_node, &last);
	assert(last.entities[0].data.item.age == 300);
	chunk_entities_free(&last);
	list_del(&unknown_wrap.entry);
	unknown.name = "ModItemState";
	unknown.type = TAG_INT;
	unknown.payload.tag_int = 9;
	list_add_tail(&unknown_wrap.entry,
		&child_named(old_compound, "Item")->payload.tag_compound->entry);
	/* SAVE-C: extra Item keys (a later version's tag/ench) are the stack's
	 * import template, which the live entity carries; Beta reads only
	 * id/Count/Damage (ItemStack.java:103-108). The moved row saves. */
	merged = chunk_entities_preserve(
		&old_node, &new_node, &current, false, 0, 0);
	assert(merged && item_nbt_equal(merged, &new_node));
	nbt_free(merged);
	list_del(&unknown_wrap.entry);
	nbt_node* age = child_named(old_compound, "Age");
	age->payload.tag_short = -1;
	assert_unwritable_opaque(&old_node, old_compound);
	age->payload.tag_short = 250;
	nbt_node* health = child_named(old_compound, "Health");
	health->payload.tag_short = 0;
	assert_unwritable_opaque(&old_node, old_compound);
	health->payload.tag_short = 5;
	nbt_node* on_ground = child_named(old_compound, "OnGround");
	on_ground->payload.tag_byte = 2;
	assert_unwritable_opaque(&old_node, old_compound);
	on_ground->payload.tag_byte = 0;
	nbt_node* fall = child_named(old_compound, "FallDistance");
	fall->payload.tag_float = NAN;
	assert_unwritable_opaque(&old_node, old_compound);
	chunk_entities_build_free(new_arena);
	chunk_entities_build_free(old_arena);
}

static void test_beta_mixed_opaque_arrow_and_native_item_compat(void) {
	struct archived_entity imported[3] = {0};
	imported[0].kind = ARCHIVED_ENTITY_ITEM;
	imported[0].source_id = 1;
	imported[0].health = 3;
	imported[0].fire = -1;
	imported[0].air = 300;
	glm_vec3_copy((vec3) {2.25f, 65.0f, 2.25f}, imported[0].pos);
	imported[0].data.item.item
		= (struct item_data) {.id = 262, .count = 1};
	imported[0].data.item.age = 3670;
	imported[1].kind = ARCHIVED_ENTITY_MONSTER;
	imported[1].source_id = 2;
	imported[1].health = 18;
	imported[1].fire = -1;
	imported[1].air = 300;
	glm_vec3_copy((vec3) {3.25f, 65.0f, 3.25f}, imported[1].pos);
	imported[1].data.monster = (struct archived_monster_state) {
		.monster_id = MONSTER_CREEPER, .fire_time = -1, .air = 300,
		.fuse = -1,
	};
	imported[2].kind = ARCHIVED_ENTITY_ARROW;
	imported[2].source_id = 3;
	glm_vec3_copy((vec3) {4.25f, 65.0f, 4.25f}, imported[2].pos);
	imported[2].data.arrow.item_id = 262;
	imported[2].data.arrow.in_ground = true;

	struct archived_entity current[2] = {imported[0], imported[1]};
	current[0].source_id = 101;
	current[1].source_id = 102;
	current[0].pos[0] = 2.75f;
	current[1].pos[0] = 3.75f;
	void *old_arena = NULL, *new_arena = NULL;
	struct nbt_list* old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = imported, .count = 3},
		&old_arena);
	struct nbt_list* new_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = current, .count = 2},
		&new_arena);
	assert(old_list && new_list);
	make_beta_record(list_compound_at(old_list, 0), true);
	make_beta_record(list_compound_at(old_list, 1), false);
	make_beta_arrow(list_compound_at(old_list, 2));
	nbt_node old_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = old_list,
	};
	nbt_node new_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = new_list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&old_node, 0, 0, &parsed));
	/* ci-1101/41 item 12: an exact pure-Beta Arrow record (no CaveWii tags)
	 * is now admitted with Beta's reload state: EntityArrow.readEntityFromNBT
	 * (EntityArrow.java:246-254) restores only the tile/shake/inGround/player
	 * fields, shootingEntity and ticksInAir/ticksInGround are not persisted
	 * (null owner, 0), and the damage/item are the bow arrow's. */
	assert(parsed.count == 3);
	{
		const struct archived_arrow_state* a = &parsed.entities[2].data.arrow;
		assert(parsed.entities[2].kind == ARCHIVED_ENTITY_ARROW);
		assert(a->item_id == 262 && a->damage == ARROW_DAMAGE);
		assert(a->owner_source_id == UINT32_MAX && !a->from_skeleton);
		assert(!a->from_player && a->shake_ticks == 5 && a->in_ground);
		assert(a->age == 0 && a->stuck_ticks == 0);
		assert(a->stuck_block_x == 3 && a->stuck_block_y == 64
			   && a->stuck_block_z == 4 && a->stuck_block_type == 1
			   && a->stuck_block_meta == 0);
	}
	chunk_entities_free(&parsed);
	nbt_node* arrow_exact = item_nbt_clone_lossless(list_compound_at(old_list, 2));
	assert(arrow_exact);
	/* A runtime that DROPPED the arrow (picked up / despawned) removes the
	 * owned Beta row as part of the imported set, exactly like an item. */
	struct chunk_entities snapshot = {.entities = current, .count = 2};
	nbt_node* merged = chunk_entities_preserve(
		&old_node, &new_node, &snapshot, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 2);
	nbt_free(merged);
	/* A runtime that KEPT it: the owned row is replaced by its canonical
	 * record (never duplicated, never kept beside it). */
	struct archived_entity current3[3] = {current[0], current[1], imported[2]};
	current3[2].source_id = 103;
	current3[2].data.arrow.owner_source_id = UINT32_MAX;
	current3[2].data.arrow.shake_ticks = 5;
	void* arena3 = NULL;
	struct nbt_list* list3 = chunk_entities_build(
		&(struct chunk_entities) {.entities = current3, .count = 3}, &arena3);
	assert(list3);
	nbt_node node3 = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list3,
	};
	struct chunk_entities snapshot3 = {.entities = current3, .count = 3};
	merged = chunk_entities_preserve(&old_node, &node3, &snapshot3, false, 0, 0);
	assert(merged && nbt_list_count(merged) == 3);
	for(size_t k = 0; k < 3; k++)
		assert(item_nbt_equal(list_compound_at(merged->payload.tag_list, k),
			list_compound_at(list3, k)));
	nbt_free(merged);
	chunk_entities_build_free(arena3);
	/* An arrow carrying any non-Beta tag stays runtime-opaque as before. */
	nbt_node extra = {.type = TAG_BYTE, .name = "PluginTag"};
	struct nbt_list extra_wrap = {.data = &extra};
	list_add_tail(&extra_wrap.entry,
		&list_compound_at(old_list, 2)->payload.tag_compound->entry);
	assert(chunk_entities_parse(&old_node, 0, 0, &parsed));
	assert(parsed.count == 2);
	chunk_entities_free(&parsed);
	nbt_free(arrow_exact);
	arrow_exact = item_nbt_clone_lossless(list_compound_at(old_list, 2));
	assert(arrow_exact);
	merged = chunk_entities_preserve(
		&old_node, &new_node, &snapshot, false, 0, 0);
	list_del(&extra_wrap.entry);
	assert(merged && nbt_list_count(merged) == 3);
	assert(item_nbt_equal(list_compound_at(merged->payload.tag_list, 0),
		arrow_exact));
	/* The imported chunk-level marker remains foreign after the first save.
	 * A cold reload remaps IDs and may move entities before saving again; the
	 * exact canonical rows emitted above must converge as a proved set while
	 * the opaque Beta Arrow remains byte-identical. */
	struct archived_entity cold[2] = {current[0], current[1]};
	cold[0].source_id = 201;
	cold[1].source_id = 202;
	cold[0].pos[2] += 0.5f;
	cold[1].pos[2] += 0.5f;
	void* cold_arena = NULL;
	struct nbt_list* cold_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = cold, .count = 2},
		&cold_arena);
	assert(cold_list);
	nbt_node cold_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = cold_list,
	};
	struct chunk_entities cold_snapshot = {.entities = cold, .count = 2};
	nbt_node* converged = chunk_entities_preserve(
		merged, &cold_node, &cold_snapshot, false, 0, 0);
	assert(converged && nbt_list_count(converged) == 3);
	assert(item_nbt_equal(list_compound_at(converged->payload.tag_list, 0),
		arrow_exact));
	assert(item_nbt_equal(list_compound_at(converged->payload.tag_list, 1),
		list_compound_at(cold_list, 0)));
	assert(item_nbt_equal(list_compound_at(converged->payload.tag_list, 2),
		list_compound_at(cold_list, 1)));
	nbt_free(converged);
	chunk_entities_build_free(cold_arena);
	nbt_free(merged);
	nbt_free(arrow_exact);
	chunk_entities_build_free(new_arena);
	chunk_entities_build_free(old_arena);

	/* The immediately preceding native Item schema had no Air tag. Its exact
	 * historical encoding remains safe to delete after pickup/death. */
	struct archived_entity old_native = imported[0];
	old_native.source_id = 55;
	old_arena = NULL;
	old_list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &old_native, .count = 1},
		&old_arena);
	assert(old_list);
	nbt_node* native_compound = list_compound_at(old_list, 0);
	struct list_head *pos, *next;
	list_for_each_safe(pos, next, &native_compound->payload.tag_compound->entry) {
		struct nbt_list* wrap = list_entry(pos, struct nbt_list, entry);
		if(wrap->data && wrap->data->name && !strcmp(wrap->data->name, "Air")) {
			list_del(pos);
			break;
		}
	}
	old_node.payload.tag_list = old_list;
	struct nbt_list empty_list = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
	INIT_LIST_HEAD(&empty_list.entry);
	nbt_node empty_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = &empty_list,
	};
	struct chunk_entities empty = {0};
	merged = chunk_entities_preserve(
		&old_node, &empty_node, &empty, true, 0, 0);
	assert(merged && nbt_list_count(merged) == 0);
	nbt_free(merged);
	chunk_entities_build_free(old_arena);
}

static struct nbt_list* build_single_tnt_list(struct archived_entity* record,
											  void** arena,
											  nbt_node** compound) {
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = record, .count = 1}, arena);
	assert(list && *arena);
	*compound = list_compound_at(list, 0);
	assert(*compound && (*compound)->type == TAG_COMPOUND);
	return list;
}

static void append_legacy_coords(nbt_node* compound, nbt_node nodes[3],
								 struct nbt_list wraps[3], int32_t x,
								 int32_t y, int32_t z, size_t count) {
	assert(compound && count <= 3);
	const char* names[3]
		= {"CaveWiiBlockX", "CaveWiiBlockY", "CaveWiiBlockZ"};
	const int32_t values[3] = {x, y, z};
	for(size_t i = 0; i < count; i++) {
		nodes[i].type = TAG_INT;
		nodes[i].name = (char*)names[i];
		nodes[i].payload.tag_int = values[i];
		wraps[i].data = &nodes[i];
		INIT_LIST_HEAD(&wraps[i].entry);
		list_add_tail(&wraps[i].entry, &compound->payload.tag_compound->entry);
	}
}

static void init_chunk(struct server_chunk* sc) {
	memset(sc, 0, sizeof(*sc));
	sc->ids = calloc(1, IDS_SIZE);
	sc->metadata = calloc(1, NIB_SIZE);
	sc->lighting_sky = calloc(1, NIB_SIZE);
	sc->lighting_torch = calloc(1, NIB_SIZE);
	sc->heightmap = calloc(1, HM_SIZE);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
	sc->modified = true;
	sc->populated = true;
}

static void free_input_chunk(struct server_chunk* sc) {
	free(sc->ids);
	free(sc->metadata);
	free(sc->lighting_sky);
	free(sc->lighting_torch);
	free(sc->heightmap);
}

static void free_loaded_chunk(struct server_chunk* sc) {
	mem2_free(sc->ids);
	mem2_free(sc->metadata);
	mem2_free(sc->lighting_sky);
	mem2_free(sc->lighting_torch);
	mem2_free(sc->heightmap);
}

static void fill_records(struct archived_entity records[6]) {
	memset(records, 0, sizeof(struct archived_entity) * 6);
	records[0].kind = ARCHIVED_ENTITY_ITEM;
	records[0].source_id = 41;
	glm_vec3_copy((vec3) {1.25f, 72.5f, 2.75f}, records[0].pos);
	glm_vec3_copy((vec3) {0.1f, -0.2f, 0.3f}, records[0].vel);
	records[0].on_ground = false;
	// FH-18: a POSITIVE fire tick count on a non-monster kind -- the common
	// "Fire" tag is Entity.writeToNBT's base-class field, so every kind
	// round-trips it, not just monsters (see entity_archive.h's comment).
	records[0].fire = 187;
	records[0].fall_distance = 4.25f;
	records[0].data.item.item
		= (struct item_data) {.id = 278, .durability = 1500, .count = 1};
	records[0].data.item.age = 201;

	records[1].kind = ARCHIVED_ENTITY_MONSTER;
	records[1].source_id = 42;
	glm_vec3_copy((vec3) {5.5f, 70.1f, 6.5f}, records[1].pos);
	glm_vec3_copy((vec3) {-0.15f, 0.05f, 0.2f}, records[1].vel);
	glm_vec2_copy((vec2) {1.2f, -0.4f}, records[1].orient);
	records[1].on_ground = true;
	// FH-18: NEGATIVE -- Beta's fire-immunity cooldown (`fire = -fireResistance`
	// [740c583 Entity.java:531,536]), the case a bool could never represent.
	// Deliberately DIFFERENT from data.monster.fire_time (44) below: the two
	// are independent tags ("Fire" vs "CaveWiiFireTime") and must round-trip
	// independently, not mirror each other, to prove neither write clobbers
	// the other.
	records[1].fire = -20;
	records[1].health = 7;
	records[1].fall_distance = 1.75f;
	records[1].data.monster = (struct archived_monster_state) {
		.monster_id = MONSTER_SKELETON,
		.ai_state = 1,
		.ai_timer = 12.5f,
		.direction = {0.25f, -0.75f},
		.direction_time = 17,
		.body_yaw = 0.8f,
		.head_yaw = -0.6f,
		.fuse = -1,
		.attack_time = 9,
		.attack_windup = 3,
		.fire_time = 44,
		.hurt_time = 5,
		.knockback_time = 2,
		.aggro_time = 71,
		.limb_swing = 0.45f,
		.air = 287,
		.entity_age = 444,
		.death_time = 0,
		.death_loot_dropped = true,
		.hit_by_skeleton_arrow = true,
		.jump_delay = 13,
		.swim_vec = {0.2f, 0.3f, 0.4f},
		.swim_speed = 0.7f,
		.squid_phase = 1.1f,
		.squid_phase_vel = 0.14f,
	};

	records[2].kind = ARCHIVED_ENTITY_ARROW;
	records[2].source_id = 43;
	records[2].fall_distance = 0.75f;
	glm_vec3_copy((vec3) {7.0f, 71.0f, 8.0f}, records[2].pos);
	glm_vec3_copy((vec3) {0.6f, -0.03f, 0.1f}, records[2].vel);
	records[2].data.arrow = (struct archived_arrow_state) {
		.owner_source_id = 42,
		.age = 2000, /* EntityArrow.java:107-125: no airborne age cap */
		.item_id = 262,
		.damage = 4,
		.from_player = false,
		.from_skeleton = true,
		.in_ground = true,
		.stuck_ticks = 99,
		.shake_ticks = 2,
	};

	records[3].kind = ARCHIVED_ENTITY_MINECART;
	records[3].source_id = 44;
	glm_vec3_copy((vec3) {10.5f, 68.0f, 11.5f}, records[3].pos);
	glm_vec3_copy((vec3) {0.35f, 0.0f, 0.0f}, records[3].vel);
	records[3].on_ground = true;
	records[3].fall_distance = 2.5f;
	records[3].data.minecart = (struct archived_minecart_state) {
		.speed = 0.35f,
		.hx = 1,
		.hz = 0,
		.last_meta = 9,
		.occupied = true,
		.occupant_source_id = 0,
	};

	records[4].kind = ARCHIVED_ENTITY_MONSTER;
	records[4].source_id = 45;
	glm_vec3_copy((vec3) {12.5f, 70.0f, 13.5f}, records[4].pos);
	records[4].health = 10;
	records[4].data.monster = (struct archived_monster_state) {
		.monster_id = MONSTER_SHEEP,
		.fleece_color = 6, /* pink: explicit state, independent of runtime id */
		.fuse = -1,
		.air = 300,
		.squid_phase_vel = 0.15f,
	};

	records[5].kind = ARCHIVED_ENTITY_PRIMED_TNT;
	records[5].source_id = 46;
	records[5].fall_distance = 3.5f;
	glm_vec3_copy((vec3) {14.5f, 64.5f, 15.5f}, records[5].pos);
	records[5].data.primed_tnt = (struct archived_primed_tnt_state) {
		.fuse = 0,
		.explosion_pending = true,
	};
}

static void assert_records(const struct chunk_entities* out) {
	assert(out->count == 6);
	assert(out->entities[0].kind == ARCHIVED_ENTITY_ITEM);
	assert(out->entities[0].source_id == 41);
	assert(out->entities[0].data.item.item.id == 278);
	assert(out->entities[0].data.item.item.durability == 1500);
	assert(out->entities[0].data.item.age == 201);
	assert(feq(out->entities[0].fall_distance, 4.25f));
	assert(out->entities[0].fire == 187); // FH-18: positive, non-monster kind

	const struct archived_entity* mob = &out->entities[1];
	assert(mob->kind == ARCHIVED_ENTITY_MONSTER && mob->source_id == 42);
	assert(mob->data.monster.monster_id == MONSTER_SKELETON);
	assert(mob->health == 7);
	// FH-18: negative round-trips exactly (fire-immunity cooldown), and stays
	// INDEPENDENT of the monster's own fire_time tag (44 != -20).
	assert(mob->fire == -20);
	assert(mob->data.monster.fire_time == 44);
	assert(mob->data.monster.hurt_time == 5);
	assert(mob->data.monster.entity_age == 444);
	assert(mob->data.monster.death_time == 0
		   && mob->data.monster.death_loot_dropped);
	assert(feq(mob->fall_distance, 1.75f));
	assert(feq(mob->data.monster.squid_phase_vel, 0.14f));

	const struct archived_entity* arrow = &out->entities[2];
	assert(arrow->kind == ARCHIVED_ENTITY_ARROW && arrow->source_id == 43);
	assert(arrow->data.arrow.owner_source_id == 42);
	assert(arrow->data.arrow.from_skeleton && arrow->data.arrow.in_ground);
	assert(arrow->data.arrow.age == 2000);
	assert(arrow->data.arrow.stuck_ticks == 99);
	assert(arrow->data.arrow.shake_ticks == 2 && !arrow->data.arrow.from_player);
	assert(feq(arrow->fall_distance, 0.75f));

	const struct archived_entity* cart = &out->entities[3];
	assert(cart->kind == ARCHIVED_ENTITY_MINECART && cart->source_id == 44);
	assert(cart->data.minecart.occupied);
	assert(cart->data.minecart.occupant_source_id == 0);
	assert(feq(cart->data.minecart.speed, 0.35f));
	assert(feq(cart->fall_distance, 2.5f));

	const struct archived_entity* sheep = &out->entities[4];
	assert(sheep->kind == ARCHIVED_ENTITY_MONSTER);
	assert(sheep->data.monster.monster_id == MONSTER_SHEEP);
	assert(sheep->data.monster.fleece_color == 6);

	const struct archived_entity* tnt = &out->entities[5];
	assert(tnt->kind == ARCHIVED_ENTITY_PRIMED_TNT && tnt->source_id == 46);
	assert(tnt->data.primed_tnt.fuse == 0);
	assert(tnt->data.primed_tnt.explosion_pending);
	assert(!tnt->data.primed_tnt.legacy_block_backed);
	assert(feq(tnt->fall_distance, 3.5f));
	assert(feq(tnt->pos[0], 14.5f) && feq(tnt->pos[1], 64.5f)
		   && feq(tnt->pos[2], 15.5f));
}

static void test_common_fall_distance_is_single_tag(
	const struct chunk_entities* input) {
	/* Entity.writeToNBT writes FallDistance once in the common base method for
	 * items, living mobs, carts, arrows, and primed TNT alike. In particular the
	 * monster codec must not also emit a subclass duplicate. [740c583 Entity]
	 */
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(input, &arena);
	assert(list && arena);
	const size_t indices[] = {0, 1, 2, 3, 5};
	const float expected[] = {4.25f, 1.75f, 0.75f, 2.5f, 3.5f};
	for(size_t i = 0; i < sizeof(indices) / sizeof(indices[0]); i++) {
		nbt_node* entity = list_compound_at(list, indices[i]);
		assert(entity);
		assert(child_named_count(entity, "FallDistance") == 1);
		nbt_node* fall = child_named(entity, "FallDistance");
		assert(fall && fall->type == TAG_FLOAT);
		assert(feq(fall->payload.tag_float, expected[i]));
	}

	/* Older CaveWii item/cart/arrow/TNT records predate the common tag. Its
	 * absence must retain the Entity constructor's zero, while the historical
	 * monster FallDistance tag continues to parse through the common field. */
	nbt_node* old_item_fall
		= child_named(list_compound_at(list, 0), "FallDistance");
	assert(old_item_fall);
	old_item_fall->name = "CaveWiiPreCommonFallDistance";
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == input->count);
	assert(parsed.entities[0].fall_distance == 0.0f);
	assert(feq(parsed.entities[1].fall_distance, 1.75f));
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

static void test_malformed_record_is_skipped(const struct chunk_entities* input) {
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(input, &arena);
	assert(list && arena);
	struct nbt_list* first = list_entry(list->entry.flink, struct nbt_list, entry);
	nbt_node* compound = first->data;
	assert(compound && compound->type == TAG_COMPOUND);

	nbt_node* pos_list = NULL;
	struct list_head* p;
	list_for_each(p, &compound->payload.tag_compound->entry) {
		nbt_node* child = list_entry(p, struct nbt_list, entry)->data;
		if(child && child->name && strcmp(child->name, "Pos") == 0)
			pos_list = child;
	}
	assert(pos_list && pos_list->type == TAG_LIST);
	struct nbt_list* x = list_entry(pos_list->payload.tag_list->entry.flink,
									 struct nbt_list, entry);
	x->data->payload.tag_double = NAN;

	nbt_node list_node = {
		.type = TAG_LIST,
		.name = "Entities",
		.payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 5); /* bad item skipped; remaining records survive */
	assert(parsed.entities[0].kind == ARCHIVED_ENTITY_MONSTER);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

static void test_structural_nonempty_survives_unknown_record_filter(void) {
	/* Persistence must remember the raw list, not only recognized records. An
	 * unknown/forward-version compound parses to zero runtime entities, but a
	 * later empty checkpoint still has to rewrite the chunk to clear it. */
	struct nbt_list unknown_fields = {.data = NULL};
	struct nbt_list entities = {
		.data = &(nbt_node) {.type = TAG_COMPOUND},
	};
	nbt_node unknown = {
		.type = TAG_COMPOUND,
		.payload.tag_compound = &unknown_fields,
	};
	struct nbt_list unknown_link = {.data = &unknown};
	INIT_LIST_HEAD(&unknown_fields.entry);
	INIT_LIST_HEAD(&entities.entry);
	INIT_LIST_HEAD(&unknown_link.entry);
	list_add_tail(&unknown_link.entry, &entities.entry);
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = &entities,
	};

	assert(chunk_entities_nbt_list_nonempty(&list_node));
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);

	list_del(&unknown_link.entry);
	assert(!chunk_entities_nbt_list_nonempty(&list_node));
}

static void test_parse_attempts_are_bounded(const struct chunk_entities* input) {
	/* The fail-closed ceiling applies to REAL candidate records (TAG_COMPOUND
	 * entries): more than CHUNK_ENTITY_ARCHIVE_READ_MAX compounds refuses the
	 * chunk rather than truncating the unseen tail. (Non-compound garbage no
	 * longer counts toward this bound -- see the scalar-garbage test below,
	 * bug-hunt D2.) The same compound node is linked repeatedly: the counting
	 * pass only inspects entry types, so identity reuse is fine here. */
	void* arena = NULL;
	struct nbt_list* valid = chunk_entities_build(input, &arena);
	assert(valid && arena);
	struct nbt_list* first
		= list_entry(valid->entry.flink, struct nbt_list, entry);

	struct nbt_list bounded;
	memset(&bounded, 0, sizeof(bounded));
	INIT_LIST_HEAD(&bounded.entry);
	struct nbt_list* links
		= calloc(CHUNK_ENTITY_ARCHIVE_READ_MAX + 1, sizeof(*links));
	assert(links);
	for(size_t i = 0; i < CHUNK_ENTITY_ARCHIVE_READ_MAX + 1; i++) {
		INIT_LIST_HEAD(&links[i].entry);
		links[i].data = first->data;
		list_add_tail(&links[i].entry, &bounded.entry);
	}

	nbt_node list_node = {
		.type = TAG_LIST,
		.name = "Entities",
		.payload.tag_list = &bounded,
	};
	struct chunk_entities parsed = {0};
	assert(!chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);
	free(links);
	chunk_entities_build_free(arena);
}

static void test_scalar_garbage_is_skipped_not_amplified(
	const struct chunk_entities* input) {
	/* Bug-hunt D2: the pre-parse candidate count feeds a calloc, and it used to
	 * count RAW list entries -- a corrupt/hostile list of tiny scalar entries
	 * (a few encoded bytes each) amplified into a transient allocation of up to
	 * READ_MAX * sizeof(struct archived_entity) on the 24MB-MEM1 Wii, and any
	 * list longer than READ_MAX failed the whole chunk closed even when every
	 * excess entry was unparseable garbage. Now only TAG_COMPOUND entries count
	 * (Beta's writer emits nothing else; parse_entity skips non-compounds
	 * regardless), so scalar padding neither amplifies the allocation nor costs
	 * the chunk: the real records still load. */
	void* arena = NULL;
	struct nbt_list* valid = chunk_entities_build(input, &arena);
	assert(valid && arena);

	struct nbt_list padded;
	memset(&padded, 0, sizeof(padded));
	INIT_LIST_HEAD(&padded.entry);
	nbt_node scalar = {.type = TAG_BYTE, .payload.tag_byte = 7};
	struct nbt_list* links
		= calloc(CHUNK_ENTITY_ARCHIVE_READ_MAX + 1, sizeof(*links));
	assert(links);
	for(size_t i = 0; i < CHUNK_ENTITY_ARCHIVE_READ_MAX + 1; i++) {
		INIT_LIST_HEAD(&links[i].entry);
		links[i].data = &scalar;
		list_add_tail(&links[i].entry, &padded.entry);
	}
	/* The six real records ride behind the garbage, in build order. */
	struct nbt_list record_links[6];
	struct list_head* p = valid->entry.flink;
	for(size_t i = 0; i < input->count; i++, p = p->flink) {
		record_links[i].data = list_entry(p, struct nbt_list, entry)->data;
		INIT_LIST_HEAD(&record_links[i].entry);
		list_add_tail(&record_links[i].entry, &padded.entry);
	}

	nbt_node list_node = {
		.type = TAG_LIST,
		.name = "Entities",
		.payload.tag_list = &padded,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == input->count);
	chunk_entities_free(&parsed);
	free(links);
	chunk_entities_build_free(arena);
}

static void test_unsigned_fields_round_trip(const struct chunk_entities* input) {
	struct archived_entity records[6];
	memcpy(records, input->entities, sizeof(records));
	records[0].source_id = UINT32_C(0xf0000029);
	records[0].data.item.item.id = UINT16_C(40000);
	records[0].data.item.item.durability = UINT16_C(50000);
	records[0].data.item.item.count = UINT8_C(200);
	records[2].data.arrow.owner_source_id = UINT32_MAX;
	records[3].data.minecart.last_meta = UINT8_MAX;

	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = records, .count = 6}, &arena);
	assert(list && arena);
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 6);
	assert(parsed.entities[0].source_id == UINT32_C(0xf0000029));
	assert(parsed.entities[0].data.item.item.id == UINT16_C(40000));
	assert(parsed.entities[0].data.item.item.durability == UINT16_C(50000));
	assert(parsed.entities[0].data.item.item.count == UINT8_C(200));
	assert(parsed.entities[2].data.arrow.owner_source_id == UINT32_MAX);
	assert(parsed.entities[3].data.minecart.last_meta == UINT8_MAX);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

/* ci-1101/41 item 12: EntityArrow.writeEntityToNBT (RetroMCP
 * EntityArrow.java:241,243) names the shake counter "shake" (byte) and the
 * pickup flag "player" (boolean byte). The writer uses Beta's names; the
 * reader still accepts the pre-fix CaveWiiShakeTicks (int) /
 * CaveWiiFromPlayer (byte) pair, and such an old native record stays
 * byte-proven deletion-safe and converges to the Beta names on rewrite. */
static void test_arrow_beta_tag_names(const struct chunk_entities* input) {
	struct archived_entity one = input->entities[2];
	assert(one.kind == ARCHIVED_ENTITY_ARROW);
	one.data.arrow.from_player = true;
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = &one, .count = 1}, &arena);
	assert(list && arena);
	nbt_node* arrow = list_compound_at(list, 0);
	nbt_node* player = child_named(arrow, "player");
	nbt_node* shake = child_named(arrow, "shake");
	assert(player && player->type == TAG_BYTE && player->payload.tag_byte == 1);
	assert(shake && shake->type == TAG_BYTE && shake->payload.tag_byte == 2);
	assert(!child_named(arrow, "CaveWiiFromPlayer"));
	assert(!child_named(arrow, "CaveWiiShakeTicks"));
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 1 && parsed.entities[0].data.arrow.from_player
		   && parsed.entities[0].data.arrow.shake_ticks == 2);
	chunk_entities_free(&parsed);
	/* The generated (new-name) list, kept for the convergence check. */
	nbt_node* generated = nbt_clone(&list_node);
	assert(generated);

	/* Rewrite it into the exact pre-fix shape, in place. */
	player->name = (char*)"CaveWiiFromPlayer";
	shake->name = (char*)"CaveWiiShakeTicks";
	shake->type = TAG_INT;
	shake->payload.tag_int = 2;
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 1 && parsed.entities[0].data.arrow.from_player
		   && parsed.entities[0].data.arrow.shake_ticks == 2
		   && parsed.entities[0].data.arrow.item_id == 262
		   && parsed.entities[0].data.arrow.owner_source_id == 42);
	/* Native snapshot WITHOUT the arrow: the old record is deletion-safe. */
	struct nbt_list empty_list = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
	INIT_LIST_HEAD(&empty_list.entry);
	nbt_node empty_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = &empty_list,
	};
	struct chunk_entities empty = {0};
	nbt_node* merged = chunk_entities_preserve(
		&list_node, &empty_node, &empty, true, 0, 0);
	assert(merged && nbt_list_count(merged) == 0);
	nbt_free(merged);
	/* Native snapshot WITH the arrow: the record converges to Beta names. */
	struct chunk_entities same = {.entities = &parsed.entities[0], .count = 1};
	merged = chunk_entities_preserve(&list_node, generated, &same, true, 0, 0);
	assert(merged && nbt_list_count(merged) == 1);
	assert(item_nbt_equal(list_compound_at(merged->payload.tag_list, 0),
						  list_compound_at(generated->payload.tag_list, 0)));
	nbt_free(merged);
	chunk_entities_free(&parsed);
	nbt_free(generated);
	chunk_entities_build_free(arena);
}

static void test_corrupt_optional_fields_are_sanitized(
	const struct chunk_entities* input) {
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(input, &arena);
	assert(list && arena);

	nbt_node* monster = list_compound_at(list, 1);
	nbt_node* arrow = list_compound_at(list, 2);
	nbt_node* cart = list_compound_at(list, 3);
	nbt_node* sheep = list_compound_at(list, 4);
	assert(monster && arrow && cart && sheep);
	child_named(monster, "FallDistance")->payload.tag_float = NAN;
	child_named(monster, "CaveWiiEntityAge")->payload.tag_int = INT32_MAX;
	child_named(arrow, "CaveWiiAge")->payload.tag_int = -1;
	child_named(arrow, "CaveWiiStuckTicks")->payload.tag_int = INT32_MAX;
	child_named(cart, "CaveWiiSpeed")->payload.tag_float = INFINITY;
	child_named(cart, "CaveWiiHeadingX")->payload.tag_byte = INT8_MAX;
	child_named(sheep, "Health")->type = TAG_STRING;

	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 5); /* wrong-type required Health drops only the sheep */
	assert(parsed.entities[1].kind == ARCHIVED_ENTITY_MONSTER);
	assert(parsed.entities[1].fall_distance == 0.0f);
	assert(parsed.entities[1].data.monster.entity_age == 0);
	assert(parsed.entities[2].kind == ARCHIVED_ENTITY_ARROW);
	assert(parsed.entities[2].data.arrow.age == 0);
	assert(parsed.entities[2].data.arrow.stuck_ticks == 0);
	assert(parsed.entities[3].kind == ARCHIVED_ENTITY_MINECART);
	assert(parsed.entities[3].data.minecart.speed == 0.0f);
	assert(parsed.entities[3].data.minecart.hx == 0);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

// FH-18: a hostile/malformed "Fire" tag -- a real TAG_SHORT can never hold an
// out-of-int16_t value, but read_int() also accepts TAG_BYTE/TAG_INT for this
// name (entity_archive.c's read_int type switch), so a type-confused hostile
// chunk CAN present a wider int. That must CLAMP, not overflow/UB the
// (int16_t) cast -- the same defensive-parsing framing entity_archive.h's own
// header documents for this whole file, and the same clamp shape as Health.
static void test_fire_value_clamps_to_int16_range(
	const struct chunk_entities* input) {
	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(input, &arena);
	assert(list && arena);

	nbt_node* item = list_compound_at(list, 0);
	nbt_node* monster = list_compound_at(list, 1);
	assert(item && monster);
	nbt_node* item_fire = child_named(item, "Fire");
	nbt_node* monster_fire = child_named(monster, "Fire");
	assert(item_fire->type == TAG_SHORT && monster_fire->type == TAG_SHORT);
	item_fire->type = TAG_INT;
	item_fire->payload.tag_int = INT32_MAX;
	monster_fire->type = TAG_INT;
	monster_fire->payload.tag_int = INT32_MIN;

	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 6);
	assert(parsed.entities[0].fire == INT16_MAX);
	assert(parsed.entities[1].fire == INT16_MIN);
	// Nothing else on either record was disturbed by the corruption.
	assert(parsed.entities[1].data.monster.fire_time == 44);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

static void test_far_tnt_uses_runtime_position_chunk_ownership(void) {
	const int32_t x = INT32_C(16777231); /* rounds into the next chunk as float */
	struct archived_entity record = {0};
	record.kind = ARCHIVED_ENTITY_PRIMED_TNT;
	record.pos[0] = (float)x + 0.5f;
	record.pos[1] = 64.5f;
	record.pos[2] = 0.5f;
	record.data.primed_tnt = (struct archived_primed_tnt_state) {
		.fuse = 37,
	};
	void* arena = NULL;
	nbt_node* compound = NULL;
	struct nbt_list* list
		= build_single_tnt_list(&record, &arena, &compound);
	(void)compound;
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	w_coord_t owner = (w_coord_t)floorf(record.pos[0] / CHUNK_SIZE);
	assert(chunk_entities_parse(&list_node, owner, 0, &parsed));
	assert(parsed.count == 1);
	assert(feq(parsed.entities[0].pos[0], record.pos[0]));
	assert(!parsed.entities[0].data.primed_tnt.legacy_block_backed);
	chunk_entities_free(&parsed);
	assert(chunk_entities_parse(
		&list_node, (w_coord_t)(x / CHUNK_SIZE), 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);
	chunk_entities_build_free(arena);
}

static void test_legacy_block_tnt_record_is_detected(void) {
	struct archived_entity record = {0};
	record.kind = ARCHIVED_ENTITY_PRIMED_TNT;
	record.pos[0] = 14.5f;
	record.pos[1] = 64.5f;
	record.pos[2] = 15.5f;
	record.data.primed_tnt.fuse = 37;
	void* arena = NULL;
	nbt_node* compound = NULL;
	struct nbt_list* list
		= build_single_tnt_list(&record, &arena, &compound);
	nbt_node coords[3] = {0};
	struct nbt_list wraps[3] = {0};
	append_legacy_coords(compound, coords, wraps, 14, 64, 15, 3);

	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 1);
	const struct archived_primed_tnt_state* t
		= &parsed.entities[0].data.primed_tnt;
	assert(t->legacy_block_backed);
	assert(t->x == 14 && t->y == 64 && t->z == 15 && t->fuse == 37);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
}

static void test_far_legacy_tnt_uses_integer_chunk_ownership(void) {
	const int32_t x = INT32_C(16777231); /* float Pos rounds into next chunk */
	struct archived_entity record = {0};
	record.kind = ARCHIVED_ENTITY_PRIMED_TNT;
	record.pos[0] = (float)x + 0.5f;
	record.pos[1] = 64.5f;
	record.pos[2] = 0.5f;
	record.data.primed_tnt.fuse = 37;
	void* arena = NULL;
	nbt_node* compound = NULL;
	struct nbt_list* list
		= build_single_tnt_list(&record, &arena, &compound);
	nbt_node coords[3] = {0};
	struct nbt_list wraps[3] = {0};
	append_legacy_coords(compound, coords, wraps, x, 64, 0, 3);
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	w_coord_t integer_owner = (w_coord_t)(x / CHUNK_SIZE);
	w_coord_t rounded_owner
		= (w_coord_t)floorf(record.pos[0] / CHUNK_SIZE);
	assert(integer_owner != rounded_owner);
	assert(chunk_entities_parse(&list_node, integer_owner, 0, &parsed));
	assert(parsed.count == 1);
	assert(parsed.entities[0].data.primed_tnt.legacy_block_backed);
	assert(parsed.entities[0].data.primed_tnt.x == x);
	chunk_entities_free(&parsed);
	assert(chunk_entities_parse(&list_node, rounded_owner, 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);
	chunk_entities_build_free(arena);
}

static void test_legacy_coordinate_tags_must_be_complete_and_numeric(void) {
	struct archived_entity record = {0};
	record.kind = ARCHIVED_ENTITY_PRIMED_TNT;
	glm_vec3_copy((vec3) {14.5f, 64.5f, 15.5f}, record.pos);
	record.data.primed_tnt.fuse = 37;

	/* All tags are present, but X has the wrong type: this is malformed legacy
	 * data, not a modern moving-TNT record with three ignorable extensions. */
	void* arena = NULL;
	nbt_node* compound = NULL;
	struct nbt_list* list
		= build_single_tnt_list(&record, &arena, &compound);
	nbt_node coords[3] = {0};
	struct nbt_list wraps[3] = {0};
	append_legacy_coords(compound, coords, wraps, 14, 64, 15, 3);
	coords[0].type = TAG_STRING;
	coords[0].payload.tag_string = "not-an-integer";
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);
	chunk_entities_build_free(arena);

	/* A numeric X/Y pair with Z absent is likewise an invalid partial legacy
	 * triple and must not silently become a modern record. */
	arena = NULL;
	compound = NULL;
	list = build_single_tnt_list(&record, &arena, &compound);
	memset(coords, 0, sizeof(coords));
	memset(wraps, 0, sizeof(wraps));
	append_legacy_coords(compound, coords, wraps, 14, 64, 15, 2);
	list_node.payload.tag_list = list;
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == 0 && parsed.entities == NULL);
	chunk_entities_build_free(arena);
}

static void test_writer_has_no_legacy_608_cap(void) {
	/* The deleted block-fuse table once made 608 look like a runtime bound.
	 * Dense real EntityTNTPrimed chains can exceed it, so the writer must encode
	 * the complete live set (or report an allocation/format failure), never
	 * reject/truncate merely because record 609 exists. */
	enum { COUNT = 609 };
	struct archived_entity* records = calloc(COUNT, sizeof(*records));
	assert(records);
	for(size_t i = 0; i < COUNT; i++) {
		records[i].kind = ARCHIVED_ENTITY_PRIMED_TNT;
		records[i].source_id = (uint32_t)i + 1;
		glm_vec3_copy((vec3) {8.5f, 70.5f, 8.5f}, records[i].pos);
		records[i].data.primed_tnt.fuse = (uint16_t)(10 + i % 20);
	}

	void* arena = NULL;
	struct nbt_list* list = chunk_entities_build(
		&(struct chunk_entities) {.entities = records, .count = COUNT}, &arena);
	assert(list && arena);
	nbt_node list_node = {
		.type = TAG_LIST, .name = "Entities", .payload.tag_list = list,
	};
	struct chunk_entities parsed = {0};
	assert(chunk_entities_parse(&list_node, 0, 0, &parsed));
	assert(parsed.count == COUNT);
	assert(parsed.entities[COUNT - 1].source_id == COUNT);
	chunk_entities_free(&parsed);
	chunk_entities_build_free(arena);
	free(records);
}

/* C35 IMPPROJ: exact pure-Beta PrimedTnt / FallingSand / Snowball rows (and
 * the Egg / Fireball ids Beta itself never loads), built as raw Beta NBT bytes
 * so nothing CaveWii-shaped leaks in. Beta tag shapes [McBetaCpp/srcorigjava]:
 * Entity.writeToNBT :825-841 (Pos/Motion doubles, Rotation floats,
 * FallDistance, Fire, Air, OnGround), EntityTNTPrimed.java:89-97 (Fuse byte,
 * read signed), EntityFallingSand.java:94-102 (Tile byte, read & 0xff),
 * EntitySnowball.java:236-254 (xTile/yTile/zTile short, inTile/shake/
 * inGround byte). */
struct c35_bytes { uint8_t b[512]; size_t n; };
static void c35_put(struct c35_bytes* r, uint64_t v, int bytes) {
	assert(r->n + (size_t)bytes <= sizeof(r->b));
	for(int i = bytes - 1; i >= 0; i--)
		r->b[r->n++] = (uint8_t)(v >> (8 * i));
}
static void c35_name(struct c35_bytes* r, uint8_t type, const char* name) {
	c35_put(r, type, 1);
	c35_put(r, strlen(name), 2);
	for(const char* c = name; *c; c++)
		c35_put(r, (uint8_t)*c, 1);
}
static void c35_double(struct c35_bytes* r, double d) {
	uint64_t u;
	memcpy(&u, &d, sizeof(u));
	c35_put(r, u, 8);
}
static void c35_float(struct c35_bytes* r, float f) {
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	c35_put(r, u, 4);
}
struct c35_tag { const char* name; uint8_t type; int value; };
/* Root { Entities: [ {id, Pos, Motion, Rotation, FallDistance, Fire, Air,
 * OnGround, <class tags>} ] } in Beta's own key order. */
static nbt_node* c35_beta_row(const char* id, double y, double vy,
							  const struct c35_tag* tags, size_t ntags) {
	struct c35_bytes r = {0};
	c35_name(&r, TAG_COMPOUND, "");
	c35_name(&r, TAG_LIST, "Entities");
	c35_put(&r, TAG_COMPOUND, 1);
	c35_put(&r, 1, 4);
	c35_name(&r, TAG_STRING, "id");
	c35_put(&r, strlen(id), 2);
	for(const char* c = id; *c; c++)
		c35_put(&r, (uint8_t)*c, 1);
	c35_name(&r, TAG_LIST, "Pos");
	c35_put(&r, TAG_DOUBLE, 1); c35_put(&r, 3, 4);
	c35_double(&r, 8.25); c35_double(&r, y); c35_double(&r, 8.75);
	c35_name(&r, TAG_LIST, "Motion");
	c35_put(&r, TAG_DOUBLE, 1); c35_put(&r, 3, 4);
	c35_double(&r, 0.0); c35_double(&r, vy); c35_double(&r, 0.0);
	c35_name(&r, TAG_LIST, "Rotation");
	c35_put(&r, TAG_FLOAT, 1); c35_put(&r, 2, 4);
	c35_float(&r, 0.0f); c35_float(&r, 0.0f);
	c35_name(&r, TAG_FLOAT, "FallDistance"); c35_float(&r, 0.0f);
	c35_name(&r, TAG_SHORT, "Fire"); c35_put(&r, (uint16_t)-1, 2);
	c35_name(&r, TAG_SHORT, "Air"); c35_put(&r, 300, 2);
	c35_name(&r, TAG_BYTE, "OnGround"); c35_put(&r, 0, 1);
	for(size_t i = 0; i < ntags; i++) {
		c35_name(&r, tags[i].type, tags[i].name);
		c35_put(&r, (uint64_t)(int64_t)tags[i].value,
				tags[i].type == TAG_SHORT ? 2 : 1);
	}
	c35_put(&r, 0, 1); /* TAG_End: entity compound */
	c35_put(&r, 0, 1); /* TAG_End: root */
	nbt_node* root = nbt_parse(r.b, r.n);
	assert(root);
	return root;
}
static const nbt_node* c35_child(const nbt_node* comp, const char* name) {
	return child_named((nbt_node*)comp, name);
}
static nbt_node* c35_list(nbt_node* root) {
	nbt_node* list = child_named(root, "Entities");
	assert(list && list->type == TAG_LIST);
	return list;
}

struct c35_case {
	const char* name;
	const char* id;
	struct c35_tag tags[6];
	size_t ntags;
	bool live; /* Beta loads it AND CaveWii can write it back */
};

static void test_c35_beta_projectiles(void) {
	static const struct c35_case cases[] = {
		{"tnt_fuse80", "PrimedTnt", {{"Fuse", TAG_BYTE, 80}}, 1, true},
		/* EntityTNTPrimed.java:96 fuse = getByte("Fuse") (signed);
		 * onUpdate :67 explodes (post-decrement test, <= 0) on the first tick for
		 * 0 and for any negative value alike: -5 loads as 0. */
		{"tnt_fuse0", "PrimedTnt", {{"Fuse", TAG_BYTE, 0}}, 1, true},
		{"tnt_fuse-5", "PrimedTnt", {{"Fuse", TAG_BYTE, -5}}, 1, true},
		/* r2: any positive byte counts down (server_entity_archive_kind
		 * now archives Beta's whole byte range). */
		{"tnt_fuse127", "PrimedTnt", {{"Fuse", TAG_BYTE, 127}}, 1, true},
		{"sand_tile12", "FallingSand", {{"Tile", TAG_BYTE, 12}}, 1, true},
		{"gravel_tile13", "FallingSand", {{"Tile", TAG_BYTE, 13}}, 1, true},
		/* EntityFallingSand.java:55-59: Tile 0 dies on its first update
		 * (live, then gone). Any block whose class keeps Block's default
		 * placement rule falls and lands like sand (stone). A torch
		 * (BlockTorch.canPlaceBlockAt) has its own rule: opaque for now.
		 * Tile 200 names no block: Beta NPEs rendering/landing it
		 * (RenderFallingSand, World.canBlockBePlacedAt). */
		{"sand_tile0", "FallingSand", {{"Tile", TAG_BYTE, 0}}, 1, true},
		{"stone_tile1", "FallingSand", {{"Tile", TAG_BYTE, 1}}, 1, true},
		{"torch_tile50", "FallingSand", {{"Tile", TAG_BYTE, 50}}, 1, false},
		/* C41 FALLTEX: the falling render is Beta's for all 57
		 * default-placement ids (tests/test_falling_block_render.c), so the
		 * 18 ids C35 r4/r5 hid load live again. */
		{"web_tile30", "FallingSand", {{"Tile", TAG_BYTE, 30}}, 1, true},
		{"dispenser_tile23", "FallingSand", {{"Tile", TAG_BYTE, 23}}, 1, true},
		{"bed_tile26", "FallingSand", {{"Tile", TAG_BYTE, 26}}, 1, true},
		{"grass_tile2", "FallingSand", {{"Tile", TAG_BYTE, 2}}, 1, true},
		{"log_tile17", "FallingSand", {{"Tile", TAG_BYTE, 17}}, 1, true},
		{"leaves_tile18", "FallingSand", {{"Tile", TAG_BYTE, 18}}, 1, true},
		{"piston_tile29", "FallingSand", {{"Tile", TAG_BYTE, 29}}, 1, true},
		{"sticky_tile33", "FallingSand", {{"Tile", TAG_BYTE, 33}}, 1, true},
		{"water_tile8", "FallingSand", {{"Tile", TAG_BYTE, 8}}, 1, true},
		{"water_tile9", "FallingSand", {{"Tile", TAG_BYTE, 9}}, 1, true},
		{"lava_tile10", "FallingSand", {{"Tile", TAG_BYTE, 10}}, 1, true},
		{"lava_tile11", "FallingSand", {{"Tile", TAG_BYTE, 11}}, 1, true},
		{"step_tile44", "FallingSand", {{"Tile", TAG_BYTE, 44}}, 1, true},
		{"farmland_tile60", "FallingSand", {{"Tile", TAG_BYTE, 60}}, 1, true},
		{"furnace_tile61", "FallingSand", {{"Tile", TAG_BYTE, 61}}, 1, true},
		{"furnace_lit_tile62", "FallingSand", {{"Tile", TAG_BYTE, 62}}, 1, true},
		{"sign_tile63", "FallingSand", {{"Tile", TAG_BYTE, 63}}, 1, true},
		{"wallsign_tile68", "FallingSand", {{"Tile", TAG_BYTE, 68}}, 1, true},
		{"portal_tile90", "FallingSand", {{"Tile", TAG_BYTE, 90}}, 1, true},
		{"unknown_tile200", "FallingSand", {{"Tile", TAG_BYTE, -56}}, 1, false},
		{"snowball", "Snowball", {{"xTile", TAG_SHORT, -1},
			{"yTile", TAG_SHORT, -1}, {"zTile", TAG_SHORT, -1},
			{"inTile", TAG_BYTE, 0}, {"shake", TAG_BYTE, 0},
			{"inGround", TAG_BYTE, 0}}, 6, true},
		/* EntitySnowball.java:124-146: inGround=1 sits on its tile, shake
		 * counts down; both live since r2. */
		{"snowball_inground", "Snowball", {{"xTile", TAG_SHORT, 8},
			{"yTile", TAG_SHORT, 63}, {"zTile", TAG_SHORT, 8},
			{"inTile", TAG_BYTE, 1}, {"shake", TAG_BYTE, 0},
			{"inGround", TAG_BYTE, 1}}, 6, true},
		{"snowball_shake", "Snowball", {{"xTile", TAG_SHORT, -1},
			{"yTile", TAG_SHORT, -1}, {"zTile", TAG_SHORT, -1},
			{"inTile", TAG_BYTE, 0}, {"shake", TAG_BYTE, 5},
			{"inGround", TAG_BYTE, 0}}, 6, true},
		/* EntityList.java:130-153 maps no "Egg" and no "Fireball": Beta's
		 * createEntityFromNBT skips both (:77-83). */
		{"egg", "Egg", {{"xTile", TAG_SHORT, -1}, {"yTile", TAG_SHORT, -1},
			{"zTile", TAG_SHORT, -1}, {"inTile", TAG_BYTE, 0},
			{"shake", TAG_BYTE, 0}, {"inGround", TAG_BYTE, 0}}, 6, false},
		{"fireball", "Fireball", {{"xTile", TAG_SHORT, -1},
			{"yTile", TAG_SHORT, -1}, {"zTile", TAG_SHORT, -1},
			{"inTile", TAG_BYTE, 0}, {"shake", TAG_BYTE, 0},
			{"inGround", TAG_BYTE, 0}}, 6, false},
	};
	const size_t ncases = sizeof(cases) / sizeof(cases[0]);
	size_t wrong = 0;
	for(size_t c = 0; c < ncases; c++) {
		nbt_node* root = c35_beta_row(cases[c].id, 100.5, -0.25,
									  cases[c].tags, cases[c].ntags);
		struct chunk_entities live = {0};
		assert(chunk_entities_parse(c35_list(root), 0, 0, &live));
		printf("C35 %s live=%zu (want %d)\n", cases[c].name, live.count,
			   cases[c].live ? 1 : 0);
		if(live.count != (cases[c].live ? 1u : 0u))
			wrong++;
		chunk_entities_free(&live);
		nbt_free(root);
	}
	if(wrong) {
		fprintf(stderr, "C35 RED: %zu of %zu cases load wrong\n", wrong,
				ncases);
		assert(!"C35 imported projectile admission");
	}

	for(size_t c = 0; c < ncases; c++) {
		nbt_node* root = c35_beta_row(cases[c].id, 100.5, -0.25,
									  cases[c].tags, cases[c].ntags);
		nbt_node* old = c35_list(root);
		struct chunk_entities live = {0};
		assert(chunk_entities_parse(old, 0, 0, &live));
		if(!cases[c].live) {
			/* DUPCLASS: not live -> kept verbatim, never refused. */
			struct nbt_list empty = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
			INIT_LIST_HEAD(&empty.entry);
			nbt_node empty_node = {.type = TAG_LIST, .name = "Entities",
				.payload.tag_list = &empty};
			struct chunk_entities none = {0};
			nbt_node* merged = chunk_entities_preserve(old, &empty_node, &none,
													   false, 0, 0);
			assert(merged && nbt_eq(merged, old));
			nbt_free(merged);
			nbt_free(root);
			continue;
		}
		const struct archived_entity* e = &live.entities[0];
		assert(e->source_id == 0 && feq(e->pos[1], 100.5f)
			   && feq(e->vel[1], -0.25f) && e->fire == -1 && e->air == 300);
		int value = cases[c].tags[0].value;
		if(e->kind == ARCHIVED_ENTITY_PRIMED_TNT)
			assert((int)e->data.primed_tnt.fuse == (value < 0 ? 0 : value)
				   && !e->data.primed_tnt.explosion_pending
				   && !e->data.primed_tnt.legacy_block_backed);
		else if(e->kind == ARCHIVED_ENTITY_FALLING_SAND)
			assert(e->data.falling_sand.block_id == (uint8_t)value);
		else {
			/* EntitySnowball.java:236-254: the thrower is not persisted
			 * (null owner, never the host's id 0); ticksInAir restarts. */
			assert(e->kind == ARCHIVED_ENTITY_SNOWBALL);
			assert(e->data.egg.owner_source_id == UINT32_MAX
				   && e->data.egg.age == 0);
		}

		/* Unchanged: the exact Beta bytes are kept (retain plan). */
		void* arena = NULL;
		struct nbt_list* gen = chunk_entities_build(&live, &arena);
		assert(gen);
		nbt_node gen_node = {.type = TAG_LIST, .name = "Entities",
			.payload.tag_list = gen};
		nbt_node* merged = chunk_entities_preserve(old, &gen_node, &live,
												   false, 0, 0);
		assert(merged && nbt_eq(merged, old));
		nbt_free(merged);
		chunk_entities_build_free(arena);

		/* Changed (one Beta tick later): regenerated Beta-shaped, reload
		 * equal. */
		struct archived_entity moved = *e;
		moved.source_id = 77;
		moved.pos[1] -= 0.5f;
		if(moved.kind == ARCHIVED_ENTITY_PRIMED_TNT && moved.data.primed_tnt.fuse > 0)
			moved.data.primed_tnt.fuse--;
		struct chunk_entities cur = {.entities = &moved, .count = 1};
		arena = NULL;
		gen = chunk_entities_build(&cur, &arena);
		assert(gen);
		gen_node.payload.tag_list = gen;
		merged = chunk_entities_preserve(old, &gen_node, &cur, false, 0, 0);
		assert(merged && nbt_list_count(merged) == 1);
		const nbt_node* row = list_compound_at(merged->payload.tag_list, 0);
		static const struct { const char* name; nbt_type type; } common[] = {
			{"id", TAG_STRING}, {"Pos", TAG_LIST}, {"Motion", TAG_LIST},
			{"Rotation", TAG_LIST}, {"FallDistance", TAG_FLOAT},
			{"Fire", TAG_SHORT}, {"Air", TAG_SHORT}, {"OnGround", TAG_BYTE},
		};
		for(size_t k = 0; k < sizeof(common) / sizeof(common[0]); k++) {
			const nbt_node* n = c35_child(row, common[k].name);
			assert(n && n->type == common[k].type);
		}
		for(size_t k = 0; k < cases[c].ntags; k++) {
			const nbt_node* n = c35_child(row, cases[c].tags[k].name);
			assert(n && n->type == cases[c].tags[k].type);
			int want = cases[c].tags[k].value;
			if(!strcmp(cases[c].tags[k].name, "Fuse"))
				want = moved.data.primed_tnt.fuse;
			assert((n->type == TAG_SHORT ? n->payload.tag_short
										 : n->payload.tag_byte) == want);
		}
		assert(c35_child(row, "Fire")->payload.tag_short == -1
			   && c35_child(row, "Air")->payload.tag_short == 300);
		struct chunk_entities back = {0};
		assert(chunk_entities_parse(merged, 0, 0, &back) && back.count == 1);
		assert(back.entities[0].kind == moved.kind
			   && back.entities[0].source_id == 77
			   && feq(back.entities[0].pos[1], moved.pos[1])
			   && memcmp(&back.entities[0].data, &moved.data,
						 sizeof(moved.data)) == 0);
		chunk_entities_free(&back);
		nbt_free(merged);
		chunk_entities_build_free(arena);
		chunk_entities_free(&live);
		nbt_free(root);
	}
	printf("C35 imported PrimedTnt/FallingSand/Snowball: live, Beta-shaped, reload equal\n");

	/* A CaveWii snowball saved before C35 (no Beta tile tags) is still
	 * byte-proven, so its departure saves (never CEP_NATIVE_UNSAFE). */
	struct archived_entity sb = {0};
	sb.kind = ARCHIVED_ENTITY_SNOWBALL;
	sb.source_id = 9;
	glm_vec3_copy((vec3) {8.25f, 100.5f, 8.75f}, sb.pos);
	sb.air = 300;
	sb.data.egg.age = 3;
	void* arena = NULL;
	struct nbt_list* pre = chunk_entities_build(
		&(struct chunk_entities) {.entities = &sb, .count = 1}, &arena);
	assert(pre);
	nbt_node* rec = list_compound_at(pre, 0);
	struct list_head *pos, *next;
	list_for_each_safe(pos, next, &rec->payload.tag_compound->entry) {
		nbt_node* n = list_entry(pos, struct nbt_list, entry)->data;
		if(n && n->name && (!strcmp(n->name, "xTile") || !strcmp(n->name, "yTile")
			|| !strcmp(n->name, "zTile") || !strcmp(n->name, "inTile")
			|| !strcmp(n->name, "shake") || !strcmp(n->name, "inGround")))
			list_del(pos);
	}
	nbt_node pre_node = {.type = TAG_LIST, .name = "Entities",
		.payload.tag_list = pre};
	struct nbt_list empty = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
	INIT_LIST_HEAD(&empty.entry);
	nbt_node empty_node = {.type = TAG_LIST, .name = "Entities",
		.payload.tag_list = &empty};
	struct chunk_entities none = {0};
	nbt_node* gone = chunk_entities_preserve(&pre_node, &empty_node, &none,
											 true, 0, 0);
	assert(gone && nbt_list_count(gone) == 0);
	nbt_free(gone);
	chunk_entities_build_free(arena);
}

/* C40 BETAFAT gap 1: a real Beta 1.7.3 server world holds Boats and
 * PigZombies with FallDistance far above 4096 (a boat bobbing on water and a
 * pig zombie floating in a lava sea never land, so Entity.updateFallState
 * keeps adding to it, Entity.java:534-547). Beta reads the float as is
 * (Entity.java:868 getFloat, no range) and writes it back (Entity.java:836).
 * Values quoted from BetaFat: Boat chunk (-3,-7) FallDistance 15870.177734375,
 * PigZombie Nether chunk (-2,-5) FallDistance 220377.0 with Fire 1. */
struct c40_case {
	const char* name;
	const char* id;
	float fall;
	bool live;
};

static void test_c40_beta_fall_distance(void) {
	static const struct c35_tag pig_tags[] = {
		{"Anger", TAG_SHORT, 0}, {"Health", TAG_SHORT, 15},
		{"HurtTime", TAG_SHORT, 0}, {"DeathTime", TAG_SHORT, 0},
		{"AttackTime", TAG_SHORT, 0},
	};
	const struct c40_case cases[] = {
		{"boat_fall15870", "Boat", 15870.177734375f, true},
		{"boat_fall26398", "Boat", 26398.16015625f, true},
		{"pigzombie_fall220377", "PigZombie", 220377.0f, true},
		{"pigzombie_fall223132", "PigZombie", 223132.015625f, true},
		/* Not a finite value Beta could have accumulated: stays opaque
		 * (infinity, not NaN, so nbt_eq can prove the verbatim keep). */
		{"boat_fall_inf", "Boat", INFINITY, false},
		/* (int)ceilf(f - 3) (combat.h mob/player fall damage) is defined
		 * only below 2^31; Java's (int) saturates there, C does not. */
		{"pigzombie_fall3e9", "PigZombie", 3.0e9f, false},
	};
	const size_t ncases = sizeof(cases) / sizeof(cases[0]);
	size_t wrong = 0;
	for(size_t c = 0; c < ncases; c++) {
		bool pig = !strcmp(cases[c].id, "PigZombie");
		nbt_node* root = c35_beta_row(cases[c].id, 31.4386180759,
			-0.0306094988782428, pig ? pig_tags : NULL, pig ? 5 : 0);
		nbt_node* old = c35_list(root);
		nbt_node* row = list_compound_at(old->payload.tag_list, 0);
		child_named(row, "FallDistance")->payload.tag_float = cases[c].fall;
		if(pig)
			child_named(row, "Fire")->payload.tag_short = 1;
		struct chunk_entities live = {0};
		assert(chunk_entities_parse(old, 0, 0, &live));
		printf("C40 %s live=%zu (want %d)\n", cases[c].name, live.count,
			   cases[c].live ? 1 : 0);
		if(live.count != (cases[c].live ? 1u : 0u)) {
			wrong++;
			chunk_entities_free(&live);
			nbt_free(root);
			continue;
		}
		if(!cases[c].live) {
			/* DUPCLASS: not live -> kept verbatim, never refused. */
			struct nbt_list empty = {.data = &(nbt_node) {.type = TAG_COMPOUND}};
			INIT_LIST_HEAD(&empty.entry);
			nbt_node empty_node = {.type = TAG_LIST, .name = "Entities",
				.payload.tag_list = &empty};
			struct chunk_entities none = {0};
			nbt_node* merged = chunk_entities_preserve(old, &empty_node, &none,
													   false, 0, 0);
			assert(merged && nbt_eq(merged, old));
			nbt_free(merged);
			chunk_entities_free(&live);
			nbt_free(root);
			continue;
		}
		const struct archived_entity* e = &live.entities[0];
		assert(e->source_id == 0 && e->fall_distance == cases[c].fall);
		assert(e->kind == (pig ? ARCHIVED_ENTITY_MONSTER : ARCHIVED_ENTITY_BOAT));

		/* Unchanged: the exact Beta bytes are kept. */
		void* arena = NULL;
		struct nbt_list* gen = chunk_entities_build(&live, &arena);
		assert(gen);
		nbt_node gen_node = {.type = TAG_LIST, .name = "Entities",
			.payload.tag_list = gen};
		nbt_node* merged = chunk_entities_preserve(old, &gen_node, &live,
												   false, 0, 0);
		assert(merged && nbt_eq(merged, old));
		nbt_free(merged);
		chunk_entities_build_free(arena);

		/* Changed: regenerated Beta-shaped with the same FallDistance, and
		 * the reload is equal. */
		struct archived_entity moved = *e;
		moved.source_id = 77;
		moved.pos[1] -= 0.5f;
		if(moved.has_pos_d)
			moved.pos_d[1] -= 0.5;
		struct chunk_entities cur = {.entities = &moved, .count = 1};
		arena = NULL;
		gen = chunk_entities_build(&cur, &arena);
		assert(gen);
		gen_node.payload.tag_list = gen;
		merged = chunk_entities_preserve(old, &gen_node, &cur, false, 0, 0);
		assert(merged && nbt_list_count(merged) == 1);
		const nbt_node* out = list_compound_at(merged->payload.tag_list, 0);
		const nbt_node* f = c35_child(out, "FallDistance");
		assert(f && f->type == TAG_FLOAT && f->payload.tag_float == cases[c].fall);
		struct chunk_entities back = {0};
		assert(chunk_entities_parse(merged, 0, 0, &back) && back.count == 1);
		assert(back.entities[0].kind == moved.kind
			   && back.entities[0].fall_distance == cases[c].fall);
		chunk_entities_free(&back);
		nbt_free(merged);
		chunk_entities_build_free(arena);
		chunk_entities_free(&live);
		nbt_free(root);
	}
	if(wrong) {
		fprintf(stderr, "C40 RED: %zu of %zu FallDistance cases load wrong\n",
				wrong, ncases);
		assert(!"C40 imported FallDistance admission");
	}
	printf("C40 imported Boat/PigZombie with Beta FallDistance: live, kept, reload equal\n");
}

int main(void) {
	test_fixture_dir("test_region_entities_tmp", s_fixture_TMP_WORLD, sizeof s_fixture_TMP_WORLD);
	test_c40_beta_fall_distance();
	test_c35_beta_projectiles();
	assert(region_archive_tile_entities_shape_valid(false, false, false));
	assert(region_archive_tile_entities_shape_valid(false, false, true));
	assert(!region_archive_tile_entities_shape_valid(true, false, false));
	assert(!region_archive_tile_entities_shape_valid(true, true, false));
	assert(region_archive_tile_entities_shape_valid(true, true, true));
	MKDIR(TMP_WORLD);
	MKDIR(test_fixture_join(TMP_WORLD, "/region"));
	remove(test_fixture_join(TMP_WORLD, "/region/r.0.0.mcr"));
	string_t level;
	string_init_set_str(level, TMP_WORLD);
	struct region_archive ra;
	assert(region_archive_create_new(&ra, level, 0, 0, WORLD_DIM_OVERWORLD));

	struct server_chunk sc;
	init_chunk(&sc);
	struct archived_entity records[6];
	fill_records(records);
	struct chunk_entities input = {.entities = records, .count = 6};
	struct chunk_tile_entities complete_te = {.legacy_flat_complete = true};
	assert(region_archive_set_chunk(
		&ra, 0, 0, &sc, &complete_te, &input));

	struct server_chunk loaded = {0};
	struct chunk_tile_entities loaded_te = {0};
	struct chunk_entities output = {0};
	assert(region_archive_get_chunk(
		&ra, 0, 0, &loaded, &loaded_te, &output));
	assert_records(&output);
	assert(loaded.persisted_tile_entities_complete
		   && loaded_te.legacy_flat_complete);
	assert(loaded.persisted_entities_nonempty);
	assert(memcmp(sc.ids, loaded.ids, IDS_SIZE) == 0);
	assert(memcmp(sc.metadata, loaded.metadata, NIB_SIZE) == 0);

	test_runtime_id_zero_row_in_imported_chunk();
	test_normalise_oom_never_reclassifies();
	test_capture_oom_never_reclassifies();
	test_template_table_unavailable_is_oom();
	test_runtime_id_zero_row_without_imported_set();
	assert(s_r3_fail == 0);
	test_malformed_record_is_skipped(&input);
	test_structural_nonempty_survives_unknown_record_filter();
	test_parse_attempts_are_bounded(&input);
	test_scalar_garbage_is_skipped_not_amplified(&input);
	test_unsigned_fields_round_trip(&input);
	test_common_fall_distance_is_single_tag(&input);
	test_corrupt_optional_fields_are_sanitized(&input);
	test_arrow_beta_tag_names(&input);
	test_fire_value_clamps_to_int16_range(&input);
	test_beta_owned_set_reconciliation();
	test_beta_mob_fire_and_unowned_fail_closed();
	test_beta_mixed_opaque_arrow_and_native_item_compat();
	test_beta_supported_species_set();
	test_far_tnt_uses_runtime_position_chunk_ownership();
	test_legacy_block_tnt_record_is_detected();
	test_far_legacy_tnt_uses_integer_chunk_ownership();
	test_legacy_coordinate_tags_must_be_complete_and_numeric();
	test_writer_has_no_legacy_608_cap();

	/* Moving/death can leave a chunk with no entities without changing blocks.
	 * An explicit empty rewrite must clear the prior list, not preserve it. */
	struct chunk_entities empty = {0};
	sc.modified = true;
	assert(region_archive_set_chunk(&ra, 0, 0, &sc, NULL, &empty));
	struct server_chunk cleared_chunk = {0};
	struct chunk_entities cleared = {0};
	assert(region_archive_get_chunk(&ra, 0, 0, &cleared_chunk, NULL, &cleared));
	assert(cleared.count == 0 && cleared.entities == NULL);
	assert(!cleared_chunk.persisted_entities_nonempty);
	/* A NULL TE snapshot supplies no authority to revoke the retained scope. */
	assert(cleared_chunk.persisted_tile_entities_complete);
	free_loaded_chunk(&cleared_chunk);
	tile_entities_parse_free(&loaded_te);
	chunk_entities_free(&output);
	free_loaded_chunk(&loaded);
	free_input_chunk(&sc);
	region_archive_destroy(&ra);
	string_clear(level);
	remove(test_fixture_join(TMP_WORLD, "/region/r.0.0.mcr"));
	printf("test_region_entities: runtime entities + sheep color + TNT fuse round-trip\n");
	test_fixture_dir_cleanup(TMP_WORLD);
	return 0;
}
