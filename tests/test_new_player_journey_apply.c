/* Journey regression: real pack/import screens, input adapter, backdrop job
 * and scene bake. Only hardware, renderer/cache and importer worker are doubles. */
#define worldgen_find_initial_spawns rig_unused_spawns
#define tex_init rig_unused_tex_init
#include "support/frontend_screen_rig.h"
#undef worldgen_find_initial_spawns
#undef tex_init
#include "game/new_player_journey.h"
#include "game/gui/screen_beta_import.h"
#include "game/gui/backdrop_bake.h"
#include "game/gui/loading_notice.h"
#include "platform/audio.h"
#include "platform/mem2.h"
#include "support/fake_beta_import.h"
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define mkdir_one(p) _mkdir(p)
#define chdir_one(p) _chdir(p)
#define rmdir_one(p) _rmdir(p)
#define own_pid() _getpid()
#else
#include <unistd.h>
#define mkdir_one(p) mkdir(p, 0700)
#define chdir_one(p) chdir(p)
#define rmdir_one(p) rmdir(p)
#define own_pid() getpid()
#endif

/* Link-only destinations, never entered by this apply regression. */
struct screen screen_creative_picker;
struct tex_gfx texture_menu_background;
struct tex_gfx texture_nether_background;
int audio_music_creative_track_count(void) { return 0; }
void tex_init_pre(void) {}
void tex_init_post(void) {}
void tex_gfx_clear(struct tex_gfx* tex) { *tex=(struct tex_gfx){0}; }
bool tex_preview_load(struct tex_gfx* tex, const char* pack) {
	(void)pack; tex_gfx_clear(tex); return false;
}
carve_callback mem2_carve_observe;
void* mem2_alloc(size_t n) { return malloc(n); }
void* mem2_alloc_pooled(size_t n, enum mem2_pool_id pool) {
	(void)pool; return malloc(n);
}
void mem2_free(void* p) { free(p); }
void mem2_free_sized(void* p, size_t n) { (void)n; free(p); }
uint64_t time_diff_us(ptime_t a, ptime_t b) { return (b-a)*1000; }
struct block* blocks[256];
const char* __wrap_path_from_root(const char* p, char* b, size_t n) {
	(void)b; (void)n; return !strncmp(p,"sd:/",4) ? p+4 : p;
}

static unsigned starts, installs, captures, publishes, reloads, state_reads;
static int cache_state=3;
static bool scene_open, warm_cache, upload_failure;
static unsigned status_lines;
static bool status_error;
static unsigned char gpu_pixel;
bool tex_init(void) {
	texture_menu_background.data=cache_state < 3 && !upload_failure ? &gpu_pixel : NULL;
	return true;
}
void gfx_wait_idle(void) {}
static void boot_gate_mem_open(void) {}
static void boot_gate_mem_close(const char* where) { (void)where; }
static bool s_bake_loading_frontend;
static struct { bool world_live, retire_pending; } s_bake;
int tex_scene_backdrop_state_of(const char* pack, bool nether) {
	(void)pack; assert(!nether); state_reads++; return cache_state;
}
int tex_scene_backdrop_publish(const char* pack, const uint8_t* rgba,
	unsigned w, unsigned h, bool nether) {
	(void)pack; assert(rgba && captures && w && h && !nether);
	publishes++; cache_state=2; return 0;
}
const char* tex_backdrop_publish_reason(int r) { (void)r; return "fixture publish failure"; }
bool tex_scene_background_load(bool nether) {
	assert(!nether); reloads++; return tex_init();
}
/* UI-HANDSON: texture.c's "the pack has a backdrop the last load could not
 * show" (an in-world pack switch). This fixture never loses one: its
 * upload-fail leg is the GPU refusal the job already reports. */
bool tex_scene_background_lost(bool nether) { (void)nether; return false; }
void tex_scene_background_shown(bool nether) { (void)nether; }
void tex_backdrop_keep_previous(bool on) { (void)on; }
/* UI-HANDSON 3: the split pane's pack list (screen_texturepacks.c) plays the
 * menu cues; this journey never opens it. */
