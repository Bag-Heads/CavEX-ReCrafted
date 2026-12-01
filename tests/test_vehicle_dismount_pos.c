/* DISMOUNT-POS (C55): local play places a dismounting rider the way Beta
 * 1.7.3 does. EntityBoat/EntityPig/EntityMinecart.interact on the vehicle
 * already ridden -> Entity.mountEntity toggle-off ->
 *   setLocationAndAngles(v.posX, v.boundingBox.minY + v.height, v.posZ)
 * [Entity.java:1047-1052], and setLocationAndAngles adds the rider's yOffset
 * (posY = y + yOffset, [Entity.java:681-685]): the eye-basis y used by both
 * server_player.y and the local player's pos[1] is the box top + 1.62.
 * Expected values are derived from that formula and the Beta box sizes
 * (boat setSize(1.5, 0.6), yOffset = height/2; minecart setSize(0.98, 0.7),
 * yOffset = height/2; pig setSize(0.9, 0.9), yOffset 0), never from running
 * the code under test.
 *
 * One case per process:
 *   host K      host mounts kind K (0 boat, 1 saddled pig, 2 cart) with its
 *               body away from the seat, dismounts with the real toggle-off
 *               RPC: server body = Beta spot, one host correction carrying it,
 *               the host's client body lands there; the guest is untouched.
 *   guest K     the split-screen guest does the same through its own route:
 *               guest body = Beta spot, one guest correction carrying it, the
 *               guest's client body lands there; the host is untouched.
 *   ceiling     a stone ceiling over the boat: Beta does no collision check at
 *               dismount, so the spot is the same formula (the head is inside
 *               the stone, as in Beta); the next ordinary sample walking out
 *               of the block is accepted (not stuck server-side).
 *   client K    (K 0 boat, 1 pig) round 2: the vehicle RELEASE alone (a
 *               mount switch sends exactly this) never relocates the client
 *               body; only the server's dismount correction does.
 *   clientcorr K the dismount correction alone (the vehicle's release still
 *               queued) lands the body on the server's spot AND ends the
 *               body's seat relation locally, so no tether can re-seat it.
 *   switch      a mount SWITCH (boat -> pig) is not a dismount: Beta's general
 *               mountEntity branch only clears riddenByEntity, so neither the
 *               server body nor the client body is relocated to the old
 *               boat's top (round 2: client assertion added).
 *   movingpig   round 2: the pig keeps moving after the dismount; its later
 *               MOVE (released, new position) must not overwrite the server
 *               correction's spot on the client.
 *   guestfull   round 2: the guest dismounts a boat while the client inbox
 *               token pool is full; the correction is not refused (the
 *               token is kept), the server's next update delivers it, and a
 *               next-update seat sample on the old token cannot undo the
 *               placement.
 *   xdim K      round 3: split dimensions (payloads ON); the dismount
 *               correction releases the vehicle in the corrected body's OWN
 *               world, not the primary payload (K 0 guest, K 1 host). */
#include "support/owner_swap_harness.h"
#include "entity/entity_boat.h"
#include "entity/entity_minecart.h"
#include "entity/entity_monster.h"
#include "entity/monsters_object.h"
#include "game/client_world_context.h"
#include "network/client_world_payload.h"
#include <stdlib.h>

enum vehicle_kind { V_BOAT, V_PIG, V_CART };

/* Beta box top above the entity position (minY + height - posY). */
static double beta_top_above_pos(enum vehicle_kind k) {
	if(k == V_BOAT)
		return (double)(0.6F - 0.6F / 2.0F); /* height - yOffset(height/2) */
	if(k == V_CART)
		return (double)(0.7F - 0.7F / 2.0F);
	return (double)0.9F; /* pig: yOffset 0 */
}

