/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../item/items/item_map.h"
#include "../platform/hw_telemetry.h"
#include "../platform/mem2.h"
#include "../platform/time.h"
#include "map_fill.h"
#include "../platform/map_overbudget.h"
#include "region_archive.h"
#include "server_transfer.h"
#include "server_world.h"

/* Scale 0..4 divides 16. A pixel never crosses a chunk boundary. The widest
 * Beta scan is 264 blocks including predecessor rows, hence at most 18 chunks
 * on either axis. Two inventory owners, no world-sized cache or MEM1 arrays. */
#define MAP_FILL_SIDE 18u
#define MAP_FILL_SLOTS (2u * MAP_FILL_SIDE * MAP_FILL_SIDE)
#define MAP_FILL_PATH 1024u
enum map_fill_entry_state {
	MF_EMPTY,
	MF_LOADING,
	MF_READY,
	MF_ABSENT,
	MF_ERROR
};
struct map_fill_entry {
	int32_t x, z;
	uint32_t generation, path_hash, revision, checked_tick, retry_tick;
	uint64_t retiring_job;
	uint8_t world, state;
	int8_t dimension;
	bool keep; /* S2 r3: this query keeps the framed record for the head */
	struct map_fill_summary summary;
};
/* S2 generation queue (per world): the sweep's visit order, deduplicated per
 * lane through an 18x18 slot table keyed by absolute chunk coordinates. */
#define MAP_GEN_QUEUE (MAP_FILL_SLOTS) /* 648: two lanes' whole windows */
#define MAP_GEN_WORLDS 2u
#define MAP_GEN_PIN_HASH 512u /* > 2 * MAP_FILL_GEN_PIN_CAP, power of two */
#define MAP_GEN_PRED_WINDOW 4u
#define MAP_GEN_POP_CLASSES 5u /* eligible populations 0..4 */
#define MAP_GEN_FAIL_RETRY 20u
#define MAP_GEN_RELEASE_PER_TICK 2u
#define MAP_GEN_SCAN_PER_TICK 16u /* pins examined per update (Opus r2 N5) */
#define MAP_GEN_POOL_RESERVE 4u
#define MAP_GEN_WALK_RESERVE 18u /* two walking 3x3 footprints of budget */
#define MAP_GEN_STALL_TICKS 200u /* 10 s of cap-shaped refusals -> pins drop */
#define MAP_GEN_VERDICT_ERRORS 8u /* S1 errors before the ordinary loader */
#define MAP_GEN_RECORD_MISSES 3u  /* unkept records before the ordinary loader */
#define MAP_GEN_PRED_PARTS 3u /* 0 terrain, 1 population, 2 install */
#define MAP_GEN_AGE_AFTER 4u /* consecutive SLACK refusals of one head -> age */
#define MAP_GEN_PRIOR_AGE_MAX 8u /* an unmeasured prior halves at most 8 times */
/* debug.mapgen_interval / _pin_max / _deadline_ms (main.c); MEM1: 12 B */
static unsigned s_cfg_interval = 3, s_cfg_pin_max = 128;
struct map_gen_req {
	int32_t x, z;
	uint32_t generation;
	uint8_t lane, failures;
	uint32_t retry_tick;
};
struct map_gen_pin {
	int32_t x, z;
	uint32_t generation;
	bool used;
	uint8_t lane;
};
struct map_gen_slot {
	int32_t x, z;
	bool queued, settled;
};
struct map_gen_owed {
	int32_t x, z;
	uint32_t generation;
};
struct map_gen_world {
	struct map_gen_req queue[MAP_GEN_QUEUE];
	unsigned head, count;
	struct map_gen_slot slot[2][MAP_FILL_SIDE * MAP_FILL_SIDE];
	struct map_gen_pin pin[MAP_FILL_GEN_PIN_CAP];
	uint16_t pin_order[MAP_FILL_GEN_PIN_CAP]; /* FIFO of pin indices */
	unsigned pin_head, pin_count, pin_tombstones;
	int16_t pin_hash[MAP_GEN_PIN_HASH]; /* pin index + 1, 0 = empty */
	/* the lanes' sweep windows, valid while the lane keeps sweeping */
	int32_t win_x0[2], win_z0[2], win_x1[2], win_z1[2];
	uint32_t win_turn[2];
	bool win_valid[2];
	/* populations the provider deferred inside an insertion, in order */
	struct map_gen_owed owed[MAP_FILL_GEN_OWED_CAP];
	unsigned owed_head, owed_count;
	uint32_t last_dispatch_tick, fill_start_tick, stall_ticks;
	bool filling;
	/* measured parts (ms): 0 terrain, 1 one population, 2 install-from-record;
	 * pred_keep = how many of the newest samples the max still spans (aged
	 * down by SLACK refusals), prior_age = halvings of an unmeasured prior */
	uint16_t pred[MAP_GEN_PRED_PARTS][MAP_GEN_PRED_WINDOW];
	unsigned pred_n[MAP_GEN_PRED_PARTS];
	uint8_t pred_keep[MAP_GEN_PRED_PARTS], prior_age[MAP_GEN_PRED_PARTS];
	/* Whole insertions: fresh/record first part x eligible population count.
	 * Retain the measured composite when newer parts came from other classes. */
	uint16_t whole[2][MAP_GEN_POP_CLASSES][MAP_GEN_PRED_WINDOW];
	unsigned whole_n[2][MAP_GEN_POP_CLASSES];
	uint8_t whole_keep[2][MAP_GEN_POP_CLASSES];
	unsigned slack_streak, owed_front_age;
	/* HELD-MAP: consecutive CAP refusals (the head held for the boost cap);
	 * the measured post-cap surcharge per class -- [0 fresh / 1 record /
	 * 2 owed population][eligible populations] -- the largest (actual -
	 * predicted) of a unit admitted across the cap; cap_probe marks the
	 * admitted unit whose measurement feeds it. */
	unsigned cap_streak;
	uint32_t cap_sur_us[3][MAP_GEN_POP_CLASSES];
	bool cap_sur_known[3][MAP_GEN_POP_CLASSES];
	bool cap_probe;
	uint8_t cap_probe_cls, cap_probe_pops;
	uint32_t cap_probe_pred_us;
	uint32_t ticks; /* this world's service calls */
	/* S2 r3: the FIFO head's OWN worker verdict, queried (keeping the record)
	 * when it became head and dropped by any save of that chunk */
	int32_t head_x, head_z;
	uint32_t head_generation;
	bool head_fresh;
	uint8_t head_errors, record_misses;
	/* the saved head's framed record (strict MEM2, the record's own size) */
	uint8_t* record;
	size_t record_n;
	int32_t record_x, record_z;
	uint32_t record_generation, record_hash;
	unsigned pin_scan_pos; /* the bounded pin scan's rotating cursor */
};
struct map_fill_cache {
	struct region_map_snapshot* snapshot;
	struct map_fill_entry entry[MAP_FILL_SLOTS];
	struct map_gen_world gen[MAP_GEN_WORLDS];
	struct map_fill_gen_stats gen_stats;
	unsigned gen_interval, gen_pin_max;
	/* Worker writes only this buffer; owner reads only after poll ACQUIRE. */
	struct map_fill_summary completed;
	struct map_fill_stats stats;
	uint32_t tick[2], pending_revision, turn, demand_turn[2], snapshot_epoch;
	unsigned preferred_lane;
	bool demand[2];
	unsigned pending_slot;
	bool request_used[2], pending;
	bool keep_next; /* S2 r3: the next admitted query keeps its record */
	ptime_t submitted;
};
static struct map_fill_cache* s_fill;
/* MAPOB: capture, detection and staging run on the local server thread.
 * Its four-record queue remains private. The formatted static line is held
 * immutable by the shared release/acquire mailbox until main copies it into
 * the sender ring at frame end. No allocator lock or simulation callback. */
static struct {
 uint32_t part_tick[MAP_GEN_PRED_PARTS][MAP_GEN_PRED_WINDOW];
 uint32_t whole_tick[2][MAP_GEN_POP_CLASSES][MAP_GEN_PRED_WINDOW];
 bool expired[2][MAP_GEN_POP_CLASSES];
} s_mapob_history[MAP_GEN_WORLDS];
static struct map_overbudget s_mapob_admission, s_mapob_ring[4];
static uint32_t s_mapob_rzt, s_mapob_head, s_mapob_count, s_mapob_skipped;
static uint64_t s_mapob_world_time;
static bool s_mapob_pending;
static uint32_t s_mapob_pops_before;
static struct map_overbudget_instant s_mapob_at; /* MAPSNAP: unit start */
void map_fill_mapob_context(uint32_t rzt, uint64_t world_time) {
 if(!hw_telemetry_active()) return;
 s_mapob_rzt = rzt;
 s_mapob_world_time = world_time;
}
static bool map_fill_mapob_peek(struct map_overbudget* out) {
 if(!s_mapob_count) return false;
 *out = s_mapob_ring[s_mapob_head];
 /* Queue metadata at offer time; event/predictor fields remain frozen. */
 out->skipped = s_mapob_skipped;
 return true;
}
static void map_fill_mapob_pop(void) {
 if(!s_mapob_count) return;
 s_mapob_head = (s_mapob_head + 1u) % 4u;
 s_mapob_count--;
}
#if CW_MAPSTAGE_DIAG
/* ---- HELD-MAP-3 (Commit A, diagnostics only): map_stages. Every held-map
 * unit's wall time split per provider stage (the hw_chunk_cost notes the
 * provider makes inside the unit: terrain, terrain_light = height edges +
 * adopt + install, load_disk / load_miss, each populate transaction, a save
 * or light drain if one ran inside it; "other" = the unit's wall time no
 * stage note covers) plus the rest of its server update: before = update
 * start (the gate timer's t0) to the unit's start, tail = the unit's end to
 * the update's end. Folded into one window per row, so no unit is ever left
 * out: units counts every one, the per-stage [count, max_us] and the worst
 * update's unit in full; lost_stages / unended count what did not fit.
 * R99 P2: inside the server update only the capture runs, and it runs
 * identically with telemetry on or off: ms_unit_arm (a few stores, BEFORE
 * the unit's begin timestamp), the capture stores inside hw_chunk_cost_note
 * and ms_unit_done (a few stores, AFTER the unit's end timestamp). No clock
 * read, no telemetry branch. Folding, the telemetry check, formatting and
 * staging run in map_fill_stages_update_end, after the update's own t1
 * (outside the 100 ms gate, before the next update's t0). The row shares the
 * retained MAPOB mailbox slot (map_overbudget rows first) with its own line
 * buffer and is a classified diagnostic (cw_tel_is_memdiag, R99 P1). Never
 * graded. Compiled only with CW_MAPSTAGE_DIAG=1 (a DIAGNOSTIC held-map Wii
 * build, and the PC test pools); the default 0 compiles none of it, so
 * the release objects are byte-identical to f25d56e14 (R101 P2). */
enum { MS_TERRAIN, MS_LIGHT, MS_DISK, MS_MISS, MS_POP, MS_SAVE, MS_DRAIN, MS_OTHER, MS_CODES };
static const char* const s_ms_name[MS_CODES] = {"terrain", "terrain_light", "load_disk",
	"load_miss", "populate", "save", "light_drain", "other"};
