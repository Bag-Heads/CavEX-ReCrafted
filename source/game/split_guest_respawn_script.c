/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_guest_respawn_3m driver (GUEST-RESPAWN-PROFILE). Contract in
 * split_guest_respawn_script.h. Pure: no engine calls, everything it sees
 * comes in struct sgr_obs and everything it does goes out in sgr_actions. */

#include "split_guest_respawn_script.h"

#include <stdio.h>
#include <string.h>

#include "../platform/controller_events.h"
#include "gui/screen_death.h" /* enum death_commit */
#include "hw_run.h"

#define SGR_RELEASE_MS 300u     /* released frames before the Leave select */
#define SGR_SELECT_MAX_MS 2000u /* GUI_DOWN -> Leave game selected */
#define SGR_LEAVE_AFTER_MS 500u /* LOADING seen -> Leave select begins */
#define SGR_SRV_LOADING 2       /* enum guest_respawn_phase LOADING */

static struct {
	bool armed;
	enum sgr_step step;
	bool started;
	uint32_t base_ms, ms, step_ms;
	uint32_t op;
	int32_t kill_ms[2];
	uint32_t deaths, respawns, presses;
	/* press k: driver ms the screen committed it, and ms after it to each
	 * milestone of that respawn (-1 = not seen) */
	int32_t press_ms[SGR_PRESSES];
	int32_t t_load[SGR_PRESSES], t_cready[SGR_PRESSES],
		t_sent[SGR_PRESSES], t_srv_alive[SGR_PRESSES],
		t_alive[SGR_PRESSES];
	uint32_t serial_at_press;
	int cur;               /* press whose milestones are being timed, -1 */
	int32_t leave_ms, left_ms, join_ms; /* after press 2 / leave / release */
	uint32_t join_release_ms;
	uint32_t shot_until;
	bool hold_started, down_sent;
	bool resume_edge;
	uint32_t g_resumes;
	enum sgr_lethal_result lethal;
	/* SGR-FAR-PRESS2: the far-target request before the second lethal:
	 * 0 not asked, 1 asked, 2 the server armed it */
	int far_req;
	enum sgr_lethal_result far_answer;
	/* rows */
	bool row_pending, final_sent;
	uint32_t last_row_ms;
	enum sgr_step last_row_step;
	char row[1600];
	char fail_buf[48];
	const char* fail;
	size_t run_id_len;
} S;

const char* sgr_step_name(enum sgr_step step) {
	switch(step) {
		case SGR_WAIT_READY: return "wait_ready";
		case SGR_SETTLE1: return "settle1";
		case SGR_KILL1: return "kill1";
		case SGR_DEATH_UI1: return "death_ui1";
		case SGR_GRACE1: return "grace1";
		case SGR_HOLD1: return "hold1";
		case SGR_RESPAWN1: return "respawn1";
		case SGR_SETTLE2: return "settle2";
		case SGR_KILL2: return "kill2";
		case SGR_DEATH_UI2: return "death_ui2";
		case SGR_GRACE2: return "grace2";
		case SGR_HOLD2: return "hold2";
		case SGR_LOADING2: return "loading2";
		case SGR_LEAVE_SELECT: return "leave_select";
		case SGR_LEAVE_HOLD: return "leave_hold";
		case SGR_LEFT: return "left";
		case SGR_JOIN: return "join";
		case SGR_DEATH_UI3: return "death_ui3";
		case SGR_GRACE3: return "grace3";
		case SGR_HOLD3: return "hold3";
		case SGR_RESPAWN3: return "respawn3";
		case SGR_TAIL: return "tail";
		case SGR_DONE: return "done";
		case SGR_FAILED: return "failed";
		default: return "unknown";
	}
}

void sgr_reset(void) {
	memset(&S, 0, sizeof S);
	S.cur = -1;
	S.kill_ms[0] = S.kill_ms[1] = -1;
	S.leave_ms = S.left_ms = S.join_ms = -1;
	for(unsigned k = 0; k < SGR_PRESSES; k++)
		S.press_ms[k] = S.t_load[k] = S.t_cready[k] = S.t_sent[k]
			= S.t_srv_alive[k] = S.t_alive[k] = -1;
}

