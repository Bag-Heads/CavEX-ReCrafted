/* EASTER-TEXTURES r2: the grass scene shared by test_seasonal_grass_flowers
 * and the parent-golden tool test_seasonal_grass_parent (built on the PARENT
 * render sources, so it may use only symbols that exist there). Include
 * after test_seasonal_leaf_lights.c (its rig: w, set_blk, clear_box,
 * mesh_scene, piston access, fnv). */
#ifndef SEASONAL_GRASS_SCENE_H
#define SEASONAL_GRASS_SCENE_H

/* A grass field on both columns (tinted / plain): open tops, one covered top
 * per column (stone above), a lone dirt and stone. */
static unsigned s_open_tops;
static void grass_scene(void) {
	uint8_t gi[CHUNK_SIZE * CHUNK_SIZE], gj[CHUNK_SIZE * CHUNK_SIZE];
	memset(gi, 77, sizeof gi);
	memset(gj, 140, sizeof gj);
	clear_box(0, 64, 0, 31, 79, 15);
	world_set_section_tint(&w, 16, 0, gi, gj);
	s_open_tops = 0;
	for(int cx = 0; cx < 2; cx++)
		for(int z = 2; z < 6; z++)
			for(int x = 2; x < 8; x++) {
				set_blk(cx * 16 + x, 66, z, BLOCK_GRASS, 0);
				set_blk(cx * 16 + x, 65, z, BLOCK_DIRT, 0);
				s_open_tops++;
			}
	for(int cx = 0; cx < 2; cx++) {
		set_blk(cx * 16 + 3, 67, 3, BLOCK_STONE, 0);
		s_open_tops--;
		set_blk(cx * 16 + 11, 66, 10, BLOCK_DIRT, 0);
		set_blk(cx * 16 + 12, 66, 10, BLOCK_STONE, 0);
	}
}

static uint64_t piston_grass(size_t* quads_out) {
	struct piston_moving_render_access acc;
	render_piston_moving_test_world_access(&w, &acc);
	set_blk(21, 70, 5, BLOCK_PISTON_MOVING, 0);
	struct piston_moving_client_entry e = {
		.x = 21, .y = 70, .z = 5,
		.state = {.stored_id = BLOCK_GRASS, .stored_meta = 0,
				  .facing = 5, .flags = PISTON_MOVING_FLAG_EXTENDING,
				  .current_progress = 0.25F, .last_progress = 0.25F}};
	struct displaylist dl;
	displaylist_init(&dl, 64, 12);
	size_t q = render_piston_moving_test_emit(&dl, &e, 0.0F, &acc, false);
	uint64_t h = fnv(fnv(FNV0, &q, sizeof q), dl.data, dl.index);
	displaylist_destroy(&dl);
	set_blk(21, 70, 5, BLOCK_AIR, 0);
	if(quads_out)
		*quads_out = q;
	return h;
}

/* The rig setup both programs share: fixture terrain, config, mesher,
 * colour maps (exactly as the leaf test's main). */
static struct thread s_grass_drain;
static void grass_rig_open(const char* fixture_name) {
	char path[256];
	test_fixture_dir(fixture_name, g_fixture, sizeof g_fixture);
#ifdef _WIN32
	_mkdir(g_fixture);
#else
	mkdir(g_fixture, 0755);
#endif
	build_synthetic_terrain();
	snprintf(path, sizeof path, "%s/terrain.png", g_fixture);
	assert(!lodepng_encode32_file(path, g_img, IMG, IMG));
	snprintf(path, sizeof path, "%s/config.json", g_fixture);
	FILE* cf = fopen(path, "wb");
	assert(cf);
	fputs("{}", cf);
	fclose(cf);
	assert(config_create(&gstate.config_user, path));
	assert(config_set_string(&gstate.config_user, "paths.texturepack", g_fixture));
	(void)build_atlas(615);
	clin_init();
	thread_create(&s_grass_drain, drain_entry, NULL, 64);
	blocks_init();
	world_create(&w);
	assert(chunk_mesher_init() && "SETUP: mesher worker did not start");
	biome_color_import(make_colormap(0x1234u), 256, 256, make_colormap(0x9876u),
					   256, 256);
}
static void grass_rig_close(void) {
	chunk_mesher_shutdown();
	g_drain_run = 0;
	thread_join(&s_grass_drain);
	free(g_atlas);
	test_fixture_dir_cleanup(g_fixture);
}

#endif
