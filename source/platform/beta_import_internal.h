/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Internals of the in-game Beta importer (beta_import.h), shared by
 * beta_import.c, beta_import_jar.c and the PC tests. Not a game API. */

#ifndef BETA_IMPORT_INTERNAL_H
#define BETA_IMPORT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "beta_import.h"

#define BI_PACK_NAME "Beta-1.7.3"	   /* folder: no space (rig/FAT safe) */
#define BI_PACK_DISPLAY "Beta 1.7.3"   /* manifest "name": what the list shows */
#define BI_LEGACY_NAME "Beta 1.7.3"	   /* earlier helper/importer folder */
#define BI_MANIFEST ".cavewii-pack.json" /* helper core.MANIFEST_NAME */
#define BI_STAGING_NAME ".beta-import-tmp" /* inside texturepacks/ (hidden); -N when taken */
/* IMPORT-SAFE-SLIM: the previous pack is renamed "Beta-1.7.3-old-N" and kept. */
#define BI_ARCHIVE_STEM BI_PACK_NAME "-old"
#define BI_MARKER_NAME ".beta-import-swap" /* written before the first rename */
#define BI_FRESH_MAX 99					   /* highest -N for archives and staging */
/* Names an EARLIER version used. Never created now and never deleted: recovery
 * only renames a stranded BI_OLD_NAME back into an empty pack slot. */
#define BI_OLD_NAME ".beta-import-old"
#define BI_LEGACY_HIDDEN ".beta-import-legacy"
#define BI_PATH_MAX 512

/* Every location the importer touches. The game fills it from the selected device root
 * (Wii) or the CWD (PC); tests point it at a temp folder. */
struct bi_paths {
	char beta_dir[BI_PATH_MAX];		 /* <root>/beta */
	char resources_dir[BI_PATH_MAX]; /* <root>/beta/resources */
	char packs_dir[BI_PATH_MAX];	 /* <root>/texturepacks */
	char assets_dir[BI_PATH_MAX];	 /* bundled assets (gui_2, pointer, beta-base) */
};

struct bi_ctx {
	void* lock; /* struct thread_mutex*, NULL = single-threaded (tests) */
	bi_progress p;
	/* Cross-thread cancel flag: read/written exclusively with lock-free
	 * __atomic_load_n(..., __ATOMIC_ACQUIRE) / __atomic_store_n(..., __ATOMIC_RELEASE)
	 * via bi_cancel_requested(), bi_cancel_set(), and bi_zip_extract(). */
	bool cancel;
	const char* assets_dir; /* bundled assets root (bi_paths.assets_dir) */
	/* Test-only: simulate a power cut. The swap stops dead (no cleanup) after
	 * step N (1-based) when > 0; see bi_swap_into_place. */
	int crash_after_step;
	/* The rename of staging into place was tried: staging is no longer
	 * scratch and is never deleted (IMPORT-SAFE). */
	bool publish_attempted;
	void (*before_asset_cleanup)(void); /* inert unless a test arms the barrier */
};

/* Fills the game's default locations. */
void bi_default_paths(struct bi_paths* out);
/* Pure platform policy; production wrapper above supplies its platform. */
void bi_default_paths_for(bool wii, struct bi_paths* out);

/* The synchronous pipeline the worker runs: scan, textures, sounds,
 * manifest, swap. Returns the final state (BI_DONE/BI_FAILED/BI_CANCELLED);
 * ctx->p.msg says why. Selection is NOT done here (main thread, poll). */
bi_state bi_run_import(const struct bi_paths* paths, bi_ctx* ctx);

/* The previous pack(s), looked up ONCE per import (exact on-disk spelling). */
struct bi_resolved {
	bool has_pack, has_legacy;
	char pack[BI_PATH_MAX];	  /* packs_dir/<a spelling of BI_PACK_NAME> */
	char legacy[BI_PATH_MAX]; /* packs_dir/<a spelling of BI_LEGACY_NAME> */
};
/* Scans packs_dir to the end. False (ctx msg set, nothing changed) on any
 * read/stat error, two spellings of one name, or a match that is no folder. */
bool bi_resolve_packs(const struct bi_paths* paths, bi_ctx* ctx,
					  struct bi_resolved* out);
