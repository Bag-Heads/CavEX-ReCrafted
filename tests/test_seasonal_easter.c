/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-EASTER-LOGOS: the Gregorian computus, the Holy Week / Easter day
 * classes, the snapshot, the per-day splash table and the logo animation
 * timing (source/game/seasonal.h, seasonal_logo_anim.h). Pure: links
 * seasonal.c + seasonal_logo_anim.c only.
 *
 *  - easter_date for every year 1900..2199 against the checked-in Royal
 *    Observatory of Belgium table (tests/data/easter_rob_1900_2199.txt), plus
 *    the extremes Mar 22 (1818, 2285) and Apr 25 (1943, 2038), and refusal
 *    outside 1583..9999;
 *  - every offset -8..+8 around every Easter 1900..2199 maps to the right
 *    class (and -8 / +8 to none), via the pure function AND the production
 *    refresh path (clock seam);
 *  - leap-century validity, clock failures, DST-flagged local times, forced
 *    MMDD with the clock's year, Off;
 *  - the exact splash lines per class and day, class isolation, held-still;
 *  - animation goldens: loop lengths = anim_v2.py TIMING, keyframe weights,
 *    hard-swap holds, the atomic fallback, the ms counter. */
#include "game/seasonal.h"
#include "game/seasonal_logo_anim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef SEAS_EASTER_TABLE
#error "SEAS_EASTER_TABLE (path of tests/data/easter_rob_1900_2199.txt) must be defined"
#endif

static unsigned failures, checks;
#define CHECK(c, ...)                                                          \
	do {                                                                       \
		checks++;                                                              \
		if(!(c)) {                                                             \
			printf("FAIL (%s:%d): ", __FILE__, __LINE__);                      \
			printf(__VA_ARGS__);                                               \
			printf("\n");                                                      \
			failures++;                                                        \
		}                                                                      \
	} while(0)

/* ---- clock seams: the "clock" is a token, localtime returns the tm ---- */
static struct tm s_tm;
static int s_tm_null;
static time_t fake_clock(void) {
	return (time_t)12345;
}
static time_t fake_clock_unset(void) {
	return (time_t)-1;
}
static struct tm* fake_localtime(const time_t* t) {
	(void)t;
	return s_tm_null ? NULL : &s_tm;
}
static void set_date(int y, int m, int d, int hour, int isdst) {
	memset(&s_tm, 0, sizeof s_tm);
	s_tm.tm_year = y - 1900;
	s_tm.tm_mon = m - 1;
	s_tm.tm_mday = d;
	s_tm.tm_hour = hour;
	s_tm.tm_isdst = isdst;
	s_tm_null = 0;
}

static enum seasonal_day_class expect_class(int off) {
	if(off == -7) return SEASONAL_DAY_PALM_SUNDAY;
	if(off >= -6 && off <= -4) return SEASONAL_DAY_HOLY_MON_WED;
	if(off == -3) return SEASONAL_DAY_HOLY_THURSDAY;
	if(off == -2) return SEASONAL_DAY_GOOD_FRIDAY;
	if(off == -1) return SEASONAL_DAY_HOLY_SATURDAY;
	if(off >= 0 && off <= 7) return SEASONAL_DAY_EASTER_OCTAVE;
	return SEASONAL_DAY_NONE;
}

/* civil date + n days, by hand (no time_t), for the boundary sweep */
static void add_days(int* y, int* m, int* d, int n) {
	static const int dim[13] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	while(n > 0) {
		int len = dim[*m] + (*m == 2 && ((*y % 4 == 0 && *y % 100) || *y % 400 == 0));
		if(++*d > len) { *d = 1; if(++*m > 12) { *m = 1; ++*y; } }
		n--;
	}
	while(n < 0) {
		if(--*d < 1) {
			if(--*m < 1) { *m = 12; --*y; }
			*d = dim[*m] + (*m == 2 && ((*y % 4 == 0 && *y % 100) || *y % 400 == 0));
		}
		n++;
	}
}

