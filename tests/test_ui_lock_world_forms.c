/* UI card 04: the LOCKED Load, Create and Rename screens
 * (tmp/jobs/ui-overhaul-1117 bA-astra-load*.png, bAB2-astra-create*.png,
 * bA-astra-rename.png, bA-astra-confirm-delete.png), driven through the REAL
 * screen_select_world.c, screen_create_world.c and screen_rename_world.c on
 * the PLATFORM_WII input rig, all three controller families.
 *
 *   E  empty list: "Create a world" is the highlight; one A opens Create;
 *      the hint row is Move / Select / Tab / Back.
 *   L  long list: three rows shown, the window follows the selection both
 *      ways; A on the selected row plays THAT world (one press); the hint
 *      row is Move / Play / Tab / Back; Back returns to the title.
 *   T  -/+ are the TAB keys: Load -> Create / Join, Create -> Load / Join;
 *      no world is created or loaded by a tab key (Plus no longer creates).
 *   M  Create: D-pad reaches Game mode, A switches Survival <-> Creative,
 *      LEFT/RIGHT never change it, the hint names the switch; Create world
 *      keeps Beta's enable rule.
 *   D  Delete is safe by default: World options opens on Back, Delete opens
 *      card 01's typed confirm on Back; Back there (and Back in the card)
 *      keeps the same world selected; nothing is deleted.
 *   R  Rename: opens with the old name; Cancel (Back) writes nothing and
 *      returns to the Load tab.
 *   H  draw == hit: the pointer at the centre of every drawn control / row
 *      lands the one highlight on it, just outside does not.
 *   P  THE POINTER RULE checklist (BRIEF-UI-WAVE2): 1 rested X + D-pad to Y +
 *      A -> only X; 2 move onto X + A in one frame -> nothing; 3 A over blank
 *      / the hint row / the card -> nothing; 4 pointer lost one frame (+
 *      D-pad) then back over Delete + A -> nothing, the loss frame ends on
 *      Back; 5 pointer off (Remote lowered) and Classic / GameCube: D-pad +
 *      A works (every section above runs on all three families with the
 *      pointer off). 6 split: the front end is full-screen before a second
 *      player joins (no split pane exists on these screens).
 *   I  (r2, R-UI04a P2-1) a pointer RESTING on a Load row remembers it once,
 *      on arrival: no heap copy/free per idle frame (240 frames).
 *   C  (r2, P2-2) Create: the pointer-loss frame (+ D-pad) ends on Back; a
 *      reacquire over Create world / Name + A in that frame does nothing.
 *      P2-3 (maintainer ruling): no Details card and no Random seed key --
 *      a blank seed is Beta's random seed; the seed editor is the default
 *      keyboard profile, whose Random key has no rect.
 *   O  (CI-WORLDLIST 2026-12-01) the list ORDER is Beta's, never the
 *      directory-listing order: GuiSelectWorld.loadSaves sorts with
 *      SaveFormatComparator (LastPlayed descending, ties by folder name,
 *      case-sensitive). Folders are made in an order that is neither the
 *      sorted one nor NTFS's case-insensitive one; until every row has
 *      resolved the list is in folder-name order; the selected world keeps
 *      its identity through the final sort.
 *   K  (r2, P2-2 + P2-4) the REAL Rename screen under the IR pointer,
 *      checklist 1-4 (typed keys, blank space, loss frame ends on Back, no
 *      commit on the reacquire frame); its commit key reads "Rename", every
 *      other keyboard keeps "Done". */

/* The rig's inert Rename World double makes way for the REAL screen
 * (screen_rename_world.c, linked by this target), the same renaming
 * test_menus_dwell_create_flow uses. */
#define screen_rename_world fe_rig_unused_screen_rename_world
#define screen_rename_world_setup fe_rig_unused_screen_rename_world_setup
#include "support/frontend_screen_rig.h"
#undef screen_rename_world
#undef screen_rename_world_setup
extern struct screen screen_rename_world;
void screen_rename_world_setup(const char* directory_path,
							   const char* current_name);

struct tex_gfx texture_menu_background;

#include "game/gui/cworld_form_model.h"
#include "game/gui/play_session.h"
#include "game/gui/widget_osk.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* test hooks (CAVEWII_CLIENT_INTERFACE_TEST) */
extern struct cworld_form screen_cworld_test_snapshot(bool* details_is_open);
extern const char* screen_cworld_test_focus_name(void);
extern unsigned screen_cworld_test_last_submit(bool* seed_set, int64_t* seed);
extern bool screen_cworld_test_info(const char* line[2], const char** a_label);
extern bool screen_cworld_test_target_rect(int target, int width, int height,
										   int* x, int* y, int* w, int* h);
extern int screen_cworld_test_hint_labels(int width, int height,
										  const char** labels, int cap);
extern size_t screen_sworld_test_resolve_step(size_t budget);
extern size_t screen_sworld_test_gui_selection(void);
extern int screen_sworld_test_focus(void);
extern int screen_sworld_test_highlight(void);
extern int screen_sworld_test_row_target(size_t row);
extern bool screen_sworld_test_target_rect(int target, bool modal, int* x,
										   int* y, int* w, int* h);
extern int screen_sworld_test_hint_labels(const char** labels, int cap);
extern size_t screen_sworld_test_window_first(void);
extern bool screen_sworld_test_delete_target(char* path, size_t cap);
extern int screen_confirm_test_highlight(void);
extern const struct osk_frontend* screen_rworld_test_osk(void);

/* level_archive_write(LEVEL_NAME) is the first write a rename makes
 * (screen_rworld_apply); count every write. */
static unsigned wf_saves;
bool __real_level_archive_write(struct level_archive* la,
								struct level_archive_tag tag, void* data);
bool __wrap_level_archive_write(struct level_archive* la,
								struct level_archive_tag tag, void* data) {
	wf_saves++;
	return __real_level_archive_write(la, tag, data);
}
extern bool screen_rworld_apply(const char* directory_path, const char* new_name);

#ifdef _WIN32
#include <direct.h>
#define wf_mkdir(p) _mkdir(p)
#define wf_rmdir(p) _rmdir(p)
#define wf_chdir(p) _chdir(p)
#else
#include <unistd.h>
#define wf_mkdir(p) mkdir(p, 0777)
#define wf_rmdir(p) rmdir(p)
#define wf_chdir(p) chdir(p)
#endif

#define WF_RUN_DIR "tmp_ui_lock_world_forms_run"
#define WF_SAVES "saves"
#define WF_DT (1.0F / 60.0F)

/* The SWORLD_BUTTON_* / SCREEN_CWORLD_FOCUS_* ids the hooks speak. */
enum { SW_TAB_LOAD = 0, SW_TAB_CREATE, SW_TAB_JOIN, SW_PREV, SW_NEXT, SW_PLAY,
	   SW_OPTIONS, SW_BACK };
enum { MODAL_RENAME = 0, MODAL_DELETE, MODAL_BACK };

/* ---- bindings ------------------------------------------------------------ */
static int wf_code_for(enum fe_family fam, const char* key) {
	char dotted[64];
	snprintf(dotted, sizeof(dotted), "input.%s", key);
	int codes[16];
	size_t length = sizeof(codes) / sizeof(codes[0]);
	if(!config_read_int_array(&gstate.config_user, dotted, codes, &length))
		return -1;
	for(size_t k = 0; k < length; k++) {
		int c = codes[k];
		if(fam == FE_REMOTE && ((c >= 0 && c <= 10) || c == 100 || c == 101))
			return c;
		if(fam == FE_CLASSIC && c >= 200 && c <= 214)
			return c;
		if(fam == FE_GAMECUBE && c >= 400 && c <= 411)
			return c;
	}
	return -1;
}
struct wf_roles {
	int close, click, up, down, left, right, page, previous;
};
static struct wf_roles wf_roles_for(enum fe_family fam) {
	struct wf_roles r = {
		wf_code_for(fam, "inventory"), wf_code_for(fam, "gui_click"),
		wf_code_for(fam, "gui_up"),	   wf_code_for(fam, "gui_down"),
		wf_code_for(fam, "gui_left"),  wf_code_for(fam, "gui_right"),
		wf_code_for(fam, "gui_page"),  wf_code_for(fam, "gui_previous"),
	};
	assert(r.close > 0 && r.click > 0 && r.up >= 0 && r.down > 0 && r.left > 0
		   && r.right > 0 && r.page > 0 && r.previous > 0);
	return r;
}

/* ---- fixtures ------------------------------------------------------------ */
static void wf_saves_make(size_t count) {
	for(size_t k = 0; k < 32; k++) {
		char path[128];
		snprintf(path, sizeof(path), WF_SAVES "/world%02zu", k);
		wf_rmdir(path);
	}
	wf_rmdir(WF_SAVES);
	assert(wf_mkdir(WF_SAVES) == 0 || errno == EEXIST);
	for(size_t k = 0; k < count; k++) {
		char path[128];
		snprintf(path, sizeof(path), WF_SAVES "/world%02zu", k);
		assert(wf_mkdir(path) == 0 || errno == EEXIST);
	}
}

