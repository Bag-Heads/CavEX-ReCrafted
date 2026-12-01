/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef NETWORK_MAP_FILL_H
#define NETWORK_MAP_FILL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../platform/time.h"

/* HELD-MAP-3 map_stages: a DIAGNOSTIC-build switch, default 0 (release).
 * Wii diagnostic build: make EXTRA_DEFS=-DCW_MAPSTAGE_DIAG=1. */
#ifndef CW_MAPSTAGE_DIAG
#define CW_MAPSTAGE_DIAG 0
#endif

struct server_world;
/* ItemMap.func_28011_a: the sampled Y (not HeightMap), chosen block id,
 * and liquid-loop iterations, before averaging/voting. */
struct map_fill_column {
	int16_t y;
	uint8_t id, depth;
};
struct map_fill_summary {
	struct map_fill_column column[256];
};
enum map_fill_status {
	MAP_FILL_PENDING,
	MAP_FILL_READY,
	MAP_FILL_NEEDS_GENERATION,
	MAP_FILL_ERROR
};
struct map_fill_stats {
	uint32_t requests, completed, stale, absent, errors, deferred_columns;
	uint32_t submit_max_us, poll_max_us, copy_max_us, completion_max_us;
	size_t cache_bytes, snapshot_bytes, total_limit_bytes;
};
/* Lifecycle only: may wait for a prior snapshot. Never call from gameplay.
 * Strict MEM2 failure leaves it disabled; reset does not start the IO worker.
 */
bool map_fill_reset(void);
void map_fill_shutdown(void);
bool map_fill_active(void);
/* Owner tick boundary: at most one request and completion per world tick. */
void map_fill_tick(struct server_world* w);
/* Each local inventory owner has one 18x18 summary window. lane is 0 or 1,
 * independently of world slot, so separated split players cannot thrash.
 * The first admitted cold request starts the existing storage helper. */
enum map_fill_status map_fill_ready(struct server_world* w, unsigned lane,
									int32_t cx, int32_t cz);
bool map_fill_read(struct server_world* w, unsigned lane, int32_t x, int32_t z,
				   struct map_fill_column* out);
void map_fill_deferred(void);
void map_fill_get_stats(struct map_fill_stats* out);
/* Pure authoritative array sampler, shared by live and worker paths. */
void map_fill_sample_column(const uint8_t* ids, const uint8_t* heights,
							unsigned x, unsigned z,
							struct map_fill_column* out);

/* ---- MAPFILL S2 "Full 128": generation of the chunks a held map samples.
 * Beta ItemMap.func_28011_a:73 obtains EVERY sampled chunk through
 * World.getChunkFromBlockCoords -> ChunkProvider.prepareChunk, which loads
 * or generates it and runs the eligible populations (ChunkProvider.java:
 * 31-66). CaveWii keeps that insertion as ONE indivisible provider call
 * (server_world_load_chunk) so the Nether's shared hellRNG and the light
 * queue see exactly Beta's interleaving inside an insertion; only the wall
 * time between insertions differs. Requests are queued per world in the
 * sweep's visit order (a strict FIFO: a refused head keeps its place) and
 * ONE insertion is dispatched near the END of an admitted server update:
 * after walking's loads, the far ring, both evictors and the saves (the
 * invalidated-window close, entity-section collection, the network phase
 * and the motion flush still follow it, unbudgeted), against the update
 * deadline (debug.mapgen_deadline_ms, default 100: maintainer gate 11-07,
 * "TPS >= 19 and no single map update step > 100 ms"). SAVED chunks are
 * never read from the SD card on the tick (r2 ruling 2): the FIFO head's
 * verdict comes from S1's IO worker, which also keeps the saved chunk's
 * framed record off the tick; the head is then installed from that memory
 * copy through the ordinary loader (region_archive_serve_record +
 * server_world_load_chunk_hinted), in Beta's order, with its populations
 * (ChunkProvider.java:52-66). An ABSENT verdict reaches the loader too, so
 * a fresh chunk skips the loader's own stat/open and generates. Inserted
 * chunks are pinned against both evictors until every covering quadrant
 * inside the map window is populated; a population the provider had to
 * defer is owed and retried in order. Local-authority only. */