void sgr_arm_config(const struct sgr_config* cfg) {
	sgr_reset();
	S.armed = true;
	S.run_id_len = cfg ? cfg->run_id_len : 0;
}

void sgr_arm(const struct hw_run_config* cfg) {
	sgr_reset();
	if(!cfg || !cfg->enabled
	   || cfg->profile != HW_RUN_PROFILE_SPLIT_GUEST_RESPAWN_3M
	   || !cfg->split_guest)
		return;
	sgr_arm_config(&(struct sgr_config) {.run_id_len = strlen(cfg->run_id)});
}

bool sgr_armed(void) {
	return S.armed;
}

enum sgr_step sgr_step_now(void) {
	return S.step;
}

const char* sgr_fail_code(void) {
	return S.fail;
}

bool sgr_finished(void) {
	return S.armed && (S.step == SGR_DONE || S.step == SGR_FAILED)
		&& S.final_sent;
}

int32_t sgr_respawn_ms(unsigned k) {
	return k < SGR_PRESSES && S.press_ms[k] >= 0 && S.t_alive[k] >= 0
		? S.t_alive[k] : -1;
}

static void sgr_enter(enum sgr_step step) {
	S.step = step;
	S.step_ms = S.ms;
	S.hold_started = S.down_sent = false;
}

static void sgr_fail(const char* code) {
	if(S.step == SGR_DONE || S.step == SGR_FAILED)
		return;
	S.fail = code;
	fprintf(stderr, "[guest_respawn] FAIL %s at %s (%u ms)\n", code,
			sgr_step_name(S.step), (unsigned)S.ms);
	sgr_enter(SGR_FAILED);
}

static void sgr_failf(const char* fmt, unsigned k) {
	snprintf(S.fail_buf, sizeof S.fail_buf, fmt, k);
	sgr_fail(S.fail_buf);
}

static bool sgr_back(const struct sgr_obs* o) {
	return o->g_alive && o->g_ready && !o->g_respawn_loading;
}

/* The milestones of the press being timed, first occurrence each. */
static void sgr_observe(const struct sgr_obs* o) {
	if(S.cur < 0)
		return;
	const unsigned k = (unsigned)S.cur;
	const int32_t d = (int32_t)(S.ms - (uint32_t)S.press_ms[k]);
	if(S.t_load[k] < 0 && o->g_respawn_loading)
		S.t_load[k] = d;
	if(S.t_cready[k] < 0 && (o->g_ack_pending || o->g_awaiting_commit))
		S.t_cready[k] = d;
	if(S.t_sent[k] < 0 && o->g_awaiting_commit)
		S.t_sent[k] = d;
	if(S.t_srv_alive[k] < 0 && o->srv.actor && o->srv.health > 0)
		S.t_srv_alive[k] = d;
	if(S.t_alive[k] < 0 && sgr_back(o))
		S.t_alive[k] = d;
}

static void sgr_list3(char* buf, size_t n, const int32_t v[SGR_PRESSES]) {
	snprintf(buf, n, "[%d,%d,%d]", (int)v[0], (int)v[1], (int)v[2]);
}

