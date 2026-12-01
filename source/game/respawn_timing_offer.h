/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX. GPLv3 (inherited).
*/

/* RESPAWN-TIMING (0.1.2): the emit step main.c runs once per frame for each
 * owner's record. Header-only so test_hw_telemetry drives this exact code
 * against the real telemetry ring. */
#ifndef GAME_RESPAWN_TIMING_OFFER_H
#define GAME_RESPAWN_TIMING_OFFER_H

#include <stdbool.h>
#include <stdio.h>

#include "../platform/hw_telemetry.h"
#include "respawn_timing_record.h"

/* Offers one COMPLETED record as the ungraded "respawn_timing" row. The
 * record is a lossless retrying producer: it goes through
 * hw_telemetry_emit_observer_retry, so a refused attempt is counted as
 * deferred (hw_telemetry_observer_deferred_count), never as a ring drop
 * (tel_drop, which heartbeat grading reads), and the record is left exactly
 * as it was for the next frame. The record is cleared (handed out, once)
 * only after an admitted emit, after the one stderr line when telemetry is
 * off, or when the row cannot be formatted. Returns true when it was handed
 * out; false when there was nothing to offer or the emit was refused. */
static inline bool respawn_timing_offer_record(unsigned owner,
	struct client_respawn_timing* t) {
	if(!t || !t->armed || !t->done) return false;
	char line[256];
	size_t n = client_session_respawn_timing_format(line, sizeof line, owner, t);
	if(n && hw_telemetry_active()) {
		if(!hw_telemetry_emit_observer_retry(line))
			return false; /* deferred: the record stays, retried next frame */
	} else if(n) {
		fprintf(stderr, "%s\n", line);
	}
	*t = (struct client_respawn_timing){0};
	return true;
}

#endif
