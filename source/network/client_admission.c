/* Copyright (c) 2026 CaveWii_v2 contributors
 *
 * Split-dims B2 -> A2-T admission, client half. Contract: client_admission.h.
 * Built only on the public payload/registry API (client_world_payload.h,
 * client_world_context.h); nothing here touches client_interface.c's
 * private state. */

#include "client_admission.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../game/client_world_context.h"
#include "../game/game_state.h" /* r2: gstate.players[v].local_player (ring centre) */
#include "../platform/mem2.h"
#include "client_interface.h"
#include "client_world_payload.h"
#include "server_interface.h"
#include "server_transfer.h" /* SERVER_TRANSFER_LANDING_CORE_COLUMNS (holdback) */

#ifdef PLATFORM_WII
#include <malloc.h> /* mallinfo: admit_diag v4 records heap ford/top only */
#include <ogc/system.h>
#endif

/* ---- (1) capacity ---- */

enum cap_state { CAP_FREE = 0, CAP_RESERVED, CAP_COMMITTED };

/* One entry per TICKET. The first ticket of a world (slot + generation)
 * holds its bytes and its context-pool entry; a later ticket for the SAME
 * world -- a second actor entering the world the first is entering or has
 * entered (lane C's host-then-guest into the Nether) -- SHARES it: the
 * world's payload is consumed once however many views show it, so a shared
 * ticket holds no bytes of its own. Releasing the owner while shares remain
 * hands the bytes to one of them. */
struct cap_entry {
	enum cap_state state;
	clin_capacity_ticket ticket;
	unsigned slot;
	uint32_t generation; /* 0 = unknown (legacy reserve: never shared) */
	bool shared;
	struct clin_capacity_need need;
};

#define CAP_ENTRIES (CLIENT_CTX_SLOT_COUNT * 2u)
static struct cap_entry s_cap[CAP_ENTRIES];
static clin_capacity_ticket s_cap_next_ticket = 1;
static clin_capacity_budget_fn s_cap_budget;
/* The server admits only one guest respawn reserve at a time and will not
 * admit another guest while its answer is unresolved. Retain that answer if
 * the server inbox is full; releasing an unknown ticket and saying nothing
 * would make its timed-out request wait for a reply that cannot arrive. */
static struct {
	bool pending;
	uint32_t request_id;
	enum clin_capacity_result result;
	clin_capacity_ticket ticket;
} s_respawn_reply;
/* JOIN-BOUND: Join RESERVE replies the transport refused, kept in order
 * with their grants (see join_reply_offer). */
#define JOIN_REPLY_KEEP 4u
static struct {
	uint32_t request_id;
	enum clin_capacity_result result;
	clin_capacity_ticket ticket;
} s_join_reply[JOIN_REPLY_KEEP];
static unsigned s_join_reply_n;
static uint32_t s_join_reply_lost;


/* C42: what the last reserve decision read (filled with plain stores on the
 * paths that already compute each value; read by handle_capacity). */
static struct hw_admit_diag s_decision;

static void cap_default_budget(struct clin_capacity_budget* out) {
#ifdef PLATFORM_WII
	out->mem1_free = SYS_GetArena1Size();
	size_t carve = mem2_carve_free_bytes();
	/* SIZE_MAX = no carve to measure: do not gate on it (mem2.h). */
	out->mem2_free = carve == SIZE_MAX ? UINT64_MAX : (uint64_t)carve;
#else
	out->mem1_free = UINT64_MAX; /* PC: no fixed heaps to gate on */
	out->mem2_free = UINT64_MAX;
#endif
}

void clin_capacity_set_budget_provider(clin_capacity_budget_fn fn) {
	s_cap_budget = fn;
}

static bool cap_fits(uint64_t free_bytes, uint64_t held, uint64_t margin,
					 uint64_t need) {
	if(free_bytes == UINT64_MAX)
		return true;
	return free_bytes >= margin && free_bytes - margin >= held
		&& free_bytes - margin - held >= need;
}

/* C43 (FABLE-MEMPLAN C.1): the MEM1 a COMMITTED owner ticket's world has
 * already allocated, in exactly the classes its need was computed from
 * (world_local_shared_capacity_mem1_need, world.c; send_capacity and the
 * guest respawn request size it with that function): chunk shells, section
 * dictionary, render-view lists (clin_world_payload_memory.need_class_mem1).
 * Those bytes are no longer in SYS_GetArena1Size (or sit in heap holes it
 * never counted), so charging the full need again counts them twice. COMMIT
 * waits only for the 9-column arrival core (server_transfer.h
 * SERVER_TRANSFER_LANDING_CORE_COLUMNS); the rest of the ring arrives later,
 * so this is measured now, never assumed. Counted only while the slot's
 * CURRENT, non-retiring context is the ticket's world; capped at the
 * ticket's own need (never a credit). RESERVED tickets, shares, legacy
 * generation-0 tickets and another world in the slot subtract nothing. */
static bool cap_resident_memory(const struct cap_entry* e,
								struct clin_world_payload_memory* m) {
	if(e->state != CAP_COMMITTED || e->shared || !e->generation)
		return false;
	const struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), e->slot);
	if(!ctx || ctx->retiring || ctx->server_generation != e->generation)
		return false;
	return clin_world_payload_memory(e->slot, m);
}

static uint64_t cap_resident_mem1(const struct cap_entry* e) {
	struct clin_world_payload_memory m;
	if(!e->need.mem1_bytes || !cap_resident_memory(e, &m))
		return 0;
	return (uint64_t)m.need_class_mem1 < e->need.mem1_bytes
		? (uint64_t)m.need_class_mem1 : e->need.mem1_bytes;
}

/* gross = clin_capacity_held's MEM1 total; net = gross - resident >= 0 (each
 * slot's world is credited once, against the one owner ticket it has). */
static void cap_held1(uint64_t* gross, uint64_t* net, uint64_t* resident) {
	uint64_t g = 0, r = 0;
	uint32_t credited = 0;
	for(unsigned i = 0; i < CAP_ENTRIES; i++) {
		const struct cap_entry* e = &s_cap[i];
		if(e->state == CAP_FREE || e->shared)
			continue;
		g += e->need.mem1_bytes;
		if(e->slot < 32u && !(credited & (1u << e->slot))) {
			uint64_t b = cap_resident_mem1(e);
			if(b) {
				credited |= 1u << e->slot;
				r += b;
			}
		}
	}
	*gross = g;
	*resident = r;
	*net = g - r;
}

