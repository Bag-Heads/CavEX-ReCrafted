/* Split-dims B2 -> A2-T admission, client half (lane B, b2-a2t-cap-0927;
 * Astra astra-a2t-0927): capacity reserve/commit/release and landing ready.
 *
 *  R1 flag OFF: every reserve answers DISABLED, nothing is held; a landing
 *     cannot be armed.
 *  R2 reserve OK for the guest slot within budget; commit; release frees
 *     it; tickets are never reused; stale/unknown tickets change nothing.
 *  R3 refusals change nothing: player 0's slot, a busy slot, MEM1 short,
 *     MEM2 short (margins and other reservations counted), a context pool
 *     that cannot take another world.
 *  R4 a flag flip drops every reservation and the pending landing.
 *  L1 landing timing: armed before the world exists -> WAITING through the
 *     install, the view bind and all but the last near column; READY and
 *     reported exactly once on the frame the last column arrives.
 *  L2 a refused report retries on the next frame; never reported twice.
 *  L3 the world replaced after it was seen -> STALE, nothing reported;
 *     a landing armed while the slot still holds the PREVIOUS world waits.
 *  W  wire consumers: CRPC_CAPACITY_REQUEST (reserve/commit/release/refusal
 *     replies; a refused reply never strands a reservation) and
 *     CRPC_LANDING_ARM (arm from the stamp, report from the frame poll,
 *     cancel).
 *  L4 radius 0 needs only the landing column; negative landing coordinates
 *     map to the right column.
 *  F  final contract (lane A reply 2026-09-27): with no sender registered the
 *     replies go out as SRPC_CAPACITY_REPLY {request_id, result, ticket} and
 *     SRPC_LANDING_READY {token, slot, generation} through svin; a
 *     CRPC_WORLD_RELEASE for the landing's world stales the landing, keeps a
 *     drained (retiring=false) world's reservation and returns a retiring
 *     world's (retiring=true); a release for another generation is ignored. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "block/blocks.h"
#include "game/client_world_context.h"
#include "game/game_state.h"
#include "item/items.h"
#include "network/client_admission.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "network/server_interface.h"
#include "network/server_transfer.h" /* C47: CLIN_CAP_SHELL_HOLDBACK */
#include "world.h"

static unsigned failures;
static void check(bool cond, const char* label) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", label);
	if(!cond)
		failures++;
}

static struct client_ctx_registry* reg;

static void host_reset(uint8_t index, uint32_t gen) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = WORLD_DIM_OVERWORLD,
			.local_entity = 77, .world_index = index,
			.world_generation = gen}});
}

static void guest_move(uint8_t index, uint32_t gen) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = WORLD_DIM_NETHER,
			.local_entity = 77, .world_index = index,
			.world_generation = gen, .guest_world = true, .guest_view = 1}});
}

static void column(w_coord_t cx, w_coord_t cz, uint8_t index, uint32_t gen) {
	struct chunk_rpc_slot* slot = clin_chunk_slot_acquire();
	assert(slot);
	memset(slot, 0, sizeof(*slot));
	clin_process(&(struct client_rpc) {.type = CRPC_CHUNK,
		.world_index = index, .world_generation = gen,
		.payload.chunk = {.x = cx * CHUNK_SIZE, .y = 0, .z = cz * CHUNK_SIZE,
			.sx = CHUNK_SIZE, .sy = WORLD_HEIGHT, .sz = CHUNK_SIZE,
			.slot = slot}});
}

static void flag(bool on) {
	client_ctx_registry_retire(reg, 0);
	client_ctx_registry_retire(reg, 1);
	assert(clin_world_payloads_set_enabled(false));
	assert(clin_world_payloads_set_enabled(on));
}

static uint64_t s_mem1 = 64u << 20, s_mem2 = 32u << 20;
static void budget(struct clin_capacity_budget* out) {
	out->mem1_free = s_mem1;
	out->mem2_free = s_mem2;
}

static unsigned s_sends, s_refuse;
static uint32_t s_last_token, s_last_gen;
static unsigned s_last_slot;
static bool sender(uint32_t token, unsigned slot, uint32_t gen) {
	s_sends++;
	s_last_token = token;
	s_last_slot = slot;
	s_last_gen = gen;
	if(s_refuse) {
		s_refuse--;
		return false;
	}
	return true;
}

static bool held_is(uint64_t m1, uint64_t m2, unsigned n) {
	uint64_t a, b;
	unsigned c;
	clin_capacity_held(&a, &b, &c);
	return a == m1 && b == m2 && c == n;
}

static void test_capacity(void) {
	clin_capacity_set_budget_provider(budget);
	struct clin_capacity_need need = {.mem1_bytes = 8u << 20,
									  .mem2_bytes = 4u << 20};
	clin_capacity_ticket t = 99;

	flag(false);
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_DISABLED && t == 0
			  && held_is(0, 0, 0),
		  "R1 flag OFF: DISABLED, nothing held");

	flag(true);
	host_reset(0, 100); /* player 0 on slot 0 */
	check(clin_capacity_reserve(0, &need, &t) == CLIN_CAP_BAD_SLOT && t == 0,
		  "R3 player 0's own slot is refused");
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_OK && t != 0
			  && held_is(8u << 20, 4u << 20, 1),
		  "R2 the guest slot reserves within budget");
	clin_capacity_ticket t1 = t;
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_BUSY && t == 0
			  && held_is(8u << 20, 4u << 20, 1),
		  "R3 a second reserve on a held slot is BUSY, nothing changed");
	check(clin_capacity_commit(t1) && !clin_capacity_commit(t1),
		  "R2 commit once; a second commit changes nothing");
	check(!clin_capacity_release(t1 + 1000) && held_is(8u << 20, 4u << 20, 1),
		  "R2 an unknown ticket releases nothing");
	check(clin_capacity_release(t1) && held_is(0, 0, 0)
			  && !clin_capacity_release(t1),
		  "R2 release frees it; the ticket is dead afterwards");
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_OK && t != t1,
		  "R2 a new reservation gets a new ticket (never reused)");
	clin_capacity_ticket t2 = t;
	assert(clin_capacity_release(t2));

	/* MEM1: free 64 MB - 4 MB margin = 60 MB available. */
	struct clin_capacity_need big1 = {.mem1_bytes = 61u << 20};
	check(clin_capacity_reserve(1, &big1, &t) == CLIN_CAP_NO_MEM1 && t == 0
			  && held_is(0, 0, 0),
		  "R3 MEM1 short (margin counted): refused, nothing held");
	struct clin_capacity_need big2 = {.mem2_bytes = 31u << 20};
	check(clin_capacity_reserve(1, &big2, &t) == CLIN_CAP_NO_MEM2 && t == 0
			  && held_is(0, 0, 0),
		  "R3 MEM2 short (margin counted): refused, nothing held");
	struct clin_capacity_need edge = {.mem1_bytes = 60u << 20,
									  .mem2_bytes = 30u << 20};
	check(clin_capacity_reserve(1, &edge, &t) == CLIN_CAP_OK,
		  "R3 exactly the available bytes still fit");
	assert(clin_capacity_release(t));

	/* The context pool: fill it with leased, retiring contexts of slot 1. */
	struct client_world_context* pinned[CLIENT_CTX_POOL];
	unsigned n = 0;
	assert(client_ctx_registry_install(reg, WORLD_DIM_NETHER, 1, 500));
	while(client_ctx_registry_in_use(reg) < CLIENT_CTX_POOL) {
		struct client_world_context* c = client_ctx_registry_current(reg, 1);
		assert(client_ctx_lease_acquire(c, CLIENT_CTX_LEASE_MESHER));
		pinned[n++] = c;
		assert(client_ctx_registry_install(reg, WORLD_DIM_NETHER, 1, 500));
	}
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_NO_CONTEXT && t == 0
			  && held_is(0, 0, 0),
		  "R3 a full context pool refuses, nothing held");
	for(unsigned k = 0; k < n; k++)
		assert(client_ctx_registry_release(reg, pinned[k],
										   CLIENT_CTX_LEASE_MESHER));
	client_ctx_registry_retire(reg, 1);

	/* R5 (lane C, dwell_host_busy): two actors entering the SAME world back
	 * to back share one reservation instead of the second being BUSY. */
	check(clin_capacity_reserve_world(1, 300, &need, &t) == CLIN_CAP_OK
			  && held_is(8u << 20, 4u << 20, 1),
		  "R5 the first actor reserves world (slot 1, gen 300)");
	clin_capacity_ticket s1 = t;
	check(clin_capacity_reserve_world(1, 300, &need, &t) == CLIN_CAP_OK
			  && t != 0 && t != s1 && held_is(8u << 20, 4u << 20, 1),
		  "R5 a second reserve for the SAME world shares it: OK, own ticket, "
		  "no extra bytes or context");
	clin_capacity_ticket s2 = t;
	check(clin_capacity_reserve_world(1, 301, &need, &t) == CLIN_CAP_BUSY
			  && t == 0 && held_is(8u << 20, 4u << 20, 1),
		  "R5 another generation in the held slot stays BUSY");
	check(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_BUSY && t == 0,
		  "R5 the legacy (generation-less) reserve never shares");
	s_mem1 = 8u << 20; /* now less is free than is held (plus margin) */
	check(clin_capacity_reserve_world(1, 300, &need, &t) == CLIN_CAP_NO_MEM1
			  && t == 0 && held_is(8u << 20, 4u << 20, 1),
		  "R5 a share still checks the budget: refused when what is held no "
		  "longer fits");
	s_mem1 = 64u << 20;
	check(clin_capacity_commit(s1) && clin_capacity_commit(s2),
		  "R5 each ticket commits on its own");
	check(clin_capacity_release(s1) && held_is(8u << 20, 4u << 20, 1),
		  "R5 releasing the owner hands the bytes to the remaining share");
	check(clin_capacity_release(s2) && held_is(0, 0, 0),
		  "R5 releasing the last ticket frees the world's reservation");
	check(clin_capacity_reserve_world(0, 100, &need, &t) == CLIN_CAP_OK
			  && held_is(0, 0, 0),
		  "R5 player 0's own world at its generation is a share (nothing new)");
	assert(clin_capacity_release(t));
	check(clin_capacity_reserve_world(0, 99, &need, &t) == CLIN_CAP_BAD_SLOT,
		  "R5 player 0's slot at another generation is still refused");

	assert(clin_capacity_reserve(1, &need, &t) == CLIN_CAP_OK);
	flag(true); /* a session flip */
	check(held_is(0, 0, 0) && !clin_capacity_release(t),
		  "R4 a flag flip drops every reservation");
	clin_capacity_set_budget_provider(NULL);
}