static void sgr_build_row(const struct sgr_obs* o, bool final) {
	char verdict[96] = "";
	if(final)
		snprintf(verdict, sizeof verdict, ",\"verdict\":\"%s\"",
				 S.fail ? S.fail : "ok");
	char press[40], load[40], cready[40], sent[40], salive[40], alive[40];
	sgr_list3(press, sizeof press, S.press_ms);
	sgr_list3(load, sizeof load, S.t_load);
	sgr_list3(cready, sizeof cready, S.t_cready);
	sgr_list3(sent, sizeof sent, S.t_sent);
	sgr_list3(salive, sizeof salive, S.t_srv_alive);
	sgr_list3(alive, sizeof alive, S.t_alive);
	const struct sgr_srv_snapshot* v = &o->srv;
	int n = snprintf(S.row, sizeof S.row,
		"{\"event\":\"guest_respawn\",\"v\":1,\"ms\":%u,\"step\":\"%s\","
		"\"deaths\":%u,\"presses\":%u,\"respawns\":%u,\"press_ms\":%s,"
		"\"t_loading\":%s,\"t_client_ready\":%s,\"t_ready_sent\":%s,"
		"\"t_srv_alive\":%s,\"t_alive\":%s,\"kill_ms\":[%d,%d],"
		"\"leave_ms\":%d,\"left_ms\":%d,\"join_ms\":%d,\"lethal\":%u,"
		"\"host_ready\":%d,"
		"\"g\":{\"phase\":%d,\"session\":%d,\"ready\":%d,\"alive\":%d,"
		"\"ui\":%d,\"sel\":%d,\"commit\":%d,\"exit\":[%d,%d],"
		"\"loading\":%d,\"ack_pending\":%d,\"awaiting_commit\":%d,"
		"\"failure_serial\":%u,\"failure\":%d,\"rec\":%d,\"resumes\":%u},"
		"\"ring\":[%d,%d,%d],"
		"\"srv\":{\"actor\":%d,\"health\":%d,\"phase\":%d,\"ready\":%d,"
		"\"loading_ticks\":%d,\"col_sent\":%d,\"cap\":%u,"
		"\"exits_dead\":%u,\"timeouts\":%u},"
		"\"far\":{\"req\":%d,\"answer\":%u,\"state\":%d,\"used\":%d,"
		"\"x\":%d,\"z\":%d},"
		"\"shots\":%d%s}",
		(unsigned)S.ms, sgr_step_name(S.step), (unsigned)S.deaths,
		(unsigned)S.presses, (unsigned)S.respawns, press, load, cready, sent,
		salive, alive, (int)S.kill_ms[0], (int)S.kill_ms[1],
		(int)S.leave_ms, (int)S.left_ms, (int)S.join_ms, (unsigned)S.lethal,
		o->host_ready ? 1 : 0,
		o->g_local_phase, o->g_session ? 1 : 0, o->g_ready ? 1 : 0,
		o->g_alive ? 1 : 0, o->g_death_ui ? 1 : 0, o->g_death_selected,
		o->g_death_commit, o->g_exit_pending ? 1 : 0,
		o->g_exit_failed ? 1 : 0, o->g_respawn_loading ? 1 : 0,
		o->g_ack_pending ? 1 : 0, o->g_awaiting_commit ? 1 : 0,
		(unsigned)o->g_failure_serial, o->g_failure, o->g_recovery_phase,
		(unsigned)S.g_resumes,
		o->ring_missing, o->ring_mesh_pending, o->clearance,
		(int)v->actor, (int)v->health, (int)v->phase, (int)v->ready,
		(int)v->loading_ticks, (int)v->col_sent, (unsigned)v->cap,
		(unsigned)v->loading_exits_dead, (unsigned)v->loading_timeouts,
		S.far_req, (unsigned)S.far_answer, (int)v->far_state,
		v->far_state == SGR_FAR_STATE_USED ? 1 : 0, (int)v->far_x,
		(int)v->far_z,
		S.ms < S.shot_until ? 1 : 0, verdict);
	if(n <= 0 || (size_t)n + S.run_id_len + 16u >= sizeof S.row)
		S.row[0] = '\0';
	S.row_pending = S.row[0] != '\0';
	S.last_row_ms = S.ms;
	S.last_row_step = S.step;
}

void sgr_row_sent(bool sent) {
	if(!sent)
		return;
	S.row_pending = false;
	if(S.step == SGR_DONE || S.step == SGR_FAILED)
		S.final_sent = true;
}

/* The guest's owned frame: connected, idle; the step adds its presses. */
static void sgr_frame_idle(struct sgr_actions* out) {
	out->guest_frame_valid = true;
	memset(&out->guest_frame, 0, sizeof out->guest_frame);
	out->guest_frame.connected = true;
	out->guest_frame.category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++)
		out->guest_frame.glyphs[b] = -1;
}

static void sgr_click(struct sgr_actions* out) {
	out->guest_frame.down[IB_GUI_CLICK] = true;
	if(!S.hold_started) {
		out->guest_frame.pressed[IB_GUI_CLICK] = true;
		S.hold_started = true;
	}
}

