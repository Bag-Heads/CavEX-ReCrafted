/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_guest_respawn_3m (GUEST-RESPAWN-PROFILE): the split-screen GUEST
 * dies in the Overworld and presses its REAL death-screen Respawn, on real
 * hardware, so GUEST-RESPAWN-STUCK can be reproduced and then proven.
 *
 * WHAT RUNS. An ordinary generated world (seed 12345), host and guest
 * standing. Once both are alive and in gameplay:
 *   settle -> ONE disclosed lethal request for the GUEST (the test-only hook
 *   in server_local.c, which runs the production health writer for the
 *   guest body on foot in the Overworld) -> the guest's real death screen ->
 *   a released frame through the entry grace -> GUI_CLICK pressed and held
 *   on Respawn until the screen commits (gui.death_hold_respawn_ms; a single
 *   click when that is 0) -> WAIT, never Leave, until the guest is alive and
 *   in gameplay again (press 1, measured);
 *   settle -> the server is asked to arm a ONE-SHOT far respawn target for
 *   the guest's next respawn (SGR-FAR-PRESS2, below) -> a second lethal ->
 *   Respawn again (press 2, at the far target) -> once that
 *   respawn is LOADING: Leave game on the same death screen (GUI_DOWN, then
 *   the Leave hold; it counts only while press 2 is STILL LOADING with no
 *   server answer -- otherwise respawn2_ended_before_leave) -> the guest session is gone -> the auto-join is let go
 *   (Join again) -> the guest lands dead -> Respawn (press 3, measured) ->
 *   tail -> verdict.
 * Every press is the guest's own owned input frame fed into
 * screen_death_owner_update (main.c local_death_arbitrate), exactly what
 * a second controller delivers. Each press is made ONCE; a respawn that
 * does not arrive is reported, never pressed again.
 *
 * PASS (collector GuestRespawnEvidence): the guest is alive and
 * local_gameplay_ready within SGR_RESPAWN_BOUND_MS of press 1 and of press
 * 3; the seconds are reported. On today's code the expected result is a
 * FAIL (the respawn stays LOADING; the server's LOADING bound answers
 * LOADING_FAILED -> "Retry Respawn" at ~30 s), named by the verdict.
 *
 * THE FAR TARGET (SGR-FAR-PRESS2, maintainer ruling 2026-11-27 "B"). On real
 * hardware a respawn at the already-loaded world spawn is alive ~0.1 s after
 * the press, before Leave can be held (rows r5_b15_A1_gr1/gr2:
 * leave_window_missed). So, test-only and disclosed, press 2 respawns at a
 * far column: the guest's normal no-bed plan column moved SGR_FAR_DX blocks
 * along +X, which must be fresh when it is armed: neither loaded nor in the
 * world's region store (so a re-used or autoloaded world that already
 * generated it is refused, never silently accepted; a region store that
 * cannot be read is refused too -- only a proven absence is fresh). ONLY the plan's
 * start X changes (server_local_prepare_guest_respawn); the production path
 * then does everything a real far respawn does (populate + push-up scan at
 * that column, LOADING, column send, readiness). It is used once and
 * cleared, so press 3 uses the normal plan; nothing is written to the
 * guest's spawn, bed, save or the world spawn. The far column's chunks are
 * generated like any chunk a player reaches. A refusal (no guest / not the
 * Overworld / a bed spawn / the column loaded or already on disk) or a press 2 that did
 * not use it ends the run with a setup code (far2_*), never a PASS. Press 2
 * is still never measured.
 *
 * WHAT IT NEVER DOES. No damage, death, drop, respawn, leave, join, save or
 * world code: the lethal is the production health writer and every later
 * step is the production path a controller press takes.
 *
 * WHAT IT EMITS. One "guest_respawn" row per second and one per step change
 * (ungraded by every other profile) with the client's respawn state, the
 * arrival ring's missing / mesh-pending counts and body clearance (the
 * respawn_target_ready inputs) and the server's guest respawn state; the
 * final row has the verdict. While a press is fresh (SGR_SHOT_MS) it asks
 * main for the periodic auto_screenshot (one frame a second).
 *
 * INERTNESS. Nothing here runs unless sgr_arm() was handed an ARMED hw_run
 * config whose profile is split_guest_respawn_3m; the server hook refuses
 * every request unless main armed it for that profile. CW_TEST_PROFILES=0:
 * the .c file is not built, the profile is not a name, and every armed()
 * predicate below is a constant false. */

