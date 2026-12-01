/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
/* UI card 09 (tmp/jobs/ui-overhaul-1117/plan/BUILD-PLAN.md card 09;
 * DESIGN-LOCK "Backup + convert old world": Astra's choice
 * bB-astra-convert.png, Fable's bB-fable-convert-{progress,done}.png): the
 * back-up-and-convert screen on card 01's light card, driven through the
 * REAL screen_convert_backup.c (its update, render2D and the copy/convert
 * engines; the convert-only mailbox's server half is played here exactly as
 * test_import_convert_notice does).
 *
 *   A  safe start: "Back up before converting?", the world's row, Back up &
 *      convert / Convert only / Back in ONE row (200/192/104 px, Back last),
 *      Back focused; Left/Right and Up/Down move along the row; the hint row
 *      is Move / Select / Back inside the safe area; pointer loss returns the
 *      highlight to Back and a reacquired sprite over a job button + Select
 *      on that frame starts nothing (only a later, fresh press does);
 *   B  stage-specific actions: while CONVERTING (step 2) and while a
 *      failed or cancelled backup is cleaned up there are NO buttons, no
 *      hint row and no answers (A, 1, Home do nothing); the stage line names
 *      the step (wave 2: without a percent, the bar carries it); repainting
 *      consumes no copy step and starts no SD query;
 *   W  (wave 2, plan DESIGN-BUILD-1122 R2.6; bB-fable-convert-progress.png)
 *      while the card is checked and the backup is copied (step 1) there is
 *      ONE Cancel button, the card's width, highlighted, drawn where the
 *      pointer hits, and the hint row Move / Select / Cancel; A (pointer off,
 *      or the sprite on the button), 1 and Home cancel, A with the sprite
 *      elsewhere does not, from the FIRST working frame (review r1: no
 *      time guard); Cancel removes the unfinished
 *      backup, leaves the original byte-identical and returns to the list;
 *      the world's row carries the world-type icon and "World converted"
 *      has two body lines;
 *   C  backed up vs skipped: Done after a backup says "Backup copy  Saved"
 *      and names the folder world_copy really published; Convert only says
 *      "None made" and names no folder; a backup that vanished says "Not
 *      found"; Play world exists only on Done / Finishes when you play;
 *   D  failed vs completed: a failed backup (Convert only / Back, Back
 *      focused) and a failed conversion (Back only, no Move hint, "Not
 *      ready") never offer Play world;
 *   H  draw == hit: every button's Beta row is drawn exactly at the rect the
 *      pointer hit-tests, for 3, 2 and 1 buttons, 4:3 and 16:9.
 * Round 2 (Sol R-UI09a):
 *   P  (P1-1, card 01's destructive rule) with the pointer on screen, Back up
 *      & convert / Convert only fire only after the sprite rested on them for
 *      one full frame with A up, then a fresh A: never on the first pointer
 *      sample of the ask, never on the first frame of the backup error
 *      (pointer lost during the backup or not), never with A held through
 *      the settle frame; with the pointer off screen the D-pad + A still work;
 *   E  (P1-2, CONVERT-BACKUP-GONE) the REAL server_local_convert_service: a
 *      Back up & convert request whose published backup was removed (or is
 *      marked unfinished) before the worker takes it converts NOTHING -- the
 *      original's files stay byte-identical and the screen says why, Back
 *      only; with the backup intact the worker does run the chain;
 *   G  (P2-3) the chunk check never reports 100% when a chunk read aborted;
 *   I  (P2-4) a long world name keeps its "(backup 2)" suffix visible: the
 *      base name is cut with "..." before it, and the line fits the card.
 * Round 3 (Sol R-UI09b, CONVERT-BACKUP-GONE r3):
 *   E  also refuses a backup removed AT the worker's check point (after its
 *      journal read, right before the first operation that can modify the
 *      original), a same-name replacement folder whose level.dat is not the
 *      one world_copy wrote (identity = size + SHA-256), and the same bytes
 *      moved to another folder (not accepted by path);
 *   S  the request is typed: names holding 0x1F round-trip whole, the worker
 *      never splits a name, SHA-256 known answer.
 */
#include <assert.h>
#include "support/beta_font_widths.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#endif

#include <m-lib/m-string.h>

#include "support/test_fixture_dir.h"
#include "cNBT/nbt.h"
#include "config.h"
#include "game/game_state.h"
#include "game/gui/import_convert_notice.h"
#include "game/gui/menu_header.h"
#include "game/gui/screen.h"
#include "graphics/gfx_settings.h"
#include "graphics/gui_util.h"
#include "lodepng/lodepng.h"
#include "network/level_archive.h"
#include "network/region_archive.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_local_state.h"
#include "network/world_copy.h"
#include "parson/parson.h"
#include "platform/gfx.h"
#include "platform/input.h"
#include "platform/input_glyph.h"
#include "platform/texture.h"

/* ---- hooks (CAVEWII_CLIENT_INTERFACE_TEST) ------------------------------- */
void screen_convert_backup_test_set_volume(int mode, uint64_t free_bytes,
										   uint32_t cluster_bytes);
int screen_convert_backup_test_state(void);
int screen_convert_backup_test_text(const char** title, char lines[3][192],
									const char* labels[3], int* button_count,
									int* selected);
bool screen_convert_backup_test_press(int k);
void screen_convert_backup_test_tick(void);
int screen_convert_backup_test_percent(void);
unsigned screen_convert_backup_test_steps_last_tick(void);
int screen_convert_backup_test_stage(char* label, size_t cap);
void screen_convert_backup_test_rows(const char** name, const char** name_status,
									 const char** backup_status);
int screen_convert_backup_test_layout(int width, int height, int rects[8][4]);
int screen_convert_backup_test_hit(float x, float y);
int screen_convert_backup_test_hints(const struct input_player_frame* f,
									 int width, int height,
									 const char* labels[5], bool* fits);
const char* screen_convert_backup_test_footer_back(void);
void gutil_test_set_font_widths(const uint8_t widths[256]);
enum {
	CB_ASK = 0, CB_VOLUME = 1, CB_COPYING = 2, CB_ERROR = 3, CB_CLEANING = 4,
	CB_CONVERTING = 5, CB_DONE = 6, CB_SAVE_PENDING = 7, CB_CONVERT_ERROR = 8
};
enum { ACT_BACKUP, ACT_NO_BACKUP, ACT_CANCEL, ACT_PLAY, ACT_BACK };
enum { R_CARD, R_TITLE, R_NAME, R_BACKUP, R_BAR, R_B0, R_B1, R_B2 };

/* ---- link-time doubles (target_link_options --wrap) ---------------------- */
#define MAXQ 4096
struct quad {
	const struct tex_gfx* tex;
	int x0, y0, x1, y1;
};
static struct quad quads[MAXQ];
static int nquads;
static const struct tex_gfx* bound;
static int frame_w = 640, frame_h = 480;
static struct input_player_frame frame0;
static bool edge[IB_COUNT];
static bool held[IB_COUNT];
static bool ptr_valid;
static float ptr_x, ptr_y;

void __wrap_gfx_bind_texture(struct tex_gfx* t) { bound = t; }
void __wrap_gfx_texture(bool enabled) { (void)enabled; }
void __wrap_gfx_blending(enum gfx_blend mode) { (void)mode; }
void __wrap_gfx_alpha_test(bool enabled) { (void)enabled; }
void __wrap_gfx_draw_quads(size_t n, const int16_t* v, const uint8_t* c,
						   const uint16_t* uv) {
	(void)c;
	(void)uv;
	if(n != 4 || nquads >= MAXQ)
		return;
	struct quad* q = &quads[nquads++];
	q->tex = bound;
	q->x0 = q->x1 = v[0];
	q->y0 = q->y1 = v[1];
	for(int k = 1; k < 4; k++) {
		if(v[3 * k] < q->x0) q->x0 = v[3 * k];
		if(v[3 * k] > q->x1) q->x1 = v[3 * k];
		if(v[3 * k + 1] < q->y0) q->y0 = v[3 * k + 1];
		if(v[3 * k + 1] > q->y1) q->y1 = v[3 * k + 1];
	}
}
void __wrap_gfx_draw_quads_flt(size_t n, const float* v, const uint8_t* c,
							   const float* uv) {
	(void)n; (void)v; (void)c; (void)uv;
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
	(void)player;
	*f = frame0;
}
void __wrap_audio_play_ui(uint16_t sound_id, float vol, float pitch) {
	(void)sound_id; (void)vol; (void)pitch;
}

/* ---- real pack font metrics (card 01's loader) --------------------------- */
static bool load_font(const char* path) {
	uint8_t widths[256];
	FILE* probe = fopen(path, "rb");
	if(!probe)
		return false;
	fclose(probe);
	unsigned char* px = NULL;
	unsigned w = 0, h = 0;
	assert(lodepng_decode32_file(&px, &w, &h, path) == 0);
	beta_font_widths_rgba(px, w, h, widths); /* gutil_reset_font's rule */
	free(px);
	gutil_test_set_font_widths(widths);
	return true;
}

static void make_frame(void) {
	frame0 = (struct input_player_frame) {.connected = true,
										  .category = INPUT_CAT_NUNCHUK};
	for(int b = 0; b < IB_COUNT; b++)
		frame0.glyphs[b] = -1;
	frame0.glyphs[IB_GUI_UP] = frame0.glyphs[IB_GUI_DOWN] = 24;
	frame0.glyphs[IB_GUI_LEFT] = frame0.glyphs[IB_GUI_RIGHT] = 24;
	frame0.glyphs[IB_GUI_CLICK] = 0;
	frame0.glyphs[IB_INVENTORY] = 2;
}

/* ---- the world fixture --------------------------------------------------- */
static char s_root[128];
static char s_world[256];
#define DIR_OLD "Old Quarry"
/* The level.dat name differs from the folder, so a folder guessed from the
 * name ("<name> (backup)") can never pass for the one world_copy made. */
#define WORLD_NAME "Quarry Days"

struct strip {
	bool generator, version;
};
static bool keep_tag(const nbt_node* node, void* aux) {
	const struct strip* st = aux;
	if(!node->name)
		return true;
	if(st->generator && !strcmp(node->name, "CaveWiiGenerator"))
		return false;
	if(st->version && !strcmp(node->name, "CaveWiiSaveVersion"))
		return false;
	return true;
}
/* test_import_convert_notice.c's make_world: a level.dat as Beta wrote it. */
static void make_world_at(const char* dir) {
	char region[300], path[300], big[320];
	assert((size_t)snprintf(s_world, sizeof s_world, "%s/%s", s_root, dir)
		   < sizeof s_world);
	assert(MKDIR(s_world) == 0);
	snprintf(region, sizeof region, "%s/region", s_world);
	assert(MKDIR(region) == 0);
	string_t world;
	string_init_set_str(world, s_world);
	struct level_archive level;
	assert(level_archive_create_new(&level, world, 173,
									(vec3) {0.5F, 65.62F, 0.5F}));
	nbt_node* v = nbt_find_by_path(level.data, LEVEL_CAVEWII_SAVE_VERSION.name);
	assert(v && v->type == TAG_INT);
	v->payload.tag_int = CAVEWII_SAVE_VERSION_LEGACY;
	struct strip st = {.generator = true, .version = true};
	level.data = nbt_filter_inplace(level.data, keep_tag, &st);
	snprintf(path, sizeof path, "%s/level.dat", s_world);
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(nbt_dump_file(level.data, f, STRAT_GZIP) == NBT_OK);
	assert(fclose(f) == 0);
	level_archive_discard(&level);
	string_clear(world);
	/* Several bounded copy frames, so a measured percent is observable. */
	snprintf(big, sizeof big, "%s/r.0.0.mcr", region);
	f = fopen(big, "wb");
	assert(f);
	for(int k = 0; k < 300000; k++)
		fputc(k * 7 & 0xFF, f);
	assert(fclose(f) == 0);
}
static void make_world(void) { make_world_at(DIR_OLD); }

