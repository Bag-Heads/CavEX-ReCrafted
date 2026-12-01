/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-CODE GATE (r2): the seasonal looks never change the world's rules.
 *
 * Part 1 -- simulation + save bytes WITH THE PRODUCTION RENDERER RUNNING.
 * One deterministic local-authority session (server_local, real level.dat,
 * seed 4242, noon so zombies and skeletons burn, Easy so hostiles live) with
 * a fixed cast spawned at fixed spots: zombies, skeletons, zombie pigmen, a
 * MOUNTED spider jockey (entity_monster_mount_jockey, the production mount),
 * and non-eligible mobs. Every arm runs in its own child process with a real
 * hidden GL context (gfx_setup, CAVEWII_HEADLESS=1), the real bundled pack
 * loaded by the production tex_init -- which is where the production code
 * reads "debug.seasonal_force_date" (and the clock) and decides the season
 * -- and, after EVERY server update, the production entity renderer
 * (e->render == entity_monster.c entity_render, including the seasonal head
 * choice and the worn-block head draw) run over every live entity, before the
 * tick's state is recorded:
 *     0 none     force 0615 (out of season)   -- the reference
 *     1 control  force 0615 again             -- proves the rig repeats
 *     2 hallow   force 1031                   -- heads really drawn (counted)
 *     3 xmas     force 1215                   -- the December tex_init path
 *   (SEASONAL-ALWAYS-ON, maintainer 2026-11-25: no Off switch; "none" is an
 *   out-of-season forced date, the normal look.)
 *   SEASONAL-EASTER-LOGOS: every Holy Week / Easter class, through the
 *   clock seam with a complete 2026 date (Easter 2026 = Apr 5), force 0:
 *     4 palm 03-29, 5 monwed 03-31, 6 thu 04-02, 7 fri 04-03, 8 sat 04-04,
 *     9 easter 04-09 (bundled pack), 10 easter_isa 04-05 (Isabella II pack),
 *     11 none_isa (Isabella II, force 0615 over an Easter Sunday clock)
 * Recorded at every tick: world time, the world RNG seed, the TOTAL number of
 * rand_gen draws on every random_gen stream (util.c test-pool counter, so a
 * renderer that drew from ANY stream fails), the player, every resident
 * column's planes, and every live entity's saved + live state field by field
 * (incl. the jockey mount links); at each barrier the whole save directory
 * (every file, every byte, the publication stamp pinned). Arms 1..3 must equal
 * arm 0 everywhere.
 *
 * Part 1b -- PARENT GOLDEN. The same session digest (all ticks, observations
 * 0..3, plus the save-directory digests) was produced by THIS test built
 * against the parent tree e3466bf2b (SEASONAL_GATE_PARENT: the pre-seasonal
 * renderer/texture/util sources, no seasonal calls) and is pinned below. Every
 * arm must also equal it, so a season-INDEPENDENT rule change in this commit
 * fails too. A moved golden is a STOP, never a recapture (unless a reviewed
 * Bucket A change moves it on purpose, with the parent build rerun).
 *
 * Part 2 -- source allowlist. Only the files listed in kAllowed may mention
 * the seasonal module anywhere under source/; inside entity_monster.c (server
 * tick + client renderer in one file) only inside entity_render.
 *
 * "perf" mode: a matched scene (50 zombies, same ids, same poses, one GL
 * context) drawn by the production renderer with the season Off vs forced
 * 1031; prints PC wall-clock ms/frame including glFinish. A PC number, not a
 * Wii measurement. */
#include "support/g9_save_io_rig.h"
#include "support/test_fixture_dir.h"
#include "support/test_source_path.h"

#include "block/blocks.h"
#include "config.h"
#include "entity/combat.h"
#include "entity/entity.h"
#include "entity/entity_monster.h"
#include "entity/monsters_object.h"
#include "game/difficulty.h"
#include "game/game_state.h"
#include "graphics/render_entity.h"
#ifndef SEASONAL_GATE_PARENT
#include "game/seasonal.h"
#include "graphics/texture_atlas.h" /* live switch hold + EASTER-TEXTURES tex_atlas_grass_lights */
#endif
#include "item/inventory.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/entity_archive.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/server_world.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/mem2.h"
#include "platform/texture.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "util.h"
#include "world.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <inttypes.h>
#include <m-lib/m-string.h>
#include <zlib.h>

#define CLOCK_STAMP 0x5F5E1234u
#define ARMS 21
#define MAX_BARRIERS 4
#define SESSION_TICKS 900

/* ---- the parent golden: test_seasonal_gate_parent `golden`, built with the
 * parent e3466bf2b versions of entity_monster.c, render_entity.c/.h,
 * screen_title.c, texture.c/.h, texture_cache.c, util.c/.h checked out
 * (2026-11-24, PC MinGW 15.2, merge/seasonal-r2-parent-golden.txt) ---- */
#define GOLDEN_TICKS UINT64_C(0x983f4898ebf01ab3)
#define GOLDEN_BARRIER0 UINT64_C(0xf6a5fc8ffe87e105)
#define GOLDEN_BARRIER1 UINT64_C(0x39910f70625b24c1)
#define GOLDEN_BARRIER2 UINT64_C(0x837de8a0db965004)