static bool sgr_frame_window(void) {
	return (S.step >= SGR_KILL1 && S.step <= SGR_RESPAWN1)
		|| (S.step >= SGR_KILL2 && S.step <= SGR_LEAVE_HOLD)
		|| (S.step >= SGR_DEATH_UI3 && S.step <= SGR_RESPAWN3);
}

/* The press that ends HOLDk: record it, time its respawn from here. */
static void sgr_pressed(const struct sgr_obs* o, unsigned k) {
	S.presses++;
	S.press_ms[k] = (int32_t)S.ms;
	S.cur = (int)k;
	S.serial_at_press = o->g_failure_serial;
	S.shot_until = S.ms + SGR_SHOT_MS;
	fprintf(stderr, "[guest_respawn] Respawn press %u committed at %u ms\n",
			k + 1u, (unsigned)S.ms);
}

static bool sgr_press_committed(const struct sgr_obs* o) {
	return o->g_death_commit == DEATH_COMMIT_RESPAWN || o->g_respawn_loading
		|| sgr_back(o);
}

/* DEATH_UI -> GRACE -> HOLD of death k (0, 1: killed here; 2: rejoined
 * dead). Returns after at most one transition. */
static void sgr_death_steps(const struct sgr_obs* o, struct sgr_actions* out,
							unsigned k, enum sgr_step ui) {
	const unsigned rel = (unsigned)S.step - (unsigned)ui;
	const uint32_t in = S.ms - S.step_ms;
	switch(rel) {
		case 0: /* DEATH_UI: the guest's real death screen */
			if(o->g_death_ui) {
				S.deaths++;
				sgr_enter((enum sgr_step)(ui + 1));
			} else if(in > SGR_DEATH_UI_MS)
				sgr_failf("death%u_screen_missing", k + 1u);
			return;
		case 1: /* GRACE: released frames through the entry grace */
			if(in >= SGR_GRACE_MS)
				sgr_enter((enum sgr_step)(ui + 2));
			return;
		case 2: /* HOLD: GUI_CLICK pressed once and held on Respawn */
			if(o->g_death_selected != 0) {
				sgr_failf("respawn%u_not_selected", k + 1u);
				return;
			}
			if(sgr_press_committed(o)) {
				sgr_pressed(o, k);
				sgr_enter(k == 0 ? SGR_RESPAWN1
						  : k == 1 ? SGR_LOADING2 : SGR_RESPAWN3);
				return;
			}
			if(in > SGR_HOLD_MAX_MS) {
				sgr_failf("respawn%u_hold_not_accepted", k + 1u);
				return;
			}
			sgr_click(out);
			return;
		default:
			sgr_fail("driver_step_invalid");
			return;
	}
}

/* SGR-FAR-PRESS2, first half of KILL2: ONE request (the lethal's own
 * one-shot door, op SGR_OP_FAR) for the far respawn target, then its
 * consumed answer. True once the server armed it; a refusal or no answer is
 * a named setup failure and the second lethal is never asked for. */
static bool sgr_far_armed(const struct sgr_obs* o, struct sgr_actions* out) {
	if(S.far_req == 2)
		return true;
	if(S.far_req == 0) {
		S.op = SGR_OP_FAR | 0x202u;
		S.far_req = 1;
		out->lethal_request = true;
		out->lethal_op = S.op;
		return false;
	}
	if(o->lethal_op == S.op && o->lethal != SGR_LETHAL_NONE) {
		S.far_answer = o->lethal;
		if(o->lethal == SGR_FAR_ARMED
		   && o->srv.far_state == SGR_FAR_STATE_PENDING) {
			fprintf(stderr, "[guest_respawn] far respawn target armed for "
							"press 2: column (%d,%d)\n", (int)o->srv.far_x,
					(int)o->srv.far_z);
			S.far_req = 2;
			S.step_ms = S.ms; /* the lethal's own wait starts now */
			return false;     /* the lethal is asked for next frame */
		}
		if(o->lethal == SGR_FAR_ARMED) {
			if(S.ms - S.step_ms > SGR_FAR_WAIT_MS)
				sgr_fail("far2_not_pending");
			return false; /* the snapshot word follows the answer */
		}
		sgr_fail(o->lethal == SGR_FAR_REFUSED_DIM ? "far2_refused_dim"
				 : o->lethal == SGR_FAR_REFUSED_BED ? "far2_refused_bed"
				 : o->lethal == SGR_FAR_REFUSED_LOADED ? "far2_refused_loaded"
				 : o->lethal == SGR_FAR_REFUSED_ON_DISK
					   ? "far2_refused_on_disk"
				 : o->lethal == SGR_FAR_REFUSED_UNKNOWN
					   ? "far2_refused_disk_unknown"
				 : o->lethal == SGR_FAR_REFUSED_STATE ? "far2_refused_state"
				 : "far2_answer_invalid");
		return false;
	}
	if(S.ms - S.step_ms > SGR_FAR_WAIT_MS)
		sgr_fail("far2_not_consumed");
	return false;
}

