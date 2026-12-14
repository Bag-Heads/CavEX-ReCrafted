/* Copyright (c) 2026 CavEX contributors. GPL-3.0-or-later. */
#include "portal_notice.h"
#include "../../platform/thread.h"
#include "../../platform/time.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int usleep(useconds_t); /* newlib hides it under strict C99, as in gfx.c */

static uint32_t enabled, active, displayed, late_count;
static uint32_t serial; /* server only */
/* PORTAL-NOTICE-PANE: one slot per token parity, written by the server before
 * it publishes `active`. The next checkpoint uses the other slot, so main,
 * which reads `active` first and this second, never gets the next trip's
 * travellers for the token it holds. */
static uint8_t who[2];
#if CW_TEST_PROFILES
#include "../../platform/hw_telemetry.h"
/* One checkpoint at a time. The server writes cur's row before it publishes
 * `active` and reads it after it clears it; in between only the retrace
 * (which runs to completion on the Wii's one core) writes it.
 * PRESENT-FIX: a finished row waits in row[] until MAIN has put it into the
 * one HW_DIAG_PRESENT mailbox, oldest first (b65_nd3: the row of checkpoint 3
 * was refused because checkpoint 1's row still sat in the mailbox both
 * shared, and nothing later carried the count). The server fills row
 * tail % PRESENT_ROWS and then publishes tail; main hands row head % ROWS to
 * the empty mailbox and then publishes head. Rows in use are [head, tail)
 * plus, while the mailbox is pending, row head - 1; the server takes a row
 * only while fewer than PRESENT_ROWS are in use, so a row is never rewritten
 * while main can still read it. A checkpoint that starts with all rows in
 * use gets none: its seq is skipped and hw_present_lost counts it. One
 * struct: one address base for the Wii code (TEST link margin). */
#define PRESENT_ROWS 3u
/* head and tail cross threads. The Wii has one core, so memory order is
 * program order there and the indices need no barrier (each acquire load
 * costs the TEST link 12 B, each release store 4 B); other hosts keep them. */
#ifdef PLATFORM_WII
#define PQ_ACQUIRE __ATOMIC_RELAXED
#define PQ_RELEASE __ATOMIC_RELAXED
#else
#define PQ_ACQUIRE __ATOMIC_ACQUIRE
#define PQ_RELEASE __ATOMIC_RELEASE
#endif
static struct {
	struct hw_present_diag row[PRESENT_ROWS];
	struct hw_present_diag* cur; /* row of the running checkpoint, or NULL */
	uint32_t tail;               /* server writes: rows queued so far */
	uint32_t head;               /* main writes: rows handed to the mailbox */
	uint32_t seq, step;
	ptime_t start, last;
} pq;
/* Round 2 (Sol R154): on PC the retrace caller is a real second thread (the
 * tests' display thread), so clearing `active` does not stop a call that is
 * already inside. PC only: one spin flag makes the retrace body, the reset in
 * present_begin and the read/copy in present_end mutually exclusive; `active`
 * is re-read under it, so a retrace that enters after the end sees 0. The Wii
 * path takes no lock and masks no interrupt: there the retrace is an interrupt
 * on the one core and cannot overlap the server's own instructions partway. */
#ifdef PLATFORM_WII
#define present_lock() ((void)0)
#define present_unlock() ((void)0)
#else
static uint32_t present_busy;
static void present_lock(void) {
	while(__atomic_exchange_n(&present_busy, 1u, __ATOMIC_ACQUIRE)) usleep(0);
}
static void present_unlock(void) {
	__atomic_store_n(&present_busy, 0u, __ATOMIC_RELEASE);
}
#endif

static void present_retrace(uint32_t fresh) {
	uint32_t token = __atomic_load_n(&active, __ATOMIC_ACQUIRE);
	struct hw_present_diag* p = pq.cur;
	if(!token || !p) return;
	ptime_t now = time_get();
	uint64_t gap64 = time_diff_us(pq.last, now);
	uint32_t gap = gap64 > UINT32_MAX ? UINT32_MAX : (uint32_t)gap64;
	if(fresh == token) {
		p->frames++;
		if(gap > p->gap_max_us) p->gap_max_us = gap;
		pq.last = now;
		pq.step = 0;
	} else if(p->samples < HW_PRESENT_SAMPLES && pq.step < 3
			  && gap >= (UINT32_C(100000) << (2u * pq.step))) {
		/* 0.1 s, 0.4 s and 1.6 s into one gap; at most three per checkpoint. */
		uint32_t* s = p->s[p->samples++];
		pq.step++;
		s[0] = gap;
		thread_travel_sample(s + 1);
	}
}

void portal_notice_retrace(uint32_t fresh) {
	present_lock();
	present_retrace(fresh);
	present_unlock();
}

static void present_begin(uint32_t token, ptime_t start) {
	present_lock();
	struct hw_present_diag* p = NULL;
	/* head first, then the mailbox: main stages, then moves head, so this
	 * order can only count one row too many, never one too few. */
	uint32_t used = pq.tail - __atomic_load_n(&pq.head, PQ_ACQUIRE);
	if(used + hw_telemetry_diag_pending(HW_DIAG_PRESENT) < PRESENT_ROWS) {
		p = &pq.row[pq.tail % PRESENT_ROWS];
		memset(p, 0, sizeof *p);
		p->token = token;
	}
	pq.cur = p;
	pq.step = 0;
	pq.start = pq.last = start;
	present_unlock();
}

