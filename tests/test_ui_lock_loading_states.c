/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* UI card 12 (ui-overhaul-1117 BUILD-PLAN 12, DESIGN-LOCK 2026-11-18 22:44,
 * bK/astra/out/bK-*.png; maintainer ruling 2026-11-19: portal travel shows
 * the stage name + a moving marker, NO percent). Drives the REAL production
 * draws through link wraps (no GPU):
 *   M  measured vs unknown progress: percent text only for a measurement;
 *      unknown = moving marker + stage, no bar; portal never a percent;
 *   N  world name kept and fitted with "...";
 *   T  tip rect == bar x/width, directly under the bar, one or two measured
 *      lines with the real font (a long tip takes two);
 *   S  every rect inside card 01's safe rect for 640x480, 854x480 and both
 *      640x240 halves (menu_safe_rect of the full pane, TOP and BOTTOM);
 *   R  remote: heading + marker only, clear of the unchanged stall line and
 *      give-up hint (their words/behaviour pinned at the source; the hold
 *      itself stays covered by test_load_world_ready);
 *   P  the travel CHECKPOINT draw (portal_notice_draw): heading, the latched
 *      world name, "Building terrain", the marker moving on time_get() only,
 *      no percent, no bar, no tip, and ZERO calls to world / session / RPC /
 *      config / file / texture-load / heap stubs (counted wraps);
 *   W  spawn search: the pinned words on the column's stage row + marker;
 *   C  the storage left-note (main.c) on card 01's typed opener: same words,
 *      answers, callback, safe answer YES, not destructive; the pointer
 *      checklist cases at that opener;
 *   D  main.c's split loading dispatch keeps P1's own HUD while P2 joins.
 * Round 2 (Sol R-UI12a): C requires the settled-pointer rule at the note
 * (P1-2); X drives an ONLINE portal travel's stalled loading screen to the
 * held give-up disconnect (P2-3); J the join heading, H the heading icons,
 * T taller (never wider) tip cards at the picture's 363-px column (P2-4).
 * DESIGN-BUILD 11-22 lane 3 (r20 join-split): JP, Player 2's joining pane --
 * the picture's rows at 640 and 802, the real draw, its "Cancel" hint row,
 * the tips that fit above it, when the pane is up and when Cancel counts
 * (through the real split layout), the join card it replaces, and main.c's
 * wiring at the source. */
#include <assert.h>
#include "support/beta_font_widths.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/blocks_data.h"
#include "game/game_state.h"
#include "item/item_types.h"
#include "game/gui/loading_indicator.h"
#include "game/gui/loading_tips.h"
#include "game/gui/menu_header.h"
#include "game/gui/portal_notice.h"
#include "game/gui/screen.h"
#include "game/gui/screen_load_world.h"
#include "game/gui/spawn_search_wait.h"
#include "graphics/gui_util.h"
#include "network/client_world_payload.h"
#include "network/level_archive.h"
#include "network/server_interface.h"
#include "lodepng/lodepng.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/storage_migrate.h"
#include "platform/texture.h"
#include "platform/time.h"

/* ---- draw capture -------------------------------------------------------- */
enum rec_kind { R_TEXT, R_SOLID, R_TEXQUAD, R_CARD, R_ITEM, R_FLT };
struct rec {
	enum rec_kind kind;
	int x, y, w, h, size;
	unsigned rgb;
	char text[160];
};
#define MAXR 4096
static struct rec recs[MAXR];
static int nrec;
static bool texturing = true;
static int frame_w = 640, frame_h = 480;
static int viewport_sets, viewport_y[4], viewport_h[4];

static struct rec* add(enum rec_kind k) {
	assert(nrec < MAXR);
	struct rec* r = &recs[nrec++];
	memset(r, 0, sizeof *r);
	r->kind = k;
	return r;
}
static void clear(void) {
	nrec = 0;
	viewport_sets = 0;
}

void __wrap_gutil_text_rgb(int x, int y, const char* s, int size, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	(void)shadow;
	struct rec* q = add(R_TEXT);
	q->x = x; q->y = y; q->size = size;
	q->w = gutil_font_width(s, size);
	q->h = size;
	q->rgb = (unsigned)r << 16 | (unsigned)g << 8 | b;
	snprintf(q->text, sizeof q->text, "%s", s);
}
void __wrap_gutil_text(int x, int y, const char* s, int size, bool shadow) {
	__wrap_gutil_text_rgb(x, y, s, size, shadow, 0xFF, 0xFF, 0xFF);
}
void __wrap_gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy,
							  int w, int h, uint8_t r, uint8_t g, uint8_t b,
							  uint8_t a) {
	(void)tx; (void)ty; (void)sx; (void)sy; (void)a;
	struct rec* q = add(texturing ? R_TEXQUAD : R_SOLID);
	q->x = x; q->y = y; q->w = w; q->h = h;
	q->rgb = (unsigned)r << 16 | (unsigned)g << 8 | b;
}
void __wrap_gutil_light_card(const struct gutil_button_bounds* b) {
	struct rec* q = add(R_CARD);
	q->x = b->x; q->y = b->y; q->w = b->width; q->h = b->height;
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	(void)layer;
	struct rec* q = add(R_ITEM);
	q->x = x; q->y = y; q->w = q->h = size;
	q->rgb = item->id; /* the item id, for the heading icon checks */
}
int __wrap_gutil_prompt_glyph(int x, int y, int size, int glyph) {
	(void)x; (void)y; (void)glyph;
	return size;
}
void __wrap_gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* c,
							   const float* uv) {
	(void)n; (void)c; (void)uv;
	struct rec* q = add(R_FLT);
	q->x = (int)v[0]; q->y = (int)v[1];
	q->w = (int)(v[6] - v[0]); q->h = (int)(v[7] - v[1]);
}
void __wrap_gfx_texture(bool on) { texturing = on; }
/* X: gui_util.c's own internal quads (gutil_bg, the hint row's glyph cells)
 * reach the PC GL primitive directly; headless, it draws nothing. */
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	(void)n; (void)v; (void)c; (void)uv;
}
void __wrap_gfx_bind_texture(struct tex_gfx* t) { (void)t; }
int __wrap_gfx_width(void) { return frame_w; }
int __wrap_gfx_height(void) { return frame_h; }
void __wrap_gfx_set_viewport(float x, float y, float w, float h) {
	(void)x; (void)w;
	if(viewport_sets < 4) {
		viewport_y[viewport_sets] = (int)y;
		viewport_h[viewport_sets] = (int)h;
	}
	viewport_sets++;
}
void __wrap_gfx_mode_gui_viewport(int w, int h) { (void)w; (void)h; }
void __wrap_gfx_mode_gui(void) {}
void __wrap_gfx_scissor(bool e, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
	(void)e; (void)x; (void)y; (void)w; (void)h;
}
void __wrap_gfx_tint(bool e) { (void)e; }
void __wrap_gfx_entity_tint(float r, float g, float b, float a) {
	(void)r; (void)g; (void)b; (void)a;
}
void __wrap_gfx_cull_func(enum cull_func f) { (void)f; }
void __wrap_gfx_depth_range(float n, float f) { (void)n; (void)f; }
void __wrap_gfx_matrix_texture(bool e, mat4 m) { (void)e; (void)m; }

/* ---- the clock (marker motion comes from time_get() only) --------------- */
static int64_t fake_ms;
ptime_t __wrap_time_get(void) {
	ptime_t t;
	t.tv_sec = (time_t)(fake_ms / 1000);
	t.tv_nsec = (long)((fake_ms % 1000) * 1000000);
	return t;
}

/* ---- counted stubs: what the checkpoint draw must never touch ----------- */
static bool counting;
static unsigned forbidden;
static const char* forbidden_name;
#define COUNT(name) do { if(counting) { forbidden++; forbidden_name = name; } } while(0)
int __real_config_read_int(struct config* c, const char* k, int f);
int __wrap_config_read_int(struct config* c, const char* k, int f) {
	COUNT("config_read_int"); return __real_config_read_int(c, k, f);
}
const char* __real_config_read_string(struct config* c, const char* k, const char* f);
const char* __wrap_config_read_string(struct config* c, const char* k, const char* f) {
	COUNT("config_read_string"); return __real_config_read_string(c, k, f);
}
bool __real_config_read_flag(const struct config* c, const char* k, bool f);
bool __wrap_config_read_flag(const struct config* c, const char* k, bool f) {
	COUNT("config_read_flag"); return __real_config_read_flag(c, k, f);
}
int __real_config_read_difficulty(struct config* c);
int __wrap_config_read_difficulty(struct config* c) {
	COUNT("config_read_difficulty"); return __real_config_read_difficulty(c);
}
size_t __real_world_loaded_chunks(struct world* w);
static bool fake_world;
size_t __wrap_world_loaded_chunks(struct world* w) {
	COUNT("world_loaded_chunks");
	if(fake_world) return 0;
	return __real_world_loaded_chunks(w);
}
void __real_world_near_ring_status(struct world* w, w_coord_t cx, w_coord_t cz,
								   int r, int* m, int* p);
/* X: a stalled online load -- the core never arrives, nothing changes. */
void __wrap_world_near_ring_status(struct world* w, w_coord_t cx, w_coord_t cz,
								   int r, int* m, int* p) {
	COUNT("world_near_ring_status");
	if(fake_world) {
		if(m) *m = (2 * r + 1) * (2 * r + 1);
		if(p) *p = 0;
		return;
	}
	__real_world_near_ring_status(w, cx, cz, r, m, p);
}
bool __real_level_archive_create(struct level_archive* la, string_t f);
bool __wrap_level_archive_create(struct level_archive* la, string_t f) {
	COUNT("level_archive_create"); return __real_level_archive_create(la, f);
}
bool __real_server_local_import_progress(uint32_t* p);
bool __wrap_server_local_import_progress(uint32_t* p) {
	COUNT("server_local_import_progress"); return __real_server_local_import_progress(p);
}
bool __real_clin_world_payload_of_slot(unsigned s, struct clin_world_payload* o);
bool __wrap_clin_world_payload_of_slot(unsigned s, struct clin_world_payload* o) {
	COUNT("clin_world_payload_of_slot"); return __real_clin_world_payload_of_slot(s, o);
}
bool __real_svin_rpc_send(struct server_rpc* call);
bool __wrap_svin_rpc_send(struct server_rpc* call) {
	COUNT("svin_rpc_send"); return __real_svin_rpc_send(call);
}
FILE* __real_fopen(const char* p, const char* m);
FILE* __wrap_fopen(const char* p, const char* m) {
	COUNT("fopen"); return __real_fopen(p, m);
}
bool __real_tex_gfx_load_file(struct tex_gfx* t, const char* f, bool a, bool b);
void* __real_malloc(size_t n);
void* __wrap_malloc(size_t n) { COUNT("malloc"); return __real_malloc(n); }
void* __real_calloc(size_t n, size_t s);
void* __wrap_calloc(size_t n, size_t s) { COUNT("calloc"); return __real_calloc(n, s); }
void* __real_realloc(void* p, size_t n);
void* __wrap_realloc(void* p, size_t n) { COUNT("realloc"); return __real_realloc(p, n); }
const struct loading_tip* __real_loading_tips_tick(unsigned o, uint64_t now,
	const struct loading_tip_context* c);