/* KILLk: one request, then its consumed result. */
static void sgr_kill(const struct sgr_obs* o, struct sgr_actions* out,
					 unsigned k) {
	if(k == 1 && !sgr_far_armed(o, out))
		return;
	if(S.kill_ms[k] < 0) {
		S.op = (k + 1u) * 0x101u;
		S.kill_ms[k] = (int32_t)S.ms;
		out->lethal_request = true;
		out->lethal_op = S.op;
		return;
	}
	if(o->lethal_op == S.op && o->lethal != SGR_LETHAL_NONE) {
		S.lethal = o->lethal;
		if(o->lethal == SGR_LETHAL_APPLIED)
			sgr_enter(k ? SGR_DEATH_UI2 : SGR_DEATH_UI1);
		else
			sgr_failf(o->lethal == SGR_LETHAL_REFUSED_DIM
						  ? "lethal%u_refused_dim"
						  : o->lethal == SGR_LETHAL_REFUSED_MOUNTED
						  ? "lethal%u_refused_mounted"
						  : "lethal%u_refused_state", k + 1u);
		return;
	}
	if(S.ms - S.step_ms > SGR_DEATH_UI_MS)
		sgr_failf("lethal%u_not_consumed", k + 1u);
}

/* RESPAWNk: wait (never Leave, never press again) until the guest is alive
 * and in gameplay; the server's own answers name a failure. */
static void sgr_respawn_wait(const struct sgr_obs* o, unsigned k) {
	const uint32_t since = S.ms - (uint32_t)S.press_ms[k];
	if(sgr_back(o)) {
		S.respawns++;
		fprintf(stderr, "[guest_respawn] respawn %u alive after %u ms\n",
				k + 1u, (unsigned)since);
		if(since > SGR_RESPAWN_BOUND_MS)
			sgr_failf("respawn%u_slow", k + 1u);
		else
			sgr_enter(k == 0 ? SGR_SETTLE2 : SGR_TAIL);
		return;
	}
	if(o->g_failure_serial != S.serial_at_press)
		sgr_failf("respawn%u_failed", k + 1u); /* LOADING_FAILED / RETRY */
	else if(since > SGR_RESPAWN_OBSERVE_MS)
		sgr_failf("respawn%u_stuck", k + 1u);
}

/* press 2's respawn is still LOADING and the server has not answered it
 * (LOADING_FAILED / RETRY bump the failure serial) */
static bool sgr_press2_loading(const struct sgr_obs* o) {
	return o->g_respawn_loading && o->g_failure_serial == S.serial_at_press;
}

