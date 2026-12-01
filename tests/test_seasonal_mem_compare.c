/*
	SEASONAL-OVERLAY-GEN round 2: the PARENT-vs-TIP memory measurement.

	Uses only APIs that exist at the parent (67e2aad27), so the SAME file is
	built against the parent sources and against the tip, and both binaries
	run the same loads of the shipped packs (read-only in the source tree,
	argv[1]; pack.cache off): Earth & Ash and Isabella II at Off (0615),
	Christmas (1215) and Halloween (1031). malloc/calloc/realloc/free are
	wrapped (-Wl,--wrap): per load it prints the live-byte PEAK over the
	tex_init entry level (transient) and the RESIDUE after it (resident),
	the uploaded slot bytes and the wall time. The lead's merge note compares
	the two runs line by line (merge/SEASONGEN-A-RESULT.md, Round 2).
	Always exits 0 unless a load fails: it is a measurement, the ceilings
	are checked in the result note and by test_seasonal_real_packs.
*/
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define CHDIR(p) _chdir(p)
#else
#include <unistd.h>
#define CHDIR(p) chdir(p)
#endif

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include "config.h"
#include "game/game_state.h"
#include "platform/texture.h"
#include "platform/texture_cache.h"

void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);

#define TBL_SIZE (1u << 20)
static void* s_ptr[TBL_SIZE];
static size_t s_size[TBL_SIZE];
#define TOMB ((void*)1)
static size_t s_live, s_peak;
static bool s_track;

static size_t slot_of(void* p) {
	uintptr_t x = (uintptr_t)p;
	x ^= x >> 17;
	x *= 0xED5AD4BBu;
	x ^= x >> 11;
	return (size_t)(x & (TBL_SIZE - 1));
}
static void note_alloc(void* p, size_t n) {
	if(!p)
		return;
	size_t i = slot_of(p);
	while(s_ptr[i] && s_ptr[i] != TOMB)
		i = (i + 1) & (TBL_SIZE - 1);
	s_ptr[i] = p;
	s_size[i] = n;
	s_live += n;
	if(s_live > s_peak)
		s_peak = s_live;
}
static void note_free(void* p) {
	if(!p)
		return;
	size_t i = slot_of(p);
	while(s_ptr[i]) {
		if(s_ptr[i] == p) {
			s_live -= s_size[i];
			s_ptr[i] = TOMB;
			return;
		}
		i = (i + 1) & (TBL_SIZE - 1);
	}
}
void* __wrap_malloc(size_t n) {
	void* p = __real_malloc(n);
	if(s_track)
		note_alloc(p, n);
	return p;
}
void* __wrap_calloc(size_t a, size_t b) {
	void* p = __real_calloc(a, b);
	if(s_track)
		note_alloc(p, a * b);
	return p;
}
void* __wrap_realloc(void* old, size_t n) {
	if(s_track)
		note_free(old);
	void* p = __real_realloc(old, n);
	if(s_track && p)
		note_alloc(p, n);
	return p;
}
void __wrap_free(void* p) {
	if(s_track)
		note_free(p);
	__real_free(p);
}

static void one(const char* pack, int mmdd) {
	assert(config_set_string(&gstate.config_user, "paths.texturepack", pack));
	assert(config_set_int(&gstate.config_user, "debug.seasonal_force_date", mmdd));
	size_t before = s_live;
	s_peak = s_live;
	clock_t t0 = clock();
	bool ok = tex_init();
	double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
	size_t upload = 0;
	for(size_t k = 0; k < tex_cache_slot_count(); k++)
		upload += tex_cache_slot(k)->data_bytes;
	printf("MEM %-18s %04d ok=%d transient_peak %8zu B  resident %+8ld B  upload %9zu B  %5.1f ms\n",
		   pack, mmdd, ok ? 1 : 0, s_peak - before,
		   (long)s_live - (long)before, upload, ms);
	if(!ok)
		exit(1);
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	if(argc < 2) {
		puts("usage: test_seasonal_mem_compare <source root>");
		return 2;
	}
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "seasonal mem compare", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);
	assert(CHDIR(argv[1]) == 0);
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	assert(config_set_string(&gstate.config_user, "pack.cache", "false"));
	s_track = true;
	one("assets", 615); /* warm-up */
	static const char* const packs[2] = {"assets", "packs/isabella-ii"};
	static const int dates[4] = {615, 1215, 1031, 615};
	for(int rep = 0; rep < 2; rep++)
		for(int p = 0; p < 2; p++)
			for(int d = 0; d < 4; d++)
				one(packs[p], dates[d]);
	s_track = false;
	glfwDestroyWindow(gl);
	glfwTerminate();
	puts("test_seasonal_mem_compare: done (measurement)");
	return 0;
}
