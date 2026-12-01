/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_menus_perf_5m phase driver -- see split_menus_perf_script.h.
 * Test-profile builds only (the Makefile and CMake leave this file out of a
 * CW_TEST_PROFILES=0 build). */

#include "split_menus_perf_script.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../platform/input.h"

#if CW_TEST_PROFILES

/* One measured hold. Sums are 32-bit: 12 s of frames cannot overflow them
 * (a 3 s stall is 3,000,000 us; 4.29e9 is 1,400 of those). */
struct smp_window {
	uint32_t frames;
	uint32_t sum_frame, sum_gpu, sum_vsync, sum_draw, sum_render, sum_screen;
	uint32_t max_frame, max_gpu, max_vsync, max_draw;
	uint32_t sum_calls, min_calls, max_calls;
	uint32_t sum_quads, min_quads, max_quads;
	uint32_t sum_dl, sum_srv_rt, sum_srv_wt;
	uint32_t mem_before, mem_after;
	uint32_t accepts0[2];
	uint16_t items[2];
	uint16_t presses, clicks;
	uint32_t hold_ms;
	uint16_t hist[SMP_HIST_BINS];
};

static struct {
	bool armed, creative, done, has_pending, created, fixture_marked;
	struct smp_hooks hooks;
	char run_id[64];
	char status[64];
	char pending[1700];
	uint32_t pending_since; /* D.now when the pending row was first refused */
	uint32_t seq;
	uint32_t t0, step_start, now;
	bool have_t0;
	enum smp_step step;
	enum smp_mode mode;
	enum smp_menu menu;
	uint32_t step_frames; /* frames spent in the current step */
	uint32_t sends;		  /* opens / closes / scans / presses sent in it */
	uint32_t last_send;	  /* ms into the step of the last of them */
	uint32_t last_press_ms; /* D.now of the robot's last button press */
	bool pressed;
	uint32_t join_seen_ms; /* first frame the split was observed, +1 */
	/* A menu that was up in a pane when the split appeared, before the
	 * robot opened anything there (enum smp_open; NONE = the expected case).
	 * Reported in split_ready, then closed like a player would. */
	uint8_t stale_pane[2];
	/* the fixture cells: chest, large chest (lower x half), furnace,
	 * dispenser */
	int fx[SMP_MENU_COUNT][3];
	bool found[SMP_MENU_COUNT];
	unsigned press_index;
	bool triple_done;
	uint8_t last_press; /* FULL half: the press the global seam answers */
	bool own_frames, suppress;
	struct smp_window w;
} D;

static const char* const MENU_NAMES[SMP_MENU_COUNT] = {
	"ingame", "bag", "chest", "large_chest", "furnace", "dispenser"};
static const char* const MODE_NAMES[SMP_MODE_COUNT] = {"full", "split"};
static const char* const OPEN_NAMES[SMP_OPEN_COUNT] = {
	"none", "inventory", "creative", "chest", "large_chest", "furnace",
	"dispenser", "other"};
static const char* const STEP_NAMES[] = {
	"title", "load", "fixture", "kit", "join", "open", "settle", "hold",
	"close", "done", "fail"};


const char* smp_menu_name(unsigned menu) {
	return menu < SMP_MENU_COUNT ? MENU_NAMES[menu] : "?";
}
const char* smp_mode_name(unsigned mode) {
	return mode < SMP_MODE_COUNT ? MODE_NAMES[mode] : "?";
}
const char* smp_open_name(unsigned open) {
	return open < SMP_OPEN_COUNT ? OPEN_NAMES[open] : "?";
}
const char* smp_step_name(unsigned step) {
	return step < sizeof STEP_NAMES / sizeof *STEP_NAMES ? STEP_NAMES[step]
														 : "?";
}

enum smp_open smp_expected_open(enum smp_menu menu, bool creative) {
	switch(menu) {
		case SMP_MENU_BAG:
			return creative ? SMP_OPEN_CREATIVE : SMP_OPEN_INVENTORY;
		case SMP_MENU_CHEST: return SMP_OPEN_CHEST;
		case SMP_MENU_LARGE: return SMP_OPEN_LARGE;
		case SMP_MENU_FURNACE: return SMP_OPEN_FURNACE;
		case SMP_MENU_DISPENSER: return SMP_OPEN_DISPENSER;
		default: return SMP_OPEN_NONE;
	}
}

