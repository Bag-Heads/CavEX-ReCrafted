/* UI card 16 -- the sign editor and the online chat composer (DESIGN-LOCK
 * "Sign = Astra full, Astra calmer split; Chat = Astra typing + Fable chat
 * while playing"; bD-astra-sign-hb.png, bF-astra-sign-split-hb.png,
 * bD-astra-chat-hb.png). Drives the SHIPPING screens (sign_editor_update /
 * sign_editor_render, screen_chat) over card 03's real keyboard:
 *   P  the pointer rule on the editors' own controls (R-UI03b note 4): the
 *      six checklist cases with real pointer sequences -- sign Done / Cancel
 *      keys, Next line, a board line, blank space, the discard prompt, the
 *      chat Send / Cancel keys;
 *   L  four 15-character lines, the 16th refused;
 *   K  -/+ : the line group, and inside the key-set selector the key set;
 *   C  Cancel: unchanged text leaves at once, changed text asks; Back keeps,
 *      Discard restores the opened text through the real transaction; Done
 *      saves (the SRPC_SIGN_SET + SRPC_WINDOW_CLOSE order a remote server
 *      composes Packet130 from);
 *   O  two owners: the other pad cannot type, and a pointer in the other
 *      pane hits nothing;
 *   S  chat: the open gate, the 100-character cap, exactly one send per Send,
 *      none on Cancel or an empty draft, a refused send keeps the draft;
 *   G  geometry: nothing drawn or hit by the full sign, its prompt or the
 *      composer touches the owner's hearts or hotbar; the split editor starts
 *      inside the safe area (pane y >= 24) and ends at pane row 151, above
 *      the hint row, with NO hearts / hotbar drawn in the pane (split menus
 *      hide them, maintainer 2026-11-20 late); draw == hit for the inline
 *      keys; ONE HUD draw per full-screen frame, no highlight on the hotbar;
 *   D  the FULL / COMPACT keyboard geometry digest is the round-2 value;
 *   T  the split sign editor, option B (maintainer ruling 2026-11-22): the
 *      board as before, ONE light kit box (256,24,342,128) on pane rows
 *      24..151 with card 03's 26-px COMPACT keys at (262,30,330,116); at
 *      640 and 802, in player 1's and player 2's pane, with every pad:
 *      every key reachable by the D-pad and by the pointer (hit == drawn),
 *      the four key sets and Done | Cancel kept, labels fitted inside their
 *      keys with every shipped pack font;
 *   W  the wire is unchanged: four lines typed on the split keys (all four
 *      key sets, the 16th character refused) and saved with the Done key
 *      give the pinned SRPC_SIGN_SET stream + one SRPC_WINDOW_CLOSE, which
 *      the remote server's own fold turns into the pinned Packet130 (0x82)
 *      bytes through the shipping encoder (mp_encode_update_sign);
 *   F  the same wire from the FULL-SCREEN editor (the r20 keyboard: three
 *      tabs, the case key, the Next line button, the inline Done key), typed
 *      with a settled pointer: the same 46 writes + one close, the same 121
 *      pinned Packet130 bytes (WALKER-REAL, lane 2 review 2026-11-22: only
 *      the split editor had its own byte pin).
 * Only the PC text queue, the pointer / button globals and the gfx draw edge
 * are doubled (the wraps of test_ui_lock_keyboard). */
#include <assert.h>
#include "support/beta_font_widths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/chat_composer.h"
#include "game/gui/chat_composer_model.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "game/gui/sign_editor.h"
#include "game/gui/widget_osk.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "item/window_container.h"
#include "network/server_interface.h"
#include "platform/gfx.h"
#include "platform/input_owner.h"
#include "platform/menu_sound.h"
#include "platform/texture.h"
#include "platform/time.h"

void screen_sign_test_controls(unsigned player,
	const struct input_player_frame* frame, int width, int height,
	struct gutil_button_bounds out[4]);
void screen_sign_test_layout(int width, int height, struct menu_composition* out,
	struct menu_rect* face, struct menu_rect* keyboard);
void screen_chat_test_layout(int width, int height, struct menu_composition* out,
	struct menu_rect* input, struct menu_rect* keyboard, int* history_lines);
void screen_chat_test_hints(int width, int height, struct chat_geometry* g,
	struct gutil_button_bounds* send, struct gutil_button_bounds* cancel,
	struct gutil_button_bounds* type_hint, bool* type_shown);
void screen_chat_test_refuse_sends(unsigned count);
unsigned screen_chat_test_enqueue_count(void);
void screen_chat_test_enqueue_reset(void);

/* ---- doubles ------------------------------------------------------------ */
static char queue[256];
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

#define MAX_QUADS 8192
static struct gutil_button_bounds quads[MAX_QUADS];
static int quad_tx[MAX_QUADS], quad_ty[MAX_QUADS];
static int quad_count;
/* SPLITMENU-HUD r2: quads drawn with icons.png bound (hearts / armour / air). */
static bool icons_bound;
static int icon_quad_count;
static void quad(int x, int y, int w, int h, int tx, int ty) {
	assert(quad_count < MAX_QUADS);
	if(icons_bound) icon_quad_count++;
	quad_tx[quad_count] = tx, quad_ty[quad_count] = ty;
	quads[quad_count++] = (struct gutil_button_bounds) {x, y, w, h};
}
void __wrap_gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int w,
						  int h) {
	(void)sx, (void)sy;
	quad(x, y, w, h, tx, ty);
}
void __wrap_gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy,
							  int w, int h, uint8_t r, uint8_t g, uint8_t b,
							  uint8_t a) {
	(void)tx, (void)ty, (void)sx, (void)sy, (void)r, (void)g, (void)b, (void)a;
	quad(x, y, w, h, -1, -1);
}
/* Text is not rasterised here; each call is kept (place, size, words) so a
 * test can measure it with the active font table (section T). */
#define MAX_TEXTS 1024
static struct text_call {
	int x, y, size;
	bool shadow;
	char s[24];
} texts[MAX_TEXTS];
static int text_count;
void __wrap_gutil_text_rgb(int x, int y, const char* s, int size, bool shadow,
						   uint8_t r, uint8_t g, uint8_t b) {
	(void)r, (void)g, (void)b;
	if(!s || text_count >= MAX_TEXTS) return;
	struct text_call* t = &texts[text_count++];
	t->x = x, t->y = y, t->size = size, t->shadow = shadow;
	strncpy(t->s, s, sizeof(t->s) - 1);
	t->s[sizeof(t->s) - 1] = 0;
}
void __wrap_gfx_bind_texture(struct tex_gfx* t) { icons_bound = t == &texture_icons; }
void __wrap_gfx_texture(bool e) { (void)e; }
void __wrap_gfx_blending(enum gfx_blend m) { (void)m; }
void __wrap_gfx_alpha_test(bool e) { (void)e; }
/* Draws that stay inside gui_util.c (gutil_menu_row_draw, gutil_light_card,
 * the font) never cross the gutil_texquad wrap: record them at the device
 * edge instead, one rectangle per quad (tx / ty -2 = "from the device"). */
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	(void)c, (void)uv;
	for(size_t q = 0; q + 4 <= n; q += 4) {
		int x0 = v[q * 3], y0 = v[q * 3 + 1], x1 = x0, y1 = y0;
		for(size_t k = 1; k < 4; k++) {
			int x = v[(q + k) * 3], y = v[(q + k) * 3 + 1];
			if(x < x0) x0 = x;
			if(x > x1) x1 = x;
			if(y < y0) y0 = y;
			if(y > y1) y1 = y;
		}
		quad(x0, y0, x1 - x0, y1 - y0, -2, -2);
	}
}
static bool drv;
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
int __wrap_gfx_width(void) { return 640; }
int __wrap_gfx_height(void) { return 480; }
void __wrap_audio_menu_event(enum menu_sound_event e, ptime_t now) {
	(void)e, (void)now;
}
static struct input_player_frame prompt_owner;
void __wrap_input_prompt_frame(unsigned player, struct input_player_frame* f) {
	(void)player;
	*f = prompt_owner;
}
#define MAX_HINT_LABELS 32
static const char* hint_labels[MAX_HINT_LABELS];
static struct gutil_button_bounds hint_strip;
static int hint_label_count;
void __real_gutil_hint_row_draw(const struct gutil_hint_row* row);
void __wrap_gutil_hint_row_draw(const struct gutil_hint_row* row) {
	hint_strip = row->strip;
	for(int k = 0; k < row->count && hint_label_count < MAX_HINT_LABELS; k++)
		hint_labels[hint_label_count++] = row->cells[k].label;
	__real_gutil_hint_row_draw(row);
}
static bool hint_has(const char* word) {
	for(int k = 0; k < hint_label_count; k++)
		if(!strcmp(hint_labels[k], word)) return true;
	return false;
}

static float cx(const struct gutil_button_bounds* r) { return r->x + r->width / 2.0F; }
static float cy(const struct gutil_button_bounds* r) { return r->y + r->height / 2.0F; }
static bool overlap(const struct gutil_button_bounds* a,
					const struct gutil_button_bounds* b) {
	return a->width > 0 && a->height > 0 && b->width > 0 && b->height > 0
		&& a->x < b->x + b->width && b->x < a->x + a->width
		&& a->y < b->y + b->height && b->y < a->y + a->height;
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
/* SPLITINV-MATCH: a light card is Beta's container frame; its body is the
 * one quad over the card's full width, GUTIL_CARD_FRAME_BODY rows in from
 * its top and bottom (the corners are notched, so no quad has its bounds). */
static bool card_drawn(const struct gutil_button_bounds* b) {
	struct gutil_button_bounds body = {b->x, b->y + GUTIL_CARD_FRAME_BODY,
		b->width, b->height - 2 * GUTIL_CARD_FRAME_BODY};
	for(int k = 0; k < quad_count; k++)
		if(quads[k].x == body.x && quads[k].y == body.y
		   && quads[k].width == body.width && quads[k].height == body.height)
			return true;
	return false;
}

/* ---- the sign rig: one owner's editor in a w x h view ---------------------- */
#define MAX_IDS 128
struct sign_sink {
	unsigned writes, closes;
	uint16_t ids[MAX_IDS];
	unsigned id_count;
	char order[MAX_IDS + 8]; /* 's' per SIGN_SET, 'c' per WINDOW_CLOSE */
	unsigned order_count;
	/* section W: every SIGN_SET as sent (never reset by rig_ack) */
	struct sign_write {
		uint8_t window;
		uint16_t slot;
		char ch;
		int32_t x, y, z;
	} sets[MAX_IDS];
	unsigned set_count;
	uint8_t close_window;
};
static bool sign_sink_send(void* user, struct server_rpc* rpc) {
	struct sign_sink* s = user;
	if(rpc->type == SRPC_SIGN_SET) {
		s->writes++;
		assert(s->id_count < MAX_IDS);
		s->ids[s->id_count++] = rpc->payload.sign_set.action_id;
		if(s->order_count < MAX_IDS) s->order[s->order_count++] = 's';
		if(s->set_count < MAX_IDS)
			s->sets[s->set_count++] = (struct sign_write) {
				rpc->payload.sign_set.window, (uint16_t)rpc->payload.sign_set.slot,
				rpc->payload.sign_set.ch, rpc->payload.sign_set.x,
				rpc->payload.sign_set.y, rpc->payload.sign_set.z};
	}
	if(rpc->type == SRPC_WINDOW_CLOSE) {
		s->close_window = rpc->payload.window_close.window;
		s->closes++;
		if(s->order_count < MAX_IDS) s->order[s->order_count++] = 'c';
	}
	return true;
}
struct sign_rig {
	struct client_session peer;
	struct window_container wc;
	struct sign_sink out;
	unsigned player;
	int vx, vy, w, h;
	int cat; /* the owner's pad family (enum input_category) */
	bool closed;
};
static void rig_open(struct sign_rig* r, unsigned player, int vy, int h,
					 const char* line0) {
	memset(r, 0, sizeof(*r));
	r->player = player, r->vy = vy, r->w = 640, r->h = h;
	r->cat = INPUT_CAT_NUNCHUK;
	assert(windowc_create(&r->wc, WINDOW_TYPE_SIGN, SIGN_OSK_SIZE));
	struct inventory* inv = windowc_get_latest(&r->wc);
	for(unsigned j = 0; j < SIGN_OSK_SIZE; j++)
		inv->items[j] = (struct item_data) {.id = 1, .count = ' '};
	for(size_t j = 0; line0 && line0[j]; j++)
		inv->items[j].count = (uint8_t)line0[j];
	r->peer.windows[WINDOWC_SIGN] = &r->wc;
	r->peer.local_generation = 100 + player;
	assert(sign_editor_open(&r->peer, WINDOWC_SIGN));
}
static void rig_close(struct sign_rig* r) { windowc_destroy(&r->wc); }
/* The server accepts every write so far (the owner's ACKs). */
static void rig_ack(struct sign_rig* r) {
	for(unsigned k = 0; k < r->out.id_count; k++)
		windowc_action_apply_result(&r->wc, r->out.ids[k], true);
	r->out.id_count = 0;
}
/* One frame: button b (or -1) pressed, pointer at PANE-local (x, y) or off. */
static void rig_step2(struct sign_rig* r, int b, int b2, bool ptr, float x,
					  float y) {
	struct input_player_frame f = {.connected = true,
								   .category = r->cat,
								   .pointer_valid = ptr,
								   .pointer_x = x + r->vx,
								   .pointer_y = y + r->vy};
	if(b >= 0) f.down[b] = f.pressed[b] = true;
	if(b2 >= 0) f.down[b2] = f.pressed[b2] = true;
	r->closed = sign_editor_update(&r->peer, r->player, &f, r->vx, r->vy, r->w,
								   r->h, .016F, sign_sink_send, &r->out);
}
static void rig_step(struct sign_rig* r, int b, bool ptr, float x, float y) {
	rig_step2(r, b, -1, ptr, x, y);
}
static void rig_idle(struct sign_rig* r, int frames) {
	for(int k = 0; k < frames; k++) {
		rig_step(r, -1, false, 0, 0);
		rig_ack(r);
	}
}
static void rig_line(struct sign_rig* r, size_t line, char out[SIGN_OSK_COLS + 1]) {
	struct inventory* inv = windowc_get_latest(&r->wc);
	size_t n = 0;
	for(size_t c = 0; c < SIGN_OSK_COLS; c++)
		out[n++] = (char)inv->items[line * SIGN_OSK_COLS + c].count;
	while(n && out[n - 1] == ' ') n--;
	out[n] = 0;
}
static void rig_controls(const struct sign_rig* r,
						 struct gutil_button_bounds out[4]) {
	struct input_player_frame f = {.connected = true,
								   .category = INPUT_CAT_NUNCHUK};
	screen_sign_test_controls(r->player, &f, r->w, r->h, out);
}

/* ---- P: the pointer rule on the editors' own controls ---------------------- */
/* FIRST on purpose: on the pre-card code Done / Cancel were hint-row cells
 * routed through gutil_menu_activate_decide, which acts on the frame the
 * pointer arrives (R-UI03b note 4) -- the RED of this card. */
static void p_sign_pointer(void) {
	struct sign_rig r;
	struct gutil_button_bounds c[4];
	/* (2) pointer arrives on Cancel and A is pressed in the SAME frame. */
	rig_open(&r, 0, 0, 480, NULL);
	rig_controls(&r, c);
	assert(c[2].width > 0 && c[3].width > 0 && "Done / Cancel have rectangles");
	rig_step(&r, -1, true, 8, 8); /* pointer on screen, over blank */
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
	rig_step(&r, -1, true, cx(&c[3]), cy(&c[3]));
	assert(!r.closed && !r.out.closes && r.peer.sign.pending_exit == SIGN_EXIT_NONE
		&& "2: arriving on Cancel with A in the same frame cancelled");
	/* ... and on Done. */
	rig_step(&r, -1, true, 8, 8);
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[2]), cy(&c[2]));
	assert(r.peer.sign.pending_exit == SIGN_EXIT_NONE
		&& "2: arriving on Done with A in the same frame saved");
	/* settled on Done, a fresh A: Done. */
	rig_step(&r, -1, true, cx(&c[2]), cy(&c[2]));
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[2]), cy(&c[2]));
	assert(r.peer.sign.pending_exit == SIGN_EXIT_DONE && "a settled Done acts");
	rig_close(&r);

	/* (1) pointer rests on Next line, the D-pad moves the keyboard highlight
	 * to W, A: W is NOT typed (only the rested target may act). */
	rig_open(&r, 0, 0, 480, NULL);
	rig_controls(&r, c);
	assert(c[0].width > 0 && c[1].width > 0 && "full: Prev / Next line buttons");
	rig_step(&r, -1, true, cx(&c[1]), cy(&c[1]));
	rig_step(&r, -1, true, cx(&c[1]) + 12, cy(&c[1]));
	assert(r.peer.sign.action_target == 1 && "the highlight follows the pointer");
	rig_step(&r, IB_GUI_RIGHT, true, cx(&c[1]) + 12, cy(&c[1]));
	assert(r.peer.sign.action_target == 4 && r.peer.sign.osk.col == 1
		&& "the D-pad moves the ONE highlight to the key");
	rig_step(&r, -1, true, cx(&c[1]) + 12, cy(&c[1]));
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[1]) + 12, cy(&c[1]));
	assert(!r.out.writes && "1: A typed the D-pad's key under a resting pointer");
	assert(r.peer.sign.osk_line == 0 && r.peer.sign.action_target == 1
		&& "1: the first press only brings the highlight back (ruling B)");
	rig_step(&r, -1, true, cx(&c[1]) + 12, cy(&c[1]));
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[1]) + 12, cy(&c[1]));
	assert(r.peer.sign.osk_line == 1 && !r.out.writes && "then Next line acts");
	/* a board line: arrival + A nothing, settled A selects it */
	struct menu_rect face, keys;
	screen_sign_test_layout(640, 480, NULL, &face, &keys);
	/* r20 full: four 18-px lines from the board's row 2 */
	float lx = face.x + face.w / 2.0F, ly = face.y + 2 + 3 * 18 + 9;
	rig_step(&r, IB_GUI_CLICK, true, lx, ly);
	assert(r.peer.sign.osk_line == 1 && "2: arriving on a board line selected it");
	rig_step(&r, -1, true, lx, ly);
	rig_step(&r, IB_GUI_CLICK, true, lx, ly);
	assert(r.peer.sign.osk_line == 3 && "a settled board line is selected");
	/* (3) blank card, title strip, hint strip: A does nothing. */
	const float blank[][2] = {{300, 100}, {100, 40}, {320, 440}, {8, 8}, {620, 300}};
	for(unsigned k = 0; k < sizeof(blank) / sizeof(blank[0]); k++) {
		rig_step(&r, -1, true, blank[k][0], blank[k][1]);
		rig_step(&r, -1, true, blank[k][0], blank[k][1]);
		rig_step(&r, IB_GUI_CLICK, true, blank[k][0], blank[k][1]);
		assert(!r.out.writes && !r.out.closes && r.peer.sign.osk_line == 3
			&& r.peer.sign.pending_exit == SIGN_EXIT_NONE
			&& !r.peer.sign.discard_prompt && "3: A over blank acted");
	}
	/* (4) the pointer is lost (with a D-pad press and A that frame), then
	 * reacquired over Cancel with A: nothing; the highlight is the keyboard's. */
	rig_step(&r, -1, true, cx(&c[1]), cy(&c[1]));
	rig_step(&r, -1, true, cx(&c[1]) + 12, cy(&c[1]));
	rig_step2(&r, IB_GUI_CLICK, IB_GUI_RIGHT, false, 0, 0);
	assert(r.peer.sign.action_target == 4 && !r.out.writes
		&& r.peer.sign.osk_line == 3 && "4: the loss frame acted");
	rig_step(&r, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
	assert(!r.out.closes && r.peer.sign.pending_exit == SIGN_EXIT_NONE
		&& "4: the reacquire frame pressed Cancel");
	/* (5) pointer off screen: D-pad + A types. */
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	assert(r.out.writes == 1 && "5: pointer off, D-pad focus + A types");
	rig_close(&r);
	puts("PASS P sign pointer rule: Done / Cancel keys, Next line, a board line "
		 "act only when rested; blank, arrival and the loss frame do nothing");
}

