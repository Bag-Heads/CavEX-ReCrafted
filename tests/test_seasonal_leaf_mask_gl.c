/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * SEASONAL-PERF-FIX (2026-11-26): PC parity of the one-quad December leaf
 * lights on the REAL PC pipeline: gfx_setup (the production shader program
 * from resources/), tex_init in December (debug.seasonal_force_date 1215) on
 * the bundled pack, so texture.c itself cuts the atlas, uploads the mask
 * (TEX_FMT_I8_PLANE) and installs it with gfx_tint_mask(mask, &texture_terrain);
 * every texture bind goes through the real gfx_bind_texture, so the mask's
 * enable uniform follows the bound texture exactly as in the game
 * (gfx_tint_mask_apply; nothing is mirrored here). The state setters are the
 * real gfx_* calls. Only the quads are submitted directly, with the
 * production attribute formats (pc/displaylist.c: a_color normalised RGB8 for
 * a tinted list, constant white for an untinted one; a_light two raw bytes),
 * into an offscreen framebuffer, 1 texel = 1 pixel, nearest.
 *
 *   OLD = the parent's draw: a texture with the parent's atlas bytes (the
 *         December atlas with alpha 0 at every mask texel, i.e. the RAW-cell
 *         holes) -- binding it turns the mask off, as the parent had none --
 *         the BAKED cell's quad in an untinted list, then the RAW face,
 *         tinted, at the same depth (Z LEQUAL), each under the alpha test.
 *   NEW = texture_terrain bound (mask on), ONE RAW face, tinted.
 *   G1  OLD == NEW, every pixel of the RAW oak cells (fancy and fast), 16
 *       light levels x 2 lightmaps, 6 tints + the white-foliage case.
 *   G2  the enable uniform follows the bound texture: on with
 *       texture_terrain, off with any other texture, off with no mask.
 *   S   (r3) tex_seasonal_stats: leaf_mask_bytes == width x height and
 *       peak_bytes >= the plane with lights; 0 and no mask on an Off load.
 *   G3  mask SET but a DIFFERENT texture bound (the same atlas bytes in
 *       another texture object): a tinted draw is exactly the unmasked
 *       result (the same draw with no mask installed), and differs from the
 *       masked draw at the light pixels (so the comparison can fail).
 * A GL context that cannot be created is a FAIL with the reason.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cglm/cglm.h"
#include "block/blocks.h"
#include "game/game_state.h"
#include "graphics/texture_atlas.h"
#include "light_brightness.h"
#include "network/client_interface.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "world.h"

extern struct tex_gfx texture_leaf_light_mask; /* platform/texture.c */

/* r4: the test-only upload seam (pc/texture.c, CAVEWII_TESTING) */
extern bool (*tex_test_upload_hook)(enum tex_format type, bool atlas);
static bool s_fail_mask, s_fail_atlas;
static bool upload_hook(enum tex_format type, bool atlas) {
	if(!atlas && type == TEX_FMT_I8_PLANE && s_fail_mask) {
		s_fail_mask = false;
		return false;
	}
	if(atlas && type == TEX_FMT_RGBA16 && s_fail_atlas) {
		s_fail_atlas = false;
		return false;
	}
	return true;
}

static unsigned failures;
static void check(bool c, const char* label) {
	printf("%s %s\n", c ? "ok  " : "FAIL", label);
	if(!c)
		failures++;
}

#define FB 32

/* One quad covering the cell's content 1:1 (texel k -> pixel k), z = 0.
 * tint == NULL: an untinted list (constant white a_color). */
static void quad(const float uv[4], const uint8_t* tint, int light) {
	static const float pos[4][3] = {{0, 0, 0}, {16, 0, 0}, {16, 16, 0}, {0, 16, 0}};
	float tc[4][2] = {{uv[0], uv[1]}, {uv[2], uv[1]}, {uv[2], uv[3]}, {uv[0], uv[3]}};
	uint8_t col[4][3], lt[4][2];
	for(int v = 0; v < 4; v++) {
		lt[v][0] = (uint8_t)(light & 15);
		lt[v][1] = (uint8_t)(light >> 4);
		if(tint)
			memcpy(col[v], tint, 3);
	}
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(2);
	glEnableVertexAttribArray(3);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, pos);
	glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, tc);
	glVertexAttribPointer(3, 2, GL_UNSIGNED_BYTE, GL_FALSE, 0, lt);
	if(tint) {
		glEnableVertexAttribArray(1);
		glVertexAttribPointer(1, 3, GL_UNSIGNED_BYTE, GL_TRUE, 0, col);
	} else {
		glDisableVertexAttribArray(1);
		glVertexAttrib4f(1, 1.0f, 1.0f, 1.0f, 1.0f);
	}
	glDrawArrays(GL_QUADS, 0, 4);
	glDisableVertexAttribArray(0);
	glDisableVertexAttribArray(1);
	glDisableVertexAttribArray(2);
	glDisableVertexAttribArray(3);
}

