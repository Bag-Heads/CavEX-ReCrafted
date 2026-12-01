/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * ARMOUR-PEAK: a pack whose items.png has no armour-slot outline art draws
 * the bundled outlines. They are loaded from the bundled 16 x 64 sheet
 * gui/armour-outlines.png (tex_armour_strip_load, texture.c) -- the whole
 * 256 x 256 items.png is no longer decoded for those 1,024 texels.
 *
 * The REAL loader runs here (PLATFORM_PC build of texture.c) and every
 * allocation of the loader and of LodePNG goes through a counting allocator
 * (tests/support/count_alloc.h, force-included into every source of this
 * target, sends malloc / calloc / realloc / free to cw_count_* below).
 *   1  no drift: the bundled strip, and the pack's own copy, decode to
 *      exactly the four cells (column 15, rows 0..3) of the gui/items.png
 *      next to them, and the two strip files are the same bytes;
 *   2  the outline each pack shows -- its own cells, else the bundled
 *      outlines -- is the same picture as before this card (when the
 *      fallback decoded the bundled items.png and cut it), for Earth & Ash,
 *      Isabella II, a Beta-style fixture with outline art and a fixture
 *      with none; also against a fixture bundle with other art;
 *   3  the loader's verdicts: a missing, damaged or too-large file is "not
 *      here" (the next bundled root is asked); a smaller or fully
 *      transparent sheet decides "no outlines";
 *   4  the peak: the old path's transient is printed and is over the
 *      budget, the new path stays inside it;
 *   5  source pin: the fallback names the strip and never items.png.
 * Run from the repo root. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "game/game_state.h"
#include "lodepng/lodepng.h"
#include "platform/texture.h"
#include "platform/texture_decode.h"
#include "support/test_fixture_dir.h"

struct game_state gstate;

/* What the fallback may hold for a moment: the 4 KB strip it keeps, the
 * 4 KB of scanlines behind it and LodePNG's tables for a 16 x 64 image
 * (15,530 B measured; 16,683 B if every realloc copies). The old
 * whole-sheet decode held more than forty times this. */
#define PEAK_BUDGET (20u * 1024u)

#define STRIP_BYTES (TEX_ARMOUR_STRIP_W * TEX_ARMOUR_STRIP_H * 4)
#define BUNDLED_ITEMS "assets/gui/items.png"
#define BUNDLED_STRIP "assets/gui/armour-outlines.png"
#define PACK_ITEMS "artwork/cc0-pack/earth-and-ash-complete/gui/items.png"
#define PACK_STRIP "artwork/cc0-pack/earth-and-ash-complete/gui/armour-outlines.png"

/* ---- the counting allocator ---------------------------------------------- */
/* The C library's own allocator, under its real name for this section only. */
#undef malloc
#undef calloc
#undef realloc
#undef free
#define __real_malloc malloc
#define __real_free free
static size_t s_live, s_peak;
#define HEAD 16

void* cw_count_malloc(size_t n) {
	uint8_t* p = __real_malloc(n + HEAD);
	if(!p)
		return NULL;
	memcpy(p, &n, sizeof(n));
	s_live += n;
	if(s_live > s_peak)
		s_peak = s_live;
	return p + HEAD;
}

void cw_count_free(void* ptr) {
	if(!ptr)
		return;
	uint8_t* p = (uint8_t*)ptr - HEAD;
	size_t n;
	memcpy(&n, p, sizeof(n));
	s_live -= n;
	__real_free(p);
}

void* cw_count_calloc(size_t count, size_t size) {
	void* p = cw_count_malloc(count * size);
	if(p)
		memset(p, 0, count * size);
	return p;
}

/* realloc, two models. In place (the default here): only the size change is
 * counted -- the kindest reading of a path that grows buffers. Copy: the new
 * block exists before the old one is released, as a real heap does when it
 * cannot grow a block. Both are printed for the peak. */
