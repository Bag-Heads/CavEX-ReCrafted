/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 * Native GL fixture: the reference block row through production block/particle
 * renderers. This is a visual proxy, not a normal-play or Wii acceptance run.
 */
#include "block/blocks.h"
#include "game/client_display_tick.h"
#include "game/client_spawner.h"
#include "game/game_state.h"
#include "graphics/gui_util.h"
#include "graphics/render_block.h"
#include "graphics/render_entity.h"
#include "lodepng/lodepng.h"
#include "parson/parson.h"
#include "particle.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef CW_BUILD_ID
#define CW_BUILD_ID "unstamped"
#endif

static bool read_block(void* ctx, w_coord_t x, w_coord_t y, w_coord_t z,
					   struct block_data* out) {
	*out = world_get_block(ctx, x, y, z);
	return true;
}

static void emit(struct displaylist* list, int x, int y, int z) {
	static const int offsets[6][3]
		= {{0, 1, 0}, {0, -1, 0}, {-1, 0, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, 1}};
	struct block_data b = world_get_block(&gstate.world, x, y, z), neighbors[6];
	for(int s = 0; s < 6; s++)
		neighbors[s] = world_get_block(&gstate.world, x + offsets[s][0],
									   y + offsets[s][1], z + offsets[s][2]);
	struct block_info self = {.block = &b,
							  .neighbours = neighbors,
							  .x = x,
							  .y = y,
							  .z = z,
							  .get_block = read_block,
							  .get_block_ctx = &gstate.world};
	uint8_t lights[24];
	memset(lights, 255, sizeof(lights));
	for(int s = 0; s < 6; s++) {
		struct block_info other = {.block = &neighbors[s],
								   .x = x + offsets[s][0],
								   .y = y + offsets[s][1],
								   .z = z + offsets[s][2]};
		blocks[b.type]->renderBlock(list, &self, s, &other, lights, false);
	}
}

