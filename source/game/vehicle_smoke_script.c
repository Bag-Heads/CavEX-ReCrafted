/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* host_vehicle_smoke_8m phase driver. See vehicle_smoke_script.h for the
 * design note and tmp/jobs/vehicle-smoke-1004/CONTRACT-v1.md for the binding
 * contract. */

#include "vehicle_smoke_script.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../block/blocks.h"
#include "../entity/entity.h"
#include "../entity/los.h"
#include "../network/client_interface.h"
#include "../network/client_world_payload.h"
#include "../network/server_interface.h"
#include "../platform/hw_telemetry.h"
#include "client_session.h"
#include "game_state.h"
#include "gui/local_pause.h"
#include "hw_run.h"

/* Pacing: never start a new operation while the observer path is behind --
 * a full probe FIFO is a terminal FAIL, so the driver waits instead. */
#define VS_PACE_RECORDS 4u
#define VS_STAGE_MS 12000u      /* one action stage */
#define VS_WALK_MS 20000u       /* guest positioning walk */
#define VS_RIDE_MS 25000u       /* one ride window */

uint32_t vehicle_smoke_ride_timeout_ms(uint8_t run_kind, uint8_t ride_kind) {
	/* PIGWIN: the unsteered primary pig gets time to wander; switch-only
	 * follows in boat/cart runs retain their existing deadline. */
	return run_kind == VSP_PIG && ride_kind == VSP_PIG ? 90000u : VS_RIDE_MS;
}

uint32_t vehicle_smoke_p1_timeout_ms(uint8_t run_kind) {
	/* Reserve both full pig waits alongside the existing phase allowance:
	 * the guest actions must not truncate the second 90-second window. */
	return run_kind == VSP_PIG ? VEHICLE_SMOKE_P1_MS + 2u * 90000u
							 : VEHICLE_SMOKE_P1_MS;
}
#define VS_DRAIN_MS 15000u      /* final drain before profile_done */
#define VS_DEATH_GRACE_MS 1200u /* released click before the respawn hold */
#define VS_HOLD_MAX_MS 6000u
#define VS_LINES_PER_FRAME 3u
#define VS_DIAG_SLOTS 2u      /* B22 #3: vehicle_diag outbox */
#define VS_DTRACK_MAX 16u     /* B22 #3: guest get-off tracks per run */
#define VEHICLE_SMOKE_FINAL_PASSES 20u /* p5 detached census passes */
/* A loose sanity bound on the eye -> aim-point distance of a host hop. The
 * pick itself is the product's: entity reach 3.0 m to the 0.1-grown box
 * (attack_assist.h ATTACK_ENTITY_REACH, Beta getMouseOver) -- the hop waits
 * for a real camera hit, never for this number. (It was written for the
 * 4.5 m entity ray the client had before C56.) */
#define VS_REACH_RAY 4.4F

enum vs_hop_expect { VS_EXPECT_MOUNTED, VS_EXPECT_DETACHED, VS_EXPECT_SADDLED };

struct vs_hop { /* one host interaction through the real input path */
	bool active;
	uint8_t action, kind, button, expect;
	uint32_t target, op, edge_seq, request_seq;
	unsigned st;
	uint32_t st_ms, press_ms;
	uint64_t serial;
	/* O15 diagnostic (stderr at a hop failure, never on the wire): why the
	 * aim stage did not see a settled hit on the target. */
	uint32_t d_frames, d_none, d_other, d_far, d_notgt, d_gate;
	uint32_t d_other_id;
	float d_eye[3], d_tgt[3], d_dist;
};

struct vs_probe { /* one P2 negative probe inside its isolation bracket */
	bool active, occupied;
	/* C52 r2 (maintainer ruling 2026-11-12, merge/STATE.md): P2's use on an
	 * EMPTY boat or saddled pig is EXPECTED to mount (the 10-08 split riding
	 * ruling); the guest then gets off by its own ACTION2 before the bracket
	 * closes. Occupied targets and every cart verb keep their refusal. */
	bool expect_mount;
	uint32_t dis_op; /* r3: P2's get-off is its own operation */
	bool release_seen; /* B22 r2: its applied authority result observed */
	uint32_t rest_au; /* active update the host was first seen at rest */
	uint8_t kind, channel, rpc, action;
	uint32_t target, op, delivered_active;
	unsigned st;
	uint32_t st_ms;
	bool client_before_sent;
	/* C52: this frame's guest aim model (the st2 timeout names it) */
	struct vehicle_smoke_reach reach;
	/* VEH-ROBOT-2: the pre-bracket re-approach, and the verified press */
	bool reapproaching;
	unsigned reapproaches, presses;
	float look_aim[3]; /* r2: the point this frame's look was built from */
};

struct vs_gpos { /* C52: the guest's walk to its probe stand and back */
	uint8_t sub, replans;
	uint32_t start_ms, walk_ms, plan_ms;
	float last[3];
	uint32_t still; /* ms of the last body motion */
	unsigned leg;
	struct vehicle_smoke_reach plan; /* the route being walked */
	struct vehicle_smoke_reach why;  /* the latest failed plan */
	/* B22 #2: the home walk's bounded stuck exit (jump once, re-plan once,
	 * then guest_home_stuck) */
	struct vehicle_smoke_stuck stuck;
	bool replan_ok; /* the stuck re-plan found a route */
};

struct vs_ride { /* one ride window */
	bool active;
	uint8_t kind;
	uint32_t target, window;
	unsigned st;
	uint32_t st_ms;
	float start[3];
	float disp;
	bool need_motion;
	/* O06: cart ride regulation on the bounded fixture track (B22: either
	 * rail direction) */
	struct vehicle_smoke_cart_reg cart;
	float cart_yaw; /* O09: the window's rail-axis facing */
	float boat_yaw; /* O25: the window's basin-axis facing */
};

static struct {
	bool armed;
	struct vehicle_smoke_hooks hooks;
	struct vehicle_smoke_config cfg;
	size_t reserve;

	enum vsp_phase phase;
	unsigned step;
	bool clock_set, started, closing, finished, done_sent, run_ok_pushed;
	uint32_t base_ms, now_ms, phase_start_ms, step_start_ms, close_mark;
	uint32_t finish_start_ms;
	char fail_code[49];
	bool failed;

	/* serializer */
	uint32_t seq;
	char line[VSP_LINE_CAP];
	bool line_pending;
	/* B22 #3: vehicle_diag rows -- a 2-slot outbox, sent through the same
	 * retrying emit hook (a refusal is a deferral, never a tel_drop) only
	 * while no vehicle_smoke record waits; a full outbox counts `skipped` */
	char diag[VS_DIAG_SLOTS][VSP_LINE_CAP];
	unsigned diag_head, diag_n;
	uint32_t diag_skipped;
	struct vehicle_smoke_diag_track dtrack;
	bool dtrack_active;
	uint32_t dtrack_count;
	uint32_t diag_dropped; /* r2: rows dropped at the completion deadline */
	/* VEH-ROBOT-2 (3): the frame counter and main's guest action answer for
	 * the frame it reported (press_seq = the frame of P2's press) */
	uint32_t frame_seq, press_seq;
	/* r2 (Sol R120 P2): the press, snapshotted at its action pass */
	struct vehicle_smoke_press_snap press_snap;
	/* r2 (Sol R109 P1): P2's body graded after its own get-off */
	struct vehicle_smoke_dismount_grade dgrade;
	uint8_t dgrade_kind;
	uint32_t dgrade_target;

	/* operations */
	uint32_t next_op;
	uint32_t edge_seq;
	uint32_t window;
	uint32_t probe_request_seq;
	bool last_edge; /* a host button edge was delivered last frame */
	struct vs_hop hop;
	struct vs_probe probe;
	struct vs_ride ride;
	unsigned seq_index; /* switch sequence / probe list cursor */

	/* fixture */
	struct vsp_r targets[3];
	int32_t anchor[3];
	bool have_targets;
	float guest_goal[2];
	float guest_home[2]; /* C52: the p0 fixture spot the guest returns to */
	struct vs_gpos gpos;
	uint32_t base_inv_hash[2], base_inv_used[2];
	/* O14 two-home: the p3 pre-bracket walk H1 -> H2 and its settling */
	bool far_home_done;
	uint8_t far_sub;
	uint32_t far_start_ms, far_still_frames;
	float far_last[3];

	/* observed records (only what passed through the serializer) */
	struct {
		bool rig_ready, rig_ok;
		uint32_t auth_op;
		uint8_t auth_status, auth_action;
		char auth_reason[49];
		uint64_t auth_serial;
		uint32_t ingress_op;
		uint32_t iso_server_before, iso_server_after;
		uint32_t iso_server_attach;
		uint32_t ride_window;
		uint32_t ride_eligible, ride_ticks, ride_missing, ride_dup;
		float ride_disp;
		bool ck_begin, ck_durable, ck_ok;
		uint32_t checkpoint_id;
		uint32_t pose_bits[3];
		uint32_t ck_host_hash, ck_guest_hash;
		unsigned reload_stages; /* bit per vsp_stage_reload */
		struct vsp_r reload_targets[3];
		uint32_t reload_pose_bits[3];
		bool death_server;
		unsigned respawn_stages;
		bool transfer_begin, transfer_release, transfer_commit, transfer_ack;
		uint32_t transfer_id;
		unsigned pending_stages; /* bit per (stage*8+cause) */
		bool paused_seen, resumed_seen, clear_seen, barrier_seen;
		uint32_t pause_ms, resume_ms;
		uint32_t installed, ready_server;
	} obs;

	/* phase-local */
	uint32_t mark_ms, mark_active, mark_reset;
	uint32_t fixture_op, lethal_op, transfer_op, refusal_op, save_op, iso_op;
	uint32_t death_epoch; /* Q4: host client input epoch at death */
	bool p2_resume_edge;  /* controllerless P2: Resume edge this frame */
	uint32_t p2_resumes;  /* how many recovery Resumes P2 delivered */
	bool p1_resume_edge;  /* the same, for the controllerless P1 */
	uint32_t p1_resumes;
	bool accept_pushed, confirm_pushed, gameplay_pushed; /* p4 readmission rows */
	bool p4_bracket; /* p4 transfer bracket opened (before the Leave) */
	uint32_t final_op, final_window; /* p5 detached census */
	bool flag_a, flag_b;
	uint64_t leave_gen;
	uint32_t hold_start_ms;

	/* client isolation bracket: guest pose delta accumulated EVERY frame
	 * between the client's before and after records (never endpoint-only) */
	bool ciso_open, ciso_have_pose;
	uint64_t ciso_gen; /* guest generation of the client pose baseline */
	float ciso_pose0[3], ciso_max;
} V;

/* ---- plumbing ------------------------------------------------------------ */

void vehicle_smoke_reset(void) {
	memset(&V, 0, sizeof(V));
	vsp_reset();
	screen_sworld_vehicle_rig_authorize(false);
}

static void vs_arm_common(const struct vehicle_smoke_config* cfg,
						  const struct vehicle_smoke_hooks* hooks) {
	vehicle_smoke_reset();
	if(!cfg || !hooks || cfg->kind >= VSP_KIND_COUNT)
		return;
	V.cfg = *cfg;
	V.hooks = *hooks;
	/* hw_telemetry appends ,"run_id":"<id>" and the transport adds LF. */
	V.reserve = 12u + cfg->run_id_len + 1u;
	V.armed = true;
	V.phase = VSP_P0;
	screen_sworld_vehicle_rig_authorize(true);
	vsp_arm(&(struct vsp_arm_cfg) {.kind = cfg->kind,
		.transfer_fixture_request = cfg->transfer_fixture_request,
		.build_id = cfg->build_id});
}

void vehicle_smoke_arm_config(const struct vehicle_smoke_config* cfg,
							  const struct vehicle_smoke_hooks* hooks) {
	vs_arm_common(cfg, hooks);
}

void vehicle_smoke_arm(const struct hw_run_config* cfg,
					   const struct vehicle_smoke_hooks* hooks,
					   const char* build_id, size_t run_id_len) {
	vehicle_smoke_reset();
	if(!cfg || !hooks || !cfg->enabled || !cfg->vehicle_smoke
	   || cfg->profile != HW_RUN_PROFILE_HOST_VEHICLE_SMOKE_8M
	   || !cfg->split_guest)
		return;
	enum vsp_kind kind;
	switch(cfg->vehicle_kind) {
		case HW_RUN_VEHICLE_BOAT: kind = VSP_BOAT; break;
		case HW_RUN_VEHICLE_PIG: kind = VSP_PIG; break;
		case HW_RUN_VEHICLE_CART: kind = VSP_CART; break;
		default: return;
	}
	vs_arm_common(&(struct vehicle_smoke_config) {.kind = kind,
		.transfer_fixture_request
			= cfg->vehicle_transfer == HW_RUN_VEHICLE_TRANSFER_FIXTURE_REQUEST,
		.build_id = build_id, .run_id_len = run_id_len,
		.seed_set = cfg->seed_set, .seed = cfg->seed}, hooks);
}

bool vehicle_smoke_armed(void) {
	return V.armed;
}

bool vehicle_smoke_rig_create_allowed(const char* directory) {
	return V.armed && directory
		&& strcmp(directory, VEHICLE_SMOKE_RIG_WORLD) == 0;
}

enum vsp_phase vehicle_smoke_phase_now(void) {
	return V.phase;
}
unsigned vehicle_smoke_step_now(void) {
	return V.step;
}
uint32_t vehicle_smoke_seq_now(void) {
	return V.seq;
}
const char* vehicle_smoke_fail_code(void) {
	return V.failed ? V.fail_code : NULL;
}
bool vehicle_smoke_finished(void) {
	return V.finished;
}

/* ---- records / serializer ------------------------------------------------ */

static void vs_rec(struct vsp_record* r, enum vsp_event ev,
				   enum vsp_origin origin, uint32_t op) {
	memset(r, 0, sizeof(*r));
	r->event = (uint8_t)ev;
	r->origin = (uint8_t)origin;
	r->ok = true;
	r->op_id = op;
}

static bool vs_push(struct vsp_record* r);

/* B22 #3: the line cap of a vehicle_diag row (hw_telemetry appends run_id) */
static size_t vs_diag_cap(void) {
	return VSP_LINE_MAX + 1u > V.reserve ? VSP_LINE_MAX + 1u - V.reserve : 0u;
}

static bool vs_diag_slot(char** out) {
	if(V.diag_n >= VS_DIAG_SLOTS) {
		V.diag_skipped++;
		return false;
	}
	*out = V.diag[(V.diag_head + V.diag_n) % VS_DIAG_SLOTS];
	return true;
}

static void vs_dtrack_flush(void) {
	if(!V.dtrack_active)
		return;
	V.dtrack_active = false;
	char* slot;
	if(!vs_diag_slot(&slot))
		return;
	V.dtrack.skipped = V.diag_skipped;
	if(vehicle_smoke_diag_track_line(&V.dtrack, slot, vs_diag_cap()))
		V.diag_n++;
	else
		V.diag_skipped++;
}

uint32_t vehicle_smoke_diag_dropped(void) {
	return V.diag_dropped;
}

void vehicle_smoke_note_guest_action(const struct client_session* guest,
									 const struct client_session* host,
									 bool accepted, bool admitted) {
	/* only the press frame's action pass is kept (main calls this on every
	 * frame the driver supplies P2's frame) */
	if(!V.armed || !V.probe.active || !V.press_seq || V.frame_seq != V.press_seq
	   || V.press_snap.valid)
		return;
	struct vehicle_smoke_press_snap* s = &V.press_snap;
	s->valid = true;
	s->accepted = accepted;
	s->admitted = admitted;
	if(host && host->local_player) {
		s->host_present = true;
		s->host_id = host->local_player->id;
		memcpy(s->host_pos, host->local_player->pos, sizeof(s->host_pos));
		s->host_eye[0] = host->camera.x;
		s->host_eye[1] = host->camera.y;
		s->host_eye[2] = host->camera.z;
	}
	if(!guest)
		return;
	s->eye[0] = guest->camera.x;
	s->eye[1] = guest->camera.y;
	s->eye[2] = guest->camera.z;
	s->ray[0] = guest->camera.rx;
	s->ray[1] = guest->camera.ry;
	s->have_box = vsp_client_entity_box(1, V.probe.target, s->box);
	const struct camera_ray_result* h = &guest->camera_hit;
	memset(&s->pick, 0, sizeof(s->pick));
	s->pick.entity_hit = h->entity_hit;
	s->pick.entity_id = h->entity_id;
	s->pick.what = "none";
	if(h->entity_hit) {
		s->pick.what = "other";
		for(unsigned k = 0; k < VSP_KIND_COUNT; k++)
			if(V.targets[k].id == h->entity_id)
				s->pick.what = vsp_kind_name((enum vsp_kind)k);
		if(s->host_present && h->entity_id == s->host_id)
			s->pick.what = "host";
		s->pick.have_box = vsp_client_entity_box(1, h->entity_id, s->pick.box);
	}
	s->pick.block_hit = h->hit;
	s->pick.cell[0] = (int32_t)h->x;
	s->pick.cell[1] = (int32_t)h->y;
	s->pick.cell[2] = (int32_t)h->z;
}

bool vehicle_smoke_diag_offer(const char* line) {
	static const char head[] = "{\"event\":\"vehicle_diag\",";
	size_t len = line ? strlen(line) : 0;
	if(!line || !V.armed || V.finished || len + 1u > vs_diag_cap()
	   || strncmp(line, head, sizeof(head) - 1u) != 0 || line[len - 1] != '}')
		return false;
	char* slot;
	if(!vs_diag_slot(&slot))
		return false;
	memcpy(slot, line, len + 1u);
	V.diag_n++;
	return true;
}

/* The ONE failure path: hooks off, a fail record, then a bounded drain and
 * exactly one profile_done (vs_finish). A second failure keeps the first. */
