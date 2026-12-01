/*
	SEASONAL-OVERLAY-GEN: the SHIPPED seasonal art through the production
	tex_init, plus the PC memory / upload / latency measurement against the
	contract's ceilings (merge/SEASONAL-GEN-CONTRACT.md part A).

	Runs read-only inside the source tree (argv[1], set by ctest) (assets/ = Earth & Ash, the bundled
	default; packs/isabella-ii = Isabella II), pack.cache off. For each pack
	and each of Off (0615), Christmas (1215) and Halloween (1031):
	  R1 every shipped seasonal file is applied, none refused, no stray name
	     (the counts come from the folders themselves, so the test follows the
	     art, not a hard-coded list); Isabella takes the bundled kz / logo
	     (it ships neither), its own terrain / items / moon;
	  R2 the leaf / tint contract: no shipped seasonal tile replaces a cell
	     the game colours at run time (grass 0, grass overlay 38, tall grass
	     39, leaves 52/53/132/133, fern 56, redstone 164/165) -- leaf lights
	     wait for the reviewed decoration pass, so both leaf modes keep the
	     parent's leaf cells byte-identical;
	  R3 zero extra upload bytes: every slot keeps width/height/format/bytes;
	  R3 (SEASONAL-PERF-FIX, finding 8) the leaf light mask upload apart from
	     the slots: one atlas-sized I8-plane one-level upload per lit cut, none
	     Off / filtered / without layers; a refused mask installs none; a mask
	     accepted then its atlas refused is released, the old mask stays.
	  R4 memory: malloc/calloc/realloc/free are wrapped (-Wl,--wrap) and the
	     live-byte PEAK and RESIDUE of each tex_init are recorded. The
	     seasonal-minus-Off deltas are printed as MEASURE lines and checked
	     against the ceilings that a PC allocator can see (transient 64 KiB
	     MEM1 + 512 KiB MEM2 = 576 KiB total, resident 16 KiB). PC cannot
	     split MEM1/MEM2: that split is a Wii measurement (owed).
	     The title logo's animation frames (SEASONAL-EASTER-LOGOS) are the
	     one stated residency exception: measured and capped apart.
	  R5 the season snapshot: the splash lines come from the shipped file.
*/
#include <assert.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define CHDIR(p) _chdir(p)
#define MKDIR(p) _mkdir(p)
#define RMDIR(p) _rmdir(p)
#else
#include <unistd.h>
#define CHDIR(p) chdir(p)
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0755)
#define RMDIR(p) rmdir(p)
#endif

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include "config.h"
#include "game/game_state.h"
#include "game/seasonal.h"
#include "graphics/texture_atlas.h"
#include "parson/parson.h"
#include "platform/texture.h"
#include "platform/texture_cache.h"

/* ---- the counting allocator (link: -Wl,--wrap=malloc,...) ---- */
FILE* __real_fopen(const char*, const char*);
/* successful opens of a NORMAL (non-seasonal) art/kz.png or title logo */
static unsigned s_kz_opens, s_logo_opens;
FILE* __wrap_fopen(const char* path, const char* mode) {
	FILE* f = __real_fopen(path, mode);
	if(f && path && !strstr(path, "seasonal")) {
		size_t n = strlen(path);
		if(n >= 10 && !strcmp(path + n - 10, "art/kz.png"))
			s_kz_opens++;
		if(n >= 18 && !strcmp(path + n - 18, "gui/title-logo.png"))
			s_logo_opens++;
	}
	return f;
}
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);

#define TBL_BITS 20
#define TBL_SIZE (1u << TBL_BITS)
static void* s_ptr[TBL_SIZE];
static size_t s_size[TBL_SIZE];
#define TOMB ((void*)1)
static size_t s_live, s_peak;
static bool s_track;