/* C43: the bytes of a world in exactly the classes its capacity need counts
 * (world_local_shared_capacity_mem1_need, world.c: chunk shells, the section
 * dictionary, the render-view pointer lists), as currently allocated. Light
 * stacks, far skins, entities and the payload's fixed struct are NOT in it.
 * Independent of client_admission.c: read from the public accessors. */
static uint64_t c43_ring_bytes(unsigned slot) {
	struct clin_world_payload_memory m;
	struct clin_world_payload p;
	assert(clin_world_payload_memory(slot, &m)
		&& clin_world_payload_of_slot(slot, &p) && p.terrain);
	size_t align = __alignof__(struct chunk);
	if(align < sizeof(void*))
		align = sizeof(void*);
	uint64_t r = m.terrain.dict_bytes + (uint64_t)m.terrain.chunks
		* (sizeof(struct chunk) + align + sizeof(void*) + CHUNK_GUARD);
	for(unsigned v = 0; v < WORLD_RENDER_VIEWS; v++)
		r += p.terrain->render_views[v].capacity * sizeof(struct chunk*);
	assert(r <= m.terrain.mem1_bytes);
	return r;
}

static void c43_ring(uint8_t index, uint32_t gen, int radius) {
	for(w_coord_t dz = -radius; dz <= radius; dz++)
		for(w_coord_t dx = -radius; dx <= radius; dx++)
			column(dx, dz, index, gen);
}

static void test_return_to_guest_world_capacity(void) {
	/* Wii split_dims: the guest still views OW slot 0 after the host moves to
	 * Nether slot 1. The return landing is in an already installed OW column.
	 * With 6432 KiB arena free, charging both a second OW ring and the held
	 * Nether ticket crosses the 4 MiB safety floor, although no new client
	 * world is needed for the host's return. The need is the frozen Wii
	 * 81-column shared-install bound (1,247,880 bytes). */
	flag(true);
	clin_capacity_set_budget_provider(budget);
	s_mem1 = 6432u << 10;
	s_mem2 = 32u << 20;
	const struct clin_capacity_need need = {.mem1_bytes = 1247880u,
		.mem2_bytes = 1u << 20};
	host_reset(0, 100);
	assert(clin_world_payload_bind_view(0, 1));
	for(w_coord_t dz = -4; dz <= 4; dz++)
		for(w_coord_t dx = -4; dx <= 4; dx++)
			column(dx, dz, 0, 100);
	clin_capacity_ticket nether = 0, returned = 0;
	assert(clin_capacity_reserve_world(1, 200, &need, &nether) == CLIN_CAP_OK);
	assert(clin_capacity_commit(nether));
	host_reset(1, 200);
	struct client_world_context* ctx = client_ctx_registry_current(reg, 0);
	struct clin_world_payload ow;
	assert(clin_world_payload_of_slot(0, &ow) && ow.terrain);
	for(w_coord_t dz = -4; dz <= 4; dz++)
		for(w_coord_t dx = -4; dx <= 4; dx++)
			assert(dict_wsection_get(ow.terrain->sections,
				SECTION_TO_ID(dx, dz)));
	assert(clin_world_payload_primary_slot() == 1 && ctx
		&& ctx->server_generation == 100 && (ctx->bound_views & 2u)
		&& clin_world_payload_ready(0) && held_is(need.mem1_bytes,
			need.mem2_bytes, 1));
	/* C43: the committed Nether ticket's world (slot 1) already holds its
	 * dictionary/render storage; the decision charges need - that. */
	uint64_t nether_res = c43_ring_bytes(1);
	if(nether_res > need.mem1_bytes)
		nether_res = need.mem1_bytes;
	const uint64_t net = need.mem1_bytes - nether_res;
	printf("C43 return fixture: Nether resident %llu B, net held %llu B\n",
		(unsigned long long)nether_res, (unsigned long long)net);
	check(clin_capacity_reserve_world(0, 100, &need, &returned) == CLIN_CAP_OK
			&& returned && held_is(need.mem1_bytes, need.mem2_bytes, 1),
		"return to guest-bound resident OW shares capacity at captured Wii budget");
	if(returned) {
		assert(clin_capacity_commit(returned));
		host_reset(0, 100); /* COMMIT's host publication joins the guest context */
		check(clin_world_payload_primary_slot() == 0
				&& client_ctx_registry_current(reg, 0) == ctx
				&& ctx->bound_views == 3u
				&& held_is(need.mem1_bytes, need.mem2_bytes, 1),
			"host return binds the existing guest OW context, not a new world");
		host_reset(1, 200); /* leave the fixture in the nonprimary OW state */
		check(clin_world_payload_primary_slot() == 1
				&& client_ctx_registry_current(reg, 0) == ctx
				&& ctx->bound_views == 2u,
			"subsequent travel preserves the guest OW context");
		check(clin_capacity_release(returned)
				&& held_is(need.mem1_bytes, need.mem2_bytes, 1),
			"return share commits and releases without stealing Nether ownership");
	}
	returned = 0;
	/* C43: a share (need 0) fits margin + net here; a NEW reservation
	 * (need + net) does not -- the same split the captured 6432 KiB made
	 * under the gross rule (4096 KiB + 1,247,880 <= 6432 KiB < 4096 KiB +
	 * 2 x 1,247,880). */
	const uint64_t share_fits_new_not
		= CLIN_CAP_MEM1_MARGIN + net + need.mem1_bytes - 1u;
	s_mem1 = share_fits_new_not;
	check(clin_capacity_reserve_world(0, 99, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"wrong generation cannot reuse the resident OW context");
	/* C45 E2: the host alone in its committed Nether returning to the
	 * guest's OW gets its own departing remainder credited, so the margin is
	 * the floor there; held capacity is still enforced whenever a second
	 * actor names the Nether (a guest entering it: no credit). */
	s_mem1 = CLIN_CAP_MEM1_MARGIN - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"resident-world share still enforces the safety margin");
	clin_capacity_ticket pin = 0;
	s_mem1 = 64u << 20;
	assert(clin_capacity_reserve_world(1, 200, &need, &pin) == CLIN_CAP_OK && pin);
	s_mem1 = CLIN_CAP_MEM1_MARGIN + net - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"resident-world share still enforces held capacity (Nether shared: no credit)");
	assert(clin_capacity_release(pin));
	s_mem1 = share_fits_new_not;
	ctx->quiescing = true;
	check(clin_capacity_reserve_world(0, 100, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"a quiescing context cannot justify zero-additional admission");
	ctx->quiescing = false;
	ctx->retiring = true;
	check(clin_capacity_reserve_world(0, 100, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"a retiring context cannot justify zero-additional admission");
	ctx->retiring = false;
	assert(client_ctx_unbind_view(ctx, 1));
	check(clin_capacity_reserve_world(0, 100, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"an unviewed context cannot justify zero-additional admission");
	assert(client_ctx_registry_install(reg, WORLD_DIM_OVERWORLD, 0, 101));
	check(clin_capacity_reserve_world(0, 101, &need, &returned)
			== CLIN_CAP_NO_MEM1 && returned == 0,
		"a newly installed unviewed context cannot masquerade as resident");
	assert(clin_capacity_release(nether));
	check(held_is(0, 0, 0), "last owner release leaves no capacity held");
	clin_capacity_set_budget_provider(NULL);
	flag(false);
}

static enum clin_capacity_result s_c43_res;
static clin_capacity_ticket s_c43_ticket;
static bool c43_reply(uint32_t id, enum clin_capacity_result res,
					  clin_capacity_ticket t) {
	(void)id;
	s_c43_res = res;
	s_c43_ticket = t;
	return true;
}


/* C43 (FABLE-MEMPLAN C.1): a COMMITTED ticket is charged only for the bytes
 * of its world not yet allocated. Wii-shaped numbers: B24 build #7 request 2
 * (host Nether -> OW return) refused CLIENT_NO_MEM1 at 5,224-5,244 KiB Arena1
 * free; the return shares the guest-bound OW (need 0) and the only ticket held
 * is the host's committed Nether ticket at the frozen Wii 81-column bound
 * (1,247,880 B): 5,228 KiB - 4 MiB = 1,159,168 < 1,247,880 -> refused although
 * that Nether ring is already allocated (outside SYS_GetArena1Size). */
static void test_c43_net_held(void) {
	flag(true);
	clin_capacity_set_budget_provider(budget);
	s_mem2 = 32u << 20;
	const uint64_t wii_free = 5228u << 10;
	const struct clin_capacity_need need = {.mem1_bytes = 1247880u,
		.mem2_bytes = 1u << 20};
	host_reset(0, 100);
	assert(clin_world_payload_bind_view(0, 1));
	c43_ring(0, 100, 4); /* the OW ring the guest keeps viewing */
	clin_capacity_ticket nether = 0, ret = 0;
	s_mem1 = 6432u << 10; /* trip 1 committed above the line on the Wii */
	assert(clin_capacity_reserve_world(1, 200, &need, &nether) == CLIN_CAP_OK);
	assert(clin_capacity_commit(nether));
	host_reset(1, 200);
	assert(clin_world_payload_primary_slot() == 1
		&& held_is(need.mem1_bytes, need.mem2_bytes, 1));
	/* C45: a second ticket naming the Nether (the guest entering it) keeps
	 * the C43 net floor in force; without it E2 credits the host's own
	 * departing remainder (test_c45_departing_credit). */
	clin_capacity_ticket pin = 0;
	assert(clin_capacity_reserve_world(1, 200, &need, &pin) == CLIN_CAP_OK && pin);

	/* (a) Only the arrival core is installed (what COMMIT waits for:
	 * SERVER_TRANSFER_LANDING_CORE_COLUMNS 9): the net charge is the need
	 * minus exactly those 9 columns' bytes -- the floor still protects. */
	c43_ring(1, 200, 1);
	uint64_t core = c43_ring_bytes(1);
	uint64_t net_core = need.mem1_bytes - (core < need.mem1_bytes ? core : need.mem1_bytes);
	printf("C43 core: 9-column resident %llu B, net held %llu B (need %u)\n",
		(unsigned long long)core, (unsigned long long)net_core, need.mem1_bytes);
	assert(core > 0 && net_core > need.mem1_bytes / 2u);
	s_mem1 = CLIN_CAP_MEM1_MARGIN + net_core - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1
			&& ret == 0,
		"C43 core only: one byte under margin + (need - core) still refuses");
	s_mem1 = CLIN_CAP_MEM1_MARGIN + net_core;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_OK && ret,
		"C43 core only: exactly margin + (need - core) admits (RED: gross charge refuses)");
	if(ret)
		assert(clin_capacity_release(ret));
	ret = 0;

	/* (b) The whole r=4 Nether ring resident (the B24 return state). */
	c43_ring(1, 200, 4);
	uint64_t full = c43_ring_bytes(1);
	uint64_t net_full = need.mem1_bytes - (full < need.mem1_bytes ? full : need.mem1_bytes);
	printf("C43 full: 81-column resident %llu B, net held %llu B\n",
		(unsigned long long)full, (unsigned long long)net_full);
	assert(full > core);
	s_mem1 = wii_free;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_OK && ret,
		"C43 Wii B24 return at 5,228 KiB with the Nether ring resident admits "
		"(RED: old rule refuses, rollback 18)");
	if(ret)
		assert(clin_capacity_release(ret));
	ret = 0;
	/* admit_diag v2 over the wire (request 2 = B24's return): gross, net,
	 * the resident bytes subtracted and what the old rule would decide. */
	struct hw_admit_diag rec;
	while(clin_admit_diag_pop(&rec)) {}
	clin_capacity_set_reply_sender(c43_reply);
	s_c43_res = CLIN_CAP_BUSY;
	clin_process(&(struct client_rpc) {.type = CRPC_CAPACITY_REQUEST,
		.world_generation = 100,
		.payload.capacity_request = {.request_id = 2, .op = CLIN_CAP_OP_RESERVE,
			.slot = 0, .mem1_bytes = need.mem1_bytes,
			.mem2_bytes = (uint32_t)need.mem2_bytes}});
	uint64_t want_res = full < need.mem1_bytes ? full : need.mem1_bytes;
	check(s_c43_res == CLIN_CAP_OK && clin_admit_diag_pop(&rec)
			&& rec.request_id == 2 && rec.result == CLIN_CAP_OK
			&& rec.branch == HW_ADMIT_BRANCH_SHARE_RESIDENT && rec.budget_read
			&& rec.arena1_free == wii_free && rec.held_mem1 == need.mem1_bytes
			&& rec.held1_gross == need.mem1_bytes && rec.resident1 == want_res
			&& rec.held1_net == need.mem1_bytes - want_res && rec.would_refuse_old,
		"C43 admit_diag records gross/net/resident and would_refuse_old=true");
	if(s_c43_ticket)
		assert(clin_capacity_release(s_c43_ticket));
	clin_capacity_set_reply_sender(NULL);
	if(net_full > 0) {
		s_mem1 = CLIN_CAP_MEM1_MARGIN + net_full - 1u;
		check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1,
			"C43 full ring: one byte under margin + net still refuses");
	}
	/* Genuinely short: the 4 MiB margin itself is never eaten. */
	s_mem1 = CLIN_CAP_MEM1_MARGIN - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1
			&& ret == 0,
		"C43 below the margin refuses whatever is resident");
	/* gross accounting is unchanged (net is a decision value only) */
	check(held_is(need.mem1_bytes, need.mem2_bytes, 1),
		"C43 clin_capacity_held still reports the gross reservation");
	assert(clin_capacity_release(pin));

	/* (c) Capped at the ticket's own amount: a ticket smaller than its
	 * resident world charges 0, never a negative (no credit to others). */
	assert(clin_capacity_release(nether));
	const struct clin_capacity_need tiny = {.mem1_bytes = 4096u, .mem2_bytes = 0};
	s_mem1 = 64u << 20;
	host_reset(0, 100);
	nether = 0;
	assert(clin_capacity_reserve_world(1, 200, &tiny, &nether) == CLIN_CAP_OK);
	assert(clin_capacity_commit(nether));
	host_reset(1, 200);
	s_mem1 = CLIN_CAP_MEM1_MARGIN;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_OK && ret,
		"C43 a ticket smaller than its resident ring charges 0 (capped, RED: gross refuses)");
	if(ret)
		assert(clin_capacity_release(ret));
	ret = 0;
	s_mem1 = CLIN_CAP_MEM1_MARGIN - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1,
		"C43 the cap never turns into a credit below the margin");
	assert(clin_capacity_release(nether));

	/* (d) A RESERVED (uncommitted) ticket is charged in full even when its
	 * landing core is already resident. */
	s_mem1 = 64u << 20;
	host_reset(0, 100);
	nether = 0;
	assert(clin_capacity_reserve_world(1, 200, &need, &nether) == CLIN_CAP_OK);
	host_reset(1, 200);
	s_mem1 = CLIN_CAP_MEM1_MARGIN + need.mem1_bytes - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1,
		"C43 a RESERVED ticket is charged in full");
	assert(clin_capacity_release(nether));

	/* (e) The slot holds ANOTHER world than the ticket's: nothing subtracted. */
	s_mem1 = 64u << 20;
	host_reset(0, 100);
	nether = 0;
	assert(clin_capacity_reserve_world(1, 201, &need, &nether) == CLIN_CAP_OK);
	assert(clin_capacity_commit(nether));
	host_reset(1, 200); /* slot 1 holds generation 200, the ticket is for 201 */
	c43_ring(1, 200, 4);
	assert(client_ctx_registry_current(reg, 1)
		&& client_ctx_registry_current(reg, 1)->server_generation == 200);
	s_mem1 = CLIN_CAP_MEM1_MARGIN + need.mem1_bytes - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1,
		"C43 another world's resident bytes never reduce a ticket");
	assert(clin_capacity_release(nether));
	check(held_is(0, 0, 0), "C43 fixture leaves no capacity held");
	clin_capacity_set_budget_provider(NULL);
	flag(false);
}