static const char* const ARM_NAME[ARMS] = {
	"none", "control", "hallow", "xmas", "palm", "monwed",
	"thu", "fri", "sat", "easter", "easter_isa", "none_isa",
	/* r2 (Astra r1): every class on Isabella II too, and live switches */
	"hallow_isa", "xmas_isa", "palm_isa", "monwed_isa", "thu_isa", "fri_isa",
	"sat_isa", "switch_a", "switch_b"};
static const int ARM_FORCE[ARMS] = {615, 615, 1031, 1215, 0, 0, 0, 0, 0, 0, 0, 615,
									0, 0, 0, 0, 0, 0, 0, 0, 0};
/* SEASONAL-EASTER-LOGOS arms: a complete clock date (MMDD of 2026; 0 = the
 * real clock) and the pack; the expected season / day class. */
static const int ARM_CLOCK_MMDD[ARMS] = {0, 0, 0, 0, 329, 331, 402, 403, 404, 409, 405, 405,
										 1031, 1215, 329, 331, 402, 403, 404, 405, 1215};
static const char* const ARM_PACK[ARMS] = {
	"assets", "assets", "assets", "assets", "assets", "assets", "assets",
	"assets", "assets", "assets", "packs/isabella-ii", "packs/isabella-ii",
	"packs/isabella-ii", "packs/isabella-ii", "packs/isabella-ii", "packs/isabella-ii",
	"packs/isabella-ii", "packs/isabella-ii", "packs/isabella-ii", "assets",
	"packs/isabella-ii"};
static const int ARM_SEASON[ARMS] = {0, 0, 1, 2, 3, 3, 3, 3, 3, 4, 4, 0,
									 1, 2, 3, 3, 3, 3, 3, 4, 2};
static const int ARM_CLASS[ARMS] = {0, 0, 7, 8, 1, 2, 3, 4, 5, 6, 6, 0,
									7, 8, 1, 2, 3, 4, 5, 6, 8};
/* r2: LIVE pack / season switches inside the running session (the in-game
 * Apply path: tex_atlas_leaf_lights_hold around a production tex_init,
 * texture reload only), at ticks 300 and 600: {pack, clock MMDD}. */
#define SWITCHES 2
static const struct {
	const char* pack;
	int mmdd;
} ARM_SWITCH[ARMS][SWITCHES] = {
	[19] = {{"packs/isabella-ii", 404}, {"assets", 1215}},
	[20] = {{"assets", 1031}, {"packs/isabella-ii", 329}},
};
#ifndef SEASONAL_GATE_PARENT
static struct tm s_arm_tm;
static time_t arm_clock(void) {
	return (time_t)1;
}
static struct tm* arm_localtime(const time_t* t) {
	(void)t;
	return &s_arm_tm;
}
#endif

static unsigned failures;
static void check(bool cond, const char* label) {
	if(!cond) {
		printf("FAIL: %s\n", label);
		failures++;
	}
}

struct arm_record {
	size_t barriers;
	uint64_t observations[SESSION_TICKS][5]; /* [4] = rand_gen draw count */
	struct g9io_snap snap[MAX_BARRIERS];
	char label[MAX_BARRIERS][48];
	uint32_t live_mobs_max;
	uint32_t entity_renders;
	uint32_t heads_drawn;
	uint32_t burning_mob_ticks;
	uint32_t item_entities_max;
	uint32_t jockey_ticks; /* ticks the skeleton was still riding the spider */
	int season;
	int day_class;
	unsigned switches_done; /* r2: live switches performed (season changed) */
	uint64_t packets;		/* r2: digest of every server -> client RPC */
	uint32_t packet_count;
	unsigned tiles_applied, whole_applied; /* EASTER-TEXTURES: the arm's load */
	int grass_lights;
};
static struct arm_record* s_rec;
static const char* s_root;

static void barrier(const char* label) {
	struct arm_record* r = s_rec;
	assert(r->barriers < MAX_BARRIERS);
	size_t k = r->barriers++;
	snprintf(r->label[k], sizeof r->label[k], "%s", label);
	g9io_snap_take(&r->snap[k], s_root);
}

/* ---- the client side: real GL + the production pack load + renderer ---- */
static mat4 s_view;
static void client_open(int arm) {
#ifdef _WIN32
	_putenv("CAVEWII_HEADLESS=1");
#else
	setenv("CAVEWII_HEADLESS", "1", 1);
#endif
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	JSON_Object* o = json_value_get_object(gstate.config_user.root);
	/* The bundled pack, from the source root (its bundled-only sheets are
	 * resolved relative to the working directory, as in the game). Fixture
	 * save dirs are absolute, so the chdir moves nothing else. */
	char root[1024];
	test_source_path_at(root, sizeof root, __FILE__, "assets", 0);
	*strrchr(root, '/') = 0;
	assert(chdir(root) == 0);
	json_object_dotset_string(o, "paths.texturepack", ARM_PACK[arm]);
#ifndef SEASONAL_GATE_PARENT
	if(ARM_CLOCK_MMDD[arm]) {
		memset(&s_arm_tm, 0, sizeof s_arm_tm);
		s_arm_tm.tm_year = 2026 - 1900;
		s_arm_tm.tm_mon = ARM_CLOCK_MMDD[arm] / 100 - 1;
		s_arm_tm.tm_mday = ARM_CLOCK_MMDD[arm] % 100;
		s_arm_tm.tm_hour = 12;
		seasonal_test_set_clock(arm_clock);
		seasonal_test_set_localtime(arm_localtime);
	}
#endif
	json_object_dotset_number(o, "debug.seasonal_force_date", ARM_FORCE[arm]);
	assert(gfx_setup());
	glfwHideWindow(glfwGetCurrentContext());
	assert(tex_init()); /* production: reads the season, builds the atlas */
	render_entity_init();
	gfx_update_light(0.5F, 0.0F, 0.0F, world_dimension_light(&gstate.world));
	vec3 eye = {8.5F, 90.0F, -6.0F}, target = {8.5F, 70.0F, 8.5F};
	glm_lookat(eye, target, (vec3) {0, 1, 0}, s_view);
}
static void client_render_all(struct server_local* s) {
	mat4 projection;
	glm_perspective(glm_rad(70), (float)gfx_width() / gfx_height(), .1F, 200,
					projection);
	gfx_mode_world();
	gfx_clear_buffers(40, 40, 48);
	gfx_matrix_projection(projection, true);
	gfx_matrix_modelview(s_view);
	dict_entity_it_t ei;
	for(dict_entity_it(ei, s->entities); !dict_entity_end_p(ei);
		dict_entity_next(ei)) {
		struct entity* e = dict_entity_ref(ei)->value;
		if(e->type == ENTITY_MONSTER && e->render) {
			e->render(e, s_view, 0.5F); /* entity_monster.c entity_render */
			s_rec->entity_renders++;
		}
	}
	glFinish();
}

