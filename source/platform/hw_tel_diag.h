#ifndef CW_TEST_PROFILES
#include "../game/test_profiles.h"
#endif
#line 1
#if CW_TEST_PROFILES
#line 1
/* Retained diagnostic mailboxes. Each slot has one producer; main consumes.
	* The producer owns its static payload until stage, then leaves it untouched
 * until pending is false (the sender ring has copied it). No allocation. */
#else
#line 1
/* Retained diagnostic mailboxes. Each slot has one producer; main consumes.
 * The producer owns its static line until stage, then leaves it untouched
 * until pending is false (the sender ring has copied it). No allocation. */
#endif
#if CW_TEST_PROFILES
#line 1
#else
#line 3
#endif
#ifndef CW_HW_TEL_DIAG_H
#define CW_HW_TEL_DIAG_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#if CW_TEST_PROFILES
#line 9
#include "../game/test_profiles.h"
#else
#line 9
#endif
#if CW_TEST_PROFILES
#line 7
#else
#line 8
#endif
enum hw_tel_diag_kind { HW_DIAG_CARVE, HW_DIAG_MAPOB, HW_DIAG_CHURN,
	HW_DIAG_POOL, HW_DIAG_HOLES,
	HW_DIAG_ADMIT,  /* C42: one client capacity-admission decision (rare, event-driven) */
	HW_DIAG_SCREEN, /* C42: open screen of each local player (on change, else 10 s) */
	HW_DIAG_RIDE,   /* C66: one ride/mount refusal (rare, event-driven, rate-limited at source) */
#if CW_TEST_PROFILES
#line 15
	HW_DIAG_TRAVEL, /* Travel checkpoint, server producer; retained until admitted. */
#if CW_TEST_PROFILES
	HW_DIAG_MAIN_WAIT, /* Completed long main wait, at most one row per minute. */
#endif
	HW_DIAG_TRAVEL_DESTINATION, /* Separate from the later guest commit. */
	/* TRAVEL-FIX: loading-notice presentation per travel checkpoint. One
	 * mailbox: the rows wait in portal_notice.c's own queue and main stages
	 * the oldest one here when this mailbox is empty (PRESENT-FIX). */
	HW_DIAG_PRESENT,
	HW_DIAG_COUNT,
	HW_DIAG_RAW = 0x80 /* Stage raw payload; ordinary callers still stage text. */ };
#define HW_TRAVEL_LINE_SIZE 400u
#define HW_MAIN_WAIT_LINE_SIZE 240u
/* One template supplies both printf conversions and the compile-time bound. */
#define HW_TRAVEL_ROW(U64, U32, REASON, OK) \
	"{\"event\":\"travel_checkpoint\",\"v\":1,\"up_ms\":" U64 "," \
	"\"seq\":" U32 ",\"lost\":" U32 ",\"reason\":\"" REASON "\",\"ok\":" OK "," \
	"\"level_state_us\":" U32 ",\"undo_journal_us\":" U32 "," \
	"\"secondary_worlds_us\":" U32 ",\"chunk_save_us\":" U32 "," \
	"\"region_sync_us\":" U32 ",\"level_dat_us\":" U32 "," \
	"\"total_us\":" U64 ",\"published_chunks\":" U32 ",\"payload_bytes\":" U32 "}"
#define HW_MAIN_WAIT_ROW(U64, U32, CALL, PTR, MUTEX) \
	"{\"event\":\"main_wait\",\"v\":1,\"up_ms\":" U64 ",\"seq\":" U32 ",\"lost\":" U32 ",\"n\":" U32 "," \
	"\"call\":\"" CALL "\",\"object\":\"" PTR "\",\"mutex\":\"" MUTEX "\",\"holder\":" U32 ",\"us\":" U32 "}"
/* frames = unique notice frames latched by the display (a repeated scan of
 * one framebuffer is not a frame); gap_max_us = longest time without a new
 * one, counted from the request and up to the end of the checkpoint;
 * s = up to HW_PRESENT_SAMPLES scheduler samples taken by the display retrace
 * while a gap passed 0.1 s, 0.4 s, 1.6 s: [gap_us, run (0 main, 1 tick owner,
 * 2 other), run_prio, run_base, main_state (255 = running or unknown),
 * main_prio, main_pc, main_lr, main_wait, owner_state, owner_prio, owner_base,
 * boost_us (0 = not boosted)]. Priorities are libogc values (higher runs first). */
