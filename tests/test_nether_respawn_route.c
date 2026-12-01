/* NETHER-RESPAWN (b51_nd1/nd2, split_nether_death_3m): the host dies in a
 * Nether that lives in a SECONDARY world slot and must respawn in the
 * Overworld through the cross-world transfer path.
 *
 * The real arrangement the portal legs produce (split_dims order 1): slot 0
 * (the routed world, s->world) stays the Overworld; the guest and then the
 * host travel by the real A2-T transfer into the Nether, which is admitted in
 * slot 1. The host then dies (the production health writer) and presses
 * Respawn (the real SRPC_RESPAWN through the dispatcher). Before the fix the
 * same-world Overworld transaction claimed the press (both bodies share a
 * dimension and slot 0 is the Overworld), looked for the death chunk in slot
 * 0 and answered HOST_RESPAWN_RETRY on every press, forever.
 *
 * Beta reference (repo docs, no decompile here): a Nether death respawns in
 * the Overworld -- WorldProviderHell.canRespawnHere is false, so
 * Minecraft.respawn first travels back to the Overworld
 * (docs/portal_travel_design_2026-07-08.md "Respawn coupling",
 * docs/nether_parity_audit_2026-07-06.md G1); the death drops stay where the
 * lethal hit landed (EntityPlayer.onDeath -> dropAllItems).
 *
 *   argv[1] split          host + guest in the slot-1 Nether, one press
 *           split_refused  the same; the first press is refused (the shared
 *                          respawn-plan fault): NETHER-DEATH-CKPT R2 retries
 *                          it automatically (bounded), no second press
 *           solo           the host alone in the slot-1 Nether (the guest
 *                          left after the trip)
 *           second_death   split, then the host dies AGAIN in the Overworld
 *                          (slot 0) with the guest still in the Nether
 *           guest_death    the GUEST dies in the slot-1 Nether and respawns
 *                          through its own RPCs; the host plays on
 *           leave_dead     the guest's real Leave while the host is dead, then
 *                          the host's Respawn
 *           save_quit_dead Save and quit (SRPC_UNLOAD_WORLD) from the death
 *                          screen
 * Every host case judges: fresh Overworld body in slot 0, drops in the death
 * world only, no RETRY to the accepted press, the same-world transaction and
 * its respawn poll idle, playable within 100 ticks.
 * One case per process (the owner-swap admission harness). */
#include "support/owner_swap_harness.h"
#include "entity/entity.h"
#include "network/server_transfer.h"
#include "game/gui/screen_death.h"
#include "game/autopilot.h"

static unsigned respawn_retry_msgs, respawn_other_msgs, fresh_handoffs,
	resets_to_slot0_ow;
static void nr_consumed(const struct client_rpc* rpc, void* unused) {
	consumed(rpc, unused);
	if(rpc->type == CRPC_WORLD_RESET
	   && rpc->payload.world_reset.dimension == WORLD_DIM_OVERWORLD
	   && rpc->payload.world_reset.world_index == 0)
		resets_to_slot0_ow++;
	if(rpc->type == CRPC_PLAYER_POS && rpc->payload.player_pos.input_epoch
	   && rpc->payload.player_pos.fresh_body)
		fresh_handoffs++;
	if(rpc->type == CRPC_HOST_RESPAWN) {
		if(rpc->payload.host_respawn.result == HOST_RESPAWN_RETRY)
			respawn_retry_msgs++;
		else
			respawn_other_msgs++;
	}
}

/* client_deaths: the guest's client half is pumped every update too (its
 * owned outbox: gameplay requests, respawn readiness), as main.c does. */
static bool s_pump_guest_client;
static void live_tick(struct server_local* s) {
	bool was = s->paused;
	s->paused = false;
	if(s_pump_guest_client)
		client_session_flush_local(&gstate.players[1]);
	client_acks_marker(s); /* the real client's load-screen acknowledgement */
	tick(s);
	s->paused = was;
}

/* A real movement sample (+0.05 on x, echoing the body's token): 1 applied. */
static int try_move(struct server_local* s, struct server_player* p) {
	double before = p->x;
	struct server_rpc call = pose_sample(p->x + 0.05, p->y, p->z, true,
										 p->correction_seq);
	if(p == &s->player) {
		if(!svin_rpc_send(&call))
			return -1;
	} else if(!svin_rpc_send_from(guest_source(s), &call))
		return -1;
	drain_server(s);
	return p->x != before;
}