#define MS_UNIT_STAGES HW_CC_CAPTURE_MAX
struct ms_unit {
	int32_t x, z;
	uint8_t dim, kind, n, lost;
	uint8_t code[MS_UNIT_STAGES];
	uint32_t us[MS_UNIT_STAGES];
	uint32_t before_us, unit_us, tail_us, update_us, deadline_us;
};
/* Written inside the update: the capture plus the unit's identity/times. */
static struct {
	struct hw_chunk_cost_capture cap;
	int32_t x, z, deadline_ms;
	uint8_t dim, kind;
	bool pending;
	ptime_t start, end;
	uint32_t unit_us, unended;
} s_ms_cur;
static struct {
	uint32_t seq, units, lost, unended, n[MS_CODES], max_us[MS_CODES];
	uint32_t unit_max_us, before_max_us, tail_max_us, update_max_us, deadline_us;
	bool have_worst;
	struct ms_unit worst;
} s_ms_win;
static inline void ms_unit_arm(const struct server_world* w, int32_t x, int32_t z,
							   unsigned kind, int32_t deadline_ms) {
	s_ms_cur.unended += s_ms_cur.pending; /* a unit no update end folded: counted */
	s_ms_cur.cap.n = s_ms_cur.cap.lost = 0;
	s_ms_cur.x = x;
	s_ms_cur.z = z;
	s_ms_cur.dim = w->dimension == WORLD_DIM_NETHER ? 1u : 0u;
	s_ms_cur.kind = (uint8_t)kind;
	s_ms_cur.deadline_ms = deadline_ms;
	hw_chunk_cost_set_capture(&s_ms_cur.cap);
}
static inline void ms_unit_done(ptime_t begin, ptime_t end, uint32_t unit_us) {
	hw_chunk_cost_set_capture(NULL);
	s_ms_cur.start = begin;
	s_ms_cur.end = end;
	s_ms_cur.unit_us = unit_us;
	s_ms_cur.pending = true;
}
static int ms_code(unsigned stage) {
	return stage == HW_CC_TERRAIN ? MS_TERRAIN : stage == HW_CC_TERRAIN_LIGHT ? MS_LIGHT
		: stage == HW_CC_LOAD_DISK ? MS_DISK : stage == HW_CC_LOAD_MISS ? MS_MISS
		: stage == HW_CC_POPULATE ? MS_POP : stage == HW_CC_SAVE ? MS_SAVE
		: stage == HW_CC_LIGHT_DRAIN ? MS_DRAIN : -1;
}
static uint32_t ms_span(ptime_t a, ptime_t b) {
	uint64_t us = time_diff_us(a, b);
	return us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}
static void ms_fold(ptime_t t0, ptime_t t1) {
	static struct ms_unit u;
	memset(&u, 0, sizeof u);
	u.x = s_ms_cur.x;
	u.z = s_ms_cur.z;
	u.dim = s_ms_cur.dim;
	u.kind = s_ms_cur.kind;
	u.deadline_us = s_ms_cur.deadline_ms > 0 ? (uint32_t)s_ms_cur.deadline_ms * 1000u : 0u;
	u.unit_us = s_ms_cur.unit_us;
	u.lost = s_ms_cur.cap.lost;
	uint64_t covered = 0;
	for(unsigned i = 0; i < s_ms_cur.cap.n && i < MS_UNIT_STAGES; i++) {
		const int code = ms_code(s_ms_cur.cap.stage[i]);
		if(code < 0)
			continue; /* the capture mask admits only these seven stages */
		u.code[u.n] = (uint8_t)code;
		u.us[u.n] = s_ms_cur.cap.us[i];
		u.n++;
		covered += s_ms_cur.cap.us[i];
	}
	if(covered < u.unit_us) {
		if(u.n < MS_UNIT_STAGES) {
			u.code[u.n] = MS_OTHER;
			u.us[u.n] = u.unit_us - (uint32_t)covered;
			u.n++;
		} else if(u.lost < 255)
			u.lost++; /* no room for "other": counted as a lost stage */
	}
	u.before_us = ms_span(t0, s_ms_cur.start);
	u.tail_us = ms_span(s_ms_cur.end, t1);
	u.update_us = ms_span(t0, t1);
	s_ms_win.units++;
	s_ms_win.lost += u.lost;
	s_ms_win.deadline_us = u.deadline_us;
	for(unsigned i = 0; i < u.n; i++) {
		s_ms_win.n[u.code[i]]++;
		if(u.us[i] > s_ms_win.max_us[u.code[i]])
			s_ms_win.max_us[u.code[i]] = u.us[i];
	}
	if(u.unit_us > s_ms_win.unit_max_us) s_ms_win.unit_max_us = u.unit_us;
	if(u.before_us > s_ms_win.before_max_us) s_ms_win.before_max_us = u.before_us;
	if(u.tail_us > s_ms_win.tail_max_us) s_ms_win.tail_max_us = u.tail_us;
	if(!s_ms_win.have_worst || u.update_us >= s_ms_win.worst.update_us) {
		s_ms_win.worst = u;
		s_ms_win.have_worst = true;
	}
	if(u.update_us > s_ms_win.update_max_us) s_ms_win.update_max_us = u.update_us;
}
size_t map_fill_stages_format(char* dst, size_t cap) {
	if(!dst || !cap || !s_ms_win.units)
		return 0;
	int n = snprintf(dst, cap, "{\"event\":\"map_stages\",\"v\":1,\"seq\":%u,\"units\":%u,"
		"\"lost_stages\":%u,\"unended\":%u,\"deadline_us\":%u,\"stage\":{",
		s_ms_win.seq, s_ms_win.units, s_ms_win.lost, s_ms_win.unended,
		s_ms_win.deadline_us);
	size_t off = n > 0 ? (size_t)n : cap;
	for(unsigned c = 0; c < MS_CODES && off < cap; c++) {
		n = snprintf(dst + off, cap - off, "%s\"%s\":[%u,%u]", c ? "," : "", s_ms_name[c],
			s_ms_win.n[c], s_ms_win.max_us[c]);
		off = n > 0 ? off + (size_t)n : cap;
	}
	const struct ms_unit* u = &s_ms_win.worst;
	if(off < cap) {
		n = snprintf(dst + off, cap - off, "},\"unit_max_us\":%u,\"before_max_us\":%u,"
			"\"tail_max_us\":%u,\"update_max_us\":%u,\"worst\":{\"x\":%d,\"z\":%d,\"dim\":%u,"
			"\"kind\":%u,\"before_us\":%u,\"unit_us\":%u,\"tail_us\":%u,\"update_us\":%u,"
			"\"lost\":%u,\"stages\":[",
			s_ms_win.unit_max_us, s_ms_win.before_max_us, s_ms_win.tail_max_us,
			s_ms_win.update_max_us, (int)u->x, (int)u->z, u->dim, u->kind, u->before_us,
			u->unit_us, u->tail_us, u->update_us, u->lost);
		off = n > 0 ? off + (size_t)n : cap;
	}
	for(unsigned i = 0; i < u->n && off < cap; i++) {
		n = snprintf(dst + off, cap - off, "%s[\"%s\",%u]", i ? "," : "", s_ms_name[u->code[i]], u->us[i]);
		off = n > 0 ? off + (size_t)n : cap;
	}
	if(off < cap) {
		n = snprintf(dst + off, cap - off, "]}}");
		off = n > 0 ? off + (size_t)n : cap;
	}
	return off < cap ? off : 0;
}
void map_fill_stages_update_end(ptime_t t0, ptime_t t1) {
	/* Runs after the update's t1: nothing here is inside a measured interval. */
	static char line[1880];
	const bool on = hw_telemetry_active();
	if(s_ms_cur.pending) {
		s_ms_cur.pending = false;
		if(on)
			ms_fold(t0, t1); /* telemetry off: the capture is discarded */
	}
	if(s_ms_cur.unended) {
		if(on)
			s_ms_win.unended += s_ms_cur.unended;
		s_ms_cur.unended = 0;
	}
	/* map_overbudget rows keep the slot first; a refused or busy slot keeps
	 * the window folding (nothing is dropped). */
	if(!on || !s_ms_win.units || s_mapob_count || hw_telemetry_diag_pending(HW_DIAG_MAPOB))
		return;
	const size_t n = map_fill_stages_format(line, sizeof line);
	if(n && n < sizeof line && hw_telemetry_diag_stage(HW_DIAG_MAPOB, line)) {
		const uint32_t seq = s_ms_win.seq + 1u;
		memset(&s_ms_win, 0, sizeof s_ms_win);
		s_ms_win.seq = seq;
	}
}
#endif /* CW_MAPSTAGE_DIAG */
void map_fill_mapob_emit(void) {
 static char line[1880];
 static struct map_overbudget row;
 /* Stage at most one record/tail; only main may offer diagnostics. */
 if(!hw_telemetry_active() || !s_mapob_count
    || hw_telemetry_diag_pending(HW_DIAG_MAPOB)) return;
 if(map_fill_mapob_peek(&row)) {
  size_t n = hw_telemetry_format_map_overbudget(line, sizeof line, &row);
  if(n && n < sizeof line && hw_telemetry_diag_stage(HW_DIAG_MAPOB, line))
   map_fill_mapob_pop();
 }
}
static void mapob_admit(const struct server_world* w, struct map_gen_world* g,
 const struct map_fill_gen_admission* adm, int32_t x, int32_t z,
 unsigned first, unsigned pops, unsigned predicted, unsigned floor,
 unsigned scan_ms, unsigned kind) {
 if(!hw_telemetry_active()) return;
 struct map_overbudget* r = &s_mapob_admission;
 memset(r, 0, sizeof *r);
 r->rzt = s_mapob_rzt; r->world_time = s_mapob_world_time;
 r->dimension = w->dimension; r->x = x; r->z = z;
 r->kind = kind; r->first_part = first; r->predicted_pops = pops;
 r->elapsed_us = adm->elapsed_us ? adm->elapsed_us
  : (uint32_t)(adm->elapsed_ms > 0 ? adm->elapsed_ms : 0) * 1000u;
 r->predicted_us = predicted * 1000u; r->reserve_us = adm->reserve_us;
 r->deadline_us = (uint32_t)(adm->deadline_ms > 0 ? adm->deadline_ms : 0) * 1000u;
 r->scan_ms = scan_ms; r->unthrottled = adm->unthrottled;
 r->slack_refusals = s_fill->gen_stats.idle[MFG_IDLE_SLACK];
 r->slack_streak = g->slack_streak;
 r->part_value_ms[0] = first == 1 ? predicted - scan_ms
  : first == 2 ? s_fill->gen_stats.pred_install_ms : s_fill->gen_stats.pred_terrain_ms;
 r->part_value_ms[1] = first == 1 ? 0 : s_fill->gen_stats.pred_pop_ms;
 unsigned world = (unsigned)(g - s_fill->gen);
 for(unsigned p = 0; p < 2; p++) {
  unsigned part = p ? 1u : first;
  r->part_n[p] = g->pred_n[part]; r->part_keep[p] = g->pred_keep[part];
  r->prior_age[p] = g->prior_age[part];
  unsigned keep = g->pred_keep[part] ? g->pred_keep[part] : 1u;
  for(unsigned k = 0; k < g->pred_n[part] && k < keep && k < 4; k++) {
   unsigned slot = (g->pred_n[part] - 1u - k) % 4u;
   r->part_ms[p][k] = g->pred[part][slot];
   r->part_age[p][k] = g->ticks - s_mapob_history[world].part_tick[part][slot];
  }
 }
 r->floor_ms = floor; r->floor_age = UINT32_MAX;
 if(first != 1) {
  unsigned c = first == 2 ? 1u : 0u;
  r->floor_n = g->whole_n[c][pops]; r->floor_keep = g->whole_keep[c][pops];
  r->floor_expired = s_mapob_history[world].expired[c][pops];
  for(unsigned k = 0; k < r->floor_n && k < r->floor_keep && k < 4; k++) {
   unsigned slot = (r->floor_n - 1u - k) % 4u;
   r->floor_sample_ms[k] = g->whole[c][pops][slot];
   r->floor_sample_age[k] = g->ticks - s_mapob_history[world].whole_tick[c][pops][slot];
   if(r->floor_age == UINT32_MAX && r->floor_sample_ms[k] == floor)
    r->floor_age = r->floor_sample_age[k];
  }
 }
 s_mapob_pops_before = hw_mapob_population_count(w->dimension == WORLD_DIM_NETHER);
 s_mapob_pending = true;
 hw_mapob_instant(&s_mapob_at); /* last: nearest the unit's own start */
}
static void mapob_measured(const struct server_world* w, bool succeeded) {
 if(!hw_telemetry_active()) return;
 struct map_overbudget* r = &s_mapob_admission;
 struct map_overbudget_instant m;
 hw_mapob_instant(&m); /* first: nearest the unit's own end */
 map_overbudget_apply_instants(r, &s_mapob_at, &m);
 r->actual_us = s_fill->gen_stats.unit_last_us;
 r->succeeded = succeeded;
 uint32_t after = hw_mapob_population_count(w->dimension == WORLD_DIM_NETHER);
 r->actual_pops = s_mapob_pops_before == UINT32_MAX || after == UINT32_MAX
  ? UINT32_MAX : after - s_mapob_pops_before;
 hw_mapob_cost(r);
}
static void map_fill_gen_drop_record(struct map_gen_world* g);
static void map_fill_gen_note_save(const struct server_world* w, int32_t x,
								   int32_t z);
