/* GUEST-RESPAWN-PROFILE: the split_guest_respawn_3m driver (pure), on a
 * synthetic guest that answers its frames the way the death screen and the
 * guest session do (no engine). One case per process:
 *
 *   dormant      -- unarmed (or armed for another profile): no actions, no
 *                   rows, ever.
 *   happy        -- both respawns arrive in 4 s: PASS "ok", three Respawn
 *                   presses and one Leave press (each ONE edge), Leave pressed
 *                   while press 2 is LOADING, the auto-join held back only
 *                   between the Leave and the Join, the guest rejoins dead,
 *                   timelines and screenshots reported.
 *   stuck        -- today's bug: press 1 stays LOADING, the server's bound
 *                   answers LOADING_FAILED at 30 s: verdict respawn1_failed,
 *                   and NOTHING is pressed again (no Respawn, no Leave).
 *   stuck_silent -- LOADING with no answer: respawn1_stuck after 35 s.
 *   slow         -- alive at 32 s: respawn1_slow (over the 30 s bound).
 *   missed       -- press 2's respawn completes before Leave can be held:
 *                   leave_window_missed (never a PASS).
 *   rejoin_alive -- the rejoined guest is alive: rejoin_landed_alive.
 *   refused      -- the server refuses the lethal: lethal1_refused_dim.
 *   rows         -- every row is one JSON object of this event with the
 *                   verdict only on the final row.
 *   ended_before_leave -- Astra r1: press 2's respawn answers LOADING_FAILED
 *                   after Leave selection began but before Leave committed:
 *                   respawn2_ended_before_leave, never a PASS and no Leave.
 *
 * SGR-FAR-PRESS2 (maintainer ruling 2026-11-27 "B"; RED on the db10c0d95
 * driver), inside the existing cases:
 *   happy        -- before the SECOND lethal (and only then) the driver asks
 *                   the server once for the one-shot far respawn target, the
 *                   lethal is asked for only after the server armed it, and
 *                   the rows report the target and that press 2 used it.
 *   refused      -- the server refuses the far target (far2_refused_loaded /
 *                   _on_disk / _dim / _bed / _state): a setup failure, the second lethal
 *                   is never asked for, nothing more is pressed.
 *   missed       -- press 2 respawned before Leave AT the far target stays
 *                   leave_window_missed; a press 2 whose plan did NOT use the
 *                   far target is far2_not_used (fast or slow), never a
 *                   Leave, never a PASS. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/hw_run.h"
#include "game/split_guest_respawn_script.h"
#include "game/gui/screen_death.h"
#include "platform/controller_events.h"

static int failures;
static void check(bool cond, const char* label) {
	if(!cond) {
		fprintf(stderr, "FAIL %s\n", label);
		failures++;
	}
}

/* the synthetic guest */
struct model {
	uint32_t now;
	/* scenario: ms after each press until alive (-1: never), ms after a
	 * press when LOADING_FAILED arrives (-1: never), rejoin lands alive,
	 * refusal for the lethal */
	int32_t alive_after[3];
	int32_t fail_after;
	int fail_press;        /* the press LOADING_FAILED answers */
	bool rejoin_alive;
	enum sgr_lethal_result lethal_answer;
	enum sgr_lethal_result far_answer; /* the server's SGR_OP_FAR answer */
	bool far_never_used;   /* press 2's plan ignores the armed far target */
	/* state */
	struct sgr_obs o;
	uint32_t press_at;
	int press_idx;
	bool loading;
	int32_t leave_at, idle_at, join_at;
	bool lethal_pending;
	uint32_t lethal_op;
	/* counters */
	unsigned click_edges, down_edges, click_edges_after_fail;
	unsigned rows, finals, shots_frames;
	bool autojoin_suppressed_outside;
	bool leave_while_loading;
	/* SGR-FAR-PRESS2 */
	unsigned far_requests, lethal_requests;
	unsigned lethals_before_far;   /* lethal requests made before the far one */
	bool far_pending_at_lethal2;   /* the server had armed it by lethal 2 */
	bool far_pending_at_press3;    /* still armed when press 3 committed */
	char last_row[1600];
	bool saw_final;
};