static struct entity* prop(struct server_local* s, enum vehicle_kind kind,
	double x, double z) {
	vec3 pos = {(float)x, 4.0F, (float)z};
	struct entity* e = kind == V_BOAT ? server_local_spawn_boat(pos, s)
		: kind == V_PIG ? server_local_spawn_monster_at(pos, MONSTER_PIG, s)
		: server_local_spawn_minecart_type(pos, s, 0);
	assert(e);
	if(kind == V_PIG) {
		e->data.monster.saddled = true;
		/* hold the pig still: the case reads the spot at the toggle */
		e->vel[0] = e->vel[1] = e->vel[2] = 0.0F;
	}
	clin_update_drain();
	return e;
}

static uint32_t s_seq;
static struct server_rpc use_rpc(struct server_local* s, const struct entity* e,
	bool desired, bool guest) {
	if(e->type == ENTITY_MINECART)
		return (struct server_rpc){.type = SRPC_MINECART_RIDE_INTENT,
			.payload.minecart_ride_intent = {.entity_id = e->id,
				.input_epoch = guest ? ((uint32_t)s->guest_generation
					| SRPC_GUEST_RIDE_EPOCH_BIT) : s->input_epoch_counter,
				.request_seq = ++s_seq, .desired_occupied = desired}};
	return (struct server_rpc){.type = SRPC_ENTITY_USE,
		.payload.entity_use = {.entity_id = e->id,
			.desired_occupied = desired}};
}

static bool rides(const struct server_local* s, const struct entity* e,
	uint32_t id) {
	(void)s;
	if(e->type == ENTITY_BOAT)
		return e->data.boat.occupied && e->data.boat.occupant_id == id;
	if(e->type == ENTITY_MINECART)
		return e->data.minecart.occupied && e->data.minecart.occupant_id == id;
	return e->data.monster.pig_ridden && e->data.monster.pig_rider_id == id;
}

/* The Beta spot from the SERVER vehicle at the toggle. */
static void beta_spot(const struct entity* v, enum vehicle_kind k, double out[3]) {
	out[0] = (double)v->pos[0];
	out[1] = (double)v->pos[1] + beta_top_above_pos(k) + (double)PLAYER_EYE_HEIGHT;
	out[2] = (double)v->pos[2];
}

static bool at(const struct server_player* p, const double w[3]) {
	return fabs(p->x - w[0]) < 1e-5 && fabs(p->y - w[1]) < 1e-5
		&& fabs(p->z - w[2]) < 1e-5;
}

static void case_host(unsigned kv) {
	enum vehicle_kind k = (enum vehicle_kind)kv;
	struct server_local* s = admitted_fixture();
	body_stand_at(s->guest_actor, 8.5, 0.5);
	const double gx = s->guest_actor->x, gy = s->guest_actor->y,
		gz = s->guest_actor->z;
	struct entity* v = prop(s, k, s->player.x + 1.0, s->player.z);
	struct server_rpc mount = use_rpc(s, v, true, false);
	host_send(s, &mount);
	clin_update_drain();
	check(rides(s, v, SERVER_LOCAL_PLAYER_ENTITY_ID), "host: mounted");
	/* The seat the rider reported (boat seat is posY - 0.3 + 1.12 + eye
	 * basis; any off-spot value proves the relocation): */
	s->player.x = (double)v->pos[0] + 0.4;
	s->player.y = (double)v->pos[1] + 1.32;
	s->player.z = (double)v->pos[2];
	double want[3];
	beta_spot(v, k, want);
	counters_reset();
	struct server_rpc off = use_rpc(s, v, false, false);
	host_send(s, &off);
	clin_update_drain();
	check(!rides(s, v, SERVER_LOCAL_PLAYER_ENTITY_ID), "host: dismounted");
	printf("host kind %u: server body (%.5f %.5f %.5f) want (%.5f %.5f %.5f)\n",
		kv, s->player.x, s->player.y, s->player.z, want[0], want[1], want[2]);
	check(at(&s->player, want),
		"host: server body at (v.x, v.minY + v.height + 1.62, v.z) (Beta)");
	check(host_pos_msgs >= 1 && host_pos_seq == s->player.correction_seq
		&& (host_pos_flags & PLAYER_CORRECTION_POSITION_ONLY),
		"host: the spot is sent on the host correction route");
	const struct entity* body = gstate.players[0].local_player;
	check(body && near3(body->pos, want[0], want[1], want[2]),
		"host: the host's client body lands on the Beta spot");
	check(s->guest_actor->x == gx && s->guest_actor->y == gy
		&& s->guest_actor->z == gz && guest_corrections == 0,
		"host: the guest body is untouched");
	teardown(s);
}