struct map_fill_gen_admission {
	uint32_t ticks_owed;	/* ticks owed BEYOND the executing one */
	int32_t elapsed_ms;		/* this server update so far (at its END); tests */
	/* WII2 (real-Wii c6_walk: two 103 ms updates with a <=55 ms map step):
	 * the server thread passes the elapsed span in MICROSECONDS (elapsed_ms
	 * truncated up to 1 ms away) and a measured RESERVE for the part of the
	 * update the admission cannot see -- the span before s_update_t0 and
	 * the epilogue after the map step (window close, entity sections,
	 * network phase, motion flush, carve boundary). 0 = none (tests). */
	uint32_t elapsed_us, reserve_us;
	int32_t prev_update_ms; /* the previous whole server update */
	int32_t deadline_ms;	/* the update deadline (default 100) */
	uint32_t pool_free;		/* column-pool slots to the cap; UINT32_MAX = none */
	uint32_t budget_occupied, budget_cap; /* transfer column budget (0 cap = off) */
	/* HELD-MAP: the server thread's own tick boost at this admission
	 * (thread_g9_tick_boost_instant): boost_on = this thread holds the boost
	 * now, boost_elapsed_us since its begin, boost_cap_us its hard cap.
	 * All 0 = no boost (tests, boost OFF, already capped). */
	bool boost_on;
	uint32_t boost_elapsed_us, boost_cap_us;
	bool blocked; /* loading / paused / lean / switch / save retry / stop */
	bool unthrottled; /* ORACLE REPLAY ONLY: no slack/owed/spacing/pool gate */
};
enum map_fill_gen_idle {
	MFG_IDLE_EMPTY,	   /* nothing queued for this world */
	MFG_IDLE_BLOCKED,  /* admission: session state */
	MFG_IDLE_OWED,	   /* admission: pacer owes ticks */
	MFG_IDLE_PREV,	   /* admission: previous update missed the deadline */
	MFG_IDLE_SLACK,	   /* admission: predicted insertion does not fit */
	MFG_IDLE_SPACING,  /* admission: K-tick spacing */
	MFG_IDLE_PINS,	   /* pin cap reached */
	MFG_IDLE_POOL,	   /* column pool has no headroom */
	MFG_IDLE_LIGHT,	   /* light hold / light-pinned neighbourhood: retry */
	MFG_IDLE_FAILED,   /* the provider refused the head: retry, same place */
	MFG_IDLE_OWNED,	   /* walking's gen_pending 3x3 owns the head: retry */
	MFG_IDLE_BUDGET,   /* transfer column budget: walking's reserve first */
	MFG_IDLE_PENDING,  /* the head's fresh S1 verdict (and record) not in yet */
	MFG_IDLE_CAP,	   /* HELD-MAP: a boosted unit would cross the boost cap */
	MFG_IDLE_COUNT
};
struct map_fill_gen_stats {
	/* units = fresh (generated, ABSENT verdict) + saved (installed from the
	 * worker's record) + sync_loads (ordinary loader, counted: a verdict
	 * error after 8 retries, a record the worker could not keep 3 times,
	 * or a retained record of the chunk) */
	uint32_t units, fresh, saved, sync_loads, failed, dropped, overbudget;
	uint32_t queue, queue_peak, requests, settled_skips;
	uint32_t pins, pins_peak, pin_releases, pin_drops, pin_force_drops;
	uint32_t owed, owed_peak, owed_done, owed_abandoned, stalls;
	uint32_t unit_last_us, unit_max_us, pred_terrain_ms, pred_pop_ms, pred_install_ms;
	uint32_t fill_ticks, fill_ticks_last; /* first request -> drained */
	uint32_t refreshes, verdict_errors, record_misses, stale_verdicts;
	uint32_t scan_max_us; /* the bounded pin scan (16 pins per update) */
	uint32_t attempts; /* dispatches that ran provider/populate code (ok or not) */
	/* r3b liveness (Opus N1 / Astra B3): head-of-line waits (slack, pending
	 * verdict, failed, owned, light), predictor agings (a stale worst sample
	 * or an unmeasured prior shrunk after 4 consecutive SLACK refusals of the
	 * same head), order holds walking took for the owed FIFO, and owed heads
	 * abandoned by the stall escape. */
	uint32_t hol_waits, agings;
	/* r3c (Astra B4): order_holds = another owner (walking) asked for a Nether
	 * population while the map owed an earlier one; order_runs = that owner
	 * ran the owed front itself first (FIFO order, its own budget) and went
	 * on; owed_hold_max = the longest an owed front stayed at the front
	 * (updates). A live obligation is never dropped for pressure; only a
	 * dead one (quadrant chunk gone) is abandoned (owed_abandoned). */
	uint32_t order_holds, order_runs, owed_hold_max;
	/* region files opened (fopen) inside a map attempt on the tick: the
	 * served-record install needs none; a nonzero value names a sync open */
	uint32_t sync_opens;
	/* installs of a chunk whose publication was still in flight (a retained
	 * "retiring" record): the ordinary loader serves it from the queued
	 * bytes in memory, no SD read */
	uint32_t retiring_installs; /* always 0 since WII1: see retiring_waits */
	/* WII1 (real Wii b6): region_io_wait calls taken inside a map attempt and
	 * the longest (the SD-write wait that made the 217 ms step), the longest
	 * attempt per kind, and heads that waited for their own in-flight
	 * publication to settle instead of touching the handle; retiring heads
	 * released on the tick once DURABLE (no batch seam needed) */
	uint32_t io_waits, io_wait_max_us, unit_max_fresh_us, unit_max_saved_us,
		unit_max_owed_us, retiring_waits, retiring_released;
	/* WII2: the last ADMITTED step -- elapsed at admission, predicted,
	 * reserve applied and the measured step; the same tuple frozen for the
	 * worst overbudget update (ob_update_us = that whole update) so the Wii
	 * telemetry says WHY the admission let it through; short_max_us = the
	 * largest under-prediction (actual - predicted) of the run */
	uint32_t adm_elapsed_us, adm_pred_us, adm_reserve_us, adm_actual_us;
	uint32_t ob_elapsed_us, ob_pred_us, ob_actual_us, ob_update_us, short_max_us;
	/* HELD-MAP: the longest run of consecutive CAP refusals of one head, and
	 * the liveness fallbacks (a held head admitted across the cap, priced
	 * with its class's measured post-cap surcharge once one is measured) */
	uint32_t cap_streak_max, cap_fallbacks;
	uint32_t idle[MFG_IDLE_COUNT];
};
#ifdef CAVEWII_SERVER_LOCAL_TEST
/* Test seam: a measured sample for part 0 terrain / 1 population / 2 install
 * of world `world`, as a dispatch would have noted it. */
