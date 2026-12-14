/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Deterministic RED->GREEN regression tests for update_check_net.c:
	  T1: update_apply_poll() must never publish a terminal state (ERR_*,
	      DONE_RESTART, CANCELLED) until h->done == true and the worker is
	      reaped into APPLY_PHASE_IDLE (so Retry/Later/Restart never race
	      with finish: cleanup).
	  T2: update_check_net_shutdown() returns false if an active worker had
	      to be abandoned past UPDATE_NET_SHUTDOWN_WAIT_MS (preventing Wii
	      self-restart from overwriting MEM1 under a live thread), and true
	      when shutdown completes cleanly with no abandoned workers.
*/

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/update_check_net.h"
#include "platform/thread.h"
#include "platform/time.h"

static bool state_is_terminal(enum update_apply_state st) {
	switch(st) {
		case UPDATE_APPLY_IDLE:
		case UPDATE_APPLY_DOWNLOADING:
		case UPDATE_APPLY_VERIFYING:
		case UPDATE_APPLY_INSTALLING:
			return false;
		case UPDATE_APPLY_DONE_RESTART:
		case UPDATE_APPLY_CANCELLED:
		case UPDATE_APPLY_ERR_NET:
		case UPDATE_APPLY_ERR_HASH:
		case UPDATE_APPLY_ERR_SIG:
		case UPDATE_APPLY_ERR_IO:
		case UPDATE_APPLY_ERR_UNAVAILABLE:
			return true;
	}
	return true;
}

static struct update_manifest make_fast_fail_manifest(void) {
	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "9.9.9");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:1/boot.dol");
	/* Non-hex SHA-256 passes update_apply_start_manifest() and causes the
	 * worker to set UPDATE_APPLY_ERR_HASH and jump straight to finish: with
	 * zero network or filesystem I/O. */
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "not-valid-hex");
	m.dol_size = 65536u;
	return m;
}

static void test_poll_holds_terminal_until_worker_reaped(void) {
	assert(update_check_net_shutdown());
	update_apply_set_home_dir_for_test(".");
	/* Hold worker inside finish: after setting UPDATE_APPLY_ERR_HASH and
	 * before setting h->done = true. */
	update_apply_set_finish_delay_ms_for_test(250u);

	struct update_manifest m = make_fast_fail_manifest();
	assert(update_apply_start_manifest(&m));
	assert(!update_apply_is_idle());

	unsigned non_idle_polls = 0;
	ptime_t deadline = time_add_ms(time_get(), 5000u);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		bool idle = update_apply_is_idle();
		enum update_apply_state st = update_apply_status(NULL);
		if(!idle) {
			non_idle_polls++;
			if(state_is_terminal(st)) {
				fprintf(stderr,
						"FAIL T1: published terminal state %d while "
						"!update_apply_is_idle() (poll #%u)!\n",
						(int)st, non_idle_polls);
				update_apply_set_finish_delay_ms_for_test(0u);
				(void)update_check_net_shutdown();
				exit(1);
			}
		} else {
			assert(st == UPDATE_APPLY_ERR_HASH);
			break;
		}
		assert(!time_reached(time_get(), deadline));
		thread_msleep(5);
	}

	assert(non_idle_polls >= 5u);
	assert(update_apply_is_idle());
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_HASH);

	/* Immediate retry on the very tick terminal state becomes visible MUST
	 * succeed cleanly because the worker was already reaped into IDLE. */
	update_apply_set_finish_delay_ms_for_test(0u);
	assert(update_apply_start_manifest(&m));
	deadline = time_add_ms(time_get(), 3000u);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		assert(!time_reached(time_get(), deadline));
		thread_msleep(5);
	}
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_HASH);
	assert(update_check_net_shutdown());
	printf("PASS T1: terminal state held across %u busy polls until reaped idle; immediate retry succeeded\n",
		   non_idle_polls);
}

static void test_shutdown_returns_false_on_abandoned_worker(void) {
	assert(update_check_net_shutdown());
	update_apply_set_home_dir_for_test(".");
	/* Sleep well beyond UPDATE_NET_SHUTDOWN_WAIT_MS (600 ms) so shutdown
	 * deterministically abandons the worker even under -j4 CPU load. */
	update_apply_set_finish_delay_ms_for_test(1400u);

	struct update_manifest m = make_fast_fail_manifest();
	assert(update_apply_start_manifest(&m));
	assert(!update_apply_is_idle());

	bool clean = update_check_net_shutdown();
	update_apply_set_finish_delay_ms_for_test(0u);
	if(clean) {
		fprintf(stderr,
				"FAIL T2: update_check_net_shutdown() returned true despite "
				"abandoning an active worker!\n");
		exit(1);
	}

	/* Allow the abandoned worker to finish its sleep and drop its last ref
	 * before process exit so ASan/LSan reports zero leaks. */
	thread_msleep(1150);
	assert(update_check_net_shutdown());
	printf("PASS T2: update_check_net_shutdown() returned false on abandoned worker, true when clean\n");
}

int main(void) {
	test_poll_holds_terminal_until_worker_reaped();
	test_shutdown_returns_false_on_abandoned_worker();
	printf("ALL test_update_apply_race PASSED\n");
	return 0;
}