/* ---- driving ------------------------------------------------------------- */
static struct screen* wf_live(void) {
	return gstate.players[0].current_screen;
}
static void wf_frame(void) {
	struct screen* s = wf_live();
	if(s->update)
		s->update(s, WF_DT);
	/* the update may have handed off to an inert rig destination */
	s = wf_live();
	if(s->render2D)
		s->render2D(s, gfx_width(), gfx_height());
}
static void wf_tap(int code) {
	fe_hold(code);
	wf_frame();
	fe_idle();
	wf_frame();
}
/* One frame with `code` held AND the pointer moved this same frame. */
static void wf_hold_frame(int code) {
	fe_hold(code);
	wf_frame();
}
static void wf_idle_frame(void) {
	fe_idle();
	wf_frame();
}
static void wf_pointer(float x, float y) {
	assert(fe_family == FE_REMOTE);
	fe_ir_armed = true;
	fe_ir_x = x;
	fe_ir_y = y;
}
static void wf_pointer_off(void) { fe_ir_armed = false; }

static void wf_open_load(size_t saves) {
	wf_saves_make(saves);
	play_session_enter_fresh();
	screen_set(&screen_select_world);
	while(screen_sworld_test_resolve_step(8)) {}
	fe_screen_last = NULL;
	fe_screen_sets = 0;
	wf_idle_frame();
	wf_idle_frame();
}
static void wf_center(int target, bool modal, float* x, float* y) {
	int rx, ry, rw, rh;
	assert(screen_sworld_test_target_rect(target, modal, &rx, &ry, &rw, &rh)
		   && "a drawn control has no rect");
	*x = (float)rx + (float)rw / 2.0F;
	*y = (float)ry + (float)rh / 2.0F;
}
static void wf_cw_center(int target, float* x, float* y) {
	int rx, ry, rw, rh;
	assert(screen_cworld_test_target_rect(target, gfx_width(), gfx_height(), &rx,
										  &ry, &rw, &rh));
	*x = (float)rx + (float)rw / 2.0F;
	*y = (float)ry + (float)rh / 2.0F;
}
static bool wf_labels_are(const char* const* want, int n, const char** got,
						  int count) {
	if(count != n)
		return false;
	for(int k = 0; k < n; k++)
		if(strcmp(want[k], got[k]))
			return false;
	return true;
}

/* ---- O: the Beta order --------------------------------------------------- */
/* Beta 1.7.3 GuiSelectWorld.java:41 sorts the save list with
 * SaveFormatComparator.java:39: LastPlayed descending, then the
 * folder name by String.compareTo (case-sensitive: 'B' 66 < 'a' 97). */
static const char* const wf_order_made[] = {
	/* creation order: what the Wii's FAT lists today */
	"w_mid", "apple", "w_new", "a_tie", "w_old", "Banana", "B_tie"};
#define WF_ORDER_N (sizeof wf_order_made / sizeof wf_order_made[0])
static const struct fe_archive_played wf_order_played[] = {
	{"w_mid", 2000}, {"w_new", 5000}, {"a_tie", 2000}, {"w_old", 1000},
	{"B_tie", 2000}}; /* apple, Banana: no LastPlayed tag = 0 */
static void wf_order_clean(void) {
	for(size_t k = 0; k < WF_ORDER_N; k++) {
		char path[128];
		snprintf(path, sizeof(path), WF_SAVES "/%s", wf_order_made[k]);
		wf_rmdir(path);
	}
}
static void wf_order_expect(const char* const* want, const char* what) {
	assert(screen_sworld_test_row_count() == WF_ORDER_N);
	for(size_t k = 0; k < WF_ORDER_N; k++) {
		const char* dir = NULL;
		assert(screen_sworld_test_row(k, NULL, &dir, NULL, NULL, NULL) >= 0);
		if(strcmp(dir, want[k])) {
			fprintf(stderr, "[order] %s: row %zu is \"%s\", Beta wants \"%s\"\n",
					what, k, dir, want[k]);
			assert(!"the world list is not in Beta's order");
		}
	}
}
static void case_beta_order(const struct wf_roles* r) {
	static const char* const by_name[WF_ORDER_N] = {
		"B_tie", "Banana", "a_tie", "apple", "w_mid", "w_new", "w_old"};
	static const char* const beta[WF_ORDER_N] = {
		"w_new", "B_tie", "a_tie", "w_mid", "w_old", "Banana", "apple"};
	wf_pointer_off();
	wf_saves_make(0);
	wf_order_clean();
	for(size_t k = 0; k < WF_ORDER_N; k++) {
		char path[128];
		snprintf(path, sizeof(path), WF_SAVES "/%s", wf_order_made[k]);
		assert(wf_mkdir(path) == 0);
	}
	fe_archive_played_rows = wf_order_played;
	fe_archive_played_count = sizeof wf_order_played / sizeof wf_order_played[0];

	/* the session remembers w_old: reset seats the selection on it by folder */
	play_session_enter_fresh();
	assert(play_session_remember_world("w_old"));
	screen_set(&screen_select_world);
	assert(screen_sworld_test_pending() == WF_ORDER_N);
	wf_order_expect(by_name, "unresolved (folder-name tie-break)");
	assert(screen_sworld_test_gui_selection() == 6);
	/* one row short of the end: still the folder-name order */
	assert(screen_sworld_test_resolve_step(WF_ORDER_N - 1) == WF_ORDER_N - 1);
	wf_order_expect(by_name, "one row unresolved");
	assert(screen_sworld_test_resolve_step(8) == 1 && screen_sworld_test_pending() == 0);
	wf_order_expect(beta, "resolved (LastPlayed desc, then folder)");
	const char* dir = NULL;
	(void)screen_sworld_test_row(screen_sworld_test_gui_selection(), NULL, &dir,
								 NULL, NULL, NULL);
	assert(screen_sworld_test_gui_selection() == 4 && !strcmp(dir, "w_old")
		   && "the selected world lost its identity in the final sort");
	/* D-pad UP from w_old (row 4) lands on the row DRAWN above it: w_mid */
	wf_idle_frame();
	wf_tap(r->up);
	(void)screen_sworld_test_row(screen_sworld_test_gui_selection(), NULL, &dir,
								 NULL, NULL, NULL);
	assert(!strcmp(dir, "w_mid") && "UP after the sort did not move to the row above");
	/* reopened with nothing remembered: the same order again (deterministic),
	 * and the highlight on row 0, the most recently played world -- never
	 * the row the folder-name order happened to put first (B_tie) */
	play_session_enter_fresh();
	screen_set(&screen_select_world);
	assert(screen_sworld_test_gui_selection() == 0);
	while(screen_sworld_test_resolve_step(8)) {}
	wf_order_expect(beta, "reopened");
	(void)screen_sworld_test_row(screen_sworld_test_gui_selection(), NULL, &dir,
								 NULL, NULL, NULL);
	assert(screen_sworld_test_gui_selection() == 0 && !strcmp(dir, "w_new")
		   && "a fresh list does not open on the most recently played world");

	fe_archive_played_rows = NULL;
	fe_archive_played_count = 0;
	wf_order_clean();
}

/* ---- E: the empty list --------------------------------------------------- */
static void case_empty(const struct wf_roles* r) {
	wf_pointer_off();
	wf_open_load(0);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_CREATE
		   && "the empty list does not open on Create a world");
	const char* got[8];
	static const char* const want[] = {"Move", "Select", "Tab", "Back"};
	int n = screen_sworld_test_hint_labels(got, 8);
	/* A bare Remote has no D-pad legend glyph only when unbound; it is bound
	 * here, so the full locked row is drawn. */
	assert(wf_labels_are(want, 4, got, n) && "empty Load hint row");
	unsigned creates = fe_world_create_attempts;
	wf_tap(r->click);
	assert(wf_live() == &screen_create_world
		   && "one A on the empty list did not start Create");
	assert(fe_world_create_attempts == creates && "Create a world created a world");
}

/* ---- L: a long list ------------------------------------------------------ */
/* DESIGN-GAPS-2: the Load tab IS r20-fable-tabs.png (render_r20_fable.py
 * tabs_specimen): box 42,88 556x330; title strip 54,100 532x30 with the pale
 * world count at its right; three ONE-LINE rows 56,140+48k 528x44 carrying
 * "<mode>  <last played>" at the right; and a drawn Play button -- Play 56 /
 * World options... 234 / Back 412, each 170x40 at y 364. Play plays the
 * SELECTED world like A on its row, and is one LEFT of World options (the
 * action row's entry is unchanged). Without rows two buttons of 260 (56,
 * 324). The Create and Join tabs share the box. Before this card: box 44,90
 * 552x326, strip 28 high, rows 56 high on a 64 pitch from 138 with the mode
 * on a second line, no count, no Play button, two actions 256 wide at y 366. */
