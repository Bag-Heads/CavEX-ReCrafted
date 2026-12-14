/*
	SEASONAL-BETA-E2E (lead ruling (d) 2026-11-24, INTEG-1122): the seasonal
	reader (texture.c / seasonal.c, production tex_init on a real GL context)
	uses exactly what the Beta importer (beta_import_season.c) writes.

	Input: a REAL imported Beta pack. The ctest fixture test
	test_beta_season_emit runs the production importer (bi_run_import) on the
	synthetic seeded-noise jar of test_beta_import_season and leaves the live
	pack at <emit dir>/texturepacks/Beta-1.7.3; argv[1] is that dir, argv[2]
	the repo root (the bundled assets/ are the shipped ones).

	Oracle, independent of the reader's apply code: for each season the pack
	has a folder for, a copy of the pack ("exp") gets the importer's files
	pasted into its BASE files by this test (terrain/<i>.png and items/<i>.png
	into terrain.png / gui/items.png, whole images over art/kz.png,
	terrain/sun.png, terrain/moon.png); exp's seasonal/ keeps only what cannot
	be pasted into a base file (the light layers, and the Easter mob skins,
	whose fallback rule depends on the pack having any). Then
	  load(Beta pack, day in the window) == load(exp, same day)
	over every texture slot and the atlas tables. A file the reader ignored or
	took from elsewhere (bundled fallback, another season) breaks equality.

	  E1 Christmas (Dec 25), E2 Holy Thursday (Apr 2 2026, holyweek/),
	  E3 Easter Sunday octave (Apr 9 2026, easter/): equality as above, and
	     the reader opened and applied the pack's files (stats > 0).
	  E4 the sheep fallback (ruling (b) + part B): the importer writes NO
	     easter/mob/sheep.png; at Easter the sheep body is the pack's own
	     NORMAL mob/sheep.png (never the bundled Easter lamb), while
	     sheep_fur and chicken are the pack's Easter files, byte for byte.
	  E5 Off (a forced out-of-season date, 0615, over an Easter day clock; the
	     looks are always on, SEASONAL-ALWAYS-ON): the pack loads as exp with
	     no seasonal/ at all (nothing of the importer's seasonal files is read).
*/
#include <assert.h>
#include <dirent.h>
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

/* ---- files ---------------------------------------------------------------- */
static void mkdir_p(const char* path) {
	char buf[600];
	snprintf(buf, sizeof(buf), "%.599s", path);
	for(char* p = buf + 1; *p; p++)
		if(*p == '/') {
			*p = '\0';
			MKDIR(buf);
			*p = '/';
		}
	MKDIR(buf);
}
static bool is_dir(const char* p) {
	struct stat st;
	return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static bool is_file(const char* p) {
	struct stat st;
	return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}
static void copy_file(const char* from, const char* to) {
	FILE* a = fopen(from, "rb");
	assert(a);
	FILE* b = fopen(to, "wb");
	assert(b);
	char buf[8192];
	size_t n;
	while((n = fread(buf, 1, sizeof buf, a)) > 0)
		assert(fwrite(buf, 1, n, b) == n);
	fclose(a);
	assert(fclose(b) == 0);
}
/* skip: a top-level name to leave out (NULL: none) */
static void copy_tree(const char* from, const char* to, const char* skip) {
	mkdir_p(to);
	DIR* d = opendir(from);
	assert(d);
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")
		   || (skip && !strcmp(e->d_name, skip)))
			continue;
		char a[600], b[600];
		snprintf(a, sizeof a, "%s/%s", from, e->d_name);
		snprintf(b, sizeof b, "%s/%s", to, e->d_name);
		if(is_dir(a))
			copy_tree(a, b, NULL);
		else
			copy_file(a, b);
	}
	closedir(d);
}
static uint8_t* png(const char* path, unsigned* w, unsigned* h) {
	uint8_t* px = NULL;
	if(lodepng_decode32_file(&px, w, h, path))
		return NULL;
	return px;
}

/* ---- the oracle's own paste (independent of seasonal_tile_apply) ---------- */
/* Paste every <dir>/<idx>.png tile of the pack into sheet <exp>/<sheet>. */
static unsigned paste_tiles(const char* dir, const char* sheet_path) {
	if(!is_dir(dir))
		return 0;
	unsigned sw, sh;
	uint8_t* sheet = png(sheet_path, &sw, &sh);
	assert(sheet && sw == sh && sw % 16 == 0);
	unsigned t = sw / 16, n = 0;
	DIR* d = opendir(dir);
	struct dirent* e;
	while((e = readdir(d))) {
		char* end = NULL;
		unsigned long idx = strtoul(e->d_name, &end, 10);
		if(end == e->d_name || strcmp(end, ".png") || idx > 255)
			continue;
		char p[600];
		snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
		unsigned w, h;
		uint8_t* tile = png(p, &w, &h);
		assert(tile && w == t && h == t);
		for(unsigned y = 0; y < t; y++)
			memcpy(sheet + (((idx / 16) * t + y) * sw + (idx % 16) * t) * 4,
				   tile + (size_t)y * t * 4, (size_t)t * 4);
		free(tile);
		n++;
	}
	closedir(d);
	assert(lodepng_encode32_file(sheet_path, sheet, sw, sh) == 0);
	free(sheet);
	return n;
}
static unsigned whole(const char* src, const char* dst) {
	if(!is_file(src))
		return 0;
	copy_file(src, dst);
	return 1;
}

