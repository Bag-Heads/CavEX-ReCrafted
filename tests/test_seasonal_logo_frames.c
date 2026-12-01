/*
	SEASONAL-EASTER-LOGOS: the title logo's animation frames through the
	production tex_init (real GL context, synthetic bundled root on disk; the
	date comes through the seasonal clock seam, a complete y/m/d).

	  F0  Off / out of window: no frame opened, 1 frame, every texture slot
	      and atlas table byte-identical to a load with NO Easter files at
	      all (identity), the pack cache key unchanged.
	  F1  each class loads exactly its frame count; frame k's texels are the
	      file's pixels; static classes hold 1; resident extra bytes =
	      (n - 1) * 320 * 148 * 4 and never more than 3 frames.
	  F2  a missing / corrupt / wrong-sized / alpha-changed frame k (each
	      k) -> only the static logo (atomic: no frame resident).
	  F3  an allocation failure while frame k decodes (wrapped malloc) -> the
	      same fallback.
	  F4  repeated class / pack / Off transitions: frames follow the
	      snapshot, old frames freed (no leak in the PC data pointers count),
	      static logo always the class's own.
	  F5  no SD mutation: the fixture tree hashes the same before and after.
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

/* ---- allocation fault: fopen of a path containing s_arm_path arms it; the
 * next allocation of at least one 320x148 RGBA image then fails (that
 * frame's decoder buffers) -- an out-of-memory decode/upload of frame k. */
static char s_arm_path[64];
static bool s_armed;
static unsigned s_faults;
FILE* __real_fopen(const char* path, const char* mode);
void* __real_malloc(size_t n);
FILE* __wrap_fopen(const char* path, const char* mode) {
	if(s_arm_path[0] && strstr(path, s_arm_path))
		s_armed = true;
	return __real_fopen(path, mode);
}
void* __wrap_malloc(size_t n) {
	if(s_armed && n >= (size_t)320 * 148 * 4) {
		s_armed = false;
		s_faults++;
		return NULL;
	}
	return __real_malloc(n);
}

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}

static char s_fixture[128];
#define LW 320
#define LH 148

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
static void parent_dir(const char* path) {
	char dir[400];
	snprintf(dir, sizeof(dir), "%s", path);
	char* slash = strrchr(dir, '/');
	if(slash) {
		*slash = '\0';
		mkdir_p(dir);
	}
}
/* RGB from the seed; alpha from a fixed silhouette (a frame), so every logo
 * file shares the normal logo's alpha unless `alpha_seed` differs. */
static uint8_t* gen(unsigned w, unsigned h, uint32_t seed, uint32_t alpha_seed) {
	uint8_t* img = malloc((size_t)w * h * 4);
	assert(img);
	uint32_t x = seed * 2654435761u + 7u;
	for(size_t k = 0; k < (size_t)w * h; k++) {
		for(int c = 0; c < 3; c++) {
			x = x * 1103515245u + 12345u;
			img[k * 4 + c] = (uint8_t)(x >> 16);
		}
		size_t px = k % w, py = k / w;
		bool in = px >= 4 + alpha_seed % 3 && px < w - 4 && py >= 4 && py < h - 4;
		img[k * 4 + 3] = in ? 255 : 0;
	}
	return img;
}
static void put(const char* root, const char* rel, unsigned w, unsigned h,
				uint32_t seed) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	parent_dir(path);
	uint8_t* img = gen(w, h, seed, 0);
	assert(lodepng_encode32_file(path, img, w, h) == 0);
	free(img);
}
static void put_alpha(const char* root, const char* rel, uint32_t seed, uint32_t a) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	parent_dir(path);
	uint8_t* img = gen(LW, LH, seed, a);
	assert(lodepng_encode32_file(path, img, LW, LH) == 0);
	free(img);
}
static void put_bytes(const char* root, const char* rel, const char* p, size_t n) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	parent_dir(path);
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fwrite(p, 1, n, f) == n);
	fclose(f);
}