extern void screen_sworld_test_box(int width, int height, int box[4], int strip[4]);
extern void screen_sworld_test_count(char* out, size_t cap);
extern void screen_sworld_test_row_right(size_t idx, char* out, size_t cap);
static void case_r20_picture(const struct wf_roles* r) {
	static const int widths[2] = {640, 802};
	wf_pointer_off();
	wf_open_load(5);
	for(int wi = 0; wi < 2; wi++) {
		int ox = (widths[wi] - 640) / 2, box[4], strip[4];
		screen_sworld_test_box(widths[wi], 480, box, strip);
		assert(box[0] == ox + 42 && box[1] == 88 && box[2] == 556 && box[3] == 330
			   && "Load box is not the picture's 42,88 556x330");
		assert(strip[0] == ox + 54 && strip[1] == 100 && strip[2] == 532 && strip[3] == 30
			   && "Load title strip is not the picture's 54,100 532x30");
	}
	char words[96];
	screen_sworld_test_count(words, sizeof(words));
	assert(!strcmp(words, "5 worlds") && "the strip does not show the world count");
	int x, y, w, h;
	for(size_t k = 0; k < 3; k++) {
		assert(screen_sworld_test_target_rect(screen_sworld_test_row_target(k), false, &x, &y, &w, &h));
		assert(x == 56 && y == 140 + 48 * (int)k && w == 528 && h == 44
			   && "a Load row is not the picture's 44 px one-line row");
		screen_sworld_test_row_right(k, words, sizeof(words));
		/* "<mode>  <day> <Mon> <year>": one line, two spaces, no leading zero */
		assert((!strncmp(words, "Survival  ", 10) || !strncmp(words, "Creative  ", 10))
			   && words[10] >= '1' && words[10] <= '9' && strlen(words) >= 20
			   && "a readable row's right-hand words are not mode + date");
	}
	static const int bx[3] = {56, 234, 412};
	static const int ids[3] = {SW_PLAY, SW_OPTIONS, SW_BACK};
	for(int k = 0; k < 3; k++) {
		assert(screen_sworld_test_target_rect(ids[k], false, &x, &y, &w, &h));
		assert(x == bx[k] && y == 364 && w == 170 && h == 40
			   && "an action button is not the picture's (Play | World options... | Back)");
	}
	/* the ring (maintainer call 2, 2026-11-23): RIGHT from a row lands on
	 * PLAY (it was World options); its A hint says Play; RIGHT walks on to
	 * World options and Back; A on Play plays the selected world */
	wf_tap(r->down); /* row 1 */
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY
		   && screen_sworld_test_gui_selection() == 1 && "RIGHT from a row does not land on Play");
	const char* got[8];
	static const char* const want[] = {"Move", "Play", "Tab", "Back"};
	assert(wf_labels_are(want, 4, got, screen_sworld_test_hint_labels(got, 8))
		   && "the hint row on the Play button");
	wf_tap(r->left);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY);
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_CANCEL);
	wf_tap(r->left);
	wf_tap(r->left);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY);
	fe_screen_last = NULL;
	fe_rpc_world[0] = 0;
	const char* sel_path = NULL;
	char sel_want[512];
	assert(screen_sworld_test_row(1, NULL, NULL, &sel_path, NULL, NULL) == 1);
	snprintf(sel_want, sizeof(sel_want), "%s", sel_path);
	wf_tap(r->click);
	assert(fe_screen_last == &screen_load_world
		   && "A on the Play button did not play the selected world");
	assert(!strcmp(fe_rpc_world, sel_want) && strstr(fe_rpc_world, "world01")
		   && "the Play button submitted another world than the selected row");
	/* the pointer: resting on the drawn Play button + A plays too (hit = drawn) */
	if(fe_family == FE_REMOTE) { /* the pointer is the Wii Remote's */
		wf_open_load(3);
		float px, py;
		wf_center(SW_PLAY, false, &px, &py);
		/* two pixels above its top edge: not the button (the row keeps the
		 * highlight) */
		int bx0, by0, bw0, bh0;
		assert(screen_sworld_test_target_rect(SW_PLAY, false, &bx0, &by0, &bw0, &bh0));
		wf_pointer((float)bx0 + 4.0F, (float)by0 - 2.0F);
		wf_idle_frame();
		wf_pointer((float)bx0 + 5.0F, (float)by0 - 2.0F);
		wf_idle_frame();
		assert(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_PLAY
			   && "the pointer above the Play button highlights it");
		wf_pointer(px, py);
		wf_idle_frame();
		wf_idle_frame();
		assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY
			   && "the pointer on the drawn Play button does not highlight it");
		fe_screen_last = NULL;
		wf_tap(r->click);
		assert(fe_screen_last == &screen_load_world && "pointer + A on Play did not play");
		wf_pointer_off();
	}
	/* no rows: two buttons of 260, no World options, no count */
	wf_open_load(0);
	screen_sworld_test_count(words, sizeof(words));
	assert(!words[0] && "an empty list shows a world count");
	assert(screen_sworld_test_target_rect(SW_PLAY, false, &x, &y, &w, &h)
		   && x == 56 && y == 364 && w == 260 && h == 40);
	assert(screen_sworld_test_target_rect(SW_BACK, false, &x, &y, &w, &h)
		   && x == 324 && y == 364 && w == 260 && h == 40);
	assert(!screen_sworld_test_target_rect(SW_OPTIONS, false, &x, &y, &w, &h));
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_CREATE);
}

/* DESIGN-GAPS-2 round 2 (Opus nb 1, Astra): the drawn Play button, world by
 * world. It is DISABLED while the selected world is still being read and on
 * an unreadable save (LEFT of World options stays put, the pointer does not
 * highlight it, A sends nothing); it WORKS on a Creative world (the client
 * mode is armed) and on a world that needs converting (the backup question
 * opens, nothing is loaded); and what it submits is the SELECTED row's own
 * path -- the identity, not just "a load happened". */
extern bool screen_sworld_test_button_enabled(int button);
static void case_play_worlds(const struct wf_roles* r) {
	wf_pointer_off();
	/* still being read: straight after the list opens, before any frame */
	wf_saves_make(4);
	play_session_enter_fresh();
	screen_set(&screen_select_world);
	assert(screen_sworld_test_row(0, NULL, NULL, NULL, NULL, NULL) == 0 /* WORLD_ROW_PENDING */
		   && !screen_sworld_test_button_enabled(SW_PLAY)
		   && "Play is enabled on a world that is still being read");
	while(screen_sworld_test_resolve_step(8)) {}
	assert(screen_sworld_test_button_enabled(SW_PLAY) && "Play stays disabled on a readable world");

	/* rows: world00 plain, world01 Creative, world02 needs converting,
	 * world03 unreadable */
	fe_archive_creative_dir = "world01";
	fe_archive_legacy_dir = "world02";
	fe_archive_unreadable_dir = "world03";
	const char *dir, *path;
	char want_dir[160], want_path[512]; /* copies: the list is freed when a world loads */
	unsigned rpcs;

	/* unreadable: disabled, unreachable, and A on World options' left does nothing */
	wf_open_load(4);
	for(int k = 0; k < 3; k++)
		wf_tap(r->down);
	assert(screen_sworld_test_gui_selection() == 3
		   && screen_sworld_test_row(3, NULL, NULL, NULL, NULL, NULL) != 1 /* not WORLD_ROW_OK */
		   && !screen_sworld_test_button_enabled(SW_PLAY) && "Play is enabled on an unreadable save");
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->left);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS
		   && "LEFT reached a disabled Play button");
	if(fe_family == FE_REMOTE) {
		float px, py;
		wf_center(SW_PLAY, false, &px, &py);
		wf_pointer(px - 1.0F, py);
		wf_idle_frame();
		wf_pointer(px, py);
		wf_idle_frame();
		wf_idle_frame();
		rpcs = fe_rpcs;
		fe_screen_last = NULL;
		wf_tap(r->click);
		assert(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_PLAY && fe_rpcs == rpcs
			   && fe_screen_last == NULL && "the pointer + A used a disabled Play button");
		wf_pointer_off();
	}

	/* Creative: Play loads THAT world and arms the client's creative mode */
	wf_open_load(4);
	wf_tap(r->down); /* world01 */
	assert(screen_sworld_test_row(1, NULL, &dir, &path, NULL, NULL) == 1 && strstr(dir, "world01")
		   && screen_sworld_test_row_creative(1));
	snprintf(want_dir, sizeof(want_dir), "%s", dir);
	snprintf(want_path, sizeof(want_path), "%s", path);
	wf_tap(r->right);
	wf_tap(r->left);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY);
	rpcs = fe_rpcs;
	fe_rpc_world[0] = 0;
	gstate.config_creative = false;
	wf_tap(r->click);
	assert(fe_rpcs == rpcs + 1 && fe_rpc_last == SRPC_LOAD_WORLD && wf_live() == &screen_load_world
		   && "Play on a Creative world did not load it");
	assert(!strcmp(fe_rpc_world, want_path) && strstr(fe_rpc_world, "world01")
		   && !strcmp(play_session_world_dir(), want_dir)
		   && "Play submitted another world than the selected row");
	assert(gstate.config_creative && "Play on a Creative world did not arm creative");

	/* plain world, a different row: the identity again, and creative off */
	wf_open_load(4);
	assert(screen_sworld_test_row(0, NULL, &dir, &path, NULL, NULL) == 1);
	snprintf(want_path, sizeof(want_path), "%s", path);
	wf_tap(r->right);
	wf_tap(r->left);
	rpcs = fe_rpcs;
	fe_rpc_world[0] = 0;
	wf_tap(r->click);
	assert(fe_rpcs == rpcs + 1 && !strcmp(fe_rpc_world, want_path) && strstr(fe_rpc_world, "world00")
		   && !gstate.config_creative && "Play on row 0 did not submit row 0 as a survival world");

	/* needs converting: Play opens the backup question; nothing is loaded */
	wf_open_load(4);
	wf_tap(r->down);
	wf_tap(r->down); /* world02 */
	assert(screen_sworld_test_gui_selection() == 2 && screen_sworld_row_needs_convert(2)
		   && screen_sworld_test_button_enabled(SW_PLAY));
	{
		/* maintainer call 4 (2026-11-23): the row's tag reads "Needs
		 * converting" (it was "Must be converted"), alone, no date */
		char tag[96];
		screen_sworld_test_row_right(2, tag, sizeof(tag));
		assert(!strcmp(tag, "Needs converting") && "the convert tag's words");
	}
	wf_tap(r->right);
	wf_tap(r->left);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY);
	rpcs = fe_rpcs;
	wf_tap(r->click);
	assert(wf_live() == &screen_convert_backup && fe_rpcs == rpcs
		   && "Play on a world that needs converting did not open the backup question first");

	fe_archive_creative_dir = fe_archive_legacy_dir = fe_archive_unreadable_dir = NULL;
	gstate.config_creative = false;
}

