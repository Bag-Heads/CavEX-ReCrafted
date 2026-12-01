/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* VEHICLE-CART-REFUSE: one bounded diagnostic row per ride/mount refusal.
 *
 * The local server's ride handlers (host and split-screen guest cart
 * SRPC_MINECART_RIDE_INTENT, boat/pig SRPC_ENTITY_USE) call
 * ride_refuse_note() on each refusal branch, naming the branch. Diagnostic
 * only: nothing here is read by any decision, and nothing is written on an
 * accepted ride. The server thread produces, main consumes (single
 * producer, single consumer ring); main formats one "ride_refuse" row into
 * the HW_DIAG_RIDE telemetry mailbox (stderr when telemetry is off).
 *
 * Bounded: a ring of RIDE_REFUSE_RING records and a token bucket of
 * RIDE_REFUSE_BURST rows refilled one per RIDE_REFUSE_REFILL_TICKS server
 * ticks; anything over is counted in `lost` (carried on the next row). The
 * per-reason totals count every refusal, rate-limited or not. */
#ifndef NETWORK_RIDE_REFUSE_DIAG_H
#define NETWORK_RIDE_REFUSE_DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ride_refuse_reason {
	RRF_NONE = 0,
	RRF_STALE_EPOCH,        /* zero/foreign correlation pair, or host ack pending */
	RRF_BODY_NOT_READY,     /* !has_pos || !finished_loading */
	RRF_GUEST_NOT_PLAYING,  /* no guest body or guest gameplay off */
	RRF_ACTOR_SLEEPING,
	RRF_ACTOR_DEAD,
	RRF_ACTOR_RESPAWNING,
	RRF_ACTOR_RECOVERING,   /* residency recovery barrier holds the body */
	RRF_TARGET_MISSING,     /* no such entity in the actor's world, or not a vehicle */
	RRF_NOT_RIDEABLE,       /* chest/furnace cart */
	RRF_INVENTORY_OPEN,
	RRF_WRONG_WORLD,        /* interaction gate: target not in the actor's world */
	RRF_OUT_OF_REACH,       /* interaction gate: dist2 >= 36 */
	RRF_NO_LINE_OF_SIGHT,   /* interaction gate: in reach, ray blocked */
	RRF_OCCUPIED_BY_OTHER,  /* mount: another rider holds it */
	RRF_ALREADY_RIDING,     /* mount: already this actor's (idempotent) */
	RRF_DISMOUNT_NOT_OCCUPIED,
	RRF_DISMOUNT_OTHER_RIDER,
	/* round 2: dispatch barriers before the ride handlers, and a dying target */
	RRF_WORLD_SWITCH,       /* a world switch is in progress */
	RRF_INPUT_HANDOFF,      /* input handoff pending / actor inert in a transfer */
	RRF_SERVER_BARRIER,     /* any other dispatch barrier (death-world evict) */
	RRF_TARGET_DYING,       /* a dying / blast-pending saddled pig */
	RRF_COUNT
};
enum ride_refuse_kind { RRK_NONE = 0, RRK_CART, RRK_BOAT, RRK_PIG };
enum ride_refuse_who { RRW_NONE = 0, RRW_HOST, RRW_GUEST, RRW_OTHER };
enum ride_refuse_verb { RRV_RIDE_INTENT = 0, RRV_ENTITY_USE };

#define RIDE_REFUSE_RING 4u
#define RIDE_REFUSE_BURST 4u
#define RIDE_REFUSE_REFILL_TICKS 100u /* 5 s of server ticks per refilled row */

struct ride_refuse_rec {
	uint32_t seq;             /* refusals noted since reset (all, incl. lost) */
	uint32_t lost;            /* rows not queued (bucket empty / ring full) */
	uint64_t tick;            /* server world tick of the refusal */
	uint32_t vehicle_id;      /* the request's target id when no entity */
	uint32_t rider_id;        /* recorded occupant wire id, 0 = none */
	uint32_t req_epoch, req_seq; /* cart intent correlation (0 for entity use) */
	uint32_t last_dismount_vehicle; /* 0 = no dismount since reset */
	int64_t since_dismount;   /* ticks since that dismount, -1 = none */
	float dist2;              /* actor eye-basis to vehicle, -1 = unknown */
	uint8_t reason, kind, verb;
	uint8_t actor;            /* RRW_HOST / RRW_GUEST */
	uint8_t rider_actor;      /* RRW_* of the recorded rider */
	uint8_t last_dismount_actor; /* RRW_* */
	bool occupied, desired;
};

/* Server thread. `r->seq`, `lost`, `since_dismount`, `last_dismount_*` are
 * filled here; the caller fills the rest. `now_tick` is a MONOTONIC tick
 * (server_local passes 50 ms ticks of the platform clock, never the
 * world's mutable time); a value below the last one seen is clamped up, so
 * the clock never runs backwards. */
void ride_refuse_note(const struct ride_refuse_rec* r, uint64_t now_tick);
/* Server thread: an accepted dismount (any vehicle) for since_dismount. */
void ride_refuse_note_dismount(uint32_t vehicle_id, uint8_t who,
	uint64_t now_tick);
/* Server thread: a world was opened. Clears the per-world state (the last
 * dismount) and refills the token bucket. */
void ride_refuse_world_open(void);
/* Main thread: the oldest queued row. */
bool ride_refuse_pop(struct ride_refuse_rec* out);
size_t ride_refuse_format(char* buf, size_t size, uint64_t up_ms,
	const struct ride_refuse_rec* r);
const char* ride_refuse_reason_name(unsigned reason);
/* Tests / diagnostics: refusals noted per reason, the last note (rate
 * limit not applied), and a full reset (not thread-safe: quiescent only). */
uint32_t ride_refuse_count(unsigned reason);
uint32_t ride_refuse_total(void);
bool ride_refuse_last(struct ride_refuse_rec* out);
void ride_refuse_reset(void);

#endif