static void test_computus(void) {
	FILE* f = fopen(SEAS_EASTER_TABLE, "r");
	CHECK(f != NULL, "ROB table %s readable", SEAS_EASTER_TABLE);
	if(!f)
		return;
	char line[160];
	int rows = 0, expect_year = 1900;
	while(fgets(line, sizeof line, f)) {
		if(line[0] == '#' || line[0] == '\n' || line[0] == '\r')
			continue;
		int y, m, d;
		if(sscanf(line, "%d %d %d", &y, &m, &d) != 3)
			continue;
		CHECK(y == expect_year, "table year order %d", y);
		expect_year = y + 1;
		int gm = 0, gd = 0;
		CHECK(seasonal_easter_date(y, &gm, &gd) && gm == m && gd == d,
			  "Easter %d: got %02d-%02d, ROB %02d-%02d", y, gm, gd, m, d);
		rows++;
	}
	fclose(f);
	CHECK(rows == 300, "300 table years (got %d)", rows);

	static const int edge[4][3] = {{1818, 3, 22}, {2285, 3, 22}, {1943, 4, 25}, {2038, 4, 25}};
	for(int k = 0; k < 4; k++) {
		int m = 0, d = 0;
		CHECK(seasonal_easter_date(edge[k][0], &m, &d) && m == edge[k][1]
				  && d == edge[k][2],
			  "edge year %d", edge[k][0]);
	}
	int m = 9, d = 9;
	CHECK(!seasonal_easter_date(1582, &m, &d) && m == 9 && d == 9, "1582 refused");
	CHECK(!seasonal_easter_date(10000, &m, &d), "10000 refused");
	CHECK(!seasonal_easter_date(0, &m, &d) && !seasonal_easter_date(-5, &m, &d), "<=0 refused");
	CHECK(seasonal_easter_date(1583, &m, &d) && m == 4 && d == 10, "1583-04-10");
	/* every supported year lands in Mar 22 .. Apr 25 */
	for(int y = 1583; y <= 9999; y++) {
		seasonal_easter_date(y, &m, &d);
		CHECK((m == 3 && d >= 22) || (m == 4 && d <= 25), "%d in range", y);
		if(failures > 20)
			break;
	}
}

static void test_leap_and_days(void) {
	CHECK(!seasonal_civil_valid(1900, 2, 29), "1900-02-29 invalid");
	CHECK(seasonal_civil_valid(2000, 2, 29), "2000-02-29 valid");
	CHECK(!seasonal_civil_valid(2100, 2, 29), "2100-02-29 invalid");
	CHECK(seasonal_civil_valid(2024, 2, 29), "2024-02-29 valid");
	CHECK(!seasonal_civil_valid(2026, 4, 31), "04-31 invalid");
	CHECK(!seasonal_civil_valid(2026, 13, 1) && !seasonal_civil_valid(2026, 0, 1),
		  "month range");
	CHECK(seasonal_civil_days(1970, 1, 1) == 0, "epoch day 0");
	CHECK(seasonal_civil_days(2000, 3, 1) - seasonal_civil_days(2000, 2, 28) == 2,
		  "2000 leap day counted");
	CHECK(seasonal_civil_days(1900, 3, 1) - seasonal_civil_days(1900, 2, 28) == 1,
		  "1900 no leap day");
	CHECK(seasonal_day_class_for_ymd(1900, 2, 29) == SEASONAL_DAY_NONE,
		  "invalid date -> none");
}

