/*
	Copyright (c) 2026 CaveWii_v2 contributors

	Client-side custom player skins (SKINS, 0.1.2): a documented ADDITION on
	top of Beta 1.7.3 (CLAUDE.md section 0). Pixels only: no world rule,
	packet, save format or physics changes. Default = the active pack's
	mob/char.png, exactly as before. Pure file logic (folder scan, header
	check, bounded decode); texture.c owns the GX/GL slots.
*/

#ifndef PLATFORM_PLAYER_SKIN_H
#define PLATFORM_PLAYER_SKIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Beta's char.png format; 64x64 / slim / HD are out of scope (contract). */
#define PLAYER_SKIN_W 64
#define PLAYER_SKIN_H 32
#define PLAYER_SKIN_MAX 32 /* entries listed; more files are not shown */
#define PLAYER_SKIN_FILE_MAX (64u * 1024u) /* bytes; larger = rejected */
#define PLAYER_SKIN_NAME_CAP 64 /* file name incl. NUL; longer = skipped */
#define PLAYER_SKIN_DIR "skins" /* beside texturepacks/ on the card */
#define PLAYER_SKIN_EXTRA_DIR "CavEX/skins" /* shared root folder (SD or USB) */
/* Texture slots: one per local profile plus one preview per open picker
 * (UI card 07: two players may have their own picker open at once, each in
 * its own split pane; picker 0 is also the solo picker). */
enum { PLAYER_SKIN_SLOT_P1, PLAYER_SKIN_SLOT_P2, PLAYER_SKIN_SLOT_PREVIEW,
	PLAYER_SKIN_SLOT_PREVIEW_P2, PLAYER_SKIN_SLOTS };
#define PLAYER_SKIN_PICKERS 2
static inline int player_skin_preview_slot(unsigned picker) {
	return picker ? PLAYER_SKIN_SLOT_PREVIEW_P2 : PLAYER_SKIN_SLOT_PREVIEW;
}
/* The face a list row shows: the 8x8 head front (8,8) with the hat front
 * (40,8) over it. One 64x32 face sheet per picker holds one 8x8 cell per
 * list entry: 8 columns x 4 rows = PLAYER_SKIN_MAX cells, so the cache is
 * bounded by construction (4,096 B as RGBA16 on the Wii). */
#define PLAYER_SKIN_FACE 8
#define PLAYER_SKIN_FACE_COLS (PLAYER_SKIN_W / PLAYER_SKIN_FACE)
/* A network player's body: the pack's mob/char.png, never a local choice. */
#define PLAYER_SKIN_SLOT_PACK (-1)

enum player_skin_status {
	PLAYER_SKIN_OK,
	PLAYER_SKIN_MISSING,    /* cannot open or read */
	PLAYER_SKIN_TOO_BIG,    /* file over PLAYER_SKIN_FILE_MAX */
	PLAYER_SKIN_NOT_PNG,    /* no PNG signature/IHDR */
	PLAYER_SKIN_WRONG_SIZE, /* not exactly 64x32 (64x64 included) */
	PLAYER_SKIN_BROKEN,     /* header fine, pixel data does not decode */
};

struct player_skin_list {
	unsigned count;
	struct player_skin_entry {
		char file[PLAYER_SKIN_NAME_CAP];
		uint8_t status; /* enum player_skin_status, from the header only */
	} e[PLAYER_SKIN_MAX];
};

/* Lists the *.png files of `dir` (hidden "." names skipped), the first
 * PLAYER_SKIN_MAX by case-insensitive name, each header-checked (no pixel
 * decode). A missing folder is an empty list. */
void player_skin_scan(const char* dir, struct player_skin_list* out);
/* Scans an additional folder into an already-populated list: skips hidden and
 * invalid names, deduplicates case-insensitively (entries already in `out`
 * win on collision), keeps the first PLAYER_SKIN_MAX sorted case-insensitively,
 * and header-checks only the newly merged entries. A missing folder is a no-op. */
void player_skin_scan_merge(const char* dir, struct player_skin_list* out);
/* Size + PNG header check of one file, without decoding pixels. */
enum player_skin_status player_skin_check(const char* path);
/* Full bounded decode: 64x32 RGBA8 (caller frees), or NULL and *why. */
uint8_t* player_skin_read(const char* path, enum player_skin_status* why);
/* Beta 1.7.3 ImageBufferDownload.parseUserSkin [ImageBufferDownload.java:24-26]:
 * force base head [0..32,0..16) opaque (func_884_b), clear headwear alpha
 * [32..64,0..16) if no pixel in [32..64,0..32) has alpha < 128 (func_885_a),
 * and force legs/body/arms [0..64,16..32) opaque (func_884_b). */
void player_skin_parse_headwear(uint8_t* rgba, size_t width, size_t height);
/* A stored file name is usable as a path component (no '/', '\\', ':',
 * no leading '.', non-empty, fits the cap). */
bool player_skin_name_ok(const char* file);
/* Shown name: file name without ".png", '_' drawn as a space. */
void player_skin_display_name(const char* file, char* out, size_t cap);
/* Player-facing reason (one line), and the config key per profile. */
const char* player_skin_reason(enum player_skin_status s);
const char* player_skin_config_key(unsigned player);

/* Slot of a player BODY: a local split owner (0/1) draws its own slot; a
 * network player draws the pack skin (online sends and shows nothing new). */
static inline int player_skin_body_slot(bool local_owner, unsigned owner) {
	return local_owner && owner < 2 ? (int)owner : PLAYER_SKIN_SLOT_PACK;
}

#endif
