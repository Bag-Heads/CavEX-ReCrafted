/*
	C41 FALLTEX: a falling block draws exactly as Beta 1.7.3 draws it.

	RenderFallingSand.doRenderFallingSand (RenderFallingSand.java:22-34)
	calls RenderBlocks.renderBlockFallingSand (RenderBlocks.java:1793-1845):
	six faces, side 0 bottom, 1 top, 2 -z (renderEastFace), 3 +z
	(renderWestFace), 4 -x (renderNorthFace), 5 +x (renderSouthFace), each
	with block.getBlockTextureFromSide(side) and no colorMultiplier, at the
	block's bounds (the face renderers place and crop by minX..maxZ,
	RenderBlocks.java:2846-3430). Block.getBlockTextureFromSide returns
	blockIndexInTexture (Block.java:201-203); a class that only overrides
	getBlockTextureFromSideAndMetadata (grass, log, leaves, cloth, bed,
	farmland, piston) therefore falls with its base index on every face.

	PART 1 (table): for all 57 Beta ids a FallingSand entity can carry
	(entity_archive.c beta_default_place_block) the six cells and bounds of
	render_item_falling_shape -- the data render_item_falling_block draws --
	equal the Beta values below. Terrain cells are decoded from a synthetic
	terrain.png whose every texel encodes its own tile, so a cell from the
	wrong tile or a colour-baked (tinted) cell fails. texture_anim cells
	(fluids, ice, portal) are the cells CaveWii's own world render uses for
	that Beta index.
	PART 2 (geometry, r2 / review R36): every corner of every face of
	render_block_bounded_tex, full and cropped, lies on the bounds and
	samples the texel Beta's RenderBlocks face renderer gives that corner
	(beta_uv, line-cited), so orientation and crop are Beta's. With full
	bounds every face equals render_block_full_tex (the world cube) byte for
	byte.
	PART 3 (C58 WORLD-BOTTOM-MIRROR): the world cube itself -- render_block_full,
	the renderBlock the chunk mesher calls for a full block, and
	render_block_full_tex -- samples Beta's texel at every corner of all six
	faces (beta_uv with full bounds). Before C58 its bottom ran v along -z
	(v = 16 - 16z), mirrored against renderBottomFace's v = 16z; the synthetic
	terrain.png gives every texel of a tile its own value, so that mirror is a
	visibly different (asymmetric) image, and the check is on the emitted
	texcoords themselves.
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
#include "config.h"
#include "game/game_state.h"
#include "graphics/render_block.h"
#include "graphics/render_item.h"
#include "graphics/texture_atlas.h"
#include "lodepng/lodepng.h"
#include "platform/displaylist.h"
#include "support/test_fixture_dir.h"

#define IMG 256
#define TILE 16

static uint8_t g_img[IMG * IMG * 4];

static uint8_t synth_b(int tx, int ty, int u, int v) {
	return (uint8_t)((tx * 37 + ty * 11 + u * 3 + v * 5) & 0xFF);
}

static void build_synthetic_terrain(void) {
	for(int y = 0; y < IMG; y++)
		for(int x = 0; x < IMG; x++) {
			int tx = x / TILE, ty = y / TILE, u = x % TILE, v = y % TILE;
			uint8_t* p = g_img + (y * IMG + x) * 4;
			p[0] = (uint8_t)(tx * 16 + u);
			p[1] = (uint8_t)(ty * 16 + v);
			p[2] = synth_b(tx, ty, u, v);
			p[3] = ((u + v + tx) % 7 == 0) ? 0 : 255;
		}
}

/* Beta terrain index the atlas cell was copied from, or -1 (blank,
 * composited or colour-baked cell). */
