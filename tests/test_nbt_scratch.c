/* NBTSCRATCH: chunk bytes and parser heap traffic. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cNBT/nbt.h"
#define BLOCKS_LEN 32768
#define NIB_LEN 16384
#define HM_LEN 256
static char* dup_name(const char* s) {
	size_t n = strlen(s) + 1;
	char* r = malloc(n);
	assert(r);
	memcpy(r, s, n);
	return r;
}

static nbt_node* make_byte_array(const char* name, size_t len, uint8_t seed) {
	nbt_node* n = calloc(1, sizeof(*n));
	assert(n);
	n->type = TAG_BYTE_ARRAY;
	n->name = dup_name(name);
	assert(n->name);
	n->payload.tag_byte_array.length = (int32_t)len;
	n->payload.tag_byte_array.data = malloc(len);
	assert(n->payload.tag_byte_array.data);
	for(size_t i = 0; i < len; i++)
		n->payload.tag_byte_array.data[i] = (uint8_t)(i * 7 + 3 + seed);
	return n;
}

// Builds a fresh chunk-shaped compound tree (caller owns; free with nbt_free).
static nbt_node* build_chunk_shaped_tree(void) {
	struct nbt_list* level_sentinel = malloc(sizeof(*level_sentinel));
	struct nbt_list* root_sentinel = malloc(sizeof(*root_sentinel));
	assert(level_sentinel && root_sentinel);
	level_sentinel->data = NULL;
	root_sentinel->data = NULL;
	INIT_LIST_HEAD(&level_sentinel->entry);
	INIT_LIST_HEAD(&root_sentinel->entry);

	struct {
		const char* name;
		size_t len;
		uint8_t seed;
	} fields[] = {
		{"Blocks", BLOCKS_LEN, 1},
		{"Data", NIB_LEN, 2},
		{"SkyLight", NIB_LEN, 3},
		{"BlockLight", NIB_LEN, 4},
		{"HeightMap", HM_LEN, 5},
	};
	for(size_t k = 0; k < sizeof(fields) / sizeof(*fields); k++) {
		struct nbt_list* entry = malloc(sizeof(*entry));
		assert(entry);
		entry->data = make_byte_array(fields[k].name, fields[k].len,
									  fields[k].seed);
		list_add_tail(&entry->entry, &level_sentinel->entry);
	}

	nbt_node* level = calloc(1, sizeof(*level));
	assert(level);
	level->type = TAG_COMPOUND;
	level->name = dup_name("Level");
	assert(level->name);
	level->payload.tag_compound = level_sentinel;

	struct nbt_list* root_entry = malloc(sizeof(*root_entry));
	assert(root_entry);
	root_entry->data = level;
	list_add_tail(&root_entry->entry, &root_sentinel->entry);

	nbt_node* root = calloc(1, sizeof(*root));
	assert(root);
	root->type = TAG_COMPOUND;
	root->name = dup_name("");
	assert(root->name);
	root->payload.tag_compound = root_sentinel;

	return root;
}


static void verify_dump(nbt_node* tree, const struct buffer* expected) {
    assert(tree);
    struct buffer dump = nbt_dump_binary(tree);
    assert(dump.data && dump.len == expected->len);
    assert(memcmp(dump.data, expected->data, dump.len) == 0);
    buffer_free(&dump);
}
int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    nbt_node* source = build_chunk_shaped_tree();
    struct buffer raw = nbt_dump_binary(source);
    assert(raw.data);
    nbt_free(source);
    bool disabled_red = argc == 2 && strcmp(argv[1], "--disabled-red") == 0;
    nbt_scratch_set_enabled(!disabled_red);
    nbt_scratch_stats_reset();
    struct nbt_scratch_stats stats;
    uint32_t before[2], after[2];
    nbt_mem1_parse_stats(before);
    for(int i = 0; i < 64; i++) {
        nbt_node* tree = nbt_parse(raw.data, raw.len);
        verify_dump(tree, &raw);
        nbt_free(tree);
        nbt_scratch_stats(&stats);
        assert(stats.live == 0);
    }
    nbt_mem1_parse_stats(after);
    printf("NBTSCRATCH 64 parses: parser heap bytes=%u; must exclude 64 x 81920 big-array bytes\n", after[1] - before[1]);
    assert(after[1] - before[1] < 64u * 81920u);
    nbt_scratch_stats(&stats);
    assert(stats.hits == 256 && stats.ineligible == 64);
    assert(stats.fallback_busy == 0 && stats.fallback_size == 0);
    assert(stats.live == 0 && stats.peak_live == 4);
    printf("64 parses: hits=%u busy=%u size=%u live=%u peak_live=%u ineligible=%u\n",
        stats.hits, stats.fallback_busy, stats.fallback_size, stats.live, stats.peak_live, stats.ineligible);

    /* Removing scratch must preserve every byte, and restore heap traffic. */
    nbt_scratch_set_enabled(false);
    nbt_scratch_stats_reset();
    nbt_mem1_parse_stats(before);
    nbt_node* heap = nbt_parse(raw.data, raw.len);
    nbt_mem1_parse_stats(after);
    verify_dump(heap, &raw);
    nbt_scratch_stats(&stats);
    assert(stats.hits == 0 && stats.live == 0);
    assert(after[1] - before[1] >= 81920);
    nbt_free(heap);
    nbt_scratch_set_enabled(true);

    /* A retained tree owns all slots; a second tree stays independent. */
    nbt_scratch_stats_reset();
    nbt_node* a = nbt_parse(raw.data, raw.len);
    nbt_node* b = nbt_parse(raw.data, raw.len);
    verify_dump(a, &raw);
    verify_dump(b, &raw);
    const char* names[] = {"Blocks", "Data", "SkyLight", "BlockLight"};
    for(unsigned i = 0; i < 4; i++) {
        nbt_node* aa = nbt_find_by_name(a, names[i]);
        nbt_node* bb = nbt_find_by_name(b, names[i]);
        assert(aa && bb);
        assert(nbt_scratch_owns(aa->payload.tag_byte_array.data));
        assert(!nbt_scratch_owns(bb->payload.tag_byte_array.data));
    }
    nbt_scratch_stats(&stats);
    assert(stats.hits == 4 && stats.fallback_busy == 4 && stats.live == 4);
    nbt_free(a);
    verify_dump(b, &raw);
    nbt_free(b);
    nbt_scratch_stats(&stats);
    assert(stats.live == 0);

    nbt_scratch_stats_reset();
    nbt_scratch_test_hold(0, true);
    a = nbt_parse(raw.data, raw.len);
    verify_dump(a, &raw);
    assert(!nbt_scratch_owns(nbt_find_by_name(a, "Blocks")->payload.tag_byte_array.data));
    nbt_scratch_stats(&stats);
    assert(stats.fallback_busy == 1 && stats.hits == 3 && stats.live == 4);
    nbt_free(a);
    nbt_scratch_test_hold(0, false);
    nbt_scratch_stats(&stats);
    assert(stats.live == 0);
    a = nbt_parse(raw.data, raw.len);
    verify_dump(a, &raw);
    nbt_free(a);
    nbt_scratch_stats(&stats);
    assert(stats.hits == 7 && stats.live == 0);

    /* Dump order is Blocks first. Truncate the next payload after Blocks. */
    nbt_scratch_stats_reset();
    size_t cut = 3 + 8 + 1 + 2 + strlen("Blocks") + 4 + BLOCKS_LEN + 1;
    errno = NBT_OK;
    assert(nbt_parse(raw.data, cut) == NULL);
    assert(errno != NBT_OK);
    nbt_scratch_stats(&stats);
    assert(stats.hits == 1 && stats.live == 0);

    /* Ineligible lengths never occupy a slot or count as a busy fallback. */
    nbt_scratch_stats_reset();
    for(unsigned i = 0; i < 2; i++) {
        nbt_node* odd = make_byte_array("odd", i == 0 ? 32769 : 16383, 7);
        struct buffer odd_raw = nbt_dump_binary(odd);
        nbt_free(odd);
        a = nbt_parse(odd_raw.data, odd_raw.len);
        verify_dump(a, &odd_raw);
        assert(!nbt_scratch_owns(a->payload.tag_byte_array.data));
        nbt_free(a);
        buffer_free(&odd_raw);
    }
    nbt_scratch_stats(&stats);
    assert(stats.ineligible == 2 && stats.hits == 0 && stats.live == 0);
    assert(stats.fallback_size == 0 && stats.fallback_busy == 0);

    /* Scratch releases are not MEM1 heap frees; range ownership excludes heap. */
    nbt_mem1_tree_diag_enable(true);
    uint32_t frees = nbt_mem1_tree_frees();
    unsigned char* slot = nbt_scratch_claim(32768);
    assert(slot && nbt_scratch_owns(slot) && nbt_scratch_owns(slot + 32767));
    assert(((uintptr_t)slot & 31u) == 0);
    assert(!nbt_scratch_owns(NULL));
    nbt_array_free(slot);
    assert(nbt_mem1_tree_frees() == frees);
    void* malloc_array = malloc(32);
    assert(malloc_array && !nbt_scratch_owns(malloc_array));
    nbt_array_free(malloc_array);
    assert(nbt_mem1_tree_frees() == frees + 1);
    nbt_mem1_tree_diag_enable(false);
    nbt_scratch_stats(&stats);
    assert(stats.live == 0);
    buffer_free(&raw);
    puts("NBTSCRATCH PASS: disabled equivalence, retained tree, busy slot, truncation, ineligible, heap accounting");
    return 0;
}