#define HW_PRESENT_SAMPLES 3u
#define HW_PRESENT_WORDS 13u
#define HW_PRESENT_LINE_SIZE 768u
#define HW_PRESENT_HEAD(U64, U32) 	"{\"event\":\"travel_present\",\"v\":1,\"up_ms\":" U64 ",\"seq\":" U32 ",\"lost\":" U32 "," 	"\"token\":" U32 ",\"late\":" U32 ",\"frames\":" U32 ",\"gap_max_us\":" U32 "," 	"\"total_us\":" U32 ",\"s\":["
#define HW_PRESENT_FORMAT HW_PRESENT_HEAD("%llu", "%u")
struct hw_present_diag {
	uint64_t up_ms;
	uint32_t seq, lost, token, late, frames, gap_max_us, total_us, samples;
	uint32_t s[HW_PRESENT_SAMPLES][HW_PRESENT_WORDS];
};
_Static_assert(sizeof(HW_PRESENT_HEAD("18446744073709551615", "4294967295"))
	+ HW_PRESENT_SAMPLES * (HW_PRESENT_WORDS * 11u + 2u) + 3u <= HW_PRESENT_LINE_SIZE,
	"presentation row plus NUL must fit");
#define HW_TRAVEL_FORMAT HW_TRAVEL_ROW("%llu", "%u", "%s", "%s")
#define HW_MAIN_WAIT_FORMAT HW_MAIN_WAIT_ROW("%llu", "%u", "%s", "%p", "%s")
#define HW_DIAG_U64_MAX "18446744073709551615"
#define HW_DIAG_U32_MAX "4294967295"
_Static_assert(sizeof(HW_TRAVEL_ROW(HW_DIAG_U64_MAX, HW_DIAG_U32_MAX,
	"guest_travel", "false")) <= HW_TRAVEL_LINE_SIZE, "travel row plus NUL must fit");
_Static_assert(sizeof(HW_MAIN_WAIT_ROW(HW_DIAG_U64_MAX, HW_DIAG_U32_MAX,
	"channel_receive", "0xffffffffffffffff", "column_backing")) <= HW_MAIN_WAIT_LINE_SIZE,
	"main wait row plus NUL must fit");
/* Travel payloads are immutable while pending; MAIN formats at admission. */
struct hw_travel_diag {
	uint64_t up_ms, total_us;
	uint32_t seq, lost, us[6], chunks, bytes;
	const char* reason;
	bool ok;
};
#else
#line 14
	HW_DIAG_COUNT };
#endif
#if CW_TEST_PROFILES
#line 48
#else
#line 14
#endif
#define HW_DIAG_PERIOD_MS 2000u /* B16 cadence + real sender model: no extra refusals. */
/* C42 r2 (Sol R37): SCREEN and ADMIT are each sent at most once per this
 * interval, so a producer that refills them can take at most one of every
 * HW_DIAG_CAPPED_MS / HW_DIAG_PERIOD_MS (= 10) slots each from the rows below
 * them: POOL keeps its old share minus <= 3 rows/min per capped kind. */
#define HW_DIAG_CAPPED_MS 20000u
struct hw_tel_diag_slot { const char* line; uint32_t pending, waits; };
struct hw_tel_diag_queue {
#if CW_TEST_PROFILES
#line 59
	const char* (*prepare)(unsigned kind, const char* payload);
#else
#line 23
#endif
#if CW_TEST_PROFILES
#line 57
#else
#line 22
#endif
	struct hw_tel_diag_slot slot[HW_DIAG_COUNT];
	uint64_t offered_ms;
	uint64_t capped_ms[HW_DIAG_COUNT]; /* C42 r2: last offer of a capped kind */
	bool capped_sent[HW_DIAG_COUNT];
	uint32_t no_client, waits;
	unsigned next_urgent;
	bool offered;
};
static inline bool hw_tel_diag_pending(const struct hw_tel_diag_queue* q,
	unsigned kind) {
	return __atomic_load_n(&q->slot[kind].pending, __ATOMIC_ACQUIRE) != 0;
}
static inline bool hw_tel_diag_stage(struct hw_tel_diag_queue* q,
	unsigned kind, const char* line) {
#if CW_TEST_PROFILES
#line 74
	unsigned raw = kind & HW_DIAG_RAW;
	kind &= ~HW_DIAG_RAW;
#else
#line 37
#endif
#if CW_TEST_PROFILES
#line 73
#else
#line 36
#endif
	if(hw_tel_diag_pending(q, kind)) return false;
	q->slot[kind].line = line;
#if CW_TEST_PROFILES
#line 78
	__atomic_store_n(&q->slot[kind].pending, raw ? 2u : 1u, __ATOMIC_RELEASE);
#else
#line 39
	__atomic_store_n(&q->slot[kind].pending, 1u, __ATOMIC_RELEASE);
#endif
#if CW_TEST_PROFILES
#line 76
#else
#line 39
#endif
	return true;
}
/* Exactly one call at main's frame tail, after ordinary producers. A row
 * waiting for rate, connection, priority or admission retains its mailbox. */
