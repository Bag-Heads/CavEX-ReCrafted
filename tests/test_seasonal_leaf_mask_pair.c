/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SEASONAL-PERF-FIX r3/r4: the terrain atlas and its leaf light mask are ONE
 * pair (platform/texture.c tex_load_pack). r4: the mask is uploaded DURING
 * the cut, before any oak cell is lit (tex_atlas_light_mask_sink); a refused
 * mask upload gives a cut with PLAIN oak/birch that needs no mask. Real PC pipeline: gfx_setup
 * (hidden window, the production program), tex_init on the bundled pack
 * ("assets") and packs/isabella-ii in December (both carry leaf lights).
 * Upload faults come from the test-only seam in pc/texture.c
 * (tex_test_upload_hook, CAVEWII_TESTING builds only): a refused upload frees
 * the image like a real failure. A link-time --wrap cannot reach these calls
 * (platform/texture.c #includes pc/texture.c). Live heap bytes come from
 * -Wl,--wrap=malloc/calloc/realloc/free.
 *
 *   C  (argument "first") the first-ever load -- pc gfx_setup's own tex_init --
 *      is December with lights and its mask upload fails: setup SUCCEEDS (the
 *      game starts), an atlas is installed with plain oak (no leaf lights), no
 *      mask.
 *   A  from an installed pair A (assets, December), loading pack B
 *      (isabella-ii, December) with B's MASK upload failing: the load
 *      SUCCEEDS, B's atlas is installed with PLAIN oak/birch (the oak, birch
 *      and RAW oak cells, fancy and fast, byte-equal to B's lights-off cut),
 *      spruce cells still lit, tex_atlas_leaf_lights() false, NO mask on
 *      screen (A's mask freed, unit 2 empty, the mask off with
 *      texture_terrain), whole_refused unchanged; reloading A afterwards
 *      returns the heap to A's steady-state live bytes (nothing leaked).
 *   B  the same with B's ATLAS upload failing: pair A intact (ids, pointers,
 *      bytes, binding), B's mask was really uploaded first and is freed again
 *      (the heap returns to A's steady state), nothing leaked.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "config.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "network/client_interface.h"
#include "parson/parson.h"
#include "platform/texture_mip.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "world.h"

extern struct tex_gfx texture_leaf_light_mask; /* platform/texture.c */

/* ---- heap accounting (as test_seasonal_real_packs) ---- */
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
#define TBL_BITS 20
#define TBL_SIZE (1u << TBL_BITS)
static void* s_ptr[TBL_SIZE];
static size_t s_size[TBL_SIZE];
#define TOMB ((void*)1)
static size_t s_live;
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
		else if(old && n)
			note_alloc(old, 0);
	}
	return p;
}
void __wrap_free(void* p) {
	if(s_track)
		note_free(p);
	__real_free(p);
}

/* ---- upload faults: the test-only seam in pc/texture.c ---- */
extern bool (*tex_test_upload_hook)(enum tex_format type, bool atlas);
static bool s_fail_mask, s_fail_atlas;
static unsigned s_mask_loads, s_atlas_loads;
static bool upload_hook(enum tex_format type, bool atlas) {
	if(!atlas && type == TEX_FMT_I8_PLANE) {
		s_mask_loads++;
		if(s_fail_mask) {
			s_fail_mask = false;
			return false;
		}
	}
	if(atlas && type == TEX_FMT_RGBA16) {
		s_atlas_loads++;
		if(s_fail_atlas) {
			s_fail_atlas = false;
			return false;
		}
	}
	return true;
}

static unsigned failures;
static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

static uint64_t fnv(const void* p, size_t n) {
	uint64_t h = 1469598103934665603ull;
	for(size_t k = 0; k < n; k++)
		h = (h ^ ((const uint8_t*)p)[k]) * 1099511628211ull;
	return h;
}