/* The real A2-T transfer of one body into the Nether, driven by real updates. */
static bool travel_to_nether(struct server_local* s, struct server_player* p) {
	uint32_t id = 0;
	if(server_transfer_request(s, p, WORLD_DIM_NETHER, &id) != SERVER_TRANSFER_OK)
		return false;
	enum server_transfer_state st = server_transfer_state_of(s, id);
	for(unsigned i = 0; i < 4000 && st != SERVER_TRANSFER_COMMITTED
		&& st != SERVER_TRANSFER_ROLLED_BACK; i++) {
		live_tick(s);
		st = server_transfer_state_of(s, id);
	}
	return st == SERVER_TRANSFER_COMMITTED;
}


static void state_row(const char* tag, unsigned t, struct server_local* s) {
	const struct server_player* h = &s->player;
	const struct server_player* g = s->guest_actor;
	struct server_world* hw = server_local_world_of(s, h);
	printf("%s t=%3u host: health %d dim %d slot %d pos %.1f %.1f %.1f "
		   "loaded %d | slot0 dim %d | host_respawn_phase %d | switch %d "
		   "ack_pending %u | guest: %s health %d dim %d\n",
		   tag, t, (int)h->health, (int)h->dimension,
		   hw ? (int)hw->world_index : -1, h->x, h->y, h->z,
		   (int)h->finished_loading, (int)s->worlds[0].dimension,
		   (int)s->host_respawn_phase, (int)s->world_switch_phase,
		   (unsigned)s->input_ack_pending, g ? "attached" : "gone",
		   g ? (int)g->health : 0, g ? (int)g->dimension : 99);
}

static const struct item_data mark_item = {.id = ITEM_DIAMOND, .count = 4};
/* The item the dying body carries (the second death carries coal, so the
 * first death's diamonds lying in the Nether are not counted again). */
static uint16_t s_mark_id = ITEM_DIAMOND;

