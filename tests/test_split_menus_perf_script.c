/* SPLITMENU-PERF: the split_menus_perf_5m phase driver
 * (source/game/split_menus_perf_script.c) against a small simulated console:
 * a title, a world that loads after the create, a fixture that appears a few
 * frames later, menus that open and close one frame after the robot's press /
 * right-click, and a guest that joins once the robot stops suppressing it.
 *
 * Pinned: inert unless armed; the row order (run_begin, 6 x open+window full
 * screen, split_ready, 6 x open+window split, done) with contiguous seq; the
 * full half goes through the global button seam and suppresses the join, the
 * split half supplies both owned frames; every container is opened by the
 * right player's own right-click on the fixture cell; the hold's presses
 * (one click triple, then highlight moves; none in the ingame baseline);
 * the frame-time numbers of a known distribution; a refused row is offered
 * again byte for byte and nothing is skipped; every named failure. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/game/split_menus_perf_script.h"
#include "../source/platform/input.h"

#define FRAME_MS 16u
#define MAX_ROWS 64

static struct {
	/* knobs */
	bool creative, refuse_create, no_fixture, no_host_kit, no_guest_kit;
	bool never_join, never_open_furnace, guest_never_opens, never_close;
	bool close_in_hold, world_never_loads;
	/* the product behaviour the first PC run showed: the container the host
	 * closed full screen is up again in its pane when the guest joins */
	bool stale_host_pane;
	unsigned refuse_emits_at_row, refuse_emits_frames;
	/* state */
	uint32_t frame, now, now_us;
	bool refuse_forever; /* telemetry never admits another row */
	bool created, loaded;
	uint32_t created_at, joined_at;
	bool guest;
	uint8_t open[2], pending_open[2];
	unsigned rpc_count[2], rpc_last_menu[2];
	unsigned creates;
	bool create_creative;
	/* rows */
	char rows[MAX_ROWS][1800];
	unsigned row_count, emit_refusals;
	char refused_line[1800];
	/* output bookkeeping */
	unsigned presses[2][SMP_BTN_COUNT];
	unsigned force_hits, frames_suppressed, frames_owned, frames_full;
	unsigned hold_frames;
	uint32_t last_press_ms[2];
	bool pressed_once[2];
} S;

/* The fixture the simulated server builds 3 blocks ahead of the host. */
#define HX 10
#define HY 5
#define HZ 20
static bool sim_block(int x, int y, int z, uint32_t* id) {
	*id = 0;
	if(!S.loaded || S.no_fixture || S.frame < S.created_at + 40)
		return S.loaded; /* resident, air */
	if(y != HY - 1 || z != HZ + 3)
		return true;
	if(x == HX) *id = SMP_ID_FURNACE_LIT;
	else if(x == HX - 2) *id = SMP_ID_CHEST;
	else if(x == HX + 2 || x == HX + 3) *id = SMP_ID_CHEST;
	else if(x == HX - 3) *id = SMP_ID_DISPENSER;
	return true;
}

static bool sim_emit(const char* line) {
	if(S.refuse_emits_frames && S.row_count == S.refuse_emits_at_row) {
		S.refuse_emits_frames--;
		S.emit_refusals++;
		if(S.refused_line[0] && !S.refuse_forever)
			assert(!strcmp(S.refused_line, line)); /* byte for byte */
		snprintf(S.refused_line, sizeof S.refused_line, "%s", line);
		return false;
	}
	assert(S.row_count < MAX_ROWS);
	assert(strlen(line) < sizeof S.rows[0]);
	assert(line[0] == '{' && line[strlen(line) - 1] == '}');
	snprintf(S.rows[S.row_count++], sizeof S.rows[0], "%s", line);
	return true;
}

static unsigned sim_menu_at(int x) {
	return x == HX ? SMP_MENU_FURNACE : x == HX - 2 ? SMP_MENU_CHEST
		: x == HX - 3 ? SMP_MENU_DISPENSER : SMP_MENU_LARGE;
}

