/*
	SEASONAL leaf lights (0.1.2 approved addition, cosmetic only; round 2 of
	SEASONAL-OVERLAY-GEN; docs/seasonal_looks.md): the production atlas
	(tex_atlas_block -> tex_read_atlas -> the seasonal pass) and the real
	chunk mesher + piston-moving renderer.

	  T1 EQUIVALENCE (hot render path, CLAUDE.md section 3 T1): Off, a date
	     outside December, and December with NO light layers give an atlas
	     and a mesh (every list's bytes, fast and fancy, all four leaf metas,
	     biome-tinted and plain columns) and a piston-moving leaf emission
	     byte-identical to the PARENT's (goldens pinned from 67e2aad27's
	     mesher/atlas/leaf sources -- never recaptured from this tip).
	  SEASONAL-PERF-FIX (2026-11-26, one quad per face; was two):
	  L1 December with layers 52/53/132/133: the baked leaf cells hold each
	     light untinted, the RAW oak cells hold the SAME light texels opaque
	     (no hole), every other atlas texel is unchanged; the light mask
	     (tex_atlas_light_mask_take) is 255 exactly at the RAW-cell light
	     texels and their border texels, 0 elsewhere (every texel checked
	     against a model built from the lights-off atlas + the layers).
	  L2 mesh: the whole December mesh is byte-identical to the Off mesh (no
	     extra quad anywhere); fast and fancy. W1 the same for white foliage.
	  C  (SAMPLER) the December composite: OLD = the parent's two quads
	     (baked untinted under-quad + RAW face with holes, tinted), NEW = one
	     RAW face, tint factor from the mask; texel-exact for every RAW-cell
	     texel, every light and tint, in GX TEV integer arithmetic (RGB5A3
	     texels, I8 mask) and the PC shader's float arithmetic.
	  L3 a pack with only the 52/132 layers (Earth & Ash ships no fast tile):
	     the fast cells take the fancy layer, like their opaque_from fallback.
	  L4 piston-moving raw-oak leaf: no extra quad, list == the Off list.
	  E  lights on cell edges/corners: borders in the atlas, mask, composite.
	  M  every cut without lights (Off, other months, no layers, mipmaps,
	     in-world holds) gives no mask.
	  MEASURE: verts / bytes / per-chunk build ms of an oak forest, Off vs
	     December-with-lights (the Wii cost is perf_stress_5m at 1215).
*/
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

#include "block/block_leaves.h"
#include "block/blocks.h"
#include "block/blocks_data.h"
#include "chunk.h"
#include "chunk_mesher.h"
#include "config.h"
#include "parson/parson.h"
#include "game/game_state.h"
#include "graphics/biome_color.h"
#include "graphics/texture_atlas.h"
#ifndef CAVEWII_PISTON_RENDER_TEST
#define CAVEWII_PISTON_RENDER_TEST
#endif
#include "graphics/render_piston_moving.h"
#include "network/piston_moving_transport.h"
#include "lodepng/lodepng.h"
#include "network/client_interface.h"
#include "platform/displaylist.h"
#include "platform/mem2.h"
#include "platform/texture.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "support/test_fixture_dir.h"
#include "world.h"
#include "platform/texture_mip.h"
#include "platform/tex_gx_conv.h"
#include "light_brightness.h"

#define HANG_TIMEOUT_MS 10000
#define IMG 256
#define TILE 16

/* Goldens: this test's Off scene on 67e2aad27's mesher/atlas/leaf sources
 * (captured 2026-11-24 with those six files at the parent; see
 * merge/SEASONGEN-A-RESULT.md Round 2). */
#define GOLD_ATLAS 0x7cdad3d3baaa1ed8ull
#define GOLD_MESH_FAST 0xf06c027273ff1e8full
#define GOLD_MESH_FANCY 0xa02e2fc52c7b6b57ull
#define GOLD_PISTON 0x37b342bcb17907cbull
/* Round 3: the Off atlas's generated LOD1 (render.mipmaps), parent sources. */
#define GOLD_LOD1 0x55dbb70e5108e975ull

static uint8_t g_img[IMG * IMG * 4];
static char g_fixture[160];
static unsigned failures;

static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

static uint64_t fnv(uint64_t h, const void* p, size_t n) {
	const uint8_t* b = p;
	for(size_t k = 0; k < n; k++)
		h = (h ^ b[k]) * 1099511628211ull;
	return h;
}
#define FNV0 1469598103934665603ull

static void build_synthetic_terrain(void) {
	for(int y = 0; y < IMG; y++)
		for(int x = 0; x < IMG; x++) {
			int tx = x / TILE, ty = y / TILE, u = x % TILE, v = y % TILE;
			uint8_t* p = g_img + (y * IMG + x) * 4;
			p[0] = (uint8_t)(tx * 16 + u);
			p[1] = (uint8_t)(ty * 16 + v);
			p[2] = (uint8_t)((tx * 37 + ty * 11 + u * 3 + v * 5) & 0xFF);
			p[3] = ((u + v + tx) % 7 == 0) ? 0 : 255;
			/* the fast leaf tiles are opaque, like a real pack's */
			if((tx == 5 && ty == 3) || (tx == 5 && ty == 8))
				p[3] = 255;
		}
}

static uint8_t* make_colormap(uint32_t seed) {
	uint8_t* m = mem2_alloc(256 * 256 * 4);
	assert(m);
	for(int i = 0; i < 256 * 256; i++) {
		seed = seed * 1103515245u + 12345u;
		m[i * 4 + 0] = (uint8_t)(seed >> 8);
		m[i * 4 + 1] = (uint8_t)(seed >> 16);
		m[i * 4 + 2] = (uint8_t)(seed >> 24);
		m[i * 4 + 3] = 255;
	}
	return m;
}

static volatile int g_drain_run = 1;
static void* drain_entry(void* arg) {
	(void)arg;
	while(g_drain_run) {
		clin_drain_discard();
		thread_msleep(1);
	}
	clin_drain_discard();
	return NULL;
}

static struct world w;

static bool wait_for_mesh(struct chunk* c) {
	ptime_t t0 = time_get();
	while(c->mesh_in_flight) {
		chunk_mesher_receive();
		if(c->mesh_in_flight) {
			if(time_diff_ms(t0, time_get()) > HANG_TIMEOUT_MS)
				return false;
			thread_msleep(1);
		}
	}
	return true;
}

static bool mesh_chunk_and_wait(struct chunk* c) {
	c->dirty_generation++;
	c->mesh_in_flight = false;
	ptime_t t0 = time_get();
	while(!chunk_mesher_send(c)) {
		chunk_mesher_receive();
		thread_msleep(1);
		if(time_diff_ms(t0, time_get()) > HANG_TIMEOUT_MS)
			return false;
	}
	c->rebuild_displist = false;
	c->first_meshed = true;
	c->mesh_in_flight = true;
	return wait_for_mesh(c);
}

static void set_blk(int x, int y, int z, uint8_t type, uint8_t meta) {
	world_set_block(&w, x, y, z,
					(struct block_data) {.type = type,
										 .metadata = meta,
										 .sky_light = 15,
										 .torch_light = 0},
					false);
}

static struct chunk* chunk_at(int cx, int cy, int cz) {
	struct chunk* c = world_find_chunk(&w, cx * 16, cy * 16, cz * 16);
	assert(c && "SETUP: chunk not resident");
	return c;
}

static void clear_box(int x0, int y0, int z0, int x1, int y1, int z1) {
	for(int y = y0; y <= y1; y++)
		for(int z = z0; z <= z1; z++)
			for(int x = x0; x <= x1; x++)
				set_blk(x, y, z, BLOCK_AIR, 0);
}