/* C45 E2: the host's return to the guest-bound, resident world (the
 * SHARE_RESIDENT branch; guest trips cannot reach it -- the host's view is
 * always the primary slot, so a bound non-primary destination is the
 * guest's) does not charge the host's OWN departing world's still-
 * unallocated remainder: once the return is reserved the source has drained
 * to the host's 3x3 core and may not grow for the host
 * (server_transfer.c source_drain_step, server_transfer_source_stream_allowed;
 * the RESERVE goes out only after SOURCE_DRAINING), and with nobody else in
 * it the world is retired after commit (server_local.c
 * server_local_retire_vacant_world). Its resident bytes are already out of
 * Arena1 (cap_held1 subtracted them). A rollback restores the source ring
 * into that same ticket's own drained bytes; the credit is never stored.
 * Credited only when: not a guest respawn (whose share_resident is its own
 * death world, not the host leaving), the departing world is the primary
 * slot >= 1 (slot 0 is never retired), its current non-retiring context is
 * viewed by the host alone (bound_views == 1: the guest is not in it), it
 * is the generation of exactly one COMMITTED owner ticket and no other
 * ticket (a guest entering it) names the slot. */
static uint64_t cap_departing_credit(unsigned dst_slot, bool respawn,
									 uint8_t* guard) {
	if(respawn) {
		*guard = HW_ADMIT_CREDIT_RESPAWN;
		return 0;
	}
	unsigned p = clin_world_payload_primary_slot();
	if(p == 0 || p == dst_slot || p >= CLIENT_CTX_SLOT_COUNT) {
		*guard = HW_ADMIT_CREDIT_SLOT0;
		return 0;
	}
	const struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), p);
	if(!ctx || ctx->retiring || ctx->bound_views != 1u) {
		*guard = HW_ADMIT_CREDIT_PARTNER;
		return 0;
	}
	const struct cap_entry* owner = NULL;
	for(unsigned i = 0; i < CAP_ENTRIES; i++) {
		const struct cap_entry* e = &s_cap[i];
		if(e->state == CAP_FREE || e->slot != p)
			continue;
		if(owner || e->shared) {
			*guard = HW_ADMIT_CREDIT_OTHER_TICKET;
			return 0;
		}
		owner = e;
	}
	if(!owner || owner->state != CAP_COMMITTED || !owner->generation
	   || ctx->server_generation != owner->generation) {
		*guard = HW_ADMIT_CREDIT_NO_TICKET;
		return 0;
	}
	*guard = HW_ADMIT_CREDIT_APPLIED;
	return owner->need.mem1_bytes - cap_resident_mem1(owner);
}

/* ADMITREUSE (client_admission.h CLIN_CAP_SHELL_HOLDBACK): the shells other
 * live tickets have yet to allocate from the shared pool: their need's shells
 * minus the chunks their world already holds (the same COMMITTED, current,
 * non-retiring context test as cap_resident_mem1; otherwise nothing is
 * resident). Shares hold nothing of their own. Decision-local, never stored. */
static uint64_t cap_shells_promised(void) {
	uint64_t promised = 0;
	for(unsigned i = 0; i < CAP_ENTRIES; i++) {
		const struct cap_entry* e = &s_cap[i];
		if(e->state == CAP_FREE || e->shared || !e->need.mem1_shells)
			continue;
		struct clin_world_payload_memory m;
		uint64_t resident = cap_resident_memory(e, &m) ? m.terrain.chunks : 0;
		if(resident < e->need.mem1_shells)
			promised += e->need.mem1_shells - resident;
	}
	return promised;
}

static clin_capacity_shell_view_fn s_cap_shell_view;

static void cap_default_shell_view(struct clin_capacity_shell_view* out) {
	chunk_shell_pool_stats(&out->pool);
	out->shell_charge = world_local_shared_capacity_shell_charge();
}

void clin_capacity_set_shell_view_provider(clin_capacity_shell_view_fn fn) {
	s_cap_shell_view = fn;
}

static uint32_t cap_u32(uint64_t v) {
	return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}

static w_coord_t cap_floor_div16(w_coord_t v) {
	return v >= 0 ? v / 16 : -((-v + 15) / 16);
}

/* Columns stream whole (CRPC_CHUNK sy = WORLD_HEIGHT): any installed section
 * proves the column arrived (as landing_columns_present below). */
static bool cap_column_present(struct world* terrain, w_coord_t cx,
							   w_coord_t cz) {
	for(w_coord_t y = 0; y < WORLD_HEIGHT; y += CHUNK_SIZE)
		if(world_find_chunk(terrain, cx * CHUNK_SIZE, y, cz * CHUNK_SIZE))
			return true;
	return false;
}

/* ADMITREUSE r2 (Sol R44): the shells every live client view ring still has
 * to allocate from the pool, fresh at the decision. An unticketed refill (the
 * host returned to a distant spot of a resident world: presentation needs
 * only radius 2, the rest streams later) draws on the same free slots. Each
 * bound view's target is the ring the server streams for it -- the request's
 * own ring (every view streams the same effective radius, server_local_view_
 * radius; columns = need_shells / COLUMN_HEIGHT - 1) around the view's player
 * column -- except the view whose transfer this request is (an active
 * TRANSFER_HOLD with this request id): its source keeps only the arrival core
 * (source_drain_step; a partner's ring is the partner view's own target).
 * Outstanding = target columns not installed x COLUMN_HEIGHT. The client's
 * player column may differ from the server's ring centre by the column being
 * crossed: that is ordinary walk churn, inside the holdback. False when any
 * bound view's world or player cannot be read (no credit: ring_unknown). */