/* The hold's presses. One click triple first -- pick at the highlighted
 * slot, swap with its right neighbour, put back at the first -- which leaves
 * the cursor empty whatever the two slots held; then highlight moves only. */
static const uint8_t TRIPLE[] = {
	SMP_BTN_RIGHT, SMP_BTN_DOWN, SMP_BTN_CLICK, SMP_BTN_RIGHT, SMP_BTN_CLICK,
	SMP_BTN_LEFT,  SMP_BTN_CLICK};
static const uint8_t ROAM[] = {SMP_BTN_DOWN, SMP_BTN_RIGHT, SMP_BTN_UP,
								SMP_BTN_LEFT};
#define TRIPLE_N (sizeof TRIPLE / sizeof *TRIPLE)
#define ROAM_N (sizeof ROAM / sizeof *ROAM)

void split_menus_perf_test_reset(void) {
	memset(&D, 0, sizeof D);
}

void split_menus_perf_arm(const struct smp_hooks* hooks, const char* run_id,
						  bool creative) {
	memset(&D, 0, sizeof D);
	if(!hooks || !hooks->emit || !hooks->rpc_open || !hooks->block_at
	   || !hooks->create_world)
		return;
	D.hooks = *hooks;
	snprintf(D.run_id, sizeof D.run_id, "%s", run_id ? run_id : "");
	D.creative = creative;
	D.step = SMP_STEP_TITLE;
	D.mode = SMP_MODE_FULL;
	D.menu = SMP_MENU_INGAME;
	D.suppress = true;
	D.armed = true;
}

bool split_menus_perf_armed(void) {
	return D.armed;
}

enum smp_step split_menus_perf_step(void) {
	return D.step;
}

const char* split_menus_perf_status(void) {
	return D.armed && D.done && !D.has_pending ? D.status : NULL;
}

int split_menus_perf_button(uint8_t press) {
	switch(press) {
		case SMP_BTN_OPEN: return IB_OPEN_INVENTORY;
		case SMP_BTN_CLOSE: return IB_INVENTORY;
		case SMP_BTN_UP: return IB_GUI_UP;
		case SMP_BTN_DOWN: return IB_GUI_DOWN;
		case SMP_BTN_LEFT: return IB_GUI_LEFT;
		case SMP_BTN_RIGHT: return IB_GUI_RIGHT;
		case SMP_BTN_CLICK: return IB_GUI_CLICK;
		default: return -1;
	}
}

bool split_menus_perf_force_button(int button, bool* out) {
	if(!D.armed || D.done || D.own_frames || D.last_press == SMP_BTN_NONE
	   || !out || split_menus_perf_button(D.last_press) != button)
		return false;
	*out = true;
	return true;
}

bool split_menus_perf_pointer_script(float* x, float* y, float* angle,
									 bool* available) {
	if(!D.armed || D.done || !available)
		return false;
	if(x) *x = 0;
	if(y) *y = 0;
	if(angle) *angle = 0;
	*available = false;
	return true;
}

/* ---- rows ---------------------------------------------------------------- */

static bool smp_emit(const char* line) {
	if(D.hooks.emit(line))
		return true;
	snprintf(D.pending, sizeof D.pending, "%s", line);
	D.has_pending = true;
	D.pending_since = D.now;
	return false;
}

static size_t smp_head(char* line, size_t cap, const char* marker) {
	int n = snprintf(line, cap,
		"{\"event\":\"split_menus_perf\",\"schema\":1,\"run_id\":\"%s\","
		"\"seq\":%u,\"marker\":\"%s\",\"ms\":%u,\"mode\":\"%s\","
		"\"menu\":\"%s\"",
		D.run_id, (unsigned)++D.seq, marker, (unsigned)(D.now - D.t0),
		smp_mode_name(D.mode), smp_menu_name(D.menu));
	return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}

static void smp_tail(char* line, size_t cap, size_t off, const char* fmt, ...)
	__attribute__((format(printf, 4, 5)));
