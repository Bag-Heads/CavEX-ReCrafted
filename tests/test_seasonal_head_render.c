/*
	test_seasonal_head_render -- SEASONAL-CODE (addition, render-only).
	A Halloween head on a zombie / skeleton / zombie pigman is drawn by the
	SAME worn-block path the player's worn pumpkin uses (Beta
	RenderPlayer.renderSpecials geometry, render_worn_block.h, pinned by
	test_pumpkin_head), only when the caller set one for THIS draw:

	  1. render_entity_set_seasonal_head(BLOCK_PUMPKIN / BLOCK_PUMPKIN_LIT)
	     then a biped mob draw -> exactly one worn-block draw, that block,
	     metadata 0, the mob's own light, at the head (same matrix as a
	     player's worn pumpkin at the same pose);
	  2. the setting is consumed by that one draw (the next mob without a
	     call draws nothing) and 0 draws nothing;
	  3. quadruped / creeper draws ignore it; a player's own helmet slot
	     keeps priority (the seasonal head is never drawn on a player);
	  4. never hurt-tinted, the caller's tint restored (Beta draws equipped
	     items before the red overlay, RenderLiving.java:64 vs :67-98);
	  5. a CPU-side work PROXY for the perf baseline: vertices emitted and
	     submission time for 50 zombies with a head vs 50 without. This is
	     NOT a frame time (no GPU, recording doubles); the Wii
	     perf_stress_5m run is the real measurement.

	Production render_entity.c compiled intact with recording doubles (the
	test_entity_box_uv / test_pumpkin_head shape).
*/
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform/displaylist.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "block/blocks_data.h"
#include "graphics/render_entity.h"
#include "graphics/render_item.h"
#include "graphics/render_worn_block.h"
#include "item/items.h"
#include "entity/entity.h"
#include "entity/combat.h"
#include "cglm/cglm.h"

struct tex_gfx texture_armor_chain1, texture_armor_chain2, texture_armor_cloth1,
	texture_armor_cloth2, texture_armor_diamond1, texture_armor_diamond2,
	texture_armor_gold1, texture_armor_gold2, texture_armor_iron1,
	texture_armor_iron2, texture_chicken, texture_cow, texture_creeper,
	texture_ghast, texture_ghast_fire, texture_minecart, texture_mob_char,
	texture_pig, texture_pigzombie, texture_sheep, texture_sheep_fur,
	texture_skeleton, texture_slime, texture_spider, texture_spider_eyes,
	texture_squid, texture_wolf, texture_wolf_angry, texture_wolf_tame,
	texture_zombie;
struct item* items[ITEMS_MAX];
static float tint_state[4];
static unsigned long verts;

void displaylist_init(struct displaylist* l, size_t n, size_t size) {
	(void)l; (void)n; (void)size;
}
void displaylist_reset(struct displaylist* l) { (void)l; }
void displaylist_pos(struct displaylist* l, int16_t x, int16_t y, int16_t z) {
	(void)l; (void)x; (void)y; (void)z;
	verts++;
}
void displaylist_color(struct displaylist* l, uint8_t i) { (void)l; (void)i; }
void displaylist_texcoord(struct displaylist* l, uint8_t u, uint8_t v) {
	(void)l; (void)u; (void)v;
}
void displaylist_render_immediate(struct displaylist* l, uint16_t n) { (void)l; (void)n; }
void gfx_matrix_modelview(mat4 mv) { (void)mv; }
void gfx_bind_texture(struct tex_gfx* tex) { (void)tex; }
void gfx_lighting(bool b) { (void)b; }
void gfx_alpha_test(bool b) { (void)b; }
void gfx_blending(enum gfx_blend b) { (void)b; }
void gfx_cull_func(enum cull_func f) { (void)f; }
void gfx_entity_modulate(float r, float g, float b) { (void)r; (void)g; (void)b; }
void gfx_entity_tint(float r, float g, float b, float a) {
	if(a < 0.0f) a = 0.0f;
	if(a > 1.0f) a = 1.0f;
	tint_state[0] = r; tint_state[1] = g; tint_state[2] = b; tint_state[3] = a;
}
void gfx_entity_tint_current(float* r, float* g, float* b, float* a) {
	*r = tint_state[0]; *g = tint_state[1]; *b = tint_state[2]; *a = tint_state[3];
}
void gfx_draw_quads(size_t n, const int16_t* p, const uint8_t* c, const uint16_t* uv) {
	(void)n; (void)p; (void)c; (void)uv;
}
void gfx_draw_quads_flt(size_t n, const float* p, const uint8_t* c, const float* uv) {
	(void)n; (void)p; (void)c; (void)uv;
}
void render_item_flat(struct item* item, struct item_data* stack, mat4 mv, bool ui,
					  enum render_item_env env) {
	(void)item; (void)stack; (void)mv; (void)ui; (void)env;
}
void render_item_block(struct item* item, struct item_data* stack, mat4 mv,
					   bool ui, enum render_item_env env) {
	(void)item; (void)stack; (void)mv; (void)ui; (void)env;
}
void render_item_update_light(uint8_t l) { (void)l; }
void entity_shadow(struct entity* e, struct AABB* a, mat4 view) { (void)e; (void)a; (void)view; }
int underwater_overlay_sample_y(float p, float h, float o) { (void)h; (void)o; return (int)p; }
float light_brightness_current(uint8_t light) { (void)light; return 1.0f; }