static void case_guest(unsigned kv) {
	enum vehicle_kind k = (enum vehicle_kind)kv;
	struct server_local* s = admitted_fixture();
	body_stand_at(s->guest_actor, 4.5, 0.5);
	const double hx = s->player.x, hy = s->player.y, hz = s->player.z;
	struct entity* v = prop(s, k, s->guest_actor->x + 1.0, s->guest_actor->z);
	struct server_rpc mount = use_rpc(s, v, true, true);
	check(guest_send(s, &mount), "guest: mount queued");
	clin_update_drain();
	check(rides(s, v, s->guest_entity_id), "guest: mounted");
	s->guest_actor->x = (double)v->pos[0] + 0.4;
	s->guest_actor->y = (double)v->pos[1] + 1.32;
	double want[3];
	beta_spot(v, k, want);
	counters_reset();
	struct server_rpc off = use_rpc(s, v, false, true);
	check(guest_send(s, &off), "guest: dismount queued");
	clin_update_drain();
	check(!rides(s, v, s->guest_entity_id), "guest: dismounted");
	printf("guest kind %u: server body (%.5f %.5f %.5f) want (%.5f %.5f %.5f)\n",
		kv, s->guest_actor->x, s->guest_actor->y, s->guest_actor->z, want[0],
		want[1], want[2]);
	check(at(s->guest_actor, want),
		"guest: server body at the Beta spot");
	check(guest_corrections >= 1 && fabs(guest_corr_pos[0] - want[0]) < 1e-5
		&& fabs(guest_corr_pos[1] - want[1]) < 1e-5
		&& fabs(guest_corr_pos[2] - want[2]) < 1e-5,
		"guest: the spot is sent on the guest's own correction route");
	const struct entity* body = gstate.players[1].local_player;
	check(body && near3(body->pos, want[0], want[1], want[2]),
		"guest: the guest's client body lands on the Beta spot");
	check(s->player.x == hx && s->player.y == hy && s->player.z == hz
		&& host_pos_msgs == 0, "guest: the host body is untouched");
	teardown(s);
}

static void case_ceiling(void) {
	struct server_local* s = admitted_fixture();
	struct entity* v = prop(s, V_BOAT, s->player.x + 1.0, s->player.z);
	const int cx = (int)floor(v->pos[0]), cz = (int)floor(v->pos[2]);
	/* Stone over the boat: the rider's head cell (feet at the box top). */
	const int head_y = (int)floor((double)v->pos[1] + 0.3 + 1.0);
	put_block(s, cx, head_y, cz, BLOCK_STONE, 0);
	struct server_rpc mount = use_rpc(s, v, true, false);
	host_send(s, &mount);
	check(rides(s, v, SERVER_LOCAL_PLAYER_ENTITY_ID), "ceiling: mounted");
	double want[3];
	beta_spot(v, V_BOAT, want);
	struct server_rpc off = use_rpc(s, v, false, false);
	host_send(s, &off);
	clin_update_drain();
	check(at(&s->player, want),
		"ceiling: same Beta spot, no collision adjustment at dismount");
	check(floor(s->player.y - (double)PLAYER_EYE_HEIGHT + 1.0) == head_y,
		"ceiling: the head is in the stone cell, exactly as Beta places it");
	/* Not stuck: the owner's next ordinary sample stepping out sideways is
	 * accepted at the new correction token. */
	const double nx = s->player.x - 0.5;
	host_sample(s, nx, s->player.y, s->player.z, true, s->player.correction_seq);
	check(fabs(s->player.x - nx) < 1e-9,
		"ceiling: the step out of the block is accepted");
	teardown(s);
}