static void smp_tail(char* line, size_t cap, size_t off, const char* fmt,
					 ...) {
	va_list ap;
	va_start(ap, fmt);
	if(off < cap)
		vsnprintf(line + off, cap - off, fmt, ap);
	va_end(ap);
	(void)smp_emit(line);
}

static void smp_enter(enum smp_step step) {
	D.step = step;
	D.step_start = D.now;
	D.step_frames = 0;
	D.sends = 0;
}

static void smp_fail(const struct smp_ctx* ctx, const char* reason) {
	char line[512];
	snprintf(D.status, sizeof D.status, "%s", reason);
	size_t off = smp_head(line, sizeof line, "fail");
	enum smp_step at = D.step;
	D.step = SMP_STEP_FAIL;
	D.done = true;
	D.last_press = SMP_BTN_NONE;
	smp_tail(line, sizeof line, off,
		",\"reason\":\"%s\",\"step\":\"%s\",\"views\":%u,"
		"\"open\":[\"%s\",\"%s\"],\"items\":[%u,%u],"
		"\"window\":[%d,%d],\"host_mode\":[%u,%u],\"screen\":%u}",
		reason, smp_step_name(at), ctx->view_count,
		smp_open_name(ctx->open[0]), smp_open_name(ctx->open[1]),
		(unsigned)ctx->items[0], (unsigned)ctx->items[1],
		(int)ctx->diag_window[0], (int)ctx->diag_window[1],
		(unsigned)ctx->diag_host_mode[0], (unsigned)ctx->diag_host_mode[1],
		(unsigned)ctx->diag_screen);
}

static unsigned smp_players(void) {
	return D.mode == SMP_MODE_SPLIT ? 2u : 1u;
}

/* Every player of this mode shows `want`, and the view count is the mode's. */
static bool smp_all(const struct smp_ctx* ctx, enum smp_open want) {
	if(ctx->view_count != smp_players())
		return false;
	for(unsigned p = 0; p < smp_players(); p++)
		if(ctx->open[p] != want)
			return false;
	return true;
}

/* ---- the fixture: found by block id around the host ---------------------- */

static bool smp_id(const struct smp_ctx* ctx, int dx, int dy, int dz,
				   uint32_t* id) {
	return D.hooks.block_at(ctx->hx + dx, ctx->hy + dy, ctx->hz + dz, id);
}

static bool smp_is_chest(const struct smp_ctx* ctx, int dx, int dy, int dz) {
	uint32_t id = 0;
	return smp_id(ctx, dx, dy, dz, &id) && id == SMP_ID_CHEST;
}

static bool smp_find_fixture(const struct smp_ctx* ctx) {
	bool found[SMP_MENU_COUNT] = {false};
	int at[SMP_MENU_COUNT][3];
	memset(at, 0, sizeof at);
	for(int dy = -3; dy <= 1; dy++)
		for(int dz = -1; dz <= 6; dz++)
			for(int dx = -7; dx <= 7; dx++) {
				uint32_t id = 0;
				if(!smp_id(ctx, dx, dy, dz, &id))
					continue;
				int menu = -1;
				if(id == SMP_ID_FURNACE || id == SMP_ID_FURNACE_LIT)
					menu = SMP_MENU_FURNACE;
				else if(id == SMP_ID_DISPENSER)
					menu = SMP_MENU_DISPENSER;
				else if(id == SMP_ID_CHEST) {
					bool pair = smp_is_chest(ctx, dx + 1, dy, dz)
						|| smp_is_chest(ctx, dx - 1, dy, dz)
						|| smp_is_chest(ctx, dx, dy, dz + 1)
						|| smp_is_chest(ctx, dx, dy, dz - 1);
					menu = pair ? SMP_MENU_LARGE : SMP_MENU_CHEST;
				}
				if(menu < 0 || found[menu])
					continue; /* first hit = the lower-x half of a pair */
				found[menu] = true;
				at[menu][0] = ctx->hx + dx;
				at[menu][1] = ctx->hy + dy;
				at[menu][2] = ctx->hz + dz;
			}
	if(!found[SMP_MENU_CHEST] || !found[SMP_MENU_LARGE]
	   || !found[SMP_MENU_FURNACE] || !found[SMP_MENU_DISPENSER])
		return false;
	memcpy(D.fx, at, sizeof D.fx);
	memcpy(D.found, found, sizeof D.found);
	return true;
}

