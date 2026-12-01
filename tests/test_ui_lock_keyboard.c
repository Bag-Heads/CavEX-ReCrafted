/* UI card 03 -- ONE keyboard in two sizes (DESIGN-LOCK "Keyboard (shared) =
 * Astra full + Fable split"; bD-astra-keyboard*.png, bD-fable-keyboard-
 * split.png). Drives the REAL widget_osk.c / widget_osk_frontend.c:
 *   S  shared geometry: name/address (frontend), sign and chat put the same
 *      key in the same place; full keys inside the safe area, compact keys
 *      with side tabs inside a 640x240 half;
 *   R  every page of every profile: every key reachable by the D-pad;
 *   P  pointer bounds == drawn key, at both pane origins (and 4:3 / 16:9);
 *   C  caret / insertion at capacity;
 *   K  physical keyboard typing;
 *   O  two owners at once: the other pad cannot type in, move or close;
 *   T  key-set routing (-/+): one set per press, stops at the ends;
 *   B  B deletes one character from anywhere.
 * Only the PC text queue and the gfx draw edge are doubled. RED build:
 * -DUI03_RED_LEGACY leaves out the sections that need card 03's new API. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/gui/widget_osk.h"
#include "graphics/gui_util.h"
#include "platform/gfx.h"
#include "platform/input_owner.h"
/* round 2: the shipping sign and chat screens */
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/chat_composer.h"
#include "game/gui/screen.h"
#include "game/gui/sign_editor.h"
#include "item/window_container.h"
#include "network/server_interface.h"
#include "platform/menu_sound.h"
#include "platform/time.h"

/* ---- doubles ------------------------------------------------------------ */
static char queue[128];
static size_t q_head, q_tail;
static bool typing;
bool __wrap_input_text_active(void) { return typing; }
bool __wrap_input_text_mouse_pressed(enum input_button b) {
	(void)b;
	return false;
}
bool __wrap_input_text_poll(char* out) {
	if(q_head == q_tail) return false;
	*out = queue[q_head++];
	return true;
}
static void push(const char* s) {
	assert(strlen(s) < sizeof(queue));
	strcpy(queue, s);
	q_head = 0;
	q_tail = strlen(s);
}

#define MAX_QUADS 4096
static struct gutil_button_bounds quads[MAX_QUADS];
static int quad_ty[MAX_QUADS]; /* texture row: 66 normal, 86 selected (r2) */
static int quad_count;
static void quad(int x, int y, int w, int h) {
	if(quad_count < MAX_QUADS) {
		quad_ty[quad_count] = -1;
		quads[quad_count++] = (struct gutil_button_bounds) {x, y, w, h};
	}
}
void __wrap_gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int w,
						  int h) {
	(void)tx, (void)sx, (void)sy;
	quad(x, y, w, h);
	if(quad_count) quad_ty[quad_count - 1] = ty;
}
void __wrap_gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy,
							  int w, int h, uint8_t r, uint8_t g, uint8_t b,
							  uint8_t a) {
	(void)tx, (void)ty, (void)sx, (void)sy, (void)r, (void)g, (void)b, (void)a;
	quad(x, y, w, h);
}
void __wrap_gutil_text_rgb(int x, int y, const char* s, int size, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	(void)x, (void)y, (void)s, (void)size, (void)shadow, (void)r, (void)g,
		(void)b;
}
void __wrap_gfx_bind_texture(struct tex_gfx* t) { (void)t; }
void __wrap_gfx_texture(bool e) { (void)e; }
void __wrap_gfx_blending(enum gfx_blend m) { (void)m; }
void __wrap_gfx_alpha_test(bool e) { (void)e; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	(void)n, (void)v, (void)c, (void)uv;
}

/* ---- owner frames ------------------------------------------------------- */
static struct input_player_frame p1, p2;
static void frame_reset(struct input_player_frame* f) {
	*f = (struct input_player_frame) {.connected = true,
									  .category = INPUT_CAT_NUNCHUK};
}
static void frame_press(struct input_player_frame* f, int b) {
	memset(f->down, 0, sizeof(f->down));
	memset(f->pressed, 0, sizeof(f->pressed));
	if(b >= 0) f->down[b] = f->pressed[b] = true;
}
static const int dirs[4] = {IB_GUI_LEFT, IB_GUI_RIGHT, IB_GUI_UP, IB_GUI_DOWN};

static bool same(const struct gutil_button_bounds* a,
				 const struct gutil_button_bounds* b) {
	return a->x == b->x && a->y == b->y && a->width == b->width
		&& a->height == b->height;
}
static bool inside(const struct gutil_button_bounds* r, int x0, int y0, int x1,
				   int y1) {
	return r->x >= x0 && r->y >= y0 && r->x + r->width <= x1
		&& r->y + r->height <= y1;
}
/* Some quad starts at the key's top-left with its height, and some quad ends
 * at its right edge on the same band: the drawn key IS the hit rectangle. */
static bool drawn(const struct gutil_button_bounds* b) {
	bool left = false, right = false;
	for(int k = 0; k < quad_count; k++) {
		const struct gutil_button_bounds* q = &quads[k];
		if(q->y != b->y || q->height != b->height) continue;
		if(q->x < b->x || q->x + q->width > b->x + b->width) continue;
		left |= q->x == b->x;
		right |= q->x + q->width == b->x + b->width;
	}
	return left && right;
}

/* ---- frontend helpers --------------------------------------------------- */
static enum osk_event fe_step(struct osk_frontend* o, int w, int h,
							  struct input_player_frame* f, int b, bool ptr,
							  float x, float y, bool keyboard) {
	frame_press(f, b);
	return osk_frontend_update_owned(o, w, h, f, keyboard, ptr, x, y, true,
									 true);
}
static void fe_open(struct osk_frontend* o, char* buf, size_t cap, int max,
					int layout, bool address) {
	frame_reset(&p1);
	typing = false;
	q_head = q_tail = 0;
	osk_frontend_reset(o, buf, cap, max, layout, address);
	(void)fe_step(o, 640, 480, &p1, -1, false, 0, 0, false);
}

/* ---- S: one geometry ---------------------------------------------------- */
static void s_shared_geometry(void) {
	struct osk_frontend fe;
	char b[32] = "ab";
	fe_open(&fe, b, sizeof(b), 0, 0, false);
	/* DESIGN-BUILD 11-22: the chat composer (and the Create world name) moved
	 * to the r20 keyboard -- section Z pins it. The name/address editors of
	 * the default frontend profile and the sign editor keep card 03's column
	 * keyboard until their wave-2 cards, and still agree with each other. */
	struct gutil_button_bounds f, c, sg, sc;
	for(int col = 0; col < 10; col++)
		for(int row = 0; row < 3; row++) {
			assert(osk_frontend_key_bounds(&fe, 640, 480,
				OSK_FRONT_CHAR_FIRST + row * 10 + col, &f));
			/* screen_sign.c's full keyboard box (44,232,552). */
			assert(osk_sign_key_bounds(44, 232, 552, false, row + 1, col, &sg));
			assert(sg.x == f.x && sg.width == f.width && sg.height == f.height);
			/* rows 4 apart, keys 28 high */
			assert(f.height == 28 && f.y == 188 + row * 32
				&& sg.y == 264 + row * 32);
		}
	/* The column backbone: 56 + 4c + floor(492c/10). */
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_CHAR_FIRST, &f)
		&& f.x == 56 && f.width == 49);
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_CHAR_FIRST + 9, &f)
		&& f.x + f.width == 584);
	/* Key-set tabs: two columns each, Letters/Numbers/Symbols in one place. */
	for(int t = 0; t < 3; t++) {
		assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_LETTERS + t, &f));
		assert(osk_sign_key_bounds(44, 232, 552, false, 0, t, &sg));
		assert(sg.x == f.x && sg.width == f.width && f.height == 28
			&& f.y == 156);
		struct gutil_button_bounds l0, l1;
		assert(osk_frontend_key_bounds(&fe, 640, 480,
			OSK_FRONT_CHAR_FIRST + 2 * t, &l0));
		assert(osk_frontend_key_bounds(&fe, 640, 480,
			OSK_FRONT_CHAR_FIRST + 2 * t + 1, &l1));
		assert(f.x == l0.x && f.x + f.width == l1.x + l1.width);
	}
	/* Backspace ends on the last column; Space starts on a column. */
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_BACK, &f));
	assert(osk_sign_key_bounds(44, 232, 552, false, 4, 1, &sg));
	assert(f.x + f.width == 584 && sg.x + sg.width == 584 && f.y == 284
		&& sg.y == 360);
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_CASE, &f)
		&& f.x == 56);
	(void)c;
	/* No arrow pager keys (locked picture: -/+ change the key set). */
	assert(!osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_PREV, &f));
	assert(!osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_NEXT, &f));
	/* Done left, Back right, under the keyboard, on the column backbone. */
	struct gutil_button_bounds done, back;
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_DONE, &done));
	assert(osk_frontend_key_bounds(&fe, 640, 480, OSK_FRONT_CANCEL, &back));
	assert(done.x == 56 && back.x + back.width == 584 && done.y == back.y
		&& done.x < back.x && done.y >= 312 && done.y + done.height <= 427);
	/* Full keys inside the safe area (x32-607, y24-455) above the hint strip
	 * (427..455), on 4:3 and 16:9 canvases. */
	for(int w = 0; w < 2; w++) {
		int width = w ? 802 : 640, ox = (width - 640) / 2;
		for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++)
			if(osk_frontend_key_bounds(&fe, width, 480, t, &f))
				assert(inside(&f, ox + 32, 24, ox + 608, 427));
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 10; col++)
				if(osk_chat_key_bounds(ox, row, col, &c))
					assert(inside(&c, ox + 32, 24, ox + 608, 427));
	}
	/* COMPACT: three character rows + the utility row with the key sets in a
	 * SIDE column, one tab beside each row; inside screen_sign's compact box
	 * (266,47,330) and the compact chat box (44,63,552) of a 640x240 half. */
	const int boxes[2][3] = {{266, 47, 330}, {44, 63, 552}};
	for(int k = 0; k < 2; k++) {
		int x = boxes[k][0], y = boxes[k][1], w = boxes[k][2];
		struct gutil_button_bounds grid9, tab;
		for(int t = 0; t < 4; t++) {
			assert(osk_sign_key_bounds(x, y, w, true, 0, t, &tab));
			int band_row = t < 3 ? t + 1 : 4, band_col = t < 3 ? 9 : 1;
			assert(osk_sign_key_bounds(x, y, w, true, band_row, band_col, &grid9));
			assert(tab.y == grid9.y && tab.height == grid9.height
				&& "a side tab sits beside its row");
			assert(tab.x > grid9.x + grid9.width && tab.x + tab.width == x + w
				&& "side tabs right of the grid, at the frame's edge");
		}
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 10; col++)
				if(osk_sign_key_bounds(x, y, w, true, row, col, &sc))
					assert(inside(&sc, x, y, x + w, y + 120) && y + 120 <= 216
						&& sc.y >= 24);
		assert(osk_sign_key_bounds(x, y, w, true, 1, 0, &sc) && sc.y == y
			&& sc.x == x && "compact characters start at the frame top-left");
	}
