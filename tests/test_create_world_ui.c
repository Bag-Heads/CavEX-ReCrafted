/* ui-build-1026 T05, re-pinned by UI card 04 to the LOCKED Create tab
 * (bAB2-astra-create*.png), driven through the REAL screen_create_world.c on
 * the PLATFORM_WII input rig, all three controller families.
 *
 * What is proven here, each through real presses / pointer frames and the
 * screen's own observers (never a second opinion on its geometry):
 *   1. Beta field order [GuiCreateWorld.drawScreen l.120-124]: DOWN walks
 *      Name -> Seed -> Game mode -> Create world -> the tab strip, and wraps
 *      (UP is the reverse); LEFT/RIGHT never change the mode, A does.
 *   2. (retired with the New seed button: the locked form has none)
 *   3. Seeds as Beta reads them [actionPerformed l.75-86], via the real Create
 *      press: empty = random, numeric = parseLong, "0" = random, text and an
 *      out-of-range number = String.hashCode.
 *   4. (retired with the Details card: the locked form has none)
 *   5. Back (button and role) returns to the Load tab with the draft kept;
 *      "+" is the TAB key and never creates; a blank name disables Create
 *      (Beta l.107).
 *   6. Remote pointer: the locked rects focus their controls. */

#include "support/frontend_screen_rig.h"

struct tex_gfx texture_menu_background;

#include "game/gui/cworld_form_model.h"
#include "game/gui/play_session.h"
#include "network/world_copy.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern struct cworld_form screen_cworld_test_snapshot(bool* details_is_open);
extern const char* screen_cworld_test_focus_name(void);
extern unsigned screen_cworld_test_last_submit(bool* seed_set, int64_t* seed);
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

#define CW_RUN_DIR "tmp_create_world_ui_run"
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
	int close, click, up, down, left, right, page;
};
static struct cw_roles cw_roles_for(enum fe_family fam) {
	struct cw_roles r = {
		cw_code_for(fam, "inventory"), cw_code_for(fam, "gui_click"),
		cw_code_for(fam, "gui_up"),	   cw_code_for(fam, "gui_down"),
		cw_code_for(fam, "gui_left"),  cw_code_for(fam, "gui_right"),
		cw_code_for(fam, "gui_page"),
	};
	assert(r.close > 0 && r.click >= 0 && r.up >= 0 && r.down > 0
		   && r.left > 0 && r.right > 0 && r.page > 0
		   && "a menu role is unbound for this family");
	return r;
}

/* ---- driving ------------------------------------------------------------ */
static void cw_open(void) {
	screen_set(&screen_create_world);
	fe_idle();
	fe_screen_last = NULL;
	fe_screen_sets = 0;
}
static void cw_tap(int code) {
	fe_hold(code);
	screen_create_world.update(&screen_create_world, CW_DT);
	fe_idle();
}
static void cw_step(void) {
	fe_idle();
	screen_create_world.update(&screen_create_world, CW_DT);
}
static const char* cw_focus(void) { return screen_cworld_test_focus_name(); }
static void cw_expect(const char* want, const char* why) {
	if(strcmp(cw_focus(), want) != 0) {
		fprintf(stderr, "[%s] focus %s, want %s: %s\n", fe_family_name[fe_family],
				cw_focus(), want, why);
		assert(!"focus mismatch");
	}
}

/* Enter with a retained draft (the screen's real RESUME path). */
static void cw_open_with(const char* name, const char* seed) {
	struct cworld_form f;
	cworld_form_reset(&f);
	snprintf(f.name, sizeof(f.name), "%s", name);
	snprintf(f.seed, sizeof(f.seed), "%s", seed);
	play_session_store_draft(&f);
	cw_open();
	struct cworld_form got = screen_cworld_test_snapshot(NULL);
	assert(!strcmp(got.name, name) && !strcmp(got.seed, seed));
}

/* Walk to Create world with DOWN only and press A; returns what it submitted. */
static void cw_create_submits(const struct cw_roles* r, bool* set,
							  int64_t* seed) {
	for(int k = 0; k < 8 && strcmp(cw_focus(), "create"); k++)
		cw_tap(r->down);
	cw_expect("create", "DOWN never reached Create world");
	unsigned before = screen_cworld_test_last_submit(NULL, NULL);
	unsigned attempts = fe_world_create_attempts;
	cw_tap(r->click);
	assert(screen_cworld_test_last_submit(set, seed) == before + 1
		   && "A on Create world did not submit");
	/* ...and it reached the real create path (the rig's archive refuses). */
	assert(fe_world_create_attempts == attempts + 1);
}

