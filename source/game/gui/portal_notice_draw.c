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

/* Drawn only while the server waits at a portal checkpoint (the game is
 * paused on this screen), never during play: size-optimized (STACK-0121,
 * the testprof .dol's bss-end ceiling); same C, same picture. */
#if defined(__GNUC__) && !defined(__clang__)
#define NOTICE_DRAW_SMALL __attribute__((noinline, optimize("Os", "no-unroll-loops", "no-peel-loops")))
#else
#define NOTICE_DRAW_SMALL
#endif
NOTICE_DRAW_SMALL void portal_notice_draw(uint32_t token, unsigned views) {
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
	/* PORTAL-NOTICE-PANE (maintainer 2026-12-02): in split-screen only the
	 * travelling player's pane gets the loading screen. Pane 0 is Player 1,
	 * pane 1 Player 2. No traveller named, or both: every pane loads. */
	unsigned who = views == 2 ? portal_notice_travellers(token) & 3u : 0;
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
		if(who && !(who >> view & 1u)) {
			/* Maintainer ruling 2026-12-05: leave the non-travelling player's
			 * pane untouched -- never overwrite it with a "#101010 Player N
			 * is travelling..." wait screen. */
			continue;
		}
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
	gfx_cull_func(MODE_BACK);
	gfx_set_viewport(0, 0, width, height);
	gfx_mode_gui();
}

NOTICE_DRAW_SMALL void portal_notice_draw_rect(uint32_t token, int y0, int h) {
	int width = gfx_width(), height = gfx_height();
	if(h <= 0 || width <= 0 || height <= 0) return;
	if(y0 < 0) { h += y0; y0 = 0; }
	if(y0 >= height || h <= 0) return;
	if(y0 + h > height) h = height - y0;
	bool nether = (token & 1u) != 0;
	const char* title = nether ? "Entering the Nether" : "Leaving the Nether";
	ptime_t now = time_get();
	if(token != s_marker_token) {
		s_marker_token = token;
		s_marker_start = now;
	}
	float elapsed_s = (float)time_diff_ms(s_marker_start, now) / 1000.0F;
	gfx_scissor(true, 0, y0, width, h);
	gfx_texture(true);
	gfx_tint(false);
	gfx_entity_tint(0, 0, 0, 0);
	gfx_cull_func(MODE_NONE);
	gfx_depth_range(0, 1);
	gfx_matrix_texture(false, NULL);
	gfx_set_viewport(0, y0, width, h);
	gfx_mode_gui_viewport(width, h);
	if(texture_nether_background.data || texture_terrain.data)
		lworld_draw_loading_backdrop(nether ? PORTAL_IN : PORTAL_OUT,
									 width, h, elapsed_s, 1);
	if(h >= 240)
		lworld_draw_loading_status(false, width, h, elapsed_s, title,
								   lworld_world_name(), "Building terrain", -1);
	gfx_scissor(false, 0, 0, 0, 0);
	gfx_cull_func(MODE_BACK);
	gfx_set_viewport(0, 0, width, height);
	gfx_mode_gui();
}

NOTICE_DRAW_SMALL void portal_notice_draw_pane(uint32_t token, unsigned views,
											   unsigned view) {
	int height = gfx_height();
	if(views != 2) views = 1;
	if(view >= views) return;
	int view_height = height / (int)views;
	int y0 = (int)view * view_height;
	int h = view + 1 == views ? height - y0 : view_height;
	portal_notice_draw_rect(token, y0, h);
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