static size_t slot_of(void* p) {
	uintptr_t x = (uintptr_t)p;
	x ^= x >> 17;
	x *= 0xED5AD4BBu;
	x ^= x >> 11;
	return (size_t)(x & (TBL_SIZE - 1));
}
static void note_alloc(void* p, size_t n) {
	if(!p)
		return;
	size_t i = slot_of(p);
	while(s_ptr[i] && s_ptr[i] != TOMB)
		i = (i + 1) & (TBL_SIZE - 1);
	s_ptr[i] = p;
	s_size[i] = n;
	s_live += n;
	if(s_live > s_peak)
		s_peak = s_live;
}
static void note_free(void* p) {
	if(!p)
		return;
	size_t i = slot_of(p);
	while(s_ptr[i]) {
		if(s_ptr[i] == p) {
			s_live -= s_size[i];
			s_ptr[i] = TOMB;
			return;
		}
		i = (i + 1) & (TBL_SIZE - 1);
	}
	/* allocated before tracking started (or by the CRT): not ours */
}
void* __wrap_malloc(size_t n) {
	void* p = __real_malloc(n);
	if(s_track)
		note_alloc(p, n);
	return p;
}
void* __wrap_calloc(size_t a, size_t b) {
	void* p = __real_calloc(a, b);
	if(s_track)
		note_alloc(p, a * b);
	return p;
}
void* __wrap_realloc(void* old, size_t n) {
	if(s_track)
		note_free(old);
	void* p = __real_realloc(old, n);
	if(s_track) {
		if(p)
			note_alloc(p, n);
		else if(old && n) /* failed: the old block is still live */
			note_alloc(old, 0);
	}
	return p;
}
void __wrap_free(void* p) {
	if(s_track)
		note_free(p);
	__real_free(p);
}

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}

struct run {
	size_t peak, resid; /* over the live bytes at tex_init entry */
	size_t upload;		/* sum of slot data_bytes */
	double ms;
	uint32_t shape;
	struct tex_seasonal_stats st;
	unsigned kz_opens, logo_opens;
	/* SEASONAL-EASTER-LOGOS: extra title-logo frame bytes resident before
	 * and after this tex_init, and the frames shown */
	long logo_before, logo;
	long dlive; /* signed live-byte change across the tex_init */
	unsigned logo_frames;
	/* SEASONAL-PERF-FIX budget re-pin: the leaf light mask installed after
	 * this tex_init (M = its width x height, 0 without one) and the mask
	 * uploads it made (counted through the CAVEWII_TESTING upload seam) */
	bool lit;
	size_t mask_w, mask_h, atlas_w, atlas_h, M;
	int mask_fmt;
	unsigned mask_lods, mask_uploads;
};

/* SEASONAL-PERF-FIX: the mask texture (platform/texture.c) and the test-only
 * upload seam (pc/texture.c, CAVEWII_TESTING) */
extern struct tex_gfx texture_leaf_light_mask;
/* the fit guard; weak only so this test still links without it */
extern void tex_atlas_light_mask_limit(size_t bytes) __attribute__((weak));
#ifndef TEX_LEAF_LIGHT_MASK_WII_LIMIT
#define TEX_LEAF_LIGHT_MASK_WII_LIMIT ((size_t)65536)
#endif
extern bool (*tex_test_upload_hook)(enum tex_format type, bool atlas);
static unsigned s_mask_uploads, s_mask_refusals, s_atlas_refusals;
static bool s_refuse_mask, s_refuse_atlas;
static bool upload_hook(enum tex_format type, bool atlas) {
	if(!atlas && type == TEX_FMT_I8_PLANE) {
		if(s_refuse_mask) {
			s_refuse_mask = false;
			s_mask_refusals++;
			return false;
		}
		s_mask_uploads++;
	}
	if(atlas && type == TEX_FMT_RGBA16 && s_refuse_atlas) {
		s_refuse_atlas = false;
		s_atlas_refusals++;
		return false;
	}
	return true;
}

static long logo_extra_bytes(void) {
	long n = 0;
	for(unsigned k = 1; k < tex_title_logo_frame_count(); k++)
		n += (long)tex_title_logo_frame(k)->data_bytes;
	return n;
}

static uint32_t shape_hash(size_t* upload) {
	uint32_t h = 2166136261u;
	*upload = 0;
	for(size_t k = 0; k < tex_cache_slot_count(); k++) {
		const struct tex_gfx* t = tex_cache_slot(k);
		uint32_t f[5] = {(uint32_t)t->width, (uint32_t)t->height,
						 (uint32_t)t->fmt, t->lods, (uint32_t)t->data_bytes};
		for(size_t b = 0; b < sizeof f; b++)
			h = (h ^ ((const uint8_t*)f)[b]) * 16777619u;
		*upload += t->data_bytes;
	}
	return h;
}