static bool cap_view_rings_outstanding(uint32_t need_shells, uint32_t request_id,
									   uint64_t* out) {
	*out = 0;
	if(!need_shells || need_shells % COLUMN_HEIGHT)
		return false;
	uint32_t cols = need_shells / COLUMN_HEIGHT - 1u, side = 1;
	while(side * side < cols && side < 64u)
		side += 2;
	if(side * side != cols)
		return false;
	int ring = (int)(side - 1u) / 2;
	for(unsigned v = 0; v < 2u; v++) {
		if(clin_world_view_slot(v) < 0)
			continue; /* no live view */
		struct clin_world_payload p;
		const struct entity* e = gstate.players[v].local_player;
		if(!clin_world_payload_of_view(v, &p) || !p.terrain || !e)
			return false;
		int r = ring;
		if(request_id && clin_transfer_actor_held(v)
		   && clin_transfer_actor_request_id(v) == request_id
		   && r > SERVER_TRANSFER_LANDING_CORE_RADIUS)
			r = SERVER_TRANSFER_LANDING_CORE_RADIUS; /* this request's actor */
		w_coord_t cx = cap_floor_div16((w_coord_t)floorf(e->pos[0]));
		w_coord_t cz = cap_floor_div16((w_coord_t)floorf(e->pos[2]));
		for(w_coord_t dx = -r; dx <= r; dx++)
			for(w_coord_t dz = -r; dz <= r; dz++)
				if(!cap_column_present(p.terrain, cx + dx, cz + dz))
					*out += COLUMN_HEIGHT;
	}
	return true;
}

/* PORTAL-F1 (merge/PORTAL-REFUSAL-1201.md; real Wii 2026-12-01, toast
 * "no MEM1 n0.5 f4.5 h0.0M"): a NEW-branch request whose destination slot
 * already holds exactly the requested world -- current, not retiring, payload
 * ready, the same server generation -- with NO view bound to it (so it is not
 * SHARE_RESIDENT) and no ticket naming it. That is the world a player left
 * behind: slot 0 is never retired, its columns drain (to the arrival core or
 * to none), and the landing joins it instead of rebuilding it
 * (client_interface.c clin_world_payload_prepare_landing, "An existing
 * UNVIEWED world"). What it still holds is measured now, never assumed
 * (clin_world_payload_memory): its chunk shells (they need no pool slot and
 * no malloc) and need_class_tables, its section-dictionary data buffer and
 * render lists (erasing columns never shrinks them, so the refill does not
 * allocate them again; the dictionary INDEX does shrink and stays charged).
 * False = nothing is credited (today's rule). */
static bool cap_return_resident(unsigned slot, uint32_t generation,
								uint32_t* shells, uint64_t* tables) {
	*shells = 0;
	*tables = 0;
	if(!generation || slot >= CLIENT_CTX_SLOT_COUNT)
		return false;
	const struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), slot);
	if(!ctx || ctx->retiring || ctx->server_generation != generation
	   || ctx->bound_views || !client_ctx_payload_ready(ctx)
	   || !clin_world_payload_ready(slot))
		return false;
	struct clin_world_payload_memory m;
	if(!clin_world_payload_memory(slot, &m))
		return false;
	*shells = cap_u32(m.terrain.chunks);
	*tables = m.need_class_tables;
	return true;
}

/* A guard's (or the credited) outcome: credit_bytes off the need, recorded so
 * charged_mem1 = req_mem1 - credit_bytes always holds (hw_tel_diag.h). */
static uint64_t cap_charge_after(const struct clin_capacity_need* need,
								 uint64_t credit_bytes) {
	s_decision.credit_bytes = (uint32_t)credit_bytes;
	s_decision.charged_mem1 = (uint32_t)(need->mem1_bytes - credit_bytes);
	return need->mem1_bytes - credit_bytes;
}

/* ADMITREUSE: the MEM1 bytes a NEW-branch need is charged after the shell
 * credit (the full need when a guard holds; the guard is recorded).
 * PORTAL-F1: res_shells / res_tables are what the destination world already
 * holds (cap_return_resident; 0, 0 for a world that does not exist yet --
 * then every result is exactly ADMITREUSE's). Resident shells count like
 * free pooled slots (stride per shell, under the same pool guards); resident
 * table bytes come off the need's NON-shell part, at most that part minus
 * the dictionary-index charge (world_local_shared_capacity_index_charge: the
 * index regrows), whatever the pool's state. A guest respawn, a request
 * without a shell part and a shell count that is no whole ring get neither. */