const struct loading_tip* __wrap_loading_tips_tick(unsigned o, uint64_t now,
	const struct loading_tip_context* c) {
	COUNT("loading_tips_tick"); return __real_loading_tips_tick(o, now, c);
}

/* ---- X: the remote give-up path (what screen_lworld_remote_escape calls) */
static struct screen* screen_set_last;
static unsigned screen_sets, drains, force_resets, unloads;
void __wrap_screen_set(struct screen* s) { screen_set_last = s; screen_sets++; }
void __wrap_clin_update_drain(void) { drains++; }
void __wrap_clin_force_world_reset(void) { force_resets++; }
bool __wrap_clin_send_unload_world(void) { unloads++; return true; }

/* ---- spawn search: present = paint now ---------------------------------- */
int __wrap_loading_notice_present_next(void (*paint)(void*), void* user) {
	paint(user);
	return 5;
}

/* ---- confirm input ------------------------------------------------------- */
static bool held[IB_COUNT], edge[IB_COUNT];
static bool ptr_valid;
static float ptr_x, ptr_y;
bool __wrap_input_held(enum input_button b) { return held[b]; }
bool __wrap_input_pressed(enum input_button b) { return edge[b]; }
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	*x = ptr_x; *y = ptr_y; *angle = 0.0F;
	return ptr_valid;
}
void __wrap_audio_play_ui(uint16_t id, float v, float p) { (void)id; (void)v; (void)p; }

/* ---- helpers ------------------------------------------------------------- */
static int count_kind(enum rec_kind k) {
	int n = 0;
	for(int i = 0; i < nrec; i++) n += recs[i].kind == k;
	return n;
}
static const struct rec* find_text(const char* s) {
	for(int i = 0; i < nrec; i++)
		if(recs[i].kind == R_TEXT && !strcmp(recs[i].text, s)) return &recs[i];
	return NULL;
}
static bool any_text_has(char c) {
	for(int i = 0; i < nrec; i++)
		if(recs[i].kind == R_TEXT && strchr(recs[i].text, c)) return true;
	return false;
}
static const struct rec* find_solid(unsigned rgb) {
	for(int i = 0; i < nrec; i++)
		if(recs[i].kind == R_SOLID && recs[i].rgb == rgb) return &recs[i];
	return NULL;
}
/* The marker = 3 borders + 3 squares; returns the lit index or -1. */
static int marker_lit(int x, int y) {
	int lit = -1, squares = 0;
	for(int i = 0; i < nrec; i++) {
		const struct rec* q = &recs[i];
		if(q->kind != R_SOLID || q->w != LOADING_MARKER_SIZE || q->y != y)
			continue;
		int k = (q->x - x - LOADING_INDICATOR_BORDER) / LOADING_MARKER_PITCH;
		assert(q->x == x + LOADING_INDICATOR_BORDER + k * LOADING_MARKER_PITCH);
		squares++;
		if(q->rgb == LOADING_INDICATOR_LIT_RGB) {
			assert(lit < 0 || lit == k); /* every view lights the same block */
			lit = k;
		} else assert(q->rgb == LOADING_INDICATOR_UNLIT_RGB);
	}
	/* One marker per drawn view (the checkpoint draws both split halves in
	 * their own local coordinates). */
	return squares && squares % LOADING_INDICATOR_SQUARES == 0 ? lit : -1;
}
/* Every drawn rect (texts incl. their 2-px shadow) inside `safe`, except
 * full-pane backdrop quads. */
static void all_inside(struct menu_rect safe, const char* what) {
	for(int i = 0; i < nrec; i++) {
		const struct rec* q = &recs[i];
		if(q->kind == R_TEXQUAD || q->kind == R_FLT) continue; /* backdrop */
		if(q->kind == R_SOLID && q->x == 0 && q->y == 0) continue; /* wash */
		int h = q->kind == R_TEXT ? q->h + 2 : q->h;
		int w = q->kind == R_TEXT ? q->w + 2 : q->w;
		if(!(q->x >= safe.x && q->y >= safe.y && q->x + w <= safe.x + safe.w
			 && q->y + h <= safe.y + safe.h)) {
			fprintf(stderr, "%s: rect %d,%d %dx%d ('%s') outside %d,%d %dx%d\n",
				what, q->x, q->y, w, h, q->text, safe.x, safe.y, safe.w, safe.h);
			assert(!"outside the safe rect");
		}
	}
}

/* The pane shapes: local width x height, and the safe rects that must all
 * hold (a split pane's column is the same for P1's TOP and P2's BOTTOM). */
struct pane { int w, h; enum menu_pane p[2]; int np; };
static const struct pane panes[] = {
	{640, 480, {MENU_PANE_FULL}, 1},
	{854, 480, {MENU_PANE_FULL}, 1},
	{640, 240, {MENU_PANE_TOP, MENU_PANE_BOTTOM}, 2},
	{854, 240, {MENU_PANE_TOP, MENU_PANE_BOTTOM}, 2},
};
static void check_safe(const struct pane* p, const char* what) {
	for(int k = 0; k < p->np; k++)
		all_inside(menu_safe_rect(p->p[k], 0, 0, p->w, p->h), what);
}

/* ---- M / N / S ----------------------------------------------------------- */
static void case_measured_unknown(void) {
	for(unsigned pi = 0; pi < sizeof panes / sizeof panes[0]; pi++) {
		const struct pane* p = &panes[pi];
		struct loading_column c;
		loading_column_layout(p->w, p->h, &c);
		assert(c.width == LOADING_COLUMN_WIDTH_MAX);
		for(int percent = -1; percent <= 100; percent += 1) {
			clear();
			lworld_draw_loading_status(false, p->w, p->h, 0.0F, "ignored",
				"Lake House", "Loading level", percent);
			check_safe(p, "status");
			const struct rec* head = find_text("Building terrain");
			const struct rec* name = find_text("Lake House");
			assert(head && name);
			/* Left-aligned column: the icon at the column's x, heading and
			 * name beside it (r2: the lock's icon), stage/bar at the x. */
			assert(head->x == c.head_x && head->y == c.heading_y && head->size == 24);
			assert(name->x == c.head_x && name->y == c.name_y);
			assert(count_kind(R_ITEM) == 1 && recs[0].kind == R_ITEM
				   && recs[0].x == c.icon_x && recs[0].y == c.icon_y
				   && recs[0].w == LOADING_COLUMN_ICON_SIZE
				   && recs[0].rgb == BLOCK_COBBLESTONE);
			if(percent >= 0) {
				char value[8];
				snprintf(value, sizeof value, "%d%%", percent);
				const struct rec* v = find_text(value);
				const struct rec* st = find_text("Loading level");
				assert(v && st && st->x == c.x && st->y == c.stage_y);
				assert(v->x + v->w == c.x + c.width && v->y == c.stage_y);
				assert(v->rgb == 0xFFFFFF); /* white percent */
				const struct rec* track = find_solid(0x808080);
				assert(track && track->x == c.x && track->w == c.width
					   && track->y == c.bar_y && track->h == 12);
				const struct rec* fill = find_solid(0x80FF80);
				if(percent * c.width / 100 > 0)
					assert(fill && fill->x == c.x
						   && fill->w == c.width * percent / 100);
				else assert(!fill);
				assert(marker_lit(c.x, c.stage_y + 5) < 0);
			} else {
				/* Unknown: moving marker + stage, no bar, no percent. */
				assert(!any_text_has('%'));
				assert(!find_solid(0x808080) && !find_solid(0x80FF80));
				const struct rec* st = find_text("Loading level");
				assert(st && st->x == c.x + LOADING_MARKER_TEXT_DX
					   && st->y == c.stage_y);
				assert(marker_lit(c.x, c.stage_y + 5) == 0);
			}
		}
		/* The marker moves with its clock, one block per 0.4 s. */
		for(int step = 0; step < 6; step++) {
			clear();
			lworld_draw_loading_status(false, p->w, p->h, 0.4F * step + 0.05F,
				"ignored", "W", "Loading level", -1);
			assert(marker_lit(c.x, c.stage_y + 5) == step % 3);
		}
		/* Portal: never a percent and never a bar, whatever is passed. */
		const char* portal[] = {"Entering the Nether", "Leaving the Nether"};
		for(int d = 0; d < 2; d++) {
			clear();
			lworld_draw_loading_status(false, p->w, p->h, 0.0F, portal[d],
				"Lake House", "Loading level", 42);
			check_safe(p, "portal status");
			assert(find_text(portal[d]) && find_text("Building terrain"));
			assert(!any_text_has('%') && !find_solid(0x808080));
			assert(marker_lit(c.x, c.stage_y + 5) == 0);
			/* H: the portal icon (obsidian cell + the portal's purple), no
			 * item renderer (the checkpoint shares this path). */
			assert(count_kind(R_ITEM) == 0);
			const struct rec* purple = find_solid(0x8C3CDC);
			assert(purple && purple->x >= c.icon_x && purple->y >= c.icon_y
				   && purple->x + purple->w <= c.icon_x + LOADING_COLUMN_ICON_SIZE
				   && purple->y + purple->h <= c.icon_y + LOADING_COLUMN_ICON_SIZE);
			assert(find_text(portal[d])->x == c.head_x);
		}
		/* H (DESIGN-BUILD 11-22, maintainer ruling): the heading icon is
		 * the WORLD-TYPE icon -- Creative = the crafting table, Survival =
		 * cobblestone (never the grass block); an online session (a Beta
		 * server's world) is Survival whatever the last local world was. */
		for(int creative = 0; creative < 2; creative++) {
			gstate.config_creative = creative != 0;
			clear();
			lworld_draw_loading_status(false, p->w, p->h, 0.0F, "ignored",
				"Lake House", "Loading level", 40);
			if(count_kind(R_ITEM) != 1 || recs[0].kind != R_ITEM
			   || recs[0].rgb != (unsigned)(creative ? BLOCK_WORKBENCH
												   : BLOCK_COBBLESTONE)) {
				printf("FAIL [H] %s world: heading icon item %u, want %d\n",
					   creative ? "Creative" : "Survival",
					   (unsigned)recs[0].rgb,
					   creative ? BLOCK_WORKBENCH : BLOCK_COBBLESTONE);
				fflush(stdout);
				assert(!"H: the loading emblem is not the world-type icon");
			}
			assert(recs[0].x == c.icon_x && recs[0].y == c.icon_y
				   && recs[0].w == LOADING_COLUMN_ICON_SIZE);
			clear();
			lworld_draw_loading_status(true, p->w, p->h, 0.0F, "Connecting",
				"ignored", "ignored", -1);
			assert(count_kind(R_ITEM) == 1 && recs[0].kind == R_ITEM
				   && recs[0].rgb == BLOCK_COBBLESTONE
				   && "H: an online session's emblem is not cobblestone");
		}
		gstate.config_creative = false;
		/* N: the world name is kept; a long one is fitted with "...". */
		char long_name[200];
		memset(long_name, 'W', sizeof long_name - 1);
		long_name[sizeof long_name - 1] = 0;
		clear();
		lworld_draw_loading_status(false, p->w, p->h, 0.0F, "ignored",
			long_name, "Loading level", 50);
		check_safe(p, "long name");
		bool fitted = false;
		for(int i = 0; i < nrec; i++)
			if(recs[i].kind == R_TEXT && recs[i].y == c.name_y) {
				fitted = strstr(recs[i].text, "...") != NULL
					&& recs[i].x + recs[i].w <= c.x + c.width;
			}
		assert(fitted);
	}
	puts("PASS H: heading icons: world type (crafting table = Creative, "
		 "cobblestone = Survival and online; load/join), obsidian + purple "
		 "portal (travel), beside the heading");
	puts("PASS M/N/S: measured percent only with a measurement (white, at the "
		 "bar's right end, track = column), unknown = marker + stage, portal "
		 "never a percent, name kept + fitted, all inside the safe rects");
}