#ifndef UI03_RED_LEGACY
	assert(osk_kb_height(OSK_KB_FULL) == 156 && osk_kb_height(OSK_KB_COMPACT) == 116);
	struct osk_kb_frame kf = {44, 232, 552, OSK_KB_FULL};
	assert(osk_kb_span_bounds(&kf, 1, 3, 3, &f));
	assert(osk_sign_key_bounds(44, 232, 552, false, 2, 3, &sg) && same(&f, &sg));
	assert(!osk_kb_action_bounds(&(struct osk_kb_frame) {0, 0, 552, OSK_KB_COMPACT},
								 0, &f) && "compact has no Done/Cancel row");
#endif
	puts("PASS S shared geometry: frontend/sign/chat keys on ONE 10-column "
		 "backbone (56..584, 28-px rows), tabs 2 columns, Done|Back, no pager "
		 "arrows, safe area 640/802; compact side tabs beside each row");
}

/* ---- R: reachability ---------------------------------------------------- */
static void r_frontend(void) {
	for(int layout = 0; layout < 3; layout++)
		for(int address = 0; address < 2; address++) {
			struct osk_frontend o;
			char b[32] = "abcd";
			fe_open(&o, b, sizeof(b), 0, layout, address != 0);
			o.caret = 2; /* both caret keys enabled */
			bool seen[OSK_FRONT_TARGET_COUNT] = {false};
			int todo[OSK_FRONT_TARGET_COUNT], n = 0;
			todo[n++] = o.target;
			seen[o.target] = true;
			while(n) {
				int t = todo[--n];
				for(int d = 0; d < 4; d++) {
					o.target = t;
					(void)fe_step(&o, 802, 480, &p1, -1, false, 0, 0, false);
					(void)fe_step(&o, 802, 480, &p1, dirs[d], false, 0, 0, false);
					assert(o.layout == layout && !strcmp(b, "abcd"));
					if(!seen[o.target]) {
						seen[o.target] = true;
						todo[n++] = o.target;
					}
				}
			}
			struct gutil_button_bounds r;
			for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++)
				if(osk_frontend_enabled(&o, t, true)
				   && osk_frontend_key_bounds(&o, 802, 480, t, &r))
					assert(seen[t] && "a frontend key is not reachable by D-pad");
		}
	puts("PASS R frontend: every key of Letters/Numbers/Symbols (name and "
		 "address) reachable by the D-pad at 802x480");
}

static void sign_frame(struct osk_state* o, int x, int y, int w, bool compact,
					   struct input_player_frame* f, int b, bool ptr, float px,
					   float py, bool keyboard) {
	frame_press(f, b);
	(void)osk_sign_update_owned(o, x, y, w, compact, ptr, px, py, true, NULL, f,
								keyboard);
}
static void r_sign(void) {
	for(int compact = 0; compact < 2; compact++)
		for(int page = 0; page < 4; page++) {
			struct osk_state o;
			char b[16] = "";
			osk_sign_reset(&o, b, sizeof(b), 15);
			o.page = page;
			frame_reset(&p1);
			bool seen[5][10] = {{false}};
			int todo[50][2], n = 0;
			todo[n][0] = o.row, todo[n++][1] = o.col;
			seen[o.row][o.col] = true;
			int w = compact ? 552 : 552;
			while(n) {
				n--;
				int row = todo[n][0], col = todo[n][1];
				for(int d = 0; d < 4; d++) {
					o.row = row, o.col = col;
					sign_frame(&o, 44, 0, w, compact, &p1, dirs[d], false, 0, 0,
							   false);
					assert(o.page == page && !b[0]);
					if(!seen[o.row][o.col]) {
						seen[o.row][o.col] = true;
						todo[n][0] = o.row, todo[n++][1] = o.col;
					}
				}
			}
			for(int row = 0; row < 5; row++)
				for(int col = 0; col < 10; col++) {
					struct gutil_button_bounds r;
					bool key = row == 0 || row == 4
						? osk_sign_key_bounds(0, 0, w, compact, row, col, &r)
						: osk_sign_page_char(page, row, col) != 0;
					if(key) assert(seen[row][col] && "a sign key is not reachable");
				}
		}
	puts("PASS R sign/compact chat: every key of the 4 key sets reachable, full "
		 "(wrapping walk) and compact (side column)");
}
static void r_chat(void) {
	for(int page = 0; page < 4; page++) {
		struct osk_state o;
		struct osk_chat_view v = {0};
		char b[101] = "";
		osk_reset(&o, b, sizeof(b), 100);
		o.page = page, o.row = 1, o.col = 0;
		frame_reset(&p1);
		bool seen[5][10] = {{false}};
		int todo[50][2], n = 0;
		todo[n][0] = 1, todo[n++][1] = 0;
		seen[1][0] = true;
		while(n) {
			n--;
			int row = todo[n][0], col = todo[n][1];
			for(int d = 0; d < 4; d++) {
				struct osk_chat_result res;
				o.row = row, o.col = col;
				frame_press(&p1, -1);
				osk_chat_update_owned(&o, &v, .016F, false, 0, 0, true, &p1,
									  false, &res);
				frame_press(&p1, dirs[d]);
				osk_chat_update_owned(&o, &v, .016F, false, 0, 0, true, &p1,
									  false, &res);
				if(!seen[o.row][o.col]) {
					seen[o.row][o.col] = true;
					todo[n][0] = o.row, todo[n++][1] = o.col;
				}
			}
		}
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 10; col++)
				if(osk_chat_selectable(page, row, col))
					assert(seen[row][col] && "a chat key is not reachable");
	}
	puts("PASS R chat: every selectable key of every page reachable");
}