static uint64_t cap_shell_charged(const struct clin_capacity_need* need,
								  bool respawn, uint32_t request_id,
								  uint32_t res_shells, uint64_t res_tables) {
	struct clin_capacity_shell_view v = {0};
	(s_cap_shell_view ? s_cap_shell_view : cap_default_shell_view)(&v);
	const struct chunk_shell_pool_stats st = v.pool;
	s_decision.shell_read = true;
	s_decision.shell_pool[0] = st.slabs;
	s_decision.shell_pool[1] = st.live;
	s_decision.shell_pool[2] = st.free_slots;
	s_decision.shell_pool[3] = st.fallback_live;
	s_decision.need_shells = need->mem1_shells;
	s_decision.shell_holdback = CLIN_CAP_SHELL_HOLDBACK;
	s_decision.charged_mem1 = need->mem1_bytes;
	uint64_t shell_part = (uint64_t)need->mem1_shells * v.shell_charge;
	if(respawn) {
		s_decision.shell_guard = HW_ADMIT_SHELL_RESPAWN;
		return need->mem1_bytes;
	}
	if(!need->mem1_shells || !v.shell_charge || shell_part > need->mem1_bytes) {
		s_decision.shell_guard = HW_ADMIT_SHELL_NO_SHELL_PART;
		return need->mem1_bytes;
	}
	/* PORTAL-F1: the resident world's own tables, capped at the need's
	 * non-shell part less its index charge (columns = shells / COLUMN_HEIGHT
	 * - 1, as world_local_shared_capacity_shells) */
	uint64_t table_credit = 0;
	if(res_tables && need->mem1_shells % COLUMN_HEIGHT == 0
	   && need->mem1_shells >= 2u * COLUMN_HEIGHT) {
		uint64_t index_charge = world_local_shared_capacity_index_charge(
			need->mem1_shells / COLUMN_HEIGHT - 1u);
		uint64_t non_shell = need->mem1_bytes - shell_part;
		table_credit = non_shell > index_charge ? non_shell - index_charge : 0;
		if(table_credit > res_tables)
			table_credit = res_tables;
	}
	if(res_shells > need->mem1_shells)
		res_shells = need->mem1_shells;
	if(st.fallback_live || !st.slabs || !st.slot_stride) {
		s_decision.shell_guard = HW_ADMIT_SHELL_POOL_UNHEALTHY;
		return cap_charge_after(need, table_credit);
	}
	uint64_t rings = 0;
	if(!cap_view_rings_outstanding(need->mem1_shells, request_id, &rings)) {
		s_decision.shell_guard = HW_ADMIT_SHELL_RING_UNKNOWN;
		return cap_charge_after(need, table_credit);
	}
	s_decision.ring_read = true;
	s_decision.ring_outstanding = cap_u32(rings);
	uint64_t promised = cap_shells_promised();
	s_decision.shell_promised = cap_u32(promised);
	/* tickets' and view rings' demand both subtract (a committed ticket's
	 * viewed world may count twice: errs toward refusal) */
	uint64_t taken = (uint64_t)CLIN_CAP_SHELL_HOLDBACK + promised + rings;
	uint64_t avail = st.free_slots > taken ? st.free_slots - taken : 0;
	/* PORTAL-F1: shells the world already holds need no free slot */
	avail += res_shells;
	uint64_t credit_sh = avail < need->mem1_shells ? avail : need->mem1_shells;
	if(!credit_sh) {
		s_decision.shell_guard = HW_ADMIT_SHELL_ZERO_AVAIL;
		return cap_charge_after(need, table_credit);
	}
	uint64_t credit = credit_sh * st.slot_stride;
	if(credit > shell_part)
		credit = shell_part;
	s_decision.shell_guard = HW_ADMIT_SHELL_APPLIED;
	s_decision.credit_shells = (uint32_t)credit_sh;
	return cap_charge_after(need, credit + table_credit);
}

/* C43 diagnostics: plain stores of values the decision computed. */
static void cap_note_held1(uint64_t gross, uint64_t net, uint64_t resident) {
	s_decision.held_mem1 = gross;
	s_decision.held1_gross = gross;
	s_decision.held1_net = net;
	s_decision.resident1 = resident;
}

static struct cap_entry* cap_free_entry(void) {
	for(unsigned i = 0; i < CAP_ENTRIES; i++)
		if(s_cap[i].state == CAP_FREE)
			return &s_cap[i];
	return NULL;
}

static clin_capacity_ticket cap_new_ticket(void) {
	clin_capacity_ticket t = s_cap_next_ticket++;
	if(t == 0) /* never reuse 0 (= none) */
		t = s_cap_next_ticket++;
	return t;
}

/* A ticket that shares what the slot's world already holds (or, for player
 * 0's own world, what it already is). The budget is still checked: what is
 * held must still fit what is free now (a shared ticket adds no bytes). */
static enum clin_capacity_result cap_share(unsigned slot, uint32_t generation,
	uint64_t credit1, clin_capacity_ticket* out) {
	struct cap_entry* e = cap_free_entry();
	if(!e)
		return CLIN_CAP_BUSY;
	uint64_t held1 = 0, held2 = 0, gross1 = 0, resident1 = 0;
	clin_capacity_held(NULL, &held2, NULL);
	cap_held1(&gross1, &held1, &resident1);
	struct clin_capacity_budget b;
	(s_cap_budget ? s_cap_budget : cap_default_budget)(&b);
	s_decision.budget_read = true;
	s_decision.arena1_free = b.mem1_free;
	s_decision.mem2_free = b.mem2_free;
	cap_note_held1(gross1, held1, resident1);
	s_decision.held_mem2 = held2;
	s_decision.would_refuse_old
		= !cap_fits(b.mem1_free, gross1, CLIN_CAP_MEM1_MARGIN, 0)
		|| !cap_fits(b.mem2_free, held2, CLIN_CAP_MEM2_MARGIN, 0);
	/* C45: credit1 <= the departing ticket's own part of held1 */
	if(credit1 > held1)
		credit1 = held1;
	s_decision.departing_credit = credit1;
	if(!cap_fits(b.mem1_free, held1 - credit1, CLIN_CAP_MEM1_MARGIN, 0))
		return CLIN_CAP_NO_MEM1;
	if(!cap_fits(b.mem2_free, held2, CLIN_CAP_MEM2_MARGIN, 0))
		return CLIN_CAP_NO_MEM2;
	*e = (struct cap_entry) {.state = CAP_RESERVED, .ticket = cap_new_ticket(),
							 .slot = slot, .generation = generation,
							 .shared = true};
	if(out)
		*out = e->ticket;
	return CLIN_CAP_OK;
}

enum clin_capacity_result clin_capacity_reserve(unsigned slot,
	const struct clin_capacity_need* need, clin_capacity_ticket* out) {
	return clin_capacity_reserve_world(slot, 0, need, out);
}

