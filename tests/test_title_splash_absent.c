/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * ci-1101/18: the title's splash when NO title/splashes.txt exists -- the
 * default install (none ships; Beta's list is Mojang content). Beta shows
 * "missingno" only because its jar always carries the list; a default CavEX
 * install showed that fixture-looking word on every boot. Rule: no list, no
 * splash (the date greetings still land, as in initGui). With a list the
 * roll is one of its lines.
 *
 * Same rig + TU set as test_title_tutorial (the real screen_title through the
 * real PLATFORM_WII input.c, in its own scratch run directory).
 */
#define main frontend_no_pointer_suite_main
#include "test_frontend_no_pointer.c"
#undef main

#define TS_RUN_DIR "tmp_title_splash_run"

const char* screen_title_test_splash(void);
/* Part A's in-game Apply leaf-light hold (screen_texturepacks.c, linked
 * here): this target did not link at e9394cdc3 without it (pre-existing, not
 * in that lane's focused list); a no-op double like test_texturepacks_screen's. */
void tex_atlas_leaf_lights_hold(bool on) { (void)on; }
float screen_title_test_splash_pulse(float t);

#include "game/seasonal.h"
#include <time.h>
/* The off-season roll sequence of the parent e3466bf2b build (this test built
 * on the parent sources and run with TS_PARENT_PRINT=1 prints it). */
#ifndef TS_PARENT_SEQUENCE
#define TS_PARENT_SEQUENCE "L0L1L2L4L0L4L2L4" /* parent e3466bf2b, 2026-11-24 */
#endif

/* SEASONAL-EASTER-LOGOS: a complete date through the seasonal clock seam. */
static struct tm ts_tm;
static time_t ts_clock(void) {
	return (time_t)1;
}
static struct tm* ts_localtime(const time_t* t) {
	(void)t;
	return &ts_tm;
}
static void ts_set_date(int y, int m, int d) {
	memset(&ts_tm, 0, sizeof ts_tm);
	ts_tm.tm_year = y - 1900;
	ts_tm.tm_mon = m - 1;
	ts_tm.tm_mday = d;
	ts_tm.tm_hour = 12;
}

/* The four initGui fixed-date greetings are legitimate without a list. */
static bool ts_is_date_greeting(const char* s) {
	return strcmp(s, "Happy birthday, ez!") == 0
		|| strcmp(s, "Happy birthday, Notch!") == 0
		|| strcmp(s, "Merry X-mas!") == 0
		|| strcmp(s, "Happy new year!") == 0;
}

static void ts_open_title(void) {
	fe_attach(FE_REMOTE);
	fe_open(&screen_title);
	fe_pointer_off();
	fe_step();
}

int main(void) {
	remove(TS_RUN_DIR "/assets/title/splashes.txt");
	fe_rmdir(TS_RUN_DIR "/assets/title");
	fe_rmdir(TS_RUN_DIR "/assets");
	remove(TS_RUN_DIR "/config_wii.json");
	fe_rmdir(TS_RUN_DIR "/" FE_SAVES_DIR);
	fe_rmdir(TS_RUN_DIR);
	assert((fe_mkdir(TS_RUN_DIR) == 0 || errno == EEXIST)
		   && "could not create the scratch run directory");
	fe_copy_file("config_wii.json", TS_RUN_DIR "/config_wii.json");
	assert(fe_chdir(TS_RUN_DIR) == 0 && "could not enter the scratch run dir");
	fe_config_open(false);
	fe_saves(0);
	/* config_wii.json's pack is "assets": neither candidate exists here. */
	assert(!fopen("assets/title/splashes.txt", "r"));

	for(int k = 0; k < 3; k++) {
		ts_open_title();
		const char* s = screen_title_test_splash();
		assert(strcmp(s, "missingno") != 0
			   && "no splashes.txt must draw NO splash, not 'missingno'");
		assert((s[0] == 0 || ts_is_date_greeting(s))
			   && "without a list only a date greeting may show");
	}
	puts("PASS no splashes.txt: empty splash (no 'missingno')");

	/* With a one-line list the roll is that line (unless a date greeting). */
	assert(fe_mkdir("assets") == 0 || errno == EEXIST);
	assert(fe_mkdir("assets/title") == 0 || errno == EEXIST);
	FILE* f = fopen("assets/title/splashes.txt", "w");
	assert(f);
	fputs("\n  Only line here!  \r\n\n", f);
	fclose(f);
	ts_open_title();
	const char* s = screen_title_test_splash();
	assert((strcmp(s, "Only line here!") == 0 || ts_is_date_greeting(s))
		   && "a present list is still rolled (trimmed)");
	puts("PASS splashes.txt present: its line is rolled");

	/* SEASONAL-CODE r2: the seasonal splash wiring through the real
	 * screen_title. A five-line list, so the private splash LCG's path shows
	 * in WHICH line each open rolls. */
	f = fopen("assets/title/splashes.txt", "w");
	assert(f);
	fputs("L0\nL1\nL2\nL3\nL4\n", f);
	fclose(f);
	bool beta_day = false;
	{
		time_t now = time(NULL);
		struct tm* lt = localtime(&now);
		beta_day = lt
			&& ((lt->tm_mon == 10 && lt->tm_mday == 9)
				|| (lt->tm_mon == 5 && lt->tm_mday == 1)
				|| (lt->tm_mon == 11 && lt->tm_mday == 24)
				|| (lt->tm_mon == 0 && lt->tm_mday == 1));
	}
	/* (a) Off (a forced out-of-season date, 0615: no switch any more,
	 * SEASONAL-ALWAYS-ON): the roll sequence is EXACTLY the parent's (e3466bf2b, no
	 * seasonal code; printed by this test built on the parent sources): the
	 * seasonal block makes no splash_next() call outside a season. */
	seasonal_configure(615);
	(void)seasonal_refresh();
	char seq[64] = "";
	for(int k = 0; k < 8; k++) {
		ts_open_title();
		strncat(seq, screen_title_test_splash(), sizeof(seq) - strlen(seq) - 1);
	}
	printf("splash sequence off-season: %s\n", seq);
	/* TS_PARENT_PRINT=1: the parent-golden run (built on the parent sources):
	 * print the sequence only. */
	const char* parent_print = getenv("TS_PARENT_PRINT");
	bool parent_run = parent_print && strcmp(parent_print, "1") == 0;
	if(!beta_day && !parent_run)
		assert(strcmp(seq, TS_PARENT_SEQUENCE) == 0
			   && "off-season roll sequence must equal the parent build's");
	if(!parent_run) {
	/* (b) Halloween / Christmas: always one of the season's own lines. */
	static const struct {
		int mmdd;
		enum seasonal_season season;
	} cases[] = {{1031, SEASON_HALLOWEEN}, {1101, SEASON_HALLOWEEN},
				 {1201, SEASON_CHRISTMAS}, {1215, SEASON_CHRISTMAS}};
	for(size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
		seasonal_configure(cases[c].mmdd);
		assert(seasonal_refresh() == cases[c].season);
		for(int k = 0; k < 6; k++) {
			ts_open_title();
			const char* s2 = screen_title_test_splash();
			bool ours = false;
			for(uint32_t r = 0; r < 3; r++)
				ours = ours || strcmp(s2, seasonal_splash(cases[c].season, r)) == 0;
			assert((ours || (beta_day && ts_is_date_greeting(s2)))
				   && "in a season the splash is one of its own lines");
		}
	}
	/* (c) Beta's Dec 24 greeting still wins over the Christmas line: the
	 * fixed-date overrides read the REAL clock, so this only bites on the
	 * real Dec 24; every other day it must be a Christmas line. */
	seasonal_configure(1224);
	assert(seasonal_refresh() == SEASON_CHRISTMAS);
	ts_open_title();
	{
		const char* s2 = screen_title_test_splash();
		time_t now = time(NULL);
		struct tm* lt = localtime(&now);
		if(lt && lt->tm_mon == 11 && lt->tm_mday == 24)
			assert(strcmp(s2, "Merry X-mas!") == 0 && "Beta's Dec 24 line wins");
		else
			assert(strncmp(s2, "L", 1) != 0 && "a seasonal line, not the list");
	}
	seasonal_configure(615);
	(void)seasonal_refresh();
	puts("PASS seasonal splash: off = parent roll sequence; in season = own lines");

	/* (d) SEASONAL-EASTER-LOGOS: Holy Week / Easter through the real title,
	 * a complete date on the clock seam (Easter 2026 = Apr 5). The line is
	 * one of that day's table lines; Good Friday and Holy Saturday hold the
	 * splash still (maintainer 2026-11-24): the renderer's scale factor is 1
	 * at every instant; every other day and season keeps Beta's pulse. */
	{
		seasonal_test_set_clock(ts_clock);
		seasonal_test_set_localtime(ts_localtime);
		static const struct {
			int m, d;
			enum seasonal_day_class c;
			bool still;
		} days[] = {{3, 29, SEASONAL_DAY_PALM_SUNDAY, false},
					{3, 30, SEASONAL_DAY_HOLY_MON_WED, false},
					{4, 2, SEASONAL_DAY_HOLY_THURSDAY, false},
					{4, 3, SEASONAL_DAY_GOOD_FRIDAY, true},
					{4, 4, SEASONAL_DAY_HOLY_SATURDAY, true},
					{4, 5, SEASONAL_DAY_EASTER_OCTAVE, false},
					{4, 12, SEASONAL_DAY_EASTER_OCTAVE, false},
					{10, 31, SEASONAL_DAY_HALLOWEEN, false},
					{12, 15, SEASONAL_DAY_CHRISTMAS, false},
					{6, 15, SEASONAL_DAY_NONE, false}};
		seasonal_configure(0);
		for(size_t i = 0; i < sizeof days / sizeof days[0]; i++) {
			ts_set_date(2026, days[i].m, days[i].d);
			(void)seasonal_refresh();
			assert(seasonal_current_day_class() == days[i].c);
			for(int k = 0; k < 4; k++) {
				ts_open_title();
				const char* s2 = screen_title_test_splash();
				if(days[i].c != SEASONAL_DAY_NONE && days[i].c != SEASONAL_DAY_HALLOWEEN
				   && days[i].c != SEASONAL_DAY_CHRISTMAS) {
					bool ours = false;
					const struct seasonal_snapshot* sn = seasonal_snapshot();
					size_t n = seasonal_day_splash(days[i].c, sn->easter_offset, 0, NULL);
					for(uint32_t r = 0; r < n; r++) {
						const char* l = NULL;
						seasonal_day_splash(days[i].c, sn->easter_offset, r, &l);
						ours = ours || strcmp(s2, l) == 0;
					}
					assert((ours || (beta_day && ts_is_date_greeting(s2)))
						   && "a Holy Week / Easter day shows one of its own lines");
				}
				float lo = 2.0F, hi = 0.0F;
				for(int t = 0; t < 1000; t++) {
					float p = screen_title_test_splash_pulse((float)t / 1000.0F);
					lo = p < lo ? p : lo;
					hi = p > hi ? p : hi;
				}
				if(days[i].still && !(beta_day && ts_is_date_greeting(s2)))
					assert(lo == 1.0F && hi == 1.0F
						   && "Good Friday / Holy Saturday: the splash is held still");
				else
					assert(hi - lo > 0.05F && "every other day keeps Beta's pulse");
			}
		}
		/* the exact Good Friday / Holy Saturday lines */
		ts_set_date(2026, 4, 3);
		(void)seasonal_refresh();
		ts_open_title();
		assert((strcmp(screen_title_test_splash(), "Good Friday.") == 0 || beta_day)
			   && "Good Friday's line");
		ts_set_date(2026, 4, 4);
		(void)seasonal_refresh();
		ts_open_title();
		assert((strcmp(screen_title_test_splash(), "Waiting for the dawn.") == 0
				|| beta_day)
			   && "Holy Saturday's line");
		seasonal_test_set_clock(NULL);
		seasonal_test_set_localtime(NULL);
		seasonal_configure(615);
		(void)seasonal_refresh();
		puts("PASS Holy Week / Easter splash lines; Good Friday + Holy Saturday held still");
	}
	}

	remove("assets/title/splashes.txt");
	fe_rmdir("assets/title");
	fe_rmdir("assets");
	fe_saves(0);
	remove("config_wii.json");
	remove("config.json");
	config_destroy(&gstate.config_user);
	assert(fe_chdir("..") == 0);
	fe_rmdir(TS_RUN_DIR);
	puts("PASS title splash absent");
	return 0;
}