static void p_discard_pointer(void) {
	for(int split = 0; split < 2; split++) {
		struct sign_rig r;
		int h = split ? 240 : 480;
		rig_open(&r, 0, 0, h, NULL);
		rig_step(&r, IB_GUI_CLICK, false, 0, 0); /* Q: the text is changed */
		rig_ack(&r);
		rig_step(&r, -1, false, 0, 0);
		rig_step(&r, IB_INVENTORY, false, 0, 0);
		struct sign_editor* s = &r.peer.sign;
		assert(s->discard_prompt && s->discard_selected == 0
			&& "changed text asks; the highlight starts on Back");
		/* The prompt's buttons (screen_sign.c sign_discard_button). */
		int px = 640 / 2 - 230, py = split ? 24 : 480 / 2 - 70, ph = split ? 88 : 140;
		struct gutil_button_bounds back = {px + 84, py + ph - (split ? 40 : 60), 140,
			split ? 34 : 40};
		struct gutil_button_bounds discard = back;
		discard.x += 152;
		/* (5) pointer off: a D-pad move and A in ONE frame never discard. */
		rig_step2(&r, IB_GUI_RIGHT, IB_GUI_CLICK, false, 0, 0);
		assert(s->discard_prompt && s->pending_exit == SIGN_EXIT_NONE
			&& "5: D-pad + A in one frame discarded");
		rig_step(&r, IB_GUI_LEFT, false, 0, 0);
		/* (2) pointer arrives on Discard with A in the same frame. */
		rig_step(&r, IB_GUI_CLICK, true, cx(&discard), cy(&discard));
		assert(s->discard_prompt && s->pending_exit == SIGN_EXIT_NONE
			&& "2: arriving on Discard with A discarded");
		rig_step(&r, -1, true, cx(&discard), cy(&discard));
		/* (1) rests on Discard, D-pad to Back, A: nothing is answered. */
		rig_step(&r, IB_GUI_LEFT, true, cx(&discard), cy(&discard));
		assert(s->discard_selected == 0);
		rig_step(&r, -1, true, cx(&discard), cy(&discard));
		rig_step(&r, IB_GUI_CLICK, true, cx(&discard), cy(&discard));
		assert(s->discard_prompt && s->pending_exit == SIGN_EXIT_NONE
			&& s->discard_selected == 1
			&& "1: the D-pad's Back answered / Discard answered unsettled");
		/* (3) over the card but no button, and over the dimmed pane. */
		rig_step(&r, -1, true, px + 20, py + 20);
		rig_step(&r, -1, true, px + 20, py + 20);
		rig_step(&r, IB_GUI_CLICK, true, px + 20, py + 20);
		rig_step(&r, -1, true, 6, 6);
		rig_step(&r, IB_GUI_CLICK, true, 6, 6);
		assert(s->discard_prompt && s->pending_exit == SIGN_EXIT_NONE
			&& "3: A over blank answered the prompt");
		/* (4) highlight on Discard, the pointer is lost with Right + A, then
		 * comes back over Discard with A: nothing; highlight on Back. */
		rig_step(&r, -1, true, cx(&discard), cy(&discard));
		rig_step(&r, -1, true, cx(&discard) + 12, cy(&discard));
		assert(s->discard_selected == 1);
		rig_step2(&r, IB_GUI_CLICK, IB_GUI_RIGHT, false, 0, 0);
		assert(s->discard_prompt && s->discard_selected == 0
			&& s->pending_exit == SIGN_EXIT_NONE
			&& "4: the loss frame did not end on Back");
		rig_step(&r, IB_GUI_CLICK, true, cx(&discard), cy(&discard));
		assert(s->discard_prompt && s->pending_exit == SIGN_EXIT_NONE
			&& "4: the reacquire frame discarded");
		/* settled on Discard, A released then pressed: Discard. */
		rig_step(&r, -1, true, cx(&discard), cy(&discard));
		rig_step(&r, IB_GUI_CLICK, true, cx(&discard), cy(&discard));
		if(s->discard_selected == 1 && s->pending_exit == SIGN_EXIT_NONE) {
			/* the highlight was on Back: that press only moved it (ruling B) */
			rig_step(&r, -1, true, cx(&discard), cy(&discard));
			rig_step(&r, IB_GUI_CLICK, true, cx(&discard), cy(&discard));
		}
		assert(s->pending_exit == SIGN_EXIT_DISCARD && "a settled Discard acts");
		(void)back;
		rig_close(&r);
	}
	/* Return from the prompt = a fresh page: the pointer rested on the Cancel
	 * key before the prompt and is still there after Back; the first frame
	 * back never re-opens the prompt, a settled fresh A does. */
	{
		struct sign_rig r;
		struct gutil_button_bounds c[4];
		rig_open(&r, 0, 0, 480, NULL);
		rig_controls(&r, c);
		rig_step(&r, IB_GUI_CLICK, false, 0, 0); /* Q */
		rig_ack(&r);
		rig_step(&r, -1, true, cx(&c[3]), cy(&c[3]));
		rig_step(&r, -1, true, cx(&c[3]), cy(&c[3]));
		rig_step(&r, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
		assert(r.peer.sign.discard_prompt && "a settled Cancel key asks");
		rig_step(&r, IB_INVENTORY, true, cx(&c[3]), cy(&c[3])); /* Back */
		assert(!r.peer.sign.discard_prompt);
		rig_step(&r, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
		assert(!r.peer.sign.discard_prompt
			&& "the first frame back from the prompt acted on a stale rest");
		rig_step(&r, -1, true, cx(&c[3]), cy(&c[3]));
		rig_step(&r, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
		assert(r.peer.sign.discard_prompt && "settled again, Cancel asks again");
		rig_close(&r);
	}
	puts("PASS P discard prompt: Back is the safe answer; arrival, blank, the "
		 "loss / reacquire frames and D-pad + A in one frame never discard "
		 "(full and split)");
}

/* r20 full editor: the D-pad's way to the next line -- Up to the key-set
 * tabs, Up to the line buttons (Next line; from line 2 on the highlight
 * arrives on Prev line, so Right), A, then back down to the first key. */
static void rig_next_line_full(struct sign_rig* r) {
	for(int k = 0; k < 6 && r->peer.sign.osk.row != 0; k++)
		rig_step(r, IB_GUI_UP, false, 0, 0);
	rig_step(r, IB_GUI_UP, false, 0, 0);
	rig_step(r, IB_GUI_RIGHT, false, 0, 0);
	assert(r->peer.sign.action_target == 1 && "the D-pad did not reach Next line");
	rig_step(r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(r);
	rig_step(r, IB_GUI_DOWN, false, 0, 0);
	rig_step(r, IB_GUI_DOWN, false, 0, 0);
	rig_step(r, IB_GUI_LEFT, false, 0, 0);
	rig_step(r, -1, false, 0, 0);
	assert(r->peer.sign.action_target == 4 && r->peer.sign.osk.row == 1
		&& r->peer.sign.osk.col == 0 && "the D-pad did not come back to the first key");
}

/* ---- L: four 15-character lines ------------------------------------------- */
static void l_limits(void) {
	struct sign_rig r;
	rig_open(&r, 0, 0, 480, NULL);
	static const char want[] = "QQQQQQQQQQQQQQQ";
	assert(strlen(want) == SIGN_BETA_MAX_CHARS);
	for(size_t line = 0; line < SIGN_OSK_LINES; line++) {
		assert(r.peer.sign.osk_line == line);
		unsigned before = r.out.writes;
		for(int k = 0; k < 16; k++) { /* the 16th press is refused */
			rig_step(&r, IB_GUI_CLICK, false, 0, 0);
			rig_ack(&r);
			rig_step(&r, -1, false, 0, 0);
		}
		char got[SIGN_OSK_COLS + 1];
		rig_line(&r, line, got);
		assert(!strcmp(got, want) && "a line holds exactly 15 characters");
		assert(r.out.writes - before == SIGN_BETA_MAX_CHARS
			&& "the 16th character reached the wire");
		if(line + 1 < SIGN_OSK_LINES)
			rig_next_line_full(&r); /* r20: the Next line button */
	}
	assert(r.peer.sign.osk_line == SIGN_OSK_LINES - 1 && "the last line is line 4");
	rig_close(&r);
	puts("PASS L four lines of 15 characters; the 16th is refused and never sent");
}

/* ---- K: -/+ is the line group, and the key set inside the selector --------- */
static void k_keyset_routing(void) {
	/* DESIGN-BUILD 11-22 wave 2 (binding ruling 11-22; bD-astra-sign.png):
	 * the FULL sign editor is on the r20 keyboard. -/+ change the key set
	 * from anywhere ("Tab"); the line changes with Prev line / Next line,
	 * which the D-pad reaches by going Up from the tab row. */
	struct sign_rig r;
	rig_open(&r, 0, 0, 480, NULL);
	struct sign_editor* s = &r.peer.sign;
	rig_step(&r, -1, false, 0, 0);
	assert(s->osk.inline_actions == OSK_INLINE_SIGN
		&& "the editor turns the inline Done | Cancel row on");
	assert((s->osk.kb20 & OSK_SIGN20_ON)
		&& "r20: the full sign editor is not on the r20 keyboard");
	struct menu_composition comp;
	struct menu_rect face, keys;
	screen_sign_test_layout(640, 480, &comp, &face, &keys);
	assert(comp.window.x == 42 && comp.window.y == 24 && comp.window.w == 556
		&& comp.window.h == 332 && "r20 sign: the card is not (42,24,556,332)");
	assert(face.x == 56 && face.y == 70 && face.w == 234 && face.h == 76
		&& "r20 sign: the board is not (56,70,234,76)");
	assert(keys.x == 56 && keys.y == 150 && keys.w == 528 && keys.h == 183
		&& "r20 sign: the keyboard is not the chat frame (56,150,528)");
	static const struct {
		int row, col, x, y, w, h;
	} want[] = {{0, 0, 56, 150, 104, 26}, {0, 1, 164, 150, 104, 26},
				{0, 2, 272, 150, 104, 26}, {1, 0, 56, 182, 50, 34},
				{3, 9, 533, 256, 50, 34},  {4, 4, 56, 297, 62, 36},
				{4, 0, 121, 297, 153, 36}, {4, 1, 277, 297, 132, 36},
				{4, 2, 412, 297, 78, 36},  {4, 3, 493, 297, 90, 36}};
	for(size_t k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
		struct gutil_button_bounds q, chat;
		assert(osk_sign_key_bounds_for(&s->osk, keys.x, keys.y, keys.w, false,
									   want[k].row, want[k].col, &q)
			&& q.x == want[k].x && q.y == want[k].y && q.width == want[k].w
			&& q.height == want[k].h && "r20 sign: a key is off the r20 keyboard");
		/* the same key of the chat composer (case = its column 0) */
		struct osk_state co = {.inline_actions = OSK_INLINE_CHAT};
		int ccol = want[k].row == 4 ? (want[k].col == 4 ? 0 : want[k].col + 1)
									: want[k].col;
		assert(osk_chat_key_bounds_for(&co, 0, want[k].row, ccol, &chat)
			&& chat.x == q.x && chat.y == q.y && chat.width == q.width
			&& chat.height == q.height
			&& "r20 sign: a key is not where the chat keyboard has it");
	}
	{
		struct gutil_button_bounds q;
		assert(osk_sign_row_count_for(&s->osk, 0) == 3
			&& osk_sign_row_count_for(&s->osk, 4) == 5
			&& !osk_sign_key_bounds_for(&s->osk, keys.x, keys.y, keys.w, false,
										0, 3, &q)
			&& "r20 sign: three key-set tabs and a five-key last row");
		char one[2];
		assert(!strcmp(osk_sign_key_label_for(&s->osk, 0, 0, one), "Letters")
			&& !strcmp(osk_sign_key_label_for(&s->osk, 0, 1, one), "Numbers")
			&& !strcmp(osk_sign_key_label_for(&s->osk, 0, 2, one), "Symbols")
			&& !strcmp(osk_sign_key_label_for(&s->osk, 4, 2, one), "Done")
			&& !strcmp(osk_sign_key_label_for(&s->osk, 4, 4, one), "abc"));
	}
	/* -/+ on a key: the key set, one per press, stopping at the ends; never
	 * the line */
	assert(s->osk.page == OSK_PAGE_UPPER && s->osk.row == 1 && s->osk.col == 0);
	rig_step(&r, IB_GUI_PAGE, false, 0, 0);
	assert(s->osk_line == 0 && s->osk.page == OSK_PAGE_NUM
		&& "r20: + on a key did not change the key set");
	rig_step(&r, IB_GUI_PAGE, false, 0, 0);
	rig_step(&r, IB_GUI_PAGE, false, 0, 0);
	assert(s->osk_line == 0 && s->osk.page == OSK_PAGE_SYMBOLS
		&& "+ at the last key set fell through to the line");
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	assert(s->osk_line == 0 && s->osk.page == OSK_PAGE_UPPER
		&& "Letters did not come back in its remembered case");
	assert(s->osk.inline_actions == OSK_INLINE_SIGN && (s->osk.kb20 & OSK_SIGN20_ON));
	/* type one letter, then the case key (first cell of the last row) */
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	char got[SIGN_OSK_COLS + 1];
	rig_line(&r, 0, got);
	assert(!strcmp(got, "Q"));
	for(int k = 0; k < 3; k++)
		rig_step(&r, IB_GUI_DOWN, false, 0, 0);
	assert(s->osk.row == 4 && s->osk.col == 4
		&& "Down from q does not reach the ABC key under it");
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	assert(s->osk.page == OSK_PAGE_LOWER && !(s->osk.kb20 & OSK_SIGN20_UPPER));
	rig_step(&r, IB_GUI_PAGE, false, 0, 0); /* Numbers: no case key there */
	assert(s->osk.page == OSK_PAGE_NUM && !osk_sign_key_enabled_for(&s->osk, 4, 4)
		&& !(s->osk.row == 4 && s->osk.col == 4)
		&& "the highlight stayed on the case key off Letters");
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	assert(s->osk.page == OSK_PAGE_LOWER && "Letters forgot its case");
	/* the D-pad reaches the line buttons above the tabs */
	for(int k = 0; k < 6 && s->osk.row != 0; k++)
		rig_step(&r, IB_GUI_UP, false, 0, 0);
	assert(s->osk.row == 0 && s->action_target == 4);
	rig_step(&r, IB_GUI_UP, false, 0, 0);
	assert(s->action_target == 1 && s->osk.row == 0
		&& "Up from the tab row did not reach Next line (line 1: Prev is grey)");
	unsigned writes = r.out.writes;
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	assert(s->osk_line == 1 && r.out.writes == writes
		&& "A on Next line did not change the line (or typed)");
	rig_step(&r, IB_GUI_LEFT, false, 0, 0);
	assert(s->action_target == 0 && "Left did not move to Prev line");
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	assert(s->osk_line == 0 && s->action_target == 1
		&& "a greyed Prev line kept the highlight");
	/* B deletes from a line button too; the keyboard keeps its place */
	rig_step(&r, IB_GUI_CLICK_ALT, false, 0, 0);
	rig_ack(&r);
	rig_line(&r, 0, got);
	assert(!got[0] && s->action_target == 1 && "B on a line button did not delete");
	rig_step(&r, IB_GUI_DOWN, false, 0, 0);
	assert(s->action_target == 4 && s->osk.row == 0
		&& "Down from a line button did not return to the tab row");
	/* the D-pad reaches the inline Done key; A there is Done */
	for(int k = 0; k < 6 && s->osk.row != 4; k++)
		rig_step(&r, IB_GUI_DOWN, false, 0, 0);
	for(int k = 0; k < 6 && s->osk.col != 2; k++)
		rig_step(&r, IB_GUI_RIGHT, false, 0, 0);
	assert(s->osk.row == 4 && s->osk.col == 2);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	assert(s->pending_exit == SIGN_EXIT_DONE && "A on the Done key is Done");
	rig_close(&r);
	/* A split pane keeps card 16's keyboard and its line group on -/+. */
	rig_open(&r, 1, 240, 240, NULL);
	s = &r.peer.sign;
	rig_step(&r, -1, false, 0, 0);
	assert(!s->osk.kb20 && osk_sign_row_count_for(&s->osk, 0) == 4
		&& osk_sign_row_count_for(&s->osk, 4) == 4
		&& "a split pane's sign keyboard changed");
	rig_step(&r, IB_GUI_PAGE, false, 0, 0);
	assert(s->osk_line == 1 && "split: + on a key is the next line");
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	assert(s->osk_line == 0 && "split: - on a key is the previous line");
	rig_close(&r);
	puts("PASS K r20 full sign: three tabs, -/+ = key set, D-pad line buttons, "
		 "case key, inline Done; split keeps -/+ = line");
}

/* ---- C: cancel / keep / discard / save ------------------------------------- */
static void c_cancel_keep_discard_save(void) {
	struct sign_rig r;
	char got[SIGN_OSK_COLS + 1];
	/* unchanged text leaves at once */
	rig_open(&r, 0, 0, 480, "HOME");
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(!r.peer.sign.discard_prompt && "unchanged text asked");
	rig_idle(&r, 3);
	assert(r.closed && r.out.closes == 1 && !r.out.writes);
	rig_close(&r);
	/* typed then deleted again = unchanged */
	rig_open(&r, 0, 0, 480, "HOME");
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	rig_step(&r, IB_GUI_CLICK_ALT, false, 0, 0); /* B deletes one character */
	rig_ack(&r);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "HOME") && r.out.writes == 2);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(!r.peer.sign.discard_prompt && "reverted text asked");
	rig_idle(&r, 3);
	assert(r.closed && r.out.closes == 1);
	rig_close(&r);
	/* changed: asks; Back keeps the edit */
	rig_open(&r, 0, 0, 480, "HOME");
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(r.peer.sign.discard_prompt && !r.out.closes && "changed text must ask");
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0); /* A on the default answer = Back */
	assert(!r.peer.sign.discard_prompt && !r.closed && !r.out.closes);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "HOMEQ") && "Back keeps the edit");
	/* asks again; Close (1 / X / Y) is Back too */
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(r.peer.sign.discard_prompt);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(!r.peer.sign.discard_prompt && !r.closed);
	/* Discard: restores the opened text through the real transaction, the
	 * restore write is acknowledged BEFORE the close goes out. */
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	rig_step(&r, IB_GUI_RIGHT, false, 0, 0);
	assert(r.peer.sign.discard_selected == 1);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	assert(r.peer.sign.pending_exit == SIGN_EXIT_DISCARD);
	unsigned writes = r.out.writes;
	rig_step(&r, -1, false, 0, 0);
	assert(r.out.writes == writes + 1 && !r.out.closes
		&& "discard: one restore write, no close before its ACK");
	rig_idle(&r, 4);
	assert(r.closed && r.out.closes == 1);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "HOME") && "Discard restores what the sign opened with");
	assert(r.out.order_count >= 2 && r.out.order[r.out.order_count - 1] == 'c'
		&& r.out.order[r.out.order_count - 2] == 's');
	rig_close(&r);
	/* Done (Z / Y / X): saves; every SIGN_SET precedes the one close. */
	rig_open(&r, 0, 0, 480, NULL);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_GUI_QUICK_MOVE, false, 0, 0);
	rig_step(&r, -1, false, 0, 0);
	assert(!r.out.closes && "Done closed before the save was acknowledged");
	rig_idle(&r, 4);
	assert(r.closed && r.out.closes == 1 && r.out.writes == 1);
	assert(r.out.order_count == 2 && !memcmp(r.out.order, "sc", 2));
	rig_line(&r, 0, got);
	assert(!strcmp(got, "Q") && "Done keeps the text");
	rig_close(&r);
	puts("PASS C unchanged / reverted Cancel leaves; changed asks; Back and "
		 "Close keep; Discard restores then closes; Done saves then closes");
}