static void case_long_list(const struct wf_roles* r) {
	wf_pointer_off();
	wf_open_load(10);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_LIST);
	assert(screen_sworld_test_gui_selection() == 0
		   && screen_sworld_test_window_first() == 0);
	const char* got[8];
	static const char* const want[] = {"Move", "Play", "Tab", "Back"};
	assert(wf_labels_are(want, 4, got, screen_sworld_test_hint_labels(got, 8))
		   && "Load hint row with a row focused");
	/* Three rows are drawn; the fourth has no rect until the window moves. */
	int x, y, w, h;
	for(size_t k = 0; k < 3; k++)
		assert(screen_sworld_test_target_rect(screen_sworld_test_row_target(k),
											  false, &x, &y, &w, &h));
	assert(!screen_sworld_test_target_rect(screen_sworld_test_row_target(3),
										   false, &x, &y, &w, &h));
	for(int k = 0; k < 9; k++)
		wf_tap(r->down);
	assert(screen_sworld_test_gui_selection() == 9
		   && screen_sworld_test_window_first() == 7
		   && "the window does not follow the selection down");
	assert(screen_sworld_test_target_rect(screen_sworld_test_row_target(9),
										  false, &x, &y, &w, &h));
	for(int k = 0; k < 5; k++)
		wf_tap(r->up);
	assert(screen_sworld_test_gui_selection() == 4
		   && screen_sworld_test_window_first() == 4
		   && "the window does not follow the selection up");
	/* DOWN off the last row lands on Play (maintainer call 2, 2026-11-23; it
	 * was World options...), DOWN again wraps to the Load tab (the mp_*
	 * route: row -> RIGHT -> DOWN -> the tabs), RIGHT walks the buttons. */
	for(int k = 0; k < 6; k++)
		wf_tap(r->down);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_PLAY);
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_CANCEL);
	wf_tap(r->down);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_TAB_LOAD);
	wf_tap(r->down);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_LIST
		   && screen_sworld_test_gui_selection() == 9);
	/* A on the selected row plays THAT world, one press. */
	unsigned rpcs = fe_rpcs;
	wf_tap(r->click);
	assert(fe_rpcs == rpcs + 1 && fe_rpc_last == SRPC_LOAD_WORLD
		   && wf_live() == &screen_load_world
		   && "A on the selected world did not play it");
	assert(!strcmp(play_session_world_dir(), "world09")
		   && "A played a world other than the selected one");
	/* Back on the Load tab returns to the title. */
	wf_open_load(2);
	wf_tap(r->close);
	assert(wf_live() == &screen_title);
}

/* ---- T: the tab keys ----------------------------------------------------- */
static struct screen wf_join_screen;
static void case_tab_keys(const struct wf_roles* r) {
	wf_pointer_off();
	struct screen* saved = screen_multiplayer_setup;
	screen_multiplayer_setup = &wf_join_screen;
	unsigned creates = fe_world_create_attempts, rpcs = fe_rpcs;
	wf_open_load(2);
	wf_tap(r->page);
	assert(wf_live() == &screen_create_world && "+ on Load did not open Create");
	assert(play_session_tab() == PLAY_TAB_CREATE);
	wf_tap(r->page);
	assert(wf_live() == &wf_join_screen && "+ on Create did not open Join");
	assert(play_session_tab() == PLAY_TAB_JOIN);
	screen_set(&screen_create_world);
	wf_idle_frame();
	wf_tap(r->previous);
	assert(wf_live() == &screen_select_world && "- on Create did not open Load");
	wf_idle_frame();
	wf_tap(r->previous);
	assert(wf_live() == &wf_join_screen && "- on Load did not open Join");
	assert(fe_world_create_attempts == creates && fe_rpcs == rpcs
		   && "a tab key created or loaded a world");
	/* The Create tab's own strip: UP from Name reaches it, A on Join opens
	 * Join, the draft is kept. */
	screen_set(&screen_create_world);
	wf_idle_frame();
	assert(!strcmp(screen_cworld_test_focus_name(), "name"));
	wf_tap(r->up);
	assert(!strcmp(screen_cworld_test_focus_name(), "tab_create"));
	wf_tap(r->right);
	assert(!strcmp(screen_cworld_test_focus_name(), "tab_join"));
	wf_tap(r->click);
	assert(wf_live() == &wf_join_screen && fe_world_create_attempts == creates);
	screen_multiplayer_setup = saved;
}

/* ---- F: a tab's hit rectangle is its drawn face (lane 3 review r1) --------- */
/* The kit paints a closed word tab 8 rows lower than the open one, so the rows
 * above a closed tab are empty ground. On the Create tab, Load and Join are
 * closed: their target rectangles start 8 rows under the open Create tab's
 * and end on the same row, and a settled pointer + A in the empty band above
 * Join opens nothing; on the face it opens Join. */
static void case_tab_faces(const struct wf_roles* r) {
	struct screen* saved = screen_multiplayer_setup;
	screen_multiplayer_setup = &wf_join_screen;
	wf_pointer_off();
	wf_saves_make(1);
	play_session_enter_fresh();
	screen_set(&screen_create_world);
	wf_idle_frame();
	int lx, ly, lw, lh, cx0, cy0, cw0, ch0, jx, jy, jw, jh;
	assert(screen_cworld_test_target_rect(SCREEN_CWORLD_FOCUS_TAB_LOAD, gfx_width(),
										  gfx_height(), &lx, &ly, &lw, &lh));
	assert(screen_cworld_test_target_rect(SCREEN_CWORLD_FOCUS_TAB_CREATE, gfx_width(),
										  gfx_height(), &cx0, &cy0, &cw0, &ch0));
	assert(screen_cworld_test_target_rect(SCREEN_CWORLD_FOCUS_TAB_JOIN, gfx_width(),
										  gfx_height(), &jx, &jy, &jw, &jh));
	/* DESIGN-GAPS-2: closed WORD tabs are drawn 8 rows lower (the pictures'
	 * _draw_tabs; was 6), and the strip stands on the r20 box: the open tab's
	 * top is row 54 (was 56) */
	if(ly != cy0 + GUTIL_WORD_TAB_DROP || jy != cy0 + GUTIL_WORD_TAB_DROP || cy0 != 54
	   || GUTIL_WORD_TAB_DROP != 8) {
		fprintf(stderr, "closed tabs Load / Join start at rows %d / %d, the open "
				"Create tab at %d: the closed faces are drawn 8 rows lower, the open tab starts on row 54\n", ly, jy, cy0);
		assert(0 && "a closed tab's hit rectangle is not its drawn face");
	}
	/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the open Create tab's face
	 * includes its 6 join rows inside the box; the closed faces end on the
	 * box's top */
	assert(lh == ch0 - GUTIL_WORD_TAB_DROP - GUTIL_TAB_JOIN && jh == lh && ly + lh == cy0 + ch0 - GUTIL_TAB_JOIN
		&& jy + jh == ly + lh && "closed faces end where the box begins, 6 rows above the open tab's foot");
	if(fe_family != FE_REMOTE) { /* the pointer is the Wii Remote's */
		screen_multiplayer_setup = saved;
		return;
	}
	/* the empty band above Join: rows cy0 .. cy0 + 5 */
	float bx = jx + jw / 2.0F, band = cy0 + 3.0F;
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_pointer(bx, band);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->click);
	assert(wf_live() == &screen_create_world
		&& "a click in the empty band above the closed Join tab opened Join");
	/* SPLITINV-MATCH round 3 (Astra: hit = drawn): the closed Join face's
	 * notched top corners are ground too (its first row: the 4 pixels from
	 * its left edge, the 6 before its right edge) */
	for(int n = 0; n < 2; n++) {
		wf_pointer(5.0F, 5.0F);
		wf_idle_frame();
		wf_pointer(n ? (float)(jx + jw - 6) : (float)(jx + 3), (float)jy);
		wf_idle_frame();
		wf_idle_frame();
		wf_tap(r->click);
		assert(wf_live() == &screen_create_world
			&& "a click on the closed Join tab's notched corner opened Join");
	}
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	/* the face itself */
	wf_pointer(bx, jy + jh / 2.0F);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->click);
	assert(wf_live() == &wf_join_screen && "a settled click on Join's face opens Join");
	wf_pointer_off();
	screen_multiplayer_setup = saved;
}