static struct run run(const char* pack, int mmdd) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
	struct run r;
	memset(&r, 0, sizeof r);
	r.logo_before = logo_extra_bytes();
	size_t before = s_live;
	s_peak = s_live;
	s_kz_opens = s_logo_opens = 0;
	s_mask_uploads = 0;
	clock_t t0 = clock();
	bool ok = tex_init();
	r.ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
	r.peak = s_peak - before;
	r.resid = s_live > before ? s_live - before : 0;
	r.dlive = (long)s_live - (long)before;
	char label[96];
	snprintf(label, sizeof label, "tex_init %s %04d", pack, mmdd);
	check(ok, label);
	r.shape = shape_hash(&r.upload);
	r.st = *tex_seasonal_stats();
	r.kz_opens = s_kz_opens;
	r.logo_opens = s_logo_opens;
	r.logo = logo_extra_bytes();
	r.logo_frames = tex_title_logo_frame_count();
	r.lit = tex_atlas_leaf_lights();
	r.atlas_w = texture_terrain.width;
	r.atlas_h = texture_terrain.height;
	if(texture_leaf_light_mask.data) {
		r.mask_w = texture_leaf_light_mask.width;
		r.mask_h = texture_leaf_light_mask.height;
		r.mask_fmt = (int)texture_leaf_light_mask.fmt;
		r.mask_lods = texture_leaf_light_mask.lods;
		r.M = r.mask_w * r.mask_h;
	}
	r.mask_uploads = s_mask_uploads;
	return r;
}

/* R3 (finding 8): the leaf light mask upload, apart from the ordinary slots.
 * Lit cut: one mask, atlas-sized, TEX_FMT_I8_PLANE, one level, exactly one
 * upload of M bytes; leaf_mask_bytes == M. No lights: no mask, no upload,
 * leaf_mask_bytes == 0. */
static void mask_checks(const char* name, const struct run* s) {
	char label[220];
	if(s->lit) {
		snprintf(label, sizeof label,
				 "R3 %s: one leaf mask upload, mask dims == atlas dims (%zux%zu), I8 plane, one level, leaf_mask_bytes == M (%zu)",
				 name, s->mask_w, s->mask_h, s->M);
		check(s->mask_uploads == 1 && s->M > 0 && s->mask_w == s->atlas_w && s->mask_h == s->atlas_h
				  && s->mask_fmt == (int)TEX_FMT_I8_PLANE && s->mask_lods == 1
				  && s->st.leaf_mask_bytes == s->M,
			  label);
	} else {
		snprintf(label, sizeof label, "R3 %s: no leaf lights -> no mask upload, no mask, leaf_mask_bytes == 0", name);
		check(s->mask_uploads == 0 && s->M == 0 && s->st.leaf_mask_bytes == 0, label);
	}
}

/* valid tile names in <root>/seasonal/<season>/<sub> (and any bad one) */
static unsigned count_tiles(const char* root, const char* season,
							const char* sub, unsigned* bad, bool* tinted) {
	char path[300];
	snprintf(path, sizeof path, "%s/seasonal/%s/%s", root, season, sub);
	DIR* d = opendir(path);
	unsigned n = 0;
	if(!d)
		return 0;
	struct dirent* e;
	static const unsigned tint[] = {0, 38, 39, 52, 53, 56, 132, 133, 164, 165};
	while((e = readdir(d))) {
		if(e->d_name[0] == '.')
			continue;
		unsigned idx;
		if(seasonal_tile_name_parse(e->d_name, &idx)) {
			n++;
			if(strcmp(sub, "terrain") == 0)
				for(size_t k = 0; k < sizeof tint / sizeof tint[0]; k++)
					if(idx == tint[k])
						*tinted = true;
		} else
			(*bad)++;
	}
	closedir(d);
	return n;
}

static bool exists(const char* root, const char* rel) {
	char path[300];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	FILE* f = fopen(path, "rb");
	if(f)
		fclose(f);
	return f != NULL;
}


/* ---- EASTER-TEXTURES helpers ---- */
#include "lodepng/lodepng.h"
/* MMDD of Easter Sunday + off days in year yr (Mar..May) */
static int mmdd_at(int yr, int em, int ed, int off) {
	int32_t want = seasonal_civil_days(yr, em, ed) + off;
	for(int m = 3; m <= 5; m++)
		for(int d = 1; d <= 31; d++)
			if(seasonal_civil_valid(yr, m, d) && seasonal_civil_days(yr, m, d) == want)
				return m * 100 + d;
	assert(!"date outside Mar..May");
	return 0;
}
/* every cache slot's bytes and the atlas tables */
static uint64_t content_hash(void) {
	uint64_t h = 1469598103934665603ull;
	for(size_t k = 0; k < tex_cache_slot_count(); k++) {
		const struct tex_gfx* t = tex_cache_slot(k);
		uint32_t f[5] = {(uint32_t)t->width, (uint32_t)t->height, (uint32_t)t->fmt,
						 t->lods, (uint32_t)t->data_bytes};
		for(size_t b = 0; b < sizeof f; b++)
			h = (h ^ ((const uint8_t*)f)[b]) * 1099511628211ull;
		for(size_t b = 0; t->data && b < t->data_bytes; b++)
			h = (h ^ t->data[b]) * 1099511628211ull;
	}
	uint8_t tables[2 * TEXAT_MAX];
	tex_atlas_tables_export(tables, tables + TEXAT_MAX);
	for(size_t b = 0; b < sizeof tables; b++)
		h = (h ^ tables[b]) * 1099511628211ull;
	return h;
}
/* PC: the slot's RGBA texels == the file's (RGB only for an RGB16 slot) */
static bool slot_is_file(const struct tex_gfx* t, const char* root, const char* rel) {
	char path[300];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	unsigned char* img = NULL;
	unsigned w = 0, h = 0;
	if(lodepng_decode32_file(&img, &w, &h, path) || !t->data || t->width != w
	   || t->height != h || t->data_bytes < (size_t)w * h * 4) {
		free(img);
		return false;
	}
	bool same = true;
	for(size_t i = 0; i < (size_t)w * h && same; i++)
		for(int c = 0; c < (t->fmt == TEX_FMT_RGB16 ? 3 : 4); c++)
			same = same && t->data[i * 4 + c] == img[i * 4 + c];
	free(img);
	return same;
}