/* ---- T: tip == bar x/width, directly under it, one or two lines ---------- */
static uint8_t font_widths[256];
void gutil_test_set_font_widths(const uint8_t widths[256]);
static void load_font(void) {
	unsigned char* px = NULL;
	unsigned w = 0, h = 0;
	assert(lodepng_decode32_file(&px, &w, &h, "assets/font/default.png") == 0);
	beta_font_widths_rgba(px, w, h, font_widths); /* gutil_reset_font's rule */
	free(px);
	gutil_test_set_font_widths(font_widths);
}
static void case_tip_under_bar(void) {
	unsigned two_lines = 0, more_lines = 0, cases = 0;
	for(unsigned pi = 0; pi < sizeof panes / sizeof panes[0]; pi++) {
		const struct pane* p = &panes[pi];
		struct loading_column c;
		loading_column_layout(p->w, p->h, &c);
		clear();
		lworld_draw_loading_status(false, p->w, p->h, 0.0F, "ignored", "W",
			"Loading level", 50);
		const struct rec* track = find_solid(0x808080);
		const struct rec* surround = find_solid(0x202020);
		assert(track && surround);
		struct loading_tip_context ctx;
		memset(&ctx, 0, sizeof ctx);
		ctx.width = p->w;
		ctx.split_pane = p->h <= 240;
		memcpy(ctx.font, font_widths, sizeof ctx.font);
		for(int chord = 0; chord < 2; chord++) {
		for(unsigned a = 0; a < LOADING_TIP_ACTIONS; a++) {
			ctx.glyph[a] = chord ? 64 : 0;
			ctx.glyph_width[a] = chord ? 60 : 24;
		}
		for(unsigned k = 0; k < LOADING_TIPS_COUNT; k++) {
			struct loading_tip_layout l;
			bool fits = loading_tips_layout(&loading_tips[k], &ctx, &l);
			if(!fits)
				fprintf(stderr, "tip %s does not fit %dx%d (chord %d)\n",
					loading_tips[k].id, p->w, p->h, chord);
			assert(fits);
			cases++;
			/* Same x and width as the bar; directly under its surround. */
			assert(l.x == track->x && l.width == track->w);
			assert(l.y == c.tip_y && l.y > surround->y + surround->h);
			assert(l.y + l.height <= c.bottom);
			/* r2: the picture's 363-px column; a long tip is a TALLER
			 * card (more lines), never a wider one. */
			assert(l.lines >= 1 && l.lines <= LOADING_TIP_LINES_MAX);
			assert(l.height == 32 + (int)(l.lines - 1) * 24 + 24
				   || l.height == 32 + (int)(l.lines - 1) * 24 + 28);
			assert(l.icon == (loading_tips[k].item != 0)); /* split too */
			two_lines += l.lines == 2;
			more_lines += l.lines > 2;
			for(int pk = 0; pk < p->np; pk++) {
				struct menu_rect s = menu_safe_rect(p->p[pk], 0, 0, p->w, p->h);
				assert(l.x >= s.x && l.x + l.width <= s.x + s.w);
				assert(l.y >= s.y && l.y + l.height <= s.y + s.h);
			}
		}
		}
	}
	assert(two_lines > 0 && more_lines > 0); /* long tips grow downwards */
	/* The tip card is card 01's light card at exactly the layout's rect. */
	printf("PASS T: %u tip layouts == bar x/width (363) under the bar, %u "
		   "two-line, %u taller\n", cases, two_lines, more_lines);
}

/* ---- R: remote ----------------------------------------------------------- */
static char* read_file(const char* path) {
	FILE* f = __real_fopen(path, "rb");
	assert(f && "run from the repository root");
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* text = __real_malloc((size_t)n + 1);
	assert(text && fread(text, 1, (size_t)n, f) == (size_t)n);
	text[n] = 0;
	fclose(f);
	return text;
}
static char* squash(const char* s) {
	char* out = __real_malloc(strlen(s) + 1);
	size_t m = 0;
	for(; *s; s++) if(!isspace((unsigned char)*s)) out[m++] = *s;
	out[m] = 0;
	return out;
}
static void case_remote(void) {
	for(unsigned pi = 0; pi < sizeof panes / sizeof panes[0]; pi++) {
		const struct pane* p = &panes[pi];
		struct loading_column c;
		loading_column_layout(p->w, p->h, &c);
		clear();
		lworld_draw_loading_status(true, p->w, p->h, 0.9F, "Connecting",
			"LOCAL NAME", "LOCAL STAGE", 72);
		check_safe(p, "remote");
		/* No local name/stage/percent leaks into a server's loading. */
		int texts = count_kind(R_TEXT);
		assert(texts == 1 && find_text("Connecting"));
		assert(find_text("Connecting")->x == c.head_x);
		assert(marker_lit(c.x, c.stage_y + 5) == 2);
		assert(count_kind(R_SOLID) == 2 * LOADING_INDICATOR_SQUARES);
		/* The stall line + give-up hint (render2D, unchanged at y=330*scale)
		 * stay clear of the remote column. */
		float scale = (float)p->h / 480.0F;
		for(int i = 0; i < nrec; i++)
			assert(recs[i].y + recs[i].h + 2 <= (int)(330 * scale));
		/* r2 P2-3: an online dimension change (handleRespawn) names the
		 * same stage as local travel, still no number and no local name. */
		clear();
		lworld_draw_loading_status(true, p->w, p->h, 0.9F,
			"Entering the Nether", "LOCAL NAME", "LOCAL STAGE", 72);
		check_safe(p, "remote portal");
		assert(count_kind(R_TEXT) == 2 && find_text("Entering the Nether")
			   && !find_text("LOCAL NAME") && !any_text_has('%'));
		const struct rec* st = find_text("Building terrain");
		assert(st && st->x == c.x + LOADING_MARKER_TEXT_DX && st->y == c.stage_y);
		assert(marker_lit(c.x, c.stage_y + 5) == 2 && !find_solid(0x808080));
	}
	char* src = squash(read_file("source/game/gui/screen_load_world.c"));
	assert(strstr(src, squash("\"Connection stalled? You can give up and disconnect\"")));
	assert(strstr(src, squash("s_remote_hold_s>0.0F?\"Hold to give up\":\"Give up\"")));
	assert(strstr(src, squash("blocked=gstate.remote_session&&s_remote_time_on_screen>=LWORLD_REMOTE_HOLD_HINT_S")));
	puts("PASS R: remote = heading + marker in the column, no local data, clear of the unchanged give-up line/hint");
}

/* ---- P: the travel checkpoint frame -------------------------------------- */
static void case_checkpoint(void) {
	texture_terrain.data = (void*)1;
	texture_terrain.width = texture_terrain.height = 256;
	lworld_set_world_path("saves/Lake House"); /* latched on main before */
	assert(!strcmp(lworld_world_name(), "Lake House"));
	for(unsigned views = 1; views <= 2; views++)
		for(unsigned nether = 0; nether < 2; nether++) {
			uint32_t token = 0x40u * views + 2u + nether;
			int lit_seen = 0;
			for(int frame = 0; frame < 8; frame++) {
				fake_ms = 100000 + frame * 400 + 50;
				clear();
				forbidden = 0;
				counting = true;
				portal_notice_draw(token, views);
				counting = false;
				if(forbidden)
					fprintf(stderr, "checkpoint touched %s\n", forbidden_name);
				assert(forbidden == 0);
				assert(viewport_sets == (int)views + 1);
				const char* head = nether ? "Entering the Nether" : "Leaving the Nether";
				int heads = 0, names = 0, stages = 0;
				for(int i = 0; i < nrec; i++) if(recs[i].kind == R_TEXT) {
					heads += !strcmp(recs[i].text, head);
					names += !strcmp(recs[i].text, "Lake House");
					stages += !strcmp(recs[i].text, "Building terrain");
				}
				assert(heads == (int)views && names == (int)views
					   && stages == (int)views);
				assert(!any_text_has('%') && !find_solid(0x808080));
				assert(count_kind(R_CARD) == 0 && count_kind(R_ITEM) == 0);
				struct loading_column c;
				loading_column_layout(640, views == 2 ? 240 : 480, &c);
				for(unsigned v = 0; v < views; v++)
					assert(viewport_h[v] == (views == 2 ? 240 : 480)
						   && viewport_y[v] == (int)v * 240);
				const struct pane* p = &panes[views == 2 ? 2 : 0];
				check_safe(p, "checkpoint");
				int lit = marker_lit(c.x, c.stage_y + 5);
				/* One block per 0.4 s from the token's first frame. */
				assert(lit == frame % 3);
				lit_seen |= 1 << lit;
			}
			assert(lit_seen == 7);
		}
	texture_terrain.data = NULL;
	puts("PASS P: checkpoint = heading + latched name + Building terrain + "
		 "marker moving on time_get(), no percent/bar/tip, 0 world/session/"
		 "RPC/config/file/heap/tip-state calls, both halves");
}

/* ---- W: spawn search ----------------------------------------------------- */
static uint32_t spawn_probes;
static bool spawn_searching;
static void spawn_hb(void) {}
static bool spawn_progress(uint32_t* p) {
	if(!spawn_searching) return false;
	*p = spawn_probes;
	return true;
}
/* wave 2b: the spawn wait's tip painter and its registration (absent on the
 * parent: the RED is the link error, s5-RED.log). */
/* review r2 (Astra): the spawn tip's OWN layout, pinned to the picture
 * (bK-spawn.png, measured on the 640 grid; bK/astra/render_bK.py tip()):
 * card top 359, 60 high for one line and 20 more per further line, the
 * 32-px item 16 in and centred, "Tip" 14 px at +60,+12, the lines 16 px at
 * +60 from +32, 20 apart, filled greedily to 12 px from the right edge. */
#ifndef LWORLD_SPAWN_TIP_LAYOUT /* the parent: RED */
struct lworld_spawn_tip {
	int x, y, width, height;
	int icon_x, icon_y, icon_size;
	int label_x, label_y, label_size;
	int text_x, line_y[4];
	unsigned lines;
	unsigned char line_of[LOADING_TIPS_WORDS_MAX];
	int word_x[LOADING_TIPS_WORDS_MAX];
};
bool lworld_spawn_tip_layout(const struct loading_tip_layout* words, int frame_width,
	int space_width, struct lworld_spawn_tip* out) __attribute__((weak));