/* Drops of the marker item in the death world vs every other world. */
static void drops_in(struct server_local* s, struct server_world* death_w,
					 unsigned* in_death, unsigned* in_other) {
	*in_death = *in_other = 0;
	dict_entity_it_t it;
	for(dict_entity_it(it, s->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(!e || e->type != ENTITY_ITEM || e->data.item.item.id != s_mark_id)
			continue;
		struct server_world* w = server_local_entity_world(s, e);
		if(w == death_w)
			++*in_death;
		else if(w)
			++*in_other;
	}
}

struct respawn_obs {
	bool alive_at_press, counted;
	unsigned respawned_at, first_move, loaded_at, presses, g_moved;
	unsigned in_death, in_other;
};

/* The host presses Respawn (the real SRPC_RESPAWN), then TICKS real updates;
 * a dead host presses again every 50 ticks (a player would). The drops are
 * counted the moment the fresh body exists, before an unoccupied world's
 * vacant drain writes its columns (and their entities) to the card. */
enum { TICKS = 200, BOUND = 100 };
static struct respawn_obs press_and_run(struct server_local* s,
										struct server_world* death_w,
										const char* tag) {
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct server_rpc respawn = {.type = SRPC_RESPAWN};
	struct respawn_obs o = {0};
	host_send(s, &respawn);
	o.presses = 1;
	o.alive_at_press = h->health > 0;
	if(o.alive_at_press) {
		drops_in(s, death_w, &o.in_death, &o.in_other);
		o.counted = true;
	}
	state_row(tag, 0, s);
	for(unsigned t = 1; t <= TICKS; t++) {
		if(h->health <= 0 && t % 50 == 0) {
			host_send(s, &respawn);
			o.presses++;
		}
		if(try_move(s, h) == 1 && h->health > 0 && !o.first_move)
			o.first_move = t;
		if(g)
			o.g_moved += try_move(s, g) == 1;
		live_tick(s);
		if(!o.respawned_at && !o.alive_at_press && h->health > 0)
			o.respawned_at = t;
		if(!o.counted && h->health > 0) {
			drops_in(s, death_w, &o.in_death, &o.in_other);
			o.counted = true;
		}
		if(!o.loaded_at && h->has_pos && h->finished_loading && h->health > 0
		   && !s->death_world_evict && !s->input_ack_pending
		   && !s->a2w_host_presentation
		   && s->world_switch_phase == SERVER_WORLD_SWITCH_IDLE)
			o.loaded_at = t;
		if(t == 1 || t % 50 == 0)
			state_row("TICK", t, s);
	}
	struct server_world* hw = server_local_world_of(s, h);
	printf("SUMMARY %s: alive at the press %d, fresh health at t=%u, first host "
		   "move t=%u, playable t=%u, presses %u, HOST_RESPAWN retry %u / other %u, "
		   "fresh handoffs %u, drops death world %u / other %u, host slot %d dim %d, "
		   "guest moves %u/%u\n", tag, (int)o.alive_at_press, o.respawned_at,
		   o.first_move, o.loaded_at, o.presses, respawn_retry_msgs,
		   respawn_other_msgs, fresh_handoffs, o.in_death, o.in_other,
		   hw ? (int)hw->world_index : -1, (int)h->dimension, o.g_moved,
		   (unsigned)TICKS);
	return o;
}

/* The judgments every host respawn shares: a fresh Overworld body in the
 * world that holds the Overworld (slot 0 here), the drops in the death world
 * only, no RETRY to the accepted press, no same-world transaction (or its
 * respawn poll) left open, playable within the bound. */
static void judge_host(struct server_local* s, const struct respawn_obs* o,
					   bool cross_world) {
	struct server_player* h = &s->player;
	check(h->health == MAX_PLAYER_HEALTH
			  && (o->alive_at_press || o->respawned_at == 1),
		  "NR: the press respawns the host (fresh full-health body)");
	check(respawn_retry_msgs == 0,
		  "NR: the accepted press is never answered HOST_RESPAWN_RETRY");
	check(server_local_world_of(s, h) == &s->worlds[0]
			  && h->dimension == WORLD_DIM_OVERWORLD,
		  "NR: the fresh body is committed to the Overworld (slot 0)");
	check(s->host_respawn_phase == HOST_RESPAWN_PHASE_IDLE,
		  "NR: no same-world respawn transaction is left open (respawn poll idle)");
	check(o->counted && o->in_death > 0 && o->in_other == 0,
		  "NR: the death drops land in the death world only");
	check(o->first_move && o->first_move <= BOUND && o->loaded_at
			  && o->loaded_at <= BOUND,
		  "NR: the respawned host plays within 100 ticks");
	/* R131 P1a: the host's CLIENT leaves the death state into the Overworld:
	 * exactly one fresh-body input handoff, the positive health, view 0's
	 * world is the Overworld, no world switch left pending. */
	const struct client_session* c0 = &gstate.players[0];
	printf("CLIENT: fresh handoffs %u, slot-0 Overworld resets %u, local health %d, "
		   "view0 dim %d, switch pending %d\n", fresh_handoffs, resets_to_slot0_ow,
		   c0->local_player ? (int)c0->local_player->health : -999,
		   (int)gstate.world.dimension, (int)gstate.world_switch_pending);
	check(fresh_handoffs == 1,
		  "NR client: exactly one fresh-body input handoff reaches the host's client");
	check(c0->local_player && c0->local_player->health > 0,
		  "NR client: the host's client holds the fresh positive health");
	check(gstate.world.dimension == WORLD_DIM_OVERWORLD && !gstate.world_switch_pending,
		  "NR client: view 0 is bound to the Overworld, no switch pending");
	if(cross_world)
		check(resets_to_slot0_ow == 1,
			  "NR client: exactly one WORLD_RESET binds view 0 to the slot-0 Overworld");
}

static bool guest_leave(struct server_local* s) {
	struct server_rpc leave = {.type = SRPC_LOCAL_GUEST,
		.payload.local_guest = {.ticket = s->guest_ticket,
			.action = LOCAL_GUEST_LEAVE, .owner = 1,
			.generation = s->guest_generation}};
	bool queued = svin_rpc_send_from(guest_source(s), &leave);
	drain_server(s);
	for(int t = 0; t < 5 && s->guest_actor; t++)
		live_tick(s);
	if(!s->guest_actor) {
		client_session_clear_windows(&gstate.players[1]);
		memset(&gstate.players[1], 0, sizeof(gstate.players[1]));
		gstate.players[1].visible_window = -1;
	}
	return queued && !s->guest_actor;
}

static void host_dies(struct server_local* s, const char* label) {
	struct server_player* h = &s->player;
	h->inventory.items[INVENTORY_SLOT_MAIN] = mark_item;
	h->inventory.items[INVENTORY_SLOT_MAIN].id = s_mark_id;
	h->has_bed_spawn = false;
	check(server_local_set_player_health(s, 0) && h->health <= 0, label);
	for(int t = 0; t < 3; t++)
		live_tick(s); /* the death-screen dwell */
	counters_reset();
	respawn_retry_msgs = respawn_other_msgs = fresh_handoffs = 0;
	resets_to_slot0_ow = 0;
}

static struct server_world* world_index_of(struct server_local* s,
										   const struct server_player* p,
										   int* index) {
	struct server_world* w = server_local_world_of(s, p);
	*index = w ? (int)w->world_index : -1;
	return w;
}

static void case_guest_death(struct server_local* s, struct server_world* nether) {
	/* The GUEST dies in the slot-1 Nether (production damage entry) and
	 * respawns through its own real RPCs; the host plays on in the Nether. */
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct server_world* ow
		= server_local_world_for_dimension(s, WORLD_DIM_OVERWORLD);
	g->inventory.items[INVENTORY_SLOT_MAIN] = mark_item;
	bool accepted = false;
	g->health = 8;
	g->hurt_resist_time = 0;
	check(!server_local_damage_actor_result(s, g, 8, 0, 0, &accepted)
			  && accepted && g->health <= 0,
		  "setup: the guest dies in the Nether");
	struct server_rpc respawn = {.type = SRPC_RESPAWN,
		.payload.respawn = {.owner = 1, .generation = s->guest_generation}};
	for(int k = 0; k < 4 && s->guest_respawn_phase != GUEST_RESPAWN_LOADING; k++) {
		assert(svin_rpc_send_from(guest_source(s), &respawn));
		drain_server(s);
	}
	check(s->guest_respawn_phase == GUEST_RESPAWN_LOADING,
		  "NR guest: the real guest Respawn RPC reached LOADING");
	unsigned g_in_n = 0, g_in_o = 0;
	drops_in(s, nether, &g_in_n, &g_in_o);
	/* The landing column, published to the guest's view (this rig has no
	 * client that streams and acknowledges a far column; the same setup write
	 * as test_checkpoint_order's guest death). */
	if(ow && s->guest_respawn_phase == GUEST_RESPAWN_LOADING) {
		w_coord_t rcx = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_x));
		w_coord_t rcz = WCOORD_CHUNK_OFFSET((w_coord_t)floor(s->guest_respawn_z));
		struct server_chunk* landing = NULL;
		if(!server_world_is_chunk_loaded(ow, rcx, rcz))
			assert(server_world_load_chunk(ow, rcx, rcz, &landing));
		landing = dict_server_chunks_get(ow->chunks, S_CHUNK_ID(rcx, rcz));
		assert(landing);
		landing->sent = true;
	}
	unsigned h_moved = 0, k = 0;
	for(; k < 400 && g->health <= 0; k++) {
		struct server_rpc ready = {.type = SRPC_LOCAL_GUEST,
			.payload.local_guest = {.ticket = s->guest_ticket, .owner = 1,
				.generation = s->guest_generation,
				.action = LOCAL_GUEST_RESPAWN_READY,
				.respawn_epoch = s->guest_respawn_epoch}};
		if(s->guest_respawn_phase == GUEST_RESPAWN_LOADING
		   && svin_rpc_send_from(guest_source(s), &ready))
			drain_server(s);
		h_moved += try_move(s, h) == 1;
		live_tick(s);
	}
	int gi = -1, hi = -1;
	struct server_world* gw = world_index_of(s, g, &gi);
	struct server_world* hw = world_index_of(s, h, &hi);
	printf("GUEST DEATH: respawned after %u ticks, guest slot %d dim %d health %d, "
		   "drops nether %u / other %u, host moves %u/%u, host slot %d dim %d\n",
		   k, gi, (int)g->dimension, (int)g->health, g_in_n, g_in_o, h_moved, k,
		   hi, (int)h->dimension);
	check(g->health > 0 && ow && gw == ow && g->dimension == WORLD_DIM_OVERWORLD,
		  "NR guest: the guest respawns in the Overworld");
	check(g_in_n > 0 && g_in_o == 0,
		  "NR guest: the guest's drops land in the Nether world only");
	check(h->health > 0 && hw == nether && h_moved == k,
		  "NR guest: the host plays on in the Nether (every movement sample applied)");
	check(s->host_respawn_phase == HOST_RESPAWN_PHASE_IDLE,
		  "NR guest: no host respawn transaction is opened by the guest's death");
}