static bool map_fill_gen_order_hold(const struct server_world* w, int32_t px,
									int32_t pz);

static bool liquid(uint8_t id) {
	return id == 8 || id == 9 || id == 10 || id == 11;
}
static uint8_t read_id(const uint8_t* ids, unsigned x, int y, unsigned z) {
	return y >= 0 && y < WORLD_HEIGHT ?
		ids[x * 2048u + z * 128u + (unsigned)y] :
		0;
}
void map_fill_sample_column(const uint8_t* ids, const uint8_t* heights,
							unsigned x, unsigned z,
							struct map_fill_column* out) {
	assert(ids && heights && out && x < 16 && z < 16);
	/* Beta client ItemMap.java:101-145, Chunk.java:getHeightValue. Preserve
	 * the saved HeightMap, the second +1, transparent descent, and the liquid
	 * walk counting its first non-liquid cell. No world/far-skin
	 * reconstruction. */
	int y = (int)heights[x + z * 16u] + 1;
	uint8_t id = 0, depth = 0;
	if(y > 1) {
		/* Existing scan safety bound for synthetic bedrock-free columns. Real
		 * Beta terrain terminates on bedrock; this is not a terrain shortcut.
		 */
		for(unsigned guard = 0; guard < 256; guard++) {
			id = read_id(ids, x, y - 1, z);
			bool found = id && !(y > 0 && !item_map_color_index_for_block(id));
			if(!found) {
				y--;
				id = read_id(ids, x, y - 1, z);
			}
			if(!found)
				continue;
			if(liquid(id)) {
				int wy = y - 1;
				for(unsigned water = 0; water < 256; water++) {
					uint8_t under = read_id(ids, x, wy--, z);
					depth++;
					if(wy <= 0 || !liquid(under))
						break;
				}
			}
			break;
		}
	}
	*out = (struct map_fill_column) {.y = (int16_t)y, .id = id, .depth = depth};
}
static unsigned slot_for(unsigned lane, int32_t x, int32_t z) {
	int32_t mx = x % (int32_t)MAP_FILL_SIDE, mz = z % (int32_t)MAP_FILL_SIDE;
	if(mx < 0)
		mx += MAP_FILL_SIDE;
	if(mz < 0)
		mz += MAP_FILL_SIDE;
	return lane * MAP_FILL_SIDE * MAP_FILL_SIDE + (unsigned)mx
		+ (unsigned)mz * MAP_FILL_SIDE;
}
static bool matches(const struct map_fill_entry* e,
					const struct server_world* w, int32_t x, int32_t z) {
	return e->generation == w->generation && e->world == w->world_index
		&& e->dimension == w->dimension && e->x == x && e->z == z;
}
static void invalidate(uint32_t hash, w_coord_t x, w_coord_t z) {
	if(!s_fill)
		return;
	for(unsigned lane = 0; lane < 2; lane++) {
		struct map_fill_entry* e = &s_fill->entry[slot_for(lane, x, z)];
		if(e->path_hash == hash && e->x == x && e->z == z) {
			e->revision++;
			e->state = MF_EMPTY;
			e->checked_tick = UINT32_MAX;
		}
	}
	for(unsigned k = 0; k < MAP_GEN_WORLDS; k++) {
		struct map_gen_world* g = &s_fill->gen[k];
		if(g->record && g->record_hash == hash && g->record_x == x
		   && g->record_z == z)
			map_fill_gen_drop_record(g);
		if(g->head_fresh && g->head_x == x && g->head_z == z)
			g->head_fresh = false;
	}
}
/* Legacy publication rollback is the only archive index mutation that may
 * occur on its helper. Its atomic epoch invalidates owner cache state here,
 * never through a callback racing these entries. */
static uint32_t check_epoch(void) {
	uint32_t epoch = region_archive_map_snapshot_epoch();
	if(s_fill && epoch != s_fill->snapshot_epoch) {
		for(unsigned k = 0; k < MAP_FILL_SLOTS; k++) {
			s_fill->entry[k].revision++;
			s_fill->entry[k].state = MF_EMPTY;
			s_fill->entry[k].checked_tick = UINT32_MAX;
		}
		for(unsigned k = 0; k < MAP_GEN_WORLDS; k++) {
			map_fill_gen_drop_record(&s_fill->gen[k]);
			s_fill->gen[k].head_fresh = false;
		}
		s_fill->snapshot_epoch = epoch;
	}
	return epoch;
}
static void transform(const uint8_t* ids, const uint8_t* heights, void* ctx) {
	struct map_fill_summary* summary = ctx;
	for(unsigned z = 0; z < 16; z++)
		for(unsigned x = 0; x < 16; x++)
			map_fill_sample_column(ids, heights, x, z,
								   &summary->column[x + z * 16u]);
}
static bool map_gen_evict_hold(const struct server_world* w, w_coord_t cx,
							   w_coord_t cz) {
	return map_fill_gen_pinned(w, cx, cz);
}
void map_fill_shutdown(void) {
	if(!s_fill)
		return;
	if(server_world_evict_hold == map_gen_evict_hold)
		server_world_evict_hold = NULL;
	if(server_world_save_observe == map_fill_gen_note_save)
		server_world_save_observe = NULL;
	if(server_world_populate_order_hold == map_fill_gen_order_hold)
		server_world_populate_order_hold = NULL;
	region_archive_map_snapshot_observe(NULL);
#if CW_MAPSTAGE_DIAG
	hw_chunk_cost_set_capture(NULL);
	s_ms_cur.pending = false;
#endif
	region_archive_map_snapshot_destroy(s_fill->snapshot);
	for(unsigned k = 0; k < MAP_GEN_WORLDS; k++)
		map_fill_gen_drop_record(&s_fill->gen[k]);
	mem2_free_sized(s_fill, sizeof(*s_fill));
	s_fill = NULL;
}
bool map_fill_reset(void) {
	map_fill_shutdown();
	s_fill = mem2_alloc_strict_tagged(sizeof(*s_fill), MEM2_T_MAP_FILL);
	if(!s_fill)
		return false;
	memset(s_fill, 0, sizeof(*s_fill));
	if(hw_telemetry_active()) {
		memset(s_mapob_history, 0, sizeof s_mapob_history);
		s_mapob_pending = false;
	}
	s_fill->snapshot = region_archive_map_snapshot_create();
	if(!s_fill->snapshot) {
		map_fill_shutdown();
		return false;
	}
	s_fill->snapshot_epoch = region_archive_map_snapshot_epoch();
	s_fill->stats.cache_bytes = sizeof(*s_fill);
	s_fill->gen_interval = s_cfg_interval;
	s_fill->gen_pin_max = s_cfg_pin_max;
	for(unsigned k = 0; k < MAP_GEN_WORLDS; k++)
		memset(s_fill->gen[k].pin_hash, 0, sizeof(s_fill->gen[k].pin_hash));
	server_world_evict_hold = map_gen_evict_hold;
	server_world_save_observe = map_fill_gen_note_save;
	server_world_populate_order_hold = map_fill_gen_order_hold;
	region_archive_map_snapshot_observe(invalidate);
	return true;
}
bool map_fill_active(void) {
	return s_fill != NULL;
}
static void max_us(uint32_t* maximum, ptime_t begin) {
	uint64_t us = time_diff_us(begin, time_get());
	if(us > *maximum)
		*maximum = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}
/* MAPFILL S2: the generation FIFO head gets the S1 worker slot BEFORE this
 * tick's sweep (which otherwise submits its own first miss every tick and
 * starves the head's saved/absent verdict until its column comes round). */