static struct server_local SS;
static struct entity* spawn_at(struct server_local* s, int x, int z, int id) {
	uint8_t y = 0;
	assert(server_world_get_height(&s->worlds[0], x, z, &y));
	struct entity* e = server_local_spawn_monster(
		(vec3) {(float)x, (float)y, (float)z}, id, s);
	assert(e);
	return e;
}
static void session_open(struct server_local* s, bool perf_cast) {
	clin_test_set_block_pack(false);
	memset(s, 0, sizeof *s);
	server_local_test_create_without_thread(s, false, false, false, false,
											false, true, false);
	string_t level;
	string_init_set_str(level, s_root);
	assert(level_archive_create_new(&s->level, level, 4242, (vec3) {8, 4, 8}));
	string_set(s->level_name, level);
	assert(server_world_create_with_populate_scratch(
		&s->worlds[0], level, WORLD_DIM_OVERWORLD, 4242, true,
		s->world_populate_scratch));
	string_clear(level);
	s->worlds[0].local = s;
	s->worlds[0].session = s;
	s->scheduled_tick_budget = 128;
	s->rand_src.seed = 0x5EA5u;
	s->world_time = 6000; /* noon: the undead burn in the sun, as in Beta */
	server_local_skylight_recompute(s);
	const int pr = MAX_VIEW_DISTANCE;
	for(int cx = -pr; cx <= pr; cx++)
		for(int cz = -pr; cz <= pr; cz++) {
			struct server_chunk* c = NULL;
			bool done = false;
			for(unsigned n = 0; n < 1000 && !done; n++) {
				server_world_begin_update(&s->worlds[0]);
				done = server_world_ensure_populated(&s->worlds[0], s, cx, cz, &c);
			}
			assert(done);
		}
	uint8_t hh = 0;
	assert(server_world_get_height(&s->worlds[0], 8, 8, &hh));
	s->player.has_pos = true;
	s->player.finished_loading = true;
	s->player.x = 8.5;
	s->player.y = hh + (double)PLAYER_EYE_HEIGHT;
	s->player.z = 8.5;
	s->player.health = MAX_PLAYER_HEALTH;
	s->player.oxygen = MAX_OXYGEN;
	s->render_demo_mob = -1;
	s->autosave_ticks = 200;
	s->autosave_timer = 0;
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_IGNORE);
	/* SEASON-RPC-DIGEST: the far ring's per-tick generation budget is wall
	 * clock (server_local.c, time_diff_ms(far_gen_start) >= FAR_GEN_BUDGET_MS
	 * after each far send). The arms run as separate processes, so under load
	 * one arm CAN stop a tick's far sends earlier than another: the same
	 * packet headers in a different order, a different packet digest,
	 * identical simulation and saves (shown with an injected clock skew; the
	 * one CI failure of this check was not traced, FLAKES.md keeps it open).
	 * Lift that budget as the other golden fixtures do
	 * (test_world_context_equiv, test_skylight_tick_golden, ...): the far
	 * sends are then bounded by their count budget alone. (The one-per-update
	 * replay seam does not apply here: it is off for the default
	 * far_lod_terrain_only skin.) */
	s->far_gen_budget_ms = INT_MAX;
	server_local_test_set_near_send_minimum(server_local_test_chunk_send_batch());
	server_local_test_set_last_played(INT64_C(1791532400000));
	server_local_request_difficulty(1); /* Easy: hostiles live, burn, fight */

	if(perf_cast) {
		for(int k = 0; k < 50; k++)
			spawn_at(s, 1 + (k % 10) * 2, 1 + (k / 10) * 3, MONSTER_ZOMBIE);
		return;
	}
	/* Every eligible type several times (consecutive ids, so some draw a
	 * head and some do not), plus non-eligible mobs. */
	static const int cast[] = {
		MONSTER_ZOMBIE, MONSTER_SKELETON, MONSTER_PIG_ZOMBIE, MONSTER_ZOMBIE,
		MONSTER_SKELETON, MONSTER_PIG_ZOMBIE, MONSTER_ZOMBIE, MONSTER_SKELETON,
		MONSTER_ZOMBIE, MONSTER_SKELETON, MONSTER_CREEPER, MONSTER_SPIDER,
		MONSTER_PIG, MONSTER_COW,
	};
	for(size_t k = 0; k < sizeof cast / sizeof cast[0]; k++)
		spawn_at(s, 2 + (int)(k % 5) * 3, 2 + (int)(k / 5) * 4, cast[k]);
	/* A spider jockey, mounted by the production mount (Beta
	 * SpawnerAnimals.creatureSpecificInit + Entity.mountEntity). */
	struct entity* spider = spawn_at(s, 12, 14, MONSTER_SPIDER);
	struct entity* rider = spawn_at(s, 12, 14, MONSTER_SKELETON);
	entity_monster_mount_jockey(spider, rider);
	assert(rider->data.monster.jockey_mount_id == spider->id);
}
static void session_close(struct server_local* s) {
	server_world_destroy(&s->worlds[0]);
	level_archive_destroy(&s->level);
	server_world_populate_scratch_destroy(s->world_populate_scratch);
	inventory_destroy(&s->player.inventory, &s->player);
	dict_entity_clear(s->entities);
	dict_autosave_saved_clear(s->autosave_saved_this_epoch);
	for(unsigned k = 0; k < SERVER_LOCAL_WORLD_SLOTS; k++)
		dict_autosave_saved_clear(s->autosave_saved_this_epoch_w[k]);
	string_clear(s->level_name);
	if(s->residency)
		mem2_free(s->residency);
	server_world_test_set_gen_elapsed_mode(SERVER_WORLD_TEST_GEN_ELAPSED_NORMAL);
	server_local_test_set_near_send_minimum(0);
	server_local_test_set_last_played(0);
}

