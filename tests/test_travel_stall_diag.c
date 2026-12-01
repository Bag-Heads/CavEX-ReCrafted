/* Diagnostic on/off compares complete save files, with identical wall-clock
 * inputs (including region timestamps); no byte or NBT field is masked. */
#define main checkpoint_order_fixture_main
#include "test_checkpoint_order.c"
#undef main
#include "support/g9_save_io_rig.h"
#include "platform/hw_telemetry.h"
#include "network/server_local_guest.h"
#include <time.h>

static unsigned s_wall_clock_calls;
time_t __wrap_time(time_t* out) {
 s_wall_clock_calls++;
	time_t now = 1700000000;
	if(out) *out = now;
	return now;
}
#ifdef _WIN32
/* UCRT's inline time() calls _time64, so wrapping time alone is ineffective. */
__time64_t __wrap__time64(__time64_t* out) {
 __time64_t now = (__time64_t)__wrap_time(NULL);
 if(out) *out = now;
 return now;
}
#endif
static unsigned rows, accepted;
static char row[512];
/* TRAVEL-FIX: the presentation rows staged into the real mailbox (raw payload copies). */
static unsigned present_rows;
static struct hw_present_diag present_seen[4];
/* PRESENT-FIX: while present_own is set this test IS main's mailbox for the
 * presentation rows, so it can send one row and leave another waiting (the
 * real mailbox can only be emptied all at once, by a telemetry restart).
 * PRESENT_FIX_RED builds this file against the sources before the fix (two
 * mailboxes, no queue, no pump) to show the b65_nd3 loss; it is never defined
 * in the tree. */
#ifdef PRESENT_FIX_RED
#define PRESENT_BOXES 2u
#define PRESENT_BOX(slot) ((slot) == HW_DIAG_PRESENT ? 0 : (slot) == HW_DIAG_PRESENT_2 ? 1 : -1)
static void portal_notice_pump(void) {}
#else
#define PRESENT_BOXES 1u
#define PRESENT_BOX(slot) ((slot) == HW_DIAG_PRESENT ? 0 : -1)
#endif
static bool present_own;
static const char* present_box[PRESENT_BOXES];
static unsigned present_sent_n;
static struct hw_present_diag present_sent[8];
/* Main sends at most one waiting row per offer, PRESENT first (hw_tel_diag_frame). */
static bool present_main_sends_one(void) {
	for(unsigned k = 0; k < PRESENT_BOXES; k++) {
		if(!present_box[k]) continue;
		assert(present_sent_n < 8);
		memcpy(&present_sent[present_sent_n++], present_box[k], sizeof present_sent[0]);
		present_box[k] = NULL;
		return true;
	}
	return false;
}
bool __real_hw_telemetry_diag_pending(enum hw_tel_diag_kind);
bool __wrap_hw_telemetry_diag_pending(enum hw_tel_diag_kind kind) {
	int box = PRESENT_BOX((unsigned)kind);
	if(!present_own || box < 0) return __real_hw_telemetry_diag_pending(kind);
	return present_box[box] != NULL;
}
bool __real_hw_telemetry_diag_stage(enum hw_tel_diag_kind, const char*);
bool __wrap_hw_telemetry_diag_stage(enum hw_tel_diag_kind kind, const char* line) {
	unsigned slot = kind & ~HW_DIAG_RAW;
	if(present_own && PRESENT_BOX(slot) >= 0) {
		assert(kind & HW_DIAG_RAW);
		if(present_box[PRESENT_BOX(slot)]) return false;
		present_box[PRESENT_BOX(slot)] = line;
		return true;
	}
	if(slot == HW_DIAG_TRAVEL || slot == HW_DIAG_TRAVEL_DESTINATION) {
		rows++;
		const struct hw_travel_diag* d = (const void*)line;
		int n = snprintf(row, sizeof row, HW_TRAVEL_FORMAT,
			(unsigned long long)d->up_ms, d->seq, d->lost, d->reason, d->ok ? "true" : "false",
			d->us[0], d->us[1], d->us[2], d->us[3], d->us[4], d->us[5],
			(unsigned long long)d->total_us, d->chunks, d->bytes);
		assert(n > 0 && n < HW_TRAVEL_LINE_SIZE);
	}
	bool ok = __real_hw_telemetry_diag_stage(kind, line);
	if(PRESENT_BOX(slot) >= 0 && ok) { /* a refused stage (mailbox still full) is no row */
		assert((kind & HW_DIAG_RAW) && present_rows < 4);
		memcpy(&present_seen[present_rows++], line, sizeof present_seen[0]);
	}
	if((slot == HW_DIAG_TRAVEL || slot == HW_DIAG_TRAVEL_DESTINATION) && ok) accepted++;
	return ok;
}
static void compare_files(const char* off, const char* on) {
	struct g9io_snap a, b;
	g9io_snap_take(&a, off); g9io_snap_take(&b, on);
	assert(g9io_snap_equal(&a, &b, "travel telemetry on/off"));
	bool level = false, region = false;
	for(size_t k = 0; k < a.n; k++) {
		char path[2][512]; FILE* fp[2];
		snprintf(path[0], sizeof path[0], "%s%s", off, a.f[k].path);
		snprintf(path[1], sizeof path[1], "%s%s", on, a.f[k].path);
		for(unsigned i = 0; i < 2; i++) { fp[i] = fopen(path[i], "rb"); assert(fp[i]); }
		for(;;) {
			unsigned char bytes[2][4096];
			size_t x = fread(bytes[0], 1, sizeof bytes[0], fp[0]);
			size_t y = fread(bytes[1], 1, sizeof bytes[1], fp[1]);
			assert(x == y && !memcmp(bytes[0], bytes[1], x));
			if(!x) break;
		}
		for(unsigned i = 0; i < 2; i++) { assert(!ferror(fp[i])); assert(!fclose(fp[i])); }
		level |= !strcmp(a.f[k].path, "/level.dat");
		region |= strstr(a.f[k].path, ".mcr") != NULL;
	}
	assert(level && region);
	printf("PASS region + level.dat complete byte comparison (%zu files)\n", a.n);
}
/* One whole checkpoint with `frames` fresh notice frames on a display that
 * answers at once (no 100 ms wait). */