static int cell_source(const uint8_t* atlas, size_t aw, size_t ah,
					   uint8_t cell) {
	float uv[4];
	if(!tex_atlas_tile_uv(aw, ah, cell, uv))
		return -1;
	size_t x0 = (size_t)(uv[0] * aw + 0.5F);
	size_t y0 = (size_t)(uv[1] * ah + 0.5F);
	for(int v = 0; v < 2; v++)
		for(int u = 0; u < 2; u++) {
			const uint8_t* p = atlas + ((y0 + v) * aw + x0 + u) * 4;
			int tx = p[0] / 16, ty = p[1] / 16;
			if(p[0] % 16 != u || p[1] % 16 != v || p[3] != 255
			   || (u + v + tx) % 7 == 0)
				continue;
			if(p[2] != synth_b(tx, ty, u, v))
				return -1; /* tinted */
			return ty * 16 + tx;
		}
	return -1;
}

/* ---- the Beta table (McBetaCpp/srcorigjava) ----------------------------- */

#define ALL6(t) {t, t, t, t, t, t}
#define FULL {0, 0, 0}, {16, 16, 16}

struct beta_fall {
	uint8_t id;
	int tex[6]; /* Beta getBlockTextureFromSide(0..5); -1 = leaves */
	uint8_t min[3], max[3];
	const char* cite;
};

static const struct beta_fall k_beta[] = {
	{1, ALL6(1), FULL, "BlockStone(1,1)"},
	{2, ALL6(3), FULL, "BlockGrass.java:19 blockIndexInTexture=3"},
	{3, ALL6(2), FULL, "BlockDirt(3,2)"},
	{4, ALL6(16), FULL, "Block(4,16)"},
	{5, ALL6(4), FULL, "Block(5,4)"},
	{7, ALL6(17), FULL, "Block(7,17)"},
	{8, {205, 205, 206, 206, 206, 206}, FULL, "BlockFluid.java:18,40-48"},
	{9, {205, 205, 206, 206, 206, 206}, FULL, "BlockFluid.java:18,40-48"},
	{10, {237, 237, 238, 238, 238, 238}, FULL, "BlockFluid.java:18,40-48"},
	{11, {237, 237, 238, 238, 238, 238}, FULL, "BlockFluid.java:18,40-48"},
	{12, ALL6(18), FULL, "BlockSand(12,18)"},
	{13, ALL6(19), FULL, "BlockGravel(13,19)"},
	{14, ALL6(32), FULL, "BlockOre(14,32)"},
	{15, ALL6(33), FULL, "BlockOre(15,33)"},
	{16, ALL6(34), FULL, "BlockOre(16,34)"},
	{17, ALL6(20), FULL, "BlockLog.java:19 blockIndexInTexture=20"},
	{18, ALL6(-1), FULL, "BlockLeaves.java:237-240 52 fancy / 53 fast"},
	{19, ALL6(48), FULL, "BlockSponge.java:17"},
	{20, ALL6(49), FULL, "BlockGlass(20,49)"},
	{21, ALL6(160), FULL, "BlockOre(21,160)"},
	{22, ALL6(144), FULL, "Block(22,144)"},
	{23, {62, 62, 45, 46, 45, 45}, FULL, "BlockDispenser.java:23,92-108"},
	{24, {208, 176, 192, 192, 192, 192}, FULL, "BlockSandStone.java:16-30"},
	{25, ALL6(74), FULL, "BlockNote.java:17-23"},
	{26, ALL6(134), {0, 0, 0}, {16, 9, 16}, "BlockBed.java:19-20,189-191"},
	{29, ALL6(106), FULL, "BlockPistonBase(29,106) no side override"},
	{30, ALL6(11), FULL, "BlockWeb(30,11)"},
	{33, ALL6(107), FULL, "BlockPistonBase(33,107) no side override"},
	{35, ALL6(64), FULL, "BlockCloth.java:16 super(35,64)"},
	{41, ALL6(23), FULL, "BlockOreStorage.java:17-23"},
	{42, ALL6(22), FULL, "BlockOreStorage.java:17-23"},
	{43, {6, 6, 5, 5, 5, 5}, FULL, "BlockStep.java:26-49"},
	{44, {6, 6, 5, 5, 5, 5}, {0, 0, 0}, {16, 8, 16}, "BlockStep.java:19-22"},
	{45, ALL6(7), FULL, "Block(45,7)"},
	{46, {10, 9, 8, 8, 8, 8}, FULL, "BlockTNT.java:21-33"},
	{47, {4, 4, 35, 35, 35, 35}, FULL, "BlockBookshelf.java:20-29"},
	{48, ALL6(36), FULL, "Block(48,36)"},
	{49, ALL6(37), FULL, "BlockObsidian(49,37)"},
	{52, ALL6(65), FULL, "BlockMobSpawner(52,65)"},
	{56, ALL6(50), FULL, "BlockOre(56,50)"},
	{57, ALL6(24), FULL, "BlockOreStorage(57,24)"},
	{58, {4, 43, 60, 59, 60, 59}, FULL, "BlockWorkbench.java:17,20-37"},
	{60, ALL6(87), {0, 0, 0}, {16, 15, 16}, "BlockFarmland.java:19-21"},
	{61, {62, 62, 45, 44, 45, 45}, FULL, "BlockFurnace.java:23,125-141"},
	{62, {62, 62, 45, 44, 45, 45}, FULL, "BlockFurnace.java:23,125-141"},
	{63, ALL6(4), {4, 0, 4}, {12, 16, 12}, "BlockSign.java:20-24"},
	{68, ALL6(4), {4, 0, 4}, {12, 16, 12}, "BlockSign.java:20-24"},
	{73, ALL6(51), FULL, "BlockRedstoneOre(73,51)"},
	{74, ALL6(51), FULL, "BlockRedstoneOre(74,51)"},
	{79, ALL6(67), FULL, "BlockIce(79,67)"},
	{80, ALL6(66), FULL, "BlockSnowBlock(80,66)"},
	{82, ALL6(72), FULL, "BlockClay(82,72)"},
	{84, {74, 75, 74, 74, 74, 74}, FULL, "BlockJukeBox.java:21-24"},
	{87, ALL6(103), FULL, "BlockNetherrack(87,103)"},
	{88, ALL6(104), FULL, "BlockSoulSand(88,104)"},
	{89, ALL6(105), FULL, "BlockGlowStone(89,105)"},
	{90, ALL6(14), FULL, "BlockPortal(90,14), Block() full bounds"},
};