static bool sim_rpc_open(unsigned player, int x, int y, int z) {
	assert(player < 2);
	assert(y == HY - 1 && z == HZ + 3);
	assert(x == HX || x == HX - 2 || x == HX + 2 || x == HX - 3);
	assert(player == 0 || S.guest); /* never a guest that is not there */
	unsigned menu = sim_menu_at(x);
	S.rpc_count[player]++;
	S.rpc_last_menu[player] = menu;
	if(menu == SMP_MENU_FURNACE && S.never_open_furnace)
		return true;
	if(player == 1 && S.guest_never_opens)
		return true;
	S.pending_open[player] = (uint8_t)smp_expected_open((enum smp_menu)menu,
														S.creative);
	return true;
}

static bool sim_create(bool creative) {
	S.creates++;
	S.create_creative = creative;
	if(S.refuse_create)
		return false;
	S.created = true;
	S.created_at = S.frame;
	return true;
}

static uint32_t sim_mem1(void) {
	return 3000000u - S.frame;
}

/* The frame-time distribution of every hold: 16,000 us, every 10th frame
 * 32,000 us, and one 250,000 us frame at the 20th -- so p50 falls in the
 * 16.0-16.5 ms bin, the overflow bin is used once and the max is exact. The
 * simulated CLOCK advances by exactly these durations (round 2): the rows
 * are self-consistent, frames x mean = the hold, as on a console. */
static uint32_t sim_frame_us(unsigned hold_frame) {
	if(hold_frame == 20) return 250000u;
	return hold_frame && hold_frame % 10 == 0 ? 32000u : 16000u;
}

static void sim_arm(void) {
	struct smp_hooks hooks = {.emit = sim_emit, .rpc_open = sim_rpc_open,
		.block_at = sim_block, .create_world = sim_create,
		.mem1_free = sim_mem1};
	split_menus_perf_arm(&hooks, "run-1", S.creative);
}

static void sim_reset(void) {
	memset(&S, 0, sizeof S);
	split_menus_perf_test_reset();
}

