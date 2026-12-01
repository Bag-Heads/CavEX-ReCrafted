/*
	test_pumpkin_head -- PUMPKIN-HEAD-PARITY. A player wearing a pumpkin
	(helmet slot) shows the pumpkin block on the head, as Beta 1.7.3
	RenderPlayer.renderSpecials draws it (RenderPlayer.java:103-117; full
	citation in source/graphics/render_worn_block.h). Mobs never wear
	anything (RenderBiped.renderEquippedItems, RenderBiped.java:13-46).

	The production render_entity.c is compiled intact; displaylist/gfx calls
	and render_item_block_worn are recording doubles (the
	test_entity_box_uv.c shape). render_entity_player is the one entry used
	by remote players AND the local body seen from the split partner's view
	(entity_remote_player.c), so this covers both.

	Expected numbers are worked out BY HAND from the decompile, never by
	running the code (CODESTYLE 4.2, the poisoned-golden rule):

	  Beta, head frame, Y down, px:  T(0,-4,0) Ry(180) S(10,-10,10) T(-.5)
	  CaveWii maps a Beta point (x,y,z) px to (x+8, 24-y, z+8) px.

	  block corner (0,0,0), applied right to left:
	    p - 0.5                 = (-0.5,-0.5,-0.5)
	    S(10,-10,10)            = (-5, 5,-5)
	    Ry(180): (x,z)->(-x,-z) = ( 5, 5, 5)
	    T(0,-4,0)               = ( 5, 1, 5)
	    map to CaveWii          = (13, 23, 13) px
	  block corner (1,1,1) -> S (5,-5,5) Ry (-5,-5,-5) T (-5,-9,-5)
	                       -> (3, 33, 3) px
	  carved face centre (0.5,0.5,1) (side 3, +Z, damage 0, BlockPumpkin:24)
	    -> (0,0,0.5) S (0,0,5) Ry (0,0,-5) T (0,-4,-5) -> (8, 28, 3) px
	    i.e. 1 px in front of the head's front face (z = 4 px; the biped
	    faces -Z, test_biped_render_pose "body's forward (-Z) axis").
	  top centre (0.5,1,0.5) -> (0,.5,0) S (0,-5,0) Ry (0,-5,0)
	    T (0,-9,0) -> (8, 33, 8) px: the block's top stays up.
	  Those points are then carried by the head's own matrix (neck pivot,
	  yaw, pitch: render_entity_anchor.h, pinned by test_head_anchor).
*/
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/displaylist.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "graphics/render_entity.h"
#include "graphics/render_entity_anchor.h"
#include "graphics/render_item.h"
#include "graphics/render_worn_block.h"
#include "item/items.h"
#include "entity/entity.h"
#include "entity/combat.h"
#include "cglm/cglm.h"

/* ---- recording doubles (same shape as tests/test_entity_box_uv.c) ---- */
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
static float tint_state[4]; // gfx_entity_tint double state (below)

