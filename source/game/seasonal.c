/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* SEASONAL looks. Contract: seasonal.h. Cosmetic only. */

#include "seasonal.h"

#include <stdio.h>
#include <string.h>

#include "../block/blocks_data.h"
#include "../entity/monsters_object.h"

static int s_force_mmdd = 0;
static enum seasonal_season s_current = SEASON_NONE;
static struct seasonal_snapshot s_snap; /* all zero = invalid, NONE */
static time_t (*s_clock)(void) = NULL;
static struct tm* (*s_localtime)(const time_t*) = NULL;

enum seasonal_season seasonal_for_date(int month, int day) {
	if(month < 1 || month > 12 || day < 1 || day > 31)
		return SEASON_NONE;
	/* Halloween: Oct 24 .. Nov 1 inclusive (maintainer 11-23; later Java
	 * uses Oct 31 only -- the wider window is the maintainer's choice). */
	if((month == 10 && day >= 24) || (month == 11 && day == 1))
		return SEASON_HALLOWEEN;
	/* Christmas: all of December (later Java: Dec 24-26). */
	if(month == 12)
		return SEASON_CHRISTMAS;
	return SEASON_NONE;
}

/* ---- SEASONAL-EASTER-LOGOS: computus and civil days ---- */

bool seasonal_easter_date(int year, int* month, int* day) {
	if(year < SEASONAL_EASTER_YEAR_MIN || year > SEASONAL_EASTER_YEAR_MAX)
		return false;
	/* Meeus, Astronomical Algorithms ch. 8 (Jones 1876, Butcher 1876): the
	 * anonymous Gregorian algorithm, exact for every Gregorian year. */
	int a = year % 19, b = year / 100, c = year % 100;
	int d = b / 4, e = b % 4, f = (b + 8) / 25, g = (b - f + 1) / 3;
	int h = (19 * a + b - d - g + 15) % 30;
	int i = c / 4, k = c % 4;
	int l = (32 + 2 * e + 2 * i - h - k) % 7;
	int m = (a + 11 * h + 22 * l) / 451;
	int n = h + l - 7 * m + 114;
	if(month)
		*month = n / 31;
	if(day)
		*day = n % 31 + 1;
	return true;
}

