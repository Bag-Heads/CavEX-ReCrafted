/*
	Copyright (c) 2026 CaveWii_v2 contributors

	SKINS (0.1.2) focused test: the pure skin logic (player_skin.c) on real
	fixture files.
	  (1) scan: only *.png, hidden names skipped, case-insensitive name order,
	      the FIRST 32 by name kept whatever order the folder returns them;
	  (2) every rejection reason: missing, over 64 KB, not a PNG, wrong size
	      (64x64 and 32x16), broken pixel data -- each a NULL read, never a
	      crash; a good 64x32 decodes to its own pixels;
	  (3) stored names cannot leave skins/ ("../", "a/b", "C:x", ".hidden");
	  (4) shown names and reasons (size hint only for a wrong size);
	  (5) config round-trip of profile.player1_skin / profile.player2_skin
	      through config.json, beside an intact profile id pair;
	  (6) bodies: a network player draws the pack skin, local owners their own.
*/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "lodepng/lodepng.h"
#include "platform/player_skin.h"
#include "support/test_fixture_dir.h"

#ifdef _WIN32
#include <direct.h>
#define SKIN_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define SKIN_MKDIR(p) mkdir(p, 0755)
#endif

static char root[512];

static const char* at(const char* name) {
	static char path[1024];
	snprintf(path, sizeof(path), "%s/%s", root, name);
	return path;
}

static void write_png_at(const char* path, unsigned w, unsigned h,
						 uint8_t seed) {
	uint8_t* px = malloc((size_t)w * h * 4);
	assert(px);
	for(size_t i = 0; i < (size_t)w * h * 4; i++)
		px[i] = (uint8_t)(seed + i * 7);
	assert(lodepng_encode32_file(path, px, w, h) == 0);
	free(px);
}

static void write_png(const char* name, unsigned w, unsigned h, uint8_t seed) {
	write_png_at(at(name), w, h, seed);
}

static void write_bytes_at(const char* path, const void* p, size_t n) {
	FILE* f = fopen(path, "wb");
	assert(f && fwrite(p, 1, n, f) == n && fclose(f) == 0);
}

static void write_bytes(const char* name, const void* p, size_t n) {
	write_bytes_at(at(name), p, n);
}

static enum player_skin_status read_status(const char* name) {
	enum player_skin_status why = PLAYER_SKIN_OK;
	uint8_t* img = player_skin_read(at(name), &why);
	assert((img != NULL) == (why == PLAYER_SKIN_OK));
	free(img);
	return why;
}

static void test_rejections(void) {
	write_png("good.png", 64, 32, 3);
	write_png("square.png", 64, 64, 4);
	write_png("small.png", 32, 16, 5);
	write_bytes("text.png", "not a picture at all, just words..", 34);
	/* A real 64x32 header followed by garbage instead of the IDAT stream. */
	{
		unsigned char* png = NULL;
		size_t n = 0;
		uint8_t px[64 * 32 * 4] = {0};
		assert(lodepng_encode32(&png, &n, px, 64, 32) == 0 && n > 40);
		memset(png + 37, 0xA5, n - 37);
		write_bytes("broken.png", png, n);
		free(png);
	}
	/* Over 64 KB: a valid 64x32 header padded past the cap. */
	{
		unsigned char* png = NULL;
		size_t n = 0;
		uint8_t px[64 * 32 * 4] = {0};
		assert(lodepng_encode32(&png, &n, px, 64, 32) == 0);
		size_t big = PLAYER_SKIN_FILE_MAX + 1;
		unsigned char* buf = calloc(1, big);
		assert(buf);
		memcpy(buf, png, n);
		write_bytes("huge.png", buf, big);
		free(buf);
		free(png);
	}
	assert(player_skin_check(at("good.png")) == PLAYER_SKIN_OK);
	assert(read_status("good.png") == PLAYER_SKIN_OK);
	assert(read_status("nothere.png") == PLAYER_SKIN_MISSING);
	assert(read_status("huge.png") == PLAYER_SKIN_TOO_BIG);
	assert(read_status("text.png") == PLAYER_SKIN_NOT_PNG);
	assert(read_status("square.png") == PLAYER_SKIN_WRONG_SIZE);
	assert(read_status("small.png") == PLAYER_SKIN_WRONG_SIZE);
	assert(player_skin_check(at("broken.png")) == PLAYER_SKIN_OK);
	assert(read_status("broken.png") == PLAYER_SKIN_BROKEN);
	assert(player_skin_read(NULL, NULL) == NULL);
	/* Decoded pixels match the file (RGBA8, 64x32), with Beta 1.7.3
	 * ImageBufferDownload.parseUserSkin [ImageBufferDownload.java:24-26]
	 * forcing base head [0..32,0..16) and body/limbs [0..64,16..32) opaque
	 * while preserving headwear [32..64,0..16) alpha (since good.png has
	 * alpha < 128 in the right half). */
	enum player_skin_status why;
	uint8_t* img = player_skin_read(at("good.png"), &why);
	assert(img && why == PLAYER_SKIN_OK);
	for(size_t y = 0; y < 32; y++) {
		for(size_t x = 0; x < 64; x++) {
			for(size_t c = 0; c < 4; c++) {
				size_t idx = (y * 64 + x) * 4 + c;
				uint8_t exp = (uint8_t)(3 + idx * 7);
				if(c == 3 && (y >= 16 || x < 32))
					exp = 255;
				assert(img[idx] == exp);
			}
		}
	}
	free(img);
	puts("PASS skins: every rejection reason, good file decodes");
}