static enum clin_capacity_result cap_reserve_world(unsigned slot,
	uint32_t generation, const struct clin_capacity_need* need, bool respawn,
	uint32_t request_id, clin_capacity_ticket* out) {
	if(out)
		*out = 0;
	s_decision.branch = HW_ADMIT_BRANCH_NONE;
	s_decision.budget_read = s_decision.ctx_read = false;
	s_decision.would_refuse_old = false;
	s_decision.departing_credit = 0;
	s_decision.credit_guard = HW_ADMIT_CREDIT_NONE;
	s_decision.shell_read = s_decision.heap_read = s_decision.ring_read = false;
	s_decision.ring_outstanding = 0;
	s_decision.shell_guard = HW_ADMIT_SHELL_NONE;
	memset(s_decision.shell_pool, 0, sizeof s_decision.shell_pool);
	s_decision.need_shells = s_decision.shell_promised = 0;
	s_decision.shell_holdback = s_decision.credit_shells = 0;
	s_decision.credit_bytes = s_decision.charged_mem1 = 0;
	s_decision.heap_ford = s_decision.heap_top = 0;
	if(!clin_world_payloads_enabled())
		return CLIN_CAP_DISABLED;
	if(slot >= CLIENT_CTX_SLOT_COUNT || !need)
		return CLIN_CAP_BAD_SLOT;
	if(slot == clin_world_payload_primary_slot()) {
		/* Player 0's own world at exactly this generation: the second actor
		 * joins a world the client already holds -- nothing new to reserve.
		 * Anything else naming player 0's slot is a bad request. */
		const struct client_world_context* ctx
			= client_ctx_registry_current(clin_world_contexts(), slot);
		if(generation != 0 && ctx && ctx->server_generation == generation) {
			s_decision.branch = HW_ADMIT_BRANCH_SHARE_PRIMARY;
			s_decision.shell_guard = HW_ADMIT_SHELL_BRANCH;
			return cap_share(slot, generation, 0, out);
		}
		return CLIN_CAP_BAD_SLOT;
	}
	bool held_here = false, same_world = generation != 0;
	for(unsigned i = 0; i < CAP_ENTRIES; i++)
		if(s_cap[i].state != CAP_FREE && s_cap[i].slot == slot) {
			held_here = true;
			same_world = same_world && s_cap[i].generation == generation;
		}
	if(held_here) {
		if(!same_world)
			return CLIN_CAP_BUSY;
		s_decision.branch = HW_ADMIT_BRANCH_SHARE_HELD;
		s_decision.shell_guard = HW_ADMIT_SHELL_BRANCH;
		return cap_share(slot, generation, 0, out);
	}
	/* The host can leave its original world to the guest, making another slot
	 * primary without releasing that world's payload. A return to the exact
	 * guest-bound, ready context shares it just like a second ticket for the
	 * same world above; an unviewed prepared landing is not resident proof. */
	const struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), slot);
	if(generation != 0 && ctx && ctx->server_generation == generation
	   && ctx->bound_views && client_ctx_payload_ready(ctx)
	   && clin_world_payload_ready(slot)) {
		s_decision.branch = HW_ADMIT_BRANCH_SHARE_RESIDENT;
		s_decision.shell_guard = HW_ADMIT_SHELL_BRANCH;
		uint64_t credit1 = cap_departing_credit(slot, respawn,
												&s_decision.credit_guard);
		return cap_share(slot, generation, credit1, out);
	}
	uint64_t held1 = 0, held2 = 0, gross1 = 0, resident1 = 0;
	unsigned held_ctx = 0;
	clin_capacity_held(NULL, &held2, &held_ctx);
	cap_held1(&gross1, &held1, &resident1);
	/* One pool entry per reserved world, on top of every entry in use
	   (current AND retiring-with-leases: both occupy the pool). */
	unsigned in_use = client_ctx_registry_in_use(clin_world_contexts());
	s_decision.branch = HW_ADMIT_BRANCH_NEW;
	s_decision.ctx_read = true;
	s_decision.ctx_in_use = in_use;
	s_decision.ctx_held = held_ctx;
	s_decision.ctx_pool = CLIENT_CTX_POOL;
	cap_note_held1(gross1, held1, resident1);
	s_decision.held_mem2 = held2;
	if(in_use + held_ctx + 1u > CLIENT_CTX_POOL)
		return CLIN_CAP_NO_CONTEXT;
	struct clin_capacity_budget b;
	(s_cap_budget ? s_cap_budget : cap_default_budget)(&b);
	s_decision.budget_read = true;
	s_decision.arena1_free = b.mem1_free;
	s_decision.mem2_free = b.mem2_free;
	s_decision.would_refuse_old
		= !cap_fits(b.mem1_free, gross1, CLIN_CAP_MEM1_MARGIN, need->mem1_bytes)
		|| !cap_fits(b.mem2_free, held2, CLIN_CAP_MEM2_MARGIN, need->mem2_bytes);
#ifdef PLATFORM_WII
	{ /* admit_diag v4: recorded only, never part of the decision */
		struct mallinfo mi = mallinfo();
		s_decision.heap_read = true;
		s_decision.heap_ford = (uint32_t)mi.fordblks;
		s_decision.heap_top = (uint32_t)mi.keepcost;
	}
#endif
	/* ADMITREUSE: free pooled shells credited against the shell part */
	/* PORTAL-F1: a resident, unviewed destination world is not rebuilt */
	uint32_t res_shells = 0;
	uint64_t res_tables = 0;
	(void)cap_return_resident(slot, generation, &res_shells, &res_tables);
	uint64_t charged1 = cap_shell_charged(need, respawn, request_id,
										  res_shells, res_tables);
	if(!cap_fits(b.mem1_free, held1, CLIN_CAP_MEM1_MARGIN, charged1))
		return CLIN_CAP_NO_MEM1;
	if(!cap_fits(b.mem2_free, held2, CLIN_CAP_MEM2_MARGIN, need->mem2_bytes))
		return CLIN_CAP_NO_MEM2;
	struct cap_entry* e = cap_free_entry();
	if(!e)
		return CLIN_CAP_BUSY;
	*e = (struct cap_entry) {.state = CAP_RESERVED, .ticket = cap_new_ticket(),
							 .slot = slot, .generation = generation,
							 .need = *need};
	if(out)
		*out = e->ticket;
	return CLIN_CAP_OK;
}

enum clin_capacity_result clin_capacity_reserve_world(unsigned slot,
	uint32_t generation, const struct clin_capacity_need* need,
	clin_capacity_ticket* out) {
	return cap_reserve_world(slot, generation, need, false, 0, out);
}

static struct cap_entry* cap_find(clin_capacity_ticket ticket) {
	if(!ticket)
		return NULL;
	for(unsigned i = 0; i < CAP_ENTRIES; i++)
		if(s_cap[i].state != CAP_FREE && s_cap[i].ticket == ticket)
			return &s_cap[i];
	return NULL;
}

bool clin_capacity_commit(clin_capacity_ticket ticket) {
	struct cap_entry* e = cap_find(ticket);
	if(!e || e->state != CAP_RESERVED)
		return false;
	e->state = CAP_COMMITTED;
	return true;
}

