/* G8-VEHICLE-SEAMS-01: mounted save/Leave/death/transfer boundaries.
 * Beta Entity.writeToNBT writes pose/motion/rotation, NOT ridingEntity or
 * riddenByEntity; EntityPig writes Saddle, EntityMinecart writes cargo.
 * Existing serializers and committed lifecycle handlers are the witnesses.
 * One positive case/process, never WILL_FAIL; all injection is labelled. */
#include "support/owner_swap_harness.h"
#include "entity/entity_boat.h"
#include "entity/entity_minecart.h"
#include "entity/entity_monster.h"
#include "entity/monsters_object.h"
#include "network/server_transfer.h"
#include "network/entity_archive.h"
#include "network/client_world_payload.h"
#include "game/difficulty.h"
#include "game/gui/screen_death.h"
#include "game/autopilot.h"
#include "game/client_world_context.h"
#include "chunk_mesher.h"
#include "network/client_frame_worlds.h"

static void settle_guest_presentation(struct server_local* s) {
	/* COMMIT is followed by a real streamed body-admission handshake. Do not
	 * seed a mount into that still-inert phase and mislabel a readiness failure
	 * as vehicle RED. No fabricated capacity or gameplay-success replies. */
	struct client_session* guest = &gstate.players[1];
	for(unsigned i = 0; i < 2000 && !guest->local_gameplay_ready; i++) {
		(void)client_session_request_local_gameplay(guest);
		pump_handshake(s);
		s->paused = false; tick(s); s->paused = true;
	}
	assert(guest->local_gameplay_ready && guest->local_player
		&& s->guest_actor->finished_loading);
	if(s->a2w_guest_presentation) {
		/* Echo the actual admitted body's correction token via its real RPC
		 * path, exactly as the existing owner-swap transfer fixture does. */
		step(s); /* a new logical update retires the admission's pose-reject latch */
		guest_sample(s, s->guest_actor->x, s->guest_actor->y, s->guest_actor->z,
			s->guest_actor->on_ground, guest->player_sync.correction_seq);
	}
	assert(!server_transfer_actor_inert(s, s->guest_actor));
}

static enum server_transfer_state drive_transfer(struct server_local* s, uint32_t id) {
	s->paused = false;
	for(unsigned i = 0; i < 4000; i++) {
		enum server_transfer_state state = server_transfer_state_of(s, id);
		if(state == SERVER_TRANSFER_COMMITTED || state == SERVER_TRANSFER_ROLLED_BACK) {
			s->paused = true; return state;
		}
		tick(s);
		client_acks_marker(s);
	}
	s->paused = true;
	return server_transfer_state_of(s, id);
}

static struct entity* create_vehicle(struct server_local* s,
	struct server_player* p, unsigned kind) {
	struct server_world* w = server_local_world_of(s, p); assert(w);
	uint32_t id = server_local_gen_id(s);
	struct entity* e = calloc(1, sizeof(*e)); assert(e);
	/* Fixture injection through real constructors + existing membership seam:
	 * explicit owner-world vehicle avoids pretending slot-0 spawn APIs can
	 * create a boat/cart in the secondary world. */
	if(kind == 0) entity_boat(id, e, true, w);
	else if(kind == 1) entity_monster(id, e, true, w, MONSTER_PIG);
	else entity_minecart(id, e, true, w);
	e->teleport(e, (vec3){(float)p->x + 1.0F,
		(float)p->y - PLAYER_EYE_HEIGHT, (float)p->z});
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(e->pos[0]));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(e->pos[2]));
	/* load_chunk reports a NEW load, not residency; admission may already
	 * own this column. Resolve that column before requesting a new load. */
	struct server_chunk* loaded = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
	if(!loaded) assert(server_world_load_chunk(w, cx, cz, &loaded));
	assert(loaded);
	*dict_entity_safe_get(s->entities, id) = e;
	assert(server_local_test_entity_join(s, id));
	if(kind == 1) e->data.monster.saddled = true;
	return e;
}

static void seed_mount(struct server_local* s, struct entity* e,
	struct server_player* p, unsigned kind) {
	struct actor_ident actor = server_local_actor_ident(s, p);
	uint32_t id = p == &s->player ? SERVER_LOCAL_PLAYER_ENTITY_ID : s->guest_entity_id;
	/* Boat/pig lifecycle witnesses start at production admission. Cart
	 * admission remains host-only; its existing guest relation is a fixture
	 * for release/lifetime regressions, not a new guest cart feature. */
	if(kind < 2) {
		clin_update_drain();
		struct server_rpc rpc = {.type = SRPC_ENTITY_USE,
			.payload.entity_use = {.entity_id = e->id, .desired_occupied = true}};
		if(p == &s->player) host_send(s, &rpc);
		else assert(guest_send(s, &rpc));
		assert(kind == 0 ? e->data.boat.occupied && e->data.boat.occupant_id == id
			&& actor_ident_equal(e->data.boat.rider_actor, actor)
			: e->data.monster.pig_ridden && e->data.monster.pig_rider_id == id
			&& actor_ident_equal(e->data.monster.pig_rider_actor, actor));
	} else {
		e->data.minecart.occupied = true;
		e->data.minecart.occupant_id = id;
		e->data.minecart.rider_actor = actor; /* S1 seam (Opus, disclosed) */
		e->data.minecart.ride_epoch = 91;
		e->data.minecart.pending_throttle = 2;
		p->riding_minecart = true;
	}
	p->rider_vel_x = p == &s->player ? 0 : .125F;
	p->rider_vel_z = p == &s->player ? 0 : -.25F;
}

static bool mounted(const struct entity* e, unsigned kind) {
	return kind == 0 ? e->data.boat.occupied
		: kind == 1 ? e->data.monster.pig_ridden : e->data.minecart.occupied;
}
static bool released(const struct entity* e, unsigned kind) {
	if(kind == 0) return !e->data.boat.occupied && !e->data.boat.occupant_id
		&& actor_ident_is_host(e->data.boat.rider_actor)
		&& e->data.boat.rider_vel_x == 0 && e->data.boat.rider_vel_z == 0;
	if(kind == 1) return !e->data.monster.pig_ridden && !e->data.monster.pig_rider_id
		&& actor_ident_is_host(e->data.monster.pig_rider_actor);
	return !e->data.minecart.occupied && !e->data.minecart.occupant_id
		&& !e->data.minecart.ride_epoch && !e->data.minecart.pending_throttle;
}
static void host_retained(struct server_local* s, struct entity* h) {
	check(s->player.riding_boat && h->data.boat.occupied
		&& h->data.boat.occupant_id == SERVER_LOCAL_PLAYER_ENTITY_ID
		&& actor_ident_is_host(h->data.boat.rider_actor),
		"lifecycle: host stays mounted throughout the guest operation");
}

static struct server_local* fixture(bool separate) {
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	if(separate) {
		/* Real transaction BEFORE mount injection establishes the second world.
		 * No faked capacity replies or successful sends are used. */
		uint32_t id = 0;
		assert(server_transfer_request(s, s->guest_actor, WORLD_DIM_NETHER, &id) == SERVER_TRANSFER_OK);
		assert(drive_transfer(s, id) == SERVER_TRANSFER_COMMITTED);
		settle_guest_presentation(s);
		assert(server_local_world_of(s, s->guest_actor) != server_local_world_of(s, &s->player));
	}
	return s;
}

static void codec_roundtrip(const struct archived_entity* record, unsigned kind) {
	void* arena = NULL;
	struct nbt_list* built = chunk_entities_build(
		&(struct chunk_entities){.entities = (struct archived_entity*)record, .count = 1}, &arena);
	check(built && arena, "snapshot: actual vehicle NBT builder accepts the mounted record");
	if(!built || !arena) { chunk_entities_build_free(arena); return; }
	nbt_node list = {.type = TAG_LIST, .name = "Entities", .payload.tag_list = built};
	struct chunk_entities restored = {0};
	bool parsed = chunk_entities_parse(&list,
		WCOORD_CHUNK_OFFSET((w_coord_t)floorf(record->pos[0])),
		WCOORD_CHUNK_OFFSET((w_coord_t)floorf(record->pos[2])), &restored);
	check(parsed && restored.count == 1, "snapshot: actual vehicle NBT parser round trips one record");
	if(parsed && restored.count == 1) {
		const struct archived_entity* r = &restored.entities[0];
		check(r->kind == record->kind, "snapshot: vehicle kind survives NBT round trip");
		if(kind == 1) check(r->data.monster.saddled,
			"snapshot: actual NBT round trip preserves saddle on the pig");
		if(kind == 2) {
			check(!r->data.minecart.occupied && !r->data.minecart.occupant_source_id,
				"snapshot: serialized cart restores no runtime rider attachment");
			check(r->data.minecart.inventory[0].id == record->data.minecart.inventory[0].id
				&& r->data.minecart.inventory[0].count == record->data.minecart.inventory[0].count,
				"snapshot: actual cart NBT round trip preserves cargo");
		}
	}
	chunk_entities_free(&restored); chunk_entities_build_free(arena);
}
static void archive_vehicle(struct server_local* s, struct entity* e, unsigned kind) {
	struct archived_entity out = {0};
	server_local_test_archive_entity(e, &out);
	check(out.kind == (kind == 0 ? ARCHIVED_ENTITY_BOAT
		: kind == 1 ? ARCHIVED_ENTITY_MONSTER : ARCHIVED_ENTITY_MINECART),
		"snapshot: mounted entity uses the unchanged vehicle archive kind");
	if(kind == 1) check(out.data.monster.saddled,
		"snapshot: detached guest snapshot preserves the pig's saddle");
	codec_roundtrip(&out, kind);
	if(kind == 2) {
		/* Type-0 runtime occupancy is the seam under test; a separate type-1
		 * cart proves cargo serialization without claiming chest carts ride. */
		struct entity* cargo = create_vehicle(s, s->guest_actor, 2);
		cargo->data.minecart.minecart_type = 1;
		cargo->data.minecart.inventory[0] = (struct item_data){.id = ITEM_DIAMOND, .count = 7};
		server_local_test_archive_entity(cargo, &out);
		check(out.data.minecart.inventory[0].id == ITEM_DIAMOND
			&& out.data.minecart.inventory[0].count == 7,
			"snapshot: chest-cart cargo remains on the vehicle, never in player inventory");
		codec_roundtrip(&out, 2);
	}
}

static void case_save_leave(unsigned kind, bool separate, bool only_leave) {
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* guest_mount = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0);
	seed_mount(s, guest_mount, s->guest_actor, kind);
	struct server_player* g = s->guest_actor;
	struct server_rpc_source old = guest_source(s);
	g->inventory.items[INVENTORY_SLOT_MAIN] = (struct item_data){.id = ITEM_DIAMOND, .count = 13};
	g->health = 112;
	double x = g->x, y = g->y, z = g->z;
	enum world_dim dimension = g->dimension;
	if(!only_leave) {
		/* Real complete-world checkpoint. No direct replacement of serialized
		 * mount state or runtime actor record. Ordering needs an observable
		 * stage seam: see T01-result.md for the preimage ordering discrepancy. */
		bool saved = server_local_checkpoint_guests(s);
		check(saved, "save: ordinary complete-world checkpoint accepts a mounted guest");
		check(s->guest_actor == g && mounted(guest_mount, kind)
			&& g->x == x && g->y == y && g->z == z && g->health == 112,
			"save: detached SERIALIZABLE snapshot preserves the live authoritative mount/body");
		host_retained(s, host);
		archive_vehicle(s, guest_mount, kind);
		if(!saved) { server_local_worlds_discard_secondary(s); teardown(s); return; }
	}
	bool left = server_local_guest_leave(s, old);
	clin_update_drain();
	check(left && !s->guest_actor && !s->guest_generation,
		"Leave: committed checkpoint releases guest before generation/body invalidation");
	check(released(guest_mount, kind), "Leave: reciprocal vehicle relation/steering retires at the boundary");
	host_retained(s, host);
	if(left) {
		client_session_clear_windows(&gstate.players[1]);
		memset(&gstate.players[1], 0, sizeof(gstate.players[1]));
		/* Actual disk reopen of level.dat, then existing saved-guest provider.
		 * This intentionally does not manufacture gameplay readiness. */
		level_archive_discard(&s->level);
		assert(level_archive_create(&s->level, s->level_name));
		struct server_rpc_source next;
		bool created = server_local_guest_create(s, &next);
		check(created, "reload: detached saved guest is readable from real disk");
		if(created) {
			struct server_player* p = s->guest_actor;
			check(next.generation > old.generation && !p->riding_boat && !p->riding_minecart
				&& !mounted(guest_mount, kind), "reload: new generation inherits no runtime attachment");
			/* Beta Entity.java:751,780-782 / NBTTagDouble.java:17-22:
			 * saved Pos and the reloaded live position remain exact doubles. */
			check(p->x == x && p->y == y && p->z == z && isfinite(p->x) && isfinite(p->y)
				&& isfinite(p->z) && p->dimension == dimension && p->health == 112
				&& p->inventory.items[INVENTORY_SLOT_MAIN].id == ITEM_DIAMOND
				&& p->inventory.items[INVENTORY_SLOT_MAIN].count == 13,
				"reload: finite owner-world pose, dimension, health and inventory survive");
			check(!server_local_guest_correct_position_for(s, old.generation, PLAYER_CORRECTION_POSITION_ONLY),
				"reload: departed generation cannot correct the replacement body");
		}
	}
	/* Secondary retirement requires no guest committed to that world. Release
	 * current provider first; this is teardown, not the Leave witness. */
	if(s->guest_actor) guest_release(s);
	server_local_worlds_discard_secondary(s);
	teardown(s);
}

struct publication_attempt {
	struct server_local* server;
	struct server_rpc_source source;
	uint32_t started, done;
	bool sent;
};
static void* publish_guest(void* user) {
	struct publication_attempt* attempt = user;
	__atomic_store_n(&attempt->started, 1, __ATOMIC_RELEASE);
	attempt->sent = server_local_guest_publish(attempt->server, attempt->source);
	__atomic_store_n(&attempt->done, 1, __ATOMIC_RELEASE);
	return NULL;
}
/* Starts the real producer on a worker and waits up to 100 ms for it to
 * return; true = it returned (the caller joins the worker). */
static bool publish_attempt_run(struct publication_attempt* attempt, struct thread* publisher) {
	assert(thread_create(publisher, publish_guest, attempt, 64));
	ptime_t start = time_get();
	while(!__atomic_load_n(&attempt->started, __ATOMIC_ACQUIRE)) {
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1);
	}
	start = time_get();
	while(!__atomic_load_n(&attempt->done, __ATOMIC_ACQUIRE)
		&& time_diff_ms(start, time_get()) < 100) thread_msleep(1);
	return __atomic_load_n(&attempt->done, __ATOMIC_ACQUIRE);
}
static unsigned failure_window_items;
static void failure_consumed(const struct client_rpc* call, void* user) {
	consumed(call, user);
	if(call->type == CRPC_WINDOW_ITEMS) failure_window_items++;
}
static void seam_drain_all(void);
static void seam_saturate(uint64_t generation, uint64_t stale_ticket);
static void seam_relieve(void);
static void case_failure(unsigned kind, bool separate, bool allocation) {
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* e = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0); seed_mount(s, e, s->guest_actor, kind);
	struct server_rpc_source source = guest_source(s);
	struct server_player* g = s->guest_actor;
	double x = g->x, y = g->y, z = g->z;
	string_t path; string_init_set(path, s->level.file_name);
	if(allocation) {
		/* Existing entity-gather allocation seam is INSIDE the real chunk
		 * checkpoint, not a simulated failed send or guest record writer. */
		server_local_test_fail_next_entity_gather();
	} else string_set_str(s->level.file_name, test_fixture_join(split_path, "/absent/level.dat"));
	check(!server_local_guest_leave(s, source), "failure: real checkpoint failure refuses Leave");
	check(s->guest_actor == g && s->guest_generation == source.generation
		&& mounted(e, kind) && g->x == x && g->y == y && g->z == z,
		"failure: refused checkpoint retains usable mount, actor, pose and retry ownership");
	host_retained(s, host);
	string_set(s->level.file_name, path); string_clear(path);
	/* Actual token saturation, then private snapshot publication retry. */
	/* Accepted private envelope, stale ticket: real transport consumes tokens,
	 * while the real client rejects it without changing admission/body state. */
	struct client_rpc harmless = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .generation = source.generation,
			.ticket = s->guest_ticket ^ UINT64_C(1), .result = LOCAL_GUEST_ATTACHED}};
	unsigned n = 0; while(clin_try_rpc_send_local(&harmless, 1, source.generation)) n++;
	assert(n > 0 && !clin_rpc_headroom(1));
	failure_window_items = 0;
	clin_test_set_consume_observer(failure_consumed, NULL);
	/* JOIN-BOUND ORIG positive: all 16 tokens taken, FIFO free. The batch is
	 * admitted whole and in order behind the full inbox, at once. */
	struct publication_attempt queued = {.server = s, .source = source};
	struct thread publisher;
	ptime_t start;
	bool admitted = publish_attempt_run(&queued, &publisher) && queued.sent;
	start = time_get(); /* a regressed (blocking) producer is joined, never hung on */
	while(!__atomic_load_n(&queued.done, __ATOMIC_ACQUIRE)) {
		clin_update_drain(); assert(time_diff_s(start, time_get()) < 20); thread_msleep(1);
	}
	thread_join(&publisher);
	check(admitted && !clin_rpc_batch_reserved(),
		"failure ORIG: full client inbox admits the guest snapshot in order behind it without waiting for consumer");
	check(s->guest_actor == g && mounted(e, kind), "failure ORIG: queued publication leaves mount usable");
	seam_drain_all();
	check(failure_window_items == 1,
		"failure ORIG: the client consumes exactly one queued snapshot (no loss, no duplicate)");
	/* JOIN-BOUND re-pin: the refusal that still exists -- every inbox token
	 * taken AND the pending FIFO at its test-lowered cap (P01's fixture). */
	seam_saturate(source.generation, s->guest_ticket ^ UINT64_C(1));
	/* Preimage publication BLOCKS on a full inbox. Run the actual producer in
	 * a worker so that missing refusal is behavioral FAIL, not a deadlocked
	 * fixture. No consumer runs until the refusal observation is complete.
	 * The 100ms scheduling allowance is a liveness guard, not a perf claim. */
	struct publication_attempt attempt = {.server = s, .source = source};
	bool refused = publish_attempt_run(&attempt, &publisher) && !attempt.sent;
	check(refused, "failure: real full client inbox and full pending FIFO refuse guest snapshot publication without waiting for consumer");
	check(s->guest_actor == g && mounted(e, kind), "failure: refused publication leaves mount usable");
	/* Return actual tokens and join the real blocked producer before retry. */
	start = time_get();
	while(!__atomic_load_n(&attempt.done, __ATOMIC_ACQUIRE)) {
		clin_update_drain(); assert(time_diff_s(start, time_get()) < 20); thread_msleep(1);
	}
	thread_join(&publisher);
	check(clin_rpc_batch_reserved() > 0, "failure: the refused snapshot holds its FIFO room for the retry");
	seam_relieve(); /* tokens AND FIFO room return; production cap restored */
	check(server_local_guest_publish(s, source), "failure: private snapshot publication retries on actual released tokens");
	seam_drain_all();
	check(failure_window_items == 2 && !clin_rpc_batch_reserved(),
		"failure: the retry delivers exactly one more snapshot and releases the held room");
	clin_test_set_consume_observer(consumed, NULL);
	bool left = server_local_guest_leave(s, source); clin_update_drain();
	check(left && released(e, kind), "failure: successful retry settles precisely the guest mount");
	host_retained(s, host);
	if(s->guest_actor) guest_release(s);
	server_local_worlds_discard_secondary(s); teardown(s);
}

static void case_death(unsigned kind, bool separate) {
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* e = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0); seed_mount(s, e, s->guest_actor, kind);
	struct server_player* g = s->guest_actor;
	bool accepted = false;
	(void)server_local_damage_actor_result(s, g, MAX_PLAYER_HEALTH * 2, 0, 0, &accepted);
	clin_update_drain();
	check(accepted && g->health == 0, "death: production damage commits a real guest death");
	check(released(e, kind) && !g->riding_boat && !g->riding_minecart
		&& g->rider_vel_x == 0 && g->rider_vel_z == 0,
		"death: matching vehicle reciprocal relation/body/steering clears eagerly");
	host_retained(s, host);
	check(server_local_checkpoint_guests(s), "death: zero-health detached body can checkpoint in the death tick");
	/* Real respawn request. The headless rig has no mesher workers; use the
	 * existing backend readiness fixture used by test_local_guest rather than
	 * pretend rendering completed. The READY still traverses the real owned
	 * queue/handler, and its exact lifetime/epoch is production-generated. */
	struct server_rpc respawn = {.type = SRPC_RESPAWN,
		.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
	check(guest_send(s, &respawn), "respawn: dead guest request enters the owned queue");
	/* Cross-world death asks the REAL client for capacity first. Drive that
	 * exchange via full updates; never synthesize a successful capacity send. */
	for(unsigned i = 0; i < 2000 && s->guest_respawn_phase != GUEST_RESPAWN_LOADING; i++) {
		s->paused = false; tick(s); s->paused = true;
	}
	bool loading = s->guest_respawn_phase == GUEST_RESPAWN_LOADING;
	check(loading, "respawn: real planning/capacity exchange reaches LOADING");
	if(loading) {
		struct server_world* destination = server_local_guest_respawn_target(s); assert(destination);
		w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
		w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
		struct server_chunk* column = dict_server_chunks_get(destination->chunks, S_CHUNK_ID(cx, cz));
		if(!column) assert(server_world_load_chunk(destination, cx, cz, &column));
		assert(column);
		/* Fixture injection: publish the backend target-column readiness bit.
		 * This does not certify native/mesher/controller readiness. */
		column->sent = true;
		struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
			.payload.local_guest = {.ticket = s->guest_ticket,
				.action = LOCAL_GUEST_RESPAWN_READY, .owner = 1,
				.generation = s->guest_generation, .respawn_epoch = s->guest_respawn_epoch}};
		check(guest_send(s, &ready), "respawn: exact owned READY enters real transport");
		server_local_guest_respawn_poll(s); clin_update_drain();
	}
	check(g->health == MAX_PLAYER_HEALTH && !g->riding_boat && !g->riding_minecart
		&& !mounted(e, kind), "respawn: fresh detached body never reattaches to the dead mount");
	host_retained(s, host);
	guest_release(s); server_local_worlds_discard_secondary(s); teardown(s);
}

