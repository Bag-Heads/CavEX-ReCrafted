/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_nether_death_3m driver (NETHER-DEATH-PROFILE). Contract in
 * split_nether_death_script.h. Pure: no engine calls, everything it sees
 * comes in struct snd_obs and everything it does goes out in snd_actions. */

#include "split_nether_death_script.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../block/blocks_data.h"
#include "../platform/controller_events.h"
#include "hw_run.h"

static struct {
	bool armed;
	enum snd_step step;
	bool started;
	uint32_t base_ms; /* first frame's now_ms */
	uint32_t ms;      /* driver ms (now - base) */
	uint32_t step_ms; /* ms the current step began */
	uint32_t op;      /* last lethal op */
	uint32_t deaths, respawns;
	uint32_t death_ms;            /* death screen seen (driver ms) */
	int32_t d2r_ms[2], kill_ms[2];
	enum snd_lethal_result lethal;
	/* guest digs */
	uint32_t dig_last_post_ms;
	bool dig_owed;                /* posted, not yet applied */
	uint32_t dig_owed_since;      /* first unanswered post (driver ms) */
	uint32_t dig_base;            /* guest_digs at the last accept */
	bool dig_base_set;
	uint32_t dig_posts, dig_none, dig_refused;
	uint32_t gap_max_ms;
	/* R2 (Sol R119 P2): per death window k (kill -> respawn + 5 s): dig
	 * attempts, attempts with no target, server-applied digs, accepted
	 * guest movement samples */
	uint32_t w_attempts[2], w_none[2], w_digs[2], w_pos[2];
	enum snd_step gap_max_step;
	/* guest movement samples */
	uint32_t pos_last, pos_last_ms;
	bool pos_set;
	uint32_t move_gap_max_ms;
	/* world clock */
	uint32_t sim_last, sim_last_ms;
	bool sim_set;
	uint32_t sim_stall_max_ms;
	uint32_t jump_tick;
	bool p1_resume_edge;
	/* R3 travel: the last portal-leg signature put in a row */
	char legs_sig[96];
	char fail_buf[48];
	uint32_t p1_resumes;
	/* rows */
	bool row_pending;
	uint32_t last_row_ms;
	enum snd_step last_row_step;
	bool final_sent;
	char row[1024];
	const char* fail;
	size_t run_id_len;
} S;

const char* snd_step_name(enum snd_step step) {
	switch(step) {
		case SND_WAIT_NETHER: return "wait_nether";
		case SND_SETTLE1: return "settle1";
		case SND_KILL1: return "kill1";
		case SND_DEATH_UI1: return "death_ui1";
		case SND_GRACE1: return "grace1";
		case SND_HOLD1: return "hold1";
		case SND_RESPAWN1: return "respawn1";
		case SND_SETTLE2: return "settle2";
		case SND_KILL2: return "kill2";
		case SND_DEATH_UI2: return "death_ui2";
		case SND_GRACE2: return "grace2";
		case SND_HOLD2: return "hold2";
		case SND_RESPAWN2: return "respawn2";
		case SND_TAIL: return "tail";
		case SND_DONE: return "done";
		case SND_FAILED: return "failed";
		default: return "unknown";
	}
}

/* Fixture terrain is not necessarily native Nether terrain: b54_nd1's
 * DIM-1 arrival platform is grass over dirt. Keep this terrain-only list;
 * frame/portal/bedrock and interactive blocks are never excavation targets. */
static bool snd_diggable(uint8_t t) {
	return t == BLOCK_NETHERRACK || t == BLOCK_SOULSAND || t == BLOCK_GRAVEL
		|| t == BLOCK_GRASS || t == BLOCK_DIRT || t == BLOCK_STONE;
}

static bool snd_hazard(uint8_t t) {
	return t == BLOCK_WATER_FLOW || t == BLOCK_WATER_STILL
		|| t == BLOCK_LAVA_FLOW || t == BLOCK_LAVA_STILL || t == BLOCK_FIRE;
}

