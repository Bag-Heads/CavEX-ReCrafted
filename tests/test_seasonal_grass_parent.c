/*
	EASTER-TEXTURES r2 (Astra r1): the PARENT goldens for
	test_seasonal_grass_flowers' grass scene. Never a ctest
	(EXCLUDE_FROM_ALL): build this target with the PARENT render sources
	checked out (e9394cdc3 / 8dc288f80: chunk_mesher.c, render_piston_moving.c,
	texture_atlas.c/.h, texture.c/.h, block_grass.c, particle.c) and run it;
	it prints the Off grass mesh and piston-moving grass digests, which
	test_seasonal_grass_flowers pins (GOLD_GRASS_MESH, GOLD_PISTON_GRASS).
	It uses only symbols that exist at the parent.
*/
#define main leaf_lights_suite_main
#include "test_seasonal_leaf_lights.c"
#undef main
#include "support/seasonal_grass_scene.h"

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	grass_rig_open("test_seasonal_grass_parent");
	(void)build_atlas(615);
	grass_scene();
	struct mesh_sum g = mesh_scene();
	size_t q = 0;
	uint64_t p = piston_grass(&q);
	printf("GOLDEN grass_mesh 0x%016llxull piston_grass 0x%016llxull (quads %zu, open tops %u, "
		   "verts %zu tinted %zu)\n",
		   (unsigned long long)g.all, (unsigned long long)p, q, s_open_tops, g.verts,
		   g.verts_tinted);
	grass_rig_close();
	(void)leaf_lights_suite_main;
	return 0;
}