/* ---- the measured window -------------------------------------------------- */

static void smp_window_begin(const struct smp_ctx* ctx) {
	memset(&D.w, 0, sizeof D.w);
	D.w.min_calls = D.w.min_quads = UINT32_MAX;
	D.w.mem_before = D.hooks.mem1_free ? D.hooks.mem1_free() : 0;
	for(unsigned p = 0; p < 2; p++)
		D.w.accepts0[p] = ctx->accepts[p];
	D.press_index = 0;
	D.triple_done = D.menu == SMP_MENU_INGAME;
}

static void smp_window_sample(const struct smp_sample* s) {
	struct smp_window* w = &D.w;
	w->frames++;
	w->sum_frame += s->frame_us;
	w->sum_gpu += s->gpu_us;
	w->sum_vsync += s->vsync_us;
	w->sum_draw += s->draw_us;
	w->sum_render += s->render_us;
	w->sum_screen += s->screen_us;
	w->sum_calls += s->calls;
	w->sum_quads += s->quads;
	w->sum_dl += s->dlcalls;
	w->sum_srv_rt += s->srv_rt_us;
	w->sum_srv_wt += s->srv_wt_us;
	if(s->frame_us > w->max_frame) w->max_frame = s->frame_us;
	if(s->gpu_us > w->max_gpu) w->max_gpu = s->gpu_us;
	if(s->vsync_us > w->max_vsync) w->max_vsync = s->vsync_us;
	if(s->draw_us > w->max_draw) w->max_draw = s->draw_us;
	if(s->calls < w->min_calls) w->min_calls = s->calls;
	if(s->calls > w->max_calls) w->max_calls = s->calls;
	if(s->quads < w->min_quads) w->min_quads = s->quads;
	if(s->quads > w->max_quads) w->max_quads = s->quads;
	uint32_t bin = s->frame_us / SMP_HIST_BIN_US;
	if(bin >= SMP_HIST_BINS) bin = SMP_HIST_BINS - 1;
	if(w->hist[bin] < UINT16_MAX) w->hist[bin]++;
}

/* The upper edge (us) of the bin that holds the `pct`-th percentile frame:
 * "pct percent of the frames took at most this". The overflow bin answers
 * the exact maximum. */
static uint32_t smp_percentile(const struct smp_window* w, unsigned pct) {
	if(!w->frames)
		return 0;
	uint32_t need = (w->frames * pct + 99u) / 100u, seen = 0;
	if(need < 1) need = 1;
	for(uint32_t b = 0; b < SMP_HIST_BINS; b++) {
		seen += w->hist[b];
		if(seen >= need)
			return b == SMP_HIST_BINS - 1 ? w->max_frame
										  : (b + 1) * SMP_HIST_BIN_US;
	}
	return w->max_frame;
}

