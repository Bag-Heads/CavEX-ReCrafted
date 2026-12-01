#include "power_quit.h"

void power_quit_request(struct power_quit* q, unsigned requests, uint64_t now_ms,
	bool exit_pending) {
	if(!requests) return;
	if(!q->active && !q->ready) {
		*q = (struct power_quit){.active = true, .started_ms = now_ms,
			.destination = POWER_QUIT_LOADER};
	}
	if(q->active && exit_pending) q->exit_started = true;
	if(requests & (POWER_QUIT_CONSOLE | POWER_QUIT_REMOTE))
		q->destination = POWER_QUIT_OFF;
}

void power_quit_cancel(struct power_quit* q) {
	q->active = q->ready = false;
	q->destination = POWER_QUIT_NONE;
}

enum power_quit_action power_quit_step(struct power_quit* q, uint64_t now_ms,
	const struct power_quit_input* in) {
	if(!q->active) return POWER_QUIT_WAIT;
	/* This bounds preparation, before the process teardown and its joins. */
	if(now_ms - q->started_ms >= UINT64_C(30000)) {
		power_quit_cancel(q);
		return POWER_QUIT_TIMED_OUT;
	}
	if(in->outcome == POWER_QUIT_PENDING) q->exit_started = true;
	if(q->exit_started && (in->outcome == POWER_QUIT_REFUSED
		|| in->outcome == POWER_QUIT_CANCELLED)) {
		power_quit_cancel(q);
		return POWER_QUIT_STOPPED;
	}
	if(in->importing) {
		if(q->import_cancelled) return POWER_QUIT_WAIT;
		q->import_cancelled = true;
		return POWER_QUIT_CANCEL_IMPORT;
	}
	if(q->exit_started) {
		if(in->outcome != POWER_QUIT_SAVED || in->remote)
			return POWER_QUIT_WAIT;
	} else if(in->remote || (in->world_loaded && !in->loading)) {
		q->exit_started = true;
		return POWER_QUIT_BEGIN_EXIT;
	} else if(in->loading) {
		return POWER_QUIT_WAIT;
	}
	q->active = false;
	q->ready = true;
	return POWER_QUIT_READY;
}
