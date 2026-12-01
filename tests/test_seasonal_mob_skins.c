/*
	EASTER-TEXTURES r2: the Easter mob skins and the lead amendment
	(merge/SEASONAL-EASTER-CONTRACT.md, "Lead amendment 2026-11-24 (r1
	review)"): ANY pack's own seasonal/easter/mob/*.png overrides the bundled
	fallback skins; the bundled Easter skins are used only when the pack has
	none. Production tex_init, real GL context, synthetic roots on disk, the
	date on the seasonal clock seam (Easter 2026 = Apr 5).

	  M1 a pack with its own normal skins + Easter skins: its Easter skins
	     (the source-root rule).
	  M2 a pack with NO normal skins but Easter skins (Isabella II's case, and
	     the imported Beta pack's): its Easter skins, over the bundled fallback.
	  M3 a pack with no Easter skin at all: the BUNDLED Easter skins.
	  M4 PARTIAL set, lead rule (part B a59d26be9: the Beta pack writes
	     sheep_fur + chicken but no sheep): a pack with ANY Easter skin keeps
	     the NORMAL skin for each one it does not ship -- never the bundled
	     Easter skin (no bundled lamb body under a Beta bow fur). Both a pack
	     with its own normal skins (the Beta case) and one without (bundled
	     normal fallback).
	  M5 a wrong-sized pack skin: refused -> the normal skin; the others as M4.
	  M6 Off, Easter - 8 / + 8, Holy Week: the normal skins, no seasonal file
	     opened outside the window.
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
#include "parson/parson.h"
#include "game/game_state.h"
#include "game/seasonal.h"
#include "lodepng/lodepng.h"
#include "platform/texture.h"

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
static uint8_t* gen(unsigned w, unsigned h, uint32_t seed) {
	uint8_t* img = malloc((size_t)w * h * 4);
	assert(img);
	uint32_t x = seed * 2654435761u + 7u;
	for(size_t k = 0; k < (size_t)w * h * 4; k++) {
		x = x * 1103515245u + 12345u;
		img[k] = (uint8_t)(x >> 16);
		if(k % 4 == 3)
			img[k] = 255;
	}
	return img;
}
static void put(const char* root, const char* rel, unsigned w, unsigned h, uint32_t seed) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	char dir[400];
	snprintf(dir, sizeof dir, "%s", path);
	*strrchr(dir, '/') = 0;
	mkdir_p(dir);
	uint8_t* img = gen(w, h, seed);
	assert(lodepng_encode32_file(path, img, w, h) == 0);
	free(img);
}

static const char* const MOB[3] = {"sheep.png", "sheep_fur.png", "chicken.png"};
/* seeds: normal bundled 100+k, bundled easter 200+k, pack own normal
 * 300+k, pack easter 400+k (per pack: + 1000 * pack) */
static void fixture_build(void) {
	put("assets", "terrain.png", 256, 256, 1);
	put("assets", "particles.png", 128, 128, 2);
	put("assets", "font/default.png", 128, 128, 3);
	put("assets", "environment/clouds.png", 256, 256, 4);
	put("assets", "environment/rain.png", 64, 64, 5);
	put("assets", "anim.png", 256, 256, 6);
	put("assets", "gui/items.png", 256, 256, 7);
	put("assets", "controls.png", 256, 256, 8);
	put("assets", "misc/grasscolor.png", 256, 256, 9);
	put("assets", "misc/foliagecolor.png", 256, 256, 10);
	put("assets", "terrain/sun.png", 32, 32, 11);
	put("assets", "art/kz.png", 256, 256, 12);
	put("assets", "terrain/moon.png", 32, 32, 13);
	for(int k = 0; k < 3; k++) {
		char rel[80];
		snprintf(rel, sizeof rel, "mob/%s", MOB[k]);
		put("assets", rel, 64, 32, 100u + (unsigned)k);
		snprintf(rel, sizeof rel, "seasonal/easter/mob/%s", MOB[k]);
		put("assets", rel, 64, 32, 200u + (unsigned)k);
	}
	/* p1: own normal + own Easter skins */
	put("p1", "terrain.png", 256, 256, 21);
	for(int k = 0; k < 3; k++) {
		char rel[80];
		snprintf(rel, sizeof rel, "mob/%s", MOB[k]);
		put("p1", rel, 64, 32, 1300u + (unsigned)k);
		snprintf(rel, sizeof rel, "seasonal/easter/mob/%s", MOB[k]);
		put("p1", rel, 64, 32, 1400u + (unsigned)k);
	}
	/* p2: no normal skins, own Easter skins (Isabella II / Beta pack) */
	put("p2", "terrain.png", 256, 256, 22);
	for(int k = 0; k < 3; k++) {
		char rel[80];
		snprintf(rel, sizeof rel, "seasonal/easter/mob/%s", MOB[k]);
		put("p2", rel, 64, 32, 2400u + (unsigned)k);
	}
	/* p3: neither */
	put("p3", "terrain.png", 256, 256, 23);
	/* p4: only sheep_fur */
	put("p4", "terrain.png", 256, 256, 24);
	put("p4", "seasonal/easter/mob/sheep_fur.png", 64, 32, 4401);
	/* p6: the Beta case -- own normal skins, Easter sheep_fur + chicken only */
	put("p6", "terrain.png", 256, 256, 26);
	for(int k = 0; k < 3; k++) {
		char rel[80];
		snprintf(rel, sizeof rel, "mob/%s", MOB[k]);
		put("p6", rel, 64, 32, 6300u + (unsigned)k);
	}
	put("p6", "seasonal/easter/mob/sheep_fur.png", 64, 32, 6401);
	put("p6", "seasonal/easter/mob/chicken.png", 64, 32, 6402);
	/* p5: a wrong-sized chicken, good sheep */
	put("p5", "terrain.png", 256, 256, 25);
	put("p5", "seasonal/easter/mob/sheep.png", 64, 32, 5400);
	put("p5", "seasonal/easter/mob/chicken.png", 32, 32, 5402);
}