/* ---- Round 3 (Wii b53_nd1): the REAL host death screen ------------------
 * World-bound payloads ON (the shipping split-dims client: each view renders
 * its own world), and player 0's real death screen (screen_death_owner_update
 * + screen_death_host_respawn_poll, as main.c's split death view runs them):
 * a released click, then each frame until the screen retires death.active. */
static void harness_init_world_payloads(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();
	recipe_init();
	assert(clin_init() && svin_init());
	assert(clin_world_payloads_set_enabled(true));
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET});
	clin_test_set_consume_observer(consumed, NULL);
}

/* Player 0's click reaches screen_death through the global input path; the
 * Wii split_nether_death driver scripts it the same way (vs_apply_host ->
 * autopilot_script_buttons, a held level read as one rising edge). */
static void client_death_frame(bool click) {
	struct client_session* c0 = &gstate.players[0];
	struct input_player_frame frame = {.connected = true};
	frame.down[IB_GUI_CLICK] = frame.pressed[IB_GUI_CLICK] = click;
	bool levels[IB_COUNT] = {0};
	levels[IB_GUI_CLICK] = click;
	gstate.autopilot.active = true;
	autopilot_script_buttons(true, levels);
	(void)screen_death_owner_update(c0, 0, &frame, click ? 0.02f : 0.05f,
									0, 0, 320, 240);
	screen_death_host_respawn_poll();
}

