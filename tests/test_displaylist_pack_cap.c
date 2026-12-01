/*
	PACKCAP (merge/FABLE-SP8FIX.md section 2, row SP8-REGRESS-B7): T1
	placement-only proof for displaylist_pack_block's 32 KiB block cap.

	Compiles the REAL source/platform/wii/displaylist.c on the host over a
	malloc-backed mem2 model (as tests/test_displaylist_block_equiv.c does) and
	proves:

	  1. A generation over the cap packs into SEVERAL blocks (RED before the
	     fix: one block of the whole generation). Lists keep their order; each
	     block holds a run of consecutive lists; every block is <= the cap in
	     stream bytes unless it holds exactly ONE list (an oversized list gets
	     its own block); one carve allocation per block.
	  2. Per list, the packed GX stream bytes [0, length), l->length and
	     l->index equal the finished scratch list before packing -- i.e. what
	     the uncapped single pack copied verbatim -- and equal the legacy
	     per-list carve path byte for byte.
	  3. Every block is freed exactly once whichever side lets go last (owner
	     first or lists first); the chain accessor counts every block.
	  4. A failure of ANY piece k frees pieces 0..k-1 exactly once, moves no
	     list, creates no ownership record, and leaves the lists destroyable
	     exactly as a failed single pack does (pack_fail counted once).
	  5. Each block retires after the GPU fence of ITS OWN member lists: a
	     never-submitted block is freed at once, a submitted one only after
	     its token completes.
*/
#ifdef PLATFORM_PC
#undef PLATFORM_PC
#endif
#define PLATFORM_WII
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- host model of the carve allocator ---- */
static unsigned s_allocs, s_frees, s_fail_at;
static size_t s_live_bytes;
#define MODEL_MAX 4096
static struct { void* p; size_t n; unsigned frees; } s_live[MODEL_MAX];

static void model_reset(void) {
	s_allocs = s_frees = 0;
	s_fail_at = 0;
	s_live_bytes = 0;
	memset(s_live, 0, sizeof s_live);
}
static void model_note(void* p, size_t n) {
	for(unsigned i = 0; i < MODEL_MAX; i++)
		if(!s_live[i].p) { s_live[i].p = p; s_live[i].n = n; s_live_bytes += n; return; }
	assert(!"model full");
}
static void model_forget(void* p, size_t n) {
	for(unsigned i = 0; i < MODEL_MAX; i++)
		if(s_live[i].p == p) {
			assert(s_live[i].n == n && "free size must match the allocation");
			s_live[i].p = NULL;
			s_live_bytes -= n;
			return;
		}
	assert(!"free of an unknown pointer (double free or scratch pointer)");
}
static bool model_is_live(const void* p) {
	for(unsigned i = 0; i < MODEL_MAX; i++)
		if(s_live[i].p == p) return true;
	return false;
}
void* mem2_alloc(size_t n) {
	/* s_fail_at = N fails the N-th allocation after reset (1-based). */
	if(s_fail_at && s_allocs + 1 == s_fail_at)
		return NULL;
	s_allocs++;
	void* p = NULL;
#ifdef _WIN32
	p = _aligned_malloc(n, 32);
#else
	if(posix_memalign(&p, 32, n)) p = NULL;
#endif
	assert(p);
	model_note(p, n);
	return p;
}
void mem2_free_sized(void* p, size_t n) {
	if(!p) return;
	s_frees++;
	model_forget(p, n);
#ifdef _WIN32
	_aligned_free(p);
#else
	free(p);
#endif
}
void* mem2_realloc(void* p, size_t old, size_t n) {
	void* q = mem2_alloc(n);
	if(!q) return NULL;
	memcpy(q, p, old < n ? old : n);
	mem2_free_sized(p, old);
	return q;
}
void* mem2_shrink(void* p, size_t old, size_t n) { (void)p; (void)old; (void)n; return NULL; }

#include "support/gx_finalize/wii_names.h"
#include "../source/platform/wii/displaylist.c"
carve_callback mem2_carve_observe;

#define CLL 32
#ifdef DISPLAYLIST_BLOCK_CAP_BYTES
#define CAP ((size_t)DISPLAYLIST_BLOCK_CAP_BYTES)
#else
#define CAP ((size_t)32768) /* RED build: the tree has no cap yet */
#endif

static void emit(struct displaylist* l, unsigned count, bool tinted, unsigned seed) {
	for(unsigned q = 0; q < count * 4; q++) {
		unsigned r = (q * 2654435761u + seed);
		int16_t x = (int16_t)(r & 0x7fff), y = (int16_t)((r >> 3) & 0x7fff),
				z = (int16_t)((r >> 7) & 0x7fff);
		uint8_t light = (uint8_t)(r >> 11), s = (uint8_t)(r >> 13), t = (uint8_t)(r >> 17);
		if(tinted) {
			displaylist_pos(l, x, y, z);
			displaylist_color(l, light);
			displaylist_texcoord(l, s, t);
		} else {
			displaylist_vertex(l, x, y, z, light, s, t);
		}
	}
}