#endif
static const struct rec* last_card(void) {
	const struct rec* card = NULL;
	for(int i = 0; i < nrec; i++)
		if(recs[i].kind == R_CARD) card = &recs[i];
	return card;
}
/* W2 (wave 2b; DESIGN-LOCK "Loading / spawn": the locked light tip card under
 * the column): a search that lasts longer than the tip delay shows the tip
 * card at the column's x / width and the loading column's tip row, at 640
 * and 802; a short search shows none; the loading screen that follows keeps
 * the SAME card up from its first frame (the episode is not begun again, so
 * the 1.25 s delay does not start again); a later load without a search starts clean. */
static void case_spawn_tip(void) {
	int fails = 0;
#define ST(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [W2] "); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			fails++; \
		} \
	} while(0)
	if(!gstate.config_user.root) /* profiles: the tip owner's identity */
		gstate.config_user.root = json_value_init_object();
	static const int widths[2] = {640, 802};
	for(unsigned k = 0; k < 2 && !fails; k++) {
		int w = widths[k];
		frame_w = w; frame_h = 480;
		struct loading_column c;
		loading_column_layout(w, 480, &c);
		gstate.remote_session = false;
		gstate.config_creative = false;
		spawn_search_wait_set_hooks(spawn_hb, spawn_progress);
		spawn_search_wait_set_tip(lworld_spawn_tip_paint);
		loading_reason_begin_new_world(false); /* as the create flow does */
		spawn_searching = true;
		spawn_probes = 40;
		int64_t t0 = 800000 + (int64_t)k * 100000;
		const struct rec* card = NULL;
		int first_ms = -1;
		for(int ms = 0; ms <= 4000; ms += 100) {
			fake_ms = t0 + ms;
			clear();
			spawn_search_wait_idle((void*)"New World");
			card = last_card();
			if(ms < 1200)
				ST(!card, "w%d: a tip card %d ms into the search (before the "
				   "tip delay)", w, ms);
			if(card && first_ms < 0) {
				first_ms = ms;
				/* the picture's numbers (x 48 at 640); at 802 the card keeps
				 * the loading column's left edge, where the heading and the
				 * "areas checked" line above it stand */
				int ox = c.x - 48;
				ST(w != 640 || c.x == 48, "the column's x at 640 is %d", c.x);
				ST(card->x == ox + 48 && card->w == 363 && card->y == 359
				   && (card->h == 60 || card->h == 80 || card->h == 100)
				   && card->y + card->h <= c.bottom,
				   "w%d: tip card %d,%d %dx%d, want %d,359 363x60 (80 / 100 "
				   "with two / three lines), ending by %d", w, card->x, card->y,
				   card->w, card->h, ox + 48, c.bottom);
				const struct rec* label = find_text("Tip");
				ST(label && label->x == ox + 108 && label->y == 371 && label->size == 14,
				   "w%d: \"Tip\" at %d,%d %d px, want %d,371 14 px", w,
				   label ? label->x : -1, label ? label->y : -1,
				   label ? label->size : -1, ox + 108);
				const struct rec* icon = NULL;
				int first_word_x = -1, first_word_y = -1, word_rows = 0, last_row = -1;
				for(int i = 0; i < nrec; i++) {
					if(recs[i].kind == R_ITEM && recs[i].y >= 359) icon = &recs[i];
					if(recs[i].kind == R_TEXT && recs[i].y > 371 && recs[i].y < 359 + card->h
					   && recs[i].x >= ox + 108 && recs[i].x < ox + 48 + 363) {
						if(first_word_x < 0) { first_word_x = recs[i].x; first_word_y = recs[i].y; }
						if(recs[i].y != last_row) { word_rows++; last_row = recs[i].y; }
						ST(recs[i].size == 16 && (recs[i].y - 391) % 20 == 0
						   && recs[i].x + recs[i].w <= ox + 48 + 363 - 12,
						   "w%d: tip word \"%s\" at %d,%d %d px wide", w,
						   recs[i].text, recs[i].x, recs[i].y, recs[i].w);
					}
				}
				ST(first_word_x == ox + 108 && first_word_y == 391
				   && card->h == 60 + 20 * (word_rows - 1),
				   "w%d: the tip's words start at %d,%d on %d row(s) in a card "
				   "%d high", w, first_word_x, first_word_y, word_rows, card->h);
				ST(icon && icon->x == ox + 64 && icon->w == 32
				   && icon->y == 359 + (card->h - 32) / 2,
				   "w%d: the tip's item at %d,%d size %d, want %d,%d 32", w,
				   icon ? icon->x : -1, icon ? icon->y : -1, icon ? icon->w : -1,
				   ox + 64, 359 + (card->h - 32) / 2);
				ST(find_text("Finding a spawn point") != NULL
				   && find_text("40 areas checked") != NULL,
				   "w%d: the tip replaced the spawn words", w);
			}
		}
		ST(first_ms >= 1200 && first_ms <= 2000,
		   "w%d: the tip card came up at %d ms (want after the 1.25 s delay)",
		   w, first_ms);
		struct rec shown = card ? *card : (struct rec) {0};
		/* the search ends; the loading screen opens 100 ms later */
		spawn_searching = false;
		fake_ms = t0 + 4100;
		lworld_set_world_path("saves/New World");
		screen_load_world.reset(&screen_load_world, w, 480);
		clear();
		screen_load_world.render2D(&screen_load_world, w, 480);
		const struct rec* after = last_card();
		/* round 3 (Astra r2 + Opus B1): the SAME card, in the same place:
		 * x, y, width AND height, on the loading screen's first frame and
		 * on its later frames (round 2 had dropped y / h here) */
		ST(after && card && after->x == shown.x && after->y == shown.y
		   && after->w == shown.w && after->h == shown.h
		   && find_text("Tip") != NULL,
		   "w%d: the loading screen's first frame dropped or moved the tip "
		   "the search was showing (%d,%d %dx%d -> %d,%d %dx%d)", w, shown.x,
		   shown.y, shown.w, shown.h, after ? after->x : -1, after ? after->y : -1,
		   after ? after->w : -1, after ? after->h : -1);
		for(int later = 300; later <= 900; later += 300) {
			fake_ms = t0 + 4100 + later;
			clear();
			screen_load_world.render2D(&screen_load_world, w, 480);
			after = last_card();
			ST(after && after->x == shown.x && after->y == shown.y
			   && after->w == shown.w && after->h == shown.h,
			   "w%d: %d ms into the loading screen the tip moved (%d,%d %dx%d)",
			   w, later, after ? after->x : -1, after ? after->y : -1,
			   after ? after->w : -1, after ? after->h : -1);
		}
		/* a load with no search before it: no tip on its first frame */
		loading_reason_end(0);
		loading_reason_begin(0, LOAD_SAVE);
		fake_ms = t0 + 20000;
		screen_load_world.reset(&screen_load_world, w, 480);
		clear();
		screen_load_world.render2D(&screen_load_world, w, 480);
		ST(!last_card(), "w%d: a load without a search shows a tip on its "
		   "first frame", w);
		/* a short search (under the delay): never a card */
		loading_reason_begin_new_world(true);
		bool mode = false;
		ST(loading_reason_new_world_mode(&mode) && mode,
		   "w%d: the new world's mode is not named for the search", w);
		spawn_searching = true;
		for(int ms = 0; ms <= 900; ms += 100) {
			fake_ms = t0 + 40000 + ms;
			clear();
			spawn_search_wait_idle((void*)"New World");
			ST(!last_card(), "w%d: a %d ms search drew a tip card", w, ms);
		}
		spawn_searching = false;
		loading_reason_end(0);
		ST(!loading_reason_new_world_mode(&mode), "w%d: the named mode "
		   "outlived its episode", w);
	}
	/* the create flow begins the episode before the search, ends it on both
	 * failure exits, and does not restart it for the load (source pins: the
	 * flow needs the server thread) */
	{
		FILE* f = fopen("source/game/gui/screen_select_world.c", "rb");
		static char src[400000];
		size_t n = f ? fread(src, 1, sizeof src - 1, f) : 0;
		if(f) fclose(f);
		src[n] = 0;
		const char* begin = strstr(src, "loading_reason_begin_new_world(creative);");
		const char* search = strstr(src, "server_local_create_spawns(\n")
			? strstr(src, "server_local_create_spawns(\n")
			: strstr(src, "server_local_create_spawns(\r\n");
		const char* keep = strstr(src, "if(loading_reason_get(0) != NEW_WORLD)");
		ST(begin && search && keep && begin < search && search < keep,
		   "screen_select_world.c: the NEW_WORLD episode does not begin before "
		   "the spawn search / is restarted for the load");
	}
	/* the picture's own tip, laid out by the spawn layout with the real
	 * font: ONE line, the card 60 high, the line 268 px of ink like the
	 * picture's (x 108..375) */
	ST(lworld_spawn_tip_layout != NULL, "no spawn tip layout of its own "
	   "(lworld_spawn_tip_layout)");
	if(lworld_spawn_tip_layout) {
		static const struct loading_tip picture = {"PIC",
			"One log makes four planks.", LOADING_TIP_SURVIVAL, 17, 0};
		struct loading_tip_context ctx;
		memset(&ctx, 0, sizeof ctx);
		ctx.width = 640;
		memcpy(ctx.font, font_widths, sizeof ctx.font);
		struct loading_tip_layout words;
		struct lworld_spawn_tip t;
		memset(&t, 0, sizeof t);
		bool ok = loading_tips_layout(&picture, &ctx, &words)
			&& lworld_spawn_tip_layout(&words, 640, gutil_font_width(" ", 16), &t);
		int right = ok ? t.word_x[words.count - 1] + words.tokens[words.count - 1].width : -1;
		ST(ok && t.x == 48 && t.y == 359 && t.width == 363 && t.height == 60
		   && t.lines == 1 && t.icon_x == 64 && t.icon_y == 373 && t.icon_size == 32
		   && t.label_x == 108 && t.label_y == 371 && t.label_size == 14
		   && t.text_x == 108 && t.line_y[0] == 391,
		   "the picture's tip: card %d,%d %dx%d, %u line(s), icon %d,%d, label "
		   "%d,%d, text %d,%d", t.x, t.y, t.width, t.height, t.lines, t.icon_x,
		   t.icon_y, t.label_x, t.label_y, t.text_x, t.line_y[0]);
		/* PARITY-TEXT: Beta's line, not the picture's. A space advances 4
		 * Beta px [FontRenderer.java:55-59]; the shipped font's advances
		 * summed by that rule give "One log makes four planks." 127 px, 254
		 * at 2x, so the line ends at 108 + 254 = 362. The picture's 268 px
		 * (ink to 375) was drawn with wider spaces; the old 5-px space ended
		 * the game's line at 370. The 8 px gap to the picture is a Beta
		 * difference for the maintainer to sign, not a game fault. */
		ST(right >= 108 + 254 - 6 && right <= 108 + 254 + 6,
		   "the line ends at x %d, Beta's at 362 (the picture's ink at 375)", right);
		/* round 3 (lead ruling: the library's real tips stay): every real
		 * tip in this card is 60 high when it fits one line and 20 more per
		 * further line; the library has tips of both kinds, S07 is two */
		unsigned one_line = 0, more_lines = 0;
		for(unsigned k = 0; k < LOADING_TIPS_COUNT; k++) {
			struct lworld_spawn_tip real;
			memset(&real, 0, sizeof real);
			for(unsigned a = 0; a < LOADING_TIP_ACTIONS; a++) {
				ctx.glyph[a] = 0;
				ctx.glyph_width[a] = 24;
			}
			if(!loading_tips_layout(&loading_tips[k], &ctx, &words)
			   || !lworld_spawn_tip_layout(&words, 640, gutil_font_width(" ", 16), &real))
				continue;
			ST(real.height == 60 + 20 * (int)(real.lines - 1) && real.y == 359
			   && real.y + real.height <= 456,
			   "tip %s: %u line(s) in a card %d high", loading_tips[k].id,
			   real.lines, real.height);
			if(real.lines == 1) one_line++; else more_lines++;
			if(!strcmp(loading_tips[k].id, "S07"))
				ST(real.lines == 2 && real.height == 80, "S07: %u line(s), %d high",
				   real.lines, real.height);
		}
		ST(one_line > 0 && more_lines > 0, "real tips: %u of one line, %u of more",
		   one_line, more_lines);
		/* a long tip wraps greedily: 20 px a line, never past 12 px inside */
		static const struct loading_tip longer = {"LNG",
			"Start with wood: one log makes four planks.", LOADING_TIP_SURVIVAL, 17, 0};
		memset(&t, 0, sizeof t);
		ok = loading_tips_layout(&longer, &ctx, &words)
			&& lworld_spawn_tip_layout(&words, 640, gutil_font_width(" ", 16), &t);
		ST(ok && t.lines == 2 && t.height == 80 && t.line_y[1] == 411
		   && t.icon_y == 359 + 24, "the long tip: %u line(s), card %d high",
		   t.lines, t.height);
		for(unsigned k = 0; ok && k < words.count; k++)
			ST(t.word_x[k] + words.tokens[k].width <= 48 + 363 - 12,
			   "the long tip's word %u ends at %d", k,
			   t.word_x[k] + words.tokens[k].width);
	}
	spawn_search_wait_set_hooks(NULL, NULL);
	spawn_search_wait_set_tip(NULL);
	frame_w = 640; frame_h = 480;
