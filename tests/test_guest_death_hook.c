/* GUEST-RESPAWN-PROFILE: the split_guest_respawn_3m guest lethal hook and
 * respawn snapshot in server_local.c, on the real server update path (the
 * owner-swap harness: a guest admitted by the real Join in the Overworld).
 *
 *   off      -- never armed (every other profile, normal play): every request
 *               is refused at the door, the guest lives through real updates,
 *               no result and no snapshot is ever published.
 *   applied  -- armed: the snapshot names the live guest; one request runs
 *               the production health writer for the GUEST (health 0, the
 *               host unharmed); a second request while it is dead is refused
 *               (state); disarming refuses again.
 *   respawn  -- armed, the guest killed, then its REAL death-screen Respawn
 *               (screen_death_owner_update with the owned frame, as main's
 *               split owner loop feeds it): on every update each snapshot
 *               field is the server's own guest respawn state (that update's,
 *               or the last one's for a field changed later in the update),
 *               and the press moves it off IDLE.
 *
 * SGR-FAR-PRESS2 (maintainer ruling 2026-11-27 "B"; RED on the db10c0d95
 * hook, which runs an SGR_OP_FAR request as a lethal), in applied + respawn:
 * an SGR_OP_FAR request is never a lethal; it is refused by name for a bed
 * spawn and for a far column that is already loaded, else it arms the
 * ONE-SHOT far target (the guest's no-bed plan column + SGR_FAR_DX on X) and
 * the snapshot reports it PENDING.
 *   applied  -- also: a far request for a dead guest is refused (state), and
 *               disarming the hook drops a PENDING target (the plan is the
 *               normal one again).
 *   respawn  -- the real Respawn press's plan starts at the far column (X
 *               only; the production push-up chose Y there), the snapshot
 *               reports it USED, the NEXT plan (press 3's) is the normal
 *               one, and the guest's spawn / bed fields are untouched.
 *
 * Astra r1 (RED on 262c8f56a), in applied:
 *   on disk  -- a far column that was generated and saved earlier but is NOT
 *               loaded (evicted, or an autoloaded world's old chunk) is
 *               refused SGR_FAR_REFUSED_ON_DISK; "not loaded" is not "fresh".
 *   unknown  -- Astra r2 (RED on 60ddf1ecd, which armed): the same on-disk
 *               column, the region handles closed and the NEXT region open
 *               forced to fail: "could not read the store" is refused
 *               SGR_FAR_REFUSED_UNKNOWN, never taken as "absent".
 *   pair     -- the consumed request's (op, result) is ONE word: while this
 *               thread publishes a far answer and a lethal answer in turn
 *               (the server's own publication point), a reader thread never
 *               sees a lethal result with the far op (r1: far2_answer_invalid)
 *               nor a far result with the lethal op (r1:
 *               lethal2_refused_state). An op above SGR_OP_MAX is refused at
 *               the door.
 * One case per process (the owner-swap admission harness). */
#include "support/owner_swap_harness.h"
#include "game/gui/screen_death.h"
#include "game/split_guest_respawn_script.h"
#include "network/server_transfer.h"
#include "platform/input_owner.h"
#include "network/region_pool.h"
/* region_pool.c's one-shot test fault (CAVEWII_REGION_ARCHIVE_TEST builds) */
void region_pool_test_fail_next_open(void);

static void update(struct server_local* s) {
	pump_handshake(s);
	s->paused = false;
	tick(s);
	s->paused = true;
}

static void ticks(struct server_local* s, unsigned n) {
	for(unsigned i = 0; i < n; i++)
		update(s);
}

/* Astra r1: the reader of the (op, result) pair. Every pair published below
 * is (far op, far-class result) or (lethal op, lethal-class result). */
#define PAIR_OP_FAR (SGR_OP_FAR | 0x202u)
#define PAIR_OP_LETHAL 0x202u
static uint32_t pair_ready, pair_go, pair_stop, pair_reads, pair_far_reads,
	pair_lethal_reads;
