#ifndef CAVEX_STORAGE_MIGRATE_H
#define CAVEX_STORAGE_MIGRATE_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* MIGRATESPEED: where the one-time copy spends its time, in milliseconds.
 * SCAN is everything not named below (folder walks, ownership checks,
 * receipt writing); HASH is SHA-256 work and hash-only reads; COPY is reading
 * the old file and writing + syncing the new one; READBACK is reading the new
 * file back from the card; PUBLISH is the renames; SCREEN is time spent inside
 * the progress observer. */
enum {
	STORAGE_MS_SCAN, STORAGE_MS_HASH, STORAGE_MS_COPY, STORAGE_MS_READBACK,
	STORAGE_MS_PUBLISH, STORAGE_MS_SCREEN, STORAGE_MS_COUNT
};
struct storage_migration {
	unsigned copied, conflicts, skipped;
	bool notice_pending;
	int error;
	char path[512];
	/* UPGFIX: old world folders that were NOT moved (no CavEX stamp, damaged
	 * level.dat, name too long) and whose one-time note is still unanswered.
	 * left_folder is the first old folder that holds one ("sd:/saves");
	 * left_folders is 1, or more when several old folders hold one. Files
	 * are untouched. */
	unsigned worlds_left, left_folders;
	bool left_pending;
	char left_folder[192];
	/* SNDSTICK r4: an old config chose a texture or sound pack on the OTHER
	 * storage device ("usb:/..." while this install is on sd:, or the reverse).
	 * Packs are never read from there, so that choice now uses its fallback.
	 * True while the one-time startup note (notice_pending) is unanswered. */
	bool choice_deferred;
	/* MIGRATESPEED: totals of this start's pass, as written to the receipt's
	 * "timing" line (all 0 when no pass ran). */
	uint32_t phase_ms[STORAGE_MS_COUNT];
	/* MIGRATESPEED r2: items this start left in their old folder because the
	 * card had no room or refused a write (receipt: "not moved: no space" /
	 * "not moved: write failed"), plus 1 when the move's own bookkeeping
	 * could not be written. Never a reason to return false. Worlds among
	 * them are also in worlds_left. */
	unsigned space_left;
};
/* One short extra line for that startup note. */
#define STORAGE_CHOICE_NOTE "A pack chosen on the other storage device was not moved."
/* Startup only, before any archive/config/cache workers. Sources are read-only.
 * root/home are explicit so PC fixtures exercise the production transaction.
 * Failure leaves originals and published objects intact. Retry is safe. */
bool storage_migrate(const char* root, const char* home, const char* build,
	struct storage_migration* result, FILE* progress);
/* UI card 17, display only: what the current item is and what is being done
 * to it right now. Neither decides anything in the copy. */
enum {
	STORAGE_ITEM_UNKNOWN, STORAGE_ITEM_WORLD, STORAGE_ITEM_PACK,
	STORAGE_ITEM_SETTINGS, STORAGE_ITEM_STATS
};
enum { STORAGE_STEP_READY, STORAGE_STEP_COPYING, STORAGE_STEP_CHECKING };
struct storage_migration_progress {
	const char* item;
	const char* phase;
	uint8_t kind; /* STORAGE_ITEM_* */
	uint8_t step; /* STORAGE_STEP_*; CHECKING is the read-back and hash passes */
	unsigned item_index, item_total;
	uint64_t copied_bytes, total_bytes; /* current item, not verification reads */
	uint64_t read_bytes; /* hash/verification activity; may exceed source size */
	uint32_t phase_ms[STORAGE_MS_COUNT]; /* MIGRATESPEED: running totals of this pass */
};
/* Startup thread only. Observer must return promptly; called within each
 * 16 KiB copy/hash iteration. Strings are borrowed until callback returns. */
typedef void (*storage_migration_progress_fn)(const struct storage_migration_progress*, void*);
bool storage_migrate_with_progress(const char* root, const char* home, const char* build,
	struct storage_migration* result, FILE* log, storage_migration_progress_fn callback, void* user);
void storage_migration_format_progress(char* out, size_t size,
	const struct storage_migration_progress* progress);
/* UPGFIX: the same transaction, also looking for old WORLDS on the other
 * storage device (other_root = "usb:" when home is on "sd:", or NULL when it
 * is not mounted). Only saves/ folders are read there, read-only. A world
 * name found in several old places publishes the copy that was played last
 * under its own name and every other played, different copy beside it as
 * "<name> (other copy)", "(other copy 2)" and so on without limit; only a
 * copy that is byte-for-byte a tutorial as a public release shipped it stays
 * behind. A world whose level.dat cannot be READ is never excluded: the boot
 * device fails and retries, the other device is looked at again next start.
 * If the other device first appears on a later boot
 * it is scanned once then (receipt complete-other.txt); complete.txt is
 * otherwise one-shot as before. */
bool storage_migrate_devices(const char* root, const char* home, const char* other_root,
	const char* build, struct storage_migration* result, FILE* log,
	storage_migration_progress_fn callback, void* user);
/* Call only after the player acknowledges the successful migration note. */
bool storage_migration_notice_shown(const char* home);
/* UPGFIX one-time "worlds were not moved" note. Player-visible text lives
 * here, like import_convert_notice.h (this tree has no other string table).
 * The hint row of the confirmation screen carries the only button glyphs. */