#define NLISTS 26
struct kind { unsigned quads; bool tinted; };
/* ~96 KB generation: the shape of test_displaylist_block_equiv's kinds. */
static const struct kind gen_kinds[12] = {
	{1, false}, {1, true}, {13, false}, {13, true}, {200, false}, {200, true},
	{300, false}, {300, true}, {50, false}, {50, true}, {0, false}, {0, true},
};
static struct kind kind_of(unsigned k, bool oversized) {
	/* Oversized variant: list 9 is ~144 KB (> cap) between small lists. */
	if(oversized && k == 9) return (struct kind){3000, true};
	return gen_kinds[k % 12];
}

static uint8_t* s_snap[NLISTS];
static size_t s_snap_len[NLISTS], s_snap_index[NLISTS];

static void build(struct displaylist* lists, bool* has, unsigned seed, bool oversized) {
	displaylist_scratch_begin();
	for(unsigned k = 0; k < NLISTS; k++) {
		struct kind kd = kind_of(k, oversized);
		displaylist_init_presized(&lists[k], 64, kd.tinted ? 12 : 9, kd.tinted, 0);
		displaylist_set_tinted(&lists[k], kd.tinted);
		displaylist_allow_scratch(&lists[k]);
		emit(&lists[k], kd.quads, kd.tinted, seed + k);
		has[k] = kd.quads > 0 && lists[k].data && !lists[k].truncated;
		if(has[k]) displaylist_finalize(&lists[k], (uint16_t)(kd.quads * 4));
		else displaylist_destroy(&lists[k]);
	}
	/* Snapshot of each finished list = the bytes the uncapped single pack
	 * memcpy'd verbatim into its one block. */
	for(unsigned k = 0; k < NLISTS; k++) {
		free(s_snap[k]);
		s_snap[k] = NULL;
		s_snap_len[k] = s_snap_index[k] = 0;
		if(!has[k]) continue;
		assert(dl_in_scratch(lists[k].data));
		s_snap_len[k] = lists[k].length;
		s_snap_index[k] = lists[k].index;
		s_snap[k] = malloc(lists[k].length);
		memcpy(s_snap[k], lists[k].data, lists[k].length);
	}
}

/* Greedy expectation from the brief: consecutive lists, a block closes when
 * the next list would push it over the cap; a lone oversized list is fine. */
static unsigned expected_blocks(const bool* has) {
	unsigned blocks = 0;
	size_t cur = 0;
	for(unsigned k = 0; k < NLISTS; k++) {
		if(!has[k]) continue;
		if(!cur || cur + s_snap_len[k] > CAP) { blocks++; cur = 0; }
		cur += s_snap_len[k];
	}
	return blocks;
}

/* Find the model allocation containing p (its block). */
static void* block_of(const void* p, size_t* n) {
	for(unsigned i = 0; i < MODEL_MAX; i++) {
		const uint8_t* b = s_live[i].p;
		if(b && (const uint8_t*)p >= b && (const uint8_t*)p < b + s_live[i].n) {
			*n = s_live[i].n;
			return s_live[i].p;
		}
	}
	return NULL;
}

/* Checks 1 + 2 on a packed generation; returns the number of blocks. */
static unsigned check_packed(struct displaylist* lists, const bool* has,
							 void* head, size_t head_bytes, const char* what) {
	unsigned blocks = 0, members = 0;
	void* cur_block = NULL;
	size_t cur_stream = 0, sum_stream = 0;
	uint8_t* prev_end = NULL;
	for(unsigned k = 0; k < NLISTS; k++) {
		if(!has[k]) continue;
		struct displaylist* l = &lists[k];
		/* 2: byte identity, length, index (GX call length = length). */
		assert(l->block_owned && l->backing && "every packed list is block-owned");
		assert(l->length == s_snap_len[k] && l->index == s_snap_index[k]);
		assert(!memcmp(l->data, s_snap[k], l->length)
			   && "capped pack copies each list's stream bytes verbatim");
		assert(((uintptr_t)l->data % CLL) == 0);
		size_t alloc = 0;
		void* blk = block_of(l->data, &alloc);
		assert(blk && "a packed list lives inside a carve allocation");
		if(blk != cur_block) {
			/* close the previous block: cap rule */
			if(cur_block)
				assert(cur_stream <= CAP || members == 1);
			assert((uint8_t*)l->data == (uint8_t*)blk
				   && "each block starts with its first member list");
			if(!cur_block)
				assert(blk == head && "the owner holds the FIRST block");
			cur_block = blk;
			cur_stream = 0;
			members = 0;
			blocks++;
		} else {
			assert((uint8_t*)l->data == prev_end
				   && "members are consecutive, in list order");
		}
		prev_end = (uint8_t*)l->data + l->length;
		cur_stream += l->length;
		sum_stream += l->length;
		members++;
	}
	assert(cur_stream <= CAP || members == 1);
	assert(s_allocs == blocks && "one carve allocation per block, no other");
	printf("     %s: %u lists, %zu stream B -> %u blocks (expected %u), head %zu B\n",
		   what, (unsigned)NLISTS, sum_stream, blocks, expected_blocks(has), head_bytes);
	assert(blocks == expected_blocks(has));
	assert(blocks > 1 && "a generation over the cap must not be ONE block");
#ifdef DISPLAYLIST_BLOCK_CAP_BYTES
	assert(displaylist_block_chain_allocation_bytes(head, head_bytes) == s_live_bytes
		   && "the chain accessor counts every block's full allocation");
	assert(displaylist_block_allocation_bytes(head_bytes) < s_live_bytes);
#endif
	return blocks;
}

