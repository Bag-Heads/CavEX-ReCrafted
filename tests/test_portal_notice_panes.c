/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later.
 * PORTAL-NOTICE-PANE: which split pane draws what while a portal checkpoint's
 * notice is up. Maintainer 2026-12-02: the loading screen "was only supposed
 * to be the player that's entering or exiting the dimension".
 * The production portal_notice.c + portal_notice_draw.c run unchanged; the
 * linker wraps (-Wl,--wrap) the gfx state calls and the loading-screen
 * painters they call, so no GL context is needed and every paint is recorded
 * against the pane (viewport) it went to.
 * Red before the fix: revert source/game/gui/portal_notice_draw.c to its
 * parent and rebuild (the other player's pane then gets the loading screen).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "game/gui/portal_notice.h"
#include "game/gui/screen_load_world.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "platform/thread.h"

static int failures;
static void check(bool ok, const char* label) {
	printf("%s %s\n", ok ? "ok  " : "FAIL", label);
	if(!ok) failures++;
}

/* One record per pane: the viewport and what was painted inside it. */
struct pane {
	int y, h;
	unsigned backdrops, statuses;
	enum loading_reason reason;
	char heading[40], stage[40];
};
static struct pane panes[4];
static unsigned pane_count;
static unsigned expected_panes;
static bool full_viewport_restored;
static struct pane* cur(void) {
	return pane_count ? &panes[pane_count - 1] : NULL;
}

int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_gfx_scissor(bool e, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
	(void)e; (void)x; (void)y; (void)w; (void)h;
}
void __wrap_gfx_texture(bool e) { (void)e; }
void __wrap_gfx_tint(bool e) { (void)e; }
void __wrap_gfx_entity_tint(float r, float g, float b, float a) {
	(void)r; (void)g; (void)b; (void)a;
}
void __wrap_gfx_cull_func(enum cull_func f) { (void)f; }
void __wrap_gfx_depth_range(float n, float f) { (void)n; (void)f; }
void __wrap_gfx_matrix_texture(bool e, mat4 m) { (void)e; (void)m; }
void __wrap_gfx_mode_gui(void) {}
void __wrap_gfx_mode_gui_viewport(int w, int h) { (void)w; (void)h; }
void __wrap_gfx_set_viewport(float x, float y, float w, float h) {
	(void)x; (void)w;
	if(pane_count == expected_panes) { /* the closing full-screen restore */
		full_viewport_restored = (int)y == 0 && (int)h == 480;
		return;
	}
	memset(&panes[pane_count], 0, sizeof panes[0]);
	panes[pane_count].y = (int)y;
	panes[pane_count].h = (int)h;
	pane_count++;
}
void __wrap_lworld_draw_loading_backdrop(enum loading_reason reason, int width,
	int height, float elapsed_s, int style) {
	(void)width; (void)elapsed_s; (void)style;
	struct pane* p = cur();
	if(!p) return;
	p->backdrops++;
	p->reason = reason;
	if(height != p->h) check(false, "backdrop is sized to its own pane");
}
void __wrap_lworld_draw_loading_status(bool remote, int width, int height,
	float elapsed_s, const char* heading, const char* world_name,
	const char* stage, int percent) {
	(void)remote; (void)width; (void)height; (void)elapsed_s; (void)world_name;
	struct pane* p = cur();
	if(!p) return;
	p->statuses++;
	snprintf(p->heading, sizeof p->heading, "%s", heading ? heading : "");
	snprintf(p->stage, sizeof p->stage, "%s", stage ? stage : "");
	if(percent != -1) check(false, "no invented percent");
}
const char* __wrap_lworld_world_name(void) { return "Test World"; }
static uint32_t next_serial = 2;

struct boost_presenter_ctx {
	uint32_t expect;
	bool saw_active;
	bool boosted_while_waiting;
};

static void* boost_presenter_thread(void* arg) {
	struct boost_presenter_ctx* ctx = arg;
	for(unsigned i = 0; i < 400u; i++) {
		if(portal_notice_active() == ctx->expect) {
			struct g9_tick_boost_stats st;
			ctx->saw_active = true;
			thread_g9_tick_boost_snapshot(&st, &ctx->boosted_while_waiting);
			portal_notice_displayed(ctx->expect);
			return NULL;
		}
		thread_msleep(1);
	}
	return NULL;
}

struct disable_unblock_ctx {
	uint32_t expect;
	uint32_t ready;
	bool saw_active;
};

static void* disable_unblock_thread(void* arg) {
	struct disable_unblock_ctx* ctx = arg;
	__atomic_store_n(&ctx->ready, 1u, __ATOMIC_RELEASE);
	for(unsigned i = 0; i < 400u; i++) {
		if(portal_notice_active() == ctx->expect) {
			ctx->saw_active = true;
			portal_notice_enable(false);
			return NULL;
		}
		thread_msleep(1);
	}
	return NULL;
}
/* One checkpoint: begin (display receipt already there, so no 100 ms wait),
 * one drawn frame, end. travellers < 0 = the plain portal_notice_begin. */
static uint32_t notice(bool nether, int travellers, unsigned views) {
	uint32_t expect = next_serial | (nether ? 1u : 0u);
	next_serial += 2;
	portal_notice_displayed(expect);
	uint32_t token = travellers < 0 ? portal_notice_begin(nether)
		: portal_notice_begin_for(nether, (unsigned)travellers);
	if(token != expect)
		check(false, "token keeps its encoding (Nether bit + serial)");
	if(portal_notice_active() != token) check(false, "notice is active");
	pane_count = 0;
	expected_panes = views;
	full_viewport_restored = false;
	portal_notice_draw(token, views);
	if(pane_count != views || !full_viewport_restored)
		check(false, "one viewport per pane, then the full screen again");
	portal_notice_end(token);
	if(portal_notice_active() != 0) check(false, "notice cleared");
	return token;
}
static bool loading(const struct pane* p, const char* heading,
	enum loading_reason reason) {
	return p->backdrops == 1 && p->statuses == 1
		&& p->reason == reason && !strcmp(p->heading, heading)
		&& !strcmp(p->stage, "Building terrain");
}
static bool untouched(const struct pane* p) {
	return p->backdrops == 0 && p->statuses == 0;
}

int main(void) {
	static uint8_t pixel[4];
	texture_terrain.data = pixel; /* resident art: the backdrop is drawn */
	portal_notice_enable(true);
	uint32_t late = portal_notice_late_count();

	notice(true, PORTAL_NOTICE_PLAYER(0), 2);
	check(panes[0].y == 0 && panes[0].h == 240
		&& panes[1].y == 240 && panes[1].h == 240, "split: two 240-row panes");
	check(loading(&panes[0], "Entering the Nether", PORTAL_IN),
		"P1 enters: P1's (top) pane shows the loading screen");
	check(untouched(&panes[1]),
		"P1 enters: P2's (bottom) pane has no loading screen or travelling wait screen");

	notice(false, PORTAL_NOTICE_PLAYER(0), 2);
	check(loading(&panes[0], "Leaving the Nether", PORTAL_OUT),
		"P1 leaves: P1's pane shows the loading screen");
	check(untouched(&panes[1]),
		"P1 leaves: P2's pane has no loading screen or travelling wait screen");

	notice(true, PORTAL_NOTICE_PLAYER(1), 2);
	check(untouched(&panes[0]),
		"P2 enters: P1's pane has no loading screen or travelling wait screen");
	check(loading(&panes[1], "Entering the Nether", PORTAL_IN),
		"P2 enters: P2's pane shows the loading screen");

	notice(false, PORTAL_NOTICE_PLAYER(1), 2);
	check(untouched(&panes[0]),
		"P2 leaves: P1's pane has no loading screen or travelling wait screen");
	check(loading(&panes[1], "Leaving the Nether", PORTAL_OUT),
		"P2 leaves: P2's pane shows the loading screen");

	notice(true, PORTAL_NOTICE_PLAYER(0) | PORTAL_NOTICE_PLAYER(1), 2);
	check(loading(&panes[0], "Entering the Nether", PORTAL_IN)
		&& loading(&panes[1], "Entering the Nether", PORTAL_IN),
		"both travel: both panes show the loading screen");

	notice(false, -1, 2); /* portal_notice_begin: no traveller named */
	check(loading(&panes[0], "Leaving the Nether", PORTAL_OUT)
		&& loading(&panes[1], "Leaving the Nether", PORTAL_OUT),
		"no traveller named: both panes show the loading screen (as before)");

	bool single = true;
	for(int who = -1; who <= 3; who++) {
		notice(true, who, 1);
		single = single && panes[0].y == 0 && panes[0].h == 480
			&& loading(&panes[0], "Entering the Nether", PORTAL_IN);
	}
	check(single, "single player: one full-screen loading screen, never a waiting line");

	/* The travellers belong to their own token: a later checkpoint for the
	 * other player does not change what a frame of the earlier token draws. */
	uint32_t first = notice(true, PORTAL_NOTICE_PLAYER(0), 2);
	uint32_t second = notice(true, PORTAL_NOTICE_PLAYER(1), 2);
	check(portal_notice_travellers(first) == PORTAL_NOTICE_PLAYER(0)
		&& portal_notice_travellers(second) == PORTAL_NOTICE_PLAYER(1),
		"each token keeps its own travellers across the next checkpoint");

	/* Executable behavioral tests for live split-screen portal checkpoint
	 * policy + rect-aware pane draw (Commit 8): verifies P1/P2 suppression,
	 * partner liveness, collapsed/sliding/expanded viewports, and fallback. */
	{
		unsigned trav = 99u;
		check(portal_notice_live_split_check(first, PORTAL_NOTICE_PLAYER(0), 2, true, false, &trav)
			  && trav == 0u, "live split check: P1 solo traveller routes live with trav=0");
		check(portal_notice_live_split_check(second, PORTAL_NOTICE_PLAYER(1), 2, true, false, &trav)
			  && trav == 1u, "live split check: P2 solo traveller routes live with trav=1");
		check(!portal_notice_live_split_check(first, PORTAL_NOTICE_PLAYER(0) | PORTAL_NOTICE_PLAYER(1), 2, true, false, &trav),
			  "live split check: both travelling uses standalone portal_notice_frame");
		check(!portal_notice_live_split_check(first, PORTAL_NOTICE_PLAYER(0), 1, true, false, &trav),
			  "live split check: 1-view solo uses standalone portal_notice_frame");
		check(!portal_notice_live_split_check(first, PORTAL_NOTICE_PLAYER(0), 2, true, true, &trav),
			  "live split check: paused uses standalone portal_notice_frame");
		check(!portal_notice_live_split_check(first, PORTAL_NOTICE_PLAYER(0), 2, false, false, &trav),
			  "live split check: unloaded world uses standalone portal_notice_frame");

		/* P1 travelling at checkpoint BEFORE CRPC_BEGIN_WORLD_SWITCH:
		 * host_loading_pane is false, yet P1 MUST be suppressed (no blind
		 * input/menus/3D behind notice) while P2 stays 100% live. */
		struct portal_notice_split_frame p1 = portal_notice_split_decide(
			first, 0u, 2u, true, false, false, true, false, 0u, 0u);
		check(p1.suppress_player[0] && !p1.suppress_player[1]
			  && !p1.draw_world[0] && p1.draw_world[1]
			  && p1.pane_token[0] == first && p1.pane_token[1] == 0u
			  && p1.pane_active[0] && !p1.pane_active[1]
			  && !p1.fallback_fullscreen,
			  "P1 checkpoint: P1 suppressed+notice pane, P2 fully live, no fullscreen overwrite");

		/* P2 travelling: P2 suppressed+notice pane, P1 stays 100% live. */
		struct portal_notice_split_frame p2 = portal_notice_split_decide(
			second, 1u, 2u, true, false, false, false, true, 0u, 0u);
		check(!p2.suppress_player[0] && p2.suppress_player[1]
			  && p2.draw_world[0] && !p2.draw_world[1]
			  && p2.pane_token[0] == 0u && p2.pane_token[1] == second
			  && !p2.pane_active[0] && p2.pane_active[1]
			  && !p2.fallback_fullscreen,
			  "P2 checkpoint: P2 suppressed+notice pane, P1 fully live, no fullscreen overwrite");

		/* Mid-frame view_count drop (P2 left) or !draw_viewports triggers fallback. */
		struct portal_notice_split_frame drop = portal_notice_split_decide(
			first, 0u, 1u, true, false, false, true, false, 0u, 0u);
		check(drop.fallback_fullscreen, "view_count drop triggers safe fullscreen notice fallback");
		struct portal_notice_split_frame nodraw = portal_notice_split_decide(
			first, 0u, 2u, false, false, false, true, false, 0u, 0u);
		check(nodraw.fallback_fullscreen, "!draw_viewports triggers safe fullscreen notice fallback");

		/* Rect-aware pane draw:
		 * (a) h == 0 (collapsed traveller) -> no draw, never wipes partner;
		 * (b) h == 120 (mid-slide strip) -> backdrop only in [0,120), no squeezed text;
		 * (c) h == 480 (partner collapsed) -> full 480 px backdrop + status. */
		pane_count = 0; expected_panes = 1; full_viewport_restored = false;
		portal_notice_draw_rect(first, 0, 0);
		check(pane_count == 0, "draw_rect(h=0): collapsed traveller draws nothing");

		pane_count = 0; expected_panes = 1; full_viewport_restored = false;
		portal_notice_draw_rect(first, 0, 120);
		check(pane_count == 1 && full_viewport_restored
			  && panes[0].y == 0 && panes[0].h == 120
			  && panes[0].backdrops == 1 && panes[0].statuses == 0,
			  "draw_rect(0, 120): sliding strip draws backdrop only, no squeezed text");

		pane_count = 0; expected_panes = 1; full_viewport_restored = false;
		portal_notice_draw_rect(second, 0, 480);
		check(pane_count == 1 && full_viewport_restored
			  && panes[0].y == 0 && panes[0].h == 480
			  && loading(&panes[0], "Entering the Nether", PORTAL_IN),
			  "draw_rect(0, 480): collapsed-partner full pane draws complete 480 px notice");

		pane_count = 0; expected_panes = 1; full_viewport_restored = false;
		portal_notice_draw_rect(second & ~1u, 240, 240);
		check(pane_count == 1 && full_viewport_restored
			  && panes[0].y == 240 && panes[0].h == 240
			  && loading(&panes[0], "Leaving the Nether", PORTAL_OUT),
			  "draw_rect(240, 240): bottom half draws Leaving the Nether");
	}

	/* Commit 10: portal_notice_begin_for MUST drop any active G9 prio-65 tick
	 * boost before publishing active / waiting on main's 100 ms VI receipt so
	 * Broadway's prio-64 main thread is never starved by the boosted server
	 * thread. A real presenter thread observes the boost state WHILE
	 * portal_notice_begin_for is actively waiting for the receipt. */
	{
		struct g9_tick_boost_stats tb_st;
		bool boosted = false;
		thread_g9_tick_boost_configure(true, 60);
		thread_g9_tick_boost_local(true, 63);
		thread_g9_tick_boost_begin();
		thread_g9_tick_boost_snapshot(&tb_st, &boosted);
		check(boosted, "g9_tick_boost fixture: server boost armed before portal_notice_begin_for");
		uint32_t expect = next_serial | 1u;
		next_serial += 2;
		struct boost_presenter_ctx pctx = {
			.expect = expect,
			.saw_active = false,
			.boosted_while_waiting = true,
		};
		struct thread presenter;
		bool spawned = thread_create(&presenter, boost_presenter_thread, &pctx, 64);
		check(spawned, "g9_tick_boost fixture: presenter thread spawned");
		uint32_t bt = portal_notice_begin_for(true, PORTAL_NOTICE_PLAYER(0));
		if(spawned)
			thread_join(&presenter);
		thread_g9_tick_boost_snapshot(&tb_st, &boosted);
		check(pctx.saw_active, "presenter thread observed active portal notice during wait");
		check(!pctx.boosted_while_waiting,
			  "portal_notice_begin_for drops prio-65 g9_tick_boost BEFORE entering wait loop");
		check(!boosted, "g9_tick_boost remains dropped when portal_notice_begin_for returns");
		portal_notice_end(bt);
		thread_g9_tick_boost_local(false, 63);
		thread_g9_tick_boost_configure(false, 60);
	}

	/* Shutdown unblock: portal_notice_enable(false) must wake an active
	 * portal_notice_begin_for() wait without waiting for the 100 ms deadline
	 * or inflating portal_notice_late_count(). */
	{
		uint32_t expect = next_serial | 1u;
		next_serial += 2;
		uint32_t late_before = portal_notice_late_count();
		struct disable_unblock_ctx dctx = {
			.expect = expect,
			.ready = 0u,
			.saw_active = false,
		};
		struct thread unblocker;
		bool spawned = thread_create(&unblocker, disable_unblock_thread, &dctx, 64);
		check(spawned, "disable unblock fixture: thread spawned");
		while(spawned && !__atomic_load_n(&dctx.ready, __ATOMIC_ACQUIRE))
			thread_msleep(1);
		uint32_t dt = portal_notice_begin_for(true, PORTAL_NOTICE_PLAYER(0));
		if(spawned)
			thread_join(&unblocker);
		check(dctx.saw_active, "disable unblock thread observed active portal notice");
		check(dt == expect, "portal_notice_begin_for returns token when disabled mid-wait");
		check(portal_notice_late_count() == late_before,
			  "portal_notice_enable(false) unblocks wait without incrementing late_count");
		portal_notice_end(dt);
		check(portal_notice_active() == 0, "notice cleared after disabled-unblock end");
		portal_notice_enable(true);
	}

	check(portal_notice_late_count() == late, "no late display receipt in this test");
	portal_notice_enable(false);
	printf("test_portal_notice_panes: %s (%d failed)\n",
		failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