bool seasonal_civil_valid(int year, int month, int day) {
	static const unsigned char dim[13]
		= {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if(month < 1 || month > 12 || day < 1)
		return false;
	bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	return day <= dim[month] + (month == 2 && leap ? 1 : 0);
}

int32_t seasonal_civil_days(int year, int month, int day) {
	/* days_from_civil (H. Hinnant), integer only, proleptic Gregorian. */
	int y = year - (month <= 2);
	int era = (y >= 0 ? y : y - 399) / 400;
	int yoe = y - era * 400;
	int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return (int32_t)era * 146097 + (int32_t)doe - 719468;
}

bool seasonal_easter_offset(int year, int month, int day, int* offset) {
	int em = 0, ed = 0;
	if(!seasonal_civil_valid(year, month, day)
	   || !seasonal_easter_date(year, &em, &ed))
		return false;
	if(offset)
		*offset = (int)(seasonal_civil_days(year, month, day)
						- seasonal_civil_days(year, em, ed));
	return true;
}

static enum seasonal_day_class class_for_offset(int off) {
	if(off == -7)
		return SEASONAL_DAY_PALM_SUNDAY;
	if(off >= -6 && off <= -4)
		return SEASONAL_DAY_HOLY_MON_WED;
	if(off == -3)
		return SEASONAL_DAY_HOLY_THURSDAY;
	if(off == -2)
		return SEASONAL_DAY_GOOD_FRIDAY;
	if(off == -1)
		return SEASONAL_DAY_HOLY_SATURDAY;
	if(off >= 0 && off <= 7)
		return SEASONAL_DAY_EASTER_OCTAVE;
	return SEASONAL_DAY_NONE;
}

static enum seasonal_day_class class_for_md(int month, int day) {
	switch(seasonal_for_date(month, day)) {
		case SEASON_HALLOWEEN: return SEASONAL_DAY_HALLOWEEN;
		case SEASON_CHRISTMAS: return SEASONAL_DAY_CHRISTMAS;
		default: return SEASONAL_DAY_NONE;
	}
}

enum seasonal_day_class seasonal_day_class_for_ymd(int year, int month,
													 int day) {
	int off = 0;
	if(seasonal_easter_offset(year, month, day, &off)) {
		enum seasonal_day_class c = class_for_offset(off);
		if(c != SEASONAL_DAY_NONE)
			return c;
	}
	/* The date-only seasons need no year. They never overlap the
	 * Easter-family days, which always lie in Mar 15 .. May 2. */
	return class_for_md(month, day);
}

enum seasonal_season seasonal_season_of_class(enum seasonal_day_class c) {
	switch(c) {
		case SEASONAL_DAY_PALM_SUNDAY:
		case SEASONAL_DAY_HOLY_MON_WED:
		case SEASONAL_DAY_HOLY_THURSDAY:
		case SEASONAL_DAY_GOOD_FRIDAY:
		case SEASONAL_DAY_HOLY_SATURDAY: return SEASON_HOLYWEEK;
		case SEASONAL_DAY_EASTER_OCTAVE: return SEASON_EASTER;
		case SEASONAL_DAY_HALLOWEEN: return SEASON_HALLOWEEN;
		case SEASONAL_DAY_CHRISTMAS: return SEASON_CHRISTMAS;
		default: return SEASON_NONE;
	}
}

/* The console's calendar date from its local-time fields, or false: unset
 * clock, localtime failure, fields out of range, or a year outside the
 * computus range. Only the calendar fields are used (never seconds), so a
 * DST flag or an hour shift cannot move the day. */
static bool clock_date(time_t now, int* y, int* m, int* d) {
	if(now == (time_t)-1)
		return false;
	struct tm* lt = s_localtime ? s_localtime(&now) : localtime(&now);
	if(!lt)
		return false;
	int year = lt->tm_year + 1900, month = lt->tm_mon + 1, day = lt->tm_mday;
	if(year < SEASONAL_EASTER_YEAR_MIN || year > SEASONAL_EASTER_YEAR_MAX
	   || !seasonal_civil_valid(year, month, day))
		return false;
	*y = year;
	*m = month;
	*d = day;
	return true;
}

enum seasonal_season seasonal_for_time(time_t now) {
	int y = 0, m = 0, d = 0;
	if(!clock_date(now, &y, &m, &d))
		return SEASON_NONE;
	return seasonal_season_of_class(seasonal_day_class_for_ymd(y, m, d));
}

bool seasonal_parse_mmdd(int mmdd, int* month, int* day) {
	if(mmdd <= 0)
		return false;
	int m = mmdd / 100, d = mmdd % 100;
	static const unsigned char days_in[13]
		= {0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if(m < 1 || m > 12 || d < 1 || d > days_in[m])
		return false;
	if(month)
		*month = m;
	if(day)
		*day = d;
	return true;
}

void seasonal_configure(int force_mmdd) {
	s_force_mmdd = force_mmdd;
}

enum seasonal_season seasonal_refresh(void) {
	struct seasonal_snapshot snap;
	memset(&snap, 0, sizeof snap);
	int cy = 0, cm = 0, cd = 0, fm = 0, fd = 0;
	bool clock_ok
		= clock_date(s_clock ? s_clock() : time(NULL), &cy, &cm, &cd);
	if(seasonal_parse_mmdd(s_force_mmdd, &fm, &fd)) {
		/* Forced MMDD: the snapshot year is the clock's. With no valid
		 * clock year only the date-only seasons can apply. A forced
		 * Feb 29 in a common year is no real date: no season. */
		if(clock_ok && seasonal_civil_valid(cy, fm, fd)) {
			snap.valid = true;
			snap.year = cy;
			snap.month = fm;
			snap.day = fd;
			snap.day_class = seasonal_day_class_for_ymd(cy, fm, fd);
		} else if(!clock_ok) {
			snap.valid = true;
			snap.month = fm;
			snap.day = fd;
			snap.day_class = class_for_md(fm, fd);
		}
	} else if(clock_ok) {
		snap.valid = true;
		snap.year = cy;
		snap.month = cm;
		snap.day = cd;
		snap.day_class = seasonal_day_class_for_ymd(cy, cm, cd);
	}
	if(snap.valid && snap.year)
		(void)seasonal_easter_offset(snap.year, snap.month, snap.day,
									 &snap.easter_offset);
	snap.season = seasonal_season_of_class(snap.day_class);
	s_snap = snap;
	s_current = snap.season;
	return s_current;
}

enum seasonal_season seasonal_current(void) {
	return s_current;
}

const struct seasonal_snapshot* seasonal_snapshot(void) {
	return &s_snap;
}

enum seasonal_day_class seasonal_current_day_class(void) {
	return s_snap.day_class;
}

void seasonal_test_set_clock(time_t (*clock_fn)(void)) {
	s_clock = clock_fn;
}

void seasonal_test_set_localtime(struct tm* (*localtime_fn)(const time_t*)) {
	s_localtime = localtime_fn;
}

/* ---- Halloween heads ---- */

bool seasonal_mob_eligible(int monster_id) {
	return monster_id == MONSTER_ZOMBIE || monster_id == MONSTER_SKELETON
		|| monster_id == MONSTER_PIG_ZOMBIE;
}

/* murmur3 fmix32: a full-avalanche mixer, so consecutive entity ids give
 * independent-looking heads. */
static uint32_t seasonal_mix(uint32_t h) {
	h ^= h >> 16;
	h *= 0x85EBCA6Bu;
	h ^= h >> 13;
	h *= 0xC2B2AE35u;
	h ^= h >> 16;
	return h;
}

enum seasonal_head seasonal_mob_head(uint32_t entity_id, int monster_id,
									 enum seasonal_season season) {
	if(season != SEASON_HALLOWEEN || !seasonal_mob_eligible(monster_id))
		return SEASONAL_HEAD_NONE;
	uint32_t h = seasonal_mix(entity_id ^ (0x9E3779B9u * (uint32_t)season));
	/* Later Java: 25% get a head; of those 1 in 10 is a jack-o'-lantern
	 * (22.5% carved pumpkin, 2.5% jack-o'-lantern). */
	if(h % 1000u >= 250u)
		return SEASONAL_HEAD_NONE;
	return (h / 1000u) % 10u == 0u ? SEASONAL_HEAD_JACK_O_LANTERN
								   : SEASONAL_HEAD_PUMPKIN;
}

int seasonal_head_block(enum seasonal_head head) {
	switch(head) {
		case SEASONAL_HEAD_PUMPKIN: return BLOCK_PUMPKIN;
		case SEASONAL_HEAD_JACK_O_LANTERN: return BLOCK_PUMPKIN_LIT;
		default: return 0;
	}
}

/* ---- Christmas chest tiles ---- */

const uint8_t seasonal_chest_tile_index[SEASONAL_CHEST_TILES]
	= {25, 26, 27, 41, 42, 57, 58};

void seasonal_chest_tile_file(size_t k, char* out, size_t out_size) {
	if(!out || out_size == 0)
		return;
	if(k >= SEASONAL_CHEST_TILES) {
		out[0] = 0;
		return;
	}
	snprintf(out, out_size, "seasonal/christmas_%u.png",
			 (unsigned)seasonal_chest_tile_index[k]);
}

bool seasonal_chest_tiles_apply(uint8_t* image, size_t width, size_t height,
								const uint8_t* const tiles[SEASONAL_CHEST_TILES],
								const size_t tile_w[SEASONAL_CHEST_TILES],
								const size_t tile_h[SEASONAL_CHEST_TILES]) {
	if(!image || !tiles || !tile_w || !tile_h || width != height || width < 16
	   || width % 16 != 0)
		return false;
	size_t side = width / 16;
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++)
		if(!tiles[k] || tile_w[k] != side || tile_h[k] != side)
			return false;
	for(size_t k = 0; k < SEASONAL_CHEST_TILES; k++) {
		size_t tx = (seasonal_chest_tile_index[k] % 16) * side;
		size_t ty = (seasonal_chest_tile_index[k] / 16) * side;
		for(size_t y = 0; y < side; y++)
			memcpy(image + ((ty + y) * width + tx) * 4,
				   tiles[k] + y * side * 4, side * 4);
	}
	return true;
}

void seasonal_chest_tile_new_file(size_t k, char* out, size_t out_size) {
	if(!out || out_size == 0)
		return;
	if(k >= SEASONAL_CHEST_TILES) {
		out[0] = 0;
		return;
	}
	snprintf(out, out_size, "seasonal/christmas/terrain/%u.png",
			 (unsigned)seasonal_chest_tile_index[k]);
}

/* ---- SEASONAL-EASTER-LOGOS: title logo frames ----
 *
 * Frame 0 is the class's static logo (it replaces gui/title-logo.png through
 * the WHOLE path); frames 1.. are precomposited animation frames
 * (tools/seasonal/make_logo_frames.py), all 320x148 with the normal logo's
 * alpha. Paths are under <bundled root>/seasonal/<season dir>/. */
static const char* const s_logo_frames[SEASONAL_DAY_COUNT][SEASONAL_LOGO_MAX_FRAMES] = {
	[SEASONAL_DAY_PALM_SUNDAY] = {"logo/palm-sunday.png", "logo/palm-sunday-1.png",
								  "logo/palm-sunday-2.png", NULL},
	[SEASONAL_DAY_HOLY_MON_WED] = {"logo/mon-wed.png", NULL, NULL, NULL},
	[SEASONAL_DAY_HOLY_THURSDAY] = {"logo/holy-thursday.png", NULL, NULL, NULL},
	[SEASONAL_DAY_GOOD_FRIDAY] = {"logo/good-friday.png", NULL, NULL, NULL},
	[SEASONAL_DAY_HOLY_SATURDAY] = {"logo/holy-saturday.png", "logo/holy-saturday-1.png",
									"logo/holy-saturday-2.png", "logo/holy-saturday-3.png"},
	[SEASONAL_DAY_EASTER_OCTAVE] = {"title-logo.png", "logo/easter-sunday-1.png", NULL,
									NULL},
	[SEASONAL_DAY_HALLOWEEN] = {"title-logo.png", "logo/halloween-1.png",
								"logo/halloween-2.png", "logo/halloween-3.png"},
	[SEASONAL_DAY_CHRISTMAS] = {"title-logo.png", "logo/christmas-1.png",
								"logo/christmas-2.png", "logo/christmas-3.png"},
};

const char* seasonal_logo_frame_sub(enum seasonal_day_class c, unsigned k) {
	if((unsigned)c >= SEASONAL_DAY_COUNT || k >= SEASONAL_LOGO_MAX_FRAMES)
		return NULL;
	return s_logo_frames[c][k];
}

unsigned seasonal_logo_frame_count(enum seasonal_day_class c) {
	unsigned n = 0;
	while(n < SEASONAL_LOGO_MAX_FRAMES && seasonal_logo_frame_sub(c, n))
		n++;
	return n;
}

/* ---- SEASONAL-EASTER-LOGOS: the Holy Week / Easter splash table ----
 *
 * EDIT HERE. One row per line: the day class, the Easter offset it is
 * limited to (0 = every day of the class; Mon/Tue/Wed = -6/-5/-4), and the
 * text (printable ASCII, at most SEASONAL_SPLASH_MAX_LEN bytes; the title
 * fits 24 characters at full size). The title rolls one of the rows that
 * apply to the day on its private LCG.
 *
 * FINAL (maintainer 2026-11-24): the v2 per-day lines of
 * merge/seasonal-art/README.md "Holy Week v2"; the Octave uses the eight
 * Easter README lines. */
static const struct {
	enum seasonal_day_class c;
	signed char offset;
	const char* text;
} s_day_splash[] = {
	{SEASONAL_DAY_PALM_SUNDAY, 0, "Hosanna! Wave palms!"},
	{SEASONAL_DAY_PALM_SUNDAY, 0, "Palms on the road!"},
	{SEASONAL_DAY_PALM_SUNDAY, 0, "Hosanna, block by block!"},
	{SEASONAL_DAY_HOLY_MON_WED, -6, "Mary anoints his feet."},
	{SEASONAL_DAY_HOLY_MON_WED, -5, "The hour has come."},
	{SEASONAL_DAY_HOLY_MON_WED, -4, "Thirty silver coins."},
	{SEASONAL_DAY_HOLY_MON_WED, 0, "Lent's last days."},
	{SEASONAL_DAY_HOLY_THURSDAY, 0, "Bread broken, shared."},
	{SEASONAL_DAY_HOLY_THURSDAY, 0, "Wash one another's feet"},
	{SEASONAL_DAY_HOLY_THURSDAY, 0, "Keep watch tonight."},
	{SEASONAL_DAY_HOLY_THURSDAY, 0, "Love one another."},
	{SEASONAL_DAY_HOLY_THURSDAY, 0, "A towel and a basin."},
	{SEASONAL_DAY_GOOD_FRIDAY, 0, "Good Friday."},
	{SEASONAL_DAY_HOLY_SATURDAY, 0, "Waiting for the dawn."},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Risen, block by block!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Alleluia, it's spring!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "The tomb is empty!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Light the Paschal candle"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Egg hunt on the SD card!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Paint your eggs!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Hop to the Overworld!"},
	{SEASONAL_DAY_EASTER_OCTAVE, 0, "Chicks, not creepers!"},
};

size_t seasonal_day_splash(enum seasonal_day_class c, int offset,
						   uint32_t roll, const char** out) {
	size_t n = 0;
	const size_t rows = sizeof s_day_splash / sizeof s_day_splash[0];
	for(size_t k = 0; k < rows; k++)
		if(s_day_splash[k].c == c
		   && (s_day_splash[k].offset == 0 || s_day_splash[k].offset == offset))
			n++;
	if(out) {
		*out = NULL;
		if(n) {
			size_t want = roll % (uint32_t)n;
			for(size_t k = 0; k < rows; k++)
				if(s_day_splash[k].c == c
				   && (s_day_splash[k].offset == 0
					   || s_day_splash[k].offset == offset)
				   && want-- == 0) {
					*out = s_day_splash[k].text;
					break;
				}
		}
	}
	return n;
}

/* Maintainer 2026-11-24: on Good Friday and Holy Saturday the splash is held
 * still (no pulse); every other day and season keeps Beta's pulse. */
bool seasonal_splash_held_still(enum seasonal_day_class c) {
	return c == SEASONAL_DAY_GOOD_FRIDAY || c == SEASONAL_DAY_HOLY_SATURDAY;
}

/* ---- SEASONAL-OVERLAY-GEN: the data-driven layout ---- */

const char* seasonal_dir_name(enum seasonal_season season) {
	switch(season) {
		case SEASON_HALLOWEEN: return "halloween";
		case SEASON_CHRISTMAS: return "christmas";
		case SEASON_HOLYWEEK: return "holyweek";
		case SEASON_EASTER: return "easter";
		default: return NULL;
	}
}

/* The resource table: every normal pack file that has a seasonal
 * counterpart. Adding a row here (plus the art) is the whole job for a new
 * resource of an existing class. */
static const struct {
	const char* base;
	enum seasonal_res_kind kind;
	const char* sub;
	/* EASTER-TEXTURES: the selected pack's own seasonal file may replace
	 * this file even when the NORMAL file came from the bundled fallback
	 * (Isabella II ships no sheep/chicken skin, but ships Easter ones). */
	bool pack_override;
} s_resources[] = {
	{"terrain.png", SEASONAL_RES_TILES, "terrain", false},
	{"gui/items.png", SEASONAL_RES_TILES, "items", false},
	{"art/kz.png", SEASONAL_RES_WHOLE, "art/kz.png", false},
	{"terrain/moon.png", SEASONAL_RES_WHOLE, "moon.png", false},
	{"gui/title-logo.png", SEASONAL_RES_WHOLE, "title-logo.png", false},
	/* EASTER-TEXTURES: the sunrise sun and the lamb / chick skins (Beta
	 * 64x32 UV layout; the WHOLE path requires the normal file's size). */
	{"terrain/sun.png", SEASONAL_RES_WHOLE, "sun.png", false},
	{"mob/sheep.png", SEASONAL_RES_WHOLE, "mob/sheep.png", true},
	{"mob/sheep_fur.png", SEASONAL_RES_WHOLE, "mob/sheep_fur.png", true},
	{"mob/chicken.png", SEASONAL_RES_WHOLE, "mob/chicken.png", true},
};

bool seasonal_resource_pack_override(const char* base_file) {
	if(!base_file)
		return false;
	for(size_t k = 0; k < sizeof(s_resources) / sizeof(s_resources[0]); k++)
		if(strcmp(base_file, s_resources[k].base) == 0)
			return s_resources[k].pack_override;
	return false;
}

bool seasonal_light_tile_allowed(enum seasonal_season season, unsigned tile) {
	/* Christmas: the leaf lights of part A. Easter: the blossom on the same
	 * leaf tiles plus the flower dots on the grass top (tile 0). */
	bool leaf = tile == 52 || tile == 53 || tile == 132 || tile == 133;
	if(season == SEASON_CHRISTMAS)
		return leaf;
	if(season == SEASON_EASTER)
		return leaf || tile == 0;
	return false;
}

enum seasonal_res_kind seasonal_resource(const char* base_file,
										 const char** sub) {
	if(sub)
		*sub = NULL;
	if(!base_file)
		return SEASONAL_RES_NONE;
	for(size_t k = 0; k < sizeof(s_resources) / sizeof(s_resources[0]); k++)
		if(strcmp(base_file, s_resources[k].base) == 0) {
			const char* path = s_resources[k].sub;
			/* SEASONAL-EASTER-LOGOS: the title logo is the snapshot day
			 * class's static logo (Holy Week has one per day; the other seasons use
			 * the table's "title-logo.png"). */
			if(strcmp(base_file, "gui/title-logo.png") == 0
			   && seasonal_logo_frame_sub(s_snap.day_class, 0))
				path = seasonal_logo_frame_sub(s_snap.day_class, 0);
			if(sub)
				*sub = path;
			return s_resources[k].kind;
		}
	return SEASONAL_RES_NONE;
}

bool seasonal_tile_name_parse(const char* name, unsigned* idx) {
	if(!name)
		return false;
	unsigned v = 0;
	size_t n = 0;
	while(name[n] >= '0' && name[n] <= '9') {
		if(n == 3)
			return false; /* 4+ digits: never < 256 without a leading zero */
		v = v * 10u + (unsigned)(name[n] - '0');
		n++;
	}
	const char* ext = name + n;
	if(n == 0 || (n > 1 && name[0] == '0') || v >= 256u || ext[0] != '.'
	   || (ext[1] | 0x20) != 'p' || (ext[2] | 0x20) != 'n'
	   || (ext[3] | 0x20) != 'g' || ext[4] != 0)
		return false;
	if(idx)
		*idx = v;
	return true;
}

size_t seasonal_encoded_cap(size_t width, size_t height) {
	if(width == 0 || height == 0 || width > 1024 || height > 1024)
		return 0;
	return width * height * 4 + height + 8192u;
}

bool seasonal_tile_apply(uint8_t* image, size_t width, size_t height,
						 unsigned idx, const uint8_t* tile, size_t tile_w,
						 size_t tile_h) {
	if(!image || !tile || width != height || width < 16 || width % 16 != 0
	   || idx >= 256u)
		return false;
	size_t side = width / 16;
	if(tile_w != side || tile_h != side)
		return false;
	size_t tx = (idx % 16u) * side, ty = (idx / 16u) * side;
	for(size_t y = 0; y < side; y++)
		memcpy(image + ((ty + y) * width + tx) * 4, tile + y * side * 4,
			   side * 4);
	return true;
}

uint32_t seasonal_cache_fold(enum seasonal_season season) {
	if(seasonal_dir_name(season) == NULL)
		return 0u;
	return 0x5EA50000u | (SEASONAL_FORMAT_VERSION << 8) | (uint32_t)season;
}

/* ---- title splash ---- */

/* The parsed splashes.txt of the current snapshot (texture.c, once per
 * tex_init): 24 x 41 bytes of .bss, nothing allocated. */
static char s_splash_lines[SEASONAL_SPLASH_MAX_LINES][SEASONAL_SPLASH_MAX_LEN + 1];
static size_t s_splash_count;
static enum seasonal_season s_splash_season = SEASON_NONE;

size_t seasonal_splashes_set(enum seasonal_season season, const char* text,
							 size_t len) {
	s_splash_count = 0;
	s_splash_season = SEASON_NONE;
	if(!text || seasonal_dir_name(season) == NULL
	   || len > SEASONAL_SPLASH_MAX_FILE)
		return 0;
	size_t pos = 0;
	while(pos < len && s_splash_count < SEASONAL_SPLASH_MAX_LINES) {
		size_t end = pos;
		while(end < len && text[end] != '\n')
			end++;
		size_t a = pos, b = end;
		while(a < b && (text[a] == ' ' || text[a] == '\t'))
			a++;
		while(b > a
			  && (text[b - 1] == ' ' || text[b - 1] == '\t'
				  || text[b - 1] == '\r'))
			b--;
		bool ok = b > a && b - a <= SEASONAL_SPLASH_MAX_LEN;
		for(size_t k = a; ok && k < b; k++)
			ok = (unsigned char)text[k] >= 0x20 && (unsigned char)text[k] <= 0x7E;
		if(ok) {
			memcpy(s_splash_lines[s_splash_count], text + a, b - a);
			s_splash_lines[s_splash_count][b - a] = 0;
			s_splash_count++;
		}
		pos = end + 1;
	}
	if(s_splash_count)
		s_splash_season = season;
	return s_splash_count;
}

size_t seasonal_splash_lines(void) {
	return s_splash_count;
}

/* Built-in fallback (lead r2, 11-23): three short neutral lines per season,
 * our own words, used when no root ships a usable splashes.txt. The art
 * round's lines ship as assets/seasonal/<season>/splashes.txt. */
static const char* const s_splash_halloween[3] = {
	"Spooky season!",
	"Mind the pumpkins!",
	"Something is lurking!",
};
static const char* const s_splash_christmas[3] = {
	"Happy holidays!",
	"Season's greetings!",
	"Warm wishes!",
};

const char* seasonal_splash(enum seasonal_season season, uint32_t roll) {
	/* SEASONAL-EASTER-LOGOS: Holy Week / Easter lines come from the per-day
	 * table only (never a splashes.txt), for the snapshot's day. */
	if(season == SEASON_HOLYWEEK || season == SEASON_EASTER) {
		const char* line = NULL;
		if(seasonal_season_of_class(s_snap.day_class) != season)
			return NULL;
		(void)seasonal_day_splash(s_snap.day_class, s_snap.easter_offset, roll,
								  &line);
		return line;
	}
	if(s_splash_count && season == s_splash_season)
		return s_splash_lines[roll % (uint32_t)s_splash_count];
	switch(season) {
		case SEASON_HALLOWEEN: return s_splash_halloween[roll % 3u];
		case SEASON_CHRISTMAS: return s_splash_christmas[roll % 3u];
		default: return NULL;
	}
}