/* ---- P: pointer == drawn, both pane origins ----------------------------- */
static void p_pointer(void) {
	/* sign / compact chat: upper (y 0) and lower (y 240) split pane, and the
	 * full-screen box. */
	const int cfg[3][4] = {{44, 47, 552, 1}, {44, 240 + 47, 552, 1},
						   {44, 232, 552, 0}};
	for(int k = 0; k < 3; k++) {
		int x = cfg[k][0], y = cfg[k][1], w = cfg[k][2];
		bool compact = cfg[k][3] != 0;
		for(int page = 0; page < 4; page++) {
			struct osk_state o;
			char b[16] = "";
			osk_sign_reset(&o, b, sizeof(b), 15);
			o.page = page;
			frame_reset(&p1);
			quad_count = 0;
			osk_sign_render(&o, x, y, w, compact);
			for(int row = 0; row < 5; row++)
				for(int col = 0; col < 10; col++) {
					struct gutil_button_bounds r;
					if(!osk_sign_key_bounds(x, y, w, compact, row, col, &r)) continue;
					if(row >= 1 && row <= 3 && !osk_sign_page_char(page, row, col))
						continue;
					assert(drawn(&r) && "sign key drawn != hit rectangle");
					o.row = o.col = 0;
					sign_frame(&o, x, y, w, compact, &p1, -1, true,
							   r.x + r.width - .5F, r.y + r.height - .5F, false);
					assert(o.row == row && o.col == col);
				}
		}
	}
	/* frontend at 4:3 and 16:9 */
	for(int wi = 0; wi < 2; wi++) {
		int width = wi ? 802 : 640;
		for(int layout = 0; layout < 3; layout++) {
			struct osk_frontend o;
			char b[32] = "abcd";
			fe_open(&o, b, sizeof(b), 0, layout, false);
			o.caret = 2;
			quad_count = 0;
			osk_frontend_render(&o, width, 480, true);
			for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++) {
				struct gutil_button_bounds r;
				if(!osk_frontend_key_bounds(&o, width, 480, t, &r)) continue;
				assert(drawn(&r) && "frontend key drawn != hit rectangle");
				if(!osk_frontend_enabled(&o, t, true)) continue;
				float px = r.x + r.width / 2.0F, py = r.y + r.height / 2.0F;
				/* off, then onto the key: purposeful motion owns focus */
				(void)fe_step(&o, width, 480, &p1, -1, true, px + 40, py + 40, false);
				(void)fe_step(&o, width, 480, &p1, -1, true, px, py, false);
				assert(o.target == t && "pointer does not select the drawn key");
			}
			assert(!strcmp(b, "abcd"));
		}
	}
	puts("PASS P pointer: every drawn key is its own hit rectangle (sign/compact "
		 "chat at both pane origins + full; frontend 640 and 802)");
}

/* ---- C: capacity -------------------------------------------------------- */
static void c_capacity(void) {
	struct osk_frontend o;
	char b[6] = "abcde"; /* cap 6: full */
	fe_open(&o, b, sizeof(b), 0, 0, false);
	o.caret = 2;
	o.target = OSK_FRONT_CHAR_FIRST;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(b, "abcde") && o.caret == 2 && "a key at capacity changed text");
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_SPACE;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(b, "abcde") && o.caret == 2);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	assert(!strcmp(b, "acde") && o.caret == 1 && "B deletes before the caret");
	/* Beta max (name 32 style) below the buffer. */
	char m[16] = "abc";
	fe_open(&o, m, sizeof(m), 3, 0, false);
	o.target = OSK_FRONT_CHAR_FIRST;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(m, "abc") && o.caret == 3);
	/* sign: 15 characters per line */
	struct osk_state s;
	char line[16] = "123456789012345";
	osk_sign_reset(&s, line, sizeof(line), 15);
	frame_reset(&p1);
	sign_frame(&s, 44, 232, 552, false, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(line, "123456789012345") && "sign accepted a 16th char");
	/* chat: rejected, buffer unchanged */
	struct osk_state c;
	struct osk_chat_view v = {0};
	char msg[8] = "abcdef";
	osk_reset(&c, msg, sizeof(msg), 6);
	c.row = 1, c.col = 0;
	struct osk_chat_result res;
	frame_press(&p1, -1);
	osk_chat_update_owned(&c, &v, .016F, false, 0, 0, true, &p1, false, &res);
	frame_press(&p1, IB_GUI_CLICK);
	osk_chat_update_owned(&c, &v, .016F, false, 0, 0, true, &p1, false, &res);
	assert(res.rejected && !strcmp(msg, "abcdef"));
	puts("PASS C capacity: frontend (mid-string caret kept), sign 15/line, chat "
		 "rejected; nothing changes at the cap");
}

/* ---- K: physical keyboard ------------------------------------------------ */
static void k_keyboard(void) {
	struct osk_frontend o;
	char b[16] = "ad";
	fe_open(&o, b, sizeof(b), 0, 0, false);
	o.caret = 1;
	push("bc");
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, true);
	assert(!strcmp(b, "abcd") && o.caret == 3);
	struct osk_state s;
	char line[16] = "";
	osk_sign_reset(&s, line, sizeof(line), 15);
	push("Hi!");
	sign_frame(&s, 44, 0, 552, true, &p1, -1, false, 0, 0, true);
	assert(!strcmp(line, "Hi!"));
	struct osk_state c;
	struct osk_chat_view v = {0};
	char msg[16] = "";
	osk_reset(&c, msg, sizeof(msg), 15);
	struct osk_chat_result res;
	push("yo");
	frame_press(&p1, -1);
	osk_chat_update_owned(&c, &v, .016F, false, 0, 0, true, &p1, true, &res);
	assert(!strcmp(msg, "yo") && res.text_queued);
	puts("PASS K physical keyboard types into frontend (at the caret), sign and chat");
}

/* ---- O: two owners ------------------------------------------------------- */
static void o_owners(void) {
	struct osk_state a, b;
	char la[16] = "", lb[16] = "";
	osk_sign_reset(&a, la, sizeof(la), 15);
	osk_sign_reset(&b, lb, sizeof(lb), 15);
	frame_reset(&p1);
	frame_reset(&p2);
	/* P1 full-screen-sized pane at the top, P2 at the bottom. */
	frame_press(&p1, -1);
	frame_press(&p2, IB_GUI_RIGHT);
	(void)osk_sign_update_owned(&a, 44, 47, 552, true, false, 0, 0, true, NULL,
								&p1, false);
	(void)osk_sign_update_owned(&b, 44, 287, 552, true, false, 0, 0, true, NULL,
								&p2, false);
	assert(a.row == 1 && a.col == 0 && b.row == 1 && b.col == 1
		&& "P2's D-pad moved P1's keys");
	frame_press(&p1, -1);
	frame_press(&p2, IB_GUI_CLICK);
	(void)osk_sign_update_owned(&a, 44, 47, 552, true, false, 0, 0, true, NULL,
								&p1, false);
	(void)osk_sign_update_owned(&b, 44, 287, 552, true, false, 0, 0, true, NULL,
								&p2, false);
	assert(!la[0] && !strcmp(lb, "W") && "P2's A typed into P1's sign");
	/* The physical keyboard belongs to one editor only (keyboard=true). */
	push("x");
	frame_press(&p2, -1);
	(void)osk_sign_update_owned(&b, 44, 287, 552, true, false, 0, 0, true, NULL,
								&p2, false);
	(void)osk_sign_update_owned(&a, 44, 47, 552, true, false, 0, 0, true, NULL,
								&p1, true);
	assert(!strcmp(la, "x") && !strcmp(lb, "W"));
	/* P2's B deletes in P2's editor only. */
	frame_press(&p2, IB_GUI_CLICK_ALT);
	frame_press(&p1, -1);
	(void)osk_sign_update_owned(&a, 44, 47, 552, true, false, 0, 0, true, NULL,
								&p1, false);
	(void)osk_sign_update_owned(&b, 44, 287, 552, true, false, 0, 0, true, NULL,
								&p2, false);
	assert(!strcmp(la, "x") && !lb[0]);
	/* A pointer resting on P1's pane keys does not drive P2's editor: the
	 * lower pane's keys do not cover upper-pane points. */
	struct gutil_button_bounds r;
	assert(osk_sign_key_bounds(44, 47, 552, true, 1, 5, &r));
	int was_r = b.row, was_c = b.col;
	frame_press(&p2, -1);
	(void)osk_sign_update_owned(&b, 44, 287, 552, true, true, r.x + 1, r.y + 1,
								true, NULL, &p2, false);
	assert(b.row == was_r && b.col == was_c);
	/* Frontend + chat: a disconnected/other frame never closes or types. */
	struct osk_frontend fe;
	char nb[16] = "name";
	fe_open(&fe, nb, sizeof(nb), 0, 0, false);
	frame_reset(&p2);
	frame_press(&p1, -1);
	assert(osk_frontend_update_owned(&fe, 640, 480, &p1, false, false, 0, 0,
									 true, true) == OSK_EV_NONE);
	frame_press(&p2, IB_INVENTORY);
	/* p2 is not this editor's owner: the screen passes p1; p2's Back is not
	 * in p1's frame, so the draft stays open and unchanged. */
	assert(osk_frontend_update_owned(&fe, 640, 480, &p1, false, false, 0, 0,
									 true, true) == OSK_EV_NONE);
	frame_press(&p1, IB_INVENTORY);
	assert(osk_frontend_update_owned(&fe, 640, 480, &p1, false, false, 0, 0,
									 true, true) == OSK_EV_CANCEL);
	assert(!strcmp(nb, "name"));
	puts("PASS O two owners: each pad moves/types/deletes only in its own "
		 "editor, the physical keyboard feeds one editor, only the owner closes");
}

/* ---- T: key-set routing --------------------------------------------------- */
static void t_keysets(void) {
	/* frontend: -/+ one layout per press, stop at the ends */
	struct osk_frontend o;
	char b[16] = "";
	fe_open(&o, b, sizeof(b), 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_PAGE, false, 0, 0, false);
	assert(o.layout == 1);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_PAGE, false, 0, 0, false);
	assert(o.layout == 1 && "held + is one press");
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_PAGE, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_PAGE, false, 0, 0, false);
	assert(o.layout == 2);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_PREVIOUS, false, 0, 0, false);
	assert(o.layout == 1);