/* ---- O: two owners --------------------------------------------------------- */
static void o_owners(void) {
	struct sign_rig a, b;
	rig_open(&a, 0, 0, 240, NULL);
	rig_open(&b, 1, 240, 240, NULL);
	struct sign_editor snap = b.peer.sign;
	/* P1 types, moves, changes line and cancels: P2's editor is untouched. */
	rig_step(&a, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&a);
	rig_step(&a, IB_GUI_RIGHT, false, 0, 0);
	rig_step(&a, IB_GUI_PAGE, false, 0, 0);
	rig_step(&a, IB_INVENTORY, false, 0, 0);
	assert(a.out.writes == 1 && a.peer.sign.discard_prompt);
	assert(!memcmp(&snap, &b.peer.sign, sizeof(snap)) && !b.out.writes
		&& "the other pad reached this sign");
	/* a disconnected pad cannot type */
	struct input_player_frame off = {.connected = false};
	off.down[IB_GUI_CLICK] = off.pressed[IB_GUI_CLICK] = true;
	(void)sign_editor_update(&b.peer, 1, &off, 0, 240, 640, 240, .016F,
							 sign_sink_send, &b.out);
	assert(!b.out.writes);
	/* (6) P2's pointer in P1's pane (absolute rows 0..239) is not P2's: A on
	 * "Cancel" up there does nothing in P2's editor; in its own pane it does. */
	struct gutil_button_bounds c[4];
	rig_controls(&b, c);
	struct input_player_frame f = {.connected = true,
								   .category = INPUT_CAT_NUNCHUK,
								   .pointer_valid = true,
								   .pointer_x = cx(&c[3]),
								   .pointer_y = cy(&c[3])}; /* P1's pane */
	for(int k = 0; k < 3; k++) {
		f.down[IB_GUI_CLICK] = f.pressed[IB_GUI_CLICK] = k == 2;
		(void)sign_editor_update(&b.peer, 1, &f, 0, 240, 640, 240, .016F,
								 sign_sink_send, &b.out);
	}
	/* (that pointer is "off screen" for P2, so the A went to P2's D-pad key) */
	assert(b.peer.sign.pending_exit == SIGN_EXIT_NONE && !b.out.closes
		&& !b.peer.sign.discard_prompt
		&& "6: a pointer in the other pane pressed this pane's Cancel");
	rig_step(&b, -1, true, cx(&c[3]), cy(&c[3]));
	rig_step(&b, -1, true, cx(&c[3]), cy(&c[3]));
	rig_step(&b, IB_GUI_CLICK, true, cx(&c[3]), cy(&c[3]));
	assert((b.peer.sign.pending_exit == SIGN_EXIT_CANCEL
			|| b.peer.sign.discard_prompt)
		&& "6: the owner's own pane-local pointer works");
	rig_close(&a);
	rig_close(&b);
	puts("PASS O two owners: the other pad cannot type, move or close; a "
		 "pointer in the other pane acts on nothing");
}

