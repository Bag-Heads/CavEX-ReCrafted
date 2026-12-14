/* ReCrafted 0.1.2 isolation migration. No recovering source loaders: every
 * source open is read-only. Complete objects publish by same-volume rename. */
#define _POSIX_C_SOURCE 200809L
#include "storage_migrate.h"
#include "beta_import_internal.h"
#include "../util.h"
#include "../parson/parson.h"
#include "../cNBT/nbt.h"
#include "../network/level_archive.h"
#include "../game/achievements/achievements_persist.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#define mkdir(p, mode) _mkdir(p)
#define fsync _commit
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#ifdef PLATFORM_WII
#include <fat.h>
#include <malloc.h>
#include <ogc/usbstorage.h>
#include <sdcard/wiisd_io.h>
#include <sys/iosupport.h>
#endif
#if defined(PLATFORM_WII) && defined(__GNUC__)
/* UPGFIX size: this file runs once, before the game, and waits on the card
 * (file reads, writes and SHA-256 live in other files). Compiling it for size
 * instead of speed pays for the two-device scan inside the __bss_end ceiling
 * (tools/wii_bss_end_ceiling.txt). Same C, same results; PC builds unchanged. */
#pragma GCC optimize("Os")
#endif

#define MPATH 512
#define META_LIMIT (2 * 1024 * 1024)
#ifdef PLATFORM_WII
/* MIGRATE-CACHE-FIX: true while the cache-less view of the card is mounted
 * (card_open() below). The view has no read-ahead, so reads through it use
 * one wide, 32-byte-aligned stdio buffer: the SD/USB driver then gets whole
 * aligned multi-sector reads instead of one command per KiB. */
#define CARD_VIEW "cwv"
#define CARD_READ_BYTES 32768
static bool card_view_mounted;
#endif
/* Migration is synchronous, before workers exist. Keep observer state off
 * the recursive traversal stack and never let display I/O change errno. */
static struct {
	struct storage_migration_progress p;
	storage_migration_progress_fn callback;
	void* user;
} live;
/* MIGRATESPEED: one running clock, always charged to the phase that is
 * current (STORAGE_MS_*), so the phases add up to the whole pass. The numbers
 * go to the observer, the result and one receipt line; they decide nothing. */
static struct {
	int phase; ptime_t mark;
	uint64_t us[STORAGE_MS_COUNT];
} timing;
static int phase_enter(int phase) {
	ptime_t now = time_get();
	int old = timing.phase;
	timing.us[old] += time_diff_us(timing.mark, now);
	live.p.phase_ms[old] = (uint32_t)(timing.us[old] / 1000);
	timing.mark = now; timing.phase = phase;
	return old;
}
static void progress_tick(void) {
	if(live.callback && live.p.item_index) {
		int saved = errno;
		int phase = phase_enter(STORAGE_MS_SCREEN);
		/* UI card 17, display only: the step the observer shows. The read-back
		 * and, once the item's size is known, hash-only passes are "checking";
		 * anything else before the first copied byte is "getting ready". */
		if(phase == STORAGE_MS_COPY) live.p.step = STORAGE_STEP_COPYING;
		else if(phase == STORAGE_MS_READBACK || (phase == STORAGE_MS_HASH && live.p.total_bytes))
			live.p.step = STORAGE_STEP_CHECKING;
		else if(!live.p.copied_bytes) live.p.step = STORAGE_STEP_READY;
		live.callback(&live.p, live.user);
		phase_enter(phase);
		errno = saved;
	}
}
void storage_migration_format_progress(char* out, size_t size,
	const struct storage_migration_progress* p) {
	char item[53]; size_t i = 0;
	for(; p->item[i] && i < sizeof(item) - 1; i++) {
		unsigned char ch = (unsigned char)p->item[i];
		item[i] = ch >= 32 && ch < 127 ? (char)ch : '?';
	}
	item[i] = 0;
	snprintf(out, size, "Item %u of %u: %s\n%s\nThis item: %llu of %llu bytes copied\nChecking: %llu bytes read\n",
		p->item_index, p->item_total, item, p->phase,
		(unsigned long long)p->copied_bytes, (unsigned long long)p->total_bytes,
		(unsigned long long)p->read_bytes);
}
#ifdef PLATFORM_WII
/* The fault-injection hooks below are armed by PC tests only. The console
 * build has no caller, so it carries no code for them (UPGFIX size). */
#define boundary() true
#define cleanup_error 0
#define shipped_extra NULL
#define cut_fired false
#define lookup_fails(path) false
/* MIGRATESPEED: no read observer on the console, and no second hash of the
 * old file after its copy: source_recheck is the constant false here, so
 * the compiler drops that pass (see tree()). */
#define read_note(kind, path) ((void)0)
#define source_recheck false
#else
static storage_migrate_read_fn read_observer;
void storage_migrate_test_read_hook(storage_migrate_read_fn observer) { read_observer = observer; }
static void read_note(int kind, const char* path) { if(read_observer) read_observer(kind, path); }
static bool source_recheck = true;
void storage_migrate_test_source_recheck(bool on) { source_recheck = on; }
/* MIGRATESPEED r2 test hooks, all inert unless armed. */
static int write_error_nth, write_error_code;
void storage_migrate_test_write_error(int nth, int error) { write_error_nth = nth; write_error_code = error; }
static long long free_override = -1;
void storage_migrate_test_free_space(long long bytes) { free_override = bytes; }
static int corrupt_stage;
void storage_migrate_test_corrupt_after_readback(int nth) { corrupt_stage = nth; }
static const char* alias_stage; static const char* alias_dest;
void storage_migrate_test_alias(const char* stage_part, const char* destination_part) {
	alias_stage = stage_part; alias_dest = destination_part;
}
/* SNDSTICK r4 round 3: a lookup that fails the way SD I/O errors do. */
static const char* lookup_error;
static int lookup_skip;
void storage_migrate_test_lookup_error(const char* path_part) { lookup_error = path_part; lookup_skip = 0; }
/* STATSR2: the first `ok_lookups` looks at a matching path still work, every
 * later one fails: a read failure that starts AFTER a file was chosen. */
void storage_migrate_test_lookup_error_after(const char* path_part, int ok_lookups) {
	lookup_error = path_part; lookup_skip = ok_lookups;
}
static bool lookup_fails(const char* path) {
	if(!lookup_error || !strstr(path, lookup_error)) return false;
	if(lookup_skip > 0) { lookup_skip--; return false; }
	/* Negative: the first -ok_lookups looks fail, every later one works. */
	if(lookup_skip < 0 && ++lookup_skip == 0) lookup_error = NULL;
	errno = EIO; return true;
}
static bool cut_fired; /* a simulated power cut is the end of the process, never a deferral */
static int cut_after;
static int cut_error = EINTR;
static int cleanup_error;
static const char* shipped_extra;
void storage_migrate_test_cleanup_error(int error) { cleanup_error = error; }
/* SNDSTICK r3: flip one byte of the Nth copied file after it is written, as a
 * failing card would, before the readback hash runs. */
static int corrupt_copy;
void storage_migrate_test_corrupt_copy(int nth) { corrupt_copy = nth; }
void storage_migrate_test_cut_after(int boundary) { cut_after = boundary; cut_error = EINTR; }
void storage_migrate_test_error_after(int boundary, int error) { cut_after = boundary; cut_error = error; }
void storage_migrate_test_shipped_world(const char* inventory_sha256) { shipped_extra = inventory_sha256; }
static bool boundary(void) {
	if(cut_after > 0 && --cut_after == 0) { errno = cut_error; cut_fired = true; return false; }
	return true;
}
#endif
static bool join(char out[MPATH], const char* a, const char* b) {
	int n = snprintf(out, MPATH, "%s/%s", a, b);
	if(n < 0 || n >= MPATH) { errno = ENAMETOOLONG; return false; }
	return true;
}
static bool info(const char* path, struct stat* st) {
	if(lookup_fails(path)) return false;
#ifdef _WIN32
	DWORD attributes = GetFileAttributesA(path);
	return attributes != INVALID_FILE_ATTRIBUTES
		&& !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) && stat(path, st) == 0;
#elif defined(PLATFORM_WII)
	return stat(path, st) == 0; /* libfat has no symlinks. */
#else
	return lstat(path, st) == 0 && !S_ISLNK(st->st_mode);
#endif
}
static bool exists(const char* path) {
	/* A link or failed inspection must never count as an absent destination. */
	if(lookup_fails(path)) return true;
#ifdef _WIN32
	return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES
		|| (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND);
#elif defined(PLATFORM_WII)
	struct stat st;
	return stat(path, &st) == 0 || errno != ENOENT;
#else
	struct stat st;
	return lstat(path, &st) == 0 || errno != ENOENT;
#endif
}
#ifndef PLATFORM_WII
/* r3 test hook: making a folder whose path contains this text fails. */
static const char* mkdir_error_part; static int mkdir_error_code;
void storage_migrate_test_mkdir_error(const char* path_part, int error) {
	mkdir_error_part = path_part; mkdir_error_code = error;
}
#endif
static bool directory(const char* path) {
	struct stat st; return info(path, &st) && S_ISDIR(st.st_mode);
}
static bool mkdir_one(const char* path) {
#ifndef PLATFORM_WII
	if(mkdir_error_part && strstr(path, mkdir_error_part) && !directory(path)) {
		errno = mkdir_error_code; return false;
	}
#endif
	return mkdir(path, 0777) == 0 || (errno == EEXIST && directory(path));
}
/* MIGRATESPEED r2: the card would not take a write (no space, write error).
 * Set at every failed create/write/sync of the destination side; never by a
 * read. Such a failure costs one item its move, never the start of the game. */
static int write_trouble;
static bool write_failed(void) { write_trouble = errno ? errno : EIO; return false; }
/* Free bytes on the volume holding `path`. One call per pass at most twice
 * (start and end); between them the pass keeps its own running count. */
static bool free_space(const char* path, uint64_t* bytes) {
#ifndef PLATFORM_WII
	if(free_override >= 0) { *bytes = (uint64_t)free_override; return true; }
#endif
#ifdef _WIN32
	ULARGE_INTEGER available;
	if(!GetDiskFreeSpaceExA(path, &available, NULL, NULL)) return false;
	*bytes = available.QuadPart; return true;
#else
	struct statvfs v;
	if(statvfs(path, &v) != 0) return false;
	*bytes = (uint64_t)v.f_bavail * (v.f_frsize ? v.f_frsize : v.f_bsize);
	return true;
#endif
}
static bool sync_close(FILE* f) {
	bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
	if(fclose(f)) ok = false;
	return ok;
}
static void hex_digest(bi_sha256* sha, char hex[65]) {
	unsigned char d[32]; bi_sha256_final(sha, d);
	for(unsigned i = 0; i < 32; i++)
		snprintf(hex + i*2, 3, "%02x", (unsigned)d[i]);
}
static bool hash_file(const char* path, char hex[65], unsigned long long* size, int kind) {
	struct stat st;
	if(!info(path, &st) || !S_ISREG(st.st_mode)) return false;
	FILE* f = fopen(path, "rb"); if(!f) return false;
#ifdef PLATFORM_WII
	/* Speed only; without it the same bytes are read through stdio's own
	 * small buffer. Freed after fclose(), which is the last use. */
	void* wide = card_view_mounted ? memalign(32, CARD_READ_BYTES) : NULL;
	if(wide && setvbuf(f, wide, _IOFBF, CARD_READ_BYTES) != 0) { free(wide); wide = NULL; }
#endif
	read_note(kind, path);
	int phase = phase_enter(kind == STORAGE_READ_READBACK ? STORAGE_MS_READBACK : STORAGE_MS_HASH);
	bi_sha256 sha; bi_sha256_init(&sha);
	/* Startup runs on the main thread before workers. Each synchronous hash
	 * finishes before traversal uses this scratch again, including recursion. */
	static unsigned char buf[16384]; size_t n; *size = 0;
	while((n = fread(buf, 1, sizeof(buf), f))) {
		bi_sha256_update(&sha, buf, n); *size += n;
		live.p.read_bytes += n;
		progress_tick();
	}
	bool ok = !ferror(f) && *size == (unsigned long long)st.st_size;
	if(fclose(f)) ok = false;
#ifdef PLATFORM_WII
	free(wide);
#endif
	hex_digest(&sha, hex); phase_enter(phase); return ok;
}
/* True when the path is there but the device would not let us look at it
 * (I/O error, sharing denial). Absent is not unreadable. */
static bool unreadable(const char* path) {
	if(lookup_fails(path)) return true;
#ifdef _WIN32
	return GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES
		&& GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND;
#else
	struct stat st;
#ifdef PLATFORM_WII
	if(stat(path, &st) == 0) return false;
#else
	if(lstat(path, &st) == 0) return false;
#endif
	return errno != ENOENT && errno != ENOTDIR;
#endif
}
/* UPGFIX P1: set by read_meta when the file exists but its bytes could not be
 * read this time. That is never evidence about what the file contains, so a
 * world whose level.dat fails this way is retried, never excluded. */
static bool meta_failed;
static char* read_meta(const char* path, size_t* length) {
	struct stat st;
	meta_failed = false;
	if(!info(path, &st)) { meta_failed = unreadable(path); return NULL; }
	if(!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > META_LIMIT) return NULL;
	meta_failed = true;
	FILE* f = fopen(path, "rb"); if(!f) return NULL;
	read_note(STORAGE_READ_META, path);
	size_t n = (size_t)st.st_size;
	char* data = malloc(n + 1);
	if(!data || fread(data, 1, n, f) != n || ferror(f)) {
		free(data); fclose(f); return NULL;
	}
	if(fclose(f)) { free(data); return NULL; }
	meta_failed = false;
	data[n] = 0; *length = n; return data;
}
static JSON_Value* read_json(const char* path) {
	size_t n; char* s = read_meta(path, &n);
	if(!s) return NULL;
	JSON_Value* v = strlen(s) == n ? json_parse_string(s) : NULL;
	free(s); return v;
}
static bool owned_config(const char* path) {
	JSON_Value* v = read_json(path); JSON_Object* o = json_value_get_object(v);
	/* These typed fields coexist in our shipped 0.1.x Wii defaults and are
	 * absent from upstream's {paths,input} config. Never infer from a neighbour. */
    bool ok = json_object_dothas_value_of_type(o, "sim.scheduled_tick_budget", JSONNumber)
        && json_object_dothas_value_of_type(o, "lod.far_mode", JSONString)
        && json_object_dothas_value_of_type(o, "lod.far_view_distance", JSONNumber);

	json_value_free(v); return ok;
}
/* last_played: Beta's level.dat LastPlayed (ms). The shipped tutorial carries
 * 0 and every save by the game writes the wall clock, so 0 = never played. */
static bool owned_world(const char* world, bool provenance, int64_t* last_played) {
	if(last_played) *last_played = 0;
	char path[MPATH]; if(!join(path, world, "level.dat")) return false;
	size_t n; char* compressed = read_meta(path, &n); if(!compressed) return false;
	unsigned char* raw = malloc(META_LIMIT); bool ok = false;
	if(!raw) meta_failed = true; /* out of memory says nothing about the world */
	z_stream z; memset(&z, 0, sizeof(z));
	if(raw && inflateInit2(&z, 15 + 32) == Z_OK) {
		z.next_in = (Bytef*)compressed; z.avail_in = (uInt)n;
		z.next_out = raw; z.avail_out = META_LIMIT;
		if(inflate(&z, Z_FINISH) == Z_STREAM_END && z.avail_in == 0) {
			nbt_node* root = nbt_parse(raw, z.total_out);
			nbt_node* ver = root ? nbt_find_by_path(root, ".Data.CaveWiiSaveVersion") : NULL;
			nbt_node* gen = root ? nbt_find_by_path(root, ".Data.CaveWiiGenerator") : NULL;
			bool version_ok = !ver || (ver->type == TAG_INT && ver->payload.tag_int >= 0
				&& ver->payload.tag_int <= CAVEWII_SAVE_VERSION_CURRENT);
			bool generator_ok = !gen || (gen->type == TAG_INT
				&& gen->payload.tag_int == CAVEWII_GENERATOR_B173);
			nbt_node* data = root ? nbt_find_by_path(root, ".Data") : NULL;
			nbt_node* played = root ? nbt_find_by_path(root, ".Data.LastPlayed") : NULL;
			if(last_played && played && played->type == TAG_LONG)
				*last_played = (int64_t)played->payload.tag_long;
			ok = data && data->type == TAG_COMPOUND && version_ok && generator_ok
				&& (!provenance || (ver && ver->payload.tag_int > 0) || gen);
			nbt_free(root);
		}
		inflateEnd(&z);
	}
	free(raw); free(compressed); return ok;
}
static bool stats_number(const char** cursor, unsigned* value) {
	const char* p = *cursor;
	while(*p == ' ') p++;
	if(*p < '0' || *p > '9') return false;
	errno = 0;
	char* end;
	unsigned long long n = strtoull(p, &end, 10);
	if(errno || n > UINT32_MAX) return false;
	*value = (unsigned)n; *cursor = end; return true;
}
/* STATSNEWEST r3 (Sol R205): a stats file is valid when the GAME's own
 * parser accepts it -- the one stats_profile_load runs on a main file
 * (achievements_persist.c), used read-only: nothing is quarantined, renamed
 * or written. The profile key is the file name, as the game opens it.
 * `facts` ranks two valid files: the file's own `saved` (0 when absent) and
 * the sum of every counter and achievement value. A file that is there but
 * will not open or read is never a verdict about its contents. */