#ifndef GAME_SPLIT_GUEST_RESPAWN_SCRIPT_H
#define GAME_SPLIT_GUEST_RESPAWN_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "test_profiles.h"
#include "../platform/input_owner.h" /* struct input_player_frame */

struct hw_run_config;

/* ---- the server half (source/network/server_local.c, test-only) ------- */
enum sgr_lethal_result {
	SGR_LETHAL_NONE = 0,
	SGR_LETHAL_APPLIED,         /* production health writer ran: guest 0 */
	SGR_LETHAL_REFUSED_DIM,     /* the guest is not in the Overworld */
	SGR_LETHAL_REFUSED_STATE,   /* no guest body / loading / already dead */
	SGR_LETHAL_REFUSED_MOUNTED, /* the guest rides something (on foot only) */
	/* answers to an SGR_OP_FAR request (SGR-FAR-PRESS2) */
	SGR_FAR_ARMED,              /* the guest's next respawn plan starts far */
	SGR_FAR_REFUSED_DIM,        /* the guest is not in the Overworld */
	SGR_FAR_REFUSED_STATE,      /* no live guest body / a respawn is open */
	SGR_FAR_REFUSED_BED,        /* the guest has a bed spawn (plan differs) */
	SGR_FAR_REFUSED_LOADED,     /* the far column is already loaded */
	SGR_FAR_REFUSED_ON_DISK,    /* the far column was generated before (it is
								 * in the world's region store) */
	SGR_FAR_REFUSED_UNKNOWN,    /* the region store could not be read, so
								 * "never generated" is not proven */
};

/* A request op is 24 bits (1..SGR_OP_MAX): the server publishes the op and
 * its result as ONE word (result << 24 | op), so a reader can never pair
 * one request's result with another request's op (Astra r1). */
#define SGR_OP_MAX 0x00FFFFFFu
/* A request op with this bit arms the one-shot far respawn target instead
 * of the lethal (the same one-shot request door and result word). */
#define SGR_OP_FAR 0x00800000u
/* Blocks along +X from the guest's normal no-bed plan column. 2048 = 128
 * chunks: far outside the spawn area and both players' loaded rings. */
#define SGR_FAR_DX 2048
/* sgr_srv_snapshot.far_state */
#define SGR_FAR_STATE_NONE 0
#define SGR_FAR_STATE_PENDING 1 /* armed, waiting for the next respawn plan */
#define SGR_FAR_STATE_USED 2    /* that plan started there; cleared (one-shot) */

/* The server's guest respawn state, published by the armed server update
 * (one relaxed store per word; a row may mix two adjacent updates, which is
 * telemetry, never a decision input beyond "phase" and "health"). */
#define SGR_CAP_PENDING 1u
#define SGR_CAP_RESERVED 2u
#define SGR_CAP_LANDING_ARMED 4u
#define SGR_CAP_LANDING_READY 8u
#define SGR_CAP_COMMITTED 16u
#define SGR_CAP_CLEANUP_CANCEL 32u
#define SGR_CAP_PUBLISH_PENDING 64u
struct sgr_srv_snapshot {
	int32_t actor;         /* 1 = a guest body exists */
	int32_t health;        /* guest body health (0 without a body) */
	int32_t phase;         /* enum guest_respawn_phase */
	int32_t ready;         /* guest_respawn_ready */
	int32_t loading_ticks; /* guest_respawn_cap.loading_ticks */
	int32_t col_sent;      /* arrival column: 1 sent, 0 resident unsent,
							* -1 not resident / no target */
	uint32_t cap;          /* SGR_CAP_* of guest_respawn_cap */
	uint32_t loading_exits_dead; /* LOADING ended with the guest still dead */
	uint32_t loading_timeouts;   /* ...after the full LOADING bound */
	/* the one-shot far respawn target (SGR-FAR-PRESS2) */
	int32_t far_state;     /* SGR_FAR_STATE_* */
	int32_t far_x, far_z;  /* its block column (valid unless NONE) */
};

