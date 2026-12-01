/*
	SEASONAL-OVERLAY-GEN (0.1.2, approved addition, cosmetic only): the
	data-driven seasonal layout end to end -- real files on disk, the
	production tex_init (season from the config), every resource class, the
	pack cache -- against a synthetic fixture (tests write their own PNGs).

	  <root>/seasonal/<christmas|halloween>/{terrain/<idx>.png,
	      items/<idx>.png, art/kz.png, moon.png, title-logo.png, splashes.txt}

	ORACLE: a seasonal load must be byte-identical (every cache slot's bytes
	+ the atlas tables) to a NORMAL load of a pack whose base files already
	contain exactly the expected replacements (built here from the same
	seeds; for files read from the bundled root the bundled file is swapped
	for the expected run and restored after). So "normal look" for a refused
	file means "the pixel the parent would show".

	  G0  Off digest; outside the window a complete set changes nothing.
	  G1  Christmas: pack terrain tile + pack items tile + bundled kz (the pack
	      has none: source-root rule) + bundled title logo, nothing else; the
	      bundled terrain tile never lands on the pack's own terrain.
	  G2  partial/corrupt: garbage, truncated, wrong-sized, over-cap encoded,
	      bad names (081, 300, x) -- each falls back alone; == G1.
	  G3  legacy christmas_<n>.png: all 7 -> applied; one missing -> none;
	      any new-layout chest file present -> legacy ignored, new file used.
	  G4  source-pack fallback: a pack whose terrain is refused gets the
	      BUNDLED terrain with the BUNDLED tiles only, never its own.
	  G5  Halloween: the pack's own moon from halloween/moon.png; a pack with
	      no moon gets the bundled moon's halloween file; wrong-sized moon ->
	      normal moon; Christmas files untouched in Halloween.
	  G6  switching pack and season leaves nothing behind (== fresh digests);
	      a forced out-of-season date (0615) over a December clock == Off
	      (no switch any more: SEASONAL-ALWAYS-ON).
	  G7  cold/warm with pack.cache on: Off is written then HITS; a seasonal
	      load is never served from and never written to the cache (fresh
	      every time, == the uncached digest); Off still hits after; ZERO SD
	      mutations: the whole fixture tree (pack, bundled, caches) is
	      byte-identical before/after every seasonal cache-on load.
	  G8  splashes.txt: the pack's own lines, else the bundled lines, else the
	      built-in lines; bound to the snapshot season.
	  G9  upload: every slot keeps its size/format/bytes count (zero extra
	      upload bytes; same-size replacement before upload).
*/
#include <assert.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
#include "platform/texture_mip.h"

/* SEASONAL-PERF-FIX fit guard: weak only so this test still links against a
 * product without the guard (G12 then shows its old behaviour) */
extern void tex_atlas_light_mask_limit(size_t bytes) __attribute__((weak));
#ifndef TEX_LEAF_LIGHT_MASK_WII_LIMIT
#define TEX_LEAF_LIGHT_MASK_WII_LIMIT ((size_t)65536)
#endif

/* one atlas cell (content + border) of two atlases of texture_terrain's size */
static bool g12_cell_equal(const uint8_t* a, const uint8_t* b, enum tex_atlas_entry e) {
	struct tex_atlas_grid g;
	size_t w = texture_terrain.width;
	if(!tex_atlas_grid_init(&g, w, texture_terrain.height))
		return false;
	uint8_t cell = tex_atlas_lookup(e);
	size_t x0 = g.origin_x + TEXTURE_X(cell) * g.cell_pitch;
	size_t y0 = g.origin_y + TEXTURE_Y(cell) * g.cell_pitch;
	for(size_t y = y0; y < y0 + g.cell_pitch; y++)
		if(memcmp(a + (y * w + x0) * 4, b + (y * w + x0) * 4, g.cell_pitch * 4))
			return false;
	return true;
}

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

static void parent_dir(const char* path) {
	char dir[400];
	snprintf(dir, sizeof(dir), "%s", path);
	char* slash = strrchr(dir, '/');
	if(slash) {
		*slash = '\0';
		mkdir_p(dir);
	}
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

static void write_png(const char* path, const uint8_t* img, unsigned w,
					  unsigned h) {
	parent_dir(path);
	assert(lodepng_encode32_file(path, img, w, h) == 0);
}

static void put(const char* root, const char* rel, unsigned w, unsigned h,
				uint32_t seed) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	uint8_t* img = gen(w, h, seed);
	write_png(path, img, w, h);
	free(img);
}

static void put_bytes(const char* root, const char* rel, const void* p,
					  size_t n) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	parent_dir(path);
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fwrite(p, 1, n, f) == n);
	fclose(f);
}

static void put_text(const char* root, const char* rel, const char* text) {
	put_bytes(root, rel, text, strlen(text));
}

static void rm(const char* root, const char* rel) {
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	remove(path);
}