enum { STATS_VALID, STATS_INVALID, STATS_UNREADABLE, STATS_TOO_LARGE };
/* Sol R207: the largest file the game's own writer can produce -- every
 * counter, achievement, mined block and item row filled (at most 37 bytes
 * each: "a <10> <10> <10> L
"), plus the foreign rows it keeps verbatim
 * and a header/end allowance -- rounded up to 40 bytes a row. About 290 KB
 * with this build's tables. A bigger candidate is not something the game
 * wrote: "invalid: too large", never parsed, hashed or copied. */
#define STATS_FILE_LIMIT ((uint64_t)(CW_STAT_COUNT + CW_ACH_COUNT + CW_STAT_BLOCK_COUNT + 3 * ITEMS_MAX) * 40u 	+ (uint64_t)CW_STATS_FOREIGN_MAX * (CW_STATS_FOREIGN_LINE_MAX + 1u) + 512u)
static int stats_check(const char* path, struct stats_file_facts* facts) {
	if(facts) memset(facts, 0, sizeof(*facts));
	struct stat st;
	if(!info(path, &st)) return unreadable(path) ? STATS_UNREADABLE : STATS_INVALID;
	if(!S_ISREG(st.st_mode)) return STATS_INVALID;
	if(st.st_size < 0 || (uint64_t)st.st_size > STATS_FILE_LIMIT) return STATS_TOO_LARGE;
	const char* base = strrchr(path, '/'); base = base ? base + 1 : path;
	size_t n = strlen(base); char key[CW_PROFILE_ID_MAX + 1];
	if(n <= 8 || n - 8 > CW_PROFILE_ID_MAX || strcmp(base + n - 8, ".cwstats")) return STATS_INVALID;
	memcpy(key, base, n - 8); key[n - 8] = 0;
	/* ~20 KB of work space: from the heap, never the Wii main stack. */
	struct stats_profile* scratch = malloc(sizeof(*scratch));
	if(!scratch) return STATS_UNREADABLE;
	enum stats_file_check r = stats_profile_check_file(path, key, scratch, facts);
	free(scratch);
	return r == STATS_FILE_OK ? STATS_VALID : r == STATS_FILE_INVALID ? STATS_INVALID : STATS_UNREADABLE;
}
static bool owned_stats(const char* path) { return stats_check(path, NULL) == STATS_VALID; }
/* MIGRATESPEED: a pack's ownership manifest, parsed and checked for shape
 * only -- schema 1, at least one row, every row a safe relative path inside
 * the path budget with a 64-character SHA-256 and a size. No pack file is
 * opened. NULL when there is no such manifest. */
static JSON_Value* pack_manifest(const char* pack, JSON_Array** rows) {
	char path[MPATH]; if(!join(path, pack, BI_MANIFEST)) return NULL;
	JSON_Value* v = read_json(path); JSON_Object* o = json_value_get_object(v);
	*rows = json_object_get_array(o, "files");
	bool ok = json_object_get_number(o, "schema_version") == 1
		&& *rows && json_array_get_count(*rows) > 0;
	for(size_t i = 0; ok && i < json_array_get_count(*rows); i++) {
		JSON_Object* row = json_array_get_object(*rows, i);
		const char* rel = json_object_get_string(row, "path");
		const char* hash = json_object_get_string(row, "sha256");
		ok = rel && *rel && storage_relative_path(rel) && hash && strlen(hash) == 64
			&& json_object_has_value_of_type(row, "size", JSONNumber)
			&& join(path, pack, rel);
	}
	if(ok) return v;
	json_value_free(v); return NULL;
}
static bool pack_shape(const char* pack) {
	JSON_Array* rows; JSON_Value* v = pack_manifest(pack, &rows);
	bool ok = v != NULL;
	json_value_free(v); return ok;
}
enum object_kind { CONFIG, WORLD, PACK, STATS, TEMPLATE };
static bool owned(enum object_kind kind, const char* path) {
	switch(kind) {
	case CONFIG: return owned_config(path);
	case WORLD: return owned_world(path, true, NULL);
	case PACK: break; /* MIGRATESPEED: packs are proven by manifest_proof() */
	case STATS: return owned_stats(path);
	case TEMPLATE: return owned_world(path, false, NULL);
	}
	return false;
}
/* SNDSTICK r3 (lead rule, maintainer "seamless upgrade" 11-17): the pack
 * folder(s) an OLD config actually selected (paths.texturepack /
 * paths.audiopack) move whatever their format -- Pack Helper, on-Wii import,
 * the 0.1.0 CLI tool with or without --manifest. Every other pack keeps the
 * .cavewii-pack.json ownership rule.
 *
 * Safety, checked on METADATA ONLY before any byte is read: every entry is
 * looked at with info() (lstat / no reparse point: a symlink, junction or
 * other link anywhere refuses the whole folder, nothing is followed), only
 * plain folders and regular files, path-safe names, and bounded:
 * depth <= SEL_MAX_DEPTH, files <= SEL_MAX_FILES, bytes <= SEL_MAX_BYTES.
 * The copy itself is the ordinary verified one (tree(): each old file hashed
 * as it is copied, the new file read back from the card with an equal hash,
 * on PC the old file re-hashed; whole inventory compared before publish). A failed or corrupt copy is never published: the attempt is
 * abandoned, migration reports "could not finish" and runs again next start,
 * and the original folder is only ever read. */
#define SEL_MAX_DEPTH 16
#define SEL_MAX_FILES 16384u
#define SEL_MAX_BYTES (1024ull * 1024 * 1024)
#define SEL_MAX 12 /* 3 config folders x 2 files x 2 keys */
#define SEL_MAX_SUFFIX 99u /* last destination name tried: "<name>-99" */
/* Static, not in migration_ctx: 12 KB stays off the Wii main stack.
 * SNDSTICK r4: s_selected_dest[i] is where source i was published (or found
 * already published) on THIS run, relative to home; empty = not in home.
 * Both config keys are rewritten from this table and nothing else, so two
 * selected folders with one name can never answer for each other. */
static char s_selected[SEL_MAX][MPATH];
static char s_selected_dest[SEL_MAX][MPATH];
static unsigned s_selected_count;
/* SNDSTICK r4 round 2: a saved choice names its folder the way the game opens
 * it. FAT (libfat on the Wii) folds ASCII letter case, and the game's own
 * lookup is ASCII case-insensitive on the whole name (audio_registry.c
 * directory index rule), so "texturepacks/beta" selects an on-card "Beta".
 * ASCII only: bytes >= 0x80 must match exactly, as there.
 * PC-DEV-ONLY LIMIT (SNDSTICK r4 round 3, no code change): on a
 * case-sensitive PC filesystem "Beta" and "beta" can both exist under one
 * texturepacks folder. One saved choice then binds to ONE of them (the exact
 * spelling, else the first listed) and the other is treated as an unselected
 * pack. The console is not exposed: Wii FAT (libfat) is case-insensitive and
 * cannot hold both names, and migration has no PC production caller. */
static bool same_fat_name(const char* a, const char* b) {
	for(;; a++, b++) {
		unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
		if(x >= 'A' && x <= 'Z') x += 'a' - 'A';
		if(y >= 'A' && y <= 'Z') y += 'a' - 'A';
		if(x != y) return false;
		if(!x) return true;
	}
}
/* MIGRATESPEED: the ownership proof of a manifest pack, from hashes already
 * in hand. `inventory_file` holds the "F <size> <sha256> <path>" lines tree()
 * wrote while it hashed this very folder. A manifest row whose path is
 * spelled exactly like an inventory line is proven (or refuted) by that
 * line's size and SHA-256. Every other row (different letter case, a FAT
 * short name, a path listed twice) is looked up the old way: the file is
 * opened by the row's own path and hashed (r2, Sol R210), so the filesystem
 * decides what the name means, exactly as before. Files the manifest does
 * not list are allowed, as before.
 * 1 = proven, 0 = not this manifest's bytes, -1 = could not check (errno). */
static int manifest_proof(const char* pack, const char* inventory_file) {
	JSON_Array* rows; JSON_Value* v = pack_manifest(pack, &rows);
	if(!v) { if(meta_failed) { errno = EIO; return -1; } return 0; }
	size_t count = json_array_get_count(rows), left = count, next = 0;
	unsigned char* seen = calloc(count, 1);
	char* line = malloc(1024);
	FILE* f = seen && line ? fopen(inventory_file, "rb") : NULL;
	bool ok = f != NULL, refuted = false;
	if(f) read_note(STORAGE_READ_RECORD, inventory_file);
	while(ok && !refuted && left && fgets(line, 1024, f)) {
		size_t n = strlen(line);
		if(n < 2 || line[n - 1] != '\n' || line[0] != 'F' || line[1] != ' ') continue;
		line[n - 1] = 0;
		char* end; errno = 0;
		unsigned long long size = strtoull(line + 2, &end, 10);
		if(errno || end == line + 2 || *end != ' ' || strlen(end) < 67 || end[65] != ' ') continue;
		end[65] = 0;
		const char* hash = end + 1; const char* rel = end + 66;
		/* Manifest and inventory usually list files in the same order. */
		for(size_t k = 0; k < count; k++) {
			size_t i = (next + k) % count;
			JSON_Object* row = json_array_get_object(rows, i);
			if(seen[i] || strcmp(json_object_get_string(row, "path"), rel)) continue;
			if(!strcmp(json_object_get_string(row, "sha256"), hash)
			   && (double)size == json_object_get_number(row, "size")) { seen[i] = 1; left--; }
			else refuted = true;
			next = i + 1; break;
		}
	}
	if(f && ferror(f)) ok = false;
	int error = ok ? 0 : (errno ? errno : EIO);
	if(f && fclose(f) && !error) error = errno ? errno : EIO;
	for(size_t i = 0; !error && !refuted && left && i < count; i++) {
		if(seen[i]) continue;
		JSON_Object* row = json_array_get_object(rows, i);
		char path[MPATH], actual[65]; unsigned long long size;
		if(!join(path, pack, json_object_get_string(row, "path"))
		   || !hash_file(path, actual, &size, STORAGE_READ_HASH)
		   || strcmp(json_object_get_string(row, "sha256"), actual)
		   || (double)size != json_object_get_number(row, "size")) { refuted = true; break; }
		seen[i] = 1; left--;
	}
	free(line); free(seen); json_value_free(v);
	if(error) { errno = error; return -1; }
	return !refuted && left == 0;
}
static int selected_index(const char* source) {
	for(unsigned i = 0; i < s_selected_count; i++)
		if(same_fat_name(s_selected[i], source)) return (int)i;
	return -1;
}
static char* selected_dest(const char* source) {
	int i = selected_index(source);
	return i < 0 ? NULL : s_selected_dest[i];
}
/* A 0.1.x value that names the storage device this install is NOT on.
 * root is "sd:" or "usb:" on the console; any other root (PC fixtures) stands
 * for the SD card. The device prefix is never re-rooted under `root`. */
static bool foreign_device(const char* root, const char* value) {
	bool usb = !strncmp(value, "usb:/", 5);
	if(!usb && strncmp(value, "sd:/", 4)) return false;
	return usb != !strncmp(root, "usb:", 4);
}
static bool selected_walk(const char* path, unsigned depth, unsigned* files,
	unsigned long long* bytes) {
	struct stat st;
	if(depth > SEL_MAX_DEPTH || !info(path, &st)) return false;
	if(S_ISREG(st.st_mode)) {
		if(st.st_size < 0 || ++*files > SEL_MAX_FILES) return false;
		*bytes += (unsigned long long)st.st_size;
		return *bytes <= SEL_MAX_BYTES;
	}
	if(!S_ISDIR(st.st_mode)) return false;
	DIR* dir = opendir(path); if(!dir) return false;
	char* child = malloc(MPATH); bool ok = child != NULL; struct dirent* e;
	while(ok) {
		errno = 0;
		if(!(e = readdir(dir))) { ok = errno == 0; break; }
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		ok = storage_relative_path(e->d_name) && !strchr(e->d_name, '/')
			&& join(child, path, e->d_name) && selected_walk(child, depth + 1, files, bytes);
	}
	closedir(dir); free(child); return ok;
}
static bool selected_pack_safe(const char* path) {
	unsigned files = 0; unsigned long long bytes = 0;
	return selected_walk(path, 0, &files, &bytes);
}
/* A 0.1.x pack value -> the old folder it named, spelled exactly as scan()
 * spells its sources. 0.1.x anchored relative values at the card root
 * ("texturepacks/x" == "sd:/texturepacks/x"); "sd:/apps/<app>/texturepacks/x"
 * names that app's folder. Only one folder level below texturepacks/. */
static bool selected_source(const char* root, const char* value, char out[MPATH]) {
	if(!value || !*value || foreign_device(root, value)) return false;
	const char* base = "";
	const char* raw = value;
	static const char* const apps[] = {"apps/CavEX", "apps/CaveWii_v2"};
	if(!strncmp(raw, "sd:/", 4) || !strncmp(raw, "usb:/", 5)) {
		raw += raw[0] == 's' ? 4 : 5;
		for(unsigned i = 0; i < 2; i++) {
			size_t n = strlen(apps[i]);
			if(!strncmp(raw, apps[i], n) && raw[n] == '/') { base = apps[i]; raw += n + 1; break; }
		}
	} else if(strchr(raw, ':') || raw[0] == '/') return false;
	if(strncmp(raw, "texturepacks/", 13)) return false;
	char name[MPATH]; snprintf(name, sizeof(name), "%s", raw + 13);
	size_t n = strlen(name);
	while(n && name[n - 1] == '/') name[--n] = 0;
	if(!n || name[0] == '.' || strchr(name, '/') || !storage_relative_path(name)) return false;
	char dir[MPATH], packs[MPATH];
	return join(dir, root, base) && join(packs, dir, "texturepacks") && join(out, packs, name);
}
/* One regular file of tree(): hashed, or copied + hashed + read back. Its own
 * function so the SHA-256 state and digests are not part of every directory
 * frame of the recursion (Wii main stack). */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static bool tree_file(const char* source, const char* dest, const char* relative,
	FILE* inventory, off_t source_size) {
	char before[65], after[65]; unsigned long long length = 0, copied = 0;
	if(!dest) {
		if(!hash_file(source, before, &length, STORAGE_READ_HASH)) return false;
	} else {
		unsigned char* buffer = malloc(16384);
		if(!buffer) return false;
		int fd = open(dest, O_CREAT | O_EXCL | O_WRONLY | O_BINARY, 0666);
		if(fd < 0) { free(buffer); return write_failed(); }
		FILE* out = fdopen(fd, "wb"); if(!out) { free(buffer); close(fd); return write_failed(); }
		FILE* in = fopen(source, "rb"); if(!in) { free(buffer); fclose(out); return false; }
		read_note(STORAGE_READ_COPY, source);
		int phase = phase_enter(STORAGE_MS_COPY);
		bi_sha256 sha; bi_sha256_init(&sha);
		size_t n; bool ok = true;
		while((n = fread(buffer, 1, 16384, in))) {
			phase_enter(STORAGE_MS_HASH);
			bi_sha256_update(&sha, buffer, n);
			phase_enter(STORAGE_MS_COPY);
#ifndef PLATFORM_WII
			if(write_error_nth > 0 && --write_error_nth == 0) {
				errno = write_error_code; ok = false; write_failed(); break;
			}
#endif
			if(fwrite(buffer, 1, n, out) != n) { ok = false; write_failed(); break; }
			length += n;
			live.p.copied_bytes += n;
			live.p.read_bytes += n;
			progress_tick();
		}
		/* As hash_file: a short read is a failure, never a shorter file. */
		if(ferror(in) || (ok && length != (unsigned long long)source_size)) ok = false;
		int error = ok ? 0 : errno;
		if(fclose(in) && ok) { ok = false; error = errno; }
		if(!sync_close(out) && ok) { ok = false; error = errno; write_failed(); }
		free(buffer);
		hex_digest(&sha, before);
		phase_enter(phase);
		if(!ok) { errno = error ? error : EIO; return false; }
#ifndef PLATFORM_WII
		if(corrupt_copy > 0 && --corrupt_copy == 0) {
			FILE* bad = fopen(dest, "r+b");
			if(bad) { int ch = fgetc(bad); fseek(bad, 0, SEEK_SET); fputc(ch ^ 0xFF, bad); fclose(bad); }
		}
#endif
		if(!boundary() || !hash_file(dest, after, &copied, STORAGE_READ_READBACK)
		   || copied != length || strcmp(before, after)) return false;
		/* Detect source changes during copying as well. PC only: at console
		 * startup nothing else can write the card (no worker exists yet), so
		 * the console build has no such pass (source_recheck is false there). */
		if(source_recheck) {
			char again[65]; unsigned long long again_length;
			if(!hash_file(source, again, &again_length, STORAGE_READ_RECHECK)
			   || again_length != length || strcmp(before, again)) return false;
		}
#ifndef PLATFORM_WII
		/* Test hook: the card holds something else than the read-back saw. */
		if(corrupt_stage > 0 && --corrupt_stage == 0) {
			FILE* bad = fopen(dest, "r+b");
			if(bad) { int ch = fgetc(bad); fseek(bad, 0, SEEK_SET); fputc(ch ^ 0xFF, bad); fclose(bad); }
		}
#endif
	}
	return fprintf(inventory, "F %llu %s %s\n", length, before, relative) >= 0;
}
static int names_cmp(const void* a, const void* b) { return strcmp(*(char**)a, *(char**)b); }
/* Sorted, complete recursive inventory. Reject links/special files and refuse
 * paths beyond the engine budget; no shortened copy can publish. */