static bool s_realloc_copy;
void* cw_count_realloc(void* ptr, size_t n) {
	if(!ptr)
		return cw_count_malloc(n);
	size_t old;
	memcpy(&old, (uint8_t*)ptr - HEAD, sizeof(old));
	if(s_realloc_copy) {
		void* copy = cw_count_malloc(n);
		if(!copy)
			return NULL;
		memcpy(copy, ptr, old < n ? old : n);
		cw_count_free(ptr);
		return copy;
	}
	uint8_t* p = __real_malloc(n + HEAD);
	if(!p)
		return NULL;
	memcpy(p, &n, sizeof(n));
	memcpy(p + HEAD, ptr, old < n ? old : n);
	__real_free((uint8_t*)ptr - HEAD);
	s_live = s_live - old + n;
	if(s_live > s_peak)
		s_peak = s_live;
	return p + HEAD;
}

#undef __real_malloc
#undef __real_free
#define malloc cw_count_malloc
#define calloc cw_count_calloc
#define realloc cw_count_realloc
#define free cw_count_free

static size_t s_base;
static void peak_begin(void) {
	s_base = s_live;
	s_peak = s_live;
}
static size_t peak_end(void) {
	assert(s_live == s_base); /* nothing leaked by the measured path */
	return s_peak - s_base;
}

/* ---- the two paths ------------------------------------------------------- */
static int failed;
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [armour peak] " __VA_ARGS__); \
			printf("\n"); \
			failed++; \
		} \
	} while(0)

struct result {
	bool found, art;
	uint8_t strip[STRIP_BYTES];
	size_t peak;
};

/* The fallback's read before this card (texture.c at 4466e16e2): decode the
 * bundled items.png whole, then cut the four cells. */
static struct result old_path(const char* items_png) {
	struct result r;
	memset(&r, 0, sizeof(r));
	peak_begin();
	size_t w = 0, h = 0;
	enum tex_png_decode_status status;
	uint8_t* img
		= tex_png_decode32_bounded(items_png, 1024, 1024, &w, &h, &status);
	if(img) {
		uint8_t* cut = malloc(STRIP_BYTES);
		assert(cut);
		r.found = true;
		r.art = tex_armour_strip_cut(img, w, h, cut);
		free(img);
		if(r.art)
			memcpy(r.strip, cut, STRIP_BYTES);
		free(cut);
	}
	r.peak = peak_end();
	return r;
}

/* The fallback's read now: the real loader on the strip sheet. */
static struct result new_path(const char* strip_png) {
	struct result r;
	memset(&r, 0, sizeof(r));
	peak_begin();
	uint8_t* rgba = NULL;
	r.found = tex_armour_strip_load(strip_png, &rgba);
	r.art = rgba != NULL;
	if(rgba)
		memcpy(r.strip, rgba, STRIP_BYTES);
	free(rgba);
	r.peak = peak_end();
	return r;
}

/* ---- fixtures ------------------------------------------------------------ */
/* An items sheet: coloured cells in columns 0..14, and with `art` four
 * outline blobs in column 15 (soft and hard alpha, several colours). */
static uint8_t* sheet(unsigned size, bool art, unsigned seed) {
	uint8_t* px = calloc((size_t)size * size, 4);
	assert(px);
	unsigned cell = size / 16;
	for(unsigned y = 0; y < size; y++)
		for(unsigned x = 0; x < 15 * cell; x++) {
			uint8_t* p = px + ((size_t)y * size + x) * 4;
			p[0] = (uint8_t)(x * 3 + y + seed);
			p[1] = (uint8_t)(y * 5);
			p[2] = (uint8_t)(x ^ y);
			p[3] = ((x / cell + y / cell) & 1) ? 255 : 0;
		}
	for(unsigned piece = 0; art && piece < 4; piece++)
		for(unsigned y = cell / 8; y < cell - cell / 8; y++)
			for(unsigned x = cell / 8; x < cell - cell / 8; x++) {
				uint8_t* p = px + (((size_t)piece * cell + y) * size
								   + 15 * cell + x) * 4;
				p[0] = (uint8_t)(40 + 50 * piece + x + seed);
				p[1] = (uint8_t)(20 + y);
				p[2] = (uint8_t)(x * y);
				p[3] = (uint8_t)(((x + y) & 3) ? 255 : 110);
			}
	return px;
}