static void test_scan(void) {
	struct player_skin_list* l = malloc(sizeof(*l));
	assert(l);
	/* The folder from test_rejections plus 40 more, in reverse order. */
	char name[64];
	for(int k = 39; k >= 0; k--) {
		snprintf(name, sizeof(name), "%cskin%02d.png", k % 2 ? 'Z' : 'z', k);
		write_png(name, 64, 32, (uint8_t)k);
	}
	write_png(".hidden.png", 64, 32, 1);
	write_png("._good.png", 64, 32, 1);
	write_bytes("readme.txt", "x", 1);
	write_png("Alpha.PNG", 64, 32, 1);
	player_skin_scan(root, l);
	assert(l->count == PLAYER_SKIN_MAX);
	const char* want[] = {"Alpha.PNG", "broken.png", "good.png", "huge.png",
		"small.png", "square.png", "text.png"};
	for(unsigned k = 0; k < 7; k++)
		assert(!strcmp(l->e[k].file, want[k]));
	/* Then zskin00, Zskin01, ... case-insensitively, up to the cap. */
	for(unsigned k = 7; k < PLAYER_SKIN_MAX; k++) {
		snprintf(name, sizeof(name), "%cskin%02u.png", (k - 7) % 2 ? 'Z' : 'z',
				 k - 7);
		assert(!strcmp(l->e[k].file, name));
		assert(l->e[k].status == PLAYER_SKIN_OK);
	}
	assert(l->e[0].status == PLAYER_SKIN_OK);
	assert(l->e[1].status == PLAYER_SKIN_OK); /* header only: decode later */
	assert(l->e[3].status == PLAYER_SKIN_TOO_BIG);
	assert(l->e[4].status == PLAYER_SKIN_WRONG_SIZE);
	assert(l->e[5].status == PLAYER_SKIN_WRONG_SIZE);
	assert(l->e[6].status == PLAYER_SKIN_NOT_PNG);
	/* A missing folder is an empty list, not an error. */
	player_skin_scan(at("no_such_folder"), l);
	assert(l->count == 0);
	player_skin_scan(NULL, l);
	assert(l->count == 0);
	free(l);
	puts("PASS skins: scan keeps the first 32 by name, png only, no hidden");
}