/* The oracle's own tile paste (independent of seasonal_tile_apply). */
static void paste(uint8_t* sheet, unsigned side, unsigned idx, uint32_t seed) {
	unsigned t = side / 16;
	uint8_t* tile = gen(t, t, seed);
	for(unsigned y = 0; y < t; y++)
		for(unsigned x = 0; x < t; x++)
			memcpy(sheet + (((idx / 16) * t + y) * side + (idx % 16) * t + x) * 4,
				   tile + (y * t + x) * 4, 4);
	free(tile);
}

/* An expected sheet: base seed plus pasted tiles {idx, seed}, 0-terminated. */
static void put_sheet(const char* root, const char* rel, unsigned side,
					  uint32_t base, const unsigned* tiles) {
	uint8_t* img = gen(side, side, base);
	for(const unsigned* t = tiles; t && t[0]; t += 2)
		paste(img, side, t[0], t[1]);
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	write_png(path, img, side, side);
	free(img);
}

/* ---- bundled-file swaps for the expected runs ---- */
static void swap_in(const char* rel, unsigned w, unsigned h, uint32_t seed,
					const unsigned* tiles) {
	char path[400], orig[420];
	snprintf(path, sizeof(path), "assets/%s", rel);
	snprintf(orig, sizeof(orig), "assets/%s.orig", rel);
	assert(rename(path, orig) == 0);
	uint8_t* img = gen(w, h, seed);
	for(const unsigned* t = tiles; t && t[0]; t += 2)
		paste(img, w, t[0], t[1]);
	write_png(path, img, w, h);
	free(img);
}
static void swap_out(const char* rel) {
	char path[400], orig[420];
	snprintf(path, sizeof(path), "assets/%s", rel);
	snprintf(orig, sizeof(orig), "assets/%s.orig", rel);
	remove(path);
	assert(rename(orig, path) == 0);
}

/* ---- fixture seeds ---- */
enum {
	S_TERRAIN = 1, S_ITEMS = 7, S_KZ = 12, S_MOON = 13, S_LOGO = 14,
	S_A_T83 = 183, S_A_I151 = 351, S_A_KZ = 112, S_A_LOGO = 114, S_A_MOON = 113,
	S_PA_T = 21, S_PA_I = 22, S_PA_MOON = 23,
	S_PA_T81 = 281, S_PA_I41 = 241, S_PA_HMOON = 223,
	S_PB_T = 31, S_PR_T81 = 381, S_PL_T = 41, S_PL_T27 = 427,
};
#define LOGO_W 320
#define LOGO_H 148