struct pair {
	GLuint atlas_id, mask_id;
	const void *atlas_data, *mask_data;
	size_t w, h, mask_bytes;
	uint64_t atlas_hash, mask_hash;
};
static struct pair pair_now(void) {
	struct pair p = {0};
	p.atlas_id = texture_terrain.id;
	p.mask_id = texture_leaf_light_mask.id;
	p.atlas_data = texture_terrain.data;
	p.mask_data = texture_leaf_light_mask.data;
	p.w = texture_terrain.width;
	p.h = texture_terrain.height;
	p.mask_bytes = texture_leaf_light_mask.data_bytes;
	if(texture_terrain.data)
		p.atlas_hash = fnv(texture_terrain.data, texture_terrain.data_bytes);
	if(texture_leaf_light_mask.data)
		p.mask_hash = fnv(texture_leaf_light_mask.data, texture_leaf_light_mask.data_bytes);
	return p;
}
static bool pair_same(const struct pair* a, const struct pair* b) {
	return a->atlas_id == b->atlas_id && a->mask_id == b->mask_id
		&& a->atlas_data == b->atlas_data && a->mask_data == b->mask_data
		&& a->w == b->w && a->h == b->h && a->mask_bytes == b->mask_bytes
		&& a->atlas_hash == b->atlas_hash && a->mask_hash == b->mask_hash;
}

static GLint prog;
static GLint unit2_binding(void) {
	GLint id = 0;
	glActiveTexture(GL_TEXTURE2);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &id);
	glActiveTexture(GL_TEXTURE0);
	return id;
}
static int mask_on_with_terrain(void) {
	gfx_bind_texture(&texture_terrain);
	GLint v = -1;
	glGetUniformiv((GLuint)prog, glGetUniformLocation((GLuint)prog, "enable_tint_mask"), &v);
	return v;
}

