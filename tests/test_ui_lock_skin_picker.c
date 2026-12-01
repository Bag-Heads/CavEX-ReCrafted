/* UI card 07: Skins from Options and Pause. GPL-3.0-or-later.
 *
 * Drives the production picker (screen_skins.c), the real texture slots
 * (texture.c on the PC GL backend: tex->data is the RGBA mirror) and the
 * split route (local_pause -> My options -> Skins). Doubled: config_save
 * (counted, can fail), the two sounds, and the two file entry points
 * (player_skin_read / player_skin_scan, counted, then the real ones).
 *
 *  A  focus only previews; the worn skin and the file change only on Use
 *  B  a bad PNG row (wrong size; broken pixels) is listed, says why, and
 *     cannot be used; Default always works
 *  C  Back / Close leave the config and the worn skin untouched and free the
 *     picker's preview + faces; reopen starts on the worn row
 *  D  two owners pick different skins independently (own focus, own
 *     preview slot, own face sheet, own config key)
 *  E  the decode budget: at most ONE file read per frame across both
 *     pickers; zero file opens during 600 idle frames
 *  F  faces: head front with the hat over it, one cell per entry
 *  P  the pointer rule (BRIEF-UI-WAVE2 checklist 1-6)
 *  S  a failed save changes nothing and is said
 *  W  the solo page keeps the Player 1 / Player 2 switch
 *  R  the split route: My options' Skins row opens the owner's picker in the
 *     pane, Close returns to that row; a dropped pause frees it; the online
 *     gate closes the Skins rows and opens no picker
 *  L  every rect inside the page's safe rect, rows above the hint band;
 *     the drawn rects are the hit rects (one layout function)
 *  T  (round 2, Sol R-UI07a P1-1) forced closes: a world teardown and a
 *     controller loss close the owner's picker and free its list, preview
 *     and faces at once, through the production callers
 *  M  (round 2, P2-3) a texture allocation failure (face sheet or preview
 *     slot) never marks a good PNG unusable; the picker retries later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define CHDIR(p) _chdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define CHDIR(p) chdir(p)
#endif

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include "config.h"
#include "game/client_session.h"
#include "game/game_state.h"
#include "game/gui/local_menu_host.h"
#include "game/gui/local_pause.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "graphics/gfx_settings.h"
#include "lodepng/lodepng.h"
#include "platform/input.h"
#include "platform/input_owner.h"
#include "platform/menu_sound.h"
#include "platform/player_skin.h"
#include "platform/texture.h"
#include "support/test_fixture_dir.h"

/* ---- doubles ------------------------------------------------------------ */
void __wrap_audio_menu_event(enum menu_sound_event event, ptime_t now) {
	(void)event;
	(void)now;
}
void __wrap_audio_play_ui(uint16_t id, float vol, float pitch) {
	(void)id;
	(void)vol;
	(void)pitch;
}
static unsigned saves;
static bool save_ok = true;
bool __wrap_config_save(struct config* c, const char* filename) {
	(void)c;
	(void)filename;
	saves++;
	return save_ok;
}
static unsigned reads, scans;
uint8_t* __real_player_skin_read(const char* path, enum player_skin_status* why);
uint8_t* __wrap_player_skin_read(const char* path, enum player_skin_status* why) {
	reads++;
	return __real_player_skin_read(path, why);
}
void __real_player_skin_scan(const char* dir, struct player_skin_list* out);
void __wrap_player_skin_scan(const char* dir, struct player_skin_list* out) {
	scans++;
	__real_player_skin_scan(dir, out);
}

/* texture.c's skin upload seam (test pools): the next n skin texture
 * uploads fail as an out-of-memory upload does. */
void tex_player_skin_test_fail_uploads(unsigned n);
unsigned tex_player_skin_test_fail_left(void);

/* Non-fatal checks for the round-2 sections, so a RED run names every
 * failing case; main() fails the run when any failed. */
static unsigned check_fails;
static void check_fail(const char* file, int line, const char* msg) {
	check_fails++;
	printf("FAIL %s:%d %s\n", file, line, msg);
}
#define CHECK(c, msg) ((c) ? (void)0 : check_fail(__FILE__, __LINE__, msg))

/* ---- test hooks (screen_skins.c, CAVEWII_CLIENT_INTERFACE_TEST) --------- */
struct skins_test_state {
	bool open, solo, save_failed;
	unsigned player, count, faces;
	int sel, top, preview_row, use_pending;
	bool in_use, usable;
	int status;
	bool pointer_available;
	uint32_t bad;
};
void screen_skins_test_solo_open(void);
bool screen_skins_test_leave_cell(unsigned k, const struct input_player_frame* f,
								  int x, int y, int w, int h,
								  struct gutil_button_bounds* out);
bool screen_skins_test_solo_update(const struct input_player_frame* f);
void screen_skins_test_frame_drawn(void);
bool screen_skins_test_state(unsigned k, struct skins_test_state* out);
bool screen_skins_test_layout(bool solo, int x, int y, int w, int h,
							  struct gutil_button_bounds* safe,
							  struct gutil_button_bounds* card,
							  struct gutil_button_bounds* targets, int* rows);
extern int screen_owner_options_test_focus(unsigned owner);
extern bool screen_owner_options_test_enabled(unsigned owner, int cell);
extern bool screen_owner_options_test_cursor(unsigned owner);
extern bool screen_owner_options_test_layout(enum owner_options_page page,
	int x, int y, int w, int h, struct gutil_button_bounds* card,
	struct gutil_button_bounds* cells, int* count);

#define T_USE 5
#define T_BACK 6
#define T_P1 7
#define T_P2 8
#define T_BOX 9
#define T_BAR 10
#define MY_SKINS 4 /* screen_controller_settings.c cell id */
#define PANE_W 640
#define PANE_H 240

/* ---- fixture -------------------------------------------------------------
 * Sorted list: 1 Alpha, 2 Bad (64x64), 3 Beta_Two, 4 Broken (good header,
 * bad pixels), 5 Charlie, 6 Delta, 7 Hat (opaque hat layer). */
enum { R_DEFAULT, R_ALPHA, R_BAD, R_BETA, R_BROKEN, R_CHARLIE, R_DELTA, R_HAT,
	R_COUNT };

static void put_skin(const char* path, unsigned w, unsigned h, uint8_t v,
					 int hat) {
	uint8_t* px = malloc((size_t)w * h * 4);
	assert(px);
	for(unsigned y = 0; y < h; y++)
		for(unsigned x = 0; x < w; x++) {
			uint8_t* p = px + ((size_t)y * w + x) * 4;
			bool hat_area = x >= 32 && y < 16;
			p[0] = p[1] = p[2] = v;
			p[3] = hat_area ? 0 : 255;
			if(hat_area && hat >= 0 && x >= 40 && x < 48 && y >= 8 && y < 12) {
				p[0] = p[1] = p[2] = (uint8_t)hat; /* top half of the hat */
				p[3] = 255;
			}
		}
	assert(lodepng_encode32_file(path, px, w, h) == 0);
	free(px);
}

