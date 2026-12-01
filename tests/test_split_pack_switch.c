/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * UI-HANDSON 3 (Astra r1 blocking 3, r2 blocking): a texture pack switch from
 * split play with a REAL texture reload and TWO LIVE WORLD VIEWS. Nothing is
 * stubbed: the real tex_init, the real PC OpenGL backend (a hidden window), a
 * real server world (seed 12345) whose generated and lit columns are
 * installed in the real client world through CRPC_CHUNK, the real mesher
 * worker, world_pre_render_views / world_build_chunks / world_render_view /
 * world_render_completed for two cameras, the real split pause and pane pack
 * list of Player 1, and Player 2's playing HUD.
 *
 *   Player 1 (top pane):    its world view under Game menu -> Options ->
 *                           Game options -> "Texture packs..." -> the list
 *   Player 2 (bottom pane): NOT paused -- its own world view and HUD; it
 *                           walks (its camera moves) and places / breaks a
 *                           block through the server while Player 1 switches
 *
 * Earth & Ash (the bundled assets/) -> Isabella II (packs/isabella-ii, the
 * shipped optional pack, read in place) -> Earth & Ash again. Checked:
 *   W  both views draw terrain chunks (world_render_view > 0, and the pane's
 *      pixels are terrain, not sky) before, between and after the switches;
 *   N  the terrain is drawn with the NEW pack: both views' terrain pixels
 *      change with each switch and no GL error is raised;
 *   G  Player 2's game goes on: its pause is never open; the server keeps
 *      ticking every frame (world time advances across each switch, the box
 *      frames included); the block Player 2 places while the box is up
 *      reaches the client world, is meshed and drawn, and the one it breaks
 *      afterwards is gone;
 *   R  per-pane render state: after every pane's draw (world, menu / HUD and
 *      the box) the GL viewport and scissor are still that pane's;
 *   B  the "Loading textures..." box is on BOTH panes for the two frames
 *      before the reload and nothing is reloaded before them;
 *   I  input routing: Player 1's D-pad and A move nothing while the box is
 *      up; Player 2's view keeps moving;
 *   H  nothing stale, nothing leaked: after each switch every loaded pack
 *      texture names a live, distinct GL texture; after the round trip, with
 *      the same world again, the live GL textures and GL buffers are what
 *      they were, the heap in use is back within HEAP_LEAK_MARGIN, and BOTH
 *      panes draw pixel-for-pixel what they drew before the first switch
 *      (terrain, menu and HUD);
 *   M  the heap peak of the switch, measured (malloc / calloc / realloc /
 *      free wrapped for the whole link) and bounded by the measured value
 *      plus a written margin, so a doubled transient fails.
 *
 * What it is NOT: the server is stepped by this test between frames (there
 * is no server thread here), so the reload call itself still stops
 * everything for its duration, as it does on the console's main thread; and
 * this is the PC backend (GL texture names), not GX texels in MEM2.
 *
 * Run from the repo root (assets/, packs/isabella-ii/, config_wii.json). The
 * config the switch writes goes to the system temp folder, never the repo. */
#define UI_CAPTURE_NO_MAIN
#include "capture_ui_screens.c"

#include <malloc.h>
#include <unistd.h>
#include "chunk.h"
#include "chunk_mesher.h"
#include "game/camera.h"
#include "game/gui/local_pause.h"
#include "platform/texture.h"
#include "support/split_residency_fixture.h"
#include "world.h"

