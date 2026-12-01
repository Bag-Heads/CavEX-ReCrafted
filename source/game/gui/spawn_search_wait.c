/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

/* R3: the main thread's idle while the server thread runs the new-world
 * spawn search (server_local_create_spawns): pet the watchdog and present a
 * frame saying what is happening, at most every 66 ms like the boot gate's
 * loader service (main.c BOOT_GATE_PRESENT_MS). Headless just yields. Lives
 * in its own translation unit because the front-end screen rigs link
 * screen_select_world.c without the watchdog, loading_notice or gfx; they
 * see this symbol as a NULL weak reference and the create flow then sleeps
 * between polls. */

#include "spawn_search_wait.h"

#include <stdio.h>

#include "../../graphics/gui_util.h"
#include "../../platform/gfx.h"
#include "../../platform/thread.h"
#include "../../platform/time.h"
#include "../../platform/watchdog.h"
#include "../../item/item_types.h"
#include "frontend_presentation.h"
#include "loading_indicator.h"
#include "loading_notice.h"

/* hw1030n: a long Beta walk (seed 22: 39-218+ chunks) sat here with no
 * telemetry heartbeat, so the collector called a busy search a 5 s hang.
 * main.c registers its normal heartbeat (and the probe count) here; the
 * idle offers it every 250 ms and main applies its usual 1 s cadence to its
 * own heartbeat clock. Unregistered = the old path. */
static void (*s_heartbeat)(void);
static bool (*s_progress)(uint32_t* probes);

void spawn_search_wait_set_hooks(void (*heartbeat)(void),
								 bool (*progress)(uint32_t* probes)) {
	s_heartbeat = heartbeat;
	s_progress = progress;
}

static void (*s_tip)(int width, int height);
void spawn_search_wait_set_tip(void (*paint)(int width, int height)) {
	s_tip = paint;
}

/* UI card 12 (bK-spawn.png): the line sits on the locked loading column's
 * stage row with the moving activity marker at its left; the words are
 * unchanged. The marker steps on time_get() from the first painted frame
 * of this search (main thread only; no heap, no texture). */
static ptime_t s_paint_start;
static bool s_paint_started;

static void spawn_search_wait_paint(void* user) {
	/* UI card 12 r2 (lead P2-4, bK-spawn.png): the heading "Finding a spawn
	 * point" with the compass item icon (resident items atlas), the new
	 * world's name under it (grey, fitted), and on the stage row the moving
	 * marker + the probe count ("N areas checked"; the probes are chunks the
	 * Beta walk loaded). `user` is the world's display name or NULL. */
	const char* name = user;
	char line[64];
	uint32_t probes = 0;
	bool searching = s_progress && s_progress(&probes);
	if(searching && probes > 0)
		snprintf(line, sizeof line, "%u areas checked", (unsigned)probes);
	else
		snprintf(line, sizeof line, "Checking areas");
	const ptime_t now = time_get();
	if(!s_paint_started || !searching) {
		s_paint_start = now;
		s_paint_started = searching;
	}
	struct loading_column c;
	loading_column_layout(gfx_width(), gfx_height(), &c);
	struct item_data compass = {.id = ITEM_COMPASS, .durability = 0, .count = 1};
	gutil_draw_item_sized(&compass, c.icon_x, c.icon_y,
		LOADING_COLUMN_ICON_SIZE, 0);
	gutil_text(c.head_x, c.heading_y, "Finding a spawn point", c.heading_size,
			   true);
	if(name && name[0]) {
		char fitted[64];
		fep_text_fit(fitted, sizeof fitted, name, c.text_size,
			c.x + c.width - c.head_x);
		gutil_text_rgb(c.head_x, c.name_y, fitted, c.text_size, true, 0xC0,
			0xC0, 0xC0);
	}
	struct loading_indicator ind;
	loading_marker_layout(c.x, c.stage_y + 5,
		(float)time_diff_ms(s_paint_start, now) / 1000.0F, &ind);
	gfx_texture(false);
	for(int k = 0; k < LOADING_INDICATOR_SQUARES; k++) {
		const struct loading_indicator_square* q = &ind.squares[k];
		const int b = LOADING_INDICATOR_BORDER;
		unsigned rgb = k == ind.lit ? LOADING_INDICATOR_LIT_RGB
									: LOADING_INDICATOR_UNLIT_RGB;
		gutil_texquad_col(q->x - b, q->y - b, 0, 0, 0, 0, q->size + 2 * b,
						  q->size + 2 * b,
						  (LOADING_INDICATOR_BORDER_RGB >> 16) & 0xFF,
						  (LOADING_INDICATOR_BORDER_RGB >> 8) & 0xFF,
						  LOADING_INDICATOR_BORDER_RGB & 0xFF, 255);
		gutil_texquad_col(q->x, q->y, 0, 0, 0, 0, q->size, q->size,
						  (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF,
						  255);
	}
	gfx_texture(true);
	gutil_text(c.x + LOADING_MARKER_TEXT_DX, c.stage_y, line, c.text_size,
			   true);
	/* wave 2b: the tip card under the column once the search has lasted
	 * the tips' own delay (most searches end before it) */
	if(s_tip && searching)
		s_tip(gfx_width(), gfx_height());
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Capture harness only: one spawn frame painted into the current frame. */
void spawn_search_wait_test_paint(void* user);
void spawn_search_wait_test_paint(void* user) { spawn_search_wait_paint(user); }
#endif

void spawn_search_wait_idle(void* user) {
	static ptime_t last, last_hb;
	static bool have_last, have_hb;
	watchdog_heartbeat();
	const ptime_t now = time_get();
	if(s_heartbeat && (!have_hb || time_diff_ms(last_hb, now) >= 250)) {
		last_hb = now;
		have_hb = true;
		s_heartbeat();
	}
	if(!have_last || time_diff_ms(last, now) >= 66) {
		last = now;
		have_last = true;
		if(loading_notice_present_next(spawn_search_wait_paint, user) < 0)
			thread_msleep(1); /* headless */
	} else
		thread_msleep(1);
}