static void remove_backup(void) {
	char backup[300];
	snprintf(backup, sizeof backup, "%s/%s (backup)", s_root, DIR_OLD);
	test_fixture_rm_rf(backup);
}

/* ---- the opener's load (Play world) -------------------------------------- */
static unsigned proceed_calls;
static char proceed_path[512];
static bool proceed_stub(const char* path) {
	proceed_calls++;
	snprintf(proceed_path, sizeof proceed_path, "%s", path);
	return true;
}

static void open_screen(void) {
	assert(screen_convert_backup_setup(s_world, WORLD_NAME, proceed_stub));
	screen_set(&screen_convert_backup);
	assert(screen_convert_backup_test_state() == CB_ASK);
	ptr_valid = false;
	memset(edge, 0, sizeof edge);
}

/* One update frame with these fresh edges (then released). */
static void frame(int b0, int b1) {
	memset(edge, 0, sizeof edge);
	if(b0 >= 0)
		edge[b0] = true;
	if(b1 >= 0)
		edge[b1] = true;
	screen_convert_backup.update(&screen_convert_backup, 1.0F / 60.0F);
	memset(edge, 0, sizeof edge);
}

static void render(void) {
	nquads = 0;
	screen_convert_backup.render2D(&screen_convert_backup, frame_w, frame_h);
}

struct text {
	const char* title;
	char lines[3][192];
	const char* labels[3];
	int n, count, sel;
	const char *name, *name_status, *backup_status;
};
static struct text text(void) {
	struct text t;
	t.n = screen_convert_backup_test_text(&t.title, t.lines, t.labels, &t.count,
										  &t.sel);
	screen_convert_backup_test_rows(&t.name, &t.name_status, &t.backup_status);
	return t;
}
static bool has_play(const struct text* t) {
	for(int k = 0; k < t->count; k++)
		if(t->labels[k] && !strcmp(t->labels[k], "Play world"))
			return true;
	return false;
}

/* The typed request (r3, CONVERT-BACKUP-GONE): the ORIGINAL world path and,
 * for Back up & convert only, the backup folder this flow published and its
 * identity (world_copy's level.dat fingerprint). */
static char req_world[512], req_backup[512];
static uint64_t req_backup_size;
static void read_request(const struct svin_convert_request* req) {
	snprintf(req_world, sizeof req_world, "%s", req->path);
	snprintf(req_backup, sizeof req_backup, "%s",
			 req->has_backup ? req->backup_path : "");
	req_backup_size = req->has_backup ? req->backup_level_size : 0;
	assert(!req->has_backup || req_backup[0]);
}
/* Serve the convert-only ticket as server_local_convert_service does; with
 * `vanish` the backup is removed AFTER the worker took the request. */
static void serve_convert_ex(enum svin_convert_outcome outcome, bool changed,
							 bool vanish) {
	uint64_t ticket = 0;
	const struct svin_convert_request* req = NULL;
	bool cancelled = true;
	assert(svin_convert_take_typed(&ticket, &req, &cancelled));
	read_request(req);
	assert(!cancelled && !strcmp(req_world, s_world)
		   && "the worker converts the ORIGINAL world");
	if(vanish)
		remove_backup();
	assert(svin_convert_finish(ticket, outcome, changed));
	screen_convert_backup_test_tick();
}
static void serve_convert(enum svin_convert_outcome outcome, bool changed) {
	serve_convert_ex(outcome, changed, false);
}

/* ---- A: safe start, the row, navigation, pointer loss -------------------- */
static void check_ask(void) {
	open_screen();
	struct text t = text();
	assert(!strcmp(t.title, "Back up before converting?"));
	assert(!strcmp(t.name, WORLD_NAME) && !t.name_status && !t.backup_status);
	assert(t.n == 2
		   && !strcmp(t.lines[0], "This world needs converting before you can play.")
		   && !strcmp(t.lines[1], "A backup keeps a copy you can still open on PC."));
	assert(t.count == 3 && !strcmp(t.labels[0], "Back up & convert")
		   && !strcmp(t.labels[1], "Convert only") && !strcmp(t.labels[2], "Back"));
	assert(t.sel == 2 && screen_convert_backup_focused_action() == ACT_CANCEL
		   && "Back is the opening focus");
	assert(!has_play(&t) && "no Play world before a result");
	char stage[96];
	assert(screen_convert_backup_test_stage(stage, sizeof stage) == -2 && !stage[0]);

	/* One row inside the card and the safe area; Astra's widths. */
	int r[8][4];
	assert(screen_convert_backup_test_layout(640, 480, r) == 3);
	struct menu_rect safe = menu_safe_rect(MENU_PANE_FULL, 0, 0, 640, 480);
	static const int w[3] = {200, 192, 104};
	for(int k = 0; k < 3; k++) {
		int* b = r[R_B0 + k];
		assert(b[2] == w[k] && b[3] == 40 && b[1] == r[R_B0][1]);
		assert(b[0] >= r[R_CARD][0] && b[0] + b[2] <= r[R_CARD][0] + r[R_CARD][2]);
		assert(b[1] + b[3] <= r[R_CARD][1] + r[R_CARD][3]);
		if(k)
			assert(b[0] > r[R_B0 + k - 1][0] + r[R_B0 + k - 1][2]);
	}
	assert(r[R_CARD][0] >= safe.x && r[R_CARD][0] + r[R_CARD][2] <= safe.x + safe.w
		   && r[R_CARD][1] >= safe.y
		   && r[R_CARD][1] + r[R_CARD][3] <= safe.y + safe.h - 28
		   && "card inside the safe area, clear of the hint band");
	assert(r[R_BACKUP][3] == 0 && r[R_BAR][3] == 0);
	const char* hl[5];
	bool fits;
	assert(screen_convert_backup_test_hints(&frame0, 640, 480, hl, &fits) == 3 && fits);
	assert(!strcmp(hl[0], "Move") && !strcmp(hl[1], "Select") && !strcmp(hl[2], "Back"));
	assert(!strcmp(screen_convert_backup_test_footer_back(), "Back"));

	/* Left/Right along the row, Up/Down too (the proof route's keys). */
	frame(IB_GUI_LEFT, -1);
	assert(text().sel == 1);
	frame(IB_GUI_LEFT, -1);
	assert(text().sel == 0);
	frame(IB_GUI_LEFT, -1);
	assert(text().sel == 2 && "Left wraps");
	frame(IB_GUI_RIGHT, -1);
	assert(text().sel == 0 && "Right wraps");
	frame(IB_GUI_DOWN, -1);
	assert(text().sel == 1);
	frame(IB_GUI_UP, -1);
	assert(text().sel == 0);
	frame(IB_GUI_RIGHT, -1);
	frame(IB_GUI_RIGHT, -1);
	assert(text().sel == 2);
	assert(screen_convert_backup_test_state() == CB_ASK && "moving starts nothing");

	/* Pointer loss: for each job button, point at it, lose the pointer (with
	 * a direction on that same frame), reacquire over it + Select at once. */
	for(int job = 0; job < 2; job++) {
		float cx = r[R_B0 + job][0] + r[R_B0 + job][2] / 2.0F;
		float cy = r[R_B0 + job][1] + 20.0F;
		ptr_valid = true;
		ptr_x = cx - 40.0F;
		ptr_y = cy;
		frame(-1, -1);
		ptr_x = cx;
		frame(-1, -1); /* moved: the sprite owns the highlight */
		assert(text().sel == job);
		ptr_valid = false;
		frame(job == 0 ? IB_GUI_RIGHT : IB_GUI_LEFT, -1);
		assert(text().sel == 2 && "loss -> Back, the direction ignored");
		ptr_valid = true;
		frame(IB_GUI_CLICK, -1);
		assert(screen_convert_backup_test_state() == CB_ASK
			   && "a reacquired sprite + Select on that frame starts no job");
		assert(text().sel == job && "it only moves the highlight");
		/* Lose it again, A with no pointer: Back is answered, nothing runs. */
		ptr_valid = false;
		frame(-1, -1);
		assert(text().sel == 2);
		frame(IB_GUI_CLICK, -1);
		assert(gstate.players[0].current_screen == &screen_select_world
			   && proceed_calls == 0 && "A after the loss answers Back");
		open_screen();
	}
	/* 1 (Back) and Home leave; nothing runs. */
	frame(IB_INVENTORY, -1);
	assert(gstate.players[0].current_screen == &screen_select_world);
	open_screen();
	frame(IB_HOME, -1);
	assert(gstate.players[0].current_screen == &screen_select_world);
	assert(proceed_calls == 0);
	puts("PASS A safe start: approved words, one row 200/192/104 with Back "
		 "focused, Left/Right + Up/Down move, Move/Select/Back hints, pointer "
		 "loss -> Back and a reacquire + Select starts no job");
}

/* ---- B + C(backed up): progress, then Done naming the real folder -------- */
static void assert_no_answers_drawn(void) {
	render();
	for(int k = 0; k < nquads; k++)
		assert(quads[k].tex != &texture_gui_widgets
			   && "no button row while working");
	const char* hl[5];
	bool fits = true;
	assert(screen_convert_backup_test_hints(&frame0, 640, 480, hl, &fits) == 0
		   && !fits && "no hint row while working");
	struct text t = text();
	assert(t.count == 0 && !has_play(&t));
}

/* Wave 2: step 1 draws ONE Cancel (the Beta button row) and the hint row
 * Move / Select / Cancel. */
/* weak: this file also links against the parent (RED) */
int screen_convert_backup_test_row_icon(int* icon_x, int* icon_size,
										int* text_x) __attribute__((weak));
static int w2_fails;
#define W2(cond, ...) \
	do { \
		if(!(cond)) { \
			printf("FAIL [W] "); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			w2_fails++; \
		} \
	} while(0)
static void assert_cancel_drawn(void) {
	render();
	const char* hl[5] = {0};
	bool fits = false;
	int hints = screen_convert_backup_test_hints(&frame0, 640, 480, hl, &fits);
	struct text t = text();
	W2(t.count == 1 && t.labels[0] && !strcmp(t.labels[0], "Cancel"),
	   "step 1 has %d button(s), first \"%s\" (want one, \"Cancel\")", t.count,
	   t.count > 0 && t.labels[0] ? t.labels[0] : "");
	W2(hints == 3 && fits && hl[0] && hl[1] && hl[2] && !strcmp(hl[0], "Move")
	   && !strcmp(hl[1], "Select") && !strcmp(hl[2], "Cancel"),
	   "step 1 hint row has %d cell(s) (want Move / Select / Cancel)", hints);
	assert(!has_play(&t));
	if(w2_fails) {
		printf("convert panels wave 2: %d FAIL\n", w2_fails);
		exit(1);
	}
}

