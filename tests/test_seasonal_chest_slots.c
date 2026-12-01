/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-CODE: the 7 Christmas chest tile slots and their normal-look
 * fallback (seasonal_chest_tiles_apply, the pure pixel step the terrain atlas
 * build calls in December).
 *   - the slots are Beta's chest tiles 25/26/27/41/42/57/58 (BlockChest.java)
 *     and their pack-relative files are seasonal/christmas_<tile>.png;
 *   - a full, right-sized set changes EXACTLY those 7 tiles, every other
 *     texel byte-identical;
 *   - a missing tile, a wrong-sized tile or an unusable source image changes
 *     NOTHING (all-or-nothing: no half-festive chest);
 *   - works at 16 px (256 atlas) and an HD 32 px (512 atlas). */
#include "game/seasonal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures;
#define CHECK(c, label)                                                        \
	do {                                                                       \
		if(!(c)) {                                                             \
			printf("FAIL: %s (%s:%d)\n", label, __FILE__, __LINE__);           \
			failures++;                                                        \
		}                                                                      \
	} while(0)

static uint8_t* make_image(size_t side, uint8_t seed) {
	uint8_t* img = malloc(side * side * 4);
	for(size_t k = 0; k < side * side * 4; k++)
		img[k] = (uint8_t)(k * 31u + seed);
	return img;
}

static bool in_chest_tile(size_t side, size_t x, size_t y) {
	size_t t = side / 16;
	unsigned idx = (unsigned)((y / t) * 16 + (x / t));
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++)
		if(seasonal_chest_tile_index[k] == idx)
			return true;
	return false;
}

static void run_size(size_t side) {
	size_t t = side / 16;
	uint8_t* ref = make_image(side, 7);
	uint8_t* img = make_image(side, 7);
	uint8_t* tiles[SEASONAL_CHEST_TILES];
	const uint8_t* ctiles[SEASONAL_CHEST_TILES];
	size_t tw[SEASONAL_CHEST_TILES], th[SEASONAL_CHEST_TILES];
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++) {
		tiles[k] = malloc(t * t * 4);
		memset(tiles[k], (int)(0xA0 + k), t * t * 4);
		ctiles[k] = tiles[k];
		tw[k] = th[k] = t;
	}

	/* Missing one tile -> nothing changes. */
	for(size_t miss = 0; miss < SEASONAL_CHEST_TILES; miss++) {
		const uint8_t* save = ctiles[miss];
		ctiles[miss] = NULL;
		CHECK(!seasonal_chest_tiles_apply(img, side, side, ctiles, tw, th),
			  "partial set refused");
		ctiles[miss] = save;
		CHECK(!memcmp(img, ref, side * side * 4), "partial set: image untouched");
	}
	/* Wrong size (double, half, non-square) -> nothing changes. */
	tw[3] = t * 2; th[3] = t * 2;
	CHECK(!seasonal_chest_tiles_apply(img, side, side, ctiles, tw, th), "2x tile refused");
	tw[3] = t / 2; th[3] = t / 2;
	CHECK(!seasonal_chest_tiles_apply(img, side, side, ctiles, tw, th), "half tile refused");
	tw[3] = t; th[3] = t + 1;
	CHECK(!seasonal_chest_tiles_apply(img, side, side, ctiles, tw, th), "non-square refused");
	th[3] = t;
	CHECK(!memcmp(img, ref, side * side * 4), "wrong sizes: image untouched");
	/* Unusable source image. */
	CHECK(!seasonal_chest_tiles_apply(NULL, side, side, ctiles, tw, th), "NULL image");
	CHECK(!seasonal_chest_tiles_apply(img, side, side / 2, ctiles, tw, th), "non-square image");
	CHECK(!seasonal_chest_tiles_apply(img, side + 8, side + 8, ctiles, tw, th),
		  "non-16-multiple image");
	CHECK(!memcmp(img, ref, side * side * 4), "bad image: untouched");

	/* Full set -> exactly the 7 tiles. */
	CHECK(seasonal_chest_tiles_apply(img, side, side, ctiles, tw, th), "full set applied");
	size_t changed_outside = 0, wrong_inside = 0;
	for(size_t y = 0; y < side; y++)
		for(size_t x = 0; x < side; x++) {
			const uint8_t* a = img + (y * side + x) * 4;
			const uint8_t* b = ref + (y * side + x) * 4;
			if(!in_chest_tile(side, x, y)) {
				changed_outside += memcmp(a, b, 4) != 0;
				continue;
			}
			unsigned idx = (unsigned)((y / t) * 16 + (x / t));
			size_t k = 0;
			while(seasonal_chest_tile_index[k] != idx)
				k++;
			uint8_t want = (uint8_t)(0xA0 + k);
			wrong_inside += !(a[0] == want && a[1] == want && a[2] == want && a[3] == want);
		}
	CHECK(changed_outside == 0, "no texel outside the 7 chest tiles changed");
	CHECK(wrong_inside == 0, "every chest tile texel is the festive tile's");

	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++)
		free(tiles[k]);
	free(img);
	free(ref);
}

int main(void) {
	static const uint8_t want[SEASONAL_CHEST_TILES] = {25, 26, 27, 41, 42, 57, 58};
	CHECK(!memcmp(seasonal_chest_tile_index, want, sizeof want),
		  "Beta chest tiles 25/26/27/41/42/57/58");
	char name[64];
	seasonal_chest_tile_file(0, name, sizeof name);
	CHECK(!strcmp(name, "seasonal/christmas_25.png"), "slot 0 file name");
	seasonal_chest_tile_file(6, name, sizeof name);
	CHECK(!strcmp(name, "seasonal/christmas_58.png"), "slot 6 file name");
	seasonal_chest_tile_file(7, name, sizeof name);
	CHECK(name[0] == 0, "out-of-range slot -> empty name");

	run_size(256);
	run_size(512);

	if(failures) {
		printf("test_seasonal_chest_slots: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_chest_slots: PASS\n");
	return 0;
}