#ifndef UI03_RED_LEGACY
	struct osk_state s;
	char line[16] = "";
	osk_sign_reset(&s, line, sizeof(line), 15); /* ABC, focus on 'Q' */
	assert(osk_sign_keyset_of_page(s.page) == 0);
	/* focus on the characters: the press stays the caller's (line group) */
	assert(!osk_sign_route_keyset(&s, 1) && s.page == OSK_PAGE_UPPER);
	s.row = 0, s.col = 0;
	assert(osk_sign_route_keyset(&s, 1) && s.page == OSK_PAGE_LOWER && s.col == 1);
	assert(osk_sign_route_keyset(&s, 1) && s.page == OSK_PAGE_NUM && s.col == 2);
	assert(osk_sign_route_keyset(&s, 1) && s.page == OSK_PAGE_SYMBOLS && s.col == 3);
	assert(osk_sign_route_keyset(&s, 1) && s.page == OSK_PAGE_SYMBOLS && s.col == 3
		&& "stops at the last set");
	assert(osk_sign_route_keyset(&s, -1) && s.page == OSK_PAGE_NUM);
	/* keyset_step from the grid clamps focus onto a key of the new set */
	s.row = 3, s.col = 9, s.page = OSK_PAGE_LOWER;
	assert(osk_sign_keyset_step(&s, 1) && s.page == OSK_PAGE_NUM);
	assert(osk_sign_page_char(s.page, s.row, s.col) != 0 || s.row == 4);
	assert(!line[0]);
#endif
	puts("PASS T key sets: -/+ one set per press, stop at the ends; sign "
		 "routing changes sets only from the key-set tabs");
}

/* ---- B: delete from anywhere ------------------------------------------------ */
static void b_delete(void) {
	struct osk_state s;
	char line[16] = "ab";
	osk_sign_reset(&s, line, sizeof(line), 15);
	s.row = 0, s.col = 2;
	frame_reset(&p1);
	sign_frame(&s, 44, 47, 552, true, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	assert(!strcmp(line, "a") && s.page == OSK_PAGE_UPPER && "B on a tab deletes");
	struct osk_frontend o;
	char b[16] = "xyz";
	fe_open(&o, b, sizeof(b), 0, 0, false);
	o.target = OSK_FRONT_LETTERS;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	assert(!strcmp(b, "xy") && o.layout == 0);
	puts("PASS B deletes one character from any key");
}

/* ======================================================================== */
/* Round 2 (Sol R-UI03a). The screen-level cases drive the SHIPPING sign and
 * chat screens (sign_editor_update, screen_chat.update) over the doubles
 * below; the merged-mask chat path is the production one with no paired pad.
 *   X  the pointer rule: frontend, sign screen, chat screen, compact widget;
 *   I  inline action cells in the in-world utility row (card 16 geometry);
 *   H  one highlight: the active key set is not painted as focus;
 *   W  the locked hint row words (Move / Type / Tab / Back, no Delete). */
static bool drv; /* the chat doubles below answer only while driving */
static bool drv_down[IB_COUNT], drv_edge[IB_COUNT];
static bool drv_ptr;
static float drv_x, drv_y;
bool __wrap_input_held(enum input_button b) { return drv && drv_down[b]; }
bool __wrap_input_pressed(enum input_button b) { return drv && drv_edge[b]; }
bool __wrap_input_pointer(float* x, float* y, float* angle) {
	*x = drv_x, *y = drv_y, *angle = 0;
	return drv && drv_ptr;
}
void __wrap_input_pointer_enable(bool e) { (void)e; }
static int drv_w = 640; /* Z: the 802-wide 16:9 raster too */
int __wrap_gfx_width(void) { return drv_w; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) {
	(void)e, (void)now;
}
static struct input_player_frame prompt_owner;
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	(void)player;
	*f = prompt_owner;
}
#define MAX_HINT_LABELS 16
static const char* hint_labels[MAX_HINT_LABELS];
static int hint_label_count;
void __real_gutil_hint_row_draw(const struct gutil_hint_row* row);
void __wrap_gutil_hint_row_draw(const struct gutil_hint_row* row) {
	for(int k = 0; k < row->count && hint_label_count < MAX_HINT_LABELS; k++)
		hint_labels[hint_label_count++] = row->cells[k].label;
	__real_gutil_hint_row_draw(row);
}
static void chat_step(int b, bool ptr, float x, float y) {
	memset(drv_down, 0, sizeof(drv_down));
	memset(drv_edge, 0, sizeof(drv_edge));
	if(b >= 0) drv_down[b] = drv_edge[b] = true;
	drv_ptr = ptr, drv_x = x, drv_y = y;
	screen_chat.update(&screen_chat, .016F);
}
static float cx(const struct gutil_button_bounds* r) { return r->x + r->width / 2.0F; }
static float cy(const struct gutil_button_bounds* r) { return r->y + r->height / 2.0F; }

/* ---- X1: frontend ---------------------------------------------------------- */
static void x_frontend(void) {
	struct osk_frontend o;
	char b[16] = "";
	fe_open(&o, b, sizeof(b), 0, 0, false);
	struct gutil_button_bounds q, w, e;
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CHAR_FIRST, &q));
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CHAR_FIRST + 1, &w));
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CHAR_FIRST + 2, &e));
	/* (1) Sol: pointer parked on q, the D-pad moves focus to w, A. */
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&q), cy(&q), false);
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&q), cy(&q), false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_RIGHT, true, cx(&q), cy(&q), false);
	assert(o.target == OSK_FRONT_CHAR_FIRST + 1 && "D-pad moves the highlight");
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&q), cy(&q), false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&q), cy(&q), false);
	assert(strcmp(b, "w") != 0 && "A typed the D-pad key away from the pointer");
	assert(!strcmp(b, "q") && o.target == OSK_FRONT_CHAR_FIRST
		&& "A types the key the pointer rests on");
	/* (2) move onto e and press A in the same frame: nothing; rested: e. */
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&q), cy(&q), false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&e), cy(&e), false);
	assert(!strcmp(b, "q") && "move-onto-key + A in one frame typed");
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&e), cy(&e), false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&e), cy(&e), false);
	assert(!strcmp(b, "qe"));
	/* (3) pointer on screen over no key: A types nothing (not the focus). */
	(void)fe_step(&o, 640, 480, &p1, -1, true, 600, 20, false);
	(void)fe_step(&o, 640, 480, &p1, -1, true, 600, 20, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, 600, 20, false);
	assert(!strcmp(b, "qe") && "A with the pointer on no key typed the focus");
	/* (4) the frame the pointer is lost ignores A; then D-pad + A works. */
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&w), cy(&w), false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(b, "qe") && "the pointer-loss frame typed");
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_CHAR_FIRST + 3; /* r */
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(b, "qer") && "pointer off screen: D-pad focus + A types");
	/* (5) the frame the pointer comes back ignores A, wherever it lands. */
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&q), cy(&q), false);
	assert(!strcmp(b, "qer") && "the pointer-return frame typed");
	/* (6) destructive Back: rested + fresh A only. */
	struct gutil_button_bounds back;
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CANCEL, &back));
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&q), cy(&q), false);
	assert(fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&back), cy(&back),
				   false) == OSK_EV_NONE && "Back fired without resting");
	(void)fe_step(&o, 640, 480, &p1, -1, true, cx(&back), cy(&back), false);
	assert(fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, true, cx(&back), cy(&back),
				   false) == OSK_EV_CANCEL);
	puts("PASS X1 frontend pointer rule: on screen A types only the rested key "
		 "(not the D-pad focus, not move+A, not over blank, not on loss/return); "
		 "off screen D-pad + A");
}