static void case_destroy(unsigned kind, bool separate) {
	assert(kind < 2);
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* e = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0); seed_mount(s, e, s->guest_actor, kind);
	uint32_t id = e->id;
	struct server_world* w = server_local_entity_world(s, e); assert(w);
	if(kind == 1) {
		/* Fixture selects a deterministic terminal hit and nonempty Beta
		 * nextInt(3) loot roll; damage, death, loot and release are production. */
		e->health = 1;
		struct java_random probe;
		int64_t seed = 0;
		for(;; seed++) {
			jrand_set_seed(&probe, seed);
			/* Fresh fatal hit: EntityLiving death pitch consumes two floats
			 * (:340), then the first corpse tick's living-sound roll (:104)
			 * precedes the drop roll. Select a silent schedule and two pork. */
			(void)jrand_next_float(&probe);
			(void)jrand_next_float(&probe);
			int voice = jrand_next_int_bound(&probe, 1000);
			if(voice >= e->data.monster.living_sound_time
			   && jrand_next_int_bound(&probe, 3) == 2) break;
		}
		jrand_set_seed(&e->gameplay_rng, seed);
	}
	struct server_rpc attack = {.type = SRPC_ENTITY_ATTACK,
		.payload.entity_attack = {.entity_id = id}};
	for(unsigned n = 0; n < (kind == 0 ? 5u : 1u); n++) assert(guest_send(s, &attack));
	if(kind == 1) {
		/* Pig death/loot begins on its first server tick after the fatal hit. */
		server_world_begin_update(w);
		assert(server_local_test_tick_entities_w(s, w)); clin_update_drain();
	}
	/* Inspect death-edge loot before its real pickup delay expires during
	 * the pig's 20-tick death animation; later pickup is not missing loot. */
	unsigned planks = 0, sticks = 0, pork = 0, drops = 0;
	dict_entity_it_t it; dict_entity_it(it, s->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* drop = dict_entity_ref(it)->value;
		if(drop->type == ENTITY_ITEM) {
			drops++;
			check(server_local_entity_world(s, drop) == w,
				"destroy: each drop belongs to the destroyed mount's world");
			if(drop->data.item.item.id == BLOCK_PLANKS) planks += drop->data.item.item.count;
			if(drop->data.item.item.id == ITEM_STICK) sticks += drop->data.item.item.count;
			if(drop->data.item.item.id == ITEM_PORKCHOP) pork += drop->data.item.item.count;
		}
		dict_entity_next(it);
	}
	check(kind == 0 ? drops == 5 && planks == 3 && sticks == 2
		: drops == 1 && pork == 2,
		"destroy: Beta boat 3-planks/2-sticks or pig nextInt(3) loot is preserved");
	for(unsigned n = 0; n < 25 && dict_entity_get(s->entities, id); n++) {
		server_world_begin_update(w);
		assert(server_local_test_tick_entities_w(s, w)); clin_update_drain();
	}
	check(!dict_entity_get(s->entities, id), "destroy: real owned attack and entity ticks retire the admitted mount");
	check(!s->guest_actor->riding_boat && !s->guest_actor->riding_minecart
		&& !server_local_actor_vehicle(s, s->guest_actor),
		"destroy: no guest reciprocal ride survives destruction");
	host_retained(s, host);
	guest_release(s); server_local_worlds_discard_secondary(s); teardown(s);
}

static void case_host_respawn(unsigned kind, bool separate) {
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* guest = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0); seed_mount(s, guest, s->guest_actor, kind);
	struct server_respawn_plan plan;
	bool ready = server_local_prepare_respawn_plan(s, &plan);
	check(ready, "host respawn: real respawn plan prepares");
	if(ready) server_local_respawn_fresh_body(s, &plan);
	clin_update_drain();
	check(released(host, 0) && !s->player.riding_boat,
		"host respawn: host relation settles before fresh-body reset");
	check(mounted(guest, kind) && server_local_actor_resolve(s, guest_ident(s)) == s->guest_actor,
		"host respawn: guest lifetime and mount survive the host boundary");
	guest_release(s); server_local_worlds_discard_secondary(s); teardown(s);
}

static void case_transfer(unsigned kind, bool separate, bool refuse) {
	struct server_local* s = fixture(separate);
	struct entity* host = create_vehicle(s, &s->player, 0);
	struct entity* e = create_vehicle(s, s->guest_actor, kind);
	seed_mount(s, host, &s->player, 0); seed_mount(s, e, s->guest_actor, kind);
	struct server_player* g = s->guest_actor;
	if(kind == 1) {
		/* Measure refusal from the authoritative seat established by a real pig tick. */
		assert(e->tick_server && !e->tick_server(e, s));
		assert(isfinite(g->x) && isfinite(g->y) && isfinite(g->z));
	}
	enum world_dim original = g->dimension;
	enum world_dim destination = original == WORLD_DIM_OVERWORLD ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
	double x = g->x, y = g->y, z = g->z;
	uint32_t id = 0;
	if(refuse) server_transfer_test_fault(SERVER_TRANSFER_FAULT_TELEPORTER);
	enum server_transfer_rc rc = server_transfer_request(s, g, destination, &id);
	check(rc == SERVER_TRANSFER_OK, "transfer: existing transaction accepts an otherwise valid mounted actor");
	if(rc != SERVER_TRANSFER_OK) {
		server_transfer_test_fault(SERVER_TRANSFER_FAULT_NONE);
		guest_release(s); server_local_worlds_discard_secondary(s); teardown(s); return;
	}
	enum server_transfer_state result = drive_transfer(s, id);
	if(refuse) {
		/* Pig (kind 1): the rider legitimately follows its wandering mount, so
		 * the preserved pose is the live seat: one more real pig tick reseats
		 * the rider, then it must sit exactly on the pig. Boat/cart keep the
		 * exact pose (no server reseat). (Opus, T02b) */
		bool pose_kept = kind == 1
			? (!e->tick_server(e, s) && g->x == (double)e->pos[0]
			   && g->z == (double)e->pos[2] && isfinite(g->y))
			: (g->x == x && g->y == y && g->z == z);
		check(result == SERVER_TRANSFER_ROLLED_BACK && mounted(e, kind)
			&& g->dimension == original && pose_kept,
			"transfer refusal: actual PREPARE failure preserves source mount/pose and retryability");
		host_retained(s, host);
		server_transfer_test_fault(SERVER_TRANSFER_FAULT_NONE);
		id = 0; rc = server_transfer_request(s, g, destination, &id);
		check(rc == SERVER_TRANSFER_OK, "transfer refusal: same live actor can retry");
		if(rc == SERVER_TRANSFER_OK) result = drive_transfer(s, id);
	}
	check(result == SERVER_TRANSFER_COMMITTED && released(e, kind)
		&& !g->riding_boat && !g->riding_minecart && g->dimension == destination,
		"transfer: COMMIT settles source relation before installing destination membership");
	host_retained(s, host);
	if(result == SERVER_TRANSFER_COMMITTED) {
		settle_guest_presentation(s);
		id = 0; rc = server_transfer_request(s, g, original, &id);
		check(rc == SERVER_TRANSFER_OK, "round trip: detached guest can return");
		if(rc == SERVER_TRANSFER_OK) check(drive_transfer(s, id) == SERVER_TRANSFER_COMMITTED
			&& g->dimension == original && !mounted(e, kind),
			"round trip: returning does not resurrect source mount attachment");
		host_retained(s, host);
	}
	guest_release(s); server_local_worlds_discard_secondary(s); teardown(s);
}

static unsigned retry_installed, retry_ready;
static uint64_t retry_ticket, retry_generation, retry_epoch;
static void retry_consumed(const struct client_rpc* call, void* user) {
	consumed(call, user);
	if(call->type != CRPC_LOCAL_GUEST || call->payload.local_guest.ticket != retry_ticket
	   || call->payload.local_guest.generation != retry_generation) return;
	if(call->payload.local_guest.result == LOCAL_GUEST_INSTALLED) retry_installed++;
	if(call->payload.local_guest.result == LOCAL_GUEST_GAMEPLAY_READY
	   && call->payload.local_guest.respawn_epoch == retry_epoch) retry_ready++;
}
static void retry_pressure(struct server_local* s) {
	struct client_rpc filler = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .generation = s->guest_generation,
			.ticket = s->guest_ticket ^ UINT64_C(1), .result = LOCAL_GUEST_ATTACHED}};
	unsigned n = 0;
	while(clin_try_rpc_send_local(&filler, 1, s->guest_generation)) n++;
	assert(n == 16 && !clin_rpc_headroom(1));
}
/* JOIN-BOUND re-pin (2026-11-25, merge/JOIN-BOUND-VEHICLE-SEAMS-DIAG.md).
 * JOIN-BOUND made guest batches (publish snapshot, ACCEPT, respawn completion)
 * FIFO-admitted: a full client inbox alone no longer refuses them, they are
 * queued whole and in order behind it (retry_pressure above is now the ORIG
 * POSITIVE fixture). A refusal now means "no FIFO room", so the refusal
 * fixture is the one test_local_guest P01 uses: every inbox token taken AND
 * the pending FIFO at a test-lowered cap. The cap is at least the largest
 * guest batch (6): a cap below a held reservation is an unreachable state.
 * A refused batch holds its room (clin_rpc_batch_reserved) for the retry.
 * No server update runs in the saturated state: there, ordinary output waits
 * on the client by design while a reservation is held (diagnosis flag 2,
 * JOIN-BOUND-RESERVE-STALL); this file neither exercises nor hides that. */
#define SEAM_FIFO_CAP 8u
/* Real client consumption of the inbox AND the pending FIFO, in order
 * (consume observers see every message; the FIFO flush is the server-side
 * step this single-threaded fixture owns). */
static void seam_drain_all(void) {
	for(unsigned guard = 0;; guard++) {
		assert(guard < 100000);
		clin_update_drain();
		if(clin_rpc_flush_pending()) break;
	}
	clin_update_drain();
}
static void seam_saturate_fill(uint64_t generation, uint64_t stale_ticket, unsigned fifo_fill) {
	seam_drain_all();
	assert(!clin_rpc_batch_reserved()); /* a held room would make the fill wait */
	clin_test_set_pending_capacity(SEAM_FIFO_CAP);
	struct client_rpc filler = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .generation = generation,
			.ticket = stale_ticket, .result = LOCAL_GUEST_ATTACHED}};
	unsigned n = 0;
	while(clin_try_rpc_send_local(&filler, 1, generation)) n++;
	assert(n == 16 && !clin_rpc_headroom(1));
	for(unsigned i = 0; i < fifo_fill; i++)
		assert(clin_rpc_send_local(&filler, 1, generation)); /* deferred, no wait */
}
static void seam_saturate(uint64_t generation, uint64_t stale_ticket) {
	seam_saturate_fill(generation, stale_ticket, SEAM_FIFO_CAP);
}
static void retry_saturate(struct server_local* s) {
	seam_saturate(s->guest_generation, s->guest_ticket ^ UINT64_C(1));
}
/* Drain everything, then restore the production FIFO cap (the setter needs
 * an empty FIFO). A held reservation is left as the product holds it. */
static void seam_relieve(void) {
	seam_drain_all();
	clin_test_set_pending_capacity(0);
}
static void case_accept_host_transfer(bool orig) {
	struct server_local* s = split_fixture();
	string_set_str(s->level_name, split_path);
	s->paused = true; s->split_view_radius = 4;
	stream_to_marker(s); acknowledge(s); s->thread_started = true; enable_split(s);
	struct client_session* guest = &gstate.players[1];
	assert(client_session_request_local_join(guest));
	pump_handshake(s); /* real OFFER binds the guest and schedules ACCEPT */
	assert(guest->local_phase == CLIENT_GUEST_INSTALLING && guest->local_pending);
	retry_ticket = s->guest_ticket; retry_generation = s->guest_generation;
	retry_installed = 0; clin_test_set_consume_observer(retry_consumed, NULL);
	struct server_world_handle world = server_world_handle_of(server_local_world_of(s, s->guest_actor));
	if(orig) retry_pressure(s); /* ORIG positive: 16 tokens taken, FIFO free */
	else retry_saturate(s);
	client_session_flush_local(guest); /* client relinquishes retry on enqueue */
	assert(!guest->local_pending);
	server_local_test_process_messages(s);
	if(orig) {
		check(!s->guest_accept_publish.pending && s->guest_snapshot_sent && !retry_installed
			&& !clin_rpc_batch_reserved(),
			"F5 ORIG: full inbox admits the real ACCEPT batch whole and in order behind it, not yet consumed");
	} else {
		check(s->guest_accept_publish.pending && !s->guest_snapshot_sent && !retry_installed,
			"F5: full inbox and full pending FIFO retain a real ACCEPT after the client's successful enqueue");
		/* Room returns BEFORE the transfer opens, so only the transfer can
		 * still defer the ACCEPT (the F5 state that can still happen). */
		seam_relieve();
	}
	uint32_t id = 0;
	assert(server_transfer_request(s, &s->player, WORLD_DIM_NETHER, &id) == SERVER_TRANSFER_OK);
	assert(server_transfer_active(s) && s->transfer[0].open && !s->transfer[1].open);
	server_local_guest_join_capacity_tick(s);
	if(!orig) check(s->guest_accept_publish.pending && !retry_installed,
		"F5: unrelated open host transfer defers pending guest ACCEPT without cancellation");
	clin_update_drain();
	check(drive_transfer(s, id) == SERVER_TRANSFER_COMMITTED,
		"F5: unrelated host transfer reaches real COMMIT");
	for(unsigned i = 0; i < 2000 && !retry_installed; i++) {
		client_acks_marker(s); s->paused = false; tick(s); s->paused = true;
	}
	check(retry_installed == 1 && s->guest_snapshot_sent && !s->guest_accept_publish.pending,
		"F5: drain and active updates eventually deliver exactly one INSTALLED without re-asking ACCEPT");
	struct server_world_handle current = server_world_handle_of(server_local_world_of(s, s->guest_actor));
	check(s->guest_ticket == retry_ticket && s->guest_generation == retry_generation
		&& current.world_index == world.world_index && current.generation == world.generation,
		"F5: guest lifetime, ticket and committed world survive the host transfer");
	assert(guest->local_pending && guest->local_pending_action == LOCAL_GUEST_CONFIRM);
	pump_handshake(s); /* complete the existing CONFIRM, never re-ask ACCEPT */
	for(unsigned i = 0; i < 3; i++) { s->paused = false; tick(s); s->paused = true; }
	check(retry_installed == 1 && !guest->local_pending && s->guest_confirmed
		&& guest->local_phase == CLIENT_GUEST_ATTACHED,
		"F5: later server updates neither duplicate INSTALLED nor require client retry");
	guest_release(s); server_local_worlds_discard_secondary(s); teardown(s);
}

static void case_respawn_hazards(void) {
	struct server_local* s = admitted_fixture();
	struct server_player* g = s->guest_actor;
	string_set_str(s->level_name, split_path);
	retry_ticket = s->guest_ticket; retry_generation = s->guest_generation;
	clin_test_set_consume_observer(retry_consumed, NULL);
	for(unsigned hazard = 0; hazard < 2; hazard++) {
		/* Dead-body seam injection; planning, READY, fresh-body commit and each
		 * environmental pass use production mailbox/update handlers. */
		g->health = 0; g->finished_loading = true; g->has_death_pos = true;
		g->death_x = g->x; g->death_y = g->y; g->death_z = g->z;
		struct server_rpc respawn = {.type = SRPC_RESPAWN,
			.payload.respawn = {.owner = 1, .generation = retry_generation}};
		assert(guest_send(s, &respawn));
		assert(s->guest_respawn_phase == GUEST_RESPAWN_LOADING);
		struct server_world* w = server_local_guest_respawn_target(s); assert(w);
		w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
		w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
		struct server_chunk* column = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
		if(!column) assert(server_world_load_chunk(w, cx, cz, &column));
		column->sent = true; /* existing backend target-column readiness seam */
		retry_epoch = s->guest_respawn_epoch; retry_ready = 0;
		retry_saturate(s); /* JOIN-BOUND re-pin: inbox AND pending FIFO full */
		struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
			.payload.local_guest = {.owner = 1, .ticket = retry_ticket,
				.generation = retry_generation, .action = LOCAL_GUEST_RESPAWN_READY,
				.respawn_epoch = retry_epoch}};
		assert(svin_rpc_send_from(guest_source(s), &ready));
		server_local_test_process_messages(s);
		assert(s->guest_respawn_publish.pending && g->health == MAX_PLAYER_HEALTH && !retry_ready);
		assert(clin_rpc_batch_reserved()); /* the refused completion holds its room */
		/* Hold the already-refused completion for deterministic real updates:
		 * temporarily withhold snapshot validity, rather than racing a second
		 * producer against batch admission. Hazards and their tick gates stay on. */
		/* 8bc24398c (L214) ticks the guest's held map too; an out-of-range
		 * hotbar index is no longer a safe snapshot-refusal injection.
		 * Invalidation is an existing publication gate, with all slots valid. */
		bool invalidated = g->inventory.invalidated;
		g->inventory.invalidated = true;
		seam_relieve(); /* tokens and FIFO room return before any update */
		if(hazard == 0) g->fire = 20; /* the next live cadence applies burn damage */
		else g->y = VOID_KILL_Y - 1; /* deterministic world-independent void contact */
		for(unsigned i = 0; i < 3; i++) { s->paused = false; tick(s); s->paused = true; }
		check(s->guest_respawn_publish.pending && !retry_ready && !g->finished_loading
			&& g->health == MAX_PLAYER_HEALTH,
			hazard == 0 ? "W2: pending completion survives real fire-enabled updates without pre-READY damage"
			: "W2: pending completion survives real void-enabled updates without pre-READY damage");
		g->inventory.invalidated = invalidated;
		server_local_guest_respawn_poll(s); clin_update_drain();
		check(retry_ready == 1 && g->finished_loading && !s->guest_respawn_publish.pending
			&& s->guest_respawn_phase == GUEST_RESPAWN_IDLE && g->health == MAX_PLAYER_HEALTH,
			"W2: one queued READY releases the committed body without repeating fresh-body effects");
		g->hurt_resist_time = 0;
		s->paused = false; tick(s); s->paused = true;
		check(g->health < MAX_PLAYER_HEALTH,
			hazard == 0 ? "W2 control: same real update applies fire damage after READY is queued"
			: "W2 control: same real update applies void damage after READY is queued");
	}
	teardown(s);
}

/* N1: observe admission, not just client application. This callback only
 * records values; it never sends or consumes a token. */
static unsigned melee_health, melee_velocity, melee_order_count;
static int melee_order[16];
static void melee_enqueued(const struct client_rpc* call, void* unused) {
	(void)unused;
	if(call->type == CRPC_PLAYER_SET_HEALTH) melee_health++;
	if(call->type == CRPC_LOCAL_PLAYER_VELOCITY
	   && call->payload.local_player_velocity.owner == 1) melee_velocity++;
	int entry = call->type;
	if(call->type == CRPC_LOCAL_GUEST) {
		if(call->payload.local_guest.ticket != retry_ticket
		   || call->payload.local_guest.generation != retry_generation
		   || call->payload.local_guest.respawn_epoch != retry_epoch) return;
		if(call->payload.local_guest.result == LOCAL_GUEST_CORRECTION) entry = -1;
		else if(call->payload.local_guest.result == LOCAL_GUEST_GAMEPLAY_READY) entry = -2;
		else return;
	} else if(call->type != CRPC_PLAYER_SET_HEALTH && call->type != CRPC_WINDOW_ITEMS
		&& call->type != CRPC_PLAYER_HOTBAR_SLOT && call->type != CRPC_INVENTORY_SLOT) return;
	if(melee_order_count < sizeof(melee_order) / sizeof(*melee_order))
		melee_order[melee_order_count] = entry;
	melee_order_count++;
}

static bool (*melee_real_tick)(struct entity*, struct server_local*);
static unsigned melee_ticks, melee_guest_swings;
static bool melee_tick(struct entity* e, struct server_local* s) {
	int previous = e->data.monster.attack_time;
	bool removed = melee_real_tick(e, s);
	melee_ticks++;
	if(!removed && previous <= 1
	   && e->data.monster.attack_time == MOB_ATTACK_COOLDOWN_TICKS
	   && e->data.monster.target_actor.slot == ACTOR_SLOT_GUEST) melee_guest_swings++;
	return removed;
}

/* Keep five free tokens: the valid completion needs six. Ordinary world/mob
 * traffic can use the five, but no consumer runs during a successful update.
 * A watchdog drains only on a blocked regression so RED can report damage
 * instead of hanging. GREEN must never need that emergency consumer. */