bool clin_capacity_release(clin_capacity_ticket ticket) {
	struct cap_entry* e = cap_find(ticket);
	if(!e)
		return false;
	if(!e->shared) /* hand the world's bytes to a remaining share */
		for(unsigned i = 0; i < CAP_ENTRIES; i++)
			if(&s_cap[i] != e && s_cap[i].state != CAP_FREE && s_cap[i].shared
			   && s_cap[i].slot == e->slot
			   && s_cap[i].generation == e->generation) {
				s_cap[i].shared = false;
				s_cap[i].need = e->need;
				break;
			}
	memset(e, 0, sizeof(*e));
	return true;
}

void clin_capacity_held(uint64_t* mem1, uint64_t* mem2, unsigned* contexts) {
	uint64_t a = 0, b = 0;
	unsigned c = 0;
	for(unsigned i = 0; i < CAP_ENTRIES; i++)
		if(s_cap[i].state != CAP_FREE && !s_cap[i].shared) {
			a += s_cap[i].need.mem1_bytes;
			b += s_cap[i].need.mem2_bytes;
			c++;
		}
	if(mem1)
		*mem1 = a;
	if(mem2)
		*mem2 = b;
	if(contexts)
		*contexts = c;
}

void clin_capacity_reset(void) {
	memset(s_cap, 0, sizeof(s_cap));
	memset(&s_respawn_reply, 0, sizeof(s_respawn_reply));
	s_join_reply_n = 0; /* the grants went with s_cap above */
}

/* ---- wire consumers ---- */

/* The default senders: the final A2-T wire (lane A reply 2026-09-27). */
static bool cap_reply_via_svin(uint32_t request_id,
							   enum clin_capacity_result result,
							   clin_capacity_ticket ticket) {
	struct server_rpc rpc = {.type = SRPC_CAPACITY_REPLY,
		.payload.capacity_reply = {.request_id = request_id,
			.result = (uint8_t)result, .ticket = ticket}};
	return svin_rpc_send(&rpc);
}

static bool landing_ready_via_svin(uint32_t token, unsigned slot,
								   uint32_t generation) {
	struct server_rpc rpc = {.type = SRPC_LANDING_READY,
		.payload.landing_ready = {.token = token, .slot = (uint8_t)slot,
			.generation = generation}};
	return svin_rpc_send(&rpc);
}

bool clin_landing_ready_send_default(uint32_t token, unsigned slot,
									 uint32_t generation) {
	return landing_ready_via_svin(token, slot, generation);
}

static clin_capacity_reply_sender s_cap_reply = cap_reply_via_svin;

/* JOIN-BOUND (escalation round 2): a guest Join's RESERVE reply is LOSSLESS.
 * SRPC_CAPACITY_REPLY is an ordinary svin message: a full server inbox with
 * the ordinary allowance used up refuses it (server_interface.c). The reply
 * used to be abandoned there (its grant returned locally, the server told
 * nothing), which left the server's request owner unanswered for ever. Now
 * the reply is KEPT, with its grant still reserved, and re-offered in order
 * every client frame until svin takes it. Nothing newer is offered ahead of
 * a kept reply. Bound: the server leaves at most two Join RESERVEs
 * unanswered (flight_id, timed_out_id), so two entries are ever in use; the
 * store has four, and an overflow is reported and counted, never silent. */
unsigned clin_capacity_join_replies_kept(void) { return s_join_reply_n; }
uint32_t clin_capacity_join_replies_lost(void) { return s_join_reply_lost; }
static void join_reply_poll(void) {
	while(s_join_reply_n && s_cap_reply
		  && s_cap_reply(s_join_reply[0].request_id, s_join_reply[0].result,
						 s_join_reply[0].ticket)) {
		memmove(&s_join_reply[0], &s_join_reply[1],
			sizeof s_join_reply[0] * (s_join_reply_n - 1));
		s_join_reply_n--;
	}
}
static void join_reply_offer(uint32_t id, enum clin_capacity_result res,
							 clin_capacity_ticket ticket) {
	join_reply_poll(); /* in order: what is kept goes first */
	if(!s_join_reply_n && s_cap_reply && s_cap_reply(id, res, ticket))
		return;
	if(s_join_reply_n < JOIN_REPLY_KEEP) {
		s_join_reply[s_join_reply_n].request_id = id;
		s_join_reply[s_join_reply_n].result = res;
		s_join_reply[s_join_reply_n++].ticket = ticket;
		return;
	}
	s_join_reply_lost++;
	fprintf(stderr, "[client_admission] JOIN REPLY STORE FULL: the reply to "
		"capacity request %08x is lost (#%u); its grant is returned here\n",
		(unsigned)id, (unsigned)s_join_reply_lost);
	if(res == CLIN_CAP_OK)
		(void)clin_capacity_release(ticket);
}

static void respawn_reply_poll(void) {
	if(s_respawn_reply.pending && s_cap_reply
	   && s_cap_reply(s_respawn_reply.request_id,
		s_respawn_reply.result, s_respawn_reply.ticket))
		s_respawn_reply.pending = false;
}

void clin_capacity_set_reply_sender(clin_capacity_reply_sender sender) {
	s_cap_reply = sender ? sender : cap_reply_via_svin;
}

/* ---- C42 admit_diag ---- */
static struct {
	struct hw_admit_diag rec[CLIN_ADMIT_DIAG_RING];
	unsigned head, count;
	uint32_t seq, lost;
} s_admit;

/* Server thread writes, main reads (seqlock: odd while writing). A note that
 * changed or was mid-write while read is reported as unknown, never retried. */
#define ADMIT_NOTES 4u
struct admit_note {
	uint32_t seq, request_id;
	uint8_t actor;
	int8_t from_dim, to_dim;
};
static struct admit_note s_admit_note[ADMIT_NOTES];