/* ---- X2: the sign SCREEN (sign_editor_update, P1's upper pane) ----------- */
struct sign_sink { unsigned writes; struct server_rpc last; };
static bool sign_sink_send(void* user, struct server_rpc* rpc) {
	struct sign_sink* s = user;
	if(rpc->type == SRPC_SIGN_SET) s->writes++, s->last = *rpc;
	return true;
}
static struct client_session sign_peer;
static struct window_container sign_wc;
static struct sign_sink sign_out;
/* The server accepts each write (the owner's ACK), as test_recipe_ui does. */
static void sign_ack(void) {
	if(sign_out.writes)
		windowc_action_apply_result(&sign_wc,
			sign_out.last.payload.sign_set.action_id, true);
}
static void sign_open(void) {
	memset(&sign_peer, 0, sizeof(sign_peer));
	assert(windowc_create(&sign_wc, WINDOW_TYPE_SIGN, SIGN_OSK_SIZE));
	struct inventory* inv = windowc_get_latest(&sign_wc);
	for(unsigned j = 0; j < SIGN_OSK_SIZE; j++)
		inv->items[j] = (struct item_data) {.id = 1, .count = ' '};
	sign_peer.windows[WINDOWC_SIGN] = &sign_wc;
	sign_peer.local_generation = 100;
	assert(sign_editor_open(&sign_peer, WINDOWC_SIGN));
	sign_out.writes = 0;
}
static void sign_step(int b, bool ptr, float x, float y) {
	struct input_player_frame f = {.connected = true,
								   .category = INPUT_CAT_NUNCHUK,
								   .pointer_valid = ptr,
								   .pointer_x = x,
								   .pointer_y = y};
	if(b >= 0) f.down[b] = f.pressed[b] = true;
	(void)sign_editor_update(&sign_peer, 0, &f, 0, 0, 640, 240, .016F,
							 sign_sink_send, &sign_out);
}
static void x_sign(void) {
	sign_open();
	/* The compact keyboard box of the 640x240 pane (screen_sign sign_layout). */
	/* option B (2026-11-22): 26-px keys at (262,30,330) in the light box */
	const int kx = 262, ky = 30, kw = 330;
	struct gutil_button_bounds q, e;
	assert(osk_sign_key_bounds(kx, ky, kw, true, 1, 0, &q));
	assert(osk_sign_key_bounds(kx, ky, kw, true, 1, 2, &e));
	struct sign_editor* s = &sign_peer.sign;
	sign_step(-1, true, cx(&q), cy(&q));
	sign_step(-1, true, cx(&q), cy(&q));
	sign_step(IB_GUI_RIGHT, true, cx(&q), cy(&q));
	assert(s->osk.row == 1 && s->osk.col == 1 && "D-pad moves the highlight");
	sign_step(-1, true, cx(&q), cy(&q));
	sign_step(IB_GUI_CLICK, true, cx(&q), cy(&q));
	assert(strcmp(s->shadow_line, "W") != 0
		&& "sign: A typed the D-pad key away from the pointer");
	assert(!strcmp(s->shadow_line, "Q") && s->osk.col == 0);
	sign_ack();
	/* move onto E and A in the same frame: nothing */
	sign_step(-1, true, cx(&q), cy(&q));
	sign_step(IB_GUI_CLICK, true, cx(&e), cy(&e));
	assert(!strcmp(s->shadow_line, "Q") && "sign: move-onto-key + A typed");
	sign_step(-1, true, cx(&e), cy(&e));
	sign_step(IB_GUI_CLICK, true, cx(&e), cy(&e));
	assert(!strcmp(s->shadow_line, "QE"));
	sign_ack();
	/* the loss frame ignores A; then the D-pad focus + A types */
	sign_step(IB_GUI_CLICK, false, 0, 0);
	assert(!strcmp(s->shadow_line, "QE") && "sign: the pointer-loss frame typed");
	sign_step(-1, false, 0, 0);
	sign_step(IB_GUI_RIGHT, false, 0, 0);
	sign_step(-1, false, 0, 0);
	sign_step(IB_GUI_CLICK, false, 0, 0);
	assert(!strcmp(s->shadow_line, "QER") && "sign: pointer off, D-pad + A");
	windowc_destroy(&sign_wc);
	puts("PASS X2 sign screen pointer rule: the rested key only; move+A and the "
		 "loss frame type nothing; pointer off screen D-pad + A");
}

/* ---- X3: the chat SCREEN (full, 640x480, online composer) ----------------- */
static void x_chat(void) {
	drv = true;
	gstate.remote_session = true;
	screen_chat.reset(&screen_chat, 640, 480);
	struct chat_composer* c = &gstate.players[0].chat;
	struct gutil_button_bounds q, e;
	assert(osk_chat_key_bounds(c->kb.ox, 1, 0, &q));
	assert(osk_chat_key_bounds(c->kb.ox, 1, 2, &e));
	/* DESIGN-BUILD 11-22: the composer draws (and hits) the keyboard at the
	 * widget's own rows (r20: tabs y150, the box ends at row 355, clear of the
	 * survival block). */
	chat_step(-1, true, cx(&q), cy(&q));
	chat_step(-1, true, cx(&q), cy(&q));
	chat_step(IB_GUI_RIGHT, true, cx(&q), cy(&q));
	assert(c->osk.row == 1 && c->osk.col == 1 && "D-pad moves the highlight");
	chat_step(-1, true, cx(&q), cy(&q));
	chat_step(IB_GUI_CLICK, true, cx(&q), cy(&q));
	assert(strcmp(c->buf, "w") != 0
		&& "chat: A typed the D-pad key away from the pointer");
	assert(!strcmp(c->buf, "q"));
	chat_step(-1, true, cx(&q), cy(&q));
	chat_step(IB_GUI_CLICK, true, cx(&e), cy(&e));
	assert(!strcmp(c->buf, "q") && "chat: move-onto-key + A typed");
	chat_step(-1, true, cx(&e), cy(&e));
	chat_step(IB_GUI_CLICK, true, cx(&e), cy(&e));
	assert(!strcmp(c->buf, "qe"));
	/* over blank: nothing; loss frame: nothing; off screen: D-pad + A */
	chat_step(-1, true, 4, 4);
	chat_step(-1, true, 4, 4);
	chat_step(IB_GUI_CLICK, true, 4, 4);
	assert(!strcmp(c->buf, "qe") && "chat: A over blank typed the focus");
	chat_step(IB_GUI_CLICK, false, 0, 0);
	assert(!strcmp(c->buf, "qe") && "chat: the pointer-loss frame typed");
	chat_step(-1, false, 0, 0);
	chat_step(IB_GUI_RIGHT, false, 0, 0);
	chat_step(-1, false, 0, 0);
	chat_step(IB_GUI_CLICK, false, 0, 0);
	assert(!strcmp(c->buf, "qer") && "chat: pointer off, D-pad + A");
	drv = false;
	gstate.remote_session = false;
	puts("PASS X3 chat screen pointer rule: the rested key only; move+A, blank "
		 "and the loss frame type nothing; pointer off screen D-pad + A");
}

#ifndef UI03R2_RED
/* ---- X4: the compact (split) keyboard widget, ruled path ------------------ */
static void x_compact_widget(void) {
	struct osk_state o;
	char line[16] = "";
	osk_sign_reset(&o, line, sizeof(line), 15);
	frame_reset(&p1);
	struct gutil_button_bounds q;
	assert(osk_sign_key_bounds(44, 287, 552, true, 1, 0, &q));
	struct input_player_frame* f = &p1;
	/* pointer on Q, not owner (D-pad moved focus to W) */
	frame_press(f, -1);
	(void)osk_sign_update_ruled(&o, 44, 287, 552, true, true, false, cx(&q),
								cy(&q), true, NULL, f, false);
	o.col = 1;
	frame_press(f, IB_GUI_CLICK);
	(void)osk_sign_update_ruled(&o, 44, 287, 552, true, true, false, cx(&q),
								cy(&q), true, NULL, f, false);
	assert(!strcmp(line, "Q") && o.col == 0);
	/* chat widget, ruled: the same */
	struct osk_state c;
	struct osk_chat_view v = {0};
	char msg[16] = "";
	osk_reset(&c, msg, sizeof(msg), 15);
	c.row = 1, c.col = 1;
	struct osk_chat_result res;
	assert(osk_chat_key_bounds(0, 1, 0, &q));
	frame_press(f, -1);
	osk_chat_update_ruled(&c, &v, .016F, true, false, cx(&q), cy(&q), true, f,
						  false, &res);
	frame_press(f, IB_GUI_CLICK);
	osk_chat_update_ruled(&c, &v, .016F, true, false, cx(&q), cy(&q), true, f,
						  false, &res);
	assert(!strcmp(msg, "q") && c.col == 0);
	puts("PASS X4 ruled widgets (compact sign/chat, full chat): A types the "
		 "rested key, not the D-pad focus");
}

