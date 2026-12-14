/*
	T1 Wii GX_S8 integer-vertex compaction equivalence proof (Milestone 3).

	Compiles and drives the REAL source/platform/wii/displaylist.c on the host
	over a malloc-backed mem2 + GX sink (same pattern as test_displaylist_pack_cap)
	to prove end-to-end:
	  1. struct displaylist layout invariant: all 8 bitfield flags (including
	     `compact_pos`) pack into the single byte before `tint[3]`.
	  2. displaylist_pos_is_s8_exact accepts every integer coordinate in
	     [-128..127] and rejects sub-block fractional coordinates.
	  3. Real Wii displaylist_init -> displaylist_pos -> displaylist_finalize
	     on scratch-backed chunk-mesher lists:
	     - Untinted integer list emits opcode GX_QUADS | GX_VTXFMT5 (0x85),
	       shrinks l->index from 35 + 9*N to 35 + 6*N (-33.3% payload),
	       rounds l->length to 32 B cache line, fills leading 32 B and tail
	       [l->index, l->length) with GX_NOP (0x00), preserves every vertex
	       round-trip coordinate and light/UV byte-for-byte, and packs
	       cleanly through displaylist_pack_block().
	     - Tinted integer list emits opcode GX_QUADS | GX_VTXFMT6 (0x86),
	       shrinks l->index from 35 + 12*N to 35 + 9*N (-25.0% payload),
	       exact NOP padding and RGB/light/UV preservation.
	     - Any fractional vertex (slab 0.5, water 14/16, +-1/256) keeps
	       GX_QUADS | GX_VTXFMT0 (0x80) / GX_VTXFMT4 (0x84) untouched with
	       l->compact_pos == false and exact 9/12 B/vtx stream.
	     - Non-scratch (direct carve) lists keep GX_VTXFMT0/4 untouched.
*/
#ifdef PLATFORM_PC
#undef PLATFORM_PC
#endif
#define PLATFORM_WII
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned s_allocs, s_frees;
void* mem2_alloc(size_t n) {
	s_allocs++;
	void* p = NULL;
#ifdef _WIN32
	p = _aligned_malloc(n, 32);
#else
	if(posix_memalign(&p, 32, n))
		p = NULL;
#endif
	assert(p);
	return p;
}
void mem2_free_sized(void* p, size_t n) {
	(void)n;
	if(!p)
		return;
	s_frees++;
#ifdef _WIN32
	_aligned_free(p);
#else
	free(p);
#endif
}
void* mem2_realloc(void* p, size_t old, size_t n) {
	void* q = mem2_alloc(n);
	if(!q)
		return NULL;
	memcpy(q, p, old < n ? old : n);
	mem2_free_sized(p, old);
	return q;
}
void* mem2_shrink(void* p, size_t old, size_t n) {
	(void)p;
	(void)old;
	(void)n;
	return NULL;
}

#include "support/gx_finalize/wii_names.h"
#include "../source/platform/wii/displaylist.c"
carve_callback mem2_carve_observe;

struct ref_vtx {
	int16_t x, y, z;
	uint8_t light;
	uint8_t r, g, b;
	uint8_t s, t;
};

static uint16_t read_u16_host(const uint8_t* p) {
	uint16_t v;
	memcpy(&v, p, sizeof(v));
	return v;
}

static void emit_vtx(struct displaylist* l, const struct ref_vtx* v,
					 bool tinted, bool use_hot_vertex) {
	if(tinted) {
		l->tint[0] = v->r;
		l->tint[1] = v->g;
		l->tint[2] = v->b;
	}
	if(use_hot_vertex) {
		displaylist_vertex(l, v->x, v->y, v->z, v->light, v->s, v->t);
	} else {
		displaylist_pos(l, v->x, v->y, v->z);
		displaylist_color(l, v->light);
		displaylist_texcoord(l, v->s, v->t);
	}
}

static void check_nop_padding(const struct displaylist* l, bool exact_length) {
	const uint8_t* bytes = (const uint8_t*)l->data;
	const size_t call_len
		= (l->index + DISPLAYLIST_CLL - 1u) / DISPLAYLIST_CLL * DISPLAYLIST_CLL;
	assert((l->length % DISPLAYLIST_CLL) == 0);
	assert(l->index <= call_len && call_len <= l->length);
	if(exact_length)
		assert(l->length == call_len);
	for(size_t i = 0; i < DISPLAYLIST_CLL; i++)
		assert(bytes[i] == GX_NOP);
	for(size_t i = l->index; i < call_len; i++)
		assert(bytes[i] == GX_NOP);
}

