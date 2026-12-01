/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef CW_MAP_OVERBUDGET_H
#define CW_MAP_OVERBUDGET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* Server-owned observations only. No field participates in admission.
 * kind: 0 fresh, 1 saved record, 2 owed population, 3 synchronous fallback.
 * Samples are newest-first, ms and ages in this world's service calls.
 * phase_valid: save/load costs and closed save-loop span THROUGH THE UNIT,
 * not the following epilogue. UINT32_MAX actual_pops means recorder absent. */
#define MAP_OVERBUDGET_SPANS 10u /* == HW_US_SPANS (static-asserted) */
struct map_overbudget {
 uint64_t world_time;
 uint32_t sequence, detect_sequence, rzt;
 int32_t dimension, x, z;
 uint32_t kind, first_part, predicted_pops, actual_pops;
 uint32_t elapsed_us, predicted_us, reserve_us, actual_us, update_us, deadline_us;
 uint32_t scan_ms, slack_refusals, slack_streak, unthrottled, succeeded;
 uint32_t part_n[2], part_keep[2], prior_age[2], part_value_ms[2];
 uint32_t part_ms[2][4], part_age[2][4];
 uint32_t floor_ms, floor_age, floor_n, floor_keep, floor_expired;
 uint32_t floor_sample_ms[4], floor_sample_age[4];
 uint32_t phase_valid, save_us, load_us, save_loop_us, skipped;
 /* v2 MAPSNAP (diagnostic, no admission input). WHEN the unit ran:
  * clock_admit_us = boost lease clock just before the unit, unit_clock_us
  * = the same clock across the unit (cross-check of actual_us). boost_* =
  * tick boost state at admit / measure; start/cap instants are signed us
  * relative to clock_admit_us (latest boost start, latest cap instant, raw:
  * meaningful only with cap_seq_* > 0 / boosted). cap_seq_measure !=
  * cap_seq_admit = the 60 ms cap fired INSIDE the unit. frame_* = main
  * frame tails, vi_* = VI pre-retrace IRQs (wii/gfx.c, 0 on PC): frames that ran during the
  * unit = MAIN preempted it. close_* = the admitted update's own final
  * partition from the hw_update recorder at its end (close_valid=0 when
  * that update's end was not seen by detection time). */
 uint32_t clock_admit_us, unit_clock_us;
 uint32_t boost_enabled, boost_owner, boost_cap_us, boosted_admit, boosted_measure;
 int32_t boost_start_rel_us, cap_at_rel_us;
 uint32_t cap_seq_admit, cap_seq_measure;
 uint32_t frame_admit, frame_measure, vi_admit, vi_measure;
 uint32_t close_valid, close_elapsed_us, close_provider_us, close_provider_n;
 uint32_t close_span_us[MAP_OVERBUDGET_SPANS];
};
/* One owner-thread instant: boost lease clock + boost state, frame, VI. */
struct map_overbudget_instant {
 uint32_t now_us, enabled, owner, boosted, start_us, cap_us, cap_seq, cap_at_us;
 uint32_t frame, vi;
};
/* Pure: the v2 fields from the two instants around one unit. */
static inline void map_overbudget_apply_instants(struct map_overbudget* r,
 const struct map_overbudget_instant* a, const struct map_overbudget_instant* m) {
 r->clock_admit_us = a->now_us;
 r->unit_clock_us = m->now_us - a->now_us;
 r->boost_enabled = a->enabled; r->boost_owner = a->owner;
 r->boost_cap_us = a->cap_us;
 r->boosted_admit = a->boosted; r->boosted_measure = m->boosted;
 r->boost_start_rel_us = (int32_t)(a->start_us - a->now_us);
 r->cap_seq_admit = a->cap_seq; r->cap_seq_measure = m->cap_seq;
 r->cap_at_rel_us = (int32_t)(m->cap_at_us - a->now_us);
 r->frame_admit = a->frame; r->frame_measure = m->frame;
 r->vi_admit = a->vi; r->vi_measure = m->vi;
}
/* These are all called by the map-fill/server owner, never by main/sender. */
void map_fill_mapob_context(uint32_t rzt, uint64_t world_time);
void map_fill_mapob_emit(void);
uint32_t hw_mapob_population_count(unsigned dim);
uint32_t hw_mapob_sequence(void);
void hw_mapob_cost(struct map_overbudget* out);
/* MAPSNAP: one instant (no lock, no clock other than the boost lease clock);
 * close fills close_* when the recorder saw that update end. */
void hw_mapob_instant(struct map_overbudget_instant* out);
void hw_mapob_close(struct map_overbudget* r);
size_t hw_telemetry_format_map_overbudget(char*, size_t, const struct map_overbudget*);
#endif