/* C45 E2 (build #8 admit_diag v2, b29_d6 + b29_s3 request 2): the host's
 * return Nether -> OW to the guest-bound, resident OW (share_resident, need
 * 0) refused no_mem1 because held1 still charged the host's OWN departing
 * Nether ticket remainder (Wii: need 1,258,376, resident 156,208 = the 3x3
 * core the source drain keeps, net 1,102,168) against 5,152,768 - 4 MiB =
 * 958,464 B headroom. The departing world cannot grow for the host once the
 * return is reserved (server_transfer.c source_drain_step /
 * server_transfer_source_stream_allowed) and is retired after commit, so its
 * remainder is not charged when the host views it alone, no other ticket
 * names it, and the request is not a guest respawn. */
static void c45_reserve_rpc(uint32_t id, uint32_t mem1) {
	s_c43_res = CLIN_CAP_BUSY;
	s_c43_ticket = 0;
	clin_process(&(struct client_rpc) {.type = CRPC_CAPACITY_REQUEST,
		.world_generation = 100,
		.payload.capacity_request = {.request_id = id, .op = CLIN_CAP_OP_RESERVE,
			.slot = 0, .mem1_bytes = mem1, .mem2_bytes = 2654208u}});
}

static void c45_setup(const struct clin_capacity_need* need,
					  clin_capacity_ticket* nether) {
	flag(true);
	clin_capacity_set_budget_provider(budget);
	s_mem1 = 64u << 20;
	s_mem2 = 32u << 20;
	host_reset(0, 100);
	assert(clin_world_payload_bind_view(0, 1)); /* the guest stays in OW */
	c43_ring(0, 100, 4);
	*nether = 0;
	assert(clin_capacity_reserve_world(1, 200, need, nether) == CLIN_CAP_OK);
	assert(clin_capacity_commit(*nether));
	host_reset(1, 200);
	c43_ring(1, 200, 1); /* the drained source: the host's 3x3 core only */
	assert(clin_world_payload_primary_slot() == 1);
	const struct client_world_context* n = client_ctx_registry_current(reg, 1);
	assert(n && n->bound_views == 1u);
}