static void fixture_build(void) {
	put("assets", "terrain.png", 256, 256, S_TERRAIN);
	put("assets", "particles.png", 128, 128, 2);
	put("assets", "font/default.png", 128, 128, 3);
	put("assets", "environment/clouds.png", 256, 256, 4);
	put("assets", "environment/rain.png", 64, 64, 5);
	put("assets", "anim.png", 256, 256, 6);
	put("assets", "gui/items.png", 256, 256, S_ITEMS);
	put("assets", "controls.png", 256, 256, 8);
	put("assets", "misc/grasscolor.png", 256, 256, 9);
	put("assets", "misc/foliagecolor.png", 256, 256, 10);
	put("assets", "terrain/sun.png", 32, 32, 11);
	put("assets", "art/kz.png", 256, 256, S_KZ);
	put("assets", "terrain/moon.png", 32, 32, S_MOON);
	put("assets", "gui/title-logo.png", LOGO_W, LOGO_H, S_LOGO);
	/* the bundled seasonal set */
	put("assets", "seasonal/christmas/terrain/83.png", 16, 16, S_A_T83);
	put("assets", "seasonal/christmas/items/151.png", 16, 16, S_A_I151);
	put("assets", "seasonal/christmas/art/kz.png", 256, 256, S_A_KZ);
	put("assets", "seasonal/christmas/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO);
	put("assets", "seasonal/halloween/moon.png", 32, 32, S_A_MOON);
	put_text("assets", "seasonal/christmas/splashes.txt", "Bundled line\n");

	/* pa: own terrain, items, moon; no kz (bundled) */
	put("pa", "terrain.png", 256, 256, S_PA_T);
	put("pa", "gui/items.png", 256, 256, S_PA_I);
	put("pa", "terrain/moon.png", 32, 32, S_PA_MOON);
	/* pb: own terrain only */
	put("pb", "terrain.png", 256, 256, S_PB_T);
	/* pr: own terrain refused (not square) + its own tile */
	put("pr", "terrain.png", 256, 128, 51);
	put("pr", "seasonal/christmas/terrain/81.png", 16, 16, S_PR_T81);
	/* pl: legacy names */
	put("pl", "terrain.png", 256, 256, S_PL_T);
	/* pm: wrong-sized moon */
	put("pm", "terrain.png", 256, 256, 61);
	put("pm", "terrain/moon.png", 32, 32, 62);
	put("pm", "seasonal/halloween/moon.png", 64, 64, 63);
}

/* A valid 16x16 PNG with an iCCP chunk whose profile inflates to 1 MiB
 * (zeros, about 1 KiB compressed): lodepng's default ICC allowance decodes
 * it; the seasonal path must refuse it (round 2, Astra r1). */
static void put_icc_bomb(const char* root, const char* rel) {
	uint8_t* img = gen(16, 16, 4949);
	unsigned char* png = NULL;
	size_t n = 0;
	assert(lodepng_encode32(&png, &n, img, 16, 16) == 0);
	free(img);
	size_t raw = 1024 * 1024;
	unsigned char* zeros = calloc(1, raw);
	unsigned char* z = NULL;
	size_t zn = 0;
	LodePNGCompressSettings cs;
	lodepng_compress_settings_init(&cs);
	assert(lodepng_zlib_compress(&z, &zn, zeros, raw, &cs) == 0);
	free(zeros);
	size_t dn = 4 + 1 + zn; /* "icc\0" + method 0 + zlib */
	unsigned char* data = malloc(dn);
	memcpy(data, "icc", 4);
	data[4] = 0;
	memcpy(data + 5, z, zn);
	free(z);
	unsigned char* chunk = NULL;
	size_t cn = 0;
	assert(lodepng_chunk_create(&chunk, &cn, (unsigned)dn, "iCCP", data) == 0);
	free(data);
	size_t on = n + cn;
	unsigned char* out = malloc(on);
	memcpy(out, png, 33); /* signature + IHDR */
	memcpy(out + 33, chunk, cn);
	memcpy(out + 33 + cn, png + 33, n - 33);
	put_bytes(root, rel, out, on);
	/* control: lodepng's defaults accept it */
	unsigned char* dec = NULL;
	unsigned dw = 0, dh = 0;
	assert(lodepng_decode32(&dec, &dw, &dh, out, on) == 0 && dw == 16);
	free(dec);
	free(chunk);
	free(out);
	free(png);
}

/* A compressible 64 px RGBA8 lights layer: transparent, 9 lit 4x4 bulbs. */
static void put_layer64(const char* root, const char* rel, uint32_t seed) {
	uint8_t* img = calloc(64 * 64, 4);
	for(int k = 0; k < 9; k++) {
		int bx = (int)((seed + 7u * (uint32_t)k) % 15u) * 4, by = (int)((seed * 3u + 5u * (uint32_t)k) % 15u) * 4;
		for(int y = 0; y < 4; y++)
			for(int x = 0; x < 4; x++) {
				uint8_t* p = img + ((by + y) * 64 + bx + x) * 4;
				p[0] = 220;
				p[1] = (uint8_t)(30 + 20 * k);
				p[2] = 20;
				p[3] = 255;
			}
	}
	char path[400];
	snprintf(path, sizeof(path), "%s/%s", root, rel);
	write_png(path, img, 64, 64);
	free(img);
}

/* A small file (well under the encoded cap) holding a 64 px layer as 16-bit
 * RGBA: its decode alone (16-bit scanlines + the RGBA8 conversion) needs
 * more than the 64 KiB transient ceiling. */
static void put_layer64_heavy(const char* root, const char* rel) {
	uint8_t* img = calloc(64 * 64, 8); /* 64x64 RGBA16, transparent */
	for(int k = 0; k < 64; k++)
		img[(k * 64 + k) * 8 + 6] = img[(k * 64 + k) * 8 + 7] = 0xFF;
	unsigned char* png = NULL;
	size_t n = 0;
	LodePNGState st;
	lodepng_state_init(&st);
	st.info_raw.colortype = LCT_RGBA;
	st.info_raw.bitdepth = 16;
	st.info_png.color.colortype = LCT_RGBA;
	st.info_png.color.bitdepth = 16;
	st.encoder.auto_convert = 0; /* keep it 16-bit RGBA on disk */
	assert(lodepng_encode(&png, &n, img, 64, 64, &st) == 0);
	assert(png[24] == 16 && png[25] == 6);
	lodepng_state_cleanup(&st);
	put_bytes(root, rel, png, n);
	free(png);
	free(img);
}

static void put_strays(const char* root, const char* dir, int n) {
	for(int k = 0; k < n; k++) {
		char rel[200];
		snprintf(rel, sizeof rel, "%s/!stray%03d.txt", dir, k);
		put_text(root, rel, "x");
	}
}

static void pa_seasonal_clean(void) {
	put("pa", "seasonal/christmas/terrain/81.png", 16, 16, S_PA_T81);
	put("pa", "seasonal/christmas/items/41.png", 16, 16, S_PA_I41);
	put("pa", "seasonal/halloween/moon.png", 32, 32, S_PA_HMOON);
	/* a pack kz with no pack art/kz.png: must NOT be used (source root) */
	put("pa", "seasonal/christmas/art/kz.png", 256, 256, 999);
}

static void pa_seasonal_junk(void) {
	static const char garbage[] = "this is not a png at all";
	put_bytes("pa", "seasonal/christmas/terrain/82.png", garbage, sizeof garbage);
	put("pa", "seasonal/christmas/terrain/84.png", 32, 32, 284); /* wrong size */
	put("pa", "seasonal/christmas/terrain/081.png", 16, 16, 9081);
	put("pa", "seasonal/christmas/terrain/300.png", 16, 16, 9300);
	put("pa", "seasonal/christmas/terrain/x.png", 16, 16, 9001);
	put_text("pa", "seasonal/christmas/terrain/readme.txt", "hi");
	/* truncated PNG */
	{
		uint8_t* img = gen(16, 16, 935);
		unsigned char* png = NULL;
		size_t n = 0;
		assert(lodepng_encode32(&png, &n, img, 16, 16) == 0);
		put_bytes("pa", "seasonal/christmas/terrain/35.png", png, n / 2);
		/* over the encoded cap: valid PNG + 64 KiB trailing bytes */
		size_t big = n + 64 * 1024;
		unsigned char* fat = calloc(1, big);
		memcpy(fat, png, n);
		put_bytes("pa", "seasonal/christmas/terrain/12.png", fat, big);
		free(fat);
		free(png);
		free(img);
	}
	/* a whole-image file with the wrong size in items (a tile dir) */
	put("pa", "seasonal/christmas/items/42.png", 256, 256, 9042);
	/* round 2: a small tile carrying a 1 MiB (decompressed) ICC profile */
	put_icc_bomb("pa", "seasonal/christmas/terrain/49.png");
	/* round 2: 600 stray names that list BEFORE the digits on NTFS/FAT */
	put_strays("pa", "seasonal/christmas/terrain", 600);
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

/* Shape only (G9): sizes, formats, byte counts. */
static uint64_t shape_hash(void) {
	uint64_t h = PACK_CACHE_FNV_INIT;
	for(size_t k = 0; k < tex_cache_slot_count(); k++) {
		const struct tex_gfx* t = tex_cache_slot(k);
		uint32_t f[6] = {(uint32_t)t->width, (uint32_t)t->height,
						 (uint32_t)t->fmt, t->lods, t->linear,
						 (uint32_t)t->data_bytes};
		h = pack_cache_fnv(h, f, sizeof(f));
	}
	return h;
}

/* ---- the whole fixture tree, for "zero SD mutations" ---- */
static uint64_t tree_hash_at(const char* dir, uint64_t h, unsigned* files) {
	DIR* d = opendir(dir);
	if(!d)
		return h;
	/* order-independent: XOR of per-entry hashes */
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
		if(S_ISDIR(st.st_mode)) {
			eh = tree_hash_at(path, eh, files);
		} else {
			(*files)++;
			FILE* f = fopen(path, "rb");
			if(f) {
				uint8_t buf[4096];
				size_t got;
				while((got = fread(buf, 1, sizeof buf, f)) > 0)
					eh = pack_cache_fnv(eh, buf, got);
				fclose(f);
			}
			eh = pack_cache_fnv_u32(eh, (uint32_t)st.st_size);
		}
		acc ^= eh * 0x9E3779B97F4A7C15ull;
	}
	closedir(d);
	return pack_cache_fnv(h, &acc, sizeof acc);
}
static uint64_t tree_hash(unsigned* files) {
	*files = 0;
	return tree_hash_at(".", PACK_CACHE_FNV_INIT, files);
}

static void set_cache(bool on) {
	assert(config_set_string(&gstate.config_user, "pack.cache",
							 on ? "true" : "false"));
}
static void set_pack(const char* pack) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
}
/* SEASONAL-ALWAYS-ON: a complete date on the clock seam (G6). */
static struct tm s_og_tm;
static time_t og_clock(void) {
	return (time_t)1;
}
static struct tm* og_localtime(const time_t* t) {
	(void)t;
	return &s_og_tm;
}
static void og_clock_set(int y, int m, int d) {
	memset(&s_og_tm, 0, sizeof s_og_tm);
	s_og_tm.tm_year = y - 1900;
	s_og_tm.tm_mon = m - 1;
	s_og_tm.tm_mday = d;
	s_og_tm.tm_hour = 12;
	seasonal_test_set_clock(og_clock);
	seasonal_test_set_localtime(og_localtime);
}
static void og_clock_clear(void) {
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
}
static void set_date(int mmdd) {
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
}
static uint64_t load_hash(void) {
	check(tex_init(), "tex_init");
	return state_hash();
}
static uint64_t load(const char* pack, int mmdd) {
	set_pack(pack);
	set_date(mmdd);
	return load_hash();
}
static bool status_is(const char* s) {
	return strcmp(tex_cache_status(), s) == 0;
}

