/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-OVERLAY-GEN (0.1.2, approved addition, cosmetic only): the pure
 * half of the data-driven seasonal layout (source/game/seasonal.c), linked
 * alone. The I/O half is tests/test_seasonal_overlay_gen.c.
 *   L1 the season folder names and the resource table (which normal file each
 *      seasonal file replaces, tile sheet or whole image);
 *   L2 strict tile names: "<idx>.png", decimal, no leading zero, idx < 256;
 *   L3 the encoded-input cap (any 8-bit RGBA PNG fits, nothing near the
 *      10 MiB pack limit does);
 *   L4 one tile into a sheet: exactly that tile changes; a wrong-sized tile,
 *      an index out of range or an unusable sheet changes nothing;
 *   L5 splashes.txt: trimmed printable lines, bounded count/length/file,
 *      bad lines skipped, empty -> the built-in lines, season-bound;
 *   L6 the cache fold: NONE folds 0 (the parent's "not Christmas" value, so
 *      Off keys never move); each season and the format version differ;
 *   L7 the new-layout chest names (legacy christmas_<n>.png kept). */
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
		} else                                                                 \
			printf("ok   %s\n", label);                                       \
	} while(0)

static void l1_table(void) {
	CHECK(seasonal_dir_name(SEASON_NONE) == NULL, "L1 NONE has no folder");
	CHECK(seasonal_dir_name(SEASON_CHRISTMAS)
			  && strcmp(seasonal_dir_name(SEASON_CHRISTMAS), "christmas") == 0,
		  "L1 christmas folder");
	CHECK(seasonal_dir_name(SEASON_HALLOWEEN)
			  && strcmp(seasonal_dir_name(SEASON_HALLOWEEN), "halloween") == 0,
		  "L1 halloween folder");
	CHECK(seasonal_dir_name((enum seasonal_season)7) == NULL, "L1 bad season");
	const char* sub = NULL;
	CHECK(seasonal_resource("terrain.png", &sub) == SEASONAL_RES_TILES
			  && strcmp(sub, "terrain") == 0,
		  "L1 terrain.png <- terrain/<idx>.png");
	CHECK(seasonal_resource("gui/items.png", &sub) == SEASONAL_RES_TILES
			  && strcmp(sub, "items") == 0,
		  "L1 gui/items.png <- items/<idx>.png");
	CHECK(seasonal_resource("art/kz.png", &sub) == SEASONAL_RES_WHOLE
			  && strcmp(sub, "art/kz.png") == 0,
		  "L1 art/kz.png <- art/kz.png");
	CHECK(seasonal_resource("terrain/moon.png", &sub) == SEASONAL_RES_WHOLE
			  && strcmp(sub, "moon.png") == 0,
		  "L1 terrain/moon.png <- moon.png");
	CHECK(seasonal_resource("gui/title-logo.png", &sub) == SEASONAL_RES_WHOLE
			  && strcmp(sub, "title-logo.png") == 0,
		  "L1 gui/title-logo.png <- title-logo.png");
	sub = "x";
	CHECK(seasonal_resource("particles.png", &sub) == SEASONAL_RES_NONE
			  && sub == NULL,
		  "L1 other files: no seasonal counterpart");
	CHECK(seasonal_resource(NULL, &sub) == SEASONAL_RES_NONE, "L1 NULL name");
}

static void l2_names(void) {
	unsigned idx = 999;
	CHECK(seasonal_tile_name_parse("0.png", &idx) && idx == 0, "L2 0.png");
	CHECK(seasonal_tile_name_parse("84.png", &idx) && idx == 84, "L2 84.png");
	CHECK(seasonal_tile_name_parse("255.png", &idx) && idx == 255, "L2 255.png");
	/* FAT may hand back an 8.3 name upper-cased (libfat ignores the NT
	 * lower-case flag): the extension is matched without case. */
	CHECK(seasonal_tile_name_parse("25.PNG", &idx) && idx == 25, "L2 25.PNG (FAT short name)");
	CHECK(seasonal_tile_name_parse("7.Png", &idx) && idx == 7, "L2 7.Png");
	static const char* const bad[] = {
		"256.png", "084.png", "00.png", "-1.png", "+1.png", "1.png.bak",
		".png", "1", "a.png", "1a.png", "1 .png", "1000.png", "", "99999999999.png",
		"christmas_25.png",
	};
	for(size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
		char label[80];
		snprintf(label, sizeof label, "L2 rejects \"%s\"", bad[k]);
		CHECK(!seasonal_tile_name_parse(bad[k], &idx), label);
	}
	CHECK(!seasonal_tile_name_parse(NULL, &idx), "L2 NULL");
}

