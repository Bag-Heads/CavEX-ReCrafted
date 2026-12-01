/* ui-build-1026 T05a, re-pinned by UI card 04: the Create World editors are
 * now card 03's SHARED keyboard (OSK_FRONT_PROFILE_DEFAULT, the Rename look,
 * contract "use card 03's keyboard for world name/seed"); the opus-B big name
 * keys / seed keypad / Random key are retired from Create (a blank seed is
 * still Beta's random seed). Driven through the REAL screen_create_world.c
 * and widget_osk_frontend.c on the PLATFORM_WII input rig, all three
 * controller families (pointer cases on the Wii Remote only).
 *
 * Proven through real presses / pointer frames and the screen's own draft:
 *   1. Profile: the seed editor reports OSK_FRONT_PROFILE_DEFAULT and opens on
 *      Numbers; the NAME editor is the r21 world-name keyboard
 *      (OSK_FRONT_PROFILE_NAME20, DESIGN-BUILD 11-22) and opens on Letters.
 *   2. Name: letters by d-pad; the backspace accelerator deletes; Cancel (the
 *      Back role) restores the old name; Done keeps the new one.
 *   3. Seed: digits and '-' by d-pad; Cancel restores the old seed; Done +
 *      Create submits exactly the typed number.
 *   4. Text seed: "-"/"+" switch the key set; "abc" is submitted as Beta's
 *      String.hashCode [740c583 GuiCreateWorld.actionPerformed l.75-86].
 *   5. Pointer: aiming at a key, resting, A types it; Cancel by pointer
 *      (Wii Remote). */

#include "support/frontend_screen_rig.h"

struct tex_gfx texture_menu_background;

#include "game/gui/cworld_form_model.h"
#include "game/gui/play_session.h"
#include "game/gui/widget_osk.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern struct cworld_form screen_cworld_test_snapshot(bool* details_is_open);
extern const char* screen_cworld_test_focus_name(void);
extern unsigned screen_cworld_test_last_submit(bool* seed_set, int64_t* seed);
int screen_cworld_osk_profile(void);
int screen_cworld_osk_target(void);
#ifdef _WIN32
#include <direct.h>
#define cw_mkdir(p) _mkdir(p)
#define cw_rmdir(p) _rmdir(p)
#define cw_chdir(p) _chdir(p)
#else
#include <unistd.h>
#define cw_mkdir(p) mkdir(p, 0777)
#define cw_rmdir(p) rmdir(p)
#define cw_chdir(p) chdir(p)
#endif

#define CW_RUN_DIR "tmp_create_world_osk_run"
#define CW_DT (1.0F / 60.0F)