#undef ST
	if(fails) {
		printf("loading states W2: %d FAIL\n", fails);
		exit(1);
	}
	puts("PASS W2: a long spawn search shows the locked tip card under the "
		 "column (640 + 802), a short one none; the loading screen keeps the "
		 "same card from its first frame");
}
static void case_spawn(void) {
	frame_w = 640; frame_h = 480;
	struct loading_column c;
	loading_column_layout(640, 480, &c);
	spawn_search_wait_set_hooks(spawn_hb, spawn_progress);
	spawn_searching = true;
	int lit_seen = 0;
	for(int k = 0; k < 6; k++) {
		spawn_probes = (uint32_t)(12 + k);
		fake_ms = 200000 + k * 400 + 100; /* >= 66 ms between presents */
		clear();
		spawn_search_wait_idle((void*)"New World");
		char want[64];
		snprintf(want, sizeof want, "%u areas checked", (unsigned)spawn_probes);
		const struct rec* t = find_text(want);
		assert(t && t->x == c.x + LOADING_MARKER_TEXT_DX && t->y == c.stage_y);
		/* r2 (bK-spawn.png): heading + compass icon + the world's name. */
		const struct rec* h = find_text("Finding a spawn point");
		const struct rec* n = find_text("New World");
		assert(h && h->x == c.head_x && h->y == c.heading_y && h->size == 24);
		assert(n && n->x == c.head_x && n->y == c.name_y && n->rgb == 0xC0C0C0);
		assert(count_kind(R_ITEM) == 1);
		for(int i = 0; i < nrec; i++) if(recs[i].kind == R_ITEM)
			assert(recs[i].x == c.icon_x && recs[i].y == c.icon_y
				   && recs[i].rgb == ITEM_COMPASS);
		int lit = marker_lit(c.x, c.stage_y + 5);
		assert(lit >= 0);
		lit_seen |= 1 << lit;
		check_safe(&panes[0], "spawn");
	}
	assert(lit_seen == 7);
	spawn_searching = false;
	spawn_search_wait_set_hooks(NULL, NULL);
	puts("PASS W: spawn search = compass + heading + world name, \"N areas "
		 "checked\" on the column's stage row with a moving marker");
}

/* ---- C: the storage left-note on card 01's typed opener ------------------ */
int screen_confirm_test_highlight(void);
struct gutil_button_bounds screen_confirm_test_button(int k);
bool screen_confirm_test_typed(void);
int screen_confirm_test_lines(const char* text[3], int y[3],
	const char** yes_label, const char** no_label, int* safe_answer);
static int answers, answered_yes;
static void note_cb(bool yes) { answers++; answered_yes = yes; }
/* The opener exactly as main.c builds it (the source guard below pins
 * main.c to these fields, word for word). */