/* The host's real Respawn click on its death screen, then real updates until
 * the screen retires (death.active false, nothing pending). A refused
 * request (commit cleared) is pressed again every 50 ticks, as a player
 * would. Returns the tick the screen closed, 0 = never within 300. */
/* Round 3b race: the click's SRPC_RESPAWN stays in the server inbox until the
 * next real update (instead of a drain right after the click). */
static bool s_defer_press_drain;
static unsigned client_respawn(struct server_local* s, const char* tag) {
	struct client_session* c0 = &gstate.players[0];
	int hold = gstate.config_death_hold_respawn_ms;
	gstate.config_death_hold_respawn_ms = 0;
	client_death_frame(false); /* the screen opens */
	for(int k = 0; k < 20; k++)
		client_death_frame(false); /* past the entry grace */
	check(c0->death.active, "setup: the host's client shows the death screen");
	client_death_frame(true);
	const bool host_local = c0->death.host_local_respawn;
	{
		const struct client_session* g1 = &gstate.players[1];
		printf("PRESS %s: view slots %d/%d, gstate.world dim %d, guest bound %d "
			   "player %d ready %d respawn_loading %d, remote %d\n", tag,
			   clin_world_view_slot(0), clin_world_view_slot(1),
			   (int)gstate.world.dimension,
			   (int)g1->local_bound, g1->local_player != NULL,
			   (int)g1->local_gameplay_ready, (int)g1->local_respawn_loading,
			   (int)gstate.remote_session);
	}
	check(c0->death.commit_pending == DEATH_COMMIT_RESPAWN,
		  "setup: the real Respawn click armed a request");
	if(!s_defer_press_drain)
		drain_server(s);
	unsigned closed = 0;
	for(unsigned t = 1; t <= 300 && !closed; t++) {
		live_tick(s);
		client_death_frame(false);
		if(c0->death.active && c0->death.commit_pending == DEATH_COMMIT_NONE
		   && t % 50 == 0) {
			client_death_frame(true);
			drain_server(s);
		}
		if(!c0->death.active && c0->death.commit_pending == DEATH_COMMIT_NONE)
			closed = t;
	}
	gstate.config_death_hold_respawn_ms = hold;
	printf("CLIENT-SCREEN %s: host_local_respawn %d, closed at t=%u, active %d, "
		   "commit %d, client health %d, server health %d slot %d, "
		   "host_respawn_phase %d, completed epoch %llu\n", tag, (int)host_local,
		   closed, (int)c0->death.active, (int)c0->death.commit_pending,
		   c0->local_player ? (int)c0->local_player->health : -999,
		   (int)s->player.health, (int)s->player.world_slot,
		   (int)s->host_respawn_phase,
		   (unsigned long long)c0->host_respawn_completed_epoch);
	return closed;
}