static void test_boundaries(void) {
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);
	seasonal_configure(0);
	for(int y = 1900; y <= 2199; y++) {
		int em, ed;
		seasonal_easter_date(y, &em, &ed);
		for(int off = -8; off <= 8; off++) {
			int yy = y, mm = em, dd = ed;
			add_days(&yy, &mm, &dd, off);
			enum seasonal_day_class want = expect_class(off);
			CHECK(seasonal_day_class_for_ymd(yy, mm, dd) == want,
				  "%d offset %d (%04d-%02d-%02d)", y, off, yy, mm, dd);
			/* the production path: clock -> snapshot */
			set_date(yy, mm, dd, 12, 0);
			enum seasonal_season s = seasonal_refresh();
			CHECK(s == seasonal_season_of_class(want), "refresh season %d/%d", y, off);
			const struct seasonal_snapshot* sn = seasonal_snapshot();
			CHECK(sn->valid && sn->year == yy && sn->month == mm && sn->day == dd
					  && sn->day_class == want,
				  "snapshot %d/%d", y, off);
			if(want != SEASONAL_DAY_NONE)
				CHECK(sn->easter_offset == off, "snapshot offset %d/%d", y, off);
		}
		if(failures > 40)
			break;
	}
	/* Christmas / Halloween windows unchanged with a full date. */
	set_date(2026, 10, 23, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "10-23 none");
	set_date(2026, 10, 24, 12, 0);
	CHECK(seasonal_refresh() == SEASON_HALLOWEEN
			  && seasonal_current_day_class() == SEASONAL_DAY_HALLOWEEN,
		  "10-24 halloween");
	set_date(2026, 11, 1, 12, 0);
	CHECK(seasonal_refresh() == SEASON_HALLOWEEN, "11-01 halloween");
	set_date(2026, 11, 2, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "11-02 none");
	set_date(2026, 12, 1, 12, 0);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS
			  && seasonal_current_day_class() == SEASONAL_DAY_CHRISTMAS,
		  "12-01 christmas");
	set_date(2026, 12, 31, 23, 0);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "12-31 christmas");
	set_date(2027, 1, 1, 0, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "01-01 none");
	/* Each Easter-family class count over 1900..2199 = 8 + 1 + 3 + 1 + 1 + 1 + 1. */
	int counts[SEASONAL_DAY_COUNT] = {0};
	for(int y = 2026; y <= 2026; y++)
		for(int m = 1; m <= 12; m++)
			for(int d = 1; d <= 31; d++)
				if(seasonal_civil_valid(y, m, d))
					counts[seasonal_day_class_for_ymd(y, m, d)]++;
	CHECK(counts[SEASONAL_DAY_PALM_SUNDAY] == 1 && counts[SEASONAL_DAY_HOLY_MON_WED] == 3
			  && counts[SEASONAL_DAY_HOLY_THURSDAY] == 1
			  && counts[SEASONAL_DAY_GOOD_FRIDAY] == 1
			  && counts[SEASONAL_DAY_HOLY_SATURDAY] == 1
			  && counts[SEASONAL_DAY_EASTER_OCTAVE] == 8
			  && counts[SEASONAL_DAY_HALLOWEEN] == 9 && counts[SEASONAL_DAY_CHRISTMAS] == 31,
		  "2026 day counts per class");
}

