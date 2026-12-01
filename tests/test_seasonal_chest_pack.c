/*
	SEASONAL-CODE r2: the Christmas chest slots end to end -- real files on
	disk, the production tex_init (which reads the season from the config),
	tex_read_atlas's overlay, the atlas cut and the pack cache -- against a
	synthetic fixture (tests write their own PNGs; the tex_pack_cache shape).

	Every load is digested over its whole observable result (every cache
	slot's bytes, the atlas tables), so "normal look" means byte-identical to
	the Off load of the same tree ("Off" = an out-of-season date, 0615: the
	looks are always on, SEASONAL-ALWAYS-ON).

	  C0 Off: digest H_off.
	  C1 Christmas + a COMPLETE 7-file set: the atlas changes (H_xmas != H_off).
	  C2 Halloween: byte-identical to Off (Halloween changes no texture).
	  C3 PARTIAL set (one file missing): == Off.
	  C4 a WRONG-SIZED file (32 px in a 16 px pack): == Off.
	  C5 ANOTHER pack (no seasonal folder) at Christmas: == that pack's Off.
	  C6 a pack whose own terrain.png is refused (bundled terrain fallback)
	     but which carries a complete set: == its Off -- festive tiles never
	     land on the bundled fallback terrain (review S2).
	  C7 back to the complete set: == C1 (switches leave nothing behind).
	  Pack cache on (pack.cache true):
	  K1 Christmas: never published (SEASONAL-OVERLAY-GEN: no seasonal
	     disk-cache publication), never served: fresh == C1 cold and warm.
	  K2 Off after that: written, then HITS (== H_off).
	  K3 Halloween after an Off generation: its OWN key (Halloween may change
	     the moon since SEASONAL-OVERLAY-GEN), never the Off generation,
	     fresh == H_off for a pack without Halloween files.
	  SEASONAL-ALWAYS-ON (maintainer 2026-11-25: seasonal looks are always on,
	  no player switch). An old config.json that still carries seasonal.auto
	  is ignored, whatever its value, and the season comes from the clock:
	  L1 seasonal.auto 0 (and 1, "x", -5, an object, absent) with a December
	     CLOCK and no force date: Christmas, == C1.
	  L2 seasonal.auto 0 with an October 31 clock: Halloween (== Off textures).
	  L3 seasonal.auto 0 with a forced 1215: Christmas, == C1.
	  (The legacy christmas_<n>.png set exercised here is still read, all or
	  nothing, when no new-layout chest file exists: docs/seasonal_looks.md.)
	  Both split-screen viewports draw the one global texture_terrain atlas
	  (there is no per-viewport terrain texture), so one digest covers both.
*/
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define CHDIR(p) _chdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define CHDIR(p) chdir(p)
#endif

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include "support/test_fixture_dir.h"
#include "config.h"
#include "game/game_state.h"
#include "game/seasonal.h"
#include "graphics/texture_atlas.h"
#include "lodepng/lodepng.h"
#include "platform/pack_cache.h"
#include "platform/texture.h"
#include "platform/texture_cache.h"

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}

static char s_fixture[128];

static void mkdir_p(const char* path) {
	char buf[400];
	snprintf(buf, sizeof(buf), "%.399s", path);
	for(char* p = buf + 1; *p; p++)
		if(*p == '/') {
			*p = '\0';
			MKDIR(buf);
			*p = '/';
		}
	MKDIR(buf);
}

static void put_png(const char* root, const char* rel, unsigned w, unsigned h,
					uint32_t seed) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	char dir[400];
	snprintf(dir, sizeof(dir), "%s", path);
	*strrchr(dir, '/') = '\0';
	mkdir_p(dir);
	uint8_t* img = malloc((size_t)w * h * 4);
	assert(img);
	uint32_t x = seed * 2654435761u + 7u;
	for(size_t k = 0; k < (size_t)w * h * 4; k++) {
		x = x * 1103515245u + 12345u;
		img[k] = (uint8_t)(x >> 16);
		if(k % 4 == 3)
			img[k] = 255;
	}
	assert(lodepng_encode32_file(path, img, w, h) == 0);
	free(img);
}

static void put_festive(const char* pack, unsigned side, int skip) {
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++) {
		char name[64];
		seasonal_chest_tile_file(k, name, sizeof name);
		char path[400];
		snprintf(path, sizeof path, "%s/%s", pack, name);
		remove(path);
		if((int)k == skip)
			continue;
		put_png(pack, name, side, side, 900 + (uint32_t)k);
	}
}

