/*
	test_head_pitch_sign -- HEAD-PITCH-INVERTED. The head of a player drawn
	by render_entity_player (remote players AND the split partner's body,
	entity_remote_player.c) must tilt the way Beta 1.7.3 tilts it.

	Beta ground truth (mcb173-retromcp, client src):
	  EntityLiving.java:821-823  getLook: y = sin(-rotationPitch): a POSITIVE
	                             rotationPitch looks DOWN.
	  RenderLiving.java:36,54    head pitch arg = prevRotationPitch +
	                             (rotationPitch - prevRotationPitch) * partial.
	  RenderLiving.java:42       glScalef(-1,-1,1): model space is Y-DOWN.
	  ModelBiped.java:71         bipedHead.rotateAngleX = pitch / 57.29578.
	  ModelRenderer.java:104-112 T(rotationPoint) Rz Ry Rx; bipedHead's
	                             rotationPoint is (0,0,0) (the neck).

	Expected numbers are worked out BY HAND from that (CODESTYLE 4.2):
	  GL R_x(t) on (x,y,z): y' = y cos t - z sin t,  z' = y sin t + z cos t.
	  Beta head box addBox(-4,-8,-4, 8,8,8): its front face (the face, -Z)
	  centre is (0,-4,-4) relative to the neck. After R_x(t):
	    y' = -4 cos t + 4 sin t,   z' = -4 sin t - 4 cos t.
	  CaveWii maps a Beta point (x,y,z) px to (x+8, 24-y, z+8) px (the neck
	  is (8,24,8) px; test_biped_render_pose / test_pumpkin_head), so:
	    face centre = (8, 24 + 4 cos t - 4 sin t, 8 - 4 sin t - 4 cos t) px.
	  t = +30: (8, 25.4641, 2.5359): lower than level (28) and forward (-Z).
	  t = -30: (8, 29.4641, 6.5359): higher than level.
	  t =   0: (8, 28, 4).
	  The worn pumpkin's carved face centre is (0,-4,-5) from the neck in
	  Beta (render_worn_block.h, test_pumpkin_head: (8,28,3) px at rest):
	    (8, 24 + 4 cos t - 5 sin t, 8 - 4 sin t - 5 cos t) px.
	  These head-local px points are carried by the production BODY matrix
	  (render_entity_body_mv, pivot (8,18,8) px), which only yaws/translates.
	  Tolerance 1e-5 blocks (float rounding of a ~2-block-sized transform).

	Modes:
	  (none)      pitch +30 / -30 / 0 at 8 body facings: head face centre,
	              iron helmet layer (same head matrix), worn pumpkin carved
	              face; pitch 0 head matrix byte-identical to the pitch-0
	              composition (nothing else moves).
	  split DEG   one draw at head pitch DEG (fed by test_head_pitch_split.py
	              from the real split copy); asserts the face centre lands on
	              Beta's point and is ABOVE level when DEG < 0.

	The production render_entity.c is compiled intact; displaylist/gfx calls
	and render_item_block_worn are recording doubles (test_pumpkin_head shape).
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

/* ---- recording doubles (same shape as tests/test_pumpkin_head.c) ---- */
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