static void check_backup_flow(bool vanish, enum svin_convert_outcome outcome) {
	screen_convert_backup_test_set_volume(1, UINT64_C(1) << 40, 4096);
	open_screen();
	proceed_calls = 0;
	frame(IB_GUI_LEFT, -1);
	frame(IB_GUI_LEFT, -1);
	assert(screen_convert_backup_focused_action() == ACT_BACKUP);
	frame(IB_GUI_CLICK, -1);
	assert(screen_convert_backup_test_state() == CB_VOLUME);

	/* Checking the card: repaint 5 times -> still not queried. */
	char stage[96];
	for(int k = 0; k < 5; k++)
		assert_cancel_drawn();
	uint64_t fb;
	uint32_t cl;
	uint64_t req;
	assert(!screen_convert_backup_volume(&fb, &cl, &req)
		   && screen_convert_backup_test_state() == CB_VOLUME
		   && "drawing started no SD query");
	assert(screen_convert_backup_test_stage(stage, sizeof stage) == -1
		   && !strcmp(stage, "Step 1 of 2: Checking the SD card"));
	struct text t = text();
	assert(!strcmp(t.title, "Converting world") && t.n == 1
		   && !strcmp(t.lines[0], "Don't turn off the Wii or remove the SD card."));
	int r[8][4];
	/* wave 2: one Cancel, the card's inner width, on the card's bottom row */
	assert(screen_convert_backup_test_layout(640, 480, r) == 1 && r[R_BAR][3] > 0);
	assert(r[R_B0][0] == r[R_TITLE][0] && r[R_B0][2] == r[R_TITLE][2]
		   && r[R_B0][3] == 40
		   && r[R_B0][1] + r[R_B0][3] < r[R_CARD][1] + r[R_CARD][3]
		   && r[R_B0][1] > r[R_BAR][1] + r[R_BAR][3]);
	assert(screen_convert_backup_test_hit((float)(r[R_B0][0] + 4),
										  (float)(r[R_B0][1] + 4)) == 0
		   && screen_convert_backup_test_hit((float)(r[R_B0][0] + 4),
											 (float)(r[R_B0][1] - 2)) == -1);

	/* No press: the frame only steps. */
	int frames = 0, last = -1;
	bool saw_pct = false;
	while(screen_convert_backup_test_state() == CB_VOLUME
		  || screen_convert_backup_test_state() == CB_COPYING) {
		frame(-1, -1);
		assert(gstate.players[0].current_screen == &screen_convert_backup);
		if(screen_convert_backup_test_state() == CB_COPYING) {
			int pct = screen_convert_backup_test_stage(stage, sizeof stage);
			assert(pct == screen_convert_backup_test_percent());
			if(pct >= 0) {
				char want[96];
				/* wave 2: the line names the step; the bar has the percent */
				snprintf(want, sizeof want, "Step 1 of 2: Saving a backup copy");
				if(strcmp(stage, want)) {
					printf("FAIL [W] copy stage line \"%s\", want \"%s\"\n",
						   stage, want);
					exit(1);
				}
				assert(pct >= last);
				last = pct;
				saw_pct = true;
				/* Repaint 3 times: no step consumed, nothing advanced. */
				unsigned steps = screen_convert_backup_test_steps_last_tick();
				for(int k = 0; k < 3; k++)
					assert_cancel_drawn();
				assert(screen_convert_backup_test_steps_last_tick() == steps
					   && screen_convert_backup_test_percent() == pct
					   && screen_convert_backup_test_state() == CB_COPYING
					   && "a repaint consumes no copy step");
			} else {
				assert(!strcmp(stage, "Step 1 of 2: Reading world files"));
			}
		}
		assert(++frames < 10000);
	}
	assert(saw_pct);
	assert(screen_convert_backup_test_state() == CB_CONVERTING);
	assert(screen_convert_backup_test_stage(stage, sizeof stage) == -1
		   && !strncmp(stage, "Step 2 of 2: ", 13) && !strchr(stage, '%'));
	t = text();
	assert(t.n == 2 && !strcmp(t.lines[1], "Backup saved as \"" DIR_OLD " (backup)\"."));
	assert_no_answers_drawn();
	frame(IB_GUI_CLICK, -1);
	frame(IB_INVENTORY, -1);
	assert(screen_convert_backup_test_state() == CB_CONVERTING
		   && gstate.players[0].current_screen == &screen_convert_backup);

	/* The request names the backup this flow published (the worker
	 * re-checks it); the "Not found" case loses it AFTER the worker took it. */
	serve_convert_ex(outcome, true, vanish);
	{
		char want[600];
		snprintf(want, sizeof want, "%s (backup)", s_world);
		assert(!strcmp(req_backup, want) && req_backup_size > 0
			   && "Back up & convert passes the published backup's path "
				  "and its level.dat identity");
	}
	t = text();
	if(outcome == SVIN_CONVERT_SUCCEEDED) {
		assert(screen_convert_backup_test_state() == CB_DONE);
		assert(!strcmp(t.title, "World converted"));
		assert(!strcmp(t.name_status, "Ready to play"));
	} else {
		assert(screen_convert_backup_test_state() == CB_SAVE_PENDING);
		assert(!strcmp(t.title, "Finishes when you play"));
		assert(!strcmp(t.name_status, "Almost ready"));
	}
	assert(t.count == 2 && !strcmp(t.labels[0], "Play world")
		   && !strcmp(t.labels[1], "Back") && t.sel == 0);
	int base = outcome == SVIN_CONVERT_SUCCEEDED ? 0 : 1;
	if(vanish) {
		assert(!strcmp(t.backup_status, "Not found"));
		assert(!strcmp(t.lines[base],
					   "The backup folder is no longer on the SD card."));
		for(int k = 0; k < t.n; k++)
			assert(!strstr(t.lines[k], "(backup)") && "a gone folder is never named");
	} else {
		assert(!strcmp(t.backup_status, "Saved"));
		assert(!strcmp(t.lines[base], "The backup is the folder"));
		assert(!strcmp(t.lines[base + 1], "\"" DIR_OLD " (backup)\" on the SD card."));
		/* wave 2: the picture's two lines and no third */
		if(outcome == SVIN_CONVERT_SUCCEEDED && t.n != 2) {
			printf("FAIL [W] \"World converted\" has %d body lines, want 2\n",
				   t.n);
			exit(1);
		}
	}
	assert(screen_convert_backup_test_layout(640, 480, r) == 2 && r[R_BACKUP][3] > 0);
	/* Play world: the opener's ONE load of the ORIGINAL world. */
	frame(IB_GUI_CLICK, -1);
	assert(proceed_calls == 1 && !strcmp(proceed_path, s_world));
	remove_backup();
	screen_convert_backup_test_set_volume(0, 0, 0);
}

static void check_progress_and_backed_up(void) {
	check_backup_flow(false, SVIN_CONVERT_SUCCEEDED);
	check_backup_flow(false, SVIN_CONVERT_SAVE_PENDING);
	check_backup_flow(true, SVIN_CONVERT_SUCCEEDED);
	puts("PASS B/C working stages: step 1 one Cancel + its hints, step 2 no "
		 "buttons, no hints, no answers; Step 1 of 2 names the step (the bar "
		 "has the measured %), Step 2 of 2 converting; repaint consumes "
		 "no step and no SD query; Done/Finishes name the published folder "
		 "('Saved'), a vanished one 'Not found'; Play loads the original once");
}

/* ---- W (wave 2): Cancel during step 1 ------------------------------------
 * Review r1 (Astra + Opus):
 *   W1 no time guard: A (pointer off), the owner's Back and Home cancel on
 *      the FIRST working frame, whenever Cancel is drawn; the sprite off the
 *      button + A does not; step 2 has no Cancel.
 *   W2 boundary sweep through the REAL screen and the REAL world_copy, one
 *      copy unit per frame: Cancel after 0, 1, 2, ... units -- the card
 *      check, the survey, the journal / folder / marker creation, mid-file,
 *      between files, the level.dat edit, publication, and after
 *      publication -- until the backup finishes before the press. Each run:
 *      the WHOLE source tree (every file's name, size and bytes) hashes the
 *      same; the worlds folder holds either exactly what it held (no backup
 *      folder, no journal, no temp), or the one COMPLETE backup -- and then
 *      the card says "Backup saved", names that folder and has converted
 *      nothing. A folder that looks complete is never left behind a card
 *      that said cancelled.
 *   W3 an EARLIER abandoned backup (a power cut mid-copy): the next backup
 *      removes it first; the card says so and keeps Cancel; afterwards the
 *      card is the copy's own again with Cancel (Opus nb3: it used to stay
 *      on "Cleaning up..." without Cancel); Cancel at every unit of that
 *      removal and of the copy after it keeps the source whole, and a later
 *      uninterrupted backup still ends with exactly one complete backup.
 *   W4 the world's row icon and the two "World converted" lines.
 * Not covered here: a FAILING cleanup after Cancel (world_copy's fault seam
 * has write / flush / close faults only, no remove fault). */
#include <dirent.h>
void screen_convert_backup_test_set_step_budget(size_t units)
	__attribute__((weak));
/* Copy units per frame (0 = the real budget). Absent on the parent (RED):
 * the real budget then, and the first-frame Cancel is what fails. */
static void w_budget(size_t units) {
	if(screen_convert_backup_test_set_step_budget)
		screen_convert_backup_test_set_step_budget(units);
}
static uint64_t w_fnv(uint64_t h, const void* data, size_t n) {
	const unsigned char* p = data;
	for(size_t k = 0; k < n; k++) {
		h ^= p[k];
		h *= 1099511628211ull;
	}
	return h;
}
/* Order-independent hash of a whole tree: each entry's relative name, kind,
 * size and every byte. */
static uint64_t w_tree_hash(const char* dir, const char* rel) {
	uint64_t sum = 0;
	DIR* d = opendir(dir);
	assert(d && "the source tree is readable");
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char path[700], name[700];
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		snprintf(name, sizeof name, "%s/%s", rel, e->d_name);
		struct stat st;
		assert(stat(path, &st) == 0);
		uint64_t h = w_fnv(1469598103934665603ull, name, strlen(name));
		if(S_ISDIR(st.st_mode)) {
			h = w_fnv(h, "D", 1);
			sum += h + w_tree_hash(path, name);
			continue;
		}
		uint64_t size = (uint64_t)st.st_size;
		h = w_fnv(h, &size, sizeof size);
		FILE* f = fopen(path, "rb");
		assert(f);
		static unsigned char buf[16384];
		size_t n;
		while((n = fread(buf, 1, sizeof buf, f)) > 0)
			h = w_fnv(h, buf, n);
		assert(fclose(f) == 0);
		sum += h;
	}
	closedir(d);
	return sum;
}
/* The worlds folder's entries, sorted, '|' separated. */
static void w_listing(char* out, size_t cap) {
	char names[32][128];
	int n = 0;
	DIR* d = opendir(s_root);
	assert(d);
	struct dirent* e;
	while((e = readdir(d)))
		if(strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && n < 32)
			snprintf(names[n++], sizeof names[0], "%s", e->d_name);
	closedir(d);
	for(int a = 0; a < n; a++)
		for(int b = a + 1; b < n; b++)
			if(strcmp(names[a], names[b]) > 0) {
				char t[128];
				memcpy(t, names[a], sizeof t);
				memcpy(names[a], names[b], sizeof t);
				memcpy(names[b], t, sizeof t);
			}
	out[0] = 0;
	for(int a = 0; a < n; a++) {
		strncat(out, names[a], cap - strlen(out) - 1);
		strncat(out, "|", cap - strlen(out) - 1);
	}
}
/* `listing` with one more entry, sorted the same way. */
static void w_listing_plus(const char* listing, const char* extra, char* out,
						   size_t cap) {
	char names[33][128];
	int n = 0;
	const char* p = listing;
	while(*p && n < 32) {
		const char* bar = strchr(p, '|');
		if(!bar)
			break;
		snprintf(names[n++], sizeof names[0], "%.*s", (int)(bar - p), p);
		p = bar + 1;
	}
	snprintf(names[n++], sizeof names[0], "%s", extra);
	for(int a = 0; a < n; a++)
		for(int b = a + 1; b < n; b++)
			if(strcmp(names[a], names[b]) > 0) {
				char t[128];
				memcpy(t, names[a], sizeof t);
				memcpy(names[a], names[b], sizeof t);
				memcpy(names[b], t, sizeof t);
			}
	out[0] = 0;
	for(int a = 0; a < n; a++) {
		strncat(out, names[a], cap - strlen(out) - 1);
		strncat(out, "|", cap - strlen(out) - 1);
	}
}
void screen_convert_backup_test_set_fault(int fault, size_t successes);
/* A conversion request waiting for the worker (taking it is the check). */
static bool w_convert_pending(void) {
	uint64_t ticket = 0;
	const struct svin_convert_request* req = NULL;
	bool cancelled = false;
	return svin_convert_take_typed(&ticket, &req, &cancelled);
}
/* w_tree_hash of a directory with no entries. */
static uint64_t w_tree_hash_empty(void) {
	char dir[300];
	snprintf(dir, sizeof dir, "%s/w5-empty", s_root);
#ifdef _WIN32
	_mkdir(dir);
#else
	mkdir(dir, 0777);
#endif
	uint64_t h = w_tree_hash(dir, "");
#ifdef _WIN32
	_rmdir(dir);
#else
	rmdir(dir);
#endif
	return h;
}
void screen_convert_backup_test_show(int state);
/* review r2: {icon x, name x, name y, name size, body line pitch}. */
void screen_convert_backup_test_name(int width, int height, int out[5])
	__attribute__((weak));