static void open_note(void) {
	screen_confirm_setup_subject(&(struct screen_confirm_spec) {
		.title = "Worlds not moved",
		.subject = "3 worlds were not moved",
		.consequence = "They are still in sd:/saves",
		.yes_label = STORAGE_LEFT_NOTE_OK,
		.no_label = STORAGE_LEFT_NOTE_LATER,
		.safe_answer = SCREEN_CONFIRM_ANSWER_YES,
		.cb = note_cb,
		.destructive = false,
		.settled_pointer = true,
	});
	screen_confirm.reset(&screen_confirm, 640, 480);
	answers = 0;
	memset(held, 0, sizeof held);
	memset(edge, 0, sizeof edge);
}
static void frame(bool valid, float x, float y, bool a, bool left, bool right) {
	ptr_valid = valid; ptr_x = x; ptr_y = y;
	memset(edge, 0, sizeof edge);
	edge[IB_GUI_CLICK] = a;
	held[IB_GUI_CLICK] = a;
	edge[IB_GUI_LEFT] = left;
	edge[IB_GUI_RIGHT] = right;
	screen_confirm.update(&screen_confirm, 1.0F / 60);
	held[IB_GUI_CLICK] = false;
}
static void centre(int k, float* x, float* y) {
	struct gutil_button_bounds b = screen_confirm_test_button(k);
	*x = b.x + b.width / 2.0F;
	*y = b.y + b.height / 2.0F;
}
static void case_storage_note(void) {
	frame_w = 640; frame_h = 480;
	float okx, oky, rmx, rmy;
	/* Opens typed, on its safe answer OK, with the same words. */
	open_note();
	assert(screen_confirm_test_typed());
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	const char* yes = NULL; const char* no = NULL; int safe = -1;
	const char* lines[3];
	screen_confirm_test_lines(lines, NULL, &yes, &no, &safe);
	assert(!strcmp(yes, "OK") && !strcmp(no, "Remind me")
		   && safe == SCREEN_CONFIRM_ANSWER_YES);
	assert(!strcmp(lines[1], "3 worlds were not moved"));
	centre(SCREEN_CONFIRM_ANSWER_YES, &okx, &oky);
	centre(SCREEN_CONFIRM_ANSWER_NO, &rmx, &rmy);
	/* (5) Pointer off screen: D-pad + A answers what it chose. */
	frame(false, 0, 0, true, false, false);
	assert(answers == 1 && answered_yes);
	open_note();
	frame(false, 0, 0, false, false, true);
	frame(false, 0, 0, true, false, false);
	assert(answers == 1 && !answered_yes);
	/* Resting on OK (settled), A: OK. */
	open_note();
	frame(true, okx, oky, false, false, false);
	frame(true, okx, oky, true, false, false);
	assert(answers == 1 && answered_yes);
	/* r2 (Sol R-UI12a P1-2): the pointer checklist at this opener, with
	 * the shared settled-pointer rule (card 10's gutil_settled_activate):
	 * with the pointer on screen only an answer the pointer has RESTED on +
	 * a fresh A answers; everything else does nothing. */
	/* (2) the pointer moves onto Remind me and A in that same frame:
	 * nothing; after a full settled frame, a fresh A answers Remind me. */
	open_note();
	frame(true, okx, oky, false, false, false);
	frame(true, rmx, rmy, true, false, false);
	assert(answers == 0);
	frame(true, rmx, rmy, false, false, false);
	frame(true, rmx, rmy, true, false, false);
	assert(answers == 1 && !answered_yes);
	/* (3) pointer over blank space (backdrop corner), A: nothing -- not even
	 * the safe answer -- however long it rests there.
	 * UI12-T (Astra R-UI12c): the check follows EACH attempted activation.
	 * An answer clears the card's callback, so on a rule that answers here
	 * a later update would run on the closed card and crash before a
	 * check placed after the loop could report it. */
	open_note();
	for(int k = 0; k < 4; k++) {
		frame(true, 4, 4, false, false, false);
		assert(answers == 0);
		frame(true, 4, 4, true, false, false);
		assert(answers == 0);
	}
	/* ... and over the card above the answers. */
	frame(true, (okx + rmx) / 2.0F, oky - 60, false, false, false);
	assert(answers == 0);
	frame(true, (okx + rmx) / 2.0F, oky - 60, true, false, false);
	assert(answers == 0);
	/* (1) pointer resting on OK, D-pad to Remind me, A: nothing acts on
	 * Remind me (the press only brings the highlight back under the
	 * pointer), and the next fresh A answers OK, the rested one. */
	open_note();
	frame(true, okx, oky, false, false, false);
	frame(true, okx, oky, false, false, true);
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
	frame(true, okx, oky, true, false, false);
	assert(answers == 0
		   && screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	frame(true, okx, oky, false, false, false);
	frame(true, okx, oky, true, false, false);
	assert(answers == 1 && answered_yes);
	/* (4) pointer lost one frame with a D-pad press that frame: the loss
	 * frame ends on the SAFE answer (OK); reacquired over Remind me + A:
	 * nothing (the reacquire frame never answers). */
	open_note();
	frame(true, rmx, rmy, false, false, false);
	frame(false, 0, 0, false, true, false);
	assert(answers == 0
		   && screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	frame(true, rmx, rmy, true, false, false);
	assert(answers == 0);
	/* Release, rest, fresh A: a reacquired pointer that has not moved does
	 * not own the highlight, so this press only brings the highlight under
	 * it (card 10's rule 1); the next fresh A answers what it rests on. */
	frame(true, rmx, rmy, false, false, false);
	frame(true, rmx, rmy, true, false, false);
	assert(answers == 0
		   && screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
	frame(true, rmx, rmy, false, false, false);
	frame(true, rmx, rmy, true, false, false);
	assert(answers == 1 && !answered_yes);
	/* (6) split: n/a -- the note is a front-end screen, Player 1 only. */
	puts("PASS C: storage note typed, opens on OK, words/answers/callback "
		 "unchanged; settled-pointer rule: (1) D-pad target never acts under "
		 "the pointer, (2) arrival+A nothing, (3) blank/card+A nothing, (4) "
		 "loss frame ends on OK and the reacquire never answers, (5) pointer "
		 "off: D-pad + A");

	/* The source guard: main.c builds exactly this spec with the real
	 * callback, and the legacy two-line opener is gone. */
	char* main_c = squash(read_file("source/main.c"));
	const char* spec = strstr(main_c, squash(
		"screen_confirm_setup_subject(&(struct screen_confirm_spec) {"
		".title = \"Worlds not moved\","
		".subject = s_storage_left_note[0],"
		".consequence = s_storage_left_note[1],"
		".yes_label = STORAGE_LEFT_NOTE_OK,"
		".no_label = STORAGE_LEFT_NOTE_LATER,"
		".safe_answer = SCREEN_CONFIRM_ANSWER_YES,"
		".cb = storage_left_note_answer,"
		".destructive = false,"
		".settled_pointer = true,"
		"});screen_set(&screen_confirm);"));
	assert(spec && "main.c storage note is not the typed opener");
	assert(!strstr(main_c, "screen_confirm_setup(s_storage_left_note"));
	/* The callback itself is unchanged (OK saves the answer; both clear the
	 * note and go to the title). */
	assert(strstr(main_c, squash(
		"static void storage_left_note_answer(bool ok) {"
		"if(ok && !storage_migration_left_shown(storage_home()))")));
	puts("PASS C2: main.c opens the note through the typed spec, callback kept");
}

/* ---- X: an ONLINE portal travel stalls; the held give-up disconnects ----- */
static void case_remote_travel_give_up(void) {
	frame_w = 640; frame_h = 480;
	struct loading_column c;
	loading_column_layout(640, 480, &c);
	fake_world = true;
	texture_terrain.data = NULL;
	gstate.remote_session = true;
	gstate.world_load_failed = false;
	gstate.world_loaded = true;
	gstate.world_switch_pending = true; /* the server's respawn is loading */
	gstate.remote_disconnect_requested = false;
	gstate.players[0].current_screen = &screen_load_world;
	/* NetClientHandler.handleRespawn with a changed dimension opens the
	 * terrain screen (client_interface.c clin_portal_loading_begin). */
	loading_reason_begin(0, PORTAL_IN);
	screen_load_world.reset(&screen_load_world, 640, 480);
	memset(held, 0, sizeof held);
	memset(edge, 0, sizeof edge);
	ptr_valid = false;
	const float dt = 1.0F / 60;
	/* 11 s on the screen with no input and no progress: still loading
	 * (the 30 s automatic stall escape has not fired). */
	for(int f = 0; f < 11 * 60; f++) {
		screen_load_world.update(&screen_load_world, dt);
		assert(!gstate.remote_disconnect_requested);
	}
	/* The stalled screen: the travel heading + "Building terrain" + the
	 * marker, the stall line and the give-up hint; no number, no bar. */
	clear();
	fake_ms = 300000;
	screen_load_world.render2D(&screen_load_world, 640, 480);
	assert(find_text("Entering the Nether")
		   && find_text("Entering the Nether")->x == c.head_x);
	const struct rec* st = find_text("Building terrain");
	assert(st && st->x == c.x + LOADING_MARKER_TEXT_DX && st->y == c.stage_y);
	assert(find_text("Connection stalled? You can give up and disconnect"));
	/* (the hint row's "Give up" / "Hold to give up" words are drawn inside
	 * gui_util.c and are pinned at the source in case R) */
	assert(!any_text_has('%') && !find_solid(0x808080));
	assert(marker_lit(c.x, c.stage_y + 5) >= 0);
	/* A short press does nothing; holding the give-up button for 2 s
	 * disconnects. */
	held[IB_INVENTORY] = true;
	for(int f = 0; f < 30; f++)
		screen_load_world.update(&screen_load_world, dt);
	held[IB_INVENTORY] = false;
	screen_load_world.update(&screen_load_world, dt);
	assert(!gstate.remote_disconnect_requested && unloads == 0);
	held[IB_INVENTORY] = true;
	screen_load_world.update(&screen_load_world, dt);
	int f = 0;
	for(; f < 3 * 60 && !gstate.remote_disconnect_requested; f++)
		screen_load_world.update(&screen_load_world, dt);
	held[IB_INVENTORY] = false;
	assert(gstate.remote_disconnect_requested && f >= 2 * 60 - 2);
	assert(!strcmp(gstate.remote_disconnect_reason, "Connection stalled"));
	assert(unloads == 1 && force_resets == 1 && drains == 1);
	assert(loading_reason_get(0) == UNKNOWN); /* the travel episode ended */
	printf("PASS X: online portal travel stalls on \"Building terrain\" + "
		   "marker; held give-up disconnects after %d more frames (%u screen sets)\n",
		   f, screen_sets);
	gstate.remote_session = false;
	gstate.world_switch_pending = false;
	gstate.remote_disconnect_requested = false;
	gstate.players[0].current_screen = NULL;
	fake_world = false;
}

/* ---- JP: Player 2's joining pane (r20 join-split) ---------------------- */
#include "game/split_layout.h"
#include "platform/input_inventory.h"
static void jp_fail(const char* what, int got, int want) {
	fprintf(stderr, "FAIL [JP] %s: got %d, want %d\n", what, got, want);
	assert(!"JP");
}
#define JP_EQ(what, got, want) \
	do { if((got) != (want)) jp_fail(what, (int)(got), (int)(want)); } while(0)
static bool jp_step(struct loading_join_pane_state* s, bool wanted, int h,
	bool back, float dt, struct loading_join_pane_out* o) {
	loading_join_pane_step(s, wanted, h, back, dt, o);
	return o->cancel;
}
/* JP1: the picture's numbers (r20/fable/render_r20_fable.py join_split), at
 * 640 and at the 16:9 frame's 802 (ox 81), in the LOWER pane (b = 12). */
static void jp_layout(void) {
	static const int widths[] = {640, 802};
	JP_EQ("b of the lower pane", LOADING_JOIN_PANE_BOTTOM_B,
		menu_pane_base(MENU_PANE_BOTTOM));
	JP_EQ("b of the upper pane", LOADING_JOIN_PANE_TOP_B,
		menu_pane_base(MENU_PANE_TOP));
	JP_EQ("hint glyph row", LOADING_JOIN_PANE_HINT_GLYPH_DY,
		MENU_PANE_HINT_GLYPH_DY);
	JP_EQ("hint text row", LOADING_JOIN_PANE_HINT_TEXT_DY,
		MENU_PANE_HINT_TEXT_DY);
	for(unsigned k = 0; k < 2; k++) {
		int w = widths[k], ox = menu_frame_ox(w), b = 12;
		struct loading_column c;
		loading_join_pane_layout(w, true, &c);
		JP_EQ("emblem x", c.icon_x, ox + 51);
		JP_EQ("emblem y", c.icon_y, b + 7);
		JP_EQ("heading x", c.head_x, ox + 108);
		JP_EQ("heading y", c.heading_y, b + 4);
		JP_EQ("heading size", c.heading_size, 24);
		JP_EQ("name y", c.name_y, b + 34);
		JP_EQ("stage y", c.stage_y, b + 66);
		JP_EQ("column x", c.x, ox + 48);
		JP_EQ("column width", c.width, 363);
		JP_EQ("tip y", c.tip_y, b + 96);
		JP_EQ("tip floor", c.bottom, b + 176);
		struct loading_column top;
		loading_join_pane_layout(w, false, &top);
		JP_EQ("upper pane heading y", top.heading_y, 24 + 4);
		JP_EQ("upper pane tip y", top.tip_y, 24 + 96);
	}
	puts("PASS JP1: the joining pane's column == the r20 picture's numbers at 640 and 802");
}
/* JP2: the REAL pane draw: the world-type emblem, the three lines, the
 * marker, the tip card of owner 1 in the pane's column, nothing under the
 * hint row's glyph line except the hint row, and the hint row itself. */
static void jp_draw(void) {
	static const int widths[] = {640, 802};
	for(unsigned k = 0; k < 2; k++)
		for(int creative = 0; creative < 2; creative++) {
			int w = widths[k], ox = menu_frame_ox(w), b = 12;
			frame_w = w; frame_h = 480;
			gstate.remote_session = false;
			gstate.config_creative = creative;
			if(!gstate.config_user.root) /* profiles: the tip owner's identity */
				gstate.config_user.root = json_value_init_object();
			lworld_set_world_path("saves/Lake House");
			lworld_join_pane_end();
			lworld_join_pane_begin();
			JP_EQ("owner 1 reason", loading_reason_get(1), SPLIT_START);
			lworld_join_pane_begin(); /* safe to repeat */
			clear();
			fake_ms = 500000;
			struct input_player_frame pf;
			memset(&pf, 0, sizeof pf);
			pf.connected = true;
			for(int g = 0; g < IB_COUNT; g++) pf.glyphs[g] = -1;
			pf.glyphs[IB_INVENTORY] = 1;
			lworld_render_join_pane(w, 240, 0.0F, 0, &pf);
			const struct rec* icon = NULL;
			for(int i = 0; i < nrec; i++)
				if(recs[i].kind == R_ITEM && recs[i].w == 40) icon = &recs[i];
			assert(icon);
			JP_EQ("emblem drawn x", icon->x, ox + 51);
			JP_EQ("emblem drawn y", icon->y, b + 7);
			JP_EQ("emblem item", icon->rgb,
				creative ? BLOCK_WORKBENCH : BLOCK_COBBLESTONE);
			const struct rec* head = find_text("Joining as Player 2");
			assert(head);
			JP_EQ("heading drawn x", head->x, ox + 108);
			JP_EQ("heading drawn y", head->y, b + 4);
			JP_EQ("heading drawn size", head->size, 24);
			const struct rec* name = find_text("Lake House");
			assert(name);
			JP_EQ("name drawn x", name->x, ox + 108);
			JP_EQ("name drawn y", name->y, b + 34);
			JP_EQ("name ink", name->rgb, 0xC0C0C0);
			const struct rec* stage = find_text("Waiting for terrain");
			assert(stage);
			JP_EQ("stage drawn x", stage->x, ox + 48 + LOADING_MARKER_TEXT_DX);
			JP_EQ("stage drawn y", stage->y, b + 66);
			JP_EQ("marker", marker_lit(ox + 48, b + 66 + 5), 0);
			assert(!any_text_has('%') && !find_solid(0x808080)); /* no bar */
			assert(!find_text("Loading level") && !find_text("Building terrain"));
			/* the marker moves on the pane's own clock */
			clear();
			lworld_render_join_pane(w, 240, 0.5F, 500, &pf);
			JP_EQ("marker at 0.5 s", marker_lit(ox + 48, b + 66 + 5), 1);
			/* after the tip gate (1.25 s visible) a tip card: the column's x
			 * and width, top b + 96, ending above the hint glyph row */
			const struct rec* card = NULL;
			for(int ms = 600; ms <= 3000 && !card; ms += 100) {
				clear();
				lworld_render_join_pane(w, 240, ms / 1000.0F, (uint64_t)ms, &pf);
				for(int i = 0; i < nrec; i++)
					if(recs[i].kind == R_CARD) card = &recs[i];
			}
			assert(card && "a tip card appears in the joining pane");
			JP_EQ("tip card x", card->x, ox + 48);
			JP_EQ("tip card y", card->y, b + 96);
			JP_EQ("tip card width", card->w, 363);
			assert(card->y + card->h <= b + 176);
			/* everything the pane draws (words, card, marker, emblem) stays
			 * above the hint row's glyph line and inside the lower pane's
			 * safe rectangle; the hint row is checked from its own layout */
			struct menu_rect safe = menu_safe_rect(MENU_PANE_BOTTOM, 0, 0, w, 240);
			for(int i = 0; i < nrec; i++) {
				const struct rec* q = &recs[i];
				if(q->kind == R_TEXQUAD || q->kind == R_FLT) continue;
				if(q->kind == R_SOLID && q->x == 0 && q->y == 0) continue;
				int h = q->kind == R_TEXT ? q->h + 2 : q->h;
				if(q->y + h > b + LOADING_JOIN_PANE_HINT_GLYPH_DY
				   || q->y < safe.y || q->x < safe.x
				   || q->x + q->w > safe.x + safe.w) {
					fprintf(stderr, "FAIL [JP] rect %d,%d %dx%d ('%s') leaves "
						"the pane's content rows\n", q->x, q->y, q->w, h, q->text);
					assert(!"JP rows");
				}
			}
			lworld_join_pane_end();
			JP_EQ("owner 1 reason after the pane", loading_reason_get(1), UNKNOWN);
			lworld_join_pane_end(); /* safe to repeat */
		}
	gstate.config_creative = false;
	frame_w = 640; frame_h = 480;
	puts("PASS JP2: the pane draws emblem (world type), heading, name, marker + "
		 "\"Waiting for terrain\" and owner 1's tip at the picture's rows, 640 and 802");
}
/* JP3: the pane's own hint row: one hint, "Cancel" on Player 2's Back, glyph
 * row b + 178, words b + 182, centred on the pane, for each pad family. */
static void jp_hint(void) {
	/* a plain cell, another cell, a chord (modifier + button) */
	static const int glyphs[] = {0, 1, 64};
	static const int widths[] = {640, 802};
	for(unsigned k = 0; k < 2; k++)
		for(unsigned p = 0; p < 3; p++) {
			int w = widths[k], b = 12;
			struct input_player_frame f;
			memset(&f, 0, sizeof f);
			f.connected = true;
			for(int g = 0; g < IB_COUNT; g++) f.glyphs[g] = -1;
			f.glyphs[IB_INVENTORY] = glyphs[p];
			struct gutil_hint_row row;
			assert(lworld_join_pane_hint(&f, w, &row));
			JP_EQ("hint cells", row.count, 1);
			assert(!strcmp(row.cells[0].label, "Cancel"));
			JP_EQ("hint glyph", row.cells[0].glyph[0], glyphs[p]);
			JP_EQ("hint glyph row", row.glyph_y, b + 178);
			JP_EQ("hint text row", row.text_y, b + 182);
			assert(!row.labels_dropped && row.omitted_count == 0);
			int left = row.cells[0].rect.x;
			int right = row.cells[0].rect.x + row.cells[0].rect.width;
			assert(abs((left + right) / 2 - w / 2) <= 1); /* centred */
			assert(row.glyph_y + 24 <= 240 - MENU_SAFE_OUTER_Y);
			/* a controller with no Back glyph: no row rather than a bare word */
			f.glyphs[IB_INVENTORY] = -1;
			assert(!lworld_join_pane_hint(&f, w, &row));
		}
	struct gutil_hint_row none;
	assert(!lworld_join_pane_hint(NULL, 640, &none));
	puts("PASS JP3: the pane's hint row is \"Cancel\" on Back, glyphs b+178, words b+182, 640 and 802");
}
/* JP4: which tips the pane shows: only one- and two-line cards (they end by
 * b + 176); a taller tip is refused, never drawn over the hint row. */
static void jp_tips(void) {
	static const int widths[] = {640, 802};
	unsigned one = 0, two = 0, refused = 0;
	for(unsigned k = 0; k < 2; k++) {
		int w = widths[k], ox = menu_frame_ox(w), b = 12;
		struct loading_tip_context ctx, plain;
		memset(&ctx, 0, sizeof ctx);
		ctx.width = w;
		ctx.split_pane = true;
		ctx.join_pane = true;
		memcpy(ctx.font, font_widths, sizeof ctx.font);
		for(unsigned a = 0; a < LOADING_TIP_ACTIONS; a++) {
			ctx.glyph[a] = 0;
			ctx.glyph_width[a] = 24;
		}
		plain = ctx;
		plain.join_pane = false;
		for(unsigned t = 0; t < LOADING_TIPS_COUNT; t++) {
			struct loading_tip_layout l, ordinary;
			bool fits = loading_tips_layout(&loading_tips[t], &ctx, &l);
			if(!fits) {
				/* refused only for its height: three lines or more, or two
				 * lines ending in a glyph (84 rows) */
				refused++;
				continue;
			}
			JP_EQ("tip x", l.x, ox + 48);
			JP_EQ("tip width", l.width, 363);
			JP_EQ("tip y", l.y, b + 96);
			assert(l.lines == 1 || l.lines == 2);
			assert(l.y + l.height <= b + 176);
			one += l.lines == 1;
			two += l.lines == 2;
			/* the same words wrap the same way as in an ordinary 640 pane */
			if(w == 640 && loading_tips_layout(&loading_tips[t], &plain, &ordinary))
				JP_EQ("same wrap as the ordinary pane", l.lines, ordinary.lines);
		}
		/* join_pane without split_pane is the ordinary full-screen column */
		struct loading_tip_context full = ctx;
		struct loading_tip_layout fl;
		full.split_pane = false;
		struct loading_column fc;
		loading_column_layout(w, 480, &fc);
		assert(loading_tips_layout(&loading_tips[0], &full, &fl));
		JP_EQ("full-screen tip y", fl.y, fc.tip_y);
	}
	assert(one > 0 && two > 0 && refused > 0);
	printf("PASS JP4: joining-pane tips: %u one-line, %u two-line, %u too tall "
		   "(not shown), all ending above the hint row\n", one, two, refused);
}
/* JP5: WHEN the pane is up (loading_join_pane_wanted) and its frame steps
 * (loading_join_pane_step), driven through the REAL split layout exactly as
 * main.c does: view_count stays 1, the layout opens the lower half. */
static void jp_state(void) {
	const struct loading_join_pane_in base = {.local_world = true,
		.world_ready = true, .host_ingame = true, .tall = true, .joining = true};
	assert(loading_join_pane_wanted(&base));
	assert(!loading_join_pane_wanted(NULL));
	struct loading_join_pane_in v;
#define JP_OFF(field, value, why) \
	do { v = base; v.field = value; \
		 if(loading_join_pane_wanted(&v)) { \
			fprintf(stderr, "FAIL [JP] pane wanted although %s\n", why); \
			assert(!"JP wanted"); } } while(0)
	JP_OFF(local_world, false, "the session is a remote server's");
	JP_OFF(world_ready, false, "the world is not ready");
	JP_OFF(host_ingame, false, "Player 1 is in a full-screen menu");
	JP_OFF(paused, true, "the game is paused");
	JP_OFF(failed, true, "the world load failed");
	JP_OFF(tall, false, "the frame is under 480 rows");
	JP_OFF(joining, false, "no join is in flight");
	JP_OFF(admitted, true, "the guest's body is in");
	JP_OFF(join_failed, true, "the join failed");
	JP_OFF(two_views, true, "two views are drawn");
#undef JP_OFF

	/* a join at 60 frames a second through the real layout */
	struct split_layout layout;
	split_layout_reset(&layout);
	struct loading_join_pane_state s = {0};
	struct loading_join_pane_out o;
	const bool ok[2] = {false, false};
	const float dt = 1.0F / 60;
	int frames = 0, first_full = -1, strips = 0, last_h = 0;
	for(; frames < 60; frames++) {
		split_layout_step(&layout, true /* 1 view || join wanted */, ok, dt);
		struct split_layout_rect top = split_layout_rect(&layout, 0, 480);
		struct split_layout_rect low = split_layout_rect(&layout, 1, 480);
		JP_EQ("the two panes cover the frame", top.height + low.height, 480);
		JP_EQ("the lower pane starts where the upper ends", low.y, top.height);
		assert(low.height >= last_h && low.height <= 240);
		last_h = low.height;
		/* Back held from before the pane arrived: never a cancel */
		bool cancel = jp_step(&s, true, low.height, frames == 0 || first_full < 0, dt, &o);
		assert(!cancel);
		assert(o.wanted && o.hide_notice);
		JP_EQ("opened only on the first frame", o.opened, frames == 0);
		assert(!o.closed);
		assert(!(o.strip && o.full));
		if(low.height == 0) assert(!o.strip && !o.full);
		else if(low.height < 240) { assert(o.strip && !o.full); strips++; }
		else {
			assert(o.full && !o.strip);
			if(first_full < 0) first_full = frames;
		}
	}
	assert(strips > 0 && first_full > 0);
	/* 0.35 s slide: whole by frame 22 at 60 Hz, never later */
	assert(first_full >= 15 && first_full <= 22);
	JP_EQ("the pane is the lower half", last_h, 240);
	assert(o.elapsed_s > 0.9F && o.elapsed_s < 1.1F); /* its own clock */
	/* Cancel: a Back press on a later whole frame, once */
	assert(jp_step(&s, true, 240, true, dt, &o));
	assert(o.full && o.hide_notice);
	/* the caller leaves; the join is no longer wanted: closed, state clean */
	assert(!jp_step(&s, false, 240, true, dt, &o));
	assert(o.closed && !o.wanted && !o.full && !o.strip && !o.hide_notice);
	assert(!s.open && s.full_frames == 0 && s.elapsed_s == 0.0F);
	assert(!jp_step(&s, false, 0, true, dt, &o) && !o.closed);

	/* a new join: the clock starts again; a press on the very frame the
	 * whole pane first shows is not a cancel, the next one is */
	assert(!jp_step(&s, true, 0, true, dt, &o));
	assert(o.opened && o.elapsed_s == 0.0F && o.hide_notice);
	assert(!jp_step(&s, true, 120, true, dt, &o) && o.strip);
	assert(!jp_step(&s, true, 240, true, dt, &o) && o.full);
	assert(jp_step(&s, true, 240, true, dt, &o));
	/* no press, no cancel */
	assert(!jp_step(&s, true, 240, false, dt, &o) && o.full);
	/* the layout folds the pane away (Player 2's controller lost past the
	 * grace): no pane, no cancel, and the notice card is shown again */
	assert(!jp_step(&s, true, 100, true, dt, &o) && o.strip && o.hide_notice);
	assert(!jp_step(&s, true, 0, true, dt, &o));
	assert(o.wanted && !o.strip && !o.full && !o.hide_notice);
	/* it comes back: whole again, and cancel needs a fresh whole frame */
	assert(!jp_step(&s, true, 240, true, dt, &o) && o.full && o.hide_notice);
	assert(jp_step(&s, true, 240, true, dt, &o));
	/* a bad frame time never moves the clock backwards or to NaN */
	float before = o.elapsed_s;
	(void)jp_step(&s, true, 240, false, -1.0F, &o);
	assert(o.elapsed_s == before);
	(void)jp_step(&s, true, 240, false, (float)NAN, &o);
	assert(o.elapsed_s == before);
	(void)jp_step(&s, true, 240, false, (float)INFINITY, &o);
	assert(o.elapsed_s == before);
	/* admission: the second view takes the half; the pane is gone that frame */
	(void)jp_step(&s, false, 0, false, dt, &o);
	assert(o.closed && !o.hide_notice);

	/* Player 2's controller lost during the join: only that pane folds, after
	 * the grace, through the real layout (main.c passes {false, P2 lost}) */
	split_layout_reset(&layout);
	const bool lost[2] = {false, true};
	split_layout_step(&layout, true, ok, 0);
	split_layout_step(&layout, true, ok, SPLIT_LAYOUT_TRANSITION_SECONDS);
	JP_EQ("open before the loss", split_layout_rect(&layout, 1, 480).height, 240);
	split_layout_step(&layout, true, lost, 0);
	split_layout_step(&layout, true, lost, SPLIT_LAYOUT_GRACE_SECONDS - 0.1F);
	JP_EQ("still open inside the grace", split_layout_rect(&layout, 1, 480).height, 240);
	split_layout_step(&layout, true, lost, 0.2F);
	split_layout_step(&layout, true, lost, SPLIT_LAYOUT_TRANSITION_SECONDS);
	JP_EQ("folded after the grace", split_layout_rect(&layout, 1, 480).height, 0);
	JP_EQ("Player 1 has the whole screen", split_layout_rect(&layout, 0, 480).height, 480);
	puts("PASS JP5: the pane is up only for an unsettled local join under an in-game "
		 "Player 1; strip -> whole in 0.35 s; Cancel only on a later whole frame");
}
/* JP6: the join notice card on Player 1's coordinates is not drawn while the
 * pane is up; "Could not join" and every other card still are. And the
 * Cancel intent: the next settle(false) is a cancel, never a failure. */
static void jp_notice(void) {
	static struct input_inventory inv;
	static struct input_owner owners[INPUT_LOCAL_PLAYERS];
	const struct input_device gc = {INPUT_DEVICE_GAMECUBE, 1};
	const struct input_identity pad = {true, INPUT_CAT_GAMECUBE};
	memset(&inv, 0, sizeof inv);
	memset(owners, 0, sizeof owners);
	fake_ms = 700000;
	for(int ms = 0; ms <= 300; ms++) {
		fake_ms = 700000 + ms;
		input_inventory_poll(&inv, gc, pad, true, true, true, time_get(),
			owners, INPUT_LOCAL_PLAYERS);
	}
	JP_EQ("offered", inv.join.state, INPUT_JOIN_OFFERED);
	gutil_join_inventory_override(&inv);
	/* the "New controller" card of the detection has had its 3 s: the join
	 * card below is then the only card of Player 1's view */
	fake_ms += INPUT_NOTICE_MS + 100;
	JP_EQ("no card before the join", gutil_connection_notice_width(0, false, false), 0);
	assert(input_inventory_join_request(&inv, gc, time_get()));
	JP_EQ("joining", inv.join.state, INPUT_JOIN_JOINING);
	gutil_notices_join_pane(false);
	char text[96] = "";
	bool offered = false, failed = false, cancelled = false;
	for(size_t k = 0; k < INPUT_NOTICE_COUNT; k++)
		if(input_notice_visible(&inv.notices[k], 0, time_get())
		   && inv.notices[k].event == CONTROLLER_EVENT_JOIN_OFFERED) {
			offered = true;
			input_notice_text(&inv.notices[k], text, sizeof text);
		}
	assert(offered && !strcmp(text, "Joining as Player 2"));
	int shown = gutil_connection_notice_width(0, false, false);
	assert(shown > 0);
	gutil_notices_join_pane(true);
	JP_EQ("join card width while the pane is up",
		gutil_connection_notice_width(0, false, false), 0);
	gutil_notices_join_pane(false);
	JP_EQ("join card width without the pane",
		gutil_connection_notice_width(0, false, false), shown);

	/* Cancel: intent, then the refused-join settle */
	input_inventory_join_cancel_intent();
	input_inventory_join_settle(&inv, false, time_get());
	JP_EQ("offered again after Cancel", inv.join.state, INPUT_JOIN_OFFERED);
	for(size_t k = 0; k < INPUT_NOTICE_COUNT; k++)
		if(input_notice_visible(&inv.notices[k], 0, time_get())) {
			failed |= inv.notices[k].event == CONTROLLER_EVENT_JOIN_FAILED;
			cancelled |= inv.notices[k].event == CONTROLLER_EVENT_JOIN_CANCELLED;
			assert(inv.notices[k].event != CONTROLLER_EVENT_JOIN_OFFERED);
		}
	assert(cancelled && !failed);
	/* the cancelled card is not the join card: the pane flag leaves it */
	gutil_notices_join_pane(true);
	assert(gutil_connection_notice_width(0, false, false) > 0);
	gutil_notices_join_pane(false);

	/* the intent was consumed: a later REAL failure says "Could not join" */
	assert(input_inventory_join_request(&inv, gc, time_get()));
	input_inventory_join_settle(&inv, false, time_get());
	JP_EQ("a real failure fails", inv.join.state, INPUT_JOIN_FAILED);
	failed = false;
	for(size_t k = 0; k < INPUT_NOTICE_COUNT; k++)
		if(input_notice_visible(&inv.notices[k], 0, time_get()))
			failed |= inv.notices[k].event == CONTROLLER_EVENT_JOIN_FAILED;
	assert(failed);
	gutil_notices_join_pane(true); /* "Could not join" is never hidden */
	assert(gutil_connection_notice_width(0, false, false) > 0);
	gutil_notices_join_pane(false);
	/* an intent that met no settle is dropped by the next join request */
	input_inventory_join_cancel(&inv, time_get());
	input_inventory_join_cancel_intent();
	assert(input_inventory_join_request(&inv, gc, time_get()));
	input_inventory_join_settle(&inv, false, time_get());
	JP_EQ("a stale intent does not cancel", inv.join.state, INPUT_JOIN_FAILED);
	/* an intent never turns an admission into a cancel */
	input_inventory_join_cancel(&inv, time_get());
	assert(input_inventory_join_request(&inv, gc, time_get()));
	input_inventory_join_cancel_intent();
	input_inventory_join_settle(&inv, true, time_get());
	JP_EQ("admitted stays admitted", inv.join.state, INPUT_JOIN_IDLE);
	gutil_join_inventory_override(NULL);
	puts("PASS JP6: the join card is hidden only while the pane is up; Cancel "
		 "re-offers the controller (\"New controller\"), a real failure still says \"Could not join\"");
}
/* JP7: main.c's wiring, at the source (the frame itself is a Wii proof). */
static void jp_source(void) {
	char* main_c = squash(read_file("source/main.c"));
#define JP_SRC(text) \
	do { char* want = squash(text); \
		 if(!strstr(main_c, want)) { \
			fprintf(stderr, "FAIL [JP] main.c lacks: %s\n", text); \
			assert(!"JP source"); } } while(0)
	/* the layout opens for one view + a wanted join; view_count is not changed */
	JP_SRC("bool join_wanted = view_count == 1"
		   "&& local_join_pane_wanted(guest, view_count, split_join_settled);");
	JP_SRC("split_layout_step(&split_layout, view_count == 2 || join_wanted,"
		   "join_wanted ? join_suspended : suspended, layout_dt);");
	JP_SRC("bool join_suspended[2] = {false, suspended[1]};");
	/* the pane's lifetime is the unsettled join's */
	JP_SRC(".joining = !join_settled && guest"
		   "&& (guest->local_phase == CLIENT_GUEST_REQUESTED"
		   "|| guest->local_phase == CLIENT_GUEST_INSTALLING"
		   "|| guest->local_phase == CLIENT_GUEST_CONFIRMING"
		   "|| guest->local_phase == CLIENT_GUEST_ATTACHED),");
	JP_SRC(".two_views = view_count == 2,");
	/* the step reads the lower pane of a ONE-view frame and Player 2's Back */
	JP_SRC("view_count == 1 ? view_rect[1].height : 0,"
		   "join_frame && join_frame->connected"
		   "&& join_frame->pressed[IB_INVENTORY],");
	JP_SRC("gutil_notices_join_pane(join_pane.hide_notice);");
	/* Cancel = the refused-join path, marked as the player's choice */
	JP_SRC("if(join_pane.cancel) {");
	JP_SRC("input_inventory_join_cancel_intent();"
		   "if(!split_join_settled) {"
		   "split_join_settled = true;"
		   "input_split_join_settle(false);"
		   "}"
		   "(void)client_session_request_local_leave(guest);");
	/* drawn after the views, in its own 240-row viewport, state restored */
	JP_SRC("gfx_scissor(false, 0, 0, 0, 0);"
		   "gfx_set_viewport(0, 0, gfx_width(), gfx_height());"
		   "gfx_mode_gui();"
		   "/* r20 join-split: Player 2's joining pane under the one view. */"
		   "if(view_count == 1 && (join_pane.strip || join_pane.full))"
		   "local_join_pane_draw(&join_pane, view_rect[1]);");
	JP_SRC("gfx_set_viewport(0, rect.y, gfx_width(), 240);"
		   "gfx_scissor(true, 0, rect.y, gfx_width(), 240);"
		   "gfx_mode_gui_viewport(gfx_width(), 240);");
	JP_SRC("input_prompt_frame(1, &prompt);"
		   "lworld_render_join_pane(gfx_width(), 240, pane->elapsed_s,"
		   "(uint64_t)(pane->elapsed_s * 1000.0F), &prompt);");
	/* the admitted-view count is still decided where it was */
	JP_SRC("unsigned view_count=local_container_views(&container_converted, split_layout.boundary != 1);");
#undef JP_SRC
	puts("PASS JP7: main.c opens the layout for a wanted join with ONE view, draws the "
		 "pane after the views, and cancels through the refused-join path");
}
static void case_join_pane(void) {
	jp_layout();
	jp_draw();
	jp_hint();
	jp_tips();
	jp_state();
	jp_notice();
	jp_source();
}

/* ---- D: split loading dispatch keeps P1's HUD while P2 joins ------------ */
static void case_dispatch(void) {
	char* main_c = squash(read_file("source/main.c"));
	/* Host pane is a loading pane ONLY when the host's own view is not drawn;
	 * the guest's transfer loading is ONLY viewport 1; every other owner
	 * pane falls through to its own screen / HUD (screen_ingame). */
	assert(strstr(main_c, squash("bool host_loading_pane=view_count==2&&!loading.draw_view[0];")));
	assert(strstr(main_c, squash("bool guest_loading_pane=view_count==2&&loading.guest_transfer_loading;")));
	assert(strstr(main_c, squash(
		"if(host_loading_pane&&viewport==0) {"
		"if(owner->current_screen->render2D)"
		"owner->current_screen->render2D(owner->current_screen,gfx_width(),view_height);"
		"} else if(guest_loading_pane&&viewport==1) {"
		"local_guest_transfer_loading_render(gfx_width(),view_height,"
		"guest_loading_elapsed,fw.view_terrain[1]);")));
	assert(strstr(main_c, squash("screen_ingame_render2D_owned(owner, &prompt, gfx_width(),view_height);")));
	puts("PASS D: P2's join panel is drawn only in viewport 1; P1's pane keeps its own screen/HUD");
}

int main(void) {
	load_font();
	case_measured_unknown();
	case_tip_under_bar();
	case_remote();
	case_checkpoint();
	case_spawn();
	case_spawn_tip();
	case_storage_note();
	case_remote_travel_give_up();
	case_join_pane();
	case_dispatch();
	puts("PASS test_ui_lock_loading_states");
	return 0;
}
