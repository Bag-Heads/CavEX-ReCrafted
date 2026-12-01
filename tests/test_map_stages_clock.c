/* HELD-MAP-3 C81-A round 2 (Sol R99 P2): the map_stages instrumentation
 * never changes a duration the held map's admission is fed. One injected
 * clock (every read costs 1 us, the provider costs its own fixed time and
 * makes real hw_chunk_cost stage notes) drives the production
 * map_fill_gen_service plus the update end, the same sequence of updates is
 * run with telemetry OFF and ON, and every measured value is compared:
 * the unit time (unit_last_us -> whole_note/part_note), the predictions the
 * next admissions use, the update span [t0, t1] and the clock reads inside
 * it. The ON run must also have produced map_stages rows (it really ran).
 * Includes Sol's boundary: a 22,000 us unit followed by an admission with
 * 22,500 us left. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define time_get ms_clock
#define server_world_load_chunk_hinted ms_load
#define hw_telemetry_active ms_active
#define hw_telemetry_diag_stage ms_stage
#define hw_telemetry_diag_pending ms_staged
#include "../source/network/map_fill.c"
#undef time_get
#undef server_world_load_chunk_hinted
#undef hw_telemetry_active
#undef hw_telemetry_diag_stage
#undef hw_telemetry_diag_pending

static uint64_t clock_us, clock_reads;
static bool active;
static unsigned rows, provider_terrain_us;
static char last_row[2304];
bool ms_active(void) { return active; }
bool ms_staged(enum hw_tel_diag_kind kind) { (void)kind; return false; }
bool ms_stage(enum hw_tel_diag_kind kind, const char* line) {
	assert(kind == HW_DIAG_MAPOB);
	if(!strncmp(line, "{\"event\":\"map_stages\",", 22)) {
		rows++;
		snprintf(last_row, sizeof last_row, "%s", line);
	}
	return true;
}
ptime_t ms_clock(void) {
	clock_reads++;
	clock_us++; /* every clock read costs 1 us: an extra read would show */
	return (ptime_t){.tv_sec = clock_us / 1000000, .tv_nsec = (clock_us % 1000000) * 1000};
}
bool ms_load(struct server_world* w, w_coord_t x, w_coord_t z,
	struct server_chunk** out, enum server_world_probe_hint hint) {
	static struct server_chunk chunk;
	(void)x; (void)z; (void)hint;
	const unsigned dim = w->dimension == WORLD_DIM_NETHER;
	hw_chunk_cost_note(HW_CC_LOAD_MISS, dim, 0);
	clock_us += provider_terrain_us;
	hw_chunk_cost_note(HW_CC_TERRAIN, dim, provider_terrain_us);
	hw_chunk_cost_note(HW_CC_FRAME, 0, 16667); /* not a server stage: never captured */
	hw_chunk_cost_note(HW_CC_TERRAIN_LIGHT, dim, 0);
	*out = &chunk;
	return true;
}

static struct server_world world;
static void fixture(void) {
	if(s_fill) free(s_fill);
	s_fill = calloc(1, sizeof *s_fill);
	assert(s_fill);
	s_fill->gen_interval = 1;
	s_fill->gen_pin_max = 128;
	memset(&world, 0, sizeof world);
	dict_server_chunks_init(world.chunks);
	world.generation = 7;
	world.dimension = WORLD_DIM_OVERWORLD;
	hw_chunk_cost_reset();
	hw_update_reset();
	clock_us = 1000000;
	clock_reads = 0;
	rows = 0;
	memset(&s_ms_cur, 0, sizeof s_ms_cur);
	memset(&s_ms_win, 0, sizeof s_ms_win);
	s_mapob_count = s_mapob_head = 0;
}

#define STEPS 6
struct trace {
	uint32_t attempted[STEPS], unit_last_us[STEPS], adm_pred_us[STEPS], pred_terrain_ms[STEPS];
	uint32_t pred_pop_ms[STEPS], units[STEPS], update_us[STEPS], reads_in_update[STEPS];
	uint32_t unit_max_us[STEPS], idle_slack[STEPS];
};
/* One server update: t0, the admission, at most one unit, a fixed tail, t1,
 * then the update end (after t1, like server_local's thread loop). */