/* The scene: chunk (1,4,0) is a tinted column (world_set_section_tint),
 * chunk (0,4,0) is not. Leaves of every meta, in clumps and alone. */
static void scene(void) {
	uint8_t gi[CHUNK_SIZE * CHUNK_SIZE], gj[CHUNK_SIZE * CHUNK_SIZE];
	memset(gi, 77, sizeof gi);
	memset(gj, 140, sizeof gj);
	clear_box(0, 64, 0, 31, 79, 15);
	world_set_section_tint(&w, 16, 0, gi, gj);
	for(int cx = 0; cx < 2; cx++)
		for(int m = 0; m < 4; m++)
			for(int k = 0; k < 3; k++) {
				set_blk(cx * 16 + 2 + m * 3, 66 + k, 4, BLOCK_LEAVES, (uint8_t)m);
				set_blk(cx * 16 + 2 + m * 3, 66, 4 + k, BLOCK_LEAVES, (uint8_t)(m | 8));
			}
	set_blk(5, 72, 9, BLOCK_STONE, 0);
	set_blk(21, 72, 9, BLOCK_LEAVES, 0);
}

struct mesh_sum {
	uint64_t all, tinted, untinted;
	size_t verts, verts_tinted, verts_untinted;
};

static struct mesh_sum mesh_scene(void) {
	struct mesh_sum m = {FNV0, FNV0, FNV0, 0, 0, 0};
	for(int cx = 0; cx < 2; cx++) {
		struct chunk* c = chunk_at(cx, 4, 0);
		assert(mesh_chunk_and_wait(c) && "mesher hang");
		for(int k = 0; k < CHUNK_MESH_LISTS; k++) {
			const struct displaylist* l = c->mesh + k;
			uint32_t hdr[3] = {(uint32_t)k, c->has_displist[k] ? 1u : 0u, 0};
			if(c->has_displist[k] && l->data)
				hdr[2] = (uint32_t)l->index;
			m.all = fnv(m.all, hdr, sizeof hdr);
			uint64_t* part = k >= CHUNK_MESH_PARTS ? &m.tinted : &m.untinted;
			*part = fnv(*part, hdr, sizeof hdr);
			if(c->has_displist[k] && l->data) {
				/* the emitted vertices only (PC: 22 B, 25 B tinted); the
				 * capacity beyond them is not output */
				size_t used = l->index * (l->tinted ? 25u : 22u);
				assert(used <= l->length);
				m.all = fnv(m.all, l->data, used);
				*part = fnv(*part, l->data, used);
				m.verts += l->index;
				if(k >= CHUNK_MESH_PARTS)
					m.verts_tinted += l->index;
				else
					m.verts_untinted += l->index;
			}
		}
	}
	return m;
}

static uint8_t* g_atlas;
static size_t g_aw, g_ah;

/* (Re)build the block atlas the way tex_init does, under the configured
 * date (the season is read by tex_seasonal_refresh, as tex_init does). */
static uint64_t build_atlas(int mmdd) {
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
	tex_seasonal_refresh();
	free(g_atlas);
	g_atlas = tex_atlas_block("terrain.png", &g_aw, &g_ah);
	assert(g_atlas);
	uint8_t tables[2 * TEXAT_MAX];
	tex_atlas_tables_export(tables, tables + TEXAT_MAX);
	uint64_t h = fnv(FNV0, g_atlas, g_aw * g_ah * 4);
	return fnv(h, tables, sizeof tables);
}

void render_piston_moving_test_world_access(
	struct world* world, struct piston_moving_render_access* out);

static uint64_t piston_hash(size_t* quads_out) {
	struct piston_moving_render_access acc;
	render_piston_moving_test_world_access(&w, &acc);
	uint64_t h = FNV0;
	size_t quads = 0;
	for(uint8_t meta = 0; meta < 4; meta++) {
		set_blk(21, 70, 5, BLOCK_PISTON_MOVING, 0);
		struct piston_moving_client_entry e = {
			.x = 21, .y = 70, .z = 5,
			.state = {.stored_id = BLOCK_LEAVES, .stored_meta = meta,
					  .facing = 5, .flags = PISTON_MOVING_FLAG_EXTENDING,
					  .current_progress = 0.25F, .last_progress = 0.25F}};
		struct displaylist dl;
		displaylist_init(&dl, 64, 12);
		size_t q = render_piston_moving_test_emit(&dl, &e, 0.0F, &acc, false);
		quads += q;
		h = fnv(h, &q, sizeof q);
		h = fnv(h, dl.data, dl.index);
		displaylist_destroy(&dl);
		set_blk(21, 70, 5, BLOCK_AIR, 0);
	}
	if(quads_out)
		*quads_out = quads;
	return h;
}

/* The atlas's generated LOD1, as both uploaders build it
 * (tex_mip_downsample_rgba8 on the block atlas). */
static uint8_t* lod1_of_atlas(void) {
	struct tex_atlas_grid grid;
	assert(tex_atlas_grid_init(&grid, g_aw, g_ah));
	assert(tex_atlas_mip_levels(&grid) > 1);
	uint8_t* m = tex_mip_downsample_rgba8(g_atlas, g_aw, g_ah, &grid, 1);
	assert(m);
	return m;
}
static uint64_t lod1_hash(void) {
	uint8_t* m = lod1_of_atlas();
	uint64_t h = fnv(FNV0, m, (g_aw / 2) * (g_ah / 2) * 4);
	free(m);
	return h;
}

/* Round 3 W2: the Off mesher cost through chunk_mesher.c itself (not
 * bench_mesher's copy): an oak + spruce + birch forest on a tinted column,
 * fast and fancy, 40 rebuilds per chunk; printed for the parent-vs-tip
 * comparison in the result note (the same section builds at the parent). */
static void off_cost(void) {
	/* chunk (1,4,0) only: the tinted column scene() already set up */
	clear_box(16, 64, 0, 31, 79, 15);
	for(int z = 1; z < 15; z += 4)
		for(int x = 17; x < 31; x += 4)
			for(int dy = 0; dy < 4; dy++)
				for(int dz = -1; dz <= 1; dz++)
					for(int dx = -1; dx <= 1; dx++)
						if(x + dx >= 16 && x + dx < 32 && z + dz >= 0 && z + dz < 16)
							set_blk(x + dx, 70 + dy, z + dz, BLOCK_LEAVES,
									(uint8_t)((x / 4 + z / 4 + dy) % 4));
	for(int fancy = 0; fancy < 2; fancy++) {
		block_leaves_set_fancy(fancy != 0);
		double ms = 0;
		int n = 0;
		for(int rep = 0; rep < 80; rep++)
			for(int cx = 1; cx < 2; cx++) {
				struct chunk* c = chunk_at(cx, 4, 0);
				assert(mesh_chunk_and_wait(c));
				float last = 0;
				chunk_mesher_build_ms(&last, NULL);
				ms += last;
				n++;
			}
		printf("OFFCOST %s %.4f ms/chunk (n=%d)\n", fancy ? "fancy" : "fast",
			   ms / n, n);
	}
	block_leaves_set_fancy(false);
}

/* The quads of one list, in emission order: which atlas cell each samples
 * (by its first vertex's UV), PC layout (22 B, 25 B tinted). */