static void vs_fail(const char* code) {
	if(V.failed || V.finished || !V.armed)
		return;
	vs_dtrack_flush(); /* B22 #3: a cut-short get-off track still goes out */
	V.failed = true;
	snprintf(V.fail_code, sizeof(V.fail_code), "%s", code ? code : "fail");
	for(char* c = V.fail_code; *c; c++) {
		bool ok = (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z')
			|| (*c >= '0' && *c <= '9') || *c == '_' || *c == '.'
			|| *c == ':' || *c == '-';
		if(!ok)
			*c = '_';
	}
	vsp_hooks_reset();
	enum vsp_phase was = V.phase;
	V.phase = VSP_PH_FAILED;
	vsp_set_phase(VSP_PH_FAILED);
	struct vsp_record r;
	vs_rec(&r, VSP_EV_FAIL, VSP_PRODUCTION, 0);
	r.ok = false;
	snprintf(r.reason, sizeof(r.reason), "%s", V.fail_code);
	snprintf(r.u.fail.code, sizeof(r.u.fail.code), "%s", V.fail_code);
	r.u.fail.failed_phase = (uint8_t)was;
	r.u.fail.overflow_count = vsp_overflow_count();
	(void)vsp_main_push(&r); /* best effort: profile_done is unconditional */
	vsp_disarm();
	V.finish_start_ms = V.now_ms;
}

void vehicle_smoke_fail(const char* code) {
	vs_fail(code);
}

static bool vs_push(struct vsp_record* r) {
	if(V.failed)
		return false;
	if(!vsp_main_push(r)) {
		vs_fail("probe_overflow");
		return false;
	}
	return true;
}

/* Track what the serializer admits: the phase machine advances ONLY on
 * evidence that has been staged for the wire. */
static void vs_observe(const struct vsp_record* r) {
	switch((enum vsp_event)r->event) {
		case VSP_EV_RIG_READY: {
			const struct vsp_p_rig_ready* p = &r->u.rig_ready;
			V.obs.rig_ready = true;
			V.obs.rig_ok = p->water_ok && p->support_ok && p->rails_ok
				&& p->ray_ok && p->saddle_consumed && p->pig_ai_updates > 0;
			break;
		}
		case VSP_EV_ACTION_RESULT: {
			const struct vsp_p_action_result* p = &r->u.result;
			if(p->site == VSP_SITE_AUTHORITY) {
				V.obs.auth_op = r->op_id;
				V.obs.auth_status = p->status;
				V.obs.auth_action = p->action;
				V.obs.auth_serial = p->serial;
				snprintf(V.obs.auth_reason, sizeof(V.obs.auth_reason), "%s",
						 r->reason);
			} else if(p->site == VSP_SITE_INGRESS)
				V.obs.ingress_op = r->op_id;
			break;
		}
		case VSP_EV_ISOLATION:
			if(r->u.iso.owner == VSP_STAGE_SERVER) {
				if(r->u.iso.stage == VSP_STAGE_BEFORE)
					V.obs.iso_server_before = r->u.iso.attempt_op;
				else {
					V.obs.iso_server_after = r->u.iso.attempt_op;
					V.obs.iso_server_attach = r->u.iso.unexpected_attach_count
						+ r->u.iso.guest_follow_count;
				}
			}
			break;
		case VSP_EV_RIDE_SAMPLE:
			if(r->u.ride.stage == VSP_STAGE_SERVER) {
				V.obs.ride_window = r->u.ride.window_id;
				V.obs.ride_eligible = r->u.ride.eligible_updates;
				V.obs.ride_ticks = r->u.ride.tick_calls;
				V.obs.ride_missing = r->u.ride.missing_calls;
				V.obs.ride_dup = r->u.ride.duplicate_calls;
				V.obs.ride_disp = r->u.ride.displacement_m;
			}
			break;
		case VSP_EV_CHECKPOINT:
			if(r->u.ck.stage == VSP_CK_BEGIN)
				V.obs.ck_begin = true;
			else {
				V.obs.ck_durable = true;
				V.obs.ck_ok = r->u.ck.save_ok;
				memcpy(V.obs.pose_bits, r->u.ck.pose_bits, sizeof(V.obs.pose_bits));
				V.obs.ck_host_hash = r->u.ck.host.inv_hash;
				V.obs.ck_guest_hash = r->u.ck.guest.inv_hash;
			}
			V.obs.checkpoint_id = r->u.ck.checkpoint_id;
			break;
		case VSP_EV_RELOAD:
			V.obs.reload_stages |= 1u << r->u.reload.stage;
			if(r->u.reload.stage == VSP_RL_ENTITIES)
				memcpy(V.obs.reload_targets, r->u.reload.u.entities.targets,
					   sizeof(V.obs.reload_targets));
			if(r->u.reload.stage == VSP_RL_DISK)
				memcpy(V.obs.reload_pose_bits, r->u.reload.u.disk.pose_bits,
					   sizeof(V.obs.reload_pose_bits));
			break;
		case VSP_EV_DEATH:
			if(r->u.death.stage == VSP_DEATH_SERVER)
				V.obs.death_server = true;
			break;
		case VSP_EV_RESPAWN:
			V.obs.respawn_stages |= 1u << r->u.respawn.stage;
			break;
		case VSP_EV_TRANSFER_BEGIN:
			V.obs.transfer_begin = true;
			V.obs.transfer_id = r->u.transfer.transfer_id;
			break;
		case VSP_EV_TRANSFER_RELEASE:
			V.obs.transfer_release = true;
			break;
		case VSP_EV_TRANSFER_COMMIT:
			V.obs.transfer_commit = true;
			break;
		case VSP_EV_TRANSFER_ACK:
			if(r->u.tack.stage == VSP_STAGE_SERVER)
				V.obs.transfer_ack = true;
			break;
		case VSP_EV_PENDING:
			V.obs.pending_stages
				|= 1u << (r->u.progress.stage * 8u + r->u.progress.cause);
			break;
		case VSP_EV_PAUSE:
			V.obs.paused_seen = true;
			V.obs.pause_ms = r->ms;
			break;
		case VSP_EV_RESUME:
			V.obs.resumed_seen = true;
			V.obs.resume_ms = r->ms;
			break;
		case VSP_EV_ADMISSION_CLEAR:
			V.obs.clear_seen = true;
			break;
		case VSP_EV_BARRIER_RELEASE:
			V.obs.barrier_seen = true;
			break;
		case VSP_EV_INSTALLED:
			V.obs.installed = r->u.progress.installed_count;
			break;
		case VSP_EV_GAMEPLAY_READY:
			if(r->u.ready.stage == VSP_STAGE_SERVER)
				V.obs.ready_server = r->u.ready.ready_count;
			break;
		default:
			break;
	}
}

unsigned vehicle_smoke_emit(unsigned max_lines) {
	unsigned n = 0;
	if(!V.armed || V.finished)
		return 0;
	bool diag_refused = false;
	while(n < max_lines) {
		/* B22 #3: a vehicle_diag row goes out only while no record waits (it
		 * never delays the evidence stream), or once the run has failed (the
		 * row then precedes the fail record it explains). r2: a refused row
		 * is retried next call; the records behind it are NOT held. */
		if(!V.line_pending && V.diag_n && !diag_refused
		   && (V.failed || vsp_pending_records() == 0)) {
			if(!V.hooks.emit
			   || !V.hooks.emit(V.hooks.user, V.diag[V.diag_head])) {
				if(V.hooks.telemetry_lost && V.hooks.telemetry_lost(V.hooks.user)) {
					vs_fail("telemetry_quiesced");
					break;
				}
				diag_refused = true;
				continue;
			}
			V.diag_head = (V.diag_head + 1u) % VS_DIAG_SLOTS;
			V.diag_n--;
			n++;
			continue;
		}
		if(!V.line_pending) {
			struct vsp_record r;
			if(!vsp_pop(&r))
				break;
			vs_observe(&r);
			const char* err = NULL;
			size_t len = vsp_serialize(&r, V.seq + 1u, V.reserve, V.line,
									   sizeof(V.line), &err);
			if(!len) {
				char code[48];
				snprintf(code, sizeof(code), "serialize_%s_ev%u",
						 err ? err : "error", (unsigned)r.event);
				vs_fail(code);
				continue; /* the fail record itself is next in line */
			}
			V.line_pending = true;
		}
		if(!V.hooks.emit || !V.hooks.emit(V.hooks.user, V.line)) {
			/* O22: a refusal on a live stream is retried (the SAME bytes,
			 * same seq, next frame). A dead stream will never accept it, and
			 * evidence is observed only as it is emitted, so fail BY NAME now
			 * instead of timing out at whatever stage was waiting. */
			if(V.hooks.telemetry_lost && V.hooks.telemetry_lost(V.hooks.user))
				vs_fail("telemetry_quiesced");
			break;
		}
		V.line_pending = false;
		V.seq++;
		n++;
	}
	return n;
}

static bool vs_drained(void) {
	return !V.line_pending && vsp_pending_records() == 0;
}

static bool vs_paced(void) {
	return !V.line_pending && vsp_pending_records() <= VS_PACE_RECORDS;
}

/* ---- client observation helpers ----------------------------------------- */

static bool vs_c(const struct vehicle_smoke_ctx* ctx, unsigned view,
				 struct vsp_c* out) {
	struct client_session* s = view ? ctx->guest : ctx->host;
	if(vsp_snap_client(s, view, out))
		return true;
	vsp_snap_client_absent(s, out);
	return false;
}

static bool vs_vc(unsigned view, uint8_t kind, struct vsp_vc* out) {
	return vsp_snap_client_vehicle(view, V.targets[kind].id, kind, out);
}

static bool vs_no_prediction(const struct vsp_c* c) {
	return !c->ride_pending && !c->ride_send_dirty && !c->ride_exit_lift_pending
		&& !c->ride_exit_repin_eligible;
}

/* CONTRACT-v1 ClientMounted(C,VC). */
static bool vs_client_mounted(const struct vsp_c* c, const struct vsp_vc* vc) {
	if(!c->present || !c->ready || !vc->alive || c->mount_count != 1
	   || !vs_no_prediction(c) || vc->target.world.slot != c->bound.slot
	   || vc->target.world.generation != c->bound.generation)
		return false;
	switch(vc->target.kind) {
		case VSP_BOAT:
			return vc->occupied && vc->occupant_id == c->actor.wire_id;
		case VSP_PIG:
			return vc->pig_ridden && vc->pig_rider_id == c->actor.wire_id
				&& vc->saddled;
		default:
			return vc->cart_type == 0 && vc->occupied
				&& vc->occupant_id == c->actor.wire_id && vc->control_ready
				&& vc->ride_epoch > 0 && c->ride_target == vc->target.id
				&& c->ride_desired_occupied
				&& c->ride_input_epoch == c->actor.input_epoch
				&& c->ride_request_seq != 0;
	}
}

/* The driver's settle gate for a detach: zero native relations, no live
 * prediction. (The collector additionally grades steer == 0.) */
static bool vs_client_detached(const struct vsp_c* c) {
	return c->present && c->ready && c->mount_count == 0 && vs_no_prediction(c);
}

static void vs_aim(const float eye[3], const float tgt[3], float* yaw,
				   float* pitch) {
	float dx = tgt[0] - eye[0], dy = tgt[1] - eye[1], dz = tgt[2] - eye[2];
	*yaw = atan2f(dx, dz);
	*pitch = atan2f(sqrtf(dx * dx + dz * dz), dy); /* polar angle from +Y */
}

static float vs_dist(const float a[3], const float b[3]) {
	float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
	return sqrtf(dx * dx + dy * dy + dz * dz);
}

static void vs_eye(const struct client_session* s, float out[3]) {
	out[0] = s->camera.x;
	out[1] = s->camera.y;
	out[2] = s->camera.z;
}

/* The aim point of a client vehicle: a little above its logical position so
 * the entity ray meets the hull, not its floor. */
static bool vs_target_point(unsigned view, uint8_t kind, float out[3]) {
	struct vsp_vc vc;
	if(!vs_vc(view, kind, &vc) || !vc.alive)
		return false;
	out[0] = vc.pos[0];
	out[1] = vc.pos[1] + (kind == VSP_PIG ? 0.45F : kind == VSP_BOAT ? 0.3F
																	  : 0.15F);
	out[2] = vc.pos[2];
	return true;
}

/* O15: where the HOST hop aims. The client's camera entity ray (main.c,
 * raycast_entity, 4.5 m) reports the distance to where it ENTERS the target's
 * box. Aiming at the centre point (vs_target_point) put that entry at the
 * box's far top face: from the pen's far corner the boat's centre is 4.78 m
 * away, so the ray never hit it although the boat's near hull was ~4.1 m away
 * (measured: O15 run vs_pc_pig_20261004_184503_o15d9, 36542/36543 aim frames
 * with no entity hit while the unsteered pig stood still; switch_timeout_st0).
 * A player aims at the near hull: the point of the target's real client box
 * nearest the eye, inset 5 cm into the box so the ray enters it. Records keep
 * vs_target_point (their reach/LOS semantics are unchanged). */
void vehicle_smoke_hull_aim(const float box[6], const float eye[3], float out[3]) {
	for(int a = 0; a < 3; a++) {
		float lo = box[a] + 0.05F, hi = box[a + 3] - 0.05F;
		if(lo > hi)
			lo = hi = (box[a] + box[a + 3]) * 0.5F;
		out[a] = eye[a] < lo ? lo : (eye[a] > hi ? hi : eye[a]);
	}
}

/* O25: a boat window steers toward the FARTHER basin wall, fixed at window
 * start. The basin interior is x [ax-2, ax] (vsp_sl_plan), so a floating boat
 * (Beta width 1.5) has centre range [ax-1.25, ax-0.75]; Beta boats have
 * stepHeight 0 (Entity.java:93), so whether a boat pushed west rides over
 * the rim (top = water level) or pins on its face depends on its bob phase
 * at contact. HW5b (real Wii) pinned at ax-1.25 in the first window; the
 * second window then drove west into the face for 25 s (ride_boat_st1),
 * while HW5 had crested the rim. Facing the farther wall gives every window
 * >= 0.35 m of open water whatever the phase was (RIDE needs 0.25). */
float vehicle_smoke_boat_yaw(float boat_x, int32_t anchor_x) {
	return boat_x < (float)anchor_x - 1.0F ? 1.5707964F : -1.5707964F;
}

/* VEH-GAPS (3): see the header. */
bool vehicle_smoke_walk_creep(float d, bool creep, uint32_t now_ms) {
	return creep && d < 0.6F && ((now_ms / 100u) % 2u);
}

bool vehicle_smoke_home_leg_creep(bool last_leg, const float end[2],
								  const float* pig_box) {
	return last_leg || !pig_box || end[0] + 0.3F <= pig_box[0]
		|| end[0] - 0.3F >= pig_box[3] || end[1] <= pig_box[2]
		|| end[1] >= pig_box[5];
}

/* VEH-ROBOT-2 (1): see the header. The cart branch is the r10 rule, moved
 * here unchanged from vs_host_off_cart. */
bool vehicle_smoke_host_step_off(uint8_t kind, float hx, float hz,
								 const float box[6], int32_t anchor_z, float* yaw) {
	if(kind != VSP_CART && kind != VSP_BOAT)
		return false;
	if(hx - 0.3F > box[3] + 0.2F || hx + 0.3F < box[0] - 0.2F
	   || hz - 0.3F > box[5] + 0.2F || hz + 0.3F < box[2] - 0.2F)
		return false;
	if(kind == VSP_CART)
		*yaw = (box[2] + box[5]) * 0.5F < (float)anchor_z + 1.0F ? 0.0F
																 : 3.1415927F;
	else
		*yaw = 3.1415927F; /* -Z: the basin's north rim */
	return true;
}

/* VEH-ROBOT-2 (2) */
enum vehicle_smoke_gate vehicle_smoke_probe_open_gate(int reach_code,
													  unsigned reapproaches) {
	if(reach_code == VEHICLE_SMOKE_REACH_OK)
		return VEHICLE_SMOKE_GATE_OPEN;
	return reapproaches < VEHICLE_SMOKE_REAPPROACH_MAX
		? VEHICLE_SMOKE_GATE_REAPPROACH : VEHICLE_SMOKE_GATE_FAIL;
}

/* VEH-ROBOT-2 (3) */
enum vehicle_smoke_press_verdict vehicle_smoke_press_check(
	bool entity_hit, uint32_t entity_id, uint32_t target, int accepted,
	unsigned presses) {
	/* r2 (Sol R120 P1): the action pass first -- a rejected or unreported
	 * frame is never retried as an aim miss (a later good press would hide
	 * the dropped input) */
	if(accepted < 0)
		return VEHICLE_SMOKE_PRESS_UNREPORTED;
	if(accepted == 0)
		return VEHICLE_SMOKE_PRESS_DROPPED;
	if(entity_hit && entity_id != target)
		return VEHICLE_SMOKE_PRESS_OTHER_ENTITY;
	if(entity_hit)
		return VEHICLE_SMOKE_PRESS_ON_TARGET;
	/* no entity under the crosshair: the client sent nothing */
	return presses < VEHICLE_SMOKE_PRESS_MAX ? VEHICLE_SMOKE_PRESS_AGAIN
											 : VEHICLE_SMOKE_PRESS_EXHAUSTED;
}

/* r2 (Sol R120 P2): the press row's geometry is the snapshot, never the
 * next frame's (a moving pig) nor a synthesized hull aim */
void vehicle_smoke_diag_press_fill(struct vehicle_smoke_diag_probe* d,
								   const struct vehicle_smoke_press_snap* s) {
	d->what = "guest_press";
	d->accepted = s->valid ? (int)s->accepted : -1;
	d->admitted = s->valid ? (int)s->admitted : -1;
	memcpy(d->aim, s->aim, sizeof(d->aim));
	memcpy(d->look, s->look, sizeof(d->look));
	memcpy(d->eye, s->eye, sizeof(d->eye));
	memcpy(d->ray, s->ray, sizeof(d->ray));
	d->have_box = s->have_box;
	memcpy(d->box, s->box, sizeof(d->box));
	float dx = s->aim[0] - s->eye[0], dy = s->aim[1] - s->eye[1];
	float dz = s->aim[2] - s->eye[2];
	d->d_aim = sqrtf(dx * dx + dy * dy + dz * dz);
	d->pick = s->pick;
	d->host_present = s->host_present;
	d->host_id = s->host_id;
	memcpy(d->host_pos, s->host_pos, sizeof(d->host_pos));
	memcpy(d->host_eye, s->host_eye, sizeof(d->host_eye));
}

/* VEH-ROBOT-B22 #1 (CART-REVERSE-BRAKE): the cart window's throttle. The
 * client counts each authored step by its sign along the rail heading
 * (entity_local_player.c rider throttle, entity_minecart_resolve_throttle),
 * so a window ridden toward -Z authors NEGATIVE steps. The brake budget is
 * the counter that advanced while accelerating, and the brake is paid on the
 * other one. (Measured: b45_cart2 window 1 from the +Z stop, positive 0 /
 * negative 10; the old positive-only budget was 0, so it never braked and
 * coasted to the -Z stop.) */
void vehicle_smoke_cart_reg_open(struct vehicle_smoke_cart_reg* r,
								 uint32_t positive_steps,
								 uint32_t negative_steps) {
	memset(r, 0, sizeof(*r));
	r->pos0 = positive_steps;
	r->neg0 = negative_steps;
}

int vehicle_smoke_cart_reg_step(struct vehicle_smoke_cart_reg* r,
								uint32_t positive_steps, uint32_t negative_steps,
								float ride_disp_max) {
	uint32_t dp = positive_steps - r->pos0, dn = negative_steps - r->neg0;
	if(!r->braking && ride_disp_max >= VEHICLE_SMOKE_CART_BRAKE_AT_M) {
		r->braking = true;
		r->fwd_negative = dn > dp;
		r->budget = r->fwd_negative ? dn : dp;
	}
	if(!r->braking)
		return 1;
	return (r->fwd_negative ? dp : dn) < r->budget ? -1 : 0;
}

/* VEH-ROBOT-B22 #2: the guest walker's bounded stuck exit. */
void vehicle_smoke_stuck_open(struct vehicle_smoke_stuck* s, const float pos[3],
							  uint32_t now_ms) {
	memset(s, 0, sizeof(*s));
	s->mark[0] = pos[0];
	s->mark[1] = pos[2];
	s->mark_ms = now_ms;
}

enum vehicle_smoke_stuck_act vehicle_smoke_stuck_step(
	struct vehicle_smoke_stuck* s, const float pos[3], uint32_t now_ms) {
	float dx = pos[0] - s->mark[0], dz = pos[2] - s->mark[1];
	if(dx * dx + dz * dz >= VEHICLE_SMOKE_STUCK_PROGRESS_M
							   * VEHICLE_SMOKE_STUCK_PROGRESS_M) {
		s->mark[0] = pos[0];
		s->mark[1] = pos[2];
		s->mark_ms = now_ms;
	}
	if(s->jumping) {
		if(now_ms - s->jump_ms < VEHICLE_SMOKE_STUCK_JUMP_MS)
			return VEHICLE_SMOKE_STUCK_JUMP;
		s->jumping = false;
	}
	if(now_ms - s->mark_ms < VEHICLE_SMOKE_STUCK_MS)
		return VEHICLE_SMOKE_STUCK_WALK;
	/* no horizontal progress for a whole window: escalate, once each */
	s->mark[0] = pos[0];
	s->mark[1] = pos[2];
	s->mark_ms = now_ms;
	switch(++s->step) {
		case 1:
			s->jumping = true;
			s->jump_ms = now_ms;
			return VEHICLE_SMOKE_STUCK_JUMP;
		case 2: return VEHICLE_SMOKE_STUCK_REPLAN;
		default: s->step = 3; return VEHICLE_SMOKE_STUCK_FAIL;
	}
}

/* ---- B22 #3: vehicle_diag rows (pure formatters) ------------------------- */

struct vs_jb { /* a bounded line builder: overflow sticks */
	char* buf;
	size_t cap, n;
	bool over;
};

static void vs_jb_fmt(struct vs_jb* b, const char* fmt, ...)
	__attribute__((format(printf, 2, 3)));
static void vs_jb_fmt(struct vs_jb* b, const char* fmt, ...) {
	if(b->over)
		return;
	va_list ap;
	va_start(ap, fmt);
	int k = vsnprintf(b->buf + b->n, b->cap - b->n, fmt, ap);
	va_end(ap);
	if(k < 0 || (size_t)k >= b->cap - b->n) {
		b->over = true;
		return;
	}
	b->n += (size_t)k;
}

static void vs_jb_f(struct vs_jb* b, float v) {
	if(isfinite(v))
		vs_jb_fmt(b, "%.3f", (double)v);
	else
		vs_jb_fmt(b, "null");
}

static void vs_jb_fv(struct vs_jb* b, const char* key, const float* v,
					 unsigned n, bool have) {
	vs_jb_fmt(b, ",\"%s\":", key);
	if(!have) {
		vs_jb_fmt(b, "null");
		return;
	}
	vs_jb_fmt(b, "[");
	for(unsigned i = 0; i < n; i++) {
		if(i)
			vs_jb_fmt(b, ",");
		vs_jb_f(b, v[i]);
	}
	vs_jb_fmt(b, "]");
}

static void vs_jb_kf(struct vs_jb* b, const char* key, float v) {
	vs_jb_fmt(b, ",\"%s\":", key);
	vs_jb_f(b, v);
}

static size_t vs_jb_end(struct vs_jb* b) {
	vs_jb_fmt(b, "}");
	if(b->over) {
		if(b->cap)
			b->buf[0] = '\0';
		return 0;
	}
	return b->n;
}

size_t vehicle_smoke_diag_probe_line(const struct vehicle_smoke_diag_probe* d,
									 char* out, size_t cap) {
	struct vs_jb b = {.buf = out, .cap = cap, .n = 0, .over = !out || !cap};
	if(b.over)
		return 0;
	vs_jb_fmt(&b, "{\"event\":\"vehicle_diag\",\"what\":\"%s\","
			  "\"kind\":\"%s\",\"probe_kind\":\"%s\",\"ms\":%u,\"op\":%u,"
			  "\"dis_op\":%u,\"target\":%u,\"stage\":%u,\"reach_code\":%d",
			  d->what ? d->what : "probe_timeout",
			  d->kind ? d->kind : "?", d->probe_kind ? d->probe_kind : "?",
			  (unsigned)d->ms, (unsigned)d->op, (unsigned)d->dis_op,
			  (unsigned)d->target, d->stage, d->reach_code);
	vs_jb_fv(&b, "eye", d->eye, 3, true);
	vs_jb_fv(&b, "box", d->box, 6, d->have_box);
	vs_jb_fv(&b, "aim", d->aim, 3, d->have_box);
	vs_jb_kf(&b, "d_aim", d->have_box ? d->d_aim : NAN);
	vs_jb_fv(&b, "target_pos", d->target_pos, 3, d->have_target);
	vs_jb_kf(&b, "d_target", d->have_target ? d->d_target : NAN);
	vs_jb_fmt(&b, ",\"host_present\":%s,\"host_id\":%u",
			  d->host_present ? "true" : "false", (unsigned)d->host_id);
	vs_jb_fv(&b, "host_pos", d->host_pos, 3, d->host_present);
	vs_jb_fv(&b, "host_eye", d->host_eye, 3, d->host_present);
	const struct vehicle_smoke_diag_pick* p = &d->pick;
	vs_jb_fmt(&b, ",\"pick\":{\"entity_hit\":%s,\"entity_id\":%u,\"what\":\"%s\"",
			  p->entity_hit ? "true" : "false", (unsigned)p->entity_id,
			  p->what ? p->what : "none");
	vs_jb_fv(&b, "box", p->box, 6, p->have_box);
	vs_jb_fmt(&b, ",\"block_hit\":%s", p->block_hit ? "true" : "false");
	if(p->block_hit)
		vs_jb_fmt(&b, ",\"cell\":[%d,%d,%d]", (int)p->cell[0], (int)p->cell[1],
				  (int)p->cell[2]);
	else
		vs_jb_fmt(&b, ",\"cell\":null");
	vs_jb_fmt(&b, "},\"paced\":%s,\"line_pending\":%s,\"pending_records\":%u,"
			  "\"skipped\":%u",
			  d->paced ? "true" : "false", d->line_pending ? "true" : "false",
			  (unsigned)d->pending_records, (unsigned)d->skipped);
	if(d->what && !strcmp(d->what, "guest_press")) {
		vs_jb_fmt(&b, ",\"presses\":%u,\"accepted\":%s,\"admitted\":%s",
				  d->presses,
				  d->accepted < 0 ? "null" : d->accepted ? "true" : "false",
				  d->admitted < 0 ? "null" : d->admitted ? "true" : "false");
		vs_jb_fv(&b, "look", d->look, 2, true);
		vs_jb_fv(&b, "ray", d->ray, 2, true);
	}
	return vs_jb_end(&b);
}

size_t vehicle_smoke_diag_track_line(const struct vehicle_smoke_diag_track* d,
									 char* out, size_t cap) {
	struct vs_jb b = {.buf = out, .cap = cap, .n = 0, .over = !out || !cap};
	if(b.over)
		return 0;
	vs_jb_fmt(&b, "{\"event\":\"vehicle_diag\",\"what\":\"guest_dismount_track\","
			  "\"kind\":\"%s\",\"probe_kind\":\"%s\",\"index\":%u,\"press_ms\":%u,"
			  "\"release_dt_ms\":%d,\"t0_ms\":%u,"
			  "\"op\":%u,\"dis_op\":%u,\"boat_id\":%u,\"walk_dt_ms\":%d,"
			  "\"skipped\":%u,\"cols\":\"dt_ms,x,y,z,eye_y,ground,boat_y1,boat_y2\","
			  "\"samples\":[",
			  d->kind ? d->kind : "?", d->probe_kind ? d->probe_kind : "?",
			  (unsigned)d->index, (unsigned)d->press_ms,
			  d->released ? (int)d->release_dt_ms : -1, (unsigned)d->t0_ms,
			  (unsigned)d->op,
			  (unsigned)d->dis_op, (unsigned)d->boat_id, (int)d->walk_dt_ms,
			  (unsigned)d->skipped);
	unsigned n = d->n < VEHICLE_SMOKE_DTRACK_N ? d->n : VEHICLE_SMOKE_DTRACK_N;
	for(unsigned i = 0; i < n; i++) {
		vs_jb_fmt(&b, "%s[%u,", i ? "," : "", (unsigned)d->s[i].dt_ms);
		for(unsigned k = 0; k < 3; k++) {
			vs_jb_f(&b, d->s[i].pos[k]);
			vs_jb_fmt(&b, ",");
		}
		vs_jb_f(&b, d->s[i].eye_y);
		vs_jb_fmt(&b, ",%d,", d->s[i].ground ? 1 : 0);
		vs_jb_f(&b, d->s[i].boat ? d->s[i].boat_y[0] : NAN);
		vs_jb_fmt(&b, ",");
		vs_jb_f(&b, d->s[i].boat ? d->s[i].boat_y[1] : NAN);
		vs_jb_fmt(&b, "]");
	}
	vs_jb_fmt(&b, "]");
	return vs_jb_end(&b);
}

/* r2 (Sol R109 P2 #2): the track window is anchored to the CONFIRMED release,
 * not the press (a get-off the authority applies 3 s late was flushed empty
 * at 2.5 s by the press-anchored window). */
void vehicle_smoke_dtrack_press(struct vehicle_smoke_diag_track* t, uint32_t now_ms) {
	t->press_ms = now_ms;
	t->t0_ms = now_ms;
	t->released = false;
	t->release_dt_ms = -1;
	t->walk_dt_ms = -1;
	t->n = 0;
}

void vehicle_smoke_dtrack_release(struct vehicle_smoke_diag_track* t, uint32_t now_ms) {
	if(t->released)
		return;
	t->released = true;
	t->t0_ms = now_ms;
	t->release_dt_ms = (int32_t)(now_ms - t->press_ms);
}

bool vehicle_smoke_dtrack_due(const struct vehicle_smoke_diag_track* t, uint32_t now_ms) {
	return t->released && t->n < VEHICLE_SMOKE_DTRACK_N
		&& now_ms - t->t0_ms >= t->n * VEHICLE_SMOKE_DTRACK_STEP_MS;
}

bool vehicle_smoke_dtrack_done(const struct vehicle_smoke_diag_track* t, uint32_t now_ms) {
	if(!t->released)
		return now_ms - t->press_ms > VEHICLE_SMOKE_DTRACK_WAIT_MS;
	return t->n >= VEHICLE_SMOKE_DTRACK_N
		|| now_ms - t->t0_ms > VEHICLE_SMOKE_DTRACK_MS + 500u;
}

/* r2 (Sol R109 P1): grade P2's body right after its own get-off. */
void vehicle_smoke_dismount_grade_open(struct vehicle_smoke_dismount_grade* g,
									   uint32_t now_ms) {
	const char* keep = g->fault; /* a latched fault survives the next get-off */
	float body[6], veh[6];
	memcpy(body, g->body, sizeof(body));
	memcpy(veh, g->vehicle, sizeof(veh));
	memset(g, 0, sizeof(*g));
	g->open = true;
	g->t0_ms = now_ms;
	g->fault = keep;
	memcpy(g->body, body, sizeof(body));
	memcpy(g->vehicle, veh, sizeof(veh));
}

const char* vehicle_smoke_dismount_grade_step(
	struct vehicle_smoke_dismount_grade* g, uint32_t now_ms, bool detached,
	bool walk_input, uint8_t kind, const float body[6], bool have_vehicle,
	const float vehicle[6], float floor_top) {
	if(!g->open || g->fault)
		return g->fault;
	if(g->walked || now_ms - g->t0_ms > VEHICLE_SMOKE_DISMOUNT_GRADE_MS) {
		g->open = false;
		return g->fault;
	}
	if(detached && body) {
		const float tol = VEHICLE_SMOKE_DISMOUNT_TOL_M;
		const char* f = NULL;
		/* a boat: a body overlapping its box in x/z whose feet sit more than
		 * tol below the top (and whose head is above the bottom) is IN the
		 * hull; Beta's get-off puts the feet at the box top */
		if(kind == VSP_BOAT && have_vehicle && vehicle
		   && body[0] < vehicle[3] && body[3] > vehicle[0]
		   && body[2] < vehicle[5] && body[5] > vehicle[2]
		   && body[1] < vehicle[4] - tol && body[4] > vehicle[1])
			f = "guest_dismount_in_hull";
		else if(body[1] < floor_top - tol)
			f = "guest_dismount_below_floor";
		if(f) {
			g->fault = f;
			g->open = false; /* latched: nothing left to grade */
			memcpy(g->body, body, sizeof(g->body));
			if(have_vehicle && vehicle)
				memcpy(g->vehicle, vehicle, sizeof(g->vehicle));
		}
	}
	if(walk_input)
		g->walked = true; /* graded up to (not after) the first walk input */
	return g->fault;
}

/* ---- C52: the guest's stand and aim (pure) ------------------------------- */

/* V3-GUESTUI (vehicle-1112): the guest probes aimed at the vehicle CENTRE from
 * the p0 fixture spot. Under the real pick [b1.7.3 EntityRenderer.java:85-125:
 * entity reach min(block hit, 3.0), boxes grown by 0.1, nearest box wins;
 * attack_pick] that spot cannot reach the cart (entry 3.14-3.16 m), the
 * boat's centre line meets its rider first (pick = host id 0), and the
 * wandering pig is at 3.07-4.19 m. A player 2 walks up and points at an
 * unblocked bit of hull; the robot now does the same. The pick is unchanged. */
#define VS_GR_GROW 0.1F        /* Beta getCollisionBorderSize */
#define VS_GR_OCC_MARGIN 0.08F /* the robot's extra growth of other boxes */
#define VS_GR_BLOCK_MARGIN 0.03F
#define VS_GR_EYE 1.62F
#define VS_GR_HALF 0.299F /* the player body half-width (0.3), cell-safe */
#define VS_GR_GRID 12     /* walk grid: +-12 steps of 0.5 m */

/* The ray o + t*d (|d| = 1), t in [0, tmax], against box b grown by g: the
 * entry t (0 when o is inside). */
static bool vs_gr_ray_box(const float o[3], const float d[3], const float b[6],
						  float g, float tmax, float* t_out) {
	float t0 = 0.0F, t1 = tmax;
	for(int a = 0; a < 3; a++) {
		float lo = b[a] - g, hi = b[a + 3] + g;
		if(fabsf(d[a]) < 1e-7F) {
			if(o[a] < lo || o[a] > hi)
				return false;
			continue;
		}
		float ta = (lo - o[a]) / d[a], tb = (hi - o[a]) / d[a];
		if(ta > tb) {
			float sw = ta;
			ta = tb;
			tb = sw;
		}
		if(ta > t0)
			t0 = ta;
		if(tb < t1)
			t1 = tb;
		if(t0 > t1)
			return false;
	}
	*t_out = t0;
	return true;
}

static uint8_t vs_gr_cell(const struct vehicle_smoke_reach_scene* sc, int x,
						  int y, int z) {
	return sc->cell ? sc->cell(sc->user, x, y, z) : VEHICLE_SMOKE_CELL_OPEN;
}

/* A block ray box (solid: the full cube, as the client's fence; rail: 0.625,
 * the tallest rail shape) on the segment [0, tmax]. */
static bool vs_gr_blocked(const struct vehicle_smoke_reach_scene* sc,
						  const float o[3], const float d[3], float tmax) {
	int lo[3], hi[3];
	for(int a = 0; a < 3; a++) {
		float e = o[a] + d[a] * tmax;
		lo[a] = (int)floorf(fminf(o[a], e) - VS_GR_BLOCK_MARGIN);
		hi[a] = (int)floorf(fmaxf(o[a], e) + VS_GR_BLOCK_MARGIN);
	}
	for(int x = lo[0]; x <= hi[0]; x++)
		for(int y = lo[1]; y <= hi[1]; y++)
			for(int z = lo[2]; z <= hi[2]; z++) {
				uint8_t c = vs_gr_cell(sc, x, y, z);
				if(c != VEHICLE_SMOKE_CELL_SOLID && c != VEHICLE_SMOKE_CELL_LOW
				   && c != VEHICLE_SMOKE_CELL_DOOR)
					continue;
				/* r10: an open fixture door is its panel, the 0.1875 m slab
				 * on the cell's west edge (block_door.c getBoundingBox
				 * state 0, metadata 7/15: every door vsp_sl_plan places),
				 * as the client's block ray sees it */
				float b[6] = {(float)x, (float)y, (float)z,
							  (float)x + (c == VEHICLE_SMOKE_CELL_DOOR ? 0.1875F : 1.0F),
							  (float)y + (c == VEHICLE_SMOKE_CELL_LOW ? 0.625F : 1.0F),
							  (float)z + 1.0F};
				float t;
				if(vs_gr_ray_box(o, d, b, VS_GR_BLOCK_MARGIN, tmax, &t))
					return true;
			}
	return false;
}

/* r7: the server refuses every entity use whose eye -> origin line a block
 * occludes (server_local_entity_interaction_allowed, Beta canEntityBeSeen
 * [EntityLiving.java:73-75], the same los.h walk). Measured: V6 cart runs
 * 015222/015248, P2 pressed from home with the camera ray on the cart's box
 * while the line to the cart's origin crossed the stone end stop (-2,4,2):
 * ride_refuse no_line_of_sight, guest_probe_mount_refused. A player steps to
 * where they see the cart; the aim is OK only from such an eye. */
static const struct vehicle_smoke_reach_scene* vs_gr_cache_src(
	const struct vehicle_smoke_reach_scene* sc);

static bool vs_gr_opaque(int x, int y, int z, void* user) {
	const struct vehicle_smoke_reach_scene* sc = vs_gr_cache_src(user);
	if(sc->opaque)
		return sc->opaque(sc->user, x, y, z);
	return vs_gr_cell(sc, x, y, z) == VEHICLE_SMOKE_CELL_SOLID;
}

static bool vs_gr_sight(const struct vehicle_smoke_reach_scene* sc,
						const float eye[3]) {
	return !sc->sight
		|| !los_segment_blocked(eye[0], eye[1], eye[2], sc->sight_to[0],
								sc->sight_to[1], sc->sight_to[2], vs_gr_opaque,
								(void*)sc);
}

enum vehicle_smoke_reach_code vehicle_smoke_guest_aim(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	struct vehicle_smoke_reach* out) {
	/* 3 points per axis at 0.15 / 0.5 / 0.85 (the guest's, unchanged); a
	 * finer grid (r10, the host) is the n cell centres */
	const int ng = sc->grid > 3 ? (sc->grid < 9 ? (int)sc->grid : 9) : 3;
	float k_f[9] = {0.15F, 0.5F, 0.85F};
	if(ng != 3)
		for(int i = 0; i < ng; i++)
			k_f[i] = ((float)i + 0.5F) / (float)ng;
	const float reach = sc->reach > 0.0F ? sc->reach : VEHICLE_SMOKE_GUEST_REACH;
	memset(out, 0, sizeof(*out));
	out->stand[0] = eye[0];
	out->stand[1] = eye[2];
	if(!vs_gr_sight(sc, eye)) {
		float dx = sc->sight_to[0] - eye[0], dy = sc->sight_to[1] - eye[1];
		float dz = sc->sight_to[2] - eye[2];
		out->code = VEHICLE_SMOKE_REACH_SIGHT;
		out->entry = sqrtf(dx * dx + dy * dy + dz * dz);
		return out->code;
	}
	bool ok = false;
	float best_t = 0.0F, best_y = 0.0F, far_t = INFINITY, why_t = INFINITY;
	float best_c2 = INFINITY;
	enum vehicle_smoke_reach_code why = VEHICLE_SMOKE_REACH_FAR;
	unsigned why_occ = 0;
	const float* b = sc->target;
	for(int ix = 0; ix < ng; ix++)
		for(int iy = 0; iy < ng; iy++)
			for(int iz = 0; iz < ng; iz++) {
				/* the finer grid spans the GROWN box, what the pick tests: a
				 * line may cross only its 0.1 m skin (over a fence onto a
				 * pig's back, r10) */
				const float sg = ng != 3 ? VS_GR_GROW : 0.0F;
				float p[3] = {b[0] - sg + k_f[ix] * (b[3] - b[0] + 2.0F * sg),
							  b[1] - sg + k_f[iy] * (b[4] - b[1] + 2.0F * sg),
							  b[2] - sg + k_f[iz] * (b[5] - b[2] + 2.0F * sg)};
				float d[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
				float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
				if(len < 1e-4F)
					continue;
				for(int a = 0; a < 3; a++)
					d[a] /= len;
				float te;
				if(!vs_gr_ray_box(eye, d, b, VS_GR_GROW, len + 1.0F, &te))
					continue;
				if(te > reach) {
					if(te < far_t)
						far_t = te;
					continue;
				}
				/* every other box must start clearly behind the entry */
				enum vehicle_smoke_reach_code r = VEHICLE_SMOKE_REACH_OK;
				unsigned k;
				for(k = 0; k < sc->n_occ && k < VEHICLE_SMOKE_REACH_OCC; k++) {
					float to;
					if(vs_gr_ray_box(eye, d, sc->occ[k],
									 VS_GR_GROW + VS_GR_OCC_MARGIN, te + 0.05F,
									 &to)) {
						r = VEHICLE_SMOKE_REACH_ENTITY;
						break;
					}
				}
				if(r == VEHICLE_SMOKE_REACH_OK
				   && vs_gr_blocked(sc, eye, d, te + 0.05F))
					r = VEHICLE_SMOKE_REACH_BLOCK;
				if(r != VEHICLE_SMOKE_REACH_OK) {
					if(te < why_t) {
						why_t = te;
						why = r;
						why_occ = k;
					}
					continue;
				}
				if(sc->prefer_centre) {
					/* VEH-ROBOT-2: the clear point nearest the box centre */
					float cx = p[0] - (b[0] + b[3]) * 0.5F;
					float cy = p[1] - (b[1] + b[4]) * 0.5F;
					float cz = p[2] - (b[2] + b[5]) * 0.5F;
					float c2 = cx * cx + cy * cy + cz * cz;
					if(!ok || c2 < best_c2 - 1e-6F) {
						ok = true;
						best_c2 = c2;
						best_t = te;
						best_y = p[1];
						memcpy(out->aim, p, sizeof(out->aim));
					}
					continue;
				}
				if(!ok || te < best_t - 1e-4F
				   || (te <= best_t + 1e-4F && p[1] < best_y)) {
					ok = true;
					best_t = te;
					best_y = p[1];
					memcpy(out->aim, p, sizeof(out->aim));
				}
			}
	if(ok) {
		out->code = VEHICLE_SMOKE_REACH_OK;
		out->entry = best_t;
	} else if(why_t < INFINITY) {
		out->code = why;
		out->entry = why_t;
		out->occ = why == VEHICLE_SMOKE_REACH_ENTITY ? why_occ : 0;
	} else {
		out->code = VEHICLE_SMOKE_REACH_FAR;
		out->entry = far_t;
	}
	return out->code;
}

bool vehicle_smoke_host_aim(const struct vehicle_smoke_reach_scene* sc,
							const float eye[3], float out[3]) {
	struct vehicle_smoke_reach r;
	if(vehicle_smoke_guest_aim(sc, eye, &r) == VEHICLE_SMOKE_REACH_OK) {
		memcpy(out, r.aim, sizeof(r.aim));
		return true;
	}
	vehicle_smoke_hull_aim(sc->target, eye, out);
	return false;
}

/* The stand search reads the same cells many times: a small cache around
 * the target (single-threaded driver; reset per search). */
#define VS_GR_CX 24
#define VS_GR_CY 10
static struct {
	const struct vehicle_smoke_reach_scene* sc;
	int ox, oy, oz;
	int8_t c[VS_GR_CX][VS_GR_CY][VS_GR_CX];
} s_gr_cache;

static uint8_t vs_gr_cached(void* user, int x, int y, int z) {
	(void)user;
	int i = x - s_gr_cache.ox, j = y - s_gr_cache.oy, l = z - s_gr_cache.oz;
	if(i < 0 || j < 0 || l < 0 || i >= VS_GR_CX || j >= VS_GR_CY
	   || l >= VS_GR_CX)
		return vs_gr_cell(s_gr_cache.sc, x, y, z);
	if(s_gr_cache.c[i][j][l] < 0)
		s_gr_cache.c[i][j][l] = (int8_t)vs_gr_cell(s_gr_cache.sc, x, y, z);
	return (uint8_t)s_gr_cache.c[i][j][l];
}

/* The scene behind a cached copy (vs_gr_cache_reset): its `user` belongs to
 * the original's callbacks. */
static const struct vehicle_smoke_reach_scene* vs_gr_cache_src(
	const struct vehicle_smoke_reach_scene* sc) {
	return sc->cell == vs_gr_cached && s_gr_cache.sc ? s_gr_cache.sc : sc;
}

/* r3: an open door (the pen's way out, vsp_sl_plan) is walked through only
 * on a route home, never on the way to a stand (P2 never walks into the pen);
 * its 0.8125 m opening fits P2's 0.6 m body, not the pig's 0.9 m. */
static bool s_gr_door_ok;

/* r10: an open fixture door is passed only beside its panel, the slab on
 * the cell's west edge (block_door.c state 0, x 0..0.1875). Measured: FV10
 * vs_pc_boat_20261113_043006, P2 planned its way home through the pen's
 * north door and then west inside that cell, across the panel
 * (guest_home_walk_timeout); vs_pc_pig_20261113_042914, P2 at the pen's west
 * end walked into the panel (guest_stand_walk_timeout). */
static bool vs_gr_door_panel(const struct vehicle_smoke_reach_scene* sc,
							 float x, float z, int y0, int y1) {
	for(int c = 0; c < 4; c++) {
		int cx = (int)floorf(x + ((c & 1) ? VS_GR_HALF : -VS_GR_HALF));
		int cz = (int)floorf(z + ((c & 2) ? VS_GR_HALF : -VS_GR_HALF));
		for(int y = y0; y <= y1; y++)
			if(vs_gr_cell(sc, cx, y, cz) == VEHICLE_SMOKE_CELL_DOOR
			   && x - 0.3F < (float)cx + 0.1875F + 0.02F
			   && x + 0.3F > (float)cx - 0.02F)
				return true;
	}
	return false;
}

/* The body's cells at (x, z), feet in cell fy: solid floor under the centre,
 * open (or, on the way, rail) cells for the feet and head at every corner. */
static bool vs_gr_body_cells(const struct vehicle_smoke_reach_scene* sc,
							 float x, float z, int fy, bool allow_low) {
	if(vs_gr_door_panel(sc, x, z, fy, fy + 1))
		return false;
	if(vs_gr_cell(sc, (int)floorf(x), fy - 1, (int)floorf(z))
	   != VEHICLE_SMOKE_CELL_SOLID)
		return false;
	for(int c = 0; c < 4; c++) {
		int cx = (int)floorf(x + ((c & 1) ? VS_GR_HALF : -VS_GR_HALF));
		int cz = (int)floorf(z + ((c & 2) ? VS_GR_HALF : -VS_GR_HALF));
		for(int y = fy; y <= fy + 1; y++) {
			uint8_t k = vs_gr_cell(sc, cx, y, cz);
			if(k != VEHICLE_SMOKE_CELL_OPEN
			   && !(allow_low && k == VEHICLE_SMOKE_CELL_LOW)
			   && !(allow_low && s_gr_door_ok && k == VEHICLE_SMOKE_CELL_DOOR))
				return false;
		}
	}
	return true;
}

static bool vs_gr_overlap(const float a[6], const float b[6]) {
	return a[0] < b[3] && a[3] > b[0] && a[1] < b[4] && a[4] > b[1]
		&& a[2] < b[5] && a[5] > b[2];
}

/* r5 (C54): the boxes the walk's START body already stands in (bit 0 the
 * target, bit 1+k occ[k]). Beta's pig dismount leaves P2 on the pig's own
 * spot [Entity.mountEntity: setLocationAndAngles(posX, minY + height,
 * posZ)], inside its box once it has dropped to the floor, and a mob has no
 * collision box for a walking player, so that walk may leave the box; it
 * never enters another one. Zero outside a search. */
static unsigned s_gr_start_in;

/* The body at (x, z) grown by m keeps clear of the target and every box
 * (except a box the walk started inside, s_gr_start_in). */
static bool vs_gr_body_clear(const struct vehicle_smoke_reach_scene* sc,
							 float x, float z, float feet, float m) {
	float body[6] = {x - 0.3F - m, feet, z - 0.3F - m,
					 x + 0.3F + m, feet + 1.8F, z + 0.3F + m};
	/* r10: on the way (the 0.05 berth), not at a stand (0.25) */
	const unsigned pass = s_gr_start_in | (m < 0.1F ? sc->soft : 0u);
	if(!(pass & 1u) && vs_gr_overlap(body, sc->target))
		return false;
	for(unsigned k = 0; k < sc->n_occ && k < VEHICLE_SMOKE_REACH_OCC; k++)
		if(!(pass & (2u << k)) && vs_gr_overlap(body, sc->occ[k]))
			return false;
	return true;
}

/* Which boxes the start body (x, z, feet) stands in. */
static unsigned vs_gr_start_inside(const struct vehicle_smoke_reach_scene* sc,
								   float x, float z, float feet) {
	float body[6] = {x - 0.3F, feet, z - 0.3F, x + 0.3F, feet + 1.8F,
					 z + 0.3F};
	unsigned in = vs_gr_overlap(body, sc->target) ? 1u : 0u;
	for(unsigned k = 0; k < sc->n_occ && k < VEHICLE_SMOKE_REACH_OCC; k++)
		if(vs_gr_overlap(body, sc->occ[k]))
			in |= 2u << k;
	return in;
}

/* r6: the SOLID boxes (scene->solid: boats) the walk's start body stands ON:
 * its footprint over the box, its feet at the box top. Beta's get-off leaves
 * P2 at the boat's centre with its feet on the box top [Entity.java
 * mountEntity: setLocationAndAngles(posX, boundingBox.minY + height, posZ)],
 * and the boat's box holds a body up like a block [World.java
 * getCollidingBoundingBoxes adds EntityBoat.getBoundingBox()]; measured:
 * vs_pc_pig_20261113_001337, eye y 6.105 = boat top 4.485 + 1.62, the basin's
 * water under it, so no spot had a floor (guest_home_no_route). The walk
 * crosses the box top with ordinary steps and drops off its edge onto the
 * floor; it never gets back on. Zero outside a search. */
static unsigned s_gr_start_on;

static bool vs_gr_over(const float b[6], float x, float z) {
	return x + 0.3F > b[0] && x - 0.3F < b[3] && z + 0.3F > b[2]
		&& z - 0.3F < b[5];
}

static unsigned vs_gr_start_on_boxes(const struct vehicle_smoke_reach_scene* sc,
									 float x, float z, float feet) {
	unsigned on = 0;
	if((sc->solid & 1u) && vs_gr_over(sc->target, x, z)
	   && fabsf(feet - sc->target[4]) <= 0.1F)
		on |= 1u;
	for(unsigned k = 0; k < sc->n_occ && k < VEHICLE_SMOKE_REACH_OCC; k++)
		if((sc->solid & (2u << k)) && vs_gr_over(sc->occ[k], x, z)
		   && fabsf(feet - sc->occ[k][4]) <= 0.1F)
			on |= 2u << k;
	return on;
}

/* The body's footprint at (x, z) is still over a box the walk started on. */
static bool vs_gr_on_box(const struct vehicle_smoke_reach_scene* sc, float x,
						 float z) {
	if(!s_gr_start_on)
		return false;
	if((s_gr_start_on & 1u) && vs_gr_over(sc->target, x, z))
		return true;
	for(unsigned k = 0; k < sc->n_occ && k < VEHICLE_SMOKE_REACH_OCC; k++)
		if((s_gr_start_on & (2u << k)) && vs_gr_over(sc->occ[k], x, z))
			return true;
	return false;
}

/* The body on a box top at (x, z), feet at `feet`: every cell its corners
 * pass through is open (or rail). */
static bool vs_gr_top_cells(const struct vehicle_smoke_reach_scene* sc,
							float x, float z, float feet) {
	int y0 = (int)floorf(feet + 0.01F), y1 = (int)floorf(feet + 1.79F);
	if(vs_gr_door_panel(sc, x, z, y0, y1))
		return false;
	for(int c = 0; c < 4; c++) {
		int cx = (int)floorf(x + ((c & 1) ? VS_GR_HALF : -VS_GR_HALF));
		int cz = (int)floorf(z + ((c & 2) ? VS_GR_HALF : -VS_GR_HALF));
		for(int y = y0; y <= y1; y++) {
			uint8_t k = vs_gr_cell(sc, cx, y, cz);
			if(k != VEHICLE_SMOKE_CELL_OPEN && k != VEHICLE_SMOKE_CELL_LOW
			   && !(s_gr_door_ok && k == VEHICLE_SMOKE_CELL_DOOR))
				return false;
		}
	}
	return true;
}

/* The walk planner: a 0.5 m grid of (2*VS_GR_GRID+1)^2 body spots around
 * `centre` plus the start, joined by straight steps the body can take (solid
 * floor under the centre, open or rail body cells, clear of every box once it
 * has left the start), searched shortest-first (Dijkstra). */
#define VS_GR_N ((2 * VS_GR_GRID + 1) * (2 * VS_GR_GRID + 1))
static struct {
	float x[VS_GR_N + 1], z[VS_GR_N + 1], dist[VS_GR_N + 1];
	int16_t prev[VS_GR_N + 1];
	uint8_t ok[VS_GR_N + 1], done[VS_GR_N + 1];
	uint8_t on[VS_GR_N + 1]; /* r6: held up by a box the walk started on */
} s_gr_walk;

static bool vs_gr_spot(const struct vehicle_smoke_reach_scene* sc, float x,
					   float z, int fy, float feet, const float start[2]) {
	float sx = x - start[0], sz = z - start[1];
	bool near = sx * sx + sz * sz < 0.35F * 0.35F;
	/* r6: over a box the walk started on, that box is the floor; off it the
	 * body is on the block floor, feet at fy */
	if(vs_gr_on_box(sc, x, z))
		return vs_gr_top_cells(sc, x, z, feet)
			&& (near || vs_gr_body_clear(sc, x, z, feet, 0.05F));
	if(s_gr_start_on)
		return vs_gr_body_cells(sc, x, z, fy, true)
			&& vs_gr_body_clear(sc, x, z, (float)fy, 0.05F);
	return vs_gr_body_cells(sc, x, z, fy, true)
		&& (near || vs_gr_body_clear(sc, x, z, feet, 0.05F));
}

static bool vs_gr_segment(const struct vehicle_smoke_reach_scene* sc,
						  float x0, float z0, float x1, float z1, int fy,
						  float feet, const float start[2]) {
	float dx = x1 - x0, dz = z1 - z0;
	unsigned n = (unsigned)(sqrtf(dx * dx + dz * dz) / 0.1F) + 1u;
	for(unsigned k = 1; k <= n; k++) {
		float f = (float)k / (float)n;
		if(!vs_gr_spot(sc, x0 + dx * f, z0 + dz * f, fy, feet, start))
			return false;
	}
	return true;
}

/* Fills s_gr_walk from the start (index VS_GR_N). */
static void vs_gr_search(const struct vehicle_smoke_reach_scene* sc,
						 const float centre[2], const float start[2], int fy,
						 float feet) {
	const int w = 2 * VS_GR_GRID + 1;
	for(int i = 0; i <= VS_GR_N; i++) {
		if(i < VS_GR_N) {
			s_gr_walk.x[i] = centre[0] + 0.5F * (float)(i % w - VS_GR_GRID);
			s_gr_walk.z[i] = centre[1] + 0.5F * (float)(i / w - VS_GR_GRID);
			s_gr_walk.ok[i] = vs_gr_spot(sc, s_gr_walk.x[i], s_gr_walk.z[i],
										 fy, feet, start);
			s_gr_walk.on[i] = vs_gr_on_box(sc, s_gr_walk.x[i], s_gr_walk.z[i]);
		} else {
			s_gr_walk.x[i] = start[0];
			s_gr_walk.z[i] = start[1];
			s_gr_walk.ok[i] = 1;
			s_gr_walk.on[i] = s_gr_start_on != 0;
		}
		s_gr_walk.dist[i] = INFINITY;
		s_gr_walk.prev[i] = -1;
		s_gr_walk.done[i] = 0;
	}
	s_gr_walk.dist[VS_GR_N] = 0.0F;
	for(;;) {
		int u = -1;
		for(int i = 0; i <= VS_GR_N; i++)
			if(!s_gr_walk.done[i] && s_gr_walk.dist[i] < INFINITY
			   && (u < 0 || s_gr_walk.dist[i] < s_gr_walk.dist[u]))
				u = i;
		if(u < 0)
			return;
		s_gr_walk.done[u] = 1;
		for(int v = 0; v < VS_GR_N; v++) {
			if(s_gr_walk.done[v] || !s_gr_walk.ok[v])
				continue;
			/* r6: once off the box top the walk never gets back on (the
			 * robot does not jump; a boat top 0.6 above the floor is over
			 * the 0.5 step [EntityLiving.java:67 stepHeight]) */
			if(s_gr_walk.on[v] && !s_gr_walk.on[u])
				continue;
			float dx = s_gr_walk.x[v] - s_gr_walk.x[u];
			float dz = s_gr_walk.z[v] - s_gr_walk.z[u];
			float d = sqrtf(dx * dx + dz * dz);
			/* grid neighbours (8-way); the start joins spots within 0.75 m */
			if(d > (u == VS_GR_N ? 0.75F : 0.72F)
			   || s_gr_walk.dist[u] + d >= s_gr_walk.dist[v])
				continue;
			if(!vs_gr_segment(sc, s_gr_walk.x[u], s_gr_walk.z[u],
							  s_gr_walk.x[v], s_gr_walk.z[v], fy, feet, start))
				continue;
			s_gr_walk.dist[v] = s_gr_walk.dist[u] + d;
			s_gr_walk.prev[v] = (int16_t)u;
		}
	}
}

/* The route to spot `goal_i`, shortened to the legs a straight walk can take
 * (each kept waypoint is the farthest later one in a clear straight line). */
static bool vs_gr_route(const struct vehicle_smoke_reach_scene* sc, int goal_i,
						int fy, float feet, const float start[2],
						struct vehicle_smoke_reach* out) {
	int16_t path[VS_GR_N + 1];
	int n = 0;
	for(int i = goal_i; i >= 0 && n <= VS_GR_N; i = s_gr_walk.prev[i])
		path[n++] = (int16_t)i;
	/* path[n-1] is the start */
	out->n_route = 0;
	int at = n - 1;
	while(at > 0) {
		int next = at - 1;
		for(int j = 0; j < at - 1; j++)
			if(vs_gr_segment(sc, s_gr_walk.x[path[at]], s_gr_walk.z[path[at]],
							 s_gr_walk.x[path[j]], s_gr_walk.z[path[j]], fy,
							 feet, start)) {
				next = j;
				break;
			}
		if(out->n_route >= VEHICLE_SMOKE_ROUTE_MAX)
			return false;
		out->route[out->n_route][0] = s_gr_walk.x[path[next]];
		out->route[out->n_route][1] = s_gr_walk.z[path[next]];
		out->n_route++;
		at = next;
	}
	out->stand[0] = s_gr_walk.x[goal_i];
	out->stand[1] = s_gr_walk.z[goal_i];
	return true;
}

static void vs_gr_cache_reset(const struct vehicle_smoke_reach_scene* sc,
							  float cx, float cz, int fy,
							  struct vehicle_smoke_reach_scene* cs) {
	*cs = *sc;
	memset(&s_gr_cache, 0xFF, sizeof(s_gr_cache));
	s_gr_cache.sc = sc;
	s_gr_cache.ox = (int)floorf(cx) - VS_GR_CX / 2;
	s_gr_cache.oy = fy - 3;
	s_gr_cache.oz = (int)floorf(cz) - VS_GR_CX / 2;
	cs->cell = vs_gr_cached;
	cs->user = NULL;
}

enum vehicle_smoke_reach_code vehicle_smoke_guest_stand(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	struct vehicle_smoke_reach* out) {
	if(vehicle_smoke_guest_aim(sc, eye, out) == VEHICLE_SMOKE_REACH_OK)
		return out->code; /* stay: stand = the current spot, no route */
	struct vehicle_smoke_reach cur = *out;
	const float feet = eye[1] - VS_GR_EYE;
	const int fy = (int)floorf(feet + 0.01F);
	const float* t = sc->target;
	/* r10: columns at x .1 and .6, so one runs through the middle of every
	 * fixture door's opening (x .1875..1.0 of its cell, body 0.6 wide) */
	const float centre[2] = {floorf((t[0] + t[3]) * 0.5F * 2.0F) * 0.5F + 0.1F,
							 (t[2] + t[5]) * 0.5F};
	const float start[2] = {eye[0], eye[2]};
	struct vehicle_smoke_reach_scene cs;
	vs_gr_cache_reset(sc, centre[0], centre[1], fy, &cs);
	/* r5 (C54): P2 got off the pig inside its pen (the expected mount): the
	 * walk to the next stand starts within 1.2 m of the target's box and may
	 * leave through the pen's door and out of a box it stands in. Inside the
	 * 2 x 2 pen the body centre is never more than 1.14 m from the pig's box;
	 * outside it is at least 1.3 m away (the fence cell + half a body), so a
	 * stand walk never ENTERS by the door. The stand itself is never on the
	 * door cell and keeps its berth from every box. */
	float sx0 = fmaxf(fmaxf(t[0] - start[0], start[0] - t[3]), 0.0F);
	float sz0 = fmaxf(fmaxf(t[2] - start[1], start[1] - t[5]), 0.0F);
	bool by_target = sx0 * sx0 + sz0 * sz0 <= 1.2F * 1.2F;
	s_gr_door_ok = by_target;
	s_gr_start_in = by_target ? vs_gr_start_inside(sc, start[0], start[1], feet)
							  : 0u;
	/* r6: P2 stands on a boat top (its own get-off, wherever the target is):
	 * the walk leaves that box; a stand is on the block floor, the eye there
	 * at floor height */
	s_gr_start_on = vs_gr_start_on_boxes(sc, start[0], start[1], feet);
	s_gr_start_in |= s_gr_start_on;
	const float sfeet = s_gr_start_on ? (float)fy : feet;
	vs_gr_search(&cs, centre, start, fy, feet);
	int best_i = -1;
	bool walkable = false;
	struct vehicle_smoke_reach best, near_fail;
	memset(&best, 0, sizeof(best));
	memset(&near_fail, 0, sizeof(near_fail));
	near_fail.entry = INFINITY;
	for(int i = 0; i < VS_GR_N; i++) {
		if(s_gr_walk.dist[i] == INFINITY
		   || (best_i >= 0 && s_gr_walk.dist[i] >= s_gr_walk.dist[best_i]))
			continue;
		float sx = s_gr_walk.x[i], sz = s_gr_walk.z[i];
		float hx = fmaxf(fmaxf(t[0] - sx, sx - t[3]), 0.0F);
		float hz = fmaxf(fmaxf(t[2] - sz, sz - t[5]), 0.0F);
		float h = sqrtf(hx * hx + hz * hz);
		if(h < 0.55F || h > VEHICLE_SMOKE_GUEST_REACH - 0.1F
		   || s_gr_walk.on[i])
			continue;
		/* a stand: off the rails, a wider berth from EVERY box (also one
		 * the walk started inside) */
		unsigned start_in = s_gr_start_in;
		s_gr_start_in = 0;
		bool stand_ok = vs_gr_body_cells(&cs, sx, sz, fy, false)
			&& vs_gr_body_clear(&cs, sx, sz, sfeet, 0.25F);
		s_gr_start_in = start_in;
		if(!stand_ok)
			continue;
		walkable = true;
		const float e2[3] = {sx, sfeet + VS_GR_EYE, sz};
		struct vehicle_smoke_reach r;
		if(vehicle_smoke_guest_aim(&cs, e2, &r) != VEHICLE_SMOKE_REACH_OK) {
			if(r.entry < near_fail.entry)
				near_fail = r;
			continue;
		}
		/* r10: the walk stops within 0.25 m of the stand, so the server's
		 * sight line must hold all around it, not only from its centre.
		 * Measured: FV10 vs_pc_pig_20261113_053400, the stand's line to the
		 * boat grazed the corner of the track's stone stop: clear in the
		 * plan, blocked from where P2 stopped, re-planned to the same stand
		 * until the deadline (guest_stand_boat_no_sight_3.20). */
		bool around = true;
		for(int k = 0; k < 4 && around; k++) {
			const float e3[3] = {sx + ((k & 1) ? 0.2F : -0.2F), e2[1],
								 sz + ((k & 2) ? 0.2F : -0.2F)};
			around = vs_gr_sight(&cs, e3);
		}
		if(!around) {
			float dx = cs.sight_to[0] - sx, dy = cs.sight_to[1] - e2[1];
			float dz = cs.sight_to[2] - sz;
			float d = sqrtf(dx * dx + dy * dy + dz * dz);
			if(d < near_fail.entry) {
				memset(&near_fail, 0, sizeof(near_fail));
				near_fail.code = VEHICLE_SMOKE_REACH_SIGHT;
				near_fail.entry = d;
			}
			continue;
		}
		best_i = i;
		best = r;
	}
	bool routed = best_i >= 0 && vs_gr_route(&cs, best_i, fy, feet, start, &best);
	s_gr_door_ok = false;
	s_gr_start_in = 0;
	s_gr_start_on = 0;
	if(routed) {
		*out = best;
		return out->code;
	}
	*out = walkable ? near_fail : cur;
	out->n_route = 0;
	if(!walkable)
		out->code = VEHICLE_SMOKE_REACH_NO_STAND;
	return out->code;
}

enum vehicle_smoke_reach_code vehicle_smoke_guest_route(
	const struct vehicle_smoke_reach_scene* sc, const float eye[3],
	const float goal[2], struct vehicle_smoke_reach* out) {
	memset(out, 0, sizeof(*out));
	const float feet = eye[1] - VS_GR_EYE;
	const int fy = (int)floorf(feet + 0.01F);
	const float start[2] = {eye[0], eye[2]};
	struct vehicle_smoke_reach_scene cs;
	vs_gr_cache_reset(sc, goal[0], goal[1], fy, &cs);
	s_gr_door_ok = true;
	s_gr_start_in = vs_gr_start_inside(sc, start[0], start[1], feet);
	s_gr_start_on = vs_gr_start_on_boxes(sc, start[0], start[1], feet);
	s_gr_start_in |= s_gr_start_on;
	vs_gr_search(&cs, goal, start, fy, feet);
	/* the grid is centred on the goal: its middle spot IS the goal */
	const int g = VS_GR_N / 2;
	bool routed = s_gr_walk.dist[g] != INFINITY
		&& vs_gr_route(&cs, g, fy, feet, start, out);
	s_gr_door_ok = false;
	s_gr_start_in = 0;
	s_gr_start_on = 0;
	if(!routed) {
		out->n_route = 0;
		out->code = VEHICLE_SMOKE_REACH_NO_STAND;
		return out->code;
	}
	out->code = VEHICLE_SMOKE_REACH_OK;
	return out->code;
}

/* r11: the attempt record's LOS is the SERVER's own rule on the acting
 * view's blocks (server_local_entity_interaction_allowed: los_segment_blocked
 * from the eye to the entity's origin, a pig's eye at height * 0.85, with
 * los_block_occludes deciding which cells hide it). The old record walked a
 * private list (air, water, rail, fence) to a point 0.49 m short of the aim
 * point, so an open door on the line read as a wall: FV10 boat tape ops
 * 11/22/23/24/25, los false at 2.34-3.25 m with the camera hit and the
 * authority's "applied" both naming the target (vehicle_action_reach). */
bool vehicle_smoke_record_los(const float eye[3], const float origin[3],
							  uint8_t kind,
							  bool (*opaque)(int x, int y, int z, void* user),
							  void* user) {
	return !los_segment_blocked(eye[0], eye[1], eye[2], origin[0],
								origin[1] + (kind == VSP_PIG ? 0.9F * 0.85F
															 : 0.0F),
								origin[2], opaque, user);
}

static bool vs_gr_view_opaque(const struct vehicle_smoke_ctx* ctx, unsigned view,
							  int x, int y, int z);
struct vs_los_view {
	const struct vehicle_smoke_ctx* ctx;
	unsigned view;
};
static bool vs_los_opaque(int x, int y, int z, void* user) {
	const struct vs_los_view* v = user;
	return vs_gr_view_opaque(v->ctx, v->view, x, y, z);
}
static bool vs_los(const struct vehicle_smoke_ctx* ctx, unsigned view,
				   uint8_t kind, const float eye[3]) {
	struct vsp_vc vc;
	if(!ctx->block_at || !vs_vc(view, kind, &vc) || !vc.alive)
		return false;
	struct vs_los_view v = {ctx, view};
	return vehicle_smoke_record_los(eye, vc.pos, kind, vs_los_opaque, &v);
}

static bool vs_hop_aim_host(const struct vehicle_smoke_ctx* ctx, uint8_t kind,
							const float eye[3], float out[3]);

static void vs_frame(struct input_player_frame* f) {
	memset(f, 0, sizeof(*f));
	f->connected = true;
	f->category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++)
		f->glyphs[b] = -1;
}

static uint32_t vs_new_op(void) {
	return ++V.next_op;
}

/* r11: the ride request a session's NEXT own cart press authors: the client
 * allocates exactly next_request_seq + 1, 0 skipped (entity_minecart.c mount
 * intent, entity_local_player.c JUMP get-off). */
static uint32_t vs_next_ride_req(const struct client_session* s) {
	uint32_t req = s->ride.next_request_seq + 1u;
	return req ? req : 1u;
}

/* ---- main-owned records -------------------------------------------------- */

static void vs_push_phase(enum vsp_event ev, enum vsp_phase ph) {
	struct vsp_record r;
	vs_rec(&r, ev, VSP_PRODUCTION, 0);
	r.u.phase.phase_index = (uint32_t)ph;
	r.u.phase.pending_markers = 0;
	r.u.phase.open_ops = 0;
	(void)vs_push(&r);
}

static void vs_push_attempt(uint8_t action, uint8_t channel, unsigned view,
							uint8_t kind, uint8_t button, uint32_t op,
							const struct vehicle_smoke_ctx* ctx,
							uint32_t request_seq, bool desired) {
	struct client_session* who = view ? ctx->guest : ctx->host;
	struct vsp_record r;
	vs_rec(&r, VSP_EV_ACTION_ATTEMPT, VSP_SYNTHETIC, op);
	struct vsp_p_action_attempt* p = &r.u.attempt;
	p->action = action;
	p->channel = channel;
	p->source.slot = (uint8_t)view;
	p->source.generation = view ? who->local_generation : 0;
	p->source.wire_id = who->local_player ? who->local_player->id : 0;
	p->source.input_epoch = view ? vsp_client_actor_epoch(view) : ctx->epoch;
	struct vsp_vc vc;
	(void)vs_vc(view, kind, &vc);
	p->target = vc.target;
	p->button = button;
	p->edge_seq = button != VSP_BTN_NONE ? ++V.edge_seq : 0;
	p->held_ms = 0;
	p->request_seq = request_seq;
	p->desired_occupied = desired;
	float eye[3], tgt[3];
	vs_eye(who, eye);
	if(vs_target_point(view, kind, tgt)) {
		p->reach_m = vs_dist(eye, tgt);
		p->los = vs_los(ctx, view, kind, eye);
	}
	p->camera_hit = who->camera_hit.entity_hit ? who->camera_hit.entity_id : 0;
	(void)vs_push(&r);
}

/* `view` names the acting owner (0 host, 1 guest): the result's source is
 * that owner's actor. `request_seq` is the operation's own request (the
 * attempt's), not whatever stale ride state the client still holds. */
static void vs_push_client_result(uint8_t action, uint8_t status, uint8_t kind,
								  uint32_t op,
								  const struct vehicle_smoke_ctx* ctx,
								  const char* reason, unsigned view,
								  uint32_t request_seq) {
	struct vsp_record r;
	vs_rec(&r, VSP_EV_ACTION_RESULT, VSP_PRODUCTION, op);
	snprintf(r.reason, sizeof(r.reason), "%s", reason ? reason : "");
	struct vsp_p_action_result* p = &r.u.result;
	p->action = action;
	p->site = VSP_SITE_CLIENT;
	p->status = status;
	(void)vs_c(ctx, 0, &p->u.client.host);
	(void)vs_vc(0, kind, &p->u.client.vehicle);
	if(view) {
		struct vsp_c g;
		(void)vs_c(ctx, 1, &g);
		p->source = g.actor;
		struct vsp_vc gv;
		(void)vs_vc(1, kind, &gv);
		p->target = gv.target;
	} else {
		p->source = p->u.client.host.actor;
		p->target = p->u.client.vehicle.target;
	}
	p->request_seq = request_seq;
	p->ride_epoch = p->u.client.vehicle.ride_epoch;
	(void)vs_push(&r);
}

static void vs_push_client_iso(uint8_t stage, uint32_t op, uint8_t kind,
							   const struct vehicle_smoke_ctx* ctx) {
	struct vsp_record r;
	vs_rec(&r, VSP_EV_ISOLATION, VSP_PRODUCTION, op);
	struct vsp_p_isolation* p = &r.u.iso;
	p->stage = stage;
	p->owner = VSP_STAGE_CLIENT;
	p->attempt_op = op;
	(void)vs_c(ctx, 0, &p->u.client.host);
	(void)vs_c(ctx, 1, &p->u.client.guest);
	(void)vs_vc(0, kind, &p->u.client.vehicle);
	struct vsp_client_counters cc;
	vsp_client_counters(&cc);
	p->guest_follow_count = cc.guest_follow_count;
	p->unexpected_route_count = cc.unexpected_route_count;
	p->unexpected_attach_count = cc.unexpected_attach_count;
	/* guest pose delta: the client guest body against the bracket start,
	 * accumulated per frame by vs_ciso_track; C0 supplies no sample. */
	if(stage == VSP_STAGE_BEFORE) {
		V.ciso_open = true;
		V.ciso_max = 0.0F;
		V.ciso_have_pose = ctx->guest->local_player != NULL;
		V.ciso_gen = ctx->guest->local_generation;
		if(V.ciso_have_pose)
			memcpy(V.ciso_pose0, ctx->guest->local_player->pos,
				   sizeof(V.ciso_pose0));
	} else
		V.ciso_open = false;
	p->guest_pose_delta_max_m = V.ciso_max;
	(void)vs_push(&r);
}

static void vs_ciso_track(const struct vehicle_smoke_ctx* ctx) {
	if(!V.ciso_open || !ctx->guest->local_player)
		return;
	/* A readmission is a new guest lifetime: reseed from its first
	 * installed pose (same rule as the server bracket). */
	if(V.ciso_have_pose && ctx->guest->local_generation != V.ciso_gen)
		V.ciso_have_pose = false;
	if(!V.ciso_have_pose) { /* first genuinely installed body in the bracket */
		memcpy(V.ciso_pose0, ctx->guest->local_player->pos, sizeof(V.ciso_pose0));
		V.ciso_have_pose = true;
		V.ciso_gen = ctx->guest->local_generation;
		return;
	}
	float d = vs_dist(ctx->guest->local_player->pos, V.ciso_pose0);
	if(d > V.ciso_max)
		V.ciso_max = d;
}

static void vs_push_ui(uint8_t action, uint32_t player, uint8_t screen,
					   uint8_t button, uint32_t held_ms, bool delivered,
					   uint32_t op, const struct vehicle_smoke_ctx* ctx) {
	struct vsp_record r;
	vs_rec(&r, VSP_EV_UI_ACTION, VSP_SYNTHETIC, op);
	struct vsp_p_ui_action* p = &r.u.ui;
	p->action = action;
	p->player = player;
	p->screen = screen;
	p->button = button;
	p->held_ms = held_ms;
	p->edge_seq = button != VSP_BTN_NONE ? ++V.edge_seq : 0;
	p->delivered = delivered;
	p->input_epoch = player ? vsp_client_actor_epoch(player) : ctx->epoch;
	(void)vs_push(&r);
}

/* ---- the host interaction sub-machine ----------------------------------- */

static void vs_hop_start(uint8_t action, uint8_t kind, uint8_t button,
						 uint8_t expect) {
	memset(&V.hop, 0, sizeof(V.hop));
	V.hop.active = true;
	V.hop.action = action;
	V.hop.kind = kind;
	V.hop.target = V.targets[kind].id;
	V.hop.button = button;
	V.hop.expect = expect;
	V.hop.op = vs_new_op();
	V.hop.st_ms = V.now_ms;
}

static void vs_hop_stage(unsigned st) {
	V.hop.st = st;
	V.hop.st_ms = V.now_ms;
}

static enum input_button vs_ib(uint8_t button) {
	switch(button) {
		case VSP_BTN_ACTION1: return IB_ACTION1;
		case VSP_BTN_ACTION2: return IB_ACTION2;
		case VSP_BTN_JUMP: return IB_JUMP;
		default: return IB_GUI_CLICK;
	}
}

static const char* const k_act_name[] = {
	"saddle", "mount", "dismount", "switch", "guest_ui", "guest_use",
	"guest_cart_intent", "guest_cart_control", "guest_dismount"};

static void vs_hop_fail(const char* what) {
	const struct vs_hop* h = &V.hop;
	fprintf(stderr, "[vehicle_smoke] O15 hop-fail %s_st%u kind=%u target=%u: "
			"aim frames=%u gate=%u none=%u other=%u(last id %u) far=%u notgt=%u; "
			"last eye=(%.3f,%.3f,%.3f) tgt=(%.3f,%.3f,%.3f) dist=%.3f\n",
			what, h->st, (unsigned)h->kind, (unsigned)h->target, (unsigned)h->d_frames,
			(unsigned)h->d_gate, (unsigned)h->d_none, (unsigned)h->d_other,
			(unsigned)h->d_other_id, (unsigned)h->d_far, (unsigned)h->d_notgt,
			h->d_eye[0], h->d_eye[1], h->d_eye[2], h->d_tgt[0], h->d_tgt[1],
			h->d_tgt[2], h->d_dist);
	char code[96];
	snprintf(code, sizeof(code), "%s_%s_st%u", k_act_name[V.hop.action], what,
			 V.hop.st);
	vs_fail(code);
}

/* 0 running, 1 done, -1 failed. The host keeps looking at the target and
 * its five script buttons stay NEUTRAL except on the single press frame. */
static int vs_hop_step(const struct vehicle_smoke_ctx* ctx,
					   struct vehicle_smoke_actions* out) {
	struct vs_hop* h = &V.hop;
	if(!h->active)
		return 1;
	out->host_buttons_armed = true;
	float eye[3], tgt[3];
	vs_eye(ctx->host, eye);
	bool have_tgt = vs_hop_aim_host(ctx, h->kind, eye, tgt);
	if(have_tgt) {
		out->host_look = true;
		vs_aim(eye, tgt, &out->host_yaw, &out->host_pitch);
		/* Look down at the mount being ridden. O06: the cart's JUMP dismount
		 * too -- every attempt (JUMP included) names a target the real
		 * camera hits (grader operation(): camera_hit == target); first
		 * reached once the cart's p1 could get this far. */
		if((h->kind == VSP_PIG || h->kind == VSP_CART)
		   && h->action == VSP_ACT_DISMOUNT)
			out->host_pitch = 3.0F;
	}
	if(V.now_ms - h->st_ms > VS_STAGE_MS) {
		vs_hop_fail("timeout");
		return -1;
	}
	switch(h->st) {
		case 0: { /* aim; wait for a settled real camera hit */
			h->d_frames++;
			if(!vs_paced() || V.last_edge
			   || !client_session_host_gameplay_active(ctx->host)) {
				h->d_gate++;
				return 0;
			}
			bool hit = ctx->host->camera_hit.entity_hit
				&& ctx->host->camera_hit.entity_id == h->target;
			memcpy(h->d_eye, eye, sizeof(h->d_eye));
			if(have_tgt)
				memcpy(h->d_tgt, tgt, sizeof(h->d_tgt));
			h->d_dist = have_tgt ? vs_dist(eye, tgt) : -1.0F;
			if(!have_tgt)
				h->d_notgt++;
			else if(!ctx->host->camera_hit.entity_hit)
				h->d_none++;
			else if(!hit) {
				h->d_other++;
				h->d_other_id = ctx->host->camera_hit.entity_id;
			} else if(vs_dist(eye, tgt) > VS_REACH_RAY + 1.5F)
				h->d_far++;
			if(!hit || !have_tgt || vs_dist(eye, tgt) > VS_REACH_RAY + 1.5F)
				return 0;
			vs_hop_stage(1);
			return 0;
		}
		case 1: { /* the press: the attempt is recorded on the SAME frame the
				   * edge is delivered, and only if the camera still hits the
				   * target THEN. A ridden pig wanders under the host (Beta
				   * pig AI), so a hit seen one frame earlier can be gone on
				   * the press frame -- the client then sends nothing and the
				   * attempt would name a press that never reached the wire
				   * (measured: pig->boat switch_timeout, hit=0 on the press
				   * frame). Lost hit: back to aiming, nothing recorded. */
			bool hit = ctx->host->camera_hit.entity_hit
				&& ctx->host->camera_hit.entity_id == h->target;
			if(!hit || !have_tgt || vs_dist(eye, tgt) > VS_REACH_RAY + 1.5F) {
				vs_hop_stage(0);
				return 0;
			}
			vsp_set_op(h->op);
			/* request_seq: only a CART interaction authors a ride request,
			 * and the press allocates exactly next_request_seq + 1 (0 is
			 * skipped) -- entity_minecart.c (mount) / entity_local_player.c
			 * (JUMP dismount). Boat/pig requests carry none. The grader
			 * checks it against the authority's value from the real RPC. */
			uint32_t req = 0;
			if(h->kind == VSP_CART) {
				req = ctx->host->ride.next_request_seq + 1u;
				if(req == 0)
					req = 1;
			}
			h->request_seq = req;
			vs_push_attempt(h->action, VSP_CH_HOST_BUTTONS, 0, h->kind,
							h->button, h->op, ctx, req,
							h->expect == VS_EXPECT_MOUNTED);
			h->edge_seq = V.edge_seq;
			out->host_buttons[vs_ib(h->button)] = true;
			h->press_ms = V.now_ms;
			V.last_edge = true;
			vs_hop_stage(2);
			return 0;
		}
		case 2: /* neutral again */
			vs_hop_stage(3);
			return 0;
		case 3: /* the AUTHORITY's result for exactly this op */
			if(V.obs.auth_op != h->op)
				return 0;
			if(V.obs.auth_status != VSP_ST_APPLIED) {
				char what[64];
				snprintf(what, sizeof(what), "refused_%.24s", V.obs.auth_reason);
				vs_hop_fail(what);
				return -1;
			}
			h->serial = V.obs.auth_serial;
			vs_hop_stage(4);
			return 0;
		case 4: { /* the client settles the same relation */
			struct vsp_c c;
			struct vsp_vc vc;
			if(!vs_c(ctx, 0, &c))
				return 0;
			(void)vs_vc(0, h->kind, &vc);
			bool settled = h->expect == VS_EXPECT_MOUNTED
				? vs_client_mounted(&c, &vc)
				: h->expect == VS_EXPECT_DETACHED ? vs_client_detached(&c)
				: (vc.alive && vc.saddled);
			if(!settled)
				return 0;
			if(!vs_paced())
				return 0;
			vs_push_client_result(h->action, VSP_ST_APPLIED, h->kind, h->op,
								  ctx, "", 0, h->request_seq);
			h->active = false;
			return 1;
		}
		default:
			vs_hop_fail("bad_stage");
			return -1;
	}
}

/* ---- C52: the guest's reach scene, as the guest's view holds it ---------- */

static const char* s_gr_occ_name[VEHICLE_SMOKE_REACH_OCC];

static uint8_t vs_gr_view_cell(const struct vehicle_smoke_ctx* ctx,
							   unsigned view, int x, int y, int z) {
	uint8_t type = 0;
	if(!ctx->block_at || !ctx->block_at(view, x, y, z, &type))
		return VEHICLE_SMOKE_CELL_SOLID; /* not resident: never assume open */
	switch(type) {
		case BLOCK_AIR: return VEHICLE_SMOKE_CELL_OPEN;
		case BLOCK_WATER_STILL:
		case BLOCK_WATER_FLOW:
		case BLOCK_LAVA_STILL:
		case BLOCK_LAVA_FLOW: return VEHICLE_SMOKE_CELL_FLUID;
		case BLOCK_RAIL:
		case BLOCK_POWERED_RAIL:
		case BLOCK_DETECTOR_RAIL: return VEHICLE_SMOKE_CELL_LOW;
		case BLOCK_DOOR_WOOD: return VEHICLE_SMOKE_CELL_DOOR;
		default: return VEHICLE_SMOKE_CELL_SOLID;
	}
}

static uint8_t vs_gr_world_cell(void* user, int x, int y, int z) {
	return vs_gr_view_cell(user, 1, x, y, z);
}

static uint8_t vs_gr_host_cell(void* user, int x, int y, int z) {
	return vs_gr_view_cell(user, 0, x, y, z);
}

/* r7: the server's occlusion rule (mob_los_cell_opaque: los_block_occludes
 * over the block registry) on the guest view's blocks; a cell that is not
 * resident hides the target (never assume open). */
static bool vs_gr_view_opaque(const struct vehicle_smoke_ctx* ctx, unsigned view,
							  int x, int y, int z) {
	uint8_t type = 0;
	if(!ctx->block_at || !ctx->block_at(view, x, y, z, &type))
		return true;
	const struct block* b = blocks[type];
	return b && los_block_occludes(b->can_see_through, b->opacity,
								   b->place_ignore);
}

static bool vs_gr_world_opaque(void* user, int x, int y, int z) {
	return vs_gr_view_opaque(user, 1, x, y, z);
}

static bool vs_gr_host_opaque(void* user, int x, int y, int z) {
	return vs_gr_view_opaque(user, 0, x, y, z);
}

/* The target's guest-view box, the other two vehicles and the host body (the
 * guest pane's pick peer), plus the guest view's blocks. */
static unsigned s_gr_host_bit; /* the host body's bit in the last scene, 0 none */

static bool vs_gr_scene(const struct vehicle_smoke_ctx* ctx, uint8_t kind,
						struct vehicle_smoke_reach_scene* sc) {
	memset(sc, 0, sizeof(*sc));
	s_gr_host_bit = 0;
	sc->kind = kind;
	if(!ctx->guest || !V.targets[kind].id
	   || !vsp_client_entity_box(1, V.targets[kind].id, sc->target))
		return false;
	if(kind == VSP_BOAT)
		sc->solid |= 1u; /* r6: a boat's box holds a body up */
	if(kind == VSP_PIG) {
		sc->soft |= 1u; /* r10: a walker pushes through a pig */
		/* VEH-GAPS (2): more hull lines for the pig (5 an axis over its
		 * grown box, as the host's aim): past the door panels the 3-line
		 * aim finds no clear line to a pig in parts of the pen */
		sc->grid = VEHICLE_SMOKE_PIG_GRID;
	}
	for(uint8_t k = 0; k < 3; k++)
		if(k != kind && V.targets[k].id
		   && vsp_client_entity_box(1, V.targets[k].id, sc->occ[sc->n_occ])) {
			if(k == VSP_BOAT)
				sc->solid |= 2u << sc->n_occ;
			if(k == VSP_PIG)
				sc->soft |= 2u << sc->n_occ;
			s_gr_occ_name[sc->n_occ++] = vsp_kind_name((enum vsp_kind)k);
		}
	struct entity* h = ctx->host ? ctx->host->local_player : NULL;
	struct AABB b;
	if(h && h->getBoundingBox && h->getBoundingBox(h, &b) > 0) {
		float* o = sc->occ[sc->n_occ];
		o[0] = b.x1;
		o[1] = b.y1;
		o[2] = b.z1;
		o[3] = b.x2;
		o[4] = b.y2;
		o[5] = b.z2;
		s_gr_host_bit = 2u << sc->n_occ;
		s_gr_occ_name[sc->n_occ++] = "host";
	}
	sc->cell = vs_gr_world_cell;
	sc->user = (void*)ctx;
	/* r7: the far end of the server's sight line: the entity's origin, a
	 * living target's eye at height * 0.85 [EntityLiving.java:89; EntityPig
	 * setSize(0.9, 0.9)], 0 for a boat or cart [Entity.java:603] */
	struct vsp_vc vc;
	if(vs_vc(1, kind, &vc) && vc.alive) {
		sc->sight = true;
		sc->sight_to[0] = vc.pos[0];
		sc->sight_to[1] = vc.pos[1] + (kind == VSP_PIG ? 0.9F * 0.85F : 0.0F);
		sc->sight_to[2] = vc.pos[2];
		sc->opaque = vs_gr_world_opaque;
	}
	return true;
}

/* r10: the HOST's hop scene, in the host's own view: the target, the other
 * two vehicles (the one being ridden among them) and P2's body as boxes in
 * the way, the host view's blocks, and the server's sight line. Measured:
 * FV9 vs_pc_cart_20261113_022852, the host on the cart aimed at the boat's
 * nearest hull point 1.377 m away and its ray entered the ridden cart's own
 * box on 14726 of 14726 frames (switch_timeout_st0). */
static bool vs_hop_aim_host(const struct vehicle_smoke_ctx* ctx, uint8_t kind,
							const float eye[3], float out[3]) {
	struct vehicle_smoke_reach_scene sc;
	memset(&sc, 0, sizeof(sc));
	sc.kind = kind;
	if(!V.targets[kind].id
	   || !vsp_client_entity_box(0, V.targets[kind].id, sc.target))
		return vs_target_point(0, kind, out);
	for(uint8_t k = 0; k < 3; k++)
		if(k != kind && V.targets[k].id
		   && vsp_client_entity_box(0, V.targets[k].id, sc.occ[sc.n_occ]))
			sc.n_occ++;
	struct entity* g = ctx->guest ? ctx->guest->local_player : NULL;
	struct AABB b;
	if(g && g->getBoundingBox && g->getBoundingBox(g, &b) > 0) {
		float* o = sc.occ[sc.n_occ++];
		o[0] = b.x1;
		o[1] = b.y1;
		o[2] = b.z1;
		o[3] = b.x2;
		o[4] = b.y2;
		o[5] = b.z2;
	}
	sc.cell = vs_gr_host_cell;
	sc.user = (void*)ctx;
	struct vsp_vc vc;
	if(vs_vc(0, kind, &vc) && vc.alive) {
		sc.sight = true;
		sc.sight_to[0] = vc.pos[0];
		sc.sight_to[1] = vc.pos[1] + (kind == VSP_PIG ? 0.9F * 0.85F : 0.0F);
		sc.sight_to[2] = vc.pos[2];
		sc.opaque = vs_gr_host_opaque;
	}
	sc.reach = VEHICLE_SMOKE_HOST_REACH;
	sc.grid = VEHICLE_SMOKE_HOST_GRID;
	/* 9^3 lines are searched at most every 100 ms, over cached cells; in
	 * between the hop keeps looking at the point found (the vehicles move
	 * centimetres in that time) */
	static struct {
		uint32_t ms;
		uint8_t kind;
		bool have;
		float aim[3];
	} memo;
	if(!memo.have || memo.kind != kind || V.now_ms - memo.ms >= 100u
	   || V.now_ms < memo.ms) {
		struct vehicle_smoke_reach_scene cs;
		vs_gr_cache_reset(&sc, (eye[0] + (sc.target[0] + sc.target[3]) * 0.5F) * 0.5F,
						  (eye[2] + (sc.target[2] + sc.target[5]) * 0.5F) * 0.5F,
						  (int)floorf(eye[1] - VS_GR_EYE), &cs);
		(void)vehicle_smoke_host_aim(&cs, eye, memo.aim);
		memo.ms = V.now_ms;
		memo.kind = kind;
		memo.have = true;
	}
	memcpy(out, memo.aim, sizeof(memo.aim));
	return true;
}

/* r5: every guest reach/probe failure logs the scene it failed in (stderr
 * only, never the tape): P2's eye and pick, the target's box, every other
 * box and the cells around P2's feet. */
static void vs_guest_diag(const struct vehicle_smoke_ctx* ctx, const char* what,
						  uint8_t kind) {
#ifdef PLATFORM_WII
	/* VEH-GAPS r2 (maintainer OK 2026-11-16): nothing reads stderr on the
	 * console and the TEST image sat at its __bss_end ceiling. The tape rows
	 * (vehicle_diag) and every fail code are unchanged. */
	(void)ctx;
	(void)what;
	(void)kind;
#else
	if(!ctx->guest)
		return;
	float eye[3];
	vs_eye(ctx->guest, eye);
	fprintf(stderr, "[vehicle_smoke] r5 guest-fail %s kind=%u target=%u: "
			"eye=(%.3f,%.3f,%.3f) pick=%d id=%u t_ms=%u\n",
			what, (unsigned)kind, (unsigned)V.targets[kind].id, eye[0], eye[1],
			eye[2], (int)ctx->guest->camera_hit.entity_hit,
			(unsigned)ctx->guest->camera_hit.entity_id, (unsigned)V.now_ms);
	struct vehicle_smoke_reach_scene sc;
	if(!vs_gr_scene(ctx, kind, &sc)) {
		fprintf(stderr, "[vehicle_smoke] r5 guest-fail: no scene\n");
		return;
	}
	fprintf(stderr, "[vehicle_smoke] r5   target box (%.3f,%.3f,%.3f)-(%.3f,%.3f,%.3f)\n",
			sc.target[0], sc.target[1], sc.target[2], sc.target[3],
			sc.target[4], sc.target[5]);
	for(unsigned k = 0; k < sc.n_occ; k++)
		fprintf(stderr, "[vehicle_smoke] r5   occ %s (%.3f,%.3f,%.3f)-(%.3f,%.3f,%.3f)\n",
				s_gr_occ_name[k] ? s_gr_occ_name[k] : "?", sc.occ[k][0],
				sc.occ[k][1], sc.occ[k][2], sc.occ[k][3], sc.occ[k][4],
				sc.occ[k][5]);
	int fx = (int)floorf(eye[0]), fz = (int)floorf(eye[2]);
	int fy = (int)floorf(eye[1] - 1.62F + 0.01F);
	for(int y = fy + 1; y >= fy - 1; y--) {
		fprintf(stderr, "[vehicle_smoke] r5   cells y=%d (x %d..%d, z rows %d..%d):",
				y, fx - 3, fx + 3, fz - 3, fz + 3);
		for(int z = fz - 3; z <= fz + 3; z++) {
			fputc(' ', stderr);
			for(int x = fx - 3; x <= fx + 3; x++)
				fputc("oFLSD?"[vs_gr_world_cell((void*)ctx, x, y, z) % 6u], stderr);
		}
		fputc('\n', stderr);
	}
#endif
}

/* The run's own fail code for an unreachable guest target: what failed
 * (stand / aim), the kind, and the distance or the blocker. */
static void vs_gr_fail(const char* what, uint8_t kind,
					   const struct vehicle_smoke_reach* r) {
	char code[48];
	const char* k = vsp_kind_name((enum vsp_kind)kind);
	float d = r->entry < 99.0F ? r->entry : 99.0F;
	switch(r->code) {
		case VEHICLE_SMOKE_REACH_ENTITY:
			snprintf(code, sizeof(code), "%s_%s_blocked_%s", what, k,
					 r->occ < VEHICLE_SMOKE_REACH_OCC && s_gr_occ_name[r->occ]
						 ? s_gr_occ_name[r->occ] : "entity");
			break;
		case VEHICLE_SMOKE_REACH_BLOCK:
			snprintf(code, sizeof(code), "%s_%s_blocked_block_%.2f", what, k, d);
			break;
		case VEHICLE_SMOKE_REACH_NO_STAND:
			snprintf(code, sizeof(code), "%s_%s_no_stand_%.2f", what, k, d);
			break;
		case VEHICLE_SMOKE_REACH_SIGHT:
			snprintf(code, sizeof(code), "%s_%s_no_sight_%.2f", what, k, d);
			break;
		default:
			snprintf(code, sizeof(code), "%s_%s_far_%.2f", what, k, d);
			break;
	}
	vs_fail(code);
}

static uint8_t vs_dismount_button(uint8_t kind);

/* ---- the P2 negative probe sub-machine ----------------------------------- */

static void vs_probe_start(uint8_t kind, uint8_t channel, uint8_t rpc,
						   bool occupied) {
	memset(&V.probe, 0, sizeof(V.probe));
	V.probe.active = true;
	V.probe.kind = kind;
	V.probe.channel = channel;
	V.probe.rpc = rpc;
	V.probe.occupied = occupied;
	V.probe.target = V.targets[kind].id;
	V.probe.op = vs_new_op();
	V.probe.st_ms = V.now_ms;
	V.probe.action = channel == VSP_CH_GUEST_FRAME ? VSP_ACT_GUEST_UI
		: rpc == VSP_RPC_MINECART_RIDE_INTENT ? VSP_ACT_GUEST_CART_INTENT
		: rpc == VSP_RPC_MINECART_CONTROL ? VSP_ACT_GUEST_CART_CONTROL
		: VSP_ACT_GUEST_USE;
	/* r3: on an empty cart P2's use is its ACTION2 (the client's ride
	 * intent, f725c78ec) and the explicit RIDE_INTENT; ENTITY_USE on a cart
	 * and CONTROL never mount a cart (cart_use_unchanged_authority). */
	V.probe.expect_mount = !occupied
		&& (kind == VSP_CART
				? (V.probe.action == VSP_ACT_GUEST_UI
				   || V.probe.action == VSP_ACT_GUEST_CART_INTENT)
				: (V.probe.action == VSP_ACT_GUEST_UI
				   || V.probe.action == VSP_ACT_GUEST_USE));
}

static void vs_probe_stage(unsigned st) {
	V.probe.st = st;
	V.probe.st_ms = V.now_ms;
}

/* B22 #3: one vehicle_diag row at a guest probe stage timeout (the boat
 * get-off stalled at st6 3/3 on the Wii with nothing on the tape: which gate
 * stayed shut and what P2's pick named). Queued BEFORE the fail record. */
static void vs_diag_probe_row(const struct vehicle_smoke_ctx* ctx,
							  const char* what, int accepted, int admitted) {
	const struct vs_probe* p = &V.probe;
	char* slot;
	if(!ctx->guest || !vs_diag_slot(&slot))
		return;
	struct vehicle_smoke_diag_probe d;
	memset(&d, 0, sizeof(d));
	d.what = what;
	d.presses = p->presses;
	d.accepted = accepted;
	d.admitted = admitted;
	d.kind = vsp_kind_name((enum vsp_kind)V.cfg.kind);
	d.probe_kind = vsp_kind_name((enum vsp_kind)p->kind);
	d.ms = V.now_ms;
	d.op = p->op;
	d.dis_op = p->dis_op;
	d.target = p->target;
	d.stage = p->st;
	d.reach_code = (int)p->reach.code;
	vs_eye(ctx->guest, d.eye);
	if(vsp_client_entity_box(1, p->target, d.box)) {
		d.have_box = true;
		vehicle_smoke_hull_aim(d.box, d.eye, d.aim);
		d.d_aim = vs_dist(d.eye, d.aim);
	}
	struct vsp_vc vc;
	if(vs_vc(1, p->kind, &vc) && vc.alive) {
		d.have_target = true;
		memcpy(d.target_pos, vc.pos, sizeof(d.target_pos));
		d.d_target = vs_dist(d.eye, d.target_pos);
	}
	if(ctx->host && ctx->host->local_player) {
		d.host_present = true;
		d.host_id = ctx->host->local_player->id;
		memcpy(d.host_pos, ctx->host->local_player->pos, sizeof(d.host_pos));
		vs_eye(ctx->host, d.host_eye);
	}
	const struct camera_ray_result* h = &ctx->guest->camera_hit;
	d.pick.entity_hit = h->entity_hit;
	d.pick.entity_id = h->entity_id;
	d.pick.what = "none";
	if(h->entity_hit) {
		d.pick.what = "other";
		for(unsigned k = 0; k < VSP_KIND_COUNT; k++)
			if(V.targets[k].id == h->entity_id)
				d.pick.what = vsp_kind_name((enum vsp_kind)k);
		if(d.host_present && h->entity_id == d.host_id)
			d.pick.what = "host";
		d.pick.have_box = vsp_client_entity_box(1, h->entity_id, d.pick.box);
	}
	d.pick.block_hit = h->hit;
	d.pick.cell[0] = (int32_t)h->x;
	d.pick.cell[1] = (int32_t)h->y;
	d.pick.cell[2] = (int32_t)h->z;
	d.paced = vs_paced();
	d.line_pending = V.line_pending;
	d.pending_records = vsp_pending_records();
	d.skipped = V.diag_skipped;
	if(vehicle_smoke_diag_probe_line(&d, slot, vs_diag_cap()))
		V.diag_n++;
	else
		V.diag_skipped++;
}

/* B22 #3 (pig runs): the guest's pose for the first 2 s after its own
 * get-off, one sample per 100 ms, ONE row per get-off (b45_pig1: the client
 * body was 0.26 m inside the boat box 18 ms after the server had it on top,
 * then fell into the basin; which came first is not on the tape). r2: opened
 * at the press, the 2 s window starts at the CONFIRMED release
 * (vs_dismount_released); bounded by VEHICLE_SMOKE_DTRACK_WAIT_MS. */
static void vs_dtrack_start(const struct vs_probe* p) {
	if(V.cfg.kind != VSP_PIG)
		return;
	vs_dtrack_flush();
	if(V.dtrack_count >= VS_DTRACK_MAX) {
		V.diag_skipped++;
		return;
	}
	memset(&V.dtrack, 0, sizeof(V.dtrack));
	V.dtrack.kind = vsp_kind_name((enum vsp_kind)V.cfg.kind);
	V.dtrack.probe_kind = vsp_kind_name((enum vsp_kind)p->kind);
	V.dtrack.index = ++V.dtrack_count;
	V.dtrack.op = p->op;
	V.dtrack.dis_op = p->dis_op;
	V.dtrack.boat_id = V.targets[VSP_BOAT].id;
	vehicle_smoke_dtrack_press(&V.dtrack, V.now_ms);
	V.dtrack_active = true;
}

/* r2: the authority's applied guest_dismount for this get-off has been
 * observed: anchor the track and open the body grade (Sol R109 P1) */
static void vs_dismount_released(const struct vs_probe* p) {
	if(V.dtrack_active && V.dtrack.dis_op == p->dis_op)
		vehicle_smoke_dtrack_release(&V.dtrack, V.now_ms);
	V.dgrade_kind = p->kind;
	V.dgrade_target = p->target;
	vehicle_smoke_dismount_grade_open(&V.dgrade, V.now_ms);
}

static void vs_dtrack_sample(const struct vehicle_smoke_ctx* ctx) {
	if(!V.dtrack_active)
		return;
	struct vehicle_smoke_diag_track* t = &V.dtrack;
	if(t->released && t->walk_dt_ms < 0 && V.gpos.sub == 9
	   && V.gpos.walk_ms >= t->t0_ms)
		t->walk_dt_ms = (int32_t)(V.gpos.walk_ms - t->t0_ms);
	if(vehicle_smoke_dtrack_due(t, V.now_ms) && ctx->guest
	   && ctx->guest->local_player) {
		const struct entity* e = ctx->guest->local_player;
		t->s[t->n].dt_ms = V.now_ms - t->t0_ms;
		memcpy(t->s[t->n].pos, e->pos, sizeof(t->s[t->n].pos));
		t->s[t->n].eye_y = ctx->guest->camera.y;
		t->s[t->n].ground = e->on_ground;
		float box[6] = {0};
		t->s[t->n].boat = vsp_client_entity_box(1, t->boat_id, box);
		t->s[t->n].boat_y[0] = box[1];
		t->s[t->n].boat_y[1] = box[4];
		t->n++;
	}
	if(vehicle_smoke_dtrack_done(t, V.now_ms))
		vs_dtrack_flush();
}

/* r2 (Sol R109 P1): grade P2's body after its own get-off, every frame from
 * the confirmed release until its first walk input (at most 2 s); a fault is
 * latched and fails the run BY NAME once the get-off track (pig runs) has its
 * evidence -- whatever the walk home does afterwards. */
static void vs_dismount_grade(const struct vehicle_smoke_ctx* ctx,
							  const struct vehicle_smoke_actions* out) {
	if(!V.dgrade.open || !ctx->guest || !ctx->guest->local_player)
		return;
	const struct entity* e = ctx->guest->local_player;
	struct AABB bb;
	float body[6], veh[6] = {0};
	if(!e->getBoundingBox || e->getBoundingBox(e, &bb) == 0)
		return;
	body[0] = bb.x1; body[1] = bb.y1; body[2] = bb.z1;
	body[3] = bb.x2; body[4] = bb.y2; body[5] = bb.z2;
	struct vsp_c g;
	bool detached = vs_c(ctx, 1, &g) && vs_client_detached(&g);
	bool have_veh = vsp_client_entity_box(1, V.dgrade_target, veh);
	const struct input_player_frame* f = &out->guest_frame;
	bool walk = out->guest_frame_valid
		&& (f->down[IB_FORWARD] || f->down[IB_BACKWARD] || f->down[IB_LEFT]
			|| f->down[IB_RIGHT] || f->down[IB_JUMP]);
	const char* was = V.dgrade.fault;
	const char* fault = vehicle_smoke_dismount_grade_step(
		&V.dgrade, V.now_ms, detached, walk, V.dgrade_kind, body, have_veh, veh,
		(float)V.anchor[1] + 1.0F);
	if(fault && !was)
		fprintf(stderr, "[vehicle_smoke] r2 %s kind=%u: body (%.3f,%.3f,%.3f)-"
				"(%.3f,%.3f,%.3f) vehicle (%.3f,%.3f,%.3f)-(%.3f,%.3f,%.3f) "
				"floor %.3f t_ms=%u\n", fault, (unsigned)V.dgrade_kind,
				body[0], body[1], body[2], body[3], body[4], body[5], veh[0],
				veh[1], veh[2], veh[3], veh[4], veh[5],
				(double)V.anchor[1] + 1.0, (unsigned)V.now_ms);
}

static void vs_diag_probe_timeout(const struct vehicle_smoke_ctx* ctx) {
	vs_diag_probe_row(ctx, NULL, -1, -1);
}

/* r2 (Sol R120 P2): the guest_press row: probe identity and pacing from now,
 * every geometry field from the press frame's snapshot */
static void vs_diag_press_row(const struct vehicle_smoke_ctx* ctx) {
	const struct vs_probe* p = &V.probe;
	char* slot;
	if(!ctx->guest || !vs_diag_slot(&slot))
		return;
	struct vehicle_smoke_diag_probe d;
	memset(&d, 0, sizeof(d));
	d.kind = vsp_kind_name((enum vsp_kind)V.cfg.kind);
	d.probe_kind = vsp_kind_name((enum vsp_kind)p->kind);
	d.ms = V.now_ms;
	d.op = p->op;
	d.target = p->target;
	d.stage = p->st;
	d.reach_code = (int)p->reach.code;
	d.presses = p->presses;
	vehicle_smoke_diag_press_fill(&d, &V.press_snap);
	d.paced = vs_paced();
	d.line_pending = V.line_pending;
	d.pending_records = vsp_pending_records();
	d.skipped = V.diag_skipped;
	if(vehicle_smoke_diag_probe_line(&d, slot, vs_diag_cap()))
		V.diag_n++;
	else
		V.diag_skipped++;
}

static int vs_guest_position(const struct vehicle_smoke_ctx* ctx,
							 struct vehicle_smoke_actions* out, uint8_t kind);

static int vs_probe_step(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out) {
	struct vs_probe* p = &V.probe;
	if(!p->active)
		return 1;
	/* the guest stays a connected, neutral, driven device throughout */
	out->guest_frame_valid = true;
	out->drive_guest_body = true;
	vs_frame(&out->guest_frame);
	float eye[3], tgt[3];
	vs_eye(ctx->guest, eye);
	/* C52: aim at a hull point the real 3.0 m pick reaches unblocked from
	 * where the guest stands; the old centre point only when none exists
	 * (the st2 timeout then names why). */
	struct vehicle_smoke_reach_scene sc;
	bool have_sc = vs_gr_scene(ctx, p->kind, &sc);
	sc.prefer_centre = true; /* VEH-ROBOT-2 (3): the clear point nearest the
							  * centre, never a 5 cm corner of a moving pig */
	if(!have_sc) {
		memset(&p->reach, 0, sizeof(p->reach));
		p->reach.code = VEHICLE_SMOKE_REACH_NO_STAND;
		p->reach.entry = INFINITY;
	} else if(vehicle_smoke_guest_aim(&sc, eye, &p->reach)
			  == VEHICLE_SMOKE_REACH_OK) {
		out->guest_look = true;
		vs_aim(eye, p->reach.aim, &out->guest_yaw, &out->guest_pitch);
		memcpy(p->look_aim, p->reach.aim, sizeof(p->look_aim));
	}
	if(!out->guest_look && vs_target_point(1, p->kind, tgt)) {
		out->guest_look = true;
		vs_aim(eye, tgt, &out->guest_yaw, &out->guest_pitch);
		memcpy(p->look_aim, tgt, sizeof(p->look_aim));
	}
	if(V.now_ms - p->st_ms > VS_STAGE_MS) {
		vs_guest_diag(ctx, "probe_timeout", p->kind);
		vs_diag_probe_timeout(ctx);
		if(p->st == 2 && p->reach.code != VEHICLE_SMOKE_REACH_OK) {
			vs_gr_fail("guest_aim", p->kind, &p->reach);
			return -1;
		}
		char code[48];
		snprintf(code, sizeof(code), "probe_%s_%s_st%u",
				 vsp_kind_name((enum vsp_kind)p->kind),
				 k_act_name[p->action], p->st);
		vs_fail(code);
		return -1;
	}
	switch(p->st) {
		case 0: /* open BOTH owners' brackets before any delivery */
			if(!vs_paced())
				return 0;
			/* VEH-ROBOT-2 (2): the aim is re-checked from where P2 stands
			 * NOW, right before the bracket that freezes it opens (b48_cart1:
			 * the pig wandered out of reach between the stand and the
			 * bracket, then st2 waited 12 s). Not OK: walk to a new stand
			 * (vs_guest_position, its own VS_WALK_MS bound), bounded, then
			 * a named fail. The stage clock pauses while walking. */
			if(p->reapproaching) {
				int w = vs_guest_position(ctx, out, p->kind);
				if(w < 0)
					return -1;
				p->st_ms = V.now_ms;
				if(w == 1)
					p->reapproaching = false;
				return 0;
			}
			switch(vehicle_smoke_probe_open_gate((int)p->reach.code,
												 p->reapproaches)) {
				case VEHICLE_SMOKE_GATE_REAPPROACH:
					p->reapproaches++;
					p->reapproaching = true;
					V.gpos.sub = 0;
					p->st_ms = V.now_ms;
					return 0;
				case VEHICLE_SMOKE_GATE_FAIL:
					vs_guest_diag(ctx, "guest_reapproach", p->kind);
					vs_diag_probe_timeout(ctx);
					vs_gr_fail("guest_reapproach", p->kind, &p->reach);
					return -1;
				default:
					break;
			}
			{
				/* The host must be at rest first: a boat's client steering
				 * decays for a few frames after the last forward input, and a
				 * bracket opened then would record a changing host. */
				struct vsp_c hc;
				if(!vs_c(ctx, 0, &hc) || hc.steer[0] != 0.0F || hc.steer[1] != 0.0F) {
					p->rest_au = 0;
					return 0;
				}
				/* the server's rider steering follows the client's input
				 * stream: require >= 10 active server updates of rest
				 * (measured: op 4 bracket opened with server boat steer
				 * still -0.02 while the client already read 0) */
				if(!p->rest_au)
					p->rest_au = vsp_active_update() | 1u;
				if(vsp_active_update() - p->rest_au < 10u
				   || !vsp_server_host_at_rest(10u))
					return 0;
			}
			vsp_iso_target(p->target);
			vsp_set_op(p->op);
			/* The authority cannot see WHICH channel delivered a guest
			 * ENTITY_USE (frame press vs owned RPC); the operation names
			 * its action so the result carries the attempt's action. */
			vsp_set_op_action(p->op, p->action);
			vsp_client_counters_window_reset(true, false, 0);
			vsp_iso_bracket(p->op, true);
			vs_push_client_iso(VSP_STAGE_BEFORE, p->op, p->kind, ctx);
			vs_probe_stage(1);
			return 0;
		case 1:
			if(V.obs.iso_server_before != p->op)
				return 0;
			vs_probe_stage(2);
			return 0;
		case 2: { /* deliver */
			/* C52: the owned-RPC attempts too: the grader requires every
			 * attempt's camera_hit to name its target (operation()), as a
			 * player's would; under the 3.0 m pick that is no longer free. */
			if(!(ctx->guest->camera_hit.entity_hit
				 && ctx->guest->camera_hit.entity_id == p->target))
				return 0;
			/* r7: and the server must see it too (the aim above includes
			 * its eye -> origin line); the stage deadline bounds the wait */
			if(p->reach.code != VEHICLE_SMOKE_REACH_OK)
				return 0;
			if(p->channel == VSP_CH_GUEST_FRAME) {
				/* r11: P2's ACTION2 on an EMPTY cart is the client's own
				 * ride intent and carries its request (FV10 cart tape ops
				 * 9/10: attempt request_seq 0, ingress and authority 1/2,
				 * vehicle_action_correlation). On an occupied cart the
				 * client sends nothing (guest_cart_ui_noop): 0. */
				vs_push_attempt(p->action, VSP_CH_GUEST_FRAME, 1, p->kind,
								VSP_BTN_ACTION2, p->op, ctx,
								p->kind == VSP_CART && p->expect_mount
									? vs_next_ride_req(ctx->guest) : 0u,
								true);
				vs_probe_stage(3);
				return 0;
			}
			struct server_rpc call;
			memset(&call, 0, sizeof(call));
			uint32_t seq = 0;
			if(p->rpc == VSP_RPC_ENTITY_USE) {
				call.type = SRPC_ENTITY_USE;
				call.payload.entity_use.entity_id = p->target;
				call.payload.entity_use.desired_occupied = true;
			} else if(p->rpc == VSP_RPC_MINECART_RIDE_INTENT) {
				seq = ++V.probe_request_seq;
				call.type = SRPC_MINECART_RIDE_INTENT;
				call.payload.minecart_ride_intent.entity_id = p->target;
				/* r7: the GUEST's ride epoch, as its client sends it
				 * (client_interface.c: local_generation |
				 * SRPC_GUEST_RIDE_EPOCH_BIT). The host's input epoch was
				 * dropped as stale before the server ever looked at the
				 * cart (V6: op6 ride_refuse stale_epoch), so "someone
				 * else is riding" was never the reason tested. */
				call.payload.minecart_ride_intent.input_epoch
					= (uint32_t)ctx->guest->local_generation
					| SRPC_GUEST_RIDE_EPOCH_BIT;
				call.payload.minecart_ride_intent.request_seq = seq;
				call.payload.minecart_ride_intent.desired_occupied = true;
			} else {
				struct vsp_vc vc;
				(void)vs_vc(1, p->kind, &vc);
				call.type = SRPC_MINECART_CONTROL;
				call.payload.minecart_control.entity_id = p->target;
				call.payload.minecart_control.ride_epoch = vc.ride_epoch;
				call.payload.minecart_control.input_seq = 1;
				call.payload.minecart_control.positive_steps = 1;
				call.payload.minecart_control.negative_steps = 0;
			}
			vs_push_attempt(p->action, VSP_CH_OWNED_RPC, 1, p->kind,
							VSP_BTN_NONE, p->op, ctx, seq, true);
			/* The owned RPC's admission answer is itself an observation: a
			 * slot-1 refusal is recorded by server_interface's ingress site,
			 * an admitted ENTITY_USE by the authority's result. */
			(void)(V.hooks.rpc_guest && V.hooks.rpc_guest(V.hooks.user, &call));
			p->delivered_active = vsp_active_update();
			vs_probe_stage(4);
			return 0;
		}
		case 3: /* the guest-frame press: one frame */
			out->guest_frame.pressed[IB_ACTION2] = true;
			out->guest_frame.down[IB_ACTION2] = true;
			p->delivered_active = vsp_active_update();
			p->presses++;
			V.press_seq = V.frame_seq; /* main's action note for this frame */
			/* r2: what this press submits (main snapshots the rest) */
			memset(&V.press_snap, 0, sizeof(V.press_snap));
			memcpy(V.press_snap.aim, p->look_aim, sizeof(V.press_snap.aim));
			V.press_snap.look[0] = out->guest_yaw;
			V.press_snap.look[1] = out->guest_pitch;
			vs_probe_stage(4);
			return 0;
		case 8: /* VEH-ROBOT-2 (3): re-aimed, wait until the pick names the
				 * target again (one neutral frame first: a new edge), then
				 * press again under the SAME op */
			if(!(ctx->guest->camera_hit.entity_hit
				 && ctx->guest->camera_hit.entity_id == p->target)
			   || p->reach.code != VEHICLE_SMOKE_REACH_OK)
				return 0;
			vs_probe_stage(3);
			return 0;
		case 4: { /* settle: >= 10 active updates and the owner's answer */
			/* VEH-ROBOT-2 (3, PIG-ST4-DIAG b49_pig1): the guest-frame press
			 * is verified on the next frame from the pick the press frame
			 * used (this frame's script step runs before this frame's pick)
			 * and main's action-pass answer for it; one guest_press row each
			 * time (a pick on the target + accepted + no ingress is then a
			 * game fault on the tape, not a robot one). */
			if(p->channel == VSP_CH_GUEST_FRAME && p->presses
			   && V.press_seq && V.frame_seq == V.press_seq + 1u) {
				/* r2 (Sol R120): judged ONLY from the press frame's snapshot */
				const struct vehicle_smoke_press_snap* ps = &V.press_snap;
				int acc = ps->valid ? (int)ps->accepted : -1;
				vs_diag_press_row(ctx);
				switch(vehicle_smoke_press_check(ps->pick.entity_hit,
												 ps->pick.entity_id, p->target,
												 acc, p->presses)) {
					case VEHICLE_SMOKE_PRESS_AGAIN:
						vs_probe_stage(8);
						return 0;
					case VEHICLE_SMOKE_PRESS_OTHER_ENTITY:
						vs_fail("guest_press_pick_other");
						return -1;
					case VEHICLE_SMOKE_PRESS_DROPPED:
						vs_fail("guest_press_dropped");
						return -1;
					case VEHICLE_SMOKE_PRESS_EXHAUSTED:
						vs_fail("guest_press_missed");
						return -1;
					case VEHICLE_SMOKE_PRESS_UNREPORTED:
						vs_fail("guest_press_unreported");
						return -1;
					default:
						break;
				}
			}
			if(vsp_active_update() - p->delivered_active
			   < VEHICLE_SMOKE_PROBE_UPDATES)
				return 0;
			bool answered;
			if(p->channel == VSP_CH_GUEST_FRAME && p->kind == VSP_CART
			   && !p->expect_mount)
				answered = true; /* client_noop: nothing reaches the wire */
			else if(p->channel == VSP_CH_GUEST_FRAME || p->rpc == VSP_RPC_ENTITY_USE
					|| p->expect_mount)
				answered = V.obs.auth_op == p->op;
			else
				answered = V.obs.ingress_op == p->op;
			if(!answered)
				return 0;
			if(answered && V.obs.auth_op == p->op
			   && V.obs.auth_status == VSP_ST_APPLIED) {
				if(!p->expect_mount) {
					vs_fail("guest_probe_applied");
					return -1;
				}
				vs_probe_stage(6); /* the expected mount: now get off */
				return 0;
			}
			if(p->expect_mount) {
				vs_fail("guest_probe_mount_refused");
				return -1;
			}
			if(p->channel == VSP_CH_GUEST_FRAME && p->kind == VSP_CART
			   && !p->expect_mount) {
				struct vsp_c g;
				bool present = vs_c(ctx, 1, &g);
				if(present && (g.ride_pending || g.mount_count)) {
					vs_fail("guest_cart_ui_predicted");
					return -1;
				}
				vs_push_client_result(VSP_ACT_GUEST_UI, VSP_ST_CLIENT_NOOP,
									  p->kind, p->op, ctx, "guest_cart_ui_noop",
									  1, 0);
			}
			vsp_iso_bracket(p->op, false);
			vs_probe_stage(5);
			return 0;
		}
		case 5:
			if(V.obs.iso_server_after != p->op || !vs_paced())
				return 0;
			vs_push_client_iso(VSP_STAGE_AFTER, p->op, p->kind, ctx);
			{
				struct vsp_client_counters cc;
				vsp_client_counters(&cc);
				/* an expected guest mount IS an attach/follow/route of the
				 * guest; the collector grades it as one (isolation(...,
				 * guest_mount=True)) */
				/* r7: graded on THIS bracket's counts (reset when it opened,
				 * case 0). route_violation_sticky is run-long and is also
				 * set by every guest follow (vsp_client_follow), so since
				 * the 2026-11-12 ruling (P2's use of an empty vehicle is an
				 * EXPECTED mount) the first refusal probe after any expected
				 * P2 mount failed here with every count at 0 (FV6: op17 in
				 * the pig and boat runs). A guest follow or a misapplied
				 * route inside the bracket still fails it: both sources of
				 * the sticky flag are counted here. */
				bool bad = cc.guest_follow_count || cc.unexpected_attach_count
					|| cc.unexpected_route_count || V.obs.iso_server_attach;
				if(!p->expect_mount && (bad || cc.route_violation_sticky))
					fprintf(stderr, "[vehicle_smoke] r7 iso op=%u: follow=%u "
							"attach=%u route=%u server_attach=%u sticky=%d "
							"-> %s\n", (unsigned)p->op,
							(unsigned)cc.guest_follow_count,
							(unsigned)cc.unexpected_attach_count,
							(unsigned)cc.unexpected_route_count,
							(unsigned)V.obs.iso_server_attach,
							(int)cc.route_violation_sticky,
							bad ? "violation" : "sticky only (earlier expected "
												"P2 mount), not a violation");
				if(!p->expect_mount && bad) {
					vs_fail("guest_isolation_violation");
					return -1;
				}
			}
			p->active = false;
			return 1;
		case 6: { /* the expected mount: P2 gets off with its own ACTION2 on the
				   * ridden vehicle (Beta mountEntity toggles), aimed like the
				   * host's dismount: the near hull, straight down on a pig */
			float box[6];
			if(vsp_client_entity_box(1, p->target, box)) {
				float aim[3];
				vehicle_smoke_hull_aim(box, eye, aim);
				out->guest_look = true;
				vs_aim(eye, aim, &out->guest_yaw, &out->guest_pitch);
				if(p->kind == VSP_PIG)
					out->guest_pitch = 3.0F;
			}
			if(!vs_paced() || !(ctx->guest->camera_hit.entity_hit
								&& ctx->guest->camera_hit.entity_id == p->target))
				return 0;
			/* r3 (lead): the get-off is its OWN operation -- attempt, the
			 * authority's guest_dismount result -- inside the mount's
			 * bracket, never a second result under the mount op */
			uint8_t btn = vs_dismount_button(p->kind);
			p->dis_op = vs_new_op();
			vsp_set_op(p->dis_op);
			vsp_set_op_action(p->dis_op, VSP_ACT_GUEST_DISMOUNT);
			vs_push_attempt(VSP_ACT_GUEST_DISMOUNT, VSP_CH_GUEST_FRAME, 1,
							p->kind, btn, p->dis_op, ctx,
							p->kind == VSP_CART ? vs_next_ride_req(ctx->guest)
												: 0u,
							false);
			enum input_button ib = vs_ib(btn);
			out->guest_frame.pressed[ib] = true;
			out->guest_frame.down[ib] = true;
			p->delivered_active = vsp_active_update();
			vs_dtrack_start(p); /* B22 #3: pig runs only */
			vs_probe_stage(7);
			return 0;
		}
		case 7: { /* the get-off answered, P2 detached, settled; then the
				   * mount op is current again and the bracket closes */
			struct vsp_c g;
			bool detached = vs_c(ctx, 1, &g) && vs_client_detached(&g);
			if(V.obs.auth_op != p->dis_op)
				return 0;
			if(V.obs.auth_status != VSP_ST_APPLIED) {
				vs_fail("guest_dismount_refused");
				return -1;
			}
			if(!p->release_seen) { /* r2: the confirmed release */
				p->release_seen = true;
				vs_dismount_released(p);
			}
			if(!detached || vsp_active_update() - p->delivered_active
								< VEHICLE_SMOKE_PROBE_UPDATES)
				return 0;
			vsp_set_op(p->op);
			vsp_iso_bracket(p->op, false);
			vs_probe_stage(5);
			return 0;
		}
		default:
			vs_fail("probe_bad_stage");
			return -1;
	}
}

/* ---- the ride window sub-machine ----------------------------------------- */

static void vs_ride_start(uint8_t kind) {
	memset(&V.ride, 0, sizeof(V.ride));
	V.ride.active = true;
	V.ride.kind = kind;
	V.ride.target = V.targets[kind].id;
	V.ride.window = ++V.window;
	V.ride.st_ms = V.now_ms;
	/* Motion is a RIDE requirement only for the run's own kind (the pig
	 * cannot be steered: a switch window onto it only proves the follow). */
	V.ride.need_motion = kind == V.cfg.kind;
}

static int vs_ride_step(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	struct vs_ride* w = &V.ride;
	if(!w->active)
		return 1;
	out->host_buttons_armed = true;
	out->host_look = true;
	/* boat: steer toward the farther basin wall (O25); cart: face along the rails
	 * toward the farther stop (O09 below) so the throttle resolves forward; pig: no
	 * steering exists (EntityPig) -- the look only frames the ride. */
	out->host_yaw = w->kind == VSP_BOAT ? w->boat_yaw : 0.0F;
#if !VSP_CART_OPEN_END
	/* O09 (CONTRACT-v1.3): the cart track runs between two stops (r10:
	 * north-south); face the farther stop, fixed at window start (a stopped cart's throttle
	 * follows the rider's facing, entity_minecart_resolve_throttle). */
	if(w->kind == VSP_CART)
		out->host_yaw = w->cart_yaw;
#endif
	out->host_pitch = 1.9F;
	if(V.now_ms - w->st_ms > vehicle_smoke_ride_timeout_ms(V.cfg.kind, w->kind)) {
		/* VEH-GAPS (3): the code also carries the window's largest vehicle
		 * displacement in metres, as the host's client saw it (b54_pig1
		 * ride_pig_st1 left no value on the tape: a pig that did not walk
		 * 0.25 m, or a count that did not fill) */
		char code[48];
		snprintf(code, sizeof(code), "ride_%s_st%u_d%.2f",
				 vsp_kind_name((enum vsp_kind)w->kind), w->st, (double)w->disp);
		vs_fail(code);
		return -1;
	}
	struct vsp_vc vc;
	(void)vs_vc(0, w->kind, &vc);
	switch(w->st) {
		case 0:
			if(!vs_paced())
				return 0;
			memcpy(w->start, vc.pos, sizeof(w->start));
			/* O09: +X (yaw +pi/2) from the west half, else -X. */
			w->boat_yaw = vehicle_smoke_boat_yaw(vc.pos[0], V.anchor[0]);
#if VSP_CART_OPEN_END
			w->cart_yaw = vc.pos[0] < (float)V.anchor[0] ? 1.5707964F
														  : -1.5707964F;
#else
			/* r10: the track runs north-south, z az+0.49..az+1.51: face the
			 * farther stop (+Z = yaw 0, -Z = pi; vs_aim's atan2f(dx, dz)) */
			w->cart_yaw = vc.pos[2] < (float)V.anchor[2] + 1.0F ? 0.0F
																 : 3.1415927F;
#endif
			/* O06: the fixture track is two rail cells (az+2, az+3) ending in
			 * a SOLID stop at az+4 that -- with Beta's moveEntity collision --
			 * really stops the cart at its face (az+3.51). B22: a cart window
			 * rides toward the farther stop (cart_yaw above), so it rides -Z
			 * from the +Z stop (r10: the first cart sits at az+1.5) and its
			 * FORWARD steps count negative; either way it brakes to rest
			 * after 0.3 m, so the first ride leaves room for the second
			 * (ridden displacement is 0.75 x speed). */
			vehicle_smoke_cart_reg_open(&w->cart, vc.positive_steps,
										vc.negative_steps);
			vsp_client_counters_window_reset(false, true, w->target);
			vsp_ride_window(w->window, w->target, true);
			w->st = 1;
			return 0;
		case 1: {
			float dx = vc.pos[0] - w->start[0], dz = vc.pos[2] - w->start[2];
			float d = sqrtf(dx * dx + dz * dz);
			if(d > w->disp)
				w->disp = d;
			struct vsp_client_counters cc;
			vsp_client_counters(&cc);
			if(w->kind == VSP_BOAT)
				out->host_buttons[IB_FORWARD] = true;
			else if(w->kind == VSP_CART) {
				/* O06: accelerate until the ride has proven its motion
				 * (>= 0.3 m, RIDE needs 0.25), then brake to rest so the cart
				 * never runs off the open -Z rail end. The rider throttle
				 * follows the CURRENT motion while moving
				 * (entity_minecart_resolve_throttle): FORWARD accelerates,
				 * BACKWARD brakes; a cart at rest takes the facing. */
				/* Brake with exactly as many 0.01 steps as were authored
				 * forward (counted on the client's own cumulative step
				 * counters, so a tick-less frame can neither skip nor double
				 * a step), on the counter OPPOSITE the forward one (B22).
				 * Ridden friction during the ride leaves at most a
				 * tiny reverse residual: the cart rests on the rail instead of
				 * oscillating (a time-held brake reversed it, measured: 55/55
				 * steps, cart coasted off the -Z rail end to z 1.79). */
				int thr = vehicle_smoke_cart_reg_step(
					&w->cart, vc.positive_steps, vc.negative_steps,
					cc.ride_disp_max);
				if(thr > 0)
					out->host_buttons[IB_FORWARD] = true;
				else if(thr < 0)
					out->host_buttons[IB_BACKWARD] = true;
			}
			if(cc.ride_eligible < VEHICLE_SMOKE_RIDE_UPDATES + 10u
			   || cc.host_follow_count < VEHICLE_SMOKE_RIDE_UPDATES + 10u
			   || (w->need_motion
				   && cc.ride_disp_max < VEHICLE_SMOKE_RIDE_DISPLACEMENT))
				return 0;
			vsp_ride_window(w->window, w->target, false);
			w->st = 2;
			return 0;
		}
		case 2: {
			if(V.obs.ride_window != w->window || !vs_paced())
				return 0;
			if(V.obs.ride_eligible < VEHICLE_SMOKE_RIDE_UPDATES
			   || V.obs.ride_missing || V.obs.ride_dup
			   || (w->need_motion
				   && V.obs.ride_disp < VEHICLE_SMOKE_RIDE_DISPLACEMENT)) {
				vs_fail("ride_server_window_short");
				return -1;
			}
			struct vsp_client_counters cc;
			vsp_client_counters(&cc);
			struct vsp_record r;
			vs_rec(&r, VSP_EV_RIDE_SAMPLE, VSP_PRODUCTION, vsp_op_now());
			struct vsp_p_ride_sample* p = &r.u.ride;
			p->stage = VSP_STAGE_CLIENT;
			(void)vs_c(ctx, 0, &p->u.client.host);
			p->u.client.vehicle = vc;
			p->target = vc.target;
			p->window_id = w->window;
			/* CONTRACT-v1.1 Q3: eligible/tick/missing/duplicate come from
			 * the real client dispatch tap (main.c around
			 * entities_client_tick), accumulated per pass over the whole
			 * window; follow/seat stay the separate follow observation. */
			p->samples = cc.ride_eligible;
			p->eligible_updates = cc.ride_eligible;
			p->tick_calls = cc.ride_tick_calls;
			p->missing_calls = cc.ride_missing;
			p->duplicate_calls = cc.ride_duplicate;
			p->follow_count = cc.host_follow_count;
			p->displacement_m = cc.ride_disp_max;
			p->seat_error_max_m = cc.host_seat_error_max;
			/* Only a cart ride has a ride request; a boat/pig window may
			 * coexist with a historical (inactive) cart request. */
			p->request_seq = w->kind == VSP_CART
				? p->u.client.host.ride_request_seq : 0u;
			(void)vs_push(&r);
			w->active = false;
			return 1;
		}
		default:
			return -1;
	}
}

/* ---- phases --------------------------------------------------------------- */

static void vs_step(unsigned next) {
	/* r11: per-step timing of the long phase (stderr only, no row): which
	 * P1 step eats the budget (FV10 pig: phase_timeout_step10 @61585 ms) */
	if(V.phase == VSP_P1)
		fprintf(stderr, "[vehicle_smoke] p1 step %u took %u ms (phase at %u ms)\n",
				V.step, (unsigned)(V.now_ms - V.step_start_ms),
				(unsigned)(V.now_ms - V.phase_start_ms));
	V.step = next;
	V.step_start_ms = V.now_ms;
	V.flag_a = V.flag_b = false;
}

static uint32_t vs_phase_budget(enum vsp_phase ph) {
	switch(ph) {
		case VSP_P0: return VEHICLE_SMOKE_P0_MS;
		case VSP_P1: return vehicle_smoke_p1_timeout_ms(V.cfg.kind);
		case VSP_P2: return VEHICLE_SMOKE_P2_MS;
		case VSP_P3: return VEHICLE_SMOKE_P3_MS;
		case VSP_P4: return VEHICLE_SMOKE_P4_MS;
		case VSP_P5: return VEHICLE_SMOKE_P5_MS;
		default: return VEHICLE_SMOKE_TOTAL_MS;
	}
}

/* phase_end only after the old phase's observations are drained and the
 * server has run two full updates since the request (no in-flight update can
 * stamp an old-phase record after the next begin). */
static bool vs_end_phase(enum vsp_phase next) {
	if(V.hop.active || V.probe.active || V.ride.active || !vs_drained())
		return false;
	if(!V.closing) {
		V.closing = true;
		V.close_mark = vsp_server_update();
		return false;
	}
	if(vsp_server_update() < V.close_mark + 2u)
		return false;
	vs_push_phase(VSP_EV_PHASE_END, V.phase);
	V.closing = false;
	V.phase = next;
	vsp_set_phase(next);
	V.phase_start_ms = V.now_ms;
	vs_step(0);
	if(next <= VSP_P5)
		vs_push_phase(VSP_EV_PHASE_BEGIN, next);
	return true;
}

/* The directed switch sequence per run kind (CONTRACT-v1 coverage table). */
static const uint8_t k_switch_seq[VSP_KIND_COUNT][4] = {
	[VSP_BOAT] = {VSP_BOAT, VSP_PIG, VSP_CART, VSP_BOAT},
	[VSP_PIG] = {VSP_PIG, VSP_BOAT, VSP_CART, VSP_PIG},
	[VSP_CART] = {VSP_CART, VSP_BOAT, VSP_PIG, VSP_CART},
};

static uint8_t vs_mount_button(uint8_t kind) {
	(void)kind;
	return VSP_BTN_ACTION2;
}

static uint8_t vs_dismount_button(uint8_t kind) {
	return kind == VSP_CART ? VSP_BTN_JUMP : VSP_BTN_ACTION2;
}

/* The P2 probe list for one target in one state. */
struct vs_probe_spec {
	uint8_t channel, rpc;
};
static unsigned vs_probe_specs(uint8_t kind, struct vs_probe_spec out[4]) {
	unsigned n = 0;
	out[n++] = (struct vs_probe_spec) {VSP_CH_GUEST_FRAME, VSP_RPC_ENTITY_USE};
	out[n++] = (struct vs_probe_spec) {VSP_CH_OWNED_RPC, VSP_RPC_ENTITY_USE};
	if(kind == VSP_CART) {
		out[n++] = (struct vs_probe_spec) {VSP_CH_OWNED_RPC,
										   VSP_RPC_MINECART_RIDE_INTENT};
		out[n++] = (struct vs_probe_spec) {VSP_CH_OWNED_RPC,
										   VSP_RPC_MINECART_CONTROL};
	}
	return n;
}

/* Walk the guest to `goal` (x, z) with scripted owned frames: 1 arrived,
 * 0 walking, -1 failed with `fail_code` after VS_WALK_MS from `start_ms`. */
static int vs_guest_walk_to(const struct vehicle_smoke_ctx* ctx,
							struct vehicle_smoke_actions* out,
							const float goal[2], uint32_t start_ms,
							const char* fail_code, bool creep) {
	out->guest_frame_valid = true;
	out->drive_guest_body = true;
	vs_frame(&out->guest_frame);
	float dx = goal[0] - ctx->guest->camera.x;
	float dz = goal[1] - ctx->guest->camera.z;
	float d = sqrtf(dx * dx + dz * dz);
	out->guest_look = true;
	out->guest_yaw = atan2f(dx, dz);
	out->guest_pitch = 1.5707964F;
	if(d < 0.25F)
		return 1;
	if(V.now_ms - start_ms > VS_WALK_MS) {
		vs_fail(fail_code);
		return -1;
	}
	out->guest_frame.down[IB_FORWARD] = true;
	/* VEH-GAPS (3) r2: `creep` false = hold FORWARD all the way in (only
	 * vs_guest_home asks for it, see vehicle_smoke_home_leg_creep) */
	if(vehicle_smoke_walk_creep(d, creep, V.now_ms))
		out->guest_frame.down[IB_FORWARD] = false; /* creep the last stretch */
	return 0;
}

/* C52: before each guest probe (outside its isolation bracket, which grades
 * the guest pose as still), stand where a player 2 could reach and aim at the
 * target: stay when the aim from here is clear, else walk to the planned
 * stand, settle, and re-check from where the body really stopped. 1 ready,
 * 0 working, -1 failed with the run's own guest_stand_* code. */
static int vs_guest_position(const struct vehicle_smoke_ctx* ctx,
							 struct vehicle_smoke_actions* out, uint8_t kind) {
	struct vs_gpos* g = &V.gpos;
	out->guest_frame_valid = true;
	out->drive_guest_body = true;
	vs_frame(&out->guest_frame);
	if(!ctx->guest || !ctx->guest->local_player)
		return 0;
	if(!g->sub) {
		memset(g, 0, sizeof(*g));
		g->sub = 1;
		g->start_ms = V.now_ms;
		g->why.code = VEHICLE_SMOKE_REACH_NO_STAND;
		g->why.entry = INFINITY;
	}
	float eye[3];
	vs_eye(ctx->guest, eye);
	struct vehicle_smoke_reach_scene sc;
	struct vehicle_smoke_reach r;
	switch(g->sub) {
		case 1: /* plan (a failed plan is retried every 250 ms: the pig
				 * wanders, the host settles) */
			if(g->plan_ms && V.now_ms - g->plan_ms < 250u)
				break;
			g->plan_ms = V.now_ms | 1u;
			if(!vs_gr_scene(ctx, kind, &sc))
				break;
			/* VEH-GAPS (2): a pig probe starts from the fixture's pig stand,
			 * south of the pen, where the pig is in reach wherever it walks
			 * (see the header). b51_cart1 / b48_cart1: the stand nearest P2
			 * reached the ridden pig only in part of the pen, and the pig
			 * then walked to the west corner inside the open bracket
			 * (guest_aim_pig_far_2.70 / _2.79). With no way there, or after
			 * its aim was not OK (case 4): the old nearest-stand search. */
			if(kind == VSP_PIG && !g->replans) {
				/* from P2's home, which is the anchor + VSP_HOME1_* */
				const float ps[2]
					= {V.guest_home[0]
						   + (VEHICLE_SMOKE_PIG_STAND_DX - VSP_HOME1_DX),
					   V.guest_home[1]
						   + (VEHICLE_SMOKE_PIG_STAND_DZ - VSP_HOME1_DZ)};
				if(vehicle_smoke_guest_route(&sc, eye, ps, &g->plan)
				   != VEHICLE_SMOKE_REACH_OK || !g->plan.n_route) {
					g->replans = 1;
					g->plan_ms = 0;
					break;
				}
			} else if(vehicle_smoke_guest_stand(&sc, eye, &g->plan)
					  != VEHICLE_SMOKE_REACH_OK) {
				g->why = g->plan;
				break;
			}
			if(!g->plan.n_route) {
				g->sub = 0; /* the aim from here is clear */
				return 1;
			}
			g->leg = 0;
			g->walk_ms = V.now_ms;
			g->sub = 2;
			return 0;
		case 2: { /* walk the legs */
			int w = vs_guest_walk_to(ctx, out, g->plan.route[g->leg],
									 g->walk_ms, "guest_stand_walk_timeout",
									 true);
			if(w < 0)
				return -1;
			if(w == 1 && ++g->leg >= g->plan.n_route) {
				g->sub = 3;
				g->still = V.now_ms;
				memcpy(g->last, ctx->guest->local_player->pos, sizeof(g->last));
			}
			return 0;
		}
		case 3: { /* settle: no body motion for 500 ms (10 ticks: the body
				   * moves per tick, not per frame -- measured: a 10-frame
				   * settle opened the bracket with the guest still sliding,
				   * pose delta 0.41 m, vs_pc_cart_20261112_115617 op 4) */
			const float* p = ctx->guest->local_player->pos;
			if(vs_dist(p, g->last) >= 0.002F) {
				g->still = V.now_ms;
				memcpy(g->last, p, sizeof(g->last));
			}
			if(V.now_ms - g->still >= 500u)
				g->sub = 4;
			return 0;
		}
		case 4: /* re-check from where the body stopped */
			if(!vs_gr_scene(ctx, kind, &sc))
				break;
			if(vehicle_smoke_guest_aim(&sc, eye, &r) == VEHICLE_SMOKE_REACH_OK) {
				g->sub = 0;
				return 1;
			}
			g->why = r;
			/* r5: an unridden pig keeps wandering its pen (measured:
			 * vs_pc_pig_20261112_161008, P2 settled at a stand, the pig then
			 * walked to the far corner, 2.72 m; three re-plans were spent and
			 * the robot stood still for the rest of the 20 s). A player
			 * follows it: re-plan until the VS_WALK_MS deadline below. */
			g->replans++;
			g->plan_ms = 0;
			g->sub = 1;
			break;
		default:
			g->sub = 1;
			break;
	}
	if(V.now_ms - g->start_ms > VS_WALK_MS) {
		vs_guest_diag(ctx, "guest_stand", kind);
		vs_gr_fail("guest_stand", kind, &g->why);
		return -1;
	}
	return 0;
}

/* C52: back to the p0 fixture spot after a probe series, so the host hops
 * that follow aim along the lines the fixture was laid out for. 1 home, 0
 * walking, -1 failed (guest_home_no_route / guest_home_walk_timeout). */
/* PIG-REALBODY: the scene for P2's route HOME: the host's body is no obstacle
 * on the way (a stand still keeps its berth from it, and every aim still
 * treats it as a box in the way). A player's client body is not held or
 * pushed by another player's [entity_local_player.c: its push loop takes
 * ENTITY_MONSTER copies only; Beta players have no collision box for each
 * other]. With the host planned as a wall, a host on foot at the pen's east
 * end left P2 only the west door; with the pig standing in that door's
 * column P2 was pinned in the west corner by the pig's push until
 * guest_home_stuck (tests/test_vehicle_pig_realbody.c, real bodies: #39
 * stuck there, home once the host is passable). */
static bool vs_gr_scene_home(const struct vehicle_smoke_ctx* ctx, uint8_t kind,
							 struct vehicle_smoke_reach_scene* sc) {
	if(!vs_gr_scene(ctx, kind, sc))
		return false;
	sc->soft |= s_gr_host_bit;
	return true;
}

static int vs_guest_home(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out, uint8_t kind) {
	struct vs_gpos* g = &V.gpos;
	out->guest_frame_valid = true;
	out->drive_guest_body = true;
	vs_frame(&out->guest_frame);
	if(!ctx->guest || !ctx->guest->local_player)
		return 0;
	if(g->sub != 9) {
		float dx = V.guest_home[0] - ctx->guest->camera.x;
		float dz = V.guest_home[1] - ctx->guest->camera.z;
		if(dx * dx + dz * dz < 0.25F * 0.25F) {
			g->sub = 0;
			return 1; /* never left */
		}
		/* r5: no route right now is retried every 250 ms until the walk
		 * deadline, like the stand plan (measured:
		 * vs_pc_pig_20261112_164855, P2 off the pig in the pen, the
		 * wandering pig then stood in front of the door, the only way out;
		 * a player waits for it to move on). */
		if(g->sub != 8) {
			memset(g, 0, sizeof(*g));
			g->sub = 8;
			g->start_ms = V.now_ms;
		} else if(V.now_ms - g->plan_ms < 250u) {
			return 0;
		}
		g->plan_ms = V.now_ms | 1u;
		float eye[3];
		vs_eye(ctx->guest, eye);
		struct vehicle_smoke_reach_scene sc;
		if(!vs_gr_scene_home(ctx, kind, &sc)
		   || vehicle_smoke_guest_route(&sc, eye, V.guest_home, &g->plan)
			   != VEHICLE_SMOKE_REACH_OK
		   || !g->plan.n_route) {
			if(V.now_ms - g->start_ms <= VS_WALK_MS)
				return 0;
			vs_guest_diag(ctx, "guest_home_no_route", kind);
			vs_fail("guest_home_no_route");
			return -1;
		}
		g->sub = 9;
		g->leg = 0;
		g->walk_ms = V.now_ms;
		vehicle_smoke_stuck_open(&g->stuck, ctx->guest->local_player->pos,
								 V.now_ms);
	}
	/* VEH-GAPS (3) r2: b57_pig1 (guest_dismount_track index 2). P2's first
	 * leg home ended at (-0.4, 2.5) in the pen; inside 0.6 m of it the walk's
	 * half-time creep lost against an entity push from the east
	 * [Entity.java:668-691 applyEntityCollision, 0.05 a tick]: P2 swung
	 * between x -1.12 (full push, advancing) and -0.95 (creep, pushed back)
	 * until guest_home_stuck. Only THAT case walks in at full push: a leg of
	 * the home walk that is not its last and ends beside or on the pig, in
	 * the pig's own row. Every other leg of every walk creeps as before. */
	float pb[6];
	const bool pig = V.targets[VSP_PIG].id
		&& vsp_client_entity_box(1, V.targets[VSP_PIG].id, pb);
	int w = vs_guest_walk_to(ctx, out, g->plan.route[g->leg], g->walk_ms,
							 "guest_home_walk_timeout",
							 vehicle_smoke_home_leg_creep(
								 g->leg + 1u >= g->plan.n_route,
								 g->plan.route[g->leg], pig ? pb : NULL));
	if(w == 1 && ++g->leg >= g->plan.n_route) {
		g->sub = 0;
		return 1;
	}
	if(w != 0)
		return w < 0 ? -1 : 0;
	/* B22 #2: no progress -> jump once, re-plan once, then fail BY NAME
	 * (measured: b45_pig1, P2 in the 1-deep boat basin, a 1.0 m rim over the
	 * 0.5 step, pushed FORWARD for the full 20 s, guest_home_walk_timeout).
	 * The walk deadline is unchanged; the stuck exit only ends it sooner. */
	switch(vehicle_smoke_stuck_step(&g->stuck, ctx->guest->local_player->pos,
									V.now_ms)) {
		case VEHICLE_SMOKE_STUCK_JUMP:
			out->guest_frame.down[IB_FORWARD] = true;
			out->guest_frame.down[IB_JUMP] = true;
			break;
		case VEHICLE_SMOKE_STUCK_REPLAN: {
			float eye[3];
			vs_eye(ctx->guest, eye);
			struct vehicle_smoke_reach_scene sc;
			struct vehicle_smoke_reach r;
			g->replans++;
			g->replan_ok = vs_gr_scene_home(ctx, kind, &sc)
				&& vehicle_smoke_guest_route(&sc, eye, V.guest_home, &r)
					   == VEHICLE_SMOKE_REACH_OK
				&& r.n_route;
			if(g->replan_ok) {
				g->plan = r;
				g->leg = 0;
			}
			break;
		}
		case VEHICLE_SMOKE_STUCK_FAIL:
			vs_guest_diag(ctx, "guest_home_stuck", kind);
			vs_fail("guest_home_stuck");
			return -1;
		default:
			break;
	}
	return 0;
}

/* Run all probes for `kind` in the current occupancy state; true when done.
 * C52: each probe starts with the guest positioned (vs_guest_position); after
 * the last one the guest walks back to its fixture spot. */
static bool vs_probes(const struct vehicle_smoke_ctx* ctx,
					  struct vehicle_smoke_actions* out, uint8_t kind,
					  bool occupied) {
	struct vs_probe_spec specs[4];
	unsigned n = vs_probe_specs(kind, specs);
	if(V.probe.active) {
		int r = vs_probe_step(ctx, out);
		if(r <= 0)
			return false;
		V.seq_index++;
	}
	if(V.seq_index >= n) {
		if(vs_guest_home(ctx, out, kind) != 1)
			return false;
		V.seq_index = 0;
		return true;
	}
	if(vs_guest_position(ctx, out, kind) != 1)
		return false;
	vs_probe_start(kind, specs[V.seq_index].channel, specs[V.seq_index].rpc,
				   occupied);
	(void)vs_probe_step(ctx, out);
	return false;
}

/* Walk the guest to its standing cell (scripted owned frames). */
static int vs_guest_walk(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out) {
	return vs_guest_walk_to(ctx, out, V.guest_goal, V.step_start_ms,
							"guest_walk_timeout", true);
}

static bool vs_guest_ready(const struct vehicle_smoke_ctx* ctx) {
	return ctx->guest && ctx->guest->local_gameplay_ready
		&& ctx->guest->local_player;
}

static void vs_phase_p0(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	switch(V.step) {
		case 0: /* create the fresh disposable world, once */
			if(!V.flag_a) {
				const char* conflict = V.hooks.autoload_conflict
					? V.hooks.autoload_conflict(V.hooks.user) : NULL;
				if(conflict) {
					vs_fail("autoload_latch_consumed");
					return;
				}
				if(!V.hooks.create_world
				   || !V.hooks.create_world(V.hooks.user,
											VEHICLE_SMOKE_RIG_WORLD)) {
					vs_fail("rig_world_create_refused");
					return;
				}
				V.flag_a = true;
			}
			if(ctx->world_loaded && !ctx->world_switch_pending && ctx->host->local_player
			   && client_session_host_gameplay_active(ctx->host)
			   && vs_guest_ready(ctx))
				vs_step(1);
			return;
		case 1: { /* place the guest beside the host (not in its body box) */
			int ax = (int)floorf(ctx->host->camera.x);
			int az = (int)floorf(ctx->host->camera.z);
			/* r10: east of the host and the track, clear of the host's
			 * lines to the three vehicles (all west / south-west of it) */
			V.guest_goal[0] = (float)ax + VSP_HOME1_DX;
			V.guest_goal[1] = (float)az + VSP_HOME1_DZ;
			memcpy(V.guest_home, V.guest_goal, sizeof(V.guest_home));
			vs_step(2);
			return;
		}
		case 2: {
			int r = vs_guest_walk(ctx, out);
			if(r == 1)
				vs_step(3);
			return;
		}
		case 3: /* the server fixture: blocks, real spawns, inventories */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!vs_paced())
				return;
			V.fixture_op = vs_new_op();
			vsp_set_op(V.fixture_op);
			vsp_cmd_fixture(V.fixture_op);
			vs_step(4);
			return;
		case 4:
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(vsp_fixture_failure()) {
				vs_fail(vsp_fixture_failure());
				return;
			}
			if(!vsp_fixture_targets(V.targets, V.anchor))
				return;
			V.have_targets = true;
			vs_step(5);
			return;
		case 5: { /* every target visible to BOTH clients */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			struct vsp_vc a, b;
			for(unsigned k = 0; k < 3; k++)
				if(!vs_vc(0, (uint8_t)k, &a) || !a.alive || !vs_vc(1, (uint8_t)k, &b)
				   || !b.alive)
					return;
			vs_hop_start(VSP_ACT_SADDLE, VSP_PIG, VSP_BTN_ACTION1,
						 VS_EXPECT_SADDLED);
			/* The saddle-by-hit is fixture preparation: it runs under the
			 * fixture's own operation, which rig_ready closes. A separate
			 * operation would appear before the fixture op's first record
			 * and break first-appearance operation order. */
			V.hop.op = V.fixture_op;
			vs_step(6);
			return;
		}
		case 6: /* the REAL saddle-by-hit */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(vs_hop_step(ctx, out) == 1)
				vs_step(7);
			return;
		case 7: /* rig_ready (server, after the observed saddle) */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!V.obs.rig_ready)
				return;
			if(!V.obs.rig_ok) {
				vs_fail("rig_not_ready");
				return;
			}
			V.base_inv_hash[0] = vsp_client_inventory_hash(ctx->host,
														   &V.base_inv_used[0]);
			V.base_inv_hash[1] = vsp_client_inventory_hash(ctx->guest,
														   &V.base_inv_used[1]);
			if(!V.base_inv_used[0] || !V.base_inv_used[1]
			   || V.base_inv_hash[0] == V.base_inv_hash[1]) {
				vs_fail("baseline_inventories_invalid");
				return;
			}
			vs_step(8);
			return;
		case 8:
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			(void)vs_end_phase(VSP_P1);
			return;
		default:
			vs_fail("p0_step");
			return;
	}
}

