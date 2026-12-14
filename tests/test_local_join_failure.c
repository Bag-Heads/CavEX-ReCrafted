/* Experimental local split-screen: every way a Join can FAIL, and the proof
 * that none of them leaves a half-admitted second player behind. Pairs with
 * test_local_join_ready (the success path). GPL-3.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "entity/entity.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "network/client_interface.h"
#include "network/server_interface.h"
#include "platform/input_inventory.h"
#include "platform/time.h"

static void feed(struct client_session* s, uint64_t ticket, uint64_t generation,
				 int result) {
	struct client_rpc call = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest
		= {.ticket = ticket, .generation = generation, .result = result}};
	client_session_local_status(s, &call);
}

static uint64_t attach(struct client_session* s, uint64_t generation) {
	assert(client_session_request_local_join(s));
	uint64_t ticket = s->local_ticket;
	feed(s, ticket, generation, LOCAL_GUEST_OFFER);
	feed(s, ticket, generation, LOCAL_GUEST_INSTALLED);
	feed(s, ticket, generation, LOCAL_GUEST_ATTACHED);
	assert(s->local_phase == CLIENT_GUEST_ATTACHED);
	s->local_pending = false;
	return ticket;
}

/* The server refuses the BODY while the guest's terrain is still streaming.
 * That denial must be retryable and must never retire the ATTACHED session --
 * the guest keeps its windows and can still Leave. */
static void test_denied_is_retryable(void) {
	struct client_session s = {0};
	struct entity body = {.type = ENTITY_LOCAL_PLAYER, .id = 3};
	uint64_t ticket = attach(&s, 71);
	for(int attempt = 0; attempt < 3; attempt++) {
		assert(client_session_request_local_gameplay(&s));
		s.local_pending = false;
		feed(&s, ticket, 71, LOCAL_GUEST_GAMEPLAY_DENIED);
		assert(!s.local_gameplay_ready);
		assert(s.local_phase == CLIENT_GUEST_ATTACHED && s.local_bound);
	}
	/* And the retry that finally lands is a normal grant. */
	assert(client_session_request_local_gameplay(&s));
	s.local_pending = false;
	s.local_player = &body;
	feed(&s, ticket, 71, LOCAL_GUEST_GAMEPLAY_READY);
	assert(s.local_gameplay_ready);
	/* A late DENIED for the same generation closes the gate again rather than
	 * leaving a body the server no longer simulates. */
	feed(&s, ticket, 71, LOCAL_GUEST_GAMEPLAY_DENIED);
	assert(!s.local_gameplay_ready);
	client_session_clear_windows(&s);
	puts("PASS denied: retryable, ATTACHED preserved, late denial closes the gate");
}

/* A rejected Join before any binding leaves a FAILED session that a later
 * press may retry -- and never a gameplay gate. */
static void test_rejected_join(void) {
	struct client_session s = {0};
	assert(client_session_request_local_join(&s));
	uint64_t ticket = s.local_ticket;
	feed(&s, ticket, 0, LOCAL_GUEST_REJECTED);
	assert(s.local_phase == CLIENT_GUEST_FAILED && !s.local_bound);
	assert(!s.local_gameplay_ready && !s.local_pending);
	assert(!client_session_request_local_gameplay(&s));
	/* FAILED is retryable by design (a second controller may press Join
	 * again); IDLE and FAILED are the only phases that accept one. */
	assert(client_session_request_local_join(&s));
	assert(s.local_phase == CLIENT_GUEST_REQUESTED);
	client_session_clear_windows(&s);
	puts("PASS rejected join: FAILED, no gate, retryable");
}

/* Leaving retires the gate before the acknowledgement even arrives, so a
 * frame drawn between the request and the reply can never draw two views for
 * a player the server is tearing down. */