/* ---- I: inline action cells (card 16's in-world utility row) ------------- */
static void i_inline(void) {
	static const struct osk_kb_frame frames[] = {
		{56, 204, OSK_KB_FULL_GRID_W, OSK_KB_FULL},	  /* chat full */
		{44, 232, 552, OSK_KB_FULL},				  /* sign full */
		{44, 47, 552, OSK_KB_COMPACT},				  /* split, upper */
		{44, 240 + 47, 552, OSK_KB_COMPACT},		  /* split, lower */
	};
	for(size_t k = 0; k < sizeof(frames) / sizeof(frames[0]); k++)
		for(int wc = 0; wc < 2; wc++) {
			const struct osk_kb_frame* f = &frames[k];
			bool with_case = wc != 0;
			struct gutil_button_bounds util, prev = {0}, r;
			assert(osk_kb_span_bounds(f, 3, 0, 9, &util));
			bool any = false;
			int last_right = util.x;
			for(int cell = 0; cell < OSK_KB_CELL_COUNT; cell++) {
				bool ok = osk_kb_inline_bounds(f, with_case, cell, &r);
				if(cell == OSK_KB_CELL_CASE) {
					assert(ok == (with_case && f->size == OSK_KB_FULL));
					if(!ok) continue;
				}
				assert(ok && "an inline cell is missing");
				/* on the utility band, inside it, left to right, 4 px gaps */
				assert(r.y == util.y && r.height == util.height);
				assert(r.x >= util.x && r.x + r.width <= util.x + util.width);
				assert(!any ? r.x == util.x : r.x == last_right + OSK_KB_GAP);
				assert(r.width >= 2 * 20);
				last_right = r.x + r.width;
				prev = r;
				any = true;
			}
			assert(prev.x + prev.width == util.x + util.width
				&& "the row does not end at the keyboard's right edge");
		}
	assert(!strcmp(osk_kb_inline_label(OSK_INLINE_SIGN, OSK_KB_CELL_ACCEPT), "Done"));
	assert(!strcmp(osk_kb_inline_label(OSK_INLINE_CHAT, OSK_KB_CELL_ACCEPT), "Send"));
	assert(!strcmp(osk_kb_inline_label(OSK_INLINE_SIGN, OSK_KB_CELL_CANCEL), "Cancel"));
	/* Sign keyboard (full + compact), inline on: drawn == hit, D-pad reaches
	 * Done and Cancel from the opening key, pointer selects, A returns the
	 * event; Space and Backspace keep their meaning. */
	for(int kind = OSK_INLINE_SIGN; kind <= OSK_INLINE_CHAT; kind++)
		for(int compact = 0; compact < 2; compact++) {
			int x = 44, y = compact ? 47 : 232, w = 552;
			struct osk_state o;
			char line[16] = "ab";
			osk_sign_reset(&o, line, sizeof(line), 15);
			o.inline_actions = kind;
			struct osk_kb_frame f = {x, y, w, compact ? OSK_KB_COMPACT : OSK_KB_FULL};
			for(int col = 0; col < 4; col++) {
				struct gutil_button_bounds a, b;
				assert(osk_sign_key_bounds_for(&o, x, y, w, compact, 4, col, &a));
				assert(osk_kb_inline_bounds(&f, false, OSK_KB_CELL_SPACE + col, &b));
				assert(same(&a, &b) && "sign inline cell != shared geometry");
			}
			struct gutil_button_bounds none;
			assert(!osk_sign_key_bounds_for(&o, x, y, w, compact, 4, 4, &none));
			quad_count = 0;
			osk_sign_render(&o, x, y, w, compact);
			for(int col = 0; col < 4; col++) {
				struct gutil_button_bounds a;
				assert(osk_sign_key_bounds_for(&o, x, y, w, compact, 4, col, &a));
				assert(drawn(&a) && "inline cell drawn != hit");
			}
			/* D-pad reachability of the whole row from the opening key */
			bool seen[4] = {false};
			for(int start = 0; start < 50; start++) {
				o.row = 1 + start % 3, o.col = start % 10;
				if(!osk_sign_page_char(o.page, o.row, o.col)) continue;
				for(int s = 0; s < 8; s++) {
					sign_frame(&o, x, y, w, compact, &p1, s < 3 ? IB_GUI_DOWN
							   : IB_GUI_RIGHT, false, 0, 0, false);
					if(o.row == 4) seen[o.col] = true;
				}
			}
			for(int col = 0; col < 4; col++)
				assert(seen[col] && "an inline cell is not reachable by D-pad");
			/* pointer -> cell, A -> event (ruled: rest one frame first) */
			static const enum osk_event want[4] = {OSK_EV_CHANGED,
				OSK_EV_CHANGED, OSK_EV_DONE, OSK_EV_CANCEL};
			for(int col = 0; col < 4; col++) {
				struct gutil_button_bounds a;
				assert(osk_sign_key_bounds_for(&o, x, y, w, compact, 4, col, &a));
				frame_press(&p1, -1);
				(void)osk_sign_update_ruled(&o, x, y, w, compact, true, true,
					cx(&a), cy(&a), true, NULL, &p1, false);
				assert(o.row == 4 && o.col == col);
				frame_press(&p1, IB_GUI_CLICK);
				enum osk_event ev = osk_sign_update_ruled(&o, x, y, w, compact,
					true, true, cx(&a), cy(&a), true, NULL, &p1, false);
				assert(ev == want[col] && "inline cell A returned the wrong event");
			}
			assert(!strcmp(line, "ab") && "Space then Backspace: text back to ab");
			/* inline off again (reset): row 4 is Space | Backspace */
			osk_sign_reset(&o, line, sizeof(line), 15);
			assert(o.inline_actions == OSK_INLINE_OFF);
			assert(!osk_sign_key_bounds_for(&o, x, y, w, compact, 4, 2, &none));
		}
	/* Chat full, inline on: five cells, Send/Cancel reachable + events */
	struct osk_state c;
	struct osk_chat_view v = {0};
	char msg[16] = "";
	osk_reset(&c, msg, sizeof(msg), 15);
	c.inline_actions = OSK_INLINE_CHAT;
	/* DESIGN-BUILD 11-22: the chat composer's frame is the r20 keyboard */
	struct osk_kb_frame cf = {56, 150, OSK_KB_FULL_GRID_W, OSK_KB_FULL20};
	assert(osk_chat_row_count_for(&c, OSK_CHAT_ROW_UTILITY) == 5);
	assert(osk_chat_row_count(c.page, OSK_CHAT_ROW_UTILITY) == 3);
	for(int col = 0; col < 5; col++) {
		struct gutil_button_bounds a, b;
		assert(osk_chat_key_bounds_for(&c, 0, OSK_CHAT_ROW_UTILITY, col, &a));
		assert(osk_kb_inline_bounds(&cf, true, col, &b));
		assert(same(&a, &b) && "chat inline cell != shared geometry");
		assert(osk_chat_selectable_for(&c, OSK_CHAT_ROW_UTILITY, col)
			|| col == OSK_CHAT_UTIL_CASE);
	}
	struct osk_chat_result res;
	c.row = 1, c.col = 9;
	bool cseen[5] = {false};
	for(int s = 0; s < 12; s++) {
		frame_press(&p1, -1);
		osk_chat_update_ruled(&c, &v, .016F, false, false, 0, 0, true, &p1,
							  false, &res);
		frame_press(&p1, s < 3 ? IB_GUI_DOWN : IB_GUI_RIGHT);
		osk_chat_update_ruled(&c, &v, .016F, false, false, 0, 0, true, &p1,
							  false, &res);
		if(c.row == OSK_CHAT_ROW_UTILITY) cseen[c.col] = true;
	}
	assert(cseen[OSK_CHAT_UTIL_SEND] && cseen[OSK_CHAT_UTIL_CANCEL]
		&& "Send / Cancel not reachable by D-pad");
	static const int cells[2] = {OSK_CHAT_UTIL_SEND, OSK_CHAT_UTIL_CANCEL};
	static const enum osk_event cev[2] = {OSK_EV_DONE, OSK_EV_CANCEL};
	for(int k = 0; k < 2; k++) {
		struct gutil_button_bounds a;
		assert(osk_chat_key_bounds_for(&c, 0, OSK_CHAT_ROW_UTILITY, cells[k], &a));
		frame_press(&p1, -1);
		osk_chat_update_ruled(&c, &v, .016F, true, true, cx(&a), cy(&a), true,
							  &p1, false, &res);
		frame_press(&p1, IB_GUI_CLICK);
		osk_chat_update_ruled(&c, &v, .016F, true, true, cx(&a), cy(&a), true,
							  &p1, false, &res);
		assert(res.event == cev[k] && !msg[0]);
	}
	puts("PASS I inline cells: sign Space|Backspace|Done|Cancel, chat "
		 "ABC|Space|Backspace|Send|Cancel on the utility band (full + compact, "
		 "both panes), drawn == hit, D-pad + pointer reach them, A -> DONE/CANCEL; "
		 "off by default");
}
#endif

/* ---- H: one highlight --------------------------------------------------- */
static int hot_keys(const struct gutil_button_bounds* keys, int n) {
	int hot = 0;
	for(int k = 0; k < n; k++)
		for(int j = 0; j < quad_count; j++)
			if(quads[j].x == keys[k].x && quads[j].y == keys[k].y
			   && quad_ty[j] == 86) {
				hot++;
				break;
			}
	return hot;
}
static void h_one_highlight(void) {
	for(int compact = 0; compact < 2; compact++) {
		struct osk_state o;
		char line[16] = "";
		osk_sign_reset(&o, line, sizeof(line), 15); /* ABC set, focus on Q */
		struct gutil_button_bounds keys[64];
		int n = 0;
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 10; col++)
				if(osk_sign_key_bounds(44, 47, 552, compact, row, col, &keys[n]))
					n++;
		quad_count = 0;
		osk_sign_render(&o, 44, 47, 552, compact);
		assert(hot_keys(keys, n) == 1
			&& "sign: the active key set is painted like the focus");
		/* the active set still shows: an extra mark on its tab only */
		struct gutil_button_bounds tab;
		assert(osk_sign_key_bounds(44, 47, 552, compact, 0, 0, &tab));
		int marks = 0;
		for(int j = 0; j < quad_count; j++)
			if(quad_ty[j] < 0 && quads[j].x > tab.x
			   && quads[j].x + quads[j].width < tab.x + tab.width
			   && quads[j].y > tab.y && quads[j].y < tab.y + tab.height)
				marks++;
		assert(marks == 1 && "the active key set has no indicator");
	}
	/* chat full, through the shipping renderer */
	drv = true;
	gstate.remote_session = true;
	screen_chat.reset(&screen_chat, 640, 480);
	struct chat_composer* c = &gstate.players[0].chat;
	assert(c->osk.row >= 1 && c->osk.row <= 3 && "chat opens on a letter");
	struct gutil_button_bounds keys[64];
	int n = 0;
	for(int row = 0; row < OSK_CHAT_ROWS; row++)
		for(int col = 0; col < 10; col++)
			if(osk_chat_selectable_for(&c->osk, row, col)
			   && osk_chat_key_bounds_for(&c->osk, c->kb.ox, row, col, &keys[n])) {
				/* UI card 16: THIS composer's keys (inline Send | Cancel),
				 * at the widget's own rows (r20). */
				n++;
			}
	quad_count = 0;
	prompt_owner = (struct input_player_frame) {.connected = true};
	screen_chat.render2D(&screen_chat, 640, 480);
	assert(hot_keys(keys, n) == 1
		&& "chat: the active tab is painted like the focus");
	drv = false;
	gstate.remote_session = false;
	puts("PASS H one highlight: sign (full + compact) and chat paint only the "
		 "focused key; the active key set keeps a plain mark");
}