static void smp_window_row(const struct smp_ctx* ctx) {
	struct smp_window* w = &D.w;
	/* 64 entries of at most "[200,65535]," (12 chars) + NUL: the entry cap
	 * (SMP_HIST_ROW_MAX), never the buffer, is what truncates the row. */
	char line[1700], hist[SMP_HIST_ROW_MAX * 12u + 8u];
	/* The menu's contents as held: at the open marker a container's slots
	 * may still be arriving. */
	w->items[0] = ctx->items[0];
	w->items[1] = ctx->items[1];
	uint32_t n = w->frames ? w->frames : 1;
	uint32_t wait = w->sum_gpu + w->sum_vsync;
	uint32_t cpu = w->sum_frame > wait ? w->sum_frame - wait : 0;
	size_t h = 0;
	unsigned rows = 0, more = 0;
	hist[0] = 0;
	for(uint32_t b = 0; b < SMP_HIST_BINS; b++) {
		if(!w->hist[b])
			continue;
		if(rows >= SMP_HIST_ROW_MAX) {
			more += w->hist[b];
			continue;
		}
		int k = snprintf(hist + h, sizeof hist - h, "%s[%u,%u]",
						 rows ? "," : "", (unsigned)b, (unsigned)w->hist[b]);
		if(k < 0 || (size_t)k >= sizeof hist - h) {
			more += w->hist[b];
			continue;
		}
		h += (size_t)k;
		rows++;
	}
	size_t off = smp_head(line, sizeof line, "window");
	smp_tail(line, sizeof line, off,
		",\"views\":%u,\"open\":[\"%s\",\"%s\"],\"frames\":%u,"
		"\"hold_ms\":%u,\"frame_us\":[%u,%u,%u,%u],"
		"\"gpu_us\":[%u,%u],\"vsync_us\":[%u,%u],\"cpu_us\":%u,"
		"\"draw_us\":[%u,%u],\"render_us\":%u,\"screen_us\":%u,"
		"\"calls\":[%u,%u,%u],\"quads\":[%u,%u,%u],\"dlcalls\":%u,"
		"\"srv_us\":[%u,%u],\"mem1\":[%u,%u],\"items\":[%u,%u],\"accepts\":[%u,%u],"
		"\"presses\":%u,\"clicks\":%u,\"bin_us\":%u,\"hist\":[%s],"
		"\"hist_more\":%u}",
		ctx->view_count, smp_open_name(ctx->open[0]),
		smp_open_name(ctx->open[1]), (unsigned)w->frames,
		(unsigned)w->hold_ms, (unsigned)smp_percentile(w, 50),
		(unsigned)smp_percentile(w, 95), (unsigned)w->max_frame,
		(unsigned)(w->sum_frame / n), (unsigned)(w->sum_gpu / n),
		(unsigned)w->max_gpu, (unsigned)(w->sum_vsync / n),
		(unsigned)w->max_vsync, (unsigned)(cpu / n),
		(unsigned)(w->sum_draw / n), (unsigned)w->max_draw,
		(unsigned)(w->sum_render / n), (unsigned)(w->sum_screen / n),
		(unsigned)(w->frames ? w->min_calls : 0),
		(unsigned)(w->sum_calls / n), (unsigned)w->max_calls,
		(unsigned)(w->frames ? w->min_quads : 0),
		(unsigned)(w->sum_quads / n), (unsigned)w->max_quads,
		(unsigned)(w->sum_dl / n), (unsigned)(w->sum_srv_rt / n),
		(unsigned)(w->sum_srv_wt / n), (unsigned)w->mem_before,
		(unsigned)w->mem_after, (unsigned)w->items[0],
		(unsigned)w->items[1],
		(unsigned)(ctx->accepts[0] - w->accepts0[0]),
		(unsigned)(ctx->accepts[1] - w->accepts0[1]),
		(unsigned)w->presses, (unsigned)w->clicks,
		(unsigned)SMP_HIST_BIN_US, hist, more);
}

/* ---- the phase machine ----------------------------------------------------- */

/* True on the step's first frame, then whenever `period_ms` has passed since
 * the last send of the step: two sends are never closer than the period,
 * even right after one long frame. */
static bool smp_due(uint32_t in_step, uint32_t period_ms) {
	/* ... and never closer than one press period to the robot's last press
	 * in ANY step (a hold's last move, then the Close). */
	if(D.pressed && D.now - D.last_press_ms < SMP_PRESS_MS)
		return false;
	if(D.sends && in_step - D.last_send < period_ms)
		return false;
	D.sends++;
	D.last_send = in_step;
	return true;
}

static void smp_press_all(struct smp_out* out, uint8_t press) {
	for(unsigned p = 0; p < smp_players(); p++)
		out->press[p] = press;
}

static void smp_next_menu(void) {
	if(D.menu + 1 < SMP_MENU_COUNT) {
		D.menu = (enum smp_menu)(D.menu + 1);
		smp_enter(SMP_STEP_OPEN);
		return;
	}
	if(D.mode == SMP_MODE_FULL) {
		D.mode = SMP_MODE_SPLIT;
		D.menu = SMP_MENU_INGAME;
		D.suppress = false;
		D.own_frames = true;
		D.join_seen_ms = 0;
		smp_enter(SMP_STEP_JOIN);
		return;
	}
	char line[256];
	size_t off = smp_head(line, sizeof line, "done");
	snprintf(D.status, sizeof D.status, "ok");
	D.step = SMP_STEP_DONE;
	D.done = true;
	smp_tail(line, sizeof line, off, ",\"windows\":%u}",
			 (unsigned)(SMP_MODE_COUNT * SMP_MENU_COUNT));
}