static void session_observe(struct server_local* s, unsigned tick) {
	uint64_t* h = s_rec->observations[tick];
	for(unsigned k = 0; k < 5; k++)
		h[k] = G9IO_FNV_BASIS;
#define OBS(k, v) h[k] = g9io_fnv(h[k], &(v), sizeof(v))
	OBS(0, s->world_time); OBS(0, s->rand_src.seed);
	OBS(0, s->player.health); OBS(0, s->player.x); OBS(0, s->player.y);
	OBS(0, s->player.z);
#ifndef SEASONAL_GATE_PARENT
	OBS(4, rand_test_draws);
#endif
	struct server_world* w = &s->worlds[0];
	dict_server_chunks_it_t it;
	for(dict_server_chunks_it(it, w->chunks); !dict_server_chunks_end_p(it);
		dict_server_chunks_next(it)) {
		struct server_chunk* c = &dict_server_chunks_ref(it)->value;
		OBS(1, dict_server_chunks_ref(it)->key);
		uint32_t crc = crc32(0, c->ids, 32768);
		crc = crc32(crc, c->metadata, 16384);
		crc = crc32(crc, c->lighting_sky, 16384);
		crc = crc32(crc, c->lighting_torch, 16384);
		crc = crc32(crc, c->heightmap, 256);
		OBS(1, crc); OBS(1, c->populated);
	}
	uint32_t mobs = 0, items_now = 0;
	dict_entity_it_t ei;
	for(dict_entity_it(ei, s->entities); !dict_entity_end_p(ei);
		dict_entity_next(ei)) {
		struct entity* e = dict_entity_ref(ei)->value;
		OBS(2, dict_entity_ref(ei)->key); OBS(2, e->type); OBS(2, e->pos);
		OBS(2, e->on_ground); OBS(2, e->health); OBS(2, e->delay_destroy);
		struct archived_entity a;
		memset(&a, 0, sizeof a);
		server_local_test_archive_entity(e, &a);
		/* Field by field: padding / union tails of the struct are not world
		 * state (they were NOT repeatable run to run in r1). */
		OBS(3, a.kind); OBS(3, a.source_id); OBS(3, a.pos); OBS(3, a.vel);
		OBS(3, a.pos_d); OBS(3, a.vel_d); OBS(3, a.has_pos_d); OBS(3, a.has_vel_d);
		OBS(3, a.orient); OBS(3, a.on_ground); OBS(3, a.fire); OBS(3, a.air);
		OBS(3, a.health); OBS(3, a.fall_distance);
		if(a.kind == ARCHIVED_ENTITY_MONSTER && a.fire > 0)
			s_rec->burning_mob_ticks++;
		if(a.kind == ARCHIVED_ENTITY_ITEM)
			items_now++;
		if(a.kind == ARCHIVED_ENTITY_MONSTER) {
			const struct archived_monster_state* m = &a.data.monster;
			OBS(3, m->monster_id); OBS(3, m->anger); OBS(3, m->charged);
			OBS(3, m->ai_state); OBS(3, m->ai_timer); OBS(3, m->direction);
			OBS(3, m->direction_time); OBS(3, m->body_yaw); OBS(3, m->head_yaw);
			OBS(3, m->fuse); OBS(3, m->attack_time); OBS(3, m->fire_time);
			OBS(3, m->hurt_time); OBS(3, m->knockback_time); OBS(3, m->aggro_time);
			OBS(3, m->air); OBS(3, m->entity_age); OBS(3, m->death_time);
			OBS(3, m->death_loot_dropped); OBS(3, m->jump_delay);
			/* live state the renderer could reach */
			OBS(3, e->data.monster.jockey_mount_id);
			OBS(3, e->data.monster.jockey_rider_id);
			OBS(3, e->data.monster.frame);
			OBS(3, e->data.monster.limb_swing);
			OBS(3, e->data.monster.windup_cue);
			if(e->data.monster.jockey_mount_id != UINT32_MAX)
				s_rec->jockey_ticks++;
		} else if(a.kind == ARCHIVED_ENTITY_ITEM) {
			const struct archived_item_state* itm = &a.data.item;
			OBS(3, itm->item.id); OBS(3, itm->item.durability);
			OBS(3, itm->item.count); OBS(3, itm->age);
		}
		if(e->type == ENTITY_MONSTER)
			mobs++;
	}
	if(mobs > s_rec->live_mobs_max)
		s_rec->live_mobs_max = mobs;
	if(items_now > s_rec->item_entities_max)
		s_rec->item_entities_max = items_now;
#undef OBS
}