#define MAX_MV 64
static mat4 mv_log[MAX_MV];
static struct tex_gfx* mv_tex[MAX_MV];
static int mv_count;
static struct tex_gfx* bound;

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
void gfx_matrix_modelview(mat4 mv) {
	if(mv_count < MAX_MV) {
		glm_mat4_copy(mv, mv_log[mv_count]);
		mv_tex[mv_count] = bound;
	}
	mv_count++;
}
void gfx_bind_texture(struct tex_gfx* tex) { bound = tex; }
void gfx_lighting(bool b) { (void)b; }
void gfx_alpha_test(bool b) { (void)b; }
void gfx_blending(enum gfx_blend b) { (void)b; }
void gfx_cull_func(enum cull_func f) { (void)f; }
void gfx_entity_modulate(float r, float g, float b) { (void)r; (void)g; (void)b; }
void gfx_entity_tint(float r, float g, float b, float a) {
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

static int worn_calls;
static mat4 worn_view;
bool render_item_block_worn(int id, uint8_t metadata, uint8_t light, mat4 view) {
	(void)id; (void)metadata; (void)light;
	worn_calls++;
	glm_mat4_copy(view, worn_view);
	return true;
}

/* ---- checks ---- */
static int failures = 0;
static const float TOL = 1e-5F;

static void close_pt(const char* what, int body, float pitch, vec3 got,
					 vec3 want) {
	for(int i = 0; i < 3; i++)
		if(fabsf(got[i] - want[i]) > TOL) {
			fprintf(stderr,
					"FAIL %s body %d pitch %+.0f: axis %d got %f, Beta says %f "
					"(got (%f,%f,%f) want (%f,%f,%f))\n",
					what, body, pitch, i, got[i], want[i], got[0], got[1],
					got[2], want[0], want[1], want[2]);
			failures++;
			return;
		}
}

/* Beta's pitched head-local point, in CaveWii px (see header). */
static void beta_point(float t_deg, float front_px, vec3 out_px) {
	float t = glm_rad(t_deg);
	out_px[0] = 8.0F;
	out_px[1] = 24.0F + 4.0F * cosf(t) - front_px * sinf(t);
	out_px[2] = 8.0F - 4.0F * sinf(t) - front_px * cosf(t);
}

/* body * px/16 -- the world point Beta puts the head-local px point at. */
static void want_world(mat4 body_mv, vec3 px, vec3 out) {
	glm_mat4_mulv3(body_mv, (vec3) {px[0] / 16.0F, px[1] / 16.0F, px[2] / 16.0F},
				   1.0F, out);
}

static struct item pumpkin_item, iron_helmet;

static void draw(float body, float pitch, const uint16_t armor[4]) {
	mat4 view;
	glm_mat4_identity(view);
	mv_count = 0;
	worn_calls = 0;
	render_entity_player(view, body, body, pitch, 0, 0, false, 0.0F, false,
						 armor, &texture_mob_char);
	assert(mv_count > 0 && mv_count <= MAX_MV);
}

static void body_of(float body, mat4 body_mv) {
	mat4 view;
	glm_mat4_identity(view);
	render_entity_body_mv(view, (vec3) {.5F, 1.125F, .5F}, body, body_mv);
}

/* mv_log[0] is the head box's matrix: render_entity_biped's first
 * gfx_matrix_modelview is gfx_matrix_modelview(head_mv). */
static void check_face(const char* what, int body, float pitch) {
	mat4 body_mv;
	body_of((float)body, body_mv);
	vec3 px, want, got;
	beta_point(pitch, 4.0F, px);
	want_world(body_mv, px, want);
	glm_mat4_mulv3(mv_log[0], (vec3) {8 / 16.0F, 28 / 16.0F, 4 / 16.0F}, 1.0F,
				   got);
	close_pt(what, body, pitch, got, want);
}

static int split_mode(float pitch) {
	const uint16_t none[4] = {0, 0, 0, 0};
	draw(0.0F, pitch, none);
	check_face("split head face centre", 0, pitch);
	vec3 got;
	glm_mat4_mulv3(mv_log[0], (vec3) {8 / 16.0F, 28 / 16.0F, 4 / 16.0F}, 1.0F,
				   got);
	float level_y = 28.0F / 16.0F; /* body yaw only: world y of the level face */
	printf("split: head pitch %+.4f deg -> face centre y %.6f (level %.6f)\n",
		   pitch, got[1], level_y);
	if(pitch < 0.0F && !(got[1] > level_y + TOL)) {
		fprintf(stderr, "FAIL split: looking UP (pitch %+.4f) but the face "
				"is not above level (%f <= %f)\n", pitch, got[1], level_y);
		failures++;
	}
	if(pitch > 0.0F && !(got[1] < level_y - TOL)) {
		fprintf(stderr, "FAIL split: looking DOWN (pitch %+.4f) but the face "
				"is not below level (%f >= %f)\n", pitch, got[1], level_y);
		failures++;
	}
	if(failures) {
		fprintf(stderr, "test_head_pitch_sign split: %d failure(s)\n", failures);
		return 1;
	}
	puts("PASS split: the partner's head tilts as Beta's rotationPitch says");
	return 0;
}

int main(int argc, char** argv) {
	render_entity_init();
	render_entity_update_light(0xF0);
	render_entity_set_limb_swing(0.0f);

	pumpkin_item.renderItem = render_item_block; // Beta renderItemIn3d
	items[86] = &pumpkin_item;                    // Block.pumpkin
	iron_helmet.armor.is_armor = true;            // ItemArmor iron helmet (306)
	iron_helmet.armor.type = ARMOR_TYPE_HELMET;
	iron_helmet.armor.tier = ARMOR_TIER_IRON;
	items[306] = &iron_helmet;
	static uint8_t texel[4];
	texture_armor_iron1.data = texel; // a loaded layer so the helmet draws
	texture_mob_char.data = texel;

	if(argc == 3 && !strcmp(argv[1], "split"))
		return split_mode((float)atof(argv[2]));
	assert(argc == 1);

	const uint16_t none[4] = {0, 0, 0, 0};
	const uint16_t helmet[4] = {306, 0, 0, 0};
	const uint16_t pumpkin[4] = {86, 0, 0, 0};
	const float pitches[3] = {30.0F, -30.0F, 0.0F};

	for(int body = -180; body < 180; body += 45)
		for(int k = 0; k < 3; k++) {
			float pitch = pitches[k];
			mat4 body_mv;
			body_of((float)body, body_mv);

			// (1) bare head: face centre on Beta's point.
			draw((float)body, pitch, none);
			check_face("head face centre", body, pitch);
			// Direction words, not just numbers: down for +, up for -.
			vec3 got;
			glm_mat4_mulv3(mv_log[0], (vec3) {.5F, 1.75F, .25F}, 1.0F, got);
			if(pitch > 0 && !(got[1] < 1.75F - TOL)) {
				fprintf(stderr, "FAIL body %d pitch %+.0f: Beta looks DOWN, "
						"face centre y %f is not below level 1.75\n", body,
						pitch, got[1]);
				failures++;
			}
			if(pitch < 0 && !(got[1] > 1.75F + TOL)) {
				fprintf(stderr, "FAIL body %d pitch %+.0f: Beta looks UP, "
						"face centre y %f is not above level 1.75\n", body,
						pitch, got[1]);
				failures++;
			}
			// Pitch 0: the head matrix is byte-identical to the pitch-0
			// composition the renderer used before this change.
			if(pitch == 0.0F) {
				mat4 ref;
				render_entity_head_mv(body_mv,
									  (vec3) {8 / 16.0F, 24 / 16.0F, 8 / 16.0F},
									  (float)body, (float)body, 0.0F, ref);
				if(memcmp(ref, mv_log[0], sizeof(mat4)) != 0) {
					fprintf(stderr, "FAIL body %d pitch 0: head matrix not "
							"byte-identical to the pitch-0 composition\n", body);
					failures++;
				}
			}

			// (4a) iron helmet layer: drawn with the head's own matrix.
			draw((float)body, pitch, helmet);
			int helm = -1;
			for(int i = 1; i < mv_count && i < MAX_MV; i++)
				if(mv_tex[i] == &texture_armor_iron1) { helm = i; break; }
			if(helm < 0) {
				fprintf(stderr, "FAIL body %d pitch %+.0f: helmet layer not "
						"drawn\n", body, pitch);
				failures++;
			} else {
				if(memcmp(mv_log[helm], mv_log[0], sizeof(mat4)) != 0) {
					fprintf(stderr, "FAIL body %d pitch %+.0f: helmet matrix "
							"differs from the head matrix\n", body, pitch);
					failures++;
				}
				vec3 px, want, hg;
				beta_point(pitch, 4.0F, px);
				want_world(body_mv, px, want);
				glm_mat4_mulv3(mv_log[helm],
							   (vec3) {8 / 16.0F, 28 / 16.0F, 4 / 16.0F}, 1.0F, hg);
				close_pt("helmet face centre", body, pitch, hg, want);
			}

			// (4b) worn pumpkin: carved face centre (unit block (0.5,0.5,1)).
			draw((float)body, pitch, pumpkin);
			if(worn_calls != 1) {
				fprintf(stderr, "FAIL body %d pitch %+.0f: %d worn draws\n",
						body, pitch, worn_calls);
				failures++;
			} else {
				vec3 px, want, pg;
				beta_point(pitch, 5.0F, px);
				want_world(body_mv, px, want);
				glm_mat4_mulv3(worn_view, (vec3) {.5F, .5F, 1.0F}, 1.0F, pg);
				close_pt("pumpkin carved face", body, pitch, pg, want);
			}
		}

	if(failures) {
		fprintf(stderr, "test_head_pitch_sign: %d failure(s)\n", failures);
		return 1;
	}
	puts("PASS: player head, iron helmet layer and worn pumpkin tilt as Beta "
		 "(pitch +30 down, -30 up, 0 byte-identical) at 8 facings");
	return 0;
}
