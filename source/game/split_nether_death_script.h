/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_nether_death_3m (NETHER-DEATH-PROFILE): the host dies in the Nether
 * with a split-screen guest attached, on real hardware.
 *
 * WHAT RUNS. main.c arms split_dims_6m's guest-first (order 1) portal legs
 * for this profile and stops them the moment the host has followed the guest
 * into the Nether (both views in the Nether). From there this driver owns the
 * run:
 *   settle -> ONE disclosed lethal request (the test-only hook in
 *   server_local.c, which runs the production server_local_set_player_health
 *   with the host on foot in the Nether) -> the real death screen -> a
 *   released click through the entry grace, then the real Respawn hold
 *   (gstate.config_death_hold_respawn_ms, as host_vehicle_smoke_8m p3) ->
 *   the host respawns -> settle -> a SECOND lethal request near spawn in the
 *   Overworld -> Respawn again -> tail -> verdict.
 * The whole time the guest jumps in place (real owned input) and posts real
 * finished digs through its own mailbox (the split_actions_6m route) at
 * safe terrain cells around it, never portal, obsidian or a
 * cell next to a fluid, never the floor column under it.
 *
 * WHAT IT NEVER DOES. No damage, death, drop, respawn, save, checkpoint or
 * world-switch code: the lethal is the production health writer and every
 * later step is the production path a controller press takes.
 *
 * WHAT IT EMITS. One "nether_death" row per second and one per step change
 * (ungraded by every other profile), and the final row with the verdict; the
 * collector (tools/wii_telemetry_server.py NetherDeathEvidence) grades them.
 *
 * INERTNESS. Nothing here runs unless snd_arm() was handed an ARMED hw_run
 * config whose profile is split_nether_death_3m; the server hook refuses every
 * request unless main armed it for that profile. */

#ifndef GAME_SPLIT_NETHER_DEATH_SCRIPT_H
#define GAME_SPLIT_NETHER_DEATH_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "test_profiles.h"
#include "../platform/input_owner.h" /* struct input_player_frame */

struct hw_run_config;

/* ---- the server half (defined in source/network/server_local.c, inside the
 * existing test-only lethal hook; dormant unless armed) ------------------ */
enum snd_lethal_result {
	SND_LETHAL_NONE = 0,
	SND_LETHAL_APPLIED,         /* production health writer ran: health 0 */
	SND_LETHAL_REFUSED_DIM,     /* the host is not in the requested dimension */
	SND_LETHAL_REFUSED_STATE,   /* no body / still loading / already dead */
	SND_LETHAL_REFUSED_MOUNTED, /* the host rides something (on foot only) */
};
/* main.c only, from an armed split_nether_death_3m run. */
#if CW_TEST_PROFILES
void server_local_nether_death_arm(bool on);
bool server_local_nether_death_armed(void);
#else
/* CW_TEST_PROFILES=0 (test_profiles.h): server_local.c's lethal hook is not in
 * this build; it can never arm, and the server tick's armed() test folds
 * away. */
static inline void server_local_nether_death_arm(bool on) {
	(void)on;
}
static inline bool server_local_nether_death_armed(void) {
	return false;
}
#endif
/* One-shot request (any thread): false when unarmed, op == 0, or a request
 * is still pending. Consumed by the server's next stable unpaused update. */
bool server_local_nether_death_request(uint32_t op, int dimension);
/* The last consumed request's op and result (SND_LETHAL_NONE before any). */
enum snd_lethal_result server_local_nether_death_result(uint32_t* op);

/* ---- the driver (pure: main.c samples, the driver decides) ----------- */
#define SND_SETTLE_MS 4000u          /* both in the Nether -> first lethal */
#define SND_SECOND_SETTLE_MS 6000u   /* respawned -> second lethal */
#define SND_DEATH_UI_MS 5000u        /* lethal applied -> death screen */
#define SND_GRACE_MS 1200u           /* released click before the hold */
#define SND_HOLD_MAX_MS 8000u        /* hold -> death screen gone */
#define SND_RESPAWN_BOUND_MS 30000u  /* death screen -> respawned */
#define SND_TAIL_MS 10000u           /* after the second respawn */
#define SND_HANDOFF_MS 120000u       /* run start -> both in the Nether */
#define SND_TOTAL_MS 170000u         /* own cap inside the 180 s window */
#define SND_ROW_MS 1000u
#define SND_DIG_IDLE_MS 2000u        /* dig cadence outside a death window */
#define SND_DIG_DEATH_MS 500u        /* dig cadence inside a death window */
#define SND_JUMP_EVERY_TICKS 12u
#define SND_DIG_SCAN 4               /* +-x/z scan around the guest feet */
#define SND_DIG_DOWN 4
#define SND_DIG_UP 3

enum snd_step {
	SND_WAIT_NETHER = 0,
	SND_SETTLE1,
	SND_KILL1,
	SND_DEATH_UI1,
	SND_GRACE1,
	SND_HOLD1,
	SND_RESPAWN1,
	SND_SETTLE2,
	SND_KILL2,
	SND_DEATH_UI2,
	SND_GRACE2,
	SND_HOLD2,
	SND_RESPAWN2,
	SND_TAIL,
	SND_DONE,
	SND_FAILED,
};
const char* snd_step_name(enum snd_step step);

/* What main samples each frame. Dimensions are enum world_dim values
 * (-1 Nether, 0 Overworld); SND_NO_VIEW = no guest view. */