/* ---- cases -------------------------------------------------------------- */

static void case_journal_names_taken(const struct cw_roles* r) {
	/* Use the copier itself to produce a valid durable ownership journal. */
	assert(cw_mkdir("saves") == 0 || errno == EEXIST);
	assert(cw_mkdir("saves/Journal") == 0);
	struct world_copy* copy = world_copy_survey_begin("saves/Journal", 4096);
	assert(copy);
	unsigned steps = 0;
	while(world_copy_step(copy, 1) == WORLD_COPY_SURVEYING)
		assert(++steps < 1000);
	assert(world_copy_get_result(copy)->state == WORLD_COPY_READY);
	assert(!strcmp(world_copy_get_result(copy)->destination, "saves/Journal (backup)"));
	assert(world_copy_start(copy, UINT64_MAX) == WORLD_COPY_COPYING);
	struct stat marker;
	while(stat("saves/Journal (backup)/.incomplete", &marker) != 0) {
		assert(world_copy_step(copy, 1) == WORLD_COPY_COPYING);
		assert(++steps < 1000);
	}
	world_copy_release(copy); /* Simulate interruption, retaining journal/marker. */
	struct world_copy_journals* journals;
	assert(world_copy_journals_read("saves", &journals));
	assert(world_copy_journals_contains(journals, "saves/Journal (backup)"));
	world_copy_journals_free(journals);

	for(int absent = 0; absent < 2; absent++) {
		if(absent) {
			assert(remove("saves/Journal (backup)/.incomplete") == 0);
			assert(cw_rmdir("saves/Journal (backup)") == 0);
		}
		cw_open_with("Journal (backup)", "42");
		/* UI card 04: no folder line is drawn any more (the Details card
		 * is gone); the reservation itself is what matters. */
		char reserved[256];
		assert(screen_sworld_test_reserve_beta("saves", "Journal (backup)",
			reserved, sizeof(reserved)));
		assert(!strcmp(reserved, "saves/Journal (backup)-"));
		assert(cw_rmdir(reserved) == 0);
		bool set;
		int64_t seed;
		cw_create_submits(r, &set, &seed);
		struct stat st;
		assert(stat("saves/.world-copy-1.owner", &st) == 0);
		assert((stat("saves/Journal (backup)", &st) != 0) == absent);
	}
	assert(remove("saves/.world-copy-1.owner") == 0);
	char reserved[256];
	assert(screen_sworld_test_reserve_beta("saves", "Journal (backup)",
		reserved, sizeof(reserved)));
	assert(!strcmp(reserved, "saves/Journal (backup)"));
	assert(cw_rmdir(reserved) == 0);
	assert(cw_rmdir("saves/Journal") == 0);
}

static void case_beta_field_order(const struct cw_roles* r) {
	play_session_clear_draft();
	cw_open();
	cw_expect("name", "Beta initGui focuses the name field");
	static const char* const order[] = {"seed", "survival", "create",
										"tab_create", "name"};
	for(size_t k = 0; k < 5; k++) {
		cw_tap(r->down);
		cw_expect(order[k], "DOWN order is not Name, Seed, Game mode, Create, tabs");
	}
	static const char* const back[] = {"tab_create", "create", "survival", "seed",
									   "name"};
	for(size_t k = 0; k < 5; k++) {
		cw_tap(r->up);
		cw_expect(back[k], "UP order is not the reverse");
	}
	/* UI card 04: LEFT/RIGHT on Seed and Game mode change nothing; A on Game
	 * mode switches it and the reported id follows the mode. */
	cw_tap(r->down);
	cw_tap(r->right);
	cw_expect("seed", "RIGHT on the seed row moved");
	cw_tap(r->down);
	cw_tap(r->right);
	cw_tap(r->left);
	cw_expect("survival", "LEFT/RIGHT on the mode row");
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_SURVIVAL);
	cw_tap(r->click);
	cw_expect("creative", "A on the mode row");
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_CREATIVE);
	cw_tap(r->click);
	cw_expect("survival", "A again on the mode row");
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_SURVIVAL);
	assert(fe_screen_sets == 0);
}