static void check_struct_layout(void) {
	assert(offsetof(struct displaylist, tint)
		   == offsetof(struct displaylist, index) + sizeof(size_t) + 1);
	struct displaylist l;
	memset(&l, 0, sizeof(l));
	assert(!displaylist_is_compact_pos(&l));
	l.compact_pos = true;
	assert(displaylist_is_compact_pos(&l));
	assert(!displaylist_is_compact_pos(NULL));
	printf("PASS layout: 8 bitfields in 1 B (tint offset=%zu)\n",
		   offsetof(struct displaylist, tint));
}

static void check_predicate(void) {
	for(int i = -128; i <= 127; i++) {
		int16_t v = (int16_t)(i * 256);
		assert(displaylist_pos_is_s8_exact(v, 0, 0));
		assert(displaylist_pos_is_s8_exact(0, v, 0));
		assert(displaylist_pos_is_s8_exact(0, 0, v));
	}
	const int16_t frac[] = {1, -1, 128, 224, 480, -64, 64, 255, -255, 32767, -32767};
	for(size_t i = 0; i < sizeof(frac) / sizeof(frac[0]); i++) {
		assert(!displaylist_pos_is_s8_exact(frac[i], 0, 0));
		assert(!displaylist_pos_is_s8_exact(0, frac[i], 0));
		assert(!displaylist_pos_is_s8_exact(0, 0, frac[i]));
	}
	puts("PASS predicate: [-128..127] exact, all fractional cases rejected");
}