/* Keep the test driver scans rolled and out of snd_main_frame under Wii LTO. */
#if defined(__GNUC__) && !defined(__clang__)
#define SND_DIG_SIZE \
	__attribute__((noinline, optimize("Os", "no-unroll-loops", "no-peel-loops")))
#else
#define SND_DIG_SIZE
#endif
/* Traverse the actual aim segment, not a box-distance guess. Portal panes
 * have no collision; the obsidian frame still occludes the ray. */
static SND_DIG_SIZE bool snd_clear_ray(const float eye[3], const float aim[3],
		bool (*block_at)(void*, int, int, int, uint8_t*), void* user,
		const int target[3]) {
	int cell[3], step[3];
	float next[3], delta[3];
	for(int k = 0; k < 3; k++) {
		cell[k] = (int)floorf(eye[k]);
		float d = aim[k] - eye[k];
		step[k] = d > 0 ? 1 : d < 0 ? -1 : 0;
		delta[k] = step[k] ? 1.0F / fabsf(d) : INFINITY;
		next[k] = step[k] > 0 ? (cell[k] + 1 - eye[k]) * delta[k]
			: step[k] < 0 ? (eye[k] - cell[k]) * delta[k] : INFINITY;
	}
	for(;;) {
		if(cell[0] == target[0] && cell[1] == target[1]
		   && cell[2] == target[2])
			return true;
		uint8_t t;
		if(!block_at(user, cell[0], cell[1], cell[2], &t)
		   || (t != BLOCK_AIR && t != BLOCK_PORTAL))
			return false;
		float first = fminf(next[0], fminf(next[1], next[2]));
		if(first > 1.0F)
			return false;
		for(int k = 0; k < 3; k++)
			if(next[k] == first) {
				cell[k] += step[k];
				next[k] += delta[k];
			}
	}
}