static void test_names(void) {
	assert(player_skin_name_ok("Explorer.png"));
	assert(!player_skin_name_ok(""));
	assert(!player_skin_name_ok(NULL));
	assert(!player_skin_name_ok("../config.json"));
	assert(!player_skin_name_ok("a/b.png"));
	assert(!player_skin_name_ok("a\\b.png"));
	assert(!player_skin_name_ok("C:x.png"));
	assert(!player_skin_name_ok(".hidden.png"));
	char longname[PLAYER_SKIN_NAME_CAP + 1];
	memset(longname, 'a', sizeof(longname) - 1);
	longname[PLAYER_SKIN_NAME_CAP] = '\0';
	assert(!player_skin_name_ok(longname));
	char shown[32];
	player_skin_display_name("Farmer_Green.png", shown, sizeof(shown));
	assert(!strcmp(shown, "Farmer Green"));
	player_skin_display_name("Knight.PNG", shown, sizeof(shown));
	assert(!strcmp(shown, "Knight"));
	player_skin_display_name("Captain_Longbeard_The_Terrible.png", shown, 12);
	assert(!strcmp(shown, "Captain Lon"));
	assert(strstr(player_skin_reason(PLAYER_SKIN_WRONG_SIZE), "64 by 32"));
	assert(!strstr(player_skin_reason(PLAYER_SKIN_BROKEN), "64"));
	assert(!strstr(player_skin_reason(PLAYER_SKIN_TOO_BIG), "64"));
	assert(!player_skin_reason(PLAYER_SKIN_OK)[0]);
	puts("PASS skins: names stay inside skins/, shown names, reasons");
}

static void test_config_round_trip(void) {
	const char* file = at("config.json");
	const char* json = "{\"profile\":{\"player1\":\"alice\"}}";
	write_bytes("config.json", json, strlen(json));
	struct config c;
	assert(config_create(&c, file));
	assert(!strcmp(config_read_string(&c, player_skin_config_key(0), ""), ""));
	assert(config_set_string(&c, player_skin_config_key(0), "Explorer.png"));
	assert(config_set_string(&c, player_skin_config_key(1), "Knight.png"));
	assert(config_save(&c, file));
	config_destroy(&c);
	assert(config_create(&c, file));
	assert(!strcmp(config_read_string(&c, "profile.player1_skin", ""),
				   "Explorer.png"));
	assert(!strcmp(config_read_string(&c, "profile.player2_skin", ""),
				   "Knight.png"));
	char ids[2][CONFIG_PROFILE_ID_CAP];
	assert(config_read_profiles(&c, ids) == CONFIG_PROFILES_OK);
	assert(!strcmp(ids[0], "alice") && !strcmp(ids[1], "player2"));
	/* Default is stored as the empty name. */
	assert(config_set_string(&c, player_skin_config_key(1), ""));
	assert(config_save(&c, file));
	config_destroy(&c);
	assert(config_create(&c, file));
	assert(!strcmp(config_read_string(&c, "profile.player2_skin", "x"), ""));
	config_destroy(&c);
	puts("PASS skins: per-profile choice survives a config reload");
}

