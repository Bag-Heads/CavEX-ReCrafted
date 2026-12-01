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

static void write_png(const char* name, unsigned w, unsigned h, uint8_t seed) {
	uint8_t* px = malloc((size_t)w * h * 4);
	assert(px);
	for(size_t i = 0; i < (size_t)w * h * 4; i++)
		px[i] = (uint8_t)(seed + i * 7);
	assert(lodepng_encode32_file(at(name), px, w, h) == 0);
	free(px);
}

static void write_bytes(const char* name, const void* p, size_t n) {
	FILE* f = fopen(at(name), "wb");
	assert(f && fwrite(p, 1, n, f) == n && fclose(f) == 0);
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
	/* The decoded pixels are the file's own (RGBA8, 64x32). */
	enum player_skin_status why;
	uint8_t* img = player_skin_read(at("good.png"), &why);
	assert(img && why == PLAYER_SKIN_OK);
	for(size_t i = 0; i < 64 * 32 * 4; i++)
		assert(img[i] == (uint8_t)(3 + i * 7));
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
	test_names();
	test_config_round_trip();
	test_body_slots();
	test_fixture_dir_cleanup(root);
	return 0;
}
