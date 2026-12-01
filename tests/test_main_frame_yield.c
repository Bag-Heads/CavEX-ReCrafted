/* Copyright (c) 2026 CaveWii_v2 contributors.
 * C76 PERF-STALL: the main thread must never starve the local server thread.
 *
 * Part 1, a deterministic model of the Wii scheduler (no real threads, no
 * clock): main (prio 64) runs until it blocks; the server (prio 63) runs only
 * while main is blocked; once a due server tick starts it finishes (G9 tick
 * boost). The model places main's checkpoints exactly where main.c calls
 * main_yield_checkpoint (each catch-up tick start, after the catch-up loop)
 * and ends a run where main.c calls main_run_after_flip (a flip wait of
 * >= MAIN_YIELD_BLOCK_MIN_US). The decision is the production
 * main_frame_owes_yield.
 *   STALL  fx 45 ms per client tick, 3 ticks owed every frame, render 20 ms,
 *          flip waits 0 (build #17 B42 row 2): the server must run >= 5
 *          ticks/s and never wait > 70 ms.
 *   BURST  60 fps frames (vsync wait 7 ms) with one 3 x 19 ms catch-up frame
 *          (B42 row 3: one tick waited 57 ms): the worst server wait < 45 ms.
 *   NORMAL 60 fps frames: zero yields (no cost on normal frames).
 * Part 2, the wiring: main.c's catch-up loop and flip call these points.
 * Failures print "C76 RED: <case>" and exit 1. */
#include "main_frame_yield.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SRV_PERIOD_US 50000u
#define SRV_COST_US 5000u
#define TICK_US 50000u

struct sim {
	uint64_t t, run_start, srv_due, tick_acc_us, last_main_tick;
	uint32_t srv_ticks, srv_wait_max, yields;
};

/* The server runs every due tick that starts inside main's block [t, t+w). */
static void sim_block(struct sim* s, uint64_t w) {
	if(w == 0) return; /* main did not block: the server gets no CPU */
	uint64_t end = s->t + w;
	while(s->srv_due < end) {
		uint64_t start = s->srv_due > s->t ? s->srv_due : s->t;
		uint32_t wait = (uint32_t)(start - s->srv_due);
		if(wait > s->srv_wait_max) s->srv_wait_max = wait;
		s->srv_ticks++;
		s->t = start + SRV_COST_US; /* boost: the started tick completes */
		if(s->t > end) end = s->t;
		s->srv_due += SRV_PERIOD_US;
	}
	s->t = end;
}

static void sim_checkpoint(struct sim* s, bool hit_limit) {
	if(!main_frame_owes_yield(hit_limit, (uint32_t)(s->t - s->run_start)))
		return;
	s->yields++;
	sim_block(s, 1000u); /* thread_msleep(1) */
	s->run_start = s->t;
}

static void sim_frame(struct sim* s, uint32_t fx_us, uint32_t render_us, uint32_t flip_wait_us) {
	s->tick_acc_us += s->t - s->last_main_tick;
	s->last_main_tick = s->t;
	int catch_up = 0;
	while(s->tick_acc_us >= TICK_US && catch_up < MAIN_CATCH_UP_LIMIT) {
		sim_checkpoint(s, false);
		s->tick_acc_us -= TICK_US;
		catch_up++;
		s->t += fx_us;
	}
	if(s->tick_acc_us >= TICK_US) s->tick_acc_us = 0; /* main.c fell-behind reset */
	sim_checkpoint(s, catch_up >= MAIN_CATCH_UP_LIMIT);
	s->t += render_us;
	sim_block(s, flip_wait_us);
	if(flip_wait_us >= MAIN_YIELD_BLOCK_MIN_US) s->run_start = s->t;
}

static int fails;
#define EXPECT(c, ...) do { if(!(c)) { printf("C76 RED: " __VA_ARGS__); puts(""); fails++; } } while(0)

static void case_stall(void) {
	struct sim s = {.srv_due = 10000u};
	while(s.t < 10000000u) sim_frame(&s, 45000u, 20000u, 0u);
	printf("STALL 10 s: server ticks %u, worst server wait %u us, main yields %u\n",
		s.srv_ticks, s.srv_wait_max, s.yields);
	EXPECT(s.srv_ticks >= 50u, "STALL server thread starved: %u ticks in 10 s of slow fx (main never blocks)", s.srv_ticks);
	EXPECT(s.srv_wait_max <= 70000u, "STALL worst server wait %u us > 70 ms", s.srv_wait_max);
}

static void case_burst(void) {
	struct sim s = {.srv_due = 3000u};
	for(int f = 0; f < 120; f++) {
		if(f == 60) {
			s.tick_acc_us = 3u * TICK_US; /* a hitch left 3 ticks owed */
			sim_frame(&s, 19000u, 8000u, 0u);
		} else
			sim_frame(&s, 1000u, 8000u, 7000u);
	}
	printf("BURST: worst server wait %u us, main yields %u\n", s.srv_wait_max, s.yields);
	EXPECT(s.srv_wait_max < 45000u, "BURST worst server wait %u us >= 45 ms (one 3 x 19 ms catch-up frame)", s.srv_wait_max);
}