/* texture_anim cells of CaveWii's own world render for these Beta indices
 * (block_water.c, block_lava.c, block_ice.c, block_portal.c
 * getTextureIndex). */
static int anim_cell(int beta) {
	switch(beta) {
		case 205: return TEXTURE_INDEX(1, 0);
		case 206: return TEXTURE_INDEX(5, 0);
		case 237: return TEXTURE_INDEX(2, 0);
		case 238: return TEXTURE_INDEX(9, 0);
		case 67: return TEXTURE_INDEX(4, 0);
		case 14: return TEXTURE_INDEX(0, 0);
		default: return -1;
	}
}

static size_t check_table(const uint8_t* atlas, size_t aw, size_t ah,
						  bool fancy) {
	size_t wrong = 0;
	block_leaves_set_fancy(fancy);
	for(size_t i = 0; i < sizeof k_beta / sizeof k_beta[0]; i++) {
		const struct beta_fall* e = k_beta + i;
		struct render_item_falling_shape s;
		memset(&s, 0xAA, sizeof s);
		if(!render_item_falling_shape(e->id, &s)) {
			printf("C41 id %u: no falling shape\n", e->id);
			wrong++;
			continue;
		}
		bool bad = false;
		char got[96] = "", want[96] = "";
		for(int k = 0; k < 6; k++) {
			int beta = e->tex[k] < 0 ? (fancy ? 52 : 53) : e->tex[k];
			int a = anim_cell(beta);
			int seen;
			if(a >= 0) {
				seen = s.anim ? s.cell[k] : -2;
				bad |= seen != a;
			} else {
				seen = s.anim ? -2 : cell_source(atlas, aw, ah, s.cell[k]);
				bad |= seen != beta;
			}
			size_t gl = strlen(got), wl = strlen(want);
			snprintf(got + gl, sizeof got - gl, " %d", seen);
			snprintf(want + wl, sizeof want - wl, " %d", a >= 0 ? a : beta);
		}
		for(int a = 0; a < 3; a++)
			bad |= s.min[a] != e->min[a] || s.max[a] != e->max[a];
		if(bad) {
			printf("C41 id %u (%s, %s): faces[%s ] want[%s ] bounds "
				   "%u,%u,%u..%u,%u,%u want %u,%u,%u..%u,%u,%u\n",
				   e->id, e->cite, fancy ? "fancy" : "fast", got, want,
				   s.min[0], s.min[1], s.min[2], s.max[0], s.max[1],
				   s.max[2], e->min[0], e->min[1], e->min[2], e->max[0],
				   e->max[1], e->max[2]);
			wrong++;
		}
	}
	return wrong;
}

