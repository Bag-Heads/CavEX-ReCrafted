/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_menus_perf_5m (SPLITMENU-PERF) -- the menu frame-time measurement
 * robot. TEST-PROFILE builds only (CW_TEST_PROFILES=1); in the shipping build
 * the profile is not a name and every predicate below is a constant false.
 *
 * WHAT IT MEASURES. On one fresh disposable world, with no human at the
 * console: first FULL SCREEN (one view, player 1 only), then SPLIT (two
 * views, both players with the same menu open at the same time), each of
 *     ingame (no menu: the baseline of that mode),
 *     bag (the survival inventory; the creative picker in a creative world),
 *     chest, large chest, furnace, dispenser.
 * Each menu is held open SMP_HOLD_MS while the robot moves the highlight and
 * clicks (pick, swap, put), and one `window` row reports that hold: frame
 * time p50 / p95 / max / mean, the GP-finish and vsync waits, the CPU rest,
 * immediate draw calls and quads of the whole frame, world display-list
 * calls, the server tick's random-tick / block-tick split and MEM1 free. The robot records numbers; it grades NO threshold --
 * the budget is the lead's (card SPLITMENU-PERF).
 *
 * HOW IT OPENS A MENU. The bag through the real gameplay OPEN role
 * (IB_OPEN_INVENTORY); a container by the production SRPC_BLOCK_PLACE on the
 * fixture block from that player's own source (an empty-hand right-click:
 * the server opens the window, the client shows it). The fixture -- the four
 * containers, filled, and both inventories filled -- is the server's
 * (server_local.c, split_menus_perf fixture, armed by this profile only and
 * bound to the rig world's folder). Every claim is OBSERVED production state
 * (which menu is drawn for which player); a marker never means "sent".
 *
 * PURE. No engine call in this file: main.c fills a smp_ctx each frame and
 * applies the smp_out; the five things the driver cannot do itself are
 * hooks, which is what makes the phase machine drivable in a PC test
 * (tests/test_split_menus_perf_script.c).
 *
 * INERT. Nothing runs unless split_menus_perf_arm() was called, which main.c
 * does for hw_run profile split_menus_perf_5m only. Unarmed, _frame() writes
 * a zeroed smp_out and returns, the force-button and pointer scripts answer
 * "not mine", and _status() is NULL. */

#ifndef GAME_SPLIT_MENUS_PERF_SCRIPT_H
#define GAME_SPLIT_MENUS_PERF_SCRIPT_H

#include <stdbool.h>
#include <stdint.h>

#include "test_profiles.h"

#define SMP_PROFILE "split_menus_perf_5m"
/* The ONE folder base this profile creates (the create dialog's own entry,
 * deduped with "-", never deleting). The server fixture refuses any world
 * whose folder does not start with it. */
#define SMP_RIG_FOLDER "cw_split_menus"
#define SMP_RIG_DISPLAY "CW Split Menus"

/* Budgets (ms). The total cap fires inside the profile's 300 s window. */
#define SMP_TOTAL_MS 290000u
#define SMP_TITLE_MS 60000u
#define SMP_LOAD_MS 90000u
#define SMP_FIXTURE_MS 30000u
#define SMP_KIT_MS 15000u
#define SMP_JOIN_MS 60000u
#define SMP_JOIN_DWELL_MS 3000u /* the split layout animates in */
#define SMP_OPEN_MS 8000u
#define SMP_CLOSE_MS 8000u
#define SMP_SETTLE_MS 500u
#define SMP_HOLD_MS 12000u
/* A hold waits this much longer, at most, for its click triple to finish
 * (so the cursor is empty at the close) on a slow console. */
#define SMP_HOLD_GRACE_MS 3000u
/* Pacing is in MILLISECONDS, never frames: a press must not outrun the
 * server's 50 ms tick on a fast machine (the first PC run pressed every 6 ms
 * and its clicks landed on an unanswered window), and two runs at different
 * frame rates must send the same presses at the same times. */
#define SMP_PRESS_MS 250u	 /* between two presses in a hold */
#define SMP_REPRESS_MS 1000u /* before an open / close is sent again */
#define SMP_SCAN_MS 500u	 /* between two looks for the fixture */
/* Frame-time histogram: 500 us bins, the last one is "100 ms or more". */
#define SMP_HIST_BIN_US 500u
#define SMP_HIST_BINS 201u
#define SMP_HIST_ROW_MAX 64u /* bins written in one row; the rest counted */
/* A refused row is offered again each frame for at most this long. Then the
 * run ends by name ("emit_refused") whether or not telemetry ever admits
 * another row: the status does not wait on admission (round 2, Astra). The
 * 290 s total cap is checked on those frames too. Worst case to a status:
 * the total cap + one bounded retry of the fail row. */
#define SMP_EMIT_RETRY_MS 5000u

/* Beta block ids of the fixture (main.c pins them against blocks_data.h). */
#define SMP_ID_DISPENSER 23u
#define SMP_ID_CHEST 54u
#define SMP_ID_FURNACE 61u
#define SMP_ID_FURNACE_LIT 62u

/* What is DRAWN for a player (main.c's classification of production state). */
enum smp_open {
	SMP_OPEN_NONE = 0,
	SMP_OPEN_INVENTORY,
	SMP_OPEN_CREATIVE,
	SMP_OPEN_CHEST,
	SMP_OPEN_LARGE,
	SMP_OPEN_FURNACE,
	SMP_OPEN_DISPENSER,
	SMP_OPEN_OTHER, /* anything else: a wait never matches it */
	SMP_OPEN_COUNT,
};

enum smp_menu {
	SMP_MENU_INGAME = 0,
	SMP_MENU_BAG,
	SMP_MENU_CHEST,
	SMP_MENU_LARGE,
	SMP_MENU_FURNACE,
	SMP_MENU_DISPENSER,
	SMP_MENU_COUNT,
};

enum smp_mode { SMP_MODE_FULL = 0, SMP_MODE_SPLIT, SMP_MODE_COUNT };

enum smp_button {
	SMP_BTN_NONE = 0,
	SMP_BTN_OPEN,  /* IB_OPEN_INVENTORY */
	SMP_BTN_CLOSE, /* IB_INVENTORY */
	SMP_BTN_UP,
	SMP_BTN_DOWN,
	SMP_BTN_LEFT,
	SMP_BTN_RIGHT,
	SMP_BTN_CLICK, /* IB_GUI_CLICK */
	SMP_BTN_COUNT,
};

enum smp_step {
	SMP_STEP_TITLE = 0,
	SMP_STEP_LOAD,
	SMP_STEP_FIXTURE,
	SMP_STEP_KIT,
	SMP_STEP_JOIN,
	SMP_STEP_OPEN,
	SMP_STEP_SETTLE,
	SMP_STEP_HOLD,
	SMP_STEP_CLOSE,
	SMP_STEP_DONE,
	SMP_STEP_FAIL,
};

/* The frame that just ENDED (main.c measures; all microseconds / counts). */
struct smp_sample {
	uint32_t frame_us;	/* one main-loop period */
	uint32_t gpu_us;	/* gfx_flip_buffers: wait for the GP to finish */
	uint32_t vsync_us;	/* gfx_flip_buffers: wait for a free framebuffer */
	uint32_t draw_us;	/* main.c's draw section (world + HUD + menus), CPU */
	uint32_t render_us; /* world_render inside it */
	uint32_t screen_us; /* main.c's screen / menu update section */
	uint32_t calls;		/* immediate draw calls (gfx_draw_quads/_flt/_lines) */
	uint32_t quads;		/* quads in them */
	uint32_t dlcalls;	/* world display-list calls */
	/* The server tick's own split, as last published for the F3 overlay and
	 * the heartbeat (server_local.c s_dbg_rt_us / s_dbg_wt_us): random-tick
	 * and block-tick microseconds of the latest tick. On the one-core Wii
	 * that time comes out of the same frame. */
	uint32_t srv_rt_us, srv_wt_us;
};

struct smp_ctx {
	uint32_t now_ms;   /* any monotonic ms source; the driver rebases it */
	bool title_ready;  /* title screen current, boot gate passed */
	bool world_loaded; /* loaded, no switch pending, host has a body */
	bool creative;	   /* gstate.config_creative */
	bool guest_ready;  /* guest bound, gameplay ready, has a body */
	bool host_pos_valid;
	int hx, hy, hz;		 /* the host's block position */
	unsigned view_count; /* views drawn this frame */
	uint8_t open[2];	 /* enum smp_open, per player */
	/* Non-empty slots of the player's open window (container + its bag
	 * rows), or of window 0 when none is open. */
	uint16_t items[2];
	/* The open window's cumulative server-accepted click replies
	 * (window_container.accept_serial); 0 when none is open. */
	uint32_t accepts[2];
	/* Diagnosis only (the fail row): each player's visible_window (-1 =
	 * none) and menu-host mode, and player 1's full-screen screen as main.c
	 * numbers it (0 ingame, 1 inventory, 2 creative picker, 3 chest,
	 * 4 furnace, 5 dispenser, 6 title, 7 loading, 8 pause, 9 anything else).
	 * Never read by the phase machine. */
	int16_t diag_window[2];
	uint8_t diag_host_mode[2];
	uint8_t diag_screen;
	struct smp_sample last;
};

/* What main.c applies this frame. Zeroed when unarmed. */
struct smp_out {
	/* The guest must not auto-join while the full-screen half runs. */
	bool suppress_autojoin;
	/* SPLIT half: main supplies BOTH owned frames (connected, floor
	 * controller glyphs, no pointer) carrying press[p]. */
	bool own_frames;
	/* FULL half: press[0] goes through the global one-frame button seam
	 * (menu_autopilot_force_button), as the menus_dwell walker's does. */
	uint8_t press[2]; /* enum smp_button */
};

struct smp_hooks {
	/* hw_telemetry_emit_observer_retry(line). May refuse; the driver keeps
	 * the exact line and offers it again next frame, and does not advance. */
	bool (*emit)(const char* line);
	/* SRPC_BLOCK_PLACE {x,y,z, top face, empty hand} from that player's own
	 * source (slot 0 generation 0 / slot 1 guest generation). */
	bool (*rpc_open)(unsigned player, int x, int y, int z);
	/* The CLIENT world's block id; false while the column is not resident. */
	bool (*block_at)(int x, int y, int z, uint32_t* id);
	/* screen_sworld_create_from_dialog(SMP_RIG_DISPLAY, SMP_RIG_FOLDER, ..,
	 * creative): a fresh deduped folder, never a delete. */
	bool (*create_world)(bool creative);
	/* MEM1 free bytes (newlib free + arena); 0 where it is not measured. */
	uint32_t (*mem1_free)(void);
};

#if CW_TEST_PROFILES
const char* smp_menu_name(unsigned menu);
const char* smp_mode_name(unsigned mode);
const char* smp_open_name(unsigned open);
const char* smp_step_name(unsigned step);
/* What `menu` must be observed as; the bag is the picker in a creative
 * world. */
enum smp_open smp_expected_open(enum smp_menu menu, bool creative);
void split_menus_perf_arm(const struct smp_hooks* hooks, const char* run_id,
						  bool creative);
bool split_menus_perf_armed(void);
/* Once per frame, before the screens and the split pass read input. */
void split_menus_perf_frame(const struct smp_ctx* ctx, struct smp_out* out);
/* NULL until the run is over AND its last row was admitted or its bounded
 * retry (SMP_EMIT_RETRY_MS) ran out; then "ok" or the failure reason. A run
 * whose last row was never admitted is never "ok" ("emit_refused"). */
const char* split_menus_perf_status(void);
/* menu_autopilot_force_button's question, FULL half only. */
bool split_menus_perf_force_button(int button, bool* out);
/* input_pointer script: "no pointer" while the armed driver runs. */
bool split_menus_perf_pointer_script(float* x, float* y, float* angle,
									 bool* available);
/* The enum input_button a press stands for, or -1 (SMP_BTN_NONE). */
int split_menus_perf_button(uint8_t press);
/* Observation for tests. */
enum smp_step split_menus_perf_step(void);
void split_menus_perf_test_reset(void);
#else
static inline bool split_menus_perf_armed(void) {
	return false;
}
static inline const char* split_menus_perf_status(void) {
	return (const char*)0;
}
static inline bool split_menus_perf_force_button(int button, bool* out) {
	(void)button;
	(void)out;
	return false;
}
#endif

#endif