static unsigned melee_emergency_drains;
static int melee_update_done;
static void* melee_watchdog(void* unused) {
	(void)unused;
	ptime_t start = time_get();
	while(!__atomic_load_n(&melee_update_done, __ATOMIC_ACQUIRE)) {
		if(time_diff_s(start, time_get()) > 2) {
			melee_emergency_drains++;
			while(!__atomic_load_n(&melee_update_done, __ATOMIC_ACQUIRE)) {
				clin_update_drain(); thread_msleep(1);
			}
			break;
		}
		thread_msleep(1);
	}
	return NULL;
}
/* JOIN-BOUND STRICT (Astra r2, 2026-11-25): each pending update runs under a
 * REAL capacity refusal with a valid snapshot: every inbox token taken and
 * the pending FIFO at cap SEAM_FIFO_CAP holding 3 entries, i.e. room for 5,
 * one short of the 6-message completion -- the old "five free, needs six"
 * distinction moved into the FIFO. "never blocks" stays asserted, and these
 * cases PASS today: in these fixtures the update sends its ordinary output
 * only before its poll refuses and takes the reservation, never after. They
 * would catch an update that sends ordinary output after the refusal (the
 * diagnosis flag 2 wait), but they do NOT prove or reproduce
 * JOIN-BOUND-RESERVE-STALL; that needs its own failing test (session 2). The
 * previous room is released first only so the fill itself cannot wait; the
 * update's own poll refuses again and re-reserves. */
static void strict_capacity_refusal(void) {
	seam_drain_all();
	clin_rpc_batch_release(); /* fixture: the refill must not wait on a held room */
	clin_test_set_pending_capacity(0);
	seam_saturate_fill(retry_generation, retry_ticket ^ UINT64_C(1), SEAM_FIFO_CAP - 5);
	assert(!clin_rpc_headroom(1));
}
static void strict_report(const char* where) {
	uint32_t pending = 0, exhausted = 0;
	clin_rpc_pending_stats(&pending, NULL, NULL, &exhausted);
	printf("STRICT %s reserved=%u pending=%u exhausted_total=%u emergency_drains=%u\n",
		where, clin_rpc_batch_reserved(), pending, exhausted, melee_emergency_drains);
	check(clin_rpc_batch_reserved() == 6 && pending + 6 > SEAM_FIFO_CAP,
		"STRICT: after the pending updates the completion is still refused on capacity (room for 6 held, FIFO short of it)");
}
static void melee_pressure_tick(struct server_local* s) {
	strict_capacity_refusal();
	struct thread watchdog;
	__atomic_store_n(&melee_update_done, 0, __ATOMIC_RELEASE);
	assert(thread_create(&watchdog, melee_watchdog, NULL, 64));
	s->paused = false;
	server_local_test_update_once(s); /* archive stays on its owning thread */
	s->paused = true;
	__atomic_store_n(&melee_update_done, 1, __ATOMIC_RELEASE);
	thread_join(&watchdog);
}

static void case_respawn_melee(void) {
	struct server_local* s = admitted_fixture();
	struct server_player* g = s->guest_actor;
	string_set_str(s->level_name, split_path);
	server_local_request_difficulty(DIFFICULTY_NORMAL);
	/* The saved guest default spawn is y=80; this superflat fixture's actual
	 * ground is y=4. Seed a grounded spawn before real death/respawn planning. */
	g->spawn_x = g->spawn_z = 0; g->spawn_y = 4;
	body_stand_at(&s->player, 10.5, 10.5);
	/* Fixture setup: suppress unrelated natural animals and settle streaming;
	 * the zombie's production targeting, movement and melee remain enabled. */
	s->render_demo_mob = MONSTER_ZOMBIE;
	for(unsigned i = 0; i < 120; i++) { s->paused = false; tick(s); s->paused = true; }
	assert(server_local_difficulty(s) == DIFFICULTY_NORMAL);
	bool accepted = false;
	(void)server_local_damage_actor_result(s, g, MAX_PLAYER_HEALTH * 2, 0, 0, &accepted);
	clin_update_drain();
	check(accepted && g->health == 0 && g->has_death_pos,
		"N1: production damage commits a real guest death");
	struct server_rpc respawn = {.type = SRPC_RESPAWN,
		.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
	assert(guest_send(s, &respawn) && s->guest_respawn_phase == GUEST_RESPAWN_LOADING);
	struct server_world* w = server_local_guest_respawn_target(s); assert(w);
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
	struct server_chunk* column = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
	if(!column) assert(server_world_load_chunk(w, cx, cz, &column));
	column->sent = true; /* existing backend readiness seam; no fabricated status */
	retry_ticket = s->guest_ticket; retry_generation = s->guest_generation;
	retry_epoch = s->guest_respawn_epoch; retry_ready = 0;
	clin_test_set_consume_observer(retry_consumed, NULL);
	retry_saturate(s); /* JOIN-BOUND re-pin: inbox AND pending FIFO full */
	struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .ticket = retry_ticket,
			.generation = retry_generation, .action = LOCAL_GUEST_RESPAWN_READY,
			.respawn_epoch = retry_epoch}};
	assert(svin_rpc_send_from(guest_source(s), &ready));
	server_local_test_process_messages(s);
	check(s->guest_respawn_publish.pending && !g->finished_loading
		&& g->health == MAX_PLAYER_HEALTH && !retry_ready && clin_rpc_batch_reserved(),
		"N1: full inbox and full pending FIFO refuse completion after the real fresh-body commit");
	/* Setup traffic below runs with the production cap; every pending update
	 * then re-creates the real capacity refusal (strict_capacity_refusal). The
	 * snapshot remains valid throughout; each update refuses exclusively on
	 * capacity. */
	seam_relieve();
	/* Worn armor is fixture state on the committed fresh body. */
	struct item_data armor = {.id = ITEM_DIAMOND_CHESTPLATE, .count = 1, .durability = 0};
	const unsigned armor_slot = INVENTORY_SLOT_ARMOR + ARMOR_TYPE_CHESTPLATE;
	inventory_set_slot(&g->inventory, armor_slot, armor);
	int roof_x = (int)floor(g->x), roof_z = (int)floor(g->z);
	for(int x = roof_x - 3; x <= roof_x + 3; x++)
		for(int z = roof_z - 3; z <= roof_z + 3; z++) {
			put_block(s, x, 7, z, BLOCK_STONE, 0); /* shade without obstructing eye LOS */
			clin_update_drain();
		}
	struct entity* zombie = server_local_spawn_monster_at(
		(vec3){(float)g->x + 1.0F, (float)(g->y - PLAYER_EYE_HEIGHT), (float)g->z},
		MONSTER_ZOMBIE, s);
	assert(zombie && zombie->tick_server && zombie->added_to_chunk);
	melee_real_tick = zombie->tick_server; zombie->tick_server = melee_tick;
	clin_update_drain();
	clin_test_set_rpc_observer(melee_enqueued, NULL);
	for(unsigned i = 0; i < MOB_ATTACK_WINDUP_TICKS + 2 * MOB_ATTACK_COOLDOWN_TICKS + 2; i++) {
		if(s->guest_respawn_publish.pending) melee_pressure_tick(s);
		else { s->paused = false; tick(s); s->paused = true; }
	}
	struct item_data worn; inventory_get_slot(&g->inventory, armor_slot, &worn);
	printf("N1 pose guest=(%.3f,%.3f,%.3f) zombie=(%.3f,%.3f,%.3f) target=%u attack=%d windup=%d\n",
		g->x, g->y, g->z, zombie->pos[0], zombie->pos[1], zombie->pos[2],
		zombie->data.monster.target_actor.slot, zombie->data.monster.attack_time,
		zombie->data.monster.attack_windup);
	printf("N1 witness ticks=%u guest_swings=%u health=%d armor_wear=%u health_replies=%u velocity_replies=%u emergency_drains=%u\n",
		melee_ticks, melee_guest_swings, g->health, worn.durability, melee_health,
		melee_velocity, melee_emergency_drains);
	check(melee_ticks >= MOB_ATTACK_COOLDOWN_TICKS && melee_guest_swings >= 2,
		"N1: real Normal zombie attempts repeated melee through real server updates");
	check(s->guest_respawn_publish.pending && !g->finished_loading && !retry_ready
		&& g->health == MAX_PLAYER_HEALTH && worn.id == armor.id && worn.count == armor.count
		&& worn.durability == armor.durability,
		"N1: capacity-refused guest keeps MAX health and unworn armor before READY");
	check(!melee_health && !melee_velocity && !melee_order_count && !melee_emergency_drains,
		"N1: pending melee enqueues no health/velocity/snapshot reply and never blocks");
	strict_report("N1 after pending updates");
	clin_test_set_rpc_observer(NULL, NULL);
	seam_relieve(); /* room returns; the reservation stays as the product holds it */
	/* Same live attacker, real damage entry, drained transport: host routing
	 * still applies while guest completion is pending. */
	int host_health = s->player.health;
	s->player.hurt_resist_time = 0;
	server_local_hurt_player_for(s, &s->player, zombie); clin_update_drain();
	check(s->player.health < host_health, "N1 control: the same zombie still damages the host");
	check(s->guest_respawn_publish.pending && !retry_ready,
		"N1: host damage does not admit the pending guest completion");
	melee_health = melee_velocity = melee_order_count = 0;
	clin_test_set_rpc_observer(melee_enqueued, NULL);
	server_local_guest_respawn_poll(s);
	const int ordered[] = {CRPC_PLAYER_SET_HEALTH, CRPC_WINDOW_ITEMS,
		CRPC_PLAYER_HOTBAR_SLOT, CRPC_INVENTORY_SLOT, -1, -2};
	check(melee_order_count == 6 && !memcmp(melee_order, ordered, sizeof(ordered)),
		"N1: drain admits health, inventory, correction, then READY in exact order");
	clin_update_drain();
	for(unsigned i = 0; i < 3; i++) { server_local_guest_respawn_poll(s); clin_update_drain(); }
	check(retry_ready == 1 && g->finished_loading && !s->guest_respawn_publish.pending,
		"N1: retry consumes exactly one matching epoch READY");
	clin_test_set_rpc_observer(NULL, NULL);
	for(unsigned i = 0; i < 2 * MOB_ATTACK_COOLDOWN_TICKS && g->health == MAX_PLAYER_HEALTH; i++) {
		s->paused = false; tick(s); s->paused = true;
	}
	inventory_get_slot(&g->inventory, armor_slot, &worn);
	check(g->health < MAX_PLAYER_HEALTH && worn.durability > armor.durability,
		"N1 control: the same zombie damages guest health and armor after READY");
	check(retry_ready == 1, "N1: later combat updates do not duplicate READY");
	teardown(s);
}

static void core_land(struct server_local* s, struct server_player* p) {
	/* Resolved six-block airborne displacement followed by a landing, through
	 * the production sampler (no fabricated damage amount or fall scalar). */
	p->y = 4.0 + PLAYER_EYE_HEIGHT; p->on_ground = false; p->fall_distance = 0;
	assert(server_local_player_vertical_sample_for(s, p, p->y + 6.0, -1.0F, false));
	assert(p->fall_distance == 6.0F);
	assert(server_local_player_vertical_sample_for(s, p, p->y, 0.0F, true));
	p->on_ground = true;
}
static void core_pressure_update(struct server_local* s, bool landing) {
	strict_capacity_refusal();
	struct thread watchdog;
	__atomic_store_n(&melee_update_done, 0, __ATOMIC_RELEASE);
	assert(thread_create(&watchdog, melee_watchdog, NULL, 64));
	if(landing) core_land(s, s->guest_actor);
	s->paused = false; server_local_test_update_once(s); s->paused = true;
	__atomic_store_n(&melee_update_done, 1, __ATOMIC_RELEASE);
	thread_join(&watchdog);
}
static struct entity* core_arrow(struct server_local* s) {
	dict_entity_it_t it;
	dict_entity_it(it, s->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_ARROW && e->data.arrow.from_skeleton) return e;
		dict_entity_next(it);
	}
	return NULL;
}
static void core_aim_arrow(struct entity* arrow, const struct server_player* p) {
	/* Deterministic impact trajectory of an actual AI-fired arrow: preserve
	 * its production shooter attribution, constructor and sweep/damage code. */
	arrow->teleport(arrow, (vec3){(float)p->x, 4.8F, (float)p->z - 1.5F});
	glm_vec3_copy((vec3){0, 0, 2}, arrow->vel);
	arrow->data.arrow.in_ground = false;
}
static struct entity* core_creeper(struct server_local* s, const struct server_player* target) {
	/* Vertical airburst leaves terrain/LOS intact; it still runs the complete
	 * creeper explosion and density/damage passes. No horizontal shove hides
	 * the health/armor guard behind unrelated position-correction traffic. */
	struct entity* e = server_local_spawn_monster_at(
		(vec3){(float)target->x, (float)target->y + 4.5F, (float)target->z}, MONSTER_CREEPER, s);
	assert(e && e->added_to_chunk);
	e->data.monster.fuse = CREEPER_FUSE_TICKS; /* existing terminal-fuse fixture seam */
	return e;
}
static void case_respawn_damage_core(unsigned kind) {
	const char* cause = kind == 0 ? "skeleton-arrow" : kind == 1 ? "creeper-explosion" : "fall-landing";
	struct server_local* s = admitted_fixture();
	struct server_player* g = s->guest_actor;
	string_set_str(s->level_name, split_path);
	server_local_request_difficulty(DIFFICULTY_NORMAL);
	g->spawn_x = g->spawn_z = 0; g->spawn_y = 4; /* grounded superflat spawn */
	body_stand_at(&s->player, 10.5, 10.5);
	s->render_demo_mob = MONSTER_ZOMBIE; /* only suppress unrelated natural animals */
	for(unsigned i = 0; i < 120; i++) { s->paused = false; tick(s); s->paused = true; }
	assert(server_local_difficulty(s) == DIFFICULTY_NORMAL);
	bool accepted = false;
	(void)server_local_damage_actor_result(s, g, MAX_PLAYER_HEALTH * 2, 0, 0, &accepted);
	clin_update_drain(); assert(accepted && !g->health && g->has_death_pos);
	struct server_rpc respawn = {.type = SRPC_RESPAWN,
		.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
	assert(guest_send(s, &respawn) && s->guest_respawn_phase == GUEST_RESPAWN_LOADING);
	struct server_world* w = server_local_guest_respawn_target(s); assert(w);
	struct server_chunk* column = dict_server_chunks_get(w->chunks, S_CHUNK_ID(0, 0));
	assert(column); column->sent = true; /* existing backend readiness seam */
	retry_ticket = s->guest_ticket; retry_generation = s->guest_generation;
	retry_epoch = s->guest_respawn_epoch; retry_ready = 0;
	clin_test_set_consume_observer(retry_consumed, NULL);
	retry_saturate(s); /* JOIN-BOUND re-pin: inbox AND pending FIFO full */
	struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .ticket = retry_ticket,
			.generation = retry_generation, .action = LOCAL_GUEST_RESPAWN_READY,
			.respawn_epoch = retry_epoch}};
	assert(svin_rpc_send_from(guest_source(s), &ready));
	server_local_test_process_messages(s);
	assert(s->guest_respawn_publish.pending && !g->finished_loading && g->health == MAX_PLAYER_HEALTH);
	assert(clin_rpc_batch_reserved()); /* the refused completion holds its room */
	/* STRICT: setup with the production cap; every pending update re-creates
	 * the real capacity refusal (see strict_capacity_refusal). */
	seam_relieve();
	const unsigned slot = INVENTORY_SLOT_ARMOR + ARMOR_TYPE_CHESTPLATE;
	struct item_data armor = {.id = ITEM_DIAMOND_CHESTPLATE, .count = 1};
	inventory_set_slot(&g->inventory, slot, armor);
	struct entity* arrow = NULL;
	uint32_t creeper_id = 0;
	if(kind == 0) {
		/* Actual skeleton AI shot and production arrow flush, with shade to
		 * avoid sun damage and deterministic trajectory only at impact. */
		for(int x = 4; x <= 7; x++) {
			put_block(s, x, 7, 0, BLOCK_STONE, 0); clin_update_drain();
		}
		assert(server_local_spawn_monster_at((vec3){5.5F, 4.0F, 0.5F}, MONSTER_SKELETON, s));
		clin_update_drain();
		core_pressure_update(s, false);
		arrow = core_arrow(s); assert(arrow && arrow->data.arrow.owner_id && !arrow->data.arrow.from_player);
		core_aim_arrow(arrow, g);
	} else if(kind == 1) { creeper_id = core_creeper(s, g)->id; clin_update_drain(); }
	clin_test_set_rpc_observer(melee_enqueued, NULL);
	core_pressure_update(s, kind == 2);
	struct item_data worn; inventory_get_slot(&g->inventory, slot, &worn);
	if(kind == 0) {
		check(core_arrow(s) == arrow && arrow->pos[2] > (float)g->z,
			"R02c arrow: real skeleton-fired projectile sweeps across the unfinished guest body");
		/* arrow_test_actor already excludes unfinished bodies before damage_core;
		 * the core-only RED must not be misreported as an arrow regression. */
	} else if(kind == 1) {
		struct server_world_explosion_cost cost; server_world_explosion_last_cost(&cost);
		check(!dict_entity_get(s->entities, creeper_id) && cost.entities >= 1,
			"R02c explosion: real creeper tick detonates and reaches the guest victim pass");
	} else check(g->fall_distance == 0, "R02c fall: production landing bills and clears real sampled displacement");
	printf("R02c %s pending health=%d armor_wear=%u health_replies=%u velocity_replies=%u private_replies=%u emergency_drains=%u\n",
		cause, g->health, worn.durability, melee_health, melee_velocity, melee_order_count, melee_emergency_drains);
	check(s->guest_respawn_publish.pending && !g->finished_loading && !retry_ready
		&& g->health == MAX_PLAYER_HEALTH && worn.id == armor.id && worn.count == armor.count
		&& worn.durability == armor.durability && !g->hurt_resist_time && !g->last_damage,
		"R02c: pending guest health, armor and damage bookkeeping stay unchanged");
	check(!melee_health && !melee_velocity && !melee_order_count && !melee_emergency_drains,
		"R02c: capacity-refused hit enqueues no private damage/snapshot reply and never blocks");
	strict_report("R02c after pending updates");
	clin_test_set_rpc_observer(NULL, NULL);
	seam_relieve(); /* room returns; the reservation stays as the product holds it */
	/* Host control while completion still waits; use the same real caller. */
	int host_health = s->player.health; s->player.hurt_resist_time = 0;
	if(kind == 0) {
		struct entity probe = *arrow; core_aim_arrow(&probe, &s->player);
		check(probe.tick_server(&probe, s), "R02c host: skeleton arrow sweep accepts the host impact");
	} else if(kind == 1) {
		struct entity* host_creeper = core_creeper(s, &s->player); clin_update_drain();
		server_world_begin_update(w);
		check(host_creeper->tick_server(host_creeper, s), "R02c host: real creeper tick detonates at the host");
	} else core_land(s, &s->player);
	clin_update_drain();
	check(s->player.health < host_health && s->guest_respawn_publish.pending && !retry_ready,
		"R02c host: damage still applies while guest completion remains pending");
	melee_health = melee_velocity = melee_order_count = 0;
	clin_test_set_rpc_observer(melee_enqueued, NULL);
	server_local_guest_respawn_poll(s);
	const int ordered[] = {CRPC_PLAYER_SET_HEALTH, CRPC_WINDOW_ITEMS,
		CRPC_PLAYER_HOTBAR_SLOT, CRPC_INVENTORY_SLOT, -1, -2};
	check(melee_order_count == 6 && !memcmp(melee_order, ordered, sizeof(ordered)),
		"R02c: drain queues health, inventory, correction, then READY in exact order");
	clin_update_drain();
	for(unsigned i = 0; i < 3; i++) { server_local_guest_respawn_poll(s); clin_update_drain(); }
	check(retry_ready == 1 && g->finished_loading && !s->guest_respawn_publish.pending,
		"R02c: exactly one matching READY finishes the pending completion");
	clin_test_set_rpc_observer(NULL, NULL);
	int before = g->health; inventory_get_slot(&g->inventory, slot, &armor);
	g->hurt_resist_time = g->last_damage = 0; g->vel_x = g->vel_z = 0;
	g->y = 4.0 + PLAYER_EYE_HEIGHT;
	if(kind == 0) core_aim_arrow(arrow, g);
	else if(kind == 1) { core_creeper(s, g); clin_update_drain(); }
	else core_land(s, g);
	s->paused = false; tick(s); s->paused = true;
	inventory_get_slot(&g->inventory, slot, &worn);
	printf("R02c %s after_READY health=%d->%d armor_wear=%u->%u\n", cause, before, g->health, armor.durability, worn.durability);
	check(g->health < before && worn.durability > armor.durability,
		"R02c control: the same production cause damages guest health and armor after READY");
	check(retry_ready == 1, "R02c: later damage does not duplicate READY");
	teardown(s);
}

/* JOIN-BOUND ORIG positive (re-pin 2026-11-25): the OLD pressure, which no
 * longer refuses. The respawn completion arrives under ordinary token
 * pressure (five free tokens, the six-message batch needs six) with live
 * hazards, as diag_jb_vehicle_seams proved: it is admitted whole and in order
 * into the FIFO at once (never split over the five tokens), the server never
 * waits, the client consumes exactly one READY, and READY precedes every
 * damage/velocity reply for the respawned body; the hazard then hurts the
 * admitted body (Beta: no extra invulnerability). Causes: 0 fire, 1 void,
 * 2 zombie, 3 skeleton arrow, 4 creeper, 5 fall. */
