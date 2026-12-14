/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX. GPLv3 (inherited).
*/

/* RESPAWN-TIMING (0.1.2): the respawn timing record and its row. Kept apart
 * from client_session.h so the emit step (respawn_timing_offer.h) can be
 * tested against the real telemetry ring without the session code. */
#ifndef GAME_RESPAWN_TIMING_RECORD_H
#define GAME_RESPAWN_TIMING_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "../platform/time.h"

/* One local respawn's timing, from the accepted Respawn press to the READY
 * sent and to alive (the respawn's GAMEPLAY_READY), in ms and in main-loop
 * frames. The records live OUTSIDE the sessions, one per owner
 * (gstate.respawn_timing[0 host, 1 guest]), so binding a new guest session
 * never touches one; the store is reset only at process start. A COMPLETED
 * record is immutable until telemetry takes it: every writer checks `done`
 * first, and a press while it waits is dropped and counted
 * (gstate.respawn_timing_dropped[owner]). An UNFINISHED record is dropped at
 * the session's lifecycle boundaries (leave/unbind/world reset, a failed
 * LOADING) and is never emitted. main.c emits each completed record once as
 * the ungraded "respawn_timing" row (respawn_timing_offer.h).
 *
 * Frames (Astra r1 #2): the frame counter is the index of the CURRENT
 * main-loop frame and advances at the loop tail
 * (client_session_respawn_timing_frame). press_frame is the index of the
 * frame the press happened in (stamped at that frame's tail, before the
 * advance). ready_frames / alive_frames = the number of main-loop frames
 * that began after the press frame, up to and including the frame in which
 * READY was sent / the respawn became alive: READY on the frame right after
 * the press is 1, never 0; 0 only if it happened in the press frame itself.
 * Frames that never reach the loop tail (main.c's portal-notice frames, which
 * do no RPC or world work) are not counted. */
struct client_respawn_timing {
	bool armed, frame_set, ready_seen, done, hint_had, hint_matched;
	ptime_t press;
	uint32_t press_frame;
	uint32_t ready_ms, ready_frames, alive_ms, alive_frames;
};

/* Writes the row (returns its length, 0 if it does not fit). */
static inline size_t client_session_respawn_timing_format(char* out, size_t size,
	unsigned owner, const struct client_respawn_timing* t) {
	if(!out || !size || !t) return 0;
	int n = snprintf(out, size,
		"{\"event\":\"respawn_timing\",\"v\":1,\"owner\":%u,"
		"\"press_to_ready_ms\":%u,\"press_to_ready_frames\":%u,"
		"\"press_to_alive_ms\":%u,\"press_to_alive_frames\":%u}",
		owner, (unsigned)t->ready_ms, (unsigned)t->ready_frames,
		(unsigned)t->alive_ms, (unsigned)t->alive_frames);
	return n > 0 && (size_t)n < size ? (size_t)n : 0;
}

#endif