/* ---- M: Game mode cycling ----------------------------------------------- */
static void case_mode(const struct wf_roles* r) {
	wf_pointer_off();
	wf_saves_make(1);
	play_session_enter_fresh();
	screen_set(&screen_create_world);
	wf_idle_frame();
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_SURVIVAL);
	wf_tap(r->down);
	wf_tap(r->down);
	assert(!strcmp(screen_cworld_test_focus_name(), "survival")
		   && "DOWN x2 from Name is not the Game mode row");
	const char* line[2];
	const char* a = NULL;
	(void)screen_cworld_test_info(line, &a);
	assert(!strcmp(a, "Switch to Creative"));
	wf_tap(r->right);
	wf_tap(r->left);
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_SURVIVAL
		   && "LEFT/RIGHT changed the mode");
	wf_tap(r->click);
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_CREATIVE
		   && !strcmp(screen_cworld_test_focus_name(), "creative")
		   && "A on Game mode did not switch to Creative");
	(void)screen_cworld_test_info(line, &a);
	assert(!strcmp(a, "Switch to Survival")
		   && !strcmp(line[0], "Creative gives you unlimited blocks."));
	const char* got[8];
	static const char* const want[] = {"Move", "Switch to Survival", "Tab", "Back"};
	assert(wf_labels_are(want, 4, got,
						 screen_cworld_test_hint_labels(640, 480, got, 8)));
	wf_tap(r->click);
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_SURVIVAL
		   && "A on Game mode did not switch back");
	/* Create world keeps Beta's enable rule and needs its own A. */
	unsigned before = screen_cworld_test_last_submit(NULL, NULL);
	wf_tap(r->page);
	assert(screen_cworld_test_last_submit(NULL, NULL) == before
		   && "+ created a world");
	screen_set(&screen_create_world);
	wf_idle_frame();
	wf_tap(r->down);
	wf_tap(r->down);
	wf_tap(r->down);
	assert(!strcmp(screen_cworld_test_focus_name(), "create"));
	wf_tap(r->click);
	assert(screen_cworld_test_last_submit(NULL, NULL) == before + 1
		   && "A on Create world did not submit");
}

/* ---- D: delete is safe by default ---------------------------------------- */
static void case_delete_safe(const struct wf_roles* r) {
	wf_pointer_off();
	wf_open_load(3);
	wf_tap(r->down);
	assert(screen_sworld_test_gui_selection() == 1);
	wf_tap(r->right); /* Play (call 2) */
	wf_tap(r->right);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->click);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_BACK
		   && "World options does not open on Back");
	/* Back in the card: nothing changes, the same world stays selected. */
	wf_tap(r->close);
	assert(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_MODAL_BACK
		   && screen_sworld_test_gui_selection() == 1);
	wf_tap(r->click); /* focus is still World options... */
	wf_tap(r->up);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_DELETE);
	wf_tap(r->click);
	assert(wf_live() == &screen_confirm && "Delete did not open the confirm");
	assert(screen_confirm_test_highlight() == 1
		   && "the delete confirm does not open on Back");
	char target[512];
	assert(screen_sworld_test_delete_target(target, sizeof(target))
		   && strstr(target, "world01") && "Delete aimed at another world");
	wf_tap(r->click); /* A on the highlighted Back */
	assert(wf_live() == &screen_select_world);
	while(screen_sworld_test_resolve_step(8)) {}
	wf_idle_frame();
	assert(screen_sworld_test_gui_selection() == 1
		   && "Back from the delete confirm lost the selected world");
	struct stat st;
	assert(stat(WF_SAVES "/world01", &st) == 0 && "the world was deleted");
}

/* ---- R: rename opens with the old name, Cancel writes nothing ------------ */
static void case_rename_cancel(const struct wf_roles* r) {
	wf_pointer_off();
	wf_open_load(2);
	wf_tap(r->right); /* Play (call 2) */
	wf_tap(r->right); /* World options */
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->click);
	wf_tap(r->up);
	wf_tap(r->up);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_RENAME);
	wf_tap(r->click);
	assert(wf_live() == &screen_rename_world && "Rename did not open");
	wf_idle_frame();
	unsigned saves = wf_saves;
	wf_tap(r->click); /* types the opening key into the draft */
	wf_tap(r->close);
	assert(wf_live() == &screen_select_world
		   && "Back on Rename did not return to the Load tab");
	assert(wf_saves == saves && "Rename's Back wrote the world");
	/* The counter is live: the real apply (what Rename's Done runs) writes. */
	(void)screen_rworld_apply(WF_SAVES "/world00", "Lake House");
	assert(wf_saves == saves + 1);
}

/* ---- I: an idle pointer resting on a Load row costs no heap (R-UI04a P2-1)
 * Remembering a world copies its directory into a NEW heap buffer before the
 * old one is freed (play_session_remember_world), so every remember changes
 * play_session_world_dir()'s address: an unchanged address across N idle
 * frames proves no remember (no malloc/free) ran on any of them. */