static void model_init(struct model* m) {
	memset(m, 0, sizeof *m);
	m->alive_after[0] = m->alive_after[1] = m->alive_after[2] = 4000;
	m->alive_after[1] = 6000; /* press 2 stays LOADING long enough */
	m->fail_after = -1;
	m->lethal_answer = SGR_LETHAL_APPLIED;
	m->far_answer = SGR_FAR_ARMED;
	m->press_idx = -1;
	m->leave_at = m->idle_at = m->join_at = -1;
	m->o.host_ready = true;
	m->o.g_session = m->o.g_ready = m->o.g_alive = true;
	m->o.g_local_phase = 4;
	m->o.ring_missing = m->o.ring_mesh_pending = m->o.clearance = -1;
	m->o.srv.actor = 1;
	m->o.srv.health = 20;
	m->o.srv.col_sent = -1;
}

static void model_apply(struct model* m, const struct sgr_actions* a) {
	struct sgr_obs* o = &m->o;
	if(a->lethal_request) {
		m->lethal_pending = true;
		m->lethal_op = a->lethal_op;
		if(a->lethal_op & SGR_OP_FAR) {
			if(!m->far_requests)
				m->lethals_before_far = m->lethal_requests;
			m->far_requests++;
		} else if(++m->lethal_requests == 2)
			m->far_pending_at_lethal2
				= o->srv.far_state == SGR_FAR_STATE_PENDING;
	}
	if(a->shots)
		m->shots_frames++;
	if(a->row) {
		m->rows++;
		snprintf(m->last_row, sizeof m->last_row, "%s", a->row);
		if(strstr(a->row, "\"verdict\"")) {
			m->finals++;
			m->saw_final = true;
		}
	}
	/* held back only from the Leave select after press 2 until the rejoin */
	if(a->suppress_autojoin
	   && (m->press_idx < 1 || (m->join_at >= 0 && m->o.g_session)))
		m->autojoin_suppressed_outside = true;
	if(!a->guest_frame_valid)
		return;
	const struct input_player_frame* f = &a->guest_frame;
	if(f->pressed[IB_GUI_DOWN] && o->g_death_ui) {
		m->down_edges++;
		o->g_death_selected = 1;
	}
	if(f->pressed[IB_GUI_CLICK]) {
		m->click_edges++;
		if(o->g_failure_serial)
			m->click_edges_after_fail++;
		if(o->g_death_ui && o->g_death_selected == 0
		   && o->g_death_commit == DEATH_COMMIT_NONE) {
			o->g_death_commit = DEATH_COMMIT_RESPAWN;
			m->press_idx++;
			m->press_at = m->now;
			/* the server's respawn plan takes a PENDING far target once */
			if(m->press_idx == 2
			   && o->srv.far_state == SGR_FAR_STATE_PENDING)
				m->far_pending_at_press3 = true;
			if(o->srv.far_state == SGR_FAR_STATE_PENDING
			   && !m->far_never_used)
				o->srv.far_state = SGR_FAR_STATE_USED;
		} else if(o->g_death_ui && o->g_death_selected == 1
				  && !o->g_exit_pending) {
			o->g_exit_pending = true;
			o->g_death_commit = DEATH_COMMIT_EXIT;
			m->leave_at = (int32_t)m->now;
			m->leave_while_loading = m->loading;
		}
	}
}