static void map_fill_gen_head_verdict(struct server_world* w);
void map_fill_tick(struct server_world* w) {
	if(!s_fill || !w || w->world_index >= 2)
		return;
	(void)check_epoch();
	unsigned world = w->world_index;
	++s_fill->turn;
	if(++s_fill->tick[world] == 0)
		++s_fill->tick[world];
	s_fill->request_used[world] = false;
	if(!s_fill->pending) {
		map_fill_gen_head_verdict(w); /* S2: the head takes this tick's slot */
		return;
	}
	ptime_t begin = time_get();
	enum region_archive_read_result result;
	bool ready = region_archive_map_snapshot_poll(s_fill->snapshot, &result);
	max_us(&s_fill->stats.poll_max_us, begin);
	if(!ready)
		return;
	max_us(&s_fill->stats.completion_max_us, s_fill->submitted);
	struct map_fill_entry* e = &s_fill->entry[s_fill->pending_slot];
	if(e->revision != s_fill->pending_revision || e->state != MF_LOADING) {
		s_fill->stats.stale++;
	} else if(result == REGION_ARCHIVE_READ_OK) {
		begin = time_get();
		e->summary = s_fill->completed;
		max_us(&s_fill->stats.copy_max_us, begin);
		e->state = MF_READY;
		s_fill->stats.completed++;
		/* S2 r3: the head's query also carried the framed record: keep it
		 * for the install (one per world; a stale one is replaced). */
		if(e->keep && e->world < MAP_GEN_WORLDS) {
			struct map_gen_world* g = &s_fill->gen[e->world];
			uint8_t* rec = NULL;
			size_t n = 0;
			map_fill_gen_drop_record(g);
			if(region_archive_map_snapshot_take_record(s_fill->snapshot, &rec, &n)) {
				g->record = rec;
				g->record_n = n;
				g->record_x = e->x;
				g->record_z = e->z;
				g->record_generation = e->generation;
				g->record_hash = e->path_hash;
			}
		}
	} else if(result == REGION_ARCHIVE_READ_ABSENT) {
		e->state = MF_ABSENT;
		s_fill->stats.absent++;
	} else {
		e->state = MF_ERROR;
		e->retry_tick = s_fill->tick[e->world] + 20u;
		s_fill->stats.errors++;
	}
	bool released = region_archive_map_snapshot_release(s_fill->snapshot);
	assert(released);
	(void)released;
	s_fill->pending = false;
	map_fill_gen_head_verdict(w);
}
enum map_fill_status map_fill_ready(struct server_world* w, unsigned lane,
									int32_t cx, int32_t cz) {
	if(!w || lane >= 2)
		return MAP_FILL_ERROR;
	struct server_chunk* sc
		= dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
	if(sc)
		return MAP_FILL_READY;
	if(!s_fill || w->world_index >= 2 || !w->generation)
		return MAP_FILL_PENDING;
	(void)check_epoch();
	unsigned slot = slot_for(lane, cx, cz);
	struct map_fill_entry* e = &s_fill->entry[slot];
	if(!matches(e, w, cx, cz)) {
		e->revision++;
		e->x = cx;
		e->z = cz;
		e->generation = w->generation;
		e->world = w->world_index;
		e->dimension = w->dimension;
		e->state = MF_EMPTY;
		e->checked_tick = UINT32_MAX;
		e->retiring_job = 0;
	}
	/* Retiring bytes survive failed publication. They outrank the archive's
	 * rolled-back index. Check once per coordinate/tick, never per subpixel. */
	const struct buffer* record = NULL;
	uint64_t retiring_job = 0;
	if(e->checked_tick != s_fill->tick[w->world_index]) {
		e->checked_tick = s_fill->tick[w->world_index];
		for(size_t k = 0; k < SERVER_WORLD_RETIRING_MAX; k++) {
			const struct server_world_retiring* r = &w->retiring[k];
			if(r->active && r->id == S_CHUNK_ID(cx, cz)) {
				record = &r->record;
				retiring_job = r->save_job;
				break;
			}
		}
		if(record && retiring_job != e->retiring_job) {
			e->revision++;
			e->state = MF_EMPTY;
			e->retiring_job = retiring_job;
		}
	}
	if(e->state == MF_READY)
		return MAP_FILL_READY;
	if(e->state == MF_ABSENT)
		return MAP_FILL_NEEDS_GENERATION;
	if(e->state == MF_ERROR
	   && (int32_t)(s_fill->tick[w->world_index] - e->retry_tick) < 0)
		return MAP_FILL_ERROR;
	s_fill->demand[lane] = true;
	s_fill->demand_turn[lane] = s_fill->turn;
	if(s_fill->pending || s_fill->request_used[w->world_index])
		return MAP_FILL_PENDING;
	/* Alternating inventory owners, with a two-world-tick expiry when the
	 * preferred holder stops requesting terrain. A walking host cannot keep
	 * a stationary guest behind an endless stream of fresh cache misses. */
	unsigned other = lane ^ 1u;
	if(s_fill->preferred_lane != lane && s_fill->demand[other]
	   && (uint32_t)(s_fill->turn - s_fill->demand_turn[other]) <= 2u)
		return MAP_FILL_PENDING;
	/* If a prior query this tick saw the retained record while another job was
	 * busy, recover its pointer now; no pointer is cached across owner calls.
	 */
	if(e->retiring_job && !record)
		for(size_t k = 0; k < SERVER_WORLD_RETIRING_MAX; k++) {
			const struct server_world_retiring* r = &w->retiring[k];
			if(r->active && r->id == S_CHUNK_ID(cx, cz)) {
				record = &r->record;
				break;
			}
		}
	struct region_archive* ra = NULL;
	for(size_t k = 0; k < server_world_region_count(w); k++) {
		struct region_archive* candidate = server_world_region_at(w, k);
		if(candidate && candidate->x == (cx >> 5)
		   && candidate->z == (cz >> 5)) {
			ra = candidate;
			break;
		}
	}
	s_fill->request_used[w->world_index] = true;
	char path[MAP_FILL_PATH];
	int n = snprintf(path, sizeof(path), "%s%s/region/r.%d.%d.mcr",
					 string_get_cstr(w->level_name),
					 w->dimension == WORLD_DIM_NETHER ? "/DIM-1" : "", cx >> 5,
					 cz >> 5);
	if(n < 0 || (size_t)n >= sizeof(path))
		return MAP_FILL_ERROR;
	e->path_hash = region_archive_map_path_hash(path);
	ptime_t begin = time_get();
	/* A world without cold map demand needs no storage-helper mutexes. Start
	 * the existing worker only for the first admitted cold request. */
	const bool keep = s_fill->keep_next;
	s_fill->keep_next = false;
	region_archive_map_snapshot_keep_record(s_fill->snapshot, keep);
	bool submitted = region_archive_map_snapshot_warmup()
		&& region_archive_map_snapshot_submit(
			s_fill->snapshot, ra, path, cx, cz, record, transform,
			&s_fill->completed);
	max_us(&s_fill->stats.submit_max_us, begin);
	if(submitted) {
		e->keep = keep;
		e->state = MF_LOADING;
		s_fill->pending = true;
		s_fill->pending_slot = slot;
		s_fill->pending_revision = e->revision;
		s_fill->request_used[w->world_index] = true;
		s_fill->submitted = begin;
		s_fill->stats.requests++;
		s_fill->preferred_lane = lane ^ 1u;
	} else
		region_archive_map_snapshot_keep_record(s_fill->snapshot, false);
	return MAP_FILL_PENDING;
}
bool map_fill_read(struct server_world* w, unsigned lane, int32_t x, int32_t z,
				   struct map_fill_column* out) {
	assert(w && out && lane < 2);
	struct server_chunk* sc
		= dict_server_chunks_get(w->chunks, S_CHUNK_ID(x >> 4, z >> 4));
	if(sc) {
		map_fill_sample_column(sc->ids, sc->heightmap, (unsigned)x & 15u,
							   (unsigned)z & 15u, out);
		return true;
	}
	if(!s_fill)
		return false;
	uint32_t epoch = check_epoch();
	struct map_fill_entry* e = &s_fill->entry[slot_for(lane, x >> 4, z >> 4)];
	if(!matches(e, w, x >> 4, z >> 4) || e->state != MF_READY)
		return false;
	*out = e->summary.column[((unsigned)x & 15u) + ((unsigned)z & 15u) * 16u];
	return epoch == region_archive_map_snapshot_epoch();
}
void map_fill_deferred(void) {
	if(s_fill)
		s_fill->stats.deferred_columns++;
}
void map_fill_get_stats(struct map_fill_stats* out) {
	if(!out)
		return;
	*out = s_fill ? s_fill->stats : (struct map_fill_stats) {0};
	if(s_fill) {
		out->snapshot_bytes
			= region_archive_map_snapshot_bytes(s_fill->snapshot);
		out->total_limit_bytes
			= sizeof(*s_fill) + region_archive_map_snapshot_limit_bytes();
	}
}

/* ======================= MAPFILL S2: generation ======================== */
static struct map_gen_world* gen_world(const struct server_world* w) {
	if(!s_fill || !w || w->world_index >= MAP_GEN_WORLDS)
		return NULL;
	return &s_fill->gen[w->world_index];
}
static unsigned pin_hash_of(int32_t x, int32_t z) {
	uint32_t h = (uint32_t)x * 0x9E3779B1u ^ ((uint32_t)z * 0x85EBCA77u);
	h ^= h >> 15;
	return h & (MAP_GEN_PIN_HASH - 1u);
}
static int pin_find(const struct map_gen_world* g, int32_t x, int32_t z) {
	unsigned h = pin_hash_of(x, z);
	for(unsigned probe = 0; probe < MAP_GEN_PIN_HASH; probe++) {
		int16_t v = g->pin_hash[(h + probe) & (MAP_GEN_PIN_HASH - 1u)];
		if(v == 0)
			return -1;
		if(v > 0 && g->pin[v - 1].x == x && g->pin[v - 1].z == z)
			return v - 1;
		/* v < 0: tombstone, keep probing */
	}
	return -1;
}
static void pin_hash_insert(struct map_gen_world* g, int index) {
	unsigned h = pin_hash_of(g->pin[index].x, g->pin[index].z);
	for(unsigned probe = 0; probe < MAP_GEN_PIN_HASH; probe++) {
		int16_t* v = &g->pin_hash[(h + probe) & (MAP_GEN_PIN_HASH - 1u)];
		if(*v <= 0) {
			*v = (int16_t)(index + 1);
			return;
		}
	}
	assert(0 && "pin hash is more than half empty by construction");
}
static void pin_hash_remove(struct map_gen_world* g, int index) {
	unsigned h = pin_hash_of(g->pin[index].x, g->pin[index].z);
	for(unsigned probe = 0; probe < MAP_GEN_PIN_HASH; probe++) {
		int16_t* v = &g->pin_hash[(h + probe) & (MAP_GEN_PIN_HASH - 1u)];
		if(*v == 0)
			return;
		if(*v == index + 1) {
			*v = -1;
			return;
		}
	}
}
/* Tombstones accumulate across pin churn; rebuild once they could make a
 * probe chain long (cheap: <= 160 inserts into a 512-slot table). */
static void pin_hash_rebuild(struct map_gen_world* g) {
	memset(g->pin_hash, 0, sizeof(g->pin_hash));
	for(unsigned k = 0; k < MAP_FILL_GEN_PIN_CAP; k++)
		if(g->pin[k].used)
			pin_hash_insert(g, (int)k);
	g->pin_tombstones = 0;
}
bool map_fill_gen_pinned(const struct server_world* w, int32_t cx, int32_t cz) {
	const struct map_gen_world* g = gen_world(w);
	if(!g || !g->pin_count)
		return false;
	int i = pin_find(g, cx, cz);
	return i >= 0 && g->pin[i].generation == w->generation;
}
static bool pin_add(struct map_gen_world* g, const struct server_world* w,
					int32_t x, int32_t z, unsigned lane) {
	if(g->pin_count >= MAP_FILL_GEN_PIN_CAP || pin_find(g, x, z) >= 0)
		return false;
	int index = -1;
	for(unsigned k = 0; k < MAP_FILL_GEN_PIN_CAP; k++)
		if(!g->pin[k].used) {
			index = (int)k;
			break;
		}
	assert(index >= 0);
	g->pin[index] = (struct map_gen_pin) {.x = x,
		.z = z,
		.generation = w->generation,
		.used = true,
		.lane = (uint8_t)lane};
	pin_hash_insert(g, index);
	g->pin_order[(g->pin_head + g->pin_count) % MAP_FILL_GEN_PIN_CAP]
		= (uint16_t)index;
	g->pin_count++;
	s_fill->gen_stats.pins++;
	if(s_fill->gen_stats.pins > s_fill->gen_stats.pins_peak)
		s_fill->gen_stats.pins_peak = s_fill->gen_stats.pins;
	return true;
}
/* Remove the FIFO entry at position `pos` (0 = oldest), keeping order. */
static void pin_remove_at(struct map_gen_world* g, unsigned pos) {
	unsigned slot = (g->pin_head + pos) % MAP_FILL_GEN_PIN_CAP;
	int index = g->pin_order[slot];
	pin_hash_remove(g, index);
	g->pin[index].used = false;
	for(unsigned k = pos + 1; k < g->pin_count; k++) {
		unsigned from = (g->pin_head + k) % MAP_FILL_GEN_PIN_CAP;
		unsigned to = (g->pin_head + k - 1) % MAP_FILL_GEN_PIN_CAP;
		g->pin_order[to] = g->pin_order[from];
	}
	g->pin_count--;
	s_fill->gen_stats.pins--;
	if(++g->pin_tombstones >= MAP_GEN_PIN_HASH / 4u)
		pin_hash_rebuild(g);
}
static bool lane_window_live(const struct map_gen_world* g, unsigned lane) {
	return g->win_valid[lane]
		&& (uint32_t)(s_fill->turn - g->win_turn[lane]) <= 4u;
}
static bool in_any_live_window(const struct map_gen_world* g, int32_t x,
							   int32_t z) {
	for(unsigned lane = 0; lane < 2; lane++)
		if(lane_window_live(g, lane) && x >= g->win_x0[lane]
		   && x <= g->win_x1[lane] && z >= g->win_z0[lane]
		   && z <= g->win_z1[lane])
			return true;
	return false;
}
static void map_fill_gen_drop_record(struct map_gen_world* g) {
	if(g && g->record) {
		mem2_free_sized(g->record, g->record_n);
		g->record = NULL;
		g->record_n = 0;
	}
}
/* server_world_save_observe: a publication of (x,z) ages everything the map
 * knew about that chunk (worker verdict, retained record): the next head
 * query reads the new truth. Also drops the sweep's paint entry so a
 * repainted column samples the saved bytes, never a pre-save summary. */
static void map_fill_gen_note_save(const struct server_world* w, int32_t x,
								   int32_t z) {
	if(!s_fill || !w || w->world_index >= MAP_GEN_WORLDS)
		return;
	for(unsigned lane = 0; lane < 2; lane++) {
		struct map_fill_entry* e = &s_fill->entry[slot_for(lane, x, z)];
		if(e->x == x && e->z == z && e->world == w->world_index
		   && e->state != MF_LOADING) {
			e->revision++;
			e->state = MF_EMPTY;
			e->checked_tick = UINT32_MAX;
		}
	}
	struct map_gen_world* g = &s_fill->gen[w->world_index];
	if(g->record && g->record_x == x && g->record_z == z)
		map_fill_gen_drop_record(g);
	if(g->head_fresh && g->head_x == x && g->head_z == z) {
		g->head_fresh = false;
		s_fill->gen_stats.stale_verdicts++;
	}
}
/* The FIFO head's verdict is queried FRESH when the request becomes head
 * (and again after any save of that chunk), through the worker, keeping the
 * saved record: the verdict the dispatch trusts is never older than the
 * head's own residency gap. One query per world tick at most; the sweep's
 * own paint query yields the slot to it (map_fill_tick). */
