/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* VEHICLE-CART-REFUSE diagnostic store; see ride_refuse_diag.h. */
#include "ride_refuse_diag.h"

#include <stdio.h>
#include <string.h>

static const char* const s_reason_names[RRF_COUNT] = {
	[RRF_NONE] = "none",
	[RRF_STALE_EPOCH] = "stale_epoch",
	[RRF_BODY_NOT_READY] = "body_not_ready",
	[RRF_GUEST_NOT_PLAYING] = "guest_not_playing",
	[RRF_ACTOR_SLEEPING] = "actor_sleeping",
	[RRF_ACTOR_DEAD] = "actor_dead",
	[RRF_ACTOR_RESPAWNING] = "actor_respawning",
	[RRF_ACTOR_RECOVERING] = "actor_recovering",
	[RRF_TARGET_MISSING] = "target_missing",
	[RRF_NOT_RIDEABLE] = "not_rideable",
	[RRF_INVENTORY_OPEN] = "inventory_open",
	[RRF_WRONG_WORLD] = "wrong_world",
	[RRF_OUT_OF_REACH] = "out_of_reach",
	[RRF_NO_LINE_OF_SIGHT] = "no_line_of_sight",
	[RRF_OCCUPIED_BY_OTHER] = "occupied_by_other",
	[RRF_ALREADY_RIDING] = "already_riding",
	[RRF_DISMOUNT_NOT_OCCUPIED] = "dismount_not_occupied",
	[RRF_DISMOUNT_OTHER_RIDER] = "dismount_other_rider",
	[RRF_WORLD_SWITCH] = "world_switch",
	[RRF_INPUT_HANDOFF] = "input_handoff",
	[RRF_SERVER_BARRIER] = "server_barrier",
	[RRF_TARGET_DYING] = "target_dying",
};

static struct {
	/* SPSC ring: the server thread advances tail, main advances head. */
	struct ride_refuse_rec ring[RIDE_REFUSE_RING];
	uint32_t head, tail;
	/* server-thread only */
	uint32_t seq, lost, tokens;
	uint64_t refill_tick;
	uint64_t clock;   /* last tick seen: the clock never runs backwards */
	bool primed;
	uint32_t dismount_vehicle;
	uint8_t dismount_who;
	uint64_t dismount_tick;
	bool dismounted;
	/* relaxed atomics: written by the server, read by tests */
	uint32_t count[RRF_COUNT];
	struct ride_refuse_rec last;
	bool has_last;
} s_rr;

const char* ride_refuse_reason_name(unsigned reason) {
	return reason < RRF_COUNT && s_reason_names[reason]
		? s_reason_names[reason]
		: "unknown";
}

static uint64_t rr_clock(uint64_t now_tick) {
	if(now_tick < s_rr.clock)
		now_tick = s_rr.clock;
	s_rr.clock = now_tick;
	return now_tick;
}

void ride_refuse_world_open(void) {
	s_rr.dismounted = false;
	s_rr.dismount_vehicle = 0;
	s_rr.dismount_who = 0;
	s_rr.dismount_tick = 0;
	s_rr.primed = false; /* the next note refills the bucket */
}

void ride_refuse_note_dismount(uint32_t vehicle_id, uint8_t who,
	uint64_t now_tick) {
	now_tick = rr_clock(now_tick);
	s_rr.dismount_vehicle = vehicle_id;
	s_rr.dismount_who = who;
	s_rr.dismount_tick = now_tick;
	s_rr.dismounted = true;
}