static void case_client_deaths(struct server_local* s) {
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	struct server_world* nether = server_local_world_of(s, h);
	/* After the guest's COMMIT, main re-requests the guest's gameplay (gate-1
	 * waits for that real reply; test_a2_transfer_transaction guest_landing_real). */
	for(int k = 0; k < 20 && !gstate.players[1].local_gameplay_ready; k++) {
		(void)client_session_request_local_gameplay(&gstate.players[1]);
		pump_handshake(s);
		live_tick(s);
	}
	check(gstate.players[1].local_gameplay_ready && gstate.players[1].local_player
			  && clin_world_view_slot(1) == 1 && clin_world_view_slot(0) == 1,
		  "setup: the real client shows both views in the slot-1 Nether, guest playable");
	host_dies(s, "setup: the host dies in the slot-1 Nether");
	unsigned c1 = client_respawn(s, "death1");
	check(c1 && h->health > 0 && server_local_world_of(s, h) == &s->worlds[0],
		  "NR3: death 1 (both in the slot-1 Nether): the host's death screen closes, "
		  "fresh body in the slot-0 Overworld");
	for(int t = 0; t < 40; t++) {
		(void)try_move(s, h);
		live_tick(s);
	}
	check(g == s->guest_actor && server_local_world_of(s, g) == nether,
		  "setup: the guest is still in the slot-1 Nether");
	host_dies(s, "setup: the host dies again, in the slot-0 Overworld");
	unsigned c2 = client_respawn(s, "death2");
	check(c2 && h->health > 0 && server_local_world_of(s, h) == &s->worlds[0],
		  "NR3: death 2 (host in the Overworld, guest in the Nether): the host's "
		  "death screen closes, fresh body in the slot-0 Overworld");
}

static const char* const s_cases[] = {"split", "split_refused", "solo",
	"second_death", "guest_death", "leave_dead", "save_quit_dead",
	"client_deaths", "client_ow_death", "client_guest_race"};