/* wave 2b: {body x, first body line top, body width, step line top}. Absent
 * on the parent (RED). */
void screen_convert_backup_test_body(int width, int height, int out[4])
	__attribute__((weak));
/* wave 2b: every body line of the card on screen is drawn WHOLE in the
 * (narrower) job card: at 16 px, or smaller down to 12 (reported), never cut
 * with "...". Absent seam (RED): judged at 16 px against 488. */
int screen_convert_backup_test_line_size(int width, int height, int k, bool* whole)
	__attribute__((weak));
static int w2_fails;
static int w_small_lines;
static void w_lines_fit(const char* what) {
	struct text t = text();
	for(int k = 0; k < t.n; k++) {
		bool whole = gutil_font_width(t.lines[k], 16) <= 488;
		int size = 16;
		if(screen_convert_backup_test_line_size)
			size = screen_convert_backup_test_line_size(640, 480, k, &whole);
		if(!whole) {
			printf("FAIL [W] %s: line %d is cut at %d px (%d px wide at 16)\n",
				   what, k, size, gutil_font_width(t.lines[k], 16));
			puts(t.lines[k]);
			w2_fails++;
		} else if(size < 16 && w_small_lines++ < 4) {
			printf("  %s: drawn at %d px to fit: ", what, size);
			puts(t.lines[k]);
		}
	}
}
static void start_backup(void) {
	screen_convert_backup_test_set_volume(1, UINT64_C(1) << 40, 4096);
	open_screen();
	proceed_calls = 0;
	frame(IB_GUI_LEFT, -1);
	frame(IB_GUI_LEFT, -1);
	assert(screen_convert_backup_focused_action() == ACT_BACKUP);
	frame(IB_GUI_CLICK, -1);
	assert(screen_convert_backup_test_state() == CB_VOLUME);
}
static bool w_working(void) {
	int st = screen_convert_backup_test_state();
	return gstate.players[0].current_screen == &screen_convert_backup
		&& (st == CB_VOLUME || st == CB_COPYING || st == CB_CLEANING);
}
static bool w_backup_complete(void) {
	char path[400];
	struct stat st;
	snprintf(path, sizeof path, "%s/%s (backup)", s_root, DIR_OLD);
	if(stat(path, &st) != 0)
		return false;
	snprintf(path, sizeof path, "%s/%s (backup)/.incomplete", s_root, DIR_OLD);
	return stat(path, &st) != 0;
}
/* After a run ended: the source is whole and the worlds folder is honest.
 * Returns 0 = back on the list with nothing left, 1 = "Backup saved" (the
 * complete backup kept and named), 2 = the backup finished before the press
 * (converting; no Cancel any more). */
