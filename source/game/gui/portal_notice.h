/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later. */
#ifndef PORTAL_NOTICE_H
#define PORTAL_NOTICE_H
#include <stdbool.h>
#include <stdint.h>

/* One local server producer; main renders; the display backend acknowledges.
 * Zero is inactive. Bit 0 identifies Nether; the other bits identify THIS
 * checkpoint, so a queued frame from an older transfer cannot release it. */
void portal_notice_enable(bool enabled);
/* PORTAL-NOTICE-PANE (maintainer 2026-12-02: the loading screen "was only
 * supposed to be the player that's entering or exiting the dimension").
 * travellers has one bit per local player whose trip this checkpoint is: bit
 * 0 is Player 1 (top pane), bit 1 Player 2 (bottom pane), the actor slots;
 * 0 means every pane. It rides beside the token: the token, the display
 * receipt and the telemetry rows are unchanged, and it only picks what main
 * draws in each split pane (portal_notice_draw). */
#define PORTAL_NOTICE_PLAYER(slot) (1u << (slot))
uint32_t portal_notice_begin_for(bool nether, unsigned travellers);
static inline uint32_t portal_notice_begin(bool nether) {
	return portal_notice_begin_for(nether, 0);
}
/* Main: the travellers of the checkpoint this token came from. */
unsigned portal_notice_travellers(uint32_t token);
void portal_notice_end(uint32_t token);
uint32_t portal_notice_active(void);
void portal_notice_displayed(uint32_t token);
uint32_t portal_notice_late_count(void);
#include "../test_profiles.h"
#if CW_TEST_PROFILES
/* TRAVEL-FIX diagnostic (test builds only). The display backend calls this
 * once per retrace (Wii: interrupt): fresh is the token of a notice frame the
 * display latched for the FIRST time on this retrace, else 0 (the same
 * framebuffer scanned again is not a new frame). It counts frames and the
 * longest gap of the active checkpoint and takes at most three scheduler
 * samples; portal_notice_end stages one travel_present telemetry row. It
 * never changes when a checkpoint starts, runs or ends. */
void portal_notice_retrace(uint32_t fresh);
/* PRESENT-FIX: main only, once per main-loop pass (portal_notice_frame). Puts
 * the oldest finished travel_present row into the diagnostic mailbox when
 * that is empty; rows wait in order, so none is refused while a later one
 * waits. Telemetry only. */
void portal_notice_pump(void);
#endif

/* Main only. No world/RPC, allocation, mutex or server snapshot access.
 * Draw returns to the full-screen GUI state used at the main-loop boundary. */
void portal_notice_draw(uint32_t token, unsigned views);
/* Seamless split-screen travel: draw ONLY the travelling player's loading
 * pane (`view` of `views`), or an arbitrary vertical rect `[y0, y0+h)`
 * matching split_layout_rect (backdrop only for strips < 240 px, full
 * backdrop+status for >= 240 px, no-op for h <= 0). */
void portal_notice_draw_rect(uint32_t token, int y0, int h);
void portal_notice_draw_pane(uint32_t token, unsigned views, unsigned view);
bool portal_notice_frame(unsigned views);

/* Pure split-screen live portal checkpoint policy (called by main.c and
 * unit-tested directly in test_portal_notice_panes.c).
 * Single-traveller split-screen checkpoints run the live main loop for the
 * staying partner while suppressing the traveller's input/menus/3D render and
 * painting portal_notice_draw_rect over the traveller's exact layout rect. */
static inline bool portal_notice_live_split_check(
	uint32_t token, unsigned travellers, unsigned portal_views,
	bool world_loaded, bool paused, unsigned* out_trav) {
	unsigned who = (token && portal_views == 2u) ? (travellers & 3u) : 0u;
	if(!token || (who != 1u && who != 2u) || !world_loaded || paused)
		return false;
	if(out_trav)
		*out_trav = (who == 1u) ? 0u : 1u;
	return true;
}

struct portal_notice_split_frame {
	bool suppress_player[2];
	bool draw_world[2];
	uint32_t pane_token[2];
	bool pane_active[2];
	bool fallback_fullscreen;
};

static inline struct portal_notice_split_frame portal_notice_split_decide(
	uint32_t split_portal_tok, unsigned split_portal_trav,
	unsigned view_count, bool draw_viewports_ok,
	bool host_loading_pane, bool guest_loading_pane,
	bool host_held, bool guest_held,
	uint32_t bridge0, uint32_t bridge1) {
	struct portal_notice_split_frame out = {
		.suppress_player = {false, false},
		.draw_world = {true, true},
		.pane_token = {0u, 0u},
		.pane_active = {false, false},
		.fallback_fullscreen = false,
	};
	uint32_t bridge[2] = {bridge0, bridge1};
	bool loading[2] = {host_loading_pane, guest_loading_pane};
	bool held[2] = {host_held, guest_held};
	if(view_count == 2u) {
		for(unsigned p = 0; p < 2u; p++) {
			bool active_p = (split_portal_tok != 0u && p == split_portal_trav);
			uint32_t tok_p = active_p ? split_portal_tok : bridge[p];
			bool pane_p = active_p || (tok_p != 0u && !loading[p]);
			out.suppress_player[p] = active_p || (bridge[p] != 0u)
				|| loading[p] || held[p];
			out.draw_world[p] = !pane_p && !loading[p];
			out.pane_token[p] = pane_p ? tok_p : 0u;
			out.pane_active[p] = active_p;
		}
		out.fallback_fullscreen = (split_portal_tok != 0u) && !draw_viewports_ok;
	} else {
		out.fallback_fullscreen = (split_portal_tok != 0u);
	}
	return out;
}
#endif