/* ---- S: the online composer ------------------------------------------------ */
static void chat_step2(int b, int b2, bool ptr, float x, float y) {
	memset(drv_down, 0, sizeof(drv_down));
	memset(drv_edge, 0, sizeof(drv_edge));
	if(b >= 0) drv_down[b] = drv_edge[b] = true;
	if(b2 >= 0) drv_down[b2] = drv_edge[b2] = true;
	drv_ptr = ptr, drv_x = x, drv_y = y;
	screen_chat.update(&screen_chat, .016F);
}
static void chat_step(int b, bool ptr, float x, float y) {
	chat_step2(b, -1, ptr, x, y);
}
static struct chat_composer* chat_open(void) {
	drv = true;
	gstate.remote_session = true;
	memset(drv_down, 0, sizeof(drv_down));
	memset(drv_edge, 0, sizeof(drv_edge));
	drv_ptr = false;
	screen_chat.reset(&screen_chat, 640, 480);
	screen_chat_test_enqueue_reset();
	/* one neutral frame: the composer ignores every button until it has
	 * seen it released (the press that opened chat never types) */
	screen_chat.update(&screen_chat, .016F);
	return &gstate.players[0].chat;
}
static void chat_done(void) {
	drv = false;
	gstate.remote_session = false;
}
static void s_chat_pointer(void) {
	struct gutil_button_bounds send, cancel;
	screen_chat_test_hints(640, 480, NULL, &send, &cancel, NULL, NULL);
	assert(send.width > 0 && cancel.width > 0 && "Send / Cancel have rectangles");
	/* (2) arriving on Send with A in the same frame sends nothing. */
	struct chat_composer* c = chat_open();
	push("hi");
	typing = true;
	chat_step(-1, false, 0, 0);
	typing = false;
	assert(!strcmp(c->buf, "hi"));
	chat_step(-1, true, 8, 8);
	chat_step(IB_GUI_CLICK, true, cx(&send), cy(&send));
	assert(!c->closed && screen_chat_test_enqueue_count() == 0
		&& "2: arriving on Send with A in the same frame sent");
	/* (2) the same for Cancel: the draft survives. */
	chat_step(-1, true, 8, 8);
	chat_step(IB_GUI_CLICK, true, cx(&cancel), cy(&cancel));
	assert(!c->closed && !strcmp(c->buf, "hi")
		&& "2: arriving on Cancel with A in the same frame discarded the draft");
	/* (3) blank panel, the hint strip, the history band. */
	const float blank[][2] = {{8, 8}, {320, 440}, {300, 40}, {50, 100}};
	for(unsigned k = 0; k < sizeof(blank) / sizeof(blank[0]); k++) {
		chat_step(-1, true, blank[k][0], blank[k][1]);
		chat_step(-1, true, blank[k][0], blank[k][1]);
		chat_step(IB_GUI_CLICK, true, blank[k][0], blank[k][1]);
		assert(!c->closed && !strcmp(c->buf, "hi")
			&& screen_chat_test_enqueue_count() == 0 && "3: A over blank acted");
	}
	/* (1) rests on Cancel, the D-pad moves the highlight, A: the D-pad's key
	 * is not typed. (The rested Cancel may act -- it is the pointer's.) */
	chat_step(-1, true, cx(&send), cy(&send));
	chat_step(-1, true, cx(&send), cy(&send));
	chat_step(IB_GUI_UP, true, cx(&send), cy(&send));
	assert(c->osk.row != OSK_CHAT_ROW_UTILITY);
	/* (4) lost with a D-pad press + A, back over Send with A: nothing. */
	chat_step2(IB_GUI_CLICK, IB_GUI_LEFT, false, 0, 0);
	assert(!strcmp(c->buf, "hi") && "4: the loss frame typed");
	chat_step(IB_GUI_CLICK, true, cx(&send), cy(&send));
	assert(!c->closed && screen_chat_test_enqueue_count() == 0
		&& "4: the reacquire frame sent");
	/* settled on Send, a fresh A: exactly one send. */
	chat_step(-1, true, cx(&send), cy(&send));
	chat_step(IB_GUI_CLICK, true, cx(&send), cy(&send));
	assert(c->closed && screen_chat_test_enqueue_count() == 1
		&& "a settled Send key sends once");
	chat_done();
	/* settled on Cancel: closes, sends nothing. */
	c = chat_open();
	push("x");
	typing = true;
	chat_step(-1, false, 0, 0);
	typing = false;
	chat_step(-1, true, cx(&cancel), cy(&cancel));
	chat_step(-1, true, cx(&cancel), cy(&cancel));
	chat_step(IB_GUI_CLICK, true, cx(&cancel), cy(&cancel));
	assert(c->closed && screen_chat_test_enqueue_count() == 0);
	chat_done();
	puts("PASS S chat pointer rule: the Send / Cancel keys act only when "
		 "rested; arrival, blank and the loss / reacquire frames do nothing");
}
static void s_chat_rules(void) {
	/* the open-chat hotbar guard (decision item 3) is the model's, unchanged */
	assert(chat_open_gate(true, false, false));
	assert(!chat_open_gate(true, true, false) && !chat_open_gate(true, false, true)
		&& !chat_open_gate(false, false, false));
	struct chat_composer* c = chat_open();
	assert(c->osk.inline_actions == OSK_INLINE_CHAT
		&& "the composer turns card 03's inline Send | Cancel row on");
	assert(c->osk.page == OSK_PAGE_LOWER && c->osk.row == 1 && c->osk.col == 0
		&& "the composer still opens on lowercase q");
	/* 100-character cap (Beta GuiChat): the 101st is refused */
	char big[140];
	memset(big, 'a', 120);
	big[120] = 0;
	push(big);
	typing = true;
	chat_step(-1, false, 0, 0);
	typing = false;
	assert(strlen(c->buf) == CHAT_COMPOSER_CAP && CHAT_COMPOSER_CAP == 100);
	/* a refused send keeps the draft and the screen */
	screen_chat_test_refuse_sends(1);
	chat_step(IB_GUI_QUICK_MOVE, false, 0, 0);
	assert(!c->closed && c->retry_armed && strlen(c->buf) == 100
		&& screen_chat_test_enqueue_count() == 0 && "a refused send lost the draft");
	/* Send (Z / Y / X): exactly one */
	chat_step(-1, false, 0, 0);
	chat_step(IB_GUI_QUICK_MOVE, false, 0, 0);
	assert(c->closed && screen_chat_test_enqueue_count() == 1);
	chat_done();
	/* held Send cannot send twice; the D-pad reaches the Send key */
	c = chat_open();
	chat_step(IB_GUI_CLICK, false, 0, 0); /* q */
	chat_step(-1, false, 0, 0);
	assert(!strcmp(c->buf, "q"));
	for(int k = 0; k < 3; k++) {
		chat_step(IB_GUI_DOWN, false, 0, 0);
		chat_step(-1, false, 0, 0);
	}
	assert(c->osk.row == OSK_CHAT_ROW_UTILITY);
	for(int k = 0; k < 6 && c->osk.col != OSK_CHAT_UTIL_SEND; k++) {
		chat_step(IB_GUI_RIGHT, false, 0, 0);
		chat_step(-1, false, 0, 0);
	}
	assert(c->osk.col == OSK_CHAT_UTIL_SEND && "the D-pad reaches the Send key");
	chat_step(IB_GUI_CLICK, false, 0, 0);
	assert(c->closed && screen_chat_test_enqueue_count() == 1
		&& "A on the Send key sends exactly once");
	chat_done();
	/* Cancel: nothing sent, no question */
	c = chat_open();
	chat_step(IB_GUI_CLICK, false, 0, 0);
	chat_step(-1, false, 0, 0);
	chat_step(IB_INVENTORY, false, 0, 0);
	assert(c->closed && screen_chat_test_enqueue_count() == 0);
	chat_done();
	/* an empty (or all-space) draft sends nothing */
	c = chat_open();
	push("   ");
	typing = true;
	chat_step(-1, false, 0, 0);
	typing = false;
	chat_step(IB_GUI_QUICK_MOVE, false, 0, 0);
	assert(c->closed && screen_chat_test_enqueue_count() == 0);
	chat_done();
	puts("PASS S chat rules: open gate, 100-character cap, one send per Send, "
		 "none on Cancel / empty, a refused send keeps the draft");
}

/* ---- D: card 03's shared keyboard geometry is unchanged (round 3) ---------- */
/* Round 3 added ONE keyboard size (the 19-px split sign size, removed again
 * with option B, 2026-11-22: no caller). Every
 * rectangle the two card-03 sizes hand out -- osk_kb_* for FULL and COMPACT
 * frames, the sign profile with and without the inline cells -- is folded
 * into one FNV-1a digest, pinned to the value this same function printed on
 * the round-2 widget (34c3471aa, before the size existed). */
static uint32_t dg;
static void dg_int(int v) {
	for(int k = 0; k < 4; k++) dg = (dg ^ ((uint32_t)v >> (8 * k) & 0xFF)) * 16777619u;
}
static void dg_rect(bool ok, const struct gutil_button_bounds* q) {
	dg_int(ok);
	if(ok) dg_int(q->x), dg_int(q->y), dg_int(q->width), dg_int(q->height);
}
#define OLD_GEOMETRY_DIGEST 0xbe0dc59bu
static void d_old_geometry_digest(void) {
	static const int frames[][3] = {{0, 0, 528}, {44, 180, 552}, {56, 204, 528},
		{266, 12, 330}, {266, 24, 330}, {7, 300, 400}, {100, 50, 640}};
	dg = 2166136261u;
	for(int size = OSK_KB_FULL; size <= OSK_KB_COMPACT; size++) {
		dg_int(osk_kb_height(size));
		for(size_t k = 0; k < sizeof(frames) / sizeof(frames[0]); k++) {
			struct osk_kb_frame f = {frames[k][0], frames[k][1], frames[k][2], size};
			struct gutil_button_bounds q;
			int gx, gw;
			osk_kb_grid_box(&f, &gx, &gw);
			dg_int(gx), dg_int(gw);
			for(int band = -1; band <= 4; band++)
				for(int c0 = 0; c0 < 10; c0++)
					for(int c1 = c0; c1 < 10; c1++)
						dg_rect(osk_kb_span_bounds(&f, band, c0, c1, &q), &q);
			for(int t = -1; t <= OSK_KB_TABS_MAX; t++)
				dg_rect(osk_kb_tab_bounds(&f, t, &q), &q);
			for(int side = 0; side < 2; side++)
				dg_rect(osk_kb_action_bounds(&f, side, &q), &q);
			for(int wc = 0; wc < 2; wc++)
				for(int cell = 0; cell < OSK_KB_CELL_COUNT; cell++)
					dg_rect(osk_kb_inline_bounds(&f, wc, cell, &q), &q);
			/* the sign profile on the same frame, plain and inline */
			for(int inl = 0; inl < 3; inl++) {
				struct osk_state o = {.inline_actions = inl, .page = OSK_PAGE_UPPER};
				for(int row = -1; row <= 5; row++)
					for(int col = -1; col <= 10; col++) {
						dg_rect(osk_sign_key_bounds_for(&o, f.x, f.y, f.w,
							size == OSK_KB_COMPACT, row, col, &q), &q);
						if(!inl)
							dg_rect(osk_sign_key_bounds(f.x, f.y, f.w,
								size == OSK_KB_COMPACT, row, col, &q), &q);
					}
			}
		}
	}
	if(dg != OLD_GEOMETRY_DIGEST) {
		fprintf(stderr, "old keyboard geometry digest 0x%08x, pinned 0x%08x\n",
				(unsigned)dg, (unsigned)OLD_GEOMETRY_DIGEST);
		assert(0 && "the FULL / COMPACT keyboard geometry changed");
	}
	puts("PASS D FULL and COMPACT keyboard geometry (osk_kb_*, sign profile "
		 "plain and inline) digest unchanged from round 2");
}

/* ---- G: geometry ----------------------------------------------------------- */
/* The contract's rectangles (card 16 contract, "no drawn or hit rect
 * intersects screen_ingame_hud_layout hearts or hotbar"): the pane's WHOLE
 * survival block -- hearts + armour + air, rows 345..380 of 480, pane rows
 * 113..148 of 240 -- and the hotbar with its selector overhang. Round 1
 * measured only the hearts row a menu draws; R-UI16a restored the block. */
#define HUD_BAND_FULL 345
#define HUD_BAND_SPLIT 113
#define SAFE_TOP 24
static void hud_rects(int w, int h, struct gutil_button_bounds* hotbar,
					  struct gutil_button_bounds* hearts) {
	struct screen_ingame_hud_layout hud;
	screen_ingame_hud_layout(w, h, &hud);
	*hotbar = hud.hotbar;
	*hearts = hud.hearts;
	assert(hud.hearts.y == (h >= 480 ? HUD_BAND_FULL : HUD_BAND_SPLIT)
		&& hud.hearts.y + hud.hearts.height <= hud.hotbar.y + GFX_GUI_SCALE);
}
/* Clear of the HUD = ends ABOVE the survival block (y + height <= 345 / 113),
 * which is stronger than "does not intersect" and is what the ruling says. */
static void clear_of_hud(const struct gutil_button_bounds* r, int w, int h,
						 const char* what) {
	struct gutil_button_bounds hotbar, hearts;
	hud_rects(w, h, &hotbar, &hearts);
	if(overlap(r, &hotbar) || overlap(r, &hearts)
	   || (r->width > 0 && r->height > 0 && r->y + r->height > hearts.y)) {
		fprintf(stderr, "%s (%d,%d %dx%d) covers the HUD of a %dx%d pane\n",
				what, r->x, r->y, r->width, r->height, w, h);
		assert(0 && "a menu rectangle covers the hearts or the hotbar");
	}
}
/* DESIGN-BUILD 11-22 (binding ruling 11-22: the r20 pictures are the build
 * targets): the r20 full-screen boxes end at rows 353..357 -- above the HEARTS
 * row (363) and the hotbar, the HUD the r20 renderer checks against -- which
 * is inside the survival block's air-bubble row (345..362). The owner's
 * hearts, armour and hotbar are never covered, and the menu HUD draws no air
 * bubbles (hud_menu_draw_hotbar, SOL-REVIEW item 4), so those rows are empty
 * while a menu is up. This is the rule for the r20 chat composer; the sign
 * editor keeps clear_of_hud. */
static void clear_of_hearts_r20(const struct gutil_button_bounds* r, int w,
								int h, const char* what) {
	struct gutil_button_bounds hotbar, hearts;
	hud_rects(w, h, &hotbar, &hearts);
	int hearts_row = hearts.y + hearts.height - 9 * GFX_GUI_SCALE; /* 363 */
	if(overlap(r, &hotbar)
	   || (r->width > 0 && r->height > 0 && r->y + r->height > hearts_row)) {
		fprintf(stderr, "%s (%d,%d %dx%d) covers the hearts or the hotbar of "
				"a %dx%d pane\n", what, r->x, r->y, r->width, r->height, w, h);
		assert(0 && "an r20 box covers the hearts row or the hotbar");
	}
}
/* The split editor's own rule on top (lead ruling R-UI16a 3: the safe area
 * beats the picture): pane y >= 24 and clear of the HUD. */