static void check_real_wii_compacted(bool tinted, uint16_t vtxcnt,
									 bool use_hot_vertex) {
	struct ref_vtx* ref = malloc(sizeof(*ref) * vtxcnt);
	assert(ref);
	for(uint16_t k = 0; k < vtxcnt; k++) {
		int8_t ix = (int8_t)((int)(k % 17u) - 8);
		int8_t iy = (int8_t)((int)((k * 3u) % 256u) - 128);
		int8_t iz = (int8_t)((int)((k * 5u) % 17u));
		ref[k].x = (int16_t)(ix * 256);
		ref[k].y = (int16_t)(iy * 256);
		ref[k].z = (int16_t)(iz * 256);
		ref[k].light = (uint8_t)((k * 19u) & 0xFFu);
		ref[k].r = (uint8_t)((k * 7u + 13u) & 0xFFu);
		ref[k].g = (uint8_t)((k * 11u + 29u) & 0xFFu);
		ref[k].b = (uint8_t)((k * 17u + 43u) & 0xFFu);
		ref[k].s = (uint8_t)((k * 23u) & 0xFFu);
		ref[k].t = (uint8_t)((k * 31u) & 0xFFu);
	}

	displaylist_set_block_mode(true);
	displaylist_scratch_begin();
	struct displaylist l;
	displaylist_init_presized(&l, vtxcnt, tinted ? 12u : 9u, tinted, 0);
	displaylist_set_tinted(&l, tinted);
	displaylist_allow_scratch(&l);
	for(uint16_t k = 0; k < vtxcnt; k++)
		emit_vtx(&l, &ref[k], tinted, use_hot_vertex);
	displaylist_finalize(&l, vtxcnt);

	const uint8_t* raw = (const uint8_t*)l.data;
	const uint8_t want_op = (uint8_t)(GX_QUADS | (tinted ? GX_VTXFMT6 : GX_VTXFMT5));
	const size_t dst_stride = tinted ? 9u : 6u;
	assert(l.finished);
	assert(l.compact_pos);
	assert(raw[DISPLAYLIST_CLL] == want_op);
	assert(read_u16_host(raw + DISPLAYLIST_CLL + 1) == vtxcnt);
	assert(l.index == DISPLAYLIST_CLL + 3u + (size_t)vtxcnt * dst_stride);
	check_nop_padding(&l, true);

	for(uint16_t k = 0; k < vtxcnt; k++) {
		const uint8_t* d = raw + DISPLAYLIST_CLL + 3u + (size_t)k * dst_stride;
		assert((int16_t)((int16_t)(int8_t)d[0] * 256) == ref[k].x);
		assert((int16_t)((int16_t)(int8_t)d[1] * 256) == ref[k].y);
		assert((int16_t)((int16_t)(int8_t)d[2] * 256) == ref[k].z);
		assert(d[3] == ref[k].light);
		if(tinted) {
			assert(d[4] == ref[k].r && d[5] == ref[k].g && d[6] == ref[k].b);
			assert(d[7] == ref[k].s && d[8] == ref[k].t);
		} else {
			assert(d[4] == ref[k].s && d[5] == ref[k].t);
		}
	}

	/* Pack through the real Wii displaylist_pack_block and verify GX_CallDispList
	 * sees the exact compacted opcode, length, and byte-identical stream. */
	const size_t pre_pack_len = l.length;
	const size_t pre_pack_idx = l.index;
	uint8_t* pre_pack_snap = malloc(pre_pack_len);
	assert(pre_pack_snap);
	memcpy(pre_pack_snap, raw, pre_pack_len);
	bool has = true;
	void* block = NULL;
	size_t block_bytes = 0;
	assert(displaylist_pack_block(&l, &has, 1, &block, &block_bytes));
	assert(block != NULL && block_bytes > 0);
	assert(l.data != raw);
	assert(l.length == pre_pack_len && l.index == pre_pack_idx);
	assert(memcmp(l.data, pre_pack_snap, pre_pack_len) == 0);
	check_nop_padding(&l, true);
	const uint8_t* packed = (const uint8_t*)l.data;
	assert(packed[DISPLAYLIST_CLL] == want_op);
	assert(read_u16_host(packed + DISPLAYLIST_CLL + 1) == vtxcnt);
	gx_call_ptr = NULL;
	gx_call_bytes = 0;
	displaylist_render(&l);
	/* displaylist_render skips the leading 32 B aligned NOP cache line so GX
	 * starts right at GX_QUADS | GX_VTXFMT5/6. */
	assert(gx_call_ptr == (const uint8_t*)l.data + DISPLAYLIST_CLL);
	assert(gx_call_bytes == l.length - DISPLAYLIST_CLL);
	assert(((const uint8_t*)gx_call_ptr)[0] == want_op);

	displaylist_destroy(&l);
	displaylist_block_free(block, block_bytes);
	displaylist_scratch_end();
	free(pre_pack_snap);
	free(ref);
	printf("PASS real Wii finalize+pack (%s, %u vtx): op=0x%02X len=%zu\n",
		   tinted ? "tinted" : "untinted", (unsigned)vtxcnt,
		   (unsigned)want_op, pre_pack_len);
}