static void sgr_step(const struct sgr_obs* o, struct sgr_actions* out) {
	const uint32_t in = S.ms - S.step_ms;
	switch(S.step) {
		case SGR_WAIT_READY:
			if(o->host_ready && o->g_session && o->g_ready && o->g_alive
			   && !o->g_respawn_loading) {
				fprintf(stderr, "[guest_respawn] both alive in gameplay at "
								"%u ms: settling\n", (unsigned)S.ms);
				sgr_enter(SGR_SETTLE1);
			} else if(S.ms > SGR_READY_MS)
				sgr_fail(o->g_ready ? "host_not_ready" : "guest_never_joined");
			return;
		case SGR_SETTLE1:
		case SGR_SETTLE2:
			if(in >= SGR_SETTLE_MS)
				sgr_enter(S.step == SGR_SETTLE1 ? SGR_KILL1 : SGR_KILL2);
			return;
		case SGR_KILL1:
		case SGR_KILL2:
			sgr_kill(o, out, S.step == SGR_KILL2);
			return;
		case SGR_RESPAWN1:
			sgr_respawn_wait(o, 0);
			return;
		case SGR_RESPAWN3:
			sgr_respawn_wait(o, 2);
			return;
		case SGR_LOADING2: {
			/* press 2's respawn must be LOADING when Leave is pressed */
			const uint32_t since = S.ms - (uint32_t)S.press_ms[1];
			/* SGR-FAR-PRESS2: press 2's plan must have started at the far
			 * target (the server's one-shot is USED). A press 2 that ended
			 * or reached the Leave point on any other plan is a setup
			 * failure; one that respawned before Leave AT the far target
			 * stays leave_window_missed. */
			const bool far_used = o->srv.far_state == SGR_FAR_STATE_USED;
			if(sgr_back(o)) {
				S.respawns++;
				sgr_fail(far_used ? "leave_window_missed" /* before Leave */
						 : "far2_not_used");
			} else if(o->g_failure_serial != S.serial_at_press)
				sgr_fail("respawn2_failed");
			else if(S.t_load[1] >= 0
					&& since - (uint32_t)S.t_load[1] >= SGR_LEAVE_AFTER_MS) {
				if(far_used)
					sgr_enter(SGR_LEAVE_SELECT);
				else
					sgr_fail("far2_not_used");
			}
			else if(S.t_load[1] < 0 && since > SGR_LOADING_WAIT_MS)
				sgr_fail("respawn2_not_loading");
			return;
		}
		case SGR_LEAVE_SELECT:
			/* released frames (the press-2 click re-arms), one GUI_DOWN
			 * edge, then idle until "Leave game" is selected */
			out->suppress_autojoin = true;
			if(sgr_back(o)) {
				S.respawns++;
				sgr_fail("leave_window_missed");
			} else if(!sgr_press2_loading(o))
				sgr_fail("respawn2_ended_before_leave");
			else if(o->g_death_selected == 1)
				sgr_enter(SGR_LEAVE_HOLD);
			else if(in > SGR_RELEASE_MS + SGR_SELECT_MAX_MS)
				sgr_fail("leave_not_selected");
			else if(in >= SGR_RELEASE_MS && !S.down_sent) {
				out->guest_frame.pressed[IB_GUI_DOWN] = true;
				out->guest_frame.down[IB_GUI_DOWN] = true;
				S.down_sent = true;
			}
			return;
		case SGR_LEAVE_HOLD:
			out->suppress_autojoin = true;
			if(o->g_exit_failed) {
				sgr_fail("leave_refused");
				return;
			}
			/* Astra r1: Leave counts only while press 2 is still LOADING.
			 * Every frame before the commit was checked below; on the
			 * commit frame itself a failure answer still voids it. */
			if(o->g_failure_serial != S.serial_at_press) {
				sgr_fail("respawn2_ended_before_leave");
				return;
			}
			if(o->g_exit_pending || o->g_death_commit == DEATH_COMMIT_EXIT
			   || !o->g_session) {
				S.leave_ms = (int32_t)(S.ms - (uint32_t)S.press_ms[1]);
				fprintf(stderr, "[guest_respawn] Leave game committed %d ms "
								"after press 2 (LOADING %s)\n",
						(int)S.leave_ms, o->g_respawn_loading ? "yes" : "no");
				sgr_enter(SGR_LEFT);
				return;
			}
			if(sgr_back(o)) {
				S.respawns++;
				sgr_fail("leave_window_missed");
				return;
			}
			if(!sgr_press2_loading(o)) {
				sgr_fail("respawn2_ended_before_leave");
				return;
			}
			if(in > SGR_LEAVE_MAX_MS) {
				sgr_fail("leave_hold_not_accepted");
				return;
			}
			sgr_click(out);
			return;
		case SGR_LEFT:
			out->suppress_autojoin = true;
			if(o->g_idle) {
				S.left_ms = (int32_t)(S.ms - (uint32_t)S.press_ms[1]);
				S.cur = -1;
				S.join_release_ms = S.ms;
				sgr_enter(SGR_JOIN);
			} else if(in > SGR_LEFT_MAX_MS)
				sgr_fail("leave_never_idle");
			return;
		case SGR_JOIN:
			/* the auto-join is the harness's Join (a second controller's
			 * claim): released here, nothing else */
			if(o->g_session && o->g_ready) {
				S.join_ms = (int32_t)(S.ms - S.join_release_ms);
				if(o->g_alive)
					sgr_fail("rejoin_landed_alive");
				else
					sgr_enter(SGR_DEATH_UI3);
			} else if(in > SGR_JOIN_MAX_MS)
				sgr_fail("rejoin_timeout");
			return;
		case SGR_TAIL:
			if(in >= SGR_TAIL_MS)
				sgr_enter(SGR_DONE);
			return;
		default:
			if(S.step >= SGR_DEATH_UI1 && S.step <= SGR_HOLD1)
				sgr_death_steps(o, out, 0, SGR_DEATH_UI1);
			else if(S.step >= SGR_DEATH_UI2 && S.step <= SGR_HOLD2)
				sgr_death_steps(o, out, 1, SGR_DEATH_UI2);
			else if(S.step >= SGR_DEATH_UI3 && S.step <= SGR_HOLD3)
				sgr_death_steps(o, out, 2, SGR_DEATH_UI3);
			return;
	}
}