static struct tm s_tm;
static time_t fake_clock(void) {
	return (time_t)1;
}
static struct tm* fake_localtime(const time_t* t) {
	(void)t;
	return &s_tm;
}
static void load(const char* pack, int on, int m, int d) {
	memset(&s_tm, 0, sizeof s_tm);
	s_tm.tm_year = 2026 - 1900;
	s_tm.tm_mon = m - 1;
	s_tm.tm_mday = d;
	s_tm.tm_hour = 12;
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
	/* on = the clock's season; Off = forced out of season (0615), the looks
	 * are always on (SEASONAL-ALWAYS-ON) */
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date",
						  on ? 0 : 615));
	check(tex_init(), "tex_init");
}
static bool slot_is(const struct tex_gfx* t, uint32_t seed) {
	if(!t->data || t->width != 64 || t->height != 32)
		return false;
	uint8_t* want = gen(64, 32, seed);
	bool same = memcmp(t->data, want, 64 * 32 * 4) == 0;
	free(want);
	return same;
}
static const struct tex_gfx* slot(int k) {
	return k == 0 ? &texture_sheep : k == 1 ? &texture_sheep_fur : &texture_chicken;
}
static void expect(const char* label, const uint32_t seeds[3]) {
	bool ok = true;
	for(int k = 0; k < 3; k++)
		ok = ok && slot_is(slot(k), seeds[k]);
	check(ok, label);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_mob_skins");
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal mob skins", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);
	test_fixture_dir("test_seasonal_mob_skins_tmp", s_fixture, sizeof(s_fixture));
	MKDIR(s_fixture);
	assert(CHDIR(s_fixture) == 0);
	fixture_build();
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	assert(config_set_string(&gstate.config_user, "pack.cache", "false"));
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);

	const uint32_t bundled[3] = {100, 101, 102}, bundled_e[3] = {200, 201, 202};
	load("p1", 1, 4, 9);
	{
		const uint32_t w[3] = {1400, 1401, 1402};
		expect("M1 own normal + own Easter skins: the pack's Easter skins", w);
	}
	load("p2", 1, 4, 9);
	{
		const uint32_t w[3] = {2400, 2401, 2402};
		expect("M2 no normal skins, own Easter skins: the pack's Easter skins over the bundled fallback (lead amendment)", w);
	}
	load("p3", 1, 4, 9);
	expect("M3 neither: the bundled Easter skins", bundled_e);
	load("p4", 1, 4, 9);
	{
		const uint32_t w[3] = {100, 4401, 102};
		expect("M4 partial set, no normal skins: sheep_fur the pack's Easter one, sheep + chicken the NORMAL (bundled normal) ones", w);
	}
	load("p6", 1, 4, 9);
	{
		const uint32_t w[3] = {6300, 6401, 6402};
		expect("M4b partial set, own normal skins (Beta case): sheep = the pack's own NORMAL body, fur + chicken its Easter ones", w);
	}
	load("p5", 1, 4, 9);
	{
		const uint32_t w[3] = {5400, 101, 102};
		expect("M5 wrong-sized pack chicken refused (normal chicken); sheep the pack's; fur normal (partial set)", w);
	}
	load("assets", 1, 4, 9);
	expect("M3b the bundled pack itself at Easter: the bundled Easter skins", bundled_e);
	/* M6: outside the window and Off, every pack */
	static const char* const packs[] = {"assets", "p1", "p2", "p3", "p4", "p5", "p6"};
	static const int days[][3] = {{0, 4, 9}, {1, 3, 28}, {1, 4, 13}, {1, 4, 3}, {1, 6, 15}};
	bool ok = true;
	for(size_t p = 0; p < sizeof packs / sizeof packs[0]; p++)
		for(size_t d = 0; d < sizeof days / sizeof days[0]; d++) {
			load(packs[p], days[d][0], days[d][1], days[d][2]);
			/* p1 and p6 ship their own normal skins */
			for(int k = 0; k < 3; k++)
				ok = ok && slot_is(slot(k), p == 1 ? 1300u + (unsigned)k
											: p == 6 ? 6300u + (unsigned)k : bundled[k]);
			if(days[d][1] != 4 || days[d][2] != 3) /* Holy Week opens its folder */
				ok = ok && tex_seasonal_stats()->files_opened == 0;
		}
	check(ok, "M6 Off, Easter-8/+8, Holy Week, June: the normal skins in every pack, nothing opened outside the window");

	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
	assert(CHDIR("..") == 0);
	test_fixture_dir_cleanup(s_fixture);
	if(failures) {
		printf("test_seasonal_mob_skins: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_mob_skins: PASS");
	return 0;
}