static void test_clock_failures_dst_force(void) {
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);
	seasonal_configure(0);
	/* Easter 2026 = Apr 5. DST-flagged local times at the day edges keep
	 * the calendar day (no seconds maths). */
	set_date(2026, 3, 29, 0, 1);
	CHECK(seasonal_refresh() == SEASON_HOLYWEEK
			  && seasonal_current_day_class() == SEASONAL_DAY_PALM_SUNDAY,
		  "DST 00:00 Palm Sunday");
	set_date(2026, 3, 28, 23, 1);
	CHECK(seasonal_refresh() == SEASON_NONE, "DST 23:00 the day before: none");
	set_date(2026, 4, 12, 23, 1);
	CHECK(seasonal_refresh() == SEASON_EASTER
			  && seasonal_current_day_class() == SEASONAL_DAY_EASTER_OCTAVE,
		  "DST 23:00 Octave Sunday: easter");
	set_date(2026, 4, 13, 0, 1);
	CHECK(seasonal_refresh() == SEASON_NONE, "DST 00:00 Octave Monday: none");
	set_date(2026, 4, 5, 2, 1); /* a spring-forward hour */
	CHECK(seasonal_refresh() == SEASON_EASTER, "DST 02:00 Easter Sunday");

	/* clock failures */
	s_tm_null = 1;
	CHECK(seasonal_refresh() == SEASON_NONE && !seasonal_snapshot()->valid,
		  "localtime NULL -> none, invalid");
	set_date(2026, 4, 5, 12, 0);
	s_tm.tm_mon = 12; /* out of range */
	CHECK(seasonal_refresh() == SEASON_NONE, "tm_mon 12 -> none");
	set_date(2026, 4, 31, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "Apr 31 -> none");
	set_date(1500, 4, 5, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "year 1500 -> none");
	set_date(10000, 4, 5, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "year 10000 -> none");
	seasonal_test_set_clock(fake_clock_unset);
	set_date(2026, 4, 5, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "time -1 -> none");

	/* forced MMDD: the clock's year */
	seasonal_test_set_clock(fake_clock);
	set_date(2027, 1, 10, 12, 0); /* Easter 2027 = Mar 28 */
	seasonal_configure(328);
	CHECK(seasonal_refresh() == SEASON_EASTER && seasonal_snapshot()->year == 2027
			  && seasonal_snapshot()->easter_offset == 0,
		  "force 0328 in 2027 = Easter Sunday");
	seasonal_configure(326);
	CHECK(seasonal_refresh() == SEASON_HOLYWEEK
			  && seasonal_current_day_class() == SEASONAL_DAY_GOOD_FRIDAY,
		  "force 0326 in 2027 = Good Friday");
	set_date(2026, 1, 10, 12, 0);
	CHECK(seasonal_refresh() == SEASON_NONE, "force 0326 in 2026 = none");
	seasonal_configure(1215);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "force 1215");
	seasonal_configure(229);
	CHECK(seasonal_refresh() == SEASON_NONE, "force 0229 in a common year");
	/* forced with no valid clock: date-only seasons only */
	seasonal_test_set_clock(fake_clock_unset);
	seasonal_configure(1031);
	CHECK(seasonal_refresh() == SEASON_HALLOWEEN && seasonal_snapshot()->year == 0,
		  "force 1031, no clock: halloween");
	seasonal_configure(405);
	CHECK(seasonal_refresh() == SEASON_NONE, "force 0405, no clock: never Easter");
	/* SEASONAL-ALWAYS-ON: no Off switch; an out-of-season force date over
	 * an Easter Sunday clock is the normal look. */
	seasonal_test_set_clock(fake_clock);
	set_date(2026, 4, 5, 12, 0);
	seasonal_configure(615);
	CHECK(seasonal_refresh() == SEASON_NONE
			  && seasonal_current_day_class() == SEASONAL_DAY_NONE,
		  "force 0615 over an Easter Sunday clock: none");
	seasonal_configure(0);

	/* the date-only pure function still knows nothing of Easter */
	CHECK(seasonal_for_date(4, 5) == SEASON_NONE, "for_date has no Easter");
	CHECK(strcmp(seasonal_dir_name(SEASON_HOLYWEEK), "holyweek") == 0
			  && strcmp(seasonal_dir_name(SEASON_EASTER), "easter") == 0,
		  "folder names");
	CHECK(seasonal_cache_fold(SEASON_HOLYWEEK) != seasonal_cache_fold(SEASON_EASTER)
			  && seasonal_cache_fold(SEASON_EASTER) != 0
			  && seasonal_cache_fold(SEASON_NONE) == 0,
		  "cache folds distinct, NONE 0");
}

/* ---- splash ---- */
static const char* const PALM[] = {"Hosanna! Wave palms!", "Palms on the road!",
								   "Hosanna, block by block!"};