static void fixture_build(void) {
	put_png("assets", "terrain.png", 256, 256, 1);
	put_png("assets", "particles.png", 128, 128, 2);
	put_png("assets", "font/default.png", 128, 128, 3);
	put_png("assets", "environment/clouds.png", 256, 256, 4);
	put_png("assets", "environment/rain.png", 64, 64, 5);
	put_png("assets", "anim.png", 256, 256, 6);
	put_png("assets", "gui/items.png", 256, 256, 7);
	put_png("assets", "controls.png", 256, 256, 8);
	put_png("assets", "misc/grasscolor.png", 256, 256, 9);
	put_png("assets", "misc/foliagecolor.png", 256, 256, 10);
	put_png("assets", "terrain/sun.png", 32, 32, 11);
	put_png("pack", "terrain.png", 256, 256, 21);
	put_png("pack2", "terrain.png", 256, 256, 31);
	/* pack3: its own terrain is not square -> refused -> bundled terrain */
	put_png("pack3", "terrain.png", 256, 128, 41);
	put_festive("pack3", 16, -1);
}

static uint64_t state_hash(void) {
	uint64_t h = PACK_CACHE_FNV_INIT;
	for(size_t k = 0; k < tex_cache_slot_count(); k++) {
		const struct tex_gfx* t = tex_cache_slot(k);
		uint32_t f[6] = {(uint32_t)t->width, (uint32_t)t->height,
						 (uint32_t)t->fmt, t->lods, t->linear,
						 (uint32_t)t->data_bytes};
		h = pack_cache_fnv(h, f, sizeof(f));
		if(t->data)
			h = pack_cache_fnv(h, t->data, t->data_bytes);
	}
	uint8_t tables[2 * TEXAT_MAX];
	tex_atlas_tables_export(tables, tables + TEXAT_MAX);
	return pack_cache_fnv(h, tables, sizeof(tables));
}

static void set_cache(bool on) {
	assert(config_set_string(&gstate.config_user, "pack.cache",
							 on ? "true" : "false"));
}
static void set_pack(const char* pack) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
}
/* The season the PRODUCTION tex_init will read: the force date. */
static void set_date(int mmdd) {
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
}
/* SEASONAL-ALWAYS-ON: the clock seam (force date 0 = the clock is used). */
static struct tm s_clock_tm;
static time_t fake_clock(void) {
	return (time_t)1;
}
static struct tm* fake_localtime(const time_t* t) {
	(void)t;
	return &s_clock_tm;
}
static void set_clock(int y, int m, int d) {
	memset(&s_clock_tm, 0, sizeof s_clock_tm);
	s_clock_tm.tm_year = y - 1900;
	s_clock_tm.tm_mon = m - 1;
	s_clock_tm.tm_mday = d;
	s_clock_tm.tm_hour = 12;
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", 0));
}
/* An old config.json's seasonal.auto (the removed switch). */
enum legacy_kind { LEGACY_ABSENT, LEGACY_0, LEGACY_1, LEGACY_STR, LEGACY_NEG,
				   LEGACY_OBJ, LEGACY_KINDS };
static const char* const kLegacyName[LEGACY_KINDS]
	= {"absent", "0", "1", "\"x\"", "-5", "{}"};
