#include "block/blocks.h"
#include "game/camera.h"
#include "game/client_display_tick.h"
#include "game/game_state.h"
#include "graphics/dynamic_texture_fx.h"
#include "lodepng/lodepng.h"
#include "network/client_interface.h"
#include "network/client_world_payload.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/texture.h"
#include "platform/time.h"
#include "world.h"
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int columns[] = {2, 1, 5, 9, 3, 6};
static unsigned allocations, uploads, matrix_changes;
static bool fail_alloc;

void* __real_mem2_alloc_strict(size_t size);
void* __wrap_mem2_alloc_strict(size_t size) {
	allocations++;
	if(fail_alloc) {
		fail_alloc = false;
		return NULL;
	}
	return __real_mem2_alloc_strict(size);
}
void __real_tex_gfx_subimage(struct tex_gfx*, int, int, int, int,
							 const uint8_t*);
void __wrap_tex_gfx_subimage(struct tex_gfx* tex, int x, int y, int w, int h,
							 const uint8_t* rgba) {
	uploads++;
	__real_tex_gfx_subimage(tex, x, y, w, h, rgba);
}
void __real_gfx_matrix_texture(bool enable, mat4 matrix);
void __wrap_gfx_matrix_texture(bool enable, mat4 matrix) {
	if(enable) {
		matrix_changes++;
		/* Production world texture transform must stop the strip scroll. */
		for(int y = 0; y < 4; y++)
			for(int x = 0; x < 4; x++)
				assert(matrix[y][x] == (x == y ? 1.0F : 0.0F));
	}
	__real_gfx_matrix_texture(enable, matrix);
}

static unsigned compare(const uint8_t expected[6][1024]) {
	unsigned errors = 0;
	for(int k = 0; k < 6; k++) {
		unsigned count = 0;
		for(int y = 0; y < 16; y++)
			for(int x = 0; x < 16; x++)
				if(memcmp(texture_anim.data
							  + ((y + 3) * texture_anim.width + columns[k] * 18
								 + x + 3)
								  * 4,
						  expected[k] + (y * 16 + x) * 4, 4))
					count++;
		printf("kind%d atlas: %u/256 mismatched pixels\n", k, count);
		errors += count;
	}
	return errors;
}

static void scaled_atlases(const uint8_t expected[6][1024]) {
	const unsigned sizes[][2]
		= {{128, 128}, {256, 256}, {512, 512}, {1024, 1024}, {384, 640}};
	for(unsigned a = 0; a < sizeof(sizes) / sizeof(sizes[0]); a++) {
		unsigned w = sizes[a][0], h = sizes[a][1];
		uint8_t* data = malloc(w * h * 4);
		assert(data);
		memset(data, 0x5a, w * h * 4);
		assert(tex_gfx_load(&texture_anim, data, w, h, TEX_FMT_RGBA32, false));
		assert(dynamic_fx_anim_init());
		dynamic_fx_anim_prepare();
		uint8_t* gpu = malloc(w * h * 4);
		assert(gpu);
		glBindTexture(GL_TEXTURE_2D, texture_anim.id);
		glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, gpu);
		assert(!memcmp(data, gpu, w * h * 4));
		for(unsigned k = 0; k < 6; k++) {
			for(unsigned y = 0; y < h; y++)
				for(unsigned x = 0; x < w; x++) {
					/* Pixel centres expressed in the 256-unit consumer atlas.
					 */
					unsigned u = (2 * x + 1) * 128 / w,
							 v = (2 * y + 1) * 128 / h;
					unsigned origin = columns[k] * 18 + 2;
					if(u < origin || u >= origin + 18 || v < 2 || v >= 20)
						continue;
					int sx = (int)u - (int)origin - 1, sy = (int)v - 3;
					if(sx < 0)
						sx = 0;
					if(sx > 15)
						sx = 15;
					if(sy < 0)
						sy = 0;
					if(sy > 15)
						sy = 15;
					assert(!memcmp(data + (y * w + x) * 4,
								   expected[k] + (sy * 16 + sx) * 4, 4));
				}
		}
		assert(data[0] == 0x5a); /* unrelated atlas / ice pixels survive */
		assert(data[((3 * h / 256) * w + 75 * w / 256) * 4] == 0x5a);
		free(gpu);
		printf("%ux%u pack override: six cells, gutters and GL bytes PASS\n", w,
			   h);
	}
}