static void case_client(unsigned kv) {
	enum vehicle_kind k = (enum vehicle_kind)kv;
	assert(k == V_BOAT || k == V_PIG);
	struct server_local* s = admitted_fixture();
	struct entity* v = prop(s, k, s->player.x + 1.0, s->player.z);
	struct server_rpc mount = use_rpc(s, v, true, false);
	host_send(s, &mount);
	clin_update_drain();
	struct entity* body = gstate.players[0].local_player;
	struct entity** cpp = dict_entity_get(gstate.entities, v->id);
	struct entity* cv = cpp ? *cpp : NULL;
	check(body && cv, "client: body and mirrored vehicle exist");
	if(!body || !cv) {
		teardown(s);
		return;
	}
	if(k == V_PIG) {
		/* Labelled injection: the paused fixture runs no entity tick, so no
		 * pig MOVE has mirrored the ride yet; seed exactly what that MOVE
		 * carries (pig_ridden + the host body's wire id). */
		cv->data.monster.pig_ridden = true;
		cv->data.monster.pig_rider_id = body->id;
	}
	check(k == V_BOAT ? (cv->data.boat.occupied
						 && cv->data.boat.occupant_id == body->id)
					  : (cv->data.monster.pig_ridden
						 && cv->data.monster.pig_rider_id == body->id),
		"client: the mirrored vehicle names the host body as rider");
	/* Body still at the seat (the tether's last write). */
	body->pos[0] = cv->pos[0] + 0.4F;
	body->pos[1] = cv->pos[1] + 1.32F;
	body->pos[2] = cv->pos[2];
	const double seat[3] = {body->pos[0], body->pos[1], body->pos[2]};
	struct AABB box;
	entity_make_world_bbox(cv, &box);
	const double want[3] = {cv->pos[0], (double)box.y2 + PLAYER_EYE_HEIGHT,
		cv->pos[2]};
	check(fabs(want[1] - ((double)cv->pos[1] + beta_top_above_pos(k)
		+ PLAYER_EYE_HEIGHT)) < 1e-5, "client: the box top is Beta's");
	/* The release alone, as it arrives from the local server. */
	if(k == V_BOAT) {
		struct client_rpc rel = {.type = CRPC_BOAT_CORRECTION,
			.payload.boat_state = {.entity_id = cv->id,
				.pos = {cv->pos[0], cv->pos[1], cv->pos[2]},
				.yaw = cv->orient[0], .occupied = false, .occupant_id = 0,
				.on_ground = cv->on_ground}};
		clin_process(&rel);
	} else {
		struct client_rpc rel = {.type = CRPC_ENTITY_MOVE,
			.payload.entity_move = {.entity_id = cv->id,
				.pos = {cv->pos[0], cv->pos[1], cv->pos[2]},
				.fuse = -1, .saddled = true, .pig_ridden = false,
				.pig_rider_id = 0}};
		clin_process(&rel);
	}
	printf("client kind %u: body (%.5f %.5f %.5f) spot (%.5f %.5f %.5f)\n", kv,
		body->pos[0], body->pos[1], body->pos[2], want[0], want[1], want[2]);
	check(near3(body->pos, seat[0], seat[1], seat[2]),
		"client: a vehicle release alone (as a mount switch sends) never "
		"relocates the body");
	teardown(s);
}

/* Seed the client pig mirror the paused fixture never publishes (labelled
 * injection: exactly what a pig MOVE carries while ridden). */
static void seed_client_pig(struct entity* cv, const struct entity* body) {
	cv->data.monster.pig_ridden = true;
	cv->data.monster.pig_rider_id = body->id;
}