struct seam_log { int type, health, lg_result; uint64_t ticket; uint32_t epoch; unsigned owner; };
static struct seam_log seam_log_v[8192];
static unsigned seam_log_n;
static void seam_log_consumed(const struct client_rpc* c, void* user) {
	retry_consumed(c, user);
	if(seam_log_n >= sizeof seam_log_v / sizeof *seam_log_v) return;
	struct seam_log e = {.type = c->type, .health = -1, .lg_result = -1};
	if(c->type == CRPC_PLAYER_SET_HEALTH) e.health = c->payload.player_set_health.health;
	if(c->type == CRPC_LOCAL_PLAYER_VELOCITY) e.owner = c->payload.local_player_velocity.owner;
	if(c->type == CRPC_LOCAL_GUEST) {
		e.lg_result = c->payload.local_guest.result;
		e.ticket = c->payload.local_guest.ticket;
		e.epoch = c->payload.local_guest.respawn_epoch;
	}
	seam_log_v[seam_log_n++] = e;
}
/* The N1/R02c token pressure: eleven fillers, five tokens free, FIFO empty. */
static void orig_token_pressure(void) {
	seam_drain_all();
	struct client_rpc filler = {.type = CRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .generation = retry_generation,
			.ticket = retry_ticket ^ UINT64_C(1), .result = LOCAL_GUEST_ATTACHED}};
	for(unsigned i = 0; i < 11; i++)
		assert(clin_try_rpc_send_local(&filler, 1, retry_generation));
	assert(clin_rpc_headroom(5) && !clin_rpc_headroom(6));
}
static void orig_watch_begin(struct thread* watchdog) {
	__atomic_store_n(&melee_update_done, 0, __ATOMIC_RELEASE);
	assert(thread_create(watchdog, melee_watchdog, NULL, 64));
}
static void orig_watch_end(struct thread* watchdog) {
	__atomic_store_n(&melee_update_done, 1, __ATOMIC_RELEASE);
	thread_join(watchdog);
}
static void case_respawn_orig(int cause) {
	struct server_local* s = admitted_fixture();
	struct server_player* g = s->guest_actor;
	string_set_str(s->level_name, split_path);
	server_local_request_difficulty(DIFFICULTY_NORMAL);
	g->spawn_x = g->spawn_z = 0; g->spawn_y = 4; /* grounded superflat spawn */
	body_stand_at(&s->player, 10.5, 10.5);
	s->render_demo_mob = MONSTER_ZOMBIE; /* only suppress unrelated natural animals */
	for(unsigned i = 0; i < 120; i++) { s->paused = false; tick(s); s->paused = true; }
	assert(server_local_difficulty(s) == DIFFICULTY_NORMAL);
	bool accepted = false;
	(void)server_local_damage_actor_result(s, g, MAX_PLAYER_HEALTH * 2, 0, 0, &accepted);
	clin_update_drain(); assert(accepted && !g->health && g->has_death_pos);
	struct server_rpc respawn = {.type = SRPC_RESPAWN,
		.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
	assert(guest_send(s, &respawn) && s->guest_respawn_phase == GUEST_RESPAWN_LOADING);
	struct server_world* w = server_local_guest_respawn_target(s); assert(w);
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
	struct server_chunk* column = dict_server_chunks_get(w->chunks, S_CHUNK_ID(cx, cz));
	if(!column) assert(server_world_load_chunk(w, cx, cz, &column));
	column->sent = true; /* existing backend readiness seam */
	retry_ticket = s->guest_ticket; retry_generation = s->guest_generation;
	retry_epoch = s->guest_respawn_epoch; retry_ready = 0;
	int host_health = s->player.health;
	seam_log_n = 0; clin_test_set_consume_observer(seam_log_consumed, NULL);
	orig_token_pressure();
	melee_health = melee_velocity = melee_order_count = melee_emergency_drains = 0;
	clin_test_set_rpc_observer(melee_enqueued, NULL);
	struct thread watchdog;
	orig_watch_begin(&watchdog);
	struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
		.payload.local_guest = {.owner = 1, .ticket = retry_ticket,
			.generation = retry_generation, .action = LOCAL_GUEST_RESPAWN_READY,
			.respawn_epoch = retry_epoch}};
	assert(svin_rpc_send_from(guest_source(s), &ready));
	server_local_test_process_messages(s);
	orig_watch_end(&watchdog);
	clin_test_set_rpc_observer(NULL, NULL);
	check(!s->guest_respawn_publish.pending && g->finished_loading && !retry_ready
		&& !clin_rpc_batch_reserved() && !melee_emergency_drains,
		"respawn ORIG: completion admitted at once under token pressure, without a server wait");
	const int ordered[] = {CRPC_PLAYER_SET_HEALTH, CRPC_WINDOW_ITEMS,
		CRPC_PLAYER_HOTBAR_SLOT, CRPC_INVENTORY_SLOT, -1, -2};
	check(melee_order_count == 6 && !memcmp(melee_order, ordered, sizeof(ordered)),
		"respawn ORIG: admitted whole and in order: health, inventory, correction, then READY");
	uint32_t queued = 0;
	clin_rpc_pending_stats(&queued, NULL, NULL, NULL);
	check(queued >= 6,
		"respawn ORIG: the six-message completion waits whole in the FIFO (never split over the five free tokens)");
	/* Arm the cause on the admitted (still unconsumed) body. */
	const unsigned slot = INVENTORY_SLOT_ARMOR + ARMOR_TYPE_CHESTPLATE;
	struct item_data armor = {.id = ITEM_DIAMOND_CHESTPLATE, .count = 1};
	inventory_set_slot(&g->inventory, slot, armor);
	if(cause == 0) g->fire = 20;
	else if(cause == 1) g->y = VOID_KILL_Y - 1;
	else if(cause == 2) {
		int rx = (int)floor(g->x), rz = (int)floor(g->z);
		for(int x = rx - 3; x <= rx + 3; x++)
			for(int z = rz - 3; z <= rz + 3; z++) {
				put_block(s, x, 7, z, BLOCK_STONE, 0); seam_drain_all();
			}
		assert(server_local_spawn_monster_at((vec3){(float)g->x + 1.0F,
			(float)(g->y - PLAYER_EYE_HEIGHT), (float)g->z}, MONSTER_ZOMBIE, s));
	} else if(cause == 3) {
		for(int x = 4; x <= 7; x++) { put_block(s, x, 7, 0, BLOCK_STONE, 0); seam_drain_all(); }
		assert(server_local_spawn_monster_at((vec3){5.5F, 4.0F, 0.5F}, MONSTER_SKELETON, s));
	} else if(cause == 4) (void)core_creeper(s, g);
	unsigned max_updates = cause == 2
		? MOB_ATTACK_WINDUP_TICKS + 2 * MOB_ATTACK_COOLDOWN_TICKS + 2 : 40;
	struct entity* arrow = NULL;
	for(unsigned u = 0; u < max_updates; u++) {
		orig_token_pressure();
		orig_watch_begin(&watchdog);
		if(cause == 5 && u == 0) core_land(s, g); /* one landing */
		s->paused = false; server_local_test_update_once(s); s->paused = true;
		orig_watch_end(&watchdog);
		if(cause == 3 && !arrow) { arrow = core_arrow(s); if(arrow) core_aim_arrow(arrow, g); }
		if(g->health < MAX_PLAYER_HEALTH && u > 2) break;
	}
	seam_drain_all();
	int ready_at = -1, first_damage = -1, first_velocity = -1;
	unsigned readies = 0;
	for(unsigned i = 0; i < seam_log_n; i++) {
		const struct seam_log* d = &seam_log_v[i];
		if(d->type == CRPC_LOCAL_GUEST && d->lg_result == LOCAL_GUEST_GAMEPLAY_READY
		   && d->ticket == retry_ticket && d->epoch == retry_epoch) {
			readies++; if(ready_at < 0) ready_at = (int)i;
		}
		if(d->type == CRPC_PLAYER_SET_HEALTH && d->health >= 0 && d->health < MAX_PLAYER_HEALTH
		   && first_damage < 0) first_damage = (int)i;
		if(d->type == CRPC_LOCAL_PLAYER_VELOCITY && d->owner == 1 && first_velocity < 0)
			first_velocity = (int)i;
	}
	struct item_data worn; inventory_get_slot(&g->inventory, slot, &worn);
	printf("respawn ORIG cause=%d health=%d armor_wear=%u ready_at=%d first_damage=%d first_velocity=%d readies=%u emergency_drains=%u logged=%u\n",
		cause, g->health, worn.durability, ready_at, first_damage, first_velocity, readies,
		melee_emergency_drains, seam_log_n);
	check(readies == 1 && retry_ready == 1, "respawn ORIG: the client consumes exactly one READY for the epoch");
	check(ready_at >= 0 && (first_damage < 0 || first_damage > ready_at)
		&& (first_velocity < 0 || first_velocity > ready_at),
		"respawn ORIG: on the client, READY precedes every damage/velocity reply (no pre-READY damage)");
	check(!melee_emergency_drains, "respawn ORIG: token-pressure updates never wait on the client");
	check(s->player.health == host_health, "respawn ORIG: the host is untouched (the damage is the guest's)");
	check(g->health < MAX_PLAYER_HEALTH,
		"respawn ORIG: the same cause damages the admitted body afterwards (no extra invulnerability)");
	clin_test_set_consume_observer(consumed, NULL);
	teardown(s);
}

/* ---- GUEST-RESPAWN-STUCK (hands-on #1, 2026-11-25) ------------------------
 * A dead guest's Respawn must END: the guest is alive again and its view is
 * ready inside the server's respawn LOADING bound (600 updates). Real flows:
 * a power-3.0 explosion at the guest's feet (EntityCreeper's createExplosion
 * strength) through server_world_explode, the guest's REAL death screen
 * (screen_death_owner_update) for Respawn and Leave game, the real Join and
 * gameplay admission, and per update main.c's client terrain path for the
 * respawn: clin_frame_prepare_respawn + clin_frame_lod + clin_frame_build with
 * the real chunk mesher (main.c:11240-11250, 6740-6765), the guest readiness
 * block (main.c:10922-10950) and the READY flush (client_session_flush_local).
 * The respawn point is the guest's spawn 25 blocks from the host (hands-on:
 * world spawn ~25 blocks from the base), so the arrival ring is resident. */
static void rr_frame(struct input_player_frame* f, bool click) {
	memset(f, 0, sizeof(*f));
	f->connected = true; f->category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++) f->glyphs[b] = -1;
	f->pressed[IB_GUI_CLICK] = f->down[IB_GUI_CLICK] = click;
}
/* The guest's real death screen: grace with the button up, then one press on
 * row 0 (Respawn) or row 1 (Leave game). gui.death_hold_respawn_ms is 0 in
 * this rig (gstate zeroed), i.e. the single-click path. */
static void rr_death_press(int row) {
	struct client_session* c = &gstate.players[1];
	struct input_player_frame f;
	rr_frame(&f, false);
	for(int i = 0; i < 20; i++)
		(void)screen_death_owner_update(c, 1, &f, 0.05f, 0, 240, 640, 240);
	if(row == 1) {
		f.pressed[IB_GUI_DOWN] = true;
		(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
		rr_frame(&f, false);
		(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
	}
	rr_frame(&f, true);
	(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
	rr_frame(&f, false);
	(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
}
static void rr_update(struct server_local* s) {
	struct client_session* c = &gstate.players[1];
	pump_handshake(s);
	s->paused = false; tick(s); s->paused = true;
	struct input_player_frame f; rr_frame(&f, false);
	(void)screen_death_owner_update(c, 1, &f, 0.05f, 0, 240, 640, 240);
}
static void rr_kill_guest(struct server_local* s) {
	struct server_player* g = s->guest_actor;
	struct server_world* w = server_local_world_of(s, g); assert(w);
	for(unsigned n = 0; n < 8 && g->health > 0; n++) {
		g->hurt_resist_time = 0;
		server_world_explode(w, (vec3){(float)g->x,
			(float)(g->y - PLAYER_EYE_HEIGHT), (float)g->z}, 3.0F);
		rr_update(s);
	}
	check(g->health <= 0, "respawn ready: the explosion kills the guest");
}
/* One client frame of main.c's respawn terrain path (see the header). */
static bool rr_mesher_on;
static unsigned rr_frame_no;
static unsigned rr_mesh_round_trip = 4;
static int rr_churn_dx = 16; /* the next column: inside the 3x3 arrival core */
/* r2 (Astra finding 3): the readiness state at the moment a readiness call
 * first says READY, for the arrival core (CLIENT_RESPAWN_CORE_RADIUS). */
struct rr_core_state { int resident, dormant, far, far_no_mesh, unbuilt, owed_no_mesh; };
static struct rr_core_state rr_core_scan(struct world* w, double x, double z) {
	struct rr_core_state st = {0};
	w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(x));
	w_coord_t cz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(z));
	for(int dz = -CLIENT_RESPAWN_CORE_RADIUS; dz <= CLIENT_RESPAWN_CORE_RADIUS; dz++)
		for(int dx = -CLIENT_RESPAWN_CORE_RADIUS; dx <= CLIENT_RESPAWN_CORE_RADIUS; dx++) {
			struct world_section* sec = dict_wsection_get(w->sections,
				SECTION_TO_ID(cx + dx, cz + dz));
			if(!sec) continue;
			st.resident++;
			for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
				struct chunk* ch = sec->column[k];
				if(!ch) continue;
				if(ch->lod == 2) st.dormant++;
				if(ch->lod == 1) st.far++;
				if(ch->lod == 1 && !chunk_mesh_installed(ch)) st.far_no_mesh++;
				/* nothing drawn although something is owed */
				if(!chunk_mesh_installed(ch) && (ch->rebuild_displist || ch->mesh_in_flight
				   || ch->lod != 0))
					st.owed_no_mesh++;
			}
		}
	int missing = 0;
	world_near_ring_unbuilt(w, cx, cz, CLIENT_RESPAWN_CORE_RADIUS, true, &missing, &st.unbuilt);
	return st;
}
static bool rr_build_far_never; /* r3 (g) */
/* r4 (Astra r2 finding 1): a busy host world and a partial mesher return. */
static bool rr_busy_host;      /* re-dirty every chunk of live[0] before the build */
static bool rr_one_result;     /* receive exactly ONE mesher result per frame */
static unsigned rr_sends[2];   /* mesh jobs sent per live world (cumulative) */
static unsigned rr_last_sends[2], rr_last_n_live;
static size_t rr_last_first_remaining;
static int rr_respawn_live_seen = -1;
static uint32_t rr_meshed_base, rr_sent_base_total;
static unsigned rr_sent_total;
/* r2 (Astra r1 on 0e82d6dfd): service gaps and the outer far pre-pass jobs.
 * Counted only on frames where a guest respawn into the SECOND live world is
 * loading (fw.respawn_live_index == 1). */
#define RR_RESPAWN_PICKS_PER_YIELD 3 /* == WORLD_RESPAWN_PICKS_PER_YIELD (world.c) */
#define RR_NEIGHBOUR_WAIT_MAX 30   /* == CHUNK_NEIGHBOUR_WAIT_MAX (chunk.c) */
static bool rr_gap_on;
/* r2b: turns counted in dispatches */
static unsigned rr_guest_runs_since_host, rr_guest_runs_since_host_max;
static unsigned rr_guest_lost, rr_guest_lost_max, rr_guest_lost_frames;
/* the respawn's required chunks in the guest's world, by state, before the build */
struct rr_req { int in_flight, nwait, retry, ready; };
static struct rr_req rr_req_scan(struct world* w, w_coord_t cx, w_coord_t cz, int ring) {
	struct rr_req q = {0};
	for(int dz = -ring; dz <= ring; dz++) for(int dx = -ring; dx <= ring; dx++) {
		int r = abs(dx) > abs(dz) ? abs(dx) : abs(dz);
		struct world_section* sec = dict_wsection_get(w->sections, SECTION_TO_ID(cx + dx, cz + dz));
		if(!sec) continue;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(!ch || chunk_mesh_installed(ch) || ch->lod == 2) continue;
			if(!(ch->lod == 0 || r <= CLIENT_RESPAWN_CORE_RADIUS)) continue;
			if(ch->mesh_in_flight) q.in_flight++;
			else if(!ch->rebuild_displist) continue;
			else if(ch->mesh_retry_skip_checks > 0) q.retry++;
			else if(!ch->first_meshed && ch->neighbour_wait < RR_NEIGHBOUR_WAIT_MAX) q.nwait++;
			else q.ready++; /* conservative: a waiting chunk whose neighbours are all here is ready too */
		}
	}
	return q;
}
/* the frames of the current / longest guest gap */
struct rr_gapf { int free_entries; bool respawn_turn; bool host_sent; struct rr_req q; };
static struct rr_gapf rr_gap_cur[64], rr_gap_long[64];
static unsigned rr_gap_cur_n, rr_gap_long_n;
/* same world: band 0 (urgent) dispatches on the playing pane's turns */
static unsigned rr_sw_yield_frames, rr_sw_yield_urgent_sent, rr_sw_yield_missed;
/* r2c: on a pane turn band 0 dispatches EXACTLY one job, then the respawn focus */
static unsigned rr_sw_exact_one, rr_sw_not_one, rr_sw_focus_checked, rr_sw_focus_ok;
/* In this rig band 1/2 walk w->render, which is never built here, and the
 * respawn focus offers only the first meshes the readiness waits for, so an
 * urgent job the focus can never pick (a re-mesh, or a first mesh it does not
 * offer) can only come from band 0: band 0's dispatches are bounded from
 * below by "urgent dispatched" and from above by these band-0-only jobs. */
static void rr_sw_counts(struct world* w, unsigned* urgent_remesh_in_flight,
	unsigned* first_in_flight, unsigned* urgent_remesh_waiting) {
	*urgent_remesh_in_flight = *first_in_flight = *urgent_remesh_waiting = 0;
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(!ch) continue;
			bool inst = chunk_mesh_installed(ch);
			/* urgent work the respawn focus can never pick: a re-mesh, or a
			 * first mesh the readiness does not wait for (outside the ring,
			 * or a far tier outside the core) */
			int r = abs(WCOORD_CHUNK_OFFSET(ch->x) - w->build_focus_cx);
			int rz = abs(WCOORD_CHUNK_OFFSET(ch->z) - w->build_focus_cz);
			if(rz > r) r = rz;
			bool focus_can_pick = !inst && ch->lod != 2 && r <= w->build_focus_radius
				&& (ch->lod == 0 || r <= w->build_focus_strict_radius);
			if(ch->mesh_urgent && ch->mesh_in_flight && !focus_can_pick) (*urgent_remesh_in_flight)++;
			if(!inst && ch->mesh_in_flight) (*first_in_flight)++;
			if(inst && ch->mesh_urgent && !ch->mesh_in_flight && ch->rebuild_displist
			   && ch->lod == 0 && ch->first_meshed && !ch->mesh_retry_skip_checks)
				(*urgent_remesh_waiting)++;
		}
	}
}
static unsigned rr_count_urgent_in_flight(struct world* w) {
	unsigned n = 0;
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++)
			if(sec->column[k] && sec->column[k]->mesh_urgent && sec->column[k]->mesh_in_flight) n++;
	}
	return n;
}
static unsigned rr_count_urgent_waiting(struct world* w) {
	unsigned n = 0;
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(ch && ch->mesh_urgent && !ch->mesh_in_flight && ch->rebuild_displist
			   && ch->lod == 0 && ch->first_meshed && !ch->mesh_retry_skip_checks) n++;
		}
	}
	return n;
}
static unsigned rr_gap_host, rr_gap_host_max, rr_gap_guest, rr_gap_guest_max;
static unsigned rr_gap_frames, rr_gap_zero_lod0_frames, rr_gap_zero_lod0_guest_jobs;
static unsigned rr_outer_far_jobs, rr_outer_far_frames;
static unsigned rr_count_outer_far(struct world* w, w_coord_t cx, w_coord_t cz, int ring,
	bool in_flight) {
	unsigned n = 0;
	for(int dz = -ring; dz <= ring; dz++) for(int dx = -ring; dx <= ring; dx++) {
		int r = abs(dx) > abs(dz) ? abs(dx) : abs(dz);
		if(r <= CLIENT_RESPAWN_CORE_RADIUS) continue;
		struct world_section* sec = dict_wsection_get(w->sections, SECTION_TO_ID(cx + dx, cz + dz));
		if(!sec) continue;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(ch && ch->lod == 1 && !chunk_mesh_installed(ch) && ch->mesh_in_flight == in_flight)
				n++;
		}
	}
	return n;
}
static unsigned rr_in_flight(struct world* w) {
	unsigned n = 0;
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++)
			if(sec->column[k] && sec->column[k]->mesh_in_flight) n++;
	}
	return n;
}
/* The busy host: every resident chunk of player 0's world is re-dirtied each
 * frame (a STAND-IN for sustained host-side block/light work; labelled), so
 * the host's builder can always use every token and free mesher entry. */