#ifndef SEASONAL_GATE_PARENT
static int s_arm = -1;
/* r2: an in-game texture Apply to another pack / date mid-session. */
static void live_switch(int k) {
	if(s_arm < 0 || !ARM_SWITCH[s_arm][k].pack)
		return;
	JSON_Object* o = json_value_get_object(gstate.config_user.root);
	json_object_dotset_string(o, "paths.texturepack", ARM_SWITCH[s_arm][k].pack);
	s_arm_tm.tm_mon = ARM_SWITCH[s_arm][k].mmdd / 100 - 1;
	s_arm_tm.tm_mday = ARM_SWITCH[s_arm][k].mmdd % 100;
	int before = (int)seasonal_current_day_class();
	tex_atlas_leaf_lights_hold(true);
	bool ok = tex_init();
	tex_atlas_leaf_lights_hold(false);
	check(ok, "live switch tex_init");
	if((int)seasonal_current_day_class() != before)
		s_rec->switches_done++;
}
#endif

static void run_session(void) {
	struct server_local* s = &SS;
	session_open(s, false);
	for(int t = 0; t < SESSION_TICKS; t++) {
		s->player.health = MAX_PLAYER_HEALTH;
		server_local_test_update_once(s);
		clin_drain_discard();
		client_render_all(s); /* the production renderer, every tick */
#ifndef SEASONAL_GATE_PARENT
		if(t == 300 || t == 600)
			live_switch(t == 300 ? 0 : 1);
#endif
		if(t == 450) {
			check(server_local_test_checkpoint_live_world(s, "seasonal_mid"),
				  "mid-run checkpoint");
			barrier("mid-run checkpoint");
		}
		session_observe(s, (unsigned)t);
	}
	check(server_local_test_checkpoint_live_world(s, "seasonal_exit"),
		  "exit checkpoint");
	barrier("exit checkpoint");
	session_close(s);
	barrier("world + level destroyed");
}

/* An ABSOLUTE fixture dir under the starting directory: client_open then
 * chdirs to the source root for the bundled pack. */
static void arm_dir(int arm, char* root, size_t n) {
	char id[96], rel[160], cwd[512];
	snprintf(id, sizeof id, "test_seasonal_no_rule_change_%s", ARM_NAME[arm]);
	test_fixture_dir(id, rel, sizeof rel);
	assert(getcwd(cwd, sizeof cwd));
	snprintf(root, n, "%s/%s", cwd, rel);
	for(char* p = root; *p; p++)
		if(*p == 92) /* backslash */
			*p = '/';
	test_fixture_rm_rf(root);
	G9IO_MKDIR(root);
}

static void run_arm(int arm, struct arm_record* rec) {
	static char root[700];
	arm_dir(arm, root, sizeof root);
	s_root = root;
	s_rec = rec;
	memset(rec, 0, sizeof(*rec));
	client_open(arm);
#ifndef SEASONAL_GATE_PARENT
	s_arm = arm;
	rec->season = (int)seasonal_current();
	rec->day_class = (int)seasonal_current_day_class();
	rec->tiles_applied = tex_seasonal_stats()->tiles_applied;
	rec->whole_applied = tex_seasonal_stats()->whole_applied;
	rec->grass_lights = tex_atlas_grass_lights();
	uint32_t heads0 = render_entity_seasonal_heads_drawn();
#endif
	region_archive_test_clock(CLOCK_STAMP);
	run_session();
	region_archive_test_clock(0);
#ifndef SEASONAL_GATE_PARENT
	rec->heads_drawn = render_entity_seasonal_heads_drawn() - heads0;
#endif
	if(!getenv("SEASONAL_KEEP"))
		test_fixture_dir_cleanup(root);
}

/* perf: the matched 50-zombie scene, ms/frame incl. glFinish. */
static int run_perf(int arm) {
	static char root[700];
	static struct arm_record rec;
	arm_dir(arm, root, sizeof root);
	s_root = root;
	s_rec = &rec;
	client_open(arm);
	struct server_local* s = &SS;
	session_open(s, true);
	server_local_test_update_once(s); /* settle once; no further ticks */
	clin_drain_discard();
	const int WARM = 30, FRAMES = 300;
	for(int f = 0; f < WARM; f++)
		client_render_all(s);
#ifndef SEASONAL_GATE_PARENT
	uint32_t heads0 = render_entity_seasonal_heads_drawn();
#endif
	ptime_t t0 = time_get();
	for(int f = 0; f < FRAMES; f++)
		client_render_all(s);
	ptime_t t1 = time_get();
	unsigned heads = 0;
#ifndef SEASONAL_GATE_PARENT
	heads = render_entity_seasonal_heads_drawn() - heads0;
#endif
	printf("PERF %s: 50 zombies, %d frames, %.3f ms/frame (PC GL incl. glFinish), "
		   "%.1f heads/frame\n",
		   ARM_NAME[arm], FRAMES, time_diff_s(t0, t1) * 1000.0F / FRAMES,
		   (double)heads / FRAMES);
	session_close(s);
	test_fixture_dir_cleanup(root);
	return 0;
}