static uint32_t present_token;
static void present_checkpoint(unsigned frames) {
	uint32_t next = ((present_token & ~1u) + 2u) | 1u;
	portal_notice_displayed(next);
	present_token = portal_notice_begin(true);
	assert(present_token == next);
	for(unsigned i = 0; i < frames; i++) { portal_notice_retrace(next); portal_notice_retrace(0); }
	portal_notice_end(next);
	assert(!portal_notice_active());
}
/* PRESENT-FIX, the b65_nd3 timing: two checkpoints end close together, main
 * gets ONE row out, and the third checkpoint ends while an earlier row is
 * still unsent. Before the fix that third row shared a mailbox with the
 * unsent one and was dropped, and being the last row nothing reported it. */
static void present_rows_wait(const struct hw_telemetry_config* cfg) {
	assert(hw_telemetry_init(cfg));
	present_own = true;
	present_checkpoint(1);
	present_checkpoint(2);
	portal_notice_pump();
	assert(present_main_sends_one() && present_sent_n == 1);
	portal_notice_pump(); /* an earlier row is in the mailbox again, unsent */
	present_checkpoint(3);
	for(unsigned i = 0; i < 6; i++) { portal_notice_pump(); present_main_sends_one(); }
	printf("travel_present rows sent for 3 checkpoints: %u (seq", present_sent_n);
	for(unsigned i = 0; i < present_sent_n; i++) printf(" %u", present_sent[i].seq);
	puts(")");
	fflush(stdout); /* the count must reach the log when the next line fails */
	assert(present_sent_n == 3 && "no row is dropped while a later one waits");
#ifndef PRESENT_FIX_RED
	uint32_t seq = present_sent[0].seq, lost = present_sent[0].lost;
	for(unsigned i = 0; i < 3; i++)
		assert(present_sent[i].seq == seq + i && present_sent[i].frames == i + 1
			&& present_sent[i].lost == lost && "oldest first, each row its own checkpoint");
	assert(hw_present_lost == lost);
	/* Three rows unsent: a fourth checkpoint has nowhere to go. It is not
	 * written over a waiting row; its seq is skipped and the count is public
	 * at once (every diagnostic row carries hw_present_lost, test_hw_telemetry),
	 * so it reaches the PC even when no travel_present row follows. */
	present_sent_n = 0;
	present_checkpoint(1); present_checkpoint(2);
	portal_notice_pump(); /* one in the mailbox, two behind it */
	present_checkpoint(3);
	present_checkpoint(9);
	assert(hw_present_lost == lost + 1);
	for(unsigned i = 0; i < 6; i++) { portal_notice_pump(); present_main_sends_one(); }
	assert(present_sent_n == 3);
	for(unsigned i = 0; i < 3; i++)
		assert(present_sent[i].seq == seq + 3 + i && present_sent[i].frames == i + 1
			&& present_sent[i].lost == lost);
	/* ...and the next row that does get a place names it too (seq gap + lost). */
	present_checkpoint(4);
	portal_notice_pump();
	assert(present_main_sends_one() && present_sent_n == 4);
	assert(present_sent[3].seq == seq + 7 && present_sent[3].lost == lost + 1
		&& present_sent[3].frames == 4);
	portal_notice_pump(); /* main notes the empty mailbox: queue empty again */
#endif
	present_own = false;
	hw_telemetry_shutdown();
	puts("PASS travel_present: rows wait in order (b65_nd3 timing), overflow counted");
}
/* TRAVEL-FIX: frames are counted once per frame the display latched for the
 * first time; the same framebuffer scanned again, another checkpoint's frame
 * and an ordinary frame are not frames. A gap of 0.1 s takes one scheduler
 * sample. PRESENT-FIX: the server only queues the finished row; main's pump
 * puts the oldest one into the one mailbox when that is empty. */