#ifndef DISMOUNT_POS_R1_RED /* the round-1 tree has no dismount field */
static void case_clientcorr(unsigned kv) {
	enum vehicle_kind k = (enum vehicle_kind)kv;
	assert(k == V_BOAT || k == V_PIG);
	struct server_local* s = admitted_fixture();
	struct entity* v = prop(s, k, s->player.x + 1.0, s->player.z);
	struct server_rpc mount = use_rpc(s, v, true, false);
	host_send(s, &mount);
	clin_update_drain();
	struct client_session* hs = &gstate.players[0];
	struct entity* body = hs->local_player;
	struct entity** cpp = dict_entity_get(gstate.entities, v->id);
	struct entity* cv = cpp ? *cpp : NULL;
	check(body && cv, "clientcorr: body and mirrored vehicle exist");
	if(!body || !cv) {
		teardown(s);
		return;
	}
	if(k == V_PIG)
		seed_client_pig(cv, body);
	double want[3];
	beta_spot(v, k, want);
	/* The correction alone, the vehicle release still queued behind it. */
	struct client_rpc corr = {.type = CRPC_PLAYER_POS,
		.payload.player_pos = {
			.position = {(float)want[0], (float)want[1], (float)want[2]},
			.correction_seq = hs->player_sync.correction_seq + 1,
			.correction_flags = PLAYER_CORRECTION_POSITION_ONLY,
			.dismount = true, .dismount_vehicle_id = cv->id}};
	clin_process(&corr);
	check(near3(body->pos, want[0], want[1], want[2]),
		"clientcorr: the body is on the server's spot");
	check(k == V_BOAT ? !cv->data.boat.occupied : !cv->data.monster.pig_ridden,
		"clientcorr: the body's seat relation ended locally (no re-seat)");
	teardown(s);
}
#else
static void case_clientcorr(unsigned kv) {
	(void)kv;
	check(false, "clientcorr: needs the round-2 dismount correction field");
}
#endif

static void case_movingpig(void) {
	struct server_local* s = admitted_fixture();
	struct entity* v = prop(s, V_PIG, s->player.x + 1.0, s->player.z);
	struct server_rpc mount = use_rpc(s, v, true, false);
	host_send(s, &mount);
	clin_update_drain();
	struct entity* body = gstate.players[0].local_player;
	struct entity** cpp = dict_entity_get(gstate.entities, v->id);
	struct entity* cv = cpp ? *cpp : NULL;
	check(body && cv, "movingpig: body and mirrored pig exist");
	if(!body || !cv) {
		teardown(s);
		return;
	}
	seed_client_pig(cv, body);
	/* Labelled: the client copy of a walking pig lags the authority (a MOVE
	 * approach still in progress) by half a block. */
	cv->pos[0] = v->pos[0] - 0.5F;
	glm_vec3_copy(cv->pos, cv->pos_old);
	double want[3];
	beta_spot(v, V_PIG, want);
	struct server_rpc off = use_rpc(s, v, false, false);
	host_send(s, &off);
	clin_update_drain();
	check(at(&s->player, want), "movingpig: server body on the Beta spot");
	check(near3(body->pos, want[0], want[1], want[2]),
		"movingpig: client body on the server's spot after the correction");
	/* The pig walked on: its next MOVE carries the release and a NEW
	 * position (one block further). */
	struct client_rpc move = {.type = CRPC_ENTITY_MOVE,
		.payload.entity_move = {.entity_id = cv->id,
			.pos = {v->pos[0] + 1.0F, v->pos[1], v->pos[2]},
			.fuse = -1, .saddled = true, .pig_ridden = false,
			.pig_rider_id = 0}};
	clin_process(&move);
	printf("movingpig: body (%.5f %.5f %.5f) spot (%.5f %.5f %.5f)\n",
		body->pos[0], body->pos[1], body->pos[2], want[0], want[1], want[2]);
	check(near3(body->pos, want[0], want[1], want[2]),
		"movingpig: the later pig MOVE does not overwrite the spot");
	teardown(s);
}