static void map_fill_gen_head_verdict(struct server_world* w) {
	struct map_gen_world* g = gen_world(w);
	if(!g || !g->count || s_fill->pending)
		return;
	const struct map_gen_req* r = &g->queue[g->head];
	if(r->generation != w->generation || !in_any_live_window(g, r->x, r->z))
		return; /* only a head the held map still wants takes the slot */
	if(g->head_fresh && g->head_x == r->x && g->head_z == r->z
	   && g->head_generation == r->generation)
		return;
	if(dict_server_chunks_get(w->chunks, S_CHUNK_ID(r->x, r->z)))
		return; /* resident: the service pops it, no verdict needed */
	struct map_fill_entry* e = &s_fill->entry[slot_for(r->lane, r->x, r->z)];
	if(matches(e, w, r->x, r->z)) {
		if(e->state == MF_LOADING)
			return; /* the sweep's own query is in flight: wait for it */
		if(e->state == MF_ERROR
		   && (int32_t)(s_fill->tick[w->world_index] - e->retry_tick) < 0)
			return; /* the worker's error back-off (20 ticks) */
		e->revision++;
		e->state = MF_EMPTY;
		e->checked_tick = UINT32_MAX;
	}
	s_fill->keep_next = true;
	(void)map_fill_ready(w, r->lane, r->x, r->z);
	s_fill->keep_next = false;
	if(matches(e, w, r->x, r->z) && e->state == MF_LOADING) {
		g->head_fresh = true;
		g->head_x = r->x;
		g->head_z = r->z;
		g->head_generation = r->generation;
		s_fill->gen_stats.refreshes++;
	}
}
/* Per-hold settlement memory (Sol r1 B3): a chunk whose pin was released as
 * settled, or whose insertion was left to walking because it is saved, is
 * not requested again by that lane while the lane's window still holds it.
 * The slot is keyed by absolute coordinates; a window shift that maps a
 * different chunk onto the slot overwrites it. */
static void slot_mark_settled(struct map_gen_world* g, unsigned lane,
							  int32_t x, int32_t z) {
	struct map_gen_slot* slot = &g->slot[lane][slot_for(0, x, z)];
	*slot = (struct map_gen_slot) {.x = x, .z = z, .settled = true};
}
/* Beta ChunkProvider.java:52-66: chunk (x,z) belongs to the quadrants of the
 * origins (x,z) (x-1,z) (x,z-1) (x-1,z-1). It is settled for this hold once
 * each origin is populated, or its quadrant reaches outside every live map
 * window (no held map will complete it; Beta would not populate it either),
 * or its quadrant needs a chunk that is SAVED and not resident (the map
 * never reads the card on the tick; walking's loader completes that
 * quadrant later, exactly as ChunkProvider.prepareChunk would at that
 * insertion). An absent origin or neighbour inside the window is still owed
 * an insertion by the sweep, so the pin stays. */
static bool pin_settled(struct map_gen_world* g, struct server_world* w,
						unsigned lane, int32_t x, int32_t z) {
	static const int offsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
	for(unsigned i = 0; i < 4; i++) {
		int32_t ox = x + offsets[i][0], oz = z + offsets[i][1];
		struct server_chunk* origin
			= dict_server_chunks_get(w->chunks, S_CHUNK_ID(ox, oz));
		if(origin && origin->populated)
			continue;
		bool done = false;
		for(int dz = 0; dz < 2 && !done; dz++)
			for(int dx = 0; dx < 2 && !done; dx++) {
				int32_t qx = ox + dx, qz = oz + dz;
				if(!in_any_live_window(g, qx, qz)) {
					done = true;
					break;
				}
				if(dict_server_chunks_get(w->chunks, S_CHUNK_ID(qx, qz)))
					continue;
				const struct map_gen_slot* slot
					= &g->slot[lane][slot_for(0, qx, qz)];
				if(slot->settled && slot->x == qx && slot->z == qz)
					done = true; /* saved, left to walking's loader */
			}
		if(!done)
			return false;
	}
	return true;
}
/* Bounded (Opus r2 N5): at most MAP_GEN_SCAN_PER_TICK pins are examined per
 * update, from a rotating cursor, and at most two are released; the scan's
 * time is measured and charged to this update's slack by the caller. Force
 * drops always start from the OLDEST pin (position 0). */
static uint32_t pins_release(struct map_gen_world* g, struct server_world* w,
							 unsigned force_drops) {
	ptime_t begin = time_get();
	unsigned released = 0, examined = 0;
	while(force_drops && g->pin_count && released < MAP_GEN_RELEASE_PER_TICK) {
		const struct map_gen_pin* p
			= &g->pin[g->pin_order[g->pin_head % MAP_FILL_GEN_PIN_CAP]];
		if(p->generation == w->generation
		   && pin_settled(g, w, p->lane, p->x, p->z)) {
			slot_mark_settled(g, p->lane, p->x, p->z);
			pin_remove_at(g, 0);
			s_fill->gen_stats.pin_releases++;
		} else {
			/* Walking wins / liveness: the oldest unsettled pins become
			 * evictable. Their quadrants are completed later by whichever
			 * insertion makes them whole (Beta's rule), never by the map
			 * re-reading the card: the chunk is re-requested only if the
			 * sweep still sees it absent. */
			pin_remove_at(g, 0);
			s_fill->gen_stats.pin_force_drops++;
			force_drops--;
		}
		released++;
		examined++;
	}
	if(g->pin_scan_pos >= g->pin_count)
		g->pin_scan_pos = 0;
	while(g->pin_count && released < MAP_GEN_RELEASE_PER_TICK
		  && examined < MAP_GEN_SCAN_PER_TICK && examined < g->pin_count + 2u) {
		unsigned pos = g->pin_scan_pos % g->pin_count;
		const struct map_gen_pin* p
			= &g->pin[g->pin_order[(g->pin_head + pos) % MAP_FILL_GEN_PIN_CAP]];
		examined++;
		if(p->generation != w->generation) {
			pin_remove_at(g, pos);
			s_fill->gen_stats.pin_drops++;
			continue; /* the cursor now names the next pin */
		}
		if(pin_settled(g, w, p->lane, p->x, p->z)) {
			slot_mark_settled(g, p->lane, p->x, p->z);
			pin_remove_at(g, pos);
			s_fill->gen_stats.pin_releases++;
			released++;
			continue;
		}
		g->pin_scan_pos = pos + 1;
	}
	uint64_t us = time_diff_us(begin, time_get());
	if(us > s_fill->gen_stats.scan_max_us)
		s_fill->gen_stats.scan_max_us = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
	return (uint32_t)((us + 999u) / 1000u);
}
void map_fill_gen_configure(unsigned interval_ticks, unsigned pin_max,
							unsigned deadline_ms) {
	s_cfg_interval = interval_ticks ? interval_ticks : 1u;
	s_cfg_pin_max = pin_max > MAP_FILL_GEN_PIN_CAP ? MAP_FILL_GEN_PIN_CAP
		: pin_max ? pin_max : 1u;
	(void)deadline_ms; /* the deadline lives with the admission (server_local) */
	if(s_fill) {
		s_fill->gen_interval = s_cfg_interval;
		s_fill->gen_pin_max = s_cfg_pin_max;
	}
}
void map_fill_window(const struct server_world* w, unsigned lane, int32_t cx0,
					 int32_t cz0, int32_t cx1, int32_t cz1) {
	struct map_gen_world* g = gen_world(w);
	if(!g || lane >= 2)
		return;
	g->win_x0[lane] = cx0;
	g->win_z0[lane] = cz0;
	g->win_x1[lane] = cx1;
	g->win_z1[lane] = cz1;
	g->win_turn[lane] = s_fill->turn;
	g->win_valid[lane] = true;
}
void map_fill_request(struct server_world* w, unsigned lane, int32_t cx,
					  int32_t cz) {
	struct map_gen_world* g = gen_world(w);
	if(!g || lane >= 2 || !w->generation || !w->generator)
		return;
	if(dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz)))
		return; /* ChunkProvider.provideChunk: resident, nothing to do */
	struct map_gen_slot* slot = &g->slot[lane][slot_for(0, cx, cz)];
	if(slot->x == cx && slot->z == cz) {
		if(slot->queued)
			return; /* already queued by this lane */
		if(slot->settled) {
			s_fill->gen_stats.settled_skips++;
			return; /* settled this hold: evicted or saved, never re-read */
		}
	}
	if(g->count >= MAP_GEN_QUEUE)
		return; /* the sweep re-requests next time this column comes round */
	g->queue[(g->head + g->count) % MAP_GEN_QUEUE] = (struct map_gen_req) {
		.x = cx, .z = cz, .generation = w->generation, .lane = (uint8_t)lane};
	g->count++;
	*slot = (struct map_gen_slot) {.x = cx, .z = cz, .queued = true};
	s_fill->gen_stats.requests++;
	s_fill->gen_stats.queue++;
	if(s_fill->gen_stats.queue > s_fill->gen_stats.queue_peak)
		s_fill->gen_stats.queue_peak = s_fill->gen_stats.queue;
	if(!g->filling) {
		g->filling = true;
		g->fill_start_tick = g->ticks;
	}
}
static void queue_pop(struct map_gen_world* g) {
	struct map_gen_req* r = &g->queue[g->head];
	struct map_gen_slot* slot = &g->slot[r->lane][slot_for(0, r->x, r->z)];
	if(slot->queued && slot->x == r->x && slot->z == r->z)
		slot->queued = false;
	g->head = (g->head + 1) % MAP_GEN_QUEUE;
	g->count--;
	s_fill->gen_stats.queue--;
	if(!g->count && g->filling) {
		g->filling = false;
		s_fill->gen_stats.fill_ticks_last = g->ticks - g->fill_start_tick;
		if(s_fill->gen_stats.fill_ticks_last > s_fill->gen_stats.fill_ticks)
			s_fill->gen_stats.fill_ticks = s_fill->gen_stats.fill_ticks_last;
	}
}
/* Cost model: a whole insertion = terrain (fresh) or install-from-record
 * (saved) + n eligible populations. Each part is the max of its last four
 * measured samples; before any sample a part is seeded at half the deadline,
 * so the very first insertion is admitted only into an update that is still
 * almost empty, and real Wii numbers take over from the first dispatch on. */
/* The prior for a part with no sample yet: walking's own measured maximum
 * for this dimension (the chunk_cost recorder: terrain, one populate
 * transaction; the install-from-record is bounded by a terrain generation),
 * else a quarter of the deadline; halved once per aging step. */
