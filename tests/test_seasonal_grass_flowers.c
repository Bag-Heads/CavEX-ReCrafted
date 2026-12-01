/*
	EASTER-TEXTURES: the grass-top flower layer and the Easter blossom layer
	(0.1.2 approved addition, cosmetic only; docs/seasonal_looks.md). Part
	A's untinted light mechanism (test_seasonal_leaf_lights) extended to the
	grass top (Beta terrain tile 0) and to the Easter folder, through the
	production atlas (tex_atlas_block -> the seasonal pass), the real chunk
	mesher and the piston-moving renderer. Same rig as the leaf test (its TU
	is included with its main renamed).

	  G0 IDENTITY (T1): with Easter layers on disk, Off, June, Easter - 8,
	     Easter + 8 and every Holy Week day give an atlas, meshes (fast and
	     fancy) and a piston-moving grass emission byte-identical to the
	     no-layer reference, which itself equals the PARENT goldens: the leaf
	     test's for the leaf scene, and GOLD_GRASS_MESH / GOLD_PISTON_GRASS
	     (test_seasonal_grass_parent on the parent render sources) for the
	     grass scene.
	  G1 Easter Sunday + terrain-lights/0.png: the baked grass-top cell
	     (TEXAT_GRASS_TOP_ITEM, the item/icon cell) holds each flower
	     untinted, the RAW grass-top cell (TEXAT_GRASS_TOP, x biome colour)
	     has a cut-out hole there; every other atlas texel unchanged.
	  G2 mesh: every TINTED list byte-identical to the reference; the
	     untinted lists gain exactly one quad per visible grass top (and none
	     for a covered top, a grass side or bottom, dirt or stone).
	  G3 Easter blossom: easter/terrain-lights/52.png lights the leaves the
	     December way (tex_atlas_leaf_lights).
	  G4 render.mipmaps (filtered atlas): no flowers, no blossom; the atlas
	     equals the reference (part A's scope cut).
	  G5 piston-moving grass: one baked top quad under the raw top, first.
	  G6 an in-world reload holds the flower state the meshes were built for.
	  MEASURE: verts / bytes / build ms of a grass field, Off vs Easter.
*/
#define main leaf_lights_suite_main
#include "test_seasonal_leaf_lights.c"
#include "game/seasonal.h"
#include "graphics/render_item.h"
#include "particle.h"
#include "support/seasonal_grass_scene.h"
#undef main

/* PARENT goldens (Astra r1): this file's grass scene, Off, digested by
 * tests/test_seasonal_grass_parent.c built on the PARENT render sources
 * (clone easterparentclone at e9394cdc3, the render sources of 8dc288f80;
 * merge/EASTER-grass-parent-golden.txt). Never recaptured from this tip. */
#define GOLD_GRASS_MESH 0xe3a95251efe79cabull
#define GOLD_PISTON_GRASS 0x093b5385aa884ea9ull

/* SEASONAL-ALWAYS-ON: a complete date on the clock seam (G0). */
static struct tm s_gf_tm;
static time_t gf_clock(void) {
	return (time_t)1;
}
static struct tm* gf_localtime(const time_t* t) {
	(void)t;
	return &s_gf_tm;
}
static void gf_clock_set(int y, int m, int d) {
	memset(&s_gf_tm, 0, sizeof s_gf_tm);
	s_gf_tm.tm_year = y - 1900;
	s_gf_tm.tm_mon = m - 1;
	s_gf_tm.tm_mday = d;
	s_gf_tm.tm_hour = 12;
	seasonal_test_set_clock(gf_clock);
	seasonal_test_set_localtime(gf_localtime);
}
static void gf_clock_clear(void) {
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
}

static void put_easter_layer(const char* rel, int n, uint32_t seed) {
	uint8_t layer[TILE * TILE * 4];
	memset(layer, 0, sizeof layer);
	for(int k = 0; k < n; k++) {
		int x = (int)((seed + 5u * (uint32_t)k) % 14u) + 1,
			y = (int)((seed * 3u + 7u * (uint32_t)k) % 14u) + 1;
		uint8_t* p = layer + (y * TILE + x) * 4;
		p[0] = 250;
		p[1] = (uint8_t)(200 - k * 20);
		p[2] = (uint8_t)(60 + k * 25);
		p[3] = 255;
	}
	char path[300];
	const char* parts[] = {"seasonal", "seasonal/easter", "seasonal/easter/terrain-lights"};
	for(int k = 0; k < 3; k++) {
		snprintf(path, sizeof path, "%s/%s", g_fixture, parts[k]);
#ifdef _WIN32
		_mkdir(path);
#else
		mkdir(path, 0755);
#endif
	}
	snprintf(path, sizeof path, "%s/seasonal/easter/terrain-lights/%s", g_fixture, rel);
	assert(!lodepng_encode32_file(path, layer, TILE, TILE));
}
static void rm_easter_layer(const char* rel) {
	char path[300];
	snprintf(path, sizeof path, "%s/seasonal/easter/terrain-lights/%s", g_fixture, rel);
	remove(path);
}


