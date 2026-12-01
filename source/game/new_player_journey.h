/* Copyright (c) 2026 CaveWii_v2 contributors. Rig-only T9 driver. */
#ifndef NEW_PLAYER_JOURNEY_H
#define NEW_PLAYER_JOURNEY_H
#include <stdbool.h>
#include <stdint.h>

enum npj_phase { NPJ_TITLE, NPJ_PACKS, NPJ_IMPORT, NPJ_APPLY, NPJ_WORLD,
	NPJ_PLAY, NPJ_DIG, NPJ_PLACE, NPJ_SETTLE, NPJ_PAUSE, NPJ_SAVING,
	NPJ_REOPEN, NPJ_VERIFY, NPJ_POWER, NPJ_CHECKS, NPJ_DONE, NPJ_FAIL };
enum npj_screen { NPJ_OTHER_SCREEN, NPJ_TITLE_SCREEN, NPJ_PACKS_SCREEN,
	NPJ_IMPORT_SCREEN, NPJ_WORLD_SCREEN, NPJ_CREATE_SCREEN, NPJ_GAME_SCREEN,
	NPJ_PAUSE_SCREEN, NPJ_CREDITS_SCREEN };
enum npj_button { NPJ_NONE, NPJ_UP, NPJ_DOWN, NPJ_LEFT, NPJ_RIGHT,
	NPJ_CLICK, NPJ_CLOSE, NPJ_HOME, NPJ_PAGE, NPJ_SCROLL };
enum npj_import { NPJ_IMPORT_RUNNING, NPJ_IMPORT_DONE,
	NPJ_IMPORT_FAILED, NPJ_IMPORT_CANCELLED };
enum npj_jar { NPJ_JAR_UNSPECIFIED, NPJ_JAR_PRESENT, NPJ_JAR_ABSENT };
enum npj_dupe { NPJ_DUPE_NONE, NPJ_DUPE_PAINTING, NPJ_DUPE_RECORD };
struct npj_options { bool new_world, power_quit; int cancel_at, play_seconds;
	enum npj_jar jar; enum npj_dupe dupe_check; bool expect_recovery;
	const char* open_world; };
struct npj_obs {
	uint32_t ms;
	enum npj_screen screen;
	const char* unexpected_screen;
	bool no_jar_message;
	bool title_ready, import_available, import_focused, busy, applied;
	bool backdrop_ready, backdrop_failed, loaded, broken, placed;
	bool exit_focused, exit_pending, verified, verify_failed, power_ready;
	enum npj_import import_state;
	int percent;
	bool recovery_notice, recovery_bytes, checks_failed;
	const char* checks_reason;
	bool dupe_ready;
	unsigned dupe_id, dupe_count, dupe_results, dupe_uses;
	/* Next controller navigation step, computed from read-only screen focus. */
	enum npj_button title_button, world_button;
	bool create_editing, create_details;
	const char* world_failure;
};
struct npj_out {
	enum npj_button button;
	bool walk, aim, dig, place, snapshot, power_request, cancel_dispatched;
	bool dupe_request;
	const char *step, *reason;
	bool ok;
};
struct npj_state {
	bool armed, cancel_sent, imported, no_jar, power_sent, quit_sent;
	enum npj_phase phase;
	uint32_t phase_ms, last_press_ms, play_ms;
	struct npj_options options;
	struct npj_out out;
	const char* failure;
	bool recovery_seen;
	bool apply_checked;
};
/* Main publishes request once; server publishes all observations before status
 * with release/acquire. No engine pointers or cross-thread fixture writes. */
extern unsigned npj_dupe_request, npj_dupe_status;
extern unsigned npj_dupe_id, npj_dupe_count, npj_dupe_results, npj_dupe_uses;
extern const char* npj_dupe_failure;
/* Always compiled, zero-initialized and inert until an enabled hw_run arms it. */
extern struct npj_state new_player_journey;
void npj_init(struct npj_state* s, bool armed, struct npj_options options);
void npj_tick(struct npj_state* s, const struct npj_obs* o);
#endif