#if CW_TEST_PROFILES
void server_local_guest_death_arm(bool on);
bool server_local_guest_death_armed(void);
/* One-shot request (any thread): false when unarmed, op == 0, op above
 * SGR_OP_MAX, or a request is still pending. Consumed by the server's next
 * stable update. */
bool server_local_guest_death_request(uint32_t op);
/* The last consumed request's op and result (SGR_LETHAL_NONE before any),
 * always of the SAME request (one word, one load). */
enum sgr_lethal_result server_local_guest_death_result(uint32_t* op);
/* The server's ONE publication point of a consumed request's (op, result)
 * pair: a single store of the packed word. Exposed so the hook test can
 * publish from one thread while another reads (no torn pair). */
void server_local_guest_death_publish(uint32_t op, enum sgr_lethal_result r);
void server_local_guest_death_snapshot(struct sgr_srv_snapshot* out);
/* server_local_prepare_guest_respawn's test-only call (server thread): when
 * the far target is PENDING, move the no-bed plan's start column to it and
 * mark it USED (true); otherwise touch nothing (false). */
bool server_local_guest_death_far_take(double* plan_x, double* plan_z);
#else
static inline void server_local_guest_death_arm(bool on) {
	(void)on;
}
static inline bool server_local_guest_death_armed(void) {
	return false;
}
#endif

/* ---- the driver (pure: main.c samples, the driver decides) ----------- */
#define SGR_READY_MS 90000u          /* run start -> both alive in gameplay */
#define SGR_SETTLE_MS 5000u          /* alive -> lethal */
#define SGR_FAR_WAIT_MS 5000u        /* far request -> the server's answer */
#define SGR_DEATH_UI_MS 5000u        /* lethal applied -> guest death screen */
#define SGR_GRACE_MS 1200u           /* released frames before the press */
#define SGR_HOLD_MAX_MS 8000u        /* press -> the screen commits */
#define SGR_RESPAWN_BOUND_MS 30000u  /* PASS: press -> alive + ready */
#define SGR_RESPAWN_OBSERVE_MS 35000u /* keep watching to name a failure */
#define SGR_LOADING_WAIT_MS 5000u    /* press 2 -> LOADING seen */
#define SGR_LEAVE_MAX_MS 8000u       /* Leave hold -> leave committed */
#define SGR_LEFT_MAX_MS 20000u       /* leave committed -> session idle */
#define SGR_JOIN_MAX_MS 30000u       /* auto-join released -> admitted */
#define SGR_TAIL_MS 5000u
#define SGR_SHOT_MS 20000u           /* auto_screenshot after each press */
#define SGR_TOTAL_MS 170000u         /* own cap inside the 180 s window */
#define SGR_ROW_MS 1000u
#define SGR_PRESSES 3u

enum sgr_step {
	SGR_WAIT_READY = 0,
	SGR_SETTLE1,
	SGR_KILL1,
	SGR_DEATH_UI1,
	SGR_GRACE1,
	SGR_HOLD1,
	SGR_RESPAWN1,
	SGR_SETTLE2,
	SGR_KILL2,
	SGR_DEATH_UI2,
	SGR_GRACE2,
	SGR_HOLD2,
	SGR_LOADING2,
	SGR_LEAVE_SELECT,
	SGR_LEAVE_HOLD,
	SGR_LEFT,
	SGR_JOIN,
	SGR_DEATH_UI3,
	SGR_GRACE3,
	SGR_HOLD3,
	SGR_RESPAWN3,
	SGR_TAIL,
	SGR_DONE,
	SGR_FAILED,
};
const char* sgr_step_name(enum sgr_step step);