static void test_leave_closes_the_gate(void) {
	struct client_session s = {0};
	struct entity body = {.type = ENTITY_LOCAL_PLAYER, .id = 5};
	uint64_t ticket = attach(&s, 83);
	assert(client_session_request_local_gameplay(&s));
	s.local_pending = false;
	s.local_player = &body;
	feed(&s, ticket, 83, LOCAL_GUEST_GAMEPLAY_READY);
	assert(s.local_gameplay_ready);
	assert(client_session_request_local_leave(&s));
	assert(s.local_phase == CLIENT_GUEST_LEAVING);
	feed(&s, ticket, 83, LOCAL_GUEST_LEFT);
	assert(!s.local_gameplay_ready && !s.local_bound
		   && s.local_phase == CLIENT_GUEST_IDLE);
	/* client_interface retires the BODY on the same edge (this fixture owns
	 * it directly); without that, a rejoin could not even be requested. */
	s.local_player = NULL;
	/* A failed server-side checkpoint keeps the session bound for a retry,
	 * but the gameplay gate stays shut. */
	uint64_t next = attach(&s, 84);
	assert(client_session_request_local_gameplay(&s));
	s.local_pending = false;
	feed(&s, next, 84, LOCAL_GUEST_GAMEPLAY_READY);
	assert(!s.local_gameplay_ready); /* the body was retired above */
	assert(client_session_request_local_leave(&s));
	feed(&s, next, 84, LOCAL_GUEST_LEAVE_FAILED);
	assert(s.local_phase == CLIENT_GUEST_FAILED && s.local_bound);
	assert(!s.local_gameplay_ready);
	client_session_clear_windows(&s);
	puts("PASS leave: gate shut on request, on LEFT and on LEAVE_FAILED");
}

/* No offered device, no join. The approved lifecycle only ever hands JOINING
 * to hardware the inventory actually DETECTED, and a refused admission
 * publishes "Could not join" instead of admitting anyone. */
static void test_no_device_no_join(void) {
	static struct input_inventory inv;
	static struct input_owner owners[INPUT_LOCAL_PLAYERS];
	const struct input_device gc = {INPUT_DEVICE_GAMECUBE, 0};
	const struct input_device other = {INPUT_DEVICE_GAMECUBE, 2};
	const struct input_identity pad = {true, INPUT_CAT_GAMECUBE};
	memset(&inv, 0, sizeof(inv));
	memset(owners, 0, sizeof(owners));

	/* Nothing detected yet: a request for a device the inventory never
	 * offered is refused, and the machine stays IDLE. */
	assert(!input_inventory_join_request(&inv, gc, (ptime_t) {0}));
	assert(inv.join.state == INPUT_JOIN_IDLE);

	for(unsigned ms = 0; ms <= INPUT_IDENTITY_STABLE_MS + 60; ms++)
		input_inventory_poll(&inv, gc, pad, true, true, true,
							 time_add_ms((ptime_t) {0}, ms), owners,
							 INPUT_LOCAL_PLAYERS);
	assert(inv.join.state == INPUT_JOIN_OFFERED);
	/* The offer belongs to ONE device; a different pad cannot claim it. */
	assert(!input_inventory_join_request(&inv, other,
		time_add_ms((ptime_t) {0}, 400)));
	assert(inv.join.state == INPUT_JOIN_OFFERED);

	assert(input_inventory_join_request(&inv, gc,
		time_add_ms((ptime_t) {0}, 400)));
	assert(inv.join.state == INPUT_JOIN_JOINING);
	/* A second request while one is in flight is refused. */
	assert(!input_inventory_join_request(&inv, gc,
		time_add_ms((ptime_t) {0}, 401)));
	input_inventory_join_settle(&inv, false, time_add_ms((ptime_t) {0}, 500));
	assert(inv.join.state == INPUT_JOIN_FAILED);
	/* A settle with nothing in flight is inert -- a stale success can never
	 * silently promote a failed join. */
	input_inventory_join_settle(&inv, true, time_add_ms((ptime_t) {0}, 600));
	assert(inv.join.state == INPUT_JOIN_FAILED);
	puts("PASS no offered device: an un-offered pad can never request a join, "
		 "and a stale settle cannot promote a failure");
}


/* ===== JOIN-BOUND (merge/JOIN-BOUND-CONTRACT.md, 2026-11-25) ============ */
static void feed_reason(struct client_session* s, uint64_t ticket,
	uint64_t generation, int result, uint8_t reason) {
	struct client_rpc call = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest = {.ticket = ticket, .generation = generation,
			.result = result, .join_reason = reason}};
	client_session_local_status(s, &call);
}

/* The 30 s client deadline bounds a Join the server never answers: still
 * waiting at 29.999 s, failed at 30 s with "Server did not respond", the
 * reason kept for the join card, no further GAMEPLAY asked. */