static void measure(const char* name, const struct run* off,
					const struct run* s) {
	long dpeak = (long)s->peak - (long)off->peak;
	long dres = (long)s->resid - (long)off->resid;
	printf("MEASURE %-28s peak %8zu B (off %8zu) d=%+7ld B | residue d=%+6ld B"
		   " | upload %zu B (off %zu) | %.1f ms (off %.1f) | seasonal-held peak"
		   " %zu B, read %zu B, opened %u\n",
		   name, s->peak, off->peak, dpeak, dres, s->upload, off->upload, s->ms,
		   off->ms, s->st.peak_bytes, s->st.bytes_read, s->st.files_opened);
	char label[128];
	snprintf(label, sizeof label, "R4 %s: transient delta <= 576 KiB (64 MEM1 + 512 MEM2)", name);
	check(dpeak <= 576 * 1024, label);
	/* SEASONAL-PERF-FIX budget re-pin: exactly one leaf mask plane (M) may
	 * be held on top of the 64 KiB seasonal ceiling */
	printf("MEASURE %-28s seasonal-held peak %zu B = M %zu + %ld B (the rest, <= 65536)\n", name,
		   s->st.peak_bytes, s->M, (long)s->st.peak_bytes - (long)s->M);
	snprintf(label, sizeof label, "R4 %s: seasonal-held peak incl. decoder <= 64 KiB + M (one mask plane), peak - M <= 64 KiB", name);
	check(s->st.peak_bytes <= 64 * 1024 + s->M
			  && (long)s->st.peak_bytes - (long)s->M <= 64 * 1024
			  && s->st.decoder_peak_bytes <= 64 * 1024
			  && (s->st.tiles_applied == 0 || s->st.decoder_peak_bytes > 0),
		  label);
	/* SEASONAL-EASTER-LOGOS: the title logo's animation frames are the
	 * contract's sole stated residency exception (at most 3 extra 320x148
	 * RGBA8 frames, 568,320 B, uploaded once at tex_init); they are counted
	 * apart and the rest must stay inside 16 KiB. */
	long dres_x = (s->dlive - (s->logo - s->logo_before))
		- (off->dlive - (off->logo - off->logo_before));
	printf("MEASURE %-28s logo frames %u, extra resident+upload %ld B (cap 568320); "
		   "resident delta excl. logo %+ld B (leaf_mask_bytes %zu, residual %+ld B)\n",
		   name, s->logo_frames, s->logo, dres_x, s->st.leaf_mask_bytes,
		   dres_x - (long)(s->st.leaf_mask_bytes - off->st.leaf_mask_bytes));
	snprintf(label, sizeof label, "R4 %s: logo frames <= 3 x 189,440 B", name);
	check(s->logo <= 3L * 320 * 148 * 4 && s->logo_frames <= 4, label);
	snprintf(label, sizeof label, "R4 %s: resident delta excl. logo frames and the leaf mask (- leaf_mask_bytes) <= 16 KiB", name);
	check(dres_x - (long)(s->st.leaf_mask_bytes - off->st.leaf_mask_bytes) <= 16 * 1024, label);
	snprintf(label, sizeof label, "R4 %s: leaf_mask_bytes == M (atlas w x h) with lights, 0 without", name);
	check(s->st.leaf_mask_bytes == (s->lit ? s->atlas_w * s->atlas_h : 0) && s->st.leaf_mask_bytes == s->M,
		  label);
	snprintf(label, sizeof label, "R3 %s: zero extra upload bytes, same slot shapes", name);
	check(s->upload == off->upload && s->shape == off->shape, label);
	mask_checks(name, s);
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("test_seasonal_real_packs");
	if(argc < 2) {
		puts("usage: test_seasonal_real_packs <source root>");
		return 2;
	}
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal real packs", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);
	assert(CHDIR(argv[1]) == 0);
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	assert(config_set_string(&gstate.config_user, "pack.cache", "false"));
	tex_test_upload_hook = upload_hook; /* counts mask uploads; faults only when asked */

	static const char* const packs[2] = {"assets", "packs/isabella-ii"};
	s_track = true;
	(void)run("assets", 615); /* warm-up: first-load-only allocations */
	for(int p = 0; p < 2; p++) {
		const char* pack = packs[p];
		/* which root supplies each sheet */
		const char* troot = exists(pack, "terrain.png") ? pack : "assets";
		const char* iroot = exists(pack, "gui/items.png") ? pack : "assets";
		const char* kroot = exists(pack, "art/kz.png") ? pack : "assets";
		const char* mroot = exists(pack, "terrain/moon.png") ? pack : "assets";
		unsigned bad = 0;
		bool tinted = false;
		unsigned xt = count_tiles(troot, "christmas", "terrain", &bad, &tinted);
		unsigned xi = count_tiles(iroot, "christmas", "items", &bad, &tinted);
		unsigned ht = count_tiles(troot, "halloween", "terrain", &bad, &tinted);
		unsigned hi = count_tiles(iroot, "halloween", "items", &bad, &tinted);
		unsigned xw = exists(kroot, "seasonal/christmas/art/kz.png")
			+ exists(mroot, "seasonal/christmas/moon.png")
			+ exists("assets", "seasonal/christmas/title-logo.png");
		unsigned hw = exists(kroot, "seasonal/halloween/art/kz.png")
			+ exists(mroot, "seasonal/halloween/moon.png")
			+ exists("assets", "seasonal/halloween/title-logo.png");
		printf("     %s: christmas %u terrain + %u item tiles + %u whole; "
			   "halloween %u + %u tiles + %u whole\n",
			   pack, xt, xi, xw, ht, hi, hw);
		char label[160];
		snprintf(label, sizeof label, "R2 %s: no stray names in the tile folders", pack);
		check(bad == 0, label);
		snprintf(label, sizeof label,
				 "R2 %s: no shipped tile on a run-time-tinted cell (leaf cells parent-exact in both leaf modes)", pack);
		check(!tinted, label);

		unsigned lights = 0;
		{
			bool t2 = false;
			unsigned b2 = 0;
			lights = count_tiles(troot, "christmas", "terrain-lights", &b2, &t2);
			snprintf(label, sizeof label, "R2 %s: terrain-lights holds only leaf tiles", pack);
			check(b2 == 0, label);
		}
		struct run off = run(pack, 615);
		check(!tex_atlas_leaf_lights(), "R6 Off: no leaf lights in the atlas");
		snprintf(label, sizeof label, "%s Off", pack);
		mask_checks(label, &off);
		check(off.st.files_opened == 0 && off.st.tiles_applied == 0
				  && off.st.whole_applied == 0,
			  "R1 Off: no seasonal file is even opened");
		struct run x = run(pack, 1215);
		snprintf(label, sizeof label, "R6 %s Christmas: all %u leaf light layers loaded, atlas carries the lights",
				 pack, lights);
		check(lights > 0 && x.st.leaf_layers == lights && tex_atlas_leaf_lights(), label);
		snprintf(label, sizeof label, "R5 %s: 18 Christmas splash lines", pack);
		check(x.st.splash_lines == 18, label);
		struct run h = run(pack, 1031);
		snprintf(label, sizeof label,
				 "W5 %s: each normal whole image is read ONCE (no double decode when its seasonal file is absent)",
				 pack);
		check(off.kz_opens == 1 && off.logo_opens == 1 && x.kz_opens == 1 && x.logo_opens == 1
				  && h.kz_opens == 1 && h.logo_opens == 1,
			  label);
		printf("     normal opens kz/logo: off %u/%u xmas %u/%u halloween %u/%u\n", off.kz_opens,
			   off.logo_opens, x.kz_opens, x.logo_opens, h.kz_opens, h.logo_opens);
		snprintf(label, sizeof label, "R5 %s: 11 Halloween splash lines; no leaf lights", pack);
		check(h.st.splash_lines == 11 && !tex_atlas_leaf_lights(), label);
		struct run off2 = run(pack, 615);

		snprintf(label, sizeof label, "R1 %s Christmas: all %u tiles + %u whole applied, none refused",
				 pack, xt + xi, xw);
		check(x.st.tiles_applied == xt + xi && x.st.tiles_refused == 0
				  && x.st.names_ignored == 0 && x.st.whole_applied == xw
				  && x.st.whole_refused == 0 && x.st.legacy_sets_applied == 0,
			  label);
		printf("     christmas stats: tiles %u/%u refused, whole %u/%u refused, lines %u\n",
			   x.st.tiles_applied, x.st.tiles_refused, x.st.whole_applied,
			   x.st.whole_refused, x.st.splash_lines);
		snprintf(label, sizeof label, "R1 %s Halloween: %u tiles + %u whole applied, none refused",
				 pack, ht + hi, hw);
		check(h.st.tiles_applied == ht + hi && h.st.tiles_refused == 0
				  && h.st.whole_applied == hw && h.st.whole_refused == 0,
			  label);
		snprintf(label, sizeof label, "R1 %s: the shipped art is actually there", pack);
		check(xt > 0 && xi > 0 && xw > 0 && hw > 0, label);
		snprintf(label, sizeof label, "R5 %s: splash lines from the shipped files", pack);
		check(x.st.splash_lines > 0 && h.st.splash_lines > 0, label);
		check(off2.shape == off.shape && off2.upload == off.upload,
			  "R1 Off again: the same slots");

		snprintf(label, sizeof label, "%s xmas", p ? "isabella-ii" : "earth-and-ash");
		measure(label, &off, &x);
		snprintf(label, sizeof label, "%s halloween", p ? "isabella-ii" : "earth-and-ash");
		measure(label, &off, &h);

		/* ---- EASTER-TEXTURES (window A): Holy Week = palm door + bun only;
		 * Easter Sunday .. Octave = the full set; outside = Off exactly ---- */
		{
			int yr = 0, em = 0, ed = 0;
			assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", 615));
			tex_seasonal_refresh();
			yr = seasonal_snapshot()->year;
			assert(yr && seasonal_easter_date(yr, &em, &ed));
			int e_mmdd = mmdd_at(yr, em, ed, 0), oct_mmdd = mmdd_at(yr, em, ed, 7);
			int pre_mmdd = mmdd_at(yr, em, ed, -8), post_mmdd = mmdd_at(yr, em, ed, 8);
			int palm_mmdd = mmdd_at(yr, em, ed, -7), sat_mmdd = mmdd_at(yr, em, ed, -1);
			const char* sroot = exists(pack, "terrain/sun.png") ? pack : "assets";
			unsigned et = count_tiles(troot, "easter", "terrain", &bad, &tinted);
			unsigned ei = count_tiles(iroot, "easter", "items", &bad, &tinted);
			unsigned wt = count_tiles(troot, "holyweek", "terrain", &bad, &tinted);
			unsigned wi = count_tiles(iroot, "holyweek", "items", &bad, &tinted);
			/* the mob skins: the pack's own (pack override) else the bundled */
			static const char* const mobs[3] = {"sheep.png", "sheep_fur.png", "chicken.png"};
			const char* mob_root[3];
			unsigned ew = exists(kroot, "seasonal/easter/art/kz.png")
				+ exists(sroot, "seasonal/easter/sun.png")
				+ exists("assets", "seasonal/easter/title-logo.png");
			for(int k = 0; k < 3; k++) {
				char rel[80];
				snprintf(rel, sizeof rel, "seasonal/easter/mob/%s", mobs[k]);
				mob_root[k] = exists(pack, rel) ? pack : "assets";
				ew += exists(mob_root[k], rel);
			}
			printf("     %s easter: %u terrain + %u item tiles + %u whole; holyweek %u + %u\n",
				   pack, et, ei, ew, wt, wi);
			snprintf(label, sizeof label, "E0 %s: holyweek/ holds ONLY the palm door 81 and the bun 41", pack);
			check(wt == 1 && wi == 1 && exists(troot, "seasonal/holyweek/terrain/81.png")
					  && exists(iroot, "seasonal/holyweek/items/41.png"),
				  label);
			snprintf(label, sizeof label, "E0 %s: easter/ holds the full set (11 terrain, 2 items, sun, 3 mobs)", pack);
			check(et == 11 && ei == 2 && exists(sroot, "seasonal/easter/sun.png")
					  && mob_root[0] == pack && mob_root[1] == pack && mob_root[2] == pack,
				  label);
			snprintf(label, sizeof label, "E0 %s: no stray names, no tile on a tinted cell", pack);
			check(bad == 0 && !tinted, label);

			uint64_t h_off = content_hash();
			(void)run(pack, 615);
			h_off = content_hash();
			int outside[2] = {pre_mmdd, post_mmdd};
			for(int k = 0; k < 2; k++) {
				struct run o = run(pack, outside[k]);
				snprintf(label, sizeof label,
						 "E1 %s %04d (Easter %+d): every slot + atlas == Off, nothing opened",
						 pack, outside[k], k ? 8 : -8);
				check(content_hash() == h_off && o.st.files_opened == 0
						  && seasonal_current() == SEASON_NONE && !tex_atlas_grass_lights()
						  && !tex_atlas_leaf_lights(),
					  label);
			}
			int hw_days[2] = {palm_mmdd, sat_mmdd};
			for(int k = 0; k < 2; k++) {
				struct run w = run(pack, hw_days[k]);
				snprintf(label, sizeof label,
						 "E2 %s %04d Holy Week: only the door + bun (%u tiles, 1 whole = logo), no lights",
						 pack, hw_days[k], w.st.tiles_applied);
				check(seasonal_current() == SEASON_HOLYWEEK && w.st.tiles_applied == 2
						  && w.st.tiles_refused == 0 && w.st.whole_applied == 1
						  && w.st.whole_refused == 0 && !tex_atlas_grass_lights()
						  && !tex_atlas_leaf_lights(),
					  label);
			}
			int e_days[2] = {e_mmdd, oct_mmdd};
			for(int k = 0; k < 2; k++) {
				struct run e = run(pack, e_days[k]);
				snprintf(label, sizeof label,
						 "E3 %s %04d Easter: %u/%u tiles, %u/%u whole, none refused; blossom + flowers on",
						 pack, e_days[k], e.st.tiles_applied, et + ei, e.st.whole_applied, ew);
				check(seasonal_current() == SEASON_EASTER && e.st.tiles_applied == et + ei
						  && e.st.tiles_refused == 0 && e.st.whole_applied == ew
						  && e.st.whole_refused == 0 && tex_atlas_grass_lights()
						  && tex_atlas_leaf_lights() && e.st.leaf_layers == 2,
					  label);
				printf("MEASURE %s easter %04d: peak %zu B (off %zu) d=%+ld B, seasonal-held peak %zu B, "
					   "decoder peak %zu B, whole-decoder peak %zu B, opened %u, read %zu B, %.1f ms (off %.1f)\n",
					   pack, e_days[k], e.peak, off.peak, (long)e.peak - (long)off.peak,
					   e.st.peak_bytes, e.st.decoder_peak_bytes, e.st.whole_decoder_peak_bytes,
					   e.st.files_opened, e.st.bytes_read, e.ms, off.ms);
				snprintf(label, sizeof label, "R4 %s Easter: seasonal-held peak incl. decoder <= 64 KiB + M (one mask plane), peak - M <= 64 KiB, transient delta <= 576 KiB", pack);
				printf("MEASURE %s easter %04d: seasonal-held peak %zu B = M %zu + %ld B (the rest, <= 65536)\n",
					   pack, e_days[k], e.st.peak_bytes, e.M, (long)e.st.peak_bytes - (long)e.M);
				check(e.st.peak_bytes <= 64 * 1024 + e.M
						  && (long)e.st.peak_bytes - (long)e.M <= 64 * 1024
						  && e.st.decoder_peak_bytes <= 64 * 1024
						  && (long)e.peak - (long)off.peak <= 576 * 1024,
					  label);
				snprintf(label, sizeof label, "R3 %s Easter: zero extra upload bytes, same slot shapes", pack);
				check(e.shape == off.shape && e.upload == off.upload, label);
				snprintf(label, sizeof label, "%s Easter %04d", pack, e_days[k]);
				mask_checks(label, &e);
				if(k == 0) {
					const struct tex_gfx* slot[3] = {&texture_sheep, &texture_sheep_fur,
													 &texture_chicken};
					for(int m = 0; m < 3; m++) {
						char rel[96];
						snprintf(rel, sizeof rel, "seasonal/easter/mob/%s", mobs[m]);
						snprintf(label, sizeof label, "E4 %s Easter: mob/%s == %s/%s (pack override)",
								 pack, mobs[m], mob_root[m], rel);
						check(slot_is_file(slot[m], mob_root[m], rel), label);
					}
					snprintf(label, sizeof label, "E4 %s Easter: terrain/sun.png == %s/seasonal/easter/sun.png",
							 pack, sroot);
					check(slot_is_file(&texture_sun, sroot, "seasonal/easter/sun.png"), label);
				}
			}
			(void)run(pack, 615);
		}
	}
	/* R3 (finding 8): the mask upload in the other cases, on the bundled pack */
	{
		char label[220];
		/* filtered atlas (render.mipmaps): no lights, no mask upload */
		assert(json_object_dotset_boolean(json_object(gstate.config_user.root), "render.mipmaps", 1)
			   == JSONSuccess);
		struct run f = run("assets", 1215);
		mask_checks("assets December, render.mipmaps (filtered atlas)", &f);
		assert(json_object_dotremove(json_object(gstate.config_user.root), "render.mipmaps") == JSONSuccess);
		/* absent layers: a December pack whose terrain.png has no light layers */
		{
			char dir[600];
			const char* tmp = getenv("TEMP") ? getenv("TEMP") : getenv("TMP");
			snprintf(dir, sizeof dir, "%s/cw_realpacks_nolayers_%lu", tmp ? tmp : ".",
					 (unsigned long)clock());
			MKDIR(dir);
			unsigned char* png = NULL;
			unsigned pw = 0, ph = 0;
			assert(lodepng_decode32_file(&png, &pw, &ph, "assets/terrain.png") == 0);
			char path[700];
			snprintf(path, sizeof path, "%s/terrain.png", dir);
			assert(lodepng_encode32_file(path, png, pw, ph) == 0);
			free(png);
			struct run a = run(dir, 1215);
			check(!a.lit && a.st.leaf_layers == 0,
				  "R3 setup: a December pack with no light layers has no leaf lights");
			mask_checks("December, light layers absent", &a);
			remove(path);
			RMDIR(dir);
		}
		/* a lit pair on screen, then a reload whose mask upload is refused */
		struct run lit = run("assets", 1215);
		mask_checks("assets December (pair on screen)", &lit);
		s_refuse_mask = true;
		unsigned refusals = s_mask_refusals;
		struct run r = run("assets", 1215);
		snprintf(label, sizeof label,
				 "R3 refused mask upload: the load installs plain oak and NO mask (refusals %u, mask uploads %u, M %zu)",
				 s_mask_refusals - refusals, r.mask_uploads, r.M);
		check(s_mask_refusals == refusals + 1 && r.mask_uploads == 0 && r.M == 0 && !r.lit
				  && r.st.leaf_mask_bytes == 0 && !texture_leaf_light_mask.data,
			  label);
		/* a lit pair on screen, then the mask accepted but the atlas refused */
		lit = run("assets", 1215);
		const void* old_data = texture_leaf_light_mask.data;
		unsigned old_id = texture_leaf_light_mask.id;
		size_t live_before = s_live;
		s_refuse_atlas = true;
		unsigned arefusals = s_atlas_refusals;
		s_mask_uploads = 0;
		bool ok = tex_init();
		snprintf(label, sizeof label,
				 "R3 mask accepted, atlas refused: one mask upload happened, its storage was released (live %+ld B), the old mask stays",
				 (long)s_live - (long)live_before);
		check(!ok && s_atlas_refusals == arefusals + 1 && s_mask_uploads == 1
				  && texture_leaf_light_mask.data == old_data && texture_leaf_light_mask.id == old_id
				  && tex_seasonal_stats()->leaf_mask_bytes == lit.M && s_live == live_before,
			  label);
		/* the Wii fit guard on the shipped packs: a 256x256 atlas's mask is
		 * exactly the limit (65,536 B), so it is still made */
		check(tex_atlas_light_mask_limit != NULL, "R3 setup: the fit guard (tex_atlas_light_mask_limit) is linked");
		if(tex_atlas_light_mask_limit)
			tex_atlas_light_mask_limit(TEX_LEAF_LIGHT_MASK_WII_LIMIT);
		static const char* const shipped[2] = {"assets", "packs/isabella-ii"};
		for(int k = 0; k < 2; k++) {
			struct run wii = run(shipped[k], 1215);
			snprintf(label, sizeof label, "%s December, Wii fit guard (limit 65,536 B)", shipped[k]);
			mask_checks(label, &wii);
			snprintf(label, sizeof label,
					 "R3 %s December, Wii fit guard: the 256x256 mask (M %zu == the limit) is still made, lights on",
					 shipped[k], wii.M);
			check(wii.lit && wii.M == TEX_LEAF_LIGHT_MASK_WII_LIMIT && wii.mask_uploads == 1, label);
		}
		if(tex_atlas_light_mask_limit)
			tex_atlas_light_mask_limit(0);
		(void)run("assets", 615);
	}
	s_track = false;
	glfwDestroyWindow(gl);
	glfwTerminate();
	if(failures) {
		printf("test_seasonal_real_packs: %u FAILED\n", failures);
		return 1;
	}
	puts("test_seasonal_real_packs: PASS");
	return 0;
}