static uint16_t s_fake_completed;
static uint16_t fake_read_completed(void) { return s_fake_completed; }
static void fake_seal(uint16_t token) { (void)token; }
static void fake_wait(uint32_t token) { s_fake_completed = (uint16_t)token; }
static bool fake_is_main(void) { return true; }

static void pack_ok(struct displaylist* lists, bool* has, void** head, size_t* head_bytes) {
	bool ok = displaylist_pack_block(lists, has, NLISTS, head, head_bytes);
	assert(ok && *head);
	displaylist_scratch_end();
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	struct displaylist lists[NLISTS];
	bool has[NLISTS];
	void* head = NULL;
	size_t head_bytes = 0;
	static const struct displaylist_gpu_hooks fake = {
		fake_read_completed, fake_seal, fake_wait, fake_is_main};
	displaylist_gpu_configure(&fake, 0);
	displaylist_set_block_mode(true);

	/* ---- 1 + 2 + 3a: ~96 KB generation, owner released FIRST ---- */
	model_reset();
	build(lists, has, 7, false);
	assert(s_allocs == 0 && "emission stays in the scratch");
	pack_ok(lists, has, &head, &head_bytes);
	unsigned blocks = check_packed(lists, has, head, head_bytes, "96 KB generation");
	/* 2b: equal to the legacy per-list carve path, byte for byte. */
	displaylist_set_block_mode(false);
	for(unsigned k = 0; k < NLISTS; k++) {
		if(!has[k]) continue;
		struct kind kd = kind_of(k, false);
		struct displaylist ref;
		displaylist_init_presized(&ref, 64, kd.tinted ? 12 : 9, kd.tinted, 0);
		displaylist_set_tinted(&ref, kd.tinted);
		emit(&ref, kd.quads, kd.tinted, 7 + k);
		displaylist_finalize(&ref, (uint16_t)(kd.quads * 4));
		size_t cl = (ref.index + CLL - 1) / CLL * CLL;
		assert(cl == lists[k].length && !memcmp(ref.data, lists[k].data, cl));
		displaylist_destroy(&ref);
	}
	displaylist_set_block_mode(true);
	unsigned frees0 = s_frees;
	displaylist_block_free(head, head_bytes);
	assert(s_frees == frees0 && "lists still hold every block: nothing freed yet");
	assert(displaylist_block_bad_free_count() == 0);
	/* Repeated owner release while members still live (memory still valid,
	 * as test_displaylist_retirement does for one block): rejected. */
	displaylist_block_free(head, head_bytes);
	assert(s_frees == frees0 && displaylist_block_bad_free_count() == 1
		   && "a repeated owner free is rejected, never a double free");
	for(unsigned k = 0; k < NLISTS; k++)
		if(has[k]) displaylist_destroy(&lists[k]);
	assert(s_frees == frees0 + blocks && s_live_bytes == 0
		   && "every block freed exactly once at its last member's destroy");
	printf("PASS 1/2/3a: %u blocks <= cap, bytes/length/index identical, owner-first release frees each block once, repeated owner free rejected\n",
		   blocks);

	/* ---- 3b: lists destroyed FIRST, then the owner frees the chain ---- */
	model_reset();
	build(lists, has, 11, false);
	pack_ok(lists, has, &head, &head_bytes);
	blocks = check_packed(lists, has, head, head_bytes, "lists-first");
	for(unsigned k = 0; k < NLISTS; k++)
		if(has[k]) displaylist_destroy(&lists[k]);
	assert(s_frees == 0 && "destroy of block-owned lists frees nothing");
	displaylist_block_free(head, head_bytes);
	assert(s_frees == blocks && s_live_bytes == 0
		   && displaylist_block_bad_free_count() == 1);
	printf("PASS 3b: lists-first release, every block freed once by the owner's chain walk\n");

	/* ---- 1c: a single oversized list gets its own block ---- */
	model_reset();
	build(lists, has, 21, true);
	pack_ok(lists, has, &head, &head_bytes);
	assert(s_snap_len[9] > CAP);
	blocks = check_packed(lists, has, head, head_bytes, "oversized list");
	{
		size_t n9 = 0, n8 = 0, n10 = 0;
		void* b9 = block_of(lists[9].data, &n9);
		assert(b9 == lists[9].data && block_of(lists[8].data, &n8) != b9
			   && (!has[10] || block_of(lists[10].data, &n10) != b9)
			   && "the oversized list is alone in its block");
	}
	displaylist_block_free(head, head_bytes);
	for(unsigned k = 0; k < NLISTS; k++)
		if(has[k]) displaylist_destroy(&lists[k]);
	assert(s_frees == blocks && s_live_bytes == 0);
	printf("PASS 1c: oversized list alone in its block, %u blocks, no leak\n", blocks);

	/* ---- 4: piece k fails -> pieces 0..k-1 freed once, lists untouched ---- */
	model_reset();
	build(lists, has, 7, false);
	unsigned pieces = expected_blocks(has);
	displaylist_scratch_end();
	for(unsigned k = 0; k < NLISTS; k++) {
		free(s_snap[k]);
		s_snap[k] = NULL;
		if(has[k]) displaylist_destroy(&lists[k]);
	}
	for(unsigned fail = 1; fail <= pieces; fail++) {
		model_reset();
		build(lists, has, 7, false);
		uint32_t pf0 = 0, pf1 = 0;
		displaylist_block_counters(NULL, NULL, &pf0);
		uint32_t backings0 = s_backing_count;
		s_fail_at = fail;
		void* blk = (void*)1;
		size_t blk_bytes = 1;
		bool ok = displaylist_pack_block(lists, has, NLISTS, &blk, &blk_bytes);
		assert(!ok && !blk && blk_bytes == 0);
		assert(s_allocs == fail - 1 && s_frees == fail - 1 && s_live_bytes == 0
			   && "pieces 0..k-1 freed exactly once");
		assert(s_backing_count == backings0 && "no ownership record survives");
		displaylist_block_counters(NULL, NULL, &pf1);
		assert(pf1 == pf0 + 1 && "one pack failure counted");
		for(unsigned k = 0; k < NLISTS; k++) {
			if(!has[k]) continue;
			assert(dl_in_scratch(lists[k].data) && !lists[k].block_owned
				   && !lists[k].backing && "the lists did not move");
			assert(!memcmp(lists[k].data, s_snap[k], s_snap_len[k]));
			displaylist_destroy(&lists[k]);
		}
		displaylist_scratch_end();
		assert(s_frees == fail - 1 && s_live_bytes == 0
			   && "destroying the unmoved lists frees no carve memory");
		printf("PASS 4.%u: piece %u of %u failed, %u earlier piece(s) freed once, lists destroyable\n",
			   fail, fail - 1, pieces, fail - 1);
	}

	/* ---- 5: each block retires after ITS OWN members' GPU fence ---- */
	model_reset();
	build(lists, has, 7, false);
	pack_ok(lists, has, &head, &head_bytes);
	blocks = check_packed(lists, has, head, head_bytes, "fence");
	{
		unsigned k1 = NLISTS;
		for(unsigned k = 0; k < NLISTS && k1 == NLISTS; k++) {
			size_t n = 0;
			if(has[k] && block_of(lists[k].data, &n) != head) k1 = k;
		}
		assert(k1 < NLISTS);
		size_t n1 = 0;
		void* b1 = block_of(lists[k1].data, &n1);
		dl_submit(&lists[k1]); /* draw ONE member of block 1 only */
		uint32_t token = displaylist_gpu_seal();
		for(unsigned k = 0; k < NLISTS; k++)
			if(has[k]) displaylist_destroy(&lists[k]);
		displaylist_block_free(head, head_bytes);
		assert(s_frees == blocks - 1 && model_is_live(b1) && !model_is_live(head)
			   && "only the block with an in-flight member waits for the GPU");
		displaylist_gpu_reap();
		assert(model_is_live(b1) && "token not complete: block 1 still held");
		s_fake_completed = (uint16_t)token;
		displaylist_gpu_reap();
		assert(!model_is_live(b1) && s_frees == blocks && s_live_bytes == 0
			   && "block 1 freed once its own fence completed");
	}
	printf("PASS 5: per-block GPU fence (unsubmitted blocks freed at once, the submitted one after its token)\n");
	for(unsigned k = 0; k < NLISTS; k++) free(s_snap[k]);
	printf("test_displaylist_pack_cap: PASS\n");
	return 0;
}