static void update(unsigned i, uint32_t elapsed_us, uint32_t terrain_us, struct trace* t) {
	struct map_gen_world* g = &s_fill->gen[0];
	g->pin_count = 0;
	g->head = 0;
	g->count = 1;
	g->queue[0] = (struct map_gen_req){.x = (int)i, .z = -9, .generation = 7};
	g->head_fresh = true;
	g->head_x = (int)i;
	g->head_z = -9;
	g->head_generation = 7;
	g->win_valid[0] = true;
	g->win_x0[0] = -100; g->win_x1[0] = 100; g->win_z0[0] = -100; g->win_z1[0] = 100;
	struct map_fill_entry* e = &s_fill->entry[slot_for(0, (int32_t)i, -9)];
	*e = (struct map_fill_entry){.x = (int32_t)i, .z = -9, .generation = 7, .state = MF_ABSENT};
	provider_terrain_us = terrain_us;
	const uint64_t reads0 = clock_reads;
	const ptime_t t0 = ms_clock();
	clock_us += elapsed_us;
	struct map_fill_gen_admission adm = {.elapsed_us = elapsed_us, .elapsed_ms = elapsed_us / 1000u,
		.deadline_ms = 100, .reserve_us = 0, .pool_free = UINT32_MAX};
	bool attempted = false;
	(void)map_fill_gen_service(&world, &adm, &attempted);
	clock_us += 300; /* the update's tail */
	const ptime_t t1 = ms_clock();
	t->reads_in_update[i] = (uint32_t)(clock_reads - reads0);
	t->update_us[i] = (uint32_t)time_diff_us(t0, t1);
	const uint64_t reads1 = clock_reads, us1 = clock_us;
	map_fill_stages_update_end(t0, t1);
	assert(clock_reads == reads1 && clock_us == us1 && "the update end reads no clock");
	struct map_fill_gen_stats st;
	map_fill_gen_get_stats(&st);
	t->attempted[i] = attempted;
	t->unit_last_us[i] = st.unit_last_us;
	t->adm_pred_us[i] = st.adm_pred_us;
	t->pred_terrain_ms[i] = st.pred_terrain_ms;
	t->pred_pop_ms[i] = st.pred_pop_ms;
	t->units[i] = st.units;
	t->unit_max_us[i] = st.unit_max_us;
	t->idle_slack[i] = st.idle[MFG_IDLE_SLACK];
	printf("%s update %u: attempted %u unit_last_us %u adm_pred_us %u pred_terrain_ms %u units %u update_us %u reads %u\n",
		active ? "ON " : "OFF", i, attempted, st.unit_last_us, st.adm_pred_us, st.pred_terrain_ms,
		st.units, t->update_us[i], t->reads_in_update[i]);
}
static void run(bool on, struct trace* t) {
	fixture();
	active = on;
	memset(t, 0, sizeof *t);
	/* Sol R99: a 22,000 us unit (the clock read pair adds its own 1 us in
	 * both runs), then admissions with 22,500 us left, then mixed units. */
	static const uint32_t elapsed[STEPS] = {1000, 77500, 77500, 1000, 40000, 77643};
	static const uint32_t terrain[STEPS] = {21999, 21999, 22156, 48418, 1000, 22156};
	for(unsigned i = 0; i < STEPS; i++)
		update(i, elapsed[i], terrain[i], t);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	static struct trace off, on;
	run(false, &off);
	assert(rows == 0 && "telemetry off: no map_stages row");
	run(true, &on);
	printf("last map_stages row: %s\n", last_row);
	assert(rows >= 1 && strstr(last_row, "\"terrain\":[") && "telemetry on: the instrumentation ran");
	assert(!strstr(last_row, "\"terrain\":[0,") && strstr(last_row, "\"lost_stages\":0,\"unended\":0,"));
	assert(on.attempted[0] && on.unit_last_us[0] == 22000 && "the boundary unit is 22,000 us");
	assert(memcmp(&off, &on, sizeof on) == 0 && "every duration fed to admission is identical ON vs OFF");
	puts("PASS map_stages: unit/update durations, predictions and clock reads identical with telemetry on vs off");
	return 0;
}
