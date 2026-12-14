/* Copyright (c) 2026 CaveWii_v2 contributors
 * PORTALSCREEN: exercise the real transfer checkpoint on the archive owner.
 * The simulated presenter uses only notice atomics: it never drains RPCs or
 * takes the server/world locks held while server_transfer_step waits.
 * argv: host|single|guest|delayed|timeout|rollback|baseline [snapshot-directory] [mutation-trace-file].
 */
#include "support/owner_swap_harness.h"
#include "network/server_transfer.h"
#include "network/region_archive.h"
#include "game/gui/portal_notice.h"

static unsigned io_calls, io_active, io_receipted, premature_io;
static ptime_t request_time;
static double first_io_ms;
static uint32_t pending_wrong;
static uint32_t running, receipt, observed;
static uint32_t observed_who; /* PORTAL-NOTICE-PANE: travellers + 0x100 once seen */
static unsigned delay_ms;
static bool miss_receipt, inject_fault;
static FILE* mutation_trace;
static void trace_observer(int op, const char* path, uint64_t a, uint64_t b) {
	const char* relative = path;
	size_t n = strlen(split_path);
	if(path && !strncmp(path, split_path, n)) relative = path + n;
	fprintf(mutation_trace, "%d %s %llu %llu\n", op, relative ? relative : "-",
		(unsigned long long)a, (unsigned long long)b);
}
static void payload_observer(void) {
	uint32_t token = portal_notice_active();
	io_calls++;
	if(token) {
		io_active++;
		if(io_active == 1 && token == __atomic_load_n(&observed, __ATOMIC_ACQUIRE))
			first_io_ms = time_diff_ms(request_time, time_get());
		if(__atomic_load_n(&pending_wrong, __ATOMIC_ACQUIRE)) premature_io++;
		if(token == __atomic_load_n(&receipt, __ATOMIC_ACQUIRE))
			io_receipted++;
	}
	if(inject_fault && token) {
		inject_fault = false;
		region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_SYNC);
	}
}
static void* presenter(void* unused) {
	(void)unused;
	uint32_t previous = 0;
	while(__atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
		uint32_t token = portal_notice_active();
		if(token && token != previous) {
			previous = token;
			request_time = time_get();
			__atomic_store_n(&pending_wrong, 1, __ATOMIC_RELEASE);
			__atomic_store_n(&observed, token, __ATOMIC_RELEASE);
			__atomic_store_n(&observed_who,
				0x100u | portal_notice_travellers(token), __ATOMIC_RELEASE);
			portal_notice_displayed(token - 2);
			thread_msleep(20);
			if(delay_ms) thread_msleep(delay_ms);
			if(!miss_receipt) {
				/* A stale frame must not release the current request. */
				__atomic_store_n(&pending_wrong, 0, __ATOMIC_RELEASE);
				__atomic_store_n(&receipt, token, __ATOMIC_RELEASE);
				portal_notice_displayed(token);
			}
		}
		thread_msleep(1);
	}
	return NULL;
}
/* Preserve exact files BEFORE fixture teardown; external comparison includes
 * every byte (timestamps fixed by region_archive_test_clock), no masks. */