static void case_idle_rest_no_heap(void) {
	if(fe_family != FE_REMOTE)
		return;
	float x, y;
	wf_open_load(3);
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_center(screen_sworld_test_row_target(1), false, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame(); /* the hover CHANGES onto row 1: one remember */
	assert(screen_sworld_test_gui_selection() == 1);
	const char* dir = play_session_world_dir();
	assert(dir && !strcmp(dir, "world01"));
	for(int k = 0; k < 240; k++) {
		wf_idle_frame();
		assert(play_session_world_dir() == dir
			   && "a resting pointer re-remembered the row (heap per frame)");
	}
	/* The probe is live: the hover changing to row 2 remembers once. */
	wf_center(screen_sworld_test_row_target(2), false, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	assert(play_session_world_dir() != dir
		   && !strcmp(play_session_world_dir(), "world02"));
	dir = play_session_world_dir();
	wf_idle_frame();
	wf_idle_frame();
	assert(play_session_world_dir() == dir);
	wf_pointer_off();
}

/* ---- C: Create's pointer-loss frame ends on Back (R-UI04a P2-2, case 4) -- */
static void case_create_loss(const struct wf_roles* r) {
	if(fe_family != FE_REMOTE)
		return;
	float x, y;
	wf_saves_make(1);
	play_session_enter_fresh();
	screen_set(&screen_create_world);
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_cw_center(SCREEN_CWORLD_FOCUS_CREATE, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	assert(!strcmp(screen_cworld_test_focus_name(), "create"));
	unsigned submits = screen_cworld_test_last_submit(NULL, NULL);
	wf_pointer_off();
	wf_hold_frame(r->up); /* the loss frame, with a D-pad press */
	assert(!strcmp(screen_cworld_test_focus_name(), "cancel")
		   && "Create's loss frame did not end on Back");
	wf_pointer(x, y);
	wf_hold_frame(r->click); /* reacquired over Create world + A, same frame */
	wf_idle_frame();
	assert(wf_live() == &screen_create_world
		   && screen_cworld_test_last_submit(NULL, NULL) == submits
		   && "a reacquired pointer created the world");
	/* The same over Name: the reacquire frame's A opens no editor. */
	wf_cw_center(SCREEN_CWORLD_FOCUS_NAME, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	wf_pointer_off();
	wf_idle_frame();
	assert(!strcmp(screen_cworld_test_focus_name(), "cancel"));
	wf_pointer(x, y);
	wf_hold_frame(r->click);
	wf_idle_frame();
	assert(!screen_cworld_test_snapshot(NULL).editing
		   && "a reacquired pointer opened the name editor");
	/* Settled, a fresh A over Name opens it. */
	wf_tap(r->click);
	assert(screen_cworld_test_snapshot(NULL).editing);
	wf_pointer_off();
	wf_idle_frame();
	wf_tap(r->close); /* cancel the editor */
	assert(!screen_cworld_test_snapshot(NULL).editing);
	/* P2-3: the seed editor is the default keyboard; its Random key is
	 * neither drawn nor hit (blank seed = Beta's random seed). */
	wf_cw_center(SCREEN_CWORLD_FOCUS_SEED, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->click);
	assert(screen_cworld_test_snapshot(NULL).editing
		   && screen_cworld_osk_profile() == OSK_FRONT_PROFILE_DEFAULT);
	{
		char buf[4] = "";
		struct osk_frontend probe;
		struct gutil_button_bounds b;
		osk_frontend_reset(&probe, buf, sizeof(buf), 3, 0, false);
		assert(!osk_frontend_key_bounds(&probe, gfx_width(), gfx_height(),
										OSK_FRONT_RANDOM, &b)
			   && !osk_frontend_enabled(&probe, OSK_FRONT_RANDOM, true));
	}
	wf_pointer_off();
	wf_idle_frame();
	wf_tap(r->close);
	assert(!screen_cworld_test_snapshot(NULL).editing
		   && !screen_cworld_test_snapshot(NULL).seed[0]);
}

/* ---- K: the REAL Rename screen driven by the IR pointer (R-UI04a P2-2,
 * checklist 1-4) and its commit key's word (P2-4). */
static void wf_osk_center(int t, float* x, float* y) {
	struct gutil_button_bounds b;
	assert(osk_frontend_key_bounds(screen_rworld_test_osk(), gfx_width(),
								   gfx_height(), t, &b)
		   && "a Rename key has no rect");
	*x = (float)b.x + (float)b.width / 2.0F;
	*y = (float)b.y + (float)b.height / 2.0F;
}
static bool wf_osk_blank(float x, float y) {
	for(int t = 0; t < OSK_FRONT_TARGET_COUNT; t++) {
		struct gutil_button_bounds b;
		if(osk_frontend_key_bounds(screen_rworld_test_osk(), gfx_width(),
								   gfx_height(), t, &b)
		   && gutil_button_hit(&b, x, y))
			return false;
	}
	return true;
}
static void wf_open_rename(const struct wf_roles* r) {
	wf_pointer_off();
	wf_open_load(2);
	wf_tap(r->right); /* Play (call 2) */
	wf_tap(r->right); /* World options */
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_OPTIONS);
	wf_tap(r->click);
	wf_tap(r->up);
	wf_tap(r->up);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_RENAME);
	wf_tap(r->click);
	assert(wf_live() == &screen_rename_world && "Rename did not open");
	wf_idle_frame();
}
static void case_rename_pointer(const struct wf_roles* r) {
	/* P2-4 (every family): the commit key reads "Rename"; the shared
	 * keyboard's other callers keep "Done". */
	wf_open_rename(r);
	assert(!strcmp(osk_frontend_done_label(screen_rworld_test_osk()), "Rename")
		   && "Rename's commit key does not read Rename");
	{
		char buf[8] = "";
		struct osk_frontend other;
		osk_frontend_reset(&other, buf, sizeof(buf), 7, 0, false);
		assert(!strcmp(osk_frontend_done_label(&other), "Done"));
		osk_frontend_set_done_label(&other, "Rename");
		osk_frontend_reset(&other, buf, sizeof(buf), 7, 0, false);
		assert(!strcmp(osk_frontend_done_label(&other), "Done")
			   && "reset() kept a caller's label");
	}
	wf_tap(r->close);
	assert(wf_live() == &screen_select_world);
	if(fe_family != FE_REMOTE)
		return; /* 5: D-pad + A on Rename is case R for every family */

	const struct osk_frontend* o;
	char before[64];
	float x, y, dx, dy;
	unsigned saves;
	const int key_x = OSK_FRONT_CHAR_FIRST; /* the first letter key */

	/* 1: the pointer RESTS on key X; the D-pad moves the ring to the next
	 * key Y; A types X, never Y. */
	wf_open_rename(r);
	o = screen_rworld_test_osk();
	wf_osk_center(key_x, &x, &y);
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	snprintf(before, sizeof(before), "%s", o->edit.buf);
	wf_tap(r->right);
	assert(o->target != key_x && "the D-pad did not move the ring");
	char want = osk_frontend_char(o, key_x - OSK_FRONT_CHAR_FIRST);
	wf_tap(r->click);
	size_t n = strlen(before);
	assert(strlen(o->edit.buf) == n + 1 && o->edit.buf[n] == want
		   && "A on Rename typed the D-pad's key, not the rested one");

	/* 2: the pointer moves ONTO key X with A on the same frame -> nothing;
	 * one settled frame later a fresh A types it. */
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_idle_frame();
	snprintf(before, sizeof(before), "%s", o->edit.buf);
	wf_pointer(x, y);
	wf_hold_frame(r->click);
	wf_idle_frame();
	assert(!strcmp(o->edit.buf, before) && "A on the arrival frame typed");
	wf_tap(r->click);
	assert(strlen(o->edit.buf) == strlen(before) + 1);

	/* 3: A over blank space (title strip, field, helper line, outside the
	 * safe area) types, renames and leaves nothing. */
	static const float blank[][2] = {{320.0F, 40.0F}, {320.0F, 84.0F},
									 {320.0F, 124.0F}, {5.0F, 5.0F},
									 {10.0F, 470.0F}};
	for(size_t k = 0; k < sizeof(blank) / sizeof(blank[0]); k++) {
		assert(wf_osk_blank(blank[k][0], blank[k][1]) && "probe is on a key");
		wf_pointer(blank[k][0], blank[k][1]);
		wf_idle_frame();
		wf_idle_frame();
		snprintf(before, sizeof(before), "%s", o->edit.buf);
		saves = wf_saves;
		wf_tap(r->click);
		assert(wf_live() == &screen_rename_world && wf_saves == saves
			   && !strcmp(o->edit.buf, before) && "A over blank space acted");
	}

	/* 4: the pointer rests on the Rename (commit) key; it is lost for one
	 * frame with a D-pad press -- that frame ends the highlight on Back --
	 * then comes back over Rename with A on the same frame -> nothing. */
	wf_osk_center(OSK_FRONT_DONE, &dx, &dy);
	wf_pointer(dx, dy);
	wf_idle_frame();
	wf_idle_frame();
	assert(o->target == OSK_FRONT_DONE);
	saves = wf_saves;
	wf_pointer_off();
	wf_hold_frame(r->up);
	assert(o->target == OSK_FRONT_CANCEL
		   && "Rename's loss frame did not end on Back");
	wf_pointer(dx, dy);
	wf_hold_frame(r->click);
	wf_idle_frame();
	assert(wf_live() == &screen_rename_world && wf_saves == saves
		   && "a reacquired pointer committed the rename");
	/* Settled, a fresh A on Rename commits (the write counter moves). */
	wf_tap(r->click);
	assert(wf_saves == saves + 1 && "a settled fresh A did not rename");
	wf_pointer_off();
	if(wf_live() == &screen_rename_world) /* the rig's world has no level.dat */
		wf_tap(r->close);
	assert(wf_live() == &screen_select_world);
}

/* ---- K20 (DESIGN-BUILD 11-22 wave 2, lane 2): Rename is the r21 world-name
 * editor -- the r20 keyboard (OSK_FRONT_PROFILE_NAME20) with "Rename" as the
 * commit key, no caret keys, and Beta's rule that a name which trims to
 * nothing cannot be saved (the key is dark, Z and Enter do nothing). */
static void case_rename_r20(const struct wf_roles* r) {
	wf_open_rename(r);
	const struct osk_frontend* o = screen_rworld_test_osk();
	assert(o->profile == OSK_FRONT_PROFILE_NAME20
		   && "r20: Rename is not on the world-name keyboard");
	int ox = (gfx_width() - 640) / 2;
	static const struct {
		int t, x, y, w, h;
	} want[] = {{OSK_FRONT_LETTERS, 56, 150, 104, 26},
				{OSK_FRONT_NUMBERS, 164, 150, 104, 26},
				{OSK_FRONT_SYMBOLS, 272, 150, 104, 26},
				{OSK_FRONT_CHAR_FIRST, 56, 182, 50, 34},
				{OSK_FRONT_CHAR_FIRST + 29, 533, 256, 50, 34},
				{OSK_FRONT_CASE, 56, 297, 62, 36},
				{OSK_FRONT_SPACE, 121, 297, 153, 36},
				{OSK_FRONT_BACK, 277, 297, 132, 36},
				{OSK_FRONT_DONE, 412, 297, 78, 36},
				{OSK_FRONT_CANCEL, 493, 297, 90, 36}};
	for(size_t k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
		struct gutil_button_bounds b;
		assert(osk_frontend_key_bounds(o, gfx_width(), gfx_height(), want[k].t,
									   &b)
			   && b.x == ox + want[k].x && b.y == want[k].y
			   && b.width == want[k].w && b.height == want[k].h
			   && "r20 Rename: a key is off the world-name keyboard");
	}
	{
		struct gutil_button_bounds b;
		assert(!osk_frontend_key_bounds(o, gfx_width(), gfx_height(),
										OSK_FRONT_LEFT, &b)
			   && !osk_frontend_key_bounds(o, gfx_width(), gfx_height(),
										   OSK_FRONT_RIGHT, &b)
			   && !osk_frontend_enabled(o, OSK_FRONT_LEFT, true)
			   && !osk_frontend_enabled(o, OSK_FRONT_RIGHT, true)
			   && "r20 Rename: the caret keys are still there");
	}
	assert(gutil_font_width("Rename", 16) <= 78 - 4
		   && "the word Rename does not fit its 78-px key");
	/* The old name is there, in small letters (capitals only when empty). */
	assert(o->edit.buf[0] && !o->upper && o->caret == strlen(o->edit.buf));
	/* B deletes from the end; an empty name shows capitals and the Rename key
	 * is disabled: the D-pad cannot land on it, Z does nothing, no write. */
	int alt = wf_code_for(fe_family, "gui_click_alt");
	int quick = wf_code_for(fe_family, "gui_quick_move");
	assert(alt > 0 && quick > 0);
	for(int k = 0; k < 40 && o->edit.buf[0]; k++)
		wf_tap(alt);
	assert(!o->edit.buf[0] && o->upper && "an emptied name is not in capitals");
	assert(!osk_frontend_enabled(o, OSK_FRONT_DONE, false));
	unsigned saves = wf_saves;
	wf_tap(quick);
	assert(wf_live() == &screen_rename_world && wf_saves == saves
		   && "an empty name was renamed");
	for(int k = 0; k < 6; k++)
		wf_tap(r->down);
	for(int k = 0; k < 12; k++) {
		assert(o->target != OSK_FRONT_DONE
			   && "the D-pad landed on the disabled Rename key");
		wf_tap(r->right);
	}
	/* One letter: the key wakes, small letters come back, Z renames. */
	for(int k = 0; k < 6; k++)
		wf_tap(r->up);
	wf_tap(r->down); /* the key-set tabs -> the first letter row */
	for(int k = 0; k < 12 && o->target != OSK_FRONT_CHAR_FIRST; k++)
		wf_tap(r->left);
	assert(o->target == OSK_FRONT_CHAR_FIRST);
	wf_tap(r->click);
	assert(!strcmp(o->edit.buf, "Q") && !o->upper
		   && "the first letter of an empty name is not a capital");
	wf_tap(quick);
	assert(wf_saves == saves + 1 && "Z on a named world did not rename");
	if(wf_live() == &screen_rename_world) /* the rig's world has no level.dat */
		wf_tap(r->close);
	assert(wf_live() == &screen_select_world);
}

/* ---- H: draw == hit ------------------------------------------------------ */
static void case_draw_is_hit(void) {
	if(fe_family != FE_REMOTE)
		return;
	wf_open_load(3);
	static const int controls[] = {SW_TAB_LOAD, SW_TAB_CREATE, SW_TAB_JOIN,
								   SW_OPTIONS, SW_BACK};
	static const int names[] = {SCREEN_SWORLD_FOCUS_TAB_LOAD,
								SCREEN_SWORLD_FOCUS_TAB_CREATE,
								SCREEN_SWORLD_FOCUS_TAB_JOIN,
								SCREEN_SWORLD_FOCUS_OPTIONS,
								SCREEN_SWORLD_FOCUS_CANCEL};
	for(size_t k = 0; k < sizeof(controls) / sizeof(controls[0]); k++) {
		float x, y;
		wf_center(controls[k], false, &x, &y);
		wf_pointer(5.0F, 5.0F);
		wf_idle_frame();
		wf_pointer(x, y);
		wf_idle_frame();
		assert(screen_sworld_focus_target() == names[k]
			   && "the pointer over a drawn control did not highlight it");
	}
	for(size_t row = 0; row < 3; row++) {
		float x, y;
		wf_center(screen_sworld_test_row_target(row), false, &x, &y);
		wf_pointer(x, y + 1.0F);
		wf_idle_frame();
		assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_LIST
			   && screen_sworld_test_gui_selection() == row
			   && "the pointer over a drawn row did not select it");
	}
	/* Just outside the Back button (below it): no control. */
	int bx, by, bw, bh;
	assert(screen_sworld_test_target_rect(SW_BACK, false, &bx, &by, &bw, &bh));
	wf_pointer((float)bx + 4.0F, (float)(by + bh) + 2.0F);
	wf_idle_frame();
	wf_pointer((float)bx + 5.0F, (float)(by + bh) + 2.0F);
	wf_idle_frame();
	assert(screen_sworld_focus_target() != SCREEN_SWORLD_FOCUS_CANCEL);
	/* Create: every drawn row and button. */
	screen_set(&screen_create_world);
	static const int cw[] = {SCREEN_CWORLD_FOCUS_TAB_LOAD, SCREEN_CWORLD_FOCUS_TAB_JOIN,
							 SCREEN_CWORLD_FOCUS_NAME, SCREEN_CWORLD_FOCUS_SEED,
							 SCREEN_CWORLD_FOCUS_MODE_SURVIVAL,
							 SCREEN_CWORLD_FOCUS_CREATE, SCREEN_CWORLD_FOCUS_CANCEL};
	static const char* const cwn[] = {"tab_load", "tab_join", "name", "seed",
									  "survival", "create", "cancel"};
	for(size_t k = 0; k < sizeof(cw) / sizeof(cw[0]); k++) {
		float x, y;
		wf_cw_center(cw[k], &x, &y);
		wf_pointer(5.0F, 5.0F);
		wf_idle_frame();
		wf_pointer(x, y);
		wf_idle_frame();
		assert(!strcmp(screen_cworld_test_focus_name(), cwn[k])
			   && "the pointer over a drawn Create control did not highlight it");
	}
	/* The retired controls have no rect at all. */
	int x, y, w, h;
	assert(!screen_cworld_test_target_rect(SCREEN_CWORLD_FOCUS_NEW_SEED, 640, 480,
										   &x, &y, &w, &h)
		   && !screen_cworld_test_target_rect(SCREEN_CWORLD_FOCUS_DETAILS, 640,
											  480, &x, &y, &w, &h));
	wf_pointer_off();
}

/* ---- P: the pointer rule checklist --------------------------------------- */
static void case_pointer_rule(const struct wf_roles* r) {
	if(fe_family != FE_REMOTE)
		return; /* 5: the other families are every section above */
	unsigned rpcs;
	float x, y, bx, by;

	/* 1: pointer RESTED on row 0 (X); D-pad moves the ring to row 1 (Y);
	 * A -> row 0 plays, never row 1. */
	wf_open_load(3);
	wf_center(screen_sworld_test_row_target(0), false, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->down);
	assert(screen_sworld_test_gui_selection() == 1);
	rpcs = fe_rpcs;
	wf_tap(r->click);
	assert(fe_rpcs == rpcs + 1 && !strcmp(play_session_world_dir(), "world00")
		   && "A acted on the D-pad's row, not the rested one");

	/* 2: the pointer moves ONTO X with A on the same frame -> nothing. */
	wf_open_load(3);
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_idle_frame();
	wf_center(SW_BACK, false, &bx, &by);
	wf_pointer(bx, by);
	wf_hold_frame(r->click);
	wf_idle_frame();
	assert(wf_live() == &screen_select_world
		   && "A on the arrival frame activated Back");
	/* ...one settled frame later, a FRESH A does. */
	wf_tap(r->click);
	assert(wf_live() == &screen_title);

	/* 3: A over blank space / the hint row / the card body -> nothing, with
	 * the ring on a row (no directional fallback). */
	static const float blank[][2] = {{5.0F, 5.0F}, {320.0F, 441.0F},
									 {320.0F, 345.0F}, {50.0F, 300.0F}};
	for(size_t k = 0; k < sizeof(blank) / sizeof(blank[0]); k++) {
		wf_open_load(3);
		wf_pointer(blank[k][0], blank[k][1]);
		wf_idle_frame();
		wf_idle_frame();
		rpcs = fe_rpcs;
		wf_tap(r->click);
		assert(fe_rpcs == rpcs && wf_live() == &screen_select_world
			   && "A over blank space acted");
	}
	/* Create: blank + A does nothing either (the ring is on Name). */
	screen_set(&screen_create_world);
	wf_pointer(5.0F, 5.0F);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->click);
	assert(!screen_cworld_test_snapshot(NULL).editing
		   && "A over blank space opened the name editor");

	/* 4: the World options card. Pointer rests on Delete; it is lost for one
	 * frame (with a D-pad press), and that frame puts the highlight back on
	 * Back; it comes back over Delete with A -> nothing. */
	wf_open_load(3);
	wf_tap(r->right); /* Play (call 2) */
	wf_tap(r->right); /* World options */
	wf_pointer_off();
	wf_idle_frame();
	wf_tap(r->click);
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_BACK);
	wf_center(MODAL_DELETE, true, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	assert(screen_sworld_focus_target() == SCREEN_SWORLD_FOCUS_MODAL_DELETE);
	wf_pointer_off();
	wf_hold_frame(r->up); /* the loss frame, with a D-pad press */
	assert(screen_sworld_test_highlight() == MODAL_BACK
		   && "the loss frame did not end on Back");
	wf_pointer(x, y);
	wf_hold_frame(r->click); /* reacquired over Delete + A, same frame */
	wf_idle_frame();
	assert(wf_live() == &screen_select_world
		   && screen_sworld_focus_target() >= SCREEN_SWORLD_FOCUS_MODAL_RENAME
		   && "a reacquired pointer answered Delete");
	/* Settled, a fresh A over Delete opens the confirm (on Back). */
	wf_idle_frame();
	wf_tap(r->click);
	assert(wf_live() == &screen_confirm && screen_confirm_test_highlight() == 1);
	wf_pointer_off();

	/* 1 on Create: the pointer rests on Seed, D-pad moves the ring to Game
	 * mode, A opens the SEED editor, the mode is unchanged. */
	screen_set(&screen_create_world);
	wf_cw_center(SCREEN_CWORLD_FOCUS_SEED, &x, &y);
	wf_pointer(x, y);
	wf_idle_frame();
	wf_idle_frame();
	wf_tap(r->down);
	wf_tap(r->click);
	struct cworld_form f = screen_cworld_test_snapshot(NULL);
	assert(f.editing && f.edit_row == CWORLD_ROW_SEED
		   && f.mode == CWORLD_MODE_SURVIVAL
		   && "A on Create acted on the D-pad's row, not the rested one");
	wf_pointer_off();
	wf_tap(r->close); /* cancel the editor */
	(void)rpcs;
}