static void model_tick(struct model* m, bool suppress) {
	struct sgr_obs* o = &m->o;
	o->now_ms = m->now;
	if(m->lethal_pending && (m->lethal_op & SGR_OP_FAR)) {
		/* the far-target request: answered, never a lethal */
		m->lethal_pending = false;
		o->lethal = m->far_answer;
		o->lethal_op = m->lethal_op;
		if(m->far_answer == SGR_FAR_ARMED) {
			o->srv.far_state = SGR_FAR_STATE_PENDING;
			o->srv.far_x = 8 + SGR_FAR_DX;
			o->srv.far_z = -24;
		}
	}
	if(m->lethal_pending) {
		m->lethal_pending = false;
		o->lethal = m->lethal_answer;
		o->lethal_op = m->lethal_op;
		if(m->lethal_answer == SGR_LETHAL_APPLIED) {
			o->g_alive = false;
			o->srv.health = 0;
			o->g_death_ui = true;
			o->g_death_selected = 0;
			o->g_death_commit = DEATH_COMMIT_NONE;
		}
	}
	if(o->g_death_commit == DEATH_COMMIT_RESPAWN && m->press_idx >= 0) {
		const uint32_t since = m->now - m->press_at;
		const int k = m->press_idx;
		if(since >= 200 && !m->loading && !o->g_alive) {
			m->loading = true;
			o->srv.phase = 2;
		}
		o->g_respawn_loading = m->loading;
		o->ring_missing = m->loading ? 3 : -1;
		if(m->fail_after >= 0 && k == m->fail_press
		   && since >= (uint32_t)m->fail_after && !o->g_failure_serial) {
			o->g_failure_serial = 1; /* LOADING_FAILED: Retry Respawn */
			o->g_failure = 1;
			m->loading = false;
			o->g_respawn_loading = false;
			o->g_death_commit = DEATH_COMMIT_NONE;
			o->srv.phase = 0;
			o->srv.loading_timeouts = 1;
			o->srv.loading_exits_dead = 1;
		} else if(m->alive_after[k] >= 0
				  && since >= (uint32_t)m->alive_after[k]) {
			m->loading = false;
			o->g_respawn_loading = false;
			o->g_alive = true;
			o->g_death_ui = false;
			o->g_death_commit = DEATH_COMMIT_NONE;
			o->srv.health = 20;
			o->srv.phase = 0;
		} else if(m->loading && since >= 1000) {
			o->g_ack_pending = true;
		}
	}
	/* Leave: the session goes LEAVING then IDLE 600 ms later */
	if(m->leave_at >= 0 && m->idle_at < 0 && m->now - m->leave_at >= 600) {
		m->idle_at = (int32_t)m->now;
		o->g_session = o->g_ready = false;
		o->g_idle = true;
		o->g_death_ui = false;
		o->g_exit_pending = false;
		o->g_death_commit = DEATH_COMMIT_NONE;
		m->loading = false;
		o->g_respawn_loading = false;
		o->srv.actor = 0;
		o->srv.phase = 0;
	}
	/* the harness auto-join, when not held back: admitted 1 s later, dead */
	if(m->idle_at >= 0 && m->join_at < 0 && !suppress
	   && m->now - m->idle_at >= 200) {
		m->join_at = (int32_t)m->now;
	}
	if(m->join_at >= 0 && !o->g_session && m->now - m->join_at >= 1000) {
		o->g_session = o->g_ready = true;
		o->g_idle = false;
		o->g_alive = m->rejoin_alive;
		o->srv.actor = 1;
		o->srv.health = m->rejoin_alive ? 20 : 0;
		o->g_death_ui = !m->rejoin_alive;
		o->g_death_selected = 0;
		o->g_death_commit = DEATH_COMMIT_NONE;
	}
}

/* Run until finished (or 200 s of 16 ms frames). */
static void run(struct model* m) {
	struct sgr_config cfg = {.run_id_len = 12};
	sgr_arm_config(&cfg);
	struct sgr_actions a = {0};
	for(unsigned i = 0; i < 12500 && !sgr_finished(); i++) {
		model_tick(m, a.suppress_autojoin);
		sgr_frame(&m->o, &a);
		model_apply(m, &a);
		if(a.row)
			sgr_row_sent(true);
		m->now += 16;
	}
	sgr_frame(&m->o, &a);
	check(sgr_finished() && a.done != NULL, "the run finished with a status");
}