static void compare(const struct arm_record* ref, const struct arm_record* x,
					int arm) {
	check(ref->barriers == x->barriers, "same barrier count");
	for(unsigned t = 0; t < SESSION_TICKS; t++)
		for(unsigned k = 0; k < 5; k++)
			if(ref->observations[t][k] != x->observations[t][k]) {
				printf("  %s: tick %u observation %u: %016" PRIx64 " / %016" PRIx64 "\n",
					   ARM_NAME[arm], t, k, ref->observations[t][k],
					   x->observations[t][k]);
				check(false, k == 4 ? "identical rand_gen draw count at every tick"
									: "identical simulation at every tick");
				return;
			}
	for(size_t k = 0; k < ref->barriers && k < x->barriers; k++) {
		char label[96];
		snprintf(label, sizeof label, "%s @ %s", ARM_NAME[arm], ref->label[k]);
		bool bytes = g9io_snap_equal(&ref->snap[k], &x->snap[k], label);
		printf("  barrier %zu %-26s %-8s: %zu files digest %016" PRIx64 " %s\n",
			   k, ref->label[k], ARM_NAME[arm], x->snap[k].n,
			   g9io_snap_digest(&x->snap[k]), bytes ? "EQUAL" : "DIFFERENT");
		check(bytes, "save directory bytes identical");
	}
}

/* The parent-comparable digest: observations 0..3 of every tick. */
static uint64_t ticks_digest(const struct arm_record* r) {
	uint64_t h = G9IO_FNV_BASIS;
	for(unsigned t = 0; t < SESSION_TICKS; t++)
		h = g9io_fnv(h, r->observations[t], 4 * sizeof(uint64_t));
	return h;
}

static const char* s_self;
static bool record_write(const struct arm_record* r, const char* path) {
	FILE* f = fopen(path, "wb");
	if(!f)
		return false;
	bool ok = fwrite(r, sizeof *r, 1, f) == 1;
	return !fclose(f) && ok;
}
static bool record_read(struct arm_record* r, const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	bool ok = fread(r, sizeof *r, 1, f) == 1 && r->barriers <= MAX_BARRIERS;
	fclose(f);
	return ok;
}
static bool run_child(const char* mode, int arm, const char* path) {
	char cmd[1400];
#ifdef _WIN32
	snprintf(cmd, sizeof cmd, "\"\"%s\" %s %d %s\"", s_self, mode, arm, path);
#else
	snprintf(cmd, sizeof cmd, "\"%s\" %s %d %s", s_self, mode, arm, path);
#endif
	return system(cmd) == 0;
}

/* ---- part 2: the source allowlist ---- */
static const char* const kAllowed[] = {
	"source/game/seasonal.c", "source/game/seasonal.h",
	"source/game/seasonal_logo_anim.c", "source/game/seasonal_logo_anim.h",
	"source/entity/entity_monster.c", /* entity_render only, checked below */
	"source/graphics/render_entity.c", "source/graphics/render_entity.h",
	"source/game/gui/screen_title.c",
	"source/platform/texture.c", "source/platform/texture.h",
	"source/platform/texture_cache.c",
};
static char* slurp(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* buf = malloc((size_t)n + 1);
	size_t got = fread(buf, 1, (size_t)n, f);
	buf[got] = 0;
	fclose(f);
	return buf;
}
/* Any use of the seasonal module's names (functions, header, enum values,
 * macros). Case-sensitive tokens, so Beta's own BIOME_SEASONAL_FOREST (and
 * the word in prose) is not a hit. */