static void snapshot(const char* src, const char* dst) {
#ifdef _WIN32
	assert(_mkdir(dst) == 0);
#else
	assert(mkdir(dst, 0777) == 0);
#endif
	DIR* dir = opendir(src);
	assert(dir);
	struct dirent* e;
	while((e = readdir(dir))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		char from[1024], to[1024];
		snprintf(from, sizeof(from), "%s/%s", src, e->d_name);
		snprintf(to, sizeof(to), "%s/%s", dst, e->d_name);
		if(test_fixture_is_dir(src, e->d_name)) snapshot(from, to);
		else {
			FILE* in = fopen(from, "rb");
			FILE* out = fopen(to, "wb");
			assert(in && out);
			unsigned char bytes[4096];
			size_t n;
			while((n = fread(bytes, 1, sizeof(bytes), in)))
				assert(fwrite(bytes, 1, n, out) == n);
			assert(!ferror(in));
			assert(fclose(in) == 0 && fclose(out) == 0);
		}
	}
	closedir(dir);
}
int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "host";
	bool baseline = !strcmp(which, "baseline");
	bool rollback = !strcmp(which, "rollback");
	bool guest = !strcmp(which, "guest");
	assert(baseline || rollback || guest || !strcmp(which, "single") || !strcmp(which, "host")
		|| !strcmp(which, "delayed") || !strcmp(which, "timeout"));
	delay_ms = !strcmp(which, "delayed") ? 30 : 0;
	miss_receipt = !strcmp(which, "timeout");
	harness_init();
	region_archive_test_clock(1700000000u);
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	if(!strcmp(which, "single")) {
		guest_release(s);
		clin_update_drain();
		check(!s->guest_actor && !s->guest_gameplay, "single: no guest body or gameplay partner at host request");
	}
	struct server_player* actor = guest ? s->guest_actor : &s->player;
	uint32_t id = 0;
	check(server_transfer_request(s, actor, WORLD_DIM_NETHER, &id)
		== SERVER_TRANSFER_OK, "real transfer request accepted");
	portal_notice_enable(!baseline);
	uint32_t late_before = portal_notice_late_count();
	struct thread display;
	__atomic_store_n(&running, 1, __ATOMIC_RELEASE);
	assert(thread_create(&display, presenter, NULL, 64));
	inject_fault = rollback;
	region_archive_test_payload_hook(payload_observer);
	if(argc > 3) {
		mutation_trace = fopen(argv[3], "wb");
		assert(mutation_trace);
		region_archive_test_trace(trace_observer);
	}
	ptime_t start = time_get();
	enum server_transfer_state st = SERVER_TRANSFER_IDLE;
	for(unsigned i = 0; i < 4000; i++) {
		/* Unlike tick(), no autosave/world mutation can run before or after
		 * the checkpoint. All archive IO stays on its creating thread. */
		server_transfer_step(s);
		clin_update_drain();
		st = server_transfer_state_of(s, id);
		if(st == SERVER_TRANSFER_CAPACITY || st == SERVER_TRANSFER_COMMIT_READY
			|| st == SERVER_TRANSFER_ROLLED_BACK) break;
		assert(time_diff_s(start, time_get()) < 20);
	}
	region_archive_test_payload_hook(NULL);
	region_archive_test_trace(NULL);
	if(mutation_trace) assert(fclose(mutation_trace) == 0);
	__atomic_store_n(&running, 0, __ATOMIC_RELEASE);
	thread_join(&display);
	check(io_calls > 0, "actual checkpoint payload IO executed");
	check(st == (rollback ? SERVER_TRANSFER_ROLLED_BACK : SERVER_TRANSFER_CAPACITY)
		|| (!rollback && st == SERVER_TRANSFER_COMMIT_READY),
		"unchanged checkpoint outcome (or rollback on injected durability failure)");
	if(!baseline) {
		check(premature_io == (miss_receipt ? io_active : 0u), "stale receipt cannot release save before exact receipt or timeout");
		check(miss_receipt ? first_io_ms >= 90.0 : first_io_ms < 100.0, "receipt timing distinguishes bounded timeout from normal/delayed presentation");
		check(io_active > 0, "notice active inside actual save IO");
		check(__atomic_load_n(&observed, __ATOMIC_ACQUIRE) != 0,
			"presenter observes request without acquiring server/world locks");
		check((__atomic_load_n(&observed, __ATOMIC_ACQUIRE) & 1u) != 0,
			"entering title token identifies Nether");
		/* PORTAL-NOTICE-PANE: the real transfer names its own traveller, so
		 * main gives only that player's split pane the loading screen. */
		check(__atomic_load_n(&observed_who, __ATOMIC_ACQUIRE)
			== (0x100u | PORTAL_NOTICE_PLAYER(guest ? 1u : 0u)),
			"notice names the travelling player (host = Player 1, guest = Player 2)");
		check(miss_receipt ? io_receipted == 0 : io_receipted > 0,
			"checkpoint sees exact receipt under normal/delayed schedule");
		check(portal_notice_late_count() - late_before == (miss_receipt ? 1u : 0u),
			"timeout proceeds and counts exactly once; normal/delayed do not time out");
	}
	check(portal_notice_active() == 0, "notice clears after checkpoint success/failure");
	printf("checkpoint: io=%u active=%u receipted=%u late=%u elapsed=%.3f\n",
		io_calls, io_active, io_receipted,
		portal_notice_late_count() - late_before, time_diff_s(start, time_get()));
	if(argc > 2) snapshot(split_path, argv[2]);
	portal_notice_enable(false);
	teardown(s);
	return harness_result("test_portal_notice_transfer", which);
}