int main(int argc, char** argv) {
	assert(argc == 3);
	blocks_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	gstate.config_user.root = json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
							  "paths.texturepack", "texturepacks/beta-1.7.3");
	assert(gfx_setup());
	glfwHideWindow(glfwGetCurrentContext());
	assert(tex_init());
	render_entity_init();
	gfx_update_light(1.0F, 0.0F, 0.0F, world_dimension_light(&gstate.world));
	/* Daylit air supplies real particle light samples in this fixture. */
	for(int x = 2; x <= 11; x++)
		for(int y = 0; y <= 5; y++)
			for(int z = -4; z <= 3; z++)
				world_set_block(
					&gstate.world, x, y, z,
					(struct block_data) {.type = BLOCK_AIR, .sky_light = 15},
					false);
	uint8_t row[] = {BLOCK_PORTAL, BLOCK_MOSSY_COBBLE, BLOCK_MOB_SPAWNER,
					 BLOCK_STONE, BLOCK_PUMPKIN_LIT};
	for(int x = 3; x <= 9; x++)
		for(int z = 0; z <= 3; z++) {
			world_set_block(&gstate.world, x, 0, z,
							(struct block_data) {.type = BLOCK_PLANKS}, false);
			for(int y = 1; y <= 3; y++)
				world_set_block(&gstate.world, x, y, 2,
								(struct block_data) {.type = BLOCK_COBBLESTONE},
								false);
		}
	for(int i = 0; i < 5; i++)
		world_set_block(&gstate.world, 8 - i, 1, 0,
						(struct block_data) {
							.type = row[i], .metadata = 2, .sky_light = 15},
						false);
	client_spawner_apply(&gstate.world, 6, 1, 0, "Pig", 20, 0);
	/* A neighbour outside the displayed row selects the X-oriented pane. */
	world_set_block(&gstate.world, 9, 1, 0,
					(struct block_data) {.type = BLOCK_PORTAL}, false);
	struct displaylist solid, portal;
	displaylist_init(&solid, 2048, 9);
	displaylist_init(&portal, 24, 9);
	for(int x = 3; x <= 9; x++) {
		for(int z = 0; z <= 3; z++)
			emit(&solid, x, 0, z);
		for(int y = 1; y <= 3; y++)
			emit(&solid, x, y, 2);
	}
	for(int i = 1; i < 5; i++)
		emit(&solid, 8 - i, 1, 0);
	emit(&portal, 8, 1, 0);
	displaylist_finalize(&solid, (uint16_t)(solid.index / 22));
	displaylist_finalize(&portal, (uint16_t)(portal.index / 22));
	vec3 eye = {6.2F, 2.8F, -6.0F}, target = {6.4F, 1.6F, 0.5F};
	mat4 view, projection;
	glm_lookat(eye, target, (vec3) {0, 1, 0}, view);
	glm_perspective(glm_rad(45), (float)gfx_width() / gfx_height(), .1F, 100,
					projection);
	particle_init();
	particle_set_camera(eye);
	gstate.rand_src.seed = 12345;
	struct camera camera = {.x = 6.2F, .y = 2.8F, .z = -6};
	glm_mat4_copy(view, camera.view);
	gstate.players[0].camera = camera;
	for(int frame = 0; frame < 2; frame++) {
		for(int tick = 0; tick < 8; tick++) {
			portal_fx_anim_tick();
			particle_update();
			client_spawner_tick(&gstate.world);
			for(int i = 0; i < 4; i++) {
				float r[7];
				for(int j = 0; j < 7; j++)
					r[j] = rand_gen_flt(&gstate.rand_src);
				vec3 p, v;
				portal_display_pos(8, 1, 0, true, r, i & 1 ? 1 : -1, p, v);
				particle_generate_portal(p, v);
			}
		}
		gfx_mode_world();
		gfx_clear_buffers(40, 40, 48);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		gfx_matrix_projection(projection, true);
		gfx_matrix_modelview(view);
		gfx_lighting(false);
		gfx_fog(false);
		gfx_cull_func(MODE_NONE);
		gfx_alpha_test(true);
		gfx_blending(MODE_OFF);
		gfx_bind_texture(&texture_terrain);
		displaylist_render(&solid);
		portal_fx_anim_prepare(0);
		gfx_bind_texture(&texture_anim);
		gfx_alpha_test(false);
		gfx_blending(MODE_BLEND);
		displaylist_render(&portal);
		gfx_alpha_test(true);
		gfx_blending(MODE_OFF);
		entities_client_render(gstate.entities, &camera, .5F);
		particle_render(view, eye, .5F);
		gfx_mode_gui();
		gutil_text(4, 4, "SPAWNER PC renderer fixture | " CW_BUILD_ID, 8, true);
		char identity[128];
		snprintf(identity, sizeof(identity), "Capture executable SHA256: %.16s",
				 argv[2]);
		gutil_text(4, 14, identity, 8, true);
		gutil_text(
			4, gfx_height() - 20,
			"Spawner/portal candidate; native GL proxy, hardware unconfirmed",
			8, true);
		gutil_text(4, gfx_height() - 10,
				   "Portal / mossy cobble / spawner / stone / jack-o-lantern",
				   8, true);
		glFinish();
		size_t w, h;
		uint8_t* px = malloc(gfx_width() * gfx_height() * 4);
		assert(px);
		gfx_copy_framebuffer(px, &w, &h);
		char path[1024];
		snprintf(path, sizeof(path), "%s/spawner-row-%d.png", argv[1], frame);
		assert(!lodepng_encode32_file(path, px, (unsigned)w, (unsigned)h));
		free(px);
		printf("wrote %s\n", path);
	}
	gfx_mode_world();
	gfx_matrix_projection(projection, true);
	gfx_matrix_modelview(view);
	glFinish();
	ptime_t t0 = time_get();
	for(int n = 0; n < 1000; n++)
		entities_client_render(gstate.entities, &camera, .5F);
	ptime_t submitted = time_get();
	glFinish();
	ptime_t finished = time_get();
	printf("1000 one-spawner draws: submit %.3f us/draw; including finish %.3f "
		   "us/draw; model cache %zu bytes\n",
		   time_diff_s(t0, submitted) * 1000.0F,
		   time_diff_s(t0, finished) * 1000.0F, client_spawner_model_bytes());
	return 0;
}
