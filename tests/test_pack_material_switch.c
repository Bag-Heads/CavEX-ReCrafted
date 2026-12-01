/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22, pack material switch (plan R2.3): the material after a
 * pack is loaded equals a fresh cold load of that pack, whatever was loaded
 * before it. The REAL resolver (PLATFORM_PC build of texture.c: the selected
 * pack first, then the bundled fallback) fills the gui/crafting.png slot's
 * CPU mirror exactly as the loader does, and the REAL refresh
 * (tex_menu_material_refresh, the one tex_init calls) builds the material.
 * No GL context is needed: the refresh reads texels through tex_gfx_lookup
 * only.
 *   1  cold load of each pack: Earth & Ash, Isabella II, a Beta-coloured
 *      fixture (synthetic texels in a temp folder; no Mojang file);
 *   2  warm switches A -> B -> A ... : every step equals that pack's cold
 *      material;
 *   3  the restore path alone: the same texels put back into the slot with
 *      no resolver (what a pack-cache restore replays) give the same
 *      material -- the material is a function of the slot's texels only, so
 *      cache on and cache off cannot differ;
 *   4  a pack without gui/crafting.png: the loader's bundled fallback is
 *      sampled (Earth & Ash's material);
 *   5  transparent texels, a sheet that is not a multiple of 256, an empty
 *      slot: neutral;
 *   6  source pin: tex_init runs the refresh once, after BOTH branches (the
 *      cache restore and the fresh load);
 *   7  armour outlines (lead ruling 2026-11-22): a sheet with no outline art
 *      in items.png column 15 reports none; a sheet with it is cut into the
 *      16x64 strip, helmet / chest / legs / boots top to bottom, also from
 *      an HD sheet; today's bundled sheet and Isabella II have none;
 *   8  the pack row's picture: terrain.png is sampled at the grass side cell.
 * Run from the repo root. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "game/game_state.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "platform/texture.h"
#include "support/test_fixture_dir.h"

struct game_state gstate;

static int failed;
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [pack switch] " __VA_ARGS__); \
			printf("\n"); \
			failed++; \
		} \
	} while(0)

static void slot_clear(void) {
	free(texture_gui_crafting.data);
	texture_gui_crafting = (struct tex_gfx) {0};
}

/* What the loader's gui/crafting.png load leaves for the refresh to read:
 * the resolver's image as the slot's texels (PC: tex_gfx.data is RGBA). */
static bool slot_load(const char* pack) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
	slot_clear();
	size_t w = 0, h = 0;
	uint8_t* img = tex_read("gui/crafting.png", &w, &h);
	if(!img)
		return false;
	texture_gui_crafting.data = img;
	texture_gui_crafting.width = w;
	texture_gui_crafting.height = h;
	texture_gui_crafting.fmt = TEX_FMT_RGBA16;
	return true;
}

static struct menu_material load(const char* pack) {
	bool ok = slot_load(pack);
	CHECK(ok, "no gui/crafting.png resolved for %s", pack);
	tex_menu_material_refresh();
	return *menu_material_get();
}

static void mkdirs(const char* a, const char* b) {
	char path[256];
	snprintf(path, sizeof(path), b[0] ? "%s/%s" : "%s", a, b);
#ifdef _WIN32
	(void)_mkdir(path);
#else
	(void)mkdir(path, 0755);
#endif
}

static void write_png(const char* dir, const char* rel, const uint8_t* px,
					  unsigned w, unsigned h) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, rel);
	assert(!lodepng_encode32_file(path, px, w, h));
}

/* A Beta-COLOURED crafting sheet: Beta's six inks at the six sample places. */
static uint8_t* beta_coloured(unsigned size, uint8_t alpha) {
	static const uint8_t ink[MENU_MATERIAL_SAMPLES] = {
		[MENU_MATERIAL_SAMPLE_PANEL] = 0xC6, [MENU_MATERIAL_SAMPLE_LIGHT] = 0xFF,
		[MENU_MATERIAL_SAMPLE_SHADOW] = 0x55, [MENU_MATERIAL_SAMPLE_OUTLINE] = 0x00,
		[MENU_MATERIAL_SAMPLE_STRIP] = 0x8B, [MENU_MATERIAL_SAMPLE_STRIP_EDGE] = 0x37,
	};
	uint8_t* px = malloc((size_t)size * size * 4);
	assert(px);
	for(size_t k = 0; k < (size_t)size * size; k++) {
		memset(px + k * 4, 0xC6, 3);
		px[k * 4 + 3] = alpha;
	}
	if(size % 256 == 0)
		for(int f = 0; f < MENU_MATERIAL_SAMPLES; f++) {
			size_t at = ((size_t)menu_material_sample_at[f][1] * (size / 256)
						 * size
						 + (size_t)menu_material_sample_at[f][0] * (size / 256)) * 4;
			memset(px + at, ink[f], 3);
		}
	return px;
}