static void put_broken(const char* path) {
	put_skin(path, 64, 32, 5, -1);
	FILE* f = fopen(path, "r+b");
	assert(f);
	assert(fseek(f, 0, SEEK_END) == 0);
	long n = ftell(f);
	assert(n > 60);
	assert(fseek(f, 41, SEEK_SET) == 0); /* inside IDAT, after IHDR */
	for(long k = 41; k < n - 12; k++)
		fputc(0xA5, f);
	fclose(f);
}

static void config_reset(void) {
	if(gstate.config_user.root)
		json_value_free(gstate.config_user.root);
	gstate.config_user.root = json_value_init_object();
	assert(gstate.config_user.root);
}

static const char* key(unsigned player) {
	return config_read_string(&gstate.config_user,
							  player_skin_config_key(player), "");
}

/* ---- frames ------------------------------------------------------------- */
static struct input_player_frame frame(int button, bool pointer, float x,
									   float y) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_NUNCHUK};
	if(button >= 0)
		f.pressed[button] = f.down[button] = true;
	f.pointer_valid = pointer;
	f.pointer_x = x;
	f.pointer_y = y;
	return f;
}

static struct skins_test_state st(unsigned k) {
	struct skins_test_state s;
	screen_skins_test_state(k, &s);
	return s;
}

static bool solo(int button) {
	struct input_player_frame f = frame(button, false, 0, 0);
	bool done = screen_skins_test_solo_update(&f);
	screen_skins_test_frame_drawn();
	return done;
}

static enum skins_owner_result pane_f(unsigned owner,
									  struct input_player_frame f) {
	enum skins_owner_result r = screen_skins_owner_update(
		owner, &f, 0, owner ? PANE_H : 0, PANE_W, PANE_H);
	return r;
}
static enum skins_owner_result pane(unsigned owner, int button) {
	return pane_f(owner, frame(button, false, 0, 0));
}
static void drawn(void) { screen_skins_test_frame_drawn(); }

/* Centre of pane target t (pane-local layout), in screen pixels. */
static void pane_point(unsigned owner, int t, float* x, float* y) {
	struct gutil_button_bounds targets[11];
	screen_skins_test_layout(false, 0, 0, PANE_W, PANE_H, NULL, NULL, targets,
							 NULL);
	*x = targets[t].x + targets[t].width / 2.0F;
	*y = targets[t].y + targets[t].height / 2.0F + (owner ? PANE_H : 0);
}
static enum skins_owner_result pane_at(unsigned owner, int button, int t) {
	float x, y;
	pane_point(owner, t, &x, &y);
	return pane_f(owner, frame(button, true, x, y));
}

static uint8_t slot_value(int slot) {
	struct tex_gfx* t = tex_player_skin(slot);
	assert(t && t->data);
	return t == &texture_mob_char ? 0 : t->data[0];
}

/* Face cell e (entry index) of picker k: its first pixel's red channel. */
static uint8_t face_px(unsigned k, unsigned e, int x, int y) {
	struct tex_gfx* sheet = tex_player_skin_faces(k);
	assert(sheet && sheet->data);
	int fx = (int)(e % PLAYER_SKIN_FACE_COLS) * PLAYER_SKIN_FACE + x;
	int fy = (int)(e / PLAYER_SKIN_FACE_COLS) * PLAYER_SKIN_FACE + y;
	return sheet->data[((size_t)fy * PLAYER_SKIN_W + fx) * 4];
}

/* ---- A + B + C (solo page) ---------------------------------------------- */
static void test_solo_preview_use_cancel(void) {
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	screen_skins_test_solo_open();
	struct skins_test_state s = st(0);
	assert(s.open && s.solo && s.player == 0 && s.count == R_COUNT);
	assert(s.sel == R_DEFAULT && s.in_use && !s.usable);
	/* A: Down focuses Alpha and previews it; nothing is worn or saved. */
	assert(!solo(IB_GUI_DOWN));
	s = st(0);
	assert(s.sel == R_ALPHA && s.preview_row == R_ALPHA && s.usable);
	assert(slot_value(player_skin_preview_slot(0)) == 30);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	assert(saves == 0 && !key(0)[0]);
	/* Moving on replaces the preview; still nothing worn. */
	assert(!solo(IB_GUI_DOWN)); /* Bad */
	s = st(0);
	assert(s.sel == R_BAD && s.status == PLAYER_SKIN_WRONG_SIZE && !s.usable);
	/* B: A on the bad row does nothing. */
	assert(!solo(IB_GUI_CLICK));
	assert(saves == 0 && tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	assert(!strcmp(player_skin_reason(PLAYER_SKIN_WRONG_SIZE),
				   "Can't use: skins must be 64 by 32."));
	/* Broken pixels: listed (header fine), refused when it is decoded. */
	assert(!solo(IB_GUI_DOWN) && !solo(IB_GUI_DOWN));
	s = st(0);
	assert(s.sel == R_BROKEN && s.status == PLAYER_SKIN_BROKEN && !s.usable);
	assert(!solo(IB_GUI_CLICK) && saves == 0);
	/* Up to Alpha, A (pointer off screen): used, saved, worn. */
	for(int k = 0; k < 3; k++)
		assert(!solo(IB_GUI_UP));
	assert(st(0).sel == R_ALPHA);
	assert(!solo(IB_GUI_CLICK));
	s = st(0);
	assert(saves == 1 && !strcmp(key(0), "Alpha.png"));
	assert(slot_value(PLAYER_SKIN_SLOT_P1) == 30 && s.in_use && !s.usable);
	assert(tex_player_skin(player_skin_preview_slot(0)) == &texture_mob_char);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_P2) == &texture_mob_char);
	/* C: focus Charlie (preview), then Back: nothing more is written. */
	for(int k = 0; k < 4; k++)
		assert(!solo(IB_GUI_DOWN));
	assert(st(0).sel == R_CHARLIE && st(0).preview_row == R_CHARLIE);
	assert(solo(IB_INVENTORY));
	assert(!st(0).open && saves == 1 && !strcmp(key(0), "Alpha.png"));
	assert(slot_value(PLAYER_SKIN_SLOT_P1) == 30);
	assert(tex_player_skin(player_skin_preview_slot(0)) == &texture_mob_char);
	assert(!tex_player_skin_faces(0));
	/* Reopen starts on the worn row. */
	screen_skins_test_solo_open();
	assert(st(0).sel == R_ALPHA && st(0).in_use);
	/* Default always works (back to the pack's mob/char.png). */
	assert(!solo(IB_GUI_UP) && st(0).sel == R_DEFAULT && st(0).usable);
	assert(!solo(IB_GUI_CLICK));
	assert(saves == 2 && !key(0)[0]
		   && tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	assert(solo(IB_HOME));
	puts("PASS A/B/C solo: focus only previews, Use saves and wears; bad rows listed, explained, unusable; Back writes nothing and frees the preview; reopen on the worn row; Default works");
}