static uint32_t pair_lethal_result_far_op, pair_far_result_lethal_op,
	pair_other;
static void* pair_reader(void* unused) {
	(void)unused;
	uint32_t reads = 0, fr = 0, lr = 0, a = 0, b = 0, other = 0;
	__atomic_store_n(&pair_ready, 1u, __ATOMIC_RELEASE);
	while(!__atomic_load_n(&pair_go, __ATOMIC_ACQUIRE)
		  && !__atomic_load_n(&pair_stop, __ATOMIC_ACQUIRE))
		;
	while(!__atomic_load_n(&pair_stop, __ATOMIC_ACQUIRE)) {
		uint32_t op = 0;
		const enum sgr_lethal_result r = server_local_guest_death_result(&op);
		reads++;
		if(op == PAIR_OP_FAR && r == SGR_FAR_ARMED)
			fr++;
		else if(op == PAIR_OP_LETHAL && r == SGR_LETHAL_APPLIED)
			lr++;
		else if(op == PAIR_OP_FAR && r == SGR_LETHAL_APPLIED)
			a++; /* the old lethal result with the new far op */
		else if(op == PAIR_OP_LETHAL && r == SGR_FAR_ARMED)
			b++; /* the old far result with the new lethal op */
		else
			other++;
	}
	pair_reads = reads; pair_far_reads = fr; pair_lethal_reads = lr;
	pair_lethal_result_far_op = a; pair_far_result_lethal_op = b;
	pair_other = other;
	return NULL;
}

static void frame(struct input_player_frame* f, bool click) {
	memset(f, 0, sizeof *f);
	f->connected = true;
	f->category = INPUT_CAT_NUNCHUK;
	for(int b = 0; b < IB_COUNT; b++)
		f->glyphs[b] = -1;
	f->pressed[IB_GUI_CLICK] = f->down[IB_GUI_CLICK] = click;
}

/* The server's own guest respawn state after an update. */
static struct sgr_srv_snapshot state_of(const struct server_local* s) {
	const struct server_player* g = s->guest_actor;
	return (struct sgr_srv_snapshot) {.actor = g ? 1 : 0,
		.health = g ? g->health : 0,
		.phase = (int32_t)s->guest_respawn_phase,
		.ready = s->guest_respawn_ready ? 1 : 0,
		.loading_ticks = (int32_t)s->guest_respawn_cap.loading_ticks};
}
/* The hook samples at its point inside the update: each field is the value
 * the update left (this one's, or the previous one's when the respawn code
 * changes it later in the same update) -- never anything else. */
static bool snapshot_matches(const struct sgr_srv_snapshot* before,
							 const struct sgr_srv_snapshot* after) {
	struct sgr_srv_snapshot v;
	server_local_guest_death_snapshot(&v);
#define SGR_ONE_OF(f) (v.f == before->f || v.f == after->f)
	const bool ok = SGR_ONE_OF(actor) && SGR_ONE_OF(health) && SGR_ONE_OF(phase)
		&& SGR_ONE_OF(ready) && SGR_ONE_OF(loading_ticks);
#undef SGR_ONE_OF
	if(!ok)
		fprintf(stderr, "snapshot %d/%d/%d/%d/%d vs before %d/%d/%d/%d/%d "
				"after %d/%d/%d/%d/%d\n", (int)v.actor, (int)v.health,
				(int)v.phase, (int)v.ready, (int)v.loading_ticks,
				(int)before->actor, (int)before->health, (int)before->phase,
				(int)before->ready, (int)before->loading_ticks,
				(int)after->actor, (int)after->health, (int)after->phase,
				(int)after->ready, (int)after->loading_ticks);
	return ok;
}