int main(int argc, char** argv) {
	(void)split_populate;
	const char* which = argc > 1 ? argv[1] : "";
	bool known = false;
	for(size_t k = 0; k < sizeof s_cases / sizeof s_cases[0]; k++)
		known |= !strcmp(which, s_cases[k]);
	if(!known) {
		fprintf(stderr, "usage: %s split|split_refused|solo|second_death|"
				"guest_death|leave_dead|save_quit_dead|client_deaths|"
				"client_ow_death|client_guest_race\n", argv[0]);
		return 2;
	}
	const bool solo = !strcmp(which, "solo");
	if(!strcmp(which, "client_deaths") || !strcmp(which, "client_ow_death")
	   || !strcmp(which, "client_guest_race")) {
		harness_init_world_payloads();
		s_pump_guest_client = true;
	}
	else
		harness_init();
	clin_test_set_consume_observer(nr_consumed, NULL);
	struct server_local* s = admitted_fixture();
	string_set_str(s->level_name, split_path);
	struct server_player* h = &s->player;
	if(!strcmp(which, "client_guest_race")) {
		/* Sol R133 P1: the host is dead in the slot-0 Overworld with the guest
		 * beside it; the guest's portal trip to the Nether is staged and
		 * COMMITs in the very update that takes the host's Respawn press. The
		 * client pressed while it still showed both views in slot 0 (it had
		 * not yet seen the COMMIT), so it guessed the same-world route; the
		 * server, whose guest is already in slot 1, answers the legacy way.
		 * The death screen must close on the completion the server sends. */
		for(int t = 0; t < 10; t++)
			live_tick(s);
		struct server_player* g = s->guest_actor;
		host_dies(s, "setup: the host dies in the slot-0 Overworld");
		uint32_t id = 0;
		check(server_transfer_request(s, g, WORLD_DIM_NETHER, &id) == SERVER_TRANSFER_OK,
			  "setup: the guest's Nether trip is requested");
		enum server_transfer_state st = server_transfer_state_of(s, id);
		for(unsigned i = 0; i < 4000 && st != SERVER_TRANSFER_COMMIT_READY
			&& st != SERVER_TRANSFER_COMMITTED && st != SERVER_TRANSFER_ROLLED_BACK; i++) {
			live_tick(s);
			st = server_transfer_state_of(s, id);
		}
		check(st == SERVER_TRANSFER_COMMIT_READY && clin_world_view_slot(1) == 0,
			  "setup: the guest's trip is ready to COMMIT; the client still shows it in slot 0");
		s_defer_press_drain = true;
		unsigned closed = client_respawn(s, "guest_race");
		s_defer_press_drain = false;
		check(server_transfer_state_of(s, id) == SERVER_TRANSFER_COMMITTED
				  && server_local_world_of(s, g) != &s->worlds[0],
			  "setup: the guest's COMMIT landed (the guest is out of slot 0)");
		check(closed && h->health > 0 && server_local_world_of(s, h) == &s->worlds[0],
			  "NR3b: the host's death screen closes on the route the server took "
			  "(the guest moved out of slot 0 under the press)");
		teardown(s);
		return harness_result("test_nether_respawn_route", which);
	}
	if(!strcmp(which, "client_ow_death")) {
		/* Guard: both bodies in the slot-0 Overworld (payloads ON), the
		 * same-world transaction still owns the host's press and completes. */
		for(int t = 0; t < 10; t++)
			live_tick(s);
		check(clin_world_view_slot(0) == 0 && clin_world_view_slot(1) == 0
				  && gstate.players[1].local_gameplay_ready,
			  "setup: both views in the slot-0 Overworld, guest playable");
		host_dies(s, "setup: the host dies in the slot-0 Overworld");
		/* This harness has no main loop to send the client's readiness ACK, so
		 * the same-world transaction is judged at its ownership: the client
		 * arms a host-local request and the server's same-world route owns it. */
		(void)client_respawn(s, "ow_death");
		check(gstate.players[0].death.host_local_respawn
				  && s->host_respawn_phase != HOST_RESPAWN_PHASE_IDLE,
			  "NR3 guard: a same-world Overworld split death stays host-local on the "
			  "client and owned by the server's same-world transaction");
		check(gstate.players[0].host_respawn_loading && gstate.players[0].death.active
				  && gstate.players[0].death.commit_pending == DEATH_COMMIT_RESPAWN,
			  "NR3b guard: the server's LOADING answer reached the client and the "
			  "screen waits for the same-world completion (it does not close early)");
		teardown(s);
		return harness_result("test_nether_respawn_route", which);
	}
	/* The portal legs: the guest first, then the host (split_dims order 1). */
	check(travel_to_nether(s, s->guest_actor), "setup: the guest's Nether trip committed");
	check(travel_to_nether(s, h), "setup: the host's Nether trip committed");
	if(failures)
		return harness_result("test_nether_respawn_route", which);
	if(solo) {
		guest_release(s);
		check(!s->guest_actor, "setup: the guest left (solo)");
	}
	struct server_player* g = s->guest_actor;
	struct server_world* nether = server_local_world_of(s, h);
	check(s->worlds[0].dimension == WORLD_DIM_OVERWORLD
			  && nether && nether != &s->worlds[0]
			  && nether->dimension == WORLD_DIM_NETHER
			  && h->dimension == WORLD_DIM_NETHER
			  && (solo || (server_local_world_of(s, g) == nether
						   && g->dimension == WORLD_DIM_NETHER)),
		  solo ? "setup: slot 0 is the Overworld, the host is in the slot-1 Nether"
			   : "setup: slot 0 is the Overworld, host and guest in the slot-1 Nether");
	if(failures)
		return harness_result("test_nether_respawn_route", which);
	for(int t = 0; t < 10; t++)
		live_tick(s);

	if(!strcmp(which, "client_deaths")) {
		case_client_deaths(s);
		teardown(s);
		return harness_result("test_nether_respawn_route", which);
	}
	if(!strcmp(which, "guest_death")) {
		case_guest_death(s, nether);
		teardown(s);
		return harness_result("test_nether_respawn_route", which);
	}

	host_dies(s, "setup: the host dies in the Nether");
	if(!strcmp(which, "split_refused")) {
		/* The first press meets a refusal (the shared plan boundary, which
		 * covers the cross-world respawn too): RETRY, still dead, nothing
		 * left half-open; the SECOND press respawns. */
		server_local_test_fail_next_host_respawn_plan();
		struct server_rpc respawn = {.type = SRPC_RESPAWN};
		host_send(s, &respawn);
		state_row("REFUSED-PRESS", 0, s);
		unsigned in_n = 0, in_o = 0;
		drops_in(s, nether, &in_n, &in_o);
		/* NETHER-DEATH-CKPT R2 (Sol R136 P2): a slot-1 Nether death's
		 * refused preparation is no longer answered RETRY (which could repeat
		 * forever); the press owns the death and the deferred step retries it,
		 * bounded, then ends at a named terminal. */
		check(h->health <= 0 && respawn_retry_msgs == 0 && respawn_other_msgs == 0
				  && s->death_world_evict,
			  "NR: the refused press stays dead with an automatic retry pending");
		check(s->host_respawn_phase == HOST_RESPAWN_PHASE_IDLE,
			  "NR: a refused press leaves no same-world respawn transaction open");
		check(in_n == 0 && in_o == 0
				  && h->inventory.items[INVENTORY_SLOT_MAIN].id == ITEM_DIAMOND,
			  "NR: a refused press drops nothing");
		for(int t = 0; t < 25 && h->health <= 0; t++)
			live_tick(s);
		check(h->health > 0, "NR: the automatic retry respawns the host");
		respawn_retry_msgs = respawn_other_msgs = 0;
	}
	if(!strcmp(which, "leave_dead")) {
		/* The guest leaves while the host is on the death screen. */
		check(guest_leave(s), "NR leave: the guest's real Leave from the death state");
		check(h->health <= 0, "NR leave: the host is still dead after the Leave");
		g = NULL;
	}
	if(!strcmp(which, "save_quit_dead")) {
		/* Save and quit from the death screen (the real SRPC_UNLOAD_WORLD). */
		struct server_rpc unload = {.type = SRPC_UNLOAD_WORLD};
		host_send(s, &unload);
		for(int t = 0; t < 5 && s->player.has_pos; t++)
			live_tick(s);
		const bool released = !s->player.has_pos;
		printf("SAVE-QUIT: released %d, guest %s, host_respawn_phase %d\n",
			   (int)released, s->guest_actor ? "STILL ATTACHED" : "released",
			   (int)s->host_respawn_phase);
		check(released && !s->guest_actor,
			  "NR save: Save and quit from the death screen commits (both bodies released)");
		check(s->host_respawn_phase == HOST_RESPAWN_PHASE_IDLE,
			  "NR save: no respawn transaction outlives the session");
		if(released)
			test_fixture_dir_cleanup(split_path); /* nothing is held any more */
		else
			teardown(s);
		return harness_result("test_nether_respawn_route", which);
	}

	struct respawn_obs o = press_and_run(s, nether, which);
	judge_host(s, &o, true);
	check(server_local_world_live(nether), "NR: the death world stays live");
	if(g)
		check(g == s->guest_actor && g->health > 0
				  && server_local_world_of(s, g) == nether
				  && g->dimension == WORLD_DIM_NETHER && o.g_moved == TICKS,
			  "NR: the guest stays in the Nether, alive, every movement sample applied");

	if(!strcmp(which, "second_death") && !failures) {
		/* A SECOND host death, now in the Overworld (slot 0) with the guest
		 * still in the slot-1 Nether. */
		for(int t = 0; t < 40; t++) {
			(void)try_move(s, h);
			live_tick(s);
		}
		s_mark_id = ITEM_COAL;
		host_dies(s, "setup: the host dies again, in the Overworld");
		struct respawn_obs o2 = press_and_run(s, &s->worlds[0], "second_death#2");
		judge_host(s, &o2, false);
		check(g == s->guest_actor && g->health > 0
				  && server_local_world_of(s, g) == nether && o2.g_moved == TICKS,
			  "NR second: the guest stays in the Nether, every movement sample applied");
	}
	teardown(s);
	return harness_result("test_nether_respawn_route", which);
}