/* ---- W (UI-HANDSON 2026-11-23): Create's rows are Load's rows --------------
 * Maintainer hands-on on 48fde32, Earth & Ash pack: "colour mismatch on the
 * Create world menu". The Load rows are the kit's well (the pack's menu
 * material: strip fill, dark top/left edge, light bottom/right edge); the
 * Create rows were a fixed Beta grey (0x8B) in a black + 0xD8 frame, so on a
 * pack whose material is not Beta's they were a different colour from the
 * box they stand in and from the Load tab next door. Hit = drawn: sampled at
 * the SAME rects the pointer hit-tests, through the rig's quad tap, under a
 * material no painter could produce by accident. */
static struct wq { int x, y, w, h; uint8_t c[4]; } wq[4096];
static size_t wq_n;
static void wq_tap(size_t count, const int16_t* v, const uint8_t* color) {
	if(count != 4 || wq_n >= sizeof(wq) / sizeof(wq[0]))
		return;
	struct wq* q = &wq[wq_n++];
	q->x = v[0];
	q->y = v[1];
	q->w = v[3] - v[0];
	q->h = v[7] - v[1];
	memcpy(q->c, color, 4);
}
/* The colour left at (px,py): the last quad painted over it. */
static const uint8_t* wq_at(int px, int py) {
	static const uint8_t none[4] = {0, 0, 0, 0};
	const uint8_t* c = none;
	for(size_t k = 0; k < wq_n; k++)
		if(px >= wq[k].x && px < wq[k].x + wq[k].w && py >= wq[k].y
		   && py < wq[k].y + wq[k].h)
			c = wq[k].c;
	return c;
}
struct wf_row_paint { uint8_t face[3], top[3], bottom[3]; };
static struct wf_row_paint wf_row_paint_at(int x, int y, int w, int h) {
	struct wf_row_paint p;
	/* the middle of the row is clear of the label (left) and value (right) */
	memcpy(p.face, wq_at(x + w / 2, y + 5), 3);
	memcpy(p.top, wq_at(x + w / 2, y), 3);
	memcpy(p.bottom, wq_at(x + w / 2, y + h - 1), 3);
	return p;
}
static void wf_render_tapped(void) {
	wq_n = 0;
	fe_quad_tap = wq_tap;
	struct screen* s = wf_live();
	s->render2D(s, gfx_width(), gfx_height());
	fe_quad_tap = NULL;
}
static void wf_row_paint_print(const char* what, const struct wf_row_paint* p) {
	fprintf(stderr, "W: %s: face %u,%u,%u top %u,%u,%u bottom %u,%u,%u\n", what,
			p->face[0], p->face[1], p->face[2], p->top[0], p->top[1], p->top[2],
			p->bottom[0], p->bottom[1], p->bottom[2]);
}
static void case_pack_rows(void) {
	if(fe_family != FE_REMOTE)
		return;
	wf_pointer_off();
	const struct menu_material pack = {
		.panel = {200, 190, 150}, .light = {70, 80, 90},
		.shadow = {60, 50, 40}, .outline = {5, 6, 7},
		.strip = {10, 20, 30}, .strip_edge = {40, 50, 60},
		.tab_open = {200, 190, 150}, .tab_closed = {90, 80, 70},
		.ink = {0x40, 0x40, 0x40}};
	static const uint8_t blue[3] = {0x7E, 0x88, 0xBF};
	menu_material_set(&pack);

	/* Load, three worlds: row 0 holds the highlight, row 1 is a plain row. */
	wf_open_load(3);
	wf_render_tapped();
	int x, y, w, h;
	assert(screen_sworld_test_target_rect(screen_sworld_test_row_target(1),
										  false, &x, &y, &w, &h));
	struct wf_row_paint load_idle = wf_row_paint_at(x, y, w, h);
	assert(screen_sworld_test_target_rect(screen_sworld_test_row_target(0),
										  false, &x, &y, &w, &h));
	struct wf_row_paint load_lit = wf_row_paint_at(x, y, w, h);
	wf_row_paint_print("Load row, plain", &load_idle);
	wf_row_paint_print("Load row, lit", &load_lit);
	assert(!memcmp(load_idle.face, pack.strip, 3)
		   && !memcmp(load_idle.top, pack.strip_edge, 3)
		   && !memcmp(load_idle.bottom, pack.light, 3)
		   && "W: a Load row is not the pack's well");
	assert(!memcmp(load_lit.face, blue, 3)
		   && !memcmp(load_lit.top, pack.strip_edge, 3)
		   && "W: the lit Load row is not the blue fill in the pack's well");

	/* Create: Name holds the highlight; Seed and Game mode are plain rows. */
	play_session_enter_fresh();
	screen_set(&screen_create_world);
	wf_idle_frame();
	wf_render_tapped();
	static const int plain[] = {1 /* CW_T_SEED */, 3 /* CW_T_MODE_SURVIVAL */};
	for(size_t k = 0; k < 2; k++) {
		assert(screen_cworld_test_target_rect(plain[k], gfx_width(),
											  gfx_height(), &x, &y, &w, &h));
		struct wf_row_paint p = wf_row_paint_at(x, y, w, h);
		wf_row_paint_print(k ? "Create Game mode row, plain"
							 : "Create Seed row, plain", &p);
		assert(!memcmp(&p, &load_idle, sizeof(p))
			   && "W: a Create row is not painted like a Load row (the "
				  "colour mismatch on Create world)");
	}
	assert(screen_cworld_test_target_rect(0 /* CW_T_NAME */, gfx_width(),
										  gfx_height(), &x, &y, &w, &h));
	struct wf_row_paint lit = wf_row_paint_at(x, y, w, h);
	wf_row_paint_print("Create World name row, lit", &lit);
	assert(!memcmp(&lit, &load_lit, sizeof(lit))
		   && "W: the lit Create row is not painted like the lit Load row");
	menu_material_set(NULL);

	/* Beta's own material (the neutral set): the same rule, Beta's greys. */
	wf_render_tapped();
	struct menu_material beta;
	menu_material_neutral(&beta);
	assert(screen_cworld_test_target_rect(1, gfx_width(), gfx_height(), &x, &y,
										  &w, &h));
	struct wf_row_paint p = wf_row_paint_at(x, y, w, h);
	wf_row_paint_print("Create Seed row, Beta material", &p);
	assert(!memcmp(p.face, beta.strip, 3) && !memcmp(p.top, beta.strip_edge, 3)
		   && !memcmp(p.bottom, beta.light, 3)
		   && "W: Beta pack: a Create row is not Beta's well");
}