/* What main samples each frame. */
struct sgr_obs {
	uint32_t now_ms;          /* any monotonic ms */
	bool host_ready;          /* host alive, world loaded, no switch/loading */
	/* the guest client session (gstate.players[1]) */
	bool g_session;           /* local_phase neither IDLE nor FAILED */
	bool g_idle;              /* local_phase == CLIENT_GUEST_IDLE */
	int g_local_phase;        /* enum client_guest_phase */
	bool g_ready;             /* local_gameplay_ready with a body */
	bool g_alive;             /* body present, health > 0 */
	bool g_death_ui;          /* death.active */
	int g_death_selected;     /* death.selected: 0 Respawn, 1 Leave game */
	int g_death_commit;       /* enum death_commit */
	bool g_exit_pending, g_exit_failed;
	bool g_respawn_loading;   /* local_respawn_loading */
	bool g_ack_pending;       /* local_respawn_ack_send_pending */
	bool g_awaiting_commit;   /* local_respawn_awaiting_commit */
	uint32_t g_failure_serial; /* respawn_failure_serial */
	int g_failure;            /* enum respawn_failure_state */
	int g_recovery_phase;     /* menu_host.recovery.phase */
	/* the respawn_target_ready inputs at the guest's LOADING target, sampled
	 * by main only while that respawn is LOADING (-1 = not sampled) */
	int ring_missing, ring_mesh_pending, clearance;
	struct sgr_srv_snapshot srv;
	enum sgr_lethal_result lethal; /* server_local_guest_death_result */
	uint32_t lethal_op;
};

/* What main applies this frame. */
struct sgr_actions {
	bool lethal_request;      /* post server_local_guest_death_request */
	uint32_t lethal_op;
	/* The guest's OWNED frame (a connected Nunchuk), from the kill until the
	 * guest is back, and whenever its controller recovery is up: the rig
	 * guest has no device, so without it recovery would own the death view
	 * (as split_nether_death_3m R3 found for the host). main passes it to
	 * the split owner loop for player 2 (local_death_arbitrate ->
	 * screen_death_owner_update). An offered Resume gets one GUI_CLICK edge. */
	bool guest_frame_valid;
	struct input_player_frame guest_frame;
	bool suppress_autojoin;   /* between the Leave and the Join */
	bool shots;               /* the periodic auto_screenshot, on */
	const char* row;          /* a complete "guest_respawn" JSON object */
	const char* done;         /* profile status once finished ("ok"/code) */
};

struct sgr_config {
	size_t run_id_len; /* hw_telemetry appends ,"run_id":"..." to rows */
};
#if CW_TEST_PROFILES
void sgr_arm(const struct hw_run_config* cfg);
bool sgr_armed(void);
#else
static inline void sgr_arm(const struct hw_run_config* cfg) {
	(void)cfg;
}
static inline bool sgr_armed(void) {
	return false;
}
#endif
void sgr_arm_config(const struct sgr_config* cfg); /* tests */
void sgr_reset(void);
/* One driver step. Zeroes `out`; unarmed it returns at once. */
void sgr_frame(const struct sgr_obs* obs, struct sgr_actions* out);
/* main tells the driver that the row it was handed went out (true) or was
 * refused (false: the same row is offered again next frame). */
void sgr_row_sent(bool sent);
enum sgr_step sgr_step_now(void);
const char* sgr_fail_code(void);
bool sgr_finished(void);
/* press k (0..2): ms from the committed press to alive + ready, -1 */
int32_t sgr_respawn_ms(unsigned k);

#endif