static void set_legacy(enum legacy_kind k) {
	JSON_Object* o = json_object(gstate.config_user.root);
	json_object_dotremove(o, "seasonal.auto");
	switch(k) {
		case LEGACY_0:
			assert(config_set_int(&gstate.config_user, "seasonal.auto", 0));
			break;
		case LEGACY_1:
			assert(config_set_int(&gstate.config_user, "seasonal.auto", 1));
			break;
		case LEGACY_STR:
			assert(config_set_string(&gstate.config_user, "seasonal.auto", "x"));
			break;
		case LEGACY_NEG:
			assert(config_set_int(&gstate.config_user, "seasonal.auto", -5));
			break;
		case LEGACY_OBJ:
			assert(json_object_dotset_value(o, "seasonal.auto",
											json_value_init_object())
				   == JSONSuccess);
			break;
		default: break;
	}
}
static uint64_t load_hash(void) {
	check(tex_init(), "tex_init");
	return state_hash();
}
static bool status_is(const char* s) {
	return strcmp(tex_cache_status(), s) == 0;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_chest_pack");
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal chest pack", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	test_fixture_dir("test_seasonal_chest_pack_tmp", s_fixture, sizeof(s_fixture));
	MKDIR(s_fixture);
	assert(CHDIR(s_fixture) == 0);
	fixture_build();
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	set_cache(false);
	set_pack("pack");

	set_date(615);
	uint64_t h_off = load_hash();
	check(seasonal_current() == SEASON_NONE, "C0 June: no season");

	put_festive("pack", 16, -1);
	set_date(615);
	check(load_hash() == h_off, "C0 a complete set outside December changes nothing");
	set_date(1215);
	uint64_t h_xmas = load_hash();
	check(seasonal_current() == SEASON_CHRISTMAS, "C1 the production tex_init read 1215");
	check(h_xmas != h_off, "C1 complete set in December: the atlas changes");

	set_date(1031);
	check(load_hash() == h_off && seasonal_current() == SEASON_HALLOWEEN,
		  "C2 Halloween: textures byte-identical to Off");

	put_festive("pack", 16, 6);
	set_date(1215);
	check(load_hash() == h_off, "C3 partial set (christmas_58 missing): normal chests");

	put_festive("pack", 16, -1);
	put_png("pack", "seasonal/christmas_41.png", 32, 32, 77);
	check(load_hash() == h_off, "C4 one wrong-sized file: normal chests");

	set_pack("pack2");
	set_date(615);
	uint64_t h2_off = load_hash();
	set_date(1215);
	check(load_hash() == h2_off, "C5 another pack without tiles: its normal look");

	set_pack("pack3");
	set_date(615);
	uint64_t h3_off = load_hash();
	set_date(1215);
	check(load_hash() == h3_off,
		  "C6 festive tiles never land on the bundled fallback terrain");

	set_pack("pack");
	put_festive("pack", 16, -1);
	set_date(1215);
	check(load_hash() == h_xmas, "C7 back to the complete set == C1");

	/* SEASONAL-ALWAYS-ON: the removed switch is ignored (RED on 604b28c30). */
	for(int k = 0; k < LEGACY_KINDS; k++) {
		char label[160];
		set_legacy((enum legacy_kind)k);
		set_clock(2026, 12, 15);
		uint64_t h = load_hash();
		snprintf(label, sizeof label,
				 "L1 old config seasonal.auto %s, December clock: Christmas == C1",
				 kLegacyName[k]);
		check(seasonal_current() == SEASON_CHRISTMAS && h == h_xmas, label);
	}
	set_legacy(LEGACY_0);
	set_clock(2026, 10, 31);
	{
		uint64_t h = load_hash();
		check(seasonal_current() == SEASON_HALLOWEEN && h == h_off,
			  "L2 old config seasonal.auto 0, Oct 31 clock: Halloween");
	}
	set_legacy(LEGACY_0);
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", 1215));
	{
		uint64_t h = load_hash();
		check(seasonal_current() == SEASON_CHRISTMAS && h == h_xmas,
			  "L3 old config seasonal.auto 0, forced 1215: Christmas == C1");
	}
	set_legacy(LEGACY_ABSENT);
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);

	/* the pack cache */
	set_cache(true);
	set_date(1215);
	uint64_t k1 = load_hash();
	check(status_is("miss") && k1 == h_xmas, "K1 Christmas: fresh, never published");
	uint64_t k1b = load_hash();
	check(status_is("miss") && k1b == h_xmas, "K1 warm: still fresh, never a HIT");
	set_date(615);
	uint64_t k2 = load_hash();
	check(status_is("written") && k2 == h_off,
		  "K2 Off: no Christmas generation exists; written fresh");
	(void)load_hash();
	check(status_is("hit"), "K2 the Off generation then HITS");
	set_date(1031);
	uint64_t k3 = load_hash();
	check(!status_is("hit") && !status_is("written") && k3 == h_off,
		  "K3 Halloween: own key, never the Off generation, never published");
	set_cache(false);

	assert(CHDIR("..") == 0);
	if(!getenv("SEASONAL_KEEP"))
		test_fixture_dir_cleanup(s_fixture);
	glfwDestroyWindow(gl);
	glfwTerminate();
	if(failures) {
		printf("test_seasonal_chest_pack: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_chest_pack: PASS");
	return 0;
}