/* ---- geometry ----------------------------------------------------------- */

#define VSTRIDE 22

static float vf(const struct displaylist* l, size_t v, size_t off) {
	float f;
	memcpy(&f, (const uint8_t*)l->data + v * VSTRIDE + off, sizeof f);
	return f;
}

static const enum side k_sides[6] = {
	SIDE_BOTTOM, SIDE_TOP, SIDE_FRONT, SIDE_BACK, SIDE_LEFT, SIDE_RIGHT,
};

/* Beta's texel (in texels from the tile's top-left) at position p on face
 * k (Beta side order), bounds lo..hi in blocks. Non-AO branch, flipTexture
 * false and every uv-rotate field 0 (a fresh RenderBlocks, as
 * RenderFallingSand.java:18 makes):
 *  0 bottom renderBottomFace :2854-2873,2926-2937 u = 16x, v = 16z
 *  1 top    renderTopFace    :2949-2966,3008-3028 u = 16x, v = 16z
 *  2 -z     renderEastFace   :3042-3065,3107-3127 u = 16(minX+maxX) - 16x
 *  3 +z     renderWestFace   :3141-3164,3206-3226 u = 16x
 *  4 -x     renderNorthFace  :3240-3263,3305-3325 u = 16z
 *  5 +x     renderSouthFace  :3339-3362,3400-3428 u = 16(minZ+maxZ) - 16z
 *  sides: v = 16 - 16y (d5 = k + 16 - maxY*16 at the top edge).
 * The tile is cropped to lo..hi (2: u spans minX..maxX, mirrored inside). */
static void beta_uv(int k, const float p[3], const float lo[3],
					const float hi[3], float* u, float* v) {
	switch(k) {
		case 0:
		case 1: *u = 16 * p[0]; *v = 16 * p[2]; return;
		case 2: *u = 16 * (lo[0] + hi[0]) - 16 * p[0]; break;
		case 3: *u = 16 * p[0]; break;
		case 4: *u = 16 * p[2]; break;
		default: *u = 16 * (lo[2] + hi[2]) - 16 * p[2]; break;
	}
	*v = 16 - 16 * p[1];
}