/* ---- W: the solo page keeps the Player switch ---------------------------- */
static void test_solo_switch(void) {
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	screen_skins_test_solo_open();
	assert(!solo(IB_GUI_PAGE) && st(0).player == 1);
	for(int k = 0; k < R_DELTA; k++)
		assert(!solo(IB_GUI_DOWN));
	assert(st(0).sel == R_DELTA);
	assert(!solo(IB_GUI_CLICK));
	assert(saves == 1 && !strcmp(key(1), "Delta.png") && !key(0)[0]);
	assert(slot_value(PLAYER_SKIN_SLOT_P2) == 90
		   && tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	/* Back to Player 1: focus on Player 1's worn row (Default). */
	assert(!solo(IB_GUI_PREVIOUS) && st(0).player == 0
		   && st(0).sel == R_DEFAULT);
	assert(solo(IB_INVENTORY));
	puts("PASS W solo switch: -/+ choose whose skin; each player's own key and slot");
}

/* ---- D + E + F: two owners at once -------------------------------------- */
static void test_two_owners(void) {
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	scans = reads = 0;
	assert(screen_skins_owner_open(0) && screen_skins_owner_open(1));
	assert(scans == 2 && reads == 0 && "open lists, never decodes");
	assert(screen_skins_owner_active(0) && screen_skins_owner_active(1));
	assert(!st(0).solo && st(1).player == 1);
	/* E: both need a decode in the same frame: ONE file across both. */
	unsigned r0 = reads;
	pane(0, IB_GUI_DOWN);
	pane(1, IB_GUI_DOWN);
	assert(reads - r0 == 1 && "two pickers decoded in one frame");
	drawn();
	/* Warm-up: every frame at most one read; then everything visible is
	 * decoded and idle frames read nothing. */
	for(int fr = 0; fr < 40; fr++) {
		r0 = reads;
		pane(0, -1);
		pane(1, -1);
		assert(reads - r0 <= 1);
		drawn();
	}
	struct skins_test_state a = st(0), b = st(1);
	assert(a.sel == R_ALPHA && b.sel == R_ALPHA);
	assert(a.preview_row == R_ALPHA && b.preview_row == R_ALPHA);
	/* D: different focus per owner. */
	pane(1, IB_GUI_DOWN);
	drawn();
	pane(1, IB_GUI_DOWN);
	drawn();
	pane(1, -1);
	drawn();
	b = st(1);
	assert(b.sel == R_BETA && st(0).sel == R_ALPHA);
	assert(b.preview_row == R_BETA && st(0).preview_row == R_ALPHA);
	assert(slot_value(PLAYER_SKIN_SLOT_PREVIEW) == 30
		   && slot_value(PLAYER_SKIN_SLOT_PREVIEW_P2) == 50);
	/* F: faces in each picker's own sheet: head colour; Default from pack. */
	assert(tex_player_skin_faces(0) && tex_player_skin_faces(1)
		   && tex_player_skin_faces(0) != tex_player_skin_faces(1));
	assert(face_px(0, R_ALPHA - 1, 0, 0) == 30 && face_px(1, R_BETA - 1, 3, 3) == 50);
	/* Each owner uses its own row; own key, own slot. */
	pane(0, IB_GUI_CLICK);
	drawn();
	pane(1, IB_GUI_CLICK);
	drawn();
	assert(!strcmp(key(0), "Alpha.png") && !strcmp(key(1), "Beta_Two.png"));
	assert(slot_value(PLAYER_SKIN_SLOT_P1) == 30
		   && slot_value(PLAYER_SKIN_SLOT_P2) == 50 && saves == 2);
	/* F: the hat layer covers the head where it is opaque. Scroll owner 1
	 * to Hat (row 7) and let its face decode. */
	for(int k = 0; k < 5; k++) {
		pane(1, IB_GUI_DOWN);
		drawn();
	}
	for(int k = 0; k < 6; k++) {
		pane(1, -1);
		drawn();
	}
	assert(st(1).sel == R_HAT && (st(1).faces & (1u << (R_HAT - 1))));
	assert(face_px(1, R_HAT - 1, 0, 0) == 200 && face_px(1, R_HAT - 1, 0, 6) == 110);
	/* E: 600 idle frames, both pickers open: zero file opens. */
	reads = scans = 0;
	for(int fr = 0; fr < 600; fr++) {
		pane(0, -1);
		pane(1, -1);
		drawn();
	}
	assert(reads == 0 && scans == 0);
	/* Close frees each picker's preview and faces, nothing else. */
	screen_skins_owner_close(0);
	screen_skins_owner_close(1);
	assert(!screen_skins_owner_active(0) && !screen_skins_owner_active(1));
	assert(!tex_player_skin_faces(0) && !tex_player_skin_faces(1));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW) == &texture_mob_char
		   && tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW_P2) == &texture_mob_char);
	assert(slot_value(PLAYER_SKIN_SLOT_P1) == 30
		   && slot_value(PLAYER_SKIN_SLOT_P2) == 50);
	screen_skins_owner_close(1); /* closing a closed picker is harmless */
	puts("PASS D/E/F two owners: own focus, preview slot, face sheet and key; one decode per frame across both; 600 idle frames read nothing; faces = head + opaque hat; close frees");
}

/* ---- E2: a Use waiting for the budget finishes when the decode lands ----- */
static void test_pending_use(void) {
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	assert(screen_skins_owner_open(1));
	pane(1, -1); /* Alpha's face */
	drawn();
	assert(screen_skins_owner_open(0));
	unsigned r0 = reads;
	pane(0, -1); /* owner 0 spends this frame's decode on Alpha's face */
	pane(1, IB_GUI_DOWN); /* focus Alpha: its preview must wait */
	pane(1, IB_GUI_CLICK); /* Use before its pixels are decoded */
	assert(reads - r0 == 1);
	assert(st(1).use_pending == R_ALPHA && st(1).preview_row != R_ALPHA);
	assert(saves == 0 && !key(1)[0]);
	drawn();
	pane(0, -1); /* nothing left to decode for owner 0 */
	pane(1, -1); /* the preview lands and finishes the Use */
	assert(reads - r0 == 2);
	assert(st(1).use_pending < 0 && saves == 1 && !strcmp(key(1), "Alpha.png"));
	assert(slot_value(PLAYER_SKIN_SLOT_P2) == 30);
	/* Moving away cancels a waiting Use. */
	drawn();
	pane(0, IB_GUI_DOWN); /* Alpha: its preview spends the token */
	assert(st(0).preview_row == R_ALPHA);
	pane(1, IB_GUI_DOWN);
	pane(1, IB_GUI_DOWN); /* Beta, waiting */
	pane(1, IB_GUI_CLICK);
	assert(st(1).use_pending == R_BETA);
	pane(1, IB_GUI_DOWN); /* moved on */
	assert(st(1).use_pending < 0);
	drawn();
	for(int k = 0; k < 4; k++) {
		pane(0, -1);
		pane(1, -1);
		drawn();
	}
	assert(saves == 1 && !strcmp(key(1), "Alpha.png"));
	screen_skins_owner_close(0);
	screen_skins_owner_close(1);
	puts("PASS E2 budget: a Use that waits for its decode finishes when the decode lands (never two reads in a frame); moving away cancels it");
}

