/* ci-1101/23: split-screen held maps must not share one live texture.
 *
 * Both split viewports render in the same GX frame. With a single
 * texture_map_live and a single uploaded_id/uploaded_version, P2's upload
 * overwrote the surface while P1's draw was still queued (DCStoreRange +
 * GX_InvalidateTexAll do not wait for the FIFO), so P1 saw P2's map, and the
 * 64 KB conversion ran twice per frame forever. Each viewport now owns its
 * own live surface and its own change gate.
 *
 * Pinned here, PC backend (tex->data is the CPU mirror of the GL texture):
 *   (1) two owners holding different map ids in one frame -> each upload
 *       lands on ITS viewport's texture with that map's pixels, and the two
 *       textures differ;
 *   (2) the next frame re-uploads NEITHER (a scribble on each mirror
 *       survives the second call, so the change gate is per viewport);
 *   (3) a real version change on one map re-uploads only that viewport;
 *   (4) the single-player entry point still targets viewport 0;
 *   (5) texture-pack reload recreates both surfaces and re-uploads;
 *   (6) held-hand gfx_clear_depth() on real OpenGL: close world occlusion,
 *       GUI [0.10, 0.20] survival, split viewport & scissor isolation,
 *       depth-mask & clear-depth value restore, and depth-range [0, 1] reset. */
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks.h"
#include "game/game_state.h"
#include "graphics/render_item.h"
#include "item/items.h"
#include "item/items/item_map.h"
#include "network/client_interface.h"
#include "network/map_data.h"
#include "platform/gfx.h"
#include "platform/texture.h"

static void fill(uint8_t* colors, uint8_t base) {
	/* Explored palette bytes (>= 4) so alpha is 255 and RGB is map-specific. */
	for(unsigned i = 0; i < MAP_DATA_COLORS_SIZE; i++)
		colors[i] = (uint8_t)(4 + ((base + i) % 48));
}

static void expect_pixels(const struct tex_gfx* tex, const uint8_t* colors) {
	static uint8_t expected[128 * 128 * 4];
	item_map_colors_to_rgba(colors, expected);
	assert(tex->data);
	assert(memcmp(tex->data, expected, sizeof(expected)) == 0);
}