static void check_geometry(void) {
	static uint8_t light[24];
	memset(light, 0xF0, sizeof light);
	struct displaylist a, b;
	displaylist_init(&a, 8, 3 * 2 + 2 * 1 + 1);
	displaylist_init(&b, 8, 3 * 2 + 2 * 1 + 1);
	const uint8_t tex = tex_atlas_lookup(TEXAT_PLANKS);
	const float s0 = TEX_OFFSET(TEXTURE_X(tex)), t0 = TEX_OFFSET(TEXTURE_Y(tex));

	/* full bounds: the whole quad byte-identical to render_block_full_tex
	 * on every face (C58: the bottom too, now the world cube is Beta's) */
	struct block_data air = {.type = BLOCK_AIR, .sky_light = 15};
	struct block_data n[6] = {air, air, air, air, air, air};
	struct block_data blk = {.type = BLOCK_STONE, .sky_light = 15};
	struct block_info this = {.block = &blk, .neighbours = n};
	const uint8_t z3[3] = {0, 0, 0}, f3[3] = {16, 16, 16};
	size_t full_diff = 0;
	for(int k = 0; k < 6; k++) {
		displaylist_reset(&a);
		displaylist_reset(&b);
		assert(render_block_full_tex(&a, &this, k_sides[k], light, tex, false)
			   == 1);
		assert(render_block_bounded_tex(&b, k_sides[k], z3, f3, tex,
										blocks[BLOCK_STONE]->luminance, light,
										false)
			   == 1);
		assert(a.index == 4 * VSTRIDE && b.index == a.index);
		for(size_t v = 0; v < 4; v++)
			assert(!memcmp((uint8_t*)a.data + v * VSTRIDE,
						   (uint8_t*)b.data + v * VSTRIDE, 14));
		if(memcmp(a.data, b.data, a.index)) {
			printf("C58 full bounds Beta side %d: world cube quad differs "
				   "from the falling block's\n", k);
			full_diff++;
		}
	}

	/* every face, full and cropped: on the bounds, Beta's texel per corner */
	static const struct {
		uint8_t min[3], max[3];
	} boxes[] = {
		{{0, 0, 0}, {16, 16, 16}}, /* full cube */
		{{0, 0, 0}, {16, 9, 16}},  /* bed */
		{{0, 0, 0}, {16, 8, 16}},  /* half step */
		{{0, 0, 0}, {16, 15, 16}}, /* farmland */
		{{4, 0, 4}, {12, 16, 12}}, /* sign */
		{{2, 3, 5}, {13, 11, 14}}, /* asymmetric probe of the crop rule */
	};
	size_t wrong = 0;
	for(size_t bx = 0; bx < sizeof boxes / sizeof boxes[0]; bx++)
		for(int k = 0; k < 6; k++) {
			float lo[3], hi[3];
			for(int c = 0; c < 3; c++) {
				lo[c] = boxes[bx].min[c] / 16.0F;
				hi[c] = boxes[bx].max[c] / 16.0F;
			}
			displaylist_reset(&b);
			render_block_bounded_tex(&b, k_sides[k], boxes[bx].min,
									 boxes[bx].max, tex, 0, light, false);
			assert(b.index == 4 * VSTRIDE);
			int axis = k < 2 ? 1 : (k < 4 ? 2 : 0);
			float plane = (k == 0 || k == 2 || k == 4) ? lo[axis] : hi[axis];
			bool bad = false;
			for(size_t v = 0; v < 4; v++) {
				float p[3], u, w;
				for(int c = 0; c < 3; c++) {
					p[c] = vf(&b, v, 4 * c);
					assert(p[c] >= lo[c] && p[c] <= hi[c]);
				}
				assert(p[axis] == plane);
				beta_uv(k, p, lo, hi, &u, &w);
				float bs = vf(&b, v, 14) * 256.0F - s0;
				float bt = vf(&b, v, 18) * 256.0F - t0;
				if(fabsf(bs - u) > 1e-3F || fabsf(bt - w) > 1e-3F) {
					printf("C41 uv box %zu Beta side %d corner %.4f,%.4f,%.4f: "
						   "texel %.2f,%.2f want %.2f,%.2f\n",
						   bx, k, p[0], p[1], p[2], bs, bt, u, w);
					bad = true;
				}
			}
			wrong += bad;
		}
	if(wrong) {
		fprintf(stderr, "C41 RED: %zu of 36 box/face quads sample unlike "
						"Beta's RenderBlocks face\n", wrong);
		assert(!"C41 falling block face orientation");
	}

	/* C58 WORLD-BOTTOM-MIRROR: the world cube's own texels. render_block_full
	 * (stone: the renderBlock the chunk mesher calls for a full block) and
	 * render_block_full_tex (explicit planks cell), all six faces, full
	 * bounds: Beta's texel per corner (beta_uv; bottom u = 16x, v = 16z,
	 * renderBottomFace RenderBlocks.java:2854-2873,2926-2937). */
	size_t world_wrong = 0;
	const float lo[3] = {0, 0, 0}, hi[3] = {1, 1, 1};
	for(int path = 0; path < 2; path++)
		for(int k = 0; k < 6; k++) {
			uint8_t t = path ?
				tex :
				blocks[BLOCK_STONE]->getTextureIndex(&this, k_sides[k]);
			float ws = TEX_OFFSET(TEXTURE_X(t)), wt = TEX_OFFSET(TEXTURE_Y(t));
			displaylist_reset(&a);
			if(path)
				assert(render_block_full_tex(&a, &this, k_sides[k], light, t,
											 false)
					   == 1);
			else
				assert(render_block_full(&a, &this, k_sides[k], &this, light,
										 false)
					   == 1);
			assert(a.index == 4 * VSTRIDE);
			bool bad = false;
			for(size_t v = 0; v < 4; v++) {
				float p[3], u, w;
				for(int c = 0; c < 3; c++)
					p[c] = vf(&a, v, 4 * c);
				beta_uv(k, p, lo, hi, &u, &w);
				float bs = vf(&a, v, 14) * 256.0F - ws;
				float bt = vf(&a, v, 18) * 256.0F - wt;
				if(fabsf(bs - u) > 1e-3F || fabsf(bt - w) > 1e-3F) {
					printf("C58 world %s Beta side %d corner %.0f,%.0f,%.0f: "
						   "texel %.2f,%.2f want %.2f,%.2f\n",
						   path ? "render_block_full_tex" : "render_block_full",
						   k, p[0], p[1], p[2], bs, bt, u, w);
					bad = true;
				}
			}
			world_wrong += bad;
		}
	if(world_wrong || full_diff) {
		fprintf(stderr, "C58 RED: %zu of 12 world-cube faces sample unlike "
						"Beta's RenderBlocks face; %zu of 6 full-bound faces "
						"differ from the falling block's\n",
				world_wrong, full_diff);
		assert(!"C58 world cube face orientation");
	}
	displaylist_destroy(&a);
	displaylist_destroy(&b);
	puts("C41 geometry: Beta texel at every corner of every face (full + "
		 "bed/step/farmland/sign/probe crops)");
	puts("C58 world cube: render_block_full and render_block_full_tex sample "
		 "Beta's texel at every corner of all six faces (bottom v = 16z); "
		 "full bounds equal the falling block on all six faces");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	char fixture[160], path[256];
	test_fixture_dir("test_falling_block_render", fixture, sizeof fixture);
#ifdef _WIN32
	_mkdir(fixture);
#else
	mkdir(fixture, 0755);
#endif
	build_synthetic_terrain();
	snprintf(path, sizeof path, "%s/terrain.png", fixture);
	assert(!lodepng_encode32_file(path, g_img, IMG, IMG));
	snprintf(path, sizeof path, "%s/config.json", fixture);
	FILE* cf = fopen(path, "wb");
	assert(cf);
	fputs("{}", cf);
	fclose(cf);
	assert(config_create(&gstate.config_user, path));
	assert(config_set_string(&gstate.config_user, "paths.texturepack", fixture));
	size_t aw = 0, ah = 0;
	uint8_t* atlas = tex_atlas_block("terrain.png", &aw, &ah);
	assert(atlas && "SETUP: atlas did not build");
	blocks_init();

	assert(sizeof k_beta / sizeof k_beta[0] == 57);
	size_t wrong = check_table(atlas, aw, ah, false);
	wrong += check_table(atlas, aw, ah, true);
	block_leaves_set_fancy(false);
	if(wrong) {
		fprintf(stderr, "C41 RED: %zu of 114 id/graphics-level rows draw "
						"unlike Beta\n", wrong);
		assert(!"C41 falling block table");
	}
	puts("C41 table: 57 ids x fast/fancy draw Beta's faces and bounds");

	check_geometry();

	test_fixture_dir_cleanup(fixture);
	puts("PASS test_falling_block_render");
	return 0;
}