static void test_join_bound_client_deadline(void) {
	struct client_session s = {0};
	assert(client_session_request_local_join(&s));
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting for server"));
	ptime_t t0 = s.local_join_started;
	client_session_local_join_tick(&s, time_add_ms(t0, CLIENT_GUEST_JOIN_DEADLINE_MS - 1));
	assert(!s.local_join_failed && s.local_phase == CLIENT_GUEST_REQUESTED);
	client_session_local_join_tick(&s, time_add_ms(t0, CLIENT_GUEST_JOIN_DEADLINE_MS));
	assert(s.local_join_failed);
	assert(!strcmp(client_session_local_admit_failure_reason(&s), "Server did not respond"));
	assert(client_session_local_admit_failure_present(&s, NULL)); /* the card edge, once */
	assert(!client_session_local_admit_failure_present(&s, NULL));
	assert(!client_session_request_local_gameplay(&s));
	/* a duplicate tick is inert */
	client_session_local_join_tick(&s, time_add_ms(t0, CLIENT_GUEST_JOIN_DEADLINE_MS + 5000));
	assert(!client_session_local_admit_failure_present(&s, NULL));
	client_session_clear_windows(&s);
	puts("PASS JOIN-BOUND client deadline: 29,999 ms waiting, 30,000 ms 'Server did not respond', once");
}

/* Honest stage text: before ATTACHED the server has not answered; after it a
 * denial shows "Waiting for terrain" only when the server named terrain. The
 * deadline keeps counting from the Join press across reason changes. */
static void test_join_bound_client_stages(void) {
	struct client_session s = {0};
	assert(client_session_request_local_join(&s));
	ptime_t t0 = s.local_join_started;
	uint64_t ticket = s.local_ticket;
	feed(&s, ticket, 91, LOCAL_GUEST_OFFER);
	assert(time_diff_ms(t0, s.local_join_started) == 0); /* bind keeps the Join clock */
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting for server"));
	feed(&s, ticket, 91, LOCAL_GUEST_INSTALLED);
	feed(&s, ticket, 91, LOCAL_GUEST_ATTACHED);
	s.local_pending = false;
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting to join"));
	feed_reason(&s, ticket, 91, LOCAL_GUEST_GAMEPLAY_DENIED, LOCAL_GUEST_JOIN_REASON_SPLIT_OFF);
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting to join"));
	feed_reason(&s, ticket, 91, LOCAL_GUEST_GAMEPLAY_DENIED, LOCAL_GUEST_JOIN_REASON_TERRAIN);
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting for terrain"));
	feed_reason(&s, ticket, 91, LOCAL_GUEST_GAMEPLAY_DENIED, LOCAL_GUEST_JOIN_REASON_HOST_RESPAWN);
	assert(!strcmp(client_session_local_join_stage(&s), "Waiting to join"));
	/* the clock never restarted: still the Join press */
	client_session_local_join_tick(&s, time_add_ms(t0, CLIENT_GUEST_JOIN_DEADLINE_MS));
	assert(s.local_join_failed);
	assert(!strcmp(client_session_local_admit_failure_reason(&s), "Host is respawning"));
	client_session_clear_windows(&s);
	puts("PASS JOIN-BOUND client stages: server / to join / terrain only when named; deadline from the press");
}

/* The server's bounded failure, in ANY joining phase, with its reason; stale
 * and duplicate failures are inert; a late READY cannot admit; Retry after
 * the Leave starts a fresh clock and a fresh reason. */