static unsigned part_prior_ms(const struct map_gen_world* g, unsigned part,
							  int32_t deadline_ms, unsigned dim) {
	struct hw_chunk_cost cc;
	hw_chunk_cost_snapshot(&cc);
	uint32_t us = 0;
	if(dim < HW_CC_DIMS) {
		if(part == 1)
			us = cc.stage[HW_CC_POPULATE][dim].max_us;
		else
			us = cc.stage[HW_CC_TERRAIN][dim].max_us
				+ (part == 0 ? cc.stage[HW_CC_TERRAIN_LIGHT][dim].max_us : 0);
	}
	unsigned ms = us ? (unsigned)((us + 999u) / 1000u)
					 : (unsigned)(deadline_ms > 0 ? deadline_ms / 4 : 25);
	ms >>= g->prior_age[part];
	return ms ? ms : 1u;
}
static unsigned part_ms(const struct map_gen_world* g, unsigned part,
						int32_t deadline_ms, unsigned dim) {
	if(!g->pred_n[part])
		return part_prior_ms(g, part, deadline_ms, dim);
	unsigned worst = 0, keep = g->pred_keep[part] ? g->pred_keep[part] : 1u;
	unsigned n = g->pred_n[part] < MAP_GEN_PRED_WINDOW ? g->pred_n[part] : MAP_GEN_PRED_WINDOW;
	for(unsigned k = 0; k < n && k < keep; k++) {
		unsigned slot = (g->pred_n[part] - 1 - k) % MAP_GEN_PRED_WINDOW;
		if(g->pred[part][slot] > worst)
			worst = g->pred[part][slot];
	}
	return worst ? worst : 1u;
}
static void part_note(struct map_gen_world* g, unsigned part, uint32_t ms) {
	if(hw_telemetry_active()) s_mapob_history[g - s_fill->gen].part_tick[part][g->pred_n[part] % MAP_GEN_PRED_WINDOW] = g->ticks;
	g->pred[part][g->pred_n[part] % MAP_GEN_PRED_WINDOW]
		= (uint16_t)(ms > UINT16_MAX ? UINT16_MAX : ms);
	g->pred_n[part]++;
	g->pred_keep[part] = MAP_GEN_PRED_WINDOW;
	g->prior_age[part] = 0;
	g->slack_streak = 0;
}
static unsigned whole_ms(const struct map_gen_world* g, unsigned first_part, unsigned pops) {
	unsigned kind = first_part == 2 ? 1u : 0u;
	unsigned n = g->whole_n[kind][pops];
	unsigned keep = g->whole_keep[kind][pops];
	unsigned worst = 0;
	for(unsigned k = 0; k < n && k < keep && k < MAP_GEN_PRED_WINDOW; k++) {
		unsigned slot = (n - 1 - k) % MAP_GEN_PRED_WINDOW;
		if(g->whole[kind][pops][slot] > worst)
			worst = g->whole[kind][pops][slot];
	}
	return worst;
}
static void whole_note(struct map_gen_world* g, unsigned first_part, unsigned pops, uint32_t ms) {
	unsigned kind = first_part == 2 ? 1u : 0u;
	unsigned n = g->whole_n[kind][pops];
	if(hw_telemetry_active()) s_mapob_history[g - s_fill->gen].whole_tick[kind][pops][n % MAP_GEN_PRED_WINDOW] = g->ticks;
	if(hw_telemetry_active()) s_mapob_history[g - s_fill->gen].expired[kind][pops] = false;
	g->whole[kind][pops][n % MAP_GEN_PRED_WINDOW]
		= (uint16_t)(ms > UINT16_MAX ? UINT16_MAX : ms);
	g->whole_n[kind][pops] = n + 1;
	g->whole_keep[kind][pops] = MAP_GEN_PRED_WINDOW;
}
/* Liveness (Opus r3 N1 / Astra B3): a head refused for slack MAP_GEN_AGE_AFTER
 * times in a row ages the parts its prediction used: a measured max shrinks
 * to its newer samples, an unmeasured prior halves. The dispatch itself is
 * still never admitted over the deadline; if the aged guess was wrong the
 * real cost is measured (overbudget, unit_max_us) and the max is high again. */
static void slack_refused(struct map_gen_world* g, const unsigned* parts, unsigned n,
					  unsigned pops) {
	if(++g->slack_streak % MAP_GEN_AGE_AFTER)
		return;
	for(unsigned i = 0; i < n; i++) {
		unsigned part = parts[i];
		if(g->pred_n[part]) {
			if(g->pred_keep[part] > 1) g->pred_keep[part]--;
			else if(g->prior_age[part] < MAP_GEN_PRIOR_AGE_MAX) {
				/* even the newest sample does not fit: let it age too */
				g->pred_n[part] = 0;
				g->prior_age[part]++;
			}
		} else if(g->prior_age[part] < MAP_GEN_PRIOR_AGE_MAX)
			g->prior_age[part]++;
	}
	if(parts[0] != 1) {
		unsigned kind = parts[0] == 2 ? 1u : 0u;
		uint8_t* keep = &g->whole_keep[kind][pops];
		if(*keep > 1) (*keep)--;
		else if(*keep) {
			/* The newest floor can expire so this head eventually makes progress. */
			g->whole_n[kind][pops] = 0;
			if(hw_telemetry_active()) s_mapob_history[g - s_fill->gen].expired[kind][pops] = true;
			*keep = 0;
		}
	}
	s_fill->gen_stats.agings++;
}
#ifdef CAVEWII_SERVER_LOCAL_TEST
void map_fill_test_note_part(unsigned world, unsigned part, uint32_t ms) {
	if(s_fill && world < MAP_GEN_WORLDS && part < MAP_GEN_PRED_PARTS)
		part_note(&s_fill->gen[world], part, ms);
}
#endif
/* ChunkProvider.prepareChunk:52-66 as a pure prediction: with (x,z) just
 * installed, which of the four origins would populate now? */
static unsigned predicted_populations(struct server_world* w, int32_t x,
									  int32_t z) {
	static const int offsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
	unsigned n = 0;
	for(unsigned i = 0; i < 4; i++) {
		int32_t ox = x + offsets[i][0], oz = z + offsets[i][1];
		bool target = ox == x && oz == z;
		struct server_chunk* origin
			= dict_server_chunks_get(w->chunks, S_CHUNK_ID(ox, oz));
		if(!target && (!origin || origin->populated))
			continue;
		bool ready = true;
		for(int dz = 0; dz < 2 && ready; dz++)
			for(int dx = 0; dx < 2 && ready; dx++) {
				int32_t qx = ox + dx, qz = oz + dz;
				if(qx == x && qz == z)
					continue;
				ready = dict_server_chunks_get(w->chunks, S_CHUNK_ID(qx, qz)) != NULL;
			}
		n += ready;
	}
	return n;
}
static void idle(struct map_gen_world* g, enum map_fill_gen_idle why) {
	s_fill->gen_stats.idle[why]++;
	/* liveness watch: every refusal-only update counts (r3b: cap-shaped AND
	 * head-of-line: slack, pending verdict, failed, owned, light, prev,
	 * owed ticks); only a dispatch, an empty queue or the K-tick spacing
	 * leaves the count alone / resets it. */
	if(why == MFG_IDLE_EMPTY)
		g->stall_ticks = 0;
	else if(why != MFG_IDLE_SPACING)
		g->stall_ticks++;
	if(why == MFG_IDLE_SLACK || why == MFG_IDLE_PENDING || why == MFG_IDLE_FAILED
	   || why == MFG_IDLE_OWNED || why == MFG_IDLE_LIGHT || why == MFG_IDLE_CAP)
		s_fill->gen_stats.hol_waits++;
}
static bool owes_population(struct server_world* w, int32_t ox, int32_t oz) {
	struct server_chunk* origin
		= dict_server_chunks_get(w->chunks, S_CHUNK_ID(ox, oz));
	if(!origin || origin->populated)
		return false;
	for(int dz = 0; dz < 2; dz++)
		for(int dx = 0; dx < 2; dx++)
			if(!dict_server_chunks_get(w->chunks, S_CHUNK_ID(ox + dx, oz + dz)))
				return false;
	return true;
}
/* After an insertion: an origin whose quadrant is now whole but that the
 * provider left unpopulated (a deferred transaction) is owed, in order. */
static void owed_scan(struct map_gen_world* g, struct server_world* w,
					  int32_t x, int32_t z) {
	static const int offsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
	for(unsigned i = 0; i < 4; i++) {
		int32_t ox = x + offsets[i][0], oz = z + offsets[i][1];
		if(!owes_population(w, ox, oz))
			continue;
		bool known = false;
		for(unsigned k = 0; k < g->owed_count && !known; k++) {
			const struct map_gen_owed* o
				= &g->owed[(g->owed_head + k) % MAP_FILL_GEN_OWED_CAP];
			known = o->x == ox && o->z == oz;
		}
		if(known)
			continue;
		if(g->owed_count >= MAP_FILL_GEN_OWED_CAP) {
			s_fill->gen_stats.owed_abandoned++;
			continue;
		}
		g->owed[(g->owed_head + g->owed_count) % MAP_FILL_GEN_OWED_CAP]
			= (struct map_gen_owed) {.x = ox, .z = oz, .generation = w->generation};
		g->owed_count++;
		s_fill->gen_stats.owed++;
		if(g->owed_count > s_fill->gen_stats.owed_peak)
			s_fill->gen_stats.owed_peak = g->owed_count;
	}
}
static void owed_pop(struct map_gen_world* g) {
	g->owed_head = (g->owed_head + 1) % MAP_FILL_GEN_OWED_CAP;
	g->owed_count--;
}
static bool light_clear(struct server_world* w, int32_t x, int32_t z) {
	if(w->light_gen_hold)
		return false;
	for(int dz = -1; dz <= 1; dz++)
		for(int dx = -1; dx <= 1; dx++)
			if(server_world_light_pinned(w, x + dx, z + dz))
				return false;
	return true;
}
static bool owned_by_walking(const struct server_world* w, int32_t x, int32_t z) {
	for(unsigned stream = 0; stream < 2; stream++)
		if(w->gen_pending[stream]
		   && llabs((int64_t)w->gen_pending_x[stream] - x) <= 2
		   && llabs((int64_t)w->gen_pending_z[stream] - z) <= 2)
			return true; /* the head's 3x3 meets walking's pending 3x3 */
	return false;
}
/* The shared gates: owed ticks, previous update, spacing, pin cap, pool,
 * transfer budget. The slack gate needs the cost and is applied by the caller. */