static void rr_redirty_world(struct world* w) {
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(!ch || ch->lod == 2) continue;
			chunk_mark_dirty(ch);
			ch->rebuild_displist = true;
		}
	}
}
static bool rr_guest_ready_seen, rr_host_ready_seen;
static struct rr_core_state rr_guest_ready_core, rr_host_ready_core;
static unsigned rr_guest_ready_frame, rr_host_ready_frame;
static int rr_first_loading_ready = -1; /* readiness answer on the first LOADING frame */
static struct rr_core_state rr_first_loading_core;
static void rr_client_frame(struct server_local* s) {
	struct client_session* c = &gstate.players[1];
	struct client_session* h = &gstate.players[0];
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	/* main.c's frame order (r2, Astra finding 3): the respawn readiness
	 * (main.c ~10937-10969) and the READY flush (~11118) run BEFORE this
	 * frame's LOD pass (clin_frame_lod ~11454), build (~11508) and mesher
	 * receive (~11918). The r1 harness checked readiness last, after the
	 * hidden arrival camera had already promoted the core. */
	{
		unsigned target = c->local_respawn_world_slot;
		const struct client_world_context* ctx = c->local_respawn_loading
			&& target < CLIENT_CTX_SLOT_COUNT
			? client_ctx_registry_current(clin_world_contexts(), target) : NULL;
		if(ctx && ctx->server_generation == c->local_respawn_world_generation
		   && ctx->dimension == c->local_respawn_dimension
		   && clin_world_payload_ready(target)) {
			struct clin_view_world gwv;
			if(clin_world_slot_enter(target, &gwv)) {
				struct rr_core_state before = rr_core_scan(gwv.terrain,
					c->local_respawn_x, c->local_respawn_z);
				bool ready = client_session_local_respawn_readiness(c, gwv.terrain,
					true, false, false);
				if(rr_first_loading_ready < 0) {
					rr_first_loading_ready = ready;
					rr_first_loading_core = before;
				}
				if(ready && !rr_guest_ready_seen) {
					rr_guest_ready_seen = true;
					rr_guest_ready_core = before;
					rr_guest_ready_frame = rr_frame_no;
				}
				clin_world_view_leave(&gwv);
			}
		}
	}
	client_session_flush_local(c);
	{
		struct rr_core_state before = rr_core_scan(&gstate.world, h->host_respawn_x,
			h->host_respawn_z);
		if(client_session_host_respawn_readiness(h, &gstate.world, true, false, false)
		   && !rr_host_ready_seen) {
			rr_host_ready_seen = true;
			rr_host_ready_core = before;
			rr_host_ready_frame = rr_frame_no;
		}
		client_session_flush_host_respawn(h);
	}
	gstate.players[0].camera.x = (float)s->player.x;
	gstate.players[0].camera.y = (float)s->player.y;
	gstate.players[0].camera.z = (float)s->player.z;
	struct camera hidden, hhidden;
	struct camera* cams[2] = {client_session_local_render_camera(h),
		client_session_local_render_camera(c)};
	if(client_session_host_respawn_hidden_camera(h, &hhidden)) cams[0] = &hhidden;
	if(client_session_local_respawn_hidden_camera(c, &hidden)) cams[1] = &hidden;
	struct clin_frame_worlds fw;
	clin_frame_worlds_begin(&fw, 2);
	(void)clin_frame_prepare_respawn(&fw, c, &hidden);
	clin_frame_lod(&fw, cams, 2);
	w_coord_t centers[2][2];
	for(unsigned bi = 0; bi < fw.n_live; bi++) {
		unsigned cv = 0;
		for(unsigned v = 0; v < 2; v++)
			if(fw.view_terrain[v] == fw.live[bi]) { cv = v; break; }
		centers[bi][0] = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(gstate.players[cv].camera.x));
		centers[bi][1] = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(gstate.players[cv].camera.z));
	}
	int radius = world_server_view_radius() ? world_server_view_radius() : MAX_VIEW_DISTANCE;
	/* Mirrors main.c's TWO world_set_build_focus call sites (main_mesh_dispatch
	 * and the in-loop build), statement for statement: a loading local
	 * respawn focuses its world on the arrival core, else the original
	 * REL-MP-COREFIRST call (off here: no remote session). view_terrain(0) is
	 * main.c's static helper; its body is inlined below. */
	struct world* host_view;
	{ struct clin_world_payload pv;
	  host_view = clin_world_payload_of_view(0, &pv) && pv.terrain ? pv.terrain : &gstate.world; }
	for(unsigned bi = 0; bi < fw.n_live; bi++) {
		w_coord_t rcx = 0, rcz = 0;
		if(client_session_respawn_build_focus(fw.live[bi], host_view, &rcx, &rcz)) {
			world_set_respawn_build_focus(fw.live[bi], rcx, rcz,
				client_session_respawn_ring_radius(), CLIENT_RESPAWN_CORE_RADIUS);
			continue;
		}
		world_set_build_focus(fw.live[bi],
			bi == 0 && world_build_focus_wanted(gstate.remote_session, false),
			centers[bi][0], centers[bi][1], radius);
	}
	if(rr_build_far_never) {
		/* r3 (g): the band-2 far gate held CLOSED every frame (labelled:
		 * world_build_chunks is called with allow_far false instead of
		 * clin_frame_build's world_band2_allow_far answer). */
		for(unsigned bi = 0; bi < fw.n_live; bi++)
			(void)world_build_chunks(fw.live[bi], CHUNK_MESHER_QLENGTH, false);
	} else {
		if(rr_busy_host && fw.n_live == 2)
			rr_redirty_world(fw.live[0]);
		unsigned before[2] = {0, 0};
		for(unsigned bi = 0; bi < fw.n_live && bi < 2; bi++) before[bi] = rr_in_flight(fw.live[bi]);
		/* r2 gap/outer-far bookkeeping, measured BEFORE the build */
		bool gap_frame = false, guest_required = false, far_closed = false, lod0_zero = false;
		w_coord_t gcx = 0, gcz = 0;
		unsigned outer_far_before = 0;
		struct rr_req req = {0};
		bool respawn_turn = false;
		const int free_entries = CHUNK_MESHER_QLENGTH - chunk_mesher_pending();
		/* same world (one live world, the guest respawning into it) */
		bool sw_frame = false, sw_yield = false;
		unsigned sw_urgent_before = 0, sw_urgent_waiting = 0;
		unsigned sw_remesh0 = 0, sw_first0 = 0, sw_remesh_wait = 0;
		struct rr_req sw_req = {0};
		if(rr_gap_on && fw.n_live == 1 && fw.live[0]->build_focus
		   && fw.live[0]->build_focus_first_mesh) {
			sw_frame = true;
			sw_yield = !world_respawn_priority_turn(fw.live[0], false);
			sw_urgent_before = rr_count_urgent_in_flight(fw.live[0]);
			sw_urgent_waiting = rr_count_urgent_waiting(fw.live[0]);
			rr_sw_counts(fw.live[0], &sw_remesh0, &sw_first0, &sw_remesh_wait);
			sw_req = rr_req_scan(fw.live[0], fw.live[0]->build_focus_cx,
				fw.live[0]->build_focus_cz, client_session_respawn_ring_radius());
		}
		if(rr_gap_on && fw.n_live == 2 && fw.respawn_camera && fw.respawn_live_index == 1) {
			gap_frame = true;
			gcx = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(fw.respawn_camera->x));
			gcz = WCOORD_CHUNK_OFFSET((w_coord_t)floorf(fw.respawn_camera->z));
			int m = 0, u = 0, cm = 0, cu = 0, p1 = 0;
			world_near_ring_unbuilt(fw.live[1], gcx, gcz, client_session_respawn_ring_radius(),
				false, &m, &u);
			world_near_ring_unbuilt(fw.live[1], gcx, gcz, CLIENT_RESPAWN_CORE_RADIUS, true,
				&cm, &cu);
			guest_required = u + cu > 0;
			world_near_ring_status(fw.live[1], gcx, gcz, radius, NULL, &p1);
			far_closed = !world_band2_allow_far(p1, fw.live[1]->build_frame);
			lod0_zero = p1 == 0;
			outer_far_before = rr_count_outer_far(fw.live[1], gcx, gcz,
				client_session_respawn_ring_radius(), true);
			req = rr_req_scan(fw.live[1], gcx, gcz, client_session_respawn_ring_radius());
			respawn_turn = world_respawn_priority_turn(fw.live[1], true);
		}
		/* the REAL clin_frame_build, as main.c calls it */
		rr_last_first_remaining = clin_frame_build(&fw, CHUNK_MESHER_QLENGTH, centers,
			radius, NULL, NULL);
		rr_last_n_live = fw.n_live;
		if(fw.respawn_camera) rr_respawn_live_seen = (int)fw.respawn_live_index;
		for(unsigned bi = 0; bi < 2; bi++) {
			unsigned after = bi < fw.n_live ? rr_in_flight(fw.live[bi]) : before[bi];
			rr_last_sends[bi] = after - before[bi];
			rr_sends[bi] += rr_last_sends[bi];
			rr_sent_total += rr_last_sends[bi];
		}
		if(sw_frame && sw_yield && free_entries > 0 && sw_urgent_waiting > 0) {
			rr_sw_yield_frames++;
			if(rr_count_urgent_in_flight(fw.live[0]) > sw_urgent_before) rr_sw_yield_urgent_sent++;
			else rr_sw_yield_missed++;
		}
		if(sw_frame && sw_yield && free_entries > 0 && sw_remesh_wait > 0) {
			unsigned r1 = 0, f1 = 0, wq = 0;
			rr_sw_counts(fw.live[0], &r1, &f1, &wq);
			/* band 0 dispatched (urgent work went in flight) and at most one
			 * band-0-only job: the cap */
			if(rr_count_urgent_in_flight(fw.live[0]) > sw_urgent_before && r1 - sw_remesh0 <= 1)
				rr_sw_exact_one++;
			else rr_sw_not_one++;
			if(free_entries >= 2 && sw_req.ready > 0) {
				rr_sw_focus_checked++;
				if(f1 > sw_first0) rr_sw_focus_ok++;
			}
		}
		if(gap_frame) {
			unsigned outer_far_after = rr_count_outer_far(fw.live[1], gcx, gcz,
				client_session_respawn_ring_radius(), true);
			if(far_closed && guest_required && outer_far_after > outer_far_before) {
				/* the far gate is closed for world 1 and required work is
				 * unfinished: an outer (outside the core) never-meshed lod 1
				 * job sent this frame can only come from the respawn pre-pass */
				rr_outer_far_jobs += outer_far_after - outer_far_before;
				rr_outer_far_frames++;
			}
			if(guest_required && rr_busy_host) { /* both workloads pending */
				rr_gap_frames++;
				rr_gap_host = rr_last_sends[0] ? 0 : rr_gap_host + 1;
				rr_gap_guest = rr_last_sends[1] ? 0 : rr_gap_guest + 1;
				if(rr_gap_host > rr_gap_host_max) rr_gap_host_max = rr_gap_host;
				if(rr_gap_guest > rr_gap_guest_max) rr_gap_guest_max = rr_gap_guest;
				/* (a) guest-dispatch frames between two host jobs */
				if(rr_last_sends[0]) rr_guest_runs_since_host = 0;
				else if(rr_last_sends[1]) rr_guest_runs_since_host++;
				if(rr_guest_runs_since_host > rr_guest_runs_since_host_max)
					rr_guest_runs_since_host_max = rr_guest_runs_since_host;
				/* (b) the guest lost the first pick: it had dispatchable
				 * work (conservative), the host dispatched, it did not */
				if(req.ready > 0 && rr_last_sends[0] && !rr_last_sends[1]) {
					rr_guest_lost++; rr_guest_lost_frames++;
				} else if(rr_last_sends[1]) rr_guest_lost = 0;
				if(rr_guest_lost > rr_guest_lost_max) rr_guest_lost_max = rr_guest_lost;
				/* the composition of the longest guest gap */
				if(rr_last_sends[1]) rr_gap_cur_n = 0;
				else if(rr_gap_cur_n < 64) {
					rr_gap_cur[rr_gap_cur_n++] = (struct rr_gapf){free_entries, respawn_turn,
						rr_last_sends[0] > 0, req};
					if(rr_gap_cur_n > rr_gap_long_n) {
						rr_gap_long_n = rr_gap_cur_n;
						memcpy(rr_gap_long, rr_gap_cur, sizeof(rr_gap_cur[0]) * rr_gap_cur_n);
					}
				}
				if(lod0_zero) {
					rr_gap_zero_lod0_frames++;
					rr_gap_zero_lod0_guest_jobs += rr_last_sends[1];
				}
			}
		}
	}
	/* Deterministic mesher: results are received only every
	 * RR_MESH_ROUND_TRIP frames, and then ALL of them (the worker is waited
	 * for), so a mesh job always lands exactly that many frames after it was
	 * sent, whatever the PC's thread timing. Stand-in for the Wii mesher's
	 * multi-frame round trip. */
	if(rr_one_result) {
		/* Partial queue return: wait until the worker has BUILT every job
		 * sent so far (deterministic), then take exactly one result, so
		 * exactly one mesher entry comes back per frame. */
		++rr_frame_no;
		ptime_t start = time_get();
		while(chunk_mesher_meshed_count() - rr_meshed_base < rr_sent_total - rr_sent_base_total) {
			assert(time_diff_s(start, time_get()) < 20);
			thread_msleep(1);
		}
		if(chunk_mesher_pending() > 0)
			(void)chunk_mesher_receive_step(UINT32_MAX);
	} else if(++rr_frame_no % rr_mesh_round_trip == 0) {
		ptime_t start = time_get();
		while(chunk_mesher_pending() > 0) {
			chunk_mesher_receive();
			assert(time_diff_s(start, time_get()) < 20);
			thread_msleep(1);
		}
		chunk_mesher_receive();
	}
	/* RESPAWN-TIMING (Astra r1 #2): main.c's loop tail (~12590), AFTER the
	 * READY flush above, as in production */
	client_session_respawn_timing_frame();
}
/* Frames run while a respawn loads (r1), and always once set (r2 cases that
 * follow the core after arrival). */
static bool rr_frames_always;
/* Run updates until the guest lives again with its view ready; returns the
 * update count, or -1 (after the server's own bound has expired: the case
 * runs past 600 so a failure shows the server's LOADING_FAILED, not a cut).
 * churn > 0: every `churn` updates one block rr_churn_dx blocks east of the
 * arrival point (16: the next column, inside the 3x3 arrival core; 48: three
 * columns away, outside it)
 * flips stone/air. This is a STAND-IN for the live world's block and light
 * changes inside the arrival ring (a fresh crater relighting, fluids, grass,
 * the other player building); it changes nothing the respawn itself reads. */
static int rr_run_to_alive(struct server_local* s, int churn, const char* tag) {
	struct client_session* c = &gstate.players[1];
	struct server_player* g = s->guest_actor;
	for(int t = 0; t < 2 * (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS; t++) {
		/* main.c:11127 keeps the client's ring radius = the server's, per frame */
		world_set_server_view_radius(server_local_view_radius(s));
		if(churn > 0 && t % churn == 0 && s->guest_respawn_phase == GUEST_RESPAWN_LOADING)
			put_block(s, (int)floor(s->guest_respawn_x) + rr_churn_dx, 5,
				(int)floor(s->guest_respawn_z), (t / churn) % 2 ? BLOCK_STONE : BLOCK_AIR, 0);
		rr_update(s);
		if(c->local_respawn_loading || rr_frames_always) rr_client_frame(s);
		server_local_guest_respawn_poll(s); clin_update_drain();
		if(g->health > 0 && c->local_gameplay_ready && !c->local_respawn_loading
		   && c->local_player && c->local_player->health > 0) {
			printf("%s: guest alive and ready after %d updates (bound %d)\n", tag, t,
				(int)SERVER_TRANSFER_CLIENT_WAIT_TICKS);
			return t;
		}
		if(c->respawn_failure_serial) break; /* the server's LOADING_FAILED/RETRY */
	}
	printf("%s: guest NOT alive: server phase=%d ready=%d client loading=%d ack_pending=%d awaiting=%d failure=%d\n",
		tag, (int)s->guest_respawn_phase, (int)s->guest_respawn_ready,
		(int)c->local_respawn_loading, (int)c->local_respawn_ack_send_pending,
		(int)c->local_respawn_awaiting_commit, (int)c->respawn_failure);
	return -1;
}
static struct server_local* rr_fixture(void) {
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	struct server_player* g = s->guest_actor;
	g->has_bed_spawn = false; /* hands-on: P2 had no bed -> its spawn */
	g->spawn_x = g->spawn_z = 25; g->spawn_y = 4;
	return s;
}
static void rr_respawn_press(struct server_local* s, const char* label) {
	rr_death_press(0);
	/* RESPAWN-TIMING (Astra r1 #2): the press frame's own loop tail, as in
	 * main.c (the press happens in a frame's body, its tail follows) */
	client_session_respawn_timing_frame();
	check(gstate.players[1].death.commit_pending == DEATH_COMMIT_RESPAWN, label);
	(void)s;
}
/* mode 0: first death, no churn (control), round trip 4;
 * mode 1: first death, churn every 2 updates OUTSIDE the arrival core
 *         (3 columns away), round trip 4;
 * mode 2: first death, churn every 2 updates INSIDE the arrival core (the
 *         next column), mesher round trip 8 (slower than the churn);
 * mode 3: the hands-on sequence -- Respawn (LOADING), Leave game while
 *         LOADING, Join again (lands dead), Respawn -- with in-core churn
 *         every 2 updates, round trip 4. */
static void case_respawn_ready(unsigned mode) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	int churn = mode == 0 ? 0 : 2;
	rr_mesh_round_trip = mode == 2 ? 8 : 4;
	rr_churn_dx = mode == 1 ? 48 : 16;
	rr_kill_guest(s);
	if(mode == 3) {
		rr_respawn_press(s, "respawn ready: the first Respawn is sent");
		for(unsigned i = 0; i < 20; i++) rr_update(s);
		check(c->local_respawn_loading && s->guest_respawn_phase == GUEST_RESPAWN_LOADING,
			"respawn ready: the first Respawn is LOADING behind the death screen");
		rr_death_press(1);
		for(unsigned i = 0; i < 400 && s->guest_actor; i++) rr_update(s);
		check(!s->guest_actor, "respawn ready: Leave game during LOADING commits");
		for(unsigned i = 0; i < 40 && c->local_phase != CLIENT_GUEST_IDLE; i++) pump_handshake(s);
		assert(client_session_request_local_join(c));
		for(unsigned i = 0; i < 400 && !c->local_gameplay_ready; i++) {
			(void)client_session_request_local_gameplay(c);
			rr_update(s);
		}
		check(s->guest_actor && s->guest_actor->health <= 0 && c->local_gameplay_ready,
			"respawn ready: the rejoined guest lands dead");
		check(s->guest_respawn_phase == GUEST_RESPAWN_IDLE && !s->guest_respawn_anchor
			&& !s->guest_respawn_cap.pending && !s->guest_respawn_cap.reserved
			&& !s->guest_respawn_cap.cleanup_cancel && !s->guest_respawn_cap.cleanup_ticket
			&& !s->guest_respawn_cap.timed_out_id,
			"respawn ready: Leave during LOADING leaves no respawn state for the next life");
	}
	rr_respawn_press(s, "respawn ready: the death screen's Respawn is sent");
	static const char* const tags[4] = {"respawn ready control",
		"respawn ready churn outside core", "respawn ready churn inside core slow mesher",
		"respawn ready leave-rejoin churn inside core"};
	int t = rr_run_to_alive(s, churn, tags[mode]);
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"respawn ready: the guest is alive and ready inside the respawn LOADING bound");
	teardown(s);
}
/* ---- GUEST-RESPAWN-STUCK r2 (Astra r1 BLOCK on 5ea1be3cb) --------------- */
static struct world* rr_host_terrain(void) {
	struct clin_world_payload pv;
	return clin_world_payload_of_view(0, &pv) && pv.terrain ? pv.terrain : &gstate.world;
}
/* One ordinary (not respawning) frame's LOD pass: both players' render
 * cameras, as main.c does before any respawn is loading. The guest's camera
 * is put on its body (labelled: the rig has no camera_attach for player 1). */
static void rr_lod_ordinary(struct server_local* s) {
	struct client_session* c = &gstate.players[1];
	gstate.players[0].camera.x = (float)s->player.x;
	gstate.players[0].camera.y = (float)s->player.y;
	gstate.players[0].camera.z = (float)s->player.z;
	c->camera.x = (float)s->guest_actor->x;
	c->camera.y = (float)s->guest_actor->y;
	c->camera.z = (float)s->guest_actor->z;
	struct camera* cams[2] = {client_session_local_render_camera(&gstate.players[0]),
		client_session_local_render_camera(c)};
	struct clin_frame_worlds fw;
	clin_frame_worlds_begin(&fw, 2);
	clin_frame_lod(&fw, cams, 2);
}
/* (c) finding 3: a RESIDENT, DORMANT (lod 2) arrival core. Split render reach
 * 1 and the guest's spawn at x = z = 56 (chunk 3): every core chunk (2..4) is
 * at least 2 chunks from both cameras, inside the server's radius-4 ring.
 * main.c checks readiness BEFORE the frame's LOD pass, so on the first
 * LOADING frame the core is still dormant: that frame must NOT be ready, and
 * the READY that does come must find the core promoted and drawn. */