static void case_seed_semantics(const struct cw_roles* r) {
	static const struct {
		const char* text;
		bool set;
		int64_t seed;
	} cases[] = {
		{"", false, 0},		 /* empty = Random().nextLong() */
		{"0", false, 0},	 /* parseLong 0 keeps random (`!= 0L`) */
		{"-123", true, -123}, /* numeric = parseLong */
		{"9223372036854775807", true, INT64_MAX},
		{"abc", true, 96354},	   /* "abc".hashCode() */
		{"Glacier", true, 1772835215}, /* "Glacier".hashCode() */
		{"9223372036854775808", true,
		 -1773151197}, /* overflow -> hashCode, negative, sign-extended */
		{"+5", true, 1386},				 /* Java 6 rejects '+' -> hashCode */
	};
	for(size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
		cw_open_with("New World", cases[k].text);
		bool set = !cases[k].set;
		int64_t seed = 0;
		cw_create_submits(r, &set, &seed);
		if(set != cases[k].set || (set && seed != cases[k].seed)) {
			fprintf(stderr, "seed \"%s\": set=%d seed=%lld\n", cases[k].text,
					set, (long long)seed);
			assert(!"Create submitted a seed Beta would not");
		}
	}
}

static void case_cancel_back_plus(const struct cw_roles* r) {
	/* Back = Beta's Cancel id 1: back to the parent (Load), draft kept. */
	cw_open_with("Kept", "42");
	for(int k = 0; k < 8 && strcmp(cw_focus(), "create"); k++)
		cw_tap(r->down);
	cw_tap(r->right);
	cw_expect("cancel", "route to Back");
	cw_tap(r->right);
	cw_expect("cancel", "the action row does not wrap");
	unsigned before = screen_cworld_test_last_submit(NULL, NULL);
	cw_tap(r->click);
	assert(fe_screen_last == &screen_select_world && fe_screen_sets == 1
		   && play_session_tab() == PLAY_TAB_LOAD && "Back did not return to Load");
	assert(screen_cworld_test_last_submit(NULL, NULL) == before);
	struct cworld_form kept;
	assert(play_session_restore_draft(&kept) && !strcmp(kept.name, "Kept")
		   && !strcmp(kept.seed, "42"));

	/* The Back role from the name field does the same. */
	cw_open_with("Kept", "42");
	cw_tap(r->close);
	assert(fe_screen_last == &screen_select_world && fe_screen_sets == 1);

	/* UI card 04: "+" is the TAB key (Join; no Join screen in this rig), it
	 * never creates. */
	cw_open_with("Plus", "77");
	cw_expect("name", "resume focus");
	cw_tap(r->page);
	assert(screen_cworld_test_last_submit(NULL, NULL) == before
		   && "+ created a world");
	assert(!screen_cworld_test_snapshot(NULL).editing);

	/* Blank name: Create disabled (Beta l.107); DOWN skips to Back, LEFT
	 * cannot reach the disabled button, A on Back leaves without creating. */
	cw_open_with("", "");
	unsigned b2 = screen_cworld_test_last_submit(NULL, NULL);
	for(int k = 0; k < 3; k++)
		cw_tap(r->down);
	cw_expect("cancel", "a disabled Create must be skipped");
	cw_tap(r->left);
	cw_expect("cancel", "LEFT reached a disabled Create");
	cw_tap(r->click);
	assert(screen_cworld_test_last_submit(NULL, NULL) == b2);
}

/* The locked rects (bAB2-astra-create.png), aimed at their centres. */
static void case_pointer_rects(const struct cw_roles* r) {
	if(fe_family != FE_REMOTE)
		return;
	static const struct {
		int x, y, w, h;
		const char* name;
	} rects[] = {
		{56, 138, 528, 42, "name"},	   {56, 190, 528, 42, "seed"},
		{56, 242, 528, 42, "survival"}, {56, 366, 256, 40, "create"},
		{328, 366, 256, 40, "cancel"},
	};
	play_session_clear_draft();
	cw_open();
	for(size_t k = 0; k < sizeof(rects) / sizeof(rects[0]); k++) {
		fe_ir_armed = true;
		fe_ir_x = 2.0F;
		fe_ir_y = 2.0F;
		cw_step();
		fe_ir_x = (float)rects[k].x + rects[k].w / 2.0F;
		fe_ir_y = (float)rects[k].y + rects[k].h / 2.0F;
		cw_step();
		cw_expect(rects[k].name, "pointer on a locked rect");
	}
	/* Pointer resting on Game mode + A switches it. */
	fe_ir_x = 56 + 264;
	fe_ir_y = 242 + 21;
	cw_step();
	cw_tap(r->click);
	assert(screen_cworld_test_snapshot(NULL).mode == CWORLD_MODE_CREATIVE);
	fe_ir_armed = false;
	cw_step();
}