static void in_split_window(const struct gutil_button_bounds* r, int h,
							const char* what) {
	clear_of_hud(r, 640, h, what);
	if(r->width > 0 && r->height > 0 && r->y < SAFE_TOP) {
		fprintf(stderr, "%s (%d,%d %dx%d) starts above the safe area\n", what,
				r->x, r->y, r->width, r->height);
		assert(0 && "a menu rectangle starts above pane y 24");
	}
}
/* The split sign editor's rows (maintainer ruling 2026-11-22, option B):
 * pane rows 24..151 -- inside the safe top, ending with the light box, well
 * above the hint row (196..223). The pane's hearts and hotbar are NOT drawn
 * while a split menu is open (maintainer 2026-11-20 late; pinned in G: no
 * hotbar quad, no icons.png quad), so the rows the survival block has in
 * play (113..) are free for the box. */
#define SPLIT_SIGN_BOTTOM 152
static void in_split_sign(const struct gutil_button_bounds* r, const char* what) {
	if(r->width > 0 && r->height > 0
	   && (r->y < SAFE_TOP || r->y + r->height > SPLIT_SIGN_BOTTOM)) {
		fprintf(stderr, "%s (%d,%d %dx%d) leaves pane rows 24..151\n", what, r->x,
				r->y, r->width, r->height);
		assert(0 && "a split sign rectangle leaves pane rows 24..151");
	}
}
/* The sign editor's rule per layout. Split: option B's rows (above). Full
 * (DESIGN-BUILD 11-22 wave 2): the r20 rule -- inside the safe top, above the
 * hearts row 363 and the hotbar (a menu HUD draws no air row; lane-2 NOTES
 * 2). */