static int delayed_running;
static void* delayed_consumer(void* unused) {
	(void)unused;
	thread_msleep(300);
	while(__atomic_load_n(&delayed_running, __ATOMIC_ACQUIRE)) {
		clin_update_drain();
		thread_msleep(1);
	}
	return NULL;
}

static void case_guestfull(void) {
	struct server_local* s = admitted_fixture();
	body_stand_at(s->guest_actor, 4.5, 0.5);
	struct entity* v = prop(s, V_BOAT, s->guest_actor->x + 1.0,
		s->guest_actor->z);
	struct server_rpc mount = use_rpc(s, v, true, true);
	check(guest_send(s, &mount), "guestfull: mount queued");
	clin_update_drain();
	check(rides(s, v, s->guest_entity_id), "guestfull: mounted");
	const double seat[3] = {(double)v->pos[0] + 0.4, (double)v->pos[1] + 1.32,
		(double)v->pos[2]};
	s->guest_actor->x = seat[0];
	s->guest_actor->y = seat[1];
	s->guest_actor->z = seat[2];
	const uint32_t old_tok = s->guest_actor->correction_seq;
	double want[3];
	beta_spot(v, V_BOAT, want);
	counters_reset();
	struct client_rpc filler = {.type = CRPC_TRANSFER_HOLD,
		.payload.transfer_hold = {.actor_slot = 2}}; /* rejected on drain */
	unsigned queued = 0;
	while(queued < 1024 && clin_try_rpc_send(&filler))
		queued++;
	check(queued > 0 && queued < 1024,
		"guestfull: the real client inbox token pool is full");
	struct server_rpc off = use_rpc(s, v, false, true);
	check(svin_rpc_send_from(guest_source(s), &off), "guestfull: dismount queued");
	struct thread consumer;
	__atomic_store_n(&delayed_running, 1, __ATOMIC_RELEASE);
	assert(thread_create(&consumer, delayed_consumer, NULL, 64));
	server_local_test_process_messages(s);
	__atomic_store_n(&delayed_running, 0, __ATOMIC_RELEASE);
	thread_join(&consumer);
	clin_update_drain();
	check(!rides(s, v, s->guest_entity_id), "guestfull: dismounted");
	/* C57: with no free inbox token the send is not refused (the token is
	 * NOT rolled back): clin_rpc_send_tagged retains it in the server's
	 * ordered pending ring, and the server's NEXT update delivers it first
	 * (server_local_update_body, order 2) -- the production timing. So
	 * delivery is judged after that update, at the owning client: the guest
	 * session adopted the server's new token and its body is on the spot. */
	uint32_t pending = 0;
	clin_rpc_pending_stats(&pending, NULL, NULL, NULL);
	printf("guestfull: before the next update: corrections seen %u, "
		"pending %u, server tok %u\n", guest_corrections, (unsigned)pending,
		(unsigned)s->guest_actor->correction_seq);
	check(s->guest_actor->correction_seq != old_tok,
		"guestfull: the server token advanced (the send was not refused)");
	/* Next update: it flushes the retained correction; then a seat sample
	 * still carrying the pre-dismount token arrives. */
	tick(s);
	const struct entity* gbody = gstate.players[1].local_player;
	printf("guestfull: corrections seen %u, client tok %u, server tok %u\n",
		guest_corrections, (unsigned)gstate.players[1].player_sync.correction_seq,
		(unsigned)s->guest_actor->correction_seq);
	check(guest_corrections >= 1
		&& gstate.players[1].player_sync.correction_seq
			== s->guest_actor->correction_seq
		&& gbody && near3(gbody->pos, want[0], want[1], want[2]),
		"guestfull: the dismount correction is delivered despite the full pool");
	guest_sample(s, seat[0], seat[1], seat[2], true, old_tok);
	printf("guestfull: guest body (%.5f %.5f %.5f) spot (%.5f %.5f %.5f) tok %u->%u\n",
		s->guest_actor->x, s->guest_actor->y, s->guest_actor->z, want[0],
		want[1], want[2], (unsigned)old_tok,
		(unsigned)s->guest_actor->correction_seq);
	check(at(s->guest_actor, want),
		"guestfull: an old-token seat sample cannot undo the placement");
	teardown(s);
}

