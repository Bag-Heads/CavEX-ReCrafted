/* Copyright (c) 2026 CaveWii_v2 contributors
 * SEASONAL-CODE: the season from the console date (source/game/seasonal.h).
 * Windows (maintainer 11-23): Halloween Oct 24 .. Nov 1, Christmas all of
 * December. Edges, the unset/broken clock (-1, localtime NULL -> NONE), the
 * debug force date (MMDD), and the player's Off switch. */
#include "game/seasonal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned failures;
#define CHECK(c, label)                                                        \
	do {                                                                       \
		if(!(c)) {                                                             \
			printf("FAIL: %s (%s:%d)\n", label, __FILE__, __LINE__);           \
			failures++;                                                        \
		}                                                                      \
	} while(0)

static time_t s_now;
static time_t fake_clock(void) {
	return s_now;
}

static int null_localtime_calls;
static struct tm* null_localtime(const time_t* t) {
	(void)t;
	null_localtime_calls++;
	return NULL;
}

/* A local-time noon on the given date (noon keeps any DST edge away). */
static time_t local_noon(int year, int month, int day) {
	struct tm tm;
	memset(&tm, 0, sizeof tm);
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = 12;
	tm.tm_isdst = -1;
	return mktime(&tm);
}

int main(void) {
	/* ---- pure date table ---- */
	CHECK(seasonal_for_date(10, 23) == SEASON_NONE, "10-23 none");
	CHECK(seasonal_for_date(10, 24) == SEASON_HALLOWEEN, "10-24 halloween");
	CHECK(seasonal_for_date(10, 31) == SEASON_HALLOWEEN, "10-31 halloween");
	CHECK(seasonal_for_date(11, 1) == SEASON_HALLOWEEN, "11-01 halloween");
	CHECK(seasonal_for_date(11, 2) == SEASON_NONE, "11-02 none");
	CHECK(seasonal_for_date(11, 30) == SEASON_NONE, "11-30 none");
	CHECK(seasonal_for_date(12, 1) == SEASON_CHRISTMAS, "12-01 christmas");
	CHECK(seasonal_for_date(12, 24) == SEASON_CHRISTMAS, "12-24 christmas");
	CHECK(seasonal_for_date(12, 31) == SEASON_CHRISTMAS, "12-31 christmas");
	CHECK(seasonal_for_date(1, 1) == SEASON_NONE, "01-01 none");
	CHECK(seasonal_for_date(6, 15) == SEASON_NONE, "06-15 none");
	CHECK(seasonal_for_date(0, 5) == SEASON_NONE, "month 0 none");
	CHECK(seasonal_for_date(13, 5) == SEASON_NONE, "month 13 none");
	CHECK(seasonal_for_date(12, 0) == SEASON_NONE, "day 0 none");
	CHECK(seasonal_for_date(12, 32) == SEASON_NONE, "day 32 none");
	/* Every day of a leap year: exactly 9 Halloween days, 31 Christmas. */
	{
		static const int dim[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
		int hal = 0, xmas = 0;
		for(int m = 1; m <= 12; m++)
			for(int d = 1; d <= dim[m - 1]; d++) {
				enum seasonal_season s = seasonal_for_date(m, d);
				hal += s == SEASON_HALLOWEEN;
				xmas += s == SEASON_CHRISTMAS;
			}
		CHECK(hal == 9, "9 halloween days");
		CHECK(xmas == 31, "31 christmas days");
	}

	/* ---- the wall clock ---- */
	CHECK(seasonal_for_time((time_t)-1) == SEASON_NONE, "time -1 -> none");
	CHECK(seasonal_for_time(local_noon(2026, 10, 31)) == SEASON_HALLOWEEN,
		  "clock 2026-10-31 halloween");
	CHECK(seasonal_for_time(local_noon(2026, 12, 25)) == SEASON_CHRISTMAS,
		  "clock 2026-12-25 christmas");
	CHECK(seasonal_for_time(local_noon(2027, 3, 3)) == SEASON_NONE,
		  "clock 2027-03-03 none");
	CHECK(seasonal_for_time(local_noon(2000, 11, 1)) == SEASON_HALLOWEEN,
		  "clock 2000-11-01 (Wii epoch year) halloween");

	/* ---- force date parsing ---- */
	int m = 7, d = 7;
	CHECK(seasonal_parse_mmdd(1031, &m, &d) && m == 10 && d == 31, "1031");
	CHECK(seasonal_parse_mmdd(101, &m, &d) && m == 1 && d == 1, "0101");
	CHECK(seasonal_parse_mmdd(229, &m, &d) && m == 2 && d == 29, "0229");
	m = d = 7;
	CHECK(!seasonal_parse_mmdd(0, &m, &d) && m == 7 && d == 7, "0 = not forced");
	CHECK(!seasonal_parse_mmdd(-1031, &m, &d), "negative refused");
	CHECK(!seasonal_parse_mmdd(1300, &m, &d), "month 13 refused");
	CHECK(!seasonal_parse_mmdd(1100, &m, &d), "day 0 refused");
	CHECK(!seasonal_parse_mmdd(431, &m, &d), "04-31 refused");
	CHECK(!seasonal_parse_mmdd(230, &m, &d), "02-30 refused");
	CHECK(!seasonal_parse_mmdd(10310, &m, &d), "5 digits refused");

	/* ---- refresh: Off, forced, clock ---- */
	CHECK(seasonal_current() == SEASON_NONE, "NONE before the first refresh");
	seasonal_test_set_clock(fake_clock);
	s_now = local_noon(2026, 12, 10);
	seasonal_configure(0);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "December clock");
	CHECK(seasonal_current() == SEASON_CHRISTMAS, "cached");
	s_now = local_noon(2026, 12, 11);
	seasonal_configure(615);
	CHECK(seasonal_current() == SEASON_CHRISTMAS,
		  "configure alone does not re-read (refresh points only)");
	/* SEASONAL-ALWAYS-ON: no Off switch; an out-of-season force date is the
	 * normal look even with a December clock. */
	CHECK(seasonal_refresh() == SEASON_NONE, "force 0615 -> none even in December");
	seasonal_configure(1031);
	CHECK(seasonal_refresh() == SEASON_HALLOWEEN, "force 1031 beats the clock");
	seasonal_configure(1215);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "force 1215");
	seasonal_configure(615);
	CHECK(seasonal_refresh() == SEASON_NONE, "force 0615 = none");
	seasonal_configure(9999);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS,
		  "bad force date falls back to the clock");
	s_now = (time_t)-1;
	CHECK(seasonal_refresh() == SEASON_NONE, "unset clock -> none");
	/* localtime() failing (a value it cannot represent) -> none, through the
	 * production refresh path, with a December clock that would otherwise
	 * give Christmas. */
	s_now = local_noon(2026, 12, 20);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "december clock before the NULL seam");
	seasonal_test_set_localtime(null_localtime);
	CHECK(seasonal_refresh() == SEASON_NONE, "localtime NULL -> none");
	CHECK(seasonal_for_time(local_noon(2026, 10, 31)) == SEASON_NONE,
		  "localtime NULL -> none (pure)");
	CHECK(null_localtime_calls == 2, "the NULL seam was really consulted");
	seasonal_test_set_localtime(NULL);
	CHECK(seasonal_refresh() == SEASON_CHRISTMAS, "seam restored");
	seasonal_test_set_clock(NULL);
	seasonal_configure(0);
	(void)seasonal_refresh(); /* the real clock: any season, never a crash */

	/* ---- splash lines ---- */
	CHECK(seasonal_splash(SEASON_NONE, 0) == NULL, "no splash outside a season");
	for(uint32_t r = 0; r < 6; r++) {
		const char* h = seasonal_splash(SEASON_HALLOWEEN, r);
		const char* c = seasonal_splash(SEASON_CHRISTMAS, r);
		CHECK(h && h[0] && strlen(h) < 40, "halloween splash short");
		CHECK(c && c[0] && strlen(c) < 40, "christmas splash short");
		CHECK(seasonal_splash(SEASON_HALLOWEEN, r + 3) == h, "3 lines cycle");
	}
	CHECK(seasonal_splash(SEASON_HALLOWEEN, 0) != seasonal_splash(SEASON_HALLOWEEN, 1)
			  && seasonal_splash(SEASON_HALLOWEEN, 1) != seasonal_splash(SEASON_HALLOWEEN, 2),
		  "3 distinct halloween lines");
	/* Our own words: never Mojang's seasonal splash texts. */
	for(uint32_t r = 0; r < 3; r++) {
		CHECK(!strstr(seasonal_splash(SEASON_HALLOWEEN, r), "OOoooOOOoooo"),
			  "not Mojang's Halloween splash");
		CHECK(strcmp(seasonal_splash(SEASON_CHRISTMAS, r), "Merry X-mas!") != 0,
			  "not Beta's Dec 24 splash (that one stays Beta's own)");
	}

	if(failures) {
		printf("test_seasonal_date: %u FAILED\n", failures);
		return 1;
	}
	printf("test_seasonal_date: PASS\n");
	return 0;
}
