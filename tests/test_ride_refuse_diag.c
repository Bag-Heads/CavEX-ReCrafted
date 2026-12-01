/* Copyright (c) 2026 CaveWii_v2 contributors
 * VEHICLE-CART-REFUSE (merge/FV5-RESULT.md finding 3): every refusal branch
 * of the local server's ride/mount handling -- host and split-screen guest
 * cart SRPC_MINECART_RIDE_INTENT, boat and saddled-pig SRPC_ENTITY_USE --
 * notes ONE diagnostic record naming its branch (ride_refuse_diag.h), and an
 * accepted ride notes nothing. Diagnostic only: each case also pins that the
 * world outcome is the unchanged refusal. The formatted row is bounded and
 * the queue is rate-limited (token bucket + lost counter).
 *
 * RED on base: ride_refuse_diag.h does not exist (no refusal is named). */
#include "support/owner_swap_harness.h"
#include "network/ride_refuse_diag.h"

#define TEST_NAME "test_ride_refuse_diag"

static uint32_t ride_seq;
static struct server_rpc host_intent(const struct server_local* s, uint32_t id,
	bool desired) {
	return (struct server_rpc) {.type = SRPC_MINECART_RIDE_INTENT,
		.payload.minecart_ride_intent = {.entity_id = id,
			.input_epoch = s->input_epoch_counter, .request_seq = ++ride_seq,
			.desired_occupied = desired}};
}
static struct server_rpc guest_intent(const struct server_local* s,
	uint32_t id, bool desired) {
	return (struct server_rpc) {.type = SRPC_MINECART_RIDE_INTENT,
		.payload.minecart_ride_intent = {.entity_id = id,
			.input_epoch = (uint32_t)s->guest_generation
				| SRPC_GUEST_RIDE_EPOCH_BIT,
			.request_seq = ++ride_seq, .desired_occupied = desired}};
}
static struct server_rpc use(uint32_t id, bool desired) {
	return (struct server_rpc) {.type = SRPC_ENTITY_USE,
		.payload.entity_use = {.entity_id = id, .desired_occupied = desired}};
}
static struct entity* cart_at(struct server_local* s, struct server_player* p,
	float dx, uint8_t type) {
	struct entity* cart = server_local_spawn_minecart_type(
		(vec3) {(float)p->x + dx, 4.0F, (float)p->z}, s, type);
	assert(cart && cart->type == ENTITY_MINECART);
	clin_update_drain();
	return cart;
}

/* The last note names `reason`, from `actor`, about `vehicle` of `kind`,
 * and exactly one note was added since `before`. */
static void expect(uint32_t before, enum ride_refuse_reason reason,
	uint8_t actor, uint8_t kind, uint32_t vehicle, const char* label) {
	struct ride_refuse_rec r;
	bool have = ride_refuse_last(&r);
	bool ok = have && ride_refuse_total() == before + 1
		&& r.reason == reason && r.actor == actor && r.kind == kind
		&& r.vehicle_id == vehicle;
	if(!ok)
		fprintf(stderr, "  got total=%u(+%d) reason=%s actor=%u kind=%u "
			"vehicle=%u\n", ride_refuse_total(), (int)(ride_refuse_total() - before),
			have ? ride_refuse_reason_name(r.reason) : "-", have ? r.actor : 0,
			have ? r.kind : 0, have ? r.vehicle_id : 0);
	check(ok, label);
}

/* Round 2 (Sol R66 #2): the bucket runs on a monotonic clock and a world
 * open resets the per-world state. A new world restarting the tick (here:
 * 1,000,000 -> 5) neither freezes the bucket nor ages a dismount. */