static void test_c45_departing_credit(void) {
	const uint64_t wii_free_d6 = 5152768u, wii_free_s3 = 5271552u;
	const uint32_t wii_need = 1258376u;
	const struct clin_capacity_need need = {.mem1_bytes = wii_need,
		.mem2_bytes = 2654208u};
	clin_capacity_ticket nether = 0, ret = 0;
	struct hw_admit_diag rec;
	c45_setup(&need, &nether);
	uint64_t core = c43_ring_bytes(1);
	uint64_t net = wii_need - (core < wii_need ? core : wii_need);
	printf("C45 Wii arithmetic: %llu - %u - held1_net(Wii 1102168) < 0 -> old/C43 "
		   "refuse; E2: headroom %llu vs need 0. PC core resident %llu B, net %llu B\n",
		(unsigned long long)wii_free_d6, CLIN_CAP_MEM1_MARGIN,
		(unsigned long long)(wii_free_d6 - CLIN_CAP_MEM1_MARGIN),
		(unsigned long long)core, (unsigned long long)net);
	assert(net > wii_free_d6 - CLIN_CAP_MEM1_MARGIN); /* C43 alone refuses */

	/* (1) RED: the exact Wii request 2 (b29_d6) admits, with the diag row. */
	s_mem1 = wii_free_d6;
	while(clin_admit_diag_pop(&rec)) {}
	clin_capacity_set_reply_sender(c43_reply);
	c45_reserve_rpc(2, wii_need);
	bool popped = clin_admit_diag_pop(&rec);
	check(s_c43_res == CLIN_CAP_OK && s_c43_ticket,
		"C45 Wii b29_d6 return at 5,152,768 B admits (RED: old and C43 rules refuse)");
	check(popped && rec.branch == HW_ADMIT_BRANCH_SHARE_RESIDENT
			&& rec.result == CLIN_CAP_OK && rec.would_refuse_old
			&& rec.held1_gross == wii_need && rec.held1_net == net
			&& rec.departing_credit == net
			&& rec.credit_guard == HW_ADMIT_CREDIT_APPLIED,
		"C45 admit_diag: departing_credit = the Nether remainder, guard applied");
	if(s_c43_ticket)
		assert(clin_capacity_release(s_c43_ticket));
	s_mem1 = wii_free_s3;
	c45_reserve_rpc(3, wii_need);
	check(s_c43_res == CLIN_CAP_OK && s_c43_ticket,
		"C45 Wii b29_s3 return at 5,271,552 B admits (RED: refuses)");
	if(s_c43_ticket)
		assert(clin_capacity_release(s_c43_ticket));

	/* (2) Genuinely short: the margin is never eaten (need 0, credit all). */
	s_mem1 = CLIN_CAP_MEM1_MARGIN - 1u;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1
			&& ret == 0,
		"C45 one byte under the 4 MiB margin refuses");
	s_mem1 = CLIN_CAP_MEM1_MARGIN;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_OK && ret,
		"C45 exactly the margin admits the zero-need return");
	if(ret)
		assert(clin_capacity_release(ret));
	ret = 0;

	/* (3) Respawn: a guest respawn reaching share_resident is never
	 * credited (it is not the host leaving the Nether). */
	s_mem1 = wii_free_d6;
	while(clin_admit_diag_pop(&rec)) {}
	c45_reserve_rpc(CLIN_RESPAWN_CAP_ID_BIT | 1u, wii_need);
	popped = clin_admit_diag_pop(&rec);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && popped && rec.respawn
			&& rec.branch == HW_ADMIT_BRANCH_SHARE_RESIDENT
			&& rec.departing_credit == 0
			&& rec.credit_guard == HW_ADMIT_CREDIT_RESPAWN,
		"C45 a guest respawn gets no departing credit (refuses at the Wii budget)");
	clin_capacity_set_reply_sender(NULL);

	/* (4) Rollback after admission: the credit is decision-local. The
	 * admitted share is released (rollback), the Nether ticket stays held in
	 * full, the source ring restores (RESTORING) into its own ticket, and the
	 * next decision recomputes from live residency: the credit is never more
	 * than the ticket's still-unallocated remainder. */
	s_mem1 = wii_free_d6;
	assert(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_OK && ret);
	assert(clin_capacity_release(ret)); /* the transfer rolled back */
	ret = 0;
	check(held_is(need.mem1_bytes, need.mem2_bytes, 1),
		"C45 rollback: the Nether ticket is still held in full (gross)");
	clin_capacity_ticket pin = 0;
	s_mem1 = 64u << 20;
	assert(clin_capacity_reserve_world(1, 200, &need, &pin) == CLIN_CAP_OK && pin);
	s_mem1 = wii_free_d6;
	check(clin_capacity_reserve_world(0, 100, &need, &ret) == CLIN_CAP_NO_MEM1
			&& ret == 0,
		"C45 rollback: a later decision without the guards charges the remainder again");
	assert(clin_capacity_release(pin));
	c43_ring(1, 200, 4); /* RESTORING regrew the source ring */
	uint64_t full = c43_ring_bytes(1);
	uint64_t net_full = wii_need - (full < wii_need ? full : wii_need);
	while(clin_admit_diag_pop(&rec)) {}
	clin_capacity_set_reply_sender(c43_reply);
	c45_reserve_rpc(4, wii_need);
	popped = clin_admit_diag_pop(&rec);
	check(s_c43_res == CLIN_CAP_OK && popped && rec.departing_credit == net_full
			&& rec.departing_credit <= net && rec.held1_net == net_full,
		"C45 retry after restore: credit = need - min(need, live resident) only");
	if(s_c43_ticket)
		assert(clin_capacity_release(s_c43_ticket));
	clin_capacity_set_reply_sender(NULL);
	assert(clin_capacity_release(nether));
	check(held_is(0, 0, 0), "C45 (1-4) leave no capacity held");

	/* (5) Guest in the Nether too: the host's return to OW has no
	 * guest-bound OW to share (branch new) and nothing is credited. */
	c45_setup(&need, &nether);
	guest_move(1, 200);
	const struct client_world_context* n = client_ctx_registry_current(reg, 1);
	assert(n && (n->bound_views & 2u));
	s_mem1 = wii_free_d6;
	while(clin_admit_diag_pop(&rec)) {}
	clin_capacity_set_reply_sender(c43_reply);
	c45_reserve_rpc(5, wii_need);
	popped = clin_admit_diag_pop(&rec);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && popped
			&& rec.branch != HW_ADMIT_BRANCH_SHARE_RESIDENT
			&& rec.departing_credit == 0,
		"C45 guest in the Nether: no departing credit, the return refuses");
	clin_capacity_set_reply_sender(NULL);
	assert(clin_capacity_release(nether));

	/* (6) Guest ENTERING the Nether (a second ticket names it) while still
	 * viewing OW: share_resident, guard other_ticket, no credit. */
	c45_setup(&need, &nether);
	pin = 0;
	assert(clin_capacity_reserve_world(1, 200, &need, &pin) == CLIN_CAP_OK && pin);
	s_mem1 = wii_free_d6;
	while(clin_admit_diag_pop(&rec)) {}
	clin_capacity_set_reply_sender(c43_reply);
	c45_reserve_rpc(6, wii_need);
	popped = clin_admit_diag_pop(&rec);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && popped
			&& rec.branch == HW_ADMIT_BRANCH_SHARE_RESIDENT
			&& rec.departing_credit == 0
			&& rec.credit_guard == HW_ADMIT_CREDIT_OTHER_TICKET,
		"C45 a second ticket on the departing Nether: no credit, refuses");
	clin_capacity_set_reply_sender(NULL);
	assert(clin_capacity_release(pin));
	assert(clin_capacity_release(nether));
	check(held_is(0, 0, 0), "C45 fixture leaves no capacity held");
	s_mem1 = 64u << 20; /* later wire tests budget from the default */
	clin_capacity_set_budget_provider(NULL);
	flag(false);
}

/* C47 ADMITREUSE (FABLE-ADMITREUSE; build #9 b31_d6 request 3): the guest's
 * Nether entry after the host's return is a NEW-branch reserve with no held
 * tickets: Arena1 5,152,768 - 4 MiB = 958,464 B headroom < need 1,258,376
 * (81 columns; 656 shells) -> no_mem1, while the chunk shell pool had
 * [slabs 41, live 648, free 664, fallback 0]. A free slot serves a shell with
 * no malloc, so min(free - holdback 80 - other tickets' unfilled shells, need
 * shells) x the slot stride (1,152 on the Wii) comes off the SHELL part:
 * 584 x 1,152 = 672,768 -> charged 585,608 <= 958,464 -> admitted. */
/* The Wii's view (PC's 64-bit struct chunk differs): slot stride 1,152, need
 * charge 1,252 per shell (b31_d6; world_local_shared_capacity_shell_charge). */
static struct clin_capacity_shell_view s_c47_view;
static void c47_view(struct clin_capacity_shell_view* out) { *out = s_c47_view; }
static void c47_pool_set(uint32_t slabs, uint32_t live, uint32_t free_slots,
						 uint32_t fallback) {
	s_c47_view.pool = (struct chunk_shell_pool_stats) {.slabs = slabs,
		.live = live, .free_slots = free_slots, .fallback_live = fallback,
		.slab_bytes = slabs * 36896u, .slot_stride = 1152u};
	s_c47_view.shell_charge = 1252u;
}

static void c47_reserve_rpc(uint32_t id, uint8_t slot, uint32_t gen,
							uint32_t mem1, uint32_t shells) {
	s_c43_res = CLIN_CAP_BUSY;
	s_c43_ticket = 0;
	clin_process(&(struct client_rpc) {.type = CRPC_CAPACITY_REQUEST,
		.world_generation = gen,
		.payload.capacity_request = {.request_id = id, .op = CLIN_CAP_OP_RESERVE,
			.slot = slot, .mem1_bytes = mem1, .mem2_bytes = 2654208u,
			.mem1_shells = shells}});
}

/* One wire decision; returns its admit_diag record. */
static struct hw_admit_diag c47_decide(uint32_t id, uint8_t slot, uint32_t gen,
									   uint32_t mem1, uint32_t shells) {
	struct hw_admit_diag rec;
	while(clin_admit_diag_pop(&rec)) {}
	memset(&rec, 0, sizeof rec);
	c47_reserve_rpc(id, slot, gen, mem1, shells);
	bool popped = clin_admit_diag_pop(&rec);
	assert(popped);
	return rec;
}

static void c47_release_reply(void) {
	if(s_c43_res == CLIN_CAP_OK && s_c43_ticket)
		assert(clin_capacity_release(s_c43_ticket));
	s_c43_ticket = 0;
}

/* r2 (Sol R44): the view ring's centre is its player's column. */
static struct entity s_c47_host;
static void c47_host_at(uint8_t index, uint32_t gen, int ring) {
	host_reset(index, gen);
	memset(&s_c47_host, 0, sizeof s_c47_host);
	s_c47_host.pos[0] = 8.5f; s_c47_host.pos[1] = 70.0f; s_c47_host.pos[2] = 8.5f;
	gstate.players[0].local_player = &s_c47_host;
	if(ring >= 0)
		c43_ring(index, gen, ring);
}