/* One console frame. Returns false once the driver has a status. */
static bool sim_frame(void) {
	S.frame++;
	bool hold = split_menus_perf_step() == SMP_STEP_HOLD;
	if(hold) S.hold_frames++; else S.hold_frames = 0;
	S.now_us += sim_frame_us(S.hold_frames); /* the frame that just ended */
	S.now = S.now_us / 1000u;
	if(S.created && !S.world_never_loads && S.frame >= S.created_at + 30)
		S.loaded = true;
	for(unsigned p = 0; p < 2; p++)
		if(S.pending_open[p]) {
			S.open[p] = S.pending_open[p];
			S.pending_open[p] = 0;
		}
	if(S.close_in_hold && S.hold_frames == 5)
		S.open[0] = SMP_OPEN_NONE;
	struct smp_ctx ctx = {
		.now_ms = 5000u + S.now, /* an arbitrary epoch */
		.title_ready = !S.loaded && S.frame > 10,
		.world_loaded = S.loaded,
		.creative = S.creative,
		.guest_ready = S.guest,
		.host_pos_valid = S.loaded,
		.hx = HX, .hy = HY, .hz = HZ,
		.view_count = S.guest ? 2u : 1u,
		.open = {S.open[0], S.open[1]},
		.items = {(uint16_t)(S.loaded && !S.no_host_kit
							 && S.frame >= S.created_at + 40 ? 35 : 0),
				  (uint16_t)(S.guest && !S.no_guest_kit
							 && S.frame >= S.joined_at + 20 ? 35 : 0)},
		.accepts = {S.presses[0][SMP_BTN_CLICK], S.presses[1][SMP_BTN_CLICK]},
		.diag_window = {(int16_t)(S.open[0] ? 0 : -1),
						(int16_t)(S.open[1] ? 0 : -1)},
		.diag_host_mode = {S.open[0] ? 1 : 0, S.open[1] ? 1 : 0},
		.last = {.frame_us = sim_frame_us(S.hold_frames), .gpu_us = 1000,
			.vsync_us = 5000, .draw_us = 4000, .render_us = 3000,
			.screen_us = 500, .calls = 150 + S.open[0], .quads = 400,
			.dlcalls = 80, .srv_rt_us = 700, .srv_wt_us = 900},
	};
	struct smp_out out;
	memset(&out, 0xAA, sizeof out);
	split_menus_perf_frame(&ctx, &out);
	assert(out.press[0] < SMP_BTN_COUNT && out.press[1] < SMP_BTN_COUNT);
	if(out.suppress_autojoin) S.frames_suppressed++;
	if(out.own_frames) S.frames_owned++; else S.frames_full++;
	/* the global seam answers player 1's press in the full half only */
	for(int b = 0; b < IB_COUNT; b++) {
		bool v = false;
		if(split_menus_perf_force_button(b, &v)) {
			assert(v && !out.own_frames && out.press[0] != SMP_BTN_NONE);
			S.force_hits++;
		}
	}
	if(!S.guest) assert(out.press[1] == SMP_BTN_NONE);
	for(unsigned p = 0; p < 2; p++) {
		uint8_t b = out.press[p];
		S.presses[p][b]++;
		/* Paced in time, never in frames: no two presses of one player are
		 * closer than a few server ticks, whatever the frame rate. */
		if(b != SMP_BTN_NONE) {
			assert(!S.pressed_once[p] || S.now - S.last_press_ms[p] >= 250u);
			S.pressed_once[p] = true;
			S.last_press_ms[p] = S.now;
		}
		if(b == SMP_BTN_OPEN && S.open[p] == SMP_OPEN_NONE
		   && !(p == 1 && S.guest_never_opens))
			S.pending_open[p] = S.creative ? SMP_OPEN_CREATIVE
										   : SMP_OPEN_INVENTORY;
		if(b == SMP_BTN_CLOSE && !S.never_close)
			S.open[p] = SMP_OPEN_NONE;
	}
	if(!out.suppress_autojoin && S.loaded && !S.guest && !S.never_join) {
		S.guest = true;
		S.joined_at = S.frame;
		if(S.stale_host_pane)
			S.open[0] = SMP_OPEN_DISPENSER;
	}
	return split_menus_perf_status() == NULL;
}

static const char* sim_run(void) {
	sim_arm();
	for(unsigned k = 0; k < 40000 && sim_frame(); k++) {}
	const char* status = split_menus_perf_status();
	assert(status); /* every run reports inside its total cap */
	return status;
}

static bool row_has(unsigned row, const char* text) {
	assert(row < S.row_count);
	return strstr(S.rows[row], text) != NULL;
}

/* row_has, and the row on stderr when it does not. */
static void need(unsigned row, const char* text) {
	if(row_has(row, text))
		return;
	fprintf(stderr, "row %u lacks %s:\n%s\n", row, text, S.rows[row]);
	assert(!"row content");
}

static void assert_seq_contiguous(void) {
	for(unsigned k = 0; k < S.row_count; k++) {
		char want[32];
		snprintf(want, sizeof want, "\"seq\":%u,", k + 1);
		if(!row_has(k, want)) {
			fprintf(stderr, "row %u: %s\n", k, S.rows[k]);
			assert(!"seq not contiguous");
		}
		assert(row_has(k, "{\"event\":\"split_menus_perf\",\"schema\":1,"
						  "\"run_id\":\"run-1\","));
	}
}

/* SMP_TAPE_DIR=<dir>: also write this run's rows there as NDJSON. That is how
 * tests/fixtures/split_menus_perf/device_*.ndjson were made, so the collector
 * contract (tests/test_split_menus_perf_collector.py) is graded on rows the
 * real driver formatted. Unset (ctest): nothing is written. */
