/* Reuse the real checkpoint fixture; no duplicate save implementation. */
#define main quit_unsavable_fixture_main
#include "test_quit_unsavable_env.c"
#undef main

#include "game/game_state.h"
#include "game/gui/screen.h"
#include "game/gui/screen_stats_save.h"
#include "particle.h"
#include "platform/power_quit.h"

static void test_transaction(void) {
	const unsigned buttons[] = {POWER_QUIT_RESET, POWER_QUIT_CONSOLE,
		POWER_QUIT_REMOTE};
	for(unsigned i = 0; i < 3; i++) {
		struct power_quit q = {0};
		struct power_quit_input in = {0};
		power_quit_request(&q, buttons[i], 100, false);
		assert(q.destination == (i ? POWER_QUIT_OFF : POWER_QUIT_LOADER));
		power_quit_request(&q, buttons[i], 200, false);
		assert(q.started_ms == 100);
		assert(power_quit_step(&q, 200, &in) == POWER_QUIT_READY);
		assert(q.ready);
		assert(power_quit_step(&q, 300, &in) == POWER_QUIT_WAIT);
	}
	struct power_quit q = {0};
	struct power_quit_input in = {.world_loaded = true};
	power_quit_request(&q, POWER_QUIT_RESET, 0, false);
	assert(power_quit_step(&q, 1, &in) == POWER_QUIT_BEGIN_EXIT);
	power_quit_request(&q, POWER_QUIT_REMOTE, 2, false);
	assert(q.destination == POWER_QUIT_OFF && q.started_ms == 0);
	assert(power_quit_step(&q, 2, &in) == POWER_QUIT_WAIT);
	in.outcome = POWER_QUIT_REFUSED;
	assert(power_quit_step(&q, 3, &in) == POWER_QUIT_STOPPED);
	in.outcome = POWER_QUIT_SAVED;
	assert(power_quit_step(&q, 4, &in) == POWER_QUIT_WAIT && !q.ready);
	/* A deliberate new press may retry, without reviving the old attempt. */
	power_quit_request(&q, POWER_QUIT_RESET, 5, false);
	in.outcome = POWER_QUIT_PENDING; /* adopt stats or split unload */
	assert(power_quit_step(&q, 6, &in) == POWER_QUIT_WAIT);
	in.outcome = POWER_QUIT_CANCELLED;
	assert(power_quit_step(&q, 7, &in) == POWER_QUIT_STOPPED);
	assert(q.destination == POWER_QUIT_NONE);

	q = (struct power_quit){0};
	power_quit_request(&q, POWER_QUIT_CONSOLE, 0, true);
	in = (struct power_quit_input){.world_loaded = true,
		.outcome = POWER_QUIT_REFUSED};
	assert(power_quit_step(&q, 1, &in) == POWER_QUIT_STOPPED);

	/* Each preparation wait expires at 30 s; repeats never extend it. */
	for(unsigned i = 0; i < 4; i++) {
		q = (struct power_quit){0};
		in = (struct power_quit_input){.loading = i == 0,
			.importing = i == 1, .remote = i == 2,
			.outcome = i == 3 ? POWER_QUIT_PENDING : POWER_QUIT_IDLE};
		power_quit_request(&q, POWER_QUIT_RESET, 100, false);
		enum power_quit_action first = power_quit_step(&q, 101, &in);
		assert(first == (i == 1 ? POWER_QUIT_CANCEL_IMPORT
			: i == 2 ? POWER_QUIT_BEGIN_EXIT : POWER_QUIT_WAIT));
		power_quit_request(&q, POWER_QUIT_CONSOLE, 30099, false);
		assert(power_quit_step(&q, 30099, &in) == POWER_QUIT_WAIT);
		assert(power_quit_step(&q, 30100, &in) == POWER_QUIT_TIMED_OUT);
		in = (struct power_quit_input){.outcome = POWER_QUIT_SAVED};
		assert(power_quit_step(&q, 30101, &in) == POWER_QUIT_WAIT);
		assert(!q.ready && q.destination == POWER_QUIT_NONE);
	}
	q = (struct power_quit){0};
	in = (struct power_quit_input){.loading = true};
	power_quit_request(&q, POWER_QUIT_CONSOLE, 0, false);
	assert(power_quit_step(&q, 1, &in) == POWER_QUIT_WAIT);
	in.loading = false; in.world_loaded = true;
	assert(power_quit_step(&q, 2, &in) == POWER_QUIT_BEGIN_EXIT);
	in.outcome = POWER_QUIT_SAVED; in.importing = true;
	assert(power_quit_step(&q, 3, &in) == POWER_QUIT_CANCEL_IMPORT);
	assert(power_quit_step(&q, 4, &in) == POWER_QUIT_WAIT);
	in.importing = false; in.remote = true;
	assert(power_quit_step(&q, 5, &in) == POWER_QUIT_WAIT);
	in.remote = false;
	assert(power_quit_step(&q, 6, &in) == POWER_QUIT_READY);
	q = (struct power_quit){0};
	in = (struct power_quit_input){.remote = true, .loading = true};
	power_quit_request(&q, POWER_QUIT_RESET, 0, false);
	assert(power_quit_step(&q, 1, &in) == POWER_QUIT_BEGIN_EXIT);
	in.outcome = POWER_QUIT_SAVED;
	assert(power_quit_step(&q, 2, &in) == POWER_QUIT_WAIT);
	in.remote = false;
	assert(power_quit_step(&q, 3, &in) == POWER_QUIT_READY);
	power_quit_request(&q, POWER_QUIT_CONSOLE, 4, false);
	/* Upgrade during final teardown still changes the destination. */
	power_quit_request(&q, POWER_QUIT_RESET, 7, false);
	assert(q.destination == POWER_QUIT_OFF);
	power_quit_cancel(&q); /* final stats Back */
	assert(!q.ready && q.destination == POWER_QUIT_NONE);
	puts("PASS buttons/repeats/upgrade, adoption, failure/Back, load/import/provider waits, deadline/late completion");
}