/* p1 sub-steps (V.step):
 *   0 mount K          1 ride K           2 probes K occupied
 *   3 dismount K       4 probes K empty   5 probes S1 empty
 *   6 probes S2 empty  7 remount K        8 switch K->S1
 *   9 probes S1 occ.  10 switch S1->S2   11 probes S2 occ.
 *  12 switch S2->K    13 end
 * where [K,S1,S2,K] is the run kind's directed switch sequence. */
/* r10: the host walks off the cart it has just left. Beta's get-off leaves
 * it on the cart's own spot [Entity.java mountEntity: setLocationAndAngles(
 * posX, boundingBox.minY + height, posZ)], and on the north-south track a
 * cart at its stop is not pushed away from under it (measured: FV10
 * vs_pc_cart_20261113_042810, host eye (0.50, 5.62, 0.49) on the cart at
 * z 0.49; P2 then rode the cart with its eye inside the host's box, its
 * pick named the host and it could not get off: probe_cart_guest_ui_st6).
 * A player steps aside: plain FORWARD along the track toward its other end
 * until the body is clear of the cart, at most 3 s. true = still walking. */
static uint32_t s_host_off_ms;
/* VEH-ROBOT-2 (1): the same for the BOAT (b49_boat1, and b45/b46/b45v st6):
 * the host's get-off leaves it standing on the boat top (host_pos y 6.10
 * over the box top 4.48); P2 then rides the boat with its eye at the host
 * box's edge and its pick names the host (vehicle_diag probe_timeout: pick
 * what=host). The host walks north off the boat onto the basin rim, at most
 * VEHICLE_SMOKE_HOST_OFF_MS; still on it then = host_off_boat_timeout (the
 * cart keeps its r10 "proceed" at 3 s). */