static void dump_tape(const char* name) {
	const char* dir = getenv("SMP_TAPE_DIR");
	if(!dir || !dir[0])
		return;
	char path[512];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE* f = fopen(path, "wb");
	assert(f);
	for(unsigned k = 0; k < S.row_count; k++)
		fprintf(f, "%s\n", S.rows[k]);
	fclose(f);
}

static void test_inert_unarmed(void) {
	sim_reset();
	assert(!split_menus_perf_armed());
	struct smp_ctx ctx = {.now_ms = 1, .title_ready = true};
	struct smp_out out;
	memset(&out, 0xAA, sizeof out);
	split_menus_perf_frame(&ctx, &out);
	struct smp_out zero;
	memset(&zero, 0, sizeof zero);
	assert(!memcmp(&out, &zero, sizeof out));
	assert(split_menus_perf_status() == NULL);
	bool v = true, avail = true;
	float x = 1, y = 1, a = 1;
	for(int b = 0; b < IB_COUNT; b++)
		assert(!split_menus_perf_force_button(b, &v));
	assert(!split_menus_perf_pointer_script(&x, &y, &a, &avail) && avail);
	/* an arm without its hooks stays disarmed */
	split_menus_perf_arm(NULL, "x", false);
	assert(!split_menus_perf_armed());
	struct smp_hooks partial = {.emit = sim_emit};
	split_menus_perf_arm(&partial, "x", false);
	assert(!split_menus_perf_armed());
	assert(S.row_count == 0 && S.creates == 0);
	puts("PASS inert unless armed");
}

static void assert_window(unsigned row, const char* mode, const char* menu,
						  const char* open0, const char* open1, bool pressed) {
	char want[160];
	snprintf(want, sizeof want, "\"marker\":\"open\"");
	assert(row_has(row, want));
	snprintf(want, sizeof want, "\"mode\":\"%s\",\"menu\":\"%s\"", mode, menu);
	assert(row_has(row, want) && row_has(row + 1, want));
	snprintf(want, sizeof want, "\"open\":[\"%s\",\"%s\"]", open0, open1);
	if(!row_has(row, want) || !row_has(row + 1, want)) {
		fprintf(stderr, "want %s in\n%s\n%s\n", want, S.rows[row],
				S.rows[row + 1]);
		assert(!"open kinds");
	}
	need(row + 1, "\"marker\":\"window\"");
	/* The hold ends on the first frame at or past 12 s (the triple is long
	 * done, so no grace): 570 ms after the 20th frame, then 176 ms per ten
	 * frames -> 12,010 ms at the 670th. */
	need(row + 1, "\"hold_ms\":12010,");
	/* 670 frames: 603 of 16,000 us, 66 of 32,000 (every 10th but the 20th)
	 * and one of 250,000 = 12,010,000 us, the hold exactly. p50 <= 16,500
	 * (the 16.0-16.5 ms bin), p95 <= 32,500 (the 637th frame), max exact,
	 * mean = 12,010,000 / 670; cpu = mean - 1,000 - 5,000. */
	need(row + 1, "\"frames\":670,");
	need(row + 1, "\"frame_us\":[16500,32500,250000,17925],");
	need(row + 1, "\"gpu_us\":[1000,1000],\"vsync_us\":[5000,5000],"
							"\"cpu_us\":11925,");
	need(row + 1, "\"draw_us\":[4000,4000],\"render_us\":3000,"
							"\"screen_us\":500,");
	need(row + 1, "\"quads\":[400,400,400],\"dlcalls\":80,"
				  "\"srv_us\":[700,900],");
	need(row + 1, "\"bin_us\":500,\"hist\":[[32,603],[64,66],"
							"[200,1]],\"hist_more\":0}");
	if(pressed) {
		/* a press whenever 250 ms have passed since the last one (the first
		 * frame at or past it: 256-272 ms apart here), for the 12 s hold:
		 * 46, the click triple first, then highlight moves */
		need(row + 1, "\"presses\":46,\"clicks\":3,");
		assert(!row_has(row + 1, "\"presses\":0,"));
		need(row + 1, "\"items\":[35,");
	} else {
		need(row + 1, "\"presses\":0,\"clicks\":0,");
	}
}