/* The guest must hold a session wherever the run does not take it away. */
static bool sgr_session_owed(void) {
	return S.step >= SGR_SETTLE1 && S.step < SGR_TAIL
		&& S.step != SGR_LEAVE_HOLD && S.step != SGR_LEFT
		&& S.step != SGR_JOIN;
}

void sgr_frame(const struct sgr_obs* o, struct sgr_actions* out) {
	memset(out, 0, sizeof *out);
	if(!S.armed || !o)
		return;
	if(!S.started) {
		S.started = true;
		S.base_ms = o->now_ms;
	}
	S.ms = o->now_ms - S.base_ms;
	if(S.step == SGR_DONE || S.step == SGR_FAILED) {
		if(!S.final_sent) {
			if(!S.row_pending || S.last_row_step != S.step)
				sgr_build_row(o, true);
			out->row = S.row;
		} else
			out->done = S.fail ? S.fail : "ok";
		return;
	}
	sgr_observe(o);
	/* the frame first: a step adds its presses to it */
	const bool window = sgr_frame_window();
	if(window || (o->g_session && !o->g_alive)
	   || (o->g_session && o->g_recovery_phase != CONTROLLER_RECOVERY_NONE))
		sgr_frame_idle(out);
	if(S.ms > SGR_TOTAL_MS)
		sgr_fail("guest_respawn_deadline");
	else if(sgr_session_owed() && !o->g_session)
		sgr_fail("guest_lost");
	else
		sgr_step(o, out);
	if(S.step == SGR_DONE || S.step == SGR_FAILED) {
		memset(out, 0, sizeof *out);
		sgr_build_row(o, true);
		out->row = S.row;
		return;
	}
	/* an offered Resume gets one GUI_CLICK edge (it owns the frame first) */
	if(out->guest_frame_valid
	   && o->g_recovery_phase == CONTROLLER_RECOVERY_READY && !S.resume_edge) {
		out->guest_frame.pressed[IB_GUI_CLICK] = true;
		out->guest_frame.down[IB_GUI_CLICK] = true;
		S.resume_edge = true;
		S.g_resumes++;
	} else if(o->g_recovery_phase != CONTROLLER_RECOVERY_READY)
		S.resume_edge = false;
	out->shots = S.ms < S.shot_until;
	if(!S.row_pending
	   && (S.ms - S.last_row_ms >= SGR_ROW_MS || S.step != S.last_row_step))
		sgr_build_row(o, false);
	if(S.row_pending)
		out->row = S.row;
}
