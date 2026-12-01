/* CREATIVE-REMOTE-STALE (2026-11-20, Bucket C): after a LOCAL creative world,
 * joining a remote Beta 1.7.3 server must run under survival rules.
 *
 * The bug (Astra R-UI14a, build #47 b274e235a): gstate.config_creative is
 * armed per LOCAL world when the client requests the load
 * (screen_select_world.c sworld_arm_client_creative); a remote join loads no
 * local world, so the last creative world's `true` survived into the online
 * session -- hearts/armour/air hidden (screen_ingame.c render2D gates) and
 * instant digging (screen_ingame.c dig delay = 1 ms), which sent a premature
 * Packet14 status 2 for every block.
 *
 * Expectations come from the decompile, never from CaveWii output
 * (mcb173-retromcp/minecraft/src/net/minecraft/src):
 *   - Packet1Login.java:21-26 reads protocolVersion, username, mapSeed,
 *     dimension: a 1.7.3 server has no game mode to give, so online = survival.
 *   - PlayerControllerMP.java:83-91: each tick curBlockDamageMP +=
 *     Block.blockStrength(player); Packet14BlockDig(2, ...) only once it
 *     reaches 1.0F. Block.java:313-314: blockStrength = strVsBlock / hardness
 *     / 30 for a harvestable block; dirt (hardness 0.5) by hand, dry and on
 *     the ground = 1/15 per tick -> 15 ticks = 750 ms.
 *
 * Drives the REAL Play of a world row (screen_select_world.c, the arming
 * under test), the REAL remote-session start (game_state.h, the call main.c
 * makes) and the REAL in-game dig (screen_ingame.c) through the REAL svin
 * mailbox into the REAL remote provider, reading the Packet14 bytes queued
 * for the socket.
 *
 * RED build: -DCREATIVE_STALE_BASE_RED replaces the session start with the
 * base's main.c line (`gstate.remote_session = true;` only).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "block/blocks.h"
#include "config.h"
#include "entity/entity.h"
#include "game/agent_input.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "item/inventory.h"
#include "item/items.h"
#include "item/tool.h"
#include "item/window_container.h"
#include "network/client_interface.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "network/server_remote.h"
#include "network/server_remote_internal.h"
#include "parson/parson.h"
#include "particle.h"
#include "platform/input.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "world.h"

#ifdef CREATIVE_STALE_BASE_RED
#define REMOTE_SESSION_BEGIN() (gstate.remote_session = true)
#else
#define REMOTE_SESSION_BEGIN() gstate_remote_session_begin()
#endif

void screen_sworld_test_reset(int width, int height);
size_t screen_sworld_test_resolve_step(size_t budget);
size_t screen_sworld_test_row_count(void);
int screen_sworld_test_row(size_t idx, const char** name, const char** directory,
						   const char** path, int64_t* last_access,
						   int64_t* byte_size);
bool screen_sworld_test_play_row(size_t idx);

#define LOCAL_EID 1234
#define HIT_X 4
#define HIT_Y 100
#define HIT_Z 4
#define DIR_CREATIVE "cstale_creative"
#define DIR_SURVIVAL "cstale_survival"

static char s_root[512];

/* ---- worlds on disk ------------------------------------------------------ */

static void make_world(const char* dir_name, bool creative) {
	char dir[600], region[640];
	snprintf(dir, sizeof dir, "%s/%s", s_root, dir_name);
	assert(MKDIR(dir) == 0);
	snprintf(region, sizeof region, "%s/region", dir);
	assert(MKDIR(region) == 0);
	string_t world;
	string_init_set_str(world, dir);
	struct level_archive la;
	assert(level_archive_create_new(&la, world, 173,
									(vec3) {0.5F, 65.62F, 0.5F}));
	assert(level_archive_write_game_mode(&la, creative));
	assert(level_archive_is_creative(&la) == creative);
	assert(level_archive_save(&la));
	level_archive_discard(&la);
	string_clear(world);
}

/* ---- the wire ------------------------------------------------------------ */

static struct server_remote remote;
static uint8_t wire[64][32];
static size_t wire_len[64];
static size_t wire_count;

