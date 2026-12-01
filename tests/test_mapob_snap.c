/* GPL-3.0-or-later. MAPSNAP: map_overbudget v2 fields. The real admission,
 * capture and detection code of map_fill.c run against a controlled provider
 * and clock; the real tick boost (thread.c), update recorder and frame
 * counter (hw_telemetry.c) supply the new instants. Forces overbudget
 * updates and checks the frozen record, the four-record bound, the closing
 * partition of the admitted update and the saturated row width. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define time_get mapob_clock
#define server_world_load_chunk_hinted mapob_load
#define hw_telemetry_active mapob_active
#define hw_telemetry_diag_stage mapob_stage
#define hw_telemetry_diag_pending mapob_staged
#include "../source/network/map_fill.c"
#undef time_get
#undef server_world_load_chunk_hinted
#undef hw_telemetry_active
#undef hw_telemetry_diag_stage
#undef hw_telemetry_diag_pending
#include "../source/platform/map_overbudget.h"
#include "../source/platform/thread.h"
static uint64_t clock_us = 1000000;
static unsigned provider_frames;
static char emitted[2304];
static unsigned emit_attempts;
bool mapob_active(void) { return true; }
bool mapob_staged(enum hw_tel_diag_kind kind) { (void)kind; return false; }
bool mapob_stage(enum hw_tel_diag_kind kind, const char* line) {
 assert(kind == HW_DIAG_MAPOB);
 emit_attempts++; snprintf(emitted, sizeof emitted, "%s", line); return true;
}
ptime_t mapob_clock(void) {
 return (ptime_t){.tv_sec = clock_us / 1000000, .tv_nsec = (clock_us % 1000000) * 1000};
}
static uint32_t lease_clock(void) { return (uint32_t)clock_us; }
/* The provider: 48,418 us of wall time in which MAIN ran provider_frames
 * frame tails (as a preempting MAIN would on Broadway). */
bool mapob_load(struct server_world* w, w_coord_t x, w_coord_t z,
 struct server_chunk** out, enum server_world_probe_hint hint) {
 static struct server_chunk chunk;
 (void)w; (void)x; (void)z; (void)hint;
 hw_update_provider_enter();
 clock_us += 48418;
 for(unsigned i = 0; i < provider_frames; i++) hw_telemetry_diag_frame_end();
 hw_update_provider_leave(0, 0, 48418);
 *out = &chunk; return true;
}
static struct server_world world;
/* One server update carrying one fresh map unit at elapsed `elapsed` us;
 * close = the update recorder sees its end (epilogue epi_us). */