static void smp_step_run(const struct smp_ctx* ctx, struct smp_out* out) {
	const uint32_t in_step = D.now - D.step_start;
	const enum smp_open want = smp_expected_open(D.menu, D.creative);
	char line[512];
	switch(D.step) {
		case SMP_STEP_TITLE:
			if(ctx->title_ready && !ctx->world_loaded && !D.created) {
				D.created = true;
				if(!D.hooks.create_world(D.creative)) {
					smp_fail(ctx, "world_create_refused");
					return;
				}
				smp_enter(SMP_STEP_LOAD);
				return;
			}
			if(in_step >= SMP_TITLE_MS)
				smp_fail(ctx, "title_timeout");
			return;
		case SMP_STEP_LOAD:
			if(ctx->world_loaded && ctx->host_pos_valid
			   && ctx->open[0] == SMP_OPEN_NONE) {
				if(ctx->creative != D.creative) {
					smp_fail(ctx, "creative_mismatch");
					return;
				}
				smp_enter(SMP_STEP_FIXTURE);
				return;
			}
			if(in_step >= SMP_LOAD_MS)
				smp_fail(ctx, "load_timeout");
			return;
		case SMP_STEP_FIXTURE:
			if(!ctx->world_loaded) {
				smp_fail(ctx, "world_lost");
				return;
			}
			if(smp_due(in_step, SMP_SCAN_MS) && smp_find_fixture(ctx)) {
				smp_enter(SMP_STEP_KIT);
				return;
			}
			if(in_step >= SMP_FIXTURE_MS)
				smp_fail(ctx, "fixture_not_found");
			return;
		case SMP_STEP_KIT:
			/* The server fills the host's bag in the fixture's own tick; the
			 * client mirror is the proof. One run_begin row names the cells. */
			if(ctx->items[0] > 0) {
				size_t off = smp_head(line, sizeof line, "run_begin");
				smp_enter(SMP_STEP_OPEN);
				smp_tail(line, sizeof line, off,
					",\"creative\":%s,\"hold_ms\":%u,\"settle_ms\":%u,"
					"\"bin_us\":%u,\"host\":[%d,%d,%d],\"chest\":[%d,%d,%d],"
					"\"large_chest\":[%d,%d,%d],\"furnace\":[%d,%d,%d],"
					"\"dispenser\":[%d,%d,%d],\"items\":[%u,%u]}",
					D.creative ? "true" : "false", (unsigned)SMP_HOLD_MS,
					(unsigned)SMP_SETTLE_MS, (unsigned)SMP_HIST_BIN_US,
					ctx->hx, ctx->hy, ctx->hz, D.fx[SMP_MENU_CHEST][0],
					D.fx[SMP_MENU_CHEST][1], D.fx[SMP_MENU_CHEST][2],
					D.fx[SMP_MENU_LARGE][0], D.fx[SMP_MENU_LARGE][1],
					D.fx[SMP_MENU_LARGE][2], D.fx[SMP_MENU_FURNACE][0],
					D.fx[SMP_MENU_FURNACE][1], D.fx[SMP_MENU_FURNACE][2],
					D.fx[SMP_MENU_DISPENSER][0], D.fx[SMP_MENU_DISPENSER][1],
					D.fx[SMP_MENU_DISPENSER][2], (unsigned)ctx->items[0],
					(unsigned)ctx->items[1]);
				return;
			}
			if(in_step >= SMP_KIT_MS)
				smp_fail(ctx, "kit_missing_p0");
			return;
		case SMP_STEP_JOIN:
			/* A pane that shows a menu the robot did not open (first PC run:
			 * the container the host had closed full screen came back in its
			 * pane the moment the guest joined). It is RECORDED -- the
			 * split_ready row names it -- and then closed with the menu's own
			 * Close, so the split half still measures what it says. */
			if(ctx->view_count == 2 && ctx->guest_ready) {
				bool stale = false;
				for(unsigned p = 0; p < 2; p++) {
					if(ctx->open[p] == SMP_OPEN_NONE)
						continue;
					stale = true;
					/* "other" is the frame a window is still opening: keep
					 * looking until the menu itself is named */
					if(D.stale_pane[p] == SMP_OPEN_NONE
					   || D.stale_pane[p] == SMP_OPEN_OTHER)
						D.stale_pane[p] = ctx->open[p];
				}
				if(stale && smp_due(in_step, SMP_REPRESS_MS))
					for(unsigned p = 0; p < 2; p++)
						if(ctx->open[p] != SMP_OPEN_NONE)
							out->press[p] = SMP_BTN_CLOSE;
			}
			/* Two views, the guest in play with its bag filled, nothing
			 * open, and the layout given SMP_JOIN_DWELL_MS to settle. */
			if(ctx->view_count == 2 && ctx->guest_ready
			   && ctx->open[0] == SMP_OPEN_NONE
			   && ctx->open[1] == SMP_OPEN_NONE) {
				if(!D.join_seen_ms)
					D.join_seen_ms = in_step + 1u;
				if(ctx->items[1] > 0
				   && in_step + 1u - D.join_seen_ms >= SMP_JOIN_DWELL_MS) {
					size_t off = smp_head(line, sizeof line, "split_ready");
					uint32_t join_ms = D.join_seen_ms - 1u;
					smp_enter(SMP_STEP_OPEN);
					smp_tail(line, sizeof line, off,
						",\"join_ms\":%u,\"views\":%u,\"items\":[%u,%u],"
						"\"stale_pane\":[\"%s\",\"%s\"]}",
						(unsigned)join_ms, ctx->view_count,
						(unsigned)ctx->items[0], (unsigned)ctx->items[1],
						smp_open_name(D.stale_pane[0]),
						smp_open_name(D.stale_pane[1]));
					return;
				}
				if(in_step + 1u - D.join_seen_ms
				   >= SMP_JOIN_DWELL_MS + SMP_KIT_MS) {
					smp_fail(ctx, "kit_missing_p1");
					return;
				}
			} else {
				D.join_seen_ms = 0;
			}
			if(in_step >= SMP_JOIN_MS + SMP_JOIN_DWELL_MS + SMP_KIT_MS)
				smp_fail(ctx, "join_timeout");
			return;
		case SMP_STEP_OPEN:
			if(smp_all(ctx, want)) {
				size_t off = smp_head(line, sizeof line, "open");
				smp_window_begin(ctx);
				smp_enter(SMP_STEP_SETTLE);
				smp_tail(line, sizeof line, off,
					",\"views\":%u,\"open\":[\"%s\",\"%s\"],"
					"\"items\":[%u,%u]}",
					ctx->view_count, smp_open_name(ctx->open[0]),
					smp_open_name(ctx->open[1]), (unsigned)ctx->items[0],
					(unsigned)ctx->items[1]);
				return;
			}
			if(in_step >= SMP_OPEN_MS) {
				smp_fail(ctx, "open_timeout");
				return;
			}
			if(D.menu == SMP_MENU_INGAME || !smp_due(in_step, SMP_REPRESS_MS))
				return;
			for(unsigned p = 0; p < smp_players(); p++) {
				if(ctx->open[p] != SMP_OPEN_NONE)
					continue; /* open, opening, or something to wait out */
				if(D.menu == SMP_MENU_BAG)
					out->press[p] = SMP_BTN_OPEN;
				else
					(void)D.hooks.rpc_open(p, D.fx[D.menu][0],
										   D.fx[D.menu][1], D.fx[D.menu][2]);
			}
			return;
		case SMP_STEP_SETTLE:
			if(!smp_all(ctx, want)) {
				smp_fail(ctx, "closed_during_settle");
				return;
			}
			if(in_step >= SMP_SETTLE_MS)
				smp_enter(SMP_STEP_HOLD);
			return;
		case SMP_STEP_HOLD: {
			if(!smp_all(ctx, want)) {
				smp_fail(ctx, "closed_during_hold");
				return;
			}
			/* ctx->last is the frame that just ended: drawn in this state. */
			smp_window_sample(&ctx->last);
			bool time_up = in_step >= SMP_HOLD_MS;
			if(time_up && (D.triple_done
						   || in_step >= SMP_HOLD_MS + SMP_HOLD_GRACE_MS)) {
				D.w.hold_ms = in_step;
				D.w.mem_after = D.hooks.mem1_free ? D.hooks.mem1_free() : 0;
				smp_window_row(ctx);
				smp_enter(SMP_STEP_CLOSE);
				return;
			}
			if(D.menu == SMP_MENU_INGAME)
				return;
			/* The click triple always finishes; once the hold is up no new
			 * highlight move is started. */
			if(time_up && D.press_index >= TRIPLE_N)
				return;
			if(!smp_due(in_step, SMP_PRESS_MS))
				return;
			uint8_t press;
			if(D.press_index < TRIPLE_N) {
				press = TRIPLE[D.press_index];
			} else {
				press = ROAM[(D.press_index - TRIPLE_N) % ROAM_N];
			}
			D.press_index++;
			if(D.press_index >= TRIPLE_N)
				D.triple_done = true;
			D.w.presses++;
			if(press == SMP_BTN_CLICK)
				D.w.clicks++;
			smp_press_all(out, press);
			return;
		}
		case SMP_STEP_CLOSE:
			if(smp_all(ctx, SMP_OPEN_NONE)) {
				smp_next_menu();
				return;
			}
			if(in_step >= SMP_CLOSE_MS) {
				smp_fail(ctx, "close_timeout");
				return;
			}
			if(!smp_due(in_step, SMP_REPRESS_MS))
				return;
			for(unsigned p = 0; p < smp_players(); p++)
				if(ctx->open[p] != SMP_OPEN_NONE)
					out->press[p] = SMP_BTN_CLOSE;
			return;
		default: return;
	}
}

