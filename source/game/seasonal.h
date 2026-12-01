/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* SEASONAL looks (0.1.2, maintainer-approved ADDITION, not Beta parity).
 * Contract: merge/SEASONAL-CONTRACT.md; player doc: docs/seasonal_looks.md.
 *
 * COSMETIC ONLY. Nothing in here may be called from simulation, world
 * generation, saving or the network: the season changes what the CLIENT
 * draws (a pumpkin head on some mobs, festive pack textures, a title splash)
 * and never the world's rules. tests/test_seasonal_no_rule_change.c pins
 * that (byte-identical saves and simulation with the season forced
 * NONE / HALLOWEEN / CHRISTMAS, and no seasonal_* reference in any
 * simulation/save/network source file).
 *
 * The season is read from the console clock (time + localtime: the Wii keeps
 * the System Menu's LOCAL time and has no time zone, so localtime gives the
 * console's calendar date) only when seasonal_refresh() is called -- once per
 * tex_init, i.e. at boot and at each pack load -- never per frame. */

#ifndef SEASONAL_H
#define SEASONAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

enum seasonal_season {
	SEASON_NONE = 0,
	SEASON_HALLOWEEN = 1, /* Oct 24 .. Nov 1 (maintainer 11-23) */
	SEASON_CHRISTMAS = 2, /* Dec 1 .. Dec 31 (maintainer 11-23) */
	/* SEASONAL-EASTER-LOGOS (maintainer 11-24, window A): computed from the
	 * Gregorian computus every year, never a date table. */
	SEASON_HOLYWEEK = 3, /* Palm Sunday .. Holy Saturday: palm door + bun */
	SEASON_EASTER = 4,	 /* Easter Sunday .. Octave Sunday: the full set */
};

/* Pure: the season for a calendar date (month 1..12, day 1..31).
 * Anything out of range is SEASON_NONE. */
enum seasonal_season seasonal_for_date(int month, int day);

/* Pure-ish: the season for a wall-clock value (full date, so the Easter
 * seasons apply too). (time_t)-1 or a localtime()
 * that fails is SEASON_NONE (an unset or broken clock never breaks anything,
 * it just shows the normal look). */
enum seasonal_season seasonal_for_time(time_t now);

/* Debug force date: MMDD, e.g. 1031 or 1215 (0 = not forced).
 * Returns false and leaves month and day untouched when mmdd is not a real
 * month/day pair (then the clock is used). */
bool seasonal_parse_mmdd(int mmdd, int* month, int* day);

/* Settings: force_mmdd = the debug-only "debug.seasonal_force_date"
 * (0 = use the clock). There is no player switch: the looks always follow the
 * date (SEASONAL-ALWAYS-ON, maintainer 2026-11-25); an out-of-season force
 * date such as 615 gives the normal look. Takes effect at the next
 * seasonal_refresh(). */
void seasonal_configure(int force_mmdd);

/* Re-read the clock (or the forced date) and cache the season.
 * Called once per tex_init (boot + pack load). Returns the cached season.
 * A forced MMDD takes the YEAR from the clock (the Easter classes need it);
 * with no valid clock year a forced date still gives Halloween / Christmas
 * but never Holy Week / Easter. */
enum seasonal_season seasonal_refresh(void);

/* The cached season (SEASON_NONE until the first refresh). Cheap: a load. */
enum seasonal_season seasonal_current(void);

/* Test seams: replace time(NULL) / localtime() (NULL restores each). */
void seasonal_test_set_clock(time_t (*clock_fn)(void));
void seasonal_test_set_localtime(struct tm* (*localtime_fn)(const time_t*));

/* ---- Halloween heads (render-only) ---- */

enum seasonal_head {
	SEASONAL_HEAD_NONE = 0,
	SEASONAL_HEAD_PUMPKIN = 1,      /* carved pumpkin, ~22.5% */
	SEASONAL_HEAD_JACK_O_LANTERN = 2, /* ~2.5% */
};

/* The three mob types that exist in Beta AND wear a head in later Java:
 * zombie, skeleton (a spider-jockey rider is an ordinary skeleton entity),
 * zombie pigman. The giant is not one of them. */
bool seasonal_mob_eligible(int monster_id);

/* Stateless: a hash of the CLIENT entity id and the season, nothing else --
 * never the world RNG, never stored, never sent. Same id + season = same
 * head for that entity's whole in-memory life. SEASON_HALLOWEEN only. */
enum seasonal_head seasonal_mob_head(uint32_t entity_id, int monster_id,
									 enum seasonal_season season);

/* The block id drawn for a head (BLOCK_PUMPKIN / BLOCK_PUMPKIN_LIT), 0 for
 * none. Drawn with the pack's own pumpkin tiles; the lit head emits NO light. */
int seasonal_head_block(enum seasonal_head head);

/* ---- Christmas chest tiles (texture-only) ---- */

/* Beta terrain.png tile indices swapped in December: single chest top/bottom
 * 25, side 26, front 27; large chest fronts 41/42, backs 57/58
 * (BlockChest.java). The chest item icon and the storage minecart draw these
 * same tiles, so they change together. */
#define SEASONAL_CHEST_TILES 7
extern const uint8_t seasonal_chest_tile_index[SEASONAL_CHEST_TILES];

/* Pack-relative file for slot k: "seasonal/christmas_<index>.png". */
void seasonal_chest_tile_file(size_t k, char* out, size_t out_size);

/* Pure pixel step: overwrite the 7 chest tiles of an RGBA8 terrain source
 * image (square, side a multiple of 16) with tiles[k] (RGBA8, tile_w x
 * tile_h each). All-or-nothing: if the image is unusable, any tile is NULL,
 * or any tile is not exactly side/16 square, NOTHING is written and false is
 * returned (normal look). */
bool seasonal_chest_tiles_apply(uint8_t* image, size_t width, size_t height,
								const uint8_t* const tiles[SEASONAL_CHEST_TILES],
								const size_t tile_w[SEASONAL_CHEST_TILES],
								const size_t tile_h[SEASONAL_CHEST_TILES]);

/* New-layout name of chest slot k: "seasonal/christmas/terrain/<index>.png".
 * The legacy seven-file set (seasonal_chest_tile_file) is read only when
 * none of these seven exists in the same root (docs/seasonal_looks.md). */
void seasonal_chest_tile_new_file(size_t k, char* out, size_t out_size);

/* ---- SEASONAL-OVERLAY-GEN: the data-driven layout (texture-only) ----
 *
 *   <root>/seasonal/<christmas|halloween>/terrain/<idx>.png   terrain.png tile
 *   <root>/seasonal/<christmas|halloween>/items/<idx>.png     gui/items.png tile
 *   <root>/seasonal/<christmas|halloween>/art/kz.png          whole art/kz.png
 *   <root>/seasonal/<christmas|halloween>/moon.png            whole terrain/moon.png
 *   <root>/seasonal/<christmas|halloween>/title-logo.png      whole gui/title-logo.png
 *   <root>/seasonal/<christmas|halloween>/splashes.txt        title splash lines
 *
 * <root> is the root that supplied the NORMAL file (the selected pack or a
 * bundled root), never another one: a pack never shows another pack's
 * decoration, and a pack that falls back to a bundled sheet gets that
 * sheet's own decoration. Each file replaces its normal counterpart on its
 * own; a missing / malformed / oversized / wrong-sized one leaves just that
 * tile or image normal. The I/O lives in texture.c; this is the table and
 * the pure steps. */

/* Bumped whenever the layout or its meaning changes (folded into the pack
 * cache key while a season is active). */
#define SEASONAL_FORMAT_VERSION 2u

/* "christmas" / "halloween" / "holyweek" / "easter"; NULL for SEASON_NONE
 * (and anything else). */
const char* seasonal_dir_name(enum seasonal_season season);

enum seasonal_res_kind {
	SEASONAL_RES_NONE = 0,
	SEASONAL_RES_TILES = 1, /* a directory of <idx>.png tiles for a 16x16 sheet */
	SEASONAL_RES_WHOLE = 2, /* one same-size replacement image */
};

/* Which seasonal counterpart the normal pack file `base_file` has, and its
 * path under <root>/seasonal/<season>/ (a directory for TILES, a file for
 * WHOLE). *sub = NULL for SEASONAL_RES_NONE. */
enum seasonal_res_kind seasonal_resource(const char* base_file,
										 const char** sub);

/* EASTER-TEXTURES: true for the rows whose seasonal file in the SELECTED
 * pack may replace the normal file even when that normal file came from the
 * bundled fallback (the mob skins: a pack that ships no sheep/chicken skin
 * but ships Easter ones). Every other row keeps the source-root rule. */
bool seasonal_resource_pack_override(const char* base_file);

/* Which Beta terrain tiles may carry an untinted light layer
 * (<root>/seasonal/<season>/terrain-lights/<tile>.png): Christmas the leaf
 * tiles 52/53/132/133, Easter those plus the grass top 0; none otherwise. */
bool seasonal_light_tile_allowed(enum seasonal_season season, unsigned tile);

/* Strict tile name: "<idx>.png", decimal, no sign, no leading zero, idx <
 * 256; the extension in any case (FAT can return an 8.3 name upper-cased).
 * Anything else (including the legacy christmas_<n>.png) is false. */
bool seasonal_tile_name_parse(const char* name, unsigned* idx);

/* The largest ENCODED seasonal file accepted for a w x h slot: every 8-bit
 * RGBA PNG of that size fits, even a stored (uncompressed) one --
 * w*h*4 + h filter bytes + 8 KiB of chunk overhead. 0 (nothing fits) for an
 * empty slot or one beyond the 1024x1024 texture limit. Checked before any
 * pixel buffer exists. */
size_t seasonal_encoded_cap(size_t width, size_t height);

/* Pure pixel step: copy one RGBA8 tile (tile_w x tile_h) over tile idx of a
 * square RGBA8 sheet whose side is a multiple of 16. False -- and nothing
 * written -- for a NULL buffer, a sheet that is not square/16-multiple, an
 * idx >= 256 or a tile that is not exactly side/16 square. */
bool seasonal_tile_apply(uint8_t* image, size_t width, size_t height,
						 unsigned idx, const uint8_t* tile, size_t tile_w,
						 size_t tile_h);

/* The pack-cache fold for a season: 0 for SEASON_NONE (exactly the parent's
 * "not Christmas" value, so Off keys never move); otherwise
 * 0x5EA50000 | SEASONAL_FORMAT_VERSION << 8 | season. */
uint32_t seasonal_cache_fold(enum seasonal_season season);

/* ---- SEASONAL-EASTER-LOGOS: the Easter computus and the day classes ----
 *
 * Western (Gregorian) Easter by the Meeus/Jones/Butcher anonymous algorithm,
 * pure integers. Every Holy Week / Octave day is a CIVIL-DAY offset from
 * Easter Sunday (a day count from the calendar fields, never elapsed seconds,
 * so DST and time zones cannot move a day; the Wii keeps local time). */

#define SEASONAL_EASTER_YEAR_MIN 1583 /* first full Gregorian year */
#define SEASONAL_EASTER_YEAR_MAX 9999

/* Easter Sunday of `year` (month 3 or 4). False -- and nothing written --
 * outside SEASONAL_EASTER_YEAR_MIN..MAX. */
bool seasonal_easter_date(int year, int* month, int* day);

/* A real Gregorian date (month lengths, the century leap rule)? */
bool seasonal_civil_valid(int year, int month, int day);

/* Days since 1970-01-01 of a proleptic Gregorian date (no validation). */
int32_t seasonal_civil_days(int year, int month, int day);

enum seasonal_day_class {
	SEASONAL_DAY_NONE = 0,
	SEASONAL_DAY_PALM_SUNDAY = 1,   /* Easter - 7 */
	SEASONAL_DAY_HOLY_MON_WED = 2,  /* Easter - 6 .. - 4 */
	SEASONAL_DAY_HOLY_THURSDAY = 3, /* Easter - 3 */
	SEASONAL_DAY_GOOD_FRIDAY = 4,   /* Easter - 2 */
	SEASONAL_DAY_HOLY_SATURDAY = 5, /* Easter - 1 */
	SEASONAL_DAY_EASTER_OCTAVE = 6, /* Easter + 0 .. + 7 */
	SEASONAL_DAY_HALLOWEEN = 7,
	SEASONAL_DAY_CHRISTMAS = 8,
	SEASONAL_DAY_COUNT = 9,
};

/* The day class of a full date; NONE for an invalid date or a year outside
 * the computus range (then Halloween / Christmas still apply: they need no
 * year). Pure. */
enum seasonal_day_class seasonal_day_class_for_ymd(int year, int month,
													 int day);
/* Offset in days from that year's Easter Sunday (-7 = Palm Sunday). False for
 * an invalid date / unsupported year. */
bool seasonal_easter_offset(int year, int month, int day, int* offset);
/* The texture season a day class belongs to (HOLYWEEK for Palm Sunday ..
 * Holy Saturday, EASTER for the Octave). */
enum seasonal_season seasonal_season_of_class(enum seasonal_day_class c);

/* The snapshot taken by the last seasonal_refresh(): one validated
 * year/month/day for textures, logo frames and splash alike. valid = false
 * when Off or when the date could not be read; year = 0 when the date is a
 * forced MMDD whose year is unknown (clock invalid). */
struct seasonal_snapshot {
	bool valid;
	int year, month, day;
	enum seasonal_season season;
	enum seasonal_day_class day_class;
	int easter_offset; /* only meaningful for the Easter-family classes */
};
const struct seasonal_snapshot* seasonal_snapshot(void);
enum seasonal_day_class seasonal_current_day_class(void);

/* ---- title logo (bundled roots only) ----
 * The static logo of the snapshot's class replaces gui/title-logo.png through
 * the WHOLE path (seasonal_resource), and up to SEASONAL_LOGO_EXTRA_FRAMES
 * precomposited animation frames are kept beside it (texture.c). */
#define SEASONAL_LOGO_EXTRA_FRAMES 3
#define SEASONAL_LOGO_MAX_FRAMES (1 + SEASONAL_LOGO_EXTRA_FRAMES)

/* Path of frame k (0 = the static logo) under <root>/seasonal/<dir>/, or NULL
 * when the class has no such frame. */
const char* seasonal_logo_frame_sub(enum seasonal_day_class c, unsigned k);
/* Frames the class shows in all (1 = static). */
unsigned seasonal_logo_frame_count(enum seasonal_day_class c);

/* ---- title splash ---- */

#define SEASONAL_SPLASH_MAX_LINES 24 /* the shipped Christmas file has 18 */
#define SEASONAL_SPLASH_MAX_LEN 40	   /* bytes per line, after trimming */
#define SEASONAL_SPLASH_MAX_FILE 2048 /* a larger splashes.txt is refused whole */

/* Parse a splashes.txt (text, len bytes; NULL clears) into the snapshot for
 * `season`: one line per '\n', '\r' and outer blanks trimmed; a line that
 * is empty, longer than SEASONAL_SPLASH_MAX_LEN or holds a byte outside
 * printable ASCII 0x20..0x7E is skipped; at most SEASONAL_SPLASH_MAX_LINES
 * kept; len > SEASONAL_SPLASH_MAX_FILE or season NONE stores nothing.
 * Returns the lines kept. texture.c calls it once per tex_init (the season
 * snapshot), so the title screen never reads the card for it. */
size_t seasonal_splashes_set(enum seasonal_season season, const char* text,
							 size_t len);
/* Lines held by the snapshot (0 = the built-in lines are used). */
size_t seasonal_splash_lines(void);

/* A season's splash, picked by roll: the snapshot's lines when they belong
 * to `season`, else the built-in lines; NULL for SEASON_NONE. For HOLYWEEK /
 * EASTER the lines come from the per-day table (seasonal_day_splash) of the
 * snapshot's day class. */
const char* seasonal_splash(enum seasonal_season season, uint32_t roll);

/* The Easter-family per-day lines (ONE editable table in seasonal.c):
 * lines for day class c on Easter offset `offset` (Mon/Tue/Wed have their
 * own line plus shared ones). Returns how many lines apply and, when out is
 * not NULL, line `roll % count`. 0 for any other class. */
size_t seasonal_day_splash(enum seasonal_day_class c, int offset,
						   uint32_t roll, const char** out);

/* Maintainer 2026-11-24: the splash is held still (no pulse) on Good Friday
 * and Holy Saturday; true only for those two classes. */
bool seasonal_splash_held_still(enum seasonal_day_class c);

#endif