void displaylist_init(struct displaylist* l, size_t n, size_t size) {
	(void)l; (void)n; (void)size;
}
void displaylist_reset(struct displaylist* l) { (void)l; }
void displaylist_pos(struct displaylist* l, int16_t x, int16_t y, int16_t z) {
	(void)l; (void)x; (void)y; (void)z;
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
/* Tint double: the caller-held hurt/death overlay state, as the backends
 * cache it (amount clamped). */
static int tint_calls;
void gfx_entity_tint(float r, float g, float b, float a) {
	tint_calls++;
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
/* Held-item draws: count them and record the tint each one saw. */
static int held_calls;
static float held_tint_amount;
void render_item_flat(struct item* item, struct item_data* stack, mat4 mv, bool ui,
					  enum render_item_env env) {
	(void)item; (void)stack; (void)mv; (void)ui; (void)env;
	held_calls++;
	held_tint_amount = tint_state[3];
}
void render_item_block(struct item* item, struct item_data* stack, mat4 mv,
					   bool ui, enum render_item_env env) {
	(void)item; (void)stack; (void)mv; (void)ui; (void)env;
	held_calls++;
	held_tint_amount = tint_state[3];
}
void render_item_update_light(uint8_t l) { (void)l; }
void entity_shadow(struct entity* e, struct AABB* a, mat4 view) { (void)e; (void)a; (void)view; }
int underwater_overlay_sample_y(float p, float h, float o) { (void)h; (void)o; return (int)p; }
float light_brightness_current(uint8_t light) { (void)light; return 1.0f; }

static int worn_calls;
static int worn_id, worn_meta, worn_light;
static float worn_tint_amount;
static mat4 worn_view;
bool render_item_block_worn(int id, uint8_t metadata, uint8_t light, mat4 view) {
	worn_calls++;
	worn_tint_amount = tint_state[3];
	worn_id = id;
	worn_meta = metadata;
	worn_light = light;
	glm_mat4_copy(view, worn_view);
	return true;
}

/* ---- checks ---- */
static int failures = 0;

static void close_pt(const char* what, vec3 got, vec3 want) {
	for(int i = 0; i < 3; i++)
		if(fabsf(got[i] - want[i]) > 1e-5F) {
			fprintf(stderr, "FAIL %s axis %d: got %f, Beta says %f\n", what, i,
					got[i], want[i]);
			failures++;
			return;
		}
}

// The rendered unit-block point `local` must land where the head frame puts
// the hand-derived CaveWii px point.
static void check(const char* what, mat4 head_mv, vec3 local, float px,
				  float py, float pz) {
	vec3 got, want;
	glm_mat4_mulv3(worn_view, local, 1.0F, got);
	glm_mat4_mulv3(head_mv, (vec3) {px / 16.0F, py / 16.0F, pz / 16.0F}, 1.0F,
				   want);
	close_pt(what, got, want);
}

static struct item pumpkin_item, flat_block_item;

int main(void) {
	render_entity_init();
	const uint8_t light = 0xA7;
	render_entity_update_light(light);
	render_entity_set_limb_swing(0.0f);

	pumpkin_item.renderItem = render_item_block; // Beta renderItemIn3d
	items[86] = &pumpkin_item;                    // Block.pumpkin
	flat_block_item.renderItem = render_item_flat;
	items[50] = &flat_block_item; // a non-3D block item (torch)

	// 1. A player wearing a pumpkin, every facing / head yaw / pitch.
	for(int body = -180; body <= 180; body += 45)
		for(int dyaw = -60; dyaw <= 60; dyaw += 30)
			for(int pitch = -60; pitch <= 60; pitch += 30) {
				mat4 view, body_mv, head_mv;
				glm_mat4_identity(view);
				glm_translate(view, (vec3) {1.25F, -0.5F, -3.0F});
				const uint16_t armor[4] = {86, 0, 0, 0};
				worn_calls = 0;
				render_entity_player(view, (float)(body + dyaw), (float)body,
									 (float)pitch, 0, 0, false, 0.0F, false,
									 armor, &texture_mob_char);
				if(worn_calls != 1 || worn_id != 86 || worn_meta != 0
				   || worn_light != light) {
					fprintf(stderr,
							"FAIL body %d dyaw %d pitch %d: worn calls %d id %d "
							"meta %d light %d (want 1, 86, 0, %d)\n",
							body, dyaw, pitch, worn_calls, worn_id, worn_meta,
							worn_light, light);
					failures++;
					continue;
				}
				// The production head composition (render_entity_biped:
				// body pivot (8,18,8) px, neck (8,24,8) px).
				render_entity_body_mv(view, (vec3) {.5F, 1.125F, .5F},
									  (float)body, body_mv);
				render_entity_head_mv(body_mv,
									  (vec3) {8 / 16.0F, 24 / 16.0F, 8 / 16.0F},
									  (float)(body + dyaw), (float)body,
									  // HEAD-PITCH-INVERTED: -pitch, as render_entity_biped
									  // now passes it (Beta pitch is positive DOWN; the
									  // head matrix is Y-up). This test used to pin the
									  // inverted head.
									  -(float)pitch, head_mv);
				check("corner 000", head_mv, (vec3) {0, 0, 0}, 13, 23, 13);
				check("corner 111", head_mv, (vec3) {1, 1, 1}, 3, 33, 3);
				check("centre", head_mv, (vec3) {.5F, .5F, .5F}, 8, 28, 8);
				check("carved face +Z", head_mv, (vec3) {.5F, .5F, 1}, 8, 28, 3);
				check("top centre", head_mv, (vec3) {.5F, 1, .5F}, 8, 33, 8);
			}

	// 2. Scale 10/16, no mirror (Beta's -Y scale only undoes Y-down).
	{
		mat3 r;
		glm_mat4_pick3(worn_view, r);
		float det = glm_mat3_det(r);
		float want = powf(10.0F / 16.0F, 3.0F);
		if(fabsf(det - want) > 1e-5F) {
			fprintf(stderr, "FAIL det %f, want +%f\n", det, want);
			failures++;
		}
	}

	// 3. Nothing worn, real armour, a non-3D block, no armour array.
	mat4 view;
	glm_mat4_identity(view);
	const uint16_t none[4] = {0, 0, 0, 0};
	const uint16_t leather[4] = {298, 0, 0, 0}; // ItemArmor, not a block
	const uint16_t torch[4] = {50, 0, 0, 0};
	const uint16_t wire_junk[4] = {65535, 0, 0, 0};
	const uint16_t* cases[] = {none, leather, torch, wire_junk, NULL};
	for(unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		worn_calls = 0;
		render_entity_player(view, 0, 0, 0, 0, 0, false, 0.0F, false,
							 cases[i], &texture_mob_char);
		if(worn_calls) {
			fprintf(stderr, "FAIL case %u drew a worn block\n", i);
			failures++;
		}
	}

	// 4. Beta mobs never wear anything (RenderBiped draws only the held item).
	worn_calls = 0;
	render_entity_zombie(view, 0, 0, 0);
	render_entity_skeleton(view, 0, 0, 0);
	render_entity_pigzombie(view, 0, 0, 0);
	if(worn_calls) {
		fprintf(stderr, "FAIL a mob drew a worn block\n");
		failures++;
	}

	// 5. Hurt/death flash: Beta draws renderEquippedItems (RenderLiving.java:64)
	// BEFORE the red overlay, which re-renders only mainModel (:75) and the
	// armour renderPassModel (:80) under a red colour at alpha 0.4 (:74/:79):
	// the worn pumpkin is never tinted. The caller (entity_remote_player.c)
	// holds gfx_entity_tint across render_entity_player; the pumpkin draw
	// must see it OFF, and the caller's tint must be back afterwards (the
	// rest of its body pass and its own reset depend on it).
	{
		const uint16_t armor[4] = {86, 0, 0, 0};
		const float wash[4] = {0.7F, 0.0F, 0.0F, 0.4F};
		gfx_entity_tint(wash[0], wash[1], wash[2], wash[3]);
		worn_calls = 0;
		worn_tint_amount = -1.0F;
		render_entity_player(view, 0, 0, 0, 0, 0, false, 0.0F, false, armor,
							 &texture_mob_char);
		if(worn_calls != 1 || worn_tint_amount != 0.0F) {
			fprintf(stderr,
					"FAIL hurt: worn pumpkin drawn with tint amount %f "
					"(Beta: never tinted)\n",
					worn_tint_amount);
			failures++;
		}
		for(int i = 0; i < 4; i++)
			if(tint_state[i] != wash[i]) {
				fprintf(stderr, "FAIL hurt: caller tint not restored (%d)\n",
						i);
				failures++;
				break;
			}
		gfx_entity_tint(0, 0, 0, 0);
		// Untinted: no tint calls at all from the worn path.
		tint_calls = 0;
		render_entity_player(view, 0, 0, 0, 0, 0, false, 0.0F, false, armor,
							 &texture_mob_char);
		if(tint_calls != 0) {
			fprintf(stderr, "FAIL untinted draw made %d tint calls\n",
					tint_calls);
			failures++;
		}
	}

	// 6. Held items: same Beta rule (renderEquippedItems at :64, before the
	// overlay). Player held block/item, skeleton bow (EntitySkeleton
	// getHeldItem), pig zombie gold sword (EntityPigZombie getHeldItem).
	{
		static struct item held_flat, held_sword;
		held_flat.renderItem = render_item_flat;
		held_sword.renderItem = render_item_flat;
		held_sword.tool.type = TOOL_TYPE_SWORD;
		items[ITEM_BOW] = &held_flat;
		items[ITEM_GOLD_SWORD] = &held_sword;
		items[1] = &pumpkin_item; // a held block (render_item_block)
		const float wash[4] = {0.7F, 0.0F, 0.0F, 0.4F};
		const char* names[] = {"player held block", "player held sword",
							   "skeleton bow", "pig zombie gold sword"};
		for(int k = 0; k < 4; k++) {
			gfx_entity_tint(wash[0], wash[1], wash[2], wash[3]);
			held_calls = 0;
			held_tint_amount = -1.0F;
			switch(k) {
			case 0:
				render_entity_player(view, 0, 0, 0, 0, 1, false, 0.0F, false,
									 none, &texture_mob_char);
				break;
			case 1:
				render_entity_player(view, 0, 0, 0, 0, ITEM_GOLD_SWORD, false,
									 0.0F, false, none, &texture_mob_char);
				break;
			case 2: render_entity_skeleton(view, 0, 0, 0); break;
			default: render_entity_pigzombie(view, 0, 0, 0); break;
			}
			if(held_calls != 1 || held_tint_amount != 0.0F) {
				fprintf(stderr,
						"FAIL %s: %d held draw(s), tint amount %f (Beta: "
						"never tinted)\n",
						names[k], held_calls, held_tint_amount);
				failures++;
			}
			for(int i = 0; i < 4; i++)
				if(tint_state[i] != wash[i]) {
					fprintf(stderr, "FAIL %s: caller tint not restored\n",
							names[k]);
					failures++;
					break;
				}
		}
		gfx_entity_tint(0, 0, 0, 0);
		tint_calls = 0;
		render_entity_skeleton(view, 0, 0, 0);
		if(tint_calls != 0) {
			fprintf(stderr, "FAIL untinted skeleton made %d tint calls\n",
					tint_calls);
			failures++;
		}
	}

	if(failures) {
		fprintf(stderr, "test_pumpkin_head: %d failure(s)\n", failures);
		return 1;
	}
	puts("PASS: worn pumpkin drawn by render_entity_player as Beta "
		 "renderSpecials (head centre, 10/16, Ry180, carved face forward, "
		 "top up, damage 0, wearer's light) at 225 poses; nothing for "
		 "empty/armour/non-3D/junk ids or mobs; worn block and held items "
		 "(player, skeleton, pig zombie) never hurt-tinted, caller tint "
		 "restored");
	return 0;
}