/* Build exp_<season> from pack "beta": base files with the season pasted in;
 * seasonal/<season>/ keeps only the light layers and (Easter) the mob skins. */
static unsigned build_expected(const char* season, char* exp, size_t len) {
	snprintf(exp, len, "exp_%s", season);
	copy_tree("beta", exp, "seasonal");
	char s[300], a[600], b[600];
	snprintf(s, sizeof s, "beta/seasonal/%s", season);
	unsigned n = 0;
	snprintf(a, sizeof a, "%s/terrain", s);
	snprintf(b, sizeof b, "%s/terrain.png", exp);
	n += paste_tiles(a, b);
	snprintf(a, sizeof a, "%s/items", s);
	snprintf(b, sizeof b, "%s/gui/items.png", exp);
	n += paste_tiles(a, b);
	static const char* const pairs[][2] = {
		{"art/kz.png", "art/kz.png"}, {"sun.png", "terrain/sun.png"},
		{"moon.png", "terrain/moon.png"}};
	for(size_t k = 0; k < 3; k++) {
		snprintf(a, sizeof a, "%s/%s", s, pairs[k][0]);
		snprintf(b, sizeof b, "%s/%s", exp, pairs[k][1]);
		n += whole(a, b);
	}
	snprintf(a, sizeof a, "%s/terrain-lights", s);
	if(is_dir(a)) {
		snprintf(b, sizeof b, "%s/seasonal/%s/terrain-lights", exp, season);
		copy_tree(a, b, NULL);
	}
	snprintf(a, sizeof a, "%s/mob", s);
	if(is_dir(a)) {
		snprintf(b, sizeof b, "%s/seasonal/%s/mob", exp, season);
		copy_tree(a, b, NULL);
	}
	return n;
}