static void case_switch(void) {
	struct server_local* s = admitted_fixture();
	struct entity* boat = prop(s, V_BOAT, s->player.x + 1.0, s->player.z);
	struct entity* pig = prop(s, V_PIG, s->player.x - 1.0, s->player.z);
	struct server_rpc mount = use_rpc(s, boat, true, false);
	host_send(s, &mount);
	check(rides(s, boat, SERVER_LOCAL_PLAYER_ENTITY_ID), "switch: on the boat");
	s->player.x = (double)boat->pos[0] + 0.4;
	s->player.y = (double)boat->pos[1] + 1.32;
	const double before_y = s->player.y;
	clin_update_drain();
	struct entity* body = gstate.players[0].local_player;
	assert(body);
	body->pos[0] = boat->pos[0] + 0.4F; /* the client seat */
	body->pos[1] = boat->pos[1] + 1.32F;
	body->pos[2] = boat->pos[2];
	const float cseat[3] = {body->pos[0], body->pos[1], body->pos[2]};
	struct server_rpc onto_pig = use_rpc(s, pig, true, false);
	host_send(s, &onto_pig);
	clin_update_drain();
	check(rides(s, pig, SERVER_LOCAL_PLAYER_ENTITY_ID)
		&& !rides(s, boat, SERVER_LOCAL_PLAYER_ENTITY_ID),
		"switch: boat released, pig mounted");
	double boat_spot[3];
	beta_spot(boat, V_BOAT, boat_spot);
	check(!at(&s->player, boat_spot) && s->player.y != boat_spot[1],
		"switch: a mount switch does not relocate onto the old boat top");
	printf("switch: client body (%.5f %.5f %.5f) seat (%.5f %.5f %.5f)\n",
		body->pos[0], body->pos[1], body->pos[2], cseat[0], cseat[1], cseat[2]);
	check(near3(body->pos, cseat[0], cseat[1], cseat[2]),
		"switch: the client body is not relocated onto the old boat top");
	(void)before_y;
	teardown(s);
}

#ifndef DISMOUNT_POS_R1_RED
/* Round 3 (R52b): split dimensions with world-bound client payloads ON. The
 * corrected body's vehicle lives in ITS view's payload; the primary payload
 * (CW_ENTITIES outside world-scoped dispatch, e.g. a guest correction from
 * clin_process_queued) is the OTHER world. K 0: host Nether (primary), guest
 * Overworld, the guest dismounts its pig. K 1 (mirror): guest Nether
 * (primary), host Overworld, the host dismounts its pig. The pig released
 * must be the corrected body's own (a lingering pig_ridden is what the seat
 * tether re-seats from), and a decoy pig with the same id in the other
 * world is never touched. */