/* MIGRATESPEED: three uses of the one walk.
 * - sizes: names and sizes only ("S <size> <path>"); no file is opened.
 * - dest == NULL: every file hashed once ("F <size> <sha256> <path>").
 * - dest: the copy. Each old file is read ONCE: the bytes written are the
 *   bytes hashed. The new file is then read back and must have the same
 *   length and SHA-256. That read-back can be answered from libfat's sector
 *   cache for a file just written, so it is NOT the last word: object() walks
 *   the whole staged copy once more after every file is written and closed
 *   (r2, Sol R210), through a view of the card no cache can answer
 *   (MIGRATE-CACHE-FIX, card_inventory()), and nothing publishes unless that
 *   record is equal too. */
static bool tree(const char* source, const char* dest, const char* relative,
	FILE* inventory, unsigned depth, const char* published, bool sizes) {
	if(depth > 64) { errno = EOVERFLOW; return false; }
	struct stat st; if(!info(source, &st)) return false;
	if(S_ISDIR(st.st_mode)) {
		if(dest && !mkdir_one(dest)) return write_failed();
		if(fprintf(inventory, "D %s\n", relative) < 0) return false;
		DIR* dir = opendir(source); if(!dir) return false;
		char** names = NULL; size_t count = 0; struct dirent* e; bool ok = true;
		errno = 0;
		while((e = readdir(dir))) {
			if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			if(!storage_relative_path(e->d_name) || strchr(e->d_name, '/')) { ok = false; break; }
			char** grown = realloc(names, (count + 1) * sizeof(*names));
			if(!grown) { ok = false; break; } names = grown;
			names[count] = strdup(e->d_name);
			if(!names[count]) { ok = false; break; } count++;
			errno = 0;
		}
		if(errno) ok = false;
		closedir(dir);
		if(count > 1) qsort(names, count, sizeof(*names), names_cmp);
		/* Keep recursive directory frames small on the Wii main stack. */
		char* paths = malloc(4 * MPATH);
		if(!paths) ok = false;
		for(size_t i = 0; ok && i < count; i++) {
			char* a = paths;
			char* b = paths + MPATH;
			char* rel = paths + 2 * MPATH;
			char* final = paths + 3 * MPATH;
			ok = join(a, source, names[i]) && (!dest || join(b, dest, names[i]));
			/* Staging is shorter than some final world names. Check the
			 * published filename too, including every opaque sidecar. */
			ok = ok && (!published || join(final, published, names[i]));
			if(*relative) ok = ok && join(rel, relative, names[i]);
			else { snprintf(rel, MPATH, "%s", names[i]); }
			if(ok) ok = tree(a, dest ? b : NULL, rel, inventory, depth + 1,
				published ? final : NULL, sizes);
		}
		for(size_t i = 0; i < count; i++) free(names[i]);
		free(names);
		free(paths);
		return ok;
	}
	if(!S_ISREG(st.st_mode)) return false;
	if(sizes) return st.st_size >= 0 && fprintf(inventory, "S %llu %s\n",
		(unsigned long long)st.st_size, relative) >= 0;
	return tree_file(source, dest, relative, inventory, st.st_size);
}
enum { HASHED, SIZES };
static bool inventory(const char* source, const char* dest, const char* record,
	const char* published, int mode) {
	FILE* f = fopen(record, "wb"); if(!f) return write_failed();
	bool ok = tree(source, dest, "", f, 0, published, mode == SIZES);
	int first_error = ok ? 0 : errno;
	if(!sync_close(f) && ok) { ok = false; write_failed(); }
	if(first_error) errno = first_error;
	return ok;
}
static bool equal_files(const char* a, const char* b) {
	char x[65], y[65]; unsigned long long nx, ny;
	return hash_file(a, x, &nx, STORAGE_READ_RECORD) && hash_file(b, y, &ny, STORAGE_READ_RECORD)
		&& nx == ny && !strcmp(x, y);
}
static bool append_inventory(FILE* receipt, const char* path) {
	FILE* inv = fopen(path, "rb"); if(!inv) return false;
	char line[1024]; bool ok = true;
	while(fgets(line, sizeof(line), inv)) if(fputs(line, receipt) == EOF) ok = false;
	if(ferror(inv)) ok = false;
	if(fclose(inv)) ok = false;
	return ok;
}
static bool default_config(const char* path) {
	/* Exact 0.1.x config_wii.json bytes, plus the 0.1.0 release packager's
	 * json.dumps(indent=4) config.json. Include LF and CRLF copies; never
	 * infer an untouched default from a subset of its settings. Source commits
	 * and packager recipe: tests/fixtures/storage_migration/README.md. */
	static const char* const hashes[] = {
		"ac64229d177f0eb9161e4facd82f18d36f2aab66c4f6b11bda076404488904a6",
		"8fe767da9126b1fcfb35aa260c7e0366effa141f1891c47106dae249d7f3cfc2",
		"ec1884325753d1732d6f3981b77bfc9f35ca2a2dbe8ce7d0b8f3d5e13e4d4a33",
		"08e552c284d93d6334bef24c58f60f779f9c08a030af6f57b683bb4dbcc186e7",
		"ff7855a129c6fb937a1b14b900c746602cff4de6dbbe6656f958c97db0984220",
		"cf9ea78509f629799947336e2708d836a3d9b43c76a9f88ea39f47e50623612c",
		"166c2e89f524f0fffb53adb3e9aa38e274a090470f1dd8d462a8831f03970cda",
		"b214ba35b188794e9d5f4148c7ac5bf5a9e236fb58224b55d59e162e4ae8b0af",
	};
	char hash[65]; unsigned long long size;
	if(!hash_file(path, hash, &size, STORAGE_READ_HASH)) return false;
	for(unsigned i = 0; i < sizeof(hashes)/sizeof(hashes[0]); i++)
		if(!strcmp(hash, hashes[i])) return true;
	return false;
}
/* UPGFIX P2a: is this inventory (every file's size and SHA-256) exactly a
 * tutorial world as a public release shipped it? Only then is a second copy
 * known to hold no play and safe to leave in its old folder. LastPlayed is not
 * used for this. Hashes are the SHA-256 of the inventory text of
 * saves/CaveWii Tutorial (0.1.0, faad2a0) and saves/CavEX Tutorial (0.1.1,
 * 94b8ec6); recipe in tests/fixtures/storage_migration/README.md. */
static bool shipped_world(const char* inventory_file) {
	static const char* const hashes[] = {
		"7d4c1b294a7376d902ea268729e4f6dc65910a60be7f9da6d97665e0af34149d",
		"0b17787e131a58ded1fdcd34d205a4b58d973032b1c494db3e507acce0772f58",
	};
	char hash[65]; unsigned long long size;
	if(!hash_file(inventory_file, hash, &size, STORAGE_READ_RECORD)) return false;
	for(unsigned i = 0; i < sizeof(hashes)/sizeof(hashes[0]); i++)
		if(!strcmp(hash, hashes[i])) return true;
	return shipped_extra && !strcmp(hash, shipped_extra);
}
/* Only transaction-owned attempt-N children of .migration-v1 are reclaimed.
 * Published destinations and legacy originals are outside this namespace.
 * Refuse links/special files rather than follow them during cleanup. */
static bool remove_attempt(const char* path, unsigned depth) {
	/* attempt-N adds one directory above the copier payload root. */
	if(depth > 65) { errno = EOVERFLOW; return false; }
	struct stat st;
	if(!info(path, &st)) return false;
	if(cleanup_error) { errno = cleanup_error; return false; }
	if(S_ISREG(st.st_mode)) return remove(path) == 0;
	if(!S_ISDIR(st.st_mode)) { errno = EINVAL; return false; }
	DIR* dir = opendir(path); if(!dir) return false;
	char* child = malloc(MPATH); bool ok = child != NULL;
	while(ok) {
		errno = 0; struct dirent* e = readdir(dir);
		if(!e) { if(errno) ok = false; break; }
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		ok = storage_relative_path(e->d_name) && !strchr(e->d_name, '/')
			&& join(child, path, e->d_name) && remove_attempt(child, depth + 1);
	}
	int error = ok ? 0 : (errno ? errno : EIO);
	free(child); if(closedir(dir) && !error) error = errno;
	if(error) { errno = error; return false; }
	return rmdir(path) == 0;
}
/* MIGRATESPEED r2 (Sol R210, pre-existing): publication is a rename, and
 * libfat renames by writing the new directory entry and then removing the old
 * one. A power cut between the two leaves BOTH names on one cluster chain:
 * the staged entry under attempt-N and the published copy. Deleting the
 * staged entry would free clusters the published copy still uses (for a
 * folder: delete the published copy's own files). On libfat st_ino is the
 * entry's start cluster, so a staged entry whose st_ino equals that of a
 * published entry of the same type is such a twin: it is left exactly where
 * it is, never unlinked, written down, and cleanup goes on. An empty file has
 * no cluster (st_ino 0) and nothing to protect. Looked at: the entries of
 * saves/, texturepacks/, stats/, home itself and .migration-v1. */
/* r3 (Sol R211): every published name is compared, whatever it is called (a
 * world may be named "attempt-1"); only .migration-v1's own attempt-<digits>
 * folders are not published entries. And a look that FAILS -- the staged
 * entry, a published folder or one of its entries will not stat or list --
 * is never read as "no twin": the staged entry is kept and written down just
 * the same. Only a clean "no entry shares its start cluster" allows removal. */
static char s_twin[MPATH]; static unsigned s_twins;
static bool attempt_name(const char* name) {
	return !strncmp(name, "attempt-", 8) && name[8]
		&& strspn(name + 8, "0123456789") == strlen(name + 8);
}
static bool keep_staged(const char* staged, const char* why) {
	if(!s_twins++) snprintf(s_twin, sizeof(s_twin), "%s", staged);
	fprintf(stderr, "[migration] staged entry kept (%s): %s\n", why, staged);
	return true;
}
static bool published_twin(const char* staged, const char* home) {
	struct stat st;
	if(!info(staged, &st)) return keep_staged(staged, "it could not be looked at");
	bool forced = false;
#ifndef PLATFORM_WII
	forced = alias_stage && strstr(staged, alias_stage);
#endif
	if(!st.st_ino && !forced) return false;
	static const char* const folders[] = {"saves", "texturepacks", "stats", "", ".migration-v1"};
	bool twin = false, unsure = false;
	char* other = malloc(MPATH);
	if(!other) return keep_staged(staged, "out of memory while checking");
	for(unsigned i = 0; !twin && !unsure && i < 5; i++) {
		char folder[MPATH];
		if(!join(folder, home, folders[i])) { unsure = true; break; }
		if(!exists(folder)) continue; /* cleanly absent: nothing published there */
		DIR* dir = opendir(folder);
		if(!dir) { unsure = true; break; }
		for(;;) {
			errno = 0; struct dirent* e = readdir(dir);
			if(!e) { if(errno) unsure = true; break; }
			struct stat o;
			if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")
			   || (i == 4 && attempt_name(e->d_name))) continue;
			if(!join(other, folder, e->d_name) || !info(other, &o)) { unsure = true; break; }
			if((o.st_mode & S_IFMT) != (st.st_mode & S_IFMT)) continue;
			twin = st.st_ino && o.st_ino == st.st_ino;
#ifndef PLATFORM_WII
			if(forced) twin = strstr(other, alias_dest) != NULL;
#endif
			if(twin) break;
		}
		closedir(dir);
	}
	free(other);
	if(twin) return keep_staged(staged, "it shares its clusters with a published copy");
	if(unsure) return keep_staged(staged, "the published folders could not all be looked at");
	return false;
}
/* One attempt-N: every entry in it is removed unless it is (or may be) a
 * published twin; the folder itself goes only when nothing was kept. An
 * attempt that will not stat or list is kept whole. */
static bool clean_attempt(const char* attempt, const char* home) {
	struct stat st;
	if(cleanup_error) { errno = cleanup_error; return false; }
	if(!info(attempt, &st)) return keep_staged(attempt, "it could not be looked at");
	if(!S_ISDIR(st.st_mode)) return published_twin(attempt, home) || remove_attempt(attempt, 0);
	DIR* dir = opendir(attempt);
	if(!dir) return keep_staged(attempt, "it could not be listed");
	char* child = malloc(MPATH); bool ok = child != NULL, kept = false;
	while(ok) {
		errno = 0; struct dirent* e = readdir(dir);
		if(!e) { if(errno) kept = keep_staged(attempt, "it could not be listed"); break; }
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		if(!storage_relative_path(e->d_name) || strchr(e->d_name, '/') || !join(child, attempt, e->d_name)) {
			kept = keep_staged(attempt, "an entry name could not be used"); continue;
		}
		if(published_twin(child, home)) { kept = true; continue; }
		ok = remove_attempt(child, 1);
	}
	int error = ok ? 0 : (errno ? errno : EIO);
	free(child); if(closedir(dir) && !error) error = errno;
	if(error) { errno = error; return false; }
	return kept || rmdir(attempt) == 0;
}
static bool clean_attempts(const char* meta, const char* home) {
	DIR* dir = opendir(meta); if(!dir) return false;
	bool ok = true;
	while(ok) {
		errno = 0; struct dirent* e = readdir(dir);
		if(!e) { if(errno) ok = false; break; }
		if(!attempt_name(e->d_name)) continue;
		char path[MPATH];
		ok = join(path, meta, e->d_name) && clean_attempt(path, home);
	}
	int error = ok ? 0 : (errno ? errno : EIO);
	if(closedir(dir) && !error) error = errno;
	if(error) { errno = error; return false; }
	return true;
}
#ifndef PLATFORM_WII
/* Sol R207 test hook: the next publication whose destination contains this
 * text fails with `error`, as a full card or a refused rename does (not a
 * power cut: the run goes on). */