static void sign_clear(const struct gutil_button_bounds* r, int h,
					   const char* what) {
	if(h < 480) {
		in_split_sign(r, what);
		return;
	}
	clear_of_hearts_r20(r, 640, h, what);
	assert(!(r->width > 0 && r->height > 0 && r->y < SAFE_TOP)
		&& "a full sign rectangle starts above y 24");
}
static struct entity hud_body; /* only ever null-checked by the menu HUD */
static void g_geometry(void) {
	bool creative = gstate.config_creative;
	gstate.config_creative = true; /* hotbar only: no body state is read */
	for(int split = 0; split < 2; split++) {
		int h = split ? 240 : 480;
		struct sign_rig r;
		rig_open(&r, split, 0, h, NULL);
		rig_step(&r, -1, false, 0, 0); /* the layout's keyboard (r20 full) */
		struct window_container inv;
		assert(windowc_create(&inv, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		r.peer.windows[WINDOWC_INVENTORY] = &inv;
		r.peer.local_player = &hud_body;
		struct input_player_frame f = {.connected = true,
									   .category = INPUT_CAT_NUNCHUK};
		for(int b = 0; b < IB_COUNT; b++) f.glyphs[b] = b + 1;
		struct gutil_button_bounds hotbar, hearts, c[4];
		hud_rects(640, h, &hotbar, &hearts);
		struct menu_composition comp;
		struct menu_rect face, keys;
		/* the layout itself (pure): card, board, keyboard, the four targets */
		screen_sign_test_layout(640, h, &comp, &face, &keys);
		struct gutil_button_bounds win = {comp.window.x, comp.window.y,
			comp.window.w, comp.window.h};
		struct gutil_button_bounds board = {face.x, face.y, face.w, face.h};
		struct gutil_button_bounds kb = {keys.x, keys.y, keys.w, keys.h};
		sign_clear(&win, h, "sign box");
		sign_clear(&board, h, "sign board");
		sign_clear(&kb, h, "sign keyboard");
		if(split && win.y + win.height - 1 != 151) {
			fprintf(stderr, "split sign editor on pane rows %d..%d, ruled 24..151 "
					"(option B, 2026-11-22)\n", win.y, win.y + win.height - 1);
			assert(0 && "the split sign editor is not on pane rows 24..151");
		}
		assert(win.y == 24 && win.y + win.height - 1 == (split ? 151 : 355)
			&& "sign box rows 24..355 full (r20), pane rows 24..151 split");
		assert(win.x >= 32 && win.x + win.width <= 608 && "inside the safe area");
		assert(kb.height == (split ? 116 : 183));
		if(split)
			assert(kb.x == 262 && kb.y == 30 && kb.width == 330
				&& kb.y + kb.height - 1 == 145
				&& "split keyboard: 26-px rows on pane rows 30..145 (option B)");
		if(split) {
			/* the board (four 18-px lines) and the count / notice strip */
			assert(board.y == 24 && board.height == 72 && board.x == 44
				&& board.width == 208);
			struct gutil_button_bounds strip = {comp.header.x, comp.header.y,
				comp.header.w, comp.header.h};
			in_split_window(&strip, h, "sign count strip");
			assert(strip.y == board.y + board.height && strip.height == 16);
		} else {
			assert(kb.y == 150 && board.y + board.height <= kb.y
				&& kb.y + kb.height + 23 == win.y + win.height
				&& "full keyboard rows 150..332 (the r20 chat frame), 23 px "
				   "above the card's edge as in the r20 keyboard box");
		}
		screen_sign_test_controls(split, &f, 640, h, c);
		for(int k = 0; k < 4; k++) {
			sign_clear(&c[k], h, "sign control");
		}
		assert((c[0].width > 0) == !split && "Prev / Next line buttons: full only");
		/* every key of THIS keyboard: inside the box, clear of the HUD */
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 10; col++) {
				struct gutil_button_bounds q;
				if(!osk_sign_key_bounds_for(&r.peer.sign.osk, keys.x, keys.y,
											keys.w, split, row, col, &q))
					continue;
				sign_clear(&q, h, "sign key");
				assert(q.y >= kb.y && q.y + q.height <= kb.y + kb.height);
			}
		/* ONE bottom row: Space | Backspace | Done | Cancel (no separate row) */
		struct gutil_button_bounds space, back;
		assert(osk_sign_key_bounds_for(&r.peer.sign.osk, keys.x, keys.y, keys.w,
									   split, 4, 0, &space));
		assert(osk_sign_key_bounds_for(&r.peer.sign.osk, keys.x, keys.y, keys.w,
									   split, 4, 1, &back));
		assert(space.y == c[2].y && back.y == c[2].y && c[3].y == c[2].y
			&& space.x < back.x && back.x < c[2].x && c[2].x < c[3].x
			&& "Done / Cancel sit in the Space / Backspace row");
		/* render: draw == hit for the inline keys and the line buttons; the
		 * hint row is the game's strip; ONE HUD draw, no hotbar highlight. */
		quad_count = hint_label_count = 0;
		sign_editor_render(&r.peer, split, &f, 640, h);
		assert(drawn(&c[2]) && drawn(&c[3]) && drawn(&space) && drawn(&back)
			&& "an inline key is not drawn where it is hit");
		if(!split) assert(drawn(&c[0]) && drawn(&c[1]));
		assert(hint_strip.y == (split ? 196 : 428) && hint_strip.height == 28
			&& "the hint row is the game's strip (428..455 / pane 196..223)");
		/* full (r20, bD-astra-sign.png): -/+ are "Tab"; a pane keeps "Line" */
		assert(hint_has("Type") && hint_has(split ? "Line" : "Tab")
			&& !hint_has(split ? "Tab" : "Line") && hint_has("Done")
			&& hint_has("Cancel") && hint_has("Move") == !split
			&& hint_label_count <= (split ? 4 : 5));
		int bars = 0, selectors = 0;
		for(int k = 0; k < quad_count; k++) {
			bars += quads[k].width == 182 * GFX_GUI_SCALE
				&& quads[k].height == 22 * GFX_GUI_SCALE && quad_tx[k] == 0
				&& quad_ty[k] == 0;
			selectors += quads[k].width == 24 * GFX_GUI_SCALE
				&& quads[k].height == 24 * GFX_GUI_SCALE && quad_ty[k] == 22;
			/* full: nothing else is drawn over the bar or the survival block.
			 * split: everything above the hint row (board, strip, the light
			 * box, the keys) is on pane rows 24..151; the pane's own hearts
			 * and hotbar are not drawn at all (bars / icons below). */
			bool is_bar = quads[k].y >= hotbar.y
				&& quads[k].y + quads[k].height <= hotbar.y + hotbar.height;
			if(split && quads[k].width > 0 && quads[k].height > 0
			   && quads[k].y < hint_strip.y
			   && (quads[k].y < SAFE_TOP
				   || quads[k].y + quads[k].height > SPLIT_SIGN_BOTTOM)) {
				fprintf(stderr, "quad %d (%d,%d %dx%d) leaves pane rows 24..151\n",
						k, quads[k].x, quads[k].y, quads[k].width, quads[k].height);
				assert(0 && "the split sign editor draws outside rows 24..151");
			}
			/* full: the r20 card ends at row 355, above the hearts row (363) */
			struct gutil_button_bounds hearts_row = hearts;
			if(!split) {
				hearts_row.y = hearts.y + hearts.height - 9 * GFX_GUI_SCALE;
				hearts_row.height = 9 * GFX_GUI_SCALE;
			}
			if(!split && !is_bar
			   && (overlap(&quads[k], &hotbar) || overlap(&quads[k], &hearts_row))) {
				fprintf(stderr, "quad %d (%d,%d %dx%d) over the HUD, h=%d\n", k,
						quads[k].x, quads[k].y, quads[k].width, quads[k].height, h);
				assert(0 && "the sign editor paints over the hearts / hotbar");
			}
		}
		/* SPLITMENU-HUD (maintainer 2026-11-20 late, "in split they should only
		 * hide in menus"): the split editor shows no hotbar / hearts; full
		 * screen keeps exactly one. */
		assert(bars == (split ? 0 : 1) && "the owner's hotbar: once full screen, none in a split pane");
		assert(selectors == 0 && "no highlight / held-slot frame on the hotbar");
		/* SPLITMENU-HUD r2: the same editor in SURVIVAL (the geometry above
		 * runs creative, which draws no hearts at all): no icons.png quad
		 * (hearts) in a split pane; full screen draws them, so the counter
		 * is not vacuous. */
		gstate.config_creative = false;
		hud_body.health = 160;
		quad_count = hint_label_count = icon_quad_count = 0;
		sign_editor_render(&r.peer, split, &f, 640, h);
		printf("  sign editor %s, survival: %d icons.png quads\n",
			   split ? "split" : "full", icon_quad_count);
		assert((split ? icon_quad_count == 0 : icon_quad_count > 0)
			&& "split sign editor: no hearts; full screen: hearts kept");
		gstate.config_creative = true;
		hud_body.health = 0;
		/* -/+ reads Tab inside the key-set selector */
		r.peer.sign.osk.row = 0;
		quad_count = hint_label_count = 0;
		sign_editor_render(&r.peer, split, &f, 640, h);
		assert(hint_has("Tab") && !hint_has("Line"));
		r.peer.sign.osk.row = 1;
		/* the discard prompt: same ONE HUD draw, the pane dim under it, the
		 * panel and its buttons clear of the HUD */
		rig_step(&r, IB_GUI_CLICK, false, 0, 0);
		rig_ack(&r);
		rig_step(&r, -1, false, 0, 0);
		rig_step(&r, IB_INVENTORY, false, 0, 0);
		assert(r.peer.sign.discard_prompt);
		quad_count = hint_label_count = 0;
		sign_editor_render(&r.peer, split, &f, 640, h);
		bars = selectors = 0;
		int dim = -1, bar_at = -1;
		for(int k = 0; k < quad_count; k++) {
			if(quads[k].width == 640 && quads[k].height == h && quad_ty[k] < 0)
				dim = k;
			if(quads[k].width == 182 * GFX_GUI_SCALE
			   && quads[k].height == 22 * GFX_GUI_SCALE && quad_tx[k] == 0
			   && quad_ty[k] == 0)
				bars++, bar_at = k;
			selectors += quads[k].width == 24 * GFX_GUI_SCALE
				&& quads[k].height == 24 * GFX_GUI_SCALE && quad_ty[k] == 22;
		}
		assert(bars == (split ? 0 : 1) && selectors == 0 && dim >= 0 && (split || bar_at > dim)
			&& "prompt: one HUD draw full screen (none split), after (above) the dim");
		assert(hint_has("Back") && !hint_has("Done"));
		int px = 640 / 2 - 230, py = split ? 24 : 480 / 2 - 70, ph = split ? 88 : 140;
		struct gutil_button_bounds panel = {px, py, 460, ph};
		in_split_window(&panel, h, "discard prompt");
		assert(card_drawn(&panel) && "the prompt card is not drawn on its ruled rows");
		for(int k = 0; k < 2; k++) {
			struct gutil_button_bounds b = {px + 84 + k * 152,
				py + ph - (split ? 40 : 60), 140, split ? 34 : 40};
			in_split_window(&b, h, "discard button");
			assert(drawn(&b) && b.y + b.height <= py + ph
				&& "a prompt button is not drawn where it is hit");
		}
		r.peer.windows[WINDOWC_INVENTORY] = NULL;
		r.peer.local_player = NULL;
		windowc_destroy(&inv);
		rig_close(&r);
	}
	/* the online composer (full screen; chat is player 1's, never split) */
	{
		struct menu_composition comp;
		struct menu_rect input, keys;
		int lines = 0;
		gstate.players[0].chat.osk.page = OSK_PAGE_LOWER;
		screen_chat_test_layout(640, 480, &comp, &input, &keys, &lines);
		struct gutil_button_bounds win = {comp.window.x, comp.window.y,
			comp.window.w, comp.window.h};
		struct gutil_button_bounds kb = {keys.x, keys.y, keys.w, keys.h};
		struct gutil_button_bounds in = {input.x, input.y, input.w, input.h};
		clear_of_hearts_r20(&win, 640, 480, "chat box");
		assert(win.y == 58 && win.y + win.height - 1 == 355
			&& "r20 typing box rows 58..355");
		clear_of_hud(&kb, 640, 480, "chat keyboard");
		assert(kb.y == 150 && kb.y + kb.height == 333
			&& "r20 keys rows 150..332, above the survival block");
		assert(win.x >= 32 && win.x + win.width <= 608);
		assert(lines == 1 && "one chat line above the r20 box");
		assert(in.y >= win.y && kb.y >= in.y + in.height
			&& kb.y + kb.height <= win.y + win.height);
		struct gutil_button_bounds send, cancel;
		screen_chat_test_hints(640, 480, NULL, &send, &cancel, NULL, NULL);
		clear_of_hud(&send, 640, 480, "Send key");
		clear_of_hud(&cancel, 640, 480, "Cancel key");
		assert(send.y + send.height == kb.y + kb.height && cancel.y == send.y
			&& send.x < cancel.x && cancel.x + cancel.width <= kb.x + kb.width
			&& "Send / Cancel end the keyboard's ONE bottom row");
		/* render: Send / Cancel drawn where they are hit; one HUD draw */
		struct chat_composer* c = chat_open();
		struct window_container inv;
		assert(windowc_create(&inv, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
		struct window_container* old_inv = gstate.players[0].windows[WINDOWC_INVENTORY];
		struct entity* old_body = gstate.players[0].local_player;
		gstate.players[0].windows[WINDOWC_INVENTORY] = &inv;
		gstate.players[0].local_player = &hud_body;
		prompt_owner = (struct input_player_frame) {.connected = true,
			.category = INPUT_CAT_NUNCHUK};
		for(int b = 0; b < IB_COUNT; b++) prompt_owner.glyphs[b] = b + 1;
		quad_count = hint_label_count = 0;
		screen_chat.render2D(&screen_chat, 640, 480);
		assert(drawn(&send) && drawn(&cancel)
			&& "a chat inline key is not drawn where it is hit");
		struct gutil_button_bounds hotbar, hearts;
		hud_rects(640, 480, &hotbar, &hearts);
		/* r20: the world is dimmed behind the composer (ONE full-raster quad,
		 * drawn before the HUD so the hearts and the hotbar stay bright),
		 * and the box may end inside the air-bubble row but never on the
		 * hearts row (363..380) or the hotbar. */
		struct gutil_button_bounds hearts_row = {hearts.x,
			hearts.y + hearts.height - 9 * GFX_GUI_SCALE, hearts.width,
			9 * GFX_GUI_SCALE};
		int bars = 0, selectors = 0, dims = 0, dim_at = -1, bar_at = -1;
		for(int k = 0; k < quad_count; k++) {
			bool bar = quads[k].width == 182 * GFX_GUI_SCALE
				&& quads[k].height == 22 * GFX_GUI_SCALE && quad_tx[k] == 0
				&& quad_ty[k] == 0;
			bars += bar;
			if(bar) bar_at = k;
			selectors += quads[k].width == 24 * GFX_GUI_SCALE
				&& quads[k].height == 24 * GFX_GUI_SCALE && quad_ty[k] == 22;
			bool is_bar = quads[k].y >= hotbar.y
				&& quads[k].y + quads[k].height <= hotbar.y + hotbar.height;
			if(quads[k].x == 0 && quads[k].y == 0 && quads[k].width == 640
			   && quads[k].height == 480) {
				dims++, dim_at = k;
				continue;
			}
			if(!is_bar && (overlap(&quads[k], &hotbar) || overlap(&quads[k], &hearts_row))) {
				fprintf(stderr, "chat quad %d (%d,%d %dx%d) over the HUD\n", k,
						quads[k].x, quads[k].y, quads[k].width, quads[k].height);
				assert(0 && "the composer paints over the hearts / hotbar");
			}
		}
		assert(bars == 1 && selectors == 0
			&& "composer: one hotbar draw, no highlight on it");
		assert(dims == 1 && dim_at < bar_at
			&& "r20 composer: one dim, under the hearts and the hotbar");
		assert(hint_strip.y == 428 && hint_has("Move") && hint_has("Type")
			&& hint_has("Tab") && hint_has("Send") && hint_has("Cancel")
			&& hint_label_count == 5);
		(void)c;
		gstate.players[0].windows[WINDOWC_INVENTORY] = old_inv;
		gstate.players[0].local_player = old_body;
		windowc_destroy(&inv);
		chat_done();
	}
	gstate.config_creative = creative;
	puts("PASS G sign box 24..355 / pane 24..151, r20 composer 58..355, prompt and "
		 "every full-screen key end above the hearts row and inside the safe "
		 "area; split sign: light box + 26-px keys on pane rows 24..151, no "
		 "hearts / hotbar drawn in the pane; "
		 "inline keys drawn == hit; one HUD draw full screen, no hotbar "
		 "highlight; hint row in the game's strip");
}

/* ---- T: the split sign editor, option B ------------------------------------ */
/* Maintainer ruling 2026-11-22 (lane-2 NOTES 40, option B): today's split
 * keyboard -- key sets ABC / abc / 123 / #+= in the side column, last row
 * Space | Backspace | Done | Cancel -- at card 03's 26-px COMPACT rows, inside
 * ONE light kit box on pane rows 24..151, the board shown as before. The
 * pane's hearts and hotbar are hidden in split menus (2026-11-20 late), which
 * frees the rows the 19-px keys of 2026-11-20 had to stay above.
 * Driven through the SHIPPING editor: 640 and 802 wide, player 1's and
 * player 2's pane, every pad family. */
void gutil_test_set_font_widths(const uint8_t widths[256]);
static bool load_font(const char* rel, uint8_t widths[256]) {
	char path[160];
	FILE* probe = NULL;
	static const char* const roots[] = {"", "../", "../../"};
	for(int k = 0; k < 3 && !probe; k++) {
		snprintf(path, sizeof(path), "%s%s", roots[k], rel);
		probe = fopen(path, "rb");
	}
	if(!probe) return false;
	fclose(probe);
	unsigned char* px = NULL;
	unsigned w = 0, h = 0;
	assert(lodepng_decode32_file(&px, &w, &h, path) == 0);
	assert(w >= 128 && h >= 128 && w % 16 == 0 && h % 16 == 0);
	beta_font_widths_rgba(px, w, h, widths); /* gutil_reset_font's rule */
	free(px);
	return true;
}
struct split_key {
	int row, col;
	struct gutil_button_bounds q;
};
#define MAX_SPLIT_KEYS 40
static int split_keys(const struct osk_state* o, const struct menu_rect* kb,
					  struct split_key out[MAX_SPLIT_KEYS]) {
	int n = 0;
	for(int row = 0; row < 5; row++)
		for(int col = 0; col < 10; col++) {
			struct gutil_button_bounds q;
			if(row >= 1 && row <= 3 && !osk_sign_page_char(o->page, row, col))
				continue;
			if(!osk_sign_key_bounds_for(o, kb->x, kb->y, kb->w, true, row, col, &q))
				continue;
			assert(n < MAX_SPLIT_KEYS);
			out[n++] = (struct split_key) {row, col, q};
		}
	return n;
}
static int split_find(const struct split_key* k, int n, int row, int col) {
	for(int i = 0; i < n; i++)
		if(k[i].row == row && k[i].col == col) return i;
	return -1;
}
static const int split_pages[4] = {OSK_PAGE_UPPER, OSK_PAGE_LOWER, OSK_PAGE_NUM,
	OSK_PAGE_SYMBOLS};
static const int split_pads[4] = {INPUT_CAT_WIIMOTE, INPUT_CAT_NUNCHUK,
	INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
/* The pinned picture of option B in a `w`-wide pane (ox = the 640 column's
 * left edge): board, count strip, light box, keyboard. */
static void split_pins(int w, struct gutil_button_bounds* board,
					   struct gutil_button_bounds* box, struct menu_rect* kb) {
	int ox = (w - 640) / 2;
	struct menu_composition comp;
	struct menu_rect face;
	screen_sign_test_layout(w, 240, &comp, &face, kb);
	if(kb->h != 116 || kb->y != 30) {
		fprintf(stderr, "split sign keyboard: %d px on pane rows %d..%d; option B "
				"is card 03's 26-px rows, 116 px on pane rows 30..145\n", kb->h,
				kb->y, kb->y + kb->h - 1);
		assert(0 && "the split sign keyboard is not option B's 26-px keyboard");
	}
	assert(osk_kb_height(OSK_KB_COMPACT) == 116 && OSK_KB_COMPACT_KEY_H == 26
		&& osk_kb_height(OSK_KB_FULL) == 156);
	assert(kb->x == ox + 262 && kb->y == 30 && kb->w == 330 && kb->h == 116
		&& "the keys: (262,30,330,116), pane rows 30..145");
	assert(face.x == ox + 44 && face.y == 24 && face.w == 208 && face.h == 72
		&& "the board is where it was: (44,24,208,72)");
	assert(comp.header.x == ox + 44 && comp.header.y == 96 && comp.header.w == 208
		&& comp.header.h == 16 && "the count / notice strip under the board");
	assert(comp.window.x == ox + 44 && comp.window.y == 24 && comp.window.w == 554
		&& comp.window.h == 128 && "the editor's area: pane rows 24..151");
	*board = (struct gutil_button_bounds) {face.x, face.y, face.w, face.h};
	/* the light box: 6 px around the keys, right edge = the area's */
	*box = (struct gutil_button_bounds) {ox + 256, 24, 342, 128};
	assert(box->x == kb->x - 6 && box->y == kb->y - 6 && box->width == kb->w + 12
		&& box->height == kb->h + 12
		&& box->x + box->width == comp.window.x + comp.window.w
		&& box->x >= board->x + board->width + 4
		&& box->x >= ox + 32 && box->x + box->width <= ox + 608
		&& box->y + box->height - 1 == 151 && box->y + box->height < 196);
}
static int t_reached, t_pointed, t_typed, t_labels, t_fonts, t_smallest;
static void t_split_at(int w, unsigned player) {
	int ox = (w - 640) / 2, vy = player ? 240 : 0;
	struct gutil_button_bounds board, box;
	struct menu_rect kb;
	split_pins(w, &board, &box, &kb);

	struct sign_rig r;
	rig_open(&r, player, vy, 240, NULL);
	r.w = w;
	rig_step(&r, -1, false, 0, 0);
	assert(r.peer.sign.osk.inline_actions == OSK_INLINE_SIGN && !r.peer.sign.osk.kb20
		&& "split: card 03's keyboard with Done | Cancel on keys");
	{
		/* the editor's own keys are the 26-px ones (not the 19-px size) */
		struct gutil_button_bounds q;
		assert(osk_sign_key_bounds_for(&r.peer.sign.osk, kb.x, kb.y, kb.w, true, 1,
									   0, &q));
		if(q.height != OSK_KB_COMPACT_KEY_H) {
			fprintf(stderr, "split sign keys are %d px high, ruled 26\n", q.height);
			assert(0 && "the split sign keys are not card 03's 26-px keys");
		}
	}

	for(int pi = 0; pi < 4; pi++) {
		struct osk_state* o = &r.peer.sign.osk;
		o->page = split_pages[pi];
		struct split_key k[MAX_SPLIT_KEYS];
		int n = split_keys(o, &kb, k);
		assert(n == 4 + (pi < 2 ? 30 : 21) + 4
			&& "4 key sets + the page's characters + Space Backspace Done Cancel");
		/* -- bounds: every key 26 px high on its 30-px row inside the box's
		 * 6-px edge, inside the safe area, none overlapping -- */
		for(int i = 0; i < n; i++) {
			const struct gutil_button_bounds* q = &k[i].q;
			in_split_sign(q, "split sign key");
			assert(q->height == OSK_KB_COMPACT_KEY_H && q->width >= 19
				&& q->y >= 30 && q->y + q->height <= 146
				&& q->x >= kb.x && q->x + q->width <= kb.x + kb.w
				&& q->x >= box.x + 6 && q->x + q->width <= box.x + box.width - 6
				&& q->y >= box.y + 6 && q->y + q->height <= box.y + box.height - 6
				&& q->x >= ox + 32 && q->x + q->width <= ox + 608
				&& (q->y - kb.y) % (OSK_KB_COMPACT_KEY_H + OSK_KB_GAP) == 0);
			for(int j = 0; j < i; j++)
				assert(!overlap(q, &k[j].q) && "two split sign keys overlap");
		}
		/* -- D-pad: every key is reached from the opening key -- */
		bool seen[MAX_SPLIT_KEYS] = {false};
		int todo[MAX_SPLIT_KEYS], head = 0, tail = 0;
		int start = split_find(k, n, 1, 0);
		assert(start >= 0);
		seen[start] = true, todo[tail++] = start;
		static const int dirs[4] = {IB_GUI_LEFT, IB_GUI_RIGHT, IB_GUI_UP, IB_GUI_DOWN};
		while(head < tail) {
			int at = todo[head++];
			for(int d = 0; d < 4; d++) {
				o->row = k[at].row, o->col = k[at].col;
				rig_step(&r, dirs[d], false, 0, 0);
				int to = split_find(k, n, o->row, o->col);
				assert(to >= 0 && "the D-pad left the drawn keys");
				assert(o->page == split_pages[pi] && r.peer.sign.action_target == 4);
				if(!seen[to]) seen[to] = true, todo[tail++] = to;
			}
		}
		for(int i = 0; i < n; i++)
			if(!seen[i]) {
				fprintf(stderr, "page %d: key row %d col %d not reachable by D-pad\n",
						split_pages[pi], k[i].row, k[i].col);
				assert(0 && "a split sign key cannot be reached with the D-pad");
			}
		t_reached += n;
		/* -- pointer: centre and both corners of every key select THAT key
		 * (hit rectangle == the bounds the painter uses) -- */
		for(int i = 0; i < n; i++) {
			const struct gutil_button_bounds* q = &k[i].q;
			const float pt[3][2] = {{cx(q), cy(q)}, {q->x + .25F, q->y + .25F},
				{q->x + q->width - .25F, q->y + q->height - .25F}};
			for(int c = 0; c < 3; c++) {
				rig_step(&r, -1, true, ox + 8, 8);
				rig_step(&r, -1, true, pt[c][0], pt[c][1]);
				rig_step(&r, -1, true, pt[c][0], pt[c][1]);
				if(o->row != k[i].row || o->col != k[i].col
				   || r.peer.sign.action_target != 4) {
					fprintf(stderr, "pointer (%.2f,%.2f) on key %d,%d selected "
							"%d,%d target %d\n", pt[c][0], pt[c][1], k[i].row,
							k[i].col, o->row, o->col, r.peer.sign.action_target);
					assert(0 && "the pointer does not select the key it is on");
				}
			}
			/* the 4-px gap under a key belongs to no key */
			if(q->y + q->height + 2 < kb.y + kb.h) {
				rig_step(&r, -1, true, ox + 8, 8);
				o->row = 1, o->col = 0;
				rig_step(&r, -1, true, cx(q), q->y + q->height + 2.0F);
				rig_step(&r, -1, true, cx(q), q->y + q->height + 2.0F);
				assert(o->row == 1 && o->col == 0 && "a gap selected a key");
			}
			t_pointed++;
		}
		/* the box's own 6-px edge (above, left of and under the keys) is no key */
		{
			const float edge[3][2] = {{box.x + 3.0F, box.y + 60.0F},
				{box.x + 100.0F, box.y + 3.0F},
				{box.x + 100.0F, box.y + box.height - 3.0F}};
			for(int c = 0; c < 3; c++) {
				rig_step(&r, -1, true, ox + 8, 8);
				o->row = 1, o->col = 0;
				rig_step(&r, -1, true, edge[c][0], edge[c][1]);
				rig_step(&r, IB_GUI_CLICK, true, edge[c][0], edge[c][1]);
				assert(o->row == 1 && o->col == 0 && !r.out.writes
					&& "the light box's edge selected or typed a key");
			}
		}
		rig_step(&r, -1, false, 0, 0);
		rig_step(&r, -1, false, 0, 0);
	}
	assert(!r.out.writes && r.peer.sign.pending_exit == SIGN_EXIT_NONE
		&& "moving and pointing typed or closed something");

	/* -- pointer + A types every character key of ABC; B deletes it -- */
	struct osk_state* o = &r.peer.sign.osk;
	o->page = OSK_PAGE_UPPER;
	struct split_key k[MAX_SPLIT_KEYS];
	int n = split_keys(o, &kb, k);
	char got[SIGN_OSK_COLS + 1];
	int typed = 0;
	for(int i = 0; i < n; i++) {
		if(k[i].row < 1 || k[i].row > 3) continue;
		char want[2] = {osk_sign_page_char(OSK_PAGE_UPPER, k[i].row, k[i].col), 0};
		rig_step(&r, -1, true, ox + 8, 8);
		/* (2) arriving with A in the same frame types nothing */
		rig_step(&r, IB_GUI_CLICK, true, cx(&k[i].q), cy(&k[i].q));
		rig_ack(&r);
		rig_line(&r, 0, got);
		assert(!got[0] && "2: arriving on a split key with A typed it");
		rig_step(&r, -1, true, cx(&k[i].q), cy(&k[i].q));
		rig_step(&r, IB_GUI_CLICK, true, cx(&k[i].q), cy(&k[i].q));
		rig_ack(&r);
		rig_line(&r, 0, got);
		if(strcmp(got, want)) {
			fprintf(stderr, "key %d,%d typed \"%s\", expected \"%s\"\n", k[i].row,
					k[i].col, got, want);
			assert(0 && "a settled pointer A on a split key typed the wrong key");
		}
		rig_step(&r, IB_GUI_CLICK_ALT, true, cx(&k[i].q), cy(&k[i].q));
		rig_ack(&r);
		rig_line(&r, 0, got);
		assert(!got[0] && "B deletes");
		typed++;
	}
	assert(typed == 30);
	t_typed += typed;
	/* the four key sets (side column), the Backspace cell and Done by pointer */
	int back = split_find(k, n, 4, 1), done = split_find(k, n, 4, 2),
		cancel = split_find(k, n, 4, 3), q_key = split_find(k, n, 1, 0);
	assert(back >= 0 && done >= 0 && cancel >= 0 && q_key >= 0);
	for(int set = 3; set >= 0; set--) {
		int tab = split_find(k, n, 0, set);
		assert(tab >= 0 && k[tab].q.x > k[q_key].q.x + 9 * k[q_key].q.width
			&& "the key sets are the side column, right of the ten key columns");
		rig_step(&r, -1, true, cx(&k[tab].q), cy(&k[tab].q));
		rig_step(&r, -1, true, cx(&k[tab].q), cy(&k[tab].q));
		rig_step(&r, IB_GUI_CLICK, true, cx(&k[tab].q), cy(&k[tab].q));
		assert(o->page == split_pages[set] && "a side-column key set by pointer");
	}
	assert(o->page == OSK_PAGE_UPPER);
	rig_step(&r, -1, true, cx(&k[q_key].q), cy(&k[q_key].q));
	rig_step(&r, -1, true, cx(&k[q_key].q), cy(&k[q_key].q));
	rig_step(&r, IB_GUI_CLICK, true, cx(&k[q_key].q), cy(&k[q_key].q));
	rig_ack(&r);
	rig_step(&r, -1, true, cx(&k[q_key].q), cy(&k[q_key].q));
	rig_step(&r, IB_GUI_CLICK, true, cx(&k[q_key].q), cy(&k[q_key].q));
	rig_ack(&r);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "QQ"));
	rig_step(&r, -1, true, cx(&k[back].q), cy(&k[back].q));
	rig_step(&r, -1, true, cx(&k[back].q), cy(&k[back].q));
	rig_step(&r, IB_GUI_CLICK, true, cx(&k[back].q), cy(&k[back].q));
	rig_ack(&r);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "Q") && "the inline Backspace cell by pointer");
	/* D-pad + A with the pointer off screen (5): types the highlighted key */
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, -1, false, 0, 0);
	o->row = 1, o->col = 0;
	rig_step(&r, IB_GUI_RIGHT, false, 0, 0);
	rig_step(&r, IB_GUI_CLICK, false, 0, 0);
	rig_ack(&r);
	rig_line(&r, 0, got);
	assert(!strcmp(got, "QW") && "5: D-pad + A on the split keys");
	/* -/+ outside the key-set column change the LINE (as before) */
	rig_step(&r, IB_GUI_PAGE, false, 0, 0);
	assert(r.peer.sign.osk_line == 1 && "+ is the next line in a pane");
	rig_step(&r, IB_GUI_PREVIOUS, false, 0, 0);
	assert(r.peer.sign.osk_line == 0 && "- is the previous line in a pane");
	/* the Cancel key by pointer: changed text asks */
	rig_step(&r, -1, true, cx(&k[cancel].q), cy(&k[cancel].q));
	rig_step(&r, -1, true, cx(&k[cancel].q), cy(&k[cancel].q));
	rig_step(&r, IB_GUI_CLICK, true, cx(&k[cancel].q), cy(&k[cancel].q));
	assert(r.peer.sign.discard_prompt && !r.out.closes
		&& "the inline Cancel cell by pointer asks before it discards");
	rig_step(&r, -1, false, 0, 0);
	rig_step(&r, IB_INVENTORY, false, 0, 0);
	assert(!r.peer.sign.discard_prompt && "Back keeps the edit");
	rig_step(&r, -1, true, ox + 8, 8);
	rig_step(&r, -1, true, cx(&k[done].q), cy(&k[done].q));
	rig_step(&r, -1, true, cx(&k[done].q), cy(&k[done].q));
	rig_step(&r, IB_GUI_CLICK, true, cx(&k[done].q), cy(&k[done].q));
	assert(r.peer.sign.pending_exit == SIGN_EXIT_DONE
		&& "the inline Done cell by pointer");
	rig_close(&r);

	/* -- painter: the light box, drawn == hit, labels fitted with every
	 * shipped font, every pad's hint row; no hearts, no hotbar -- */
	static const char* const font_paths[] = {"assets/font/default.png",
		"packs/isabella-ii/font/default.png",
		"texturepacks/beta-1.7.3/font/default.png"};
	bool creative = gstate.config_creative;
	gstate.config_creative = false; /* survival: hearts would be drawn */
	rig_open(&r, player, vy, 240, NULL);
	r.w = w;
	rig_step(&r, -1, false, 0, 0);
	struct window_container inv;
	assert(windowc_create(&inv, WINDOW_TYPE_INVENTORY, INVENTORY_SIZE));
	r.peer.windows[WINDOWC_INVENTORY] = &inv;
	r.peer.local_player = &hud_body;
	hud_body.health = 160;
	uint8_t saved[256], widths[256];
	memcpy(saved, gutil_font_glyph_widths(), 256);
	int fonts = 0;
	for(size_t fi = 0; fi < sizeof(font_paths) / sizeof(font_paths[0]); fi++) {
		if(!load_font(font_paths[fi], widths)) {
			assert(fi == 2 && "a shipped pack font is missing");
			continue;
		}
		gutil_test_set_font_widths(widths);
		fonts++;
		for(int pad = 0; pad < 4; pad++)
			for(int pi = 0; pi < 4; pi++) {
				struct input_player_frame f = {.connected = true,
											   .category = split_pads[pad]};
				for(int b = 0; b < IB_COUNT; b++) f.glyphs[b] = b + 1;
				o = &r.peer.sign.osk;
				o->page = split_pages[pi];
				n = split_keys(o, &kb, k);
				quad_count = text_count = hint_label_count = icon_quad_count = 0;
				sign_editor_render(&r.peer, player, &f, w, 240);
				if(!card_drawn(&box)) {
					fprintf(stderr, "no light box drawn at (%d,%d %dx%d)\n", box.x,
							box.y, box.width, box.height);
					assert(0 && "the split sign keys are not in the light kit box");
				}
				assert(drawn(&board) && "the board is drawn where it was");
				/* every quad above the hint row is on pane rows 24..151 and
				 * right of the safe edge; none is a hotbar or a heart */
				for(int m = 0; m < quad_count; m++) {
					const struct gutil_button_bounds* d = &quads[m];
					if(d->width <= 0 || d->height <= 0 || d->y >= hint_strip.y)
						continue;
					if(d->y < SAFE_TOP || d->y + d->height > SPLIT_SIGN_BOTTOM
					   || d->x < ox + 32 || d->x + d->width > ox + 608) {
						fprintf(stderr, "quad %d (%d,%d %dx%d) leaves the editor "
								"(x %d..%d, rows 24..151)\n", m, d->x, d->y,
								d->width, d->height, ox + 32, ox + 607);
						assert(0 && "the split sign editor draws outside its area");
					}
					assert(!(d->width == 182 * GFX_GUI_SCALE
						&& d->height == 22 * GFX_GUI_SCALE && quad_tx[m] == 0
						&& quad_ty[m] == 0) && "a split menu draws no hotbar");
				}
				assert(icon_quad_count == 0 && "a split menu draws no hearts");
				assert(hint_strip.y == 196 && hint_strip.height == 28
					&& hint_has("Type") && hint_has("Line") && hint_has("Done")
					&& hint_has("Cancel") && !hint_has("Move")
					&& hint_label_count == 4
					&& "the pane's hint row: Type / Line / Done / Cancel");
				for(int i = 0; i < n; i++) {
					const struct gutil_button_bounds* q = &k[i].q;
					if(!drawn(q)) {
						fprintf(stderr, "key %d,%d (%d,%d %dx%d) is not drawn there\n",
								k[i].row, k[i].col, q->x, q->y, q->width, q->height);
						assert(0 && "a split sign key is not drawn where it is hit");
					}
					/* exactly one label starts inside the key; with its shadow
					 * it stays inside the key's rectangle */
					const struct text_call* label = NULL;
					int inside = 0;
					for(int t = 0; t < text_count; t++)
						if(texts[t].x >= q->x && texts[t].x < q->x + q->width
						   && texts[t].y >= q->y && texts[t].y < q->y + q->height)
							label = &texts[t], inside++;
					assert(inside == 1 && label->s[0] && "one label per key");
					int sh = label->shadow ? label->size / 8 : 0;
					int tw = gutil_font_width(label->s, label->size) + sh;
					if(label->x < q->x + 1 || label->x + tw > q->x + q->width - 1
					   || label->y < q->y + 1
					   || label->y + label->size + sh > q->y + q->height
					   || label->size < 8 || label->size > 14) {
						fprintf(stderr, "font %s: \"%s\" at %d px (%d wide) leaves "
								"key %d,%d (%d,%d %dx%d)\n", font_paths[fi], label->s,
								label->size, tw, k[i].row, k[i].col, q->x, q->y,
								q->width, q->height);
						assert(0 && "a split sign key label does not fit its key");
					}
					if(k[i].row >= 1 && k[i].row <= 3)
						assert(label->size == 14 && "character keys keep 14-px glyphs");
					if(label->size < t_smallest) t_smallest = label->size;
					/* the key-set mark sits under the label, inside the key */
					if(k[i].row == 0 && k[i].col == pi) {
						int marks = 0;
						for(int m = 0; m < quad_count; m++) {
							if(quad_tx[m] != -1 || quads[m].height != 2
							   || quads[m].y < q->y || quads[m].x < q->x
							   || quads[m].x + quads[m].width > q->x + q->width
							   || quads[m].y + 2 > q->y + q->height)
								continue;
							assert(quads[m].y >= label->y + label->size + sh
								&& "the key-set mark crosses the label");
							marks++;
						}
						assert(marks == 1 && "the active key set carries one mark");
					}
					t_labels++;
				}
			}
	}
	gutil_test_set_font_widths(saved);
	assert(fonts >= 2 && "CavEX default and Isabella II always ship");
	t_fonts = fonts;
	hud_body.health = 0;
	r.peer.windows[WINDOWC_INVENTORY] = NULL;
	r.peer.local_player = NULL;
	windowc_destroy(&inv);
	rig_close(&r);
	gstate.config_creative = creative;
}
static void t_split_option_b(void) {
	t_reached = t_pointed = t_typed = t_labels = t_fonts = 0;
	t_smallest = 14;
	for(int w = 640; w <= 802; w += 162)
		for(unsigned player = 0; player < 2; player++) t_split_at(w, player);
	printf("PASS T split sign option B: light box (256,24,342,128), 26-px keys "
		   "(262,30,330,116) on pane rows 24..151, board unchanged; 640 + 802, "
		   "P1 + P2 panes, 4 pads: %d keys reached by D-pad, %d by pointer "
		   "(centre + corners), %d typed by settled pointer A; %d labels fitted "
		   "with %d pack fonts (smallest %d px); no hearts / hotbar drawn\n",
		   t_reached, t_pointed, t_typed, t_labels, t_fonts, t_smallest);
}