/* ---- W: the locked hint row words ------------------------------------------ */
static void w_hint_words(void) {
	struct osk_frontend o;
	char b[16] = "";
	fe_open(&o, b, sizeof(b), 0, 0, false);
	struct input_player_frame f = {.connected = true,
								   .category = INPUT_CAT_NUNCHUK};
	for(int k = 0; k < IB_COUNT; k++) f.glyphs[k] = -1;
	f.glyphs[IB_GUI_LEFT] = f.glyphs[IB_GUI_RIGHT] = f.glyphs[IB_GUI_UP]
		= f.glyphs[IB_GUI_DOWN] = 16;
	f.glyphs[IB_GUI_CLICK] = 0, f.glyphs[IB_GUI_CLICK_ALT] = 1;
	f.glyphs[IB_GUI_PREVIOUS] = 6, f.glyphs[IB_GUI_PAGE] = 5;
	f.glyphs[IB_INVENTORY] = 2, f.glyphs[IB_GUI_QUICK_MOVE] = 8;
	hint_label_count = 0;
	osk_frontend_hint_row(&o, &f, 640, 480);
	bool seen_type = false, seen_tab = false, seen_back = false;
	for(int k = 0; k < hint_label_count; k++) {
		assert(strcmp(hint_labels[k], "Delete") != 0
			&& "the keyboard hint row still names Delete");
		seen_type |= !strcmp(hint_labels[k], "Type");
		seen_tab |= !strcmp(hint_labels[k], "Tab");
		seen_back |= !strcmp(hint_labels[k], "Back");
	}
	assert(seen_type && seen_tab && seen_back && hint_label_count <= 4);
	/* B still deletes one character (documented, not a hint). */
	strcpy(b, "ab");
	fe_open(&o, b, sizeof(b), 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	assert(!strcmp(b, "a"));
	puts("PASS W hint row: Move / Type / Tab / Back (no Delete); B still deletes");
}

/* ---- Z: DESIGN-BUILD 11-22 -- the r20 keyboard (r20-fable-keyboard.png,
 * r21-fable-worldname.png, -empty.png). GEOMETRY pins only (rects, hit
 * targets, words and their order); numbers from render_r20_fable.py keyboard()
 * and render_r21_fable.py world_name(). RED on 8c14f1301. ------------------- */
extern void screen_chat_test_layout(int width, int height,
	struct menu_composition* out, struct menu_rect* input,
	struct menu_rect* keyboard, int* history_lines);
static bool rect_is(const struct gutil_button_bounds* r, int x, int y, int w,
					int h) {
	return r->x == x && r->y == y && r->width == w && r->height == h;
}
static const int z_util_w[5] = {62, 153, 132, 78, 90};
static void z_r20_chat(void) {
	for(int ox = 0; ox <= 81; ox += 81) {
		struct osk_state o = {.inline_actions = OSK_INLINE_CHAT,
							  .page = OSK_PAGE_LOWER};
		struct gutil_button_bounds b;
		/* boxed key-set tabs 104x26 at x 56 / 164 / 272, y 150 */
		for(int t = 0; t < 3; t++) {
			assert(osk_chat_key_bounds_for(&o, ox, OSK_CHAT_ROW_TABS, t, &b));
			assert(rect_is(&b, ox + 56 + 108 * t, 150, 104, 26)
				&& "r20: tabs 104x26 at x 56/164/272, y 150");
		}
		/* keys 50x34, 3 apart, row step 37, from (56,182) */
		for(int r = 0; r < 3; r++)
			for(int c = 0; c < 10; c++) {
				assert(osk_chat_key_bounds_for(&o, ox, r + 1, c, &b));
				assert(rect_is(&b, ox + 56 + 53 * c, 182 + 37 * r, 50, 34)
					&& "r20: keys 50x34 from (56,182), step 53 / 37");
			}
		/* utility row y 297, h 36: ABC 62, Space 153, Backspace 132, Send 78,
		 * Cancel 90, 3 apart, ending on the last key's right edge (583) */
		int x = ox + 56;
		for(int k = 0; k < 5; k++) {
			assert(osk_chat_key_bounds_for(&o, ox, OSK_CHAT_ROW_UTILITY, k, &b));
			assert(rect_is(&b, x, 297, z_util_w[k], 36)
				&& "r20: utility row ABC 62 | Space 153 | Backspace 132 | "
				   "Send 78 | Cancel 90 at y 297, h 36");
			x += z_util_w[k] + 3;
		}
		assert(x - 3 == ox + 583);
	}
	/* The composer: box (42,58,556,298), field (56,108,528,36), keyboard from
	 * y 150 (183 high), at 640 and in the 802 raster (ox 81). */
	for(int width = 640; width <= 802; width += 162) {
		int ox = (width - 640) / 2;
		drv_w = width;
		gstate.remote_session = true;
		screen_chat.reset(&screen_chat, width, 480);
		struct menu_composition comp;
		struct menu_rect input, kb;
		int lines = -1;
		screen_chat_test_layout(width, 480, &comp, &input, &kb, &lines);
		assert(comp.window.x == ox + 42 && comp.window.y == 58
			&& comp.window.w == 556 && comp.window.h == 298
			&& "r20: the chat box is (42,58,556,298)");
		assert(input.x == ox + 56 && input.y == 108 && input.w == 528
			&& input.h == 36 && "r20: the field is (56,108,528,36)");
		assert(kb.x == ox + 56 && kb.y == 150 && kb.w == 528 && kb.h == 183);
		/* the box ends above the owner's hearts (row 363) */
		assert(comp.window.y + comp.window.h <= 356);
		/* drawn == hit, with the ONE highlight on the opening key */
		struct chat_composer* c = &gstate.players[0].chat;
		struct gutil_button_bounds keys[64];
		int n = 0;
		for(int row = 0; row < OSK_CHAT_ROWS; row++)
			for(int col = 0; col < 10; col++)
				if(osk_chat_selectable_for(&c->osk, row, col)
				   && osk_chat_key_bounds_for(&c->osk, ox, row, col, &keys[n]))
					n++;
		assert(n == 3 + 30 + 5);
		quad_count = 0;
		hint_label_count = 0;
		prompt_owner = (struct input_player_frame) {.connected = true,
			.category = INPUT_CAT_NUNCHUK};
		for(int k = 0; k < IB_COUNT; k++) prompt_owner.glyphs[k] = -1;
		prompt_owner.glyphs[IB_GUI_LEFT] = prompt_owner.glyphs[IB_GUI_RIGHT]
			= prompt_owner.glyphs[IB_GUI_UP] = prompt_owner.glyphs[IB_GUI_DOWN]
			= 16;
		prompt_owner.glyphs[IB_GUI_CLICK] = 0;
		prompt_owner.glyphs[IB_GUI_PREVIOUS] = 6;
		prompt_owner.glyphs[IB_GUI_PAGE] = 5;
		prompt_owner.glyphs[IB_INVENTORY] = 2;
		prompt_owner.glyphs[IB_GUI_QUICK_MOVE] = 8;
		screen_chat.render2D(&screen_chat, width, 480);
		/* keys[0..2] are the boxed tabs: wells painted by the shared well
		 * painter (its quads do not pass this target's doubles); the OPEN
		 * tab's lit face is the tab rectangle less its 2-px edges. */
		for(int k = 3; k < n; k++)
			assert(drawn(&keys[k]) && "r20: a chat key is not drawn at its "
				"hit rectangle");
		int faces = 0;
		for(int j = 0; j < quad_count; j++)
			for(int t = 0; t < 3; t++)
				faces += quad_ty[j] < 0 && quads[j].x == keys[t].x + 2
					&& quads[j].y == keys[t].y + 2
					&& quads[j].width == keys[t].width - 4
					&& quads[j].height == keys[t].height - 4 ? 1 + 10 * t : 0;
		assert(faces == 1 && "r20: exactly the Letters tab has the lit face");
		assert(hot_keys(keys, n) == 1);
		/* hint words, in order */
		static const char* const want[5] = {"Move", "Type", "Tab", "Send",
			"Cancel"};
		assert(hint_label_count == 5);
		for(int k = 0; k < 5; k++)
			assert(!strcmp(hint_labels[k], want[k]));
		gstate.remote_session = false;
	}
	drv_w = 640;
	puts("PASS Z1 r20 chat keyboard: tabs 104x26 y150, keys 50x34 from "
		 "(56,182), utility 62/153/132/78/90 y297; box (42,58,556,298), field "
		 "(56,108,528,36); 640 + 802; drawn == hit; Move/Type/Tab/Send/Cancel");
}
static void z_r20_name(void) {
#ifndef OSK_KB20_GRID_W
	assert(!"r21 world name: the NAME20 keyboard profile is not built");
#else
	struct osk_frontend o;
	char name[36] = "";
	frame_reset(&p1);
	osk_frontend_reset(&o, name, sizeof(name), 32, 0, false);
	osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
	for(int width = 640; width <= 802; width += 162) {
		int ox = (width - 640) / 2;
		struct gutil_button_bounds b, c;
		struct osk_state chat = {.inline_actions = OSK_INLINE_CHAT,
								 .page = OSK_PAGE_LOWER};
		/* the SAME rects as the chat composer: tabs, keys, utility row */
		for(int t = 0; t < 3; t++) {
			assert(osk_frontend_key_bounds(&o, width, 480,
				OSK_FRONT_LETTERS + t, &b));
			assert(osk_chat_key_bounds_for(&chat, ox, 0, t, &c) && same(&b, &c));
		}
		for(int k = 0; k < 30; k++) {
			assert(osk_frontend_key_bounds(&o, width, 480,
				OSK_FRONT_CHAR_FIRST + k, &b));
			assert(osk_chat_key_bounds_for(&chat, ox, 1 + k / 10, k % 10, &c)
				&& same(&b, &c));
		}
		static const int cells[5] = {OSK_FRONT_CASE, OSK_FRONT_SPACE,
			OSK_FRONT_BACK, OSK_FRONT_DONE, OSK_FRONT_CANCEL};
		int x = ox + 56;
		for(int k = 0; k < 5; k++) {
			assert(osk_frontend_key_bounds(&o, width, 480, cells[k], &b));
			assert(rect_is(&b, x, 297, z_util_w[k], 36)
				&& "r21: ABC 62 | Space 153 | Backspace 132 | Done 78 | "
				   "Cancel 90");
			x += z_util_w[k] + 3;
		}
		/* no `<` `>` keys, no pager keys, no second button row */
		assert(!osk_frontend_key_bounds(&o, width, 480, OSK_FRONT_LEFT, &b));
		assert(!osk_frontend_key_bounds(&o, width, 480, OSK_FRONT_RIGHT, &b));
		assert(!osk_frontend_key_bounds(&o, width, 480, OSK_FRONT_PREV, &b));
		assert(!osk_frontend_key_bounds(&o, width, 480, OSK_FRONT_NEXT, &b));
		assert(!osk_frontend_enabled(&o, OSK_FRONT_LEFT, true)
			&& !osk_frontend_enabled(&o, OSK_FRONT_RIGHT, true));
		/* drawn == hit */
		quad_count = 0;
		osk_frontend_render(&o, width, 480, true);
		for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++)
			if(osk_frontend_key_bounds(&o, width, 480, t, &b)
			   && !(t >= OSK_FRONT_LETTERS && t <= OSK_FRONT_SYMBOLS))
				assert(drawn(&b) && "r21: a name key is not drawn at its hit "
					"rectangle");
	}
	/* Empty: capitals for the first letter, then small letters. */
	assert(o.upper && osk_frontend_char(&o, 0) == 'Q'
		&& "r21 empty: the keys start in capitals");
	o.target = OSK_FRONT_CHAR_FIRST + 18; /* L */
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(name, "L") && !o.upper && osk_frontend_char(&o, 0) == 'q'
		&& "r21: after the first letter the keys drop to small letters");
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_CHAR_FIRST + 10; /* a */
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(name, "La") && !o.upper);
	/* B deletes from anywhere; emptied -> capitals again */
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK_ALT, false, 0, 0, false);
	assert(!name[0] && o.upper && "r21: an emptied name is in capitals again");
	/* The player's own ABC press wins while the name is empty. */
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_CASE;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!o.upper);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_CHAR_FIRST; /* q */
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false);
	assert(!strcmp(name, "q") && !o.upper);
	/* An existing name opens in small letters, the caret at its end. */
	strcpy(name, "Lake House");
	osk_frontend_reset(&o, name, sizeof(name), 32, 0, false);
	osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
	assert(!o.upper && o.caret == strlen(name));
	/* Done and Cancel are KEYS: A on them gives the events. */
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	o.target = OSK_FRONT_DONE;
	assert(fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false)
		== OSK_EV_DONE);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	/* Cancel discards the draft: A acts on it only when the D-pad put the
	 * highlight there (the shared destructive-target rule). */
	o.target = OSK_FRONT_DONE;
	(void)fe_step(&o, 640, 480, &p1, IB_GUI_RIGHT, false, 0, 0, false);
	assert(o.target == OSK_FRONT_CANCEL);
	(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
	assert(fe_step(&o, 640, 480, &p1, IB_GUI_CLICK, false, 0, 0, false)
		== OSK_EV_CANCEL);
	/* every key reachable by the D-pad from the opening key, on every set */
	for(int layout = 0; layout < 3; layout++) {
		osk_frontend_reset(&o, name, sizeof(name), 32, layout, false);
		osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
		bool seen[OSK_FRONT_TARGET_COUNT] = {false};
		int todo[OSK_FRONT_TARGET_COUNT], head = 0, tail = 0;
		seen[o.target] = true;
		todo[tail++] = o.target;
		while(head < tail) {
			int at = todo[head++];
			for(int d = 0; d < 4; d++) {
				o.target = at;
				(void)fe_step(&o, 640, 480, &p1, -1, false, 0, 0, false);
				(void)fe_step(&o, 640, 480, &p1, dirs[d], false, 0, 0, false);
				if(!seen[o.target]) {
					seen[o.target] = true;
					todo[tail++] = o.target;
				}
			}
		}
		for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++) {
			struct gutil_button_bounds b;
			if(osk_frontend_enabled(&o, t, true)
			   && osk_frontend_key_bounds(&o, 640, 480, t, &b))
				assert(seen[t] && "r21: a name key cannot be reached");
		}
	}
	/* hint words, in order: Move / Type / Tab / Done / Cancel */
	struct input_player_frame f = {.connected = true,
								   .category = INPUT_CAT_NUNCHUK};
	for(int k = 0; k < IB_COUNT; k++) f.glyphs[k] = -1;
	f.glyphs[IB_GUI_LEFT] = f.glyphs[IB_GUI_RIGHT] = f.glyphs[IB_GUI_UP]
		= f.glyphs[IB_GUI_DOWN] = 16;
	f.glyphs[IB_GUI_CLICK] = 0, f.glyphs[IB_GUI_CLICK_ALT] = 1;
	f.glyphs[IB_GUI_PREVIOUS] = 6, f.glyphs[IB_GUI_PAGE] = 5;
	f.glyphs[IB_INVENTORY] = 2, f.glyphs[IB_GUI_QUICK_MOVE] = 8;
	hint_label_count = 0;
	osk_frontend_hint_row(&o, &f, 640, 480);
	static const char* const want[5] = {"Move", "Type", "Tab", "Done",
		"Cancel"};
	assert(hint_label_count == 5);
	for(int k = 0; k < 5; k++)
		assert(!strcmp(hint_labels[k], want[k]));
	/* The default profile (Rename, the Multiplayer editors, the seed) is
	 * unchanged until its wave-2 card: card 03's column keyboard. */
	osk_frontend_reset(&o, name, sizeof(name), 32, 0, false);
	struct gutil_button_bounds d;
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CHAR_FIRST, &d)
		&& rect_is(&d, 56, 188, 49, 28));
	assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_LEFT, &d));
	puts("PASS Z2 r21 world name: the chat keyboard's rects, Done | Cancel in "
		 "the utility row, no < > keys; capitals for the first letter; every "
		 "key reachable; Move/Type/Tab/Done/Cancel; default profile unchanged");
#endif
}

/* argv[1] = one section name runs only that section (RED logs per section). */
static int only_argc;
static char** only_argv;
#define RUN(f) do { if(only_argc < 2 || !strcmp(only_argv[1], #f)) f(); } while(0)
int main(int argc, char** argv) {
	only_argc = argc, only_argv = argv;
	RUN(s_shared_geometry);
	RUN(r_frontend);
	RUN(r_sign);
	RUN(r_chat);
	RUN(p_pointer);
	RUN(c_capacity);
	RUN(k_keyboard);
	RUN(o_owners);
	RUN(t_keysets);
	RUN(b_delete);
	RUN(x_frontend);
	RUN(x_sign);
	RUN(x_chat);
#ifndef UI03R2_RED
	RUN(x_compact_widget);
	RUN(i_inline);
#endif
	RUN(h_one_highlight);
	RUN(w_hint_words);
	RUN(z_r20_chat);
	RUN(z_r20_name);
	puts("PASS test_ui_lock_keyboard");
	return 0;
}
