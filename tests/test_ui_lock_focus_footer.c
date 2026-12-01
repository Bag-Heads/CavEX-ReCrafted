/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* UI card 01 (tmp/jobs/ui-overhaul-1117/plan/BUILD-PLAN.md "Shared
 * foundation" + card 01; DESIGN-LOCK.md rules): the shared panel, focus and
 * hint row, with the "Are you sure?" box as the first complete example.
 *
 * Checks, in order:
 *   S  safe rectangles: full 640x480 x 32..607 y 24..455 inclusive; each split
 *      640x240 pane laid out locally with its outer and seam margins (the lower
 *      pane begins at y 252), translated once;
 *   G  the confirmation geometry (bA-astra-confirm-delete.png at 640x480) in
 *      all three panes: everything inside the safe area, the card clear of the
 *      hint band, two 112-unit buttons, bottom pane == local layout + origin;
 *   H  the locked hint policy with the REAL pack fonts: 5 full / 4 split caps,
 *      Move (a legend) and Back reserved before optional hints, owner-specific
 *      remaps and measured long chords, omitted actions reported, the legend
 *      never clickable, the strip inside each pane's safe area;
 *   C  the live typed confirmation: the world's name and the permanence line,
 *      Back the declared safe default and the single highlight (blue row,
 *      yellow ink), glyphs only in the bottom row, draw bounds == pointer
 *      bounds to the pixel, D-pad moves, Back answers no, a pointer-armed
 *      Delete never fires after the pointer is lost, long names "...";
 *   H2 (r2) reserved cells count toward the cap; reserved cells that do not
 *      fit go glyph-only (legends first) or the row is refused -- never a row
 *      outside the safe rectangle (width sweep, both owners, both panes);
 *   C2 (r2) pointer loss returns the highlight to the safe answer, so a
 *      reacquired sprite over Delete + a fresh Select never answers YES
 *      (typed and the legacy remove-server confirm);
 *   C3 (r2, r3) in the LIVE typed delete-world dialog, a D-pad-highlighted
 *      Delete is never fired by a press over a footer hint cell (the Move
 *      legend included), the card, the gap or the backdrop while the pointer
 *      is valid; legacy openers (and a typed opener NOT flagged destructive)
 *      keep b274e235a's Select, which does answer there (Sol R-UI01b P1-2);
 *   C4 (r3, Sol R-UI01b P1-1) pointer loss on the SAME frame as Left/Right:
 *      the frame ends on the safe answer (nav ignored), and a reacquire over
 *      Delete + Select never answers it (typed delete and legacy remove-
 *      server); after a loss the typed destructive answer needs the sprite
 *      settled on it for a full frame AND Select released, then pressed;
 *   M  (r2) the Move legend shows the owner's LEFT/RIGHT bindings;
 *   L  legacy hint-row layout digest (title / death / achievements /
 *      legacy-confirm / chest rows, three families, 4:3 + 16:9, full + split,
 *      both alignments), pinned to the value the SAME code computes on
 *      b274e235a;
 *   L2 (r2) legacy byte-identity of the FULL draw-command stream (binds,
 *      texture enable, blend, alpha test, depth/write/cull/lighting/scissor
 *      state, modelview, every vertex/colour/texcoord, item icons, credit
 *      quads) of Title, Death, boot Credits, Achievements and the legacy
 *      confirm (two openers), on the two always-shipped fonts (never
 *      skipped, never the player's Beta import), with the clock and the
 *      splash seed pinned; each screen's digest is pinned to the value this
 *      SAME code computes on b274e235a. The base run compiles this file with
 *      UI01_LEGACY_ONLY (only L and L2) against the base production files,
 *      and its stream text (UI01_STREAM_OUT) is byte-compared with the
 *      head's.
 *   K  (DESIGN-BUILD 11-22) the kit lanes 1-3 build the r20/r21 pictures
 *      from: design frame ox and pane base, hint row style B (split words at
 *      b+182, black twins under words and glyphs), the menu material, the
 *      well and name strip, the joined tab look, the armour outlines.
 *   Each block can run alone: UI01_ONLY=<S|G|H|H2|C|C2|C3|C4|M|K|L|L2>.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/game_state.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/controller_events.h"
#include "platform/texture.h"
#include "platform/menu_sound.h"
#include "item/item_types.h"
#include "game/gui/screen_death.h"
#include "game/gui/screen_achievements.h"
#include "game/gui/startup_credits.h"
#include <stdarg.h>
#include <time.h>
#include "support/beta_font_widths.h"

/* ---- link-time doubles (target_link_options --wrap) ----------------------
 * Every quad is recorded with the texture bound at the time; input comes from
 * this file's own per-player frames and edges. */
#define MAXQ 8192
struct quad {
	const struct tex_gfx* tex;
	int x0, y0, x1, y1, z;
	uint8_t r, g, b, a;
	int u0, v0;
};
static struct quad quads[MAXQ];
static int nquads;
static bool recording;
static const struct tex_gfx* bound;
static uint64_t digest = 1469598103934665603ULL;
static bool hashing;
static int frame_w = 640, frame_h = 480;
static struct input_player_frame frames[2];
static bool edge[IB_COUNT];
/* C4 (r3) only: a button HELD with no fresh edge. Everything else keeps the
 * old wrap value (false), so the L2 legacy streams cannot move. */
static bool held[IB_COUNT];
static bool ptr_valid;
static float ptr_x, ptr_y;

static void mix(int64_t v) {
	for(int k = 0; k < 8; k++) {
		digest ^= (uint64_t)((v >> (8 * k)) & 0xFF);
		digest *= 1099511628211ULL;
	}
}

static int tex_id(const struct tex_gfx* t) {
	return t == &texture_gui_widgets ? 1 : t == &texture_font ? 2
		: t == &texture_terrain ? 3 : t == &texture_controls ? 4
		: t == &texture_approved_controls ? 5 : t == &texture_pointer ? 6
		: t ? 7 : 0;
}

/* ---- the draw-command STREAM (L2, review R-UI01a P2-5) -----------------
 * While `streaming`, every gfx call a 2D screen makes is written as one text
 * line (and folded into `sdigest`): texture binds (by name, or by order of
 * first use), texture enable, blend mode, alpha test (+ reference), depth
 * range, write masks, cull, lighting, scissor, the modelview matrix, every
 * quad/line vertex with its colours and texcoords (floats by bit pattern),
 * and the 3D item icons by item, place, size and layer. The same file is
 * compiled against b274e235a (the base probe) and against the head; the
 * streams must be EQUAL. */
static bool streaming;
static FILE* stream_out;
static uint64_t sdigest;
static const struct tex_gfx* tex_seen[64];
static int tex_seen_n;
static void sw(const char* str) {
	if(!streaming)
		return;
	for(const char* p = str; *p; p++) {
		sdigest ^= (uint8_t)*p;
		sdigest *= 1099511628211ULL;
	}
	if(stream_out)
		fputs(str, stream_out);
}
static void si(long long v) {
	char b[32];
	snprintf(b, sizeof b, " %lld", v);
	sw(b);
}
static void sfl(float f) {
	uint32_t bits;
	memcpy(&bits, &f, sizeof bits);
	char b[16];
	snprintf(b, sizeof b, " f%08x", (unsigned)bits);
	sw(b);
}
static void stex(const struct tex_gfx* t) {
	const char* name = t == &texture_gui_widgets ? "widgets"
		: t == &texture_font ? "font" : t == &texture_terrain ? "terrain"
		: t == &texture_controls ? "controls"
		: t == &texture_approved_controls ? "approved_controls"
		: t == &texture_pointer ? "pointer" : t ? NULL : "null";
	if(name) {
		sw(" ");
		sw(name);
		return;
	}
	int k = 0;
	while(k < tex_seen_n && tex_seen[k] != t)
		k++;
	if(k == tex_seen_n && tex_seen_n < 64)
		tex_seen[tex_seen_n++] = t;
	sw(" tex#");
	si(k);
}

void __wrap_gfx_bind_texture(struct tex_gfx* t) {
	bound = t;
	sw("bind");
	stex(t);
	sw("\n");
}
void __wrap_gfx_texture(bool enabled) {
	if(hashing)
		mix(1000 + enabled);
	sw("texture");
	si(enabled);
	sw("\n");
}
static int last_blend = -1; /* K6: the tab strip's exit state */
void __wrap_gfx_blending(enum gfx_blend mode) {
	last_blend = (int)mode;
	sw("blend");
	si(mode);
	sw("\n");
}
void __wrap_gfx_alpha_test(bool enabled) {
	sw("alpha_test");
	si(enabled);
	sw("\n");
}
void __wrap_gfx_alpha_test_ref(bool enabled, float ref) {
	sw("alpha_test_ref");
	si(enabled);
	sfl(ref);
	sw("\n");
}
void __wrap_gfx_depth_range(float n, float f) {
	sw("depth_range");
	sfl(n);
	sfl(f);
	sw("\n");
}
void __wrap_gfx_write_buffers(bool color, bool depth, bool depth_test) {
	sw("write_buffers");
	si(color);
	si(depth);
	si(depth_test);
	sw("\n");
}
void __wrap_gfx_cull_func(enum cull_func func) {
	sw("cull");
	si(func);
	sw("\n");
}
void __wrap_gfx_lighting(bool enable) {
	sw("lighting");
	si(enable);
	sw("\n");
}
void __wrap_gfx_scissor(bool enable, uint32_t x, uint32_t y, uint32_t w,
						uint32_t h) {
	sw("scissor");
	si(enable);
	si(x);
	si(y);
	si(w);
	si(h);
	sw("\n");
}
void __wrap_gfx_matrix_modelview(mat4 mv) {
	sw("modelview");
	for(int c = 0; c < 4; c++)
		for(int r = 0; r < 4; r++)
			sfl(mv[c][r]);
	sw("\n");
}
void __wrap_gfx_draw_lines(size_t n, const int16_t* v, const uint8_t* c) {
	sw("lines");
	si((long long)n);
	for(size_t k = 0; k < n * 3; k++) si(v[k]);
	for(size_t k = 0; k < n * 4; k++) si(c[k]);
	sw("\n");
}
void __wrap_gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* c,
							   const float* uv) {
	sw("quads_flt");
	si((long long)n);
	stex(bound);
	for(size_t k = 0; k < n * 3; k++) sfl(v[k]);
	for(size_t k = 0; k < n * 4; k++) si(c[k]);
	for(size_t k = 0; k < n * 2; k++) sfl(uv[k]);
	sw("\n");
}
void __wrap_gutil_draw_item_sized(struct item_data* item, int x, int y,
								  int size, int layer) {
	sw("item");
	si(item ? item->id : -1);
	si(item ? item->durability : -1);
	si(x);
	si(y);
	si(size);
	si(layer);
	sw("\n");
}
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event;
	(void)now;
}
/* The title's fixed-date splash reads the wall clock; the stream pins a
 * fixed instant (2026-11-19 10:00 UTC, no fixed-date greeting) so the same
 * capture is taken on any day. */
#define UI01_FIXED_TIME 1795082400LL
#ifdef _WIN32
/* mingw's time() is an inline call of _time64 */
__time64_t __wrap__time64(__time64_t* t) {
	if(t)
		*t = UI01_FIXED_TIME;
	return UI01_FIXED_TIME;
}
#endif
time_t __wrap_time(time_t* t) {
	if(t)
		*t = (time_t)UI01_FIXED_TIME;
	return (time_t)UI01_FIXED_TIME;
}
static void seed_env_set(const char* value) { /* NULL = unset */
#ifdef _WIN32
	char kv[64];
	snprintf(kv, sizeof kv, "CW_TEST_SEED=%s", value ? value : "");
	_putenv(kv);
#else
	if(value)
		setenv("CW_TEST_SEED", value, 1);
	else
		unsetenv("CW_TEST_SEED");
#endif
}
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	if(hashing) {
		mix((int64_t)n);
		mix(tex_id(bound));
		for(size_t k = 0; k < n * 3; k++) mix(v[k]);
		for(size_t k = 0; k < n * 4; k++) mix(c[k]);
		for(size_t k = 0; k < n * 2; k++) mix(uv[k]);
	}
	sw("quads");
	si((long long)n);
	stex(bound);
	for(size_t k = 0; k < n * 3; k++) si(v[k]);
	for(size_t k = 0; k < n * 4; k++) si(c[k]);
	for(size_t k = 0; k < n * 2; k++) si(uv[k]);
	sw("\n");
	if(!recording || n != 4)
		return;
	assert(nquads < MAXQ);
	struct quad* q = &quads[nquads++];
	int minx = v[0], maxx = v[0], miny = v[1], maxy = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < minx) minx = v[3 * k];
		if(v[3 * k] > maxx) maxx = v[3 * k];
		if(v[3 * k + 1] < miny) miny = v[3 * k + 1];
		if(v[3 * k + 1] > maxy) maxy = v[3 * k + 1];
	}
	*q = (struct quad) {bound, minx, miny, maxx, maxy, v[2], c[0], c[1], c[2],
						c[3], uv[0], uv[1]};
}
int __wrap_gfx_width(void) { return frame_w; }
int __wrap_gfx_height(void) { return frame_h; }
void __wrap_input_pointer_enable(bool enable) { (void)enable; }
bool __wrap_input_held(enum input_button b) { return held[b]; }
bool __wrap_input_pressed(enum input_button b) { return edge[b]; }
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	*x = ptr_x;
	*y = ptr_y;
	*angle = 0.0F;
	return ptr_valid;
}
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	assert(player < 2);
	*f = frames[player];
}
void __wrap_audio_play_ui(uint16_t sound_id, float vol, float pitch) {
	(void)sound_id;
	(void)vol;
	(void)pitch;
}

/* ---- real pack fonts ----------------------------------------------------- */
void gutil_test_set_font_widths(const uint8_t widths[256]);
static bool load_font(const char* path, uint8_t widths[256]) {
	FILE* probe = fopen(path, "rb");
	if(!probe)
		return false;
	fclose(probe);
	unsigned char* px = NULL;
	unsigned w = 0, h = 0;
	assert(lodepng_decode32_file(&px, &w, &h, path) == 0);
	assert(w >= 128 && h >= 128 && w % 16 == 0 && h % 16 == 0);
	beta_font_widths_rgba(px, w, h, widths); /* gutil_reset_font's rule */
	free(px);
	return true;
}
/* CavEX default and Isabella II always ship; the Beta pack is the player's
 * own import, present only on a machine that imported one. */
static const char* const font_paths[] = {
	"assets/font/default.png", "packs/isabella-ii/font/default.png",
	"texturepacks/beta-1.7.3/font/default.png"};
#define NFONTS 3

/* The three families' cells (test_ui_geometry's approved table) for Select
 * and Back; cell 24 is the whole D-pad (input_glyph.h). */