static void run_family(enum fe_family fam) {
	fe_attach(fam);
	struct wf_roles r = wf_roles_for(fam);
	case_empty(&r);
	case_beta_order(&r);
	case_long_list(&r);
	case_r20_picture(&r);
	case_play_worlds(&r);
	case_tab_keys(&r);
	case_tab_faces(&r);
	case_mode(&r);
	case_delete_safe(&r);
	case_rename_cancel(&r);
	case_draw_is_hit();
	case_pointer_rule(&r);
	case_idle_rest_no_heap();
	case_create_loss(&r);
	case_rename_pointer(&r);
	case_rename_r20(&r);
	case_pack_rows();
	fprintf(stderr, "[%s] E L T M D R H P I C K W OK\n", fe_family_name[fam]);
}

int main(int argc, char** argv) {
	FILE* shipped = fopen("config_wii.json", "rb");
	assert(shipped && "config_wii.json missing; is the CWD the source root?");
	if(argc > 1)
		assert(wf_chdir(argv[1]) == 0);
	for(size_t k = 0; k < 32; k++) {
		char path[192];
		snprintf(path, sizeof(path), WF_RUN_DIR "/" WF_SAVES "/world%02zu", k);
		wf_rmdir(path);
	}
	/* case O's folders, left behind when an earlier run aborted mid-case */
	for(size_t k = 0; k < WF_ORDER_N; k++) {
		char path[192];
		snprintf(path, sizeof(path), WF_RUN_DIR "/" WF_SAVES "/%s", wf_order_made[k]);
		wf_rmdir(path);
	}
	wf_rmdir(WF_RUN_DIR "/" WF_SAVES);
	remove(WF_RUN_DIR "/config_wii.json");
	remove(WF_RUN_DIR "/config.json");
	wf_rmdir(WF_RUN_DIR);
	assert(wf_mkdir(WF_RUN_DIR) == 0 || errno == EEXIST);
	{
		FILE* out = fopen(WF_RUN_DIR "/config_wii.json", "wb");
		assert(out);
		char buf[4096];
		size_t n;
		while((n = fread(buf, 1, sizeof(buf), shipped)) > 0)
			assert(fwrite(buf, 1, n, out) == n);
		fclose(shipped);
		fclose(out);
	}
	assert(wf_chdir(WF_RUN_DIR) == 0);
	assert(config_create(&gstate.config_user, "config_wii.json"));
	assert(config_set_string(&gstate.config_user, "paths.worlds", WF_SAVES));

	for(int fam = 0; fam < FE_FAMILY_COUNT; fam++)
		run_family((enum fe_family)fam);

	for(size_t k = 0; k < 32; k++) {
		char path[128];
		snprintf(path, sizeof(path), WF_SAVES "/world%02zu", k);
		wf_rmdir(path);
	}
	wf_rmdir(WF_SAVES);
	remove("config_wii.json");
	remove("config.json");
	assert(wf_chdir("..") == 0);
	wf_rmdir(WF_RUN_DIR);
	fprintf(stderr, "test_ui_lock_world_forms: all sections OK\n");
	return 0;
}