/* Renames r->pack (when present) to the next free "Beta-1.7.3-old-N" and
 * `staging` to packs_dir/BI_PACK_NAME. Deletes nothing. ctx->p.archived names
 * the archive while the old pack is in it. False on failure: the old pack is
 * back under its own name, or still archived (ctx->p.archived set, marker
 * kept for bi_recover). */
bool bi_swap_into_place(const struct bi_paths* paths, const char* staging,
						const struct bi_resolved* r, bi_ctx* ctx);
/* Recovery for an interrupted swap (beta_import_recover's body): at most one
 * rename back into an empty pack slot; never deletes a folder. Anything but
 * BI_RECOVER_OK blocks an import (bi_run_import refuses, nothing changed). */
enum bi_recover_result {
	BI_RECOVER_OK,			   /* nothing to do, or restored and verified */
	BI_RECOVER_UNKNOWN_MARKER, /* a file at the marker path is not ours */
	BI_RECOVER_ERROR,		   /* read/scan/rename error, or archive not seen */
};
enum bi_recover_result bi_recover(const struct bi_paths* paths);
/* IMPSAFE-MSG: after a bi_recover that returned BI_RECOVER_ERROR because our
 * own marker names an archive that is not there (pack slot empty), that
 * archive's folder name; "" otherwise. Valid until the next bi_recover. */
const char* bi_recover_missing_archive(void);

/* Fixed whole-folder paths, exact b1.7.3 first, then a bounded sorted scan
 * of legacy beta_dir (256 entries). Validated Beta jars precede refusals. */
bool bi_find_jar(const struct bi_paths* paths, char* out, size_t out_len);
/* Set before start, clear after joining. Native controlled-cleanup proof. */
void bi_test_set_asset_cleanup_hook(void (*hook)(void));

/* Recursive delete of a folder the importer owns. */
bool bi_rmtree(const char* path);
bool bi_mkdirs(const char* path);

/* ---- SHA-256 (manifest; helper writes sha256 per file) ----------------- */
typedef struct {
	uint32_t h[8];
	uint64_t len;
	uint8_t buf[64];
	size_t fill;
} bi_sha256;
void bi_sha256_init(bi_sha256* s);
void bi_sha256_update(bi_sha256* s, const void* data, size_t n);
void bi_sha256_final(bi_sha256* s, uint8_t out[32]);

/* ---- streaming zip reader (beta_import_jar.c) -------------------------- */
enum bi_zip_err {
	BI_ZIP_OK = 0,
	BI_ZIP_IO,			/* read/seek failed */
	BI_ZIP_NOT_ZIP,		/* no end-of-central-directory record */
	BI_ZIP_ZIP64,		/* zip64 / multi-disk: not a Beta jar */
	BI_ZIP_BAD_CD,		/* central directory malformed */
	BI_ZIP_TOO_BIG,		/* limits (entries, CD size, entry size, ratio) */
	BI_ZIP_ENCRYPTED,
	BI_ZIP_METHOD,		/* not store/deflate */
	BI_ZIP_BAD_LOCAL,	/* local header missing/mismatched */
	BI_ZIP_CORRUPT,		/* inflate error, size or CRC mismatch */
	BI_ZIP_SINK,		/* sink refused (write error) */
	BI_ZIP_CANCELLED,
};

typedef struct bi_zip bi_zip;
typedef struct {
	char name[256];
	uint16_t flags, method;
	uint32_t crc, csize, usize, local_offset;
} bi_zip_entry;

typedef bool (*bi_zip_sink)(void* user, const uint8_t* data, size_t n);

enum bi_zip_err bi_zip_open(const char* path, bi_zip** out);
void bi_zip_close(bi_zip* z);
size_t bi_zip_count(const bi_zip* z);
bool bi_zip_entry_at(const bi_zip* z, size_t i, bi_zip_entry* out);
/* Atomic cross-thread cancellation setter (paired with bi_cancel_requested). */
void bi_cancel_set(bi_ctx* ctx);

/* Streams one entry through `sink` in bounded chunks, verifying the CRC and
 * uncompressed size from the central directory (so data-descriptor entries
 * work). `cancel` may be NULL; when non-NULL it is read atomically. */