static bool admit_common(struct map_gen_world* g,
						 const struct map_fill_gen_admission* adm) {
	if(adm->unthrottled)
		return true;
	if(adm->blocked) {
		idle(g, MFG_IDLE_BLOCKED);
		return false;
	}
	if(adm->ticks_owed) {
		idle(g, MFG_IDLE_OWED);
		return false;
	}
	if(adm->prev_update_ms > adm->deadline_ms) {
		idle(g, MFG_IDLE_PREV);
		return false;
	}
	if(g->last_dispatch_tick
	   && g->ticks - g->last_dispatch_tick < s_fill->gen_interval) {
		idle(g, MFG_IDLE_SPACING);
		return false;
	}
	return true;
}
static bool admit_insertion(struct map_gen_world* g,
							const struct map_fill_gen_admission* adm) {
	if(adm->unthrottled)
		return true;
	if(g->pin_count >= s_fill->gen_pin_max) {
		idle(g, MFG_IDLE_PINS);
		return false;
	}
	if(adm->pool_free < MAP_GEN_POOL_RESERVE) {
		idle(g, MFG_IDLE_POOL);
		return false;
	}
	/* Transfer column budget (split / guest / Nether / transfer): walking
	 * keeps a reserve of two 3x3 footprints above the map's own 3x3. */
	if(adm->budget_cap
	   && adm->budget_occupied + 9u + MAP_GEN_WALK_RESERVE > adm->budget_cap) {
		idle(g, MFG_IDLE_BUDGET);
		return false;
	}
	return true;
}
static bool slack_ok(struct map_gen_world* g,
					 const struct map_fill_gen_admission* adm, unsigned predicted,
					 const unsigned* parts, unsigned nparts, unsigned pops,
					 unsigned cap_cls) {
	if(adm->unthrottled)
		return true;
	/* WII2: microseconds, plus the reserve for what follows the step. The
	 * r3c form (elapsed_ms + predicted > deadline_ms) filled the update to
	 * exactly 100 ms and left the truncated sub-millisecond, the pre-update
	 * stamp and the epilogue unpaid: c6_walk seq 3801/4601 = 102.9/103.1 ms
	 * whole updates around a <=55 ms step. */
	const uint32_t elapsed_us = adm->elapsed_us
		? adm->elapsed_us : (uint32_t)(adm->elapsed_ms > 0 ? adm->elapsed_ms : 0) * 1000u;
	const uint32_t deadline_us = (uint32_t)(adm->deadline_ms > 0 ? adm->deadline_ms : 0) * 1000u;
	if((uint64_t)elapsed_us + (uint64_t)predicted * 1000u + adm->reserve_us > deadline_us) {
		idle(g, MFG_IDLE_SLACK);
		slack_refused(g, parts, nparts, pops);
		return false;
	}
	/* HELD-MAP (real Wii B41 101.78 ms / B24 105.2 ms): the tick boost was
	 * on at admission and its hard cap fired INSIDE the unit, which then ran
	 * de-boosted (main preempting) past its ~3 ms of slack. A boosted unit
	 * whose predicted end crosses the cap is not admitted: its own reason,
	 * and NO slack_refused -- the predictor is right, the timing is not, so
	 * nothing ages. The head keeps its place (next update, or a tick that
	 * starts early enough). Liveness: after MAP_FILL_GEN_CAP_HOLD consecutive
	 * CAP refusals the head is admitted across the cap, priced with its
	 * class's measured post-cap surcharge; a class with none measured yet is
	 * admitted on the plain slack test above, and that unit's overrun is the
	 * measurement (no guessed multiplier). C72 r2 (Sol R70): the surcharge
	 * halves on every refusal it causes and on every new measurement, so one
	 * outlier cannot poison the class, and from 2 x MAP_FILL_GEN_CAP_HOLD
	 * consecutive CAP refusals on only the plain slack test above applies
	 * (the pre-HELD-MAP rule, the 100 ms gate included): a head is never
	 * held for the cap longer than that while the boost stays on. */
	bool probe = false;
	const unsigned pc = pops < MAP_GEN_POP_CLASSES ? pops : MAP_GEN_POP_CLASSES - 1u;
	if(adm->boost_on && adm->boost_elapsed_us < adm->boost_cap_us
	   && (uint64_t)adm->boost_elapsed_us + (uint64_t)predicted * 1000u > adm->boost_cap_us) {
		bool hold = g->cap_streak < MAP_FILL_GEN_CAP_HOLD;
		if(!hold && g->cap_streak < 2u * MAP_FILL_GEN_CAP_HOLD && g->cap_sur_known[cap_cls][pc]) {
			hold = (uint64_t)elapsed_us + (uint64_t)predicted * 1000u
				+ g->cap_sur_us[cap_cls][pc] + adm->reserve_us > deadline_us;
			if(hold)
				g->cap_sur_us[cap_cls][pc] >>= 1;
		}
		if(hold) {
			if(++g->cap_streak > s_fill->gen_stats.cap_streak_max)
				s_fill->gen_stats.cap_streak_max = g->cap_streak;
			idle(g, MFG_IDLE_CAP);
			return false;
		}
		probe = true;
		s_fill->gen_stats.cap_fallbacks++;
	}
	g->cap_streak = 0;
	g->cap_probe = probe;
	g->cap_probe_cls = (uint8_t)cap_cls;
	g->cap_probe_pops = (uint8_t)pc;
	g->cap_probe_pred_us = predicted * 1000u;
	s_fill->gen_stats.adm_elapsed_us = elapsed_us;
	s_fill->gen_stats.adm_pred_us = predicted * 1000u;
	s_fill->gen_stats.adm_reserve_us = adm->reserve_us;
	return true;
}
/* HELD-MAP: a unit admitted across the boost cap measures its class's
 * post-cap surcharge: its overrun of the prediction, or half the previous
 * surcharge when that is larger (C72 r2: an outlier decays, never sticks). */
static void cap_measured(struct map_gen_world* g, uint32_t actual_us) {
	if(!g->cap_probe)
		return;
	g->cap_probe = false;
	const uint32_t over = actual_us > g->cap_probe_pred_us ? actual_us - g->cap_probe_pred_us : 0u;
	uint32_t* sur = &g->cap_sur_us[g->cap_probe_cls][g->cap_probe_pops];
	bool* known = &g->cap_sur_known[g->cap_probe_cls][g->cap_probe_pops];
	if(!*known || over > *sur >> 1)
		*sur = over;
	else
		*sur >>= 1;
	*known = true;
}
/* WII2: the measured step against its admission (both dispatch sites). */
static void adm_measured(uint32_t actual_us) {
	s_fill->gen_stats.adm_actual_us = actual_us;
	if(actual_us > s_fill->gen_stats.adm_pred_us
	   && actual_us - s_fill->gen_stats.adm_pred_us > s_fill->gen_stats.short_max_us)
		s_fill->gen_stats.short_max_us = actual_us - s_fill->gen_stats.adm_pred_us;
}
/* The owed FIFO's live front (dead entries dropped), or -1. */
static int owed_front(struct map_gen_world* g, struct server_world* w) {
	while(g->owed_count) {
		struct map_gen_owed* o = &g->owed[g->owed_head];
		if(o->generation != w->generation) {
			owed_pop(g);
			continue;
		}
		struct server_chunk* origin
			= dict_server_chunks_get(w->chunks, S_CHUNK_ID(o->x, o->z));
		if(!origin || origin->populated) {
			/* done by a later insertion or walking, or evicted (walking
			 * completes the quadrant at the insertion that makes it whole) */
			if(origin)
				s_fill->gen_stats.owed_done++;
			else
				s_fill->gen_stats.owed_abandoned++;
			owed_pop(g);
			g->owed_front_age = 0;
			continue;
		}
		if(!owes_population(w, o->x, o->z)) {
			s_fill->gen_stats.owed_abandoned++; /* a quadrant chunk left */
			owed_pop(g);
			g->owed_front_age = 0;
			continue;
		}
		return (int)g->owed_head;
	}
	return -1;
}
/* server_world_populate_order_hold (Astra r3 B2 / r3c B4): while the map
 * owes a population in the NETHER (one shared hellRNG, Beta ChunkProvider
 * .java:52-66 order), another owner that wants to populate a different
 * origin RUNS THE OWED FRONT ITSELF FIRST, in FIFO order, inside its own
 * budget (server_world_populate_owed honours the caller's throttle, light
 * pins and the storage stop), then goes on -- so nobody waits on the map's
 * admission and no live obligation is ever skipped or dropped. Only when
 * the front cannot run right now (budget spent, light-pinned) does the
 * caller's origin defer, exactly like a budget deferral, and come back. A
 * dead obligation (a quadrant chunk gone) is abandoned by owed_front. The
 * Overworld reseeds its Random per chunk (order-independent, the G9 item-4
 * rule), so it is not held. Re-entrancy: the front's own population reaches
 * this hook with front == origin and runs; depth one. */
static bool map_fill_gen_order_hold(const struct server_world* cw, int32_t px,
									int32_t pz) {
	struct server_world* w = (struct server_world*)cw;
	struct map_gen_world* g = gen_world(w);
	if(!g || !g->owed_count || w->dimension != WORLD_DIM_NETHER)
		return false;
	bool counted = false;
	for(unsigned guard = 0; guard < MAP_FILL_GEN_OWED_CAP; guard++) {
		int front = owed_front(g, w);
		if(front < 0)
			return false;
		const struct map_gen_owed* o = &g->owed[front];
		if(o->x == px && o->z == pz)
			return false;
		if(!counted) {
			s_fill->gen_stats.order_holds++;
			counted = true;
		}
		if(!server_world_populate_owed(w, o->x, o->z))
			return true; /* cannot run now: the caller's origin waits its turn */
		s_fill->gen_stats.order_runs++;
		s_fill->gen_stats.owed_done++;
		owed_pop(g);
		g->owed_front_age = 0;
	}
	return true;
}
/* The head's own worker verdict, without side effects (map_fill_ready would
 * submit the sweep's kind of query). */