static void run_family(enum fe_family family) {
	fe_attach(family);
	struct cw_roles r = cw_roles_for(family);
	case_beta_field_order(&r);
	case_seed_semantics(&r);
	case_cancel_back_plus(&r);
	case_pointer_rects(&r);
	case_journal_names_taken(&r);
	printf("PASS create world UI (%s)\n", fe_family_name[family]);
}

extern void screen_cworld_test_derive_folder(const char*, char*, size_t);
extern int screen_sworld_test_row(size_t, const char**, const char**, const char**, int64_t*, int64_t*);
extern void screen_sworld_test_row_meta(size_t, char*, size_t);
extern size_t screen_sworld_test_resolve_step(size_t);
extern size_t screen_sworld_test_row_count(void);
static bool fail_archive;
bool __real_level_archive_create(struct level_archive*, string_t);
bool __wrap_level_archive_create(struct level_archive* la, string_t name) {
	return fail_archive ? false : __real_level_archive_create(la, name);
}
static void downloaded_worlds(void) {
	char folder[128];
	screen_cworld_test_derive_folder(".", folder, sizeof(folder)); assert(!strcmp(folder, "_"));
	screen_cworld_test_derive_folder(" .Hidden ", folder, sizeof(folder)); assert(!strcmp(folder, "_Hidden"));
	screen_cworld_test_derive_folder("Normal.name", folder, sizeof(folder)); assert(!strcmp(folder, "Normal.name"));
	cw_open_with(".Display", "42");
	assert(!strcmp(screen_cworld_test_snapshot(NULL).name, ".Display"));
	assert(cw_mkdir("saves") == 0 || errno == EEXIST);
	assert(cw_mkdir("saves/__MACOSX") == 0);
	assert(cw_mkdir("saves/Nested") == 0);
	assert(cw_mkdir("saves/Nested/Inner") == 0);
	FILE* f = fopen("saves/Nested/Inner/level.dat", "wb"); assert(f); fputs("synthetic", f); fclose(f);
	fail_archive = true;
	screen_select_world.reset(&screen_select_world, 640, 480);
	while(screen_sworld_test_resolve_step(8)) {}
	assert(screen_sworld_test_row_count() == 1);
	assert(screen_sworld_test_row(0, NULL, NULL, NULL, NULL, NULL) == 3);
	char meta[128]; screen_sworld_test_row_meta(0, meta, sizeof(meta));
	assert(!strcmp(meta, "This world is inside another folder"));
	/* Two child worlds are ambiguous; a present corrupt root is ordinary unreadable. */
	assert(cw_mkdir("saves/Nested/Other") == 0);
	f = fopen("saves/Nested/Other/level.dat", "wb"); assert(f); fclose(f);
	screen_select_world.reset(&screen_select_world, 640, 480); screen_sworld_test_resolve_step(8);
	screen_sworld_test_row_meta(0, meta, sizeof(meta)); assert(!strcmp(meta, "Unreadable save"));
	remove("saves/Nested/Other/level.dat"); cw_rmdir("saves/Nested/Other");
	f = fopen("saves/Nested/level.dat", "wb"); assert(f); fclose(f);
	screen_select_world.reset(&screen_select_world, 640, 480); screen_sworld_test_resolve_step(8);
	screen_sworld_test_row_meta(0, meta, sizeof(meta)); assert(!strcmp(meta, "Unreadable save"));
	fail_archive = false;
	remove("saves/Nested/level.dat"); remove("saves/Nested/Inner/level.dat");
	cw_rmdir("saves/Nested/Inner"); cw_rmdir("saves/Nested"); cw_rmdir("saves/__MACOSX"); cw_rmdir("saves");
	puts("PASS select/create world: nested hint, ambiguous/root refusal, Mac junk, leading-dot folder/display");
}