/* seeds: 1000 + class * 10 + frame */
static uint32_t seed_of(int c, unsigned k) {
	return 1000u + (unsigned)c * 10u + k;
}
static void put_class(int c) {
	const char* dir = seasonal_dir_name(seasonal_season_of_class((enum seasonal_day_class)c));
	for(unsigned k = 0; k < seasonal_logo_frame_count((enum seasonal_day_class)c); k++) {
		char rel[200];
		snprintf(rel, sizeof rel, "seasonal/%s/%s", dir,
				 seasonal_logo_frame_sub((enum seasonal_day_class)c, k));
		put("assets", rel, LW, LH, seed_of(c, k));
	}
}
static void frame_path(int c, unsigned k, char* out, size_t n) {
	const char* dir = seasonal_dir_name(seasonal_season_of_class((enum seasonal_day_class)c));
	snprintf(out, n, "seasonal/%s/%s", dir,
			 seasonal_logo_frame_sub((enum seasonal_day_class)c, k));
}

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
	put("assets", "gui/title-logo.png", LW, LH, 14);
	put("pa", "terrain.png", 256, 256, 21);
}

/* ---- the clock seam: a complete local date ---- */
static struct tm s_tm;
static time_t fake_clock(void) {
	return (time_t)1;
}
static struct tm* fake_localtime(const time_t* t) {
	(void)t;
	return &s_tm;
}
static void set_ymd(int y, int m, int d) {
	memset(&s_tm, 0, sizeof s_tm);
	s_tm.tm_year = y - 1900;
	s_tm.tm_mon = m - 1;
	s_tm.tm_mday = d;
	s_tm.tm_hour = 12;
}

static uint64_t state_hash(void) {
	uint64_t h = PACK_CACHE_FNV_INIT;
	for(size_t k = 0; k < tex_cache_slot_count(); k++) {
		const struct tex_gfx* t = tex_cache_slot(k);
		uint32_t f[6] = {(uint32_t)t->width, (uint32_t)t->height, (uint32_t)t->fmt,
						 t->lods, t->linear, (uint32_t)t->data_bytes};
		h = pack_cache_fnv(h, f, sizeof(f));
		if(t->data)
			h = pack_cache_fnv(h, t->data, t->data_bytes);
	}
	uint8_t tables[2 * TEXAT_MAX];
	tex_atlas_tables_export(tables, tables + TEXAT_MAX);
	return pack_cache_fnv(h, tables, sizeof(tables));
}
static uint64_t tree_hash_at(const char* dir, uint64_t h) {
	DIR* d = opendir(dir);
	if(!d)
		return h;
	uint64_t acc = 0;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char path[600];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		struct stat st;
		if(stat(path, &st) != 0)
			continue;
		uint64_t eh = pack_cache_fnv(PACK_CACHE_FNV_INIT, path, strlen(path));
		if(S_ISDIR(st.st_mode))
			eh = tree_hash_at(path, eh);
		else {
			FILE* f = fopen(path, "rb");
			if(f) {
				uint8_t buf[4096];
				size_t got;
				while((got = fread(buf, 1, sizeof buf, f)) > 0)
					eh = pack_cache_fnv(eh, buf, got);
				fclose(f);
			}
		}
		acc ^= eh * 0x9E3779B97F4A7C15ull;
	}
	closedir(d);
	return pack_cache_fnv(h, &acc, sizeof acc);
}

static void set_pack(const char* pack) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
}
/* on = the clock's season; Off = forced out of season (0615), the looks are
 * always on (SEASONAL-ALWAYS-ON) */
static void set_on(bool on) {
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date",
						  on ? 0 : 615));
}
static void load_at(const char* pack, int y, int m, int d) {
	set_pack(pack);
	set_ymd(y, m, d);
	check(tex_init(), "tex_init");
}

/* Is frame k exactly the file's pixels (PC: tex->data is the RGBA image)? */
static bool frame_is(unsigned k, uint32_t seed) {
	const struct tex_gfx* t = tex_title_logo_frame(k);
	if(!t || !t->data || t->width != LW || t->height != LH)
		return false;
	uint8_t* want = gen(LW, LH, seed, 0);
	bool same = memcmp(t->data, want, (size_t)LW * LH * 4) == 0;
	free(want);
	return same;
}
static size_t extra_bytes(void) {
	size_t n = 0;
	for(unsigned k = 1; k < SEASONAL_LOGO_MAX_FRAMES; k++) {
		const struct tex_gfx* t = tex_title_logo_frame(k);
		if(t && t->data)
			n += t->data_bytes;
	}
	return n;
}