/* ---- bindings: the shipped config is the source of truth ---------------- */
static int cw_code_for(enum fe_family fam, const char* key) {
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

struct cw_roles {
	int close, click, up, down, left, right, previous, alt;
};
static struct cw_roles cw_roles_for(enum fe_family fam) {
	struct cw_roles r = {
		cw_code_for(fam, "inventory"), cw_code_for(fam, "gui_click"),
		cw_code_for(fam, "gui_up"),	   cw_code_for(fam, "gui_down"),
		cw_code_for(fam, "gui_left"),  cw_code_for(fam, "gui_right"),
		cw_code_for(fam, "gui_previous"), cw_code_for(fam, "gui_click_alt"),
	};
	assert(r.close > 0 && r.click >= 0 && r.up >= 0 && r.down > 0
		   && r.left > 0 && r.right > 0 && "a menu role is unbound");
	return r;
}

/* ---- driving ------------------------------------------------------------ */
/* One press = a held frame then a released frame: the editor detects edges
 * against its own previous frame, so two taps of one button need the gap. */
static void cw_tap(int code) {
	fe_hold(code);
	screen_create_world.update(&screen_create_world, CW_DT);
	fe_idle();
	screen_create_world.update(&screen_create_world, CW_DT);
}
static void cw_step(void) {
	fe_idle();
	screen_create_world.update(&screen_create_world, CW_DT);
}
static struct cworld_form cw_form(void) {
	return screen_cworld_test_snapshot(NULL);
}
static void cw_open_with(const char* name, const char* seed) {
	struct cworld_form f;
	cworld_form_reset(&f);
	snprintf(f.name, sizeof(f.name), "%s", name);
	snprintf(f.seed, sizeof(f.seed), "%s", seed);
	play_session_store_draft(&f);
	screen_set(&screen_create_world);
	fe_idle();
	fe_screen_last = NULL;
	fe_screen_sets = 0;
	assert(!strcmp(cw_form().name, name) && !strcmp(cw_form().seed, seed));
}
/* A on the focused text row opens the modal; one idle frame lets the editor
 * see a released pad before the first real press. */
static void cw_edit_row(const struct cw_roles* r, const char* row) {
	for(int k = 0; k < 6 && strcmp(screen_cworld_test_focus_name(), row); k++)
		cw_tap(r->down);
	assert(!strcmp(screen_cworld_test_focus_name(), row));
	cw_tap(r->click);
	assert(cw_form().editing && "A did not open the editor");
	cw_step();
}
static const char* cw_draft(int row) {
	static struct cworld_form f;
	f = cw_form();
	return row == CWORLD_ROW_SEED ? f.seed : f.name;
}
static void cw_expect_draft(int row, const char* want, const char* why) {
	if(strcmp(cw_draft(row), want)) {
		fprintf(stderr, "[%s] draft \"%s\", want \"%s\": %s\n",
				fe_family_name[fe_family], cw_draft(row), want, why);
		assert(!"draft mismatch");
	}
}
static void cw_submit(const struct cw_roles* r, bool* set, int64_t* seed) {
	assert(!cw_form().editing);
	for(int k = 0; k < 8 && strcmp(screen_cworld_test_focus_name(), "create"); k++)
		cw_tap(r->down);
	unsigned before = screen_cworld_test_last_submit(NULL, NULL);
	cw_tap(r->click);
	assert(screen_cworld_test_last_submit(set, seed) == before + 1);
}

/* ---- the route to a key: greedy on the shared keyboard's own geometry ---- */
/* A mirror of the screen's keyboard for GEOMETRY only (the default profile's
 * rectangles depend on the layout, not the text); `layout` is the key set the
 * screen shows. Presses are real; the target is read back from the screen. */
static int cw_layout;
/* DESIGN-BUILD 11-22: the NAME editor is the r21 world-name keyboard
 * (OSK_FRONT_PROFILE_NAME20); the seed editor keeps the default profile. The
 * mirror holds one letter so the name profile's capitals-for-an-empty-name
 * rule does not change its key set. */
static int cw_profile = OSK_FRONT_PROFILE_DEFAULT;
static void cw_mirror(struct osk_frontend* o, char* buf, size_t cap) {
	osk_frontend_reset(o, buf, cap, 0, cw_layout, false);
	if(cw_profile != OSK_FRONT_PROFILE_DEFAULT)
		osk_frontend_set_profile(o, cw_profile);
}
static bool cw_bounds(int target, struct gutil_button_bounds* b) {
	char buf[4] = "a";
	struct osk_frontend o;
	cw_mirror(&o, buf, sizeof(buf));
	return osk_frontend_key_bounds(&o, 640, 480, target, b);
}
static void cw_goto(const struct cw_roles* r, int target) {
	struct gutil_button_bounds tb;
	assert(cw_bounds(target, &tb) && "the target key has no rectangle");
	for(int k = 0; k < 40 && screen_cworld_osk_target() != target; k++) {
		struct gutil_button_bounds cb;
		assert(cw_bounds(screen_cworld_osk_target(), &cb));
		int dx = (tb.x + tb.width / 2) - (cb.x + cb.width / 2);
		int dy = (tb.y + tb.height / 2) - (cb.y + cb.height / 2);
		if(dy > cb.height / 2)
			cw_tap(r->down);
		else if(dy < -cb.height / 2)
			cw_tap(r->up);
		else
			cw_tap(dx > 0 ? r->right : r->left);
	}
	assert(screen_cworld_osk_target() == target && "key unreachable by d-pad");
}
static int cw_char_target(char ch) {
	char buf[4] = "a";
	struct osk_frontend o;
	cw_mirror(&o, buf, sizeof(buf));
	for(int i = 0; i < 30; i++)
		if(osk_frontend_char(&o, i) == ch)
			return OSK_FRONT_CHAR_FIRST + i;
	assert(!"character absent from the shown key set");
	return -1;
}
static void cw_type(const struct cw_roles* r, char ch) {
	cw_goto(r, cw_char_target(ch));
	cw_tap(r->click);
}
static void cw_done(const struct cw_roles* r) {
	cw_goto(r, OSK_FRONT_DONE);
	cw_tap(r->click);
	assert(!cw_form().editing && "Done did not close the editor");
}

/* ---- 1 + 2. the name editor ---------------------------------------------- */
static void case_name_pad(const struct cw_roles* r) {
	cw_open_with("Cave", "");
	cw_edit_row(r, "name");
	assert(screen_cworld_osk_profile() == OSK_FRONT_PROFILE_NAME20
		   && "the name editor is not the r21 world-name keyboard");
	cw_profile = OSK_FRONT_PROFILE_NAME20;
	cw_layout = 0; /* Letters */
	cw_type(r, 'x');
	cw_type(r, 'a');
	cw_expect_draft(CWORLD_ROW_NAME, "Cavexa", "letters by d-pad");
	cw_tap(r->alt); /* the backspace accelerator */
	cw_expect_draft(CWORLD_ROW_NAME, "Cavex", "backspace");
	/* the Back role cancels: the old name comes back */
	cw_tap(r->close);
	assert(!cw_form().editing);
	cw_expect_draft(CWORLD_ROW_NAME, "Cave", "Cancel must keep the old name");
	assert(fe_screen_sets == 0);
	/* Done keeps the new name. */
	cw_edit_row(r, "name");
	cw_layout = 0;
	cw_type(r, 'q');
	cw_done(r);
	cw_expect_draft(CWORLD_ROW_NAME, "Caveq", "Done keeps the typed name");
	cw_profile = OSK_FRONT_PROFILE_DEFAULT;
}

/* ---- 3. the seed editor -------------------------------------------------- */
static void case_seed_keypad(const struct cw_roles* r) {
	cw_open_with("Seeds", "42");
	cw_edit_row(r, "seed");
	assert(screen_cworld_osk_profile() == OSK_FRONT_PROFILE_DEFAULT);
	cw_profile = OSK_FRONT_PROFILE_DEFAULT;
	cw_layout = 1; /* the seed opens on Numbers */
	cw_expect_draft(CWORLD_ROW_SEED, "42", "the draft starts from the field");
	cw_type(r, '7');
	cw_type(r, '-');
	cw_type(r, '0');
	cw_expect_draft(CWORLD_ROW_SEED, "427-0", "digits and minus");
	cw_tap(r->close);
	cw_expect_draft(CWORLD_ROW_SEED, "42", "Cancel must keep the old seed");
	cw_edit_row(r, "seed");
	cw_layout = 1;
	cw_type(r, '9');
	cw_done(r);
	cw_expect_draft(CWORLD_ROW_SEED, "429", "Done keeps the typed seed");
	bool set = false;
	int64_t seed = 0;
	cw_submit(r, &set, &seed);
	assert(set && seed == 429 && "Create did not use the typed seed");
}

/* ---- 4. text seed -------------------------------------------------------- */
static void case_text_seed(const struct cw_roles* r) {
	cw_open_with("Words", "");
	cw_edit_row(r, "seed");
	cw_tap(r->previous); /* Numbers -> Letters (card 03: one set per press) */
	cw_layout = 0;
	cw_type(r, 'a');
	cw_type(r, 'b');
	cw_type(r, 'c');
	cw_expect_draft(CWORLD_ROW_SEED, "abc", "letters in the seed editor");
	cw_done(r);
	bool set = false;
	int64_t seed = 0;
	cw_submit(r, &set, &seed);
	assert(set && seed == 96354 && "\"abc\" must seed as String.hashCode");
}

/* ---- 5. pointer ---------------------------------------------------------- */
static void cw_point_at(int target) {
	struct gutil_button_bounds b;
	assert(cw_bounds(target, &b));
	fe_ir_x = (float)b.x + b.width / 2.0F;
	fe_ir_y = (float)b.y + b.height / 2.0F;
	cw_step();
	cw_step(); /* rested: the pointer rule types only a rested key */
}
static void case_pointer(const struct cw_roles* r) {
	if(fe_family != FE_REMOTE)
		return;
	cw_open_with("Ptr", "5");
	cw_edit_row(r, "name");
	cw_profile = OSK_FRONT_PROFILE_NAME20;
	cw_layout = 0;
	fe_ir_armed = true;
	fe_ir_x = 2.0F;
	fe_ir_y = 2.0F;
	cw_step();
	cw_point_at(cw_char_target('a'));
	cw_tap(r->click);
	cw_expect_draft(CWORLD_ROW_NAME, "Ptra", "pointer + A types the aimed key");
	cw_point_at(OSK_FRONT_CANCEL);
	cw_tap(r->click);
	assert(!cw_form().editing && "pointer Cancel did not close");
	cw_expect_draft(CWORLD_ROW_NAME, "Ptr", "pointer Cancel keeps the old name");
	fe_render(&screen_create_world);
	fe_ir_armed = false;
	cw_step();
	cw_profile = OSK_FRONT_PROFILE_DEFAULT;
}

static void run_family(enum fe_family family) {
	fe_attach(family);
	struct cw_roles r = cw_roles_for(family);
	case_name_pad(&r);
	case_seed_keypad(&r);
	case_text_seed(&r);
	case_pointer(&r);
	printf("PASS create world OSK (%s)\n", fe_family_name[family]);
}

int main(int argc, char** argv) {
	FILE* in = fopen("config_wii.json", "rb");
	assert(in && "config_wii.json missing; is the CWD the source root?");
	if(argc > 1)
		assert(cw_chdir(argv[1]) == 0);
	remove(CW_RUN_DIR "/config_wii.json");
	remove(CW_RUN_DIR "/config.json");
	cw_rmdir(CW_RUN_DIR "/saves");
	assert(cw_mkdir(CW_RUN_DIR) == 0 || errno == EEXIST);
	FILE* out = fopen(CW_RUN_DIR "/config_wii.json", "wb");
	assert(out);
	char buf[4096];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), in)) > 0)
		assert(fwrite(buf, 1, n, out) == n);
	fclose(in);
	fclose(out);
	assert(cw_chdir(CW_RUN_DIR) == 0);
	assert(config_create(&gstate.config_user, "config_wii.json"));
	assert(config_set_string(&gstate.config_user, "paths.worlds", "saves"));
	assert(config_set_string(&gstate.config_user, "mp.username", ""));

	for(int family = 0; family < FE_FAMILY_COUNT; family++)
		run_family((enum fe_family)family);

	config_destroy(&gstate.config_user);
	remove("config_wii.json");
	remove("config.json");
	assert(cw_chdir("..") == 0);
	cw_rmdir(CW_RUN_DIR);
	printf("PASS test_create_world_osk\n");
	return 0;
}