/* ---- S: a failed save changes nothing ------------------------------------ */
static void test_save_failure(void) {
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	assert(screen_skins_owner_open(0));
	pane(0, IB_GUI_DOWN);
	drawn();
	save_ok = false;
	pane(0, IB_GUI_CLICK);
	drawn();
	save_ok = true;
	assert(saves == 1 && st(0).save_failed);
	assert(!key(0)[0] && tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char);
	char* text = json_serialize_to_string(gstate.config_user.root);
	assert(text && !strcmp(text, "{}")); /* the whole tree put back */
	json_free_serialized_string(text);
	/* The next Use works and clears the message. */
	pane(0, IB_GUI_CLICK);
	assert(!st(0).save_failed && !strcmp(key(0), "Alpha.png"));
	screen_skins_owner_close(0);
	puts("PASS S save failure: nothing worn, config tree restored, \"Could not save\" shown; the next Use works");
}

/* ---- P: the pointer rule ----------------------------------------------- */
static void settle(unsigned owner, int t) {
	pane_at(owner, -1, t);
	drawn();
	pane_at(owner, -1, t);
	drawn();
}

static void test_pointer_rule(void) {
	unsigned f0 = check_fails;
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	/* Player 2 wears Delta, so neither Default nor Alpha is "in use". */
	assert(config_set_string(&gstate.config_user, player_skin_config_key(1),
							 "Delta.png"));
	assert(tex_player_skin_load(PLAYER_SKIN_SLOT_P2, "Delta.png"));
	assert(screen_skins_owner_open(1) && st(1).sel == R_DELTA);
	for(int k = 0; k < R_DELTA; k++) { /* pointer off: up to Default */
		pane(1, IB_GUI_UP);
		drawn();
	}
	pane(1, IB_GUI_DOWN); /* Alpha focused, list at the top */
	drawn();
	assert(st(1).sel == R_ALPHA && st(1).top == 0);
	/* 1: the pointer rests on Alpha (visible row 1), the D-pad moves the
	 *    focus UP to Default. A acts on the rested row (Alpha) only, never
	 *    on Default. */
	settle(1, 1);
	float x, y;
	pane_point(1, 1, &x, &y);
	pane_f(1, frame(IB_GUI_UP, true, x, y));
	drawn();
	assert(st(1).sel == R_DEFAULT);
	for(int k = 0; k < 3; k++) {
		pane_f(1, frame(-1, true, x, y));
		drawn();
	}
	assert(st(1).sel == R_DEFAULT && "a still pointer took the focus back");
	pane_f(1, frame(IB_GUI_CLICK, true, x, y));
	drawn();
	pane_f(1, frame(-1, true, x, y)); /* its decode, if it had to wait */
	drawn();
	assert(strcmp(key(1), "") && "A acted on the D-pad focus (Default)");
	assert(!strcmp(key(1), "Alpha.png") && saves == 1);
	/* 2: pointer arrives on a row and A in the same frame: nothing. */
	pane_at(1, -1, T_BOX);
	drawn();
	unsigned before = saves;
	pane_at(1, IB_GUI_CLICK, 0); /* Default, arriving now */
	drawn();
	assert(saves == before && !strcmp(key(1), "Alpha.png"));
	assert(st(1).use_pending < 0);
	/* 3: blank space, the preview box, the scroll bar, the Move legend:
	 *    A does nothing, no fallback to the focused row. */
	int blanks[] = {T_BOX, T_BAR};
	for(int b = 0; b < 2; b++) {
		settle(1, blanks[b]);
		pane_at(1, IB_GUI_CLICK, blanks[b]);
		drawn();
		assert(saves == before);
	}
	struct input_player_frame card = frame(-1, true, 80, PANE_H + 30);
	pane_f(1, card);
	drawn();
	card.pressed[IB_GUI_CLICK] = true;
	pane_f(1, card);
	drawn();
	assert(saves == before);
	/* 3 (r2, Sol R-UI07a P1-2): the hint row is not a target either: the
	 *    pointer rested on the Close cell, then a fresh A: nothing. */
	{
		struct gutil_button_bounds leave;
		struct input_player_frame lf = frame(-1, true, 0, 0);
		CHECK(screen_skins_test_leave_cell(1, &lf, 0, PANE_H, PANE_W, PANE_H,
										   &leave), "3: the pane draws no Close cell");
		lf.pointer_x = leave.x + leave.width / 2.0F;
		lf.pointer_y = leave.y + leave.height / 2.0F;
		for(int k = 0; k < 2; k++) {
			pane_f(1, lf);
			drawn();
		}
		lf.pressed[IB_GUI_CLICK] = lf.down[IB_GUI_CLICK] = true;
		CHECK(pane_f(1, lf) == SKINS_OWNER_STAY && st(1).open,
			  "3: A over the hint row's Close cell closed the picker");
		drawn();
		CHECK(saves == before, "3: A over the hint row wrote the config");
		if(!st(1).open) { /* RED path: put the picker back where it was */
			assert(screen_skins_owner_open(1));
			for(int k = 0; k < 8; k++) {
				pane(1, IB_GUI_UP);
				drawn();
			}
			pane(1, IB_GUI_DOWN);
			drawn();
		}
	}
	/* 4: pointer lost for one frame with a D-pad press, back over a row:
	 *    A does nothing (the rest restarts). */
	settle(1, 2);
	int sel_before_loss = st(1).sel;
	pane(1, IB_GUI_UP); /* lost + D-pad */
	drawn();
	CHECK(st(1).sel == sel_before_loss,
		  "4: the D-pad in the pointer-loss frame moved the focus");
	pane_at(1, IB_GUI_CLICK, 2);
	drawn();
	assert(saves == before);
	/* ... and A IN the frame the pointer is lost: nothing either (no
	 * fallback to the focused row that frame; Default is usable here). */
	settle(1, 0);
	assert(st(1).sel == R_DEFAULT && st(1).usable);
	pane(1, IB_GUI_CLICK);
	drawn();
	assert(saves == before && !strcmp(key(1), "Alpha.png"));
	/* A direction pressed with A: nothing. */
	settle(1, 2);
	struct input_player_frame both = frame(IB_GUI_CLICK, true, 0, 0);
	pane_point(1, 2, &both.pointer_x, &both.pointer_y);
	both.pressed[IB_GUI_DOWN] = true;
	pane_f(1, both);
	drawn();
	assert(saves == before);
	/* 5: pointer OFF screen: D-pad + A work, for Classic and GameCube too. */
	static const enum input_category cats[] = {INPUT_CAT_NUNCHUK,
		INPUT_CAT_CLASSIC_CONTROLLER, INPUT_CAT_GAMECUBE};
	for(int c = 0; c < 3; c++) {
		struct input_player_frame f = frame(IB_GUI_UP, false, 0, 0);
		f.category = cats[c];
		pane_f(1, f);
		drawn();
		pane_f(1, frame(-1, false, 0, 0));
		drawn();
	}
	/* From wherever focus is, go to Default and use it with A. */
	for(int k = 0; k < 8; k++) {
		pane(1, IB_GUI_UP);
		drawn();
	}
	assert(st(1).sel == R_DEFAULT);
	struct input_player_frame gc = frame(IB_GUI_CLICK, false, 0, 0);
	gc.category = INPUT_CAT_GAMECUBE;
	pane_f(1, gc);
	assert(saves == before + 1 && !key(1)[0]);
	/* A settled pointer on a row + fresh A uses that row (the rule's yes). */
	settle(1, 1);
	pane_at(1, IB_GUI_CLICK, 1);
	drawn();
	for(int k = 0; k < 2; k++) {
		pane(1, -1);
		drawn();
	}
	assert(saves == before + 2 && !strcmp(key(1), "Alpha.png"));
	/* 6: each owner's input acts only in its own pane: owner 0's picker is
	 *    not open, and owner 1's frames never reach it; a P2 pointer in the
	 *    TOP half is not on P2's page. */
	assert(!screen_skins_owner_active(0));
	assert(screen_skins_owner_update(0, &gc, 0, 0, PANE_W, PANE_H)
		   == SKINS_OWNER_STAY);
	assert(screen_skins_owner_open(0));
	unsigned keep = saves;
	{
		/* (r2) Player 2's pointer resting over Player 1's row 2 (TOP half):
		 * not a pointer on Player 2's page, and Player 1's picker never sees
		 * it; neither focus moves. */
		int s0 = st(0).sel, s1 = st(1).sel;
		float tx, ty;
		pane_point(0, 2, &tx, &ty);
		assert(ty < PANE_H);
		for(int k = 0; k < 3; k++) {
			pane_f(1, frame(-1, true, tx + (float)k, ty));
			drawn();
			CHECK(!st(1).pointer_available,
				  "6: Player 2's pointer in Player 1's pane read as on Player 2's page");
		}
		CHECK(st(0).sel == s0 && st(1).sel == s1,
			  "6: a Player 2 pointer in Player 1's pane moved a focus");
		CHECK(saves == keep, "6: a Player 2 pointer in Player 1's pane wrote");
	}
	pane_f(0, frame(IB_GUI_DOWN, false, 0, 0));
	drawn();
	assert(st(0).sel == R_ALPHA && st(1).sel == R_ALPHA);
	pane_f(1, frame(IB_GUI_DOWN, false, 0, 0));
	drawn();
	assert(st(0).sel == R_ALPHA && st(1).sel == R_BAD);
	assert(saves == keep);
	/* Close: the hint cell needs the same rest. */
	assert(pane(1, IB_INVENTORY) == SKINS_OWNER_DONE);
	screen_skins_owner_close(1);
	assert(pane(0, IB_HOME) == SKINS_OWNER_DONE);
	screen_skins_owner_close(0);
	if(check_fails == f0)
		puts("PASS P pointer rule: only the rested target acts; same-frame arrival, blank space, box, bar, pointer loss and a held direction do nothing; off screen D-pad + A for Nunchuk/Classic/GameCube; each owner's input only in its own pane");
}