static int w_judge(const char* what, int n, uint64_t source, const char* before) {
	char after[1024], with_backup[1024];
	w_listing(after, sizeof after);
	w_listing_plus(before, DIR_OLD " (backup)", with_backup, sizeof with_backup);
	W2(w_tree_hash(s_world, "") == source,
	   "%s, Cancel after %d unit(s): the SOURCE tree changed", what, n);
	W2(proceed_calls == 0, "%s, %d: the world was loaded", what, n);
	int st = screen_convert_backup_test_state();
	bool on_screen = gstate.players[0].current_screen == &screen_convert_backup;
	if(!on_screen) {
		W2(gstate.players[0].current_screen == &screen_select_world,
		   "%s, %d: left to an unknown screen", what, n);
		W2(!strcmp(after, before),
		   "%s, Cancel after %d unit(s): back on the list but the worlds "
		   "folder is \"%s\" (was \"%s\")", what, n, after, before);
		return 0;
	}
	if(st == CB_ERROR) {
		struct text t = text();
		W2(!strcmp(t.title, "Backup saved"), "%s, %d: card \"%s\"", what, n,
		   t.title);
		W2(w_backup_complete() && !strcmp(after, with_backup),
		   "%s, %d: \"Backup saved\" but the worlds folder is \"%s\"", what, n,
		   after);
		W2(t.n == 3
		   && !strcmp(t.lines[0], "The backup was already finished, so it was kept.")
		   && strstr(t.lines[1], DIR_OLD " (backup)")
		   && !strcmp(t.lines[2], "\"" WORLD_NAME "\" was not changed."),
		   "%s, %d: kept-card words \"%s\" / \"%s\" / \"%s\"", what, n,
		   t.lines[0], t.lines[1], t.lines[2]);
		W2(t.count == 2 && !strcmp(t.labels[0], "Convert only")
		   && !strcmp(t.labels[1], "Back") && t.sel == 1 && !has_play(&t),
		   "%s, %d: kept-card buttons", what, n);
		w_lines_fit("kept-backup card");
		frame(IB_INVENTORY, -1); /* Back: the list; the backup stays */
		W2(gstate.players[0].current_screen == &screen_select_world
		   && w_backup_complete(), "%s, %d: Back from the kept card", what, n);
		return 1;
	}
	W2(st == CB_CONVERTING, "%s, %d: ended in state %d", what, n, st);
	W2(w_backup_complete() && !strcmp(after, with_backup),
	   "%s, %d: converting but the worlds folder is \"%s\"", what, n, after);
	return 2;
}
static void check_cancel_step1(void) {
	if(!screen_convert_backup_test_row_icon) {
		printf("FAIL [W] step 1 has no Cancel and the world's row no icon "
			   "(the parent's card)\n");
		exit(1);
	}
	const uint64_t source = w_tree_hash(s_world, "");
	char before[1024];
	w_listing(before, sizeof before);
	char buf[1024];

	/* W1: the first working frame takes every fresh cancel input. */
	static const int presses[] = {IB_GUI_CLICK, IB_INVENTORY, IB_HOME, -2};
	for(int at = 0; at < 3; at++)
		for(unsigned k = 0; k < sizeof presses / sizeof presses[0]; k++) {
			w_budget(1);
			start_backup();
			for(int f = 0; f < at; f++)
				frame(-1, -1);
			if(!w_working())
				break;
			assert_cancel_drawn();
			int r[8][4];
			(void)screen_convert_backup_test_layout(640, 480, r);
			if(presses[k] == -2) {
				ptr_valid = true;
				ptr_x = (float)(r[R_NAME][0] + 8); /* off the button */
				ptr_y = (float)(r[R_NAME][1] + 8);
				frame(IB_GUI_CLICK, -1);
				W2(w_working() && text().count == 1,
				   "A with the sprite off the Cancel button cancelled");
				ptr_x = (float)(r[R_B0][0] + r[R_B0][2] / 2);
				ptr_y = (float)(r[R_B0][1] + r[R_B0][3] / 2);
			}
			frame(presses[k] == -2 ? IB_GUI_CLICK : presses[k], -1);
			bool taken = gstate.players[0].current_screen == &screen_select_world
				|| text().count == 0;
			W2(taken, "Cancel (press %d) on working frame %d was ignored while "
			   "the button was drawn", presses[k], at);
			if(!taken) { /* the copy is still running: stop here */
				printf("convert panels wave 2: %d FAIL\n", w2_fails);
				exit(1);
			}
			for(int f = 0; f < 10000 && w_working(); f++) {
				W2(text().count == 0, "a cancelled backup still offers Cancel");
				frame(IB_GUI_CLICK, -1); /* a second press changes nothing */
			}
			ptr_valid = false;
			W2(w_judge("first frames", at, source, before) == 0,
			   "Cancel (press %d) on working frame %d did not return to the "
			   "list clean", presses[k], at);
		}

	/* W2: Cancel after n copy units, for every n. */
	int kept = 0, cleaned = 0, n = 0, late = 0;
	for(; late < 2 && n < 5000; n++) {
		w_budget(1);
		start_backup();
		for(int f = 0; f < n && w_working(); f++)
			frame(-1, -1);
		if(w_working())
			frame(IB_INVENTORY, -1);
		for(int f = 0; f < 20000 && w_working(); f++)
			frame(-1, -1);
		int how = w_judge("sweep", n, source, before);
		if(how == 0)
			cleaned++;
		else if(how == 1)
			kept++;
		else {
			late++;
			frame(IB_INVENTORY, -1); /* step 2: no answers */
			assert(screen_convert_backup_test_state() == CB_CONVERTING);
			serve_convert(SVIN_CONVERT_SUCCEEDED, true);
			frame(IB_INVENTORY, -1);
		}
		remove_backup();
		w_listing(buf, sizeof buf);
		assert(!strcmp(buf, before) && "the fixture is back to its start");
		if(w2_fails)
			break;
	}
	printf("  W2 sweep: %d runs: %d cancelled clean, %d after publication "
		   "(backup kept, card says so), %d finished before the press\n", n,
		   cleaned, kept, late);
	W2(cleaned > 20 && late == 2,
	   "the sweep did not cover the copy (%d clean, %d late)", cleaned, late);
	W2(kept >= 1, "the sweep never pressed Cancel between publication and the "
	   "journal's removal");

	/* W3: an abandoned earlier backup, then the same sweep over its removal. */
	int rec_clean = 0, rec_runs = 0, saw_recovery_card = 0, saw_back = 0;
	for(int m = 0; m < 5000; m++) {
		/* abandon a backup mid-copy (the power-cut shape) */
		w_budget(0);
		start_backup();
		for(int f = 0; f < 10000 && w_working()
				&& screen_convert_backup_test_percent() < 1; f++)
			frame(-1, -1);
		assert(screen_convert_backup_test_state() == CB_COPYING);
		screen_convert_backup_rig_interrupt();
		w_listing(buf, sizeof buf);
		assert(strcmp(buf, before) && "the abandoned copy left its files");
		/* the next backup: removal first, one unit a frame */
		w_budget(1);
		start_backup();
		bool pressed = false;
		for(int f = 0; f < 40000 && w_working(); f++) {
			struct text t = text();
			if(screen_convert_backup_test_state() == CB_CLEANING && !pressed) {
				saw_recovery_card++;
				W2(t.count == 1 && !strcmp(t.labels[0], "Cancel")
				   && !strcmp(t.lines[0],
							  "An earlier unfinished backup is being removed."),
				   "recovery card: %d button(s), \"%s\"", t.count, t.lines[0]);
			} else if(screen_convert_backup_test_state() == CB_COPYING
					  && saw_recovery_card && !pressed) {
				saw_back++;
				W2(t.count == 1 && !strcmp(t.title, "Converting world"),
				   "after the removal the card is not the copy's own with "
				   "Cancel (%d button(s), \"%s\")", t.count, t.title);
			}
			if(f == m && !pressed) {
				frame(IB_INVENTORY, -1);
				pressed = true;
			} else
				frame(-1, -1);
		}
		rec_runs++;
		W2(w_tree_hash(s_world, "") == source,
		   "recovery, Cancel after %d unit(s): the SOURCE tree changed", m);
		int st = screen_convert_backup_test_state();
		bool listed = gstate.players[0].current_screen == &screen_select_world;
		if(listed)
			rec_clean++;
		else if(st == CB_ERROR)
			frame(IB_INVENTORY, -1);
		else if(st == CB_CONVERTING) {
			serve_convert(SVIN_CONVERT_SUCCEEDED, true);
			frame(IB_INVENTORY, -1);
		}
		/* whatever the cancelled run left (an unfinished tree and its
		 * journal stay for recovery), an uninterrupted backup recovers:
		 * exactly one complete backup, nothing else. A COMPLETE backup from a
		 * late press is removed first so the names stay the same. */
		if(w_backup_complete())
			remove_backup();
		w_budget(0);
		start_backup();
		for(int f = 0; f < 40000 && w_working(); f++)
			frame(-1, -1);
		W2(screen_convert_backup_test_state() == CB_CONVERTING
		   && w_judge("after recovery", m, source, before) == 2,
		   "after a cancel at unit %d of a recovery, a full backup did not "
		   "end with exactly one complete backup", m);
		serve_convert(SVIN_CONVERT_SUCCEEDED, true);
		frame(IB_INVENTORY, -1);
		remove_backup();
		w_listing(buf, sizeof buf);
		W2(!strcmp(buf, before), "recovery run %d left \"%s\"", m, buf);
		if(w2_fails || (!pressed && m > 0))
			break; /* the press no longer lands inside the run: swept */
	}
	printf("  W3 recovery: %d runs, %d cancelled back to the list; the "
		   "recovery card seen %d times, the copy's own card after it %d\n",
		   rec_runs, rec_clean, saw_recovery_card, saw_back);
	W2(saw_recovery_card > 0 && saw_back > 0 && rec_clean > 5,
	   "the recovery sweep did not see the removal card and the copy after it");
	/* W5 (wave 2b; the point left open in review round 2): the cleanup FAILS
	 * after Cancel. world_copy's remove-fault seam fails removal number k of
	 * the cleanup -- a copied file, a directory, the marker, the folder, the
	 * journal -- for every k until a cleanup has fewer removals than that.
	 * Each time: the original world's whole tree is byte-identical, the card
	 * is "Couldn't back up world" with ONE answer, nothing is converted or
	 * loaded, the leftover stays authorised for recovery (the journal names
	 * it; the folder is marked, empty or gone), the answer changes nothing on
	 * disk, and the next backup removes the leftover and ends with exactly
	 * one complete backup. */
	int w5_failed = 0, w5_clean = 0;
	const int w5_press = cleaned * 3 / 4; /* most of the tree is written */
	for(int k = 0; k < 400 && !w5_clean && !w2_fails; k++) {
		w_budget(1);
		screen_convert_backup_test_set_fault(WORLD_COPY_FAULT_REMOVE, (size_t)k);
		start_backup();
		for(int f = 0; f < w5_press && w_working(); f++)
			frame(-1, -1);
		W2(w_working() && screen_convert_backup_test_state() == CB_COPYING,
		   "cleanup fault %d: not copying after %d frames", k, w5_press);
		frame(IB_INVENTORY, -1);
		for(int f = 0; f < 20000 && w_working(); f++)
			frame(-1, -1);
		screen_convert_backup_test_set_fault(WORLD_COPY_FAULT_NONE, 0);
		W2(w_tree_hash(s_world, "") == source,
		   "cleanup fault %d: the SOURCE tree changed", k);
		W2(proceed_calls == 0 && !w_convert_pending(),
		   "cleanup fault %d: the world was loaded or a conversion was asked for", k);
		w_listing(buf, sizeof buf);
		if(gstate.players[0].current_screen == &screen_select_world) {
			/* fewer than k + 1 removals: a clean cancel */
			W2(!strcmp(buf, before), "cleanup fault %d never hit, but the "
			   "worlds folder is \"%s\"", k, buf);
			w5_clean++;
			continue;
		}
		struct text t = text();
		W2(screen_convert_backup_test_state() == CB_ERROR
		   && !strcmp(t.title, "Couldn't back up world") && t.n == 3
		   && !strcmp(t.lines[0], "The unfinished backup couldn't be removed.")
		   && !strcmp(t.lines[1], "\"" WORLD_NAME "\" was not changed.")
		   && strstr(t.lines[2], "Some leftover backup files may remain"),
		   "cleanup fault %d: card \"%s\": \"%s\" / \"%s\" / \"%s\"", k,
		   t.title, t.lines[0], t.lines[1], t.lines[2]);
		W2(t.count == 1 && !strcmp(t.labels[0], "Back") && !has_play(&t),
		   "cleanup fault %d: %d answer(s) on the card", k, t.count);
		w_lines_fit("cleanup-failed card");
		render(); /* the card draws */
		char dest[400], mark[420], kept[1024];
		snprintf(dest, sizeof dest, "%s/%s (backup)", s_root, DIR_OLD);
		snprintf(mark, sizeof mark, "%s/.incomplete", dest);
		struct stat sd;
		bool there = stat(dest, &sd) == 0, marked = stat(mark, &sd) == 0;
		struct world_copy_journals* journals = NULL;
		bool named = world_copy_journals_read(s_root, &journals)
			&& world_copy_journals_contains(journals, dest);
		world_copy_journals_free(journals);
		W2(named, "cleanup fault %d: no journal names the leftover (worlds "
		   "folder \"%s\")", k, buf);
		W2(!there || marked || w_tree_hash(dest, "") == w_tree_hash_empty(),
		   "cleanup fault %d: the leftover folder is neither marked nor empty", k);
		W2(strcmp(buf, before) != 0, "cleanup fault %d: nothing was left, yet "
		   "the card says the cleanup failed", k);
		snprintf(kept, sizeof kept, "%s", buf);
		frame(IB_INVENTORY, -1); /* the one answer */
		w_listing(buf, sizeof buf);
		W2(gstate.players[0].current_screen == &screen_select_world
		   && proceed_calls == 0 && !w_convert_pending() && !strcmp(buf, kept)
		   && w_tree_hash(s_world, "") == source,
		   "cleanup fault %d: the card's answer changed the disk or started "
		   "something (\"%s\")", k, buf);
		w5_failed++;
		/* the next backup recovers the leftover */
		w_budget(0);
		start_backup();
		for(int f = 0; f < 40000 && w_working(); f++)
			frame(-1, -1);
		W2(screen_convert_backup_test_state() == CB_CONVERTING
		   && w_judge("after a failed cleanup", k, source, before) == 2,
		   "after cleanup fault %d a full backup did not end with exactly one "
		   "complete backup", k);
		if(screen_convert_backup_test_state() == CB_CONVERTING) {
			serve_convert(SVIN_CONVERT_SUCCEEDED, true);
			frame(IB_INVENTORY, -1);
		}
		remove_backup();
		w_listing(buf, sizeof buf);
		W2(!strcmp(buf, before), "cleanup fault %d: the fixture is \"%s\" "
		   "after the recovery", k, buf);
	}
	screen_convert_backup_test_set_fault(WORLD_COPY_FAULT_NONE, 0);
	printf("  W5 cleanup failure after Cancel: %d failing removals, each "
		   "ended on the error card with the source whole and the leftover "
		   "recoverable; %d run past the last removal\n", w5_failed, w5_clean);
	W2(w5_failed >= 5 && w5_clean == 1,
	   "the cleanup-fault sweep did not cover the cleanup (%d failed, %d clean)",
	   w5_failed, w5_clean);
	w_budget(0);
	screen_convert_backup_test_set_volume(0, 0, 0);

	/* W6 (wave 2b): the pictures' own boxes. The choice is Astra's
	 * (bB-astra-convert.png: 544 x 264 at row 100); every other state is
	 * Fable's job card (bB-fable-convert-{progress,done}.png, render_bB.py
	 * job(): 520 x 290 at row 91, rows at +52 / +100, step line +108, bar
	 * +134 (12 high), text +156 / +162, buttons 54 rows above the bottom).
	 * Contents stand 14 px inside the box. 640 and 802 (the box centred). */
	{
		static const struct {
			const char* what;
			int state, buttons;
			int card[4], title[4], name[4], backup[4], bar[4], b[3][4];
			int body_x, body_y, body_w, stage_y;
		} want[3] = {
			/* review r2 (Astra): the choice card's own rows, from the picture's
			 * renderer (bB/astra/render_settings.py convert("ask")): the world
			 * row is 56 high at +52, the two lines stand at +127 and +158,
			 * 4 px inside the row's left edge */
			{"choice", CB_ASK, 3, {48, 100, 544, 264}, {62, 112, 516, 28},
			 {62, 152, 516, 56}, {0, 0, 0, 0}, {0, 0, 0, 0},
			 {{62, 310, 200, 40}, {272, 310, 192, 40}, {474, 310, 104, 40}},
			 66, 227, 508, 0},
			{"working", CB_COPYING, 1, {60, 91, 520, 290}, {74, 103, 492, 28},
			 {74, 143, 492, 44}, {0, 0, 0, 0}, {78, 225, 484, 12},
			 {{74, 327, 492, 40}, {0, 0, 0, 0}, {0, 0, 0, 0}},
			 76, 253, 488, 199},
			{"done", CB_DONE, 2, {60, 91, 520, 290}, {74, 103, 492, 28},
			 {74, 143, 492, 44}, {74, 191, 492, 44}, {0, 0, 0, 0},
			 {{74, 327, 240, 40}, {326, 327, 240, 40}, {0, 0, 0, 0}},
			 76, 247, 488, 0}};
		for(int wide = 0; wide < 2; wide++)
			for(int k = 0; k < 3; k++) {
				int fw = wide ? 802 : 640, dx = wide ? 81 : 0;
				open_screen();
				screen_convert_backup_test_show(want[k].state);
				w_lines_fit(want[k].what);
				int g[8][4], body[4] = {-1, -1, -1, -1};
				int nb = screen_convert_backup_test_layout(fw, 480, g);
				if(screen_convert_backup_test_body)
					screen_convert_backup_test_body(fw, 480, body);
				const int* rows[8] = {want[k].card, want[k].title, want[k].name,
					want[k].backup, want[k].bar, want[k].b[0], want[k].b[1],
					want[k].b[2]};
				static const char* const names[8] = {"box", "title", "world row",
					"backup row", "bar", "button 0", "button 1", "button 2"};
				W2(nb == want[k].buttons, "%s w%d: %d button(s)", want[k].what, fw, nb);
				for(int q = 0; q < 8; q++) {
					if(rows[q][3] == 0 && q >= R_B0 + want[k].buttons)
						continue; /* a button this state does not have */
					bool none = rows[q][3] == 0;
					W2(none ? g[q][3] == 0
							: (g[q][0] == rows[q][0] + dx && g[q][1] == rows[q][1]
							   && g[q][2] == rows[q][2] && g[q][3] == rows[q][3]),
					   "%s w%d: %s is %d,%d %dx%d, want %d,%d %dx%d", want[k].what, fw,
					   names[q], g[q][0], g[q][1], g[q][2], g[q][3],
					   none ? 0 : rows[q][0] + dx, rows[q][1], rows[q][2], rows[q][3]);
				}
				W2(body[0] == want[k].body_x + dx && body[1] == want[k].body_y
				   && body[2] == want[k].body_w
				   && (want[k].stage_y == 0 || body[3] == want[k].stage_y),
				   "%s w%d: body text at %d,%d width %d, step line %d; want %d,%d "
				   "width %d, step line %d", want[k].what, fw, body[0], body[1],
				   body[2], body[3], want[k].body_x + dx, want[k].body_y,
				   want[k].body_w, want[k].stage_y);
				/* review r2: the row's own text place and the line pitch (the
				 * choice: 32-px icon 12 in, name 20 px at +58,+17, lines 31
				 * apart; a job card: icon 6 in, name 16 px centred, 24 apart) */
				int nm[5] = {-1, -1, -1, -1, -1};
				if(screen_convert_backup_test_name)
					screen_convert_backup_test_name(fw, 480, nm);
				bool ask = want[k].state == CB_ASK;
				W2(nm[0] == want[k].name[0] + dx + (ask ? 12 : 6)
				   && nm[1] == want[k].name[0] + dx + (ask ? 58 : 46)
				   && nm[2] == want[k].name[1] + (ask ? 17 : 14)
				   && nm[3] == (ask ? 20 : 16) && nm[4] == (ask ? 31 : 24),
				   "%s w%d: row icon x %d, name %d,%d %d px, line pitch %d", want[k].what,
				   fw, nm[0], nm[1], nm[2], nm[3], nm[4]);
				/* hit == drawn: each button answers at its own corners */
				frame_w = fw;
				for(int q = 0; q < nb && q < 3; q++)
					W2(screen_convert_backup_test_hit((float)g[R_B0 + q][0], (float)g[R_B0 + q][1]) == q
					   && screen_convert_backup_test_hit((float)(g[R_B0 + q][0] + g[R_B0 + q][2] - 1),
							(float)(g[R_B0 + q][1] + g[R_B0 + q][3] - 1)) == q
					   && screen_convert_backup_test_hit((float)(g[R_B0 + q][0] - 1), (float)g[R_B0 + q][1]) != q,
					   "%s w%d: button %d's hit rectangle is not its drawn one", want[k].what, fw, q);
				frame_w = 640;
				screen_convert_backup_test_show(CB_ASK);
				frame(IB_INVENTORY, -1);
			}
	}

	/* W4: the world's row: the world-type icon, then the name. */
	gstate.config_creative = false;
	open_screen();
	int ix, isz, tx;
	int id = screen_convert_backup_test_row_icon(&ix, &isz, &tx);
	int r[8][4];
	(void)screen_convert_backup_test_layout(640, 480, r);
	W2(id == 4 && isz == 32 && ix == r[R_NAME][0] + 12 && tx == r[R_NAME][0] + 58,
	   "world row icon id %d size %d at %d, name at %d (want cobblestone 4, "
	   "32 px at row+12, name at row+58: the choice picture)", id, isz, ix, tx);
	frame(IB_INVENTORY, -1);
	gstate.config_creative = true;
	open_screen();
	W2(screen_convert_backup_test_row_icon(&ix, &isz, &tx) == 58,
	   "a Creative world's row does not show the crafting table");
	frame(IB_INVENTORY, -1);
	gstate.config_creative = false;
	W2(w_tree_hash(s_world, "") == source, "the source tree changed");
	if(w2_fails) {
		printf("convert panels wave 2: %d FAIL\n", w2_fails);
		exit(1);
	}
	puts("PASS W wave 2 r2: Cancel taken from the first working frame (A, "
		 "Back, Home, sprite on the button; not the sprite elsewhere); Cancel "
		 "after every copy unit keeps the whole source tree byte-identical "
		 "and leaves either nothing or the one complete backup behind a card "
		 "that says \"Backup saved\"; an earlier abandoned backup is removed "
		 "with Cancel offered and the card returns to the copy; a cleanup "
		 "that fails after Cancel (every removal) ends on the error card "
		 "with the source whole, nothing converted and the leftover "
		 "recoverable; step 2 has "
		 "no Cancel; world-type icon; two body lines on World converted");
}