static const int fam_click[3] = {0, 10, 32};
static const int fam_back[3] = {2, 12, 35};
static const enum input_category fam_cat[3] = {
	INPUT_CAT_NUNCHUK, INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
static void make_frame(struct input_player_frame* f, int fam) {
	*f = (struct input_player_frame) {.connected = true,
									  .category = fam_cat[fam]};
	for(int b = 0; b < IB_COUNT; b++)
		f->glyphs[b] = -1;
	f->glyphs[IB_GUI_UP] = 24;
	f->glyphs[IB_GUI_LEFT] = 24;
	f->glyphs[IB_GUI_RIGHT] = 24;
	f->glyphs[IB_GUI_CLICK] = fam_click[fam];
	f->glyphs[IB_INVENTORY] = fam_back[fam];
	f->glyphs[IB_GUI_SPLIT] = fam == 0 ? 1 : fam == 1 ? 11 : 33;
	f->glyphs[IB_GUI_QUICK_MOVE] = fam == 0 ? 8 : fam == 1 ? 13 : 34;
	f->glyphs[IB_GUI_PREVIOUS] = fam == 0 ? 6 : fam == 1 ? 22 : 37;
	f->glyphs[IB_GUI_PAGE] = fam == 0 ? 5 : fam == 1 ? 23 : 38;
	f->glyphs[IB_GUI_DROP] = fam == 0 ? 3 : fam == 1 ? 6 : 36;
}
#define CHORD(mod, btn) ((((mod) + 1) << 6) | (btn))

/* ==== L: legacy byte-identity =========================================== */
static void mix_row(const struct gutil_hint_row* r, bool ok) {
	mix(ok);
	mix(r->strip.x); mix(r->strip.y); mix(r->strip.width); mix(r->strip.height);
	mix(r->glyph_y); mix(r->text_y); mix(r->gap); mix(r->fits); mix(r->count);
	for(int k = 0; k < r->count; k++) {
		const struct gutil_hint_cell* c = &r->cells[k];
		mix(c->item);
		mix(c->rect.x); mix(c->rect.y); mix(c->rect.width); mix(c->rect.height);
		mix(c->glyph_count);
		for(int g = 0; g < c->glyph_count; g++) {
			mix(c->glyph[g]); mix(c->glyph_x[g]); mix(c->glyph_w[g]);
		}
		mix(c->label_x); mix(c->label_w);
		for(const char* p = c->label; p && *p; p++) mix(*p);
	}
}

static void dummy_cb(bool yes) { (void)yes; }

static uint64_t legacy_digest(int* fonts_used) {
	digest = 1469598103934665603ULL;
	*fonts_used = 0;
	/* Rows exactly as the legacy screens build them (5-field initialisers). */
	const struct gutil_hint_item title[] = {
		{{IB_GUI_UP}, 1, "Move", 3, false},
		{{IB_GUI_CLICK}, 1, "Select", 2, false},
		{{IB_HOME}, 1, "Menu", 1, false}};
	const struct gutil_hint_item death[] = {
		{{IB_GUI_UP}, 1, "Move", 0, false},
		{{IB_GUI_CLICK}, 1, "Hold to choose", 1, true}};
	const struct gutil_hint_item ach[] = {
		{{IB_GUI_UP}, 1, "Browse", 0, false},
		{{IB_GUI_CLICK}, 1, "Requirement", 1, false},
		{{IB_INVENTORY}, 1, "Back", 2, true}};
	const struct gutil_hint_item conf[] = {
		{{IB_GUI_LEFT}, 1, "Switch", 0, false},
		{{IB_GUI_CLICK}, 1, "Confirm", 1, false},
		{{IB_INVENTORY}, 1, "Back", 2, true}};
	const struct gutil_hint_item chest[] = {
		{{IB_GUI_CLICK}, 1, "Pick", 4, false},
		{{IB_GUI_SPLIT}, 1, "Split", 3, false},
		{{IB_GUI_QUICK_MOVE}, 1, "Quick Move", 2, false},
		{{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Section", 1, false},
		{{IB_INVENTORY}, 1, "Close", 0, true}};
	const struct gutil_hint_item crowd[] = {
		{{IB_GUI_CLICK}, 1, "Pick everything up", 1, false},
		{{IB_GUI_SPLIT}, 1, "Split the stack", 2, false},
		{{IB_GUI_QUICK_MOVE}, 1, "Quick Move", 2, false},
		{{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Section", 3, false},
		{{IB_GUI_DROP}, 1, "Drop one", 0, false},
		{{IB_GUI_UP}, 1, "Move", 0, false},
		{{IB_HOME}, 1, "Menu", 4, false},
		{{IB_INVENTORY}, 1, "Close", 0, true}};
	const struct {
		const struct gutil_hint_item* it;
		int n;
	} rows[] = {{title, 3}, {death, 2}, {ach, 3}, {conf, 3}, {chest, 5},
				{crowd, 8}};
	uint8_t widths[256];
	for(int f = 0; f < NFONTS; f++) {
		if(!load_font(font_paths[f], widths)) {
			assert(f == 2);
			continue;
		}
		(*fonts_used)++;
		gutil_test_set_font_widths(widths);
		for(int fam = 0; fam < 3; fam++) {
			struct input_player_frame in;
			make_frame(&in, fam);
			in.glyphs[IB_HOME] = fam == 0 ? 9 : fam == 1 ? 14 : 41;
			for(int chord = 0; chord < 2; chord++) {
				if(chord)
					in.glyphs[IB_GUI_SPLIT] = CHORD(3, 1);
				for(int w = 160; w <= 802; w += 642 / 4 + 1)
					for(int split = 0; split < 2; split++)
						for(int al = 0; al < 2; al++)
							for(size_t q = 0; q < sizeof rows / sizeof rows[0];
								q++) {
								int h = split ? 240 : 480, y = split ? 240 : 0;
								struct gutil_hint_row r;
								bool ok = gutil_hint_row_layout(
									&in, 7, y, w, h, split,
									(enum gutil_hint_align)al, rows[q].it,
									rows[q].n, &r);
								mix_row(&r, ok);
								/* the hit test, legacy: every cell clickable */
								for(int k = 0; k < r.count; k++)
									mix(gutil_hint_row_hit(
										&r, r.cells[k].rect.x + 1.0F,
										r.cells[k].rect.y + 1.0F));
							}
			}
		}
		/* The legacy two-line confirmation's whole draw stream, both
		 * highlights, Remote frame, then gutil_button_draw directly. */
		make_frame(&frames[0], 0);
		frame_w = 640;
		frame_h = 480;
		ptr_valid = false;
		memset(edge, 0, sizeof edge);
		screen_confirm_setup("Are you sure you want to delete this world?",
							 "'Lake House' will be lost forever! (A long time!)",
							 "Delete", "Cancel", SCREEN_CONFIRM_ANSWER_NO,
							 dummy_cb);
		screen_confirm.reset(&screen_confirm, 640, 480);
		hashing = true;
		screen_confirm.render2D(&screen_confirm, 640, 480);
		edge[IB_GUI_LEFT] = true;
		screen_confirm.update(&screen_confirm, 0.05F);
		edge[IB_GUI_LEFT] = false;
		screen_confirm.render2D(&screen_confirm, 640, 480);
		gutil_button_draw(20, 30, 150, "Delete", true, true);
		gutil_button_draw(20, 30, 200, "Cancel", true, false);
		gutil_button_draw(20, 30, 98, "Off", false, false);
		hashing = false;
	}
	return digest;
}

/* ==== L2: legacy draw-command streams (review R-UI01a P2-5) ==============
 * Title, death, boot credits, achievements and the legacy two-line confirm
 * (two openers), each rendered with the SAME fixture on the head and on
 * b274e235a. Fonts are pinned DETERMINISTICALLY to the two always-shipped
 * packs (CavEX default, Isabella II): both must load (never skipped) and a
 * player's Beta import on this machine is not consulted, so the comparison
 * never depends on what is installed. */
static void stream_begin(FILE* out, int font, const char* screen) {
	streaming = true;
	stream_out = out;
	sdigest = 1469598103934665603ULL;
	tex_seen_n = 0;
	char head[96];
	snprintf(head, sizeof head, "== font %d screen %s\n", font, screen);
	sw(head);
}
static uint64_t stream_end(void) {
	streaming = false;
	return sdigest;
}
static void credits_quad(void* user, int tex, int sx, int sy, int sw_, int sh,
						 int dx, int dy, int dw, int dh, uint8_t r, uint8_t g,
						 uint8_t b, uint8_t a) {
	(void)user;
	sw("credits_quad");
	si(tex); si(sx); si(sy); si(sw_); si(sh); si(dx); si(dy); si(dw); si(dh);
	si(r); si(g); si(b); si(a);
	sw("\n");
}
static void press_title(enum input_button b) {
	memset(edge, 0, sizeof edge);
	edge[b] = true;
	screen_title.update(&screen_title, 0.05F);
	memset(edge, 0, sizeof edge);
}
int screen_title_test_highlight(void);
const char* screen_title_test_splash(void);

#define L2_SCREENS 5
static const char* const l2_names[L2_SCREENS] = {
	"title", "death", "credits", "achievements", "legacy_confirm"};
/* d[font][screen]; the stream text goes to `out` when not NULL. */
static void legacy_streams(FILE* out, uint64_t d[2][L2_SCREENS]) {
	uint8_t widths[256];
	static struct startup_credits_data credits;
	static bool credits_loaded;
	if(!credits_loaded) {
		assert(startup_credits_load(&credits, "assets/gui/startup-credits")
			   == SC_LOAD_OK);
		credits_loaded = true;
	}
	assert(time(NULL) == UI01_FIXED_TIME); /* the clock pin is live */
	for(int f = 0; f < 2; f++) {
		assert(load_font(font_paths[f], widths) && "shipped font missing");
		gutil_test_set_font_widths(widths);
		make_frame(&frames[0], 0);
		make_frame(&frames[1], 2);
		frames[0].glyphs[IB_HOME] = 9;
		frames[1].glyphs[IB_HOME] = 41;
		ptr_valid = false;
		memset(edge, 0, sizeof edge);

		/* Title: opening highlight, 4:3 and 16:9; then one row down. */
		frame_w = 640;
		frame_h = 480;
		/* The splash roll is seeded from CLOCK_SEED_TIME (the test seed):
		 * pinned to the default for this capture, the caller's restored. */
		char seed_keep[48] = "";
		const char* seed_env = getenv("CW_TEST_SEED");
		bool seed_had = seed_env != NULL;
		if(seed_had)
			snprintf(seed_keep, sizeof seed_keep, "%s", seed_env);
		seed_env_set("0x5EED0C0D");
		screen_title.reset(&screen_title, 640, 480);
		seed_env_set(seed_had ? seed_keep : NULL);
		stream_begin(out, f, l2_names[0]);
		sw("splash ");
		sw(screen_title_test_splash());
		sw("\n");
		screen_title.render2D(&screen_title, 640, 480);
		frame_w = 802;
		screen_title.render2D(&screen_title, 802, 480);
		frame_w = 640;
		streaming = false;
		press_title(IB_GUI_DOWN);
		streaming = true;
		sw("highlight");
		si(screen_title_test_highlight());
		sw("\n");
		screen_title.render2D(&screen_title, 640, 480);
		d[f][0] = stream_end();

		/* Death: player 0 full screen, both selections; player 1 split. */
		struct client_session* p0 = &gstate.players[0];
		struct client_session* p1 = &gstate.players[1];
		struct death_ui keep0 = p0->death, keep1 = p1->death;
		stream_begin(out, f, l2_names[1]);
		p0->death.selected = 0;
		screen_death_owner_render(p0, 0, 640, 480);
		p0->death.selected = 1;
		screen_death_owner_render(p0, 0, 640, 480);
		p1->death.selected = 0;
		screen_death_owner_render(p1, 1, 640, 240);
		d[f][1] = stream_end();
		p0->death = keep0;
		p1->death = keep1;

		/* Boot credits: first run, card 1, card 2, the stall footer. */
		struct startup_credits sc;
		stream_begin(out, f, l2_names[2]);
		startup_credits_begin(&sc, &credits, true, 0);
		static const uint32_t at[] = {0, 400, 1500, 3000, 6000, 9000};
		for(size_t k = 0; k < sizeof at / sizeof at[0]; k++) {
			startup_credits_update(&sc, at[k], false, false, false);
			startup_credits_draw(&sc, credits_quad, NULL);
		}
		startup_credits_set_phase(&sc, "sounds");
		startup_credits_update(&sc, 30000, false, false, false);
		startup_credits_draw(&sc, credits_quad, NULL);
		d[f][2] = stream_end();

		/* Achievements: the board (no profile bound: the unavailable state)
		 * full screen with the owner's footer, and the split lower pane. */
		struct achievements_board board = {0};
		screen_achievements_open(&board, 0);
		stream_begin(out, f, l2_names[3]);
		screen_achievements_render_owned(&board, &frames[0], 0, 0, 640, 480);
		screen_achievements_render_owned(&board, &frames[1], 0, 240, 640, 240);
		d[f][3] = stream_end();

		/* The legacy confirm through its two real openers' shapes: both
		 * highlights, then the quit-unsavable words at 16:9. */
		stream_begin(out, f, l2_names[4]);
		streaming = false;
		screen_confirm_setup("Remove this saved server?",
							 "'Friends server' will be lost forever!",
							 "Remove", "Cancel", SCREEN_CONFIRM_ANSWER_NO,
							 dummy_cb);
		screen_confirm.reset(&screen_confirm, 640, 480);
		streaming = true;
		screen_confirm.render2D(&screen_confirm, 640, 480);
		streaming = false;
		edge[IB_GUI_LEFT] = true;
		screen_confirm.update(&screen_confirm, 0.05F);
		edge[IB_GUI_LEFT] = false;
		streaming = true;
		screen_confirm.render2D(&screen_confirm, 640, 480);
		streaming = false;
		screen_confirm_setup("Couldn't save part of the world",
							 "Quit anyway and lose those changes?",
							 "Quit anyway", "Try again",
							 SCREEN_CONFIRM_ANSWER_NO, dummy_cb);
		frame_w = 802;
		screen_confirm.reset(&screen_confirm, 802, 480);
		streaming = true;
		screen_confirm.render2D(&screen_confirm, 802, 480);
		frame_w = 640;
		d[f][4] = stream_end();
	}
	stream_out = NULL;
}

static void print_streams(uint64_t d[2][L2_SCREENS]) {
	for(int f = 0; f < 2; f++)
		for(int k = 0; k < L2_SCREENS; k++)
			printf("STREAM font=%d %-15s 0x%016llx\n", f, l2_names[k],
				   (unsigned long long)d[f][k]);
}

#ifndef UI01_LEGACY_ONLY
/* Pinned from tests/ui01_base_probe.c run on b274e235a (RED log).
 * DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2): the layout
 * digest mixes every row's text_y, and a split pane's words now sit one row
 * higher (pane base + 182, hint style B; K pins the numbers). Nothing else
 * in a legacy row moved. 0x2c3a08e03dd7a10b -> 0x7f303fee9e3615d3 as printed
 * on 24d5447ca.
 * PARITY-TEXT: the digest mixes measured label widths; a space now
 * advances 4 Beta px (FontRenderer.java:55-59, was 5) and the shipped
 * font's ';' / '@' are measured from the right edge (:38-53).
 * 0x7f303fee9e3615d3 -> 0x37124a949e84bd3b as printed on parity-text. */
#define UI01_LEGACY_DIGEST_2FONTS 0x37124a949e84bd3bULL

/* Test hooks (screen_confirm.c, CAVEWII_CLIENT_INTERFACE_TEST). */
int screen_confirm_test_highlight(void);
int screen_confirm_test_lines(const char* text[3], int y[3],
							  const char** yes_label, const char** no_label,
							  int* safe_answer);
bool screen_confirm_test_typed(void);
struct gutil_button_bounds screen_confirm_test_button(int k);
int screen_confirm_test_hit(float x, float y);
bool screen_confirm_test_typed_layout(int width, int height,
									  struct menu_confirm_layout* l,
									  struct gutil_hint_row* row);

static bool rect_eq(struct menu_rect a, int x, int y, int w, int h) {
	return a.x == x && a.y == y && a.w == w && a.h == h;
}
static bool inside(struct menu_rect outer, struct menu_rect in) {
	return menu_rect_contains(&outer, &in);
}

/* ==== S ================================================================== */
static void check_safe_rects(void) {
	struct menu_rect full = menu_safe_rect(MENU_PANE_FULL, 0, 0, 640, 480);
	assert(rect_eq(full, 32, 24, 576, 432));
	assert(full.x + full.w - 1 == 607 && full.y + full.h - 1 == 455);
	struct menu_rect top = menu_safe_rect(MENU_PANE_TOP, 0, 0, 640, 240);
	assert(rect_eq(top, 32, 24, 576, 204));
	struct menu_rect bot = menu_safe_rect(MENU_PANE_BOTTOM, 0, 240, 640, 240);
	assert(rect_eq(bot, 32, 252, 576, 204)); /* lower panel begins at 252 */
	assert(bot.y + bot.h - 1 == 455); /* outer edge == full-screen bottom */
	struct menu_rect bl = menu_safe_rect(MENU_PANE_BOTTOM, 0, 0, 640, 240);
	struct menu_rect moved = menu_rect_translate(bl, 0, 240);
	assert(rect_eq(moved, bot.x, bot.y, bot.w, bot.h));
	/* the seam: 12 + 12 px of the two panes' insets meet at y 240 */
	assert(top.y + top.h == 228 && bot.y == 252);
	puts("PASS S safe area: full x32..607 y24..455; split panes local, outer "
		 "24 / seam 12, lower pane starts at y252");
}

/* ==== G ================================================================== */
static void check_confirm_geometry(void) {
	struct menu_confirm_layout l;
	menu_confirm_layout(MENU_PANE_FULL, 0, 0, 640, 480, &l);
	/* bA-astra-confirm-delete.png at 640x480 */
	/* wave 2 (AUDIT-A): the full-screen box is 484 wide and the name is
	 * 20 px, centred on the row the 16-px name had; the split box keeps
	 * 480 / 16 */
#ifdef MENU_CONFIRM_PANEL_W_FULL
	int name_px = l.subject_size;
#else /* RED against the parent: one size for every line */
	int name_px = l.text_size;
#endif
	if(!rect_eq(l.panel, 78, 124, 484, 216) || name_px != 20) {
		printf("FAIL [G] full confirm box %d,%d %dx%d name %d px, want "
			   "78,124 484x216 name 20 px\n", l.panel.x, l.panel.y, l.panel.w,
			   l.panel.h, name_px);
		exit(1);
	}
	assert(rect_eq(l.title, 88, 134, 464, 28));
	/* the subject LINE stays the 16-px row at 186 (screen_confirm.c draws
	 * the 20-px name 2 rows higher, centred on it: C pins y 184) */
	assert(l.subject.y == 186 && l.subject.h == 16 && l.consequence.y == 226);
	assert(l.text_size == 16);
	assert(rect_eq(l.buttons[0], 88, 290, 224, 40));
	assert(rect_eq(l.buttons[1], 328, 290, 224, 40));
	{
		struct menu_confirm_layout w, sp;
		menu_confirm_layout(MENU_PANE_FULL, 0, 0, 802, 480, &w);
		assert(rect_eq(w.panel, 159, 124, 484, 216)); /* ox 81 */
		menu_confirm_layout(MENU_PANE_TOP, 0, 0, 640, 240, &sp);
		assert(sp.panel.w == 480 && sp.subject.h == 16);
#ifdef MENU_CONFIRM_PANEL_W_FULL
		assert(sp.subject_size == 16 && l.subject_size == 20);
#endif
	}
	static const struct {
		enum menu_pane pane;
		int y, h;
	} panes[] = {{MENU_PANE_FULL, 0, 480},
				 {MENU_PANE_TOP, 0, 240},
				 {MENU_PANE_BOTTOM, 240, 240}};
	for(size_t p = 0; p < 3; p++) {
		menu_confirm_layout(panes[p].pane, 0, panes[p].y, 640, panes[p].h, &l);
		assert(inside(l.view, l.safe) && inside(l.safe, l.panel));
		assert(inside(l.safe, l.hints) && !menu_rect_overlap(&l.panel, &l.hints));
		assert(l.hints.y + l.hints.h == l.safe.y + l.safe.h);
		assert(inside(l.panel, l.title) && inside(l.panel, l.subject)
			   && inside(l.panel, l.consequence));
		for(int k = 0; k < 2; k++) {
			assert(inside(l.panel, l.buttons[k]));
			assert(l.buttons[k].w == 224 && l.buttons[k].h == 40);
			assert(gutil_button_even_width(l.buttons[k].w / GFX_GUI_SCALE));
			assert(!menu_rect_overlap(&l.buttons[k], &l.consequence));
		}
		assert(!menu_rect_overlap(&l.buttons[0], &l.buttons[1]));
		assert(l.buttons[0].x < l.buttons[1].x); /* confirm left, safe right */
		/* translated once: the same pane laid out at origin 0 */
		struct menu_confirm_layout o;
		menu_confirm_layout(panes[p].pane, 0, 0, 640, panes[p].h, &o);
		const struct menu_rect* a[] = {&l.safe, &l.panel, &l.title, &l.subject,
			&l.consequence, &l.buttons[0], &l.buttons[1], &l.hints};
		const struct menu_rect* b[] = {&o.safe, &o.panel, &o.title, &o.subject,
			&o.consequence, &o.buttons[0], &o.buttons[1], &o.hints};
		for(size_t k = 0; k < sizeof a / sizeof a[0]; k++) {
			struct menu_rect t = menu_rect_translate(*b[k], 0, panes[p].y);
			assert(rect_eq(*a[k], t.x, t.y, t.w, t.h));
		}
	}
	puts("PASS G confirm card: mockup bounds at 640x480; full/top/bottom "
		 "panes inside their safe areas, clear of the hint band, translated "
		 "once");
}

/* ==== H ================================================================== */
static int row_find(const struct gutil_hint_row* r, int item) {
	for(int k = 0; k < r->count; k++)
		if(r->cells[k].item == item)
			return k;
	return -1;
}
static bool omitted_has(const struct gutil_hint_row* r, int item) {
	for(int k = 0; k < r->omitted_count; k++)
		if(r->omitted[k] == item)
			return true;
	return false;
}
static struct gutil_button_bounds bb(struct menu_rect r) {
	return (struct gutil_button_bounds) {r.x, r.y, r.w, r.h};
}

static void check_hint_policy(void) {
	/* Move (legend), five optional actions, Back (kept). */
	const struct gutil_hint_item seven[] = {
		{{IB_GUI_UP}, 1, "Move", 0, false},
		{{IB_GUI_CLICK}, 1, "Select", 6, false},
		{{IB_GUI_SPLIT}, 1, "Split", 5, false},
		{{IB_GUI_QUICK_MOVE}, 1, "Quick", 4, false},
		{{IB_GUI_DROP}, 1, "Drop", 3, false},
		{{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Tab", 2, false},
		{{IB_INVENTORY}, 1, "Back", 1, true}};
	enum { MOVE, SELECT, SPLIT, QUICK, DROP, TAB, BACK, N7 };
	const unsigned LEG = 1u << MOVE; /* Move is the legend */
	static const struct {
		enum menu_pane pane;
		int y, h, bottom;
	} panes[] = {{MENU_PANE_FULL, 0, 480, 456},
				 {MENU_PANE_TOP, 0, 240, 228},
				 {MENU_PANE_BOTTOM, 240, 240, 456}};
	uint8_t widths[256];
	int fonts = 0, checked = 0;
	for(int f = 0; f < NFONTS; f++) {
		if(!load_font(font_paths[f], widths)) {
			assert(f == 2);
			continue;
		}
		fonts++;
		gutil_test_set_font_widths(widths);
		for(int fam = 0; fam < 3; fam++) {
			/* owner 0 = the family's shipped cells; owner 1 = remapped: Back on
			 * a chord, Select on another family's button. */
			struct input_player_frame own[2];
			make_frame(&own[0], fam);
			make_frame(&own[1], fam);
			own[1].glyphs[IB_INVENTORY] = CHORD(3, fam_back[fam] % 64);
			own[1].glyphs[IB_GUI_CLICK] = fam_back[(fam + 1) % 3];
			for(int o = 0; o < 2; o++)
				for(size_t p = 0; p < 3; p++) {
					bool split = panes[p].pane != MENU_PANE_FULL;
					struct menu_rect safe = menu_safe_rect(panes[p].pane, 0,
						panes[p].y, 640, panes[p].h);
					struct gutil_hint_row r;
					assert(gutil_hint_row_layout_locked(&own[o], bb(safe), split,
						GUTIL_HINT_ALIGN_CENTRE, seven, N7, LEG, &r));
					int cap = split ? GUTIL_HINT_CAP_SPLIT : GUTIL_HINT_CAP_FULL;
					/* the cap, with Move and Back reserved */
					assert(r.count == cap && r.fits);
					assert(row_find(&r, MOVE) == 0
						   && row_find(&r, BACK) == r.count - 1);
					assert(row_find(&r, SELECT) == 1 && row_find(&r, SPLIT) == 2);
					if(!split)
						assert(row_find(&r, QUICK) == 3);
					/* every action not shown is REPORTED (it stays bound) */
					assert(r.count + r.omitted_count == N7);
					for(int k = 0; k < N7; k++)
						assert((row_find(&r, k) >= 0) != omitted_has(&r, k));
					/* glyphs are the OWNER's, measured at their real width */
					for(int k = 0; k < r.count; k++) {
						const struct gutil_hint_cell* c = &r.cells[k];
						const struct gutil_hint_item* it = &seven[c->item];
						assert(c->glyph[0] == own[o].glyphs[it->roles[0]]);
						assert(c->glyph_w[0]
							   == gutil_prompt_glyph_width(c->glyph[0],
														   GUTIL_HINT_GLYPH));
						assert(c->label_w == gutil_font_width(it->label, 16));
						assert(c->rect.width == c->label_x - c->rect.x + c->label_w);
					}
					if(o == 1)
						assert(r.cells[r.count - 1].glyph_w[0]
							   == 2 * GUTIL_HINT_GLYPH + GUTIL_HINT_GLYPH / 2);
					/* the strip lives in the pane's safe area */
					assert(r.strip.y + r.strip.height == panes[p].bottom);
					assert(r.strip.x >= safe.x
						   && r.strip.x + r.strip.width <= safe.x + safe.w);
					/* Move is a legend: never hit; Back is */
					const struct gutil_hint_cell* mv = &r.cells[0];
					const struct gutil_hint_cell* bk = &r.cells[r.count - 1];
					assert(gutil_hint_row_hit(&r, mv->rect.x + mv->rect.width / 2,
											  mv->rect.y + 4) == -1);
					assert(gutil_hint_row_hit(&r, bk->rect.x + 1, bk->rect.y + 1)
						   == BACK);
					checked++;
				}
			/* Width overflow: in a narrow safe area the reserved pair stays and
			 * the optional hints go, each reported. */
			struct gutil_button_bounds narrow = {32, 24, 230, 432};
			struct gutil_hint_row r;
			assert(gutil_hint_row_layout_locked(&own[1], narrow, false,
				GUTIL_HINT_ALIGN_LEFT, seven, N7, LEG, &r));
			assert(row_find(&r, MOVE) >= 0 && row_find(&r, BACK) >= 0);
			assert(r.count < N7 && r.count + r.omitted_count == N7);
			/* Long chords everywhere, split: still Move + Back. */
			struct input_player_frame chords = own[0];
			for(int b = 0; b < IB_COUNT; b++)
				if(chords.glyphs[b] >= 0)
					chords.glyphs[b] = CHORD(4, chords.glyphs[b] % 64);
			struct menu_rect top = menu_safe_rect(MENU_PANE_TOP, 0, 0, 640, 240);
			assert(gutil_hint_row_layout_locked(&chords, bb(top), true,
				GUTIL_HINT_ALIGN_CENTRE, seven, N7, LEG, &r));
			assert(row_find(&r, MOVE) >= 0 && row_find(&r, BACK) >= 0);
			assert(r.count <= GUTIL_HINT_CAP_SPLIT);
			for(int k = 0; k < r.count; k++)
				assert(r.cells[k].rect.x + r.cells[k].rect.width
					   <= top.x + top.w);
			/* A role with no glyph is left out AND reported. */
			struct input_player_frame gone = own[0];
			gone.glyphs[IB_GUI_SPLIT] = -1;
			struct menu_rect full = menu_safe_rect(MENU_PANE_FULL, 0, 0, 640, 480);
			assert(gutil_hint_row_layout_locked(&gone, bb(full), false,
				GUTIL_HINT_ALIGN_CENTRE, seven, N7, LEG, &r));
			assert(row_find(&r, SPLIT) < 0 && omitted_has(&r, SPLIT));
			assert(r.count == GUTIL_HINT_CAP_FULL && row_find(&r, QUICK) == 2
				   && row_find(&r, DROP) == 3);
		}
		/* OPT-IN: the legacy row given the same seven still shows all of them
		 * (no cap; 16:9 so width is not what limits it) and still lets Move
		 * be clicked -- legacy screens unchanged. */
		struct input_player_frame in;
		make_frame(&in, 0);
		struct gutil_hint_row r;
		assert(gutil_hint_row_layout(&in, 0, 0, 802, 480, false,
			GUTIL_HINT_ALIGN_CENTRE, seven, N7, &r));
		assert(r.count == N7 && r.omitted_count == 0);
		const struct gutil_hint_item legacy_move[] = {
			{{IB_GUI_UP}, 1, "Move", 0, false}, {{IB_INVENTORY}, 1, "Back", 1, true}};
		assert(gutil_hint_row_layout(&in, 0, 0, 640, 480, false,
			GUTIL_HINT_ALIGN_CENTRE, legacy_move, 2, &r));
		assert(gutil_hint_row_hit(&r, r.cells[0].rect.x + 1, r.cells[0].rect.y + 1)
			   == 0);
	}
	assert(fonts >= 2 && checked == fonts * 3 * 2 * 3);
	printf("PASS H locked hint row (%d pack fonts x 3 families x 2 owners x "
		   "3 panes): cap 5/4, Move+Back reserved, remaps + chords measured, "
		   "omissions reported, Move never clickable, strip in safe area; "
		   "legacy row uncapped\n", fonts);
}

/* ==== C ================================================================== */
static bool fe_answered, fe_answer;
static void fe_cb(bool yes) {
	fe_answered = true;
	fe_answer = yes;
}
static void press(enum input_button b) {
	memset(edge, 0, sizeof edge);
	edge[b] = true;
	screen_confirm.update(&screen_confirm, 0.05F);
	memset(edge, 0, sizeof edge);
}
static void idle(void) {
	memset(edge, 0, sizeof edge);
	screen_confirm.update(&screen_confirm, 0.05F);
}
static void open_typed(const char* name, bool destructive) {
	fe_answered = false;
	struct screen_confirm_spec spec = {
		.title = "Delete world?",
		.subject = name,
		.consequence = "You can't get this world back.",
		.yes_label = "Delete world",
		.no_label = "Back",
		.safe_answer = SCREEN_CONFIRM_ANSWER_NO,
		.cb = fe_cb,
		.destructive = destructive,
	};
	screen_confirm_setup_subject(&spec);
	ptr_valid = false;
	screen_confirm.reset(&screen_confirm, frame_w, frame_h);
}
/* as sworld_delete_selected opens it: destructive */
static void open_lake_house(const char* name) {
	open_typed(name, true);
}
static void render(void) {
	nquads = 0;
	recording = true;
	screen_confirm.render2D(&screen_confirm, frame_w, frame_h);
	recording = false;
}

static void check_live_confirm(void) {
	uint8_t widths[256];
	int fonts = 0;
	for(int f = 0; f < NFONTS; f++) {
		if(!load_font(font_paths[f], widths)) {
			assert(f == 2);
			continue;
		}
		fonts++;
		gutil_test_set_font_widths(widths);
		for(int fam = 0; fam < 3; fam++) {
			make_frame(&frames[0], fam);
			frame_w = 640;
			frame_h = 480;
			open_lake_house("Lake House");
			assert(screen_confirm_test_typed());
			/* the words: title, the world's name, the permanence line */
			const char* t[3];
			int y[3];
			const char *yes, *no;
			int safe;
			assert(screen_confirm_test_lines(t, y, &yes, &no, &safe) == 3);
			assert(!strcmp(t[0], "Delete world?") && !strcmp(t[1], "Lake House")
				   && !strcmp(t[2], "You can't get this world back."));
			assert(!strcmp(yes, "Delete world") && !strcmp(no, "Back"));
			assert(safe == SCREEN_CONFIRM_ANSWER_NO);
			assert(y[0] == 140 && y[1] == 184 && y[2] == 226);
			/* Back is the declared safe default and the opening highlight */
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
			assert(screen_confirm_focus_is_safe()
				   || gstate.players[0].current_screen != &screen_confirm);

			struct menu_confirm_layout l;
			struct gutil_hint_row hr;
			assert(screen_confirm_test_typed_layout(640, 480, &l, &hr));
			render();
			/* ONE highlight: the blue (row 86) material and the yellow ink are
			 * on Back and nowhere else; Delete is the idle row (66). */
			int widget_quads[2] = {0, 0}, focus_quads = 0, yellow = 0;
			int bx0[2] = {9999, 9999}, by0[2] = {9999, 9999}, bx1[2] = {0, 0},
				by1[2] = {0, 0};
			for(int k = 0; k < nquads; k++) {
				const struct quad* q = &quads[k];
				if(q->tex == &texture_gui_widgets) {
					int b = -1;
					for(int j = 0; j < 2; j++)
						if(q->x0 >= l.buttons[j].x
						   && q->x1 <= l.buttons[j].x + l.buttons[j].w
						   && q->y0 >= l.buttons[j].y
						   && q->y1 <= l.buttons[j].y + l.buttons[j].h)
							b = j;
					assert(b >= 0 && "widget material outside both buttons");
					widget_quads[b]++;
					if(q->x0 < bx0[b]) bx0[b] = q->x0;
					if(q->y0 < by0[b]) by0[b] = q->y0;
					if(q->x1 > bx1[b]) bx1[b] = q->x1;
					if(q->y1 > by1[b]) by1[b] = q->y1;
					if(q->v0 == 86) {
						assert(b == 1);
						focus_quads++;
					} else {
						assert(b == 0 && q->v0 == 66);
					}
				}
				if(q->tex == &texture_font && q->z == -1 && q->r == 0xFF
				   && q->g == 0xFF && q->b == 0xA0) {
					assert(q->x0 >= l.buttons[1].x
						   && q->x0 < l.buttons[1].x + l.buttons[1].w
						   && q->y0 >= l.buttons[1].y
						   && q->y1 <= l.buttons[1].y + l.buttons[1].h);
					yellow++;
				}
				/* button glyphs ONLY in the bottom row */
				if(q->tex == &texture_controls
				   || q->tex == &texture_approved_controls)
					assert(q->y0 >= l.hints.y);
			}
			assert(widget_quads[0] == 2 && widget_quads[1] == 2);
			assert(focus_quads == 2 && yellow == (int)strlen("Back"));
			/* draw bounds == pointer bounds == the layout, to the pixel */
			for(int b = 0; b < 2; b++) {
				struct gutil_button_bounds hb = screen_confirm_test_button(b);
				assert(bx0[b] == hb.x && by0[b] == hb.y
					   && bx1[b] == hb.x + hb.width && by1[b] == hb.y + hb.height);
				assert(hb.x == l.buttons[b].x && hb.width == l.buttons[b].w);
				assert(screen_confirm_test_hit(hb.x, hb.y) == b);
				assert(screen_confirm_test_hit(hb.x + hb.width - 0.01F,
											   hb.y + hb.height - 0.01F) == b);
				assert(screen_confirm_test_hit(hb.x - 0.01F, hb.y) != b);
				assert(screen_confirm_test_hit(hb.x + hb.width, hb.y) != b);
				assert(screen_confirm_test_hit(hb.x, hb.y - 0.01F) != b);
				assert(screen_confirm_test_hit(hb.x, hb.y + hb.height) != b);
			}
			/* the hint row: the mockup's three, Move a legend, in the band */
			assert(hr.count == 3 && hr.omitted_count == 0);
			assert(!strcmp(hr.cells[0].label, "Move") && hr.cells[0].legend);
			assert(!strcmp(hr.cells[1].label, "Select")
				   && !strcmp(hr.cells[2].label, "Back"));
			assert(hr.cells[2].glyph[0] == frames[0].glyphs[IB_INVENTORY]);
			assert(hr.strip.y + hr.strip.height == 456 && hr.strip.y >= l.hints.y);

			/* D-pad moves the one highlight; A on Back answers NO */
			press(IB_GUI_LEFT);
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
			render();
			for(int k = 0; k < nquads; k++)
				if(quads[k].tex == &texture_gui_widgets && quads[k].v0 == 86)
					assert(quads[k].x0 >= l.buttons[0].x
						   && quads[k].x1 <= l.buttons[0].x + l.buttons[0].w);
			press(IB_GUI_RIGHT);
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
			press(IB_GUI_CLICK);
			assert(fe_answered && !fe_answer && "Back did not answer NO");

			/* Back-out leaves too, answering NO */
			open_lake_house("Lake House");
			press(IB_INVENTORY);
			assert(fe_answered && !fe_answer);

			/* a pointer-armed Delete never fires once the pointer is lost */
			open_lake_house("Lake House");
			ptr_valid = true;
			ptr_x = l.buttons[0].x + 20.0F;
			ptr_y = l.buttons[0].y + 10.0F;
			idle();
			idle();
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
			ptr_valid = false;
			idle();
			/* r2 (R-UI01a P1-1): the loss itself returns the highlight to
			 * Back, so A now answers what is highlighted -- Back -- and
			 * never the pointer-armed Delete. */
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO);
			press(IB_GUI_CLICK);
			assert((!fe_answered || !fe_answer)
				   && "a lowered Remote answered the pointer-armed Delete");
			/* the pointer reappearing over Back never answers Delete */
			open_lake_house("Lake House");
			ptr_valid = true;
			ptr_x = l.buttons[1].x + 20.0F;
			ptr_y = l.buttons[1].y + 10.0F;
			idle();
			press(IB_GUI_CLICK);
			assert(!fe_answered || !fe_answer);
			ptr_valid = false;

			/* the longest name fits with "...", never cut mid-glyph */
			char longest[160];
			memset(longest, 'W', sizeof longest - 1);
			longest[sizeof longest - 1] = '\0';
			open_lake_house(longest);
			assert(screen_confirm_test_lines(t, y, NULL, NULL, NULL) == 3);
			size_t n = strlen(t[1]);
			assert(n > 3 && !strcmp(t[1] + n - 3, "..."));
			assert(gutil_font_width(t[1], 16) <= l.subject.w);
			assert(strncmp(t[1], longest, n - 3) == 0);

			/* split frame: the same card in the pane's own safe area, 4 cap */
			frame_h = 240;
			open_lake_house("Lake House");
			struct menu_confirm_layout ls;
			assert(screen_confirm_test_typed_layout(640, 240, &ls, &hr));
			assert(hr.count == 3 && hr.strip.y + hr.strip.height == 228);
			render();
			for(int k = 0; k < nquads; k++)
				if(quads[k].tex == &texture_gui_widgets)
					assert(quads[k].y0 >= ls.panel.y
						   && quads[k].y1 <= ls.panel.y + ls.panel.h
						   && quads[k].y1 <= 228);
			struct gutil_button_bounds sb = screen_confirm_test_button(1);
			assert(sb.y == ls.buttons[1].y && sb.x == ls.buttons[1].x);
			frame_h = 480;
		}
	}
	/* The legacy opener still draws the legacy dialog. */
	screen_confirm_setup("Remove this saved server?", "x", "Remove", "Cancel",
						 SCREEN_CONFIRM_ANSWER_NO, dummy_cb);
	assert(!screen_confirm_test_typed());
	const char* t[3];
	int y[3];
	assert(screen_confirm_test_lines(t, y, NULL, NULL, NULL) == 2);
	printf("PASS C typed confirm (%d fonts x 3 families): name + permanence "
		   "line, Back safe default and the only blue/yellow highlight, glyphs "
		   "only in the bottom row, draw == hit to the pixel, D-pad, Back/NO, "
		   "pointer-loss guard, long name '...', split pane\n", fonts);
}

/* ==== C2 (R-UI01a P1-1): pointer loss returns the highlight to Back ====== */
static void open_legacy_remove(void) {
	fe_answered = false;
	screen_confirm_setup("Remove this saved server?",
						 "'Friends server' will be lost forever!", "Remove",
						 "Cancel", SCREEN_CONFIRM_ANSWER_NO, fe_cb);
	ptr_valid = false;
	screen_confirm.reset(&screen_confirm, frame_w, frame_h);
}
static void aim_button(int k) {
	struct gutil_button_bounds b = screen_confirm_test_button(k);
	ptr_x = b.x + b.width / 2.0F;
	ptr_y = b.y + b.height / 2.0F;
}
static void check_pointer_loss_reacquire(void) {
	frame_w = 640;
	frame_h = 480;
	make_frame(&frames[0], 0);
	int cases = 0;
	for(int legacy = 0; legacy < 2; legacy++)
		for(int variant = 0; variant < 3; variant++) {
			if(legacy)
				open_legacy_remove();
			else
				open_lake_house("Lake House");
			assert(screen_confirm_test_typed() == !legacy);
			if(variant < 2) {
				/* hover Delete: the sprite arms it */
				ptr_valid = true;
				aim_button(SCREEN_CONFIRM_ANSWER_YES);
				idle();
				idle();
			} else {
				/* or the D-pad arms it with the sprite on the backdrop */
				press(IB_GUI_LEFT);
				ptr_valid = true;
				ptr_x = ptr_y = 5.0F;
				idle();
			}
			assert(screen_confirm_test_highlight()
				   == SCREEN_CONFIRM_ANSWER_YES);
			/* the pointer is lost for ONE frame... */
			ptr_valid = false;
			idle();
			if(screen_confirm_test_highlight() != SCREEN_CONFIRM_ANSWER_NO)
				fprintf(stderr, "C2 %s variant %d: highlight stayed on Delete "
						"after pointer loss\n", legacy ? "legacy" : "typed",
						variant);
			assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_NO
				   && "pointer loss must return the highlight to Back");
			/* ...and comes back over Delete: a fresh Select (same frame, or
			 * after resting there) never answers it */
			ptr_valid = true;
			aim_button(SCREEN_CONFIRM_ANSWER_YES);
			if(variant == 1) {
				idle();
				idle();
				idle();
			}
			press(IB_GUI_CLICK);
			assert(!fe_answered && "reacquired pointer fired Delete");
			ptr_valid = false;
			idle();
			cases++;
		}
	assert(cases == 6);
	puts("PASS C2 pointer loss -> highlight back to the safe answer; "
		 "reacquire over Delete + fresh Select never answers YES (typed and "
		 "legacy remove-server; pointer-armed, rested, D-pad-armed)");
}

/* ==== C3 (R-UI01a P1-2): a press over no button never fires Delete ====== */
static void check_press_off_buttons(void) {
	frame_w = 640;
	frame_h = 480;
	make_frame(&frames[0], 0);
	struct menu_confirm_layout l;
	struct gutil_hint_row hr;
	open_lake_house("Lake House");
	assert(screen_confirm_test_typed_layout(640, 480, &l, &hr));
	assert(hr.count == 3 && hr.cells[0].legend);
	struct {
		const char* what;
		float x, y;
	} spots[] = {
		{"Move legend", hr.cells[0].rect.x + hr.cells[0].rect.width / 2.0F,
		 hr.cells[0].rect.y + hr.cells[0].rect.height / 2.0F},
		{"Select hint", hr.cells[1].rect.x + hr.cells[1].rect.width / 2.0F,
		 hr.cells[1].rect.y + hr.cells[1].rect.height / 2.0F},
		{"Back hint", hr.cells[2].rect.x + hr.cells[2].rect.width / 2.0F,
		 hr.cells[2].rect.y + hr.cells[2].rect.height / 2.0F},
		{"title strip", l.title.x + 4.0F, l.title.y + 4.0F},
		{"card text", l.subject.x + 2.0F, l.subject.y + 2.0F},
		{"button gap",
		 (l.buttons[0].x + l.buttons[0].w + l.buttons[1].x) / 2.0F,
		 l.buttons[0].y + 10.0F},
		{"backdrop", 5.0F, 5.0F},
	};
	int n = (int)(sizeof spots / sizeof spots[0]);
	/* opener 0 = typed delete world (destructive), 1 = legacy remove server,
	 * 2 = typed but NOT flagged destructive. r3 (Sol R-UI01b P1-2, maintainer
	 * ruling 2026-11-19): the pointer-must-be-on-it rule is the destructive
	 * typed opener's ONLY; the other two keep b274e235a's Select, under which
	 * A3 NEW-4's D-pad answer still fires with a live sprite over nothing. */
	for(int opener = 0; opener < 3; opener++)
		for(int k = 0; k < n; k++) {
			if(opener == 1)
				open_legacy_remove();
			else
				open_typed("Lake House", opener == 0);
			press(IB_GUI_LEFT); /* D-pad highlights Delete */
			assert(screen_confirm_test_highlight()
				   == SCREEN_CONFIRM_ANSWER_YES);
			ptr_valid = true;
			ptr_x = spots[k].x;
			ptr_y = spots[k].y;
			assert(screen_confirm_test_hit(ptr_x, ptr_y)
				   == GUTIL_MENU_TARGET_NONE);
			idle();
			press(IB_GUI_CLICK);
			bool fired = fe_answered && fe_answer;
			if(fired != (opener != 0))
				fprintf(stderr, "C3 opener %d: press over '%s' %s\n", opener,
						spots[k].what, fe_answered
							? (fe_answer ? "answered YES" : "answered NO")
							: "did nothing");
			if(opener == 0)
				assert(!fe_answered && "press over no button fired Delete");
			else
				assert(fired && "legacy Select over nothing changed (b274e235a "
								"answers the D-pad's highlight)");
			ptr_valid = false;
			idle();
		}
	/* Not over-blocked: with NO pointer the D-pad still confirms (R-D), and
	 * the sprite resting on Delete still confirms. */
	open_lake_house("Lake House");
	press(IB_GUI_LEFT);
	press(IB_GUI_CLICK);
	assert(fe_answered && fe_answer);
	open_lake_house("Lake House");
	ptr_valid = true;
	aim_button(SCREEN_CONFIRM_ANSWER_YES);
	idle();
	idle();
	press(IB_GUI_CLICK);
	assert(fe_answered && fe_answer);
	ptr_valid = false;
	/* and A over the backdrop with Back highlighted still dismisses (D1) */
	open_lake_house("Lake House");
	ptr_valid = true;
	ptr_x = ptr_y = 5.0F;
	idle();
	press(IB_GUI_CLICK);
	assert(fe_answered && !fe_answer);
	ptr_valid = false;
	printf("PASS C3 live dialog, D-pad-highlighted Delete: Select over %d "
		   "non-button spots (Move legend, hint cells, card, gap, backdrop) "
		   "does nothing on the destructive typed opener and still answers on "
		   "legacy / non-destructive openers (b274e235a); no-pointer D-pad and "
		   "sprite-on-Delete still confirm; Back over the backdrop still "
		   "dismisses\n",
		   n);
}

/* ==== C4 (Sol R-UI01b P1-1): loss + Left/Right on the SAME frame ========= */
/* One frame with the pointer gone AND a direction pressed. */
static void loss_nav_frame(enum input_button dir) {
	ptr_valid = false;
	press(dir);
}
static void check_loss_nav_same_frame(void) {
	frame_w = 640;
	frame_h = 480;
	make_frame(&frames[0], 0);
	memset(held, 0, sizeof held);
	int cases = 0;
	static const enum input_button dirs[2] = {IB_GUI_LEFT, IB_GUI_RIGHT};
	for(int legacy = 0; legacy < 2; legacy++)
		for(int arm = 0; arm < 2; arm++)
			for(int d = 0; d < 2; d++)
				for(int rest = 0; rest < 2; rest++) {
					if(legacy)
						open_legacy_remove();
					else
						open_lake_house("Lake House");
					const char* who = legacy ? "legacy remove-server"
											 : "typed delete";
					if(arm == 0) { /* the sprite arms Delete */
						ptr_valid = true;
						aim_button(SCREEN_CONFIRM_ANSWER_YES);
						idle();
						idle();
					} else { /* the D-pad arms it, sprite on the backdrop */
						press(IB_GUI_LEFT);
						ptr_valid = true;
						ptr_x = ptr_y = 5.0F;
						idle();
					}
					assert(screen_confirm_test_highlight()
						   == SCREEN_CONFIRM_ANSWER_YES);
					/* (1) loss + Left/Right on the same frame */
					loss_nav_frame(dirs[d]);
					if(screen_confirm_test_highlight()
					   != SCREEN_CONFIRM_ANSWER_NO)
						fprintf(stderr, "C4 %s arm %d dir %d: loss+nav frame "
								"ended on Delete\n", who, arm, d);
					assert(screen_confirm_test_highlight()
							   == SCREEN_CONFIRM_ANSWER_NO
						   && "loss frame must end on the safe answer");
					assert(!fe_answered);
					/* (2) reacquire over Delete; Select at once, or after
					 * resting there */
					ptr_valid = true;
					aim_button(SCREEN_CONFIRM_ANSWER_YES);
					if(rest) {
						idle();
						idle();
					}
					press(IB_GUI_CLICK);
					if(fe_answered && fe_answer)
						fprintf(stderr, "C4 %s arm %d dir %d rest %d: "
								"reacquire + Select answered Delete\n", who,
								arm, d, rest);
					assert(!(fe_answered && fe_answer)
						   && "loss+nav+reacquire+Select fired Delete");
					ptr_valid = false;
					idle();
					cases++;
				}
	assert(cases == 16);

	/* (3) typed destructive only: after a loss, a DELIBERATE D-pad step onto
	 * Delete (pointer still off) followed by the pointer reappearing over
	 * Delete with Select on that very frame does not fire -- the sprite has
	 * not been settled on Delete for a full frame. One settled frame, Select
	 * released, a fresh Select: fires. (Legacy keeps b274e235a here.) */
	open_lake_house("Lake House");
	ptr_valid = true;
	aim_button(SCREEN_CONFIRM_ANSWER_YES);
	idle();
	ptr_valid = false;
	idle(); /* the loss */
	press(IB_GUI_LEFT); /* deliberate step, pointer off: Delete */
	assert(screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	ptr_valid = true;
	aim_button(SCREEN_CONFIRM_ANSWER_YES);
	press(IB_GUI_CLICK); /* reacquire frame */
	if(fe_answered)
		fprintf(stderr, "C4 (3): Delete fired on the reacquire frame\n");
	assert(!fe_answered && "Delete fired on the reacquire frame");
	idle(); /* one full settled frame over Delete, Select up */
	press(IB_GUI_CLICK);
	assert(fe_answered && fe_answer
		   && "settled sprite on Delete + fresh Select must delete");

	/* (4) Select must be RELEASED while settled: held through the settle
	 * frames, the press does not count; released one frame, it does. */
	open_lake_house("Lake House");
	ptr_valid = true;
	aim_button(SCREEN_CONFIRM_ANSWER_YES);
	idle();
	ptr_valid = false;
	idle(); /* the loss */
	ptr_valid = true;
	aim_button(SCREEN_CONFIRM_ANSWER_YES);
	press(IB_GUI_CLICK); /* ruling B: focus only, onto Delete */
	assert(!fe_answered
		   && screen_confirm_test_highlight() == SCREEN_CONFIRM_ANSWER_YES);
	held[IB_GUI_CLICK] = true; /* Select held, no fresh edge */
	idle();
	idle();
	press(IB_GUI_CLICK); /* an edge reported while it was never released */
	if(fe_answered)
		fprintf(stderr, "C4 (4): Select held through the settle fired\n");
	assert(!fe_answered && "Select held through the settle fired Delete");
	held[IB_GUI_CLICK] = false;
	idle(); /* released, still settled on Delete */
	press(IB_GUI_CLICK);
	assert(fe_answered && fe_answer);
	ptr_valid = false;
	memset(held, 0, sizeof held);

	/* (5) the D-pad still confirms with the pointer OFF screen */
	open_lake_house("Lake House");
	press(IB_GUI_LEFT);
	press(IB_GUI_CLICK);
	assert(fe_answered && fe_answer);
	puts("PASS C4 loss + Left/Right on one frame ends on the safe answer and "
		 "reacquire + Select never deletes (typed delete and legacy "
		 "remove-server, sprite- and D-pad-armed, both directions, at once "
		 "and rested); typed delete after a loss needs a settled frame and a "
		 "released Select; D-pad with no pointer still confirms");
}

/* ==== M (R-UI01a P2-3): Move shows the bindings that move focus ========= */
static void check_move_legend(void) {
	frame_w = 640;
	frame_h = 480;
	struct menu_confirm_layout l;
	struct gutil_hint_row hr;
	/* LEFT and RIGHT on the whole-D-pad cell, UP remapped elsewhere: Move
	 * shows the D-pad cell once, never UP's. */
	make_frame(&frames[0], 1);
	frames[0].glyphs[IB_GUI_UP] = 7;
	open_lake_house("Lake House");
	assert(screen_confirm_test_typed_layout(640, 480, &l, &hr));
	assert(!strcmp(hr.cells[0].label, "Move"));
	assert(hr.cells[0].glyph_count == 1 && hr.cells[0].glyph[0] == 24
		   && "Move must show LEFT/RIGHT's glyph, not UP's");
	/* owner remap splits LEFT and RIGHT: both shown, in that order */
	frames[0].glyphs[IB_GUI_LEFT] = 5;
	frames[0].glyphs[IB_GUI_RIGHT] = 6;
	frames[0].glyphs[IB_GUI_UP] = 24;
	assert(screen_confirm_test_typed_layout(640, 480, &l, &hr));
	assert(hr.cells[0].glyph_count == 2 && hr.cells[0].glyph[0] == 5
		   && hr.cells[0].glyph[1] == 6);
	/* the owner's own frame is the one read (player 1's differs) */
	make_frame(&frames[1], 2);
	frames[1].glyphs[IB_GUI_LEFT] = frames[1].glyphs[IB_GUI_RIGHT] = 37;
	assert(screen_confirm_test_typed_layout(640, 480, &l, &hr));
	assert(hr.cells[0].glyph[0] == 5);
	make_frame(&frames[0], 0);
	puts("PASS M Move legend = the owner's LEFT/RIGHT bindings (one glyph "
		 "when shared, the pair when remapped apart), never UP");
}

/* ==== H2 (R-UI01a P2-4): reserved cells count toward the cap and never
 * leave the safe rectangle ================================================ */
static bool row_inside(const struct gutil_hint_row* r,
					   struct gutil_button_bounds s) {
	if(r->strip.x < s.x || r->strip.y < s.y
	   || r->strip.x + r->strip.width > s.x + s.width
	   || r->strip.y + r->strip.height > s.y + s.height)
		return false;
	for(int k = 0; k < r->count; k++) {
		const struct gutil_button_bounds* c = &r->cells[k].rect;
		if(c->x < s.x || c->x + c->width > s.x + s.width || c->y < s.y
		   || c->y + c->height > s.y + s.height)
			return false;
	}
	return true;
}
static void check_hint_failsafe(void) {
	uint8_t widths[256];
	assert(load_font(font_paths[0], widths));
	gutil_test_set_font_widths(widths);
	struct input_player_frame in;
	make_frame(&in, 0);
	struct gutil_button_bounds full = {32, 24, 576, 432};
	struct gutil_button_bounds top = {32, 24, 576, 204};
	struct gutil_hint_row r;
	/* six reserved items: over the full cap of 5 -> no row, all reported */
	const struct gutil_hint_item six[] = {
		{{IB_GUI_CLICK}, 1, "A", 0, true},
		{{IB_GUI_SPLIT}, 1, "B", 0, true},
		{{IB_GUI_QUICK_MOVE}, 1, "C", 0, true},
		{{IB_GUI_DROP}, 1, "D", 0, true},
		{{IB_GUI_PREVIOUS}, 1, "E", 0, true},
		{{IB_INVENTORY}, 1, "F", 0, true}};
	bool ok6 = gutil_hint_row_layout_locked(&in, full, false,
		GUTIL_HINT_ALIGN_CENTRE, six, 6, 0u, &r);
	if(ok6)
		fprintf(stderr, "H2: 6 reserved items full -> row of %d cells\n",
				r.count);
	assert(!ok6 && r.count == 0 && r.strip.width == 0 && r.omitted_count == 6);
	/* five reserved in a split pane (cap 4) likewise; five full fits */
	assert(!gutil_hint_row_layout_locked(&in, top, true,
		GUTIL_HINT_ALIGN_CENTRE, six, 5, 0u, &r));
	assert(r.count == 0 && r.omitted_count == 5);
	assert(gutil_hint_row_layout_locked(&in, full, false,
		GUTIL_HINT_ALIGN_CENTRE, six, 5, 0u, &r));
	assert(r.count == 5 && row_inside(&r, full));
	/* a legend + a kept item with long labels, swept over every safe width
	 * and both alignments, Remote and chord owners: a returned row is never
	 * over the cap nor outside the rectangle; legends lose their label
	 * first; too narrow -> no row */
	const struct gutil_hint_item two[] = {
		{{IB_GUI_UP}, 1, "Move the highlight", 0, false},
		{{IB_GUI_CLICK}, 1, "Select", 1, false},
		{{IB_INVENTORY}, 1, "Back to the world list", 2, true}};
	struct input_player_frame chords = in;
	for(int b = 0; b < IB_COUNT; b++)
		if(chords.glyphs[b] >= 0)
			chords.glyphs[b] = CHORD(4, chords.glyphs[b] % 64);
	int glyph_only_legend = 0, glyph_only_all = 0, refused = 0, full_rows = 0;
	for(int o = 0; o < 2; o++)
		for(int split = 0; split < 2; split++)
			for(int al = 0; al < 2; al++)
				for(int w = 8; w <= 576; w += 2) {
					struct gutil_button_bounds s = {32, split ? 252 : 24, w,
													split ? 204 : 432};
					bool ok = gutil_hint_row_layout_locked(
						o ? &chords : &in, s, split != 0,
						(enum gutil_hint_align)al, two, 3, 1u, &r);
					if(!ok) {
						assert(r.count == 0 && r.strip.width == 0
							   && r.omitted_count == 3);
						refused++;
						continue;
					}
					assert(r.count <= (split ? GUTIL_HINT_CAP_SPLIT
											 : GUTIL_HINT_CAP_FULL));
					if(!row_inside(&r, s))
						fprintf(stderr, "H2: width %d split %d owner %d: strip "
								"x %d w %d outside safe x %d w %d\n", w, split,
								o, r.strip.x, r.strip.width, s.x, s.width);
					assert(row_inside(&r, s) && "hint row outside safe rect");
					int mv = row_find(&r, 0), bk = row_find(&r, 2);
					assert(mv >= 0 && bk >= 0);
					bool mv_bare = r.cells[mv].label_w == 0
						&& r.cells[mv].label[0] == '\0';
					bool bk_bare = r.cells[bk].label_w == 0
						&& r.cells[bk].label[0] == '\0';
					assert(!bk_bare || mv_bare); /* legend shortens first */
					if(mv_bare && !bk_bare)
						glyph_only_legend++;
					else if(bk_bare)
						glyph_only_all++;
					else
						full_rows++;
					if(mv_bare || bk_bare)
						assert(row_find(&r, 1) < 0);
				}
	assert(glyph_only_legend > 0 && glyph_only_all > 0 && refused > 0
		   && full_rows > 0);
	/* a safe rectangle shorter than one strip: no row */
	struct gutil_button_bounds flat = {32, 24, 576, GUTIL_HINT_STRIP_H - 1};
	assert(!gutil_hint_row_layout_locked(&in, flat, false,
		GUTIL_HINT_ALIGN_CENTRE, two, 3, 1u, &r));
	assert(r.count == 0);
	printf("PASS H2 reserved cells count toward the cap (6 full / 5 split "
		   "refused); width sweep: %d full rows, %d legend glyph-only, %d all "
		   "glyph-only, %d refused, none outside the safe rect\n", full_rows,
		   glyph_only_legend, glyph_only_all, refused);
}
/* ==== K: the DESIGN-BUILD 11-22 kit (plan step K, R2.2) ===================
 * The shared pieces lanes 1-3 build the r20/r21 pictures from:
 *   K1 the design frame and the pane base: ox 0 at 640 / 81 at 802; a split
 *      pane's content starts at row b = 24 (top) / 12 (bottom);
 *   K2 hint row style B geometry: split glyph rows b+178..b+201 (unchanged),
 *      split words at b+182 (one row higher than before); full screen
 *      unchanged (glyphs 430, words 435); at 640 and 802, both panes, both
 *      layout entries;
 *   K3 hint row style B paint: every word and every glyph is drawn twice --
 *      first solid black 2 px right and down, then itself (white words);
 *      the font's grey shadow is gone;
 *   K4 the menu material: neutral == Beta's container inks (the old
 *      constants), the painters read it, NULL restores neutral;
 *   K5 the well and the name strip (name left, "x N" pale and right);
 *   K6 the ONE tab look: the open tab is panel-coloured over its whole
 *      rectangle and, joined, paints 4 rows into the box (no line under it);
 *      a closed tab starts 6 rows lower and is darker; no blending; the
 *      small boxed page tabs (under 24 rows) do not drop;
 *   K7 the armour outline (Beta's own slot outlines, items.png column 15).
 * On the pre-kit base the API is absent: the shims below make K compile and
 * FAIL there (RED), never pass. */
#ifndef GUTIL_TAB_DROP
#define KIT_BASE_PROBE 1
struct menu_material {
	uint8_t panel[3], light[3], shadow[3], outline[3], strip[3], strip_edge[3],
		tab_open[3], tab_closed[3], ink[3];
};
static void menu_material_neutral(struct menu_material* m) {
	memset(m, 0, sizeof(*m));
}
static const struct menu_material* menu_material_get(void) {
	static struct menu_material none;
	return &none;
}
static void menu_material_set(const struct menu_material* m) { (void)m; }
static void gutil_well(const struct gutil_button_bounds* r) { (void)r; }
static void gutil_name_strip(const struct gutil_button_bounds* r,
							 const char* name, const char* right) {
	(void)r; (void)name; (void)right;
}
static void gutil_armour_outline(struct tex_gfx* t, int x, int y, int extent,
								 int piece) {
	(void)t; (void)x; (void)y; (void)extent; (void)piece;
}
static int gutil_tab_drop(const struct gutil_tab_strip* s, int k) {
	(void)s; (void)k;
	return -1;
}
static int menu_frame_ox(int width) { (void)width; return -1; }
static int menu_pane_base(enum menu_pane pane) { (void)pane; return -1; }
#define KIT_TAB(j, d)
#else
#define KIT_TAB(j, d) .joined = (j), .drop = (d),
#endif

static int kit_failed;
#define KCHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			kit_failed++; \
			printf("  FAIL [K] line %d: ", __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while(0)

static bool q_rgb(const struct quad* q, int r, int g, int b) {
	return q->r == r && q->g == g && q->b == b;
}
static bool q_is(const struct quad* q, int x, int y, int w, int h) {
	return q->x0 == x && q->y0 == y && q->x1 - q->x0 == w && q->y1 - q->y0 == h;
}
/* Index of the first untextured quad at exactly this rectangle from `from`,
 * or -1. An untextured quad is recorded with whatever texture was bound
 * last, so it is told by the gfx_texture(false) bracket: its uv is 0,0 and
 * the painters here draw nothing else at uv 0,0 with these exact sizes. */
static int q_find(int from, int x, int y, int w, int h) {
	for(int k = from; k < nquads; k++)
		if(q_is(&quads[k], x, y, w, h))
			return k;
	return -1;
}
/* SPLITINV-MATCH (2026-11-23): the kit's box is Beta's container frame
 * (gui/crafting.png 0,0 176x166 nine-sliced, as the approved pictures draw
 * it). kit_raster paints the recorded quads, in order, into a canvas of GUI
 * units (2 px) from (x0, y0); each unit holds the red channel of the last
 * quad over it, -1 where nothing was painted. */
#define KIT_CAN 128
static int kit_canvas[KIT_CAN][KIT_CAN];
static void kit_raster(int x0, int y0) {
	for(int y = 0; y < KIT_CAN; y++)
		for(int x = 0; x < KIT_CAN; x++)
			kit_canvas[y][x] = -1;
	for(int k = 0; k < nquads; k++) {
		/* an untextured quad is recorded with the texture bound last; it is
		 * told by its uv 0,0 (q_find's rule) */
		if(quads[k].u0 || quads[k].v0)
			continue;
		for(int y = quads[k].y0; y < quads[k].y1; y += 2)
			for(int x = quads[k].x0; x < quads[k].x1; x += 2) {
				int ux = (x - x0) / 2, uy = (y - y0) / 2;
				if(x >= x0 && y >= y0 && ux < KIT_CAN && uy < KIT_CAN)
					kit_canvas[uy][ux] = quads[k].r;
			}
	}
}
/* The frame of a w x h unit card with its top-left at unit (0, 0): the four
 * 7x7 corners of Beta's panel and the bands between them, in the given inks
 * (outline, light, panel, shadow). `open_bottom` = a tab: the sides run to
 * the last row and there is no bottom edge. Returns the first wrong unit as
 * y * 1000 + x, or -1. */
static int kit_frame_wrong(int w, int h, int o, int l, int p, int sh,
						   bool open_bottom) {
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++) {
			int rx = w - 1 - x, by = h - 1 - y, want;
			/* outside the notched silhouette */
			bool out = (y == 0 && (x < 2 || rx < 3)) || (y == 1 && (x < 1 || rx < 2))
				|| (y == 2 && rx < 1);
			if(!open_bottom)
				out = out || (by == 0 && (x < 3 || rx < 2))
					|| (by == 1 && (x < 2 || rx < 1)) || (by == 2 && x < 1);
			bool edge = y == 0 || x == 0 || rx == 0 || (!open_bottom && by == 0)
				|| (y == 1 && (x == 1 || rx == 2)) || (y == 2 && rx == 1)
				|| (!open_bottom && ((by == 1 && (x == 2 || rx == 1))
									 || (by == 2 && x == 1)));
			if(out)
				want = -1;
			else if(edge)
				want = o;
			else if(!open_bottom && (by <= 2 || (by == 3 && rx == 3)) && x >= 3)
				want = sh; /* the bottom band (and its inner corner unit) */
			else if(rx <= 2 && y >= 3)
				want = sh; /* the right band */
			else if(y <= 2 && rx >= 3)
				want = l; /* the top band */
			else if(x <= 2 && (open_bottom || by >= 3))
				want = l; /* the left band */
			else if(x == 3 && y == 3)
				want = l; /* the top-left inner corner unit */
			else
				want = p;
			if(kit_canvas[y][x] != want)
				return y * 1000 + x;
		}
	return -1;
}
static void kit_record_begin(void) {
	nquads = 0;
	recording = true;
}

static void check_kit(void) {
	uint8_t widths[256];
	assert(load_font(font_paths[0], widths));
	gutil_test_set_font_widths(widths);
	struct input_player_frame in;
	make_frame(&in, 0);

	/* K1 */
	KCHECK(menu_frame_ox(640) == 0 && menu_frame_ox(802) == 81,
		   "frame ox: %d at 640, %d at 802 (want 0, 81)", menu_frame_ox(640),
		   menu_frame_ox(802));
	KCHECK(menu_pane_base(MENU_PANE_TOP) == 24
		   && menu_pane_base(MENU_PANE_BOTTOM) == 12
		   && menu_pane_base(MENU_PANE_FULL) == 0,
		   "pane base: top %d bottom %d full %d (want 24, 12, 0)",
		   menu_pane_base(MENU_PANE_TOP), menu_pane_base(MENU_PANE_BOTTOM),
		   menu_pane_base(MENU_PANE_FULL));

	/* K2 */
	const struct gutil_hint_item four[] = {
		{{IB_GUI_UP}, 1, "Move", 0, false},
		{{IB_GUI_CLICK}, 1, "Pick", 3, false},
		{{IB_GUI_QUICK_MOVE}, 1, "Quick move", 2, false},
		{{IB_INVENTORY}, 1, "Close", 1, true}};
	static const int frame_ws[2] = {640, 802};
	static const struct {
		enum menu_pane pane;
		int b;
	} split_panes[2] = {{MENU_PANE_TOP, 24}, {MENU_PANE_BOTTOM, 12}};
	struct gutil_hint_row r;
	for(int w = 0; w < 2; w++) {
		for(int p = 0; p < 2; p++) {
			struct menu_rect safe = menu_safe_rect(split_panes[p].pane, 0, 0,
												   frame_ws[w], 240);
			bool ok = gutil_hint_row_layout_locked(&in, bb(safe), true,
				GUTIL_HINT_ALIGN_CENTRE, four, 4, 1u, &r);
			int b = split_panes[p].b;
			KCHECK(ok && r.count == 4 && r.glyph_y == b + 178
				   && r.text_y == b + 182,
				   "split row w%d pane %d: ok %d count %d glyph_y %d text_y %d "
				   "(want %d, %d)", frame_ws[w], p, ok, r.count, r.glyph_y,
				   r.text_y, b + 178, b + 182);
			/* the legacy entry in a split pane: same centre line rule */
			ok = gutil_hint_row_layout(&in, 0, 0, frame_ws[w], 240, true,
									   GUTIL_HINT_ALIGN_CENTRE, four, 4, &r);
			KCHECK(ok && r.text_y == r.glyph_y + 4,
				   "legacy split row w%d: glyph_y %d text_y %d (want +4)",
				   frame_ws[w], r.glyph_y, r.text_y);
		}
		struct menu_rect safe = menu_safe_rect(MENU_PANE_FULL, 0, 0,
											   frame_ws[w], 480);
		bool ok = gutil_hint_row_layout_locked(&in, bb(safe), false,
			GUTIL_HINT_ALIGN_CENTRE, four, 4, 1u, &r);
		KCHECK(ok && r.glyph_y == 430 && r.text_y == 435,
			   "full row w%d: glyph_y %d text_y %d (want 430, 435)",
			   frame_ws[w], r.glyph_y, r.text_y);
	}

	/* K3: paint. The glyph sheets are not loaded in this rig; give them a
	 * non-NULL data pointer so the cells are drawn (the wrapped gfx never
	 * reads it). */
	void* sheet_data[2] = {texture_controls.data, texture_approved_controls.data};
	static uint8_t dummy_sheet[4];
	if(!texture_controls.data)
		texture_controls.data = dummy_sheet;
	if(!texture_approved_controls.data)
		texture_approved_controls.data = dummy_sheet;
	{
		struct menu_rect safe = menu_safe_rect(MENU_PANE_FULL, 0, 0, 640, 480);
		assert(gutil_hint_row_layout_locked(&in, bb(safe), false,
			GUTIL_HINT_ALIGN_CENTRE, four, 4, 1u, &r));
		kit_record_begin();
		gutil_hint_row_draw(&r);
		recording = false;
		int words = 0, word_twins = 0, glyphs = 0, glyph_twins = 0, grey = 0,
			other = 0;
		for(int k = 0; k < nquads; k++) {
			const struct quad* q = &quads[k];
			bool font = q->tex == &texture_font;
			if(q_rgb(q, 0, 0, 0))
				continue; /* a shadow; counted through its twin */
			if(font && q_rgb(q, 63, 63, 63)) {
				grey++; /* the font's own grey shadow: gone in style B */
				continue;
			}
			/* a key-cap label (ink 20) belongs to its glyph cell */
			bool cap = font && q_rgb(q, 20, 20, 20);
			if(font && !cap && !q_rgb(q, 255, 255, 255))
				other++;
			bool twin = false;
			for(int j = 0; j < k && !twin; j++)
				twin = quads[j].tex == q->tex && q_rgb(&quads[j], 0, 0, 0)
					&& quads[j].x0 == q->x0 + 2 && quads[j].y0 == q->y0 + 2
					&& quads[j].x1 == q->x1 + 2 && quads[j].y1 == q->y1 + 2
					&& quads[j].u0 == q->u0 && quads[j].v0 == q->v0;
			if(font && !cap) {
				words++;
				word_twins += twin;
			} else {
				glyphs++;
				glyph_twins += twin;
			}
		}
		KCHECK(words > 0 && word_twins == words,
			   "style B words: %d letter quads, %d with a black twin at "
			   "(+2,+2) drawn before them", words, word_twins);
		KCHECK(glyphs >= 4 && glyph_twins == glyphs,
			   "style B glyphs: %d glyph quads, %d with a black twin at "
			   "(+2,+2) drawn before them", glyphs, glyph_twins);
		KCHECK(grey == 0 && other == 0,
			   "style B: %d grey font-shadow quads, %d non-white word quads "
			   "(want 0, 0)", grey, other);
	}
	texture_controls.data = sheet_data[0];
	texture_approved_controls.data = sheet_data[1];

	/* K4: material */
	struct menu_material n, m;
	menu_material_neutral(&n);
	static const uint8_t want_n[9] = {0xC6, 0xFF, 0x55, 0x00, 0x8B, 0x37, 0xC6,
									  0x71, 0x40};
	const uint8_t* fields[9] = {n.panel, n.light, n.shadow, n.outline, n.strip,
								n.strip_edge, n.tab_open, n.tab_closed, n.ink};
	bool neutral_ok = sizeof(struct menu_material) == 27;
	for(int k = 0; k < 9; k++)
		for(int ch = 0; ch < 3; ch++)
			neutral_ok &= fields[k][ch] == want_n[k];
	KCHECK(neutral_ok, "the neutral material is not Beta's container inks "
		   "(C6 FF 55 00 8B 37 C6 71 40), size %d",
		   (int)sizeof(struct menu_material));
	KCHECK(!memcmp(menu_material_get(), &n, sizeof(n)),
		   "the material in use at start is not the neutral one");
	struct gutil_button_bounds card = {100, 60, 200, 120};
	kit_record_begin();
	gutil_light_card(&card);
	recording = false;
	/* SPLITINV-MATCH: no longer the pre-kit square card (outline, light and
	 * shadow one unit each): Beta's container frame, unit for unit */
	kit_raster(100, 60);
	KCHECK(nquads == 18 && kit_frame_wrong(100, 60, 0, 255, 0xC6, 0x55, false) < 0
		   && kit_canvas[60][0] == -1 && kit_canvas[0][100] == -1
		   && q_find(0, 100, 60 + GUTIL_CARD_FRAME_BODY, 200,
					 120 - 2 * GUTIL_CARD_FRAME_BODY) == 3,
		   "neutral light card: %d quads, first unit off Beta's frame %d "
		   "(y * 1000 + x)", nquads,
		   kit_frame_wrong(100, 60, 0, 255, 0xC6, 0x55, false));
	{
		/* under GUTIL_CARD_FRAME_MIN (the 16..22 px one-line notices) the
		 * card keeps one unit per edge: the pre-kit card */
		struct gutil_button_bounds low = {100, 60, 200, 22};
		kit_record_begin();
		gutil_light_card(&low);
		recording = false;
		KCHECK(GUTIL_CARD_FRAME_MIN == 24 && nquads == 4
			   && q_is(&quads[0], 100, 60, 200, 22) && q_rgb(&quads[0], 0, 0, 0)
			   && q_is(&quads[1], 102, 62, 196, 18)
			   && q_is(&quads[2], 104, 64, 194, 16)
			   && q_is(&quads[3], 104, 64, 192, 14)
			   && q_rgb(&quads[3], 0xC6, 0xC6, 0xC6),
			   "a 22 px card is not the one-unit card (%d quads)", nquads);
	}
	m = n;
	m.panel[0] = 0x90, m.panel[1] = 0xA0, m.panel[2] = 0xB0;
	m.light[0] = 0xE0, m.light[1] = 0xE8, m.light[2] = 0xF0;
	m.shadow[0] = 0x30, m.shadow[1] = 0x38, m.shadow[2] = 0x40;
	m.outline[0] = 0x10, m.outline[1] = 0x08, m.outline[2] = 0x18;
	m.strip[0] = 0x60, m.strip[1] = 0x68, m.strip[2] = 0x70;
	m.strip_edge[0] = 0x20, m.strip_edge[1] = 0x28, m.strip_edge[2] = 0x2C;
	menu_material_set(&m);
	kit_record_begin();
	gutil_light_card(&card);
	recording = false;
	kit_raster(100, 60);
	KCHECK(nquads == 18 && kit_frame_wrong(100, 60, 0x10, 0xE0, 0x90, 0x30, false) < 0
		   && q_rgb(&quads[0], 0x10, 0x08, 0x18) && q_rgb(&quads[7], 0xE0, 0xE8, 0xF0)
		   && q_rgb(&quads[10], 0x90, 0xA0, 0xB0) && q_rgb(&quads[14], 0x30, 0x38, 0x40),
		   "the light card does not read the material (%d quads)", nquads);
	struct gutil_button_bounds strip = {112, 72, 176, 30};
	kit_record_begin();
	gutil_title_strip(&strip, NULL);
	recording = false;
	/* SPLITINV-MATCH: + the slot art's two corner units in the strip's own
	 * colour (top-right, bottom-left), as the pictures' nine-sliced slot */
	KCHECK(nquads == 5 && q_is(&quads[0], 112, 72, 176, 30)
		   && q_rgb(&quads[0], 0x20, 0x28, 0x2C) && q_is(&quads[1], 114, 74, 174, 28)
		   && q_rgb(&quads[1], 0xE0, 0xE8, 0xF0) && q_is(&quads[2], 114, 74, 172, 26)
		   && q_rgb(&quads[2], 0x60, 0x68, 0x70)
		   && q_is(&quads[3], 112 + 176 - 2, 72, 2, 2) && q_rgb(&quads[3], 0x60, 0x68, 0x70)
		   && q_is(&quads[4], 112, 72 + 30 - 2, 2, 2) && q_rgb(&quads[4], 0x60, 0x68, 0x70),
		   "the title strip does not read the material (%d quads)", nquads);
	menu_material_set(NULL);
	KCHECK(!memcmp(menu_material_get(), &n, sizeof(n)),
		   "menu_material_set(NULL) does not restore the neutral material");
	kit_record_begin();
	gutil_title_strip(&strip, NULL);
	recording = false;
	KCHECK(nquads == 5 && q_rgb(&quads[0], 0x37, 0x37, 0x37)
		   && q_rgb(&quads[1], 255, 255, 255) && q_rgb(&quads[2], 0x8B, 0x8B, 0x8B)
		   && q_rgb(&quads[3], 0x8B, 0x8B, 0x8B) && q_rgb(&quads[4], 0x8B, 0x8B, 0x8B),
		   "neutral title strip: not the pre-kit strip + its two corner units "
		   "(%d quads)", nquads);

	/* K5: the well and the name strip (P20 chest-split, bottom pane: the
	 * strip {40,b+121,270,30}, b = 12). */
	struct gutil_button_bounds ns = {40, 133, 270, 30};
	kit_record_begin();
	gutil_well(&ns);
	recording = false;
	KCHECK(nquads == 5 && q_is(&quads[0], 40, 133, 270, 30)
		   && q_rgb(&quads[0], 0x37, 0x37, 0x37) && q_is(&quads[2], 42, 135, 266, 26)
		   && q_rgb(&quads[2], 0x8B, 0x8B, 0x8B) && q_is(&quads[3], 308, 133, 2, 2)
		   && q_is(&quads[4], 40, 161, 2, 2), "the well: %d quads", nquads);
	kit_record_begin();
	gutil_name_strip(&ns, "Cobblestone", "x 64");
	recording = false;
	int name_x = 1 << 20, name_y = -1, right_x0 = 1 << 20, right_x1 = -1,
		right_y = -1;
	for(int k = 5; k < nquads; k++) {
		const struct quad* q = &quads[k];
		if(q->tex != &texture_font)
			continue;
		if(q_rgb(q, 255, 255, 255)) {
			if(q->x0 < name_x)
				name_x = q->x0;
			name_y = q->y0;
		} else if(q_rgb(q, 214, 214, 214)) {
			if(q->x0 < right_x0)
				right_x0 = q->x0;
			if(q->x1 > right_x1)
				right_x1 = q->x1;
			right_y = q->y0;
		}
	}
	int right_w = gutil_font_width("x 64", 16);
	KCHECK(nquads > 5 && q_is(&quads[0], 40, 133, 270, 30) && name_x == 48
		   && name_y == 141,
		   "name strip: name starts at %d,%d (want 48,141), %d quads", name_x,
		   name_y, nquads);
	KCHECK(right_x0 == 40 + 270 - 8 - right_w && right_y == 141
		   && right_x1 > right_x0,
		   "name strip: the right text spans %d..%d at y %d (want from %d, "
		   "its measured width ending 8 px inside, y 141)", right_x0, right_x1,
		   right_y, 40 + 270 - 8 - right_w);

	/* K6: tabs. The P20 packs box top is row 88; tabs rows 54..87. */
	static const char* const labels[3] = {"Load", "Create", "Join"};
	struct gutil_button_bounds tabs[3] = {
		{52, 54, 66, 34}, {120, 54, 82, 34}, {204, 54, 60, 34}};
	struct gutil_tab_strip ts = {.count = 3, .active = 0, .focus = -1,
								 .tabs = tabs, .labels = labels,
								 KIT_TAB(true, 0)};
	/* DESIGN-GAPS-2: a joined strip of WORD tabs drops its closed tabs 8 rows
	 * (the pictures' _draw_tabs: the closed tab is drawn at y - th + 8); it
	 * was the icon strips' 6. The same strip without labels keeps 6. */
	KCHECK(gutil_tab_drop(&ts, 0) == 0 && gutil_tab_drop(&ts, 1) == 8
		   && gutil_tab_drop(&ts, 2) == 8 && GUTIL_WORD_TAB_DROP == 8,
		   "tab drop: open %d, closed %d %d (want 0, 8, 8)",
		   gutil_tab_drop(&ts, 0), gutil_tab_drop(&ts, 1),
		   gutil_tab_drop(&ts, 2));
	{
		struct gutil_tab_strip icons = ts;
		icons.labels = NULL;
		KCHECK(gutil_tab_drop(&icons, 1) == GUTIL_TAB_DROP && GUTIL_TAB_DROP == 6,
			   "an icon strip's closed tab drops %d (want 6)", gutil_tab_drop(&icons, 1));
	}
	kit_record_begin();
	gutil_tab_strip_draw(&ts);
	recording = false;
	bool opaque = nquads > 0;
	for(int k = 0; k < nquads; k++)
		opaque &= quads[k].a == 255;
	KCHECK(opaque, "the tab strip blends (a quad with alpha under 255)");
	{
		/* SPLITINV-MATCH: a tab is the TOP of the box's frame (the pictures'
		 * _draw_tabs: the nine-sliced frame cropped to the tab) -- notched
		 * top corners, light 2 units top and left, shadow 2 units right, no
		 * bottom edge.
		 * open: rows 54..93 -- its sides and fill run 3 units into the box
		 * (rows 88..93 = the box's outline and light band): no line under
		 * the tab */
		kit_raster(52, 54);
		int wrong = kit_frame_wrong(33, 20, 0, 255, 0xC6, 0x55, true);
		int f = q_find(0, 58, 60, 54, 34);
		KCHECK(wrong < 0 && f >= 0 && q_rgb(&quads[f], 0xC6, 0xC6, 0xC6)
			   && kit_canvas[20][5] != 0xC6,
			   "open tab: first unit off the frame's top %d (y * 1000 + x), "
			   "panel fill quad %d at 58,60 54x34 (to row 93: no line under "
			   "the tab)", wrong, f);
		/* closed: 8 rows lower (DESIGN-GAPS-2; was 6), the darkened inks
		 * (x 145 / 255: light 0x91, fill 0x71, shadow 0x30), never below the
		 * box top (row 88) */
		kit_raster(120, 62);
		int cwrong = kit_frame_wrong(41, 13, 0, 0x91, 0x71, 0x30, true);
		int cf = q_find(0, 126, 68, 70, 20);
		KCHECK(cwrong < 0 && cf >= 0 && q_rgb(&quads[cf], 0x71, 0x71, 0x71)
			   && q_find(0, 120, 54, 82, 34) < 0,
			   "closed tab: first unit off the darkened frame top %d, dark "
			   "fill quad %d at 126,68 70x20, nothing at its full rectangle",
			   cwrong, cf);
		{
			/* DESIGN-GAPS-2: the words' rows -- the open word 12 rows under
			 * the strip's top (66), a closed word 18 (72; it was 17) */
			int open_y = -1, closed_y = -1;
			for(int k = 0; k < nquads; k++) {
				const struct quad* q = &quads[k];
				if(q->tex != &texture_font)
					continue;
				if(q_rgb(q, 0x40, 0x40, 0x40) && (open_y < 0 || q->y0 < open_y))
					open_y = q->y0;
				if(q_rgb(q, 0xE0, 0xE0, 0xE0) && (closed_y < 0 || q->y0 < closed_y))
					closed_y = q->y0;
			}
			KCHECK(open_y == 66 && closed_y == 72,
				   "tab words: open at row %d (want 66), closed at row %d (want 72)",
				   open_y, closed_y);
		}
		bool below = false, ink = false, pale = false;
		for(int k = 0; k < nquads; k++) {
			const struct quad* q = &quads[k];
			if(q->tex == &texture_font && q_rgb(q, 0x40, 0x40, 0x40)
			   && q->x0 >= 52 && q->x1 <= 118)
				ink = true;
			if(q->tex == &texture_font && q_rgb(q, 0xE0, 0xE0, 0xE0)
			   && q->x0 >= 120)
				pale = true;
			if(q->x0 >= 120 && q->y1 > 88 && q->tex != &texture_font)
				below = true;
		}
		KCHECK(ink && pale && !below,
			   "tab labels: open in ink %d, closed pale %d; a closed tab "
			   "paints below the box top %d", ink, pale, below);
	}
	/* the state contract kept from the card 02 painter: a strip with a
	 * closed tab leaves blending OFF (screens draw on in that state); a
	 * strip with only its open tab leaves the caller's mode alone */
	gfx_blending(MODE_BLEND);
	gutil_tab_strip_draw(&ts);
	int after_closed = last_blend;
	struct gutil_tab_strip one = {.count = 1, .active = 0, .focus = -1,
								  .tabs = tabs, .labels = labels};
	gfx_blending(MODE_BLEND);
	gutil_tab_strip_draw(&one);
	KCHECK(after_closed == (int)MODE_OFF && last_blend == (int)MODE_BLEND,
		   "tab strip exit blend: %d after a closed tab (want %d = off), %d "
		   "after a lone open tab (want %d = untouched)", after_closed,
		   (int)MODE_OFF, last_blend, (int)MODE_BLEND);
	/* not joined: the open tab ends at its own bottom edge */
	struct gutil_tab_strip loose = {.count = 3, .active = 0, .focus = -1,
									.tabs = tabs, .labels = labels};
	kit_record_begin();
	gutil_tab_strip_draw(&loose);
	recording = false;
	KCHECK(q_find(0, 58, 60, 54, 28) >= 0 && q_find(0, 58, 60, 54, 34) < 0,
		   "a tab strip that is not joined paints below its rectangle");
	/* K9 (SPLITINV-MATCH round 3, Astra: hit = drawn). For every pixel around
	 * a kit tab, "painted" == gutil_tab_face_hit(its face): the joined strip's
	 * open tab (its face includes the GUTIL_TAB_JOIN rows inside the box), a
	 * closed tab (its face starts gutil_tab_drop lower), a strip that is not
	 * joined, and the split wheel's raised tab; even and odd widths. */
	{
		static uint8_t painted[96][160];
		static const int widths[4] = {36, 35, 66, 82};
		int bad = 0, first_x = 0, first_y = 0, first_case = 0, cases = 0;
		for(int wi = 0; wi < 4; wi++)
			for(int kind = 0; kind < 5; kind++) {
				/* kind 0 joined open, 1 joined closed, 2 loose open, 3 light
				 * tab open, 4 light tab closed */
				struct gutil_button_bounds two[2] = {{20, 20, widths[wi], 34}, {0, 0, 0, 0}};
				struct gutil_tab_strip strip9 = {.count = 2, .active = kind == 1 ? 1 : 0,
					.focus = -1, .tabs = two, .joined = kind < 2};
				struct gutil_button_bounds face = kind >= 3 ? two[0]
					: gutil_tab_strip_face(&strip9, 0);
				kit_record_begin();
				if(kind >= 3)
					gutil_light_tab(&two[0], kind == 3);
				else
					gutil_tab_strip_draw(&strip9);
				recording = false;
				memset(painted, 0, sizeof(painted));
				for(int k = 0; k < nquads; k++) {
					if(quads[k].u0 || quads[k].v0)
						continue;
					for(int y = quads[k].y0; y < quads[k].y1; y++)
						for(int x = quads[k].x0; x < quads[k].x1; x++)
							if(x >= 0 && y >= 0 && x < 160 && y < 96)
								painted[y][x] = 1;
				}
				cases++;
				KCHECK(kind >= 3 || kind == 2
					   || face.height == (kind == 0 ? 34 + GUTIL_TAB_JOIN : 34 - GUTIL_TAB_DROP),
					   "K9 w%d kind %d: face is %d rows", widths[wi], kind, face.height);
				KCHECK(kind >= 2
					   || (gutil_tab_face_joined(two[0], kind == 0).y == face.y
						   && gutil_tab_face_joined(two[0], kind == 0).height == face.height),
					   "K9 w%d kind %d: gutil_tab_face_joined is not the strip's face", widths[wi], kind);
				for(int y = 0; y < 96; y++)
					for(int x = 0; x < 160; x++)
						if((painted[y][x] != 0) != gutil_tab_face_hit(face, (float)x, (float)y)) {
							if(!bad) {
								first_x = x; first_y = y; first_case = wi * 10 + kind;
							}
							bad++;
						}
			}
		KCHECK(bad == 0 && cases == 20, "K9: %d pixel(s) where painted != hit over %d tab cases (first: case %d at %d,%d)",
			   bad, cases, first_case, first_x, first_y);
		/* the corner and join boundaries, named (36 x 34 joined open tab at 20,20) */
		struct gutil_button_bounds f = gutil_tab_face_joined((struct gutil_button_bounds) {20, 20, 36, 34}, true);
		KCHECK(f.y == 20 && f.height == 40 && GUTIL_TAB_JOIN == 6
			   && !gutil_tab_face_hit(f, 23, 20) && gutil_tab_face_hit(f, 24, 20)
			   && gutil_tab_face_hit(f, 49, 20) && !gutil_tab_face_hit(f, 50, 20)
			   && !gutil_tab_face_hit(f, 21, 22) && gutil_tab_face_hit(f, 22, 22)
			   && gutil_tab_face_hit(f, 51, 23) && !gutil_tab_face_hit(f, 52, 23)
			   && gutil_tab_face_hit(f, 20, 24) && gutil_tab_face_hit(f, 53, 25)
			   && !gutil_tab_face_hit(f, 54, 25) && gutil_tab_face_hit(f, 55, 26)
			   && gutil_tab_face_hit(f, 20, 59) && !gutil_tab_face_hit(f, 20, 60)
			   && !gutil_tab_face_hit(f, 56, 30) && !gutil_tab_face_hit(f, 19, 30),
			   "K9: a named corner / join boundary pixel is wrong");
	}
	/* an explicit drop (creative: open 26, closed 19) */
	struct gutil_tab_strip seven = {.count = 3, .active = 2, .focus = -1,
									.tabs = tabs, KIT_TAB(true, 7)};
	KCHECK(gutil_tab_drop(&seven, 0) == 7 && gutil_tab_drop(&seven, 2) == 0,
		   "explicit drop: %d / %d (want 7 / 0)", gutil_tab_drop(&seven, 0),
		   gutil_tab_drop(&seven, 2));
	/* the small boxed page tabs inside a panel (16 rows): no drop, the card
	 * is the hit rectangle */
	struct gutil_button_bounds small[2] = {{398, 24, 60, 16}, {460, 24, 60, 16}};
	struct gutil_tab_strip pages = {.count = 2, .active = 0, .focus = -1,
									.tabs = small};
	kit_record_begin();
	gutil_tab_strip_draw(&pages);
	recording = false;
	KCHECK(gutil_tab_drop(&pages, 1) == 0 && q_find(0, 398, 24, 60, 16) >= 0
		   && q_find(0, 460, 24, 60, 16) >= 0,
		   "small page tabs: drop %d, cards not at the hit rectangles",
		   gutil_tab_drop(&pages, 1));

	/* K7: the armour outline */
	kit_record_begin();
	for(int piece = 0; piece < 4; piece++)
		gutil_armour_outline(&texture_items, 296 + 34 * piece, 42, 30, piece);
	gutil_armour_outline(&texture_items, 0, 0, 30, 4);
	gutil_armour_outline(&texture_items, 0, 0, 30, -1);
	recording = false;
	bool armour_ok = nquads == 4;
	for(int piece = 0; armour_ok && piece < 4; piece++) {
		const struct quad* q = &quads[piece];
		armour_ok = q->tex == &texture_items
			&& q_is(q, 296 + 34 * piece + 3, 45, 24, 24) && q_rgb(q, 255, 255, 255);
	}
	/* SPLITINV-MATCH: the art's own colour (the pictures' outline 25,32,34
	 * IS Beta's texel); it was tinted 66/255 -> near black */
	KCHECK(armour_ok, "armour outlines: %d quads (want the 4 pieces, items "
		   "sheet, 24 px inside a 30 px slot, untinted)", nquads);

	/* K7b (lead ruling 2026-11-22): a pack with no outline art in its own
	 * items.png draws the BUNDLED pack's outlines -- the loader's 16x64 strip
	 * (menu_armour_outline_set_strip), the four pieces top to bottom, at the
	 * same place, inset and ink; the strip needs no items sheet. With the
	 * strip cleared the pack's own column 15 is back. */
#ifdef MENU_MATERIAL_INK_CONTRAST
	{
		static struct tex_gfx strip_tex;
		menu_armour_outline_set_strip(&strip_tex);
		kit_record_begin();
		for(int piece = 0; piece < 4; piece++)
			gutil_armour_outline(&texture_items, 296 + 34 * piece, 42, 30,
								 piece);
		gutil_armour_outline(NULL, 0, 0, 30, 0);
		recording = false;
		bool strip_ok = nquads == 5;
		for(int piece = 0; strip_ok && piece < 4; piece++) {
			const struct quad* q = &quads[piece];
			strip_ok = q->tex == &strip_tex
				&& q_is(q, 296 + 34 * piece + 3, 45, 24, 24)
				&& q_rgb(q, 255, 255, 255) && q->u0 == 0 && q->v0 == 64 * piece;
		}
		KCHECK(strip_ok, "armour outline fallback: %d quads (want 5 from the "
			   "bundled strip: u 0, v 64 * piece, 24 px in a 30 px slot)",
			   nquads);
		menu_armour_outline_set_strip(NULL);
		kit_record_begin();
		gutil_armour_outline(&texture_items, 296, 42, 30, 2);
		gutil_armour_outline(NULL, 0, 0, 30, 0);
		recording = false;
		KCHECK(nquads == 1 && quads[0].tex == &texture_items
			   && quads[0].u0 == 240 && quads[0].v0 == 32,
			   "armour outline: with no strip the pack's own column 15 is not "
			   "drawn (%d quads)", nquads);
	}
#else
	KCHECK(false, "armour outline fallback: this source has no bundled-strip "
		   "source (menu_armour_outline_set_strip)");
#endif

	/* K8 (wave 2): the lost-controller card's pieces.
	 * (a) the picture's framed box = the kit's light card at the frame, the
	 *     picture centred with 8 free rows above and below;
	 * (b) the "1 2 Reconnect" hint: the Remote's own two buttons (cells 2
	 *     and 3) + the word, one legend cell (never hit), at the pane's hint
	 *     row place, 640 and 802, full and both panes; none for GameCube. */
#ifndef GUTIL_PICTURE_FRAME_W /* RED against the parent */
	KCHECK(false, "K8: the kit has no lost-card pieces (gutil_picture_frame, "
		   "gutil_reconnect_hint_layout, controller_reconnect_words)");
#else
	{
		struct gutil_button_bounds frame = {110, 190, GUTIL_PICTURE_FRAME_W,
											GUTIL_PICTURE_FRAME_H};
		KCHECK(GUTIL_PICTURE_FRAME_W == 54 && GUTIL_PICTURE_FRAME_H == 48,
			   "picture frame is %dx%d, the picture's badge is 54x48",
			   GUTIL_PICTURE_FRAME_W, GUTIL_PICTURE_FRAME_H);
		kit_record_begin();
		gutil_picture_frame(&frame, CONTROLLER_PICTURE_NUNCHUK);
		recording = false;
		{
			/* SPLITINV-MATCH: the light card = Beta's container frame */
			int save = nquads;
			nquads = 18;
			kit_raster(110, 190);
			nquads = save;
		}
		KCHECK(nquads >= 18 && kit_frame_wrong(27, 24, 0, 255, 0xC6, 0x55, false) < 0,
			   "the picture frame is not the light card at 110,190 54x48 "
			   "(%d quads)", nquads);
		static uint8_t sheet_body[4]; /* the suite loads no art: the quads are recorded, never sampled */
		void* sheet_was = texture_controller_pictures.data;
		texture_controller_pictures.data = sheet_body;
		kit_record_begin();
		gutil_picture_frame(&frame, CONTROLLER_PICTURE_NUNCHUK);
		recording = false;
		texture_controller_pictures.data = sheet_was;
		/* DESIGN-GAPS-2: the frame carries the pictures' SILHOUETTE at its
		 * own size (Remote + Nunchuk 30 x 33; render_astra.py silhouette()),
		 * centred: x + (54 - 30) / 2, y + (48 - 33) / 2. It was the scaled
		 * colour picture ("the tallest that fits 46 x 32"). The art is ONE
		 * textured quad of the picture sheet's cell (4,148). */
		struct gutil_button_bounds in
			= gutil_picture_frame_inner(&frame, CONTROLLER_PICTURE_NUNCHUK);
		int sw = 0, sh = 0;
		KCHECK(gutil_controller_silhouette_size(CONTROLLER_PICTURE_NUNCHUK, &sw, &sh)
			   && sw == 25 && sh == 28 /* maintainer call 6: slightly smaller (were 30x33, 44x21, 44x31, 11x31) */
			   && gutil_controller_silhouette_size(CONTROLLER_PICTURE_CLASSIC, &sw, &sh)
			   && sw == 37 && sh == 18
			   && gutil_controller_silhouette_size(CONTROLLER_PICTURE_GAMECUBE, &sw, &sh)
			   && sw == 37 && sh == 26
			   && gutil_controller_silhouette_size(CONTROLLER_PICTURE_REMOTE, &sw, &sh)
			   && sw == 9 && sh == 26
			   && !gutil_controller_silhouette_size(CONTROLLER_PICTURE_NONE, &sw, &sh),
			   "silhouette sizes (last %dx%d)", sw, sh);
		KCHECK(in.width == 25 && in.height == 28 && in.x == 110 + 14 && in.y == 190 + 10,
			   "silhouette in the frame at %d,%d %dx%d (want 124,200 25x28)",
			   in.x, in.y, in.width, in.height);
		/* two 1:1 quads of the sheet's masks: the outline (cell 4,148) in the
		 * picture's body ink 41,43,48, then its relief dots (cell 4,188) in
		 * 167,169,166 -- the neutral (Beta) material */
		KCHECK(nquads == 20 && quads[18].tex == &texture_controller_pictures
			   && quads[19].tex == &texture_controller_pictures
			   && quads[18].x0 == in.x && quads[18].y0 == in.y
			   && quads[18].x1 == in.x + 25 && quads[18].y1 == in.y + 28
			   && quads[19].x0 == in.x && quads[19].y0 == in.y
			   && quads[19].x1 == in.x + 25 && quads[19].y1 == in.y + 28
			   && quads[18].u0 == 4 && quads[18].v0 == 148 && quads[19].u0 == 4 && quads[19].v0 == 188
			   && q_rgb(&quads[18], 41, 43, 48) && q_rgb(&quads[19], 167, 169, 166),
			   "the frame's art is not the two 1:1 silhouette quads (%d quads)", nquads);
		{
			/* DESIGN-GAPS-2 round 2 (Astra, blocking): EVERY family's art is
			 * really drawn in the frame. The first fit rule refused the
			 * 44 px Classic and GameCube silhouettes (wider than the frame
			 * less its 6 px bands) and their card showed an empty box. The
			 * rule is the pictures' badge(): centred at its own size. */
			static const struct { int picture, w, h, u; const char* name; } fam[4] = {
				{CONTROLLER_PICTURE_REMOTE, 9, 26, 160, "Remote"},
				{CONTROLLER_PICTURE_NUNCHUK, 25, 28, 4, "Remote + Nunchuk"},
				{CONTROLLER_PICTURE_CLASSIC, 37, 18, 56, "Classic"},
				{CONTROLLER_PICTURE_GAMECUBE, 37, 26, 108, "GameCube"}};
			for(int k = 0; k < 4; k++) {
				struct gutil_button_bounds at = gutil_picture_frame_inner(&frame, fam[k].picture);
				KCHECK(at.width == fam[k].w && at.height == fam[k].h
					   && at.x == frame.x + (frame.width - fam[k].w) / 2
					   && at.y == frame.y + (frame.height - fam[k].h) / 2
					   /* maintainer call 6: fully inside the 6 px edge bands, every side */
					   && at.x >= frame.x + 6 && at.x + at.width <= frame.x + frame.width - 6
					   && at.y >= frame.y + 6 && at.y + at.height <= frame.y + frame.height - 6,
					   "%s: art place in the frame %d,%d %dx%d (want %dx%d centred, inside the bands)",
					   fam[k].name, at.x, at.y, at.width, at.height, fam[k].w, fam[k].h);
				texture_controller_pictures.data = sheet_body;
				kit_record_begin();
				gutil_picture_frame(&frame, fam[k].picture);
				recording = false;
				texture_controller_pictures.data = sheet_was;
				KCHECK(nquads == 20 && quads[18].tex == &texture_controller_pictures
					   && quads[19].tex == &texture_controller_pictures
					   && quads[18].x0 == at.x && quads[18].y0 == at.y && quads[18].x1 == at.x + fam[k].w
					   && quads[18].y1 == at.y + fam[k].h && quads[19].x0 == at.x && quads[19].y0 == at.y
					   && quads[19].x1 == at.x + fam[k].w && quads[19].y1 == at.y + fam[k].h
					   && quads[18].u0 == fam[k].u && quads[18].v0 == 148 && quads[19].u0 == fam[k].u
					   && quads[19].v0 == 188 && q_rgb(&quads[18], 41, 43, 48) && q_rgb(&quads[19], 167, 169, 166),
					   "%s: the frame did not draw its two silhouette quads (%d quads drawn)", fam[k].name,
					   nquads);
			}
			/* leave the Remote + Nunchuk frame recorded for the checks below */
			texture_controller_pictures.data = sheet_body;
			kit_record_begin();
			gutil_picture_frame(&frame, CONTROLLER_PICTURE_NUNCHUK);
			recording = false;
			texture_controller_pictures.data = sheet_was;
		}
		{
			/* pack ink: a box that cannot carry the dark body (the kit's ink
			 * rule) takes the pack's ink for it and the box's colour for the
			 * dots; the neutral material keeps the pictures' inks */
			uint8_t body[3], relief[3];
			gutil_controller_silhouette_inks(body, relief);
			KCHECK(body[0] == 41 && body[1] == 43 && body[2] == 48 && relief[0] == 167 && relief[1] == 169
				   && relief[2] == 166, "silhouette inks on the neutral box");
			struct menu_material dark;
			menu_material_neutral(&dark);
			dark.panel[0] = dark.panel[1] = dark.panel[2] = 123; /* Isabella II's box */
			dark.ink[0] = dark.ink[1] = dark.ink[2] = 255;
			menu_material_set(&dark);
			gutil_controller_silhouette_inks(body, relief);
			KCHECK(body[0] == 255 && body[1] == 255 && body[2] == 255 && relief[0] == 123 && relief[1] == 123
				   && relief[2] == 123, "silhouette inks on a dark box: body %d,%d,%d relief %d,%d,%d", body[0],
				   body[1], body[2], relief[0], relief[1], relief[2]);
			menu_material_set(NULL);
		}
		for(int k = 18; k < nquads; k++)
			KCHECK(quads[k].x0 >= in.x && quads[k].x1 <= in.x + in.width
				   && quads[k].y0 >= in.y && quads[k].y1 <= in.y + in.height,
				   "picture quad %d leaves its place in the frame", k);

		static const int ws[2] = {640, 802};
		static const struct {
			enum menu_pane pane;
			int h, b;
		} where[3] = {{MENU_PANE_FULL, 480, 0}, {MENU_PANE_TOP, 240, 24},
					  {MENU_PANE_BOTTOM, 240, 12}};
		for(int wi = 0; wi < 2; wi++)
			for(int p = 0; p < 3; p++) {
				struct menu_rect s
					= menu_safe_rect(where[p].pane, 0, 0, ws[wi], where[p].h);
				struct gutil_button_bounds safe = {s.x, s.y, s.w, s.h};
				struct gutil_hint_row row;
				bool split = where[p].pane != MENU_PANE_FULL;
				bool ok = gutil_reconnect_hint_layout(INPUT_CAT_NUNCHUK, safe,
													  split, &row);
				KCHECK(ok && row.count == 1 && row.cells[0].glyph_count == 2
					   && row.cells[0].glyph[0] == GUTIL_GLYPH_REMOTE_1
					   && row.cells[0].glyph[1] == GUTIL_GLYPH_REMOTE_2
					   && row.cells[0].legend
					   && !strcmp(row.cells[0].label, "Reconnect"),
					   "reconnect hint w%d pane %d: %d cell(s), not [1][2] "
					   "Reconnect", ws[wi], p, ok ? row.count : -1);
				if(!ok)
					continue;
				int want_glyph_y = split ? where[p].b + MENU_PANE_HINT_GLYPH_DY
										 : 430;
				KCHECK(row.glyph_y == want_glyph_y,
					   "reconnect hint w%d pane %d glyphs at y %d, want %d",
					   ws[wi], p, row.glyph_y, want_glyph_y);
				int mid = row.cells[0].rect.x + row.cells[0].rect.width / 2;
				KCHECK(mid >= ws[wi] / 2 - 2 && mid <= ws[wi] / 2 + 2,
					   "reconnect hint w%d pane %d centre %d, want %d", ws[wi],
					   p, mid, ws[wi] / 2);
				KCHECK(gutil_hint_row_hit(&row, (float)mid,
										  (float)(row.cells[0].rect.y + 2)) == -1,
					   "the reconnect legend can be hit");
				KCHECK(ok == gutil_reconnect_hint_layout(
						   INPUT_CAT_CLASSIC_CONTROLLER, safe, split, &row),
					   "no reconnect hint for a Classic Controller");
				KCHECK(!gutil_reconnect_hint_layout(INPUT_CAT_GAMECUBE, safe,
													split, &row)
					   && row.count == 0,
					   "a GameCube controller got a 1 + 2 hint");
			}
		/* the locked words */
		KCHECK(!strcmp(controller_reconnect_words(INPUT_CAT_NUNCHUK, false),
					   "Press 1 and 2 together on the Wii Remote.")
			   && !strcmp(controller_reconnect_words(INPUT_CAT_CLASSIC_CONTROLLER,
													 true),
						  "Press 1 and 2 on the Wii Remote.")
			   && !strcmp(controller_reconnect_words(INPUT_CAT_GAMECUBE, true),
						  "Plug the controller back in."),
			   "the lost card's instruction words: \"%s\"",
			   controller_reconnect_words(INPUT_CAT_NUNCHUK, false));
		struct controller_recovery lost = {.phase = CONTROLLER_RECOVERY_LOST,
										   .reason = CONTROLLER_EVENT_DISCONNECTED};
		struct controller_recovery_card rc;
		KCHECK(controller_recovery_card(&lost, INPUT_CAT_NUNCHUK, false, &rc)
			   && !strcmp(rc.detail, "Press 1 and 2 together on the Wii Remote.")
			   && !strcmp(rc.status, "Game paused"),
			   "solo lost card detail \"%s\"", rc.detail);
		KCHECK(controller_recovery_card(&lost, INPUT_CAT_NUNCHUK, true, &rc)
			   && !strcmp(rc.detail, "Press 1 and 2 on the Wii Remote."),
			   "split lost card detail \"%s\"", rc.detail);
	}
#endif

	if(kit_failed) {
		printf("FAIL K: %d kit check(s) failed\n", kit_failed);
		fflush(stdout);
		assert(!"K: the DESIGN-BUILD kit");
	}
	puts("PASS K kit: frame ox 0/81 and pane base 24/12; split words at "
		 "b+182 (640 + 802, both panes); style B paint (black twins at +2,+2 "
		 "under words and glyphs, no grey shadow); material neutral == Beta "
		 "inks, read by card / strip, NULL restores; well + name strip; "
		 "joined tabs (open runs into the box, closed 6 lower and darker, "
		 "no blending, small page tabs do not drop); 4 armour outlines");
}
#endif /* UI01_LEGACY_ONLY */

static bool want(const char* name) {
	const char* only = getenv("UI01_ONLY");
	return !only || !strcmp(only, name);
}

#ifndef UI01_LEGACY_ONLY
/* L2 per-screen stream digests computed by the SAME code on b274e235a (base
 * probe; stream text merge/UI01-r2-stream-base.txt, and the head's stream
 * file is byte-identical to it). Font 0 = assets/font, 1 = packs/isabella-ii.
 * TITLE-Q (2026-11-21) re-pinned the TITLE pair BY DESIGN (logo y 28, rows
 * 176 + 48*i at 320x40, 16 px labels; round 2: splash at (538,134), -20 deg,
 * Beta yellow, 176 px room; round 4: splash anchor x 524); the other four
 * unchanged.
 * DESIGN-BUILD 11-22 kit digest update (lane 3, plan R2.2): the four screens
 * with a hint row (title, death, achievements, legacy confirm) re-pinned BY
 * DESIGN -- their rows are painted in style B (black twins at +2,+2 under
 * words and glyphs, no grey font shadow; the split death / achievements
 * rows also one text row higher); boot credits has no hint row and is
 * unchanged. Before/after pictures: merge/lane3/kit-pairs/ pair-title,
 * pair-death, pair-achievements, pair-confirm (changed pixels: the hint row
 * only). Old -> new as printed on 24d5447ca:
 *   font 0 title 0x4a7ff8e4e44cf7bf -> 0x1fa4c0a1cb57b375
 *          death 0xc2006c66c2875ea3 -> 0xe64274a3c4bc9697
 *          achievements 0x060707cc79552fdf -> 0x99e6bdf31c6771a3
 *          legacy_confirm 0x1f430475fb895777 -> 0xb091fb7868cf1439
 *   font 1 title 0xac4c4bbac0805f18 -> 0x30d69392b9f31b9e
 *          death 0xe3c1d13b50730332 -> 0xed437deb5c3f9b2e
 *          achievements 0x0e61a7a309c48664 -> 0x15e2f344083cda90
 *          legacy_confirm 0x1351383af06d2424 -> 0x36e007ce9ff3e416
 * DESIGN-BUILD 11-22 lane 2 (HANDOFF 3, r20 "achievements"): the full-screen
 * Achievements page is rebuilt to r20-fable-achievements.png (its own box,
 * joined tabs, list + detail well, the locked Move / Tab / Back row), so the
 * "achievements" stream (full screen + the unchanged split ribbon) is
 * re-pinned BY DESIGN; geometry is pinned in test_achievements_screen
 * r20_full. Old -> new:
 *   font 0 achievements 0x99e6bdf31c6771a3 -> 0x3bd000bbddb7ebcd
 *   font 1 achievements 0x15e2f344083cda90 -> 0xc6afbf226b9da664
 * SPLITINV-MATCH (2026-11-23, maintainer: "the edges of the design do not
 * match") re-pinned BY DESIGN: gutil_light_card now paints Beta's container
 * frame as the approved pictures draw it (notched 1-unit outline, 2-unit light
 * band top / left, 2-unit shadow band bottom / right; 18 quads for 4), joined
 * tabs are that frame's top, the inset strip has the slot art's two corner
 * units. Pixel proof against the r20 renderer: merge/SPLITINV-MATCH-RESULT.md.
 * Only the full-screen Achievements page draws a kit box in these streams
 * (its box, joined tabs and wells); the other four are unchanged. Old -> new:
 *   font 0 achievements 0x3bd000bbddb7ebcd -> 0xec110cef3fe4267b
 *   font 1 achievements 0xc6afbf226b9da664 -> 0x7db12b6f27681cba
 * SPLITINV-MATCH round 2 (2026-11-23, lead: "the design is the target")
 * re-pinned BY DESIGN: the locked menu hint row has the approved pictures'
 * spacing (glyph pitch + 2, word 6 px after the glyph, hints 22 px apart,
 * centred as the picture), and an empty armour slot's outline is drawn in the
 * pack art's own colour (it was tinted 66/255).
 * The Achievements page's locked hint row moved; old -> new:
 *   font 0 achievements 0xec110cef3fe4267b -> 0xf475981d7bf9e5a3
 *   font 1 achievements 0x7db12b6f27681cba -> 0xf924fb51c65492d2
 * DESIGN-GAPS-2 (2026-11-23) re-pinned BY DESIGN: a joined strip of WORD
 * tabs draws its closed tabs 8 rows under the open one and their words 18
 * rows under the strip's top, as the pictures' _draw_tabs does
 * (r20-fable-achievements.png: closed tabs from row 32; they were drawn from
 * row 30, words 17 rows down). The Achievements page's three closed tabs
 * moved; the other four streams are unchanged. Old -> new:
 *   font 0 achievements 0xf475981d7bf9e5a3 -> 0x316a5fbfe80ea7f7
 *   font 1 achievements 0xf924fb51c65492d2 -> 0x96f44185338a139e
 * PARITY-TEXT (2026-11-23, integrated in INTEG-1122 batch 3 on top of the
 * SPLITINV-MATCH / DESIGN-GAPS-2 pins above): every stream that draws or
 * centres a label with a space moves (Beta space advance 4,
 * FontRenderer.java:55-59, was 5; the shipped font's ';' / '@' now measured
 * from the right edge, :38-53). Beta parity wins over the pictures for text
 * width (STATE.md 2026-11-23 PARITY-TEXT). title / death / legacy_confirm
 * take PARITY-TEXT's own values (DESIGN-GAPS-2 did not move them); credits is
 * unchanged; achievements carries both changes (the design-gaps tab rows and
 * the Beta text widths), so its value is new. Old -> new:
 *   font 0 title 0x1fa4c0a1cb57b375 -> 0x04828d81d741be8b
 *          death 0xe64274a3c4bc9697 -> 0x9ef0c798485955ed
 *          achievements 0x316a5fbfe80ea7f7 -> 0x5f6388d491ed7cfd
 *          legacy_confirm 0xb091fb7868cf1439 -> 0xf2b90dd24512468f
 *   font 1 title 0x30d69392b9f31b9e -> 0xc542f8129713998d
 *          death 0xed437deb5c3f9b2e -> 0x08a8955c418b9624
 *          achievements 0x96f44185338a139e -> 0x07f26e61d5a55cac
 *          legacy_confirm 0x36e007ce9ff3e416 -> 0x37c06f26e0ead6b0 */
/* UI-HANDSON 4 (maintainer ruling 2026-11-23, idea A): the "achievements"
 * stream is the full screen PLUS the split pane, and the pane is rebuilt to
 * the r20 screen at pane size (the ribbon is gone), so the stream is re-pinned
 * BY DESIGN. The full-screen half draws as before (same code path; its
 * geometry and words stay pinned by test_achievements_screen r20_full, and
 * the pane's by pane_a). Old -> new:
 *   font 0 achievements 0x5f6388d491ed7cfd -> 0x679c334aa15b1e04
 *   font 1 achievements 0x07f26e61d5a55cac -> 0x47c40f42d7d9d56f */
static const uint64_t l2_pinned[2][L2_SCREENS] = {
	{0x04828d81d741be8bULL, 0x9ef0c798485955edULL, 0x59da23ac547348c7ULL,
	 0x679c334aa15b1e04ULL, 0xf2b90dd24512468fULL},
	{0xc542f8129713998dULL, 0x08a8955c418b9624ULL, 0x1d6f572950fd25b6ULL,
	 0x47c40f42d7d9d56fULL, 0x37c06f26e0ead6b0ULL}};
#endif

int main(void) {
#ifndef UI01_LEGACY_ONLY
	if(want("S"))
		check_safe_rects();
	if(want("G"))
		check_confirm_geometry();
	if(want("H"))
		check_hint_policy();
	if(want("H2"))
		check_hint_failsafe();
	if(want("C"))
		check_live_confirm();
	if(want("C2"))
		check_pointer_loss_reacquire();
	if(want("C3"))
		check_press_off_buttons();
	if(want("C4"))
		check_loss_nav_same_frame();
	if(want("M"))
		check_move_legend();
	if(want("K"))
		check_kit();
#endif
	if(want("L")) {
		int fonts = 0;
		uint64_t d = legacy_digest(&fonts);
		printf("LEGACY DIGEST fonts=%d 0x%016llx\n", fonts,
			   (unsigned long long)d);
		fflush(stdout); /* the line survives a mismatch abort (re-pin aid) */
#ifndef UI01_LEGACY_ONLY
		/* Hint-row layout digest (every legacy hint-row shape): pinned for
		 * the two always-shipped fonts. L2 below is the font-pinned full
		 * draw-stream proof and always runs. */
		if(fonts == 2)
			assert(d == UI01_LEGACY_DIGEST_2FONTS
				   && "legacy hint row / legacy confirm / button draw changed");
		else
			puts("NOTE legacy layout digest unpinned on a 3-font machine "
				 "(L2 is font-pinned and always runs)");
		puts("PASS L legacy hint-row layout digest");
#endif
	}
	if(want("L2")) {
		const char* path = getenv("UI01_STREAM_OUT");
		FILE* out = path ? fopen(path, "wb") : NULL;
		assert(!path || out);
		uint64_t d[2][L2_SCREENS];
		legacy_streams(out, d);
		if(out)
			fclose(out);
		print_streams(d);
		fflush(stdout); /* the STREAM lines survive a mismatch abort (re-pin aid) */
#ifndef UI01_LEGACY_ONLY
		for(int f = 0; f < 2; f++)
			for(int k = 0; k < L2_SCREENS; k++)
				if(d[f][k] != l2_pinned[f][k]) {
					fprintf(stderr, "L2 MISMATCH font=%d %s\n", f,
							l2_names[k]);
					assert(!"legacy draw stream differs from b274e235a");
				}
		puts("PASS L2 legacy draw streams (title, death, boot credits, "
			 "achievements, legacy confirm x2 openers; 2 pinned fonts) equal "
			 "to the pinned streams (b274e235a + the kit hint paint)");
#endif
	}
	puts("test_ui_lock_focus_footer: ALL PASS");
	return 0;
}