/* ---- R: the split route and the online gate ------------------------------ */
static enum local_pause_result pause_press(struct client_session* s, int b) {
	struct input_player_frame f = {.connected = true,
		.category = INPUT_CAT_GAMECUBE};
	if(b >= 0)
		f.pressed[b] = true;
	enum local_pause_result r = local_pause_update(&s->pause, s, &f, 0,
		s->pause.host ? 0 : PANE_H, PANE_W, PANE_H);
	drawn();
	return r;
}

static void test_route(void) {
	config_reset();
	saves = 0;
	gstate.remote_session = false;
	struct client_session g = {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED};
	assert(local_pause_open(&g.pause, false));
	pause_press(&g, IB_GUI_DOWN); /* STATS-SCREEN: Achievements, then Options */
	pause_press(&g, IB_GUI_DOWN);
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	/* My options: Speed, Invert / Hints, Controls / Skins, Done. */
	assert(screen_owner_options_test_enabled(1, MY_SKINS));
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	assert(screen_owner_options_test_focus(1) == MY_SKINS);
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_SKINS);
	assert(screen_skins_owner_active(1) && !screen_skins_owner_active(0));
	assert(st(1).player == 1 && !st(1).solo);
	/* Owner input through local_pause: Down previews, A uses. */
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_CLICK);
	assert(!strcmp(key(1), "Alpha.png") && !key(0)[0]);
	/* Close -> back on My options' Skins row, the pause still open. */
	assert(pause_press(&g, IB_INVENTORY) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS && g.pause.open);
	assert(!screen_skins_owner_active(1)
		   && screen_owner_options_test_focus(1) == MY_SKINS);
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW_P2) == &texture_mob_char);
	/* Forced close: the pause dropped with the picker open frees it. */
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_SKINS);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, -1);
	assert(tex_player_skin_faces(1));
	local_pause_reset(&g.pause);
	assert(!screen_skins_owner_active(1) && !tex_player_skin_faces(1));
	assert(tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW_P2) == &texture_mob_char);
	/* A pause zeroed WITHOUT local_pause_reset (client_session.c) leaves the
	 * picker; the next open of that owner's pause frees it. */
		assert(local_pause_open(&g.pause, false));
	pause_press(&g, IB_GUI_DOWN); /* STATS-SCREEN: Achievements, then Options */
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_CLICK);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_CLICK);
	assert(screen_skins_owner_active(1));
	g.pause = (struct local_pause) {0};
	assert(local_pause_open(&g.pause, false));
	assert(!screen_skins_owner_active(1) && !tex_player_skin_faces(1));
	/* Online gate: Skins rows shown but closed; no picker, no file. */
	gstate.remote_session = true;
	scans = reads = 0;
	assert(!screen_skins_available() && !screen_skins_owner_open(1));
		pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_CLICK);
	assert(g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	assert(!screen_owner_options_test_enabled(1, MY_SKINS));
	assert(scans == 0 && reads == 0);
	gstate.remote_session = false;
	local_pause_reset(&g.pause);
	puts("PASS R route: My options' Skins row opens the owner's picker in the pane; Close returns to that row; a dropped pause frees it; online the Skins rows are closed and nothing is read");
}