static inline bool hw_tel_diag_frame(struct hw_tel_diag_queue* q,
	uint64_t now_ms, bool connected, bool (*emit)(const char*)) {
	int chosen = -1;
	/* Minute-rate rows outrank the 1 Hz pool sample, which is restaged every
	 * heartbeat and would otherwise starve them (R16). */
	unsigned order[HW_DIAG_COUNT] = {q->next_urgent, q->next_urgent ^ 1u,
#if CW_TEST_PROFILES
#line 89
		HW_DIAG_TRAVEL_DESTINATION, HW_DIAG_TRAVEL,
#if CW_TEST_PROFILES
		HW_DIAG_MAIN_WAIT,
#endif
		HW_DIAG_PRESENT,
#else
#line 50
#endif
#if CW_TEST_PROFILES
#line 90
#else
#line 49
#endif
		HW_DIAG_ADMIT, HW_DIAG_RIDE, HW_DIAG_CHURN, HW_DIAG_HOLES, HW_DIAG_SCREEN, HW_DIAG_POOL};
	bool pending = false;
	bool due = !q->offered || now_ms - q->offered_ms >= HW_DIAG_PERIOD_MS;
	for(unsigned i = 0; i < HW_DIAG_COUNT; i++) {
		unsigned k = order[i];
		if(!hw_tel_diag_pending(q, k)) continue;
		pending = true;
		/* C42 r2: a capped kind offered within HW_DIAG_CAPPED_MS waits
		 * (retained, counted in waits) and yields the slot to rows below. */
		bool capped = (k == HW_DIAG_ADMIT || k == HW_DIAG_SCREEN) && q->capped_sent[k]
			&& now_ms - q->capped_ms[k] < HW_DIAG_CAPPED_MS;
		if(chosen < 0 && due && connected && !capped) chosen = (int)k;
		else { q->slot[k].waits++; q->waits++; }
	}
	if(chosen < 0) {
		if(pending && !connected) q->no_client++;
		return false;
	}
	q->offered = true; q->offered_ms = now_ms;
	if(chosen == HW_DIAG_ADMIT || chosen == HW_DIAG_SCREEN) {
		q->capped_sent[chosen] = true;
		q->capped_ms[chosen] = now_ms;
	}
	if(chosen < 2) q->next_urgent = (unsigned)chosen ^ 1u;
#if CW_TEST_PROFILES
#line 117
	const char* line = q->slot[chosen].line;
	if(__atomic_load_n(&q->slot[chosen].pending, __ATOMIC_RELAXED) == 2u)
		line = q->prepare((unsigned)chosen, line);
	if(emit(line)) {
#else
#line 74
	if(emit(q->slot[chosen].line))
#endif
#if CW_TEST_PROFILES
#line 118
#else
#line 74
#endif
		__atomic_store_n(&q->slot[chosen].pending, 0u, __ATOMIC_RELEASE);
#if CW_TEST_PROFILES
#line 122
	} else { q->slot[chosen].waits++; q->waits++; }
#else
#line 76
	else { q->slot[chosen].waits++; q->waits++; }
#endif
#if CW_TEST_PROFILES
#line 120
#else
#line 76
#endif
	return true;
}
/* C42 admit_diag: one client capacity-admission decision, recorded by
 * client_admission.c with plain stores (no allocation, no formatting) and
 * formatted by main at its frame tail (hw_telemetry_format_admit_diag). */
enum hw_admit_branch {
	HW_ADMIT_BRANCH_NONE = 0,       /* refused before any branch (disabled/bad slot/busy/context) */
	HW_ADMIT_BRANCH_NEW,            /* new reservation: need vs free - margin - held */
	HW_ADMIT_BRANCH_SHARE_PRIMARY,  /* player 0's own world at this generation */
	HW_ADMIT_BRANCH_SHARE_HELD,     /* the slot already holds this world */
	HW_ADMIT_BRANCH_SHARE_RESIDENT, /* a ready, viewed context of this world */
	HW_ADMIT_BRANCH_OP,             /* COMMIT/RELEASE refusal (unknown ticket) */
	HW_ADMIT_BRANCH_COUNT
};
enum hw_admit_actor { HW_ADMIT_ACTOR_UNKNOWN = 0, HW_ADMIT_ACTOR_HOST,
	HW_ADMIT_ACTOR_GUEST };