static void case_respawn_ready_dormant(void) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	s->guest_actor->spawn_x = s->guest_actor->spawn_z = 56;
	rr_mesh_round_trip = 4;
	world_set_split_render_reach(1);
	rr_kill_guest(s);
	rr_lod_ordinary(s);
	struct rr_core_state pre = rr_core_scan(rr_host_terrain(), 56.5, 56.5);
	printf("dormant: before the press core resident=%d dormant=%d far=%d\n",
		pre.resident, pre.dormant, pre.far);
	check(pre.resident == 9 && pre.dormant > 0,
		"respawn dormant: setup -- the arrival core is resident and dormant (lod 2)");
	rr_respawn_press(s, "respawn dormant: the death screen's Respawn is sent");
	int t = rr_run_to_alive(s, 0, "respawn ready dormant core");
	printf("dormant: first LOADING frame ready=%d (core dormant=%d unbuilt=%d); "
		"READY at frame %u with core dormant=%d far=%d owed_no_mesh=%d unbuilt=%d\n",
		rr_first_loading_ready, rr_first_loading_core.dormant,
		rr_first_loading_core.unbuilt, rr_guest_ready_frame,
		rr_guest_ready_core.dormant, rr_guest_ready_core.far,
		rr_guest_ready_core.owed_no_mesh, rr_guest_ready_core.unbuilt);
	check(rr_first_loading_ready == 0 && rr_first_loading_core.dormant > 0,
		"respawn dormant: the first LOADING frame (core still dormant, before the LOD pass) is NOT ready");
	check(rr_guest_ready_seen && rr_guest_ready_core.dormant == 0
		&& rr_guest_ready_core.far == 0 && rr_guest_ready_core.owed_no_mesh == 0,
		"respawn dormant: READY comes only once every core chunk is promoted and drawn");
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"respawn dormant: the guest is alive and ready inside the respawn LOADING bound");
	world_set_split_render_reach(0);
	(void)c;
	teardown(s);
}
/* (g) r3: lod 1 (skin tier) chunks in the arrival core. Spawn at x = z = 56
 * (chunk 3, core 2..4, 2..4 chunks from both cameras); the band-2 far gate
 * is held closed throughout (rr_build_far_never).
 * g1: lod.high_detail_radius 0 -- after an ordinary LOD pass every core chunk
 *     is lod 1, and with the hidden arrival camera on chunk 3 the core's EDGE
 *     columns stay lod 1 (the near+1 hysteresis band keeps their tier). The
 *     respawn must not be ready while those have no mesh, and must become
 *     ready inside the bound although the far gate never opens.
 * g2: the default near radius (2): ordinary frames first-mesh every lod 0
 *     core chunk while the far gate keeps the lod 1 (distance-4) core chunks
 *     unmeshed; the first LOADING frame (readiness before the LOD pass) sees
 *     never-meshed lod 1 core chunks and must not be ready. */
static void rr_ordinary_frame(struct server_local* s) {
	rr_lod_ordinary(s);
	struct clin_frame_worlds fw;
	clin_frame_worlds_begin(&fw, 2);
	for(unsigned bi = 0; bi < fw.n_live; bi++) {
		world_set_build_focus(fw.live[bi], false, 0, 0, 0);
		(void)world_build_chunks(fw.live[bi], CHUNK_MESHER_QLENGTH, false);
	}
	ptime_t start = time_get();
	while(chunk_mesher_pending() > 0) {
		chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20);
		thread_msleep(1);
	}
	chunk_mesher_receive();
}
static void case_respawn_ready_far_core(bool near_zero) {
	const int near_saved = world_lod_near_radius();
	struct server_local* s = rr_fixture();
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	s->guest_actor->spawn_x = s->guest_actor->spawn_z = 56;
	rr_mesh_round_trip = 4;
	rr_build_far_never = true;
	if(near_zero) world_lod_set_near_radius(0);
	rr_kill_guest(s);
	struct rr_core_state pre;
	if(near_zero) {
		rr_lod_ordinary(s);
		pre = rr_core_scan(rr_host_terrain(), 56.5, 56.5);
	} else {
		int f = 0;
		for(; f < 400; f++) {
			world_set_server_view_radius(server_local_view_radius(s));
			rr_ordinary_frame(s);
			pre = rr_core_scan(rr_host_terrain(), 56.5, 56.5);
			if(pre.resident == 9 && pre.far_no_mesh > 0
			   && pre.owed_no_mesh == pre.far_no_mesh)
				break;
		}
		printf("far core g2: %d ordinary frames before the press\n", f);
	}
	const char* g = near_zero ? "g1" : "g2";
	printf("far core %s: near radius %d; before the press core resident=%d far=%d "
		"far_no_mesh=%d dormant=%d owed_no_mesh=%d\n", g, world_lod_near_radius(),
		pre.resident, pre.far, pre.far_no_mesh, pre.dormant, pre.owed_no_mesh);
	check(pre.resident == 9 && pre.dormant == 0 && pre.far_no_mesh > 0
		&& (near_zero || pre.owed_no_mesh == pre.far_no_mesh),
		near_zero ? "far core g1: setup -- the resident core is lod 1 with no mesh"
		: "far core g2: setup -- every lod 0 core chunk is drawn, lod 1 core chunks have no mesh");
	rr_respawn_press(s, "far core: the death screen's Respawn is sent");
	int t = rr_run_to_alive(s, 0, near_zero ? "respawn ready far core g1 (near radius 0)"
		: "respawn ready far core g2 (lod 1 before the LOD pass)");
	printf("far core %s: first LOADING frame ready=%d (core far=%d far_no_mesh=%d unbuilt=%d); "
		"READY at frame %u with core far=%d far_no_mesh=%d owed_no_mesh=%d unbuilt=%d\n",
		g, rr_first_loading_ready, rr_first_loading_core.far,
		rr_first_loading_core.far_no_mesh, rr_first_loading_core.unbuilt,
		rr_guest_ready_frame, rr_guest_ready_core.far, rr_guest_ready_core.far_no_mesh,
		rr_guest_ready_core.owed_no_mesh, rr_guest_ready_core.unbuilt);
	check(rr_first_loading_ready == 0 && rr_first_loading_core.far_no_mesh > 0,
		"far core: the first LOADING frame sees never-meshed lod 1 core chunks and is NOT ready");
	check(rr_guest_ready_seen && rr_guest_ready_core.owed_no_mesh == 0
		&& rr_guest_ready_core.dormant == 0,
		"far core: READY comes only once every core chunk (lod 1 included) has a mesh");
	if(near_zero)
		check(rr_guest_ready_core.far > 0,
			"far core g1: the core's edge columns are still lod 1 at READY (near radius 0)");
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"far core: the guest is alive and ready inside the bound with the far gate closed");
	rr_build_far_never = false;
	world_lod_set_near_radius(near_saved);
	check(world_lod_near_radius() == near_saved, "far core: the near radius is restored");
	teardown(s);
}
/* (x) r4, Astra r2 finding 1: TWO live payload worlds. The host is moved to
 * the Nether by a real transfer, so player 0's world (live[0]) is the Nether
 * and the guest, still in the Overworld, respawns into live[1]. The host's
 * world is kept busy every frame (rr_busy_host: every resident chunk
 * re-dirtied), and the build runs through the REAL clin_frame_build with the
 * respawn focus set as main.c sets it.
 * A (kind 0): near radius 0, spawn at x = z = 56 (core chunks 2..4): once the
 *   lod 0 centre is meshed the core's edge columns are lod 1 and unmeshed, so
 *   pending[1] (lod 0 only) is 0 and clin_frame_build reserves nothing.
 * B (kind 1): default near radius, exactly ONE mesher result received per
 *   frame (rr_one_result), pending[1] > 0: a paper reserve of tokens/2 but
 *   one free mesher entry, which the first builder takes.
 * Both: the guest must be alive and ready inside the 600-update bound, and
 * the host's world must keep getting builds in the same run. A no-respawn
 * frame's token flow is printed (NORESPAWN line) for comparison between
 * products. */
static void rr_drop_all_meshes(struct world* w);
static void case_respawn_cross_world(unsigned kind) {
	/* kind 0 = A (near radius 0, round trip 4), 1 = B (one result per frame),
	 * 2 = A with one result per frame (zero lod 0 pending in world 1, scarce
	 * entries), 3 = outer far work: default near radius, round trip 4, every
	 * mesh of the guest's world dropped at the death, so the respawn ring has
	 * required lod 0 work AND never-meshed lod 1 chunks outside the core. */
	const int near_saved = world_lod_near_radius();
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	if(kind == 0 || kind == 2) s->guest_actor->spawn_x = s->guest_actor->spawn_z = 56;
	uint32_t id = 0;
	check(server_transfer_request(s, &s->player, WORLD_DIM_NETHER, &id) == SERVER_TRANSFER_OK,
		"cross world: setup -- the host's transfer to the Nether opens");
	check(drive_transfer(s, id) == SERVER_TRANSFER_COMMITTED,
		"cross world: setup -- the host's transfer commits");
	for(unsigned i = 0; i < 200; i++) { client_acks_marker(s); rr_update(s); }
	check(server_local_world_of(s, &s->player) != server_local_world_of(s, s->guest_actor)
		&& s->player.dimension == WORLD_DIM_NETHER && s->guest_actor->dimension == WORLD_DIM_OVERWORLD,
		"cross world: setup -- host in the Nether, guest in the Overworld");
	if(kind == 0 || kind == 2) world_lod_set_near_radius(0);
	rr_mesh_round_trip = 4;
	/* settle: let both worlds stream and mesh without the busy host */
	for(unsigned i = 0; i < 60; i++) {
		world_set_server_view_radius(server_local_view_radius(s));
		rr_update(s); rr_client_frame(s); clin_update_drain();
	}
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	rr_busy_host = true;
	rr_one_result = kind == 1 || kind == 2;
	rr_meshed_base = chunk_mesher_meshed_count();
	rr_sent_base_total = rr_sent_total;
	const unsigned nr0 = rr_sends[0], nr1 = rr_sends[1];
	for(unsigned i = 0; i < 20; i++) {
		world_set_server_view_radius(server_local_view_radius(s));
		rr_update(s); rr_client_frame(s); clin_update_drain();
	}
	printf("NORESPAWN frame (busy host, %s): n_live=%u first_remaining=%zu sends live0=%u live1=%u respawn_live=%d\n",
		rr_one_result ? "one result per frame" : "round trip 4", rr_last_n_live,
		rr_last_first_remaining, rr_last_sends[0], rr_last_sends[1], rr_respawn_live_seen);
	printf("NORESPAWN 20 frames (busy host): sends live0=%u live1=%u\n", rr_sends[0] - nr0,
		rr_sends[1] - nr1);
	check(rr_last_n_live == 2, "cross world: setup -- two live payload worlds");
	rr_kill_guest(s);
	if(kind == 3) {
		struct clin_world_payload gp;
		check(clin_world_payload_of_view(1, &gp) && gp.terrain,
			"cross world: setup -- the guest's view world");
		rr_drop_all_meshes(gp.terrain);
	}
	rr_respawn_press(s, "cross world: the death screen's Respawn is sent");
	unsigned host_before = rr_sends[0], guest_before = rr_sends[1];
	rr_gap_on = true;
	rr_frames_always = true;
	static const char* const ktag[4] = {"respawn cross world A (near radius 0, lod 1 edges)",
		"respawn cross world B (one entry per frame)",
		"respawn cross world A1 (near radius 0, one entry per frame)",
		"respawn cross world F (outer far work, far gate closed)"};
	static const char* const kname[4] = {"A", "B", "A1", "F"};
	int t = rr_run_to_alive(s, 0, ktag[kind]);
	rr_gap_on = false;
	unsigned host_during = rr_sends[0] - host_before, guest_during = rr_sends[1] - guest_before;
	printf("cross world %s: respawn_live=%d alive at %d; during the respawn host world sent %u "
		"jobs, guest world %u; first LOADING frame core far=%d far_no_mesh=%d unbuilt=%d; "
		"READY seen=%d at frame %u (core owed_no_mesh=%d)\n", kname[kind],
		rr_respawn_live_seen, t, host_during, guest_during, rr_first_loading_core.far,
		rr_first_loading_core.far_no_mesh, rr_first_loading_core.unbuilt,
		(int)rr_guest_ready_seen, rr_guest_ready_frame, rr_guest_ready_core.owed_no_mesh);
	printf("cross world %s: GAPS over %u frames with both workloads pending: longest host gap %u "
		"frames, longest guest gap %u; frames with zero lod 0 pending in world 1 %u (guest jobs "
		"in them %u); outer never-meshed lod 1 jobs sent with world 1's far gate closed and "
		"required work unfinished: %u (on %u frames)\n", kname[kind], rr_gap_frames,
		rr_gap_host_max, rr_gap_guest_max, rr_gap_zero_lod0_frames, rr_gap_zero_lod0_guest_jobs,
		rr_outer_far_jobs, rr_outer_far_frames);
	check(rr_respawn_live_seen == 1, "cross world: the guest's respawn target is the SECOND live world");
	check(rr_gap_frames > 0, "cross world: both workloads were pending during the respawn");
	printf("cross world %s: TURNS longest run of guest-dispatch frames between two host jobs %u "
		"(bound %d); guest lost the first pick with dispatchable work on %u frames, longest "
		"run %u\n", kname[kind], rr_guest_runs_since_host_max, RR_RESPAWN_PICKS_PER_YIELD + 1,
		rr_guest_lost_frames, rr_guest_lost_max);
	printf("cross world %s: LONGEST GUEST GAP %u frames (free entries / respawn turn / host sent / "
		"required in flight, neighbour-wait, retry, ready):", kname[kind], rr_gap_long_n);
	for(unsigned i = 0; i < rr_gap_long_n; i++)
		printf(" [%d %d %d %d,%d,%d,%d]", rr_gap_long[i].free_entries,
			(int)rr_gap_long[i].respawn_turn, (int)rr_gap_long[i].host_sent,
			rr_gap_long[i].q.in_flight, rr_gap_long[i].q.nwait, rr_gap_long[i].q.retry,
			rr_gap_long[i].q.ready);
	printf("\n");
	check(rr_guest_runs_since_host_max <= RR_RESPAWN_PICKS_PER_YIELD + 1,
		"cross world: between two host jobs the guest dispatched on at most WORLD_RESPAWN_PICKS_PER_YIELD + 1 frames");
	check(rr_guest_lost_max <= 1,
		"cross world: the guest never loses the first pick on two consecutive frames with dispatchable work");
	check(rr_outer_far_jobs == 0,
		"cross world: no outer never-meshed lod 1 job while the far gate is closed and required work is unfinished");
	if(kind == 2)
		check(rr_gap_zero_lod0_frames > 0 && rr_gap_zero_lod0_guest_jobs > 0,
			"cross world: the respawn progresses on frames with zero lod 0 pending in its world (no reserve)");

	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"cross world: the guest is alive and ready inside the respawn LOADING bound under a busy host");
	check(rr_guest_ready_seen && rr_guest_ready_core.owed_no_mesh == 0,
		"cross world: READY found the arrival core drawn");
	/* the host keeps getting service: builds in the same run, after the respawn too */
	unsigned host_mark = rr_sends[0];
	for(unsigned i = 0; i < 40; i++) {
		world_set_server_view_radius(server_local_view_radius(s));
		rr_update(s); rr_client_frame(s); clin_update_drain();
	}
	printf("cross world %s: host world sent %u jobs in the 40 frames after\n", kname[kind],
		rr_sends[0] - host_mark);
	check(rr_sends[0] > host_mark,
		"cross world: the busy host's world keeps getting builds after the respawn");
	rr_gap_frames = rr_gap_host = rr_gap_host_max = rr_gap_guest = rr_gap_guest_max = 0;
	rr_guest_runs_since_host = rr_guest_runs_since_host_max = 0;
	rr_guest_lost = rr_guest_lost_max = rr_guest_lost_frames = 0;
	rr_gap_cur_n = rr_gap_long_n = 0;
	rr_busy_host = rr_one_result = rr_frames_always = false;
	world_lod_set_near_radius(near_saved);
	(void)c;
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	if(s->guest_actor) guest_release(s);
	server_local_worlds_discard_secondary(s);
	teardown(s);
}
/* (d) finding 4: block churn inside the arrival core keeps going after the
 * guest is alive (mesher slower than the churn, so a provisional first mesh
 * can be installed), then stops: every core chunk must end with its CURRENT
 * mesh (installed generation == dirty generation, nothing owed). */
static void case_respawn_ready_converge(void) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	rr_mesh_round_trip = 8;
	rr_churn_dx = 16;
	rr_kill_guest(s);
	rr_respawn_press(s, "respawn converge: the death screen's Respawn is sent");
	int t = rr_run_to_alive(s, 2, "respawn ready converge (churn inside core, slow mesher)");
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"respawn converge: the guest is alive and ready inside the respawn LOADING bound");
	struct server_player* g = s->guest_actor;
	const double ax = floor(g->x), az = floor(g->z);
	rr_frames_always = true;
	for(int u = 0; u < 60; u++) { /* the churn goes on after arrival */
		world_set_server_view_radius(server_local_view_radius(s));
		if(u % 2 == 0)
			put_block(s, (int)ax + rr_churn_dx, 5, (int)az,
				block_at(s, (int)ax + rr_churn_dx, 5, (int)az) == BLOCK_AIR
				? BLOCK_STONE : BLOCK_AIR, 0);
		rr_update(s); rr_client_frame(s); clin_update_drain();
	}
	int settled_at = -1;
	struct world* w = rr_host_terrain();
	for(int u = 0; u < 400 && settled_at < 0; u++) { /* then it stops */
		world_set_server_view_radius(server_local_view_radius(s));
		rr_update(s); rr_client_frame(s); clin_update_drain();
		bool settled = true;
		w_coord_t cx = WCOORD_CHUNK_OFFSET((w_coord_t)ax), cz = WCOORD_CHUNK_OFFSET((w_coord_t)az);
		for(int dz = -1; dz <= 1 && settled; dz++)
			for(int dx = -1; dx <= 1 && settled; dx++) {
				struct world_section* sec = dict_wsection_get(w->sections,
					SECTION_TO_ID(cx + dx, cz + dz));
				if(!sec) { settled = false; break; }
				for(size_t k = 0; k < COLUMN_HEIGHT && settled; k++) {
					struct chunk* ch = sec->column[k];
					if(!ch) continue;
					if(ch->lod != 0 || !chunk_mesh_installed(ch) || ch->rebuild_displist
					   || ch->mesh_in_flight
					   || ch->mesh_installed_generation != ch->dirty_generation)
						settled = false;
				}
			}
		if(settled) settled_at = u;
	}
	printf("respawn converge: core settled %d updates after the churn stopped\n", settled_at);
	check(settled_at >= 0,
		"respawn converge: after the churn stops every core chunk draws its current mesh (installed generation == dirty generation)");
	rr_frames_always = false;
	(void)c;
	teardown(s);
}
/* (e) finding 8 / lead: the HOST (player 1) respawn in split goes through the
 * same readiness (client_session_host_respawn_readiness): a real host death,
 * the real SRPC_RESPAWN press, block churn every 2 updates three columns
 * from the host's arrival point (outside its core). */
static void case_host_respawn_ready(void) {
	struct server_local* s = rr_fixture();
	struct client_session* h = &gstate.players[0];
	rr_mesh_round_trip = 4;
	check(server_local_set_player_health(s, 0) && s->player.health <= 0,
		"host respawn ready: the host dies");
	for(int i = 0; i < 3; i++) rr_update(s);
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	host_send(s, &respawn);
	rr_frames_always = true;
	int alive_at = -1;
	for(int t = 0; t < 2 * (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS; t++) {
		world_set_server_view_radius(server_local_view_radius(s));
		if(t % 2 == 0 && s->host_respawn_phase == HOST_RESPAWN_PHASE_LOADING)
			put_block(s, (int)floor(s->host_respawn_x) + 48, 5,
				(int)floor(s->host_respawn_z),
				block_at(s, (int)floor(s->host_respawn_x) + 48, 5,
					(int)floor(s->host_respawn_z)) == BLOCK_AIR ? BLOCK_STONE : BLOCK_AIR, 0);
		rr_update(s);
		rr_client_frame(s);
		server_local_host_respawn_poll(s); clin_update_drain();
		if(s->player.health > 0 && !h->host_respawn_loading && h->local_player
		   && h->local_player->health > 0) { alive_at = t; break; }
		if(h->respawn_failure_serial) break;
	}
	printf("host respawn ready: alive at update %d; READY at frame %u with core "
		"dormant=%d far=%d owed_no_mesh=%d unbuilt=%d; server phase=%d\n", alive_at,
		rr_host_ready_frame, rr_host_ready_core.dormant, rr_host_ready_core.far,
		rr_host_ready_core.owed_no_mesh, rr_host_ready_core.unbuilt,
		(int)s->host_respawn_phase);
	check(alive_at >= 0 && alive_at < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"host respawn ready: the host is alive inside the LOADING bound under churn outside its core");
	check(rr_host_ready_seen && rr_host_ready_core.owed_no_mesh == 0
		&& rr_host_ready_core.dormant == 0,
		"host respawn ready: the host's READY found its arrival core drawn");
	rr_frames_always = false;
	teardown(s);
}
/* (f) finding 7: the guest's respawn slot changes under a loading respawn
 * (a new server generation, another dimension, or retiring): the respawn
 * build focus must not pick that world any more. State injection, labelled:
 * the slot's context fields are changed in place and restored. */
static void case_respawn_focus_slot(void) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	rr_kill_guest(s);
	rr_respawn_press(s, "respawn focus slot: the death screen's Respawn is sent");
	for(int i = 0; i < 200 && !(c->local_respawn_loading
		&& clin_world_payload_ready(c->local_respawn_world_slot)); i++)
		rr_update(s);
	unsigned slot = c->local_respawn_world_slot;
	struct clin_world_payload p;
	bool have = c->local_respawn_loading && slot < CLIENT_CTX_SLOT_COUNT
		&& clin_world_payload_of_slot(slot, &p) && p.terrain;
	check(have, "respawn focus slot: setup -- the respawn is LOADING into a ready slot");
	if(!have) { teardown(s); return; }
	struct client_world_context* ctx
		= client_ctx_registry_current(clin_world_contexts(), slot);
	assert(ctx);
	struct world* host_view = rr_host_terrain();
	w_coord_t cx = 0, cz = 0;
	check(client_session_respawn_build_focus(p.terrain, host_view, &cx, &cz)
		&& cx == WCOORD_CHUNK_OFFSET((w_coord_t)floor(c->local_respawn_x))
		&& cz == WCOORD_CHUNK_OFFSET((w_coord_t)floor(c->local_respawn_z)),
		"respawn focus slot: the loading respawn focuses its own world on its chunk");
	const uint32_t gen = ctx->server_generation;
	ctx->server_generation = gen + 1;
	check(!client_session_respawn_build_focus(p.terrain, host_view, &cx, &cz),
		"respawn focus slot: the slot now holds another server generation -> no respawn focus");
	ctx->server_generation = gen;
	const int dim = ctx->dimension;
	ctx->dimension = dim == WORLD_DIM_OVERWORLD ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
	check(!client_session_respawn_build_focus(p.terrain, host_view, &cx, &cz),
		"respawn focus slot: the slot changed dimension -> no respawn focus");
	ctx->dimension = dim;
	const bool retiring = ctx->retiring;
	ctx->retiring = true;
	check(!client_session_respawn_build_focus(p.terrain, host_view, &cx, &cz),
		"respawn focus slot: the slot is retiring -> no respawn focus");
	ctx->retiring = retiring;
	check(client_session_respawn_build_focus(p.terrain, host_view, &cx, &cz),
		"respawn focus slot: restored, the focus is back");
	int t = rr_run_to_alive(s, 0, "respawn focus slot (after the injection)");
	check(t >= 0, "respawn focus slot: the respawn still completes");
	teardown(s);
}
/* Unregistered review mode: one cell of the respawn grid,
 * CW_RR_GRID="round_trip,churn,dx" (round trip in frames, churn every N
 * updates (0 = none), churn column offset in blocks: 16 inside the core, 48
 * outside). Prints the updates until alive and ready. */