static bool mentions_seasonal(const char* text) {
	static const char* const tokens[] = {
		"seasonal_", "seasonal.h", "SEASON_NONE", "SEASON_HALLOWEEN",
		"SEASON_CHRISTMAS", "SEASONAL_HEAD", "SEASONAL_CHEST",
		"SEASON_HOLYWEEK", "SEASON_EASTER", "SEASONAL_DAY", "SEASONAL_LOGO",
		"render_entity_set_seasonal_head", "tex_seasonal_",
	};
	for(size_t k = 0; k < sizeof tokens / sizeof tokens[0]; k++)
		if(strstr(text, tokens[k]))
			return true;
	return false;
}
static unsigned scanned;
static void scan_tree(const char* abs, const char* rel) {
	DIR* d = opendir(abs);
	if(!d)
		return;
	struct dirent* de;
	while((de = readdir(d))) {
		if(de->d_name[0] == '.')
			continue;
		char a[1024], r[512];
		snprintf(a, sizeof a, "%s/%s", abs, de->d_name);
		snprintf(r, sizeof r, "%s/%s", rel, de->d_name);
		struct stat st;
		if(stat(a, &st) != 0)
			continue;
		if(S_ISDIR(st.st_mode)) {
			scan_tree(a, r);
			continue;
		}
		size_t n = strlen(de->d_name);
		if(n < 3 || (strcmp(de->d_name + n - 2, ".c")
					 && strcmp(de->d_name + n - 2, ".h")
					 && (n < 5 || strcmp(de->d_name + n - 4, ".inc"))))
			continue;
		char* text = slurp(a);
		if(!text)
			continue;
		scanned++;
		/* SEASONAL-ALWAYS-ON (maintainer 2026-11-25): no player switch; the
		 * removed config key is read nowhere in the product. */
		if(strstr(text, "seasonal.auto")) {
			printf("  %s still reads the removed seasonal.auto key\n", r);
			check(false, "no source file reads seasonal.auto (always on)");
		}
		if(mentions_seasonal(text)) {
			bool ok = false;
			for(size_t k = 0; k < sizeof kAllowed / sizeof kAllowed[0]; k++)
				if(!strcmp(r, kAllowed[k]))
					ok = true;
			if(!ok) {
				printf("  %s mentions the seasonal module (not allowlisted)\n", r);
				check(false, "only allowlisted files mention seasonal");
			}
		}
		free(text);
	}
	closedir(d);
}
static void source_scan(void) {
	char src[1024];
	test_source_path_at(src, sizeof src, __FILE__, "source", 0);
	scan_tree(src, "source");
	printf("  source allowlist scan: %u files\n", scanned);
	check(scanned > 400, "the scan really walked the whole source tree");
	char path[1024];
	test_source_path_at(path, sizeof path, __FILE__,
						"source/entity/entity_monster.c", 0);
	char* em = slurp(path);
	check(em != NULL, "entity_monster.c readable");
	if(em) {
		char* start = strstr(em, "static void entity_render(struct entity* e");
		char* end = start ? strstr(start, "\n}\n") : NULL;
		if(!end && start)
			end = strstr(start, "\r\n}\r\n");
		check(start && end, "entity_render found");
		unsigned inside = 0, outside = 0;
		for(char* p = strstr(em, "seasonal_"); p; p = strstr(p + 1, "seasonal_")) {
			if(start && end && p > start && p < end)
				inside++;
			else
				outside++;
		}
		printf("  entity_monster.c: %u seasonal_ uses inside entity_render, %u outside\n",
			   inside, outside);
		check(inside > 0, "the head is wired in the renderer");
		check(outside == 0, "no seasonal_ use outside the client renderer");
		free(em);
	}
}

/* r2: every server -> client RPC the session emits (type, world index and
 * generation, in order) folds into the arm's packet digest before it is
 * discarded, so a season that changed what the server SENDS would show. */
