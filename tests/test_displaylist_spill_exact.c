/*
	SEASONAL-FANCY-OOM (0.1.2): a list that overflows the per-build scratch
	arena must end exact-size, like every packed list.

	Real Wii, r5forest, December + fancy leaves (rows r5_ab_dec_fancy,
	r5_ab_dec_fancy2): every raw oak leaf face is emitted twice, alternately
	into the untinted and the tinted list of its bucket, so neither list can
	grow in place in the 768 KiB scratch and the build overflows it (dlbo 0 ->
	159). An overflowed list falls back to its own carve allocation and was
	finalized at its GROW capacity: the pack step skips it and compaction is
	off, so the unused tail stayed allocated -- dls 0 -> 1,337,152 B, carve
	free 3,482 KiB (June) -> 1 KiB at world install, and the next strict-MEM2
	light-queue reservation was refused, which stops the world.

	Compiles the REAL source/platform/wii/displaylist.c on the host over a
	malloc-backed mem2 model (as tests/test_displaylist_pack_cap.c does) whose
	mem2_shrink releases the tail in place (the allocation's size becomes the
	requested one), and proves:

	  1. the alternating two-list generation really overflows the scratch
	     (the precondition: overflow counted, lists carve-resident);
	  2. after finalize every overflowed list's allocation is exactly its
	     GX stream rounded to the cache line (RED before the fix: the grow
	     capacity), and the resident slack counter (heartbeat dls) adds 0;
	  3. the GX stream bytes [0, call_len) and l->index are byte-identical
	     to the legacy per-list carve build of the same geometry (placement
	     only);
	  4. a refused shrink keeps the complete original list (the unchanged
	     fallback), still byte-identical;
	  5. every allocation is freed exactly once with its current size;
	  6. a list built outside block mode keeps its capacity as before
	     (compaction stays off by default);
	  7. interleaving ALONE overflows: a generation whose finished streams
	     (336 KB) fit the scratch more than twice still overflows when its
	     two lists grow in turn, and does not when they are emitted one
	     after the other (the control);
	  8. a block-mode list built with scratch allowed but no scratch window
	     open is carve-resident too and ends exact-size (the same rule).

	The model records requested sizes only: it proves the size contract of
	finalize (what is asked of mem2_shrink and later of mem2_free_sized), not
	heap overhead, canaries or fragmentation. The real tail release is
	exercised by tests/support/displaylist_finalize_wii.c
	(test_displaylist_vertex_equiv); fragmentation is a Wii measurement.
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
/* Tail release in place: same address, the allocation is now n bytes. */
static bool s_shrink_refuse;
static unsigned s_shrinks;
void* mem2_shrink(void* p, size_t old, size_t n) {
	if(s_shrink_refuse) return NULL;
	for(unsigned i = 0; i < MODEL_MAX; i++)
		if(s_live[i].p == p) {
			assert(s_live[i].n == old && n <= old && "shrink of the current size");
			s_live_bytes -= old - n;
			s_live[i].n = n;
			s_shrinks++;
			return p;
		}
	assert(!"shrink of an unknown pointer");
	return NULL;
}

#include "support/gx_finalize/wii_names.h"
#include "../source/platform/wii/displaylist.c"
carve_callback mem2_carve_observe;

#define CLL 32