static void test_happy(bool creative) {
	sim_reset();
	S.creative = creative;
	const char* status = sim_run();
	if(strcmp(status, "ok")) {
		fprintf(stderr, "status %s, last row %s\n", status,
				S.rows[S.row_count - 1]);
		assert(!"happy path failed");
	}
	assert(S.creates == 1 && S.create_creative == creative);
	/* run_begin + 12 x (open, window) + split_ready + done */
	assert(S.row_count == 1 + 12 + 1 + 12 + 1);
	assert_seq_contiguous();
	assert(row_has(0, "\"marker\":\"run_begin\""));
	assert(row_has(0, creative ? "\"creative\":true" : "\"creative\":false"));
	assert(row_has(0, "\"hold_ms\":12000,\"settle_ms\":500,\"bin_us\":500,"
					  "\"host\":[10,5,20],\"chest\":[8,4,23],"
					  "\"large_chest\":[12,4,23],\"furnace\":[10,4,23],"
					  "\"dispenser\":[7,4,23],\"items\":[35,0]}"));
	const char* bag = creative ? "creative" : "inventory";
	const char* menus[6] = {"ingame", "bag", "chest", "large_chest",
							"furnace", "dispenser"};
	const char* kinds[6] = {"none", bag, "chest", "large_chest", "furnace",
							"dispenser"};
	for(unsigned m = 0; m < 6; m++)
		assert_window(1 + 2 * m, "full", menus[m], kinds[m], "none", m != 0);
	assert(row_has(13, "\"marker\":\"split_ready\""));
	assert(row_has(13, "\"views\":2,\"items\":[35,35],"
					   "\"stale_pane\":[\"none\",\"none\"]}"));
	for(unsigned m = 0; m < 6; m++)
		assert_window(14 + 2 * m, "split", menus[m], kinds[m], kinds[m],
					  m != 0);
	assert(row_has(26, "\"marker\":\"done\"") && row_has(26, "\"windows\":12}"));
	/* The full half: join suppressed, global seam only, one view. */
	assert(S.frames_suppressed > 0 && S.frames_owned > 0);
	assert(S.joined_at > 0);
	/* Every press of the full half was answered through the global seam
	 * exactly once; the split half through owned frames only. */
	unsigned full_presses = 0;
	for(unsigned b = 1; b < SMP_BTN_COUNT; b++)
		full_presses += S.presses[0][b] - S.presses[1][b];
	assert(S.force_hits == full_presses);
	/* Player 2 pressed exactly what player 1 pressed in the split half:
	 * one open + one close for the bag, five closes, 5 x 3 clicks. */
	assert(S.presses[1][SMP_BTN_OPEN] == 1);
	assert(S.presses[1][SMP_BTN_CLOSE] == 5);
	assert(S.presses[1][SMP_BTN_CLICK] == 15);
	assert(S.presses[0][SMP_BTN_OPEN] == 2);
	assert(S.presses[0][SMP_BTN_CLOSE] == 10);
	assert(S.presses[0][SMP_BTN_CLICK] == 30);
	/* Each container: one right-click per player per half. */
	assert(S.rpc_count[0] == 8 && S.rpc_count[1] == 4);
	dump_tape(creative ? "device_creative.ndjson" : "device_survival.ndjson");
	puts(creative ? "PASS happy path (creative world: the bag is the picker)"
				  : "PASS happy path (survival world)");
}

/* The split appears with a menu already up in the host's pane. The robot
 * names it in split_ready, closes it with Close (once: it closes at the
 * press), and the split half then runs as usual. */