static size_t list_cells(const struct displaylist* l, uint8_t* cells, size_t max) {
	size_t stride = l->tinted ? 25 : 22, off = l->tinted ? 17 : 14, n = 0;
	for(size_t v = 0; v + 3 < l->index && n < max; v += 4) {
		const uint8_t* b = (const uint8_t*)l->data + v * stride;
		float u, t;
		memcpy(&u, b + off, 4);
		memcpy(&t, b + off + 4, 4);
		cells[n] = 0xFF;
		for(int c = 0; c < 14 * 14; c++) {
			float uv[4];
			if(tex_atlas_tile_uv(g_aw, g_ah, (uint8_t)c, uv) && u >= uv[0] - 0.001F
			   && u <= uv[2] + 0.001F && t >= uv[1] - 0.001F && t <= uv[3] + 0.001F) {
				cells[n] = (uint8_t)c;
				break;
			}
		}
		n++;
	}
	return n;
}

/* ---- SEASONAL-PERF-FIX (2026-11-26): one quad per face ----
 * The December RAW oak cells carry the light texels (opaque) and the atlas
 * light mask (tex_atlas_light_mask_take) marks them for the tinted draw.
 * Weak only so the RED run against the PARENT sources (no mask API) still
 * links; check "M0 API" fails there and the GREEN run requires it. */
extern uint8_t* tex_atlas_light_mask_take(size_t* width, size_t* height)
	__attribute__((weak));

/* The light layers this test puts on disk, mirrored here so every expected
 * atlas / mask / composite is computed from the inputs, never from the
 * product's output. Index 0..3 = Beta tiles 52, 53, 132, 133. */
struct lpt {
	int x, y;
	uint8_t r, g, b;
};
struct layer_pts {
	struct lpt p[16];
	size_t n;
	bool on;
};
static struct layer_pts g_layer[4];

static int layer_index(const char* rel) {
	static const char* const names[4] = {"52.png", "53.png", "132.png", "133.png"};
	for(int i = 0; i < 4; i++)
		if(!strcmp(rel, names[i]))
			return i;
	assert(false && "SETUP: unknown layer name");
	return -1;
}

/* put_layer's 5 bulbs of `seed` (the formula it has always used) */
static void seed_pts(uint32_t seed, struct layer_pts* l) {
	l->n = 5;
	for(int k = 0; k < 5; k++) {
		l->p[k].x = (int)((seed + 3u * (uint32_t)k) % 14u) + 1;
		l->p[k].y = (int)((seed * 7u + 5u * (uint32_t)k) % 14u) + 1;
		l->p[k].r = 230;
		l->p[k].g = (uint8_t)(40 + k * 30);
		l->p[k].b = 20;
	}
}

/* The lights of one atlas leaf cell: its own layer, or the fancy layer when
 * a fast layer is absent (texture_atlas.c leaf_lights_apply). NULL = none. */
static const struct layer_pts* layer_for(int layer, int fallback) {
	if(g_layer[layer].on && g_layer[layer].n)
		return &g_layer[layer];
	if(g_layer[fallback].on && g_layer[fallback].n)
		return &g_layer[fallback];
	return NULL;
}

static const struct lpt* light_at(const struct layer_pts* l, int x, int y) {
	const struct lpt* hit = NULL;
	for(size_t i = 0; l && i < l->n; i++)
		if(l->p[i].x == x && l->p[i].y == y)
			hit = &l->p[i]; /* a later bulb on the same texel wins, like a re-write */
	return hit;
}

static const struct {
	enum tex_atlas_entry e;
	int layer, fallback;
	bool raw;
} k_leaf_cells[] = {{TEXAT_LEAVES_OAK, 0, 0, false}, {TEXAT_LEAVES_BIRCH, 0, 0, false},
	{TEXAT_LEAVES_OAK_RAW, 0, 0, true}, {TEXAT_LEAVES_OAK_FAST, 1, 0, false},
	{TEXAT_LEAVES_BIRCH_FAST, 1, 0, false}, {TEXAT_LEAVES_OAK_FAST_RAW, 1, 0, true},
	{TEXAT_LEAVES_SPRUCE, 2, 2, false}, {TEXAT_LEAVES_SPRUCE_FAST, 3, 2, false}};

static void cell_origin(enum tex_atlas_entry e, size_t* x0, size_t* y0) {
	float uv[4];
	assert(tex_atlas_tile_uv(g_aw, g_ah, tex_atlas_lookup(e), uv));
	*x0 = (size_t)(uv[0] * g_aw + 0.5F);
	*y0 = (size_t)(uv[1] * g_ah + 0.5F);
}