/* ---- M: the heap, measured ------------------------------------------------ */
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
/* The mesher worker allocates too: the counters are atomic. */
static size_t heap_live, heap_peak, heap_base;
#ifdef _WIN32
#define HEAP_SIZE(p) _msize(p)
#else
#define HEAP_SIZE(p) malloc_usable_size(p)
#endif
static void heap_add(void* p) {
	if(!p)
		return;
	size_t now = __atomic_add_fetch(&heap_live, HEAP_SIZE(p), __ATOMIC_RELAXED);
	size_t peak = __atomic_load_n(&heap_peak, __ATOMIC_RELAXED);
	while(now > peak
		  && !__atomic_compare_exchange_n(&heap_peak, &peak, now, true,
										  __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}
static void heap_sub(void* p) {
	if(p)
		__atomic_sub_fetch(&heap_live, HEAP_SIZE(p), __ATOMIC_RELAXED);
}
void* __wrap_malloc(size_t n) {
	void* p = __real_malloc(n);
	heap_add(p);
	return p;
}
void* __wrap_calloc(size_t a, size_t b) {
	void* p = __real_calloc(a, b);
	heap_add(p);
	return p;
}
void* __wrap_realloc(void* old, size_t n) {
	heap_sub(old);
	void* p = __real_realloc(old, n);
	heap_add(p ? p : old);
	return p;
}
void __wrap_free(void* p) {
	heap_sub(p);
	__real_free(p);
}
/* Every block of the whole link is counted from the first allocation on, so
 * `live` is the heap in use. A window's peak is the most the heap grew above
 * what was in use when the window opened (old textures still resident while
 * their replacements are decoded and uploaded are part of it). */
static void heap_begin(void) {
	size_t now = __atomic_load_n(&heap_live, __ATOMIC_RELAXED);
	heap_base = now;
	__atomic_store_n(&heap_peak, now, __ATOMIC_RELAXED);
}
static size_t heap_end(void) {
	return __atomic_load_n(&heap_peak, __ATOMIC_RELAXED) - heap_base;
}
static size_t heap_now(void) {
	return __atomic_load_n(&heap_live, __ATOMIC_RELAXED);
}

/* M: the bound. Measured on this test (PC, 2026-11-23): the whole split
 * switch peaks at 4,681,364 bytes above the heap in use (the MEM lines of
 * merge/UI-HANDSON-r3b-GREEN.log). The bound is that measurement plus a 25 %
 * margin for run-to-run differences in what the driver and the C runtime
 * hold; a doubled transient (about 9 MB) is far outside it. */
#define SWITCH_PEAK_MEASURED (4681364u)
#define SWITCH_PEAK_MARGIN_PCT 25u
#define SWITCH_PEAK_BOUND                                                      \
	(SWITCH_PEAK_MEASURED + SWITCH_PEAK_MEASURED / 100u * SWITCH_PEAK_MARGIN_PCT)
/* H: after E&A -> Isabella II -> E&A, with the same world settled again, the
 * heap in use may differ from before by at most this (caches that fill on
 * first use: glyph widths, preview slots, the mesher's pooled scratch). */
#define HEAP_LEAK_MARGIN (256u * 1024u)

/* ---- the world -------------------------------------------------------------- */
#define SW 640
#define PANE_H (CAP_H / 2)
#define AREA 2 /* columns -AREA..AREA on both axes: 25 real columns */
#define CH (WORLD_HEIGHT / CHUNK_SIZE)
static struct server_local* srv;
static struct camera cams[2];
static size_t drawn[2]; /* chunks the last frame drew per view (pass 0) */
static const uint8_t SKY[3] = {120, 167, 255};

static void column_publish(int x, int z) {
	struct server_chunk* sc
		= dict_server_chunks_get(srv->worlds[0].chunks, S_CHUNK_ID(x, z));
	assert(sc && sc->backing && "a populated server column");
	struct chunk_rpc_slot* slot = clin_chunk_slot_try_acquire();
	assert(slot && !slot->backing);
	memset(slot->grass_i, 0, sizeof(slot->grass_i));
	memset(slot->grass_j, 0, sizeof(slot->grass_j));
	slot->piston_moving.count = 0;
	clin_chunk_slot_copy_local(slot, sc);
	clin_rpc_send(&(struct client_rpc) {.type = CRPC_CHUNK,
		.payload.chunk = {.x = x * CHUNK_SIZE, .z = z * CHUNK_SIZE,
			.sx = CHUNK_SIZE, .sy = WORLD_HEIGHT, .sz = CHUNK_SIZE,
			.slot = slot}});
	clin_update_drain();
}
static int ground_at(int x, int z) {
	for(int y = WORLD_HEIGHT - 1; y > 0; y--)
		if(world_get_block(&gstate.world, x, y, z).type != BLOCK_AIR)
			return y;
	assert(!"no ground in the client world");
	return 0;
}
static bool world_settled(void) {
	if(chunk_mesher_pending())
		return false;
	for(int x = -AREA; x <= AREA; x++)
		for(int z = -AREA; z <= AREA; z++)
			for(int cy = 0; cy < CH; cy++) {
				struct chunk* c = world_find_chunk(&gstate.world,
					x * CHUNK_SIZE, cy * CHUNK_SIZE, z * CHUNK_SIZE);
				if(c && (c->rebuild_displist || c->mesh_in_flight))
					return false;
			}
	return true;
}

/* ---- the two views ----------------------------------------------------------- */
static struct input_player_frame frames[2];
static void press(unsigned p, int button) {
	struct input_player_frame f = frames[p];
	memset(f.pressed, 0, sizeof f.pressed);
	f.connected = true;
	if(button >= 0)
		f.pressed[button] = true;
	(void)local_pause_update(&gstate.players[p].pause, &gstate.players[p], &f,
							 0, p ? PANE_H : 0, SW, PANE_H);
}
static void gl_clean(const char* where) {
	GLenum e = glGetError();
	if(e != GL_NO_ERROR) {
		fprintf(stderr, "GL error 0x%x %s\n", (unsigned)e, where);
		assert(!"a GL error (a stale texture handle?)");
	}
}
/* One frame in production order: the server's tick, mesher results, the
 * client's RPC drain, the per-frame BFS for BOTH cameras, mesh dispatch;
 * then each pane in its own viewport and scissor -- open air, terrain (both
 * passes), Player 1's menu or Player 2's HUD, the pack-switch box -- and the
 * frame hand-off. Returns the frame's pixels (the caller frees). */
static uint8_t* frame(void) {
	server_local_test_update_once(srv);
	chunk_mesher_receive();
	clin_update_drain();
	world_update_lighting(&gstate.world); /* the client's own relight pass */
	struct camera* views[2] = {&cams[0], &cams[1]};
	for(unsigned v = 0; v < 2; v++)
		assert(camera_update_viewport(&cams[v], false, SW, PANE_H));
	assert(world_pre_render_views(&gstate.world, views, 2));
	world_build_chunks(&gstate.world, CHUNK_MESHER_QLENGTH, true);

	gfx_write_buffers(true, true, true);
	gfx_scissor(false, 0, 0, 0, 0);
	gfx_set_viewport(0, 0, SW, CAP_H);
	gfx_clear_buffers(0, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	gfx_matrix_texture(false, NULL);
	for(unsigned v = 0; v < 2; v++) {
		int vy = v ? PANE_H : 0;
		gfx_set_viewport(0, vy, SW, PANE_H);
		gfx_scissor(true, 0, vy, SW, PANE_H);
		GLint vp0[4], sc0[4];
		glGetIntegerv(GL_VIEWPORT, vp0);
		glGetIntegerv(GL_SCISSOR_BOX, sc0);
		/* open air, then this view's terrain */
		gfx_mode_gui_viewport(SW, PANE_H);
		gfx_texture(false);
		gfx_blending(MODE_OFF);
		gfx_alpha_test(false);
		gutil_texquad_col(0, 0, 0, 0, 0, 0, SW, PANE_H, SKY[0], SKY[1], SKY[2],
						  255);
		gfx_texture(true);
		gfx_mode_world();
		gfx_matrix_projection(cams[v].projection, true);
		gfx_matrix_modelview(cams[v].view);
		gfx_lighting(true);
		gfx_blending(MODE_BLEND);
		gfx_alpha_test(true);
		gfx_fog(false);
		gfx_update_light(1.0F, 0.0F, 0.0F, world_dimension_light(&gstate.world));
		drawn[v] = world_render_view(&gstate.world, &cams[v], v, false);
		gfx_fog(true);
#ifdef GFX_FANCY_LIQUIDS
		gstate.world.anim_timer = time_get(); /* liquid animation frame 0 */
		(void)world_render_view(&gstate.world, &cams[v], v, true);
#endif
		/* the pane's 2D: Player 1's menu, Player 2's playing HUD, the box */
		gfx_mode_gui_viewport(SW, PANE_H);
		if(local_pause_active(&gstate.players[v].pause))
			local_pause_render(&gstate.players[v].pause, v, &frames[v], 0, 0,
							   SW, PANE_H);
		else
			screen_ingame_render2D_owned(&gstate.players[v], &frames[v], SW,
										 PANE_H);
		screen_packs_pane_switch_render(v, SW, PANE_H);
		GLint vp[4], sc[4];
		glGetIntegerv(GL_VIEWPORT, vp);
		glGetIntegerv(GL_SCISSOR_BOX, sc);
		assert(!memcmp(vp, vp0, sizeof vp)
			   && "R: a pane's draw changed the GL viewport");
		assert(!memcmp(sc, sc0, sizeof sc) && glIsEnabled(GL_SCISSOR_TEST)
			   && "R: a pane's draw changed the GL scissor");
		gl_clean("after a pane's draw");
	}
	world_render_completed(&gstate.world, true);
	gfx_scissor(false, 0, 0, 0, 0);
	gfx_set_viewport(0, 0, SW, CAP_H);
	gfx_mode_gui_viewport(SW, CAP_H);
	glFinish();
	size_t w = 0, h = 0;
	uint8_t* px = __real_calloc((size_t)SW * CAP_H, 4); /* not the game's */
	assert(px);
	gfx_copy_framebuffer(px, &w, &h);
	assert((int)w == SW && (int)h == CAP_H);
	return px;
}
static void px_free(uint8_t* px) { __real_free(px); }
/* Frames until the mesher has nothing left and no chunk is dirty; the last
 * frame's pixels. */
static uint8_t* settle(void) {
	uint8_t* px = NULL;
	ptime_t start = time_get();
	for(int stable = 0; stable < 4;) {
		assert(time_diff_s(start, time_get()) < 60 && "the world never settled");
		uint8_t* now = frame();
		/* settled = nothing left to mesh AND the picture stopped changing
		 * (the relight pass has no "pending" query of its own) */
		bool same = px && !memcmp(px, now, (size_t)SW * CAP_H * 4);
		if(px)
			px_free(px);
		px = now;
		stable = world_settled() && same ? stable + 1 : 0;
	}
	return px;
}
/* The pixel at screen (x, y), y from the top (gfx_copy_framebuffer's rows run
 * top-down: the capture tool writes its PNGs straight from it). */
static const uint8_t* at(const uint8_t* px, int x, int y) {
	return px + ((size_t)y * SW + (size_t)x) * 4;
}
static bool pane_equal(const uint8_t* a, const uint8_t* b, unsigned v) {
	for(int y = v ? PANE_H + 1 : 0; y < (v ? CAP_H : PANE_H - 1); y++)
		if(memcmp(at(a, 0, y), at(b, 0, y), (size_t)SW * 4))
			return false;
	return true;
}
/* Where two frames differ inside a pane (for a failed equality). */
static unsigned pane_diff_report(const uint8_t* a, const uint8_t* b, unsigned v,
								 const char* what) {
	int x0 = SW, y0 = CAP_H, x1 = -1, y1 = -1;
	unsigned n = 0;
	for(int y = v ? PANE_H + 1 : 0; y < (v ? CAP_H : PANE_H - 1); y++)
		for(int x = 0; x < SW; x++)
			if(memcmp(at(a, x, y), at(b, x, y), 4)) {
				n++;
				if(x < x0) x0 = x;
				if(x > x1) x1 = x;
				if(y < y0) y0 = y;
				if(y > y1) y1 = y;
			}
	if(n)
		fprintf(stderr, "%s: pane %u: %u pixels differ, inside x %d..%d, "
				"y %d..%d\n", what, v, n, x0, x1, y0, y1);
	return n;
}
/* A pane's WORLD pixels only: left of every menu box (the boxes start at x
 * 42), rows clear of the HUD and the hint row. */
#define WORLD_X0 2
#define WORLD_X1 30
static int world_rows(unsigned v, int* y1) {
	*y1 = (v ? PANE_H : 0) + 150;
	return (v ? PANE_H : 0) + 30;
}
static unsigned terrain_pixels(const uint8_t* px, unsigned v) {
	int y1, y0 = world_rows(v, &y1);
	unsigned n = 0;
	for(int y = y0; y < y1; y++)
		for(int x = WORLD_X0; x < WORLD_X1; x++)
			n += memcmp(at(px, x, y), SKY, 3) != 0;
	return n;
}
static unsigned world_diff(const uint8_t* a, const uint8_t* b, unsigned v) {
	int y1, y0 = world_rows(v, &y1);
	unsigned n = 0;
	for(int y = y0; y < y1; y++)
		for(int x = WORLD_X0; x < WORLD_X1; x++)
			n += memcmp(at(a, x, y), at(b, x, y), 3) != 0;
	return n;
}
#define WORLD_AREA ((WORLD_X1 - WORLD_X0) * 120)
/* W: both views draw terrain. */
static void terrain_drawn(const uint8_t* px, const char* when) {
	for(unsigned v = 0; v < 2; v++) {
		if(!drawn[v] || terrain_pixels(px, v) < WORLD_AREA / 2) {
			fprintf(stderr, "W: view %u %s: %u chunks drawn, %u of %u world "
					"pixels are terrain\n", v, when, (unsigned)drawn[v],
					terrain_pixels(px, v), (unsigned)WORLD_AREA);
			assert(!"W: a view draws no terrain");
		}
	}
}

/* ---- H: the pack's textures and the GL objects ------------------------------ */
static struct tex_gfx* const slots[] = {
	&texture_terrain, &texture_font, &texture_anim, &texture_particles,
	&texture_gui_inventory, &texture_gui_crafting, &texture_gui_furnace,
	&texture_gui_chest, &texture_gui_dispenser, &texture_gui2,
	&texture_icons, &texture_gui_widgets, &texture_items,
	&texture_menu_background, &texture_title_logo};
#define SLOTS (sizeof(slots) / sizeof(slots[0]))
static unsigned live_gl_textures(void) {
	unsigned n = 0;
	for(GLuint id = 1; id < 8192; id++)
		n += glIsTexture(id) == GL_TRUE;
	return n;
}
static unsigned live_gl_buffers(void) {
	unsigned n = 0;
	for(GLuint id = 1; id < 16384; id++)
		n += glIsBuffer(id) == GL_TRUE;
	return n;
}
static void handles_live(const char* when) {
	for(size_t a = 0; a < SLOTS; a++) {
		if(!slots[a]->data)
			continue;
		if(glIsTexture(slots[a]->id) != GL_TRUE) {
			fprintf(stderr, "H: slot %u names GL texture %u, which is not a "
					"texture (%s)\n", (unsigned)a, (unsigned)slots[a]->id, when);
			assert(!"H: a stale texture handle");
		}
		for(size_t b = a + 1; b < SLOTS; b++)
			assert((!slots[b]->data || slots[b]->id != slots[a]->id)
				   && "H: two slots share one GL texture name");
	}
	gl_clean(when);
}

int screen_packs_pane_test_selected(void);
int screen_packs_pane_test_count(void);
int screen_packs_pane_test_active(void);
bool screen_packs_pane_test_failed(void);
void screen_packs_pane_test_add(const char* name, const char* value);
void screen_texturepacks_test_arm(const char* config_path,
								  bool (*reload)(void));

/* Player 2's block: one above the ground, a few blocks in front of its eyes. */
static int p2x, p2y, p2z;
static void p2_set(uint8_t type) {
	assert(server_world_set_block(&srv->worlds[0], p2x, p2y, p2z,
								  (struct block_data) {.type = type}));
	assert(server_world_light_drain(&srv->worlds[0]));
}
static uint8_t p2_seen(void) {
	return world_get_block(&gstate.world, p2x, p2y, p2z).type;
}

/* One switch through the real pane, with both world views live: Player 1
 * moves to `row` and presses A; two box frames, during which Player 2 walks
 * and (place) sets or (break) clears its block; then the real reload. Returns
 * the heap peak the reload added (bytes). */
static size_t switch_to(int row, uint8_t p2_block) {
	assert(!local_pause_active(&gstate.players[1].pause)
		   && "G: Player 2 is paused");
	while(screen_packs_pane_test_selected() > row)
		press(0, IB_GUI_UP);
	while(screen_packs_pane_test_selected() < row)
		press(0, IB_GUI_DOWN);
	uint64_t time_before = srv->world_time;
	GLuint terrain_before = texture_terrain.id;
	float p2_start = cams[1].x;
	press(0, IB_GUI_CLICK);
	assert(screen_packs_pane_switching() && "A on another pack armed nothing");

	/* box frame 1: one box over both panes, both worlds still drawn under it */
	cams[1].x += 0.5F; /* I: Player 2 walks on */
	uint8_t* box = frame();
	const uint8_t* up = at(box, 320, 212);
	const uint8_t* low = at(box, 320, 300);
	assert(!memcmp(up, low, 3) && "B: the box is not one box over both panes");
	assert(drawn[0] && drawn[1] && "W: a view stopped drawing under the box");
	px_free(box);
	assert(texture_terrain.id == terrain_before
		   && "B: the reload ran before the box was shown");
	/* G: Player 2 places / breaks its block while the box is up */
	p2_set(p2_block);
	press(0, IB_GUI_DOWN); /* I: ignored; the box's clock goes to 1 */
	assert(screen_packs_pane_switching()
		   && screen_packs_pane_test_selected() == row
		   && texture_terrain.id == terrain_before);
	cams[1].x += 0.5F;
	/* box frame 2 (and as many as the mesher needs for Player 2's edit: the
	 * box stays up until Player 1's next frame, so the heap window below
	 * holds the reload and nothing else) */
	px_free(settle());
	assert(screen_packs_pane_switching());
	assert(p2_seen() == p2_block
		   && "G: Player 2's block did not reach the client world while the "
			  "box was up");
	gfx_wait_idle();
	heap_begin();
	press(0, -1); /* the REAL reload */
	size_t peak = heap_end();
	assert(!screen_packs_pane_switching() && screen_packs_pane_active());
	assert(!screen_packs_pane_test_failed() && "the real reload failed");
	assert(screen_packs_pane_test_active() == row
		   && "the list does not show the new pack in use");
	assert(texture_terrain.id != terrain_before
		   || glIsTexture(texture_terrain.id));
	cams[1].x = p2_start; /* Player 2 walks back to where it stood */
	px_free(settle());
	assert(srv->world_time > time_before + 4
		   && "G: the server did not keep ticking across the switch");
	assert(!local_pause_active(&gstate.players[1].pause));
	return peak;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	cap_helpers_used();
	/* the switch saves the config: to the system temp folder, never the repo */
	static char cfg[600];
	const char* tmp = getenv("TMP");
	if(!tmp || !tmp[0])
		tmp = getenv("TEMP");
	if(!tmp || !tmp[0])
		tmp = "/tmp";
	snprintf(cfg, sizeof cfg, "%s/cw_split_pack_switch_%ld.json", tmp,
			 (long)getpid());
	gstate.config_user.root = json_parse_file("config_wii.json");
	assert(gstate.config_user.root && "run from the repo root");
	json_object_dotset_string(json_value_get_object(gstate.config_user.root),
							  "paths.texturepack", "assets");
	screen_texturepacks_test_arm(cfg, tex_init); /* the REAL reload */
	assert(gfx_setup());
	glfwSetWindowSize(glfwGetCurrentContext(), SW, CAP_H);
	for(int k = 0; k < 20 && gfx_width() != SW; k++)
		glfwPollEvents();
	assert(gfx_width() == SW && gfx_height() == CAP_H);
	blocks_init();
	items_init();
	recipe_init();
	assert(tex_init());
	gstate.remote_session = false;
	memset(&g_frame, 0, sizeof(g_frame));
	g_frame.connected = true;
	input_prompt_frame_present(&g_frame, INPUT_CAT_NUNCHUK);
	g_frame.connected = true;
	frames[0] = frames[1] = g_frame;

	/* M: the backdrop decode on its own, for the result notes */
	gfx_wait_idle();
	heap_begin();
	assert(tex_menu_background_load() && texture_menu_background.data);
	size_t backdrop_peak = heap_end();
	printf("MEM backdrop decode+upload alone (assets, %ux%u): peak +%u bytes "
		   "(%.2f MB)\n", (unsigned)texture_menu_background.width,
		   (unsigned)texture_menu_background.height, (unsigned)backdrop_peak,
		   (double)backdrop_peak / 1048576.0);

	/* the real world: 25 generated, populated and lit server columns,
	 * installed in the client world, meshed by the real worker */
	assert(clin_init() && svin_init());
	assert(chunk_mesher_init());
	gstate.config.fov = 70.0F;
	gstate.config.render_distance = 96.0F;
	gstate.config.fog_distance = 4096;
	srv = split_fixture();
	for(int x = -AREA; x <= AREA; x++)
		for(int z = -AREA; z <= AREA; z++)
			(void)split_populate(srv, x, z);
	assert(server_world_light_drain(&srv->worlds[0]));
	clin_drain_discard();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	clin_process(&(struct client_rpc) {.type = CRPC_WORLD_RESET,
		.payload.world_reset = {.dimension = WORLD_DIM_OVERWORLD}});
	for(int x = -AREA; x <= AREA; x++)
		for(int z = -AREA; z <= AREA; z++)
			column_publish(x, z);
	assert(world_loaded_chunks(&gstate.world) > 0);
	srv->player.finished_loading = true; /* the server ticks the world from here */

	/* the two players: Player 1 at the middle looking along +z, Player 2 a
	 * column away looking the other way; both a few blocks over the ground,
	 * looking a little down */
	(void)cap_session(0);
	(void)cap_session(1);
	gstate.world_loaded = true;
	cams[0] = (struct camera) {.x = 8.5F, .z = 8.5F, .rx = 0.0F, .ry = 1.95F};
	cams[1] = (struct camera) {.x = -6.5F, .z = 24.5F, .rx = 2.4F, .ry = 1.95F};
	cams[0].y = (float)ground_at(8, 8) + 5.0F;
	cams[1].y = (float)ground_at(-7, 24) + 5.0F;
	p2x = -7 + 3;
	p2z = 24 - 4;
	p2y = ground_at(p2x, p2z) + 1;

	/* Player 1 pauses and opens the pack list; Player 2 keeps playing */
	assert(local_pause_open(&gstate.players[0].pause, true));
	press(0, IB_GUI_DOWN);  /* STATS-SCREEN: Achievements, then Options */
	press(0, IB_GUI_DOWN);
	press(0, IB_GUI_CLICK); /* My options ... */
	press(0, IB_GUI_PAGE);  /* ... Game options ... */
	press(0, IB_GUI_DOWN);
	press(0, IB_GUI_DOWN);  /* ... "Texture packs..." */
	press(0, IB_GUI_CLICK);
	assert(gstate.players[0].pause.page == LOCAL_PAUSE_OWNER_PACKS
		   && screen_packs_pane_active());
	assert(!local_pause_active(&gstate.players[1].pause));
	screen_packs_pane_test_add("Isabella II", "packs/isabella-ii");
	int ea = screen_packs_pane_test_active();
	int isa = screen_packs_pane_test_count() - 1;
	assert(ea >= 0 && isa != ea);
	press(0, -1); /* one idle frame: the rows' pictures */

	/* Warm up: the game allocates some things on first use, a few hundred
	 * frames into play (measured here: +8.1 MB once, with or without a pack
	 * switch -- found when this test's leak check first ran without a
	 * warm-up; a control run of plain frames showed the same growth). The
	 * reference is taken once WARM_FRAMES frames change neither the heap in
	 * use nor a pixel of the picture. */
#define WARM_FRAMES 100
	uint8_t* ref = settle();
	{
		ptime_t start = time_get();
		for(;;) {
			assert(time_diff_s(start, time_get()) < 90 && "never warm");
			size_t h0 = heap_now();
			for(int k = 0; k < WARM_FRAMES; k++)
				px_free(frame());
			uint8_t* now = settle();
			bool same = pane_equal(ref, now, 0) && pane_equal(ref, now, 1)
				&& heap_now() == h0;
			px_free(ref);
			ref = now;
			if(same)
				break;
		}
	}
	/* the reference: both worlds settled and warm, Earth & Ash */
	terrain_drawn(ref, "before the first switch");
	handles_live("before the first switch");
	unsigned tex_before = live_gl_textures(), buf_before = live_gl_buffers();
	size_t heap_before = heap_now();
	size_t chunks_before = world_loaded_chunks(&gstate.world);
	printf("WORLD %u client chunks, view 1 draws %u, view 2 draws %u; %u GL "
		   "textures, %u GL buffers\n", (unsigned)chunks_before,
		   (unsigned)drawn[0], (unsigned)drawn[1], tex_before, buf_before);

	/* Earth & Ash -> Isabella II; Player 2 places a block meanwhile */
	size_t peak_to_isa = switch_to(isa, BLOCK_COBBLESTONE);
	handles_live("after the switch to Isabella II");
	uint8_t* mid = settle();
	terrain_drawn(mid, "after the switch to Isabella II");
	for(unsigned v = 0; v < 2; v++)
		if(world_diff(ref, mid, v) < WORLD_AREA / 4) {
			fprintf(stderr, "N: view %u: only %u of %u terrain pixels changed "
					"with the pack\n", v, world_diff(ref, mid, v),
					(unsigned)WORLD_AREA);
			assert(!"N: a view still draws the old pack's terrain");
		}
	assert(p2_seen() == BLOCK_COBBLESTONE);
	assert(world_loaded_chunks(&gstate.world) == chunks_before);
	assert(!strcmp(config_read_string(&gstate.config_user,
									  "paths.texturepack", ""),
				   "packs/isabella-ii"));

	/* Isabella II -> Earth & Ash; Player 2 breaks its block meanwhile */
	size_t peak_to_ea = switch_to(ea, BLOCK_AIR);
	handles_live("after the switch back to Earth & Ash");
	uint8_t* back = settle();
	terrain_drawn(back, "after the switch back to Earth & Ash");
	assert(p2_seen() == BLOCK_AIR);
	unsigned tex_after = live_gl_textures(), buf_after = live_gl_buffers();
	size_t heap_after = heap_now();
	printf("AFTER the round trip: %u GL textures, %u GL buffers, heap in use "
		   "%+ld bytes\n", tex_after, buf_after,
		   (long)heap_after - (long)heap_before);
	assert(tex_after == tex_before
		   && "H: live GL textures changed across E&A -> Isabella -> E&A");
	assert(buf_after == buf_before
		   && "H: live GL buffers changed across the round trip (a render "
			  "resource leaked or went stale)");
	assert(world_loaded_chunks(&gstate.world) == chunks_before);
	assert((heap_after > heap_before ? heap_after - heap_before
									 : heap_before - heap_after)
			   <= HEAP_LEAK_MARGIN
		   && "H: the heap in use did not come back after the round trip");
	(void)pane_diff_report(ref, back, 0, "H round trip");
	(void)pane_diff_report(ref, back, 1, "H round trip");
	if(getenv("CW_DUMP")) {
		lodepng_encode32_file("build-focus/sps_ref.png", ref, SW, CAP_H);
		lodepng_encode32_file("build-focus/sps_back.png", back, SW, CAP_H);
		lodepng_encode32_file("build-focus/sps_mid.png", mid, SW, CAP_H);
	}
	assert(pane_equal(ref, back, 0)
		   && "H: Player 1's pane (terrain + menu) does not draw what it drew "
			  "before the first switch");
	assert(pane_equal(ref, back, 1)
		   && "H: Player 2's pane (terrain + HUD) does not draw what it drew "
			  "before the first switch");
	px_free(ref);
	px_free(mid);
	px_free(back);

	printf("MEM split switch, Earth & Ash -> Isabella II (real tex_init): "
		   "peak +%u bytes (%.2f MB)\n", (unsigned)peak_to_isa,
		   (double)peak_to_isa / 1048576.0);
	printf("MEM split switch, Isabella II -> Earth & Ash (real tex_init, "
		   "backdrop decoded): peak +%u bytes (%.2f MB)\n",
		   (unsigned)peak_to_ea, (double)peak_to_ea / 1048576.0);
	printf("MEM bound: %u bytes (measured %u + %u %%)\n",
		   (unsigned)SWITCH_PEAK_BOUND, (unsigned)SWITCH_PEAK_MEASURED,
		   (unsigned)SWITCH_PEAK_MARGIN_PCT);
	assert(peak_to_isa <= SWITCH_PEAK_BOUND && peak_to_ea <= SWITCH_PEAK_BOUND
		   && "M: the switch's heap peak is over the measured bound");

	press(0, IB_INVENTORY);
	assert(gstate.players[0].pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && !screen_packs_pane_active());
	remove(cfg);
	puts("PASS split pack switch: real reload x2 under two live world views, "
		 "Player 2 playing, nothing stale or leaked");
	/* No teardown of the world, the mesher or the server: the process ends
	 * here, and tearing them down is other tests' subject. */
	fflush(stdout);
	_exit(0);
}
