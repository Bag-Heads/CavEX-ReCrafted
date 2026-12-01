/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SEASONAL-PERF-FIX (2026-11-26): the December leaf light MASK's memory and
 * its failure path, on the real texture_atlas.c (tex_atlas_block) with a
 * stubbed tex_read_atlas that hands over light layers the way texture.c does
 * (tex_atlas_leaf_lights_give from inside the read). Every malloc / calloc /
 * free of the target goes through tests/support/count_alloc.h (force-
 * included), so live bytes are exact and one calloc can be made to fail
 * without any product hook.
 *
 *   A1 lights given: a mask, atlas-sized, ONE byte per pixel (w*h), leaf
 *      lights on.
 *   A2 one take per cut: a second take is NULL.
 *   A3 a cut whose mask nobody takes: the next cut frees it (live bytes
 *      return to the baseline; nothing leaks across cuts).
 *   A4 the mask allocation fails: NULL mask, leaf lights OFF, every oak /
 *      birch cell (baked and RAW, fancy and fast) byte-identical to the
 *      lights-off atlas, spruce cells still lit exactly as with the mask, the
 *      atlas itself still built, and no leak.
 *   D  (r4) the mask sink: a refusing sink gets the complete mask and the cut
 *      equals the mask-calloc-failure cut byte for byte (no lights, nothing to
 *      take); an accepting sink gets exactly the mask take() returns without
 *      a sink and the cut equals the no-sink lit cut.
 *   A5 layers whose tile side does not match the atlas: no lights, no mask,
 *      the atlas byte-identical to lights-off.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "graphics/texture_atlas.h"
#include "platform/texture_mip.h"

/* ---- counting allocator (count_alloc.h maps the names to these) ---- */
#undef malloc
#undef calloc
#undef realloc
#undef free
struct hdr {
	size_t n;
	size_t pad;
};
static size_t g_live;
static size_t g_fail_size;	  /* calloc total to fail (0 = never) */
static unsigned g_fail_nth;	  /* 1-based index of that size's call to fail */
static unsigned g_size_calls; /* callocs of g_fail_size seen this cut */

void* cw_count_malloc(size_t n) {
	struct hdr* h = malloc(sizeof *h + n);
	if(!h)
		return NULL;
	h->n = n;
	g_live += n;
	return h + 1;
}
void* cw_count_calloc(size_t count, size_t size) {
	size_t n = count * size;
	if(g_fail_size && n == g_fail_size && ++g_size_calls == g_fail_nth)
		return NULL;
	void* p = cw_count_malloc(n);
	if(p)
		memset(p, 0, n);
	return p;
}
void* cw_count_realloc(void* ptr, size_t n) {
	if(!ptr)
		return cw_count_malloc(n);
	struct hdr* h = (struct hdr*)ptr - 1;
	size_t old = h->n;
	struct hdr* r = realloc(h, sizeof *r + n);
	if(!r)
		return NULL;
	g_live = g_live - old + n;
	r->n = n;
	return r + 1;
}
void cw_count_free(void* ptr) {
	if(!ptr)
		return;
	struct hdr* h = (struct hdr*)ptr - 1;
	g_live -= h->n;
	free(h);
}

static unsigned failures;
static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

#define SIDE 256
#define TILE 16
static bool g_give;
static size_t g_give_side = TILE;

uint8_t* tex_read_atlas(const char* filename, size_t* width, size_t* height) {
	(void)filename;
	*width = *height = SIDE;
	uint8_t* px = cw_count_malloc(SIDE * SIDE * 4);
	if(!px)
		return NULL;
	for(int y = 0; y < SIDE; y++)
		for(int x = 0; x < SIDE; x++) {
			uint8_t* p = px + (y * SIDE + x) * 4;
			p[0] = (uint8_t)x;
			p[1] = (uint8_t)y;
			p[2] = (uint8_t)(x * 7 + y * 3);
			p[3] = ((x + y) % 5 == 0) ? 0 : 255;
		}
	if(g_give)
		for(unsigned layer = 0; layer < 4; layer++) {
			struct tex_atlas_leaf_light* l = cw_count_malloc(5 * sizeof *l);
			if(!l)
				continue;
			for(int k = 0; k < 5; k++)
				l[k] = (struct tex_atlas_leaf_light) {
					.x = (uint8_t)((layer * 3 + (unsigned)k * 4) % 14 + 1),
					.y = (uint8_t)((layer * 5 + (unsigned)k * 3) % 14 + 1),
					.r = 220, .g = (uint8_t)(30 * k), .b = (uint8_t)(10 * layer)};
			tex_atlas_leaf_lights_give(layer, l, 5, g_give_side);
		}
	return px;
}