/* ---- R2 (UIINTEG-FIX2): back from Skins with the pointer lowered --------- */
static enum local_pause_result pause_pt(struct client_session* s, int b,
										bool pointer, float x, float y) {
	struct input_player_frame f = frame(b, pointer, x, y);
	enum local_pause_result r = local_pause_update(&s->pause, s, &f, 0,
		s->pause.host ? 0 : PANE_H, PANE_W, PANE_H);
	drawn();
	return r;
}

static void test_route_pointer_return(void) {
	unsigned f0 = check_fails;
	config_reset();
	gstate.remote_session = false;
	struct client_session g = {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED};
		assert(local_pause_open(&g.pause, false));
	pause_press(&g, IB_GUI_DOWN);
	pause_press(&g, IB_GUI_DOWN);
	assert(pause_press(&g, IB_GUI_CLICK) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS);
	/* My options' Skins cell, in screen pixels of Player 2's pane. */
	struct gutil_button_bounds cells[7];
	int n = 0;
	assert(screen_owner_options_test_layout(OWNER_OPTIONS_MINE, 0, 0, PANE_W,
											PANE_H, NULL, cells, &n)
		   && n > MY_SKINS);
	float sx = cells[MY_SKINS].x + cells[MY_SKINS].width / 2.0F;
	float sy = cells[MY_SKINS].y + cells[MY_SKINS].height / 2.0F + PANE_H;
	/* The pointer appears over blank space, moves onto Skins, rests, A. */
	pause_pt(&g, -1, true, 2.0F, PANE_H + 2.0F);
	pause_pt(&g, -1, true, sx, sy);
	assert(screen_owner_options_test_focus(1) == MY_SKINS
		   && screen_owner_options_test_cursor(1));
	assert(pause_pt(&g, IB_GUI_CLICK, true, sx, sy) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_SKINS);
	/* The Remote is lowered in the picker, then Close. */
	pause_pt(&g, -1, false, 0, 0);
	assert(g.pause.page == LOCAL_PAUSE_OWNER_SKINS);
	assert(pause_pt(&g, IB_INVENTORY, false, 0, 0) == LOCAL_PAUSE_NONE
		   && g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
		   && screen_owner_options_test_focus(1) == MY_SKINS);
	/* The return frame draws no cursor cached from before Skins. */
	CHECK(!screen_owner_options_test_cursor(1),
		  "My options kept the cursor cached from before Skins");
	/* The first D-pad press back moves the highlight off Skins. */
	pause_pt(&g, IB_GUI_UP, false, 0, 0);
	CHECK(g.pause.page == LOCAL_PAUSE_OWNER_OPTIONS
			  && screen_owner_options_test_focus(1) != MY_SKINS,
		  "the first D-pad press after Skins did not move the highlight");
	CHECK(!screen_owner_options_test_cursor(1),
		  "a cursor is drawn with the pointer off screen");
	/* ...and back down, A opens Skins again (D-pad + A, pointer off). */
	pause_pt(&g, IB_GUI_DOWN, false, 0, 0);
	CHECK(screen_owner_options_test_focus(1) == MY_SKINS,
		  "Down did not return to Skins");
	pause_pt(&g, IB_GUI_CLICK, false, 0, 0);
	CHECK(g.pause.page == LOCAL_PAUSE_OWNER_SKINS,
		  "A on Skins (pointer off) did not open the picker");
	local_pause_reset(&g.pause);
	assert(!screen_skins_owner_active(1));
	if(check_fails == f0)
		puts("PASS R2 back from Skins (pointer): Skins opened by the pointer, Remote lowered, Close -> My options draws no stale cursor on the return frame; the first D-pad press moves the highlight and D-pad + A reopen Skins");
}

/* ---- P (r2): the solo page's loss frame ends on Back ---------------------- */
static void solo_point(int t, float* x, float* y) {
	struct gutil_button_bounds targets[11];
	screen_skins_test_layout(true, 0, 0, 640, 480, NULL, NULL, targets, NULL);
	*x = targets[t].x + targets[t].width / 2.0F;
	*y = targets[t].y + targets[t].height / 2.0F;
}
static bool solo_f(struct input_player_frame f) {
	bool done = screen_skins_test_solo_update(&f);
	drawn();
	return done;
}
static void solo_leave(void) {
	for(int k = 0; k < 4 && st(0).open; k++)
		solo(IB_INVENTORY);
	assert(!st(0).open);
}

static void test_pointer_loss_solo(void) {
	unsigned f0 = check_fails;
	config_reset();
	saves = 0;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	screen_skins_test_solo_open();
	/* The pointer comes onto row 3 (Beta_Two) and rests there. */
	float x, y;
	solo_point(3, &x, &y);
	for(int k = 0; k < 3; k++)
		solo_f(frame(-1, true, x + (float)k, y));
	int sel = st(0).sel;
	/* 4: lost for one frame WITH a D-pad press: the focus does not step. */
	CHECK(!solo_f(frame(IB_GUI_DOWN, false, 0, 0)) && st(0).sel == sel,
		  "4 solo: the D-pad in the pointer-loss frame moved the focus");
	/* ... and the highlight ended on Back: A (pointer off) leaves, writing
	 * nothing and wearing nothing. */
	CHECK(solo_f(frame(IB_GUI_CLICK, false, 0, 0)),
		  "4 solo: after the loss frame A did not answer Back");
	CHECK(saves == 0 && !key(0)[0]
			  && tex_player_skin(PLAYER_SKIN_SLOT_P1) == &texture_mob_char,
		  "4 solo: after the loss frame A used a skin");
	if(st(0).open)
		solo_leave();
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	config_reset();
	saves = 0;
	/* 3 solo: the Back hint cell, rested, then A: nothing. */
	screen_skins_test_solo_open();
	struct gutil_button_bounds leave;
	struct input_player_frame lf = frame(-1, true, 0, 0);
	CHECK(screen_skins_test_leave_cell(0, &lf, 0, 0, 640, 480, &leave),
		  "3 solo: no Back hint cell");
	lf.pointer_x = leave.x + leave.width / 2.0F;
	lf.pointer_y = leave.y + leave.height / 2.0F;
	solo_f(lf);
	solo_f(lf);
	lf.pressed[IB_GUI_CLICK] = lf.down[IB_GUI_CLICK] = true;
	CHECK(!solo_f(lf) && st(0).open,
		  "3 solo: A over the hint row's Back cell left the page");
	if(st(0).open)
		solo_leave();
	CHECK(saves == 0, "3 solo: the hint row wrote");
	if(check_fails == f0)
		puts("PASS P2 (r2) solo loss frame: the D-pad is ignored and the highlight ends on Back; the hint row's Back cell is not a target");
}