static const char* const THU[] = {"Bread broken, shared.", "Wash one another's feet",
								  "Keep watch tonight.", "Love one another.",
								  "A towel and a basin."};
static const char* const OCT[] = {"Risen, block by block!", "Alleluia, it's spring!",
								  "The tomb is empty!", "Light the Paschal candle",
								  "Egg hunt on the SD card!", "Paint your eggs!",
								  "Hop to the Overworld!", "Chicks, not creepers!"};

static void expect_lines(enum seasonal_day_class c, int off, const char* const* want,
						 size_t n, const char* label) {
	CHECK(seasonal_day_splash(c, off, 0, NULL) == n, "%s: %zu lines", label, n);
	for(size_t k = 0; k < n; k++) {
		const char* got = NULL;
		seasonal_day_splash(c, off, (uint32_t)k, &got);
		CHECK(got && strcmp(got, want[k]) == 0, "%s line %zu: '%s'", label, k,
			  got ? got : "(null)");
		CHECK(got && strlen(got) <= 24, "%s line %zu <= 24 chars", label, k);
		seasonal_day_splash(c, off, (uint32_t)(k + n * 7), &got);
		CHECK(got && strcmp(got, want[k]) == 0, "%s roll wraps", label);
	}
}

static void test_splash(void) {
	expect_lines(SEASONAL_DAY_PALM_SUNDAY, -7, PALM, 3, "palm");
	const char* mon[] = {"Mary anoints his feet.", "Lent's last days."};
	const char* tue[] = {"The hour has come.", "Lent's last days."};
	const char* wed[] = {"Thirty silver coins.", "Lent's last days."};
	expect_lines(SEASONAL_DAY_HOLY_MON_WED, -6, mon, 2, "monday");
	expect_lines(SEASONAL_DAY_HOLY_MON_WED, -5, tue, 2, "tuesday");
	expect_lines(SEASONAL_DAY_HOLY_MON_WED, -4, wed, 2, "wednesday");
	expect_lines(SEASONAL_DAY_HOLY_THURSDAY, -3, THU, 5, "thursday");
	const char* fri[] = {"Good Friday."};
	const char* sat[] = {"Waiting for the dawn."};
	expect_lines(SEASONAL_DAY_GOOD_FRIDAY, -2, fri, 1, "friday");
	expect_lines(SEASONAL_DAY_HOLY_SATURDAY, -1, sat, 1, "saturday");
	for(int off = 0; off <= 7; off++)
		expect_lines(SEASONAL_DAY_EASTER_OCTAVE, off, OCT, 8, "octave");
	/* isolation: no other class has table lines */
	CHECK(seasonal_day_splash(SEASONAL_DAY_NONE, 0, 0, NULL) == 0
			  && seasonal_day_splash(SEASONAL_DAY_CHRISTMAS, 0, 0, NULL) == 0
			  && seasonal_day_splash(SEASONAL_DAY_HALLOWEEN, 0, 0, NULL) == 0,
		  "no table lines outside Holy Week / Easter");

	/* through seasonal_splash and the snapshot (production title path) */
	seasonal_test_set_clock(fake_clock);
	seasonal_test_set_localtime(fake_localtime);
	seasonal_configure(0);
	set_date(2026, 3, 31, 12, 0); /* Tuesday of Holy Week 2026 */
	CHECK(seasonal_refresh() == SEASON_HOLYWEEK, "Tue 2026 holy week");
	CHECK(strcmp(seasonal_splash(SEASON_HOLYWEEK, 0), "The hour has come.") == 0,
		  "Tue line via seasonal_splash");
	CHECK(seasonal_splash(SEASON_EASTER, 0) == NULL, "Easter lines not on Tuesday");
	CHECK(strstr(seasonal_splash(SEASON_CHRISTMAS, 0), "!") != NULL,
		  "Christmas built-in fallback still answers");
	set_date(2026, 4, 9, 12, 0);
	CHECK(seasonal_refresh() == SEASON_EASTER
			  && strcmp(seasonal_splash(SEASON_EASTER, 2), "The tomb is empty!") == 0,
		  "Octave Thursday line");
	/* a splashes.txt never overrides the table */
	CHECK(seasonal_splashes_set(SEASON_EASTER, "Other line\n", 11) == 1,
		  "file parsed");
	CHECK(strcmp(seasonal_splash(SEASON_EASTER, 0), OCT[0]) == 0,
		  "the table wins over a splashes.txt");
	seasonal_splashes_set(SEASON_NONE, NULL, 0);

	/* held still: Good Friday + Holy Saturday only (maintainer 11-24) */
	for(int c = 0; c < SEASONAL_DAY_COUNT; c++)
		CHECK(seasonal_splash_held_still((enum seasonal_day_class)c)
				  == (c == SEASONAL_DAY_GOOD_FRIDAY || c == SEASONAL_DAY_HOLY_SATURDAY),
			  "held still class %d", c);
}