static int worn_calls, worn_id, worn_meta, worn_light;
static float worn_tint_amount;
static mat4 worn_view;
/* A full block drawn by renderBlockOnInventory is one cube: 6 faces, 24
 * vertices. The double emits that many so the proxy counts the head's real
 * vertex load (the production path is render_item.c's block emitter). */
bool render_item_block_worn(int id, uint8_t metadata, uint8_t light, mat4 view) {
	worn_calls++;
	worn_tint_amount = tint_state[3];
	worn_id = id;
	worn_meta = metadata;
	worn_light = light;
	glm_mat4_copy(view, worn_view);
	verts += 24;
	return true;
}

static int failures;
#define CHECK(c, ...)                                                          \
	do {                                                                       \
		if(!(c)) {                                                             \
			fprintf(stderr, "FAIL: " __VA_ARGS__);                             \
			fputc('\n', stderr);                                               \
			failures++;                                                        \
		}                                                                      \
	} while(0)

static double now_s(void) {
	return (double)clock() / CLOCKS_PER_SEC;
}

int main(void) {
	render_entity_init();
	const uint8_t light = 0x5C;
	render_entity_update_light(light);
	render_entity_set_limb_swing(0.0f);
	static struct item pumpkin_item;
	pumpkin_item.renderItem = render_item_block;
	items[BLOCK_PUMPKIN] = &pumpkin_item;

	mat4 view;
	glm_mat4_identity(view);
	glm_translate(view, (vec3) {1.25F, -0.5F, -3.0F});

	/* 1. Each eligible biped, both heads. Reference matrix: a player wearing
	 * a pumpkin at the same pose (the zombie/skeleton/pigman share the
	 * biped head frame with the player -- render_entity_biped). */
	mat4 ref;
	{
		const uint16_t armor[4] = {BLOCK_PUMPKIN, 0, 0, 0};
		worn_calls = 0;
		render_entity_player(view, 30.0F, 10.0F, 0.0F, 0, 0, false, 0.0F, false,
							 armor, &texture_mob_char);
		CHECK(worn_calls == 1, "reference player pumpkin drawn");
		glm_mat4_copy(worn_view, ref);
	}
	const int heads[2] = {BLOCK_PUMPKIN, BLOCK_PUMPKIN_LIT};
	for(int h = 0; h < 2; h++)
		for(int mob = 0; mob < 3; mob++) {
			worn_calls = 0;
			render_entity_set_seasonal_head(heads[h]);
			if(mob == 0)
				render_entity_zombie(view, 30.0F, 10.0F, 0);
			else if(mob == 1)
				render_entity_skeleton(view, 30.0F, 10.0F, 0);
			else
				render_entity_pigzombie(view, 30.0F, 10.0F, 0);
			CHECK(worn_calls == 1 && worn_id == heads[h]
					  && worn_meta == RENDER_WORN_BLOCK_METADATA
					  && worn_light == light,
				  "mob %d head %d: calls %d id %d meta %d light %d", mob,
				  heads[h], worn_calls, worn_id, worn_meta, worn_light);
			bool same = true;
			for(int c = 0; c < 4; c++)
				for(int r = 0; r < 4; r++)
					if(fabsf(worn_view[c][r] - ref[c][r]) > 1e-5F)
						same = false;
			CHECK(same, "mob %d head at the player's worn-block matrix", mob);
		}

	/* 2. Consumed by one draw; 0 = nothing. */
	render_entity_set_seasonal_head(BLOCK_PUMPKIN);
	render_entity_zombie(view, 0, 0, 0);
	worn_calls = 0;
	render_entity_zombie(view, 0, 0, 0);
	render_entity_skeleton(view, 0, 0, 0);
	CHECK(worn_calls == 0, "the head is consumed by the one draw it was set for");
	render_entity_set_seasonal_head(0);
	render_entity_pigzombie(view, 0, 0, 0);
	CHECK(worn_calls == 0, "0 draws nothing");
	render_entity_set_seasonal_head(BLOCK_STONE);
	render_entity_zombie(view, 0, 0, 0);
	CHECK(worn_calls == 0, "only the two pumpkin blocks are accepted");

	/* 3. Non-biped draws ignore it (and still consume it); a player keeps its
	 * own helmet slot. */
	render_entity_set_seasonal_head(BLOCK_PUMPKIN);
	render_entity_spider(view, 0, 0, 0);
	render_entity_set_seasonal_head(BLOCK_PUMPKIN);
	render_entity_creeper(view, 0, 0, 0, -1, 0.0F);
	render_entity_set_seasonal_head(BLOCK_PUMPKIN);
	render_entity_pig(view, 0, 0, 0);
	CHECK(worn_calls == 0, "spider/creeper/pig never draw a head");
	{
		const uint16_t none[4] = {0, 0, 0, 0};
		render_entity_set_seasonal_head(BLOCK_PUMPKIN_LIT);
		render_entity_player(view, 0, 0, 0, 0, 0, false, 0.0F, false, none,
							 &texture_mob_char);
		CHECK(worn_calls == 0, "never a seasonal head on a player");
		render_entity_zombie(view, 0, 0, 0);
		CHECK(worn_calls == 0, "and the player draw consumed it");
	}

	/* 4. Hurt flash: never tinted, caller tint restored. */
	{
		const float wash[4] = {0.7F, 0.0F, 0.0F, 0.4F};
		gfx_entity_tint(wash[0], wash[1], wash[2], wash[3]);
		worn_calls = 0;
		worn_tint_amount = -1.0F;
		render_entity_set_seasonal_head(BLOCK_PUMPKIN);
		render_entity_zombie(view, 0, 0, 0);
		CHECK(worn_calls == 1 && worn_tint_amount == 0.0F,
			  "hurt zombie head untinted (amount %f)", worn_tint_amount);
		for(int i = 0; i < 4; i++)
			CHECK(tint_state[i] == wash[i], "caller tint restored (%d)", i);
		gfx_entity_tint(0, 0, 0, 0);
	}

	/* 5. Perf proxy: 50 zombies, heads vs none, CPU submission only. */
	{
		const int MOBS = 50, FRAMES = 400;
		unsigned long v_plain = 0, v_head = 0;
		double t_plain = 0, t_head = 0;
		for(int pass = 0; pass < 2; pass++)
			for(int with = 0; with < 2; with++) {
				verts = 0;
				double t0 = now_s();
				for(int f = 0; f < FRAMES; f++)
					for(int m = 0; m < MOBS; m++) {
						if(with)
							render_entity_set_seasonal_head(BLOCK_PUMPKIN);
						render_entity_zombie(view, (float)m, (float)m, f + m);
					}
				double dt = now_s() - t0;
				if(pass == 1) { /* pass 0 warms caches */
					if(with) { v_head = verts; t_head = dt; }
					else { v_plain = verts; t_plain = dt; }
				}
			}
		double per_plain = 1e6 * t_plain / FRAMES, per_head = 1e6 * t_head / FRAMES;
		printf("PERF-PROXY 50 zombies/frame (PC CPU submission with recording "
			   "doubles, NOT frame time): no heads %lu verts/frame %.1f us/frame; "
			   "all heads %lu verts/frame %.1f us/frame; +%lu verts (+%.1f%%)\n",
			   v_plain / FRAMES, per_plain, v_head / FRAMES, per_head,
			   (v_head - v_plain) / FRAMES,
			   100.0 * (double)(v_head - v_plain) / (double)v_plain);
		CHECK(v_head - v_plain == (unsigned long)(24 * MOBS * FRAMES),
			  "a head adds exactly one 24-vertex cube per mob");
	}

	if(failures) {
		fprintf(stderr, "test_seasonal_head_render: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_seasonal_head_render: PASS");
	return 0;
}