static bool vs_host_off(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out, uint8_t kind) {
	float box[6], yaw = 0.0F;
	if(!ctx->host->local_player || !V.targets[kind].id
	   || !vsp_client_entity_box(0, V.targets[kind].id, box))
		return false;
	if(!vehicle_smoke_host_step_off(kind, ctx->host->camera.x,
									ctx->host->camera.z, box, V.anchor[2], &yaw))
		return false;
	if(V.now_ms - s_host_off_ms > VEHICLE_SMOKE_HOST_OFF_MS) {
		if(kind == VSP_BOAT)
			vs_fail("host_off_boat_timeout");
		return false;
	}
	out->host_buttons_armed = true;
	out->host_look = true;
	out->host_yaw = yaw;
	out->host_pitch = 1.5707964F;
	out->host_buttons[IB_FORWARD] = true;
	return true;
}

static void vs_phase_p1(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	const uint8_t* q = k_switch_seq[V.cfg.kind];
	uint8_t K = q[0], S1 = q[1], S2 = q[2];
	out->guest_frame_valid = true;
	vs_frame(&out->guest_frame);
	switch(V.step) {
		case 0:
			/* VEH-GAPS (1): a boat run's first mount waits until the boat
			 * floats. The fixture spawns it 0.185 m under its float line
			 * (server_local.c: pos y Y+1.0, box bottom Y+0.7); it pops up,
			 * and for its first updates its box bottom is above the basin
			 * rim top (Y+1.0). Mounted and steered then, it rode west over
			 * the rim and sat on it: b48_boat1/2, b50_boat1, b51_boat1 all
			 * ended window 1 at x ax-1.79, y Y+1.30 (on the ground). Every
			 * boat first steered later pinned on the rim face at ax-1.25.
			 * Beta boats have no step [Entity.java:93], so a floating boat
			 * stays in the basin. */
			if(K == VSP_BOAT
			   && V.now_ms - V.phase_start_ms < VEHICLE_SMOKE_BOAT_SETTLE_MS)
				return;
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_MOUNT, K, vs_mount_button(K),
							 VS_EXPECT_MOUNTED);
				V.flag_a = true;
			}
			if(vs_hop_step(ctx, out) == 1)
				vs_step(1);
			return;
		case 1:
			if(!V.flag_a) {
				vs_ride_start(K);
				V.flag_a = true;
			}
			if(vs_ride_step(ctx, out) == 1)
				vs_step(2);
			return;
		case 2:
			if(vs_probes(ctx, out, K, true))
				vs_step(3);
			return;
		case 3:
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_DISMOUNT, K, vs_dismount_button(K),
							 VS_EXPECT_DETACHED);
				V.flag_a = true;
			}
			if(!V.flag_b) {
				if(vs_hop_step(ctx, out) != 1)
					return;
				V.flag_b = true;
				s_host_off_ms = V.now_ms;
			}
			if((K == VSP_CART || K == VSP_BOAT) && vs_host_off(ctx, out, K))
				return;
			if(V.failed)
				return;
			vs_step(4);
			return;
		case 4:
			if(vs_probes(ctx, out, K, false))
				vs_step(5);
			return;
		case 5:
			if(vs_probes(ctx, out, S1, false))
				vs_step(6);
			return;
		case 6:
			if(vs_probes(ctx, out, S2, false))
				vs_step(7);
			return;
		case 7: /* the empty-target host positive control + remount */
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_MOUNT, K, vs_mount_button(K),
							 VS_EXPECT_MOUNTED);
				V.flag_a = true;
			}
			if(vs_hop_step(ctx, out) == 1)
				vs_step(8);
			return;
		case 8:
		case 10:
		case 12: {
			uint8_t to = V.step == 8 ? S1 : V.step == 10 ? S2 : K;
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_SWITCH, to, vs_mount_button(to),
							 VS_EXPECT_MOUNTED);
				V.flag_a = true;
			}
			/* Each switch is followed by a settled ride on the new vehicle:
			 * the client follow census proves the new relation is the one
			 * the body actually rides (switch_follow). */
			if(!V.flag_b) {
				if(vs_hop_step(ctx, out) == 1) {
					vs_ride_start(to);
					V.flag_b = true;
				}
				return;
			}
			if(vs_ride_step(ctx, out) == 1)
				vs_step(V.step + 1);
			return;
		}
		case 9:
			if(vs_probes(ctx, out, S1, true))
				vs_step(10);
			return;
		case 11:
			if(vs_probes(ctx, out, S2, true))
				vs_step(12);
			return;
		case 13:
			(void)vs_end_phase(VSP_P2);
			return;
		default:
			vs_fail("p1_step");
			return;
	}
}