static void test_c47_shell_credit(void) {
	const uint64_t wii_free = 5152768u;
	const uint32_t need1 = 1258376u, shells = 656u;
	struct hw_admit_diag rec;
	struct entity* saved_player = gstate.players[0].local_player;
	flag(true);
	clin_capacity_set_budget_provider(budget);
	clin_capacity_set_shell_view_provider(c47_view);
	clin_capacity_set_reply_sender(c43_reply);
	s_mem1 = 64u << 20;
	s_mem2 = 32u << 20;
	/* host back in OW (primary slot 0), its 81-column ring complete (b31_d6:
	 * the pool's 648 live shells are exactly one 81-column ring), no ticket */
	c47_host_at(0, 100, 4);
	check(held_is(0, 0, 0), "C47 fixture: no ticket held (b31_d6 held1 0)");

	/* (0) plumbing: the shell count and the per-shell charge are the need's */
	uint32_t n81 = 0;
	assert(world_local_shared_capacity_mem1_need(81, &n81));
	uint32_t charge = world_local_shared_capacity_shell_charge();
	printf("C47 PC need(81) %u B, shells %u x charge %u B (Wii 1,258,376 = 656 x "
		   "1,252 + 437,064)\n", n81, world_local_shared_capacity_shells(81), charge);
	check(world_local_shared_capacity_shells(81) == shells
			&& world_local_shared_capacity_shells(0) == 0
			&& (uint64_t)shells * charge < n81
			&& (uint64_t)shells * 1252u <= need1 && CLIN_CAP_SHELL_HOLDBACK == 80u,
		"C47 shells(81) = 656 = (81+1) x 8, inside the need; holdback 80");

	/* (1) RED: b31_d6 request 3 exactly. */
	s_mem1 = wii_free;
	c47_pool_set(41, 648, 664, 0);
	rec = c47_decide(3, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && s_c43_ticket,
		"C47 Wii b31_d6 guest Nether entry at 5,152,768 B admits (RED: no_mem1, short 299,912)");
	check(rec.branch == HW_ADMIT_BRANCH_NEW && rec.would_refuse_old
			&& rec.shell_read && rec.shell_guard == HW_ADMIT_SHELL_APPLIED
			&& rec.shell_pool[0] == 41 && rec.shell_pool[1] == 648
			&& rec.shell_pool[2] == 664 && rec.shell_pool[3] == 0
			&& rec.need_shells == shells && rec.shell_promised == 0
			&& rec.shell_holdback == 80 && rec.credit_shells == 584
			&& rec.ring_read && rec.ring_outstanding == 0
			&& rec.credit_bytes == 672768u && rec.charged_mem1 == 585608u
			&& rec.held1_net == 0 && rec.req_mem1 == need1,
		"C47 admit_diag v4: credit 584 shells = 672,768 B, charged 585,608, guard applied");
	check(held_is(need1, 2654208u, 1),
		"C47 the ticket stores the FULL need (the credit is never stored)");
	c47_release_reply();

	/* (2) Edge: free 341 -> 261 shells = 300,672 -> charged 957,704 admits;
	 * free 340 -> 299,520 -> charged 958,856 > 958,464 refuses. */
	c47_pool_set(41, 971, 341, 0);
	rec = c47_decide(4, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && rec.credit_shells == 261
			&& rec.charged_mem1 == 957704u,
		"C47 edge: 341 free shells admit (charged 957,704 <= 958,464)");
	c47_release_reply();
	c47_pool_set(41, 972, 340, 0);
	rec = c47_decide(5, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_shells == 260
			&& rec.charged_mem1 == 958856u && rec.shell_guard == HW_ADMIT_SHELL_APPLIED
			&& held_is(0, 0, 0),
		"C47 edge: 340 free shells refuse (charged 958,856 > 958,464), nothing held");
	c47_release_reply();

	/* (3) Guards: each gives no credit and today's rule (refuse at b31_d6). */
	c47_pool_set(41, 648, 664, 1);
	rec = c47_decide(6, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.charged_mem1 == need1
			&& rec.shell_guard == HW_ADMIT_SHELL_POOL_UNHEALTHY,
		"C47 guard: a live fallback shell -> pool_unhealthy, no credit, refuses");
	c47_release_reply();
	c47_pool_set(0, 0, 664, 0);
	rec = c47_decide(7, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_POOL_UNHEALTHY,
		"C47 guard: no slab -> pool_unhealthy, no credit, refuses");
	c47_release_reply();
	c47_pool_set(41, 648, 664, 0);
	rec = c47_decide(8, 1, 300, need1, 0);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_NO_SHELL_PART,
		"C47 guard: a request with no shell count (legacy) -> no_shell_part, refuses");
	c47_release_reply();
	rec = c47_decide(9, 1, 300, need1, need1 / 1252u + 1u);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_NO_SHELL_PART,
		"C47 guard: shells x charge > need -> no_shell_part, refuses");
	c47_release_reply();
	rec = c47_decide(CLIN_RESPAWN_CAP_ID_BIT | 2u, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.respawn && rec.credit_bytes == 0
			&& rec.branch == HW_ADMIT_BRANCH_NEW
			&& rec.shell_guard == HW_ADMIT_SHELL_RESPAWN,
		"C47 guard: a guest respawn reserve -> respawn, no credit, refuses");
	c47_release_reply();
	c47_pool_set(41, 1280, 16, 0); /* b31_d6:449, before the host's return */
	rec = c47_decide(10, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_ZERO_AVAIL,
		"C47 guard: 16 free shells (< holdback) -> zero_avail, refuses");
	c47_release_reply();

	/* (4) Share branch: a second ticket for the held slot's world gets no
	 * shell credit (guard branch, pool not read). */
	c47_pool_set(41, 648, 664, 0);
	s_mem1 = 64u << 20;
	rec = c47_decide(11, 1, 300, need1, shells);
	clin_capacity_ticket owner = s_c43_ticket;
	assert(s_c43_res == CLIN_CAP_OK && owner);
	rec = c47_decide(12, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && rec.branch == HW_ADMIT_BRANCH_SHARE_HELD
			&& !rec.shell_read && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_BRANCH,
		"C47 guard: a share decision -> branch, no shell credit");
	c47_release_reply();

	/* (5) Shells promised to another ticket come off first. The owner ticket
	 * (656 shells, RESERVED, nothing resident) is in slot 1; the host moves
	 * there (primary 1) and a NEW reserve names slot 0 at another world. */
	c47_host_at(1, 300, 4); /* its ring complete: only the ticket's promise */
	assert(clin_world_payload_primary_slot() == 1);
	rec = c47_decide(13, 0, 400, need1, shells);
	check(rec.branch == HW_ADMIT_BRANCH_NEW && rec.shell_promised == shells
			&& rec.credit_shells == 0 && rec.shell_guard == HW_ADMIT_SHELL_ZERO_AVAIL,
		"C47 guard: another RESERVED ticket's 656 unfilled shells -> avail 0, no credit");
	c47_release_reply();
	uint64_t held1 = rec.held1_net;
	s_mem1 = CLIN_CAP_MEM1_MARGIN + held1 + need1 - 1u; /* fits only with credit */
	rec = c47_decide(14, 0, 400, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.shell_guard == HW_ADMIT_SHELL_ZERO_AVAIL,
		"C47 promised: 664 free - 80 - 656 promised refuses one byte under the full need");
	c47_release_reply();
	c47_pool_set(41, 648, 664 + shells, 0);
	rec = c47_decide(15, 0, 400, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && rec.shell_promised == shells
			&& rec.credit_shells == 584 && rec.credit_bytes == 672768u,
		"C47 promised: 1,320 free - 80 - 656 promised = 584 credited, admits");
	c47_release_reply();
	/* The owner commits: its world's resident chunks leave the promise
	 * (recomputed from live residency at every decision). */
	assert(clin_capacity_commit(owner));
	c47_pool_set(41, 648, 800, 0);
	s_mem1 = 64u << 20;
	rec = c47_decide(16, 0, 400, need1, shells);
	struct clin_world_payload_memory m;
	assert(clin_world_payload_memory(1, &m));
	check(m.terrain.chunks == 648u && rec.shell_promised == shells - 648u
			&& rec.ring_outstanding == 0 && rec.credit_shells == shells,
		"C47 promised: a COMMITTED ticket's resident chunks are not promised again");
	c47_release_reply();
	assert(clin_capacity_release(owner));

	/* (6) Rollback / retry: the credit is decision-local. An admitted ticket
	 * released (rollback) leaves nothing; a retry with fewer free shells is
	 * credited only what the pool holds now; an admitted ticket's own shells
	 * are promised to every later decision. */
	c47_host_at(0, 100, 4);
	/* PORTAL-F1: b31_d6's Nether does not exist on the client (it was retired
	 * when the host returned). Step (5) left this fixture's slot 1 world
	 * behind unviewed; an existing unviewed world of the requested generation
	 * is F1's own case (test_portal_f1_return_resident), not this one. */
	client_ctx_registry_retire(reg, 1);
	s_mem1 = wii_free;
	c47_pool_set(41, 648, 664, 0);
	rec = c47_decide(17, 1, 300, need1, shells);
	clin_capacity_ticket first = s_c43_ticket;
	assert(s_c43_res == CLIN_CAP_OK && first && rec.credit_shells == 584);
	assert(clin_capacity_release(first)); /* the transfer rolled back */
	check(held_is(0, 0, 0), "C47 rollback: nothing held after the release");
	c47_pool_set(41, 971, 341, 0);
	rec = c47_decide(18, 1, 300, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && rec.credit_shells == 261
			&& rec.charged_mem1 == 957704u,
		"C47 retry: credit recomputed from the pool now (261, not the earlier 584)");
	c47_release_reply();
	c47_pool_set(41, 648, 664, 0);
	clin_capacity_ticket keep = 0;
	s_mem1 = 64u << 20;
	struct clin_capacity_need nd = {.mem1_bytes = need1, .mem2_bytes = 2654208u,
		.mem1_shells = shells};
	assert(clin_capacity_reserve_world(1, 300, &nd, &keep) == CLIN_CAP_OK && keep);
	c47_host_at(1, 300, 4);
	rec = c47_decide(19, 0, 400, need1, shells);
	check(rec.shell_promised == shells && rec.credit_shells == 0,
		"C47 an admitted (credited) ticket's own shells are promised to the next decision");
	c47_release_reply();
	assert(clin_capacity_release(keep));
	check(held_is(0, 0, 0), "C47 fixture leaves no capacity held");

	/* (7) r2, Sol R44 exactly: the host returned to a distant spot of the
	 * resident OW with 25/81 columns installed (presentation needs radius 2;
	 * the rest streams later, unticketed); the guest (its 72-shell source
	 * core) then asks for the Nether. 27 slabs, 272 live, 592 free. Without
	 * the ring demand: credit 512 -> charged 668,552 <= 958,464 -> admitted,
	 * though the host still needs 448 shells. With it: 592 - 80 - 448 = 64
	 * shells = 73,728 -> charged 1,184,648 -> refused. */
	c47_host_at(0, 500, 2);
	s_mem1 = wii_free;
	c47_pool_set(27, 272, 592, 0);
	rec = c47_decide(20, 1, 600, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.ring_read
			&& rec.ring_outstanding == 448u && rec.credit_shells == 64u
			&& rec.charged_mem1 == 1184648u && held_is(0, 0, 0),
		"C47 r2 Sol R44: an unfinished host ring (25/81) takes 448 shells first -> refuses (RED: admits, charged 668,552)");
	c47_release_reply();
	/* The request's OWN actor leaving that world keeps only its arrival core
	 * (source drain): the host's transfer hold with this request id. */
	clin_process(&(struct client_rpc) {.type = CRPC_TRANSFER_HOLD,
		.payload.transfer_hold = {.request_id = 21, .actor_slot = 0,
			.actor_generation = 0, .begin = true}});
	assert(clin_transfer_actor_held(0) && clin_transfer_actor_request_id(0) == 21u);
	rec = c47_decide(22, 1, 600, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.ring_outstanding == 448u,
		"C47 r2: another request's hold does not shrink the host's ring target");
	c47_release_reply();
	rec = c47_decide(21, 1, 600, need1, shells);
	check(s_c43_res == CLIN_CAP_OK && rec.ring_outstanding == 0
			&& rec.credit_shells == 512u && rec.charged_mem1 == 668552u,
		"C47 r2: the requesting actor's own source view counts its 3x3 core only");
	c47_release_reply();
	clin_process(&(struct client_rpc) {.type = CRPC_TRANSFER_HOLD,
		.payload.transfer_hold = {.request_id = 21, .actor_slot = 0,
			.actor_generation = 0, .begin = false}});
	assert(!clin_transfer_actor_held(0));
	/* Unreadable ring: no credit (ring_unknown). A fresh OW generation with
	 * its ring complete (the b31_d6 shape again). */
	c47_host_at(0, 700, 4);
	c47_pool_set(41, 648, 664, 0);
	gstate.players[0].local_player = NULL;
	rec = c47_decide(23, 1, 800, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_RING_UNKNOWN,
		"C47 r2 guard: a live view without a player -> ring_unknown, no credit, refuses");
	c47_release_reply();
	gstate.players[0].local_player = &s_c47_host;
	rec = c47_decide(24, 1, 800, need1, shells + COLUMN_HEIGHT);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.credit_bytes == 0
			&& rec.shell_guard == HW_ADMIT_SHELL_RING_UNKNOWN,
		"C47 r2 guard: a shell count that is no square ring -> ring_unknown, refuses");
	c47_release_reply();
	rec = c47_decide(25, 1, 800, need1, shells);
	if(s_c43_res != CLIN_CAP_OK)
		printf("C47 r2 b31 recheck: res %u guard %u ring %u promised %u credit %u\n",
			(unsigned)s_c43_res, rec.shell_guard, rec.ring_outstanding,
			rec.shell_promised, rec.credit_shells);
	check(s_c43_res == CLIN_CAP_OK && rec.credit_shells == 584u,
		"C47 r2: b31_d6 (rings complete) still admits after the guards");
	c47_release_reply();
	check(held_is(0, 0, 0), "C47 r2 fixture leaves no capacity held");
	gstate.players[0].local_player = saved_player;

	clin_capacity_set_reply_sender(NULL);
	clin_capacity_set_shell_view_provider(NULL);
	clin_capacity_set_budget_provider(NULL);
	s_mem1 = 64u << 20;
	flag(false);
}