void map_fill_test_note_part(unsigned world, unsigned part, uint32_t ms);
#endif
/* Sweep bookkeeping: the chunk window one lane's sweep covers this update
 * (settlement of pins is judged against it), then one call per sampled
 * pixel in Beta's visit order. A resident or settled chunk is never queued. */
void map_fill_window(const struct server_world* w, unsigned lane, int32_t cx0,
					 int32_t cz0, int32_t cx1, int32_t cz1);
void map_fill_request(struct server_world* w, unsigned lane, int32_t cx,
					  int32_t cz);
/* Server-update tail: at most ONE insertion or owed population for this
 * world; releases at most two settled pins (scanning at most 16). Returns
 * true when the world changed (insertion or population). *attempted is set
 * when provider/populate code ran at all, succeeded or refused: a failed
 * attempt used the update's budget too (Sol r2 N2), the caller stops. */
bool map_fill_gen_service(struct server_world* w,
						  const struct map_fill_gen_admission* adm,
						  bool* attempted);
bool map_fill_gen_pinned(const struct server_world* w, int32_t cx, int32_t cz);
/* HELD-MAP-3 map_stages (diagnostic, ungraded): the server thread calls this
 * with the whole update's wall-clock span (the 100 ms gate's own t0 / t1)
 * after every update; an update that ran a map unit folds that unit (stage
 * split, before = t0 to unit start, tail = unit end to t1) into the window
 * and, telemetry on and no map_overbudget row waiting, stages the window
 * in the MAPOB mailbox; call it after t1 (it is outside the measured span).
 * format = that window as one JSON row (0 = no unit in the window or the row
 * does not fit cap). */
#if CW_MAPSTAGE_DIAG
void map_fill_stages_update_end(ptime_t t0, ptime_t t1);
size_t map_fill_stages_format(char* dst, size_t cap);
#endif
void map_fill_gen_get_stats(struct map_fill_gen_stats* out);
/* The previous update (which carried a map insertion) missed the deadline. */
void map_fill_gen_note_overbudget(uint32_t update_us);
/* Config (debug.mapgen_interval / _pin_max / _deadline_ms): applied at the
 * next map_fill_reset too. interval 0 -> 1; pin_max clamps to the hard cap;
 * deadline 0 keeps the current value (default 100 ms). */
void map_fill_gen_configure(unsigned interval_ticks, unsigned pin_max,
							unsigned deadline_ms);
#define MAP_FILL_GEN_PIN_CAP 160u
#define MAP_FILL_GEN_OWED_CAP 64u
/* HELD-MAP: consecutive CAP refusals of one head before the liveness
 * fallback admits it across the boost cap (priced with the class's measured,
 * halving post-cap surcharge once one exists). 8 updates = 0.4 s at 20 TPS;
 * from 2x this many on, only the plain slack test applies (C72 r2 bound). */
#define MAP_FILL_GEN_CAP_HOLD 8u

#endif