static char s_dir[512];
static const char* path_of(const char* name) {
	static char buf[8][640];
	static int k;
	k = (k + 1) % 8;
	snprintf(buf[k], sizeof(buf[k]), "%s/%s", s_dir, name);
	return buf[k];
}

static void write_bytes(const char* path, const uint8_t* data, size_t n) {
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fwrite(data, 1, n, f) == n);
	assert(fclose(f) == 0);
}

static void encode(const char* name, const uint8_t* px, unsigned w,
				   unsigned h) {
	unsigned err = lodepng_encode32_file(path_of(name), px, w, h);
	assert(!err);
}

static uint8_t* read_bytes(const char* path, size_t* n) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long end = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* data = malloc((size_t)end + 1);
	assert(data);
	*n = fread(data, 1, (size_t)end, f);
	fclose(f);
	return data;
}

/* ---- 2: what a pack shows ------------------------------------------------- */
/* The outline source of tex_armour_outline_refresh for a pack whose own
 * items.png is `own`: 1 = the pack's own cells (no fallback read at all),
 * 2 = the bundled outlines, 0 = none. `strip` is the 16 x 64 picture drawn
 * in cases 1 and 2. Before: the bundled items.png decoded and cut. Now: the
 * bundled strip sheet. */
static int shown(const char* own, const char* bundled_items,
				 const char* bundled_strip, bool new_code, uint8_t* strip) {
	memset(strip, 0, STRIP_BYTES);
	unsigned char* img = NULL;
	unsigned w = 0, h = 0;
	unsigned err = lodepng_decode32_file(&img, &w, &h, own);
	assert(!err);
	bool own_art = tex_armour_strip_cut(img, w, h, strip);
	free(img);
	if(own_art)
		return 1;
	struct result r
		= new_code ? new_path(bundled_strip) : old_path(bundled_items);
	memset(strip, 0, STRIP_BYTES);
	if(!r.found || !r.art)
		return 0;
	memcpy(strip, r.strip, STRIP_BYTES);
	return 2;
}

static char* squash(char* s) {
	char* w = s;
	for(char* r = s; *r; r++)
		if(*r != ' ' && *r != '\t' && *r != '\n' && *r != '\r')
			*w++ = *r;
	*w = 0;
	return s;
}