static void present_accounting(void) {
	struct hw_telemetry_config cfg = {.enabled=true, .host="127.0.0.1",
		.port=39017, .run_id="travel-present", .profile="heartbeat_selftest"};
	portal_notice_enable(true);
#ifdef PRESENT_FIX_RED
	present_rows_wait(&cfg);
	exit(0);
#endif
	assert(hw_telemetry_init(&cfg));
	present_rows = 0;
	uint32_t late = portal_notice_late_count();
	/* 1: no display at all: the request times out after 100 ms (late). */
	uint32_t a = portal_notice_begin(true);
	assert(a && (a & 1u) && portal_notice_late_count() == late + 1);
	portal_notice_retrace(0);     /* an old gameplay frame scanned again */
	portal_notice_retrace(a - 2); /* another checkpoint's frame */
	portal_notice_retrace(a);     /* first notice frame */
	portal_notice_retrace(0);     /* the same notice frame scanned again */
	portal_notice_retrace(0);
	portal_notice_retrace(a);     /* second notice frame */
	thread_msleep(130);
	portal_notice_retrace(0);     /* frozen for > 0.1 s: one more sample */
	portal_notice_retrace(0);     /* next threshold is 0.4 s: no sample */
	portal_notice_end(a);
	assert(!portal_notice_active() && present_rows == 0 && "the server only queues the row");
	portal_notice_pump();
	assert(present_rows == 1 && hw_telemetry_diag_pending(HW_DIAG_PRESENT));
	const struct hw_present_diag* d = &present_seen[0];
	assert(d->token == a && d->seq == 1 && d->lost == 0 && d->late == late + 1);
	assert(d->frames == 2 && "repeated scans and foreign frames are not frames");
	assert(d->gap_max_us >= 100000 && d->total_us >= 230000 && d->total_us >= d->gap_max_us);
	assert(d->samples == 2 && d->s[0][0] >= 100000 && d->s[1][0] >= 100000
		&& d->s[0][4] == 255 && "PC has no scheduler view");
	/* 2: a display that answers at once: no timeout, healthy gap. The row
	 * waits behind row 1 until the real mailbox is empty (here: a telemetry
	 * restart stands for "main sent it"). */
	portal_notice_displayed(a + 1);
	uint32_t b = portal_notice_begin(false);
	assert(b == a + 1 && portal_notice_late_count() == late + 1);
	for(unsigned i = 0; i < 5; i++) { portal_notice_retrace(b); portal_notice_retrace(0); }
	portal_notice_end(b);
	portal_notice_pump();
	assert(present_rows == 1 && "row 1 is still in the mailbox");
	hw_telemetry_shutdown();
	assert(hw_telemetry_init(&cfg));
	portal_notice_pump();
	assert(present_rows == 2 && present_seen[1].frames == 5 && present_seen[1].samples == 0);
	assert(present_seen[1].gap_max_us < 100000 && present_seen[1].seq == 2 && present_seen[1].lost == 0);
	assert(hw_telemetry_diag_pending(HW_DIAG_PRESENT));
	hw_telemetry_shutdown();
	assert(hw_telemetry_init(&cfg)); /* row 2 sent as well */
	portal_notice_pump(); /* nothing waits, nothing is staged */
	assert(present_rows == 2 && !hw_telemetry_diag_pending(HW_DIAG_PRESENT));
	hw_telemetry_shutdown();
	present_token = b;
	present_rows_wait(&cfg);
	/* A disabled notice requests nothing and queues nothing. */
	assert(hw_telemetry_init(&cfg));
	portal_notice_enable(false);
	assert(!portal_notice_begin(true));
	portal_notice_end(0);
	portal_notice_pump();
	assert(present_rows == 2);
	hw_telemetry_shutdown();
	puts("PASS travel_present: fresh frames vs repeated scans, gap, samples, seq/lost");
}
int main(int argc, char** argv) {
	if(argc > 1 && !strncmp(argv[1], "guest_", 6)) {
		/* test_travel_notice_equiv.py: the real guest travel of
		 * test_checkpoint_order under this binary's fixed clocks. */
		region_archive_test_clock(1700000000);
		guest_options(argc, argv);
		return guest_main(argv[1]);
	}
	present_accounting();
	test_fixture_dir("test_travel_stall_diag", s_fixture_WORLD_ROOT, sizeof s_fixture_WORLD_ROOT);
	char snapshot[180];
	snprintf(snapshot, sizeof snapshot, "%s-off", WORLD_ROOT);
	assert(clin_init()); assert(svin_init()); blocks_init(); items_init();
	region_archive_test_clock(1700000000);
	struct thread drain; assert(thread_create(&drain, drain_client, NULL, 64));
	const char* reasons[] = {"portal", "guest_travel", "destination"};
	for(unsigned kind = 0; kind < 3; kind++) {
		for(unsigned on = 0; on < 2; on++) {
			hw_telemetry_shutdown();
			if(on) {
				struct hw_telemetry_config cfg = {.enabled=true, .host="127.0.0.1",
					.port=39017, .run_id="travel-diag", .profile="heartbeat_selftest"};
				assert(hw_telemetry_init(&cfg));
			}
			rows = 0;
			struct server_local server;
			saved_then_picked_up(&server);
   assert(s_wall_clock_calls && "the engine wall clock must be intercepted");
			bool ok = kind == 2 ? server_local_checkpoint_travel_destination(&server.worlds[0])
				: server_local_test_checkpoint_live_world(&server, reasons[kind]);
			assert(ok && rows == on);
			if(on) {
				assert(strstr(row, "\"event\":\"travel_checkpoint\""));
				assert(strstr(row, reasons[kind]));
				assert(strstr(row, "\"undo_journal_us\":") && strstr(row, "\"level_dat_us\":"));
				assert(strstr(row, "\"published_chunks\":") && strstr(row, "\"payload_bytes\":"));
				assert(hw_telemetry_diag_pending(kind == 2 ? HW_DIAG_TRAVEL_DESTINATION : HW_DIAG_TRAVEL));
			}
			discard_server(&server);
			if(on) compare_files(snapshot, WORLD_ROOT);
			else { test_fixture_rm_rf(snapshot); g9io_copy_tree(WORLD_ROOT, snapshot); }
		}
	}
	hw_telemetry_shutdown();
	struct hw_telemetry_config cfg = {.enabled=true, .host="127.0.0.1",
		.port=39017, .run_id="travel-pair", .profile="heartbeat_selftest"};
	assert(hw_telemetry_init(&cfg));
	struct server_local server;
	saved_then_picked_up(&server);
	accepted = 0;
	assert(server_local_checkpoint_travel_destination(&server.worlds[0]));
	assert(server_local_test_checkpoint_live_world(&server, "guest_travel"));
	assert(accepted == 2 && "destination and guest commit must both be retained");
	discard_server(&server);
	hw_telemetry_shutdown(); drain_run = 0; thread_join(&drain);
	test_fixture_rm_rf(snapshot); test_fixture_dir_cleanup(WORLD_ROOT);
	printf("PASS fixed wall clock intercepted %u calls\n", s_wall_clock_calls);
 puts("PASS travel checkpoint rows: portal / guest_travel / destination");
	return 0;
}
