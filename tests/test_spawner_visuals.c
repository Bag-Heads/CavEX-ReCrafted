/* VISUALS-1b: real client tick, NBT -> TE -> RPC -> world store, GL model path.
 * Goldens from Beta TileEntityMobSpawner, TileEntityMobSpawnerRenderer,
 * EntityFX/EntitySmokeFX/EntityFlameFX (RetroMCP b1.7.3). */
#include "block/blocks.h"
#include "entity/monsters_object.h"
#include "game/client_display_tick.h"
#include "game/client_spawner.h"
#include "game/game_state.h"
#include "graphics/render_entity.h"
#include "item/items.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "network/inventory_logic.h"
#include "network/server_local_state.h"
#include "network/server_spawner.h"
#include "network/server_transfer.h"
#include "network/tile_entities_nbt.h"
#include "parson/parson.h"
#include "particle.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "network/server_local.h"
#include "support/test_fixture_dir.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
static struct server_local server;
static void near(double a, double b) {
	assert(fabs(a - b) < .00002);
}
static void particle_checks(void) {
	float r[3] = {.125F, .5F, .875F};
	vec3 p;
	client_spawner_particle_pos(-4, 64, 12, r, false, p);
	near(p[0], -3.875);
	near(p[1], 64.5);
	near(p[2], 12.875);
	client_spawner_particle_pos(-4, 64, 12, r, true, p);
	near(p[0], -4.25);
	near(p[1], 64.5);
	near(p[2], 13.25);
	struct particle a, b;
	assert(particle_test_get(0, &a) && particle_test_get(1, &b));
	assert(a.spawner_fx == 1 && b.spawner_fx == 2
		   && !memcmp(a.pos, b.pos, sizeof(vec3)));
	assert(a.pos[0] >= 0 && a.pos[0] < 1 && a.pos[1] >= 64 && a.pos[1] < 65
		   && a.pos[2] >= 0 && a.pos[2] < 1);
	assert(a.size >= .075F && a.size < .15F && b.size >= .1F && b.size < .2F);
	assert(a.lifetime >= 8 && a.lifetime <= 40 && b.lifetime >= 12
		   && b.lifetime <= 44);
	assert(a.r < 77 && a.r == a.g && a.g == a.b && b.r == 255);
	/* Flame noClip: its first step is still inside the cage, yet must move. */
	particle_update();
	struct particle moved;
	assert(particle_test_get(1, &moved));
	for(int k = 0; k < 3; k++) {
		near(moved.pos[k], b.pos[k] + b.vel[k]);
		near(moved.vel[k], b.vel[k] * .96F);
	}
	puts("PASS exact pair/origin/range/constructor and flame noClip");
}
static void tick_checks(void) {
	const struct client_spawner* s
		= client_spawner_find(&gstate.world, 0, 64, 0);
	assert(s);
	assert(!strcmp(s->mob_id, "Pig") && s->delay == 20);
	near(s->yaw, (double)(1000.0F / 220.0F));
	double before = s->yaw;
	gstate.players[0].camera.z = 16.5F;
	particle_clear_all();
	client_display_tick();
	assert(particle_test_count() == 0);
	near(s->yaw, before);
	near(s->previous_yaw, before);
	gstate.players[0].camera.z = 16.49F;
	client_display_tick();
	assert(particle_test_count() == 2);
	assert(s->delay == 20);
	gstate.players[0].camera.z = 4.5F;
	struct client_spawner* m = (struct client_spawner*)s;
	m->yaw = 359.0;
	client_spawner_tick(&gstate.world);
	near(s->previous_yaw, -1.0);
	near(s->yaw, 359.0 + (double)(1000.0F / 220.0F) - 360.0);
	mat4 matrix;
	struct client_spawner pose = {.x = 0, .y = 64, .z = 0};
	client_spawner_matrix(&pose, 0, matrix);
	/* T(.5,64,.5) T(0,.4,0) Rx(-30) T(0,-.4,0) S(7/16). */
	near(matrix[3][0], .5);
	near(matrix[3][1], 64.4 - .4 * cos(M_PI / 6));
	near(matrix[3][2], .7);
	near(glm_vec3_norm(matrix[0]), 7.0 / 16);
	near(matrix[1][2], -7.0 / 32);
	puts("PASS online constant20, strict16-block activation, wrapping and Beta "
		 "matrix/no bob");
}
static void remote_player_checks(void) {
	struct entity friend = {0};
	entity_remote_player(900, &friend, &gstate.world, "Friend");
	dict_entity_set_at(gstate.entities, 900, &friend);
	gstate.players[0].camera.z = 128.5F;
	friend.pos[0] = .5F;
	friend.pos[1] = 64.5F;
	friend.pos[2] = 16.5F;
	particle_clear_all();
	client_spawner_tick(&gstate.world);
	assert(particle_test_count() == 0);
	friend.pos[2] = 16.49F;
	client_spawner_tick(&gstate.world);
	assert(particle_test_count() == 2);
	particle_clear_all();
	struct world other = {0};
	entity_bind_world(&friend, &other);
	client_spawner_tick(&gstate.world);
	assert(particle_test_count() == 0);
	dict_entity_erase(gstate.entities, 900);
	gstate.players[0].camera.z = 4.5F;
	puts("PASS remote friend strict16 activation and wrong-world exclusion");
}
static void local_nbt(void) {
	world_unload_all(&gstate.world);
	particle_clear_all();
	gstate.remote_session = false;
	assert(clin_world_payloads_set_enabled(true));
	assert(server_local_te_tables_init_heap(&server));
	for(unsigned slot = 0; slot < 2; slot++) {
		server.worlds[slot].session = &server;
		server.worlds[slot].world_index = slot;
		server.worlds[slot].generation = 100 + slot;
		clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
										   .payload.world_reset
										   = {.dimension = slot ? -1 : 0,
											  .local_entity = 77 + slot,
											  .world_index = slot,
											  .world_generation = 100 + slot}});
		struct clin_world_payload payload;
		assert(clin_world_payload_of_slot(slot, &payload));
		world_set_block(payload.terrain, 0, 64, 0,
						(struct block_data) {.type = BLOCK_MOB_SPAWNER}, false);
		struct te_spawner te = {.x = 0, .y = 64, .z = 0, .delay = 45};
		strcpy(te.mob_id, slot ? "Skeleton" : "Zombie");
		struct chunk_tile_entities in = {.n_spawner = 1, .spawners = &te},
								   parsed = {0};
		void* arena = NULL;
		struct nbt_list* list = tile_entities_build(&in, 0, 0, &arena);
		assert(list);
		nbt_node node = {
			.type = TAG_LIST, .name = "TileEntities", .payload.tag_list = list};
		assert(tile_entities_parse(&node, 0, 0, &parsed));
		struct te_store store = server_world_tile_store(&server.worlds[slot]);
		assert(te_store_insert(&store, &parsed));
		tile_entities_parse_free(&parsed);
		tile_entities_build_free(arena);
		struct client_rpc rpc;
		server_spawner_visual_rpc(&server.worlds[slot], 0, 64, 0, 0, &rpc);
		assert(rpc.type == CRPC_SPAWNER && rpc.world_index == slot
			   && rpc.world_generation == 100 + slot);
		clin_process(&rpc);
		const struct client_spawner* s
			= client_spawner_find(payload.terrain, 0, 64, 0);
		assert(s && s->local && s->delay == 45
			   && !strcmp(s->mob_id, slot ? "Skeleton" : "Zombie"));
		rpc.world_generation--;
		strcpy(rpc.payload.spawner.mob_id, "Spider");
		clin_process(&rpc);
		assert(strcmp(s->mob_id,
					  "Spider")); /* stale generation must be rejected */
	}
	assert(gfx_setup());
	glfwHideWindow(glfwGetCurrentContext());
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
							  "paths.texturepack", "texturepacks/beta-1.7.3");
	assert(tex_init());
	render_entity_init();
	gfx_mode_world();
	struct camera camera = {.x = .5F, .y = 64.5F, .z = 4.5F};
	glm_mat4_identity(camera.view);
	for(unsigned slot = 0; slot < 2; slot++) {
		struct clin_world_payload payload;
		assert(clin_world_payload_of_slot(slot, &payload));
		client_spawner_render(payload.terrain, &camera, .5F);
		const struct entity* e
			= client_spawner_cached_model(slot ? "Skeleton" : "Zombie");
		assert(e
			   && e->data.monster.id
				   == (slot ? MONSTER_SKELETON : MONSTER_ZOMBIE)
			   && e->world == payload.terrain);
		size_t bytes = client_spawner_model_bytes();
		client_spawner_render(payload.terrain, &camera, .5F);
		assert(bytes == client_spawner_model_bytes());
	}
	puts("PASS actual NBT-selected model draw and per-type cache reuse");
	struct clin_world_payload models_world;
	assert(clin_world_payload_of_slot(0, &models_world));
	const char* odd[] = {"Arrow", "Snowball", "PrimedTnt", "Minecart",
						 "Boat", "Monster"};
	for(size_t i = 0; i < sizeof(odd) / sizeof(*odd); i++) {
		client_spawner_apply(models_world.terrain, 0, 64, 0, odd[i], 20, 0);
		client_spawner_render(models_world.terrain, &camera, .5F);
		const struct entity* e = client_spawner_cached_model(odd[i]);
		assert(e && e->world == models_world.terrain);
		if(!strcmp(odd[i], "PrimedTnt"))
			assert(e->data.primed_tnt.fuse == 0);
		if(!strcmp(odd[i], "Monster")) {
			assert(e->type == ENTITY_REMOTE_PLAYER);
			assert(e->data.remote_player.username[0] == '\0');
			assert(!e->data.remote_player.has_held_item);
			for(unsigned slot = 0; slot < 4; slot++)
				assert(e->data.remote_player.armor_id[slot] == 0);
		}
	}
	/* EntityList has no mappings for Egg/Fireball or arbitrary strings.
	 * b4968f5 EntityLiving.java:5 is abstract: EntityList.java:19-31 catches
	 * the failed "Mob" construction and returns null, so Beta draws nothing. */
	const char* missing[] = {"NotAnEntity", "Egg",		"Fireball",	  "pig", "",
							 "Item",		"Painting", "FallingSand", "Mob"};
	size_t bytes = client_spawner_model_bytes();
	for(size_t i = 0; i < sizeof(missing) / sizeof(*missing); i++) {
		client_spawner_apply(models_world.terrain, 0, 64, 0, missing[i], 20, 0);
		client_spawner_render(models_world.terrain, &camera, .5F);
		assert(!client_spawner_cached_model(missing[i]));
	}
	assert(bytes == client_spawner_model_bytes());
	puts("PASS mapped odd EntityIds and unknown-ID null renderer");

	struct clin_world_payload p0, p1;
	assert(clin_world_payload_of_slot(0, &p0)
		   && clin_world_payload_of_slot(1, &p1));
	struct active_spawner* a = &server.active_spawners[0];
	*a = (struct active_spawner) {.used = true,
								  .world_slot = 1,
								  .world_generation = 101,
								  .x = 0,
								  .y = 64,
								  .z = 0,
								  .delay = 17};
	struct client_rpc rpc;
	server_spawner_visual_rpc(&server.worlds[1], 0, 64, 0, 2, &rpc);
	assert(rpc.payload.spawner.delay == 340);
	particle_system_set_camera(p1.particles, (vec3) {.5F, 64.5F, 4.5F});
	clin_process(&rpc);
	assert(particle_system_count(p1.particles) == 80
		   && particle_system_count(p0.particles) == 0);
	struct particle_system* old = particle_system_select(p1.particles);
	for(size_t i = 0; i < 80; i += 2) {
		struct particle q, f;
		assert(particle_test_get(i, &q) && particle_test_get(i + 1, &f));
		assert(!memcmp(q.pos, f.pos, sizeof(vec3)));
		assert(q.pos[0] >= -.5F && q.pos[0] < 1.5F && q.pos[1] >= 63.5F
			   && q.pos[1] < 65.5F);
	}
	particle_system_clear(p1.particles);
	assert(clin_world_payload_bind_view(1, 1));
	struct camera saved_camera[2]
		= {gstate.players[0].camera, gstate.players[1].camera};
	struct entity* saved_player[2]
		= {gstate.players[0].local_player, gstate.players[1].local_player};
	for(unsigned v = 0; v < 2; v++) {
		gstate.players[v].local_player = NULL;
		gstate.players[v].camera
			= (struct camera) {.x = .5F, .y = 64.5F, .z = v ? 4.5F : 128.5F};
	}
	particle_system_set_camera(p1.particles, (vec3) {.5F, 64.5F, 128.5F});
	client_spawner_tick(p1.terrain);
	printf("guest-only spawner activation particles=%zu expected=2\n",
		   particle_system_count(p1.particles));
	assert(particle_system_count(p1.particles) == 2);
	particle_system_clear(p1.particles);
	gstate.players[1].camera.z = 128.5F;
	client_spawner_tick(p1.terrain);
	assert(particle_system_count(p1.particles) == 0);
	for(unsigned v = 0; v < 2; v++) {
		gstate.players[v].camera = saved_camera[v];
		gstate.players[v].local_player = saved_player[v];
	}
	puts("PASS same-world guest-only activation beyond primary camera cull");
	particle_system_select(old);
	/* Bulk online install discovers a default Pig, refresh keeps phase, removal
	 * retires. */
	static uint8_t ids[32768], nibbles[16384], height[256], grass[256];
	ids[64] = BLOCK_MOB_SPAWNER;
	gstate.remote_session = true;
	assert(world_build_full_section(p0.terrain, 0, 0, ids, nibbles, nibbles,
									nibbles, height, grass, grass));
	const struct client_spawner* keep
		= client_spawner_find(p0.terrain, 0, 64, 0);
	assert(keep);
	((struct client_spawner*)keep)->yaw = 123;
	assert(world_build_full_section(p0.terrain, 0, 0, ids, nibbles, nibbles,
									nibbles, height, grass, grass));
	assert(client_spawner_find(p0.terrain, 0, 64, 0)->yaw == 123);
	ids[64] = 0;
	assert(world_build_full_section(p0.terrain, 0, 0, ids, nibbles, nibbles,
									nibbles, height, grass, grass));
	assert(!p0.terrain->spawners);
	ids[64] = BLOCK_MOB_SPAWNER;
	assert(world_build_full_section(p0.terrain, 0, 0, ids, nibbles, nibbles,
									nibbles, height, grass, grass));
	assert(!strcmp(p0.terrain->spawners->mob_id, "Pig"));
	world_set_block(p0.terrain, 0, 64, 0,
					(struct block_data) {.type = BLOCK_AIR}, false);
	assert(!p0.terrain->spawners);
	assert(p1.terrain->spawners);
	world_unload_section(p1.terrain, 0, 0);
	assert(!p1.terrain->spawners);
	puts("PASS real NBT/store/publisher/RPC, stale generation, two-world "
		 "burst80, bulk refresh/removal/unload");
}
static int drain_spawner_publication(bool apply) {
	int count = 0;
	bool flushed;
	do {
		flushed = clin_rpc_flush_pending();
		struct client_rpc rpc;
		while(clin_test_inbox_pop(&rpc, NULL)) {
			if(rpc.type == CRPC_SPAWNER)
				count++;
			if(apply && (rpc.type == CRPC_CHUNK || rpc.type == CRPC_SPAWNER))
				clin_process(&rpc);
			else
				clin_test_rpc_release(&rpc);
		}
	} while(!flushed);
	return count;
}
static void full_spawner_queue(void) {
	clin_test_set_pending_capacity(1);
	struct client_rpc dummy = {.type = CRPC_HUD_MESSAGE};
	int filled = 0;
	while(clin_try_rpc_send(&dummy))
		filled++;
	assert(filled > 0);
	clin_rpc_send(&dummy); /* fill the pending ring as well as the inbox */
}
static void publication_paths(struct server_local* b,
							  struct server_chunk* chunk) {
	struct server_world* w = &b->worlds[0];
	/* Tracker publication must carry the post-decrement delay in ticks. */
	b->player.has_pos = b->player.finished_loading = true;
	b->player.health = MAX_PLAYER_HEALTH;
	b->player.x = 12.5;
	b->player.y = 21.62;
	b->player.z = 8.5;
	b->active_spawners[0]
		= (struct active_spawner) {.used = true,
								   .world_slot = 0,
								   .world_generation = w->generation,
								   .x = 8,
								   .y = 20,
								   .z = 8,
								   .delay = 18};
	assert(server_local_test_tick_spawners(b) == 1);
	struct client_rpc rpc;
	int trackers = 0;
	bool flushed;
	do {
		flushed = clin_rpc_flush_pending();
		while(clin_test_inbox_pop(&rpc, NULL)) {
			if(rpc.type == CRPC_SPAWNER) {
				assert(rpc.payload.spawner.delay == 340);
				assert(!strcmp(rpc.payload.spawner.mob_id, "Zombie"));
				trackers++;
			}
			clin_test_rpc_release(&rpc);
		}
	} while(!flushed);
	assert(trackers == 1);
	puts("PASS real tracker send delay=17*20");
	/* Build the refused-spawn fixture before deliberately filling transport. */
	for(int x = 2; x < 15; x++)
		for(int z = 2; z < 15; z++)
			for(int y = 18; y < 24; y++)
				if(x != 8 || y != 20 || z != 8)
					(void)server_world_set_block_silent(
						w, x, y, z, (struct block_data) {.type = BLOCK_STONE});
	drain_spawner_publication(false);
	full_spawner_queue();
	clin_test_set_rpc_exhaustion_timeout_ms(25);
	ptime_t start = time_get();
	assert(server_local_test_tick_spawners(b) == 1);
	assert(!clin_server_publication_stopped());
	assert(time_diff_s(start, time_get()) < .5F);
	/* All-refused fire branch must also drop the post-fire snapshot. */
	b->active_spawners[0].delay = 0;
	assert(server_local_test_tick_spawners(b) == 1);
	assert(!clin_server_publication_stopped());
	assert(drain_spawner_publication(false) == 0);
	clin_test_set_pending_capacity(0);
	clin_test_set_rpc_exhaustion_timeout_ms(0);
	assert(server_local_try_send_w(
		w, (struct client_rpc) {.type = CRPC_HUD_MESSAGE}));
	clin_drain_discard();
	assert(server_world_checkpoint_chunks(w));
	puts("PASS full inbox+ring: both tracker branches return, publication and "
		 "checkpoint continue");

	/* Run the actual near-send update; no direct snapshot helper call. */
	b->player.finished_loading = false; /* stream-only update */
	w->local = b;
	b->render_demo_mob = -1;
	chunk->populated = true;
	chunk->sent = false;
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
									   .payload.world_reset
									   = {.dimension = 0,
										  .local_entity = 77,
										  .world_index = 0,
										  .world_generation = w->generation}});
	for(int i = 0; i < 8 && !chunk->sent; i++) {
		server_local_test_update_once(b);
		chunk = dict_server_chunks_get(w->chunks, S_CHUNK_ID(0,0));
		assert(chunk);
		drain_spawner_publication(true);
	}
	struct clin_world_payload payload;
	assert(clin_world_payload_of_slot(0, &payload));
	const struct client_spawner* cage
		= client_spawner_find(payload.terrain, 8, 20, 8);
	assert(chunk->sent && cage && !strcmp(cage->mob_id, "Zombie"));
	puts("PASS real near column -> client Zombie EntityId");

	assert(spawner_te_upsert_w(w, 9, 20, 8, "Skeleton"));
	(void)server_world_set_block_silent(
		w, 9, 20, 8, (struct block_data) {.type = BLOCK_MOB_SPAWNER});
	clin_drain_discard();
	world_unload_section(payload.terrain, 0, 0);
	chunk->sent = false;
	chunk->a2w_pub_stage = 0;
	chunk->a2w_sign_cursor = 0;
	chunk->a2w_spawner_cursor = 0;
	chunk->a2w_entity_after_id = 0;
	struct client_rpc dummy = {.type = CRPC_HUD_MESSAGE};
	while(clin_rpc_headroom(3))
		assert(clin_try_rpc_send(&dummy));
	assert(!server_transfer_test_spawner_column(b, w, chunk, 0, 0));
	assert(drain_spawner_publication(true) == 1); /* terrain + first spawner */
	int old_sign_rows = b->te_rows[TE_KIND_SIGN];
	b->te_rows[TE_KIND_SIGN]
		= old_sign_rows / 2; /* capacity changes during stall */
	assert(server_transfer_test_spawner_column(b, w, chunk, 0, 0));
	assert(drain_spawner_publication(true) == 1);
	b->te_rows[TE_KIND_SIGN] = old_sign_rows;
	cage = client_spawner_find(payload.terrain, 8, 20, 8);
	assert(cage && !strcmp(cage->mob_id, "Zombie"));
	cage = client_spawner_find(payload.terrain, 9, 20, 8);
	assert(cage && !strcmp(cage->mob_id, "Skeleton"));
	puts("PASS actual transfer publisher resumes after sign shrink without "
		 "skipping spawners");
	struct server_local* owner = w->session;
	w->session = NULL;
	server_spawner_visual_rpc(w, 8, 20, 8, 0, &rpc);
	assert(!strcmp(rpc.payload.spawner.mob_id, "Zombie"));
	w->session = owner;
	puts("PASS sessionless archive-bound snapshot");
}
static void burst_publication(void) {
	/* Real successful member path -> queue; no particle-event stub. */
	static struct server_local b;
	char dir[128];
	test_fixture_dir("spawner_visual_burst", dir, sizeof(dir));
	MKDIR(dir);
	string_t name;
	string_init_set_str(name, dir);
	server_world_create(&b.worlds[0], name, WORLD_DIM_OVERWORLD, 4242, false);
	string_clear(name);
	b.worlds[0].session = &b;
	/* local_nbt left client payload generations 100/101 alive. */
	b.worlds[0].generation = 200;
	dict_entity_init(b.entities);
	assert(server_local_te_tables_init_heap(&b));
	b.rand_src.seed = 0x51A7E5EDu;
	struct server_chunk* chunk = NULL;
	assert(server_world_load_chunk(&b.worlds[0], 0, 0, &chunk));
	for(int x = 1; x < 16; x++)
		for(int z = 1; z < 16; z++)
			for(int y = 18; y < 25; y++)
				(void)server_world_set_block_silent(
					&b.worlds[0], x, y, z,
					(struct block_data) {.type
										 = y == 18 ? BLOCK_STONE : BLOCK_AIR});
	assert(spawner_te_upsert_w(&b.worlds[0], 8, 20, 8, "Zombie"));
	assert(server_world_set_block_silent(
		&b.worlds[0], 8, 20, 8,
		(struct block_data) {.type = BLOCK_MOB_SPAWNER}));
	/* World setup may leave deferred records beyond the inbox. */
	drain_spawner_publication(false);
	assert(clin_rpc_headroom(5));
	bool fired = server_local_test_spawner_fire(&b, 8, 20, 8, MONSTER_ZOMBIE);
	assert(fired);
	struct client_rpc rpc;
	uint64_t generation;
	int bursts = 0, mobs = 0;
	bool flushed;
	do {
		flushed = clin_rpc_flush_pending();
		while(clin_test_inbox_pop(&rpc, &generation)) {
			if(rpc.type == CRPC_SPAWNER) {
				assert(!strcmp(rpc.payload.spawner.mob_id, "Zombie"));
				assert(rpc.world_generation == b.worlds[0].generation);
				bursts += rpc.payload.spawner.bursts;
			}
			if(rpc.type == CRPC_SPAWN_MONSTER)
				mobs++;
			clin_test_rpc_release(&rpc);
		}
	} while(!flushed);
	printf("burst queue: bursts=%d spawn messages=%d entities=%zu stopped=%d "
		   "live=%d\n",
		   bursts, mobs, dict_entity_size(b.entities),
		   clin_server_publication_stopped(),
		   server_local_world_live(&b.worlds[0]));
	assert(bursts > 0 && bursts <= 4 && bursts == mobs);
	printf("PASS real successful spawn publication: members=%d -> pairs=%d\n",
		   mobs, 20 * bursts);
	/* Four authoritative member messages fill the remaining pending ring;
	 * the following cosmetic burst must be dropped without token waiting. */
	dict_entity_it_t it;
	for(dict_entity_it(it, b.entities); !dict_entity_end_p(it);
		dict_entity_next(it))
		free(dict_entity_ref(it)->value);
	dict_entity_reset(b.entities);
	b.rand_src.seed = 0x51A7E5EDu;
	clin_test_set_pending_capacity(4);
	clin_test_set_rpc_exhaustion_timeout_ms(25);
	struct client_rpc dummy = {.type = CRPC_HUD_MESSAGE};
	while(clin_try_rpc_send(&dummy)) { }
	assert(server_local_test_spawner_fire(&b, 8, 20, 8, MONSTER_ZOMBIE));
	assert(!clin_server_publication_stopped());
	assert(dict_entity_size(b.entities) == 4);
	assert(drain_spawner_publication(false) == 0);
	clin_test_set_pending_capacity(0);
	clin_test_set_rpc_exhaustion_timeout_ms(0);
	puts("PASS successful burst drops cosmetic send behind four authoritative "
		 "members in full ring");
	publication_paths(&b, chunk);
	test_fixture_dir_cleanup(dir);
}
int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	dict_entity_init(gstate.entities);
	assert(clin_init());
	blocks_init();
	items_init();
	world_create(&gstate.world);
	particle_init();
	gstate.config_user.root = json_value_init_object();
	gstate.world_loaded = true;
	gstate.remote_session = true;
	gstate.players[0].camera.x = .5F;
	gstate.players[0].camera.y = 64.5F;
	gstate.players[0].camera.z = 4.5F;
	particle_set_camera((vec3) {.5F, 64.5F, 4.5F});
	world_set_block(&gstate.world, 0, 64, 0,
					(struct block_data) {.type = BLOCK_MOB_SPAWNER}, false);
	client_display_tick();
	printf("spawner ordinary tick particles=%zu expected=2\n",
		   particle_test_count());
	assert(particle_test_count() == 2);
	particle_checks();
	tick_checks();
	remote_player_checks();
	local_nbt();
	burst_publication();
	printf("sizeof client_spawner=%zu particle=%zu world=%zu entity=%zu\n",
		   sizeof(struct client_spawner), sizeof(struct particle),
		   sizeof(struct world), sizeof(struct entity));
	puts("PASS spawner visuals");
	return 0;
}