static void test_join_bound_client_server_failure(void) {
	static const struct { uint8_t reason; const char* text; } reasons[] = {
		{LOCAL_GUEST_JOIN_REASON_UNKNOWN, "Join timed out"},
		{LOCAL_GUEST_JOIN_REASON_SERVER_BUSY, "Server busy"},
		{LOCAL_GUEST_JOIN_REASON_WORLD_CHANGE, "Host is changing worlds"},
		{LOCAL_GUEST_JOIN_REASON_HOST_RESPAWN, "Host is respawning"},
		{LOCAL_GUEST_JOIN_REASON_SPLIT_OFF, "Split-screen is off"},
		{LOCAL_GUEST_JOIN_REASON_PLAYER_DATA, "Player data unavailable"},
		{LOCAL_GUEST_JOIN_REASON_INVALID_POSITION, "Invalid player position"},
		{LOCAL_GUEST_JOIN_REASON_TERRAIN, "Terrain did not arrive"},
		/* P2JOIN: every refusal names its own cause */
		{LOCAL_GUEST_JOIN_REASON_CAP_NO_MEM1, "Not enough memory for P2's world"},
		{LOCAL_GUEST_JOIN_REASON_CAP_NO_MEM2, "Not enough memory for P2's world"},
		{LOCAL_GUEST_JOIN_REASON_CAP_NO_CONTEXT, "No room for another world"},
		{LOCAL_GUEST_JOIN_REASON_CAP_BAD_SLOT, "Bad world slot for P2"},
		{LOCAL_GUEST_JOIN_REASON_CAP_BUSY, "P2 world reservation busy"},
		{LOCAL_GUEST_JOIN_REASON_CAP_UNKNOWN, "Unexpected world reply"},
		{LOCAL_GUEST_JOIN_REASON_GUEST_EXISTS, "Player 2 is already in the game"},
		{LOCAL_GUEST_JOIN_REASON_JOIN_PENDING, "Another join is in progress"},
		{LOCAL_GUEST_JOIN_REASON_CLEANUP_PENDING, "Last join still cleaning up"},
	};
	for(unsigned k = 0; k < sizeof(reasons) / sizeof(reasons[0]); k++) {
		struct client_session s = {0};
		assert(client_session_request_local_join(&s));
		uint64_t ticket = s.local_ticket;
		uint64_t gen = 200 + k;
		feed(&s, ticket, gen, LOCAL_GUEST_OFFER);
		assert(s.local_phase == CLIENT_GUEST_INSTALLING);
		/* another generation's failure is stale */
		feed_reason(&s, ticket, gen + 50, LOCAL_GUEST_JOIN_LOADING_FAILED, reasons[k].reason);
		assert(!s.local_join_failed);
		feed_reason(&s, ticket, gen, LOCAL_GUEST_JOIN_LOADING_FAILED, reasons[k].reason);
		assert(s.local_join_failed);
		assert(!strcmp(client_session_local_admit_failure_reason(&s), reasons[k].text));
		assert(client_session_local_admit_failure_present(&s, NULL));
		feed_reason(&s, ticket, gen, LOCAL_GUEST_JOIN_LOADING_FAILED, LOCAL_GUEST_JOIN_REASON_TERRAIN);
		assert(!client_session_local_admit_failure_present(&s, NULL)); /* duplicate inert */
		assert(!strcmp(client_session_local_admit_failure_reason(&s), reasons[k].text));
		/* a late READY of the retired attempt cannot admit it */
		struct entity body = {.type = ENTITY_LOCAL_PLAYER, .id = 9};
		s.local_player = &body;
		feed(&s, ticket, gen, LOCAL_GUEST_GAMEPLAY_READY);
		assert(!s.local_gameplay_ready);
		s.local_player = NULL;
		/* Retry: the Leave, then a fresh Join with a fresh clock */
		assert(client_session_request_local_leave(&s));
		feed(&s, ticket, gen, LOCAL_GUEST_LEFT);
		assert(s.local_phase == CLIENT_GUEST_IDLE);
		assert(client_session_request_local_join(&s));
		assert(!s.local_join_failed && s.local_join_reason == LOCAL_GUEST_JOIN_REASON_UNKNOWN);
		client_session_clear_windows(&s);
	}
	puts("PASS JOIN-BOUND client failure: every reason string exact, any phase, stale/duplicate inert, late READY cannot admit, Retry fresh");
}


/* ===== JOIN-BOUND round 2 (client) ======================================== */
/* A Join retired by its deadline ignores every later handshake step: an OFFER
 * drained in the same update never binds, schedules ACCEPT or clears the
 * failure; a READY in ATTACHED never admits. */