static void to_remote(struct server_rpc* call, void* user) {
	(void)user;
	if(gstate.remote_session)
		remote_process_srpc(call, &remote);
	struct server_remote_impl* impl = remote.impl;
	while(impl->frame_count) {
		struct mp_frame* f = &impl->frames[impl->frame_head].frame;
		if(wire_count < 64 && f->length <= sizeof wire[0]) {
			memcpy(wire[wire_count], f->data, f->length);
			wire_len[wire_count++] = f->length;
		}
		impl->frame_head = (impl->frame_head + 1) % REMOTE_QUEUE_CAPACITY;
		impl->frame_count--;
	}
}

static void pump(void) {
	svin_rpc_flush_pending();
	svin_process_messages(to_remote, NULL, false);
}

static void wire_clear(void) {
	pump();
	wire_count = 0;
}

static struct client_session* host(void) {
	return &gstate.players[0];
}

static void frame_run(const char* script) {
	if(script)
		agent_input_feed_line(script);
	agent_input_poll();
	screen_ingame.update(&screen_ingame, 0.05F);
	pump();
}

/* Packet14BlockDig: id 0x0E, status byte, int x, byte y, int z, byte face. */
static size_t count_dig(uint8_t status) {
	size_t n = 0;
	for(size_t i = 0; i < wire_count; i++)
		n += wire_len[i] >= 2 && wire[i][0] == 0x0E && wire[i][1] == status;
	return n;
}

/* ---- the real Play of a world row ---------------------------------------- */

static void play_local_world(const char* directory) {
	screen_set(&screen_select_world);
	screen_sworld_test_reset(640, 480);
	while(screen_sworld_test_resolve_step(64))
		;
	size_t row = (size_t)-1;
	for(size_t i = 0; i < screen_sworld_test_row_count(); i++) {
		const char* dir = NULL;
		assert(screen_sworld_test_row(i, NULL, &dir, NULL, NULL, NULL) >= 0);
		if(dir && strcmp(dir, directory) == 0)
			row = i;
	}
	assert(row != (size_t)-1 && "world row not listed");
	assert(screen_sworld_test_play_row(row));
	wire_clear(); /* the SRPC_LOAD_WORLD goes to the (absent) local server */
	host()->current_screen = &screen_ingame;
}

/* ---- cases ---------------------------------------------------------------- */

/* 1. Local creative world -> remote join: effective mode is survival. */
static void case_remote_after_creative(void) {
	play_local_world(DIR_CREATIVE);
	assert(gstate.config_creative && "the local creative world armed creative");
	REMOTE_SESSION_BEGIN();
	printf("  after remote join: remote_session=%d config_creative=%d\n",
		   gstate.remote_session, gstate.config_creative);
	assert(gstate.remote_session);
	/* screen_ingame.c render2D draws the survival row (hearts, armour) and
	 * the air row only under !gstate.config_creative; the creative picker
	 * (local_menu_host.c) and creative flight (entity_local_player.c) read
	 * the same flag. */
#ifdef CREATIVE_STALE_BASE_RED
	/* RED: report, and let case 2 show the wire consequence. */
	if(gstate.config_creative)
		puts("RED 1 the remote session kept the local creative flag");
#else
	assert(!gstate.config_creative
		   && "a remote session kept the last local world's creative flag");
#endif
	puts("PASS 1 local creative world -> remote join: creative off, HUD "
		 "survival rows drawn");
}