int main(void) {
	size_t live_at_start = s_live;
	const char* fx
		= test_fixture_dir("test_armour_outline_peak", s_dir, sizeof(s_dir));
#ifdef _WIN32
	(void)_mkdir(fx);
#else
	(void)mkdir(fx, 0755);
#endif

	uint8_t strip[STRIP_BYTES];
	uint8_t* beta = sheet(256, true, 0);
	uint8_t* none = sheet(256, false, 0);
	uint8_t* other = sheet(512, true, 77); /* a fixture bundle's items sheet */
	encode("beta_items.png", beta, 256, 256);
	encode("none_items.png", none, 256, 256);
	encode("other_items.png", other, 512, 512);
	/* the fixture bundle's strip, cut the way the generator cuts it */
	assert(tex_armour_strip_cut(other, 512, 512, strip));
	encode("other_strip.png", strip, TEX_ARMOUR_STRIP_W, TEX_ARMOUR_STRIP_H);

	/* 1: no drift between the strip and the items sheet next to it */
	{
		static const char* const pair[2][2]
			= {{BUNDLED_ITEMS, BUNDLED_STRIP}, {PACK_ITEMS, PACK_STRIP}};
		for(int k = 0; k < 2; k++) {
			unsigned char* img = NULL;
			unsigned char* cut = NULL;
			unsigned w = 0, h = 0, sw = 0, sh = 0;
			CHECK(!lodepng_decode32_file(&img, &w, &h, pair[k][0]),
				  "1: %s does not decode", pair[k][0]);
			CHECK(!lodepng_decode32_file(&cut, &sw, &sh, pair[k][1]),
				  "1: %s is missing or does not decode", pair[k][1]);
			bool art = img && tex_armour_strip_cut(img, w, h, strip);
			CHECK(art, "1: %s has no armour outline art", pair[k][0]);
			CHECK(sw == TEX_ARMOUR_STRIP_W && sh == TEX_ARMOUR_STRIP_H,
				  "1: %s is %ux%u, want 16x64", pair[k][1], sw, sh);
			CHECK(cut && sw == TEX_ARMOUR_STRIP_W && sh == TEX_ARMOUR_STRIP_H
				  && !memcmp(cut, strip, STRIP_BYTES),
				  "1: %s is not the four outline cells of %s", pair[k][1],
				  pair[k][0]);
			printf("%s == column 15 rows 0..3 of %s: %s\n", pair[k][1],
				   pair[k][0],
				   cut && !memcmp(cut, strip, STRIP_BYTES) ? "yes" : "NO");
			free(img);
			free(cut);
		}
		size_t an = 0, bn = 0;
		uint8_t* a = read_bytes(BUNDLED_STRIP, &an);
		uint8_t* b = read_bytes(PACK_STRIP, &bn);
		CHECK(a && b && an == bn && !memcmp(a, b, an),
			  "1: the bundled strip and the pack's copy are different files");
		printf("bundled strip file: %u B\n", (unsigned)an);
		free(a);
		free(b);
	}

	/* 2: the outline each pack shows, before and after */
	{
		static const char* const pack_name[4]
			= {"Earth & Ash", "Isabella II", "Beta-style fixture",
			   "no-outline fixture"};
		const char* pack[4] = {BUNDLED_ITEMS, "packs/isabella-ii/gui/items.png",
							   path_of("beta_items.png"),
							   path_of("none_items.png")};
		static const int want[4] = {1, 2, 1, 2};
		const char* items[2] = {BUNDLED_ITEMS, path_of("other_items.png")};
		const char* strips[2] = {BUNDLED_STRIP, path_of("other_strip.png")};
		static const char* const src[3]
			= {"none", "own cells", "bundled outlines"};
		for(int b = 0; b < 2; b++)
			for(int p = 0; p < 4; p++) {
				uint8_t before[STRIP_BYTES], after[STRIP_BYTES];
				int was = shown(pack[p], items[b], strips[b], false, before);
				int is = shown(pack[p], items[b], strips[b], true, after);
				bool same = was == is && !memcmp(before, after, STRIP_BYTES);
				CHECK(same, "2: %s over bundle %d: source %d -> %d or the "
					  "pixels differ", pack_name[p], b, was, is);
				CHECK(is == want[p], "2: %s over bundle %d shows source %d, "
					  "want %d", pack_name[p], b, is, want[p]);
				printf("pack %-20s bundle %-16s shows: %-17s identical to "
					   "before: %s\n", pack_name[p],
					   b ? "fixture" : "shipped", src[is], same ? "yes" : "NO");
			}
	}

	/* 3: the loader's verdicts */
	{
		uint8_t* rgba = (uint8_t*)1;
		CHECK(!tex_armour_strip_load(path_of("missing.png"), &rgba) && !rgba,
			  "3: a missing strip is found");
		/* larger than the strip: refused before any decode */
		CHECK(!tex_armour_strip_load(path_of("beta_items.png"), &rgba) && !rgba,
			  "3: a 256 x 256 sheet is taken for the strip");
		uint8_t wide[32 * 64 * 4];
		memset(wide, 255, sizeof(wide));
		encode("wide.png", wide, 32, 64);
		CHECK(!tex_armour_strip_load(path_of("wide.png"), &rgba) && !rgba,
			  "3: a 32 x 64 sheet is taken for the strip");
		/* smaller: a readable sheet that is not the strip decides "none" */
		encode("small.png", wide, 16, 16);
		CHECK(tex_armour_strip_load(path_of("small.png"), &rgba) && !rgba,
			  "3: a 16 x 16 sheet does not decide 'no outlines'");
		uint8_t clear[STRIP_BYTES];
		memset(clear, 0, sizeof(clear));
		for(size_t k = 0; k < STRIP_BYTES; k += 4)
			clear[k + 3] = 95; /* just under the art threshold */
		encode("clear.png", clear, 16, 64);
		CHECK(tex_armour_strip_load(path_of("clear.png"), &rgba) && !rgba,
			  "3: a strip with alpha 95 everywhere counts as outline art");
		clear[4 * 100 + 3] = 96;
		encode("one.png", clear, 16, 64);
		CHECK(tex_armour_strip_load(path_of("one.png"), &rgba) && rgba
			  && !memcmp(rgba, clear, STRIP_BYTES),
			  "3: a strip with one alpha-96 texel is not loaded as it is");
		free(rgba);
		size_t n = 0;
		uint8_t* png = read_bytes(BUNDLED_STRIP, &n);
		if(png && n > 60) {
			write_bytes(path_of("cut.png"), png, n / 2);
			CHECK(!tex_armour_strip_load(path_of("cut.png"), &rgba) && !rgba,
				  "3: a truncated strip is found");
			png[n - 20] ^= 0x40;
			write_bytes(path_of("bad.png"), png, n);
			CHECK(!tex_armour_strip_load(path_of("bad.png"), &rgba) && !rgba,
				  "3: a damaged strip is found");
		}
		free(png);
	}

	/* 4: the transient peak, in bytes */
	{
		struct result a = old_path(BUNDLED_ITEMS);
		struct result b = new_path(BUNDLED_STRIP);
		s_realloc_copy = true;
		struct result a2 = old_path(BUNDLED_ITEMS);
		struct result b2 = new_path(BUNDLED_STRIP);
		s_realloc_copy = false;
		printf("PEAK armour outline fallback: before %u B (whole %s), after "
			   "%u B (%s), budget %u B\n", (unsigned)a.peak, BUNDLED_ITEMS,
			   (unsigned)b.peak, BUNDLED_STRIP, (unsigned)PEAK_BUDGET);
		printf("PEAK with realloc counted as a copy: before %u B, after %u "
			   "B\n", (unsigned)a2.peak, (unsigned)b2.peak);
		CHECK(a.found && a.art && b.found && b.art
			  && !memcmp(a.strip, b.strip, STRIP_BYTES),
			  "4: the two paths do not give the same outlines");
		CHECK(a.peak > PEAK_BUDGET,
			  "4: the old path's peak %u B is inside the budget: the "
			  "allocator is not seeing the decode", (unsigned)a.peak);
		CHECK(b.peak <= PEAK_BUDGET && b2.peak <= PEAK_BUDGET,
			  "4: fallback peak %u B (%u B with copying realloc) is over the "
			  "%u B budget", (unsigned)b.peak, (unsigned)b2.peak,
			  (unsigned)PEAK_BUDGET);
	}

	/* 5: the fallback names the strip, never items.png */
	{
		size_t n = 0;
		char* src = (char*)read_bytes("source/platform/texture.c", &n);
		assert(src);
		src[n] = 0;
		squash(src);
		char* at = strstr(src, "voidtex_armour_outline_refresh(void){");
		char* end = at ? strstr(at, "booltex_init(){") : NULL;
		CHECK(at && end, "5: tex_armour_outline_refresh is not found");
		if(at && end) {
			*end = 0;
			CHECK(strstr(at, "\"%s/gui/armour-outlines.png\"")
				  && strstr(at, "tex_armour_strip_load("),
				  "5: the fallback does not load gui/armour-outlines.png");
			CHECK(!strstr(at, "items.png") && !strstr(at, "tex_png_decode"),
				  "5: the fallback decodes a sheet itself again");
		}
		free(src);
	}

	free(beta);
	free(none);
	free(other);
	CHECK(s_live == live_at_start, "the test leaks %d B",
		  (int)s_live - (int)live_at_start);
	test_fixture_dir_cleanup(fx);
	if(failed) {
		printf("armour outline peak: %d FAIL\n", failed);
		return 1;
	}
	puts("PASS armour outline peak: bundled strip == the items.png cells, "
		 "same outline per pack as the whole-sheet decode, loader verdicts, "
		 "peak inside budget, no items.png decode in the fallback");
	return 0;
}