static void present_stage(void);
static void present_end(void) {
	present_lock();
	present_stage();
	present_unlock();
}

static void present_stage(void) {
	ptime_t now = time_get();
	struct hw_present_diag* p = pq.cur;
	uint32_t seq = ++pq.seq;
	if(!p) { /* every row was in use when this checkpoint began */
		__atomic_store_n(&hw_present_lost, hw_present_lost + 1u, __ATOMIC_RELAXED);
		return;
	}
	pq.cur = NULL;
	uint64_t gap = time_diff_us(pq.last, now);
	uint64_t total = time_diff_us(pq.start, now);
	if(gap > p->gap_max_us)
		p->gap_max_us = gap > UINT32_MAX ? UINT32_MAX : (uint32_t)gap;
	p->total_us = total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
	p->late = __atomic_load_n(&late_count, __ATOMIC_RELAXED);
	p->seq = seq;
	if(!hw_telemetry_active()) return; /* not queued: the row is reused */
	const ptime_t epoch = {0};
	p->up_ms = time_diff_us(epoch, now) / 1000u;
	p->lost = hw_present_lost;
	__atomic_store_n(&pq.tail, pq.tail + 1u, PQ_RELEASE);
}

/* Main only, once per main-loop pass: the oldest waiting row goes into the
 * mailbox when that is empty (the stage is refused while it is not; main is
 * the mailbox's only producer). seq/lost in each row and hw_present_lost in
 * every diagnostic row make a missing one explicit. */
__attribute__((noinline)) /* inlined into the notice frame it costs the TEST link 190 B */
void portal_notice_pump(void) {
	uint32_t head = pq.head;
	if(head != __atomic_load_n(&pq.tail, PQ_ACQUIRE)
	   && hw_telemetry_diag_stage(HW_DIAG_PRESENT | HW_DIAG_RAW,
			(const char*)&pq.row[head % PRESENT_ROWS]))
		__atomic_store_n(&pq.head, head + 1u, PQ_RELEASE);
}
#endif

void portal_notice_enable(bool on) {
	__atomic_store_n(&enabled, on, __ATOMIC_RELEASE);
}

uint32_t portal_notice_active(void) {
	return __atomic_load_n(&active, __ATOMIC_ACQUIRE);
}

void portal_notice_displayed(uint32_t token) {
	if(token) __atomic_store_n(&displayed, token, __ATOMIC_RELEASE);
}

uint32_t portal_notice_late_count(void) {
	return __atomic_load_n(&late_count, __ATOMIC_RELAXED);
}

unsigned portal_notice_travellers(uint32_t token) {
	return __atomic_load_n(&who[token >> 1 & 1u], __ATOMIC_ACQUIRE);
}

uint32_t portal_notice_begin_for(bool nether, unsigned travellers) {
	if(!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE)) return 0;
	serial = (serial + 2u) & ~1u;
	if(!serial) serial = 2;
	uint32_t token = serial | (nether ? 1u : 0u);
	ptime_t start = time_get();
	ptime_t deadline = time_add_ms(start, 100);
#if CW_TEST_PROFILES
	present_begin(token, start);
#endif
	/* Drop any active G9 prio-65 server tick boost before waiting on main's
	 * 100 ms VI receipt: on Wii main is prio 64, so a boosted server would
	 * starve the exact thread that has to present this notice. */
	thread_g9_tick_boost_end();
	__atomic_store_n(&who[token >> 1 & 1u], (uint8_t)travellers, __ATOMIC_RELEASE);
	__atomic_store_n(&active, token, __ATOMIC_RELEASE);
	/* Minecraft.changeWorld:1259-1263 presents before saveWorld. R2 permits
	 * this bounded in-place scheduling delay, with no intervening tick.
	 * No mutex/seqlock is held on the server side here: standalone notices
	 * (solo / both travelling / paused) paint directly via portal_notice_frame,
	 * while single-traveller split-screen checkpoints run main's normal live
	 * client loop for the staying partner and paint portal_notice_draw_rect on
	 * the traveller's pane before acknowledging via gfx_frame_notice. */
	while(__atomic_load_n(&displayed, __ATOMIC_ACQUIRE) != token) {
		if(!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE))
			break;
		if(time_reached(time_get(), deadline)) {
			__atomic_fetch_add(&late_count, 1u, __ATOMIC_RELAXED);
			fprintf(stderr, "[portal_notice] late receipt_ms=%d\n",
				(int)time_diff_ms(start, time_get()));
			break;
		}
		/* Native scheduler sleep: thread_msleep also resumes an optional G9
		 * lease through another ACK wait. That deadline must not extend this
		 * UI-only 100 ms wait. Neither backend sleep depends on the server. */
		usleep(1000);
	}
	return token;
}

void portal_notice_end(uint32_t token) {
#if CW_TEST_PROFILES
	if(token) {
		__atomic_store_n(&active, 0u, __ATOMIC_RELEASE);
		present_end();
	}
#else
	if(token) __atomic_store_n(&active, 0u, __ATOMIC_RELEASE);
#endif
}