static void test_scan_merge(void) {
	char primary[640], extra_root[640], extra_cavex[700], extra[700],
		p[1024];
	snprintf(primary, sizeof(primary), "%s/merge_primary", root);
	snprintf(extra_root, sizeof(extra_root), "%s/merge_extra", root);
	snprintf(extra_cavex, sizeof(extra_cavex), "%s/CavEX", extra_root);
	snprintf(extra, sizeof(extra), "%s/%s", extra_root, PLAYER_SKIN_EXTRA_DIR);
	assert(SKIN_MKDIR(primary) == 0);
	assert(SKIN_MKDIR(extra_root) == 0);
	assert(SKIN_MKDIR(extra_cavex) == 0);
	assert(SKIN_MKDIR(extra) == 0);

	/* Primary: Alpha, Shared (good 64x32), Zebra. */
	snprintf(p, sizeof(p), "%s/Alpha.png", primary);
	write_png_at(p, 64, 32, 10);
	snprintf(p, sizeof(p), "%s/Shared.png", primary);
	write_png_at(p, 64, 32, 20);
	snprintf(p, sizeof(p), "%s/Zebra.png", primary);
	write_png_at(p, 64, 32, 30);

	/* Extra (CavEX/skins): case-insensitive duplicate shared.png (bad 64x64 --
	 * primary MUST win and keep Shared.png + PLAYER_SKIN_OK), Beta_Two (good),
	 * BadExtra (64x64), hidden + non-PNG (skipped). */
	snprintf(p, sizeof(p), "%s/shared.png", extra);
	write_png_at(p, 64, 64, 21);
	snprintf(p, sizeof(p), "%s/Beta_Two.png", extra);
	write_png_at(p, 64, 32, 40);
	snprintf(p, sizeof(p), "%s/BadExtra.png", extra);
	write_png_at(p, 64, 64, 50);
	snprintf(p, sizeof(p), "%s/.hidden_extra.png", extra);
	write_png_at(p, 64, 32, 60);
	snprintf(p, sizeof(p), "%s/notes.txt", extra);
	write_bytes_at(p, "ignore", 6);

	struct player_skin_list* l = malloc(sizeof(*l));
	assert(l);
	player_skin_scan(primary, l);
	player_skin_scan_merge(extra, l);
	assert(l->count == 5);
	const char* want[] = {"Alpha.png", "BadExtra.png", "Beta_Two.png",
		"Shared.png", "Zebra.png"};
	const uint8_t want_status[] = {PLAYER_SKIN_OK, PLAYER_SKIN_WRONG_SIZE,
		PLAYER_SKIN_OK, PLAYER_SKIN_OK, PLAYER_SKIN_OK};
	for(unsigned k = 0; k < 5; k++) {
		assert(!strcmp(l->e[k].file, want[k]));
		assert(l->e[k].status == want_status[k]);
	}

	/* Missing/NULL/empty extra folder is a no-op. */
	player_skin_scan_merge(at("no_such_extra"), l);
	player_skin_scan_merge(NULL, l);
	player_skin_scan_merge("", l);
	assert(l->count == 5 && !strcmp(l->e[3].file, "Shared.png"));

	/* Missing primary + populated extra still discovers extra skins. */
	player_skin_scan(at("no_such_primary"), l);
	assert(l->count == 0);
	player_skin_scan_merge(extra, l);
	assert(l->count == 3);
	assert(!strcmp(l->e[0].file, "BadExtra.png")
		   && l->e[0].status == PLAYER_SKIN_WRONG_SIZE);
	assert(!strcmp(l->e[1].file, "Beta_Two.png")
		   && l->e[1].status == PLAYER_SKIN_OK);
	assert(!strcmp(l->e[2].file, "shared.png")
		   && l->e[2].status == PLAYER_SKIN_WRONG_SIZE);

	/* PLAYER_SKIN_MAX (32) cap across primary + extra, sorted case-insensitively. */
	char cap_p[640], cap_e[640];
	snprintf(cap_p, sizeof(cap_p), "%s/cap_primary", root);
	snprintf(cap_e, sizeof(cap_e), "%s/cap_extra", root);
	assert(SKIN_MKDIR(cap_p) == 0 && SKIN_MKDIR(cap_e) == 0);
	for(unsigned k = 0; k < 25; k++) {
		snprintf(p, sizeof(p), "%s/m%02u.png", cap_p, k);
		write_png_at(p, 64, 32, (uint8_t)k);
	}
	for(unsigned k = 0; k < 15; k++) {
		snprintf(p, sizeof(p), "%s/a%02u.png", cap_e, k);
		write_png_at(p, 64, 32, (uint8_t)(k + 100));
	}
	/* Duplicate m05.png in extra with bad size must not override primary's OK. */
	snprintf(p, sizeof(p), "%s/M05.png", cap_e);
	write_png_at(p, 64, 64, 99);

	player_skin_scan(cap_p, l);
	assert(l->count == 25);
	player_skin_scan_merge(cap_e, l);
	assert(l->count == PLAYER_SKIN_MAX);
	char expected[32];
	for(unsigned k = 0; k < 15; k++) {
		snprintf(expected, sizeof(expected), "a%02u.png", k);
		assert(!strcmp(l->e[k].file, expected));
		assert(l->e[k].status == PLAYER_SKIN_OK);
	}
	for(unsigned k = 15; k < PLAYER_SKIN_MAX; k++) {
		snprintf(expected, sizeof(expected), "m%02u.png", k - 15);
		assert(!strcmp(l->e[k].file, expected));
		assert(l->e[k].status == PLAYER_SKIN_OK);
	}

	/* Extra entries sorting after a full 32-entry primary list are ignored. */
	char full_p[640], tail_e[640];
	snprintf(full_p, sizeof(full_p), "%s/full_primary", root);
	snprintf(tail_e, sizeof(tail_e), "%s/tail_extra", root);
	assert(SKIN_MKDIR(full_p) == 0 && SKIN_MKDIR(tail_e) == 0);
	for(unsigned k = 0; k < PLAYER_SKIN_MAX; k++) {
		snprintf(p, sizeof(p), "%s/a%02u.png", full_p, k);
		write_png_at(p, 64, 32, (uint8_t)k);
	}
	snprintf(p, sizeof(p), "%s/z99.png", tail_e);
	write_png_at(p, 64, 32, 77);
	player_skin_scan(full_p, l);
	player_skin_scan_merge(tail_e, l);
	assert(l->count == PLAYER_SKIN_MAX);
	assert(!strcmp(l->e[PLAYER_SKIN_MAX - 1].file, "a31.png"));

	free(l);
	puts("PASS skins: scan_merge merges CavEX/skins, primary wins on collision, respects 32 cap");
}

