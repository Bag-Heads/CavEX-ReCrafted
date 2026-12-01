/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later. */
#include "portal_notice.h"
#include "screen_load_world.h"
#include "../../graphics/gui_util.h"
#include "../../platform/gfx.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"

/* UI card 12: the marker's clock. Main-thread presentation statics only: the
 * episode starts at the first frame drawn for a checkpoint token; time_get()
 * is the only clock (never a world/server tick), so the marker moves on
 * every frame main presents while the server waits at its checkpoint. */
static uint32_t s_marker_token;
static ptime_t s_marker_start;

void portal_notice_draw(uint32_t token, unsigned views) {
	int width = gfx_width(), height = gfx_height();
	if(views != 2) views = 1;
	int view_height = height / (int)views;
	bool nether = (token & 1u) != 0;
	const char* title = nether ? "Entering the Nether" : "Leaving the Nether";
	ptime_t now = time_get();
	if(token != s_marker_token) {
		s_marker_token = token;
		s_marker_start = now;
	}
	float elapsed_s = (float)time_diff_ms(s_marker_start, now) / 1000.0F;
	gfx_scissor(false, 0, 0, 0, 0);
	gfx_texture(true);
	gfx_tint(false);
	gfx_entity_tint(0, 0, 0, 0);
	gfx_cull_func(MODE_NONE);
	gfx_depth_range(0, 1);
	gfx_matrix_texture(false, NULL);
	for(unsigned view = 0; view < views; view++) {
		int y0 = (int)view * view_height;
		int h = view + 1 == views ? height - y0 : view_height;
		gfx_set_viewport(0, y0, width, h);
		gfx_mode_gui_viewport(width, h);
		/* The same scene the portal loading screen shows next (no flash):
		 * the resident Nether picture, else the active pack's netherrack
		 * cell from the resident terrain atlas. Nothing is loaded here. */
		if(texture_nether_background.data || texture_terrain.data)
			lworld_draw_loading_backdrop(nether ? PORTAL_IN : PORTAL_OUT,
										 width, h, elapsed_s, 1);
		/* LoadingScreenRenderer:111-113, -1 progress: no invented bar. The
		 * locked column: heading, the world name latched on main before the
		 * checkpoint (lworld_world_name: a static buffer written only by
		 * main's lworld_set_world_path), stage "Building terrain" (maintainer
		 * 2026-11-06) and the moving marker; no percent (ruling 2026-11-19).
		 * No tip: picking one would advance tip state at the checkpoint. */
		lworld_draw_loading_status(false, width, h, elapsed_s, title,
								   lworld_world_name(), "Building terrain", -1);
	}
	gfx_set_viewport(0, 0, width, height);
	gfx_mode_gui();
}

bool portal_notice_frame(unsigned views) {
#if CW_TEST_PROFILES
	portal_notice_pump(); /* PRESENT-FIX: telemetry row hand-over, test builds */
#endif
	uint32_t token = portal_notice_active();
	if(!token) return false;
	/* Main owns GX. Retire/present the previous frame before painting this
	 * one; neither operation visits client/server state or drains an RPC. */
	float gpu, vi;
	gfx_flip_buffers(&gpu, &vi);
	portal_notice_draw(token, views);
	gfx_frame_notice(token);
	gfx_finish(true);
	return true;
}