static void check_real_wii_fractional_uncompacted(bool tinted,
												  bool use_hot_vertex,
												  int bad_vtx, int bad_axis) {
	struct ref_vtx ref[4] = {
		{0, 0, 0, 0xF0, 10, 20, 30, 1, 2},
		{256, 0, 0, 0xE0, 40, 50, 60, 3, 4},
		{256, 256, 256, 0xD0, 70, 80, 90, 5, 6},
		{0, 256, 256, 0xC0, 100, 110, 120, 7, 8},
	};
	if(bad_axis == 0)
		ref[bad_vtx].x = 128;
	else if(bad_axis == 1)
		ref[bad_vtx].y = 224;
	else
		ref[bad_vtx].z = -64;

	displaylist_set_block_mode(true);
	displaylist_scratch_begin();
	struct displaylist l;
	displaylist_init_presized(&l, 4u, tinted ? 12u : 9u, tinted, 0);
	displaylist_set_tinted(&l, tinted);
	displaylist_allow_scratch(&l);
	for(int k = 0; k < 4; k++)
		emit_vtx(&l, &ref[k], tinted, use_hot_vertex);
	displaylist_finalize(&l, 4);

	const uint8_t* raw = (const uint8_t*)l.data;
	const uint8_t want_op = (uint8_t)(GX_QUADS | (tinted ? GX_VTXFMT4 : GX_VTXFMT0));
	const size_t stride = tinted ? 12u : 9u;
	assert(l.finished);
	assert(!l.compact_pos);
	assert(raw[DISPLAYLIST_CLL] == want_op);
	assert(read_u16_host(raw + DISPLAYLIST_CLL + 1) == 4);
	assert(l.index == DISPLAYLIST_CLL + 3u + 4u * stride);
	check_nop_padding(&l, true);

	/* Verify every uncompacted vertex payload byte-for-byte matches ref[0..3]. */
	for(int k = 0; k < 4; k++) {
		const uint8_t* d = raw + DISPLAYLIST_CLL + 3u + (size_t)k * stride;
		assert((int16_t)read_u16_host(d + 0) == ref[k].x);
		assert((int16_t)read_u16_host(d + 2) == ref[k].y);
		assert((int16_t)read_u16_host(d + 4) == ref[k].z);
		assert(d[6] == ref[k].light);
		if(tinted) {
			assert(d[7] == ref[k].r && d[8] == ref[k].g && d[9] == ref[k].b);
			assert(d[10] == ref[k].s && d[11] == ref[k].t);
		} else {
			assert(d[7] == ref[k].s && d[8] == ref[k].t);
		}
	}

	displaylist_destroy(&l);
	displaylist_scratch_end();
	printf("PASS real Wii fractional stays uncompacted (%s, %s, v%d/ax%d): op=0x%02X\n",
		   tinted ? "tinted" : "untinted", use_hot_vertex ? "vertex" : "pos",
		   bad_vtx, bad_axis, (unsigned)want_op);
}

static void check_direct_compactor_defensive_guards(void) {
	/* Direct coverage of displaylist_compact_s8_stream() defensive guards:
	 * NULL, vtxcnt==0, fractional rejection leaving buffer byte-identical,
	 * AND Wii displaylist_finalize() fallback (wii/displaylist.c:836-838) when
	 * l.compact_pos is forced true on a fractional stream. */
	uint8_t dummy[16] = {0};
	assert(displaylist_compact_s8_stream(NULL, 4, false) == 0);
	assert(displaylist_compact_s8_stream(dummy, 0, false) == 0);
	assert(displaylist_compact_s8_stream(dummy, 0, true) == 0);

	for(int t = 0; t < 2; t++) {
		bool tinted = (t != 0);
		struct ref_vtx ref[4] = {
			{0, 0, 0, 0xF0, 11, 22, 33, 1, 2},
			{256, 0, 0, 0xE0, 44, 55, 66, 3, 4},
			{256, 128, 256, 0xD0, 77, 88, 99, 5, 6}, /* fractional y=0.5 */
			{0, 256, 256, 0xC0, 12, 34, 56, 7, 8},
		};
		displaylist_set_block_mode(true);
		displaylist_scratch_begin();
		struct displaylist l;
		displaylist_init_presized(&l, 4u, tinted ? 12u : 9u, tinted, 0);
		displaylist_set_tinted(&l, tinted);
		displaylist_allow_scratch(&l);
		for(int k = 0; k < 4; k++)
			emit_vtx(&l, &ref[k], tinted, true);
		assert(!l.compact_pos);
		const size_t stride = tinted ? 12u : 9u;
		uint8_t snap[4 * 12];
		memcpy(snap, (const uint8_t*)l.data + DISPLAYLIST_CLL + 3u, 4u * stride);
		/* Direct stream rejection leaves bytes untouched */
		assert(displaylist_compact_s8_stream(
				   (uint8_t*)l.data + DISPLAYLIST_CLL + 3u, 4u, tinted)
			   == 0);
		assert(memcmp((const uint8_t*)l.data + DISPLAYLIST_CLL + 3u, snap,
					  4u * stride)
			   == 0);
		/* Force l.compact_pos=true to exercise finalize()'s defensive fallback */
		l.compact_pos = true;
		displaylist_finalize(&l, 4u);
		const uint8_t* raw = (const uint8_t*)l.data;
		assert(l.finished && !l.compact_pos);
		assert(raw[DISPLAYLIST_CLL]
			   == (uint8_t)(GX_QUADS | (tinted ? GX_VTXFMT4 : GX_VTXFMT0)));
		assert(l.index == DISPLAYLIST_CLL + 3u + 4u * stride);
		assert(memcmp(raw + DISPLAYLIST_CLL + 3u, snap, 4u * stride) == 0);
		check_nop_padding(&l, true);
		displaylist_destroy(&l);
		displaylist_scratch_end();
	}

	/* Exercise dl_grow_list + S8 compaction (presized for 2 vtx, emit 24 vtx). */
	displaylist_set_block_mode(true);
	displaylist_scratch_begin();
	struct displaylist lg;
	displaylist_init_presized(&lg, 2u, 9u, false, 0);
	displaylist_allow_scratch(&lg);
	for(uint16_t k = 0; k < 24; k++) {
		struct ref_vtx v = {(int16_t)((k % 16) * 256), (int16_t)(k * 256), 0,
							(uint8_t)(k * 7u), 0, 0, 0, (uint8_t)k, (uint8_t)(k + 1)};
		emit_vtx(&lg, &v, false, true);
	}
	displaylist_finalize(&lg, 24u);
	assert(lg.finished && lg.compact_pos);
	assert(((const uint8_t*)lg.data)[DISPLAYLIST_CLL] == (GX_QUADS | GX_VTXFMT5));
	assert(lg.index == DISPLAYLIST_CLL + 3u + 24u * 6u);
	check_nop_padding(&lg, true);
	displaylist_destroy(&lg);
	displaylist_scratch_end();
	puts("PASS direct compactor defensive guards + grow-then-compact");
}