static void case_respawn_grid(void) {
	const char* e = getenv("CW_RR_GRID");
	unsigned rt = 4; int churn = 0, dx = 16;
	if(e) (void)sscanf(e, "%u,%d,%d", &rt, &churn, &dx);
	struct server_local* s = rr_fixture();
	rr_mesh_round_trip = rt ? rt : 1;
	rr_churn_dx = dx;
	rr_kill_guest(s);
	rr_respawn_press(s, "respawn grid: the death screen's Respawn is sent");
	char tag[64];
	snprintf(tag, sizeof(tag), "GRID dx=%d rt=%u churn=%d", dx, rt, churn);
	int t = rr_run_to_alive(s, churn, tag);
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"respawn grid: the guest is alive and ready inside the respawn LOADING bound");
	teardown(s);
}
/* world_near_ring_unbuilt: missing columns count as missing; a near chunk
 * with a build owed and no mesh ever installed counts; once a mesh was
 * installed it no longer counts, even when re-dirtied or in flight. */
static void case_ring_unbuilt(void) {
	struct world w;
	world_create(&w);
	struct world_section* sec = dict_wsection_safe_get(w.sections, SECTION_TO_ID(0, 0));
	memset(sec, 0, sizeof(*sec));
	struct chunk* c = chunk_alloc(); assert(c);
	chunk_init(c, &w, 0, 0, 0);
	sec->column[0] = c;
	chunk_ref(c); /* the section's reference (world.c takes one per resident shell) */
	c->lod = 0; c->rebuild_displist = true; c->mesh_in_flight = false;
	int missing = -1, unbuilt = -1, pending = -1, rmissing = -1, runbuilt = -1;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(missing == 8 && unbuilt == 1,
		"ring unbuilt: 8 absent columns are missing; a dirty never-meshed chunk counts");
	check(rmissing == 8 && runbuilt == 1,
		"ring unbuilt (ring rule): a dirty never-meshed lod 0 chunk counts too");
	c->rebuild_displist = false; c->mesh_in_flight = true;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 1 && runbuilt == 1, "ring unbuilt: a first mesh in flight still counts (both rules)");
	c->mesh_in_flight = false;
	chunk_mesh_note_installed(c, 1);
	c->rebuild_displist = true;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	world_near_ring_status(&w, 0, 0, 1, NULL, &pending);
	check(unbuilt == 0 && pending == 1,
		"ring unbuilt: a re-dirtied chunk with an installed mesh no longer counts (status still does)");
	check(runbuilt == 0, "ring unbuilt (ring rule): a re-mesh is not waited for");
	c->rebuild_displist = false; c->mesh_in_flight = true;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 0 && runbuilt == 0, "ring unbuilt: a re-mesh in flight does not count (both rules)");
	c->mesh_in_flight = false;
	/* r3: every drawn tier counts (lod 0 and lod 1), and lod 2 counts. */
	c->lod = 1; c->rebuild_displist = true;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 0 && runbuilt == 0, "ring unbuilt: a far (lod 1) chunk WITH a mesh installed does not count, even with a build owed (both rules)");
	chunk_mesh_release(c); /* its lists go: nothing installed any more */
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 1, "ring unbuilt (core rule): a far (lod 1) chunk with a build owed and no mesh installed counts");
	check(runbuilt == 0, "ring unbuilt (ring rule): a far (lod 1) chunk is not waited for, as before");
	c->lod = 2; c->rebuild_displist = false;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 1, "ring unbuilt (core rule): a dormant (lod 2) chunk counts");
	check(runbuilt == 0, "ring unbuilt (ring rule): a dormant (lod 2) chunk is not waited for, as before");
	c->lod = 0; c->rebuild_displist = true;
	world_near_ring_unbuilt(&w, 0, 0, 1, true, &missing, &unbuilt);
	world_near_ring_unbuilt(&w, 0, 0, 1, false, &rmissing, &runbuilt);
	check(unbuilt == 1 && runbuilt == 1, "ring unbuilt: a chunk whose mesh was released counts again until rebuilt (both rules)");
	c->rebuild_displist = false;
	sec->column[0] = NULL;
	chunk_unref(c);
	world_unload_all(&w);
}

/* ---- GUEST-RESPAWN-FULLWAIT (maintainer 2026-11-26: "Full wait") --------
 * The readiness waits for the whole server-view ring again: every column
 * resident and every lod 0 chunk meshed at least once; the 3x3 arrival core
 * strictly. A real (unthreaded) client world, built by hand, through the
 * production readiness (client_session_local_respawn_readiness). */
static struct chunk* roc_chunk(struct world* w, int cx, int y, int cz) {
	struct world_section* sec = dict_wsection_get(w->sections, SECTION_TO_ID(cx, cz));
	assert(sec);
	struct chunk* ch = chunk_alloc(); assert(ch);
	chunk_init(ch, w, cx * CHUNK_SIZE, y, cz * CHUNK_SIZE);
	sec->column[y / CHUNK_SIZE] = ch;
	chunk_ref(ch); /* the section's reference */
	for(int x = 0; x < CHUNK_SIZE; x++) for(int yy = 0; yy < CHUNK_SIZE; yy++)
		for(int z = 0; z < CHUNK_SIZE; z++)
			chunk_set_block_raw(ch, x, yy, z, (struct block_data){.type = BLOCK_AIR});
	ch->rebuild_displist = ch->mesh_in_flight = false;
	ch->lod = 0;
	return ch;
}
static void case_respawn_ring_outside_core(void) {
	const int saved = world_server_view_radius();
	struct client_session z = {.local_bound = true, .local_ticket = 11,
		.local_generation = 10, .local_phase = CLIENT_GUEST_ATTACHED,
		.local_respawn_loading = true, .local_respawn_epoch = 4,
		.local_respawn_x = .5, .local_respawn_y = (double)((float)64 + PLAYER_EYE_HEIGHT),
		.local_respawn_z = .5};
	struct world w;
	world_create(&w);
	world_set_server_view_radius(2); /* ring 5x5; the core is the inner 3x3 */
	for(int x = -2; x <= 2; x++) for(int zc = -2; zc <= 2; zc++) {
		if(x == 2 && zc == 2) continue; /* a ring column outside the core */
		memset(dict_wsection_safe_get(w.sections, SECTION_TO_ID(x, zc)), 0,
			sizeof(struct world_section));
	}
	(void)roc_chunk(&w, 0, 64, 0); /* the body's chunk, air, nothing owed */
	(void)roc_chunk(&w, 0, 48, 0); /* the chunk under it: the clearance scan reaches y 63 */
	check(!client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a missing ring column OUTSIDE the core blocks (full wait)");
	memset(dict_wsection_safe_get(w.sections, SECTION_TO_ID(2, 2)), 0,
		sizeof(struct world_section));
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: adding that column admits");
	z.local_respawn_ack_send_pending = false;
	struct chunk* o = roc_chunk(&w, 2, 64, 0); /* in the ring, outside the core */
	o->rebuild_displist = true;
	check(!client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a never-meshed lod 0 ring chunk outside the core blocks");
	chunk_mesh_note_installed(o, o->dirty_generation);
	o->rebuild_displist = false;
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: its first mesh admits");
	z.local_respawn_ack_send_pending = false;
	o->rebuild_displist = true;
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a re-mesh (re-dirty of a meshed chunk) is not waited for");
	z.local_respawn_ack_send_pending = false;
	chunk_mesh_release(o); /* no mesh installed any more */
	o->lod = 1; o->rebuild_displist = true;
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a never-meshed lod 1 chunk outside the core does not block (as before)");
	z.local_respawn_ack_send_pending = false;
	o->lod = 2; o->rebuild_displist = false;
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a lod 2 chunk outside the core does not block (as before)");
	z.local_respawn_ack_send_pending = false;
	struct chunk* e = roc_chunk(&w, 1, 64, 0); /* the core's edge */
	e->lod = 1; e->rebuild_displist = true;
	check(!client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: the same never-meshed lod 1 chunk on the CORE edge blocks (strict core)");
	e->lod = 2; e->rebuild_displist = false;
	check(!client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: a lod 2 chunk on the core edge blocks (strict core)");
	e->lod = 0;
	check(client_session_local_respawn_readiness(&z, &w, true, false, false),
		"ring outside core: back to lod 0 with nothing owed, ready");
	world_destroy(&w);
	world_set_server_view_radius(saved);
}
/* Unregistered measurement (the full-wait cost): every mesh of the guest's
 * target world is dropped at the death (labelled injection: chunk_mesh_release
 * on every resident chunk, build owed), i.e. a ring with all columns present
 * and nothing meshed, as after arriving in a fresh area. CW_RR_FRESH=
 * "cross,churn,round_trip": cross 1 = host in the Nether (two live worlds),
 * churn 1 = the host is busy (same world: a block flip at the host every
 * update; cross world: every host chunk re-dirtied every frame). Prints the
 * updates until alive and ready (or the server's timeout). */
static void rr_drop_all_meshes(struct world* w) {
	ptime_t start = time_get();
	while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	chunk_mesher_receive();
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(!ch) continue;
			chunk_mesh_release(ch);
			if(ch->lod != 2) { chunk_mark_dirty(ch); ch->rebuild_displist = true; }
		}
	}
}
static void case_respawn_fresh_ring(void) {
	unsigned cross = 0, churn = 0, rt = 4;
	const char* e = getenv("CW_RR_FRESH");
	if(e) (void)sscanf(e, "%u,%u,%u", &cross, &churn, &rt);
	struct server_local* s = rr_fixture();
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	rr_mesh_round_trip = rt ? rt : 1;
	if(cross) {
		uint32_t id = 0;
		assert(server_transfer_request(s, &s->player, WORLD_DIM_NETHER, &id) == SERVER_TRANSFER_OK);
		assert(drive_transfer(s, id) == SERVER_TRANSFER_COMMITTED);
		for(unsigned i = 0; i < 200; i++) { client_acks_marker(s); rr_update(s); }
		for(unsigned i = 0; i < 60; i++) {
			world_set_server_view_radius(server_local_view_radius(s));
			rr_update(s); rr_client_frame(s); clin_update_drain();
		}
	}
	world_set_server_view_radius(server_local_view_radius(s));
	rr_kill_guest(s);
	struct clin_world_payload pv;
	struct world* tw = clin_world_payload_of_view(1, &pv) && pv.terrain ? pv.terrain
		: rr_host_terrain();
	rr_drop_all_meshes(tw);
	const w_coord_t scx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_actor->spawn_x));
	const w_coord_t scz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_actor->spawn_z));
	int m0 = 0, u0 = 0;
	world_near_ring_unbuilt(tw, scx, scz, client_session_respawn_ring_radius(), false, &m0, &u0);
	rr_busy_host = cross && churn;
	rr_churn_dx = -24; /* same world: the host's column (host at x 0, spawn ~25) */
	rr_frames_always = true;
	rr_respawn_press(s, "fresh ring: the death screen's Respawn is sent");
	unsigned host_before = rr_sends[0];
	char tag[96];
	snprintf(tag, sizeof(tag), "FRESH %s host %s rt=%u ring radius %d", cross ? "cross-world" : "same-world",
		churn ? "churning" : "idle", rt, client_session_respawn_ring_radius());
	int t = rr_run_to_alive(s, !cross && churn ? 1 : 0, tag);
	int m1 = 0, u1 = 0;
	world_near_ring_unbuilt(tw, scx, scz, client_session_respawn_ring_radius(), false, &m1, &u1);
	printf("%s: alive at %d (server bound %d); ring unbuilt lod 0 chunks at the press %d (missing %d), "
		"at the end %d (missing %d); host world jobs during %u; READY seen=%d at frame %u\n",
		tag, t, (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS, u0, m0, u1, m1,
		rr_sends[0] - host_before, (int)rr_guest_ready_seen, rr_guest_ready_frame);
	check(t >= 0 && t < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"fresh ring: the guest is alive and ready inside the respawn LOADING bound");
	rr_busy_host = rr_frames_always = false;
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	if(cross) {
		if(s->guest_actor) guest_release(s);
		server_local_worlds_discard_secondary(s);
	}
	teardown(s);
}
/* r2 (Astra r1 finding 2), same world: the host makes a block edit while a
 * guest respawn is loading and the respawn ring still has never-meshed
 * chunks. The edited chunk had a mesh (a RE-mesh, H-2 band 0 urgent): it must
 * be current again within a bound, because one build frame in
 * WORLD_RESPAWN_YIELD_PERIOD the respawn's first-mesh focus stands back.
 * kind 0: round trip 4 (results drained every 4 frames); kind 1: exactly one
 * mesher result per frame. Bound: kind 1 WORLD_RESPAWN_YIELD_PERIOD + 2
 * frames (one yield turn, the job's round trip of one frame, one frame to
 * land); kind 0 two round trips + WORLD_RESPAWN_YIELD_PERIOD. Every mesh of
 * the world except the host's own column is dropped at the death (labelled
 * injection, as the fresh-ring measurement), so the ring has first-mesh work
 * for the whole respawn. */