enum bi_zip_err bi_zip_extract(bi_zip* z, const bi_zip_entry* e,
							   bi_zip_sink sink, void* user,
							   const bool* cancel);
const char* bi_zip_err_str(enum bi_zip_err e);

/* The 57 textures a b1.7.3 client jar supplies (helper
 * core.client_jar_textures over conversion_map.json) with their canonical
 * sizes. tests/test_beta_import.py checks this table against the map. */
#define BI_TEXTURE_COUNT 57
struct bi_texture {
	const char* dest;	   /* pack path */
	const char* source[2]; /* jar names (chest: container.png or chest.png) */
	uint16_t w, h;		   /* canonical size */
};
extern const struct bi_texture bi_textures[];

/* ---- BLUR-TOPUP r3: pumpkin view of an older import, from the jar -------- */

#define BI_BLUR_DEST "misc/pumpkinblur.png"

/* True when .cavewii-pack.json in `pack` has exactly the shape this in-game
 * importer writes (write_manifest) and lists the pack's own terrain.png with
 * its real size. Read-only; reads the whole manifest (2 MB cap). */
bool bi_pack_is_importers(const char* pack);

enum bi_blur_src {
	BI_BLUR_PACK_HAS,	  /* the pack has its own sheet: it wins, nothing read */
	BI_BLUR_NOT_IMPORTER, /* not a pack this importer made */
	BI_BLUR_NO_JAR,		  /* no Beta 1.7.3 jar where the importer looks */
	BI_BLUR_BAD_JAR,	  /* entry damaged, wrong size, not a PNG, ... */
	BI_BLUR_NO_ENTRY,	  /* the jar has no misc/pumpkinblur.png */
	BI_BLUR_FROM_JAR	  /* pixels returned */
};
/* The decision and the read behind beta_import_pack_blur. Read-only. */
uint8_t* bi_pack_blur_from_jar(const struct bi_paths* paths, const char* pack,
							   size_t* w, size_t* h, enum bi_blur_src* src);
/* (A) One importer texture (`dest` is a bi_textures dest) from `jar`,
 * decoded to RGBA8 in memory through the import's own checks. NULL with why
 * set; *no_entry tells "the jar has no such file" from "it is bad". */
uint8_t* bi_jar_read_texture_rgba(const char* jar, const char* dest, size_t* w,
								  size_t* h, bool* no_entry, char* why,
								  size_t why_len);

/* ---- SEASONAL-BETACOMPOSE: holiday looks composed at import ------------- */

/* One output of the importer's holiday step (beta_import_season.c): the
 * file seasonal/<out> in the new pack, built from a staged jar sheet (src;
 * index = tile, or the side of an own file) by a rule and our CC0 layer
 * (<assets>/seasonal/<layer>). Rows of one group (non-zero) are written all
 * or none. */
#define BI_SEASON_ROWS 46
struct bi_season_row {
	const char* out;
	unsigned char src, index, rule;
	const char* layer;
	unsigned char group;
	/* sha256 (hex) of the approved layer file: any other bytes on the card
	 * (damaged, replaced) are refused and that look is skipped */
	const char* sha256;
};
extern const struct bi_season_row bi_season_rows[BI_SEASON_ROWS];

enum bi_season_result {
	BI_SEASON_OK,		 /* done, or no bundled layers (nothing written) */
	BI_SEASON_FAILED,	 /* out of memory or a write failed; ctx msg set */
	BI_SEASON_CANCELLED,
};
/* Compose every output into staging/seasonal/ (after the jar textures are
 * staged; reads only staged files and the bundled layers). *written: bit i
 * = bi_season_rows[i] was written. A missing or malformed layer skips its
 * output (its group) with a log line; the import goes on. */
enum bi_season_result bi_season_compose(const char* staging, bi_ctx* ctx,
										uint64_t* written);
/* Every PNG the importer writes (gui_2.png, anim.png, the holiday looks) is
 * encoded by png_encode_rgba8 (png_write.h): zlib, never lodepng's encoder. */

/* Every output bi_season_compose wrote is still a non-empty file. */
bool bi_season_validate(const char* staging, uint64_t written, char* why,
						size_t why_len);

#endif