/* ---- C(skipped) + D: Convert only, failures ------------------------------ */
static void check_skipped_and_failures(void) {
	/* Convert only: no Step prefix, no backup line, "None made". */
	open_screen();
	proceed_calls = 0;
	frame(IB_GUI_LEFT, -1);
	assert(screen_convert_backup_focused_action() == ACT_NO_BACKUP);
	frame(IB_GUI_CLICK, -1);
	assert(screen_convert_backup_test_state() == CB_CONVERTING);
	char stage[96];
	assert(screen_convert_backup_test_stage(stage, sizeof stage) == -1
		   && strncmp(stage, "Step", 4) && !strchr(stage, '%'));
	struct text t = text();
	assert(t.n == 1);
	serve_convert(SVIN_CONVERT_SUCCEEDED, true);
	t = text();
	assert(screen_convert_backup_test_state() == CB_DONE);
	assert(!strcmp(t.backup_status, "None made") && t.n == 1
		   && !strcmp(t.lines[0], "No backup of the original was made."));
	assert(has_play(&t));
	frame(IB_GUI_RIGHT, -1);
	frame(IB_GUI_CLICK, -1); /* Back */
	assert(gstate.players[0].current_screen == &screen_select_world
		   && proceed_calls == 0);

	/* A failed backup: Convert only / Back, Back focused, no Play world. */
	screen_convert_backup_test_set_volume(-1, 0, 0);
	open_screen();
	frame(IB_GUI_RIGHT, -1);
	assert(screen_convert_backup_focused_action() == ACT_BACKUP);
	frame(IB_GUI_CLICK, -1);
	for(int k = 0; k < 10 && screen_convert_backup_test_state() != CB_ERROR; k++)
		frame(-1, -1);
	assert(screen_convert_backup_test_state() == CB_ERROR);
	t = text();
	assert(!strcmp(t.title, "Couldn't back up world")
		   && !strcmp(t.lines[0], "The SD card's free space couldn't be read.")
		   && !strcmp(t.lines[2], "Try again, or choose Convert only."));
	assert(t.count == 2 && !strcmp(t.labels[0], "Convert only")
		   && !strcmp(t.labels[1], "Back") && t.sel == 1 && !has_play(&t));
	assert(!t.name_status && !t.backup_status);
	int r[8][4];
	assert(screen_convert_backup_test_layout(640, 480, r) == 2);
	frame(IB_INVENTORY, -1);
	assert(gstate.players[0].current_screen == &screen_select_world);
	screen_convert_backup_test_set_volume(0, 0, 0);

	/* A failed conversion: Back only (right half), no Move, "Not ready". */
	open_screen();
	frame(IB_GUI_LEFT, -1);
	frame(IB_GUI_CLICK, -1);
	serve_convert(SVIN_CONVERT_FAILED, true);
	assert(screen_convert_backup_test_state() == CB_CONVERT_ERROR);
	t = text();
	assert(!strcmp(t.title, "Couldn't convert world")
		   && !strcmp(t.lines[0], "The world couldn't be converted.")
		   && strstr(t.lines[1], "may be partly converted.")
		   && !strcmp(t.lines[2], "No backup of the original was made."));
	assert(!strcmp(t.name_status, "Not ready") && !strcmp(t.backup_status, "None made"));
	assert(t.count == 1 && !strcmp(t.labels[0], "Back") && t.sel == 0 && !has_play(&t));
	const char* hl[5];
	bool fits;
	assert(screen_convert_backup_test_hints(&frame0, 640, 480, hl, &fits) == 2 && fits
		   && !strcmp(hl[0], "Select") && !strcmp(hl[1], "Back")
		   && "one button: no Move hint");
	assert(screen_convert_backup_test_layout(640, 480, r) == 1
		   && r[R_B0][0] + r[R_B0][2] == r[R_CARD][0] + r[R_CARD][2] - 14);
	frame(IB_GUI_CLICK, -1);
	assert(gstate.players[0].current_screen == &screen_select_world
		   && proceed_calls == 0);
	puts("PASS C/D Convert only: no step prefix, 'None made', no folder; failed "
		 "backup: Convert only / Back with Back focused; failed conversion: "
		 "Back only, no Move, 'Not ready'; Play world never on a failure");
}

/* ---- H: draw == hit ------------------------------------------------------ */
static void check_draw_equals_hit_now(int w, int h) {
	frame_w = w;
	frame_h = h;
	int r[8][4];
	int n = screen_convert_backup_test_layout(w, h, r);
	render();
	for(int k = 0; k < n; k++) {
		int* b = r[R_B0 + k];
		int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1, found = 0;
		for(int q = 0; q < nquads; q++) {
			if(quads[q].tex != &texture_gui_widgets)
				continue;
			if(quads[q].x0 >= b[0] - 1 && quads[q].x1 <= b[0] + b[2] + 1
			   && quads[q].y0 >= b[1] - 1 && quads[q].y1 <= b[1] + b[3] + 1) {
				found++;
				if(quads[q].x0 < x0) x0 = quads[q].x0;
				if(quads[q].y0 < y0) y0 = quads[q].y0;
				if(quads[q].x1 > x1) x1 = quads[q].x1;
				if(quads[q].y1 > y1) y1 = quads[q].y1;
			}
		}
		assert(found == 2 && "two Beta row halves per button");
		assert(x0 == b[0] && y0 == b[1] && x1 == b[0] + b[2] && y1 == b[1] + b[3]
			   && "the row is drawn exactly where the pointer hits");
		assert(screen_convert_backup_test_hit(b[0] + 0.5F, b[1] + 0.5F) == k);
		assert(screen_convert_backup_test_hit(b[0] + b[2] - 0.5F, b[1] + b[3] - 0.5F) == k);
		assert(screen_convert_backup_test_hit(b[0] - 0.5F, b[1] + 5.0F) != k);
		assert(screen_convert_backup_test_hit(b[0] + 5.0F, b[1] + b[3] + 0.5F) == -1);
	}
	int widgets = 0;
	for(int q = 0; q < nquads; q++)
		widgets += quads[q].tex == &texture_gui_widgets;
	assert(widgets == 2 * n && "no other widget rows drawn");
	frame_w = 640;
	frame_h = 480;
}

static void check_draw_equals_hit(void) {
	static const int sizes[2][2] = {{640, 480}, {854, 480}};
	for(int s = 0; s < 2; s++) {
		open_screen(); /* 3 buttons */
		check_draw_equals_hit_now(sizes[s][0], sizes[s][1]);
		screen_convert_backup_test_set_volume(-1, 0, 0);
		frame(IB_GUI_RIGHT, -1);
		frame(IB_GUI_CLICK, -1);
		for(int k = 0; k < 10 && screen_convert_backup_test_state() != CB_ERROR; k++)
			frame(-1, -1);
		check_draw_equals_hit_now(sizes[s][0], sizes[s][1]); /* 2 buttons */
		screen_convert_backup_test_set_volume(0, 0, 0);
		frame(IB_INVENTORY, -1);
		open_screen();
		frame(IB_GUI_LEFT, -1);
		frame(IB_GUI_CLICK, -1);
		serve_convert(SVIN_CONVERT_OPEN_FAILED, false);
		check_draw_equals_hit_now(sizes[s][0], sizes[s][1]); /* 1 button */
		frame(IB_INVENTORY, -1);
	}
	puts("PASS H draw == hit: each button's two Beta row halves span exactly "
		 "the hit rect (3/2/1 buttons, 4:3 and 16:9)");
}