/* PORTAL-F1 (merge/PORTAL-REFUSAL-1201.md; real Wii, released d81ec23d7,
 * 2026-12-01 21:22:42 + 21:23:05, toast "no MEM1 n0.5 f4.5 h0.0M"): the guest
 * entered the Nether, the host followed (share), the guest left the game, and
 * the host's return to the Overworld was refused. The Overworld (slot 0) was
 * still resident -- never retired, drained to the arrival core, and the
 * landing joins it (clin_world_payload_prepare_landing) -- but with no view
 * on it the request took the NEW branch and was charged a complete new world:
 * need 1,258,376 - full shell credit 656 x 1,152 = 502,664 B against Arena1
 * 4,666,163..4,696,967 - 4 MiB (short by at most 30,805 B).
 * F1: what that world still holds, measured at the decision, is not charged:
 * its chunk shells count like free pool slots and its section dictionary /
 * render-list buffers come off the need's non-shell part. */
static struct entity s_f1_guest;
static void f1_unload(w_coord_t cx, w_coord_t cz, uint8_t index, uint32_t gen) {
	clin_process(&(struct client_rpc) {.type = CRPC_UNLOAD_CHUNK,
		.world_index = index, .world_generation = gen,
		.payload.unload_chunk = {.x = cx, .z = cz}});
}

/* The table bytes a drained world keeps (the dictionary DATA buffer + the
 * render lists; not the index, which shrinks), from the public accessors
 * only (as c43_ring_bytes). */
static uint64_t f1_tables(unsigned slot, uint64_t* chunks) {
	struct clin_world_payload_memory m;
	struct clin_world_payload p;
	assert(clin_world_payload_memory(slot, &m)
		&& clin_world_payload_of_slot(slot, &p) && p.terrain);
	uint64_t r = p.terrain->sections->data
		? (uint64_t)p.terrain->sections->freelist_cap
			* sizeof(*p.terrain->sections->data) : 0;
	assert(r <= m.terrain.dict_bytes);
	for(unsigned v = 0; v < WORLD_RENDER_VIEWS; v++)
		r += p.terrain->render_views[v].capacity * sizeof(struct chunk*);
	if(chunks)
		*chunks = m.terrain.chunks;
	return r;
}

/* Host + guest both in the Nether (slot 1, gen 200), the Overworld (slot 0,
 * gen 100) left behind with no view on it. */
static void f1_setup(const struct clin_capacity_need* nd,
					 clin_capacity_ticket* guest_ticket) {
	flag(true);
	clin_capacity_set_budget_provider(budget);
	clin_capacity_set_shell_view_provider(c47_view);
	clin_capacity_set_reply_sender(c43_reply);
	s_mem1 = 64u << 20;
	s_mem2 = 32u << 20;
	c47_pool_set(41, 648, 664, 0);
	c47_host_at(0, 100, 4); /* the host's 81-column Overworld ring */
	*guest_ticket = 0;
	assert(clin_capacity_reserve_world(1, 200, nd, guest_ticket) == CLIN_CAP_OK);
	assert(clin_capacity_commit(*guest_ticket));
	guest_move(1, 200);
	c43_ring(1, 200, 4);
	memset(&s_f1_guest, 0, sizeof s_f1_guest);
	s_f1_guest.pos[0] = 8.5f;
	s_f1_guest.pos[1] = 70.0f;
	s_f1_guest.pos[2] = 8.5f;
	gstate.players[1].local_player = &s_f1_guest;
	host_reset(1, 200); /* the host joins the guest's Nether */
	gstate.players[0].local_player = &s_c47_host;
	const struct client_world_context* ow = client_ctx_registry_current(reg, 0);
	const struct client_world_context* ne = client_ctx_registry_current(reg, 1);
	assert(clin_world_payload_primary_slot() == 1 && ow && ne);
	assert(ow->server_generation == 100 && !ow->bound_views);
	assert(ne->bound_views == 3u && clin_world_payload_ready(0));
}

static void test_portal_f1_return_resident(void) {
	const uint32_t need1 = 1258376u, shells = 656u;
	const struct clin_capacity_need nd = {.mem1_bytes = need1,
		.mem2_bytes = 2654208u, .mem1_shells = shells};
	struct entity* saved0 = gstate.players[0].local_player;
	struct entity* saved1 = gstate.players[1].local_player;
	struct hw_admit_diag rec;
	clin_capacity_ticket guest = 0;
	f1_setup(&nd, &guest);

	/* (0) PROOF the credit rests on: draining the Overworld to the arrival
	 * core keeps its dictionary data buffer and its render lists. Only the
	 * dictionary index may shrink (m-dict.h). */
	struct clin_world_payload ow;
	assert(clin_world_payload_of_slot(0, &ow) && ow.terrain);
	uint64_t chunks_full = 0, chunks_core = 0;
	uint64_t tables_full = f1_tables(0, &chunks_full);
	size_t data_cap_full = ow.terrain->sections->freelist_cap;
	size_t index_full = ((size_t)ow.terrain->sections->mask + 1u)
		* sizeof(*ow.terrain->sections->index);
	for(w_coord_t dz = -4; dz <= 4; dz++)
		for(w_coord_t dx = -4; dx <= 4; dx++)
			if(dx < -1 || dx > 1 || dz < -1 || dz > 1)
				f1_unload(dx, dz, 0, 100);
	uint64_t tables_core = f1_tables(0, &chunks_core);
	size_t index_core = ((size_t)ow.terrain->sections->mask + 1u)
		* sizeof(*ow.terrain->sections->index);
	printf("F1 drain: chunks %llu -> %llu, data + render tables %llu -> %llu B, "
		   "index %llu -> %llu B, dict data cap %llu -> %llu entries\n",
		(unsigned long long)chunks_full, (unsigned long long)chunks_core,
		(unsigned long long)tables_full, (unsigned long long)tables_core,
		(unsigned long long)index_full, (unsigned long long)index_core,
		(unsigned long long)data_cap_full,
		(unsigned long long)ow.terrain->sections->freelist_cap);
	check(chunks_full == 81u * COLUMN_HEIGHT && chunks_core == 9u * COLUMN_HEIGHT
			&& ow.terrain->sections->freelist_cap == data_cap_full
			&& tables_core == tables_full && tables_core > 0
			&& index_core <= index_full,
		"F1 proof: a world drained to its 3x3 core keeps its dictionary data "
		"buffer and render lists unchanged (only the index may shrink)");
	/* the need's non-shell part (437,064) less its dictionary-index charge,
	 * by hand from world.c's need: 81 columns -> 256 buckets, (2 x 256 + 81)
	 * index words + 3 x 128 rounding; the index regrows, so it stays charged */
	const uint64_t index_charge = (2u * 256u + 81u)
		* sizeof(*ow.terrain->sections->index) + 3u * 128u;
	const uint64_t non_shell = need1 - (uint64_t)shells * 1252u - index_charge;
	const uint64_t table_credit = tables_core < non_shell ? tables_core : non_shell;
	/* full shell credit with F1 (584 free + 72 resident >= 656); before F1
	 * min(664 - 80, 656) = 584 shells */
	const uint64_t old_charge = need1 - 584u * 1152u;
	const uint64_t new_charge = need1 - (uint64_t)shells * 1152u - table_credit;
	printf("F1 charge: before %llu B, F1 %llu B (table credit %llu B, "
		   "PC-measured; Wii tables are larger)\n",
		(unsigned long long)old_charge, (unsigned long long)new_charge,
		(unsigned long long)table_credit);
	assert(new_charge < old_charge);

	/* T2: the guest is still in the Nether (its ticket committed, resident). */
	uint64_t gross = 0;
	clin_capacity_held(&gross, NULL, NULL);
	uint64_t ring = c43_ring_bytes(1);
	uint64_t net = gross - (ring < gross ? ring : gross);
	/* its ticket still promises 656 - 648 = 8 shells: 664 - 80 - 8 free
	 * slots + 72 resident = 648 of the 656 shells credited */
	const uint64_t t2_charge = need1 - 648u * 1152u - table_credit;
	s_mem1 = CLIN_CAP_MEM1_MARGIN + net + t2_charge;
	rec = c47_decide(40, 0, 100, need1, shells);
	if(s_c43_res != CLIN_CAP_OK)
		printf("F1 T2: res %u branch %u guard %u charged %u credit %u/%u ring %u "
			   "promised %u\n", (unsigned)s_c43_res, rec.branch, rec.shell_guard,
			rec.charged_mem1, rec.credit_bytes, rec.credit_shells,
			rec.ring_outstanding, rec.shell_promised);
	check(s_c43_res == CLIN_CAP_OK && s_c43_ticket
			&& rec.branch == HW_ADMIT_BRANCH_NEW
			&& rec.charged_mem1 == t2_charge
			&& rec.credit_bytes == need1 - t2_charge
			&& rec.credit_shells == 648u && rec.shell_promised == 8u
			&& rec.shell_guard == HW_ADMIT_SHELL_APPLIED,
		"F1 T2: return to the resident unviewed Overworld, guest still in the "
		"Nether, admits at margin + held + F1 charge (RED: no_mem1)");
	c47_release_reply();
	s_mem1--;
	rec = c47_decide(41, 0, 100, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1 && !s_c43_ticket,
		"F1 T2 edge: one byte below the F1 line still refuses");

	/* T1: the guest left the game (view 1 gone, its ticket released): the
	 * tape. Arena1 at the top of the refused band admits. */
	struct client_world_context* ne = client_ctx_registry_current(reg, 1);
	assert(ne && client_ctx_unbind_view(ne, 1));
	gstate.players[1].local_player = NULL;
	assert(clin_capacity_release(guest));
	check(held_is(0, 0, 0),
		"F1 T1 fixture: nothing held after the guest left (the tape's h0.0)");
	s_mem1 = 4696967u; /* tape: f4.5, refused; 4,696,968 needed before F1 */
	rec = c47_decide(42, 0, 100, need1, shells);
	if(s_c43_res != CLIN_CAP_OK)
		printf("F1 T1: res %u branch %u guard %u charged %u credit %u/%u ring %u "
			   "promised %u\n", (unsigned)s_c43_res, rec.branch, rec.shell_guard,
			rec.charged_mem1, rec.credit_bytes, rec.credit_shells,
			rec.ring_outstanding, rec.shell_promised);
	check(s_c43_res == CLIN_CAP_OK && s_c43_ticket
			&& rec.branch == HW_ADMIT_BRANCH_NEW && rec.would_refuse_old
			&& rec.charged_mem1 == new_charge,
		"F1 T1: the 12-01 tape (Arena1 4,696,967 B, need 1,258,376, 656 "
		"shells, nothing held) admits (RED: no_mem1 n0.5 f4.5 h0.0M)");
	c47_release_reply();
	s_mem1 = CLIN_CAP_MEM1_MARGIN + new_charge - 1u;
	rec = c47_decide(43, 0, 100, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1,
		"F1 T1 edge: Arena1 one byte below margin + F1 charge refuses");
	/* an unhealthy pool keeps the table credit only (no shell credit) */
	c47_pool_set(41, 648, 664, 1);
	s_mem1 = CLIN_CAP_MEM1_MARGIN + need1 - table_credit;
	rec = c47_decide(44, 0, 100, need1, shells);
	check(s_c43_res == CLIN_CAP_OK
			&& rec.shell_guard == HW_ADMIT_SHELL_POOL_UNHEALTHY
			&& rec.credit_shells == 0 && rec.credit_bytes == table_credit,
		"F1: a live fallback shell drops the shell credit, keeps the tables");
	c47_release_reply();
	s_mem1--;
	rec = c47_decide(45, 0, 100, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1, "F1: ... and one byte less refuses");
	c47_pool_set(41, 648, 664, 0);

	/* T3 guards: no credit unless it is exactly the resident world. */
	s_mem1 = 4696967u;
	rec = c47_decide(46, 0, 100, need1, 0); /* legacy request, no shell part */
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.charged_mem1 == need1
			&& rec.shell_guard == HW_ADMIT_SHELL_NO_SHELL_PART,
		"F1 T3: a request without a shell part gets no credit");
	s_mem1 = CLIN_CAP_MEM1_MARGIN - 1u;
	rec = c47_decide(47, 0, 100, need1, shells);
	check(s_c43_res == CLIN_CAP_NO_MEM1,
		"F1 T3: Arena1 below the 4 MiB margin refuses whatever is resident");
	s_mem1 = 4696967u;
	rec = c47_decide(48, 0, 101, need1, shells); /* another generation */
	check(s_c43_res == CLIN_CAP_NO_MEM1 && rec.charged_mem1 == old_charge,
		"F1 T3: another generation of the slot is a new world (no F1 credit)");
	client_ctx_registry_retire(reg, 0); /* the Overworld is being torn down */
	rec = c47_decide(49, 0, 100, need1, shells);
	check(s_c43_res != CLIN_CAP_OK, "F1 T3: a retiring Overworld is not credited");
	check(held_is(0, 0, 0), "F1 fixture leaves no capacity held");

	gstate.players[0].local_player = saved0;
	gstate.players[1].local_player = saved1;
	clin_capacity_set_reply_sender(NULL);
	clin_capacity_set_shell_view_provider(NULL);
	clin_capacity_set_budget_provider(NULL);
	s_mem1 = 64u << 20;
	flag(false);
}