/* The host's OWNED pause frame (Save and quit), production local_pause. */
static bool vs_host_menu(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out, unsigned* sub) {
	struct local_pause* pause = &ctx->host->pause;
	out->host_frame_valid = true;
	vs_frame(&out->host_frame);
	switch(*sub) {
		case 0: out->host_frame.pressed[IB_HOME] = true; (*sub)++; return false;
		case 1: if(pause->open) (*sub)++; return false;
		case 2:
			out->host_frame.pressed[IB_GUI_DOWN] = true;
			out->host_frame.pressed[IB_GUI_RIGHT] = true; (*sub)++; return false;
		case 3:
			if(pause->selected == 3) (*sub)++;
			else {
				out->host_frame.pressed[IB_GUI_DOWN] = true;
				out->host_frame.pressed[IB_GUI_RIGHT] = true;
			}
			return false;
		case 4: out->host_frame.pressed[IB_GUI_CLICK] = true; (*sub)++; return false;
		case 5: if(pause->page == LOCAL_PAUSE_HOST_CONFIRM) (*sub)++; return false;
		case 6: out->host_frame.pressed[IB_GUI_DOWN] = true; (*sub)++; return false;
		case 7: if(pause->selected == 1) (*sub)++; return false;
		case 8: out->host_frame.pressed[IB_GUI_CLICK] = true; (*sub)++; return false;
		default: return pause->exit_pending || !pause->open;
	}
}