static void check_real_wii_non_scratch_uncompacted(bool tinted) {
	/* Without displaylist_set_block_mode(true): direct carve list has scratch_ok=0
	 * and must stay on GX_VTXFMT0/4 even with integer coordinates. */
	displaylist_set_block_mode(false);
	struct ref_vtx ref[4] = {
		{0, 0, 0, 0xF0, 11, 22, 33, 1, 2},
		{256, 0, 0, 0xE0, 44, 55, 66, 3, 4},
		{256, 256, 0, 0xD0, 77, 88, 99, 5, 6},
		{0, 256, 0, 0xC0, 12, 34, 56, 7, 8},
	};
	struct displaylist l;
	displaylist_init(&l, 4u, tinted ? 12u : 9u);
	displaylist_set_tinted(&l, tinted);
	for(int k = 0; k < 4; k++)
		emit_vtx(&l, &ref[k], tinted, true);
	displaylist_finalize(&l, 4);

	const uint8_t* raw = (const uint8_t*)l.data;
	const uint8_t want_op = (uint8_t)(GX_QUADS | (tinted ? GX_VTXFMT4 : GX_VTXFMT0));
	const size_t stride = tinted ? 12u : 9u;
	assert(l.finished && !l.compact_pos);
	assert(raw[DISPLAYLIST_CLL] == want_op);
	assert(l.index == DISPLAYLIST_CLL + 3u + 4u * stride);
	check_nop_padding(&l, false);
	displaylist_destroy(&l);
	printf("PASS real Wii non-scratch stays uncompacted (%s, op=0x%02X)\n",
		   tinted ? "tinted" : "untinted", (unsigned)want_op);
}

int main(void) {
	check_struct_layout();
	check_predicate();
	/* k=0 overlap edge (vtxcnt == 1) + quad + multi-quad on BOTH pos() and vertex() */
	check_real_wii_compacted(false, 1, false);
	check_real_wii_compacted(true, 1, false);
	check_real_wii_compacted(false, 4, false);
	check_real_wii_compacted(true, 4, true);
	check_real_wii_compacted(false, 128, true);
	check_real_wii_compacted(true, 128, true);
	/* Multi-axis / multi-vertex fractional rejection on both pos() and vertex() */
	check_real_wii_fractional_uncompacted(false, false, 0, 0);
	check_real_wii_fractional_uncompacted(true, false, 1, 1);
	check_real_wii_fractional_uncompacted(false, true, 3, 2);
	check_real_wii_fractional_uncompacted(true, true, 2, 0);
	check_direct_compactor_defensive_guards();
	check_real_wii_non_scratch_uncompacted(false);
	check_real_wii_non_scratch_uncompacted(true);
	assert(s_allocs == s_frees);
	printf("PASS test_displaylist_s8_equiv (real Wii path, %u allocs == %u frees)\n",
		   s_allocs, s_frees);
	return 0;
}