static void clear(void) {
	glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
	glClearDepth(1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void read_cell(uint8_t* out) {
	glFinish();
	glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

static GLint prog;
static int mask_uniform(void) {
	GLint v = -1;
	glGetUniformiv((GLuint)prog, glGetUniformLocation((GLuint)prog, "enable_tint_mask"), &v);
	return v;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	putenv("CAVEWII_HEADLESS=1"); /* pc/gfx.c: hidden window */
	dict_entity_init(gstate.entities);
	if(!clin_init())
		return 2;
	world_create(&gstate.world);
	blocks_init();
	gstate.config_user.root = json_value_init_object();
	JSON_Object* cfg = json_value_get_object(gstate.config_user.root);
	json_object_dotset_string(cfg, "paths.texturepack", "assets");
	json_object_dotset_number(cfg, "debug.seasonal_force_date", 1215);
	if(!gfx_setup()) {
		check(false, "G0 GL: gfx_setup failed (no GL on this host): PC parity unproven");
		return 1;
	}
	bool tex_ok = tex_init();
	printf("     tex_init on the bundled pack, December: %s\n", tex_ok ? "ok" : "partial");
	size_t w = texture_terrain.width, h = texture_terrain.height;
	const uint8_t* mask = texture_leaf_light_mask.data;
	check(texture_terrain.data && tex_atlas_leaf_lights() && mask
			  && texture_leaf_light_mask.width == w && texture_leaf_light_mask.height == h
			  && texture_leaf_light_mask.data_bytes == w * h,
		  "G0 setup: December atlas + its one-byte-per-pixel light mask installed by tex_init");
	if(!texture_terrain.data || !mask)
		return 1;
	/* S (r3): the seasonal stats count the mask */
	const struct tex_seasonal_stats st = *tex_seasonal_stats();
	printf("     S: leaf_mask_bytes %zu, seasonal peak_bytes %zu, atlas %zux%zu\n",
		   st.leaf_mask_bytes, st.peak_bytes, w, h);
	check(st.leaf_mask_bytes == w * h,
		  "S December + lights: tex_seasonal_stats leaf_mask_bytes == atlas width x height");
	check(st.peak_bytes >= w * h,
		  "S December + lights: seasonal peak_bytes includes the mask plane (>= width x height)");
	glGetIntegerv(GL_CURRENT_PROGRAM, &prog);

	/* the parent's atlas bytes: a hole at every mask texel */
	uint8_t* par = malloc(w * h * 4);
	uint8_t* same = malloc(w * h * 4);
	memcpy(par, texture_terrain.data, w * h * 4);
	memcpy(same, texture_terrain.data, w * h * 4);
	size_t holes = 0;
	for(size_t i = 0; i < w * h; i++)
		if(mask[i]) {
			par[i * 4 + 3] = 0;
			holes++;
		}
	struct tex_gfx t_par = {0}, t_same = {0};
	check(holes > 0 && tex_gfx_load(&t_par, par, w, h, TEX_FMT_RGBA32, false)
			  && tex_gfx_load(&t_same, same, w, h, TEX_FMT_RGBA32, false),
		  "G0 setup: parent-atlas and same-bytes textures uploaded");

	GLuint fbo, rb_c, rb_d;
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glGenRenderbuffers(1, &rb_c);
	glBindRenderbuffer(GL_RENDERBUFFER, rb_c);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, FB, FB);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb_c);
	glGenRenderbuffers(1, &rb_d);
	glBindRenderbuffer(GL_RENDERBUFFER, rb_d);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, FB, FB);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb_d);
	check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "G0 GL: offscreen target complete");
	glViewport(0, 0, FB, FB);

	/* the chunk pass state, through the real setters */
	mat4 proj, ident;
	glm_ortho(0, FB, 0, FB, -1, 1, proj);
	glm_mat4_identity(ident);
	gfx_matrix_projection(proj, false);
	gfx_matrix_modelview(ident);
	gfx_matrix_texture(false, NULL);
	gfx_texture(true);
	gfx_lighting(true);
	gfx_alpha_test(true);
	gfx_fog(false);
	gfx_entity_tint(0, 0, 0, 0);
	gfx_blending(MODE_OFF);
	gfx_write_buffers(true, true, true);
	gfx_depth_func(MODE_LEQUAL);
	gfx_cull_func(MODE_NONE);

	static const enum tex_atlas_entry raws[2] = {TEXAT_LEAVES_OAK_RAW, TEXAT_LEAVES_OAK_FAST_RAW};
	static const enum tex_atlas_entry bakeds[2] = {TEXAT_LEAVES_OAK, TEXAT_LEAVES_OAK_FAST};
	float uvr[2][4], uvb[2][4];
	size_t lights_in[2] = {0, 0};
	for(int c = 0; c < 2; c++) {
		if(!tex_atlas_tile_uv(w, h, tex_atlas_lookup(raws[c]), uvr[c])
		   || !tex_atlas_tile_uv(w, h, tex_atlas_lookup(bakeds[c]), uvb[c]))
			return 1;
		size_t x0 = (size_t)(uvr[c][0] * w + 0.5f), y0 = (size_t)(uvr[c][1] * h + 0.5f);
		for(size_t y = 0; y < 16; y++)
			for(size_t x = 0; x < 16; x++)
				if(mask[(y0 + y) * w + x0 + x])
					lights_in[c]++;
	}
	printf("     light texels in the RAW cells: fancy %zu, fast %zu (atlas %zux%zu)\n",
		   lights_in[0], lights_in[1], w, h);
	check(lights_in[0] > 0 && lights_in[1] > 0, "G0 setup: both RAW oak cells carry lights");

	static const uint8_t tints[][3] = {{255, 255, 255}, {72, 181, 24}, {174, 164, 42},
		{255, 0, 128}, {0, 0, 0}, {119, 171, 47}};
	const size_t nt = sizeof tints / sizeof tints[0];
	size_t draws = 0, bad = 0, texels = 0;
	uint8_t a[16 * 16 * 4], b[16 * 16 * 4], cc[16 * 16 * 4];
	for(int d = 0; d < 2; d++) {
		if(d == 0)
			gfx_update_light(1.0f, 0.0f, 0.0f, light_lookup_overworld);
		else
			gfx_update_light(0.2f, 0.6f, 0.3f, light_lookup_overworld);
		for(int c = 0; c < 2; c++)
			for(int li = 0; li < 256; li += 17) /* torch = sky = 0..15 */
				for(size_t ti = 0; ti <= nt; ti++) {
					const uint8_t* tint = ti < nt ? tints[ti] : NULL; /* NULL: white foliage */
					clear(); /* OLD */
					gfx_bind_texture(&t_par);
					quad(uvb[c], NULL, li);
					quad(uvr[c], tint, li);
					read_cell(a);
					clear(); /* NEW */
					gfx_bind_texture(&texture_terrain);
					quad(uvr[c], tint, li);
					read_cell(b);
					draws++;
					for(int k = 0; k < 256; k++) {
						texels++;
						if(memcmp(a + k * 4, b + k * 4, 4)) {
							if(bad < 6)
								printf("     MISMATCH cell %d light %d tint %zu pixel (%d,%d): old %u,%u,%u new %u,%u,%u\n",
									   c, li, ti, k % 16, k / 16, a[k * 4], a[k * 4 + 1], a[k * 4 + 2],
									   b[k * 4], b[k * 4 + 1], b[k * 4 + 2]);
							bad++;
						}
					}
				}
	}
	printf("     G1: %zu draws, %zu pixels compared, %zu mismatches\n", draws, texels, bad);
	check(draws > 0 && bad == 0,
		  "G1 PC GL (real pipeline): one RAW face + mask == the parent's baked + RAW (hole) quads, pixel for pixel (fancy + fast, 16 light levels x 2 lightmaps, 6 tints + white foliage)");

	/* G2: the enable uniform follows the bound texture */
	gfx_bind_texture(&texture_terrain);
	int on_terrain = mask_uniform();
	gfx_bind_texture(&t_same);
	int on_other = mask_uniform();
	gfx_bind_texture(&texture_terrain);
	int on_again = mask_uniform();
	gfx_tint_mask(NULL, NULL);
	gfx_bind_texture(&texture_terrain);
	int on_none = mask_uniform();
	gfx_tint_mask(&texture_leaf_light_mask, &texture_terrain);
	gfx_bind_texture(&texture_terrain);
	int on_restored = mask_uniform();
	printf("     enable_tint_mask: terrain %d, other %d, terrain %d, no mask %d, restored %d\n",
		   on_terrain, on_other, on_again, on_none, on_restored);
	check(on_terrain == 1 && on_other == 0 && on_again == 1 && on_none == 0 && on_restored == 1,
		  "G2 the mask is on only while its atlas (texture_terrain) is bound, off with any other texture or none");

	/* G3: mask set, a DIFFERENT texture bound -> the unmasked result */
	gfx_update_light(1.0f, 0.0f, 0.0f, light_lookup_overworld);
	size_t bad3 = 0, differs = 0;
	for(int c = 0; c < 2; c++)
		for(size_t ti = 1; ti < nt; ti++) { /* non-white tints: masked != unmasked */
			clear(); /* mask set, other texture with the same bytes */
			gfx_bind_texture(&t_same);
			quad(uvr[c], tints[ti], 255);
			read_cell(a);
			gfx_tint_mask(NULL, NULL); /* no mask at all */
			clear();
			gfx_bind_texture(&texture_terrain);
			quad(uvr[c], tints[ti], 255);
			read_cell(b);
			gfx_tint_mask(&texture_leaf_light_mask, &texture_terrain);
			clear(); /* masked */
			gfx_bind_texture(&texture_terrain);
			quad(uvr[c], tints[ti], 255);
			read_cell(cc);
			if(memcmp(a, b, sizeof a))
				bad3++;
			if(memcmp(a, cc, sizeof a))
				differs++;
		}
	printf("     G3: %zu of %zu draws differ from the unmasked result; %zu differ from the masked one\n",
		   bad3, 2 * (nt - 1), differs);
	check(bad3 == 0 && differs == 2 * (nt - 1),
		  "G3 mask set but another texture bound: a tinted draw == the unmasked result exactly (and != the masked draw)");

	tex_gfx_clear(&t_par);
	tex_gfx_clear(&t_same);
	/* S (r3): an Off load has no mask and reports none */
	json_object_dotset_number(cfg, "debug.seasonal_force_date", 615);
	(void)tex_init();
	check(tex_seasonal_stats()->leaf_mask_bytes == 0 && !texture_leaf_light_mask.data
			  && !tex_atlas_leaf_lights(),
		  "S Off (0615): leaf_mask_bytes == 0 and no mask texture");
	/* S (r4): leaf_mask_bytes reports what is on screen after every load,
	 * a refused one included */
	tex_test_upload_hook = upload_hook;
	json_object_dotset_number(cfg, "debug.seasonal_force_date", 1215);
	bool ok_a = tex_init();
	size_t a_bytes = texture_terrain.width * texture_terrain.height;
	check(ok_a && tex_seasonal_stats()->leaf_mask_bytes == a_bytes && texture_leaf_light_mask.data,
		  "S pair A (assets, December): leaf_mask_bytes == w*h");
	json_object_dotset_string(cfg, "paths.texturepack", "packs/isabella-ii");
	s_fail_mask = true;
	bool ok_b = tex_init();
	printf("     S: B with its mask refused: tex_init %d, leaf_mask_bytes %zu, mask %p\n", (int)ok_b,
		   tex_seasonal_stats()->leaf_mask_bytes, (void*)texture_leaf_light_mask.data);
	check(ok_b && !s_fail_mask && tex_seasonal_stats()->leaf_mask_bytes == 0 && !texture_leaf_light_mask.data,
		  "S B's mask upload refused: the load succeeds and leaf_mask_bytes == 0 (no mask on screen)");
	json_object_dotset_string(cfg, "paths.texturepack", "assets");
	ok_a = tex_init();
	json_object_dotset_string(cfg, "paths.texturepack", "packs/isabella-ii");
	s_fail_atlas = true;
	ok_b = tex_init();
	printf("     S: B with its atlas refused: tex_init %d, leaf_mask_bytes %zu (A's %zu)\n", (int)ok_b,
		   tex_seasonal_stats()->leaf_mask_bytes, a_bytes);
	check(ok_a && !ok_b && !s_fail_atlas && tex_seasonal_stats()->leaf_mask_bytes == a_bytes
			  && texture_leaf_light_mask.data,
		  "S B's atlas upload refused: the load fails and leaf_mask_bytes == A's mask (still on screen)");
	tex_test_upload_hook = NULL;
	if(failures) {
		printf("test_seasonal_leaf_mask_gl: %u FAILED\n", failures);
		return 1;
	}
	puts("PASS test_seasonal_leaf_mask_gl");
	return 0;
}