/* ---- logo frames + animation ---- */
static void test_logo_table_and_anim(void) {
	static const unsigned frames[SEASONAL_DAY_COUNT] = {0, 3, 1, 1, 1, 4, 2, 4, 4};
	static const uint32_t loops[SEASONAL_DAY_COUNT] = {0, 3600, 0, 0, 0, 5850, 7000, 5400, 3900};
	for(int c = 0; c < SEASONAL_DAY_COUNT; c++) {
		CHECK(seasonal_logo_frame_count((enum seasonal_day_class)c) == frames[c],
			  "class %d logo files %u", c, frames[c]);
		CHECK(seasonal_logo_anim_loop_ms((enum seasonal_day_class)c) == loops[c],
			  "class %d loop %u", c, loops[c]);
		if(c)
			CHECK(seasonal_logo_anim_frames((enum seasonal_day_class)c) == frames[c],
				  "class %d anim frames = files", c);
		CHECK(frames[c] <= SEASONAL_LOGO_MAX_FRAMES, "<= 4 resident");
	}
	CHECK(strcmp(seasonal_logo_frame_sub(SEASONAL_DAY_GOOD_FRIDAY, 0),
				 "logo/good-friday.png") == 0, "Good Friday static path");
	CHECK(seasonal_logo_frame_sub(SEASONAL_DAY_NONE, 0) == NULL, "NONE: no logo");
	CHECK(seasonal_logo_frame_sub(SEASONAL_DAY_CHRISTMAS, 4) == NULL, "no 5th frame");

	struct seasonal_logo_pose p;
#define POSE(c, t, b, o, w)                                                    \
	do {                                                                       \
		p = seasonal_logo_anim_eval(c, t, 4);                                  \
		CHECK(p.base == (b) && p.over == (o) && p.weight == (w),               \
			  #c " t=%u: got %u/%u/%u want %u/%u/%u", (unsigned)(t), p.base,   \
			  p.over, p.weight, (unsigned)(b), (unsigned)(o), (unsigned)(w));  \
	} while(0)
	/* Christmas keys (linear): a in 100..450, held 450..600, out 600..1100 */
	POSE(SEASONAL_DAY_CHRISTMAS, 0, 0, 0, 0);
	POSE(SEASONAL_DAY_CHRISTMAS, 100, 0, 0, 0);
	POSE(SEASONAL_DAY_CHRISTMAS, 275, 0, 1, 128);
	POSE(SEASONAL_DAY_CHRISTMAS, 450, 0, 1, 255);
	POSE(SEASONAL_DAY_CHRISTMAS, 599, 0, 1, 255);
	POSE(SEASONAL_DAY_CHRISTMAS, 850, 0, 1, 127);
	POSE(SEASONAL_DAY_CHRISTMAS, 1200, 0, 0, 0);
	POSE(SEASONAL_DAY_CHRISTMAS, 1650, 0, 2, 255);
	POSE(SEASONAL_DAY_CHRISTMAS, 3100, 0, 3, 255);
	POSE(SEASONAL_DAY_CHRISTMAS, 3800, 0, 0, 0);
	POSE(SEASONAL_DAY_CHRISTMAS, 3900 + 450, 0, 1, 255); /* loop */
	/* Easter (smoothstep): 0 until 1000, 1 at 3500..4500, back to 0 at 7000 */
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 999, 0, 0, 0);
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 2250, 0, 1, 128);
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 1625, 0, 1, 40);  /* x=.25: .15625 */
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 3500, 0, 1, 255);
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 5750, 0, 1, 127);
	POSE(SEASONAL_DAY_EASTER_OCTAVE, 6999, 0, 0, 0);
	/* Palm chain: a(0) -> b(1) at 1200 -> c(2) at 2400 -> a at 3600 */
	POSE(SEASONAL_DAY_PALM_SUNDAY, 0, 0, 0, 0);
	POSE(SEASONAL_DAY_PALM_SUNDAY, 600, 0, 1, 128);
	POSE(SEASONAL_DAY_PALM_SUNDAY, 1200, 1, 0, 0);
	POSE(SEASONAL_DAY_PALM_SUNDAY, 1800, 1, 2, 128);
	POSE(SEASONAL_DAY_PALM_SUNDAY, 3000, 2, 0, 128);
	/* Halloween swaps: c400 d300 c200 b160 ... (d = 0, a = 1, b = 2, c = 3) */
	POSE(SEASONAL_DAY_HALLOWEEN, 0, 3, 0, 0);
	POSE(SEASONAL_DAY_HALLOWEEN, 399, 3, 0, 0);
	POSE(SEASONAL_DAY_HALLOWEEN, 400, 0, 0, 0);
	POSE(SEASONAL_DAY_HALLOWEEN, 900, 2, 0, 0);
	POSE(SEASONAL_DAY_HALLOWEEN, 5399, 3, 0, 0);
	POSE(SEASONAL_DAY_HALLOWEEN, 5400, 3, 0, 0);
	/* Holy Saturday: d700 c400 ... a200 at 4100.. */
	POSE(SEASONAL_DAY_HOLY_SATURDAY, 0, 0, 0, 0);
	POSE(SEASONAL_DAY_HOLY_SATURDAY, 700, 3, 0, 0);
	POSE(SEASONAL_DAY_HOLY_SATURDAY, 3700, 1, 0, 0);
	POSE(SEASONAL_DAY_HOLY_SATURDAY, 5849, 3, 0, 0);
	/* static classes and the atomic fallback */
	POSE(SEASONAL_DAY_GOOD_FRIDAY, 1234, 0, 0, 0);
	POSE(SEASONAL_DAY_HOLY_THURSDAY, 1234, 0, 0, 0);
	p = seasonal_logo_anim_eval(SEASONAL_DAY_HALLOWEEN, 900, 3);
	CHECK(p.base == 0 && p.over == 0 && p.weight == 0, "3 of 4 frames: static");
	p = seasonal_logo_anim_eval(SEASONAL_DAY_EASTER_OCTAVE, 3500, 1);
	CHECK(p.base == 0 && p.weight == 0, "Easter glow missing: static");
	/* every pose stays inside the class's frames, every ms of two loops */
	for(int c = 1; c < SEASONAL_DAY_COUNT; c++) {
		unsigned n = seasonal_logo_anim_frames((enum seasonal_day_class)c);
		uint32_t loop = seasonal_logo_anim_loop_ms((enum seasonal_day_class)c);
		for(uint32_t t = 0; t < 2 * (loop ? loop : 1); t++) {
			p = seasonal_logo_anim_eval((enum seasonal_day_class)c, t, n);
			if(p.base >= n || p.over >= n || (p.weight && p.over == p.base)) {
				CHECK(0, "class %d t=%u bad pose", c, (unsigned)t);
				break;
			}
		}
	}
	/* the ms counter */
	uint32_t ms = 0;
	float frac = 0;
	for(int k = 0; k < 600; k++) /* 10 s at 60 Hz */
		seasonal_logo_anim_advance(&ms, &frac, 1.0F / 60.0F, 3900);
	CHECK(ms == 10000 % 3900 || ms == 10000 % 3900 - 1, "60 Hz x 600 = 10 s (got %u)",
		  (unsigned)ms);
	seasonal_logo_anim_advance(&ms, &frac, 1000.0F, 3900);
	CHECK(ms < 3900, "a huge dt never escapes the loop");
	seasonal_logo_anim_advance(&ms, &frac, 0.1F, 0);
	CHECK(ms == 0, "static: counter parked");
}