static void xdim_reset(uint8_t index, uint32_t generation) {
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = index ? WORLD_DIM_NETHER
												  : WORLD_DIM_OVERWORLD,
			.local_entity = 1, .world_index = index,
			.world_generation = generation}});
}
static struct entity* xdim_pig(unsigned slot, uint32_t id, uint32_t rider) {
	struct clin_world_payload p;
	assert(clin_world_payload_of_slot(slot, &p) && p.entities);
	struct entity* pig = calloc(1, sizeof(*pig));
	assert(pig);
	pig->id = id;
	pig->type = ENTITY_MONSTER;
	pig->data.monster.id = MONSTER_PIG;
	pig->data.monster.saddled = true;
	pig->data.monster.pig_ridden = true;
	pig->data.monster.pig_rider_id = rider;
	*dict_entity_safe_get(p.entities, id) = pig;
	return pig;
}
static void case_xdim(unsigned kv) {
	struct client_ctx_registry* reg = clin_world_contexts();
	client_ctx_registry_retire(reg, 0);
	client_ctx_registry_retire(reg, 1);
	assert(clin_world_payloads_set_enabled(false));
	assert(clin_world_payloads_set_enabled(true));
	xdim_reset(0, 100); /* Overworld, slot 0 */
	xdim_reset(1, 200); /* Nether, slot 1: the primary payload */
	assert(clin_world_payload_primary_slot() == 1);
	const unsigned rider_view = kv == 0 ? 1u : 0u; /* the dismounting owner */
	const unsigned other_view = 1u - rider_view;
	assert(clin_world_payload_bind_view(0, rider_view));
	assert(clin_world_payload_bind_view(1, other_view));
	assert(clin_world_view_slot(rider_view) == 0
		&& clin_world_view_slot(other_view) == 1);
	static struct entity bodies[2];
	bodies[0].id = 1;
	bodies[1].id = 2;
	gstate.players[0].local_player = &bodies[0];
	gstate.players[1].local_player = &bodies[1];
	struct client_session* rs = &gstate.players[rider_view];
	struct entity* body = rs->local_player;
	const uint32_t pig_id = 40;
	struct entity* pig = xdim_pig(0, pig_id, body->id); /* rider's world */
	struct entity* decoy = xdim_pig(1, pig_id, body->id); /* other world */
	const float spot[3] = {3.5F, 70.52F, 4.5F};
	struct client_rpc corr = {.type = CRPC_PLAYER_POS,
		.payload.player_pos = {
			.position = {spot[0], spot[1], spot[2]},
			.correction_seq = rs->player_sync.correction_seq + 1,
			.correction_flags = PLAYER_CORRECTION_POSITION_ONLY,
			.dismount = true, .dismount_vehicle_id = pig_id}};
	/* The owner's own correction route: clin_apply_player_position is what
	 * the host's CRPC_PLAYER_POS and client_session_local_status's
	 * LOCAL_GUEST_CORRECTION both apply, outside world-scoped dispatch. */
	check(clin_apply_player_position(rs, &corr), "xdim: correction applied");
	printf("xdim %u: rider view %u, own pig ridden %d, other-world pig "
		"ridden %d\n", kv, rider_view, (int)pig->data.monster.pig_ridden,
		(int)decoy->data.monster.pig_ridden);
	check(near3(body->pos, spot[0], spot[1], spot[2]),
		"xdim: the body is on the server's spot");
	check(!pig->data.monster.pig_ridden && pig->data.monster.pig_rider_id == 0,
		"xdim: the pig in the rider's own world is released (no re-seat)");
	check(decoy->data.monster.pig_ridden,
		"xdim: the other world's same-id pig is untouched");
}
#else
static void case_xdim(unsigned kv) {
	(void)kv;
	check(false, "xdim: needs the round-2 dismount correction field");
}
#endif

int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "host";
	unsigned k = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
	harness_init();
	if(!strcmp(which, "xdim") && k < 2) {
		case_xdim(k);
		return harness_result("test_vehicle_dismount_pos", which);
	}
	if(!strcmp(which, "host") && k < 3) case_host(k);
	else if(!strcmp(which, "guest") && k < 3) case_guest(k);
	else if(!strcmp(which, "ceiling")) case_ceiling();
	else if(!strcmp(which, "client") && k < 2) case_client(k);
	else if(!strcmp(which, "switch")) case_switch();
	else if(!strcmp(which, "clientcorr") && k < 2) case_clientcorr(k);
	else if(!strcmp(which, "movingpig")) case_movingpig();
	else if(!strcmp(which, "guestfull")) case_guestfull();
	else check(false, "unknown case");
	return harness_result("test_vehicle_dismount_pos", which);
}