static int case_dormant(void) {
	sgr_reset();
	struct hw_run_config cfg;
	hw_run_config_init(&cfg);
	cfg.enabled = true;
	cfg.split_guest = true;
	cfg.profile = HW_RUN_PROFILE_SPLIT_NETHER_DEATH_3M;
	sgr_arm(&cfg);
	check(!sgr_armed(), "dormant: another profile never arms it");
	cfg.profile = HW_RUN_PROFILE_SPLIT_GUEST_RESPAWN_3M;
	cfg.enabled = false;
	sgr_arm(&cfg);
	check(!sgr_armed(), "dormant: an unarmed config never arms it");
	struct model m;
	model_init(&m);
	struct sgr_actions a;
	for(unsigned i = 0; i < 2000; i++) {
		m.now += 16;
		model_tick(&m, false);
		sgr_frame(&m.o, &a);
		check(!a.lethal_request && !a.guest_frame_valid && !a.row && !a.done
			  && !a.shots && !a.suppress_autojoin,
			  "dormant: no action, ever");
	}
	cfg.enabled = true;
	sgr_arm(&cfg);
	check(sgr_armed(), "dormant: an armed split_guest_respawn_3m arms it");
	return 0;
}

static int case_happy(void) {
	struct model m;
	model_init(&m);
	run(&m);
	check(sgr_fail_code() == NULL, "happy: verdict ok");
	check(m.click_edges == 4, "happy: 3 Respawn presses + 1 Leave press, one "
		  "edge each");
	check(m.down_edges == 1, "happy: one GUI_DOWN edge selects Leave game");
	check(m.leave_while_loading, "happy: Leave game pressed while press 2 "
		  "was LOADING");
	check(!m.autojoin_suppressed_outside, "happy: the auto-join is held back "
		  "only between the Leave and the Join");
	check(m.join_at >= 0, "happy: the guest joined again");
	const int32_t r1 = sgr_respawn_ms(0), r3 = sgr_respawn_ms(2);
	/* the driver sees the commit one frame after the screen took it */
	check(r1 >= 3950 && r1 <= 4050 && r3 >= 3950 && r3 <= 4050,
		  "happy: both measured respawns reported (~4 s)");
	check(sgr_respawn_ms(1) < 0, "happy: press 2 is not a measured respawn");
	check(m.shots_frames > 0, "happy: the auto_screenshot burst ran");
	check(m.finals == 1, "happy: exactly one final row");
	check(strstr(m.last_row, "\"verdict\":\"ok\"") != NULL,
		  "happy: the final row says ok");
	check(strstr(m.last_row, "\"presses\":3") && strstr(m.last_row, "\"respawns\":2"),
		  "happy: 3 presses, 2 measured respawns on the final row");
	/* SGR-FAR-PRESS2 */
	check(m.far_requests == 1, "happy: the far respawn target is asked for "
		  "exactly once");
	check(m.far_requests == 1 && m.lethals_before_far == 1
		  && m.lethal_requests == 2,
		  "happy: it is asked for after the first lethal and before the "
		  "second (KILL2)");
	check(m.far_pending_at_lethal2, "happy: the second lethal is asked for "
		  "only once the server armed the far target");
	check(m.o.srv.far_state == SGR_FAR_STATE_USED && !m.far_pending_at_press3,
		  "happy: press 2 used the far target; it is not armed for press 3");
	check(strstr(m.last_row, "\"far\":{\"req\":2,\"answer\":5,\"state\":2,"
		  "\"used\":1,\"x\":2056,\"z\":-24}") != NULL,
		  "happy: the rows report the far target column and that it was "
		  "used");
	return 0;
}

static int case_stuck(void) {
	struct model m;
	model_init(&m);
	m.alive_after[0] = -1;
	m.fail_after = 30000;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "respawn1_failed"),
		  "stuck: LOADING_FAILED at 30 s names respawn1_failed");
	check(m.click_edges == 1 && m.click_edges_after_fail == 0,
		  "stuck: Respawn is pressed ONCE and never again");
	check(m.down_edges == 0 && m.leave_at < 0,
		  "stuck: Leave game is never pressed during the first wait");
	check(sgr_respawn_ms(0) < 0, "stuck: no respawn time reported");
	check(strstr(m.last_row, "\"timeouts\":1") != NULL,
		  "stuck: the server's LOADING timeout is on the final row");
	return 0;
}