/* ---- the words fit the real fonts --------------------------------------- */
static void check_fit(void) {
	/* The fixed words of the choice must not need "..." on either shipped
	 * font: labels in their buttons, lines in the body. */
	static const char* const fonts[2] = {"assets/font/default.png",
										 "packs/isabella-ii/font/default.png"};
	int used = 0;
	for(int f = 0; f < 2; f++) {
		if(!load_font(fonts[f]))
			continue;
		used++;
		open_screen();
		int r[8][4];
		screen_convert_backup_test_layout(640, 480, r);
		struct text t = text();
		for(int k = 0; k < 3; k++)
			assert(gutil_font_width(t.labels[k], 16) <= r[R_B0 + k][2] - 8
				   && "button words fit without '...'");
		for(int k = 0; k < t.n; k++)
			assert(gutil_font_width(t.lines[k], 16) <= r[R_CARD][2] - 28
				   && "the choice's lines fit without '...'");
		assert(gutil_font_width(t.title, 16) <= r[R_TITLE][2] - 12);
		printf("  font %s: labels %d/%d/%d px\n", fonts[f],
			   gutil_font_width(t.labels[0], 16), gutil_font_width(t.labels[1], 16),
			   gutil_font_width(t.labels[2], 16));
	}
	assert(used >= 1 && "at least the default font is in the checkout");
	puts("PASS F the choice's words fit the shipped fonts without '...'");
}


/* ---- P: job buttons need a settled pointer + a fresh A (R-UI09a P1-1) ---- */
static void pointer_at_button(int k) {
	int r[8][4];
	screen_convert_backup_test_layout(640, 480, r);
	ptr_valid = true;
	ptr_x = r[R_B0 + k][0] + r[R_B0 + k][2] / 2.0F;
	ptr_y = r[R_B0 + k][1] + 20.0F;
}
static void leave_converting(void) {
	assert(screen_convert_backup_test_state() == CB_CONVERTING);
	serve_convert(SVIN_CONVERT_OPEN_FAILED, false);
	assert(screen_convert_backup_test_state() == CB_CONVERT_ERROR);
	ptr_valid = false;
	frame(IB_INVENTORY, -1);
	assert(gstate.players[0].current_screen == &screen_select_world);
}
static void check_pointer_settle(void) {
	proceed_calls = 0;
	for(int job = 0; job < 2; job++) {
		screen_convert_backup_test_set_volume(-1, 0, 0);
		/* The ask's FIRST pointer sample over a job button + A: no job. */
		open_screen();
		pointer_at_button(job);
		frame(IB_GUI_CLICK, -1);
		assert(screen_convert_backup_test_state() == CB_ASK
			   && "first pointer sample + A starts no job");
		/* Settled one frame, but A held through it: still no job. */
		held[IB_GUI_CLICK] = true;
		frame(-1, -1);
		frame(IB_GUI_CLICK, -1);
		held[IB_GUI_CLICK] = false;
		assert(screen_convert_backup_test_state() == CB_ASK
			   && "A held through the settle frame starts no job");
		/* A over the card (not a button) with the D-pad highlight on the
		 * job: nothing while the pointer is on screen. */
		ptr_x = 320.0F;
		ptr_y = 200.0F;
		frame(-1, -1);
		for(int k = 0; k < 3 && screen_convert_backup_focused_action() != job; k++)
			frame(IB_GUI_LEFT, -1);
		assert(screen_convert_backup_focused_action() == job);
		frame(IB_GUI_CLICK, -1);
		assert(screen_convert_backup_test_state() == CB_ASK
			   && "A off the button starts no job while the pointer is on screen");
		/* Rested a full frame with A up, then a fresh A: the job starts. */
		pointer_at_button(job);
		frame(-1, -1);
		frame(IB_GUI_CLICK, -1);
		if(job == 1) {
			leave_converting();
			continue;
		}
		assert(screen_convert_backup_test_state() == CB_VOLUME);
		/* The backup fails (volume query) while the pointer is LOST; it
		 * returns over Convert only with A on the error's first pointer
		 * frame: no conversion. */
		ptr_valid = false;
		for(int k = 0; k < 10 && screen_convert_backup_test_state() != CB_ERROR; k++)
			frame(-1, -1);
		assert(screen_convert_backup_test_state() == CB_ERROR);
		assert(screen_convert_backup_focused_action() == ACT_CANCEL);
		pointer_at_button(0);
		frame(IB_GUI_CLICK, -1);
		assert(screen_convert_backup_test_state() == CB_ERROR
			   && "reacquire over Convert only + A on the error starts nothing");
		/* Lost again, back again (moving onto it, so the sprite owns the
		 * highlight): rests a frame, fresh A -> Convert only. */
		ptr_valid = false;
		frame(-1, -1);
		assert(screen_convert_backup_focused_action() == ACT_CANCEL);
		pointer_at_button(0);
		ptr_x -= 12.0F;
		frame(-1, -1);
		ptr_x += 12.0F;
		frame(-1, -1);
		assert(screen_convert_backup_focused_action() == ACT_NO_BACKUP);
		frame(IB_GUI_CLICK, -1);
		leave_converting();
	}
	/* The pointer valid THROUGH the backup: the error's first frame + A over
	 * Convert only still starts nothing (state entry ends on Back). */
	open_screen();
	pointer_at_button(0);
	frame(-1, -1);
	frame(IB_GUI_CLICK, -1);
	assert(screen_convert_backup_test_state() == CB_VOLUME);
	frame(-1, -1); /* the failing query: the error is entered on this frame */
	assert(screen_convert_backup_test_state() == CB_ERROR
		   && screen_convert_backup_focused_action() == ACT_CANCEL
		   && "entering the error ends the frame on Back");
	pointer_at_button(0);
	frame(IB_GUI_CLICK, -1);
	assert(screen_convert_backup_test_state() == CB_ERROR
		   && "the error's first pointer frame + A starts nothing");
	/* With the pointer OFF screen the D-pad + A still work. */
	ptr_valid = false;
	frame(-1, -1);
	frame(IB_GUI_LEFT, -1);
	assert(screen_convert_backup_focused_action() == ACT_NO_BACKUP);
	frame(IB_GUI_CLICK, -1);
	leave_converting();
	screen_convert_backup_test_set_volume(0, 0, 0);
	open_screen();
	frame(IB_GUI_LEFT, -1);
	frame(IB_GUI_CLICK, -1);
	leave_converting();
	assert(proceed_calls == 0);
	puts("PASS P job buttons with the pointer on screen need one settled "
		 "frame (A up) and a fresh A: never the ask's first sample, never the "
		 "error's first frame (pointer lost or kept during the backup), never "
		 "A held, never A off the button; D-pad + A with the pointer off "
		 "screen still work");
}

/* ---- E: the REAL worker refuses when the published backup is gone -------- */
static size_t slurp(const char* path, unsigned char* buf, size_t cap) {
	FILE* f = fopen(path, "rb");
	assert(f);
	size_t n = fread(buf, 1, cap, f);
	assert(n < cap && fclose(f) == 0);
	return n;
}
static unsigned char e_level[65536], e_region[400000], e_after[400000];
static void run_to_converting_with_backup(void) {
	screen_convert_backup_test_set_volume(1, UINT64_C(1) << 40, 4096);
	open_screen();
	frame(IB_GUI_RIGHT, -1);
	assert(screen_convert_backup_focused_action() == ACT_BACKUP);
	frame(IB_GUI_CLICK, -1);
	for(int k = 0; k < 10000 && screen_convert_backup_test_state() != CB_CONVERTING; k++)
		frame(-1, -1);
	assert(screen_convert_backup_test_state() == CB_CONVERTING);
	screen_convert_backup_test_set_volume(0, 0, 0);
}
/* r3: the worker's check-point hook (CAVEWII_SERVER_LOCAL_TEST). */
void server_local_test_convert_backup_check_hook(
	void (*hook)(const char* world, const char* backup));
static unsigned e_hook_calls;
static void e_remove_at_check(const char* world, const char* backup) {
	e_hook_calls++;
	assert(!strcmp(world, s_world));
	char want[600];
	snprintf(want, sizeof want, "%s (backup)", s_world);
	assert(!strcmp(backup, want));
	remove_backup();
}

/* r3 P2-3: names are carried byte for byte in typed fields -- a 0x1F inside
 * the world or backup name is just a byte (no separator any more). */