static struct client_rpc last_reset;
static unsigned sent_unloads;
static void quit_observer(const struct client_rpc* rpc, void* user) {
	observer(rpc, user);
	if(rpc->type == CRPC_WORLD_RESET) last_reset = *rpc;
}
static void process_quit_rpc(struct server_rpc* rpc, void* user) {
	assert(rpc->type == SRPC_TOGGLE_PAUSE || rpc->type == SRPC_UNLOAD_WORLD);
	if(rpc->type == SRPC_UNLOAD_WORLD) {
		sent_unloads++;
		assert(!rpc->payload.unload_world.accept_unsaved);
	}
	server_local_test_process_rpc(user, rpc);
}
static void ignore_rpc(struct server_rpc* rpc, void* user) {
	(void)rpc; (void)user;
}
static void run_quit_queue(struct server_local* server) {
	struct thread drain;
	drain_run = 1;
	assert(thread_create(&drain, drain_client, NULL, 64));
	svin_process_messages(process_quit_rpc, server, false);
	drain_run = 0;
	thread_join(&drain);
}
static enum power_quit_action step_ui(struct power_quit* q, uint64_t now) {
	struct power_quit_input in = {.world_loaded = gstate.world_loaded,
		.outcome = screen_pause_quit_outcome()};
	return power_quit_step(q, now, &in);
}