int main(int argc, char** argv) {
	(void)split_populate;
	const char* which = argc > 1 ? argv[1] : "";
	const bool off = !strcmp(which, "off");
	const bool respawn = !strcmp(which, "respawn");
	if(!off && !respawn && strcmp(which, "applied")) {
		fprintf(stderr, "usage: %s off|applied|respawn\n", argv[0]);
		return 2;
	}
	harness_init();
	struct server_local* s = admitted_fixture();
	struct server_player* h = &s->player;
	struct server_player* g = s->guest_actor;
	ticks(s, 5);
	check(g->health == MAX_PLAYER_HEALTH && g->dimension == WORLD_DIM_OVERWORLD
		  && h->health == MAX_PLAYER_HEALTH,
		  "setup: both bodies alive in the Overworld");
	uint32_t op = 99;
	struct sgr_srv_snapshot v;
	if(off) {
		check(!server_local_guest_death_armed(), "off: the hook is not armed");
		check(!server_local_guest_death_request(1),
			  "off: a request is refused at the door");
		ticks(s, 40);
		check(s->guest_actor && s->guest_actor->health == MAX_PLAYER_HEALTH,
			  "off: the guest lives through 40 real updates");
		check(server_local_guest_death_result(&op) == SGR_LETHAL_NONE
				  && op == 0, "off: no result was ever published");
		server_local_guest_death_snapshot(&v);
		check(v.actor == 0 && v.health == 0 && v.phase == 0,
			  "off: no snapshot was ever published");
		teardown(s);
		return harness_result("test_guest_death_hook", which);
	}
	server_local_guest_death_arm(true);
	ticks(s, 2);
	server_local_guest_death_snapshot(&v);
	check(v.actor == 1 && v.health == MAX_PLAYER_HEALTH
		  && v.phase == GUEST_RESPAWN_IDLE && v.col_sent == -1,
		  "armed: the snapshot names the live guest, no respawn target");
	check(!server_local_guest_death_request(0), "armed: op 0 is refused");
	/* ---- SGR-FAR-PRESS2: the one-shot far respawn target ---- */
	const int spawn0[3] = {g->spawn_x, g->spawn_y, g->spawn_z};
	check(!g->has_bed_spawn, "far: the fixture guest has no bed spawn");
	double nx = 0, ny = 0, nz = 0, px = 0, py = 0, pz = 0;
	bool nkeep = true, pkeep = true;
	check(server_local_prepare_guest_respawn(s, g, &nx, &ny, &nz, &nkeep)
		  && !nkeep && nx == spawn0[0] + 0.5 && nz == spawn0[2] + 0.5,
		  "far: unarmed, the guest plan is the normal no-bed plan");
	check(v.far_state == SGR_FAR_STATE_NONE, "far: no target before a request");
	/* a far column that is already loaded is refused (here: the spawn
	 * column itself, by moving the test guest's spawn field back) */
	g->spawn_x -= SGR_FAR_DX;
	check(server_local_guest_death_request(SGR_OP_FAR | 3u), "far: taken");
	ticks(s, 1);
	check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_LOADED
		  && op == (SGR_OP_FAR | 3u),
		  "far: a far column that is already loaded is refused (loaded)");
	g->spawn_x = spawn0[0];
	if(!respawn) {
		/* Astra r1: generated + saved earlier, NOT loaded -> not fresh. A
		 * column 64 blocks off on Z (the test guest's spawn field moved), so
		 * the real far column below stays fresh. */
		struct server_world* ow = &s->worlds[0];
		g->spawn_z += 64;
		const w_coord_t dcx = WCOORD_CHUNK_OFFSET(g->spawn_x + SGR_FAR_DX);
		const w_coord_t dcz = WCOORD_CHUNK_OFFSET(g->spawn_z);
		struct server_chunk* dc = NULL;
		check(!server_world_is_chunk_loaded(ow, dcx, dcz)
			  && !server_world_disk_has_chunk(ow, dcx, dcz),
			  "on disk: setup -- the column starts fresh");
		check(server_local_guest_death_request(SGR_OP_FAR | 20u),
			  "on disk: taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_FAR_ARMED
			  && op == (SGR_OP_FAR | 20u),
			  "on disk: a fresh column is accepted (control)");
		server_local_guest_death_arm(true); /* drop that target */
		check(server_world_load_chunk(ow, dcx, dcz, &dc) && dc,
			  "on disk: setup -- the column is generated");
		server_world_save_batch_begin(ow);
		const bool saved = server_world_save_chunk(ow, true, dcx, dcz);
		const bool batch = server_world_save_batch_end(ow);
		check(saved && batch, "on disk: setup -- saved and evicted");
		check(!server_world_is_chunk_loaded(ow, dcx, dcz)
			  && server_world_disk_has_chunk(ow, dcx, dcz),
			  "on disk: setup -- the column is on disk and NOT loaded");
		check(server_local_guest_death_request(SGR_OP_FAR | 21u),
			  "on disk: taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_ON_DISK
			  && op == (SGR_OP_FAR | 21u),
			  "on disk: a generated-but-not-loaded far column is refused "
			  "(on_disk)");
		server_local_guest_death_snapshot(&v);
		check(v.far_state == SGR_FAR_STATE_NONE,
			  "on disk: the refusal arms nothing");
		/* Astra r2: the store cannot be read -> unknown, never "absent".
		 * Every region handle is closed, then the next open fails once. */
		check(region_pool_release_world(server_world_region_pool(ow), ow),
			  "unknown: setup -- region handles closed");
		region_pool_test_fail_next_open();
		check(server_local_guest_death_request(SGR_OP_FAR | 22u),
			  "unknown: taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_UNKNOWN
			  && op == (SGR_OP_FAR | 22u),
			  "unknown: on disk + the region open fails -> refused "
			  "(disk_unknown), not armed");
		server_local_guest_death_snapshot(&v);
		check(v.far_state == SGR_FAR_STATE_NONE,
			  "unknown: the refusal arms nothing");
		(void)region_pool_release_world(server_world_region_pool(ow), ow);
		check(server_local_guest_death_request(SGR_OP_FAR | 23u),
			  "unknown: taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_ON_DISK
			  && op == (SGR_OP_FAR | 23u),
			  "unknown: once the store reads again the same column is "
			  "on_disk (the fault was the only difference)");
		g->spawn_z = spawn0[2];
	}
	g->has_bed_spawn = true;
	check(server_local_guest_death_request(SGR_OP_FAR | 4u), "far: taken");
	ticks(s, 1);
	check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_BED
		  && op == (SGR_OP_FAR | 4u), "far: a bed spawn is refused (bed)");
	g->has_bed_spawn = false;
	server_local_guest_death_snapshot(&v);
	check(v.far_state == SGR_FAR_STATE_NONE && g->health == MAX_PLAYER_HEALTH,
		  "far: a refusal arms nothing and harms nobody");
	check(server_local_guest_death_request(SGR_OP_FAR | 5u), "far: taken");
	ticks(s, 1);
	check(server_local_guest_death_result(&op) == SGR_FAR_ARMED
		  && op == (SGR_OP_FAR | 5u), "far: the request armed the far target");
	check(g == s->guest_actor && g->health == MAX_PLAYER_HEALTH
		  && h->health == MAX_PLAYER_HEALTH,
		  "far: a far request is never a lethal (both bodies alive)");
	server_local_guest_death_snapshot(&v);
	check(v.far_state == SGR_FAR_STATE_PENDING
		  && v.far_x == spawn0[0] + SGR_FAR_DX && v.far_z == spawn0[2],
		  "far: the snapshot reports it PENDING at spawn column + "
		  "SGR_FAR_DX on X");
	check(server_local_guest_death_request(SGR_OP_FAR | 6u), "far: taken");
	ticks(s, 1);
	check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_STATE
		  && op == (SGR_OP_FAR | 6u),
		  "far: a second far request while one is PENDING is refused");
	check(server_local_guest_death_request(7), "armed: a request is taken");
	check(!server_local_guest_death_request(8),
		  "armed: a second request while one is pending is refused");
	ticks(s, 1);
	check(server_local_guest_death_result(&op) == SGR_LETHAL_APPLIED && op == 7,
		  "armed: the request ran the production health writer");
	check(g == s->guest_actor && g->health <= 0,
		  "armed: the guest body is dead");
	check(h->health == MAX_PLAYER_HEALTH, "armed: the host is unharmed");
	ticks(s, 1);
	server_local_guest_death_snapshot(&v);
	check(v.actor == 1 && v.health == 0, "armed: the snapshot shows it dead");
	if(!respawn) {
		check(server_local_guest_death_request(9), "applied: request taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_LETHAL_REFUSED_STATE
				  && op == 9, "applied: a dead guest is refused (state)");
		/* SGR-FAR-PRESS2 */
		server_local_guest_death_arm(true); /* re-arm: clears the target */
		server_local_guest_death_snapshot(&v);
		check(v.far_state == SGR_FAR_STATE_NONE,
			  "applied: arming again clears a PENDING far target");
		check(server_local_guest_death_request(SGR_OP_FAR | 11u),
			  "applied: far request taken");
		ticks(s, 1);
		check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_STATE
				  && op == (SGR_OP_FAR | 11u),
			  "applied: a far request for a dead guest is refused (state)");
		server_local_guest_death_arm(false);
		check(!server_local_guest_death_request(10),
			  "applied: disarmed, the door refuses again");
		check(server_local_prepare_guest_respawn(s, g, &px, &py, &pz, &pkeep)
			  && px == nx && py == ny && pz == nz && pkeep == nkeep,
			  "applied: disarmed, the guest plan is the normal plan");
		/* Astra r1: the (op, result) pair is one request's, always */
		server_local_guest_death_arm(true);
		check(!server_local_guest_death_request(SGR_OP_MAX + 1u)
			  && !server_local_guest_death_request(0x40000000u),
			  "pair: an op above SGR_OP_MAX is refused at the door");
		server_local_guest_death_publish(SGR_OP_MAX, SGR_FAR_REFUSED_ON_DISK);
		check(server_local_guest_death_result(&op) == SGR_FAR_REFUSED_ON_DISK
			  && op == SGR_OP_MAX,
			  "pair: the largest op and the largest result round-trip");
		server_local_guest_death_publish(PAIR_OP_LETHAL, SGR_LETHAL_APPLIED);
		__atomic_store_n(&pair_ready, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&pair_go, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&pair_stop, 0u, __ATOMIC_RELEASE);
		struct thread reader;
		bool reader_started = thread_create(&reader, pair_reader, NULL, 64);
		check(reader_started, "pair: reader thread started");
		if(reader_started) {
			bool reader_ready = false;
			for(unsigned w = 0; w < 5000u && !reader_ready; w++) {
				reader_ready
					= __atomic_load_n(&pair_ready, __ATOMIC_ACQUIRE) != 0u;
				if(!reader_ready)
					thread_msleep(1);
			}
			check(reader_ready, "pair: reader thread reached start gate");
		}
		__atomic_store_n(&pair_go, 1u, __ATOMIC_RELEASE);
		for(unsigned i = 0; i < 3000000u; i++) {
			server_local_guest_death_publish(PAIR_OP_FAR, SGR_FAR_ARMED);
			server_local_guest_death_publish(PAIR_OP_LETHAL,
											 SGR_LETHAL_APPLIED);
		}
		__atomic_store_n(&pair_stop, 1u, __ATOMIC_RELEASE);
		if(reader_started)
			thread_join(&reader);
		printf("pair: %u reads (%u far, %u lethal); lethal result with far "
			   "op %u, far result with lethal op %u, other %u\n",
			   (unsigned)pair_reads, (unsigned)pair_far_reads,
			   (unsigned)pair_lethal_reads,
			   (unsigned)pair_lethal_result_far_op,
			   (unsigned)pair_far_result_lethal_op, (unsigned)pair_other);
		check(pair_far_reads > 0 && pair_lethal_reads > 0,
			  "pair: the reader saw both answers while they were published");
		check(pair_lethal_result_far_op == 0,
			  "pair: never the old lethal result with the new far op "
			  "(r1: far2_answer_invalid)");
		check(pair_far_result_lethal_op == 0,
			  "pair: never the old far result with the new lethal op "
			  "(r1: lethal2_refused_state)");
		check(pair_other == 0, "pair: never any other mixed pair");
		server_local_guest_death_arm(false);
		teardown(s);
		return harness_result("test_guest_death_hook", which);
	}
	/* respawn: the client must see the death before its screen can act */
	struct client_session* c = &gstate.players[1];
	struct input_player_frame f;
	for(unsigned i = 0; i < 20 && !(c->local_player
			&& c->local_player->health <= 0); i++)
		update(s);
	check(c->local_player && c->local_player->health <= 0,
		  "respawn: the guest client sees its death");
	frame(&f, false);
	for(int i = 0; i < 20; i++)
		(void)screen_death_owner_update(c, 1, &f, 0.05f, 0, 240, 640, 240);
	frame(&f, true);
	(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
	frame(&f, false);
	(void)screen_death_owner_update(c, 1, &f, 0.016f, 0, 240, 640, 240);
	check(c->death.commit_pending == DEATH_COMMIT_RESPAWN,
		  "respawn: the death screen's Respawn is sent");
	bool left_idle = false, all_match = true;
	for(unsigned i = 0; i < 120; i++) {
		const struct sgr_srv_snapshot before = state_of(s);
		update(s);
		const struct sgr_srv_snapshot after = state_of(s);
		(void)screen_death_owner_update(c, 1, &f, 0.05f, 0, 240, 640, 240);
		all_match = all_match && snapshot_matches(&before, &after);
		left_idle = left_idle || s->guest_respawn_phase != GUEST_RESPAWN_IDLE;
	}
	check(all_match, "respawn: every update's snapshot is the server's own "
		  "state (this update's or, for a field changed later in it, the last)");
	check(left_idle, "respawn: the press moved the server's respawn off IDLE");
	/* ---- SGR-FAR-PRESS2: that press's plan used the far target once ---- */
	server_local_guest_death_snapshot(&v);
	check(s->guest_respawn_x == nx + SGR_FAR_DX && s->guest_respawn_z == nz
		  && !s->guest_respawn_keep_bed,
		  "far: the Respawn press's plan starts at the far column (only X "
		  "moved)");
	check(v.far_state == SGR_FAR_STATE_USED
		  && v.far_x == spawn0[0] + SGR_FAR_DX && v.far_z == spawn0[2],
		  "far: the snapshot reports the far target USED, with its column");
	printf("far: normal plan (%.2f,%.2f,%.2f) -> press plan (%.2f,%.2f,%.2f)\n",
		   nx, ny, nz, s->guest_respawn_x, s->guest_respawn_y,
		   s->guest_respawn_z);
	check(server_local_prepare_guest_respawn(s, s->guest_actor, &px, &py,
			  &pz, &pkeep) && px == nx && py == ny && pz == nz
		  && pkeep == nkeep,
		  "far: one-shot -- the NEXT guest plan (press 3's) is the normal "
		  "plan");
	server_local_guest_death_snapshot(&v);
	check(v.far_state == SGR_FAR_STATE_USED,
		  "far: the next plan leaves the target cleared (still USED)");
	check(s->guest_actor && s->guest_actor->spawn_x == spawn0[0]
		  && s->guest_actor->spawn_y == spawn0[1]
		  && s->guest_actor->spawn_z == spawn0[2]
		  && !s->guest_actor->has_bed_spawn,
		  "far: the guest's spawn and bed fields are untouched");
	server_local_guest_death_snapshot(&v);
	printf("respawn: snapshot phase=%d ready=%d loading_ticks=%d col_sent=%d "
		   "cap=%u exits_dead=%u timeouts=%u health=%d\n", (int)v.phase,
		   (int)v.ready, (int)v.loading_ticks, (int)v.col_sent,
		   (unsigned)v.cap, (unsigned)v.loading_exits_dead,
		   (unsigned)v.loading_timeouts, (int)v.health);
	teardown(s);
	return harness_result("test_guest_death_hook", which);
}