static void case_clock(void) {
	ride_refuse_reset();
	struct ride_refuse_rec in = {.reason = RRF_OUT_OF_REACH, .actor = RRW_HOST,
		.kind = RRK_CART, .vehicle_id = 9};
	ride_refuse_note_dismount(9, RRW_HOST, 999990u);
	for(unsigned k = 0; k < RIDE_REFUSE_BURST + 1u; k++)
		ride_refuse_note(&in, 1000000u);
	struct ride_refuse_rec r;
	unsigned popped = 0;
	while(ride_refuse_pop(&r))
		popped++;
	/* `lost` on a record is the count of rows dropped BEFORE it: the 5th
	 * note's own drop is reported on the NEXT emitted row, so it reads 0. */
	check(popped == RIDE_REFUSE_BURST && ride_refuse_last(&r) && r.lost == 0
		&& r.since_dismount == 10,
		"clock: a burst queues RIDE_REFUSE_BURST rows, the next is lost; dismount age 10");
	ride_refuse_note(&in, 1000000u + RIDE_REFUSE_REFILL_TICKS);
	check(ride_refuse_pop(&r) && r.tick == 1000000u + RIDE_REFUSE_REFILL_TICKS
		&& r.lost == 1,
		"clock: one row refills after RIDE_REFUSE_REFILL_TICKS and reports the earlier drop (lost 1)");
	ride_refuse_note(&in, 1000000u + RIDE_REFUSE_REFILL_TICKS);
	check(!ride_refuse_pop(&r), "clock: the bucket is empty again");
	ride_refuse_world_open();
	ride_refuse_note(&in, 5u); /* a fresh world's world_time */
	check(ride_refuse_pop(&r) && r.tick >= 1000000u + RIDE_REFUSE_REFILL_TICKS
		&& r.since_dismount == -1 && r.last_dismount_vehicle == 0,
		"clock: after a world open the bucket refills, the tick never runs "
		"backwards and the old world's dismount is forgotten");
	ride_refuse_reset();
}