static void test_production_quit(void) {
	assert(clin_init() && svin_init());
	blocks_init(); items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	particle_init();
	/* No menu asset scan or terrain renderer in this headless fixture. */
	screen_title.reset = screen_load_world.reset = NULL;
	gstate.players[0].current_screen = &screen_ingame;
	gstate.world_loaded = true;
	clin_test_set_rpc_observer(quit_observer, NULL);
	test_fixture_dir("test_power_quit", s_fixture_WORLD_ROOT,
		sizeof s_fixture_WORLD_ROOT);
	make_world(WORLD_ROOT);
	struct server_local server;
	init_server(&server, WORLD_ROOT);
	mark_chunks(&server);
	struct server_player* guest = calloc(1, sizeof *guest);
	assert(guest && inventory_create(&guest->inventory, &inventory_logic_player,
		&server, guest, INVENTORY_SIZE, 0, 0, 0));
	guest->active_inventory = &guest->inventory;
	guest->has_pos = guest->finished_loading = true;
	guest->health = MAX_PLAYER_HEALTH;
	guest->x = guest->z = 8.5; guest->y = 70;
	guest->inventory.items[INVENTORY_SLOT_HOTBAR] = (struct item_data){.id = BLOCK_STONE, .count = 3};
	server.guest_actor = guest;
	server.guest_generation = 31;
	server.guest_owned = server.guest_gameplay = true;
	server_world_test_unsavable_chunk(true, 0, 0);

	struct power_quit q = {0};
	power_quit_request(&q, POWER_QUIT_CONSOLE, 0, false);
	assert(step_ui(&q, 1) == POWER_QUIT_BEGIN_EXIT);
	screen_pause_power_quit();
	assert(screen_pause_exit_pending());
	screen_pause_power_quit(); /* adoption never queues another unload */
	assert(step_ui(&q, 2) == POWER_QUIT_WAIT);
	run_quit_queue(&server);
	assert(sent_unloads == 1 && unsaved_returns == 1);
	clin_process(&last_return); /* real server refusal -> real dialog */
	assert(gstate.players[0].current_screen == &screen_confirm);
	assert(server.player.has_pos && server.level.data);
	assert(server.guest_actor == guest && server.guest_owned);
	assert(guest->inventory.items[INVENTORY_SLOT_HOTBAR].id == BLOCK_STONE
		&& guest->inventory.items[INVENTORY_SLOT_HOTBAR].count == 3);
	assert(step_ui(&q, 3) == POWER_QUIT_STOPPED);
	assert(screen_pause_quit_outcome() == POWER_QUIT_REFUSED);
	puts("PASS production unload refuses unsavable chunk, keeps world, shows dialog, cancels shutdown");

	/* A new hardware press is a saved retry, never Quit anyway. */
	server_world_test_unsavable_chunk(false, 0, 0);
	power_quit_request(&q, POWER_QUIT_RESET, 4, false);
	assert(step_ui(&q, 5) == POWER_QUIT_BEGIN_EXIT);
	screen_pause_power_quit();
	run_quit_queue(&server);
	assert(sent_unloads == 2 && resets == 1 && !server.player.has_pos);
	assert(!server.guest_actor && !server.guest_owned);
	assert(step_ui(&q, 6) == POWER_QUIT_WAIT); /* enqueue is not proof */
	/* A generation-tagged zero-entity reset cannot complete shutdown. */
	struct client_rpc tagged = last_reset;
	tagged.payload.world_reset.world_generation = 17;
	clin_process(&tagged);
	assert(screen_pause_quit_outcome() == POWER_QUIT_PENDING);
	assert(step_ui(&q, 7) == POWER_QUIT_WAIT);
	clin_process(&last_reset);
	assert(screen_pause_quit_outcome() == POWER_QUIT_SAVED);
	assert(step_ui(&q, 8) == POWER_QUIT_READY);
	bool exists, marked;
	disk_probe(0, &exists, &marked); assert(exists && marked);
	disk_probe(1, &exists, &marked); assert(exists && marked);
	discard_server(&server);
	puts("PASS production retry saves both chunks; tagged reset waits, untagged teardown permits loader return");

	/* Real sender backpressure refuses entry without a second unload. */
	struct server_rpc pause = {.type = SRPC_TOGGLE_PAUSE};
	while(svin_rpc_send(&pause)) {}
	gstate.paused = false;
	screen_pause_power_quit();
	assert(screen_pause_quit_outcome() == POWER_QUIT_REFUSED);
	svin_process_messages(ignore_rpc, NULL, false);
	clin_test_set_rpc_observer(NULL, NULL);
	test_fixture_dir_cleanup(WORLD_ROOT);
	puts("PASS production queue refusal remains retryable");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	test_transaction();
	test_production_quit();
	puts("PASS test_power_quit");
	return 0;
}