static void* refuse_list_owner(size_t size) {
	(void)size;
	return NULL;
}
static void migrated_card_create(void) {
	/* Actual P5 directory spellings. Beta GuiCreateWorld.initGui focuses Name;
	 * generateUnusedFolderName appends "-" (no space), preserving display name.
	 * ../mcb173-retromcp/minecraft/src/net/minecraft/src/GuiCreateWorld.java. */
	static const char* const names[]={"New World","New World 2","New World 3",
		"New World -","New World --","New World ---","New World ----",
		"CavEX Tutorial","CaveWii Tutorial","CaveWii Test 1","New World 120"};
	assert(cw_mkdir("saves")==0);
	char path[160];
	for(size_t k=0;k<sizeof names/sizeof names[0];k++) {
		snprintf(path,sizeof path,"saves/%s",names[k]);
		assert(cw_mkdir(path)==0);
	}
	screen_select_world.reset(&screen_select_world,640,480);
	while(!screen_sworld_settled()) screen_sworld_test_resolve_step(8);
	assert(screen_sworld_row_of_directory("New World 120")>=0);
	assert(screen_sworld_row_of_directory("new world 120")==-1);
	assert(screen_sworld_row_of_directory("Absent")==-1);
	assert(screen_sworld_row_of_directory("CavEX Tutorial")==-1);
	assert(screen_sworld_row_of_directory("CaveWii Tutorial")==-1);
	for(int k=7;k<=8;k++) {
		screen_sworld_set_journey_tutorial_directory(names[k]);
		screen_select_world.reset(&screen_select_world,640,480);
		while(!screen_sworld_settled()) screen_sworld_test_resolve_step(8);
		assert(screen_sworld_row_of_directory(names[k])>=0);
		assert(screen_sworld_row_of_directory(names[15-k])==-1);
	}
	screen_sworld_set_journey_tutorial_directory(NULL);
	screen_select_world.reset(&screen_select_world,640,480);
	assert(screen_sworld_row_of_directory("CaveWii Tutorial")==-1);
	assert(!screen_sworld_list_failed());
	screen_sworld_test_set_owner_alloc_hook(refuse_list_owner);
	screen_select_world.reset(&screen_select_world,640,480);
	assert(screen_sworld_settled() && screen_sworld_list_failed());
	screen_sworld_test_set_owner_alloc_hook(NULL);
	screen_select_world.reset(&screen_select_world,640,480);
	assert(!screen_sworld_list_failed());
	struct cw_roles r=cw_roles_for(FE_REMOTE);
	play_session_clear_draft(); cw_open();
	struct cworld_form f=screen_cworld_test_snapshot(NULL);
	assert(!strcmp(f.name,"New World") && !f.seed[0] && !f.editing);
	assert(cworld_form_create_enabled(&f));
	for(int frame=0;frame<120*60;frame++) {
		cw_step();
		assert(!screen_cworld_create_ready());
	}
	cw_expect("name","P5 stall: the idle robot never moved initial focus");
	/* UI card 04: no folder line is drawn any more; the reservation is. */
	char reserved[256];
	assert(screen_sworld_test_reserve_beta("saves","New World",reserved,sizeof reserved));
	assert(!strcmp(reserved,"saves/New World-") && cw_rmdir(reserved)==0);
	for(int k=0;k<3;k++) cw_tap(r.down);
	assert(screen_cworld_create_ready());
	unsigned before=fe_world_create_attempts;
	cw_tap(r.click); /* UI card 04: A on Create world ("+" is the tab key) */
	assert(fe_world_create_attempts==before+1);
	assert(!strcmp(screen_cworld_test_snapshot(NULL).name,"New World"));
	for(size_t k=0;k<sizeof names/sizeof names[0];k++) {
		snprintf(path,sizeof path,"saves/%s",names[k]);
		assert(cw_rmdir(path)==0); /* unchanged original directories */
	}
	assert(cw_rmdir("saves")==0);
	puts("PASS migrated 11-world card: idle120s Name/not-ready; enabled; New World- reserved; player DOWNx3/A on Create submits; originals intact");
}
int main(int argc, char** argv) {
	/* The screen stat()s the saves dir and the rig may write config.json:
	 * run inside a scratch dir under the BUILD tree (argv[1]). */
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

	fe_attach(FE_REMOTE);
	migrated_card_create();
	downloaded_worlds();
	for(int family = 0; family < FE_FAMILY_COUNT; family++)
		run_family((enum fe_family)family);

	config_destroy(&gstate.config_user);
	remove("config_wii.json");
	remove("config.json");
	assert(cw_chdir("..") == 0);
	cw_rmdir(CW_RUN_DIR);
	printf("PASS test_create_world_ui\n");
	return 0;
}