static unsigned s_menu_sub;

static void vs_phase_p2(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	uint8_t K = (uint8_t)V.cfg.kind;
	switch(V.step) {
		case 0: /* bracket the save boundary (server+client) */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!vs_paced())
				return;
			V.save_op = vs_new_op();
			vsp_set_op(V.save_op);
			vsp_client_counters_window_reset(true, false, 0);
			vsp_iso_target(0);
			vsp_iso_bracket(V.save_op, true);
			vs_push_client_iso(VSP_STAGE_BEFORE, V.save_op, K, ctx);
			s_menu_sub = 0;
			vs_step(1);
			return;
		case 1:
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(V.obs.iso_server_before == V.save_op) {
				/* O11 / S03 #2: the Save receipt is recorded by main.c at the
				 * ACCEPTED SRPC_UNLOAD_WORLD send (before the server can
				 * checkpoint), never inferred from exit_pending a frame later.
				 * The reset mark is taken BEFORE the click for the same reason. */
				V.mark_reset = ctx->world_reset_count;
				vsp_await_dispatch(VSP_UI_SAVE_EXIT, 0, VSP_SCR_PAUSE,
								   VSP_BTN_GUI_CLICK, ++V.edge_seq, V.save_op);
				vs_step(2);
			}
			return;
		case 2: /* real pause-menu Save and quit, mounted */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!vs_host_menu(ctx, out, &s_menu_sub))
				return;
			if(ctx->host->pause.exit_failed && !ctx->host->pause.exit_pending) {
				vs_fail("save_exit_refused");
				return;
			}
			if(!vsp_dispatch_done(VSP_UI_SAVE_EXIT))
				return; /* the UNLOAD request has not been accepted yet */
			vs_step(3);
			return;
		case 3: /* durable checkpoint, then the actual reset */
			if(!V.obs.ck_durable)
				return;
			if(!V.obs.ck_ok) {
				vs_fail("checkpoint_not_durable");
				return;
			}
			if(ctx->world_reset_count == V.mark_reset || ctx->world_loaded)
				return;
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_WORLD_RESET, VSP_PRODUCTION, V.save_op);
				r.u.reset.world_reset_count = ctx->world_reset_count;
				r.u.reset.checkpoint_id = V.obs.checkpoint_id;
				/* Q6: live receipts at the observation, main thread. */
				r.u.reset.world_loaded = ctx->world_loaded;
				r.u.reset.local_entity = ctx->host->local_player
					? ctx->host->local_player->id : 0;
				r.u.reset.source_world = (struct vsp_w) {
					.slot = V.targets[K].world.slot,
					.generation = V.targets[K].world.generation,
					.dimension = V.targets[K].world.dimension};
				(void)vs_push(&r);
			}
			vs_step(4);
			return;
		case 4: /* the real title */
			if(!ctx->at_title)
				return;
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_TITLE, VSP_PRODUCTION, V.save_op);
				r.u.title.world_reset_count = ctx->world_reset_count;
				r.u.title.checkpoint_id = V.obs.checkpoint_id;
				r.u.title.world_loaded = ctx->world_loaded;
				r.u.title.autoload_consumed = V.hooks.autoload_conflict
					&& V.hooks.autoload_conflict(V.hooks.user) != NULL;
				(void)vs_push(&r);
			}
			vsp_expect_reload(V.obs.checkpoint_id);
			vs_step(5);
			return;
		case 5: /* ONE named same-directory autoload */
			if(!V.flag_a) {
				if(!V.hooks.arm_autoload
				   || !V.hooks.arm_autoload(V.hooks.user, VEHICLE_SMOKE_RIG_WORLD)) {
					vs_fail("autoload_arm_refused");
					return;
				}
				V.flag_a = true;
			}
			if((V.obs.reload_stages & 7u) == 7u && ctx->world_loaded
			   && !ctx->world_switch_pending && vs_guest_ready(ctx)
			   && client_session_host_gameplay_active(ctx->host))
				vs_step(6);
			return;
		case 6: { /* reload: pose before physics, remapped targets */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(memcmp(V.obs.reload_pose_bits, V.obs.pose_bits,
					  sizeof(V.obs.pose_bits)) != 0) {
				vs_fail("reload_pose_mismatch");
				return;
			}
			memcpy(V.targets, V.obs.reload_targets, sizeof(V.targets));
			struct vsp_c h, g;
			if(!vs_c(ctx, 0, &h) || !vs_c(ctx, 1, &g) || !vs_client_detached(&h)
			   || !vs_client_detached(&g) || !vs_paced())
				return;
			struct vsp_record r;
			vs_rec(&r, VSP_EV_RELOAD, VSP_PRODUCTION, V.save_op);
			r.u.reload.stage = VSP_RL_CLIENT_READY;
			r.u.reload.checkpoint_id = V.obs.checkpoint_id;
			r.u.reload.u.client_ready.host = h;
			r.u.reload.u.client_ready.guest = g;
			r.u.reload.u.client_ready.input_ack_epoch = ctx->epoch;
			(void)vs_push(&r);
			vs_step(7);
			return;
		}
		case 7: /* normal remount of the selected kind */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_MOUNT, K, vs_mount_button(K),
							 VS_EXPECT_MOUNTED);
				V.flag_a = true;
			}
			if(vs_hop_step(ctx, out) == 1)
				vs_step(8);
			return;
		case 8: /* close the save bracket */
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(!vs_paced())
				return;
			vsp_iso_bracket(V.save_op, false);
			vs_step(9);
			return;
		case 9:
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			if(V.obs.iso_server_after != V.save_op || !vs_paced())
				return;
			vs_push_client_iso(VSP_STAGE_AFTER, V.save_op, K, ctx);
			vs_step(10);
			return;
		case 10:
			out->guest_frame_valid = true;
			vs_frame(&out->guest_frame);
			(void)vs_end_phase(VSP_P3);
			return;
		default:
			vs_fail("p2_step");
			return;
	}
}