#define SND_NO_VIEW (-128)
struct snd_obs {
	uint32_t now_ms;         /* any monotonic ms */
	bool handoff;            /* main's split_dims legs ended in the Nether */
	int dim_v0, dim_v1;      /* what each split view shows */
	int srv_dim_host, srv_dim_guest; /* the server's body dimensions */
	bool host_alive;         /* host client body present, health > 0 */
	bool host_death_screen;  /* the death UI is up for the host */
	bool host_loading;       /* the host shows the load-world screen */
	bool world_switch_pending;
	uint32_t sim_ticks;      /* g_srv_sim_ticks (the heartbeat server_time) */
	uint32_t guest_digs;     /* server-applied guest digs (actor_actions) */
	uint32_t guest_pos_ok;   /* server-accepted guest movement samples */
	bool guest_present;      /* guest body present and in gameplay */
	/* R3 (b50_nd3): gstate.players[0].menu_host.recovery.phase (enum
	 * controller_recovery_phase) -- the split death view hands the host's
	 * frame to this recovery consumer first (main.c local_death_arbitrate) */
	int host_recovery_phase;
	/* R3 travel evidence (b50_nd1/nd4 nether_handoff_timeout), sampled by
	 * main only while the driver waits for the Nether: split_dims's own
	 * portal-leg state and the transfer rollbacks it publishes
	 * (split_dims_fill; NULL names = not sampled). */
	const char* dims_phase;   /* split_dims guest phase name */
	const char* host_phase;   /* split_dims host phase name */
	uint32_t guest_rb_id, host_rb_id;         /* sticky rolled-back requests */
	uint8_t guest_rb_reason, host_rb_reason;  /* server_transfer_rollback_reason */
	uint8_t transfer_state, transfer_actor;
	enum snd_lethal_result lethal; /* server_local_nether_death_result */
	uint32_t lethal_op;
	/* NETHER-RESPAWN (b51_nd1/nd2), diagnostic only: the host client's
	 * respawn refusal record (client_session respawn_failure_serial / enum
	 * respawn_failure_state) and the server's same-world transaction phase
	 * (enum host_respawn_phase), so a refused Respawn is named on the row
	 * instead of showing only as a hold timeout. */
	uint32_t respawn_failure_serial;
	int respawn_failure;
	int host_respawn_phase;
};

/* What main applies this frame. */
struct snd_actions {
	bool lethal_request;     /* post server_local_nether_death_request */
	uint32_t lethal_op;
	int lethal_dim;
	bool host_buttons_armed; /* the scripted host buttons (vs_apply_host) */
	bool host_click;         /* IB_GUI_CLICK held */
	bool host_pointer_owned;
	/* R3 (b50_nd3): the host's OWNED frame -- a connected, idle Nunchuk --
	 * from the kill until the host is back (and whenever it is dead or its
	 * controller recovery is up), exactly as host_vehicle_smoke_8m gives it
	 * (vehicle_smoke_script.c, "The same modal for P1"): the rig host has no
	 * device, so input_player_frame(0) is NULL, recovery reads LOST every
	 * frame and owns the death view before screen_death ever opens. An
	 * offered Resume gets one GUI_CLICK edge. The Respawn hold itself still
	 * arrives through the scripted host buttons. */
	bool host_frame_valid;
	struct input_player_frame host_frame;
	bool guest_jump;         /* IB_JUMP this frame */
	bool guest_dig;          /* choose a target and post one finished dig */
	const char* row;         /* a complete "nether_death" JSON object or NULL */
	const char* done;        /* profile status once finished ("ok"/code) */
};

/* Pure target choice from the guest's exact feet position (not rounded).
 * Nearest exposed, backed terrain top face within the 4-block eye reach,
 * with a clear ray, no adjacent fluid/fire, and the guest's 3x3 standing
 * surface and body columns preserved. Portal/frame/bedrock are never targets; an intact
 * frame may neighbour a target. Non-resident cells fail closed. */
bool snd_dig_target(float px, float py, float pz,
					bool (*block_at)(void* user, int x, int y, int z,
									 uint8_t* type),
					void* user, int out[3]);

/* Safe air destination backed by a reachable top face; main places dirt or
 * netherrack through the guest mailbox, then retries the ordinary dig. */
bool snd_place_target(float px, float py, float pz,
		bool (*block_at)(void*, int, int, int, uint8_t*), void* user, int out[3]);

struct snd_config {
	size_t run_id_len; /* hw_telemetry appends ,"run_id":"..." to rows */
};
#if CW_TEST_PROFILES
void snd_arm(const struct hw_run_config* cfg);
bool snd_armed(void);
#else
/* CW_TEST_PROFILES=0: split_nether_death_script.c is not in this build and
 * split_nether_death_3m is refused at --cw-profile; arming is a no-op and
 * every snd_armed() site in main.c folds away. */
static inline void snd_arm(const struct hw_run_config* cfg) {
	(void)cfg;
}
static inline bool snd_armed(void) {
	return false;
}
#endif
void snd_arm_config(const struct snd_config* cfg); /* tests */
void snd_reset(void);
/* One driver step. Zeroes `out`; unarmed it returns at once. */
void snd_frame(const struct snd_obs* obs, struct snd_actions* out);
/* main tells the driver what happened to the dig it asked for: posted (the
 * mailbox took it) or not (no target / refused; retried next cadence). */
void snd_dig_posted(bool posted, bool had_target);
/* main tells the driver that the row it was handed went out (true) or was
 * refused (false: the same row is offered again next frame). */
void snd_row_sent(bool sent);
enum snd_step snd_step_now(void);
const char* snd_fail_code(void);
bool snd_finished(void);

#endif