static struct clin_landing landing(uint32_t token, unsigned slot, uint32_t gen,
								   w_coord_t x, w_coord_t z, int r) {
	return (struct clin_landing) {.token = token, .slot = slot,
								  .generation = gen, .x = x, .z = z,
								  .radius = r};
}

static void test_landing(void) {
	clin_landing_set_sender(sender);
	flag(false);
	struct clin_landing l = landing(7, 1, 300, 40, 40, 1);
	check(!clin_landing_arm(&l), "R1 flag OFF: a landing cannot be armed");

	flag(true);
	host_reset(0, 100);
	s_sends = s_refuse = 0;
	/* Landing at block (40,40) = column (2,2), radius 1 -> columns 1..3. */
	assert(clin_landing_arm(&l));
	check(clin_landing_poll() == CLIN_LANDING_WAITING && s_sends == 0,
		  "L1 armed before the world exists: WAITING");
	guest_move(1, 300); /* the world installs AND binds view 1 */
	check(clin_landing_poll() == CLIN_LANDING_WAITING && s_sends == 0,
		  "L1 world + view bound, no columns: WAITING");
	unsigned waited = 0;
	for(w_coord_t cx = 1; cx <= 3; cx++)
		for(w_coord_t cz = 1; cz <= 3; cz++) {
			if(cx == 3 && cz == 3)
				continue; /* the last column comes last */
			column(cx, cz, 1, 300);
			if(clin_landing_poll() == CLIN_LANDING_WAITING && s_sends == 0)
				waited++;
		}
	check(waited == 8, "L1 WAITING through all but the last near column");
	column(9, 9, 1, 300); /* an irrelevant far column */
	check(clin_landing_poll() == CLIN_LANDING_WAITING,
		  "L1 a column outside the radius does not count");
	column(3, 3, 1, 300);
	check(clin_landing_poll() == CLIN_LANDING_READY && s_sends == 1
			  && s_last_token == 7 && s_last_slot == 1 && s_last_gen == 300,
		  "L1 READY and reported on the frame the last column arrives");
	check(clin_landing_poll() == CLIN_LANDING_READY && s_sends == 1,
		  "L1 reported exactly once");

	/* L2: refused report retries. */
	s_sends = 0;
	s_refuse = 1;
	l = landing(8, 1, 300, 40, 40, 1);
	assert(clin_landing_arm(&l));
	check(clin_landing_poll() == CLIN_LANDING_REPORTING && s_sends == 1,
		  "L2 a refused report is retried, not lost");
	check(clin_landing_poll() == CLIN_LANDING_READY && s_sends == 2
			  && clin_landing_poll() == CLIN_LANDING_READY && s_sends == 2,
		  "L2 the retry reports once, never twice");

	/* L3: armed for a NEW generation while the slot still holds gen 300. */
	s_sends = 0;
	l = landing(9, 1, 301, 40, 40, 1);
	assert(clin_landing_arm(&l));
	check(clin_landing_poll() == CLIN_LANDING_WAITING,
		  "L3 armed while the previous world is still in the slot: WAITING");
	guest_move(1, 301);
	(void)clin_landing_poll(); /* seen; no columns yet */
	guest_move(1, 302);		   /* replaced before it was ready */
	check(clin_landing_poll() == CLIN_LANDING_STALE && s_sends == 0,
		  "L3 the world replaced after it was seen: STALE, nothing reported");
	column(2, 2, 1, 302);
	check(clin_landing_poll() == CLIN_LANDING_STALE && s_sends == 0,
		  "L3 a stale landing never reports later");

	/* L4: radius 0 and negative coordinates. */
	s_sends = 0;
	l = landing(10, 1, 302, -1, -17, 0); /* column (-1,-2) */
	assert(clin_landing_arm(&l));
	column(0, 0, 1, 302);
	check(clin_landing_poll() == CLIN_LANDING_WAITING,
		  "L4 the wrong column does not satisfy the landing");
	column(-1, -2, 1, 302);
	check(clin_landing_poll() == CLIN_LANDING_READY && s_sends == 1,
		  "L4 radius 0 + negative coordinates: the landing column alone");

	/* A flag flip cancels a pending landing. */
	l = landing(11, 1, 400, 0, 0, 0);
	assert(clin_landing_arm(&l));
	flag(true);
	check(clin_landing_state() == CLIN_LANDING_IDLE,
		  "R4 a flag flip cancels a pending landing");
	clin_landing_set_sender(NULL);
}

/* W: the wire consumers (CRPC_CAPACITY_REQUEST / CRPC_LANDING_ARM). */
static unsigned s_rep_n, s_rep_refuse;
static uint32_t s_rep_id;
static enum clin_capacity_result s_rep_res;
static clin_capacity_ticket s_rep_ticket;
static bool reply(uint32_t id, enum clin_capacity_result res,
				  clin_capacity_ticket t) {
	s_rep_n++;
	s_rep_id = id;
	s_rep_res = res;
	s_rep_ticket = t;
	if(s_rep_refuse) {
		s_rep_refuse--;
		return false;
	}
	return true;
}

static void cap_rpc(uint32_t id, uint8_t op, uint8_t slot, uint32_t m1,
					uint32_t m2, uint32_t ticket) {
	clin_process(&(struct client_rpc) {.type = CRPC_CAPACITY_REQUEST,
		.payload.capacity_request = {.request_id = id, .op = op, .slot = slot,
			.mem1_bytes = m1, .mem2_bytes = m2, .ticket = ticket}});
}