/* one atlas cell (content + border) of two atlases of texture_terrain's size */
static bool cell_equal(const uint8_t* a, const uint8_t* b, enum tex_atlas_entry e) {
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

static bool load(const char* pack, int mmdd) {
	config_set_string(&gstate.config_user, "paths.texturepack", pack);
	config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd);
	return tex_init();
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	bool first_mode = argc > 1 && !strcmp(argv[1], "first");
	putenv("CAVEWII_HEADLESS=1");
	dict_entity_init(gstate.entities);
	if(!clin_init())
		return 2;
	world_create(&gstate.world);
	blocks_init();
	gstate.config_user.root = json_value_init_object();
	config_set_string(&gstate.config_user, "pack.cache", "false");
	tex_test_upload_hook = upload_hook;
	if(first_mode) {
		/* C: the FIRST-EVER load (pc gfx_setup runs tex_init itself) is a
		 * December load with lights whose mask upload fails */
		config_set_string(&gstate.config_user, "paths.texturepack", "assets");
		config_set_int(&gstate.config_user, "debug.seasonal_force_date", 1215);
		s_fail_mask = true;
		bool up = gfx_setup();
		printf("     C: gfx_setup (its tex_init) %s, mask uploads %u, atlas uploads %u, terrain %p, mask %p\n",
			   up ? "true" : "false", s_mask_loads, s_atlas_loads, (void*)texture_terrain.data,
			   (void*)texture_leaf_light_mask.data);
		check(up && s_mask_loads == 1 && !s_fail_mask && texture_terrain.data
				  && !texture_leaf_light_mask.data && !tex_atlas_leaf_lights(),
			  "C first-ever load, mask upload fails: setup succeeds (game starts), atlas installed with plain oak, no mask");
		if(failures) {
			printf("test_seasonal_leaf_mask_pair first: %u FAILED\n", failures);
			return 1;
		}
		puts("PASS test_seasonal_leaf_mask_pair first");
		return 0;
	}
	if(!gfx_setup()) {
		check(false, "SETUP GL: gfx_setup failed (no GL on this host)");
		return 1;
	}
	glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
	char label[200];

	bool ok;
	/* the bundled pack's Off load and the December load (pair A's source) */
	ok = load("assets", 615) && load("assets", 1215);
	check(ok && texture_leaf_light_mask.data, "setup: the bundled pack December loads with a mask");

	/* B's lights-off cut, for the plain-oak comparison */
	ok = load("packs/isabella-ii", 615);
	size_t b_bytes = texture_terrain.width * texture_terrain.height * 4;
	uint8_t* b_off = malloc(b_bytes);
	if(!b_off || !texture_terrain.data)
		return 2;
	memcpy(b_off, texture_terrain.data, b_bytes);
	check(ok, "setup: pack B (isabella-ii) Off cut");

	/* the baseline of B's clean load (its whole_refused) */
	unsigned clean0 = s_atlas_loads, mclean0 = s_mask_loads;
	ok = load("packs/isabella-ii", 1215);
	unsigned b_refused = tex_seasonal_stats()->whole_refused;
	unsigned b_atlas = s_atlas_loads - clean0, b_masks = s_mask_loads - mclean0;
	printf("     B clean load: %u atlas uploads (terrain + particles), %u mask upload\n", b_atlas, b_masks);
	check(ok && texture_leaf_light_mask.data, "setup: pack B (isabella-ii) December loads with a mask");

	/* the steady state of pair A */
	s_track = true;
	ok = load("assets", 1215) && load("assets", 1215);
	size_t live_a = s_live;
	struct pair A = pair_now();
	check(ok && A.mask_data && A.atlas_data && unit2_binding() == (GLint)A.mask_id
			  && mask_on_with_terrain() == 1,
		  "setup: pair A (assets, December) installed, its mask on unit 2 and on with texture_terrain");

	/* A: B's mask upload fails */
	s_fail_mask = true;
	unsigned atlas_before = s_atlas_loads;
	ok = load("packs/isabella-ii", 1215);
	const struct tex_seasonal_stats st_fa = *tex_seasonal_stats();
	printf("     A: tex_init %s, whole_refused %u (B clean %u), atlas uploads in this load %u (B clean %u)\n",
		   ok ? "true" : "false", st_fa.whole_refused, b_refused, s_atlas_loads - atlas_before, b_atlas);
	check(ok && !s_fail_mask, "A B's mask upload fails: the load succeeds");
	check(st_fa.whole_refused == b_refused, "A whole_refused unchanged (== B's clean load)");
	check(s_atlas_loads - atlas_before == b_atlas && texture_terrain.data
			  && texture_terrain.id != A.atlas_id
			  && texture_terrain.width * texture_terrain.height * 4 == b_bytes,
		  "A B's atlas is uploaded and installed");
	{
		static const enum tex_atlas_entry plain[] = {TEXAT_LEAVES_OAK, TEXAT_LEAVES_BIRCH,
			TEXAT_LEAVES_OAK_RAW, TEXAT_LEAVES_OAK_FAST, TEXAT_LEAVES_BIRCH_FAST,
			TEXAT_LEAVES_OAK_FAST_RAW};
		bool all_plain = true;
		for(size_t i = 0; i < sizeof plain / sizeof plain[0]; i++)
			all_plain = all_plain && cell_equal(texture_terrain.data, b_off, plain[i]);
		bool spruce_lit = !cell_equal(texture_terrain.data, b_off, TEXAT_LEAVES_SPRUCE);
		check(all_plain && !tex_atlas_leaf_lights(),
			  "A B's oak, birch and RAW oak cells (fancy + fast) == B's lights-off cut, byte for byte; no leaf lights");
		check(spruce_lit, "A B's spruce cells are still lit");
	}
	check(!texture_leaf_light_mask.data && unit2_binding() == 0 && mask_on_with_terrain() == 0,
		  "A no mask on screen: A's mask freed, unit 2 empty, the mask off with texture_terrain");
	ok = load("assets", 1215);
	snprintf(label, sizeof label, "A nothing leaked: reloading A returns the heap to A's steady state (%zu vs %zu B)",
			 s_live, live_a);
	check(ok && s_live == live_a, label);

	/* B: B's atlas upload fails */
	A = pair_now();
	live_a = s_live;
	s_fail_atlas = true;
	unsigned masks_before = s_mask_loads, atlases_before = s_atlas_loads;
	ok = load("packs/isabella-ii", 1215);
	struct pair after = pair_now();
	printf("     B: tex_init %s, mask uploads in this load %u, atlas uploads %u\n",
		   ok ? "true" : "false", s_mask_loads - masks_before, s_atlas_loads - atlases_before);
	check(!ok && !s_fail_atlas, "B B's atlas upload fails: tex_init reports failure");
	check(b_masks == 1 && s_mask_loads == masks_before + 1 && s_atlas_loads - atlases_before == b_atlas,
		  "B B's mask was uploaded (before the atlas), then the atlas upload was refused");
	check(pair_same(&A, &after), "B texture_terrain + texture_leaf_light_mask are still pair A (ids, pointers, bytes)");
	check(unit2_binding() == (GLint)A.mask_id && mask_on_with_terrain() == 1,
		  "B gfx still binds A's mask (unit 2) and uses it with texture_terrain");
	ok = load("assets", 1215);
	snprintf(label, sizeof label, "B nothing leaked: reloading A returns the heap to A's steady state (%zu vs %zu B)",
			 s_live, live_a);
	check(ok && s_live == live_a, label);

	s_track = false;
	free(b_off);
	if(failures) {
		printf("test_seasonal_leaf_mask_pair: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_seasonal_leaf_mask_pair");
	return 0;
}