static void check_request_unit_separator(struct server_local* s) {
	char world[600], backup[600];
	snprintf(world, sizeof world, "%s/A\x1F" "B", s_root);
	snprintf(backup, sizeof backup, "%s/A\x1F" "B (backup)", s_root);
	uint8_t sha[32];
	for(int i = 0; i < 32; i++)
		sha[i] = (uint8_t)(i * 7 + 1);
	struct svin_convert_request in;
	assert(svin_convert_request_encode(&in, world, backup, 1234, sha));
	uint64_t ticket = svin_convert_request_typed(&in);
	assert(ticket);
	const struct svin_convert_request* out = NULL;
	uint64_t taken = 0;
	bool cancelled = true;
	assert(svin_convert_take_typed(&taken, &out, &cancelled));
	assert(taken == ticket && !cancelled && out->has_backup
		   && !strcmp(out->path, world) && !strcmp(out->backup_path, backup)
		   && out->backup_level_size == 1234
		   && !memcmp(out->backup_level_sha256, sha, 32)
		   && "both names round-trip whole, 0x1F included");
	assert(svin_convert_finish(taken, SVIN_CONVERT_FAILED, false));
	struct svin_convert_result r;
	assert(svin_convert_read(ticket, &r) && svin_convert_release(ticket));
	/* Convert only with a 0x1F in the (missing) world's name: the worker
	 * takes the WHOLE name as the world -- it never splits off a "backup"
	 * and refuses for it; that world simply cannot be opened. */
	ticket = svin_convert_request(world);
	assert(ticket);
	server_local_convert_service(s);
	assert(svin_convert_read(ticket, &r) && svin_convert_release(ticket));
	printf("  0x1F convert-only outcome %u\n", (unsigned)r.outcome);
	/* That name cannot exist on FAT/NTFS: the journal probe (JOURNAL_REFUSED
	 * on Windows) or the open refuses it; never the split's backup refusal
	 * (FAILED), never the chain. */
	assert((r.outcome == SVIN_CONVERT_OPEN_FAILED
			|| r.outcome == SVIN_CONVERT_JOURNAL_REFUSED)
		   && !r.may_have_changed && "a 0x1F name is one world path");
	/* The fingerprint is real SHA-256 (FIPS 180-2 "abc" known answer). */
	char abc[600];
	snprintf(abc, sizeof abc, "%s/abc.bin", s_root);
	FILE* f = fopen(abc, "wb");
	assert(f && fwrite("abc", 1, 3, f) == 3 && fclose(f) == 0);
	static const uint8_t abc_sha[32] = {
		0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
		0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
		0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
	struct world_copy_fingerprint fp;
	assert(world_copy_fingerprint_file(abc, &fp) && fp.size == 3
		   && !memcmp(fp.sha256, abc_sha, 32));
	remove(abc);
	/* Over-long or empty names are refused whole, never truncated. */
	char longp[SVIN_CONVERT_PATH_MAX + 8];
	memset(longp, 'x', sizeof longp - 1);
	longp[sizeof longp - 1] = 0;
	assert(!svin_convert_request_encode(&in, world, longp, 1, sha));
	assert(!svin_convert_request_encode(&in, longp, NULL, 0, NULL));
	assert(!svin_convert_request_encode(&in, world, "", 1, sha));
	puts("PASS S typed request: names with 0x1F round-trip whole; the worker "
		 "never splits a name; over-long names refused whole");
}

static void check_backup_gone_real_worker(void) {
	struct server_local* s = calloc(1, sizeof *s);
	assert(s);
	char level[400], region[400], marker[600];
	snprintf(level, sizeof level, "%s/level.dat", s_world);
	snprintf(region, sizeof region, "%s/region/r.0.0.mcr", s_world);
	size_t level_n = slurp(level, e_level, sizeof e_level);
	size_t region_n = slurp(region, e_region, sizeof e_region);
	proceed_calls = 0;
	char moved[600], bdir[600], blevel[700];
	snprintf(bdir, sizeof bdir, "%s (backup)", s_world);
	snprintf(blevel, sizeof blevel, "%s/level.dat", bdir);
	snprintf(moved, sizeof moved, "%s (moved backup)", s_world);
	const char* evar = getenv("UI09_EVAR"); /* RED runs: one variant each */
	for(int variant = 0; variant < 5; variant++) {
		if(evar && !strchr(evar, '0' + variant))
			continue;
		run_to_converting_with_backup();
		if(variant == 0) {
			remove_backup(); /* gone after publish, before the worker */
		} else if(variant == 1) {
			snprintf(marker, sizeof marker, "%s/.incomplete", bdir);
			FILE* f = fopen(marker, "wb"); /* unfinished per the publish rule */
			assert(f && fclose(f) == 0);
		} else if(variant == 2) {
			/* r3 P1-1: removed at the check point -- after the journal read,
			 * before the first operation that can modify the original. */
			server_local_test_convert_backup_check_hook(e_remove_at_check);
		} else if(variant == 3) {
			/* r3 P1-2: a replacement folder of the same name, complete by
			 * shape (a directory, no marker, a regular level.dat), but its
			 * level.dat is not the one world_copy wrote. */
			remove_backup();
			assert(MKDIR(bdir) == 0);
			FILE* f = fopen(blevel, "wb");
			assert(f && fwrite(e_level, 1, level_n, f) == level_n
				   && fclose(f) == 0);
		} else {
			/* r3: the same bytes elsewhere are not accepted by path. */
			assert(rename(bdir, moved) == 0);
		}
		e_hook_calls = 0;
		server_local_convert_service(s);
		server_local_test_convert_backup_check_hook(NULL);
		assert(variant != 2 || e_hook_calls == 1);
		screen_convert_backup_test_tick();
		printf("  E variant %d: state %d\n", variant,
			   screen_convert_backup_test_state());
		assert(screen_convert_backup_test_state() == CB_CONVERT_ERROR
			   && "no conversion without the published backup");
		assert(!gstate.players[0].convert.may_have_changed
			   && "the chain was never entered");
		assert(slurp(level, e_after, sizeof e_after) == level_n
			   && !memcmp(e_after, e_level, level_n)
			   && "the original's level.dat is byte-identical");
		assert(slurp(region, e_after, sizeof e_after) == region_n
			   && !memcmp(e_after, e_region, region_n));
		struct text t = text();
		assert(!strcmp(t.title, "Couldn't convert world"));
		assert(!strcmp(t.lines[0], "The backup copy is gone, so nothing was converted."));
		assert(!strcmp(t.lines[1], "\"" WORLD_NAME "\" was not changed."));
		assert(!strcmp(t.lines[2], "The backup folder is no longer on the SD card."));
		assert(!strcmp(t.backup_status, "Not found") && !strcmp(t.name_status, "Not ready"));
		assert(t.count == 1 && !strcmp(t.labels[0], "Back") && !has_play(&t));
		frame(IB_GUI_CLICK, -1);
		assert(gstate.players[0].current_screen == &screen_select_world
			   && proceed_calls == 0);
		remove_backup();
		test_fixture_rm_rf(moved);
	}
	/* Intact backup: the worker does enter the chain on the original. */
	run_to_converting_with_backup();
	server_local_convert_service(s);
	screen_convert_backup_test_tick();
	assert(screen_convert_backup_test_state() != CB_CONVERTING
		   && gstate.players[0].convert.may_have_changed
		   && "with the backup intact the worker converts");
	struct text t = text();
	assert(strcmp(t.lines[0], "The backup copy is gone, so nothing was converted."));
	frame(IB_INVENTORY, -1);
	remove_backup();
	check_request_unit_separator(s);
	free(s);
	puts("PASS E CONVERT-BACKUP-GONE: the real worker refuses a Back up & "
		 "convert request whose backup is gone, unfinished, removed at the "
		 "check point (after the journal read, before the first write), "
		 "replaced by a same-name folder with another level.dat, or moved "
		 "elsewhere with the same bytes (original byte-identical, chain never "
		 "entered, 'Couldn't convert world' / Back only); with the backup "
		 "intact it converts");
}

/* ---- G: 100% only when every chunk was checked (R-UI09a P2-3) ------------ */
static uint32_t g_max_permille;
static void g_probe(uint32_t permille, void* ctx) {
	(void)ctx;
	if(permille > g_max_permille)
		g_max_permille = permille;
}
static void check_survey_never_100_on_abort(void) {
	char dir[300], region[320], file[340];
	snprintf(dir, sizeof dir, "%s/Bad Chunks", s_root);
	assert(MKDIR(dir) == 0);
	snprintf(region, sizeof region, "%s/region", dir);
	assert(MKDIR(region) == 0);
	snprintf(file, sizeof file, "%s/r.0.0.mcr", region);
	FILE* f = fopen(file, "wb");
	assert(f);
	static unsigned char hdr[8192];
	memset(hdr, 0, sizeof hdr);
	hdr[2] = 2, hdr[3] = 1; /* chunk 0: sector 2, 1 sector */
	hdr[6] = 3, hdr[7] = 1; /* chunk 1: sector 3, 1 sector */
	assert(fwrite(hdr, 1, sizeof hdr, f) == sizeof hdr);
	static unsigned char sec[4096];
	memset(sec, 0, sizeof sec);
	sec[3] = 5, sec[4] = 2; /* length 5, zlib, then garbage */
	sec[5] = 0xDE, sec[6] = 0xAD, sec[7] = 0xBE, sec[8] = 0xEF;
	assert(fwrite(sec, 1, sizeof sec, f) == sizeof sec);
	assert(fwrite(sec, 1, sizeof sec, f) == sizeof sec);
	assert(fclose(f) == 0);
	string_t name;
	string_init_set_str(name, dir);
	struct region_migration_survey survey;
	g_max_permille = 0;
	region_archive_migration_survey(name, &survey, g_probe, NULL);
	string_clear(name);
	assert(!survey.valid && survey.chunks_scanned == 0
		   && "the read aborted on the first chunk");
	printf("  aborted survey: max progress %u permille\n", g_max_permille);
	assert(g_max_permille < 1000 && "an aborted check never reports 100%");
	test_fixture_rm_rf(dir);
	puts("PASS G an aborted chunk check never reports 100%");
}

/* ---- I: a long name keeps "(backup 2)" visible (R-UI09a P2-4) ------------ */
#define DIR_LONG "An Old World With A Very Long Name That Keeps Going On And On"
static void check_long_backup_name(void) {
	char keep[sizeof s_world], occupied[600], file[700];
	snprintf(keep, sizeof keep, "%s", s_world);
	make_world_at(DIR_LONG);
	/* "(backup)" is taken, so world_copy publishes "(backup 2)". */
	snprintf(occupied, sizeof occupied, "%s (backup)", s_world);
	assert(MKDIR(occupied) == 0);
	snprintf(file, sizeof file, "%s/keep.txt", occupied);
	FILE* f = fopen(file, "wb");
	assert(f && fputs("x", f) >= 0 && fclose(f) == 0);
	int r[8][4];
	screen_convert_backup_test_set_volume(1, UINT64_C(1) << 40, 4096);
	open_screen();
	screen_convert_backup_test_layout(640, 480, r);
	int body_w = r[R_CARD][2] - 28;
	frame(IB_GUI_RIGHT, -1);
	frame(IB_GUI_CLICK, -1);
	for(int k = 0; k < 10000 && screen_convert_backup_test_state() != CB_CONVERTING; k++)
		frame(-1, -1);
	assert(screen_convert_backup_test_state() == CB_CONVERTING);
	struct text t = text();
	printf("  converting: %s\n", t.lines[1]);
	assert(t.n == 2 && strstr(t.lines[1], "... (backup 2)\".")
		   && !strncmp(t.lines[1], "Backup saved as \"An Old World", 29));
	assert(gutil_font_width(t.lines[1], 16) <= body_w && "fits: no '...' at the end");
	serve_convert(SVIN_CONVERT_SUCCEEDED, true);
	t = text();
	assert(screen_convert_backup_test_state() == CB_DONE
		   && !strcmp(t.backup_status, "Saved"));
	printf("  done: %s\n", t.lines[1]);
	assert(strstr(t.lines[1], "... (backup 2)\" on the SD card.")
		   && !strncmp(t.lines[1], "\"An Old World", 13)
		   && "the suffix and the place stay; the base name is cut");
	assert(gutil_font_width(t.lines[1], 16) <= body_w);
	frame(IB_INVENTORY, -1);
	screen_convert_backup_test_set_volume(0, 0, 0);
	char backup2[700];
	snprintf(backup2, sizeof backup2, "%s (backup 2)", s_world);
	test_fixture_rm_rf(backup2);
	test_fixture_rm_rf(occupied);
	test_fixture_rm_rf(s_world);
	snprintf(s_world, sizeof s_world, "%s", keep);
	puts("PASS I a long world name keeps \"(backup 2)\" and the place visible: "
		 "the base name is cut with '...' before the suffix, the line fits");
}

int main(void) {
	test_fixture_dir("test_ui_lock_convert_panels_tmp", s_root, sizeof s_root);
	test_fixture_rm_rf(s_root);
	assert(MKDIR(s_root) == 0);
	make_world();
	make_frame();
	/* Real metrics for every layout below (the shipped default font). */
	assert(load_font("assets/font/default.png"));
	if(!gstate.config_user.root)
		gstate.config_user.root = json_value_init_object();
	config_set_string(&gstate.config_user, "paths.worlds", s_root);
	assert(svin_init());
	svin_set_local_motion(true);

	const char* only = getenv("UI09_ONLY");
	if(!only || strchr(only, 'A')) check_ask();
	if(!only || strchr(only, 'B')) check_progress_and_backed_up();
	if(!only || strchr(only, 'W')) check_cancel_step1();
	if(!only || strchr(only, 'D')) check_skipped_and_failures();
	if(!only || strchr(only, 'H')) check_draw_equals_hit();
	if(!only || strchr(only, 'F')) check_fit();
	if(!only || strchr(only, 'P')) check_pointer_settle();
	if(!only || strchr(only, 'G')) check_survey_never_100_on_abort();
	if(!only || strchr(only, 'I')) check_long_backup_name();
	if(!only || strchr(only, 'E')) check_backup_gone_real_worker();

	test_fixture_dir_cleanup(s_root);
	puts("PASS test_ui_lock_convert_panels");
	return 0;
}