#define HW_ADMIT_DIM_UNKNOWN (-128)
struct hw_admit_diag {
	uint64_t up_ms;
	uint32_t seq, lost;            /* decisions recorded / overwritten unsent */
	uint32_t request_id, ticket, generation;
	uint8_t op, slot, actor, branch, result;
	int8_t from_dim, to_dim;       /* HW_ADMIT_DIM_UNKNOWN = not known here */
	bool respawn;                  /* CLIN_RESPAWN_CAP_ID_BIT request */
	bool budget_read;              /* false: refused before the budget was read */
	bool ctx_read;                 /* NEW branch: context-pool numbers valid */
	uint64_t arena1_free, mem2_free; /* UINT64_MAX = not gated (PC / no carve) */
	uint64_t held_mem1, held_mem2;
	uint32_t margin_mem1, margin_mem2;
	uint32_t req_mem1, req_mem2;   /* the request's bytes (a share checks 0 more) */
	uint32_t ctx_in_use, ctx_held, ctx_pool;
	/* C43 (v2): held_mem1 above is the GROSS reservation total (unchanged
	 * meaning); the decision compares held1_net = gross - resident1, where
	 * resident1 is what COMMITTED tickets' own worlds already allocated in
	 * the classes their need counted (capped per ticket). would_refuse_old:
	 * the pre-C43 rule (gross held) would have refused at the budget step.
	 * Valid when budget_read || ctx_read (would_refuse_old: budget_read). */
	uint64_t held1_gross, held1_net, resident1;
	bool would_refuse_old;
	/* C45 (v3) E2: the host's own departing-world ticket remainder taken out
	 * of held1_net for a share_resident return (decision = held1_net -
	 * departing_credit), and the guard that decided it (HW_ADMIT_CREDIT_*;
	 * NONE = not a share_resident decision). Valid when budget_read. */
	uint64_t departing_credit;
	uint8_t credit_guard;
	/* ADMITREUSE (v4): NEW-branch shell credit. Free pooled chunk shells
	 * (chunk.c pool, read at the decision) serve that many of the need's
	 * shells with no malloc, so credit_shells x the slot stride is taken off
	 * the SHELL part of the need; the decision compares charged_mem1 (=
	 * req_mem1 - credit_bytes). shell_guard: HW_ADMIT_SHELL_*; NONE = not
	 * evaluated. shell_read: the pool fields are valid (budget read on the
	 * NEW branch). heap_ford/heap_top: newlib mallinfo fordblks/keepcost at
	 * the decision, recorded only, never used (heap_read false: not read). */
	bool shell_read, heap_read;
	bool ring_read; /* r2 (R44): ring_outstanding was computed */
	uint8_t shell_guard;
	uint32_t shell_pool[4]; /* slabs, live, free slots, fallback live */
	uint32_t need_shells, shell_promised, shell_holdback, credit_shells;
	uint32_t credit_bytes, charged_mem1;
	uint32_t heap_ford, heap_top;
	/* r2 (R44): shells the live client view rings still have to allocate
	 * (target ring columns not installed x COLUMN_HEIGHT), taken off before
	 * the credit; null unless ring_read. */
	uint32_t ring_outstanding;
};
enum {
	HW_ADMIT_SHELL_NONE = 0,       /* not evaluated (refused before the budget) */
	HW_ADMIT_SHELL_APPLIED,        /* credit_shells > 0 taken off the shell part */
	HW_ADMIT_SHELL_BRANCH,         /* a share branch: shells never credited */
	HW_ADMIT_SHELL_RESPAWN,        /* a guest respawn reserve: never credited */
	HW_ADMIT_SHELL_NO_SHELL_PART,  /* request names no shells (legacy) or too many */
	HW_ADMIT_SHELL_POOL_UNHEALTHY, /* a fallback shell is live, or no slab exists */
	HW_ADMIT_SHELL_ZERO_AVAIL,     /* free - holdback - promised - rings leaves nothing */
	HW_ADMIT_SHELL_RING_UNKNOWN,   /* a live view ring's target/installed unreadable */
	HW_ADMIT_SHELL_COUNT
};
enum {
	HW_ADMIT_CREDIT_NONE = 0,     /* not evaluated (other branch / refused early) */
	HW_ADMIT_CREDIT_APPLIED,      /* credit given (may be 0 B if fully resident) */
	HW_ADMIT_CREDIT_RESPAWN,      /* a guest respawn request: never credited */
	HW_ADMIT_CREDIT_SLOT0,        /* departing primary is slot 0 (never retired) */
	HW_ADMIT_CREDIT_PARTNER,      /* departing world not viewed by the host alone */
	HW_ADMIT_CREDIT_OTHER_TICKET, /* another ticket names the departing slot */
	HW_ADMIT_CREDIT_NO_TICKET,    /* no COMMITTED owner ticket of that live world */
	HW_ADMIT_CREDIT_COUNT
};
#endif