/* "1 world was not moved" / "3 worlds were not moved" */
#define STORAGE_LEFT_NOTE_COUNT "%u world%s not moved"
#define STORAGE_LEFT_NOTE_WAS " was"
#define STORAGE_LEFT_NOTE_WERE "s were"
/* "It is still in sd:/saves" / "They are still in sd:/saves and other folders" */
#define STORAGE_LEFT_NOTE_WHERE "%s still in %s%s"
#define STORAGE_LEFT_NOTE_IT "It is"
#define STORAGE_LEFT_NOTE_THEY "They are"
#define STORAGE_LEFT_NOTE_MORE " and other folders"
#define STORAGE_LEFT_NOTE_OK "OK"
#define STORAGE_LEFT_NOTE_LATER "Remind me"
/* Two lines for the note; false (and empty lines) when nothing is pending. */
bool storage_migration_left_text(const struct storage_migration* result,
	char* line1, size_t size1, char* line2, size_t size2);
/* Call only after the player answers OK on that note. */
bool storage_migration_left_shown(const char* home);
/* Inert unless armed: stop after N durable/publication boundaries. */
void storage_migrate_test_cut_after(int boundary);
void storage_migrate_test_error_after(int boundary, int error);
/* Inert unless armed: refuse private attempt cleanup with the supplied errno. */
void storage_migrate_test_cleanup_error(int error);
void storage_migrate_test_corrupt_copy(int nth);
/* MIGRATESPEED, PC tests only: every time migration opens a file to read its
 * content, the observer gets the kind of read and the path. META is a small
 * bounded parse (level.dat, config, manifest, receipts); RECORD is one of the
 * transaction's own inventory files; HASH is a hash-only pass; COPY is the
 * pass that hashes the old file while writing the new one; READBACK is the
 * new file read back from the card; RECHECK is the PC-only second hash of the
 * old file after the copy. */
enum storage_migrate_read {
	STORAGE_READ_META, STORAGE_READ_RECORD, STORAGE_READ_HASH, STORAGE_READ_COPY,
	STORAGE_READ_READBACK, STORAGE_READ_RECHECK
};
typedef void (*storage_migrate_read_fn)(int kind, const char* path);
void storage_migrate_test_read_hook(storage_migrate_read_fn observer);
/* MIGRATESPEED, PC tests only: false runs the copy as the console build does,
 * without the second hash of the old file after the copy. Default true. */
void storage_migrate_test_source_recheck(bool on);
/* MIGRATESPEED r2, PC tests only, inert unless armed.
 * write_error: the Nth 16 KiB write of a copy fails with `error` (ENOSPC = a
 * full card). free_space: the free bytes migration is told home has (-1 = ask
 * the real volume). corrupt_after_readback: flip one byte of the Nth copied
 * file AFTER its own read-back passed, as a card would when that read-back
 * was answered from the sector cache. alias: a staged entry whose path
 * contains stage_part is treated as sharing its clusters with a published
 * entry whose path contains destination_part (a FAT rename cut in half);
 * NULL disarms. */
void storage_migrate_test_write_error(int nth, int error);
void storage_migrate_test_free_space(long long bytes);
void storage_migrate_test_corrupt_after_readback(int nth);
void storage_migrate_test_alias(const char* stage_part, const char* destination_part);
/* r3: making a folder whose path contains path_part fails with `error`
 * (ENOSPC = no room for the folder itself). NULL disarms. */
void storage_migrate_test_mkdir_error(const char* path_part, int error);
/* PC tests only, inert unless armed: every lookup of a path containing this
 * text fails as a card I/O error does (not "not found"). NULL disarms. */
void storage_migrate_test_lookup_error(const char* path_part);
/* STATSR2: like lookup_error, but the first `ok_lookups` matching looks succeed
 * (negative: the first -ok_lookups fail, then all succeed). */
void storage_migrate_test_lookup_error_after(const char* path_part, int ok_lookups);
/* PC tests only: the next publication whose destination contains this text
 * fails with `error` (a full card, a refused rename), not as a power cut. */
void storage_migrate_test_publish_error(const char* destination_part, int error);
/* MIGRATE-CACHE-FIX, PC tests only. Before anything publishes, the copier
 * reads the staged copy once more through a view of the card that no sector
 * cache can answer (console: a second, cache-less, read-only mount of the
 * same card; see card_open() in storage_migrate.c). A PC has no such cache,
 * so by default the view is the path itself. A test installs its own: `open`
 * gets the staged path and writes the path of the same file or folder AS THE
 * CARD HOLDS IT into view[0..size); false (errno set) = the card's own bytes
 * cannot be read, and then nothing of that item may publish. `close` is
 * called once after every successful open. NULL, NULL restores the default. */
typedef bool (*storage_migrate_card_open_fn)(const char* path, char* view, size_t size);
void storage_migrate_test_card_view(storage_migrate_card_open_fn open, void (*close)(void));
/* PC tests only: one more inventory SHA-256 treated as a shipped tutorial. */
void storage_migrate_test_shipped_world(const char* inventory_sha256);
#endif