int main(void) {
	assert(clin_init());
	blocks_init();
	items_init();
	memset(&gstate, 0, sizeof(gstate));

	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "map live per viewport", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	struct tex_gfx* live[CLIENT_LOCAL_PLAYERS];
	for(unsigned v = 0; v < CLIENT_LOCAL_PLAYERS; v++) {
		live[v] = render_item_map_live_texture(v);
		assert(live[v]);
		assert(tex_gfx_load(live[v], calloc(128 * 128, 4), 128, 128,
			TEX_FMT_RGBA32, false));
	}
	assert(live[0] != live[1]);
	assert(live[0] == &texture_map_live); /* single-player surface unchanged */

	static uint8_t map_a[MAP_DATA_COLORS_SIZE], map_b[MAP_DATA_COLORS_SIZE];
	fill(map_a, 0);
	fill(map_b, 17);
	assert(clin_map_deliver(1, map_a));
	assert(clin_map_deliver(2, map_b));

	/* (1) One frame: P1 holds map 1, P2 holds map 2. */
	assert(render_item_map_upload_viewport(0, 1));
	assert(render_item_map_upload_viewport(1, 2));
	expect_pixels(live[0], map_a);
	expect_pixels(live[1], map_b);
	assert(memcmp(live[0]->data, live[1]->data, 128 * 128 * 4) != 0);

	/* (2) Next frame, nothing changed: neither viewport re-uploads. */
	live[0]->data[0] ^= 0xFF;
	live[1]->data[0] ^= 0xFF;
	uint8_t probe0 = live[0]->data[0], probe1 = live[1]->data[0];
	assert(render_item_map_upload_viewport(0, 1));
	assert(render_item_map_upload_viewport(1, 2));
	assert(live[0]->data[0] == probe0);
	assert(live[1]->data[0] == probe1);

	/* (3) Map 2's pixels change: only viewport 1 re-uploads. */
	fill(map_b, 29);
	assert(clin_map_deliver(2, map_b));
	assert(render_item_map_upload_viewport(0, 1));
	assert(render_item_map_upload_viewport(1, 2));
	assert(live[0]->data[0] == probe0);
	expect_pixels(live[1], map_b);

	/* (4) The single-player entry point is viewport 0, and swapping P1's map
	 * never touches P2's surface. */
	probe1 = live[1]->data[0];
	assert(render_item_map_upload(2));
	expect_pixels(live[0], map_b);
	assert(live[1]->data[0] == probe1);

	/* (5) R5: a texture-pack reload recreates BOTH surfaces zero-filled.
	 * The next frame must re-upload each viewport's unchanged map instead
	 * of drawing blank until its version moves. */
	for(unsigned v = 0; v < CLIENT_LOCAL_PLAYERS; v++) tex_gfx_clear(live[v]);
	uint32_t gen = tex_map_live_generation();
	tex_map_live_init();
	assert(tex_map_live_generation() != gen);
	for(unsigned v = 0; v < CLIENT_LOCAL_PLAYERS; v++) {
		assert(live[v]->data);
		for(unsigned i = 0; i < 128 * 128 * 4; i++) assert(live[v]->data[i] == 0);
	}
	assert(render_item_map_upload_viewport(0, 2));
	assert(render_item_map_upload_viewport(1, 2));
	expect_pixels(live[0], map_b);
	expect_pixels(live[1], map_b);

	for(unsigned v = 0; v < CLIENT_LOCAL_PLAYERS; v++) tex_gfx_clear(live[v]);

	/* (6) Held-hand depth clear (Beta EntityRenderer.java:568-569):
	 * Prove on real OpenGL that (a) without gfx_clear_depth(), a close world
	 * quad at z=0.05 clips a held-hand quad in [0.20, 0.28]; (b) with
	 * gfx_clear_depth(), the held hand in [0.20, 0.90] survives the close
	 * world quad while GUI 3D items in [0.10, 0.20] stay in front; (c) split-
	 * screen viewport isolation never clears the partner half; (d) depth-mask
	 * false still clears & restores; (e) active scissor intersects & restores. */
	glViewport(0, 0, 32, 32);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
	glDepthFunc(GL_LEQUAL);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glClearDepth(1.0);
	glClearColor(0.0F, 0.0F, 1.0F, 1.0F);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	/* Close world quad (tall grass / wall / peer) at NDC z=-0.90 -> depth=0.05. */
	gfx_depth_range(0.0F, 1.0F);
	glColor4ub(0, 255, 0, 255);
	glBegin(GL_QUADS);
	glVertex3f(-1.0F, -1.0F, -0.90F);
	glVertex3f( 1.0F, -1.0F, -0.90F);
	glVertex3f( 1.0F,  1.0F, -0.90F);
	glVertex3f(-1.0F,  1.0F, -0.90F);
	glEnd();

	/* Without clear: held hand in [0.20, 0.28] is clipped by depth=0.05. */
	gfx_depth_range(0.20F, 0.28F);
	glColor4ub(255, 0, 0, 255);
	glBegin(GL_QUADS);
	glVertex3f(-1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F,  1.0F, 0.0F);
	glVertex3f(-1.0F,  1.0F, 0.0F);
	glEnd();
	uint8_t px[4] = {0};
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	assert(px[0] == 0 && px[1] == 255 && px[2] == 0);

	/* With gfx_clear_depth(): color stays green, depth resets to 1.0, and the
	 * held hand in [0.20, 0.90] draws cleanly on top without clipping. */
	gfx_clear_depth();
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	assert(px[0] == 0 && px[1] == 255 && px[2] == 0);
	float zval = 0.0F;
	glReadPixels(16, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &zval);
	assert(zval > 0.99F);
	gfx_depth_range(0.20F, 0.90F);
	glColor4ub(255, 0, 0, 255);
	glBegin(GL_QUADS);
	glVertex3f(-1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F,  1.0F, 0.0F);
	glVertex3f(-1.0F,  1.0F, 0.0F);
	glEnd();
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	assert(px[0] == 255 && px[1] == 0 && px[2] == 0);

	/* GUI 3D item layer [0.10, 0.20] still passes LEQUAL in front of held hand. */
	gfx_depth_range(0.10F, 0.20F);
	glColor4ub(255, 255, 0, 255);
	glBegin(GL_QUADS);
	glVertex3f(-1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F, -1.0F, 0.0F);
	glVertex3f( 1.0F,  1.0F, 0.0F);
	glVertex3f(-1.0F,  1.0F, 0.0F);
	glEnd();
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	assert(px[0] == 255 && px[1] == 255 && px[2] == 0);

	/* Split-screen isolation + depth-mask=false + non-1.0 clear depth + range reset. */
	glDepthMask(GL_TRUE);
	glClearDepth(0.05);
	glClear(GL_DEPTH_BUFFER_BIT);
	glViewport(0, 0, 32, 16); /* bottom half only, scissor off */
	gfx_depth_range(0.20F, 0.90F);
	gfx_write_buffers(true, false, true);
	gfx_clear_depth(); /* must clear to 1.0 even with GL_DEPTH_CLEAR_VALUE==0.05 */
	GLboolean dm = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
	assert(dm == GL_FALSE);
	GLdouble cd = 0.0;
	glGetDoublev(GL_DEPTH_CLEAR_VALUE, &cd);
	assert(cd > 0.04 && cd < 0.06);
	GLdouble dr[2] = {0.0, 0.0};
	glGetDoublev(GL_DEPTH_RANGE, dr);
	assert(dr[0] == 0.0 && dr[1] == 1.0);
	assert(!glIsEnabled(GL_SCISSOR_TEST));
	float z_top = 0.0F, z_bot = 0.0F;
	glReadPixels(16, 24, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_top);
	glReadPixels(16, 8, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_bot);
	assert(z_top < 0.10F && z_bot > 0.99F);

	/* Active scissor narrower than viewport + disjoint scissor: only intersection clears. */
	glDepthMask(GL_TRUE);
	glClearDepth(0.05);
	glClear(GL_DEPTH_BUFFER_BIT);
	glViewport(0, 0, 32, 32);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, 16, 32);
	gfx_clear_depth();
	assert(glIsEnabled(GL_SCISSOR_TEST));
	GLint sb[4] = {0};
	glGetIntegerv(GL_SCISSOR_BOX, sb);
	assert(sb[0] == 0 && sb[1] == 0 && sb[2] == 16 && sb[3] == 32);
	float z_left = 0.0F, z_right = 0.0F;
	glReadPixels(8, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_left);
	glReadPixels(24, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_right);
	assert(z_left > 0.99F && z_right < 0.10F);

	/* Disjoint viewport and scissor: empty intersection clears nothing, no GL error. */
	glClearDepth(0.05);
	glClear(GL_DEPTH_BUFFER_BIT);
	glViewport(0, 0, 16, 32);
	glScissor(16, 0, 16, 32);
	gfx_clear_depth();
	assert(glGetError() == GL_NO_ERROR);
	glReadPixels(8, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_left);
	glReadPixels(24, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z_right);
	assert(z_left < 0.10F && z_right < 0.10F);
	glClearDepth(1.0);

	glfwDestroyWindow(gl);
	glfwTerminate();
	puts("PASS held map + held-hand depth clear (GL occlusion, GUI layer, split isolation)");
	return 0;
}