static void case_all(void) {
	ride_refuse_reset();
	struct server_local* s = admitted_fixture();
	body_stand_at(s->guest_actor, 6.5, 0.5);
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct entity* hcart = cart_at(s, h, 1.0F, 0);
	struct entity* gcart = cart_at(s, g, 1.0F, 0);
	uint32_t n;

	/* --- accepted rides note nothing ------------------------------------ */
	struct server_rpc m1 = host_intent(s, hcart->id, true);
	host_send(s, &m1);
	struct server_rpc m2 = guest_intent(s, gcart->id, true);
	(void)guest_send(s, &m2);
	check(hcart->data.minecart.occupied && gcart->data.minecart.occupied
		&& ride_refuse_total() == 0,
		"accepted host + guest cart mounts note no refusal");

	/* --- host cart branches ---------------------------------------------- */
	n = ride_refuse_total();
	struct server_rpc again = host_intent(s, hcart->id, true);
	host_send(s, &again);
	expect(n, RRF_ALREADY_RIDING, RRW_HOST, RRK_CART, hcart->id,
		"host: re-mount of its own cart names already_riding");
	n = ride_refuse_total();
	struct server_rpc steal = host_intent(s, gcart->id, true);
	host_send(s, &steal);
	expect(n, RRF_OUT_OF_REACH, RRW_HOST, RRK_CART, gcart->id,
		"host: mount of the guest's cart 6+ blocks away names out_of_reach "
		"(the reach gate runs before the occupancy check)");
	struct ride_refuse_rec r;
	check(ride_refuse_last(&r) && r.occupied && r.rider_actor == RRW_GUEST
		&& r.rider_id == s->guest_entity_id && r.dist2 >= 0.0F
		&& r.req_seq == steal.payload.minecart_ride_intent.request_seq,
		"host: the row carries occupied, the guest rider, distance and serial");
	n = ride_refuse_total();
	struct server_rpc hoff_other = host_intent(s, gcart->id, false);
	host_send(s, &hoff_other);
	expect(n, RRF_DISMOUNT_OTHER_RIDER, RRW_HOST, RRK_CART, gcart->id,
		"host: dismount of the guest's cart names dismount_other_rider");
	check(gcart->data.minecart.occupied && g->riding_minecart,
		"host: the refused dismount leaves the guest riding (no decision change)");
	n = ride_refuse_total();
	struct server_rpc stale = host_intent(s, hcart->id, false);
	stale.payload.minecart_ride_intent.input_epoch += 7;
	host_send(s, &stale);
	expect(n, RRF_STALE_EPOCH, RRW_HOST, RRK_NONE, hcart->id,
		"host: a foreign-epoch intent names stale_epoch");
	n = ride_refuse_total();
	struct server_rpc missing = host_intent(s, 0x7ffff0u, true);
	host_send(s, &missing);
	expect(n, RRF_TARGET_MISSING, RRW_HOST, RRK_NONE, 0x7ffff0u,
		"host: an unknown target names target_missing");

	/* host dismounts; later refusals carry the time since that dismount */
	struct server_rpc hoff = host_intent(s, hcart->id, false);
	n = ride_refuse_total();
	host_send(s, &hoff);
	check(!hcart->data.minecart.occupied && ride_refuse_total() == n,
		"host: an accepted dismount notes no refusal");
	n = ride_refuse_total();
	struct server_rpc hoff2 = host_intent(s, hcart->id, false);
	host_send(s, &hoff2);
	expect(n, RRF_DISMOUNT_NOT_OCCUPIED, RRW_HOST, RRK_CART, hcart->id,
		"host: dismount of an empty cart names dismount_not_occupied");
	check(ride_refuse_last(&r) && r.last_dismount_vehicle == hcart->id
		&& r.last_dismount_actor == RRW_HOST && r.since_dismount >= 0,
		"row names the last dismount (vehicle, actor) and ticks since it");

	struct entity* chest = cart_at(s, h, 1.5F, 1);
	n = ride_refuse_total();
	struct server_rpc cm = host_intent(s, chest->id, true);
	host_send(s, &cm);
	expect(n, RRF_NOT_RIDEABLE, RRW_HOST, RRK_CART, chest->id,
		"host: a chest cart names not_rideable");
	struct entity* far = cart_at(s, h, 12.0F, 0);
	n = ride_refuse_total();
	struct server_rpc fm = host_intent(s, far->id, true);
	host_send(s, &fm);
	expect(n, RRF_OUT_OF_REACH, RRW_HOST, RRK_CART, far->id,
		"host: a cart 12 blocks away names out_of_reach");
	check(ride_refuse_last(&r) && r.dist2 >= 36.0F && !far->data.minecart.occupied,
		"host: out_of_reach carries dist2 >= 36 and the cart stays empty");
	static struct inventory other_inv;
	struct inventory* saved_inv = h->active_inventory;
	h->active_inventory = &other_inv;
	n = ride_refuse_total();
	struct server_rpc im = host_intent(s, hcart->id, true);
	host_send(s, &im);
	h->active_inventory = saved_inv;
	expect(n, RRF_INVENTORY_OPEN, RRW_HOST, RRK_CART, hcart->id,
		"host: an open container names inventory_open");
	h->sleeping = true;
	n = ride_refuse_total();
	struct server_rpc sm = host_intent(s, hcart->id, true);
	host_send(s, &sm);
	h->sleeping = false;
	expect(n, RRF_ACTOR_SLEEPING, RRW_HOST, RRK_CART, hcart->id,
		"host: a sleeping body names actor_sleeping");

	/* --- guest cart branches --------------------------------------------- */
	n = ride_refuse_total();
	struct server_rpc gstale = host_intent(s, hcart->id, true); /* host epoch */
	(void)guest_send(s, &gstale);
	expect(n, RRF_STALE_EPOCH, RRW_GUEST, RRK_NONE, hcart->id,
		"guest: a foreign-epoch intent names stale_epoch");
	struct server_rpc hm = host_intent(s, hcart->id, true);
	host_send(s, &hm);
	n = ride_refuse_total();
	struct server_rpc gsteal = guest_intent(s, hcart->id, true);
	(void)guest_send(s, &gsteal);
	expect(n, RRF_OCCUPIED_BY_OTHER, RRW_GUEST, RRK_CART, hcart->id,
		"guest: mount of the host's cart names occupied_by_other");
	check(ride_refuse_last(&r) && r.rider_actor == RRW_HOST
		&& r.rider_id == SERVER_LOCAL_PLAYER_ENTITY_ID
		&& r.req_epoch == gsteal.payload.minecart_ride_intent.input_epoch,
		"guest: the row names the host rider and the guest's correlation");
	n = ride_refuse_total();
	struct server_rpc goff_other = guest_intent(s, hcart->id, false);
	(void)guest_send(s, &goff_other);
	expect(n, RRF_DISMOUNT_OTHER_RIDER, RRW_GUEST, RRK_CART, hcart->id,
		"guest: dismount of the host's cart names dismount_other_rider");
	n = ride_refuse_total();
	struct server_rpc gmissing = guest_intent(s, 0x7ffff1u, true);
	(void)guest_send(s, &gmissing);
	expect(n, RRF_TARGET_MISSING, RRW_GUEST, RRK_NONE, 0x7ffff1u,
		"guest: an unknown target names target_missing");
	n = ride_refuse_total();
	struct server_rpc gfar = guest_intent(s, far->id, true);
	(void)guest_send(s, &gfar);
	expect(n, RRF_OUT_OF_REACH, RRW_GUEST, RRK_CART, far->id,
		"guest: a far cart names out_of_reach");
	struct server_rpc goff = guest_intent(s, gcart->id, false);
	(void)guest_send(s, &goff);
	struct server_rpc hoff3 = host_intent(s, hcart->id, false);
	host_send(s, &hoff3);
	/* the guest's dismount placed it on its own cart, out of hcart's reach */
	body_stand_at(g, h->x + 2.0, h->z);
	struct server_rpc gtake = guest_intent(s, hcart->id, true);
	n = ride_refuse_total();
	(void)guest_send(s, &gtake);
	check(hcart->data.minecart.occupied && g->riding_minecart
		&& ride_refuse_total() == n,
		"guest: an accepted mount of the cart beside the host notes nothing");
	n = ride_refuse_total();
	struct server_rpc hsteal = host_intent(s, hcart->id, true);
	host_send(s, &hsteal);
	expect(n, RRF_OCCUPIED_BY_OTHER, RRW_HOST, RRK_CART, hcart->id,
		"host: mount of the cart the guest rides names occupied_by_other");
	check(ride_refuse_last(&r) && r.occupied && r.rider_actor == RRW_GUEST
		&& r.rider_id == s->guest_entity_id && g->riding_minecart,
		"host: the row names the guest rider; the guest still rides");
	struct server_rpc gdrop = guest_intent(s, hcart->id, false);
	(void)guest_send(s, &gdrop);
	check(!gcart->data.minecart.occupied && !hcart->data.minecart.occupied,
		"setup: both carts empty");

	/* --- boat (ENTITY_USE) ----------------------------------------------- */
	struct entity* boat = server_local_spawn_boat(
		(vec3) {(float)h->x + 1.0F, 4.0F, (float)h->z}, s);
	assert(boat);
	clin_update_drain();
	n = ride_refuse_total();
	struct server_rpc bm = use(boat->id, true);
	host_send(s, &bm);
	check(boat->data.boat.occupied && ride_refuse_total() == n,
		"boat: an accepted host boat mount notes no refusal");
	n = ride_refuse_total();
	struct server_rpc gb = use(boat->id, true);
	(void)guest_send(s, &gb);
	expect(n, RRF_OCCUPIED_BY_OTHER, RRW_GUEST, RRK_BOAT, boat->id,
		"boat: the guest's use of the host's boat names occupied_by_other");
	struct server_rpc boff = use(boat->id, false);
	host_send(s, &boff);
	struct entity* fboat = server_local_spawn_boat(
		(vec3) {(float)h->x + 12.0F, 4.0F, (float)h->z}, s);
	assert(fboat);
	clin_update_drain();
	n = ride_refuse_total();
	struct server_rpc fb = use(fboat->id, true);
	host_send(s, &fb);
	expect(n, RRF_OUT_OF_REACH, RRW_HOST, RRK_BOAT, fboat->id,
		"boat: a far boat names out_of_reach");

	/* --- saddled pig (ENTITY_USE) ---------------------------------------- */
	struct entity* pig = server_local_spawn_monster_at(
		(vec3) {(float)h->x + 1.0F, 4.0F, (float)h->z}, MONSTER_PIG, s);
	assert(pig);
	pig->data.monster.saddled = true;
	clin_update_drain();
	n = ride_refuse_total();
	struct server_rpc pm = use(pig->id, true);
	host_send(s, &pm);
	check(pig->data.monster.pig_ridden && ride_refuse_total() == n,
		"pig: an accepted host pig mount notes no refusal");
	n = ride_refuse_total();
	struct server_rpc gp = use(pig->id, true);
	(void)guest_send(s, &gp);
	expect(n, RRF_OCCUPIED_BY_OTHER, RRW_GUEST, RRK_PIG, pig->id,
		"pig: the guest's use of the host's pig names occupied_by_other");
	check(pig->data.monster.pig_ridden
		&& actor_ident_is_host(pig->data.monster.pig_rider_actor),
		"pig: the host still rides it (no decision change)");

	/* --- round 2 (Sol R66 #1): refusals at dispatch barriers -------------- */
	struct entity* dpig = server_local_spawn_monster_at(
		(vec3) {(float)h->x - 1.0F, 4.0F, (float)h->z}, MONSTER_PIG, s);
	assert(dpig);
	dpig->data.monster.saddled = true;
	clin_update_drain();
	dpig->data.monster.death_time = 1;
	n = ride_refuse_total();
	struct server_rpc dp = use(dpig->id, true);
	host_send(s, &dp);
	expect(n, RRF_TARGET_DYING, RRW_HOST, RRK_PIG, dpig->id,
		"pig: use of a dying saddled pig names target_dying");
	struct server_rpc boff2 = use(boat->id, false);
	host_send(s, &boff2);
	h->sleeping = true;
	n = ride_refuse_total();
	struct server_rpc hsb = use(boat->id, true);
	host_send(s, &hsb);
	h->sleeping = false;
	expect(n, RRF_ACTOR_SLEEPING, RRW_HOST, RRK_BOAT, boat->id,
		"boat: a sleeping host's boat use (dispatch sleep gate) names actor_sleeping");
	int saved_health = h->health;
	h->health = 0;
	n = ride_refuse_total();
	struct server_rpc hdb = use(boat->id, true);
	host_send(s, &hdb);
	h->health = saved_health;
	expect(n, RRF_ACTOR_DEAD, RRW_HOST, RRK_BOAT, boat->id,
		"boat: a dead host's boat use (dispatch dead gate) names actor_dead");
	g->sleeping = true;
	n = ride_refuse_total();
	struct server_rpc gsb = use(boat->id, true);
	(void)guest_send(s, &gsb);
	g->sleeping = false;
	expect(n, RRF_ACTOR_SLEEPING, RRW_GUEST, RRK_BOAT, boat->id,
		"boat: a sleeping guest's boat use (guest action gate) names actor_sleeping");
	/* r3 (Sol R66b): the guest respawn-plan gate (PREPARED / LOADING) */
	enum guest_respawn_phase saved_phase = s->guest_respawn_phase;
	s->guest_respawn_phase = GUEST_RESPAWN_PREPARED;
	n = ride_refuse_total();
	struct server_rpc grb = use(boat->id, true);
	(void)guest_send(s, &grb);
	s->guest_respawn_phase = saved_phase;
	expect(n, RRF_ACTOR_RESPAWNING, RRW_GUEST, RRK_BOAT, boat->id,
		"boat: a guest boat use during its respawn plan (PREPARED) names actor_respawning");
	check(!boat->data.boat.occupied, "boat: the barrier refusals mounted nothing");
	uint32_t saved_ack = s->input_ack_pending;
	s->input_ack_pending = 1;
	n = ride_refuse_total();
	struct server_rpc hho = host_intent(s, hcart->id, true);
	host_send(s, &hho);
	s->input_ack_pending = saved_ack;
	expect(n, RRF_INPUT_HANDOFF, RRW_HOST, RRK_CART, hcart->id,
		"host: a cart intent during an input handoff names input_handoff");
	check(!hcart->data.minecart.occupied, "host: the handoff refusal mounted nothing");
	/* the diagnostic clock is not world_time: a restarted world clock never
	 * moves a row's tick backwards */
	struct ride_refuse_rec t1, t2;
	s->world_time = 1000000;
	struct server_rpc w1 = host_intent(s, 0x7ffff2u, true);
	host_send(s, &w1);
	(void)ride_refuse_last(&t1);
	s->world_time = 0;
	struct server_rpc w2 = host_intent(s, 0x7ffff3u, true);
	host_send(s, &w2);
	(void)ride_refuse_last(&t2);
	check(t2.tick >= t1.tick && t1.tick < 1000000u,
		"clock: rows carry the monotonic diagnostic tick, not world_time");

	/* --- the queued row: bounded, rate-limited, named -------------------- */
	struct ride_refuse_rec q;
	unsigned popped = 0;
	char line[512];
	size_t len = 0;
	bool named = true;
	while(ride_refuse_pop(&q)) {
		popped++;
		len = ride_refuse_format(line, sizeof line, 1234u, &q);
		named = named && len > 0 && len < sizeof line
			&& strstr(line, "{\"event\":\"ride_refuse\",") == line
			&& strstr(line, "\"reason\":\"") && !strstr(line, "\"unknown\"");
	}
	printf("ride_refuse row (%zu B): %s\n", len, line);
	check(popped >= 1 && popped <= RIDE_REFUSE_RING && named,
		"queue: at most RIDE_REFUSE_RING rows queue unpopped, each a "
		"bounded named ride_refuse row");
	check(ride_refuse_last(&r) && popped + r.lost <= r.seq
		&& r.seq <= popped + r.lost + 1u,
		"queue: every note is queued or counted in lost");
	teardown(s);
}

int main(void) {
	harness_init();
	case_clock();
	case_all();
	return harness_result(TEST_NAME, "all");
}