/* ---- T (r2): forced closes through the production callers ---------------- */
static void pane_picker_up(struct client_session* g) {
	assert(local_pause_open(&g->pause, false));
	pause_press(g, IB_GUI_DOWN); /* STATS-SCREEN: Achievements, then Options */
	pause_press(g, IB_GUI_DOWN);
	pause_press(g, IB_GUI_CLICK); /* Options... -> My options */
	pause_press(g, IB_GUI_DOWN);
	pause_press(g, IB_GUI_DOWN);
	pause_press(g, IB_GUI_CLICK); /* Skins */
	assert(g->pause.page == LOCAL_PAUSE_OWNER_SKINS && screen_skins_owner_active(1));
	for(int k = 0; k < 4; k++)
		pause_press(g, k < 3 ? IB_GUI_DOWN : -1); /* a preview + faces */
	assert(tex_player_skin_faces(1)
		   && tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW_P2) != &texture_mob_char);
}
static bool pane_picker_freed(void) {
	return !screen_skins_owner_active(1) && !tex_player_skin_faces(1)
		&& tex_player_skin(PLAYER_SKIN_SLOT_PREVIEW_P2) == &texture_mob_char;
}

static void test_forced_close(void) {
	unsigned f0 = check_fails;
	config_reset();
	saves = 0;
	gstate.remote_session = false;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	struct client_session* g = &gstate.players[1];
	struct client_session keep1 = *g;
	*g = (struct client_session) {.local_ticket = 3, .local_generation = 4,
		.local_bound = true, .local_phase = CLIENT_GUEST_ATTACHED,
		.visible_window = -1, .deferred_reopen_window = -1};
	/* The host leaves (world teardown) while Player 2's picker is open: the
	 * reset clears both sessions' windows and pauses (client_interface ->
	 * client_session_clear_windows); the picker goes with it, at once. */
	pane_picker_up(g);
	client_session_clear_windows(&gstate.players[0]);
	client_session_clear_windows(g);
	CHECK(pane_picker_freed(), "T1: a world teardown kept Player 2's picker (list/preview/faces)");
	CHECK(saves == 0 && !key(1)[0], "T1: the teardown wrote a choice");
	local_pause_reset(&g->pause);
	screen_skins_owner_close(1);
	/* Player 2's controller is lost while the picker is open: the recovery
	 * card takes the owner's input (local_menu_host_recovery_frame); the
	 * picker is closed and freed, the pause stays on My options. */
	pane_picker_up(g);
	struct input_player_frame lost = {.connected = false,
		.category = INPUT_CAT_NUNCHUK};
	CHECK(local_menu_host_recovery_frame(g, 1, &lost, 0, PANE_H, PANE_W, PANE_H),
		  "T2: the recovery gate did not take a lost controller");
	CHECK(pane_picker_freed(), "T2: a controller loss kept Player 2's picker");
	CHECK(g->pause.open && g->pause.page == LOCAL_PAUSE_OWNER_OPTIONS,
		  "T2: after a controller loss the pause is not back on My options");
	CHECK(saves == 0 && !key(1)[0], "T2: the controller loss wrote a choice");
	local_pause_reset(&g->pause);
	screen_skins_owner_close(1);
	g->menu_host = (struct local_menu_host) {0};
	/* A disconnected owner frame reaching the picker closes it too. */
	pane_picker_up(g);
	struct input_player_frame off = {.connected = false};
	local_pause_update(&g->pause, g, &off, 0, PANE_H, PANE_W, PANE_H);
	CHECK(pane_picker_freed() && g->pause.page == LOCAL_PAUSE_OWNER_OPTIONS,
		  "T3: a disconnected owner frame left the picker open");
	local_pause_reset(&g->pause);
	screen_skins_owner_close(1);
	/* The solo page: Player 1's controller lost -> the page closes, frees,
	 * writes nothing. */
	screen_skins_test_solo_open();
	for(int k = 0; k < 3; k++)
		solo(-1);
	assert(tex_player_skin_faces(0));
	struct input_player_frame solo_lost = {.connected = false};
	CHECK(screen_skins_test_solo_update(&solo_lost) && !st(0).open
			  && !tex_player_skin_faces(0),
		  "T4: the solo page kept its picker on a controller loss");
	if(st(0).open)
		solo_leave();
	/* The solo page from Pause, torn down with the world: the screen moved
	 * to the loading screen first; the picker it left goes with Player 1's
	 * windows. */
	screen_skins_test_solo_open();
	for(int k = 0; k < 3; k++)
		solo(-1);
	struct screen* was = gstate.players[0].current_screen;
	gstate.players[0].current_screen = &screen_load_world;
	client_session_clear_windows(&gstate.players[0]);
	CHECK(!st(0).open && !tex_player_skin_faces(0),
		  "T5: a world teardown kept the solo page's picker after the page was gone");
	gstate.players[0].current_screen = was;
	if(st(0).open)
		solo_leave();
	CHECK(saves == 0, "T: a forced close wrote the config");
	*g = keep1;
	if(check_fails == f0)
		puts("PASS T forced closes: world teardown (pane + solo page), controller loss (recovery gate, disconnected frame, solo) close the picker and free list, preview and faces at once; nothing written");
}

