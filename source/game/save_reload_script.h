/* Copyright (c) 2026 CaveWii_v2 contributors
 * save_reload_3m (SPEC R12 real-Wii proof): the main-thread phase driver.
 *
 * Pure decision core (no engine calls): main.c fills a srs_obs each frame,
 * applies the srs_out (one-frame button press through menu_autopilot's
 * input seam, the world create / named-reload hooks, the marker emit) and
 * builds the verdict line from the server probe (network/save_reload_probe.h).
 *
 * Route: title -> create a fresh seeded world through the dialog's create
 * entry -> loaded -> server applies the fixture -> HOME opens the pause ->
 * DOWN to "Save and quit" -> CLICK -> the server saves and unloads -> title ->
 * the named autoload reopens the SAME folder through screen_select_world ->
 * loaded -> verdict. Every wait has its own budget; the total cap (170 s)
 * fires inside the 180 s profile window.
 *
 * Opt-in hw-run soak: the first cycle retains that full proof and then
 * saves/closes the reopened world. Another 49 cycles create fresh deduped
 * worlds, load, save and close them through the same UI hooks. Thus 50 new
 * worlds, one existing-world reload and 51 save/closes; no split host. Cycles
 * are paced evenly over the requested duration with TITLE dwells through
 * the normal frame loop. The server-owned fixture is never reset/reapplied
 * while its thread is running. Normal play and the default route are intact. */
#ifndef GAME_SAVE_RELOAD_SCRIPT_H
#define GAME_SAVE_RELOAD_SCRIPT_H

#include <stdbool.h>
#include <stdint.h>

#define SRS_TOTAL_CAP_MS 170000u
#define SRS_SETTLE_AFTER_FIXTURE_MS 8000u
/* Post-reload stability: the reopened world must stay loaded and in game
 * this long before the verdict (also gives the collector its >= 30 beats). */
#define SRS_POST_RELOAD_DWELL_MS 30000u
/* Opt-in S5: one full fixture reload, then 49 fresh-world save/close cycles.
 * Each cycle keeps its normal 170 s cap; no fixture reset races the server. */
#define SRS_SOAK_CYCLES 50u
#define SRS_SOAK_FINISH_GRACE_MS (SRS_TOTAL_CAP_MS + 30000u)

enum srs_phase {
	SRS_TITLE = 0,
	SRS_LOAD1,
	SRS_FIXTURE,
	SRS_PAUSE,
	SRS_FOCUS,
	SRS_CLICK,
	SRS_SAVING,
	SRS_RELOAD,
	SRS_DWELL,
	SRS_DONE,
	SRS_FAIL,
};

enum srs_button {
	SRS_BTN_NONE = 0,
	SRS_BTN_HOME,
	SRS_BTN_DOWN,
	SRS_BTN_CLICK,
};

struct srs_obs {
	uint32_t ms;	  /* since arm */
	bool title_ready; /* title screen current and the boot gate passed */
	bool world_loaded;
	bool ingame;	 /* screen_ingame current */
	bool pause;		 /* screen_pause current */
	bool focus_exit; /* the pause's focused row is Save and quit */
	bool exit_pending;
	bool stats_modal;
	uint32_t probe_applied, probe_loads, probe_saves, probe_after_loads;
};

struct srs_out {
	enum srs_button press; /* held for exactly this frame */
	bool create_world;	   /* once */
	bool arm_reload;	   /* once */
	const char* marker;	   /* phase marker to emit this frame, or NULL */
};

struct srs_state {
	enum srs_phase phase;
	uint32_t phase_ms, last_press_ms, fixture_ms;
	unsigned presses, loaded_edges;
	bool prev_loaded, created, reload_armed;
	bool close_after_reload, closing, generic;
	const char* reason; /* failure reason (static string) */
};

void srs_init(struct srs_state* st);
void srs_init_soak_cycle(struct srs_state* st, bool first);
void srs_tick(struct srs_state* st, const struct srs_obs* o,
			  struct srs_out* out);
const char* srs_phase_name(enum srs_phase p);
/* UI10-DRV (card 10 merge gate H1): true while the driver owns the pause
 * menu -- HOME, DOWN to "Save and quit", the Select and the frame it lands
 * (SRS_PAUSE / SRS_FOCUS / SRS_CLICK). There the device answers "no
 * pointer", so card 10's settled-pointer rule lets the D-pad + Select act
 * (a live mouse/IR would turn the Select into a no-op or a highlight move). */
bool srs_pointer_owned(const struct srs_state* st);

/* ---- device wiring (save_reload_script.c, main thread) ---------------- */
struct save_reload_hooks {
	bool (*emit)(const char* line);
	bool (*create_world)(void);
	bool (*arm_reload)(const char* folder);
};
void save_reload_arm(const struct save_reload_hooks* hooks,
					 const char* run_id);
bool save_reload_armed(void);
/* Once per frame, before the screens read input. */
void save_reload_frame(const struct srs_obs* obs, const char* world_folder);
/* menu_autopilot_force_button's first question: the driver's press. */
bool save_reload_force_button(int button, bool* out);
/* The input_pointer script installed by save_reload_arm: answers "no
 * pointer" (returns true, *available = false) while the armed, unfinished
 * driver owns the pause (srs_pointer_owned); returns false otherwise so the
 * native pointer path runs. Exposed for the unit pin. */
bool save_reload_pointer_script(float* x, float* y, float* angle,
								bool* available);
/* NULL until the run is over; then "ok" or the failure reason. */
const char* save_reload_status(void);

#endif