static int case_stuck_silent(void) {
	struct model m;
	model_init(&m);
	m.alive_after[0] = -1;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "respawn1_stuck"),
		  "stuck_silent: no answer at all names respawn1_stuck");
	check(m.click_edges == 1, "stuck_silent: one press");
	const char* t = strstr(m.last_row, "\"t_loading\":[");
	const int t_load = t ? atoi(t + 13) : -1;
	check(t_load >= 150 && t_load <= 250,
		  "stuck_silent: the LOADING reply time is reported");
	return 0;
}

static int case_slow(void) {
	struct model m;
	model_init(&m);
	m.alive_after[0] = 32000;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "respawn1_slow"),
		  "slow: alive after the 30 s bound is respawn1_slow");
	check(sgr_respawn_ms(0) >= 31950 && sgr_respawn_ms(0) <= 32050,
		  "slow: the seconds are reported");
	return 0;
}

static int case_missed(void) {
	struct model m;
	model_init(&m);
	m.alive_after[1] = 300; /* LOADING for 100 ms only */
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "leave_window_missed"),
		  "missed: a respawn faster than the Leave is leave_window_missed");
	/* SGR-FAR-PRESS2: that verdict is for a press 2 AT the far target */
	check(m.far_requests == 1 && m.o.srv.far_state == SGR_FAR_STATE_USED
		  && strstr(m.last_row, "\"used\":1") != NULL,
		  "missed: the missed press 2 was at the far target (reported used)");
	/* armed but press 2's plan did not use it, respawn fast */
	model_init(&m);
	m.far_never_used = true;
	m.alive_after[1] = 300;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "far2_not_used"),
		  "missed: a fast press 2 that did not use the far target is "
		  "far2_not_used");
	check(m.down_edges == 0 && m.leave_at < 0 && m.join_at < 0,
		  "missed: far2_not_used (fast): no Leave, no Join");
	/* armed but not used, respawn stays LOADING: no Leave either */
	model_init(&m);
	m.far_never_used = true;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "far2_not_used"),
		  "missed: a LOADING press 2 that did not use the far target is "
		  "far2_not_used");
	check(m.down_edges == 0 && m.leave_at < 0 && m.join_at < 0,
		  "missed: far2_not_used (LOADING): no Leave, no Join, never a PASS");
	check(strstr(m.last_row, "\"state\":1,\"used\":0") != NULL,
		  "missed: the final row reports the far target still pending");
	return 0;
}

static int case_rejoin_alive(void) {
	struct model m;
	model_init(&m);
	m.rejoin_alive = true;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "rejoin_landed_alive"),
		  "rejoin_alive: a rejoin that is not dead is named");
	return 0;
}

static int case_refused(void) {
	struct model m;
	model_init(&m);
	m.lethal_answer = SGR_LETHAL_REFUSED_DIM;
	run(&m);
	check(sgr_fail_code() && !strcmp(sgr_fail_code(), "lethal1_refused_dim"),
		  "refused: the server's refusal is the verdict");
	check(m.click_edges == 0, "refused: nothing pressed");
	/* SGR-FAR-PRESS2: the server refuses the far target */
	static const struct {
		enum sgr_lethal_result answer;
		const char* code;
	} far[] = {
		{SGR_FAR_REFUSED_LOADED, "far2_refused_loaded"},
		{SGR_FAR_REFUSED_ON_DISK, "far2_refused_on_disk"},
		{SGR_FAR_REFUSED_UNKNOWN, "far2_refused_disk_unknown"},
		{SGR_FAR_REFUSED_DIM, "far2_refused_dim"},
		{SGR_FAR_REFUSED_BED, "far2_refused_bed"},
		{SGR_FAR_REFUSED_STATE, "far2_refused_state"},
		{SGR_LETHAL_APPLIED, "far2_answer_invalid"},
	};
	for(unsigned i = 0; i < sizeof far / sizeof far[0]; i++) {
		model_init(&m);
		m.far_answer = far[i].answer;
		run(&m);
		if(!(sgr_fail_code() && !strcmp(sgr_fail_code(), far[i].code)))
			fprintf(stderr, "far refusal %u: verdict %s, want %s\n", i,
					sgr_fail_code() ? sgr_fail_code() : "ok", far[i].code);
		check(sgr_fail_code() && !strcmp(sgr_fail_code(), far[i].code),
			  "refused: a refused far target is a named setup failure");
		check(m.far_requests == 1 && m.lethal_requests == 1,
			  "refused: far asked once; the second lethal is never asked for");
		check(m.click_edges == 1 && m.down_edges == 0 && m.leave_at < 0,
			  "refused: only press 1 was ever pressed (no press 2, no Leave)");
	}
	return 0;
}