static int clampi(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

/* Model a December atlas from the lights-off atlas `off` and g_layer:
 * every texel of a leaf cell, content AND border (a border texel repeats the
 * edge texel it clamps to, so it shows a light iff that edge texel is one),
 * becomes the light colour, opaque -- except that with `parent_holes` (the
 * PARENT's rule) a RAW oak cell gets alpha 0 there instead. `mask` (may be
 * NULL; ONE byte per atlas pixel) gets 255 at the RAW-cell light texels, 0
 * elsewhere. */
static void model_december(const uint8_t* off, uint8_t* out, uint8_t* mask,
						   bool parent_holes) {
	struct tex_atlas_grid grid;
	assert(tex_atlas_grid_init(&grid, g_aw, g_ah));
	int t = (int)grid.content_pixels, b = (int)grid.border_pixels;
	memcpy(out, off, g_aw * g_ah * 4);
	if(mask)
		memset(mask, 0, g_aw * g_ah);
	for(size_t i = 0; i < sizeof k_leaf_cells / sizeof k_leaf_cells[0]; i++) {
		const struct layer_pts* l = layer_for(k_leaf_cells[i].layer, k_leaf_cells[i].fallback);
		if(!l)
			continue;
		size_t x0, y0;
		cell_origin(k_leaf_cells[i].e, &x0, &y0);
		for(int cy = -b; cy <= t - 1 + b; cy++)
			for(int cx = -b; cx <= t - 1 + b; cx++) {
				const struct lpt* p = light_at(l, clampi(cx, 0, t - 1), clampi(cy, 0, t - 1));
				if(!p)
					continue;
				size_t o = ((size_t)((long)y0 + cy) * g_aw + (size_t)((long)x0 + cx)) * 4;
				if(k_leaf_cells[i].raw && parent_holes) {
					out[o + 3] = 0;
				} else {
					out[o + 0] = p->r;
					out[o + 1] = p->g;
					out[o + 2] = p->b;
					out[o + 3] = 255;
				}
				if(mask && k_leaf_cells[i].raw)
					mask[o / 4] = 255;
			}
	}
}

static uint8_t* g_mask; /* the mask of the last build_atlas, taken */
static size_t g_mw, g_mh;

static void take_mask(void) {
	free(g_mask);
	g_mask = NULL;
	g_mw = g_mh = 0;
	if(tex_atlas_light_mask_take)
		g_mask = tex_atlas_light_mask_take(&g_mw, &g_mh);
}

/* L1-style exactness of the atlas just built and its mask against the model:
 * every atlas byte and every mask byte. Returns the wrong-texel counts. */
static void check_atlas_and_mask(const uint8_t* off, const char* what) {
	uint8_t* exp = malloc(g_aw * g_ah * 4);
	uint8_t* expm = malloc(g_aw * g_ah);
	assert(exp && expm);
	model_december(off, exp, expm, false);
	size_t bad_atlas = 0, bad_mask = 0, lit = 0, raw_lit = 0;
	long first = -1;
	for(size_t o = 0; o < g_aw * g_ah; o++) {
		if(memcmp(exp + o * 4, off + o * 4, 4) != 0)
			lit++;
		if(expm[o])
			raw_lit++;
		if(memcmp(g_atlas + o * 4, exp + o * 4, 4) != 0) {
			bad_atlas++;
			if(first < 0)
				first = (long)o;
		}
		if(!g_mask || g_mw != g_aw || g_mh != g_ah || g_mask[o] != expm[o])
			bad_mask++;
	}
	printf("     %s: %zu texels differ from Off by the model, %zu RAW-cell light texels;"
		   " atlas wrong %zu, mask wrong %zu (mask %s %zux%zu)\n",
		   what, lit, raw_lit, bad_atlas, bad_mask, g_mask ? "present" : "ABSENT", g_mw, g_mh);
	if(first >= 0) {
		size_t o = (size_t)first;
		printf("     first wrong atlas texel (%zu,%zu): got %u,%u,%u,%u want %u,%u,%u,%u\n",
			   o % g_aw, o / g_aw, g_atlas[o * 4], g_atlas[o * 4 + 1], g_atlas[o * 4 + 2],
			   g_atlas[o * 4 + 3], exp[o * 4], exp[o * 4 + 1], exp[o * 4 + 2], exp[o * 4 + 3]);
	}
	char label[200];
	snprintf(label, sizeof label,
			 "%s: baked leaf cells hold the lights untinted, RAW oak cells the SAME light texels"
			 " opaque (no hole), nothing else moved (every atlas texel, borders included)", what);
	check(bad_atlas == 0 && lit > 0, label);
	snprintf(label, sizeof label,
			 "%s: light mask is atlas-sized, one byte per pixel, 255 exactly at the RAW-cell"
			 " light texels and their border texels, 0 at every other texel", what);
	check(g_mask && bad_mask == 0 && raw_lit > 0, label);
	free(exp);
	free(expm);
}

/* ---- C: the December composite, OLD (parent: two quads) vs NEW (one) ----
 * GX TEV colour multiply, 8-bit operands, as the hardware computes a*(1-c) +
 * b*c with a = 0: (b * (c + (c >> 7))) >> 8 (c = 255 is exactly one). The
 * second rounding variant adds the +128 bias Dolphin's TEV model applies
 * before the shift; the result must not depend on which one is right. */
static inline int tev_mul(int b, int c, int round) {
	return (b * (c + (c >> 7)) + round) >> 8;
}
#define ALPHA_PASS(a) ((a) >= 16) /* GX_GEQUAL 16 == PC discard a/255 < 0.0625 */

struct composite_stats {
	size_t texels, combos, mismatches, alpha_mismatches;
};

static void rgb5a3_q(const uint8_t* in, uint8_t* out) {
	tex_gx_rgb5a3_decode(tex_gx_rgb5a3(in), out);
}

/* Every texel (content + border) of both RAW oak cells. OLD: the parent
 * atlas (model_december with holes) drawn as the parent drew it: the BAKED
 * cell's quad first, untinted (stage 0: tex x light), then the RAW face at
 * equal depth (Z LEQUAL), tinted (stage 1: prev x CLR1), each under the
 * alpha test; the last passing fragment is the pixel. NEW: the actual atlas
 * and the actual mask, one RAW face: stage 0 tex x light, stage 1 the TEV
 * compare factor = min(255, tint + (mask > 0 ? 255 : 0)) into REG2, stage 2
 * prev x REG2. Wii: texels through the real RGB5A3 encode/decode (terrain
 * is TEX_FMT_RGBA16 on GX) and the mask through the real I8 encoder
 * (TEX_FMT_I8_PLANE in texture.c == TEX_FMT_I8 of the values as RGBA,
 * test_tex_i8_plane_equiv), all 256 CLR0 light values (a superset of every
 * colors[] LUT entry), all 256 tint values per channel, both rounding
 * variants; plus the untinted-list case (white foliage: no tint stage).
 * PC: the shader in float (fragment.shader: lit * tex, lit = v_color or,
 * where the mask texel is > 0.5, v_untinted) over the real lightmap
 * (gfx_build_lightmap), all tints. Fog and the later stages take the same
 * input in both, so they are not modelled. */
static struct composite_stats composite(const uint8_t* off, const char* what) {
	struct composite_stats st = {0, 0, 0, 0};
	uint8_t* par = malloc(g_aw * g_ah * 4);
	assert(par);
	model_december(off, par, NULL, true);
	uint8_t* i8 = NULL;
	if(g_mask && g_mw == g_aw && g_mh == g_ah) {
		/* the mask is uploaded as TEX_FMT_I8_PLANE (texture.c); that encoder's
		 * output equals TEX_FMT_I8's for the same values replicated to RGBA
		 * (test_tex_i8_plane_equiv), which this test can also build against
		 * the parent (no I8_PLANE there) for its RED run */
		uint8_t* rep = malloc(g_aw * g_ah * 4);
		assert(rep);
		for(size_t i = 0; i < g_aw * g_ah; i++)
			memset(rep + i * 4, g_mask[i], 4);
		i8 = malloc(tex_gx_bytes(TEX_FMT_I8, g_aw, g_ah));
		assert(i8 && tex_gx_encode(TEX_FMT_I8, rep, g_aw, g_ah, i8));
		free(rep);
	}
	struct tex_atlas_grid grid;
	assert(tex_atlas_grid_init(&grid, g_aw, g_ah));
	int t = (int)grid.content_pixels, b = (int)grid.border_pixels;
	float lm[2][256];
	gfx_build_lightmap(lm[0], 1.0F, 0.0F, 0.0F, light_lookup_overworld);
	gfx_build_lightmap(lm[1], 0.2F, 0.6F, 0.3F, light_lookup_overworld);
	static const struct {
		enum tex_atlas_entry raw, baked;
	} pairs[2] = {{TEXAT_LEAVES_OAK_RAW, TEXAT_LEAVES_OAK},
		{TEXAT_LEAVES_OAK_FAST_RAW, TEXAT_LEAVES_OAK_FAST}};
	int printed = 0;
	for(int pi = 0; pi < 2; pi++) {
		size_t rx, ry, bx, by;
		cell_origin(pairs[pi].raw, &rx, &ry);
		cell_origin(pairs[pi].baked, &bx, &by);
		for(int cy = -b; cy <= t - 1 + b; cy++)
			for(int cx = -b; cx <= t - 1 + b; cx++) {
				size_t ro = ((size_t)((long)ry + cy) * g_aw + (size_t)((long)rx + cx));
				size_t bo = ((size_t)((long)by + cy) * g_aw + (size_t)((long)bx + cx));
				st.texels++;
				/* mask value as each backend samples it */
				int m_wii = 0;
				if(i8) {
					size_t x = ro % g_aw, y = ro / g_aw;
					m_wii = i8[((x / 8) + (y / 4) * (g_aw / 8)) * 32 + (x % 8) + (y % 4) * 8];
				}
				bool m_pc = g_mask && g_mw == g_aw && (float)g_mask[ro] / 255.0F > 0.5F;
				for(int quant = 0; quant < 2; quant++) {
					uint8_t o_raw[4], o_bk[4], n_raw[4];
					memcpy(o_raw, par + ro * 4, 4);
					memcpy(o_bk, par + bo * 4, 4);
					memcpy(n_raw, g_atlas + ro * 4, 4);
					if(quant) {
						rgb5a3_q(par + ro * 4, o_raw);
						rgb5a3_q(par + bo * 4, o_bk);
						rgb5a3_q(g_atlas + ro * 4, n_raw);
					}
					bool o_rp = ALPHA_PASS(o_raw[3]), o_bp = ALPHA_PASS(o_bk[3]);
					bool n_p = ALPHA_PASS(n_raw[3]);
					/* the pixel exists in both or in neither (alpha test) */
					st.combos++;
					if((o_rp || o_bp) != n_p) {
						st.alpha_mismatches++;
						st.mismatches++;
						if(printed++ < 8)
							printf("     MISMATCH %s %s %s texel (%d,%d): coverage old raw a=%u baked a=%u, new a=%u\n",
								   what, pi ? "fast" : "fancy", quant ? "rgb5a3" : "rgba8", cx, cy,
								   o_raw[3], o_bk[3], n_raw[3]);
						continue;
					}
					if(!n_p)
						continue;
					/* Wii TEV, integer */
					for(int ch = 0; ch < 3; ch++)
						for(int round = 0; round <= 128; round += 128)
							for(int L = 0; L < 256; L++) {
								int o_s0r = tev_mul(o_raw[ch], L, round);
								int o_s0b = tev_mul(o_bk[ch], L, round);
								int n_s0 = tev_mul(n_raw[ch], L, round);
								/* untinted list (white foliage): stage 0 only */
								int ou = o_rp ? o_s0r : o_s0b;
								st.combos++;
								if(ou != n_s0) {
									st.mismatches++;
									if(printed++ < 8)
										printf("     MISMATCH %s %s %s untinted texel (%d,%d) ch%d L=%d round=%d: old %d new %d\n",
											   what, pi ? "fast" : "fancy", quant ? "rgb5a3" : "rgba8",
											   cx, cy, ch, L, round, ou, n_s0);
								}
								for(int tint = 0; tint < 256; tint++) {
									int old = o_rp ? tev_mul(o_s0r, tint, round) : o_s0b;
									int factor = tint + (m_wii > 0 ? 255 : 0);
									if(factor > 255)
										factor = 255;
									int nw = tev_mul(n_s0, factor, round);
									st.combos++;
									if(old != nw) {
										st.mismatches++;
										if(printed++ < 8)
											printf("     MISMATCH %s %s %s Wii texel (%d,%d) ch%d L=%d tint=%d round=%d mask=%d: old %d new %d\n",
												   what, pi ? "fast" : "fancy", quant ? "rgb5a3" : "rgba8",
												   cx, cy, ch, L, tint, round, m_wii, old, nw);
									}
								}
							}
					if(quant)
						continue; /* PC samples the RGBA8 atlas */
					/* PC shader, float: v_color = vec3(light) * a_color (a_color
					 * is constant white for the untinted 22-byte lists) */
					for(int ch = 0; ch < 3; ch++)
						for(int d = 0; d < 2; d++)
							for(int li = 0; li < 256; li++) {
								float L = lm[d][li];
								float o_rf = (float)o_raw[ch] / 255.0F, o_bf = (float)o_bk[ch] / 255.0F;
								float n_f = (float)n_raw[ch] / 255.0F;
								for(int tint = 0; tint < 256; tint++) {
									float tf = (float)tint / 255.0F;
									float vc = L * tf, vw = L * 1.0F, vu = L;
									float old = o_rp ? vc * o_rf : vw * o_bf;
									float nw = (m_pc ? vu : vc) * n_f;
									st.combos++;
									if(memcmp(&old, &nw, sizeof old) != 0) {
										st.mismatches++;
										if(printed++ < 8)
											printf("     MISMATCH %s %s PC texel (%d,%d) ch%d L=%.6f tint=%d mask=%d: old %.9g new %.9g\n",
												   what, pi ? "fast" : "fancy", cx, cy, ch, L, tint,
												   (int)m_pc, old, nw);
									}
								}
							}
				}
			}
	}
	free(i8);
	free(par);
	printf("     %s composite: %zu RAW-cell texels, %zu combinations, %zu mismatches (%zu coverage)\n",
		   what, st.texels, st.combos, st.mismatches, st.alpha_mismatches);
	return st;
}

static uint8_t* make_white_map(void) {
	uint8_t* m = mem2_alloc(256 * 256 * 4);
	assert(m);
	memset(m, 255, 256 * 256 * 4);
	return m;
}

/* a lights-only layer: opaque bulbs on leaf texels, rest clear; mirrored in
 * g_layer for the models */
static void put_layer_pts(const char* rel, const struct layer_pts* pts) {
	uint8_t layer[TILE * TILE * 4];
	memset(layer, 0, sizeof layer);
	for(size_t k = 0; k < pts->n; k++) {
		uint8_t* p = layer + (pts->p[k].y * TILE + pts->p[k].x) * 4;
		p[0] = pts->p[k].r;
		p[1] = pts->p[k].g;
		p[2] = pts->p[k].b;
		p[3] = 255;
	}
	int li = layer_index(rel);
	g_layer[li] = *pts;
	g_layer[li].on = true;
	char path[300];
	snprintf(path, sizeof path, "%s/seasonal/christmas/terrain-lights", g_fixture);
	char dir1[300];
	snprintf(dir1, sizeof dir1, "%s/seasonal", g_fixture);
#ifdef _WIN32
	_mkdir(dir1);
	snprintf(dir1, sizeof dir1, "%s/seasonal/christmas", g_fixture);
	_mkdir(dir1);
	_mkdir(path);
#else
	mkdir(dir1, 0755);
	snprintf(dir1, sizeof dir1, "%s/seasonal/christmas", g_fixture);
	mkdir(dir1, 0755);
	mkdir(path, 0755);
#endif
	snprintf(path, sizeof path, "%s/seasonal/christmas/terrain-lights/%s", g_fixture, rel);
	assert(!lodepng_encode32_file(path, layer, TILE, TILE));
}

/* 5 bulbs of `seed`, the layer every earlier round of this test used */
static void put_layer(const char* rel, uint32_t seed) {
	struct layer_pts pts;
	memset(&pts, 0, sizeof pts);
	seed_pts(seed, &pts);
	put_layer_pts(rel, &pts);
}

static void rm_layer(const char* rel) {
	char path[300];
	snprintf(path, sizeof path, "%s/seasonal/christmas/terrain-lights/%s", g_fixture, rel);
	remove(path);
	g_layer[layer_index(rel)].on = false;
}

/* A mesh of one chunk, every list's header and emitted bytes. */
static uint64_t chunk_mesh_hash(struct chunk* c) {
	uint64_t h = FNV0;
	for(int k = 0; k < CHUNK_MESH_LISTS; k++) {
		const struct displaylist* l = c->mesh + k;
		uint32_t hdr[3] = {(uint32_t)k, c->has_displist[k] ? 1u : 0u, 0};
		if(c->has_displist[k] && l->data)
			hdr[2] = (uint32_t)l->index;
		h = fnv(h, hdr, sizeof hdr);
		if(c->has_displist[k] && l->data)
			h = fnv(h, l->data, l->index * (l->tinted ? 25u : 22u));
	}
	return h;
}

/* "no lights in this cut": no mask either (and so no tint-mask draw) */
static void check_no_mask(const char* what) {
	take_mask();
	char label[160];
	snprintf(label, sizeof label, "M %s: no leaf lights -> tex_atlas_light_mask_take is NULL", what);
	check(g_mask == NULL, label);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	char path[256];
	test_fixture_dir("test_seasonal_leaf_lights", g_fixture, sizeof g_fixture);
#ifdef _WIN32
	_mkdir(g_fixture);
#else
	mkdir(g_fixture, 0755);
#endif
	build_synthetic_terrain();
	snprintf(path, sizeof path, "%s/terrain.png", g_fixture);
	assert(!lodepng_encode32_file(path, g_img, IMG, IMG));
	snprintf(path, sizeof path, "%s/config.json", g_fixture);
	FILE* cf = fopen(path, "wb");
	assert(cf);
	fputs("{}", cf);
	fclose(cf);
	assert(config_create(&gstate.config_user, path));
	assert(config_set_string(&gstate.config_user, "paths.texturepack", g_fixture));

	uint64_t atlas_off = build_atlas(615);
	clin_init();
	struct thread drain;
	thread_create(&drain, drain_entry, NULL, 64);
	blocks_init();
	world_create(&w);
	assert(chunk_mesher_init() && "SETUP: mesher worker did not start");
	biome_color_import(make_colormap(0x1234u), 256, 256, make_colormap(0x9876u),
					   256, 256);
	scene();
	block_leaves_set_fancy(false);
	struct mesh_sum fast_off = mesh_scene();
	block_leaves_set_fancy(true);
	struct mesh_sum fancy_off = mesh_scene();
	block_leaves_set_fancy(false);
	uint64_t piston_off = piston_hash(NULL);
	printf("GOLDEN atlas 0x%016llxull fast 0x%016llxull fancy 0x%016llxull piston 0x%016llxull\n",
		   (unsigned long long)atlas_off, (unsigned long long)fast_off.all,
		   (unsigned long long)fancy_off.all, (unsigned long long)piston_off);
	check(atlas_off == GOLD_ATLAS, "T1 Off atlas == parent golden");
	check(fast_off.all == GOLD_MESH_FAST, "T1 Off fast mesh == parent golden");
	check(fancy_off.all == GOLD_MESH_FANCY, "T1 Off fancy mesh == parent golden");
	check(piston_off == GOLD_PISTON, "T1 Off piston-moving leaves == parent golden");
	uint64_t lod1_off = lod1_hash();
	printf("GOLDEN lod1 0x%016llxull\n", (unsigned long long)lod1_off);
	check(lod1_off == GOLD_LOD1, "T1 Off LOD1 (render.mipmaps) == parent golden");
	check(tex_atlas_light_mask_take != NULL,
		  "M0 API: tex_atlas_light_mask_take is linked (one-quad leaf lights)");
	tex_gx_luts_init();
	(void)build_atlas(615);
	check_no_mask("Off (0615), no layers");
	off_cost();
	scene();

	/* LEAF-CAPTURE-CUT */
	/* layers on disk from here on: Off and other months must ignore them */
	put_layer("52.png", 3);
	put_layer("53.png", 8);
	put_layer("132.png", 5);
	put_layer("133.png", 11);
	for(int pass = 0; pass < 2; pass++) {
		int date = pass ? 1031 : 615;
		uint64_t a = build_atlas(date);
		block_leaves_set_fancy(false);
		struct mesh_sum f = mesh_scene();
		block_leaves_set_fancy(true);
		struct mesh_sum g = mesh_scene();
		block_leaves_set_fancy(false);
		char label[96];
		snprintf(label, sizeof label, "T1 %04d with layers on disk: atlas, meshes, piston == parent", date);
		check(a == GOLD_ATLAS && f.all == GOLD_MESH_FAST && g.all == GOLD_MESH_FANCY
				  && piston_hash(NULL) == GOLD_PISTON && !tex_atlas_leaf_lights(),
			  label);
		snprintf(label, sizeof label, "%04d with layers on disk", date);
		check_no_mask(label);
	}
	/* December without layers */
	rm_layer("52.png");
	rm_layer("53.png");
	rm_layer("132.png");
	rm_layer("133.png");
	{
		uint64_t a = build_atlas(1215);
		block_leaves_set_fancy(false);
		struct mesh_sum f = mesh_scene();
		block_leaves_set_fancy(true);
		struct mesh_sum g = mesh_scene();
		block_leaves_set_fancy(false);
		check(a == GOLD_ATLAS && f.all == GOLD_MESH_FAST && g.all == GOLD_MESH_FANCY
				  && piston_hash(NULL) == GOLD_PISTON && !tex_atlas_leaf_lights()
				  && lod1_hash() == GOLD_LOD1,
			  "T1 December, no light layers: atlas, LOD1, meshes, piston == parent");
		(void)build_atlas(1215);
		check_no_mask("December, no light layers");
	}

	/* L1: December with all four layers */
	put_layer("52.png", 3);
	put_layer("53.png", 8);
	put_layer("132.png", 5);
	put_layer("133.png", 11);
	uint8_t* off_atlas = NULL;
	{
		(void)build_atlas(615);
		off_atlas = malloc(g_aw * g_ah * 4);
		memcpy(off_atlas, g_atlas, g_aw * g_ah * 4);
	}
	(void)build_atlas(1215);
	check(tex_atlas_leaf_lights(), "L1 December + layers: the atlas carries leaf lights");
	/* SEASONAL-PERF-FIX: was "raw oak cells a hole there" (two-quad design);
	 * now the RAW cells carry the same light texels opaque, plus the mask.
	 * Checked against a model built from the lights-off atlas and the layers
	 * this test wrote: every atlas texel and every mask texel. */
	take_mask();
	check_atlas_and_mask(off_atlas, "L1");
	/* L2: meshes */
	{
		block_leaves_set_fancy(false);
		struct mesh_sum f = mesh_scene();
		block_leaves_set_fancy(true);
		struct mesh_sum g = mesh_scene();
		block_leaves_set_fancy(false);
		check(f.tinted == fast_off.tinted && g.tinted == fancy_off.tinted,
			  "L2 every tinted list byte-identical to Off (fast, fancy)");
		/* SEASONAL-PERF-FIX: was "one untinted baked quad under each raw-oak
		 * face" (two-quad design). Now no extra quad anywhere: the whole
		 * December mesh, untinted lists too, is the Off mesh byte for byte. */
		check(f.all == fast_off.all && g.all == fancy_off.all
				  && f.untinted == fast_off.untinted && g.untinted == fancy_off.untinted
				  && f.verts == fast_off.verts && g.verts == fancy_off.verts
				  && f.all == GOLD_MESH_FAST && g.all == GOLD_MESH_FANCY,
			  "L2 December mesh byte-identical to the lights-off mesh and the parent golden: no extra quad (fast, fancy)");
		printf("     fast: tinted verts %zu, untinted %zu -> %zu; fancy: tinted %zu, untinted %zu -> %zu\n",
			   fast_off.verts_tinted, fast_off.verts_untinted, f.verts_untinted,
			   fancy_off.verts_tinted, fancy_off.verts_untinted, g.verts_untinted);
		check(fast_off.verts_tinted > 0 && fancy_off.verts_tinted > 0,
			  "L2 the scene has raw-oak faces in both modes");
	}
	/* W1 (round 3): a WHITE foliage colour puts the raw-oak face in the
	 * untinted list. SEASONAL-PERF-FIX: was "the baked under-quad comes
	 * before it there"; now that list holds the 6 raw faces only (no baked
	 * quad, nothing tinted), and the chunk's mesh is byte-identical to the
	 * same chunk meshed under the lights-off atlas. */
	{
		clear_box(16, 64, 0, 31, 79, 15);
		biome_color_import(make_colormap(0x1234u), 256, 256, make_white_map(), 256, 256);
		set_blk(21, 70, 5, BLOCK_LEAVES, 0);
		for(int fancy = 0; fancy < 2; fancy++) {
			block_leaves_set_fancy(fancy != 0);
			struct chunk* c = chunk_at(1, 4, 0);
			check(tex_atlas_leaf_lights(), "W1 setup: December + layers: lights on");
			assert(mesh_chunk_and_wait(c));
			uint64_t dec_hash = chunk_mesh_hash(c);
			uint8_t raw = tex_atlas_lookup(fancy ? TEXAT_LEAVES_OAK_RAW : TEXAT_LEAVES_OAK_FAST_RAW);
			uint8_t baked = tex_atlas_lookup(fancy ? TEXAT_LEAVES_OAK : TEXAT_LEAVES_OAK_FAST);
			size_t raws = 0, bakeds = 0, others = 0, tinted_quads = 0;
			for(int k = 0; k < CHUNK_MESH_LISTS; k++) {
				if(!c->has_displist[k] || !c->mesh[k].data)
					continue;
				if(k >= CHUNK_MESH_PARTS) {
					tinted_quads += c->mesh[k].index / 4;
					continue;
				}
				uint8_t cells[64];
				size_t n = list_cells(c->mesh + k, cells, 64);
				for(size_t q = 0; q < n; q++) {
					if(cells[q] == raw)
						raws++;
					else if(cells[q] == baked)
						bakeds++;
					else
						others++;
				}
			}
			(void)build_atlas(615);
			assert(mesh_chunk_and_wait(c));
			uint64_t off_hash = chunk_mesh_hash(c);
			(void)build_atlas(1215);
			char label[160];
			snprintf(label, sizeof label,
					 "W1 white foliage (%s): 6 raw faces in the untinted list, no baked under-quad, mesh == lights-off mesh",
					 fancy ? "fancy" : "fast");
			check(raws == 6 && bakeds == 0 && others == 0 && tinted_quads == 0
					  && dec_hash == off_hash,
				  label);
		}
		block_leaves_set_fancy(false);
		biome_color_import(make_colormap(0x1234u), 256, 256, make_colormap(0x9876u), 256, 256);
		scene();
	}
	/* SAMPLER (round 4; replaces the round-3 centre-only LOD1 check). The
	 * terrain atlas is sampled NEAREST from one level when render.mipmaps is
	 * off (the default; pc/texture.c GL_NEAREST, wii/texture.c GX_NEAR) and
	 * LINEAR_MIPMAP_LINEAR / GX_LIN_MIP_LIN over LOD0..LOD1 when it is on
	 * (nearest only when magnified). SEASONAL-PERF-FIX: the mipmaps-off
	 * check was "the two passes, composited as drawn, show every light
	 * untinted at 25 positions inside its texel"; under the nearest sampler
	 * every position inside a texel samples that texel, so it is now the
	 * texel-exact composite C (OLD two-quad parent vs NEW one quad + mask,
	 * GX integer TEV and PC shader arithmetic, every RAW-cell texel). The
	 * mipmaps-on half is unchanged: filtered atlases keep normal leaves. */
	{
		check(tex_atlas_leaf_lights(), "SAMPLER setup: December + layers, mipmaps off: lights on");
		take_mask(); /* the mask of the atlas W1 rebuilt last (1215, same layers) */
		struct composite_stats cs = composite(off_atlas, "L1 layers");
		check(g_mask && cs.texels == 2 * 18 * 18 && cs.mismatches == 0,
			  "SAMPLER/C mipmaps off (nearest): December composite, one quad + mask == parent's two quads, every texel/light/tint (Wii TEV integer + RGB5A3, PC float), same alpha-test coverage");
		/* the model can fail: one light texel dropped from the mask must
		 * show as tinted where the parent drew it untinted */
		if(g_mask) {
			size_t rx, ry;
			cell_origin(TEXAT_LEAVES_OAK_RAW, &rx, &ry);
			const struct lpt* p0 = &g_layer[0].p[0];
			uint8_t* m = g_mask + ((ry + (size_t)p0->y) * g_aw + rx + (size_t)p0->x);
			uint8_t keep = m[0];
			m[0] = 0;
			struct composite_stats neg = composite(off_atlas, "negative control (one mask texel cleared)");
			m[0] = keep;
			check(keep == 255 && neg.mismatches > 0 && neg.alpha_mismatches == 0,
				  "C negative control: a light texel missing from the mask is caught by the composite");
		}

		assert(json_object_dotset_boolean(json_object(gstate.config_user.root),
										  "render.mipmaps", 1) == JSONSuccess);
		uint64_t a = build_atlas(1215);
		check_no_mask("December, mipmaps on (filtered atlas)");
		if(tex_atlas_leaf_lights()) {
			/* the contract: filtered/mipmapped December leaves have no lights
			 * (a filtered texel bleeds into its neighbours, so neither a hole
			 * nor a mask texel is exact there) */
			check(false, "SAMPLER mipmaps on: lights must stay off under filtering");
		} else {
			block_leaves_set_fancy(false);
			struct mesh_sum f = mesh_scene();
			block_leaves_set_fancy(true);
			struct mesh_sum g = mesh_scene();
			block_leaves_set_fancy(false);
			const struct tex_seasonal_stats* st = tex_seasonal_stats();
			check(a == GOLD_ATLAS && lod1_hash() == GOLD_LOD1 && f.all == GOLD_MESH_FAST
					  && g.all == GOLD_MESH_FANCY && piston_hash(NULL) == GOLD_PISTON,
				  "SAMPLER mipmaps on (linear filtering): normal leaves -- atlas, LOD1, meshes, piston == parent");
			check(st->leaf_layers == 0 && st->leaf_skipped == 1,
				  "SAMPLER mipmaps on: the light layers are not even read (counted as skipped)");
		}
		assert(json_object_dotremove(json_object(gstate.config_user.root),
									 "render.mipmaps") == JSONSuccess);
		(void)build_atlas(1215);
	}
	/* B1 (round 3): an IN-WORLD texture reload (the in-game Apply and the
	 * split pane switch hold the state, screen_texturepacks.c) never changes
	 * what the loaded meshes were built for, in either direction. */
	{
		/* lights ON (meshes have under-quads) -> reload to a load without
		 * lights: the flag stays on, the atlas has no hole */
		check(tex_atlas_leaf_lights(), "B1 setup: lights on");
		tex_atlas_leaf_lights_hold(true);
		uint64_t a = build_atlas(615);
		check(tex_atlas_leaf_lights() && a == GOLD_ATLAS,
			  "B1 on -> Off in a world: meshes keep their under-quads, the atlas has no hole");
		check_no_mask("B1 on -> Off in a world");
		(void)build_atlas(1215);
		check(tex_atlas_leaf_lights(), "B1 on -> December again in a world: still on, holes back");
		take_mask();
		check(g_mask != NULL, "M B1 on -> December again in a world: the light mask is back");
		tex_atlas_leaf_lights_hold(false);
		/* lights OFF (meshes without under-quads) -> reload to December with
		 * layers: no hole and no light until the next reload outside a world */
		a = build_atlas(615);
		check(!tex_atlas_leaf_lights() && a == GOLD_ATLAS, "B1 setup: lights off");
		block_leaves_set_fancy(false);
		struct mesh_sum before = mesh_scene();
		tex_atlas_leaf_lights_hold(true);
		a = build_atlas(1215);
		struct mesh_sum after = mesh_scene();
		check(!tex_atlas_leaf_lights() && a == GOLD_ATLAS && before.all == after.all
				  && before.all == GOLD_MESH_FAST,
			  "B1 off -> December in a world: no hole, no light, meshes unchanged");
		check_no_mask("B1 off -> December in a world");
		tex_atlas_leaf_lights_hold(false);
		(void)build_atlas(1215);
		check(tex_atlas_leaf_lights(), "B1 the next reload outside a world switches the lights on");
		take_mask();
		check(g_mask != NULL, "M B1 the next reload outside a world: the light mask is back");
	}
	/* L4: piston */
	{
		size_t q = 0;
		uint64_t h = piston_hash(&q);
		/* SEASONAL-PERF-FIX: was "metas 0 (biome column) and 3 are raw oak:
		 * +6 baked quads each"; now 6 quads per block for every meta and the
		 * moving list is the lights-off list (the parent golden) byte for byte */
		check(tex_atlas_leaf_lights() && q == 4 * 6 && h == GOLD_PISTON && h == piston_off,
			  "L4 piston-moving raw-oak leaves: no extra quad, the moving list == the lights-off list");
	}
	/* L3: only the fancy layers (Earth & Ash has no fast tile art) */
	rm_layer("53.png");
	rm_layer("133.png");
	(void)build_atlas(1215);
	{
		float uv[4];
		assert(tex_atlas_tile_uv(g_aw, g_ah, tex_atlas_lookup(TEXAT_LEAVES_SPRUCE_FAST), uv));
		size_t x0 = (size_t)(uv[0] * g_aw + 0.5F), y0 = (size_t)(uv[1] * g_ah + 0.5F);
		int x = (int)(5u % 14u) + 1, y = (int)((5u * 7u + 0u) % 14u) + 1; /* bulb 0 of seed 5 */
		const uint8_t* p = g_atlas + ((y0 + (size_t)y) * g_aw + x0 + (size_t)x) * 4;
		assert(tex_atlas_tile_uv(g_aw, g_ah, tex_atlas_lookup(TEXAT_LEAVES_OAK_FAST_RAW), uv));
		x0 = (size_t)(uv[0] * g_aw + 0.5F);
		y0 = (size_t)(uv[1] * g_ah + 0.5F);
		int ox = (int)(3u % 14u) + 1, oy = (int)((3u * 7u) % 14u) + 1; /* bulb 0 of seed 3 */
		const uint8_t* q = g_atlas + ((y0 + (size_t)oy) * g_aw + x0 + (size_t)ox) * 4;
		/* SEASONAL-PERF-FIX: was "... q[3] == 0" (a hole in the fast RAW
		 * cell); now the fast RAW cell holds the fancy layer's light opaque,
		 * and the whole atlas and mask match the model (fast cells from the
		 * fancy layers), and the composite holds there too */
		check(p[0] == 230 && p[3] == 255 && q[0] == 230 && q[1] == 40 && q[2] == 20 && q[3] == 255,
			  "L3 no fast layers: the fast cells take the fancy layers' lights");
		take_mask();
		check_atlas_and_mask(off_atlas, "L3 no fast layers");
		struct composite_stats cs = composite(off_atlas, "L3 no fast layers");
		check(g_mask && cs.mismatches == 0,
			  "L3/C no fast layers: December composite one quad + mask == parent's two quads");
	}
	/* E (SEASONAL-PERF-FIX): lights on the cell EDGES and corners, so the
	 * border texels (the clamped copies the atlas packer writes around every
	 * cell) carry the light and the mask too; fancy and fast layers */
	{
		static const int e52[][2] = {{0, 0}, {15, 0}, {0, 15}, {15, 15}, {7, 0}, {0, 9}, {15, 4}, {6, 15}, {8, 8}};
		static const int e53[][2] = {{0, 0}, {15, 15}, {3, 0}, {15, 11}, {0, 5}, {12, 15}};
		struct layer_pts a, b;
		memset(&a, 0, sizeof a);
		memset(&b, 0, sizeof b);
		for(size_t k = 0; k < sizeof e52 / sizeof e52[0]; k++)
			a.p[a.n++] = (struct lpt) {e52[k][0], e52[k][1], (uint8_t)(200 + k), (uint8_t)(10 + 20 * k), 240};
		for(size_t k = 0; k < sizeof e53 / sizeof e53[0]; k++)
			b.p[b.n++] = (struct lpt) {e53[k][0], e53[k][1], 250, (uint8_t)(220 - 30 * k), (uint8_t)(5 + k)};
		put_layer_pts("52.png", &a);
		put_layer_pts("53.png", &b);
		(void)build_atlas(1215);
		check(tex_atlas_leaf_lights(), "E setup: December + edge lights: lights on");
		take_mask();
		check_atlas_and_mask(off_atlas, "E edge lights");
		struct composite_stats cs = composite(off_atlas, "E edge lights");
		check(g_mask && cs.mismatches == 0,
			  "E/C edge + corner lights: December composite one quad + mask == parent's two quads (borders included)");
		rm_layer("53.png");
		put_layer("52.png", 3); /* back to the layers MEASURE expects */
	}
	/* MEASURE: an oak forest, Off vs December with lights */
	{
		clear_box(0, 64, 0, 31, 79, 15);
		uint8_t gi[CHUNK_SIZE * CHUNK_SIZE], gj[CHUNK_SIZE * CHUNK_SIZE];
		memset(gi, 77, sizeof gi);
		memset(gj, 140, sizeof gj);
		world_set_section_tint(&w, 0, 0, gi, gj);
		for(int z = 1; z < 15; z += 5)
			for(int x = 1; x < 31; x += 5)
				for(int dy = 0; dy < 4; dy++)
					for(int dz = -2; dz <= 2; dz++)
						for(int dx = -2; dx <= 2; dx++)
							if(x + dx >= 0 && x + dx < 32 && z + dz >= 0 && z + dz < 16
							   && abs(dx) + abs(dz) + dy < 5)
								set_blk(x + dx, 70 + dy, z + dz, BLOCK_LEAVES, 0);
		put_layer("53.png", 8);
		put_layer("133.png", 11);
		for(int fancy = 0; fancy < 2; fancy++) {
			block_leaves_set_fancy(fancy != 0);
			size_t v[2] = {0, 0}, b[2] = {0, 0};
			double ms[2] = {0, 0};
			for(int dec = 0; dec < 2; dec++) {
				(void)build_atlas(dec ? 1215 : 615);
				for(int rep = 0; rep < 10; rep++)
					for(int cx = 0; cx < 2; cx++) {
						struct chunk* c = chunk_at(cx, 4, 0);
						assert(mesh_chunk_and_wait(c));
						float last = 0;
						chunk_mesher_build_ms(&last, NULL);
						ms[dec] += last / 20.0;
						if(rep == 0)
							for(int k = 0; k < CHUNK_MESH_LISTS; k++)
								if(c->has_displist[k] && c->mesh[k].data) {
									v[dec] += c->mesh[k].index;
									b[dec] += c->mesh[k].length;
								}
					}
			}
			printf("MEASURE oak-forest %s: verts %zu -> %zu (%+.1f%%), pc_bytes %zu -> %zu, build %.3f -> %.3f ms/chunk\n",
				   fancy ? "fancy" : "fast", v[0], v[1], 100.0 * ((double)v[1] / (double)v[0] - 1.0),
				   b[0], b[1], ms[0], ms[1]);
		}
		block_leaves_set_fancy(false);
	}
	free(off_atlas);
	free(g_mask);
	g_mask = NULL;
	/* LEAF-CAPTURE-END */

	chunk_mesher_shutdown();
	g_drain_run = 0;
	thread_join(&drain);
	free(g_atlas);
	test_fixture_dir_cleanup(g_fixture);
	if(failures) {
		printf("test_seasonal_leaf_lights: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_seasonal_leaf_lights");
	return 0;
}