static void case_normal(void) {
	struct sim s = {.srv_due = 3000u};
	for(int f = 0; f < 600; f++) sim_frame(&s, 1000u, 8000u, 7000u);
	printf("NORMAL 60 fps: main yields %u, server ticks %u\n", s.yields, s.srv_ticks);
	EXPECT(s.yields == 0u, "NORMAL a 60 fps frame yielded %u times", s.yields);
	EXPECT(s.srv_ticks >= 190u, "NORMAL server ran only %u ticks", s.srv_ticks);
}

/* Sol R76: the run's bucket must survive a frame boundary. Frame 1: 15 ms
 * fx + 6 ms other, flip wait 0 (the run continues); frame 2: 1 ms fx, 2 ms
 * other, flip wait 5 ms ends the run (24 ms). The production flip absorbs
 * frame 1's parts before its "run continues" return, so the bucket is fx
 * (0); dropping them reported "other". */
static void case_attribution(void) {
	struct main_run r = {.valid = true};
	uint32_t f1[MAIN_RUN_PARTS] = {15000u, 0, 0, 0}, seen1[MAIN_RUN_PARTS] = {0};
	bool ended1 = main_run_flip(&r, f1, seen1, 0u);
	uint32_t f2[MAIN_RUN_PARTS] = {1000u, 0, 0, 0}, seen2[MAIN_RUN_PARTS] = {0};
	bool ended2 = main_run_flip(&r, f2, seen2, 5000u);
	uint32_t bucket = main_run_bucket(&r, 15000u + 6000u + 1000u + 2000u);
	printf("ATTRIBUTION: ended %d/%d, run fx parts %u us, bucket %u\n",
		ended1, ended2, r.parts[0], bucket);
	EXPECT(!ended1 && ended2, "ATTRIBUTION a 0 ms flip wait ended the run (%d) or a 5 ms one did not (%d)", ended1, ended2);
	EXPECT(r.parts[0] == 16000u && bucket == 0u,
		"ATTRIBUTION the short-wait frame's 15 ms fx was dropped across the frame boundary (fx %u us, bucket %u, want fx 16000 bucket 0)",
		r.parts[0], bucket);
	/* A part absorbed earlier in the frame (yield checkpoint) is not counted twice. */
	struct main_run q = {.valid = true};
	uint32_t f[MAIN_RUN_PARTS] = {4000u, 0, 0, 0}, seen[MAIN_RUN_PARTS] = {0};
	main_run_absorb(&q, f, seen);
	f[0] = 9000u;
	(void)main_run_flip(&q, f, seen, 0u);
	EXPECT(q.parts[0] == 9000u, "ATTRIBUTION double count: %u us, want 9000", q.parts[0]);
}

static char* slurp(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* b = malloc((size_t)n + 1);
	if(!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
	b[n] = 0;
	fclose(f);
	return b;
}

static void case_wiring(void) {
	char* src = slurp(CW_MAIN_C);
	EXPECT(src != NULL, "WIRING cannot read %s", CW_MAIN_C);
	if(!src) return;
	const char* def = strstr(src, "static void main_yield_checkpoint(");
	const char* def_end = def ? strstr(def, "\n}\n") : NULL;
	EXPECT(def && def_end, "WIRING main.c defines no main_yield_checkpoint (main never yields on a slow frame)");
	if(def && def_end) {
		size_t n = (size_t)(def_end - def);
		char* body = malloc(n + 1);
		memcpy(body, def, n);
		body[n] = 0;
		EXPECT(strstr(body, "main_frame_owes_yield(") && strstr(body, "thread_msleep(1)"),
			"WIRING main_yield_checkpoint does not sleep on main_frame_owes_yield");
		free(body);
	}
	const char* loop = strstr(src, "while(tick_delta >= 1.0F && catch_up < MAIN_CATCH_UP_LIMIT) {");
	EXPECT(loop != NULL, "WIRING catch-up loop not bounded by MAIN_CATCH_UP_LIMIT");
	if(loop) {
		const char* in = strstr(loop, "main_yield_checkpoint(false");
		const char* adv = strstr(loop, "last_tick = time_add_ms(last_tick, 50);");
		EXPECT(in && adv && in < adv, "WIRING no checkpoint at each catch-up tick start");
		const char* after = strstr(loop, "main_yield_checkpoint(catch_up >= MAIN_CATCH_UP_LIMIT");
		const char* ms = strstr(loop, "ptime_t profile_hb = hw_run.enabled");
		EXPECT(after && ms && after < ms, "WIRING no checkpoint after the catch-up loop");
	}
	const char* flip = strstr(src, "gfx_flip_buffers(&gstate.stats.dt_gpu, &gstate.stats.dt_vsync);");
	EXPECT(flip && strstr(flip, "main_run_after_flip("), "WIRING the flip wait does not end main's run");
	const char* af = strstr(src, "static void main_run_after_flip(");
	const char* af_end = af ? strstr(af, "\n}\n") : NULL;
	const char* af_flip = af ? strstr(af, "main_run_flip(&s_main_run") : NULL;
	EXPECT(af && af_end && af_flip && af_flip < af_end,
		"WIRING main_run_after_flip does not absorb through main_run_flip");
	free(src);
}

int main(void) {
	case_normal();
	case_burst();
	case_stall();
	case_attribution();
	case_wiring();
	if(fails) { printf("C76 RED: %d failure(s)\n", fails); return 1; }
	puts("PASS C76 main frame yield: stall, burst, normal, attribution, wiring");
	return 0;
}