/* An items sheet: transparent, with `art` drawing a distinct solid colour
 * into each of the four cells of column 15 (rows 0..3). */
static uint8_t* items_sheet(unsigned size, bool art) {
	uint8_t* px = calloc((size_t)size * size, 4);
	assert(px);
	unsigned cell = size / 16;
	for(unsigned piece = 0; art && piece < 4; piece++)
		for(unsigned y = cell / 4; y < cell - cell / 4; y++)
			for(unsigned x = cell / 4; x < cell - cell / 4; x++) {
				uint8_t* p = px + (((size_t)piece * cell + y) * size
								   + 15 * cell + x) * 4;
				p[0] = (uint8_t)(40 + 50 * piece);
				p[1] = p[2] = 20;
				p[3] = 255;
			}
	return px;
}

static char* read_file(const char* path) {
	FILE* f = fopen(path, "rb");
	assert(f);
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* s = malloc((size_t)n + 1);
	assert(s && fread(s, 1, (size_t)n, f) == (size_t)n);
	s[n] = 0;
	fclose(f);
	return s;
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
	assert(config_create(&gstate.config_user, "config_pc.json"));
	struct menu_material neutral;
	menu_material_neutral(&neutral);

	char fx[128], path[200];
	test_fixture_dir("test_pack_material_switch", fx, sizeof(fx));
	mkdirs(fx, "");
	static const char* const sub[] = {"beta", "beta/gui", "nosheet", "clear",
									  "clear/gui", "odd", "odd/gui"};
	for(size_t k = 0; k < sizeof(sub) / sizeof(sub[0]); k++)
		mkdirs(fx, sub[k]);
	uint8_t* px = beta_coloured(256, 255);
	write_png(fx, "beta/gui/crafting.png", px, 256, 256);
	free(px);
	px = beta_coloured(256, 0);
	write_png(fx, "clear/gui/crafting.png", px, 256, 256);
	free(px);
	px = beta_coloured(200, 255);
	write_png(fx, "odd/gui/crafting.png", px, 200, 200);
	free(px);
	char beta[160], nosheet[160], clear[160], odd[160];
	snprintf(beta, sizeof(beta), "%s/beta", fx);
	snprintf(nosheet, sizeof(nosheet), "%s/nosheet", fx);
	snprintf(clear, sizeof(clear), "%s/clear", fx);
	snprintf(odd, sizeof(odd), "%s/odd", fx);
	(void)path;

	/* 1: cold loads */
	const char* packs[3] = {"assets", "packs/isabella-ii", beta};
	struct menu_material cold[3];
	for(int k = 0; k < 3; k++)
		cold[k] = load(packs[k]);
	CHECK(!memcmp(&cold[2], &neutral, sizeof(neutral)),
		  "1: the Beta-coloured pack is not today's constants");
	CHECK(memcmp(&cold[0], &neutral, sizeof(neutral))
		  && memcmp(&cold[1], &neutral, sizeof(neutral))
		  && memcmp(&cold[0], &cold[1], sizeof(neutral)),
		  "1: the three packs do not give three materials");

	/* 2: warm switches */
	static const int order[] = {0, 1, 2, 0, 2, 1, 0, 0, 1};
	for(size_t k = 0; k < sizeof(order) / sizeof(order[0]); k++) {
		struct menu_material m = load(packs[order[k]]);
		CHECK(!memcmp(&m, &cold[order[k]], sizeof(m)),
			  "2: step %u (pack %d): the material is not that pack's cold "
			  "material", (unsigned)k, order[k]);
	}

	/* 3: the restore path alone -- the saved texels back in the slot, no
	 * resolver, after ANOTHER pack's material was live. */
	for(int k = 0; k < 3; k++) {
		assert(slot_load(packs[k]));
		size_t w = texture_gui_crafting.width, h = texture_gui_crafting.height;
		uint8_t* saved = malloc(w * h * 4);
		assert(saved);
		memcpy(saved, texture_gui_crafting.data, w * h * 4);
		(void)load(packs[(k + 1) % 3]);
		slot_clear();
		texture_gui_crafting.data = saved;
		texture_gui_crafting.width = w;
		texture_gui_crafting.height = h;
		texture_gui_crafting.fmt = TEX_FMT_RGBA16;
		tex_menu_material_refresh();
		CHECK(!memcmp(menu_material_get(), &cold[k], sizeof(neutral)),
			  "3: pack %d restored from its texels alone differs from its "
			  "cold material", k);
	}

	/* 4: no gui/crafting.png in the pack -> the bundled fallback's texels */
	struct menu_material m = load(nosheet);
	CHECK(!memcmp(&m, &cold[0], sizeof(m)),
		  "4: a pack without the sheet did not get the bundled sheet's "
		  "material");

	/* 5: transparent texels / not a 256 multiple / empty slot -> neutral */
	(void)load("packs/isabella-ii");
	m = load(clear);
	CHECK(!memcmp(&m, &neutral, sizeof(m)), "5: a transparent sheet is not neutral");
	(void)load("packs/isabella-ii");
	m = load(odd);
	CHECK(!memcmp(&m, &neutral, sizeof(m)), "5: a 200x200 sheet is not neutral");
	(void)load("packs/isabella-ii");
	slot_clear();
	tex_menu_material_refresh();
	CHECK(!memcmp(menu_material_get(), &neutral, sizeof(neutral)),
		  "5: an empty slot is not neutral");
	slot_clear();

	/* 6: the one call in tex_init, after both branches */
	{
		char* src = squash(read_file("source/platform/texture.c"));
		CHECK(strstr(src, "if(tex_cache_try_restore()){tex_after_restore();}"
						  "else{loaded_ok=tex_load_pack();"
						  "tex_cache_after_load(loaded_ok);}"
						  "tex_menu_material_refresh();"
						  "tex_armour_outline_refresh();") != NULL,
			  "6: tex_init does not refresh the material right after the "
			  "restore / load branches");
		int calls = 0;
		for(char* at = src; (at = strstr(at, "tex_menu_material_refresh();"));
			at += 10)
			calls++;
		CHECK(calls == 1, "6: tex_menu_material_refresh() is called %d times",
			  calls);
		free(src);
	}

	/* 7: armour outline strip */
	{
		uint8_t strip[TEX_ARMOUR_STRIP_W * TEX_ARMOUR_STRIP_H * 4];
		for(unsigned size = 256; size <= 512; size *= 2) {
			uint8_t* none = items_sheet(size, false);
			uint8_t* art = items_sheet(size, true);
			CHECK(!tex_armour_strip_cut(none, size, size, strip),
				  "7: an empty column 15 (%u) reports outline art", size);
			memset(strip, 0xEE, sizeof(strip));
			bool has = tex_armour_strip_cut(art, size, size, strip);
			CHECK(has, "7: outline art (%u) is not found", size);
			for(int piece = 0; piece < 4; piece++) {
				const uint8_t* mid = strip + ((size_t)(piece * 16 + 8) * 16 + 8) * 4;
				const uint8_t* corner = strip + ((size_t)(piece * 16) * 16) * 4;
				CHECK(mid[0] == 40 + 50 * piece && mid[3] == 255
					  && corner[3] == 0,
					  "7: sheet %u piece %d: strip centre %d,%d,%d,%d corner "
					  "alpha %d", size, piece, mid[0], mid[1], mid[2], mid[3],
					  corner[3]);
			}
			CHECK(tex_armour_strip_cut(art, size, size, NULL),
				  "7: the probe form (no output) differs");
			free(none);
			free(art);
		}
		CHECK(!tex_armour_strip_cut(NULL, 0, 0, strip)
			  && !tex_armour_strip_cut(strip, 200, 200, strip),
			  "7: a missing or odd-sized sheet reports outline art");
		/* The shipped sheets today: neither has outline art (the Earth & Ash
		 * outlines are another card's; when they land this line flips and is
		 * re-pinned on purpose). */
		static const char* const sheets[2] = {"assets/gui/items.png",
											  "packs/isabella-ii/gui/items.png"};
		for(int k = 0; k < 2; k++) {
			unsigned char* img = NULL;
			unsigned w = 0, h = 0;
			assert(!lodepng_decode32_file(&img, &w, &h, sheets[k]));
			printf("%s: armour outline art in column 15: %s\n", sheets[k],
				   tex_armour_strip_cut(img, w, h, NULL) ? "yes" : "no");
			free(img);
		}
	}

	/* 8: the pack row's picture (P20 packs: a grass block on every row): a
	 * terrain.png is sampled at the grass SIDE cell (column 3, row 0), a
	 * pack.png cover whole. */
	{
		size_t x, y, w, h;
		tex_preview_source(true, 256, 256, &x, &y, &w, &h);
		CHECK(x == 48 && y == 0 && w == 16 && h == 16,
			  "8: terrain 256 preview cell %u,%u %ux%u, want 48,0 16x16",
			  (unsigned)x, (unsigned)y, (unsigned)w, (unsigned)h);
		tex_preview_source(true, 512, 512, &x, &y, &w, &h);
		CHECK(x == 96 && y == 0 && w == 32 && h == 32,
			  "8: terrain 512 preview cell %u,%u %ux%u, want 96,0 32x32",
			  (unsigned)x, (unsigned)y, (unsigned)w, (unsigned)h);
		tex_preview_source(false, 64, 48, &x, &y, &w, &h);
		CHECK(x == 0 && y == 0 && w == 64 && h == 48,
			  "8: a pack.png cover is not sampled whole");
	}

	/* 9 (DESIGN-GAPS-2 round 2): the terrain.png thumbnail is the picture's
	 * grass BLOCK (r20-fable-packs.png; render.py iso()), baked 32 x 32 from
	 * the pack's own sheet: top face = cell 0 tinted 124,189,80, left face =
	 * cell 3 x 0.80, right face = cell 3 x 0.60, transparent outside. It was
	 * the flat grass-side cell scaled to 40 x 40. */
	{
		CHECK(TEX_PREVIEW_DIM == 32, "9: the thumbnail is %d px, want 32", TEX_PREVIEW_DIM);
		for(int scale = 1; scale <= 2; scale++) {
			size_t dim = 256 * (size_t)scale, cell = 16 * (size_t)scale;
			uint8_t* atlas = calloc(dim * dim, 4);
			assert(atlas);
			for(size_t yy = 0; yy < cell; yy++)
				for(size_t xx = 0; xx < dim; xx++) {
					uint8_t* t = atlas + (yy * dim + xx) * 4;
					size_t c = xx / cell;
					if(c == 0) t[0] = t[1] = t[2] = 200, t[3] = 255;      /* grass top: a grey map */
					else if(c == 3) t[0] = 100, t[1] = 60, t[2] = 40, t[3] = 255; /* grass side */
					else t[0] = 255, t[1] = 0, t[2] = 255, t[3] = 255;      /* never sampled */
				}
			uint8_t out[32 * 32 * 4];
			memset(out, 0x5A, sizeof out);
			tex_preview_block(atlas, dim, dim, out);
			free(atlas);
#define PX(X, Y) (out + ((Y) * 32 + (X)) * 4)
			CHECK(PX(16, 5)[0] == 200 * 124 / 255 && PX(16, 5)[1] == 200 * 189 / 255
				  && PX(16, 5)[2] == 200 * 80 / 255 && PX(16, 5)[3] == 255,
				  "9 x%d: top face pixel %d,%d,%d,%d (want the tinted grass top 97,148,62)", scale, PX(16, 5)[0],
				  PX(16, 5)[1], PX(16, 5)[2], PX(16, 5)[3]);
			CHECK(PX(8, 20)[0] == 80 && PX(8, 20)[1] == 48 && PX(8, 20)[2] == 32 && PX(8, 20)[3] == 255,
				  "9 x%d: left face pixel %d,%d,%d (want the side x 0.80 = 80,48,32)", scale, PX(8, 20)[0],
				  PX(8, 20)[1], PX(8, 20)[2]);
			CHECK(PX(24, 20)[0] == 60 && PX(24, 20)[1] == 36 && PX(24, 20)[2] == 24 && PX(24, 20)[3] == 255,
				  "9 x%d: right face pixel %d,%d,%d (want the side x 0.60 = 60,36,24)", scale, PX(24, 20)[0],
				  PX(24, 20)[1], PX(24, 20)[2]);
			CHECK(PX(0, 0)[3] == 0 && PX(31, 0)[3] == 0 && PX(0, 31)[3] == 0 && PX(31, 31)[3] == 0
				  && PX(1, 1)[3] == 0 && PX(30, 30)[3] == 0,
				  "9 x%d: the block's corners are not transparent", scale);
			int opaque = 0, magenta = 0;
			for(int k = 0; k < 32 * 32; k++) {
				opaque += out[k * 4 + 3] == 255;
				magenta += out[k * 4 + 3] == 255 && out[k * 4] == 255 && out[k * 4 + 1] == 0;
				CHECK(out[k * 4 + 3] == 0 || out[k * 4 + 3] == 255, "9 x%d: pixel %d has alpha %d", scale, k,
					  out[k * 4 + 3]);
			}
			CHECK(opaque == 768 /* the renderer's block: 768 of 1024 pixels */ && magenta == 0,
				  "9 x%d: the block covers %d of 1024 pixels (%d from another cell)", scale, opaque, magenta);
#undef PX
		}
	}

	test_fixture_dir_cleanup(fx);
	config_destroy(&gstate.config_user);
	if(failed) {
		printf("pack material switch: %d FAIL\n", failed);
		return 1;
	}
	puts("PASS pack material switch: cold x3, warm A->B->A, restore path, "
		 "missing sheet -> bundled, transparent / odd / empty -> neutral, one "
		 "refresh after both tex_init branches; armour outline strip cut");
	return 0;
}