static void test_stale_pane_is_recorded_and_closed(void) {
	sim_reset();
	S.stale_host_pane = true;
	const char* status = sim_run();
	assert(!strcmp(status, "ok"));
	assert(S.row_count == 27);
	assert_seq_contiguous();
	assert(row_has(13, "\"marker\":\"split_ready\""));
	assert(row_has(13, "\"stale_pane\":[\"dispenser\",\"none\"]}"));
	/* one extra Close from player 1, none from player 2 */
	assert(S.presses[0][SMP_BTN_CLOSE] == 11);
	assert(S.presses[1][SMP_BTN_CLOSE] == 5);
	for(unsigned m = 0; m < 6; m++)
		assert(row_has(15 + 2 * m, "\"mode\":\"split\"")
			&& row_has(15 + 2 * m, "\"marker\":\"window\""));
	dump_tape("device_stale_pane.ndjson");
	puts("PASS a stale pane at the join is recorded, closed, and the run goes on");
}

static void test_pointer_owned_while_running(void) {
	sim_reset();
	sim_arm();
	for(unsigned k = 0; k < 100; k++) sim_frame();
	float x = 1, y = 1, a = 1;
	bool avail = true;
	assert(split_menus_perf_pointer_script(&x, &y, &a, &avail) && !avail);
	while(sim_frame()) {}
	avail = true;
	assert(!split_menus_perf_pointer_script(&x, &y, &a, &avail) && avail);
	puts("PASS no pointer while the driver runs, native pointer after");
}

static void test_emit_refusal_retries(void) {
	sim_reset();
	S.refuse_emits_at_row = 4; /* the bag's window row, full half */
	S.refuse_emits_frames = 7;
	const char* status = sim_run();
	assert(!strcmp(status, "ok"));
	assert(S.emit_refusals == 7);
	assert(S.row_count == 27);
	assert_seq_contiguous();
	assert(!strcmp(S.rows[4], S.refused_line));
	assert(row_has(4, "\"marker\":\"window\"") && row_has(4, "\"menu\":\"bag\""));
	puts("PASS a refused row is offered again unchanged; nothing skipped");
}

static void expect_fail(const char* name, const char* reason,
						const char* step) {
	const char* status = sim_run();
	if(strcmp(status, reason)) {
		fprintf(stderr, "%s: status %s, want %s\n", name, status, reason);
		assert(!"wrong failure");
	}
	char want[96];
	assert(S.row_count >= 1);
	unsigned last = S.row_count - 1;
	assert(row_has(last, "\"marker\":\"fail\""));
	snprintf(want, sizeof want, "\"reason\":\"%s\",\"step\":\"%s\"", reason,
			 step);
	if(!row_has(last, want)) {
		fprintf(stderr, "%s: %s\n", name, S.rows[last]);
		assert(!"fail row");
	}
	assert_seq_contiguous();
	/* A failed run presses nothing more and never reports "done". */
	for(unsigned k = 0; k < S.row_count; k++)
		assert(!row_has(k, "\"marker\":\"done\""));
	struct smp_ctx ctx = {.now_ms = 999999u};
	struct smp_out out;
	split_menus_perf_frame(&ctx, &out);
	assert(out.press[0] == SMP_BTN_NONE && out.press[1] == SMP_BTN_NONE);
	printf("PASS failure %s -> %s at %s\n", name, reason, step);
}

/* Round 2 (Astra): telemetry that never admits another row cannot hold the
 * robot. A refused row is retried for SMP_EMIT_RETRY_MS, then the run ends
 * "emit_refused"; the fail row gets one bounded retry of its own and the
 * status is reported whether or not anything was ever admitted again. */