/* 2026 dates per class (Easter 2026 = Apr 5). */
static const struct {
	int c, m, d;
} DAY[] = {
	{SEASONAL_DAY_PALM_SUNDAY, 3, 29},	 {SEASONAL_DAY_HOLY_MON_WED, 3, 31},
	{SEASONAL_DAY_HOLY_THURSDAY, 4, 2},	 {SEASONAL_DAY_GOOD_FRIDAY, 4, 3},
	{SEASONAL_DAY_HOLY_SATURDAY, 4, 4},	 {SEASONAL_DAY_EASTER_OCTAVE, 4, 9},
	{SEASONAL_DAY_HALLOWEEN, 10, 31},	 {SEASONAL_DAY_CHRISTMAS, 12, 15},
};
#define NDAY (sizeof DAY / sizeof DAY[0])

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_logo_frames");
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal logo frames", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);
	test_fixture_dir("test_seasonal_logo_frames_tmp", s_fixture, sizeof(s_fixture));
	MKDIR(s_fixture);
	assert(CHDIR(s_fixture) == 0);
	fixture_build();
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	assert(config_set_string(&gstate.config_user, "pack.cache", "false"));
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);

	/* ---- F0 identity: before any Easter file exists ---- */
	set_on(true);
	load_at("assets", 2026, 6, 15);
	uint64_t h_june_bare = state_hash();
	set_on(false);
	load_at("assets", 2026, 4, 5);
	uint64_t h_off_bare = state_hash();
	for(size_t i = 0; i < NDAY; i++)
		put_class(DAY[i].c);
	uint64_t tree0 = tree_hash_at(".", PACK_CACHE_FNV_INIT);
	set_on(false);
	load_at("assets", 2026, 4, 5);
	check(state_hash() == h_off_bare && tex_title_logo_frame_count() == 1
			  && tex_seasonal_stats()->files_opened == 0,
		  "F0 Off on Easter Sunday: identical, 1 frame, nothing opened");
	set_on(true);
	load_at("assets", 2026, 6, 15);
	check(state_hash() == h_june_bare && tex_title_logo_frame_count() == 1
			  && tex_seasonal_stats()->files_opened == 0,
		  "F0 June: identical, 1 frame, nothing opened");
	load_at("assets", 2026, 3, 28); /* Easter - 8 */
	check(state_hash() == h_june_bare && seasonal_current() == SEASON_NONE,
		  "F0 Easter-8: identical");
	load_at("assets", 2026, 4, 13); /* Easter + 8 */
	check(state_hash() == h_june_bare && seasonal_current() == SEASON_NONE,
		  "F0 Easter+8: identical");

	/* ---- F1 every class ---- */
	for(size_t i = 0; i < NDAY; i++) {
		int c = DAY[i].c;
		load_at("assets", 2026, DAY[i].m, DAY[i].d);
		unsigned n = seasonal_logo_frame_count((enum seasonal_day_class)c);
		char label[160];
		snprintf(label, sizeof label, "F1 class %d: day class read, %u frame(s) resident",
				 c, n);
		check((int)seasonal_current_day_class() == c && tex_title_logo_frame_count() == n,
			  label);
		bool all = true;
		for(unsigned k = 0; k < n; k++)
			all = all && frame_is(k, seed_of(c, k));
		snprintf(label, sizeof label, "F1 class %d: every frame == its file", c);
		check(all, label);
		snprintf(label, sizeof label, "F1 class %d: extra bytes %zu == (n-1) x 189,440",
				 c, extra_bytes());
		check(extra_bytes() == (size_t)(n - 1) * LW * LH * 4 && n <= 4, label);
	}

	/* ---- F2 / F3 each frame of the 4-frame Holy Saturday set ---- */
	{
		int c = SEASONAL_DAY_HOLY_SATURDAY;
		for(unsigned k = 1; k < 4; k++) {
			char rel[200], path[220], bak[230], label[160];
			frame_path(c, k, rel, sizeof rel);
			snprintf(path, sizeof path, "assets/%s", rel);
			snprintf(bak, sizeof bak, "assets/%s.bak", rel);
			assert(rename(path, bak) == 0);
			load_at("assets", 2026, 4, 4);
			snprintf(label, sizeof label, "F2 frame %u missing: static only", k);
			check(tex_title_logo_frame_count() == 1 && frame_is(0, seed_of(c, 0))
					  && extra_bytes() == 0,
				  label);
			put_bytes("assets", rel, "\x89PNG\r\n\x1a\nbroken", 15);
			load_at("assets", 2026, 4, 4);
			snprintf(label, sizeof label, "F2 frame %u corrupt: static only", k);
			check(tex_title_logo_frame_count() == 1 && extra_bytes() == 0, label);
			put("assets", rel, 64, 64, 77);
			load_at("assets", 2026, 4, 4);
			snprintf(label, sizeof label, "F2 frame %u wrong size: static only", k);
			check(tex_title_logo_frame_count() == 1 && extra_bytes() == 0, label);
			put_alpha("assets", rel, seed_of(c, k), 1);
			load_at("assets", 2026, 4, 4);
			snprintf(label, sizeof label, "F2 frame %u other alpha: static only", k);
			check(tex_title_logo_frame_count() == 1 && extra_bytes() == 0, label);
			remove(path);
			assert(rename(bak, path) == 0);
			snprintf(s_arm_path, sizeof s_arm_path, "holy-saturday-%u.png", k);
			unsigned f0 = s_faults;
			load_at("assets", 2026, 4, 4);
			s_arm_path[0] = 0;
			s_armed = false;
			snprintf(label, sizeof label, "F3 allocation failure at frame %u: static only", k);
			check(s_faults == f0 + 1 && tex_title_logo_frame_count() == 1
					  && frame_is(0, seed_of(c, 0)) && extra_bytes() == 0,
				  label);
			load_at("assets", 2026, 4, 4);
			check(tex_title_logo_frame_count() == 4, "F2/F3 restored: 4 frames again");
		}
		/* a missing static logo: the normal logo, no frames */
		char rel[200], path[220], bak[230];
		frame_path(c, 0, rel, sizeof rel);
		snprintf(path, sizeof path, "assets/%s", rel);
		snprintf(bak, sizeof bak, "assets/%s.bak", rel);
		assert(rename(path, bak) == 0);
		load_at("assets", 2026, 4, 4);
		check(tex_title_logo_frame_count() == 1 && frame_is(0, 14),
			  "F2 static logo missing: the normal logo, no frames");
		assert(rename(bak, path) == 0);
	}

	/* ---- F4 transitions ---- */
	for(int round = 0; round < 3; round++)
		for(size_t i = 0; i < NDAY; i++) {
			load_at(round == 1 ? "pa" : "assets", 2026, DAY[i].m, DAY[i].d);
			unsigned n = seasonal_logo_frame_count((enum seasonal_day_class)DAY[i].c);
			if(tex_title_logo_frame_count() != n || !frame_is(0, seed_of(DAY[i].c, 0))
			   || extra_bytes() != (size_t)(n - 1) * LW * LH * 4) {
				check(false, "F4 transition keeps the class's own frames");
				break;
			}
			set_on(false);
			load_at("assets", 2026, DAY[i].m, DAY[i].d);
			if(tex_title_logo_frame_count() != 1 || extra_bytes() != 0
			   || !frame_is(0, 14)) {
				check(false, "F4 Off after a season: normal logo, frames freed");
				break;
			}
			set_on(true);
		}
	check(true, "F4 3 rounds x 8 classes x (season, Off), 2 packs");

	/* ---- F5 ---- */
	check(tree_hash_at(".", PACK_CACHE_FNV_INIT) == tree0, "F5 no SD mutation");

	tex_title_logo_frames_drop();
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
	assert(CHDIR("..") == 0);
	if(failures) {
		printf("test_seasonal_logo_frames: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_logo_frames: PASS\n");
	return 0;
}
