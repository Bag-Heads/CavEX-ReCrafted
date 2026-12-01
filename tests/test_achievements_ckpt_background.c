/* STATS-HITCH (maintainer 2026-11-30, "Full Beta-like fix (Recommended)"):
 * the PERIODIC 30 s world autosave checkpoint (sub GE_CHECKPOINT_AUTOSAVE)
 * writes the stats profile only for an unsaved achievement unlock (or the
 * progress-incomplete flag) or a failed last write. Plain counters (jump,
 * walk, play time, ...) wait for achievements_tick's deadline: a write once
 * the oldest unsaved change is 5 minutes old, with or without checkpoints.
 * Any other checkpoint (portal / guest travel / world change, sub 0) still
 * writes, as do session end and Save & Quit. Before this every autosave
 * started the cooperative profile write (SD fsync/rename on the Wii main
 * thread, ~0.2 s frame on b17 far_walk_6m), because STATS-PARITY makes play
 * time and distance dirty every frame. Ages use a uint32 clock that wraps
 * modulo 2^32; the cases below drive it across INT32_MAX and UINT32_MAX.
 *
 * Beta 1.7.3 cite: StatFileWriter.func_27178_d:194-199 runs every tick from
 * Minecraft.runTick:937 and hands a dirty map to StatsSyncher.func_27424_a
 * (a background ThreadStatSyncherSend) only when func_27420_b:164-165 says
 * the 100-tick countdown (field_27427_l = 100, StatsSyncher:130) is over;
 * Minecraft.displayGuiScreen:408, changeWorld:1256-1257 and
 * shutdownMinecraftApplet:447-448 write synchronously. Beta never ties the
 * stats write to the world autosave.
 *
 * Every case runs and reports; the exit code is 1 if any check failed. */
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

#ifndef GE_CHECKPOINT_AUTOSAVE
#define GE_CHECKPOINT_AUTOSAVE 1u /* older trees: the sub is simply ignored */
#endif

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

#ifdef ACH_HAS_PERSIST_CLOCK
static uint32_t fake_clock(void) { return s_clock_ms; }
#endif

static void emit(unsigned kind, unsigned sub, int32_t cm) {
	struct game_event ev = {0};
	ev.kind = kind; ev.sub = sub; ev.authority = GE_AUTH_CLIENT;
	ev.who = (struct actor_ident){.slot = 0, .generation = 100};
	if(kind == GE_MOVED) ev.u.move.cm = cm;
	game_event_emit(&ev);
}

static void boundary(unsigned kind, unsigned sub) {
	game_event_emit(&(struct game_event){.kind = kind, .sub = sub,
		.authority = GE_AUTH_SERVER, .who = {.slot = 0, .generation = 100}});
}

static void play_and_walk(void) {
	emit(GE_TICK, GE_TICK_NOT_RIDING, 0);
	emit(GE_MOVED, GE_MOVE_WALK, 43);
}

static struct ach_status status_of(unsigned slot) {
	struct ach_status st;
	assert(achievements_debug_status(slot, &st));
	return st;
}

static uint32_t on_disk(const char* id, uint32_t stat_id) {
	enum stats_load_status st;
	stats_profile_load(s_stats, id, &s_loaded, &st);
	if(st != STATS_LOAD_OK) return UINT32_MAX;
	return stats_counter_total(&s_loaded.general[stat_general_index(stat_id)]);
}

static uint32_t ach_on_disk(const char* id, int ach) {
	enum stats_load_status st;
	stats_profile_load(s_stats, id, &s_loaded, &st);
	if(st != STATS_LOAD_OK) return UINT32_MAX;
	return stats_counter_total(&s_loaded.ach[ach]);
}

static void finish_save(void) {
	for(unsigned n = 0; n < 200 && !achievements_save_durable(0); n++)
		achievements_tick();
}

/* One tick after `pre` was emitted; then enough frames for any write that
 * tick started to finish. Returns whether a write started or completed. */
static bool tick_wrote(void) {
	uint32_t serial = achievements_save_serial(0);
	achievements_tick();
	bool started = achievements_save_busy(0);
	for(unsigned n = 0; n < 200 && achievements_save_busy(0); n++) achievements_tick();
	return started || achievements_save_serial(0) != serial;
}

