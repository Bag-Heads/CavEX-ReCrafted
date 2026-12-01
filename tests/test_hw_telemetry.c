#include <assert.h>
#include "support/test_source_path.h" /* CCACHE-FILEPATH: fixtures via CW_SOURCE_DIR */
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/game/autopilot_keepup.h"
#include "../source/game/autopilot_unstick.h"
#include "../source/game/hw_run.h"
#include "../source/game/respawn_timing_offer.h" /* RESPAWN-TIMING r2 */
#include "../source/game/mp_reconnect_soak_core.h"
#include "../source/game/split_portal_quit_core.h"
#include "../source/platform/hw_telemetry.h"
#include "../source/platform/mem1_holes.h"
#include "../source/platform/mem2.h"
#include "../source/platform/thread.h"
#include "../source/platform/time.h"
#include "../source/platform/g9_worst_tick.h"
#include "../source/platform/watchdog.h"
/* Instrument only this TU's inline consumer wait; production publication
 * still signals the real sender object from hw_telemetry.c. */
static bool tel_wake_test_timedwait(struct thread_cond*, struct thread_mutex*,
	uint32_t);
#define thread_cond_timedwait tel_wake_test_timedwait
#include "../source/platform/hw_tel_wake.h"
#undef thread_cond_timedwait
#include "fixtures/ref_heartbeat_de7dd71_tick200.h"
#include "support/test_fixture_dir.h"

#ifdef _WIN32
#include <direct.h>
#define HWTEL_MKDIR(p) _mkdir(p)
#define HWTEL_CHDIR(p) _chdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define HWTEL_MKDIR(p) mkdir(p, 0777)
#define HWTEL_CHDIR(p) chdir(p)
#endif

/* hwtel-flake-0927: every file this test touches by a RELATIVE name -- the PC
 * crash-mailbox paths (HW_TELEMETRY_*_REPORT_*PATH: "hang_report.txt",
 * "fbguard_report.txt", their _fallback and _<seq> variants) and the
 * args-file fixture -- used to land in ctest's working directory (the shared
 * build tree). A leftover report from an interrupted run, or a second
 * instance of this test running in the same tree, made the mailbox tests'
 * assert(!file_exists(...)) abort (ctest: 0xc0000409 after ~1 s; the G5
 * Windows suite). Run inside a per-process sandbox directory instead, wiped
 * on entry and removed on a passing exit. */
static char s_sandbox[128];

static void enter_sandbox(void) {
	test_fixture_dir("test_hw_telemetry_tmp", s_sandbox, sizeof(s_sandbox));
	HWTEL_MKDIR(s_sandbox);
	int rc = HWTEL_CHDIR(s_sandbox);
	assert(rc == 0);
	(void)rc;
}

static void leave_sandbox(void) {
	int rc = HWTEL_CHDIR("..");
	assert(rc == 0);
	(void)rc;
	test_fixture_dir_cleanup(s_sandbox);
}
extern void hw_telemetry_split_guest_eye(float, int, int);
extern bool hw_telemetry_test_async_sender_publish(const char* line);

static uint32_t test_rpcdrop;
uint32_t svin_dropped_count(void) { return test_rpcdrop; }

/* Linker-wrapped allocation mocks: while armed, any heap request is counted
 * and rejected. Outside the measurement fixture, preserve normal libc use. */
static bool anchor_alloc_guard;
static size_t anchor_alloc_calls, anchor_alloc_bytes;
void* __real_malloc(size_t size);
void* __real_calloc(size_t count, size_t size);
void* __real_realloc(void* ptr, size_t size);

void* __wrap_malloc(size_t size) {
	if(!anchor_alloc_guard)
		return __real_malloc(size);
	anchor_alloc_calls++;
	anchor_alloc_bytes += size;
	return NULL;
}

void* __wrap_calloc(size_t count, size_t size) {
	if(!anchor_alloc_guard)
		return __real_calloc(count, size);
	anchor_alloc_calls++;
	anchor_alloc_bytes += count * size;
	return NULL;
}

void* __wrap_realloc(void* ptr, size_t size) {
	if(!anchor_alloc_guard)
		return __real_realloc(ptr, size);
	anchor_alloc_calls++;
	anchor_alloc_bytes += size;
	return NULL;
}

struct anchor_sample_sink {
	uint32_t samples;
	bool reject;
};

#include "platform/hw_tel_ring.h"
static struct cw_tel_ring observer_ring;
/* Narrow fixture: prove the production lifecycle asks the observer to seal
 * while telemetry still admits records, without linking the full collector. */
static unsigned observer_close_checks;
void tps_observer_close(bool complete) {
	assert(!complete);
	if(observer_close_checks) {
		assert(!hw_telemetry_quiesced());
		assert(hw_telemetry_emit_observer("{\"event\":\"tps_end\",\"stream_valid\":false}"));
		observer_close_checks++;
	}
}

static bool observer_packet_sink(const char* line, void* user) {
	unsigned* calls = user;
	assert(strlen(line) < 3072);
	assert(cw_tel_publish(&observer_ring, line));
	assert(strcmp(cw_tel_peek(&observer_ring), line) == 0);
	cw_tel_pop(&observer_ring);
	assert(strstr(line, "\"run_id\":\"observer\\\"escape\""));
	(*calls)++;
	return true;
}

static void test_observer_packet(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "observer\"escape", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	unsigned calls = 0;
	hw_telemetry_test_set_sink(observer_packet_sink, &calls);
	assert(hw_telemetry_emit_observer("{\"event\":\"tps_tick\"}"));
	assert(calls == 1);
	char census[2305];
	const char* prefix = "{\"event\":\"carve_census\",\"pad\":\"";
	memset(census, 'x', sizeof(census));
	memcpy(census, prefix, strlen(prefix));
	census[2301] = '"'; census[2302] = '}'; census[2303] = 0;
	assert(hw_telemetry_emit_observer(census));
	assert(calls == 2); /* full 2303-byte observer input, including escaped run ID */
	census[2301] = 'x'; census[2302] = '"'; census[2303] = '}'; census[2304] = 0;
	assert(!hw_telemetry_emit_observer(census));
	assert(!hw_telemetry_emit_observer("unterminated"));
	hw_telemetry_quiesce();
	assert(!hw_telemetry_emit_observer("{\"event\":\"tps_tick\"}"));
	hw_telemetry_test_set_sink(NULL, NULL);
	hw_telemetry_shutdown();
}

/* SPLIT-SPILL: overlay fallback + carve-spill attribution record. */
static char overlay_spill_wire[3072];
static bool overlay_spill_sink(const char* line, void* user) {
	unsigned* calls = user;
	assert(strlen(line) < sizeof overlay_spill_wire);
	strcpy(overlay_spill_wire, line);
	(*calls)++;
	return true;
}
static void test_overlay_spill_record(void) {
	char buf[HW_TELEMETRY_OVERLAY_SPILL_LINE_SIZE];
	/* Emitted values, each in its own slot (distinct values catch swaps). */
	struct hw_overlay_spill s = {.tick = 7, .fallback_live = 3,
		.fallback_total = 41, .spill = 28, .last_spill_bytes = 82176};
	size_t n = hw_telemetry_format_overlay_spill(buf, sizeof buf, &s);
	const char* want = "{\"event\":\"overlay_spill\",\"v\":1,\"tick\":7,"
		"\"fallback_live\":3,\"fallback_total\":41,\"spill\":28,"
		"\"mem2_last_spill_bytes\":82176}";
	assert(n == strlen(want) && !strcmp(buf, want));
	/* Maximum width: every field saturated must fit the buffer, and the
	 * buffer itself must fit the 2,303-byte observer input cap. */
	struct hw_overlay_spill wide = {UINT32_MAX, UINT32_MAX, UINT32_MAX,
		UINT32_MAX, UINT32_MAX};
	n = hw_telemetry_format_overlay_spill(buf, sizeof buf, &wide);
	fprintf(stderr, "max overlay_spill bytes: %zu / %u\n", n,
		HW_TELEMETRY_OVERLAY_SPILL_LINE_SIZE);
	assert(n == 158 && n < sizeof buf && strlen(buf) == n && buf[n - 1] == '}');
	assert(strstr(buf, "\"mem2_last_spill_bytes\":4294967295}"));
	/* One byte short of the widest record truncates to an explicit 0. */
	assert(hw_telemetry_format_overlay_spill(buf, 158, &wide) == 0 && buf[0] == 0);
	assert(hw_telemetry_format_overlay_spill(NULL, sizeof buf, &wide) == 0);
	assert(hw_telemetry_format_overlay_spill(buf, sizeof buf, NULL) == 0);
	/* The widest record is admitted by the real observer path with a run ID. */
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39018, .run_id = "overlay-spill-run", .profile = "split_play_8m"};
	assert(hw_telemetry_init(&cfg));
	unsigned calls = 0;
	hw_telemetry_test_set_sink(overlay_spill_sink, &calls);
	n = hw_telemetry_format_overlay_spill(buf, sizeof buf, &wide);
	assert(hw_telemetry_emit_observer_retry(buf));
	assert(calls == 1);
	assert(!strncmp(overlay_spill_wire, buf, n - 1));
	assert(strstr(overlay_spill_wire, ",\"run_id\":\"overlay-spill-run\"}"));
	hw_telemetry_test_set_sink(NULL, NULL);
	hw_telemetry_shutdown();
	/* Change-driven cadence: all-zero (healthy) state is never due; any
	 * counter change is; a tick-only change is not. */
	struct hw_overlay_spill sent = {0}, cur = {.tick = 99};
	assert(!hw_telemetry_overlay_spill_due(&cur, &sent));
	cur.fallback_live = 1; assert(hw_telemetry_overlay_spill_due(&cur, &sent));
	sent = cur; cur.tick++; assert(!hw_telemetry_overlay_spill_due(&cur, &sent));
	cur.fallback_total = 5; assert(hw_telemetry_overlay_spill_due(&cur, &sent));
	sent = cur; cur.spill = 1; assert(hw_telemetry_overlay_spill_due(&cur, &sent));
	sent = cur; cur.last_spill_bytes = 82176;
	assert(hw_telemetry_overlay_spill_due(&cur, &sent));
	sent = cur; assert(!hw_telemetry_overlay_spill_due(&cur, &sent));
	assert(!hw_telemetry_overlay_spill_due(NULL, &sent));
	puts("PASS overlay_spill record: values, 158-byte maximum width, observer admission, change-driven cadence");
}

struct async_wire_capture {
	char bytes[32768];
	size_t size;
};

static int async_wire_send(const char* data, size_t len, void* user) {
	struct async_wire_capture* capture = user;
	assert(capture->size + len < sizeof(capture->bytes));
	memcpy(capture->bytes + capture->size, data, len);
	capture->size += len;
	capture->bytes[capture->size] = '\0';
	return (int)len;
}

/* lead-1010/23: real tapes w_g9a/w_g9b end at heartbeat tick 2 before
 * its FIFO guard context. Exercise the production queue/drain, including
 * replacement and a full observer FIFO; a separate printf model misses it. */
static void test_g9_guard_heartbeat_transport(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "g9_send",
		.profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	for(unsigned i = 0; i < 3; i++)
		assert(hw_telemetry_emit_observer("{\"event\":\"noise\"}"));
	struct hw_telemetry_heartbeat hb = {.tick = 1, .perf_guard_present = true,
		.player_health = 160,
		.death_present = true, .death_record = {1, 0, 0, 0, 0},
		.perf_guard_words = {2, 1, 1, 0, 0, 160}};
	hb.perf_guard_words[46] = 1; /* loading exclusion */
	hw_telemetry_emit_heartbeat(&hb);
	hb.tick = 2; /* supersede the whole pair, never just its heartbeat */
	hw_telemetry_emit_heartbeat(&hb);
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain_n(async_wire_send, &capture, 1) == 1);
	assert(strncmp(capture.bytes, "{\"event\":\"perf_survival_guard\",", 30) == 0);
	assert(strstr(capture.bytes, "\"heartbeat_tick\":2,"));
	char* heartbeat = strchr(capture.bytes, '\n');
	assert(heartbeat && !strncmp(heartbeat + 1, "{\"event\":\"heartbeat\",", 21));
	assert(strstr(heartbeat, "\"tick\":2,"));
	assert(strstr(heartbeat, "\"g1\":1"));
	assert(!strstr(capture.bytes, "\"heartbeat_tick\":1,"));
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS G9 guard precedes matching heartbeat under replacement/full FIFO");
}

struct g9_negative_send {
	unsigned calls;
	size_t queued;
	size_t fail_after;
	int failure;
};
static int g9_hidden_prefix_send(const char* data, size_t len, void* user) {
	(void)data;
	struct g9_negative_send* f = user;
	f->calls++;
	assert(len <= 1024);
	if(f->queued >= f->fail_after) {
		/* IOS may queue a prefix and return only the negative rc. */
		f->queued += len > 1 ? 1 : 0;
		return f->failure;
	}
	f->queued += len;
	return (int)len;
}
static void test_g9_negative_send_never_retries(void) {
	/* w_g9a mailbox is older B_hb tick94: 4445 B, queued=3072.
	 * w_g9b mailbox is w_g9a tick2: 201 B guard, queued=0.
	 * -128 is Wii ENOTCONN; separately model the brief's -EAGAIN trap. */
	static char line[4446];
	for(unsigned case_id = 0; case_id < 4; case_id++) {
		size_t length = case_id & 1 ? 201 : 4445;
		memset(line, 'x', length);
		line[length] = 0;
		struct g9_negative_send f = {.fail_after = case_id & 1 ? 0 : 3072,
			.failure = case_id < 2 ? -ENOTCONN : -EAGAIN};
		struct hw_telemetry_send_fail_state st;
		hw_telemetry_send_fail_state_reset(&st);
		bool close_socket;
		assert(!hw_telemetry_test_send_line_with_state(line,
			g9_hidden_prefix_send, &f, &st, &close_socket));
		assert(f.calls == (case_id & 1 ? 1u : 4u));
		assert(st.fail_count == 1 && st.last_errno == f.failure && st.resync);
		assert(st.quiesced == (case_id < 2));
		assert(close_socket == (case_id < 2));
	}
	puts("PASS G9 4445/201 B partial+negative sends consumed once; no retry");
}

/* TEL128 (c7_walk far_walk_6m, 2026-11-07): the host closed after a 5 s
 * link stall, the Wii's next send got -128 (ENOTCONN) after IOS had queued a
 * prefix, and the pull sender latched quiescence forever. Replays that line
 * through the production send_line_with + classifier, then the production
 * recovery decision the Wii sender applies before latching s_quiesced. HEAD
 * had no recovery: st.quiesced stayed true, so the stream never resumed. */
static void test_tel128_enotconn_reaccepts_instead_of_quiescing(void) {
	static char line[4446];
	memset(line, 'h', 4445);
	line[4445] = 0;
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	uint32_t reconnects = 0;
	const int lost[] = {-ENOTCONN, -ECONNRESET, -EPIPE};
	for(unsigned i = 0; i < 3; i++) {
		struct g9_negative_send dead = {.fail_after = 3072, .failure = lost[i]};
		bool close_socket = false;
		assert(!hw_telemetry_test_send_line_with_state(line,
			g9_hidden_prefix_send, &dead, &st, &close_socket));
		assert(close_socket && st.quiesced && st.last_errno == lost[i]);
		/* Production rule: peer loss -> close + re-accept, not quiesce. */
		assert(hw_telemetry_pull_link_recover(&st, close_socket, &reconnects));
		assert(!st.quiesced && st.consec_fail == 0 && !st.resync);
		assert(st.fail_count == i + 1u); /* sticky evidence for tel_fail */
		assert(reconnects == i + 1u);
		/* The NEXT accepted client carries the stream: whole lines, no
		 * leading LF (a fresh TCP stream has no ambiguous prefix). */
		struct async_wire_capture fresh = {0};
		assert(hw_telemetry_test_send_line_with_state("{\"event\":\"heartbeat\",\"tick\":87}",
			async_wire_send, &fresh, &st, &close_socket));
		assert(!close_socket && !st.quiesced);
		assert(!strcmp(fresh.bytes, "{\"event\":\"heartbeat\",\"tick\":87}\n"));
	}
	/* Not peer loss: a generic hard error keeps the old quiesce-forever rule. */
	struct hw_telemetry_send_fail_state other;
	hw_telemetry_send_fail_state_reset(&other);
	bool close_other = false;
	hw_telemetry_send_fail_classify(&other, -EIO, &close_other);
	uint32_t other_reconnects = 0;
	assert(close_other && other.quiesced);
	assert(!hw_telemetry_pull_link_recover(&other, close_other, &other_reconnects));
	assert(other.quiesced && other_reconnects == 0);
	/* Transient strikes never close, so they never recover either. */
	hw_telemetry_send_fail_state_reset(&other);
	for(unsigned k = 0; k < 4; k++) /* private classifier strike limit */
		hw_telemetry_send_fail_classify(&other, -EAGAIN, &close_other);
	assert(other.quiesced && !close_other);
	assert(!hw_telemetry_pull_link_recover(&other, close_other, &other_reconnects));
	/* Bounded: after the budget the stream quiesces as before. */
	reconnects = HW_TELEMETRY_PULL_RECONNECT_BUDGET;
	hw_telemetry_send_fail_classify(&st, -ENOTCONN, &close_other);
	assert(close_other && st.quiesced);
	assert(!hw_telemetry_pull_link_recover(&st, close_other, &reconnects));
	assert(st.quiesced && reconnects == HW_TELEMETRY_PULL_RECONNECT_BUDGET);
	assert(!hw_telemetry_pull_link_recover(NULL, true, &reconnects));
	puts("PASS TEL128 -ENOTCONN/-ECONNRESET/-EPIPE close + re-accept; "
		 "other hard errors and the exhausted budget still quiesce");
}

static void test_g9_pair_fallback_and_failure(bool print_wire) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "g9_send",
		.profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	struct hw_telemetry_heartbeat hb = {.tick = 3, .perf_guard_present = true,
		.player_health = 160, .death_present = true,
		.death_record = {1, 0, 0, 0, 0},
		.perf_guard_words = {2, 1, 1, 0, 0, 160}};
	hb.perf_guard_words[46] = 1;
	hw_telemetry_emit_heartbeat(&hb);
	assert(hw_telemetry_test_async_sender_peek()); /* consumer owns first pair */
	hb.tick = 4;
	hw_telemetry_emit_heartbeat(&hb); /* fallback to FIFO while lane is owned */
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 2);
	char* first = strstr(capture.bytes, "\"heartbeat_tick\":3,");
	char* second = strstr(capture.bytes, "\"heartbeat_tick\":4,");
	assert(first && second && first < second);
	assert(first < strstr(capture.bytes, "\"tick\":3,"));
	assert(second < strstr(capture.bytes, "\"tick\":4,"));
	if(print_wire) fputs(capture.bytes, stdout);
	hw_telemetry_test_async_sender_begin();
	hb.tick = 5;
	hw_telemetry_emit_heartbeat(&hb);
	struct g9_negative_send f = {.failure = -EAGAIN};
	assert(hw_telemetry_test_async_sender_drain(g9_hidden_prefix_send, &f) == 0);
	assert(f.calls == 1); /* failed guard must suppress heartbeat, never retry */
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 0);
	hb.tick = 6;
	hw_telemetry_emit_heartbeat(&hb);
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS G9 FIFO fallback retains pair; failed context suppresses heartbeat");
}

/* HB-ENDSKIP: wii/b46n_fr1 ended 404 -> 406 because the final heartbeat
 * (tick 406) replaced the unsent periodic 405 in the one-deep lane. Drive the
 * production lane + main's end-of-run tick helper and read the wire. */
static struct async_wire_capture s_hbend_wire;
static unsigned hbend_drain_ticks(uint32_t* ticks, unsigned max, int* health) {
	s_hbend_wire.size = 0;
	s_hbend_wire.bytes[0] = '\0';
	(void)hw_telemetry_test_async_sender_drain(async_wire_send, &s_hbend_wire);
	unsigned n = 0;
	for(char* p = s_hbend_wire.bytes; p && *p;) {
		char* nl = strchr(p, '\n');
		if(!strncmp(p, "{\"event\":\"heartbeat\",", 21)) {
			const char* t = strstr(p, "\"tick\":");
			const char* h = strstr(p, "\"player_health\":");
			assert(t && n < max);
			ticks[n] = (uint32_t)strtoul(t + 7, NULL, 10);
			if(health)
				health[n] = h ? atoi(h + 16) : -1;
			n++;
		}
		p = nl ? nl + 1 : NULL;
	}
	return n;
}

static uint32_t hbend_replaced(void) {
	struct hw_telemetry_sender_stats st;
	hw_telemetry_sender_stats_take(&st);
	return st.hb_replaced;
}

/* One run tail: periodic tick 0 and 1 sent, periodic 2 published, then the
 * final heartbeat in the same frame; `pop_between` = the sender took the
 * periodic line before the final one (HBDUP), `use_helper` = new code path
 * (false = the old emit_hw_heartbeat(hw_tick++) end of run). */
static unsigned hbend_run(bool pop_between, bool use_helper, bool same_frame,
						  uint32_t* ticks, int* health, char* wire, size_t wire_cap) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "hb_endskip",
		.profile = "split_dims_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	(void)hbend_replaced();
	uint32_t next = 0, all = 0;
	struct hw_telemetry_heartbeat hb = {.player_health = 20};
	static char out[sizeof s_hbend_wire.bytes * 2];
	size_t used = 0;
	out[0] = '\0';
	for(unsigned i = 0; i < 3; i++) {
		hb.tick = next++; /* the periodic 1 Hz emit */
		hw_telemetry_emit_heartbeat(&hb);
		if(i < 2 || pop_between) {
			all += hbend_drain_ticks(ticks + all, 8, health ? health + all : NULL);
			assert(used + s_hbend_wire.size < sizeof out);
			memcpy(out + used, s_hbend_wire.bytes, s_hbend_wire.size + 1);
			used += s_hbend_wire.size;
		}
	}
	hb.player_health = 7; /* marks the final resample on the wire */
	if(use_helper) {
		hb.tick = hw_telemetry_final_heartbeat_tick(&next, same_frame);
		if(!pop_between && same_frame) {
			assert(hb.tick == 2 && next == 3); /* tick reused, not burned */
			/* Held: the sender can no longer take the periodic line. */
			assert(hw_telemetry_test_async_sender_peek() == NULL);
		} else {
			assert(hb.tick == 3 && next == 4); /* exactly hw_tick++ */
		}
		hw_telemetry_emit_heartbeat(&hb);
		hw_telemetry_final_heartbeat_done();
	} else {
		hb.tick = next++;
		hw_telemetry_emit_heartbeat(&hb);
	}
	all += hbend_drain_ticks(ticks + all, 8, health ? health + all : NULL);
	assert(used + s_hbend_wire.size < sizeof out);
	memcpy(out + used, s_hbend_wire.bytes, s_hbend_wire.size + 1);
	used += s_hbend_wire.size;
	if(wire) {
		assert(used < wire_cap);
		memcpy(wire, out, used + 1);
	}
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	return all;
}

static void test_hb_endskip_final_reuses_unsent_periodic_tick(void) {
	uint32_t ticks[8];
	int health[8];
	static char wire_new[sizeof s_hbend_wire.bytes * 2];
	static char wire_old[sizeof s_hbend_wire.bytes * 2];
	/* RED before the fix: the old path leaves the hole (0,1,3). */
	unsigned n = hbend_run(false, false, true, ticks, NULL, NULL, 0);
	assert(n == 3 && ticks[0] == 0 && ticks[1] == 1 && ticks[2] == 3);
	/* Skip case, fixed: consecutive ticks, the final row present, and the
	 * replacement still counted honestly. */
	n = hbend_run(false, true, true, ticks, health, NULL, 0);
	assert(n == 3);
	for(unsigned i = 0; i < n; i++)
		assert(ticks[i] == i);
	assert(health[2] == 7); /* the delivered tick-2 row is the final one */
	/* Normal case (sender popped the periodic first, HBDUP): byte-identical
	 * to the old end of run, both rows delivered, ticks 0..3. */
	n = hbend_run(true, true, true, ticks, health, wire_new, sizeof wire_new);
	assert(n == 4 && ticks[3] == 3 && health[2] == 20 && health[3] == 7);
	n = hbend_run(true, false, true, ticks, NULL, wire_old, sizeof wire_old);
	assert(n == 4 && !strcmp(wire_new, wire_old));
	/* Not this frame's periodic (flag false): old replace behaviour, byte for
	 * byte -- the helper never guesses. */
	n = hbend_run(false, true, false, ticks, NULL, wire_new, sizeof wire_new);
	assert(n == 3 && ticks[2] == 3);
	n = hbend_run(false, false, true, ticks, NULL, wire_old, sizeof wire_old);
	assert(n == 3 && !strcmp(wire_new, wire_old));
	puts("PASS HB-ENDSKIP final heartbeat reuses an unsent same-frame periodic tick "
		 "(no wire gap); popped/other-frame cases byte-identical to the old path");
}

static void test_hb_endskip_hold_released_when_final_refused(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "hb_endskip",
		.profile = "split_dims_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	(void)hbend_replaced();
	uint32_t next = 2, ticks[4];
	int health[4];
	struct hw_telemetry_heartbeat hb = {.tick = 1, .player_health = 20};
	hw_telemetry_emit_heartbeat(&hb); /* periodic tick 1, unsent */
	assert(hw_telemetry_final_heartbeat_tick(&next, true) == 1 && next == 2);
	/* No final line was admitted (inactive/closed/refused): the release puts
	 * the periodic line back intact and the sender delivers it. */
	hw_telemetry_final_heartbeat_done();
	hw_telemetry_final_heartbeat_done(); /* idempotent */
	assert(hbend_drain_ticks(ticks, 4, health) == 1);
	assert(ticks[0] == 1 && health[0] == 20);
	/* A held line counts exactly one replacement when the final replaces it. */
	hb.tick = 2;
	next = 3;
	hw_telemetry_emit_heartbeat(&hb);
	(void)hbend_replaced();
	hb.tick = hw_telemetry_final_heartbeat_tick(&next, true);
	assert(hb.tick == 2);
	hb.player_health = 7;
	hw_telemetry_emit_heartbeat(&hb);
	hw_telemetry_final_heartbeat_done();
	assert(hbend_replaced() == 1);
	assert(hbend_drain_ticks(ticks, 4, health) == 1);
	assert(ticks[0] == 2 && health[0] == 7);
	/* Tick 0 is never reused (fps window reset); the lane is left alone. */
	next = 1;
	hb.tick = 0;
	hw_telemetry_emit_heartbeat(&hb);
	assert(hw_telemetry_final_heartbeat_tick(&next, true) == 1 && next == 2);
	hw_telemetry_final_heartbeat_done();
	assert(hbend_drain_ticks(ticks, 4, NULL) == 1 && ticks[0] == 0);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS HB-ENDSKIP refused final hands the lane back; replacement counted once");
}

static bool g9_service_sink(const char* line, void* user) {
	unsigned* calls = user;
	assert(strstr(line, "\"event\":\"service_observer\""));
	(*calls)++;
	return true;
}
static void test_g9_service_uses_normal_transport(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "normal_service"};
	assert(hw_telemetry_init(&cfg));
	unsigned calls = 0;
	hw_telemetry_test_set_sink(g9_service_sink, &calls);
	hw_telemetry_test_set_send_lock_busy(true); /* exception try-lock is refused */
	assert(hw_telemetry_emit_service_observer("{\"event\":\"service_observer\",\"v\":2}"));
	assert(calls == 1 && hw_telemetry_test_send_lock_blocks() == 0);
	hw_telemetry_test_set_send_lock_busy(false);
	hw_telemetry_test_set_sink(NULL, NULL);
	hw_telemetry_shutdown();
	puts("PASS G9 service observer uses normal transport, not exception admission");
}

static void test_watchdog_start_never_takes_sender_wake(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "watchdog_probe", .profile = "far_idle_2m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	struct cw_tel_wake* wake = hw_telemetry_test_sender_wake();
	assert(wake);
	thread_mutex_lock(&wake->lock);
	/* The watchdog publication must return even with the wake mutex held. */
	assert(hw_telemetry_emit_watchdog_start(
		"{\"event\":\"watchdog_start\",\"main\":20,\"srv\":1}"));
	thread_mutex_unlock(&wake->lock);
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	assert(strstr(capture.bytes, "\"event\":\"watchdog_start\""));
	assert(strstr(capture.bytes, "\"run_id\":\"watchdog_probe\""));
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
}

/* O22 (real-Wii HW1-HW3 vehicle smokes): the vehicle driver is a LOSSLESS
 * retrying producer -- on a refused emit it keeps the same bytes/seq and
 * resends next frame (vehicle_smoke_emit). Each refusal used to increment the
 * ring's drop counter, i.e. tel_drop, and host_vehicle_smoke_8m's collector
 * fails on any nonzero tel_drop (wii_telemetry_server.py:7132): every
 * hardware vehicle run died at the first heartbeat after its first burst.
 * PC has no ring (synchronous emit), which is why PC always passed. A retried
 * refusal must not count as a drop; it is counted as deferred, and every
 * line still reaches the wire, in order. */
static void test_retry_producer_refusal_is_not_a_drop(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "o22", .profile = "host_vehicle_smoke_8m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	const uint32_t drops0 = hw_telemetry_test_async_sender_drops();
	const uint32_t defer0 = hw_telemetry_observer_deferred_count();
	char line[64];
	/* the observer allowance is 3 FIFO slots (one stays for the heartbeat) */
	for(int i = 0; i < 3; i++) {
		snprintf(line, sizeof line, "{\"event\":\"vehicle_smoke.x\",\"seq\":%d}", i + 1);
		assert(hw_telemetry_emit_observer_retry(line));
	}
	snprintf(line, sizeof line, "{\"event\":\"vehicle_smoke.x\",\"seq\":%d}", 4);
	assert(!hw_telemetry_emit_observer_retry(line) && "ring full: refused");
	assert(!hw_telemetry_emit_observer_retry(line) && "still full: refused");
	assert(hw_telemetry_test_async_sender_drops() == drops0
		   && "a retried refusal is NOT a lost record (tel_drop unchanged)");
	assert(hw_telemetry_observer_deferred_count() == defer0 + 2
		   && "each refusal is counted as deferred");
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	assert(hw_telemetry_emit_observer_retry(line) && "the retry is admitted");
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	const char* p = capture.bytes;
	for(int i = 1; i <= 4; i++) {
		char want[32];
		snprintf(want, sizeof want, "\"seq\":%d", i);
		const char* q = strstr(p, want);
		assert(q && "every line reaches the wire, in order");
		p = q;
	}
	/* the ordinary (non-retrying) observer path still counts its drops */
	for(int i = 0; i < 3; i++)
		assert(hw_telemetry_emit_observer("{\"event\":\"diag\"}"));
	assert(!hw_telemetry_emit_observer("{\"event\":\"diag\"}"));
	assert(hw_telemetry_test_async_sender_drops() == drops0 + 1);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS O22 retry producer: refusal deferred, not dropped; lossless, in order");
}

/* RESPAWN-TIMING r2 (Astra r1 #1): main.c's per-frame respawn_timing emit
 * step, respawn_timing_offer_record (respawn_timing_offer.h, the exact code
 * main.c runs), against the real async ring. A completed record the ring
 * refuses stays bit for bit for the next frame, the refusal is counted as
 * deferred and NOT as a ring drop (tel_drop, which heartbeat grading reads),
 * and once admitted the row reaches the wire exactly once. */
static unsigned rt_count_substr(const char* hay, const char* needle) {
	unsigned n = 0;
	for(const char* p = hay; (p = strstr(p, needle)); p += strlen(needle)) n++;
	return n;
}
static void test_respawn_timing_offer_refusal_not_a_drop(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "rt2", .profile = "split_play_8m"};
	assert(hw_telemetry_init(&cfg));
	assert(hw_telemetry_active());
	hw_telemetry_test_async_sender_begin();
	const uint32_t drops0 = hw_telemetry_test_async_sender_drops();
	/* fill the observer allowance with lossless noise until the ring refuses */
	unsigned admitted = 0;
	while(admitted < 64 && hw_telemetry_emit_observer_retry("{\"event\":\"noise\"}")) admitted++;
	assert(admitted > 0 && admitted < 64 && "setup: the observer allowance fills");
	const uint32_t defer0 = hw_telemetry_observer_deferred_count();
	struct client_respawn_timing rec = {.armed = true, .frame_set = true,
		.ready_seen = true, .done = true, .press_frame = 7,
		.ready_ms = 3500, .ready_frames = 105, .alive_ms = 3600, .alive_frames = 108};
	const struct client_respawn_timing before = rec;
	assert(!respawn_timing_offer_record(1, &rec) && "ring full: the row is refused");
	assert(!respawn_timing_offer_record(1, &rec) && "still full: refused again");
	assert(!memcmp(&rec, &before, sizeof rec) && "a refused record is unchanged");
	printf("respawn_timing offer: drops %u -> %u, deferred %u -> %u\n",
		(unsigned)drops0, (unsigned)hw_telemetry_test_async_sender_drops(),
		(unsigned)defer0, (unsigned)hw_telemetry_observer_deferred_count());
	assert(hw_telemetry_test_async_sender_drops() == drops0
		   && "a refused respawn_timing offer is NOT a ring drop (tel_drop unchanged)");
	assert(hw_telemetry_observer_deferred_count() == defer0 + 2
		   && "each refusal is counted as deferred");
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == admitted);
	assert(respawn_timing_offer_record(1, &rec) && "the next frame's offer is admitted");
	assert(!rec.armed && !rec.done && "an admitted record is handed out");
	assert(!respawn_timing_offer_record(1, &rec) && "nothing left to offer");
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	assert(rt_count_substr(capture.bytes, "\"event\":\"respawn_timing\"") == 1
		   && "the row reaches the wire exactly once");
	assert(strstr(capture.bytes, "{\"event\":\"respawn_timing\",\"v\":1,\"owner\":1,"
		"\"press_to_ready_ms\":3500,\"press_to_ready_frames\":105,"
		"\"press_to_alive_ms\":3600,\"press_to_alive_frames\":108,\"run_id\":\"rt2\"")
		   && "the row on the wire is the unchanged record");
	assert(hw_telemetry_test_async_sender_drops() == drops0);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS RESPAWN-TIMING offer: refusal deferred, not dropped; record unchanged; emitted once");
}

static void test_npj_full_ring_bounded_wait(void) {
	const char* events[] = {"npj_config", "npj_diff", "npj_checks", "npj_world", "npj_cancel", "npj"};
	for(unsigned event = 0; event < sizeof events / sizeof events[0]; event++) {
		struct hw_telemetry_config init = {.enabled = true, .host = "127.0.0.1",
			.port = 39017, .run_id = "npj-ring", .profile = "new_player_journey"};
		hw_telemetry_init(&init);
		hw_telemetry_test_async_sender_begin();
		for(unsigned i = 0; i < 3; i++)
			assert(hw_telemetry_emit_observer_retry("{\"event\":\"noise\"}"));
		struct hw_run_npj_emit q = {0};
		char line[128], original[128];
		snprintf(line, sizeof line, "{\"event\":\"%s\",\"ms\":18}", events[event]);
		strcpy(original, line);
		assert(hw_run_npj_emit_queue(&q, line));
		strcpy(line, "overwritten stack buffer");
		for(unsigned ms = 0; ms < 384; ms += 16) {
			assert(!hw_run_npj_emit_pump(&q, ms, hw_telemetry_npj_emit));
			assert(!q.failure && q.count == 1 && q.next == 0);
			assert(!strcmp(q.lines[0], original));
		}
		struct async_wire_capture capture = {0};
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
		assert(hw_run_npj_emit_pump(&q, 384, hw_telemetry_npj_emit));
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
		char want[80]; snprintf(want, sizeof want, "\"event\":\"%s\"", events[event]);
		assert(strstr(capture.bytes, want));
		assert(hw_telemetry_test_async_sender_drops() == 0);
		hw_telemetry_test_async_sender_end();
		hw_telemetry_shutdown();
	}
	struct hw_telemetry_config init = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "npj-ring", .profile = "new_player_journey"};
	hw_telemetry_init(&init);
	hw_telemetry_test_async_sender_begin();
	for(unsigned i = 0; i < 3; i++)
		assert(hw_telemetry_emit_observer_retry("{\"event\":\"noise\"}"));
	struct hw_run_npj_emit q = {0};
	assert(hw_run_npj_emit_queue(&q, "{\"event\":\"npj_cancel\"}"));
	assert(hw_run_npj_emit_queue(&q, "{\"event\":\"npj\",\"step\":\"start_import\"}"));
	assert(!hw_run_npj_emit_pump(&q, 18, hw_telemetry_npj_emit));
	assert(!hw_run_npj_emit_pump(&q, 10017, hw_telemetry_npj_emit));
	assert(!q.failure);
	assert(!hw_run_npj_emit_pump(&q, 10018, hw_telemetry_npj_emit));
	assert(!strcmp(q.failure, "telemetry_ring_full_timeout"));
	assert(q.count == 2 && q.next == 0); /* failure retains both unsent events */
	assert(hw_telemetry_test_async_sender_drops() == 0);
	hw_telemetry_quiesce();
	assert(!strcmp(hw_telemetry_npj_emit("{}"), "telemetry_quiesced"));
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	assert(!strcmp(hw_telemetry_npj_emit("{}"), "telemetry_stopped"));
	hw_telemetry_init(&init);
	hw_telemetry_test_async_sender_begin();
	for(unsigned i = 0; i < 2; i++)
		assert(hw_telemetry_emit_observer_retry("{\"event\":\"noise\"}"));
	memset(&q, 0, sizeof q);
	assert(hw_run_npj_emit_queue(&q, "{\"event\":\"npj_cancel\"}"));
	assert(hw_run_npj_emit_queue(&q, "{\"event\":\"npj\",\"step\":\"start_import\"}"));
	assert(!hw_run_npj_emit_pump(&q, UINT32_MAX - 100u, hw_telemetry_npj_emit));
	assert(q.next == 1 && !q.failure);
	assert(!hw_run_npj_emit_pump(&q, 100u, hw_telemetry_npj_emit));
	assert(q.next == 1 && !q.failure); /* wraparound + no duplicate cancel */
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	assert(hw_run_npj_emit_pump(&q, 200u, hw_telemetry_npj_emit));
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	const char* cancel = strstr(capture.bytes, "\"event\":\"npj_cancel\"");
	const char* step = strstr(capture.bytes, "\"step\":\"start_import\"");
	assert(cancel && step && cancel < step);
	assert(!strstr(cancel + 1, "\"event\":\"npj_cancel\""));
	assert(!strstr(step + 1, "\"step\":\"start_import\""));
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	hw_telemetry_init(&init);
	char oversized[2305]; memset(oversized, 'x', sizeof oversized);
	oversized[sizeof oversized - 2] = '}'; oversized[sizeof oversized - 1] = 0;
	assert(!strcmp(hw_telemetry_npj_emit(oversized), "telemetry_oversize"));
	assert(!strcmp(hw_telemetry_npj_emit("invalid"), "telemetry_invalid"));
	memset(&q, 0, sizeof q);
	assert(!hw_run_npj_emit_queue(&q, oversized));
	assert(!strcmp(q.failure, "telemetry_oversize"));
	hw_telemetry_shutdown();
	puts("PASS NPJ: six event kinds retain exact bytes at full ring; drains at 384ms; timeout at 10s; permanent refusals immediate");
}

/* integ-1011/i_piston2/split-offer-piston-wire.ndjson: 27 delivered
 * region_stat rows + 71 refusals by heartbeat tick 1 (f939bd2_10.11).
 * build #18 b43_pig vehicle-wire.ndjson (66b0e0d_11.13): 118 region_stat
 * rows in the world-load burst, tel_drop 2-15 at HB2 (C78 VEH-BOOTDROP).
 * Exercise the real save-path producer against the real blocked sender. */
static void save_path_burst_paced(const char* profile, unsigned burst) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "path_burst",
		.profile = profile};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	uint32_t stats[3] = {0};
	unsigned cache[3] = {1, 0, 533};
	for(unsigned i = 0; i < burst; i++) {
		stats[2] += 25; cache[1]++;
		hw_telemetry_save_path_note("region_stat", 25, stats, cache);
	}
	assert(hw_telemetry_test_async_sender_drops() == 0
		&& "save-path create burst must retain evidence without tel_drop");
	/* Other diagnostics have already used the three observer slots. */
	for(unsigned i = 0; i < 3; i++)
		assert(hw_telemetry_emit_observer("{\"event\":\"diag\"}"));
	assert(!hw_telemetry_save_path_pump(UINT32_MAX - 100u));
	assert(!hw_telemetry_save_path_pump(UINT32_MAX - 90u));
	assert(hw_telemetry_observer_deferred_count() == 2);
	assert(hw_telemetry_test_async_sender_drops() == 0);
	/* New producer updates may not change the refused snapshot. */
	stats[2] += 100; cache[1]++;
	hw_telemetry_save_path_note("region_stat", 100, stats, cache);
	struct async_wire_capture capture = {0};
	char want[64];
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	assert(!hw_telemetry_save_path_pump(UINT32_MAX - 80u));
	const char* retained = hw_telemetry_test_async_sender_peek();
	snprintf(want, sizeof want, "\"operations\":%u,", burst);
	assert(retained && strstr(retained, want));
	snprintf(want, sizeof want, "\"span_total_us\":%u,", burst * 25u);
	assert(strstr(retained, want));
	assert(strstr(retained, "\"span_max_us\":25,"));
	snprintf(want, sizeof want, "\"cache_hits\":%u,", burst);
	assert(strstr(retained, want));
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	assert(!hw_telemetry_save_path_pump(168)); /* 249 ms across uint32 wrap */
	assert(!hw_telemetry_test_async_sender_peek());
	assert(hw_telemetry_save_path_pump(169));
	retained = hw_telemetry_test_async_sender_peek();
	snprintf(want, sizeof want, "\"operations\":%u,", burst + 1u);
	assert(retained && strstr(retained, want));
	snprintf(want, sizeof want, "\"span_total_us\":%u,", burst * 25u + 100u);
	assert(strstr(retained, want));
	assert(strstr(retained, "\"span_max_us\":100,"));
	snprintf(want, sizeof want, "\"cache_hits\":%u,", burst + 1u);
	assert(strstr(retained, want));
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
	/* All marker classes survive as distinct cumulative summaries. */
	const char* markers[] = {"load_begin", "level_load_end", "level_save_end",
		"level_save_fail", "save_region", "load_region"};
	for(unsigned i = 0; i < 6; i++)
		hw_telemetry_save_path_note(markers[i], 10 + i, stats, cache);
	hw_telemetry_save_path_finish();
	hw_telemetry_save_path_note("region_stat", 500, stats, cache);
	for(unsigned i = 0; i < 6; i++) {
		assert(hw_telemetry_save_path_pump(419 + 250*i) == (i == 5));
		retained = hw_telemetry_test_async_sender_peek();
		assert(retained && strstr(retained, markers[i]));
		assert(strstr(retained, "\"operations\":1,"));
		if(i == 5) hw_telemetry_emit_profile_done("ok");
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == (i == 5 ? 3 : 1));
	}
	const char* final_summary = strstr(capture.bytes, "\"marker\":\"load_region\"");
	const char* completion = strstr(capture.bytes, "\"event\":\"profile_done\"");
	const char* census = strstr(capture.bytes, "\"event\":\"mem2_census\"");
	assert(final_summary && census && completion && final_summary < census && census < completion);
	assert(hw_telemetry_save_path_pump(3000));
	assert(!hw_telemetry_test_async_sender_peek());
	assert(hw_telemetry_test_async_sender_drops() == 0);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	printf("PASS %s create burst: %u operations retained, zero drops; immutable retry, pacing, final tail\n",
		profile, burst);
	/* A new session clears every marker/counter. */
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	assert(hw_telemetry_save_path_pump(0));
	hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
}

static void test_save_path_burst(void) {
	save_path_burst_paced("split_offer_piston_2m", 98);
	save_path_burst_paced("host_vehicle_smoke_8m", 118);
	/* Unrelated profiles keep their original per-operation wire rows and
	 * loss/drop accounting; pump/finish are no-ops for them. */
	const char* unpaced[] = {"heartbeat_selftest", "split_play_8m",
		"far_idle_2m", "save_reload_3m", "redstone_clock_2m"};
	for(unsigned p = 0; p < sizeof unpaced / sizeof unpaced[0]; p++) {
		struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
			.pull = true, .port = 39017, .run_id = "path_unpaced",
			.profile = unpaced[p]};
		uint32_t stats[3] = {0, 0, 25};
		unsigned cache[3] = {1, 1, 533};
		assert(hw_telemetry_init(&cfg));
		hw_telemetry_test_async_sender_begin();
		for(unsigned i = 0; i < 4; i++)
			hw_telemetry_save_path_note("region_stat", 25, stats, cache);
		assert(hw_telemetry_test_async_sender_drops() == 1);
		const char* row = hw_telemetry_test_async_sender_peek();
		assert(row && strstr(row, "\"marker\":\"region_stat\",\"open_n\":0,"));
		assert(!strstr(row, "aggregation"));
		assert(hw_telemetry_save_path_pump(0));
		hw_telemetry_save_path_finish();
		assert(hw_telemetry_save_path_pump(1000));
		struct async_wire_capture capture = {0};
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
		assert(!strstr(capture.bytes, "aggregation"));
		/* finish never silences a per-operation profile's rows */
		hw_telemetry_save_path_note("region_stat", 25, stats, cache);
		row = hw_telemetry_test_async_sender_peek();
		assert(row && !strstr(row, "aggregation"));
		assert(hw_telemetry_test_async_sender_drops() == 1);
		hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
	}
	puts("PASS save-path unpaced profiles: per-operation rows and drop accounting unchanged");
}

static uint32_t path_writer_done;
static void* path_writer(void* unused) {
	(void)unused;
	uint32_t stats[3] = {0}; unsigned cache[3] = {1, 0, 533};
	for(unsigned i = 1; i <= 10000; i++) {
		stats[2] = i * 25; cache[1] = i;
		hw_telemetry_save_path_note("region_stat", 25, stats, cache);
	}
	__atomic_store_n(&path_writer_done, 1, __ATOMIC_RELEASE);
	return NULL;
}

static unsigned path_word(const char* line, const char* key) {
	const char* at = strstr(line, key); assert(at);
	return (unsigned)strtoul(at + strlen(key), NULL, 10);
}

static void save_path_concurrent(const char* profile) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull", .pull = true,
		.port = 39017, .run_id = "path_concurrent", .profile = profile};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	path_writer_done = 0;
	struct thread writer; assert(thread_create(&writer, path_writer, NULL, 64));
	unsigned last_count = 0, now = 0;
	for(;;) {
		bool done = __atomic_load_n(&path_writer_done, __ATOMIC_ACQUIRE) != 0;
		if(done) hw_telemetry_save_path_finish();
		bool drained = hw_telemetry_save_path_pump(now);
		now += 250;
		const char* line = hw_telemetry_test_async_sender_peek();
		if(line) {
			unsigned count = path_word(line, "\"operations\":");
			assert(count >= last_count && count <= 10000);
			assert(path_word(line, "\"span_total_us\":") == count * 25);
			assert(path_word(line, "\"total_us\":") == count * 25);
			assert(path_word(line, "\"cache_hits\":") == count);
			assert(path_word(line, "\"span_max_us\":") == 25);
			last_count = count;
			struct async_wire_capture capture = {0};
			assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
		}
		if(done && drained) break;
	}
	thread_join(&writer);
	assert(last_count == 10000 && hw_telemetry_test_async_sender_drops() == 0);
	hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
	printf("PASS %s save-path concurrent writer: 10000 operations, coherent snapshots, zero drops\n",
		profile);
}

static void test_save_path_concurrent(void) {
	save_path_concurrent("split_offer_piston_2m");
	save_path_concurrent("host_vehicle_smoke_8m");
}

static void test_carve_attrib_async_sender_e2e(void) {
	enum { CARVE_ATTRIB_MAX = 1961, RUN_ID_ENVELOPE_GROWTH = 15 };
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "e2e", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();

	char attribution[CARVE_ATTRIB_MAX + 1];
	const char* prefix = "{\"event\":\"carve_attrib\",\"frame\":1,\"pad\":\"";
	size_t prefix_len = strlen(prefix);
	memcpy(attribution, prefix, prefix_len);
	memset(attribution + prefix_len, 'x', CARVE_ATTRIB_MAX - prefix_len - 2);
	attribution[CARVE_ATTRIB_MAX - 2] = '"';
	attribution[CARVE_ATTRIB_MAX - 1] = '}';
	attribution[CARVE_ATTRIB_MAX] = '\0';
	assert(strlen(attribution) == CARVE_ATTRIB_MAX);

	/* Three low-priority frame records fill only the observer allowance. */
	for(uint32_t frame = 1; frame <= 3; frame++) {
		hw_telemetry_note_frame(frame);
		assert(hw_telemetry_emit_observer(attribution));
	}
	hw_telemetry_note_frame(4);
	assert(!hw_telemetry_emit_observer(attribution));
	assert(hw_telemetry_test_async_sender_drops() == 1);

	/* The heartbeat takes the ring's PRIORITY LANE (2026-09-07 starvation
	 * fix), so it is admitted with the FIFO already full and is drained
	 * FIRST -- ahead of the three queued observer records rather than behind
	 * them. That ordering is the whole point: on the real Wii the sender's
	 * drain rate fell below the observer offer rate and a FIFO-ordered
	 * heartbeat went stale while the game itself ran at 61 fps. */
	struct hw_telemetry_heartbeat hb = {.tick = 4};
	hw_telemetry_emit_heartbeat(&hb);
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 4);
	assert(hw_telemetry_test_async_sender_drops() == 1);

	char expected[CARVE_ATTRIB_MAX + RUN_ID_ENVELOPE_GROWTH + 1];
	int n = snprintf(expected, sizeof(expected), "%.*s,\"run_id\":\"e2e\"}",
		CARVE_ATTRIB_MAX - 1, attribution);
	assert(n == CARVE_ATTRIB_MAX + RUN_ID_ENVELOPE_GROWTH);
	assert(capture.size > sizeof(expected));
	char* first_break = strchr(capture.bytes, '\n');
	assert(first_break);
	*first_break = '\0';
	assert(strstr(capture.bytes, "\"event\":\"heartbeat\""));
	*first_break = '\n';
	const char* after_hb = first_break + 1;
	assert(!memcmp(after_hb, expected, (size_t)n));
	assert(after_hb[n] == '\n');
	unsigned carve_records = 0, heartbeat_records = 0;
	for(char* line = capture.bytes; line && *line;) {
		char* next = strchr(line, '\n');
		assert(next);
		*next = '\0';
		if(strstr(line, "\"event\":\"carve_attrib\"")) carve_records++;
		if(strstr(line, "\"event\":\"heartbeat\"")) heartbeat_records++;
		line = next + 1;
	}
	assert(carve_records == 3 && heartbeat_records == 1);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS carve_attrib async sender E2E: intact 1961-byte source record, one counted observer drop, heartbeat reserved");
}

/* Deliverable 3 (2026-09-07 sender-starvation brief). Model the real-Wii
 * failure directly: the priority-40 sender was scheduled a handful of times
 * per second during the two-anchor reload while the carve observer offered
 * ~12 records/s, so the FIFO stood full and the heartbeat -- FIFO-ordered
 * behind that observer traffic -- reached the collector every few seconds at
 * best. tel_fail was 0 throughout (no socket ever failed) and the game kept
 * rendering at 61 fps, which is exactly why the stale-heartbeat rule fired
 * on a live console.
 *
 * The contract this pins:
 *   (i)   one heartbeat is delivered every simulated second REGARDLESS of the
 *         observer load, and it is the FIRST record off the wire each second;
 *   (ii)  observer records that do not fit are refused and COUNTED, never
 *         queued ahead of a heartbeat;
 *   (iii) no producer call blocks -- every publish returns a verdict in the
 *         same call, so main never waits on the sender.
 * Phase 2 tightens the sender to ONE record per second, the harshest rate at
 * which a 1 Hz heartbeat can still be honoured at all. */
static void test_sender_starvation_heartbeat_priority(void) {
	enum { SECONDS = 30, OBSERVERS_PER_SECOND = 12 };
	static const unsigned drain_budget[2] = {5, 1};
	static const unsigned expected_observers[2] = {3, 0};
	for(unsigned phase = 0; phase < 2; phase++) {
		struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
			.port = 39017, .run_id = "starve", .profile = "split_anchor_6m"};
		assert(hw_telemetry_init(&cfg));
		hw_telemetry_test_async_sender_begin();

		unsigned refused = 0, heartbeats = 0, observers = 0;
		for(unsigned second = 0; second < SECONDS; second++) {
			/* Adversarial order: the observer burst fills the FIFO FIRST, so
			 * the heartbeat is always published into an already-full ring. */
			for(unsigned i = 0; i < OBSERVERS_PER_SECOND; i++) {
				char record[128];
				snprintf(record, sizeof(record),
					"{\"event\":\"carve_tenant\",\"t\":\"mesher\",\"s\":%u,"
					"\"i\":%u}", second, i);
				/* (iii) returns a verdict in-call, never blocks. */
				if(!hw_telemetry_emit_observer(record))
					refused++;
			}
			struct hw_telemetry_heartbeat hb = {.tick = second};
			hw_telemetry_emit_heartbeat(&hb);

			struct async_wire_capture capture = {0};
			hw_telemetry_test_async_sender_drain_n(async_wire_send, &capture,
				drain_budget[phase]);
			unsigned second_heartbeats = 0, second_observers = 0;
			bool first = true;
			for(char* line = capture.bytes; line && *line;) {
				char* next = strchr(line, '\n');
				assert(next);
				*next = '\0';
				if(strstr(line, "\"event\":\"heartbeat\"")) {
					second_heartbeats++;
					assert(first); /* (i) heartbeat first, every second */
				} else {
					assert(strstr(line, "\"event\":\"carve_tenant\""));
					second_observers++;
				}
				first = false;
				line = next + 1;
			}
			assert(second_heartbeats == 1);
			assert(second_observers == expected_observers[phase]);
			heartbeats += second_heartbeats;
			observers += second_observers;
		}
		assert(heartbeats == SECONDS);
		assert(observers == SECONDS * expected_observers[phase]);
		/* (ii) every unadmitted observer record is counted, exactly once.
		 * Phase 0 (5/s): the FIFO empties every second, so 3 of 12 are
		 * admitted each second -> 30 * 9 = 270 refusals and nothing resident.
		 * Phase 1 (1/s): the sender only ever gets to the heartbeat, so the
		 * 3 admitted in the first second stay queued forever and every later
		 * offer is refused -> 9 + 29 * 12 = 357 refusals, 3 resident, 0
		 * delivered. Observer loss is the DESIGNED outcome of a sender that
		 * slow; the heartbeat is what may not be lost. */
		static const unsigned expected_refusals[2] = {270, 357};
		assert(refused == expected_refusals[phase]);
		assert(refused + observers + (phase ? 3u : 0u)
			   == SECONDS * OBSERVERS_PER_SECOND);
		assert(hw_telemetry_test_async_sender_drops() == refused);

		struct hw_telemetry_sender_stats stats;
		hw_telemetry_sender_stats_take(&stats);
		assert(stats.drops == refused);
		/* The lane never had to supersede an undelivered heartbeat: the
		 * sender, however slow, always drained it inside its own second. */
		assert(stats.hb_replaced == 0);
		/* 3 FIFO records (one slot stays reserved from observers) + lane. */
		assert(stats.occupancy_max == 4);
		assert(stats.sends == heartbeats + observers);
		hw_telemetry_sender_stats_take(&stats);
		assert(!stats.sends && !stats.iterations); /* windowed: take resets */
		hw_telemetry_test_async_sender_end();
		hw_telemetry_shutdown();
	}
	puts("PASS sender starvation: a 5/s and a 1/s sender both deliver every "
		 "1 Hz heartbeat first under a 12/s observer load; refusals counted, "
		 "producers never block");
}

/* BOUNDED SENDS (2026-09-08). The 2026-09-07 real-Wii split_anchor_6m runs
 * died with tel_smax_us climbing 17 -> 48 -> 166 ms and tel_it falling
 * 142 -> 11 -> 0: the sender sat INSIDE one blocking net_send for longer than
 * a whole heartbeat window while the server thread held IOS IPC in a libfat
 * fsync. This drives the production sender path (ring -> sender_drain_one ->
 * send_line_with) against a clock and a writability gate the test owns, and
 * proves the two properties the fix claims:
 *   (1) a socket that never becomes writable costs the sender at most
 *       HW_TELEMETRY_SEND_DEADLINE_MS per line, and the line is abandoned --
 *       not retried, and NOT charged to the transient-failure strikes that
 *       exist to detect a dead link;
 *   (2) a send that parks mid-line (the stub burns 2 s inside one 1 KiB
 *       chunk, exactly what net_send did on hardware) still delivers that
 *       line WHOLE (TELCUT 2026-11-12: a row arrives whole or not at all,
 *       never cut), and the next line -- the heartbeat, on its own lane --
 *       still reaches the wire inside the collector's 5 s stale limit.
 * The residual this test also pins honestly: the chunk already handed to
 * the transport cannot be cancelled, so its 2 s IS spent. The deadline only
 * refuses to START a line; once its first byte is out, the line finishes. */
static uint64_t s_gate_clock_ms;
static bool s_gate_blocked;
static uint32_t s_gate_stall_ms;
static unsigned s_gate_polls;
static unsigned s_gate_poll_timeouts;
/* >0: time out exactly this many more polls, then report writable. */
static unsigned s_gate_block_polls;

static int deadline_gate_ready(void* user, uint32_t timeout_ms) {
	(void)user;
	s_gate_polls++;
	if(!s_gate_blocked && !s_gate_block_polls)
		return 1; /* writable */
	if(s_gate_block_polls)
		s_gate_block_polls--;
	/* IOS honours net_poll's own timeout whether or not the socket ever
	 * becomes writable: the wait costs exactly the deadline. */
	s_gate_clock_ms += timeout_ms;
	s_gate_poll_timeouts++;
	return 0;
}

static uint64_t deadline_gate_now(void* user) {
	(void)user;
	return s_gate_clock_ms;
}

static int deadline_wire_send(const char* data, size_t len, void* user) {
	struct async_wire_capture* capture = user;
	assert(capture->size + len < sizeof(capture->bytes));
	memcpy(capture->bytes + capture->size, data, len);
	capture->size += len;
	capture->bytes[capture->size] = '\0';
	/* One chunk parked inside the transport, then never again for this run. */
	s_gate_clock_ms += s_gate_stall_ms;
	s_gate_stall_ms = 0;
	return (int)len;
}


/* B12 SA6 wire index 1629: a 251 ms first send lost update_worst after
 * exactly 1024 bytes. Rebuild every surviving byte with the real formatter;
 * the missing suffix values are synthetic, not recovered hardware data. */
static void test_update_worst_sender(void) {
	struct hw_update_window w = {.sequence = 297, .window_us = 1010973,
		.updates = 21, .worst = {.sequence = 7121, .elapsed_us = 78418,
		.deadline_us = 50000, .overrun_us = 28418, .phase_start = 12,
		.phase_end = 22, .span_us = {24861, 0, 0, 53515, 0, 0, 2, 40, 0, 0}},
		.dispatch = {{.count = 11, .sum_us = 143453, .max_us = 22157}},
		.elapsed = {.count = 21, .sum_us = 566930, .max_us = 78418},
		.slack = {.count = 21, .sum_us = 511488, .max_us = 40783},
		.overrun = {.count = 21, .sum_us = 28418, .max_us = 28418}};
	w.worst.cost[HW_UC_LOAD][0][0] = (struct hw_update_cost){2, 6744, 3395};
	w.worst.cost[HW_UC_MISS][0][0] = (struct hw_update_cost){1, 45, 45};
	w.worst.cost[HW_UC_SAVE][0][0] = (struct hw_update_cost){4, 53212, 19774};
	w.worst.cost[HW_UC_PROVIDER][0][0] = (struct hw_update_cost){10, 21327, 10676};
	w.dispatch[0].bucket[6] = 11;
	w.elapsed.bucket[8] = 21;
	w.slack.bucket[7] = 21;
	w.overrun.bucket[6] = 21;
	static const char b12_prefix[] =
		"{\"event\":\"update_worst\",\"v\":1,\"run_id\":\"b12_sa6_s12345\",\"profile\":\"split_actions_6m\",\"build_id\":"
		"\"be30ac9_11.09\",\"up_ms\":847531551504,\"window_seq\":297,\"window_us\":1010973,\"updates\":21,\"update_s"
		"eq\":7121,\"elapsed_us\":78418,\"deadline_us\":50000,\"slack_us\":0,\"overrun_us\":28418,\"host_start_dim\""
		":0,\"host_end_dim\":0,\"phase_start\":12,\"phase_end\":22,\"reason\":0,\"exclusive_us\":{\"residual\":24861,"
		"\"checkpoint\":0,\"light_trial\":0,\"save_loop\":53515,\"region_sync\":0,\"batch_end\":0,\"epilogue\":2,\"io_"
		"wait\":40,\"region_close\":0,\"fsync\":0},\"costs\":[{\"n\":\"load_disk\",\"slot\":0,\"dim\":0,\"c\":2,\"sum_us\":6"
		"744,\"max_us\":3395},{\"n\":\"load_miss\",\"slot\":0,\"dim\":0,\"c\":1,\"sum_us\":45,\"max_us\":45},{\"n\":\"save\","
		"\"slot\":0,\"dim\":0,\"c\":4,\"sum_us\":53212,\"max_us\":19774},{\"n\":\"provider\",\"slot\":0,\"dim\":0,\"c\":10,\"s"
		"um_us\":21327,\"max_us\":10676}],\"window_costs\":[{\"n\":\"dispatch_ow\",\"c\":11,\"sum_us\":143453,\"max_us\""
		":22157,\"p99_us\":33400},{\"n\":\"tail_elapsed\",\"c\":21,\"sum_us\":566930,\"max_us\":78418,\"p99_us\":100000"
		"},{\"n\":\"tail_slack\",\"c\":21,\"sum_us\":511488,\"max_us\":40783,\"p99_u";
	char row[8192];
	size_t n = hw_telemetry_format_update_worst(row, sizeof row,
		"b12_sa6_s12345", "split_actions_6m", "be30ac9_11.09", 847531551504ull, &w);
	assert(n > 1024 && n < sizeof row && sizeof b12_prefix - 1 == 1024);
	assert(!memcmp(row, b12_prefix, sizeof b12_prefix - 1));
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "sa6"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now, NULL);
	s_gate_clock_ms = 0; s_gate_blocked = false; s_gate_block_polls = 0;
	for(unsigned maximal = 0; maximal < 2; maximal++) {
		if(maximal) {
			memset(&w, 0xff, sizeof w);
			struct hw_chunk_cost_hist* hist[] = {&w.dispatch[0], &w.dispatch[1],
				&w.elapsed, &w.slack, &w.overrun};
			for(unsigned h = 0; h < sizeof hist / sizeof hist[0]; h++) {
				memset(hist[h]->bucket, 0, sizeof hist[h]->bucket);
				hist[h]->bucket[HW_CC_BUCKETS - 1] = UINT32_MAX;
			}
			char id[64]; memset(id, 1, sizeof id - 1); id[sizeof id - 1] = 0;
			n = hw_telemetry_format_update_worst(row, sizeof row, id, id, id, UINT64_MAX, &w);
		}
		/* Same suppression suffix appended by the producer, at maximum width. */
		int extra = snprintf(row + n - 1, sizeof row - n + 1,
			",\"suppressed_n\":%llu,\"suppressed_max_us\":%u}",
			(unsigned long long)UINT64_MAX, UINT32_MAX);
		assert(extra > 0 && (size_t)extra < sizeof row - n + 1);
		n += (size_t)extra - 1;
		assert(n == strlen(row) && n + 1 < HW_TELEMETRY_HEARTBEAT_LINE_SIZE);
		struct async_wire_capture wire = {0};
		assert(hw_telemetry_test_async_sender_publish(row));
		assert(!strcmp(hw_telemetry_test_async_sender_peek(), row));
		s_gate_stall_ms = 251;
		unsigned sent = hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire, 1);
		printf("SA6 delayed first chunk: sent=%u expected=%zu wire=%zu\n", sent, n + 1, wire.size);
		fflush(stdout);
		assert(sent == 1);
		assert(wire.size == n + 1 && !memcmp(row, wire.bytes, n) && wire.bytes[n] == '\n');
		struct hw_telemetry_sender_stats stats;
		hw_telemetry_sender_stats_take(&stats);
		assert(stats.write_timeouts == 0 && !hw_telemetry_tel_fail_count());
		const char* fixture = getenv("CW_SA6_WIRE_FIXTURE");
		if(fixture) {
			FILE* f = fopen(fixture, maximal ? "ab" : "wb"); assert(f);
			assert(fwrite(wire.bytes, 1, wire.size, f) == wire.size && !fclose(f));
		}
	}
	assert(hw_telemetry_line_is_critical("{\"event\":\"update_worst\",\"v\":1}"));
	assert(!hw_telemetry_line_is_critical("{\"event\":\"update_worstx\",\"v\":1}"));
	assert(!hw_telemetry_line_is_critical("{\"event\":\"update_worst\"}"));
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
	puts("PASS SA6 B12 prefix and saturated formatter: complete byte-identical JSON+LF after 251 ms");
}

static unsigned s_sa6_send_calls;
static int sa6_slow_short_send(const char* data, size_t len, void* user) {
	assert(len);
	s_sa6_send_calls++;
	s_gate_stall_ms = 251;
	return deadline_wire_send(data, 1, user);
}

/* Evidence must finish even when successful writes take more than one second. */
static void test_critical_completion_after_long_stall(void) {
	const char* rows[] = {"{\"event\":\"heartbeat\",\"tick\":1}",
		"{\"event\":\"update_worst\",\"v\":1}",
		"{\"event\":\"anchor_frames\",\"v\":1}",
		"{\"event\":\"profile_done\",\"v\":1}",
		"{\"event\":\"mem2_census\",\"v\":1}",
		"{\"event\":\"perf_survival_guard\",\"v\":1}"};
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now, NULL);
	s_gate_blocked = false; s_gate_block_polls = 0;
	for(unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		struct hw_telemetry_send_fail_state failure = {0};
		struct async_wire_capture wire = {0};
		s_gate_clock_ms = 0; s_sa6_send_calls = 0;
		bool sent = hw_telemetry_test_send_line_with_gate(rows[i],
			sa6_slow_short_send, &wire, &failure);
		printf("SA6 slow evidence: sent=%u expected=%zu wire=%zu elapsed_ms=%llu\n",
			(unsigned)sent, strlen(rows[i]) + 1, wire.size,
			(unsigned long long)s_gate_clock_ms);
		fflush(stdout);
		assert(sent && s_gate_clock_ms > 1000);
		assert(s_sa6_send_calls == strlen(rows[i]) + 1);
		assert(wire.size == strlen(rows[i]) + 1);
		assert(!memcmp(wire.bytes, rows[i], strlen(rows[i])));
		assert(wire.bytes[strlen(rows[i])] == '\n');
		assert(!failure.resync && !failure.fail_count && !failure.quiesced);
	}
	/* A maximum-sized heartbeat must also finish after one >1 s syscall,
	 * including when that syscall is the preceding framing-resync LF. */
	char heartbeat[HW_TELEMETRY_HEARTBEAT_LINE_SIZE + 1];
	const char* prefix = "{\"event\":\"heartbeat\",\"pad\":\"";
	size_t n = sizeof heartbeat - 1;
	memcpy(heartbeat, prefix, strlen(prefix));
	memset(heartbeat + strlen(prefix), 'x', n - strlen(prefix) - 2);
	memcpy(heartbeat + n - 2, "\"}", 3);
	for(unsigned resync = 0; resync < 2; resync++) {
		struct hw_telemetry_send_fail_state failure = {.resync = resync != 0};
		struct async_wire_capture wire = {0};
		s_gate_clock_ms = 0; s_gate_stall_ms = 1001;
		assert(hw_telemetry_test_send_line_with_gate(heartbeat,
			deadline_wire_send, &wire, &failure));
		assert(s_gate_clock_ms == 1001 && wire.size == n + 1 + resync);
		assert(!resync || wire.bytes[0] == '\n');
		assert(!memcmp(wire.bytes + resync, heartbeat, n));
		assert(wire.bytes[n + resync] == '\n');
		assert(!failure.resync && !failure.fail_count && !failure.quiesced);
		printf("SA6 long heartbeat: body=%zu resync=%u elapsed_ms=1001 complete\n", n, resync);
	}
	struct hw_telemetry_sender_stats stats;
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 0);
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end();
	puts("PASS critical evidence: complete byte-identical body/LF after >1 s, no deadline abandonment");
}

static void test_bounded_send_deadline_keeps_heartbeat_alive(void) {
	enum { SECONDS = 8, OBSERVERS_PER_SECOND = 12, STALE_LIMIT_MS = 5000,
		   BLOCKED_FROM = 2, BLOCKED_TO = 3, STALL_SECOND = 5,
		   STALL_MS = 2000, PADDED = 1500, SEND_COST_MS = 10 };
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "deadline", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now,
									NULL);
	s_gate_clock_ms = 0;
	s_gate_blocked = false;
	s_gate_stall_ms = 0;
	s_gate_polls = 0;
	s_gate_poll_timeouts = 0;
	s_gate_block_polls = 0;

	static struct async_wire_capture wire;
	memset(&wire, 0, sizeof(wire));
	struct hw_telemetry_sender_stats stats;
	hw_telemetry_sender_stats_take(&stats); /* start the window clean */
	uint64_t last_heartbeat_ms = 0, max_gap_ms = 0, worst_wait_ms = 0;
	unsigned heartbeats = 0, abandoned = 0, stalls_armed = 0, midline = 0;
	char stalled_id[64] = {0};

	for(unsigned second = 0; second < SECONDS; second++) {
		s_gate_blocked = second >= BLOCKED_FROM && second <= BLOCKED_TO;
		for(unsigned i = 0; i < OBSERVERS_PER_SECOND; i++) {
			/* One padded record per second is larger than the 1 KiB send
			 * chunk, so a mid-line abandonment is observable at all. */
			char record[PADDED + 1];
			int n = snprintf(record, sizeof(record),
				"{\"event\":\"carve_tenant\",\"id\":\"s%ui%u\",\"pad\":\"",
				second, i);
			assert(n > 0 && (size_t)n < sizeof(record));
			size_t pad = i == 0 ? PADDED - (size_t)n - 3 : 8;
			memset(record + n, 'x', pad);
			memcpy(record + n + pad, "\"}", 3);
			(void)hw_telemetry_emit_observer(record);
		}
		struct hw_telemetry_heartbeat hb = {.tick = second};
		hw_telemetry_emit_heartbeat(&hb);

		uint64_t second_end = (uint64_t)(second + 1) * 1000u;
		unsigned attempts = 0;
		while(s_gate_clock_ms < second_end) {
			/* Arm the 2 s park on the SECOND line of that second, i.e. after
			 * the heartbeat has already taken its priority-lane turn: the
			 * point being proven is that a parked OBSERVER line does not
			 * take the heartbeat with it. */
			if(second == STALL_SECOND && attempts == 1 && !stalls_armed) {
				s_gate_stall_ms = STALL_MS;
				stalls_armed++;
			}
			attempts++;
			uint64_t before = s_gate_clock_ms;
			size_t wire_before = wire.size;
			unsigned sent = hw_telemetry_test_async_sender_drain_n(
				deadline_wire_send, &wire, 1);
			hw_telemetry_sender_stats_take(&stats);
			if(!stats.sends)
				break; /* ring empty: the sender would sleep, not spin */
			uint64_t waited = s_gate_clock_ms - before;
			if(waited > worst_wait_ms)
				worst_wait_ms = waited;
			if(sent) {
				if(waited >= STALL_MS && !stalled_id[0]) {
					/* The parked line (two chunks): delivered whole, once. */
					const char* id = strstr(wire.bytes + wire_before, "\"id\":\"");
					assert(id && wire.size - wire_before > 1024);
					assert(!strcmp(wire.bytes + wire.size - 3, "\"}\n"));
					size_t idn = strcspn(id + 6, "\"");
					assert(idn && idn < sizeof(stalled_id));
					memcpy(stalled_id, id + 6, idn);
					stalled_id[idn] = '\0';
				}
				s_gate_clock_ms += SEND_COST_MS;
				if(strstr(wire.bytes + wire_before, "\"event\":\"heartbeat\"")) {
					uint64_t gap = s_gate_clock_ms - last_heartbeat_ms;
					if(gap > max_gap_ms)
						max_gap_ms = gap;
					last_heartbeat_ms = s_gate_clock_ms;
					heartbeats++;
				}
			} else {
				abandoned++;
				/* An abandoned line put no body byte on the wire (TELCUT):
				 * a line is refused before its first byte or finished. */
				if(wire.size > wire_before)
					midline++;
			}
		}
		if(s_gate_clock_ms < second_end)
			s_gate_clock_ms = second_end;
	}
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);

	/* (1) The deadline is the only wait a closed socket can cost, and the
	 * only wait longer than it is the single chunk the transport had already
	 * accepted (2 s), which nothing in this process can cancel. */
	assert(worst_wait_ms == STALL_MS);
	/* 2026-09-26 (telreliable): the heartbeat now retries a timed-out poll
	 * up to HW_TELEMETRY_CRITICAL_POLL_TRIES times while its framing is
	 * clean, so in a fully blocked second it takes the whole second and the
	 * observers behind it are refused at admission instead -- at least one
	 * abandonment per blocked second, never a lost-then-silent stream. */
	assert(abandoned >= BLOCKED_TO - BLOCKED_FROM + 1);
	/* (2) The heartbeat never went stale: the blocked window abandons lines,
	 * it does not stop the stream, and no heartbeat waited 5 s for its turn. */
	assert(heartbeats >= 4);
	assert(max_gap_ms < STALE_LIMIT_MS);
	/* (3) Abandonment is counted as such -- never as a transport failure, so
	 * the four-strike transient quiesce is untouched and the stream lives. */
	hw_telemetry_sender_stats_take(&stats);
	/* Every timed-out poll (the heartbeat's retries included) is counted --
	 * nothing else: the parked observer line was finished, never cut. */
	assert(midline == 0);
	assert(stats.write_timeouts == s_gate_poll_timeouts);
	assert(hw_telemetry_tel_fail_count() == 0);
	assert(!hw_telemetry_quiesced());
	/* (4) The parked record is NEVER resent (the 4096 duplicate trap): its
	 * id appears exactly once on the whole wire. */
	assert(stalled_id[0]);
	unsigned occurrences = 0;
	for(const char* p = strstr(wire.bytes, stalled_id); p;
		p = strstr(p + 1, stalled_id))
		occurrences++;
	assert(occurrences == 1);
	/* (5) ESCAPE HATCH. No PC test can prove IOS reports POLLOUT the way this
	 * gate assumes, so a gate that never opens must not be able to kill the
	 * stream: after HW_TELEMETRY_SEND_GATE_STRIKES consecutive abandonments
	 * with no successful line in between it disarms itself and the sender
	 * reverts to its pre-deadline blocking behaviour. Drive exactly that -- a
	 * permanently closed gate -- and require records to flow again. */
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now,
									NULL);
	s_gate_blocked = true;
	unsigned struck = 0, recovered = 0;
	for(unsigned i = 0; i < 24; i++) {
		char record[64];
		snprintf(record, sizeof(record),
			"{\"event\":\"carve_tenant\",\"id\":\"strike%u\"}", i);
		if(!hw_telemetry_emit_observer(record))
			continue;
		struct async_wire_capture strike = {0};
		if(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &strike,
												  1))
			recovered++;
		else
			struck++;
	}
	assert(struck == 20 && recovered);
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	printf("PASS bounded sends: %u lines abandoned at the %u ms deadline "
		   "(worst single wait %u ms = the one chunk already inside the "
		   "transport; that line delivered whole, once), %u heartbeats "
		   "delivered, worst heartbeat gap %u ms < %u ms stale limit, "
		   "tel_fail 0, no line cut; a "
		   "gate that never opens disarms after 20 strikes and the stream "
		   "returns to its blocking behaviour\n",
		   abandoned, (unsigned)HW_TELEMETRY_SEND_DEADLINE_MS,
		   (unsigned)worst_wait_ms, heartbeats, (unsigned)max_gap_ms,
		   (unsigned)STALE_LIMIT_MS);
}

/* Y:a:3093/3095: a complete census body can be accepted by the next
 * record's resync LF even though the sender charged its own LF as timeout. */
static void test_observer_body_completion(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "newline"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now, NULL);
	s_gate_clock_ms = 0; s_gate_blocked = false; s_gate_block_polls = 0;
	s_gate_stall_ms = 255;
	struct async_wire_capture capture = {0};
	const char* row = "{\"event\":\"service_observer\",\"seq\":1,\"states\":[]}";
	assert(hw_telemetry_emit_service_observer(row));
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &capture, 1) == 1);
	assert(capture.size && capture.bytes[capture.size-1] == '\n');
	struct hw_telemetry_sender_stats stats; hw_telemetry_sender_stats_take(&stats);
	assert(!stats.write_timeouts && !hw_telemetry_tel_fail_count());
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
	puts("PASS complete observer JSON gets one trailing LF despite body-completion deadline");
}
static void test_y_census_body_completion(const char* path) {
	FILE* f = fopen(path, "rb"); assert(f);
	char row[HW_TELEMETRY_HEARTBEAT_LINE_SIZE]; bool found = false;
	while(fgets(row, sizeof row, f)) if(strstr(row, "\"seq\":2463,")) { found = true; break; }
	assert(!fclose(f) && found);
	size_t n = strlen(row); while(n && (row[n-1] == '\n' || row[n-1] == '\r')) row[--n] = 0;
	assert(n < 1024); /* The real Y census is one body chunk + LF. */
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now, NULL);
	s_gate_clock_ms = 0; s_gate_blocked = false; s_gate_block_polls = 0;
	s_gate_stall_ms = 501; /* Y:a:3119 tel_xmax_us=501191, tel_wto=1. */
	struct async_wire_capture capture = {0}; struct hw_telemetry_send_fail_state failure = {0};
	assert(hw_telemetry_test_send_line_with_gate(row, deadline_wire_send, &capture, &failure));
	assert(capture.size == n+1 && !memcmp(row, capture.bytes, n) && capture.bytes[n] == '\n');
	assert(!failure.resync && !failure.fail_count);
	printf("%s", capture.bytes);
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL); hw_telemetry_test_async_sender_end();
	puts("PASS verbatim SHA-pinned Y:a:3093 body, one LF, no false drop or replay");
}

/* EVIDENCE LINES ARE NEVER ABANDONED MID-LINE (2026-09-26, telreliable).
 * Reproduces the G4 real-Wii split_play_8m false FAIL: one net_send chunk of
 * a multi-KiB heartbeat took 255 ms inside IOS (tel_xmax_us=255065) and the
 * 250 ms per-line deadline, expiring between chunks, abandoned the heartbeat
 * after 1 KiB was already on the wire -- tel_wto 0->1, tick N missing on the
 * host, 60 anchor frame times gone. Proves, on the production sender path
 * (ring -> sender_drain_one -> send_line_with):
 *   (1) the same stall now costs the heartbeat nothing: the whole line and its
 *       newline reach the wire exactly once, tel_wto does not move;
 *   (2) anchor_frames gets the same treatment;
 *   (3) an OBSERVER line under the identical stall is now also delivered
 *       whole (TELCUT 2026-11-12: the deadline refuses only a line's START,
 *       never cuts one; tel_wto unchanged);
 *   (4) a heartbeat whose writability poll times out BEFORE any byte is
 *       retried (clean framing) and delivered once the socket opens, each
 *       timed-out poll counted; and it gives up after exactly
 *       HW_TELEMETRY_CRITICAL_POLL_TRIES polls with nothing on the wire, so
 *       the worst sender wait for one evidence line stays bounded. */
static unsigned count_substr(const char* hay, const char* needle) {
	unsigned n = 0;
	for(const char* p = strstr(hay, needle); p; p = strstr(p + 1, needle))
		n++;
	return n;
}

static void test_critical_lines_survive_midline_stall(void) {
	enum { G4_STALL_MS = 255 };
	/* Classification: exact record prefixes only. */
	assert(hw_telemetry_line_is_critical(
		"{\"event\":\"heartbeat\",\"run_id\":\"x\"}"));
	assert(hw_telemetry_line_is_critical(
		"{\"event\":\"anchor_frames\",\"run_id\":\"x\"}"));
	assert(hw_telemetry_line_is_critical(
		"{\"event\":\"profile_done\",\"run_id\":\"x\"}"));
	assert(hw_telemetry_line_is_critical(
		"{\"event\":\"perf_survival_guard\",\"heartbeat_tick\":2}"));
	assert(!hw_telemetry_line_is_critical(
		"{\"event\":\"perf_survival_guardx\",\"heartbeat_tick\":2}"));
	assert(!hw_telemetry_line_is_critical(
		"{\"event\":\"carve_tenant\",\"id\":1}"));
	assert(!hw_telemetry_line_is_critical(
		"{\"event\":\"heartbeatx\",\"id\":1}"));
	assert(!hw_telemetry_line_is_critical(
		"{\"event\":\"boot\",\"heartbeat\":1}"));
	assert(!hw_telemetry_line_is_critical(""));
	assert(!hw_telemetry_line_is_critical(NULL));

	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39018, .run_id = "critical", .profile = "split_play_8m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now,
									NULL);
	s_gate_clock_ms = 0;
	s_gate_blocked = false;
	s_gate_polls = 0;
	s_gate_poll_timeouts = 0;
	s_gate_block_polls = 0;
	struct hw_telemetry_sender_stats stats;
	hw_telemetry_sender_stats_take(&stats);

	/* (1) The G4 heartbeat: anchor block + 60 frame samples, several KiB. */
	static struct hw_telemetry_heartbeat hb;
	memset(&hb, 0, sizeof(hb));
	hb.tick = 133;
	hb.anchor.enabled = true;
	hb.anchor.separation = 96;
	hb.anchor.measuring = true;
	hb.anchor.frame_count = 60;
	hb.anchor.frame_total = 6883;
	for(unsigned j = 0; j < 60; j++)
		hb.anchor.frame_us[j] = 16666u + j;
	hw_telemetry_emit_heartbeat(&hb);
	static struct async_wire_capture wire;
	memset(&wire, 0, sizeof(wire));
	s_gate_stall_ms = G4_STALL_MS; /* first chunk parks 255 ms */
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire,
												  1) == 1);
	assert(wire.size > 2 * 1024); /* genuinely multi-chunk */
	assert(wire.bytes[wire.size - 1] == '\n');
	assert(!strncmp(wire.bytes, "{\"event\":\"heartbeat\",", 21));
	assert(strstr(wire.bytes, "\"tick\":133,"));
	assert(strstr(wire.bytes, ",16725]")); /* the last frame sample */
	assert(count_substr(wire.bytes, "\"event\":\"heartbeat\"") == 1);
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 0);

	/* (2) anchor_frames (256 samples, > 1 chunk) under the same stall. */
	hb.anchor.frame_count = HW_ANCHOR_FRAME_CAP;
	for(unsigned j = 0; j < HW_ANCHOR_FRAME_CAP; j++)
		hb.anchor.frame_us[j] = 1000000u + j;
	assert(hw_telemetry_emit_anchor_frames(&hb.anchor));
	memset(&wire, 0, sizeof(wire));
	s_gate_stall_ms = G4_STALL_MS;
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire,
												  1) == 1);
	assert(wire.size > 1024 && wire.bytes[wire.size - 1] == '\n');
	assert(!strncmp(wire.bytes, "{\"event\":\"anchor_frames\",", 25));
	assert(strstr(wire.bytes, ",1000255]}"));
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 0);

	/* (3) An observer line under the identical stall: delivered whole
	 * (TELCUT), not cut after one chunk; tel_wto unchanged. */
	char record[2048];
	int n = snprintf(record, sizeof(record),
					 "{\"event\":\"carve_tenant\",\"id\":\"crit\",\"pad\":\"");
	assert(n > 0);
	memset(record + n, 'x', 1500);
	memcpy(record + n + 1500, "\"}", 3);
	assert(hw_telemetry_emit_observer(record));
	memset(&wire, 0, sizeof(wire));
	s_gate_stall_ms = G4_STALL_MS;
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire,
												  1) == 1);
	assert(wire.size > 1024 && wire.bytes[wire.size - 1] == '\n');
	assert(!strcmp(wire.bytes + wire.size - 3, "\"}\n"));
	assert(count_substr(wire.bytes, "\"id\":\"crit\"") == 1);
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 0);

	/* (4a) Poll times out twice before any byte, then opens: delivered. */
	hb.tick = 134;
	hb.anchor.frame_count = 60;
	hw_telemetry_emit_heartbeat(&hb);
	memset(&wire, 0, sizeof(wire));
	s_gate_poll_timeouts = 0;
	s_gate_block_polls = 2;
	uint64_t before = s_gate_clock_ms;
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire,
												  1) == 1);
	assert(s_gate_poll_timeouts == 2);
	assert(s_gate_clock_ms - before == 2 * HW_TELEMETRY_SEND_DEADLINE_MS);
	assert(strstr(wire.bytes, "\"tick\":134,")
		   && wire.bytes[wire.size - 1] == '\n');
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 2);

	/* (4b) Never writable: gives up after exactly the retry budget, nothing
	 * on the wire (no resync owed), wait bounded. */
	hb.tick = 135;
	hw_telemetry_emit_heartbeat(&hb);
	memset(&wire, 0, sizeof(wire));
	s_gate_poll_timeouts = 0;
	s_gate_blocked = true;
	before = s_gate_clock_ms;
	assert(hw_telemetry_test_async_sender_drain_n(deadline_wire_send, &wire,
												  1) == 0);
	assert(s_gate_poll_timeouts == HW_TELEMETRY_CRITICAL_POLL_TRIES);
	assert(s_gate_clock_ms - before
		   == HW_TELEMETRY_CRITICAL_POLL_TRIES * HW_TELEMETRY_SEND_DEADLINE_MS);
	assert(wire.size == 0);
	s_gate_blocked = false;
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.write_timeouts == 2 + HW_TELEMETRY_CRITICAL_POLL_TRIES);
	assert(hw_telemetry_tel_fail_count() == 0);
	assert(!hw_telemetry_quiesced());

	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	printf("PASS critical lines: a %u ms mid-line IOS stall (the G4 "
		   "split_play_8m tel_xmax_us=255065 case) no longer abandons a "
		   "heartbeat or anchor_frames record (tel_wto unchanged), an observer "
		   "is finished whole past the %u ms deadline, and a pre-byte poll timeout "
		   "retries up to %u times (bounded, nothing on the wire on give-up)\n",
		   (unsigned)G4_STALL_MS, (unsigned)HW_TELEMETRY_SEND_DEADLINE_MS,
		   (unsigned)HW_TELEMETRY_CRITICAL_POLL_TRIES);
}

/* TELCUT (2026-11-12): a row arrives whole or not at all, never cut.
 * Reproduces build #10 split_dims telemetry-wire.bin line 1212: a 2,7xx-B
 * chunk_cost row arrived as exactly 2048 bytes (two 1 KiB send chunks,
 * ending mid-key "p99_us"), then LF, then an update_worst row. The next
 * heartbeat showed tel_wto 0->1 and tel_xmax_us=249524: the SECOND chunk sat
 * ~250 ms inside IOS, the per-line deadline expired, the third chunk was
 * never started, and the next line's framing-resync LF closed the prefix.
 * Drives send_line_with (the sender's per-line transport) with the same
 * shared fail state the Wii sender passes, so the resync LF is real. */
static unsigned s_telcut_calls, s_telcut_stall_call;
static uint32_t s_telcut_stall_ms;
static int telcut_wire_send(const char* data, size_t len, void* user) {
	int r = deadline_wire_send(data, len, user);
	if(++s_telcut_calls == s_telcut_stall_call)
		s_gate_clock_ms += s_telcut_stall_ms;
	return r;
}

static void test_telcut_long_row_whole_or_nothing(void) {
	enum { ROW = 2714, P99_AT = 2044, UW = 831 };
	static char row[ROW + 1], uw[UW + 1];
	int n = snprintf(row, sizeof row,
		"{\"event\":\"chunk_cost\",\"run_id\":\"telcut\",\"pad\":\"");
	assert(n > 0 && n < P99_AT);
	memset(row + n, 'x', (size_t)(P99_AT - 2 - n));
	/* "p99_us" straddles byte 2048, exactly as on the wire. */
	n = P99_AT - 2;
	n += snprintf(row + n, sizeof row - (size_t)n, "\",\"p99_us\":[");
	while(n < ROW - 2)
		row[n++] = '1';
	memcpy(row + n, "]}", 3);
	assert(strlen(row) == ROW && !memcmp(row + 2045, "p99", 3));
	n = snprintf(uw, sizeof uw, "{\"event\":\"update_worst\",\"pad\":\"");
	memset(uw + n, 'u', (size_t)(UW - 2 - n));
	memcpy(uw + UW - 2, "\"}", 3);
	assert(strlen(uw) == UW && hw_telemetry_line_is_critical(uw)
		   && !hw_telemetry_line_is_critical(row));

	hw_telemetry_test_async_sender_begin();
	hw_telemetry_test_set_send_gate(deadline_gate_ready, deadline_gate_now, NULL);
	s_gate_clock_ms = 1000; s_gate_blocked = false; s_gate_block_polls = 0;
	s_gate_stall_ms = 0;
	s_telcut_calls = 0;
	s_telcut_stall_call = 2; /* the second 1 KiB chunk parks in IOS */
	s_telcut_stall_ms = HW_TELEMETRY_SEND_DEADLINE_MS;
	struct hw_telemetry_sender_stats stats;
	hw_telemetry_sender_stats_take(&stats);
	static struct async_wire_capture wire;
	memset(&wire, 0, sizeof wire);
	struct hw_telemetry_send_fail_state failure = {0};
	bool row_sent = hw_telemetry_test_send_line_with_gate(row, telcut_wire_send,
		&wire, &failure);
	bool uw_sent = hw_telemetry_test_send_line_with_gate(uw, telcut_wire_send,
		&wire, &failure);
	hw_telemetry_sender_stats_take(&stats);
	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_async_sender_end();
	/* Wire, split at LF exactly as the collector does. */
	unsigned lines = 0, cut = 0;
	for(const char* p = wire.bytes; *p;) {
		const char* lf = strchr(p, '\n');
		size_t len = lf ? (size_t)(lf - p) : strlen(p);
		bool whole = (len == ROW && !memcmp(p, row, ROW))
			|| (len == UW && !memcmp(p, uw, UW)) || len == 0;
		printf("telcut wire line %u: %zu bytes%s %s\n", ++lines, len,
			lf ? " +LF" : " (no LF)", whole ? "whole" : "CUT");
		cut += !whole;
		p += len + (lf ? 1 : 0);
	}
	printf("telcut: row_sent=%d uw_sent=%d tel_wto=%u cut_lines=%u\n",
		(int)row_sent, (int)uw_sent, (unsigned)stats.write_timeouts, cut);
	fflush(stdout); /* the RED abort must not swallow the wire listing */
	assert(cut == 0); /* never a prefix on the wire */
	assert(uw_sent);
	/* This stall starts before the third chunk: once a row's first byte is
	 * on the wire, the row is finished (the deadline only refuses a START). */
	assert(row_sent && wire.size == ROW + 1 + UW + 1);
	assert(!memcmp(wire.bytes, row, ROW) && wire.bytes[ROW] == '\n');
	assert(!failure.resync && !failure.fail_count);
	assert(stats.write_timeouts == 0);
	puts("PASS telcut: a 2714-B row whose 2nd chunk stalls 250 ms arrives whole "
		 "(no 2048-B prefix, no resync LF), the next update_worst intact");
}

/* SENDER STAGE INSTRUMENTATION (2026-09-08 wedge lane). The 2026-09-07
 * split_anchor_6m deaths gave the host tel_it 0 / tel_sends 0 for 4-5 s with
 * tel_wto climbing, and no counter said WHICH call the sender was parked in.
 * These two tests prove the stage fields answer that, and that the opt-in
 * non-blocking experiment abandons rather than waits.
 *
 * Modelling note: the real sender is its own LWP, so main composes a
 * heartbeat WHILE the sender sits in a syscall. A PC test has one thread, so
 * the stub transport itself is "the moment of being parked" -- it advances a
 * virtual clock and snapshots the stats from inside the stalled call, which
 * is exactly the read the concurrent main thread performs on hardware. The
 * clock is virtual precisely so a 3 s park costs the suite no wall time. */
static uint64_t s_stage_clock_us;

static uint64_t stage_test_now_us(void* user) {
	(void)user;
	return s_stage_clock_us;
}

static uint64_t stage_test_now_ms(void* user) {
	(void)user;
	return s_stage_clock_us / 1000u;
}

static int stage_test_gate_ready(void* user, uint32_t timeout_ms) {
	(void)user;
	(void)timeout_ms;
	/* Writable immediately: this test is about the SEND stage, so the poll
	 * must contribute a small, clearly-distinguishable duration. */
	s_stage_clock_us += 1000u; /* 1 ms */
	return 1;
}

struct stage_probe {
	unsigned calls;
	unsigned stall_at;
	uint32_t stall_us;
	/* Snapshot taken from INSIDE the stalled transport call. */
	struct hw_telemetry_sender_stats parked;
	uint32_t parked_stage;
	bool captured;
};

static int stage_probe_send(const char* data, size_t len, void* user) {
	struct stage_probe* p = user;
	(void)data;
	p->calls++;
	if(p->calls == p->stall_at) {
		s_stage_clock_us += p->stall_us;
		/* Still inside the transport: this is the read main.c performs. */
		p->parked_stage = hw_telemetry_test_sender_stage();
		hw_telemetry_sender_stats_take(&p->parked);
		p->captured = true;
	}
	return (int)len;
}

static void test_sender_stage_names_the_stuck_call(void) {
	enum { STALL_US = 3000000u }; /* the 3 s park the brief specifies */
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "stage", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	s_stage_clock_us = 0;
	hw_telemetry_test_set_stage_clock(stage_test_now_us, NULL);
	hw_telemetry_test_set_send_gate(stage_test_gate_ready, stage_test_now_ms,
									NULL);
	/* Baseline: with nothing in flight the sender is not in a syscall, and
	 * the stage field must say so rather than reporting a stale SEND. */
	struct hw_telemetry_sender_stats idle;
	hw_telemetry_sender_stats_take(&idle);
	assert(idle.stage != HW_TEL_STAGE_SEND);

	/* Three records; the transport parks for 3 s inside the SECOND chunk it
	 * is handed, which is mid-line -- the shape the hardware showed. */
	struct stage_probe probe = {.stall_at = 2, .stall_us = STALL_US};
	for(unsigned i = 0; i < 3; i++) {
		char record[64];
		snprintf(record, sizeof(record),
				 "{\"event\":\"carve_tenant\",\"id\":\"stage%u\"}", i);
		assert(hw_telemetry_emit_observer(record));
	}
	unsigned drained =
		hw_telemetry_test_async_sender_drain(stage_probe_send, &probe);
	assert(drained == 3 && probe.captured);

	/* (1) The stage field NAMES the stuck call. */
	assert(probe.parked_stage == HW_TEL_STAGE_SEND);
	assert(probe.parked.stage == HW_TEL_STAGE_SEND);
	/* (2) ...and how long it has been stuck, live, on a heartbeat composed
	 * DURING the park -- the whole point, since the heartbeat priority lane
	 * is the one record that still got through on hardware. */
	assert(probe.parked.stage_us >= STALL_US);
	/* (3) The windowed per-syscall maximum records the park once the call
	 * returns. The mid-park take above reset the window, so this is the
	 * duration folded in by the stage exit, not a leftover. */
	struct hw_telemetry_sender_stats after;
	hw_telemetry_sender_stats_take(&after);
	assert(after.send_max_us >= STALL_US);
	/* (4) The poll is timed SEPARATELY and is not confused with the send:
	 * 1 ms per gate call, never the 3 s park. tel_smax_us cannot make this
	 * distinction, which is why the two _max fields exist. */
	assert(after.poll_max_us > 0 && after.poll_max_us < STALL_US);
	/* (5) The raw transport result is published for the "what did the call
	 * say?" half of the question. */
	assert(after.last_send_ret > 0);
	/* (6) Nothing here is a failure: a slow link is not a dead one. */
	assert(hw_telemetry_tel_fail_count() == 0);
	assert(after.abandoned == 0);

	hw_telemetry_test_set_send_gate(NULL, NULL, NULL);
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	printf("PASS sender stage: a %u us park inside the transport reports "
		   "stage=SEND with stage_us=%u on a heartbeat composed DURING the "
		   "park, windowed send_max_us=%u, poll_max_us=%u kept separate, "
		   "tel_fail 0\n",
		   (unsigned)STALL_US, probe.parked.stage_us, after.send_max_us,
		   after.poll_max_us);
}

/* SENDER STAGE LOCK (2026-09-08 fix round, hostile review item 2). The
 * blocking LWP_MutexLock(s_send_mutex) in send_lock_enter sits BEFORE
 * send_line_transport enters any of its five instrumented stages, so a park
 * there used to surface whatever stage the PREVIOUS record left behind, with
 * THAT stage's stale entry timestamp -- an ever-growing dwell on a stage the
 * sender was not actually in (a 4 s mutex park could read "stage=idle,
 * tel_stg_us=4,000,000", read by the collector as "alive but starved" on the
 * wrong evidence). This proves both halves of the fix: the mutex wait now
 * NAMES itself (HW_TEL_STAGE_LOCK) instead of borrowing the prior stage, and
 * leaving it re-stamps the restored stage with NOW rather than the prior
 * stage's original (now stale) entry time.
 *
 * Modelling note: off Wii there is no real mutex to block on, so
 * hw_telemetry_test_set_lock_wait arms a PC stand-in invoked from INSIDE the
 * same LOCK stage enter/leave the real LWP_MutexLock gets -- same technique
 * as stage_test_gate_ready/stage_probe_send above, and the same virtual
 * clock so a 3 s park costs the suite no wall time. */
struct lock_probe {
	uint32_t parked_stage;
	struct hw_telemetry_sender_stats parked;
};

enum { LOCK_STALL_US = 3000000u }; /* the 3 s park the brief specifies */

static void lock_wait_stall(void* user) {
	struct lock_probe* p = user;
	s_stage_clock_us += LOCK_STALL_US;
	/* Still "inside" the stall: the read a concurrent main thread would
	 * perform on hardware while parked on the real mutex. */
	p->parked_stage = hw_telemetry_test_sender_stage();
	hw_telemetry_sender_stats_take(&p->parked);
}

static void test_sender_stage_names_lock_park(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "lock", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	s_stage_clock_us = 0;
	hw_telemetry_test_set_stage_clock(stage_test_now_us, NULL);

	struct lock_probe probe = {0};
	hw_telemetry_test_set_lock_wait(lock_wait_stall, &probe);
	/* Any NORMAL-mode emit reaches send_lock_enter; disarmed (the default),
	 * this hook is a no-op, so every OTHER existing test is unaffected. The
	 * PC transport never actually delivers here (no sink/gate installed),
	 * so the return value carries no meaning -- the hook already captured
	 * everything this test needs before send_lock_enter returns. */
	(void)hw_telemetry_emit_observer(
		"{\"event\":\"carve_tenant\",\"id\":\"lockprobe\"}");

	/* (1) The park NAMES itself instead of borrowing the previous stage. */
	assert(probe.parked_stage == HW_TEL_STAGE_LOCK);
	assert(probe.parked.stage == HW_TEL_STAGE_LOCK);
	/* (2) ...and its dwell is the real 3 s park, live. */
	assert(probe.parked.stage_us >= LOCK_STALL_US);

	/* (3) Once released, the stage LEAVES lock with a FRESH stamp: reading
	 * immediately after must NOT still show a multi-second dwell hanging off
	 * the now-inactive LOCK stage (the pre-fix bug: sender_stage_leave
	 * restored the prior stage's OLD entry timestamp verbatim). */
	struct hw_telemetry_sender_stats after;
	hw_telemetry_sender_stats_take(&after);
	assert(after.stage != HW_TEL_STAGE_LOCK);
	assert(after.stage_us < LOCK_STALL_US);

	hw_telemetry_test_set_lock_wait(NULL, NULL);
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	hw_telemetry_shutdown();
	printf("PASS sender stage LOCK: a %u us park inside send_lock_enter's "
		   "blocking mutex reports stage=LOCK with stage_us=%u live, and "
		   "restores to stage=%u with a fresh (non-stale) dwell of %u us "
		   "once released\n",
		   (unsigned)LOCK_STALL_US, probe.parked.stage_us, after.stage,
		   after.stage_us);
}

/* NONBLOCK FLAG VERIFY (2026-09-08 fix round, hostile review item 1).
 * cw_net_set_nonblock used to trust net_fcntl(F_SETFL)'s own success return
 * alone, with no F_GETFL read-back -- an IOS SETFL that reports success
 * without the bit actually latching would sail through unnoticed, and the
 * armed non-blocking experiment then drops the per-line poll gate on the
 * strength of that unverified flag, parking the sender in a blocking
 * net_send indefinitely (worse than never arming the experiment at all).
 * cw_net_flags_confirm_nonblock is the pure decision cw_net_set_nonblock's
 * read-back now uses; this proves it with synthetic net_fcntl results,
 * independent of the real accept()-path integration, which stays Wii-only. */
static void test_nonblock_verify_catches_unlatched_setfl(void) {
	/* THE regression: SETFL reports success (>=0), but the GETFL read-back
	 * right after it shows NEITHER bit set -- the bit never actually
	 * latched. Must be rejected, not trusted. */
	assert(!hw_telemetry_test_nonblock_flag_confirm(0, 0x00));
	/* The honest success case: SETFL ok, GETFL confirms IOS's 0x04 bit. */
	assert(hw_telemetry_test_nonblock_flag_confirm(0, 0x04));
	/* SETFL itself failed outright. */
	assert(!hw_telemetry_test_nonblock_flag_confirm(-1, 0x04));
	/* SETFL "succeeded" but the read-back call itself errored. */
	assert(!hw_telemetry_test_nonblock_flag_confirm(0, -1));
	printf("PASS nonblock verify: a SETFL success with no F_GETFL bit "
		   "read-back is correctly rejected (the exact pre-fix regression); "
		   "only a read-back that shows IOS's bit set confirms success\n");
}

/* NON-BLOCKING SEND EXPERIMENT (--cw-tel-nonblock, opt-in). Proves the three
 * properties the switch claims: a socket with no room ABANDONS instead of
 * waiting, the abandonment is COUNTED and never retried, and it is not
 * charged to the transient strikes that exist to detect a dead link -- while
 * a genuinely hard errno still is, so the experiment cannot make a dead
 * socket look alive. */
struct nonblock_probe {
	unsigned calls;
	size_t total;
	int result; /* what the stub returns for the FIRST call */
	bool short_write;
};

static int nonblock_probe_send(const char* data, size_t len, void* user) {
	struct nonblock_probe* p = user;
	(void)data;
	p->calls++;
	if(p->calls == 1) {
		if(p->short_write) {
			/* Buffer filled mid-chunk: bytes DID reach the wire. */
			size_t partial = len > 4 ? 4 : len;
			p->total += partial;
			return (int)partial;
		}
		return p->result;
	}
	p->total += len;
	return (int)len;
}

static void test_nonblock_experiment_abandons_instead_of_blocking(void) {
	const char* line = "{\"event\":\"carve_tenant\",\"id\":\"nb\"}";
	struct hw_telemetry_send_fail_state st;
	struct nonblock_probe probe;
	uint32_t abandoned_before, abandoned_after;
	struct hw_telemetry_sender_stats stats;

	/* DEFAULT (unarmed): a short write is NOT an abandonment -- the blocking
	 * path loops until the line is out, exactly as before this switch
	 * existed. This is the byte-identical-when-unarmed guarantee. */
	assert(!hw_telemetry_nonblock_experiment());
	hw_telemetry_send_fail_state_reset(&st);
	probe = (struct nonblock_probe) {.short_write = true};
	assert(hw_telemetry_test_send_line_with_state(line, nonblock_probe_send,
												  &probe, &st, NULL));
	assert(probe.calls > 1 && !st.resync && st.fail_count == 0);

	hw_telemetry_set_nonblock_experiment(true);
	assert(hw_telemetry_nonblock_experiment());
	hw_telemetry_sender_stats_take(&stats);
	abandoned_before = stats.abandoned;

	/* (1) A SHORT WRITE abandons the line: the stub is never called again
	 * for it (no retry -- the 2026-09-02 duplicate-bytes trap), and a
	 * resync is owed because bytes reached the wire. */
	hw_telemetry_send_fail_state_reset(&st);
	probe = (struct nonblock_probe) {.short_write = true};
	assert(!hw_telemetry_test_send_line_with_state(line, nonblock_probe_send,
												   &probe, &st, NULL));
	assert(probe.calls == 1);
	assert(st.resync);
	/* NOT charged to the strike ladder: the link is alive, it was full. */
	assert(st.fail_count == 0 && st.consec_fail == 0 && !st.quiesced);

	/* (2) -EAGAIN abandons the same way. libogc may have queued a partial
	 * before returning it, so a resync is owed even though `queued` is 0 --
	 * the collector then loses exactly one malformed NDJSON line. */
	hw_telemetry_send_fail_state_reset(&st);
	probe = (struct nonblock_probe) {.result = -EAGAIN};
	assert(!hw_telemetry_test_send_line_with_state(line, nonblock_probe_send,
												   &probe, &st, NULL));
	assert(probe.calls == 1 && st.resync);
	assert(st.fail_count == 0 && st.consec_fail == 0 && !st.quiesced);

	/* -EWOULDBLOCK is the same bucket. */
	hw_telemetry_send_fail_state_reset(&st);
	probe = (struct nonblock_probe) {.result = -EWOULDBLOCK};
	assert(!hw_telemetry_test_send_line_with_state(line, nonblock_probe_send,
												   &probe, &st, NULL));
	assert(probe.calls == 1 && st.fail_count == 0 && !st.quiesced);

	/* (3) The abandonments are COUNTED -- three of them, one per armed line
	 * above, on their own counter and not on the tel_wto deadline counter. */
	hw_telemetry_sender_stats_take(&stats);
	abandoned_after = stats.abandoned;
	assert(abandoned_after == abandoned_before + 3);

	/* (4) SAFETY: a hard errno still goes to the classifier and still kills
	 * the stream at once. The experiment bounds waiting, it does not make a
	 * dead socket look alive. */
	hw_telemetry_send_fail_state_reset(&st);
	probe = (struct nonblock_probe) {.result = -ECONNRESET};
	bool close_socket = false;
	assert(!hw_telemetry_test_send_line_with_state(line, nonblock_probe_send,
												   &probe, &st, &close_socket));
	assert(st.fail_count == 1 && st.last_errno == -ECONNRESET);
	assert(st.quiesced && close_socket);
	hw_telemetry_sender_stats_take(&stats);
	assert(stats.abandoned == abandoned_after); /* not an abandonment */

	hw_telemetry_set_nonblock_experiment(false);
	assert(!hw_telemetry_nonblock_experiment());
	printf("PASS nonblock experiment: short writes and -EAGAIN/-EWOULDBLOCK "
		   "abandon the line (%u counted, never retried, resync owed) "
		   "without spending a transient strike, while -ECONNRESET still "
		   "quiesces and closes; unarmed, a short write still loops as "
		   "before\n",
		   abandoned_after - abandoned_before);
}

static uint32_t anchor_test_frame_us(uint32_t index) {
	/* Include values a 16-bit millisecond representation would lose. */
	return index == 13000 ? UINT32_MAX : 16000u + index * 17u;
}

static bool anchor_sample_line(const char* line, void* user) {
	struct anchor_sample_sink* sink = user;
	if(sink->reject)
		return false;
	const char* p = strstr(line, "\"anchor_frame_us\":[");
	assert(p);
	p = strchr(p, '[') + 1;
	while(*p != ']') {
		char* end;
		uint32_t value = (uint32_t)strtoul(p, &end, 10);
		assert(end != p);
		assert(value == anchor_test_frame_us(++sink->samples));
		assert(*end == ',' || *end == ']');
		p = *end == ',' ? end + 1 : end;
	}
	return true;
}

static void test_anchor_measurement_fixed_budget(void) {
	struct hw_telemetry_config cfg = {
		.enabled = true, .host = "127.0.0.1", .port = 39017,
		.run_id = "allocation_guard", .profile = "split_anchor_6m",
	};
	assert(hw_telemetry_init(&cfg));
	struct anchor_sample_sink sink = {0};
	hw_telemetry_test_set_sink(anchor_sample_line, &sink);
	struct hw_anchor_evidence a = {
		.enabled = true, .carve_load_min = -1, .carve_run_min = -1,
	};
	assert(sizeof(a.frame_us) == HW_ANCHOR_FRAME_BUDGET_BYTES);
	/* Fixed diagnostic state plus the 1024-byte batch. 1216 -> 1280 for
	 * S1-d's per-owner act0/act1 tallies and the act_health pair (+56 B,
	 * measured 1,184 -> 1,240 on this PC build); the same cap is asserted at
	 * compile time in hw_telemetry.h, whose comment carries the accounting. */
	assert(sizeof(a) <= 1280);
	assert(sizeof(a) < 64u * 1024u);
	anchor_alloc_calls = anchor_alloc_bytes = 0;
	anchor_alloc_guard = true;
	uint32_t faults[3] = {0, 30, 0};
	assert(!hw_anchor_evidence_begin(&a, false, faults));
	hw_anchor_evidence_note(&a, 0, 0, 7000);
	assert(a.carve_load_min == 7000 && a.carve_run_min == -1);
	for(unsigned i = 1; i < HW_ANCHOR_READY_HEARTBEATS; i++)
		assert(!hw_anchor_evidence_begin(&a, true, faults));
	assert(hw_anchor_evidence_begin(&a, true, faults));
	hw_anchor_evidence_note(&a, 0, 0, 6000);
	assert(a.frame_total == 0 && a.carve_run_min == 6000);
	/* A full six-minute 60 Hz window plus tail. No heartbeat drain: exercise
	 * repeated overflow streaming, the maximum on-console retention case. */
	for(uint32_t i = 1; i <= 21601; i++) {
		assert(!hw_anchor_evidence_begin(&a, (i % 7) == 0, faults));
		a.far_missing[0] = i % 49;
		hw_anchor_evidence_note(&a, i * 1000u / 60u,
			anchor_test_frame_us(i), 5000);
		assert(a.frame_count <= HW_ANCHOR_FRAME_CAP);
		assert(a.frame_total == i && a.frame_dropped == 0);
		assert(sink.samples + a.frame_count == i);
	}
	assert(hw_telemetry_emit_anchor_frames(&a));
	assert(sink.samples == 21601 && a.far_max[0] == 48);
	a.frame_count = 0; // same drain contract as the heartbeat caller
	sink.reject = true;
	for(unsigned i = 0; i <= HW_ANCHOR_FRAME_CAP; i++)
		hw_anchor_evidence_note(&a, 360100 + i, 17000, -1);
	assert(a.frame_count == 1 && a.frame_dropped == HW_ANCHOR_FRAME_CAP);
	assert(a.carve_run_min == 5000); // unavailable reading cannot erase min
	assert(a.faults_load[1] == 30 && a.faults_run[1] == 0);
	faults[0] = 1;
	faults[1] = 31;
	faults[2] = 1;
	assert(!hw_anchor_evidence_begin(&a, false, faults));
	assert(a.faults_run[0] == 1 && a.faults_run[1] == 1 && a.faults_run[2] == 1);
	assert(anchor_alloc_calls == 0 && anchor_alloc_bytes == 0);
	anchor_alloc_guard = false;
	hw_telemetry_test_set_sink(NULL, NULL);
	hw_telemetry_shutdown();
	printf("PASS anchor sep=0 measurement start + 21601 exact samples: "
		   "heap peak/requested=0 bytes, fixed evidence=%zu, samples=%zu bytes\n",
		   sizeof(a), sizeof(a.frame_us));
}

static void test_anchor_readiness_window(void) {
	uint32_t faults[3] = {0, 30, 0};
	for(unsigned anchor = 0; anchor < 2; anchor++) {
		struct hw_anchor_evidence a = {.enabled = true, .separation = 32,
			.carve_load_min = -1, .carve_run_min = -1};
		uint32_t* debts[] = {&a.missing[anchor], &a.mesh_pending[anchor],
			&a.far_missing[anchor], &a.far_mesh_pending[anchor]};
		for(unsigned k = 0; k < 4; k++) {
			assert(!hw_anchor_evidence_begin(&a, true, faults));
			assert(!hw_anchor_evidence_begin(&a, true, faults));
			*debts[k] = 1;
			assert(!hw_anchor_evidence_begin(&a, true, faults));
			assert(!a.ready && !a.measuring && a.ready_streak == 0);
			*debts[k] = 0;
		}
		hw_anchor_evidence_note(&a, 0, 0, 367);
		assert(!hw_anchor_evidence_begin(&a, true, faults));
		assert(!hw_anchor_evidence_begin(&a, true, faults));
		assert(hw_anchor_evidence_begin(&a, true, faults));
		hw_anchor_evidence_note(&a, 0, 0, 3000);
		assert(a.ready && a.measuring && a.carve_load_min == 367
			&& a.carve_run_min == 3000 && a.faults_load[1] == 30);
	}
	puts("PASS anchor: both full-column/mesh/far sets held for three heartbeats; loading excluded");
}

static void test_parse_default_and_profile(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {
		"boot.dol", "--cw-run-id", "r42", "--cw-tel-host", "192.0.2.20",
		"--cw-tel-port", "39018", "--cw-netmask", "255.255.252.0",
		"--cw-profile", "far_walk_6m",
	};
	assert(hw_run_parse_args(&cfg, 11, argv, err, sizeof(err)));
	assert(cfg.enabled);
	assert(strcmp(cfg.run_id, "r42") == 0);
	assert(strcmp(cfg.telemetry_host, "192.0.2.20") == 0);
	assert(strcmp(cfg.telemetry_netmask, "255.255.252.0") == 0);
	assert(cfg.telemetry_port == 39018);
	assert(!cfg.telemetry_pull);
	assert(cfg.profile == HW_RUN_PROFILE_FAR_WALK_6M);
	assert(strcmp(cfg.profile_name, "far_walk_6m") == 0);
	assert(cfg.duration_seconds == 360);
	assert(cfg.force_overlay);
	assert(cfg.autoload_new);
	assert(cfg.autopilot_walk);
	// task_da3f8a7b: the walker stuck-detector is opt-in per hw_run profile --
	// far_walk_6m's established hardware-evidence trajectory must stay
	// byte-identical, so it must NOT arm the detector.
	assert(!cfg.autopilot_unstick);
	assert(!cfg.force_overworld);
	assert(cfg.far_view_distance == 6);
	// Hands-free hardware batch: every armed profile defaults to auto-exit ON
	// with a few seconds of grace, unless explicitly overridden.
	assert(cfg.auto_exit);
	assert(cfg.auto_exit_grace_seconds > 0.0F);
}

static void test_parse_pull_mode_without_real_host(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {
		"boot.dol", "--cw-run-id", "r43", "--cw-tel-mode", "pull",
		"--cw-tel-port", "39017",
	};
	assert(hw_run_parse_args(&cfg, 7, argv, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.telemetry_pull);
	assert(strcmp(cfg.telemetry_host, "pull") == 0);
	assert(cfg.telemetry_port == 39017);
}

static void test_parse_rejects_missing_host(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {"boot.dol", "--cw-run-id", "r42"};
	assert(!hw_run_parse_args(&cfg, 3, argv, err, sizeof(err)));
	assert(strstr(err, "--cw-tel-host"));
}

static void test_parse_args_file(void) {
	const char* path = "test_hw_run_args.tmp";
	FILE* f = fopen(path, "wb");
	assert(f);
	fputs("--cw-run-id file_run --cw-tel-mode pull --cw-tel-port 39017 "
		  "--cw-netmask 255.255.252.0 --cw-profile heartbeat_selftest",
		  f);
	fclose(f);
	struct hw_run_config cfg;
	char err[128];
	assert(hw_run_parse_file(&cfg, path, err, sizeof(err)));
	remove(path);
	assert(cfg.enabled);
	assert(cfg.telemetry_pull);
	assert(strcmp(cfg.run_id, "file_run") == 0);
	assert(strcmp(cfg.telemetry_netmask, "255.255.252.0") == 0);
	assert(cfg.profile == HW_RUN_PROFILE_HEARTBEAT_SELFTEST);
	assert(cfg.superflat);
	assert(cfg.force_overworld);
}

static void test_parse_redstone_clock_profile(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {
		"boot.dol", "--cw-run-id", "rs_run", "--cw-tel-mode", "pull",
		"--cw-profile", "redstone_clock_2m",
	};
	assert(hw_run_parse_args(&cfg, 7, argv, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_REDSTONE_CLOCK_2M);
	assert(strcmp(cfg.profile_name, "redstone_clock_2m") == 0);
	assert(cfg.duration_seconds == 120);
	assert(cfg.superflat);
	assert(cfg.force_overworld);
	assert(cfg.autopilot_aim);
	assert(cfg.autopilot_pitch_deg == 108);
	assert(cfg.redstone_clock_stress);
	assert(cfg.far_view_distance == -1);
}

static void test_parse_menus_dwell_profile(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {
		"boot.dol", "--cw-run-id", "md_run", "--cw-tel-mode", "pull",
		"--cw-profile", "menus_dwell",
	};
	assert(hw_run_parse_args(&cfg, 7, argv, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_MENUS_DWELL);
	assert(strcmp(cfg.profile_name, "menus_dwell") == 0);
	assert(cfg.duration_seconds == 240);
	assert(cfg.superflat);
	assert(cfg.force_overworld);
	// The ONE profile that must NOT auto-skip the menus -- this is the whole
	// point of menus_dwell (see hw_run.c's case comment).
	assert(!cfg.autoload_new);
	assert(!cfg.mp_autoconnect);
	assert(cfg.autopilot_aim);
	assert(cfg.autopilot_pitch_deg == 108);
	assert(cfg.autopilot_yaw_deg == 0);
	assert(cfg.autopilot_place);
	assert(cfg.menu_autopilot);
	assert(!cfg.redstone_clock_stress);
	assert(!cfg.watchdog_inject);
	assert(cfg.far_view_distance == -1);

	// mp_connect_smoke (S5.3): the connect screen is the boot target and no
	// autoload rides with it -- a loaded world can only be the remote
	// install (the collector's scenario discriminator relies on this pair).
	char* argv_mp[] = {
		"boot.dol", "--cw-run-id", "mp_run", "--cw-tel-mode", "pull",
		"--cw-profile", "mp_connect_smoke",
	};
	memset(&cfg, 0, sizeof(cfg));
	assert(hw_run_parse_args(&cfg, 7, argv_mp, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_MP_CONNECT_SMOKE);
	assert(strcmp(cfg.profile_name, "mp_connect_smoke") == 0);
	assert(cfg.duration_seconds == 120);
	assert(cfg.mp_autoconnect);
	assert(!cfg.autoload_new);
	assert(!cfg.menu_autopilot);
	assert(!cfg.autopilot_aim);
	assert(!cfg.autopilot_place);
	assert(!cfg.watchdog_inject);
	// task_da3f8a7b: mp_connect_smoke doesn't even arm autopilot_walk, so it
	// must not arm the stuck-detector either.
	assert(!cfg.autopilot_unstick);
	assert(cfg.far_view_distance == -1);

	// mp_lan_walk_10m: the mp_lan_walk_10m/>3s-stall-hunt profile -- arms
	// BOTH mp_connect_smoke's connect-screen flow (no autoload) AND
	// far_walk_6m's forced-walk autopilot, so remote chunks stream/install
	// under continuous movement for the full 600s window.
	char* argv_mpw[] = {
		"boot.dol", "--cw-run-id", "mpw_run", "--cw-tel-mode", "pull",
		"--cw-profile", "mp_lan_walk_10m",
	};
	memset(&cfg, 0, sizeof(cfg));
	assert(hw_run_parse_args(&cfg, 7, argv_mpw, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_MP_LAN_WALK_10M);
	assert(strcmp(cfg.profile_name, "mp_lan_walk_10m") == 0);
	assert(cfg.duration_seconds == 600);
	assert(cfg.mp_autoconnect);
	assert(cfg.autopilot_walk);
	// task_da3f8a7b: mp_lan_walk_10m is the ONLY profile that arms the
	// walker stuck-detector (the >3s terrain-pin hunt this profile exists
	// for -- see hw_run.c's case comment).
	assert(cfg.autopilot_unstick);
	assert(!cfg.autoload_new);
	assert(!cfg.autopilot_aim);
	assert(!cfg.autopilot_place);
	assert(!cfg.menu_autopilot);
	assert(!cfg.watchdog_inject);
	assert(!cfg.redstone_clock_stress);
	assert(!cfg.save_migrate);
	assert(cfg.far_view_distance == -1);

	// The "mp_lan_walk" alias resolves to the same profile.
	enum hw_run_profile alias;
	assert(hw_run_profile_from_name("mp_lan_walk", &alias));
	assert(alias == HW_RUN_PROFILE_MP_LAN_WALK_10M);

	// mp_reconnect_soak (S5.3 hunt plumbing): the third profile docs/mp_s5_
	// wii_transport_design_2026-08-26.md 7b proposed alongside mp_connect_
	// smoke/mp_lan_walk_10m -- arms the SAME boot-time connect entry
	// (mp_autoconnect) as both of those, plus mp_reconnect_soak (the
	// cycle-driver arm flag), but neither the forced-walk autopilot nor its
	// stuck-detector -- this profile stays put and cycles the connection,
	// it does not walk.
	char* argv_mrs[] = {
		"boot.dol", "--cw-run-id", "mrs_run", "--cw-tel-mode", "pull",
		"--cw-profile", "mp_reconnect_soak",
	};
	memset(&cfg, 0, sizeof(cfg));
	assert(hw_run_parse_args(&cfg, 7, argv_mrs, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_MP_RECONNECT_SOAK);
	assert(strcmp(cfg.profile_name, "mp_reconnect_soak") == 0);
	assert(cfg.duration_seconds == 480);
	assert(cfg.mp_autoconnect);
	assert(cfg.mp_reconnect_soak);
	assert(!cfg.autoload_new);
	assert(!cfg.autopilot_walk);
	assert(!cfg.autopilot_unstick);
	assert(!cfg.autopilot_aim);
	assert(!cfg.autopilot_place);
	assert(!cfg.menu_autopilot);
	assert(!cfg.watchdog_inject);
	assert(!cfg.redstone_clock_stress);
	assert(!cfg.save_migrate);
	assert(cfg.far_view_distance == -1);

	// The "mp_reconnect" alias resolves to the same profile.
	enum hw_run_profile mrs_alias;
	assert(hw_run_profile_from_name("mp_reconnect", &mrs_alias));
	assert(mrs_alias == HW_RUN_PROFILE_MP_RECONNECT_SOAK);
}

static void test_parse_save_migrate_profile(void) {
	struct hw_run_config cfg;
	char err[128];
	char* argv[] = {
		"boot.dol", "--cw-run-id", "sm_run", "--cw-tel-mode", "pull",
		"--cw-profile", "save_migrate", "--cw-save-migrate-regions", "12",
	};
	assert(hw_run_parse_args(&cfg, 9, argv, err, sizeof(err)));
	assert(cfg.enabled);
	assert(cfg.profile == HW_RUN_PROFILE_SAVE_MIGRATE);
	assert(strcmp(cfg.profile_name, "save_migrate") == 0);
	assert(cfg.duration_seconds == 300);
	assert(cfg.superflat);
	assert(cfg.force_overworld);
	assert(cfg.autoload_new);
	assert(cfg.save_migrate);
	assert(cfg.save_migrate_regions == 12);
	assert(cfg.far_view_distance == -1);

	char* bad_argv[] = {
		"boot.dol", "--cw-run-id", "sm_bad", "--cw-tel-mode", "pull",
		"--cw-profile", "save_migrate", "--cw-save-migrate-regions", "1",
	};
	assert(!hw_run_parse_args(&cfg, 9, bad_argv, err, sizeof(err)));
	assert(strstr(err, "--cw-save-migrate-regions"));
}

static void test_parse_auto_exit_flags(void) {
	// --cw-auto-exit off: a human-observed armed run can still linger on
	// purpose after profile_done (task-required override).
	struct hw_run_config cfg_off;
	char err[128];
	char* argv_off[] = {
		"boot.dol", "--cw-run-id", "r1", "--cw-tel-mode", "pull",
		"--cw-auto-exit", "off",
	};
	assert(hw_run_parse_args(&cfg_off, 7, argv_off, err, sizeof(err)));
	assert(cfg_off.enabled);
	assert(!cfg_off.auto_exit);

	// --cw-auto-exit on (also exercises "1"/"true" spellings elsewhere) plus
	// a custom grace window.
	struct hw_run_config cfg_on;
	char* argv_on[] = {
		"boot.dol", "--cw-run-id", "r2", "--cw-tel-mode", "pull",
		"--cw-auto-exit", "1", "--cw-exit-grace", "12.5",
	};
	assert(hw_run_parse_args(&cfg_on, 9, argv_on, err, sizeof(err)));
	assert(cfg_on.enabled);
	assert(cfg_on.auto_exit);
	assert(fabsf(cfg_on.auto_exit_grace_seconds - 12.5F) < 0.001F);

	struct hw_run_config cfg_bad;
	char* argv_bad[] = {
		"boot.dol", "--cw-run-id", "r3", "--cw-tel-mode", "pull",
		"--cw-auto-exit", "sideways",
	};
	assert(!hw_run_parse_args(&cfg_bad, 7, argv_bad, err, sizeof(err)));
	assert(strstr(err, "--cw-auto-exit"));

	struct hw_run_config cfg_bad_grace;
	char* argv_bad_grace[] = {
		"boot.dol", "--cw-run-id", "r4", "--cw-tel-mode", "pull",
		"--cw-exit-grace", "-1",
	};
	assert(!hw_run_parse_args(&cfg_bad_grace, 7, argv_bad_grace, err,
							  sizeof(err)));
	assert(strstr(err, "--cw-exit-grace"));
}

static void test_auto_exit_ready_gates_armed_runs_only(void) {
	// The literal cw_run_args.txt-armed scenario from the task: heartbeat_selftest.
	struct hw_run_config armed;
	hw_run_apply_profile(&armed, HW_RUN_PROFILE_HEARTBEAT_SELFTEST);
	armed.enabled = true;
	assert(armed.auto_exit);
	assert(armed.auto_exit_grace_seconds == 5.0F);

	// Before profile_done was ever sent: never ready, no matter how much
	// (garbage) time is passed in -- this is the "keeps ticking forever
	// today" state the fix targets.
	assert(!hw_run_auto_exit_ready(&armed, false, 999.0F));
	// profile_done just sent (0s elapsed): still inside the grace window.
	assert(!hw_run_auto_exit_ready(&armed, true, 0.0F));
	assert(!hw_run_auto_exit_ready(&armed, true, 4.99F));
	// Grace window elapsed: now it's safe to exit.
	assert(hw_run_auto_exit_ready(&armed, true, 5.0F));
	assert(hw_run_auto_exit_ready(&armed, true, 999.0F));

	// Hard gate: normal/manual play is NEVER armed (hw_run_config_init's
	// documented default), so even a "profile_done_sent=true, huge elapsed"
	// call can never auto-exit an ordinary play session.
	struct hw_run_config normal_play;
	hw_run_config_init(&normal_play);
	assert(!normal_play.enabled);
	assert(!hw_run_auto_exit_ready(&normal_play, true, 999.0F));

	// A human explicitly asked an armed run to linger (--cw-auto-exit off):
	// never auto-exit, ever, at any elapsed time.
	struct hw_run_config lingering = armed;
	lingering.auto_exit = false;
	assert(!hw_run_auto_exit_ready(&lingering, true, 999.0F));

	// watchdog_inject: the profile whose entire point is a deliberate,
	// non-returning stall to exercise the watchdog dump path. Even if
	// something upstream mistakenly reported profile_done_sent for it, this
	// gate must still refuse -- auto-exiting would defeat the hang test.
	struct hw_run_config wd;
	hw_run_apply_profile(&wd, HW_RUN_PROFILE_WATCHDOG_INJECT);
	wd.enabled = true;
	assert(wd.watchdog_inject);
	assert(!hw_run_auto_exit_ready(&wd, true, 999.0F));

	// NULL-safety.
	assert(!hw_run_auto_exit_ready(NULL, true, 999.0F));
}

// push-0921/C1: an armed run's duration is reached on the INTEGER MILLISECOND
// the run reports, never on a float-seconds sample taken from a different
// timestamp. main.c used to end a run the first frame its float `elapsed`
// crossed duration_seconds, while the heartbeat it then emitted carried an
// integer "anchor_ms" sampled EARLIER in the same frame -- real-Wii
// split_play_8m run 0917_092103 sent "profile_done ok" behind a final
// heartbeat reporting 359999 ms and the collector failed it on its 360000 gate
// ("need six measured minutes after installed readiness",
// tools/wii_telemetry_server.py). The decision now lives in a pure function,
// so the boundary is pinned here instead of only on a console.
static void test_duration_reached_is_integer_ms(void) {
	// The exact boundary triple that produced the failure. NOTE (review
	// claim 5): this triple alone does NOT prove "integer, not float" -- a
	// float implementation ((float)elapsed_ms / 1000.0F >= (float)duration)
	// answers 359999 -> false and 360000 -> true just as well, because both
	// values are exactly representable. The arms that separate the two are
	// the large ones below, where float's 24-bit mantissa rounds an
	// elapsed_ms UP across the boundary; and what proves main.c *uses* the
	// integer is tests/test_anchor_measurement_clock.py's one-millisecond
	// skew scenario, where the float seconds say 360.000 while the published
	// integer still says 359999.
	assert(!hw_run_duration_reached_ms(359999, 360));
	assert(hw_run_duration_reached_ms(360000, 360));
	assert(hw_run_duration_reached_ms(360001, 360));
	assert(!hw_run_duration_reached_ms(0, 360));

	// The separation, at the smallest magnitude where it exists: above
	// 2^24 ms (16777216, ~4.66 h) consecutive millisecond counts are no
	// longer representable as float, and 16777999 rounds up to 16778000 --
	// so a float implementation completes this run a millisecond early while
	// the integer one refuses. Same divergence, larger, at the two overflow
	// arms further down (2147483999 and 4294966999 both round up).
	assert(!hw_run_duration_reached_ms(16777999u, 16778));
	assert(hw_run_duration_reached_ms(16778000u, 16778));

	// The same triple for EVERY registered profile's own duration, so no
	// profile can drift off the contract unnoticed.
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	uint32_t longest_ms = 0;
	for(int profile = HW_RUN_PROFILE_FAR_IDLE_2M;
		profile <= HW_RUN_PROFILE_SPLIT_PORTAL_QUIT_4M; profile++) {
		hw_run_apply_profile(&cfg, (enum hw_run_profile)profile);
		assert(cfg.duration_seconds > 0);
		uint32_t exact = (uint32_t)cfg.duration_seconds * 1000u;
		if(exact > longest_ms)
			longest_ms = exact;
		assert(!hw_run_duration_reached_ms(exact - 1, cfg.duration_seconds));
		assert(hw_run_duration_reached_ms(exact, cfg.duration_seconds));
		assert(hw_run_duration_reached_ms(exact + 1, cfg.duration_seconds));
	}
	// mp_play_10m, the table's longest since push-0921/B4c -- 1260000 ms
	// against a uint32 counter that reaches 4294967295 (~49.7 days), so the
	// 21-minute window is nowhere near it. (It was mp_lan_walk_10m's 600000
	// before that profile landed.) Keep in step with hw_run_apply_profile if
	// a longer profile is ever added.
	assert(longest_ms == 1260000);

	// "No duration timer": the same refusal the `duration_seconds > 0` guard
	// in main.c made for the driver-owned/watchdog profiles. A negative value
	// can only be a caller bug and must never complete a run either.
	assert(!hw_run_duration_reached_ms(0, 0));
	assert(!hw_run_duration_reached_ms(UINT32_MAX, 0));
	assert(!hw_run_duration_reached_ms(UINT32_MAX, -1));
	assert(!hw_run_duration_reached_ms(UINT32_MAX, INT_MIN));

	// --cw-duration accepts any positive int, so the product must be formed
	// in 64 bits. 2147484 s * 1000 = 2147484000 overflows a SIGNED 32-bit int
	// and wraps to -2147483296, which a naive `elapsed_ms >= duration * 1000`
	// would satisfy immediately -- so this duration must still answer false
	// at zero and just below it, and true only on the real boundary. (24.8
	// days is nonsense for a hardware run; a run-arg typo is how it arrives.)
	assert(!hw_run_duration_reached_ms(0, 2147484));
	assert(!hw_run_duration_reached_ms(2147483999u, 2147484));
	assert(hw_run_duration_reached_ms(2147484000u, 2147484));
	// Past what a uint32 millisecond counter can express at all (4294967295
	// ms ~ 49.7 days): unreachable, and it must say so instead of wrapping.
	assert(!hw_run_duration_reached_ms(UINT32_MAX, 4294968));
	assert(!hw_run_duration_reached_ms(UINT32_MAX, INT_MAX));
	// The largest duration the counter CAN express still works normally.
	assert(hw_run_duration_reached_ms(UINT32_MAX, 4294967));
	assert(!hw_run_duration_reached_ms(4294966999u, 4294967));

	puts("PASS run completion is decided on the emitted integer millisecond "
		 "(just-below/exact/just-above per profile; no timer at <= 0; no "
		 "32-bit overflow at any --cw-duration)");
}

static void test_telemetry_dhcp_retry_bound_is_short(void) {
	/*
		This is a compile-time guard for the Wii-only if_config() path. The PC
		test cannot exercise libogc DHCP, but it can prevent the old long retry
		count from silently returning and hiding early boot freezes behind a
		black screen before CaveWii's own proof paths are alive.
	*/
	assert(HW_TELEMETRY_DHCP_MAX_RETRIES == 3);
	assert(HW_TELEMETRY_DHCP_MAX_RETRIES < 20);
}

// hw_telemetry_retry_bringup (Batch E item 5, 2026-08-23): the OUTER retry
// budget wrapped around hw_telemetry_init in main.c. Deliberately independent
// of the DHCP/network internals above -- it is exercised here purely with
// fakes, no real time or sleep involved (elapsed is the SUM of the fake
// sleep_ms already "spent", so the budget math is exact and deterministic).
struct retry_fake_ctx {
	int fail_count; // attempt() fails this many times, then succeeds
	int attempts;   // attempt() calls actually made
	int sleeps;     // sleep_fn() calls actually made
	uint32_t last_sleep_ms;
};

static bool retry_fake_attempt(void* user) {
	struct retry_fake_ctx* ctx = user;
	ctx->attempts++;
	return ctx->attempts > ctx->fail_count;
}

static void retry_fake_sleep(uint32_t ms, void* user) {
	struct retry_fake_ctx* ctx = user;
	ctx->sleeps++;
	ctx->last_sleep_ms = ms;
}

static void test_retry_bringup_succeeds_first_try(void) {
	struct retry_fake_ctx ctx = {.fail_count = 0};
	int attempts = -1;
	bool ok = hw_telemetry_retry_bringup(retry_fake_attempt, retry_fake_sleep,
										 &ctx, 30000u, 2000u, &attempts);
	assert(ok);
	assert(attempts == 1);
	assert(ctx.sleeps == 0); // never slept -- the first try worked
}

static void test_retry_bringup_succeeds_after_failures(void) {
	struct retry_fake_ctx ctx = {.fail_count = 3};
	int attempts = -1;
	bool ok = hw_telemetry_retry_bringup(retry_fake_attempt, retry_fake_sleep,
										 &ctx, 30000u, 2000u, &attempts);
	assert(ok);
	assert(attempts == 4); // 3 failures + the succeeding call
	assert(ctx.sleeps == 3); // one sleep between each pair of attempts
	assert(ctx.last_sleep_ms == 2000u);
}

static void test_retry_bringup_exhausts_budget(void) {
	// fail_count set far beyond what the budget can cover -- must give up,
	// never loop forever. budget_ms=3000, sleep_ms=1000: elapsed reaches
	// exactly 3000 after 3 sleeps, so the 4th attempt is the last one made.
	struct retry_fake_ctx ctx = {.fail_count = 1000};
	int attempts = -1;
	bool ok = hw_telemetry_retry_bringup(retry_fake_attempt, retry_fake_sleep,
										 &ctx, 3000u, 1000u, &attempts);
	assert(!ok);
	assert(attempts == 4);
	assert(ctx.sleeps == 3);
}

static void test_retry_bringup_null_attempt_is_safe(void) {
	int attempts = -1;
	bool ok = hw_telemetry_retry_bringup(NULL, retry_fake_sleep, NULL, 30000u,
										 2000u, &attempts);
	assert(!ok);
	assert(attempts == 0);
}

static void test_retry_bringup_zero_sleep_ms_never_retries(void) {
	// sleep_ms == 0 must not spin forever waiting on an elapsed clock that
	// never advances -- treated as "no retry budget", one attempt only.
	struct retry_fake_ctx ctx = {.fail_count = 1000};
	int attempts = -1;
	bool ok = hw_telemetry_retry_bringup(retry_fake_attempt, retry_fake_sleep,
										 &ctx, 30000u, 0u, &attempts);
	assert(!ok);
	assert(attempts == 1);
	assert(ctx.sleeps == 0);
}

static void test_telemetry_init_rejects_out_of_range_ports(void) {
	struct hw_telemetry_config cfg = {
		.enabled = true,
		.host = "pull",
		.port = 65536,
		.pull = true,
	};
	assert(!hw_telemetry_init(&cfg));
	assert(!hw_telemetry_active());
	cfg.port = 0;
	assert(!hw_telemetry_init(&cfg));
	assert(!hw_telemetry_active());
}

static void test_heartbeat_json_escapes_strings(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc+_06.27",
		.tick = 7,
		.fps = 59.5f,
		.gpu_ms = 0.0f,
		.vsync_ms = 16.6f,
		.ms_bfs = 1.25f,
		.mesh_pending = 2,
		.srv_rt_us = 12,
		.srv_wt_us = 34,
		.x = 1.0f,
		.y = 2.0f,
		.z = 3.0f,
		.near_radius = 2,
		.far_view_distance = 6,
		.far_ring_width = 1,
		.far_missing = 3,
		.far_missing_max = 9,
		.far_settle_ms = 4321,
		.srv_gen_us = 555,
		.srv_gen_cols = 2,
		.srv_gen_backlog = 14,
		.cflood = 123,
		.notify_dispatch_total = 77,
		.wd_hb_gap_max_ms = 1234,
		.world_loaded = true,
		.save_migrate_state = 4,
		.save_migrate_ms = 47001,
		.save_migrate_regions = 12,
		.save_migrate_chunks = 44,
		.save_migrate_signs = 32,
		.save_migrate_expected = 32,
		.save_migrate_verified = 32,
		.save_migrate_chests_rewritten = 12,
		.save_migrate_chests_expected = 12,
		.save_migrate_chests_verified = 12,
		.save_migrate_spawners_synthesized = 12,
		.save_migrate_spawners_expected = 12,
		.save_migrate_spawners_verified = 12,
		.save_fail_n = 3,
		.save_fail_stage = 7,
		.save_fail_sub = 8,
		.save_skip_n = 41,
		.save_idx_fb = 5,
	};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(
		buf, sizeof(buf), "run\"id", "far_idle_2m", &hb);
	assert(n < sizeof(buf));
	/* lava-aabb-0924/H1: the four chunk-save failure keys, in order. */
	assert(strstr(buf, "\"save_fail_n\":3,\"save_fail_stage\":7,"
						"\"save_fail_sub\":8,\"save_skip_n\":41,"
						"\"save_idx_fb\":5,"));
	assert(strstr(buf, "\"event\":\"heartbeat\""));
	assert(strstr(buf, "\"run_id\":\"run\\\"id\""));
	assert(strstr(buf, "\"build_id\":\"abc+_06.27\""));
	assert(strstr(buf, "\"ms_bfs\":1.25"));
	assert(strstr(buf, "\"world_loaded\":true"));
	assert(strstr(buf, "\"cflood\":123"));
	assert(strstr(buf, "\"fring\":1"));
	assert(strstr(buf, "\"far_missing\":3"));
	assert(strstr(buf, "\"far_missing_max\":9"));
	assert(strstr(buf, "\"far_settle_ms\":4321"));
	assert(strstr(buf, "\"srv_gen_us\":555"));
	assert(strstr(buf, "\"srv_gen_cols\":2"));
	assert(strstr(buf, "\"srv_gen_backlog\":14"));
	assert(strstr(buf, "\"ndisp\":77"));
	assert(strstr(buf, "\"wd_hb_gap_max_ms\":1234"));
	assert(strstr(buf, "\"smig_ms\":47001"));
	assert(strstr(buf, "\"smig_regions\":12"));
	assert(strstr(buf, "\"smig_signs\":32"));
	assert(strstr(buf, "\"smig_verified\":32"));
	assert(strstr(buf, "\"smig_chests\":12"));
	assert(strstr(buf, "\"smig_chests_expected\":12"));
	assert(strstr(buf, "\"smig_chests_verified\":12"));
	assert(strstr(buf, "\"smig_spawners\":12"));
	assert(strstr(buf, "\"smig_spawners_expected\":12"));
	assert(strstr(buf, "\"smig_spawners_verified\":12"));
	/* Payload policy is observable even before loading and outside dims runs. */
	const char* profiles[] = {"split_play_8m", "split_dims_6m", "split_nether_death_3m"};
	for(unsigned i = 0; i < sizeof profiles / sizeof *profiles; i++) {
		for(unsigned enabled = 0; enabled < 2; enabled++) {
			hb.world_loaded = false;
			hb.world_payloads = enabled != 0;
			n = hw_telemetry_format_heartbeat(buf, sizeof buf, "r", profiles[i], &hb);
			assert(n < sizeof buf);
			assert(strstr(buf, enabled ? "\"world_loaded\":false,\"wpay\":1,"
								  : "\"world_loaded\":false,\"wpay\":0,"));
		}
	}
}

static bool g_worst_heartbeat_only;

/* G9 R6 v2 (ASTRA-G9-REVIEW-2 item 5): the light-queue array serializes
 * every element in its documented position (hw_telemetry.h), between
 * "ndisp" and "wd_main", as plain decimal; a zero heartbeat carries the
 * 26 zeros (never omitted). */
static void test_heartbeat_light_queue_v2_serialization(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hw_telemetry_format_heartbeat(buf, sizeof buf, "r", "far_idle_2m", &hb);
	assert(strstr(buf, "\"ndisp\":0,\"lq\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,"
		"0,0,0,0,0,0,0,0,0,0,0],\"lqd_v\":3,\"lqd\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,"
		"0,0,0,0],\"wd_main\":"));
	for(int i = 0; i < HW_TELEMETRY_LQ_N; i++)
		hb.lq[i] = (uint16_t)(i == 25 ? 65535 : 100 * i + 7);
	/* I07: the unsaturated per-drain array follows lq, 14 positional uint32
	 * (hw_telemetry.h fixes the order); a 1,085,289 us drain of 1,000,000
	 * pops is carried exactly, never clipped. */
	/* R5: v2 adds the rt/wt window maxima (14/15), the checkpoint split
	 * (16-20) and the RPC wait sum (21); the 1,127,127 us spike tick of g9_1
	 * is carried exactly at 15. */
	for(int i = 0; i < HW_TELEMETRY_LQD_N; i++)
		hb.lqd[i] = (uint32_t)(i == 21 ? 4294967295u : i == 15 ? 1127127u
			: i == 6 ? 1085289u : i == 2 ? 1000000u : 1000 * i + 3);
	hw_telemetry_format_heartbeat(buf, sizeof buf, "r", "far_idle_2m", &hb);
	assert(strstr(buf, "\"lq\":[7,107,207,307,407,507,607,707,807,907,1007,"
		"1107,1207,1307,1407,1507,1607,1707,1807,1907,2007,2107,2207,2307,"
		"2407,65535],\"lqd_v\":3,\"lqd\":[3,1003,1000000,3003,4003,5003,1085289,7003,"
		"8003,9003,10003,11003,12003,13003,14003,1127127,16003,17003,18003,"
		"19003,20003,4294967295],\"wd_main\":"));
	printf("PASS heartbeat lq v2: 26 positional saturating uint16; lqd v2: "
		   "22 positional unsaturated uint32\n");
}

/* ci-1101/37: the drain long-wait attribution. Emitted as
 * "lqd_w":[wait_us,mutex,holder_id,holder_tag,stripe,"name"] ONLY when
 * lqd_wait_present, so every quiet heartbeat keeps its exact bytes (and every
 * older tape keeps parsing). The name is JSON-escaped like every other string. */
static void test_heartbeat_lqd_wait_attribution(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hw_telemetry_format_heartbeat(buf, sizeof buf, "r", "perf_stress_5m", &hb);
	assert(!strstr(buf, "lqd_w")); /* quiet window: no key at all */
	hb.lqd_wait_present = true;
	hb.lqd_wait_us = 71206;
	hb.lqd_wait_mutex = 0x1f4a3c08u;
	hb.lqd_wait_holder_id = 0xdeadbeefu;
	hb.lqd_wait_holder_tag = 3; /* MESHER */
	hb.lqd_wait_stripe = 1;
	snprintf(hb.lqd_wait_name, sizeof hb.lqd_wait_name, "column_backing");
	hw_telemetry_format_heartbeat(buf, sizeof buf, "r", "perf_stress_5m", &hb);
	assert(strstr(buf, "\"lqd_w\":[71206,524958728,3735928559,3,1,"
		"\"column_backing\"]"));
	/* An empty name (unregistered stripe) still emits the key with "". */
	hb.lqd_wait_stripe = 0;
	hb.lqd_wait_name[0] = '\0';
	hw_telemetry_format_heartbeat(buf, sizeof buf, "r", "perf_stress_5m", &hb);
	assert(strstr(buf, "\"lqd_w\":[71206,524958728,3735928559,3,0,\"\"]"));
	printf("PASS heartbeat lqd_w: drain long-wait attribution, present-only\n");
}

static void test_heartbeat_production_buffer_fits_full_payload(void) {
	/* Widest first-stop record must fit beside the existing maximal fault
	 * heartbeat without changing the sender/formatter buffer sizes. */
	struct hw_light_stop stop = {
		.reason = UINT32_MAX, .line = UINT32_MAX, .requested = UINT32_MAX,
		.capacity = UINT32_MAX, .result = UINT32_MAX, .buffer = UINT32_MAX
	};
	memset(stop.site, 's', sizeof stop.site - 1);
	hw_telemetry_light_stop(&stop);
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abcdef0+_12.31",
		.tick = 4294967295u,
		.fps = 59.99f,
		.gpu_ms = 12345.67f,
		.vsync_ms = 12345.67f,
		.ms_bfs = 12345.67f,
		.ms_light = 12345.67f,
		.ms_lod = 12345.67f,
		.ms_build = 12345.67f,
		.ms_recv = 12345.67f,
		.ms_render = 12345.67f,
		.ms_tick = 12345.67f,
		.ms_bfs_max = 12345.67f,
		.ms_light_max = 12345.67f,
		.ms_lod_max = 12345.67f,
		.ms_build_max = 12345.67f,
		.ms_mesh_worker = 12345.67f,
		.ms_mesh_worker_max = 12345.67f,
		.chunks_rendered = 32767,
		.mesh_pending = 32767,
		.mesh_stale = 4294967295u,
		.mesh_trunc = 4294967295u,
		.evict_stuck = 4294967295u,
		.near_evict_defer = 4294967295u,
		.srv_rt_us = 2147483647,
		.srv_wt_us = 2147483647,
		.item_nbt_exhaustions = UINT32_MAX,
		.heap_used_kb = 2147483647,
		.heap_free_kb = 2147483647,
		.heap_blocks = 2147483647,
		.heap_top_kb = 2147483647,
		.mem1_free_kb = 2147483647,
		.mem2_free_kb = 2147483647,
		.mem2_spill = 4294967295u,
		.mem2_oom = 4294967295u,
		.dlbad = 4294967295u,
		.dlcall = 4294967295u,
		.mem2_lock_wait = 4294967295u,
		.x = -123456.75f,
		.y = 255.25f,
		.z = 123456.75f,
		.rx_deg = -180.0f,
		.ry_deg = 90.0f,
		.near_radius = 99,
		.far_view_distance = 99,
		.far_ring_width = 99,
		.far_missing = 2147483647,
		.far_missing_max = 2147483647,
		.far_settle_ms = 4294967295u,
		.srv_gen_us = 2147483647,
		.srv_gen_cols = 2147483647,
		.srv_gen_backlog = 2147483647,
		.cflood = 4294967295u,
		.notify_dispatch_total = 4294967295u,
		/* G9 R6 v2: every light-queue element at its widest (saturated
		 * uint16, set below) */
		.wd_main = 14,
		.wd_srv = 9,
		.wd_worker = 3,
		.wd_hb_gap_max_ms = 4294967295u,
		.world_loaded = true,
		.menu_ap_step = 2147483647,
		.menu_ap_max_step = 2147483647,
		.menu_ap_sign_reached = true,
		.save_migrate_state = UINT32_MAX,
		.save_migrate_ms = UINT32_MAX,
		.save_migrate_regions = UINT32_MAX,
		.save_migrate_chunks = UINT32_MAX,
		.save_migrate_signs = UINT32_MAX,
		.save_migrate_expected = UINT32_MAX,
		.save_migrate_verified = UINT32_MAX,
		.save_migrate_chests_rewritten = UINT32_MAX,
		.save_migrate_chests_expected = UINT32_MAX,
		.save_migrate_chests_verified = UINT32_MAX,
		.save_migrate_spawners_synthesized = UINT32_MAX,
		.save_migrate_spawners_expected = UINT32_MAX,
		.save_migrate_spawners_verified = UINT32_MAX,
		.save_fail_n = UINT32_MAX,
		.save_fail_stage = UINT32_MAX,
		.save_fail_sub = UINT32_MAX,
		.save_skip_n = UINT32_MAX,
		.save_idx_fb = UINT32_MAX,
		.music_key = UINT32_MAX,
		.music_ms = UINT32_MAX,
		.music_underruns = UINT32_MAX,
		.music_starts = UINT32_MAX,
		.music_rejects = UINT32_MAX,
		.music_dur = UINT32_MAX,
		.mp_reconnect_cycles = UINT32_MAX,
		.mp_reconnect_target = UINT32_MAX,
		.mp_reconnect_wedge = true,
		.creative = true,
		.tel_fail = UINT32_MAX,
		.tel_last_errno = INT_MIN,
		.tel_quiesced = true,
		/* Every sender-stats field at ITS OWN widest: the eleven uint32s at
		 * UINT32_MAX, and last_poll_ret/last_send_ret at INT32_MIN, whose
		 * "-2147483648" is one char wider than any unsigned. `stage` is the
		 * one exception that is NOT its type's max: the formatter masks it
		 * to the sender's 3 bits (see the mask comment there), so 7 IS its
		 * widest reachable wire value. */
		.tel = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
			UINT32_MAX, UINT32_MAX, 7u, UINT32_MAX, UINT32_MAX, UINT32_MAX,
			UINT32_MAX, INT32_MIN, UINT32_MAX, INT32_MIN},
		.frame_counter = UINT32_MAX,
		.mem2_carve_free_kb = INT_MIN,
		/* S-A3 at ITS widest: the two flags are bool (one digit each by
		 * type), split_toggle_ms is a saturated uint32, and split_last_ok is
		 * fed INT_MIN on purpose -- the formatter clamps it to its -1/0/1
		 * domain, so "widest" for that key is 2 characters and this asserts
		 * the clamp instead of merely trusting the comment. */
		.split_live = true,
		.split_pending = true,
		.split_toggle_ms = UINT32_MAX,
		.split_last_ok = INT_MIN,
		.chunks_meshed = UINT32_MAX,
		.near_missing = 2147483647,
		.near_mesh_pending = 2147483647,
		.near_missing_max = 2147483647,
		.near_settle_ms = UINT32_MAX,
		.edit_to_visible_frames = UINT32_MAX,
		.load_screen_ms = UINT32_MAX,
		.player_health = INT_MIN,
		.loading_screen = true,
		.frame_evidence = {UINT32_MAX, UINT32_MAX, UINT32_MAX,
			UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT64_MAX,
			UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX},
		.far_storage = INT_MAX,
		.server_time = UINT32_MAX,
		.storage_enabled = true,
		.op = UINT32_MAX,
		.oph = UINT32_MAX,
		.opc = UINT32_MAX,
		.opf = UINT32_MAX,
		.oer = UINT32_MAX,
		.orc = UINT32_MAX,
		.ocy = UINT32_MAX,
		.oex = UINT32_MAX,
		.owu = UINT32_MAX,
		.db = UINT32_MAX,
		.ds = UINT32_MAX,
		.dln = UINT32_MAX,
		.dls = UINT32_MAX,
		.dlp = UINT32_MAX,
		.dlc = 1,
	};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	for(size_t i = 0; i < sizeof(hb.server_work_us) / sizeof(hb.server_work_us[0]); i++)
		hb.server_work_us[i] = UINT32_MAX;
	for(int i = 0; i < 20; i++) hb.frame_evidence.worst_parts_us[i] = UINT32_MAX;
	for(int i = 0; i < 14; i++) hb.world_work_us[i] = UINT32_MAX;
	hb.guard_scan_us[0] = hb.guard_scan_us[1] = UINT32_MAX;
	for(int i = 0; i < HW_TELEMETRY_LQ_N; i++)
		hb.lq[i] = UINT16_MAX;
	for(int i = 0; i < HW_TELEMETRY_LQD_N; i++)
		hb.lqd[i] = UINT32_MAX; /* G9: all measured fields unsaturated */
	hb.lqd[12] = 3; hb.lqd[13] = 0; /* v3 reserved schema slots */
	size_t n = hw_telemetry_format_heartbeat(
		buf, sizeof(buf),
		"123456789012345678901234567890123456789012345678901234567890123",
		"perf_stress_5m", &hb);
	assert(n && n < sizeof buf && strlen(buf) == n);
	assert(strstr(buf, "\"lfstop\":[4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,"));
	hw_telemetry_test_light_stop_reset();
	n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"perf_stress_5m", &hb);
	fprintf(stderr, "max heartbeat bytes: %zu / %zu\n", n, sizeof(buf));
	assert(n < sizeof(buf));
	assert(strlen(buf) == n);
	assert(strstr(buf, "\"ms_lod\":12345.67"));
	assert(strstr(buf, "\"ms_build_max\":12345.67"));
	assert(strstr(buf, "\"mesh_trunc\":4294967295"));
	assert(strstr(buf, "\"near_evict_defer\":4294967295"));
	assert(strstr(buf, "\"hblk\":2147483647"));
	assert(strstr(buf, "\"htop_kb\":2147483647"));
	assert(strstr(buf, "\"fring\":99"));
	assert(strstr(buf, "\"far_missing\":2147483647"));
	assert(strstr(buf, "\"far_missing_max\":2147483647"));
	assert(strstr(buf, "\"far_settle_ms\":4294967295"));
	assert(strstr(buf, "\"srv_gen_us\":2147483647"));
	assert(strstr(buf, "\"srv_gen_cols\":2147483647"));
	assert(strstr(buf, "\"srv_gen_backlog\":2147483647"));
	assert(strstr(buf, "\"ndisp\":4294967295"));
	/* G9 R6 v2: the 26-entry light-queue array, every element at its
	 * widest (65535, the saturated uint16) */
	assert(strstr(buf, "\"ndisp\":4294967295,\"lq\":[65535,65535,65535,"
		"65535,65535,65535,65535,65535,65535,65535,65535,65535,65535,65535,"
		"65535,65535,65535,65535,65535,65535,65535,65535,65535,65535,65535,"
		"65535],\"lqd_v\":3,\"lqd\":["
		"4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,3,0,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295],"
		"\"wd_main\""));
	assert(strstr(buf, "\"wd_main\":14"));
	assert(strstr(buf, "\"wd_srv\":9"));
	assert(strstr(buf, "\"wd_worker\":3"));
	assert(strstr(buf, "\"wd_hb_gap_max_ms\":4294967295"));
	assert(strstr(buf, "\"world_loaded\":true,"));
	assert(strstr(buf, "\"map_step\":2147483647"));
	assert(strstr(buf, "\"map_max\":2147483647"));
	assert(strstr(buf, "\"map_sign\":true,"));
	assert(strstr(buf, "\"smig_verified\":4294967295,"));
	assert(strstr(buf, "\"smig_spawners_verified\":4294967295,"));
	assert(strstr(buf, "\"save_fail_n\":4294967295,\"save_fail_stage\":4294967295,"
						"\"save_fail_sub\":4294967295,\"save_skip_n\":4294967295,"
						"\"save_idx_fb\":4294967295,"));
	// Take-49 follow-up (MP world-install probe): the mp_*/wl_* stage fields
	// close the heartbeat now; this hb literal sets none of them. The S3
	// music_*  trio (2026-08-31) closes it after that -- set to UINT32_MAX
	// here since they ARE part of this test's "full payload" worst case.
	// T1-a..d perf telemetry hook (2026-09-03): dlcalls/tris (both 0 here,
	// unset by this hb literal) now close the heartbeat after `creative`.
	// P2-c telemetry hook (2026-09-03, lane/perf-t1-ramp-slice): ms_mesh_
	// worker/_max + mem2_lock_wait now close the heartbeat after tris.
	// T-a/T-b/T-c telemetry-robustness hook (2026-09-03, lane/telemetry-
	// robust): tel_fail/tel_last_errno/tel_quiesced/frame_counter/
	// mem2_carve_free_kb now close the heartbeat after mem2_lock_wait.
	// H-1/H-2/H-3 responsiveness lane (2026-09-03): chunks_meshed/
	// near_missing/near_mesh_pending/near_missing_max/near_settle_ms/
	// edit_to_visible_frames/
	// load_screen_ms now close the heartbeat after mem2_carve_free_kb.
	// (near_mesh_pending split out of the old summed near_missing 2026-09-04.)
	assert(strstr(buf,
		"\"mp_state\":0,\"mp_gen\":0,\"mp_login\":0,\"mp_ret_kb\":0,"
		"\"mp_ret_n\":0,\"mp_ready\":0,\"mp_backlog\":0,\"mp_evt_q\":0,"
		"\"mp_evict\":0,\"mp_alloc_fail\":0,\"mp_reconn\":0,"
		"\"wl_pending\":0,\"wl_failed\":0,"
		"\"mp_rx_kb\":0,"
		// Terminal-event latch (mp-split-0912/5): zero here like the rest of
		// the mp_ block in this first pass -- the widest-payload pass below
		// saturates all three along with mp_rx_kb.
		"\"mp_end\":0,\"mp_end_phase\":0,\"mp_end_rx\":0,"
		// mp-split-0912/25: empty by contract while mp_end == 0.
		"\"mp_end_reason\":\"\","
		"\"mp_dec_phase\":0,\"mp_dec_pkt\":0,"
		"\"mp_dec_have\":0,\"mp_dec_need\":0,\"mp_move_ticks\":0,\"mp_move_samples\":0,\"rpcdrop\":0,"
		// MP admission budget (W4, design 2.7): zero in this pass like the
		// rest of the mp_ block -- the non-zero case is mp_admission_budget
		// below.
		"\"mp_adm_radius\":0,\"mp_resident_cols\":0,"
		"\"mp_backed_cols\":0,\"mp_backing_kb\":0,"
		"\"mp_backing_peak_kb\":0,\"mp_demotions\":0,"
		"\"mp_compactions\":0,\"mp_backing_refusals\":0,"
		"\"mp_ready_pending\":0,"
		"\"music_key\":4294967295,\"music_ms\":4294967295,"
		"\"music_underruns\":4294967295,\"music_starts\":4294967295,"
		"\"music_rejects\":4294967295,\"music_dur\":4294967295,"
		"\"mrs_cycles\":4294967295,\"mrs_target\":4294967295,"
		"\"mrs_wedge\":true,\"creative\":true,\"dlcalls\":0,\"tris\":0,"
		"\"ms_mesh_worker\":12345.67,\"ms_mesh_worker_max\":12345.67,"
		"\"mem2_lock_wait\":4294967295,"
		"\"tel_fail\":4294967295,\"tel_last_errno\":-2147483648,"
		"\"tel_quiesced\":true,\"frame_counter\":4294967295,"
		"\"mem2_carve_free_kb\":-2147483648,"
		"\"chunks_meshed\":4294967295,\"near_missing\":2147483647,"
		"\"near_mesh_pending\":2147483647,"
		"\"near_missing_max\":2147483647,\"near_settle_ms\":4294967295,"
		"\"edit_to_visible_frames\":4294967295,"
		"\"load_screen_ms\":4294967295,\"player_health\":-2147483648,\"loading_screen\":true,"));
	assert(strstr(buf, "\"item_nbt_exhaustions\":4294967295,"));
	assert(strstr(buf, "\"perf_duration_us\":18446744073709551615,"));
	assert(strstr(buf, "\"far_storage\":2147483647,"));
	assert(strstr(buf, "\"vi_ready_max_us\":4294967295,"));
	assert(strstr(buf, "\"vi_ready_over_8000\":4294967295,"));
	assert(strstr(buf, "\"gpu_poll_late_max_us\":4294967295,"));
	assert(strstr(buf, "\"gpu_poll_late_over_8000\":4294967295,"));
	assert(strstr(buf, "\"server_time\":4294967295,"));
	assert(strstr(buf, "\"sd_trace_max_us\":4294967295,"));
	assert(strstr(buf, "\"sd_trace_over_30ms\":4294967295,"));
	/* Sender self-telemetry at its widest: 137 bytes for the six keys. */
	assert(strstr(buf,
		"\"tel_drop\":4294967295,\"tel_it\":4294967295,"
		"\"tel_sends\":4294967295,\"tel_smax_us\":4294967295,"
		"\"tel_qmax\":4294967295,\"tel_hb_repl\":4294967295,"));
	assert(strstr(buf, "\"srv_us\":[4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295]"));
	assert(strstr(buf, "\"guard_scan_us\":[4294967295,4294967295],\"world_us\":[4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295],\"worst_parts_us\":[4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295,4294967295],"
		/* S-A3 sits between worst_parts_us and deaths, so this adjacency
		 * assert carries the new run: four keys, always emitted, at their
		 * widest (81 B -- see the line-budget assert below). */
		"\"split_live\":1,\"split_pending\":1,\"split_toggle_ms\":4294967295,"
		"\"split_last_ok\":-1,"
		"\"deaths\":0,\"death_cause\":\"none\","));
	assert(strstr(buf, "\"op\":4294967295,\"oph\":4294967295,\"opc\":4294967295,\"opf\":4294967295,\"oer\":4294967295,\"orc\":4294967295,\"ocy\":4294967295,\"oex\":4294967295,\"owu\":4294967295,\"db\":4294967295,\"ds\":4294967295,\"dln\":4294967295,\"dls\":4294967295,\"dlp\":4294967295,\"dlc\":1}"));
	/* Combined maximum-width legacy counters, anchor metadata and all samples. */
	hb.far_storage = INT_MIN;
	hb.server_time = UINT32_MAX;
	hb.tick = UINT32_MAX;
	hb.chunks_rendered = INT_MIN;
	hb.mesh_pending = INT_MIN;
	hb.mesh_stale = UINT32_MAX;
	hb.mesh_trunc = UINT32_MAX;
	hb.evict_stuck = UINT32_MAX;
	hb.near_evict_defer = UINT32_MAX;
	hb.srv_rt_us = INT_MIN;
	hb.srv_wt_us = INT_MIN;
	hb.heap_used_kb = INT_MIN;
	hb.heap_free_kb = INT_MIN;
	hb.heap_blocks = INT_MIN;
	hb.heap_top_kb = INT_MIN;
	hb.mem1_free_kb = INT_MIN;
	hb.mem2_free_kb = INT_MIN;
	hb.mem2_spill = UINT32_MAX;
	hb.mem2_oom = UINT32_MAX;
	hb.dlbad = UINT32_MAX;
	hb.dlcall = UINT32_MAX;
	hb.wpad_probe0 = INT_MIN;
	hb.wkspace_free = INT_MIN;
	hb.wkspace_total = INT_MIN;
	hb.wkspace_used = INT_MIN;
	hb.wkspace_free_blocks = INT_MIN;
	hb.near_radius = INT_MIN;
	hb.far_view_distance = INT_MIN;
	hb.far_ring_width = INT_MIN;
	hb.far_missing = INT_MIN;
	hb.far_missing_max = INT_MIN;
	hb.far_settle_ms = UINT32_MAX;
	hb.srv_gen_us = INT_MIN;
	hb.srv_gen_cols = INT_MIN;
	hb.srv_gen_backlog = INT_MIN;
	hb.srv_loop_it = UINT32_MAX;
	hb.srv_elapsed_ms = INT_MIN;
	hb.srv_ticks_pend = UINT32_MAX;
	hb.srv_partial_m = INT_MIN;
	hb.srv_sleep_ms = INT_MIN;
	hb.srv_far_us_max = INT_MIN;
	hb.cw_set_n = UINT32_MAX;
	/* push-0921/B4c (Astra gate 1 Lane B item 2): the loading screen's
	 * CUMULATIVE backstop-admission counter, lworld_ready_timeout_admits().
	 * Saturated here like every other uint32 so the worst-case line width
	 * below accounts for it. */
	hb.lw_to_admits = UINT32_MAX;
	hb.cflood = UINT32_MAX;
	hb.notify_dispatch_total = UINT32_MAX;
	hb.wd_main = UINT32_MAX;
	hb.wd_srv = UINT32_MAX;
	hb.wd_worker = UINT32_MAX;
	hb.wd_hb_gap_max_ms = UINT32_MAX;
	hb.world_loaded = false;
	hb.menu_ap_step = INT_MIN;
	hb.menu_ap_max_step = INT_MIN;
	hb.menu_ap_sign_reached = false;
	hb.save_migrate_state = UINT32_MAX;
	hb.save_migrate_ms = UINT32_MAX;
	hb.save_migrate_regions = UINT32_MAX;
	hb.save_migrate_chunks = UINT32_MAX;
	hb.save_migrate_signs = UINT32_MAX;
	hb.save_migrate_expected = UINT32_MAX;
	hb.save_migrate_verified = UINT32_MAX;
	hb.save_migrate_chests_rewritten = UINT32_MAX;
	hb.save_migrate_chests_expected = UINT32_MAX;
	hb.save_migrate_chests_verified = UINT32_MAX;
	hb.save_migrate_spawners_synthesized = UINT32_MAX;
	hb.save_migrate_spawners_expected = UINT32_MAX;
	hb.save_migrate_spawners_verified = UINT32_MAX;
	hb.save_fail_n = UINT32_MAX;
	hb.save_fail_stage = UINT32_MAX;
	hb.save_fail_sub = UINT32_MAX;
	hb.save_skip_n = UINT32_MAX;
	hb.save_idx_fb = UINT32_MAX;
	hb.mp_state = UINT32_MAX;
	hb.mp_gen = UINT32_MAX;
	hb.mp_logged_in = UINT32_MAX;
	hb.mp_ret_kb = UINT32_MAX;
	hb.mp_ret_entries = UINT32_MAX;
	hb.mp_ready = UINT32_MAX;
	hb.mp_backlog = UINT32_MAX;
	hb.mp_evt_q = UINT32_MAX;
	hb.mp_evict = UINT32_MAX;
	hb.mp_alloc_fail = UINT32_MAX;
	hb.mp_reconn = UINT32_MAX;
	hb.wl_pending = UINT32_MAX;
	hb.wl_failed = UINT32_MAX;
	hb.mp_rx_kb = UINT32_MAX;
	hb.mp_end = UINT32_MAX;
	hb.mp_end_phase = UINT32_MAX;
	hb.mp_end_rx = UINT32_MAX;
	/* mp-split-0912/25: the heartbeat's only variable-length field, so
	 * "widest" here is not a saturated integer but the most EXPENSIVE
	 * string it can hold: all 47 storable characters as control bytes,
	 * each of which JSON-escapes to SIX emitted bytes. A real kick reason
	 * is text and costs one byte per character; this is the bound a
	 * garbled or hostile peer could force, and the line-length assert
	 * below is the gate that proves it still fits the slot. */
	for(size_t i = 0; i < sizeof(hb.mp_end_reason) - 1; i++)
		hb.mp_end_reason[i] = (char)0x01;
	hb.mp_end_reason[sizeof(hb.mp_end_reason) - 1] = '\0';
	hb.mp_dec_phase = UINT32_MAX;
	hb.mp_dec_pkt = UINT32_MAX;
	hb.mp_dec_have = UINT32_MAX;
	hb.mp_dec_need = UINT32_MAX;
	/* MP admission budget (W4, design 2.7): saturated here so the worst-case
	 * line-length gate below accounts for all nine new fields. */
	hb.mp_adm_radius = UINT32_MAX;
	hb.mp_resident_cols = UINT32_MAX;
	hb.mp_backed_cols = UINT32_MAX;
	hb.mp_backing_kb = UINT32_MAX;
	hb.mp_backing_peak_kb = UINT32_MAX;
	hb.mp_demotions = UINT32_MAX;
	hb.mp_compactions = UINT32_MAX;
	hb.mp_backing_refusals = UINT32_MAX;
	hb.mp_ready_pending = UINT32_MAX;
	hb.music_key = UINT32_MAX;
	hb.music_ms = UINT32_MAX;
	hb.music_underruns = UINT32_MAX;
	hb.music_starts = UINT32_MAX;
	hb.music_rejects = UINT32_MAX;
	hb.music_dur = UINT32_MAX;
	hb.mp_reconnect_cycles = UINT32_MAX;
	hb.mp_reconnect_target = UINT32_MAX;
	hb.mp_reconnect_wedge = false;
	hb.creative = false;
	hb.dlcalls = UINT32_MAX;
	hb.tris = UINT32_MAX;
	hb.mem2_lock_wait = UINT32_MAX;
	hb.tel_fail = UINT32_MAX;
	hb.tel_last_errno = INT_MIN;
	hb.tel_quiesced = false;
	hb.frame_counter = UINT32_MAX;
	hb.mem2_carve_free_kb = INT_MIN;
	/* colcap-1006 (ASTRA-CC-R2 item 5): the carve-contiguity pair at its
	 * widest -- valid, saturated uint32. */
	hb.mem2_carve_largest_valid = true;
	hb.mem2_carve_largest_allocatable_bytes = UINT32_MAX;
	/* S-A3 (Astra H3): kept at its widest for the combined line-budget gate
	 * below -- INT_MIN again, so the clamp is exercised on this line too. */
	hb.split_live = true;
	hb.split_pending = true;
	hb.split_toggle_ms = UINT32_MAX;
	hb.split_last_ok = INT_MIN;
	hb.chunks_meshed = UINT32_MAX;
	hb.near_missing = INT_MIN;
	hb.near_mesh_pending = INT_MIN;
	hb.near_missing_max = INT_MIN;
	hb.near_settle_ms = UINT32_MAX;
	hb.edit_to_visible_frames = UINT32_MAX;
	hb.load_screen_ms = UINT32_MAX;
	hb.player_health = INT_MIN;
	hb.loading_screen = false;
	hb.build_id = "123456789012345678901234567890123456789012345678901234567890123";
	hb.anchor = (struct hw_anchor_evidence) {
		.enabled = true, .ready = false, .measuring = false, .collision = false,
		.actual_tps = 12345.67f, .separation = UINT32_MAX,
		.elapsed_ms = UINT32_MAX, .near_owed = {UINT32_MAX, UINT32_MAX},
		.oldest = {UINT32_MAX, UINT32_MAX}, .missing = {UINT32_MAX, UINT32_MAX},
		.mesh_pending = {UINT32_MAX, UINT32_MAX},
		.far_missing = {UINT32_MAX, UINT32_MAX}, .far_max = {UINT32_MAX, UINT32_MAX},
		.far_mesh_pending = {UINT32_MAX, UINT32_MAX}, .ready_streak = UINT32_MAX,
		.faults_load = {UINT32_MAX, UINT32_MAX, UINT32_MAX},
		.faults_run = {UINT32_MAX, UINT32_MAX, UINT32_MAX},
		.deaths = UINT32_MAX, .walk_tick = UINT32_MAX, .walk_stage = UINT32_MAX,
		.walk_brake = true, .walk_water = true, .walk_capture = true,
		.death_cause = "unknown", .damage_cause = "unknown",
		.tick_backlog = UINT32_MAX, .frame_count = HW_ANCHOR_FRAME_CAP,
		.frame_dropped = UINT32_MAX, .frame_total = UINT32_MAX,
		.carve_load_min = INT_MIN, .carve_run_min = INT_MIN};
	for(unsigned i = 0; i < HW_ANCHOR_FRAME_CAP; i++)
		hb.anchor.frame_us[i] = UINT32_MAX;
	/* S1-d (mp-split-0912/68): the per-owner tallies at THEIR widest too --
	 * saturated counters (10 digits each) and INT_MIN health (11 characters
	 * including the sign), so the combined line budget below is measured
	 * against the worst line these fields can produce, not a zeroed one. */
	for(unsigned p = 0; p < 2; p++) {
		for(unsigned k = 0; k < HW_ANCHOR_ACTION_COUNT; k++)
			hb.anchor.actions[p][k] = UINT32_MAX;
		hb.anchor.health[p] = INT_MIN;
	}
	/* colcap-1006 (ASTRA-CC-R3 item 2): the anchor pool block at its widest
	 * (every counter saturated, both bools true). */
	hb.pool = (struct hw_anchor_pool_evidence) {.enabled = true,
		.pb = {.column_pool_used = UINT32_MAX, .column_pool_peak = UINT32_MAX,
			.column_pool_slabs = UINT32_MAX, .column_pool_overflow = UINT32_MAX,
			.column_pool_carve_fail = UINT32_MAX, .budget_valid = true,
			.budget_wii = true, .budget_resident = UINT32_MAX,
			.budget_live_backings = UINT32_MAX, .budget_reserved = UINT32_MAX,
			.budget_prepeak = UINT32_MAX, .budget_peak = UINT32_MAX,
			.budget_waits = UINT32_MAX, .budget_phase = UINT8_MAX},
		/* item 3 at its widest: 16 slabs (the struct cap) of 3-digit
		 * occupancy, saturated display-list counters. */
		.slab_count = UINT32_MAX, .dl_lists = UINT32_MAX,
		.dl_bytes = UINT32_MAX, .event_seq = UINT32_MAX,
		.shrinks = UINT32_MAX, .shrink_fail = UINT32_MAX,
		.events_lost = UINT32_MAX, .dlo_valid = true, .pac_valid = true};
	memset(hb.pool.slab_used, 0xff, sizeof hb.pool.slab_used);
	memset(hb.pool.dlo, 0xff, sizeof hb.pool.dlo);
	memset(hb.pool.pac, 0xff, sizeof hb.pool.pac);
	/* push-0921 A11's walker-proof fields at THEIR widest, saturated here for
	 * the same reason every other counter above is: the line budget has to be
	 * measured against the worst line these fields can produce, not a zeroed
	 * one. The three masks and the flags are uint8_t, so this truncates to
	 * 255 -- three digits, which IS that type's worst case. */
	hb.np_entered = hb.np_skipped = hb.np_focus = hb.np_flags = UINT8_MAX;
	hb.np_rows = INT_MIN;
	test_rpcdrop = UINT32_MAX;
	/* residency-1005/2 + /4 item 8: the v2 per-actor residency block at its
	 * widest -- full-width rows, tick and all four induced marks. */
	for(unsigned a = 0; a < 2; a++)
		for(unsigned i = 0; i < HW_TELEMETRY_RZA_FIELDS; i++)
			hb.rza[a][i] = UINT32_MAX;
	hb.rz_tick = UINT32_MAX;
	hb.rzf = UINT32_MAX; /* item 12: the runtime fault phase mask */
	for(unsigned a = 0; a < 2; a++)
		for(unsigned i = 0; i < 8; i++) hb.rze[a][i] = UINT32_MAX;
	hb.rzi_count = HW_TELEMETRY_RZI_MAX;
	for(unsigned m = 0; m < HW_TELEMETRY_RZI_MAX; m++)
		for(unsigned i = 0; i < HW_TELEMETRY_RZI_FIELDS; i++)
			hb.rzi[m][i] = UINT32_MAX;
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf),
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(n > 0 && n < sizeof(buf) && strlen(buf) == n && buf[n-1] == '}');
	assert(strstr(buf, "\"anchor_frame_us\":[4294967295,4294967295"));
	fprintf(stderr, "combined maximum heartbeat bytes: %zu / %zu\n", n, sizeof(buf));
	if(g_worst_heartbeat_only)
		puts(buf);
	char old_cpu[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	memcpy(old_cpu, buf, n + 1);
	size_t old_size = n;
	hb.cpu.enabled = true;
	hb.cpu.clock_step_ns = hb.cpu.valid = hb.cpu.ticks = UINT32_MAX;
	hb.cpu.main_us = hb.cpu.mesher_us = hb.cpu.frames = UINT32_MAX;
	hb.cpu.packed_us = hb.cpu.clock_mode = UINT32_MAX;
	for(unsigned i = 0; i < TPS_PHASE_COUNT; i++) hb.cpu.phase_us[i] = UINT32_MAX;
	for(unsigned i = 0; i < TPS_PART_COUNT; i++) hb.cpu.nested_us[i] = UINT32_MAX;
	for(unsigned i = 0; i < 3; i++)
		hb.cpu.wait_count[i] = hb.cpu.wait_us[i] = UINT32_MAX;
	s_stage_clock_us = UINT64_MAX;
	hw_telemetry_test_set_stage_clock(stage_test_now_us, NULL);
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf),
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	fprintf(stderr, "combined maximum CPU heartbeat bytes: %zu / %zu\n", n, sizeof(buf));
	/* 8,850 -> 8,987: +137 bytes for the six 2026-09-07 sender self-
	 * telemetry keys at their widest (all UINT32_MAX); 8,987 -> 9,008:
	 * +21 for the 2026-09-08 bounded-send tel_wto at its widest; 9,008 ->
	 * 9,019: +11 (one more ",4294967295") from the 810da751 merge, where
	 * TPS_REGION_PRESERVE grew the loop-emitted cpu_nested_us array from
	 * 21 to 22 entries; 9,019 -> 9,194: +175 for the 2026-09-08 sender-
	 * STAGE run at its widest -- tel_stg 12 (masked to one digit, see the
	 * formatter), tel_stg_us 24, tel_pmax_us 25, tel_xmax_us 25, tel_abd
	 * 21, tel_pret 23, tel_prev 22, tel_sret 23.
	 *
	 * 9,194 -> 9,360: +166 for the 2026-09-08 server-loop wedge
	 * instrumentation lane's six new fields at their widest (srv_loop_it/
	 * srv_ticks_pend UINT32_MAX = 10 digits each; srv_elapsed_ms/
	 * srv_partial_m/srv_sleep_ms/srv_far_us_max INT_MIN = 11 chars incl.
	 * sign each), which is also why HW_TELEMETRY_HEARTBEAT_LINE_SIZE moved
	 * 9216 -> 10240 in the same lane (the prior slot had only 22 B left).
	 *
	 * 9,360 -> 9,382: +22 for the 2026-09-08 lane/carve-observer-boot
	 * --cw-set run-arg's cw_set_n field at its widest (UINT32_MAX, 10
	 * digits) -- see hw_run.h's cw_set field comment.
	 *
	 * 9,382 -> 9,451: +69 for the 2026-09-12 authoritative-kick lane's three
	 * terminal-latch fields at their widest (mp_end/mp_end_phase/mp_end_rx,
	 * all unsigned, UINT32_MAX = 10 digits each: 20 + 26 + 23 B including
	 * each key, colon and comma).
	 *
	 * 9,451 -> 9,712: +261 for mp-split-0912 W4's nine admission-budget
	 * fields (design 2.7), all unsigned and saturated above, so each costs
	 * its quoted key + ':' + 10 digits + ',': mp_adm_radius 27,
	 * mp_resident_cols 30, mp_backed_cols 28, mp_backing_kb 27,
	 * mp_backing_peak_kb 32, mp_demotions 26, mp_compactions 28,
	 * mp_backing_refusals 33, mp_ready_pending 30.
	 *
	 * 9,712 -> 10,013: +301 for mp-split-0912/25's mp_end_reason at ITS
	 * widest -- the heartbeat's first and only variable-length field. 15 B
	 * of quoted key + 1 colon + its own 2 quotes + 47 source characters at
	 * the 6-byte-per-byte control-character escape (282) + 1 comma. A REAL
	 * kick reason is text and costs 47 + 19 = 66 B here; the 301 is the
	 * bound a garbled or hostile peer can force, which is the number a
	 * buffer gate has to be sized against.
	 *
	 * 10,013 -> 10,094: +81 for mp-split-0912/49's four S-A3 split-toggle
	 * fields at their widest, all four ALWAYS emitted (an untoggled run has
	 * to be a visible 0/0/0/-1 line): split_live 15 B and split_pending 18 B
	 * (bool, so one digit each by type), split_toggle_ms 29 B (saturated
	 * uint32, 10 digits), split_last_ok 19 B (clamped by the formatter to its
	 * -1/0/1 domain, so 2 characters rather than the 11 INT_MIN would print
	 * -- the tel.stage-mask precedent, worth 9 B here). Each figure is
	 * quoted key + ':' + value + ','.
	 *
	 * The S-A3 block left 146 B of the then-10,240 B slot -- down from 227 B
	 * (mp_end_reason before it took 528 -> 227, and the W4 block before that
	 * 789 -> 528) and BELOW the 200 B floor the cw_set_n field's own addition
	 * was gated on. That was recorded here as a HEADROOM WARNING rather than
	 * quietly absorbed, with the bump deliberately deferred: the slot also
	 * sizes hw_telemetry.c's s_pre_lines[] static and two ~10 KB stack frames
	 * on a platform where a large frame has broken boot before, so it is a
	 * hardware-risk change of its own and did not belong in a telemetry-field
	 * lane.
	 *
	 * mp-split-0912/54 (S-A7) is that lane: HW_TELEMETRY_HEARTBEAT_LINE_SIZE
	 * moved 10,240 -> 12,288, so the SAME measured worst case (10,094 B -- the
	 * payload did not change, only the slot) now leaves 2,194 B. The per-
	 * consumer byte accounting for the bump is in hw_telemetry.h's comment on
	 * the constant; nothing here should change until a new FIELD lands. An
	 * overflow could not corrupt anything -- send_line_with refuses any line
	 * longer than the slot as an -EMSGSIZE producer reject, and THIS assert
	 * fails the build loudly first -- but the numbers ARE the real gate, not
	 * this comment. The next heartbeat field to be added should still check
	 * the spare asserted below before assuming it fits.
	 *
	 * 10,094 -> 10,283: +189 for mp-split-0912/68 (S1-d), the three per-owner
	 * keys at the END of the anchor block, all three ALWAYS emitted when that
	 * block is (a guest that did nothing has to be a visible row of zeros, not
	 * a missing key). At their widest: act0 and act1 are 75 B each (leading
	 * comma 1 + quoted key 6 + colon 1 + brackets 2 + six saturated uint32 at
	 * 10 digits + five separators), and act_health is 39 B (comma 1 + quoted
	 * key 12 + colon 1 + brackets 2 + two INT_MIN at 11 characters + one
	 * separator). That leaves 2,005 B of the 12,288 slot -- above the 200 B
	 * floor the cw_set_n addition was gated on, and above the 512 B margin
	 * this lane was asked to keep.
	 *
	 * 10,283 -> 10,309: +26 for push-0921/B4c's `lw_to_admits`, ALWAYS
	 * emitted (a missing key is a collector FAIL for the two 10-minute MP
	 * profiles, so it may never be conditional). At its widest: key 14 B
	 * ("lw_to_admits" plus its quotes) + colon 1 + a saturated uint32 at 10
	 * digits + the separator 1. On its own branch that left 1,979 B.
	 *
	 * push-0921 A11: the five walker-proof fields at THEIR widest. The three
	 * masks and the flags are uint8_t by type (7 and 5 bits by construction),
	 * so UINT32_MAX assigned above truncates to 255 -- 3 digits, which IS the
	 * type's worst case, the same reasoning split_live/split_last_ok already
	 * use. np_rows is a plain int and budgets INT_MIN's 11 characters.
	 *
	 * 10,283 -> 10,369 on lane A's own branch: +86. np_entered 17 B and
	 * np_skipped 17 B (comma 1 + quoted key 12 + colon 1 + 3 digits), np_focus
	 * 15 and np_flags 15 (quoted key 10), np_rows 22 (quoted key 9 + colon 1 +
	 * 11 characters + comma 1).
	 *
	 * THIS BUILD IS THE UNION of the two lanes, so both additions are spent
	 * here and the worst case is measured ONCE for the merged formatter:
	 * 10,283 + 26 + 86 + 26 for saturated test-clock up_ms, plus 38 B
	 * for B14's two zero-valued cadence keys, plus 21 B for rpcdrop at
	 * UINT32_MAX = 10,480 of the 12,288 slot, leaving 1,808 B -- above
	 * the 512 B margin the S-A7 lane asked for and well above the 200 B floor
	 * asserted below. Neither lane needs to move
	 * HW_TELEMETRY_HEARTBEAT_LINE_SIZE.
	 *
	 * 10,480 -> 10,586: +106 for lava-aabb-0924/H1's four chunk-save failure
	 * keys, ALWAYS emitted (a healthy run is a visible 0/0/0/N row). At their
	 * widest: save_fail_n 25 B, save_fail_stage 29 B, save_fail_sub 27 B,
	 * save_skip_n 25 B (each: quoted key + colon + saturated uint32 at 10
	 * digits + comma). Leaves 1,702 B of the 12,288 slot -- above the 512 B
	 * margin and the 200 B floor; the assert below is the gate.
	 *
	 * 10,586 -> 10,611: +25 for the H2 review fix (4) key save_idx_fb
	 * (quoted key 13 + colon 1 + saturated uint32 10 + comma 1), leaving
	 * 1,677 B. */
	/* Eight saturated TNT scalars add 110 bytes; 1567 bytes remain.
	 * residency-1005/2 round 3: the per-actor "rza" rows add 152 (`,"rza":[[`
	 * 9 + two rows of 14 values saturated at 9999 = 4 digits + 13 commas +
	 * `,[` / `]` / `]]` framing); 1415 bytes remain. The split-dims worst
	 * case below is the binding one (it must keep 200 B spare).
	 * residency-1005/4 closure item 8, schema v2: `,"rzv":2` 8 + `,"rzt":`
	 * + 10 digits 17 + `,"rza":[` 8 + two rows of 22 unsaturated uint32
	 * (243 each: brackets, 220 digits, 21 commas) + 1 separating comma + `]`
	 * + `,"rzi":[` 8 + four marks of 5 values (56 each) + 3 commas + `]` =
	 * 757 B, replacing the round-3 152: +605 -> 11,478; item 12's
	 * `,"rzf":` + 10 digits adds 17 -> 11,495.
	 * I07 merge (residency + G9): both blocks above are present in the
	 * merged line; RE-MEASURED at I07 (not hand-summed): 11,658, leaving 1,654.
	 * 10,721 -> 10,871: +150 for G9 R6's light-queue array at its widest
	 * ("lq":[ + 13 saturated uint32 + 12 commas + ], + comma), leaving
	 * 1,417 B -- above the 512 B margin and the 200 B floor. (The widest
	 * split_dims line below moves 11,918 -> 12,068 and still clears its
	 * 200 B floor by 20 B.)
	 * 10,871 -> 10,884: +13 for ASTRA-G9-REVIEW-2 item 5's v2 array (26
	 * saturating uint16 = 163 B at its widest, replacing the 150 B v1),
	 * leaving 1,404 B; the widest split_dims line moves 12,068 -> 12,081,
	 * 7 B above its 200 B floor (asserted exactly below). */
	fprintf(stderr, "maximal heartbeat with rz v2: %zu\n", n);
	assert(strstr(buf, ",\"rzv\":2,\"rzt\":4294967295,\"rzf\":4294967295,"
		"\"rza\":[[4294967295,"));
	assert(strstr(buf, "4294967295]],\"rzi\":[[4294967295,"));
	/* M3 merged production measurement: pool/receipts + lqd v3,
	 * with G9 pacing dormant and wpay, occupy 12,981 bytes. */
	assert(n == 12981 && n < sizeof(buf) && strlen(buf) == n && buf[n - 1] == '}');
	assert(strstr(buf, ",\"pac\":[4294967295,4294967295,4294967295,4294967295,"
		"4294967295,4294967295,4294967295,4294967295,4294967295]"));
	assert(strstr(buf, ",\"dlo\":[4294967295,4294967295,4294967295,"));
	assert(strstr(buf, ",\"cpv\":3,\"column_pool_used\":4294967295,"));
	assert(strstr(buf, ",\"cpe\":[4294967295,4294967295,4294967295,4294967295]"));
	assert(strstr(buf, ",\"cps\":[255,255,255,255,255,255,255,255,255,255,"
		"255,255,255,255,255,255],\"dll\":4294967295,\"dlb\":4294967295"));
	assert(strstr(buf, "\"budget_waits\":4294967295,\"budget_phase\":255"));
	assert(strstr(buf, "\"mp_move_samples\":0,\"rpcdrop\":4294967295,"));
	assert(strstr(buf, "\"up_ms\":18446744073709551"));
	{
		/* REL-MP-FIX3b: "rskip" is emitted only when non-zero, which only a
		 * remote session can make it, so the split/dims/anchor worst cases
		 * keep their exact bytes (rskip stays 0 there). Its own cost is 19 B;
		 * measured on this maximal line with the opt-in G9 pacing + lease rows
		 * (the only other blocks an MP line can carry), the production slot
		 * keeps its >= 200 B spare floor. */
		static char mp[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
		const char* id = "123456789012345678901234567890123456789012345678901234567890123";
		size_t base = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(base > 0 && !strstr(mp, "\"rskip\""));
		hb.rskip = UINT32_MAX;
		size_t with = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(with == base + 19 && strstr(mp, ",\"rskip\":4294967295,"));
		/* REL-MP-FIX3d: "rns" (remote relight no-slot seeds) follows the same
		 * only-when-non-zero rule; 17 B, inside the same spare floor below. */
		assert(!strstr(mp, "\"rns\""));
		hb.rns = UINT32_MAX;
		size_t with_rns = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(with_rns == with + 17 && strstr(mp, ",\"rskip\":4294967295,\"rns\":4294967295,"));
		with = with_rns;
		/* REL-MP-COREFIRST: "lwc" (remote safe-core gauges) only when
		 * lwc_present, which main.c sets only in a remote session; at its
		 * widest `,"lwc":[` 8 + four saturated uint32 40 + 3 commas + `]`
		 * = 52 B, inside the same spare floor below. */
		assert(!strstr(mp, "\"lwc\""));
		hb.lwc_present = true;
		for(unsigned i = 0; i < 4; i++) hb.lwc[i] = UINT32_MAX;
		size_t with_lwc = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(with_lwc == with + 52 && strstr(mp, ",\"rns\":4294967295,\"lwc\":["
			"4294967295,4294967295,4294967295,4294967295],"));
		with = with_lwc;
		/* nether-dark/1: "blc" (client vs server block-light census) only
		 * when blc_present; at its widest `,"blc":[` 8 + INT32_MIN 11 + six
		 * saturated uint32 60 + 6 commas + `]` = 86 B, inside the floor. */
		assert(!strstr(mp, "\"blc\""));
		hb.blc_present = true;
		hb.blc_dim = INT32_MIN;
		for(unsigned i = 0; i < 6; i++) hb.blc[i] = UINT32_MAX;
		size_t with_blc = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(with_blc == with + 86 && strstr(mp, "4294967295],\"blc\":[-2147483648,"
			"4294967295,4294967295,4294967295,4294967295,4294967295,4294967295]"));
		with = with_blc;
		/* hw1030n: "ssw" (spawn-search progress) only while the search
		 * runs; at its widest `,"ssw":[` 8 + 2 x 10 + `,` + `]` = 30 B. */
		assert(!strstr(mp, "\"ssw\""));
		hb.ssw_present = true;
		hb.ssw[0] = hb.ssw[1] = UINT32_MAX;
		size_t with_ssw = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		assert(with_ssw == with + 30 && strstr(mp, "4294967295],\"ssw\":[4294967295,4294967295]"));
		with = with_ssw;
		hb.g9p_present = true;
		for(unsigned i = 0; i < 22; i++) hb.g9p[i] = UINT32_MAX;
		hb.g9_lease = (struct g9_priority_lease){.enabled = true, .cancelled = true,
			.active = true, .boosted = true, .parked = true};
		memset(&hb.g9_lease.stats, 0xFF, sizeof hb.g9_lease.stats);
		size_t all = hw_telemetry_format_heartbeat(mp, sizeof mp, id, "mp_lan_walk_10m", &hb);
		fprintf(stderr, "FIX3b maximal MP line + rskip + pacing + lease: %zu / %zu, spare %zu\n",
			all, sizeof mp, sizeof mp - all);
		assert(all > with && all < sizeof mp && strlen(mp) == all && sizeof mp - all >= 200);
		hb.rskip = 0;
		hb.rns = 0;
		hb.lwc_present = false;
		memset(hb.lwc, 0, sizeof hb.lwc);
		hb.blc_present = false;
		hb.ssw_present = false;
		memset(hb.ssw, 0, sizeof hb.ssw);
		hb.blc_dim = 0;
		memset(hb.blc, 0, sizeof hb.blc);
		hb.g9p_present = false;
		memset(hb.g9p, 0, sizeof hb.g9p);
		hb.g9_lease = (struct g9_priority_lease){0};
	}
	/* P2's widest added row must share this exact maximum, not a small row. */
	hb.guest = true;
	hb.gx = -FLT_MAX;
	hb.gz = -FLT_MAX;
	hw_telemetry_split_guest_eye(-FLT_MAX, INT_MIN, INT_MIN);
	size_t p2_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_play_8m", &hb);
	assert(p2_n < HW_TELEMETRY_HEARTBEAT_LINE_SIZE && strlen(buf) == p2_n);
	assert(strstr(buf, "\"guest_head_block\":-2147483648,\"guest_air\":-2147483648"));
	printf("PASS maximal P2 heartbeat: %zu / %u bytes\n", p2_n,
		HW_TELEMETRY_HEARTBEAT_LINE_SIZE);
	/* Measure the full-width non-dims P2 row with dormant G9 pacing armed. */
	hb.g9p_present = true;
	for(unsigned i = 0; i < 22; i++) hb.g9p[i] = UINT32_MAX;
	size_t p2_pacing_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(p2_pacing_n == 13425 && sizeof buf - p2_pacing_n >= 200
		&& p2_pacing_n < sizeof buf && strlen(buf) == p2_pacing_n
		&& buf[p2_pacing_n - 1] == '}');
	printf("PASS maximal non-dims P2 + G9 pacing heartbeat: %zu / %u bytes\n",
		p2_pacing_n, HW_TELEMETRY_HEARTBEAT_LINE_SIZE);
	hb.g9p_present = false;
	/* G8's optional budget block must fit beside the full production payload
	 * and the widest guest row, not merely in a larger formatter-test buffer. */
	hb.dims = (struct hw_split_dims_evidence) {
		.enabled = true, .dim_v0 = INT_MIN, .dim_v1 = INT_MIN,
		.views_live = UINT32_MAX, .phase = "host_trip",
		.srv_dim_host = INT_MIN, .srv_dim_guest = INT_MIN,
		.host_phase = "timeout", .host_commits = UINT32_MAX,
		.slot1_cols = INT_MIN, .rel_sent = UINT32_MAX, .rel_rx = UINT32_MAX,
		.rel_slot = INT_MIN, .wslot_v0 = INT_MIN, .wslot_v1 = INT_MIN,
		.pb = {.column_pool_used = UINT32_MAX, .column_pool_peak = UINT32_MAX,
		.column_pool_slabs = UINT32_MAX, .column_pool_overflow = UINT32_MAX,
		.column_pool_carve_fail = UINT32_MAX,
		.budget_resident = UINT32_MAX, .budget_live_backings = UINT32_MAX,
		.budget_reserved = UINT32_MAX, .budget_prepeak = UINT32_MAX,
		.budget_peak = UINT32_MAX, .budget_waits = UINT32_MAX,
		.budget_phase = UINT8_MAX}, .transfer_request = UINT32_MAX,
		.guest_commits = UINT32_MAX, .transfer_actor = UINT8_MAX,
		.transfer_state = UINT8_MAX,
		.host_rb_id = UINT32_MAX, .guest_rb_id = UINT32_MAX,
		.host_rb_reason = UINT8_MAX, .guest_rb_reason = UINT8_MAX,
	};
	size_t dims_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_dims_6m", &hb);
	fprintf(stderr, "maximal G8 budget heartbeat (with rza): %zu / %zu\n",
		dims_n, sizeof buf);
	assert(dims_n > p2_n && dims_n + 200 < sizeof buf
		&& strlen(buf) == dims_n && buf[dims_n - 1] == '}');
	/* M3: saturated P2 + dims pool + lqd v3, pacing dormant. */
	assert(sizeof buf == HW_TELEMETRY_HEARTBEAT_LINE_SIZE && dims_n == 13542);
	/* JOIN-BOUND: the guest_join row is absent unless a Join waits (legacy
	 * bytes above), exact when present, and fits beside this widest line. */
	assert(!strstr(buf, "\"guest_join\""));
	hb.guest_join_valid = true;
	hb.guest_join[0] = 4; hb.guest_join[1] = 8; hb.guest_join[2] = 599;
	size_t gj_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_dims_6m", &hb);
	assert(strstr(buf, ",\"guest_join\":[4,8,599]") && buf[gj_n - 1] == '}');
	assert(gj_n == dims_n + strlen(",\"guest_join\":[4,8,599]"));
	hb.guest_join[0] = UINT32_MAX; hb.guest_join[1] = UINT32_MAX; hb.guest_join[2] = UINT32_MAX;
	gj_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_dims_6m", &hb);
	assert(gj_n + 200 < sizeof buf && strlen(buf) == gj_n && buf[gj_n - 1] == '}');
	printf("PASS JOIN-BOUND guest_join row: absent when idle, exact, widest line %zu / %zu\n",
		gj_n, sizeof buf);
	/* JOIN-BOUND: the join_fault row is absent until a fault is counted,
	 * exact when present, and fits beside the widest line and guest_join. */
	assert(!strstr(buf, "\"join_fault\""));
	hb.join_fault_valid = true;
	hb.join_fault[0] = UINT32_MAX; hb.join_fault[1] = UINT32_MAX; hb.join_fault[2] = UINT32_MAX;
	size_t jf_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_dims_6m", &hb);
	assert(jf_n == gj_n + strlen(",\"join_fault\":[4294967295,4294967295,4294967295]"));
	assert(strstr(buf, ",\"guest_join\":[4294967295,4294967295,4294967295],\"join_fault\":[4294967295,4294967295,4294967295]"));
	assert(jf_n + 200 < sizeof buf && strlen(buf) == jf_n && buf[jf_n - 1] == '}');
	hb.join_fault[0] = 1; hb.join_fault[1] = 0; hb.join_fault[2] = 2;
	(void)hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_dims_6m", &hb);
	assert(strstr(buf, ",\"join_fault\":[1,0,2]"));
	puts("PASS JOIN-BOUND join_fault row: absent until a fault, exact, fits the widest line");
	hb.join_fault_valid = false;
	memset(hb.join_fault, 0, sizeof hb.join_fault);
	hb.guest_join_valid = false;
	memset(hb.guest_join, 0, sizeof hb.guest_join);
	{
		const char* first = strstr(buf, "\"column_pool_used\"");
		assert(first && !strstr(first + 1, "\"column_pool_used\""));
		assert(!strstr(buf, "\"dlo\"")); /* never beside the dims block */
		assert(strstr(buf, ",\"cpv\":3,\"cps\":["));
		/* P2FIRST: order 0 (above) never names the field; order 1 adds
		 * exactly ,"dims_order":1 after wslot_v1 and still fits. */
		assert(!strstr(buf, "dims_order"));
		hb.dims.order = 1;
		size_t order_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_dims_6m", &hb);
		assert(order_n == dims_n + 15 && order_n + 200 < sizeof buf);
		assert(strstr(buf, ",\"wslot_v1\":-2147483648,\"dims_order\":1,"));
		hb.dims.order = 0;
		dims_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_dims_6m", &hb);
		assert(dims_n == 13542 && !strstr(buf, "dims_order"));
	}
	/* New opt-in field must fit alongside the existing maximal dims payload. */
	hb.g9p_present = true;
	for(unsigned i = 0; i < 22; i++) hb.g9p[i] = UINT32_MAX;
	size_t pacing_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(pacing_n < sizeof buf && strlen(buf) == pacing_n && buf[pacing_n-1] == '}');
	assert(strstr(buf, "\"g9p_v\":1"));
	assert(pacing_n == 13804 && sizeof buf - pacing_n >= 200);
	/* MEMLEAK attribution must fit the real saturated split+pacing record,
	 * including UINT32_MAX counters, without widening any transport slot. */
	hb.mem1_census_valid = true;
	for(unsigned i = 0; i < 4; i++) hb.mem1_owner_bytes[i] = UINT32_MAX;
	hb.heap_column_bytes = hb.heap_light_bytes = UINT32_MAX;
	size_t census_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(census_n > pacing_n && census_n < sizeof buf);
	assert(strlen(buf) == census_n && buf[census_n - 1] == '}');
	assert(strstr(buf, "\"m1k\":[4194304,4194304,4194304,4194304,4194304,4194304]"));
	hw_telemetry_light_stop(&stop);
	size_t stop_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(stop_n > census_n && stop_n < sizeof buf && strlen(buf) == stop_n
		&& buf[stop_n - 1] == '}' && strstr(buf, "\"lfstop\":["));
	fprintf(stderr, "PASS LFREASON maximum census+stop: %zu / %zu bytes\n", stop_n, sizeof buf);
	hw_telemetry_test_light_stop_reset();
	/* Like snprintf, the formatter returns the required length on truncation;
	 * its caller refuses records whose required length reaches capacity. */
	assert(hw_telemetry_format_heartbeat(buf, census_n,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb) == census_n && strlen(buf) == census_n - 1);
	fprintf(stderr, "PASS MEMLEAK maximum census: %zu / %zu bytes\n", census_n, sizeof buf);
	hb.mem1_census_valid = false;
	hb.g9_lease = (struct g9_priority_lease){.enabled=true, .cancelled=true,
		.stats={.acquired=UINT32_MAX, .restored=UINT32_MAX, .cancelled=UINT32_MAX,
		.faults=UINT32_MAX, .lease_pops=UINT32_MAX, .pops_max=UINT32_MAX,
		.pops_last=UINT32_MAX, .lease_max_us=UINT32_MAX, .service_max_us=UINT32_MAX,
		.priority_sets=UINT32_MAX, .sender_sets=UINT32_MAX, .services=UINT32_MAX,
		.timer_restores=UINT32_MAX}, .active=true, .boosted=true, .parked=true};
	size_t lease_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	/* OFF keeps its original 200-B spare. The fixed-width ON record uses
	 * that reserved space, with an exact worst-case bound and no cap growth. */
	assert(lease_n == pacing_n + 142 && lease_n + 50 < sizeof buf && strlen(buf) == lease_n);
	hb.mem1_census_valid = true;
	size_t combined_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(combined_n == lease_n + 56 && combined_n < sizeof buf
		&& strlen(buf) == combined_n && buf[combined_n - 1] == '}');
	/* PAYLOADS-TELEMETRY: updated frozen formatter adds only 9-byte wpay.
	 * Includes lease + pacing + census.
	 * Pin every serialized byte with FNV-1a as well as the exact slot budget. */
	uint64_t saturated_hash = UINT64_C(14695981039346656037);
	for(size_t i = 0; i < combined_n; i++)
		saturated_hash = (saturated_hash ^ (unsigned char)buf[i]) * UINT64_C(1099511628211);
	fprintf(stderr, "ZLIBPOOL saturated HEAD: %zu bytes, fnv1a=%llu\n",
		combined_n, (unsigned long long)saturated_hash);
	assert(combined_n == 14002 && sizeof buf == 14004);
	if(g_worst_heartbeat_only) printf("ZLIBPOOL_SATURATED:%s\n", buf);
	assert(saturated_hash == UINT64_C(6178021620799679263));
	{
		/* PERF-STALL tail at full width (13 + 7 x UINT32_MAX, paused false):
		 * the saturated record has 1 B spare, so no piece fits and the line is
		 * the same 14,002 bytes (same hash), never the OVERFLOW substitute. */
		for(unsigned k = 0; k < 13; k++) hb.tks[k] = UINT32_MAX;
		for(unsigned k = 0; k < 7; k++) hb.srv_why[k] = UINT32_MAX;
		for(unsigned k = 0; k < 12; k++) hb.fxs[k] = UINT32_MAX; /* C76 */
		hb.paused = false;
		size_t tail_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_anchor_6m", &hb);
		uint64_t tail_hash = UINT64_C(14695981039346656037);
		for(size_t i = 0; i < tail_n; i++)
			tail_hash = (tail_hash ^ (unsigned char)buf[i]) * UINT64_C(1099511628211);
		assert(tail_n == 14002 && strlen(buf) == tail_n && tail_hash == saturated_hash);
		assert(!strstr(buf, "\"paused\"") && !strstr(buf, "\"overflow\"")
			&& !strstr(buf, "\"fxs\""));
		fprintf(stderr, "PASS PERF-STALL full-width tail on the saturated record: %zu / %zu (left out)\n",
			tail_n, sizeof buf);
		memset(hb.tks, 0, sizeof hb.tks);
		memset(hb.srv_why, 0, sizeof hb.srv_why);
		memset(hb.fxs, 0, sizeof hb.fxs);
	}
	hb.mem1_census_valid = false;
	assert(strstr(buf, "\"g9l_v\":2,\"g9l\":[4294967295,4294967295,4294967295"));
	assert(strstr(buf, ",4294967295,15]"));
	hb.g9_lease.enabled = false;
	assert(hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb) == pacing_n);
	assert(!strstr(buf, "\"g9l\""));
	{
		/* PERF-STALL tail at full width beside the 13,795 B pacing record:
		 * "paused" (+15) and "srv_why" (+89) fit whole; the 151 B "tks" piece
		 * would not, so it is left out whole -- priority order, no truncation. */
		for(unsigned k = 0; k < 13; k++) hb.tks[k] = UINT32_MAX;
		for(unsigned k = 0; k < 7; k++) hb.srv_why[k] = UINT32_MAX;
		for(unsigned k = 0; k < 12; k++) hb.fxs[k] = UINT32_MAX; /* C76: left out too */
		size_t tail_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_anchor_6m", &hb);
		assert(tail_n == pacing_n + 15 + 89 && tail_n < sizeof buf
			&& strlen(buf) == tail_n && buf[tail_n - 1] == '}');
		assert(strstr(buf, ",\"paused\":false,\"srv_why\":[4294967295,"));
		assert(!strstr(buf, "\"tks\"") && !strstr(buf, "\"fxs\""));
		memset(hb.fxs, 0, sizeof hb.fxs);
		/* With the line 151 B shorter (no g9p) the full-width tks fits too. */
		hb.g9p_present = false;
		size_t all_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_anchor_6m", &hb);
		assert(all_n < sizeof buf && strlen(buf) == all_n && buf[all_n - 1] == '}');
		assert(strstr(buf, ",\"tks\":[4294967295,") && strstr(buf, "\"paused\":false"));
		fprintf(stderr, "PASS PERF-STALL tail: pacing %zu -> %zu (tks left out), no g9p %zu with tks\n",
			pacing_n, tail_n, all_n);
		hb.g9p_present = true;
		memset(hb.tks, 0, sizeof hb.tks);
		memset(hb.srv_why, 0, sizeof hb.srv_why);
		assert(hw_telemetry_format_heartbeat(buf, sizeof buf,
			"123456789012345678901234567890123456789012345678901234567890123",
			"split_anchor_6m", &hb) == pacing_n);
	}
	/* L225 must preserve the same production-slot spare floor with window
	 * FPS present, not only with legacy callers. "wf" replaces "fps". */
	hb.fps_window_present = true;
	size_t fps_n = hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	fprintf(stderr, "L225 maximal dims + pacing + window FPS: %zu / %zu bytes, spare %zu (floor 200)\n",
		fps_n, sizeof buf, sizeof buf - fps_n);
	assert(fps_n < sizeof buf && strlen(buf) == fps_n && sizeof buf - fps_n >= 200);
	assert(fps_n + 1 == pacing_n && strstr(buf, "\"wf\":59.99,")
		&& !strstr(buf, "\"fps\":"));
	hb.fps_window_present = false;
	hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	printf("PASS maximal dims + G9 pacing heartbeat: %zu / %u bytes\n",
		pacing_n, HW_TELEMETRY_HEARTBEAT_LINE_SIZE);
	assert(strstr(buf, "\"budget_peak\":4294967295"));
	assert(strstr(buf, "\"host_rb_id\":4294967295,\"host_rb_reason\":255,"
		"\"guest_rb_id\":4294967295,\"guest_rb_reason\":255"));
	printf("PASS maximal G8 budget heartbeat: %zu / %u bytes\n", dims_n,
		HW_TELEMETRY_HEARTBEAT_LINE_SIZE);
	/* colcap-1006 (R4 point 9; Sol review R3 Major 1): the widest heartbeat
	 * END TO END through the production async path -- formatter, the ring's
	 * priority lane, the sender's byte loop -- not merely into a formatter
	 * buffer. Before CW_TEL_LINE was raised to the formatter's size, this
	 * line (13,103 B) was formatted and then refused by the 9,216 B ring. */
	{
		static char widest[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
		memcpy(widest, buf, pacing_n + 1);
		struct hw_telemetry_config cfg = {.enabled = true,
			.host = "127.0.0.1", .port = 39017,
			.run_id = "123456789012345678901234567890123456789012345678901234567890123",
			.profile = "split_anchor_6m"};
		assert(hw_telemetry_init(&cfg));
		hw_telemetry_test_async_sender_begin();
		hw_telemetry_emit_heartbeat(&hb);
		static struct async_wire_capture capture;
		memset(&capture, 0, sizeof capture);
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 1);
		assert(capture.size == pacing_n + 1 && capture.bytes[pacing_n] == '\n');
		assert(memcmp(capture.bytes, widest, pacing_n) == 0);
		/* The lane's FIFO fallback (consumer busy with the lane) carries the
		 * same widest line too. */
		static struct cw_tel_ring ring;
		memset(&ring, 0, sizeof ring);
		ring.hb_state = CW_TEL_HB_SENDING;
		assert(cw_tel_publish_hb(&ring, widest));
		assert(ring.head == 1 && strcmp(ring.lines[0], widest) == 0);
		hw_telemetry_test_async_sender_end();
		hw_telemetry_shutdown();
		printf("PASS widest heartbeat end-to-end through the async sender: "
			   "%zu B (+ newline), ring slot %u B\n", pacing_n, CW_TEL_LINE);
	}
	hb.g9p_present = false;
	hb.dims.enabled = false;
	hb.guest = false;
	hw_telemetry_format_heartbeat(buf, sizeof buf,
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(strstr(buf, "\"np_entered\":255,\"np_skipped\":255,\"np_focus\":255,"
					   "\"np_flags\":255,\"np_rows\":-2147483648,"));
	/* Adjacency to the field it explains: the proof masks sit between map_max
	 * and map_sign, so a reader of a raw tape finds them with the step. */
	assert(strstr(buf, "\"map_max\":"));
	assert(strstr(buf, "\"np_rows\":-2147483648,\"map_sign\":"));
	/* The variable-length field's own share of that total, and the headroom
	 * left, stated as arithmetic so a future widening of
	 * HW_TELEMETRY_MP_END_REASON_SIZE fails HERE with a disagreement rather
	 * than quietly eating the slot: quoted key 15 + colon 1 + value quotes 2
	 * + 47 control characters at 6 escaped bytes each + comma 1. */
	assert(15 + 1 + 2 + (HW_TELEMETRY_MP_END_REASON_SIZE - 1) * 6 + 1 == 301);
	/* mp-split-0912/54 (S-A7): the slot's spare, asserted BOTH exactly (so a
	 * new field cannot land without re-measuring here) and as the >= 200 B
	 * floor (so a future editor who updates the exact figure cannot walk past
	 * the floor without tripping the inequality that states it). */
	/* M3: 14,004 - 12,981 = 1,023 bytes on the non-dims line. */
	assert(n == 12981 && sizeof(buf) - n == 1023);
	assert(sizeof(buf) - n >= 200);
	/* The per-frame anchor list is INSIDE that worst case, not an addition to
	 * it: the formatter's list is bounded by HW_ANCHOR_FRAME_CAP, every entry
	 * is saturated to UINT32_MAX above (10 digits + 1 separator), and this
	 * block proves the emitted array really is at that bound rather than
	 * trusting the two-element strstr above. A 60-sample split profile at
	 * 60 fps is a SUBSET of this, so the 2,194 B spare above already holds
	 * with the largest anchor batch the console can send. */
	{
		const char* list = strstr(buf, "\"anchor_frame_us\":[");
		assert(list);
		list += strlen("\"anchor_frame_us\":[");
		const char* end = strchr(list, ']');
		assert(end);
		unsigned entries = 1;
		for(const char* p = list; p < end; p++)
			if(*p == ',')
				entries++;
		assert(entries == HW_ANCHOR_FRAME_CAP);
		/* 256 * 11 - 1 = 2,815 B of the 10,094 is this one array. */
		assert((size_t)(end - list) == HW_ANCHOR_FRAME_CAP * 11u - 1u);
	}
	assert(strstr(buf,
		"\"mp_end\":4294967295,\"mp_end_phase\":4294967295,"
		"\"mp_end_rx\":4294967295,"));
	/* mp-split-0912/25 at its widest: 47 0x01 bytes, each emitted as the
	 * six-character \u0001 escape, inside one pair of quotes. Built here
	 * rather than hand-spelled because 282 escape characters in a literal
	 * are unreviewable -- but the ESCAPE FORM is what is being pinned: a
	 * formatter that emitted the raw control byte, or \x01, or dropped it,
	 * would otherwise still produce a plausible-looking line. */
	{
		char widest[15 + 1 + 2 + (HW_TELEMETRY_MP_END_REASON_SIZE - 1) * 6 + 2];
		int at = snprintf(widest, sizeof(widest), "\"mp_end_reason\":\"");
		assert(at == 17);
		for(size_t i = 0; i < HW_TELEMETRY_MP_END_REASON_SIZE - 1; i++)
			at += snprintf(widest + at, sizeof(widest) - (size_t)at, "\\u0001");
		at += snprintf(widest + at, sizeof(widest) - (size_t)at, "\",");
		assert((size_t)at == 301 && strlen(widest) == (size_t)at);
		assert(strstr(buf, widest));
	}
	assert(strstr(buf,
		"\"mp_adm_radius\":4294967295,\"mp_resident_cols\":4294967295,"
		"\"mp_backed_cols\":4294967295,\"mp_backing_kb\":4294967295,"
		"\"mp_backing_peak_kb\":4294967295,\"mp_demotions\":4294967295,"
		"\"mp_compactions\":4294967295,\"mp_backing_refusals\":4294967295,"
		"\"mp_ready_pending\":4294967295,"));
	assert(strstr(buf, "\"cw_set_n\":4294967295"));
	/* push-0921/B4c: present on EVERY heartbeat, and carrying the value the
	 * struct was given. The collector FAILS an mp_play_10m / mp_lan_walk_10m
	 * run whose heartbeat is missing this key (design section 5), so "the
	 * field is emitted" is a contract, not a convenience -- and it sits in
	 * the unconditional run, right after cw_set_n, so no profile branch can
	 * drop it. */
	assert(strstr(buf, "\"cw_set_n\":4294967295,\"lw_to_admits\":4294967295,"));
	if(g_worst_heartbeat_only) puts(buf);
	assert(strstr(buf, "\"cpu_srv_us\":[4294967295,4294967295"));
	assert(strstr(buf, "\"cpu_nested_us\":[4294967295,4294967295"));
	assert(strstr(buf, "\"cpu_waits\":[4294967295,4294967295"));
	assert(strstr(buf, "\"cpu_preemptions_available\":false"));
	assert(strstr(buf, "\"cpu_valid\":4294967295"));
	assert(strstr(buf, "\"item_nbt_exhaustions\":4294967295"));
	assert(strstr(buf, "\"ocy\":4294967295"));
	/* colcap-1006: the carve-contiguity pair (valid here) now follows the
	 * storage block. */
	assert(strstr(buf, "\"dlc\":1,\"mem2_carve_largest_valid\":true,"
		"\"mem2_carve_largest_allocatable_bytes\":4294967295}"));
	hb.cpu.enabled = false;
	hb.anchor.frame_count = HW_ANCHOR_FRAME_CAP;
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf),
		"123456789012345678901234567890123456789012345678901234567890123",
		"split_anchor_6m", &hb);
	assert(n == old_size && !memcmp(old_cpu, buf, n + 1));
	test_rpcdrop = 0;


}

/* S-A3 (Astra H3, mp-split-0912/49): the live split toggle's four heartbeat
 * fields, driven through the states the Options row actually produces. The
 * DEFAULTS are what main.c fills from screen_options_split_live_status() on a
 * run that has toggled nothing -- 0/0/0/-1 -- and they have to be PRESENT:
 * "the key is missing" and "the toggle never happened" must not be the same
 * line, which is why the formatter emits all four unconditionally. */
static void test_heartbeat_reports_split_live_toggle(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hb.split_last_ok = -1; /* the getter's "nothing has settled yet" */
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(n > 0 && n < sizeof(buf) && strlen(buf) == n);
	assert(strstr(buf, "\"split_live\":0,\"split_pending\":0,"
					   "\"split_toggle_ms\":0,\"split_last_ok\":-1,"));
	/* A request in flight: pending, and the LIVE state is still the old one --
	 * the row reports the acknowledged value, never the one it is asking for,
	 * so a heartbeat sampled mid-toggle cannot claim the split is up. */
	hb.split_pending = true;
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(n < sizeof(buf));
	assert(strstr(buf, "\"split_live\":0,\"split_pending\":1,"
					   "\"split_toggle_ms\":0,\"split_last_ok\":-1,"));
	/* The server said yes, 240 ms after the request left: this is the
	 * allocation-latency half of H3 (the MEM2-headroom half is
	 * mem2_carve_free_kb, already in every heartbeat). */
	hb.split_pending = false;
	hb.split_live = true;
	hb.split_toggle_ms = 240;
	hb.split_last_ok = 1;
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(n < sizeof(buf));
	assert(strstr(buf, "\"split_live\":1,\"split_pending\":0,"
					   "\"split_toggle_ms\":240,\"split_last_ok\":1,"));
	/* Refused (the row's (b) case): the live state stayed OFF and the run
	 * records the refusal rather than an absence. */
	hb.split_live = false;
	hb.split_last_ok = 0;
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(n < sizeof(buf));
	assert(strstr(buf, "\"split_live\":0,\"split_pending\":0,"
					   "\"split_toggle_ms\":240,\"split_last_ok\":0,"));
	/* The documented clamp: split_last_ok is a tri-state, and the formatter
	 * reserves two characters for it on that basis, so anything outside
	 * -1/0/1 must come out AT the domain edge rather than widening the line. */
	hb.split_last_ok = INT_MAX;
	hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(strstr(buf, "\"split_last_ok\":1,"));
	hb.split_last_ok = INT_MIN;
	hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
		"heartbeat_selftest", &hb);
	assert(strstr(buf, "\"split_last_ok\":-1,"));
	puts("PASS heartbeat split toggle: split_live/split_pending/"
		 "split_toggle_ms/split_last_ok always present, default 0/0/0/-1, and "
		 "they follow request -> ack (240 ms, ok) / refused / clamped");
}

static void test_heartbeat_reports_mp_install_probe(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc_08.29",
		.mp_state = 4,
		.mp_gen = 2,
		.mp_logged_in = 1,
		.mp_ret_kb = 193,
		.mp_ret_entries = 36,
		.mp_ready = 5,
		.mp_backlog = 31,
		.mp_evt_q = 7,
		.wl_pending = 1,
		.mp_rx_kb = 204,
		.mp_dec_phase = 9,
		.mp_dec_pkt = 51,
		.mp_dec_have = 213,
		.mp_dec_need = 18000,
	};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
											 "mp_connect_smoke", &hb);
	assert(n > 0 && n < sizeof(buf));
	assert(strstr(buf,
		"\"mp_state\":4,\"mp_gen\":2,\"mp_login\":1,\"mp_ret_kb\":193,"
		"\"mp_ret_n\":36,\"mp_ready\":5,\"mp_backlog\":31,\"mp_evt_q\":7,"
		"\"mp_evict\":0,\"mp_alloc_fail\":0,\"mp_reconn\":0,"
		"\"wl_pending\":1,\"wl_failed\":0,"
		"\"mp_rx_kb\":204,"
		// Live healthy session: nothing has ended, so the latch is all zero.
		"\"mp_end\":0,\"mp_end_phase\":0,\"mp_end_rx\":0,"
		// mp-split-0912/25: empty by contract while mp_end == 0.
		"\"mp_end_reason\":\"\","
		"\"mp_dec_phase\":9,\"mp_dec_pkt\":51,"
		"\"mp_dec_have\":213,\"mp_dec_need\":18000,\"mp_move_ticks\":0,\"mp_move_samples\":0,\"rpcdrop\":0,"
		// Pre-W4 session shape: this fixture predates the admission budget
		// and sets none of its fields, so all nine stay zero here. The
		// non-zero join-burst case is mp_admission_budget below.
		"\"mp_adm_radius\":0,\"mp_resident_cols\":0,"
		"\"mp_backed_cols\":0,\"mp_backing_kb\":0,"
		"\"mp_backing_peak_kb\":0,\"mp_demotions\":0,"
		"\"mp_compactions\":0,\"mp_backing_refusals\":0,"
		"\"mp_ready_pending\":0,"
		"\"music_key\":0,\"music_ms\":0,\"music_underruns\":0,"
		"\"music_starts\":0,\"music_rejects\":0,\"music_dur\":0,"
		"\"mrs_cycles\":0,\"mrs_target\":0,\"mrs_wedge\":false,"
		"\"creative\":false,\"dlcalls\":0,\"tris\":0,"
		"\"ms_mesh_worker\":0.00,\"ms_mesh_worker_max\":0.00,"
		"\"mem2_lock_wait\":0,"
		"\"tel_fail\":0,\"tel_last_errno\":0,\"tel_quiesced\":false,"
		"\"frame_counter\":0,\"mem2_carve_free_kb\":0,"
		"\"chunks_meshed\":0,\"near_missing\":0,\"near_mesh_pending\":0,"
		"\"near_missing_max\":0,"
		"\"near_settle_ms\":0,\"edit_to_visible_frames\":0,"
		"\"load_screen_ms\":0,\"player_health\":0,\"loading_screen\":false,\"perf_frames\":0,"));
}

/* Terminal-event latch, kicked leg (mp-split-0912/5). The case the field
 * exists for: an unattended run comes back DISCONNECTED and the heartbeat has
 * to say it was the SERVER that ended it, in which protocol phase, and after
 * how many bytes. mp_end_rx is deliberately not a multiple of 1024 and
 * smaller than one -- the existing mp_rx_kb would report 0 for the same
 * session, which is exactly why the exact count is carried separately. */
static void test_heartbeat_reports_mp_terminal_kick(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc_09.12",
		.mp_state = 5,   /* REMOTE_KICKED */
		.mp_gen = 3,
		.mp_logged_in = 1,
		.mp_rx_kb = 0,   /* 54 bytes rounds to 0 KB */
		.mp_end = 1,     /* kicked by Packet255 */
		.mp_end_phase = 3, /* REMOTE_LOGIN_SENT */
		.mp_end_rx = 54,
		/* mp-split-0912/25: the reason text the three fields above cannot
		 * carry. Plain ASCII, no escape needed -- the escaping and the
		 * 47-character bound are pinned by
		 * test_heartbeat_mp_end_reason_escapes below. */
		.mp_end_reason = "Kicked by an operator.",
	};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
											 "mp_connect_smoke", &hb);
	assert(n > 0 && n < sizeof(buf));
	assert(strstr(buf,
		"\"mp_rx_kb\":0,"
		"\"mp_end\":1,\"mp_end_phase\":3,\"mp_end_rx\":54,"
		"\"mp_end_reason\":\"Kicked by an operator.\","
		"\"mp_dec_phase\":0,\"mp_dec_pkt\":0,"));
	assert(strstr(buf, "\"mp_state\":5,\"mp_gen\":3,\"mp_login\":1,"));
}

/* mp-split-0912/25: the reason TEXT is the heartbeat's first peer-supplied
 * string and its only variable-length field, so it gets its own case for the
 * two things that can go wrong with such a field: the ESCAPE and the BOUND.
 *
 * The escape leg uses a reason shaped like the ones Beta actually sends -- a
 * quoted phrase and a section sign, which is what the vanilla colour codes and
 * several stock kick messages carry. The section sign matters twice over: as
 * UTF-8 it is 0xC2 0xA7, two bytes BOTH >= 0x20, so a correct escaper passes it
 * through untouched and the collector gets real UTF-8 back. An escaper that
 * treated any byte with the high bit set as "control" would \u-expand it (and
 * produce mojibake); one that only looked at ASCII quoting would leave the bare
 * quote in and emit INVALID JSON, breaking the whole line, not just this field.
 * Both are pinned here by the exact expected substring.
 *
 * The bound leg proves the 48-byte storage is really a 47-character bound and
 * that the 48th byte is the NUL: a 60-character reason is truncated to its
 * first 47 characters, with nothing past them and no unterminated read. That is
 * the truncation main.c's snprintf performs on server_remote_status::reason
 * (256 B) on the way in; this test pins the FORMATTER's half of it -- that a
 * fully packed, NUL-less 48-byte field still emits exactly 47 characters. */
static void test_heartbeat_mp_end_reason_escapes(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc_09.13",
		.mp_state = 5,  /* REMOTE_KICKED */
		.mp_gen = 1,
		.mp_end = 1,    /* kicked by Packet255 */
		.mp_end_phase = 4,
		.mp_end_rx = 921,
	};
	/* "You have been idle" with a quote, a backslash and a section sign. 47
	 * characters or fewer, so nothing is truncated on this leg. */
	snprintf(hb.mp_end_reason, sizeof(hb.mp_end_reason),
			 "%s", "\xc2\xa7""eIdle \"afk\" 30m\\x");
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
											 "mp_connect_smoke", &hb);
	assert(n > 0 && n < sizeof(buf));
	/* The quote and the backslash are escaped; the two section-sign bytes are
	 * NOT -- they are emitted verbatim as UTF-8. */
	assert(strstr(buf,
		"\"mp_end\":1,\"mp_end_phase\":4,\"mp_end_rx\":921,"
		"\"mp_end_reason\":\"\xc2\xa7" "eIdle \\\"afk\\\" 30m\\\\x\","
		"\"mp_dec_phase\":0,"));
	/* No raw quote survived inside the value -- i.e. the line is still one
	 * parseable JSON object. Counting quotes up to the next key is the cheap
	 * structural version of that claim. */
	const char* v = strstr(buf, "\"mp_end_reason\":");
	assert(v);
	const char* tail = strstr(v, ",\"mp_dec_phase\":");
	assert(tail);
	unsigned unescaped_quotes = 0;
	for(const char* c = v + strlen("\"mp_end_reason\":"); c < tail; c++) {
		if(*c == '\\') { c++; continue; }
		if(*c == '"') unescaped_quotes++;
	}
	assert(unescaped_quotes == 2); /* exactly the value's own delimiters */

	/* BOUND leg: 60 characters in, 47 out, with the 48th byte the NUL.
	 *
	 * The copy is spelled out as memcpy + explicit NUL rather than as the
	 * snprintf main.c uses. The two are equivalent for this input -- both
	 * write the first 47 characters and terminate -- and the post-condition
	 * asserted below (47 characters, NUL-terminated) is what the formatter
	 * under test actually consumes, so nothing about the claim depends on
	 * which one produced the bytes. It is written this way because
	 * -Wformat-truncation fires on an snprintf whose source length the
	 * compiler can prove, and a deliberate 60 -> 47 truncation is exactly
	 * that: the warning would be a false positive here, and silencing it
	 * with a pragma would also silence the real ones. */
	const char* long_reason =
		"012345678901234567890123456789012345678901234567890123456789";
	assert(strlen(long_reason) == 60);
	memcpy(hb.mp_end_reason, long_reason, sizeof(hb.mp_end_reason) - 1);
	hb.mp_end_reason[sizeof(hb.mp_end_reason) - 1] = '\0';
	assert(strlen(hb.mp_end_reason) == HW_TELEMETRY_MP_END_REASON_SIZE - 1);
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
									  "mp_connect_smoke", &hb);
	assert(n > 0 && n < sizeof(buf));
	assert(strstr(buf,
		"\"mp_end_reason\":\"01234567890123456789012345678901234567890123456\","
		"\"mp_dec_phase\":0,"));
	/* And the same 47-character ceiling when the field is packed to its last
	 * byte with NO terminator at all -- the formatter must bound its own scan,
	 * not trust the caller. */
	memset(hb.mp_end_reason, 'Z', sizeof(hb.mp_end_reason));
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
									  "mp_connect_smoke", &hb);
	assert(n > 0 && n < sizeof(buf));
	{
		char packed[15 + 1 + 2 + HW_TELEMETRY_MP_END_REASON_SIZE + 2];
		int at = snprintf(packed, sizeof(packed), "\"mp_end_reason\":\"");
		for(size_t i = 0; i < HW_TELEMETRY_MP_END_REASON_SIZE - 1; i++)
			packed[at++] = 'Z';
		at += snprintf(packed + at, sizeof(packed) - (size_t)at, "\",");
		assert((size_t)at == 17 + 47 + 2 && strlen(packed) == (size_t)at);
		assert(strstr(buf, packed));
	}

	/* And the contract that keeps the field honest: mp_end == 0 means the
	 * session has not ended, so no reason may be reported even when the status
	 * snapshot carries non-terminal diagnostic text. main.c enforces this on
	 * the fill side (it does not copy unless mp_status.mp_end), which is why
	 * this leg asserts the EMPTY emission for a zeroed heartbeat rather than
	 * calling into main.c. */
	struct hw_telemetry_heartbeat live = {.build_id = "abc_09.13"};
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
									  "mp_connect_smoke", &live);
	assert(n > 0 && n < sizeof(buf));
	assert(strstr(buf, "\"mp_end\":0,\"mp_end_phase\":0,\"mp_end_rx\":0,"
					   "\"mp_end_reason\":\"\",\"mp_dec_phase\":0,"));
	printf("PASS mp_end_reason: quote/backslash escaped, section sign verbatim,"
		   " 60 -> 47 chars, empty while mp_end==0\n");
}

/* W4 (design 2.7): the admission-budget block carries a REAL 441-column join
 * burst, not just zeros. The shape asserted here is the one the acceptance
 * run has to produce: radius 5 admits 121 columns at full detail
 * ((2*5+1)^2), the remaining 320 of the peer's 441 stay BACKED as compressed
 * bodies, the reservation's high-water is at or above its live use, demotions
 * and compactions have both moved, and backing_refusals is 0 -- a nonzero
 * refusal count is the clean mp_end=5 capacity failure the workload must not
 * reach. mp_ready_pending is nonzero because this sample is mid-join, while
 * the loading screen is still the thing deciding. */
static void test_heartbeat_reports_mp_admission_budget(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc_09.13",
		.mp_state = 4, /* REMOTE_PLAY */
		.mp_gen = 1,
		.mp_logged_in = 1,
		.loading_screen = true,
		.mp_move_ticks = 43,
		.mp_move_samples = 42,
		.mp_adm_radius = 5,
		.mp_resident_cols = 121,
		.mp_backed_cols = 320,
		.mp_backing_kb = 2048,
		.mp_backing_peak_kb = 2313,
		.mp_demotions = 46,
		.mp_compactions = 3,
		.mp_backing_refusals = 0,
		.mp_ready_pending = 7,
	};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	test_rpcdrop = 1;
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "run",
											 "mp_lan_walk_10m", &hb);
	test_rpcdrop = 0;
	assert(n > 0 && n < sizeof(buf));
	assert(strstr(buf,
		"\"mp_adm_radius\":5,\"mp_resident_cols\":121,"
		"\"mp_backed_cols\":320,\"mp_backing_kb\":2048,"
		"\"mp_backing_peak_kb\":2313,\"mp_demotions\":46,"
		"\"mp_compactions\":3,\"mp_backing_refusals\":0,"
		"\"mp_ready_pending\":7,"));
	/* The block is emitted INSIDE the mp_ run, right after the decoder
	 * probe: a collector that keys on order rather than name still sees one
	 * contiguous MP region. */
	assert(strstr(buf,
		"\"mp_dec_have\":0,\"mp_dec_need\":0,\"mp_move_ticks\":43,\"mp_move_samples\":42,\"rpcdrop\":1,"
		"\"mp_adm_radius\":5,"));
	/* The admitted disk can never exceed what the radius allows -- the
	 * arithmetic the run's numbers are read against, asserted on the
	 * fixture so a future field reorder cannot quietly swap the two. */
	assert(hb.mp_resident_cols
		   <= (2u * hb.mp_adm_radius + 1u) * (2u * hb.mp_adm_radius + 1u));
	assert(hb.mp_backing_peak_kb >= hb.mp_backing_kb);
}

static void test_heartbeat_reports_truncation_for_small_buffer(void) {
	struct hw_telemetry_heartbeat hb = {
		.build_id = "abc_06.29",
		.world_loaded = true,
	};
	char buf[32];
	size_t n = hw_telemetry_format_heartbeat(
		buf, sizeof(buf), "run", "heartbeat_selftest", &hb);
	assert(n >= sizeof(buf));
	assert(buf[sizeof(buf) - 1] == '\0');
}

/* PERF-STALL part 2: tks / srv_why / paused. All-zero = absent (old rows
 * byte-identical); in-world beats carry an explicit "paused" bool, because
 * the collector judges server_time_stalled only on "paused": false. The
 * three are the line's best-effort tail (worst-case fit: see
 * test_heartbeat_production_buffer_fits_full_payload). */
static void test_heartbeat_perf_stall_split(void) {
	struct hw_telemetry_heartbeat hb = {.tick = 1, .storage_enabled = true};
	static char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hw_telemetry_format_heartbeat(buf, sizeof buf, "run", "split_play_8m", &hb);
	assert(!strstr(buf, "\"tks\"") && !strstr(buf, "\"srv_why\"")
		&& !strstr(buf, "\"paused\""));
	for(unsigned k = 0; k < 13; k++) hb.tks[k] = 100u + k;
	hb.srv_why[0] = 20; hb.srv_why[1] = 21; hb.srv_why[6] = 3;
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof buf, "run", "split_play_8m", &hb);
	assert(n == strlen(buf) && buf[n - 1] == '}');
	assert(strstr(buf, ",\"paused\":false,\"srv_why\":[20,21,0,0,0,0,3],"
		"\"tks\":[100,101,102,103,104,105,106,107,108,109,110,111,112]}"));
	memset(hb.tks, 0, sizeof hb.tks);
	memset(hb.srv_why, 0, sizeof hb.srv_why);
	hb.paused = true;
	hw_telemetry_format_heartbeat(buf, sizeof buf, "run", "split_play_8m", &hb);
	assert(strstr(buf, "\"paused\":true") && !strstr(buf, "\"tks\""));
	assert(!strstr(buf, "\"fxs\""));
	/* C76: "fxs" alone makes an in-world beat (explicit paused) and is the
	 * last piece; at full width all four pieces fit a short record whole. */
	hb.paused = false;
	for(unsigned k = 0; k < 12; k++) hb.fxs[k] = 200u + k;
	n = hw_telemetry_format_heartbeat(buf, sizeof buf, "run", "split_play_8m", &hb);
	assert(n == strlen(buf) && buf[n - 1] == '}');
	assert(strstr(buf, ",\"paused\":false,\"fxs\":[200,201,202,203,204,205,206,207,208,209,210,211]}"));
	for(unsigned k = 0; k < 13; k++) hb.tks[k] = UINT32_MAX;
	for(unsigned k = 0; k < 7; k++) hb.srv_why[k] = UINT32_MAX;
	for(unsigned k = 0; k < 12; k++) hb.fxs[k] = UINT32_MAX;
	size_t full_n = hw_telemetry_format_heartbeat(buf, sizeof buf, "run", "split_play_8m", &hb);
	assert(full_n == strlen(buf) && buf[full_n - 1] == '}');
	const char* fxs = strstr(buf, ",\"fxs\":[4294967295,");
	const char* tks = strstr(buf, ",\"tks\":[4294967295,");
	assert(fxs && tks && tks < fxs && strlen(fxs) == 141u);
	memset(hb.tks, 0, sizeof hb.tks);
	memset(hb.srv_why, 0, sizeof hb.srv_why);
	memset(hb.fxs, 0, sizeof hb.fxs);
	puts("PASS heartbeat PERF-STALL tks/srv_why/paused/fxs: absent when zero, explicit bool in-world, fxs last");
}
static void test_heartbeat_device_uptime(void) {
	struct hw_telemetry_heartbeat hb = {.tick = 1};
	char first[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	char second[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	s_stage_clock_us = 1234000;
	hw_telemetry_test_set_stage_clock(stage_test_now_us, NULL);
	hw_telemetry_format_heartbeat(first, sizeof(first), "run", "mp_pause_menu_3m", &hb);
	s_stage_clock_us = 2234000;
	hb.tick = 2;
	hw_telemetry_format_heartbeat(second, sizeof(second), "run", "mp_pause_menu_3m", &hb);
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	assert(strstr(first, "\"up_ms\":1234"));
	assert(strstr(second, "\"up_ms\":2234"));
	puts("PASS heartbeat device up_ms: present and non-decreasing across rows");
}

static void test_dump_chunk_json_escapes_text(void) {
	char buf[512];
	size_t n = hw_telemetry_format_dump_chunk(
		buf, sizeof(buf), "run", "watchdog_inject", "watchdog_dump",
		"HANG", 3, 1, true, "line1\n\"line2\"", 13);
	assert(n < sizeof(buf));
	assert(strstr(buf, "\"event\":\"watchdog_dump\""));
	assert(strstr(buf, "\"last\":true"));
	assert(strstr(buf, "line1\\n\\\"line2\\\""));
}

struct sink_capture {
	// Sized to HW_TELEMETRY_HEARTBEAT_LINE_SIZE, not _DUMP_LINE_SIZE: this
	// generic capture sink (capture_line below) is shared by dump-chunk AND
	// heartbeat tests (e.g. the quiesce test emits real heartbeats through
	// it), so it must hold the larger of the two line kinds it might
	// actually receive. Latent: an all-zero heartbeat crossed 1000 bytes
	// only once the save_migrate chain-widening (2026-08-24) added six more
	// smig_* fields, but the truncation risk existed for any heartbeat this
	// sink ever captured -- caught by capture_line's own strlen assert, not
	// by inspection.
	char lines[8][HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	int count;
};

struct partial_send_capture {
	char bytes[2048];
	size_t len;
	size_t max_chunk;
	int calls;
};

static int partial_send_bytes(const char* data, size_t len, void* user) {
	struct partial_send_capture* cap = user;
	cap->calls++;
	size_t n = len < cap->max_chunk ? len : cap->max_chunk;
	assert(cap->len + n < sizeof(cap->bytes));
	memcpy(cap->bytes + cap->len, data, n);
	cap->len += n;
	return (int)n;
}

static int zero_send_bytes(const char* data, size_t len, void* user) {
	(void)data;
	(void)len;
	struct partial_send_capture* cap = user;
	cap->calls++;
	return 0;
}

static bool capture_line(const char* line, void* user) {
	struct sink_capture* cap = user;
	assert(cap->count < (int)(sizeof(cap->lines) / sizeof(cap->lines[0])));
	snprintf(cap->lines[cap->count], sizeof(cap->lines[cap->count]), "%s", line);
	assert(strlen(cap->lines[cap->count]) == strlen(line));
	cap->count++;
	return true;
}

static bool reject_line(const char* line, void* user) {
	(void)line;
	int* attempts = user;
	(*attempts)++;
	return false;
}

static void init_capture_telemetry(struct sink_capture* cap) {
	memset(cap, 0, sizeof(*cap));
	struct hw_telemetry_config cfg = {
		.enabled = true,
		.run_id = "dump_run",
		.profile = "watchdog_inject",
		.host = "pull",
		.port = 39017,
		.pull = true,
	};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_sink(capture_line, cap);
}

/* Count only this caller: the async sender also reads the wrapped clock. */
static __thread unsigned wait_clock_calls;
ptime_t __real_time_get(void);
ptime_t __wrap_time_get(void) {
	wait_clock_calls++;
	return __real_time_get();
}

static uint32_t travel_g9_now;
static uint32_t travel_g9_clock(void) { return travel_g9_now; }
static void test_travel_g9_mapping(void) {
	assert(G9WT_PHASES == 23 && WDS_TRAVEL == G9WT_PHASES);
	g9_worst_tick_test_clock(travel_g9_clock);
	g9_worst_tick_configure(true);
	travel_g9_now = 1000;
	g9_worst_tick_begin();
	for(unsigned p = 0; p < G9WT_PHASES; p++) {
		watchdog_phase_srv(p);
		travel_g9_now += 10;
		watchdog_phase_srv(WDS_TRAVEL);
		assert(watchdog_phase_srv_current() == WDS_TRAVEL);
		travel_g9_now += 20; /* Travel stays charged to its enclosing G9 phase. */
		watchdog_phase_srv(p);
	}
	g9_worst_tick_components(1, 1, 0, 0);
	g9_worst_tick_end();
	struct g9_worst_tick_rec r;
	assert(g9_worst_tick_take(&r));
	uint32_t sum = 0;
	for(unsigned p = 0; p < G9WT_PHASES; p++) {
		assert(r.ph_pre[p] == 30 && !r.ph_post[p]);
		sum += r.ph_pre[p];
	}
	assert(sum == r.tick_us && !r.gap_us);
	g9_worst_tick_configure(false); g9_worst_tick_test_clock(NULL);
	puts("PASS TRAVEL separately labelled; all 23 enclosing G9 phases account completely");
}

#if CW_TEST_PROFILES
static void test_main_wait_off_clock(void) {
	hw_telemetry_shutdown();
	thread_g9_lease_configure(false, 2000, 200);
	thread_stripe_phase(THREAD_STRIPE_MAIN, 1);
	struct thread_mutex mutex; struct thread_cond cond; struct thread_channel queue;
	assert(thread_mutex_init(&mutex) && thread_cond_init(&cond) && tchannel_init(&queue, 1));
	wait_clock_calls = 0;
	thread_mutex_lock(&mutex); thread_mutex_unlock(&mutex);
	thread_msleep(0);
	assert(tchannel_send(&queue, &mutex, false));
	void* msg = NULL;
	assert(tchannel_receive(&queue, &msg, false) && msg == &mutex);
	thread_mutex_lock(&mutex);
	assert(!thread_cond_timedwait(&cond, &mutex, 1));
	thread_mutex_unlock(&mutex);
	assert(!wait_clock_calls && "telemetry OFF must not read the diagnostic clock");
	tchannel_close(&queue); thread_cond_destroy(&cond); thread_mutex_destroy(&mutex);
}

static void test_main_wait_diag(void) {
	struct sink_capture cap;
	init_capture_telemetry(&cap);
	thread_stripe_phase(THREAD_STRIPE_MAIN, 1);
	struct thread_mutex mutex;
	struct thread_cond cond;
	assert(thread_mutex_init(&mutex) && thread_cond_init(&cond));
	thread_mutex_lock(&mutex);
	assert(!thread_cond_timedwait(&cond, &mutex, 120));
	thread_mutex_unlock(&mutex);
	thread_msleep(180); /* A later, longer wait must win with its own kind. */
	hw_telemetry_test_diag_frame(59999, true);
	assert(!cap.count && !hw_telemetry_diag_pending(HW_DIAG_MAIN_WAIT));
	/* Retained through a disconnected frame and a failed sender offer. */
	hw_telemetry_test_diag_frame(60000, false);
	assert(hw_telemetry_diag_pending(HW_DIAG_MAIN_WAIT));
	int refused = 0;
	hw_telemetry_test_set_sink(reject_line, &refused);
	hw_telemetry_test_diag_frame(62000, true);
	assert(refused == 1 && hw_telemetry_diag_pending(HW_DIAG_MAIN_WAIT));
	hw_telemetry_test_set_sink(capture_line, &cap);
	hw_telemetry_test_diag_frame(64000, true);
	assert(cap.count == 1 && !hw_telemetry_diag_pending(HW_DIAG_MAIN_WAIT));
	assert(strstr(cap.lines[0], "\"event\":\"main_wait\""));
	assert(strstr(cap.lines[0], "\"call\":\"thread_msleep\""));
	assert(strstr(cap.lines[0], "\"n\":2") && strstr(cap.lines[0], "\"lost\":1"));
	assert(strstr(cap.lines[0], "\"object\":") && strstr(cap.lines[0], "\"us\":"));
	thread_msleep(120);
	assert(!hw_telemetry_diag_pending(HW_DIAG_MAIN_WAIT)); /* minute rate */
	thread_cond_destroy(&cond); thread_mutex_destroy(&mutex);
	hw_telemetry_test_set_sink(NULL, NULL); hw_telemetry_shutdown();
}

/* The slow mutex path still times MAIN, and a worker's sleep is excluded. */
struct main_wait_lock_fixture { struct thread_mutex mutex; uint32_t held; };
static void* main_wait_lock_worker(void* arg) {
	struct main_wait_lock_fixture* f = arg;
	thread_stripe_phase(THREAD_STRIPE_SERVER, 1);
	thread_mutex_lock(&f->mutex);
	__atomic_store_n(&f->held, 1, __ATOMIC_RELEASE);
	thread_msleep(220);
	thread_mutex_unlock(&f->mutex);
	return NULL;
}
static void test_main_wait_contended_mutex(void) {
	struct sink_capture cap; init_capture_telemetry(&cap);
	thread_stripe_phase(THREAD_STRIPE_MAIN, 1);
	struct main_wait_lock_fixture f = {0};
	assert(thread_mutex_init(&f.mutex));
	struct thread worker;
	assert(thread_create(&worker, main_wait_lock_worker, &f, 64));
	while(!__atomic_load_n(&f.held, __ATOMIC_ACQUIRE)) thread_msleep(1);
	thread_mutex_lock(&f.mutex); thread_mutex_unlock(&f.mutex);
	thread_join(&worker);
	hw_telemetry_test_diag_frame(60000, true);
	assert(cap.count == 1 && strstr(cap.lines[0], "\"call\":\"mutex_lock\""));
	assert(strstr(cap.lines[0], "\"n\":1") && strstr(cap.lines[0], "\"lost\":0"));
	thread_mutex_destroy(&f.mutex); hw_telemetry_shutdown();
}

static unsigned wrapper_waits;
static const char* wrapper_call;
static const void* wrapper_object;
static void wrapper_note(const char* call, const void* object, const char* name,
	uint32_t holder, uint32_t us) {
	(void)name; (void)holder;
	assert(us >= 100000);
	wrapper_waits++; wrapper_call = call; wrapper_object = object;
}
struct wait_wrapper_fixture {
	struct thread_mutex mutex;
	struct thread_cond cond;
	struct thread_channel channel;
	unsigned action;
};
static void* wait_wrapper_worker(void* arg) {
	struct wait_wrapper_fixture* f = arg;
	thread_stripe_phase(THREAD_STRIPE_SERVER, 1);
	thread_msleep(150);
	void* msg = NULL;
	if(f->action == 0) assert(tchannel_send(&f->channel, f, true));
	if(f->action == 1) assert(tchannel_receive(&f->channel, &msg, true) && msg == f);
	if(f->action == 2) {
		thread_mutex_lock(&f->mutex); thread_cond_signal(&f->cond);
		thread_mutex_unlock(&f->mutex);
	}
	return NULL;
}
static void test_main_wait_wrappers(void) {
	for(unsigned lease = 0; lease < 2; lease++) for(unsigned on = 0; on < 2; on++) {
		thread_g9_lease_configure(lease, 2000, 200);
		thread_stripe_phase(THREAD_STRIPE_MAIN, 1);
		thread_main_wait_observer(on ? wrapper_note : NULL);
		struct wait_wrapper_fixture f = {0};
		assert(thread_mutex_init(&f.mutex) && thread_cond_init(&f.cond)
			&& tchannel_init(&f.channel, 1));
		wait_clock_calls = wrapper_waits = 0;
		thread_mutex_lock(&f.mutex); thread_mutex_unlock(&f.mutex);
		assert(tchannel_send(&f.channel, &f, false));
		void* msg = NULL;
		assert(tchannel_receive(&f.channel, &msg, false) && msg == &f);
		assert(!wait_clock_calls && !wrapper_waits); /* uncontended ON and OFF */
		const char* calls[] = {"channel_receive", "channel_send", "cond_wait", "thread_join"};
		for(f.action = 0; f.action < 4; f.action++) {
			struct thread worker;
			if(f.action == 1) assert(tchannel_send(&f.channel, &f, false));
			if(f.action == 2) thread_mutex_lock(&f.mutex);
			assert(thread_create(&worker, wait_wrapper_worker, &f, 64));
			wrapper_waits = 0;
			if(f.action == 0) assert(tchannel_receive(&f.channel, &msg, true) && msg == &f);
			if(f.action == 1) assert(tchannel_send(&f.channel, &f, true));
			if(f.action == 2) { thread_cond_wait(&f.cond, &f.mutex); thread_mutex_unlock(&f.mutex); }
			if(f.action == 3) thread_join(&worker);
			assert(wrapper_waits == on);
			const void* object = f.action < 2 ? (const void*)&f.channel
				: f.action == 2 ? (const void*)&f.cond : (const void*)&worker;
			if(on) assert(!strcmp(wrapper_call, calls[f.action]) && wrapper_object == object);
			if(f.action != 3) thread_join(&worker);
			if(f.action == 1) assert(tchannel_receive(&f.channel, &msg, false) && msg == &f);
		}
		thread_main_wait_observer(NULL);
		tchannel_close(&f.channel); thread_cond_destroy(&f.cond); thread_mutex_destroy(&f.mutex);
	}
	thread_g9_lease_configure(false, 2000, 200);
	puts("PASS waits: channel delivery, condition signal, join; observer/lease ON and OFF");
}
#endif
static void test_travel_raw_admission(void) {
	struct sink_capture cap; init_capture_telemetry(&cap);
	struct hw_travel_diag commit = {.up_ms=UINT64_MAX, .total_us=UINT64_MAX,
		.seq=UINT32_MAX, .lost=UINT32_MAX, .us={UINT32_MAX,UINT32_MAX,UINT32_MAX,
		UINT32_MAX,UINT32_MAX,UINT32_MAX}, .chunks=UINT32_MAX, .bytes=UINT32_MAX,
		.reason="guest_travel", .ok=false};
	struct hw_travel_diag destination = commit;
	destination.reason = "destination";
	assert(hw_telemetry_diag_stage(HW_DIAG_TRAVEL | HW_DIAG_RAW, (const char*)&commit));
	assert(hw_telemetry_diag_stage(HW_DIAG_TRAVEL_DESTINATION | HW_DIAG_RAW, (const char*)&destination));
	int refused=0; hw_telemetry_test_set_sink(reject_line, &refused);
	hw_telemetry_test_diag_frame(0, true);
	assert(refused==1 && hw_telemetry_diag_pending(HW_DIAG_TRAVEL_DESTINATION));
	hw_telemetry_test_set_sink(capture_line, &cap);
	hw_telemetry_test_diag_frame(2000, true);
	hw_telemetry_test_diag_frame(4000, true);
	assert(cap.count==2 && strstr(cap.lines[0], "destination"));
	char expected[HW_TRAVEL_LINE_SIZE];
 unsigned u = UINT32_MAX;
 int n = snprintf(expected, sizeof expected, HW_TRAVEL_FORMAT,
  (unsigned long long)UINT64_MAX, u, u, "guest_travel", "false",
  u, u, u, u, u, u, (unsigned long long)UINT64_MAX, u, u);
 /* The observer appends run_id before the final brace. Compare every
  * original payload byte before that insertion. */
 assert(n==394 && !strncmp(cap.lines[1], expected, (size_t)n-1));
	assert(strstr(cap.lines[1], "\"payload_bytes\":4294967295"));
	assert(!hw_telemetry_diag_pending(HW_DIAG_TRAVEL) && !hw_telemetry_diag_pending(HW_DIAG_TRAVEL_DESTINATION));
	hw_telemetry_shutdown();
}
/* TRAVEL-FIX: the presentation row, saturated (every field at its widest,
 * all samples) and empty (no sample), through main's real admission. */
static void test_present_raw_admission(void) {
	struct sink_capture cap; init_capture_telemetry(&cap);
	static struct hw_present_diag full, none;
	memset(&full, 0xFF, sizeof full);
	full.samples = HW_PRESENT_SAMPLES;
	none = (struct hw_present_diag){.up_ms=5, .seq=1, .token=3, .frames=120,
		.gap_max_us=16683, .total_us=2000000};
	/* PRESENT-FIX: one mailbox; the second row follows when the first left. */
	assert(hw_telemetry_diag_stage(HW_DIAG_PRESENT | HW_DIAG_RAW, (const char*)&full));
	assert(!hw_telemetry_diag_stage(HW_DIAG_PRESENT | HW_DIAG_RAW, (const char*)&none));
	hw_telemetry_test_diag_frame(0, true);
	assert(hw_telemetry_diag_stage(HW_DIAG_PRESENT | HW_DIAG_RAW, (const char*)&none));
	hw_telemetry_test_diag_frame(2000, true);
	assert(cap.count==2);
	static const char head[] = "{\"event\":\"travel_present\",\"v\":1,\"up_ms\":18446744073709551615,";
	assert(!strncmp(cap.lines[0], head, sizeof head - 1));
	assert(strstr(cap.lines[0], "\"gap_max_us\":4294967295,\"total_us\":4294967295,\"s\":[[4294967295,"));
	unsigned words = 0;
	for(const char* p = strstr(cap.lines[0], "\"s\":["); p && (p = strstr(p, "4294967295")); p += 10) words++;
	assert(words == HW_PRESENT_SAMPLES * HW_PRESENT_WORDS);
	assert(strstr(cap.lines[0], "4294967295]]") && strlen(cap.lines[0]) < HW_PRESENT_LINE_SIZE + 64);
	assert(strstr(cap.lines[1], "\"token\":3,\"late\":0,\"frames\":120,\"gap_max_us\":16683,\"total_us\":2000000,\"s\":[]"));
	assert(!hw_telemetry_diag_pending(HW_DIAG_PRESENT));
	hw_telemetry_shutdown();
	puts("PASS travel_present row: saturated and empty");
}

static void test_travel_wait_line_bounds(void) {
	struct { char travel[HW_TRAVEL_LINE_SIZE]; char guard; } a = {{0}, 'X'};
	struct { char wait[HW_MAIN_WAIT_LINE_SIZE]; char guard; } b = {{0}, 'Y'};
	unsigned u = UINT32_MAX;
	int n = snprintf(a.travel, sizeof a.travel, HW_TRAVEL_FORMAT,
		(unsigned long long)UINT64_MAX, u, u, "guest_travel", "false",
		u, u, u, u, u, u, (unsigned long long)UINT64_MAX, u, u);
	assert(n == 394 && n < sizeof a.travel && a.guard == 'X');
	n = snprintf(b.wait, sizeof b.wait, HW_MAIN_WAIT_FORMAT,
		(unsigned long long)UINT64_MAX, u, u, u, "channel_receive",
		(const void*)UINTPTR_MAX, "column_backing", u, u);
	assert(n > 0 && n <= 222 && n < sizeof b.wait && b.guard == 'Y');
	printf("PASS maximal travel=394/400 main_wait=%d/240 bytes (plus NUL)\n", n);
}

/* B4 N5: an otherwise healthy sender can have all three observer slots
 * occupied at the first portal marker. Critical race evidence must survive. */
static void test_s4_marker_backpressure(void) {
	struct hw_telemetry_config cfg = {.enabled=true, .run_id="b4_s4_n5_replay",
		.profile="split_portal_quit_4m", .host="pull", .port=39017, .pull=true};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	for(unsigned i=0;i<3;i++)
		assert(hw_telemetry_emit_observer("{\"event\":\"rpc_watch\"}"));
	assert(hw_telemetry_emit_portal_quit_server("unload_seen",439,"not_begun")
		&& "S4 critical server witness must survive ordinary ring backpressure");
	const char* marker = "{\"event\":\"split_portal_quit\",\"seq\":1,\"marker\":\"portal_lit\",\"up_ms\":38071,\"tick\":359,\"remaining_ticks\":0,\"ok\":true}";
	assert(hw_telemetry_emit_portal_quit(marker));
	assert(!hw_telemetry_portal_quit_pump());
	assert(!hw_telemetry_portal_quit_pump());
	assert(hw_telemetry_test_async_sender_drops() == 0);
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	assert(hw_telemetry_portal_quit_pump());
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 2);
	assert(strstr(capture.bytes, "\"up_ms\":38071,\"tick\":359"));
	assert(strstr(capture.bytes, "\"marker\":\"unload_seen\""));
	assert(hw_telemetry_portal_quit_pump());
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 0);
	for(unsigned i=0;i<3;i++)
		assert(hw_telemetry_emit_observer("{\"event\":\"rpc_watch\"}"));
	hw_telemetry_emit_dump("TEST", "fill last FIFO slot", false);
	assert(hw_telemetry_try_emit_profile_done("ok")); /* retained outside full FIFO */
	assert(!hw_telemetry_quiesced());
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 6);
	assert(hw_telemetry_try_emit_profile_done("ok")); /* idempotent */
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 0);
	assert(strstr(capture.bytes, "\"event\":\"profile_done\""));
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
}

static void test_portal_quit_server_marker_wire(void) {
	struct sink_capture cap = {0};
	struct hw_telemetry_config cfg = {
		.enabled = true, .run_id = "portal_run",
		.profile = "split_portal_quit_4m", .host = "pull",
		.port = 39017, .pull = true,
	};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_sink(capture_line, &cap);
	uint32_t clock_before = hw_telemetry_portal_quit_up_ms();
	hw_telemetry_portal_quit_switch_begun();
	assert(hw_telemetry_emit_portal_quit_server("unload_seen", 81, "begun"));
	uint32_t clock_after = hw_telemetry_portal_quit_up_ms();
	assert(hw_telemetry_emit_portal_quit_server(
		"unload_dropped_at_barrier", 81, "barrier"));
	assert(hw_telemetry_portal_quit_pump());
	assert(cap.count == 2);
	assert(strstr(cap.lines[0], "\"marker\":\"unload_seen\""));
	assert(strstr(cap.lines[0], "\"switch\":\"begun\""));
	assert(strstr(cap.lines[0], "\"seq\":1"));
	assert(strstr(cap.lines[0], "\"tick\":81"));
	assert(strstr(cap.lines[0], "\"up_ms\":"));
	unsigned server_up_ms = 0;
	const char* up = strstr(cap.lines[0], "\"up_ms\":");
	assert(up && sscanf(up, "\"up_ms\":%u", &server_up_ms) == 1);
	assert(server_up_ms >= clock_before && server_up_ms <= clock_after);
	assert(strstr(cap.lines[0], "\"switch_begin_up_ms\":"));
	assert(strstr(cap.lines[0], "\"request_id\":null"));
	assert(strstr(cap.lines[1], "\"marker\":\"unload_dropped_at_barrier\""));
	assert(strstr(cap.lines[1], "\"switch\":\"barrier\""));
	assert(strstr(cap.lines[1], "\"seq\":2"));
	hw_telemetry_test_set_sink(NULL, NULL);
}

static void test_portal_quit_frame_clock_source(void) {
	/* Check the main-loop call site: its ctx feeds every ordinary client
	 * marker, while Confirm/Switch/server use this telemetry helper. */
	char path[1024];
	TEST_SOURCE_PATH(path, "source/main.c");
	FILE* source = fopen(path, "r");
	assert(source);
	char line[512];
	bool in_frame_call = false, found = false, snapshot = false, pane = false;
	while(fgets(line, sizeof line, source)) {
		if(strstr(line, "hw_telemetry_portal_quit_snapshot(&portal_progress)")) snapshot = true;
		assert(!strstr(line, "__atomic_load(&server.player.time_in_portal"));
		if(in_frame_call && strstr(line, "clin_host_transfer_pane_active()")) pane = true;
		if(strstr(line, "split_portal_quit_frame(&(struct split_portal_quit_ctx)"))
			in_frame_call = true;
		if(in_frame_call && strstr(line, ".up_ms =")) {
			found = strstr(line, "hw_telemetry_portal_quit_up_ms()") != NULL;
			break;
		}
	}
	fclose(source);
	assert(found && snapshot && pane);
}

static void test_emit_dump_chunks_real_send_path(void) {
	struct sink_capture cap;
	init_capture_telemetry(&cap);

	char text[HW_TELEMETRY_DUMP_TEXT_CHUNK * 2 + 6];
	memset(text, 'A', sizeof(text) - 1);
	text[sizeof(text) - 1] = '\0';
	hw_telemetry_emit_dump("HANG", text, false);

	assert(cap.count == 3);
	assert(strstr(cap.lines[0], "\"event\":\"watchdog_dump\""));
	assert(strstr(cap.lines[0], "\"seq\":0"));
	assert(strstr(cap.lines[0], "\"last\":false"));
	assert(strstr(cap.lines[1], "\"seq\":1"));
	assert(strstr(cap.lines[1], "\"last\":false"));
	assert(strstr(cap.lines[2], "\"seq\":2"));
	assert(strstr(cap.lines[2], "\"last\":true"));
	for(int i = 0; i < cap.count; i++)
		assert(strlen(cap.lines[i]) < HW_TELEMETRY_DUMP_LINE_SIZE);
	hw_telemetry_test_set_sink(NULL, NULL);
}

static void test_emit_empty_dump_sends_one_last_chunk(void) {
	struct sink_capture cap;
	init_capture_telemetry(&cap);

	hw_telemetry_emit_dump("EMPTY", "", true);

	assert(cap.count == 1);
	assert(strstr(cap.lines[0], "\"event\":\"fault\""));
	assert(strstr(cap.lines[0], "\"seq\":0"));
	assert(strstr(cap.lines[0], "\"last\":true"));
	assert(strstr(cap.lines[0], "\"text\":\"\""));
	hw_telemetry_test_set_sink(NULL, NULL);
}

static void test_send_line_retries_partial_tcp_writes(void) {
	struct partial_send_capture cap = {.max_chunk = 3};
	assert(hw_telemetry_test_send_line_with("abcdefghi", partial_send_bytes, &cap));
	assert(cap.calls == 4);
	assert(cap.len == 10);
	assert(memcmp(cap.bytes, "abcdefghi\n", 10) == 0);
}

static void test_send_line_completes_more_than_256_partial_writes(void) {
	char line[601];
	memset(line, 'x', sizeof(line) - 1);
	line[sizeof(line) - 1] = '\0';
	struct partial_send_capture cap = {.max_chunk = 1};
	assert(hw_telemetry_test_send_line_with(line, partial_send_bytes, &cap));
	assert(cap.calls == (int)sizeof(line));
	assert(cap.len == sizeof(line));
	assert(memcmp(cap.bytes, line, sizeof(line) - 1) == 0);
	assert(cap.bytes[sizeof(line) - 1] == '\n');
}

static void test_send_line_rejects_zero_progress(void) {
	struct partial_send_capture cap = {.max_chunk = 3};
	assert(!hw_telemetry_test_send_line_with("abc", zero_send_bytes, &cap));
	assert(cap.calls == 1);
}

/* Socket double: positive results are exact. A negative result can hide
 * queued bytes; the sender must never retry it. */
struct socket_send_double {
	char wire[HW_TELEMETRY_HEARTBEAT_LINE_SIZE + 2];
	size_t used;
	size_t hidden_on_error;
	const int* results;
	size_t result_count, next;
	size_t requests[64];
	unsigned calls;
};

static int socket_send(const char* data, size_t len, void* user) {
	struct socket_send_double* sock = user;
	assert(len > 0 && len <= 1024);
	assert(sock->calls < sizeof(sock->requests) / sizeof(sock->requests[0]));
	sock->requests[sock->calls++] = len;
	int n = sock->next < sock->result_count
		? sock->results[sock->next++] : (int)len;
	if(n > 0) {
		assert((size_t)n <= len);
		assert(sock->used + (size_t)n < sizeof(sock->wire));
		memcpy(sock->wire + sock->used, data, (size_t)n);
		sock->used += (size_t)n;
	}
	if(n <= 0 && sock->hidden_on_error) {
		assert(sock->hidden_on_error <= len);
		memcpy(sock->wire + sock->used, data, sock->hidden_on_error);
		sock->used += sock->hidden_on_error;
	}
	return n;
}

#include "test_hw_tel_sender.h"
#include "test_hw_tel_trace.h"
#include "test_hw_tel_wake.h"

static void make_send_line(char* line, size_t len) {
	// Nonuniform data makes a duplicated/skipped prefix visible to memcmp.
	for(size_t i = 0; i < len; i++)
		line[i] = (char)('!' + (i * 17 + i / 89) % 90);
	line[len] = '\0';
}

struct undrained_socket {
	size_t queued;
	unsigned calls;
};

static int undrained_send(const char* data, size_t len, void* user) {
	(void)data;
	struct undrained_socket* sock = user;
	size_t room = 4096 - sock->queued;
	sock->calls++;
	/* Model a finite IOS send buffer with NO drain during this burst.
	 * Like libogc, hide a queued prefix when the remaining suffix errors. */
	if(len > room) {
		sock->queued += room;
		return -EAGAIN;
	}
	sock->queued += len;
	return (int)len;
}

/* Replay captured records through the production sender, without assuming
 * that a healthy last heartbeat reports the outcome of the NEXT send. */
static void test_recorded_stream_death_evidence(void) {
	char path[1024];
	TEST_SOURCE_PATH(path, "tests/fixtures/teldeath2_502eea93.ndjson");
	FILE* f = fopen(path, "rb");
	assert(f);
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	char last_hb[HW_TELEMETRY_HEARTBEAT_LINE_SIZE] = {0};
	char last_summary[1536] = {0};
	struct hw_telemetry_send_fail_state st = {0};
	unsigned rows = 0, heartbeats = 0, summaries = 0;
	size_t max_hb = 0;
	while(fgets(line, sizeof(line), f)) {
		size_t len = strlen(line);
		assert(len && line[len - 1] == '\n');
		while(len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			line[--len] = 0;
		struct socket_send_double sock = {0};
		bool close_socket = false;
		anchor_alloc_guard = true;
		anchor_alloc_calls = 0;
		bool ok = hw_telemetry_test_send_line_with_state(line, socket_send,
			&sock, &st, &close_socket);
		anchor_alloc_guard = false;
		assert(ok && !close_socket && !st.quiesced && !st.fail_count);
		assert(!anchor_alloc_calls);
		assert(sock.used == len + 1 && !memcmp(sock.wire, line, len));
		assert(sock.wire[len] == '\n');
		rows++;
		if(strstr(line, "\"event\":\"heartbeat\"")) {
			heartbeats++;
			if(len > max_hb) max_hb = len;
			memcpy(last_hb, line, len + 1);
		} else if(strstr(line, "\"event\":\"tps_summary\"")) {
			summaries++;
			assert(len < sizeof(last_summary));
			memcpy(last_summary, line, len + 1);
		}
	}
	assert(!ferror(f) && fclose(f) == 0);
	assert(rows == 64 && heartbeats == 57 && summaries == 6);
	assert(strstr(last_hb, "\"tel_fail\":0"));
	assert(strstr(last_hb, "\"tel_quiesced\":false"));
	struct undrained_socket bounded = {0};
	bool close_socket = false;
	assert(hw_telemetry_test_send_line_with_state(last_summary, undrained_send,
		&bounded, &st, &close_socket));
	assert(!hw_telemetry_test_send_line_with_state(last_hb, undrained_send,
		&bounded, &st, &close_socket));
	assert(bounded.queued == 4096 && !close_socket);
	assert(st.fail_count == 1 && st.last_errno == -EAGAIN);
	assert(!st.quiesced && st.resync); /* one transient never kills the stream */
	puts("PASS conditional reproduction: recorded summary + heartbeat exhaust an undrained 4096-byte socket; hardware drain pause is NOT measured");
	/* Both injected causes leave exactly the same last-good heartbeat.
	 * Neither is a measurement of the unobserved terminal Wii send. */
	{
		/* Hard errno: quiesces at once, and never retries the ambiguous bytes. */
		const int hard = -ENOMEM;
		struct socket_send_double sock = {.results = &hard, .result_count = 1};
		st = (struct hw_telemetry_send_fail_state){0};
		bool close_socket = false;
		assert(!hw_telemetry_test_send_line_with_state(last_hb, socket_send,
			&sock, &st, &close_socket));
		assert(st.fail_count == 1 && st.last_errno == -ENOMEM && st.quiesced);
		assert(close_socket);
		assert(!hw_telemetry_test_send_line_with_state(last_hb, socket_send,
			&sock, &st, &close_socket));
		assert(sock.calls == 1); // no negative retry; no subsequent heartbeat
	}
	{
		/* Transient back-pressure: each line is still abandoned (never
		 * retried), but the STREAM survives until the fourth consecutive
		 * strike (2026-09-07 fix round: the escalating 2/8/32ms pacing ladder
		 * now walks fully before the strike counter advances to quiesce -- see
		 * hw_telemetry.c's transient_pace_us doc comment for the resulting
		 * 42ms bound). This is the 2026-09-07 carve-observer stream-death fix
		 * -- one momentary -ENOBUFS used to silence telemetry ~60 s into every
		 * run that armed the attribution observer, while the game ran on. */
		const int transient[] = {-EAGAIN, -ENOBUFS, -EWOULDBLOCK, -EAGAIN};
		st = (struct hw_telemetry_send_fail_state){0};
		for(unsigned i = 0; i < 4; i++) {
			struct socket_send_double sock = {.results = &transient[i],
				.result_count = 1};
			bool close_socket = true;
			assert(!hw_telemetry_test_send_line_with_state(last_hb, socket_send,
				&sock, &st, &close_socket));
			assert(sock.calls == 1 && sock.used == 0); /* abandoned, not retried */
			assert(!close_socket && st.fail_count == i + 1 && st.resync);
			assert(st.last_errno == transient[i]);
			assert(st.quiesced == (i == 3)); /* four-strike, not first-strike */
		}
	}
	printf("PASS recorded stream: %u rows, %u heartbeats, %u summaries, max heartbeat %zu bytes; healthy replay does not die; injected errors quiesce after last tel_fail=0\n",
		rows, heartbeats, summaries, max_hb);
}

static void assert_send_wire(const struct socket_send_double* sock,
	const char* line, size_t len) {
	assert(sock->used == len + 1);
	assert(!memcmp(sock->wire, line, len));
	assert(sock->wire[len] == '\n');
}

static void test_send_line_partial_eagain(void) {
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE + 1];
	const size_t sizes[] = {4095, 4096, 4097, 8192, 8573, 9000,
		HW_TELEMETRY_HEARTBEAT_LINE_SIZE - 1,
		HW_TELEMETRY_HEARTBEAT_LINE_SIZE};
	for(size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		make_send_line(line, sizes[i]);
		struct socket_send_double full = {0};
		assert(hw_telemetry_test_send_line_with(line, socket_send, &full));
		assert_send_wire(&full, line, sizes[i]);
		assert(full.calls == (sizes[i] + 1023) / 1024 + 1);
		assert(full.requests[full.calls - 1] == 1); // separate newline
		const int results[] = {1022, 1, 1};
		struct socket_send_double sock = {.results = results,
			.result_count = sizeof(results) / sizeof(results[0])};
		struct hw_telemetry_send_fail_state st = {0};
		bool close_socket = true;
		assert(hw_telemetry_test_send_line_with_state(line, socket_send,
			&sock, &st, &close_socket));
		assert(!close_socket && st.fail_count == 0 && !st.quiesced);
		assert_send_wire(&sock, line, sizes[i]);
	}
	puts("PASS tel4k: exact 4096/8192 boundaries, 8573/9000/9216 bytes, "
		"positive partial -> suffix without loss/duplication");
}

static void test_send_line_failure_accounting(void) {
	char line[9001];
	make_send_line(line, 9000);
	const int reset[] = {1024, 123, -ECONNRESET};
	struct socket_send_double sock = {.results = reset, .result_count = 3};
	struct hw_telemetry_send_fail_state st = {0};
	bool close_socket = false;
	assert(!hw_telemetry_test_send_line_with_state(line, socket_send,
		&sock, &st, &close_socket));
	assert(sock.calls == 3 && sock.used == 1147);
	assert(!memcmp(sock.wire, line, sock.used));
	assert(close_socket && st.quiesced && st.fail_count == 1);
	assert(st.last_errno == -ECONNRESET);
	// Quiesced lines never queue a newline, a new heartbeat, or a retry.
	assert(!hw_telemetry_test_send_line_with_state("later", socket_send,
		&sock, &st, &close_socket));
	assert(sock.calls == 3 && st.fail_count == 1);

	const int exhausted[] = {1022, -EAGAIN, -EAGAIN, -EAGAIN, -EAGAIN,
		-EAGAIN, -EAGAIN, -EAGAIN, -EAGAIN};
	for(unsigned prefix = 0; prefix < 2; prefix++) {
		sock = (struct socket_send_double){.results = exhausted + !prefix,
			.result_count = 8 + prefix};
		hw_telemetry_send_fail_state_reset(&st);
		assert(!hw_telemetry_test_send_line_with_state(line, socket_send,
			&sock, &st, &close_socket));
		assert(sock.calls == 1 + prefix && sock.used == 1022u * prefix);
		assert(st.fail_count == 1 && st.last_errno == -EAGAIN);
		// 2026-09-07: ONE transient no longer kills the stream. The line is
		// still abandoned (never retried) and the next one resyncs; only the
		// three-strike rule in hw_telemetry_send_fail_classify quiesces.
		assert(!close_socket && !st.quiesced);
		assert(st.consec_fail == 1 && st.resync);
	}
	// Model libogc queuing an UNKNOWN prefix before returning EAGAIN.
	// The double below queues those bytes within the failed call, reporting only the error.
	const int ambiguous[] = {1024, 1024, 1024, -EAGAIN};
	sock = (struct socket_send_double){.results = ambiguous,
		.result_count = 4, .hidden_on_error = 1022};
	hw_telemetry_send_fail_state_reset(&st);
	assert(!hw_telemetry_test_send_line_with_state(line, socket_send, &sock, &st, &close_socket));
	assert(sock.calls == 4 && sock.used == 4094 && st.fail_count == 1);
	// The abandoned bytes are STILL never retried (libogc queues a partial
	// and reports only the error -- 2026-09-02 stage-fetch corruption). What
	// changed 2026-09-07: the stream survives. The next line is prefixed with
	// a bare LF, which closes the ambiguous prefix into exactly one malformed
	// NDJSON line (the collector skips isolated bad lines) instead of
	// silencing telemetry for the rest of the run.
	assert(!st.quiesced && !close_socket && st.resync && st.consec_fail == 1);
	/* TELCUT r2: the row could not be finished (resending is the duplicate
	 * trap), so it is a COUNTED cut: queued = the 3 known chunks (libogc hid
	 * 1022 more), and the next row is preceded by LF + one tel_cut marker. */
	char marker[160];
	int mn = snprintf(marker, sizeof marker,
		"{\"event\":\"tel_cut\",\"n\":1,\"cut\":\"%s\",\"queued\":3072,"
		"\"len\":9000,\"errno\":%d,\"run_id\":\"", st.cut_event, -EAGAIN);
	assert(mn > 0 && (size_t)mn < sizeof marker);
	printf("telcut-eagain: cuts=%u pending=%d queued=%u len=%u cut=\"%s\"\n",
		(unsigned)st.cuts, (int)st.cut_pending, (unsigned)st.cut_queued,
		(unsigned)st.cut_len, st.cut_event);
	fflush(stdout);
	assert(st.cuts == 1 && st.cut_pending && st.cut_queued == 3072
		   && st.cut_len == 9000 && st.cut_errno == -EAGAIN);
	assert(hw_telemetry_test_send_line_with_state("{\"event\":\"next\"}",
		socket_send, &sock, &st, &close_socket));
	assert(!st.resync && st.consec_fail == 0 && st.fail_count == 1);
	assert(!st.cut_pending && st.cuts == 1);
	assert(!memcmp(sock.wire, line, 4094)); /* prefix intact, never rewritten */
	assert(sock.wire[4094] == '\n');        /* resync LF closes it */
	assert(!memcmp(sock.wire + 4095, marker, (size_t)mn)); /* names the cut */
	/* ...then this run's run_id (the collector's run gate), "}" and LF. */
	const char* mend = memchr(sock.wire + 4095 + mn, '\n', sock.used - 4095 - (size_t)mn);
	assert(mend && mend[-1] == '}' && mend[-2] == '"');
	size_t mlen = (size_t)(mend + 1 - (sock.wire + 4095));
	assert(!memcmp(mend + 1, "{\"event\":\"next\"}\n", 17));
	assert(sock.used == 4095 + mlen + 17);
	/* The marker is sent once: the row after carries no second marker. */
	assert(hw_telemetry_test_send_line_with_state("{\"event\":\"next\"}",
		socket_send, &sock, &st, &close_socket));
	assert(sock.used == 4095 + mlen + 17 + 17);
	puts("PASS telcut-eagain: a row cut by a mid-row EAGAIN (hidden libogc "
		 "partial) is counted once and named by one tel_cut marker row");
	// A zero result fails immediately; never spin on a dribbling peer.
	const int dribble[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0};
	sock = (struct socket_send_double){.results = dribble, .result_count = 15};
	hw_telemetry_send_fail_state_reset(&st);
	assert(!hw_telemetry_test_send_line_with_state(line, socket_send,
		&sock, &st, &close_socket));
	assert(sock.calls == 1 && sock.used == 0 && st.fail_count == 1);
	assert(st.quiesced && close_socket);
	puts("PASS tel4k: reset mid-line, zero fails immediately, tel_fail exactly once, "
		"no later line appended to incomplete JSON");
}

/* TELCUT r3 (Sol R47b): ONE tel_cut marker per cut. Sol's sequence: a row
 * is cut (call 2 -EAGAIN); the next call's resync LF and marker body are
 * accepted but the marker's LF returns -EAGAIN; the call after that sends a
 * resync LF (which completes the marker) and must NOT resend the marker.
 * Second case: the marker body itself is cut -> counted as a cut, never
 * re-marked; the next row follows the resync LF alone. */
static unsigned s_r3_fail_a, s_r3_fail_b;
static int r3_send(const char* data, size_t len, void* user) {
	struct socket_send_double* s = user;
	unsigned call = s->calls + 1;
	if(call == s_r3_fail_a || call == s_r3_fail_b) {
		s->requests[s->calls++] = len;
		return -EAGAIN;
	}
	return socket_send(data, len, user);
}
static void test_telcut_one_marker_per_cut(void) {
	static char row[3001];
	make_send_line(row, 3000);
	for(unsigned c = 0; c < 2; c++) {
		static struct socket_send_double sock;
		memset(&sock, 0, sizeof sock);
		struct hw_telemetry_send_fail_state st;
		hw_telemetry_send_fail_state_reset(&st);
		bool close_socket = false;
		s_r3_fail_a = 2;              /* the row's 2nd chunk: a counted cut */
		s_r3_fail_b = c == 0 ? 5 : 4; /* c0: the marker's LF; c1: its body */
		assert(!hw_telemetry_test_send_line_with_state(row, r3_send, &sock,
			&st, &close_socket));
		assert(st.cuts == 1 && st.cut_pending && sock.used == 1024);
		assert(!hw_telemetry_test_send_line_with_state("{\"event\":\"next\",\"i\":1}",
			r3_send, &sock, &st, &close_socket));
		assert(hw_telemetry_test_send_line_with_state("{\"event\":\"next\",\"i\":2}",
			r3_send, &sock, &st, &close_socket));
		assert(hw_telemetry_test_send_line_with_state("{\"event\":\"next\",\"i\":3}",
			r3_send, &sock, &st, &close_socket));
		sock.wire[sock.used] = '\0';
		unsigned markers = count_substr(sock.wire, "{\"event\":\"tel_cut\"");
		printf("telcut-r3 case %u: markers=%u cuts=%u pending=%d wire=%zu B\n",
			c, markers, (unsigned)st.cuts, (int)st.cut_pending, sock.used);
		fflush(stdout);
		assert(markers == (c == 0 ? 1u : 0u)); /* never a second marker */
		assert(st.cuts == (c == 0 ? 1u : 2u) && !st.cut_pending);
		assert(!strstr(sock.wire, "\"i\":1}"));             /* abandoned, unstarted */
		assert(count_substr(sock.wire, "{\"event\":\"next\",\"i\":2}\n") == 1);
		assert(count_substr(sock.wire, "{\"event\":\"next\",\"i\":3}\n") == 1);
		/* The prefix and the marker (if any) are each closed by one LF. */
		assert(sock.wire[1024] == '\n');
		if(c == 0) {
			const char* m = sock.wire + 1025;
			assert(!strncmp(m, "{\"event\":\"tel_cut\",\"n\":1,", 25));
			const char* mend = strchr(m, '\n');
			assert(mend && mend[-1] == '}');
			assert(!strncmp(mend + 1, "{\"event\":\"next\",\"i\":2}\n", 23));
		} else {
			/* Marker cut before its first byte reached the wire (no hidden
			 * bytes here): the owed resync LF gives one empty line, which
			 * the collector skips -- then the row, no marker. */
			assert(sock.wire[1025] == '\n');
			assert(!strncmp(sock.wire + 1026, "{\"event\":\"next\",\"i\":2}\n", 23));
		}
	}
	s_r3_fail_a = s_r3_fail_b = 0;
	puts("PASS telcut-r3: a marker whose LF fails is completed by the resync LF, "
		 "never resent; a cut marker is counted, never re-marked");
}

static void test_send_line_newline_retry_budget(void) {
	// A zero SDK result can hide a prefix too. Never retry even the newline.
	const int newline[] = {3, 0, 1};
	struct socket_send_double sock = {.results = newline, .result_count = 3};
	struct hw_telemetry_send_fail_state st = {0};
	bool close_socket = false;
	assert(!hw_telemetry_test_send_line_with_state("abc", socket_send,
		&sock, &st, &close_socket));
	assert(sock.calls == 2 && sock.used == 3 && !memcmp(sock.wire, "abc", 3));
	assert(st.fail_count == 1 && st.last_errno == -EIO && st.quiesced && close_socket);
}


/* Compare the complete fixture token stream, including key/array order.
 * The supplied fixture has four 0.0 tokens where the pre-lane formatter
 * emits 0.00 (%.2f). Allow exactly that spelling difference; otherwise
 * every token byte must match. CPU mode must also preserve this wire prefix. */
static void assert_reference_tokens(const char* expected, const char* actual) {
	while(*expected && *actual) {
		if(*expected == '"') {
			assert(*actual++ == *expected++);
			do {
				assert(*expected && *actual == *expected);
				if(*expected == '"') break;
				expected++; actual++;
			} while(1);
		} else if(*expected == '-' || (*expected >= '0' && *expected <= '9')) {
			char *end_expected, *end_actual;
			double a = strtod(expected, &end_expected);
			double b = strtod(actual, &end_actual);
			assert(end_expected != expected && end_actual != actual && a == b);
			size_t en = (size_t)(end_expected - expected);
			size_t an = (size_t)(end_actual - actual);
			if(en == 3 && !memcmp(expected, "0.0", 3)) {
				assert(an == 4 && !memcmp(actual, "0.00", 4));
			} else assert(en == an && !memcmp(expected, actual, en));
			expected = end_expected; actual = end_actual;
			continue;
		} else assert(*expected == *actual);
		expected++; actual++;
	}
	assert(!*expected && !*actual);
}

static size_t strip_uptime_field(char* line) {
	char* start = strstr(line, ",\"up_ms\":");
	assert(start);
	char* end = strchr(start + 1, ',');
	assert(end);
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* B14's two zero-valued cadence counters postdate the captured reference. */
static size_t strip_mp_move_fields(char* line) {
	static const char fields[] = ",\"mp_move_ticks\":0,\"mp_move_samples\":0,\"rpcdrop\":0";
	char* start = strstr(line, fields);
	assert(start);
	memmove(start, start + sizeof(fields) - 1,
		strlen(start + sizeof(fields) - 1) + 1);
	return strlen(line);
}

/* The 2026-09-07 telemetry-sender lane appends six self-telemetry keys
 * (tel_drop/tel_it/tel_sends/tel_smax_us/tel_qmax/tel_hb_repl) between
 * sd_trace_over_30ms and srv_us, and the 2026-09-08 bounded-send lane a
 * seventh (tel_wto), and the 2026-09-08 sender-STAGE lane eight more
 * (tel_stg/tel_stg_us/tel_pmax_us/tel_xmax_us/tel_abd/tel_pret/tel_prev/
 * tel_sret). The captured de7dd71 fixture and the independently generated
 * e4cbcbe wire hash both predate them. Rather than re-pinning either
 * reference against this branch's own formatter -- which would retire the
 * guard instead of extending it -- splice exactly that run out of the live
 * line, asserting its precise shape first, and hold the remaining stream to
 * the original byte-for-byte contract. tel_pret and tel_sret carry raw
 * syscall returns and are therefore SIGNED, so the scanner accepts a leading
 * '-' -- the one shape difference from the fifteen unsigned counters. */
static size_t strip_sender_fields(char* line) {
	char* start = strstr(line, "\"tel_drop\":");
	assert(start);
	char* end = strstr(start, "\"srv_us\":[");
	assert(end && end > start);
	static const char* const keys[] = {"\"tel_drop\":", "\"tel_it\":",
		"\"tel_sends\":", "\"tel_smax_us\":", "\"tel_qmax\":",
		"\"tel_hb_repl\":", "\"tel_wto\":", "\"tel_stg\":",
		"\"tel_stg_us\":", "\"tel_pmax_us\":", "\"tel_xmax_us\":",
		"\"tel_abd\":", "\"tel_pret\":", "\"tel_prev\":",
		"\"tel_sret\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		if(*walk == '-') walk++; /* tel_pret / tel_sret */
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these fifteen keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* The 2026-09-08 server-loop wedge instrumentation lane (lane/carve-observer-
 * boot) inserts six new keys (srv_loop_it/srv_elapsed_ms/srv_ticks_pend/
 * srv_partial_m/srv_sleep_ms/srv_far_us_max) between srv_gen_backlog and
 * cflood, and the same day's lane/carve-observer-boot --cw-set follow-up
 * inserts a seventh, cw_set_n, right after them (still before cflood). The
 * captured de7dd71 fixture and the e4cbcbe wire hash both predate all seven
 * -- same splice-not-re-pin treatment as strip_sender_fields above.
 * srv_elapsed_ms/srv_partial_m/srv_sleep_ms/srv_far_us_max are SIGNED (int),
 * so the scanner accepts a leading '-', like tel_pret/tel_sret above;
 * cw_set_n is unsigned, like the other three of this run.
 *
 * push-0921/B4c appends an EIGHTH key to the same run, lw_to_admits (also
 * unsigned), immediately after cw_set_n and still before cflood -- same
 * splice-not-re-pin treatment, for the same reason: pinning the captured
 * de7dd71 fixture or the e4cbcbe wire hash against this branch's own
 * formatter would retire those guards rather than extend them. */
static size_t strip_srv_loop_fields(char* line) {
	char* start = strstr(line, "\"srv_loop_it\":");
	assert(start);
	char* end = strstr(start, "\"cflood\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"srv_loop_it\":", "\"srv_elapsed_ms\":",
		"\"srv_ticks_pend\":", "\"srv_partial_m\":", "\"srv_sleep_ms\":",
		"\"srv_far_us_max\":", "\"cw_set_n\":", "\"lw_to_admits\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		if(*walk == '-') walk++; /* the four signed fields */
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these eight keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* The 2026-09-12 authoritative-kick lane (mp-split-0912/5) inserts three new
 * keys (mp_end/mp_end_phase/mp_end_rx) between mp_rx_kb and mp_dec_phase, so
 * an unattended run says HOW its MP session ended. The captured de7dd71
 * fixture and the e4cbcbe wire hash predate them, and the same
 * splice-don't-re-pin rule as the two helpers above applies: pinning either
 * reference against this branch's own formatter would retire the guard rather
 * than extend it. All three are unsigned, so no leading '-' is accepted. */
static size_t strip_mp_end_fields(char* line) {
	char* start = strstr(line, "\"mp_end\":");
	assert(start);
	char* end = strstr(start, "\"mp_dec_phase\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"mp_end\":", "\"mp_end_phase\":",
		"\"mp_end_rx\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these three keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* mp-split-0912 W4 (design 2.7) inserts nine admission-budget keys between
 * mp_dec_need and music_key so a join burst reports its own residency and
 * memory high-water. The captured de7dd71 fixture and the e4cbcbe wire hash
 * predate them, and the same splice-don't-re-pin rule as the three helpers
 * above applies: re-pinning either reference against this branch's own
 * formatter would retire the guard instead of extending it. All nine are
 * unsigned, so no leading '-' is accepted, and the run must be exactly these
 * nine keys in this order -- a tenth field appended to the block without
 * updating this list fails here rather than silently widening the splice. */
static size_t strip_mp_admission_fields(char* line) {
	char* start = strstr(line, "\"mp_adm_radius\":");
	assert(start);
	char* end = strstr(start, "\"music_key\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"mp_adm_radius\":",
		"\"mp_resident_cols\":", "\"mp_backed_cols\":", "\"mp_backing_kb\":",
		"\"mp_backing_peak_kb\":", "\"mp_demotions\":", "\"mp_compactions\":",
		"\"mp_backing_refusals\":", "\"mp_ready_pending\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these nine keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* mp-split-0912/25 inserts ONE key -- mp_end_reason -- between mp_end_rx
 * and mp_dec_phase, so a kick reports the reason TEXT and not just its
 * class. The captured de7dd71 fixture and the e4cbcbe wire hash predate it,
 * and the same splice-don't-re-pin rule as the helpers above applies. This
 * one is the first STRING-valued key any of them splice, so it validates
 * the value the way the others validate digits: an opening quote, then
 * bytes up to the closing quote with backslash escapes consumed in pairs
 * (so an escaped quote inside the reason cannot be mistaken for the
 * terminator), then the comma. It must be spliced BEFORE
 * strip_mp_end_fields, whose end anchor is mp_dec_phase and which would
 * otherwise see this key sitting in the middle of its run. */
static size_t strip_mp_end_reason_field(char* line) {
	char* start = strstr(line, "\"mp_end_reason\":");
	assert(start);
	char* end = strstr(start, "\"mp_dec_phase\":");
	assert(end && end > start);
	const char* walk = start + strlen("\"mp_end_reason\":");
	assert(*walk == '"');
	walk++;
	while(*walk && *walk != '"') {
		if(*walk == '\\') {
			walk++;
			assert(*walk); /* a trailing lone backslash is not valid JSON */
		}
		walk++;
	}
	assert(*walk == '"');
	walk++;
	assert(*walk == ',');
	walk++;
	assert(walk == end); /* the run is exactly this one key */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* mp-split-0912/49 (S-A3) inserts four ALWAYS-EMITTED keys -- split_live/
 * split_pending/split_toggle_ms/split_last_ok -- between worst_parts_us and
 * deaths, so a heartbeat says what the live split toggle was doing at the
 * moment it was sampled. The captured de7dd71 fixture and the independently
 * generated e4cbcbe wire hash both predate them, and the same
 * splice-don't-re-pin rule as the helpers above applies: assert the run's
 * exact shape, cut it out, and hold the remaining stream to its original
 * byte-for-byte contract. split_last_ok is SIGNED (-1 before anything has
 * settled), so the scanner accepts a leading '-', like tel_pret/tel_sret. */
static size_t strip_split_live_fields(char* line) {
	char* start = strstr(line, "\"split_live\":");
	assert(start);
	char* end = strstr(start, "\"deaths\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"split_live\":", "\"split_pending\":",
		"\"split_toggle_ms\":", "\"split_last_ok\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		if(*walk == '-') walk++; /* split_last_ok's "nothing settled" value */
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these four keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* mp-split-0912/68 (S1-d) appends three keys -- act0, act1 and act_health --
 * at the very END of the anchor block, after anchor_damage_cause. The captured
 * de7dd71 fixture predates them, so the same splice-don't-re-pin rule as every
 * helper above applies: assert the run's exact shape (two 6-element unsigned
 * arrays then a 2-element SIGNED one -- act_health carries -1 for "this owner
 * has no body"), cut it out, and hold the rest of the stream to its original
 * byte-for-byte contract. Anchored on the separating comma and required to end
 * exactly at the anchor block's closing brace, so a field silently landing
 * between them fails here rather than being spliced away with the run. */
static size_t strip_split_action_fields(char* line) {
	char* start = strstr(line, ",\"act0\":[");
	assert(start);
	static const char* const keys[] = {",\"act0\":[", ",\"act1\":[",
		",\"act_health\":["};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		unsigned count = i < 2 ? HW_ANCHOR_ACTION_COUNT : 2u;
		for(unsigned k = 0; k < count; k++) {
			if(k) {
				assert(*walk == ',');
				walk++;
			}
			if(*walk == '-') walk++; /* act_health's no-body sentinel */
			assert(*walk >= '0' && *walk <= '9');
			while(*walk >= '0' && *walk <= '9') walk++;
		}
		assert(*walk == ']');
		walk++;
	}
	/* The run is exactly these three keys, and it is the TAIL of the anchor
	 * block: what follows is either that block's closing brace, or the comma
	 * of a later block (cpu/storage) that overwrote the brace with its own
	 * `off - 1` append. Anything else means a field landed inside the run. */
	assert(*walk == '}' || *walk == ',');
	memmove(start, walk, strlen(walk) + 1);
	return strlen(line);
}

/* push-0921 A11's five walker-proof keys, spliced out of the formatter's line
 * the same way every field-run added since the fixture was captured is: the
 * golden ndjson is a real de7dd71 console tape and predates them, so the
 * choice is splice-and-account or re-pin the fixture against this branch's own
 * formatter -- which would retire the guard rather than extend it. */
/* lava-aabb-0924/H1: the four chunk-save failure keys sit between
 * smig_spawners_verified and mp_state. reference_heartbeat predates them, so
 * all four are at their 0 default -- the same splice-not-re-pin treatment. */
static size_t strip_save_fail_fields(char* line) {
	char* start = strstr(line, "\"save_fail_n\":");
	assert(start);
	char* end = strstr(start, "\"mp_state\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"save_fail_n\":", "\"save_fail_stage\":",
		"\"save_fail_sub\":", "\"save_skip_n\":", "\"save_idx_fb\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these five keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

/* G9 R6: the zero-valued light-queue array, an exact 59 B run (v2) between
 * "ndisp" and "wd_main". Spliced out wherever the TNT run is, so every older
 * key-run arithmetic and the reference fixture comparison stay
 * byte-for-byte. */
static size_t strip_lq_fields(char* line) {
	char* start = strstr(line, "\"lq\":[");
	assert(start);
	static const char zero[] = "\"lq\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,"
							   "0,0,0,0,0,0,0,0,0],";
	assert(sizeof(zero) - 1 == 59);
	assert(!strncmp(start, zero, sizeof(zero) - 1));
	/* I07: the zero-valued 14-entry unsaturated drain array follows lq, an
	 * exact 36 B run, spliced out with it. */
	static const char zero_d[]
		= "\"lqd_v\":3,\"lqd\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0],";
	assert(sizeof(zero_d) - 1 == 62);
	assert(!strncmp(start + sizeof(zero) - 1, zero_d, sizeof(zero_d) - 1));
	assert(!strncmp(start + sizeof(zero) - 1 + sizeof(zero_d) - 1,
					"\"wd_main\":", 10));
	memmove(start, start + sizeof(zero) - 1 + sizeof(zero_d) - 1,
		strlen(start + sizeof(zero) - 1 + sizeof(zero_d) - 1) + 1);
	return strlen(line);
}

static size_t strip_tnt_fields(char* line) {
	/* The captured legacy wire predates the always-present payload policy. */
	char* wpay = strstr(line, ",\"wpay\":0,");
	assert(wpay);
	memmove(wpay, wpay + 9, strlen(wpay + 9) + 1);
	(void)strip_lq_fields(line);
	char* start = strstr(line, ",\"tnt_valid\":");
	assert(start);
	static const char zero[] =
		",\"tnt_valid\":0,\"tnt_st\":0,\"tnt_bits\":0,"
		"\"tnt_primed_left\":0,\"tnt_carved\":0,\"tnt_pad\":0,"
		"\"tnt_gen\":0,\"tnt_tick\":0";
	assert(!strncmp(start, zero, sizeof(zero) - 1));
	memmove(start, start + sizeof(zero) - 1,
		strlen(start + sizeof(zero) - 1) + 1);
	return strlen(line);
}

static size_t strip_np_fields(char* line) {
	char* start = strstr(line, "\"np_entered\":");
	assert(start);
	char* end = strstr(start, "\"map_sign\":");
	assert(end && end > start);
	static const char* const keys[] = {"\"np_entered\":", "\"np_skipped\":",
		"\"np_focus\":", "\"np_flags\":", "\"np_rows\":"};
	const char* walk = start;
	for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t n = strlen(keys[i]);
		assert(!strncmp(walk, keys[i], n)); /* exact order, no extras */
		walk += n;
		if(*walk == '-') walk++; /* np_rows is signed */
		assert(*walk >= '0' && *walk <= '9');
		while(*walk >= '0' && *walk <= '9') walk++;
		assert(*walk == ',');
		walk++;
	}
	assert(walk == end); /* the run is exactly these five keys */
	memmove(start, end, strlen(end) + 1);
	return strlen(line);
}

static void test_real_wii_heartbeat_schema(void) {
	char path[1024];
	TEST_SOURCE_PATH(path, "tests/fixtures/ref_heartbeat_de7dd71_tick200.ndjson");
	FILE* f = fopen(path, "rb");
	assert(f);
	char reference[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t ref_size = fread(reference, 1, sizeof(reference) - 1, f);
	assert(!ferror(f) && feof(f));
	assert(fclose(f) == 0);
	while(ref_size && (reference[ref_size - 1] == '\n' || reference[ref_size - 1] == '\r'))
		ref_size--;
	reference[ref_size] = 0;
	struct hw_telemetry_heartbeat hb = reference_heartbeat;
	char legacy[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(legacy, sizeof(legacy),
		"split_anchor_6m_de7dd71_s42_d256_0906_140819", "split_anchor_6m", &hb);
	assert(n >= ref_size && n < sizeof(legacy));
	n = strip_tnt_fields(legacy);
	n = strip_uptime_field(legacy);
	size_t move_bytes = n - strip_mp_move_fields(legacy);
	n -= move_bytes;
	/* S-A3's four keys first (mp-split-0912/49): a distinct anchor pair from
	 * every helper below, so the order is free -- stripped here to keep the
	 * arithmetic reading in wire order. */
	/* S1-d's three anchor-tail keys first (mp-split-0912/68): another
	 * distinct anchor pair, so the order is free here too. */
	size_t after_action = strip_split_action_fields(legacy);
	size_t action_bytes = n - after_action;
	size_t after_split = strip_split_live_fields(legacy);
	size_t split_bytes = after_action - after_split;
	size_t after_reason = strip_mp_end_reason_field(legacy);
	size_t reason_bytes = after_split - after_reason;
	size_t after_adm = strip_mp_admission_fields(legacy);
	size_t adm_bytes = after_reason - after_adm;
	size_t after_mp_end = strip_mp_end_fields(legacy);
	size_t mp_end_bytes = after_adm - after_mp_end;
	size_t after_loop = strip_srv_loop_fields(legacy);
	size_t loop_bytes = after_mp_end - after_loop;
	size_t sender_bytes = after_loop - strip_sender_fields(legacy);
	size_t after_sender = strlen(legacy);
	size_t np_bytes = after_sender - strip_np_fields(legacy);
	size_t after_np = strlen(legacy);
	size_t save_fail_bytes = after_np - strip_save_fail_fields(legacy);
	n -= (action_bytes + split_bytes + reason_bytes + adm_bytes + mp_end_bytes
		  + loop_bytes + sender_bytes + np_bytes + save_fail_bytes);
	/* Three zero-valued keys from mp-split-0912/68 (S1-d):
	 * ,"act0":[0,0,0,0,0,0] (21 B) + ,"act1":[0,0,0,0,0,0] (21 B)
	 * + ,"act_health":[0,0] (19 B). reference_heartbeat predates the
	 * per-owner action tallies entirely, so all three sit at their struct
	 * default -- the same splice-not-re-pin treatment as every run below. */
	assert(action_bytes == 61);
	/* Four zero-valued keys from mp-split-0912/49 (S-A3):
	 * "split_live":0, (15 B) + "split_pending":0, (18 B)
	 * + "split_toggle_ms":0, (20 B) + "split_last_ok":0, (18 B).
	 * reference_heartbeat predates the live toggle entirely, so all four sit
	 * at their struct default -- the same splice-not-re-pin treatment as the
	 * key runs below. */
	assert(split_bytes == 71);
	/* One empty-string key from mp-split-0912/25:
	 * "mp_end_reason":"", -- 15 B of quoted key + ':' + 2 quotes + ','.
	 * reference_heartbeat is a SINGLE-PLAYER split_anchor_6m capture with
	 * mp_end == 0, so the field is legitimately empty by its own contract,
	 * not merely unset. */
	assert(reason_bytes == 19);
	/* Nine zero-valued keys from mp-split-0912 W4 (design 2.7):
	 * "mp_adm_radius":0, (18 B) + "mp_resident_cols":0, (21)
	 * + "mp_backed_cols":0, (19) + "mp_backing_kb":0, (18)
	 * + "mp_backing_peak_kb":0, (23) + "mp_demotions":0, (17)
	 * + "mp_compactions":0, (19) + "mp_backing_refusals":0, (24)
	 * + "mp_ready_pending":0, (21). reference_heartbeat is a SINGLE-PLAYER
	 * split_anchor_6m capture, so every one of them is legitimately 0 --
	 * there was no MP session and no compressed body was ever allocated. */
	assert(adm_bytes == 180);
	/* Three zero-valued keys from the 2026-09-12 authoritative-kick lane:
	 * "mp_end":0, (11 B) + "mp_end_phase":0, (17 B) + "mp_end_rx":0, (14 B).
	 * reference_heartbeat leaves them at their 0 default, like both key runs
	 * below. */
	assert(mp_end_bytes == 42);
	/* Fifteen zero-valued keys: the original seven (95 B) plus the
	 * 2026-09-08 stage run's eight, which at value 0 cost
	 * 12+15+16+16+12+13+13+13 = 110 B. */
	assert(sender_bytes == 205);
	/* Eight zero-valued keys: the 2026-09-08 server-loop wedge
	 * instrumentation lane's six (108 B) plus the same day's --cw-set
	 * follow-up's cw_set_n (13 B, "cw_set_n":0,) plus push-0921/B4c's
	 * lw_to_admits (17 B, "lw_to_admits":0,) -- reference_heartbeat leaves
	 * them all at their 0 default, same as the sender-stage keys above. */
	assert(loop_bytes == 138);
	/* Five zero-valued keys from push-0921 A11 (review A9-3):
	 * ,"np_entered":0 (15 B) + "np_skipped":0, (15) + "np_focus":0, (13)
	 * + "np_flags":0, (13) + "np_rows":0, (12). reference_heartbeat predates
	 * the walker-proof fields entirely, and a heartbeat from any profile but
	 * menus_dwell leaves them at that 0 default anyway -- menu_autopilot's
	 * getters all return 0 when the walker was never armed. */
	assert(np_bytes == 68);
	/* Four zero-valued keys from lava-aabb-0924/H1 (chunk-save failure
	 * visibility): "save_fail_n":0, (16 B) + "save_fail_stage":0, (20)
	 * + "save_fail_sub":0, (18) + "save_skip_n":0, (16) -- each quoted key +
	 * ':' + '0' + ','. reference_heartbeat predates them; a run with no
	 * failed save leaves them at 0 anyway. +16 for the H2 review fix (4)
	 * key "save_idx_fb":0, -> 86. */
	assert(save_fail_bytes == 86);
	/* Includes all 173 keys in fixture order, and every captured value. */
	assert_reference_tokens(reference, legacy);
	hb.cpu.enabled = true;
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t m = hw_telemetry_format_heartbeat(line, sizeof(line),
		"split_anchor_6m_de7dd71_s42_d256_0906_140819", "split_anchor_6m", &hb);
	assert(m >= ref_size && m < sizeof(line));
	m = strip_tnt_fields(line);
	m = strip_uptime_field(line);
	assert(m - strip_mp_move_fields(line) == move_bytes);
	m -= move_bytes;
	m -= (action_bytes + split_bytes + reason_bytes + adm_bytes + mp_end_bytes
		  + loop_bytes + sender_bytes + np_bytes + save_fail_bytes);
	assert(strip_split_action_fields(line)
		   == m + split_bytes + reason_bytes + adm_bytes + mp_end_bytes
			   + loop_bytes + sender_bytes + np_bytes + save_fail_bytes);
	assert(strip_split_live_fields(line)
		   == m + reason_bytes + adm_bytes + mp_end_bytes + loop_bytes
			   + sender_bytes + np_bytes + save_fail_bytes);
	assert(strip_mp_end_reason_field(line)
		   == m + adm_bytes + mp_end_bytes + loop_bytes + sender_bytes
			   + np_bytes + save_fail_bytes);
	assert(strip_mp_admission_fields(line)
		   == m + mp_end_bytes + loop_bytes + sender_bytes + np_bytes
			   + save_fail_bytes);
	assert(strip_mp_end_fields(line)
		   == m + loop_bytes + sender_bytes + np_bytes + save_fail_bytes);
	assert(strip_srv_loop_fields(line)
		   == m + sender_bytes + np_bytes + save_fail_bytes);
	assert(strip_sender_fields(line) == m + np_bytes + save_fail_bytes);
	assert(strip_np_fields(line) == m + save_fail_bytes);
	assert(m == strip_save_fail_fields(line) && m > n); /* H1 keys */
	assert(!memcmp(line, legacy, n - 1));
	assert(!strcmp(line + n - 1,
		",\"cpu_clock_step_ns\":0,\"cpu_valid\":0,\"cpu_ticks\":0,"
		"\"cpu_srv_us\":[0,0,0,0,0,0,0,0,0,0,0],"
		/* TPS_PART_COUNT wide, loop-emitted: 22 since TPS_REGION_PRESERVE was
		 * APPENDED (2026-09-08). This is the opt-in CPU extension, not the 173-key
		 * legacy line the captured real-Wii fixture pins, so the fixture and
		 * test_send_legacy_heartbeat_wire_identical are untouched. */
		"\"cpu_nested_us\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0],"
		"\"cpu_waits\":[0,0,0,0,0,0],\"cpu_main_us\":0,\"cpu_mesher_us\":0,"
		"\"cpu_frames\":0,\"cpu_preemptions_available\":false,"
		"\"cpu_packed_us\":0,\"cpu_clock_mode\":0}"));
	/* Therefore keys(line) == keys(reference) + exactly these twelve CPU keys. */
	struct socket_send_double sock = {0};
	assert(hw_telemetry_test_send_line_with(line, socket_send, &sock));
	assert_send_wire(&sock, line, m);
	printf("PASS real-Wii heartbeat: 173 legacy + 12 CPU keys; reference %zu, legacy %zu, CPU %zu bytes; budget %zu B/s\n",
		ref_size, n, m, m + 1 + 1920);
}

static void test_send_legacy_heartbeat_wire_identical(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t len = hw_telemetry_format_heartbeat(line, sizeof(line), "legacy",
		"heartbeat_selftest", &hb);
	assert(len < sizeof(line));
	len = strip_tnt_fields(line);
	len = strip_uptime_field(line);
	const size_t full_len = len;
	len = strip_mp_move_fields(line);
	const size_t after_move_len = len;
	len = strip_split_live_fields(line); /* mp-split-0912/49 S-A3 toggle keys */
	const size_t after_split_len = len;
	len = strip_mp_end_reason_field(line); /* mp-split-0912/25 reason text */
	const size_t after_reason_len = len;
	len = strip_mp_admission_fields(line); /* W4 admission-budget keys */
	const size_t after_adm_len = len;
	len = strip_mp_end_fields(line); /* 2026-09-12 authoritative-kick keys */
	const size_t after_mp_end_len = len;
	len = strip_srv_loop_fields(line); /* 2026-09-08 server-loop wedge keys */
	const size_t after_loop_len = len;
	len = strip_sender_fields(line); /* see the helper: 2026-09-07 sender keys */
	const size_t after_sender_len = len;
	len = strip_np_fields(line); /* push-0921 A11 walker-proof keys */
	const size_t after_np_len = len;
	len = strip_save_fail_fields(line); /* lava-aabb-0924/H1 save-failure keys */
	/* Same 205 B of zero-valued sender keys the schema test above splices
	 * out (95 for the original seven, 110 for the 2026-09-08 stage eight),
	 * plus 138 B of zero-valued server-loop-wedge-plus-cw_set_n-plus-
	 * lw_to_admits keys (also spliced out above: 108 for the six original
	 * server-loop fields, +13 for the same day's --cw-set follow-up's
	 * cw_set_n, +17 for push-0921/B4c's lw_to_admits).
	 * The e4cbcbe wire hash below is held byte-for-byte on what remains --
	 * the SAME remainder as before this lane, since both new key runs are
	 * fully spliced out before the hash. */
	/* Plus 42 B of zero-valued mp_end/mp_end_phase/mp_end_rx (the 2026-09-12
	 * authoritative-kick lane), spliced out first and likewise absent from
	 * the hashed remainder. */
	/* And 180 B of zero-valued W4 admission-budget keys (design 2.7), the
	 * same nine the schema test splices out: stripped FIRST here, so the
	 * e4cbcbe remainder this test hashes is byte-identical to what it was
	 * before W4. */
	/* And 19 B of the empty mp_end_reason (mp-split-0912/25): this fixture is
	 * a zero-filled heartbeat, so mp_end == 0 and the reason is empty by
	 * contract. Stripped FIRST, so the e4cbcbe remainder this test hashes is
	 * byte-identical to what it was before this lane. */
	/* And 71 B of the four zero-valued S-A3 split-toggle keys
	 * (mp-split-0912/49) -- this fixture is a zero-filled heartbeat, so the
	 * toggle is untouched by contract. Stripped FIRST, so the e4cbcbe
	 * remainder this test hashes is byte-identical to what it was before this
	 * lane. */
	assert(full_len - after_move_len == 50);
	assert(after_move_len - after_split_len == 71);
	assert(after_split_len - after_reason_len == 19);
	assert(after_reason_len - after_adm_len == 180);
	assert(after_adm_len - after_mp_end_len == 42);
	assert(after_mp_end_len - after_loop_len == 138);
	assert(after_loop_len - after_sender_len == 205);
	/* And 68 B of the five zero-valued walker-proof keys (push-0921 A11):
	 * this fixture is a zero-filled heartbeat under heartbeat_selftest, where
	 * the walker was never armed and every menu_autopilot getter returns 0 by
	 * contract. Spliced out like every run above, so the e4cbcbe remainder
	 * this test hashes stays byte-identical to what it was before the lane. */
	assert(after_sender_len - after_np_len == 68);
	/* And 86 B of the five zero-valued chunk-save keys (lava-aabb-0924/H1's
	 * four + the H2 review fix (4) save_idx_fb): a zero-filled heartbeat has
	 * no failed save and no index fallback, so all five are 0 by contract.
	 * Spliced out like every run above; the e4cbcbe remainder stays
	 * byte-identical. */
	assert(after_np_len - len == 86);
	// Independently generated from e4cbcbe's formatter (not this branch).
	uint64_t hash = UINT64_C(14695981039346656037);
	for(size_t i = 0; i < len; i++) {
		hash ^= (unsigned char)line[i];
		hash *= UINT64_C(1099511628211);
	}
	assert(len == 2480 && hash == UINT64_C(0xe4e4fe3898812136));
	struct socket_send_double sock = {0};
	assert(hw_telemetry_test_send_line_with(line, socket_send, &sock));
	// The old send_line_with emitted exactly formatter bytes plus one LF.
	assert_send_wire(&sock, line, len);
	// Pin the sub-4K contract independently of future formatter growth.
	static const char legacy[] =
		"{\"event\":\"heartbeat\",\"run_id\":\"legacy\",\"frame\":50,\"tel_fail\":0}";
	sock = (struct socket_send_double){0};
	assert(sizeof(legacy) < 4096);
	memset(&tel_test_ring, 0, sizeof(tel_test_ring));
 assert(cw_tel_publish(&tel_test_ring, legacy));
 assert(hw_telemetry_test_send_line_with(cw_tel_peek(&tel_test_ring), socket_send, &sock));
 cw_tel_pop(&tel_test_ring);
	assert(sock.calls == 2 && sock.requests[0] == sizeof(legacy) - 1);
	assert_send_wire(&sock, legacy, sizeof(legacy) - 1);
	puts("PASS tel4k: legacy heartbeat wire byte-identical, including one LF");
}

static void test_tnt_verdict_field_is_always_formatted(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(line, sizeof line, "tnt-red",
		"heartbeat_selftest", &hb);
	assert(n > 0 && n < sizeof line);
	assert(strstr(line, "\"tnt_st\":") != NULL);
}

static void test_watchdog_dump_skips_tcp_when_send_lock_busy(void) {
	struct sink_capture cap;
	init_capture_telemetry(&cap);

	hw_telemetry_test_set_send_lock_busy(true);
	hw_telemetry_emit_dump("HANG", "busy", true);
	assert(cap.count == 0);
	assert(hw_telemetry_test_send_lock_blocks() == 1);

	hw_telemetry_test_set_send_lock_busy(false);
	hw_telemetry_emit_dump("HANG", "free", true);
	assert(cap.count == 1);
	assert(strstr(cap.lines[0], "\"event\":\"fault\""));
	assert(strstr(cap.lines[0], "\"text\":\"free\""));
	assert(hw_telemetry_test_send_lock_blocks() == 0);

	hw_telemetry_test_set_sink(NULL, NULL);
}

struct preconnect_capture {
	char bytes[131072]; /* O20: a whole packed preconnect arena fits */
	size_t len;
	int fail_after_lines; // -1 = never fail; else fail once N full lines sent
};

static int preconnect_send_bytes(const char* data, size_t len, void* user) {
	struct preconnect_capture* cap = user;
	if(cap->fail_after_lines >= 0) {
		int newlines = 0;
		for(size_t i = 0; i < cap->len; i++)
			if(cap->bytes[i] == '\n')
				newlines++;
		if(newlines >= cap->fail_after_lines)
			return -1;
	}
	assert(cap->len + len < sizeof(cap->bytes));
	memcpy(cap->bytes + cap->len, data, len);
	cap->len += len;
	return (int)len;
}

static void test_preconnect_buffer_pins_boot_and_rings_rest(void) {
	/* O20: small lines no longer compete for eight 12 KB slots -- ten short
	 * lines all fit the packed arena and flush in order, none dropped. */
	hw_telemetry_test_preconnect_reset();
	char name[8];
	for(int i = 1; i <= 10; i++) {
		snprintf(name, sizeof(name), "L%d", i);
		assert(!hw_telemetry_test_preconnect_store(name));
	}
	assert(hw_telemetry_test_preconnect_count() == 10);
	static struct preconnect_capture cap;
	memset(&cap, 0, sizeof cap);
	cap.fail_after_lines = -1;
	unsigned sent = 0;
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 10);
	cap.bytes[cap.len] = '\0';
	assert(strcmp(cap.bytes, "L1\nL2\nL3\nL4\nL5\nL6\nL7\nL8\nL9\nL10\n") == 0);
	// One-shot: the buffer is retired after the first flush...
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 0);
	// ...and post-flush stores are no-ops.
	hw_telemetry_test_preconnect_store("late");
	assert(hw_telemetry_test_preconnect_count() == 10);
}

/* O20 (real-Wii HW1/HW2 boat smokes): the vehicle profile emits a boot burst
 * of 12+ lines before the pull collector connects -- boot, audio_load, a
 * heartbeat, freeze_diag, rpc_watch, audio_deferred_scan, three thread_diag,
 * run_start, phase_begin, another heartbeat. The old 8 x 12 KB slot buffer
 * evicted the oldest ring lines (the thread_diags), the eviction counted as
 * tel_drop, and host_vehicle_smoke_8m's collector fails on ANY tel_drop at
 * the next heartbeat -- every hardware vehicle run died there (~7.6 s). The
 * same 96 KB, packed, must carry the whole burst: every line, in order, and
 * no store reports a drop. */
/* O20: the vehicle driver's verdict rides the heartbeat (the vehicle
 * collector stops on the first heartbeat with a fault counter, before any
 * later row), only when set; the line stays one well-formed JSON object. */
static void test_heartbeat_vs_status(void) {
	static char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	struct hw_telemetry_heartbeat hb = {.tick = 7};
	size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "r", "host_vehicle_smoke_8m", &hb);
	assert(n < sizeof(buf) && !strstr(buf, "vs_status"));
	hb.vs_status = "fail:rig_world_create_refused";
	n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "r", "host_vehicle_smoke_8m", &hb);
	assert(n < sizeof(buf));
	assert(strstr(buf, ",\"vs_status\":\"fail:rig_world_create_refused\"}"));
	assert(buf[n - 1] == '}' && strchr(buf, '}') != NULL);
	size_t opens = 0, closes = 0;
	for(size_t i = 0; i < n; i++) {
		opens += buf[i] == '{';
		closes += buf[i] == '}';
	}
	assert(opens == closes);
	puts("PASS heartbeat vs_status: carried only when set, valid JSON object");
}

static void test_preconnect_vehicle_boot_burst_fits(void) {
	hw_telemetry_test_preconnect_reset();
	static char hb[4200];
	memset(hb, 'h', sizeof hb - 1);
	hb[sizeof hb - 1] = '\0';
	hb[0] = 'H';
	static char audio[1200];
	memset(audio, 'a', sizeof audio - 1);
	audio[sizeof audio - 1] = '\0';
	const char* burst[12] = {"boot", audio, hb, "freeze_diag", "rpc_watch",
		"audio_deferred_scan", "thread_diag1", "thread_diag2", "thread_diag3",
		"run_start", "phase_begin", hb};
	for(int i = 0; i < 12; i++)
		assert(!hw_telemetry_test_preconnect_store(burst[i])
			   && "a vehicle boot burst must not evict (tel_drop stays 0)");
	static struct preconnect_capture cap;
	memset(&cap, 0, sizeof cap);
	cap.fail_after_lines = -1;
	unsigned sent = 0;
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 12);
	cap.bytes[cap.len] = '\0';
	const char* at = cap.bytes;
	for(int i = 0; i < 12; i++) {
		size_t n = strlen(burst[i]);
		assert(strncmp(at, burst[i], n) == 0 && at[n] == '\n');
		at += n + 1;
	}
	assert(*at == '\0');
}

/* O20: a genuinely full arena still pins the boot line, evicts the OLDEST
 * other lines, and reports every eviction as a drop (the counter keeps its
 * meaning: a record that never reached the wire). */
/* R08 F4: one store can evict SEVERAL packed records; every evicted record
 * is a lost record and must count (R08's counterexample, verbatim). */
static void test_preconnect_multi_eviction_counts_each(void) {
	hw_telemetry_test_preconnect_reset();
	static char mid[1536], big[12288];
	memset(mid, 'm', sizeof mid - 1);
	mid[sizeof mid - 1] = '\0';
	memset(big, 'b', sizeof big - 1);
	big[sizeof big - 1] = '\0';
	assert(hw_telemetry_test_preconnect_store_n("boot") == 0);
	for(int i = 0; i < 63; i++)
		assert(hw_telemetry_test_preconnect_store_n(mid) == 0);
	const unsigned evicted = hw_telemetry_test_preconnect_store_n(big);
	printf("F4: one heartbeat-sized store evicted %u records\n", evicted);
	assert(evicted == 8 && "every evicted record is counted, not one per call");
	assert(hw_telemetry_test_preconnect_count() == 1u + 63u + 1u);
	puts("PASS R08 F4: multi-eviction counts each lost record");
}

static void test_preconnect_full_arena_evicts_oldest_and_reports(void) {
	hw_telemetry_test_preconnect_reset();
	static char big[11000];
	assert(!hw_telemetry_test_preconnect_store("boot"));
	unsigned drops = 0;
	for(int i = 0; i < 12; i++) {
		memset(big, 'a' + i, sizeof big - 1);
		big[sizeof big - 1] = '\0';
		if(hw_telemetry_test_preconnect_store(big))
			drops++;
	}
	assert(drops > 0 && "an over-full arena must report its evictions");
	static struct preconnect_capture cap;
	memset(&cap, 0, sizeof cap);
	cap.fail_after_lines = -1;
	unsigned sent = 0;
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 1u + 12u - drops);
	cap.bytes[cap.len] = '\0';
	assert(strncmp(cap.bytes, "boot\n", 5) == 0 && "boot stays pinned");
	/* the survivors are the NEWEST, in order: the last line is the 'l' run */
	const char* last = cap.bytes + cap.len - 2;
	assert(*last == 'a' + 11);
	const char* first_kept = cap.bytes + 5;
	assert(*first_kept == (char)('a' + (int)drops));
}

static void test_preconnect_buffer_partial_fill_keeps_order(void) {
	hw_telemetry_test_preconnect_reset();
	hw_telemetry_test_preconnect_store("boot");
	hw_telemetry_test_preconnect_store("hb1");
	hw_telemetry_test_preconnect_store("hb2");
	struct preconnect_capture cap = {.fail_after_lines = -1};
	unsigned sent = 0;
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 3);
	cap.bytes[cap.len] = '\0';
	assert(strcmp(cap.bytes, "boot\nhb1\nhb2\n") == 0);
}

static void test_preconnect_flush_failure_stops_and_retires(void) {
	hw_telemetry_test_preconnect_reset();
	hw_telemetry_test_preconnect_store("boot");
	hw_telemetry_test_preconnect_store("hb1");
	hw_telemetry_test_preconnect_store("hb2");
	struct preconnect_capture cap = {.fail_after_lines = 1};
	// Send fails once one full line is out: flush reports FAILURE (the caller
	// must tear the client down -- the stream is poisoned), only "boot"
	// counted as sent, and the buffer still retires (no duplicate re-flush).
	unsigned sent = 0;
	assert(!hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 1);
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 0);
}

static void test_quiesce_stops_all_sends_until_reinit(void) {
	struct sink_capture cap;
	init_capture_telemetry(&cap);
	assert(!hw_telemetry_quiesced());
	hw_telemetry_emit_profile_done("ok");
	assert(cap.count == 1);
	// After quiesce, EVERY emit is a no-op -- heartbeat sends (and their
	// failure-teardown net calls) must be unreachable during the auto-exit
	// grace window.
	observer_close_checks = 1;
	hw_telemetry_quiesce();
	assert(observer_close_checks == 2);
	observer_close_checks = 0;
	assert(hw_telemetry_quiesced());
	hw_telemetry_emit_profile_done("ok");
	hw_telemetry_emit_dump("late_dump", "text", false);
	assert(cap.count == 2); /* profile_done and seal, no late records */
	// A fresh init is a fresh session: quiescence does not leak into it.
	struct sink_capture cap2;
	init_capture_telemetry(&cap2);
	assert(!hw_telemetry_quiesced());
	hw_telemetry_emit_profile_done("ok");
	assert(cap2.count == 1);
	observer_close_checks = 1;
	hw_telemetry_shutdown();
	assert(observer_close_checks == 2 && cap2.count == 2);
	observer_close_checks = 0;
	hw_telemetry_test_set_sink(NULL, NULL);
}

static void test_established_client_send_failure_quiesces_immediately(void) {
	// task_08716cec (2026-08-22 hw_run auto-exit strand fix). Root cause:
	// tmp/wii_runs/staged_far_walk_6m_20260822_124510 (far_walk_6m, 360s
	// duration) died with the collector's last received heartbeat at 261
	// (elapsed 293.8s) -- the NEXT heartbeat's send against the already-
	// ESTABLISHED client failed, and the OLD code's inline net_close() right
	// there is the exact main-thread wedge vector
	// docs/endgame_progress.md's 2026-08-18 investigation already named
	// ("net_send + net_close ON THE MAIN THREAD"), previously guarded ONLY
	// for the post-"ok" trailing grace window. The console was found
	// in-game 30+ minutes later, never reaching main.c's
	// hw_run_auto_exit_ready() check. Fix: budget = 1 (not N) -- one
	// established-client send failure quiesces immediately, exactly like
	// the already-trusted post-"ok" quiesce, generalized to fire the
	// instant there is any evidence the collector is gone rather than only
	// once the run's own duration has elapsed.
	struct sink_capture cap;
	init_capture_telemetry(&cap);
	assert(!hw_telemetry_quiesced());

	hw_telemetry_emit_heartbeat(&(struct hw_telemetry_heartbeat){0});
	assert(cap.count == 1); // heartbeat 1: collector alive, delivered fine
	assert(!hw_telemetry_quiesced());

	// Simulates the Wii-only trigger: heartbeat 2's send fails against the
	// established client (the collector just died).
	hw_telemetry_test_note_established_client_send_failure();
	assert(hw_telemetry_quiesced());

	// Every further emit -- heartbeats, the run's own profile_done("ok"),
	// even a late crash-mailbox dump -- must now be a pure no-op: nothing
	// reaches the sink (i.e. nothing would reach net_send/net_accept/
	// net_close on real hardware), so nothing on the exit path can block.
	hw_telemetry_emit_heartbeat(&(struct hw_telemetry_heartbeat){0});
	hw_telemetry_emit_profile_done("ok");
	hw_telemetry_emit_dump("late", "text", false);
	assert(cap.count == 1);
}

// T-a (2026-09-03, Round 3 (3) "walk wedge" telemetry self-quiesce fix): the
// pure classify state machine, tested directly (no socket, no PLATFORM_WII
// build needed -- see hw_telemetry.h's struct hw_telemetry_send_fail_state
// doc comment for why this is the injectable seam instead of driving it
// through send_line_mode, whose real Wii accept/close logic never compiles
// under PLATFORM_PC in the first place).

// 2026-09-07 carve-observer stream death. Real Wii, profile split_anchor_6m
// with --cw-carve-census: 63 heartbeats then silence, while the game ran on
// (frame_counter still climbing at 60/s, world_loaded true). -ENOBUFS is
// lwIP/IOS back-pressure -- the send buffer is momentarily full -- and the
// classifier used to file it under "hard errno", closing the socket and
// quiescing the whole session on the FIRST occurrence.
static void test_send_fail_classify_enobufs_is_back_pressure(void) {
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket = true;
	hw_telemetry_send_fail_classify(&st, -ENOBUFS, &close_socket);
	assert(!close_socket && !st.quiesced);
	assert(st.fail_count == 1 && st.consec_fail == 1 && st.last_errno == -ENOBUFS);
	// Mixing the transient codes still accumulates ONE streak. The strike
	// counter now advances through the escalating 2/8/32ms pacing ladder
	// (2026-09-07 fix round) before quiescing, so the THIRD consecutive
	// strike (unlike before) still survives -- only the FOURTH quiesces.
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(!close_socket && !st.quiesced && st.consec_fail == 2);
	hw_telemetry_send_fail_classify(&st, -EWOULDBLOCK, &close_socket);
	assert(!close_socket && !st.quiesced && st.consec_fail == 3);
	hw_telemetry_send_fail_classify(&st, -ENOBUFS, &close_socket);
	assert(!close_socket && st.quiesced && st.consec_fail == 4);
	// A delivered line in between clears the streak, so sporadic
	// back-pressure over a long run never accumulates into a false kill.
	hw_telemetry_send_fail_state_reset(&st);
	for(unsigned i = 0; i < 2000; i++) {
		hw_telemetry_send_fail_classify(&st, -ENOBUFS, &close_socket);
		hw_telemetry_send_fail_classify(&st, -EWOULDBLOCK, &close_socket);
		hw_telemetry_send_fail_state_note_success(&st);
		assert(!st.quiesced && !close_socket);
	}
	assert(st.fail_count == 4000);
	puts("PASS backpressure: -ENOBUFS is transient (four-strike, 2026-09-07 "
		 "escalated pacing), 4000 interleaved back-pressure events never "
		 "quiesce a live stream");
}

/* Transport stub for the framing soak: hands back short positive writes and,
 * on a deterministic schedule, a transient negative -- optionally after
 * queuing an unknowable prefix, exactly like libogc's net_send. */
struct backpressure_wire {
	char bytes[786432];
	size_t used;
	unsigned calls;
	uint32_t rng;
	bool allow_inject;    /* the caller models the sender's post-failure pacing */
	unsigned injected, hidden_events;
};

static uint32_t bp_rand(struct backpressure_wire* w) {
	w->rng = w->rng * UINT32_C(1664525) + UINT32_C(1013904223);
	return w->rng >> 8;
}

static int backpressure_send(const char* data, size_t len, void* user) {
	struct backpressure_wire* w = user;
	w->calls++;
	uint32_t r = bp_rand(w);
	/* Real back-pressure clears: the caller re-arms this only while fewer
	 * than four lines in a row have failed, which is what the sender's
	 * ESCALATING post-failure pacing (hw_telemetry.c sender_entry's
	 * transient_pace_us, 2026-09-07 fix round) buys on hardware -- the
	 * documented 2/8/32ms-per-strike, 42ms-total bound. A genuine fourth
	 * consecutive failure exceeds that bound and SHOULD quiesce. */
	if((r % 23u) == 0u && w->allow_inject) {
		static const int codes[3] = {-EAGAIN, -EWOULDBLOCK, -ENOBUFS};
		w->allow_inject = false;
		w->injected++;
		if((r / 23u) % 2u == 0u && len > 1) { /* queue an unknowable prefix */
			size_t hidden = (r / 46u) % (len - 1) + 1;
			assert(w->used + hidden < sizeof(w->bytes));
			memcpy(w->bytes + w->used, data, hidden);
			w->used += hidden;
			w->hidden_events++;
		}
		return codes[(r / 3u) % 3u];
	}
	/* Mostly complete writes with a steady minority of short ones. */
	size_t n = (len > 1 && (r % 4u) == 0u) ? (r % len) + 1 : len;
	assert(w->used + n < sizeof(w->bytes));
	memcpy(w->bytes + w->used, data, n);
	w->used += n;
	return (int)n;
}

// Brief deliverable (4b/4d): framing must be atomic per line under partial
// writes and transient errors, and the collector must survive an isolated
// malformed line. Interleaves the three real producers (heartbeat, settle,
// carve) for 5,000 records through the production send_line_with path.
static void test_backpressure_soak_keeps_framing_and_stream(void) {
	enum { RECORDS = 5000 };
	static struct backpressure_wire wire;
	memset(&wire, 0, sizeof(wire));
	wire.rng = 0x5eed1234u;
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	static char sent[RECORDS][160];
	static unsigned delivered_idx[RECORDS];
	unsigned delivered = 0, failed = 0, consec_line_fail = 0, worst_line_fail = 0;
	for(unsigned i = 0; i < RECORDS; i++) {
		const char* kind = (i % 3u) == 0u ? "heartbeat"
			: ((i % 3u) == 1u ? "settle" : "carve_tenant");
		int n = snprintf(sent[i], sizeof(sent[i]),
			"{\"event\":\"%s\",\"seq\":%u,\"pad\":\"%s\"}", kind, i,
			(i % 3u) == 2u ? "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" : "b");
		assert(n > 0 && (size_t)n < sizeof(sent[i]));
		bool close_socket = false;
		/* Model the sender's escalating post-failure pacing: after three
		 * consecutive abandoned lines it has waited 2+8+32ms, so lwIP has
		 * drained by the fourth (2026-09-07 fix round bound). */
		wire.allow_inject = consec_line_fail < 3;
		if(hw_telemetry_test_send_line_with_state(sent[i], backpressure_send,
			&wire, &st, &close_socket)) {
			delivered_idx[delivered++] = i;
			consec_line_fail = 0;
		} else {
			failed++;
			if(++consec_line_fail > worst_line_fail)
				worst_line_fail = consec_line_fail;
		}
		assert(!close_socket);          /* transient never closes the socket */
		assert(!st.quiesced);           /* ... and never kills the stream */
	}
	assert(worst_line_fail == 3); /* the three-in-a-row case really occurred */
	assert(wire.injected > 100 && wire.hidden_events > 20); /* stub really fired */
	assert(delivered > RECORDS * 4 / 5); /* the overwhelming majority land */
	assert(st.fail_count == failed);

	/* Replay the wire exactly as the collector does: split on '\n', and
	 * every delivered record must appear complete, in order, exactly once.
	 * Anything else is a truncated prefix -- allowed, but it must never run
	 * into the next record (that would be a framing break), and never three
	 * in a row (wii_telemetry_server.py note_bad_line's failure threshold). */
	unsigned matched = 0, bad = 0, consecutive_bad = 0, worst_consecutive = 0;
	for(char* p = wire.bytes; p < wire.bytes + wire.used;) {
		char* nl = memchr(p, '\n', (size_t)(wire.bytes + wire.used - p));
		size_t len = nl ? (size_t)(nl - p) : (size_t)(wire.bytes + wire.used - p);
		if(len == 0) { p += 1; continue; }
		const char* expect = matched < delivered ? sent[delivered_idx[matched]] : NULL;
		if(expect && len == strlen(expect) && !memcmp(p, expect, len)) {
			matched++;
			consecutive_bad = 0;
		} else if(len > sizeof "{\"event\":\"tel_cut\",\"n\":"
				  && !memcmp(p, "{\"event\":\"tel_cut\",\"n\":",
							 sizeof "{\"event\":\"tel_cut\",\"n\":" - 1)
				  && p[len - 1] == '}') {
			/* TELCUT r2: a complete tel_cut marker naming the cut just
			 * before it -- valid JSON, which resets the collector's
			 * consecutive-bad count exactly like any parsed row. r3: one
			 * marker per cut, so n strictly increases (a duplicate fails). */
			static unsigned long last_cut_n;
			unsigned long cut_n = strtoul(p + sizeof "{\"event\":\"tel_cut\",\"n\":" - 1, NULL, 10);
			assert(cut_n > last_cut_n);
			last_cut_n = cut_n;
			consecutive_bad = 0;
		} else {
			/* A partial record only. It must be a genuine PREFIX of the
			 * record that was abandoned -- never a splice of two records. */
			bad++;
			consecutive_bad++;
			if(consecutive_bad > worst_consecutive)
				worst_consecutive = consecutive_bad;
			assert(!memchr(p, '}', len) || p[len - 1] == '}');
		}
		if(!nl) break;
		p = nl + 1;
	}
	assert(matched == delivered); /* every delivered line intact and in order */
	assert(worst_consecutive < 3); /* collector never sees 3 consecutive bad */
	printf("PASS backpressure soak: %u records, %u delivered intact in order, "
		   "%u abandoned, %u injected transients (%u with hidden prefixes), "
		   "%u malformed lines (worst run %u < 3), stream never quiesced\n",
		   (unsigned)RECORDS, delivered, failed, wire.injected,
		   wire.hidden_events, bad, worst_consecutive);
}

/* Transport stub for the bounded-run soak: SCRIPTED (not random) -- returns
 * a transient negative with zero bytes queued (a clean abandon, no hidden
 * prefix) for exactly as many consecutive calls as the driver's schedule
 * asks, then behaves like a healthy transport. */
struct bounded_run_wire {
	char bytes[65536];
	size_t used;
	unsigned calls;
	bool force_fail;
};

static int bounded_run_send(const char* data, size_t len, void* user) {
	struct bounded_run_wire* w = user;
	w->calls++;
	if(w->force_fail) {
		static const int codes[3] = {-EAGAIN, -EWOULDBLOCK, -ENOBUFS};
		return codes[w->calls % 3u];
	}
	assert(w->used + len < sizeof(w->bytes));
	memcpy(w->bytes + w->used, data, len);
	w->used += len;
	return (int)len;
}

// Brief deliverable #2 (2026-09-07 fix round): the ORIGINAL soak above gates
// its injected failures on consec_line_fail < 3, which makes a genuine 4th
// consecutive failure IMPOSSIBLE by construction -- its assert(!st.quiesced)
// proves the gate matches the bound, not that the bound itself is right.
// This variant SCRIPTS exact runs of 3 and 6 consecutive forced transient
// failures (no self-gating, no randomness) and checks the documented bound
// from hw_telemetry.c's escalating pacing ladder
// (HW_TELEMETRY_SEND_FAIL_QUIESCE_STRIKES == 4, 2/8/32ms per strike, 42ms
// total): a run of exactly 3 must be survived intact -- twice, proving it is
// not a one-shot fluke -- while a run of 6 (the top of the requested 3-6
// range) must quiesce EXACTLY on its 4th consecutive failure, and once
// quiesced every later record (the remaining 2 of that scripted run, and
// every healthy record afterward) must be a pure no-op: the transport is
// never even called again, matching send_line_with's
// `if(state && state->quiesced) return false;` early return.
static void
test_backpressure_soak_bounded_runs_survive_and_quiesce_beyond_bound(void) {
	enum { RECORDS = 400 };
	static struct bounded_run_wire wire;
	memset(&wire, 0, sizeof(wire));
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	static char sent[RECORDS][64];
	static unsigned delivered_idx[RECORDS];
	unsigned delivered = 0;
	struct { unsigned start, len; } schedule[] = { {50, 3}, {150, 3}, {250, 6} };
	enum { N_RUNS = sizeof(schedule) / sizeof(schedule[0]) };
	unsigned sched_idx = 0, run_pos = 0;
	bool in_run = false;
	unsigned quiesced_at = 0; /* record index st.quiesced first flipped true; 0 = never */
	unsigned calls_at_quiesce = 0;
	for(unsigned i = 0; i < RECORDS; i++) {
		if(!in_run && sched_idx < N_RUNS && i == schedule[sched_idx].start) {
			in_run = true;
			run_pos = 0;
		}
		wire.force_fail = in_run;
		const char* kind = (i % 3u) == 0u ? "heartbeat"
			: ((i % 3u) == 1u ? "settle" : "carve_tenant");
		int n = snprintf(sent[i], sizeof(sent[i]), "{\"event\":\"%s\",\"seq\":%u}",
			kind, i);
		assert(n > 0 && (size_t)n < sizeof(sent[i]));
		bool close_socket = false;
		bool ok = hw_telemetry_test_send_line_with_state(sent[i], bounded_run_send,
			&wire, &st, &close_socket);
		assert(!close_socket); /* transient never closes the socket */
		if(ok)
			delivered_idx[delivered++] = i;
		else if(!in_run)
			assert(st.quiesced); /* a "healthy" record only fails once quiesced */
		if(in_run) {
			run_pos++;
			if(st.quiesced && !quiesced_at) {
				quiesced_at = i;
				calls_at_quiesce = wire.calls;
			}
			if(run_pos >= schedule[sched_idx].len) {
				if(schedule[sched_idx].len < 4)
					assert(!st.quiesced); /* survived a sub-bound run intact */
				in_run = false;
				sched_idx++;
			}
		}
	}
	assert(st.quiesced); /* the length-6 run (>= the 4-strike bound) DID trip it */
	assert(quiesced_at == 253); /* exactly the 4th consecutive failure: 250+3 */
	/* Once quiesced, the transport is NEVER called again -- not for the
	 * remaining 2 scripted failures of that run, not for any healthy record
	 * that followed it. */
	assert(wire.calls == calls_at_quiesce);
	assert(delivered < RECORDS); /* every record after quiescing was dropped */
	/* Every record delivered before quiescing lands on the wire complete and
	 * in order -- the same framing invariant as the soak above. */
	unsigned matched = 0;
	for(char* p = wire.bytes; p < wire.bytes + wire.used;) {
		char* nl = memchr(p, '\n', (size_t)(wire.bytes + wire.used - p));
		size_t len = nl ? (size_t)(nl - p) : (size_t)(wire.bytes + wire.used - p);
		if(len == 0) { p += 1; continue; }
		if(len > sizeof "{\"event\":\"tel_cut\",\"n\":"
		   && !memcmp(p, "{\"event\":\"tel_cut\",\"n\":",
					  sizeof "{\"event\":\"tel_cut\",\"n\":" - 1)
		   && p[len - 1] == '}' && nl) {
			/* TELCUT r2: one complete tel_cut marker naming the counted
			 * cut before the next delivered record -- never a record.
			 * r3: one marker per cut, so n strictly increases. */
			static unsigned long last_cut_n;
			unsigned long cut_n = strtoul(p + sizeof "{\"event\":\"tel_cut\",\"n\":" - 1, NULL, 10);
			assert(cut_n > last_cut_n);
			last_cut_n = cut_n;
			p = nl + 1;
			continue;
		}
		assert(matched < delivered);
		const char* expect = sent[delivered_idx[matched]];
		assert(len == strlen(expect) && !memcmp(p, expect, len));
		matched++;
		if(!nl) break;
		p = nl + 1;
	}
	assert(matched == delivered);
	printf("PASS bounded-run soak: two runs of 3 consecutive transient "
		"failures survived intact; a run of 6 quiesced exactly on its 4th "
		"consecutive failure (record %u), transport never called again "
		"afterward (%u of %u records delivered)\n",
		quiesced_at, delivered, (unsigned)RECORDS);
}

// Brief deliverable (1/4c): a full/contended admission FIFO refusing an
// observer record is a DROPPED SAMPLE, not a socket error. It used to be
// summed into tel_fail, and tel_last_errno synthesized -105/ENOBUFS whenever
// the drop counter was non-zero -- which is why the 2026-09-07 hardware run
// reported "tel_fail 69, errno -105" for what this test shows is a benign
// queue refusal with no transport involved at all.
static void test_observer_drops_are_not_transport_failures(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "drops", .profile = "split_anchor_6m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	uint32_t before = hw_telemetry_observer_drop_count();
	const char* attrib = "{\"event\":\"carve_attrib\",\"point\":0}";
	/* Three low-priority records fill the observer allowance; the fourth is
	 * refused so the reserved heartbeat slot survives. */
	for(unsigned i = 0; i < 3; i++)
		assert(hw_telemetry_emit_observer(attrib));
	assert(!hw_telemetry_emit_observer(attrib));
	assert(hw_telemetry_observer_drop_count() == before + 1);
	/* The drop is NOT a send failure and carries no errno. */
	assert(hw_telemetry_tel_fail_count() == 0);
	assert(hw_telemetry_tel_last_errno() == 0);
	struct async_wire_capture capture = {0};
	assert(hw_telemetry_test_async_sender_drain(async_wire_send, &capture) == 3);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS counters: a refused observer record increments the drop counter "
		 "only -- tel_fail stays 0 and tel_last_errno is never a synthesized -ENOBUFS");
}

static void test_send_fail_classify_eagain_drops_line_keeps_socket(void) {
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket = true; // poison: classify must clear this to false
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(st.fail_count == 1);
	assert(st.last_errno == -EAGAIN);
	assert(st.consec_fail == 1);
	assert(!st.quiesced);
	assert(!close_socket); // the line is dropped, but the socket is KEPT
}

static void test_send_fail_classify_ewouldblock_is_also_transient(void) {
	// Same transient bucket as -EAGAIN (net_socket.c already treats the two
	// identically as IOS backpressure signals; see hw_telemetry_send_fail_
	// classify's doc comment).
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket = true;
	hw_telemetry_send_fail_classify(&st, -EWOULDBLOCK, &close_socket);
	assert(st.consec_fail == 1);
	assert(!st.quiesced);
	assert(!close_socket);
}

static void test_send_fail_classify_four_consecutive_eagain_quiesces(void) {
	// 2026-09-07 fix round: HW_TELEMETRY_SEND_FAIL_QUIESCE_STRIKES moved from
	// 3 to 4 so the escalating 2/8/32ms pacing ladder gets to walk fully
	// (see hw_telemetry.c's transient_pace_us doc comment) before the stream
	// gives up -- a documented 42ms bound versus the old ~4ms one.
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket;
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(!st.quiesced && !close_socket);
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(!st.quiesced && !close_socket); // strike 2: still not enough
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(!st.quiesced && !close_socket); // strike 3: still not enough
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(st.fail_count == 4);
	assert(st.consec_fail == 4);
	assert(st.quiesced); // strike 4: NOW quiesce
	// EAGAIN never closes -- not even on the strike that quiesces.
	assert(!close_socket);
}

static void test_send_fail_classify_success_resets_consecutive_streak(void) {
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket;
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(st.consec_fail == 2);
	hw_telemetry_send_fail_state_note_success(&st); // a heartbeat got through
	assert(st.consec_fail == 0);
	// The cumulative/sticky evidence fields are untouched by a success.
	assert(st.fail_count == 2);
	assert(st.last_errno == -EAGAIN);
	assert(!st.quiesced);
	// One more EAGAIN after the reset streak is only strike 1 again, not 3.
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(st.consec_fail == 1);
	assert(!st.quiesced);
	assert(st.fail_count == 3); // fail_count itself never resets
}

static void test_send_fail_classify_hard_errno_closes_and_quiesces_immediately(
	void) {
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket = false;
	hw_telemetry_send_fail_classify(&st, -ECONNRESET, &close_socket);
	assert(st.fail_count == 1);
	assert(st.last_errno == -ECONNRESET);
	assert(st.quiesced); // immediate -- no 3-strike grace for a dead peer
	assert(close_socket); // and the caller MUST net_close() this time
}

static void test_send_fail_classify_hard_errno_after_eagain_streak_still_closes(
	void) {
	// A hard error arriving mid-streak (e.g. the peer resets right after a
	// couple of backpressure blips) must not be softened by the streak: it
	// closes and quiesces on this call regardless of consec_fail's value.
	struct hw_telemetry_send_fail_state st;
	hw_telemetry_send_fail_state_reset(&st);
	bool close_socket;
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	hw_telemetry_send_fail_classify(&st, -EAGAIN, &close_socket);
	assert(st.consec_fail == 2 && !st.quiesced);
	hw_telemetry_send_fail_classify(&st, -EPIPE, &close_socket);
	assert(st.quiesced);
	assert(close_socket);
	assert(st.last_errno == -EPIPE);
	assert(st.fail_count == 3);
}

static void test_send_fail_state_reset_clears_everything(void) {
	struct hw_telemetry_send_fail_state st;
	bool close_socket;
	hw_telemetry_send_fail_state_reset(&st);
	hw_telemetry_send_fail_classify(&st, -ECONNRESET, &close_socket);
	assert(st.quiesced && st.fail_count == 1);
	hw_telemetry_send_fail_state_reset(&st); // a fresh hw_telemetry_init()
	assert(st.fail_count == 0);
	assert(st.last_errno == 0);
	assert(st.consec_fail == 0);
	assert(!st.quiesced);
}

// hw_telemetry_send_fail_classify tolerates a NULL state (defensive, mirrors
// every other hw_telemetry_test_* / hw_telemetry_* NULL-safety convention in
// this file) -- out_close_socket is still written so a careless caller that
// forgot to init st cannot also read an uninitialized close decision.
static void test_send_fail_classify_null_state_is_safe(void) {
	bool close_socket = true;
	hw_telemetry_send_fail_classify(NULL, -EAGAIN, &close_socket);
	assert(!close_socket);
	hw_telemetry_send_fail_state_reset(NULL);
	hw_telemetry_send_fail_state_note_success(NULL);
}

// Field-encoding + LINE_SIZE coverage for the five new heartbeat fields lives
// in test_heartbeat_production_buffer_fits_full_payload (the shared worst-
// case buffer/assert gate every prior telemetry field addition extended) and
// test_heartbeat_reports_mp_install_probe (the zero-value/default encoding);
// both were extended above rather than duplicated here.

static void test_preconnect_empty_flush_is_zero(void) {
	hw_telemetry_test_preconnect_reset();
	struct preconnect_capture cap = {.fail_after_lines = -1};
	unsigned sent = 99;
	assert(hw_telemetry_test_preconnect_flush(preconnect_send_bytes, &cap, &sent));
	assert(sent == 0);
	assert(cap.len == 0);
}

static bool file_exists(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	fclose(f);
	return true;
}

static void write_mailbox_test_file(const char* path, const char* text,
									size_t len) {
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fwrite(text, 1, len, f) == len);
	assert(fclose(f) == 0);
}

static void test_emit_crash_mailbox_sends_saved_reports_once(void) {
	const char* hang_path = "hang_report.txt";
	const char* fbguard_path = "fbguard_report.txt";
	assert(!file_exists(hang_path));
	assert(!file_exists(fbguard_path));

	char text[HW_TELEMETRY_DUMP_TEXT_CHUNK + 9];
	memset(text, 'H', sizeof(text));
	memcpy(text + HW_TELEMETRY_DUMP_TEXT_CHUNK, "\nsecond", 7);
	write_mailbox_test_file(hang_path, text, sizeof(text));

	struct sink_capture cap;
	init_capture_telemetry(&cap);
	hw_telemetry_emit_crash_mailbox();

	assert(cap.count == 2);
	assert(strstr(cap.lines[0], "\"event\":\"crash_mailbox\""));
	assert(strstr(cap.lines[0], "\"cause\":\"hang_report.txt\""));
	assert(strstr(cap.lines[0], "\"dump_id\":1"));
	assert(strstr(cap.lines[0], "\"seq\":0"));
	assert(strstr(cap.lines[0], "\"last\":false"));
	assert(strstr(cap.lines[1], "\"seq\":1"));
	assert(strstr(cap.lines[1], "\"last\":true"));
	for(int i = 0; i < cap.count; i++)
		assert(strlen(cap.lines[i]) < HW_TELEMETRY_DUMP_LINE_SIZE);

	hw_telemetry_emit_crash_mailbox();
	assert(cap.count == 2);
	hw_telemetry_test_set_sink(NULL, NULL);
	assert(!file_exists(hang_path));
}

static void test_emit_crash_mailbox_keeps_report_on_send_failure(void) {
	const char* hang_path = "hang_report.txt";
	assert(!file_exists(hang_path));
	write_mailbox_test_file(hang_path, "keep me", 7);

	struct sink_capture cap;
	init_capture_telemetry(&cap);
	int attempts = 0;
	hw_telemetry_test_set_sink(reject_line, &attempts);
	hw_telemetry_emit_crash_mailbox();
	assert(attempts == 1);
	assert(file_exists(hang_path));

	hw_telemetry_test_set_sink(capture_line, &cap);
	hw_telemetry_emit_crash_mailbox();
	assert(cap.count == 1);
	assert(!file_exists(hang_path));
	hw_telemetry_test_set_sink(NULL, NULL);
}

static void test_emit_crash_mailbox_exact_chunk_multiple_terminates(void) {
	// A mailbox file exactly HW_TELEMETRY_DUMP_TEXT_CHUNK bytes long must still
	// end with a last=true chunk -- the old "last = n < sizeof" test never
	// terminated exact multiples and the collector completes a dump only on
	// last=true.
	const char* hang_path = "hang_report.txt";
	assert(!file_exists(hang_path));
	char text[HW_TELEMETRY_DUMP_TEXT_CHUNK];
	memset(text, 'X', sizeof(text));
	write_mailbox_test_file(hang_path, text, sizeof(text));

	struct sink_capture cap;
	init_capture_telemetry(&cap);
	hw_telemetry_emit_crash_mailbox();

	assert(cap.count == 1);
	assert(strstr(cap.lines[0], "\"seq\":0"));
	assert(strstr(cap.lines[0], "\"last\":true"));
	hw_telemetry_test_set_sink(NULL, NULL);
	assert(!file_exists(hang_path));
}

// task_da3f8a7b: cross-profile guard -- ITERATE every known profile and
// confirm the stuck-detector (autopilot_unstick.h) is armed for
// HW_RUN_PROFILE_MP_LAN_WALK_10M and NO OTHER profile, most importantly
// HW_RUN_PROFILE_FAR_WALK_6M (the other autopilot_walk consumer whose
// established hardware-evidence trajectory must stay byte-identical).
static void test_autopilot_unstick_only_armed_by_mp_lan_walk_profile(void) {
	enum hw_run_profile profiles[] = {
		HW_RUN_PROFILE_HEARTBEAT_SELFTEST,
		HW_RUN_PROFILE_FAR_IDLE_2M,
		HW_RUN_PROFILE_FAR_WALK_6M,
		HW_RUN_PROFILE_PERF_STRESS_5M,
		HW_RUN_PROFILE_WATCHDOG_INJECT,
		HW_RUN_PROFILE_REDSTONE_CLOCK_2M,
		HW_RUN_PROFILE_MENUS_DWELL,
		HW_RUN_PROFILE_SAVE_MIGRATE,
		HW_RUN_PROFILE_MP_CONNECT_SMOKE,
		HW_RUN_PROFILE_MP_LAN_WALK_10M,
		HW_RUN_PROFILE_MP_RECONNECT_SOAK,
	};
	int n = (int)(sizeof(profiles) / sizeof(profiles[0]));
	for(int i = 0; i < n; i++) {
		struct hw_run_config cfg;
		hw_run_apply_profile(&cfg, profiles[i]);
		bool expect_armed = (profiles[i] == HW_RUN_PROFILE_MP_LAN_WALK_10M);
		assert(cfg.autopilot_unstick == expect_armed);
	}
}

// mp_reconnect_soak is the ONLY profile that arms hw_run.mp_reconnect_soak --
// same cross-profile discipline as the unstick-exclusivity guard above, so a
// future profile can never accidentally inherit the reconnect-cycle driver.
static void test_mp_reconnect_soak_only_armed_by_its_own_profile(void) {
	enum hw_run_profile profiles[] = {
		HW_RUN_PROFILE_HEARTBEAT_SELFTEST,
		HW_RUN_PROFILE_FAR_IDLE_2M,
		HW_RUN_PROFILE_FAR_WALK_6M,
		HW_RUN_PROFILE_PERF_STRESS_5M,
		HW_RUN_PROFILE_WATCHDOG_INJECT,
		HW_RUN_PROFILE_REDSTONE_CLOCK_2M,
		HW_RUN_PROFILE_MENUS_DWELL,
		HW_RUN_PROFILE_SAVE_MIGRATE,
		HW_RUN_PROFILE_MP_CONNECT_SMOKE,
		HW_RUN_PROFILE_MP_LAN_WALK_10M,
		HW_RUN_PROFILE_MP_RECONNECT_SOAK,
	};
	int n = (int)(sizeof(profiles) / sizeof(profiles[0]));
	for(int i = 0; i < n; i++) {
		struct hw_run_config cfg;
		hw_run_apply_profile(&cfg, profiles[i]);
		bool expect_armed = (profiles[i] == HW_RUN_PROFILE_MP_RECONNECT_SOAK);
		assert(cfg.mp_reconnect_soak == expect_armed);
	}
}

// --- Pure walker stuck-detector logic (autopilot_unstick.h) ---
// task_da3f8a7b. Root cause: the mp_lan_walk_10m maiden run terrain-pinned
// the walker ~5 blocks from spawn for 570 heartbeats (16 positions inside a
// 2.7x4.7 pocket) -- the forced-forward + curving-yaw walk driver has no
// notion of progress. These tests exercise the detector's pure per-tick
// state machine directly, off the client/game_state/entity dependency
// chain, same as every other pure-header test already in this file.

static void test_autopilot_unstick_disarmed_never_accumulates_state(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, false);
	assert(!st.armed);
	// Feed the EXACT pinned scenario (zero net movement) for well past one
	// window -- a disarmed detector must never fire, and must never even
	// touch has_baseline/window_start_tick/yaw_offset.
	for(int t = 1; t <= 200; t++)
		assert(!autopilot_unstick_tick(&st, t, 10.0F, 10.0F));
	assert(!st.has_baseline);
	assert(st.window_start_tick == 0);
	assert(st.window_start_x == 0.0F);
	assert(st.window_start_z == 0.0F);
	assert(st.yaw_offset == 0.0F);
}

static void test_autopilot_unstick_first_tick_only_seeds_baseline(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, true);
	// The very first armed tick cannot know "displacement since the window
	// started" yet -- it must record the reference point and never fire.
	assert(!autopilot_unstick_tick(&st, 1, 100.0F, 200.0F));
	assert(st.has_baseline);
	assert(st.window_start_tick == 1);
	assert(st.window_start_x == 100.0F);
	assert(st.window_start_z == 200.0F);
	assert(st.yaw_offset == 0.0F);
}

static void test_autopilot_unstick_no_trigger_with_real_progress(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, true);
	assert(!autopilot_unstick_tick(&st, 1, 0.0F, 0.0F)); // seeds baseline

	// A tick well before the 60-tick boundary (elapsed < window): must be a
	// pure no-op regardless of position -- confirms the window is TUMBLING
	// (checked only at the boundary), not a per-tick sliding comparison.
	assert(!autopilot_unstick_tick(&st, 30, 999.0F, 999.0F));
	assert(st.window_start_tick == 1);
	assert(st.window_start_x == 0.0F);

	// Boundary (elapsed == 60) with 2.0 blocks of real horizontal progress:
	// comfortably over AUTOPILOT_UNSTICK_MIN_DISPLACEMENT -- no fire, and
	// the window resets to the fresh reference point.
	assert(!autopilot_unstick_tick(&st, 61, 2.0F, 0.0F));
	assert(st.window_start_tick == 61);
	assert(st.window_start_x == 2.0F);
	assert(st.window_start_z == 0.0F);
	assert(st.yaw_offset == 0.0F);
}

static void test_autopilot_unstick_triggers_below_threshold(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, true);
	assert(!autopilot_unstick_tick(&st, 100, 5.0F, 5.0F)); // baseline @ tick 100

	// Just under the window boundary: no-op no matter the position.
	assert(!autopilot_unstick_tick(&st, 159, 5.9F, 5.0F));
	assert(st.window_start_tick == 100);

	// Boundary at elapsed == 60 EXACTLY, net displacement 0.3 blocks (< the
	// 1.0 threshold) -- fires the deterministic escape.
	bool fired = autopilot_unstick_tick(&st, 160, 5.3F, 5.0F);
	assert(fired);
	// Exact spec formula: +(pi/2 + (tick % 7) * 0.2) rad, NO random. 160 % 7
	// == 6, so the expected step is pi/2 + 1.2 rad.
	assert(160 % 7 == 6);
	float expect_step = (float)M_PI * 0.5F + 6.0F * 0.2F;
	assert(fabsf(st.yaw_offset - expect_step) < 1e-5F);
	// The window resets to the post-snap position, ready to judge the NEXT
	// 60 ticks fresh.
	assert(st.window_start_tick == 160);
	assert(st.window_start_x == 5.3F);
	assert(st.window_start_z == 5.0F);
}

static void test_autopilot_unstick_repeated_triggers_snap_new_headings(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, true);
	assert(!autopilot_unstick_tick(&st, 0, 0.0F, 0.0F)); // baseline @ tick 0

	// A pinned walker: four consecutive 60-tick windows, each with only a
	// 0.05-block creep (well under the 1.0 threshold) -- exactly the
	// "terrain-pinned in a small pocket" symptom the maiden run hit. EVERY
	// window must fire its OWN deterministic step (60 % 7 == 4, so
	// consecutive firing ticks land on different points of the 7-tick
	// cycle), and yaw_offset must accumulate them in order -- proving
	// "repeated triggers keep snapping to new headings" rather than
	// re-applying one fixed turn.
	float total = 0.0F;
	int fire_tick[4];
	for(int w = 1; w <= 4; w++) {
		int t = w * 60;
		bool fired = autopilot_unstick_tick(&st, t, 0.05F * (float)w, 0.0F);
		assert(fired);
		float step = (float)M_PI * 0.5F + (float)(t % 7) * 0.2F;
		total += step;
		fire_tick[w - 1] = t % 7;
		assert(fabsf(st.yaw_offset - total) < 1e-4F);
	}
	// The four firing ticks (60,120,180,240) land on DISTINCT points of the
	// tick%7 cycle (4,1,5,2) -- confirms consecutive snaps are genuinely
	// different headings, not a repeat of the same turn.
	for(int a = 0; a < 4; a++)
		for(int b = a + 1; b < 4; b++)
			assert(fire_tick[a] != fire_tick[b]);
}

static void test_autopilot_unstick_no_offset_when_never_stuck(void) {
	struct autopilot_unstick_state st;
	autopilot_unstick_reset(&st, true);
	assert(!autopilot_unstick_tick(&st, 0, 0.0F, 0.0F));
	// Five windows of genuine 3-block-per-window forward progress: never
	// stuck, so yaw_offset must stay untouched (0.0F) the entire time --
	// the detector must be silent whenever the walker is actually making
	// progress, not just whenever it happens not to fire once.
	for(int w = 1; w <= 5; w++) {
		int t = w * 60;
		assert(!autopilot_unstick_tick(&st, t, (float)w * 3.0F, 0.0F));
	}
	assert(st.yaw_offset == 0.0F);
	assert(st.window_start_tick == 300);
}

// task_c75a3ed4-keepup (2026-09-04): cross-profile guard mirroring
// test_autopilot_unstick_only_armed_by_mp_lan_walk_profile above -- confirms
// cfg.autopilot_keepup is armed for HW_RUN_PROFILE_KEEPUP_WALK_6M and NO
// OTHER profile, most importantly HW_RUN_PROFILE_FAR_WALK_6M (whose
// established autopilot_walk trajectory must stay untouched by this new
// field's existence).
static void test_autopilot_keepup_only_armed_by_keepup_profile(void) {
	enum hw_run_profile profiles[] = {
		HW_RUN_PROFILE_HEARTBEAT_SELFTEST,
		HW_RUN_PROFILE_FAR_IDLE_2M,
		HW_RUN_PROFILE_FAR_WALK_6M,
		HW_RUN_PROFILE_PERF_STRESS_5M,
		HW_RUN_PROFILE_WATCHDOG_INJECT,
		HW_RUN_PROFILE_REDSTONE_CLOCK_2M,
		HW_RUN_PROFILE_MENUS_DWELL,
		HW_RUN_PROFILE_MENUS_DWELL_CREATIVE,
		HW_RUN_PROFILE_SAVE_MIGRATE,
		HW_RUN_PROFILE_MP_CONNECT_SMOKE,
		HW_RUN_PROFILE_MP_LAN_WALK_10M,
		HW_RUN_PROFILE_MP_RECONNECT_SOAK,
		HW_RUN_PROFILE_KEEPUP_WALK_6M,
	};
	int n = (int)(sizeof(profiles) / sizeof(profiles[0]));
	for(int i = 0; i < n; i++) {
		struct hw_run_config cfg;
		hw_run_apply_profile(&cfg, profiles[i]);
		bool expect_armed = (profiles[i] == HW_RUN_PROFILE_KEEPUP_WALK_6M);
		assert(cfg.autopilot_keepup == expect_armed);
		// far_walk_6m's own driver must never be touched by this profile.
		if(profiles[i] == HW_RUN_PROFILE_FAR_WALK_6M) {
			assert(cfg.autopilot_walk);
			assert(!cfg.autopilot_keepup);
		}
		if(profiles[i] == HW_RUN_PROFILE_KEEPUP_WALK_6M) {
			assert(!cfg.autopilot_walk);
			assert(!cfg.autopilot_unstick);
			assert(cfg.duration_seconds == 360);
			assert(cfg.far_view_distance == 6);
		}
	}
}

// --- Pure keep-up-mode escape LADDER (autopilot_keepup.h) ---
// 2026-09-04, deterministic keep-up profile (PROJECT_MEMORY: far_walk_6m's
// autopilot walk measured 24/67/82 block displacement across three
// otherwise-identical real-Wii runs).
//
// The driver originally carried ONE escape -- a fixed +90 sidestep, repeated
// verbatim forever. A real-Wii keepup_walk_6m run (staged_keepup_walk_6m_
// 20260904_094826: 47 blocks, then ~120 s pinned) and a same-profile PC trace
// on --cw-seed 12345 (frozen at (0.7,70.62,266.7) for 52 s with the +90
// sidestep observably firing) proved a single non-escalating sidestep cannot
// leave a corner under an overhang. It is now a BOUNDED, CYCLIC 4-rung
// ladder: jump-hold -> +90 -> -90 -> 180 reverse -> back to jump-hold.
//
// What these tests pin is that the ladder stays fully deterministic: the rung
// is a pure function of consecutive blocked ticks, each rung's duration and
// heading offset is a compile-time constant, nothing derives from the firing
// tick's absolute value or from any clock/RNG, and real progress drops the
// ladder straight back to rung 0.

static void test_autopilot_keepup_disarmed_never_accumulates_state(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, false);
	assert(!st.armed);
	for(int t = 1; t <= 200; t++)
		assert(!autopilot_keepup_tick(&st, t, 10.0F, 10.0F));
	assert(!st.has_baseline);
	assert(st.window_start_tick == 0);
	assert(st.window_start_x == 0.0F);
	assert(st.window_start_z == 0.0F);
	assert(!st.escaping);
	assert(st.escape_ticks_left == 0);
	assert(st.blocked_ticks == 0);
	assert(!st.in_episode);
	assert(st.stage == 0);
	assert(st.yaw_offset == 0.0F);
	assert(!st.jump_hold);
}

static void test_autopilot_keepup_first_tick_only_seeds_baseline(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	assert(!autopilot_keepup_tick(&st, 1, 100.0F, 200.0F));
	assert(st.has_baseline);
	assert(st.window_start_tick == 1);
	assert(st.window_start_x == 100.0F);
	assert(st.window_start_z == 200.0F);
	assert(!st.escaping);
	assert(st.yaw_offset == 0.0F);
	assert(!st.jump_hold);
}

static void test_autopilot_keepup_no_trigger_with_real_progress(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	assert(!autopilot_keepup_tick(&st, 1, 0.0F, 0.0F)); // seeds baseline

	// Tumbling window, not sliding: a tick before the probe boundary is a
	// pure no-op regardless of position.
	assert(!autopilot_keepup_tick(&st, 10, 999.0F, 999.0F));
	assert(st.window_start_tick == 1);

	// Boundary with 2.0 blocks of real horizontal progress: no fire.
	assert(!autopilot_keepup_tick(&st, 1 + AUTOPILOT_KEEPUP_PROBE_TICKS, 2.0F,
								  0.0F));
	assert(st.window_start_tick == 1 + AUTOPILOT_KEEPUP_PROBE_TICKS);
	assert(st.window_start_x == 2.0F);
	assert(!st.escaping);
	assert(st.blocked_ticks == 0);
	assert(!st.in_episode);
	assert(st.stage == 0);
	assert(st.yaw_offset == 0.0F);
}

// THE SCHEDULE TABLE. Consecutive blocked ticks -> rung -> exact maneuver.
// Everything the escape does is decided by these two pure functions, so this
// single table is the whole behavioral contract: no clock, no RNG, no tick
// parity, no accumulation past rung 4.
static void test_autopilot_keepup_escape_schedule_table(void) {
	static const struct {
		int blocked_ticks;
		int stage;
		int ticks;
		float yaw_offset;
		bool jump_hold;
	} table[] = {
		// Under one probe window: no escape at all.
		{0, 0, 0, 0.0F, false},
		{1, 0, 0, 0.0F, false},
		{AUTOPILOT_KEEPUP_PROBE_TICKS - 1, 0, 0, 0.0F, false},
		// Rung 1 -- jump hold, heading unchanged (20..39 ticks blocked).
		{20, 1, AUTOPILOT_KEEPUP_JUMP_TICKS, 0.0F, true},
		{21, 1, AUTOPILOT_KEEPUP_JUMP_TICKS, 0.0F, true},
		{39, 1, AUTOPILOT_KEEPUP_JUMP_TICKS, 0.0F, true},
		// Rung 2 -- +90 short sidestep, ~4 blocks (40..59).
		{40, 2, AUTOPILOT_KEEPUP_SIDESTEP_A_TICKS,
		 AUTOPILOT_KEEPUP_YAW_PLUS90, true},
		{59, 2, AUTOPILOT_KEEPUP_SIDESTEP_A_TICKS,
		 AUTOPILOT_KEEPUP_YAW_PLUS90, true},
		// Rung 3 -- -90 short sidestep, ~8 blocks (60..79).
		{60, 3, AUTOPILOT_KEEPUP_SIDESTEP_B_TICKS,
		 AUTOPILOT_KEEPUP_YAW_MINUS90, true},
		{79, 3, AUTOPILOT_KEEPUP_SIDESTEP_B_TICKS,
		 AUTOPILOT_KEEPUP_YAW_MINUS90, true},
		// Rung 4 -- 180 reverse for 3.0 s (80..99). The ONLY rung that does
		// not hold jump: hopping while backing off a ledge can land the
		// walker somewhere worse than where it started.
		{80, 4, AUTOPILOT_KEEPUP_REVERSE_TICKS, AUTOPILOT_KEEPUP_YAW_REVERSE,
		 false},
		{99, 4, AUTOPILOT_KEEPUP_REVERSE_TICKS, AUTOPILOT_KEEPUP_YAW_REVERSE,
		 false},
		// Rung 5 -- +90 long detour, ~11 blocks (100..119).
		{100, 5, AUTOPILOT_KEEPUP_DETOUR_A_TICKS,
		 AUTOPILOT_KEEPUP_YAW_PLUS90, true},
		{119, 5, AUTOPILOT_KEEPUP_DETOUR_A_TICKS,
		 AUTOPILOT_KEEPUP_YAW_PLUS90, true},
		// Rung 6 -- -90 longer detour, ~23 blocks (120..139).
		{120, 6, AUTOPILOT_KEEPUP_DETOUR_B_TICKS,
		 AUTOPILOT_KEEPUP_YAW_MINUS90, true},
		{139, 6, AUTOPILOT_KEEPUP_DETOUR_B_TICKS,
		 AUTOPILOT_KEEPUP_YAW_MINUS90, true},
		// Rung 7 -- +90 ridge-follow, ~38 blocks (140..159).
		{140, 7, AUTOPILOT_KEEPUP_RIDGE_A_TICKS, AUTOPILOT_KEEPUP_YAW_PLUS90,
		 true},
		{159, 7, AUTOPILOT_KEEPUP_RIDGE_A_TICKS, AUTOPILOT_KEEPUP_YAW_PLUS90,
		 true},
		// Rung 8 -- -90 ridge-follow, ~76 blocks (160..179).
		{160, 8, AUTOPILOT_KEEPUP_RIDGE_B_TICKS, AUTOPILOT_KEEPUP_YAW_MINUS90,
		 true},
		{179, 8, AUTOPILOT_KEEPUP_RIDGE_B_TICKS, AUTOPILOT_KEEPUP_YAW_MINUS90,
		 true},
		// ...then the ladder CYCLES. It never escalates past rung 8.
		{180, 1, AUTOPILOT_KEEPUP_JUMP_TICKS, 0.0F, true},
		{200, 2, AUTOPILOT_KEEPUP_SIDESTEP_A_TICKS,
		 AUTOPILOT_KEEPUP_YAW_PLUS90, true},
		{320, 8, AUTOPILOT_KEEPUP_RIDGE_B_TICKS, AUTOPILOT_KEEPUP_YAW_MINUS90,
		 true},
		// 2000 blocked ticks == 100 probe windows == 100 s of nothing: still
		// a plain rung of the same 8-cycle ((100-1) % 8 + 1 == 4), never an
		// escalation past rung 8.
		{2000, 4, AUTOPILOT_KEEPUP_REVERSE_TICKS,
		 AUTOPILOT_KEEPUP_YAW_REVERSE, false},
	};
	for(size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		int stage = autopilot_keepup_stage_for_blocked(table[i].blocked_ticks);
		assert(stage == table[i].stage);
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(stage);
		assert(act.ticks == table[i].ticks);
		assert(fabsf(act.yaw_offset - table[i].yaw_offset) < 1e-6F);
		assert(act.jump_hold == table[i].jump_hold);
	}
	// Out-of-range rungs resolve to a no-op maneuver, never to a rung's
	// duration/offset (defensive: the tick loop must never engage one).
	for(int bogus = -3; bogus <= 0; bogus++) {
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(bogus);
		assert(act.ticks == 0 && act.yaw_offset == 0.0F && !act.jump_hold);
	}
	for(int bogus = AUTOPILOT_KEEPUP_STAGE_COUNT + 1;
		bogus <= AUTOPILOT_KEEPUP_STAGE_COUNT + 4; bogus++) {
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(bogus);
		assert(act.ticks == 0 && act.yaw_offset == 0.0F && !act.jump_hold);
	}
}

// A walker pinned at the origin forever must walk the ladder in exactly the
// table's order, with the table's durations, and then cycle -- driven through
// the REAL tick function, not the pure helpers, so the tick loop's blocked
// accounting is pinned too.
static void test_autopilot_keepup_ladder_escalates_then_cycles_while_pinned(
	void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	int tick = 0;
	assert(!autopilot_keepup_tick(&st, tick, 0.0F, 0.0F)); // seeds baseline

	static const int expect_stage[] = {1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8};
	for(size_t r = 0; r < sizeof(expect_stage) / sizeof(expect_stage[0]);
		r++) {
		tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
		bool fired = autopilot_keepup_tick(&st, tick, 0.0F, 0.0F);
		assert(fired);
		assert(st.stage == expect_stage[r]);
		assert(st.blocked_ticks
			   == (int)(r + 1) * AUTOPILOT_KEEPUP_PROBE_TICKS);
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(expect_stage[r]);
		assert(st.escaping);
		assert(st.escape_ticks_left == act.ticks);
		assert(fabsf(st.yaw_offset - act.yaw_offset) < 1e-6F);
		assert(st.jump_hold == act.jump_hold);
		// Drain the fixed-duration maneuver back to completion.
		for(int i = 1; i <= act.ticks; i++) {
			tick++;
			assert(!autopilot_keepup_tick(&st, tick, 0.0F, 0.0F));
			if(i < act.ticks) {
				assert(st.escaping);
				assert(fabsf(st.yaw_offset - act.yaw_offset) < 1e-6F);
				assert(st.jump_hold == act.jump_hold);
			}
		}
		assert(!st.escaping);
		assert(st.yaw_offset == 0.0F);
		assert(!st.jump_hold);
		assert(st.window_start_tick == tick);
	}
}

// THE ROOT-CAUSE REGRESSION. A rung's OWN displacement must not be mistaken
// for an escape. The 180 reverse rung necessarily moves the walker, so a
// ladder that judged "freed" by per-window displacement reset to rung 0 on
// every reverse, walked back into the identical wall, and never reached the
// long detour rungs at all (measured: 52 s pinned on --cw-seed 12345, at the
// same coordinates the real-Wii run froze at). The episode anchor is what
// fixes it, and this drives a walker that retreats exactly as far as the
// reverse rung does and then comes straight back.
static void test_autopilot_keepup_rung_retreat_does_not_clear_episode(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	int tick = 0;
	assert(!autopilot_keepup_tick(&st, tick, 0.0F, 0.0F)); // seeds baseline

	// Every rung's reach must be under the clear radius, or a rung could end
	// its own episode -- the exact defect this test exists for.
	for(int rung = 1; rung <= AUTOPILOT_KEEPUP_STAGE_COUNT; rung++) {
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(rung);
		(void)act;
	}
	assert(AUTOPILOT_KEEPUP_REVERSE_TICKS * 0.19F
		   < AUTOPILOT_KEEPUP_CLEAR_RADIUS); // ~3.8 blocks/s * 0.05 s/tick

	// Rung 1 fires; the walker then "retreats" 6 blocks (what the reverse
	// rung buys) and returns. Under the old per-window rule the retreat
	// window read as progress and reset the ladder; under the anchor rule the
	// episode survives and the ladder keeps climbing.
	tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
	assert(autopilot_keepup_tick(&st, tick, 0.0F, 0.0F));
	assert(st.stage == 1);
	assert(st.in_episode);
	assert(st.anchor_z == 0.0F);

	static const float retreat[] = {-6.0F, 0.0F, -6.0F, 0.0F};
	int expect = 1;
	for(size_t r = 0; r < sizeof(retreat) / sizeof(retreat[0]); r++) {
		struct autopilot_keepup_action act
			= autopilot_keepup_stage_action(st.stage);
		for(int i = 0; i < act.ticks; i++)
			autopilot_keepup_tick(&st, ++tick, 0.0F, retreat[r]);
		tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
		bool fired = autopilot_keepup_tick(&st, tick, 0.0F, retreat[r]);
		assert(fired);
		expect++;
		assert(st.stage == expect);
		assert(st.in_episode);
	}
	// Four windows of thrashing inside the radius reached rung 5 -- the first
	// rung long enough to actually leave an obstacle. The old per-window rule
	// reset to rung 0 on the reverse and never got past rung 4 at all.
	assert(st.stage == 5);
}

// Leaving the anchor by AUTOPILOT_KEEPUP_CLEAR_RADIUS closes the episode and
// drops the ladder all the way back to rung 0 -- so the NEXT stuck spot
// starts from jump-hold again, never mid-ladder.
static void test_autopilot_keepup_clearing_the_anchor_resets_ladder(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	int tick = 0;
	assert(!autopilot_keepup_tick(&st, tick, 0.0F, 0.0F));

	// Climb to rung 3 while pinned at the anchor.
	for(int r = 1; r <= 3; r++) {
		tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
		assert(autopilot_keepup_tick(&st, tick, 0.0F, 0.0F));
		assert(st.stage == r);
		struct autopilot_keepup_action act = autopilot_keepup_stage_action(r);
		for(int i = 0; i < act.ticks; i++)
			autopilot_keepup_tick(&st, ++tick, 0.0F, 0.0F);
	}
	assert(st.blocked_ticks == 3 * AUTOPILOT_KEEPUP_PROBE_TICKS);
	assert(st.in_episode);

	// One window that puts real distance between walker and anchor: freed.
	tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
	float freed = AUTOPILOT_KEEPUP_CLEAR_RADIUS + 1.0F;
	assert(!autopilot_keepup_tick(&st, tick, 0.0F, freed));
	assert(!st.in_episode);
	assert(st.blocked_ticks == 0);
	assert(st.stage == 0);

	// The next stuck episode starts from rung 1 again, not rung 4.
	tick += AUTOPILOT_KEEPUP_PROBE_TICKS;
	assert(autopilot_keepup_tick(&st, tick, 0.0F, freed));
	assert(st.stage == 1);
	assert(st.jump_hold);
	assert(st.yaw_offset == 0.0F);
	assert(st.anchor_z == freed);
}

static void test_autopilot_keepup_no_offset_when_never_stuck(void) {
	struct autopilot_keepup_state st;
	autopilot_keepup_reset(&st, true);
	assert(!autopilot_keepup_tick(&st, 0, 0.0F, 0.0F));
	for(int w = 1; w <= 5; w++) {
		int t = w * AUTOPILOT_KEEPUP_PROBE_TICKS;
		assert(!autopilot_keepup_tick(&st, t, (float)w * 3.0F, 0.0F));
	}
	assert(!st.escaping);
	assert(st.yaw_offset == 0.0F);
	assert(!st.jump_hold);
	assert(st.stage == 0);
	assert(st.window_start_tick == 5 * AUTOPILOT_KEEPUP_PROBE_TICKS);
}

// --- Pure mp_reconnect_soak state machine (mp_reconnect_soak_core.h) ---
// S5.3 hunt plumbing. Exercises the connect/dwell/disconnect/reconnect cycle
// directly, off the client/game_state/network dependency chain, same as the
// autopilot_unstick tests above.

static void test_mp_reconnect_soak_disarmed_never_returns_action(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, false, 6);
	assert(!st.armed);
	for(int i = 0; i < 200; i++)
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_NONE);
	// A disarmed machine must never advance its own phase/cycle bookkeeping.
	assert(st.phase == MRS_PHASE_WAIT_CONNECT);
	assert(st.cycles_completed == 0);
	assert(!st.wedged);
}

static void test_mp_reconnect_soak_wait_connect_then_dwell_then_disconnect(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 6);
	assert(st.cycles_target == 6);

	// Not connected yet: no action, phase stays WAIT_CONNECT.
	for(int i = 0; i < 5; i++)
		assert(mp_reconnect_soak_state_tick(&st, false, false, 1.0f)
			   == MRS_ACTION_NONE);
	assert(st.phase == MRS_PHASE_WAIT_CONNECT);
	assert(!st.wedged);

	// Connected: transitions straight to DWELL with no action (cycle 1's
	// connect already happened via the pre-existing boot-time entry).
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE);
	assert(st.phase == MRS_PHASE_DWELL);
	assert(st.phase_elapsed_s == 0.0f);

	// Dwell for just under the threshold: no action yet.
	for(int i = 0; i < 14; i++)
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_NONE);
	assert(st.phase == MRS_PHASE_DWELL);

	// Crossing MP_RECONNECT_SOAK_DWELL_S (15.0f) fires the disconnect and
	// moves to WAIT_DISCONNECT.
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_DISCONNECT);
	assert(st.phase == MRS_PHASE_WAIT_DISCONNECT);
	assert(st.phase_elapsed_s == 0.0f);
}

static void test_mp_reconnect_soak_dwell_freezes_on_transient_hold(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 6);
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE); // -> DWELL
	assert(st.phase == MRS_PHASE_DWELL);

	// 10s of real dwell progress.
	for(int i = 0; i < 10; i++)
		mp_reconnect_soak_state_tick(&st, true, true, 1.0f);
	float elapsed_before = st.phase_elapsed_s;
	assert(elapsed_before == 10.0f);

	// A transient "connected" drop (remote session still alive) must freeze
	// the dwell clock, not reset or advance it, for many frames.
	for(int i = 0; i < 50; i++) {
		enum mp_reconnect_soak_action a
			= mp_reconnect_soak_state_tick(&st, false, true, 1.0f);
		assert(a == MRS_ACTION_NONE);
		assert(st.phase == MRS_PHASE_DWELL);
		assert(st.phase_elapsed_s == elapsed_before);
	}

	// Recovery: dwell resumes exactly where it left off.
	for(int i = 0; i < 4; i++)
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_NONE);
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_DISCONNECT); // 10 + 4 + 1 = 15.0f
}

static void test_mp_reconnect_soak_dwell_folds_into_wait_disconnect_on_drop(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 6);
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE); // -> DWELL
	for(int i = 0; i < 3; i++)
		mp_reconnect_soak_state_tick(&st, true, true, 1.0f);

	// The remote session itself dies mid-dwell (kick/drop) -- no proactive
	// disconnect is issued (there is nothing left to tear down); the next
	// tick completes the cycle immediately since remote_active is already
	// false, and (with a 6-cycle target) requests a reconnect.
	assert(mp_reconnect_soak_state_tick(&st, false, false, 1.0f)
		   == MRS_ACTION_NONE);
	assert(st.phase == MRS_PHASE_WAIT_DISCONNECT);
	assert(mp_reconnect_soak_state_tick(&st, false, false, 1.0f)
		   == MRS_ACTION_RECONNECT);
	assert(st.cycles_completed == 1);
	assert(st.phase == MRS_PHASE_WAIT_CONNECT);
}

static void test_mp_reconnect_soak_full_two_cycle_run_reaches_done(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 2);

	for(int cycle = 1; cycle <= 2; cycle++) {
		// Connect.
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_NONE);
		assert(st.phase == MRS_PHASE_DWELL);
		// Dwell to threshold.
		for(int i = 0; i < 14; i++)
			mp_reconnect_soak_state_tick(&st, true, true, 1.0f);
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_DISCONNECT);
		assert(st.phase == MRS_PHASE_WAIT_DISCONNECT);
		// Disconnect completes.
		enum mp_reconnect_soak_action a
			= mp_reconnect_soak_state_tick(&st, true, false, 1.0f);
		assert(st.cycles_completed == cycle);
		if(cycle < 2) {
			assert(a == MRS_ACTION_RECONNECT);
			assert(st.phase == MRS_PHASE_WAIT_CONNECT);
			assert(!mp_reconnect_soak_state_done(&st));
		} else {
			assert(a == MRS_ACTION_NONE);
			assert(st.phase == MRS_PHASE_DONE);
			assert(mp_reconnect_soak_state_done(&st));
		}
	}
	assert(!st.wedged);
	// A done state machine is a permanent no-op.
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE);
	assert(st.cycles_completed == 2);
}

static void test_mp_reconnect_soak_wait_connect_timeout_wedges(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 6);
	for(int i = 0; i < 89; i++) {
		assert(mp_reconnect_soak_state_tick(&st, false, false, 1.0f)
			   == MRS_ACTION_NONE);
		assert(!st.wedged);
	}
	assert(mp_reconnect_soak_state_tick(&st, false, false, 1.0f)
		   == MRS_ACTION_NONE); // 90.0f reached -- wedges, no action
	assert(st.wedged);
	assert(st.wedge_pending_report);
	assert(mp_reconnect_soak_state_done(&st));

	// Sticky: further ticks (even with connected=true) are a permanent
	// no-op once wedged -- "no wedge" is a hard requirement, not
	// retryable.
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE);
	assert(st.phase == MRS_PHASE_WAIT_CONNECT);
	assert(st.cycles_completed == 0);
}

static void test_mp_reconnect_soak_wait_disconnect_timeout_wedges(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 6);
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE); // -> DWELL
	for(int i = 0; i < 14; i++)
		mp_reconnect_soak_state_tick(&st, true, true, 1.0f);
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_DISCONNECT); // -> WAIT_DISCONNECT

	for(int i = 0; i < 19; i++) {
		assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
			   == MRS_ACTION_NONE);
		assert(!st.wedged);
	}
	assert(mp_reconnect_soak_state_tick(&st, true, true, 1.0f)
		   == MRS_ACTION_NONE); // 20.0f reached, remote still active -- wedge
	assert(st.wedged);
	assert(st.cycles_completed == 0);
}

static void test_mp_reconnect_soak_reset_defaults_target_when_nonpositive(void) {
	struct mp_reconnect_soak_state st;
	mp_reconnect_soak_state_reset(&st, true, 0);
	assert(st.cycles_target == MP_RECONNECT_SOAK_CYCLES_TARGET);
	mp_reconnect_soak_state_reset(&st, true, -3);
	assert(st.cycles_target == MP_RECONNECT_SOAK_CYCLES_TARGET);
	mp_reconnect_soak_state_reset(&st, true, 3);
	assert(st.cycles_target == 3);
}

#include "../source/platform/frame_wait_timing.h"
static void test_performance_profiles_avoid_periodic_sd_io(void) {
	assert(!hw_run_periodic_sd_trace(NULL));
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	assert(!hw_run_periodic_sd_trace(&cfg));
	cfg.enabled = true;
	const enum hw_run_profile quiet[] = {
		HW_RUN_PROFILE_FAR_IDLE_2M, HW_RUN_PROFILE_FAR_WALK_6M,
		HW_RUN_PROFILE_KEEPUP_WALK_6M, HW_RUN_PROFILE_PERF_STRESS_5M,
		HW_RUN_PROFILE_MP_LAN_WALK_10M,
	};
	for(int p = HW_RUN_PROFILE_FAR_IDLE_2M; p <= HW_RUN_PROFILE_KEEPUP_WALK_6M; p++) {
		bool expected = true;
		for(size_t i = 0; i < sizeof(quiet) / sizeof(*quiet); i++)
			if(p == quiet[i]) expected = false;
		cfg.profile = p;
		assert(hw_run_periodic_sd_trace(&cfg) == expected);
		cfg.enabled = false;
		assert(!hw_run_periodic_sd_trace(&cfg));
		cfg.enabled = true;
	}
	cfg.profile = HW_RUN_PROFILE_SPLIT_DIMS_6M;
	assert(!hw_run_periodic_sd_trace(&cfg));
	puts("PASS: performance profiles omit periodic SD writes; diagnostic profiles retain them");
}
static void test_wait_evidence(void) {
	assert(frame_wait_resume_delay_us(100, 99, 10000) == 0);
	assert(frame_wait_resume_delay_us(100, 100, 10000) == 0);
	assert(frame_wait_resume_delay_us(100, 101, 10000) == 9899);
	assert(frame_wait_resume_delay_us(100, 101, 100) == 0);
	assert(frame_wait_resume_delay_us(0, 1, UINT64_MAX) == UINT32_MAX);
	struct hw_frame_evidence s = {0};
	hw_frame_evidence_note_wait(&s, false, 50000, 50000);
	assert(s.vi_ready_max_us == 0 && s.gpu_poll_late_max_us == 0);
	hw_frame_evidence_note_wait(&s, true, 8000, 8001);
	hw_frame_evidence_note_wait(&s, true, 8001, 8000);
	hw_frame_evidence_note_wait(&s, true, 0, 0);
	assert(s.vi_ready_over_8000 == 1 && s.gpu_poll_late_over_8000 == 1);
	assert(s.vi_ready_max_us == 8001 && s.gpu_poll_late_max_us == 8001);
	hw_frame_evidence_note_trace(&s, false, 0.05F);
	assert(s.sd_trace_max_us == 0);
	hw_frame_evidence_note_trace(&s, true, 0.05F);
	hw_frame_evidence_note_trace(&s, true, 0.0F);
	assert(s.sd_trace_over_30ms == 1 && s.sd_trace_max_us >= 50000);
	hw_frame_evidence_note_trace(&s, true, NAN);
	assert(s.invalid);
	puts("PASS: released-buffer age excluded; scheduling delay retained across heartbeats");
}
static void test_per_frame_evidence(void) {
	struct hw_frame_evidence s = {0};
	hw_frame_evidence_note(&s, false, 2.0F, 0.1F);
	assert(s.frames == 0 && s.max_us == 0);
	hw_frame_evidence_note(&s, true, 1.0F / 60.0F, 0.004F);
	assert(s.frames == 1 && s.max_us == 16667 && s.over_30ms == 0);
	/* No heartbeat reset: a later good frame cannot erase a stall. */
	hw_frame_evidence_note(&s, true, 0.05F, 0.020F);
	hw_frame_evidence_note(&s, true, 1.0F / 60.0F, 0.009F);
	assert(s.frames == 3 && s.max_us >= 50000 && s.over_30ms == 1);
	assert(s.gpu_over_16600 == 1 && s.gpu_over_8000 == 2);
	assert(s.duration_us >= 83334);
	hw_frame_evidence_note(&s, true, NAN, 0);
	assert(s.invalid && s.frames == 3);
	puts("R4 PASS: every-frame evidence excludes loading, retains hitches and rejects invalid timing");
}

/* Maintainer 2026-10-31 option 2: a slow frame inside the 10 s post-load
 * settle is not counted; the same slow frame after it is. */
static void test_frame_settle_window(void) {
	struct hw_frame_settle w = {0};
	struct hw_frame_evidence s = {0};
	const float dt = 1.0F / 60.0F;
	/* Loading screen / transition frames never advance the window. */
	assert(!hw_frame_settle_admit(&w, false, 5.0F) && w.playable_s == 0.0F);
	/* 9.5 s of good gameplay, then one 50 ms frame inside the window. */
	int n = 0;
	while(w.playable_s < HW_FRAME_EVIDENCE_SETTLE_S - 0.5F) {
		assert(!hw_frame_settle_admit(&w, true, dt));
		n++;
	}
	assert(n > 500);
	bool early = hw_frame_settle_admit(&w, true, 0.05F);
	hw_frame_evidence_note(&s, early, 0.05F, 0.02F);
	assert(!early && s.frames == 0 && s.over_30ms == 0 && s.max_us == 0);
	/* Finish the window; the frame that crosses 10 s still belongs to it. */
	bool crossed = false;
	while(w.playable_s < HW_FRAME_EVIDENCE_SETTLE_S)
		crossed = hw_frame_settle_admit(&w, true, dt);
	assert(!crossed);
	/* Now the identical slow frame is graded. */
	bool late = hw_frame_settle_admit(&w, true, 0.05F);
	hw_frame_evidence_note(&s, late, 0.05F, 0.02F);
	assert(late && s.frames == 1 && s.over_30ms == 1 && s.max_us >= 50000);
	/* Once settled a long frame stays admitted (never re-arms the window). */
	assert(hw_frame_settle_admit(&w, true, 3.0F));
	/* Leaving gameplay (menu/world switch) restarts the settle. */
	assert(!hw_frame_settle_admit(&w, false, dt) && w.playable_s == 0.0F);
	assert(!hw_frame_settle_admit(&w, true, dt));
	puts("PASS: release gate skips the 10 s post-load settle, grades every later frame (maintainer 2026-10-31 option 2)");
}

static void test_worst_frame_parts(void) {
	struct hw_frame_evidence s = {0};
	const float a[20] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20};
	const float b[20] = {20,19,18,17,16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1};
	hw_frame_evidence_note_parts(&s, false, .05f, a);
	assert(s.worst_parts_us[0] == 0);
	hw_frame_evidence_note_parts(&s, true, .05f, a);
	hw_frame_evidence_note(&s, true, .05f, .008f);
	hw_frame_evidence_note_parts(&s, true, .04f, b);
	for(int i = 0; i < 20; i++) assert(s.worst_parts_us[i] == (uint32_t)(i+1)*1000);
	hw_frame_evidence_note_parts(&s, true, .06f, b);
	assert(s.worst_parts_us[0] == 20000 && s.worst_parts_us[19] == 1000);
	float invalid[20] = {NAN};
	hw_frame_evidence_note_parts(&s, true, .07f, invalid);
	assert(s.invalid == 1 && s.worst_parts_us[0] == 0);
	puts("PASS: worst admitted frame retains its own component timings");
}

static void test_performance_profile_disables_send_probes(void) {
	struct hw_telemetry_config cfg = {
		.enabled = true, .host = "pull", .port = 39017,
		.run_id = "probe-test", .profile = "keepup_walk_6m",
		.suppress_sd_probes = true
	};
	assert(hw_telemetry_init(&cfg));
	assert(hw_telemetry_active());
	assert(!hw_telemetry_sd_probes_enabled());
	cfg.suppress_sd_probes = false;
	assert(hw_telemetry_init(&cfg));
	assert(hw_telemetry_sd_probes_enabled());
	hw_telemetry_shutdown();
	assert(!hw_telemetry_sd_probes_enabled());
	puts("PASS: performance telemetry stays active without synchronous SD send probes");
}

static void test_split_anchor_wire(void) {
	struct hw_run_config cfg;
	char error[128];
	char* args[] = {"test",			"--cw-anchor-sep", "96",
					"--cw-profile", "split_anchor_6m", "--cw-tel-host",
					"pull",			"--cw-seed",	   "12345"};
	assert(hw_run_parse_args(&cfg, 9, args, error, sizeof(error)));
	assert(cfg.anchor_sep == 96 && cfg.autopilot_keepup
		   && cfg.duration_seconds == 360);
	assert(!hw_run_periodic_sd_trace(&cfg));
	char* bad[] = {"test", "--cw-anchor-sep", "96junk"};
	assert(!hw_run_parse_args(&cfg, 3, bad, error, sizeof(error))
		   && !cfg.enabled);
	struct hw_telemetry_heartbeat hb = {0};
	char old[HW_TELEMETRY_HEARTBEAT_LINE_SIZE],
		extended[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	size_t n = hw_telemetry_format_heartbeat(old, sizeof(old), "test",
											 "split_anchor_6m", &hb);
	hb.anchor.enabled = true;
	hb.anchor.separation = 96;
	hb.anchor.frame_count = HW_ANCHOR_FRAME_CAP;
	for(unsigned j = 0; j < HW_ANCHOR_FRAME_CAP; j++)
		hb.anchor.frame_us[j] = UINT32_MAX;
	size_t m = hw_telemetry_format_heartbeat(extended, sizeof(extended), "test",
											 "split_anchor_6m", &hb);
	assert(m < sizeof(extended) && m > n);
	assert(m < 8192); /* Census uses separate bounded packets. */
	assert(!memcmp(old, extended, n - 1)); /* all pre-existing field bytes */
	assert(strstr(extended, "\"anchor_sep\":96"));
	puts("PASS split-anchor parser, exact old wire prefix and complete frame "
		 "batch");
}

static void test_split_guest_eye_wire(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hb.guest = true; hb.gx = 1.6F; hb.gz = -138.3F;
	hb.storage_enabled = true;
	hw_telemetry_split_guest_eye(63.25F, 9 /* still water */, 19);
	size_t n = hw_telemetry_format_heartbeat(line, sizeof line,
		"test", "split_play_8m", &hb);
	assert(n < sizeof line);
	assert(strstr(line, "\"gy\":63.25"));
	assert(strstr(line, "\"guest_head_block\":9"));
	assert(strstr(line, "\"guest_air\":19"));
	puts("PASS split guest wire: eye y, head block, oxygen");
}

static void test_death_fields_always_present(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char buf[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	for(unsigned enabled = 0; enabled < 2; enabled++) {
		hb.anchor.enabled = enabled;
		hb.anchor.deaths = 0;
		hb.anchor.death_cause = NULL;
		size_t n = hw_telemetry_format_heartbeat(buf, sizeof(buf), "test",
			"split_anchor_6m", &hb);
		assert(n < sizeof(buf) && strlen(buf) == n);
		assert(strstr(buf, "\"deaths\":0,\"death_cause\":\"none\""));
		if(enabled)
			assert(strstr(buf, "\"anchor_death_cause\":\"none\""));
	}
	hb.anchor.deaths = 1;
	hb.anchor.death_cause = "fall";
	hw_telemetry_format_heartbeat(buf, sizeof(buf), "test", "split_anchor_6m", &hb);
	assert(strstr(buf, "\"deaths\":1,\"death_cause\":\"fall\""));
	hb.anchor.death_cause = NULL;
	hw_telemetry_format_heartbeat(buf, sizeof(buf), "test", "split_anchor_6m", &hb);
	assert(strstr(buf, "\"deaths\":1,\"death_cause\":\"unknown\""));
	puts("PASS heartbeat death fields: always present, zero/none before death");
}

static void test_storage_extension_flag_off_byte_identity(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char old[HW_TELEMETRY_HEARTBEAT_LINE_SIZE], expected[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	char expected_flagged[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	char ext[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	/* General telemetry works without CPU/anchor observers; also test coexistence. */
	for(unsigned observers = 0; observers < 2; observers++) {
		hb.storage_enabled = false;
		hb.cpu.enabled = hb.anchor.enabled = observers;
		hb.anchor.frame_count = observers ? HW_ANCHOR_FRAME_CAP : 0;
		for(unsigned i = 0; i < hb.anchor.frame_count; i++) hb.anchor.frame_us[i] = UINT32_MAX;
		size_t n = hw_telemetry_format_heartbeat(old, sizeof(old), "test", "split_anchor_6m", &hb);
		hb.storage_enabled = true;
		hb.item_nbt_exhaustions = UINT32_MAX;
		hb.op = UINT32_MAX;
		hb.oph = UINT32_MAX;
		hb.opc = UINT32_MAX;
		hb.opf = UINT32_MAX;
		hb.oer = UINT32_MAX;
		hb.orc = UINT32_MAX;
		hb.ocy = hb.oex = hb.owu = UINT32_MAX;
		hb.db = UINT32_MAX;
		hb.ds = UINT32_MAX;
		hb.dln = UINT32_MAX;
		hb.dls = UINT32_MAX;
		hb.dlp = UINT32_MAX;
		hb.dlc = 0;
		memcpy(expected, old, n - 1);
		int suffix = snprintf(expected + n - 1, sizeof(expected) - (n - 1),
			",\"item_nbt_exhaustions\":%u,\"op\":%u,\"oph\":%u,\"opc\":%u,\"opf\":%u,\"oer\":%u,\"orc\":%u,\"ocy\":%u,\"oex\":%u,\"owu\":%u,\"db\":%u,\"ds\":%u,\"dln\":%u,\"dls\":%u,\"dlp\":%u}",
			hb.item_nbt_exhaustions, hb.op, hb.oph, hb.opc, hb.opf, hb.oer,
			hb.orc, hb.ocy, hb.oex, hb.owu, hb.db, hb.ds, hb.dln, hb.dls, hb.dlp);
		assert(suffix > 0 && (size_t)suffix < sizeof(expected) - (n - 1));
		size_t expected_n = n - 1 + (size_t)suffix;
		size_t m = hw_telemetry_format_heartbeat(ext, sizeof(ext), "test", "split_anchor_6m", &hb);
		assert(m == expected_n && !memcmp(ext, expected, expected_n + 1));
		assert(!strstr(ext, "\"dlc\":"));
		assert(m < sizeof(ext) && m < 8192);
		assert(strstr(ext, "\"item_nbt_exhaustions\":4294967295"));
		assert(strstr(ext, "\"op\":4294967295"));
		assert(strstr(ext, "\"oph\":4294967295"));
		assert(strstr(ext, "\"opc\":4294967295"));
		assert(strstr(ext, "\"opf\":4294967295"));
		assert(strstr(ext, "\"oer\":4294967295"));
		assert(strstr(ext, "\"orc\":4294967295"));
		assert(strstr(ext, "\"ocy\":4294967295"));
		assert(strstr(ext, "\"oex\":4294967295"));
		assert(strstr(ext, "\"owu\":4294967295"));
		assert(strstr(ext, "\"db\":4294967295"));
		assert(strstr(ext, "\"ds\":4294967295"));
		assert(strstr(ext, "\"dln\":4294967295"));
		assert(strstr(ext, "\"dls\":4294967295"));
		assert(strstr(ext, "\"dlp\":4294967295"));
		memcpy(expected_flagged, expected, expected_n - 1);
		int flagged_suffix = snprintf(expected_flagged + expected_n - 1,
			sizeof(expected_flagged) - (expected_n - 1), ",\"dlc\":1}");
		assert(flagged_suffix > 0 &&
			(size_t)flagged_suffix < sizeof(expected_flagged) - (expected_n - 1));
		size_t expected_flagged_n = expected_n - 1 + (size_t)flagged_suffix;
		hb.dlc = 1;
		size_t flagged_n = hw_telemetry_format_heartbeat(ext, sizeof(ext), "test", "split_anchor_6m", &hb);
		assert(flagged_n == expected_flagged_n &&
			!memcmp(ext, expected_flagged, expected_flagged_n + 1));
		printf("PASS storage extension: flag-off exact pre-extension identity; +%u maximum bytes; combined line %u bytes\n",
			(unsigned)(flagged_n - n), (unsigned)flagged_n);
	}
}

static void test_tps_profile_windows(void) {
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	/* Every named profile, including the default; no split-only arming. */
	for(int profile = HW_RUN_PROFILE_FAR_IDLE_2M; profile <= HW_RUN_PROFILE_SPLIT_ANCHOR_6M; profile++) {
		hw_run_apply_profile(&cfg, profile);
		cfg.tps_cpu = true;
		struct hw_run_tps_window window = {0};
		assert(!hw_run_tps_measuring(&window, &cfg, false, false, false, 100));
		assert(!hw_run_tps_measuring(&window, &cfg, true, false, false, 200));
		assert(!hw_run_tps_measuring(&window, &cfg, true, false, false, 5199));
		if(profile == HW_RUN_PROFILE_SPLIT_ANCHOR_6M) {
			assert(!hw_run_tps_measuring(&window, &cfg, true, false, false, 99999));
			assert(hw_run_tps_measuring(&window, &cfg, true, true, false, 100000));
		} else {
			assert(hw_run_tps_measuring(&window, &cfg, true, false, false, 5200));
			assert(hw_run_tps_measuring(&window, &cfg, false, false, false, 6000));
		}
		assert(!hw_run_tps_measuring(&window, &cfg, true, true, true, 100001));
		cfg.tps_cpu = false;
		assert(!hw_run_tps_measuring(&window, &cfg, true, true, false, 100002));
	}
	puts("PASS TPS all-profile load + 5000ms settle, continuous window, split readiness unchanged");
}

// push-0921/C1c HIGH-1. main.c emits the run's ONE `tps_window` observer
// record on a RISING EDGE it reads out of the window struct itself --
// `bool tps_was_measuring = tps_window.measuring;` (main.c:2862) against this
// frame's answer (main.c:2875-2881). So the struct's `measuring` field is not
// bookkeeping: it IS last frame's answer, and any branch that returns true
// without recording it makes every measuring frame look like the first one.
// Every call in the tests below goes through this wrapper, which pins that
// invariant on every branch for every profile.
static bool tps_measuring_checked(struct hw_run_tps_window* window,
	const struct hw_run_config* cfg, bool world_loaded, bool anchor_measuring,
	bool done, uint64_t now_ms) {
	bool measuring = hw_run_tps_measuring(window, cfg, world_loaded,
										  anchor_measuring, done, now_ms);
	assert(window->measuring == measuring);
	return measuring;
}

// The same gate replayed over a whole run at the console's ~30 fps, counting
// how many records main.c would emit. `lost_from_ms`/`lost_until_ms` take the
// readiness latch away again for a stretch (pass 0/0 for none).
struct tps_edge_probe {
	unsigned emits, measuring_frames;
};

static struct tps_edge_probe tps_window_emits(const struct hw_run_config* cfg,
	uint32_t ready_ms, uint32_t lost_from_ms, uint32_t lost_until_ms) {
	struct hw_run_tps_window window = {0};
	struct tps_edge_probe out = {0, 0};
	const uint32_t loaded_ms = 5000, step_ms = 33;
	uint32_t horizon = (uint32_t)cfg->duration_seconds * 1000u + ready_ms;
	for(uint32_t ms = 0; ms <= horizon; ms += step_ms) {
		bool ready = ms >= ready_ms
			&& !(ms >= lost_from_ms && ms < lost_until_ms);
		uint32_t anchor_ms = ready ? ms - ready_ms : 0;
		bool done = hw_run_tps_window_end(cfg, (float)ms / 1000.0F, ready,
										  anchor_ms);
		bool was_measuring = window.measuring; // main.c:2862
		bool measuring = hw_run_tps_measuring(&window, cfg, ms >= loaded_ms,
											  ready, done, ms);
		// main.c:2875-2881, the emit gate verbatim (split_anchor_6m is
		// excluded there on purpose).
		if(measuring && !was_measuring
		   && cfg->profile != HW_RUN_PROFILE_SPLIT_ANCHOR_6M)
			out.emits++;
		if(measuring)
			out.measuring_frames++;
	}
	return out;
}

// One record per window, for every profile that emits one at all. The record
// goes into a telemetry ring with three observer-usable slots that a real
// console drains at ~2 records/s (source/platform/hw_tel_ring.h), so a
// per-frame producer pushes every other observer record -- including
// `anchor_frames` -- out of it, and a dropped anchor_frames packet is a hard
// collector FAIL ("missing per-frame samples"). main.c already throttles the
// carve census to one record per frame for exactly this reason.
static void test_tps_window_record_emitted_once(void) {
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	unsigned failures = 0;
	for(int profile = HW_RUN_PROFILE_FAR_IDLE_2M;
		profile <= HW_RUN_PROFILE_SPLIT_PORTAL_QUIT_4M; profile++) {
		hw_run_apply_profile(&cfg, (enum hw_run_profile)profile);
		cfg.tps_cpu = true;
		struct tps_edge_probe probe = tps_window_emits(&cfg, 25000, 0, 0);
		// split_anchor_6m is the one profile main.c never emits the record
		// for; every other profile announces its window exactly once.
		unsigned want = cfg.profile == HW_RUN_PROFILE_SPLIT_ANCHOR_6M ? 0u : 1u;
		assert(probe.measuring_frames > 0);
		if(probe.emits != want) {
			fprintf(stderr, "FAIL %s: %u tps_window records emitted over %u "
				"measuring frames; expected %u\n",
				hw_run_profile_name((enum hw_run_profile)profile),
				probe.emits, probe.measuring_frames, want);
			failures++;
		}
	}
	// Readiness lost and regained mid-window: TWO records is the right answer,
	// not one. The record announces a window OPENING, and a window that really
	// closed and reopened is not the single continuous interval the analyzer
	// grades -- tools/analyze_tps_walk.py requires exactly one record before
	// it will call a run single_anchor, so the second record correctly
	// withdraws that claim instead of hiding the gap. Production cannot
	// produce it: hw_anchor_evidence_begin (hw_telemetry.c) is the only writer
	// of the anchor's measuring latch and only ever writes true.
	hw_run_apply_profile(&cfg, HW_RUN_PROFILE_SPLIT_PLAY_8M);
	cfg.tps_cpu = true;
	struct tps_edge_probe regained = tps_window_emits(&cfg, 25000, 100000,
													  105000);
	if(regained.emits != 2) {
		fprintf(stderr, "FAIL split_play_8m readiness lost+regained: %u "
			"tps_window records; expected 2 (one per genuine opening)\n",
			regained.emits);
		failures++;
	}
	assert(!failures);
	puts("PASS one tps_window record per window for every profile that emits "
		 "it (split_anchor_6m: none, by design), and a second one only when "
		 "readiness was really lost and regained");
}

// push-0921/C1 deliverable 2: WHICH window each profile's TPS observer runs
// on, pinned by name for every registered profile so no profile can change
// branch unnoticed. ANCHOR profiles gate the window on the two-anchor
// installed-readiness latch (hw_run_tps_measuring returns anchor_measuring),
// so loading never consumes measured time; every other profile gates on
// world_loaded + HW_RUN_TPS_SETTLE_MS. The ANCHOR set is exactly the set of
// profiles main.c arms the anchor observer for (main.c's s_anchor.enabled:
// anchor_sep > 0, split_anchor_6m, split_play_2m, split_play_8m,
// split_actions_6m) -- a profile with no readiness latch would measure
// nothing at all on that branch. split_play_8m and split_actions_6m were
// MISSING from it (KANBAN S1-d), so the two certifying guest-body profiles
// measured their TPS from five seconds after world load -- through the
// remaining loading and the guest Join handshake -- instead of from installed
// readiness like split_anchor_6m. The collector's own table already called
// them anchor-gated (tools/wii_telemetry_server.py's tps_settle_ms is None
// for every split profile; tests/test_analyze_tps_walk.py pins it and says
// "must stay in step with hw_run_tps_measuring"); this is the device side
// catching up.
static void test_tps_window_profile_table(void) {
	static const struct {
		enum hw_run_profile profile;
		bool anchor;
	} table[] = {
		{HW_RUN_PROFILE_FAR_IDLE_2M, false},
		{HW_RUN_PROFILE_HEARTBEAT_SELFTEST, false},
		{HW_RUN_PROFILE_FAR_WALK_6M, false},
		{HW_RUN_PROFILE_PERF_STRESS_5M, false},
		{HW_RUN_PROFILE_WATCHDOG_INJECT, false},
		{HW_RUN_PROFILE_REDSTONE_CLOCK_2M, false},
		{HW_RUN_PROFILE_MENUS_DWELL, false},
		{HW_RUN_PROFILE_SAVE_MIGRATE, false},
		{HW_RUN_PROFILE_MP_CONNECT_SMOKE, false},
		{HW_RUN_PROFILE_MP_LAN_WALK_10M, false},
		{HW_RUN_PROFILE_MP_RECONNECT_SOAK, false},
		{HW_RUN_PROFILE_MENUS_DWELL_CREATIVE, false},
		{HW_RUN_PROFILE_KEEPUP_WALK_6M, false},
		{HW_RUN_PROFILE_SPLIT_ANCHOR_6M, true},
		{HW_RUN_PROFILE_SPLIT_PLAY_2M, true},
		{HW_RUN_PROFILE_SPLIT_PLAY_8M, true},
		{HW_RUN_PROFILE_SPLIT_ACTIONS_6M, true},
		// split_recovery_6m keeps the settle window on purpose: main.c arms
		// NO anchor observer for it (its heartbeats carry no anchor_* fields
		// at all), so the readiness latch it would gate on can never rise.
		// It is not a throughput profile -- it proves state machines.
		{HW_RUN_PROFILE_SPLIT_RECOVERY_6M, false},
		{HW_RUN_PROFILE_MP_CHAT_LOGIN_3M, false},
		{HW_RUN_PROFILE_MP_CHAT_CHORD_1M, false},
		// mp_play_10m (push-0921/B4c): no anchor observer is armed for it
		// either (main.c's s_anchor.enabled set is unchanged by that card),
		// so it keeps the world_loaded + settle branch like the other MP
		// profiles. It is not a throughput profile -- it proves a play /
		// rejoin / state-verify state machine.
		{HW_RUN_PROFILE_MP_PLAY_10M, false},
		{HW_RUN_PROFILE_MP_PAUSE_MENU_3M, false},
		{HW_RUN_PROFILE_SPLIT_PORTAL_QUIT_4M, false},
		{HW_RUN_PROFILE_SPLIT_DIMS_6M, true},
	};
	// Every profile in the enum is present, once, in declaration order.
	assert(sizeof table / sizeof *table
		   == (size_t)HW_RUN_PROFILE_SPLIT_DIMS_6M + 1);
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	for(size_t i = 0; i < sizeof table / sizeof *table; i++) {
		assert(table[i].profile == (enum hw_run_profile)i);
		hw_run_apply_profile(&cfg, table[i].profile);
		cfg.tps_cpu = true;
		struct hw_run_tps_window window = {0};
		if(table[i].anchor) {
			// A loaded world and any amount of settle time never open it...
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 100));
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 5200));
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 99999));
			// ...only the readiness latch does, and the window follows THAT
			// (a later menu/reload with world_loaded false keeps measuring).
			assert(tps_measuring_checked(&window, &cfg, true, true, false, 100000));
			assert(tps_measuring_checked(&window, &cfg, false, true, false, 100001));
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 100002));
		} else {
			assert(!tps_measuring_checked(&window, &cfg, false, false, false, 100));
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 200));
			assert(!tps_measuring_checked(&window, &cfg, true, false, false, 5199));
			assert(tps_measuring_checked(&window, &cfg, true, false, false, 5200));
			// One continuous interval, including later menu/reconnect work.
			assert(tps_measuring_checked(&window, &cfg, false, false, false, 6000));
			// And the readiness latch is NOT this branch's signal: without
			// the settle it stays shut.
			struct hw_run_tps_window fresh = {0};
			assert(!tps_measuring_checked(&fresh, &cfg, false, true, false, 100));
		}
		// Completion and a disarmed observer close it for every profile alike.
		assert(!tps_measuring_checked(&window, &cfg, true, true, true, 100003));
		cfg.tps_cpu = false;
		assert(!tps_measuring_checked(&window, &cfg, true, true, false, 100004));
	}
	puts("PASS TPS window branch pinned per profile: the four anchor-observer "
		 "profiles (split_anchor_6m, split_play_2m, split_play_8m, "
		 "split_actions_6m) measure from installed readiness; every other "
		 "profile keeps the world_loaded + 5000 ms settle");
}

// push-0921/C1b: WHICH clock ends each profile's TPS window, driven as a whole
// run at 1 Hz with installed readiness landing 25 s in -- the case that
// exposes the defect. A window that OPENS on the readiness epoch and CLOSES on
// the run clock loses exactly the loading/readiness time: split_play_8m sealed
// at run 358 s with only 333 s measured of the 360 s window it is graded on.
// The close clock must be the open clock.
static void test_tps_window_close_clock(void) {
	enum close_rule {
		CLOSE_RUN,    // run clock reaches duration - HW_RUN_TPS_SEAL_MARGIN
		CLOSE_ANCHOR, // readiness clock reaches the same margin
		CLOSE_NEVER,  // no clock ends it; completion seals it in main.c
	};
	static const struct {
		enum hw_run_profile profile;
		enum close_rule rule;
	} table[] = {
		{HW_RUN_PROFILE_FAR_IDLE_2M, CLOSE_RUN},
		{HW_RUN_PROFILE_HEARTBEAT_SELFTEST, CLOSE_RUN},
		{HW_RUN_PROFILE_FAR_WALK_6M, CLOSE_RUN},
		{HW_RUN_PROFILE_PERF_STRESS_5M, CLOSE_RUN},
		{HW_RUN_PROFILE_WATCHDOG_INJECT, CLOSE_RUN},
		{HW_RUN_PROFILE_REDSTONE_CLOCK_2M, CLOSE_RUN},
		{HW_RUN_PROFILE_MENUS_DWELL, CLOSE_RUN},
		{HW_RUN_PROFILE_SAVE_MIGRATE, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_CONNECT_SMOKE, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_LAN_WALK_10M, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_RECONNECT_SOAK, CLOSE_RUN},
		{HW_RUN_PROFILE_MENUS_DWELL_CREATIVE, CLOSE_RUN},
		{HW_RUN_PROFILE_KEEPUP_WALK_6M, CLOSE_RUN},
		// Unchanged: the completion block seals this one (see the helper).
		{HW_RUN_PROFILE_SPLIT_ANCHOR_6M, CLOSE_NEVER},
		// The 120 s smoke counts its readiness budget INSIDE its duration by
		// design (Astra ruling 2026-09-10) -- its completion is on the run
		// clock, so its window closes there too.
		{HW_RUN_PROFILE_SPLIT_PLAY_2M, CLOSE_RUN},
		{HW_RUN_PROFILE_SPLIT_PLAY_8M, CLOSE_ANCHOR},
		{HW_RUN_PROFILE_SPLIT_ACTIONS_6M, CLOSE_ANCHOR},
		// No anchor observer is armed for it, so it opens (and closes) on the
		// settle/run clock like the non-split profiles.
		{HW_RUN_PROFILE_SPLIT_RECOVERY_6M, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_CHAT_LOGIN_3M, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_CHAT_CHORD_1M, CLOSE_RUN},
		// Driver-owned completion like the two above, and no anchor
		// observer, so the run clock is what seals its window too.
		{HW_RUN_PROFILE_MP_PLAY_10M, CLOSE_RUN},
		{HW_RUN_PROFILE_MP_PAUSE_MENU_3M, CLOSE_RUN},
		{HW_RUN_PROFILE_SPLIT_PORTAL_QUIT_4M, CLOSE_RUN},
	};
	assert(sizeof table / sizeof *table
		   == (size_t)HW_RUN_PROFILE_SPLIT_PORTAL_QUIT_4M + 1);
	const uint32_t loaded_ms = 5000;  // world_loaded 5 s in
	const uint32_t ready_ms = 25000;  // installed readiness 25 s in
	const uint32_t margin_ms = HW_RUN_TPS_SEAL_MARGIN_SECONDS * 1000u;
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	unsigned failures = 0;
	for(size_t i = 0; i < sizeof table / sizeof *table; i++) {
		assert(table[i].profile == (enum hw_run_profile)i);
		hw_run_apply_profile(&cfg, table[i].profile);
		cfg.tps_cpu = true;
		assert((uint32_t)cfg.duration_seconds * 1000u > margin_ms + ready_ms);
		struct hw_run_tps_window window = {0};
		uint32_t opened = UINT32_MAX, closed = UINT32_MAX;
		uint32_t measured_ms = (uint32_t)cfg.duration_seconds * 1000u - margin_ms;
		uint32_t horizon = ready_ms + measured_ms + 10000u;
		for(uint32_t run_ms = 0; run_ms <= horizon; run_ms += 1000) {
			bool ready = run_ms >= ready_ms;
			uint32_t anchor_ms = ready ? run_ms - ready_ms : 0;
			bool done = hw_run_tps_window_end(&cfg, (float)run_ms / 1000.0F,
											  ready, anchor_ms);
			bool measuring = tps_measuring_checked(&window, &cfg,
				run_ms >= loaded_ms, ready, done, run_ms);
			if(measuring && opened == UINT32_MAX)
				opened = run_ms;
			if(!measuring && opened != UINT32_MAX && closed == UINT32_MAX)
				closed = run_ms;
		}
		uint32_t want = table[i].rule == CLOSE_RUN ? measured_ms :
			table[i].rule == CLOSE_ANCHOR ? ready_ms + measured_ms : UINT32_MAX;
		if(opened == UINT32_MAX || closed != want) {
			fprintf(stderr, "FAIL %s: window opened=%u closed=%u (expected "
				"close at %u); measured %u ms of the %u ms window\n",
				hw_run_profile_name(table[i].profile), opened, closed, want,
				closed == UINT32_MAX ? 0 : closed - opened, measured_ms);
			failures++;
		}
		// Whatever the clock rule, the measured span of a readiness-epoch
		// profile is the FULL window -- that is the point of this card.
		if(table[i].rule == CLOSE_ANCHOR && closed != UINT32_MAX
		   && closed - opened != measured_ms)
			failures++;
	}
	assert(!failures);
	puts("PASS TPS window close clock pinned per profile with readiness at "
		 "+25 s: split_play_8m/split_actions_6m seal on the readiness clock "
		 "with the full window measured; split_anchor_6m still seals only at "
		 "completion; every other profile keeps the run clock");
}

static void test_g9_pacing_wire(void) {
	struct hw_telemetry_heartbeat hb = {0};
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	hw_telemetry_format_heartbeat(line, sizeof line, "r", "perf_stress_5m", &hb);
	assert(!strstr(line, "\"g9p\""));
	hb.g9p_present = true;
	for(unsigned i = 0; i < 22; i++) hb.g9p[i] = UINT32_MAX;
	size_t n = hw_telemetry_format_heartbeat(line, sizeof line, "r", "perf_stress_5m", &hb);
	assert(n < sizeof line && strlen(line) == n && line[n-1] == '}');
	assert(strstr(line, "\"g9p_v\":1,\"g9p\":[4294967295,4294967295"));
	puts("PASS G9 pacing heartbeat: dormant bytes, versioned full-width counters");
}

static void test_heartbeat_fps_window(bool print_wire) {
	struct hw_telemetry_fps_window window = {0};
	const struct {
		uint32_t counter;
		uint64_t now_us;
		uint32_t frames;
		uint64_t elapsed_us;
	} samples[] = {
		{100, 1000000, 0, 0},            /* first sample is unmeasured */
		{160, 2000000, 60, 1000000},
		{170, 2000000, 0, 0},           /* no duration; retain baseline */
		{220, 3000000, 60, 1000000},
		{280, 4100000, 60, 1100000},     /* includes a 100 ms SD stall */
		{460, 7100000, 180, 3000000},    /* skipped heartbeat attempts */
		{5, 8100000, 0, 0},             /* counter reset, not wrap */
		{65, 9100000, 60, 1000000},
		{70, 9000000, 0, 0},            /* monotonic clock reset */
		{130, 10000000, 60, 1000000},
		{130, 11000000, 0, 1000000},    /* a genuine zero-FPS window */
	};
	struct hw_telemetry_heartbeat hb = {.fps_window_present = true};
	char line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	char legacy[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	for(size_t i = 0; i < sizeof samples / sizeof *samples; i++) {
		struct hw_telemetry_fps_sample s = hw_telemetry_sample_fps(
			&window, samples[i].counter, samples[i].now_us);
		assert(s.frames == samples[i].frames && s.elapsed_us == samples[i].elapsed_us);
		float expected = s.elapsed_us ? (float)((double)s.frames * 1e6 / s.elapsed_us) : 0;
		assert(isfinite(s.fps) && fabsf(s.fps - expected) < 0.0001F);
		hb.tick = (uint32_t)i;
		hb.frame_counter = samples[i].counter;
		hb.fps = s.fps;
		/* Existing tail/max/stall evidence travels beside the new FPS. */
		hb.frame_evidence.frames = 60;
		hb.frame_evidence.max_us = 116667;
		hb.frame_evidence.sd_trace_max_us = 100000;
		hb.frame_evidence.sd_trace_over_30ms = 1;
		size_t n = hw_telemetry_format_heartbeat(line, sizeof line,
			"fps-window", "heartbeat_selftest", &hb);
		assert(n < sizeof line && strlen(line) == n);
		assert(strstr(line, "\"wf\":") && !strstr(line, "\"fps\":"));
		hb.fps_window_present = false;
		size_t old_n = hw_telemetry_format_heartbeat(legacy, sizeof legacy,
			"fps-window", "heartbeat_selftest", &hb);
		hb.fps_window_present = true;
		/* Only the key changes. Max/tails, SD evidence and all other bytes
		 * are identical, including when the sampler returns zero. */
		char* key = strstr(legacy, "\"fps\":");
		assert(key && old_n == n + 1);
		memmove(key + 3, key + 4, strlen(key + 4) + 1);
		memcpy(key + 1, "wf", 2);
		assert(!strcmp(line, legacy));
		if(print_wire) puts(line);
	}
	window = (struct hw_telemetry_fps_window){0};
	struct hw_telemetry_fps_sample s = hw_telemetry_sample_fps(&window, UINT32_MAX - 29u, 1000000);
	assert(s.elapsed_us == 0);
	s = hw_telemetry_sample_fps(&window, 30, 2000000);
	assert(s.frames == 60 && s.elapsed_us == 1000000 && s.fps == 60.0F);
	/* Reset the sampler to begin a new run, even if its count increased. */
	window = (struct hw_telemetry_fps_window){0};
	s = hw_telemetry_sample_fps(&window, 1000, 3000000);
	assert(s.elapsed_us == 0 && s.fps == 0);
	if(!print_wire) puts("PASS: heartbeat FPS first/zero/wrap/reset/stall/dropped-window samples");
}

static void test_mem1_churn_event(void) {
	struct hw_telemetry_config diag_cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "c15", .profile = "far_walk_6m"};
	assert(hw_telemetry_init(&diag_cfg));
	hw_telemetry_test_async_sender_begin();
	static struct async_wire_capture diag_wire;
	const char* diag_rows[] = {"{\"event\":\"memdiag_pool\",\"v\":1}",
		"{\"event\":\"carve_extents\",\"v\":1}", "{\"event\":\"mem1_churn\",\"v\":2,\"up_ms\":1}"};
	for(unsigned i = 0; i < 3; i++) {
		memset(&diag_wire, 0, sizeof diag_wire);
		assert(hw_telemetry_emit_observer("{\"event\":\"graded\"}"));
		uint32_t before = hw_telemetry_test_async_sender_drops();
		assert(!hw_telemetry_emit_observer(diag_rows[i]));
		assert(hw_telemetry_test_async_sender_drops() == before);
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &diag_wire) == 1);
		memset(&diag_wire, 0, sizeof diag_wire);
		assert(hw_telemetry_emit_observer(diag_rows[i]));
		assert(hw_telemetry_test_async_sender_drain(async_wire_send, &diag_wire) == 1);
		assert(strstr(diag_wire.bytes, "\"run_id\":\"c15\"") && strstr(diag_wire.bytes, "\"diag_skips\":") && !strstr(diag_wire.bytes, "\"boost_skips\":"));
	}
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	struct memdiag_carve extent;
	memset(&extent, 255, sizeof extent);
	extent.valid = true; extent.trigger = 0;
	char bounded[MEMDIAG_LINE_SIZE];
	size_t length = hw_telemetry_format_carve_extents(bounded, sizeof bounded, &extent);
	assert(length < sizeof bounded && length == strlen(bounded));
	/* <=63-byte run ID with every byte escaped as six JSON bytes, plus
	 * run_id and all three cumulative diagnostic counter suffixes. */
	assert(length + 480u < 2303u);
	assert(strstr(bounded, "\"trigger\":\"reserve_fail\""));
	printf("C15 saturated carve_extents: %zu bytes\n", length);
	printf("C15 carve_extents example: %s\n", bounded);
	/* C44: saturated owner fields stay bounded (255 ids -> null, 12 named
	 * live tenants + one live_rest aggregate). */
	assert(strstr(bounded, ",\"owners\":[[null,null],") && strstr(bounded, "\"req_tenant\":null")
		&& strstr(bounded, "\"live_rest\":[21,"));
	{
		struct memdiag_carve c;
		memset(&c, 0, sizeof c);
		c.valid = c.tenants_valid = true; c.extent_count = 2;
		c.extents[0] = (struct memdiag_extent){64, 4096, 1, 32, 1, 128};
		c.extents[1] = (struct memdiag_extent){8192, 512, 0, 0, 1, 64};
		c.owner[0][0] = CARVE_LIST; c.owner[0][1] = MEMDIAG_SLOT_UNTAGGED;
		c.owner[1][0] = MEMDIAG_SLOTS; c.owner[1][1] = MEMDIAG_SLOT_POOL_COLUMN;
		c.req_tenant = CARVE_LIST; c.map_live = 3; c.map_peak = 9;
		c.live[CARVE_LIST].count = 2; c.live[CARVE_LIST].bytes = 70000;
		c.live[MEMDIAG_SLOT_UNTAGGED].count = 1; c.live[MEMDIAG_SLOT_UNTAGGED].bytes = 100;
		char g[MEMDIAG_LINE_SIZE];
		hw_telemetry_format_carve_extents(g, sizeof g, &c);
		assert(strstr(g, "\"extents\":[[64,4096,1,32,1,128],[8192,512,0,0,1,64]],"
			"\"owners\":[[\"list\",\"untagged\"],[null,\"pool_column\"]],"
			"\"req_tenant\":\"list\",\"omap\":[3,9,0],"
			"\"live\":{\"list\":[2,70000],\"untagged\":[1,100]}}"));
		c.req_tenant = MEMDIAG_SLOTS; c.tenants_valid = false;
		hw_telemetry_format_carve_extents(g, sizeof g, &c);
		assert(strstr(g, "\"extents\":[[64,4096,1,32,1,128],[8192,512,0,0,1,64]]}")
			&& !strstr(g, "owners") && !strstr(g, "live"));
		puts("PASS C44 carve_extents owner fields: golden, pre-C44 prefix byte-identical without tenants");
	}
	assert(hw_telemetry_format_carve_extents(NULL, 0, &extent) == length);
	assert(hw_telemetry_format_carve_extents(bounded, length, &extent) == length);
	assert(strlen(bounded) == length - 1);
	extent.valid = false; extent.trigger = 1;
	hw_telemetry_format_carve_extents(bounded, sizeof bounded, &extent);
	assert(strstr(bounded, "\"extents\":[]") && strstr(bounded, "low_water"));
	struct hw_memdiag_pool pool;
	memset(&pool, 255, sizeof pool);
	length = hw_telemetry_format_memdiag_pool(bounded, sizeof bounded, &pool);
	assert(length < 1024 && length == strlen(bounded));
	assert(length + 480u < 2303u);
	printf("C15 saturated memdiag_pool: %zu bytes\n", length);
	printf("C15 memdiag_pool example: %s\n", bounded);
	assert(hw_telemetry_format_memdiag_pool(NULL, 0, &pool) == length);
	assert(hw_telemetry_format_memdiag_pool(bounded, length, &pool) == length);
	assert(strlen(bounded) == length - 1);
	memset(&pool, 0, sizeof pool);
	pool.slabs = 2; pool.occupancy[0] = 32; pool.occupancy[1] = 1;
	hw_telemetry_format_memdiag_pool(bounded, sizeof bounded, &pool);
	assert(strstr(bounded, "\"occupancy\":[32,1]"));
	ptime_t cost_start = time_get();
	for(unsigned i = 0; i < 10000; i++)
		hw_telemetry_format_memdiag_pool(bounded, sizeof bounded, &pool);
	printf("C15 host memdiag_pool formatter mean_us=%.3f (10000 emissions)\n",
		(double)time_diff_us(cost_start, time_get()) / 10000.0);
	extent.valid = true;
	cost_start = time_get();
	for(unsigned i = 0; i < 10000; i++)
		hw_telemetry_format_carve_extents(bounded, sizeof bounded, &extent);
	printf("C15 host carve_extents formatter mean_us=%.3f (10000 emissions)\n",
		(double)time_diff_us(cost_start, time_get()) / 10000.0);
	struct mem1_churn rows[MEM1_CHURN_SITES];
	uint32_t holes[5], hole_bytes[5];
	memset(holes, 255, sizeof holes);
	memset(hole_bytes, 255, sizeof hole_bytes);
	uint32_t nbt_parse[2] = {UINT32_MAX, UINT32_MAX};
	memset(rows, 255, sizeof rows);
	char line[900];
	size_t n = hw_telemetry_format_mem1_churn_v2(line, sizeof line, UINT64_MAX, UINT32_MAX, rows, nbt_parse, UINT32_MAX, true, holes, hole_bytes);
	assert(n < sizeof line && n == strlen(line));
	printf("FRAG2 saturated mem1_churn v2: %zu bytes (<900)\n", n);
	cost_start = time_get();
	for(unsigned i = 0; i < 10000; i++)
		hw_telemetry_format_mem1_churn_v2(line, sizeof line, UINT64_MAX, UINT32_MAX,
			rows, nbt_parse, UINT32_MAX, true, holes, hole_bytes);
	printf("C15 host mem1_churn formatter mean_us=%.3f (10000 emissions)\n",
		(double)time_diff_us(cost_start, time_get()) / 10000.0);
	assert(strstr(line, "\"nbt_parse\":[4294967295,4294967295]"));
	assert(strstr(line, "\"chunk\":[4294967295,4294967295,4294967295]"));
	assert(strstr(line, "\"mesh\":[4294967295,4294967295,4294967295]"));
	assert(strstr(line, "\"prior_emit_us_max\":4294967295"));
	assert(hw_telemetry_format_mem1_churn_v2(NULL, 0, UINT64_MAX, UINT32_MAX, rows, nbt_parse, UINT32_MAX, true, holes, hole_bytes) == n);
	assert(hw_telemetry_format_mem1_churn_v2(line, n, UINT64_MAX, UINT32_MAX, rows, nbt_parse, UINT32_MAX, true, holes, hole_bytes) == n);
	assert(line[n - 1] == 0);
	memset(rows, 0, sizeof rows);
	assert(hw_telemetry_format_mem1_churn_v2(line, sizeof line, 0, 0, rows, nbt_parse, UINT32_MAX, true, holes, hole_bytes) < sizeof line);
	assert(strstr(line, "\"record\":[0,0,0]"));
    assert(strstr(line, "\"nbt_tree_frees\":4294967295"));
    assert(strstr(line, "\"zlib\":[0,0,0]"));
    assert(strstr(line, "\"mem2_libc\":[0,0,0]"));
    assert(strstr(line, "\"region_file\":[0,0,0]"));
    assert(strstr(line, "\"holes\":[4294967295,4294967295,4294967295,4294967295,4294967295]"));
    hw_telemetry_format_mem1_churn_v2(line, sizeof line, 0, 0, rows, nbt_parse, 0, false, holes, hole_bytes);
    assert(strstr(line, "\"heap_valid\":0") && !strstr(line, "\"holes\":"));
    memset(holes, 0, sizeof holes); memset(hole_bytes, 0, sizeof hole_bytes);
    const uint32_t extents[] = {16,64,65,256,257,4096,4097,65536,65537};
    for(unsigned i = 0; i < sizeof extents / sizeof extents[0]; i++)
        hw_heap_histogram_add(holes, hole_bytes, extents[i]);
    const uint32_t counts[] = {2,2,2,2,1}, sums[] = {80,321,4353,69633,65537};
    assert(!memcmp(holes, counts, sizeof counts));
    assert(!memcmp(hole_bytes, sums, sizeof sums));
}

#include "cNBT/buffer.h"
static bool test_save_rsv_read_fails(struct nbt_save_reserve_stats* out) {
	*out = (struct nbt_save_reserve_stats){0};
	return false;
}
static bool test_save_rsv_read_ok(struct nbt_save_reserve_stats* out) {
	*out = (struct nbt_save_reserve_stats){.size = 786432, .scope_peak = 458752 + 1,
		.fallbacks = 2, .leaks = 0};
	return true;
}
static void test_heap_probe_event(void) {
	test_mem1_churn_event();
	struct hw_heap_probe p = {.up_ms=UINT64_MAX, .valid=true,
		.heap_arena_kb=UINT32_MAX, .uord_kb=UINT32_MAX, .ford_kb=UINT32_MAX,
		.keep_kb=UINT32_MAX, .arena1_kb=UINT32_MAX, .arena2_lo=UINT32_MAX,
		.heap_largest_kb=UINT32_MAX, .probe_us=UINT32_MAX, .mem2_refusals=UINT32_MAX,
		.save_rsv_kb=UINT32_MAX, .save_rsv_peak_kb=UINT32_MAX,
		.save_rsv_fb=UINT32_MAX, .save_rsv_leak=UINT32_MAX, .save_rsv_valid=true};
	char line[2048];
	/* All IDs use the worst JSON escaping expansion. */
	char id[64]; memset(id, 1, 63); id[63] = 0;
	size_t n = hw_telemetry_format_heap_probe(line, sizeof line, id, id, id, &p);
	assert(n < sizeof line && n == strlen(line) && line[n-1] == '}');
	assert(strstr(line, "\"event\":\"heap_probe\"") && strstr(line, "\"probe_us\":4294967295"));
	assert(strstr(line, "\"mem2_refusals\":4294967295"));
	/* SAVE-ON-CARVE-EMPTY: the reserve fields ride last; nothing before moved. */
	assert(strstr(line, "\"mem2_refusals\":4294967295,\"save_rsv_kb\":4294967295,"
		"\"save_rsv_peak_kb\":4294967295,\"save_rsv_fb\":4294967295,"
		"\"save_rsv_leak\":4294967295}"));
	assert(hw_telemetry_format_heap_probe(line, n, id, id, id, &p) == n);
	assert(strlen(line) == n-1);
	/* SAVE-ON-CARVE-EMPTY r3: a failed reserve read omits the four reserve
	 * fields -- the row never carries a value that was not read -- and every
	 * field before them stays byte-identical. */
	{
		char valid_row[2048], failed_row[2048];
		size_t nv = hw_telemetry_format_heap_probe(valid_row, sizeof valid_row,
			id, id, id, &p);
		struct hw_heap_probe q = p;
		hw_telemetry_heap_probe_save_rsv(&q, test_save_rsv_read_fails);
		assert(!q.save_rsv_valid);
		size_t nf = hw_telemetry_format_heap_probe(failed_row, sizeof failed_row,
			id, id, id, &q);
		assert(nf == strlen(failed_row) && !strstr(failed_row, "save_rsv"));
		const char* cut = strstr(valid_row, ",\"save_rsv_kb\"");
		assert(cut && nf == (size_t)(cut - valid_row) + 1
			   && !memcmp(failed_row, valid_row, nf - 1)
			   && failed_row[nf - 1] == '}');
		(void)nv;
		hw_telemetry_heap_probe_save_rsv(&q, test_save_rsv_read_ok);
		assert(q.save_rsv_valid && q.save_rsv_kb == 768 && q.save_rsv_peak_kb == 449
			   && q.save_rsv_fb == 2 && q.save_rsv_leak == 0);
		nf = hw_telemetry_format_heap_probe(failed_row, sizeof failed_row,
			id, id, id, &q);
		assert(strstr(failed_row, ",\"save_rsv_kb\":768,\"save_rsv_peak_kb\":449,"
			"\"save_rsv_fb\":2,\"save_rsv_leak\":0}"));
		/* End to end with the PRODUCTION reader (cNBT buffer.c) and a held
		 * publication counter (a publication that never ends). */
		assert(nbt_save_reserve_area_take(786432));
		hw_telemetry_heap_probe_save_rsv(&q, nbt_save_reserve_stats);
		assert(q.save_rsv_valid && q.save_rsv_kb == 768);
		hw_telemetry_format_heap_probe(valid_row, sizeof valid_row, id, id, id, &q);
		assert(strstr(valid_row, ",\"save_rsv_kb\":768,\"save_rsv_peak_kb\":0,"
			"\"save_rsv_fb\":0,\"save_rsv_leak\":0}"));
		nbt_save_reserve_test_hold_publication(true);
		hw_telemetry_heap_probe_save_rsv(&q, nbt_save_reserve_stats);
		assert(!q.save_rsv_valid);
		nf = hw_telemetry_format_heap_probe(failed_row, sizeof failed_row,
			id, id, id, &q);
		assert(!strstr(failed_row, "save_rsv") && failed_row[nf - 1] == '}'
			   && !memcmp(failed_row, valid_row, nf - 1)
			   && "a failed read omits the reserve fields, never prints zeros");
		nbt_save_reserve_test_hold_publication(false);
		hw_telemetry_heap_probe_save_rsv(&q, nbt_save_reserve_stats);
		assert(q.save_rsv_valid && q.save_rsv_kb == 768);
		nbt_save_reserve_area_release();
	}
	assert(hw_telemetry_test_heap_probe_due(0, true));
	for(uint64_t now = 1; now < 60000; now++)
		assert(!hw_telemetry_test_heap_probe_due(now, false));
	assert(hw_telemetry_test_heap_probe_due(60000, false));
	assert(!hw_telemetry_test_heap_probe_due(60001, false));
	assert(hw_telemetry_test_heap_probe_due(120000, false));
	n = hw_telemetry_format_mem2_census(line, sizeof line, id, id, id, UINT64_MAX, UINT32_MAX);
	assert(n < sizeof line && n == strlen(line) && line[n-1] == '}');
	assert(strstr(line, "\"event\":\"mem2_census\"") && strstr(line, "\"mem2_refusals\":4294967295"));
	assert(strstr(line, "\"up_ms\":18446744073709551615"));
    hw_telemetry_mem2_refusal_class("buffer_reserve");
    hw_telemetry_mem2_refusal_class("codec_alloc");
    hw_telemetry_mem2_refusal_class("stack_client_grow");
    hw_telemetry_mem2_refusal_class("new_site");
    hw_telemetry_mem2_refusal();
    n = hw_telemetry_format_mem2_census(line, sizeof line, id, id, id, 1, 5);
    assert(n < sizeof line && n == strlen(line));
    assert(strstr(line, "\"buffer_reserve\":1"));
    assert(strstr(line, "\"codec_alloc\":1"));
    assert(strstr(line, "\"stack_client_grow\":1"));
    assert(strstr(line, "\"other\":2"));
    char tiny[32];
    assert(hw_telemetry_format_mem2_census(tiny, sizeof tiny, id, id, id, 1, 5) >= sizeof tiny);
}

/* MAPFILL S0: the once-per-second "chunk_cost" event. Pins the bucket
 * edges, the p99 rule, the exact wire bytes for a synthetic snapshot, and
 * that the recorder is pure bookkeeping: a note changes only its own
 * counters, and the frame hook feeds the "frame" stage. The heartbeat pin
 * (13993 bytes, below) proves the heartbeat wire is untouched. */
static void test_chunk_cost_event(void) {
	/* S0 r2: nothing is allocated until the recorder is enabled; notes and
	 * snapshots before that are no-ops / zeros, never a crash. */
	struct hw_chunk_cost zero;
	hw_chunk_cost_note(HW_CC_TERRAIN, 0, 5);
	hw_chunk_cost_note_pops(0, 1);
	hw_chunk_cost_snapshot(&zero);
	for(size_t i = 0; i < sizeof zero / sizeof(uint32_t); i++)
		assert(((const uint32_t*)&zero)[i] == 0);
	hw_chunk_cost_reset(); /* enables: one lazy allocation, then zero */
	assert(hw_chunk_cost_alloc_refusals() == 0);
	hw_chunk_cost_snapshot(&zero);
	for(size_t i = 0; i < sizeof zero / sizeof(uint32_t); i++)
		assert(((const uint32_t*)&zero)[i] == 0);
	/* bucket edges: inclusive upper bounds */
	assert(hw_chunk_cost_bucket(0) == 0 && hw_chunk_cost_bucket(500) == 0);
	assert(hw_chunk_cost_bucket(501) == 1 && hw_chunk_cost_bucket(1000) == 1);
	assert(hw_chunk_cost_bucket(16667) == 5 && hw_chunk_cost_bucket(16668) == 6);
	assert(hw_chunk_cost_bucket(33400) == 6 && hw_chunk_cost_bucket(33401) == 7);
	assert(hw_chunk_cost_bucket(100000) == 8 && hw_chunk_cost_bucket(100001) == 9);
	assert(hw_chunk_cost_bucket(500000) == 10 && hw_chunk_cost_bucket(500001) == 11);
	assert(hw_chunk_cost_bucket(UINT32_MAX) == 11);
	assert(hw_chunk_cost_bucket_upper_us(6) == 33400 && hw_chunk_cost_bucket_upper_us(11) == UINT32_MAX);
	/* a note touches exactly one stage/dim: count, sum, max, one bucket */
	hw_chunk_cost_note(HW_CC_TERRAIN, 0, 40000);
	struct hw_chunk_cost one;
	hw_chunk_cost_snapshot(&one);
	for(unsigned st = 0; st < HW_CC_STAGES; st++)
		for(unsigned d = 0; d < HW_CC_DIMS; d++) {
			const struct hw_chunk_cost_hist* h = &one.stage[st][d];
			if(st == HW_CC_TERRAIN && d == 0) {
				assert(h->count == 1 && h->sum_us == 40000 && h->max_us == 40000);
				for(unsigned b = 0; b < HW_CC_BUCKETS; b++)
					assert(h->bucket[b] == (b == 7 ? 1u : 0u));
			} else
				assert(h->count == 0 && h->sum_us == 0 && h->max_us == 0);
		}
	for(unsigned d = 0; d < HW_CC_DIMS; d++)
		for(unsigned p = 0; p <= HW_CC_POPS_MAX; p++)
			assert(one.pops_per_call[d][p] == 0);
	/* out-of-range dim/pops clamp; out-of-range stage is dropped */
	hw_chunk_cost_note(HW_CC_STAGES, 0, 1);
	hw_chunk_cost_note_pops(7, 9);
	hw_chunk_cost_snapshot(&one);
	assert(one.pops_per_call[HW_CC_DIMS - 1][HW_CC_POPS_MAX] == 1);
	assert(one.stage[HW_CC_TERRAIN][0].count == 1);
	/* p99: 100 samples at 1 ms and one at 250 ms -> the 99th of 101 is 1 ms;
	 * 99 at 1 ms + 2 at 250 ms -> 200000 bucket upper; all in the open bucket -> max */
	hw_chunk_cost_reset();
	for(unsigned i = 0; i < 100; i++) hw_chunk_cost_note(HW_CC_POPULATE, 1, 900);
	hw_chunk_cost_note(HW_CC_POPULATE, 1, 250000);
	hw_chunk_cost_snapshot(&one);
	assert(hw_chunk_cost_p99_us(&one.stage[HW_CC_POPULATE][1]) == 1000);
	hw_chunk_cost_note(HW_CC_POPULATE, 1, 250000);
	hw_chunk_cost_snapshot(&one);
	assert(one.stage[HW_CC_POPULATE][1].count == 102);
	assert(hw_chunk_cost_p99_us(&one.stage[HW_CC_POPULATE][1]) == 500000);
	hw_chunk_cost_reset();
	hw_chunk_cost_note(HW_CC_SAVE, 0, 700000);
	hw_chunk_cost_note(HW_CC_SAVE, 0, 900000);
	hw_chunk_cost_snapshot(&one);
	assert(hw_chunk_cost_p99_us(&one.stage[HW_CC_SAVE][0]) == 900000);
	assert(hw_chunk_cost_p99_us(&zero.stage[HW_CC_SAVE][0]) == 0);
	/* the frame hook records admitted frames only, ceil to us */
	hw_chunk_cost_reset();
	struct hw_frame_evidence fe = {0};
	hw_frame_evidence_note(&fe, false, 0.5f, 0.0f);
	hw_frame_evidence_note(&fe, true, 0.0166f, 0.001f);
	hw_frame_evidence_note(&fe, true, 0.120f, 0.001f);
	hw_chunk_cost_snapshot(&one);
	assert(one.stage[HW_CC_FRAME][0].count == 2 && fe.frames == 2);
	assert(one.stage[HW_CC_FRAME][0].max_us == fe.max_us && fe.max_us == 120000);
	assert(one.stage[HW_CC_FRAME][0].bucket[5] == 1 && one.stage[HW_CC_FRAME][0].bucket[9] == 1);
	/* exact wire bytes: empty stages are omitted, pops always present */
	hw_chunk_cost_reset();
	hw_chunk_cost_note(HW_CC_UPDATE, 0, 12000);
	hw_chunk_cost_note(HW_CC_UPDATE, 0, 700);
	hw_chunk_cost_note(HW_CC_LOAD_DISK, 1, 123456);
	hw_chunk_cost_note_pops(0, 4);
	hw_chunk_cost_note_pops(1, 0);
	hw_chunk_cost_snapshot(&one);
	char line[8192]; /* the emitter's own buffer size */
	size_t n = hw_telemetry_format_chunk_cost(line, sizeof line, "r\"id", "far_walk_6m",
		"b1", 987654321ull, &one);
	static const char expect[] =
		"{\"event\":\"chunk_cost\",\"v\":1,\"run_id\":\"r\\\"id\",\"profile\":\"far_walk_6m\","
		"\"build_id\":\"b1\",\"up_ms\":987654321,"
		"\"bucket_upper_us\":[500,1000,2000,4000,8000,16667,33400,50000,100000,200000,500000,4294967295],"
		"\"stages\":["
		"{\"n\":\"update_ow\",\"c\":2,\"max_us\":12000,\"p99_us\":16667,\"sum_us\":12700,\"h\":[0,1,0,0,0,1,0,0,0,0,0,0]},"
		"{\"n\":\"load_disk_nether\",\"c\":1,\"max_us\":123456,\"p99_us\":200000,\"sum_us\":123456,\"h\":[0,0,0,0,0,0,0,0,0,1,0,0]}"
		"],\"pops_per_call\":{\"ow\":[0,0,0,0,1],\"nether\":[1,0,0,0,0]},"
		"\"mapgen\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}"; /* MAPFILL S2 words (26) + HELD-MAP (3), zero here */
	assert(n == strlen(expect) && n == strlen(line) && !strcmp(line, expect));
	/* worst-case length: every stage/dim full of UINT32_MAX, 63-byte escaped ids */
	struct hw_chunk_cost full;
	memset(&full, 0xff, sizeof full);
	char id[64]; memset(id, 1, 63); id[63] = 0;
	n = hw_telemetry_format_chunk_cost(line, sizeof line, id, id, id, UINT64_MAX, &full);
	fprintf(stderr, "chunk_cost saturated line: %zu bytes\n", n);
	assert(n < sizeof line && n == strlen(line) && line[n - 1] == '}');
	assert(hw_telemetry_format_chunk_cost(line, n, id, id, id, UINT64_MAX, &full) == n
		&& strlen(line) == n - 1);
	hw_chunk_cost_reset();
	puts("PASS: chunk_cost event (buckets, p99, frame hook, exact wire, worst-case length)");
}

static void* update_foreign_writer(void* unused) {
	(void)unused;
	hw_update_cost_note(HW_UC_SAVE, 0, 0, UINT32_MAX);
	unsigned p = hw_update_span_enter_at(HW_US_IO_WAIT, 300);
	hw_update_span_leave_at(p, 400);
	hw_update_provider_enter();
	hw_update_provider_leave(0, 0, UINT32_MAX);
	return NULL;
}

/* Real recorder -> main pump -> transport sink. Selection must not advance on
 * a refused send, nor re-send an already delivered immutable window. */
static void worst_window(uint32_t* at, uint32_t elapsed, unsigned span, unsigned reason) {
	hw_update_begin_at(*at, 0, 7, 50000);
	hw_update_reason(reason);
	(void)hw_update_span_enter_at(span, *at);
	hw_update_end_at(*at + elapsed, 0, 8);
	if(elapsed < 1000000u) {
		hw_update_begin_at(*at + 1000000u, 0, 7, 50000);
		hw_update_end_at(*at + 1000001u, 0, 8);
	}
	*at += elapsed < 2000000u ? 2000000u : elapsed + 1u;
}
struct worst_capture { unsigned count; char lines[16][8192]; };
static bool worst_capture_line(const char* line, void* user) {
	struct worst_capture* cap = user;
	assert(cap->count < 16 && strlen(line) < sizeof cap->lines[0]);
	strcpy(cap->lines[cap->count++], line);
	return true;
}
static void test_update_worst_selection(void) {
	struct worst_capture cap = {0};
	struct hw_telemetry_config cfg = {.enabled=true, .run_id="save",
		.profile="heartbeat_selftest", .host="pull", .port=39017, .pull=true};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_sink(worst_capture_line, &cap);
	hw_update_reset();
	uint32_t at = 100;
	worst_window(&at, 49999, HW_US_SAVE_LOOP, 0);
	hw_telemetry_emit_update_worst("test", 1000);
	assert(cap.count == 1 && strstr(cap.lines[0], "\"suppressed_n\":0")
		&& strstr(cap.lines[0], "\"suppressed_max_us\":0"));
	for(unsigned i = 2; i <= 10; i++) {
		/* Sub-deadline span noise must not create nine extra classes. */
		worst_window(&at, 49999, i % HW_US_SPANS, 0);
		hw_telemetry_emit_update_worst("test", i * 1000u);
		hw_telemetry_emit_update_worst("test", i * 1000u + 1u); /* no double count */
	}
	assert(cap.count == 1);
	worst_window(&at, 1, HW_US_RESIDUAL, 0);
	hw_telemetry_emit_update_worst("test", 11000);
	assert(cap.count == 2 && strstr(cap.lines[1], "\"suppressed_n\":9,")
		&& strstr(cap.lines[1], "\"suppressed_max_us\":49999")); /* 10 s */
	worst_window(&at, 50000, HW_US_SAVE_LOOP, 0);
	hw_telemetry_emit_update_worst("test", 12000);
	assert(cap.count == 3); /* nominal 50 ms tick is the threshold */
	hw_telemetry_emit_update_worst("test", 12001);
	assert(cap.count == 3);
	worst_window(&at, 2222959, HW_US_FSYNC, 1);
	hw_telemetry_emit_update_worst("test", 13000);
	assert(cap.count == 4 && strstr(cap.lines[3], "2222959"));
	worst_window(&at, 10, HW_US_RESIDUAL, 1);
	hw_telemetry_emit_update_worst("test", 14000);
	assert(cap.count == 5); /* recovered class */
	worst_window(&at, 10, HW_US_RESIDUAL, 2);
	int attempts = 0;
	hw_telemetry_test_set_sink(reject_line, &attempts);
	hw_telemetry_emit_update_worst("test", 15000);
	assert(attempts == 1);
	hw_telemetry_test_set_sink(worst_capture_line, &cap);
	hw_telemetry_emit_update_worst("test", 15001);
	assert(cap.count == 6 && strstr(cap.lines[5], "\"suppressed_n\":9,"));
	/* Refused send retains suppression accounting and the same window retries. */
	hw_telemetry_emit_update_worst("test", 15002);
	assert(cap.count == 6);
	worst_window(&at, 50000, HW_US_SAVE_LOOP, 2);
	hw_telemetry_emit_update_worst("test", 16000);
	worst_window(&at, 50000, HW_US_SAVE_LOOP, 2);
	hw_telemetry_emit_update_worst("test", 16001);
	assert(cap.count == 8 && strstr(cap.lines[7], "\"suppressed_n\":9,"));
	/* Every slow window emits even within the same class and millisecond. */
	hw_update_reset();
	worst_window(&at, 1, HW_US_RESIDUAL, 0);
	hw_telemetry_emit_update_worst("test", 17000);
	assert(cap.count == 9 && strstr(cap.lines[8], "\"suppressed_n\":0,")
		&& strstr(cap.lines[8], "\"suppressed_max_us\":0"));
	hw_telemetry_test_set_sink(NULL, NULL);
	hw_telemetry_shutdown();
	hw_update_reset();
	puts("PASS update_worst selection: 50 ms, class/recovery, 10 s, duplicate, cumulative suppression/max, refused-send retry");
}

static void test_update_worst_event(void) {
	struct hw_update_window w;
	hw_update_reset();
	assert(!hw_update_snapshot(&w));
	hw_update_begin_at(100, 0, 7, 50000);
	hw_update_reason(1);
	unsigned cp = hw_update_span_enter_at(HW_US_CHECKPOINT, 200);
	unsigned lt = hw_update_span_enter_at(HW_US_LIGHT_TRIAL, 300);
	unsigned io = hw_update_span_enter_at(HW_US_IO_WAIT, 400);
	hw_update_span_leave_at(io, 600);
	hw_update_span_leave_at(lt, 700);
	unsigned save = hw_update_span_enter_at(HW_US_SAVE_LOOP, 800);
	for(unsigned slot = 0; slot < HW_UW_SLOTS; slot++)
		for(unsigned dim = 0; dim < HW_CC_DIMS; dim++) {
			hw_update_cost_note(HW_UC_LOAD, slot, dim, 100 + slot + dim);
			hw_update_cost_note(HW_UC_SAVE, slot, dim, 200 + slot + dim);
		}
	struct thread foreign;
	assert(thread_create(&foreign, update_foreign_writer, NULL, 32));
	thread_join(&foreign);
	hw_update_cost_note(HW_UC_LOAD, 0, 0, 500);
	hw_update_provider_enter();
	hw_update_provider_enter();
	hw_update_provider_leave(0, 1, 3000);
	hw_update_provider_leave(1, 0, 40000);
	hw_update_span_leave_at(save, 900);
	hw_update_span_leave_at(cp, 1000);
	unsigned batch = hw_update_span_enter_at(HW_US_BATCH_END, 1100);
	unsigned fsync = hw_update_span_enter_at(HW_US_FSYNC, 1200);
	hw_update_span_leave_at(fsync, 1300);
	hw_update_span_leave_at(batch, 1400);
	unsigned close = hw_update_span_enter_at(HW_US_REGION_CLOSE, 1500);
	unsigned sync = hw_update_span_enter_at(HW_US_REGION_SYNC, 1600);
	io = hw_update_span_enter_at(HW_US_IO_WAIT, 1800);
	hw_update_span_leave_at(io, 1900);
	hw_update_span_leave_at(sync, 2000);
	hw_update_span_leave_at(close, 2100);
	(void)hw_update_span_enter_at(HW_US_EPILOGUE, 2200);
	hw_update_end_at(900100, 1, 9);
	assert(!hw_update_snapshot(&w)); /* no partial window */
	/* A later, shorter update closes the window without replacing its worst. */
	hw_update_begin_at(1000100, 1, 3, 50000);
	hw_update_cost_note(HW_UC_SAVE, 0, 0, 99999);
	hw_update_end_at(1020100, 1, 4);
	assert(hw_update_snapshot(&w));
	assert(w.sequence == 1 && w.updates == 2 && w.window_us == 1020000);
	assert(w.worst.sequence == 1 && w.worst.elapsed_us == 900000);
	assert(w.worst.host_start_dim == 0 && w.worst.host_end_dim == 1);
	assert(w.worst.phase_start == 7 && w.worst.phase_end == 9 && w.worst.reason == 1);
	assert(w.worst.slack_us == 0 && w.worst.overrun_us == 850000);
	const uint32_t expected[] = {400, 300, 200, 100, 300, 200, 897900, 300, 200, 100};
	uint32_t sum = 0;
	for(unsigned i = 0; i < HW_US_SPANS; i++) {
		assert(w.worst.span_us[i] == expected[i]);
		sum += w.worst.span_us[i];
	}
	assert(sum == w.worst.elapsed_us);
	for(unsigned slot = 0; slot < HW_UW_SLOTS; slot++)
		for(unsigned dim = 0; dim < HW_CC_DIMS; dim++) {
			const struct hw_update_cost* c = &w.worst.cost[HW_UC_SAVE][slot][dim];
			assert(c->count == 1 && c->sum_us == 200 + slot + dim && c->max_us == c->sum_us);
		}
	assert(w.worst.cost[HW_UC_LOAD][0][0].count == 2);
	assert(w.worst.cost[HW_UC_LOAD][0][0].sum_us == 600);
	assert(w.worst.cost[HW_UC_LOAD][0][0].max_us == 500);
	assert(w.dispatch[0].count == 1 && w.dispatch[0].max_us == 40000);
	assert(w.dispatch[1].count == 0); /* nested provider is not a dispatch */
	assert(hw_chunk_cost_p99_us(&w.dispatch[0]) == 50000);
	assert(w.elapsed.count == 2 && w.elapsed.sum_us == 920000);
	assert(w.slack.count == 2 && w.slack.max_us == 30000);
	assert(w.overrun.count == 2 && w.overrun.max_us == 850000);
	char line[8192];
	size_t n = hw_telemetry_format_update_worst(line, sizeof line, "r\"id", "p", "b", 1234, &w);
	assert(n == strlen(line) && n < sizeof line);
	assert(strstr(line, "{\"event\":\"update_worst\",\"v\":1,\"run_id\":\"r\\\"id\",\"profile\":\"p\",\"build_id\":\"b\",\"up_ms\":1234,") == line);
	assert(strstr(line, "\"window_seq\":1,\"window_us\":1020000,\"updates\":2,\"update_seq\":1,\"elapsed_us\":900000,\"deadline_us\":50000,\"slack_us\":0,\"overrun_us\":850000,\"host_start_dim\":0,\"host_end_dim\":1,\"phase_start\":7,\"phase_end\":9,\"reason\":1"));
	assert(strstr(line, "\"exclusive_us\":{\"residual\":400,\"checkpoint\":300,\"light_trial\":200,\"save_loop\":100,\"region_sync\":300,\"batch_end\":200,\"epilogue\":897900,\"io_wait\":300,\"region_close\":200,\"fsync\":100}"));
	assert(strstr(line, "{\"n\":\"save\",\"slot\":1,\"dim\":1,\"c\":1,\"sum_us\":202,\"max_us\":202}"));
	assert(strstr(line, "{\"n\":\"dispatch_ow\",\"c\":1,\"sum_us\":40000,\"max_us\":40000,\"p99_us\":50000}"));
	/* Actual formatted fixture can be consumed by the Python analyser. */
	const char* fixture = getenv("CW_UPDATE_WORST_FIXTURE");
	if(fixture) { FILE* f = fopen(fixture, "wb"); assert(f); fprintf(f, "%s\n", line); assert(!fclose(f)); }
	memset(&w, 0xff, sizeof w);
	char id[64]; memset(id, 1, 63); id[63] = 0;
	n = hw_telemetry_format_update_worst(line, sizeof line, id, id, id, UINT64_MAX, &w);
	assert(n < sizeof line && n == strlen(line) && line[n - 1] == '}');
	assert(hw_telemetry_format_update_worst(line, n, id, id, id, UINT64_MAX, &w) == n && strlen(line) == n - 1);
	/* Microsecond wrap, fresh per-update state, and second publication. */
	hw_update_begin_at(UINT32_MAX - 99, 1, 10, 50000);
	hw_update_end_at(1000000, 0, 11);
	assert(hw_update_snapshot(&w) && w.sequence == 2 && w.updates == 1);
	assert(w.worst.elapsed_us == 1000100 && w.worst.sequence == 3);
	assert(w.worst.cost[HW_UC_LOAD][0][0].count == 0 && w.worst.reason == 0);
	hw_update_reset();
	puts("PASS: update_worst (exclusive partition, worst window, slots/dims, foreign writer, dispatch/slack, wire, wrap)");
}

static void test_mp_chunk_join_burst(void) {
	/* B8 n1B lost 2695 observations with the old 2048-slot ring.
	 * Cover that backlog without a drain, then verify every identity/order. */
	const unsigned burst = 2048u + 2695u;
	assert(hw_mp_trace_enable(true));
	for(unsigned i = 0; i < burst; i++)
		hw_mp_trace_push((struct hw_mp_trace_record) {
			.packet = i + 1u, .us = i + 1u, .stage = HW_MT_EVENT});
	assert(hw_mp_trace_dropped() == 0);
	struct hw_mp_trace_record r;
	for(unsigned i = 0; i < burst; i++) {
		assert(hw_mp_trace_pop(&r));
		assert(r.packet == i + 1u && r.us == i + 1u);
	}
	assert(!hw_mp_trace_pop(&r));
	assert(hw_mp_trace_enable(false));
	assert(hw_mp_trace_allocated_bytes() == 0);
	puts("PASS MP join: 4743 queued identities preserved, zero ring loss");
}

static void test_mp_chunk_trace(void) {
	assert(hw_mp_trace_enable(true));
	struct hw_mp_trace_record r = {.packet = UINT64_MAX,
								   .connection = 3,
								   .epoch = 4,
								   .x = -2,
								   .y = 3,
								   .z = 9,
								   .us = 123,
								   .stage = HW_MT_EVENT};
	for(unsigned i = 0; i < HW_MP_TRACE_CAP + 5; i++)
		hw_mp_trace_push(r);
	assert(hw_mp_trace_dropped() == 5);
	char line[512], tiny[16];
	unsigned count = 0;
	while(hw_mp_trace_pop(&r)) {
		assert(r.packet == UINT64_MAX && r.us == 123 && r.x == -2);
		count++;
	}
	assert(count == HW_MP_TRACE_CAP);
	size_t n = hw_telemetry_format_mp_chunk(line, sizeof line, "r\"x", "p", "b",
											&r, 5);
	assert(n < sizeof line && strstr(line, "18446744073709551615"));
	assert(strstr(line, "r\\\"x") && strstr(line, "\"drop\":5"));
	assert(hw_telemetry_format_mp_chunk(tiny, sizeof tiny, "r", "p", "b", &r, 5)
		   >= sizeof tiny);
	int key;
	r.packet = 7;
	hw_mp_trace_bind(&key, r);
	hw_mp_trace_chunk(&key, HW_MT_WAIT, HW_MR_TOKEN, 1);
	hw_mp_trace_chunk(&key, HW_MT_WAIT, HW_MR_TOKEN, 1); /* deduplicated */
	hw_mp_trace_chunk(&key, HW_MT_ADMIT, HW_MR_NONE, 1);
	hw_mp_trace_chunk(&key, HW_MT_WAIT, HW_MR_STALE, 1);
	hw_mp_trace_chunk(&key, HW_MT_ADMIT, HW_MR_NONE, 2);
	hw_mp_trace_chunk(&key, HW_MT_ACCEPT, HW_MR_NONE, 2);
	hw_mp_trace_chunk(&key, HW_MT_DRAW, HW_MR_NONE, 2);
	hw_mp_trace_chunk(&key, HW_MT_DRAW, HW_MR_NONE, 2); /* first only */
	count = 0;
	while(hw_mp_trace_pop(&r))
		count++;
	assert(count == 9);
	hw_mp_fill_forget(&key); /* terminal record, lifetime ends */
	assert(!hw_mp_fill_find(&key));
	assert(hw_mp_trace_pop(&r) && r.stage == HW_MT_RETIRE);
	uint32_t old_incarnation = r.incarnation;
	hw_mp_trace_bind(&key, r);
	assert(hw_mp_trace_find(&key)->trace_incarnation != old_incarnation);
	hw_mp_fill_forget(&key);
	while(hw_mp_trace_pop(&r)) { }

	assert(hw_mp_trace_enable(false));
	hw_mp_trace_push(r);
	assert(!hw_mp_trace_pop(&r));
}

static void test_mp_fill_default_telemetry(void) {
	assert(!hw_mp_trace_enabled());
	struct hw_telemetry_config cfg = {.enabled=true, .host="pull", .port=39017,
		.pull=true, .run_id="mpfill-default", .profile="mp_lan_walk_10m"};
	assert(hw_telemetry_init(&cfg));
	assert(hw_telemetry_active() && !hw_mp_trace_enabled());
	/* Exactly the pre-attribution table entry: no hidden identity tail. */
	struct old_entry { const void* key; uint32_t arrived, installed, accepted; bool drawn; };
	assert(sizeof(struct hw_mp_fill_chunk) == sizeof(struct old_entry));
	int key;
	struct hw_mp_fill_chunk* f = hw_mp_fill_track(&key);
	assert(f && "legacy default telemetry must keep its tracking table");
	assert(!hw_mp_trace_find(&key));
	assert(hw_mp_trace_allocated_bytes() == HW_MF_TRACK_SLOTS * sizeof(*f));
	printf("MPFILL default legacy table=%zu bytes; optional identity/ring=0 bytes\n",
		hw_mp_trace_allocated_bytes());
	f->installed_us = 11;
	assert(hw_mp_trace_enable(false));
	assert(hw_mp_fill_find(&key) == f && f->installed_us == 11);
	const char* tape = getenv("MPFILL_DEFAULT_TAPE");
	FILE* out = tape ? fopen(tape, "wb") : tmpfile(); assert(out);
	for(unsigned i = 0; i < 2; i++) {
		struct hw_mp_fill snapshot; char line[4096];
		hw_mp_fill_note(HW_MF_DECODE, 1000);
		hw_mp_fill_snapshot(&snapshot);
		size_t n = hw_telemetry_format_mp_fill(line, sizeof line,
			"mpfill-default", "mp_lan_walk_10m", "pc-default-proof", i*1000, &snapshot);
		assert(n < sizeof line); fprintf(out, "%s\n", line);
	}
	fclose(out);
	hw_mp_fill_forget(&key);
	hw_telemetry_shutdown();
	assert(hw_mp_trace_allocated_bytes() == 0);
	puts("MPFILL PASS default telemetry table/tape with attribution OFF");
}

static void test_mp_fill_independent_event(void) {
	assert(hw_mp_trace_allocated_bytes() == 0);
	assert(!hw_mp_fill_track((void*)(uintptr_t)32));
	assert(hw_mp_trace_allocated_bytes() == 0);
	assert(hw_mp_trace_enable(true));
	struct hw_mp_fill before, after;
	hw_mp_fill_snapshot(&before);
	/* Collision/deletion, address reuse and bounded overflow use the same
	 * table as Wii (PC allocation substitutes for strict MEM2 only). */
	const void* first = (const void*)(uintptr_t)32;
	struct hw_mp_fill_chunk* fill = hw_mp_fill_track(first);
	assert(fill && fill->key == first && !fill->arrived_us);
	fill->arrived_us = 123;
	assert(hw_mp_fill_track(first) == fill && fill->arrived_us == 123);
	unsigned tracked = 1;
	for(unsigned i = 2; i <= HW_MF_TRACK_SLOTS + 1; i++)
		if(hw_mp_fill_track((const void*)(uintptr_t)(i * 32u))) tracked++;
	assert(tracked <= HW_MF_TRACK_SLOTS);
	hw_mp_fill_forget(first);
	assert(!hw_mp_fill_find(first));
	for(unsigned i = 2; i <= HW_MF_TRACK_SLOTS + 1; i++) {
		const void* key = (const void*)(uintptr_t)(i * 32u);
		fill = hw_mp_fill_find(key);
		if(fill) assert(fill->key == key);
		hw_mp_fill_forget(key);
	}
	fill = hw_mp_fill_track(first);
	assert(fill && !fill->arrived_us && !fill->accepted_us && !fill->drawn);
	hw_mp_fill_forget(first);
	hw_mp_fill_note(HW_MF_DECODE, 1000);
	hw_mp_fill_note(HW_MF_DECODE, 1001);
	hw_mp_fill_note(HW_MF_WORK, 9000001);
	hw_mp_fill_queue(0, 21);
	hw_mp_fill_queue(0, 3);
	hw_mp_fill_frame(8, 3, 501);
	hw_mp_fill_frame(8, 0, 902);
	hw_mp_fill_mask(15);
	hw_mp_fill_snapshot(&after);
	assert(after.tracking_dropped > before.tracking_dropped);
	assert(after.stage[HW_MF_DECODE].count - before.stage[HW_MF_DECODE].count == 2);
	assert(after.stage[HW_MF_DECODE].bucket[0] - before.stage[HW_MF_DECODE].bucket[0] == 1);
	assert(after.stage[HW_MF_DECODE].bucket[1] - before.stage[HW_MF_DECODE].bucket[1] == 1);
	assert(after.stage[HW_MF_WORK].bucket[14] - before.stage[HW_MF_WORK].bucket[14] == 1);
	assert(after.queue[0] == 3 && after.queue_max[0] >= 21);
	assert(after.used - before.used == 13 && after.tokens - before.tokens == 16);
	assert(after.exhausted - before.exhausted == 1);
	assert(after.frame_us - before.frame_us == 1403);
	assert(after.masks[15] - before.masks[15] == 1);
	char line[4096];
	size_t n = hw_telemetry_format_mp_fill(line, sizeof line, "F2\"run",
		"mp_lan_walk_10m", "test-build", 1234, &after);
	assert(n < sizeof line && n == strlen(line));
	assert(strstr(line, "\"event\":\"mp_fill\"") && strstr(line, "F2\\\"run"));
	assert(strstr(line, "9000001") && strstr(line, "\"queues\":[[3,21]"));
	memset(&after, 0xff, sizeof after);
	n = hw_telemetry_format_mp_fill(line, sizeof line, "F2-saturated-run",
		"mp_lan_walk_10m", "test-build", UINT64_MAX, &after);
	assert(n < sizeof line && n == strlen(line) && line[n - 1] == '}');
	char tiny[16];
	assert(hw_telemetry_format_mp_fill(tiny, sizeof tiny, "r", "p", "b", 0,
		&after) >= sizeof tiny);
	puts("F2 telemetry PASS: second-scale stages, histogram boundaries, queue peaks, "
		"budget accounting and saturated independent event fit");
	assert(hw_mp_trace_enable(false));
	assert(hw_mp_trace_allocated_bytes() == 0);
}

static void test_column_segment_reservation_wire(void) {
	struct hw_column_pool_grow ev = {.seq=6, .requested_bytes=659712u,
		.before_valid=true, .free_bytes_before=13105488u,
		.largest_allocatable_bytes_before=2533536u, .slabs_before=5,
		.slabs_after=6, .segments_after=21, .success=true};
	char line[512];
	assert(hw_telemetry_format_column_pool_grow(line, sizeof line, &ev) > 0);
	assert(strstr(line, "\"requested_bytes\":659712"));
	assert(strstr(line, "\"segments_after\":21"));
	assert(strstr(line, "\"max_physical_request_bytes\":659712"));
	assert(strstr(line, "\"total_reservation_bytes\":13853952"));
	ev.success = false; ev.slabs_after = 5; ev.segments_after = 20;
	assert(hw_telemetry_format_column_pool_grow(line, sizeof line, &ev) > 0);
	assert(strstr(line, "\"success\":false"));
	assert(strstr(line, "\"total_reservation_bytes\":13194240"));
}

extern void hw_telemetry_test_completion_pump(uint64_t now_ms);
extern unsigned hw_telemetry_test_completion_refused(void);

static void test_completion_deadline(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "end-dead", .profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_emit_boot("end-build");
	hw_telemetry_test_async_sender_begin();
	for(unsigned i = 0; i < CW_TEL_SLOTS; i++)
		assert(hw_telemetry_test_async_sender_publish("{\"event\":\"noise\"}"));
	assert(hw_telemetry_try_emit_profile_done("ok"));
	hw_telemetry_quiesce();
	hw_telemetry_test_completion_pump(100);
	hw_telemetry_test_completion_pump(2099);
	assert(hw_telemetry_test_completion_refused() == 0);
	hw_telemetry_test_completion_pump(2100);
	assert(hw_telemetry_test_completion_refused() == 2);
	assert(hw_telemetry_test_async_sender_drops() == 2);
	struct async_wire_capture capture = {0};
	hw_telemetry_test_async_sender_drain(async_wire_send, &capture);
	assert(!strstr(capture.bytes, "profile_done")); /* no false completion */
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS ENDRECORDS dead-link admission bound: 2000 ms sender, 2 counted refusals");
}

static int completion_stalled_send(const char* bytes, size_t n, void* user) {
	pthread_mutex_lock(&tel_stall_lock);
	tel_entered = true;
	pthread_cond_signal(&tel_stall_cond);
	while(!tel_release) pthread_cond_wait(&tel_stall_cond, &tel_stall_lock);
	pthread_mutex_unlock(&tel_stall_lock);
	return async_wire_send(bytes, n, user);
}
static void* completion_stalled_drain(void* user) {
	hw_telemetry_test_async_sender_drain(completion_stalled_send, user);
	return NULL;
}
static void test_completion_stuck_sender(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "end-stuck", .profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_emit_boot("end-build");
	hw_telemetry_test_async_sender_begin();
	for(unsigned i = 0; i < CW_TEL_SLOTS; i++)
		assert(hw_telemetry_test_async_sender_publish("{\"event\":\"noise\"}"));
	tel_entered = tel_release = false;
	struct async_wire_capture capture = {0};
	pthread_t worker;
	assert(pthread_create(&worker, NULL, completion_stalled_drain, &capture) == 0);
	pthread_mutex_lock(&tel_stall_lock);
	while(!tel_entered) pthread_cond_wait(&tel_stall_cond, &tel_stall_lock);
	pthread_mutex_unlock(&tel_stall_lock);
	ptime_t start = time_get();
	assert(hw_telemetry_try_emit_profile_done("ok"));
	hw_telemetry_quiesce();
	uint64_t completion_us = time_diff_us(start, time_get());
	printf("ENDRECORDS main completion_us=%llu\n", (unsigned long long)completion_us);
	fflush(stdout);
	assert(completion_us < 50000);
	pthread_mutex_lock(&tel_stall_lock);
	assert(!tel_release);
	tel_release = true;
	pthread_cond_signal(&tel_stall_cond);
	pthread_mutex_unlock(&tel_stall_lock);
	assert(pthread_join(worker, NULL) == 0);
	assert(strstr(capture.bytes, "mem2_census") && strstr(capture.bytes, "profile_done"));
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS ENDRECORDS main returns under 50 ms while sender syscall remains stuck");
}

static void test_boost_lowest_priority(void) {
	static struct cw_tel_ring q;
	memset(&q, 0, sizeof q);
	const char* boost = "{\"event\":\"g9_tick_boost\",\"ticks\":123}";
	assert(cw_tel_publish_observer(&q, boost));
	assert(!cw_tel_publish_observer(&q, boost));
	assert(cw_tel_publish_observer(&q, "other-1"));
	assert(cw_tel_publish_observer(&q, "other-2"));
	assert(cw_tel_publish_hb(&q, "heartbeat"));
	assert(q.drops == 0 && "deliberate boost skips must not count as drops");
	assert(q.boost_skips == 1);
	assert(!cw_tel_publish_observer(&q, "real-refused-row"));
	assert(q.drops == 1);
	assert(q.boost_skips == 1);
	q.producer = 1;
	assert(!cw_tel_publish_observer(&q, boost));
	assert(q.boost_skips == 2 && q.drops == 1);
	q.producer = 0;
	q.closed = 1;
	assert(!cw_tel_publish_observer(&q, boost));
	assert(q.boost_skips == 3 && q.drops == 1);
	static char oversized[CW_TEL_LINE + 1];
	memset(oversized, 'x', sizeof oversized - 1);
	memcpy(oversized, boost, strlen(boost));
	assert(!cw_tel_publish_observer(&q, oversized));
	assert(q.boost_skips == 3 && q.drops == 2);
	/* Robot stuck time survives a skipped row in the same diagnostic class. */
	memset(&q, 0, sizeof q);
	assert(cw_tel_publish_observer(&q, "other-row"));
	assert(!cw_tel_publish_observer(&q,
		"{\"event\":\"robot_route\",\"stuck_ticks\":200}"));
	assert(q.drops == 0 && q.boost_skips == 1 && q.deferred == 0);
	puts("PASS robot_route non-empty-ring skip: tel_drop=0 diagnostic_skips=1 deferred=0");
	puts("PASS boost diagnostic skips are separate from real observer drops");
}

/* Actual boost-ON wire for both strict tel_drop consumers. */
static void test_boost_skip_wire(void) {
	const char* profiles[] = {"host_vehicle_smoke_8m", "split_offer_piston_2m"};
	char boost[192];
	for(unsigned p = 0; p < 2; p++) {
		struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
			.port = 39017, .run_id = "boost-skip", .profile = profiles[p]};
		snprintf(boost, sizeof boost, "{\"event\":\"g9_tick_boost\",\"enabled\":true,\"ticks\":123,\"profile\":\"%s\"}", profiles[p]);
		assert(hw_telemetry_init(&cfg));
		hw_telemetry_emit_boot("end-build");
		hw_telemetry_test_async_sender_begin();
		uint32_t seen = 0;
		char names[512];
		for(unsigned i = 1; i <= 3; i++) {
			assert(hw_telemetry_emit_observer(boost));
			assert(!hw_telemetry_emit_observer(boost));
			struct hw_telemetry_heartbeat hb = {.tick = i, .fps = 60,
				.build_id = "end-build", .world_loaded = true};
			hw_telemetry_sender_stats_take(&hb.tel);
			assert(hb.tel.drops == 0);
			assert(!hw_telemetry_drop_names_line(names, sizeof names, &seen));
			hw_telemetry_emit_heartbeat(&hb);
			struct async_wire_capture capture = {0};
			hw_telemetry_test_async_sender_drain(async_wire_send, &capture);
			fputs(capture.bytes, stdout);
		}
		assert(hw_telemetry_emit_observer(boost));
		struct async_wire_capture final_boost = {0};
		hw_telemetry_test_async_sender_drain(async_wire_send, &final_boost);
		fputs(final_boost.bytes, stdout);
		for(unsigned i = 0; i < 3; i++)
			assert(hw_telemetry_emit_observer("{\"event\":\"real_observer\"}"));
		assert(!hw_telemetry_emit_observer("{\"event\":\"real_observer\"}"));
		struct hw_telemetry_heartbeat hb = {.tick = 4, .fps = 60,
			.build_id = "end-build", .world_loaded = true};
		hw_telemetry_sender_stats_take(&hb.tel);
		assert(hb.tel.drops == 1);
		assert(hw_telemetry_drop_names_line(names, sizeof names, &seen));
		assert(strstr(names, "\"real_observer\":1") && !strstr(names, "g9_tick_boost"));
		hw_telemetry_emit_heartbeat(&hb);
		struct async_wire_capture capture = {0};
		hw_telemetry_test_async_sender_drain(async_wire_send, &capture);
		fputs(capture.bytes, stdout);
		hw_telemetry_test_async_sender_end();
		hw_telemetry_shutdown();
	}
	puts("PASS boost skip wire and genuine drop attribution");
}

/* ENDRECORDS: actual emit/quiesce/drain path under a saturated sender. */
static void test_completion_full_ring(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "127.0.0.1",
		.port = 39017, .run_id = "end-full", .profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_emit_boot("end-build");
	hw_telemetry_test_async_sender_begin();
	assert(hw_telemetry_emit_observer("{\"event\":\"g9_tick_boost\",\"ticks\":123}"));
	assert(hw_telemetry_emit_observer("{\"event\":\"rpc_watch\"}"));
	assert(hw_telemetry_emit_observer("{\"event\":\"chunk_cost\"}"));
	assert(hw_telemetry_test_async_sender_publish("{\"event\":\"update_worst\",\"v\":1}"));
	struct hw_telemetry_heartbeat hb = {.tick = 1800};
	hw_telemetry_emit_heartbeat(&hb);
	/* No sender runs until AFTER completion and quiesce: a dead IOS call
	 * must never force main to wait for ring space. */
	ptime_t start = time_get();
	hw_telemetry_emit_profile_done("ok");
	hw_telemetry_quiesce();
	uint64_t completion_us = time_diff_us(start, time_get());
	printf("ENDRECORDS main completion_us=%llu\n", (unsigned long long)completion_us);
	fflush(stdout);
	assert(completion_us < 50000);
	struct async_wire_capture capture = {0};
	hw_telemetry_test_async_sender_drain(async_wire_send, &capture);
	printf("ENDRECORDS received census=%u done=%u drops=%u\n",
		strstr(capture.bytes, "\"event\":\"mem2_census\"") != NULL,
		strstr(capture.bytes, "\"event\":\"profile_done\"") != NULL,
		hw_telemetry_test_async_sender_drops());
	fflush(stdout);
	assert(strstr(capture.bytes, "\"event\":\"profile_done\""));
	assert(strstr(capture.bytes, "\"event\":\"mem2_census\""));
	assert(strstr(capture.bytes, "\"event\":\"heartbeat\"")
		< strstr(capture.bytes, "\"event\":\"mem2_census\""));
	assert(strstr(capture.bytes, "\"event\":\"mem2_census\"")
		< strstr(capture.bytes, "\"event\":\"profile_done\""));
	assert(hw_telemetry_line_is_critical("{\"event\":\"mem2_census\",\"mem2_refusals\":0}"));
	fputs(capture.bytes, stdout);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	puts("PASS ENDRECORDS full-ring tail and nonblocking main");
}

/* C42: admit_diag / screen_diag row formats (ungraded diagnostics). */
static void test_c42_rows(void) {
	char line[1280]; /* main.c's admit_diag line buffer */
	struct hw_admit_diag d = {0};
	d.up_ms = 163000; d.seq = 3; d.lost = 0; d.request_id = 2; d.ticket = 0;
	d.generation = 7; d.op = 0; d.slot = 1; d.actor = HW_ADMIT_ACTOR_HOST;
	d.branch = HW_ADMIT_BRANCH_NEW; d.result = 5; d.from_dim = -1; d.to_dim = 0;
	d.budget_read = true; d.ctx_read = true;
	d.arena1_free = 9437184; d.mem2_free = 33554432;
	d.held_mem1 = 2097152; d.held_mem2 = 1048576;
	d.margin_mem1 = 4194304; d.margin_mem2 = 2097152;
	d.req_mem1 = 4718592; d.req_mem2 = 1310720;
	d.ctx_in_use = 1; d.ctx_held = 1; d.ctx_pool = 4;
	/* C43 v2: gross/net held, the resident bytes subtracted, the old rule */
	d.held1_gross = 2097152; d.held1_net = 1048576; d.resident1 = 1048576;
	d.would_refuse_old = true;
	/* C45 v3: the departing-world credit and its guard */
	d.departing_credit = 958464; d.credit_guard = HW_ADMIT_CREDIT_APPLIED;
	/* ADMITREUSE v4: the NEW-branch shell credit (b31_d6 request 3 numbers) */
	d.shell_read = d.heap_read = true; d.shell_guard = HW_ADMIT_SHELL_APPLIED;
	d.shell_pool[0] = 41; d.shell_pool[1] = 648; d.shell_pool[2] = 664; d.shell_pool[3] = 0;
	d.need_shells = 656; d.shell_promised = 0; d.shell_holdback = 80;
	d.ring_read = true; d.ring_outstanding = 0;
	d.credit_shells = 584; d.credit_bytes = 672768; d.charged_mem1 = 585608;
	d.heap_ford = 269312; d.heap_top = 122976;
	size_t n = hw_telemetry_format_admit_diag(line, sizeof line, &d);
	const char* want = "{\"event\":\"admit_diag\",\"v\":4,\"up_ms\":163000,\"seq\":3,\"lost\":0,"
		"\"request_id\":2,\"respawn\":false,\"op\":\"reserve\",\"actor\":\"host\","
		"\"from_dim\":-1,\"to_dim\":0,\"slot\":1,\"generation\":7,\"branch\":\"new\","
		"\"result\":\"no_mem1\",\"reason\":5,\"ticket\":0,\"budget\":\"read\","
		"\"arena1_free_bytes\":9437184,\"held_mem1_bytes\":2097152,\"margin_bytes\":4194304,"
		"\"requested_bytes\":4718592,\"held1_gross\":2097152,\"held1_net\":1048576,"
		"\"resident1_bytes\":1048576,\"would_refuse_old\":true,"
		"\"departing_credit\":958464,\"credit_guard\":\"applied\",\"mem2_free_bytes\":33554432,\"held_mem2_bytes\":1048576,"
		"\"mem2_margin_bytes\":2097152,\"requested_mem2_bytes\":1310720,"
		"\"shell_pool\":[41,648,664,0],\"need_shells\":656,\"shell_promised\":0,"
		"\"shell_holdback\":80,\"shell_ring_outstanding\":0,\"shell_credit_shells\":584,\"shell_credit_bytes\":672768,"
		"\"charged_mem1_bytes\":585608,\"shell_credit_guard\":\"applied\","
		"\"heap_ford_bytes\":269312,\"heap_top_bytes\":122976,\"ctx\":[1,1,4]}";
	if(strcmp(line, want)) printf("C42 got  %s\nC42 want %s\n", line, want);
	assert(!strcmp(line, want) && n == strlen(want));
	assert(hw_telemetry_format_admit_diag(NULL, 0, &d) == n);
	/* Refused before the budget: unknown values are null, never invented. */
	memset(&d, 0, sizeof d);
	d.request_id = 0x40000001u; d.respawn = true; d.actor = HW_ADMIT_ACTOR_GUEST;
	d.from_dim = d.to_dim = HW_ADMIT_DIM_UNKNOWN; d.result = 3;
	d.branch = HW_ADMIT_BRANCH_NONE; d.margin_mem1 = 4194304; d.margin_mem2 = 2097152;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"respawn\":true,\"op\":\"reserve\",\"actor\":\"guest\",\"from_dim\":null,\"to_dim\":null"));
	assert(strstr(line, "\"branch\":\"none\",\"result\":\"busy\",\"reason\":3"));
	assert(strstr(line, "\"budget\":\"none\",\"arena1_free_bytes\":null,\"held_mem1_bytes\":null"));
	assert(strstr(line, "\"held1_gross\":null,\"held1_net\":null,\"resident1_bytes\":null,"
		"\"would_refuse_old\":null,\"departing_credit\":null,\"credit_guard\":\"none\""));
	assert(strstr(line, "\"requested_mem2_bytes\":0,\"shell_pool\":null,\"need_shells\":null,"
		"\"shell_promised\":null,\"shell_holdback\":null,\"shell_ring_outstanding\":null,"
		"\"shell_credit_shells\":null,"
		"\"shell_credit_bytes\":null,\"charged_mem1_bytes\":null,"
		"\"shell_credit_guard\":\"none\",\"heap_ford_bytes\":null,"
		"\"heap_top_bytes\":null,\"ctx\":null}"));
	d.shell_guard = HW_ADMIT_SHELL_BRANCH;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"shell_credit_guard\":\"branch\""));
	d.shell_guard = HW_ADMIT_SHELL_ZERO_AVAIL;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"shell_credit_guard\":\"zero_avail\""));
	d.shell_guard = HW_ADMIT_SHELL_RING_UNKNOWN;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"shell_credit_guard\":\"ring_unknown\""));
	d.shell_guard = HW_ADMIT_SHELL_COUNT;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"shell_credit_guard\":\"other\""));
	d.shell_guard = HW_ADMIT_SHELL_NONE;
	/* PC: an ungated budget reads as null bytes, budget "ungated". */
	d.budget_read = true; d.arena1_free = d.mem2_free = UINT64_MAX;
	d.branch = HW_ADMIT_BRANCH_SHARE_HELD;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"branch\":\"share_held\"") && strstr(line, "\"budget\":\"ungated\",\"arena1_free_bytes\":null,\"held_mem1_bytes\":0"));
	assert(strstr(line, "\"held1_net\":0,\"resident1_bytes\":0,\"would_refuse_old\":false,"
		"\"departing_credit\":0,\"credit_guard\":\"none\""));
	d.credit_guard = HW_ADMIT_CREDIT_OTHER_TICKET;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"credit_guard\":\"other_ticket\""));
	d.credit_guard = HW_ADMIT_CREDIT_COUNT;
	hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(strstr(line, "\"credit_guard\":\"other\""));
	/* Saturated: bounded well under the mailbox line and the 2303-byte wire cap. */
	memset(&d, 255, sizeof d);
	d.budget_read = d.ctx_read = d.respawn = true;
	d.arena1_free = d.mem2_free = UINT64_MAX - 1u;
	d.held_mem1 = d.held_mem2 = UINT64_MAX - 1u;
	d.held1_gross = d.held1_net = d.resident1 = UINT64_MAX - 1u;
	d.departing_credit = UINT64_MAX - 1u;
	d.credit_guard = HW_ADMIT_CREDIT_OTHER_TICKET; /* the longest name */
	d.shell_read = d.heap_read = d.ring_read = true;
	d.shell_guard = HW_ADMIT_SHELL_POOL_UNHEALTHY; /* the longest name */
	d.from_dim = d.to_dim = -127;
	n = hw_telemetry_format_admit_diag(NULL, 0, &d);
	printf("C42 saturated admit_diag (v4): %zu bytes\n", n);
	n = hw_telemetry_format_admit_diag(line, sizeof line, &d);
	assert(n < sizeof line && n == strlen(line) && n + 480u < 2303u
		&& n < 1280u); /* main.c's admit_diag line buffer (1280 B, C47) */
	printf("C42 saturated admit_diag: %zu bytes\n", n);
	char row[384];
	struct hw_screen_diag sd = {.up_ms = 5000, .changes = 4, .since_ms = 61000,
		.screen = {"pause", NULL}, .present = {true, false}, .exit_pending = true,
		.world_loaded = true, .prev_screen0 = "ingame"};
	n = hw_telemetry_format_screen_diag(row, sizeof row, &sd);
	const char* want_screen = "{\"event\":\"screen_diag\",\"v\":1,\"up_ms\":5000,\"p0\":\"pause\","
		"\"p1\":\"none\",\"p0_prev\":\"ingame\",\"modal\":false,\"exit_pending\":true,"
		"\"paused\":false,\"world_loaded\":true,\"switch_pending\":false,\"changes\":4,"
		"\"since_ms\":61000}";
	if(strcmp(row, want_screen)) printf("C42 got  %s\nC42 want %s\n", row, want_screen);
	assert(!strcmp(row, want_screen) && n == strlen(want_screen));
	sd.screen[0] = "controller_settings"; sd.screen[1] = "controller_settings";
	sd.present[1] = true; sd.prev_screen0 = "controller_settings";
	memset(&sd.up_ms, 255, sizeof sd.up_ms); sd.changes = sd.since_ms = UINT32_MAX;
	n = hw_telemetry_format_screen_diag(row, sizeof row, &sd);
	assert(n < sizeof row && n == strlen(row));
	printf("C42 saturated screen_diag: %zu bytes\n", n);
	puts("PASS C42 admit_diag/screen_diag row formats");
}

/* C20: actual observer/ring/sender seam used by main's final frame hook. */
static const char* const c20_rows[HW_DIAG_COUNT] = {
	"{\"event\":\"carve_extents\",\"v\":1,\"test\":1}",
	"{\"event\":\"map_overbudget\",\"v\":1,\"test\":1}",
	"{\"event\":\"mem1_churn\",\"v\":2,\"test\":1}",
	"{\"event\":\"memdiag_pool\",\"v\":1,\"test\":1}",
	"{\"event\":\"mem1_holes\",\"v\":1,\"test\":1}",
	"{\"event\":\"admit_diag\",\"v\":1,\"test\":1}",
	"{\"event\":\"screen_diag\",\"v\":1,\"test\":1}",
	"{\"event\":\"ride_refuse\",\"v\":1,\"test\":1}",
	"{\"event\":\"travel_checkpoint\",\"v\":1,\"test\":1}",
#if CW_TEST_PROFILES
	"{\"event\":\"main_wait\",\"v\":1,\"test\":1}",
#endif
	"{\"event\":\"travel_checkpoint\",\"v\":1,\"test\":2}",
	"{\"event\":\"travel_present\",\"v\":1,\"test\":1}"
};
static void c20_begin(void) {
	struct hw_telemetry_config cfg = {.enabled=true, .host="pull", .pull=true,
		.port=39017, .run_id="c20", .profile="perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
}
static void c20_end(void) {
	hw_telemetry_test_async_sender_end(); hw_telemetry_shutdown();
}

/* C42 r2 (Sol R37): SCREEN/ADMIT refilled every second must not starve
 * POOL. Model: 100 ms frames, POOL offered 1 Hz, CHURN/HOLES once a minute,
 * SCREEN (navigation) and optionally ADMIT restaged whenever their mailbox is
 * free. Returns memdiag_pool rows sent in `seconds`. */
static unsigned c42_sched_pool_rows(unsigned seconds, bool screen, bool admit,
	unsigned* screen_rows, unsigned* admit_rows) {
	c20_begin();
	static struct async_wire_capture wire;
	unsigned pool = 0, scr = 0, adm = 0;
	for(uint64_t ms = 0; ms < (uint64_t)seconds * 1000u; ms += 100) {
		unsigned sec = (unsigned)(ms / 1000u);
		if(ms % 1000u == 0) {
			if(!hw_telemetry_diag_pending(HW_DIAG_POOL))
				assert(hw_telemetry_diag_stage(HW_DIAG_POOL, c20_rows[HW_DIAG_POOL]));
			if(sec % 60u == 0) {
				if(!hw_telemetry_diag_pending(HW_DIAG_CHURN))
					assert(hw_telemetry_diag_stage(HW_DIAG_CHURN, c20_rows[HW_DIAG_CHURN]));
				if(!hw_telemetry_diag_pending(HW_DIAG_HOLES))
					assert(hw_telemetry_diag_stage(HW_DIAG_HOLES, c20_rows[HW_DIAG_HOLES]));
			}
			if(screen && !hw_telemetry_diag_pending(HW_DIAG_SCREEN))
				assert(hw_telemetry_diag_stage(HW_DIAG_SCREEN, c20_rows[HW_DIAG_SCREEN]));
		}
		if(admit && !hw_telemetry_diag_pending(HW_DIAG_ADMIT))
			assert(hw_telemetry_diag_stage(HW_DIAG_ADMIT, c20_rows[HW_DIAG_ADMIT]));
		hw_telemetry_test_diag_frame(ms, true);
		memset(&wire, 0, sizeof wire);
		(void)hw_telemetry_test_async_sender_drain(async_wire_send, &wire);
		if(strstr(wire.bytes, "\"event\":\"memdiag_pool\"")) pool++;
		if(strstr(wire.bytes, "\"event\":\"screen_diag\"")) scr++;
		if(strstr(wire.bytes, "\"event\":\"admit_diag\"")) adm++;
	}
	c20_end();
	if(screen_rows) *screen_rows = scr;
	if(admit_rows) *admit_rows = adm;
	return pool;
}
static void test_c42_sched_bounded(void) {
	const unsigned secs = 120;
	unsigned scr = 0, adm = 0;
	unsigned base = c42_sched_pool_rows(secs, false, false, NULL, NULL);
	unsigned nav = c42_sched_pool_rows(secs, true, false, &scr, NULL);
	printf("C42 sched: pool base=%u navigation=%u screen=%u (per %us)\n", base, nav, scr, secs);
	/* SCREEN gets at most one row per HW_DIAG_CAPPED_MS: POOL loses at most that. */
	assert(scr >= 1);
	assert(nav + secs * 1000u / HW_DIAG_CAPPED_MS >= base);
	unsigned storm = c42_sched_pool_rows(secs, true, true, &scr, &adm);
	printf("C42 sched: pool storm=%u screen=%u admit=%u\n", storm, scr, adm);
	assert(adm >= 1 && storm + 2u * secs * 1000u / HW_DIAG_CAPPED_MS >= base);
	puts("PASS C42 bounded diagnostic service (Sol R37 navigation pattern)");
}
static void test_diag_frame_rules(void) {
	c20_begin();
	static struct async_wire_capture wire;
	for(unsigned k=0; k<HW_DIAG_COUNT; k++) assert(hw_telemetry_diag_stage(k,c20_rows[k]));
	/* Main's ordinary frame producers run before its sole diagnostic hook. */
	assert(hw_telemetry_emit_observer("{\"event\":\"first\"}"));
	assert(hw_telemetry_emit_observer("{\"event\":\"second\"}"));
	assert(hw_telemetry_emit_observer("{\"event\":\"last\"}"));
	hw_telemetry_test_diag_frame(0,true);
	assert(hw_telemetry_test_async_sender_drops()==0);
	assert(hw_telemetry_test_diag_waits()==HW_DIAG_COUNT);
	memset(&wire,0,sizeof wire);
	assert(hw_telemetry_test_async_sender_drain(async_wire_send,&wire)==3);
	assert(!strstr(wire.bytes,"memdiag"));
	/* No client means no ring admission and no preconnection storage. */
	hw_telemetry_test_preconnect_reset();
	for(unsigned k=0;k<HW_DIAG_COUNT;k++)
		assert(hw_telemetry_test_preconnect_store_n(c20_rows[k])==0);
	assert(hw_telemetry_test_preconnect_count()==0);
	hw_telemetry_test_diag_frame(1000,false);
	assert(hw_telemetry_test_diag_no_client()==HW_DIAG_COUNT+1);
	assert(!hw_telemetry_test_async_sender_peek());
	/* At most one queued row per frame; high priority alternates fairly. */
	unsigned expected[]={HW_DIAG_MAPOB,HW_DIAG_CARVE,HW_DIAG_TRAVEL_DESTINATION,HW_DIAG_TRAVEL,
#if CW_TEST_PROFILES
		HW_DIAG_MAIN_WAIT,
#endif
		HW_DIAG_PRESENT, /* TRAVEL-FIX; PRESENT-FIX: one mailbox */
		HW_DIAG_ADMIT,HW_DIAG_RIDE,HW_DIAG_CHURN,HW_DIAG_HOLES,
		HW_DIAG_SCREEN,HW_DIAG_POOL};
	_Static_assert(sizeof expected / sizeof expected[0] == HW_DIAG_COUNT, "C42 order");
	for(unsigned i=0;i<HW_DIAG_COUNT;i++) {
		/* PRESENT-FIX: every diagnostic row carries the count of presentation
		 * rows that got no place, as the last key, whatever row it is. */
		hw_present_lost = 4000000000u + i;
		hw_telemetry_test_diag_frame(2000+i*HW_DIAG_PERIOD_MS,true);
		assert(!hw_telemetry_diag_pending(expected[i]));
		memset(&wire,0,sizeof wire);
		assert(hw_telemetry_test_async_sender_drain(async_wire_send,&wire)==1);
		char counters[64];
		snprintf(counters,sizeof counters,"\"diag_no_client\":13,\"present_lost\":%u}",4000000000u+i);
		assert(strstr(wire.bytes,"\"diag_waits\":") && strstr(wire.bytes,counters));
	}
	hw_present_lost = 0;
	assert(hw_telemetry_test_async_sender_drops()==0);
	c20_end();
	/* Explicitly exhibit the remaining cross-frame hazard; a successful
	 * empty-ring admission is NOT a proof about later ordinary producers. */
	c20_begin();
	assert(hw_telemetry_diag_stage(HW_DIAG_POOL,c20_rows[HW_DIAG_POOL]));
	hw_telemetry_test_diag_frame(0,true);
	assert(hw_telemetry_emit_observer("{\"event\":\"next1\"}"));
	assert(hw_telemetry_emit_observer("{\"event\":\"next2\"}"));
	assert(!hw_telemetry_emit_observer("{\"event\":\"next3\"}"));
	assert(hw_telemetry_test_async_sender_drops()==1);
	c20_end();
	puts("PASS C20 real frame-tail/ring/sender: priority, one offer, retained waits, no-client cache exclusion; next-frame hazard reproduced (1 refusal)");
}

/* PRESENT-FIX round 2 (Sol R168): the travel_present row of the LAST
 * checkpoint is refused and the run completes at once. Completion quiesces
 * before the frame-end offer, so no later diagnostic row is sent (POOL stays
 * in its mailbox); the terminal profile_done record must carry the count.
 * Without a loss the record is byte-for-byte the old one. */
static void test_present_lost_reaches_terminal(void) {
	for(unsigned lost=0; lost<2; lost++) {
		c20_begin();
		assert(hw_telemetry_diag_stage(HW_DIAG_POOL,c20_rows[HW_DIAG_POOL]));
		hw_present_lost=lost;
		assert(hw_telemetry_try_emit_profile_done("ok"));
		if(lost) hw_present_lost=3; /* the sender reads the count when it admits the record */
		hw_telemetry_quiesce();
		hw_telemetry_diag_frame_end();
		static struct async_wire_capture wire;
		memset(&wire,0,sizeof wire);
		hw_telemetry_test_completion_pump(0);
		hw_telemetry_test_async_sender_drain(async_wire_send,&wire);
		hw_telemetry_test_completion_pump(1);
		hw_telemetry_test_async_sender_drain(async_wire_send,&wire);
		assert(hw_telemetry_diag_pending(HW_DIAG_POOL) && !strstr(wire.bytes,"memdiag_pool"));
		const char* done=strstr(wire.bytes,"{\"event\":\"profile_done\"");
		assert(done && strstr(done,"\"status\":\"ok\""));
		fputs(done,stdout); fflush(stdout);
		if(lost) assert(strstr(done,"\"completion_deferred\":0,\"completion_refused\":0,\"present_lost\":3}")
			&& "the last overflow reaches the terminal record");
		else assert(strstr(done,"\"completion_deferred\":0,\"completion_refused\":0}")
			&& !strstr(wire.bytes,"present_lost") && "no loss: terminal bytes unchanged");
		hw_present_lost=0;
		c20_end();
	}
	puts("PASS travel_present: a loss on the last checkpoint reaches the PC in profile_done");
}

static void test_diag_graded_identity(void) {
	c20_begin();
	/* COLSEG grow wire expectations; historical shrink/v1 byte and admission
	 * fixtures below stay unchanged. */
	struct hw_column_pool_grow first={.seq=1,.requested_bytes=659712,
		.before_valid=true,.free_bytes_before=12537464,.largest_allocatable_bytes_before=11252160,
		.slabs_before=4,.slabs_after=5,.segments_after=17,.success=true};
	struct hw_column_pool_grow grow={.seq=2,.requested_bytes=659712,
		.before_valid=true,.free_bytes_before=7580520,.largest_allocatable_bytes_before=4578688,
		.slabs_before=5,.slabs_after=6,.segments_after=21,.success=true};
	struct hw_column_pool_shrink shrink={.seq=7,.slab=5,.released_bytes=2638848,
		.slabs_before=6,.slabs_after=5};
	static struct async_wire_capture wire;
	assert(hw_telemetry_emit_observer("{\"event\":\"before\"}"));
	assert(hw_telemetry_emit_column_pool_grow(&first));
	assert(hw_telemetry_emit_column_pool_grow(&grow));
	assert(!hw_telemetry_emit_column_pool_shrink(&shrink));
	assert(hw_telemetry_test_async_sender_drops()==0); /* retained ordinary retry */
	memset(&wire,0,sizeof wire);
	assert(hw_telemetry_test_async_sender_drain(async_wire_send,&wire)==3);
	const char* want="{\"event\":\"before\",\"run_id\":\"c20\"}\n"
		"{\"event\":\"column_pool_grow\",\"seq\":1,\"requested_bytes\":659712,\"before_valid\":true,\"free_bytes_before\":12537464,\"largest_allocatable_bytes_before\":11252160,\"slabs_before\":4,\"slabs_after\":5,\"segments_after\":17,\"success\":true,\"max_physical_request_bytes\":659712,\"total_reservation_bytes\":11215104,\"run_id\":\"c20\"}\n"
		"{\"event\":\"column_pool_grow\",\"seq\":2,\"requested_bytes\":659712,\"before_valid\":true,\"free_bytes_before\":7580520,\"largest_allocatable_bytes_before\":4578688,\"slabs_before\":5,\"slabs_after\":6,\"segments_after\":21,\"success\":true,\"max_physical_request_bytes\":659712,\"total_reservation_bytes\":13853952,\"run_id\":\"c20\"}\n";
	assert(!strcmp(wire.bytes,want));
	assert(hw_telemetry_emit_column_pool_shrink(&shrink)); /* retained head */
	memset(&wire,0,sizeof wire);
	assert(hw_telemetry_test_async_sender_drain(async_wire_send,&wire)==1);
	assert(!strcmp(wire.bytes,"{\"event\":\"column_pool_shrink\",\"seq\":7,\"slab\":5,\"released_bytes\":2638848,\"slabs_before\":6,\"slabs_after\":5,\"run_id\":\"c20\"}\n"));
	struct mem1_churn rows[MEM1_CHURN_SITES]={0}; uint32_t nbt[2]={12,13};
	char v1[900];
	hw_telemetry_format_mem1_churn(v1,sizeof v1,60000,15,rows,nbt);
	const char* old="{\"event\":\"mem1_churn\",\"v\":1,\"up_ms\":60000,\"prior_emit_us_max\":15,\"sites\":{\"chunk\":[0,0,0],\"region\":[0,0,0],\"publication\":[0,0,0],\"entity_index\":[0,0,0],\"record\":[0,0,0],\"io\":[0,0,0],\"mesh\":[0,0,0]},\"nbt_parse\":[12,13]}";
	assert(!strcmp(v1,old));
	c20_end();
	puts("PASS C20 f4a833afb event-sequence golden: exact grow/shrink/v1 bytes and original retained ordinary admission");
}

/* Tape pattern reconstructed offline from observed row timestamps and order.
 * Real ring and sender_drain_one, same fixed per-second service budgets as
 * test_sender_starvation_heartbeat_priority (5/s and 1/s), plus 10ms service
 * from test_bounded_send_deadline_keeps_heartbeat_alive. No socket-time claim. */
static void test_diag_tape(const char* path) {
    unsigned failures=0;
	unsigned budget_ms[]={10,200,1000};
	for(unsigned b=0;b<3;b++) for(unsigned phase=0;phase<4;phase++) {
		unsigned drops[2]={0},sent_diag=0,holes_due=0,holes_staged=0,holes_sent=0,holes_bypassed=0;
		for(unsigned enabled=0;enabled<2;enabled++) {
			c20_begin();
			FILE* f=fopen(path,"r"); assert(f);
			unsigned long long event_ms; char kind; char row[CW_TEL_LINE];
			bool more=fscanf(f,"%llu %c ",&event_ms,&kind)==2;
			if(more) assert(fgets(row,sizeof row,f));
			uint64_t next_drain=phase*4, next_frame=phase*4, next_pool=phase*4;
			for(uint64_t ms=0; more || ms<next_pool+2000; ms++) {
				while(more && event_ms<=ms) {
					row[strcspn(row,"\r\n")]=0;
					if(kind=='H') { struct hw_telemetry_heartbeat hb={0}; hw_telemetry_emit_heartbeat(&hb); }
					else if(kind=='F') (void)hw_telemetry_test_async_sender_publish(row);
					else if(kind=='R') (void)hw_telemetry_emit_observer_retry(row);
					else (void)hw_telemetry_emit_observer(row);
					more=fscanf(f,"%llu %c ",&event_ms,&kind)==2;
					if(more) assert(fgets(row,sizeof row,f));
				}
				if(ms==next_pool && more) {
					if(enabled) for(unsigned k=0;k<HW_DIAG_COUNT;k++) {
						/* Offered supply: pool 1Hz, churn + MEM1HOLES 1/min, failures 1/7s,
						 * MAPOB 1/11s. Already pending samples remain intact. */
						unsigned sec=(unsigned)(ms/1000);
						if(k==HW_DIAG_HOLES && sec%60==0) holes_due++; /* even if still pending */
							if((k==HW_DIAG_POOL || ((k==HW_DIAG_CHURN || k==HW_DIAG_HOLES) && sec%60==0)
							|| (k==HW_DIAG_CARVE && sec%7==0) || (k==HW_DIAG_MAPOB && sec%11==0))
							&& !hw_telemetry_diag_pending(k)) {
							assert(hw_telemetry_diag_stage(k,c20_rows[k]));
							if(k==HW_DIAG_HOLES) holes_staged++;
						}
					}
					next_pool+=1000;
				}
				if(ms==next_frame) {
					if(enabled) {
						bool holes_before=hw_telemetry_diag_pending(HW_DIAG_HOLES);
						bool pool_before=hw_telemetry_diag_pending(HW_DIAG_POOL);
						hw_telemetry_test_diag_frame(ms,true);
						/* R17: POOL may never be sent past a waiting HOLES row. */
						if(holes_before && pool_before && hw_telemetry_diag_pending(HW_DIAG_HOLES)
						   && !hw_telemetry_diag_pending(HW_DIAG_POOL)) holes_bypassed++;
					}
					next_frame+=16;
				}
				if(ms==next_drain) {
					static struct async_wire_capture wire;
					memset(&wire,0,sizeof wire);
					(void)hw_telemetry_test_async_sender_drain_n(async_wire_send,&wire,1);
					if(strstr(wire.bytes,"\"test\":1")) sent_diag++;
					if(strstr(wire.bytes,"\"mem1_holes\"")) holes_sent++;					next_drain+=budget_ms[b];
				}
				if(!more && ms>=next_pool+2000) break;
			}
			fclose(f);drops[enabled]=hw_telemetry_test_async_sender_drops();c20_end();
		}
		printf("C20 MODEL %s service_ms=%u phase_ms=%u baseline_refused=%u diagnostic_refused=%u diagnostic_sent=%u period_ms=%u mem1_holes_due=%u mem1_holes_staged=%u mem1_holes_sent=%u mem1_holes_bypassed_by_pool=%u\n",
			path,budget_ms[b],phase*4,drops[0],drops[1],sent_diag,HW_DIAG_PERIOD_MS,
			holes_due,holes_staged,holes_sent,holes_bypassed);
		if(drops[1]>drops[0]) failures++;
		/* R16/R17: the 1 Hz pool sample never starves MEM1HOLES. When the
		 * urgent carve/MAPOB rows use every offer, HOLES waits by
		 * C20's priority design; due vs sent above shows that cost. */
		if(holes_bypassed) failures++;
	}
    assert(!failures);
}

/* MEM1HOLES: formatter shape, pin ordering (by hole bytes, largest first,
 * walk tables untouched), invalid rows carry identity and no walk fields,
 * and the line fits MEM1_HOLES_LINE_SIZE with maximal identity strings. */
static void test_mem1_holes_format(void) {
	struct mem1_holes w;
	memset(&w, 0, sizeof w);
	w.chunks = 9; w.used_chunks = 6; w.used_bytes = 5000; w.free_chunks = 3;
	w.free_bytes = 216; w.top_addr = 0x80600000u; w.top_bytes = 4096;
	w.below_top_addr = 0x805fffe0u; w.below_top_bytes = 32;
	w.big_count = 2;
	w.big[0] = (struct mem1_hole){0x80500020u, 64, 32, 48};
	w.big[1] = (struct mem1_hole){0x80500090u, 128, 48, 48};
	w.above_count = 3;
	w.above[0] = (struct mem1_pin){48, 2, 192};
	w.above[1] = (struct mem1_pin){32, 1, 24};
	w.above[2] = (struct mem1_pin){4096, 1, 500};
	w.below_count = 1; w.below[0] = (struct mem1_pin){32, 1, 64};
	w.above_other[0] = 2; w.above_other[1] = 40;
	uint32_t sizes[MEM1_SIZES] = {3000, 300, 2000, 4096, 4228, 24};
	uint32_t owners[4] = {1, 2, 3, 4};
	struct hw_mem1_holes_row r = {.up_ms = 60000, .valid = true, .walk_us = 900,
		.prior_emit_us_max = 1000, .skipped = 1, .walk = &w, .sizes = sizes,
		.owner_bytes = owners};
	char line[MEM1_HOLES_LINE_SIZE];
	size_t n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
	assert(n < sizeof line && strlen(line) == n);
	assert(strstr(line, "{\"event\":\"mem1_holes\",\"v\":1,\"profile\":\"far_walk_6m\",\"build_id\":\"b4\",\"up_ms\":60000,\"valid\":1,\"walk_us\":900,\"prior_emit_us_max\":1000,\"skipped\":1,\"chunks\":9,\"partial\":0,") == line);
	assert(strstr(line, "\"top\":[2153775104,4096],\"below_top\":[2153775072,32]"));
	assert(strstr(line, "\"big\":[[2152726560,64,32,48],[2152726672,128,48,48]]"));
	assert(strstr(line, "\"pin_above\":[[4096,1,500],[48,2,192],[32,1,24]],\"pin_above_other\":[2,40]"));
	assert(strstr(line, "\"pin_below\":[[32,1,64]],\"pin_below_other\":[0,0]"));
	assert(strstr(line, "\"sizes\":[3000,300,2000,4096,4228,24],\"owner_bytes\":[1,2,3,4]}"));
	uint32_t shell[4] = {33, 1043, 13, 0};
	r.shell = shell;
	n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
	assert(n < sizeof line && strstr(line, "\"owner_bytes\":[1,2,3,4],\"shell\":[33,1043,13,0]}"));
    uint32_t scratch[6] = {256, 0, 0, 0, 4, 64};
    r.nbt_scratch = scratch;
    n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
    assert(n < sizeof line && strstr(line, "\"shell\":[33,1043,13,0],\"nbt_scratch\":[256,0,0,0,4,64]}"));
    r.shell = NULL;
    n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
    assert(n < sizeof line && strstr(line, "\"owner_bytes\":[1,2,3,4],\"nbt_scratch\":[256,0,0,0,4,64]}"));
    /* C27 FILEBUF: appended last; the rows before it stay byte-identical. */
    uint32_t filebuf[5] = {4096, 0, 16, 19, 20};
    r.nbt_scratch = scratch; r.filebuf = filebuf;
    n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
    assert(n < sizeof line && strstr(line, "\"owner_bytes\":[1,2,3,4],\"nbt_scratch\":[256,0,0,0,4,64],\"filebuf\":[4096,0,16,19,20]}"));
    r.filebuf = NULL;
    r.nbt_scratch = NULL;
    n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
    assert(!strstr(line, "nbt_scratch"));
	assert(w.above[0].bytes == 48 && w.above[2].bytes == 4096);
	r.valid = false;
	n = hw_telemetry_format_mem1_holes(line, sizeof line, "far_walk_6m", "b4", &r);
	assert(n < sizeof line && strstr(line, "\"valid\":0") && !strstr(line, "\"big\"")
	       && !strstr(line, "pin_above") && strstr(line, "\"sizes\":["));
	/* Worst case: full tables/bigs, 10-digit values, maximal identity lengths. */
	char prof[32], build[128];
	memset(prof, 'p', sizeof prof - 1); prof[sizeof prof - 1] = 0;
	memset(build, 'b', sizeof build - 1); build[sizeof build - 1] = 0;
	w.big_count = MEM1_HOLES_BIG; w.above_count = w.below_count = MEM1_HOLES_TABLE;
	for(unsigned i = 0; i < MEM1_HOLES_BIG; i++)
		w.big[i] = (struct mem1_hole){4000000000u, 4000000000u, 4000000000u, 4000000000u};
	for(unsigned i = 0; i < MEM1_HOLES_TABLE; i++)
		w.above[i] = w.below[i] = (struct mem1_pin){4000000000u, 4000000000u, 4000000000u - i};
	for(unsigned i = 0; i < MEM1_SIZES; i++) sizes[i] = 4000000000u;
    for(unsigned i = 0; i < 4; i++) shell[i] = 4000000000u;
    for(unsigned i = 0; i < 6; i++) scratch[i] = 4000000000u;
    for(unsigned i = 0; i < 5; i++) filebuf[i] = 4000000000u;
    r.shell = shell; r.nbt_scratch = scratch; r.filebuf = filebuf;
	r.valid = true; r.up_ms = 18446744073709551615ull;
	n = hw_telemetry_format_mem1_holes(line, sizeof line, prof, build, &r);
	assert(n < sizeof line);
	printf("ok   mem1_holes format (worst-case line %zu of %u bytes)\n", n, MEM1_HOLES_LINE_SIZE);
}

/* ---- C79 VEH-TELROWS --------------------------------------------------- */
#include "../source/platform/map_overbudget.h"
#include "../source/platform/mem2_memdiag.h"
#include "../source/network/ride_refuse_diag.h"

/* Strict JSON scan: one complete value, and no object repeats a key (the
 * vehicle collector's rule: "vehicle_schema: duplicate JSON key run_id"). */
static const char* c79_ws(const char* p) {
	while(*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
	return p;
}
static const char* c79_str(const char* p, const char** s, size_t* n) {
	if(*p != '"') return NULL;
	const char* b = ++p;
	while(*p && *p != '"') {
		if((unsigned char)*p < 0x20) return NULL;
		if(*p == '\\') { if(!p[1]) return NULL; p += 2; } else p++;
	}
	if(*p != '"') return NULL;
	if(s) { *s = b; *n = (size_t)(p - b); }
	return p + 1;
}
static const char* c79_value(const char* p, const char** dup);
static const char* c79_object(const char* p, const char** dup) {
	const char* keys[256]; size_t lens[256]; unsigned nk = 0;
	p = c79_ws(p + 1);
	if(*p == '}') return p + 1;
	for(;;) {
		const char* k; size_t kn;
		p = c79_str(c79_ws(p), &k, &kn);
		if(!p || nk == 256) return NULL;
		for(unsigned i = 0; i < nk; i++)
			if(lens[i] == kn && !memcmp(keys[i], k, kn)) { *dup = k; return NULL; }
		keys[nk] = k; lens[nk++] = kn;
		p = c79_ws(p);
		if(*p != ':') return NULL;
		if(!(p = c79_value(p + 1, dup))) return NULL;
		p = c79_ws(p);
		if(*p == ',') { p++; continue; }
		return *p == '}' ? p + 1 : NULL;
	}
}
static const char* c79_value(const char* p, const char** dup) {
	p = c79_ws(p);
	if(*p == '{') return c79_object(p, dup);
	if(*p == '"') return c79_str(p, NULL, NULL);
	if(*p == '[') {
		p = c79_ws(p + 1);
		if(*p == ']') return p + 1;
		for(;;) {
			if(!(p = c79_value(p, dup))) return NULL;
			p = c79_ws(p);
			if(*p == ',') { p++; continue; }
			return *p == ']' ? p + 1 : NULL;
		}
	}
	if(!strncmp(p, "true", 4)) return p + 4;
	if(!strncmp(p, "false", 5)) return p + 5;
	if(!strncmp(p, "null", 4)) return p + 4;
	const char* b = p;
	while(*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'
		  || (*p >= '0' && *p <= '9')) p++;
	return p > b ? p : NULL;
}
static void c79_assert_unique(const char* line) {
	const char* dup = NULL;
	const char* end = c79_value(line, &dup);
	if(!end || *c79_ws(end)) {
		const char* q = dup ? dup : line;
		printf("C79 INVALID row (%s %.24s): %.160s\n",
			dup ? "duplicate key" : "not one JSON value", q, line);
	}
	assert(end && !*c79_ws(end) && "every wire row is one JSON object with unique keys");
}

/* C79 golden: the base code's wire bytes (merge/C79-R2-golden.log). */
/* PAYLOADS-TELEMETRY: re-pin wire hashes for the added wpay field. */
#define C79_GOLDEN_HB 0x83bd190e6c413f1eull
#define C79_GOLDEN_PS 0x084d9e662cac7c42ull
#define C79_GOLDEN_SP 0x4a019fbfb766266cull
#define C79_GOLDEN_FI 0xcd13f048ee9510b4ull
/* Wire sink: splits the sender's framed bytes into rows, checks each row is
 * single-key JSON, classifies it and hashes every wire byte (FNV-1a 64). */
struct c79_wire {
	char buf[20000]; size_t len;
	unsigned rows, hb, freeze, cc, uw, rpc, done, after_done;
	uint64_t hash;
	uint64_t cc_up_ms[64]; unsigned cc_n;
	char names_row[512];
	char kinds[2048];
};
static void c79_row(struct c79_wire* w, const char* row) {
	if(!*row) return;
	c79_assert_unique(row);
	w->rows++;
	if(w->done) w->after_done++;
	char k = '.';
	if(strstr(row, "{\"event\":\"heartbeat\",") == row) { w->hb++; k = 'H'; }
	else if(strstr(row, "{\"event\":\"freeze_diag\",") == row) { w->freeze++; k = 'F'; }
	else if(strstr(row, "{\"event\":\"chunk_cost\",") == row) {
		w->cc++; k = 'C';
		const char* u = strstr(row, "\"up_ms\":");
		if(u && w->cc_n < 64) w->cc_up_ms[w->cc_n++] = strtoull(u + 8, NULL, 10);
	}
	else if(strstr(row, "{\"event\":\"update_worst\",") == row) { w->uw++; k = 'U'; }
	else if(strstr(row, "{\"event\":\"rpc_watch\",") == row) { w->rpc++; k = 'R'; }
	else if(strstr(row, "{\"event\":\"profile_done\",") == row) { w->done++; k = 'D'; }
	else if(strstr(row, "{\"event\":\"mem2_census\",") == row) k = 'M';
	else if(strstr(row, "{\"event\":\"tel_drop_names\",") == row) {
		k = 'N';
		snprintf(w->names_row, sizeof w->names_row, "%.511s", row);
	}
	size_t n = strlen(w->kinds);
	if(n + 1 < sizeof w->kinds) { w->kinds[n] = k; w->kinds[n + 1] = 0; }
}
static int c79_send(const char* data, size_t len, void* user) {
	struct c79_wire* w = user;
	if(!w->hash) w->hash = 1469598103934665603ull;
	for(size_t i = 0; i < len; i++) {
		w->hash = (w->hash ^ (unsigned char)data[i]) * 1099511628211ull;
		if(data[i] == '\n') {
			w->buf[w->len] = 0;
			c79_row(w, w->buf);
			w->len = 0;
			continue;
		}
		assert(w->len + 1 < sizeof w->buf);
		w->buf[w->len++] = data[i];
	}
	return (int)len;
}
static uint64_t c79_now_us;
static uint64_t c79_clock(void* user) { (void)user; return c79_now_us; }

/* ---- the ring model ------------------------------------------------------
 * Real ring, admission, heartbeat lane, retained completion and sender drain;
 * main's real heartbeat-block calls (hw_telemetry_emit_heartbeat_observer for
 * freeze_diag/rpc_watch, the heartbeat's chunk_cost/update_worst step, the
 * heartbeat itself, the retrying tel_drop_names) and main's frame tail
 * (hw_telemetry_diag_frame_end). One main frame = 40 ms; between two frames
 * the sender sends at most TWO records (none while it is marked busy). */
/* Sum of every count in the tel_drop_names table (the full table). */
static unsigned c79_named_drops(char* out, size_t cap) {
	uint32_t seen = 0;
	if(!hw_telemetry_drop_names_line(out, cap, &seen)) { out[0] = 0; return 0; }
	unsigned sum = 0;
	for(const char* p = strstr(out, "\"names\":{"); p && (p = strstr(p, "\":")); p += 2)
		sum += (unsigned)strtoul(p + 2, NULL, 10);
	return sum;
}
struct c79_model {
	char names[400];
	unsigned named;
	struct c79_wire w;
	uint32_t names_seen, at;
	unsigned frame, queue_frames, queue_frames_max;
	uint32_t drops_at_hb[64];
};
static struct c79_model c79m;
static void c79_frame(bool drain) {
	hw_telemetry_diag_frame_end();
	if(!hw_telemetry_hb_diag_drained()) {
		if(++c79m.queue_frames > c79m.queue_frames_max)
			c79m.queue_frames_max = c79m.queue_frames;
	} else c79m.queue_frames = 0;
	if(drain) (void)hw_telemetry_test_async_sender_drain_n(c79_send, &c79m.w, 2);
	c79_now_us += 40000u;
	c79m.frame++;
}
static void c79_obs(const char* event, unsigned n) {
	char line[160];
	snprintf(line, sizeof line, "{\"event\":\"%s\",\"n\":%u}", event, n);
	(void)hw_telemetry_emit_observer(line);
}
static void c79_retry(const char* event, unsigned n) {
	char line[160];
	snprintf(line, sizeof line, "{\"event\":\"%s\",\"n\":%u}", event, n);
	(void)hw_telemetry_emit_observer_retry(line);
}
/* main.c heartbeat block order: freeze_diag, emit_hw_heartbeat (heap_probe
 * minute step, chunk_cost/update_worst, the heartbeat), rpc_watch, names. */
static void c79_burst(unsigned b, bool slow_window) {
	if(slow_window) worst_window(&c79m.at, 60000, HW_US_SAVE_LOOP, 0);
	char line[160];
	snprintf(line, sizeof line, "{\"event\":\"freeze_diag\",\"build_id\":\"b44\",\"v\":1,\"tick\":%u}", b);
	(void)hw_telemetry_emit_heartbeat_observer(line, true);
	hw_telemetry_test_chunk_cost_heartbeat("b44");
	struct hw_telemetry_heartbeat hb = {.tick = b};
	if(b < 64) c79m.drops_at_hb[b] = hw_telemetry_test_async_sender_drops();
	hw_telemetry_emit_heartbeat(&hb);
	snprintf(line, sizeof line, "{\"event\":\"rpc_watch\",\"build_id\":\"b44\",\"active\":0,\"tick\":%u}", b);
	(void)hw_telemetry_emit_heartbeat_observer(line, false);
	char dl[400];
	uint32_t before = c79m.names_seen;
	if(hw_telemetry_drop_names_line(dl, sizeof dl, &c79m.names_seen)
	   && !hw_telemetry_emit_observer_retry(dl)) c79m.names_seen = before;
}
/* update_worst due (a new slow update window) on the beats where the b44_pig2
 * tape shows one (ticks 2, 4, 5 of 0-6), repeated; `every` forces all. */
static bool c79_uw_due(unsigned b, bool every) {
	static const bool tape[6] = {false, false, true, false, true, true};
	return every || tape[b % 6];
}
struct c79_scn {
	const char* profile;
	bool po1;        /* b44_po1 (piston) tape between HB0 and HB1 */
	unsigned beats;
	bool every_uw;   /* stress: a slow window on every beat */
	unsigned traffic; /* retrying observer rows offered EVERY frame (fairness) */
	bool done;       /* completion, with extra traffic in the final frame */
};
/* Boot + the first two heartbeats replay b44_cart2 / b44_pig2
 * telemetry-wire.bin rows 0-17 in their order and lanes (both tapes are
 * identical there): boot (normal lane), heap_probe + mem1_churn v1 (emit_boot
 * -> emit_heap_probe), backdrop_png_load, audio_load (observers); the HB0
 * burst while audio_load is still in the sender (the tapes' HB2 tel_qmax 4,
 * tel_smax_us 113 ms: the sender owns its slot until the send returns); then
 * audio_deferred_scan (observer), save_path_io load_begin / level_load_end /
 * level_save_end / region_stat (C78 retrying summaries), vehicle_smoke
 * run_start / phase_begin (O22 retrying rows), then HB1. Frame grouping is
 * inferred (the tapes carry no frame numbers); the base code reproduces the
 * tapes' HB2 tel_drop 1 / tel_qmax 4 with it. */
static uint32_t c79_run(const struct c79_scn* s, unsigned* qmax) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "b44_pig2_s12345",
		.profile = s->profile};
	memset(&c79m, 0, sizeof c79m);
	c79m.at = 100;
	c79_now_us = 7000000000ull;
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_stage_clock(c79_clock, NULL);
	hw_telemetry_test_async_sender_begin();
	hw_update_reset();
	unsigned traffic_n = 0;
	/* boot */
	assert(hw_telemetry_test_async_sender_publish(
		"{\"event\":\"boot\",\"run_id\":\"b44_pig2_s12345\",\"profile\":\"x\"}"));
	(void)hw_telemetry_test_hb_diag_send_raw("{\"event\":\"heap_probe\",\"run_id\":\"b44_pig2_s12345\",\"up_ms\":1}");
	(void)hw_telemetry_test_hb_diag_send_raw("{\"event\":\"mem1_churn\",\"v\":1,\"up_ms\":1}");
	c79_frame(true);
	c79_obs("backdrop_png_load", 0); c79_frame(true);
	c79_obs("audio_load", 0); c79_frame(false); /* audio_load in flight */
	for(unsigned b = 0; b < s->beats; b++) {
		c79_burst(b, b > 0 && c79_uw_due(b, s->every_uw));
		for(unsigned f = 0; f < 25; f++) {
			if(b == 0 && s->po1) switch(f) {
				/* b44_po1 rows 8-12 */
				case 1: {
					static struct mem1_churn ch[MEM1_CHURN_SITES];
					static char row[900];
					uint32_t nb[2] = {0, 0}, ho[5] = {0}, hb5[5] = {0};
					assert(hw_telemetry_format_mem1_churn_v2(row, sizeof row, 1, 0, ch, nb, 0,
						true, ho, hb5) < sizeof row);
					(void)hw_telemetry_diag_stage(HW_DIAG_CHURN, row);
					break;
				}
				case 2: c79_retry("split_offer_piston.phase", 0); break;
				case 3: c79_obs("audio_deferred_scan", 0); break;
				case 4: c79_retry("save_path_io_load_begin", 0); break;
				case 5: c79_retry("save_path_io_level_load_end", 0); break;
				default: break;
			} else if(b == 0) switch(f) {
				case 1: c79_obs("audio_deferred_scan", 0); break;
				case 2: c79_retry("save_path_io_load_begin", 0); break;
				case 3: c79_retry("vehicle_smoke.run_start", 0); break;
				case 4: c79_retry("vehicle_smoke.phase_begin", 0); break;
				case 5: c79_retry("save_path_io_level_load_end", 0); break;
				case 6: c79_retry("save_path_io_level_save_end", 0); break;
				case 7: c79_retry("save_path_io_region_stat", 0); break;
				default: break;
			}
			for(unsigned t = 0; t < s->traffic; t++)
				c79_retry("vehicle_smoke.traffic", traffic_n++);
			c79_frame(true);
		}
	}
	if(s->done) {
		/* main's frame: regular heartbeat block, other producers, then the
		 * vehicle completion arm (final heartbeat, profile_done once the
		 * heartbeat-diagnostic queue drained). */
		c79_burst(s->beats, true);
		/* A non-retrying observer first: three retrying rows fill the three
		 * observer slots, after which ANY observer is refused, with or
		 * without C79 (base code identical). */
		c79_obs("region_journal", 0);
		for(unsigned i = 0; i < 3; i++) c79_retry("vehicle_smoke.action_result", i);
		c79_now_us += 1000000u; /* the final heartbeat is due 1 s later */
		worst_window(&c79m.at, 60000, HW_US_SAVE_LOOP, 0);
		hw_telemetry_test_chunk_cost_heartbeat("b44");
		struct hw_telemetry_heartbeat hb = {.tick = s->beats + 1};
		hw_telemetry_emit_heartbeat(&hb);
		unsigned waited = 0;
		while(!hw_telemetry_hb_diag_drained()) {
			c79_retry("vehicle_smoke.tail", waited);
			c79_frame(true);
			assert(++waited < 200 && "queue drains while the sender runs");
		}
		hw_telemetry_emit_profile_done("ok");
	}
	for(unsigned f = 0; f < 8; f++) c79_frame(true);
	(void)hw_telemetry_test_async_sender_drain(c79_send, &c79m.w);
	uint32_t drops = hw_telemetry_test_async_sender_drops();
	struct hw_telemetry_sender_stats st;
	hw_telemetry_sender_stats_take(&st);
	*qmax = st.occupancy_max;
	c79m.named = c79_named_drops(c79m.names, sizeof c79m.names);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	hw_telemetry_shutdown();
	return drops;
}

/* A: every mailbox row kind through the REAL retained mailbox
 * (hw_telemetry_diag_stage -> the frame offer -> observer packet -> sender),
 * plus the heartbeat-block rows through their real paths on the vehicle
 * profile. b44_vdiag1/b44_pig2: mem1_holes carried run_id twice. */
static unsigned c79_drain_rows(struct c79_wire* w) {
	unsigned before = w->rows;
	(void)hw_telemetry_test_async_sender_drain(c79_send, w);
	return w->rows - before;
}
static void c79_mailbox(enum hw_tel_diag_kind kind, const char* row, uint64_t* ms,
	struct c79_wire* w) {
	assert(hw_telemetry_diag_stage(kind, row));
	for(unsigned i = 0; i < 16 && hw_telemetry_diag_pending(kind); i++) {
		*ms += HW_DIAG_PERIOD_MS;
		hw_telemetry_test_diag_frame(*ms, true);
	}
	assert(!hw_telemetry_diag_pending(kind));
	assert(c79_drain_rows(w) == 1);
}
static void test_c79_rows_single_keys(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "b44_vdiag1_s1",
		.profile = "host_vehicle_smoke_8m"};
	static struct c79_wire w;
	memset(&w, 0, sizeof w);
	c79_now_us = 9000000000ull;
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_stage_clock(c79_clock, NULL);
	hw_telemetry_test_async_sender_begin();
	static char line[16384];
	uint64_t ms = 0;
	unsigned checked = 0;
	struct mem1_holes walk;
	memset(&walk, 0, sizeof walk);
	walk.chunks = 3; walk.big_count = 1;
	walk.big[0] = (struct mem1_hole){0x80500020u, 64, 32, 48};
	walk.above_count = 1; walk.above[0] = (struct mem1_pin){48, 2, 192};
	uint32_t sizes[MEM1_SIZES] = {0}, owners[4] = {1, 2, 3, 4}, shell[4] = {33, 1043, 13, 0};
	uint32_t scratch[6] = {256, 0, 0, 0, 4, 64}, filebuf[5] = {4096, 0, 16, 19, 20};
	struct hw_mem1_holes_row hr = {.up_ms = 60000, .valid = true, .walk = &walk,
		.sizes = sizes, .owner_bytes = owners, .shell = shell,
		.nbt_scratch = scratch, .filebuf = filebuf};
	assert(hw_telemetry_format_mem1_holes(line, sizeof line, "host_vehicle_smoke_8m",
		"b44", &hr) < sizeof line);
	c79_mailbox(HW_DIAG_HOLES, line, &ms, &w); checked++;
	static struct memdiag_carve carve;
	memset(&carve, 0, sizeof carve);
	assert(hw_telemetry_format_carve_extents(line, sizeof line, &carve) < sizeof line);
	c79_mailbox(HW_DIAG_CARVE, line, &ms, &w); checked++;
	struct hw_memdiag_pool pool;
	memset(&pool, 0, sizeof pool); pool.slabs = 2;
	assert(hw_telemetry_format_memdiag_pool(line, sizeof line, &pool) < sizeof line);
	c79_mailbox(HW_DIAG_POOL, line, &ms, &w); checked++;
	struct mem1_churn rows[MEM1_CHURN_SITES];
	memset(rows, 0, sizeof rows);
	uint32_t nbt[2] = {1, 2}, holes[5] = {1, 2, 3, 4, 5}, hole_bytes[5] = {6, 7, 8, 9, 10};
	assert(hw_telemetry_format_mem1_churn_v2(line, sizeof line, 1000, 5, rows, nbt, 3,
		true, holes, hole_bytes) < sizeof line);
	c79_mailbox(HW_DIAG_CHURN, line, &ms, &w); checked++;
	struct hw_admit_diag ad;
	memset(&ad, 0, sizeof ad);
	assert(hw_telemetry_format_admit_diag(line, sizeof line, &ad) < sizeof line);
	c79_mailbox(HW_DIAG_ADMIT, line, &ms, &w); checked++;
	struct hw_screen_diag sd = {.up_ms = 1, .screen = {"ingame", "ingame"},
		.present = {true, false}, .prev_screen0 = "select_world"};
	assert(hw_telemetry_format_screen_diag(line, sizeof line, &sd) < sizeof line);
	c79_mailbox(HW_DIAG_SCREEN, line, &ms, &w); checked++;
	static struct map_overbudget mob;
	memset(&mob, 0, sizeof mob);
	assert(hw_telemetry_format_map_overbudget(line, sizeof line, &mob) < sizeof line);
	c79_mailbox(HW_DIAG_MAPOB, line, &ms, &w); checked++;
	struct ride_refuse_rec rr;
	memset(&rr, 0, sizeof rr);
	rr.since_dismount = -1; rr.dist2 = 1.0f; rr.actor = RRW_HOST;
	assert(ride_refuse_format(line, sizeof line, 1, &rr) < sizeof line);
	c79_mailbox(HW_DIAG_RIDE, line, &ms, &w); checked++;
	/* Heartbeat-block rows on this profile: retained queue -> frame tail. */
	hw_update_reset();
	uint32_t at = 100;
	worst_window(&at, 60000, HW_US_SAVE_LOOP, 0);
	(void)hw_telemetry_emit_heartbeat_observer(
		"{\"event\":\"freeze_diag\",\"build_id\":\"b44\",\"v\":1,\"tick\":0}", true);
	hw_telemetry_test_chunk_cost_heartbeat("b44");
	struct hw_heap_probe hp;
	memset(&hp, 0, sizeof hp);
	assert(hw_telemetry_format_heap_probe(line, sizeof line, "b44_vdiag1_s1",
		"host_vehicle_smoke_8m", "b44", &hp) < sizeof line);
	(void)hw_telemetry_test_hb_diag_send_raw(line);
	assert(hw_telemetry_format_mem1_churn(line, 900, 1000, 5, rows, nbt) < 900);
	(void)hw_telemetry_test_hb_diag_send_raw(line);
	(void)hw_telemetry_emit_heartbeat_observer(
		"{\"event\":\"rpc_watch\",\"build_id\":\"b44\",\"active\":0}", false);
	for(unsigned f = 0; f < 32 && !hw_telemetry_hb_diag_drained(); f++) {
		hw_telemetry_diag_frame_end();
		c79_now_us += 40000u;
		checked += c79_drain_rows(&w);
	}
	assert(hw_telemetry_hb_diag_drained());
	assert(w.freeze == 1 && w.cc == 1 && w.uw == 1 && w.rpc == 1);
	assert(checked == 14 && w.rows == 14);
	assert(hw_telemetry_test_async_sender_drops() == 0);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	hw_telemetry_shutdown();
	printf("PASS C79 A: %u rows (8 mailbox kinds via the retained mailbox, 6 heartbeat-"
		"block rows via their real paths) are single-key JSON; mem1_holes has one run_id\n",
		checked);
}

/* R88 failure paths on a strict profile: every abandoned or refused row is
 * counted AND named; completion never waits for ever. */
static void c79_fill_fifo(void) {
	for(unsigned i = 0; i < 3; i++) c79_retry("vehicle_smoke.blocker", i);
}
static void c79_strict_begin(void) {
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "c79_r3",
		.profile = "host_vehicle_smoke_8m"};
	memset(&c79m, 0, sizeof c79m);
	c79_now_us = 7000000000ull;
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_set_stage_clock(c79_clock, NULL);
	hw_telemetry_test_async_sender_begin();
	hw_update_reset();
	c79m.at = 100;
}
static void c79_strict_end(void) {
	hw_telemetry_test_async_sender_end();
	hw_telemetry_test_set_stage_clock(NULL, NULL);
	hw_telemetry_shutdown();
}
/* C79-NAMES r2: one trace-file owner (the sender), names appended after the
 * first-stop evidence in either order, every write failure named in the
 * status, and a bounded wait when the sender never answers. */
static const char* c79n_quiesce_fail(bool step) {
	c79_strict_begin();
	c79_fill_fifo();
	c79_burst(0, true);
	hw_telemetry_quiesce();
	const char* why = hw_telemetry_hb_diag_completion();
	assert(why && !*why);
	if(step) hw_telemetry_test_sender_names_step();
	unsigned frames = 0;
	while(!*(why = hw_telemetry_hb_diag_completion())) {
		c79_now_us += 40000u;
		assert(++frames <= 26 && "completion stays responsive and bounded");
	}
	return why;
}
static void test_c79n_trace_owner(void) {
	static const char names_line[] = "run=c79_r3 reason=hb_diag_quiesced dropped=4 "
		"{\"event\":\"tel_drop_names\",\"names\":{\"freeze_diag\":1,\"chunk_cost\":1,"
		"\"update_worst\":1,\"rpc_watch\":1}}\n";
	/* first-stop, then names: appended, the first-stop line intact */
	c79_strict_begin();
	hw_telemetry_test_trace_stop_quiesce();
	char first[512];
	snprintf(first, sizeof first, "%s", hw_telemetry_test_tel_trace_file());
	c79_fill_fifo();
	c79_burst(0, true);
	hw_telemetry_quiesce();
	assert(!*hw_telemetry_hb_diag_completion());
	hw_telemetry_test_sender_names_step();
	const char* why = hw_telemetry_hb_diag_completion();
	const char* file = hw_telemetry_test_tel_trace_file();
	printf("C79N2 first-stop then names: status=%s file=%s", why, file);
	assert(!strcmp(why, "hb_diag_quiesced") && !strncmp(first, "run=c79_r3 reason=2 ", 20));
	assert(strlen(file) == strlen(first) + strlen(names_line)
		&& !strncmp(file, first, strlen(first)) && !strcmp(file + strlen(first), names_line));
	c79_strict_end();
	/* names, then a later first-stop: appended after the committed names
	 * line (r3: never truncated), both lines intact */
	why = c79n_quiesce_fail(true);
	hw_telemetry_test_trace_stop_quiesce();
	file = hw_telemetry_test_tel_trace_file();
	printf("C79N2 names then first-stop: status=%s file=%s", why, file);
	assert(!strcmp(why, "hb_diag_quiesced") && !strncmp(file, names_line, strlen(names_line)));
	assert(!strncmp(file + strlen(names_line), "run=c79_r3 reason=2 ", 20)
		&& file[strlen(file) - 1] == '\n');
	c79_strict_end();
	/* injected writer failures: named in the run status, never silent */
	static const char* const want[4] = {"", "hb_diag_quiesced,names_open_fail",
		"hb_diag_quiesced,names_short_write", "hb_diag_quiesced,names_close_fail"};
	for(int mode = 1; mode <= 3; mode++) {
		c79_strict_begin();
		hw_telemetry_test_trace_io_fail(mode);
		c79_fill_fifo();
		c79_burst(0, true);
		hw_telemetry_quiesce();
		assert(!*hw_telemetry_hb_diag_completion());
		hw_telemetry_test_sender_names_step();
		why = hw_telemetry_hb_diag_completion();
		printf("C79N2 writer failure %d: status=%s\n", mode, why);
		assert(!strcmp(why, want[mode]));
		hw_telemetry_test_trace_io_fail(0);
		/* r3: a later first-stop never truncates names bytes that may be on
		 * the card; open failure left none, so it writes fresh as before */
		hw_telemetry_test_trace_stop_quiesce();
		file = hw_telemetry_test_tel_trace_file();
		printf("C79N3 writer failure %d then first-stop: file=%s", mode, file);
		size_t half = (sizeof names_line - 1u) / 2u;
		if(mode == 1)
			assert(!strncmp(file, "run=c79_r3 reason=2 ", 20)
				&& strchr(file, '\n') == file + strlen(file) - 1);
		else if(mode == 2)
			assert(!strncmp(file, names_line, half) && file[half] == '\n'
				&& !strncmp(file + half + 1, "run=c79_r3 reason=2 ", 20)
				&& "torn names prefix kept, first-stop on its own line");
		else
			assert(!strncmp(file, names_line, strlen(names_line))
				&& !strncmp(file + strlen(names_line), "run=c79_r3 reason=2 ", 20));
		c79_strict_end();
	}
	/* r3: a first-stop append that fails after the names line, before the
	 * status is reported, is named in that status (never silent) */
	c79_strict_begin();
	c79_fill_fifo();
	c79_burst(0, true);
	hw_telemetry_quiesce();
	assert(!*hw_telemetry_hb_diag_completion());
	hw_telemetry_test_sender_names_step();
	hw_telemetry_test_trace_io_fail(2);
	hw_telemetry_test_trace_stop_quiesce();
	hw_telemetry_test_trace_io_fail(0);
	why = hw_telemetry_hb_diag_completion();
	file = hw_telemetry_test_tel_trace_file();
	printf("C79N3 first-stop append failure: status=%s\n", why);
	assert(!strcmp(why, "hb_diag_quiesced,first_stop_short_write")
		&& !strncmp(file, names_line, strlen(names_line)));
	c79_strict_end();
	/* the sender never answers: bounded 1 s wait, then names_timeout */
	uint64_t t0 = 7000000000ull;
	why = c79n_quiesce_fail(false);
	unsigned waited_ms = (unsigned)((c79_now_us - t0) / 1000u);
	printf("C79N2 no sender answer: status=%s after %u ms\n", why, waited_ms);
	assert(!strcmp(why, "hb_diag_quiesced,names_timeout") && waited_ms >= 1000u
		&& waited_ms <= 1040u);
	c79_strict_end();
	/* r3: interrupted second write, names first: the first-stop append
	 * fails half way; the committed names line stays intact. */
	why = c79n_quiesce_fail(true);
	hw_telemetry_test_trace_io_fail(2);
	hw_telemetry_test_trace_stop_quiesce();
	hw_telemetry_test_trace_io_fail(0);
	file = hw_telemetry_test_tel_trace_file();
	printf("C79N3 names then interrupted first-stop: status=%s file=%s", why, file);
	assert(!strcmp(why, "hb_diag_quiesced") && !strncmp(file, names_line, strlen(names_line))
		&& strlen(file) > strlen(names_line) && "names record never truncated");
	c79_strict_end();
	/* r3: interrupted second write, first-stop first: the names append fails
	 * half way; the first-stop line stays intact and the status names it. */
	c79_strict_begin();
	hw_telemetry_test_trace_stop_quiesce();
	snprintf(first, sizeof first, "%s", hw_telemetry_test_tel_trace_file());
	c79_fill_fifo();
	c79_burst(0, true);
	hw_telemetry_quiesce();
	assert(!*hw_telemetry_hb_diag_completion());
	hw_telemetry_test_trace_io_fail(2);
	hw_telemetry_test_sender_names_step();
	hw_telemetry_test_trace_io_fail(0);
	why = hw_telemetry_hb_diag_completion();
	file = hw_telemetry_test_tel_trace_file();
	printf("C79N3 first-stop then interrupted names: status=%s\n", why);
	assert(!strcmp(why, "hb_diag_quiesced,names_short_write")
		&& !strncmp(file, first, strlen(first)) && strlen(file) > strlen(first)
		&& strlen(file) < strlen(first) + strlen(names_line));
	c79_strict_end();
	/* r3: the run status main reports (hw_telemetry_hb_diag_status). */
	{
		char st[96];
		snprintf(st, sizeof st, "ok");
		hw_telemetry_hb_diag_status(st, sizeof st, "hb_diag_deadline,names_open_fail");
		assert(!strcmp(st, "fail:hb_diag_deadline,names_open_fail"));
		snprintf(st, sizeof st, "fail:telemetry_lost");
		hw_telemetry_hb_diag_status(st, sizeof st, "hb_diag_quiesced,names_short_write");
		printf("C79N3 pre-failed status: %s\n", st);
		assert(!strcmp(st, "fail:telemetry_lost,names_short_write"));
		snprintf(st, sizeof st, "fail:telemetry_lost");
		hw_telemetry_hb_diag_status(st, sizeof st, "hb_diag_quiesced");
		assert(!strcmp(st, "fail:telemetry_lost") && "primary reason kept");
	}
	puts("PASS C79-NAMES r2: one trace-file owner, names appended to first-stop evidence, "
		"writer failures named, bounded wait");
}
static void test_c79_failure_paths(void) {
	char names[400];
	/* 1. The transport quiesces with rows queued: completion reports the
	 * named reason at once; the queued rows are counted and named. */
	c79_strict_begin();
	c79_fill_fifo();
	c79_burst(0, true);
	assert(!hw_telemetry_hb_diag_drained());
	hw_telemetry_quiesce();
	const char* why = hw_telemetry_hb_diag_completion();
	assert(why && !*why && "main waits for the sender's trace-file write");
	hw_telemetry_test_sender_names_step(); /* the sender loop's pass */
	why = hw_telemetry_hb_diag_completion();
	uint32_t drops = hw_telemetry_test_async_sender_drops();
	unsigned named = c79_named_drops(names, sizeof names);
	printf("C79 R3 quiesced: reason=%s drops=%u named=%u %s\n", why ? why : "null", drops,
		named, names);
	assert(why && !strcmp(why, "hb_diag_quiesced") && drops >= 3 && named == drops);
	assert(strstr(names, "\"rpc_watch\":1") && strstr(names, "\"freeze_diag\":1"));
	assert(hw_telemetry_hb_diag_drained() && !hw_telemetry_hb_diag_completion());
	/* C79-NAMES: the transport is gone, so the names reach the card's sender
	 * trace file (pulled as failed_boot_tel_trace.txt): exact bytes. */
	{
		const char* file = hw_telemetry_test_tel_trace_file();
		static const char want[] = "run=c79_r3 reason=hb_diag_quiesced dropped=4 "
			"{\"event\":\"tel_drop_names\",\"names\":{\"freeze_diag\":1,\"chunk_cost\":1,"
			"\"update_worst\":1,\"rpc_watch\":1}}\n";
		size_t fl = strlen(file), wl = strlen(want);
		printf("C79N quiesced trace file: %s", file);
		assert(fl >= wl && !strcmp(file + fl - wl, want) && "names persisted in the trace file");
	}
	c79_strict_end();
	/* 2. The sender never drains (FIFO full): "" for 5 s, then the deadline. */
	c79_strict_begin();
	c79_fill_fifo();
	c79_burst(0, true);
	unsigned frames = 0;
	while(!(why = hw_telemetry_hb_diag_completion()) || !*why) {
		assert(why && "rows stay queued while waiting");
		hw_telemetry_test_sender_names_step();
		hw_telemetry_diag_frame_end();
		c79_now_us += 40000u;
		assert(++frames < 200);
	}
	drops = hw_telemetry_test_async_sender_drops();
	named = c79_named_drops(names, sizeof names);
	printf("C79 R3 deadline: reason=%s after %u frames (%u ms) drops=%u named=%u %s\n", why,
		frames, frames * 40u, drops, named, names);
	/* 5 s deadline + at most 1 s for the names row, which cannot enter. */
	assert(!strcmp(why, "hb_diag_deadline") && frames * 40u >= 6000u && frames * 40u <= 6040u);
	assert(drops >= 3 && named == drops && strstr(names, "\"rpc_watch\":1"));
	{
		const char* file = hw_telemetry_test_tel_trace_file();
		printf("C79N deadline (stuck) trace file: %s", file);
		assert(strstr(file, "run=c79_r3 reason=hb_diag_deadline dropped=3 "
			"{\"event\":\"tel_drop_names\",\"names\":{\"chunk_cost\":1,\"update_worst\":1,"
			"\"rpc_watch\":1}}\n"));
	}
	c79_strict_end();
	/* C79-NAMES: deadline while the transport still works (the sender
	 * resumes after the deadline): the tel_drop_names row is on the WIRE
	 * ahead of profile_done, and in the trace file. */
	c79_strict_begin();
	c79_fill_fifo();
	c79_burst(0, true);
	frames = 0;
	while(!(why = hw_telemetry_hb_diag_completion()) || !*why) {
		hw_telemetry_test_sender_names_step();
		hw_telemetry_diag_frame_end();
		if(frames >= 126) (void)hw_telemetry_test_async_sender_drain_n(c79_send, &c79m.w, 2);
		c79_now_us += 40000u;
		assert(++frames < 200);
	}
	hw_telemetry_emit_profile_done("fail:hb_diag_deadline");
	(void)hw_telemetry_test_async_sender_drain(c79_send, &c79m.w);
	{
		const char* n = strchr(c79m.w.kinds, 'N');
		const char* d = strchr(c79m.w.kinds, 'D');
		printf("C79N deadline (resumes) after %u frames: wire=%s names_row=%s\n", frames,
			c79m.w.kinds, c79m.w.names_row);
		assert(!strcmp(why, "hb_diag_deadline") && n && d && n < d
			&& "the names row reaches the wire ahead of profile_done");
		assert(strstr(c79m.w.names_row, "{\"event\":\"tel_drop_names\",\"names\":{")
			&& strstr(c79m.w.names_row, "\"rpc_watch\":1")
			&& strstr(c79m.w.names_row, "\"run_id\":\"c79_r3\""));
		assert(strstr(hw_telemetry_test_tel_trace_file(), "reason=hb_diag_deadline dropped="));
	}
	c79_strict_end();
	/* Healthy slow drain: a slow but working sender (one record per three
	 * frames) finishes inside the deadline: no false FAIL, nothing dropped,
	 * no failure line in the trace file. */
	c79_strict_begin();
	for(unsigned b = 0; b < 3; b++) c79_burst(b, true);
	frames = 0;
	while((why = hw_telemetry_hb_diag_completion()) != NULL) {
		assert(!*why && "no failure while the sender drains");
		hw_telemetry_diag_frame_end();
		if(frames % 3u == 2u) (void)hw_telemetry_test_async_sender_drain_n(c79_send, &c79m.w, 1);
		c79_now_us += 40000u;
		assert(++frames * 40u < 5000u);
	}
	hw_telemetry_emit_profile_done("ok");
	(void)hw_telemetry_test_async_sender_drain(c79_send, &c79m.w);
	printf("C79N healthy slow drain: completed after %u frames (%u ms), drops=%u rpc_watch=%u wire=%s\n",
		frames, frames * 40u, hw_telemetry_test_async_sender_drops(), c79m.w.rpc, c79m.w.kinds);
	assert(hw_telemetry_test_async_sender_drops() == 0 && c79m.w.rpc == 3 && c79m.w.done == 1);
	assert(!strstr(hw_telemetry_test_tel_trace_file(), "hb_diag"));
	c79_strict_end();
	test_c79n_trace_owner();
	/* 3. Arena exhaustion: rows beyond 32 KiB take the original path; each
	 * refusal there is counted and named. */
	c79_strict_begin();
	c79_fill_fifo();
	static char big[1100];
	unsigned offered = 0;
	for(; offered < 40; offered++) {
		snprintf(big, sizeof big, "{\"event\":\"exhaust_row\",\"n\":%u,\"pad\":\"%0900u\"}",
			offered, 0u);
		(void)hw_telemetry_test_hb_diag_send_raw(big);
	}
	drops = hw_telemetry_test_async_sender_drops();
	named = c79_named_drops(names, sizeof names);
	printf("C79 R3 exhaustion: offered=%u drops=%u named=%u %s\n", offered, drops, named, names);
	assert(drops > 0 && named == drops && strstr(names, "\"exhaust_row\""));
	c79_strict_end();
	/* 4. The arena cannot be allocated: the profile behaves as before C79
	 * (rpc_watch refused in the burst), and every refusal is named. */
	hw_telemetry_test_hb_diag_alloc_fail(true);
	struct c79_scn s = {.profile = "host_vehicle_smoke_8m", .beats = 12};
	unsigned qmax = 0;
	drops = c79_run(&s, &qmax);
	printf("C79 R3 no arena: drops=%u named=%u rpc_watch=%u/12 %s\n", drops, c79m.named,
		c79m.w.rpc, c79m.names);
	assert(drops > 0 && c79m.named == drops && strstr(c79m.names, "rpc_watch"));
	hw_telemetry_test_hb_diag_alloc_fail(false);
	puts("PASS C79 R3: quiesce/deadline/exhaustion/no-arena are bounded, counted and named");
}

/* Other (non-strict) profiles: full wire bytes (FNV-1a 64 of every byte the sender wrote:
 * boot replay, 12 tape-pattern beats, completion with extra traffic) equal
 * those of the base code cc579c031 (golden from merge/c79-red, the base
 * hw_telemetry.c + test shims that call the base paths). */
static const struct { const char* profile; uint64_t hash; } c79_golden[] = {
	{"heartbeat_selftest", C79_GOLDEN_HB},
	{"perf_stress_5m", C79_GOLDEN_PS},
	{"split_play_8m", C79_GOLDEN_SP},
	{"far_idle_2m", C79_GOLDEN_FI},
};
static void test_c79_rpc_watch_burst(bool hashes_only) {
	unsigned qmax = 0;
	const unsigned beats = 12;
	for(unsigned p = 0; p < sizeof c79_golden / sizeof c79_golden[0]; p++) {
		struct c79_scn s = {.profile = c79_golden[p].profile, .beats = beats, .done = true};
		uint32_t drops = c79_run(&s, &qmax);
		uint64_t h1 = c79m.w.hash;
		(void)c79_run(&s, &qmax);
		printf("C79 HASH %s 0x%016llxull drops=%u qmax=%u rows=%u hb2_tel_drop=%u\n",
			s.profile, (unsigned long long)h1, drops, qmax, c79m.w.rows, c79m.drops_at_hb[1]);
		assert(h1 == c79m.w.hash && "the model is deterministic");
		if(!hashes_only)
			assert(h1 == c79_golden[p].hash && "other profiles: wire bytes identical to base");
	}
	if(hashes_only) return;
	/* The two strict paced profiles (C78's table). The piston replays the
	 * b44_po1 tape, the vehicle b44_cart2/b44_pig2. */
	const struct { const char* profile; bool po1, every_uw; unsigned traffic; bool done; const char* what; } v[] = {
		{"host_vehicle_smoke_8m", false, false, 0, false, "tape boot + tape-pattern beats"},
		{"host_vehicle_smoke_8m", false, true, 0, false, "slow window every beat"},
		{"host_vehicle_smoke_8m", false, false, 1, false, "a retrying row every frame (fairness)"},
		{"host_vehicle_smoke_8m", false, true, 2, false, "two retrying rows every frame (R88 fairness)"},
		{"host_vehicle_smoke_8m", false, true, 1, true, "completion with extra traffic"},
		{"split_offer_piston_2m", true, false, 0, false, "b44_po1 tape boot + tape-pattern beats"},
		{"split_offer_piston_2m", true, true, 2, true, "completion with extra traffic"},
	};
	for(unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
		struct c79_scn s = {.profile = v[i].profile, .po1 = v[i].po1, .beats = beats,
			.every_uw = v[i].every_uw, .traffic = v[i].traffic, .done = v[i].done};
		uint32_t drops = c79_run(&s, &qmax);
		unsigned bursts = beats + (v[i].done ? 1u : 0u);
		printf("C79 MODEL after  %s %s: drops=%u hb2_tel_drop=%u qmax=%u rpc_watch=%u/%u "
			"freeze=%u chunk_cost=%u update_worst=%u queue_wait_max=%u frames after_done=%u\n",
			v[i].profile, v[i].what, drops, c79m.drops_at_hb[1], qmax, c79m.w.rpc, bursts, c79m.w.freeze,
			c79m.w.cc, c79m.w.uw, c79m.queue_frames_max, c79m.w.after_done);
		assert(drops == 0 && "no tel_drop on the strict paced profiles");
		assert(c79m.w.rpc == bursts && c79m.w.freeze == bursts);
		assert(c79m.w.cc == bursts + (v[i].done ? 1u : 0u) && "every chunk_cost offer delivered");
		unsigned uw_due = v[i].done ? 2u : 0u; /* completion beat + final heartbeat */
		for(unsigned b = 1; b < beats; b++) uw_due += c79_uw_due(b, v[i].every_uw);
		assert(c79m.w.uw == uw_due && "every update_worst offer delivered");
		/* chunk_cost carries the up_ms sampled at its heartbeat offer: beat b
		 * is 1000 ms * b after the first (main frame clock), never release time. */
		for(unsigned c = 1; c < beats && c < c79m.w.cc_n; c++)
			assert(c79m.w.cc_up_ms[c] - c79m.w.cc_up_ms[0] == 1000u * c);
		/* Worst-case wait: the head goes after 2 x 250 ms (13 frames) whenever
		 * a FIFO slot is free at the frame tail, then one row per frame: at
		 * most 13 + 6 (rows per burst) frames. */
		assert(c79m.queue_frames_max <= 19 && "queued rows leave within the stated bound");
		if(v[i].done) assert(c79m.w.done == 1 && c79m.w.after_done == 0
			&& "profile_done is the last row; nothing queued follows it");
	}
	test_c79_failure_paths();
	puts("PASS C79 B: vehicle + piston heartbeat rows all delivered with zero tel_drop (tape "
		"boot replays, tape beats, stress, fairness, completion+traffic); other profiles "
		"byte-identical to base");
}

/* C82 PERF-PARTICLE-DIAG: the heartbeat "pfx" tail piece. NULL (every
 * profile but perf_stress_5m) leaves the line unchanged; a window appends
 * exactly one single-key "pfx" object LAST, whole or left out. */
static void test_c82_pfx(void) {
	static char base[HW_TELEMETRY_HEARTBEAT_LINE_SIZE], line[HW_TELEMETRY_HEARTBEAT_LINE_SIZE];
	struct hw_telemetry_heartbeat hb = {.tick = 7, .storage_enabled = true};
	for(unsigned k = 0; k < 12; k++) hb.fxs[k] = 200u + k;
	size_t nb = hw_telemetry_format_heartbeat(base, sizeof base, "run", "perf_stress_5m", &hb);
	assert(nb == strlen(base) && base[nb - 1] == '}' && !strstr(base, "\"pfx\""));
	static struct particle_diag_window w;
	memset(&w, 0, sizeof w);
	for(unsigned k = 0; k < PDS_COUNT; k++) w.s[k] = 1000u + k;
	for(unsigned k = 0; k < PDT_COUNT; k++) w.t[k] = 2000u + k;
	for(unsigned k = 0; k < PDE_COUNT; k++) { w.es[k] = 3000u + k; w.ec[k] = 4000u + k; }
	hb.pfx = &w;
	size_t n = hw_telemetry_format_heartbeat(line, sizeof line, "run", "perf_stress_5m", &hb);
	assert(n == strlen(line) && line[n - 1] == '}');
	/* the line up to the closing brace is the unchanged line */
	assert(!memcmp(line, base, nb - 1));
	char want[2048];
	size_t o = (size_t)snprintf(want, sizeof want, ",\"pfx\":{\"s\":[");
	for(unsigned k = 0; k < PDS_COUNT; k++) o += (size_t)snprintf(want + o, sizeof want - o, k ? ",%u" : "%u", w.s[k]);
	o += (size_t)snprintf(want + o, sizeof want - o, "],\"t\":[");
	for(unsigned k = 0; k < PDT_COUNT; k++) o += (size_t)snprintf(want + o, sizeof want - o, k ? ",%u" : "%u", w.t[k]);
	o += (size_t)snprintf(want + o, sizeof want - o, "],\"es\":[");
	for(unsigned k = 0; k < PDE_COUNT; k++) o += (size_t)snprintf(want + o, sizeof want - o, k ? ",%u" : "%u", w.es[k]);
	o += (size_t)snprintf(want + o, sizeof want - o, "],\"ec\":[");
	for(unsigned k = 0; k < PDE_COUNT; k++) o += (size_t)snprintf(want + o, sizeof want - o, k ? ",%u" : "%u", w.ec[k]);
	o += (size_t)snprintf(want + o, sizeof want - o, "]}}");
	assert(!strcmp(line + nb - 1, want) && "pfx is the last piece, after fxs");
	assert(strstr(line, "\"fxs\":[200,") < strstr(line, ",\"pfx\":"));
	c79_assert_unique(line);
	/* widest window: exactly HW_PFX_PIECE_MAX bytes added */
	for(unsigned k = 0; k < PDS_COUNT; k++) w.s[k] = UINT32_MAX;
	for(unsigned k = 0; k < PDT_COUNT; k++) w.t[k] = UINT32_MAX;
	for(unsigned k = 0; k < PDE_COUNT; k++) w.es[k] = w.ec[k] = UINT32_MAX;
	n = hw_telemetry_format_heartbeat(line, sizeof line, "run", "perf_stress_5m", &hb);
	printf("C82 pfx widest piece %zu B (HW_PFX_PIECE_MAX %u), base line %zu B\n",
		n - nb, HW_PFX_PIECE_MAX, nb);
	assert(n - nb == HW_PFX_PIECE_MAX);
	c79_assert_unique(line);
	/* no room: left out WHOLE, the line is byte-identical to the base line */
	size_t room = nb + HW_PFX_PIECE_MAX; /* one byte short (NUL) */
	n = hw_telemetry_format_heartbeat(line, room, "run", "perf_stress_5m", &hb);
	assert(n == nb && !strcmp(line, base) && "a piece that does not fit is left out whole");
	n = hw_telemetry_format_heartbeat(line, room + 1, "run", "perf_stress_5m", &hb);
	assert(n == nb + HW_PFX_PIECE_MAX && "exactly fits");
	/* the saturated production fixture keeps its bytes: pfx is left out */
	/* (covered by test_heartbeat_production_buffer_fits_full_payload's hash,
	 * whose hb has no pfx; here: a full slot with pfx is still one value) */
	/* real path: emit_heartbeat -> async sender -> wire, perf_stress_5m */
	struct hw_telemetry_config cfg = {.enabled = true, .host = "pull",
		.pull = true, .port = 39017, .run_id = "c82_pfx",
		.profile = "perf_stress_5m"};
	assert(hw_telemetry_init(&cfg));
	hw_telemetry_test_async_sender_begin();
	for(unsigned k = 0; k < PDS_COUNT; k++) w.s[k] = 10u + k;
	w.s[PDS_WINDOW] = 1;
	static struct async_wire_capture cap;
	memset(&cap, 0, sizeof cap);
	hw_telemetry_emit_heartbeat(&hb);
	(void)hw_telemetry_test_async_sender_drain(async_wire_send, &cap);
	hb.pfx = NULL;
	hb.tick = 8;
	hw_telemetry_emit_heartbeat(&hb);
	(void)hw_telemetry_test_async_sender_drain(async_wire_send, &cap);
	hw_telemetry_test_async_sender_end();
	hw_telemetry_shutdown();
	unsigned rows = 0, hbs = 0, with_pfx = 0;
	for(char* r = cap.bytes; *r;) {
		char* nl = strchr(r, '\n');
		assert(nl && "every wire row is newline-terminated");
		*nl = '\0';
		c79_assert_unique(r);
		rows++;
		if(!strncmp(r, "{\"event\":\"heartbeat\",", 21)) {
			hbs++;
			const char* pf = strstr(r, ",\"pfx\":{\"s\":[10,1,12,");
			if(pf) {
				with_pfx++;
				size_t pl = strlen(pf);
				assert(strstr(r, "\"tick\":7,") && !strstr(pf + 7, "\"pfx\"")
					&& pf[pl - 1] == '}' && pf[pl - 2] == '}');
			} else
				assert(strstr(r, "\"tick\":8,") && !strstr(r, "\"pfx\""));
		}
		r = nl + 1;
	}
	printf("C82 wire rows %u heartbeats %u with pfx %u\n", rows, hbs, with_pfx);
	assert(hbs == 2 && with_pfx == 1);
	puts("PASS C82 pfx: absent without a window (line unchanged), one single-key "
		"\"pfx\" object last after fxs, widest exact, left out whole, real sender path");
}

int main(int argc, char** argv) {
	if(argc >= 2 && !strcmp(argv[1], "--main-wait-bench")) {
		struct sink_capture cap;
		if(argc < 3 || strcmp(argv[2], "off")) init_capture_telemetry(&cap);
		else hw_telemetry_shutdown();
		struct thread_mutex mutex; assert(thread_mutex_init(&mutex));
		for(unsigned role = THREAD_STRIPE_MAIN; role <= THREAD_STRIPE_SERVER; role++) {
			thread_stripe_phase(role, 1);
			for(unsigned sample = 0; sample < 7; sample++) {
				ptime_t start = time_get();
				for(unsigned i = 0; i < 1000000; i++) {
					thread_mutex_lock(&mutex); thread_mutex_unlock(&mutex);
				}
				printf("role=%u sample=%u ns/lock=%.3f\n", role, sample,
					(double)time_diff_us(start, time_get()) / 1000.0);
			}
		}
		thread_mutex_destroy(&mutex); hw_telemetry_shutdown(); return 0;
	}
    if(argc >= 2 && !strcmp(argv[1], "--memdiag-frame")) {
        setvbuf(stdout,NULL,_IONBF,0);
        test_diag_graded_identity(); test_diag_frame_rules(); test_c42_rows(); test_c42_sched_bounded();
        test_present_lost_reaches_terminal(); /* PRESENT-FIX round 2 */
        for(int i=2;i<argc;i++) test_diag_tape(argv[i]);
        return 0;
    }
    if(argc >= 2 && !strcmp(argv[1], "--memdiag-tape-only")) { /* RED probes */
        setvbuf(stdout,NULL,_IONBF,0);
        for(int i=2;i<argc;i++) test_diag_tape(argv[i]);
        return 0;
    }
	if(argc == 2 && !strcmp(argv[1], "--boost-skips-only")) {
		test_boost_skip_wire();
		return 0;
	}
	if(argc > 1 && !strcmp(argv[1], "--endrecords-only")) {
		test_completion_full_ring();
		test_completion_deadline();
		test_completion_stuck_sender();
		test_boost_lowest_priority();
		return 0;
	}

	if(argc == 2 && !strcmp(argv[1], "--sa6-only")) {
		test_update_worst_sender(); test_critical_completion_after_long_stall(); return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--sa6-completion-only")) {
		test_critical_completion_after_long_stall(); return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--stop-only")) {
		test_stop_blocked_sender();
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--s4-only")) {
		test_s4_marker_backpressure();
		test_portal_quit_server_marker_wire();
		test_portal_quit_frame_clock_source();
		puts("PASS S4 retained receipts, original stamps, terminal admission, wire and main wiring");
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--fps-window-fixtures")) {
		test_heartbeat_fps_window(true);
		return 0;
	}
	/* C79 (own ctest, test_hw_telemetry_c79): its golden wire bytes need a
	 * fresh process, and test_chunk_cost_event needs the recorder unallocated. */
	if(argc == 2 && !strcmp(argv[1], "--c82-pfx")) {
		setvbuf(stdout, NULL, _IONBF, 0);
		test_c82_pfx();
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--respawn-timing-row")) { /* RESPAWN-TIMING r2 */
		setvbuf(stdout, NULL, _IONBF, 0);
		test_respawn_timing_offer_refusal_not_a_drop();
		return 0;
	}
	if(argc >= 2 && !strcmp(argv[1], "--c79-veh-telrows")) { /* [a|b|hash] */
		setvbuf(stdout, NULL, _IONBF, 0);
		if(argc >= 3 && !strcmp(argv[2], "hash")) { test_c79_rpc_watch_burst(true); return 0; }
		if(argc < 3 || strcmp(argv[2], "a")) test_c79_rpc_watch_burst(false);
		if(argc < 3 || strcmp(argv[2], "b")) test_c79_rows_single_keys();
		return 0;
	}
	test_mp_chunk_join_burst();
	test_mp_chunk_trace();
	test_mp_fill_independent_event();
	test_mp_fill_default_telemetry();
	test_heap_probe_event();
	test_chunk_cost_event();
	test_update_worst_event();
	test_update_worst_selection();
	test_update_worst_sender();
	test_critical_completion_after_long_stall();
	if(argc == 2 && !strcmp(argv[1], "--heap-probe-cost")) {
		struct hw_heap_probe probe = {.valid=true};
		char line[1536];
		ptime_t began = time_get();
		for(unsigned i = 0; i < 200000; i++) {
			probe.up_ms = i;
			assert(hw_telemetry_format_heap_probe(line, sizeof line, "cost", "cost", "cost", &probe) < sizeof line);
		}
		printf("PC heap_probe formatting: %.3f us/record (200000 records); Wii heap walk unmeasured\n",
			(double)time_diff_us(began,time_get()) / 200000.0);
		return 0;
	}
	if(argc == 2 && !strcmp(argv[1], "--save-path-burst")) {
		setvbuf(stdout, NULL, _IONBF, 0);
		test_save_path_burst(); test_save_path_concurrent(); return 0;
	}
	if(argc > 1 && !strcmp(argv[1], "--telcut")) {
		test_telcut_long_row_whole_or_nothing();
		test_send_line_failure_accounting();
		test_telcut_one_marker_per_cut();
		return 0;
	}
	if(argc > 1 && !strcmp(argv[1], "--observer-newline-red")) {
		test_observer_body_completion(); return 0;
	}
	if(argc > 2 && !strcmp(argv[1], "--observer-y-wire")) {
		test_y_census_body_completion(argv[2]); return 0;
	}
	if(argc > 1 && strcmp(argv[1], "--g9-send-wire") == 0) {
		test_g9_pair_fallback_and_failure(true);
		return 0;
	}
	if(argc > 1 && strcmp(argv[1], "--g9-send-only") == 0) {
		test_g9_negative_send_never_retries();
		test_tel128_enotconn_reaccepts_instead_of_quiescing();
		test_g9_guard_heartbeat_transport();
		test_g9_pair_fallback_and_failure(false);
		test_g9_service_uses_normal_transport();
		assert(hw_telemetry_test_heartbeat_off_equiv());
		puts("PASS OFF: 10000 sender transitions byte-identical to frozen ring");
		test_hb_endskip_final_reuses_unsent_periodic_tick();
		test_hb_endskip_hold_released_when_final_refused();
		return 0;
	}
	test_heartbeat_fps_window(false);
	test_g9_pacing_wire();
	test_observer_body_completion();
	/* The collector requests only the formatter fixture. Running the timed
	 * sender tests in that subprocess makes their Windows scheduling checks
	 * unrelated prerequisites for parsing a heartbeat line. An explicit argv
	 * flag (not an environment variable) so a leaked env var can never turn
	 * the ctest run into a vacuous one-fixture pass. */
	if(argc > 1 && strcmp(argv[1], "--worst-heartbeat-only") == 0) {
		g_worst_heartbeat_only = true;
		test_heartbeat_production_buffer_fits_full_payload();
		return 0;
	}
	enter_sandbox();
	test_travel_wait_line_bounds();
	test_travel_g9_mapping();
#if CW_TEST_PROFILES
	test_main_wait_off_clock();
	test_main_wait_diag();
	test_main_wait_contended_mutex();
	test_main_wait_wrappers();
#endif
	test_travel_raw_admission();
	test_present_raw_admission();
	test_g9_negative_send_never_retries();
	test_tel128_enotconn_reaccepts_instead_of_quiescing();
	test_g9_guard_heartbeat_transport();
	test_g9_pair_fallback_and_failure(false);
	test_g9_service_uses_normal_transport();
	assert(hw_telemetry_test_heartbeat_off_equiv());
	puts("PASS OFF: 10000 sender transitions byte-identical to frozen ring");
	test_hb_endskip_final_reuses_unsent_periodic_tick();
	test_hb_endskip_hold_released_when_final_refused();
	/* The threshold and winner are decided from production dwell/switch
	 * observations, never from a scripted elapsed-time guess. */
	assert(spq_remaining_ticks(0.0f) == 81);
	float dwell = 0.0f;
	for(int i = 0; i < 80; i++) dwell += 0.0125f;
	assert(spq_remaining_ticks(dwell) == 1);
	dwell += 0.0125f;
	assert(spq_remaining_ticks(dwell) == 0);
	struct spq_core core;
	spq_core_init(&core, 2);
	assert(!spq_core_step(&core, (struct spq_observation){.remaining = 3,
		.tick = 100, .up_ms = 5000}).request_quit);
	assert(spq_core_step(&core, (struct spq_observation){.remaining = 2,
		.tick = 101, .up_ms = 5050}).request_quit);
	assert(spq_core_step(&core, (struct spq_observation){.remaining = 1,
		.tick = 102, .up_ms = 5100, .switch_started = true}).winner
		== SPQ_SWITCH_FIRST);
	spq_core_init(&core, 0);
	assert(spq_core_step(&core, (struct spq_observation){.remaining = 0,
		.tick = 200, .up_ms = 10000}).request_quit);
	assert(spq_core_step(&core, (struct spq_observation){.remaining = 0,
		.tick = 201, .up_ms = 10050, .save_settled = true}).winner
		== SPQ_UNLOAD_FIRST);
	char portal_marker[256];
	assert(spq_format_marker(portal_marker, sizeof portal_marker, 3,
		"quit_requested", 1234, 81, 2, true,
		"\"production_srpc\":true") > 0);
	assert(strstr(portal_marker, "\"up_ms\":1234") != NULL);
	assert(strstr(portal_marker, "\"tick\":81") != NULL);
	assert(strstr(portal_marker, "\"remaining_ticks\":2") != NULL);
	assert(strstr(portal_marker, "\"production_srpc\":true") != NULL);
	assert(spq_after_confirm(100, 5000, 101, 5050));
	assert(!spq_after_confirm(100, 5000, 100, 5050));
	assert(!spq_after_confirm(100, 5000, 101, 4999));
	assert(spq_resolve_unload(true, true, false) == SPQ_UNLOAD_REPLIED_LATE);
	assert(spq_resolve_unload(true, false, false) == SPQ_UNLOAD_WAITING);
	assert(spq_resolve_unload(true, false, true) == SPQ_UNLOAD_DROPPED);
	assert(spq_resolve_unload(false, false, true) == SPQ_UNLOAD_DROPPED);
	assert(spq_format_marker(portal_marker, sizeof portal_marker, 4,
		"confirm_sent", 5050, 101, 2, true, NULL) > 0);
	assert(strstr(portal_marker, "\"marker\":\"confirm_sent\"") != NULL);
	assert(spq_format_marker(portal_marker, sizeof portal_marker, 5,
		"switch_begin", 5100, 102, 2, true, NULL) > 0);
	assert(strstr(portal_marker, "\"marker\":\"switch_begin\"") != NULL);
	test_tps_profile_windows();
	test_tps_window_record_emitted_once();
	test_tps_window_profile_table();
	test_tps_window_close_clock();
	test_bounded_sender();
	test_stop_drains_seal();
	test_stop_blocked_sender();
	test_sender_failure_trace();
	test_recorded_stream_death_evidence();
	test_real_wii_heartbeat_schema();
	test_tnt_verdict_field_is_always_formatted();
	test_storage_extension_flag_off_byte_identity();
	test_observer_packet();
	test_watchdog_start_never_takes_sender_wake();
	test_s4_marker_backpressure();
	test_portal_quit_server_marker_wire();
	test_portal_quit_frame_clock_source();
	test_retry_producer_refusal_is_not_a_drop();
	test_npj_full_ring_bounded_wait();
	test_save_path_burst();
	test_save_path_concurrent();
	test_carve_attrib_async_sender_e2e();
	test_wake_pending_is_never_lost();
	test_wake_drives_the_sender_loop();
	test_sender_starvation_heartbeat_priority();
	test_bounded_send_deadline_keeps_heartbeat_alive();
	test_critical_lines_survive_midline_stall();
	test_telcut_long_row_whole_or_nothing();
	test_sender_stage_names_the_stuck_call();
	test_sender_stage_names_lock_park();
	test_nonblock_verify_catches_unlatched_setfl();
	test_nonblock_experiment_abandons_instead_of_blocking();
	{
		struct hw_run_config cfg;
		char error[128];
		char* args[] = {"test", "--cw-tps-cpu"};
		assert(hw_run_parse_args(&cfg, 2, args, error, sizeof(error)));
		assert(cfg.tps_cpu);
		assert(!cfg.carve_census);
		char* census_args[] = {"test", "--cw-carve-census"};
		assert(hw_run_parse_args(&cfg, 2, census_args, error, sizeof(error)));
		assert(cfg.carve_census && !cfg.tps_cpu);
	}
	test_death_fields_always_present();
	test_anchor_measurement_fixed_budget();
	test_anchor_readiness_window();
	test_split_anchor_wire();
	test_split_guest_eye_wire();
	test_performance_profile_disables_send_probes();
	test_worst_frame_parts();
	test_performance_profiles_avoid_periodic_sd_io();
	test_wait_evidence();
	test_per_frame_evidence();
	test_frame_settle_window();
	test_parse_default_and_profile();
	test_parse_pull_mode_without_real_host();
	test_parse_rejects_missing_host();
	test_parse_args_file();
	test_parse_redstone_clock_profile();
	test_parse_menus_dwell_profile();
	test_parse_save_migrate_profile();
	test_parse_auto_exit_flags();
	test_auto_exit_ready_gates_armed_runs_only();
	test_duration_reached_is_integer_ms();
	test_autopilot_unstick_only_armed_by_mp_lan_walk_profile();
	test_autopilot_unstick_disarmed_never_accumulates_state();
	test_autopilot_unstick_first_tick_only_seeds_baseline();
	test_autopilot_unstick_no_trigger_with_real_progress();
	test_autopilot_unstick_triggers_below_threshold();
	test_autopilot_unstick_repeated_triggers_snap_new_headings();
	test_autopilot_unstick_no_offset_when_never_stuck();
	test_autopilot_keepup_only_armed_by_keepup_profile();
	test_autopilot_keepup_disarmed_never_accumulates_state();
	test_autopilot_keepup_first_tick_only_seeds_baseline();
	test_autopilot_keepup_no_trigger_with_real_progress();
	test_autopilot_keepup_escape_schedule_table();
	test_autopilot_keepup_ladder_escalates_then_cycles_while_pinned();
	test_autopilot_keepup_rung_retreat_does_not_clear_episode();
	test_autopilot_keepup_clearing_the_anchor_resets_ladder();
	test_autopilot_keepup_no_offset_when_never_stuck();
	test_mp_reconnect_soak_only_armed_by_its_own_profile();
	test_mp_reconnect_soak_disarmed_never_returns_action();
	test_mp_reconnect_soak_wait_connect_then_dwell_then_disconnect();
	test_mp_reconnect_soak_dwell_freezes_on_transient_hold();
	test_mp_reconnect_soak_dwell_folds_into_wait_disconnect_on_drop();
	test_mp_reconnect_soak_full_two_cycle_run_reaches_done();
	test_mp_reconnect_soak_wait_connect_timeout_wedges();
	test_mp_reconnect_soak_wait_disconnect_timeout_wedges();
	test_mp_reconnect_soak_reset_defaults_target_when_nonpositive();
	test_telemetry_dhcp_retry_bound_is_short();
	test_retry_bringup_succeeds_first_try();
	test_retry_bringup_succeeds_after_failures();
	test_retry_bringup_exhausts_budget();
	test_retry_bringup_null_attempt_is_safe();
	test_retry_bringup_zero_sleep_ms_never_retries();
	test_telemetry_init_rejects_out_of_range_ports();
	test_column_segment_reservation_wire();
	test_heartbeat_json_escapes_strings();
	test_heartbeat_light_queue_v2_serialization();
	test_heartbeat_lqd_wait_attribution();
	test_heartbeat_production_buffer_fits_full_payload();
	test_overlay_spill_record();
	test_heartbeat_reports_truncation_for_small_buffer();
	test_heartbeat_perf_stall_split();
	test_heartbeat_device_uptime();
	test_heartbeat_reports_split_live_toggle();
	test_heartbeat_reports_mp_install_probe();
	test_heartbeat_reports_mp_terminal_kick();
	test_heartbeat_mp_end_reason_escapes();
	test_heartbeat_reports_mp_admission_budget();
	test_dump_chunk_json_escapes_text();
	test_send_line_retries_partial_tcp_writes();
	test_send_line_completes_more_than_256_partial_writes();
	test_send_line_rejects_zero_progress();
	test_send_line_partial_eagain();
	test_send_line_failure_accounting();
	test_telcut_one_marker_per_cut();
	test_send_line_newline_retry_budget();
	test_send_legacy_heartbeat_wire_identical();
	test_watchdog_dump_skips_tcp_when_send_lock_busy();
	test_emit_dump_chunks_real_send_path();
	test_emit_empty_dump_sends_one_last_chunk();
	test_emit_crash_mailbox_sends_saved_reports_once();
	test_emit_crash_mailbox_keeps_report_on_send_failure();
	test_emit_crash_mailbox_exact_chunk_multiple_terminates();
	test_preconnect_buffer_pins_boot_and_rings_rest();
	test_preconnect_vehicle_boot_burst_fits();
	test_heartbeat_vs_status();
	test_preconnect_full_arena_evicts_oldest_and_reports();
	test_preconnect_multi_eviction_counts_each();
	test_preconnect_buffer_partial_fill_keeps_order();
	test_preconnect_flush_failure_stops_and_retires();
	test_preconnect_empty_flush_is_zero();
	test_quiesce_stops_all_sends_until_reinit();
	test_established_client_send_failure_quiesces_immediately();
	test_send_fail_classify_enobufs_is_back_pressure();
	test_backpressure_soak_keeps_framing_and_stream();
	test_backpressure_soak_bounded_runs_survive_and_quiesce_beyond_bound();
	test_observer_drops_are_not_transport_failures();
	test_send_fail_classify_eagain_drops_line_keeps_socket();
	test_send_fail_classify_ewouldblock_is_also_transient();
	test_send_fail_classify_four_consecutive_eagain_quiesces();
	test_send_fail_classify_success_resets_consecutive_streak();
	test_send_fail_classify_hard_errno_closes_and_quiesces_immediately();
	test_send_fail_classify_hard_errno_after_eagain_streak_still_closes();
	test_send_fail_state_reset_clears_everything();
	test_send_fail_classify_null_state_is_safe();
	test_mem1_holes_format();
	hw_telemetry_shutdown();
	assert(!hw_telemetry_active());
	leave_sandbox();
	return 0;
}