#include "platform/menu_sound.h"
void audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event; (void)now;
}
bool tex_gfx_load(struct tex_gfx* tex, void* pixels, size_t w, size_t h,
	enum tex_format fmt, bool linear) {
	(void)w; (void)h; (void)fmt; (void)linear; free(pixels);
	tex->data=upload_failure ? NULL : &gpu_pixel;
	return tex->data!=NULL;
}
enum audio_registry_ready audio_registry_ready_state(void) { return AUDIO_REGISTRY_READY; }
const char* audio_registry_failure_reason(void) { return ""; }
bool audio_registry_retry(void) { return true; }
#include "packbg_main.inc"
void __wrap_gutil_text_rgb(int x, int y, const char* text, int size,
                         bool shadow, uint8_t r, uint8_t g, uint8_t b) {
	(void)y; (void)size; (void)shadow; (void)r; (void)g; (void)b;
	/* r20 packs (DESIGN-BUILD 11-22): the status column is x 58, under the
	 * rows (it was y 322 / 340 in the gate 2 composition). */
	if(x==58) {
		status_lines++;
		status_error |= strstr(text,"couldn't") || strstr(text,"Couldn't")
			|| strstr(text,"retry");
		printf("Packs status: %s\n",text);
	}
}
static bool alive(void* u) {
	(void)u;
	struct backdrop_bake_world_facts facts={
		.at_title=gstate.players[0].current_screen==&screen_title,
		.loading_frontend=screen_texpacks_busy()};
	return backdrop_bake_world_alive(&facts);
}
static bool begin(void* u, const struct backdrop_bake_recipe* r) {
	(void)u; (void)r; assert(!scene_open); scene_open=true;
	s_bake.world_live=true; return true;
}
static bool install(void* u, int x, int z, const uint8_t* ids,
	const uint8_t* meta, const uint8_t* sky, const uint8_t* torch,
	const uint8_t* height, const uint8_t* gi, const uint8_t* gj, bool visible) {
	(void)u; (void)x; (void)z; (void)visible;
	assert(scene_open && ids && meta && sky && torch && height && gi && gj);
	installs++; return true;
}
static enum backdrop_bake_settle settle(void* u, uint32_t budget) {
	(void)u; (void)budget; assert(scene_open); return BACKDROP_BAKE_SETTLE_READY;
}
static bool capture(void* u, backdrop_bake_rows_fn sink, void* su) {
	(void)u; assert(scene_open); captures++;
	static uint8_t rgba[640*4];
	for(size_t y=0;y<480;y++) if(!sink(su,rgba,y,1,640,480)) return false;
	return true;
}
static void end(void* u) {
	(void)u; assert(scene_open); scene_open=false; s_bake.world_live=false;
}
bool __real_backdrop_bake_request_recipe(const struct backdrop_bake_recipe*,
	enum backdrop_bake_error*);
bool __wrap_backdrop_bake_request_recipe(const struct backdrop_bake_recipe* recipe,
	enum backdrop_bake_error* err) {
	starts++;
	/* Smaller scene, same production generation/bake lifecycle and scheduler. */
	struct backdrop_bake_recipe r=recipe ? *recipe : *backdrop_bake_default_recipe();
	r.view_radius=0;
	return __real_backdrop_bake_request_recipe(&r,err);
}

/* Normal Remote report -> real input.c -> real current screen update. */
static void frame(int code) {
	if(code) fe_hold(code); else fe_idle();
	struct screen* screen=gstate.players[0].current_screen;
	if(screen->update) screen->update(screen,.016F);
	backdrop_bake_service(1000);
	screen_texturepacks_backdrop_service(gstate.players[0].current_screen==&screen_title);
}
static void write_file(const char* p,const char* contents) {
	FILE* f=fopen(p,"wb"); assert(f); fputs(contents,f); assert(!fclose(f));
}

