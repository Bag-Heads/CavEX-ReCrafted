/* GPL-3.0-or-later. Real admission/detection code; only provider and clock
 * replaced. The provider completes in a deterministic 48,418 us. */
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
#include "platform/hw_tel_ring.h"
#if __has_include("../source/platform/map_overbudget.h")
#include "../source/platform/map_overbudget.h"
#define HAVE_MAPOB 1
#endif
static uint64_t clock_us;
static unsigned provider_pops;
static bool provider_ok=true, seed_history=true, emit_accept;
static unsigned emit_attempts;
static char emitted[2304];
bool mapob_active(void) { return true; }
bool mapob_staged(enum hw_tel_diag_kind kind) { (void)kind; return false; }
bool mapob_stage(enum hw_tel_diag_kind kind, const char* line) {
 assert(kind == HW_DIAG_MAPOB);
 emit_attempts++;snprintf(emitted,sizeof emitted,"%s",line);return emit_accept;
}
ptime_t mapob_clock(void) {
 return (ptime_t){.tv_sec=clock_us/1000000, .tv_nsec=(clock_us%1000000)*1000};
}
bool mapob_load(struct server_world* w, w_coord_t x, w_coord_t z,
 struct server_chunk** out, enum server_world_probe_hint hint) {
 static struct server_chunk chunk;
 (void)x; (void)z; (void)hint;
 clock_us += 48418;
 for(unsigned i=0;i<provider_pops;i++) hw_chunk_cost_note(HW_CC_POPULATE, w->dimension == WORLD_DIM_NETHER, 12000);
 *out=&chunk; return provider_ok;
}
static struct server_world world;
static void fixture(void) {
 s_fill=calloc(1,sizeof *s_fill); assert(s_fill);
 s_fill->gen_interval=1; s_fill->gen_pin_max=128;
 dict_server_chunks_init(world.chunks);
 world.generation=7; world.dimension=WORLD_DIM_OVERWORLD;
 hw_chunk_cost_reset(); hw_update_reset();
}
static bool step(unsigned seq, uint32_t elapsed, uint32_t total, bool saved) {
 struct map_gen_world* g=&s_fill->gen[0];
 g->pin_count=0; g->head=0; g->count=1;
 g->queue[0]=(struct map_gen_req){.x=(int)seq,.z=-9,.generation=7};
 g->head_fresh=true;g->head_x=seq;g->head_z=-9;g->head_generation=7;
 g->win_valid[0]=true;g->win_x0[0]=-100;g->win_x1[0]=100;g->win_z0[0]=-100;g->win_z1[0]=100;
 struct map_fill_entry* e=&s_fill->entry[slot_for(0,seq,-9)];
 *e=(struct map_fill_entry){.x=seq,.z=-9,.generation=7,.state=saved?MF_READY:MF_ABSENT};
 if(saved) { g->record=malloc(1);g->record_n=1;g->record_x=seq;g->record_z=-9;g->record_generation=7; }
 /* Known prediction independent of earlier measured dispatches. */
 if(seed_history) {
  part_note(g,0,32);part_note(g,2,13);part_note(g,1,12);
  memset(g->whole_n,0,sizeof g->whole_n);
 }
 hw_update_begin_at(1000*seq,0,0,100000);
 hw_update_cost_note(HW_UC_SAVE,0,0,900);
 hw_update_cost_note(HW_UC_LOAD,0,0,500);
#ifdef HAVE_MAPOB
 map_fill_mapob_context(3000+seq,106+seq);
#endif
 struct map_fill_gen_admission adm={.elapsed_us=elapsed,.deadline_ms=100,.reserve_us=777,.pool_free=UINT32_MAX};
 bool attempted=false;
 bool result=map_fill_gen_service(&world,&adm,&attempted);
 /* Same gate as the production tail. */
 if(attempted && total>100000) map_fill_gen_note_overbudget(total);
 struct map_fill_gen_stats st;map_fill_gen_get_stats(&st);
 uint32_t words[26]={st.units,st.saved,st.owed_done,st.failed,st.pin_force_drops,st.overbudget,st.queue_peak,st.pins_peak,st.unit_max_us,st.fill_ticks_last,st.idle[MFG_IDLE_SLACK],st.idle[MFG_IDLE_OWED]+st.idle[MFG_IDLE_PREV],st.hol_waits,st.order_holds,st.owed_hold_max,st.io_waits,st.io_wait_max_us,st.unit_max_fresh_us,st.unit_max_saved_us,st.unit_max_owed_us,st.ob_elapsed_us,st.ob_pred_us,st.ob_actual_us,st.ob_update_us,777,0};
 printf("TRACE %u %u %u %u",seq,result,attempted,st.adm_pred_us);
 for(unsigned i=0;i<26;i++) printf(" %u",words[i]);
 puts("");
 return attempted;
}
int main(int argc,char** argv) {
 setvbuf(stdout,NULL,_IONBF,0);fixture();
 assert(step(1,52158,100836,false));
 assert(step(2,85251,135000,true));
 assert(!step(3,99000,200000,false));
 assert(step(4,1000,100000,false));
 assert(step(5,1000,99999,false));
#ifdef HAVE_MAPOB
 struct map_overbudget a,b;
 assert(map_fill_mapob_peek(&a));
 assert(a.rzt==3001 && a.world_time==107 && a.x==1 && a.z==-9 && a.kind==0);
 assert(a.elapsed_us==52158 && a.predicted_us==32000 && a.reserve_us==777);
 assert(a.actual_us==48418 && a.update_us==100836 && a.deadline_us==100000);
 assert(a.predicted_pops==0 && a.actual_pops==0);
 assert(a.part_ms[0][0]==32 && a.part_age[0][0]==1);
 assert(a.phase_valid && a.save_us==900 && a.load_us==500);
 emit_accept=false;map_fill_mapob_emit();assert(emit_attempts==1);
 assert(map_fill_mapob_peek(&b) && b.x==1);
 emit_accept=true;map_fill_mapob_emit();assert(emit_attempts==2);
 assert(strstr(emitted,"\"x\":1,"));
 assert(map_fill_mapob_peek(&b));
 assert(b.x==2 && b.kind==1 && b.predicted_us==13000 && b.reserve_us==777);
 map_fill_mapob_emit();assert(emit_attempts==3);
 assert(strstr(emitted,"\"x\":2,"));
 assert(!map_fill_mapob_peek(&b));
#endif
 if(argc>1 && !strcmp(argv[1],"--trace")) return 0;
#ifndef HAVE_MAPOB
 assert(!"map_overbudget row missing on baseline");
#else
 for(unsigned i=6;i<12;i++) assert(step(i,1000,110000,false));
 for(unsigned i=6;i<10;i++) { assert(map_fill_mapob_peek(&a));assert(a.x==(int)i);assert(a.skipped==2);map_fill_mapob_pop(); }
 assert(!map_fill_mapob_peek(&a));
 /* Late diagnostic consumption never reads the overwritten admission. */
 assert(step(12,2000,120000,false));assert(map_fill_mapob_peek(&a));
 map_fill_gen_note_overbudget(130000); /* duplicate detection must not duplicate record */
 map_fill_mapob_pop();assert(!map_fill_mapob_peek(&b));
 /* The class floor and sample ages are frozen before measurement replaces
  * the predictor. Expiry is distinguished from an unsampled class. */
 struct map_gen_world* g=&s_fill->gen[0];
 seed_history=false;whole_note(g,0,0,61);
 uint32_t floor_tick=g->ticks;
 assert(step(13,1000,120000,false));assert(map_fill_mapob_peek(&a));
 assert(a.floor_ms==61 && a.floor_age==g->ticks-floor_tick && !a.floor_expired);
 assert(a.predicted_us==61000 && a.floor_sample_ms[0]==61);
 map_fill_mapob_pop();
 const unsigned parts[1]={0};
 for(unsigned i=0;i<16;i++) slack_refused(g,parts,1,0);
 assert(g->whole_n[0][0]==0);
 assert(step(14,1000,120000,false));assert(map_fill_mapob_peek(&a));
 assert(a.floor_ms==0 && a.floor_expired && a.floor_n==0);
 assert(a.slack_streak==16);map_fill_mapob_pop();seed_history=true;
 /* Population count comes from completed provider work, not the prediction. */
 static struct server_chunk neighbour;neighbour.populated=true;
 dict_server_chunks_set_at(world.chunks,S_CHUNK_ID(16,-9),neighbour);
 dict_server_chunks_set_at(world.chunks,S_CHUNK_ID(15,-8),neighbour);
 dict_server_chunks_set_at(world.chunks,S_CHUNK_ID(16,-8),neighbour);
 provider_pops=1;
 assert(step(15,1000,120000,false));assert(map_fill_mapob_peek(&a));
 assert(a.predicted_pops==1 && a.actual_pops==1);map_fill_mapob_pop();
 provider_pops=0;provider_ok=false;
 assert(step(17,1000,120000,false));assert(map_fill_mapob_peek(&a));
 assert(!a.succeeded && a.actual_us==48418);map_fill_mapob_pop();provider_ok=true;
 printf("STORAGE record=%zu history=%zu ring=%zu scratch=%zu\n",sizeof a,
  sizeof s_mapob_history,sizeof s_mapob_ring,sizeof s_mapob_admission);
 /* Maximum-width formatter and empty-ring-only classification. */
 memset(&a,255,sizeof a);a.x=a.z=a.dimension=INT32_MIN;
 char line[1900];size_t n=hw_telemetry_format_map_overbudget(line,sizeof line,&a);
 assert(n && n<sizeof line && n+480<2303);
 printf("MAX_MAPOB %zu + 480 = %zu: %s\n",n,n+480,line);
 struct cw_tel_ring q;memset(&q,0,sizeof q);
 assert(cw_tel_is_memdiag(line) && !cw_tel_is_boost_sample(line));
 assert(cw_tel_publish_observer(&q,line));
 assert(!cw_tel_publish_observer(&q,line));
 assert(q.drops==0 && q.diag_skips==1 && q.boost_skips==0);
 puts("PASS map_overbudget frozen, exact deadline, queue, overflow, diagnostic admission");
#endif
 return 0;
}
