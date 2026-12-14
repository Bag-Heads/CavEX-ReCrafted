/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later.
 * DYE-ICON: manual native PC visual proxy, not CTest or hardware acceptance.
 * Run from repo root: test_dye_icon_capture OUTPUT.png [pack_path]
 * Draws the 16 dye stacks (damage 0..15) with the production GUI item path
 * (gutil_draw_item -> renderItem) and reads the actual OpenGL framebuffer.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "block/blocks.h"
#include "game/game_state.h"
#include "graphics/gui_util.h"
#include "graphics/render_item.h"
#include "item/items.h"
#include "lodepng/lodepng.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#ifndef CW_BUILD_ID
#define CW_BUILD_ID "unstamped"
#endif
int main(int argc, char** argv) {
	assert(argc >= 2);
	gstate.config_user.root = json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
		"paths.texturepack", argc > 2 ? argv[2] : "assets");
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), 640, 480);
	glfwPollEvents();
	assert(tex_init());
	blocks_init();
	items_init();
	render_item_init();
	gfx_write_buffers(true, true, true);
	gfx_clear_buffers(0x40, 0x40, 0x40);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	gfx_mode_gui();
	gutil_text(16, 40, "Dye stacks, damage 0..15 (GUI item path)", 16, true);
	for(int d = 0; d < 16; d++) {
		int x = 24 + (d % 8) * 76, y = 110 + (d / 8) * 150;
		struct item_data stack = {.id = ITEM_DYE, .count = 1,
								  .durability = (uint16_t)d};
		char num[8];
		snprintf(num, sizeof num, "%d", d);
		gutil_text(x, y - 22, num, 16, true);
		gutil_draw_item(&stack, x, y, 1);
		const char* name = item_display_name(&stack);
		gutil_text(x - 20, y + 40 + (d % 2) * 12, name ? name : "?", 8, true);
	}
	gutil_text(4, gfx_height() - 10, "PC proxy " CW_BUILD_ID, 8, true);
	size_t w, h;
	uint8_t* px = malloc(640 * 480 * 4);
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert(w == 640 && h == 480);
	gfx_finish(true);
	assert(lodepng_encode32_file(argv[1], px, (unsigned)w, (unsigned)h) == 0);
	free(px);
	printf("wrote %s stamp=%s\n", argv[1], CW_BUILD_ID);
	return 0;
}