static void test_headwear_alpha(void) {
	/* Beta 1.7.3 ImageBufferDownload.parseUserSkin [ImageBufferDownload.java:24-26,
	 * 56-87]: if NO pixel in [32..64, 0..32) has alpha < 128, zero alpha ONLY
	 * in the headwear quadrant [32..64, 0..16) so opaque RGB / alpha-255 skins
	 * never render a solid headwear cube over the head while arms [40..56, 16..32),
	 * torso back [32..40, 20..32), and first-person hands stay opaque (alpha 255). */
	uint8_t px[64 * 32 * 4];
	/* 1. Fully opaque (alpha = 255 everywhere) -> ONLY [32..64, 0..16) zeroed. */
	for(size_t i = 0; i < 64 * 32; i++) {
		px[i * 4 + 0] = 0x40;
		px[i * 4 + 1] = 0x80;
		px[i * 4 + 2] = 0xC0;
		px[i * 4 + 3] = 255;
	}
	assert(lodepng_encode32_file(at("opaque_rgb.png"), px, 64, 32) == 0);
	enum player_skin_status why = PLAYER_SKIN_MISSING;
	uint8_t* img = player_skin_read(at("opaque_rgb.png"), &why);
	assert(img && why == PLAYER_SKIN_OK);
	for(unsigned y = 0; y < 32; y++) {
		for(unsigned x = 0; x < 64; x++) {
			uint8_t a = img[(y * 64 + x) * 4 + 3];
			if(x >= 32 && y < 16)
				assert(a == 0);
			else
				assert(a == 255); /* head, legs, torso back, AND arms stay opaque! */
		}
	}
	free(img);

	/* 2. Boundary: alpha == 128 in [32..64, 0..32) is NOT < 128 -> hat zeroed, arms opaque. */
	px[(8 * 64 + 40) * 4 + 3] = 128;
	assert(lodepng_encode32_file(at("alpha128.png"), px, 64, 32) == 0);
	img = player_skin_read(at("alpha128.png"), &why);
	assert(img && why == PLAYER_SKIN_OK);
	assert(img[(8 * 64 + 40) * 4 + 3] == 0);
	assert(img[(0 * 64 + 32) * 4 + 3] == 0);
	assert(img[(20 * 64 + 44) * 4 + 3] == 255); /* arm/first-person hand stays opaque */
	assert(img[(20 * 64 + 32) * 4 + 3] == 255); /* torso back stays opaque */
	free(img);

	/* 3. Boundary: alpha == 127 (< 128) in headwear [32..64, 0..16) -> hat preserved. */
	px[(8 * 64 + 40) * 4 + 3] = 127;
	px[(8 * 64 + 41) * 4 + 3] = 255;
	assert(lodepng_encode32_file(at("hat_alpha.png"), px, 64, 32) == 0);
	img = player_skin_read(at("hat_alpha.png"), &why);
	assert(img && why == PLAYER_SKIN_OK);
	assert(img[(8 * 64 + 40) * 4 + 3] == 127);
	assert(img[(8 * 64 + 41) * 4 + 3] == 255);
	free(img);

	/* 4. Boundary: alpha < 128 ONLY in [32..64, 16..32) (Beta func_886_c(32,0,64,32)
	 *    scans down to y=32) -> hat preserved, AND func_884_b forces base head
	 *    [0..32,0..16) and legs/body/arms [0..64,16..32) opaque (255). */
	for(size_t i = 0; i < 64 * 32; i++)
		px[i * 4 + 3] = 255;
	px[(8 * 64 + 8) * 4 + 3] = 0;   /* transparent pixel in base head */
	px[(20 * 64 + 4) * 4 + 3] = 0;  /* transparent pixel in leg */
	px[(20 * 64 + 58) * 4 + 3] = 0; /* unused right-edge pixel in [32..64, 16..32) */
	player_skin_parse_headwear(px, 64, 32);
	assert(px[(8 * 64 + 40) * 4 + 3] == 255);
	assert(px[(8 * 64 + 8) * 4 + 3] == 255);
	assert(px[(20 * 64 + 4) * 4 + 3] == 255);
	assert(px[(20 * 64 + 58) * 4 + 3] == 255);

	/* 4b. Transparent headwear [32..64,0..16) MUST still run func_884_b on
	 *     base head [0..32,0..16) and body/arms [0..64,16..32). */
	for(size_t i = 0; i < 64 * 32; i++)
		px[i * 4 + 3] = 255;
	px[(8 * 64 + 8) * 4 + 3] = 0;
	px[(8 * 64 + 40) * 4 + 3] = 0;
	px[(8 * 64 + 41) * 4 + 3] = 200;
	px[(20 * 64 + 44) * 4 + 3] = 0;
	player_skin_parse_headwear(px, 64, 32);
	assert(px[(8 * 64 + 8) * 4 + 3] == 255);
	assert(px[(20 * 64 + 44) * 4 + 3] == 255);
	assert(px[(8 * 64 + 40) * 4 + 3] == 0);
	assert(px[(8 * 64 + 41) * 4 + 3] == 200);

	/* 5. Non-64x32 scaled sheet dimensions: 32x16, 128x64, and 64x64. */
	static const struct { size_t w, h, x0, y_hat; } dims[] = {
		{32, 16, 16, 8},
		{128, 64, 64, 32},
		{64, 64, 32, 16},
	};
	for(size_t d = 0; d < sizeof(dims) / sizeof(dims[0]); d++) {
		size_t w = dims[d].w, h = dims[d].h;
		uint8_t* buf = malloc(w * h * 4);
		assert(buf);
		memset(buf, 255, w * h * 4);
		player_skin_parse_headwear(buf, w, h);
		for(size_t y = 0; y < h; y++) {
			for(size_t x = 0; x < w; x++) {
				uint8_t a = buf[(y * w + x) * 4 + 3];
				if(x >= dims[d].x0 && y < dims[d].y_hat)
					assert(a == 0);
				else
					assert(a == 255);
			}
		}
		free(buf);
	}
	puts("PASS skins: Beta ImageBufferDownload parseUserSkin headwear alpha normalization");
}

static void test_body_slots(void) {
	assert(player_skin_body_slot(false, 0) == PLAYER_SKIN_SLOT_PACK);
	assert(player_skin_body_slot(false, 1) == PLAYER_SKIN_SLOT_PACK);
	assert(player_skin_body_slot(true, 0) == PLAYER_SKIN_SLOT_P1);
	assert(player_skin_body_slot(true, 1) == PLAYER_SKIN_SLOT_P2);
	assert(player_skin_body_slot(true, 2) == PLAYER_SKIN_SLOT_PACK);
	puts("PASS skins: network bodies keep the pack skin");
}

int main(void) {
	test_fixture_dir("test_player_skin_tmp", root, sizeof(root));
	assert(SKIN_MKDIR(root) == 0);
	test_rejections();
	test_scan();
	test_scan_merge();
	test_names();
	test_config_round_trip();
	test_headwear_alpha();
	test_body_slots();
	test_fixture_dir_cleanup(root);
	return 0;
}