/* r4 sink API; weak only so this test still links against a product that
 * has no sink (check D0 then fails) */
extern void tex_atlas_light_mask_sink(bool (*fn)(uint8_t* mask, size_t width, size_t height))
	__attribute__((weak));
/* the fit guard; weak only so this test still links without it */
extern void tex_atlas_light_mask_limit(size_t bytes) __attribute__((weak));
static bool g_sink_accept;
static unsigned g_sink_calls;
static uint8_t* g_sink_plane; /* a copy of what the sink was given */
static bool test_sink(uint8_t* mask, size_t width, size_t height) {
	g_sink_calls++;
	cw_count_free(g_sink_plane);
	g_sink_plane = cw_count_malloc(width * height);
	if(g_sink_plane)
		memcpy(g_sink_plane, mask, width * height);
	cw_count_free(mask); /* the sink owns the plane, kept or not */
	return g_sink_accept;
}

static uint8_t* cut(bool give, size_t* w, size_t* h) {
	g_give = give;
	g_size_calls = 0;
	return tex_atlas_block("terrain.png", w, h);
}

static bool cell_equal(const uint8_t* a, const uint8_t* b, size_t w, size_t h,
					   enum tex_atlas_entry e) {
	struct tex_atlas_grid g;
	if(!tex_atlas_grid_init(&g, w, h))
		return false;
	uint8_t cell = tex_atlas_lookup(e);
	size_t x0 = g.origin_x + TEXTURE_X(cell) * g.cell_pitch;
	size_t y0 = g.origin_y + TEXTURE_Y(cell) * g.cell_pitch;
	for(size_t y = y0; y < y0 + g.cell_pitch; y++)
		if(memcmp(a + (y * w + x0) * 4, b + (y * w + x0) * 4, g.cell_pitch * 4))
			return false;
	return true;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	size_t w = 0, h = 0;
	/* lights-off reference */
	uint8_t* off = cut(false, &w, &h);
	check(off && w == SIDE && h == SIDE && !tex_atlas_leaf_lights()
			  && tex_atlas_light_mask_take(NULL, NULL) == NULL,
		  "A0 setup: lights-off atlas, no lights, no mask");
	size_t base = g_live; /* `off` stays alive from here on */

	/* A1 + A2 */
	g_fail_size = (size_t)SIDE * SIDE; /* the 1-byte mask: calloc(w*h, 1) */
	g_fail_nth = 0;
	uint8_t* lit = cut(true, &w, &h);
	unsigned size_calls = g_size_calls; /* callocs of w*h bytes in a lit cut */
	size_t mw = 0, mh = 0;
	uint8_t* mask = tex_atlas_light_mask_take(&mw, &mh);
	check(lit && mask && mw == w && mh == h && tex_atlas_leaf_lights(),
		  "A1 lights given: an atlas-sized one-byte-per-pixel mask and leaf lights on");
	/* layer 0 (fancy RAW) and layer 1 (fast RAW) give 5 interior lights each */
	size_t set = 0, stray = 0;
	for(size_t i = 0; mask && i < w * h; i++) {
		if(mask[i] == 255)
			set++;
		else if(mask[i] != 0)
			stray++;
	}
	check(set == 10 && stray == 0, "A1 the mask holds 255 at the 10 RAW-cell lights, 0 elsewhere (bytes)");
	check(tex_atlas_light_mask_take(NULL, NULL) == NULL, "A2 one take per cut: a second take is NULL");
	cw_count_free(mask);

	/* A3: a mask nobody takes is freed by the next cut */
	cw_count_free(lit);
	uint8_t* untaken = cut(true, &w, &h);
	cw_count_free(untaken);
	size_t pending = g_live - base;
	uint8_t* again = cut(false, &w, &h);
	cw_count_free(again);
	printf("     pending after an untaken cut: %zu bytes; after the next cut: %zu\n", pending,
		   g_live - base);
	check(pending == (size_t)SIDE * SIDE && g_live == base,
		  "A3 an untaken mask lives until the next cut, which frees it (no leak)");

	/* A4: the mask allocation fails (the LAST w*h-byte calloc of a lit cut) */
	uint8_t* ref = cut(true, &w, &h); /* lit, with mask: the spruce reference */
	uint8_t* ref_mask = tex_atlas_light_mask_take(NULL, NULL); /* D's reference */
	g_fail_nth = size_calls;
	uint8_t* failed = cut(true, &w, &h);
	unsigned failed_calls = g_size_calls;
	g_fail_nth = 0;
	bool oak_plain = failed != NULL;
	static const enum tex_atlas_entry oak[] = {TEXAT_LEAVES_OAK, TEXAT_LEAVES_BIRCH,
		TEXAT_LEAVES_OAK_RAW, TEXAT_LEAVES_OAK_FAST, TEXAT_LEAVES_BIRCH_FAST,
		TEXAT_LEAVES_OAK_FAST_RAW};
	for(size_t i = 0; failed && i < sizeof oak / sizeof oak[0]; i++)
		oak_plain = oak_plain && cell_equal(failed, off, w, h, oak[i])
			&& !cell_equal(ref, off, w, h, oak[i]);
	bool spruce_lit = failed && cell_equal(failed, ref, w, h, TEXAT_LEAVES_SPRUCE)
		&& cell_equal(failed, ref, w, h, TEXAT_LEAVES_SPRUCE_FAST)
		&& !cell_equal(failed, off, w, h, TEXAT_LEAVES_SPRUCE);
	/* nothing else differs from the lights-off atlas */
	size_t other = 0;
	if(failed) {
		uint8_t* tmp = cw_count_malloc(w * h * 4);
		memcpy(tmp, failed, w * h * 4);
		struct tex_atlas_grid g;
		tex_atlas_grid_init(&g, w, h);
		const enum tex_atlas_entry sp[2] = {TEXAT_LEAVES_SPRUCE, TEXAT_LEAVES_SPRUCE_FAST};
		for(int s = 0; s < 2; s++) {
			uint8_t cell = tex_atlas_lookup(sp[s]);
			size_t x0 = g.origin_x + TEXTURE_X(cell) * g.cell_pitch;
			size_t y0 = g.origin_y + TEXTURE_Y(cell) * g.cell_pitch;
			for(size_t y = y0; y < y0 + g.cell_pitch; y++)
				memcpy(tmp + (y * w + x0) * 4, off + (y * w + x0) * 4, g.cell_pitch * 4);
		}
		for(size_t o = 0; o < w * h; o++)
			if(memcmp(tmp + o * 4, off + o * 4, 4))
				other++;
		cw_count_free(tmp);
	}
	printf("     lit cut: %u callocs of w*h bytes (the mask is the last); failing cut saw %u; "
		   "other texels changed: %zu\n", size_calls, failed_calls, other);
	check(size_calls >= 1 && failed && failed_calls == size_calls
			  && tex_atlas_light_mask_take(NULL, NULL) == NULL && !tex_atlas_leaf_lights(),
		  "A4 mask allocation fails: the atlas is still built, no mask, leaf lights off");
	check(oak_plain && other == 0,
		  "A4 mask allocation fails: every oak/birch cell (baked + RAW, fancy + fast) == lights-off, nothing else moved");
	check(spruce_lit, "A4 mask allocation fails: spruce cells keep their lights exactly");
	/* D (r4): the mask sink (tex_atlas_light_mask_sink), called during the
	 * cut with the complete mask before any oak cell is lit */
	check(tex_atlas_light_mask_sink != NULL, "D0 API: tex_atlas_light_mask_sink is linked");
	if(tex_atlas_light_mask_sink) {
		/* refusing sink: the cut == the mask-calloc-failure cut */
		g_sink_accept = false;
		tex_atlas_light_mask_sink(test_sink);
		uint8_t* refused = cut(true, &w, &h);
		bool refused_lit = tex_atlas_leaf_lights();
		uint8_t* refused_take = tex_atlas_light_mask_take(NULL, NULL);
		check(refused && g_sink_calls == 1 && memcmp(refused, failed, w * h * 4) == 0 && !refused_lit
				  && !refused_take && g_sink_plane && ref_mask
				  && memcmp(g_sink_plane, ref_mask, w * h) == 0,
			  "D refusing sink: it got the complete mask; the cut == the mask-calloc-failure cut byte for byte, no lights, nothing to take");
		cw_count_free(refused);
		cw_count_free(refused_take);
		cw_count_free(g_sink_plane);
		g_sink_plane = NULL;
		/* accepting sink: the cut == the no-sink lit cut, the sink got
		 * exactly the mask take() returns without a sink */
		g_sink_accept = true;
		g_sink_calls = 0;
		uint8_t* given = cut(true, &w, &h);
		bool given_lit = tex_atlas_leaf_lights();
		uint8_t* given_take = tex_atlas_light_mask_take(NULL, NULL);
		check(given && g_sink_calls == 1 && memcmp(given, ref, w * h * 4) == 0 && given_lit
				  && !given_take && g_sink_plane && ref_mask
				  && memcmp(g_sink_plane, ref_mask, w * h) == 0,
			  "D accepting sink: the cut == the no-sink lit cut byte for byte, the sink got exactly take()'s mask, nothing left to take");
		cw_count_free(given);
		cw_count_free(given_take);
		cw_count_free(g_sink_plane);
		g_sink_plane = NULL;
		tex_atlas_light_mask_sink(NULL);
	}
	/* G (fit guard): the limit is decided before any allocation */
	check(tex_atlas_light_mask_limit != NULL, "G0 API: tex_atlas_light_mask_limit is linked");
	if(tex_atlas_light_mask_limit && tex_atlas_light_mask_sink) {
		const size_t wh = (size_t)SIDE * SIDE;
		/* limit == w*h (65,536 for this 256x256 atlas): the mask is made */
		tex_atlas_light_mask_limit(wh);
		uint8_t* at = cut(true, &w, &h);
		uint8_t* at_mask = tex_atlas_light_mask_take(NULL, NULL);
		check(at && memcmp(at, ref, w * h * 4) == 0 && tex_atlas_leaf_lights() && at_mask
				  && ref_mask && memcmp(at_mask, ref_mask, wh) == 0,
			  "G limit == w*h (65,536): the mask is made, atlas and mask == the no-limit cut");
		cw_count_free(at);
		cw_count_free(at_mask);
		/* limit one byte under: no mask, no w*h allocation tried, sink never
		 * called, the cut == the allocation-failure cut */
		tex_atlas_light_mask_limit(wh - 1);
		g_sink_calls = 0;
		tex_atlas_light_mask_sink(test_sink);
		g_fail_nth = 0; /* count w*h callocs, fail none */
		uint8_t* over = cut(true, &w, &h);
		unsigned over_callocs = g_size_calls;
		uint8_t* over_mask = tex_atlas_light_mask_take(NULL, NULL);
		tex_atlas_light_mask_sink(NULL);
		printf("     guard: w*h callocs in the over-limit cut %u (a lit cut makes %u), sink calls %u\n",
			   over_callocs, size_calls, g_sink_calls);
		check(over && memcmp(over, failed, w * h * 4) == 0 && !tex_atlas_leaf_lights() && !over_mask
				  && over_callocs == size_calls - 1 && g_sink_calls == 0,
			  "G limit < w*h: no mask, no plane allocation tried, sink never called, the cut == the allocation-failure cut (spruce lit)");
		cw_count_free(over);
		cw_count_free(over_mask);
		/* limit 0: no limit */
		tex_atlas_light_mask_limit(0);
		uint8_t* nolim = cut(true, &w, &h);
		uint8_t* nolim_mask = tex_atlas_light_mask_take(NULL, NULL);
		check(nolim && memcmp(nolim, ref, w * h * 4) == 0 && tex_atlas_leaf_lights() && nolim_mask
				  && memcmp(nolim_mask, ref_mask, wh) == 0,
			  "G limit 0: no limit, the mask is made");
		cw_count_free(nolim);
		cw_count_free(nolim_mask);
	}
	cw_count_free(ref_mask);
	cw_count_free(failed);
	cw_count_free(ref);
	check(g_live == base, "A4/D no leak after the failed mask and the sink cuts");

	/* A5: a tile side the atlas does not have */
	g_give_side = 2 * TILE;
	uint8_t* odd = cut(true, &w, &h);
	g_give_side = TILE;
	check(odd && memcmp(odd, off, w * h * 4) == 0 && !tex_atlas_leaf_lights()
			  && tex_atlas_light_mask_take(NULL, NULL) == NULL,
		  "A5 layers of another tile side: no lights, no mask, atlas == lights-off");
	cw_count_free(odd);
	cw_count_free(off);

	if(failures) {
		printf("test_seasonal_leaf_mask_alloc: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_seasonal_leaf_mask_alloc");
	return 0;
}
