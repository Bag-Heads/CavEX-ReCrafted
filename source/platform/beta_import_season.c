/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* SEASONAL-BETACOMPOSE (contract merge/SEASONAL-GEN-CONTRACT.md part B):
 * the holiday looks of an imported Beta pack, composed at import time.
 *
 * The player's own jar tiles (already staged, CRC- and size-checked) are
 * combined with OUR CC0 decoration layers (assets/seasonal/beta-layers/,
 * byte copies of the approved raws, listed in its manifest.json) and written
 * into the staging folder in exactly the layout the seasonal overlay engine
 * reads (seasonal.c / texture.c, part A):
 *
 *   seasonal/<season>/terrain/<idx>.png, items/<idx>.png,
 *   terrain-lights/<idx>.png, art/kz.png, moon.png
 *   seasonal/easter/sun.png, seasonal/easter/mob/<file>.png (read by the
 *   Easter card)
 *
 * Every output pixel is the jar pixel, a declared rule applied to it, or our
 * own layer pixel over it (integer source-over); "own" outputs are byte
 * copies of our files. No Mojang pixel is stored anywhere but the player's
 * own pack, and no shape taken from the jar is shipped (the tint rules are
 * computed from the player's tile at import).
 *
 * Runs inside the importer's staging transaction, after the zip reader is
 * closed and before validation, the manifest and the swap, so cancellation,
 * archived-pack preservation and power-cut recovery are the importer's own.
 * Sequential: one staged sheet decode at a time (256 KiB), one layer decode,
 * one encode. No bundled beta-layers folder -> nothing is written at all. */

#define BI_SEASON_IMPLEMENTATION
#include "../util.h"
#include "beta_import_internal.h"
#include "beta_import_season.h"
#include "png_write.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include "../lodepng/lodepng.h"
#include "texture_decode.h"

/* ---- the mapping ------------------------------------------------------------ */

enum bis_src {
	BIS_SRC_NONE,	 /* own file: nothing from the jar */
	BIS_SRC_TERRAIN, /* staged terrain.png, one 16x16 tile */
	BIS_SRC_ITEMS,	 /* staged gui/items.png, one 16x16 icon */
	BIS_SRC_KZ,		 /* staged art/kz.png, whole 256x256 */
	BIS_SRC_FUR,	 /* staged mob/sheep_fur.png, whole 64x32 */
	BIS_SRC_CHICKEN, /* staged mob/chicken.png, whole 64x32 */
	BIS_SRC_COUNT
};

static const struct {
	const char* rel;
	unsigned w, h;
} k_src[BIS_SRC_COUNT] = {
	{NULL, 0, 0},
	{"terrain.png", 256, 256},
	{"gui/items.png", 256, 256},
	{"art/kz.png", 256, 256},
	{"mob/sheep_fur.png", 64, 32},
	{"mob/chicken.png", 64, 32},
};

enum bis_rule {
	BIS_OVER,	   /* layer over the jar pixels */
	BIS_RED,	   /* red tint of every opaque pixel, then the layer (if any) */
	BIS_RED_CART,  /* red tint of the brown (chest) pixels, then the layer */
	BIS_STRAW,	   /* straw tint x computed weave, then the layer (if any) */
	BIS_CHICK,	   /* chick yellow on white feathers + red wattle, no layer */
	BIS_LIGHTS,	   /* layer pixels kept where the jar pixel is solid; no jar colour */
	BIS_OWN,	   /* byte copy of our own file */
	BIS_MASK,	   /* layer pixels kept only over solid jar pixels, jar elsewhere */
};

/* Layer paths are relative to <assets>/seasonal/; the beta-layers ones are
 * the approved raws byte for byte. */
#define BL "beta-layers/christmas/"
#define BLE "beta-layers/easter/"

const struct bi_season_row bi_season_rows[BI_SEASON_ROWS] = {
	/* December (christmas), approved ALLOUT-BETA 2026-11-24 */
	{"christmas/terrain/81.png", BIS_SRC_TERRAIN, 81, BIS_OVER, BL "terrain_81_door_wreath.png", 0,
	 "606f7d112372edc8fa61523916f3e9856ee98d545041c67935765e65f35cd4e6"},
	{"christmas/terrain/82.png", BIS_SRC_TERRAIN, 82, BIS_OVER, BL "terrain_82_iron_door_holly.png", 0,
	 "dd01fd97f6c73e0949d49fa3e02376ddb68e6ab0a22ffc6bb74d48bb67377082"},
	{"christmas/terrain/84.png", BIS_SRC_TERRAIN, 84, BIS_OVER, BL "terrain_84_trapdoor_ribbon.png", 0,
	 "240968bc9b9b13badeaaa6b439bdf346809b0ebac28400b1c500fe23e5c99025"},
	{"christmas/terrain/8.png", BIS_SRC_TERRAIN, 8, BIS_OVER, BL "terrain_8_tnt_side_ribbon.png", 0,
	 "6c186716593809e3f4a9df007d55c91cad2103f5c97f4cb05219c300ae1a5160"},
	{"christmas/terrain/9.png", BIS_SRC_TERRAIN, 9, BIS_OVER, BL "terrain_9_tnt_top_ribbon.png", 0,
	 "df366b577090f2b99d69065f74ca1e9e52238175dc33b93494e872221e01efc2"},
	{"christmas/terrain/49.png", BIS_SRC_TERRAIN, 49, BIS_OVER, BL "terrain_49_glass_frost.png", 0,
	 "6b7bcd8b2dc0b2a45cc5f720edf02d01c279f4de26c4996c85ba1fcc99e223b0"},
	{"christmas/terrain/35.png", BIS_SRC_TERRAIN, 35, BIS_OVER, BL "terrain_35_bookshelf_garland.png", 0,
	 "091bf3281d4ff1b5be0162e8c6574405c355dd9b3a1e242bba2f4065692d15df"},
	{"christmas/terrain/121.png", BIS_SRC_TERRAIN, 121, BIS_OVER, BL "terrain_121_cake_holly.png", 0,
	 "2918c9d4fdfc66d323eaff8cc12251353875fd01f3fb2fb889dd70e974bf52b0"},
	/* round 2 (lead ruling): the decorated spruce sapling; a bauble is kept
	 * only where the player's sapling pixel is solid */
	{"christmas/terrain/63.png", BIS_SRC_TERRAIN, 63, BIS_MASK, BL "terrain_63_sapling_star_baubles.png", 0,
	 "4d9a1b41c7fa3df7940e5b1b757958dcc9b4d5085751c6245cecde8448f3c5a4"},
	{"christmas/terrain/25.png", BIS_SRC_TERRAIN, 25, BIS_RED, BL "terrain_25_chest_top_present_ribbon.png", 1,
	 "1fcc8b74b70cf61dae87b989db7826d0464b1928be776fc521ed68cb256a9194"},
	{"christmas/terrain/26.png", BIS_SRC_TERRAIN, 26, BIS_RED, BL "terrain_26_chest_side_present_ribbon.png", 1,
	 "c76e4e92b46cd5b13e47733317969c3961c3e64646d9139e4496fc2d9ed5d2e1"},
	{"christmas/terrain/27.png", BIS_SRC_TERRAIN, 27, BIS_RED, BL "terrain_27_chest_front_present_ribbon.png", 1,
	 "44047f5aaeef62010e7a7b0ee0cc678c638d67ac25ca1bbe090089ecd57b8f1d"},
	{"christmas/terrain/41.png", BIS_SRC_TERRAIN, 41, BIS_RED, BL "terrain_41_chest_double_front_left_present_ribbon.png", 1,
	 "5d769ca0e73ccdb43f45a490752f84a4caaa247287704ce3bc9b58993395289a"},
	{"christmas/terrain/42.png", BIS_SRC_TERRAIN, 42, BIS_RED, BL "terrain_42_chest_double_front_right_present_ribbon.png", 1,
	 "4de97ce10dea2db5d345ef28a121e31086f81463107107d9757de9ad87748b72"},
	{"christmas/terrain/57.png", BIS_SRC_TERRAIN, 57, BIS_RED, BL "terrain_57_chest_double_back_left_present_ribbon.png", 1,
	 "b337f97344e80da497ac4826aa87de56b238336e1d59613232e64ef4cb3aa919"},
	{"christmas/terrain/58.png", BIS_SRC_TERRAIN, 58, BIS_RED, BL "terrain_58_chest_double_back_right_present_ribbon.png", 1,
	 "b337f97344e80da497ac4826aa87de56b238336e1d59613232e64ef4cb3aa919"},
	{"christmas/terrain-lights/52.png", BIS_SRC_TERRAIN, 52, BIS_LIGHTS, BL "terrain_52_leaf_lights.png", 0,
	 "43dbfbb42bad15a56da6a4f1d13dd6aec7cf1a399ff233bd6f1033f2a0d7e5ef"},
	{"christmas/terrain-lights/53.png", BIS_SRC_TERRAIN, 53, BIS_LIGHTS, BL "terrain_53_leaf_lights.png", 0,
	 "43dbfbb42bad15a56da6a4f1d13dd6aec7cf1a399ff233bd6f1033f2a0d7e5ef"},
	{"christmas/terrain-lights/132.png", BIS_SRC_TERRAIN, 132, BIS_LIGHTS, BL "terrain_132_leaf_lights.png", 0,
	 "875fb5998d84bfea2d39c3cd72b5a0c2aa8d840fde610f92c79a5b35031f0e60"},
	{"christmas/terrain-lights/133.png", BIS_SRC_TERRAIN, 133, BIS_LIGHTS, BL "terrain_133_leaf_lights.png", 0,
	 "875fb5998d84bfea2d39c3cd72b5a0c2aa8d840fde610f92c79a5b35031f0e60"},
	/* Easter Sunday .. Octave Sunday (easter), approved EV-01..EV-16 */
	{"easter/terrain/25.png", BIS_SRC_TERRAIN, 25, BIS_STRAW, BLE "terrain_25_chest_top_basket_eggs.png", 2,
	 "4f6075b421b8fb069a54534d77cc547b57b565641f1fad7051194b9f080f0281"},
	{"easter/terrain/26.png", BIS_SRC_TERRAIN, 26, BIS_STRAW, NULL, 2, NULL},
	{"easter/terrain/27.png", BIS_SRC_TERRAIN, 27, BIS_STRAW, BLE "terrain_27_chest_front_basket_bow.png", 2,
	 "98d842e0b89f30513b75ea504ff30cd7a40fa0db3c5d4be4a064335567d2b3d5"},
	{"easter/terrain/41.png", BIS_SRC_TERRAIN, 41, BIS_STRAW, BLE "terrain_41_chest_double_front_left_basket_bow.png", 2,
	 "4d214a4348db22a95c4cf1cfe9fd1f19b2c6a2421f7a9744b3f2f242a811a977"},
	{"easter/terrain/42.png", BIS_SRC_TERRAIN, 42, BIS_STRAW, BLE "terrain_42_chest_double_front_right_basket_bow.png", 2,
	 "3d513931dddc22925844ab14bf14d3faaba45ddf5795d46e3d54649d28c8a8e8"},
	{"easter/terrain/57.png", BIS_SRC_TERRAIN, 57, BIS_STRAW, NULL, 2, NULL},
	{"easter/terrain/58.png", BIS_SRC_TERRAIN, 58, BIS_STRAW, NULL, 2, NULL},
	{"easter/terrain/80.png", BIS_SRC_TERRAIN, 80, BIS_OVER, BLE "terrain_80_torch_paschal_candle.png", 0,
	 "e695ebc8556e707d24ed94eeb4b7140badf435bebd7c760de213f8a594b865e0"},
	{"easter/terrain/81.png", BIS_SRC_TERRAIN, 81, BIS_OVER, BLE "terrain_81_door_palm_cross.png", 0,
	 "1055cc7aa91c476941d903e07e919d0d08268db441fbf8cc722095085f418de5"},
	{"easter/terrain-lights/52.png", BIS_SRC_TERRAIN, 52, BIS_LIGHTS, BLE "terrain_52_leaf_blossom.png", 0,
	 "4497c61a1e5158a35b47e9a4b1817d7d9fc4a7d1ac1dbe645752d6530f33389f"},
	{"easter/terrain-lights/53.png", BIS_SRC_TERRAIN, 53, BIS_LIGHTS, BLE "terrain_53_leaf_blossom.png", 0,
	 "0fe604ab3ae09955aa7e1385408dda7743e64b77e2a1fdae50bf946a05731c4b"},
	/* Palm Sunday .. Holy Saturday (holyweek): palm door + hot cross bun */
	{"holyweek/terrain/81.png", BIS_SRC_TERRAIN, 81, BIS_OVER, BLE "terrain_81_door_palm_cross.png", 0,
	 "1055cc7aa91c476941d903e07e919d0d08268db441fbf8cc722095085f418de5"},
	/* items */
	{"christmas/items/151.png", BIS_SRC_ITEMS, 151, BIS_RED_CART, BL "items_151_minecart_present_ribbon.png", 0,
	 "cf0f4955f2912038366ca2a4ffa75f366e7220bed72be0d16f40e5ca674ca543"},
	/* whole sheets */
	{"christmas/art/kz.png", BIS_SRC_KZ, 0, BIS_OVER, BL "art_kz_santa_hats.png", 0,
	 "f44beeda0c3cf53eddceec08ff2b68129988cb3133cb7afea5cc3566a49cd88d"},
	{"easter/art/kz.png", BIS_SRC_KZ, 0, BIS_OVER, BLE "art_kz_bunny_and_tomb.png", 0,
	 "b74fac457539ca7292217db9e38302312181ba81d35b6325ee73e68eb808365f"},
	{"easter/mob/sheep_fur.png", BIS_SRC_FUR, 0, BIS_OVER, BLE "mob_sheep_fur_lamb_bow_bell.png", 0,
	 "a199a35f8b6228952507f3eff28e214fb05e15118539367d15b700a5738e93f8"},
	{"easter/mob/chicken.png", BIS_SRC_CHICKEN, 0, BIS_CHICK, NULL, 0, NULL},
	/* our own files (explicit replacements, nothing from the jar) */
	{"christmas/items/41.png", BIS_SRC_NONE, 16, BIS_OWN, BL "items_41_gingerbread_FULL.png", 0,
	 "7103278aefbec448cb1e93769d2d8fc03a6572b974464adf73081f5012b708a1"},
	{"halloween/moon.png", BIS_SRC_NONE, 32, BIS_OWN, "halloween/moon.png", 0,
	 "2369c7fb0c575c23f6e334e66f498cffd04855d4ba3d2bc495119fdd4344ba2c"},
	{"easter/terrain/12.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "terrain_12_easter_lily_FULL.png", 0,
	 "2c1fd1e2e7af58cf9900635d7a040e38f17b7c34c8037c691ba9578177f2223d"},
	{"easter/terrain/13.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "terrain_13_daffodil_FULL.png", 0,
	 "5cceaf39302feed15ee54123976105406a4087b8f249a0e5c7a648b7fbbefd99"},
	{"easter/terrain-lights/0.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "terrain_0_grass_flowers.png", 0,
	 "86d7b9d2f026e5c2f990a95011d896977250935bc926d1bd739fb4e48a6dc2a6"},
	{"easter/items/12.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "items_12_painted_egg_FULL.png", 0,
	 "875804eb78068e7a196c34b10dcf9ce1bf4851c257f4839f22038167a6834717"},
	{"easter/items/41.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "items_41_hot_cross_bun_FULL.png", 0,
	 "aee30d4ec6f7e20f3ab137e50cf70364b5518f4ac944b5ae520b54037aea4026"},
	{"easter/sun.png", BIS_SRC_NONE, 32, BIS_OWN, BLE "terrain_sun_sunrise_FULL.png", 0,
	 "d6555fddb16356735e79a7d66087a1f28ed5688673106eebfa384e964eed3046"},
	{"holyweek/items/41.png", BIS_SRC_NONE, 16, BIS_OWN, BLE "items_41_hot_cross_bun_FULL.png", 0,
	 "aee30d4ec6f7e20f3ab137e50cf70364b5518f4ac944b5ae520b54037aea4026"},
};

#undef BL
#undef BLE

/* ---- integer pixel rules ---------------------------------------------------- */

static const uint8_t k_red[3] = {200, 45, 40};
static const uint8_t k_straw[3] = {222, 186, 112};
static const uint8_t k_down[3] = {250, 222, 96};

static uint32_t lum_of(const uint8_t* p) { /* thousandths, 0..255000 */
	return 299u * p[0] + 587u * p[1] + 114u * p[2];
}

static uint8_t max3(const uint8_t* p) {
	uint8_t m = p[0] > p[1] ? p[0] : p[1];
	return m > p[2] ? m : p[2];
}
static uint8_t min3(const uint8_t* p) {
	uint8_t m = p[0] < p[1] ? p[0] : p[1];
	return m < p[2] ? m : p[2];
}

static bool sel_opaque(const uint8_t* p) {
	return p[3] > 128;
}
static bool sel_cart(const uint8_t* p) { /* the brown chest pixels */
	unsigned mx = max3(p), mn = min3(p);
	return p[3] > 128 && (mx - mn) * 10u > 3u * (mx ? mx : 1u)
		&& lum_of(p) > 60000u;
}
static bool sel_chick(const uint8_t* p) { /* white feathers + red wattle */
	unsigned mx = max3(p), mn = min3(p);
	bool white = mx - mn < 40u && lum_of(p) > 110000u;
	bool red = p[0] > 120 && p[1] < 80 && p[2] < 80;
	return p[3] > 128 && (white || red);
}

static int cmp_u32(const void* a, const void* b) {
	uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
	return x < y ? -1 : x > y;
}

/* Recolour the selected pixels of a w x h region (row stride `stride` bytes)
 * to `c` x the pixel's brightness / the region's median brightness, clamped
 * to 0.45..1.25 (x the weave for straw). Alpha and unselected pixels stay.
 * False only when the median scratch cannot be allocated. */
static bool tint_region(uint8_t* px, unsigned w, unsigned h, size_t stride,
						bool (*sel)(const uint8_t*), const uint8_t c[3],
						bool weave) {
	uint32_t* lums = malloc((size_t)w * h * sizeof(uint32_t));
	if(!lums)
		return false;
	size_t n = 0;
	for(unsigned y = 0; y < h; y++)
		for(unsigned x = 0; x < w; x++) {
			const uint8_t* p = px + y * stride + x * 4u;
			if(sel(p))
				lums[n++] = lum_of(p);
		}
	if(n == 0) {
		free(lums);
		return true; /* nothing selected: unchanged */
	}
	qsort(lums, n, sizeof(*lums), cmp_u32);
	/* ref2 = 2 x median (the two middle values summed when n is even) */
	uint64_t ref2 = n % 2 ? 2ull * lums[n / 2] : (uint64_t)lums[n / 2 - 1] + lums[n / 2];
	free(lums);
	if(ref2 == 0)
		ref2 = 1;
	for(unsigned y = 0; y < h; y++)
		for(unsigned x = 0; x < w; x++) {
			uint8_t* p = px + y * stride + x * 4u;
			if(!sel(p))
				continue;
			uint64_t l2 = 2ull * lum_of(p), fn, fd;
			if(l2 * 100u < 45u * ref2) {
				fn = 45;
				fd = 100;
			} else if(l2 * 100u > 125u * ref2) {
				fn = 125;
				fd = 100;
			} else {
				fn = l2;
				fd = ref2;
			}
			uint64_t wv = 100;
			if(weave)
				wv = (x + 2u * ((y / 2u) % 2u)) % 4u == 0 ? 80u : y % 2u == 0 ? 106u : 96u;
			uint64_t den = fd * 100u;
			for(int k = 0; k < 3; k++) {
				uint64_t v = (2u * c[k] * fn * wv + den) / (2u * den);
				p[k] = (uint8_t)(v > 255u ? 255u : v);
			}
		}
	return true;
}

/* Integer Porter-Duff source-over, straight alpha. la == 0 keeps the jar
 * pixel bit for bit; la == 255 is the layer pixel. */
static void over_px(uint8_t* d, const uint8_t* l) {
	uint32_t la = l[3], sa = d[3];
	if(la == 0)
		return;
	if(la == 255) {
		memcpy(d, l, 4);
		return;
	}
	uint32_t oa_num = la * 255u + sa * (255u - la);
	if(oa_num == 0) {
		memset(d, 0, 4);
		return;
	}
	for(int k = 0; k < 3; k++)
		d[k] = (uint8_t)((l[k] * la * 255u + d[k] * sa * (255u - la) + oa_num / 2u)
						 / oa_num);
	d[3] = (uint8_t)((oa_num + 127u) / 255u);
}

/* ---- files -------------------------------------------------------------------- */

static bool path_join(char* out, size_t len, const char* a, const char* b) {
	int n = snprintf(out, len, "%s/%s", a, b);
	return n >= 0 && (size_t)n < len;
}

/* Write `n` bytes to staging/seasonal/<rel>. False on any write error. */
static bool write_out(const char* staging, const char* rel, const uint8_t* data,
					  size_t n) {
	char path[BI_PATH_MAX], sub[BI_PATH_MAX];
	if(!path_join(sub, sizeof(sub), "seasonal", rel)
	   || !path_join(path, sizeof(path), staging, sub))
		return false;
	char parent[BI_PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", path);
	char* slash = strrchr(parent, '/');
	if(slash) {
		*slash = '\0';
		if(!bi_mkdirs(parent))
			return false;
	}
	FILE* f = fopen(path, "wb");
	if(!f)
		return false;
	bool ok = fwrite(data, 1, n, f) == n;
	if(fclose(f) != 0)
		ok = false;
	if(!ok)
		remove(path);
	return ok;
}

/* PNGs are encoded by the shared png_write.c encoder (zlib, never lodepng:
 * see png_write.h); the same bytes the importer's own copy produced. */

/* Encode w x h RGBA8 and write it. *oom when memory ran out. */
static bool write_png(const char* staging, const char* rel, const uint8_t* rgba,
					  unsigned w, unsigned h, bool* oom) {
	size_t len = 0;
	uint8_t* png = png_encode_rgba8(rgba, w, h, &len, oom);
	if(!png)
		return false;
	bool ok = write_out(staging, rel, png, len);
	free(png);
	return ok;
}

/* Reads a whole file of at most `cap` bytes. NULL with why set.
 * Round 2 (Astra r1): an allocation failure ANYWHERE on the read path is
 * *oom, which fails the whole import (never a silently skipped look): our
 * own malloc, and ENOMEM from stat / fopen / fread (libc allocates there:
 * newlib's FILE in fopen, the stream buffer, libfat's caches). Any other
 * error (missing file, the card) skips only this look, logged by the
 * caller with the reason. */
static bool enomem(int e, bool* oom, const char** why) {
	if(e != ENOMEM)
		return false;
	*oom = true;
	*why = "no memory";
	return true;
}

static uint8_t* read_file(const char* path, size_t cap, size_t* n, bool* oom,
						  const char** why) {
	*n = 0;
	struct stat st;
	errno = 0;
	if(stat(path, &st) != 0) {
		if(!enomem(errno, oom, why))
			*why = errno == ENOENT ? "missing" : "unreadable (stat failed)";
		return NULL;
	}
	if(!S_ISREG(st.st_mode)) {
		*why = "not a file";
		return NULL;
	}
	if(st.st_size <= 0 || (unsigned long long)st.st_size > cap) {
		*why = "size out of range";
		return NULL;
	}
	uint8_t* buf = malloc((size_t)st.st_size);
	if(!buf) {
		*oom = true;
		*why = "no memory";
		return NULL;
	}
	errno = 0;
	FILE* f = fopen(path, "rb");
	if(!f) {
		int e = errno;
		free(buf);
		if(!enomem(e, oom, why))
			*why = "unreadable (open failed)";
		return NULL;
	}
	errno = 0;
	size_t got = fread(buf, 1, (size_t)st.st_size, f);
	int e = errno;
	fclose(f);
	if(got != (size_t)st.st_size) {
		free(buf);
		if(!enomem(e, oom, why))
			*why = "unreadable (short read)";
		return NULL;
	}
	*n = (size_t)st.st_size;
	return buf;
}

/* Our files are used only when their bytes are exactly the approved file
 * (sha256 from the table, checked by test_beta_import_season against the
 * shipped bytes and the provenance manifest). So a damaged or replaced file
 * on the card is a skipped look, and a decode failure of a file that passed
 * the hash can only be memory. */
static bool approved(const uint8_t* d, size_t n, const char* hex) {
	bi_sha256 s;
	bi_sha256_init(&s);
	bi_sha256_update(&s, d, n);
	uint8_t sum[32];
	bi_sha256_final(&s, sum);
	char got[65];
	for(int i = 0; i < 32; i++)
		snprintf(got + 2 * i, 3, "%02x", sum[i]);
	return hex && strcmp(got, hex) == 0;
}

/* Encoded-size cap for a w x h file of ours: any 8-bit RGBA PNG, even
 * stored (uncompressed), plus chunk overhead. */
static size_t own_cap(unsigned w, unsigned h) {
	return (size_t)w * h * 4u + h + 8192u;
}

/* An approved file's bytes, or NULL with why (*oom: no memory). */
static uint8_t* read_approved(const char* path, unsigned w, unsigned h,
							  const char* hex, size_t* n, bool* oom,
							  const char** why) {
	uint8_t* bytes = read_file(path, own_cap(w, h), n, oom, why);
	if(bytes && !approved(bytes, *n, hex)) {
		free(bytes);
		bytes = NULL;
		*n = 0;
		*why = "not the approved file (damaged or replaced)";
	}
	return bytes;
}

/* A layer of exactly w x h, RGBA8. NULL with why set (*oom: no memory). */
static uint8_t* read_layer(const char* path, unsigned w, unsigned h,
						   const char* hex, bool* oom, const char** why) {
	size_t n = 0;
	uint8_t* bytes = read_approved(path, w, h, hex, &n, oom, why);
	if(!bytes)
		return NULL;
	unsigned char* px = NULL;
	unsigned ow = 0, oh = 0;
	unsigned err = lodepng_decode32(&px, &ow, &oh, bytes, n);
	free(bytes);
	if(err || !px || ow != w || oh != h) {
		/* approved bytes: a w x h PNG by the test; only memory can fail */
		free(px);
		*oom = true;
		*why = "no memory";
		return NULL;
	}
	return px;
}

/* ---- the step ----------------------------------------------------------------- */

static void log_skip(const char* rel, const char* layer, const char* why) {
	fprintf(stderr, "[beta_import] holiday look seasonal/%s skipped: %s %s\n",
			rel, layer ? layer : "", why);
}

struct bis_run {
	const char* staging;
	const char* layers; /* <assets>/seasonal */
	bi_ctx* ctx;
	uint64_t written;
	int done, total;
	bool oom;
	bool io_fail;
	char fail_rel[96];
};

static void step(struct bis_run* r) {
	bi_progress_step(r->ctx, ++r->done);
}

/* Rows [a, b) share a group (or b = a + 1): every layer of the group is read
 * first; if one is unusable none of the group is written. */
static bool do_tiles(struct bis_run* r, const uint8_t* sheet, size_t a, size_t b) {
	enum { MAXG = 8 };
	uint8_t* lay[MAXG] = {0};
	bool usable = b - a <= MAXG;
	const char* why = "group too large";
	char bad_layer[BI_PATH_MAX] = "";
	for(size_t i = a; usable && i < b; i++) {
		if(!bi_season_rows[i].layer)
			continue;
		char p[BI_PATH_MAX];
		if(!path_join(p, sizeof(p), r->layers, bi_season_rows[i].layer)) {
			why = "path too long";
			usable = false;
			break;
		}
		lay[i - a] = read_layer(p, 16, 16, bi_season_rows[i].sha256, &r->oom, &why);
		if(!lay[i - a]) {
			snprintf(bad_layer, sizeof(bad_layer), "%s", bi_season_rows[i].layer);
			usable = false;
		}
	}
	if(r->oom) { /* no memory is never a skipped look: the import fails */
		for(size_t i = 0; i < MAXG; i++)
			free(lay[i]);
		snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", bi_season_rows[a].out);
		return false;
	}
	bool ok = true;
	for(size_t i = a; i < b; i++) {
		const struct bi_season_row* row = &bi_season_rows[i];
		if(!usable) {
			log_skip(row->out, bad_layer, why);
			step(r);
			continue;
		}
		if(!ok || bi_cancel_requested(r->ctx))
			break;
		uint8_t tile[16 * 16 * 4];
		unsigned tx = (row->index % 16u) * 16u, ty = (row->index / 16u) * 16u;
		for(unsigned y = 0; y < 16; y++)
			memcpy(tile + y * 64u, sheet + ((ty + y) * 256u + tx) * 4u, 64);
		const uint8_t* l = lay[i - a];
		bool tinted = true;
		switch(row->rule) {
			case BIS_RED: tinted = tint_region(tile, 16, 16, 64, sel_opaque, k_red, false); break;
			case BIS_RED_CART: tinted = tint_region(tile, 16, 16, 64, sel_cart, k_red, false); break;
			case BIS_STRAW: tinted = tint_region(tile, 16, 16, 64, sel_opaque, k_straw, true); break;
			default: break;
		}
		if(!tinted) {
			r->oom = true;
			ok = false;
			snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
			break;
		}
		if(row->rule == BIS_LIGHTS) {
			unsigned kept = 0;
			for(size_t k = 0; k < 16u * 16u; k++) {
				bool keep = l[k * 4 + 3] > 128 && tile[k * 4 + 3] > 128;
				if(keep) {
					memcpy(tile + k * 4, l + k * 4, 4);
					kept++;
				} else {
					memset(tile + k * 4, 0, 4);
				}
			}
			if(kept == 0) { /* the jar's leaf has no solid pixel under a light */
				log_skip(row->out, row->layer, "no light lands on a solid leaf pixel");
				step(r);
				continue;
			}
		} else if(row->rule == BIS_MASK) {
			for(size_t k = 0; k < 16u * 16u; k++)
				if(l[k * 4 + 3] > 128 && tile[k * 4 + 3] > 128)
					memcpy(tile + k * 4, l + k * 4, 4);
		} else if(l) {
			for(size_t k = 0; k < 16u * 16u; k++)
				over_px(tile + k * 4, l + k * 4);
		}
		if(!write_png(r->staging, row->out, tile, 16, 16, &r->oom)) {
			if(!r->oom)
				r->io_fail = true;
			snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
			ok = false;
			break;
		}
		r->written |= 1ull << i;
		step(r);
	}
	for(size_t i = 0; i < MAXG; i++)
		free(lay[i]);
	return ok;
}

/* A whole staged sheet (kz, sheep_fur, chicken), composed in place. */
static bool do_whole(struct bis_run* r, uint8_t* sheet, size_t i) {
	const struct bi_season_row* row = &bi_season_rows[i];
	unsigned w = k_src[row->src].w, h = k_src[row->src].h;
	if(row->rule == BIS_CHICK) {
		if(!tint_region(sheet, w, h, (size_t)w * 4u, sel_chick, k_down, false)) {
			r->oom = true;
			snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
			return false;
		}
	} else {
		char p[BI_PATH_MAX];
		const char* why = "path too long";
		uint8_t* l = path_join(p, sizeof(p), r->layers, row->layer)
			? read_layer(p, w, h, row->sha256, &r->oom, &why)
			: NULL;
		if(!l) {
			if(r->oom) {
				snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
				return false;
			}
			log_skip(row->out, row->layer, why);
			step(r);
			return true;
		}
		for(size_t k = 0; k < (size_t)w * h; k++)
			over_px(sheet + k * 4, l + k * 4);
		free(l); /* before the encode: the sheet + encoder only */
	}
	if(!write_png(r->staging, row->out, sheet, w, h, &r->oom)) {
		if(!r->oom)
			r->io_fail = true;
		snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
		return false;
	}
	r->written |= 1ull << i;
	step(r);
	return true;
}

static bool do_own(struct bis_run* r, size_t i) {
	const struct bi_season_row* row = &bi_season_rows[i];
	char p[BI_PATH_MAX];
	const char* why = "path too long";
	size_t n = 0;
	uint8_t* bytes = path_join(p, sizeof(p), r->layers, row->layer)
		? read_approved(p, row->index, row->index, row->sha256, &n, &r->oom, &why)
		: NULL;
	if(!bytes) {
		if(r->oom) {
			snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
			return false;
		}
		log_skip(row->out, row->layer, why);
		step(r);
		return true;
	}
	bool ok = write_out(r->staging, row->out, bytes, n);
	free(bytes);
	if(!ok) {
		r->io_fail = true;
		snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", row->out);
		return false;
	}
	r->written |= 1ull << i;
	step(r);
	return true;
}

/* A staged jar sheet at its canonical size. It passed png_validate moments
 * ago, so a failure here is memory (or the card): the import fails. */
static uint8_t* staged_sheet(struct bis_run* r, int src) {
	char p[BI_PATH_MAX];
	size_t dw = 0, dh = 0;
	enum tex_png_decode_status ds;
	uint8_t* sheet = NULL;
	if(path_join(p, sizeof(p), r->staging, k_src[src].rel))
		sheet = tex_png_decode32_bounded(p, k_src[src].w, k_src[src].h, &dw, &dh,
										 &ds);
	if(!sheet || dw != k_src[src].w || dh != k_src[src].h) {
		free(sheet);
		r->oom = true;
		snprintf(r->fail_rel, sizeof(r->fail_rel), "%s", k_src[src].rel);
		return NULL;
	}
	return sheet;
}

/* Round 3 (Astra r2): is <path> a folder? An allocation failure while
 * asking (ENOMEM from stat) is not "no folder": it must fail the import,
 * never publish a pack without its holiday looks. */
enum dir_probe { DIR_YES, DIR_NO, DIR_OOM };
static enum dir_probe probe_dir(const char* path) {
	struct stat st;
	errno = 0;
	if(stat(path, &st) != 0)
		return errno == ENOMEM ? DIR_OOM : DIR_NO;
	return S_ISDIR(st.st_mode) ? DIR_YES : DIR_NO;
}

/* The bundled layer folder: <assets>/seasonal/beta-layers, else (Wii, app
 * home) assets/seasonal/beta-layers -- the gui_2 / anim fallback order. */
static enum dir_probe layer_root(const char* assets, char* out, size_t len) {
	char p[BI_PATH_MAX];
	if(assets && path_join(out, len, assets, "seasonal")
	   && path_join(p, sizeof(p), out, "beta-layers")) {
		enum dir_probe d = probe_dir(p);
		if(d != DIR_NO)
			return d;
	}
#ifdef PLATFORM_WII
	if(assets && strcmp(assets, storage_file(STORAGE_ASSETS)) == 0
	   && path_join(out, len, "assets", "seasonal")
	   && path_join(p, sizeof(p), out, "beta-layers")) {
		enum dir_probe d = probe_dir(p);
		if(d != DIR_NO)
			return d;
	}
#endif
	return DIR_NO;
}

enum bi_season_result bi_season_compose(const char* staging, bi_ctx* ctx,
										uint64_t* written) {
	*written = 0;
	char layers[BI_PATH_MAX];
	enum dir_probe found = layer_root(ctx->assets_dir, layers, sizeof(layers));
	if(found == DIR_OOM) {
		bi_progress_set(ctx, BI_FAILED, 0, BI_SEASON_ROWS,
						"Not enough memory for the holiday looks "
						"(seasonal/beta-layers).");
		return BI_SEASON_FAILED;
	}
	if(found == DIR_NO) {
		fprintf(stderr, "[beta_import] no bundled seasonal/beta-layers: the "
				"pack gets no holiday looks\n");
		return BI_SEASON_OK;
	}
	struct bis_run r = {staging, layers, ctx, 0, 0, BI_SEASON_ROWS, false, false, ""};
	bi_progress_set(ctx, BI_TEXTURES, 0, r.total, "Adding holiday looks");
	bool ok = true;
	/* One staged source at a time, in table order. */
	for(int src = BIS_SRC_NONE; ok && src < BIS_SRC_COUNT; src++) {
		bool any = false;
		for(size_t i = 0; i < BI_SEASON_ROWS; i++)
			any |= bi_season_rows[i].src == src;
		if(!any)
			continue;
		/* Tiles cut from one decode of the sheet; a whole sheet is composed
		 * in place, so it is decoded again for each of its rows. */
		bool tiles = src == BIS_SRC_TERRAIN || src == BIS_SRC_ITEMS;
		uint8_t* sheet = tiles ? staged_sheet(&r, src) : NULL;
		if(tiles && !sheet) {
			ok = false;
			break;
		}
		for(size_t i = 0; ok && i < BI_SEASON_ROWS;) {
			if(bi_season_rows[i].src != src) {
				i++;
				continue;
			}
			if(bi_cancel_requested(ctx)) {
				ok = false;
				break;
			}
			size_t j = i + 1;
			if(bi_season_rows[i].group)
				while(j < BI_SEASON_ROWS && bi_season_rows[j].src == src
					  && bi_season_rows[j].group == bi_season_rows[i].group)
					j++;
			if(src == BIS_SRC_NONE)
				ok = do_own(&r, i);
			else if(src == BIS_SRC_TERRAIN || src == BIS_SRC_ITEMS)
				ok = do_tiles(&r, sheet, i, j);
			else {
				uint8_t* whole = staged_sheet(&r, src);
				ok = whole && do_whole(&r, whole, i);
				free(whole);
			}
			i = j;
		}
		free(sheet);
	}
	*written = r.written;
	if(bi_cancel_requested(ctx))
		return BI_SEASON_CANCELLED;
	if(!ok) {
		char msg[160];
		snprintf(msg, sizeof(msg),
				 r.io_fail ? storage_message("Can't write the holiday looks "
											 "(%s) to the SD card.",
											 "Can't write the holiday looks "
											 "(%s) to the USB drive.")
						   : "Not enough memory for the holiday looks (%s).",
				 r.fail_rel);
		bi_progress_set(ctx, BI_FAILED, r.done, r.total, msg);
		return BI_SEASON_FAILED;
	}
	return BI_SEASON_OK;
}

bool bi_season_validate(const char* staging, uint64_t written, char* why,
						size_t why_len) {
	for(size_t i = 0; i < BI_SEASON_ROWS; i++) {
		if(!(written >> i & 1u))
			continue;
		char sub[BI_PATH_MAX], full[BI_PATH_MAX];
		struct stat st;
		if(!path_join(sub, sizeof(sub), "seasonal", bi_season_rows[i].out)
		   || !path_join(full, sizeof(full), staging, sub) || stat(full, &st) != 0
		   || !S_ISREG(st.st_mode) || st.st_size <= 0) {
			snprintf(why, why_len, "seasonal/%s", bi_season_rows[i].out);
			return false;
		}
	}
	return true;
}

/* ---- Read-only in-memory holiday fallback for upgraded / PC Beta packs ---- */

static bool bi_eq_ci(const char* a, const char* b) {
	for(; *a && *b; a++, b++)
		if(tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return false;
	return !*a && !*b;
}

static bool bi_pfx_ci(const char* s, const char* pfx) {
	for(; *pfx; s++, pfx++)
		if(tolower((unsigned char)*s) != tolower((unsigned char)*pfx))
			return false;
	return true;
}

struct bi_jscan {
	FILE* f;
	uint8_t buf[1024];
	size_t pos, len, total;
	bool eof;
};

static int bi_jnext(struct bi_jscan* s) {
	if(s->eof)
		return EOF;
	if(s->pos >= s->len) {
		if(s->total >= 2u * 1024u * 1024u) {
			s->eof = true;
			return EOF;
		}
		s->len = fread(s->buf, 1, sizeof(s->buf), s->f);
		s->pos = 0;
		s->total += s->len;
		if(s->len == 0) {
			s->eof = true;
			return EOF;
		}
	}
	return s->buf[s->pos++];
}

/* Consume a JSON string after its opening '"' and store its ASCII prefix in
 * out[0..cap-1]. Always consumes through the matching closing '"' or EOF. */
static bool bi_jstring(struct bi_jscan* s, char* out, size_t cap) {
	size_t n = 0;
	for(;;) {
		int c = bi_jnext(s);
		if(c == EOF)
			return false;
		if(c == '"')
			break;
		if(c == '\\') {
			c = bi_jnext(s);
			if(c == EOF)
				return false;
			if(c == 'u') {
				for(int k = 0; k < 4; k++)
					if(bi_jnext(s) == EOF)
						return false;
				c = '?';
			}
		}
		if(n + 1 < cap)
			out[n++] = (char)c;
	}
	if(cap > 0)
		out[n] = '\0';
	return true;
}

static bool bi_scan_beta_manifest(const char* pack_root, bool* is_beta_out,
								  bool* has_season_out) {
	*is_beta_out = false;
	*has_season_out = false;
	if(!pack_root || !pack_root[0])
		return false;
	char path[BI_PATH_MAX];
	if(!path_join(path, sizeof(path), pack_root, BI_MANIFEST))
		return false;
	struct stat st;
	if(stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0
	   || (unsigned long long)st.st_size > 2ull * 1024ull * 1024ull) {
		/* Pre-manifest legacy Beta-1.7.3 / "Beta 1.7.3" folder (e.g. 0.1.0 or
		 * owned_importer.py CLI): detect by canonical folder basename +
		 * terrain.png, without touching custom third-party packs. */
		size_t rlen = strlen(pack_root);
		while(rlen > 0 && (pack_root[rlen - 1] == '/' || pack_root[rlen - 1] == '\\'))
			rlen--;
		const char* base = pack_root + rlen;
		while(base > pack_root && base[-1] != '/' && base[-1] != '\\')
			base--;
		char bname[64];
		size_t blen = (size_t)((pack_root + rlen) - base);
		if(blen > 0 && blen < sizeof(bname)) {
			memcpy(bname, base, blen);
			bname[blen] = '\0';
			if(bi_eq_ci(bname, BI_PACK_NAME) || bi_eq_ci(bname, BI_LEGACY_NAME)) {
				char tp[BI_PATH_MAX], sd[BI_PATH_MAX];
				if(path_join(tp, sizeof(tp), pack_root, "terrain.png")
				   && stat(tp, &st) == 0 && S_ISREG(st.st_mode)) {
					*is_beta_out = true;
					*has_season_out
						= path_join(sd, sizeof(sd), pack_root, "seasonal")
						&& stat(sd, &st) == 0 && S_ISDIR(st.st_mode);
					return true;
				}
			}
		}
		return false;
	}
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	struct bi_jscan s;
	s.f = f;
	s.pos = 0;
	s.len = 0;
	s.total = 0;
	s.eof = false;
	int depth = 0;
	bool have_key = false, expect_val = false;
	bool is_beta = false, has_season = false;
	char key[32] = "";
	int c;
	while((c = bi_jnext(&s)) != EOF) {
		if(c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		if(c == '{') {
			depth++;
			have_key = false;
			expect_val = false;
		} else if(c == '}') {
			if(depth > 0)
				depth--;
			have_key = false;
			expect_val = false;
		} else if(c == '[' || c == ']' || c == ',') {
			have_key = false;
			expect_val = false;
		} else if(c == ':') {
			if(have_key)
				expect_val = true;
		} else if(c == '"') {
			char val[96];
			if(!bi_jstring(&s, val, sizeof(val)))
				break;
			if(expect_val) {
				expect_val = false;
				if(depth == 1) {
					if(strcmp(key, "name") == 0) {
						if(strcmp(val, BI_PACK_DISPLAY) == 0
						   || strncmp(val, BI_PACK_DISPLAY " (",
									  sizeof(BI_PACK_DISPLAY) + 1) == 0)
							is_beta = true;
					} else if(strcmp(key, "folder_name") == 0) {
						if(bi_eq_ci(val, BI_PACK_NAME)
						   || bi_eq_ci(val, BI_LEGACY_NAME)
						   || bi_pfx_ci(val, BI_PACK_NAME "-"))
							is_beta = true;
					}
				} else if(depth == 2) {
					if(strcmp(key, "path") == 0 && bi_pfx_ci(val, "seasonal/"))
						has_season = true;
				}
				have_key = false;
			} else {
				snprintf(key, sizeof(key), "%.31s", val);
				have_key = true;
			}
		} else {
			/* Bare JSON primitive (number, true, false, null). */
			expect_val = false;
			have_key = false;
		}
	}
	fclose(f);
	*is_beta_out = is_beta;
	*has_season_out = has_season;
	return is_beta;
}

bool bi_pack_is_beta_import(const char* pack_root) {
	bool is_beta = false, has_season = false;
	return bi_scan_beta_manifest(pack_root, &is_beta, &has_season) && is_beta;
}

bool bi_pack_needs_season_fallback(const char* pack_root) {
	bool is_beta = false, has_season = false;
	return bi_scan_beta_manifest(pack_root, &is_beta, &has_season)
		&& is_beta && !has_season;
}

static enum bi_season_fb_rule bi_fb_rule_of(unsigned char rule) {
	switch((enum bis_rule)rule) {
		case BIS_OVER: return BI_SFB_OVER;
		case BIS_RED: return BI_SFB_RED;
		case BIS_RED_CART: return BI_SFB_RED_CART;
		case BIS_STRAW: return BI_SFB_STRAW;
		case BIS_CHICK: return BI_SFB_CHICK;
		case BIS_LIGHTS: return BI_SFB_LIGHTS;
		case BIS_OWN: return BI_SFB_OWN;
		case BIS_MASK: return BI_SFB_MASK;
	}
	return BI_SFB_OVER;
}

static bool bi_parse_tile_png(const char* name, unsigned* idx) {
	if(!name || !isdigit((unsigned char)name[0]))
		return false;
	if(name[0] == '0' && isdigit((unsigned char)name[1]))
		return false;
	unsigned v = 0;
	const char* p = name;
	while(isdigit((unsigned char)*p)) {
		v = v * 10u + (unsigned)(*p - '0');
		if(v >= 256u)
			return false;
		p++;
	}
	if(strcmp(p, ".png") != 0)
		return false;
	*idx = v;
	return true;
}

size_t bi_season_fb_tile_rows(const char* season_dir, const char* sub_prefix,
							  struct bi_season_fb_row* out, size_t max) {
	if(!season_dir || !sub_prefix || !out || max == 0)
		return 0;
	char pfx[96];
	int n = snprintf(pfx, sizeof(pfx), "%s/%s/", season_dir, sub_prefix);
	if(n <= 0 || (size_t)n >= sizeof(pfx))
		return 0;
	size_t count = 0;
	for(size_t i = 0; i < BI_SEASON_ROWS && count < max; i++) {
		const struct bi_season_row* r = &bi_season_rows[i];
		if(strncmp(r->out, pfx, (size_t)n) != 0)
			continue;
		unsigned idx = 0;
		if(!bi_parse_tile_png(r->out + n, &idx))
			continue;
		out[count].index = idx;
		out[count].group = r->group;
		out[count].rule = bi_fb_rule_of(r->rule);
		out[count].layer = r->layer;
		out[count].sha256 = r->sha256;
		count++;
	}
	return count;
}

bool bi_season_fb_whole_row(const char* season_dir, const char* sub_path,
							struct bi_season_fb_row* out) {
	if(!season_dir || !sub_path || !out)
		return false;
	char want[128];
	int n = snprintf(want, sizeof(want), "%s/%s", season_dir, sub_path);
	if(n <= 0 || (size_t)n >= sizeof(want))
		return false;
	for(size_t i = 0; i < BI_SEASON_ROWS; i++) {
		const struct bi_season_row* r = &bi_season_rows[i];
		if(strcmp(r->out, want) != 0)
			continue;
		out->index = r->index;
		out->group = r->group;
		out->rule = bi_fb_rule_of(r->rule);
		out->layer = r->layer;
		out->sha256 = r->sha256;
		return true;
	}
	return false;
}

bool bi_season_fb_apply_tile(uint8_t* sheet, size_t width, size_t height,
							 unsigned index, enum bi_season_fb_rule rule,
							 const uint8_t* layer) {
	if(!sheet || width != 256u || height != 256u || index >= 256u)
		return false;
	uint8_t tile[16 * 16 * 4];
	unsigned tx = (index % 16u) * 16u, ty = (index / 16u) * 16u;
	if(rule == BI_SFB_OWN) {
		if(!layer)
			return false;
		memcpy(tile, layer, sizeof(tile));
	} else {
		for(unsigned y = 0; y < 16u; y++)
			memcpy(tile + y * 64u, sheet + ((ty + y) * 256u + tx) * 4u, 64u);
		bool tinted = true;
		switch(rule) {
			case BI_SFB_RED:
				tinted = tint_region(tile, 16, 16, 64, sel_opaque, k_red, false);
				break;
			case BI_SFB_RED_CART:
				tinted = tint_region(tile, 16, 16, 64, sel_cart, k_red, false);
				break;
			case BI_SFB_STRAW:
				tinted = tint_region(tile, 16, 16, 64, sel_opaque, k_straw, true);
				break;
			default: break;
		}
		if(!tinted)
			return false;
		if(rule == BI_SFB_MASK) {
			if(!layer)
				return false;
			for(size_t k = 0; k < 16u * 16u; k++)
				if(layer[k * 4 + 3] > 128 && tile[k * 4 + 3] > 128)
					memcpy(tile + k * 4, layer + k * 4, 4);
		} else if(layer) {
			for(size_t k = 0; k < 16u * 16u; k++)
				over_px(tile + k * 4, layer + k * 4);
		}
	}
	for(unsigned y = 0; y < 16u; y++)
		memcpy(sheet + ((ty + y) * 256u + tx) * 4u, tile + y * 64u, 64u);
	return true;
}

unsigned bi_season_fb_mask_lights(const uint8_t* sheet, size_t width,
								  size_t height, unsigned index,
								  const uint8_t* layer, uint8_t* out_rgba) {
	if(!sheet || !layer || !out_rgba || width != 256u || height != 256u
	   || index >= 256u)
		return 0;
	unsigned tx = (index % 16u) * 16u, ty = (index / 16u) * 16u;
	unsigned kept = 0;
	for(unsigned y = 0; y < 16u; y++) {
		const uint8_t* srow = sheet + ((ty + y) * 256u + tx) * 4u;
		for(unsigned x = 0; x < 16u; x++) {
			size_t k = (size_t)y * 16u + x;
			const uint8_t* l = layer + k * 4u;
			const uint8_t* sp = srow + x * 4u;
			if(l[3] > 128 && sp[3] > 128) {
				memcpy(out_rgba + k * 4u, l, 4);
				kept++;
			} else {
				memset(out_rgba + k * 4u, 0, 4);
			}
		}
	}
	return kept;
}

void bi_season_fb_over_rgba(uint8_t* dst, const uint8_t* layer, size_t pixels) {
	if(!dst || !layer)
		return;
	for(size_t k = 0; k < pixels; k++)
		over_px(dst + k * 4u, layer + k * 4u);
}

bool bi_season_fb_apply_chick(uint8_t* sheet, unsigned w, unsigned h) {
	if(!sheet || w == 0 || h == 0)
		return false;
	return tint_region(sheet, w, h, (size_t)w * 4u, sel_chick, k_down, false);
}

bool bi_season_fb_sha256_ok(const uint8_t* data, size_t n, const char* hex) {
	return data && approved(data, n, hex);
}