void split_menus_perf_frame(const struct smp_ctx* ctx, struct smp_out* out) {
	if(!out)
		return;
	memset(out, 0, sizeof *out);
	if(!D.armed || !ctx)
		return;
	if(!D.have_t0) {
		D.have_t0 = true;
		D.t0 = D.step_start = ctx->now_ms;
	}
	D.now = ctx->now_ms;
	D.last_press = SMP_BTN_NONE;
	out->suppress_autojoin = D.suppress;
	out->own_frames = D.own_frames;
	/* A refused row is offered again, byte for byte, and nothing advances
	 * until it is admitted: no marker is ever skipped or reordered. The
	 * retry is BOUNDED, and the total cap is judged on these frames too, so
	 * telemetry that never admits another row cannot hold the robot. */
	if(D.has_pending) {
		if(D.hooks.emit(D.pending)) {
			D.has_pending = false;
		} else if(D.done) {
			/* The run's last row (done / fail). Past its bound it is
			 * dropped and the status is reported; a run that could not
			 * deliver its `done` row is not "ok". */
			if(D.now - D.pending_since >= SMP_EMIT_RETRY_MS) {
				D.has_pending = false;
				if(!strcmp(D.status, "ok"))
					snprintf(D.status, sizeof D.status, "emit_refused");
			}
			return;
		} else {
			/* Mid-run. The fail row replaces the refused one and gets one
			 * bounded retry of its own (the branch above). */
			if(D.now - D.t0 >= SMP_TOTAL_MS)
				smp_fail(ctx, "total_timeout");
			else if(D.now - D.pending_since >= SMP_EMIT_RETRY_MS)
				smp_fail(ctx, "emit_refused");
			return;
		}
	}
	if(D.done)
		return;
	if(D.now - D.t0 >= SMP_TOTAL_MS) {
		smp_fail(ctx, "total_timeout");
		return;
	}
	D.step_frames++;
	smp_step_run(ctx, out);
	out->suppress_autojoin = D.suppress;
	out->own_frames = D.own_frames;
	if(D.done)
		out->press[0] = out->press[1] = SMP_BTN_NONE;
	if(out->press[0] != SMP_BTN_NONE || out->press[1] != SMP_BTN_NONE) {
		D.pressed = true;
		D.last_press_ms = D.now;
	}
	D.last_press = out->press[0];
}

#endif /* CW_TEST_PROFILES */