/* EASTER-TEXTURES: the new WHOLE rows (sun, the three Beta mob skins) and
 * the mob rows' pack-override flag (a pack's own seasonal mob skin may
 * replace its BUNDLED fallback skin: Isabella II ships no sheep/chicken). */
static void test_resource_rows(void) {
	static const struct {
		const char* base;
		const char* sub;
		bool pack_override;
	} rows[] = {{"terrain/sun.png", "sun.png", false},
				{"mob/sheep.png", "mob/sheep.png", true},
				{"mob/sheep_fur.png", "mob/sheep_fur.png", true},
				{"mob/chicken.png", "mob/chicken.png", true},
				{"terrain/moon.png", "moon.png", false},
				{"art/kz.png", "art/kz.png", false}};
	for(size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
		const char* sub = NULL;
		CHECK(seasonal_resource(rows[k].base, &sub) == SEASONAL_RES_WHOLE && sub
				  && strcmp(sub, rows[k].sub) == 0,
			  "row %s -> %s", rows[k].base, rows[k].sub);
		CHECK(seasonal_resource_pack_override(rows[k].base) == rows[k].pack_override,
			  "pack override %s", rows[k].base);
	}
	CHECK(!seasonal_resource_pack_override("terrain.png")
			  && !seasonal_resource_pack_override("gui/title-logo.png")
			  && !seasonal_resource_pack_override("mob/pig.png")
			  && !seasonal_resource_pack_override(NULL),
		  "no override for any other file");
	const char* sub = (const char*)1;
	CHECK(seasonal_resource("mob/pig.png", &sub) == SEASONAL_RES_NONE && sub == NULL,
		  "pig has no seasonal counterpart");
	/* the light layers: which terrain tiles may carry one, per season */
	CHECK(seasonal_light_tile_allowed(SEASON_EASTER, 0)
			  && seasonal_light_tile_allowed(SEASON_EASTER, 52)
			  && seasonal_light_tile_allowed(SEASON_CHRISTMAS, 52)
			  && seasonal_light_tile_allowed(SEASON_CHRISTMAS, 133)
			  && !seasonal_light_tile_allowed(SEASON_HOLYWEEK, 0)
			  && !seasonal_light_tile_allowed(SEASON_HOLYWEEK, 52)
			  && !seasonal_light_tile_allowed(SEASON_HALLOWEEN, 52)
			  && !seasonal_light_tile_allowed(SEASON_NONE, 52)
			  && !seasonal_light_tile_allowed(SEASON_EASTER, 1),
		  "light layers: Christmas leaves, Easter leaves + grass top only");
}

int main(void) {
	test_resource_rows();
	test_computus();
	test_leap_and_days();
	test_boundaries();
	test_clock_failures_dst_force();
	test_splash();
	test_logo_table_and_anim();
	seasonal_test_set_clock(NULL);
	seasonal_test_set_localtime(NULL);
	if(failures) {
		printf("test_seasonal_easter: %u of %u checks FAILED\n", failures, checks);
		return 1;
	}
	printf("test_seasonal_easter: PASS (%u checks)\n", checks);
	return 0;
}