/* ---- loads ----------------------------------------------------------------- */
static struct tm s_tm;
static time_t fake_clock(void) {
	return (time_t)1;
}
static struct tm* fake_localtime(const time_t* t) {
	(void)t;
	return &s_tm;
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
static uint64_t load(const char* pack, int on, int y, int m, int d) {
	memset(&s_tm, 0, sizeof s_tm);
	s_tm.tm_year = y - 1900;
	s_tm.tm_mon = m - 1;
	s_tm.tm_mday = d;
	s_tm.tm_hour = 12;
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
	/* on = the clock's season; Off = forced out of season (0615) */
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date",
						  on ? 0 : 615));
	check(tex_init(), "tex_init");
	return state_hash();
}
static bool slot_is_file(const struct tex_gfx* t, const char* path) {
	unsigned w, h;
	uint8_t* px = png(path, &w, &h);
	bool same = px && t->data && t->width == (int)w && t->height == (int)h
		&& memcmp(t->data, px, (size_t)w * h * 4) == 0;
	free(px);
	return same;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_beta_pack_e2e");
	if(argc < 3) {
		fprintf(stderr, "usage: %s <emit dir> <repo root>\n", argv[0]);
		return 2;
	}
	char pack_src[600], assets_src[600];
	snprintf(pack_src, sizeof pack_src, "%s/texturepacks/Beta-1.7.3", argv[1]);
	snprintf(assets_src, sizeof assets_src, "%s/assets", argv[2]);
	char src_seasonal[640];
	snprintf(src_seasonal, sizeof src_seasonal, "%s/seasonal", pack_src);
	check(is_dir(src_seasonal), "setup: the importer wrote seasonal/ into the live Beta pack");

	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal beta e2e", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	char fixture[128];
	test_fixture_dir("test_seasonal_beta_pack_e2e_tmp", fixture, sizeof(fixture));
	MKDIR(fixture);
	assert(CHDIR(fixture) == 0);
	copy_tree(assets_src, "assets", NULL);
	copy_tree(pack_src, "beta", NULL);
	copy_tree("beta", "beta_off", "seasonal");

	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	assert(config_set_string(&gstate.config_user, "pack.cache", "false"));
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);

	static const struct {
		const char* season;
		int y, m, d;
		const char* label;
	} days[] = {
		{"christmas", 2026, 12, 25, "E1 Christmas"},
		{"holyweek", 2026, 4, 2, "E2 Holy Thursday (holyweek/)"},
		{"easter", 2026, 4, 9, "E3 Easter octave (easter/)"},
	};
	for(size_t k = 0; k < sizeof days / sizeof days[0]; k++) {
		char exp[64], dir[600], label[200];
		snprintf(dir, sizeof dir, "beta/seasonal/%s", days[k].season);
		if(!is_dir(dir)) {
			snprintf(label, sizeof label, "%s: the importer wrote seasonal/%s/", days[k].label,
					 days[k].season);
			check(false, label);
			continue;
		}
		unsigned pasted = build_expected(days[k].season, exp, sizeof exp);
		uint64_t want = load(exp, 1, days[k].y, days[k].m, days[k].d);
		uint64_t got = load("beta", 1, days[k].y, days[k].m, days[k].d);
		const struct tex_seasonal_stats* st = tex_seasonal_stats();
		snprintf(label, sizeof label,
				 "%s: Beta pack in the window == its base files with the importer's %u files pasted in (all slots + atlas tables)",
				 days[k].label, pasted);
		check(pasted > 0 && got == want, label);
		snprintf(label, sizeof label, "%s: the reader opened the pack's seasonal files", days[k].label);
		check(st->files_opened > 0, label);
		uint64_t off = load("beta_off", 1, days[k].y, days[k].m, days[k].d);
		snprintf(label, sizeof label, "%s: and differs from the same pack without seasonal/", days[k].label);
		check(got != off, label);
	}

	/* E4: the sheep fallback */
	check(!is_file("beta/seasonal/easter/mob/sheep.png"),
		  "E4 contract: the importer writes no easter/mob/sheep.png");
	check(is_file("beta/mob/sheep.png") && is_file("beta/seasonal/easter/mob/sheep_fur.png")
			  && is_file("beta/seasonal/easter/mob/chicken.png"),
		  "E4 setup: normal sheep + Easter sheep_fur/chicken present in the pack");
	load("beta", 1, 2026, 4, 9);
	check(slot_is_file(&texture_sheep, "beta/mob/sheep.png"),
		  "E4 Easter: the sheep body is the pack's NORMAL mob/sheep.png (not the bundled Easter lamb)");
	check(!slot_is_file(&texture_sheep, "assets/seasonal/easter/mob/sheep.png"),
		  "E4 Easter: the bundled Easter sheep body is not used for the Beta pack");
	check(slot_is_file(&texture_sheep_fur, "beta/seasonal/easter/mob/sheep_fur.png"),
		  "E4 Easter: sheep_fur is the importer's Easter file, byte for byte");
	check(slot_is_file(&texture_chicken, "beta/seasonal/easter/mob/chicken.png"),
		  "E4 Easter: chicken is the importer's Easter file, byte for byte");

	/* E5: forced 0615 over an Easter day clock loads the pack as if it had
	 * no seasonal/ */
	check(load("beta", 0, 2026, 4, 9) == load("beta_off", 0, 2026, 4, 9),
		  "E5 Off on Easter day: the Beta pack loads exactly as without its seasonal/ folder");

	/* E6: upgraded 0.1.0/0.1.1/0.1.2 Beta pack (NO seasonal/ folder and NO
	 * "seasonal/" entries in .cavewii-pack.json) produces the EXACT SAME
	 * holiday textures in memory as a freshly re-imported pack, with zero
	 * disk writes and zero re-import. */
	copy_tree("beta", "beta_upgrade", "seasonal");
	{
		JSON_Value* mv = json_parse_file("beta_upgrade/.cavewii-pack.json");
		assert(mv);
		JSON_Object* mo = json_value_get_object(mv);
		JSON_Array* files = json_object_get_array(mo, "files");
		assert(files);
		for(size_t i = json_array_get_count(files); i > 0; i--) {
			JSON_Object* fo = json_array_get_object(files, i - 1);
			const char* p = fo ? json_object_get_string(fo, "path") : NULL;
			if(p && strncmp(p, "seasonal/", 9) == 0)
				json_array_remove(files, i - 1);
		}
		assert(json_serialize_to_file_pretty(mv, "beta_upgrade/.cavewii-pack.json")
			   == JSONSuccess);
		json_value_free(mv);
	}
	for(size_t k = 0; k < sizeof days / sizeof days[0]; k++) {
		char label[220];
		uint64_t fresh = load("beta", 1, days[k].y, days[k].m, days[k].d);
		uint64_t upg = load("beta_upgrade", 1, days[k].y, days[k].m, days[k].d);
		snprintf(label, sizeof label,
				 "E6 %s: upgraded Beta pack without seasonal/ == freshly imported pack (all slots + atlas tables)",
				 days[k].label);
		check(upg == fresh, label);
	}
	check(!is_dir("beta_upgrade/seasonal"),
		  "E6 read-only: upgraded Beta pack fallback wrote no seasonal/ files to disk");
	load("beta_upgrade", 1, 2026, 4, 9);
	check(slot_is_file(&texture_sheep, "beta_upgrade/mob/sheep.png"),
		  "E6 Easter: upgraded Beta pack keeps its own normal mob/sheep.png body");
	check(load("beta_upgrade", 0, 2026, 4, 9) == load("beta_off", 0, 2026, 4, 9),
		  "E6 Off on Easter day: upgraded Beta pack stays plain outside season");

	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
	assert(CHDIR("..") == 0);
	test_fixture_dir_cleanup(fixture);
	if(failures) {
		printf("test_seasonal_beta_pack_e2e: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_beta_pack_e2e: PASS");
	return 0;
}