/* O14 (CONTRACT-v1.3 two-home): the TRANSITION POINT. After p3 phase_begin
 * -- the p2 save bracket's server and client after records are admitted and
 * closed -- and BEFORE the death bracket arms, P2 walks by ordinary owned
 * input from the interaction home H1 to the remote death-phase home H2, then
 * stays neutral until BOTH owners acknowledge it has settled. No item exists
 * yet (the death drops are made by the later Respawn inside the bracket).
 * From the settle ack to disarm the server enforces guest >= N from D. */
#define VS_SETTLE_MS 5000u
#define VS_SETTLE_FRAMES 10u
static bool vs_far_home(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	switch(V.far_sub) {
		case 0:
			if(!V.have_targets || !vs_guest_ready(ctx)) {
				vs_fail("far_home_no_fixture");
				return false;
			}
			V.guest_goal[0] = (float)V.anchor[0] + VSP_HOME2_DX;
			V.guest_goal[1] = (float)V.anchor[2] + VSP_HOME2_DZ;
			V.step_start_ms = V.now_ms; /* vs_guest_walk's deadline base */
			V.far_sub = 1;
			return false;
		case 1: {
			int r = vs_guest_walk(ctx, out);
			if(r != 1)
				return false;
			V.far_start_ms = V.now_ms;
			V.far_still_frames = 0;
			V.far_last[0] = ctx->guest->camera.x;
			V.far_last[1] = ctx->guest->camera.y;
			V.far_last[2] = ctx->guest->camera.z;
			V.far_sub = 2;
			return false;
		}
		default: { /* neutral frames only (set by the caller) */
			const float dx = ctx->guest->camera.x - V.far_last[0];
			const float dy = ctx->guest->camera.y - V.far_last[1];
			const float dz = ctx->guest->camera.z - V.far_last[2];
			V.far_last[0] = ctx->guest->camera.x;
			V.far_last[1] = ctx->guest->camera.y;
			V.far_last[2] = ctx->guest->camera.z;
			if(dx * dx + dy * dy + dz * dz < 1e-8F)
				V.far_still_frames++;
			else
				V.far_still_frames = 0;
			if(V.far_still_frames >= VS_SETTLE_FRAMES
			   && vsp_server_guest_at_rest(VS_SETTLE_FRAMES) && vs_paced()) {
				vsp_far_home_enforce();
				V.far_home_done = true;
				return true;
			}
			if(V.now_ms - V.far_start_ms > VS_SETTLE_MS)
				vs_fail("guest_settle_timeout");
			return false;
		}
	}
}

