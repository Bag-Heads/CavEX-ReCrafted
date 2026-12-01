/* Copyright (c) 2026 CaveWii_v2 contributors.
 * C76 PERF-STALL: the main thread's guaranteed CPU slice for the local server.
 *
 * Wii scheduling (server_tick_pacing.h SERVER_THREAD_PRIORITY): main runs at
 * 64, the local server at 63, and libogc only switches to a lower-priority
 * ready thread when the current one blocks. Main's only per-frame blocking
 * points are in gfx_flip_buffers (GPU token poll, skipped when the token is
 * already complete; fb_free_sem, which returns at once on a frame slower than
 * a field). On a slow frame main therefore never blocks: with ~45 ms of fx per
 * client tick and 3 catch-up ticks owed every frame the server sat ready in
 * its 1 ms sleep for minutes (build #17, B42 row 2), and in a short burst one
 * server tick waited 57 ms for CPU (B42 row 3, B41 row 9).
 *
 * Rule (scheduling only; no simulation value, order or RNG changes): main
 * tracks how long it has run since it last blocked for >= 1 ms (a "run"). At
 * each catch-up tick start and after the catch-up loop it asks
 * main_frame_owes_yield; when the run has reached MAIN_YIELD_BUSY_US, or the
 * catch-up loop hit its limit, main does a real thread_msleep(1) so the ready
 * server thread is scheduled (with the G9 tick boost it then owns a whole
 * tick). A normal frame blocks in its vsync wait well inside the budget and
 * never yields. Wii only: a PC OS time-slices threads, there is no starvation
 * to fix and a Windows 1 ms sleep can cost a whole timer period. */
#ifndef MAIN_FRAME_YIELD_H
#define MAIN_FRAME_YIELD_H

#include <stdbool.h>
#include <stdint.h>

/* Client catch-up ticks per frame (main.c; unchanged value). */
#define MAIN_CATCH_UP_LIMIT 3
/* Longest main run without blocking before main yields 1 ms: a little over
 * one 60 Hz field, so a normal frame (which blocks in its vsync wait) never
 * yields, and well under the server's 50 ms tick period. */
#define MAIN_YIELD_BUSY_US 20000u
/* A gfx_flip_buffers wait shorter than this did not give the server a real
 * slice: it does not end main's run. */
#define MAIN_YIELD_BLOCK_MIN_US 1000u

static inline bool main_frame_owes_yield(bool catch_up_hit_limit, uint32_t run_us) {
	return catch_up_hit_limit || run_us >= MAIN_YIELD_BUSY_US;
}

/* Diagnostic attribution of main's run (heartbeat "fxs" [10..11]): the
 * client-tick split parts (main.c TKS_FX, TKS_PRE, TKS_HOST, TKS_GUEST)
 * that fell inside the run. A run can span frames (a short flip wait does
 * not end it), so every frame's parts are absorbed at its flip whether or
 * not the run ends there (C76 r2, Sol R76). */
#define MAIN_RUN_PARTS 4u
struct main_run {
	uint32_t parts[MAIN_RUN_PARTS];
	bool valid;
};
/* Add the parts of this frame's split not yet absorbed. */
static inline void main_run_absorb(struct main_run* r,
	const uint32_t tks_us[MAIN_RUN_PARTS], uint32_t seen[MAIN_RUN_PARTS]) {
	for(unsigned k = 0; k < MAIN_RUN_PARTS; k++) {
		r->parts[k] += tks_us[k] - seen[k];
		seen[k] = tks_us[k];
	}
}
/* At the flip: absorb this frame's parts FIRST, then report whether the
 * run ends here (a wait of >= MAIN_YIELD_BLOCK_MIN_US, or no run yet). */
static inline bool main_run_flip(struct main_run* r,
	const uint32_t tks_us[MAIN_RUN_PARTS], uint32_t seen[MAIN_RUN_PARTS],
	uint32_t waited_us) {
	main_run_absorb(r, tks_us, seen);
	return waited_us >= MAIN_YIELD_BLOCK_MIN_US || !r->valid;
}
/* The run's biggest bucket: 0..MAIN_RUN_PARTS-1 a split part, or
 * MAIN_RUN_PARTS "other" (run time outside the split: tick rest, render). */
static inline uint32_t main_run_bucket(const struct main_run* r, uint32_t run_us) {
	uint32_t used = 0, best = MAIN_RUN_PARTS, best_us = 0;
	for(unsigned k = 0; k < MAIN_RUN_PARTS; k++) {
		used += r->parts[k];
		if(r->parts[k] > best_us) {
			best_us = r->parts[k];
			best = k;
		}
	}
	if(run_us > used && run_us - used > best_us) best = MAIN_RUN_PARTS;
	return best;
}

#endif