static bool checkpoint_wrote(unsigned sub) {
	boundary(GE_SESSION_CHECKPOINT, sub);
	return tick_wrote();
}

static void start(const char* id) {
	assert(achievements_init(s_dir));
	assert(achievements_set_profiles(id, "ckptbgother"));
	achievements_set_cooperative_saves(true); /* as main.c sets it on the Wii */
	game_event_emit(&(struct game_event){.kind = GE_SESSION_BEGIN, .sub = ACH_MODE_LOCAL_WORLD,
		.authority = GE_AUTH_SERVER, .who = {.slot = 0, .generation = 100}});
	achievements_tick();
	assert(status_of(0).bound);
}

static void stop(void) {
	achievements_set_cooperative_saves(false);
	assert(achievements_shutdown());
}

static void test_counters_wait_unlock_writes(void) {
	puts("case: plain counters wait at an autosave; an unlock writes; session end writes");
	start("ckptbgone");
	for(unsigned n = 0; n < 600; n++) play_and_walk(); /* 30 s of play */
	achievements_tick();
	CHECK(status_of(0).dirty, "play time + walk are unsaved");
	CHECK(!checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave with only play time + walk dirty writes nothing");

	emit(GE_JUMPED, 0, 0);
	play_and_walk();
	CHECK(!checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave with a jump + walk dirty writes nothing");
	CHECK(status_of(0).dirty && on_disk("ckptbgone", 2010) != 1, "the jump is still unsaved");

	/* openInventory (achievement 0) unlocks: the next autosave writes, and
	 * the write carries every waiting counter with it. */
	emit(GE_INVENTORY_OPENED, 0, 0);
	CHECK(checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave after an achievement unlock writes");
	CHECK(ach_on_disk("ckptbgone", 0) == 1, "the unlock is on disk");
	CHECK(on_disk("ckptbgone", 2010) == 1, "the waiting jump is on disk");
	CHECK(on_disk("ckptbgone", 1100) == 601, "the waiting play time is on disk");
	CHECK(on_disk("ckptbgone", 2000) == 601u * 43u, "the waiting distance is on disk");

	/* A repeat of an unlocked achievement is a plain counter. */
	emit(GE_INVENTORY_OPENED, 0, 0);
	CHECK(!checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave after a repeat of an unlocked achievement writes nothing");

	for(unsigned n = 0; n < 20; n++) play_and_walk();
	emit(GE_JUMPED, 0, 0);
	CHECK(!checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave with counters only writes nothing (again)");
	boundary(GE_SESSION_END, 0);
	achievements_tick();
	finish_save();
	CHECK(!status_of(0).dirty, "session end leaves nothing unsaved");
	CHECK(on_disk("ckptbgone", 2010) == 2, "session end wrote the jump");
	CHECK(on_disk("ckptbgone", 1100) == 621, "session end wrote the play time");
	CHECK(on_disk("ckptbgone", 2000) == 621u * 43u, "session end wrote the distance");
	CHECK(ach_on_disk("ckptbgone", 0) == 2, "session end wrote the repeat count");
	stop();
}

static void test_save_and_quit_writes(void) {
	puts("case: Save & Quit flush writes waiting counters");
	start("ckptbgtwo");
	for(unsigned n = 0; n < 40; n++) play_and_walk();
	emit(GE_JUMPED, 0, 0);
	CHECK(!checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "autosave with counters only writes nothing");
	/* Save & Quit / power-off: screen_stats_save and achievements_shutdown
	 * flush every slot synchronously, whatever a checkpoint deferred. */
	CHECK(achievements_flush_all(), "achievements_flush_all succeeds");
	CHECK(!status_of(0).dirty, "nothing left unsaved");
	CHECK(on_disk("ckptbgtwo", 2010) == 1, "Save & Quit wrote the jump");
	CHECK(on_disk("ckptbgtwo", 1100) == 40, "Save & Quit wrote the play time");
	CHECK(on_disk("ckptbgtwo", 2000) == 40u * 43u, "Save & Quit wrote the distance");
	stop();
}

/* Astra r1 finding 1: server_local emits the same fact for a portal / guest
 * travel checkpoint (sub 0). That is a world change and must write. */
static void test_world_change_checkpoint_writes(void) {
	puts("case: a world-change (portal / travel) checkpoint writes counters, achievements already unlocked");
	start("ckptbgportal");
	emit(GE_INVENTORY_OPENED, 0, 0);
	CHECK(checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE), "first unlock written");
	emit(GE_JUMPED, 0, 0);
	play_and_walk();
	CHECK(checkpoint_wrote(0), "portal checkpoint with only counters dirty writes");
	CHECK(on_disk("ckptbgportal", 2010) == 1 && on_disk("ckptbgportal", 1100) == 1,
		"the portal checkpoint wrote the jump and play time");
	/* Repeat traversal: an autosave is already pending when the portal fact
	 * arrives (the emit folds them); the pending checkpoint must write. */
	emit(GE_JUMPED, 0, 0);
	boundary(GE_SESSION_CHECKPOINT, GE_CHECKPOINT_AUTOSAVE);
	CHECK(checkpoint_wrote(0), "portal checkpoint folded into a pending autosave still writes");
	CHECK(on_disk("ckptbgportal", 2010) == 2, "the repeat traversal wrote the second jump");
	stop();
}

/* Astra r1 finding 2: the 5-minute bound holds without any checkpoint, at
 * the default wait, measured on the persistence clock. */
static void test_deadline_without_checkpoints(uint32_t t0, const char* id, const char* label) {
	printf("case: 5-min deadline with no checkpoint at all, clock from %s\n", label);
#ifdef ACH_HAS_PERSIST_CLOCK
	s_clock_ms = t0;
	achievements_debug_set_persist_clock(fake_clock);
	start(id);
	emit(GE_JUMPED, 0, 0);
	play_and_walk();
	CHECK(!tick_wrote(), "a fresh counter change does not write");
	s_clock_ms = t0 + ACH_BACKGROUND_SAVE_MS - 1u;
	CHECK(!tick_wrote(), "one ms before 5 min: no write");
	s_clock_ms = t0 + ACH_BACKGROUND_SAVE_MS;
	CHECK(tick_wrote(), "at exactly 5 min (300000 ms): the tick writes");
	CHECK(on_disk(id, 2010) == 1 && on_disk(id, 1100) == 1, "the waited jump and play time are on disk");
	/* A change made after that write ages from when it is first seen. */
	uint32_t t1 = s_clock_ms + 1000u;
	s_clock_ms = t1;
	emit(GE_JUMPED, 0, 0);
	CHECK(!tick_wrote(), "a later change does not write at once");
	s_clock_ms = t1 + ACH_BACKGROUND_SAVE_MS - 1u;
	CHECK(!tick_wrote(), "the later change: no write before its own 5 min");
	s_clock_ms = t1 + ACH_BACKGROUND_SAVE_MS;
	CHECK(tick_wrote() && on_disk(id, 2010) == 2, "the later change is written at its own 5 min");
	stop();
	achievements_debug_set_persist_clock(NULL);
#else
	(void)t0; (void)id;
	CHECK(0, "a checkpoint-independent 5-min deadline exists (ACH_HAS_PERSIST_CLOCK)");
#endif
}

/* Astra r1 finding 2 + 3: a change left dirty by a cooperative snapshot
 * ages from the snapshot, across the wrap. */
static void test_inflight_snapshot_across_wrap(void) {
	puts("case: change made during a cooperative write, clock wrapping UINT32_MAX");
#ifdef ACH_HAS_PERSIST_CLOCK
	uint32_t t0 = UINT32_MAX - 1000u;
	s_clock_ms = t0;
	achievements_debug_set_persist_clock(fake_clock);
	start("ckptbgsnap");
	emit(GE_INVENTORY_OPENED, 0, 0); /* an unlock: the autosave writes */
	boundary(GE_SESSION_CHECKPOINT, GE_CHECKPOINT_AUTOSAVE);
	achievements_tick();
	CHECK(achievements_save_busy(0), "the unlock's write is in flight");
	emit(GE_JUMPED, 0, 0); /* after the snapshot */
	for(unsigned n = 0; n < 200 && achievements_save_busy(0); n++) achievements_tick();
	CHECK(status_of(0).dirty && on_disk("ckptbgsnap", 2010) != 1, "the post-snapshot jump is unsaved");
	s_clock_ms = t0 + ACH_BACKGROUND_SAVE_MS - 1u; /* wrapped past 0 */
	CHECK(!tick_wrote(), "one ms before 5 min after the snapshot (wrapped): no write");
	s_clock_ms = t0 + ACH_BACKGROUND_SAVE_MS;
	CHECK(tick_wrote() && on_disk("ckptbgsnap", 2010) == 1, "5 min after the snapshot (wrapped): written");
	stop();
	achievements_debug_set_persist_clock(NULL);
#else
	CHECK(0, "a wrap-safe persistence clock exists (ACH_HAS_PERSIST_CLOCK)");
#endif
}

/* Fable / Astra r2 race: the server thread emits a world-change checkpoint
 * (sub 0) while main is handling a pending autosave checkpoint. Linked with
 * -Wl,--wrap=thread_mutex_unlock: the hook emits that checkpoint right after
 * the Nth unlock of s_lock during the draining tick, for every N up to 12. */
static unsigned s_inject_after, s_unlocks;
static bool s_armed, s_injected;
void __real_thread_mutex_unlock(struct thread_mutex* m);
void __wrap_thread_mutex_unlock(struct thread_mutex* m) {
	__real_thread_mutex_unlock(m);
	if(s_armed && ++s_unlocks == s_inject_after) {
		s_armed = false; s_injected = true;
		boundary(GE_SESSION_CHECKPOINT, 0);
	}
}

static void test_world_change_during_autosave_drain(void) {
	puts("case: world-change checkpoint emitted while main drains a pending autosave");
	char id[24], what[96];
	for(unsigned point = 1; point <= 12; point++) {
		snprintf(id, sizeof(id), "ckptbgrace%u", point);
		start(id);
		emit(GE_INVENTORY_OPENED, 0, 0);
		assert(checkpoint_wrote(GE_CHECKPOINT_AUTOSAVE)); /* the unlock is durable */
		emit(GE_JUMPED, 0, 0);
		achievements_tick();
		boundary(GE_SESSION_CHECKPOINT, GE_CHECKPOINT_AUTOSAVE);
		s_inject_after = point; s_unlocks = 0; s_injected = false; s_armed = true;
		achievements_tick();
		s_armed = false;
		for(unsigned n = 0; n < 200; n++) achievements_tick();
		snprintf(what, sizeof(what), "unlock point %u (injected=%d): the world-change checkpoint wrote the jump",
			point, (int)s_injected);
		CHECK(!s_injected || (on_disk(id, 2010) == 1 && !status_of(0).dirty), what);
		stop();
	}
}

int main(void) {
	test_fixture_dir("test_achievements_ckpt_background_tmp", s_dir, sizeof(s_dir));
	make_dir(s_dir);
	snprintf(s_stats, sizeof(s_stats), "%s/stats", s_dir); /* achievements_init's stats folder */
	test_counters_wait_unlock_writes();
	test_save_and_quit_writes();
	test_world_change_checkpoint_writes();
	test_deadline_without_checkpoints(1000u, "ckptbgdl", "1 s");
	test_deadline_without_checkpoints(0x7fffffffu - 100000u, "ckptbgint", "INT32_MAX - 100 s (crosses INT32_MAX)");
	test_deadline_without_checkpoints(0xffffffffu - 100000u, "ckptbguint", "UINT32_MAX - 100 s (wraps to 0)");
	test_inflight_snapshot_across_wrap();
	test_world_change_during_autosave_drain();
	test_fixture_dir_cleanup(s_dir);
	if(s_failures) {
		printf("FAIL test_achievements_ckpt_background: %u check(s) failed\n", s_failures);
		return 1;
	}
	puts("PASS test_achievements_ckpt_background");
	return 0;
}
