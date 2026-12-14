/* Copyright (c) 2026 CaveWii_v2 contributors.
 * Manual native PC visual proxy, not CTest or hardware acceptance.
 * Run from repo root: test_portal_notice_capture OUTPUT_DIR [pack_path]
 * Draws production notice code and reads its actual OpenGL framebuffer.
 */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "game/game_state.h"
#include "game/gui/portal_notice.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "platform/thread.h"
#ifndef CW_BUILD_ID
#define CW_BUILD_ID "unstamped"
#endif
static bool entering;
/* PORTAL-NOTICE-PANE: the split captures name one traveller, Player 1 (top)
 * for "entering" and Player 2 (bottom) for "leaving"; full screen names none. */
static unsigned travellers;
static uint32_t finish;
static void* checkpoint(void* unused) {
	(void)unused;
	uint32_t token = portal_notice_begin_for(entering, travellers);
	while(!__atomic_load_n(&finish, __ATOMIC_ACQUIRE)) thread_msleep(1);
	portal_notice_end(token);
	return NULL;
}
int main(int argc, char** argv) {
	assert(argc >= 2);
	gstate.config_user.root = json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
		"paths.texturepack", argc > 2 ? argv[2] : "texturepacks/beta-1.7.3");
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), 640, 480);
	glfwPollEvents();
	assert(tex_init());
	portal_notice_enable(true);
	for(unsigned halves = 1; halves <= 2; halves++) {
		for(unsigned direction = 0; direction < 2; direction++) {
			entering = direction == 0;
			travellers = halves == 2 ? PORTAL_NOTICE_PLAYER(direction) : 0;
			__atomic_store_n(&finish, 0, __ATOMIC_RELEASE);
			uint32_t late = portal_notice_late_count();
			struct thread worker;
			assert(thread_create(&worker, checkpoint, NULL, 64));
			uint32_t token;
			while(!(token = portal_notice_active())) thread_msleep(1);
			assert(portal_notice_frame(halves));
			gfx_write_buffers(true, true, true);
			gfx_clear_buffers(0, 0, 0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			gfx_matrix_texture(false, NULL);
			gfx_mode_gui();
			portal_notice_draw(token, halves);
			/* Label is evidence metadata outside the claimed Beta two lines. */
			gfx_mode_gui();
			gutil_text(4, gfx_height() - 10, "PC proxy " CW_BUILD_ID, 8, true);
			size_t w, h;
			uint8_t* px = malloc(640 * 480 * 4);
			assert(px);
			gfx_copy_framebuffer(px, &w, &h);
			assert(w == 640 && h == 480);
			char file[1024];
			snprintf(file, sizeof(file), "%s/portal-%s-%u.png", argv[1],
				entering ? "entering" : "leaving", halves);
			gfx_frame_notice(token);
			gfx_finish(true);
			assert(lodepng_encode32_file(file, px, (unsigned)w, (unsigned)h) == 0);
			free(px);
			__atomic_store_n(&finish, 1, __ATOMIC_RELEASE);
			thread_join(&worker);
			assert(portal_notice_active() == 0);
			assert(portal_notice_late_count() == late);
			printf("wrote %s stamp=%s\n", file, CW_BUILD_ID);
		}
	}
	portal_notice_enable(false);
	return 0;
}