/* ---- M (r2): an allocation failure never marks a good PNG unusable ------- */
static void test_alloc_failure(void) {
	unsigned f0 = check_fails;
	config_reset();
	saves = 0;
	gstate.remote_session = false;
	tex_player_skin_load(PLAYER_SKIN_SLOT_P1, NULL);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	assert(screen_skins_owner_open(1) && st(1).sel == R_DEFAULT);
	uint32_t bad0 = st(1).bad; /* the header scan: Bad.png (64x64) only */
	assert(bad0 == 1u << (R_BAD - 1));
	/* The face sheet cannot be created (first face, Alpha). */
	tex_player_skin_test_fail_uploads(1);
	pane(1, -1);
	drawn();
	CHECK(tex_player_skin_test_fail_left() == 0, "M: the first face decode did not reach the upload");
	tex_player_skin_test_fail_uploads(0);
	CHECK(st(1).bad == bad0, "M1: a face-sheet allocation failure marked a good PNG unusable");
	CHECK(!(st(1).faces & 1u), "M1: a face counted as cached after the sheet failed");
	int frames = 0;
	while(!(st(1).faces & 1u) && frames < 240) {
		pane(1, -1);
		drawn();
		frames++;
	}
	CHECK(st(1).faces & 1u, "M1: the face was never retried");
	CHECK(st(1).bad == bad0, "M1: the retry marked a row unusable");
	/* The preview slot cannot be allocated (sheet exists, Alpha focused). */
	for(int k = 0; k < 8; k++) { /* let the visible faces finish */
		pane(1, -1);
		drawn();
	}
	tex_player_skin_test_fail_uploads(1);
	pane(1, IB_GUI_DOWN);
	drawn();
	CHECK(tex_player_skin_test_fail_left() == 0, "M2: the preview decode did not reach the upload");
	tex_player_skin_test_fail_uploads(0);
	CHECK(st(1).sel == R_ALPHA, "M2: Down did not focus Alpha");
	{ /* R-UI07b N1: a preview-slot failure backs off like the sheet's --
	   * the next frame neither reads nor decodes the focused row again. */
		unsigned r0 = reads;
		pane(1, -1);
		drawn();
		CHECK(reads == r0,
			  "M2: the frame after a preview-slot allocation failure read and decoded the row again (no back-off)");
	}
	CHECK(!(st(1).bad & 1u) && st(1).status == 0,
		  "M2: a preview-slot allocation failure marked a good PNG unusable");
	CHECK(st(1).preview_row != R_ALPHA, "M2: a failed preview counted as loaded");
	frames = 0;
	while(st(1).preview_row != R_ALPHA && frames < 240) {
		pane(1, -1);
		drawn();
		frames++;
	}
	CHECK(st(1).preview_row == R_ALPHA, "M2: the preview was never retried");
	pane(1, IB_GUI_CLICK);
	drawn();
	CHECK(saves == 1 && !strcmp(key(1), "Alpha.png"),
		  "M2: after the retry Use did not save and wear Alpha");
	screen_skins_owner_close(1);
	tex_player_skin_load(PLAYER_SKIN_SLOT_P2, NULL);
	if(check_fails == f0)
		puts("PASS M allocation failure: a face-sheet or preview-slot allocation failure keeps the row usable, is retried later, and the skin can then be used");
}

/* ---- L: layout ---------------------------------------------------------- */
static bool inside(struct gutil_button_bounds in, struct gutil_button_bounds out) {
	return in.x >= out.x && in.y >= out.y && in.x + in.width <= out.x + out.width
		&& in.y + in.height <= out.y + out.height;
}

static void test_layout(void) {
	for(int solo_page = 0; solo_page < 2; solo_page++)
		for(int oy = 0; oy <= (solo_page ? 0 : PANE_H); oy += PANE_H) {
			int h = solo_page ? 480 : PANE_H;
			struct gutil_button_bounds safe, card, t[11];
			int rows = 0;
			assert(screen_skins_test_layout(solo_page, 0, oy, 640, h, &safe,
											&card, t, &rows));
			assert(rows == (solo_page ? 5 : 3));
			assert(safe.x == 32 && safe.y == oy + 24 && safe.width == 576);
			struct gutil_button_bounds above = safe;
			above.height -= MENU_CONFIRM_HINT_BAND_H;
			assert(inside(card, above));
			for(int k = 0; k < 11; k++) {
				if(!t[k].width)
					continue;
				assert(inside(t[k], card));
				for(int j = k + 1; j < 11; j++)
					if(t[j].width)
						assert(t[k].x + t[k].width <= t[j].x
							   || t[j].x + t[j].width <= t[k].x
							   || t[k].y + t[k].height <= t[j].y
							   || t[j].y + t[j].height <= t[k].y);
			}
			for(int k = 0; k < rows; k++)
				assert(t[k].width % (2 * GFX_GUI_SCALE) == 0
					   && t[k].width <= 200 * GFX_GUI_SCALE);
			if(solo_page)
				assert(t[T_USE].width && t[T_BACK].width && t[T_P1].width);
			else
				assert(!t[T_USE].width && !t[T_P1].width);
		}
	puts("PASS L layout: solo and both panes inside the safe rect above the hint band; rows/buttons/box/bar inside the card, never overlapping; rows are button-row sized");
}

int main(void) {
	assert(glfwInit());
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
	GLFWwindow* gl = glfwCreateWindow(32, 32, "skin picker", NULL, NULL);
	assert(gl);
	glfwMakeContextCurrent(gl);
	assert(glewInit() == GLEW_OK);

	char root[128];
	test_fixture_dir("test_ui_lock_skin_picker_tmp", root, sizeof(root));
	assert(MKDIR(root) == 0 && CHDIR(root) == 0);
	assert(MKDIR("assets") == 0 && MKDIR("assets/mob") == 0);
	assert(MKDIR(PLAYER_SKIN_DIR) == 0);
	put_skin("assets/mob/char.png", 64, 32, 10, -1);
	put_skin(PLAYER_SKIN_DIR "/Alpha.png", 64, 32, 30, -1);
	put_skin(PLAYER_SKIN_DIR "/Bad.png", 64, 64, 40, -1);
	put_skin(PLAYER_SKIN_DIR "/Beta_Two.png", 64, 32, 50, -1);
	put_broken(PLAYER_SKIN_DIR "/Broken.png");
	put_skin(PLAYER_SKIN_DIR "/Charlie.png", 64, 32, 70, -1);
	put_skin(PLAYER_SKIN_DIR "/Delta.png", 64, 32, 90, -1);
	put_skin(PLAYER_SKIN_DIR "/Hat.png", 64, 32, 110, 200);
	config_reset();
	assert(config_set_string(&gstate.config_user, "paths.texturepack", "assets"));
	(void)tex_init();
	assert(texture_mob_char.data && texture_mob_char.data[0] == 10);

	test_solo_preview_use_cancel();
	test_solo_switch();
	test_two_owners();
	test_pending_use();
	test_save_failure();
	test_pointer_rule();
	test_route();
	test_route_pointer_return();
	test_pointer_loss_solo();
	test_forced_close();
	test_alloc_failure();
	test_layout();
	if(check_fails) {
		printf("test_ui_lock_skin_picker: %u round-2 check(s) FAILED\n", check_fails);
		return 1;
	}

	json_value_free(gstate.config_user.root);
	gstate.config_user.root = NULL;
	assert(CHDIR("..") == 0);
	test_fixture_dir_cleanup(root);
	glfwDestroyWindow(gl);
	glfwTerminate();
	puts("test_ui_lock_skin_picker: ALL PASS");
	return 0;
}