static void update(unsigned seq, uint32_t elapsed, uint32_t epi_us, bool close) {
 struct map_gen_world* g = &s_fill->gen[0];
 g->pin_count = 0; g->head = 0; g->count = 1;
 g->queue[0] = (struct map_gen_req){.x = (int)seq, .z = -9, .generation = 7};
 g->head_fresh = true; g->head_x = seq; g->head_z = -9; g->head_generation = 7;
 g->win_valid[0] = true; g->win_x0[0] = -100; g->win_x1[0] = 100;
 g->win_z0[0] = -100; g->win_z1[0] = 100;
 struct map_fill_entry* e = &s_fill->entry[slot_for(0, seq, -9)];
 *e = (struct map_fill_entry){.x = seq, .z = -9, .generation = 7, .state = MF_ABSENT};
 /* A known 32 ms prediction: the whole four-sample window is reseeded. */
 for(unsigned k = 0; k < MAP_GEN_PRED_WINDOW; k++) part_note(g, 0, 32);
 memset(g->whole_n, 0, sizeof g->whole_n);
 const uint32_t t0 = (uint32_t)clock_us;
 thread_g9_tick_boost_begin(); /* the tick's boost starts with the update */
 hw_update_begin_at(t0, 0, 0, 100000);
 clock_us += elapsed;
 map_fill_mapob_context(3000 + seq, 106 + seq);
 struct map_fill_gen_admission adm = {.elapsed_us = elapsed, .deadline_ms = 100,
  .reserve_us = 777, .pool_free = UINT32_MAX};
 bool attempted = false;
 (void)map_fill_gen_service(&world, &adm, &attempted);
 assert(attempted);
 (void)hw_update_span_enter_at(HW_US_EPILOGUE, (uint32_t)clock_us);
 clock_us += epi_us;
 if(close) hw_update_end_at((uint32_t)clock_us, 0, 0);
 thread_g9_tick_boost_end();
}
/* The next update's map tail: the production gate. */
static void tail(uint32_t update_us) {
 if(update_us > 100000) map_fill_gen_note_overbudget(update_us);
}
int main(void) {
 setvbuf(stdout, NULL, _IONBF, 0);
 s_fill = calloc(1, sizeof *s_fill); assert(s_fill);
 s_fill->gen_interval = 1; s_fill->gen_pin_max = 128;
 dict_server_chunks_init(world.chunks);
 world.generation = 7; world.dimension = WORLD_DIM_OVERWORLD;
 hw_chunk_cost_reset(); hw_update_reset();
 thread_g9_lease_test_clock(lease_clock);
 thread_g9_tick_boost_configure(true, 60);
 thread_g9_tick_boost_local(true, 63);

 /* A: B16 event 1 shape -- 52,158 us in, 48,418 us unit, 260 us after. */
 provider_frames = 2;
 update(1, 52158, 260, true);
 tail(100836);
 struct map_overbudget a;
 assert(map_fill_mapob_peek(&a));
 assert(a.x == 1 && a.z == -9 && a.dimension == WORLD_DIM_OVERWORLD && a.kind == 0);
 assert(a.rzt == 3001 && a.world_time == 107 && a.sequence == 1 && a.phase_valid);
 assert(a.elapsed_us == 52158 && a.predicted_us == 32000 && a.reserve_us == 777);
 assert(a.actual_us == 48418 && a.update_us == 100836 && a.deadline_us == 100000);
 assert(a.predicted_pops == 0 && a.part_ms[0][0] == 32);
 /* v2: when it ran */
 assert(a.unit_clock_us == 48418);
 assert(a.boost_enabled == 1 && a.boost_owner == 1 && a.boost_cap_us == 60000);
 assert(a.boosted_admit == 1 && a.boosted_measure == 1);
 assert(a.boost_start_rel_us == -52158); /* boost began with the update */
 assert(a.cap_seq_admit == 0 && a.cap_seq_measure == 0);
 assert(a.frame_measure - a.frame_admit == 2); /* MAIN ran during the unit */
 assert(a.vi_admit == 0 && a.vi_measure == 0); /* PC: no VI */
 /* v2: the admitted update's own closing partition */
 assert(a.close_valid == 1 && a.close_elapsed_us == 52158 + 48418 + 260);
 assert(a.close_provider_us == 48418 && a.close_provider_n == 1);
 assert(a.close_span_us[HW_US_EPILOGUE] == 260);
 assert(a.close_span_us[HW_US_RESIDUAL] == 52158 + 48418);
 map_fill_mapob_emit();
 assert(emit_attempts == 1 && strstr(emitted, "\"v\":2,"));
 assert(strstr(emitted, ",\"clock_us\":["));
 assert(strstr(emitted, ",48418],\"boost\":[1,1,60000,1,1,-52158,0,0,"));
 assert(strstr(emitted, "\"close\":[1,100836,48418,1],\"close_spans\":[100576,0,0,0,0,0,260,0,0,0]}"));
 printf("ROW %s\n", emitted);
 assert(!map_fill_mapob_peek(&a));

 /* B: a non-overbudget update leaves no record; the next admission
  * overwrites the scratch and its close slot. */
 provider_frames = 0;
 update(2, 1000, 100, true);
 tail(49518);
 assert(!map_fill_mapob_peek(&a));

 /* C: the update's end not seen by detection -> close_valid 0, no stale close. */
 update(3, 52000, 100, false);
 tail(100518);
 assert(map_fill_mapob_peek(&a) && a.x == 3 && a.close_valid == 0 && a.close_elapsed_us == 0);
 map_fill_mapob_pop();

 /* D: only the first four undelivered records are kept; later ones count. */
 for(unsigned i = 10; i < 16; i++) { update(i, 60000, 100, true); tail(108518); }
 for(unsigned i = 10; i < 14; i++) {
  assert(map_fill_mapob_peek(&a) && a.x == (int)i && a.skipped == 2);
  assert(a.close_valid && a.close_elapsed_us == 60000 + 48418 + 100);
  map_fill_mapob_pop();
 }
 assert(!map_fill_mapob_peek(&a));

 /* E: the cap instants (Wii IRQ cap; pure derivation, no PC timer). */
 struct map_overbudget r; memset(&r, 0, sizeof r);
 struct map_overbudget_instant in = {.now_us = 5052158u, .enabled = 1, .owner = 1,
  .boosted = 1, .start_us = 5000000u, .cap_us = 60000, .cap_seq = 7, .cap_at_us = 4000000u,
  .frame = 900, .vi = 1800};
 struct map_overbudget_instant out = in;
 out.now_us = 5100576u; out.boosted = 0; out.cap_seq = 8; out.cap_at_us = 5060000u;
 out.frame = 902; out.vi = 1803;
 map_overbudget_apply_instants(&r, &in, &out);
 assert(r.unit_clock_us == 48418 && r.boost_start_rel_us == -52158);
 assert(r.boosted_admit == 1 && r.boosted_measure == 0);
 assert(r.cap_seq_admit == 7 && r.cap_seq_measure == 8); /* capped INSIDE */
 assert(r.cap_at_rel_us == 7842); /* 7.8 ms into the unit */
 assert(r.frame_measure - r.frame_admit == 2 && r.vi_measure - r.vi_admit == 3);
 /* wrap: lease clock wraps at 2^32 us */
 in.now_us = 0xFFFFF000u; out.now_us = 0x00001000u; in.start_us = 0xFFFF0000u;
 map_overbudget_apply_instants(&r, &in, &out);
 assert(r.unit_clock_us == 0x2000u && r.boost_start_rel_us == -0xF000);

 /* F: saturated width stays inside the observer line with envelope room. */
 memset(&r, 255, sizeof r);
 r.x = r.z = r.dimension = r.boost_start_rel_us = r.cap_at_rel_us = INT32_MIN;
 char line[1900];
 size_t n = hw_telemetry_format_map_overbudget(line, sizeof line, &r);
 assert(n && n < 1880 && n + 480 < 2303 && line[n - 1] == '}');
 printf("MAX_MAPOB_V2 %zu + 480 = %zu\n", n, n + 480);
 printf("STORAGE record=%zu ring=%zu instant=%zu\n", sizeof r,
  sizeof s_mapob_ring, sizeof s_mapob_at);
 thread_g9_tick_boost_local(false, 63);
 puts("PASS mapob_snap v2: boost/cap instants, frames, close partition, 4-record bound, width");
 return 0;
}