static enum map_fill_entry_state head_state(const struct server_world* w,
											const struct map_gen_req* r) {
	const struct map_fill_entry* e = &s_fill->entry[slot_for(r->lane, r->x, r->z)];
	return matches(e, w, r->x, r->z) ? e->state : MF_EMPTY;
}
static bool retiring_record(const struct server_world* w, int32_t x, int32_t z) {
	for(size_t k = 0; k < SERVER_WORLD_RETIRING_MAX; k++)
		if(w->retiring[k].active && w->retiring[k].id == S_CHUNK_ID(x, z))
			return true;
	return false;
}
static void dispatched(struct map_gen_world* g, bool* attempted) {
	g->last_dispatch_tick = g->ticks;
	g->stall_ticks = 0;
	s_fill->gen_stats.attempts++;
	if(attempted)
		*attempted = true;
}
bool map_fill_gen_service(struct server_world* w,
						  const struct map_fill_gen_admission* adm,
						  bool* attempted) {
	if(attempted)
		*attempted = false;
	struct map_gen_world* g = gen_world(w);
	if(!g || !adm)
		return false;
	g->ticks++;
	/* Walking wins: with the transfer budget tight, unsettled pins go first
	 * (two per update); a cap-shaped refusal that lasted 10 s does the same
	 * so a pin set can never deadlock its own completion. */
	unsigned force = 0;
	if(adm->budget_cap && adm->budget_occupied + MAP_GEN_WALK_RESERVE > adm->budget_cap)
		force = MAP_GEN_RELEASE_PER_TICK;
	if(g->stall_ticks >= MAP_GEN_STALL_TICKS && (g->count || g->owed_count)) {
		force = MAP_GEN_RELEASE_PER_TICK;
		g->stall_ticks = 0;
		s_fill->gen_stats.stalls++;
	}
	uint32_t scan_ms = g->pin_count ? pins_release(g, w, force) : 0;
	const unsigned dim = w->dimension == WORLD_DIM_NETHER ? 1u : 0u;
	/* ---- owed populations first, in order (Sol r1 B6) ---- */
	if(owed_front(g, w) >= 0) {
		struct map_gen_owed* o = &g->owed[g->owed_head];
		/* r3c (Astra B4): a live obligation is NEVER dropped for pressure:
		 * a SLACK / BLOCKED / PREV / owed-ticks refusal leaves the front
		 * where it is; its age is reported (owed_hold_max) and walking runs
		 * it first itself when it needs a population (the order hook). */
		if(++g->owed_front_age > s_fill->gen_stats.owed_hold_max)
			s_fill->gen_stats.owed_hold_max = g->owed_front_age;
		if(!admit_common(g, adm))
			return false;
		if(!light_clear(w, o->x, o->z)) {
			idle(g, MFG_IDLE_LIGHT);
			return false;
		}
		/* no walking-ownership check here: the owed FIFO owns the order and
		 * walking runs the front first itself (the order hook), so both
		 * cannot wait for each other */
		static const unsigned owed_parts[1] = {1};
		const unsigned owed_prediction = scan_ms + part_ms(g, 1, adm->deadline_ms, dim);
		if(!slack_ok(g, adm, owed_prediction, owed_parts, 1, 0, 2u))
			return false;
		mapob_admit(w, g, adm, o->x, o->z, 1, 1,
			owed_prediction, 0, scan_ms, 2);
#if CW_MAPSTAGE_DIAG
		ms_unit_arm(w, o->x, o->z, 2, adm->deadline_ms); /* before begin: outside the unit */
#endif
		ptime_t begin = time_get();
		dispatched(g, attempted);
		region_archive_map_attempt(true);
		bool ran = server_world_populate_owed(w, o->x, o->z);
		region_archive_map_attempt(false);
		region_archive_map_attempt_waits(&s_fill->gen_stats.io_waits, &s_fill->gen_stats.io_wait_max_us);
#if CW_MAPSTAGE_DIAG
		const ptime_t end = time_get();
		uint64_t us = time_diff_us(begin, end);
#else
		uint64_t us = time_diff_us(begin, time_get());
#endif
		uint32_t ms = (uint32_t)((us + 999u) / 1000u);
		s_fill->gen_stats.unit_last_us = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
#if CW_MAPSTAGE_DIAG
		ms_unit_done(begin, end, s_fill->gen_stats.unit_last_us);
#endif
		if(s_fill->gen_stats.unit_last_us > s_fill->gen_stats.unit_max_us)
			s_fill->gen_stats.unit_max_us = s_fill->gen_stats.unit_last_us;
		if(s_fill->gen_stats.unit_last_us > s_fill->gen_stats.unit_max_owed_us)
			s_fill->gen_stats.unit_max_owed_us = s_fill->gen_stats.unit_last_us;
		adm_measured(s_fill->gen_stats.unit_last_us);
		cap_measured(g, s_fill->gen_stats.unit_last_us);
		mapob_measured(w, ran);
		if(ran) {
			part_note(g, 1, ms);
			s_fill->gen_stats.owed_done++;
			owed_pop(g);
			g->owed_front_age = 0;
			return true;
		}
		idle(g, MFG_IDLE_FAILED); /* deferred again: same place, next update */
		return false;
	}
	/* ---- insertions: drop retired-generation and resident heads ---- */
	while(g->count) {
		const struct map_gen_req* r = &g->queue[g->head];
		if(r->generation != w->generation
		   || !in_any_live_window(g, r->x, r->z)) {
			/* a retired world, or a request the hold no longer samples (the
			 * window moved, or the map was put away): never serviced */
			queue_pop(g);
			s_fill->gen_stats.dropped++;
		} else if(dict_server_chunks_get(w->chunks, S_CHUNK_ID(r->x, r->z))) {
			/* ChunkProvider.provideChunk: resident (walking got there),
			 * untouched; a record kept for it is no longer needed */
			if(g->record && g->record_x == r->x && g->record_z == r->z)
				map_fill_gen_drop_record(g);
			queue_pop(g);
		} else
			break;
	}
	if(!g->count) {
		idle(g, MFG_IDLE_EMPTY);
		return false;
	}
	struct map_gen_req* r = &g->queue[g->head];
	if(r->failures && (int32_t)(g->ticks - r->retry_tick) < 0) {
		idle(g, MFG_IDLE_FAILED);
		return false;
	}
	if(!admit_common(g, adm) || !admit_insertion(g, adm))
		return false;
	/* ONE owner per neighbourhood: walking's pending 3x3 is never touched
	 * (its retry owns that quadrant's state until it finishes). */
	if(owned_by_walking(w, r->x, r->z)) {
		idle(g, MFG_IDLE_OWNED);
		return false;
	}
	/* The whole insertion must meet the light rules Beta's own call would:
	 * a Nether light hold or a light-pinned quadrant chunk would make the
	 * provider skip a population Beta runs now, so wait instead. */
	if(!light_clear(w, r->x, r->z)) {
		idle(g, MFG_IDLE_LIGHT);
		return false;
	}
	/* The head's own fresh verdict (map_fill_gen_head_verdict): ABSENT ->
	 * generate with the loader's probe skipped; READY -> install the
	 * worker's record from memory; otherwise wait. No SD read on the tick
	 * except the counted fallbacks (sync_loads). */
	const bool fresh = g->head_fresh && g->head_x == r->x && g->head_z == r->z
		&& g->head_generation == r->generation;
	const enum map_fill_entry_state st = fresh ? head_state(w, r) : MF_EMPTY;
	enum server_world_probe_hint hint = SERVER_WORLD_PROBE_DEFAULT;
	bool serve = false, sync_load = false, via_retiring = false;
	unsigned first_part = 0;
	if(retiring_record(w, r->x, r->z) && (st == MF_ABSENT || st == MF_READY)) {
		/* WII1: the chunk's own publication is still in flight (evicted +
		 * saved moments ago). Reading it through the handle would WAIT for
		 * that SD write on the tick (the b6 217 ms step); wait for it to
		 * settle off the tick instead and re-query the worker then.
		 * Opus CHANGE 1 (liveness): a DURABLE record is released HERE, on
		 * the tick and without a wait, instead of at the next batch seam a
		 * standing player may never reach; the verdict taken while the
		 * write was in flight is dropped and the worker re-reads the
		 * durable file next tick. */
		if(server_world_retiring_settle_nowait(w, r->x, r->z)
		   == SERVER_WORLD_RETIRING_SETTLE_RELEASED)
			s_fill->gen_stats.retiring_released++;
		else
			s_fill->gen_stats.retiring_waits++;
		g->head_fresh = false;
		idle(g, MFG_IDLE_PENDING);
		return false;
	} else if(st == MF_ABSENT) {
		hint = SERVER_WORLD_PROBE_ABSENT;
	} else if(st == MF_READY) {
		first_part = 2;
		hint = SERVER_WORLD_PROBE_EXISTS;
		if(g->record && g->record_x == r->x && g->record_z == r->z
		   && g->record_generation == r->generation)
			serve = true;
		else if(++g->record_misses >= MAP_GEN_RECORD_MISSES) {
			sync_load = true; /* the worker could not keep it: ordinary load */
			s_fill->gen_stats.record_misses++;
		} else {
			g->head_fresh = false; /* re-query, keeping the record */
			s_fill->gen_stats.record_misses++;
			idle(g, MFG_IDLE_PENDING);
			return false;
		}
	} else if(st == MF_ERROR) {
		if(++g->head_errors >= MAP_GEN_VERDICT_ERRORS) {
			sync_load = true; /* a corrupt region: the loader's own recovery */
			s_fill->gen_stats.verdict_errors++;
		} else {
			g->head_fresh = false;
			idle(g, MFG_IDLE_PENDING);
			return false;
		}
	} else {
		idle(g, MFG_IDLE_PENDING);
		return false;
	}
	if(sync_load) {
		hint = SERVER_WORLD_PROBE_DEFAULT;
		serve = false;
	}
	unsigned pops = predicted_populations(w, r->x, r->z);
	unsigned predicted = scan_ms + part_ms(g, first_part, adm->deadline_ms, dim)
		+ pops * part_ms(g, 1, adm->deadline_ms, dim);
	unsigned floor = whole_ms(g, first_part, pops);
	if(predicted < scan_ms + floor)
		predicted = scan_ms + floor;
	s_fill->gen_stats.pred_terrain_ms = part_ms(g, 0, adm->deadline_ms, dim);
	s_fill->gen_stats.pred_pop_ms = part_ms(g, 1, adm->deadline_ms, dim);
	s_fill->gen_stats.pred_install_ms = part_ms(g, 2, adm->deadline_ms, dim);
	const unsigned parts[2] = {first_part, 1};
	if(!slack_ok(g, adm, predicted, parts, pops ? 2u : 1u, pops,
				 first_part == 2 ? 1u : 0u))
		return false;
	/* Transfer budget keys for the 3x3 before any RNG moves (Opus r1 B3). */
	if(!server_transfer_column_preflight(w, r->x, r->z)) {
		idle(g, MFG_IDLE_BUDGET);
		return false;
	}
	const int32_t x = r->x, z = r->z;
	const unsigned lane = r->lane;
	mapob_admit(w, g, adm, x, z, first_part, pops, predicted, floor,
		scan_ms, sync_load ? 3u : first_part == 2 ? 1u : 0u);
#if CW_MAPSTAGE_DIAG
	ms_unit_arm(w, x, z, sync_load ? 3u : first_part == 2 ? 1u : 0u, adm->deadline_ms); /* before begin */
#endif
	ptime_t begin = time_get();
	dispatched(g, attempted);
	if(serve)
		region_archive_serve_record(g->record_hash, x, z, g->record, g->record_n);
	uint32_t fopen_before = 0, fopen_after = 0;
	region_archive_io_stats(&fopen_before, NULL, NULL);
	region_archive_map_attempt(true);
	struct server_chunk* sc = NULL;
	bool ok = server_world_load_chunk_hinted(w, x, z, &sc, hint) && sc;
	region_archive_map_attempt(false);
	region_archive_map_attempt_waits(&s_fill->gen_stats.io_waits, &s_fill->gen_stats.io_wait_max_us);
	region_archive_io_stats(&fopen_after, NULL, NULL);
	s_fill->gen_stats.sync_opens += fopen_after - fopen_before;
	if(serve)
		region_archive_serve_record_clear();
	server_transfer_column_preflight_finish(w);
#if CW_MAPSTAGE_DIAG
	const ptime_t end = time_get();
	uint64_t us = time_diff_us(begin, end);
#else
	uint64_t us = time_diff_us(begin, time_get());
#endif
	uint32_t ms = (uint32_t)((us + 999u) / 1000u);
	/* the 100 ms witness covers EVERY attempt, refused ones included */
	s_fill->gen_stats.unit_last_us = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
#if CW_MAPSTAGE_DIAG
	ms_unit_done(begin, end, s_fill->gen_stats.unit_last_us);
#endif
	if(s_fill->gen_stats.unit_last_us > s_fill->gen_stats.unit_max_us)
		s_fill->gen_stats.unit_max_us = s_fill->gen_stats.unit_last_us;
	{
		uint32_t* kind_max = serve ? &s_fill->gen_stats.unit_max_saved_us : &s_fill->gen_stats.unit_max_fresh_us;
		if(s_fill->gen_stats.unit_last_us > *kind_max)
			*kind_max = s_fill->gen_stats.unit_last_us;
	}
	adm_measured(s_fill->gen_stats.unit_last_us);
	cap_measured(g, s_fill->gen_stats.unit_last_us);
	mapob_measured(w, ok);
	r = &g->queue[g->head]; /* unchanged: nothing pops inside a load */
	if(!ok) {
		/* The provider refused (storage stop, rz fault, transfer barrier,
		 * allocation): the head KEEPS its place (strict FIFO) and is retried
		 * after a short back-off; a long stall is visible in `failed`. The
		 * retained record stays for the retry. */
		s_fill->gen_stats.failed++;
		if(r->failures < 255)
			r->failures++;
		r->retry_tick = g->ticks + MAP_GEN_FAIL_RETRY;
		idle(g, MFG_IDLE_FAILED);
		return false;
	}
	/* Attribute the measured whole dispatch to its parts. */
	whole_note(g, first_part, pops, ms);
	if(pops == 0)
		part_note(g, first_part, ms);
	else {
		unsigned first = part_ms(g, first_part, adm->deadline_ms, dim);
		part_note(g, 1, ms > first ? (ms - first + pops - 1) / pops : 1u);
	}
	s_fill->gen_stats.units++;
	if(sync_load)
		s_fill->gen_stats.sync_loads++;
	else if(via_retiring) {
		s_fill->gen_stats.saved++;
		s_fill->gen_stats.retiring_installs++;
	} else if(serve)
		s_fill->gen_stats.saved++;
	else
		s_fill->gen_stats.fresh++;
	if(serve)
		map_fill_gen_drop_record(g);
	g->head_fresh = false; /* the next head gets its own verdict */
	g->head_errors = 0;
	g->record_misses = 0;
	g->slack_streak = 0;
	queue_pop(g);
	if(!pin_add(g, w, x, z, lane))
		s_fill->gen_stats.pin_drops++; /* at the hard cap: evictable at once */
	owed_scan(g, w, x, z);
	return true;
}
void map_fill_gen_note_overbudget(uint32_t update_us) {
	if(!s_fill)
		return;
	struct map_fill_gen_stats* st = &s_fill->gen_stats;
	st->overbudget++;
 /* The legacy counter/worst tuple above/below is deliberately unchanged. */
 if(hw_telemetry_active() && s_mapob_pending && update_us > s_mapob_admission.deadline_us) {
  s_mapob_pending = false;
  if(s_mapob_count == 4u) s_mapob_skipped++;
  else {
   struct map_overbudget* row = &s_mapob_ring[(s_mapob_head + s_mapob_count) % 4u];
   *row = s_mapob_admission;
   row->update_us = update_us;
   row->detect_sequence = hw_mapob_sequence();
   hw_mapob_close(row); /* the admitted update's own end, if seen */
   s_mapob_count++;
  }
 }
	if(update_us >= st->ob_update_us) { /* keep the worst one's admission */
		st->ob_update_us = update_us;
		st->ob_elapsed_us = st->adm_elapsed_us;
		st->ob_pred_us = st->adm_pred_us;
		st->ob_actual_us = st->adm_actual_us;
	}
}
void map_fill_gen_get_stats(struct map_fill_gen_stats* out) {
	if(!out)
		return;
	*out = s_fill ? s_fill->gen_stats : (struct map_fill_gen_stats) {0};
}