/* ---- W: the wire is unchanged ---------------------------------------------- */
/* What the split editor SENDS must not move with its keys. Four lines are
 * typed on the on-screen keys of a split pane with a settled pointer (all four
 * key sets; the fourth line is 15 characters and a 16th press is refused),
 * then saved with the Done key. Pinned:
 *   - the SRPC_SIGN_SET stream, write for write (window, slot, character,
 *     block cell) and its order before the ONE SRPC_WINDOW_CLOSE;
 *   - the Packet130UpdateSign (0x82) a real Beta 1.7.3 server gets for it:
 *     the stream folded the way server_remote_protocol.c folds it (a 4 x 16
 *     grid of spaces, a write accepted at columns 0..14 for ' '..'~', then
 *     trailing spaces trimmed, 15 units at most) and encoded by the SHIPPING
 *     encoder, mp_encode_update_sign (network/mp_codec.c is compiled into
 *     this test below), against bytes written out by hand here.
 * The same test passes on the editor before option B (the keys were 19 px
 * then): the wire did not change. */
#include "network/mp_codec.h"
static const char* const w_lines[4] = {"Lake House", "West path #2",
	"Cross at dawn!", "abcdefghijklmno"};
static void w_press(struct sign_rig* r, const struct menu_rect* kb, int row,
					int col) {
	struct gutil_button_bounds q;
	assert(osk_sign_key_bounds_for(&r->peer.sign.osk, kb->x, kb->y, kb->w, true,
								   row, col, &q));
	rig_step(r, -1, true, cx(&q), cy(&q));
	rig_step(r, -1, true, cx(&q), cy(&q));
	rig_step(r, IB_GUI_CLICK, true, cx(&q), cy(&q));
	rig_ack(r);
	rig_step(r, -1, true, 8, 8); /* off the keys: the next press settles anew */
}
static void w_type(struct sign_rig* r, const struct menu_rect* kb, char ch) {
	if(ch == ' ') {
		w_press(r, kb, 4, 0);
		return;
	}
	for(int set = 0; set < 4; set++)
		for(int row = 1; row <= 3; row++)
			for(int col = 0; col < 10; col++) {
				if(osk_sign_page_char(split_pages[set], row, col) != ch) continue;
				if(r->peer.sign.osk.page != split_pages[set])
					w_press(r, kb, 0, set); /* the side-column key set */
				assert(r->peer.sign.osk.page == split_pages[set]);
				w_press(r, kb, row, col);
				return;
			}
	assert(0 && "a character of the fixture is on no key");
}
/* The bytes a Beta server reads for w_lines at (-12, 70, 345): id, x, y, z,
 * four UTF-16BE strings. Written out by hand; 121 bytes. */