int main(int argc, char** argv) {
	assert(argc == 2);
	setvbuf(stdout, NULL, _IONBF, 0);
	dict_entity_init(gstate.entities);
	assert(clin_init());
	world_create(&gstate.world);
	blocks_init();
	gstate.config_user.root = json_value_init_object();
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
							  "paths.texturepack", "texturepacks/beta-1.7.3");
	assert(gfx_setup());
	glfwHideWindow(glfwGetCurrentContext());
	fail_alloc = true;
	assert(!dynamic_fx_anim_init()); /* strict state OOM is explicit */
	assert(tex_init());
	/* Measure actual driver subimage, CPU mirror copy and command submission.
	 * A per-tick finish would serialize GPU work unlike the product; separately
	 * report total batch completion. Includes six clamped 18x18 cells. */
	uint8_t patch[18 * 18 * 4];
	memset(patch, 0x73, sizeof(patch));
	glFinish();
	ptime_t begin = time_get();
	for(int tick = 0; tick < 1000; tick++)
		for(int k = 0; k < 6; k++)
			tex_gfx_subimage(&texture_anim, columns[k] * 18 + 2, 2, 18, 18,
							 patch);
	ptime_t submitted = time_get();
	glFinish();
	printf("PC six-cell upload: submit %.3fus/tick, completed %.3fus/tick "
		   "(1000 ticks)\n",
		   (double)time_diff_us(begin, submitted) / 1000,
		   (double)time_diff_us(begin, time_get()) / 1000);
	assert(
		tex_init()); /* restore pack pixels after the isolated upload probe */
	/* Baseline must fail: real client ticks + real render used baked art.
	 * Tick64 is oracle index63 (registration primes tick1). */
	FILE* f = fopen(argv[1], "rb");
	assert(f);
	uint8_t expected[6][1024];
	assert(fseek(f, 63 * sizeof(expected), SEEK_SET) == 0);
	assert(fread(expected, 1, sizeof(expected), f) == sizeof(expected));
	fclose(f);
	gstate.world_loaded = false;
	for(int i = 1; i < 64; i++)
		client_display_tick();
	gstate.world.anim_timer = time_get();
	struct camera c = {0};
	world_render(&gstate.world, &c, true);
	unsigned errors = compare(expected);
	const char* capture = getenv("CW_B5_ATLAS_CAPTURE");
	if(capture) {
		uint8_t* gpu = malloc(texture_anim.width * texture_anim.height * 4);
		assert(gpu);
		glBindTexture(GL_TEXTURE_2D, texture_anim.id);
		glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, gpu);
		assert(lodepng_encode32_file(capture, gpu, texture_anim.width,
									 texture_anim.height)
			   == 0);
		free(gpu);
	}
	assert(matrix_changes > 0);
	unsigned before = uploads, alloc_before = allocations;
	/* Backend and live updater share a TU, so a linker upload wrapper alone
	 * cannot prove suppression. An unwanted upload would replace this marker
	 * in the real backend's CPU mirror. Restore it before comparing pixels. */
	size_t probe = (3 * texture_anim.width + columns[0] * 18 + 3) * 4;
	uint8_t saved = texture_anim.data[probe];
	texture_anim.data[probe] ^= 0xff;
	world_render(&gstate.world, &c, true);
	assert(texture_anim.data[probe] == (uint8_t)(saved ^ 0xff));
	texture_anim.data[probe] = saved;
	assert(uploads == before && allocations == alloc_before);
	assert(!compare(expected));
	/* Pack reload invalidates upload tags, preserving simulation and clock. */
	assert(tex_init());
	dynamic_fx_anim_prepare();
	errors += compare(expected);
	/* Independent live payloads, with slot1 primary, must still tick once. */
	assert(clin_world_payloads_set_enabled(true));
	for(unsigned slot = 0; slot < 2; slot++)
		clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
										   .payload.world_reset
										   = {.dimension = slot ? -1 : 0,
											  .local_entity = 77,
											  .world_index = slot,
											  .world_generation = 100 + slot}});
	assert(clin_world_payload_primary_slot() == 1);
	unsigned slots[2], n = clin_world_live_slots(slots);
	assert(n == 2);
	for(unsigned i = 0; i < n; i++) {
		struct clin_view_world scope;
		assert(clin_world_slot_enter(slots[i], &scope));
		client_display_tick();
		clin_world_view_leave(&scope);
	}
	f = fopen(argv[1], "rb");
	assert(f);
	assert(fseek(f, 64 * sizeof(expected), SEEK_SET) == 0);
	assert(fread(expected, 1, sizeof(expected), f) == sizeof(expected));
	fclose(f);
	dynamic_fx_anim_prepare();
	errors += compare(expected);
	/* Failure during reload cannot allocate a MEM1 fallback or reset fields. */
	fail_alloc = true;
	assert(!dynamic_fx_anim_init());
	assert(dynamic_fx_anim_init());
	dynamic_fx_anim_prepare();
	errors += compare(expected);
	struct block_data lava = {.type = BLOCK_LAVA_STILL};
	struct block_info info = {.block = &lava};
	assert(blocks[BLOCK_LAVA_STILL]->getTextureIndex(&info, SIDE_TOP)
		   == TEXTURE_INDEX(2, 0));
	assert(blocks[BLOCK_LAVA_STILL]->getTextureIndex(&info, SIDE_FRONT)
		   == TEXTURE_INDEX(9, 0));
	scaled_atlases(expected);
	/* Return to the standard 256 atlas before timing. */
	uint8_t* standard = calloc(256 * 256, 4);
	assert(standard);
	assert(
		tex_gfx_load(&texture_anim, standard, 256, 256, TEX_FMT_RGBA32, false));
	assert(dynamic_fx_anim_init());
	dynamic_fx_anim_prepare();
	/* Full live generation + scale mapping + upload path. */
	glFinish();
	begin = time_get();
	alloc_before = allocations;
	for(int tick = 0; tick < 1000; tick++) {
		dynamic_fx_anim_tick();
		dynamic_fx_anim_prepare();
	}
	submitted = time_get();
	glFinish();
	assert(allocations == alloc_before);
	printf("PC integrated generation+patch+upload: submit %.3fus/tick, "
		   "completed %.3fus/tick\n",
		   (double)time_diff_us(begin, submitted) / 1000,
		   (double)time_diff_us(begin, time_get()) / 1000);
	puts("Registration/catchup, split primary1, reload/OOM, fixed draw cells, "
		 "no hot allocations PASS");
	return errors ? 1 : 0;
}