static void l3_cap(void) {
	CHECK(seasonal_encoded_cap(16, 16) >= 16 * 16 * 4 + 16,
		  "L3 a stored 16x16 RGBA PNG fits");
	CHECK(seasonal_encoded_cap(16, 16) <= 16 * 1024, "L3 16x16 cap is small");
	CHECK(seasonal_encoded_cap(256, 256) >= 256 * 256 * 4 + 256,
		  "L3 a stored 256x256 RGBA PNG fits");
	CHECK(seasonal_encoded_cap(256, 256) < 300 * 1024, "L3 256x256 cap < 300 KiB");
	CHECK(seasonal_encoded_cap(0, 16) == 0 && seasonal_encoded_cap(16, 0) == 0,
		  "L3 empty slot: nothing fits");
	CHECK(seasonal_encoded_cap(4096, 4096) == 0, "L3 beyond the 1024 texture limit");
}

static uint8_t* sheet(size_t side, uint8_t seed) {
	uint8_t* img = malloc(side * side * 4);
	for(size_t k = 0; k < side * side * 4; k++)
		img[k] = (uint8_t)(k * 13u + seed);
	return img;
}

static void l4_apply(size_t side) {
	size_t t = side / 16;
	uint8_t* ref = sheet(side, 3);
	uint8_t* img = sheet(side, 3);
	uint8_t* tile = malloc(t * t * 4);
	memset(tile, 0xC4, t * t * 4);
	char label[96];
	snprintf(label, sizeof label, "L4 %zu: tile 84 applied", side);
	CHECK(seasonal_tile_apply(img, side, side, 84, tile, t, t), label);
	bool only = true;
	for(size_t y = 0; y < side; y++)
		for(size_t x = 0; x < side; x++) {
			unsigned idx = (unsigned)((y / t) * 16 + x / t);
			const uint8_t* a = img + (y * side + x) * 4;
			const uint8_t* b = ref + (y * side + x) * 4;
			bool want_tile = idx == 84;
			if(want_tile ? memcmp(a, tile, 4) != 0 : memcmp(a, b, 4) != 0)
				only = false;
		}
	snprintf(label, sizeof label, "L4 %zu: exactly tile 84 (col 4, row 5) changed", side);
	CHECK(only, label);
	memcpy(img, ref, side * side * 4);
	snprintf(label, sizeof label, "L4 %zu: wrong-sized tile refused", side);
	CHECK(!seasonal_tile_apply(img, side, side, 84, tile, t, t + 1)
			  && !seasonal_tile_apply(img, side, side, 84, tile, t * 2, t * 2),
		  label);
	snprintf(label, sizeof label, "L4 %zu: index 256 refused", side);
	CHECK(!seasonal_tile_apply(img, side, side, 256, tile, t, t), label);
	snprintf(label, sizeof label, "L4 %zu: non-square / non-16 sheet refused", side);
	CHECK(!seasonal_tile_apply(img, side, side / 2, 84, tile, t, t)
			  && !seasonal_tile_apply(img, side + 1, side + 1, 84, tile, t, t)
			  && !seasonal_tile_apply(NULL, side, side, 84, tile, t, t)
			  && !seasonal_tile_apply(img, side, side, 84, NULL, t, t),
		  label);
	snprintf(label, sizeof label, "L4 %zu: refusals left the sheet untouched", side);
	CHECK(memcmp(img, ref, side * side * 4) == 0, label);
	free(ref);
	free(img);
	free(tile);
}