static SND_DIG_SIZE bool snd_target(float px, float py, float pz,
					bool (*block_at)(void* user, int x, int y, int z,
									 uint8_t* type),
					void* user, int out[3], bool place) {
	if(!block_at || !out || !isfinite(px) || !isfinite(py) || !isfinite(pz))
		return false;
	const int fx = (int)floorf(px), fy = (int)floorf(py + 0.01F),
		fz = (int)floorf(pz);
	const float eye[3] = {px, py + 1.62F, pz};
	/* Preserve the standing surface's 3x3 columns, including while jumping.
	 * Air above that floor can be refilled beside (never inside) the body. */
	int surface = fy - SND_DIG_DOWN;
	for(int y = fy - 1; y >= surface; y--) {
		uint8_t t;
		if(!block_at(user, fx, y, fz, &t))
			break;
		if(t != BLOCK_AIR && t != BLOCK_PORTAL) {
			surface = y;
			break;
		}
	}
	static const int nb[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
								 {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
	float best_d = INFINITY;
	for(int dy = -SND_DIG_DOWN; dy <= SND_DIG_UP; dy++)
		for(int dx = -SND_DIG_SCAN; dx <= SND_DIG_SCAN; dx++)
			for(int dz = -SND_DIG_SCAN; dz <= SND_DIG_SCAN; dz++) {
				/* Keep the guest's support and body columns intact. */
				if(dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1
				   && fy + dy <= surface)
					continue;
				const int x = fx + dx, y = fy + dy, z = fz + dz;
				if(fabsf(x + .5F - px) < .8F && fabsf(z + .5F - pz) < .8F)
					continue;
				uint8_t t, above, below;
				if(y <= 0 || y >= 127 || !block_at(user, x, y, z, &t)
				   || (place ? t != BLOCK_AIR : !snd_diggable(t))
				   || y + 1.0F >= eye[1]
				   || !block_at(user, x, y + 1, z, &above) || above != BLOCK_AIR
				   || !block_at(user, x, y - 1, z, &below)
				   || !(below == BLOCK_STONE || below == BLOCK_DIRT
					|| below == BLOCK_GRASS || below == BLOCK_NETHERRACK
					|| below == BLOCK_SOULSAND || below == BLOCK_BEDROCK
					|| below == BLOCK_OBSIDIAN))
					continue;
				bool safe = true;
				for(unsigned k = 0; k < 6 && safe; k++) {
					uint8_t n;
					if(!block_at(user, x + nb[k][0], y + nb[k][1],
								 z + nb[k][2], &n) || snd_hazard(n))
						safe = false;
				}
				if(!safe)
					continue;
				/* Re-aim at the nearest exposed top face each attempt.
				 * Beta PlayerControllerSP.getBlockReachDistance = 4.0F;
				 * EntityLiving.rayTrace starts at the eye (see attack_assist.h).
				 * This is driver policy, not a change to player reach. */
				float aim[3] = {fmaxf(x + 0.01F, fminf(px, x + 0.99F)),
					y + (place ? -0.001F : 0.999F),
					fmaxf(z + 0.01F, fminf(pz, z + 0.99F))};
				float d = 0;
				for(int k = 0; k < 3; k++)
					d += (aim[k] - eye[k]) * (aim[k] - eye[k]);
				const int target[3] = {x, y - place, z};
				if(d > 4.0F * 4.0F || d >= best_d
				   || !snd_clear_ray(eye, aim, block_at, user, target))
					continue;
				best_d = d;
				out[0] = x;
				out[1] = y;
				out[2] = z;
			}
	return isfinite(best_d);
}

bool snd_dig_target(float px, float py, float pz,
		bool (*block_at)(void*, int, int, int, uint8_t*), void* user, int out[3]) {
	return snd_target(px, py, pz, block_at, user, out, false);
}

bool snd_place_target(float px, float py, float pz,
		bool (*block_at)(void*, int, int, int, uint8_t*), void* user, int out[3]) {
	return snd_target(px, py, pz, block_at, user, out, true);
}

void snd_reset(void) {
	memset(&S, 0, sizeof S);
	S.d2r_ms[0] = S.d2r_ms[1] = -1;
	S.kill_ms[0] = S.kill_ms[1] = -1;
}

void snd_arm_config(const struct snd_config* cfg) {
	snd_reset();
	S.armed = true;
	S.run_id_len = cfg ? cfg->run_id_len : 0;
}

void snd_arm(const struct hw_run_config* cfg) {
	snd_reset();
	if(!cfg || !cfg->enabled
	   || cfg->profile != HW_RUN_PROFILE_SPLIT_NETHER_DEATH_3M
	   || !cfg->split_guest)
		return;
	snd_arm_config(&(struct snd_config) {.run_id_len = strlen(cfg->run_id)});
}

bool snd_armed(void) {
	return S.armed;
}

enum snd_step snd_step_now(void) {
	return S.step;
}

const char* snd_fail_code(void) {
	return S.fail;
}

bool snd_finished(void) {
	return S.armed && (S.step == SND_DONE || S.step == SND_FAILED)
		&& S.final_sent;
}

static void snd_enter(enum snd_step step) {
	S.step = step;
	S.step_ms = S.ms;
}

static void snd_fail(const char* code) {
	if(S.step == SND_DONE || S.step == SND_FAILED)
		return;
	S.fail = code;
	fprintf(stderr, "[nether_death] FAIL %s at %s (%u ms)\n", code,
			snd_step_name(S.step), (unsigned)S.ms);
	snd_enter(SND_FAILED);
}

/* The death window the driver is in: 0 (the Nether death), 1 (the death
 * near spawn) or -1. A window runs from the kill to 5 s after the respawn
 * (the guest's handoff gap lands there). */
static int snd_window(void) {
	if(S.step >= SND_KILL1 && S.step <= SND_RESPAWN1)
		return 0;
	if(S.step >= SND_KILL2 && S.step <= SND_RESPAWN2)
		return 1;
	if(S.ms - S.step_ms < 5000u) {
		if(S.step == SND_SETTLE2)
			return 0;
		if(S.step == SND_TAIL)
			return 1;
	}
	return -1;
}

static bool snd_in_death_window(void) {
	return snd_window() >= 0;
}

static bool snd_respawned(const struct snd_obs* o) {
	return o->host_alive && !o->host_death_screen && !o->host_loading
		&& !o->world_switch_pending && o->srv_dim_host == 0
		&& o->dim_v0 == 0;
}

static void snd_observe(const struct snd_obs* o) {
	/* world clock */
	if(!S.sim_set || o->sim_ticks != S.sim_last) {
		S.sim_last = o->sim_ticks;
		S.sim_last_ms = S.ms;
		S.sim_set = true;
	} else if(S.step != SND_WAIT_NETHER && S.ms - S.sim_last_ms > S.sim_stall_max_ms)
		S.sim_stall_max_ms = S.ms - S.sim_last_ms;
	/* guest movement samples accepted by the server */
	if(!S.pos_set || o->guest_pos_ok != S.pos_last) {
		if(S.pos_set && snd_window() >= 0)
			S.w_pos[snd_window()] += o->guest_pos_ok - S.pos_last;
		S.pos_last = o->guest_pos_ok;
		S.pos_last_ms = S.ms;
		S.pos_set = true;
	} else if(S.step != SND_WAIT_NETHER
			  && S.ms - S.pos_last_ms > S.move_gap_max_ms)
		S.move_gap_max_ms = S.ms - S.pos_last_ms;
	/* guest digs applied by the server */
	if(!S.dig_base_set) {
		S.dig_base = o->guest_digs;
		S.dig_base_set = true;
	} else if(o->guest_digs != S.dig_base) {
		if(snd_window() >= 0)
			S.w_digs[snd_window()] += o->guest_digs - S.dig_base;
		S.dig_base = o->guest_digs;
		if(S.dig_owed) {
			const uint32_t gap = S.ms - S.dig_owed_since;
			if(gap > S.gap_max_ms) {
				S.gap_max_ms = gap;
				S.gap_max_step = S.step;
			}
		}
		S.dig_owed = false;
	}
	if(S.dig_owed && S.ms - S.dig_owed_since > S.gap_max_ms) {
		S.gap_max_ms = S.ms - S.dig_owed_since;
		S.gap_max_step = S.step;
	}
}

static void snd_build_row(const struct snd_obs* o, bool final) {
	char verdict[96] = "";
	if(final)
		snprintf(verdict, sizeof verdict, ",\"verdict\":\"%s\"",
				 S.fail ? S.fail : "ok");
	int n = snprintf(S.row, sizeof S.row,
		"{\"event\":\"nether_death\",\"v\":1,\"ms\":%u,\"step\":\"%s\","
		"\"deaths\":%u,\"respawns\":%u,\"sim\":%u,\"dim\":[%d,%d],"
		"\"srv_dim\":[%d,%d],\"host_alive\":%s,\"death_ui\":%s,"
		"\"loading\":%s,\"g_present\":%s,\"g_pos_ok\":%u,\"g_digs\":%u,"
		"\"g_dig_posts\":%u,\"g_dig_none\":%u,\"g_gap_ms\":%u,"
		"\"g_gap_max_ms\":%u,\"g_gap_max_step\":\"%s\","
		"\"g_move_gap_max_ms\":%u,\"sim_stall_max_ms\":%u,"
		"\"d2r_ms\":[%d,%d],\"kill_ms\":[%d,%d],\"lethal\":%u,"
		"\"host_rec\":%d,\"p1_resumes\":%u,"
		"\"legs\":{\"phase\":\"%s\",\"host\":\"%s\",\"g_rb\":[%u,%u],"
		"\"h_rb\":[%u,%u],\"tx\":[%u,%u]},"
		"\"g_dig_refused\":%u,\"w_attempts\":[%u,%u],\"w_none\":[%u,%u],"
		"\"w_digs\":[%u,%u],\"w_pos\":[%u,%u],"
		"\"respawn_failure_serial\":%u,\"respawn_failure\":%d,"
		"\"host_respawn_phase\":%d%s}",
		(unsigned)S.ms, snd_step_name(S.step), (unsigned)S.deaths,
		(unsigned)S.respawns, (unsigned)o->sim_ticks, o->dim_v0, o->dim_v1,
		o->srv_dim_host, o->srv_dim_guest, o->host_alive ? "true" : "false",
		o->host_death_screen ? "true" : "false",
		o->host_loading ? "true" : "false",
		o->guest_present ? "true" : "false", (unsigned)o->guest_pos_ok,
		(unsigned)o->guest_digs, (unsigned)S.dig_posts,
		(unsigned)S.dig_none,
		S.dig_owed ? (unsigned)(S.ms - S.dig_owed_since) : 0u,
		(unsigned)S.gap_max_ms, snd_step_name(S.gap_max_step),
		(unsigned)S.move_gap_max_ms, (unsigned)S.sim_stall_max_ms,
		(int)S.d2r_ms[0], (int)S.d2r_ms[1], (int)S.kill_ms[0],
		(int)S.kill_ms[1], (unsigned)S.lethal, o->host_recovery_phase,
		(unsigned)S.p1_resumes,
		o->dims_phase ? o->dims_phase : "", o->host_phase ? o->host_phase : "",
		(unsigned)o->guest_rb_id, (unsigned)o->guest_rb_reason,
		(unsigned)o->host_rb_id, (unsigned)o->host_rb_reason,
		(unsigned)o->transfer_actor, (unsigned)o->transfer_state,
		(unsigned)S.dig_refused,
		(unsigned)S.w_attempts[0], (unsigned)S.w_attempts[1],
		(unsigned)S.w_none[0], (unsigned)S.w_none[1],
		(unsigned)S.w_digs[0], (unsigned)S.w_digs[1],
		(unsigned)S.w_pos[0], (unsigned)S.w_pos[1],
		(unsigned)o->respawn_failure_serial, o->respawn_failure,
		o->host_respawn_phase, verdict);
	if(n <= 0 || (size_t)n >= sizeof S.row)
		S.row[0] = '\0';
	S.row_pending = S.row[0] != '\0';
	S.last_row_ms = S.ms;
	S.last_row_step = S.step;
}

void snd_row_sent(bool sent) {
	if(!sent)
		return;
	S.row_pending = false;
	if(S.step == SND_DONE || S.step == SND_FAILED)
		S.final_sent = true;
}

void snd_dig_posted(bool posted, bool had_target) {
	/* R2 (Sol R119 P2): EVERY attempt -- posted, refused by the mailbox, or
	 * without a target -- starts the gap timer; only a server-applied dig
	 * (snd_observe) stops it. A guest that cannot dig is a gap, not silence. */
	const int w = snd_window();
	if(w >= 0) {
		S.w_attempts[w]++;
		if(!had_target)
			S.w_none[w]++;
	}
	if(!had_target)
		S.dig_none++;
	else if(!posted)
		S.dig_refused++;
	else
		S.dig_posts++;
	if(!S.dig_owed) {
		S.dig_owed = true;
		S.dig_owed_since = S.ms;
	}
}

/* The kill / death UI / grace / hold / respawn sequence of death k (0 in
 * the Nether, 1 at the Overworld spawn). The steps of death 1 are the steps
 * of death 0 shifted by SND_KILL2 - SND_KILL1. */
static void snd_death_steps(const struct snd_obs* o, struct snd_actions* out,
							unsigned k) {
	const unsigned base = k ? (unsigned)SND_KILL2 : (unsigned)SND_KILL1;
	const unsigned rel = (unsigned)S.step - base;
	const uint32_t in = S.ms - S.step_ms;
	switch(rel) {
		case 0: /* KILL: one request, then its consumed result */
			if(S.op == 0 || S.kill_ms[k] < 0) {
				S.op = (k + 1u) * 0x101u;
				S.kill_ms[k] = (int32_t)S.ms;
				out->lethal_request = true;
				out->lethal_op = S.op;
				out->lethal_dim = k ? 0 : -1; /* WORLD_DIM_OVERWORLD/NETHER */
				return;
			}
			if(o->lethal_op == S.op && o->lethal != SND_LETHAL_NONE) {
				S.lethal = o->lethal;
				if(o->lethal == SND_LETHAL_REFUSED_DIM)
					snd_fail(k ? "lethal2_refused_dim" : "lethal1_refused_dim");
				else if(o->lethal == SND_LETHAL_REFUSED_STATE)
					snd_fail(k ? "lethal2_refused_state" : "lethal1_refused_state");
				else if(o->lethal == SND_LETHAL_REFUSED_MOUNTED)
					snd_fail(k ? "lethal2_refused_mounted"
							   : "lethal1_refused_mounted");
				else
					snd_enter((enum snd_step)(base + 1u));
				return;
			}
			if(in > SND_DEATH_UI_MS)
				snd_fail(k ? "lethal2_not_consumed" : "lethal1_not_consumed");
			return;
		case 1: /* DEATH_UI: the real death screen for the host */
			if(o->host_death_screen) {
				S.deaths++;
				S.death_ms = S.ms;
				snd_enter((enum snd_step)(base + 2u));
				return;
			}
			if(in > SND_DEATH_UI_MS)
				snd_fail(k ? "death2_screen_missing" : "death1_screen_missing");
			return;
		case 2: /* GRACE: a released click through the entry grace */
			out->host_buttons_armed = true;
			out->host_pointer_owned = true;
			if(in >= SND_GRACE_MS)
				snd_enter((enum snd_step)(base + 3u));
			return;
		case 3: /* HOLD: GUI_CLICK held until the death screen commits */
			out->host_buttons_armed = true;
			out->host_pointer_owned = true;
			out->host_click = o->host_death_screen;
			if(!o->host_death_screen) {
				snd_enter((enum snd_step)(base + 4u));
				return;
			}
			if(in > SND_HOLD_MAX_MS)
				snd_fail(k ? "respawn2_hold_not_accepted"
						   : "respawn1_hold_not_accepted");
			return;
		case 4: /* RESPAWN: the host back in the Overworld, alive, loaded */
			out->host_buttons_armed = true;
			if(snd_respawned(o)) {
				S.respawns++;
				S.d2r_ms[k] = (int32_t)(S.ms - S.death_ms);
				fprintf(stderr, "[nether_death] respawn %u after %d ms "
								"(death screen -> back in the Overworld)\n",
						k + 1u, (int)S.d2r_ms[k]);
				snd_enter(k ? SND_TAIL : SND_SETTLE2);
				return;
			}
			if(S.ms - S.death_ms > SND_RESPAWN_BOUND_MS)
				snd_fail(k ? "second_death_stuck" : "host_never_respawned");
			return;
		default:
			snd_fail("driver_step_invalid");
			return;
	}
}

/* R3 (b50_nd3): see snd_actions.host_frame. */
static void snd_host_frame(const struct snd_obs* o, struct snd_actions* out) {
	const bool window = (S.step >= SND_KILL1 && S.step <= SND_RESPAWN1)
		|| (S.step >= SND_KILL2 && S.step <= SND_RESPAWN2);
	if(!window && o->host_alive
	   && o->host_recovery_phase == CONTROLLER_RECOVERY_NONE) {
		S.p1_resume_edge = false;
		return;
	}
	out->host_frame_valid = true;
	memset(&out->host_frame, 0, sizeof out->host_frame);
	out->host_frame.connected = true;
	out->host_frame.category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++)
		out->host_frame.glyphs[b] = -1;
	if(o->host_recovery_phase == CONTROLLER_RECOVERY_READY
	   && !S.p1_resume_edge) {
		out->host_frame.pressed[IB_GUI_CLICK] = true;
		out->host_frame.down[IB_GUI_CLICK] = true;
		S.p1_resume_edge = true;
		S.p1_resumes++;
	} else
		S.p1_resume_edge = false;
}

static void snd_guest(const struct snd_obs* o, struct snd_actions* out) {
	if(S.step == SND_WAIT_NETHER || !o->guest_present)
		return;
	/* jump in place: real owned input, the body never walks (it may stand
	 * in its arrival portal; Beta's timeUntilPortal holds while it stays) */
	out->guest_jump = (S.jump_tick++ % SND_JUMP_EVERY_TICKS) == 0;
	const uint32_t every = snd_in_death_window() ? SND_DIG_DEATH_MS
												 : SND_DIG_IDLE_MS;
	if(S.dig_last_post_ms == 0 || S.ms - S.dig_last_post_ms >= every) {
		S.dig_last_post_ms = S.ms ? S.ms : 1u;
		out->guest_dig = true;
	}
}

void snd_frame(const struct snd_obs* o, struct snd_actions* out) {
	memset(out, 0, sizeof *out);
	if(!S.armed || !o)
		return;
	if(!S.started) {
		S.started = true;
		S.base_ms = o->now_ms;
	}
	S.ms = o->now_ms - S.base_ms;
	if(S.step == SND_DONE || S.step == SND_FAILED) {
		if(!S.final_sent) {
			if(!S.row_pending || S.last_row_step != S.step)
				snd_build_row(o, true);
			out->row = S.row;
		} else
			out->done = S.fail ? S.fail : "ok";
		return;
	}
	snd_observe(o);
	if(S.ms > SND_TOTAL_MS)
		snd_fail("nether_death_deadline");
	else if(S.step != SND_WAIT_NETHER && S.step < SND_TAIL
			&& !o->guest_present)
		snd_fail("guest_lost");
	else
		switch(S.step) {
			case SND_WAIT_NETHER:
				/* R3: a rolled-back portal transfer never retries while
				 * the body stays in its pane (Beta's portal cooldown holds),
				 * so the legs would only time out: name it now. */
				if(o->guest_rb_id || o->host_rb_id) {
					snprintf(S.fail_buf, sizeof S.fail_buf,
							 "%s_cross_rolled_back_%u",
							 o->guest_rb_id ? "guest" : "host",
							 (unsigned)(o->guest_rb_id ? o->guest_rb_reason
													   : o->host_rb_reason));
					snd_fail(S.fail_buf);
					break;
				}
				if(o->handoff && o->dim_v0 == -1 && o->dim_v1 == -1
				   && o->srv_dim_host == -1 && o->srv_dim_guest == -1
				   && o->host_alive && o->guest_present && !o->host_loading
				   && !o->world_switch_pending) {
					fprintf(stderr, "[nether_death] both in the Nether at "
									"%u ms: settling\n", (unsigned)S.ms);
					snd_enter(SND_SETTLE1);
				} else if(S.ms > SND_HANDOFF_MS)
					snd_fail(o->handoff ? "nether_views_not_both"
										: "nether_handoff_timeout");
				break;
			case SND_SETTLE1:
				if(S.ms - S.step_ms >= SND_SETTLE_MS)
					snd_enter(SND_KILL1);
				break;
			case SND_SETTLE2:
				if(S.ms - S.step_ms >= SND_SECOND_SETTLE_MS)
					snd_enter(SND_KILL2);
				break;
			case SND_TAIL:
				if(S.ms - S.step_ms >= SND_TAIL_MS)
					snd_enter(SND_DONE);
				break;
			default:
				if(S.step >= SND_KILL1 && S.step <= SND_RESPAWN1)
					snd_death_steps(o, out, 0);
				else if(S.step >= SND_KILL2 && S.step <= SND_RESPAWN2)
					snd_death_steps(o, out, 1);
				break;
		}
	if(S.step == SND_DONE || S.step == SND_FAILED) {
		memset(out, 0, sizeof *out);
		snd_build_row(o, true);
		out->row = S.row;
		return;
	}
	snd_host_frame(o, out);
	snd_guest(o, out);
	/* R3: one evidence row per portal-leg change while waiting */
	char sig[96];
	snprintf(sig, sizeof sig, "%s|%s|%u|%u|%u|%u", o->dims_phase ? o->dims_phase : "",
			 o->host_phase ? o->host_phase : "", (unsigned)o->guest_rb_id,
			 (unsigned)o->host_rb_id, (unsigned)o->transfer_state,
			 (unsigned)o->transfer_actor);
	const bool legs_changed = S.step == SND_WAIT_NETHER
		&& strcmp(sig, S.legs_sig) != 0;
	if(!S.row_pending
	   && (S.ms - S.last_row_ms >= SND_ROW_MS || S.step != S.last_row_step
		   || legs_changed)) {
		snd_build_row(o, false);
		memcpy(S.legs_sig, sig, sizeof sig);
	}
	if(S.row_pending)
		out->row = S.row;
}