int main(int argc, char** argv) {
	warm_cache=argc>1;
	cache_state=warm_cache ? 2 : 3;
	char scratch[512];
	const char* tmp=getenv("TEMP"); if(!tmp) tmp="/tmp";
	snprintf(scratch,sizeof scratch,"%s/cw_journey_apply_%ld",tmp,(long)own_pid());
	assert(!mkdir_one(scratch)); assert(!chdir_one(scratch));
	write_file("fixture.json","{\"input\":{\"gui_click\":[4],\"inventory\":[6],\"gui_up\":[0],\"gui_down\":[1]}}");
	assert(config_create(&gstate.config_user,"fixture.json"));
	assert(!mkdir_one("texturepacks")); assert(!mkdir_one("texturepacks/Beta-1.7.3"));
	assert(!mkdir_one("assets"));
	write_file("texturepacks/Beta-1.7.3/.cavewii-pack.json","{\"name\":\"Beta 1.7.3\"}");
	config_set_string(&gstate.config_user,"paths.texturepack",
		warm_cache ? "texturepacks/Beta-1.7.3" : "assets");
	config_set_string(&gstate.config_user,"paths.audiopack","assets");
	fe_attach(FE_REMOTE);
	fake_beta_import_reset(); fake_bi.available=true;
	screen_texturepacks_set_return(&screen_title);
	screen_texturepacks_set_ingame(false);
	const struct backdrop_bake_host host={NULL,alive,begin,install,settle,capture,end};
	backdrop_bake_register_host(&host);
	register_main_job();
	if(warm_cache) {
		assert(tex_init());
		screen_texturepacks_backdrop_service(true);
		assert(screen_texturepacks_backdrop_ready_state()==BACKDROP_JOB_READY);
		unsigned reads=state_reads;
		for(int k=0;k<5;k++) screen_texturepacks_backdrop_service(true);
		assert(state_reads==reads); /* No per-frame SD rehash. */
	}
	screen_set(&screen_texturepacks); frame(0);
	screen_beta_import_open();
	/* Import replaces the selected directory at the same path, losing its
	 * generated image. The worker/cache endpoints are doubles; the registered
	 * shipping adapter must discover this change on the real Apply path. */
	cache_state=3;
	upload_failure=argc>1 && !strcmp(argv[1],"upload-fail");
	fake_bi.progress.state=BI_DONE; frame(0);
	struct npj_state s;
	npj_init(&s,true,(struct npj_options){.jar=NPJ_JAR_PRESENT,.cancel_at=-1,.play_seconds=60});
	s.phase=NPJ_IMPORT; s.imported=true;
	unsigned closes=0; bool deferred=false, applied=false;
	for(uint32_t ms=100; ms<=301200 && s.phase!=NPJ_WORLD && s.phase!=NPJ_FAIL; ms+=100) {
		struct screen* current=gstate.players[0].current_screen;
		enum backdrop_job_readiness ready=screen_texturepacks_backdrop_ready_state();
		enum screen_beta_import_view import_view=screen_beta_import_observe(NULL);
		struct npj_obs o={.ms=ms,.screen=current==&screen_texturepacks ? NPJ_PACKS_SCREEN
			: current==&screen_title ? NPJ_TITLE_SCREEN : NPJ_IMPORT_SCREEN,
			.import_state=import_view==SCREEN_BETA_IMPORT_DONE ? NPJ_IMPORT_DONE : NPJ_IMPORT_RUNNING,
			.busy=screen_texpacks_busy(),
			.applied=screen_texpacks_import_applied(),.backdrop_ready=ready==BACKDROP_JOB_READY,
			.backdrop_failed=ready==BACKDROP_JOB_FAILED,.title_ready=current==&screen_title && ready==BACKDROP_JOB_READY};
		if(current==&screen_texturepacks && !o.busy && o.applied && !o.backdrop_ready) {
			deferred=true; applied=true; assert(starts==0);
			if(warm_cache) {
				screen_texturepacks.render2D(&screen_texturepacks,gfx_width(),gfx_height());
				assert(status_lines && !status_error);
				printf("warm cache: uploaded=%d ready=%d reason=%s\n",bake_job_uploaded(),ready,
					screen_texturepacks_backdrop_failure_reason());
			}
		}
		npj_tick(&s,&o);
		if(s.out.button==NPJ_CLOSE) { assert(applied && !o.busy); closes++; }
		assert(s.out.button==NPJ_NONE || s.out.button==NPJ_CLICK || s.out.button==NPJ_CLOSE);
		frame(s.out.button==NPJ_CLOSE ? 6 : s.out.button==NPJ_CLICK ? 4 : 0); frame(0);
		if(s.phase==NPJ_WORLD) assert(current==&screen_title && ready==BACKDROP_JOB_READY);
	}
	printf("journey apply: phase=%d reason=%s deferred=%d closes=%u starts=%u installs=%u captures=%u publishes=%u\n",
		s.phase,s.failure?s.failure:"ready",deferred,closes,starts,installs,captures,publishes);
	fflush(stdout);
	bool passed=deferred && !scene_open && starts==1 && installs==9
		&& captures==1 && publishes==1;
	if(upload_failure) {
		passed=passed && s.phase==NPJ_FAIL && !strcmp(s.failure,"backdrop_failed")
			&& screen_texturepacks_backdrop_ready_state()==BACKDROP_JOB_FAILED
			&& !strcmp(screen_texturepacks_backdrop_failure_reason(),"The background couldn't be uploaded.")
			&& !bake_job_uploaded();
	} else {
		passed=passed && s.phase==NPJ_WORLD && closes==1 && bake_job_uploaded();
		unsigned reads=state_reads;
		for(int k=0;k<5;k++) frame(0);
		assert(state_reads==reads); /* Keep the new cache memoized, too. */
	}
	screen_texturepacks_set_backdrop_hooks(NULL); backdrop_bake_release_active();
	config_destroy(&gstate.config_user);
	remove("fixture.json"); remove("config.json");
	remove("texturepacks/Beta-1.7.3/.cavewii-pack.json");
	rmdir_one("texturepacks/Beta-1.7.3"); rmdir_one("texturepacks"); rmdir_one("assets");
	assert(!chdir_one("..")); assert(!rmdir_one(scratch));
	assert(passed && "apply_pack must close Packs and finish the real deferred bake at title");
	puts(upload_failure ? "PASS actual upload failure remains FAILED and blocks journey"
		: "PASS journey apply: shipping adapter + real screens/bake, title READY");
	return 0;
}