static void test_permanent_refusal_is_bounded(void) {
	/* mid-run: the bag's window row (row index 4) is never admitted */
	sim_reset();
	S.refuse_emits_at_row = 4;
	S.refuse_emits_frames = 0x7fffffffu;
	S.refuse_forever = true;
	sim_arm();
	uint32_t first_refusal = 0, status_at = 0;
	for(unsigned k = 0; k < 40000; k++) {
		bool more = sim_frame();
		if(!first_refusal && S.emit_refusals) first_refusal = S.now;
		if(!more) { status_at = S.now; break; }
	}
	assert(first_refusal && status_at);
	assert(!strcmp(split_menus_perf_status(), "emit_refused"));
	assert(S.row_count == 4); /* nothing after the refused row got out */
	/* one retry bound for the row, one for the fail row that replaced it */
	assert(status_at - first_refusal >= 2u * SMP_EMIT_RETRY_MS);
	assert(status_at - first_refusal <= 2u * SMP_EMIT_RETRY_MS + 100u);
	assert(strstr(S.refused_line, "\"marker\":\"fail\"")
		&& strstr(S.refused_line, "\"reason\":\"emit_refused\""));
	/* and it presses nothing while it waits or afterwards */
	struct smp_ctx ctx = {.now_ms = 5000u + S.now + 16u};
	struct smp_out out;
	split_menus_perf_frame(&ctx, &out);
	assert(out.press[0] == SMP_BTN_NONE && out.press[1] == SMP_BTN_NONE);

	/* the very first row is never admitted: still a status, by name */
	sim_reset();
	S.refuse_emits_at_row = 0;
	S.refuse_emits_frames = 0x7fffffffu;
	S.refuse_forever = true;
	assert(!strcmp(sim_run(), "emit_refused"));
	assert(S.row_count == 0);

	/* the last row (done) is never admitted: the run is NOT "ok" */
	sim_reset();
	S.refuse_emits_at_row = 26;
	S.refuse_emits_frames = 0x7fffffffu;
	S.refuse_forever = true;
	assert(!strcmp(sim_run(), "emit_refused"));
	assert(S.row_count == 26);

	/* the total cap is judged while a row is pending: a refusal that begins
	 * just before the cap ends "total_timeout", not after another bound */
	sim_reset();
	sim_arm();
	struct smp_ctx c2 = {.now_ms = 100, .title_ready = true};
	S.refuse_create = true; /* -> a fail row at once ... */
	S.refuse_emits_at_row = 0; /* ... which is refused for ever */
	S.refuse_emits_frames = 0x7fffffffu;
	S.refuse_forever = true;
	split_menus_perf_frame(&c2, &out);
	assert(split_menus_perf_status() == NULL); /* its bounded retry runs */
	c2.now_ms = 100 + SMP_EMIT_RETRY_MS - 1;
	split_menus_perf_frame(&c2, &out);
	assert(split_menus_perf_status() == NULL);
	c2.now_ms = 100 + SMP_EMIT_RETRY_MS;
	split_menus_perf_frame(&c2, &out);
	assert(!strcmp(split_menus_perf_status(), "world_create_refused"));

	sim_reset();
	S.refuse_emits_at_row = 1; /* the first open marker, refused for ever */
	S.refuse_emits_frames = 0x7fffffffu;
	S.refuse_forever = true;
	sim_arm();
	while(sim_frame() && S.emit_refusals == 0) {}
	assert(S.emit_refusals == 1 && split_menus_perf_status() == NULL);
	/* first now_ms the driver saw = 5000 + 16: its t0 */
	struct smp_ctx c3 = {.now_ms = 5016u + SMP_TOTAL_MS, .world_loaded = true};
	split_menus_perf_frame(&c3, &out);
	assert(strstr(S.refused_line, "\"reason\":\"total_timeout\""));
	assert(split_menus_perf_status() == NULL); /* the fail row's one retry */
	c3.now_ms += SMP_EMIT_RETRY_MS;
	split_menus_perf_frame(&c3, &out);
	assert(!strcmp(split_menus_perf_status(), "total_timeout"));
	puts("PASS permanent row refusal: bounded retry, named status, never ok");
}