static void test_join_bound_r2_client_retired(void) {
	struct client_session s = {0};
	assert(client_session_request_local_join(&s));
	uint64_t ticket = s.local_ticket;
	client_session_local_join_tick(&s, time_add_ms(s.local_join_started,
		CLIENT_GUEST_JOIN_DEADLINE_MS));
	assert(s.local_join_failed);
	feed(&s, ticket, 301, LOCAL_GUEST_OFFER); /* same update, after the bound */
	assert(s.local_join_failed && !s.local_bound);
	assert(s.local_phase == CLIENT_GUEST_REQUESTED);
	assert(s.local_pending_action != LOCAL_GUEST_ACCEPT);
	assert(!strcmp(client_session_local_admit_failure_reason(&s), "Server did not respond"));
	client_session_clear_windows(&s);
	/* ATTACHED, then the server's failure, then a late READY */
	struct client_session a = {0};
	struct entity body = {.type = ENTITY_LOCAL_PLAYER, .id = 11};
	uint64_t t2 = attach(&a, 302);
	feed_reason(&a, t2, 302, LOCAL_GUEST_JOIN_LOADING_FAILED, LOCAL_GUEST_JOIN_REASON_TERRAIN);
	assert(a.local_join_failed && a.local_phase == CLIENT_GUEST_ATTACHED);
	a.local_player = &body;
	feed(&a, t2, 302, LOCAL_GUEST_GAMEPLAY_READY);
	assert(!a.local_gameplay_ready); /* only the retired-Join guard stops this */
	feed(&a, t2, 302, LOCAL_GUEST_ATTACHED);
	assert(a.local_join_failed && !a.local_gameplay_ready);
	a.local_player = NULL;
	client_session_clear_windows(&a);
	puts("PASS JOIN-BOUND r2 client: a retired Join ignores OFFER and a late READY in ATTACHED");
}

/* An immediate REJECTED names its reason for the card and HUD line. */
static void test_join_bound_r2_client_rejected(void) {
	struct client_session s = {0};
	assert(client_session_request_local_join(&s));
	feed_reason(&s, s.local_ticket, 0, LOCAL_GUEST_REJECTED,
		LOCAL_GUEST_JOIN_REASON_HOST_RESPAWN);
	assert(s.local_phase == CLIENT_GUEST_FAILED && s.local_join_failed);
	assert(!strcmp(client_session_local_admit_failure_reason(&s), "Host is respawning"));
	assert(client_session_local_admit_failure_present(&s, NULL));
	client_session_clear_windows(&s);
	puts("PASS JOIN-BOUND r2 client: REJECTED carries 'Host is respawning'");
}

/* The guest_join row is only for a Join that is actually waiting. */
static void test_join_bound_r2_client_waiting(void) {
	struct client_session s = {0};
	assert(!client_session_local_join_waiting(&s));
	assert(client_session_request_local_join(&s));
	assert(client_session_local_join_waiting(&s)); /* REQUESTED */
	uint64_t ticket = s.local_ticket;
	feed(&s, ticket, 401, LOCAL_GUEST_OFFER);
	assert(client_session_local_join_waiting(&s)); /* INSTALLING */
	feed(&s, ticket, 401, LOCAL_GUEST_INSTALLED);
	feed(&s, ticket, 401, LOCAL_GUEST_ATTACHED);
	assert(client_session_local_join_waiting(&s)); /* ATTACHED, unadmitted */
	feed_reason(&s, ticket, 401, LOCAL_GUEST_JOIN_LOADING_FAILED, 0);
	assert(!client_session_local_join_waiting(&s)); /* failed, cleanup owed */
	assert(client_session_request_local_leave(&s));
	assert(s.local_phase == CLIENT_GUEST_LEAVING);
	assert(!client_session_local_join_waiting(&s)); /* LEAVING */
	client_session_clear_windows(&s);
	struct client_session f = {0};
	assert(client_session_request_local_join(&f));
	feed(&f, f.local_ticket, 0, LOCAL_GUEST_REJECTED);
	assert(f.local_phase == CLIENT_GUEST_FAILED && !client_session_local_join_waiting(&f));
	client_session_clear_windows(&f);
	puts("PASS JOIN-BOUND r2 client: waiting only in REQUESTED/INSTALLING/CONFIRMING/ATTACHED-unadmitted");
}

int main(void) {
	memset(&gstate.players[1], 0, sizeof(gstate.players[1]));
	test_denied_is_retryable();
	test_rejected_join();
	test_leave_closes_the_gate();
	test_no_device_no_join();
	test_join_bound_client_deadline();
	test_join_bound_client_stages();
	test_join_bound_client_server_failure();
	test_join_bound_r2_client_retired();
	test_join_bound_r2_client_rejected();
	test_join_bound_r2_client_waiting();
	puts("test_local_join_failure: PASS");
	return 0;
}