static const char* publish_error_part;
static int publish_error_code;
void storage_migrate_test_publish_error(const char* destination_part, int error) {
	publish_error_part = destination_part; publish_error_code = error;
}
#endif
static bool publish_now(const char* source, const char* destination);
static bool publish(const char* source, const char* destination) {
	int phase = phase_enter(STORAGE_MS_PUBLISH);
	bool ok = publish_now(source, destination);
	int error = errno;
	phase_enter(phase);
	errno = error;
	return ok;
}
static bool publish_now(const char* source, const char* destination) {
#ifndef PLATFORM_WII
	if(publish_error_part && strstr(destination, publish_error_part)) {
		publish_error_part = NULL; errno = publish_error_code; return false;
	}
#endif
#ifdef _WIN32
	/* Same-volume, absent-target publication; never replace a destination. */
	DWORD error;
	for(unsigned attempt = 0;; attempt++) {
		if(MoveFileExA(source, destination, MOVEFILE_WRITE_THROUGH)) return true;
		error = GetLastError();
		/* Windows readers/scanners can briefly deny directory renames after
		 * readback closes. Bound the host-only sharing wait to one second;
		 * persistent denial remains an explicit, retryable migration error. */
		if(attempt == 20 || (error != ERROR_ACCESS_DENIED
		   && error != ERROR_SHARING_VIOLATION)) break;
		Sleep(50);
	}
	errno = error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ? EEXIST : EACCES;
	fprintf(stderr, "[migration] publish failed: win32=%lu %s -> %s\n",
		(unsigned long)error, source, destination);
	return false;
#else
	return rename(source, destination) == 0;
#endif
}
static bool replace_file(const char* source, const char* destination, const char* backup) {
#ifdef _WIN32
	DWORD error;
	for(unsigned attempt = 0;; attempt++) {
		if(MoveFileExA(source, destination,
			   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			return true;
		error = GetLastError();
		if(attempt == 20 || (error != ERROR_ACCESS_DENIED
		   && error != ERROR_SHARING_VIOLATION)) break;
		Sleep(50);
	}
	errno = EACCES;
	(void)backup;
	return false;
#else
	if(rename(source, destination) == 0) return true;
	/* libfat's rename() cannot replace an existing destination (EEXIST).
	 * Rotate the existing file to a sibling backup first so a power cut
	 * never leaves both absent; startup recovers from the backup. */
	if(!backup || !exists(destination)) return false;
	if(exists(backup) && remove(backup) != 0) return false;
	if(rename(destination, backup) != 0) return false;
	if(rename(source, destination) == 0) {
		(void)remove(backup);
		return true;
	}
	int error = errno;
	(void)rename(backup, destination);
	errno = error;
	return false;
#endif
}
/* One-time acknowledgements, one small file each under .migration-v1:
 * notice-seen (copied/conflict note) and left-seen (worlds-not-moved note)
 * for complete.txt, and their -late twins for complete-other.txt. */
#define ACK_TEXT "ReCrafted migration notice 1\n"
static bool ack_path(char out[MPATH], const char* home, const char* name, const char* suffix) {
	int n = snprintf(out, MPATH, "%s/.migration-v1/%s.%s", home, name, suffix);
	if(n < 0 || n >= MPATH) { errno = ENAMETOOLONG; return false; }
	return true;
}
static bool ack_seen(const char* home, const char* name) {
	char path[MPATH]; size_t length;
	if(!ack_path(path, home, name, "txt")) return false;
	char* text = read_meta(path, &length);
	bool seen = text && length == strlen(ACK_TEXT) && !strcmp(text, ACK_TEXT);
	free(text); return seen;
}
static bool ack_write(const char* home, const char* name) {
	char temp[MPATH], final[MPATH];
	if(ack_seen(home, name)) return true;
	if(!ack_path(temp, home, name, "tmp") || !ack_path(final, home, name, "txt")) return false;
	FILE* f = fopen(temp, "wb"); if(!f) return false;
	bool ok = fputs(ACK_TEXT, f) != EOF;
	if(!sync_close(f)) ok = false;
	return ok && publish(temp, final);
}
/* The late receipt's twin is written only once that receipt exists. */
static bool ack_both(const char* home, const char* name, const char* late) {
	char path[MPATH];
	return ack_write(home, name) && (!join(path, home, ".migration-v1/complete-other.txt")
		|| !exists(path) || ack_write(home, late));
}
bool storage_migration_notice_shown(const char* home) {
	return ack_both(home, "notice-seen", "notice-seen-late");
}
bool storage_migration_left_shown(const char* home) {
	return ack_both(home, "left-seen", "left-seen-late");
}
struct left_worlds {
	unsigned worlds, folders; /* folders: 1, or 2 for "more than one" */
	char first[sizeof(((struct storage_migration*)0)->left_folder)];
};
/* Counts one left-behind world and notes its old folder:
 * "sd://saves/World" -> "sd:/saves". */
static void left_add(struct left_worlds* left, const char* source) {
	char folder[sizeof(left->first)]; size_t n = 0;
	const char* end = strrchr(source, '/');
	if(!end) end = source + strlen(source);
	for(const char* p = source; p < end && n + 1 < sizeof(folder); p++) {
		if(*p == '/' && n && folder[n - 1] == '/') continue;
		folder[n++] = *p;
	}
	folder[n] = 0;
	if(!left->worlds++) { memcpy(left->first, folder, sizeof(folder)); left->folders = 1; }
	else if(strcmp(folder, left->first)) left->folders = 2;
}
bool storage_migration_left_text(const struct storage_migration* result,
	char* line1, size_t size1, char* line2, size_t size2) {
	if(size1) *line1 = 0;
	if(size2) *line2 = 0;
	if(!result->left_pending || !result->worlds_left) return false;
	bool one = result->worlds_left == 1;
	snprintf(line1, size1, STORAGE_LEFT_NOTE_COUNT, result->worlds_left,
		one ? STORAGE_LEFT_NOTE_WAS : STORAGE_LEFT_NOTE_WERE);
	snprintf(line2, size2, STORAGE_LEFT_NOTE_WHERE, one ? STORAGE_LEFT_NOTE_IT : STORAGE_LEFT_NOTE_THEY,
		result->left_folder, result->left_folders > 1 ? STORAGE_LEFT_NOTE_MORE : "");
	return true;
}
/* Receipts inventory whole worlds and may exceed the metadata-parser limit.
 * Read them as a bounded stream, never as one capped allocation. */
struct receipt_facts {
	bool contains_data, scanned_other;
	bool choice_deferred; /* SNDSTICK r4: a "deferred pack-choice" line */
	unsigned conflicts;
	struct left_worlds left;
};
static bool read_receipt(const char* path, const char* other, struct receipt_facts* facts) {
	bool* contains_data = &facts->contains_data; unsigned* conflicts = &facts->conflicts;
	memset(facts, 0, sizeof(*facts));
	struct stat st;
	if(!info(path, &st)) return false;
	if(!S_ISREG(st.st_mode)) { errno = EINVAL; return false; }
	FILE* f = fopen(path, "rb"); if(!f) return false;
	char line[1536];
	bool ok = fgets(line, sizeof(line), f)
		&& !strcmp(line, "ReCrafted migration 1\n");
	bool summary = false;
	*contains_data = false;
	*conflicts = 0;
	while(ok && fgets(line, sizeof(line), f)) {
		size_t length = strlen(line);
		if(!length || line[length - 1] != '\n') { ok = false; break; }
		if(!strncmp(line, "copied ", 7) || !strncmp(line, "identical ", 10)) *contains_data = true;
		if(!strncmp(line, "deferred pack-choice ", 21)) facts->choice_deferred = true;
		if(!strncmp(line, "not-moved world ", 16)) {
			line[length - 1] = 0; left_add(&facts->left, line + 16); line[length - 1] = '\n';
		}
		if(other && !strncmp(line, "scanned-other ", 14) && strlen(other) == length - 15
		   && !strncmp(line + 14, other, length - 15)) facts->scanned_other = true;
		summary = false;
		if(!strncmp(line, "summary copied=", 15)) {
			const char* p = line + 15; unsigned value;
			if(stats_number(&p, &value) && !strncmp(p, " conflicts=", 11)) {
				p += 11;
				if(stats_number(&p, &value) && !strncmp(p, " excluded=", 10)) {
					*conflicts = value;
					p += 10;
					summary = stats_number(&p, &value) && !strcmp(p, "\n");
				}
			}
		}
	}
	int error = ferror(f) ? (errno ? errno : EIO) : 0;
	if(fclose(f) && !error) error = errno ? errno : EIO;
	if(error) { errno = error; return false; }
	if(!ok || !summary) { errno = EINVAL; return false; }
	return true;
}
struct migration_item {
	char source[MPATH], relative[MPATH];
	enum object_kind kind;
	struct migration_item* next;
	/* Worlds only (resolve_worlds). A world name found in several old places
	 * keeps `relative` for the copy played last; every other copy becomes an
	 * "other copy" published beside it, and `canonical` is the name they
	 * share. */
	bool world_owned, grouped, other_copy;
	bool from_other; /* found on the other storage device */
	bool unread;     /* level.dat was there but could not be read (P1) */
	bool selected;   /* SNDSTICK r3: a pack an old config selected */
	uint64_t space_need; /* r2: not moved for space / a failed write; bytes it needs (0 = moved or not tried) */
	int64_t last_played, newest;
	uint64_t bytes;
	char canonical[MPATH];
	/* Stats only (resolve_stats). A profile file found in several old places:
	 * the newest valid one is published; each other valid one is a
	 * `stats_loser` that stays where it is, and `stats_winner` is the one it
	 * lost to. */
	bool stats_loser;
	bool stats_chosen;   /* the one valid file of its name that may publish */
	bool stats_failed;   /* on the chosen file (or a lone one): its publication failed, nothing of the name moves */
	unsigned char stats_bad; /* with a valid rival only: STATS_INVALID, or STATS_UNREADABLE on this start */
	struct stats_file_facts stats;
	struct migration_item* stats_winner;
};
struct migration_ctx {
	const char* root; /* SNDSTICK r4: names the device old pack values are checked against */
	bool choice_deferred; /* the config candidate being rewritten dropped an other-device choice */
	const char* home; const char* tx; FILE* receipt; FILE* progress;
	struct storage_migration* result;
	struct migration_item *items, *tail;
	unsigned count;
	struct left_worlds left; /* this pass only */
	bool from_other;     /* scan() is reading the other device */
	bool other_deferred; /* something there could not be read: look again next start */
	bool free_known; uint64_t free_left; /* r2: free bytes in home, counted down as items publish */
	int folder_error[2]; /* r3: errno when home's saves/ [0] or texturepacks/ [1] could not be made */
};
static bool enqueue(struct migration_ctx* c, enum object_kind kind,
	const char* source, const char* relative) {
	struct migration_item* item = calloc(1, sizeof(*item));
	if(!item) return false;
	snprintf(item->source, sizeof(item->source), "%s", source);
	snprintf(item->relative, sizeof(item->relative), "%s", relative);
	item->kind = kind;
	item->from_other = c->from_other;
	if(c->tail) c->tail->next = item;
	else c->items = item;
	c->tail = item; c->count++;
	return true;
}
/* Metadata only: no extra file-content/hash pass to obtain the byte total. */
static int64_t measure_newest; /* newest file time seen by measure_item */
static bool measure_item(const char* path, unsigned depth) {
	if(depth > 64) { errno = EOVERFLOW; return false; }
	struct stat st; if(!info(path, &st)) return false;
	progress_tick();
	if(S_ISREG(st.st_mode)) {
		if(st.st_size < 0 || UINT64_MAX - live.p.total_bytes < (uint64_t)st.st_size) {
			errno = EOVERFLOW; return false;
		}
		live.p.total_bytes += (uint64_t)st.st_size;
		if((int64_t)st.st_mtime > measure_newest) measure_newest = (int64_t)st.st_mtime;
		return true;
	}
	if(!S_ISDIR(st.st_mode)) return false;
	DIR* dir = opendir(path); if(!dir) return false;
	char* child = malloc(MPATH); bool ok = child != NULL;
	while(ok) {
		errno = 0; struct dirent* e = readdir(dir);
		if(!e) { if(errno) ok = false; break; }
		if(!strcmp(e->d_name,".") || !strcmp(e->d_name,"..")) continue;
		ok = join(child,path,e->d_name) && measure_item(child,depth+1);
	}
	int saved = errno;
	free(child); closedir(dir); errno = saved;
	return ok;
}

/* Which copy did the player really play? In this order:
 * 1. level.dat LastPlayed. 0.1.0 and 0.1.1 write the wall clock into it at
 *    every level save and ship the tutorial with 0, so a played copy always
 *    beats an untouched one, even on a console whose clock was never set.
 * 2. Newest file time in the folder (FAT stamps every region write).
 * 3. Total bytes (play only ever adds chunks).
 * 4. Scan order (boot device first), which only decides exact ties.
 * A wrong pick cannot lose progress: the other played copy is published
 * beside the winner, and no original is ever changed. */
static bool world_better(const struct migration_item* a, const struct migration_item* b) {
	if(a->last_played != b->last_played) return a->last_played > b->last_played;
	if(a->newest != b->newest) return a->newest > b->newest;
	return a->bytes > b->bytes;
}
static bool resolve_worlds(struct migration_ctx* c, bool late) {
	for(struct migration_item* item = c->items; item; item = item->next) {
		if(item->kind != WORLD) continue;
		item->world_owned = owned_world(item->source, true, &item->last_played);
		item->unread = !item->world_owned && meta_failed;
		if(!item->world_owned) continue;
		/* Newest file time and total bytes (metadata only) rank two copies
		 * whose LastPlayed ties. A failed walk ranks as zero; it never stops
		 * the move (the verified copy reports real read errors). No item is
		 * current yet, so the progress observer stays silent. */
		live.p.total_bytes = 0; measure_newest = 0;
		if(measure_item(item->source, 0)) {
			item->newest = measure_newest; item->bytes = live.p.total_bytes;
		}
		live.p.total_bytes = 0;
	}
	for(struct migration_item* first = c->items; first; first = first->next) {
		if(first->kind != WORLD || !first->world_owned || first->grouped) continue;
		/* A late device never renames or replaces a world already in home. */
		char canonical[MPATH]; bool taken = false; unsigned place = 0;
		if(late) {
			if(!join(canonical, c->home, first->relative)) return false;
			taken = exists(canonical);
		}
		snprintf(canonical, sizeof(canonical), "%s", first->relative);
		for(;;) {
			struct migration_item* pick = NULL;
			for(struct migration_item* b = first; b; b = b->next)
				if(b->kind == WORLD && b->world_owned && !b->grouped
				   /* FAT folds ASCII case: "World" and "world" are one folder. */
				   && !strcasecmp(first->relative, b->relative)
				   && (!pick || world_better(b, pick))) pick = b;
			if(!pick) break;
			pick->grouped = true;
			if(!place++ && !taken) {
				snprintf(canonical, sizeof(canonical), "%s", pick->relative);
				continue;
			}
			pick->other_copy = true;
			memcpy(pick->canonical, canonical, MPATH);
		}
	}
	return true;
}
/* Interpret legacy spellings only; never open their configured locations.
 * The inventory/copy pass has already populated verified objects under home. */
/* STATSNEWEST (maintainer ruling 11-17 "newest copy wins"; real Wii B69: the
 * thin root stats won over the played apps/CavEX stats because root is
 * scanned first). Every old place is read BEFORE anything is published, and
 * for each profile file name one valid file wins whole:
 * 1. the newest by its own `saved` value;
 * 2. equal: the one with more progress (sum of counters and achievements);
 * 3. still equal: the first place scanned.
 * A file the validity check refuses never takes part, so it never wins over
 * a valid one. Counters are never merged (Beta: one profile file). The other
 * files are only read; they stay in their old place. Stats already in the
 * new home are not touched by this: the destination still wins (object()).
 * Lead ruling (r2): a stats file must never stop the move (worlds and packs
 * ride on it). A file that is invalid, or there but unreadable on this start,
 * never wins: it is excluded as before, its receipt row says why, and it
 * stays untouched -- even if it would read again a moment later. When no
 * valid file of that name exists, nothing here changes how it is handled. */
static bool stats_better(const struct migration_item* a, const struct migration_item* b) {
	if(a->stats.saved != b->stats.saved) return a->stats.saved > b->stats.saved;
	return a->stats.progress > b->stats.progress;
}
static const char* base_name(const char* path);
static void resolve_stats(struct migration_ctx* c) {
	for(struct migration_item* first = c->items; first; first = first->next) {
		if(first->kind != STATS || first->grouped) continue;
		struct migration_item* pick = NULL;
		for(struct migration_item* b = first; b; b = b->next) {
			/* FAT folds ASCII case, as for world names. */
			if(b->kind != STATS || b->grouped || strcasecmp(first->relative, b->relative)) continue;
			b->grouped = true;
			b->stats_loser = true;
			int verdict = stats_check(b->source, &b->stats);
			if(verdict != STATS_VALID) {
				b->stats_bad = (unsigned char)verdict;
				continue;
			}
			if(!pick || stats_better(b, pick)) pick = b;
		}
		for(struct migration_item* b = first; b; b = b->next)
			if(b->kind == STATS && b->stats_loser && !b->stats_winner) {
				/* No valid file of this name: every one is handled as before. */
				/* No valid copy: each keeps its own verdict and never publishes
				 * later, even if it would read at the recheck (Sol R207). */
				if(!pick) b->stats_loser = false;
				else if(b == pick) { b->stats_loser = false; b->stats_chosen = true; }
				else b->stats_winner = pick;
			}
	}
}
static const char* stats_bad_text(unsigned char bad) {
	return bad == STATS_UNREADABLE ? "unreadable" : bad == STATS_TOO_LARGE ? "invalid: too large" : "invalid";
}
/* The reason a valid stats file was not the one published, for the receipt. */
static bool stats_reason(struct migration_ctx* c, const struct migration_item* item) {
	const struct migration_item* w = item->stats_winner;
	if(!item->stats_loser || !w) return true;
	if(item->stats_bad)
		return fprintf(c->receipt, "stats not chosen %s: %s (chosen: %s saved=%u)\n", item->source,
			stats_bad_text(item->stats_bad), w->source, w->stats.saved) >= 0;
	if(item->stats.saved != w->stats.saved)
		return fprintf(c->receipt, "stats not chosen %s: older saved=%u (newest: %s saved=%u)\n",
			item->source, item->stats.saved, w->source, w->stats.saved) >= 0;
	if(item->stats.progress != w->stats.progress)
		return fprintf(c->receipt, "stats not chosen %s: same saved=%u, less progress %llu (most: %s progress %llu)\n",
			item->source, item->stats.saved, (unsigned long long)item->stats.progress,
			w->source, (unsigned long long)w->stats.progress) >= 0;
	return fprintf(c->receipt, "stats not chosen %s: same saved=%u and progress, scanned later (first: %s)\n",
		item->source, item->stats.saved, w->source) >= 0;
}
/* Maintainer ruling "Simplify" (STATSNEWEST r4): no stats problem of any
 * kind fails the migration. When the chosen file (or anything else of one
 * stats NAME) fails while it is checked, copied or published, nothing of
 * that name is published on this start -- never an older file -- the receipt
 * says "stats not moved <name>: <reason>", every old file stays where it
 * was, and worlds, packs, config and the receipt go on. There is no retry
 * after complete.txt: the old files are kept, never deleted. The group's
 * chosen file carries the flag. */
static struct migration_item* stats_head(struct migration_item* item) {
	return item->stats_winner ? item->stats_winner : item;
}
static const char* base_name(const char* path) {
	const char* base = strrchr(path, '/'); return base ? base + 1 : path;
}
static bool stats_not_moved(struct migration_ctx* c, struct migration_item* item, int error) {
	const char* name = base_name(item->source);
	char path[MPATH];
	/* A leftover private copy is reclaimed with the attempt next start. */
	if(join(path, c->tx, name) && exists(path)) remove_attempt(path, 0);
	stats_head(item)->stats_failed = true;
	return fprintf(c->receipt, "stats not moved %s: %s could not be checked, copied or published (errno=%d)\n",
		name, item->source, error) >= 0;
}
static const char* migrated_relative(const char* raw, const char* home) {
	if(!raw || !*raw) return NULL;
	size_t n = strlen(home);
	if(!strncmp(raw, home, n) && raw[n] == '/') raw += n + 1;
	else if(!strncmp(raw, "sd:/", 4) || !strncmp(raw, "usb:/", 5)) {
		raw += raw[0] == 's' ? 4 : 5;
		const char* apps[] = {"apps/CavEX/", "apps/CaveWii_v2/", "apps/cavex-recrafted/"};
		for(unsigned i = 0; i < 3; i++) {
			n = strlen(apps[i]);
			if(!strncmp(raw, apps[i], n)) { raw += n; break; }
		}
		/* Only migrated categories have an equivalent destination. */
		if(strcmp(raw, "saves") && strncmp(raw, "saves/", 6)
		   && strncmp(raw, "texturepacks/", 13)) return NULL;
	}
	return storage_relative_path(raw) ? raw : NULL;
}
static bool rewrite_config(struct migration_ctx* c, const char* stage) {
	JSON_Value* v = read_json(stage); if(!v) return false;
	JSON_Object* o = json_object(v);
	const char* keys[] = {"paths.worlds", "paths.texturepack", "paths.audiopack"};
	bool ok = true, changed = false;
	c->choice_deferred = false;
	for(unsigned i = 0; ok && i < 3; i++) {
		if(!json_object_dotget_value(o, keys[i])) continue;
		const char* raw = json_object_dotget_string(o, keys[i]);
		const char* relative;
		char path[MPATH];
		/* SNDSTICK r4, pack keys only (old worlds on the other device are
		 * moved by the device scan, so paths.worlds keeps its rule):
		 * - a choice on the OTHER device is never answered by a same-name
		 *   folder here; it falls back and the player is told once;
		 * - a legacy pack spelling resolves through the source -> destination
		 *   table of this run, never by folder name. */
		if(i && raw && foreign_device(c->root, raw)) {
			relative = NULL; c->choice_deferred = true;
		} else if(i && selected_source(c->root, raw, path)) {
			relative = selected_dest(path);
			if(relative && !*relative) relative = NULL;
		} else relative = migrated_relative(raw, c->home);
		const char* fallback = i == 0 ? "saves" : i == 1 ? "assets"
			: json_object_dotget_string(o, "paths.texturepack");
		if(!fallback) fallback = "assets";
		/* assets is the shipped default; all other choices must already be
		 * directories inside home, never unverified data outside it. */
		if(!relative || (strcmp(relative, "assets") && strcmp(relative, "saves")
		   && (!join(path, c->home, relative) || !directory(path)))) relative = fallback;
		if(raw && !strcmp(raw, relative)) continue;
		/* Hash the original value so even an oversized/control-character path
		 * has one complete receipt line; the source JSON remains untouched. */
		bi_sha256 sha; char digest[65];
		bi_sha256_init(&sha);
		if(raw) bi_sha256_update(&sha, raw, strlen(raw));
		hex_digest(&sha, digest);
		ok = fprintf(c->receipt, "rewrite %s old_bytes=%zu old_sha256=%s -> '%s' (config candidate)\n",
			keys[i], raw ? strlen(raw) : 0, digest, relative) >= 0;
		if(ok) ok = json_object_dotset_string(o, keys[i], relative) == JSONSuccess;
		changed = true;
	}
	if(ok && changed) {
		char* bytes = json_serialize_to_string_pretty(v);
		FILE* f = bytes ? fopen(stage, "wb") : NULL;
		ok = f && fwrite(bytes, 1, strlen(bytes), f) == strlen(bytes);
		if(f && !sync_close(f)) ok = false;
		json_free_serialized_string(bytes);
		if(ok) ok = boundary();
	}
	json_value_free(v); return ok;
}
/* A folder a player would call a world, whatever state its level.dat is in. */
static bool world_folder(const char* source) {
	char path[MPATH];
	if(!directory(source)) return false;
	const char* marks[] = {"level.dat", "level.dat_old", "region"};
	for(unsigned i = 0; i < 3; i++)
		if(join(path, source, marks[i]) && exists(path)) return true;
	return false;
}
/* The world stays where it is, untouched; the receipt row feeds the one-time
 * on-screen note on this and (until answered) every later boot. */
static bool left_behind(struct migration_ctx* c, const char* source) {
	left_add(&c->left, source);
	return fprintf(c->receipt, "not-moved world %s\n", source) >= 0;
}
static bool admitted(const struct migration_item* item, const char* path);
/* MIGRATESPEED r2 (Sol R210): an item the card has no room for, or whose
 * write failed, is not a reason to stop: it stays in its old folder, the
 * receipt says why, and the pass goes on to the next item and the game.
 * Bytes an item needs in home: its files plus 1/8 for cluster rounding and
 * folders, plus 64 KiB. */
#define SPACE_NEED(bytes) ((uint64_t)(bytes) + (uint64_t)(bytes) / 8 + 65536u)
static bool not_moved(struct migration_ctx* c, struct migration_item* item, int error, uint64_t need) {
	item->space_need = need ? need : 1;
	c->result->space_left++;
	bool ok = error == ENOSPC
		? fprintf(c->receipt, "not moved: no space %s (need=%llu free=%llu)\n", item->source,
			(unsigned long long)need, (unsigned long long)(c->free_known ? c->free_left : 0)) >= 0
		: fprintf(c->receipt, "not moved: write failed %s (errno=%d)\n", item->source, error) >= 0;
	/* A world also counts in the one-time on-screen "not moved" note. */
	if(ok && item->kind == WORLD) ok = left_behind(c, item->source);
	return ok;
}
/* .migration-v1/space-wait.txt, the list of worlds and packs still waiting
 * for room: "ReCrafted space wait 1", "free <bytes>" (free space in home when
 * the list was written), "need <bytes>" (the smallest item), then one
 * "item <need> <old folder>" line each. A later start tries them again only
 * when free space is ABOVE that "free" value and at least "need"; otherwise
 * nothing of them is read or copied again. */
static char* s_waiting;
static bool wait_listed(const char* source) {
	size_t n = strlen(source);
	for(const char* p = s_waiting; p && (p = strstr(p, "\nitem ")); p++) {
		const char* q = p + 6;
		while(*q >= '0' && *q <= '9') q++;
		if(*q == ' ' && !strncmp(q + 1, source, n) && q[1 + n] == '\n') return true;
	}
	return false;
}
/* MIGRATESPEED: a manifest pack whose bytes turned out not to be the ones its
 * manifest lists: the same record as any pack that is not ours. */
static bool pack_excluded(struct migration_ctx* c, const char* source) {
	c->result->skipped++;
	return fprintf(c->receipt, "excluded %s\n", source) >= 0;
}
/* Ownership of `path` once its hashed inventory is in hand. Packs: the walk
 * and bounds, then (unless an old config selected it) the manifest proven
 * from that inventory. Everything else: its own check, as before.
 * 1 = ours, 0 = not ours, -1 = could not check (errno). */
static int admitted_with(const struct migration_item* item, const char* path, const char* hashed) {
	if(item->kind != PACK) return owned(item->kind, path);
	if(!selected_pack_safe(path)) return 0;
	return item->selected ? 1 : manifest_proof(path, hashed);
}
/* MIGRATE-CACHE-FIX (maintainer 2026-11-28 "3.  Fix"): the last check
 * before anything publishes must read the CARD, never memory.
 *
 * Why the ordinary path cannot: libfat here is libdvm 2.1.0 (FatFs on a
 * 4 x 64-sector write-back page cache per device, dvm_cache.c). A sector that
 * sits in a page is read from memory; partial and unaligned writes sit there
 * until the page is evicted or the file is synced. So the tail of every file,
 * every small file, and the FAT and folder sectors of a copy just written can
 * all be "read back" without the card being asked. No public call drops that
 * cache, and the device cannot be unmounted here (the receipt is open on it).
 *
 * What is done instead: the same card is mounted a second time, under its own
 * name, WITHOUT a cache layer and only ever read. dvmDiscCreate() alone gives
 * a disc whose read_sectors is the driver's readSectors (dvm_disc.c
 * _dvmDiscWrapReadSectors); the FatFs instance on it is new, so its FAT,
 * folder and data sectors all come from the card. The driver's startup() is
 * a no-op when already started (wiisd.c sdio_Startup, usbstorage.c
 * USBStorage_Initialize) and libdvm never calls shutdown(). Everything the
 * main mount wrote for this item was synced before (sync_close -> f_sync ->
 * CTRL_SYNC flushes every dirty page); anything that was not shows up as a
 * difference, which only ever refuses a copy.
 *
 * card_open(): `path` on the mounted device -> the same path on that view.
 * false (errno) = the card's own bytes cannot be read; the caller must not
 * publish. card_close() after every successful open. */
#ifdef PLATFORM_WII
static void card_close(void) {
	int saved = errno;
	if(card_view_mounted) {
		/* With the colon: a name without one makes newlib's FindDevice answer
		 * with the DEFAULT device, and that would unmount the real card. */
		const devoptab_t* view = GetDeviceOpTab(CARD_VIEW ":/");
		if(view && view->name && !strcmp(view->name, CARD_VIEW)) dvmUnmountVolume(CARD_VIEW ":");
		card_view_mounted = false;
	}
	errno = saved;
}
static bool card_open(const char* path, char view[MPATH]) {
	const char* colon = strchr(path, ':');
	size_t n = colon ? (size_t)(colon - path) : 0;
	char device[16];
	if(!n || n > sizeof(device) - 3 || card_view_mounted || GetDeviceOpTab(CARD_VIEW ":/")) {
		errno = ENODEV; return false;
	}
	memcpy(device, path, n); memcpy(device + n, ":/", 3);
	const devoptab_t* mounted = GetDeviceOpTab(device);
	const devoptab_t* sd = GetDeviceOpTab("sd:/");
	const DISC_INTERFACE* iface = NULL;
	/* The rig's pretend-USB device is the SD card under another name (same
	 * deviceData, main.c storage_register_usb_alias). */
	if(mounted && sd && mounted->deviceData == sd->deviceData) iface = &__io_wiisd;
	else if(mounted && n == 3 && !memcmp(path, "usb", 3)) iface = &__io_usbstorage;
	if(!iface) { errno = ENODEV; return false; }
	DvmDisc* disc = dvmDiscCreate(iface); /* no dvmDiscCacheCreate: no cache */
	if(!disc) { errno = EIO; return false; }
	/* r2 (Astra): libdvm 2.1.0 counts the users of a disc and destroys it
	 * when the last one leaves (dvmDiscRemoveUser). A new disc has none.
	 * dvmMountVolume takes one for the volume (_FAT_mount), and when the
	 * device table then has no room (AddDevice fails) it gives that one back
	 * itself (_FAT_umount) -- which, without a user of our own, already
	 * frees the disc. So this function holds its own user from here to the
	 * end of the mount attempt and gives it back exactly once, on every
	 * path; `disc` is never touched after that. Mounted: the volume's user
	 * keeps the disc until card_close(). Not mounted, whichever step failed:
	 * ours was the last, and the disc is destroyed here, once. */
	dvmDiscAddUser(disc);
	/* Collect all vfat partitions (not just index 0: dual-partition USB drives
	 * often have NTFS/WBFS/ESP at index 0 and FAT32 at index 1+). Prefer the
	 * first vfat partition whose mounted cwv:/apps/cavex-recrafted exists, or
	 * fall back to the first mountable vfat partition (or sector 0 when there
	 * is no partition table). */
	DvmPartInfo part[8];
	sec_t vfat_starts[8];
	unsigned vfat_count = 0;
	unsigned count = dvmReadPartitionTable(disc, part, 8, DVM_IDENT_FSTYPE);
	for(unsigned i = 0; i < count && i < 8; i++)
		if(part[i].fstype && !strcmp(part[i].fstype, "vfat"))
			vfat_starts[vfat_count++] = part[i].start_sector;
	bool mounted_view = false;
	if(vfat_count == 0) {
		mounted_view = dvmMountVolume(CARD_VIEW, disc, 0, "vfat");
	} else if(vfat_count == 1) {
		mounted_view = dvmMountVolume(CARD_VIEW, disc, vfat_starts[0], "vfat");
	} else {
		bool have_fallback = false;
		sec_t fallback_start = 0;
		for(unsigned i = 0; i < vfat_count; i++) {
			if(!dvmMountVolume(CARD_VIEW, disc, vfat_starts[i], "vfat"))
				continue;
			if(!have_fallback) {
				have_fallback = true;
				fallback_start = vfat_starts[i];
			}
			if(directory(CARD_VIEW ":/apps/cavex-recrafted")) {
				mounted_view = true;
				break;
			}
			const devoptab_t* probe = GetDeviceOpTab(CARD_VIEW ":/");
			if(probe && probe->name && !strcmp(probe->name, CARD_VIEW))
				dvmUnmountVolume(CARD_VIEW ":");
		}
		if(!mounted_view && have_fallback)
			mounted_view = dvmMountVolume(CARD_VIEW, disc, fallback_start, "vfat");
	}
	dvmDiscRemoveUser(disc);
	if(!mounted_view) { errno = EIO; return false; }
	card_view_mounted = true;
	int length = snprintf(view, MPATH, CARD_VIEW "%s", colon);
	if(length < 0 || length >= MPATH || !GetDeviceOpTab(CARD_VIEW ":/")) {
		card_close(); errno = ENAMETOOLONG; return false;
	}
	return true;
}
#else
/* A PC has no libdvm between this process and its files, and migration has
 * no PC production caller: the default view is the path itself. Tests
 * install a simulated card (storage_migrate_test_card_view). */
static storage_migrate_card_open_fn card_open_hook;
static void (*card_close_hook)(void);
void storage_migrate_test_card_view(storage_migrate_card_open_fn open, void (*close)(void)) {
	card_open_hook = open; card_close_hook = close;
}
static bool card_open(const char* path, char view[MPATH]) {
	if(card_open_hook) return card_open_hook(path, view, MPATH);
	int n = snprintf(view, MPATH, "%s", path);
	if(n < 0 || n >= MPATH) { errno = ENAMETOOLONG; return false; }
	return true;
}
static void card_close(void) {
	int saved = errno;
	if(card_close_hook) card_close_hook();
	errno = saved;
}
#endif
/* The copy stays private (reclaimed with the attempt), the old folder is
 * untouched, and the reason is written where a person will look: the
 * receipt, the log and stderr. Always false, errno = error. */
static bool card_report(struct migration_ctx* c, const char* what, const char* source, const char* why, int error) {
	fprintf(stderr, "[migration] %s %s (%s; old folder kept)\n", what, source, why);
	if(c->progress) {
		fprintf(c->progress, "%s %s (%s; old folder kept)\n", what, source, why);
		fflush(c->progress);
	}
	fprintf(c->receipt, "%s %s (%s; old folder kept)\n", what, source, why);
	errno = error; return false;
}
/* The file or folder `path`, walked and hashed (every byte) as the card
 * holds it, written to the record <tx>/cardcheck or <tx>/<record> and
 * compared with `expected` (the hashed record of the bytes that are meant to
 * be there). True only when the card was read and holds exactly those bytes.
 * Otherwise `what` and the reason are written down (card_report). One routine
 * for all three places a copy becomes, or is taken to be, the one in home:
 * the staged copy, the published copy, and a copy already found in home. */
static bool card_same(struct migration_ctx* c, const char* what, const char* source, const char* path,
	const char* record, const char* expected, const char* unread, const char* differs) {
	char* paths = malloc(2 * MPATH); /* off the Wii main stack, as tree() */
	if(!paths) { errno = ENOMEM; return false; }
	char* view = paths; char* file = paths + MPATH;
	if(!join(file, c->tx, record)) { free(paths); errno = ENAMETOOLONG; return false; }
	if(!card_open(path, view)) {
		int error = errno ? errno : EIO;
		free(paths);
		return card_report(c, what, source, unread, error);
	}
	bool ok = inventory(view, NULL, file, NULL, HASHED);
	int error = ok ? 0 : (errno ? errno : EIO);
	card_close();
	/* The record itself would not write: the caller's no-space / write-failed
	 * path owns that, as for any other write of this item. */
	if(!ok && write_trouble) { free(paths); errno = error; return false; }
	if(!ok) {
		free(paths);
		return card_report(c, what, source, unread, EIO);
	}
	ok = equal_files(expected, file);
	free(paths);
	return ok || card_report(c, what, source, differs, EIO);
}
static bool card_inventory(struct migration_ctx* c, const char* source, const char* stage,
	const char* record, const char* expected) {
	return card_same(c, "not published", source, stage, record, expected,
		"the copy could not be read back from the card itself",
		"the card does not hold the bytes that were written");
}
/* r3 (Astra): a copy already in home under this item's name whose cached
 * read equals the old folder ("identical": this pass's own publication found
 * again after a power cut, or after a start that published it and could not
 * confirm it). The cached read proves nothing about the card, and this branch
 * is the one a retry in the same session reaches. So before the receipt may
 * say identical, every byte of that copy is read through the cache-less view
 * and must equal `expected`. If not: nothing is recorded for the item, no
 * completion receipt on this start, nothing is deleted on either side. */
static bool card_identical(struct migration_ctx* c, const char* source, const char* dest, const char* expected) {
	return card_same(c, "found in home but not confirmed", source, dest, "cardcheck", expected,
		"the copy in home could not be read back from the card itself",
		"the card does not hold the copy in home that the cached read showed");
}
/* r2 (Astra): publication is a rename made through the CACHED mount: a new
 * folder entry, the old one removed. Those sector writes can sit in a cache
 * page, and libdvm drops a page write the card refuses (_dvmDiscCacheFlush
 * returns nothing, CTRL_SYNC always answers OK). So after the rename the card
 * itself is asked, through the cache-less view:
 * - r3: the published name holds the same bytes: the whole published tree is
 *   walked and hashed from the card and compared with `expected`, the hashed
 *   record of the old folder (config: of the rewritten file). Names and sizes
 *   (r2) do not show that the new folder entry still leads to the clusters
 *   that were verified under the private name; the bytes do. This is one
 *   more full read of the item (see the cost note at the call);
 * - the private name is gone.
 * Anything else: the item is NOT counted as copied, no completion receipt is
 * written on this start, the reason is written down, and nothing is undone or
 * deleted -- the old folder is untouched as always. The next look at this
 * item (same session or next start) finds the name in home and must pass
 * card_identical() before it can be recorded. */
static bool card_published(struct migration_ctx* c, const char* source, const char* stage,
	const char* dest, const char* expected) {
	static const char differs[] = "the card does not show the published copy as it was written";
	if(!card_same(c, "published but not confirmed", source, dest, "cardcheck", expected, differs, differs))
		return false;
	char* view = malloc(MPATH); /* off the Wii main stack */
	if(!view) { errno = ENOMEM; return false; }
	const char* why = NULL; int error = EIO;
	if(!card_open(stage, view)) {
		error = errno ? errno : EIO;
		why = "the published copy could not be looked at on the card itself";
	} else {
		/* exists(): a look that fails counts as "still there". */
		bool there = exists(view);
		card_close();
		if(there) why = "the card still shows the private copy after it was published";
	}
	free(view);
	return !why || card_report(c, "published but not confirmed", source, why, error);
}
/* SNDSTICK r4: written only for a config that IS the one in home (published
 * now, or found identical after a power cut). The receipt line keeps the
 * one-time note pending across restarts until it is acknowledged. */
static bool choice_note(struct migration_ctx* c) {
	if(!c->choice_deferred) return true;
	c->result->choice_deferred = true;
	return fputs("deferred pack-choice (other storage device; fallback in use)\n", c->receipt) != EOF;
}
static bool object(struct migration_ctx* c, struct migration_item* item) {
	write_trouble = 0;
	enum object_kind kind = item->kind;
	const char* source = item->source;
	const char* relative = item->relative;
	struct storage_migration* r = c->result;
	live.p.item = strrchr(source, '/');
	live.p.item = live.p.item ? live.p.item + 1 : source;
	live.p.phase = "Checking ownership";
	/* UI card 17, display only. The shipped tutorial is a world too. */
	live.p.kind = kind == CONFIG ? STORAGE_ITEM_SETTINGS : kind == PACK ? STORAGE_ITEM_PACK
		: kind == STATS ? STORAGE_ITEM_STATS : STORAGE_ITEM_WORLD;
	live.p.step = STORAGE_STEP_READY;
	live.p.copied_bytes = live.p.total_bytes = 0;
	live.p.read_bytes = 0;
	progress_tick();
	/* A stats file ruled out before publication stays ruled out for this run. */
	bool mine = !item->stats_bad && admitted(item, source);
	/* The chosen file failing its recheck: nothing of that name publishes on
	 * this start (never an older file); the caller records "stats not moved". */
	if(item->stats_chosen && !mine) { errno = EIO; return false; }
	/* MIGRATESPEED: receipt wording only. The line marks a selected pack that
	 * moves on the old config's choice and not on a manifest; "has a well
	 * formed manifest" is read from the manifest file alone, the pack is not
	 * hashed a second time to choose the wording. */
	if(mine && item->selected && !pack_shape(source)
	   && fprintf(c->receipt, "selected pack %s (old config choice)\n", source) < 0) return false;
	if(kind == WORLD && (item->unread || (!mine && meta_failed))) {
		/* UPGFIX P1: a level.dat that is there but would not read is no verdict.
		 * On the boot device the whole move fails and is retried, as for any
		 * read error. On the other device this world waits: that device is not
		 * written down as looked at, so the next start looks again. */
		if(!item->from_other) { errno = EIO; return false; }
		c->other_deferred = true;
		return fprintf(c->receipt, "deferred world %s (read error)\n", source) >= 0;
	}
	if(!mine) {
		r->skipped++;
		if(fprintf(c->receipt, "excluded %s\n", source) < 0 || !stats_reason(c, item)) return false;
		if(kind == STATS && item->stats_bad && !item->stats_winner
		   && fprintf(c->receipt, "stats not moved %s: %s %s (no valid copy of it)\n",
			strrchr(source, '/') + 1, source, stats_bad_text(item->stats_bad)) < 0) return false;
		return kind != WORLD || !world_folder(source) || left_behind(c, source);
	}
	/* r3 (Sol R211): the folder this item would be published into could not
	 * be made because the card is full (ENOSPC; any other refusal of that
	 * folder still stops the pass, as before). Nothing under
	 * it can move on this start: each such item is written down like any
	 * other that did not fit, nothing of it is read, and the pass goes on. */
	int folder_error = kind == WORLD || kind == TEMPLATE ? c->folder_error[0]
		: kind == PACK ? c->folder_error[1] : 0;
	if(folder_error) {
		live.p.total_bytes = 0;
		measure_item(source, 0);
		return not_moved(c, item, folder_error, SPACE_NEED(live.p.total_bytes));
	}
	char stage[MPATH], first[MPATH], second[MPATH], dest[MPATH];
	if(!join(stage, c->tx, kind == STATS ? strrchr(source, '/') + 1 : "payload") || !join(first, c->tx, "inventory")
	   || !join(second, c->tx, "readback")) return false;
	if(!item->other_copy && !join(dest, c->home, relative)) return false;
	if(kind == STATS && exists(dest)) {
		/* STATSR2: look at the destination name itself (lstat, no link
		 * followed) before anything in it is read. A folder, link or other
		 * non-file there is not stats: it is left alone, never inventoried
		 * or hashed, and nothing of this name publishes. */
		struct stat st;
		if(unreadable(dest)) { errno = EIO; return false; }
		if(!info(dest, &st) || !S_ISREG(st.st_mode)) {
			r->conflicts++;
			return fprintf(c->receipt, "conflict %s -> %s (destination is not a stats file; not read)\n",
				source, dest) >= 0 && stats_reason(c, item);
		}
		/* Sol R208: a file there larger than the game can write is not
		 * hashed either; it stays, and nothing of this name publishes. */
		if(st.st_size < 0 || (uint64_t)st.st_size > STATS_FILE_LIMIT) {
			r->conflicts++;
			return fprintf(c->receipt, "conflict %s -> %s (destination too large; not read)\n",
				source, dest) >= 0 && stats_reason(c, item);
		}
	}
	if(item->other_copy) {
		/* The same world name was played more recently somewhere else (or, on
		 * a device that appeared later, already lives in home). It is published
		 * beside that world as "<name> (other copy)", then "(other copy 2)"...
		 * The folder is chosen here, by content: a retry after a power cut
		 * finds its own earlier publication and never makes a second one. */
		char* shared = malloc(MPATH);
		if(!shared) return false;
		bool ok = join(shared, c->home, item->canonical), done = false;
		/* Budget the longest name first: a path that cannot fit stays put and
		 * is counted in the on-screen note, never dropped silently. */
		int n = ok ? snprintf(dest, MPATH, "%s (other copy 4294967295)", shared) : 0;
		if(ok && (n < 0 || n >= MPATH)) {
			done = true; ok = left_behind(c, source);
		} else if(ok) {
			if(!inventory(source, NULL, first, dest, HASHED)) {
				if(errno == ENAMETOOLONG) { done = true; ok = left_behind(c, source); }
				else ok = false;
			} else if(shipped_world(first)) {
				/* P2a: byte-for-byte a tutorial as shipped, so it holds no play.
				 * It stays in its old folder, like an untouched default config,
				 * and is not offered as a second world. Any other copy that
				 * differs is published, whatever its LastPlayed says. */
				done = true;
				ok = fprintf(c->receipt, "superseded shipped %s (kept copy: %s)\n", source, shared) >= 0;
			}
			/* P2b: the first free folder, however many are taken. Slot 0 is the
			 * shared name itself: it is free only when the copy ranked above
			 * this one could not be read on this start (R174), and then this
			 * copy takes the name now and that one arrives later as an
			 * "(other copy)". A folder already holding these exact bytes (a
			 * retry after a power cut) ends the search. */
			for(unsigned slot = 0; ok && !done; slot++) {
				if(slot == 0) memcpy(dest, shared, MPATH);
				else if(slot == 1) snprintf(dest, MPATH, "%s (other copy)", shared);
				else snprintf(dest, MPATH, "%s (other copy %u)", shared, slot);
				if(!exists(dest)) break;
				ok = inventory(dest, NULL, second, NULL, HASHED);
				if(ok && equal_files(first, second) && admitted(item, dest)) {
					/* r3: only when the card itself holds these bytes. */
					done = true;
					ok = card_identical(c, source, dest, first);
					if(ok) {
						r->notice_pending = true;
						ok = fprintf(c->receipt, "identical %s -> %s\n", source, dest) >= 0
							&& append_inventory(c->receipt, first);
					}
				}
			}
			if(ok && !done && strcmp(dest, shared))
				ok = fprintf(c->receipt, "other-copy %s beside %s\n", source, shared) >= 0;
		}
		free(shared);
		if(!ok || done) return ok;
	}
	if(kind == PACK && item->selected) {
		/* SNDSTICK r4: one destination per selected source. The folder name,
		 * then "<name>-2", "-3"...: the first that is free, or that already
		 * holds exactly these bytes (the other old copy of the same pack, or
		 * this pack's own publication before a power cut). A folder holding
		 * anything else is never reused and never a conflict. */
		char* taken = selected_dest(source);
		if(!taken) { errno = EINVAL; return false; }
		/* MIGRATESPEED: the old pack is hashed for this search only once a
		 * folder of its name is really there to compare with. A free name
		 * needs no hash: the copy below hashes each file as it writes it. */
		bool hashed = false;
		/* Round 3: the search ALWAYS ends. Names up to "-SEL_MAX_SUFFIX" (99)
		 * are tried. A lookup that fails for any reason other than "not
		 * found" (a card I/O error) is not an occupied name: the search stops
		 * there. In both cases this pack is given up for this install: its
		 * choice uses the fallback, the receipt says why, and migration goes
		 * on to finish. Startup must never wait on this loop. */
		const char* given_up = NULL;
		for(unsigned slot = 1; !given_up; slot++) {
			if(slot > SEL_MAX_SUFFIX) { given_up = "no free folder name up to -99"; break; }
			if(slot > 1) {
				int n = snprintf(dest, MPATH, "%s/%s-%u", c->home, relative, slot);
				if(n < 0 || n >= MPATH) { given_up = "no folder name fits"; break; }
			}
			if(!exists(dest)) break;
			if(unreadable(dest)) { given_up = "destination lookup failed"; break; }
			/* Round 2: an occupied folder gets the same metadata walk and
			 * bounds before anything in it is read. Outside them (or
			 * unreadable) that name is simply taken: the folder is left
			 * alone and the next suffix is tried. Never a reason to stop. */
			if(!selected_pack_safe(dest)) continue;
			if(!hashed && !inventory(source, NULL, first, NULL, HASHED)) return false;
			hashed = true;
			if(!inventory(dest, NULL, second, NULL, HASHED)) continue;
			if(equal_files(first, second)) {
				/* r3: only when the card itself holds these bytes. */
				if(!card_identical(c, source, dest, first)) return false;
				snprintf(taken, MPATH, "%s", dest + strlen(c->home) + 1);
				r->notice_pending = true;
				return fprintf(c->receipt, "identical %s -> %s\n", source, dest) >= 0
					&& append_inventory(c->receipt, first);
			}
		}
		if(given_up) {
			r->skipped++;
			return fprintf(c->receipt, "excluded %s (%s)\n", source, given_up) >= 0;
		}
	}
	live.p.phase = "Measuring source (metadata only)";
	if(!measure_item(source,0)) return false;
	live.p.phase = "Copying and verifying";
	progress_tick();
	snprintf(r->path, sizeof(r->path), "%s", source);
	if(c->progress) {
		fprintf(c->progress, "Verifying %s -> %s\n", source, dest);
		fflush(c->progress);
	}
	if(exists(dest)) {
		if(kind == CONFIG && default_config(source))
			return fprintf(c->receipt, "superseded default %s -> %s\n", source, dest) >= 0;
		if(kind == PACK && !selected_pack_safe(dest)) {
			/* Round 2: the folder already in home under this pack's name is
			 * outside the pack bounds. It is not read and not touched; the
			 * old pack stays where it is, recorded as a conflict. */
			r->conflicts++;
			return fprintf(c->receipt, "conflict %s -> %s (destination outside pack bounds; not read)\n",
				source, dest) >= 0;
		}
		/* MIGRATESPEED c1: something of this name is already in home. Both
		 * copies stay exactly as they are whatever is found; only the receipt
		 * word (identical / conflict) is at stake. So names and sizes are
		 * compared first, from metadata: when they differ it is a conflict and
		 * no byte of either copy is read (the receipt says so and lists the
		 * sizes). Only when every name and size agrees are both sides hashed,
		 * as before. Stats keep their own path untouched (always hashed). */
		for(int mode = kind == CONFIG ? -1 : kind == STATS ? HASHED : SIZES; mode >= HASHED; mode--) {
			if(!inventory(source, NULL, first, NULL, mode)) return false;
			if(!inventory(dest, NULL, second, NULL, mode)) {
				if(kind != PACK) return false;
				/* Round 3: the pack folder already in home passed the walk
				 * but its bytes would not read. That is no reason to stop:
				 * it is left alone and the old pack stays where it is. */
				r->conflicts++;
				return fprintf(c->receipt, "conflict %s -> %s (destination could not be read; not touched)\n",
					source, dest) >= 0;
			}
			bool same = equal_files(first, second);
			if(same && mode == SIZES) continue;
			if(mode == HASHED && kind == PACK) {
				/* The old pack's hashes are in hand: prove its manifest from
				 * them. Not its bytes -> not ours, as before. */
				int proof = item->selected ? 1 : manifest_proof(source, first);
				if(proof < 0) return false;
				if(!proof) return pack_excluded(c, source);
			}
			if(same) {
				int proof = admitted_with(item, dest, second);
				if(proof < 0) return false;
				same = proof == 1;
			}
			/* r3: "identical" is recorded only when the card itself holds
			 * these bytes (mode is HASHED here: `first` is the hashed record
			 * of the old folder). A conflict records nothing as moved and
			 * needs no card read. */
			if(same && !card_identical(c, source, dest, first)) return false;
			if(same) r->notice_pending = true;
			if(!same) r->conflicts++;
			return fprintf(c->receipt, "%s %s -> %s%s\n", same ? "identical" : "conflict", source, dest,
					mode == SIZES ? " (names or sizes differ; contents not read)" : "") >= 0
				&& append_inventory(c->receipt, first)
				&& (same || (fputs("kept destination inventory\n", c->receipt) != EOF
					&& append_inventory(c->receipt, second) && stats_reason(c, item)));
		}
	}
	/* r2: an item that cannot fit is not started (stats and config are a few
	 * KB and keep their own rules). */
	uint64_t need = SPACE_NEED(live.p.total_bytes);
	if(kind != STATS && kind != CONFIG && c->free_known && c->free_left < need)
		return not_moved(c, item, ENOSPC, need);
	/* New attempts have private payloads. Unexpected data is preserved too. */
	if(exists(stage)) { errno = EEXIST; return false; }
	/* MIGRATESPEED: one pass copies and hashes each old file and reads each
	 * new one back (tree()); `first` is the record of the old folder. Then,
	 * with every file of the item written and closed, the whole staged copy is
	 * walked and hashed again into `second` (r2, Sol R210). MIGRATE-CACHE-FIX:
	 * that walk reads the card itself, through a view no sector cache can
	 * answer (card_inventory()); "most of it has left the cache by then" was
	 * not true of small items or of the last sectors of any file. Nothing
	 * publishes unless both records are equal, and nothing publishes when the
	 * card could not be read that way. About three reads per copied byte: old
	 * file, read-back, staged copy. */
	if(!inventory(source, stage, first, dest, HASHED)) return false;
	if(!card_inventory(c, source, stage, "readback", first)) return false;
	/* r3 (Sol R211): the manifest is proven against the OLD folder and its own
	 * record (`first`), as the baseline did: a row that needs the filesystem
	 * to resolve it (a FAT short name) is opened there, where that name was
	 * given, never in the staged copy, whose short names may differ. The
	 * staged copy is the old folder byte for byte (first == second above). */
	int proof = 1;
	if(kind != PACK) { if(!owned(kind, stage)) return false; }
	else {
		if(!selected_pack_safe(stage)) return false;
		if(!item->selected && (proof = manifest_proof(source, first)) < 0) return false;
	}
	if(!proof) {
		/* A manifest pack is proven from the hashes of its own copy. These
		 * are not the bytes its manifest lists, so it is not ours: the
		 * private copy is removed and the old folder stays, as before. */
		return remove_attempt(stage, 1) && pack_excluded(c, source);
	}
	if(!boundary()) return false;
	if(kind == CONFIG) {
		if(!rewrite_config(c, stage) || !owned(kind, stage)
		   || !inventory(stage, NULL, second, NULL, HASHED)) return false;
		/* MIGRATE-CACHE-FIX: the rewrite is a second write of this file, made
		 * after the check above. `second` is what was just written (as the
		 * cached mount shows it); the card must hold exactly that. */
		if(!card_inventory(c, source, stage, "cardcheck", second)) return false;
		if(exists(dest)) {
			if(!inventory(dest, NULL, first, NULL, HASHED)) return false;
			bool same = equal_files(first, second) && owned(kind, dest);
			/* r3: as above; `second` is the rewritten candidate's record. */
			if(same && !card_identical(c, source, dest, second)) return false;
			if(same) r->notice_pending = true;
			else r->conflicts++;
			bool ok = fprintf(c->receipt, "%s %s -> %s\n", same ? "identical" : "conflict", source, dest) >= 0
				&& fputs("kept destination inventory\n", c->receipt) != EOF
				&& append_inventory(c->receipt, first)
				&& fputs("config candidate inventory\n", c->receipt) != EOF
				&& append_inventory(c->receipt, second)
				&& (!same || choice_note(c));
			return remove(stage) == 0 && ok;
		}
	}
	/* No workers exist yet. A destination appearing during copy is a conflict,
	 * including a changed publication whose receipt was lost in a power cut. */
	if(exists(dest)) { r->conflicts++; return false; }
	if(!publish(stage, dest)) return false;
	/* r2: the rename itself is checked on the card before the item counts.
	 * r3: by bytes. Cost: a fourth read of every copied byte (old file, read-
	 * back, staged copy from the card, published copy from the card), i.e.
	 * one more card read per MB moved; accepted (maintainer: fix, not limit). */
	if(!card_published(c, source, stage, dest, kind == CONFIG ? second : first)) return false;
	c->free_left = c->free_left > need ? c->free_left - need : 0;
	if(kind == PACK && item->selected)
		snprintf(selected_dest(source), MPATH, "%s", dest + strlen(c->home) + 1);
	r->copied++;
	r->notice_pending = true;
	if(!boundary()) return false;
	if(fprintf(c->receipt, "copied %s -> %s\n", source, dest) < 0) return false;
	return append_inventory(c->receipt, first)
		&& (kind != CONFIG || (fputs("published config inventory\n", c->receipt) != EOF
			&& append_inventory(c->receipt, second) && choice_note(c)));
}
/* Every pack folder any old config selected (config.json and the shipped
 * config_wii.json in each 0.1.x location). Unreadable or foreign configs
 * select nothing; their values are only parsed, never opened as paths. */
/* The one scanned folder each selection is bound to. Entries are unique under
 * same_fat_name, so a folder matches at most one. On a case-sensitive host
 * two folders can match one entry: the exact spelling wins, else the first
 * found; never both. FAT cannot hold both. */
static struct migration_item* s_selected_item[SEL_MAX];
static void collect_selected(const char* root) {
	s_selected_count = 0;
	static const char* const dirs[] = {"apps/CavEX", "apps/CaveWii_v2", ""};
	static const char* const files[] = {"config.json", "config_wii.json"};
	static const char* const keys[] = {"paths.texturepack", "paths.audiopack"};
	for(unsigned d = 0; d < 3; d++) for(unsigned f = 0; f < 2; f++) {
		char base[MPATH], path[MPATH];
		if(!join(base, root, dirs[d]) || !join(path, base, files[f])) continue;
		JSON_Value* v = read_json(path); JSON_Object* o = json_value_get_object(v);
		for(unsigned k = 0; o && k < 2; k++) {
			char folder[MPATH];
			if(!selected_source(root, json_object_dotget_string(o, keys[k]), folder)) continue;
			bool known = false;
			for(unsigned i = 0; i < s_selected_count; i++)
				known = known || same_fat_name(s_selected[i], folder);
			if(!known && s_selected_count < SEL_MAX) {
				s_selected_item[s_selected_count] = NULL;
				s_selected_dest[s_selected_count][0] = 0;
				memcpy(s_selected[s_selected_count++], folder, MPATH);
			}
		}
		json_value_free(v);
	}
}
static bool admitted(const struct migration_item* item, const char* path) {
	if(item->kind != PACK) return owned(item->kind, path);
	/* SNDSTICK r4: for every pack the metadata walk (no links, depth, file
	 * and byte bounds) runs BEFORE its manifest is read or a payload byte is
	 * hashed. Inside the bounds, a selected pack needs no manifest; any other
	 * pack still needs a valid one.
	 * MIGRATESPEED: this is the admission BEFORE any payload byte is read: an
	 * unselected pack needs a well formed manifest here, and its bytes are
	 * proven against that manifest from the hashes of the copy (or compare)
	 * pass -- admitted_with(). A pack is never published without that proof. */
	return selected_pack_safe(path) && (item->selected || pack_shape(path));
}
/* Sol R207/R208: 0.1.0 and 0.1.1 saved stats under the configured profile
 * id, so any name can be a profile. A stats folder entry is queued only when
 * it ends in ".cwstats" (a candidate), ".cwstats.bak" or ".bak" (the game's
 * rotation, "<id>.bak"; never a candidate, recorded as before), and passes
 * the same safe-name rule as every migrated name. Every other entry is
 * passed over without an allocation. At most STATS_SCAN_MAX entries of one
 * stats folder (dot-names included) are looked at, so a huge folder can
 * never hold up worlds, packs or config. Copies are grouped by file name;
 * each name is its own newest-valid group (resolve_stats). */
#define STATS_SCAN_MAX 1024u
static bool stats_candidate_name(const char* name) {
	static const char* const tails[] = {".cwstats", ".cwstats.bak", ".bak"};
	size_t n = strlen(name);
	for(unsigned i = 0; i < 3; i++) {
		size_t t = strlen(tails[i]);
		if(n > t && !strcasecmp(name + n - t, tails[i])) return true;
	}
	return false;
}
static bool scan(struct migration_ctx* c, const char* base, const char* folder,
	enum object_kind kind) {
	char path[MPATH]; if(!join(path, base, folder)) return false;
	if(!exists(path)) return true;
	if(!directory(path)) {
		if(unreadable(path)) { errno = EIO; return false; }
		c->result->skipped++; return true;
	}
	DIR* dir = opendir(path);
	if(!dir) return false;
	struct dirent* e; bool ok = true; unsigned looked = 0;
	while(ok) {
		errno = 0;
		e = readdir(dir);
		if(!e) { if(errno) ok = false; break; }
		if(kind == STATS && ++looked > STATS_SCAN_MAX) {
			ok = fprintf(c->receipt, "stats not moved %s: more than %u entries, the rest not looked at\n",
				path, STATS_SCAN_MAX) >= 0;
			break;
		}
		if(e->d_name[0] == '.') continue;
		if(kind == STATS && !stats_candidate_name(e->d_name)) continue;
		char source[MPATH], rel[MPATH];
		if(!storage_relative_path(e->d_name)) { c->result->skipped++; continue; }
		ok = join(source, path, e->d_name) && join(rel, folder, e->d_name);
		if(ok) ok = enqueue(c, kind, source, rel);
		int chosen = ok && kind == PACK ? selected_index(source) : -1;
		if(chosen >= 0) {
			struct migration_item* bound = s_selected_item[chosen];
			if(!bound || !strcmp(s_selected[chosen], source)) {
				if(bound) bound->selected = false;
				s_selected_item[chosen] = c->tail; c->tail->selected = true;
			}
		}
	}
	int first_error = ok ? 0 : errno;
	closedir(dir);
	if(first_error) errno = first_error;
	return ok;
}
/* An unanswered worlds-not-moved note of an earlier receipt stays pending. */
static void left_carry(struct storage_migration* result, const struct left_worlds* left) {
	if(!left->worlds) return;
	if(!result->worlds_left)
		snprintf(result->left_folder, sizeof(result->left_folder), "%s", left->first);
	result->worlds_left += left->worlds;
	result->left_folders += left->folders;
	result->left_pending = true;
}
static bool migrate(const char* root, const char* home, const char* other, const char* build,
	struct storage_migration* result, FILE* progress) {
	memset(result, 0, sizeof(*result));
	write_trouble = 0; s_twins = 0;
	char meta[MPATH], tx[MPATH], marker[MPATH], late_marker[MPATH], receipt[MPATH];
	char expected_home[MPATH];
	if(!join(expected_home, root, "apps/cavex-recrafted") || strcmp(home, expected_home)) {
		errno = EINVAL; goto fail;
	}
	if(other && (!*other || !strcmp(other, root))) other = NULL;
	/* A device whose root cannot be listed counts as absent on this boot, so
	 * it is not written down as looked at. */
	if(other && (!join(expected_home, other, "") || !directory(expected_home))) other = NULL;
	if(!directory(home) || !join(meta, home, ".migration-v1")
	   || !join(marker, meta, "complete.txt") || !join(late_marker, meta, "complete-other.txt")) goto fail;
	if(!mkdir_one(meta)) { write_failed(); goto fail; }
	snprintf(result->path, sizeof(result->path), "%s", meta);
	bool completed = exists(marker);
	/* The other device is looked at exactly once: by the first boot when it is
	 * mounted then (complete.txt says so), else by the first later boot that
	 * finds it (complete-other.txt). Nothing in home is ever replaced. */
	bool late_pass = false, prior_notice = false;
	unsigned prior_conflicts = 0;
	if(completed) {
		struct receipt_facts* facts = malloc(sizeof(*facts));
		if(!facts) goto fail;
		bool ok = read_receipt(marker, other, facts);
		if(ok) {
			prior_conflicts = facts->conflicts;
			prior_notice = (facts->contains_data || facts->conflicts) && !ack_seen(home, "notice-seen");
			result->choice_deferred = prior_notice && facts->choice_deferred;
			if(!ack_seen(home, "left-seen")) left_carry(result, &facts->left);
			late_pass = other && !facts->scanned_other;
			if(exists(late_marker)) {
				late_pass = false;
				ok = read_receipt(late_marker, NULL, facts);
				if(ok) {
					prior_conflicts += facts->conflicts;
					if((facts->contains_data || facts->conflicts) && !ack_seen(home, "notice-seen-late"))
						prior_notice = true;
					if(!ack_seen(home, "left-seen-late")) left_carry(result, &facts->left);
				}
			}
		}
		int error = errno;
		free(facts);
		if(!ok) { errno = error; goto fail; }
		result->conflicts = prior_conflicts;
		result->notice_pending = prior_notice;
	}
	if(!clean_attempts(meta, home)) {
		if(!completed) goto fail;
		int cleanup_err = errno;
		fprintf(stderr, "[migration] completed; attempt cleanup skipped (errno=%d): %s\n", cleanup_err, meta);
		/* A read-only filesystem cannot run follow-up passes either; for any
		 * other single-attempt cleanup error, continue so late_pass,
		 * space_pass, and tutorial bootstrap still run. */
		if(cleanup_err == EROFS) return true;
	}
    char diagnostics[MPATH];
    if(!join(diagnostics, home, "diagnostics")) goto fail;
    if(!mkdir_one(diagnostics)) { write_failed(); goto fail; }
	/* Tutorial bootstrap also works when a previously incomplete installation
	 * receives its packaged template after migration has already completed. */
	char tutorial_path[MPATH], tutorial_dest[MPATH];
	if(!join(tutorial_path, home, "templates/CavEX Tutorial")
	   || !join(tutorial_dest, home, "saves/CavEX Tutorial")) goto fail;
	/* r2: worlds and packs an earlier pass could not fit (space-wait.txt). A
	 * finished migration looks at them again only when free space has grown
	 * past the value written down then and reaches the smallest of them. */
	char wait_path[MPATH]; bool space_pass = false;
	/* Free space is asked for only when it is needed: never on an ordinary
	 * start of a finished migration with nothing waiting. */
	uint64_t free_now = 0; bool free_known = false;
	if(!join(wait_path, meta, "space-wait.txt")) goto fail;
	{
		char wait_bak[MPATH], wait_tmp[MPATH];
		if(join(wait_bak, meta, "space-wait.bak") && !exists(wait_path) && exists(wait_bak))
			(void)rename(wait_bak, wait_path);
		if(exists(wait_path)) {
			if(join(wait_bak, meta, "space-wait.bak") && exists(wait_bak)) (void)remove(wait_bak);
			if(join(wait_tmp, meta, "space-wait.tmp") && exists(wait_tmp)) (void)remove(wait_tmp);
		}
	}
	if(exists(wait_path)) {
		size_t length; unsigned long long was = 0, least = 0;
		s_waiting = read_meta(wait_path, &length);
		free_known = free_space(home, &free_now);
		space_pass = completed && s_waiting && free_known
			&& sscanf(s_waiting, "ReCrafted space wait 1\nfree %llu\nneed %llu\n", &was, &least) == 2
			&& free_now > was && free_now >= least;
	}
	if(completed && !late_pass && !space_pass && (!directory(tutorial_path) || exists(tutorial_dest))) return true;
	/* Cleanup must finish before allocating any replacement payload. A staged
	 * twin kept by cleanup keeps its attempt-N: the first free name is used. */
	for(unsigned attempt = 0;; attempt++) {
		char name[24]; snprintf(name, sizeof(name), "attempt-%u", attempt);
		if(!join(tx, meta, name)) goto fail;
		if(!exists(tx)) break;
		if(attempt == 99) { errno = EEXIST; goto fail; }
	}
	if(mkdir(tx, 0777) != 0) { write_failed(); goto fail; }
	if(!free_known) free_known = free_space(home, &free_now);
	if(!join(receipt, tx, "receipt.txt")) goto fail;
	FILE* f = fopen(receipt, "wb"); if(!f) { write_failed(); goto fail; }
	bool ok = fprintf(f, "ReCrafted migration 1\nbuild %s\nhome %s\n", build, home) >= 0;
	if(ok && s_twins) ok = fprintf(f, "kept staged entry %s (shares its clusters with a published copy, or could not be checked; %u kept, none unlinked)\n",
		s_twin, s_twins) >= 0;
	struct migration_ctx c = {.root=root, .home=home, .tx=tx, .receipt=f, .progress=progress, .result=result,
		.free_known=free_known, .free_left=free_now};
	s_selected_count = 0;
	if(!completed || space_pass) collect_selected(root);
	result->notice_pending = false; /* this pass; prior_notice is added back below */
	/* HBC used the app-local copy. Defer untouched shipped defaults so they
	 * cannot hide an edited root config from a bare-DOL launch either. */
	const char* config_sources[] = {"apps/CavEX", "apps/CaveWii_v2", ""};
	const char* sources[] = {"", "apps/CavEX", "apps/CaveWii_v2"};
	const char* folders[] = {"saves", "texturepacks", "stats"};
	for(unsigned i = 0; ok && (!completed || space_pass) && i < 3; i++) {
		char base[MPATH];
		ok = join(base, root, sources[i]);
		if(!ok || !directory(base)) continue;
		if(progress) { fprintf(progress, "Checking %s (originals kept)\n", base); fflush(progress); }
		/* A pass for waiting worlds and packs never looks at stats again. */
		for(unsigned j = 0; ok && j < (completed ? 2u : 3u); j++) {
			char dest[MPATH]; ok = join(dest, home, folders[j]);
			bool made = ok && mkdir_one(dest);
			if(ok && !made && j < 2 && errno == ENOSPC) {
				/* r3: still listed, so every item under it gets its line. */
				c.folder_error[j] = ENOSPC; made = true;
			}
			if(ok && !(made && scan(&c, base, folders[j], (enum object_kind)(WORLD + j)))) {
				/* STATSNEWEST r4 (Sol R206): a stats folder that will not list
				 * (or a home stats folder that cannot be made) never stops the
				 * move. Its files stay where they are; files already listed
				 * still compete; worlds, packs and config go on. */
				ok = j == 2 && !cut_fired && fprintf(f, "stats not moved %s/%s: folder could not be read (errno=%d)\n",
					base, folders[j], errno) >= 0;
			}
		}
	}
	/* The other device contributes worlds only: its config, stats and packs
	 * belong to an installation this one does not replace. */
	for(unsigned i = 0; ok && other && (!completed || late_pass || space_pass) && i < 3; i++) {
		char base[MPATH];
		ok = join(base, other, sources[i]);
		if(!ok) break;
		if(!directory(base)) { if(unreadable(base)) c.other_deferred = true; continue; }
		if(progress) { fprintf(progress, "Checking %s (originals kept)\n", base); fflush(progress); }
		char dest[MPATH]; ok = join(dest, home, "saves");
		if(ok && !mkdir_one(dest)) { if(errno == ENOSPC) c.folder_error[0] = ENOSPC; else ok = false; }
		/* A folder there that will not list is looked at again next start;
		 * it never stops the boot device's own worlds from moving. */
		c.from_other = true;
		if(ok && !scan(&c, base, "saves", WORLD)) c.other_deferred = true;
		c.from_other = false;
	}
	if(ok) ok = resolve_worlds(&c, late_pass || space_pass);
	if(ok) resolve_stats(&c);
	/* Shipped templates never land in live saves via ZIP extraction. */
	char tutorial[MPATH], saves[MPATH];
	if(ok) ok = join(tutorial, home, "templates/CavEX Tutorial") && join(saves, home, "saves");
	if(ok && !mkdir_one(saves)) { if(errno == ENOSPC) c.folder_error[0] = ENOSPC; else ok = false; }
	if(ok && directory(tutorial)) {
		char dest[MPATH]; ok = join(dest, home, "saves/CavEX Tutorial");
		if(ok && !exists(dest)) ok = enqueue(&c, TEMPLATE, tutorial, "saves/CavEX Tutorial");
	}
	/* Resolve config only after data publication: a selected pack which failed
	 * ownership verification must fall back, never point back outside home. */
	for(unsigned defaults = 0; ok && !completed && defaults < 2; defaults++) {
		for(unsigned i = 0; ok && i < 3; i++) {
			char base[MPATH], path[MPATH];
			ok = join(base, root, config_sources[i]) && join(path, base, "config.json");
			if(ok && exists(path) && default_config(path) == (bool)defaults)
				ok = enqueue(&c, CONFIG, path, "config.json");
		}
	}
	live.p.item_total = c.count;
	/* Legacy saves publish first, just as in the original immediate scan.
	 * An existing tutorial suppresses the template without inspecting it.
	 * Other copies follow, so the played copy of their name is already home;
	 * so do the stats files that were not chosen (STATSNEWEST), which then
	 * meet the newest one in home and are recorded as conflicts. */
	for(unsigned others = 0; others < 2; others++) {
		for(struct migration_item* item = c.items; item; item = item->next) {
			if((item->other_copy || item->stats_loser) != (bool)others) continue;
			/* STATSR2: a deferred name publishes nothing on this start. */
			if(item->kind == STATS && stats_head(item)->stats_failed) {
				/* Sol R207: the rivals of a winner that failed late still get
				 * their own reason line; nothing of the name publishes. */
				if(ok && item != stats_head(item)) {
					if(item->stats_bad) result->skipped++;
					ok = (!item->stats_bad || fprintf(f, "excluded %s\n", item->source) >= 0)
						&& stats_reason(&c, item);
				}
				continue;
			}
			/* r2: after a finished migration only the waiting items (and a late
			 * device's worlds, and the tutorial) are looked at. */
			if(completed && item->kind != TEMPLATE && !(late_pass && item->from_other)
			   && !wait_listed(item->source)) continue;
			if(ok && (item->kind != TEMPLATE || !exists(tutorial_dest))) {
				live.p.item_index++;
				ok = object(&c, item);
				if(!ok && write_trouble && !cut_fired && item->kind != STATS) {
					/* r2: the card would not take this item (no space, a write
					 * error). Its private partial copy is removed, the receipt
					 * says so, and the next item goes on. */
					int error = write_trouble; char stage[MPATH];
					write_trouble = 0;
					ok = join(stage, tx, "payload") && (!exists(stage) || remove_attempt(stage, 0))
						&& not_moved(&c, item, error, SPACE_NEED(live.p.total_bytes));
				}
				if(!ok && item->kind == STATS && !cut_fired) {
					ok = stats_not_moved(&c, item, errno);
					if(ok && item != stats_head(item)) ok = stats_reason(&c, item);
				}
				if(!ok && item->from_other && item->kind == WORLD && !cut_fired) {
					/* R174: a world on the OTHER device that fails to copy (its
					 * region would not read, the device dropped out) waits for
					 * the next start: that device is not written down as looked
					 * at. It never stops the boot device's worlds, config or
					 * receipt. Its private partial copy is removed first. */
					int error = errno; char stage[MPATH];
					if(join(stage, tx, "payload") && (!exists(stage) || remove_attempt(stage, 0))) {
						c.other_deferred = true;
						ok = fprintf(f, "deferred world %s (errno=%d)\n", item->source, error) >= 0;
					}
				}
			}
		}
	}
	/* Written only when every old world folder on the other device was read:
	 * this line (or complete-other.txt) is what stops later starts looking. */
	bool other_done = other && (!completed || late_pass) && !c.other_deferred;
	if(ok && other_done) ok = fprintf(f, "scanned-other %s\n", other) >= 0;
	int first_error = ok ? 0 : errno;
	/* r2: the new waiting list: items this pass could not fit, plus (when
	 * this pass did not look at them) the ones already waiting. */
	char* wait_text = NULL; size_t wait_size = 256, wait_used = 0; uint64_t least = 0;
	for(struct migration_item* item = c.items; item; item = item->next)
		if(item->space_need && (item->kind == WORLD || item->kind == PACK)) wait_size += MPATH + 32;
	const char* old_items = !space_pass && s_waiting ? strstr(s_waiting, "\nitem ") : NULL;
	if(old_items) wait_size += strlen(old_items);
	if(wait_size > 256) wait_text = malloc(wait_size);
	if(wait_text) {
		for(const char* p = old_items; p; p = strstr(p + 1, "\nitem ")) {
			unsigned long long n = strtoull(p + 6, NULL, 10);
			if(n && (!least || n < least)) least = n;
		}
		for(struct migration_item* item = c.items; item; item = item->next)
			if(item->space_need && (item->kind == WORLD || item->kind == PACK)
			   && (!least || item->space_need < least)) least = item->space_need;
		uint64_t free_end = c.free_left;
		free_space(home, &free_end);
		wait_used = (size_t)snprintf(wait_text, wait_size, "ReCrafted space wait 1\nfree %llu\nneed %llu",
			(unsigned long long)free_end, (unsigned long long)least);
		if(old_items) wait_used += (size_t)snprintf(wait_text + wait_used, wait_size - wait_used, "%s", old_items);
		else wait_text[wait_used++] = '\n';
		for(struct migration_item* item = c.items; item; item = item->next)
			if(item->space_need && (item->kind == WORLD || item->kind == PACK))
				wait_used += (size_t)snprintf(wait_text + wait_used, wait_size - wait_used, "item %llu %s\n",
					(unsigned long long)item->space_need, item->source);
	}
	for(struct migration_item* item = c.items; item;) {
		struct migration_item* next = item->next;
		free(item); item = next;
	}
	/* MIGRATESPEED: where this pass spent its time, for the real-Wii run. The
	 * summary stays the last line (read_receipt). */
	phase_enter(STORAGE_MS_SCAN);
	for(unsigned i = 0; i < STORAGE_MS_COUNT; i++) result->phase_ms[i] = (uint32_t)(timing.us[i] / 1000);
	if(fprintf(f, "timing scan_ms=%u hash_ms=%u copy_ms=%u readback_ms=%u publish_ms=%u screen_ms=%u\n",
		(unsigned)result->phase_ms[STORAGE_MS_SCAN], (unsigned)result->phase_ms[STORAGE_MS_HASH],
		(unsigned)result->phase_ms[STORAGE_MS_COPY], (unsigned)result->phase_ms[STORAGE_MS_READBACK],
		(unsigned)result->phase_ms[STORAGE_MS_PUBLISH], (unsigned)result->phase_ms[STORAGE_MS_SCREEN]) < 0) {
		if(!first_error) first_error = errno;
		ok = false;
	}
	/* A late receipt counts its own conflicts only; the first receipt has its own. */
	if(fprintf(f, "summary copied=%u conflicts=%u excluded=%u\n", result->copied,
		result->conflicts - prior_conflicts, result->skipped) < 0) {
		if(!first_error) first_error = errno;
		ok = false;
	}
	if(!sync_close(f)) {
		if(!first_error) first_error = errno;
		if(ok) write_failed();
		ok = false;
	}
	if(first_error) errno = first_error;
	if(ok && (space_pass || !completed || wait_text)) {
		/* Before the receipt publishes, so a finished migration always has
		 * its list. Write to a sibling temp file, fsync, and atomically
		 * replace wait_path (with backup rotation where rename cannot
		 * overwrite) so a power cut never loses the retry list. */
		char temp[MPATH], backup[MPATH];
		if(wait_text) {
			if(join(temp, meta, "space-wait.tmp") && join(backup, meta, "space-wait.bak")) {
				FILE* w = fopen(temp, "wb");
				bool written = w && fwrite(wait_text, 1, wait_used, w) == wait_used;
				if(w && !sync_close(w)) written = false;
				if(!written || !replace_file(temp, wait_path, backup)) {
					int err = errno;
					if(exists(temp)) (void)remove(temp);
					fprintf(stderr, "[migration] waiting list not written (errno=%d)\n", err);
				}
			}
		} else {
			if(exists(wait_path)) (void)remove(wait_path);
			if(join(backup, meta, "space-wait.bak") && exists(backup)) (void)remove(backup);
			if(join(temp, meta, "space-wait.tmp") && exists(temp)) (void)remove(temp);
		}
	}
	free(wait_text);
	if(ok && boundary()) {
		/* A fresh receipt has its own acknowledgements (none can exist yet for
		 * a first pass); the tutorial-only pass keeps the first receipt's. */
		const char* seen = late_pass ? "notice-seen-late" : "notice-seen";
		bool fresh = (result->notice_pending || result->conflicts > prior_conflicts)
			&& !ack_seen(home, seen);
		if(late_pass && !other_done) {
			/* No receipt yet for the other device, so nothing to acknowledge:
			 * say so only on a start that really copied something, and keep
			 * its not-moved count for the start that finishes the look. */
			result->notice_pending = prior_notice || result->copied;
			return true;
		}
		result->notice_pending = prior_notice || fresh || (space_pass && result->copied);
		if(!result->notice_pending) result->choice_deferred = false;
		if(!ack_seen(home, late_pass ? "left-seen-late" : "left-seen")) left_carry(result, &c.left);
		if(completed && !late_pass) {
			/* Keep the original migration receipt. A pass that moved a waiting
			 * item keeps its own beside it: complete-space-N.txt. */
			for(unsigned n = 1; space_pass && result->copied && n < 100; n++) {
				char name[32], kept[MPATH]; snprintf(name, sizeof(name), "complete-space-%u.txt", n);
				if(!join(kept, meta, name)) break;
				if(exists(kept)) continue;
				publish(receipt, kept); break;
			}
			return true;
		}
		if(publish(receipt, late_pass ? late_marker : marker)) { if(boundary()) return true; }
		else write_failed();
	}
fail:
	result->error = errno ? errno : EIO;
	if(write_trouble && !cut_fired) {
		/* r2 (Sol R210): the card would not take a write of the move's own
		 * bookkeeping (no room for the receipt, a failed rename). Nothing old
		 * was touched; what was published stays. The game starts, and the
		 * next start runs the move again (items that cannot fit are skipped
		 * before a byte is copied). */
		fprintf(stderr, "[migration] not finished, the card refused a write (errno=%d); the game starts, retried next start\n",
			write_trouble);
		result->space_left++; result->notice_pending = false;
		write_trouble = 0;
		return true;
	}
	return false;
}
bool storage_migrate_devices(const char* root, const char* home, const char* other_root,
	const char* build, struct storage_migration* result, FILE* log,
	storage_migration_progress_fn callback, void* user) {
	memset(&live, 0, sizeof(live));
	memset(&timing, 0, sizeof(timing));
	timing.mark = time_get();
	live.callback = callback; live.user = user;
#ifndef PLATFORM_WII
	cut_fired = false;
#endif
	bool ok = migrate(root, home, other_root, build, result, log);
	free(s_waiting); s_waiting = NULL;
	memset(&live, 0, sizeof(live));
	return ok;
}
bool storage_migrate_with_progress(const char* root, const char* home, const char* build,
	struct storage_migration* result, FILE* log, storage_migration_progress_fn callback, void* user) {
	return storage_migrate_devices(root, home, NULL, build, result, log, callback, user);
}
/* PC entry (fixtures and tools). STABLE-SOURCE REQUIREMENT (SNDSTICK r4, plan
 * item D, deferred for 0.1.2): nothing else may create, replace or re-link
 * anything under `root` while this runs. The walk, the hashes and the copy
 * each look a file up BY NAME again (info(), hash_file(), tree()), so on a PC
 * a folder swapped for a link between those steps could be followed. The
 * console is not exposed: libfat has no links and migration runs before any
 * worker thread exists. A shared no-follow handle would close the leaf
 * reopen only; parent folders are still walked by name, so full containment
 * is a separate fix (pending test: pc_pack_hash_and_copy_share_source_open). */
bool storage_migrate(const char* root, const char* home, const char* build,
	struct storage_migration* result, FILE* progress) {
	return storage_migrate_with_progress(root,home,build,result,progress,NULL,NULL);
}