void clin_admit_diag_note_request(uint32_t request_id, uint8_t actor,
	int8_t from_dim, int8_t to_dim) {
	if(!request_id)
		return;
	struct admit_note* n = &s_admit_note[request_id % ADMIT_NOTES];
	uint32_t seq = __atomic_load_n(&n->seq, __ATOMIC_RELAXED) | 1u;
	__atomic_store_n(&n->seq, seq, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(&n->request_id, request_id, __ATOMIC_RELAXED);
	__atomic_store_n(&n->actor, actor, __ATOMIC_RELAXED);
	__atomic_store_n(&n->from_dim, from_dim, __ATOMIC_RELAXED);
	__atomic_store_n(&n->to_dim, to_dim, __ATOMIC_RELAXED);
	__atomic_store_n(&n->seq, seq + 1u, __ATOMIC_RELEASE);
}

static void admit_note_read(uint32_t request_id, struct hw_admit_diag* r) {
	r->actor = HW_ADMIT_ACTOR_UNKNOWN;
	r->from_dim = r->to_dim = HW_ADMIT_DIM_UNKNOWN;
	if((request_id & 0xc0000000u) == CLIN_RESPAWN_CAP_ID_BIT)
		r->actor = HW_ADMIT_ACTOR_GUEST; /* server_local_guest respawn path */
	if(!request_id)
		return;
	struct admit_note* n = &s_admit_note[request_id % ADMIT_NOTES];
	uint32_t before = __atomic_load_n(&n->seq, __ATOMIC_ACQUIRE);
	uint32_t id = __atomic_load_n(&n->request_id, __ATOMIC_RELAXED);
	uint8_t actor = __atomic_load_n(&n->actor, __ATOMIC_RELAXED);
	int8_t from = __atomic_load_n(&n->from_dim, __ATOMIC_RELAXED);
	int8_t to = __atomic_load_n(&n->to_dim, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	uint32_t after = __atomic_load_n(&n->seq, __ATOMIC_RELAXED);
	if((before & 1u) || before != after || id != request_id)
		return;
	r->actor = actor;
	r->from_dim = from;
	r->to_dim = to;
}

static void admit_record(const struct client_rpc* call, uint8_t op,
	enum clin_capacity_result res, clin_capacity_ticket ticket) {
	struct hw_admit_diag r;
	if(op == CLIN_CAP_OP_RESERVE)
		r = s_decision;
	else {
		memset(&r, 0, sizeof r);
		r.branch = HW_ADMIT_BRANCH_OP;
	}
	r.seq = ++s_admit.seq;
	r.request_id = call->payload.capacity_request.request_id;
	r.respawn = (r.request_id & 0xc0000000u) == CLIN_RESPAWN_CAP_ID_BIT;
	r.op = op;
	r.slot = call->payload.capacity_request.slot;
	r.generation = call->world_generation;
	r.result = (uint8_t)res;
	r.ticket = ticket;
	r.margin_mem1 = CLIN_CAP_MEM1_MARGIN;
	r.margin_mem2 = CLIN_CAP_MEM2_MARGIN;
	r.req_mem1 = call->payload.capacity_request.mem1_bytes;
	r.req_mem2 = call->payload.capacity_request.mem2_bytes;
	admit_note_read(r.request_id, &r);
	unsigned at = (s_admit.head + s_admit.count) % CLIN_ADMIT_DIAG_RING;
	if(s_admit.count == CLIN_ADMIT_DIAG_RING) {
		/* full: the oldest record is overwritten and counted */
		s_admit.head = (s_admit.head + 1u) % CLIN_ADMIT_DIAG_RING;
		s_admit.lost++;
	} else
		s_admit.count++;
	s_admit.rec[at] = r;
}

bool clin_admit_diag_pop(struct hw_admit_diag* out) {
	if(!s_admit.count)
		return false;
	if(out) {
		*out = s_admit.rec[s_admit.head];
		out->lost = s_admit.lost;
	}
	s_admit.head = (s_admit.head + 1u) % CLIN_ADMIT_DIAG_RING;
	s_admit.count--;
	return true;
}

void clin_admission_handle_capacity(const struct client_rpc* call) {
	const uint32_t id = call->payload.capacity_request.request_id;
	bool respawn_reserve = call->payload.capacity_request.op == CLIN_CAP_OP_RESERVE
		&& (id & 0xc0000000u) == CLIN_RESPAWN_CAP_ID_BIT;
	if(respawn_reserve && s_respawn_reply.pending) {
		/* Same ID is a retry, not a new ticket. A different ID cannot replace
		 * the sole outstanding answer. The server serializes these requests. */
		return;
	}
	enum clin_capacity_result res = CLIN_CAP_BUSY;
	clin_capacity_ticket ticket = call->payload.capacity_request.ticket;
	switch(call->payload.capacity_request.op) {
		case CLIN_CAP_OP_RESERVE: {
			struct clin_capacity_need need = {
				.mem1_bytes = call->payload.capacity_request.mem1_bytes,
				.mem2_bytes = call->payload.capacity_request.mem2_bytes,
				.mem1_shells = call->payload.capacity_request.mem1_shells};
			/* the request is stamped with the world it reserves for: a
			 * second actor entering that same world shares (not BUSY) */
			res = cap_reserve_world(
				call->payload.capacity_request.slot, call->world_generation,
				&need, respawn_reserve, id, &ticket);
			break;
		}
		case CLIN_CAP_OP_COMMIT:
			res = clin_capacity_commit(ticket) ? CLIN_CAP_OK : CLIN_CAP_BUSY;
			break;
		case CLIN_CAP_OP_RELEASE:
			res = clin_capacity_release(ticket) ? CLIN_CAP_OK : CLIN_CAP_BUSY;
			break;
		default: res = CLIN_CAP_BAD_SLOT; break;
	}
	/* C42: diagnostics only -- every RESERVE decision, and a refused
	 * COMMIT/RELEASE (an unknown ticket); successful ticket echoes are not
	 * admission decisions. Recorded before the reply is offered. */
	if(call->payload.capacity_request.op == CLIN_CAP_OP_RESERVE
	   || res != CLIN_CAP_OK)
		admit_record(call, call->payload.capacity_request.op, res, ticket);
	if(call->payload.capacity_request.op == CLIN_CAP_OP_RESERVE
	   && !respawn_reserve && (id & CLIN_JOIN_CAP_ID_BIT)) {
		join_reply_offer(id, res, ticket); /* JOIN-BOUND: lossless */
		return;
	}
	if(s_cap_reply && !s_cap_reply(id, res, ticket)
	   && call->payload.capacity_request.op == CLIN_CAP_OP_RESERVE) {
		if(respawn_reserve) {
			s_respawn_reply.pending = true;
			s_respawn_reply.request_id = id;
			s_respawn_reply.result = res;
			s_respawn_reply.ticket = ticket;
		} else if(res == CLIN_CAP_OK)
			/* Other admission paths retain their existing timeout/re-ask rule. */
			(void)clin_capacity_release(ticket);
	}
}

static struct clin_landing s_landing;
static enum clin_landing_state s_landing_state = CLIN_LANDING_IDLE;
static bool s_landing_seen;
static clin_landing_ready_sender s_landing_sender = landing_ready_via_svin;

void clin_admission_handle_landing(const struct client_rpc* call) {
	if(call->payload.landing_arm.cancel) {
		/* blocker 3: the transaction did not commit; a context this client
		 * prepared for it (unviewed) goes with it. A delayed cancellation
		 * cannot retire a newer landing in the same slot. */
		if(s_landing_state == CLIN_LANDING_IDLE
		   || s_landing.token != call->payload.landing_arm.token
		   || s_landing.slot != call->world_index
		   || s_landing.generation != call->world_generation)
			return;
		clin_landing_cancel();
		clin_world_payload_unprepare_landing(call->world_index,
											 call->world_generation);
		return;
	}
	struct clin_landing l = {.token = call->payload.landing_arm.token,
							 .slot = call->world_index,
							 .generation = call->world_generation,
							 .x = call->payload.landing_arm.x,
							 .z = call->payload.landing_arm.z,
							 .radius = call->payload.landing_arm.radius};
	/* blocker 3: the arrival columns the server streams next (stamped with
	 * this world) need a context in that slot before any view shows it. The
	 * arm precedes them in the same FIFO. A refused prepare still arms: the
	 * landing then waits for the world to appear, or the server times out. */
	if(clin_world_payloads_enabled())
		(void)clin_world_payload_prepare_landing(
			l.slot, l.generation, (int)call->payload.landing_arm.dimension);
	(void)clin_landing_arm(&l);
}

/* ---- (2) landing ready ---- */

#define LANDING_RADIUS_MAX 8

void clin_landing_set_sender(clin_landing_ready_sender sender) {
	s_landing_sender = sender ? sender : landing_ready_via_svin;
}

void clin_admission_world_released(unsigned slot, uint32_t generation,
								   bool retiring) {
	if((s_landing_state == CLIN_LANDING_WAITING
		|| s_landing_state == CLIN_LANDING_REPORTING)
	   && s_landing.slot == slot && s_landing.generation == generation)
		s_landing_state = CLIN_LANDING_STALE;
	if(retiring && slot < CLIENT_CTX_SLOT_COUNT)
		for(unsigned i = 0; i < CAP_ENTRIES; i++)
			if(s_cap[i].state != CAP_FREE && s_cap[i].slot == slot)
				memset(&s_cap[i], 0, sizeof(s_cap[i]));
}

bool clin_landing_arm(const struct clin_landing* landing) {
	if(!landing || !clin_world_payloads_enabled()
	   || landing->slot >= CLIENT_CTX_SLOT_COUNT || landing->generation == 0
	   || landing->radius < 0 || landing->radius > LANDING_RADIUS_MAX)
		return false;
	s_landing = *landing;
	s_landing_seen = false;
	s_landing_state = CLIN_LANDING_WAITING;
	return true;
}

void clin_landing_cancel(void) {
	s_landing_state = CLIN_LANDING_IDLE;
}

enum clin_landing_state clin_landing_state(void) {
	return s_landing_state;
}

static w_coord_t floor_div16(w_coord_t v) {
	return v >= 0 ? v / 16 : -((-v + 15) / 16);
}

/* Every column within the radius has at least one installed chunk. Columns
   stream whole (CRPC_CHUNK sy = WORLD_HEIGHT), so any installed section
   proves the column arrived. */
static bool landing_columns_present(struct world* terrain) {
	w_coord_t cx = floor_div16(s_landing.x), cz = floor_div16(s_landing.z);
	for(w_coord_t dx = -s_landing.radius; dx <= s_landing.radius; dx++)
		for(w_coord_t dz = -s_landing.radius; dz <= s_landing.radius; dz++) {
			bool any = false;
			for(w_coord_t y = 0; y < WORLD_HEIGHT && !any; y += CHUNK_SIZE)
				any = world_find_chunk(terrain, (cx + dx) * CHUNK_SIZE, y,
									   (cz + dz) * CHUNK_SIZE)
					!= NULL;
			if(!any)
				return false;
		}
	return true;
}

enum clin_landing_state clin_landing_poll(void) {
	respawn_reply_poll();
	join_reply_poll(); /* JOIN-BOUND: kept Join replies, every client frame */
	if(s_landing_state != CLIN_LANDING_WAITING
	   && s_landing_state != CLIN_LANDING_REPORTING)
		return s_landing_state;
	if(!clin_world_payloads_enabled()) {
		s_landing_state = CLIN_LANDING_STALE;
		return s_landing_state;
	}
	const struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), s_landing.slot);
	if(!ctx || ctx->server_generation != s_landing.generation) {
		/* Before the world is installed the slot may hold nothing or the
		   previous world: keep waiting. Once this generation HAS been seen,
		   losing it means the landing can never complete (no ordering of
		   generations is assumed). */
		if(s_landing_seen)
			s_landing_state = CLIN_LANDING_STALE;
		return s_landing_state;
	}
	s_landing_seen = true;
	/* blocker 3: no view may show the destination before COMMIT (the
	 * transferring player is still in its source world), so readiness is the
	 * slot's payload and its arrival columns only; the view binds at COMMIT. */
	if(!clin_world_payload_ready(s_landing.slot))
		return s_landing_state;
	struct clin_world_payload p;
	if(!clin_world_payload_of_slot(s_landing.slot, &p) || !p.terrain
	   || !landing_columns_present(p.terrain))
		return s_landing_state;
	if(s_landing_sender
	   && s_landing_sender(s_landing.token, s_landing.slot,
						   s_landing.generation))
		s_landing_state = CLIN_LANDING_READY;
	else
		s_landing_state = CLIN_LANDING_REPORTING; /* retried next frame */
	return s_landing_state;
}