static void vs_phase_p3(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	uint8_t K = (uint8_t)V.cfg.kind;
	out->guest_frame_valid = true;
	vs_frame(&out->guest_frame);
	if(!V.far_home_done) {
		if(vs_far_home(ctx, out))
			vs_step(0);
		return;
	}
	switch(V.step) {
		case 0:
			if(!vs_paced())
				return;
			V.iso_op = vs_new_op();
			vsp_set_op(V.iso_op);
			vsp_client_counters_window_reset(true, false, 0);
			vsp_iso_target(0);
			vsp_iso_bracket(V.iso_op, true);
			vs_push_client_iso(VSP_STAGE_BEFORE, V.iso_op, K, ctx);
			vs_step(1);
			return;
		case 1: /* the ONE disclosed lethal fixture call, while mounted */
			if(V.obs.iso_server_before != V.iso_op)
				return;
			/* The death operation IS the bracketed operation: the grader
			 * keys the p3 isolation on the death's op (no second op). */
			V.lethal_op = V.iso_op;
			vsp_set_op(V.lethal_op);
			vsp_cmd_lethal(V.lethal_op);
			vs_step(2);
			return;
		case 2:
			if(vsp_fixture_failure()) {
				vs_fail(vsp_fixture_failure());
				return;
			}
			if(!V.obs.death_server || !ctx->host_death_screen || !vs_paced())
				return;
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_DEATH, VSP_PRODUCTION, V.lethal_op);
				r.u.death.stage = VSP_DEATH_UI;
				(void)vs_c(ctx, 0, &r.u.death.u.ui.host);
				/* Q4: the client's own input epoch at death. */
				V.death_epoch = r.u.death.u.ui.host.actor.input_epoch;
				(void)vs_push(&r);
			}
			V.hold_start_ms = V.now_ms;
			vs_step(3);
			return;
		case 3: /* a released click through the entry grace, then the hold */
			out->host_buttons_armed = true;
			/* O17 (R07 F3): own the host pointer for the death screen (the
			 * real consumer reads the global pointer, not the owned frame) */
			out->host_pointer_owned = true;
			if(V.now_ms - V.hold_start_ms < VS_DEATH_GRACE_MS)
				return;
			V.hold_start_ms = V.now_ms;
			vs_step(4);
			return;
		case 4:
			out->host_buttons_armed = true;
			out->host_pointer_owned = true;
			out->host_buttons[IB_GUI_CLICK] = true;
			/* The delivery record is written on the frame the delivered hold
			 * reaches the configured Respawn hold -- this frame's screen
			 * update is where the death UI commits and the request leaves,
			 * so the row precedes every server stage it causes. (Recording it
			 * only after REQUESTED was observed put it after released and
			 * requested: vehicle_respawn_order, measured on the PC run.) */
			if(!V.flag_b
			   && V.now_ms - V.hold_start_ms
				  >= (uint32_t)gstate.config_death_hold_respawn_ms) {
				vs_push_ui(VSP_UI_RESPAWN, 0, VSP_SCR_DEATH, VSP_BTN_GUI_CLICK,
						   V.now_ms - V.hold_start_ms, true, V.lethal_op, ctx);
				V.flag_b = true;
			}
			if(!(V.obs.respawn_stages & (1u << VSP_RS_REQUESTED))) {
				if(V.now_ms - V.hold_start_ms > VS_HOLD_MAX_MS)
					vs_fail("respawn_hold_not_accepted");
				return;
			}
			if(!V.flag_b) {
				vs_fail("respawn_committed_before_hold");
				return;
			}
			vs_step(5);
			return;
		case 5: { /* released / fresh / ack, then the settled fresh body */
			out->host_buttons_armed = true;
			unsigned need = (1u << VSP_RS_RELEASED) | (1u << VSP_RS_FRESH)
				| (1u << VSP_RS_ACK);
			if((V.obs.respawn_stages & need) != need || ctx->host_death_screen)
				return;
			struct vsp_c h;
			if(!vs_c(ctx, 0, &h) || !vs_client_detached(&h)
			   || !ctx->host->local_player
			   || ctx->host->local_player->health <= 0 || !vs_paced())
				return;
			struct vsp_record r;
			vs_rec(&r, VSP_EV_RESPAWN, VSP_PRODUCTION, V.lethal_op);
			r.u.respawn.stage = VSP_RS_CLIENT_READY;
			/* Q4: the client's own view of the transaction -- the host
			 * respawn epoch it completed -- and its own input epochs (the
			 * one it held at death, and now). */
			r.u.respawn.respawn_epoch
				= ctx->host->host_respawn_completed_epoch
					? ctx->host->host_respawn_completed_epoch
					: ctx->host->host_respawn_epoch;
			r.u.respawn.old_input_epoch = V.death_epoch;
			r.u.respawn.new_input_epoch = ctx->epoch;
			r.u.respawn.u.client.host = h;
			r.u.respawn.u.client.ready = h.ready;
			(void)vs_push(&r);
			vs_step(6);
			return;
		}
		case 6: /* normal remount */
			if(!V.flag_a) {
				vs_hop_start(VSP_ACT_MOUNT, K, vs_mount_button(K),
							 VS_EXPECT_MOUNTED);
				V.flag_a = true;
			}
			if(vs_hop_step(ctx, out) == 1)
				vs_step(7);
			return;
		case 7:
			if(!vs_paced())
				return;
			vsp_iso_bracket(V.iso_op, false);
			vs_step(8);
			return;
		case 8:
			if(V.obs.iso_server_after != V.iso_op || !vs_paced())
				return;
			vs_push_client_iso(VSP_STAGE_AFTER, V.iso_op, K, ctx);
			vs_step(9);
			return;
		case 9:
			(void)vs_end_phase(VSP_P4);
			return;
		default:
			vs_fail("p3_step");
			return;
	}
}

/* The guest's own pause Leave (production local_pause + leave request). */
static bool vs_guest_leave_menu(const struct vehicle_smoke_ctx* ctx,
								struct vehicle_smoke_actions* out,
								unsigned* sub) {
	struct local_pause* pause = &ctx->guest->pause;
	switch(*sub) {
		case 0: out->guest_frame.pressed[IB_HOME] = true; (*sub)++; return false;
		case 1: if(pause->open) (*sub)++; return false;
		case 2:
			out->guest_frame.pressed[IB_GUI_DOWN] = true;
			out->guest_frame.pressed[IB_GUI_RIGHT] = true; (*sub)++; return false;
		case 3:
			if(pause->selected == 3) (*sub)++;
			else {
				out->guest_frame.pressed[IB_GUI_DOWN] = true;
				out->guest_frame.pressed[IB_GUI_RIGHT] = true;
			}
			return false;
		case 4:
			out->guest_frame.pressed[IB_GUI_CLICK] = true;
			out->suppress_autojoin = true;
			(*sub)++;
			return false;
		default:
			return pause->exit_pending
				|| ctx->guest->local_phase == CLIENT_GUEST_LEAVING
				|| ctx->guest->local_phase == CLIENT_GUEST_IDLE;
	}
}

static void vs_phase_p4(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	uint8_t K = (uint8_t)V.cfg.kind;
	out->guest_frame_valid = true;
	vs_frame(&out->guest_frame);
	/* Sticky from the Leave click until the refusal is armed (step 2). */
	out->suppress_autojoin = (V.step == 0 && V.flag_a && s_menu_sub >= 5)
		|| V.step == 1;
	/* O11 / S03 #2: the guest client's OWN readmission requests (JOIN,
	 * ACCEPT, CONFIRM, GAMEPLAY) are recorded by client_session_flush_local
	 * at each ACCEPTED send, in production order and before the server can
	 * consume them (vsp_dispatch_sent). Here the driver only reads that the
	 * receipt exists; it never infers a dispatch from a later state. */
	if(!V.accept_pushed && vsp_dispatch_done(VSP_UI_ACCEPT))
		V.accept_pushed = true;
	if(!V.confirm_pushed && vsp_dispatch_done(VSP_UI_CONFIRM))
		V.confirm_pushed = true;
	if(!V.gameplay_pushed && vsp_dispatch_done(VSP_UI_GAMEPLAY))
		V.gameplay_pushed = true;
	if(!V.p4_bracket) {
		if(!vs_paced())
			return;
		V.iso_op = vs_new_op();
		vsp_set_op(V.iso_op);
		vsp_client_counters_window_reset(true, false, 0);
		vsp_iso_target(0);
		vsp_iso_bracket(V.iso_op, true);
		vs_push_client_iso(VSP_STAGE_BEFORE, V.iso_op, K, ctx);
		V.p4_bracket = true;
		return;
	}
	if(V.obs.iso_server_before != V.iso_op)
		return;
	switch(V.step) {
		case 0: /* the declared guest Leave */
			if(!V.flag_a) {
				if(!vs_paced())
					return;
				s_menu_sub = 0;
				V.leave_gen = ctx->guest->local_generation;
				/* The readmission is ONE operation from the declared Leave
				 * through gameplay readiness: allocate it before the Leave so
				 * every row of it carries a real, first-appearing op. */
				V.refusal_op = vs_new_op();
				V.flag_a = true;
			}
			if(!vs_guest_leave_menu(ctx, out, &s_menu_sub))
				return;
			vs_push_ui(VSP_UI_GUEST_LEAVE, 1, VSP_SCR_PAUSE, VSP_BTN_GUI_CLICK,
					   0, true, V.refusal_op, ctx);
			vs_step(1);
			return;
		case 1:
			if(ctx->guest->local_phase != CLIENT_GUEST_IDLE
			   || ctx->guest->local_player)
				return;
			/* the seeded refusal waits for the NEXT real ACCEPT */
			vsp_set_op(V.refusal_op);
			vsp_cmd_refusal(V.refusal_op);
			/* O11: the readmission's four guest requests, in production
			 * order, recorded at their accepted sends. */
			vsp_await_dispatch(VSP_UI_GUEST_JOIN, 1, VSP_SCR_INGAME,
							   VSP_BTN_NONE, 0, V.refusal_op);
			vsp_await_dispatch(VSP_UI_ACCEPT, 1, VSP_SCR_INGAME, VSP_BTN_NONE,
							   0, V.refusal_op);
			vsp_await_dispatch(VSP_UI_CONFIRM, 1, VSP_SCR_INGAME, VSP_BTN_NONE,
							   0, V.refusal_op);
			vsp_await_dispatch(VSP_UI_GAMEPLAY, 1, VSP_SCR_INGAME, VSP_BTN_NONE,
							   0, V.refusal_op);
			vs_step(2);
			return;
		case 2: /* rejoin: the production Join -> OFFER -> ACCEPT */
			out->suppress_autojoin = false;
			/* JOIN and ACCEPT receipts: recorded at their accepted sends
			 * (O11; read above), BEFORE the server arms its tuple. */
			if(!V.accept_pushed
			   || !(V.obs.pending_stages
					& (1u << (VSP_PD_ARMED * 8u + VSP_CAUSE_SYNTHETIC_ADMISSION))))
				return;
			vs_step(3);
			return;
		case 3: /* the measured GLOBAL pause, held >= 2000 ms */
			out->suppress_autojoin = false;
			if(!V.flag_a) {
				if(!vs_paced())
					return;
				struct server_rpc call = {.type = SRPC_TOGGLE_PAUSE};
				if(!V.hooks.rpc_host || !V.hooks.rpc_host(V.hooks.user, &call))
					return;
				V.flag_a = true;
			}
			if(!V.obs.paused_seen)
				return;
			if(!V.flag_b) {
				if(V.now_ms - V.step_start_ms < VEHICLE_SMOKE_PAUSE_MS + 200u)
					return;
				struct server_rpc call = {.type = SRPC_TOGGLE_PAUSE};
				if(!V.hooks.rpc_host || !V.hooks.rpc_host(V.hooks.user, &call))
					return;
				V.flag_b = true;
			}
			if(!V.obs.resumed_seen)
				return;
			if(V.obs.resume_ms - V.obs.pause_ms < VEHICLE_SMOKE_PAUSE_MS) {
				vs_fail("pause_too_short");
				return;
			}
			vs_step(4);
			return;
		case 4: /* the transfer bracket is already open (phase start, before
				 * the Leave); host is mounted (p3 remount) */
			if(!vs_paced())
				return;
			vs_step(5);
			return;
		case 5:
			if(V.obs.iso_server_before != V.iso_op)
				return;
			if(!V.cfg.transfer_fixture_request) {
				/* Contact mode needs a PC-proven per-kind portal geometry
				 * (Astra ruling 7 / CONTRACT-v1 Q3) that does not exist yet;
				 * it is refused BY NAME rather than silently substituted. */
				vs_fail("transfer_contact_mode_unproven");
				return;
			}
			/* The transfer operation IS the bracketed operation (the p4
			 * isolation is keyed on transfer_begin's op). */
			V.transfer_op = V.iso_op;
			vsp_set_op(V.transfer_op);
			vsp_cmd_transfer(V.transfer_op);
			vs_step(6);
			return;
		case 6: /* clear-while-open, natural retention, commit, release */
			if(vsp_fixture_failure()) {
				vs_fail(vsp_fixture_failure());
				return;
			}
			if(!V.obs.transfer_begin || !V.obs.clear_seen
			   || !V.obs.transfer_release || !V.obs.transfer_commit)
				return;
			vs_step(7);
			return;
		case 7: /* barrier release, install, readiness, ACKs */
			if(!V.obs.barrier_seen || !V.obs.installed || !V.obs.transfer_ack
			   || !V.obs.ready_server)
				return;
			if(!vs_guest_ready(ctx) || ctx->world_switch_pending
			   || !client_session_host_gameplay_active(ctx->host) || !vs_paced())
				return;
			{
				/* Both client observations need a BOUND view: a readmitted
				 * guest is "ready" a frame before its view binds, and an
				 * unbound snapshot would serialize as generation 0 (fail
				 * closed). Wait for the actual binding. */
				struct vsp_c hb, gb;
				if(!vs_c(ctx, 0, &hb) || !vs_c(ctx, 1, &gb))
					return;
			}
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_TRANSFER_ACK, VSP_PRODUCTION, V.transfer_op);
				struct vsp_p_transfer_ack* p = &r.u.tack;
				p->stage = VSP_STAGE_CLIENT;
				p->transfer_id = V.obs.transfer_id;
				(void)vs_c(ctx, 0, &p->u.host);
				p->actor = p->u.host.actor;
				p->dst = p->u.host.bound;
				p->input_ack_epoch = ctx->epoch;
				p->ready = p->u.host.ready;
				(void)vs_push(&r);
			}
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_GAMEPLAY_READY, VSP_PRODUCTION, V.refusal_op);
				struct vsp_p_gameplay_ready* p = &r.u.ready;
				p->stage = VSP_STAGE_CLIENT;
				(void)vs_c(ctx, 1, &p->u.client_guest);
				/* The guest client's OWN admission tuple: the ticket and
				 * generation it was admitted under, in the world its view is
				 * bound to (never copied from the server record). */
				p->tuple.ticket = ctx->guest->local_ticket;
				p->tuple.generation = ctx->guest->local_generation;
				p->tuple.world = p->u.client_guest.bound;
				p->confirmed = ctx->guest->local_phase == CLIENT_GUEST_ATTACHED;
				p->ready_count = 1;
				p->installed_count = V.obs.installed;
				(void)vs_push(&r);
			}
			vs_step(8);
			return;
		case 8:
			if(!vs_paced())
				return;
			vsp_iso_bracket(V.iso_op, false);
			vs_step(9);
			return;
		case 9:
			if(V.obs.iso_server_after != V.iso_op || !vs_paced())
				return;
			vs_push_client_iso(VSP_STAGE_AFTER, V.iso_op, K, ctx);
			vs_step(10);
			return;
		case 10:
			(void)vs_end_phase(VSP_P5);
			return;
		default:
			vs_fail("p4_step");
			return;
	}
}

static void vs_phase_p5(const struct vehicle_smoke_ctx* ctx,
						struct vehicle_smoke_actions* out) {
	uint8_t K = (uint8_t)V.cfg.kind;
	out->guest_frame_valid = true;
	vs_frame(&out->guest_frame);
	switch(V.step) {
		case 0: /* the post-boundary detached census (both owners) */
			if(!vs_paced())
				return;
			V.iso_op = vs_new_op();
			vsp_set_op(V.iso_op);
			vsp_client_counters_window_reset(true, false, 0);
			vsp_iso_target(0);
			vsp_iso_bracket(V.iso_op, true);
			vs_push_client_iso(VSP_STAGE_BEFORE, V.iso_op, K, ctx);
			vs_step(1);
			return;
		case 1:
			if(V.obs.iso_server_before != V.iso_op || !vs_paced())
				return;
			vsp_iso_bracket(V.iso_op, false);
			vs_step(2);
			return;
		case 2:
			if(V.obs.iso_server_after != V.iso_op || !vs_paced())
				return;
			vs_push_client_iso(VSP_STAGE_AFTER, V.iso_op, K, ctx);
			vs_step(5);
			return;
		case 5: { /* FINAL detached census on the released SOURCE vehicle:
				   * the host stays detached in the destination while the
				   * run kind's vehicle keeps being ticked by its own world. */
			if(!vs_paced())
				return;
			V.final_op = vs_new_op();
			vsp_set_op(V.final_op);
			V.final_window = ++V.window;
			vsp_client_counters_window_reset(false, true, V.targets[K].id);
			vsp_ride_window_detached(V.final_window, V.targets[K].id,
									 (int)V.targets[K].world.slot, true);
			vs_step(6);
			return;
		}
		case 6: {
			struct vsp_client_counters cc;
			vsp_client_counters(&cc);
			if(cc.ride_eligible < VEHICLE_SMOKE_FINAL_PASSES)
				return;
			vsp_ride_window_detached(V.final_window, V.targets[K].id,
									 (int)V.targets[K].world.slot, false);
			vs_step(7);
			return;
		}
		case 7: {
			if(V.obs.ride_window != V.final_window || !vs_paced())
				return;
			struct vsp_client_counters cc;
			vsp_client_counters(&cc);
			struct vsp_record r;
			vs_rec(&r, VSP_EV_RIDE_SAMPLE, VSP_PRODUCTION, V.final_op);
			struct vsp_p_ride_sample* rp = &r.u.ride;
			rp->stage = VSP_STAGE_CLIENT;
			(void)vs_c(ctx, 0, &rp->u.client.host);
			/* the source vehicle as the client store that HOLDS it sees it
			 * (the host's view is the destination after the transfer) */
			/* ids are per world: read the vehicle from the client store of
			 * the SOURCE world's own slot (no view need present it) */
			(void)vsp_snap_client_vehicle_slot(V.targets[K].world.slot,
											   V.targets[K].id, K,
											   &rp->u.client.vehicle);
			rp->target = rp->u.client.vehicle.target;
			rp->window_id = V.final_window;
			rp->samples = cc.ride_eligible;
			rp->eligible_updates = cc.ride_eligible;
			rp->tick_calls = cc.ride_tick_calls;
			rp->missing_calls = cc.ride_missing;
			rp->duplicate_calls = cc.ride_duplicate;
			rp->follow_count = cc.host_follow_count;
			rp->displacement_m = cc.ride_disp_max;
			rp->seat_error_max_m = 0;
			rp->request_seq = 0; /* detached: no ride request */
			(void)vs_push(&r);
			vs_step(3);
			return;
		}
		case 3: /* all hooks off, everything admitted, then run_ok */
			vsp_hooks_reset();
			if(V.hop.active || V.probe.active || V.ride.active || !vs_drained())
				return;
			if(!V.closing) {
				V.closing = true;
				V.close_mark = vsp_server_update();
				return;
			}
			if(vsp_server_update() < V.close_mark + 2u || !vs_drained())
				return;
			if(vsp_hook_mask() != 0 || vsp_overflow_count() != 0) {
				vs_fail("hooks_or_overflow_at_end");
				return;
			}
			if(V.dgrade.fault) { /* r2: never a run_ok over a latched get-off fault */
				vs_fail(V.dgrade.fault);
				return;
			}
			vs_push_phase(VSP_EV_PHASE_END, VSP_P5);
			V.phase = VSP_PH_DONE;
			vsp_set_phase(VSP_PH_DONE);
			{
				struct vsp_record r;
				vs_rec(&r, VSP_EV_RUN_OK, VSP_PRODUCTION, 0);
				(void)vs_push(&r);
			}
			V.run_ok_pushed = true;
			/* No producer may add a record after run_ok. */
			vsp_disarm();
			V.finish_start_ms = V.now_ms;
			vs_step(4);
			return;
		default:
			return;
	}
}

/* ---- the per-frame entry point ------------------------------------------- */

static void vs_finish(void) {
	/* Drain the tail (bounded) and send exactly one profile_done. */
	vs_dtrack_flush();
	(void)vehicle_smoke_emit(VS_LINES_PER_FRAME);
	/* r2 (Sol R109 P2): diagnostic rows never hold completion past
	 * VEHICLE_SMOKE_DIAG_DRAIN_MS (inside main's C79 completion budget):
	 * what is left is dropped, counted and named */
	if(V.diag_n && V.now_ms - V.finish_start_ms >= VEHICLE_SMOKE_DIAG_DRAIN_MS) {
		while(V.diag_n) {
			const char* w = strstr(V.diag[V.diag_head], "\"what\":\"");
			fprintf(stderr, "[vehicle_smoke] r2 diag_dropped at the completion "
					"deadline: %.40s\n", w ? w + 8 : "?");
			V.diag_head = (V.diag_head + 1u) % VS_DIAG_SLOTS;
			V.diag_n--;
			V.diag_dropped++;
		}
	}
	if((!vs_drained() || V.diag_n) && V.now_ms - V.finish_start_ms < VS_DRAIN_MS)
		return;
	if(V.done_sent)
		return;
	V.done_sent = true;
	V.finished = true;
	char status[96];
	if(V.failed)
		snprintf(status, sizeof(status), "fail:%s", V.fail_code);
	else
		snprintf(status, sizeof(status), "%s", vs_drained() ? "ok" : "fail:drain_timeout");
	/* r3 (Sol R112): the drop count rides the completion row, ungraded
	 * ("diag_dropped", hw_telemetry_format_profile_done_diag) */
	hw_telemetry_set_profile_done_diag_dropped(V.diag_dropped);
	if(V.hooks.profile_done)
		V.hooks.profile_done(V.hooks.user, status);
}

void vehicle_smoke_frame(const struct vehicle_smoke_ctx* ctx,
						 struct vehicle_smoke_actions* out) {
	if(!out)
		return;
	memset(out, 0, sizeof(*out));
	if(!V.armed || !ctx || !ctx->host || !ctx->guest)
		return;
	if(!V.clock_set) {
		V.clock_set = true;
		V.base_ms = ctx->now_ms;
	}
	V.now_ms = ctx->now_ms - V.base_ms;
	V.frame_seq++; /* VEH-ROBOT-2: main's guest action note names this frame */
	if(V.finished)
		return;
	if(V.failed || V.run_ok_pushed) {
		vs_finish();
		return;
	}
	if(!V.started) {
		V.started = true;
		struct vsp_record r;
		vs_rec(&r, VSP_EV_RUN_START, VSP_FIXTURE, 0);
		r.u.run_start.transfer_mode = V.cfg.transfer_fixture_request ? 1 : 0;
		(void)vs_push(&r);
		V.phase = VSP_P0;
		vsp_set_phase(VSP_P0);
		V.phase_start_ms = V.now_ms;
		vs_push_phase(VSP_EV_PHASE_BEGIN, VSP_P0);
	}
	(void)vehicle_smoke_emit(VS_LINES_PER_FRAME);
	if(V.failed) {
		vs_finish();
		return;
	}
	if(vsp_overflow_count()) {
		vs_fail("probe_overflow");
		vs_finish();
		return;
	}
	if(V.now_ms >= VEHICLE_SMOKE_TOTAL_MS) {
		vs_fail("run_deadline");
		vs_finish();
		return;
	}
	if(V.now_ms - V.phase_start_ms >= vs_phase_budget(V.phase)) {
		char code[48];
		snprintf(code, sizeof(code), "phase_timeout_step%u%s", V.step,
				 V.line_pending ? "_emit_blocked" : "");
		vs_fail(code);
		vs_finish();
		return;
	}
	/* O11: a fixture failure raised on the server thread (e.g. a collectible
	 * left within the guest's reach at an isolation window) ends the run by
	 * name in whatever phase it occurs. */
	if(vsp_fixture_failure()) {
		vs_fail(vsp_fixture_failure());
		vs_finish();
		return;
	}
	vs_ciso_track(ctx);
	bool edge = V.last_edge;
	switch(V.phase) {
		case VSP_P0: vs_phase_p0(ctx, out); break;
		case VSP_P1: vs_phase_p1(ctx, out); break;
		case VSP_P2: vs_phase_p2(ctx, out); break;
		case VSP_P3: vs_phase_p3(ctx, out); break;
		case VSP_P4: vs_phase_p4(ctx, out); break;
		case VSP_P5: vs_phase_p5(ctx, out); break;
		default: break;
	}
	vs_dtrack_sample(ctx); /* B22 #3: no-op unless a get-off track is open */
	/* The controllerless scripted P2 meets the PRODUCTION controller-
	 * recovery modal (no hardware device behind slot 1, then the scripted
	 * frame "reconnects"): it is cleared the way a player clears it -- one
	 * GUI_CLICK edge on the offered Resume, through P2's own owned frame,
	 * then a neutral frame. Never while the modal is not READY. Disclosed as
	 * a controllerless-P2 limitation (O02-result.md). */
	if(out->guest_frame_valid && ctx->guest
	   && ctx->guest->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY
	   && !V.p2_resume_edge) {
		memset(out->guest_frame.pressed, 0, sizeof(out->guest_frame.pressed));
		memset(out->guest_frame.down, 0, sizeof(out->guest_frame.down));
		out->guest_frame.pressed[IB_GUI_CLICK] = true;
		out->guest_frame.down[IB_GUI_CLICK] = true;
		V.p2_resume_edge = true;
		V.p2_resumes++;
	} else if(V.p2_resume_edge) {
		V.p2_resume_edge = false;
	}
	/* The same modal for P1: the PC/autopilot host has no connected device
	 * frame, and the split death view hands the frame to P1's recovery
	 * consumer first (main.c local_death_arbitrate). While P1 is dead or in
	 * recovery, P1's own owned frame is a connected neutral device, and an
	 * offered Resume gets one GUI_CLICK edge. The death screen's own
	 * Respawn hold still arrives through the scripted host buttons. */
	if(ctx->host && !out->host_frame_valid
	   && (ctx->host->menu_host.recovery.phase != CONTROLLER_RECOVERY_NONE
		   || (ctx->host->local_player && ctx->host->local_player->health <= 0))) {
		out->host_frame_valid = true;
		vs_frame(&out->host_frame);
		if(ctx->host->menu_host.recovery.phase == CONTROLLER_RECOVERY_READY
		   && !V.p1_resume_edge) {
			out->host_frame.pressed[IB_GUI_CLICK] = true;
			out->host_frame.down[IB_GUI_CLICK] = true;
			V.p1_resume_edge = true;
			V.p1_resumes++;
		} else
			V.p1_resume_edge = false;
	}
	/* One neutral frame between edges: an edge delivered last frame clears
	 * the flag only after a frame without one. */
	if(edge && V.last_edge && !(out->host_buttons[IB_ACTION1]
								|| out->host_buttons[IB_ACTION2]
								|| out->host_buttons[IB_JUMP]))
		V.last_edge = false;
	/* r2 (Sol R109 P1): a latched get-off fault fails the run by name, after
	 * the pig run's get-off track has its 2 s (the fall is the evidence); no
	 * later recovery (stuck exit, walk home) can clear it */
	vs_dismount_grade(ctx, out);
	if(V.dgrade.fault && !V.dtrack_active)
		vs_fail(V.dgrade.fault);
	if(V.failed) {
		memset(out, 0, sizeof(*out));
		vs_finish();
	}
}