static void l5_splashes(void) {
	CHECK(seasonal_splashes_set(SEASON_CHRISTMAS, NULL, 0) == 0,
		  "L5 clear");
	const char* builtin = seasonal_splash(SEASON_CHRISTMAS, 0);
	CHECK(builtin != NULL, "L5 built-in line without a file");
	const char text[] = "  Ho ho homebrew!  \r\n\n\t\nOpen your chests!\n"
						"bad\x01line\n"
						"0123456789012345678901234567890123456789X\n" /* 41 B */
						"0123456789012345678901234567890123456789\n"  /* 40 B */
						"\xC3\xA9t\xC3\xA9\n"
						"Peace on Overworld!";
	CHECK(seasonal_splashes_set(SEASON_CHRISTMAS, text, sizeof text - 1) == 4,
		  "L5 4 good lines (blank/control/41-byte/non-ASCII skipped)");
	CHECK(seasonal_splash_lines() == 4, "L5 line count");
	CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, 0), "Ho ho homebrew!") == 0,
		  "L5 trimmed line 0");
	CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, 1), "Open your chests!") == 0,
		  "L5 line 1");
	CHECK(strlen(seasonal_splash(SEASON_CHRISTMAS, 2)) == 40, "L5 a 40-byte line kept");
	CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, 3), "Peace on Overworld!") == 0,
		  "L5 last line without newline");
	CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, 4), "Ho ho homebrew!") == 0,
		  "L5 roll wraps");
	CHECK(seasonal_splash(SEASON_HALLOWEEN, 0) != NULL
			  && strcmp(seasonal_splash(SEASON_HALLOWEEN, 0), "Ho ho homebrew!") != 0,
		  "L5 lines belong to their season only");
	CHECK(seasonal_splash(SEASON_NONE, 0) == NULL, "L5 NONE: no splash");
	char big[SEASONAL_SPLASH_MAX_FILE + 2];
	memset(big, 'a', sizeof big);
	for(size_t k = 10; k < sizeof big; k += 11)
		big[k] = '\n';
	CHECK(seasonal_splashes_set(SEASON_CHRISTMAS, big, sizeof big) == 0
			  && seasonal_splash_lines() == 0
			  && strcmp(seasonal_splash(SEASON_CHRISTMAS, 0), builtin) == 0,
		  "L5 a file over the cap is refused whole -> built-in lines");
	char many[40 * 3 + 1];
	size_t n = 0;
	for(int k = 0; k < 40; k++)
		n += (size_t)snprintf(many + n, sizeof many - n, "%c\n", 'A' + k % 26);
	CHECK(seasonal_splashes_set(SEASON_CHRISTMAS, many, n)
			  == (40 < SEASONAL_SPLASH_MAX_LINES ? 40 : SEASONAL_SPLASH_MAX_LINES),
		  "L5 at most SEASONAL_SPLASH_MAX_LINES lines kept");
	/* The shipped Christmas file holds 18 lines (maintainer, round 2). */
	n = 0;
	for(int k = 0; k < 18; k++)
		n += (size_t)snprintf(many + n, sizeof many - n, "%c\n", 'a' + k);
	CHECK(SEASONAL_SPLASH_MAX_LINES >= 18
			  && seasonal_splashes_set(SEASON_CHRISTMAS, many, n) == 18,
		  "L5 an 18-line file keeps all 18");
	CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, 17), "r") == 0, "L5 line 18");
	CHECK(seasonal_splashes_set(SEASON_CHRISTMAS, "\n \n\t\n", 5) == 0
			  && strcmp(seasonal_splash(SEASON_CHRISTMAS, 0), builtin) == 0,
		  "L5 no good line -> built-in lines");
	CHECK(seasonal_splashes_set(SEASON_NONE, "x\n", 2) == 0, "L5 NONE stores nothing");
	seasonal_splashes_set(SEASON_CHRISTMAS, NULL, 0);
}

static void l6_fold(void) {
	CHECK(seasonal_cache_fold(SEASON_NONE) == 0u, "L6 NONE folds 0 (Off keys unchanged)");
	uint32_t x = seasonal_cache_fold(SEASON_CHRISTMAS);
	uint32_t h = seasonal_cache_fold(SEASON_HALLOWEEN);
	CHECK(x != 0u && h != 0u && x != h, "L6 each season its own fold");
	CHECK(x != 1u, "L6 Christmas no longer folds the old 1 (old generations never hit)");
	CHECK(((x >> 8) & 0xFFu) == SEASONAL_FORMAT_VERSION, "L6 format version in the fold");
}

static void l7_chest_names(void) {
	char name[64];
	seasonal_chest_tile_new_file(0, name, sizeof name);
	CHECK(strcmp(name, "seasonal/christmas/terrain/25.png") == 0, "L7 new chest name 25");
	seasonal_chest_tile_new_file(6, name, sizeof name);
	CHECK(strcmp(name, "seasonal/christmas/terrain/58.png") == 0, "L7 new chest name 58");
	seasonal_chest_tile_new_file(7, name, sizeof name);
	CHECK(name[0] == 0, "L7 out of range");
	seasonal_chest_tile_file(0, name, sizeof name);
	CHECK(strcmp(name, "seasonal/christmas_25.png") == 0, "L7 legacy name kept");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	l1_table();
	l2_names();
	l3_cap();
	l4_apply(256);
	l4_apply(512);
	l5_splashes();
	l6_fold();
	l7_chest_names();
	if(failures) {
		printf("test_seasonal_layout: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_layout: PASS");
	return 0;
}