static void test_failures(void) {
	sim_reset(); S.refuse_create = true;
	expect_fail("create refused", "world_create_refused", "title");
	sim_reset(); S.world_never_loads = true;
	expect_fail("world never loads", "load_timeout", "load");
	sim_reset(); S.no_fixture = true;
	expect_fail("no fixture", "fixture_not_found", "fixture");
	sim_reset(); S.no_host_kit = true;
	expect_fail("host bag empty", "kit_missing_p0", "kit");
	sim_reset(); S.never_open_furnace = true;
	expect_fail("furnace never opens", "open_timeout", "open");
	assert(row_has(S.row_count - 1, "\"mode\":\"full\",\"menu\":\"furnace\""));
	sim_reset(); S.close_in_hold = true;
	expect_fail("menu closed in the hold", "closed_during_hold", "hold");
	sim_reset(); S.never_close = true;
	expect_fail("menu never closes", "close_timeout", "close");
	sim_reset(); S.never_join = true;
	expect_fail("guest never joins", "join_timeout", "join");
	sim_reset(); S.no_guest_kit = true;
	expect_fail("guest bag empty", "kit_missing_p1", "join");
	sim_reset(); S.guest_never_opens = true;
	expect_fail("guest menu never opens", "open_timeout", "open");
	assert(row_has(S.row_count - 1, "\"mode\":\"split\",\"menu\":\"bag\""));
	assert(row_has(S.row_count - 1, "\"open\":[\"inventory\",\"none\"]"));
	/* the fail row carries main.c's raw view of both players for diagnosis */
	assert(row_has(S.row_count - 1, "\"window\":[0,-1],\"host_mode\":[1,0],"
									"\"screen\":0}"));
	dump_tape("device_fail_guest_open.ndjson");
}

static void test_total_cap(void) {
	sim_reset();
	sim_arm();
	/* A title that never becomes ready, on a clock that jumps: the total
	 * cap, not the title budget, is what a stalled clock source reports. */
	struct smp_ctx ctx = {.now_ms = 100};
	struct smp_out out;
	split_menus_perf_frame(&ctx, &out);
	assert(split_menus_perf_status() == NULL);
	ctx.now_ms = 100 + SMP_TOTAL_MS;
	split_menus_perf_frame(&ctx, &out);
	assert(!strcmp(split_menus_perf_status(), "total_timeout"));
	assert(row_has(0, "\"reason\":\"total_timeout\",\"step\":\"title\""));
	puts("PASS total cap reports inside the profile window");
}

static void test_expected_open(void) {
	assert(smp_expected_open(SMP_MENU_INGAME, false) == SMP_OPEN_NONE);
	assert(smp_expected_open(SMP_MENU_BAG, false) == SMP_OPEN_INVENTORY);
	assert(smp_expected_open(SMP_MENU_BAG, true) == SMP_OPEN_CREATIVE);
	assert(smp_expected_open(SMP_MENU_LARGE, true) == SMP_OPEN_LARGE);
	assert(SMP_TOTAL_MS < 300000u); /* the profile's device window */
	/* worst honest run: 12 holds with grace + settles + budgets that are
	 * normally a few frames; the 12 holds alone must fit with room. */
	assert(12u * (SMP_HOLD_MS + SMP_SETTLE_MS) < SMP_TOTAL_MS - 100000u);
	puts("PASS expected-open table and budgets");
}

int main(void) {
	test_inert_unarmed();
	test_expected_open();
	test_happy(false);
	test_happy(true);
	test_stale_pane_is_recorded_and_closed();
	test_pointer_owned_while_running();
	test_emit_refusal_retries();
	test_permanent_refusal_is_bounded();
	test_failures();
	test_total_cap();
	puts("ALL PASS test_split_menus_perf_script");
	return 0;
}