static void rr_drop_all_meshes_except(struct world* w, w_coord_t kx, w_coord_t kz) {
	ptime_t start = time_get();
	while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	chunk_mesher_receive();
	dict_wsection_it_t it;
	for(dict_wsection_it(it, w->sections); !dict_wsection_end_p(it); dict_wsection_next(it)) {
		struct world_section* sec = &dict_wsection_ref(it)->value;
		for(size_t k = 0; k < COLUMN_HEIGHT; k++) {
			struct chunk* ch = sec->column[k];
			if(!ch) continue;
			if(WCOORD_CHUNK_OFFSET(ch->x) == kx && WCOORD_CHUNK_OFFSET(ch->z) == kz) continue;
			chunk_mesh_release(ch);
			if(ch->lod != 2) { chunk_mark_dirty(ch); ch->rebuild_displist = true; }
		}
	}
}
static void case_respawn_host_edit(unsigned kind) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	struct server_player* g = s->guest_actor;
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	rr_mesh_round_trip = 4;
	rr_frames_always = true;
	/* before the death: ordinary frames mesh the host's surroundings */
	for(unsigned i = 0; i < 80; i++) {
		world_set_server_view_radius(server_local_view_radius(s));
		rr_update(s); rr_client_frame(s); clin_update_drain();
	}
	rr_kill_guest(s);
	struct world* w = rr_host_terrain();
	const int ex = 2, ey = 5, ez = 2; /* the host's own column (host at 0.5, 0.5) */
	struct chunk* hc = world_find_chunk(w, ex, ey, ez);
	check(hc != NULL, "host edit: setup -- the host's chunk is resident");
	if(!hc) { teardown(s); return; }
	rr_drop_all_meshes_except(w, 0, 0);
	/* the host's chunk must have a mesh: build it alone if it has none yet */
	for(unsigned i = 0; i < 40 && !(chunk_mesh_installed(hc) && !hc->rebuild_displist
		&& !hc->mesh_in_flight); i++) {
		hc->rebuild_displist = true;
		(void)chunk_check_built(hc);
		ptime_t start = time_get();
		while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
			assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
		chunk_mesher_receive();
	}
	check(chunk_mesh_installed(hc) && !hc->rebuild_displist,
		"host edit: setup -- the host's chunk has a mesh, the rest of the ring has none");
	rr_one_result = kind == 1;
	rr_meshed_base = chunk_mesher_meshed_count();
	rr_sent_base_total = rr_sent_total;
	rr_respawn_press(s, "host edit: the death screen's Respawn is sent");
	rr_gap_on = true;
	rr_sw_yield_frames = rr_sw_yield_urgent_sent = rr_sw_yield_missed = 0;
	rr_sw_exact_one = rr_sw_not_one = rr_sw_focus_checked = rr_sw_focus_ok = 0;
	const uint32_t gen0 = hc->dirty_generation;
	int edit_seen = -1, remeshed = -1, alive = -1, ring_left = -1;
	for(int t = 0; t < 2 * (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS; t++) {
		world_set_server_view_radius(server_local_view_radius(s));
		if(t == 10 && s->guest_respawn_phase == GUEST_RESPAWN_LOADING)
			put_block(s, ex, ey, ez, block_at(s, ex, ey, ez) == BLOCK_AIR ? BLOCK_STONE : BLOCK_AIR, 0);
		rr_update(s);
		if(edit_seen < 0 && hc->dirty_generation != gen0 && hc->mesh_urgent) edit_seen = t;
		rr_client_frame(s);
		server_local_guest_respawn_poll(s); clin_update_drain();
		if(edit_seen >= 0 && remeshed < 0 && chunk_mesh_installed(hc) && !hc->rebuild_displist
		   && !hc->mesh_in_flight && hc->mesh_installed_generation == hc->dirty_generation) {
			remeshed = t - edit_seen;
			int m = 0, u = 0;
			world_near_ring_unbuilt(w,
				WCOORD_CHUNK_OFFSET((w_coord_t)floor(c->local_respawn_x)),
				WCOORD_CHUNK_OFFSET((w_coord_t)floor(c->local_respawn_z)),
				client_session_respawn_ring_radius(), false, &m, &u);
			ring_left = u;
		}
		if(edit_seen >= 0 && remeshed < 0 && (t - edit_seen) % 40 == 0)
			printf("host edit: +%d frames: host chunk rebuild=%d in_flight=%d urgent=%d "
				"installed=%d gen %u/%u; world urgent count %u, mesher pending %d\n",
				t - edit_seen, (int)hc->rebuild_displist, (int)hc->mesh_in_flight,
				(int)hc->mesh_urgent, (int)chunk_mesh_installed(hc),
				(unsigned)hc->mesh_installed_generation, (unsigned)hc->dirty_generation,
				(unsigned)w->mesh_urgent_count, chunk_mesher_pending());
		if(g->health > 0 && c->local_gameplay_ready && !c->local_respawn_loading
		   && c->local_player && c->local_player->health > 0) { alive = t; break; }
		if(c->respawn_failure_serial) break;
	}
	rr_gap_on = false;
	/* What the product guarantees in the same world: on the playing pane's
	 * turn (world_respawn_priority_turn false) band 0 -- the urgent edits --
	 * builds before the respawn focus and gets the free entry. The latency of
	 * ONE particular edit is not asserted: this rig builds no render list
	 * (world_pre_render needs real camera matrices), so band 0 visits the
	 * edited chunk in dictionary order among the hundreds of other urgent
	 * chunks (lateral neighbours of installed sections), where production
	 * visits the visible ones first. Edit-to-mesh latency is a Wii-profile
	 * item; it is printed here for information only. */
	printf("host edit (%s): edit seen at update %d, host chunk current again %d frames later "
		"(information only), never-meshed lod 0 ring chunks left then %d; playing-pane turns "
		"with a free entry and urgent work waiting %u, urgent dispatched on %u, missed %u; "
		"guest alive at %d\n", kind ? "one entry per frame" : "round trip 4", edit_seen,
		remeshed, ring_left, rr_sw_yield_frames, rr_sw_yield_urgent_sent, rr_sw_yield_missed, alive);
	check(edit_seen >= 0, "host edit: the host's block edit reached its client chunk as urgent work");
	check(rr_sw_yield_frames > 0,
		"host edit: the playing pane had turns while the respawn loaded and urgent work waited");
	printf("host edit (%s): pane turns with a free entry and an urgent re-mesh waiting %u: band 0 "
		"dispatched urgent work with at most one band-0-only job on %u, otherwise on %u; of them with >= 2 free entries and "
		"sendable respawn work %u, the respawn focus dispatched in the same frame on %u\n",
		kind ? "one entry per frame" : "round trip 4", rr_sw_exact_one + rr_sw_not_one,
		rr_sw_exact_one, rr_sw_not_one, rr_sw_focus_checked, rr_sw_focus_ok);
	check(rr_sw_yield_missed == 0,
		"host edit: on every playing-pane turn with a free entry, band 0 dispatched urgent work before the respawn focus");
	check(rr_sw_exact_one > 0 && rr_sw_not_one == 0,
		"host edit: on every pane turn band 0 dispatches EXACTLY one job (urgent_first)");
	check(rr_sw_focus_checked == 0 || rr_sw_focus_ok == rr_sw_focus_checked,
		"host edit: the respawn focus still dispatches in that frame when it has sendable work and entries remain");
	if(kind == 0)
		check(rr_sw_focus_checked > 0,
			"host edit: round trip 4 -- pane turns with spare entries and sendable respawn work were observed");
	check(alive >= 0 && alive < (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS,
		"host edit: the guest is alive and ready inside the respawn LOADING bound");
	rr_one_result = rr_frames_always = false;
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	teardown(s);
}
/* ---- RESPAWN-TIMING (0.1.2): the respawn_timing telemetry record ---------
 * kind 0: a guest respawn completes -> exactly one record (READY <= alive,
 *         frames > 0) and the exact row format;
 * kind 1: a host respawn (split, same world) completes -> exactly one record;
 * kind 2: no record for a respawn that does not complete -- the server's
 *         LOADING bound expires (no client frame ever reports READY), a Leave
 *         during LOADING -- nor for an online session. */
/* the host's real death-screen press (row 0). Player 0's click reaches the
 * screen through the GLOBAL input path (input_pressed), so it is scripted the
 * way test_nether_respawn_route and the Wii split_nether_death driver do:
 * autopilot_script_buttons, a held level read as one rising edge. */
static void rr_host_click_frame(bool click, float dt) {
	struct client_session* h = &gstate.players[0];
	struct input_player_frame f;
	rr_frame(&f, click);
	bool levels[IB_COUNT] = {0};
	levels[IB_GUI_CLICK] = click;
	gstate.autopilot.active = true;
	autopilot_script_buttons(true, levels);
	(void)screen_death_owner_update(h, 0, &f, dt, 0, 0, 640, 240);
	client_session_respawn_timing_frame(); /* RESPAWN-TIMING: this frame's loop tail */
}
static void rr_host_death_press(void) {
	const bool was_active = gstate.autopilot.active;
	for(int i = 0; i < 20; i++) rr_host_click_frame(false, 0.05f);
	rr_host_click_frame(true, 0.016f);
	rr_host_click_frame(false, 0.016f);
	autopilot_script_buttons(false, NULL);
	gstate.autopilot.active = was_active;
}
/* the real guest Leave (alive) and re-Join through gameplay admission */
static void rr_guest_leave_rejoin(struct server_local* s) {
	struct client_session* c = &gstate.players[1];
	check(client_session_request_local_leave(c), "rejoin: setup -- the guest's Leave is requested");
	for(unsigned i = 0; i < 400 && s->guest_actor; i++) rr_update(s);
	for(unsigned i = 0; i < 40 && c->local_phase != CLIENT_GUEST_IDLE; i++) pump_handshake(s);
	check(!s->guest_actor && c->local_phase == CLIENT_GUEST_IDLE, "rejoin: setup -- the guest left");
	assert(client_session_request_local_join(c));
	for(unsigned i = 0; i < 400 && !c->local_gameplay_ready; i++) {
		(void)client_session_request_local_gameplay(c);
		rr_update(s);
	}
	check(s->guest_actor && c->local_gameplay_ready, "rejoin: setup -- the guest joined again");
}
static void rt_check_record(struct client_session* who, unsigned owner, const char* what) {
	struct client_respawn_timing r = {0};
	bool have = client_session_respawn_timing_take(who, &r);
	printf("%s: record %d: press->READY %u ms / %u frames, press->alive %u ms / %u frames\n",
		what, (int)have, r.ready_ms, r.ready_frames, r.alive_ms, r.alive_frames);
	check(have, "respawn timing: a completed respawn leaves one record");
	check(r.ready_frames > 0 && r.alive_frames >= r.ready_frames && r.alive_ms >= r.ready_ms,
		"respawn timing: frames > 0 and READY <= alive");
	check(!client_session_respawn_timing_take(who, NULL),
		"respawn timing: the record is handed out exactly once");
	char line[256];
	size_t n = client_session_respawn_timing_format(line, sizeof line, owner, &r);
	char want[256];
	snprintf(want, sizeof want, "{\"event\":\"respawn_timing\",\"v\":1,\"owner\":%u,"
		"\"press_to_ready_ms\":%u,\"press_to_ready_frames\":%u,"
		"\"press_to_alive_ms\":%u,\"press_to_alive_frames\":%u}",
		owner, r.ready_ms, r.ready_frames, r.alive_ms, r.alive_frames);
	printf("respawn timing row: %s\n", line);
	check(n == strlen(want) && !strcmp(line, want), "respawn timing: the row format");
	check(client_session_respawn_timing_format(line, 20, owner, &r) == 0,
		"respawn timing: a row that does not fit is not written");
}
static void case_respawn_timing_row(unsigned kind) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	struct client_session* h = &gstate.players[0];
	gstate.respawn_timing[0] = gstate.respawn_timing[1] = (struct client_respawn_timing){0};
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	rr_mesh_round_trip = 4;
	if(kind == 0) {
		rr_kill_guest(s);
		rr_respawn_press(s, "respawn timing: the death screen's Respawn is sent");
		check(gstate.respawn_timing[1].armed && !gstate.respawn_timing[1].done,
			"respawn timing: the press arms the record");
		int t = rr_run_to_alive(s, 0, "respawn timing guest");
		check(t >= 0, "respawn timing: the guest respawn completes");
		rt_check_record(c, 1, "respawn timing guest");
		check(!client_session_respawn_timing_take(h, NULL), "respawn timing: no host record");
	} else if(kind == 1) {
		check(server_local_set_player_health(s, 0) && s->player.health <= 0,
			"respawn timing: the host dies");
		for(int i = 0; i < 3; i++) rr_update(s);
		/* the host's real death-screen press (same world: the guest is ready) */
		rr_host_death_press();
		check(h->death.commit_pending == DEATH_COMMIT_RESPAWN && h->death.host_local_respawn
			&& gstate.respawn_timing[0].armed && !gstate.respawn_timing[0].done,
			"respawn timing: the host's same-world press arms the record");
		rr_frames_always = true;
		int alive_at = -1;
		for(int t = 0; t < 2 * (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS; t++) {
			world_set_server_view_radius(server_local_view_radius(s));
			rr_update(s); rr_client_frame(s);
			server_local_host_respawn_poll(s); clin_update_drain();
			if(s->player.health > 0 && !h->host_respawn_loading && h->local_player
			   && h->local_player->health > 0) { alive_at = t; break; }
		}
		rr_frames_always = false;
		check(alive_at >= 0, "respawn timing: the host respawn completes");
		rt_check_record(h, 0, "respawn timing host");
		check(!client_session_respawn_timing_take(c, NULL), "respawn timing: no guest record");
	} else {
		/* (a) the LOADING bound expires: no client frame, so READY never goes */
		rr_kill_guest(s);
		rr_respawn_press(s, "respawn timing: the death screen's Respawn is sent");
		for(int t = 0; t < 2 * (int)SERVER_TRANSFER_CLIENT_WAIT_TICKS
			&& !c->respawn_failure_serial; t++) {
			rr_update(s); server_local_guest_respawn_poll(s); clin_update_drain();
		}
		check(c->respawn_failure_serial > 0, "respawn timing: setup -- the respawn LOADING bound expired");
		check(!client_session_respawn_timing_take(c, NULL) && !gstate.respawn_timing[1].armed,
			"respawn timing: no record for a respawn that timed out");
		/* (b) Leave during LOADING */
		rr_respawn_press(s, "respawn timing: Respawn again");
		for(unsigned i = 0; i < 20; i++) rr_update(s);
		check(c->local_respawn_loading, "respawn timing: setup -- LOADING again");
		rr_death_press(1);
		for(unsigned i = 0; i < 400 && s->guest_actor; i++) rr_update(s);
		check(!s->guest_actor, "respawn timing: setup -- Leave during LOADING commits");
		check(!client_session_respawn_timing_take(c, NULL),
			"respawn timing: no record for a respawn the guest left");
		/* (c) online: even a full press -> READY -> alive never yields one */
		gstate.remote_session = true;
		client_session_respawn_timing_press(h);
		client_session_respawn_timing_frame();
		client_session_respawn_timing_ready(h);
		client_session_respawn_timing_frame();
		client_session_respawn_timing_alive(h);
		check(!client_session_respawn_timing_take(h, NULL) && !gstate.respawn_timing[0].armed,
			"respawn timing: nothing is recorded for an online session");
		gstate.remote_session = false;
	}
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	teardown(s);
}
/* RESPAWN-TIMING (Astra r2 #2/#3 on the record itself): a completed record
 * still waiting for telemetry is never overwritten by a later press (the new
 * one is dropped and counted). */
static void case_respawn_timing_scope(void) {
	struct client_session* c = &gstate.players[1];
	memset(c, 0, sizeof *c);
	gstate.respawn_timing[1] = (struct client_respawn_timing){0};
	gstate.respawn_timing_dropped[1] = 0;
	client_session_respawn_timing_press(c);
	client_session_respawn_timing_frame();
	client_session_respawn_timing_ready(c);
	client_session_respawn_timing_frame();
	client_session_respawn_timing_alive(c);
	check(gstate.respawn_timing[1].done, "timing scope: setup -- a completed record waits for telemetry");
	const struct client_respawn_timing before = gstate.respawn_timing[1];
	client_session_respawn_timing_press(c);
	client_session_respawn_timing_frame();
	client_session_respawn_timing_ready(c);
	client_session_respawn_timing_alive(c);
	client_session_respawn_timing_abandon(c);
	check(!memcmp(&gstate.respawn_timing[1], &before, sizeof before)
		&& gstate.respawn_timing_dropped[1] == 1,
		"timing scope: a later press, READY, alive or abandon never alter the waiting record (dropped, counted once)");
	check(client_session_respawn_timing_take(c, NULL) && !gstate.respawn_timing[1].armed,
		"timing scope: the waiting record is handed out");
	memset(c, 0, sizeof *c);
}
/* RESPAWN-TIMING (Astra r1 #2): the frame counts in main.c's order -- the
 * press in frame F's body, F's loop tail (_frame), READY in frame F+1's body
 * (main.c ~10990/~11138, before that frame's tail ~12590), F+1's tail, alive
 * in F+2's body. READY on the frame right after the press counts 1 frame,
 * never 0; alive one frame later counts 2. Control: READY in the press frame
 * itself (before its tail) counts 0. */
static void case_respawn_timing_frames(void) {
	struct client_session* c = &gstate.players[1];
	memset(c, 0, sizeof *c);
	gstate.remote_session = false;
	gstate.respawn_timing[1] = (struct client_respawn_timing){0};
	gstate.respawn_timing_dropped[1] = 0;
	client_session_respawn_timing_frame(); /* an earlier frame's tail */
	client_session_respawn_timing_press(c); /* frame F */
	client_session_respawn_timing_frame(); /* F's tail */
	client_session_respawn_timing_ready(c); /* frame F+1 */
	client_session_respawn_timing_frame(); /* F+1's tail */
	client_session_respawn_timing_alive(c); /* frame F+2 */
	struct client_respawn_timing r = {0};
	check(client_session_respawn_timing_take(c, &r), "timing frames: the respawn completes a record");
	printf("timing frames: next-frame READY -> ready_frames %u, alive_frames %u\n",
		r.ready_frames, r.alive_frames);
	check(r.ready_frames == 1, "timing frames: READY on the frame right after the press is 1 frame (never 0)");
	check(r.alive_frames == 2, "timing frames: alive one frame after READY is 2 frames");
	client_session_respawn_timing_press(c); /* frame G */
	client_session_respawn_timing_ready(c); /* still frame G, before its tail */
	client_session_respawn_timing_frame(); /* G's tail */
	client_session_respawn_timing_alive(c); /* frame G+1 */
	check(client_session_respawn_timing_take(c, &r), "timing frames: control -- the second respawn completes");
	printf("timing frames: same-frame READY -> ready_frames %u, alive_frames %u\n",
		r.ready_frames, r.alive_frames);
	check(r.ready_frames == 0 && r.alive_frames == 1,
		"timing frames: control -- READY in the press frame is 0, alive on the next frame 1");
	memset(c, 0, sizeof *c);
}
/* kind 0: A completes and is not taken (the telemetry refusal), then another
 * death + press B + B's LOADING / READY / alive -> the record handed out is
 * A's, bit for bit; B is counted dropped once. kind 1: the waiting record
 * (and the drop counter) survives the guest's Leave and the next OFFER/bind,
 * then is handed out unchanged. */
static void case_respawn_timing_immutable(unsigned kind) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	if(!rr_mesher_on) { assert(chunk_mesher_init()); rr_mesher_on = true; }
	rr_mesh_round_trip = 4;
	gstate.respawn_timing[1] = (struct client_respawn_timing){0};
	gstate.respawn_timing_dropped[1] = 0;
	rr_kill_guest(s);
	rr_respawn_press(s, "timing immutable: Respawn A");
	check(rr_run_to_alive(s, 0, "timing immutable A") >= 0, "timing immutable: respawn A completes");
	check(gstate.respawn_timing[1].done, "timing immutable: A's record waits (telemetry refused it)");
	const struct client_respawn_timing a = gstate.respawn_timing[1];
	rr_kill_guest(s);
	rr_respawn_press(s, "timing immutable: Respawn B");
	check(gstate.respawn_timing_dropped[1] == 1, "timing immutable: press B is dropped and counted once");
	check(rr_run_to_alive(s, 0, "timing immutable B") >= 0, "timing immutable: respawn B completes");
	if(kind == 1) rr_guest_leave_rejoin(s); /* the session is replaced at the next bind */
	check(gstate.respawn_timing_dropped[1] == 1, "timing immutable: the drop counter survives");
	struct client_respawn_timing out;
	memset(&out, 0xA5, sizeof out);
	check(client_session_respawn_timing_take(c, &out), "timing immutable: the waiting record is handed out");
	char la[256], lo[256];
	(void)client_session_respawn_timing_format(la, sizeof la, 1, &a);
	(void)client_session_respawn_timing_format(lo, sizeof lo, 1, &out);
	printf("timing immutable %u: A %s\n  handed out %s\n", kind, la, lo);
	check(!strcmp(la, lo) && out.ready_ms == a.ready_ms && out.alive_ms == a.alive_ms
		&& out.ready_frames == a.ready_frames && out.alive_frames == a.alive_frames,
		"timing immutable: the row is A's, bit for bit");
	check(!client_session_respawn_timing_take(c, NULL), "timing immutable: handed out exactly once");
	{ ptime_t start = time_get();
	  while(chunk_mesher_pending() > 0) { chunk_mesher_receive();
		assert(time_diff_s(start, time_get()) < 20); thread_msleep(1); }
	  chunk_mesher_receive(); }
	teardown(s);
}
/* the real press path does not arm a remote or a solo/legacy press (with a
 * host_local control that does); the lifecycle drops an unfinished record and
 * keeps a completed one, which is handed out once. */
static void case_respawn_timing_presses(void) {
	struct server_local* s = rr_fixture();
	struct client_session* c = &gstate.players[1];
	struct client_session* h = &gstate.players[0];
	gstate.respawn_timing[0] = gstate.respawn_timing[1] = (struct client_respawn_timing){0};
	rr_kill_guest(s); /* both bodies die */
	for(unsigned i = 0; i < 4; i++) rr_update(s);
	gstate.remote_session = true; /* labelled: the press logic's remote branch */
	rr_death_press(0);
	check(c->death.commit_pending == DEATH_COMMIT_RESPAWN && !gstate.respawn_timing[1].armed,
		"timing presses: a remote guest press is sent but does not arm a record");
	gstate.remote_session = false;
	c->death.commit_pending = DEATH_COMMIT_NONE; /* re-open the press */
	/* a legacy (not same-world transactional) host press: the screen's
	 * host_local test fails while the guest is not gameplay-ready */
	const bool ready = c->local_gameplay_ready;
	c->local_gameplay_ready = false; c->local_respawn_loading = false;
	rr_host_death_press();
	check(h->death.commit_pending == DEATH_COMMIT_RESPAWN && !gstate.respawn_timing[0].armed,
		"timing presses: a solo/legacy host press is sent but does not arm a record");
	c->local_gameplay_ready = ready;
	/* control: the same press with the guest ready (host_local) does arm */
	h->death.commit_pending = DEATH_COMMIT_NONE; /* re-open the press */
	check(c->local_gameplay_ready && c->local_bound && c->local_player,
		"timing presses: setup -- the guest is bound and gameplay-ready");
	rr_host_death_press();
	check(h->death.commit_pending == DEATH_COMMIT_RESPAWN && h->death.host_local_respawn
		&& gstate.respawn_timing[0].armed,
		"timing presses: control -- a same-world (host_local) host press arms a record");
	/* the host world reset drops the host's unfinished record */
	client_session_host_respawn_world_reset(h);
	check(!gstate.respawn_timing[0].armed, "timing presses: the host world reset drops an unfinished record");
	/* an unfinished guest record is dropped at the session teardown */
	gstate.respawn_timing[1] = (struct client_respawn_timing){.armed = true};
	client_session_clear_windows(c);
	check(!gstate.respawn_timing[1].armed, "timing presses: the session teardown drops an unfinished record");
	/* a completed record survives both boundaries and is handed out once */
	gstate.respawn_timing[1] = (struct client_respawn_timing){.armed = true, .done = true,
		.ready_seen = true, .ready_frames = 3, .alive_frames = 4};
	gstate.respawn_timing[0] = gstate.respawn_timing[1];
	client_session_clear_windows(c);
	client_session_host_respawn_world_reset(h);
	check(gstate.respawn_timing[1].done && gstate.respawn_timing[0].done,
		"timing presses: a completed record survives the teardown and the world reset");
	check(client_session_respawn_timing_take(c, NULL) && !client_session_respawn_timing_take(c, NULL)
		&& client_session_respawn_timing_take(h, NULL) && !client_session_respawn_timing_take(h, NULL),
		"timing presses: a completed record is handed out exactly once");
	teardown(s);
}
static void init(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init(); items_init(); recipe_init(); assert(clin_init() && svin_init());
	assert(clin_world_payloads_set_enabled(true));
	world_create(&gstate.world); dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc){.type = CRPC_WORLD_RESET});
	clin_test_set_consume_observer(consumed, NULL);
}
int main(int argc, char** argv) {
	const char* which = argc > 1 ? argv[1] : "save";
	unsigned kind = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
	bool separate = argc > 3 && atoi(argv[3]) != 0;
	if(kind > 2) return 2;
	init();
	if(!strcmp(which, "save") || !strcmp(which, "leave")) case_save_leave(kind, separate, !strcmp(which, "leave"));
	else if(!strcmp(which, "checkpoint-failure") || !strcmp(which, "allocation-failure"))
		case_failure(kind, separate, !strcmp(which, "allocation-failure"));
	else if(!strcmp(which, "death")) case_death(kind, separate);
	else if(!strcmp(which, "destroy") && kind < 2) case_destroy(kind, separate);
	else if(!strcmp(which, "host-respawn")) case_host_respawn(kind, separate);
	else if(!strcmp(which, "transfer") || !strcmp(which, "transfer-refusal"))
		case_transfer(kind, separate, !strcmp(which, "transfer-refusal"));
	else if(!strcmp(which, "accept-host-transfer")) case_accept_host_transfer(false);
	else if(!strcmp(which, "accept-host-transfer-orig")) case_accept_host_transfer(true);
	else if(!strcmp(which, "respawn-hazards")) case_respawn_hazards();
	else if(!strcmp(which, "respawn-melee")) case_respawn_melee();
	else if(!strcmp(which, "respawn-ready")) case_respawn_ready(kind);
	else if(!strcmp(which, "respawn-ready-leave")) case_respawn_ready(3);
	else if(!strcmp(which, "respawn-ready-dormant")) case_respawn_ready_dormant();
	else if(!strcmp(which, "respawn-ready-converge")) case_respawn_ready_converge();
	else if(!strcmp(which, "host-respawn-ready")) case_host_respawn_ready();
	else if(!strcmp(which, "respawn-focus-slot")) case_respawn_focus_slot();
	else if(!strcmp(which, "respawn-ready-far-core")) case_respawn_ready_far_core(kind == 0);
	else if(!strcmp(which, "respawn-cross-world")) case_respawn_cross_world(kind);
	else if(!strcmp(which, "respawn-cross-world-outer")) case_respawn_cross_world(3); /* kind 3: argv kind is limited to 0..2 */
	else if(!strcmp(which, "respawn-ring-outside-core")) case_respawn_ring_outside_core();
	else if(!strcmp(which, "respawn-host-edit")) case_respawn_host_edit(kind);
	else if(!strcmp(which, "respawn-timing-row")) case_respawn_timing_row(kind);
	else if(!strcmp(which, "respawn-timing-scope")) case_respawn_timing_scope();
	else if(!strcmp(which, "respawn-timing-immutable")) case_respawn_timing_immutable(kind);
	else if(!strcmp(which, "respawn-timing-presses")) case_respawn_timing_presses();
	else if(!strcmp(which, "respawn-timing-frames")) case_respawn_timing_frames();
	else if(!strcmp(which, "respawn-fresh-ring")) case_respawn_fresh_ring(); /* unregistered: the full-wait cost */
	else if(!strcmp(which, "respawn-grid")) case_respawn_grid();
	else if(!strcmp(which, "ring-unbuilt")) case_ring_unbuilt();
	else if(!strcmp(which, "respawn-damage-core")) case_respawn_damage_core(kind);
	else if(!strcmp(which, "respawn-orig")) {
		/* argv[3] = cause 0..5 (argv[2] stays the 0..2 kind slot) */
		int cause = argc > 3 ? atoi(argv[3]) : -1;
		if(cause < 0 || cause > 5) return 2;
		case_respawn_orig(cause);
	}
	else { fprintf(stderr, "unknown vehicle lifecycle case: %s\n", which); return 2; }
	return harness_result("test_vehicle_lifecycle_seams", which);
}