static void test_wire(void) {
	clin_capacity_set_budget_provider(budget);
	clin_capacity_set_reply_sender(reply);
	flag(true);
	host_reset(0, 100);
	s_rep_n = 0;
	cap_rpc(41, CLIN_CAP_OP_RESERVE, 1, 1u << 20, 1u << 20, 0);
	check(s_rep_n == 1 && s_rep_id == 41 && s_rep_res == CLIN_CAP_OK
			  && s_rep_ticket != 0 && held_is(1u << 20, 1u << 20, 1),
		  "W1 RESERVE over the wire: reply OK + ticket, capacity held");
	clin_capacity_ticket t = s_rep_ticket;
	cap_rpc(42, CLIN_CAP_OP_COMMIT, 0, 0, 0, t);
	check(s_rep_id == 42 && s_rep_res == CLIN_CAP_OK, "W1 COMMIT replies OK");
	cap_rpc(43, CLIN_CAP_OP_RELEASE, 0, 0, 0, t);
	check(s_rep_id == 43 && s_rep_res == CLIN_CAP_OK && held_is(0, 0, 0),
		  "W1 RELEASE replies OK and frees it");
	cap_rpc(44, CLIN_CAP_OP_RELEASE, 0, 0, 0, t);
	check(s_rep_id == 44 && s_rep_res == CLIN_CAP_BUSY,
		  "W1 a stale ticket answers BUSY");
	struct hw_admit_diag rec;
	while(clin_admit_diag_pop(&rec)) {}
	/* C42: the server's note names the actor and dimensions of request 45. */
	clin_admit_diag_note_request(45, HW_ADMIT_ACTOR_HOST, -1, 0);
	cap_rpc(45, CLIN_CAP_OP_RESERVE, 1, 200u << 20, 0, 0);
	check(s_rep_id == 45 && s_rep_res == CLIN_CAP_NO_MEM1 && s_rep_ticket == 0
			  && held_is(0, 0, 0),
		  "W2 a refusal is replied with its reason, nothing held");
	check(clin_admit_diag_pop(&rec) && rec.request_id == 45 && rec.op == CLIN_CAP_OP_RESERVE
			  && rec.result == CLIN_CAP_NO_MEM1 && rec.branch == HW_ADMIT_BRANCH_NEW
			  && rec.actor == HW_ADMIT_ACTOR_HOST && rec.from_dim == -1 && rec.to_dim == 0
			  && rec.budget_read && rec.arena1_free == s_mem1 && rec.held_mem1 == 0
			  && rec.margin_mem1 == CLIN_CAP_MEM1_MARGIN && rec.req_mem1 == (200u << 20)
			  && rec.ctx_read && rec.ticket == 0 && !rec.respawn
			  && !clin_admit_diag_pop(&rec),
		  "C42 a NO_MEM1 refusal records request/actor/dims/branch/free/held/margin/need");
	cap_rpc(48, CLIN_CAP_OP_RESERVE, 0, 1u << 20, 0, 0);
	check(clin_admit_diag_pop(&rec) && rec.request_id == 48
			  && rec.result == CLIN_CAP_BAD_SLOT && rec.branch == HW_ADMIT_BRANCH_NONE
			  && !rec.budget_read && !rec.ctx_read && rec.actor == HW_ADMIT_ACTOR_UNKNOWN
			  && rec.from_dim == HW_ADMIT_DIM_UNKNOWN,
		  "C42 a refusal before the budget records no invented values");
	cap_rpc(49, CLIN_CAP_OP_COMMIT, 0, 0, 0, 12345);
	check(clin_admit_diag_pop(&rec) && rec.request_id == 49
			  && rec.op == CLIN_CAP_OP_COMMIT && rec.result == CLIN_CAP_BUSY
			  && rec.branch == HW_ADMIT_BRANCH_OP,
		  "C42 a refused COMMIT (unknown ticket) is recorded");
	for(uint32_t i = 0; i < CLIN_ADMIT_DIAG_RING + 2u; i++)
		cap_rpc(60 + i, CLIN_CAP_OP_RESERVE, 0, 1u << 20, 0, 0);
	check(clin_admit_diag_pop(&rec) && rec.request_id == 62 && rec.lost == 2,
		  "C42 a full ring keeps the newest records and counts the lost");
	while(clin_admit_diag_pop(&rec)) {}
	s_rep_refuse = 1;
	cap_rpc(46, CLIN_CAP_OP_RESERVE, 1, 1u << 20, 0, 0);
	check(s_rep_id == 46 && s_rep_res == CLIN_CAP_OK && held_is(0, 0, 0),
		  "W3 a reservation whose reply the transport refused is not "
		  "stranded");
	/* Respawn has one outstanding capacity request. A refused reply must be
	 * retained because the server will wait for this exact ID before Join or
	 * another respawn, even when the answer is NO_MEM. */
	s_rep_refuse = 1;
	cap_rpc(0x40000001u, CLIN_CAP_OP_RESERVE, 1, 1u << 20, 0, 0);
	clin_capacity_ticket respawn_ticket = s_rep_ticket;
	check(s_rep_id == 0x40000001u && s_rep_res == CLIN_CAP_OK
			  && respawn_ticket && held_is(1u << 20, 0, 1),
		  "W6 respawn reservation survives a refused reply");
	cap_rpc(0x40000001u, CLIN_CAP_OP_RESERVE, 1, 1u << 20, 0, 0);
	check(s_rep_ticket == respawn_ticket && held_is(1u << 20, 0, 1),
		  "W6 duplicate respawn ID does not reserve twice");
	(void)clin_landing_poll();
	check(s_rep_id == 0x40000001u && s_rep_res == CLIN_CAP_OK
			  && s_rep_ticket == respawn_ticket && held_is(1u << 20, 0, 1),
		  "W6 frame retry delivers the same successful reply and ticket");
	cap_rpc(47, CLIN_CAP_OP_RELEASE, 1, 0, 0, respawn_ticket);
	check(held_is(0, 0, 0), "W6 acknowledged ticket releases once");
	s_rep_refuse = 1;
	cap_rpc(0x40000002u, CLIN_CAP_OP_RESERVE, 1, 200u << 20, 0, 0);
	unsigned refusal_calls = s_rep_n;
	(void)clin_landing_poll();
	check(s_rep_n == refusal_calls + 1 && s_rep_id == 0x40000002u
			  && s_rep_res == CLIN_CAP_NO_MEM1 && held_is(0, 0, 0),
		  "W6 a refused capacity result is also retried");

	/* Landing over the wire, stamped with the landing world. */
	clin_landing_set_sender(sender);
	s_sends = 0;
	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 700,
		.payload.landing_arm = {.token = 5, .x = 0, .z = 0, .radius = 0}});
	check(clin_landing_state() == CLIN_LANDING_WAITING,
		  "W4 CRPC_LANDING_ARM arms the stamped world's landing");
	guest_move(1, 700);
	column(0, 0, 1, 700);
	clin_update_drain(); /* the frame poll reports it */
	check(clin_landing_state() == CLIN_LANDING_READY && s_sends == 1
			  && s_last_token == 5 && s_last_gen == 700,
		  "W4 the per-frame poll reports READY for the armed landing");
	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 701,
		.payload.landing_arm = {.token = 6}});
	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 701,
		.payload.landing_arm = {.token = 5, .cancel = true}});
	check(clin_landing_state() == CLIN_LANDING_WAITING,
		  "W5 an old token cannot cancel the newer landing");
	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 701,
		.payload.landing_arm = {.token = 6, .cancel = true}});
	check(clin_landing_state() == CLIN_LANDING_IDLE,
		  "W5 a cancel disarms the landing");
	clin_capacity_set_reply_sender(NULL);
	clin_capacity_set_budget_provider(NULL);
	clin_landing_set_sender(NULL);
}

static struct server_rpc s_srpc[8];
static unsigned s_srpc_n;
static void grab(struct server_rpc* rpc, void* user) {
	(void)user;
	if(s_srpc_n < 8)
		s_srpc[s_srpc_n++] = *rpc;
}
static void drain_srpc(void) {
	s_srpc_n = 0;
	svin_rpc_flush_pending();
	svin_process_messages(grab, NULL, false);
}
static void release(uint8_t index, uint32_t gen, bool retiring) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RELEASE,
		.world_index = index, .world_generation = gen,
		.payload.world_release = {.retiring = retiring}});
}

static void test_final_contract(void) {
	clin_capacity_set_budget_provider(budget);
	clin_capacity_set_reply_sender(NULL); /* the default svin sender */
	clin_landing_set_sender(NULL);
	flag(true);
	host_reset(0, 100);
	drain_srpc();
	cap_rpc(77, CLIN_CAP_OP_RESERVE, 1, 1u << 20, 1u << 20, 0);
	drain_srpc();
	check(s_srpc_n == 1 && s_srpc[0].type == SRPC_CAPACITY_REPLY
			  && s_srpc[0].payload.capacity_reply.request_id == 77
			  && s_srpc[0].payload.capacity_reply.result == CLIN_CAP_OK
			  && s_srpc[0].payload.capacity_reply.ticket != 0,
		  "F1 default reply: SRPC_CAPACITY_REPLY {request_id, result, ticket}");
	clin_capacity_ticket t = s_srpc_n ? s_srpc[0].payload.capacity_reply.ticket : 0;

	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 900,
		.payload.landing_arm = {.token = 9, .x = 0, .z = 0, .radius = 0}});
	guest_move(1, 900);
	column(0, 0, 1, 900);
	clin_update_drain();
	drain_srpc();
	check(clin_landing_state() == CLIN_LANDING_READY && s_srpc_n == 1
			  && s_srpc[0].type == SRPC_LANDING_READY
			  && s_srpc[0].payload.landing_ready.token == 9
			  && s_srpc[0].payload.landing_ready.slot == 1
			  && s_srpc[0].payload.landing_ready.generation == 900,
		  "F2 default landing report: SRPC_LANDING_READY {token, slot, "
		  "generation}");

	/* A drained LIVE world: slot 1 shown to nobody, a landing armed into it. */
	host_reset(1, 910);
	host_reset(0, 100); /* the host leaves slot 1 alone: unviewed */
	clin_process(&(struct client_rpc) {.type = CRPC_LANDING_ARM,
		.world_index = 1, .world_generation = 910,
		.payload.landing_arm = {.token = 10, .x = 0, .z = 0, .radius = 0}});
	release(1, 909, false);
	check(client_ctx_registry_current(reg, 1)
			  && clin_landing_state() == CLIN_LANDING_WAITING,
		  "F3 a release for another generation is ignored");
	release(1, 910, false);
	check(!client_ctx_registry_current(reg, 1)
			  && clin_landing_state() == CLIN_LANDING_STALE
			  && held_is(1u << 20, 1u << 20, 1),
		  "F3 drained release: slot freed, landing stale, reservation kept");
	host_reset(1, 920);
	host_reset(0, 100);
	release(1, 920, true);
	check(!client_ctx_registry_current(reg, 1) && held_is(0, 0, 0)
			  && !clin_capacity_commit(t),
		  "F4 retiring release: slot freed and its reservation returned");
	clin_capacity_set_budget_provider(NULL);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	assert(svin_init());
	assert(clin_init());
	memset(&gstate, 0, sizeof gstate);
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	gstate.players[0].visible_window = -1;
	reg = clin_world_contexts();
	test_capacity();
	test_return_to_guest_world_capacity();
	test_c43_net_held();
	test_c45_departing_credit();
	test_c47_shell_credit();
	test_portal_f1_return_resident();
	test_landing();
	test_wire();
	test_final_contract();
	flag(false);
	printf("%s test_b2_a2t_admission (%u failure%s)\n",
		   failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