static void quad(struct displaylist* l, bool tinted, unsigned q, unsigned seed) {
	for(unsigned v = 0; v < 4; v++) {
		unsigned r = ((q * 4 + v) * 2654435761u + seed);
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

/* The December leaf shape: per face one untinted quad (the baked cell under
 * the lights), then the tinted face -- two lists growing in turn. 12,000
 * faces: 432 KB + 576 KB of finished stream, over the 768 KiB scratch. */
#define FACES 12000u
static void emit_n(struct displaylist* under, struct displaylist* face,
				   unsigned faces, bool in_turn) {
	if(in_turn) {
		for(unsigned q = 0; q < faces; q++) {
			quad(under, false, q, 11);
			quad(face, true, q, 23);
		}
	} else {
		for(unsigned q = 0; q < faces; q++) quad(under, false, q, 11);
		for(unsigned q = 0; q < faces; q++) quad(face, true, q, 23);
	}
}
static void emit_pair(struct displaylist* under, struct displaylist* face) {
	emit_n(under, face, FACES, true);
}
static void init_pair(struct displaylist* l, bool scratch) {
	for(unsigned k = 0; k < 2; k++) {
		displaylist_init_presized(&l[k], 64, k ? 12 : 9, k != 0, 0);
		displaylist_set_tinted(&l[k], k != 0);
		if(scratch) displaylist_allow_scratch(&l[k]);
	}
}
static size_t model_size(const void* p) {
	for(unsigned i = 0; i < MODEL_MAX; i++)
		if(s_live[i].p == p) return s_live[i].n;
	return 0;
}

static uint16_t s_fake_completed;
static uint16_t fake_read_completed(void) { return s_fake_completed; }
static void fake_seal(uint16_t token) { (void)token; }
static void fake_wait(uint32_t token) { s_fake_completed = (uint16_t)token; }
static bool fake_is_main(void) { return true; }

static int s_fail;
static void check(bool ok, const char* what) {
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	if(!ok) s_fail++;
}

/* 4,000 faces: 144 KB + 192 KB finished, less than half the scratch.
 * Returns the scratch overflows of one such generation. */
static unsigned small_generation(bool in_turn, size_t* tail_kept) {
	struct displaylist l[2];
	bool has[2] = {true, true};
	void* head = NULL;
	size_t head_bytes = 0;
	uint32_t over0, over1;
	displaylist_block_counters(NULL, &over0, NULL);
	displaylist_scratch_begin();
	init_pair(l, true);
	emit_n(&l[0], &l[1], 4000, in_turn);
	displaylist_block_counters(NULL, &over1, NULL);
	for(unsigned k = 0; k < 2; k++)
		displaylist_finalize(&l[k], (uint16_t)(4000 * 4));
	bool packed = displaylist_pack_block(l, has, 2, &head, &head_bytes);
	displaylist_scratch_end();
	assert(packed);
	(void)packed;
	*tail_kept = 0;
	for(unsigned k = 0; k < 2; k++)
		if(!l[k].block_owned)
			*tail_kept += model_size(l[k].data)
				- (l[k].index + CLL - 1) / CLL * CLL;
	for(unsigned k = 0; k < 2; k++)
		displaylist_destroy(&l[k]);
	if(head) displaylist_block_free(head, head_bytes);
	return over1 - over0;
}

/* One overflowing generation; returns the number of carve-resident lists. */
static unsigned run(bool refuse_shrink, const struct displaylist* ref) {
	struct displaylist l[2];
	bool has[2] = {true, true};
	void* head = NULL;
	size_t head_bytes = 0;
	uint32_t over0, over1, lists, slack0, slack, pad;
	s_shrink_refuse = refuse_shrink;
	displaylist_storage_stats(&lists, &slack0, &pad);
	displaylist_block_counters(NULL, &over0, NULL);
	displaylist_scratch_begin();
	init_pair(l, true);
	emit_pair(&l[0], &l[1]);
	displaylist_block_counters(NULL, &over1, NULL);
	unsigned carve = 0;
	for(unsigned k = 0; k < 2; k++) {
		assert(l[k].data && !l[k].truncated);
		carve += !dl_in_scratch(l[k].data);
	}
	printf("  scratch overflows %u, lists that left the scratch %u of 2\n",
		   (unsigned)(over1 - over0), carve);
	check(over1 > over0 && carve >= 1,
		  "the alternating two-list generation overflows the 768 KiB scratch");
	for(unsigned k = 0; k < 2; k++)
		displaylist_finalize(&l[k], (uint16_t)(FACES * 4));
	bool packed = displaylist_pack_block(l, has, 2, &head, &head_bytes);
	displaylist_scratch_end();
	assert(packed);
	(void)packed;
	displaylist_storage_stats(&lists, &slack, &pad);
	slack -= slack0; /* the reference lists' own slack is not under test */
	bool exact = true, same = true;
	size_t wasted = 0;
	for(unsigned k = 0; k < 2; k++) {
		size_t call_len = (l[k].index + CLL - 1) / CLL * CLL;
		same = same && l[k].index == ref[k].index
			&& !memcmp(l[k].data, ref[k].data, call_len);
		if(l[k].block_owned) continue; /* packed from the scratch: exact */
		size_t alloc = model_size(l[k].data);
		printf("  overflowed list %u: stream %zu B, allocation %zu B, length %zu B\n",
			   k, call_len, alloc, l[k].length);
		wasted += alloc - call_len;
		exact = exact && alloc == call_len && l[k].length == call_len;
	}
	printf("  resident slack counter (heartbeat dls) +%u B, tail bytes kept %zu B\n",
		   (unsigned)slack, wasted);
	if(refuse_shrink)
		check(!exact && slack > 0, "a refused shrink keeps the complete original "
								   "list (capacity retained, counted as slack)");
	else
		check(exact && slack == 0, "every overflowed list is exactly its GX "
								   "stream; no capacity slack stays allocated");
	check(same, "GX stream bytes and index identical to the legacy per-list "
				"build (placement only)");
	for(unsigned k = 0; k < 2; k++)
		displaylist_destroy(&l[k]);
	if(head) displaylist_block_free(head, head_bytes);
	s_shrink_refuse = false;
	return carve;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	static const struct displaylist_gpu_hooks fake = {
		fake_read_completed, fake_seal, fake_wait, fake_is_main};
	displaylist_gpu_configure(&fake, 0);
	model_reset();
	/* reference: the legacy per-list carve path (block mode off) */
	struct displaylist ref[2];
	displaylist_set_block_mode(false);
	init_pair(ref, false);
	emit_pair(&ref[0], &ref[1]);
	for(unsigned k = 0; k < 2; k++)
		displaylist_finalize(&ref[k], (uint16_t)(FACES * 4));
	displaylist_set_block_mode(true);
	const size_t ref_bytes = s_live_bytes;
	uint32_t lists, ref_slack, pad;
	displaylist_storage_stats(&lists, &ref_slack, &pad);
	puts("case legacy_untouched");
	check(lists == 2 && ref_slack > 0 && s_shrinks == 0,
		  "a list outside block mode keeps its grow capacity as before "
		  "(compaction stays off by default)");

	puts("case overflow_exact");
	unsigned carve = run(false, ref);
	check(carve && s_shrinks == carve, "one in-place tail release per overflowed list");
	check(s_live_bytes == ref_bytes && displaylist_block_bad_free_count() == 0,
		  "every allocation of the generation freed exactly once");
	puts("case shrink_refused");
	(void)run(true, ref);
	check(s_live_bytes == ref_bytes && displaylist_block_bad_free_count() == 0,
		  "refused shrink: every allocation freed exactly once");
	puts("case interleaving_alone");
	size_t tail_seq, tail_turn;
	const unsigned over_seq = small_generation(false, &tail_seq);
	const unsigned over_turn = small_generation(true, &tail_turn);
	printf("  336 KB generation: one list after the other %u overflows, in "
		   "turn %u overflows, tail kept %zu B\n", over_seq, over_turn, tail_turn);
	check(over_seq == 0 && tail_seq == 0,
		  "control: emitted one list after the other, the generation stays "
		  "in the scratch");
	check(over_turn > 0, "the same generation emitted in turn overflows the "
						 "scratch (dead grow copies)");
	check(tail_turn == 0, "and its overflowed lists end exact-size");
	check(s_live_bytes == ref_bytes, "small generations: every allocation freed");
	puts("case no_scratch_window");
	{
		struct displaylist l[2];
		init_pair(l, true); /* scratch allowed, no window open */
		emit_n(&l[0], &l[1], 500, true);
		size_t kept = 0;
		for(unsigned k = 0; k < 2; k++) {
			assert(!dl_in_scratch(l[k].data));
			displaylist_finalize(&l[k], (uint16_t)(500 * 4));
			kept += model_size(l[k].data) - (l[k].index + CLL - 1) / CLL * CLL;
		}
		check(kept == 0, "a block-mode list built outside a scratch window "
						 "ends exact-size too");
		for(unsigned k = 0; k < 2; k++)
			displaylist_destroy(&l[k]);
	}
	for(unsigned k = 0; k < 2; k++)
		displaylist_destroy(&ref[k]);
	check(s_live_bytes == 0, "nothing left allocated");
	if(s_fail) {
		printf("test_displaylist_spill_exact: %d FAIL\n", s_fail);
		return 1;
	}
	puts("test_displaylist_spill_exact: PASS");
	return 0;
}