/* (atlas, fast leaf mesh, fancy leaf mesh, grass mesh, piston leaves,
 * piston grass) under a date */
struct look {
	uint64_t atlas;
	struct mesh_sum leaf_fast, leaf_fancy, grass;
	uint64_t piston_leaf, piston_grass;
	size_t piston_grass_quads;
};
static struct look look_at(int mmdd) {
	struct look l;
	l.atlas = build_atlas(mmdd);
	scene();
	block_leaves_set_fancy(false);
	l.leaf_fast = mesh_scene();
	block_leaves_set_fancy(true);
	l.leaf_fancy = mesh_scene();
	block_leaves_set_fancy(false);
	l.piston_leaf = piston_hash(NULL);
	grass_scene();
	l.grass = mesh_scene();
	l.piston_grass = piston_grass(&l.piston_grass_quads);
	return l;
}
static bool same_look(const struct look* a, const struct look* b) {
	return a->atlas == b->atlas && a->leaf_fast.all == b->leaf_fast.all
		&& a->leaf_fancy.all == b->leaf_fancy.all && a->grass.all == b->grass.all
		&& a->piston_leaf == b->piston_leaf && a->piston_grass == b->piston_grass;
}

/* the atlas texel of cell `e` at content (u, v) */
static const uint8_t* cell_px(enum tex_atlas_entry e, int u, int v) {
	struct tex_atlas_grid g;
	assert(tex_atlas_grid_init(&g, g_aw, g_ah));
	uint8_t cell = tex_atlas_lookup(e);
	size_t x0 = g.origin_x + g.border_pixels + TEXTURE_X(cell) * g.cell_pitch;
	size_t y0 = g.origin_y + g.border_pixels + TEXTURE_Y(cell) * g.cell_pitch;
	return g_atlas + ((y0 + (size_t)v) * g_aw + x0 + (size_t)u) * 4;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	grass_rig_open("test_seasonal_grass_flowers");

	/* the reference: no layer on disk, Off */
	struct look ref = look_at(615);
	check(ref.atlas == GOLD_ATLAS && ref.leaf_fast.all == GOLD_MESH_FAST
			  && ref.leaf_fancy.all == GOLD_MESH_FANCY && ref.piston_leaf == GOLD_PISTON,
		  "G0 reference (no layers, Off) == the leaf test's parent goldens");
	check(ref.grass.verts > 0 && ref.piston_grass_quads > 0, "G0 the grass scene meshes");
	check(ref.grass.all == GOLD_GRASS_MESH && ref.piston_grass == GOLD_PISTON_GRASS,
		  "G0 reference grass mesh + piston-moving grass == the PARENT goldens");
	printf("GRASS reference: verts %zu (tinted %zu), piston grass quads %zu, grass mesh 0x%016llx\n",
		   ref.grass.verts, ref.grass.verts_tinted, ref.piston_grass_quads,
		   (unsigned long long)ref.grass.all);

	/* layers on disk from here on (Easter 2026 = Apr 5; force uses the
	 * clock's year, so the window is computed for the current year: these
	 * dates are checked against seasonal_snapshot below) */
	put_easter_layer("0.png", 6, 4);
	put_easter_layer("52.png", 5, 9);
	int y = 0;
	{
		assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", 615));
		tex_seasonal_refresh();
		y = seasonal_snapshot()->year;
	}
	int em = 0, ed = 0;
	assert(y && seasonal_easter_date(y, &em, &ed));
	/* MMDD of Easter + off for this clock year */
	int out_dates[3], hw_dates[5], easter_mmdd;
	{
		int32_t e0 = seasonal_civil_days(y, em, ed);
		int offs[3] = {-8, 8, 0};
		for(int k = 0; k < 3; k++) {
			int32_t d = e0 + offs[k];
			/* walk back to m/d: cheap search inside Mar..May */
			for(int m = 3; m <= 5; m++)
				for(int dd = 1; dd <= 31; dd++)
					if(seasonal_civil_valid(y, m, dd) && seasonal_civil_days(y, m, dd) == d) {
						if(k < 2)
							out_dates[k] = m * 100 + dd;
						else
							easter_mmdd = m * 100 + dd;
					}
		}
		static const int hw_off[5] = {-7, -5, -3, -2, -1};
		for(int k = 0; k < 5; k++) {
			int32_t d = e0 + hw_off[k];
			for(int m = 3; m <= 4; m++)
				for(int dd = 1; dd <= 31; dd++)
					if(seasonal_civil_valid(y, m, dd) && seasonal_civil_days(y, m, dd) == d)
						hw_dates[k] = m * 100 + dd;
		}
	}
	int same_dates[] = {615, out_dates[0], out_dates[1], hw_dates[0], hw_dates[1],
						hw_dates[2], hw_dates[3], hw_dates[4], 1215, 1031};
	for(size_t k = 0; k < sizeof same_dates / sizeof same_dates[0]; k++) {
		struct look l = look_at(same_dates[k]);
		char label[120];
		snprintf(label, sizeof label,
				 "G0 %04d (season %d) with Easter layers on disk: atlas, meshes, piston == reference",
				 same_dates[k], (int)seasonal_current());
		check(same_look(&l, &ref) && !tex_atlas_grass_lights() && !tex_atlas_leaf_lights(),
			  label);
	}
	/* SEASONAL-ALWAYS-ON: no Off switch any more; an out-of-season forced
	 * date (0615) over an Easter Sunday CLOCK is the normal look. */
	gf_clock_set(y, easter_mmdd / 100, easter_mmdd % 100);
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", 615));
	{
		tex_seasonal_refresh();
		gf_clock_clear();
		free(g_atlas);
		g_atlas = tex_atlas_block("terrain.png", &g_aw, &g_ah);
		uint8_t tables[2 * TEXAT_MAX];
		tex_atlas_tables_export(tables, tables + TEXAT_MAX);
		uint64_t h = fnv(fnv(FNV0, g_atlas, g_aw * g_ah * 4), tables, sizeof tables);
		check(h == ref.atlas && !tex_atlas_grass_lights(),
			  "G0 forced 0615 over an Easter Sunday clock: atlas == reference");
	}

	/* G1 + G2 + G3: Easter Sunday */
	uint8_t* ref_atlas = NULL;
	{
		(void)build_atlas(615);
		ref_atlas = malloc(g_aw * g_ah * 4);
		memcpy(ref_atlas, g_atlas, g_aw * g_ah * 4);
	}
	struct look e = look_at(easter_mmdd);
	check(seasonal_current() == SEASON_EASTER, "G1 setup: Easter Sunday is the Easter season");
	check(tex_atlas_grass_lights(), "G1 Easter + layer 0: the atlas carries grass flowers");
	check(tex_atlas_leaf_lights(), "G3 Easter + layer 52: the atlas carries the blossom");
	{
		/* the flowers, by the layer's own recipe */
		size_t wrong = 0, flowers = 0;
		for(int k = 0; k < 6; k++) {
			int fx = (int)((4u + 5u * (uint32_t)k) % 14u) + 1,
				fy = (int)((4u * 3u + 7u * (uint32_t)k) % 14u) + 1;
			const uint8_t* baked = cell_px(TEXAT_GRASS_TOP_ITEM, fx, fy);
			const uint8_t* raw = cell_px(TEXAT_GRASS_TOP, fx, fy);
			flowers++;
			wrong += !(baked[0] == 250 && baked[1] == (uint8_t)(200 - k * 20)
					   && baked[2] == (uint8_t)(60 + k * 25) && baked[3] == 255);
			wrong += raw[3] != 0;
		}
		size_t changed = 0;
		for(size_t i = 0; i < g_aw * g_ah * 4; i++)
			changed += g_atlas[i] != ref_atlas[i];
		char label[120];
		snprintf(label, sizeof label,
				 "G1 %zu flowers: baked cell untinted flower, raw cell a hole (%zu wrong)",
				 flowers, wrong);
		check(wrong == 0, label);
		/* 6 flowers x 2 cells + 5 blossoms x (oak, birch, raw oak, + fast
		 * fallbacks 3) = 12 + 30 texels, plus their clamped border texels
		 * when a light sits on an edge (none here: 1..14). Each changed texel
		 * changes 1..4 bytes. */
		snprintf(label, sizeof label, "G1 nothing else in the atlas changed (%zu bytes)", changed);
		check(changed > 0 && changed <= (12 + 30) * 4, label);
	}
	{
		char label[160];
		snprintf(label, sizeof label,
				 "G2 tinted lists unchanged; untinted +%u quads (one per open grass top): %zu -> %zu",
				 s_open_tops, ref.grass.verts_untinted, e.grass.verts_untinted);
		check(e.grass.tinted == ref.grass.tinted
				  && e.grass.verts_untinted == ref.grass.verts_untinted + 4u * s_open_tops,
			  label);
		snprintf(label, sizeof label, "G5 piston-moving grass: +1 quad under the raw top (%zu -> %zu)",
				 ref.piston_grass_quads, e.piston_grass_quads);
		check(e.piston_grass_quads == ref.piston_grass_quads + 1, label);
	}

	/* G4: render.mipmaps filters the atlas -> no flowers, no blossom */
	{
		assert(json_object_dotset_boolean(json_object(gstate.config_user.root),
										  "render.mipmaps", 1) == JSONSuccess);
		uint64_t a = build_atlas(easter_mmdd);
		uint64_t a_ref;
		a_ref = build_atlas(615);
		(void)a_ref;
		check(a == a_ref && !tex_atlas_grass_lights() && !tex_atlas_leaf_lights(),
			  "G4 render.mipmaps: Easter atlas == Off atlas, no flowers, no blossom");
		assert(json_object_dotremove(json_object(gstate.config_user.root),
									 "render.mipmaps") == JSONSuccess);
	}

	/* G6: an in-world reload keeps the meshes' flower state */
	{
		(void)build_atlas(easter_mmdd);
		check(tex_atlas_grass_lights(), "G6 setup: flowers on");
		tex_atlas_leaf_lights_hold(true);
		(void)build_atlas(615);
		check(tex_atlas_grass_lights(), "G6 in-world reload to Off: flower state held");
		tex_atlas_leaf_lights_hold(false);
		(void)build_atlas(615);
		check(!tex_atlas_grass_lights(), "G6 the next load outside a world: flowers off");
	}

	/* P (lead 2026-11-24: holes anywhere are a bug): every place that samples
	 * a block cell OUTSIDE the two-quad mesher/piston paths -- break and hit
	 * particles, the falling block, the held / inventory / dropped item --
	 * must never sample a holed cell while the lights or flowers are on; it
	 * samples the composited (baked) cell instead. Off: identity. */
	{
		const enum tex_atlas_entry holed[3] = {TEXAT_GRASS_TOP, TEXAT_LEAVES_OAK_RAW,
											   TEXAT_LEAVES_OAK_FAST_RAW};
		const enum tex_atlas_entry baked[3] = {TEXAT_GRASS_TOP_ITEM, TEXAT_LEAVES_OAK,
											   TEXAT_LEAVES_OAK_FAST};
		for(int on = 0; on < 2; on++) {
			(void)build_atlas(on ? easter_mmdd : 615);
			check(tex_atlas_grass_lights() == (on != 0) && tex_atlas_leaf_lights() == (on != 0),
				  on ? "P setup: Easter, flowers + blossom on" : "P setup: Off");
			bool ok = true;
			for(int k = 0; k < 3; k++) {
				uint8_t want = tex_atlas_lookup(on ? baked[k] : holed[k]);
				ok = ok && tex_atlas_unholed(tex_atlas_lookup(holed[k])) == want;
			}
			for(int c = 0; c < 256; c++) {
				bool is_holed = false;
				for(int k = 0; k < 3; k++)
					is_holed = is_holed || c == tex_atlas_lookup(holed[k]);
				if(!is_holed)
					ok = ok && tex_atlas_unholed((uint8_t)c) == c;
			}
			check(ok, on ? "P1 Easter: holed cells -> their composited cells, all others unchanged"
						 : "P1 Off: tex_atlas_unholed is the identity");
			/* particles: every block, every side, never a holed cell while on */
			struct block_data nb[6];
			memset(nb, 0, sizeof nb);
			size_t holed_hits = 0, grass_top_item = 0;
			for(int id = 1; id < 256; id++) {
				if(!blocks[id])
					continue;
				for(int meta = 0; meta < 4; meta++) {
					struct block_data bd = {.type = (uint8_t)id, .metadata = (uint8_t)meta,
											.sky_light = 15};
					struct block_info info = {.block = &bd, .neighbours = nb,
											  .x = 0, .y = 0, .z = 0};
					for(int s = 0; s < SIDE_MAX; s++) {
						uint8_t t = particle_block_texture(&info, (enum side)s);
						for(int k = 0; k < 3; k++)
							holed_hits += on && t == tex_atlas_lookup(holed[k]);
						grass_top_item += id == BLOCK_GRASS && s == SIDE_TOP
							&& t == tex_atlas_lookup(TEXAT_GRASS_TOP_ITEM);
					}
				}
			}
			char label[140];
			snprintf(label, sizeof label, "P2 %s: break/hit particles sample %zu holed cells; grass top -> %s",
					 on ? "Easter" : "Off", holed_hits,
					 grass_top_item ? "baked flower cell" : "its normal cell");
			check(holed_hits == 0 && (grass_top_item > 0) == (on != 0), label);
			/* the falling block (leaves 52/53 are raw cells there) */
			struct render_item_falling_shape fs;
			bool fhole = false;
			for(int fancy = 0; fancy < 2; fancy++) {
				block_leaves_set_fancy(fancy != 0);
				if(render_item_falling_shape(BLOCK_LEAVES, &fs))
					for(int f = 0; f < 6; f++)
						for(int k = 0; k < 3; k++)
							fhole = fhole || (on && fs.cell[f] == tex_atlas_lookup(holed[k]));
			}
			block_leaves_set_fancy(false);
			snprintf(label, sizeof label, "P3 %s: a falling leaf block samples no holed cell", on ? "Easter" : "Off");
			check(!fhole, label);
		}
		/* the item paths (held, inventory, dropped) use the block's own
		 * getTextureIndex (leaves: the baked cells) and the grass item cells
		 * (TEXAT_GRASS_*_ITEM): no holed cell by construction -- pinned here */
		(void)build_atlas(easter_mmdd);
		struct block_data bd = {.type = BLOCK_LEAVES, .metadata = 0, .sky_light = 15};
		struct block_info info = {.block = &bd};
		bool item_ok = true;
		for(int fancy = 0; fancy < 2; fancy++) {
			block_leaves_set_fancy(fancy != 0);
			for(int s = 0; s < SIDE_MAX; s++) {
				uint8_t t = blocks[BLOCK_LEAVES]->getTextureIndex(&info, (enum side)s);
				item_ok = item_ok && t != tex_atlas_lookup(TEXAT_LEAVES_OAK_RAW)
					&& t != tex_atlas_lookup(TEXAT_LEAVES_OAK_FAST_RAW);
			}
		}
		block_leaves_set_fancy(false);
		check(item_ok, "P4 leaf items (held, inventory, dropped) sample the baked cells, never the holed raw ones");
	}

	/* MEASURE: a 2x16x16 grass field */
	{
		clear_box(0, 64, 0, 31, 79, 15);
		for(int x = 0; x < 32; x++)
			for(int z = 0; z < 16; z++)
				set_blk(x, 66, z, BLOCK_GRASS, 0);
		size_t v[2] = {0, 0}, b[2] = {0, 0};
		double ms[2] = {0, 0};
		for(int on = 0; on < 2; on++) {
			(void)build_atlas(on ? easter_mmdd : 615);
			for(int rep = 0; rep < 10; rep++)
				for(int cx = 0; cx < 2; cx++) {
					struct chunk* c = chunk_at(cx, 4, 0);
					assert(mesh_chunk_and_wait(c));
					float last = 0;
					chunk_mesher_build_ms(&last, NULL);
					ms[on] += last / 20.0;
					if(rep == 0)
						for(int k = 0; k < CHUNK_MESH_LISTS; k++)
							if(c->has_displist[k] && c->mesh[k].data) {
								v[on] += c->mesh[k].index;
								b[on] += c->mesh[k].length;
							}
				}
		}
		printf("MEASURE grass-field: verts %zu -> %zu (%+.1f%%), pc_bytes %zu -> %zu, build %.3f -> %.3f ms/chunk\n",
			   v[0], v[1], 100.0 * ((double)v[1] / (double)v[0] - 1.0), b[0], b[1], ms[0], ms[1]);
	}

	rm_easter_layer("0.png");
	rm_easter_layer("52.png");
	free(ref_atlas);
	grass_rig_close();
	(void)leaf_lights_suite_main;
	if(failures) {
		printf("test_seasonal_grass_flowers: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_seasonal_grass_flowers");
	return 0;
}