static const unsigned T_NONE[] = {0};

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_overlay_gen");
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal overlay gen", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	test_fixture_dir("test_seasonal_overlay_gen_tmp", s_fixture, sizeof(s_fixture));
	MKDIR(s_fixture);
	assert(CHDIR(s_fixture) == 0);
	fixture_build();
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	set_cache(false);

	/* ---- G0 ---- */
	uint64_t h_pa_off = load("pa", 615);
	check(seasonal_current() == SEASON_NONE, "G0 June: no season");
	pa_seasonal_clean();
	check(load("pa", 615) == h_pa_off, "G0 a complete set outside the window changes nothing");
	uint64_t shape_off = shape_hash();

	/* ---- G1 expected: pa terrain+81, items+41, bundled kz/logo swapped ---- */
	{
		const unsigned t[] = {81, S_PA_T81, 0}, i[] = {41, S_PA_I41, 0};
		put_sheet("pa_xe", "terrain.png", 256, S_PA_T, t);
		put_sheet("pa_xe", "gui/items.png", 256, S_PA_I, i);
		put("pa_xe", "terrain/moon.png", 32, 32, S_PA_MOON);
	}
	swap_in("art/kz.png", 256, 256, S_A_KZ, T_NONE);
	swap_in("gui/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO, T_NONE);
	uint64_t want_pa_x = load("pa_xe", 615);
	swap_out("art/kz.png");
	swap_out("gui/title-logo.png");

	uint64_t h_pa_x = load("pa", 1215);
	check(seasonal_current() == SEASON_CHRISTMAS, "G1 production tex_init read 1215");
	check(h_pa_x != h_pa_off, "G1 December changes the look");
	check(h_pa_x == want_pa_x,
		  "G1 == pack tiles 81/41 + bundled kz + bundled logo, nothing else");
	check(shape_hash() == shape_off, "G9 every slot keeps its size/format/bytes");
	check(load("pa", 1215) == h_pa_x, "G1 a second (warm) load is identical");

	/* ---- G2 ---- */
	pa_seasonal_junk();
	check(load("pa", 1215) == want_pa_x,
		  "G2 garbage/truncated/wrong-size/over-cap/bad-name files fall back alone");

	/* ---- G4 source-pack fallback ---- */
	swap_in("terrain.png", 256, 256, S_TERRAIN, (const unsigned[]) {83, S_A_T83, 0});
	swap_in("gui/items.png", 256, 256, S_ITEMS, (const unsigned[]) {151, S_A_I151, 0});
	swap_in("art/kz.png", 256, 256, S_A_KZ, T_NONE);
	swap_in("gui/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO, T_NONE);
	uint64_t want_pr_x = load("pr", 615);
	uint64_t want_pb_x_a = load("pb", 615); /* pb: same bundled swaps */
	swap_out("terrain.png");
	swap_out("gui/items.png");
	swap_out("art/kz.png");
	swap_out("gui/title-logo.png");
	check(load("pr", 1215) == want_pr_x,
		  "G4 refused pack terrain -> bundled terrain + bundled tile 83 only, never the pack's 81");

	/* ---- G11 base acceptance = full normal validation (round 2) ---- */
	{
		put("pv", "terrain.png", 256, 256, 71);
		uint8_t* img = gen(256, 256, 72);
		unsigned char* png = NULL;
		size_t n = 0;
		assert(lodepng_encode32(&png, &n, img, 256, 256) == 0);
		put_bytes("pv", "art/kz.png", png, n / 3); /* header fine, body cut */
		free(png);
		free(img);
		put("pv", "seasonal/christmas/art/kz.png", 256, 256, 777);
		put("pv_xe", "terrain.png", 256, 256, 71);
		swap_in("gui/items.png", 256, 256, S_ITEMS, (const unsigned[]) {151, S_A_I151, 0});
		swap_in("art/kz.png", 256, 256, S_A_KZ, T_NONE);
		swap_in("gui/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO, T_NONE);
		uint64_t want_pv = load("pv_xe", 615);
		swap_out("gui/items.png");
		swap_out("art/kz.png");
		swap_out("gui/title-logo.png");
		check(load("pv", 1215) == want_pv,
			  "G11 corrupt pack kz with a valid header: bundled kz + ITS seasonal file, never the pack's");
	}

	/* ---- G12 64 px packs (1024 terrain): the 64 KiB transient ceiling is
	 * enforced in code (round 3, W4) ---- */
	{
		uint8_t* t = calloc(1024 * 1024, 4);
		for(size_t k = 0; k < 1024 * 1024; k++) {
			t[k * 4 + 0] = (uint8_t)((k % 1024) / 64 * 16);
			t[k * 4 + 1] = (uint8_t)((k / 1024) / 64 * 16);
			t[k * 4 + 2] = 90;
			t[k * 4 + 3] = 255;
		}
		write_png("p64/terrain.png", t, 1024, 1024);
		write_png("p64x/terrain.png", t, 1024, 1024);
		free(t);
		put_layer64("p64", "seasonal/christmas/terrain-lights/52.png", 3);
		put_layer64("p64", "seasonal/christmas/terrain-lights/53.png", 5);
		put_layer64("p64", "seasonal/christmas/terrain-lights/132.png", 7);
		put_layer64("p64", "seasonal/christmas/terrain-lights/133.png", 9);
		put_layer64("p64", "seasonal/christmas/terrain/81.png", 11);
		/* the lights-off cut of this pack, for the plain-oak comparison */
		(void)load("p64", 615);
		size_t p64_bytes = texture_terrain.width * texture_terrain.height * 4;
		uint8_t* p64_off = malloc(p64_bytes);
		assert(p64_off && texture_terrain.data);
		memcpy(p64_off, texture_terrain.data, p64_bytes);
		/* G12 on the Wii (maintainer 2026-11-26, the mask "if it fits"): with
		 * the Wii fit guard a 64 px pack (1024x1024 atlas, a 1 MiB mask) makes
		 * no mask: plain oak and birch, spruce lit, the 64 KiB ceiling as ever */
		if(tex_atlas_light_mask_limit)
			tex_atlas_light_mask_limit(TEX_LEAF_LIGHT_MASK_WII_LIMIT);
		(void)load("p64", 1215);
		const struct tex_seasonal_stats* st = tex_seasonal_stats();
		printf("     p64 (Wii limit %s): peak %zu B, decoder peak %zu B, layers %u, tiles %u, mask %zu B, atlas %zux%zu\n",
			   tex_atlas_light_mask_limit ? "set" : "ABSENT", st->peak_bytes, st->decoder_peak_bytes,
			   st->leaf_layers, st->tiles_applied, st->leaf_mask_bytes, texture_terrain.width,
			   texture_terrain.height);
		check(tex_atlas_light_mask_limit != NULL, "G12 setup: the fit guard (tex_atlas_light_mask_limit) is linked");
		check(st->peak_bytes <= 64 * 1024 && st->decoder_peak_bytes <= 64 * 1024,
			  "G12 64 px: seasonal transient (decoder incl.) stays <= 64 KiB");
		{
			static const enum tex_atlas_entry plain[] = {TEXAT_LEAVES_OAK, TEXAT_LEAVES_BIRCH,
				TEXAT_LEAVES_OAK_RAW, TEXAT_LEAVES_OAK_FAST, TEXAT_LEAVES_BIRCH_FAST,
				TEXAT_LEAVES_OAK_FAST_RAW};
			bool all_plain = texture_terrain.width * texture_terrain.height * 4 == p64_bytes;
			for(size_t i = 0; all_plain && i < sizeof plain / sizeof plain[0]; i++)
				all_plain = g12_cell_equal(texture_terrain.data, p64_off, plain[i]);
			check(all_plain && st->leaf_mask_bytes == 0 && !tex_atlas_leaf_lights()
					  && st->tiles_applied == 2,
				  "G12 64 px, Wii fit guard: no mask, oak/birch cells (baked + RAW, fancy + fast) == the lights-off cut, the 64 px tile still applied");
			check(!g12_cell_equal(texture_terrain.data, p64_off, TEXAT_LEAVES_SPRUCE),
				  "G12 64 px, Wii fit guard: spruce cells still lit");
		}
		if(tex_atlas_light_mask_limit)
			tex_atlas_light_mask_limit(0);
		/* PC (no limit): the same pack makes its 1 MiB mask, within the
		 * formula one mask plane (M) on top of the 64 KiB ceiling */
		(void)load("p64", 1215);
		st = tex_seasonal_stats();
		size_t m64 = texture_terrain.width * texture_terrain.height;
		printf("     p64 (no limit, PC): peak %zu B = M %zu + %ld B, leaf_mask_bytes %zu\n", st->peak_bytes,
			   st->leaf_mask_bytes, (long)st->peak_bytes - (long)st->leaf_mask_bytes, st->leaf_mask_bytes);
		check(st->leaf_mask_bytes == m64 && st->peak_bytes <= 64 * 1024 + m64
				  && (long)st->peak_bytes - (long)m64 <= 64 * 1024 && st->decoder_peak_bytes <= 64 * 1024,
			  "G12 64 px, no limit (PC): the 1 MiB mask is made, peak <= 64 KiB + M, peak - M <= 64 KiB");
		check(st->leaf_layers == 4 && st->tiles_applied == 2 && tex_atlas_leaf_lights(),
			  "G12 64 px: 4 light layers + the 64 px tile (+ the bundled 16 px item) applied within the ceiling");
		free(p64_off);
		/* G13 (round 4): leaf lights only under the NEAREST single-level
		 * sampler. render.mipmaps filters the terrain atlas linearly, where
		 * a cut-out hole closes between texel centres: normal leaves then. */
		check(!texture_terrain.linear && texture_terrain.lods == 1,
			  "G13 mipmaps off: the lit terrain atlas is uploaded nearest, one level");
		assert(json_object_dotset_boolean(json_object(gstate.config_user.root),
										  "render.mipmaps", 1) == JSONSuccess);
		uint64_t mip_layers = load("p64", 1215);
		st = tex_seasonal_stats();
		check(texture_terrain.linear, "G13 setup: render.mipmaps uploads this atlas linear-filtered");
		check(!tex_atlas_leaf_lights() && st->leaf_layers == 0 && st->leaf_skipped == 1
				  && st->tiles_applied == 2,
			  "G13 mipmaps on: no leaf lights (layers not read), the other seasonal tiles still apply");
		{
			uint8_t* t = calloc(1024 * 1024, 4);
			for(size_t k = 0; k < 1024 * 1024; k++) {
				t[k * 4 + 0] = (uint8_t)((k % 1024) / 64 * 16);
				t[k * 4 + 1] = (uint8_t)((k / 1024) / 64 * 16);
				t[k * 4 + 2] = 90;
				t[k * 4 + 3] = 255;
			}
			write_png("p64m/terrain.png", t, 1024, 1024);
			free(t);
		}
		put_layer64("p64m", "seasonal/christmas/terrain/81.png", 11);
		check(load("p64m", 1215) == mip_layers,
			  "G13 mipmaps on: the pack looks exactly as it does without light layers");
		assert(json_object_dotremove(json_object(gstate.config_user.root),
									 "render.mipmaps") == JSONSuccess);
		st = tex_seasonal_stats();
		uint64_t off64x = load("p64x", 615);
		put_layer64_heavy("p64x", "seasonal/christmas/terrain-lights/52.png");
		put_layer64("p64x", "seasonal/christmas/terrain-lights/132.png", 7);
		uint64_t x64x = load("p64x", 1215);
		st = tex_seasonal_stats();
		check(!tex_atlas_leaf_lights() && st->leaf_layers == 0 && st->peak_bytes <= 64 * 1024,
			  "G12 a layer whose decode would pass 64 KiB: no leaf lights for that pack");
		swap_in("gui/items.png", 256, 256, S_ITEMS, (const unsigned[]) {151, S_A_I151, 0});
		swap_in("art/kz.png", 256, 256, S_A_KZ, T_NONE);
		swap_in("gui/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO, T_NONE);
		uint64_t want64x = load("p64x", 615);
		swap_out("gui/items.png");
		swap_out("art/kz.png");
		swap_out("gui/title-logo.png");
		check(x64x == want64x && x64x != off64x,
			  "G12 ... and the pack otherwise looks exactly as without leaf lights");
	}

	/* ---- G3 legacy ---- */
	static const unsigned chest[7] = {25, 26, 27, 41, 42, 57, 58};
	for(int k = 0; k < 7; k++) {
		char rel[64];
		snprintf(rel, sizeof rel, "seasonal/christmas_%u.png", chest[k]);
		put("pl", rel, 16, 16, 600 + chest[k]);
	}
	{
		unsigned t[15];
		for(int k = 0; k < 7; k++) {
			t[2 * k] = chest[k];
			t[2 * k + 1] = 600 + chest[k];
		}
		t[14] = 0;
		put_sheet("pl_xe", "terrain.png", 256, S_PL_T, t);
		const unsigned t27[] = {27, S_PL_T27, 0};
		put_sheet("pl_ne", "terrain.png", 256, S_PL_T, t27);
	}
	swap_in("gui/items.png", 256, 256, S_ITEMS, (const unsigned[]) {151, S_A_I151, 0});
	swap_in("art/kz.png", 256, 256, S_A_KZ, T_NONE);
	swap_in("gui/title-logo.png", LOGO_W, LOGO_H, S_A_LOGO, T_NONE);
	uint64_t want_pl_legacy = load("pl_xe", 615);
	uint64_t want_pl_new = load("pl_ne", 615);
	put("pl_off", "terrain.png", 256, 256, S_PL_T);
	uint64_t want_pl_none = load("pl_off", 615);
	swap_out("gui/items.png");
	swap_out("art/kz.png");
	swap_out("gui/title-logo.png");
	check(load("pl", 1215) == want_pl_legacy, "G3 legacy 7-file set still applies");
	rm("pl", "seasonal/christmas_58.png");
	check(load("pl", 1215) == want_pl_none, "G3 legacy set with one missing: no chest tile");
	put("pl", "seasonal/christmas_58.png", 16, 16, 658);
	put("pl", "seasonal/christmas/terrain/27.png", 16, 16, S_PL_T27);
	put_strays("pl", "seasonal/christmas/terrain", 600);
	check(load("pl", 1215) == want_pl_new,
		  "G3 a new-layout chest file present: legacy ignored, new file used");

	/* ---- G5 Halloween ---- */
	put("pa_he", "terrain.png", 256, 256, S_PA_T);
	put("pa_he", "gui/items.png", 256, 256, S_PA_I);
	put("pa_he", "terrain/moon.png", 32, 32, S_PA_HMOON);
	uint64_t want_pa_h = load("pa_he", 615);
	swap_in("terrain/moon.png", 32, 32, S_A_MOON, T_NONE);
	uint64_t want_pb_h = load("pb", 615);
	swap_out("terrain/moon.png");
	uint64_t h_pm_off = load("pm", 615);
	check(load("pa", 1031) == want_pa_h && seasonal_current() == SEASON_HALLOWEEN,
		  "G5 Halloween: the pack's own harvest moon, Christmas files untouched");
	check(load("pb", 1031) == want_pb_h,
		  "G5 a pack without a moon: the bundled moon's halloween file");
	check(load("pm", 1031) == h_pm_off, "G5 wrong-sized moon: the normal moon");

	/* ---- G6 switching ---- */
	check(load("pb", 1215) == want_pb_x_a, "G6 pb Christmas: bundled items/kz/logo only");
	check(load("pa", 615) == h_pa_off, "G6 pa Off after other packs/seasons == G0");
	check(load("pa", 1031) == want_pa_h, "G6 pa Halloween again");
	check(load("pa", 1215) == want_pa_x, "G6 pa Christmas again == G1");
	set_pack("pa");
	og_clock_set(2026, 12, 15);
	set_date(615);
	check(load_hash() == h_pa_off && seasonal_current() == SEASON_NONE,
		  "G6 forced 0615 beats a December clock: Off look");
	og_clock_clear();

	/* ---- G8 splashes ---- */
	put_text("pa", "seasonal/christmas/splashes.txt", "Pack line one\nPack line two\n");
	(void)load("pa", 1215);
	check(seasonal_splash(SEASON_CHRISTMAS, 0)
			  && strcmp(seasonal_splash(SEASON_CHRISTMAS, 0), "Pack line one") == 0
			  && strcmp(seasonal_splash(SEASON_CHRISTMAS, 1), "Pack line two") == 0,
		  "G8 the pack's own splash lines");
	(void)load("pb", 1215);
	check(seasonal_splash(SEASON_CHRISTMAS, 0)
			  && strcmp(seasonal_splash(SEASON_CHRISTMAS, 0), "Bundled line") == 0,
		  "G8 no pack file: the bundled lines");
	(void)load("pb", 1031);
	check(seasonal_splash(SEASON_HALLOWEEN, 0)
			  && strcmp(seasonal_splash(SEASON_HALLOWEEN, 0), "Bundled line") != 0
			  && strcmp(seasonal_splash(SEASON_HALLOWEEN, 0), "Pack line one") != 0,
		  "G8 no file anywhere: the built-in lines");
	(void)load("pb", 615);
	check(seasonal_splash(SEASON_NONE, 0) == NULL, "G8 Off: no seasonal splash");

	/* ---- G7 cache, zero SD mutations ---- */
	set_cache(true);
	uint64_t k0 = load("pa", 615);
	check(status_is("written") && k0 == h_pa_off, "G7 Off: miss, fresh, written");
	check(load("pa", 615) == h_pa_off && status_is("hit"), "G7 Off then HITS");
	unsigned files_before = 0, files_after = 0;
	uint64_t tree_before = tree_hash(&files_before);
	uint64_t k1 = load("pa", 1215);
	check(!status_is("hit") && !status_is("written") && k1 == want_pa_x,
		  "G7 Christmas cold: fresh, never written");
	uint64_t k1b = load("pa", 1215);
	check(!status_is("hit") && !status_is("written") && k1b == want_pa_x,
		  "G7 Christmas warm: still fresh, never served from the cache");
	uint64_t k2 = load("pa", 1031);
	check(!status_is("hit") && !status_is("written") && k2 == want_pa_h,
		  "G7 Halloween: fresh, never written, never the Off generation");
	(void)load("pb", 1215);
	check(!status_is("written"), "G7 another pack's Christmas miss: never written");
	uint64_t tree_after = tree_hash(&files_after);
	check(tree_before == tree_after && files_before == files_after,
		  "G7 ZERO SD mutations across cache-on seasonal cold/warm misses");
	printf("     (tree: %u files before, %u after)\n", files_before, files_after);
	check(load("pa", 615) == h_pa_off && status_is("hit"),
		  "G7 Off still HITS its own generation afterwards");
	set_cache(false);

	assert(CHDIR("..") == 0);
	if(!getenv("SEASONAL_KEEP"))
		test_fixture_dir_cleanup(s_fixture);
	glfwDestroyWindow(gl);
	glfwTerminate();
	if(failures) {
		printf("test_seasonal_overlay_gen: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_overlay_gen: PASS");
	return 0;
}
