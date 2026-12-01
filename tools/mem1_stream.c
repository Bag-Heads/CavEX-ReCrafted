/* GPL-3.0-or-later. Headless native allocation census on the real local
 * server -> RPC -> client -> mesher -> eviction path. Run from repo root.
 * Usage: mem1_stream <fresh-save-directory> [chunk-crossings=512].
 * No walking-script/physics test: poses are supplied one chunk at a time,
 * and each pose must acquire a real meshed center before advancing. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <m-lib/m-string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0777)
#endif
#include "config.h"
#include "block/blocks.h"
#include "chunk_mesher.h"
#include "game/game_state.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/client_interface.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "platform/thread.h"
#include "platform/mem2.h"
#include "platform/time.h"
#include "world.h"
#include "worldgen/worldgen.h"
#include "../tests/support/mem1_trace.h"

static void pump(void) {
	/* This harness authors credited positions explicitly. Suppress the UI
	 * producer's automatic cadence so it cannot add uncredited samples. */
	gstate.players[0].player_sync.last_pos_update = time_get();
	clin_update();
	/* Match the live client's per-frame consumer; otherwise ordinary block
	 * updates accumulate in a queue the headless harness never drains. */
	world_update_lighting(&gstate.world);
	chunk_mesher_receive();
	world_build_chunks(&gstate.world, CHUNK_MESHER_QLENGTH, true);
	thread_msleep(2);
}
int main(int argc, char** argv) {
	if(argc < 2 || argc > 3) return 2;
	unsigned chunks = argc == 3 ? (unsigned)strtoul(argv[2], NULL, 10) : 512;
	if(!chunks || chunks > 8192 || make_dir(argv[1])) {
		fputs("fresh, nonexistent save directory required; crossings 1..8192\n", stderr);
		return 2;
	}
	rand_gen_seed(&gstate.rand_src);
	config_load_user_or_default(&gstate.config_user, "config.json", "config_pc.json", stderr);
	assert(config_set_difficulty(&gstate.config_user, 0));
	gstate.config.fov = 70;
	gstate.config.render_distance = MAX_VIEW_DISTANCE * 16.0f + 32;
	gstate.config.fog_distance = MAX_VIEW_DISTANCE * 16.0f;
	blocks_init(); items_init(); recipe_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	if(!clin_init() || !svin_init() || !chunk_mesher_init()) return 1;
	/* Bootstrap processing creates the local player and ACKs its landing. */
	gstate.world_loaded = false;
	static struct server_local server;
	const bool superflat = getenv("CW_MEM1_SUPERFLAT") != NULL;
	fprintf(stderr, "CENSUS seed=20260608 superflat=%u near_radius=%d\n",
		(unsigned)superflat, MAX_VIEW_DISTANCE);
	server_local_init(&server, false, false, false, false, false, superflat, false);
	server.far_view_distance = MAX_VIEW_DISTANCE;
	if(!server_local_start(&server)) return 1;
	string_t dir, region;
	string_init_set_str(dir, argv[1]);
	string_init_printf(region, "%s/region", argv[1]);
	assert(!make_dir(string_get_cstr(region)));
	string_clear(region);
	vec3 spawn = {0.5f, 64, 0.5f};
	const int64_t seed = 20260608;
	worldgen_find_spawn(seed, spawn);
	struct level_archive la;
	assert(level_archive_create_new(&la, dir, seed, spawn));
	level_archive_destroy(&la);
	struct server_rpc load = {.type = SRPC_LOAD_WORLD};
	string_init_set(load.payload.load_world.name, dir);
	svin_rpc_send(&load);
	/* Loading ACK depends on meshes around the installed landing camera.
	 * Moving that camera early makes presentation wait at an unstreamed
	 * target while the server correctly refuses pre-ACK movement. */
	ptime_t bootstrap = time_get();
	do {
		pump();
		if(time_diff_s(bootstrap, time_get()) > 90) {
			fputs("bootstrap timeout before input handoff\n", stderr); return 1;
		}
	} while(!gstate.world_loaded || gstate.world_switch_pending);
	spawn[0] = gstate.players[0].camera.x;
	spawn[1] = gstate.players[0].camera.y;
	spawn[2] = gstate.players[0].camera.z;
	fprintf(stderr, "BOOTSTRAP ready pose=%.2f,%.2f,%.2f sync=%u\n",
		spawn[0], spawn[1], spawn[2], gstate.players[0].player_sync.correction_seq);
	unsigned meshed = 0;
	for(unsigned step = 0; step <= chunks; step++) {
		double x = spawn[0] + step * 16.0;
		gstate.players[0].camera.x = x;
		gstate.players[0].camera.y = spawn[1];
		gstate.players[0].camera.z = spawn[2];
		struct server_rpc pos = {.type = SRPC_PLAYER_POS};
		pos.payload.player_pos.x = x;
		pos.payload.player_pos.y = spawn[1];
		pos.payload.player_pos.z = spawn[2];
		ptime_t start = time_get();
		unsigned wait_log = 0;
		bool ready = false;
		do {
			gstate.players[0].camera.x = x;
			gstate.players[0].camera.y = spawn[1];
			gstate.players[0].camera.z = spawn[2];
			pos.payload.player_pos.correction_seq = gstate.players[0].player_sync.correction_seq;
			if(gstate.players[0].local_player && svin_credit_reserve((struct server_rpc_source){0}))
				svin_credit_publish((struct server_rpc_source){0}, &pos);
			pump();
			struct chunk* c = world_find_chunk(&gstate.world,
				(w_coord_t)x, (w_coord_t)spawn[1], (w_coord_t)spawn[2]);
			ready = c && c->first_meshed && !c->mesh_in_flight && !c->rebuild_displist;
			unsigned seconds = (unsigned)time_diff_s(start, time_get());
			if(seconds / 5 > wait_log) {
				wait_log = seconds / 5;
				fprintf(stderr, "WAIT crossing=%u target=%.1f camera=%.1f loaded=%u paused=%u sync=%u credits=%u refused=%u\n",
					step, x, gstate.players[0].camera.x, (unsigned)gstate.world_loaded,
					(unsigned)gstate.paused, gstate.players[0].player_sync.correction_seq,
					svin_credit_outstanding(0), svin_motion_refused_count());
			}
			if(time_diff_s(start, time_get()) > 90) {
				fprintf(stderr, "center timeout at crossing %u; cause unknown, client=%zu\n",
					step, world_loaded_chunks(&gstate.world));
				mem1_trace_sample(step); return 1;
			}
		} while(!ready);
		meshed++;
		/* Exercise the full ring rather than outrunning every neighbour. */
		for(unsigned frame = 0; frame < 25; frame++) pump();
		if(!(step % 32) || step == chunks) {
			uint32_t owners[MEM1_OWNERS];
			mem1_owner_snapshot(owners);
			fprintf(stderr, "CENSUS crossing=%u blocks=%u meshed=%u client=%zu dropped=%u\n",
				step, step * 16, meshed, world_loaded_chunks(&gstate.world), svin_dropped_count());
			fprintf(stderr, "OWNERS chunk=%u region=%u publication=%u entity_index=%u\n",
				owners[MEM1_CHUNK], owners[MEM1_REGION], owners[MEM1_PUBLICATION], owners[MEM1_ENTITY_INDEX]);
			mem1_trace_sample(step);
		}
	}
	server_local_shutdown(&server);
	/* Stop producers before dropping client leases. Do not run clin_update
	 * after the server stops: its automatic positions would fill a dead inbox.
	 * This final sample retires the client; server-owned session state remains
	 * live until process exit and is not a whole-process leak assertion. */
	gstate.world_loaded = false;
	chunk_mesher_shutdown();
	world_unload_all(&gstate.world);
	mem1_trace_sample(chunks + 1);
	string_clear(dir);
	return 0;
}
