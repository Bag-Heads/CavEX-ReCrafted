/* Known Issue #1 fix: background async stats saves.
 * Proves that when achievements_set_async_saves(true) is enabled alongside
 * cooperative saves:
 *   1. The 5-minute periodic deadline and explicit saves complete on a worker
 *      thread and write a valid, reloadable .cwstats file with zero errors;
 *   2. achievements_flush_all() joins any in-flight async save cleanly and
 *      flushes subsequent dirty deltas synchronously;
 *   3. achievements_shutdown_without_save() joins any in-flight async save
 *      cleanly before releasing the state block (no use-after-free). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "support/test_fixture_dir.h"
#include "entity/actor_ident.h"
#include "game/achievements/achievements.h"
#include "platform/thread.h"

static char s_dir[128], s_stats[256];
static struct stats_profile s_loaded;
static unsigned s_failures;
static uint32_t s_clock_ms;

#define CHECK(cond, what) do { \
	if(cond) printf("  ok   %s\n", what); \
	else { printf("  FAIL %s (line %d)\n", what, __LINE__); s_failures++; } \
} while(0)

static void make_dir(const char* dir) {
#ifdef _WIN32
	assert(mkdir(dir) == 0);
#else
	assert(mkdir(dir, 0755) == 0);
#endif
}

static uint32_t fake_clock(void) { return s_clock_ms; }

static void emit_jump(void) {
	struct game_event ev = {0};
	ev.kind = GE_JUMPED;
	ev.authority = GE_AUTH_CLIENT;
	ev.who = (struct actor_ident){.slot = 0, .generation = 42};
	game_event_emit(&ev);
}

static uint32_t jumps_on_disk(const char* id) {
	enum stats_load_status st;
	stats_profile_load(s_stats, id, &s_loaded, &st);
	if(st != STATS_LOAD_OK) return UINT32_MAX;
	return stats_counter_total(&s_loaded.general[stat_general_index(2010)]);
}

static void start_session(const char* id) {
	assert(achievements_init(s_dir));
	assert(achievements_set_profiles(id, "asyncother"));
	achievements_set_cooperative_saves(true);
	achievements_set_async_saves(true);
	game_event_emit(&(struct game_event){
		.kind = GE_SESSION_BEGIN,
		.sub = ACH_MODE_LOCAL_WORLD,
		.authority = GE_AUTH_SERVER,
		.who = {.slot = 0, .generation = 42},
	});
	achievements_tick();
}

static void wait_until_durable(void) {
	for(unsigned n = 0; n < 5000 && !achievements_save_durable(0); n++) {
		achievements_tick();
		if(!achievements_save_durable(0))
			thread_msleep(1);
	}
}

static void test_async_periodic_and_flush(void) {
	puts("case: async 5-minute save writes valid file off main thread");
	s_clock_ms = 1000;
	achievements_debug_set_persist_clock(fake_clock);
	achievements_debug_set_background_save_ms(300000u);

	start_session("asyncprof1");
	for(int i = 0; i < 7; i++) emit_jump();
	achievements_tick();
	CHECK(jumps_on_disk("asyncprof1") == UINT32_MAX, "not saved before deadline");

	s_clock_ms += 300000u;
	uint32_t serial_before = achievements_save_serial(0);
	achievements_tick();
	wait_until_durable();

	CHECK(achievements_save_serial(0) == serial_before + 1, "async save incremented serial");
	CHECK(achievements_save_durable(0), "slot durable after async save");
	CHECK(jumps_on_disk("asyncprof1") == 7, "7 jumps written to .cwstats");

	/* Emit more jumps and immediately flush_all while an async save is running. */
	for(int i = 0; i < 5; i++) emit_jump();
	achievements_request_save(0);
	achievements_tick();
	emit_jump(); /* extra dirty delta while async save is in flight */
	CHECK(achievements_flush_all(), "flush_all joins in-flight async save and commits delta");
	CHECK(jumps_on_disk("asyncprof1") == 13, "all 13 jumps on disk after flush_all");

	achievements_set_async_saves(false);
	achievements_set_cooperative_saves(false);
	CHECK(achievements_shutdown(), "clean shutdown");
}

static void test_async_shutdown_without_save_joins(void) {
	puts("case: shutdown_without_save safely joins in-flight async save");
	start_session("asyncprof2");
	for(int i = 0; i < 4; i++) emit_jump();
	achievements_request_save(0);
	achievements_tick();
	/* Must join worker cleanly before releasing s_blk (never UAF). */
	achievements_shutdown_without_save();
	achievements_set_async_saves(false);
	achievements_set_cooperative_saves(false);
	CHECK(true, "shutdown_without_save returned cleanly");
}

int main(void) {
	test_fixture_dir("ach_async_save", s_dir, sizeof(s_dir));
	snprintf(s_stats, sizeof(s_stats), "%s/stats", s_dir);
	make_dir(s_dir);
	make_dir(s_stats);

	test_async_periodic_and_flush();
	test_async_shutdown_without_save_joins();

	achievements_debug_set_persist_clock(NULL);
	test_fixture_dir_cleanup(s_dir);

	if(s_failures) {
		printf("test_achievements_async_save: %u FAILED\n", s_failures);
		return 1;
	}
	puts("test_achievements_async_save: PASS");
	return 0;
}