void ride_refuse_note(const struct ride_refuse_rec* in, uint64_t now_tick) {
	if(!in)
		return;
	struct ride_refuse_rec r = *in;
	now_tick = rr_clock(now_tick);
	unsigned reason = r.reason < RRF_COUNT ? r.reason : RRF_NONE;
	__atomic_fetch_add(&s_rr.count[reason], 1u, __ATOMIC_RELAXED);
	r.seq = ++s_rr.seq;
	r.tick = now_tick;
	if(s_rr.dismounted) {
		r.last_dismount_vehicle = s_rr.dismount_vehicle;
		r.last_dismount_actor = s_rr.dismount_who;
		r.since_dismount = now_tick >= s_rr.dismount_tick
			? (int64_t)(now_tick - s_rr.dismount_tick)
			: -1;
	} else {
		r.last_dismount_vehicle = 0;
		r.last_dismount_actor = RRW_NONE;
		r.since_dismount = -1;
	}
	/* token bucket on server ticks (a paused world refills nothing) */
	if(!s_rr.primed) {
		s_rr.primed = true;
		s_rr.tokens = RIDE_REFUSE_BURST;
		s_rr.refill_tick = now_tick;
	} else if(now_tick > s_rr.refill_tick) {
		uint64_t gained = (now_tick - s_rr.refill_tick) / RIDE_REFUSE_REFILL_TICKS;
		if(gained) {
			s_rr.refill_tick += gained * RIDE_REFUSE_REFILL_TICKS;
			uint64_t t = s_rr.tokens + gained;
			s_rr.tokens = t > RIDE_REFUSE_BURST ? RIDE_REFUSE_BURST : (uint32_t)t;
		}
	}
	r.lost = s_rr.lost;
	s_rr.last = r;
	__atomic_store_n(&s_rr.has_last, true, __ATOMIC_RELEASE);
	uint32_t head = __atomic_load_n(&s_rr.head, __ATOMIC_ACQUIRE);
	if(!s_rr.tokens || s_rr.tail - head >= RIDE_REFUSE_RING) {
		s_rr.lost++;
		return;
	}
	s_rr.tokens--;
	s_rr.ring[s_rr.tail % RIDE_REFUSE_RING] = r;
	__atomic_store_n(&s_rr.tail, s_rr.tail + 1u, __ATOMIC_RELEASE);
}

bool ride_refuse_pop(struct ride_refuse_rec* out) {
	uint32_t head = __atomic_load_n(&s_rr.head, __ATOMIC_RELAXED);
	if(head == __atomic_load_n(&s_rr.tail, __ATOMIC_ACQUIRE))
		return false;
	if(out)
		*out = s_rr.ring[head % RIDE_REFUSE_RING];
	__atomic_store_n(&s_rr.head, head + 1u, __ATOMIC_RELEASE);
	return true;
}

static const char* who_name(uint8_t who) {
	switch(who) {
		case RRW_HOST: return "host";
		case RRW_GUEST: return "guest";
		case RRW_OTHER: return "other";
		default: return "none";
	}
}

static const char* kind_name(uint8_t kind) {
	switch(kind) {
		case RRK_CART: return "cart";
		case RRK_BOAT: return "boat";
		case RRK_PIG: return "pig";
		default: return "none";
	}
}

size_t ride_refuse_format(char* buf, size_t size, uint64_t up_ms,
	const struct ride_refuse_rec* r) {
	if(!buf || !size || !r)
		return 0;
	int n = snprintf(buf, size,
		"{\"event\":\"ride_refuse\",\"v\":1,\"up_ms\":%llu,\"seq\":%u,"
		"\"lost\":%u,\"tick\":%llu,\"reason\":\"%s\",\"verb\":\"%s\","
		"\"actor\":\"%s\",\"kind\":\"%s\",\"vehicle\":%u,\"occupied\":%s,"
		"\"rider\":%u,\"rider_actor\":\"%s\",\"desired\":%s,"
		"\"dist2\":%.3f,\"reach2\":36,\"epoch\":%u,\"req_seq\":%u,"
		"\"since_dismount\":%lld,\"dismount_vehicle\":%u,"
		"\"dismount_actor\":\"%s\"}",
		(unsigned long long)up_ms, (unsigned)r->seq, (unsigned)r->lost,
		(unsigned long long)r->tick, ride_refuse_reason_name(r->reason),
		r->verb == RRV_ENTITY_USE ? "entity_use" : "ride_intent",
		who_name(r->actor), kind_name(r->kind), (unsigned)r->vehicle_id,
		r->occupied ? "true" : "false", (unsigned)r->rider_id,
		who_name(r->rider_actor), r->desired ? "true" : "false",
		(double)r->dist2, (unsigned)r->req_epoch, (unsigned)r->req_seq,
		(long long)r->since_dismount, (unsigned)r->last_dismount_vehicle,
		who_name(r->last_dismount_actor));
	return n < 0 ? 0 : (size_t)n;
}

uint32_t ride_refuse_count(unsigned reason) {
	return reason < RRF_COUNT
		? __atomic_load_n(&s_rr.count[reason], __ATOMIC_RELAXED)
		: 0;
}

uint32_t ride_refuse_total(void) {
	uint32_t total = 0;
	for(unsigned k = 0; k < RRF_COUNT; k++)
		total += ride_refuse_count(k);
	return total;
}

bool ride_refuse_last(struct ride_refuse_rec* out) {
	if(!__atomic_load_n(&s_rr.has_last, __ATOMIC_ACQUIRE))
		return false;
	if(out)
		*out = s_rr.last;
	return true;
}

void ride_refuse_reset(void) {
	memset(&s_rr, 0, sizeof s_rr);
}