/* 2. Remote dig follows Beta timing: no instant Packet14 status 2. */
static void case_remote_dig_beta_timing(void) {
	int beta_ms = tool_dig_delay_env_ms(blocks[BLOCK_DIRT], NULL, false, true);
	assert(beta_ms == 750 && "dirt by hand = 15 ticks (Block.java:313-314)");

	frame_run("MINE=0");
	thread_msleep(600); /* past the 250 ms re-dig cooldown */
	wire_clear();
	host()->camera_hit.hit = true;
	host()->camera_hit.entity_hit = false;
	host()->camera_hit.x = HIT_X;
	host()->camera_hit.y = HIT_Y;
	host()->camera_hit.z = HIT_Z;
	host()->camera_hit.side = SIDE_TOP;
	host()->local_player->on_ground = true;
	host()->in_water = false;

	ptime_t start = time_get();
	frame_run("MINE=1");
	assert(count_dig(0) == 1 && "dig start Packet14 status 0");
	/* Frames well inside Beta's 15 ticks: never a finish. */
	for(int k = 0; k < 6; k++) {
		thread_msleep(20);
		frame_run(NULL);
	}
	size_t early = count_dig(2);
	printf("  status-2 finishes in the first %d ms: %zu (Beta: 0 before %d "
		   "ms)\n", (int)time_diff_ms(start, time_get()), early, beta_ms);
	assert(early == 0 && "instant dig: Packet14 status 2 sent early online");
	while(time_diff_ms(start, time_get()) < beta_ms - 80) {
		thread_msleep(20);
		frame_run(NULL);
	}
	assert(count_dig(2) == 0 && "finished before Beta's dig time");
	while(time_diff_ms(start, time_get()) < beta_ms + 3000 && !count_dig(2)) {
		thread_msleep(10);
		frame_run(NULL);
	}
	int took = (int)time_diff_ms(start, time_get());
	assert(count_dig(2) == 1 && "the finish must still arrive");
	assert(took >= beta_ms && "never before Beta's dig time");
	printf("  status-2 finish after %d ms (Beta %d ms)\n", took, beta_ms);
	frame_run("MINE=0");
	puts("PASS 2 remote dig: Packet14 status 0, then status 2 only at Beta's "
		 "dig time (no instant finish)");
}

/* 3. Remote -> back to a local creative world: creative again; a survival
 * world after that stays survival. */
static void case_back_to_local(void) {
	/* main.c's remote teardown */
	gstate.remote_session = false;
	play_local_world(DIR_CREATIVE);
	assert(gstate.config_creative && "local creative restored after remote");
	/* creative digging is back too: one-frame finish */
	frame_run("MINE=0");
	thread_msleep(600);
	wire_clear();
	frame_run("MINE=1");
	assert(host()->digging.active);
	thread_msleep(5);
	frame_run(NULL); /* button still held */
	/* Local session: SRPCs go to the local server, not the wire; read the
	 * client's own state instead -- with the button still held, only a
	 * finished dig clears `active` (the creative one-frame break). */
	assert(!host()->digging.active && "local creative dig finished at once");
	frame_run("MINE=0");
	play_local_world(DIR_SURVIVAL);
	assert(!gstate.config_creative && "survival world after creative");
	/* and a second remote join from a creative world clears it again */
	play_local_world(DIR_CREATIVE);
	assert(gstate.config_creative);
	REMOTE_SESSION_BEGIN();
	assert(!gstate.config_creative);
	gstate.remote_session = false;
	puts("PASS 3 remote -> local creative world: creative back; survival "
		 "world stays survival; rejoin clears it again");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	blocks_init();
	items_init();

	test_fixture_dir("test_mp_creative_stale_tmp", s_root, sizeof s_root);
	test_fixture_rm_rf(s_root);
	assert(MKDIR(s_root) == 0);
	make_world(DIR_CREATIVE, true);
	make_world(DIR_SURVIVAL, false);

	static char env[] = "CAVEWII_AGENT=1";
	putenv(env);
	assert(agent_input_armed());
	assert(clin_init());
	assert(svin_init());
	memset(&gstate, 0, sizeof(gstate));
	gstate.config_user.root = json_value_init_object();
	config_set_string(&gstate.config_user, "paths.worlds", s_root);
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	particle_init();
	struct client_rpc reset = {
		.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = WORLD_DIM_OVERWORLD,
			.local_entity = LOCAL_EID},
	};
	clin_process(&reset);
	assert(host()->local_player && host()->windows[WINDOWC_INVENTORY]);
	host()->local_player->health = MAX_PLAYER_HEALTH;
	gstate.world_loaded = true;
	gstate.world_switch_pending = false;
	host()->current_screen = &screen_ingame;
	world_set_block(&gstate.world, HIT_X, HIT_Y, HIT_Z,
		(struct block_data) {.type = BLOCK_DIRT}, false);

	assert(server_remote_init(&remote));
	struct server_remote_impl* impl = remote.impl;
	impl->state = REMOTE_PLAY;
	impl->entity_id = LOCAL_EID;

	case_remote_after_creative();
	case_remote_dig_beta_timing();
	case_back_to_local();
	test_fixture_rm_rf(s_root);
	puts("PASS test_mp_creative_stale");
	return 0;
}