static size_t w_expected_packet(uint8_t expected[160]) {
	size_t en = 0;
	static const uint8_t head[11] = {0x82, 0xFF, 0xFF, 0xFF, 0xF4, /* x -12 */
		0x00, 0x46, /* y 70 */ 0x00, 0x00, 0x01, 0x59 /* z 345 */};
	memcpy(expected, head, sizeof head);
	en = sizeof head;
	for(int line = 0; line < 4; line++) {
		size_t len = strlen(w_lines[line]);
		assert(len <= SIGN_BETA_MAX_CHARS);
		expected[en++] = 0, expected[en++] = (uint8_t)len;
		for(size_t c = 0; c < len; c++)
			expected[en++] = 0, expected[en++] = (uint8_t)w_lines[line][c];
	}
	assert(en == 11 + 4 * 2 + 2 * (10 + 12 + 14 + 15) && en == 121);
	return en;
}
/* What one editor (`what`: "split" / "full") sent for w_lines: the pinned
 * SIGN_SET stream and close, then the server's fold of it through the
 * shipping encoder against the pinned bytes. */
static void w_check_sent(const struct sign_sink* out, const uint8_t* expected,
						 size_t en, const char* what) {
	/* the stream: one write per character that changes its cell (a typed
	 * space on a blank cell is no write: 9 + 10 + 12 + 15), in typing
	 * order, then the close */
	if(out->set_count != 9 + 10 + 12 + 15 || out->writes != out->set_count) {
		fprintf(stderr, "%s: %u SIGN_SET writes (%u counted), expected 46:", what,
				out->set_count, out->writes);
		for(unsigned i = 0; i < out->set_count; i++)
			fprintf(stderr, " %u'%c'", out->sets[i].slot, out->sets[i].ch);
		fputc('\n', stderr);
		assert(0 && "a sign editor's SIGN_SET stream changed");
	}
	unsigned at = 0;
	for(int line = 0; line < 4; line++)
		for(size_t c = 0; w_lines[line][c]; c++) {
			if(w_lines[line][c] == ' ') continue;
			const struct sign_write* s = &out->sets[at++];
			if(s->window != WINDOWC_SIGN || s->slot != line * SIGN_OSK_COLS + c
			   || s->ch != w_lines[line][c] || s->x != 0 || s->y != 0
			   || s->z != 0) {
				fprintf(stderr, "%s: write %u: window %u slot %u '%c' at %d,%d,%d\n",
						what, at - 1, s->window, s->slot, s->ch, s->x, s->y, s->z);
				assert(0 && "a SIGN_SET of a sign editor changed");
			}
		}
	assert(out->order_count == out->set_count + 1
		&& out->order[out->order_count - 1] == 'c');
	for(unsigned i = 0; i + 1 < out->order_count; i++)
		assert(out->order[i] == 's' && "a close before the last write");

	/* the server's fold (server_remote_protocol.c) -> the shipping encoder */
	char grid[4][SIGN_OSK_COLS + 1];
	for(int line = 0; line < 4; line++) {
		memset(grid[line], ' ', SIGN_OSK_COLS);
		grid[line][SIGN_OSK_COLS] = 0;
	}
	for(unsigned i = 0; i < out->set_count; i++) {
		const struct sign_write* s = &out->sets[i];
		if(s->slot < 4 * SIGN_OSK_COLS && s->slot % SIGN_OSK_COLS < MP_SIGN_LINE_MAX
		   && s->ch >= ' ' && s->ch <= '~')
			grid[s->slot / SIGN_OSK_COLS][s->slot % SIGN_OSK_COLS] = s->ch;
	}
	const char* lines[4];
	for(int line = 0; line < 4; line++) {
		size_t len = strlen(grid[line]);
		while(len > 0 && grid[line][len - 1] == ' ') len--;
		if(len > MP_SIGN_LINE_MAX) len = MP_SIGN_LINE_MAX;
		grid[line][len] = 0;
		lines[line] = grid[line];
	}
	struct mp_frame frame;
	/* the cell is the server-confirmed one (the rig's window has none) */
	assert(mp_encode_update_sign(&frame, -12, 70, 345, lines));
	if(frame.length != en || memcmp(frame.data, expected, en)) {
		fprintf(stderr, "%s: Packet130: %u bytes, expected %u; first difference at ",
				what, (unsigned)frame.length, (unsigned)en);
		size_t d = 0;
		while(d < en && d < frame.length && frame.data[d] == expected[d]) d++;
		fprintf(stderr, "%u\n", (unsigned)d);
		assert(0 && "the 0x82 sign packet of a sign editor changed");
	}
	assert(frame.data[0] == MP_PACKET_UPDATE_SIGN && MP_PACKET_UPDATE_SIGN == 0x82);
}
static void w_wire_unchanged(void) {
	uint8_t expected[160];
	size_t en = w_expected_packet(expected);

	struct sign_sink first;
	for(unsigned player = 0; player < 2; player++) {
		struct menu_composition comp;
		struct menu_rect face, kb;
		screen_sign_test_layout(640, 240, &comp, &face, &kb);
		struct sign_rig r;
		rig_open(&r, player, player ? 240 : 0, 240, NULL);
		rig_step(&r, -1, false, 0, 0);
		for(int line = 0; line < 4; line++) {
			assert(r.peer.sign.osk_line == (size_t)line);
			for(const char* c = w_lines[line]; *c; c++) w_type(&r, &kb, *c);
			char got[SIGN_OSK_COLS + 1];
			rig_line(&r, (size_t)line, got);
			assert(!strcmp(got, w_lines[line]) && "the split keys typed the line");
			if(line < 3) {
				/* + : the next line (the highlight is not in the key sets) */
				rig_step(&r, -1, false, 0, 0);
				rig_step(&r, -1, false, 0, 0);
				r.peer.sign.osk.row = 1, r.peer.sign.osk.col = 0;
				rig_step(&r, IB_GUI_PAGE, false, 0, 0);
			}
		}
		/* Beta's 15-character line: the 16th press writes nothing */
		unsigned writes = r.out.writes;
		w_type(&r, &kb, 'p');
		assert(r.out.writes == writes && strlen(r.peer.sign.shadow_line) == 15
			&& "a 16th character was accepted on a sign line");
		/* Done: the key in the last row */
		w_press(&r, &kb, 4, 2);
		assert(r.peer.sign.pending_exit == SIGN_EXIT_DONE || r.closed);
		rig_idle(&r, 4);
		assert(r.closed && r.out.closes == 1 && r.out.close_window == WINDOWC_SIGN);

		/* the pinned stream, close and Packet130 bytes */
		w_check_sent(&r.out, expected, en, "split");
		/* both panes send the same thing */
		if(!player) first = r.out;
		else
			assert(first.set_count == r.out.set_count
				&& !memcmp(first.sets, r.out.sets,
						   sizeof(struct sign_write) * r.out.set_count)
				&& "player 2's pane sent other writes than player 1's");
		rig_close(&r);
	}
	puts("PASS W split sign wire: 46 SIGN_SET writes (4 lines, 4 key sets, the "
		 "16th character refused) then ONE WINDOW_CLOSE, same from both panes; "
		 "Packet130 (0x82) = 121 pinned bytes through mp_encode_update_sign");
}

/* ---- F: the FULL-SCREEN editor's wire --------------------------------------- */
/* WALKER-REAL (lane 2 review by Opus, 2026-11-22, section a: "W drives the
 * SPLIT editor only; the r20 FULL editor's wire is covered by the same
 * model/codec but not by its own byte pin"). The same four lines, typed on
 * the r20 keyboard of the full-screen editor with a settled pointer: the
 * three tabs (Letters / Numbers / Symbols), the case key, the Next line
 * button, the inline Done key. It must send what the split editor sends:
 * the same 46 writes, one close, the same 121 Packet130 bytes. */
static void f_press(struct sign_rig* r, const struct menu_rect* kb, int row,
					int col) {
	struct gutil_button_bounds q;
	assert(osk_sign_key_bounds_for(&r->peer.sign.osk, kb->x, kb->y, kb->w, false,
								   row, col, &q)
		&& "the full editor has no such key");
	rig_step(r, -1, true, cx(&q), cy(&q));
	rig_step(r, -1, true, cx(&q), cy(&q));
	rig_step(r, IB_GUI_CLICK, true, cx(&q), cy(&q));
	rig_ack(r);
	rig_step(r, -1, true, 8, 8); /* off the keys: the next press settles anew */
}
static void f_type(struct sign_rig* r, const struct menu_rect* kb, char ch) {
	static const int pages[4] = {OSK_PAGE_UPPER, OSK_PAGE_LOWER, OSK_PAGE_NUM,
								 OSK_PAGE_SYMBOLS};
	struct osk_state* o = &r->peer.sign.osk;
	if(ch == ' ') {
		f_press(r, kb, 4, 0);
		return;
	}
	for(int pi = 0; pi < 4; pi++)
		for(int row = 1; row <= 3; row++)
			for(int col = 0; col < 10; col++) {
				if(osk_sign_page_char(pages[pi], row, col) != ch) continue;
				bool letters = pi < 2;
				bool on_letters = o->page == OSK_PAGE_UPPER
					|| o->page == OSK_PAGE_LOWER;
				if(o->page != pages[pi]) {
					/* the tab (Letters comes back in its remembered case),
					 * then the case key, the first cell of the last row */
					if(!letters || !on_letters)
						f_press(r, kb, 0, letters ? 0 : pi - 1);
					if(letters && o->page != pages[pi])
						f_press(r, kb, 4, 4);
				}
				assert(o->page == pages[pi] && "full: a tab / the case key by pointer");
				f_press(r, kb, row, col);
				return;
			}
	assert(0 && "a character of the fixture is on no key of the full editor");
}
static void f_full_wire(void) {
	uint8_t expected[160];
	size_t en = w_expected_packet(expected);
	struct menu_composition comp;
	struct menu_rect face, kb;
	screen_sign_test_layout(640, 480, &comp, &face, &kb);
	struct sign_rig r;
	rig_open(&r, 0, 0, 480, NULL);
	rig_step(&r, -1, false, 0, 0);
	assert((r.peer.sign.osk.kb20 & OSK_SIGN20_ON)
		&& "the full-screen editor is not on the r20 keyboard");
	struct gutil_button_bounds c[4];
	rig_controls(&r, c);
	assert(c[1].width > 0 && "full: the Next line button");
	for(int line = 0; line < 4; line++) {
		assert(r.peer.sign.osk_line == (size_t)line);
		for(const char* ch = w_lines[line]; *ch; ch++) f_type(&r, &kb, *ch);
		char got[SIGN_OSK_COLS + 1];
		rig_line(&r, (size_t)line, got);
		assert(!strcmp(got, w_lines[line]) && "the full editor's keys typed the line");
		if(line < 3) {
			/* the Next line button, settled pointer + A */
			unsigned writes = r.out.writes;
			rig_step(&r, -1, true, cx(&c[1]), cy(&c[1]));
			rig_step(&r, -1, true, cx(&c[1]), cy(&c[1]));
			rig_step(&r, IB_GUI_CLICK, true, cx(&c[1]), cy(&c[1]));
			rig_ack(&r);
			rig_step(&r, -1, true, 8, 8);
			assert(r.peer.sign.osk_line == (size_t)line + 1 && r.out.writes == writes
				&& "full: Next line did not change the line (or typed)");
		}
	}
	/* Beta's 15-character line: the 16th press writes nothing */
	unsigned writes = r.out.writes;
	f_type(&r, &kb, 'p');
	assert(r.out.writes == writes && strlen(r.peer.sign.shadow_line) == 15
		&& "a 16th character was accepted on a sign line (full)");
	/* Done: the inline key of the last row */
	char one[2];
	assert(!strcmp(osk_sign_key_label_for(&r.peer.sign.osk, 4, 2, one), "Done"));
	f_press(&r, &kb, 4, 2);
	assert(r.peer.sign.pending_exit == SIGN_EXIT_DONE || r.closed);
	rig_idle(&r, 4);
	assert(r.closed && r.out.closes == 1 && r.out.close_window == WINDOWC_SIGN);
	w_check_sent(&r.out, expected, en, "full");
	rig_close(&r);
	puts("PASS F full-screen sign wire (r20 keyboard, pointer): 46 SIGN_SET "
		 "writes (4 lines, tabs + case key, the 16th character refused) then "
		 "ONE WINDOW_CLOSE; Packet130 (0x82) = 121 pinned bytes through "
		 "mp_encode_update_sign");
}

static int only_argc;
static char** only_argv;
#define RUN(f) do { if(only_argc < 2 || !strcmp(only_argv[1], #f)) f(); } while(0)
int main(int argc, char** argv) {
	only_argc = argc, only_argv = argv;
	prompt_owner = (struct input_player_frame) {.connected = true,
		.category = INPUT_CAT_NUNCHUK};
	RUN(p_sign_pointer);
	RUN(p_discard_pointer);
	RUN(s_chat_pointer);
	RUN(l_limits);
	RUN(k_keyset_routing);
	RUN(c_cancel_keep_discard_save);
	RUN(o_owners);
	RUN(s_chat_rules);
	RUN(d_old_geometry_digest);
	RUN(g_geometry);
	RUN(t_split_option_b);
	RUN(w_wire_unchanged);
	RUN(f_full_wire);
	puts("PASS test_ui_lock_text_routes");
	return 0;
}
/* Section W's encoder: the shipping codec, compiled into this test (the
 * target's object list has no network codec, and CMakeLists.txt is not this
 * lane's file). Last in the file so its file-local names meet nothing. */
#include "../source/network/mp_codec.c"