static int case_rows(void) {
	struct model m;
	model_init(&m);
	struct sgr_config cfg = {.run_id_len = 12};
	sgr_arm_config(&cfg);
	struct sgr_actions a = {0};
	unsigned finals = 0, rows = 0;
	for(unsigned i = 0; i < 12500 && !sgr_finished(); i++) {
		model_tick(&m, a.suppress_autojoin);
		sgr_frame(&m.o, &a);
		model_apply(&m, &a);
		if(a.row) {
			rows++;
			const size_t n = strlen(a.row);
			check(!strncmp(a.row, "{\"event\":\"guest_respawn\",\"v\":1,", 31)
				  && a.row[n - 1] == '}', "rows: one guest_respawn object");
			if(strstr(a.row, "\"verdict\""))
				finals++;
			/* refuse every third offer: the same row comes back */
			sgr_row_sent(i % 3 != 0);
		}
		m.now += 16;
	}
	check(rows > 40, "rows: one row a second and per step");
	check(finals >= 1 && sgr_finished(), "rows: the final row went out");
	return 0;
}

/* Astra r1 (97c7535a1): Leave only counts while press 2 is still LOADING. */
static int case_ended_before_leave(void) {
	struct model m;
	model_init(&m);
	m.alive_after[1] = -1;
	m.fail_press = 1;
	m.fail_after = 800; /* LOADING at 200 ms; Leave select from ~700 ms */
	run(&m);
	check(sgr_fail_code()
		  && !strcmp(sgr_fail_code(), "respawn2_ended_before_leave"),
		  "ended_before_leave: press 2 ended before Leave committed -> "
		  "respawn2_ended_before_leave");
	check(m.leave_at < 0, "ended_before_leave: Leave game never committed");
	check(m.join_at < 0, "ended_before_leave: no Join, no press 3");
	return 0;
}

int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "";
	int rc;
	if(!strcmp(which, "dormant")) rc = case_dormant();
	else if(!strcmp(which, "happy")) rc = case_happy();
	else if(!strcmp(which, "stuck")) rc = case_stuck();
	else if(!strcmp(which, "stuck_silent")) rc = case_stuck_silent();
	else if(!strcmp(which, "slow")) rc = case_slow();
	else if(!strcmp(which, "missed")) rc = case_missed();
	else if(!strcmp(which, "rejoin_alive")) rc = case_rejoin_alive();
	else if(!strcmp(which, "refused")) rc = case_refused();
	else if(!strcmp(which, "rows")) rc = case_rows();
	else if(!strcmp(which, "ended_before_leave"))
		rc = case_ended_before_leave();
	else {
		fprintf(stderr, "usage: %s dormant|happy|stuck|stuck_silent|slow|"
				"missed|rejoin_alive|refused|rows|ended_before_leave\n", argv[0]);
		return 2;
	}
	if(rc || failures) {
		fprintf(stderr, "test_split_guest_respawn_script %s: %d failure(s)\n",
				which, failures);
		return 1;
	}
	printf("PASS test_split_guest_respawn_script %s\n", which);
	return 0;
}