static void session_discard(const struct client_rpc* call, void* arg) {
	(void)arg;
	if(call && s_rec) {
		uint32_t f[3] = {(uint32_t)call->type, call->world_index, call->world_generation};
		uint64_t h = s_rec->packets ? s_rec->packets : UINT64_C(1469598103934665603);
		for(size_t b = 0; b < sizeof f; b++)
			h = (h ^ ((const uint8_t*)f)[b]) * UINT64_C(1099511628211);
		s_rec->packets = h;
		s_rec->packet_count++;
	}
	clin_drain_discard();
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(clin_init());
	assert(svin_init());
	clin_test_set_rpc_observer(session_discard, NULL);
	blocks_init();
	items_init();
	s_self = argv[0];
	if(argc > 3 && !strcmp(argv[1], "arm")) {
		struct arm_record* rec = calloc(1, sizeof *rec);
		assert(rec);
		int arm = atoi(argv[2]);
		assert(arm >= 0 && arm < ARMS);
		run_arm(arm, rec);
		bool ok = record_write(rec, argv[3]);
		free(rec);
		return ok && !failures ? 0 : 1;
	}
	if(argc > 2 && !strcmp(argv[1], "perfarm"))
		return run_perf(atoi(argv[2]));
	if(argc > 1 && !strcmp(argv[1], "perf")) {
		bool a = run_child("perfarm", 0, "-"), b = run_child("perfarm", 2, "-");
		return a && b ? 0 : 1;
	}
	bool golden = argc > 1 && !strcmp(argv[1], "golden");

#ifndef SEASONAL_GATE_PARENT
	if(!golden)
		source_scan();
#endif

	struct arm_record* rec[ARMS] = {0};
	int arms = golden ? 1 : ARMS;
	for(int arm = 0; arm < arms; arm++) {
		rec[arm] = calloc(1, sizeof *rec[arm]);
		assert(rec[arm]);
		/* absolute: the child chdirs to the source root */
		char path[600], cwd[512];
		assert(getcwd(cwd, sizeof cwd));
		snprintf(path, sizeof path, "%s/seasonal_arm%d_%ld.bin", cwd, arm,
				 (long)TEST_FIXTURE_GETPID());
		check(run_child("arm", arm, path), "arm child succeeded");
		bool read = record_read(rec[arm], path);
		check(read, "arm record read back");
		remove(path);
		if(!read)
			return 1;
		printf("  arm %-8s: season %d, mob renders %u, heads drawn %u, max live "
			   "mobs %u, jockey-mounted ticks %u, burning mob-ticks %u, max "
			   "dropped items %u, final rand_gen draws digest %016" PRIx64 "\n",
			   ARM_NAME[arm], rec[arm]->season, rec[arm]->entity_renders,
			   rec[arm]->heads_drawn, rec[arm]->live_mobs_max,
			   rec[arm]->jockey_ticks, rec[arm]->burning_mob_ticks,
			   rec[arm]->item_entities_max,
			   rec[arm]->observations[SESSION_TICKS - 1][4]);
	}
	if(golden) {
		printf("GOLDEN ticks 0x%016" PRIx64 " barrier0 0x%016" PRIx64
			   " barrier1 0x%016" PRIx64 " barrier2 0x%016" PRIx64 "\n",
			   ticks_digest(rec[0]), g9io_snap_digest(&rec[0]->snap[0]),
			   g9io_snap_digest(&rec[0]->snap[1]), g9io_snap_digest(&rec[0]->snap[2]));
		free(rec[0]);
		return failures ? 1 : 0;
	}

	/* The arms really exercised what they claim. */
	check(rec[0]->live_mobs_max >= 10, "the cast is alive in the reference");
	check(rec[0]->entity_renders > 10000, "the production renderer ran every tick");
	check(rec[0]->jockey_ticks > 0, "the spider jockey was mounted");
	check(rec[0]->burning_mob_ticks > 0, "undead really burned in the sun");
	check(rec[0]->item_entities_max > 0, "mobs really died and dropped loot");
	check(rec[0]->season == 0 && rec[1]->season == 0, "Off arms: no season");
	check(rec[2]->season == 1, "1031 arm: Halloween in force (production tex_init)");
	check(rec[3]->season == 2, "1215 arm: Christmas in force (production tex_init)");
	check(rec[0]->heads_drawn == 0 && rec[1]->heads_drawn == 0
			  && rec[3]->heads_drawn == 0,
		  "no head drawn outside Halloween");
	for(int arm = 4; arm < ARMS; arm++) {
		char label[120];
		snprintf(label, sizeof label,
				 "%s arm: season %d, day class %d in force (production tex_init)",
				 ARM_NAME[arm], ARM_SEASON[arm], ARM_CLASS[arm]);
		check(rec[arm]->season == ARM_SEASON[arm]
				  && rec[arm]->day_class == ARM_CLASS[arm],
			  label);
		/* heads only where Halloween is in force at some tick (hallow_isa;
		 * switch_b switches to 1031 at tick 300) */
		bool halloween = ARM_SEASON[arm] == 1
			|| (ARM_SWITCH[arm][0].pack && ARM_SWITCH[arm][0].mmdd / 100 == 10)
			|| (ARM_SWITCH[arm][1].pack && ARM_SWITCH[arm][1].mmdd / 100 == 10);
		check(halloween ? rec[arm]->heads_drawn > 0 : rec[arm]->heads_drawn == 0,
			  "heads drawn exactly when Halloween is in force");
		/* EASTER-TEXTURES: the arms really loaded their window's textures */
		if(ARM_SEASON[arm] == 3)
			check(rec[arm]->tiles_applied == 2 && !rec[arm]->grass_lights,
				  "Holy Week arm: palm door + bun only, no flowers");
		if(ARM_SEASON[arm] == 4)
			check(rec[arm]->tiles_applied == 13 && rec[arm]->whole_applied >= 5
					  && rec[arm]->grass_lights,
				  "Easter arm: the full set (13 tiles, sun/mob/kz/logo), grass flowers on");
		printf("  arm %-10s: tiles %u, whole %u, grass flowers %d\n", ARM_NAME[arm],
			   rec[arm]->tiles_applied, rec[arm]->whole_applied, rec[arm]->grass_lights);
	}
	check(rec[2]->heads_drawn > 0, "Halloween arm: the renderer drew heads");
	for(int arm = 1; arm < ARMS; arm++)
		compare(rec[0], rec[arm], arm);
	/* r2: live switches really happened; the server -> client RPC stream
	 * (types, order, world generations) is the same in every arm */
	check(rec[19]->switches_done == 2 && rec[20]->switches_done == 2,
		  "switch arms: both live pack/season switches changed the day class");
	for(int arm = 0; arm < ARMS; arm++) {
		printf("  arm %-10s: packets %u digest %016" PRIx64 ", live switches %u\n",
			   ARM_NAME[arm], rec[arm]->packet_count, rec[arm]->packets,
			   rec[arm]->switches_done);
		check(rec[arm]->packets == rec[0]->packets
				  && rec[arm]->packet_count == rec[0]->packet_count && rec[0]->packet_count > 0,
			  "identical server -> client RPC stream in every arm");
	}

	/* Part 1b: every arm == the parent build. */
	for(int arm = 0; arm < ARMS; arm++) {
		uint64_t t = ticks_digest(rec[arm]);
		uint64_t b0 = g9io_snap_digest(&rec[arm]->snap[0]);
		uint64_t b1 = g9io_snap_digest(&rec[arm]->snap[1]);
		uint64_t b2 = g9io_snap_digest(&rec[arm]->snap[2]);
		bool same = t == GOLDEN_TICKS && b0 == GOLDEN_BARRIER0
			&& b1 == GOLDEN_BARRIER1 && b2 == GOLDEN_BARRIER2;
		printf("  arm %-8s vs parent e3466bf2b golden: ticks %016" PRIx64
			   " saves %016" PRIx64 "/%016" PRIx64 "/%016" PRIx64 " %s\n",
			   ARM_NAME[arm], t, b0, b1, b2, same ? "EQUAL" : "DIFFERENT");
		check(same, "identical to the parent (pre-seasonal) build");
	}
	for(int arm = 0; arm < ARMS; arm++)
		free(rec[arm]);

	if(failures) {
		printf("test_seasonal_no_rule_change: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_no_rule_change: PASS\n");
	return 0;
}
