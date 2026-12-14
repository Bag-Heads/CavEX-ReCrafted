/*
	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

#ifndef WII_NET_SOCKET_TRACE_H
#define WII_NET_SOCKET_TRACE_H

#include <stdbool.h>
#include <stdint.h>

/* Per-socket lock-free trace reservation state for Wii IOS sockets
 * (Code Review 2026-12-11 finding 7). Each active IOS socket fd owns its own
 * recv (first 3) and send (first 1) trace quota so concurrent ping probes and
 * the gameplay connection never race on shared static counters or steal/
 * duplicate each other's first-send / first-three-recv diagnostics.
 *
 * Uses only 32-bit lock-free GCC atomics (safe on PPC32 / Broadway without
 * libatomic and immune to single-core cooperative priority inversion). */

#define WII_NET_TRACE_SLOTS 32u
#define WII_NET_TRACE_RECV_MAX 3u
#define WII_NET_TRACE_SEND_MAX 1u

struct wii_net_trace_table {
	uint32_t recv_logged[WII_NET_TRACE_SLOTS];
	uint32_t send_logged[WII_NET_TRACE_SLOTS];
	uint32_t overflow_recv_logged;
	uint32_t overflow_send_logged;
};

static inline void wii_net_trace_reset_socket(struct wii_net_trace_table* tbl,
											  int32_t sock) {
	if(sock >= 0 && (uint32_t)sock < WII_NET_TRACE_SLOTS) {
		__atomic_store_n(&tbl->recv_logged[(uint32_t)sock], 0u,
						 __ATOMIC_RELEASE);
		__atomic_store_n(&tbl->send_logged[(uint32_t)sock], 0u,
						 __ATOMIC_RELEASE);
	}
}

static inline uint32_t wii_net_trace_reserve_slot(uint32_t* counter,
												  uint32_t limit) {
	uint32_t cur = __atomic_load_n(counter, __ATOMIC_RELAXED);
	while(cur < limit) {
		if(__atomic_compare_exchange_n(counter, &cur, cur + 1u, false,
									   __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			return cur + 1u;
	}
	return 0u;
}

/* Atomically reserve a 1-based recv trace sequence number (1..3) for `sock`,
 * or 0 if this socket's recv trace quota is exhausted. Caller logs the
 * returned value directly rather than re-reading shared state. */
static inline uint32_t wii_net_trace_reserve_recv(
	struct wii_net_trace_table* tbl, int32_t sock) {
	uint32_t* slot = (sock >= 0 && (uint32_t)sock < WII_NET_TRACE_SLOTS)
		? &tbl->recv_logged[(uint32_t)sock]
		: &tbl->overflow_recv_logged;
	return wii_net_trace_reserve_slot(slot, WII_NET_TRACE_RECV_MAX);
}

/* Atomically reserve the first-send trace slot (1) for `sock`, or 0 if
 * already logged for this socket. */
static inline uint32_t wii_net_trace_reserve_send(
	struct wii_net_trace_table* tbl, int32_t sock) {
	uint32_t* slot = (sock >= 0 && (uint32_t)sock < WII_NET_TRACE_SLOTS)
		? &tbl->send_logged[(uint32_t)sock]
		: &tbl->overflow_send_logged;
	return wii_net_trace_reserve_slot(slot, WII_NET_TRACE_SEND_MAX);
}

#endif
